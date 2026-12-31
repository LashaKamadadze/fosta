#include "pim/pgp_int.h"
#include <dirent.h>
#include <pthread.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>

// One file per certificate, binary, named by its fingerprint. Readers hold a
// ring that never changes; a change on disk makes the next one.
static pthread_mutex_t ring_lock = PTHREAD_MUTEX_INITIALIZER, write_lock = PTHREAD_MUTEX_INITIALIZER;
static Ring *current;

static bool key_path(const PgpCert *c, char *out, size_t max) {
    char hex[65];
    const PgpKey *k = &c->c.v[0].key;
    pgp_hex_of(k->fpr, k->fpr_n, hex, sizeof hex);
    return snprintf(out, max, "%s/keys/%s.pgp", dir_data(), hex) < (int)max;
}
static int by_name(const void *a, const void *b) {
    const PgpCert *x = *(PgpCert *const *)a, *y = *(PgpCert *const *)b;
    int s = pgp_cert_is_secret(y) - pgp_cert_is_secret(x);
    s = s ? s : strcasecmp(x->name, y->name);
    return s ? s : memcmp(x->c.v[0].key.fpr, y->c.v[0].key.fpr, 32);
}
static PgpCert *cert_load(const char *path) {
    Buf b = {.secret = true};
    PgpCert *c = NULL;
    bool more;
    if (read_file(path, &b) && b.n) { Rd in = pgp_rd_of(b.p, b.n); c = pgp_cert_read(&in, &more); }
    buf_free(&b);
    return c;
}
static Ring *ring_load(void) {
    Ring *r = xcalloc(1, sizeof *r);
    r->refs = 1;
    r->dirs = dirs_here();
    char path[4096];
    snprintf(path, sizeof path, "%s/keys", dir_data());
    DIR *d = opendir(path);
    i64 now = time(NULL);
    for (struct dirent *e; d && (e = readdir(d));) {
        if (!str_ends(e->d_name, ".pgp")) continue;
        if (snprintf(path, sizeof path, "%s/keys/%s", dir_data(), e->d_name) >= (int)sizeof path) continue;
        PgpCert *c = cert_load(path);
        if (c) { pgp_cert_judge(c, now); vec_push(&r->certs, c); }
    }
    if (d) closedir(d);
    if (r->certs.n) qsort(r->certs.v, (size_t)r->certs.n, sizeof *r->certs.v, by_name);
    return r;
}
static void ring_free(Ring *r) {
    for (int i = 0; i < r->certs.n; i++) pgp_cert_free(r->certs.v[i]);
    vec_free(&r->certs);
    free(r);
}
static void ring_renew(void) {
    Ring *r = ring_load();
    pthread_mutex_lock(&ring_lock);
    Ring *old = current;
    current = r;
    bool last = old && !--old->refs;
    pthread_mutex_unlock(&ring_lock);
    if (last) ring_free(old);
}
Ring *pgp_ring_get(void) {
    pthread_mutex_lock(&ring_lock);
    Ring *old = current && current->dirs != dirs_here() ? current : NULL; // of the demo, or from before it
    if (old || !current) current = ring_load();
    current->refs++;
    Ring *r = current;
    bool last = old && !--old->refs;
    pthread_mutex_unlock(&ring_lock);
    if (last) ring_free(old);
    return r;
}
void pgp_ring_put(Ring *r) {
    pthread_mutex_lock(&ring_lock);
    bool last = !--r->refs;
    pthread_mutex_unlock(&ring_lock);
    if (last) ring_free(r);
}

// ── Looking up ──────────────────────────────────────────────────
static bool is_fingerprint(const char *s, char hex[65]) { // or a long key id; spaces may be in it
    size_t n = 0;
    if (str_istarts(s, "0x")) s += 2;
    for (; *s; s++) {
        if (*s == ' ') continue;
        if (!strchr("0123456789abcdefABCDEF", *s) || n >= 64) return false;
        hex[n++] = *s >= 'a' ? (char)(*s - 32) : *s;
    }
    hex[n] = 0;
    return n == 16 || n == 40 || n >= 63; // 63: a long one cut to fit KeyInfo
}
static bool cert_named(const PgpCert *c, const char *hex) {
    size_t n = strlen(hex);
    char t[65];
    for (int i = 0; i < c->c.n; i++) {
        const PgpKey *k = &c->c.v[i].key;
        if (!k->ver || (i && !k->bound)) continue;
        if (n == 16) pgp_hex_of(k->id, 8, t, sizeof t); else pgp_hex_of(k->fpr, k->fpr_n, t, sizeof t);
        if (!strncmp(t, hex, n)) return true;
    }
    return false;
}
const PgpCert *pgp_ring_find(const Ring *r, const char *who, int flags, bool secret) {
    if (!who || !*who) return NULL;
    i64 now = time(NULL);
    char hex[65];
    bool by_key = is_fingerprint(who, hex);
    const PgpCert *best = NULL;
    int score = -1;
    for (int i = 0; i < r->certs.n; i++) {
        const PgpCert *c = r->certs.v[i];
        if (secret && !pgp_cert_is_secret(c)) continue;
        if (!(by_key ? cert_named(c, hex) : pgp_cert_has_email(c, who))) continue;
        int s = pgp_cert_key(c, flags ? flags : CAN_SIGN | CAN_ENCRYPT, secret, now) ? 2 : 0;
        s += pgp_cert_is_secret(c);
        if (s > score || (s == score && c->c.v[0].key.created > best->c.v[0].key.created)) { best = c; score = s; }
    }
    return best;
}
const PgpKey *pgp_ring_issuer(const Ring *r, const Sig *s, const PgpCert **cert) {
    const PgpKey *found = NULL;
    for (int i = 0; i < r->certs.n; i++)
        for (int k = 0; k < r->certs.v[i]->c.n; k++) {
            const PgpKey *key = &r->certs.v[i]->c.v[k].key;
            // A key hung onto somebody else's certificate without its consent does not count
            if (!key->ver || !pgp_sig_by(s, key) || (found && !(key->bound && key->flags & CAN_SIGN))) continue;
            found = key;
            *cert = r->certs.v[i];
        }
    return found;
}

// ── Changing ────────────────────────────────────────────────────
static void keys_sure(void) { // the names there, new and deleted: a key that was just made may be nowhere else, and one that is not trusted any more must not come back
    char path[4096];
    if (snprintf(path, sizeof path, "%s/keys", dir_data()) < (int)sizeof path) sync_path(path);
}
// A file of this very key that is not in the ring, for it could not be read. Its private half may be in it, and what is saved now would take its place: so it is
// read once more, and if that does not help it is kept beside
static PgpCert *unread(PgpCert *c) {
    char path[4096], to[4200];
    if (!key_path(c, path, sizeof path) || access(path, F_OK)) return c;
    PgpCert *was = cert_load(path), *both = was ? pgp_cert_merge(was, c) : NULL;
    pgp_cert_free(was);
    if (both) { pgp_cert_free(c); return both; }
    for (int i = 0; i < 100; i++) {
        snprintf(to, sizeof to, "%s.unreadable-%d", path, i);
        if (access(to, F_OK)) { rename(path, to); break; }
    }
    return c;
}
static bool cert_save(const PgpCert *c) {
    char path[4096];
    snprintf(path, sizeof path, "%s/keys", dir_data());
    if (!make_dirs(path) || !key_path(c, path, sizeof path)) return false;
    Buf b = {.secret = true};
    pgp_cert_write(c, true, &b);
    bool ok = write_file(path, b.p, b.n, 0600);
    if (ok) keys_sure();
    buf_free(&b);
    return ok;
}
bool pgp_rev_path(const PgpCert *c, char *out, size_t max) {
    if (!key_path(c, out, max)) return false;
    memcpy(out + strlen(out) - 3, "rev", 3);
    return true;
}
// The certificate anew, and with it the ring. write_lock is held
static bool replace(const Buf *packets, char err[CRYPT_ERR]) {
    Rd in = pgp_rd_of(packets->p, packets->n);
    bool more;
    PgpCert *c = packets->n ? pgp_cert_read(&in, &more) : NULL;
    bool ok = c && cert_save(c);
    pgp_cert_free(c);
    if (ok) ring_renew();
    else CRYPT_SAY(err, tr("The key could not be saved."));
    return ok;
}
// A revocation certificate is a lone signature: it goes to the key that made it
static bool add_revocation(const Ring *r, Bytes body, char err[CRYPT_ERR]) {
    Sig s;
    if (!pgp_sig_parse(body, &s) || s.type != 0x20) return false;
    for (int i = 0; i < r->certs.n; i++) {
        const PgpCert *c = r->certs.v[i];
        if (!pgp_sig_by(&s, &c->c.v[0].key)) continue;
        Buf out = {.secret = true};
        pgp_comp_write(&c->c.v[0], true, &out);
        pgp_pkt_put(&out, PKT_SIG, body.p, body.n);
        for (int k = 1; k < c->c.n; k++) pgp_comp_write(&c->c.v[k], true, &out);
        Rd in = pgp_rd_of(out.p, out.n);
        bool more;
        PgpCert *now = pgp_cert_read(&in, &more);
        if (now) pgp_cert_judge(now, time(NULL));
        bool ok = now && now->c.v[0].key.revoked && replace(&out, err);
        pgp_cert_free(now);
        buf_free(&out);
        return ok;
    }
    CRYPT_SAY(err, tr("This withdraws a key you do not have."));
    return false;
}
bool pgp_ring_edit(const char *fingerprint, bool need_key, const char *pass, PgpEdit fn, void *arg, char err[CRYPT_ERR]) {
    pthread_mutex_lock(&write_lock);
    Ring *r = pgp_ring_get();
    const PgpCert *c = strchr(fingerprint, '@') ? NULL : pgp_ring_find(r, fingerprint, 0, false);
    Secret s = {0};
    Buf out = {.secret = true};
    i64 now = time(NULL);
    bool ok = c;
    err[0] = 0;
    if (!c) CRYPT_SAY(err, tr("This key is not there any more."));
    else if (need_key && !pgp_key_has_secret(&c->c.v[0].key)) {
        CRYPT_SAY(err, tr("Only the owner can change a key, and its secret half is not here."));
        ok = false;
    } else if (need_key) {
        Unlock u = pgp_key_unlock(&c->c.v[0].key, false, pass && *pass ? pass : NULL, &s);
        if (u != UNLOCK_OK) { pgp_unlock_error(u, c->name, err); ok = false; }
    }
    ok = ok && fn(c, &s, now, arg, &out, err) && replace(&out, err);
    char path[4096];
    if (ok && s.n && pgp_rev_path(c, path, sizeof path) && access(path, F_OK)) { // a key from elsewhere: now we can make one
        Buf text = {0};
        pgp_rev_make(c, &s, now, &text);
        if (text.n) write_file(path, text.p, text.n, 0600);
        buf_free(&text);
    }
    if (!ok && !err[0]) CRYPT_SAY(err, tr("The key could not be changed."));
    wipe(&s, sizeof s);
    buf_free(&out);
    pgp_ring_put(r);
    pthread_mutex_unlock(&write_lock);
    return ok;
}
bool pgp_ring_add(const u8 *p, size_t n, int *added, char err[CRYPT_ERR]) {
    pthread_mutex_lock(&write_lock);
    Ring *r = pgp_ring_get();
    Rd in = pgp_rd_of(p, n);
    i64 now = time(NULL);
    bool more, ok = true;
    Pkt lone;
    for (Rd at = in; pgp_pkt_next(&at, &lone); in = at) {
        if (lone.tag == PKT_SIG && !lone.own.p && add_revocation(r, lone.body, err)) { // what comes behind it is joined with the withdrawn key (640)
            ++*added;
            pgp_ring_put(r);
            r = pgp_ring_get();
        }
        pgp_pkt_free(&lone);
        if (lone.tag != PKT_SIG) break;
    }
    more = pgp_rd_left(&in) > 0;
    Vec(PgpCert *) saved = {0}; // by this very call: the same key may come once more, without its private half, and the ring is still the one of before (640)
    while (more && ok) {
        PgpCert *c = pgp_cert_read(&in, &more);
        if (!c) continue;
        bool joined = false;
        for (int i = saved.n + r->certs.n; i-- > 0;) {
            const PgpCert *was = i >= r->certs.n ? saved.v[i - r->certs.n] : r->certs.v[i];
            const PgpKey *a = &was->c.v[0].key, *b = &c->c.v[0].key;
            if (a->fpr_n != b->fpr_n || memcmp(a->fpr, b->fpr, a->fpr_n)) continue;
            PgpCert *both = pgp_cert_merge(was, c);
            if (both) { pgp_cert_free(c); c = both; joined = true; }
            break;
        }
        if (!joined) c = unread(c);
        pgp_cert_judge(c, now);
        const PgpKey *main = &c->c.v[0].key;
        if (main->algo > ALG_RSA_S && main->curve == CV_NONE) CRYPT_SAY(err, tr("This is a kind of key that is not supported."));
        else if (!main->bound && !main->revoked) CRYPT_SAY(err, tr("This key has no valid signature of its own, so it cannot be used."));
        else if (!cert_save(c)) { CRYPT_SAY(err, tr("The key could not be saved.")); ok = false; }
        else { ++*added; vec_push(&saved, c); continue; }
        pgp_cert_free(c);
    }
    for (int i = 0; i < saved.n; i++) pgp_cert_free(saved.v[i]);
    vec_free(&saved);
    pgp_ring_put(r);
    if (*added) ring_renew();
    pthread_mutex_unlock(&write_lock);
    return ok;
}
void pgp_init(void) { pgp_ring_put(pgp_ring_get()); }
bool pgp_import(const char *p, size_t n, char err[CRYPT_ERR]) {
    int added = 0;
    bool ok = true, seen = false;
    err[0] = 0;
    if (n && (u8)*p >> 7) ok = pgp_ring_add((const u8 *)p, n, &added, err);
    else for (const char *at = p, *end = p + n; ok && at < end;) {
        char kind[40];
        Buf b = {.secret = true};
        bool got = pgp_armor_next(&at, end, kind, &b);
        if (got && str_ends(kind, "KEY BLOCK")) { seen = true; ok = pgp_ring_add((u8 *)b.p, b.n, &added, err); }
        buf_free(&b);
    }
    if (added) err[0] = 0;
    else if (!err[0]) CRYPT_SAY(err, seen ? tr("The key in this file is damaged or of a kind that is not supported.") : tr("There is no OpenPGP key in this file."));
    return ok && added;
}
bool pgp_delete(const char *fingerprint) {
    pthread_mutex_lock(&write_lock);
    Ring *r = pgp_ring_get();
    const PgpCert *c = pgp_ring_find(r, fingerprint, 0, false);
    char path[4096];
    bool ok = c && !strchr(fingerprint, '@') && key_path(c, path, sizeof path) && !unlink(path);
    pgp_ring_put(r);
    if (ok) keys_sure(), ring_renew();
    pthread_mutex_unlock(&write_lock);
    return ok;
}
bool pgp_export(const char *fingerprint, bool secret, Buf *out) {
    Ring *r = pgp_ring_get();
    const PgpCert *c = pgp_ring_find(r, fingerprint, 0, secret);
    if (c) {
        Buf b = {.secret = true};
        pgp_cert_write(c, secret, &b);
        pgp_armor_put(secret ? "PRIVATE KEY BLOCK" : "PUBLIC KEY BLOCK", b.p, b.n, out);
        buf_free(&b);
    }
    pgp_ring_put(r);
    return c != NULL;
}
static void info_of(const PgpCert *c, KeyInfo *out) {
    const PgpKey *k = &c->c.v[0].key;
    i64 now = time(NULL);
    *out = (KeyInfo){.secret = pgp_cert_is_secret(c), .encrypts = pgp_cert_key(c, CAN_ENCRYPT, false, now), .created = k->created, .expires = k->expires};
    out->expired = !pgp_key_good(c, k, now);
    out->revoked = k->revoked == 2 || (k->revoked && k->revoked_at <= now);
    for (int i = 0; i < c->c.n; i++) out->locked |= pgp_key_has_secret(&c->c.v[i].key) && c->c.v[i].key.secret.p[0];
    snprintf(out->name, sizeof out->name, "%s", c->name);
    pgp_hex_of(k->fpr, k->fpr_n, out->fingerprint, sizeof out->fingerprint);
}
int pgp_addresses(const char *fingerprint, char (*out)[256], int max) {
    Ring *r = pgp_ring_get();
    const PgpCert *c = pgp_ring_find(r, fingerprint, 0, false);
    int n = 0;
    for (int i = 0; c && i < c->c.n && n < max; i++)
        if (c->c.v[i].tag == PKT_UID && c->c.v[i].valid) pgp_show_name(c->c.v[i].body, out[n++], 256);
    pgp_ring_put(r);
    return n;
}
int pgp_keys(KeyInfo *out, int max) {
    Ring *r = pgp_ring_get();
    int n = MIN(r->certs.n, max);
    for (int i = 0; i < n; i++) info_of(r->certs.v[i], out + i);
    pgp_ring_put(r);
    return n;
}
bool pgp_find(const char *email, KeyInfo *out) {
    Ring *r = pgp_ring_get();
    const PgpCert *c = pgp_ring_find(r, email, CAN_ENCRYPT, false);
    if (c) info_of(c, out);
    pgp_ring_put(r);
    if (c && out->encrypts) return true;
    PgpCert *peer = pgp_peer_cert(email, true);
    if (!peer) return c != NULL;
    if (!c || pgp_cert_key(peer, CAN_ENCRYPT, false, time(NULL))) { info_of(peer, out); out->unconfirmed = true; }
    pgp_cert_free(peer);
    return true;
}
