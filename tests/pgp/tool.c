// The OpenPGP and S/MIME parts as a command, for the scripts next to this file.
//   import FILE | keys | export WHO [secret] | delete FPR | generate NAME EMAIL [PASS]
//   open FILE [PASS]         a letter, or bare armor; the plaintext goes to stdout, the verdict to stderr
//   sign WHO PASS < part | encrypt SIGNER|- PASS TO... < part
//   letter pgp|smime s|e|se FROM PASS TO... < letter     a whole signed or encrypted letter
//   passwd FPR OLD NEW | expire FPR DAYS PASS | address FPR NAME EMAIL PASS | addresses FPR | revoke FPR WHY PASS | revcert FPR
//   seen FILE | peer EMAIL | field EMAIL | setup FILE CODE        Autocrypt: read a letter, what we know, our field, a key handed over
//   p12 FILE PASS | smime-sign EMAIL < part | smime-encrypt TO... < part
#include "pim/pgp_mail.h"
#include "sys/sys.h"
#include <time.h>

// Letters inside of letters are read in a box (pim/box_text.c); here without one
Mime *mime_foreign(const char *p, size_t n, Email **mail) { (void)mail; return mime_parse(p, n); }
static const char *const states[] = {"none", "good", "bad", "unknown-key", "expired", "untrusted"};
static void slurp(FILE *f, Buf *b) {
    char t[65536];
    size_t n;
    buf_add(b, "", 0);
    while ((n = fread(t, 1, sizeof t, f))) buf_add(b, t, n);
}
static bool file(const char *path, Buf *b) { buf_add(b, "", 0); return read_file(path, b); }
static int put(bool ok, const Buf *b, const char *err) {
    if (ok) fwrite(b->p, 1, b->n, stdout); else fprintf(stderr, "error: %s\n", err);
    return !ok;
}
#ifndef REAL_SECRETS // link sys/*.c and base/loop.c then: the program itself must find them
// The Secret Service is not what is tested here
char *secret_get(const char *account, const char *kind) {
    char path[2048];
    Buf b = {0};
    snprintf(path, sizeof path, "%s/%s-%s", dir_config(), account, kind);
    return read_file(path, &b) ? b.p : NULL;
}
char *secret_read(const char *a, const char *k, SecretStatus *is) { char *s = secret_get(a, k); if (is) *is = s ? SECRET_READ : SECRET_ABSENT; return s; }
bool secret_set(const char *account, const char *kind, const char *value) {
    char path[2048];
    snprintf(path, sizeof path, "%s/%s-%s", dir_config(), account, kind);
    return write_file(path, value, strlen(value), 0600);
}
void secret_del(const char *account, const char *kind) {
    char path[2048];
    snprintf(path, sizeof path, "%s/%s-%s", dir_config(), account, kind);
    remove(path);
}
#endif
// What is known of others outlives a run: here in the clear, a file for each. The program itself seals it (mail/jmap.c)
static bool pe_open(void) { return true; }
static const char *pe_path(const char *addr) { static char p[2048]; snprintf(p, sizeof p, "%s/tool-peers", dir_data()); make_dirs(p); snprintf(p, sizeof p, "%s/tool-peers/%s", dir_data(), addr); return p; }
static bool pe_get(const char *addr, Buf *out) { return read_file(pe_path(addr), out) && out->n; }
static bool pe_put(const char *addr, const void *p, size_t n) { if (p) return write_file(pe_path(addr), p, n, 0600); remove(pe_path(addr)); return true; }
static bool pe_late(const char *addr, const void *p, size_t n) { (void)addr, (void)p, (void)n; return true; } // it is always open
static bool pe_waits(int i, Buf *out) { (void)i, (void)out; return false; }
int main(int argc, char **v) {
    pgp_autocrypt_store(&(PeerStore){pe_open, pe_get, pe_put, pe_open, pe_open, pe_open, pe_late, pe_waits});
    const char *cmd = argc > 1 ? v[1] : "", *pass = NULL;
    char err[CRYPT_ERR] = "";
    Buf in = {0}, out = {0};
    int r = 2;
    if (str_eq(cmd, "import") && argc > 2) r = file(v[2], &in) ? put(pgp_import(in.p, in.n, err), &out, err) : 2;
    else if (str_eq(cmd, "keys")) {
        KeyInfo k[100];
        int n = pgp_keys(k, 100);
        for (int i = 0; i < n; i++)
            printf("%s %s%s%s%s%s%s\n", k[i].fingerprint, k[i].name, k[i].secret ? " +secret" : "", k[i].encrypts ? " +encrypts" : "", k[i].expired ? " +expired" : "",
                   k[i].revoked ? " +revoked" : "", k[i].locked ? " +locked" : "");
        r = 0;
    } else if (str_eq(cmd, "export") && argc > 2) r = put(pgp_export(v[2], argc > 3, &out), &out, "no such key");
    else if (str_eq(cmd, "delete") && argc > 2) r = !pgp_delete(v[2]);
    else if (str_eq(cmd, "passwd") && argc > 4) r = put(pgp_set_passphrase(v[2], v[3], v[4], err), &out, err);
    else if (str_eq(cmd, "expire") && argc > 4) r = put(pgp_set_expiry(v[2], atoi(v[3]) ? time(NULL) + 86400 * (i64)atoi(v[3]) : 0, v[4], err), &out, err);
    else if (str_eq(cmd, "address") && argc > 5) r = put(pgp_add_address(v[2], v[3], v[4], v[5], err), &out, err);
    else if (str_eq(cmd, "addresses") && argc > 2) {
        char a[20][256];
        int n = pgp_addresses(v[2], a, 20);
        for (int i = 0; i < n; i++) puts(a[i]);
        r = 0;
    } else if (str_eq(cmd, "revoke") && argc > 4) r = put(pgp_revoke(v[2], (PgpWhy)atoi(v[3]), v[4], err), &out, err);
    else if ((str_eq(cmd, "seen") || str_eq(cmd, "setup")) && argc > 2 && file(v[2], &in)) {
        Mime *m = mime_parse(in.p, in.n);
        r = 0;
        if (*cmd == 's' && cmd[2] == 'e' && cmd[3] == 'n') pgp_autocrypt_seen(m->headers);
        else r = put(pgp_autocrypt_setup(m, argc > 3 ? v[3] : "", err), &out, err);
        mime_free(m);
    } else if (str_eq(cmd, "peer") && argc > 2) {
        AutocryptPeer p;
        r = !pgp_autocrypt_peer(v[2], &p);
        if (!r) printf("%s prefers=%d accepted=%d second-hand=%d\n", p.fingerprint, p.prefers, p.accepted, p.second_hand);
    } else if (str_eq(cmd, "field") && argc > 2) r = put(pgp_autocrypt_header(v[2], &out), &out, "no key");
    else if (str_eq(cmd, "letter") && argc > 6) {
        slurp(stdin, &in);
        r = put(pgp_crypt_mail(*v[2] == 'p' ? CRYPT_PGP : CRYPT_SMIME, in.p, in.n, v[4], (const char *const *)v + 6, strchr(v[3], 's'), strchr(v[3], 'e'),
                               *v[5] ? v[5] : NULL, &out, err), &out, err);
    } else if (str_eq(cmd, "revcert") && argc > 2) r = put(pgp_revocation(v[2], &out), &out, "none");
    else if (str_eq(cmd, "generate") && argc > 3) r = put(pgp_generate(v[2], v[3], argc > 4 ? v[4] : NULL, err), &out, err);
    else if ((str_eq(cmd, "open") || str_eq(cmd, "smime-open")) && argc > 2 && file(v[2], &in)) {
        pass = argc > 3 ? v[3] : NULL;
        Mime *m = mime_parse(in.p, in.n);
        CryptoResult c;
        (*cmd == 'o' ? pgp_open : smime_open)(m, pass, &c);
        if (c.plain.n) fwrite(c.plain.p, 1, c.plain.n, stdout);
        fprintf(stderr, "encrypted=%d decrypted=%d sig=%s signer=%s fpr=%s error=%s\n", c.encrypted, c.decrypted, states[c.sig], c.signer, c.fingerprint, c.error);
        r = (c.encrypted && !c.decrypted) || (c.sig != SIG_NONE && c.sig != SIG_GOOD);
        buf_free(&c.plain);
        mime_free(m);
    } else if (str_eq(cmd, "sign") && argc > 3) {
        slurp(stdin, &in);
        r = put(pgp_sign(in.p, in.n, v[2], *v[3] ? v[3] : NULL, &out, err), &out, err);
    } else if (str_eq(cmd, "encrypt") && argc > 4) {
        slurp(stdin, &in);
        r = put(pgp_encrypt(in.p, in.n, (const char *const *)v + 4, *v[2] == '-' ? NULL : v[2], *v[3] ? v[3] : NULL, &out, err), &out, err);
    } else if (str_eq(cmd, "p12") && argc > 3 && file(v[2], &in)) r = put(smime_import((u8 *)in.p, in.n, v[3], err), &out, err);
    else if (str_eq(cmd, "smime-sign") && argc > 2) { slurp(stdin, &in); r = put(smime_sign(in.p, in.n, v[2], &out, err), &out, err); }
    else if (str_eq(cmd, "smime-encrypt") && argc > 2) { slurp(stdin, &in); r = put(smime_encrypt(in.p, in.n, (const char *const *)v + 2, &out, err), &out, err); }
    buf_free(&in);
    buf_free(&out);
    return r;
}
