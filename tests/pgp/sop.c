// Our OpenPGP code behind the Stateless OpenPGP Command Line Interface (draft-dkg-openpgp-stateless-cli), as other programs have it:
// so the interoperability test suite of tests.openpgp.org can drive it: tests/pgp/interop-suite.py.
// A test tool, never part of the program. What the program itself cannot do says "unsupported" here, and nothing is done in its
// place: it writes text signatures and encrypts to keys; it does not encrypt to a password, does not write inline or cleartext
// signatures, does not tell a session key. Each run has a home of its own that is gone afterwards.
#include "../../src/pim/pgp.c"
#include "sys/sys.h"
#include <ftw.h>
#include <unistd.h>

Mime *mime_foreign(const char *p, size_t n, Email **mail) { (void)mail; return mime_parse(p, n); }
char *secret_get(const char *a, const char *k) { (void)a, (void)k; return NULL; }
char *secret_read(const char *a, const char *k, SecretStatus *is) { (void)a, (void)k; if (is) *is = SECRET_ABSENT; return NULL; }
bool secret_set(const char *a, const char *k, const char *v) { (void)a, (void)k, (void)v; return false; }
void secret_del(const char *a, const char *k) { (void)a, (void)k; }

enum { NO_SIGNATURE = 3, CANNOT_ENCRYPT = 17, MISSING_ARG = 19, CANNOT_DECRYPT = 29, UNSUPPORTED_OPTION = 37, BAD_DATA = 41, EXPECTED_TEXT = 53,
       MISSING_INPUT = 61, KEY_PROTECTED = 67, UNSUPPORTED_COMMAND = 69, CANNOT_SIGN = 79, UNSUPPORTED_PROFILE = 89 };
static char home[] = "/tmp/fosta-sop-XXXXXX";
static int drop(const char *path, const struct stat *st, int type, struct FTW *at) { (void)st, (void)type, (void)at; return remove(path); }
static void gone(void) { nftw(home, drop, 16, FTW_DEPTH | FTW_PHYS); }
PRINTF(2, 3) static _Noreturn void end(int code, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    exit(code);
}

// ── What the command line says ──────────────────────────────────
typedef Vec(const char *) Words;
static struct { Words passwords, key_passwords, sign_with, verify_with, plain; const char *verifications_out, *as, *profile; bool no_armor; i64 not_before, not_after; } O = {.not_after = INT64_MAX};
static Buf slurp(const char *path) { // "-": the standard input
    Buf b = {.secret = true};
    char t[65536];
    size_t n;
    if (str_starts(path, "@ENV:")) { const char *v = getenv(path + 5); if (!v) end(MISSING_INPUT, "no %s", path); buf_str(&b, v); return b; }
    if (str_starts(path, "@FD:")) snprintf(t, sizeof t, "/dev/fd/%s", path + 4), path = t;
    FILE *f = str_eq(path, "-") ? stdin : fopen(path, "rb");
    if (!f) end(MISSING_INPUT, "cannot read %s", path);
    buf_add(&b, "", 0);
    while ((n = fread(t, 1, sizeof t, f))) buf_add(&b, t, n);
    if (f != stdin) fclose(f);
    return b;
}
static const char *password(const char *path) { // white space at its end does not count
    Buf b = slurp(path);
    while (b.n && strchr(" \t\r\n", b.p[b.n - 1])) b.n--;
    return xstrndup(b.p, b.n);
}
static i64 moment(const char *s, i64 none) {
    struct tm t = {0};
    if (str_eq(s, "-")) return none;
    if (str_eq(s, "now")) return time(NULL);
    if (!strptime(s, "%Y-%m-%dT%H:%M:%S", &t)) end(UNSUPPORTED_OPTION, "no moment: %s", s);
    return timegm(&t);
}
static void read_args(int argc, char **v) {
    bool words = false;
    for (int i = 2; i < argc; i++) {
        const char *a = v[i];
        if (words || a[0] != '-' || !a[1]) { vec_push(&O.plain, a); continue; }
        if (str_eq(a, "--")) { words = true; continue; }
        if (str_eq(a, "--no-armor")) { O.no_armor = true; continue; }
        if (str_eq(a, "--armor")) continue;
        char name[64];
        const char *eq = strchr(a, '='), *value = eq ? eq + 1 : ++i < argc ? v[i] : NULL;
        if (!value) end(MISSING_ARG, "%s needs a value", a);
        snprintf(name, sizeof name, "%.*s", (int)(eq ? eq - a : (i64)strlen(a)), a);
        if (str_eq(name, "--with-password")) vec_push(&O.passwords, password(value));
        else if (str_eq(name, "--with-key-password")) vec_push(&O.key_passwords, password(value));
        else if (str_eq(name, "--new-key-password")) vec_push(&O.passwords, password(value));
        else if (str_eq(name, "--old-key-password")) vec_push(&O.key_passwords, password(value));
        else if (str_eq(name, "--sign-with")) vec_push(&O.sign_with, value);
        else if (str_eq(name, "--verify-with")) vec_push(&O.verify_with, value);
        else if (str_eq(name, "--verifications-out") || str_eq(name, "--verify-out")) O.verifications_out = value;
        else if (str_eq(name, "--as")) O.as = value;
        else if (str_eq(name, "--profile")) O.profile = value;
        else if (str_eq(name, "--not-before") || str_eq(name, "--verify-not-before")) O.not_before = moment(value, 0);
        else if (str_eq(name, "--not-after") || str_eq(name, "--verify-not-after")) O.not_after = moment(value, INT64_MAX);
        else end(UNSUPPORTED_OPTION, "unsupported option: %s", name);
    }
}

// ── Keys: into the ring of this run ─────────────────────────────
static void unarmored(const Buf *b, Buf *out) { // whatever it holds, as packets
    const char *p = b->p;
    char kind[40];
    if (b->n && (u8)*p >> 7) buf_add(out, b->p, b->n);
    else if (!pgp_armor_next(&p, b->p + b->n, kind, out)) end(BAD_DATA, "the armor is damaged");
}
static void take(const char *path, char who[65], int flags) { // who: the fingerprint of the first one in there that is good for this, or of the first
    char err[CRYPT_ERR];
    Buf b = slurp(path), raw = {.secret = true};
    if (!pgp_import(b.p, b.n, err)) end(BAD_DATA, "%s: %s", path, err);
    unarmored(&b, &raw);
    Rd r = pgp_rd_of(raw.p, raw.n);
    bool more;
    more = who && raw.n;
    if (who) *who = 0;
    for (bool good = false; more && !good;) {
        PgpCert *c = pgp_cert_read(&r, &more, NULL);
        if (!c) continue;
        good = pgp_cert_key(c, flags, false, time(NULL));
        if (good || !*who) pgp_hex_of(c->c.v[0].key.fpr, c->c.v[0].key.fpr_n, who, 65);
        pgp_cert_free(c);
    }
    buf_free(&b);
    buf_free(&raw);
}
static const char *key_password(int i) { return i < O.key_passwords.n ? O.key_passwords.v[i] : NULL; } // after the last one: none
static int put(const Buf *b, bool armored) { // armored: b is, and somebody may want it bare
    Buf raw = {.secret = true};
    if (armored && O.no_armor) { unarmored(b, &raw); b = &raw; }
    bool ok = fwrite(b->p, 1, b->n, stdout) == b->n && !fflush(stdout);
    buf_free(&raw);
    return ok ? 0 : 1;
}

// ── Signatures ──────────────────────────────────────────────────
static int tell(const Open *o, const Buf *text, FILE *to) { // a line for each one that holds; what is wrong with the others goes to stderr
    int good = 0;
    for (int i = 0; i < o->sigs.n; i++) {
        CryptoResult r = {0};
        Sig s;
        const PgpCert *cert = NULL;
        const PgpKey *k = NULL;
        SigState is = judge(o, o->sigs.v[i], text, &r, &k, &cert);
        if (is != SIG_GOOD) { fprintf(stderr, "signature %d: %s\n", i + 1, r.error); continue; }
        if (!pgp_sig_parse(o->sigs.v[i], &s) || s.created < O.not_before || s.created > O.not_after) { fprintf(stderr, "signature %d: not of the time asked for\n", i + 1); continue; }
        char day[40], by[65], main[65];
        time_t when = (time_t)s.created;
        strftime(day, sizeof day, "%Y-%m-%dT%H:%M:%SZ", gmtime(&when));
        pgp_hex_of(k->fpr, k->fpr_n, by, sizeof by);
        pgp_hex_of(cert->c.v[0].key.fpr, cert->c.v[0].key.fpr_n, main, sizeof main);
        fprintf(to, "%s %s %s mode:%s\n", day, by, main, s.type ? "text" : "binary");
        good++;
    }
    return good;
}
static int verify(void) {
    if (O.plain.n < 2) end(MISSING_ARG, "verify SIGNATURES CERTS...");
    for (int i = 1; i < O.plain.n; i++) take(O.plain.v[i], NULL, 0);
    Buf sig = slurp(O.plain.v[0]), raw = {0}, text = slurp("-");
    CryptoResult out = {0};
    unarmored(&sig, &raw);
    Open o = {.ring = pgp_ring_get(), .out = &out};
    collect_sigs(&o, (Bytes){(u8 *)raw.p, raw.n});
    if (!o.sigs.n) end(BAD_DATA, "no signature in there");
    return tell(&o, &text, stdout) ? 0 : NO_SIGNATURE;
}
static int inline_verify(void) { // both kinds: a signed message, and a text with a signature under it
    if (!O.plain.n) end(MISSING_ARG, "inline-verify CERTS...");
    for (int i = 0; i < O.plain.n; i++) take(O.plain.v[i], NULL, 0);
    Buf in = slurp("-"), raw = {0};
    CryptoResult out = {0};
    Open o = {.ring = pgp_ring_get(), .out = &out};
    const char *clear = find_block(&in, "SIGNED MESSAGE");
    if (clear) { // what stands around it is not signed. The program shows only the letter, and says that there was more (open_inline)
        if (!blank(in.p, clear)) end(BAD_DATA, "there is text before it that is not signed");
        open_clear(&o, clear, in.p + in.n);
        if (out.sig == SIG_GOOD && out.error[0]) end(BAD_DATA, "%s", out.error);
        if (!o.sigs.n) end(BAD_DATA, "%s", out.error);
        o.text = out.plain;
    } else {
        unarmored(&in, &raw);
        Rd r = pgp_rd_of(raw.p, raw.n);
        if (!take_message(&o, &r, 0) || out.encrypted) end(BAD_DATA, "%s", out.error);
    }
    FILE *to = O.verifications_out ? fopen(O.verifications_out, "wx") : stderr;
    if (!to) end(MISSING_INPUT, "cannot write %s", O.verifications_out);
    if (clear && out.sig == SIG_GOOD) { // for showing, a last line without an end got one: that was not signed
        bool holds = false;
        for (int i = 0; i < o.sigs.n; i++) { CryptoResult r = {0}; const PgpKey *by; const PgpCert *whose; holds |= judge(&o, o.sigs.v[i], &o.text, &r, &by, &whose) == SIG_GOOD; }
        if (!holds && o.text.n >= 2) o.text.n -= 2;
    }
    int good = tell(&o, &o.text, to);
    fflush(to);
    return good ? put(&o.text, false) : NO_SIGNATURE;
}
static int sign(void) {
    if (!O.plain.n) end(MISSING_ARG, "sign KEYS...");
    Buf text = slurp("-"), all = {0}, out = {0};
    for (int i = 0; i < O.plain.n; i++) {
        char who[65], err[CRYPT_ERR];
        Buf one = {0};
        take(O.plain.v[i], who, CAN_SIGN);
        bool ok = false;
        for (int k = 0; !ok && k <= O.key_passwords.n; k++) ok = pgp_sign(text.p, text.n, who, key_password(k), &one, err);
        if (!ok) end(crypt_asks_pass(err) ? KEY_PROTECTED : CANNOT_SIGN, "%s", err);
        unarmored(&one, &all);
    }
    if (O.no_armor) return put(&all, false);
    pgp_armor_put("SIGNATURE", all.p, all.n, &out);
    return put(&out, false);
}

// ── Messages ────────────────────────────────────────────────────
static int encrypt(void) {
    if (O.passwords.n) end(UNSUPPORTED_OPTION, "the program does not encrypt to a password");
    if (!O.plain.n) end(MISSING_ARG, "encrypt CERTS...");
    if (O.sign_with.n > 1) end(UNSUPPORTED_OPTION, "one signs");
    if (O.profile && !str_eq(O.profile, "default")) end(UNSUPPORTED_PROFILE, "no profile %s", O.profile);
    Words to = {0};
    char err[CRYPT_ERR], by[65];
    for (int i = 0; i < O.plain.n; i++) { char *who = xcalloc(1, 65); take(O.plain.v[i], who, CAN_ENCRYPT); vec_push(&to, who); }
    vec_push(&to, NULL);
    if (O.sign_with.n) take(O.sign_with.v[0], by, CAN_SIGN);
    Buf text = slurp("-"), out = {0};
    bool ok = false;
    for (int k = 0; !ok && k <= (O.sign_with.n ? O.key_passwords.n : 0); k++) ok = pgp_encrypt(text.p, text.n, to.v, O.sign_with.n ? by : NULL, key_password(k), &out, err);
    if (!ok) end(crypt_asks_pass(err) ? KEY_PROTECTED : CANNOT_ENCRYPT, "%s", err);
    return put(&out, true);
}
static int decrypt(void) {
    for (int i = 0; i < O.plain.n; i++) take(O.plain.v[i], NULL, 0);
    for (int i = 0; i < O.verify_with.n; i++) take(O.verify_with.v[i], NULL, 0);
    Buf in = slurp("-"), raw = {0};
    unarmored(&in, &raw);
    Ring *ring = pgp_ring_get();
    CryptoResult out = {0};
    for (int i = 0; i <= O.key_passwords.n + O.passwords.n; i++) {
        out = (CryptoResult){0};
        Open o = {.ring = ring, .out = &out, .pass = i < O.key_passwords.n ? O.key_passwords.v[i] : i < O.key_passwords.n + O.passwords.n ? O.passwords.v[i - O.key_passwords.n] : NULL};
        Rd r = pgp_rd_of(raw.p, raw.n);
        if (!take_message(&o, &r, 0)) { fprintf(stderr, "%s\n", out.error); continue; }
        if (!out.encrypted) end(BAD_DATA, "it is not encrypted");
        FILE *to = O.verifications_out ? fopen(O.verifications_out, "wx") : NULL;
        if (O.verifications_out && !to) end(MISSING_INPUT, "cannot write %s", O.verifications_out);
        tell(&o, &o.text, to ? to : stderr);
        if (to) fclose(to);
        return put(&o.text, false);
    }
    return out.encrypted ? CANNOT_DECRYPT : BAD_DATA;
}

// ── Keys: made and changed ──────────────────────────────────────
static int key_out(const char *who, bool secret) {
    Buf b = {.secret = true};
    if (!pgp_export(who, secret, &b)) end(BAD_DATA, "no such key");
    return put(&b, true);
}
static int generate(void) {
    char name[256] = "", mail[256] = "", err[CRYPT_ERR];
    if (O.plain.n > 1) end(UNSUPPORTED_OPTION, "one user ID for a key");
    if (O.profile && !str_eq(O.profile, "default")) end(UNSUPPORTED_PROFILE, "no profile %s", O.profile);
    if (!O.plain.n || sscanf(O.plain.v[0], "%255[^<]<%255[^>]>", name, mail) != 2) end(UNSUPPORTED_OPTION, "the program wants \"Name <address>\"");
    for (size_t n = strlen(name); n && name[n - 1] == ' ';) name[--n] = 0;
    if (!pgp_generate(name, mail, key_password(0), err)) end(1, "%s", err);
    KeyInfo k;
    if (pgp_keys(&k, 1) != 1) end(1, "it is not there");
    return key_out(k.fingerprint, true);
}
static int extract(void) { char who[65]; take("-", who, CAN_SIGN); return key_out(who, false); }
static int new_password(void) {
    char who[65], err[CRYPT_ERR];
    take("-", who, CAN_SIGN);
    for (int k = 0; k <= O.key_passwords.n; k++) if (pgp_set_passphrase(who, key_password(k), O.passwords.n ? O.passwords.v[0] : NULL, err)) return key_out(who, true);
    end(KEY_PROTECTED, "%s", err);
}
static int withdraw(void) {
    char who[65], err[CRYPT_ERR];
    take("-", who, CAN_SIGN);
    for (int k = 0; k <= O.key_passwords.n; k++) if (pgp_revoke(who, PGP_RETIRED, key_password(k), err)) return key_out(who, false);
    end(KEY_PROTECTED, "%s", err);
}
static int armor(void) {
    Buf in = slurp("-"), out = {0};
    if (in.n && !((u8)in.p[0] >> 7)) return put(&in, false); // it has one
    Rd r = pgp_rd_of(in.p, in.n);
    Pkt k;
    if (!pgp_pkt_next(&r, &k)) end(BAD_DATA, "no packets");
    pgp_armor_put(k.tag == PKT_SIG ? "SIGNATURE" : k.tag == PKT_SECKEY ? "PRIVATE KEY BLOCK" : k.tag == PKT_PUBKEY ? "PUBLIC KEY BLOCK" : "MESSAGE", in.p, in.n, &out);
    pgp_pkt_free(&k);
    return put(&out, false);
}
static int dearmor(void) { Buf in = slurp("-"), out = {0}; unarmored(&in, &out); return put(&out, false); }

int main(int argc, char **v) {
    static const struct { const char *name; int (*fn)(void); } COMMANDS[] = {{"verify", verify}, {"inline-verify", inline_verify}, {"sign", sign}, {"encrypt", encrypt},
        {"decrypt", decrypt}, {"generate-key", generate}, {"extract-cert", extract}, {"change-key-password", new_password}, {"revoke-key", withdraw}, {"armor", armor}, {"dearmor", dearmor}};
    const char *cmd = argc > 1 ? v[1] : "", *more = argc > 2 ? v[2] : "";
    if (str_eq(cmd, "version")) { puts(*more && !str_eq(more, "--backend") && !str_eq(more, "--extended") ? "~draft-dkg-openpgp-stateless-cli-11" : APP_NAME " " APP_VERSION); return 0; }
    if (str_eq(cmd, "list-profiles")) { puts("default: what the program writes"); return 0; }
    if (!mkdtemp(home)) end(1, "no place for a key ring");
    atexit(gone);
    const char *const dirs[] = {"HOME", "XDG_DATA_HOME", "XDG_CONFIG_HOME", "XDG_CACHE_HOME"};
    for (int i = 0; i < COUNT(dirs); i++) setenv(dirs[i], home, 1);
    for (int i = 0; i < COUNT(COMMANDS); i++) if (str_eq(cmd, COMMANDS[i].name)) { read_args(argc, v); return COMMANDS[i].fn(); }
    end(UNSUPPORTED_COMMAND, "unsupported command: %s", cmd);
}
