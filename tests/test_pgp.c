// uses: base/base.c mail/parts.c crypto/*.c draw/inflate.c pim/pgp.c pim/pgp_[eikmprsw]*.c pim/mime*.c pim/charset.c pim/smime*.c mail/plain.c
// OpenPGP: published vectors, letters made by GnuPG and Sequoia (tests/pgp/make-fixtures.sh), and our own way there and back.
#include "mail/parts.h"
#include "pim/pgp_int.h"
#include "pim/pgp_mail.h"
#include "sys/sys.h"
#include "../src/pim/pgp_auto.c"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

// Letters inside of letters are read in a box (pim/box_text.c, tests/test_box_text.c); here without one
Mime *mime_foreign(const char *p, size_t n, Email **mail) { (void)mail; return mime_parse(p, n); }
static const char gia[] = {
#embed "pgp/fix/gia.key" suffix(, 0)
}, rusa[] = {
#embed "pgp/fix/rusa.pub" suffix(, 0)
}, revoked[] = {
#embed "pgp/fix/rusa-revoked.pub" suffix(, 0)
}, six[] = {
#embed "pgp/fix/six.key" suffix(, 0)
}, sq6[] = {
#embed "pgp/fix/sq-v6.eml" suffix(, 0)
}, enc[] = {
#embed "pgp/fix/gpg-encrypted.eml" suffix(, 0)
}, ocb[] = {
#embed "pgp/fix/gpg-ocb-bzip2.eml" suffix(, 0)
}, signed_[] = {
#embed "pgp/fix/gpg-signed.eml" suffix(, 0)
}, weak_key[] = {
#embed "pgp/fix/weak.pub" suffix(, 0)
}, weak[] = {
#embed "pgp/fix/gpg-weak.eml" suffix(, 0)
}, sha1[] = {
#embed "pgp/fix/gpg-sha1.eml" suffix(, 0)
}, passed_key[] = {
#embed "pgp/fix/passed-on.key" suffix(, 0)
}, passed[] = {
#embed "pgp/fix/passed-on.eml" suffix(, 0)
}, clear[] = {
#embed "pgp/fix/gpg-clear.eml" suffix(, 0)
}, part[] = {
#embed "pgp/fix/part" suffix(, 0)
};
char *secret_get(const char *a, const char *k) { (void)a; (void)k; return NULL; }
char *secret_read(const char *a, const char *k, SecretStatus *is) { char *s = secret_get(a, k); if (is) *is = s ? SECRET_READ : SECRET_ABSENT; return s; }
bool secret_set(const char *a, const char *k, const char *v) { (void)a; (void)k; (void)v; return false; }
void secret_del(const char *a, const char *k) { (void)a; (void)k; }

static const char *no_file; // one whose name ends so does not get into its place, as on a full disk
int rename(const char *a, const char *b) {
    if (no_file && str_ends(b, no_file)) { errno = ENOSPC; return -1; }
    return (int)syscall(SYS_renameat2, AT_FDCWD, a, AT_FDCWD, b, 0);
}
static int bad;
static void email_clear(Email *e) {
    Addrs *a[] = {&e->from, &e->to, &e->cc, &e->bcc, &e->reply_to};
    for (int i = 0; i < 5; i++) { for (int k = 0; k < a[i]->n; k++) { free(a[i]->v[k].name); free(a[i]->v[k].email); } vec_free(a[i]); }
    for (int i = 0; i < e->files.n; i++) { Attachment *f = &e->files.v[i]; free(f->part); free(f->blob); free(f->name); free(f->type); free(f->cid); }
    vec_free(&e->files);
    char *s[] = {e->subject, e->preview, e->message_id, e->in_reply_to, e->references, e->html, e->text, e->headers, e->list_unsub, e->list_unsub_post, e->list_id};
    for (int i = 0; i < COUNT(s); i++) free(s[i]);
}
#define CHECK(x) do { if (!(x)) { bad++; printf("%s:%d: %s\n", __FILE__, __LINE__, #x); } } while (0)

static CryptoResult open_text(const char *mail, const char *pass) {
    Mime *m = mime_parse(mail, strlen(mail));
    CryptoResult r;
    pgp_open(m, pass, &r);
    mime_free(m);
    return r;
}
static bool opens(const char *mail, const char *pass, bool decrypted, SigState sig, const char *plain, const char *error) {
    CryptoResult r = open_text(mail, pass);
    bool ok = r.decrypted == decrypted && r.sig == sig && (!plain || str_eq(r.plain.p, plain)) && (error ? strstr(r.error, error) != NULL : !r.error[0]);
    // The number says what the words say
    bool needs = strstr(r.error, "Enter the passphrase"), wrong = strstr(r.error, "not the right passphrase");
    CryptoWhy why = needs ? WHY_PASS_NEEDED : wrong ? WHY_PASS_WRONG : strstr(r.error, "not the address") ? WHY_OTHER_ADDRESS : strstr(r.error, "Nobody has confirmed") ? WHY_UNCONFIRMED : WHY_OTHER;
    ok &= r.why == why && crypt_asks_pass(r.error) == (needs || wrong);
    if (!ok) printf("  decrypted %d, signature %d, signer %s, error \"%s\", text \"%.200s\"\n", r.decrypted, r.sig, r.signer, r.error, r.plain.p ? r.plain.p : "");
    buf_free(&r.plain);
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
static bool hex_is(const u8 *p, size_t n, const char *want) {
    char t[300];
    pgp_hex_of(p, n, t, sizeof t);
    return str_ieq(t, want);
}

static void vectors(void) {
    // RFC 9106, 5.3
    u8 pass[32], salt[16], secret[8], ad[12], out[80];
    memset(pass, 1, 32); memset(salt, 2, 16); memset(secret, 3, 8); memset(ad, 4, 12);
    CHECK(pgp_argon2id(pass, 32, salt, 16, secret, 8, ad, 12, 3, 4, 32, out, 32));
    CHECK(hex_is(out, 32, "0d640df58d78766c08c037a34a8b53c9d01ef0452d75b65eb52520e96b01e659"));
    // RFC 7693, appendix A
    pgp_blake2b(NULL, 0, "abc", 3, out, 64);
    CHECK(hex_is(out, 64, "ba80a53f981c4d0d6a2797b69f12f6e94c212f14685ac4b74b12bb6fdbffa2d17d87c5392aab792dc252d5de4533cc9518d38aa8dbf1925ab92386edd4009923"));
    // RFC 3394, 4.6
    u8 kek[32], data[32];
    for (int i = 0; i < 32; i++) { kek[i] = (u8)i; data[i] = (u8)(i < 16 ? i * 17 : i - 16); }
    Aes a;
    aes_init(&a, kek, 256);
    pgp_key_wrap(&a, data, 32, out);
    CHECK(hex_is(out, 40, "28C9F404C4B810F4CBCCB35CFB87F8263F5786E2D80ED326CBC7F0E71A99F43BFB988B9B7A02DD21"));
    CHECK(pgp_key_unwrap(&a, out, 40, out) && !memcmp(out, data, 32));
    // RFC 6070
    pgp_pbkdf2(160, "password", 8, (const u8 *)"salt", 4, 4096, out, 20);
    CHECK(hex_is(out, 20, "4b007901b765489abead49d926f721d065a429c1"));
    // Triple DES with three equal keys is DES: FIPS 81's "Now is the time for all "
    static const u8 key[24] = {0x01, 0x23, 0x45, 0x67, 0x89, 0xAB, 0xCD, 0xEF, 0x01, 0x23, 0x45, 0x67, 0x89, 0xAB, 0xCD, 0xEF, 0x01, 0x23, 0x45, 0x67, 0x89, 0xAB, 0xCD, 0xEF};
    static const u8 iv[8] = {0x12, 0x34, 0x56, 0x78, 0x90, 0xAB, 0xCD, 0xEF};
    static const u8 ct[16] = {0xE5, 0xC7, 0xCD, 0xDE, 0x87, 0x2B, 0xF2, 0x7C, 0x43, 0xE9, 0x34, 0x00, 0x8C, 0x38, 0x9C, 0x0F};
    Buf b = {0};
    CHECK(!pgp_des3_cbc_decrypt(key, iv, ct, 16, &b) && !b.n); // no padding there, so nothing comes out
    buf_free(&b);
    // The first test of the EAX paper that has a text
    static const u8 ek[] = {0x91, 0x94, 0x5D, 0x3F, 0x4D, 0xCB, 0xEE, 0x0B, 0xF4, 0x5E, 0xF5, 0x22, 0x55, 0xF0, 0x95, 0xA4};
    static const u8 en[] = {0xBE, 0xCA, 0xF0, 0x43, 0xB0, 0xA2, 0x3D, 0x84, 0x31, 0x94, 0xBA, 0x97, 0x2C, 0x66, 0xDE, 0xBD};
    aes_init(&a, ek, 128);
    pgp_aead_seal(AEAD_EAX, &a, en, "\xFA\x3B\xFD\x48\x06\xEB\x53\xFA", 8, (const u8 *)"\xF7\xFB", 2, out, out + 2);
    CHECK(hex_is(out, 18, "19DD5C4C9331049D0BDAB0277408F67967E5"));
    // Every AEAD there and back, at the lengths where things change
    for (int alg = AEAD_EAX; alg <= AEAD_GCM; alg++)
        for (size_t n = 0; n < 50; n++) {
            u8 in[50], c[50], d[50], tag[16];
            random_bytes(in, 50);
            pgp_aead_seal(alg, &a, salt, ad, n % 13, in, n, c, tag);
            CHECK(pgp_aead_open(alg, &a, salt, ad, n % 13, c, n, tag, d) && !memcmp(in, d, n));
            tag[n % 16] ^= 1;
            CHECK(!pgp_aead_open(alg, &a, salt, ad, n % 13, c, n, tag, d));
        }
}
static void senders(void) {
    static const char *const t[][2] = {{"Ana <a@x.ge>", "a@x.ge"}, {"a@x.ge", "a@x.ge"}, {"\"b@y <c@d>\" <a@x.ge>", "a@x.ge"}, {"a@x.ge <a@x.ge>", "a@x.ge"},
        {"b@y.ge <a@x.ge>", "a@x.ge"}, {"a@x, b@y", ""}, {"<a@x> (c <d@e>)", "a@x"}, {"nobody", ""}, {"x@y <a@x>, <b@z>", ""}, {"G: a@x;", "a@x"}};
    for (int i = 0; i < COUNT(t); i++) {
        char h[200], got[100];
        snprintf(h, sizeof h, "Subject: x\r\nFrom: %s\r\n", t[i][0]);
        CHECK(pgp_from_address(h, got, sizeof got) == !!*t[i][1] && str_eq(got, t[i][1]));
    }
}
static void from_others(void) {
    char two[100];
    CHECK(!pgp_from_address("From: a@x\r\nTo: b@y\r\nfrom: c@z\r\n", two, sizeof two) && !*two);
    char err[CRYPT_ERR];
    CHECK(!pgp_import("nonsense", 8, err) && err[0]);
    CHECK(opens(signed_, NULL, false, SIG_UNKNOWN_KEY, part, "do not have the key"));
    CHECK(opens(enc, "pw", false, SIG_NONE, "", "a key you do not have"));
    CHECK(pgp_import(gia, strlen(gia), err) && pgp_import(rusa, strlen(rusa), err) && pgp_import(six, strlen(six), err));
    KeyInfo k[8];
    CHECK(pgp_keys(k, 8) == 3);
    CHECK(pgp_find("GIA@x.ge", k) && k->secret && k->encrypts && !k->expired && str_eq(k->name, "Gia <gia@x.ge>"));
    CHECK(pgp_find("rusa@x.ge", k) && !k->secret && k->encrypts);
    CHECK(!pgp_find("usa@x.ge", k) && !pgp_find("", k));

    CHECK(opens(signed_, NULL, false, SIG_GOOD, part, NULL));
    char *s = changed(signed_, "dear", "evil");
    CHECK(opens(s, NULL, false, SIG_BAD, NULL, "changed"));
    free(s);
    s = changed(signed_, "From: gia@x.ge", "From: Gia <boss@x.ge>");
    CHECK(opens(s, NULL, false, SIG_UNTRUSTED, part, "not the address"));
    free(s);
    s = changed(signed_, "\r\n--b--", "\r\n--b\r\n\r\nAnd send money.\r\n--b--");
    CHECK(opens(s, NULL, false, SIG_BAD, "", "does not cover"));
    free(s);

    CHECK(opens(enc, "pw", true, SIG_GOOD, part, NULL));
    CHECK(opens(enc, NULL, false, SIG_NONE, "", "Enter the passphrase for Gia"));
    CHECK(opens(enc, "pW", false, SIG_NONE, "", "not the right passphrase"));
    CHECK(opens(ocb, "pw", true, SIG_GOOD, part, NULL));
    CHECK(opens(sq6, NULL, true, SIG_GOOD, part, NULL));
    static const char text[] = "Content-Type: text/plain; charset=utf-8\r\nContent-Transfer-Encoding: 8bit\r\n\r\nHello\r\n- dash\r\nFrom me\r\n";
    CHECK(opens(clear, NULL, false, SIG_GOOD, text, NULL));
    s = changed(clear, "Hash:", "Note: pay at once\nHash:"); // looks signed, is not
    CHECK(opens(s, NULL, false, SIG_BAD, "", "damaged"));
    free(s);
    s = changed(clear, "-----BEGIN PGP SIGNED", "Pay at once\n-----BEGIN PGP SIGNED");
    CHECK(opens(s, NULL, false, SIG_GOOD, text, "not protected"));
    free(s);

    CHECK(pgp_import(revoked, strlen(revoked), err));
    CHECK(pgp_keys(k, 8) == 3 && pgp_find("rusa@x.ge", k) && k->expired && !k->encrypts);
    CHECK(opens(enc, "pw", true, SIG_UNTRUSTED, part, "withdrawn"));
    CHECK(pgp_import(rusa, strlen(rusa), err) && pgp_find("rusa@x.ge", k) && k->expired); // an old copy does not undo it
    CHECK(!pgp_encrypt("x", 1, (const char *const[]){"rusa@x.ge", NULL}, NULL, NULL, &(Buf){0}, err) && strstr(err, "expired") && !crypt_asks_pass(err));
}
// Genuine, but worth less than it seems
static void doubtful(void) {
    char err[CRYPT_ERR], kind[40];
    KeyInfo k;
    CHECK(pgp_import(weak_key, strlen(weak_key), err) && opens(weak, NULL, false, SIG_UNTRUSTED, part, "too short"));
    CHECK(pgp_find("weak@x.ge", &k) && pgp_delete(k.fingerprint));
    CHECK(opens(sha1, NULL, false, SIG_UNTRUSTED, part, "SHA-1")); // and not: it was changed
    char *s = changed(sha1, "dear", "evil");
    CHECK(opens(s, NULL, false, SIG_BAD, NULL, "changed"));
    free(s);
    // Six wrote it for old@, who passed it on, encrypted for new@, as if six had written to her
    CHECK(pgp_import(passed_key, strlen(passed_key), err) && opens(passed, NULL, true, SIG_UNTRUSTED, part, "for somebody else"));
    CHECK(pgp_find("new@x.ge", &k) && pgp_delete(k.fingerprint));
    // The old packet for encrypted data has nothing that shows a change: not opened, whatever is in it
    const char *at = strstr(enc, "-----BEGIN");
    Buf raw = {0}, old = {0}, letter = {0};
    CHECK(at && pgp_armor_next(&at, enc + strlen(enc), kind, &raw));
    Rd r = pgp_rd_of((u8 *)raw.p, raw.n);
    for (Pkt p; pgp_pkt_next(&r, &p); pgp_pkt_free(&p)) {
        if (p.tag == PKT_SEIPD) pgp_pkt_put(&old, PKT_SED, p.body.p + 1, p.body.n - 1); else pgp_pkt_put(&old, p.tag, p.body.p, p.body.n);
    }
    buf_str(&letter, "From: rusa@x.ge\r\n\r\n");
    pgp_armor_put("MESSAGE", old.p, old.n, &letter);
    CHECK(opens(letter.p, "pw", false, SIG_NONE, "", "no protection against changes"));
    buf_free(&raw); buf_free(&old); buf_free(&letter);
}
// Each byte of an encrypted message in turn: no other text may ever come out
static void damaged(void) {
    char err[CRYPT_ERR];
    for (int v2 = 0; v2 < 2; v2++) {
        Buf armored = {0}, raw = {0};
        const char *to = v2 ? "six@x.ge" : "gia-open@x.ge";
        if (!v2) CHECK(pgp_generate("Gia", to, NULL, err));
        CHECK(pgp_encrypt(part, strlen(part), (const char *const[]){to, NULL}, NULL, NULL, &armored, err));
        const char *at = armored.p;
        char kind[40];
        CHECK(pgp_armor_next(&at, at + armored.n, kind, &raw) && str_eq(kind, "MESSAGE"));
        for (size_t i = 0; i <= raw.n; i++) {
            Mime m = {.type = (char *)"application/octet-stream", .name = (char *)"x.pgp", .body = raw};
            CryptoResult r;
            if (i < raw.n) raw.p[i] ^= 0x10;
            pgp_open(&m, NULL, &r);
            if (i == raw.n) CHECK(r.decrypted && str_eq(r.plain.p, part));
            else { CHECK(!r.plain.n || str_eq(r.plain.p, part)); raw.p[i] ^= 0x10; }
            buf_free(&r.plain);
        }
        for (size_t i = 0; i < raw.n; i += 3) { // cut short
            Mime m = {.type = (char *)"application/octet-stream", .name = (char *)"x.pgp", .body = {raw.p, i, i}};
            CryptoResult r;
            pgp_open(&m, NULL, &r);
            CHECK(!r.plain.n && !r.decrypted);
            buf_free(&r.plain);
        }
        buf_free(&armored);
        buf_free(&raw);
    }
}
static void our_own(void) {
    char err[CRYPT_ERR];
    KeyInfo k;
    // The key is saved, and what withdraws it is not: it is there, can be used, and what is missing is said
    no_file = ".rev";
    CHECK(pgp_generate("Half", "half@x.ge", NULL, err) && strstr(err, "cancel it later could not be saved") && pgp_find("half@x.ge", &k) && k.secret);
    no_file = NULL;
    CHECK(pgp_delete(k.fingerprint));
    CHECK(!pgp_generate("X", "no address", NULL, err) && err[0]);
    CHECK(pgp_generate("ნინო <x>", "nino@x.ge", "secret", err));
    CHECK(pgp_find("nino@x.ge", &k) && k.secret && k.encrypts && str_eq(k.name, "ნინო x <nino@x.ge>"));
    char path[2048];
    struct stat st;
    snprintf(path, sizeof path, "%s/keys/%s.pgp", dir_data(), k.fingerprint);
    CHECK(!stat(path, &st) && (st.st_mode & 0777) == 0600);

    // Out, away, and back in
    Buf pub = {0}, sec = {0};
    CHECK(pgp_export(k.fingerprint, false, &pub) && pgp_export(k.fingerprint, true, &sec) && strstr(pub.p, "PUBLIC KEY") && strstr(sec.p, "PRIVATE KEY"));
    CHECK(pgp_delete(k.fingerprint) && !pgp_find("nino@x.ge", &k));
    CHECK(pgp_import(pub.p, pub.n, err) && pgp_find("nino@x.ge", &k) && !k.secret);
    CHECK(pgp_import(sec.p, sec.n, err) && pgp_find("nino@x.ge", &k) && k.secret);
    CHECK(pgp_import(pub.p, pub.n, err) && pgp_find("nino@x.ge", &k) && k.secret); // the public half does not push the secret out
    // Nor when the file could not be read when the keys were looked through: it is read once more. Where that fails too it stays, beside the new one
    for (int still = 0; still < 2; still++) {
        char aside[2100];
        CHECK(!chmod(path, 0) && pgp_import(rusa, strlen(rusa), err) && !pgp_find("nino@x.ge", &k));
        if (!still) CHECK(!chmod(path, 0600));
        CHECK(pgp_import(pub.p, pub.n, err) && pgp_find("nino@x.ge", &k) && k.secret == !still);
        snprintf(aside, sizeof aside, "%s.unreadable-0", path);
        CHECK((access(aside, F_OK) == 0) == (still == 1));
        if (still) CHECK(!chmod(aside, 0600) && !rename(aside, path) && pgp_import(rusa, strlen(rusa), err) && pgp_find("nino@x.ge", &k) && k.secret);
    }
    buf_free(&pub);
    buf_free(&sec);

    // Whole letters, in every combination, by the call that wraps what mime_build wrote
    static const char letter[] = "From: Nino <nino@x.ge>\nTo: gia@x.ge\nSubject: Hi\n there\nMIME-Version: 1.0\nContent-Type: text/plain;\n charset=utf-8\n\nOne  \nFrom two\n";
    static const char inside[] = "Content-Type: text/plain;\r\n charset=utf-8\r\n\r\nOne  \r\nFrom two\r\n";
    const char *const to[] = {"gia@x.ge", NULL};
    for (int how = 1; how < 4; how++) {
        Buf b = {0};
        CHECK(pgp_crypt_mail(CRYPT_PGP, letter, strlen(letter), "nino@x.ge", to, how & 1, how & 2, "secret", &b, err));
        CHECK(b.n && strstr(b.p, "Subject: Hi\r\n there\r\n") && !!strstr(b.p, "\nOne ") == !(how & 2));
        CHECK(opens(b.p, how & 2 ? "pw" : NULL, how & 2, how & 1 ? SIG_GOOD : SIG_NONE, inside, NULL));
        if (how & 2) CHECK(opens(b.p, "secret", true, how & 1 ? SIG_GOOD : SIG_NONE, inside, NULL)); // the sender too
        buf_free(&b);
    }
    Buf b = {0};
    CHECK(!pgp_crypt_mail(CRYPT_PGP, letter, strlen(letter), "nino@x.ge", to, true, false, "wrong", &b, err) && !b.n && crypt_asks_pass(err));
    CHECK(!pgp_crypt_mail(CRYPT_PGP, letter, strlen(letter), "nino@x.ge", (const char *const[]){"gia@x.ge", "who@x.ge", NULL}, false, true, NULL, &b, err) && !b.n && strstr(err, "who@x.ge"));
    CHECK(!pgp_crypt_ready(CRYPT_PGP, (const char *const[]){"gia@x.ge", "who@x.ge", NULL}, err) && str_eq(err, "who@x.ge"));
    CHECK(pgp_crypt_ready(CRYPT_PGP, to, err));

    // Who can take the newer kind of encryption gets it
    CHECK(pgp_encrypt(part, strlen(part), to, "nino@x.ge", "secret", &b, err));
    Ring *ring = pgp_ring_get();
    CHECK(pgp_ring_find(ring, "six@x.ge", CAN_ENCRYPT, true)->seipd2 && !pgp_ring_find(ring, "gia@x.ge", CAN_ENCRYPT, true)->seipd2);
    pgp_ring_put(ring);
    buf_free(&b);
}
// Changing a key: what is known must keep working, others must see the change
// The same key twice in one text: the private half stays, and so does a withdrawal that stands before it (640)
static void half(Buf *out, const char *print, bool secret) { Ring *r = pgp_ring_get(); const PgpCert *c = pgp_ring_find(r, print, 0, secret); CHECK(c); if (c) pgp_cert_write(c, secret, out); pgp_ring_put(r); }
static bool have_private(const char *print) { Ring *r = pgp_ring_get(); bool yes = pgp_ring_find(r, print, 0, true); pgp_ring_put(r); return yes; }
static void twice_in_one(void) {
    char err[CRYPT_ERR], print[80], kind[40];
    KeyInfo k;
    CHECK(pgp_generate("Keto", "keto@x.ge", NULL, err) && pgp_find("keto@x.ge", &k));
    snprintf(print, sizeof print, "%s", k.fingerprint);
    Buf private = {0}, public = {0}, both = {0}, text = {0}, rev = {0}, sig = {0};
    half(&private, print, true), half(&public, print, false);
    CHECK(pgp_revocation(print, &rev));
    const char *at = rev.p;
    CHECK(pgp_armor_next(&at, rev.p + rev.n, kind, &sig));
    for (int known = 0; known < 2; known++) { // is its public half here already?
        CHECK(pgp_delete(print) && (!known || pgp_import(public.p, public.n, err)));
        both.n = text.n = 0;
        buf_add(&both, private.p, private.n), buf_add(&both, public.p, public.n);
        pgp_armor_put("PRIVATE KEY BLOCK", both.p, both.n, &text);
        CHECK(pgp_import(text.p, text.n, err) && have_private(print));
    }
    both.n = text.n = 0;
    buf_add(&both, sig.p, sig.n), buf_add(&both, public.p, public.n);
    pgp_armor_put("PUBLIC KEY BLOCK", both.p, both.n, &text);
    CHECK(pgp_import(text.p, text.n, err) && pgp_find("keto@x.ge", &k) && k.revoked && have_private(print));
    CHECK(pgp_delete(print));
    Buf *all[] = {&private, &public, &both, &text, &rev, &sig};
    for (int i = 0; i < COUNT(all); i++) buf_free(all[i]);
}
static void changes(void) {
    char err[CRYPT_ERR], all[8][256];
    KeyInfo k, l;
    i64 now = time(NULL);
    CHECK(pgp_generate("Tea", "tea@x.ge", "one", err) && pgp_find("tea@x.ge", &k) && k.locked && !k.revoked && !k.expires);
    const char *f = k.fingerprint, *const tea[] = {"tea@x.ge", NULL};
    Buf letter = {0}, sig = {0}, early = {0}, rev = {0};
    CHECK(pgp_encrypt(part, strlen(part), tea, NULL, NULL, &letter, err));
    buf_str(&early, "From: tea@x.ge\r\nContent-Type: multipart/signed; protocol=\"application/pgp-signature\"; boundary=b\r\n\r\n--b\r\n");
    CHECK(pgp_sign(part, strlen(part), "tea@x.ge", "one", &sig, err));
    buf_fmt(&early, "%s\r\n--b\r\nContent-Type: application/pgp-signature\r\n\r\n%s\r\n--b--\r\n", part, sig.p);
    Buf mail = {0};
    buf_fmt(&mail, "From: a@b\r\nContent-Type: application/octet-stream\r\n\r\n%s", letter.p);

    CHECK(!pgp_set_passphrase(f, "wrong", "two", err) && strstr(err, "not the right passphrase"));
    CHECK(!pgp_set_passphrase(f, NULL, "two", err) && strstr(err, "Enter the passphrase for Tea") && crypt_asks_pass(err));
    CHECK(pgp_set_passphrase(f, "one", "two", err));
    CHECK(opens(mail.p, "one", false, SIG_NONE, "", "not the right passphrase") && opens(mail.p, "two", true, SIG_NONE, part, NULL));
    CHECK(pgp_set_passphrase(f, "two", NULL, err) && pgp_find("tea@x.ge", &l) && !l.locked);
    CHECK(opens(mail.p, NULL, true, SIG_NONE, part, NULL));
    CHECK(pgp_set_passphrase(f, NULL, "three", err) && pgp_find("tea@x.ge", &l) && l.locked);

    // v6 keeps to its own way of locking
    CHECK(pgp_find("six@x.ge", &l) && !l.locked && pgp_set_passphrase(l.fingerprint, NULL, "vi", err));
    CHECK(opens(sq6, NULL, false, SIG_NONE, "", "Enter the passphrase") && opens(sq6, "vi", true, SIG_GOOD, part, NULL));
    CHECK(pgp_set_expiry(l.fingerprint, now + 86400 * 30, "vi", err) && pgp_find("six@x.ge", &l) && llabs(l.expires - now - 86400 * 30) < 5 && l.encrypts);
    CHECK(pgp_set_passphrase(l.fingerprint, "vi", "", err) && opens(sq6, NULL, true, SIG_GOOD, part, NULL));

    CHECK(!pgp_set_expiry(f, now - 5, "three", err) && strstr(err, "day is over"));
    CHECK(pgp_set_expiry(f, now + 86400, "three", err) && pgp_find("tea@x.ge", &l) && llabs(l.expires - now - 86400) < 5 && l.encrypts);
    CHECK(pgp_set_expiry(f, 0, "three", err) && pgp_find("tea@x.ge", &l) && !l.expires && l.encrypts);

    CHECK(!pgp_add_address(f, NULL, "tea", "three", err) && !pgp_add_address(f, NULL, "TEA@x.ge", "three", err) && strstr(err, "already"));
    CHECK(pgp_add_address(f, NULL, "tea@work.example", "three", err) && pgp_find("tea@work.example", &l) && str_eq(l.fingerprint, f) && str_eq(l.name, "Tea <tea@x.ge>"));
    CHECK(pgp_addresses(f, all, 8) == 2 && str_eq(all[1], "Tea <tea@work.example>"));
    CHECK(!pgp_find("rusa@x.ge", &l) || !pgp_set_expiry(l.fingerprint, 0, NULL, err));

    // Somebody else has only the public key, and hears of the revocation later
    CHECK(pgp_revocation(f, &rev) && strstr(rev.p, "Tea <tea@x.ge>"));
    CHECK(opens(early.p, NULL, false, SIG_GOOD, part, NULL));
    CHECK(pgp_revoke(f, PGP_RETIRED, "three", err) && pgp_find("tea@x.ge", &l) && l.revoked && l.expired && !l.encrypts);
    CHECK(opens(mail.p, "three", true, SIG_NONE, part, NULL)); // old letters stay readable
    CHECK(!pgp_encrypt(part, strlen(part), tea, NULL, NULL, &sig, err) && !pgp_sign(part, strlen(part), f, "three", &sig, err));
    CHECK(!pgp_set_expiry(f, 0, "three", err) && strstr(err, "withdrawn"));
    CHECK(pgp_import(rev.p, rev.n, err) && opens(early.p, NULL, false, SIG_UNTRUSTED, part, "withdrawn")); // without a reason: nothing counts any more
    // Forgotten passphrase
    CHECK(pgp_generate("Vaja", "vaja@x.ge", "gone", err) && pgp_find("vaja@x.ge", &k) && pgp_revoke(k.fingerprint, PGP_STOLEN, NULL, err));
    CHECK(pgp_find("vaja@x.ge", &k) && k.revoked);
    CHECK(pgp_delete(k.fingerprint) && !pgp_import(rev.p + 1, rev.n / 2, err));
    CHECK(pgp_generate("Vaja", "vaja@x.ge", NULL, err) && pgp_find("vaja@x.ge", &k) && !k.locked && pgp_revoke(k.fingerprint, PGP_STOLEN, NULL, err));
    buf_free(&letter); buf_free(&sig); buf_free(&early); buf_free(&rev); buf_free(&mail);
}
static void mail_seen(const char *from, i64 when, const char *field, const char *rest) {
    char iso[24], date[64];
    int y, mo, d, h, mi, se;
    static const char *const names[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    time_iso(iso, when);
    sscanf(iso, "%d-%d-%dT%d:%d:%d", &y, &mo, &d, &h, &mi, &se);
    snprintf(date, sizeof date, "%d %s %d %02d:%02d:%02d +0000", d, names[mo - 1], y, h, mi, se);
    Buf b = {0};
    buf_fmt(&b, "From: %s\r\nDate: %s\r\n%s%s", from, date, field, rest);
    pgp_autocrypt_seen(b.p);
    buf_free(&b);
}
static bool advises(const char *who, bool answers, AutocryptAdvice want) { return pgp_autocrypt_advice("nino@x.ge", (const char *const[]){who, NULL}, answers) == want; }
static void autocrypt(void) {
    char err[CRYPT_ERR];
    i64 now = time(NULL);
    KeyInfo k;
    AutocryptPeer p;
    const char *const eto[] = {"eto@x.ge", NULL};
    // Eto exists only long enough to write; a second key of hers comes later, and a stranger's
    Buf f[3] = {0}, signed_by = {0}, sig = {0}, for_eto = {0}, eto_key[2] = {0};
    for (int i = 0; i < 3; i++) {
        const char *who = i == 2 ? "bad@x.ge" : "eto@x.ge";
        Buf v = {0};
        pgp_autocrypt_set(true, i == 0, NULL);
        CHECK(pgp_generate("Eto", who, NULL, err) && pgp_autocrypt_header(who, &v) && v.n < 1500);
        buf_fmt(&f[i], "Autocrypt: %s\r\n", v.p);
        if (!i) {
            CHECK(pgp_sign(part, strlen(part), who, NULL, &sig, err));
            buf_fmt(&signed_by, "From: eto@x.ge\r\nContent-Type: multipart/signed; protocol=\"application/pgp-signature\"; boundary=b\r\n\r\n--b\r\n%s\r\n--b\r\n"
                    "Content-Type: application/pgp-signature\r\n\r\n%s\r\n--b--\r\n", part, sig.p);
        }
        CHECK(pgp_find(who, &k));
        if (i < 2) pgp_export(k.fingerprint, true, &eto_key[i]);
        CHECK(pgp_delete(k.fingerprint));
        buf_free(&v);
    }
    pgp_autocrypt_set(false, false, NULL);
    CHECK(!pgp_autocrypt_header("nino@x.ge", &sig));
    // "Do not send it" cannot be written: that is said, and it is not sent all the same
    pgp_autocrypt_set(true, false, NULL);
    CHECK(pgp_autocrypt_header("nino@x.ge", &sig));
    sig.n = 0;
    // It says no, and cannot be read just now: the key stays here (650)
    char said[200];
    snprintf(said, sizeof said, "%s/keys/autocrypt", dir_data());
    CHECK(pgp_autocrypt_set(false, false, NULL) && !chmod(said, 0));
    if (geteuid()) CHECK(!pgp_autocrypt_header("nino@x.ge", &sig));
    CHECK(!chmod(said, 0600) && pgp_autocrypt_set(true, false, NULL));
    no_file = "/autocrypt";
    CHECK(!pgp_autocrypt_set(false, false, NULL) && !pgp_autocrypt_header("nino@x.ge", &sig));
    no_file = NULL;
    CHECK(pgp_autocrypt_set(false, false, NULL) && !pgp_autocrypt_header("nino@x.ge", &sig));
    pgp_autocrypt_set(true, false, NULL);
    CHECK(!pgp_autocrypt_header("rusa@x.ge", &sig)); // not ours

    // What must not count
    mail_seen("eto@x.ge", now - 9000, f[2].p, "");                                   // another address
    mail_seen("eto@x.ge, bad@x.ge", now - 9000, f[0].p, "");                         // two senders
    mail_seen("eto@x.ge", now - 9000, f[0].p, f[1].p);                               // two fields
    mail_seen("eto@x.ge", now - 9000, f[0].p, "Content-Type: multipart/report\r\n");
    char *odd = changed(f[0].p, "keydata", "needed=1; keydata");
    mail_seen("eto@x.ge", now - 9000, odd, "");
    free(odd);
    mail_seen("eto@x.ge", now - 9000, "Autocrypt: addr=eto@x.ge; keydata=AAAA\r\n", "");
    CHECK(!pgp_autocrypt_peer("eto@x.ge", &p) && advises("eto@x.ge", true, AC_NONE));

    odd = changed(f[0].p, "keydata", "_extra=1; keydata");
    mail_seen("Eto <ETO@x.ge>", now - 60 * 86400, odd, "");
    free(odd);
    CHECK(pgp_autocrypt_peer("eto@x.ge", &p) && p.prefers && !p.accepted && !p.changed && p.last == now - 60 * 86400);
    CHECK(opens(signed_by.p, NULL, false, SIG_UNTRUSTED, part, "Nobody has confirmed"));
    char *s = changed(signed_by.p, "dear", "evil");
    CHECK(opens(s, NULL, false, SIG_BAD, NULL, "changed"));
    free(s);
    // Never without being asked
    CHECK(!pgp_find("eto@x.ge", &k) && !pgp_crypt_ready(CRYPT_PGP, eto, err) && !pgp_encrypt("x", 1, eto, NULL, NULL, &for_eto, err));
    CHECK(advises("eto@x.ge", false, AC_POSSIBLE));
    pgp_autocrypt_set(true, true, NULL);
    CHECK(advises("eto@x.ge", false, AC_SUGGEST) && advises("who@x.ge", false, AC_NONE));
    mail_seen("eto@x.ge", now - 10 * 86400, "", ""); // writes without a key now
    CHECK(advises("eto@x.ge", false, AC_DOUBTFUL) && advises("eto@x.ge", true, AC_SUGGEST));
    CHECK(pgp_autocrypt_accept(eto) && pgp_find("eto@x.ge", &k) && k.unconfirmed && k.encrypts && pgp_crypt_ready(CRYPT_PGP, eto, err));
    CHECK(pgp_encrypt(part, strlen(part), eto, NULL, NULL, &for_eto, err));
    CHECK(opens(signed_by.p, NULL, false, SIG_UNTRUSTED, part, "Nobody has confirmed")); // agreed to for writing, no more
    // An older letter changes nothing; a new key has to be agreed to again
    mail_seen("eto@x.ge", now - 90 * 86400, f[1].p, "");
    CHECK(pgp_autocrypt_peer("eto@x.ge", &p) && p.accepted);
    mail_seen("eto@x.ge", now + 86400 * 400, f[1].p, ""); // from the future: counts as now
    CHECK(pgp_autocrypt_peer("eto@x.ge", &p) && p.changed && !p.accepted && !p.prefers && p.last <= now + 5 && !pgp_find("eto@x.ge", &k));
    // Import her key on purpose, and the signature is good
    CHECK(pgp_import(eto_key[0].p, eto_key[0].n, err) && opens(signed_by.p, NULL, false, SIG_GOOD, part, NULL));
    CHECK(pgp_find("eto@x.ge", &k) && !k.unconfirmed && pgp_delete(k.fingerprint));

    // Several people: each learns the keys of the others, but not that of somebody in Bcc, nor that he is there
    static const char letter[] = "From: nino@x.ge\r\nTo: gia@x.ge\r\nCc: six@x.ge\r\nBcc: eto@x.ge\r\nDate: Mon, 21 Dec 2026 10:00:00 +0400\r\nContent-Type: text/plain\r\n\r\nOne\r\n";
    CHECK(pgp_autocrypt_accept(eto));
    Buf b = {0}, raw = {0};
    CHECK(pgp_crypt_mail(CRYPT_PGP, letter, strlen(letter), "nino@x.ge", (const char *const[]){"gia@x.ge", "six@x.ge", "eto@x.ge", NULL}, true, true, "secret", &b, err));
    CHECK(b.n && strstr(b.p, "Autocrypt: addr=nino@x.ge; prefer-encrypt=mutual;"));
    CryptoResult r = open_text(b.p, "pw");
    CHECK(r.decrypted && r.sig == SIG_GOOD && strstr(r.plain.p, "Autocrypt-Gossip: addr=gia@x.ge") && strstr(r.plain.p, "Autocrypt-Gossip: addr=six@x.ge") && !strstr(r.plain.p, "eto@x.ge"));
    buf_free(&r.plain);
    CHECK(pgp_autocrypt_peer("gia@x.ge", &p) && p.second_hand && !p.accepted && !p.prefers);
    CHECK(pgp_autocrypt_peer("eto@x.ge", &p));
    const char *at = strstr(b.p, "-----BEGIN");
    char kind[40], id[17];
    CHECK(pgp_armor_next(&at, b.p + b.n, kind, &raw));
    Rd rd = pgp_rd_of(raw.p, raw.n);
    Pkt pk;
    int hidden = 0, locks = 0;
    while (pgp_pkt_next(&rd, &pk)) {
        if (pk.tag == PKT_PKESK) { locks++; pgp_hex_of(pk.body.p + 1, 8, id, sizeof id); hidden += str_eq(id, "0000000000000000"); }
        pgp_pkt_free(&pk);
    }
    CHECK(locks == 4 && hidden == 1);
    // So a letter as a whole is several: nothing in the one for To and Cc says that there is anybody else (353)
    Buf all = {0};
    CHECK(pgp_crypt_letters(CRYPT_PGP, letter, strlen(letter), "nino@x.ge", (const char *const[]){"gia@x.ge", "six@x.ge", "GIA@x.ge", NULL}, eto, true, true, "secret", &all, err));
    CHECK(parts_many(all.p) && parts_count(all.p) == 2);
    for (int i = 0; i < 2; i++) {
        Piece x;
        CHECK(part_at(all.p, i, &x) && !x.done);
        char *one = xstrndup(x.msg, x.n), *w0 = part_to(&x, 0), *w1 = part_to(&x, 1), *w2 = part_to(&x, 2);
        CHECK(i ? str_eq(w0, "eto@x.ge") && !w1 : str_eq(w0, "gia@x.ge") && str_eq(w1, "six@x.ge") && !w2);
        CHECK(!!strstr(one, "\r\nBcc: eto@x.ge\r\n") == !i && strstr(one, "\r\nTo: gia@x.ge\r\n") && strstr(one, "\r\nCc: six@x.ge\r\n") && strstr(one, "multipart/encrypted")); // the field is for Sent; the server takes it out
        Buf bytes = {0};
        int keys = 0, nameless = 0;
        at = strstr(one, "-----BEGIN");
        CHECK(pgp_armor_next(&at, one + x.n, kind, &bytes));
        rd = pgp_rd_of(bytes.p, bytes.n);
        while (pgp_pkt_next(&rd, &pk)) {
            if (pk.tag == PKT_PKESK) { keys++; pgp_hex_of(pk.body.p + 1, 8, id, sizeof id); nameless += str_eq(id, "0000000000000000"); }
            pgp_pkt_free(&pk);
        }
        CHECK(keys == (i ? 2 : 3) && !nameless);
        r = open_text(one, i ? "secret" : "pw");
        CHECK(r.decrypted && r.sig == SIG_GOOD && strstr(r.plain.p, "One") && !strstr(r.plain.p, "eto@x.ge"));
        buf_free(&r.plain); buf_free(&bytes);
        free(one); free(w0); free(w1); free(w2);
    }
    all.n = 0; // nobody but her: one message, and nobody to hide from. Signed only, or without anybody in Bcc: as ever
    static const char only[] = "From: nino@x.ge\r\nBcc: eto@x.ge\r\nContent-Type: text/plain\r\n\r\nOne\r\n";
    CHECK(pgp_crypt_letters(CRYPT_PGP, only, strlen(only), "nino@x.ge", NULL, eto, false, true, NULL, &all, err) && !parts_many(all.p) && strstr(all.p, "multipart/encrypted"));
    all.n = 0;
    CHECK(pgp_crypt_letters(CRYPT_PGP, letter, strlen(letter), "nino@x.ge", (const char *const[]){"gia@x.ge", "six@x.ge", NULL}, eto, true, false, "secret", &all, err) && !parts_many(all.p) && strstr(all.p, "multipart/signed"));
    all.n = 0;
    CHECK(!pgp_crypt_letters(CRYPT_PGP, letter, strlen(letter), "nino@x.ge", (const char *const[]){"gia@x.ge", "who@x.ge", NULL}, eto, false, true, NULL, &all, err) && !all.n && strstr(err, "who@x.ge"));
    // Her address has another alphabet, which looks otherwise in the header: she is as hidden as anybody (652). In To as well, in capitals: then there is nothing to hide
    static const char *const far = "eto@b\xC3\xBC" "cher.example", *const FAR = "Eto@B\xC3\x9C" "CHER.Example";
    CHECK(pgp_generate("Far", far, "", err) && pgp_find(far, &k));
    for (int open = 0; open < 2; open++) {
        Draft d = {.subject = "x", .text = "One", .plain = true};
        Buf built = {0};
        vec_push(&d.to, ((Addr){NULL, (char *)(open ? FAR : "gia@x.ge")})); vec_push(&d.bcc, ((Addr){NULL, (char *)far}));
        mime_build(&d, &(Identity){.email = "nino@x.ge"}, &built);
        all.n = 0;
        if (open) CHECK(pgp_generate("Far, too", FAR, "", err));
        CHECK(pgp_crypt_letters(CRYPT_PGP, built.p, built.n, "nino@x.ge", (const char *const[]){d.to.v[0].email, NULL}, (const char *const[]){far, NULL}, false, true, NULL, &all, err));
        CHECK(parts_many(all.p) == !open && parts_count(all.p) == 2 - open);
        Piece x;
        CHECK(part_at(all.p, 0, &x));
        Buf bytes = {0};
        int keys = 0;
        at = strstr(x.msg, "-----BEGIN");
        CHECK(pgp_armor_next(&at, x.msg + x.n, kind, &bytes));
        rd = pgp_rd_of(bytes.p, bytes.n);
        while (pgp_pkt_next(&rd, &pk)) { keys += pk.tag == PKT_PKESK; pgp_pkt_free(&pk); }
        CHECK(open || keys == 2); // Gia and the writer
        buf_free(&bytes); buf_free(&built); vec_free(&d.to); vec_free(&d.bcc);
    }
    for (int i = 0; i < 2; i++) if (pgp_find(i ? FAR : far, &k)) pgp_delete(k.fingerprint);
    buf_free(&all);
    // And she can read it
    CHECK(pgp_import(eto_key[1].p, eto_key[1].n, err) && opens(b.p, NULL, true, SIG_GOOD, NULL, NULL));
    CHECK(pgp_find("eto@x.ge", &k) && pgp_delete(k.fingerprint));
    pgp_autocrypt_forget("ETO@x.ge");
    CHECK(!pgp_autocrypt_peer("eto@x.ge", &p));
    pgp_autocrypt_set(true, false, NULL);
    for (int i = 0; i < 3; i++) buf_free(&f[i]);
    buf_free(&signed_by); buf_free(&sig); buf_free(&for_eto); buf_free(&eto_key[0]); buf_free(&eto_key[1]); buf_free(&b); buf_free(&raw);
}
// Where all that is kept: sealed, by the engine. Here a store that can be closed and full (669)
static struct { char *addr, *text; } entry[20];
static bool st_open, st_full, files_first; // files_first: the old files were still there when the new entries were certain
static int st_sure;
static int old_files(void) {
    char path[300];
    int n = 0;
    snprintf(path, sizeof path, "%s/keys/peers", dir_data());
    DIR *d = opendir(path);
    for (struct dirent *e; d && (e = readdir(d));) n += *e->d_name != '.';
    if (d) closedir(d);
    return n;
}
static bool st_is_open(void) { return st_open; }
static bool st_get(const char *addr, Buf *out) {
    for (int i = 0; st_open && i < COUNT(entry); i++) if (str_eq(entry[i].addr, addr)) { buf_str(out, entry[i].text); return true; }
    return false;
}
static bool st_put(const char *addr, const void *p, size_t n) {
    int at = -1;
    if (!st_open) return false;
    for (int i = COUNT(entry); i-- > 0;) if (!entry[i].addr) at = at < 0 ? i : at; else if (str_eq(entry[i].addr, addr)) { free(entry[i].addr), free(entry[i].text), entry[i].addr = entry[i].text = NULL; at = i; }
    if (p) entry[at].addr = xstrdup(addr), entry[at].text = xstrndup(p, n);
    return true;
}
static bool st_clear(void) { for (int i = 0; st_open && i < COUNT(entry); i++) free(entry[i].addr), free(entry[i].text), entry[i].addr = entry[i].text = NULL; return st_open; }
static bool st_is_sure(void) { if (st_open && !st_full) st_sure++, files_first |= old_files() > 0; return st_open && !st_full; }
static struct { char *addr, *text; } note[20]; // written down while it was closed
static bool st_late(const char *addr, const void *p, size_t n) {
    int at = -1;
    for (int i = COUNT(note); i-- > 0;) if (!note[i].addr) at = at < 0 ? i : at; else if (str_eq(note[i].addr, addr)) { free(note[i].addr), free(note[i].text), note[i].addr = note[i].text = NULL; at = i; }
    if (p) note[at].addr = xstrdup(addr), note[at].text = xstrndup(p, n);
    return true;
}
static bool st_waits(int i, Buf *out) { if (!st_open || i >= COUNT(note)) return false; if (note[i].text) buf_str(out, note[i].text); return true; }
static int notes_left(void) { int n = 0; for (int i = 0; i < COUNT(note); i++) n += note[i].addr != NULL; return n; }
static bool st_noted(void) { st_sure += st_open && !st_full; return st_open && !st_full; }
static const PeerStore STORE = {st_is_open, st_get, st_put, st_clear, st_is_sure, st_noted, st_late, st_waits};
static void as_after_a_start(void) { // what was only in memory is gone
    pgp_autocrypt_store(NULL);
    for (int i = 0; i < held.n; i++) peer_free(&held.v[i]);
    vec_free(&held);
    all_forgotten = false;
    pgp_autocrypt_store(&STORE);
}
static void kept(void) {
    char err[CRYPT_ERR], path[400], hex[65];
    const char *const VAJA[] = {"vaja@x.ge", NULL}, *const KETI[] = {"keti@x.ge", NULL};
    const i64 now = time(NULL);
    KeyInfo k;
    AutocryptPeer p;
    Buf field[2] = {0}, v = {0}, old = {0};
    for (int i = 0; i < 2; i++) { // their fields, and nothing of their keys stays here
        const char *who = i ? "keti@x.ge" : "vaja@x.ge";
        CHECK(pgp_generate("", who, NULL, err) && pgp_autocrypt_header(who, &v) && pgp_find(who, &k) && pgp_delete(k.fingerprint));
        buf_fmt(&field[i], "Autocrypt: %s\r\n", v.p);
        v.n = 0;
    }
    pgp_autocrypt_forget(NULL);
    st_open = true;
    pgp_autocrypt_store(&STORE);
    mail_seen("vaja@x.ge", now - 5000, field[0].p, "");
    CHECK(pgp_autocrypt_accept(VAJA) && st_get("vaja@x.ge", &old) && old.n && !old_files() && st_sure > 0);

    // An earlier version has left a file, and one half-written. The keyring is closed: it is read, and what is new stays in memory
    st_clear();
    st_open = false;
    u8 h[32];
    sha256("vaja@x.ge", 9, h);
    pgp_hex_of(h, 32, hex, sizeof hex);
    snprintf(path, sizeof path, "%s/keys/peers", dir_data());
    CHECK(make_dirs(path));
    snprintf(path, sizeof path, "%s/keys/peers/%s", dir_data(), hex);
    CHECK(write_file(path, old.p, old.n, 0600));
    snprintf(path, sizeof path, "%s/keys/peers/%s.new17-3", dir_data(), hex);
    CHECK(write_file(path, old.p, old.n / 2, 0600));
    pgp_autocrypt_store(&STORE);
    CHECK(pgp_autocrypt_peer("vaja@x.ge", &p) && p.accepted && p.last == now - 5000);
    mail_seen("vaja@x.ge", now - 4000, "", ""); // without a key: that counts too
    mail_seen("keti@x.ge", now - 4000, field[1].p, "");
    CHECK(pgp_autocrypt_accept(KETI) && pgp_autocrypt_peer("keti@x.ge", &p) && p.accepted && old_files() == 2);
    // It opens, and the disk is full: nothing goes before it is somewhere else for certain
    st_open = st_full = true;
    pgp_autocrypt_store(&STORE);
    CHECK(old_files() == 2 && pgp_autocrypt_peer("vaja@x.ge", &p) && p.accepted && p.last == now - 4000);
    st_full = files_first = false;
    CHECK(pgp_autocrypt_peer("vaja@x.ge", &p) && p.accepted && p.last == now - 4000 && !old_files() && files_first);
    CHECK(pgp_autocrypt_peer("keti@x.ge", &p) && p.accepted);
    old.n = 0;
    CHECK(st_get("vaja@x.ge", &old) && strstr(old.p, "accepted ") && st_get("keti@x.ge", &old));

    // Closed again at the next start: that somebody is known cannot be seen, and is not lost
    st_open = false;
    pgp_autocrypt_store(&STORE);
    CHECK(!pgp_autocrypt_peer("vaja@x.ge", &p));
    mail_seen("vaja@x.ge", now - 3000, "", "");
    mail_seen("keti@x.ge", now - 3000, field[1].p, "");
    CHECK(pgp_autocrypt_peer("keti@x.ge", &p) && !p.accepted);
    st_open = true;
    pgp_autocrypt_store(&STORE);
    CHECK(pgp_autocrypt_peer("vaja@x.ge", &p) && p.accepted && p.last == now - 3000 && p.seen == now - 5000);
    CHECK(pgp_autocrypt_peer("keti@x.ge", &p) && p.accepted && p.last == now - 3000);

    // Forgotten while it is closed, one and then all
    st_open = false;
    pgp_autocrypt_forget("Vaja@x.ge");
    st_open = true;
    CHECK(!pgp_autocrypt_peer("vaja@x.ge", &p) && !st_get("vaja@x.ge", &old) && pgp_autocrypt_peer("keti@x.ge", &p));
    st_open = false;
    pgp_autocrypt_forget(NULL);
    mail_seen("vaja@x.ge", now - 2000, field[0].p, "");
    st_open = true;
    CHECK(pgp_autocrypt_peer("vaja@x.ge", &p) && !p.accepted && !pgp_autocrypt_peer("keti@x.ge", &p) && !st_get("keti@x.ge", &old));
    pgp_autocrypt_forget(NULL);
    CHECK(!pgp_autocrypt_peer("vaja@x.ge", &p) && !notes_left());

    // The keyring stays closed until the end: at the next start all of it is there, the yes to a key as well
    mail_seen("keti@x.ge", now - 5000, field[1].p, "");
    CHECK(pgp_autocrypt_accept(KETI));
    st_open = false;
    mail_seen("vaja@x.ge", now - 4000, field[0].p, "");
    CHECK(pgp_autocrypt_accept(VAJA));
    mail_seen("keti@x.ge", now - 4000, "", "");
    CHECK(notes_left() == 2);
    as_after_a_start();
    CHECK(!pgp_autocrypt_peer("vaja@x.ge", &p));
    st_open = true;
    CHECK(pgp_autocrypt_peer("vaja@x.ge", &p) && p.accepted && pgp_autocrypt_peer("keti@x.ge", &p) && p.accepted && p.last == now - 4000 && !notes_left());
    // Forgotten in such a run: one, and at last everybody
    st_open = false;
    pgp_autocrypt_forget("vaja@x.ge");
    as_after_a_start();
    st_open = true;
    CHECK(!pgp_autocrypt_peer("vaja@x.ge", &p) && pgp_autocrypt_peer("keti@x.ge", &p));
    st_open = false;
    pgp_autocrypt_forget(NULL);
    as_after_a_start();
    st_open = true;
    CHECK(!pgp_autocrypt_peer("keti@x.ge", &p) && !st_get("keti@x.ge", &old) && !notes_left());
    pgp_autocrypt_store(NULL);
    for (int i = 0; i < 2; i++) buf_free(&field[i]);
    buf_free(&v), buf_free(&old);
}
static void parts(void) {
    // How the messages of one letter lie together: an address with a space comes back, and what is cut off is nothing
    Buf put = {0};
    part_put(&put, (const char *const[]){"\"a b\"@x.ge", "50%@x.ge"}, 2, false, "one\n0 9 x\n", 10);
    part_put(&put, (const char *const[]){"c@x.ge"}, 1, true, "two", 3);
    Piece p;
    CHECK(parts_count(put.p) == 2 && part_at(put.p, 1, &p) && p.done && p.n == 3 && !part_at(put.p, 2, &p) && part_at(put.p, 0, &p) && p.n == 10);
    char *odd = part_to(&p, 0), *percent = part_to(&p, 1);
    CHECK(str_eq(odd, "\"a b\"@x.ge") && str_eq(percent, "50%@x.ge"));
    free(odd); free(percent);
    for (size_t cut = 1; cut < put.n; cut++) { char *s = xstrndup(put.p, put.n - cut); CHECK(!parts_many(s) || parts_count(s) == 0 || (parts_count(s) == 1 && !part_at(s, 1, &p))); free(s); }
    buf_free(&put);
}
// From the composer's draft to the reader's letter, with a file
static void whole_letter(void) {
    char err[CRYPT_ERR];
    Draft d = {.subject = (char *)"გამარჯობა", .html = (char *)"<p>One <b>bold</b> word</p>", .text = (char *)"One bold word"};
    Identity me = {.name = (char *)"Nino", .email = (char *)"nino@x.ge"};
    OutFile f = {.name = (char *)"key.bin", .type = (char *)"application/octet-stream", .size = 5};
    buf_add(&f.data, "\0\r\n\xFF.", 5);
    vec_push(&d.to, ((Addr){(char *)"Gia", (char *)"gia@x.ge"}));
    vec_push(&d.files, f);
    Buf open = {0};
    mime_build(&d, &me, &open);
    for (int how = 1; how < 4; how++) {
        Buf out = {0};
        CHECK(pgp_crypt_mail(CRYPT_PGP, open.p, open.n, "nino@x.ge", (const char *const[]){"gia@x.ge", NULL}, how & 1, how & 2, "secret", &out, err));
        CryptoResult r = open_text(out.p, "pw");
        CHECK(r.sig == (how & 1 ? SIG_GOOD : SIG_NONE) && r.decrypted == !!(how & 2) && r.plain.n);
        Mime *m = mime_parse(r.plain.p, r.plain.n);
        Email e = {0};
        mime_to_email(m, &e);
        CHECK(e.html && strstr(e.html, "<b>bold</b>") && e.files.n == 1 && str_eq(e.files.v[0].name, "key.bin"));
        const Mime *part_ = e.files.n ? mime_part(m, atoi(e.files.v[0].blob + 5)) : NULL;
        CHECK(part_ && part_->body.n == 5 && !memcmp(part_->body.p, "\0\r\n\xFF.", 5));
        CHECK(!(how & 2) || !strstr(out.p, "key.bin")); // the name of the file is inside as well
        email_clear(&e);
        mime_free(m);
        buf_free(&r.plain);
        buf_free(&out);
    }
    buf_free(&open);
    buf_free(&d.files.v[0].data);
    vec_free(&d.files);
    vec_free(&d.to);
}
static void hostile(void) {
    // Packets within packets, lengths beyond the end, and a passphrase that would take a year
    Buf in = {0}, out = {0};
    pgp_pkt_put(&in, PKT_LITERAL, "b\0\0\0\0\0hello", 11);
    for (int i = 0; i < 40; i++) {
        out.n = 0;
        buf_ch(&out, 0);
        buf_add(&out, in.p, in.n);
        in.n = 0;
        pgp_pkt_put(&in, PKT_COMPRESSED, out.p, out.n);
    }
    Mime m = {.type = (char *)"application/octet-stream", .name = (char *)"x.pgp", .body = in};
    CryptoResult r;
    pgp_open(&m, NULL, &r);
    CHECK(!r.plain.n && r.error[0]);
    char err[CRYPT_ERR];
    CHECK(!pgp_import("\x80\x01x", 3, err) && err[0]); // a packet without a type, where reading once stood still
    u8 key[32], spec[20] = {4};
    spec[17] = 255; spec[18] = 1; spec[19] = 31;
    CHECK(!pgp_s2k_key((Bytes){spec, 20}, "x", key, 32));
    buf_free(&in);
    buf_free(&out);
}
// ── What it says, in another language ───────────────────────────
static bool in_georgian;
const char *tr(const char *en) {
    if (in_georgian && !strcmp(en, "Enter the passphrase for %.200s.")) return "შეიყვანეთ საიდუმლო ფრაზა: %.200s!";
    return in_georgian && !strcmp(en, "That is not the right passphrase.") ? "ეს ფრაზა არ არის სწორი." : en;
}
static void words(void) {
    char out[32];
    CRYPT_SAY((char[CRYPT_ERR]){0}, "%s", "");
    crypt_say(out, 11, "%s", "საიდუმლო"); // 3 bytes each
    CHECK(str_eq(out, "საი"));
    crypt_say(out, sizeof out, "a%.4sb", "სი"); // cut by the format, within a letter
    CHECK(str_eq(out, "aსb"));
    in_georgian = true;
    CHECK(crypt_asks_pass("შეიყვანეთ საიდუმლო ფრაზა: Gia <gia@x.ge>!") && crypt_asks_pass("ეს ფრაზა არ არის სწორი."));
    CHECK(crypt_asks_pass("Enter the passphrase for Gia <gia@x.ge>.") && !crypt_asks_pass("შეიყვანეთ") && !crypt_asks_pass("") && !crypt_asks_pass(NULL));
    in_georgian = false;
}
int main(void) {
    char dir[] = "/tmp/fosta-pgp-XXXXXX";
    if (!mkdtemp(dir)) return 2;
    setenv("HOME", dir, 1);
    setenv("XDG_DATA_HOME", dir, 1);
    setenv("XDG_CONFIG_HOME", dir, 1);
    pgp_init();
    words();
    vectors();
    senders();
    from_others();
    doubtful();
    damaged();
    our_own();
    whole_letter();
    autocrypt(); kept(); parts();
    changes(); twice_in_one();
    hostile();
    char cmd[100];
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", dir);
    if (system(cmd)) bad++;
    printf(bad ? "%d checks failed\n" : "pgp: all good\n", bad);
    return bad > 0;
}
