// Keys, signatures and letters made by hand, for tests/test_pgp_forms.c and tests/test_pgp_withdrawn.c
#pragma once
#include "pim/pgp_int.h"
#include "pim/pgp_mail.h"
#pragma GCC diagnostic ignored "-Wunused-function" // each test takes what it needs
#include "sys/sys.h"
#include <time.h>
#include <unistd.h>

Mime *mime_foreign(const char *p, size_t n, Email **mail) { (void)mail; return mime_parse(p, n); }
char *secret_get(const char *a, const char *k) { (void)a; (void)k; return NULL; }
char *secret_read(const char *a, const char *k, SecretStatus *is) { (void)a; (void)k; if (is) *is = SECRET_ABSENT; return NULL; }
bool secret_set(const char *a, const char *k, const char *v) { (void)a; (void)k; (void)v; return false; }
void secret_del(const char *a, const char *k) { (void)a; (void)k; }
static int bad;
#define CHECK(x, ...) do { if (!(x)) { bad++; printf("%s:%d: %s", __FILE__, __LINE__, #x); printf(" " __VA_ARGS__); puts(""); } } while (0)
enum { DAY = 86400 };
static i64 now;

// ── Making keys ─────────────────────────────────────────────────
typedef struct { Buf pub; PgpKey k; Secret s; } Pair;
static Pair pair_of(int ver, int algo, int curve, int kdf_hash, int kdf_sym) { // curve: EC_P256 or EC_P384, for the older kinds
    Pair p = {0};
    Buf f = {0};
    u8 d[48], q[97];
    size_t wide = curve == EC_P384 ? 48 : 32;
    if (algo == ALG_ED25519 || algo == ALG_X25519) {
        random_bytes(p.s.d, 32);
        if (algo == ALG_ED25519) ed25519_public(q, p.s.d); else x25519_base(q, p.s.d);
        buf_add(&f, q, 32);
        wide = 32;
    } else {
        do random_bytes(d, wide); while (!ec_public(curve, q, d));
        memcpy(p.s.d, d, wide);
        if (curve == EC_P384) buf_add(&f, "\5\x2B\x81\4\0\x22", 6); else buf_add(&f, "\x08\x2A\x86\x48\xCE\x3D\3\1\7", 9);
        pgp_put_mpi(&f, q, 2 * wide + 1);
        if (algo == ALG_ECDH) buf_add(&f, (u8[]){3, 1, (u8)kdf_hash, (u8)kdf_sym}, 4);
    }
    p.s.n = wide;
    pgp_put_be(&p.pub, (u64)ver, 1);
    pgp_put_be(&p.pub, (u64)(now - 400 * DAY), 4);
    pgp_put_be(&p.pub, (u64)algo, 1);
    if (ver == 6) pgp_put_be(&p.pub, f.n, 4);
    buf_add(&p.pub, f.p, f.n);
    buf_free(&f);
    if (!pgp_key_parse((Bytes){(u8 *)p.pub.p, p.pub.n}, false, &p.k)) die("a key of version %d, kind %d", ver, algo);
    return p;
}
static void of_time(Buf *subs, int type, u32 v) { u8 t[4] = {(u8)(v >> 24), (u8)(v >> 16), (u8)(v >> 8), (u8)v}; pgp_subpacket(subs, type, t, 4); }
static Bytes UID = {(const u8 *)"Tea <tea@x.ge>", 14}; // whose key is being made
// A signature by `by` over what this type is about; sub: the other key. Its body
static Buf sig_of(const Pair *by, int type, const Pair *main, const Pair *sub, i64 when, const Buf *subs) {
    SigMaker m;
    Buf out = {0};
    pgp_sigmake_begin(&m, &by->k, type);
    pgp_key_hash(&m.h, &main->k);
    if (sub) pgp_key_hash(&m.h, &sub->k);
    if (type == 0x13 || type == 0x30) { hash_add(&m.h, (u8[]){0xB4, 0, 0, 0, (u8)UID.n}, 5); hash_add(&m.h, UID.p, UID.n); }
    if (!pgp_sigmake_end(&m, &by->s, when, subs, &out)) die("no signature");
    return out;
}
// More subpackets outside the hashed area: anybody can put them there
static Buf loosened(const Buf *sig, const Buf *more, bool first) {
    Sig s;
    Buf out = {0};
    if (!pgp_sig_parse((Bytes){(u8 *)sig->p, sig->n}, &s)) die("no signature to change");
    const int wide = s.ver == 6 ? 4 : 2;
    const size_t at = s.head.n + (size_t)wide;
    buf_add(&out, sig->p, s.head.n);
    pgp_put_be(&out, s.loose.n + more->n, wide);
    if (first) buf_add(&out, more->p, more->n);
    buf_add(&out, sig->p + at, s.loose.n);
    if (!first) buf_add(&out, more->p, more->n);
    buf_add(&out, sig->p + at + s.loose.n, sig->n - at - s.loose.n);
    return out;
}
static void add(Buf *cert, int tag, Buf body) { pgp_pkt_put(cert, tag, body.p, body.n); buf_free(&body); }
static void add_key(Buf *cert, int tag, const Pair *p) { pgp_pkt_put(cert, tag, p->pub.p, p->pub.n); }
static void begin(Buf *cert, const Pair *p, const Buf *more) { // the key, its name and what it is for
    Buf subs = {0};
    pgp_subpacket(&subs, 27, &(u8){CAN_CERTIFY | CAN_SIGN}, 1);
    if (more) buf_add(&subs, more->p, more->n);
    add_key(cert, PKT_PUBKEY, p);
    if (p->k.ver == 6) add(cert, PKT_SIG, sig_of(p, 0x1F, p, NULL, now - 300 * DAY, &subs));
    pgp_pkt_put(cert, PKT_UID, UID.p, UID.n);
    add(cert, PKT_SIG, sig_of(p, 0x13, p, NULL, now - 300 * DAY, &subs));
    buf_free(&subs);
}
// The certificate with more behind the key itself, or behind its name
static Buf with(const Buf *cert, const Pair *p, const Buf *more, bool behind_key) {
    Buf out = {0};
    const size_t head = behind_key ? 2 + p->pub.n : cert->n;
    buf_add(&out, cert->p, head); buf_add(&out, more->p, more->n); buf_add(&out, cert->p + head, cert->n - head);
    return out;
}
static void forget(void) { KeyInfo k[9]; for (int n = pgp_keys(k, 9); n--;) pgp_delete(k[n].fingerprint); }
static bool take(const Buf *cert) { // alone in the ring
    char err[CRYPT_ERR];
    forget();
    return pgp_import(cert->p, cert->n, err);
}

// ── Making letters ──────────────────────────────────────────────
#define TEXT "Content-Type: text/plain\r\n\r\nHello\r\n"
static Buf text_sig(const Pair *by, i64 when) {
    SigMaker m;
    Buf out = {0};
    pgp_sigmake_begin(&m, &by->k, 0);
    hash_add(&m.h, TEXT, strlen(TEXT));
    if (!pgp_sigmake_end(&m, &by->s, when, NULL, &out)) die("no signature");
    return out;
}
static const char *writer = "tea@x.ge"; // from whom the letter says it is
static SigState checked(const Buf *sig) {
    Buf raw = {0}, mail = {0};
    pgp_pkt_put(&raw, PKT_SIG, sig->p, sig->n);
    buf_fmt(&mail, "From: %s\r\n", writer);
    buf_str(&mail, "Content-Type: multipart/signed; protocol=\"application/pgp-signature\"; boundary=b\r\n\r\n--b\r\n" TEXT "\r\n--b\r\nContent-Type: application/pgp-signature\r\n\r\n");
    pgp_armor_put("SIGNATURE", raw.p, raw.n, &mail);
    buf_str(&mail, "\r\n--b--\r\n");
    Mime *m = mime_parse(mail.p, mail.n);
    CryptoResult r;
    pgp_open(m, NULL, &r);
    mime_free(m);
    buf_free(&r.plain); buf_free(&raw); buf_free(&mail);
    return r.sig;
}
static SigState signed_at(const Pair *by, i64 when) { Buf s = text_sig(by, when); SigState is = checked(&s); buf_free(&s); return is; }

static Buf plain_sig(const Pair *by, i64 when, const Buf *loose) { // as older programs make it: only the day is signed, and who it was stands in what is loose
    u8 head[12] = {4, 0, ALG_ED25519, 8, 0, 6, 5, 2, (u8)(when >> 24), (u8)(when >> 16), (u8)(when >> 8), (u8)when}, sum[32], sig[64];
    Hash h;
    hash_init(&h, 256);
    hash_add(&h, TEXT, strlen(TEXT)); hash_add(&h, head, 12); hash_add(&h, (u8[]){4, 0xFF, 0, 0, 0, 12}, 6);
    hash_end(&h, sum);
    ed25519_sign(sig, sum, 32, by->s.d, by->k.point.p);
    Buf out = {0};
    buf_add(&out, head, 12); pgp_put_be(&out, loose->n, 2); buf_add(&out, loose->p, loose->n); buf_add(&out, sum, 2); buf_add(&out, sig, 64);
    return out;
}

static Buf old_withdrawal(const Pair *by, i64 when, const Buf *loose) { // the same of a key: nothing that is signed says whose it is
    u8 head[12] = {4, 0x20, ALG_ED25519, 8, 0, 6, 5, 2, (u8)(when >> 24), (u8)(when >> 16), (u8)(when >> 8), (u8)when}, sum[32], sig[64];
    Hash h;
    hash_init(&h, 256);
    pgp_key_hash(&h, &by->k);
    hash_add(&h, head, 12); hash_add(&h, (u8[]){4, 0xFF, 0, 0, 0, 12}, 6);
    hash_end(&h, sum);
    ed25519_sign(sig, sum, 32, by->s.d, by->k.point.p);
    Buf out = {0};
    buf_add(&out, head, 12); pgp_put_be(&out, loose->n, 2); buf_add(&out, loose->p, loose->n); buf_add(&out, sum, 2); buf_add(&out, sig, 64);
    return out;
}

// ── Where the keys of a test lie ────────────────────────────────
static char home[] = "/tmp/fosta-keys-XXXXXX";
static void begin_home(void) {
    now = time(NULL);
    if (!mkdtemp(home)) die("no directory");
    setenv("XDG_DATA_HOME", home, 1); setenv("XDG_CONFIG_HOME", home, 1); setenv("HOME", home, 1);
}
static int end_home(const char *test) {
    char cmd[100];
    snprintf(cmd, sizeof cmd, "rm -rf %s", home);
    if (system(cmd)) bad++;
    printf("%s: %s\n", test, bad ? "not good" : "all good");
    return bad > 0;
}
