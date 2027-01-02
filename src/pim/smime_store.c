#include "pim/smime_int.h"
#include "sys/sys.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdatomic.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

// ── Private keys ────────────────────────────────────────────────
static bool take_num(Der *d, u8 *out, size_t max, size_t *n) {
    DerItem it;
    if (!smime_der_take(d, 0x02, &it) || !it.body.n || it.body.p[0] >> 7) return false;
    while (it.body.n && !it.body.p[0]) it.body.p++, it.body.n--;
    if (it.body.n > max) return false;
    memcpy(out, it.body.p, it.body.n);
    *n = it.body.n;
    return it.body.n > 0;
}
bool smime_priv_parse(Der d, PrivKey *k) {
    *k = (PrivKey){0};
    DerItem seq, alg, key, it;
    Der oid, par;
    u32 ver;
    if (!smime_der_take(&d, 0x30, &seq) || !smime_der_small(&seq.body, &ver) || !smime_der_take(&seq.body, 0x30, &alg) || !smime_der_alg(alg.body, &oid, &par) ||
        !smime_der_take(&seq.body, 0x04, &key)) return false;
    d = key.body;
    if (OID_IS(oid, OID_RSA)) {
        u8 e[1024];
        size_t en;
        k->type = PK_RSA;
        return smime_der_take(&d, 0x30, &seq) && smime_der_small(&seq.body, &ver) && take_num(&seq.body, k->n, sizeof k->n, &k->nn) &&
               take_num(&seq.body, e, sizeof e, &en) && take_num(&seq.body, k->d, sizeof k->d, &k->dn);
    }
    if (OID_IS(oid, OID_ED25519) || OID_IS(oid, OID_X25519)) {
        if (!smime_der_take(&d, 0x04, &it) || it.body.n != 32) return false;
        memcpy(k->d, it.body.p, k->dn = 32);
        k->type = oid.p[2] == 0x70 ? PK_ED25519 : PK_X25519;
        k->nn = 0;
        if (k->type == PK_ED25519) ed25519_public(k->pub, k->d); else x25519_base(k->pub, k->d);
        return true;
    }
    if (!OID_IS(oid, OID_EC) || !smime_der_take(&par, 0x06, &it)) return false;
    k->type = OID_IS(it.body, OID_P256) ? PK_P256 : OID_IS(it.body, OID_P384) ? PK_P384 : PK_NONE;
    size_t wide = k->type == PK_P256 ? 32 : 48;
    if (!k->type || !smime_der_take(&d, 0x30, &seq) || !smime_der_small(&seq.body, &ver) || !smime_der_take(&seq.body, 0x04, &it) || it.body.n > wide) return false;
    k->dn = wide;
    memcpy(k->d + wide - it.body.n, it.body.p, it.body.n);
    return ec_public(k->type == PK_P256 ? EC_P256 : EC_P384, k->pub, k->d);
}
bool smime_priv_fits(const PrivKey *k, const Cert *c) {
    if (k->type == PK_RSA) return (c->key_type == PK_RSA || c->key_type == PK_RSA_PSS) && c->key_n.n == k->nn && !memcmp(c->key_n.p, k->n, k->nn);
    return k->type && k->type == c->key_type && !memcmp(c->key_point.p, k->pub, c->key_point.n);
}

// ── Certificates and keys on disk ───────────────────────────────
// ID.crt is the certificate, ID.p8 its private key, sealed with a random key
// that the Secret Service keeps, ID.marks the CAP_ bits, ID.withdrawn when and why its issuer has withdrawn it.
static bool store_path(char *out, size_t max, const char *id, const char *end) {
    return snprintf(out, max, "%s/keys/%s%s", dir_data(), id, end) < (int)max;
}
void smime_cert_id(Der cert, char out[65]) {
    u8 h[32];
    sha256(cert.p, cert.n, h);
    pgp_hex_of(h, 32, out, 65);
}
static int marks_of(const char *id) {
    char path[4096];
    Buf b = {0};
    int v = store_path(path, sizeof path, id, ".marks") && read_file(path, &b) && b.n ? atoi(b.p) : 0;
    buf_free(&b);
    return v;
}
// ── What is known to be withdrawn ───────────────────────────────
// ID.withdrawn: one record for each certificate, and everybody asks that. It only grows: what was withdrawn for good never goes, and for each reason the
// newest dated word about a hold stands. It is made with the certificate, blank, and written in its place: on a full disk there would be no room for a new
// file. Two places, written in turn, each with a sum: whatever a power cut leaves of the one, the other says what was known before. What cannot be written
// all the same is kept in memory, and tried again
enum { SLOT = 1024 };
static atomic_uint changes; // to what lies in the folder
static Vec(Memo) unsaved;
static pthread_mutex_t note_mu = PTHREAD_RECURSIVE_MUTEX_INITIALIZER_NP; // of these. Whoever wraps keys holds it and asks once more; for that the one of smime_crl.c may be taken under it, and never the other way round
static void slot_sum(const char *t, size_t n, char sum[33]) { u8 h[32]; sha256(t, n, h); pgp_hex_of(h, 16, sum, 33); }
static void slot_write(const Memo *m, char t[SLOT + 1]) {
    char sum[33];
    int k = snprintf(t, SLOT, "w3 %u %lld %d %lld %.32s", m->turn, (long long)m->when, m->reason, (long long)m->of, *m->asked ? m->asked : "-");
    for (int i = 0; i < 8; i++) k += snprintf(t + k, (size_t)(SLOT - k), " %lld %lld %llu %u", (long long)m->on[i].of, (long long)m->on[i].held, (unsigned long long)m->on[i].number, m->on[i].scope);
    slot_sum(t, (size_t)k, sum);
    k += snprintf(t + k, (size_t)(SLOT - k), " %s", sum);
    memset(t + k, ' ', (size_t)(SLOT - k)), t[SLOT - 1] = '\n', t[SLOT] = 0;
}
static i64 a_day(long long t) { return CLAMP(t, 0, 253402300799); } // the end of 9999
static bool slot_read(const char *p, Memo *m) {
    char t[SLOT + 1], asked[33], sum[33], is[33];
    long long v[18];
    unsigned long long number[8];
    unsigned scope[8];
    int at = 0, n;
    memcpy(t, p, SLOT), t[SLOT] = 0;
    if (sscanf(t, "w3 %u %lld %d %lld %32s%n", &m->turn, &v[0], &m->reason, &v[1], asked, &at) != 5 || !at) return false;
    for (int i = 0; i < 8; i++) { if (sscanf(t + at, " %lld %lld %llu %u%n", &v[2 + 2 * i], &v[3 + 2 * i], &number[i], &scope[i], &n) != 4) return false; at += n; }
    slot_sum(t, (size_t)at, is);
    if (sscanf(t + at, "%32s", sum) != 1 || strcmp(sum, is)) return false;
    m->when = a_day(v[0]), m->of = a_day(v[1]);
    for (int i = 0; i < 8; i++) m->on[i].of = a_day(v[2 + 2 * i]), m->on[i].held = a_day(v[3 + 2 * i]), m->on[i].number = number[i], m->on[i].scope = scope[i];
    snprintf(m->asked, sizeof m->asked, "%s", *asked == '-' ? "" : asked);
    return true;
}
// Three answers, and "nothing" is only what is certainly not there. LOST: something stands there, or nobody can tell, and it is not a record
typedef enum { NOTE_NONE, NOTE_READ, NOTE_LOST } NoteState;
static NoteState memo_read(const char *id, Memo *n) {
    char path[4096];
    Buf b = {0};
    *n = (Memo){0};
    snprintf(n->id, sizeof n->id, "%.64s", id);
    if (!store_path(path, sizeof path, id, ".withdrawn")) return NOTE_LOST;
    if (!read_file(path, &b)) { const int why = errno; struct stat st; buf_free(&b); return why == ENOENT && lstat(path, &st) && errno == ENOENT ? NOTE_NONE : NOTE_LOST; }
    Memo one[2] = {0};
    bool good[2] = {0};
    for (int i = 0; i < 2; i++) good[i] = b.n == 2 * SLOT && slot_read(b.p + i * SLOT, &one[i]);
    NoteState is = good[0] || good[1] ? NOTE_READ : NOTE_LOST;
    if (is == NOTE_READ) {
        const Memo *m = !good[1] || (good[0] && one[0].turn > one[1].turn) ? &one[0] : &one[1];
        *n = *m;
        snprintf(n->id, sizeof n->id, "%.64s", id);
    } else if (b.n && b.n <= 64 && !memchr(b.p, 0, b.n)) { // as versions before this one have written it: when, and why
        long long when = 0, of = 0;
        int reason = 0, end = 0;
        if (sscanf(b.p, "%lld %d%n %lld", &when, &reason, &end, &of) >= 2 && end && reason >= 0 && reason <= 10 && when >= 0) {
            is = NOTE_READ;
            if (when && reason == HOLD) for (int i = 0; i < 8; i++) n->on[i].held = a_day(when), n->on[i].of = a_day(of ? of : when);
            else n->when = a_day(when), n->reason = when ? reason : 0, n->of = a_day(of);
        }
    }
    buf_free(&b);
    return is;
}
static bool same_words(const Memo *a, const Memo *b) {
    bool same = a->when == b->when && a->reason == b->reason && a->of == b->of && !strcmp(a->asked, b->asked);
    for (int i = 0; i < 8; i++) same &= a->on[i].of == b->on[i].of && a->on[i].held == b->on[i].held && a->on[i].number == b->on[i].number && a->on[i].scope == b->on[i].scope;
    return same;
}
static bool keys_sure(void) { // the folder, and the two above it, which may be new as well
    char dir[4096];
    return snprintf(dir, sizeof dir, "%s/keys", dir_data()) < (int)sizeof dir && folders_sure(dir, 3);
}
static bool memo_write(const Memo *n) {
    char path[4096], one[SLOT + 1], t[2 * SLOT];
    Memo is, out = *n;
    const NoteState was = memo_read(n->id, &is);
    if (was == NOTE_READ && same_words(&is, n)) return true;
    if (!store_path(path, sizeof path, n->id, ".withdrawn")) return false;
    out.turn = was == NOTE_READ ? is.turn + 1 : 1;
    slot_write(&out, one), memcpy(t, one, SLOT), memcpy(t + SLOT, one, SLOT);
    struct stat st;
    const int fd = was == NOTE_READ ? open(path, O_WRONLY | O_CLOEXEC | O_NOFOLLOW) : -1;
    bool ok = fd >= 0 && !fstat(fd, &st) && st.st_size == 2 * SLOT && pwrite(fd, t, SLOT, out.turn % 2 * SLOT) == SLOT && !fsync(fd); // never into the place that counts now
    if (fd >= 0) close(fd);
    if (!ok) {
        char dir[4096];
        ok = store_path(dir, sizeof dir, "", "") && make_dirs(dir) && write_file(path, t, 2 * SLOT, 0600) && keys_sure(); // its name as well, or a power cut takes the file away
    }
    return ok;
}
static void memo_join(Memo *m, const Memo *said);
static void memos_retry(void) { // note_mu is held. Over a lost one only "for good" is written, and that is no longer called lost
    for (int i = unsaved.n; i-- > 0;) if (!unsaved.v[i].lost && memo_write(&unsaved.v[i])) vec_del(&unsaved, i);
}
static NoteState memo_now(const char *id, Memo *n) { // note_mu is held
    for (int i = 0; i < unsaved.n; i++) if (!strcmp(unsaved.v[i].id, id)) {
        if (!unsaved.v[i].lost) { *n = unsaved.v[i]; return NOTE_READ; }
        const NoteState is = memo_read(id, n); // and with it what was said since
        memo_join(n, &unsaved.v[i]);
        return is;
    }
    return memo_read(id, n);
}
// Harmless reasons: another name, a new certificate, no more use for it, no more right to it
int smime_gravity(int reason) { return reason == 8 ? 0 : reason == 3 || reason == 4 || reason == 5 || reason == 9 ? 1 : reason == HOLD ? 2 : 3; }
bool smime_worse(int reason, i64 when, int than, i64 then) { const int a = smime_gravity(reason), b = smime_gravity(than); return a != b ? a > b : when < then; }
// The two ways in which a record grows
void memo_gone(Memo *m, i64 when, int reason, i64 of) { // for good: only the worse one counts more
    when = CLAMP(when, 1, 253402300799);
    if (!m->when || smime_worse(reason, when, m->reason, m->when)) m->when = when, m->reason = CLAMP(reason, 0, 10), m->of = of;
}
void memo_word(Memo *m, i64 of, u64 number, u32 scope, int reasons, i64 held) { // what a list of that day says of these reasons; held: since when it is on hold, 0: it is not
    for (int i = 0; i < 8; i++) if (reasons >> (i + 1) & 1) {
        const bool ordered = number && m->on[i].number && number != m->on[i].number && scope == m->on[i].scope; // of one second: by the numbers, which rise with each list (5.2.3)
        const bool later = of != m->on[i].of ? of > m->on[i].of : ordered ? number > m->on[i].number : held && !m->on[i].held; // nobody can tell: then the hold counts
        if (later) m->on[i].of = of, m->on[i].held = held, m->on[i].number = number, m->on[i].scope = scope;
    }
}
i64 memo_held(const Memo *m, i64 *of) { // since when it is on hold, for any reason at all; or 0
    i64 held = 0;
    for (int i = 0; i < 8; i++) if (m->on[i].held && (!held || m->on[i].held < held)) held = m->on[i].held, *of = m->on[i].of;
    return held;
}
static void memo_join(Memo *m, const Memo *said) {
    if (said->when) memo_gone(m, said->when, said->reason, said->of);
    for (int i = 0; i < 8; i++) if (said->on[i].of) memo_word(m, said->on[i].of, said->on[i].number, said->on[i].scope, 2 << i, said->on[i].held);
    if (*said->asked) memcpy(m->asked, said->asked, sizeof m->asked);
}
// The only way in: read, joined and written under one lock (note_mu is held). Gives back what holds
static NoteState memo_put(const char *id, const Memo *said, Memo *now) {
    char path[4096];
    const NoteState was = memo_now(id, now);
    const Memo before = *now;
    memo_join(now, said);
    const bool grown = !same_words(&before, now);
    i64 of;
    now->lost = was == NOTE_LOST && !now->when; // it may have said "for good": nothing that says less is written over it. But in this run it counts
    if (now->lost && !grown) return was;
    // Of one that is not kept here only what speaks against it is remembered; for the others there is room from the start
    const bool wanted = now->lost || now->when || memo_held(now, &of) || was == NOTE_READ || (store_path(path, sizeof path, id, ".crt") && !access(path, F_OK));
    if (!wanted || (!grown && was == NOTE_READ)) return NOTE_READ;
    for (int i = unsaved.n; i-- > 0;) if (!strcmp(unsaved.v[i].id, id)) vec_del(&unsaved, i);
    if (now->lost || !memo_write(now)) vec_push(&unsaved, *now); // also a blank one: its room has to come before the day on which it is needed
    if (now->when != before.when || now->reason != before.reason || memo_held(now, &of) != memo_held(&before, &of)) atomic_fetch_add(&changes, 1);
    return now->lost ? NOTE_LOST : NOTE_READ;
}
Withdrawn smime_store_settle(const char *id, const Memo *said, Withdrawn w) {
    Memo now;
    i64 of = 0, held;
    pthread_mutex_lock(&note_mu);
    i64 before_of = 0;
    Memo before;
    memo_now(id, &before);
    const bool lost = memo_put(id, said, &now) == NOTE_LOST, other = before.when != now.when || before.reason != now.reason || memo_held(&before, &before_of) != memo_held(&now, &of);
    memos_retry();
    pthread_mutex_unlock(&note_mu);
    if (other) smime_list_stale(id);
    if (now.when) w.is = LIST_WITHDRAWN, w.when = now.when, w.reason = now.reason, w.of = now.of;
    else if ((held = memo_held(&now, &of))) { if (w.coming) w.is = LIST_COMING; else w.is = LIST_WITHDRAWN, w.when = held, w.reason = HOLD, w.of = of; }
    else if (lost && !w.coming) w.is = LIST_UNSURE;
    if (lost) w.why = LISTS_NO_NOTE, w.unsure = true;
    return w;
}
bool smime_store_asked(const char *id, const char *chain, bool now) { // now: she was asked just now
    Memo m, said = {0};
    pthread_mutex_lock(&note_mu);
    if (now) snprintf(said.asked, sizeof said.asked, "%.32s", chain), memo_put(id, &said, &m);
    const bool is = memo_now(id, &m) == NOTE_READ && *m.asked && !strcmp(m.asked, chain);
    pthread_mutex_unlock(&note_mu);
    return is;
}
// Nobody can write a record between these two
void smime_store_hold(void) { pthread_mutex_lock(&note_mu); }
void smime_store_let(void) { pthread_mutex_unlock(&note_mu); }
void smime_store_notes(void) { pthread_mutex_lock(&note_mu); memos_retry(); pthread_mutex_unlock(&note_mu); }
i64 smime_store_withdrawn_when(const char *id, int *reason, i64 *of) {
    Memo n;
    pthread_mutex_lock(&note_mu);
    memo_now(id, &n);
    pthread_mutex_unlock(&note_mu);
    *reason = n.when ? n.reason : HOLD, *of = n.of;
    return n.when ? n.when : memo_held(&n, of);
}
void smime_store_free(StoredCerts *s) {
    for (int i = 0; i < s->n; i++) { buf_free(&s->v[i].der); buf_free(&s->v[i].key); }
    vec_free(s);
}
void smime_store_load(StoredCerts *out) {
    char path[4096];
    store_path(path, sizeof path, "", "");
    DIR *d = opendir(path);
    for (struct dirent *e; d && (e = readdir(d)) && out->n < 5000;) {
        size_t n = strlen(e->d_name);
        if (n != 68 || strcmp(e->d_name + 64, ".crt")) continue;
        StoredCert s = {0};
        memcpy(s.id, e->d_name, 64);
        char is[65];
        bool ok = store_path(path, sizeof path, s.id, ".crt") && read_file(path, &s.der) && s.der.n && cert_parse((u8 *)s.der.p, s.der.n, &s.c);
        if (ok) smime_cert_id(s.c.whole, is);
        if (!ok || strcmp(is, s.id)) { buf_free(&s.der); continue; }
        if (store_path(path, sizeof path, s.id, ".p8")) read_file(path, &s.key);
        s.marks = marks_of(s.id);
        s.withdrawn = smime_store_withdrawn_when(s.id, &s.reason, &(i64){0});
        vec_push(out, s);
    }
    if (d) closedir(d);
}
static void names_sure(void) { // of what was just put there or deleted: a file system may do that much later
    atomic_fetch_add(&changes, 1);
    keys_sure();
}
static bool seal_read(const char *name, u8 key[32], SecretStatus *is) {
    char *s = secret_read(name, "key", is);
    bool ok = s && strlen(s) == 64;
    memset(key, 0, 32);
    for (int i = 0; ok && i < 64; i++) {
        const char *digits = "0123456789ABCDEF", *at = memchr(digits, s[i], 16);
        if (!at) ok = false;
        else key[i / 2] = (u8)(key[i / 2] << 4 | (at - digits));
    }
    if (!ok) wipe(key, 32); // the half that could be read
    if (s) wipe(s, strlen(s));
    free(s);
    return ok;
}
static bool seal_key(const char *id, u8 key[32], bool make) { // make: under the lock (smime_store_add)
    char name[80], hex[65];
    SecretStatus is;
    snprintf(name, sizeof name, "smime-%s", id);
    const bool there = seal_read(name, key, &is);
    if (!make) return there;
    // The one it is sealed with already, if there is one: under a new one the old file would open no more, and if the new file does not get onto the disk the key is lost.
    // Saved once more all the same: the run that made it may have been killed before it was certain (612)
    switch (is) {
    case SECRET_READ: if (!there) return false; break; // what stands there is no key: somebody else's, or damaged. It stays
    case SECRET_LATER: return false; // a keyring that is closed or does not answer may well have it (643)
    case SECRET_ABSENT: random_bytes(key, 32); break;
    }
    pgp_hex_of(key, 32, hex, sizeof hex);
    bool ok = secret_set(name, "key", hex);
    wipe(hex, sizeof hex);
    if (!ok) return false;
    u8 back[32]; // what stands there now, and not what we believe
    WIPE_AFTER(back);
    return seal_read(name, back, &is) && ct_equal(back, key, 32);
}
CLEAN(bool, smime_store_unlock, BELOW_256K, (const StoredCert *s, PrivKey *out), (s, out)) {
    u8 key[32];
    WIPE_AFTER(key);
    if (s->key.n < 28 || !seal_key(s->id, key, false)) return false;
    size_t n = s->key.n - 28;
    u8 *t = xmalloc(n);
    const u8 *p = (u8 *)s->key.p;
    Aes a;
    aes_init(&a, key, 256);
    bool ok = aes_gcm_open(&a, p, s->id, 64, p + 12, n, p + 12 + n, t) && smime_priv_parse((Der){t, n}, out) && smime_priv_fits(out, &s->c);
    if (!ok) wipe(out, sizeof *out);
    wipe(t, n);
    wipe(&a, sizeof a);
    free(t);
    return ok;
}
const StoredCert *smime_store_by_id(const StoredCerts *s, Der cert) {
    for (int i = 0; i < s->n; i++) if (s->v[i].der.n == cert.n && !memcmp(s->v[i].der.p, cert.p, cert.n)) return &s->v[i];
    return NULL;
}
static bool store_add(Der cert, const Buf *pkcs8, int marks, char err[CRYPT_ERR]) {
    char id[65], path[4096];
    smime_cert_id(cert, id);
    store_path(path, sizeof path, "", "");
    bool ok = make_dirs(path) && store_path(path, sizeof path, id, ".crt") && write_file(path, cert.p, cert.n, 0600);
    if (ok && (marks |= marks_of(id))) {
        char t[16];
        int n = snprintf(t, sizeof t, "%d", marks);
        ok = store_path(path, sizeof path, id, ".marks") && write_file(path, t, (size_t)n, 0600);
    }
    if (ok && pkcs8) {
        u8 key[32], *t = xmalloc(pkcs8->n + 28);
        WIPE_AFTER(key);
        if (!seal_key(id, key, true)) {
            CRYPT_SAY(err, tr("The key could not be saved: your keyring did not take it. Unlock it and try again."));
            free(t);
            return false;
        }
        random_bytes(t, 12);
        Aes a;
        aes_init(&a, key, 256);
        aes_gcm_seal(&a, t, id, 64, (u8 *)pkcs8->p, pkcs8->n, t + 12, t + 12 + pkcs8->n);
        ok = store_path(path, sizeof path, id, ".p8") && write_file(path, t, pkcs8->n + 28, 0600);
        wipe(&a, sizeof a);
        free(t);
    }
    if (ok) {
        pthread_mutex_lock(&note_mu);
        memo_put(id, &(Memo){0}, &(Memo){0}); // room for what may have to be written there
        bool room = true;
        for (int i = 0; i < unsaved.n; i++) room &= strcmp(unsaved.v[i].id, id) != 0;
        pthread_mutex_unlock(&note_mu);
        if (!room) CRYPT_SAY(err, tr("The certificate is saved, but there was no room to note it if it is withdrawn. Make room on the disk: until then Fosta knows that only as long as it runs.")); // and true
        names_sure();
    } else CRYPT_SAY(err, tr("The certificate could not be saved."));
    return ok;
}
// Under one lock with a key: another process may import or delete the same one, and the file must be sealed with the key that stands in the keyring then
CLEAN(bool, smime_store_add, BELOW_256K, (Der cert, const Buf *pkcs8, int marks, char err[CRYPT_ERR]), (cert, pkcs8, marks, err)) {
    if (pkcs8 && secret_hold && !secret_hold()) {
        CRYPT_SAY(err, tr("The key could not be saved: your keyring did not take it. Unlock it and try again."));
        return false;
    }
    const bool ok = store_add(cert, pkcs8, marks, err);
    if (pkcs8 && secret_release) secret_release();
    return ok;
}
bool smime_cert_has_address(const Cert *c, const char *email) {
    size_t n = strlen(email);
    Der d = c->san;
    DerItem it, set, id;
    bool any = false;
    while (n && d.n && der_next(&d, &it)) {
        if (it.tag != 0x81) continue;
        any = true;
        if (it.body.n == n && !strncasecmp((const char *)it.body.p, email, n)) return true;
    }
    // Before the extension there was a field for it in the name
    d = c->subject;
    if (any || !n || !smime_der_take(&d, 0x30, &it)) return false;
    while (smime_der_take(&it.body, 0x31, &set))
        while (smime_der_take(&set.body, 0x30, &id)) {
            DerItem o, v;
            if (!smime_der_take(&id.body, 0x06, &o) || !der_next(&id.body, &v)) return false;
            if (OID_IS(o.body, "\x2a\x86\x48\x86\xf7\x0d\x01\x09\x01") && v.body.n == n && !strncasecmp((const char *)v.body.p, email, n)) return true;
        }
    return false;
}
static i64 withdrawn(const StoredCerts *s, const StoredCert *x) { // when: it, or the one above it
    i64 when = x->withdrawn;
    for (int i = 0; i < s->n && !when; i++) {
        const Cert *up = &s->v[i].c;
        if (up->is_ca && up->subject.n == x->c.issuer.n && !memcmp(up->subject.p, x->c.issuer.p, up->subject.n)) when = s->v[i].withdrawn;
    }
    return when;
}
static const StoredCert *find(const StoredCerts *s, const char *email, bool secret, bool encrypt, bool gone) { // gone: one that would do, had it not been withdrawn
    const StoredCert *best = NULL;
    i64 now = time(NULL);
    for (int i = 0; email && i < s->n; i++) {
        const StoredCert *x = &s->v[i];
        const Cert *c = &x->c;
        bool rsa = c->key_type == PK_RSA, ec = c->key_type == PK_P256 || c->key_type == PK_P384;
        if (secret && !x->key.n) continue;
        if (!(encrypt ? rsa || ec || c->key_type == PK_X25519 : rsa || ec || c->key_type == PK_ED25519)) continue;
        if (!cert_key_strong(c)) continue;
        if (c->key_usage >= 0 && !(c->key_usage & (!encrypt ? KU_SIGN | KU_COMMIT : rsa ? KU_ENCIPHER : KU_AGREE))) continue;
        if (!c->eku_ok_email || c->critical_unknown || c->not_before > now || c->not_after < now || !smime_cert_has_address(c, email)) continue;
        if ((!best || c->not_before > best->c.not_before) && !withdrawn(s, x) == !gone) best = x;
    }
    return best;
}
const StoredCert *smime_store_find(const StoredCerts *s, const char *email, bool secret, bool encrypt) { return find(s, email, secret, encrypt, false); }
// ── Quick answers, for the interface ────────────────────────────
// It asks about every recipient at every frame, so the certificates stay in memory until something changes: by us, or in the folder
static pthread_mutex_t quick_mu = PTHREAD_MUTEX_INITIALIZER; // of these; note_mu may be taken under it, nothing else
static StoredCerts quick;
static struct timespec quick_at;
static unsigned quick_of;
static bool quick_there;
static const StoredCerts *quick_open(void) { // with quick_mu
    char path[4096];
    struct stat st = {0};
    store_path(path, sizeof path, "", "");
    const bool there = !stat(path, &st);
    const unsigned now = atomic_load(&changes);
    if (!quick_there || quick_of != now || !there || st.st_mtim.tv_sec != quick_at.tv_sec || st.st_mtim.tv_nsec != quick_at.tv_nsec) {
        smime_store_free(&quick);
        smime_store_load(&quick);
        for (int i = 0; i < quick.n; i++) if (quick.v[i].key.n) quick.v[i].key.n = 1; // only that there is one
        quick_at = st.st_mtim, quick_of = now, quick_there = there;
    }
    return &quick;
}
bool smime_has(const char *email, bool secret) {
    char id[65] = "";
    pthread_mutex_lock(&quick_mu);
    const StoredCert *x = smime_store_find(quick_open(), email, secret, !secret);
    if (x) memcpy(id, x->id, sizeof id);
    pthread_mutex_unlock(&quick_mu);
    if (*id) smime_list_wonder(id);
    return *id;
}
Withdrawn smime_list_of(const char *email, char id[65]) {
    *id = 0;
    pthread_mutex_lock(&quick_mu);
    const StoredCert *x = smime_store_find(quick_open(), email, false, true);
    if (x) memcpy(id, x->id, 65);
    pthread_mutex_unlock(&quick_mu);
    return *id ? smime_list_wonder(id) : (Withdrawn){0};
}
bool smime_withdrawn(const char *email, char name[256], i64 *when) {
    char on_hold[65] = "";
    pthread_mutex_lock(&quick_mu);
    const StoredCerts *s = quick_open();
    const StoredCert *x = smime_store_find(s, email, false, true) ? NULL : find(s, email, false, true, true);
    if (x) {
        snprintf(name, 256, "%s", x->c.name[0] ? x->c.name : email);
        *when = withdrawn(s, x);
        if (x->reason == HOLD) memcpy(on_hold, x->id, sizeof on_hold);
    }
    pthread_mutex_unlock(&quick_mu);
    if (*on_hold) smime_list_wonder(on_hold); // that may have been lifted
    return x;
}
static void first_address(const Cert *c, char out[256]) {
    Der d = c->san;
    DerItem it;
    *out = 0;
    while (!*out && d.n && der_next(&d, &it)) if (it.tag == 0x81 && it.body.n) snprintf(out, 256, "%.*s", (int)MIN(it.body.n, 255), (const char *)it.body.p);
    if (!*out && strchr(c->name, '@')) snprintf(out, 256, "%s", c->name);
}
static int by_owner(const void *a, const void *b) {
    const CertInfo *x = a, *y = b;
    if (x->secret != y->secret) return x->secret ? -1 : 1;
    int c = strcasecmp(x->name, y->name);
    return c ? c : x->until != y->until ? (x->until < y->until) - (x->until > y->until) : strcmp(x->fingerprint, y->fingerprint);
}
int smime_certs(CertInfo *out, int max) {
    StoredCerts s = {0};
    Vec(CertInfo) all = {0};
    i64 now = time(NULL);
    smime_store_load(&s);
    for (int i = 0; i < s.n; i++) {
        const StoredCert *x = &s.v[i];
        const Cert *c = &x->c;
        if (c->is_ca && !x->key.n && !(x->marks & CAP_TRUSTED)) continue; // came along with somebody's
        CertInfo k = {.secret = x->key.n > 0, .expired = c->not_after < now || c->not_before > now, .from = c->not_before, .until = c->not_after, .withdrawn = withdrawn(&s, x)};
        first_address(c, k.email);
        snprintf(k.name, sizeof k.name, "%s", c->name[0] ? c->name : k.email);
        cert_show_name(c->issuer, k.issuer);
        snprintf(k.fingerprint, sizeof k.fingerprint, "%s", x->id);
        vec_push(&all, k);
    }
    smime_store_free(&s);
    if (all.n) qsort(all.v, (size_t)all.n, sizeof *all.v, by_owner);
    if (out && max > 0 && all.n) memcpy(out, all.v, (size_t)MIN(all.n, max) * sizeof *out);
    int n = all.n;
    vec_free(&all);
    return n;
}
static bool gone(const char *id, const char *end) {
    char path[4096];
    return store_path(path, sizeof path, id, end) && (!unlink(path) || errno == ENOENT);
}
static bool delete(const char *fingerprint, bool key_too) {
    char path[4096], name[80];
    if (!fingerprint || strlen(fingerprint) != 64 || strspn(fingerprint, "0123456789ABCDEF") != 64) return false; // it becomes the name of a file
    if (!store_path(path, sizeof path, fingerprint, ".crt") || access(path, F_OK)) return false;
    if (!store_path(path, sizeof path, fingerprint, ".p8")) return false;
    const bool key = !access(path, F_OK);
    if (!key && errno != ENOENT) return false; // nobody knows whether there is one
    if (key && !key_too) return false;
    // The key first: whatever stops us, no key is left behind that the list does not show
    if (!gone(fingerprint, ".p8")) return false;
    if (key) {
        snprintf(name, sizeof name, "smime-%s", fingerprint);
        secret_del(name, "key"); // when the keyring is shut this stays, but opens nothing any more
    }
    gone(fingerprint, ".marks");
    // ID.withdrawn stays, all of it: when it comes back with the next letter, an old list may come with it
    const bool ok = gone(fingerprint, ".crt");
    names_sure();
    return ok;
}
bool smime_delete(const char *fingerprint, bool key_too) { // under the lock also without a key: another process may just be bringing it
    if (secret_hold && !secret_hold()) return false;
    const bool ok = delete(fingerprint, key_too);
    if (secret_release) secret_release();
    return ok;
}

// ── PKCS #12 (RFC 7292) ─────────────────────────────────────────
typedef struct { const char *pass; Buf wide; bool old_cipher, unknown, wrong; Vec(Buf) certs, keys; } P12;

bool smime_enc_read(Der alg, Enc *e) {
    Der oid, par;
    DerItem it;
    *e = (Enc){0};
    if (!smime_der_alg(alg, &oid, &par)) return false;
    bool aes = oid.n == 9 && !memcmp(oid.p, OID_AES, 8);
    if (aes && (oid.p[8] == 2 || oid.p[8] == 22 || oid.p[8] == 42)) {
        e->key_n = oid.p[8] == 2 ? 16 : oid.p[8] == 22 ? 24 : 32;
        e->kind = ENC_AES_CBC;
        if (!smime_der_take(&par, 0x04, &it) || it.body.n != 16) return false;
        memcpy(e->iv, it.body.p, 16);
    } else if (aes && (oid.p[8] == 6 || oid.p[8] == 26 || oid.p[8] == 46)) {
        e->key_n = oid.p[8] == 6 ? 16 : oid.p[8] == 26 ? 24 : 32;
        DerItem seq;
        u32 tag = 12;
        if (!smime_der_take(&par, 0x30, &seq) || !smime_der_take(&seq.body, 0x04, &it) || it.body.n != 12) return false;
        if (seq.body.n && !smime_der_small(&seq.body, &tag)) return false;
        if (tag != 16) return false; // shorter codes are easier to forge, and nobody writes them
        e->kind = ENC_AES_GCM;
        memcpy(e->iv, it.body.p, 12);
    } else if (OID_IS(oid, OID_3DES)) {
        e->kind = ENC_3DES;
        e->key_n = 24;
        if (!smime_der_take(&par, 0x04, &it) || it.body.n != 8) return false;
        memcpy(e->iv, it.body.p, 8);
    } else return false;
    return true;
}
bool smime_enc_cbc(const Enc *e, const u8 *key, const u8 *in, size_t n, Buf *out) {
    if (e->kind == ENC_3DES) return pgp_des3_cbc_decrypt(key, e->iv, in, n, out);
    if (e->kind != ENC_AES_CBC) return false;
    Aes a;
    aes_init(&a, key, e->key_n * 8);
    bool ok = pgp_cbc_decrypt(&a, e->iv, in, n, out);
    wipe(&a, sizeof a);
    return ok;
}
static bool rounds_ok(u32 n) { return n >= 1 && n <= 10000000; } // the file chose them
static bool pbes2(P12 *s, Der par, const Buf *in, Buf *out) {
    DerItem seq, kdf, enc, salt, it;
    Der oid, p, prf = {0}, none;
    u32 rounds, len = 0;
    Enc e;
    if (!smime_der_take(&par, 0x30, &seq) || !smime_der_take(&seq.body, 0x30, &kdf) || !smime_der_take(&seq.body, 0x30, &enc) ||
        !smime_der_alg(kdf.body, &oid, &p)) return false;
    if (!OID_IS(oid, "\x2a\x86\x48\x86\xf7\x0d\x01\x05\x0c") || !smime_enc_read(enc.body, &e) || e.kind == ENC_AES_GCM) { s->unknown = true; return false; }
    if (!smime_der_take(&p, 0x30, &seq) || !smime_der_take(&seq.body, 0x04, &salt) || !smime_der_small(&seq.body, &rounds) || !rounds_ok(rounds)) return false;
    if (seq.body.n && seq.body.p[0] == 2 && !smime_der_small(&seq.body, &len)) return false;
    int kind = 160;
    if (smime_der_take(&seq.body, 0x30, &it)) {
        if (!smime_der_alg(it.body, &prf, &none)) return false;
        int last = prf.n == 8 && !memcmp(prf.p, "\x2a\x86\x48\x86\xf7\x0d\x02", 7) ? prf.p[7] : 0; // HMAC with this hash
        kind = last == 7 ? 160 : last == 9 ? 256 : last == 10 ? 384 : last == 11 ? 512 : 0;
        if (!kind) { s->unknown = true; return false; }
    }
    if (len && len != (u32)e.key_n) return false;
    u8 key[32];
    pgp_pbkdf2(kind, s->pass, strlen(s->pass), salt.body.p, salt.body.n, rounds, key, (size_t)e.key_n);
    bool ok = smime_enc_cbc(&e, key, (u8 *)in->p, in->n, out);
    wipe(key, sizeof key);
    s->wrong |= !ok;
    return ok;
}
static bool p12_open(P12 *s, Der alg, const Buf *in, Buf *out) {
    Der oid, par;
    DerItem seq, salt;
    u32 rounds;
    if (!smime_der_alg(alg, &oid, &par)) return false;
    if (OID_IS(oid, "\x2a\x86\x48\x86\xf7\x0d\x01\x05\x0d")) return pbes2(s, par, in, out);
    if (oid.n != 10 || memcmp(oid.p, "\x2a\x86\x48\x86\xf7\x0d\x01\x0c\x01", 9)) { s->unknown = true; return false; }
    if (oid.p[9] != 3) { s->old_cipher = true; return false; } // RC4 and RC2; 3 is Triple DES
    if (!smime_der_take(&par, 0x30, &seq) || !smime_der_take(&seq.body, 0x04, &salt) || !salt.body.n || !smime_der_small(&seq.body, &rounds) || !rounds_ok(rounds)) return false;
    u8 key[24];
    Enc e = {.kind = ENC_3DES, .key_n = 24};
    pgp_pkcs12_kdf(160, 1, (u8 *)s->wide.p, s->wide.n, salt.body.p, salt.body.n, rounds, key, 24);
    pgp_pkcs12_kdf(160, 2, (u8 *)s->wide.p, s->wide.n, salt.body.p, salt.body.n, rounds, e.iv, 8);
    bool ok = smime_enc_cbc(&e, key, (u8 *)in->p, in->n, out);
    wipe(key, sizeof key);
    s->wrong |= !ok;
    return ok;
}
static void p12_bags(P12 *s, Der d) { // SafeContents
    DerItem seq, bag, id, val, it, alg;
    if (!smime_der_take(&d, 0x30, &seq)) return;
    while (smime_der_take(&seq.body, 0x30, &bag) && s->certs.n < 50 && s->keys.n < 20) {
        if (!smime_der_take(&bag.body, 0x06, &id) || !smime_der_take(&bag.body, 0xA0, &val)) return;
        if (id.body.n != 11 || memcmp(id.body.p, "\x2a\x86\x48\x86\xf7\x0d\x01\x0c\x0a\x01", 10)) continue;
        Buf b = {.secret = true};
        switch (id.body.p[10]) {
        case 1: buf_add(&b, val.body.p, val.body.n); vec_push(&s->keys, b); break;
        case 2: { // a key with its own lock
            Buf in = {0};
            if (smime_der_take(&val.body, 0x30, &it) && smime_der_take(&it.body, 0x30, &alg) && smime_der_take(&it.body, 0x04, &val)) {
                buf_add(&in, val.body.p, val.body.n);
                if (p12_open(s, alg.body, &in, &b)) { vec_push(&s->keys, b); b = (Buf){0}; }
            }
            buf_free(&in);
            buf_free(&b);
            break;
        }
        case 3:
            if (smime_der_take(&val.body, 0x30, &it) && smime_der_take(&it.body, 0x06, &id) && OID_IS(id.body, "\x2a\x86\x48\x86\xf7\x0d\x01\x09\x16\x01") &&
                smime_der_take(&it.body, 0xA0, &val) && smime_der_take(&val.body, 0x04, &it)) { buf_add(&b, it.body.p, it.body.n); vec_push(&s->certs, b); }
            break;
        }
    }
}
static bool p12_mac_ok(P12 *s, Der mac, Der content) {
    DerItem seq, info, alg, want, salt;
    Der oid, none;
    u32 rounds = 1;
    if (!smime_der_take(&mac, 0x30, &seq) || !smime_der_take(&seq.body, 0x30, &info) || !smime_der_take(&info.body, 0x30, &alg) || !smime_der_take(&info.body, 0x04, &want) ||
        !smime_der_alg(alg.body, &oid, &none) || !smime_der_take(&seq.body, 0x04, &salt) || !salt.body.n) return false;
    if (seq.body.n && (!smime_der_small(&seq.body, &rounds) || !rounds_ok(rounds))) return false;
    int kind = smime_digest_kind(oid);
    if (!kind) { s->unknown = true; return false; }
    for (int pass = 0; pass < 2; pass++) { // an empty passphrase is written in two ways
        u8 key[64], sum[64];
        size_t n = (size_t)pgp_hash_len(kind);
        pgp_pkcs12_kdf(kind, 3, (u8 *)s->wide.p, s->wide.n, salt.body.p, salt.body.n, rounds, key, n);
        hmac(kind, key, n, content.p, content.n, sum);
        wipe(key, sizeof key);
        if (want.body.n == n && ct_equal(sum, want.body.p, n)) return true;
        if (*s->pass) break;
        s->wide.n = s->wide.n ? 0 : 2;
    }
    s->wrong = true;
    return false;
}
static void p12_read(P12 *s, Der d) {
    DerItem pfx, safe, id, wrap, octets, list, item;
    u32 ver;
    if (!smime_der_take(&d, 0x30, &pfx) || !smime_der_small(&pfx.body, &ver) || !smime_der_take(&pfx.body, 0x30, &safe) || !smime_der_take(&safe.body, 0x06, &id) ||
        !OID_IS(id.body, OID_DATA) || !smime_der_take(&safe.body, 0xA0, &wrap) || !smime_der_take(&wrap.body, 0x04, &octets)) return;
    if (pfx.body.n && !p12_mac_ok(s, pfx.body, octets.body)) return;
    if (!smime_der_take(&octets.body, 0x30, &list)) return;
    for (int i = 0; i < 20 && smime_der_take(&list.body, 0x30, &item); i++) {
        if (!smime_der_take(&item.body, 0x06, &id) || !smime_der_take(&item.body, 0xA0, &wrap)) return;
        if (OID_IS(id.body, OID_DATA) && smime_der_take(&wrap.body, 0x04, &octets)) p12_bags(s, octets.body);
        else if (OID_IS(id.body, OID_ENCRYPTED)) {
            DerItem seq, info, alg, body;
            if (!smime_der_take(&wrap.body, 0x30, &seq) || !smime_der_small(&seq.body, &ver) || !smime_der_take(&seq.body, 0x30, &info) || !smime_der_take(&info.body, 0x06, &id) ||
                !smime_der_take(&info.body, 0x30, &alg) || !der_next(&info.body, &body)) return;
            Buf in = {0}, out = {.secret = true};
            if (smime_der_implicit(&body, &in) && p12_open(s, alg.body, &in, &out)) p12_bags(s, (Der){(u8 *)out.p, out.n});
            buf_free(&in);
            buf_free(&out);
        }
    }
}
static bool import_certs(const u8 *p, size_t n, char err[CRYPT_ERR]) { // somebody's certificate, to encrypt for them
    Cert c;
    int added = 0;
    if (cert_parse(p, n, &c)) return smime_store_add(c.whole, NULL, CAP_TRUSTED, err);
    const char *at = (const char *)p, *end = at + n;
    Buf der = {0};
    while (added < 50 && pem_next(&at, end, "CERTIFICATE", &der)) {
        if (cert_parse((u8 *)der.p, der.n, &c) && smime_store_add(c.whole, NULL, CAP_TRUSTED, err)) added++;
        der.n = 0;
    }
    buf_free(&der);
    return added;
}
CLEAN(bool, smime_import, BELOW_256K, (const u8 *p12, size_t n, const char *passphrase, char err[CRYPT_ERR]), (p12, n, passphrase, err)) {
    err[0] = 0;
    if (!n) { CRYPT_SAY(err, tr("This file is empty.")); return false; }
    if (import_certs(p12, n, err)) return true;
    if (err[0]) return false;
    P12 s = {.pass = passphrase ? passphrase : "", .wide.secret = true};
    for (const char *p = s.pass, *end = p + strlen(p); p < end;) { // UTF-16 with a NUL
        u32 cp = utf8_next(&p, end);
        u16 u[2] = {(u16)cp, 0};
        if (cp > 0xFFFF) { u[0] = (u16)(0xD7C0 + (cp >> 10)); u[1] = (u16)(0xDC00 | (cp & 0x3FF)); }
        for (int i = 0; i < 1 + (cp > 0xFFFF); i++) { buf_ch(&s.wide, (char)(u[i] >> 8)); buf_ch(&s.wide, (char)u[i]); }
    }
    buf_add(&s.wide, "\0", 2);
    Buf der = {.secret = true}; // a key in it may be without a lock
    if (smime_ber_to_der(p12, n, &der)) p12_read(&s, (Der){(u8 *)der.p, der.n});
    int ours = 0;
    bool ok = true;
    for (int i = 0; i < s.keys.n && ok; i++) {
        PrivKey k;
        WIPE_AFTER(k);
        Cert c;
        if (!smime_priv_parse((Der){(u8 *)s.keys.v[i].p, s.keys.v[i].n}, &k)) { s.unknown = true; continue; }
        for (int j = 0; j < s.certs.n && ok; j++)
            if (cert_parse((u8 *)s.certs.v[j].p, s.certs.v[j].n, &c) && smime_priv_fits(&k, &c)) { ok = smime_store_add(c.whole, &s.keys.v[i], CAP_TRUSTED, err); ours += ok; }
    }
    // The certificates in between go along with what we sign
    for (int j = 0; j < s.certs.n && ok && ours; j++) {
        Cert c;
        char id[65], path[4096];
        if (!cert_parse((u8 *)s.certs.v[j].p, s.certs.v[j].n, &c) || !c.is_ca) continue;
        smime_cert_id(c.whole, id);
        Map m = store_path(path, sizeof path, id, ".crt") ? map_file(path) : (Map){0};
        if (!m.p) ok = smime_store_add(c.whole, NULL, 0, err);
        unmap(m);
    }
    if (!ours && !err[0])
        CRYPT_SAY(err, "%s", s.wrong ? tr("That is not the right passphrase for this file, or the file is damaged.")
                 : s.old_cipher ? tr("This file is protected in an old, unsafe way. Export it again with a newer program.")
                 : s.unknown ? tr("This file uses a cipher or a kind of key that is not supported.")
                 : s.keys.n ? tr("The certificate for the key is missing from this file.") : tr("There is no private key or certificate in this file."));
    for (int i = 0; i < s.certs.n; i++) buf_free(&s.certs.v[i]);
    for (int i = 0; i < s.keys.n; i++) buf_free(&s.keys.v[i]);
    vec_free(&s.certs);
    vec_free(&s.keys);
    buf_free(&s.wide);
    buf_free(&der);
    return ok && ours;
}
