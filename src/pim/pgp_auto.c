// Autocrypt, level 1 (autocrypt.org): keys that travel in the letters themselves.
// What is known of somebody is one entry in the sealed store of the mail, apart from the key ring: together they say with
// whom the person has to do. As long as that store is closed what is learnt stays in memory, and joins it when it opens.
// Earlier versions kept files in the clear, keys/peers/HASH: they are read, and go as soon as they are in the store for certain.
#include "pim/pgp_int.h"
#include <dirent.h>
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <time.h>
#include <unistd.h>

enum { OLD = 35 * 86400 }; // no key in his letters for so long: maybe he uses another program now
typedef struct { char *addr; i64 seen, time, gossip_time; bool mutual, afresh; i64 at; char accepted[65]; Buf key, gossip; } Peer; // Learnt while the store was closed: at, when; afresh, he was forgotten, and what is in the store does not count
static pthread_mutex_t peer_lock = PTHREAD_RECURSIVE_MUTEX_INITIALIZER_NP; // around reading, changing and writing

// ── Where it is kept ────────────────────────────────────────────
static const PeerStore *store; // all of this is under peer_lock
static Vec(Peer) held;         // learnt while the store was closed
enum { HELD_MAX = 2000 };
static bool all_forgotten;     // while it was closed
static const void *learnt_in;  // held and store are those of this place (dirs_here): what a thread of the demo learns after its end is not wanted
static atomic_int unwritten; // what was chosen and could not be written: 4, and 1 to send, 2 to prefer. Letters are made on other threads
static bool files_looked;      // for those of earlier versions, in this run

static void lower(char *s) { for (; *s; s++) if (*s >= 'A' && *s <= 'Z') *s += 32; }
static void peers_dir(char *out, size_t max) { snprintf(out, max, "%s/keys/peers", dir_data()); }
static void peer_path(const char *addr, char *out, size_t max) {
    u8 h[32];
    char hex[65];
    sha256(addr, strlen(addr), h);
    pgp_hex_of(h, 32, hex, sizeof hex);
    snprintf(out, max, "%s/keys/peers/%s", dir_data(), hex);
}
static void peer_free(Peer *p) { free(p->addr); buf_free(&p->key); buf_free(&p->gossip); }
static bool peer_read(Buf *b, Peer *p) { // p->addr NULL: whoever it is about
    bool ok = b->n && str_starts(b->p, "fosta-peer 1\n");
    for (char *s = ok ? b->p : NULL, *next; s; s = next) {
        next = strchr(s, '\n');
        if (next) *next++ = 0;
        char *v = strchr(s, ' ');
        if (!v) continue;
        *v++ = 0;
        if (str_eq(s, "addr")) { if (!p->addr) p->addr = xstrdup(v); ok = str_eq(v, p->addr); }
        else if (str_eq(s, "seen")) p->seen = atoll(v);
        else if (str_eq(s, "time")) p->time = atoll(v);
        else if (str_eq(s, "gossip-time")) p->gossip_time = atoll(v);
        else if (str_eq(s, "mutual")) p->mutual = *v == '1';
        else if (str_eq(s, "at")) p->at = atoll(v);
        else if (str_eq(s, "afresh")) p->afresh = *v == '1';
        else if (str_eq(s, "accepted")) snprintf(p->accepted, sizeof p->accepted, "%.64s", v);
        else if (str_eq(s, "key")) base64_decode(v, strlen(v), &p->key);
        else if (str_eq(s, "gossip")) base64_decode(v, strlen(v), &p->gossip);
    }
    return ok && p->addr;
}
static void peer_write(const Peer *p, Buf *b) {
    buf_fmt(b, "fosta-peer 1\naddr %s\nseen %lld\ntime %lld\nmutual %d\n", p->addr, (long long)p->seen, (long long)p->time, p->mutual);
    if (p->accepted[0]) buf_fmt(b, "accepted %s\n", p->accepted);
    if (p->key.n) { buf_str(b, "key "); base64_encode(p->key.p, p->key.n, false, b); buf_ch(b, '\n'); }
    if (p->gossip.n) { buf_fmt(b, "gossip-time %lld\ngossip ", (long long)p->gossip_time); base64_encode(p->gossip.p, p->gossip.n, false, b); buf_ch(b, '\n'); }
}
static void late_put(const Peer *p) { // it is in memory already: if the disk does not take it, that is all there is
    Buf b = {0};
    if (!store) return;
    peer_write(p, &b);
    buf_fmt(&b, "at %lld\nafresh %d\n", (long long)time(NULL), p->afresh);
    store->late(p->addr, b.p, b.n);
    buf_free(&b);
}
static bool stored_put(const Peer *p) {
    Buf b = {0};
    peer_write(p, &b);
    const bool ok = store->put(p->addr, b.p, b.n);
    buf_free(&b);
    return ok;
}
static bool stored_or_file(Peer *p) { // p->addr says whom; without a store only a file
    char path[4096];
    Buf b = {0};
    bool ok = store && store->open() && store->get(p->addr, &b);
    if (!ok) peer_path(p->addr, path, sizeof path), ok = read_file(path, &b);
    ok = ok && peer_read(&b, p);
    buf_free(&b);
    return ok;
}
static Peer *held_find(const char *addr) { for (int i = 0; i < held.n; i++) if (str_eq(held.v[i].addr, addr)) return &held.v[i]; return NULL; }
static void copy_buf(Buf *to, const Buf *from) { to->n = 0; if (from->n) buf_add(to, from->p, from->n); else buf_free(to); }
static void peer_copy(Peer *to, const Peer *from) {
    peer_free(to);
    *to = *from;
    to->addr = xstrdup(from->addr);
    to->key = to->gossip = (Buf){0};
    copy_buf(&to->key, &from->key);
    copy_buf(&to->gossip, &from->gossip);
}
// What was learnt meanwhile, on top of what was known before: the newer letter counts, and a yes stays a yes
static void peer_join(Peer *p, const Peer *m) {
    if (m->time && m->time >= p->time) copy_buf(&p->key, &m->key), p->time = m->time, p->mutual = m->mutual;
    if (m->gossip_time > p->gossip_time) copy_buf(&p->gossip, &m->gossip), p->gossip_time = m->gossip_time;
    if (m->accepted[0]) memcpy(p->accepted, m->accepted, sizeof p->accepted);
    p->seen = MAX(p->seen, m->seen);
}
static bool is_peer_file(const char *name) { return strlen(name) >= 64 && strspn(name, "0123456789abcdefABCDEF") >= 64 && (!name[64] || str_starts(name + 64, ".new")); } // with what a crash has left half-written
static void files_gone(void) {
    char dir[4096], path[4200];
    peers_dir(dir, sizeof dir);
    DIR *d = opendir(dir);
    if (!d) return;
    for (struct dirent *e; (e = readdir(d));) if (is_peer_file(e->d_name) && snprintf(path, sizeof path, "%s/%s", dir, e->d_name) < (int)sizeof path) unlink(path);
    closedir(d);
    if (rmdir(dir)) sync_path(dir);
    snprintf(path, sizeof path, "%s/keys", dir_data());
    sync_path(path);
}
static bool files_there(void) { char dir[4096]; peers_dir(dir, sizeof dir); return !access(dir, F_OK); } // of an earlier version
static bool files_taken(void) { // true: each of them is in the store now, or what is there is newer. One that cannot be read just now stays
    char dir[4096], path[4200];
    bool all = true;
    peers_dir(dir, sizeof dir);
    DIR *d = opendir(dir);
    if (!d) return errno == ENOENT;
    for (struct dirent *e; all && (e = readdir(d));) {
        if (!is_peer_file(e->d_name) || e->d_name[64] || snprintf(path, sizeof path, "%s/%s", dir, e->d_name) >= (int)sizeof path) continue;
        Buf b = {0}, there = {0};
        Peer p = {0};
        if (!read_file(path, &b)) all = false;
        else if (peer_read(&b, &p) && !store->get(p.addr, &there)) all = stored_put(&p);
        buf_free(&b);
        buf_free(&there);
        peer_free(&p);
    }
    closedir(d);
    return all;
}
#define EVERYBODY "*" // forgotten while the store was closed
static bool join(const Peer *m) {
    Peer p = {.addr = xstrdup(m->addr)};
    if (!m->afresh && !stored_or_file(&p)) peer_free(&p), p = (Peer){.addr = xstrdup(m->addr)};
    peer_join(&p, m);
    const bool ok = p.time || p.gossip_time ? stored_put(&p) : store->put(p.addr, NULL, 0); // now it can be told: of who never sent a key nothing is kept (803)
    peer_free(&p);
    return ok;
}
static void waited(void) { // what earlier runs have learnt while the store was closed all the time, one after the other: each of them knew nothing of those before (800).
    // This run may be among them; what it has in memory says the same, and is joined below
    Vec(Peer) v = {0};
    Buf b = {0};
    i64 all = 0;
    for (int i = 0; b.n = 0, store->waits(i, &b); i++) {
        Peer p = {0};
        if (!peer_read(&b, &p)) { peer_free(&p); continue; }
        if (str_eq(p.addr, EVERYBODY)) all = MAX(all, p.at);
        vec_push(&v, p);
    }
    buf_free(&b);
    bool ok = !all || store->clear();
    if (ok && all) files_gone(); // first: what comes now must not find an old yes in them
    for (int i = 0; i < v.n && ok; i++) if (!str_eq(v.v[i].addr, EVERYBODY) && v.v[i].at > all) ok = join(&v.v[i]);
    ok = ok && (!v.n || store->noted()); // what comes after it in the same log is never there without it
    for (int i = 0; i < v.n; i++) { if (ok) store->late(v.v[i].addr, NULL, 0); peer_free(&v.v[i]); }
    vec_free(&v);
}
static bool opened(void) { // is the store there? What waited for it goes in first
    if (!store || !store->open()) return false;
    waited();
    if (all_forgotten && !(store->clear() && store->noted())) return true;
    if (all_forgotten) files_gone(), store->late(EVERYBODY, NULL, 0), all_forgotten = false;
    if (held.n) {
        bool ok = true;
        for (int i = 0; i < held.n && ok; i++) ok = join(&held.v[i]);
        if (ok && store->noted()) { for (int i = 0; i < held.n; i++) store->late(held.v[i].addr, NULL, 0), peer_free(&held.v[i]); vec_free(&held); }
    }
    if (!files_looked && !files_there()) files_looked = true;
    if (!files_looked && files_taken() && store->sure()) files_gone(), files_looked = true; // in this order: a power cut leaves both, or the sealed one
    return true;
}
void pgp_autocrypt_store(const PeerStore *s) {
    pthread_mutex_lock(&peer_lock);
    store = s;
    files_looked = false;
    opened();
    pthread_mutex_unlock(&peer_lock);
}
void pgp_autocrypt_anew(void) {
    pthread_mutex_lock(&peer_lock);
    for (int i = 0; i < held.n; i++) peer_free(&held.v[i]); // of the person's own it has been written down (late_put)
    vec_free(&held);
    store = NULL;
    learnt_in = dirs_here();
    all_forgotten = files_looked = false;
    atomic_store(&unwritten, 0);
    pthread_mutex_unlock(&peer_lock);
}
static bool peer_load(const char *email, Peer *p) {
    *p = (Peer){.addr = xstrdup(email)};
    lower(p->addr);
    pthread_mutex_lock(&peer_lock);
    const bool there = opened();
    const Peer *m = held_find(p->addr);
    bool ok = !(m && m->afresh) && !(all_forgotten && !there) && stored_or_file(p);
    if (m) { if (!ok) peer_copy(p, m); else peer_join(p, m); ok = m->seen || m->time || m->gossip_time; }
    pthread_mutex_unlock(&peer_lock);
    return ok;
}
static bool peer_save(const Peer *p) {
    if (learnt_in != dirs_here()) return false;
    if (opened()) return stored_put(p) && store->noted();
    Peer *m = held_find(p->addr);
    if (!m) {
        if (held.n >= HELD_MAX) return false;
        vec_push(&held, ((Peer){0}));
        m = &held.v[held.n - 1];
    }
    const bool afresh = m->afresh;
    peer_copy(m, p);
    m->afresh = afresh;
    late_put(m);
    return true;
}
static PgpCert *key_of(const Buf *raw) {
    if (!raw->n) return NULL;
    Rd r = pgp_rd_of(raw->p, raw->n);
    bool more;
    PgpCert *c = pgp_cert_read(&r, &more, NULL);
    if (c && (more || r.bad || pgp_cert_is_secret(c))) { pgp_cert_free(c); return NULL; }
    return c;
}
static void name_of(const PgpCert *c, char out[72]) { pgp_hex_of(c->c.v[0].key.fpr, c->c.v[0].key.fpr_n, out, 72); }
// His own key when it can be used, else the one somebody else passed on
static PgpCert *best_key(const Peer *p, bool *second_hand) {
    PgpCert *c = key_of(&p->key);
    *second_hand = false;
    if (c && pgp_cert_key(c, CAN_ENCRYPT, false, time(NULL))) return c;
    PgpCert *g = key_of(&p->gossip);
    if (!g || !pgp_cert_key(g, CAN_ENCRYPT, false, time(NULL))) { pgp_cert_free(g); return c; }
    pgp_cert_free(c);
    *second_hand = true;
    return g;
}
PgpCert *pgp_peer_cert(const char *email, bool accepted) {
    Peer p;
    bool second;
    char f[72];
    PgpCert *c = NULL;
    if (email && strchr(email, '@') && peer_load(email, &p)) {
        // For signatures only his own; to encrypt whichever the user has seen
        c = accepted ? best_key(&p, &second) : key_of(&p.key);
        if (c && accepted) { name_of(c, f); if (!str_eq(f, p.accepted)) { pgp_cert_free(c); c = NULL; } }
        peer_free(&p);
    } else if (email && strchr(email, '@')) peer_free(&p);
    return c;
}

// ── Reading the field ───────────────────────────────────────────
// "addr=a@b; prefer-encrypt=mutual; keydata=..."
static bool read_field(const char *v, char addr[320], bool *mutual, Buf *key) {
    const bool small = strlen(v) < 200000; // a larger one is not kept. What it withdraws is heard all the same (key_of)
    bool ok = true, have = false;
    *addr = 0;
    *mutual = false;
    key->n = 0;
    while (ok && *v) {
        while (*v == ' ' || *v == '\t' || *v == ';') v++;
        if (!*v) break;
        size_t n = strcspn(v, "=;"), e = strcspn(v, ";");
        if (v[n] != '=') return false;
        const char *a = v + n + 1, *z = v + e;
        while (n && (v[n - 1] == ' ' || v[n - 1] == '\t')) n--;
        while (a < z && (*a == ' ' || *a == '\t')) a++;
        while (z > a && (z[-1] == ' ' || z[-1] == '\t')) z--;
        if (n == 4 && !strncmp(v, "addr", 4)) snprintf(addr, 320, "%.*s", (int)MIN(z - a, 319), a);
        else if (n == 14 && !strncmp(v, "prefer-encrypt", 14)) *mutual = z - a == 6 && !strncmp(a, "mutual", 6);
        else if (n == 7 && !strncmp(v, "keydata", 7)) { have = !have && base64_decode(a, (size_t)(z - a), key); ok = have; }
        else if (*v != '_') return false; // something that must be understood
        v += e;
    }
    lower(addr);
    if (!ok || !have || !strchr(addr, '@')) return false;
    PgpCert *c = key_of(key);
    ok = c && small && c->c.v[0].key.bound;
    pgp_cert_free(c);
    return ok;
}
static bool same(const Buf *a, const Buf *b) { return a->n == b->n && (!a->n || !memcmp(a->p, b->p, a->n)); }
static void take(Buf *to, Buf *from) { buf_free(to); *to = *from; *from = (Buf){0}; }
static bool when(const char *headers, i64 *t) { // a date in the future would keep later letters from changing anything
    char *d = mime_header(headers, "Date", false);
    i64 now = time(NULL);
    *t = d ? mime_date(d) : 0;
    free(d);
    *t = MIN(*t, now);
    return *t > 0;
}
void pgp_autocrypt_seen(const char *headers) {
    char from[320], addr[320];
    i64 t;
    char *type = headers ? mime_header(headers, "Content-Type", false) : NULL;
    bool report = str_istarts(type, "multipart/report"); // written by a server in somebody's name
    free(type);
    if (!headers || report || !pgp_from_address(headers, from, sizeof from) || !when(headers, &t)) return;
    lower(from);
    int good = 0;
    bool mutual = false, m;
    Buf v = {0}, key = {0}, one = {0};
    for (const char *at = headers; pgp_field_next(&at, "Autocrypt", &v);)
        if (read_field(v.p, addr, &m, &one) && str_eq(addr, from) && !good++) { mutual = m; take(&key, &one); }
    Peer p;
    pthread_mutex_lock(&peer_lock);
    bool known = peer_load(from, &p), change = false;
    if (good == 1 && t >= p.time) { // two are as good as none
        change = !same(&p.key, &key) || p.mutual != mutual || t > p.time;
        take(&p.key, &key);
        p.mutual = mutual;
        p.time = t;
    }
    if ((known || change || (store && !store->open())) && t > p.seen) { p.seen = t; change = true; } // closed: nobody can tell whether he is known
    if (change) peer_save(&p);
    peer_free(&p);
    pthread_mutex_unlock(&peer_lock);
    buf_free(&v); buf_free(&key); buf_free(&one);
}
// In an encrypted letter to several people: their keys, so that everybody can answer everybody
void pgp_gossip_seen(const char *outer, const char *inner) {
    i64 t;
    if (!outer || !inner || !when(outer, &t)) return;
    Addrs to = {0};
    pgp_field_addresses(outer, "To", &to);
    pgp_field_addresses(outer, "Cc", &to);
    Buf v = {0}, key = {0};
    char addr[320];
    bool m;
    int n = 0;
    for (const char *at = inner; n < 50 && pgp_field_next(&at, "Autocrypt-Gossip", &v); n++) {
        bool there = false;
        if (!read_field(v.p, addr, &m, &key)) continue;
        for (int i = 0; i < to.n; i++) there |= str_ieq(to.v[i].email, addr);
        Peer p;
        pthread_mutex_lock(&peer_lock);
        if (there) {
            peer_load(addr, &p);
            if (t > p.gossip_time) { p.gossip_time = t; take(&p.gossip, &key); peer_save(&p); }
            peer_free(&p);
        }
        pthread_mutex_unlock(&peer_lock);
    }
    for (int i = 0; i < to.n; i++) free(to.v[i].email);
    vec_free(&to);
    buf_free(&v); buf_free(&key);
}

// ── Writing it ──────────────────────────────────────────────────
static void settings_path(char *out, size_t max) { snprintf(out, max, "%s/keys/autocrypt", dir_data()); }
void pgp_autocrypt_get(bool *send, bool *prefer) {
    const int now = atomic_load(&unwritten);
    if (now) { *send = now & 1, *prefer = now & 2; return; }
    char path[4096];
    Buf b = {0};
    settings_path(path, sizeof path);
    errno = 0;
    const bool read = late_read(path, &b), there = read && b.n >= 2;
    *send = there ? b.p[0] == '1' : !read && errno == ENOENT; // what cannot be read may say no (650)
    *prefer = there && b.p[1] == '1';
    buf_free(&b);
}
static void (*set_failed)(void);
static void set_done(void *user, int why) { // user: which choice it was
    int is = (int)(intptr_t)user;
    if (!why) atomic_compare_exchange_strong(&unwritten, &is, 0);
    else if (set_failed) set_failed();
}
bool pgp_autocrypt_set(bool send, bool prefer, void (*failed)(void)) {
    char path[4096];
    settings_path(path, sizeof path);
    set_failed = failed;
    const int is = 4 | send | prefer << 1;
    atomic_store(&unwritten, is);
    file_later(path, (char[]){send ? '1' : '0', prefer ? '1' : '0', '\n'}, 3, 0600, set_done, (void *)(intptr_t)is);
    return !atomic_load(&unwritten);
}
// The least that works: the primary key, one user id, one subkey to encrypt to, each with the signature that counts
static bool small_key(const PgpCert *c, const char *email, Buf *out) {
    const PgpKey *enc = pgp_cert_key(c, CAN_ENCRYPT, false, time(NULL));
    const Comp *uid = NULL, *sub = NULL;
    if (!enc) return false;
    for (int i = 0; i < c->c.n; i++) {
        const Comp *x = &c->c.v[i];
        if (&x->key == enc) sub = x;
        if (x->tag != PKT_UID || !x->valid || !x->bind.n) continue;
        const char *at = memmem(x->body.p, x->body.n, email, strlen(email));
        if (!uid || at) uid = x;
    }
    if (!uid || !sub) return false;
    const Comp *primary = &c->c.v[0];
    pgp_pkt_put(out, PKT_PUBKEY, primary->key.pub.p, primary->key.pub.n);
    if (primary->bind.n) pgp_pkt_put(out, PKT_SIG, primary->bind.p, primary->bind.n);
    pgp_pkt_put(out, PKT_UID, uid->body.p, uid->body.n);
    pgp_pkt_put(out, PKT_SIG, uid->bind.p, uid->bind.n);
    if (sub != primary) { pgp_pkt_put(out, PKT_PUBSUB, sub->key.pub.p, sub->key.pub.n); pgp_pkt_put(out, PKT_SIG, sub->bind.p, sub->bind.n); }
    return true;
}
static void put_field(const char *addr, bool mutual, const Buf *key, Buf *out) {
    Buf b = {0};
    base64_encode(key->p, key->n, false, &b);
    buf_fmt(out, "addr=%s;%s keydata=", addr, mutual ? " prefer-encrypt=mutual;" : "");
    for (size_t at = 0; at < b.n; at += 76) { buf_str(out, "\r\n "); buf_add(out, b.p + at, MIN(b.n - at, 76)); }
    buf_free(&b);
}
bool pgp_autocrypt_header(const char *from, Buf *value) {
    bool send, prefer;
    pgp_autocrypt_get(&send, &prefer);
    if (!send || !from || !strchr(from, '@') || strpbrk(from, "; \t\r\n")) return false;
    Ring *r = pgp_ring_get();
    const PgpCert *c = pgp_ring_find(r, from, CAN_ENCRYPT, true);
    Buf key = {0};
    bool ok = c && small_key(c, from, &key);
    if (ok) put_field(from, prefer, &key, value);
    buf_free(&key);
    pgp_ring_put(r);
    return ok;
}
void pgp_gossip_put(const char *outer, Buf *inner) { // for To and Cc; never for Bcc
    Addrs to = {0};
    pgp_field_addresses(outer, "To", &to);
    pgp_field_addresses(outer, "Cc", &to);
    Ring *r = pgp_ring_get();
    Buf add = {0};
    for (int i = 0; to.n > 1 && i < to.n; i++) {
        const char *who = to.v[i].email;
        const PgpCert *c = pgp_ring_find(r, who, CAN_ENCRYPT, false);
        PgpCert *peer = c ? NULL : pgp_peer_cert(who, true);
        Buf key = {0};
        if ((c || peer) && !strpbrk(who, "; \t") && small_key(c ? c : peer, who, &key)) {
            buf_str(&add, "Autocrypt-Gossip: ");
            put_field(who, false, &key, &add);
            buf_str(&add, "\r\n");
        }
        buf_free(&key);
        pgp_cert_free(peer);
    }
    pgp_ring_put(r);
    if (add.n) { buf_add(&add, inner->p, inner->n); wipe(inner->p, inner->n); take(inner, &add); }
    for (int i = 0; i < to.n; i++) free(to.v[i].email);
    vec_free(&to);
}

// ── Advice ──────────────────────────────────────────────────────
bool pgp_autocrypt_peer(const char *email, AutocryptPeer *out) {
    Peer p;
    *out = (AutocryptPeer){0};
    if (!email || !strchr(email, '@')) return false;
    bool ok = peer_load(email, &p);
    PgpCert *c = ok ? best_key(&p, &out->second_hand) : NULL;
    if (c) {
        name_of(c, out->fingerprint);
        out->prefers = p.mutual && !out->second_hand;
        out->accepted = str_eq(out->fingerprint, p.accepted);
        out->changed = p.accepted[0] && !out->accepted;
        out->seen = out->second_hand ? p.gossip_time : p.time;
        out->last = p.seen;
    }
    peer_free(&p);
    pgp_cert_free(c);
    return c;
}
AutocryptAdvice pgp_autocrypt_advice(const char *from, const char *const *to, bool answers) {
    bool send, mine, all = true, doubt = false;
    pgp_autocrypt_get(&send, &mine);
    KeyInfo me;
    if (!to || !to[0] || !pgp_find(from, &me) || !me.secret || !me.encrypts) return AC_NONE;
    Ring *r = pgp_ring_get();
    i64 now = time(NULL);
    bool none = false;
    for (int i = 0; to[i] && !none; i++) {
        const PgpCert *own = pgp_ring_find(r, to[i], CAN_ENCRYPT, false);
        AutocryptPeer p;
        bool there = pgp_autocrypt_peer(to[i], &p);
        PgpCert *c = NULL;
        if (own && pgp_cert_key(own, CAN_ENCRYPT, false, now)) { all &= there && p.prefers; continue; } // a key the user brought in himself
        Peer full;
        bool second;
        if (there && peer_load(to[i], &full)) { c = best_key(&full, &second); peer_free(&full); }
        none = !c || !pgp_cert_key(c, CAN_ENCRYPT, false, now);
        pgp_cert_free(c);
        doubt |= p.second_hand || p.seen + OLD < p.last || p.changed;
        all &= p.prefers;
    }
    pgp_ring_put(r);
    if (none) return AC_NONE;
    if (answers) return AC_SUGGEST;
    return doubt ? AC_DOUBTFUL : all && mine ? AC_SUGGEST : AC_POSSIBLE;
}
bool pgp_autocrypt_accept(const char *const *to) {
    bool ok = true;
    for (int i = 0; to && to[i]; i++) {
        AutocryptPeer a;
        pthread_mutex_lock(&peer_lock);
        if (pgp_autocrypt_peer(to[i], &a) && !a.accepted) {
            Peer p;
            if (peer_load(to[i], &p)) { snprintf(p.accepted, sizeof p.accepted, "%.64s", a.fingerprint); ok &= peer_save(&p); }
            peer_free(&p);
        }
        pthread_mutex_unlock(&peer_lock);
    }
    return ok;
}
void pgp_autocrypt_forget(const char *email) {
    pthread_mutex_lock(&peer_lock);
    const bool there = opened();
    if (!email) {
        for (int i = 0; i < held.n; i++) { if (store) store->late(held.v[i].addr, NULL, 0); peer_free(&held.v[i]); }
        vec_free(&held);
        if (!there) late_put(&(Peer){.addr = (char *)EVERYBODY, .afresh = true});
        all_forgotten = !there || !(store->clear() && store->noted());
        files_gone();
    } else {
        char path[4096], *a = xstrdup(email);
        lower(a);
        for (int i = held.n; i-- > 0;) if (str_eq(held.v[i].addr, a)) { peer_free(&held.v[i]); vec_del(&held, i); }
        if (there) store->put(a, NULL, 0), store->noted();
        else vec_push(&held, ((Peer){.addr = xstrdup(a), .afresh = true})), late_put(&held.v[held.n - 1]);
        peer_path(a, path, sizeof path);
        file_later(path, NULL, 0, 0, NULL, NULL);
        free(a);
    }
    pthread_mutex_unlock(&peer_lock);
}

// ── The setup message ───────────────────────────────────────────
static const Mime *setup_part(const Mime *m, int depth) {
    for (; m && depth < 5; m = m->next) {
        if (str_ieq(m->type, "application/autocrypt-setup")) return m;
        const Mime *in = setup_part(m->child, depth + 1);
        if (in) return in;
    }
    return NULL;
}
bool pgp_autocrypt_is_setup(const Mime *m, char begin[8]) {
    char *v = m && m->headers ? mime_header(m->headers, "Autocrypt-Setup-Message", false) : NULL;
    const Mime *p = str_eq(v, "v1") ? setup_part(m, 0) : NULL;
    free(v);
    *begin = 0;
    const char *hint = p && p->body.n ? strcasestr(p->body.p, "Passphrase-Begin:") : NULL;
    if (hint) sscanf(hint + 17, " %7[0-9]", begin);
    return p;
}
CLEAN(bool, pgp_autocrypt_setup, BELOW_256K, (const Mime *m, const char *code, char err[CRYPT_ERR]), (m, code, err)) {
    char begin[8], digits[64];
    int n = 0;
    err[0] = 0;
    if (!pgp_autocrypt_is_setup(m, begin)) { CRYPT_SAY(err, tr("This letter holds no key.")); return false; }
    const Mime *p = setup_part(m, 0);
    for (const char *s = code; *s && n < 60; s++) { // nine times four digits, whatever stands between them
        if (*s < '0' || *s > '9') continue;
        if (n % 5 == 4) digits[n++] = '-';
        digits[n++] = *s;
    }
    digits[n] = 0;
    if (n != 44) { wipe(digits, sizeof digits); CRYPT_SAY(err, tr("The code has 36 digits, in nine groups of four.")); return false; }
    CryptoResult r;
    Mime data = {.type = (char *)"application/octet-stream", .body = p->body};
    pgp_open(&data, digits, &r);
    bool ok = r.decrypted && r.plain.n && pgp_import(r.plain.p, r.plain.n, err);
    if (!r.decrypted) CRYPT_SAY(err, "%s", r.why == WHY_PASS_NEEDED || r.why == WHY_PASS_WRONG ? tr("This code does not open the letter. Compare it with the one the other program shows.") : r.error);
    if (r.plain.p) wipe(r.plain.p, r.plain.n);
    buf_free(&r.plain);
    wipe(digits, sizeof digits);
    return ok;
}
