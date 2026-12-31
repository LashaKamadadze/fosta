// uses: base/base.c mail/parts.c crypto/*.c draw/inflate.c pim/pgp*.c pim/mime*.c pim/charset.c pim/smime*.c mail/plain.c
// The samples that RFC 9580 prints in its appendix A, and what it says must be refused. With an argument also those that
// take 2 GB of memory and some seconds each: A.5 and A.12.
#include "sys/sys.h"
#include "pim/pgp_int.h"
#include <unistd.h>

Mime *mime_foreign(const char *p, size_t n, Email **mail) { (void)mail; return mime_parse(p, n); }
char *secret_get(const char *a, const char *k) { (void)a; (void)k; return NULL; }
char *secret_read(const char *a, const char *k, SecretStatus *is) { char *s = secret_get(a, k); if (is) *is = s ? SECRET_READ : SECRET_ABSENT; return s; }
bool secret_set(const char *a, const char *k, const char *v) { (void)a; (void)k; (void)v; return false; }
void secret_del(const char *a, const char *k) { (void)a; (void)k; }
static const char samples[] = {
#embed "pgp/rfc9580.txt" suffix(, 0)
};
static int bad;
#define CHECK(x) do { if (!(x)) { bad++; printf("%s:%d: %s\n", __FILE__, __LINE__, #x); } } while (0)
#define PASS "correct horse battery staple"
#define HELLO "Hello, world!"

static Buf sample(const char *section) {
    char head[32];
    Buf b = {0};
    snprintf(head, sizeof head, "\n=== %s\n", section);
    const char *s = strstr(samples, head);
    if (!s) die("no sample %s", section);
    s += strlen(head);
    const char *e = strstr(s, "\n=== ");
    buf_add(&b, s, e ? (size_t)(e + 1 - s) : strlen(s));
    return b;
}
static Buf packets(const char *section) { // without the armor
    Buf t = sample(section), b = {0};
    const char *p = t.p;
    char kind[40];
    if (!pgp_armor_next(&p, t.p + t.n, kind, &b)) die("the armor of %s", section);
    buf_free(&t);
    return b;
}
static bool opens(const Buf *b, const char *pass, bool decrypted, SigState sig, const char *plain, const char *error) {
    Mime m = {.type = (char *)"application/octet-stream", .name = (char *)"x.pgp", .body = *b};
    CryptoResult r;
    pgp_open(&m, pass, &r);
    bool ok = r.decrypted == decrypted && r.sig == sig && (plain ? r.plain.n == strlen(plain) && !memcmp(r.plain.p, plain, r.plain.n) : !r.plain.n) && (error ? strstr(r.error, error) != NULL : !r.error[0]);
    if (!ok) printf("  decrypted %d, signature %d, error \"%s\", text \"%.*s\"\n", r.decrypted, r.sig, r.error, (int)r.plain.n, r.plain.p ? r.plain.p : "");
    buf_free(&r.plain);
    return ok;
}
static Unlock unlocks(const Buf *b, int tag, bool sub, const char *pass) { // the first packet of this kind
    Rd r = pgp_rd_of(b->p, b->n);
    Pkt k;
    Unlock u = UNLOCK_NONE;
    for (bool found = false; !found && pgp_pkt_next(&r, &k); pgp_pkt_free(&k)) {
        PgpKey key;
        Secret s;
        if (k.tag == tag && pgp_key_parse(k.body, true, &key)) { u = pgp_key_unlock(&key, sub, pass, &s); found = true; }
    }
    return u;
}

static void keys(bool large) {
    char err[CRYPT_ERR];
    // A.1 and A.2: the older Ed25519
    Buf key = packets("A.1"), sig = packets("A.2");
    PgpKey k;
    Sig s;
    Hash h = {0};
    CHECK(pgp_key_parse((Bytes){(u8 *)key.p + 2, key.n - 2}, false, &k) && !memcmp(k.fpr, "\xC9\x59\xBD\xBA\xFA\x32\xA2\xF8\x9A\x15\x3B\x67\x8C\xFD\xE1\x21\x97\x96\x5A\x9A", 20));
    CHECK(pgp_sig_parse((Bytes){(u8 *)sig.p + 2, sig.n - 2}, &s) && pgp_sig_by(&s, &k) && pgp_sig_begin(&s, &h));
    Hash other = h;
    hash_add(&h, "OpenPGP", 7);
    hash_add(&other, "OpenPGp", 7);
    CHECK(pgp_sig_check(&s, h, &k) && !pgp_sig_check(&s, other, &k));
    buf_free(&key);
    buf_free(&sig);
    // A.4 and A.5: the same key, open and locked with Argon2id
    key = packets("A.4");
    CHECK(unlocks(&key, PKT_SECKEY, false, NULL) == UNLOCK_OK && unlocks(&key, PKT_SECSUB, true, NULL) == UNLOCK_OK);
    buf_free(&key);
    key = packets("A.5");
    CHECK(unlocks(&key, PKT_SECKEY, false, NULL) == UNLOCK_NEEDS_PASS);
    if (large) {
        CHECK(unlocks(&key, PKT_SECKEY, false, PASS) == UNLOCK_OK && unlocks(&key, PKT_SECSUB, true, PASS) == UNLOCK_OK);
        CHECK(unlocks(&key, PKT_SECKEY, false, "correct horse") == UNLOCK_WRONG_PASS);
        CHECK(unlocks(&key, PKT_SECKEY, true, PASS) == UNLOCK_WRONG_PASS); // it is bound to the kind of packet it is in
    }
    buf_free(&key);
    // A.3 to A.8: letters for it and from it
    Buf cert = sample("A.3"), secret = sample(large ? "A.5" : "A.4"), clear = sample("A.6"), one = sample("A.7"), locked = sample("A.8.5");
    CHECK(opens(&locked, PASS, false, SIG_NONE, NULL, "a key you do not have"));
    CHECK(pgp_import(cert.p, cert.n, err));
    static const char list[] = "What we need from the grocery store:\n\n- tofu\n- vegetables\n- noodles\n";
    CHECK(opens(&one, NULL, false, SIG_GOOD, list, NULL));
    CHECK(opens(&clear, NULL, false, SIG_GOOD, "What we need from the grocery store:\r\n\r\n- tofu\r\n- vegetables\r\n- noodles\r\n", NULL));
    CHECK(opens(&locked, PASS, false, SIG_NONE, NULL, "a key you do not have"));
    CHECK(pgp_import(secret.p, secret.n, err));
    CHECK(opens(&locked, PASS, true, SIG_NONE, HELLO, NULL));
    if (large) CHECK(opens(&locked, "x", false, SIG_NONE, NULL, "not the right passphrase"));
    Buf *all[] = {&cert, &secret, &clear, &one, &locked};
    for (int i = 0; i < COUNT(all); i++) buf_free(all[i]);
}
static void passphrases(bool large) {
    static const char *const s[] = {"A.9.5", "A.10.5", "A.11.5", "A.12.1", "A.12.2", "A.12.3"}; // EAX, OCB, GCM; Argon2
    for (int i = 0; i < (large ? 6 : 3); i++) {
        Buf b = sample(s[i]);
        CHECK(opens(&b, "password", true, SIG_NONE, HELLO, NULL) || (printf("  %s\n", s[i]), false));
        if (i < 3) CHECK(opens(&b, "passw0rd", false, SIG_NONE, NULL, "not the right passphrase"));
        buf_free(&b);
    }
}
int main(int argc, char **argv) {
    (void)argv;
    char dir[] = "/tmp/fosta-pgp-XXXXXX";
    if (!mkdtemp(dir)) return 2;
    setenv("HOME", dir, 1);
    setenv("XDG_DATA_HOME", dir, 1);
    setenv("XDG_CONFIG_HOME", dir, 1);
    pgp_init();
    keys(argc > 1);
    passphrases(argc > 1);
    char cmd[100];
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", dir);
    if (system(cmd)) bad++;
    printf(bad ? "%d checks failed\n" : "rfc9580: all good\n", bad);
    return bad > 0;
}
