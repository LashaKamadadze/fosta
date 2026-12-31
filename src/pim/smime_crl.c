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

enum { AGAIN = 600, SKEW = 600, MOST_ENTRIES = 1 << 20, MOST_KNOWN = 400, HOLD = 6 }; // AGAIN: seconds until something is looked at, or tried, once more
#define LAST 253402300799 // the end of 9999

// ── The table that is made of a list ────────────────────────────
typedef struct { u8 n, serial[21], reason, none; i64 when; } Entry; // in the order of their first bytes
typedef struct { char mark[4]; u32 n; i64 from, to; u8 people, authorities, partly, none[5]; } Head;
static_assert(sizeof(Entry) == 32 && sizeof(Head) == 32);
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
// In the box. In come three lengths and what they measure: the name of the issuer, where the certificate says to look, the list
void box_do_crl(const u8 *p, size_t n, Buf *out) {
    u32 len[2];
    if (n < sizeof len) return;
    memcpy(len, p, sizeof len);
    p += sizeof len, n -= sizeof len;
    if (len[0] > n || len[1] > n - len[0]) return;
    Table t = {0};
    CrlHead h;
    Head head = {.mark = {'c', 'r', 'l', '1'}};
    buf_add(&t.out, &head, sizeof head);
    if (crl_read((Der){p + len[0] + len[1], n - len[0] - len[1]}, (Der){p, len[0]}, (Der){p + len[0], len[1]}, &h, put_entry, &t) && t.n <= MOST_ENTRIES) {
        if (t.n) qsort(t.out.p + sizeof head, t.n, sizeof(Entry), by_serial);
        head.n = t.n, head.from = h.from, head.to = h.to;
        head.people = h.people, head.authorities = h.authorities, head.partly = h.partly;
        memcpy(t.out.p, &head, sizeof head);
        buf_add(out, t.out.p, t.out.n);
    }
    buf_free(&t.out);
}
// What a box says is believed only as far as this: a table of the right length, with times that exist
static bool table_sound(const Buf *b, Head *h) {
    if (b->n < sizeof *h) return false;
    memcpy(h, b->p, sizeof *h);
    return !memcmp(h->mark, "crl1", 4) && h->n <= MOST_ENTRIES && b->n == sizeof *h + (size_t)h->n * sizeof(Entry) && h->from >= 0 && h->from <= h->to && h->to <= LAST &&
           h->people <= 1 && h->authorities <= 1 && h->partly <= 1;
}
static bool table_find(const Buf *b, const Head *h, Der serial, Entry *out) {
    Entry want = {.n = (u8)serial.n};
    if (serial.n > sizeof want.serial) return false;
    memcpy(want.serial, serial.p, serial.n);
    const char *hit = h->n ? bsearch(&want, b->p + sizeof *h, h->n, sizeof(Entry), by_serial) : NULL;
    if (!hit) return false;
    memcpy(out, hit, sizeof *out);
    return true;
}

// ── What is known ───────────────────────────────────────────────
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER; // of all that follows. Nothing is called under it
static const ListStore *lent;
static bool allowed;
typedef struct { char key[65]; double tried; bool came; int why; } Try; // of one list; why 0: it is on its way
static Vec(Try) tries;
typedef struct { char id[65]; Buf path; Withdrawn is; double until; } Known; // of one certificate; path: the certificates up to the root, one after the other
static Vec(Known) known;
static struct { char key[65]; Buf table; } held[4]; // the last ones that were used, so that ten letters in a row do not read the disk ten times. And if the disk or the keyring does not take them
static int held_next;
static u32 arrivals; // lists that have come, or have not

static Known *known_of(const char *id) { // mu is held
    for (int i = 0; i < known.n; i++) if (!strcmp(known.v[i].id, id)) return &known.v[i];
    if (known.n >= MOST_KNOWN) { buf_free(&known.v[0].path); vec_del(&known, 0); }
    Known k = {0};
    snprintf(k.id, sizeof k.id, "%.64s", id);
    vec_push(&known, k);
    return &known.v[known.n - 1];
}
static Try *try_of(const char *key) { // mu is held
    for (int i = 0; i < tries.n; i++) if (!strcmp(tries.v[i].key, key)) return &tries.v[i];
    return NULL;
}
static void all_forgotten(void) { // mu is held
    for (int i = 0; i < known.n; i++) buf_free(&known.v[i].path);
    known.n = tries.n = 0;
    for (int i = 0; i < COUNT(held); i++) buf_free(&held[i].table), held[i].key[0] = 0;
}
static bool table_get(const ListStore *s, const char *key, Buf *b, Head *h) {
    pthread_mutex_lock(&mu);
    for (int i = 0; i < COUNT(held) && !b->n; i++) if (!strcmp(held[i].key, key)) buf_add(b, held[i].table.p, held[i].table.n);
    pthread_mutex_unlock(&mu);
    if (b->n) return table_sound(b, h);
    return s->get(key, b) && table_sound(b, h);
}
static void table_hold(const char *key, const Buf *b, bool kept) {
    if (kept && b->n > 1 << 20) return;
    pthread_mutex_lock(&mu);
    int at = -1;
    for (int i = 0; i < COUNT(held); i++) if (!strcmp(held[i].key, key)) at = i;
    if (at < 0) at = held_next++ % COUNT(held);
    snprintf(held[at].key, sizeof held[at].key, "%s", key);
    held[at].table.n = 0;
    buf_add(&held[at].table, b->p, b->n);
    pthread_mutex_unlock(&mu);
}

// ── Where the list is ───────────────────────────────────────────
// The names of the next place, and what of them is an address on the web. One that is only for some reasons, or where somebody
// else than the issuer keeps the list, is passed over
static bool next_place(Der *places, Der *names, Buf *urls) {
    DerItem point, name, full, it;
    while (smime_der_take(places, 0x30, &point)) {
        if (!smime_der_take(&point.body, 0xA0, &name) || !smime_der_take(&name.body, 0xA0, &full) || point.body.n) continue;
        *names = full.body;
        urls->n = 0;
        int n = 0;
        for (Der d = full.body; d.n && der_next(&d, &it) && n < 4;) {
            if (it.tag != 0x86 || it.body.n < 8 || it.body.n > 2000) continue;
            bool ok = true;
            for (size_t i = 0; i < it.body.n; i++) ok &= it.body.p[i] > 32 && it.body.p[i] < 127;
            char *url = xstrndup((const char *)it.body.p, it.body.n);
            if (ok && (str_istarts(url, "http://") || str_istarts(url, "https://"))) { buf_fmt(urls, "%s%s", n ? "\n" : "", url); n++; }
            free(url);
        }
        if (n) return true;
    }
    return false;
}
static void key_of(const Cert *issuer, Der names, char key[65]) {
    Hash h;
    u8 is[32];
    hash_init(&h, 256);
    hash_add(&h, issuer->subject.p, issuer->subject.n); // whole elements, so their lengths are in them
    hash_add(&h, issuer->spki.p, issuer->spki.n);
    hash_add(&h, names.p, names.n);
    hash_end(&h, is);
    pgp_hex_of(is, 32, key, 65);
}

// ── A list has come ─────────────────────────────────────────────
enum { FINE, NOT_LOADED, NO_USE, TOO_OLD };
const char *smime_list_why(const Withdrawn *w) {
    static const char *const words[] = {[NOT_LOADED] = "The issuer’s list could not be loaded.", [NO_USE] = "The issuer’s list cannot be used.", [TOO_OLD] = "The issuer’s list is out of date."};
    return w->is == LIST_UNSURE ? tr(words[w->why]) : "";
}
static void looks_again(bool off);
static bool list_came(const void *p, size_t n, const void *about, size_t about_n) { // on a thread of the web. about: the key, then the certificate of the issuer, then the names of the place
    const char *key = about;
    Der rest = {(const u8 *)about + 65, about_n - 65}, tbs;
    DerItem cert;
    Cert issuer;
    pthread_mutex_lock(&mu);
    const ListStore *s = lent;
    pthread_mutex_unlock(&mu);
    if (!der_next(&rest, &cert) || !cert_parse(cert.whole.p, cert.whole.n, &issuer)) return true;
    Buf der = {0}, in = {0}, table = {0};
    int why = p ? NO_USE : NOT_LOADED;
    const char *at = p;
    Head h;
    Der list = {p, n};
    if (p && n && *(const u8 *)p != 0x30) list = pem_next(&at, at + n, "X509 CRL", &der) ? (Der){(u8 *)der.p, der.n} : (Der){0};
    if (p && s && box_work && crl_signed(list, &issuer, &tbs)) {
        u32 len[2] = {(u32)issuer.subject.n, (u32)rest.n};
        buf_add(&in, len, sizeof len);
        buf_add(&in, issuer.subject.p, issuer.subject.n);
        buf_add(&in, rest.p, rest.n);
        buf_add(&in, tbs.p, tbs.n);
        const i64 now = time(NULL);
        if (box_work(JOB_CRL, in.p, in.n, 10, &table) && table_sound(&table, &h) && h.from <= now + SKEW) {
            why = h.to + SKEW < now ? TOO_OLD : FINE; // of use still for what stands on it
            table_hold(key, &table, s->put(key, table.p, table.n));
        }
    }
    buf_free(&der), buf_free(&in), buf_free(&table);
    pthread_mutex_lock(&mu);
    Try *t = try_of(key);
    if (!p && t && t->came) why = NO_USE;
    if (t && p) t->came = true;
    const bool over = !p || why != NO_USE; // else the next address is asked first
    arrivals += over;
    if (t && over) t->why = why ? why : NO_USE; // a good list is found before anybody looks here, unless it was lost again
    pthread_mutex_unlock(&mu);
    if (!over) return false;
    log_msg("crl: %s", why ? "none that is of use" : "a new list");
    looks_again(false);
    if (s) s->news();
    return true;
}
static void list_fetch(const ListStore *s, const char *key, const Cert *issuer, Der names, const Buf *urls) {
    Buf about = {0};
    buf_add(&about, key, 65);
    buf_add(&about, issuer->whole.p, issuer->whole.n);
    buf_add(&about, names.p, names.n);
    s->fetch(urls->p, about.p, about.n, list_came);
    buf_free(&about);
}

// ── Looking ─────────────────────────────────────────────────────
static Withdrawn look_one(const ListStore *s, const Cert *c, const Cert *issuer) {
    const i64 now = time(NULL);
    Withdrawn w = {.is = LIST_NOWHERE};
    Der places = c->places, names;
    Buf urls = {0}, table = {0};
    Head h;
    Entry e;
    for (int i = 0; i < 8 && next_place(&places, &names, &urls); i++) {
        char key[65];
        key_of(issuer, names, key);
        table.n = 0;
        const bool here = table_get(s, key, &table, &h), current = here && now <= h.to + SKEW, fits = here && !(c->is_ca ? h.people : h.authorities);
        if (fits && table_find(&table, &h, c->serial, &e) && (e.reason != HOLD || current)) { // also from an old list: nobody takes that back, but for a hold
            w = (Withdrawn){.is = LIST_WITHDRAWN, .when = CLAMP(e.when, 1, LAST), .reason = MIN(e.reason, 10), .of = h.from};
            break;
        }
        if (fits && current && !h.partly && c->not_after >= h.from) { w = (Withdrawn){.is = LIST_GOOD, .of = h.from}; break; }
        if (c->not_after < now) { w.is = LIST_OVER; continue; }
        if (here && current) { w = (Withdrawn){.is = LIST_UNSURE, .why = NO_USE}; continue; }
        // It is not here, or a newer one is due
        pthread_mutex_lock(&mu);
        Try *t = try_of(key);
        const bool lately = t && now_s() - t->tried < AGAIN, coming = lately && !t->why, go = !lately && allowed;
        const int why = lately ? t->why : 0;
        if (go) {
            if (!t && tries.n >= MOST_KNOWN) vec_del(&tries, 0);
            if (!t) { vec_push(&tries, (Try){0}); t = &tries.v[tries.n - 1]; }
            *t = (Try){.tried = now_s()};
            memcpy(t->key, key, sizeof t->key);
        }
        pthread_mutex_unlock(&mu);
        if (coming || go) w = (Withdrawn){.is = LIST_COMING, .coming = true};
        else w = lately ? (Withdrawn){.is = LIST_UNSURE, .why = why} : (Withdrawn){.is = LIST_OFF};
        if (go) list_fetch(s, key, issuer, names, &urls);
        if (coming || go) break; // another place is asked when this one gave nothing
    }
    buf_free(&urls), buf_free(&table);
    // What was found out once is kept beside the certificate. Then it holds without a line, and when the list has long forgotten an expired one
    char id[65];
    smime_cert_id(c->whole, id);
    if (w.is == LIST_WITHDRAWN || w.is == LIST_GOOD) smime_store_withdrawn(id, w.is == LIST_GOOD ? 0 : w.when, w.reason);
    else {
        int reason;
        const i64 when = smime_store_withdrawn_when(id, &reason);
        if (when) w = (Withdrawn){.is = LIST_WITHDRAWN, .when = when, .reason = reason, .coming = w.coming};
    }
    return w;
}
static int weight(ListSays is) { // which of several certificates, one above the other, has the word
    static const int w[] = {[LIST_NONE] = 1, [LIST_NOWHERE] = 0, [LIST_GOOD] = 0, [LIST_OVER] = 2, [LIST_OFF] = 3, [LIST_UNSURE] = 4, [LIST_COMING] = 5, [LIST_WITHDRAWN] = 6};
    return w[is];
}
Withdrawn smime_list_look(const Der *path, int steps) {
    Withdrawn all;
again:
    all = (Withdrawn){0};
    pthread_mutex_lock(&mu);
    const ListStore *s = lent;
    const u32 before = arrivals;
    pthread_mutex_unlock(&mu);
    if (!s || steps < 2) return all; // of one that vouches for itself nobody else has a say
    for (int i = 0; i + 1 < steps; i++) {
        Cert c, up;
        if (!cert_parse(path[i].p, path[i].n, &c) || !cert_parse(path[i + 1].p, path[i + 1].n, &up)) return (Withdrawn){0};
        Withdrawn w = look_one(s, &c, &up);
        if (i) snprintf(w.authority, sizeof w.authority, "%.190s", c.name);
        const bool coming = all.coming || w.coming;
        if (!i || weight(w.is) > weight(all.is)) all = w;
        all.coming = coming;
        if (all.is == LIST_WITHDRAWN) break;
    }
    char id[65];
    smime_cert_id(path[0], id);
    pthread_mutex_lock(&mu);
    if (all.coming && arrivals != before) { pthread_mutex_unlock(&mu); goto again; } // it was quicker than we: nobody would tell of it any more
    Known *k = known_of(id);
    Buf keep = {0};
    for (int i = 0; i < steps; i++) buf_add(&keep, path[i].p, path[i].n);
    buf_free(&k->path);
    k->path = keep;
    k->is = all;
    k->until = now_s() + AGAIN;
    pthread_mutex_unlock(&mu);
    return all;
}
Withdrawn smime_list_look_stored(const StoredCerts *all, const StoredCert *s) {
    Vec(Der) v = {0};
    Der path[CERT_PATH];
    int steps, why;
    vec_push(&v, s->c.whole);
    for (int i = 0; i < all->n; i++) if (all->v[i].c.is_ca && &all->v[i] != s) vec_push(&v, all->v[i].c.whole);
    const char *no = cert_check_path(v.v, v.n, time(NULL), &why, path, &steps);
    vec_free(&v);
    return no ? (Withdrawn){0} : smime_list_look(path, steps);
}
// Those of which this was known, once more: the path is the one that was checked
static void looks_again(bool off) { // off: those that nobody was asked about; else those that wait
    Vec(Buf) paths = {0};
    pthread_mutex_lock(&mu);
    for (int i = 0; i < known.n; i++) if ((off ? known.v[i].is.is == LIST_OFF : known.v[i].is.coming) && known.v[i].path.n) {
        Buf b = {0};
        buf_add(&b, known.v[i].path.p, known.v[i].path.n);
        vec_push(&paths, b);
    }
    pthread_mutex_unlock(&mu);
    for (int i = 0; i < paths.n; i++) {
        Der d = {(u8 *)paths.v[i].p, paths.v[i].n}, path[CERT_PATH];
        DerItem it;
        int n = 0;
        while (n < CERT_PATH && d.n && der_next(&d, &it)) path[n++] = it.whole;
        smime_list_look(path, n);
        buf_free(&paths.v[i]);
    }
    vec_free(&paths);
}

// ── Quick answers, for the interface ────────────────────────────
static void *wonder_main(void *user) {
    char *id = user;
    StoredCerts all = {0};
    smime_store_load(&all);
    Withdrawn w = {0};
    for (int i = 0; i < all.n; i++) if (!strcmp(all.v[i].id, id)) w = smime_list_look_stored(&all, &all.v[i]);
    smime_store_free(&all);
    free(id);
    pthread_mutex_lock(&mu);
    const ListStore *s = lent;
    pthread_mutex_unlock(&mu);
    if (s && w.is == LIST_WITHDRAWN) s->news();
    return NULL;
}
void smime_list_wonder(const char *id) {
    pthread_mutex_lock(&mu);
    bool go = lent;
    if (go) {
        Known *k = known_of(id);
        go = k->until < now_s();
        if (go) k->until = now_s() + AGAIN;
    }
    pthread_mutex_unlock(&mu);
    if (!go) return;
    pthread_t t;
    char *mine = xstrdup(id);
    if (pthread_create(&t, NULL, wonder_main, mine)) free(mine); else pthread_detach(t);
}
void smime_lists_store(const ListStore *s) {
    pthread_mutex_lock(&mu);
    lent = s;
    if (!s) all_forgotten();
    pthread_mutex_unlock(&mu);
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
    const bool harmless = w->reason == 3 || w->reason == 4 || w->reason == 5 || w->reason == 9, before = r->signed_at && r->signed_at < w->when;
    char is[600];
    smime_list_words(w, is, sizeof is);
    CRYPT_TELL(r, WHY_WITHDRAWN, "%s %s", is, harmless && before ? tr("Its key was not lost, and this was signed before, so the signature still counts.")
               : !before ? tr("The signature does not bear an earlier date, so it proves nothing.")
               : w->reason == HOLD ? tr("That may be lifted again. Until then the signature proves nothing, although it bears an earlier date.")
               : tr("Someone else may have its key, and could write any date. So the signature proves nothing, although it bears an earlier one."));
    return harmless && before;
}
void smime_look_again(CryptoResult *r) {
    if (r->sig != SIG_GOOD || (!r->list.coming && r->list.is != LIST_OFF && r->list.is != LIST_UNSURE)) return;
    pthread_mutex_lock(&mu);
    for (int i = 0; i < known.n; i++) if (!strcmp(known.v[i].id, r->fingerprint) && known.v[i].is.is) r->list = known.v[i].is;
    pthread_mutex_unlock(&mu);
    if (!smime_list_judge(r)) r->sig = SIG_UNTRUSTED;
}
