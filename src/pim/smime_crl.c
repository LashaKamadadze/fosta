// Has the issuer of a certificate withdrawn it? He says so in a list (CRL, RFC 5280) at an address that the certificate names.
//
// Whoever fetches it tells the issuer that somebody looks, and from where. So the whole list is fetched and never a question about
// one certificate sent (OCSP does that); it is kept, sealed, until the day on which the next one is due; nothing is
// fetched for a certificate that this computer does not trust, for then anybody could make us knock at an address of his; nor
// for one that has expired, for it would no longer be on the list.
//
// Only the signature of a list is checked here. Then it is read in a box, which makes a table of it: that is what is kept and searched.
#include "pim/smime_int.h"
#include "sys/box.h"
#include <pthread.h>
#include <time.h>
extern __typeof(box_work) box_work __attribute__((weak)); // single tests go without

enum { MOST_PLACES = 8, AGAIN = 600, SKEW = 600, MOST_ENTRIES = 1 << 20, MOST_KNOWN = 6000, UNHOLD = 8 }; // AGAIN: seconds until something is looked at, or tried, once more
#define LAST 253402300799 // the end of 9999

// ── The table that is made of a list ────────────────────────────
// Its head, its entries, the body of its FreshestCRL, and the certificates from whoever has signed it up to the root
typedef struct { u8 n, serial[21], reason, none; i64 when; } Entry; // in the order of their first bytes; each serial once
typedef struct {
    char mark[4];
    u32 n;
    i64 from, to;
    u32 fresh_at, fresh_n, signer_n; // fresh_at: where it stands in the list, as the box says
    u16 reasons;
    u8 people, authorities, here, delta;
    u8 doubled;             // a certificate stands on it twice: it is believed about those, but not that all others are well
    u8 number[22], base[22]; // the first byte says how many follow
    u8 scope[16], none[3];
} Head;
static_assert(sizeof(Entry) == 32 && sizeof(Head) == 112);
enum { KEY = offsetof(Entry, reason) };

static int by_serial(const void *a, const void *b) { return memcmp(a, b, KEY); }
typedef struct { Buf out; u32 n; } Table;
static void put_entry(Der serial, i64 when, int reason, void *user) {
    Table *t = user;
    Entry e = {.n = (u8)serial.n, .reason = (u8)reason, .when = when};
    if (serial.n > sizeof e.serial || t->n > MOST_ENTRIES) return;
    memcpy(e.serial, serial.p, serial.n);
    buf_add(&t->out, &e, sizeof e);
    t->n++;
}
static void put_number(u8 out[22], Der v) { if (v.n > 21) return; out[0] = (u8)v.n; if (v.n) memcpy(out + 1, v.p, v.n); }
static Der get_number(const u8 v[22]) { return (Der){v + 1, v[0]}; }
static bool worse(const Entry *a, const Entry *b) { return smime_worse(a->reason, a->when, b->reason, b->when); }
static u32 each_once(Entry *v, u32 n, bool *doubled) { // sorted. Of two the worse
    u32 k = 0;
    for (u32 i = 0; i < n; i++) {
        if (!k || by_serial(&v[k - 1], &v[i])) { v[k++] = v[i]; continue; }
        *doubled = true;
        if (worse(&v[i], &v[k - 1])) v[k - 1] = v[i];
    }
    return k;
}
// In the box. In come three lengths and what they measure: CrlWant; then the list
void box_do_crl(const u8 *p, size_t n, Buf *out) {
    u32 len[3];
    Der part[3];
    if (n < sizeof len) return;
    memcpy(len, p, sizeof len);
    p += sizeof len, n -= sizeof len;
    for (int i = 0; i < 3; i++) {
        if (len[i] > n) return;
        part[i] = (Der){p, len[i]};
        p += len[i], n -= len[i];
    }
    Table t = {0};
    CrlHead h;
    Head head = {.mark = {'c', 'r', 'l', '2'}};
    buf_add(&t.out, &head, sizeof head);
    if (crl_read((Der){p, n}, &(CrlWant){part[0], part[1], part[2]}, &h, put_entry, &t) && t.n <= MOST_ENTRIES) {
        Entry *v = (Entry *)(void *)(t.out.p + sizeof head);
        bool doubled = false;
        if (t.n) qsort(v, t.n, sizeof *v, by_serial), t.n = each_once(v, t.n, &doubled);
        head.n = t.n, head.from = h.from, head.to = h.to, head.reasons = (u16)h.reasons;
        head.people = h.people, head.authorities = h.authorities, head.here = h.here, head.delta = h.delta, head.doubled = doubled;
        put_number(head.number, h.number), put_number(head.base, h.base);
        if (h.scope.n) { u8 is[32]; sha256(h.scope.p, h.scope.n, is); memcpy(head.scope, is, sizeof head.scope); }
        if (h.fresh.n) head.fresh_at = (u32)(h.fresh.p - p), head.fresh_n = (u32)h.fresh.n;
        memcpy(t.out.p, &head, sizeof head);
        buf_add(out, t.out.p, sizeof head + t.n * sizeof *v);
    }
    buf_free(&t.out);
}
// What a box says is believed only as far as this: a table of the right length, with times that exist
static bool head_sound(const Buf *b, Head *h, size_t behind) { // behind: so many bytes stand after the entries
    if (b->n < sizeof *h) return false;
    memcpy(h, b->p, sizeof *h);
    return !memcmp(h->mark, "crl2", 4) && h->n <= MOST_ENTRIES && b->n == sizeof *h + (size_t)h->n * sizeof(Entry) + behind && h->from >= 0 && h->from <= h->to && h->to <= LAST &&
           h->people <= 1 && h->authorities <= 1 && h->here <= 1 && h->delta <= 1 && h->doubled <= 1 && !(h->reasons & ~CRL_ALL) && h->number[0] <= 21 && h->base[0] <= 21;
}
static bool table_sound(const Buf *b, Head *h) {
    if (b->n < sizeof *h) return false;
    memcpy(h, b->p, sizeof *h);
    return h->fresh_n <= b->n && h->signer_n <= b->n && h->signer_n && head_sound(b, h, (size_t)h->fresh_n + h->signer_n);
}
static Der table_fresh(const Buf *b, const Head *h) { return (Der){(u8 *)b->p + b->n - h->signer_n - h->fresh_n, h->fresh_n}; }
static Der table_signer(const Buf *b, const Head *h) { return (Der){(u8 *)b->p + b->n - h->signer_n, h->signer_n}; }
static bool table_find(const Buf *b, const Head *h, Der serial, Entry *out) {
    Entry want = {.n = (u8)serial.n};
    if (serial.n > sizeof want.serial) return false;
    memcpy(want.serial, serial.p, serial.n);
    const char *hit = h->n ? bsearch(&want, b->p + sizeof *h, h->n, sizeof(Entry), by_serial) : NULL;
    if (!hit) return false;
    memcpy(out, hit, sizeof *out);
    return true;
}
static bool holds_now(const Head *h) { const i64 now = time(NULL); return h->from <= now + SKEW && now <= h->to + SKEW; }

// ── What is known ───────────────────────────────────────────────
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER; // of all that follows. Nothing is called under it
static const ListStore *lent;
static bool allowed;
typedef struct { char key[65]; double tried; bool came; int why; } Try; // of one list; why 0: it is on its way
static Vec(Try) tries;
// Of one certificate. path: the certificates up to the root, one after the other; certs, lists: what came along with the letter, as long as something is waited for
typedef Vec(u64) Hangs; // the first digits of their ids
typedef struct { char id[65]; Buf path, certs, lists; Withdrawn is; double until; bool looks, cut, stale; Hangs on; } Known; // stale: what is withdrawn has changed for one of those on which this answer hangs (on) // looks: a thread is at it
static Vec(Known) known;
static Vec(struct Held { char key[65]; Buf table; bool kept; }) tables; // the last ones that came, so that ten letters in a row do not read the disk ten times. And those that the disk or the keyring did not take: they stay, what lies there is older
static u32 arrivals; // lists that have come, or have not

static bool waits(const Known *k) { return k->looks || k->is.coming; }
static void known_drop(Known *k) { buf_free(&k->path), buf_free(&k->certs), buf_free(&k->lists), vec_free(&k->on); }
static Known *known_of(const char *id) { // mu is held
    for (int i = 0; i < known.n; i++) if (!strcmp(known.v[i].id, id)) return &known.v[i];
    if (known.n >= MOST_KNOWN) { // never one that a letter waits for, if there is another
        int at = 0;
        while (at < known.n && waits(&known.v[at])) at++;
        if (at == known.n) at = 0;
        known_drop(&known.v[at]);
        vec_del(&known, at);
    }
    Known k = {0};
    snprintf(k.id, sizeof k.id, "%.64s", id);
    vec_push(&known, k);
    return &known.v[known.n - 1];
}
static void known_said(Known *k, Withdrawn w) { k->is = w, k->looks = k->stale = false, k->until = now_s() + (w.to ? CLAMP(w.to + SKEW - time(NULL), 0, AGAIN) : AGAIN); } // mu is held
static Try *try_of(const char *key) { // mu is held
    for (int i = 0; i < tries.n; i++) if (!strcmp(tries.v[i].key, key)) return &tries.v[i];
    return NULL;
}
static void all_forgotten(void) { // mu is held
    for (int i = 0; i < known.n; i++) known_drop(&known.v[i]);
    known.n = tries.n = 0;
    for (int i = 0; i < tables.n; i++) buf_free(&tables.v[i].table);
    tables.n = 0;
}
static bool table_get(const ListStore *s, const char *key, Buf *b, Head *h) {
    b->n = 0;
    pthread_mutex_lock(&mu);
    for (int i = 0; i < tables.n && !b->n; i++) if (!strcmp(tables.v[i].key, key)) buf_add(b, tables.v[i].table.p, tables.v[i].table.n);
    pthread_mutex_unlock(&mu);
    if (b->n) return table_sound(b, h);
    return s->get(key, b) && table_sound(b, h);
}
static void table_hold(const char *key, const Buf *b, bool kept) { // the one that was here before goes in any case
    enum { KEPT = 4 };
    pthread_mutex_lock(&mu);
    int others = 0;
    for (int i = tables.n; i-- > 0;) if (!strcmp(tables.v[i].key, key) || (tables.v[i].kept && ++others >= KEPT)) buf_free(&tables.v[i].table), vec_del(&tables, i);
    if (!kept || b->n <= 1 << 20) {
        struct Held h = {.kept = kept};
        snprintf(h.key, sizeof h.key, "%s", key);
        buf_add(&h.table, b->p, b->n);
        vec_push(&tables, h);
    }
    pthread_mutex_unlock(&mu);
}

// ── Where the list is, and who may have signed it ───────────────
static void web_of(Der names, Buf *urls) { // the addresses on the web among them, one on each line
    DerItem it;
    int n = 0;
    urls->n = 0;
    while (names.n && der_next(&names, &it) && n < 4) {
        if (it.tag != 0x86 || it.body.n < 8 || it.body.n > 2000) continue;
        bool ok = true;
        for (size_t i = 0; i < it.body.n; i++) ok &= it.body.p[i] > 32 && it.body.p[i] < 127;
        char *url = xstrndup((const char *)it.body.p, it.body.n);
        if (ok && (str_istarts(url, "http://") || str_istarts(url, "https://"))) buf_fmt(urls, "%s%s", n++ ? "\n" : "", url);
        free(url);
    }
}
typedef struct { // of one look at a certificate
    const ListStore *s;
    Ders certs, lists;      // what came along with a letter and may be needed on the way
    StoredCerts store; bool stored; // the certificates that lie here, read when they are wanted
    Der root;               // whoever signs a list has to come from the same one, RFC 5280, 6.3.3 (f)
    Der busy[8]; int depth; // looked at just now, one because of the other
    bool mute;              // nobody is asked anything
    Hangs on;               // every certificate that was looked at for this answer
    bool cut;               // there was more than is looked at. What was left out may have said that it was withdrawn, so nothing is good
} Look;
static Der one_of(Der all) { DerItem it; return der_next(&all, &it) ? it.whole : (Der){0}; }
static Der buf_der(const Buf *b) { return (Der){(const u8 *)b->p, b->n}; }
static bool same(Der a, Der b) { return a.n == b.n && (!a.n || !memcmp(a.p, b.p, a.n)); }
typedef Vec(Buf) Ways; // each: a certificate with that name, and those above it up to the root
static void ways_free(Ways *w) { for (int i = 0; i < w->n; i++) buf_free(&w->v[i]); vec_free(w); }
static void add_way(Ways *out, const Der *path, int steps) {
    Buf b = {0};
    for (int i = 0; i < steps; i++) buf_add(&b, path[i].p, path[i].n);
    vec_push(out, b);
}
static bool may_vouch(const Cert *c) { return c->is_ca || (c->key_usage >= 0 && c->key_usage & (KU_CRL | KU_CERTS)); }
// The checking of a chain looks at 64 certificates at most, and there may be more here: only those by whom one of them may have been issued
void smime_chain(Der leaf, const Der *certs, int n, const StoredCerts *store, Ders *out) {
    enum { MOST = 64 };
    vec_push(out, leaf);
    for (int at = 0; at < out->n && out->n < MOST; at++) {
        Cert c, up;
        if (!cert_parse(out->v[at].p, out->v[at].n, &c)) continue;
        for (int i = 0; i < store->n + n && out->n < MOST; i++) {
            if (i >= store->n && !cert_parse(certs[i - store->n].p, certs[i - store->n].n, &up)) continue;
            const Cert *x = i < store->n ? &store->v[i].c : &up;
            bool there = !cert_same_name(x->subject, c.issuer);
            for (int k = 0; k < out->n && !there; k++) there = same(out->v[k], x->whole);
            if (!there) vec_push(out, x->whole);
        }
    }
}
// above: the certificates over the one in question. An authority may have several keys, one for its lists too; or somebody else keeps them for it
static void signers_of(Look *l, Der by, const Der *above, int steps, Der last, Ways *out) {
    enum { MOST = 32 };
    Cert c;
    if (cert_parse(above[0].p, above[0].n, &c) && cert_same_name(c.subject, by)) add_way(out, above, steps);
    if (!l->stored) smime_store_load(&l->store), l->stored = true;
    Ders pool = {0}, all = {0};
    DerItem it;
    while (last.n && der_next(&last, &it)) vec_push(&pool, it.whole); // who has signed the last one
    for (int i = 0; i < steps; i++) vec_push(&pool, above[i]);
    for (int i = 0; i < l->certs.n; i++) vec_push(&pool, l->certs.v[i]);
    for (int i = 0; i < l->store.n; i++) if (may_vouch(&l->store.v[i].c)) vec_push(&pool, l->store.v[i].c.whole);
    for (int i = 0; i < pool.n && out->n < MOST; i++) {
        if (!cert_parse(pool.v[i].p, pool.v[i].n, &c) || !cert_same_name(c.subject, by) || (c.key_usage >= 0 && !(c.key_usage & KU_CRL))) continue;
        bool twice = false;
        for (int k = 0; k < out->n; k++) twice |= same(one_of(buf_der(&out->v[k])), c.whole);
        if (twice) continue;
        Der path[CERT_PATH];
        int why, n;
        all.n = 0;
        smime_chain(c.whole, pool.v, pool.n, &(StoredCerts){0}, &all);
        if (!cert_check_path(all.v, all.n, time(NULL), &why, path, &n) && n && same(path[n - 1], l->root)) add_way(out, path, n);
    }
    l->cut |= out->n == MOST;
    vec_free(&pool), vec_free(&all);
}
static void key_of(const Look *l, const CrlWant *want, Der up_key, bool delta, char key[65]) {
    const Der parts[] = {want->by, want->of, want->names, up_key, l->root};
    Hash h;
    u8 is[32];
    hash_init(&h, 256);
    hash_add(&h, delta ? "D" : "C", 1);
    for (int i = 0; i < COUNT(parts); i++) hash_add(&h, &(u64){parts[i].n}, 8), hash_add(&h, parts[i].p, parts[i].n);
    hash_end(&h, is);
    pgp_hex_of(is, 32, key, 65);
}

// ── A list has come ─────────────────────────────────────────────
enum { FINE, NOT_LOADED, NO_USE, TOO_OLD, ELSEWHERE, NO_SIGNER, NO_CHAIN, NO_LIST, EXPIRED, NO_NOTE, TOO_MANY };
static_assert((int)NO_NOTE == (int)LISTS_NO_NOTE);
const char *smime_list_why(const Withdrawn *w) {
    static const char *const words[] = {[NOT_LOADED] = "The issuer’s list could not be loaded.", [NO_USE] = "The issuer’s list cannot be used.", [TOO_OLD] = "The issuer’s list is out of date.",
                                        [ELSEWHERE] = "The issuer keeps its list where Fosta cannot look.", [NO_SIGNER] = "Someone else keeps the list for the issuer, and their certificate is not here.",
                                        [NO_CHAIN] = "It does not lead to an authority that this computer trusts, so there is nobody to ask.", [NO_LIST] = "The issuer publishes no list.", [EXPIRED] = "It has expired, and issuers no longer say it of such a one.",
                                        [NO_NOTE] = "What was noted about it on this computer cannot be read.", [TOO_MANY] = "There are more lists than Fosta looks at."};
    return words[w->why] ? tr(words[w->why]) : "";
}
// Who has signed it, and then what stands in it
static bool table_make(Der list, const CrlWant *want, const Der *ways, int n, Buf *out, Head *h) {
    Der tbs;
    Cert c;
    for (int i = 0; i < n; i++) {
        const Der who = one_of(ways[i]);
        if (!cert_parse(who.p, who.n, &c) || !crl_signed(list, &c, &tbs)) continue;
        Buf in = {0};
        buf_add(&in, (u32[]){(u32)want->by.n, (u32)want->of.n, (u32)want->names.n}, 12);
        buf_add(&in, want->by.p, want->by.n), buf_add(&in, want->of.p, want->of.n), buf_add(&in, want->names.p, want->names.n), buf_add(&in, tbs.p, tbs.n);
        out->n = 0;
        bool ok = box_work && box_work(JOB_CRL, in.p, in.n, 10, out) && head_sound(out, h, 0) && h->from <= time(NULL) + SKEW && h->fresh_n <= tbs.n && h->fresh_at <= tbs.n - h->fresh_n;
        buf_free(&in);
        if (!ok) return false;
        buf_add(out, tbs.p + h->fresh_at, h->fresh_n); // our own bytes, which the issuer has signed
        buf_add(out, ways[i].p, ways[i].n);
        h->fresh_at = 0, h->signer_n = (u32)ways[i].n;
        memcpy(out->p, h, sizeof *h);
        return table_sound(out, h);
    }
    return false;
}
static void put_part(Buf *b, Der d) { buf_add(b, &(u32){(u32)d.n}, 4); buf_add(b, d.p, d.n); }
static Der get_part(Der *d) {
    u32 n;
    if (d->n < 4) return *d = (Der){0};
    memcpy(&n, d->p, 4);
    d->p += 4, d->n -= 4;
    if (n > d->n) return *d = (Der){0};
    const Der out = {d->p, n};
    d->p += n, d->n -= n;
    return out;
}
static _Thread_local u64 mine; // the one that this thread is looking at: what comes out goes into its answer anyway
static void looks_again(bool off);
static bool list_came(const void *p, size_t n, const void *about, size_t about_n) { // on a thread of the web. about: as list_fetch has written it
    Der rest = {about, about_n};
    const char *key = (const char *)get_part(&rest).p;
    CrlWant want = {.by = get_part(&rest)};
    want.of = get_part(&rest), want.names = get_part(&rest);
    Ders ways = {0};
    while (rest.n) vec_push(&ways, get_part(&rest));
    pthread_mutex_lock(&mu);
    const ListStore *s = lent;
    pthread_mutex_unlock(&mu);
    Buf der = {0}, table = {0};
    int why = p ? NO_USE : NOT_LOADED;
    const char *at = p;
    Head h;
    Der list = {p, n};
    if (p && n && *(const u8 *)p != 0x30) list = pem_next(&at, at + n, "X509 CRL", &der) ? buf_der(&der) : (Der){0};
    if (p && s && table_make(list, &want, ways.v, ways.n, &table, &h)) {
        why = holds_now(&h) ? FINE : TOO_OLD; // of use still for what stands on it
        table_hold(key, &table, s->put(key, table.p, table.n));
    }
    buf_free(&der), buf_free(&table), vec_free(&ways);
    pthread_mutex_lock(&mu);
    Try *t = try_of(key);
    if (!p && t && t->came) why = NO_USE;
    if (t && p) t->came = true;
    const bool over = !p || why != NO_USE; // else the next address is asked first
    arrivals += over;
    if (t && over) t->why = why ? why : TOO_OLD; // a good list is found before anybody looks here, as long as it holds
    pthread_mutex_unlock(&mu);
    if (!over) return false;
    log_msg("crl: %s", why ? "none that is of use" : "a new list");
    looks_again(false);
    if (s) s->news();
    return true;
}

// ── Looking ─────────────────────────────────────────────────────
typedef struct { // what the lists have said so far about one certificate
    Memo rec;     // all that was said against it, and when not: it is joined to what is known already
    bool coming, off;
    bool unsure;  // something speaks against it, or somebody is to be heard who was not
    bool behind;  // the complete list that is here is not the newest one: a delta was made for a later one
    i64 of, to;   // the day of the oldest list that was needed; when the first of them ends
    int covered;  // the reasons of which it is known that it was not withdrawn for them
    int why, unsure_why;
    Withdrawn signer; // of whoever has signed the lists
} Said;
static Withdrawn look_path(Look *l, const Der *path, int steps);
static int weight(ListSays is) { // which of several certificates, one above the other, has the word: whatever is not known goes before what is good
    static const int w[] = {[LIST_GOOD] = 0, [LIST_ITSELF] = 0, [LIST_OFF] = 1, [LIST_NOWHERE] = 2, [LIST_OVER] = 3, [LIST_NONE] = 4, [LIST_UNSURE] = 5, [LIST_COMING] = 6, [LIST_WITHDRAWN] = 7};
    return w[is];
}
static bool not_known(ListSays is) { return is == LIST_NONE || is == LIST_NOWHERE || is == LIST_OVER || is == LIST_UNSURE; }
i64 smime_list_left(const Withdrawn *w) { return w->to + SKEW - time(NULL); }
// What follows from it. The one place that says "nothing speaks against it": whatever is not named here has to be asked
ListsMean lists_mean(const Withdrawn *w) {
    if (w->is == LIST_WITHDRAWN) return LISTS_GONE;
    if (w->coming || w->is == LIST_COMING) return LISTS_WAIT;
    if (w->is == LIST_OFF) return LISTS_CLEAR;                  // the person has said that nobody is to look
    if (w->is == LIST_ITSELF && !w->unsure) return LISTS_CLEAR; // there is nobody who could withdraw it, and he has brought it in himself
    if (w->is == LIST_GOOD && w->to && smime_list_left(w) < 0) return LISTS_WAIT; // one of the lists has run out since: it is looked for a new one
    if (w->is == LIST_GOOD && !w->unsure) return LISTS_CLEAR;   // every one up to the root is on no list
    if (w->is == LIST_NOWHERE && w->asked) return LISTS_KNOWN;  // nobody will ever be able to say it, and she knows that of this certificate and this chain
    return LISTS_ASK;
}
// The table of a list on the web. False: it is not here, or only an old one is, and *said tells what becomes of that
static bool table_of(Look *l, const CrlWant *want, const char *urls, const Cert *up, const Der *above, int steps, bool delta, bool fetch, bool renew, Said *said, Buf *table, Head *h) { // renew: there is a newer one than the one that lies here
    char key[65];
    key_of(l, want, up->spki, delta, key);
    const bool here = table_get(l->s, key, table, h);
    if (!here) table->n = 0;
    if (here && holds_now(h) && !renew) return true;
    if (!fetch) return false;
    pthread_mutex_lock(&mu);
    Try *t = try_of(key);
    const bool lately = t && now_s() - t->tried < AGAIN, coming = lately && !t->why, may = allowed;
    if (lately && t->why) said->why = t->why;
    pthread_mutex_unlock(&mu);
    if (coming) { said->coming = true; return false; }
    if (lately) return false;
    if (!may) { said->off = true; return false; }
    if (l->mute) return false;
    Ways ways = {0};
    signers_of(l, want->by, above, steps, here ? table_signer(table, h) : (Der){0}, &ways);
    if (!ways.n) { said->why = NO_SIGNER; return false; } // it could not be believed, so nobody is asked
    pthread_mutex_lock(&mu);
    t = try_of(key);
    const bool go = !t || t->why;
    if (go) {
        if (!t && tries.n >= MOST_KNOWN) vec_del(&tries, 0);
        if (!t) { vec_push(&tries, (Try){0}); t = &tries.v[tries.n - 1]; }
        *t = (Try){.tried = now_s()};
        memcpy(t->key, key, sizeof t->key);
    }
    pthread_mutex_unlock(&mu);
    said->coming = true;
    if (go) {
        Buf about = {0};
        put_part(&about, (Der){(const u8 *)key, sizeof key}), put_part(&about, want->by), put_part(&about, want->of), put_part(&about, want->names);
        for (int i = 0; i < ways.n; i++) put_part(&about, buf_der(&ways.v[i]));
        l->s->fetch(urls, about.p, about.n, list_came);
        buf_free(&about);
    }
    ways_free(&ways);
    return false;
}
// May this delta be laid over that list? (6.3.3 (c), 5.2.4) Of the same scope, by the same key, and none missing between the two
static int by_number(Der a, Der b) {
    while (a.n && !*a.p) a.p++, a.n--;
    while (b.n && !*b.p) b.p++, b.n--;
    return a.n != b.n ? (a.n > b.n) - (a.n < b.n) : a.n ? memcmp(a.p, b.p, a.n) : 0;
}
static bool goes_with(const Buf *base, const Head *h, const Buf *delta, const Head *d) {
    Cert a, b;
    const Der x = one_of(table_signer(base, h)), y = one_of(table_signer(delta, d));
    return d->delta && !h->delta && holds_now(d) && h->number[0] && d->number[0] && by_number(get_number(d->base), get_number(h->number)) <= 0 && by_number(get_number(h->number), get_number(d->number)) < 0 &&
           !memcmp(h->scope, d->scope, sizeof h->scope) && cert_parse(x.p, x.n, &a) && cert_parse(y.p, y.n, &b) && same(a.spki, b.spki);
}
typedef struct { Buf table; Head h; } Given;
typedef Vec(Given) Givens; // the lists that came along, those by one name that may speak about this certificate
typedef struct { bool on; Entry e; i64 of; u8 last[22]; bool doubled; } Changed; // what a list and its deltas say together; last: the number of the newest delta
// One delta more: the newest has the word. This is about what is only for now; for good it counts wherever it stands, see by_itself
static void lay_over(const Buf *delta, const Head *d, Der serial, const Entry *was, Changed *c) { // it goes with the list
    Entry x;
    c->doubled |= d->doubled;
    if (c->last[0] && by_number(get_number(d->number), get_number(c->last)) <= 0) return;
    memcpy(c->last, d->number, sizeof c->last), c->of = d->from;
    if (table_find(delta, d, serial, &x)) c->on = x.reason != UNHOLD, c->e = x;
    else if (was) c->on = true, c->e = *was; // it says nothing: as it stands in the list
    else c->on = false;
}
// Whoever has signed it may have been withdrawn himself. Those on the way up are looked at anyway
static bool signer_fine(Look *l, const Der *path, int i, int steps, const Buf *t, const Head *h, Said *said) {
    const Der signer = table_signer(t, h);
    for (int k = i + 1; k < steps; k++) if (same(path[k], one_of(signer))) return true;
    Der way[CERT_PATH], d = signer;
    DerItem it;
    int n = 0;
    while (n < CERT_PATH && d.n && der_next(&d, &it)) way[n++] = it.whole;
    const Withdrawn w = look_path(l, way, n);
    said->coming |= w.coming;
    if (w.is == LIST_WITHDRAWN) { if (!said->why) said->why = NO_USE; return false; }
    if (w.to && (!said->to || w.to < said->to)) said->to = w.to; // when his own list ends, nobody knows whether he may still sign this one
    if (weight(w.is) > weight(said->signer.is)) said->signer = w;
    return true;
}
static void doubt(Said *said, int why) { said->unsure = true; if (!said->unsure_why) said->unsure_why = why; }
// What a list says of this certificate whatever it is good for otherwise: for another place, for others only, run out, a delta to a list that is not here.
// 6.3.3 lets none of these say that a certificate is good. But the issuer has signed that this one was withdrawn, and "an entry MUST NOT be removed from
// the CRL until it appears on one regularly scheduled CRL issued beyond the revoked certificate's validity period" (3.3): so for good it is that, on
// whatever list it stands. On hold it is for the reasons that this list knows of, until a newer one that knows of them says something else
static int reasons_of(const Head *h) { return h->reasons ? h->reasons : CRL_ALL; }
static u64 short_number(const u8 v[22]) { // 0: none, or one that does not fit
    Der d = get_number(v);
    u64 n = 0;
    while (d.n && !*d.p) d.p++, d.n--;
    for (size_t i = 0; i < d.n; i++) n = n << 8 | d.p[i];
    return d.n > 8 ? 0 : n;
}
static void word(Said *said, const Head *h, i64 of, const u8 number[22], int reasons, i64 since) { u32 scope; memcpy(&scope, h->scope, 4); memo_word(&said->rec, of, short_number(number), scope, reasons, since); }
static void by_itself(const Buf *t, const Head *h, Der serial, bool fits, Said *said) { // fits: what it says about a hold is heard together with the lists that go with it
    Entry e;
    if (!table_find(t, h, serial, &e) || e.reason == UNHOLD) return;
    if (e.reason != HOLD) memo_gone(&said->rec, e.when, e.reason, h->from);
    else if (!fits) word(said, h, h->from, h->number, reasons_of(h), CLAMP(e.when, 1, LAST));
}
// A delta that is good itself and cannot be laid over the list that is here. "A complete CRL and a delta CRL MAY be combined if ... the CRL number of the complete
// CRL is equal to or greater than the BaseCRLNumber specified in the delta CRL" and it "is less than the CRL number of the delta CRL" (5.2.4). Older than the list,
// or about others only, it has nothing to add. Otherwise something has changed that we do not know
static void left_over(const Cert *c, const Head *h, const Head *d, Said *said) {
    if (!d->delta) { doubt(said, NO_USE); return; } // something else stands where the delta should be
    if (!holds_now(d) || (c->is_ca ? d->people : d->authorities)) return;
    if (h->number[0] && d->number[0] && by_number(get_number(d->number), get_number(h->number)) <= 0) return;
    const bool behind = h->number[0] && by_number(get_number(d->base), get_number(h->number)) > 0;
    doubt(said, behind ? TOO_OLD : NO_USE);
    said->behind |= behind;
}
// What one complete list says, with what has changed since
static void hear(Look *l, const Cert *c, const Cert *up, const Der *path, int i, int steps, const CrlWant *want, int reasons, bool may_clear, const Buf *t, const Head *h, const Givens *given, Said *said) {
    if (!signer_fine(l, path, i, steps, t, h, said)) return;
    const bool fits = !h->delta && h->here && !(c->is_ca ? h->people : h->authorities);
    by_itself(t, h, c->serial, fits, said);
    if (!fits) { if (!said->why) said->why = NO_USE; return; }
    const bool now = holds_now(h);
    Entry was = {0};
    Changed is = {.on = table_find(t, h, c->serial, &was), .of = h->from, .doubled = h->doubled};
    is.on &= was.reason != UNHOLD; // that means something only in a delta
    const Entry *base = is.on ? &was : NULL;
    if (base) is.e = was;
    i64 to = h->to;
    if (now) {
        bool laid = false; // a delta that somebody brought along
        for (int k = 0; k < given->n; k++) {
            const Given *g = &given->v[k];
            if (!g->h.delta) continue;
            if (goes_with(t, h, &g->table, &g->h)) lay_over(&g->table, &g->h, c->serial, base, &is), to = MIN(to, g->h.to), laid = true; else left_over(c, h, &g->h, said);
        }
        const bool ask = c->not_after >= time(NULL);
        CrlPlace place = {0};
        Buf urls = {0}, dt = {0};
        for (int from = 0; from < 2; from++) { // the certificate says where the deltas are, or the list does
            Der places = from ? table_fresh(t, h) : c->fresh;
            for (int k = 0; crl_place(&places, from ? want->by : c->issuer, &place); k++) {
                if (k == MOST_PLACES) { doubt(said, TOO_MANY); break; }
                Head d;
                web_of(buf_der(&place.names), &urls);
                if (!urls.n) { if (ask && !laid) doubt(said, ELSEWHERE); continue; }
                const CrlWant that = {place.by.n ? place.by : want->by, want->of, buf_der(&place.names)};
                const int why = said->why;
                const bool coming = said->coming, off = said->off;
                said->why = 0, said->coming = said->off = false;
                const bool there = table_of(l, &that, urls.p, up, path + i + 1, steps - i - 1, true, ask, false, said, &dt, &d);
                if (dt.n && signer_fine(l, path, i, steps, &dt, &d, said)) {
                    by_itself(&dt, &d, c->serial, goes_with(t, h, &dt, &d), said);
                    if (goes_with(t, h, &dt, &d)) lay_over(&dt, &d, c->serial, base, &is), to = MIN(to, d.to); else left_over(c, h, &d, said);
                }
                // The issuer says that there is something newer. What was withdrawn since would stand on it
                if (!there && ask && !said->coming && !said->off) doubt(said, said->why ? said->why : NOT_LOADED);
                said->why = why, said->coming |= coming, said->off |= off;
            }
        }
        buf_free(&place.names), buf_free(&urls), buf_free(&dt);
    }
    if (is.on) { if (is.e.reason == HOLD) word(said, h, is.of, is.last[0] ? is.last : h->number, reasons_of(h), CLAMP(is.e.when, 1, LAST)); return; } // for good: by_itself has said it
    if (may_clear && !is.doubled && c->not_after >= h->from) word(said, h, is.of, is.last[0] ? is.last : h->number, h->reasons, 0); // also out of date: that day it was not on hold
    if (!now || is.doubled || c->not_after < h->from) { if (!said->why) said->why = now ? NO_USE : TOO_OLD; if (is.doubled) doubt(said, NO_USE); return; }
    if (!may_clear) return;
    if (!said->to || to < said->to) said->to = to;
    if (!said->covered || is.of < said->of) said->of = is.of;
    said->covered |= h->reasons & reasons;
}
static Withdrawn look_one(Look *l, const Der *path, int i, int steps) {
    Cert c, up;
    if (!cert_parse(path[i].p, path[i].n, &c) || !cert_parse(path[i + 1].p, path[i + 1].n, &up)) return (Withdrawn){.is = LIST_UNSURE, .why = NO_USE};
    const i64 now = time(NULL);
    Said said = {.signer.is = LIST_GOOD};
    Der places = c.places;
    CrlPlace place = {0};
    Buf urls = {0}, table = {0};
    bool web = false, last = false;
    for (Der d = places; !web && crl_place(&d, c.issuer, &place);) web_of(buf_der(&place.names), &urls), web = urls.n;
    if (l->cut) doubt(&said, TOO_MANY);
    for (int k = 0; !last; k++) {
        const bool another = crl_place(&places, c.issuer, &place);
        if (another && k == MOST_PLACES) doubt(&said, TOO_MANY);
        if (k == MOST_PLACES || !another) { // at last any list of the issuer himself, as far as one is here (6.3.3, at its end)
            last = true;
            place.names.n = 0, place.by = (Der){0}, place.reasons = CRL_ALL;
            const size_t at = smime_der_open(&place.names, 0xA4);
            buf_add(&place.names, c.issuer.p, c.issuer.n);
            smime_der_close(&place.names, at);
        }
        const CrlWant want = {place.by.n ? place.by : c.issuer, c.issuer, buf_der(&place.names)};
        web_of(want.names, &urls);
        Givens given = {0};
        Ways ways = {0};
        for (int n = 0; n < l->lists.n; n++) {
            Der by;
            if (!crl_issuer(l->lists.v[n], &by) || !cert_same_name(by, want.by)) continue;
            if (!ways.n) signers_of(l, want.by, path + i + 1, steps - i - 1, (Der){0}, &ways);
            Ders w = {0};
            for (int m = 0; m < ways.n; m++) vec_push(&w, buf_der(&ways.v[m]));
            Given g = {0};
            if (table_make(l->lists.v[n], &want, w.v, w.n, &g.table, &g.h)) vec_push(&given, g); else { buf_free(&g.table); if (!said.why) said.why = NO_USE; }
            vec_free(&w);
        }
        Head h;
        table.n = 0;
        // Another place is asked when this one gave nothing, or not all; what is here already is heard in any case
        const bool ask = c.not_after >= now && !said.coming && said.covered != CRL_ALL && !(said.rec.when && smime_gravity(said.rec.reason) == 3);
        if (urls.n) table_of(l, &want, urls.p, &up, path + i + 1, steps - i - 1, false, ask, false, &said, &table, &h);
        said.behind = false;
        if (table.n) hear(l, &c, &up, path, i, steps, &want, place.reasons, true, &table, &h, &given, &said);
        if (said.behind && ask) table_of(l, &want, urls.p, &up, path + i + 1, steps - i - 1, false, true, true, &said, &table, &h); // it has run out before its time
        // One that the letter brought along says that a certificate was withdrawn, whatever is here already: it may be newer. That it was not only where the
        // certificate names no address: a thief would send the last good one
        for (int n = 0; n < given.n; n++) hear(l, &c, &up, path, i, steps, &want, place.reasons, !web, &given.v[n].table, &given.v[n].h, &given, &said);
        for (int n = 0; n < given.n; n++) buf_free(&given.v[n].table);
        vec_free(&given);
        ways_free(&ways);
    }
    buf_free(&place.names), buf_free(&urls), buf_free(&table);
    if (l->cut) doubt(&said, TOO_MANY); // found out on the way
    Withdrawn w = {.is = LIST_NOWHERE, .coming = said.coming, .of = said.of, .to = said.to, .why = NO_LIST};
    if (said.coming) w.is = LIST_COMING;
    else if (said.covered == CRL_ALL && !said.unsure) w.is = LIST_GOOD, w.why = 0;
    else if (c.not_after < now) w.is = LIST_OVER, w.why = EXPIRED;
    else if (said.off) w.is = LIST_OFF;
    else if (said.unsure) w.is = LIST_UNSURE, w.why = said.unsure_why;
    else if (said.why || said.covered) w.is = LIST_UNSURE, w.why = said.why ? said.why : NO_USE;
    else if (c.places.n) w.is = LIST_UNSURE, w.why = ELSEWHERE;
    if (w.is == LIST_GOOD && weight(said.signer.is)) { const Withdrawn a = said.signer; w.is = a.is, w.why = a.why, memcpy(w.authority, a.authority, sizeof w.authority); }
    // What was found out once is kept beside the certificate. Then it holds without a line, and when the list has long forgotten an expired one
    char id[65];
    smime_cert_id(c.whole, id);
    vec_push(&l->on, hash_str(id));
    return smime_store_settle(id, &said.rec, w);
}
// Of several that were withdrawn, one above the other, the worst has the word: a signature may still count if only one of them was replaced
static bool outweighs(const Withdrawn *a, const Withdrawn *b) {
    if (a->is != LIST_WITHDRAWN || b->is != LIST_WITHDRAWN) return weight(a->is) > weight(b->is);
    return smime_worse(a->reason, a->when, b->reason, b->when);
}
static Withdrawn look_path(Look *l, const Der *path, int steps) {
    Withdrawn all = {.is = LIST_GOOD}; // nobody to look at: a root
    bool coming = false, unsure = false;
    i64 to = 0;
    for (int i = 0; i + 1 < steps; i++) {
        bool busy = l->depth == COUNT(l->busy);
        for (int k = 0; k < l->depth; k++) busy |= same(l->busy[k], path[i]);
        if (busy) continue; // its list is what has led here, and has the word about it
        l->busy[l->depth++] = path[i];
        Withdrawn w = look_one(l, path, i, steps);
        l->depth--;
        Cert c;
        if (i && !*w.authority && cert_parse(path[i].p, path[i].n, &c)) snprintf(w.authority, sizeof w.authority, "%.190s", c.name);
        coming |= w.coming, unsure |= w.unsure || not_known(w.is);
        if (w.to && (!to || w.to < to)) to = w.to;
        if (!i || outweighs(&w, &all)) all = w;
    }
    all.coming = coming, all.unsure = unsure, all.to = to;
    return all;
}
static void chain_of(const Der *path, int steps, char out[33]) {
    Hash h;
    u8 is[32];
    hash_init(&h, 256);
    for (int i = 0; i < steps; i++) hash_add(&h, &(u64){path[i].n}, 8), hash_add(&h, path[i].p, path[i].n);
    hash_end(&h, is);
    pgp_hex_of(is, 16, out, 33);
}
static void join(Buf *b, const Ders *v) { b->n = 0; for (int i = 0; i < v->n; i++) buf_add(b, v->v[i].p, v->v[i].n); }
static void part(Ders *v, const Buf *b) { DerItem it; for (Der d = buf_der(b); d.n && der_next(&d, &it);) vec_push(v, it.whole); }
static Look look_with(const Der *path, int steps, const Der *certs, int n_certs, const Der *lists, int n_lists) {
    enum { MOST_CERTS = 64, MOST_LISTS = 16, MOST_BYTES = 1 << 20 }; // of one letter
    Look l = {.root = steps ? path[steps - 1] : (Der){0}};
    for (int i = 0; i < MIN(n_certs, MOST_CERTS); i++) vec_push(&l.certs, certs[i]);
    size_t bytes = 0;
    for (int i = 0; i < MIN(n_lists, MOST_LISTS); i++) if ((bytes += lists[i].n) <= MOST_BYTES) vec_push(&l.lists, lists[i]);
    l.cut = n_certs > MOST_CERTS || n_lists > MOST_LISTS || bytes > MOST_BYTES;
    return l;
}
void smime_list_hear(const Der *path, int steps, const Der *certs, int n_certs, const Der *lists, int n_lists) {
    Look l = look_with(path, steps, certs, n_certs, lists, n_lists);
    l.mute = true;
    pthread_mutex_lock(&mu);
    l.s = lent;
    pthread_mutex_unlock(&mu);
    if (l.s && steps > 1 && l.lists.n) look_path(&l, path, steps);
    vec_free(&l.certs), vec_free(&l.lists), vec_free(&l.on);
    smime_store_free(&l.store);
}
static Withdrawn list_look(const Der *path, int steps, const Der *certs, int n_certs, const Der *lists, int n_lists, bool cut, bool mute) { // cut: when it was looked at first something was left out already
    Withdrawn all;
    Look l = look_with(path, steps, certs, n_certs, lists, n_lists);
    l.cut |= cut, l.mute = mute;
    cut = l.cut;
again:
    all = (Withdrawn){0};
    pthread_mutex_lock(&mu);
    l.s = lent;
    const u32 before = arrivals;
    pthread_mutex_unlock(&mu);
    if (!l.s || steps < 2) goto out;
    l.depth = 0, l.on.n = 0;
    char id[65];
    smime_cert_id(path[0], id);
    mine = mute ? 0 : hash_str(id);
    all = look_path(&l, path, steps);
    mine = 0;
    chain_of(path, steps, all.chain);
    all.asked = all.is == LIST_NOWHERE && smime_store_asked(id, all.chain, false);
    pthread_mutex_lock(&mu);
    if (all.coming && arrivals != before) { pthread_mutex_unlock(&mu); goto again; } // it was quicker than we: nobody would tell of it any more
    if (!allowed && !all.coming && all.is != LIST_GOOD) { all.unsure = false; if (all.is != LIST_WITHDRAWN) all.is = LIST_OFF; }
    Known *k = known_of(id);
    if (mute) { // what came out is for whoever asked. If it is not what stands here, somebody has to look who may ask the web
        k->stale |= lists_mean(&all) != lists_mean(&k->is);
        if (k->stale) k->until = 0;
        pthread_mutex_unlock(&mu);
        goto out;
    }
    const Hangs before_on = k->on; // l gives it back
    k->on = l.on, l.on = before_on;
    Buf way = {0};
    join(&way, &(Ders){(Der *)path, steps, steps});
    Buf old[3] = {k->path, k->certs, k->lists}; // they may be what we were given
    k->path = way, k->certs = k->lists = (Buf){0}, k->cut = cut;
    if (all.coming || all.is == LIST_OFF) join(&k->certs, &l.certs), join(&k->lists, &l.lists);
    else buf_free(&k->path); // it is needed only to look once more
    const bool other = k->is.is && !k->is.coming && lists_mean(&k->is) != lists_mean(&all); // a letter that lies open may have the answer of before
    known_said(k, all);
    pthread_mutex_unlock(&mu);
    for (int i = 0; i < 3; i++) buf_free(&old[i]);
    if (other) l.s->news();
out:
    vec_free(&l.certs), vec_free(&l.lists), vec_free(&l.on);
    smime_store_free(&l.store);
    return all;
}
Withdrawn smime_list_look(const Der *path, int steps, const Der *certs, int n_certs, const Der *lists, int n_lists) { return list_look(path, steps, certs, n_certs, lists, n_lists, false, false); }
Withdrawn smime_list_without(const Cert *c) {
    Withdrawn w = {0};
    char id[65];
    smime_cert_id(c->whole, id);
    pthread_mutex_lock(&mu);
    const bool looks = lent, may = allowed;
    pthread_mutex_unlock(&mu);
    if (!looks) return w;
    if (cert_same_name(c->issuer, c->subject) && cert_verify_sig(c, c)) w.is = LIST_ITSELF;
    else if (!may) w.is = LIST_OFF;
    else w.is = LIST_UNSURE, w.why = NO_CHAIN, w.unsure = true;
    w = smime_store_settle(id, &(Memo){0}, w); // it may have been found out when there was a way
    pthread_mutex_lock(&mu);
    known_said(known_of(id), w);
    pthread_mutex_unlock(&mu);
    return w;
}
Withdrawn smime_list_again(const StoredCert *s, const Looked *at) { return at->steps < 2 ? smime_list_without(&s->c) : list_look(at->path, at->steps, NULL, 0, NULL, 0, false, true); }
void smime_list_stale(const char *id) {
    const u64 it = hash_str(id);
    bool any = false;
    pthread_mutex_lock(&mu);
    const ListStore *s = lent;
    for (int i = 0; i < known.n; i++) for (int k = 0; k < known.v[i].on.n; k++) if (known.v[i].on.v[k] == it && !known.v[i].stale && hash_str(known.v[i].id) != mine) known.v[i].stale = any = true, known.v[i].until = 0;
    pthread_mutex_unlock(&mu);
    if (any && s) s->news();
}
Withdrawn smime_list_look_stored(const StoredCerts *all, const StoredCert *s, Looked *at) {
    Ders v = {0};
    Der path[CERT_PATH];
    int steps, why;
    smime_chain(s->c.whole, NULL, 0, all, &v);
    const char *no = cert_check_path(v.v, v.n, time(NULL), &why, path, &steps);
    if (at) *at = (Looked){.steps = no ? 0 : steps}, memcpy(at->path, path, sizeof path);
    const Withdrawn w = no || steps < 2 ? smime_list_without(&s->c) : smime_list_look(path, steps, NULL, 0, NULL, 0);
    vec_free(&v);
    return w;
}
// Those of which this was known, once more: the path is the one that was checked
static Withdrawn list_look(const Der *path, int steps, const Der *certs, int n_certs, const Der *lists, int n_lists, bool cut, bool mute);
static void looks_again(bool off) { // off: those that nobody was asked about; else those that wait
    Vec(Known) them = {0};
    pthread_mutex_lock(&mu);
    for (int i = 0; i < known.n; i++) if ((off ? known.v[i].is.is == LIST_OFF : known.v[i].is.coming) && known.v[i].path.n) {
        const Known *k = &known.v[i];
        Known x = {.cut = k->cut};
        buf_add(&x.path, k->path.p, k->path.n), buf_add(&x.certs, k->certs.p, k->certs.n), buf_add(&x.lists, k->lists.p, k->lists.n);
        vec_push(&them, x);
    }
    pthread_mutex_unlock(&mu);
    for (int i = 0; i < them.n; i++) {
        Ders path = {0}, certs = {0}, lists = {0};
        part(&path, &them.v[i].path), part(&certs, &them.v[i].certs), part(&lists, &them.v[i].lists);
        list_look(path.v, MIN(path.n, CERT_PATH), certs.v, certs.n, lists.v, lists.n, them.v[i].cut, false);
        vec_free(&path), vec_free(&certs), vec_free(&lists);
        known_drop(&them.v[i]);
    }
    vec_free(&them);
}

// ── Quick answers, for the interface ────────────────────────────
typedef struct { char id[65]; } CertId;
static Vec(CertId) wonders; // those that a thread, one for all, is to look after; with mu
static bool wondering;
static void *wonder_main(void *user) {
    (void)user;
    for (;;) {
        Vec(CertId) now = {0};
        pthread_mutex_lock(&mu);
        const ListStore *s = lent;
        for (int i = 0; i < wonders.n; i++) vec_push(&now, wonders.v[i]);
        wonders.n = 0;
        if (!now.n) wondering = false;
        pthread_mutex_unlock(&mu);
        if (!now.n) return NULL;
        StoredCerts all = {0};
        smime_store_load(&all);
        for (int k = 0; k < now.n; k++) {
            for (int i = 0; i < all.n; i++) if (!strcmp(all.v[i].id, now.v[k].id)) smime_list_look_stored(&all, &all.v[i], NULL);
            bool orphan = false;
            pthread_mutex_lock(&mu);
            for (int i = 0; i < known.n; i++) if (!strcmp(known.v[i].id, now.v[k].id)) { // also when there was nothing to look at: his certificate is not kept. Then the record alone is left, and nothing that is good
                if (known.v[i].looks && (known.v[i].stale || lists_mean(&known.v[i].is) == LISTS_WAIT)) orphan = true;
                known.v[i].looks = false;
            }
            pthread_mutex_unlock(&mu);
            if (orphan) {
                const Withdrawn w = smime_store_settle(now.v[k].id, &(Memo){0}, (Withdrawn){.is = LIST_UNSURE, .why = TOO_OLD, .unsure = true});
                pthread_mutex_lock(&mu);
                known_said(known_of(now.v[k].id), w);
                pthread_mutex_unlock(&mu);
            }
        }
        smime_store_free(&all);
        vec_free(&now);
        if (s) s->news();
    }
}
// ── What the person knows that nobody knows ─────────────────────
static _Thread_local char *const *accepted; // of the letter that this thread is at, and of no other
void smime_accept(char *const *doubts) { accepted = doubts; }
void smime_doubt(const char *id, const Withdrawn *w, Doubt out) {
    if (w->coming) snprintf(out, sizeof(Doubt), "%.64s coming", id);
    else snprintf(out, sizeof(Doubt), "%.64s %d %d %.32s %.190s", id, w->is, w->why, *w->chain ? w->chain : "-", w->authority);
}
void smime_known(const char *doubt) {
    char id[65], chain[33];
    int is;
    if (sscanf(doubt, "%64s %d %*d %32s", id, &is, chain) != 3 || is != LIST_NOWHERE || *chain == '-' || !smime_store_asked(id, chain, true)) return;
    pthread_mutex_lock(&mu);
    for (int i = 0; i < known.n; i++) if (!strcmp(known.v[i].id, id) && known.v[i].is.is == LIST_NOWHERE && !strcmp(known.v[i].is.chain, chain)) known.v[i].is.asked = true;
    pthread_mutex_unlock(&mu);
}
bool smime_may_seal(const StoredCert *x, const Withdrawn *w) { // the last gate before the encryption
    pthread_mutex_lock(&mu);
    const bool looks = lent; // else this is no program in which somebody looks, as our tests by themselves
    pthread_mutex_unlock(&mu);
    if (w->is == LIST_WITHDRAWN) return false;
    if (!looks || lists_mean(w) == LISTS_CLEAR || lists_mean(w) == LISTS_KNOWN) return true;
    Doubt d;
    smime_doubt(x->id, w, d);
    for (int i = 0; accepted && accepted[i]; i++) if (!strcmp(accepted[i], d)) return true;
    return false;
}
Withdrawn smime_list_wonder(const char *id) {
    Withdrawn w = {0};
    bool start = false;
    pthread_mutex_lock(&mu);
    if (lent) {
        Known *k = known_of(id);
        if (!k->looks && k->until < now_s()) {
            CertId x = {0};
            memcpy(x.id, k->id, sizeof x.id);
            k->looks = true, k->until = now_s() + AGAIN;
            vec_push(&wonders, x);
            start = !wondering;
            wondering = true;
        }
        w = k->is;
        if (k->looks && w.is != LIST_WITHDRAWN) w = (Withdrawn){.is = LIST_COMING, .coming = true};
    }
    pthread_mutex_unlock(&mu);
    pthread_t t;
    if (start && !pthread_create(&t, NULL, wonder_main, NULL)) pthread_detach(t);
    else if (start) { // no thread: nobody looks, and nobody is to wait
        pthread_mutex_lock(&mu);
        wondering = false, wonders.n = 0;
        for (int i = 0; i < known.n; i++) known.v[i].looks = false;
        pthread_mutex_unlock(&mu);
        return (Withdrawn){.is = LIST_UNSURE, .why = NOT_LOADED, .unsure = true};
    }
    return w;
}
void smime_lists_store(const ListStore *s) {
    pthread_mutex_lock(&mu);
    lent = s;
    if (!s) all_forgotten();
    pthread_mutex_unlock(&mu);
    if (!s) smime_store_notes();
}
static void *allowed_main(void *user) {
    looks_again(true);
    ((const ListStore *)user)->news();
    return NULL;
}
void smime_lists_allow(bool on) {
    pthread_mutex_lock(&mu);
    const bool now = on && !allowed && lent;
    const ListStore *s = lent;
    allowed = on;
    pthread_mutex_unlock(&mu);
    pthread_t t;
    if (now && !pthread_create(&t, NULL, allowed_main, (void *)s)) pthread_detach(t);
}

// ── What it means for a signature ───────────────────────────────
void smime_list_words(const Withdrawn *w, char *out, size_t max) {
    char what[420], day[60];
    if (*w->authority) snprintf(what, sizeof what, tr("The certificate of the authority \"%.200s\""), w->authority); else snprintf(what, sizeof what, "%s", tr("The certificate"));
    cert_show_day(day, w->when);
    crypt_say(out, max, tr("%s was withdrawn by its issuer on %s."), what, day);
}
// Nobody but the signer says when he signed. So a date before the withdrawal counts only where the issuer names a reason that leaves the
// key in the right hands: another name, a new certificate, no more use for it. In all other cases it may have been stolen, and a thief writes any date
bool smime_list_judge(CryptoResult *r) {
    const Withdrawn *w = &r->list;
    if (w->is != LIST_WITHDRAWN) return true;
    const bool fine = smime_gravity(w->reason) == 1, before = r->signed_at && r->signed_at < w->when;
    char is[600];
    smime_list_words(w, is, sizeof is);
    CRYPT_TELL(r, WHY_WITHDRAWN, "%s %s", is, fine && before ? tr("Its key was not lost, and this was signed before, so the signature still counts.")
               : !before ? tr("The signature does not bear an earlier date, so it proves nothing.")
               : w->reason == HOLD ? tr("That may be lifted again. Until then the signature proves nothing, although it bears an earlier date.")
               : tr("Someone else may have its key, and could write any date. So the signature proves nothing, although it bears an earlier one."));
    return fine && before;
}
void smime_look_again(CryptoResult *r) {
    if (r->sig != SIG_GOOD || !r->by_certificate) return;
    const ListsMean was = lists_mean(&r->list);
    bool stale = false;
    pthread_mutex_lock(&mu);
    for (int i = 0; i < known.n; i++) stale |= known.v[i].stale && !known.v[i].looks && !strcmp(known.v[i].id, r->fingerprint);
    pthread_mutex_unlock(&mu);
    const bool over = stale || (was == LISTS_WAIT && !r->list.coming); // it was good, and one of its lists has run out while the letter lay open
    if (over) smime_list_wonder(r->fingerprint);
    bool there = false;
    pthread_mutex_lock(&mu);
    for (int i = 0; i < known.n && !there; i++) if (!strcmp(known.v[i].id, r->fingerprint) && (there = known.v[i].is.is || known.v[i].looks)) {
        Withdrawn is = known.v[i].is;
        if (known.v[i].looks && is.is != LIST_WITHDRAWN) is = (Withdrawn){.is = LIST_COMING, .coming = true};
        if (was != LISTS_CLEAR || stale || is.is == LIST_WITHDRAWN || r->list.is == LIST_OFF) r->list = is;
    }
    pthread_mutex_unlock(&mu);
    if (!there && r->list.coming) r->list = (Withdrawn){.is = LIST_UNSURE, .why = NOT_LOADED, .unsure = true}; // nobody remembers that it is awaited: it would be for ever
    if (lists_mean(&r->list) == LISTS_WAIT && !r->list.coming) r->list = (Withdrawn){.is = LIST_UNSURE, .why = TOO_OLD, .unsure = true}; // nobody here who could look: his certificate is not kept
    if (!smime_list_judge(r)) r->sig = SIG_UNTRUSTED;
}
