// uses: base/base.c mail/parts.c crypto/*.c draw/inflate.c pim/smime*.c pim/pgp_*.c pim/mime*.c pim/charset.c mail/plain.c
// The same as tests/test_wipe.c, for what OpenPGP and S/MIME do with keys, passphrases and shared secrets
#include "sys/sys.h"
#include "../src/pim/pgp.c" // whole: the steps inside are asked one by one, so that one can be blamed
#include "crypto/left.h"
#include "pim/pgp_mail.h"
#include "pim/smime_int.h"

Mime *mime_foreign(const char *p, size_t n, Email **mail) { (void)mail; return mime_parse(p, n); }
static struct { char name[100], value[100]; } secrets[16];
static int n_secrets;
char *secret_get(const char *a, const char *k) { (void)k; for (int i = n_secrets; i--;) if (str_eq(secrets[i].name, a)) return xstrdup(secrets[i].value); return NULL; }
char *secret_read(const char *a, const char *k, SecretStatus *is) { char *s = secret_get(a, k); if (is) *is = s ? SECRET_READ : SECRET_ABSENT; return s; }
bool secret_set(const char *a, const char *k, const char *v) {
    (void)k;
    for (int i = 0; i < n_secrets; i++) if (str_eq(secrets[i].name, a)) return true;
    if (n_secrets == COUNT(secrets)) return false;
    snprintf(secrets[n_secrets].name, 100, "%s", a);
    snprintf(secrets[n_secrets++].value, 100, "%s", v);
    return true;
}
void secret_del(const char *a, const char *k) { (void)a; (void)k; }

static const char draft[] = {
#embed "pgp/draft-samples.txt" suffix(, 0)
}, letters[] = {
#embed "pgp/smime-samples.txt" suffix(, 0)
};
static Buf sample(const char *all, const char *section) {
    char head[40];
    Buf b = {0};
    snprintf(head, sizeof head, "\n=== %s\n", section);
    const char *s = strstr(all, head);
    if (!s) die("no sample %s", section);
    s += strlen(head);
    const char *e = strstr(s, "\n=== ");
    buf_add(&b, s, e ? (size_t)(e + 1 - s) : strlen(s));
    return b;
}
#define PASS "correct horse battery"
static int wrong;
#define MUST(x) do { if (!(x)) { wrong++; printf("%s:%d: %s\n", __FILE__, __LINE__, #x); } } while (0)

// ── The primitives ──────────────────────────────────────────────
static u8 key[32], in[1200], big[256], small[256], res[2048], tag[16], scalar[48], spec3[11] = {3, 8, 1, 2, 3, 4, 5, 6, 7, 8, 0x30}, spec4[20] = {4, 9, 8, 7, 6, 5, 4, 3, 2, 1};
static Aes aes;
static Buf out;
static void p_s2k(void) { pgp_s2k_key((Bytes){spec3, 11}, PASS, res, 32); }
static void p_argon(void) { pgp_s2k_key((Bytes){spec4, 20}, PASS, res, 32); }
static void p_blake(void) { pgp_blake2b(key, 32, in, 300, res, 32); }
static void p_kdf(void) { pgp_pbkdf2(256, PASS, 21, in, 16, 3, res, 40); pgp_pkcs12_kdf(256, 1, (const u8 *)PASS, 21, in, 16, 3, res, 40); }
static void p_wrap(void) { pgp_key_wrap(&aes, key, 32, res); pgp_key_unwrap(&aes, res, 40, res + 64); res[3] ^= 1; pgp_key_unwrap(&aes, res, 40, res + 64); }
static void p_modes(void) {
    for (int alg = AEAD_EAX; alg <= AEAD_GCM; alg++) { pgp_aead_seal(alg, &aes, in, "aad", 3, in, 333, res, tag); pgp_aead_open(alg, &aes, in, "aad", 3, res, 333, tag, res); }
    pgp_cfb_encrypt(&aes, in, in, res, 333);
    pgp_cfb_decrypt(&aes, in, res, res, 333);
}
static void p_cbc(void) { // a key, enciphered as in a PKCS #12 file
    Buf b = {.secret = true}, c = {0};
    pgp_cbc_encrypt(&aes, in, key, 32, &c);
    pgp_cbc_decrypt(&aes, in, (u8 *)c.p, c.n, &b);
    buf_free(&b); buf_free(&c);
}
static u8 rest[40]; // with half a block at the end, and nothing after it that could hide that (31arm-4, 1)
static Buf rest_sealed;
static void p_cbc_rest(void) { Buf b = {.secret = true}; MUST(pgp_cbc_decrypt(&aes, in, (u8 *)rest_sealed.p, rest_sealed.n, &b)); buf_free(&b); }
static void p_cbc_torn(void) { Buf b = {.secret = true}; MUST(!pgp_cbc_decrypt(&aes, in, (u8 *)rest_sealed.p, rest_sealed.n - 16, &b)); buf_free(&b); } // the padding is wrong
static void p_des3(void) { Buf b = {.secret = true}; pgp_des3_cbc_decrypt(key, in, in, 64, &b); buf_free(&b); }
static u8 des_in[16];
static void p_des_last(void) { Buf b = {.secret = true}; MUST(pgp_des3_cbc_decrypt(key, in, des_in, 16, &b)); buf_free(&b); }
static void p_pad(void) {
    pgp_rsa_seal_pkcs1((Bytes){big, 256}, (Bytes){(const u8 *)"\1\0\1", 3}, key, 32, res);
    pgp_rsa_seal_oaep((Bytes){big, 256}, (Bytes){(const u8 *)"\1\0\1", 3}, 256, key, 32, res);
    pgp_rsa_unpad_pkcs1(small, 256, res, 32); pgp_rsa_unpad_oaep(256, 256, small, 256, res, 32);
}

// ── The steps of OpenPGP ────────────────────────────────────────
static PgpKey keys[4]; // the older X25519, X25519, RSA, P-256
static Secret opened[4];
static Session session = {.sym = 9, .n = 32}, got;
static Buf locked, plain;
static Bytes body;
static int at, ver;
static void s_put(void) { out.n = 0; MUST(session_put(&keys[at], &session, ver == 6, false, &out)); }
static Session both[2]; // left_case runs it twice
static int turn;
static void s_open(void) { MUST(session_open(&keys[at], &opened[at], ver, pgp_rd_of(body.p, body.n), &both[turn++ % 2])); }
static void s_open_bad(void) { (void)session_open(&keys[at], &opened[at], ver, pgp_rd_of(body.p, body.n), &got); }
static void s_pass(void) { (void)session_from_pass(body, PASS, &got); }
static void s_seipd(void) { out.n = 0; if (ver == 1) pgp_seipd1_put(&session, &plain, &out); else pgp_seipd2_put(&session, AEAD_OCB, &plain, &out); }
static void s_seipd_open(void) { Buf t = {0}; MUST(pgp_seipd_open(PKT_SEIPD, body, &session, &t)); buf_free(&t); }
static void s_lock(void) { buf_free(&locked); locked.secret = true; pgp_key_secret_put(keys[at].pub, true, &plain, PASS, &locked); }
static void s_unlock(void) { PgpKey k; MUST(pgp_key_parse((Bytes){(u8 *)locked.p, locked.n}, true, &k) && pgp_key_unlock(&k, true, PASS, &opened[3]) == UNLOCK_OK); }
static void s_unlock_bad(void) { PgpKey k; MUST(pgp_key_parse((Bytes){(u8 *)locked.p, locked.n}, true, &k) && pgp_key_unlock(&k, true, "another passphrase", &opened[3]) == UNLOCK_WRONG_PASS); }

static void key_of_sample(int i, const char *section, int tag_) { // unlocked, as they are published
    Buf t = sample(draft, section), b = {0};
    const char *p = t.p;
    char kind[40];
    MUST(pgp_armor_next(&p, t.p + t.n, kind, &b));
    Rd r = pgp_rd_of(b.p, b.n);
    for (Pkt k; pgp_pkt_next(&r, &k);) if (k.tag == tag_) { MUST(pgp_key_parse(k.body, true, &keys[i]) && pgp_key_unlock(&keys[i], tag_ == PKT_SECSUB, NULL, &opened[i]) == UNLOCK_OK); break; }
    buf_free(&t);
    static Bytes stays[8] UNUSED; // the key points into it
    static int n;
    stays[n++ % 8] = (Bytes){(u8 *)b.p, b.n};
}
static Bytes packet(const Buf *b) { Rd r = pgp_rd_of(b->p, b->n); Pkt k; MUST(pgp_pkt_next(&r, &k)); return k.body; }

// ── Whole letters ───────────────────────────────────────────────
static char err[CRYPT_ERR];
static Buf text, letter, exported;
static char fpr[80];
static const char *const alice[] = {"alice@openpgp.example", NULL};
static void w_import(void) { MUST(pgp_import(text.p, text.n, err)); }
static void w_pass(void) { MUST(pgp_set_passphrase(fpr, NULL, PASS, err) && pgp_set_passphrase(fpr, PASS, NULL, err)); }
static void w_export(void) { buf_free(&exported); exported.secret = true; MUST(pgp_export(fpr, true, &exported)); }
static void w_seal(void) { letter.n = 0; MUST(pgp_encrypt("hello", 5, alice, "alice@openpgp.example", NULL, &letter, err)); }
static void w_open(void) {
    static Mime m; // not on the stack that is looked at
    m = (Mime){.type = (char *)"application/octet-stream", .name = (char *)"x.asc", .body = letter};
    static CryptoResult r; // not on the stack that is looked at
    pgp_open(&m, PASS, &r);
    MUST(r.decrypted && !r.error[0]);
    buf_free(&r.plain);
}
static void w_generate(void) { KeyInfo k; MUST(pgp_generate("New", "new@x.ge", PASS, err) && pgp_find("new@x.ge", &k) && pgp_delete(k.fingerprint)); }
static void w_generate_only(void) { MUST(pgp_generate("New", "new@x.ge", PASS, err)); }
static void w_p12(void) { MUST(smime_import((u8 *)text.p, text.n, "bob", err)); }
static void w_cms_open(void) {
    Mime *m = mime_parse(letter.p, letter.n);
    static CryptoResult r; // not on the stack that is looked at
    smime_open(m, NULL, &r);
    MUST(r.decrypted);
    buf_free(&r.plain);
    mime_free(m);
}
static const StoredCert *torn; // what the keyring gives back for it is a key but for its last two letters
static void w_unlock_damaged(void) { static PrivKey k; MUST(!smime_store_unlock(torn, &k)); }
static void unlock_damaged(void) {
    StoredCerts s = {0};
    smime_store_load(&s);
    torn = smime_store_find(&s, "bob@smime.example", true, 0);
    char *tail = NULL, last[2];
    for (int i = 0; torn && i < n_secrets; i++) if (strstr(secrets[i].name, torn->id)) tail = secrets[i].value + 62;
    if (!tail) die("no key in the keyring");
    memcpy(last, tail, 2), memcpy(tail, "??", 2);
    left_case("a key of the keyring that is damaged", w_unlock_damaged, NULL);
    memcpy(tail, last, 2);
    smime_store_free(&s);
}
// A PKCS #12 file without locks, with one key in it that is above the order of its curve
static Buf strange;
static void strange_file(const u8 scalar_[32]) {
    Buf *b = &strange;
    size_t o[16];
    int n = 0;
    #define IN(tag) (o[n++] = smime_der_open(b, tag))
    IN(0x30); smime_der_uint(b, 3);
    IN(0x30); smime_der_put(b, 0x06, OID_DATA, 9); IN(0xA0); IN(0x04); IN(0x30); // the list of safes
    IN(0x30); smime_der_put(b, 0x06, OID_DATA, 9); IN(0xA0); IN(0x04); IN(0x30); // one safe
    IN(0x30); smime_der_put(b, 0x06, "\x2a\x86\x48\x86\xf7\x0d\x01\x0c\x0a\x01\x01", 11); IN(0xA0); // a bag with a bare key
    IN(0x30); smime_der_uint(b, 0);
    IN(0x30); smime_der_put(b, 0x06, OID_EC, 7); smime_der_put(b, 0x06, OID_P256, 8); smime_der_close(b, o[--n]);
    IN(0x04); IN(0x30); smime_der_uint(b, 1); smime_der_put(b, 0x04, scalar_, 32);
    while (n) smime_der_close(b, o[--n]);
    #undef IN
}
static void w_strange(void) { MUST(!smime_import((u8 *)strange.p, strange.n, "", err) && strstr(err, "kind of key")); }
static const char *who;
static void w_cms_sign(void) { out.n = 0; MUST(smime_sign("hello", 5, who, &out, err)); }
static void w_cms_seal(void) { out.n = 0; MUST(smime_encrypt("hello", 5, (const char *const[]){who, NULL}, &out, err)); }
static void tell_cms(const char *email) { // the private key of a certificate in the store
    StoredCerts s = {0};
    static PrivKey k;
    smime_store_load(&s);
    for (int e = 0; e < 2; e++) {
        const StoredCert *c = smime_store_find(&s, email, true, e);
        MUST(c && smime_store_unlock(c, &k));
        left_secret(e ? "opens letters" : "signs", k.d, k.dn);
        for (int i = 0; i < n_secrets; i++) if (c && strstr(secrets[i].name, c->id)) {
            u8 raw[32];
            for (int b = 0; b < 32; b++) { unsigned v = 0; sscanf(secrets[i].value + 2 * b, "%2X", &v); raw[b] = (u8)v; }
            left_secret("of the keyring", secrets[i].value, 64);
            left_secret("the same, as a key", raw, 32);
        }
    }
    smime_store_free(&s);
}

int main(void) {
    char dir[] = "/tmp/fosta-pgp-XXXXXX", root[100];
    if (!mkdtemp(dir)) return 2;
    setenv("HOME", dir, 1);
    setenv("XDG_DATA_HOME", dir, 1);
    setenv("XDG_CONFIG_HOME", dir, 1);
    static Buf pem, sk, raw, t, der, d, dana; // to the end
    pem = sample(letters, "9216 3.1");
    snprintf(root, sizeof root, "%s/roots.pem", dir);
    write_file(root, pem.p, pem.n, 0600);
    setenv("SSL_CERT_FILE", root, 1);
    random_bytes(key, 32); random_bytes(in, sizeof in); random_bytes(big, 256); random_bytes(small, 256); random_bytes(session.key, 32); random_bytes(scalar, 32);
    big[0] |= 128; big[255] |= 1; small[0] = 0; small[1] = 2; small[256 - 33] = 0;
    for (int i = 2; i < 223; i++) small[i] |= 1;

    // Primitives
    u8 k[32], h[64];
    left_secret("passphrase", PASS, 21);
    pgp_s2k_key((Bytes){spec3, 11}, PASS, k, 32); left_secret("its key", k, 32);
    left_case("s2k", p_s2k, NULL);
    spec4[17] = 1; spec4[18] = 1; spec4[19] = 8;
    pgp_s2k_key((Bytes){spec4, 20}, PASS, k, 32); left_secret("its key, argon2", k, 32);
    left_case("argon2", p_argon, NULL);
    left_secret("key", key, 32);
    left_case("blake2b", p_blake, NULL);
    pgp_pbkdf2(256, PASS, 21, in, 16, 3, k, 32); left_secret("pbkdf2 key", k, 32);
    pgp_pkcs12_kdf(256, 1, (const u8 *)PASS, 21, in, 16, 3, k, 32); left_secret("pkcs12 key", k, 32);
    left_case("pbkdf2, pkcs12", p_kdf, NULL);
    aes_init(&aes, key, 256); left_secret("round keys", aes.rk, 240);
    left_case("key wrap", p_wrap, NULL);
    memset(h, 0, 16); aes_block(&aes, h, h); left_secret("AES of zeros", h, 16);
    left_secret("last piece of the text", in + 320, 13);
    left_case("eax, ocb, gcm, cfb", p_modes, NULL);
    random_bytes(des_in, 16);
    Buf opened_ = {.secret = true};
    for (int i = 0; i < 256 && !opened_.n; i++) des_in[7] = (u8)i, pgp_des3_cbc_decrypt(key, in, des_in, 16, &opened_); // until the last byte says that one byte is padding
    MUST(opened_.n >= 8);
    memcpy(k, opened_.p + 8, opened_.n - 8), memset(k + opened_.n - 8, (int)(16 - opened_.n), 16 - opened_.n);
    left_secret("last block of 3DES", k, 8);
    left_case("des3, its last block", p_des_last, NULL);
    buf_free(&opened_);
    left_case("cbc", p_cbc, NULL);
    random_bytes(rest, sizeof rest), rest[31] = 0xFF; // or what is left without the last block would end in a good padding now and then
    pgp_cbc_encrypt(&aes, in, rest, sizeof rest, &rest_sealed);
    left_secret("text with a rest", rest, sizeof rest);
    left_case("cbc, a rest in the last block", p_cbc_rest, NULL);
    left_case("cbc, wrong padding", p_cbc_torn, NULL);
    left_case("des3", p_des3, NULL);
    left_secret("unpadded", small + 224, 32);
    left_case("rsa padding", p_pad, NULL);

    // Session keys
    key_of_sample(0, "2.1.2", PKT_SECSUB); key_of_sample(1, "5.2", PKT_SECSUB); key_of_sample(2, "3.2", PKT_SECSUB);
    u8 point[97];
    static Buf p256;
    ec_public(EC_P256, point, scalar);
    pgp_put_be(&p256, 4, 1); pgp_put_be(&p256, 1700000000, 4); pgp_put_be(&p256, ALG_ECDH, 1);
    buf_add(&p256, "\x08\x2A\x86\x48\xCE\x3D\x03\x01\x07", 9); pgp_put_mpi(&p256, point, 65); buf_add(&p256, "\3\1\x08\x09", 4);
    MUST(pgp_key_parse((Bytes){(u8 *)p256.p, p256.n}, false, &keys[3]));
    memcpy(opened[3].d, scalar, 32); opened[3].n = 32;
    static const char *const names[] = {"older X25519", "X25519", "RSA", "P-256"};
    static Buf sealed;
    for (at = 0; at < 4; at++) for (ver = 3; ver <= 6; ver += 3) {
        char title[60];
        left_forget();
        left_secret("session key", session.key, 32);
        left_secret("private key", opened[at].d, opened[at].n);
        snprintf(title, sizeof title, "session_put v%d, %s", ver, names[at]);
        left_case(title, s_put, &out);
        sealed.n = 0; buf_add(&sealed, out.p, out.n);
        body = packet(&sealed);
        const size_t head = ver == 3 ? 10 : 3 + (body.p[1] - 0u); // up to the algorithm
        body = (Bytes){body.p + head, body.n - head};
        if (at < 2 || at == 3) { // the shared secret
            u8 z[48]; size_t zn;
            const u8 *eph = at == 1 ? body.p : body.p + 2 + (at == 0);
            MUST(agree(&keys[at], opened[at].d, eph, at == 3 ? 65 : 32, z, &zn));
            left_secret("shared secret", z, zn);
        }
        snprintf(title, sizeof title, "session_open v%d, %s", ver, names[at]);
        turn = 0, memset(both, 0, sizeof both);
        left_case(title, s_open, NULL);
        for (int i = 0; i < turn; i++) MUST(!memcmp(both[i].key, session.key, 32)); // only now: to compare puts it into registers, too
        ((u8 *)body.p)[body.n - 1] ^= 1;
        snprintf(title, sizeof title, "session_open v%d, %s, damaged", ver, names[at]);
        left_case(title, s_open_bad, NULL);
        ((u8 *)body.p)[body.n - 1] ^= 1;
    }
    // A passphrase before the data: its own key; a key under it, in both versions; and one that does not fit
    left_forget();
    left_secret("passphrase", PASS, 21);
    pgp_s2k_key((Bytes){spec3, 11}, PASS, k, 32); left_secret("its key", k, 32);
    buf_add(&sk, "\4\x09", 2); buf_add(&sk, spec3, 11);
    body = (Bytes){(u8 *)sk.p, sk.n}; left_case("session_from_pass, bare", s_pass, NULL);
    Aes a; u8 iv[16] = {0}, t33[33] = {9}, c33[33];
    memcpy(t33 + 1, session.key, 32); left_secret("session key", session.key, 32);
    aes_init(&a, k, 256); left_secret("round keys", a.rk, 240); pgp_cfb_encrypt(&a, iv, t33, c33, 33); buf_add(&sk, c33, 33);
    body = (Bytes){(u8 *)sk.p, sk.n}; left_case("session_from_pass, v4", s_pass, NULL); MUST(!memcmp(got.key, session.key, 32));
    body.n--; left_case("session_from_pass, v4, short", s_pass, NULL);
    const u8 info[4] = {0xC0 | PKT_SKESK, 6, 9, AEAD_OCB};
    u8 prk[32], kek[32], tag16[16], c32[32];
    hkdf_extract(256, NULL, 0, k, 32, prk); hkdf_expand(256, prk, info, 4, kek, 32); left_secret("prk", prk, 32); left_secret("kek", kek, 32);
    aes_init(&a, kek, 256); left_secret("round keys", a.rk, 240);
    pgp_aead_seal(AEAD_OCB, &a, in, info, 4, session.key, 32, c32, tag16);
    sk.n = 0; buf_add(&sk, "\6\x1D\x09\2\x0B", 5); buf_add(&sk, spec3, 11); buf_add(&sk, in, 15); buf_add(&sk, c32, 32); buf_add(&sk, tag16, 16);
    body = (Bytes){(u8 *)sk.p, sk.n}; left_case("session_from_pass, v6", s_pass, NULL); MUST(!memcmp(got.key, session.key, 32));
    sk.p[60] ^= 1; left_case("session_from_pass, v6, damaged", s_pass, NULL);
    // The data
    left_forget();
    left_secret("session key", session.key, 32);
    aes_init(&a, session.key, 256); left_secret("round keys", a.rk, 240);
    buf_add(&plain, in, 1000);
    for (ver = 1; ver <= 2; ver++) {
        left_case(ver == 1 ? "seipd 1" : "seipd 2", s_seipd, &out);
        sealed.n = 0; buf_add(&sealed, out.p, out.n); body = packet(&sealed);
        left_case(ver == 1 ? "seipd 1, opened" : "seipd 2, opened", s_seipd_open, NULL);
    }
    // Private keys, locked
    for (at = 0; at < 2; at++) {
        left_forget();
        left_secret("passphrase", PASS, 21); left_secret("private key", opened[at].d, 32);
        buf_free(&plain);
        plain.secret = true;
        if (at) buf_add(&plain, opened[at].d, 32); else { u8 turned[32]; for (int i = 0; i < 32; i++) turned[i] = opened[0].d[31 - i]; pgp_put_mpi(&plain, turned, 32); left_secret("the other way round", turned, 32); }
        s_lock();
        left_case(at ? "key locked, v6" : "key locked, v4", s_lock, &locked);
        left_case(at ? "key unlocked, v6" : "key unlocked, v4", s_unlock, NULL);
        left_case(at ? "key, wrong passphrase, v6" : "key, wrong passphrase, v4", s_unlock_bad, NULL);
    }

    // Everything together
    left_forget();
    pgp_init();
    text = sample(draft, "2.1.2");
    const char *p = text.p;
    char kind[40];
    pgp_armor_next(&p, text.p + text.n, kind, &raw);
    left_secret("private key", opened[0].d, 32);
    { u8 turned[32]; for (int i = 0; i < 32; i++) turned[i] = opened[0].d[31 - i]; left_secret("the other way round", turned, 32); }
    key_of_sample(3, "2.1.2", PKT_SECKEY); left_secret("private key that signs", opened[3].d, 32);
    left_secret("passphrase", PASS, 21);
    { const char *s = strstr(text.p, "\n\n"); s = s ? s + 2 : text.p; // and as it stands in the armor
      for (const char *l = s, *e; (e = strchr(l, '\n')) && *l != '-'; l = e + 1) if (e - l >= 60) left_secret("armored key", l, 64); }
    w_import();
    left_case("import of a private key", w_import, NULL);
    KeyInfo info_;
    MUST(pgp_find("alice@openpgp.example", &info_)); snprintf(fpr, sizeof fpr, "%s", info_.fingerprint);
    left_case("export of a private key", w_export, NULL);
    left_case("change of the passphrase", w_pass, NULL);
    left_case("encrypt and sign", w_seal, NULL);
    left_case("open", w_open, NULL);
    left_case("generate", w_generate, NULL);

    left_forget();
    t = sample(letters, "9216 5.5");
    const char *q = t.p;
    MUST(pem_next(&q, t.p + t.n, "PKCS12", &der));
    buf_free(&text);
    text = der;
    w_p12();
    tell_cms("bob@smime.example");
    left_case("import of PKCS #12", w_p12, NULL);
    unlock_damaged();
    random_bytes(k, 32), memset(k, 0xFF, 8);
    strange_file(k);
    left_secret("refused scalar", k, 32);
    left_case("import of a key above the order", w_strange, NULL);
    buf_free(&letter);
    letter = sample(letters, "9788 C.1.4");
    left_case("open S/MIME, RSA", w_cms_open, NULL);
    who = "bob@smime.example";
    left_case("sign S/MIME, RSA", w_cms_sign, NULL);
    left_case("encrypt S/MIME, RSA", w_cms_seal, &out);
    // Dana's: Ed25519 and X25519, and an older kind of lock
    left_forget();
    d = sample(letters, "9216 8.5");
    q = d.p;
    MUST(pem_next(&q, d.p + d.n, "PKCS12", &dana) && smime_import((u8 *)dana.p, dana.n, "dana", err));
    who = "dana@smime.example";
    tell_cms(who);
    left_case("sign S/MIME, Ed25519", w_cms_sign, NULL);
    left_case("encrypt S/MIME, X25519", w_cms_seal, &out);
    letter.n = 0;
    buf_str(&letter, "From: a@b\r\nContent-Type: application/pkcs7-mime\r\nContent-Transfer-Encoding: base64\r\n\r\n");
    base64_encode(out.p, out.n, false, &letter);
    left_case("open S/MIME, X25519", w_cms_open, NULL);
    left_empty("S/MIME, opened, all of the stack", w_cms_open, BELOW_256K), left_empty("S/MIME, signed, all of the stack", w_cms_sign, BELOW_256K), left_empty("S/MIME, sealed, all of the stack", w_cms_seal, BELOW_256K);
    buf_free(&text);
    text = sample(draft, "2.1.2");
    left_empty("OpenPGP, import, all of the stack", w_import, BELOW_256K), left_empty("OpenPGP, export, all of the stack", w_export, BELOW_256K);
    letter.n = 0, w_seal();
    left_empty("OpenPGP, opened, all of the stack", w_open, BELOW_256K), left_empty("OpenPGP, sealed, all of the stack", w_seal, BELOW_256K);
    left_empty("OpenPGP, a new key, all of the stack", w_generate_only, BELOW_256K);
    for (KeyInfo k_; pgp_find("new@x.ge", &k_);) MUST(pgp_delete(k_.fingerprint));
    left_empty("OpenPGP, another passphrase, all of the stack", w_pass, BELOW_256K);
    char cmd[100];
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", dir);
    if (system(cmd)) wrong++;
    printf("%d cases, %d leave something, %d went wrong\n", left_cases, left_bad, wrong);
    return left_bad || wrong;
}
