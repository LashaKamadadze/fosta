// uses: base/base.c crypto/hash.c crypto/curve.c crypto/rsa.c crypto/base64.c crypto/aead.c
// Certificate paths of x509-limbo and BetterTLS, and the letters of NIST's PKITS. With file names: runs those files instead (tests/crypto/make_paths.py).
#include "../src/crypto/x509.c" // whole: every case has roots of its own

static const char kept[] = {
#embed "crypto/paths.txt"
};
// Where we answer otherwise than the suite, on purpose or not: each with its reason
static const struct { const char *id, *reason; } DIFFERS[] = {
#include "crypto/paths_differ.h"
};

enum { KNOWN = 45 }; // of those in paths.txt

typedef Vec(Buf) Certs;
static Der cert_at(const Certs *c, const char *s) {
    long i = strtol(s, NULL, 10);
    if (i < 0 || i >= c->n) die("no certificate %ld", i);
    return (Der){(const u8 *)c->v[i].p, c->v[i].n};
}
static void set_roots(const Certs *c, const char *list) {
    roots.n = 0;
    for (const char *s = list; *s != '-' && *s; s += strcspn(s, ","), s += *s == ',') {
        Root r = {0};
        Der d = cert_at(c, s);
        if (!cert_parse(d.p, d.n, &r.c)) continue;
        r.key = name_key(r.c.subject);
        vec_push(&roots, r);
    }
    if (roots.n) qsort(roots.v, (size_t)roots.n, sizeof *roots.v, by_key);
}
static void nothing(void) {}
static int run(const char *text, size_t size, const char *what, bool all, int *count, int *known) {
    Certs certs = {0};
    int bad = 0;
    for (const char *p = text, *end = text + size, *nl; p < end; p = nl + 1) {
        nl = memchr(p, '\n', (size_t)(end - p));
        if (!nl) nl = end;
        if (nl - p > 5 && !memcmp(p, "cert ", 5)) {
            Buf b = {0};
            if (!base64_decode(p + 5, (size_t)(nl - p - 5), &b)) die("%s: a certificate that is no base64", what);
            vec_push(&certs, b);
        }
        if (nl - p < 5 || memcmp(p, "case ", 5)) continue;
        char *l = xstrndup(p + 5, (size_t)(nl - p - 5)), *f[7], *at = l;
        for (int i = 0; i < 7; i++) if (!(f[i] = strsep(&at, " "))) die("%s: a case that is cut off", what);
        Der chain[MAX_POOL * 4];
        int n = 0, why = 0;
        chain[n++] = cert_at(&certs, f[4]);
        for (const char *s = f[6]; *s != '-' && *s && n < COUNT(chain); s += strcspn(s, ","), s += *s == ',') chain[n++] = cert_at(&certs, s);
        set_roots(&certs, f[5]);
        char host[256];
        snprintf(host, sizeof host, "%s", f[3]);
        Cert c;
        DerItem it;
        if (str_eq(host, "-") && cert_parse(chain[0].p, chain[0].n, &c)) // the suite asks for no name: then for the one it has
            for (Der d = c.san; d.n && der_next(&d, &it);) if (it.tag == 0x82) { snprintf(host, sizeof host, "%.*s", (int)it.body.n, (const char *)it.body.p); break; }
        i64 now = strtoll(f[2], NULL, 10);
        const char *no = cert_check_why(chain, n, str_eq(host, "@") ? NULL : host, now ? now : time(NULL), &why);
        bool good = *f[1] == '1';
        ++*count;
        if (good != !no) {
            const char *reason = NULL;
            for (int i = 0; i < COUNT(DIFFERS); i++) {
                size_t k = strlen(DIFFERS[i].id);
                if (!strncmp(f[0], DIFFERS[i].id, k) && (!f[0][k] || DIFFERS[i].id[k - 1] == ':')) reason = DIFFERS[i].reason;
            }
            if (reason) ++*known; else bad++;
            if (!reason || all) printf("%s %s: %s%s%s\n", reason ? "known  " : "DIFFERS", f[0], no ? "refused: " : "accepted", no ? no : "", reason ? reason : "");
        }
        free(l);
    }
    for (int i = 0; i < certs.n; i++) buf_free(&certs.v[i]);
    vec_free(&certs);
    return bad;
}
int main(int argc, char **argv) {
    pthread_once(&roots_once, nothing); // never those of this computer
    int bad = 0, count = 0, known = 0;
    if (argc < 2) bad = run(kept, sizeof kept, "paths.txt", false, &count, &known);
    for (int i = 1; i < argc; i++) {
        Buf b = {0};
        if (!read_file(argv[i], &b)) die("cannot read %s", argv[i]);
        bad += run(b.p, b.n, argv[i], true, &count, &known);
        buf_free(&b);
    }
    vec_free(&roots);
    // Exactly so many: one that begins to hide behind a reason is seen
    if (argc < 2 && known != KNOWN) printf("%d differ for a known reason, not %d: see tests/crypto/paths_differ.h\n", known, KNOWN), bad++;
    printf("%d paths, %d differ for a known reason, %d wrong\n", count, known, bad);
    return bad || !count;
}
