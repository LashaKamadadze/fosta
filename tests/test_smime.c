// uses: base/base.c mail/parts.c crypto/*.c draw/inflate.c pim/smime*.c pim/pgp*.c pim/mime*.c pim/charset.c mail/plain.c
// S/MIME: letters and PKCS #12 files made by OpenSSL (tests/pgp/make-fixtures.sh), and our own way there and back.
#include "mail/parts.h"
#include "pim/pgp_mail.h"
#include "pim/smime_int.h"
#include "sys/sys.h"
#include <errno.h>
#include <fcntl.h>
#include <sys/syscall.h>
#include <unistd.h>

// Letters inside of letters are read in a box (pim/box_text.c, tests/test_box_text.c); here without one
Mime *mime_foreign(const char *p, size_t n, Email **mail) { (void)mail; return mime_parse(p, n); }
static const char ca[] = {
#embed "pgp/fix/ca.crt" suffix(, 0)
}, signed_[] = {
#embed "pgp/fix/cms-signed.eml" suffix(, 0)
}, sha1_signed[] = {
#embed "pgp/fix/cms-sha1.eml" suffix(, 0)
}, early[] = {
#embed "pgp/fix/cms-early.eml" suffix(, 0)
}, opaque[] = {
#embed "pgp/fix/cms-opaque.eml" suffix(, 0)
}, rsa_cbc[] = {
#embed "pgp/fix/cms-rsa-cbc.eml" suffix(, 0)
}, oaep_gcm[] = {
#embed "pgp/fix/cms-oaep-gcm.eml" suffix(, 0)
}, ecdh_signed[] = {
#embed "pgp/fix/cms-ecdh-signed.eml" suffix(, 0)
}, short_[] = {
#embed "pgp/fix/cms-short.eml" suffix(, 0)
}, short_crt[] = {
#embed "pgp/fix/short.crt" suffix(, 0)
}, part[] = {
#embed "pgp/fix/part" suffix(, 0)
};
static const u8 lia[] = {
#embed "pgp/fix/lia.p12"
}, eka[] = {
#embed "pgp/fix/eka.p12"
};
static struct { char name[100], value[100]; } secrets[16]; // the Secret Service, played by a table
static int n_secrets;
static bool locked;
char *secret_get(const char *a, const char *k) {
    (void)k;
    for (int i = n_secrets; !locked && i--;) if (str_eq(secrets[i].name, a)) return xstrdup(secrets[i].value);
    return NULL;
}
static bool shy; // the first question is cancelled, the next one answered
char *secret_read(const char *a, const char *k, SecretStatus *is) {
    char *s = shy ? NULL : secret_get(a, k);
    if (is) *is = s ? SECRET_READ : locked || shy ? SECRET_LATER : SECRET_ABSENT;
    return s;
}
bool secret_set(const char *a, const char *k, const char *v) {
    (void)k;
    if (locked || n_secrets == COUNT(secrets)) return false;
    snprintf(secrets[n_secrets].name, 100, "%s", a);
    snprintf(secrets[n_secrets++].value, 100, "%s", v);
    return true;
}
void secret_del(const char *a, const char *k) { (void)k; for (int i = n_secrets; !locked && i--;) if (str_eq(secrets[i].name, a)) secrets[i] = secrets[--n_secrets]; }

static bool no_p8; // the disk is full, and a private key does not get into its place
int rename(const char *a, const char *b) {
    if (no_p8 && str_ends(b, ".p8")) { errno = ENOSPC; return -1; }
    return (int)syscall(SYS_renameat2, AT_FDCWD, a, AT_FDCWD, b, 0);
}
static int bad;
#define CHECK(x) do { if (!(x)) { bad++; printf("%s:%d: %s\n", __FILE__, __LINE__, #x); } } while (0)

static bool opens(const char *mail, bool decrypted, SigState sig, const char *plain, const char *error) {
    Mime *m = mime_parse(mail, strlen(mail));
    CryptoResult r;
    smime_open(m, NULL, &r);
    bool ok = r.decrypted == decrypted && r.sig == sig && (!plain || str_eq(r.plain.p, plain)) && (error ? strstr(r.error, error) != NULL : !r.error[0]);
    // The number says what the words say
    bool needs = strstr(r.error, "Enter the passphrase"), wrong = strstr(r.error, "not the right passphrase");
    CryptoWhy why = needs ? WHY_PASS_NEEDED : wrong ? WHY_PASS_WRONG : strstr(r.error, "not the address") ? WHY_OTHER_ADDRESS : strstr(r.error, "Nobody has confirmed") ? WHY_UNCONFIRMED : WHY_OTHER;
    ok &= r.why == why && crypt_asks_pass(r.error) == (needs || wrong);
    if (!ok) printf("  decrypted %d, signature %d, signer %s, error \"%s\", text \"%.200s\"\n", r.decrypted, r.sig, r.signer, r.error, r.plain.p ? r.plain.p : "");
    buf_free(&r.plain);
    mime_free(m);
    return ok;
}
static char *changed(const char *s, const char *from, const char *to) {
    const char *at = strstr(s, from);
    Buf b = {0};
    if (!at) { printf("no \"%s\" in the fixture\n", from); bad++; return xstrdup(s); }
    buf_add(&b, s, (size_t)(at - s));
    buf_str(&b, to);
    buf_str(&b, at + strlen(from));
    return b.p;
}
static void encodings(void) {
    // Streamed BER: a sequence without a length, a string in pieces, nested
    static const u8 ber[] = {0x30, 0x80, 0x24, 0x80, 0x04, 2, 'a', 'b', 0x24, 5, 0x04, 1, 'c', 0x04, 0, 0, 0, 0x02, 1, 5, 0, 0};
    static const u8 der[] = {0x30, 8, 0x04, 3, 'a', 'b', 'c', 0x02, 1, 5};
    Buf b = {0};
    CHECK(smime_ber_to_der(ber, sizeof ber, &b) && b.n == sizeof der && !memcmp(b.p, der, b.n));
    for (size_t i = 0; i < sizeof ber - 1; i++) { b.n = 0; CHECK(!smime_ber_to_der(ber, i, &b)); }
    u8 deep[4000];
    for (int i = 0; i < 4000; i += 2) { deep[i] = 0x30; deep[i + 1] = 0x80; }
    b.n = 0;
    CHECK(!smime_ber_to_der(deep, sizeof deep, &b));
    // Lengths at the borders, and numbers
    for (size_t n = 120; n < 70000; n = n * 3 / 2) {
        b.n = 0;
        size_t at = smime_der_open(&b, 0x30);
        for (size_t i = 0; i < n; i++) buf_ch(&b, 0);
        smime_der_close(&b, at);
        Der d = {(u8 *)b.p, b.n};
        DerItem it;
        CHECK(smime_der_take(&d, 0x30, &it) && it.body.n == n && !d.n);
    }
    static const u32 nums[] = {0, 1, 127, 128, 255, 256, 65535, 0x7FFFFFFF, 0x80000000, 0xFFFFFFFF};
    for (int i = 0; i < COUNT(nums); i++) {
        u32 v = 1;
        b.n = 0;
        smime_der_uint(&b, nums[i]);
        Der d = {(u8 *)b.p, b.n};
        CHECK(smime_der_small(&d, &v) && v == nums[i]);
    }
    buf_free(&b);
}
static void padding(const PrivKey *k, const Cert *c) {
    Bytes n = {c->key_n.p, c->key_n.n}, e = {c->key_e.p, c->key_e.n};
    u8 msg[32], out[1024], em[1024], back[33];
    random_bytes(msg, 32);
    CHECK(pgp_rsa_seal_pkcs1(n, e, msg, 32, out) && rsa_private(k->n, k->nn, k->d, k->dn, out, k->nn, em));
    CHECK(pgp_rsa_unpad_pkcs1(em, k->nn, back, 32) == ~0u && !memcmp(back, msg, 32));
    CHECK(!pgp_rsa_unpad_pkcs1(em, k->nn, back, 31) && !pgp_rsa_unpad_pkcs1(em, k->nn, back, 33));
    em[5] = 0; CHECK(!pgp_rsa_unpad_pkcs1(em, k->nn, back, 32)); em[5] = 1;
    em[1] = 1; CHECK(!pgp_rsa_unpad_pkcs1(em, k->nn, back, 32));
    CHECK(pgp_rsa_seal_oaep(n, e, 256, msg, 32, out) && rsa_private(k->n, k->nn, k->d, k->dn, out, k->nn, em));
    CHECK(pgp_rsa_unpad_oaep(256, 256, em, k->nn, back, 32) == ~0u && !memcmp(back, msg, 32));
    CHECK(!pgp_rsa_unpad_oaep(256, 256, em, k->nn, back, 31) && !pgp_rsa_unpad_oaep(256, 160, em, k->nn, back, 32));
    em[40] ^= 1; CHECK(!pgp_rsa_unpad_oaep(256, 256, em, k->nn, back, 32));
}
static void from_others(void) {
    char err[CRYPT_ERR];
    CHECK(opens(rsa_cbc, false, SIG_NONE, "", "a certificate you do not have"));
    CHECK(opens(signed_, false, SIG_GOOD, part, NULL)); // the certificate is in it, and leads to the root
    CHECK(smime_has("eka@x.ge", false) && !smime_has("eka@x.ge", true)); // and was kept
    CHECK(!smime_import(lia, sizeof lia, "no", err) && crypt_asks_pass(err));
    CHECK(!smime_import(lia, 500, "pw", err) && err[0]);
    CHECK(!smime_import((const u8 *)"hello", 5, "pw", err) && err[0]);
    locked = true;
    CHECK(!smime_import(lia, sizeof lia, "pw", err) && strstr(err, "keyring") && !crypt_asks_pass(err));
    locked = false;
    CHECK(smime_import(lia, sizeof lia, "pw", err) && smime_has("LIA@x.ge", true) && !smime_has("ia@x.ge", false));
    CHECK(smime_import(eka, sizeof eka, "pw", err) && smime_has("eka@x.ge", true)); // Triple DES and SHA-1
    // Once more: it is sealed with the same key as before, not with a new one in its place. Should the new file not get onto the disk, the old one still opens
    StoredCerts mine = {0};
    smime_store_load(&mine);
    const StoredCert *first = smime_store_find(&mine, "lia@x.ge", true, false);
    char name[100];
    snprintf(name, sizeof name, "smime-%s", first ? first->id : "");
    char *was = secret_get(name, "key");
    const int sealed = n_secrets;
    CHECK(was && smime_import(lia, sizeof lia, "pw", err) && n_secrets == sealed + 1); // saved again, for whoever made it may have been killed before it was certain (612)
    char *is = secret_get(name, "key");
    CHECK(str_eq(is, was));
    free(is); free(was);
    smime_store_free(&mine);
    smime_store_load(&mine);
    PrivKey k_;
    const StoredCert *hers = smime_store_find(&mine, "lia@x.ge", true, false);
    CHECK(hers && smime_store_unlock(hers, &k_));
    smime_store_free(&mine);
    // And with a keyring that was closed when it was asked, and is open a moment later: what it has is not replaced (643)
    const int then = n_secrets;
    shy = no_p8 = true;
    CHECK(!smime_import(lia, sizeof lia, "pw", err) && strstr(err, "keyring") && n_secrets == then);
    shy = no_p8 = false;
    smime_store_load(&mine);
    hers = smime_store_find(&mine, "lia@x.ge", true, false);
    CHECK(hers && smime_store_unlock(hers, &k_));
    smime_store_free(&mine);

    char *s = changed(signed_, "dear", "evil");
    CHECK(opens(s, false, SIG_BAD, NULL, "changed"));
    free(s);
    s = changed(signed_, "From: eka@x.ge", "From: Eka <boss@x.ge>");
    CHECK(opens(s, false, SIG_UNTRUSTED, part, "not the address"));
    free(s);
    CHECK(opens(sha1_signed, false, SIG_UNTRUSTED, part, "SHA-1")); // genuine, but nobody can tell any more
    CHECK(opens(early, false, SIG_EXPIRED, part, "not valid when this was signed")); // also when the person brought the certificate in
    CHECK(opens(opaque, false, SIG_GOOD, part, NULL)); // streamed: BER
    CHECK(opens(rsa_cbc, true, SIG_NONE, part, "does not show whether"));
    CHECK(opens(oaep_gcm, true, SIG_NONE, part, NULL));
    CHECK(opens(ecdh_signed, true, SIG_GOOD, part, NULL));
    locked = true;
    CHECK(opens(oaep_gcm, false, SIG_NONE, "", "Unlock your keyring"));
    locked = false;
}
static void our_own(void) {
    char err[CRYPT_ERR];
    static const char letter[] = "From: Lia <lia@x.ge>\r\nTo: eka@x.ge\r\nSubject: Hi\r\nContent-Type: text/plain\r\n\r\nOne\r\nTwo\r\n";
    static const char inside[] = "Content-Type: text/plain\r\n\r\nOne\r\nTwo\r\n";
    const char *const who[] = {"lia@x.ge", "eka@x.ge"};
    for (int i = 0; i < 2; i++) // RSA signs and ECDH encrypts, then the other way round
        for (int how = 1; how < 4; how++) {
            char *l = i ? changed(letter, "From: Lia <lia@x.ge>", "From: eka@x.ge") : xstrdup(letter);
            Buf b = {0};
            CHECK(pgp_crypt_mail(CRYPT_SMIME, l, strlen(l), who[i], (const char *const[]){who[1 - i], NULL}, how & 1, how & 2, NULL, &b, err));
            CHECK(b.n && opens(b.p, how & 2, how & 1 ? SIG_GOOD : SIG_NONE, inside, NULL));
            if (how & 2) CHECK(b.n && strstr(b.p, "authEnveloped-data") && !strstr(b.p, "\r\nOne\r\n")); // both sides can read GCM. As a line: "One" alone stands in base64 by chance
            buf_free(&b);
            free(l);
        }
    Buf b = {0};
    CHECK(!smime_encrypt("x", 1, (const char *const[]){"lia@x.ge", "who@x.ge", NULL}, &b, err) && !b.n && strstr(err, "who@x.ge"));
    // S/MIME shows for whom a letter was encrypted: with somebody in Bcc it must refuse, unless he stands in To as well
    static const char bcc[] = "From: lia@x.ge\r\nTo: lia@x.ge\r\nBcc: eka@x.ge\r\nContent-Type: text/plain\r\n\r\nOne\r\n", open[] = "From: lia@x.ge\r\nTo: Eka@x.ge\r\nBcc: eka@x.ge\r\n\r\nOne\r\n";
    CHECK(!pgp_crypt_mail(CRYPT_SMIME, bcc, strlen(bcc), "lia@x.ge", (const char *const[]){"lia@x.ge", "eka@x.ge", NULL}, false, true, NULL, &b, err) && !b.n && strstr(err, "eka@x.ge"));
    CHECK(pgp_crypt_mail(CRYPT_SMIME, bcc, strlen(bcc), "lia@x.ge", (const char *const[]){"lia@x.ge", "eka@x.ge", NULL}, true, false, NULL, &b, err) && b.n);
    b.n = 0;
    CHECK(pgp_crypt_mail(CRYPT_SMIME, open, strlen(open), "lia@x.ge", (const char *const[]){"eka@x.ge", NULL}, false, true, NULL, &b, err) && b.n);
    b.n = 0;
    CHECK(!smime_sign("x", 1, "who@x.ge", &b, err) && !b.n);
    // As a letter it goes in two: each can be opened, and is locked for as many as it says (353)
    // Who is in secret is what the letter says, however its header writes him; and whoever stands in To as well, in capitals, is no secret (652)
    static const char odd[] = "From: lia@x.ge\r\nTo: lia@x.ge\r\nBcc: eka@xn--x-ge\r\nContent-Type: text/plain\r\n\r\nOne\r\n";
    CHECK(pgp_crypt_letters(CRYPT_SMIME, odd, strlen(odd), "lia@x.ge", (const char *const[]){"lia@x.ge", NULL}, (const char *const[]){"eka@x.ge", NULL}, false, true, NULL, &b, err) && parts_count(b.p) == 2);
    b.n = 0;
    CHECK(pgp_crypt_letters(CRYPT_SMIME, open, strlen(open), "lia@x.ge", (const char *const[]){"Eka@x.ge", NULL}, (const char *const[]){"eka@X.GE", NULL}, false, true, NULL, &b, err) && parts_count(b.p) == 1);
    b.n = 0;
    CHECK(pgp_crypt_letters(CRYPT_SMIME, bcc, strlen(bcc), "lia@x.ge", (const char *const[]){"lia@x.ge", NULL}, (const char *const[]){"eka@x.ge", NULL}, true, true, NULL, &b, err) && parts_count(b.p) == 2);
    for (int i = 0; i < 2; i++) {
        Piece p;
        CHECK(part_at(b.p, i, &p));
        char *one = xstrndup(p.msg, p.n), *to = part_to(&p, 0), *body = strstr(one, "\r\n\r\n");
        CHECK(str_eq(to, i ? "eka@x.ge" : "lia@x.ge") && !!strstr(one, "Bcc:") == !i && strstr(one, "application/pkcs7-mime"));
        CHECK(opens(one, true, SIG_GOOD, "Content-Type: text/plain\r\n\r\nOne\r\n", NULL));
        Buf der = {0};
        base64_decode(body, strlen(body), &der);
        int locks = 0;
        for (size_t k = 0; k + 9 < der.n && k < 4000; k++) locks += !memcmp(der.p + k, "\x2a\x86\x48\x86\xf7\x0d\x01\x01\x07", 9) || !memcmp(der.p + k, "\x2b\x81\x04\x01\x0b", 5) || !memcmp(der.p + k, "\x2a\x86\x48\x86\xf7\x0d\x01\x01\x01", 9);
        // herself alone, then two
        CHECK(locks == 1 + i || (printf("  %d locks in part %d\n", locks, i), false));
        buf_free(&der); free(one); free(to);
    }
    b.n = 0;

    // Each byte in turn: no other text may ever come out
    CHECK(smime_encrypt(part, strlen(part), (const char *const[]){"eka@x.ge", NULL}, &b, err));
    for (size_t i = 0; i <= b.n; i++) {
        Mime m = {.type = (char *)"application/pkcs7-mime", .body = b};
        CryptoResult r;
        if (i < b.n) b.p[i] ^= 0x10;
        smime_open(&m, NULL, &r);
        if (i == b.n) CHECK(r.decrypted && str_eq(r.plain.p, part));
        else { CHECK(!r.plain.n || str_eq(r.plain.p, part)); b.p[i] ^= 0x10; }
        buf_free(&r.plain);
    }
    buf_free(&b);
    // And of a signature: the text must be the signed one, or the signature must not be good
    CHECK(smime_sign(part, strlen(part), "eka@x.ge", &b, err));
    Mime sig = {.type = (char *)"application/pkcs7-signature", .body = b};
    Mime text = {.type = (char *)"text/plain", .raw = part, .raw_n = strlen(part), .next = &sig};
    Mime all = {.type = (char *)"multipart/signed", .headers = (char *)"From: eka@x.ge\r\n", .child = &text};
    for (size_t i = 0; i < b.n; i += 3) {
        CryptoResult r;
        b.p[i] ^= 1;
        smime_open(&all, NULL, &r);
        // Changes in the certificate next to it do no harm: we have a copy. The signature itself is at the end
        if (r.sig == SIG_GOOD) CHECK(str_eq(r.plain.p, part) && i + 60 < b.n);
        b.p[i] ^= 1;
        buf_free(&r.plain);
    }
    buf_free(&b);
}
static int files_of(const char *id) {
    static const char *const ends[] = {"crt", "p8", "marks"};
    int n = 0;
    char path[400];
    for (int i = 0; i < COUNT(ends); i++) { snprintf(path, sizeof path, "%s/keys/%s.%s", dir_data(), id, ends[i]); n += !access(path, F_OK); }
    return n;
}
// The list for the settings, and deleting. LIA and EKA are what openssl x509 -fingerprint -sha256 says
static void listed(void) {
    static const char LIA[] = "8F569B8D4DEF4DC38FBBCC5723A31F9C12BCB378441C0569D877AF724FCB5109", EKA[] = "7BF301E46E8D0759F95439098BE9DDC26947671BACA71418BE64A722F69E5101",
        ROOT[] = "D8885A2DCC1F17A5B3709ED5348404BF0C8489BC218EAFC3E14C9352B44E21A2";
    char err[CRYPT_ERR];
    CertInfo k[8] = {0};
    Der root;
    Cert c;
    Buf der = {0};
    const char *at = ca;
    CHECK(pem_next(&at, ca + strlen(ca), "CERTIFICATE", &der) && cert_parse((u8 *)der.p, der.n, &c));
    root = c.whole;
    CHECK(smime_store_add(root, NULL, 0, err) && files_of(ROOT) >= 1); // as if it had come along: not shown
    CHECK(smime_certs(k, 8) == 2);
    CHECK(str_eq(k[0].name, "Eka") && str_eq(k[0].email, "eka@x.ge") && str_eq(k[0].issuer, "Test Root") && str_eq(k[0].fingerprint, EKA) && k[0].secret && !k[0].expired);
    CHECK(str_eq(k[1].name, "Lia") && str_eq(k[1].fingerprint, LIA) && k[1].secret && k[1].from == 1798061984 && k[1].until > k[1].from);
    CertInfo one = {0};
    CHECK(smime_certs(&one, 1) == 2 && str_eq(one.name, "Eka") && smime_certs(NULL, 0) == 2);

    // A private key goes only when the person has agreed
    CHECK(!smime_delete(LIA, false) && files_of(LIA) == 3 && opens(oaep_gcm, true, SIG_NONE, part, NULL));
    CHECK(!smime_delete("", true) && !smime_delete(NULL, true) && !smime_delete("../../../etc/passwd", true) && !smime_delete(ROOT + 1, true));
    char other[65];
    snprintf(other, sizeof other, "%s", LIA);
    other[0] = '9';
    CHECK(!smime_delete(other, true) && smime_certs(k, 8) == 2); // no such certificate
    int before = n_secrets;
    CHECK(smime_delete(LIA, true) && !files_of(LIA) && n_secrets < before && !secret_get("smime-8F569B8D4DEF4DC38FBBCC5723A31F9C12BCB378441C0569D877AF724FCB5109", "key"));
    CHECK(!smime_has("lia@x.ge", true) && !smime_has("lia@x.ge", false) && smime_certs(k, 8) == 1 && str_eq(k[0].name, "Eka"));
    CHECK(opens(oaep_gcm, false, SIG_NONE, "", "a certificate you do not have")); // this is what the question is about
    CHECK(!smime_delete(LIA, true));

    // With the keyring shut the key goes all the same: what is left there opens nothing
    locked = true;
    CHECK(smime_delete(EKA, true) && !files_of(EKA) && !smime_certs(k, 8));
    locked = false;
    // Somebody else's: no question, and it comes back with the next signed letter
    CHECK(opens(signed_, false, SIG_GOOD, part, NULL) && smime_certs(k, 8) == 1 && !k[0].secret && str_eq(k[0].fingerprint, EKA));
    CHECK(smime_delete(EKA, false) && !smime_certs(k, 8));
    // The way back is the file
    CHECK(smime_import(lia, sizeof lia, "pw", err) && opens(oaep_gcm, true, SIG_NONE, part, NULL));
    buf_free(&der);
}
static void too_short(void) { // 2047 bits are not 2048, also where the person has brought the certificate in himself
    char err[CRYPT_ERR];
    Buf b = {0};
    CHECK(smime_import((const u8 *)short_crt, strlen(short_crt), "", err));
    CHECK(!smime_has("short@x.ge", false) && !smime_encrypt("x", 1, (const char *const[]){"short@x.ge", NULL}, &b, err) && !b.n && strstr(err, "short@x.ge"));
    CHECK(opens(short_, false, SIG_UNTRUSTED, part, "too short"));
    CertInfo k[8];
    for (int n = smime_certs(k, 8); n--;) if (str_eq(k[n].email, "short@x.ge")) CHECK(smime_delete(k[n].fingerprint, true)); // the others count what is there
    buf_free(&b);
}
int main(void) {
    char dir[] = "/tmp/fosta-smime-XXXXXX", root[100];
    if (!mkdtemp(dir)) return 2;
    snprintf(root, sizeof root, "%s/ca.crt", dir);
    write_file(root, ca, strlen(ca), 0600);
    setenv("HOME", dir, 1);
    setenv("XDG_DATA_HOME", dir, 1);
    setenv("XDG_CONFIG_HOME", dir, 1);
    setenv("SSL_CERT_FILE", root, 1);
    encodings();
    from_others();
    our_own();
    too_short();
    StoredCerts s = {0};
    PrivKey k;
    smime_store_load(&s);
    const StoredCert *me = smime_store_find(&s, "lia@x.ge", true, true);
    CHECK(me && smime_store_unlock(me, &k));
    if (me) padding(&k, &me->c);
    smime_store_free(&s);
    listed();
    char cmd[100];
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", dir);
    if (system(cmd)) bad++;
    printf(bad ? "%d checks failed\n" : "smime: all good\n", bad);
    return bad > 0;
}
