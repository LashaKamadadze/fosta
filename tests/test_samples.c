// uses: base/base.c mail/parts.c crypto/*.c draw/inflate.c pim/smime*.c pim/pgp*.c pim/mime*.c pim/charset.c mail/plain.c
// Keys and letters that others have published for trying programs against each other: the OpenPGP samples of
// draft-bre-openpgp-samples-03; the S/MIME keys of RFC 9216 and letters of RFC 9788. With file names: the letters of NIST's PKITS.
#include "sys/sys.h"
#include "pim/pgp_int.h"
#include "pim/pgp_mail.h"
#include "pim/smime_int.h"
#include <unistd.h>

Mime *mime_foreign(const char *p, size_t n, Email **mail) { (void)mail; return mime_parse(p, n); }
static struct { char name[100], value[100]; } secrets[16];
static int n_secrets, bad;
char *secret_get(const char *a, const char *k) { (void)k; for (int i = n_secrets; i--;) if (str_eq(secrets[i].name, a)) return xstrdup(secrets[i].value); return NULL; }
char *secret_read(const char *a, const char *k, SecretStatus *is) { char *s = secret_get(a, k); if (is) *is = s ? SECRET_READ : SECRET_ABSENT; return s; }
bool secret_set(const char *a, const char *k, const char *v) {
    (void)k;
    if (n_secrets == COUNT(secrets)) return false;
    snprintf(secrets[n_secrets].name, 100, "%s", a);
    snprintf(secrets[n_secrets++].value, 100, "%s", v);
    return true;
}
void secret_del(const char *a, const char *k) { (void)a; (void)k; }
#define CHECK(x) do { if (!(x)) { bad++; printf("%s:%d: %s\n", __FILE__, __LINE__, #x); } } while (0)

static const char pgp_text[] = {
#embed "pgp/draft-samples.txt" suffix(, 0)
}, smime_text[] = {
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

// ── OpenPGP ─────────────────────────────────────────────────────
static bool import(const char *section, char err[CRYPT_ERR]) {
    Buf b = sample(pgp_text, section);
    const bool ok = pgp_import(b.p, b.n, err);
    buf_free(&b);
    return ok;
}
static bool goes(const char *who, const char *as) { // a letter for this one, signed by that one, there and back
    static const char text[] = "Content-Type: text/plain\r\n\r\nHello\r\n";
    char err[CRYPT_ERR] = "";
    Buf b = {0};
    bool ok = pgp_encrypt(text, sizeof text - 1, (const char *const[]){who, NULL}, as, NULL, &b, err);
    Mime m = {.type = (char *)"application/octet-stream", .name = (char *)"x.asc", .body = b};
    CryptoResult r = {0};
    if (ok) pgp_open(&m, NULL, &r);
    ok = ok && r.decrypted && r.sig == SIG_GOOD && str_eq(r.plain.p, text) && !r.error[0];
    if (!ok) printf("  %s to %s: %s%s\n", as, who, err, r.error);
    buf_free(&r.plain);
    buf_free(&b);
    return ok;
}
static void openpgp(void) {
    char err[CRYPT_ERR];
    KeyInfo k;
    static const struct { const char *email, *name, *open, *secret, *away, *fpr; } T[] = {
        {"alice@openpgp.example", "Alice Lovelace <alice@openpgp.example>", "2.1.1", "2.1.2", "2.1.3", "EB85BB5FA33A75E15E944E63F231550C4F47E38E"},
        {"bob@openpgp.example", "Bob Babbage <bob@openpgp.example>", "3.1", "3.2", "3.3", "D1A66E1A23B182C9980F788CFBFCC82A015E7330"}};
    for (int i = 0; i < 2; i++) {
        CHECK(import(T[i].open, err) && pgp_find(T[i].email, &k) && !k.secret && k.encrypts && str_eq(k.name, T[i].name) && str_eq(k.fingerprint, T[i].fpr));
        CHECK(import(T[i].secret, err) && pgp_find(T[i].email, &k) && k.secret && !k.locked);
        CHECK(goes(T[i].email, T[i].email));
    }
    CHECK(goes("bob@openpgp.example", "alice@openpgp.example") && goes("alice@openpgp.example", "bob@openpgp.example"));
    CHECK(!import("4.1", err) && strstr(err, "not supported")); // Carol: DSA and ElGamal
    // Alice's and David's of version 6: found by their fingerprints, for the first has the address of the older one
    CHECK(import("2.2.1", err) && import("2.2.2", err) && import("5.1", err) && import("5.2", err));
    KeyInfo all[16];
    const int n = pgp_keys(all, 16);
    int six = 0;
    for (int i = 0; i < n; i++) {
        if (strlen(all[i].fingerprint) < 63) continue;
        six++;
        CHECK(all[i].secret && all[i].encrypts && goes(all[i].fingerprint, all[i].fingerprint));
        CHECK(import(strstr(all[i].name, "Alice") ? "2.2.3" : "5.3", err) && pgp_find(all[i].fingerprint, &k) && k.revoked && !k.encrypts && pgp_delete(all[i].fingerprint));
    }
    CHECK(six == 2);
    for (int i = 0; i < 2; i++) { // the revocations that were put aside
        CHECK(import(T[i].away, err) && pgp_find(T[i].email, &k) && k.revoked && !k.encrypts);
        CHECK(!pgp_encrypt("x", 1, (const char *const[]){T[i].email, NULL}, NULL, NULL, &(Buf){0}, err));
    }
}

// ── S/MIME ──────────────────────────────────────────────────────
static CryptoResult open_letter(const char *p, size_t n) {
    Mime *m = mime_parse(p, n);
    CryptoResult r;
    smime_open(m, NULL, &r);
    mime_free(m);
    return r;
}
static void get_p12(const char *section, const char *pass) {
    char err[CRYPT_ERR] = "";
    Buf t = sample(smime_text, section), der = {0};
    const char *p = t.p;
    CHECK(pem_next(&p, t.p + t.n, "PKCS12", &der) && !smime_import((u8 *)der.p, der.n, "wrong", err) && crypt_asks_pass(err));
    CHECK(smime_import((u8 *)der.p, der.n, pass, err) || (printf("  %s: %s\n", section, err), false));
    buf_free(&t);
    buf_free(&der);
}
static void letters(const char *text) {
    int n = 0;
    for (const char *s = text; (s = strstr(s, "\n=== 9788 ")); n++) {
        char name[20], section[30];
        sscanf(s += 10, "%19s", name);
        snprintf(section, sizeof section, "9788 %s", name);
        Buf b = sample(text, section);
        const bool locked = !strncmp(name, "C.3.", 4) || str_eq(name, "C.1.4") || str_eq(name, "C.1.8"), open = str_eq(name, "C.1.1") || str_eq(name, "C.1.5");
        CryptoResult r = open_letter(b.p, b.n);
        // The enciphered ones use CBC; what protects them is the signature inside
        const bool ok = r.decrypted == locked && r.sig == (open ? SIG_NONE : SIG_GOOD) && !r.error[0] && !!r.plain.n == !open;
        if (!ok) { bad++; printf("%s: decrypted %d, signature %d, %s\n", name, r.decrypted, r.sig, r.error); }
        buf_free(&r.plain);
        if (!open && !locked && strstr(b.p, "multipart/signed")) { // a word changed
            char *w = strstr(b.p, "message.");
            if (w) { *w = 'M'; r = open_letter(b.p, b.n); CHECK(r.sig == SIG_BAD); buf_free(&r.plain); }
        }
        buf_free(&b);
    }
    printf("%d letters of RFC 9788\n", n);
}
static void smime(const char *more) {
    static const char *const who[] = {"alice@smime.example", "bob@smime.example", "carlos@smime.example", "dana@smime.example"};
    get_p12("9216 5.5", "bob");
    letters(smime_text);
    if (more) letters(more);
    get_p12("9216 4.5", "alice"); get_p12("9216 7.5", "carlos"); get_p12("9216 8.5", "dana"); // the last two: Ed25519 and X25519
    for (int a = 0; a < 4; a++) for (int b = 0; b < 4; b++) {
        char err[CRYPT_ERR] = "";
        Buf sig = {0}, out = {0}, letter = {0}, mail = {0};
        buf_fmt(&letter, "From: %s\r\nTo: %s\r\nSubject: Hi\r\nContent-Type: text/plain\r\n\r\nHello\r\n", who[a], who[b]);
        CHECK(pgp_crypt_mail(CRYPT_SMIME, letter.p, letter.n, who[a], (const char *const[]){who[b], NULL}, true, true, NULL, &mail, err) || (printf("  %s\n", err), false));
        CryptoResult r = open_letter(mail.p ? mail.p : "", mail.n);
        CHECK((r.decrypted && r.sig == SIG_GOOD && !r.error[0]) || (printf("  %s to %s: %s\n", who[a], who[b], r.error), false));
        buf_free(&r.plain); buf_free(&sig); buf_free(&out); buf_free(&letter); buf_free(&mail);
    }
}
static void pkits(int n, char **files) { // whose names say what must come out
    int good = 0;
    for (int i = 0; i < n; i++) {
        Buf b = {0};
        if (!read_file(files[i], &b)) die("cannot read %s", files[i]);
        const char *name = strrchr(files[i], '/') + 1;
        Mime *m = mime_parse(b.p, b.n);
        free(m->headers); // the sender's address is in none of these certificates
        m->headers = NULL;
        CryptoResult r;
        smime_open(m, NULL, &r);
        const bool want = !str_istarts(name, "Signedinvalid") && !str_istarts(name, "Invalid");
        good += want == (r.sig == SIG_GOOD);
        if (want != (r.sig == SIG_GOOD)) printf("%s: signature %d %s\n", name, r.sig, r.error);
        buf_free(&r.plain);
        mime_free(m);
        buf_free(&b);
    }
    printf("%d of %d letters of PKITS as their names say\n", good, n);
}
int main(int argc, char **argv) {
    char dir[] = "/tmp/fosta-pgp-XXXXXX", root[100];
    if (!mkdtemp(dir)) return 2;
    setenv("HOME", dir, 1);
    setenv("XDG_DATA_HOME", dir, 1);
    setenv("XDG_CONFIG_HOME", dir, 1);
    Buf pem = sample(smime_text, "9216 3.1"), more = {0}, ed = sample(smime_text, "9216 6.1");
    buf_add(&pem, ed.p, ed.n);
    snprintf(root, sizeof root, "%s/roots.pem", dir);
    write_file(root, pem.p, pem.n, 0600);
    if (argc < 3) setenv("SSL_CERT_FILE", root, 1); // else the one it is given
    if (argc == 2) read_file(argv[1], &more);
    if (argc > 2) pkits(argc - 1, argv + 1);
    else {
        pgp_init();
        openpgp();
        smime(more.p);
    }
    buf_free(&pem); buf_free(&ed); buf_free(&more);
    char cmd[100];
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", dir);
    if (system(cmd)) bad++;
    printf(bad ? "%d checks failed\n" : "samples: all good\n", bad);
    return bad > 0;
}
