// Autocrypt, level 1 (autocrypt.org): keys that travel in the letters themselves.
// What is known of somebody is one file, keys/peers/HASH, apart from the key ring.
#include "pim/pgp_int.h"
#include <pthread.h>
#include <time.h>
#include <unistd.h>

enum { OLD = 35 * 86400 }; // no key in his letters for so long: maybe he uses another program now
typedef struct { char *addr; i64 seen, time, gossip_time; bool mutual; char accepted[65]; Buf key, gossip; } Peer;
static pthread_mutex_t peer_lock = PTHREAD_MUTEX_INITIALIZER; // around reading, changing and writing

// ── On disk ─────────────────────────────────────────────────────
static void lower(char *s) { for (; *s; s++) if (*s >= 'A' && *s <= 'Z') *s += 32; }
static void peer_path(const char *addr, char *out, size_t max) {
    u8 h[32];
    char hex[65];
    sha256(addr, strlen(addr), h);
    pgp_hex_of(h, 32, hex, sizeof hex);
    snprintf(out, max, "%s/keys/peers/%s", dir_data(), hex);
}
static void peer_free(Peer *p) { free(p->addr); buf_free(&p->key); buf_free(&p->gossip); }
static bool peer_load(const char *email, Peer *p) {
    char path[4096];
    Buf b = {0};
    *p = (Peer){.addr = xstrdup(email)};
    lower(p->addr);
    peer_path(p->addr, path, sizeof path);
    bool ok = read_file(path, &b) && b.n && str_starts(b.p, "fosta-peer 1\n");
    for (char *s = ok ? b.p : NULL, *next; s; s = next) {
        next = strchr(s, '\n');
        if (next) *next++ = 0;
        char *v = strchr(s, ' ');
        if (!v) continue;
        *v++ = 0;
        if (str_eq(s, "addr")) ok = str_eq(v, p->addr);
        else if (str_eq(s, "seen")) p->seen = atoll(v);
        else if (str_eq(s, "time")) p->time = atoll(v);
        else if (str_eq(s, "gossip-time")) p->gossip_time = atoll(v);
        else if (str_eq(s, "mutual")) p->mutual = *v == '1';
        else if (str_eq(s, "accepted")) snprintf(p->accepted, sizeof p->accepted, "%.64s", v);
        else if (str_eq(s, "key")) base64_decode(v, strlen(v), &p->key);
        else if (str_eq(s, "gossip")) base64_decode(v, strlen(v), &p->gossip);
    }
    buf_free(&b);
    return ok;
}
static bool peer_save(const Peer *p) {
    char path[4096];
    snprintf(path, sizeof path, "%s/keys/peers", dir_data());
    if (!make_dirs(path)) return false;
    peer_path(p->addr, path, sizeof path);
    Buf b = {0};
    buf_fmt(&b, "fosta-peer 1\naddr %s\nseen %lld\ntime %lld\nmutual %d\n", p->addr, (long long)p->seen, (long long)p->time, p->mutual);
    if (p->accepted[0]) buf_fmt(&b, "accepted %s\n", p->accepted);
    if (p->key.n) { buf_str(&b, "key "); base64_encode(p->key.p, p->key.n, false, &b); buf_ch(&b, '\n'); }
    if (p->gossip.n) { buf_fmt(&b, "gossip-time %lld\ngossip ", (long long)p->gossip_time); base64_encode(p->gossip.p, p->gossip.n, false, &b); buf_ch(&b, '\n'); }
    bool ok = write_file(path, b.p, b.n, 0600);
    buf_free(&b);
    return ok;
}
static PgpCert *key_of(const Buf *raw) {
    if (!raw->n) return NULL;
    Rd r = pgp_rd_of(raw->p, raw->n);
    bool more;
    PgpCert *c = pgp_cert_read(&r, &more);
    if (c && (more || r.bad || pgp_cert_is_secret(c))) { pgp_cert_free(c); return NULL; }
    if (c) pgp_cert_judge(c, time(NULL));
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
    bool ok = strlen(v) < 200000, have = false;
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
    ok = c && c->c.v[0].key.bound;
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
    if ((known || change) && t > p.seen) { p.seen = t; change = true; }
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
    char path[4096];
    Buf b = {0};
    settings_path(path, sizeof path);
    bool there = read_file(path, &b) && b.n >= 2;
    *send = !there || b.p[0] == '1';
    *prefer = there && b.p[1] == '1';
    buf_free(&b);
}
void pgp_autocrypt_set(bool send, bool prefer) {
    char path[4096];
    snprintf(path, sizeof path, "%s/keys", dir_data());
    make_dirs(path);
    settings_path(path, sizeof path);
    write_file(path, (char[]){send ? '1' : '0', prefer ? '1' : '0', '\n'}, 3, 0600);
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
    char path[4096], *a = xstrdup(email);
    lower(a);
    peer_path(a, path, sizeof path);
    pthread_mutex_lock(&peer_lock);
    unlink(path);
    pthread_mutex_unlock(&peer_lock);
    free(a);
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
bool pgp_autocrypt_setup(const Mime *m, const char *code, char err[CRYPT_ERR]) {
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
    if (n != 44) { CRYPT_SAY(err, tr("The code has 36 digits, in nine groups of four.")); return false; }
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
