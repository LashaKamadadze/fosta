// uses: base/base.c crypto/x509.c crypto/hash.c crypto/curve.c crypto/rsa.c crypto/base64.c crypto/aead.c
// Certificates: chains good and bad, made here and by openssl; openssl verify as a second opinion.
#include "net/pki.h"
#include "steady.h"
#include <sys/wait.h>

static Key ed, p256, p384, rootk, root2k, inter, inter2, bad;
static const char *openssl;
static Buf roots_pem;

static void trust(const Buf *c) { pem_add(&roots_pem, c); }

// ── Chains ──────────────────────────────────────────────────────
#define HOST "mail.example.com"
enum { SHUFFLE = 1, DUPLICATE = 2, JUNK = 4, FLIP_SIG = 8, FLIP_TBS = 16, CUT = 32, OPENSSL_DIFFERS = 64, FLIP_INTER = 128 };
typedef struct {
    const char *what, *host, *expect; // expect NULL: must pass, else a part of the message
    int flags;
    Spec chain[4]; // chain[0] is the server's; the root is trusted beforehand
} Case;
#define LEAF .subject = "leaf", .issuer = "Inter", .key = &p256, .by = &inter
#define INTER .subject = "Inter", .issuer = "Root", .key = &inter, .by = &rootk, .ca = true
#define KU_CA (KU_CERTS | KU_CRL)
static const Case CASES[] = {
    {"plain chain", HOST, NULL, 0, {{LEAF, .san = HOST, .eku = "sc", .ku = KU_SIGN}, {INTER, .ku = KU_CA}}},
    {"P-384 key and Ed25519 key", HOST, NULL, 0, {{.subject = "leaf", .issuer = "Inter2", .key = &ed, .by = &inter2, .san = HOST}, {.subject = "Inter2", .issuer = "Root", .key = &inter2, .by = &rootk, .ca = true}}},
    {"straight from the root", HOST, NULL, 0, {{.subject = "leaf", .issuer = "Root", .key = &p256, .by = &rootk, .san = HOST}}},
    {"any order, repeats, junk", HOST, NULL, SHUFFLE | DUPLICATE | JUNK, {{LEAF, .san = HOST}, {INTER}, {.subject = "Other", .issuer = "Else", .key = &bad, .by = &bad, .ca = true}}},
    {"two intermediates", HOST, NULL, SHUFFLE, {{.subject = "leaf", .issuer = "Inter2", .key = &p256, .by = &inter2, .san = HOST}, {.subject = "Inter2", .issuer = "Inter", .key = &inter2, .by = &inter, .ca = true, .path_len = 1}, {INTER, .path_len = 2}}},
    {"second way when the first has expired", HOST, NULL, 0, {{LEAF, .san = HOST}, {INTER, .from = -90, .to = -30}, {INTER}}},
    {"second issuer of the same name", HOST, NULL, 0, {{LEAF, .san = HOST}, {.subject = "Inter", .issuer = "Root", .key = &inter2, .by = &rootk, .ca = true}, {INTER}}},
    {"wildcard", HOST, NULL, 0, {{LEAF, .san = "*.example.com"}, {INTER}}},
    {"second name, other case", "MAIL.Example.com.", NULL, 0, {{LEAF, .san = "a.example Mail.example.COM"}, {INTER}}},
    {"IPv4 address", "10.1.2.3", NULL, 0, {{LEAF, .san = HOST " 10.1.2.3"}, {INTER}}},
    {"IPv6 address", "2001:db8::7", NULL, 0, {{LEAF, .san = "2001:db8:0::7"}, {INTER}}},
    {"name in Georgian", "ფოსტა.გე", NULL, 0, {{LEAF, .san = "xn--lodzmeh.xn--node"}, {INTER}}},
    {"permitted name", HOST, NULL, 0, {{LEAF, .san = HOST}, {INTER, .permit = "example.com example.org", .exclude = "bad.example.com"}}},
    {"permitted address", "10.1.2.3", NULL, 0, {{LEAF, .san = "10.1.2.3"}, {INTER, .permit = "10.0.0.0/8"}}},
    {"permitted directory name", HOST, NULL, 0, {{LEAF, .san = HOST}, {INTER, .permit = "/LEAF"}}},
    {"unknown rule that is not critical", HOST, NULL, 0, {{LEAF, .san = HOST, .unknown_plain = true}, {INTER, .unknown_plain = true}}},
    {"any usage", HOST, NULL, OPENSSL_DIFFERS, {{LEAF, .san = HOST, .eku = "a"}, {INTER}}},
    {"own server's certificate, trusted here", "home.example", NULL, 0, {{.subject = "home", .issuer = "home", .key = &p256, .by = &p256, .san = "home.example", .no_basic = true}}},

    {"expired", HOST, "expired on", 0, {{LEAF, .san = HOST, .from = -90, .to = -1}, {INTER}}},
    {"not valid yet", HOST, "only valid from", 0, {{LEAF, .san = HOST, .from = 2, .to = 90}, {INTER}}},
    {"intermediate expired", HOST, "\"Inter\" expired on", 0, {{LEAF, .san = HOST}, {INTER, .from = -90, .to = -1}}},
    {"root expired", HOST, "\"Old root\" expired", 0, {{.subject = "leaf", .issuer = "Old root", .key = &p256, .by = &root2k, .san = HOST}}},
    {"other host", "mail.example.org", "for " HOST ", not for mail.example.org", 0, {{LEAF, .san = HOST}, {INTER}}},
    {"only a common name", "leaf", "for leaf, not for leaf", OPENSSL_DIFFERS, {{LEAF}, {INTER}}},
    {"wildcard over two labels", "a.b.example.com", "not for", 0, {{LEAF, .san = "*.example.com"}, {INTER}}},
    {"wildcard for the domain itself", "example.com", "not for", 0, {{LEAF, .san = "*.example.com"}, {INTER}}},
    {"wildcard over a whole ending", "example.com", "not for", 0, {{LEAF, .san = "*.com"}, {INTER}}},
    {"wildcard inside a label", HOST, "not for", OPENSSL_DIFFERS, {{LEAF, .san = "m*.example.com"}, {INTER}}},
    {"address as a name", "10.1.2.3", "not for", 0, {{LEAF, .san = "10.1.2.33"}, {INTER}}},
    {"other address", "10.1.2.4", "not for", 0, {{LEAF, .san = "10.1.2.3"}, {INTER}}},
    {"unknown authority", HOST, "issued by \"Nobody\"", 0, {{.subject = "leaf", .issuer = "Nobody", .key = &p256, .by = &bad, .san = HOST}}},
    {"right name, wrong authority", HOST, "does not trust", 0, {{.subject = "leaf", .issuer = "Root", .key = &p256, .by = &bad, .san = HOST}}},
    {"intermediate missing", HOST, "issued by \"Inter\"", 0, {{LEAF, .san = HOST}}},
    {"made by itself", HOST, "made its own", 0, {{.subject = "me", .issuer = "me", .key = &p256, .by = &p256, .san = HOST}}},
    {"circle of authorities", HOST, "does not trust", 0, {{.subject = "leaf", .issuer = "A", .key = &p256, .by = &inter, .san = HOST}, {.subject = "A", .issuer = "B", .key = &inter, .by = &inter2, .ca = true}, {.subject = "B", .issuer = "A", .key = &inter2, .by = &inter, .ca = true}}},
    {"signature changed", HOST, "does not trust", FLIP_SIG, {{LEAF, .san = HOST}, {INTER}}},
    {"content changed", HOST, "", FLIP_TBS, {{LEAF, .san = HOST}, {INTER}}},
    {"intermediate changed", HOST, "does not trust", FLIP_INTER, {{LEAF, .san = HOST}, {INTER}}},
    {"cut short", HOST, "damaged", CUT, {{LEAF, .san = HOST}, {INTER}}},
    {"extension twice", HOST, "damaged", OPENSSL_DIFFERS, {{LEAF, .san = HOST, .twice = true}, {INTER}}},
    {"issuer is no authority", HOST, "not a certificate authority", 0, {{LEAF, .san = HOST}, {.subject = "Inter", .issuer = "Root", .key = &inter, .by = &rootk}}},
    {"issuer does not say", HOST, "not a certificate authority", 0, {{LEAF, .san = HOST}, {.subject = "Inter", .issuer = "Root", .key = &inter, .by = &rootk, .no_basic = true}}},
    {"issuer of version 1", HOST, "not a certificate authority", 0, {{LEAF, .san = HOST}, {.subject = "Inter", .issuer = "Root", .key = &inter, .by = &rootk, .v1 = true}}},
    {"issuer may not sign certificates", HOST, "does not allow it to sign", 0, {{LEAF, .san = HOST}, {INTER, .ku = KU_SIGN | KU_CRL}}},
    {"chain longer than allowed", HOST, "chain this long", 0, {{.subject = "leaf", .issuer = "Inter2", .key = &p256, .by = &inter2, .san = HOST}, {.subject = "Inter2", .issuer = "Inter", .key = &inter2, .by = &inter, .ca = true}, {INTER, .path_len = 1}}},
    {"for clients only", HOST, "not meant for servers", 0, {{LEAF, .san = HOST, .eku = "c"}, {INTER}}},
    {"for mail only", HOST, "not meant for servers", 0, {{LEAF, .san = HOST, .eku = "m"}, {INTER}}},
    {"authority for clients only", HOST, "not meant for servers", 0, {{LEAF, .san = HOST, .eku = "s"}, {INTER, .eku = "c"}}},
    {"key may not sign", HOST, "to sign, which TLS 1.3", OPENSSL_DIFFERS, {{LEAF, .san = HOST, .ku = KU_ENCIPHER}, {INTER}}},
    {"unknown critical rule", HOST, "does not know", 0, {{LEAF, .san = HOST, .unknown_critical = true}, {INTER}}},
    {"unknown critical rule of the authority", HOST, "does not know", 0, {{LEAF, .san = HOST}, {INTER, .unknown_critical = true}}},
    {"name not permitted", HOST, "may not issue", 0, {{LEAF, .san = HOST}, {INTER, .permit = "example.org"}}},
    {"one of the names not permitted", HOST, "may not issue", 0, {{LEAF, .san = HOST " evil.test"}, {INTER, .permit = "example.com"}}},
    {"permitted ending is no label", HOST, "may not issue", 0, {{LEAF, .san = HOST}, {INTER, .permit = "ample.com"}}},
    {"name excluded", HOST, "may not issue", 0, {{LEAF, .san = HOST}, {INTER, .exclude = "example.com"}}},
    {"wildcard over an excluded name", HOST, "may not issue", OPENSSL_DIFFERS, {{LEAF, .san = "*.example.com"}, {INTER, .exclude = "secret.example.com"}}},
    {"address not permitted", "10.1.2.3", "may not issue", 0, {{LEAF, .san = "10.1.2.3"}, {INTER, .permit = "10.2.0.0/16"}}},
    {"directory name excluded", HOST, "may not issue", 0, {{LEAF, .san = HOST}, {INTER, .exclude = "/leaf"}}},
    {"rule from further up", HOST, "may not issue", 0, {{.subject = "leaf", .issuer = "Inter2", .key = &p256, .by = &inter2, .san = HOST}, {.subject = "Inter2", .issuer = "Inter", .key = &inter2, .by = &inter, .ca = true}, {INTER, .permit = "example.org"}}},
};

static int run_openssl(const char *host, const Buf *c, int n) {
    Buf rest = {0}, leaf = {0};
    for (int i = 1; i < n; i++) pem_add(&rest, &c[i]);
    pem_add(&leaf, &c[0]);
    write_file(work_file("leaf.pem"), leaf.p, leaf.n, 0600);
    write_file(work_file("rest.pem"), rest.p ? rest.p : "", rest.n, 0600);
    char cmd[1024], ascii[256];
    u8 a[16];
    host_ascii(host, ascii);
    snprintf(cmd, sizeof cmd, "%s verify -no-CApath -no-CAstore -CAfile %s/roots.pem -untrusted %s/rest.pem -purpose sslserver %s %s %s/leaf.pem >/dev/null 2>&1",
             openssl, work, work, host_address(ascii, a) ? "-verify_ip" : "-verify_hostname", ascii, work);
    if (!n || !rest.n) { char *u = strstr(cmd, "-untrusted"); memset(u, ' ', strcspn(u + 11, " ") + 11); }
    buf_free(&rest);
    buf_free(&leaf);
    int r = system(cmd);
    return WIFEXITED(r) && WEXITSTATUS(r) == 0;
}
static void test_chains(void) {
    int asked = 0;
    for (int i = 0; i < COUNT(CASES); i++) {
        const Case *k = &CASES[i];
        Buf c[10] = {0};
        int n = 0;
        while (n < 4 && k->chain[n].subject) { c[n] = cert_make(&k->chain[n]); n++; }
        if (str_eq(k->chain[0].subject, "home")) { buf_free(&c[0]); Map m = map_file(work_file("home.der")); buf_add(&c[0], m.p, m.n); unmap(m); }
        if (k->flags & FLIP_SIG) c[0].p[c[0].n - 1] ^= 1;
        if (k->flags & FLIP_TBS) { char *s = memmem(c[0].p, c[0].n, "\x55\x04\x03", 3); s = memmem(s + 3, 200, "leaf", 4); *s = 'L' + 1; }
        if (k->flags & FLIP_INTER) c[1].p[c[1].n - 1] ^= 1;
        if (k->flags & CUT) c[0].n -= 3;
        if (k->flags & DUPLICATE) { buf_add(&c[n], c[0].p, c[0].n); buf_add(&c[n + 1], c[1].p, c[1].n); n += 2; }
        if (k->flags & SHUFFLE) for (int a = 1, b = n - 1; a < b; a++, b--) { Buf t = c[a]; c[a] = c[b]; c[b] = t; }
        if (openssl && !(k->flags & (OPENSSL_DIFFERS | CUT))) {
            asked++;
            int theirs = run_openssl(k->host, c, n);
            CHECK(theirs == !k->expect, "%s: openssl says %d", k->what, theirs);
        }
        if (k->flags & JUNK) { buf_add(&c[n], "\x30\x82\xFF\xFFgarbage", 11); buf_add(&c[n + 1], "", 0); n += 2; }
        Der d[10];
        for (int j = 0; j < n; j++) d[j] = (Der){(const u8 *)c[j].p, c[j].n};
        const char *err = cert_check(d, n, k->host, time(NULL));
        if (!k->expect) CHECK(!err, "%s: %s", k->what, err);
        else CHECK(err && strstr(err, k->expect), "%s: %s", k->what, err ? err : "accepted");
        for (int j = 0; j < n; j++) buf_free(&c[j]);
    }
    printf("%d chains, %d of them also shown to openssl\n", COUNT(CASES), asked);
    CHECK(cert_check(NULL, 0, HOST, time(NULL)));
}
static void test_mail_purpose(void) {
    Buf c[2] = {cert_make(&(Spec){LEAF, .san = "@nino@example.com", .eku = "m", .ku = KU_SIGN}), cert_make(&(Spec){INTER, .permit = "@example.com"})};
    Der d[2] = {{(u8 *)c[0].p, c[0].n}, {(u8 *)c[1].p, c[1].n}};
    const char *err = cert_check(d, 2, NULL, time(NULL));
    CHECK(!err, "%s", err);
    buf_free(&c[1]);
    c[1] = cert_make(&(Spec){INTER, .permit = "@.example.com"});
    d[1] = (Der){(u8 *)c[1].p, c[1].n};
    CHECK(cert_check(d, 2, NULL, time(NULL)));
    buf_free(&c[0]);
    c[0] = cert_make(&(Spec){LEAF, .san = "@nino@example.com", .eku = "s"});
    d[0] = (Der){(u8 *)c[0].p, c[0].n};
    CHECK(cert_check(d, 1, NULL, time(NULL)));
    buf_free(&c[0]);
    buf_free(&c[1]);
}
// A crowd of authorities with the same name and wrong keys must not cost much time
static void test_crowd(void) {
    enum { N = 60 };
    Buf c[N];
    Der d[N];
    c[0] = cert_make(&(Spec){.subject = "leaf", .issuer = "X", .key = &p256, .by = &inter, .san = HOST});
    for (int i = 1; i < N; i++) c[i] = cert_make(&(Spec){.subject = "X", .issuer = "X", .key = i % 2 ? &inter : &inter2, .by = &inter, .ca = true, .from = -i - 1, .to = 90});
    for (int i = 0; i < N; i++) d[i] = (Der){(u8 *)c[i].p, c[i].n};
    clock_t t = clock(); // of this process: the machine may be busy with other things
    CHECK(cert_check(d, N, HOST, time(NULL)));
    double used = (double)(clock() - t) / CLOCKS_PER_SEC;
    CHECK(used < 5 || used < 5 * tired(), "%.2f s", used);
    printf("%d authorities of one name: %.2f s\n", N - 1, used);
    for (int i = 0; i < N; i++) buf_free(&c[i]);
}

// ── Everything openssl can sign with ────────────────────────────
static void test_openssl_algorithms(void) {
    static const struct { const char *key, *sign; bool ok; } T[] = {
        {"-newkey rsa:2048", "-sha256", true}, {"-newkey rsa:3000", "-sha384", true}, {"-newkey rsa:2048", "-sha512", true},
        {"-newkey rsa:2048", "-sha256 -sigopt rsa_padding_mode:pss -sigopt rsa_pss_saltlen:32", true},
        {"-newkey rsa:2048", "-sha512 -sigopt rsa_padding_mode:pss -sigopt rsa_pss_saltlen:64", true},
        {"-newkey rsa-pss -pkeyopt rsa_keygen_bits:2048", "-sha256 -sigopt rsa_pss_saltlen:32", true},
        {"-newkey ec -pkeyopt ec_paramgen_curve:P-256", "-sha256", true}, {"-newkey ec -pkeyopt ec_paramgen_curve:P-256", "-sha384", true},
        {"-newkey ec -pkeyopt ec_paramgen_curve:P-384", "-sha384", true}, {"-newkey ec -pkeyopt ec_paramgen_curve:P-384", "-sha256", true},
        {"-newkey ed25519", "", true},
        {"-newkey rsa:2048", "-sha1", false}, {"-newkey rsa:2048", "-md5", false}, {"-newkey rsa:1024", "-sha256", false},
        {"-newkey ec -pkeyopt ec_paramgen_curve:P-521", "-sha512", false},
        {"-newkey rsa:2048", "-sha256 -sigopt rsa_padding_mode:pss -sigopt rsa_pss_saltlen:20", true},
    };
    for (int i = 0; i < COUNT(T); i++) {
        char cmd[1024];
        snprintf(cmd, sizeof cmd, "cd %s && %s req -x509 -nodes %s %s -keyout k.pem -out c.pem -days 30 -subj '/O=Test/CN=alg' -addext subjectAltName=DNS:alg.example 2>/dev/null",
                 work, openssl, T[i].key, T[i].sign);
        if (system(cmd)) { printf("openssl refuses %s %s\n", T[i].key, T[i].sign); continue; }
        Buf pem = {0}, der = {0};
        read_file(work_file("c.pem"), &pem);
        const char *p = pem.p;
        Cert c;
        CHECK(pem_next(&p, pem.p + pem.n, "CERTIFICATE", &der));
        CHECK(cert_parse((u8 *)der.p, der.n, &c), "%s %s", T[i].key, T[i].sign);
        Der d = {(u8 *)der.p, der.n};
        const char *err = cert_check(&d, 1, "alg.example", time(NULL));
        bool sig = cert_verify_sig(&c, &c), self = err && strstr(err, "made its own");
        CHECK((sig && self) == T[i].ok, "%s %s: signature %d, %s", T[i].key, T[i].sign, sig, err);
        CHECK(str_eq(c.name, "alg") && cert_matches_host(&c, "alg.example"));
        der.p[der.n - 2] ^= 4;
        CHECK(!cert_parse((u8 *)der.p, der.n, &c) || !cert_verify_sig(&c, &c));
        buf_free(&pem);
        buf_free(&der);
    }
}

// ── Names, PEM, DER ─────────────────────────────────────────────
static void test_names(void) {
    static const struct { const char *in, *out; } T[] = {
        {"Example.COM", "example.com"}, {"example.com.", "example.com"}, {"bücher.example", "xn--bcher-kva.example"},
        {"BÜCHER.example", "xn--bcher-kva.example"}, {"例え。テスト", "xn--r8jz45g.xn--zckzah"}, {"faß.de", "xn--fa-hia.de"},
        {"пример.испытание", "xn--e1afmkfd.xn--80akhbyknj4f"}, {"ليهمابتكلموشعربي؟.x", "xn--egbpdaj6bu4bxfgehfvwxn.x"},
        {"他们为什么不说中文.x", "xn--ihqwcrb4cv8a8dqg056pqjye.x"}, {"3年b組金八先生.x", "xn--3b-ww4c5e180e575a65lsy2b.x"},
        {"ｅｘａｍｐｌｅ.com", "example.com"}, {"a_b._tcp.example", "a_b._tcp.example"}, {"192.168.0.1", "192.168.0.1"},
        {"[2001:DB8::1]", "2001:db8::1"}, {"::1", "::1"},
        {"", NULL}, {".", NULL}, {"a..b", NULL}, {".a", NULL}, {"a b", NULL}, {"a/b", NULL}, {"a\nb", NULL}, {"a%b", NULL}, {"a:b", NULL},
        {"a\xE2\x80\x8B" "b.com", NULL}, {"1.2.3.4.5", NULL}, {"1.2.3", NULL}, {"\xFF.com", NULL},
        {"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa.com", NULL},
    };
    for (int i = 0; i < COUNT(T); i++) {
        char out[256] = "";
        bool ok = host_ascii(T[i].in, out);
        CHECK(ok == !!T[i].out && (!ok || str_eq(out, T[i].out)), "%s: %s", T[i].in, ok ? out : "refused");
    }
}
static void test_der(void) {
    static const struct { const char *s; size_t n; bool ok; } T[] = {
        {"\x04\x01x", 3, true}, {"\x04\x00", 2, true}, {"\x04\x02x", 3, false}, {"\x04", 1, false}, {"", 0, false},
        {"\x04\x80x\0\0", 5, false}, {"\x04\x81\x01x", 4, false}, {"\x04\x82\x00\x80", 4, false}, {"\x1f\x81\x01\x00", 4, false},
        {"\x04\x84\xff\xff\xff\xff", 6, false}, {"\x04\x89\1\1\1\1\1\1\1\1\1", 11, false}, {"\0\0", 2, false},
    };
    for (int i = 0; i < COUNT(T); i++) {
        Der d = {(const u8 *)T[i].s, T[i].n};
        DerItem it;
        CHECK(der_next(&d, &it) == T[i].ok, "case %d", i);
    }
    // Every shorter version of a good certificate is refused, and no change of one byte goes unnoticed
    Buf c = cert_make(&(Spec){LEAF, .san = HOST, .eku = "s", .ku = KU_SIGN, .permit = "a.b", .exclude = "/x"}), ca = cert_make(&(Spec){INTER});
    Cert x, i2;
    CHECK(cert_parse((u8 *)ca.p, ca.n, &i2));
    for (size_t n = 0; n < c.n; n++) {
        u8 *cut = xmalloc(n);
        memcpy(cut, c.p, n);
        CHECK(!cert_parse(cut, n, &x), "%zu", n);
        free(cut);
    }
    for (size_t i = 0; i < c.n; i++) {
        c.p[i] ^= (char)(1 << i % 8);
        if (i % 7 == 0 || i > c.n - 80) CHECK(!cert_parse((u8 *)c.p, c.n, &x) || !cert_verify_sig(&x, &i2), "byte %zu", i);
        else cert_parse((u8 *)c.p, c.n, &x);
        c.p[i] ^= (char)(1 << i % 8);
    }
    CHECK(cert_parse((u8 *)c.p, c.n, &x) && cert_verify_sig(&x, &i2));
    buf_free(&c);
    buf_free(&ca);
}
static void test_pem(void) {
    const char s[] = "text\n-----BEGIN A-----\nAQID\n-----END A-----\n-----BEGIN B-----\nAQ\n-----END A-----\n-----BEGIN C-----\r\nBAUG\r\n-----END C-----";
    const char *p = s, *end = s + sizeof s - 1;
    Buf d = {0};
    CHECK(pem_next(&p, end, NULL, &d) && d.n == 3 && d.p[0] == 1);
    CHECK(pem_next(&p, end, NULL, &d) && d.n == 3 && d.p[0] == 4);
    CHECK(!pem_next(&p, end, NULL, &d) && p == end);
    p = s;
    CHECK(pem_next(&p, end, "C", &d) && d.p[0] == 4);
    buf_free(&d);
}
static void test_system_roots(void) { // the real bundle, where there is one
    Buf pem = {0}, der = {0};
    int n = 0, good = 0, self = 0;
    if (!read_file("/etc/ssl/certs/ca-certificates.crt", &pem)) return;
    const char *p = pem.p;
    while (pem_next(&p, pem.p + pem.n, "CERTIFICATE", &der)) {
        Cert c;
        n++;
        if (!cert_parse((u8 *)der.p, der.n, &c)) continue;
        good++;
        self += cert_verify_sig(&c, &c);
    }
    printf("system roots: %d, %d readable, %d with a signature of their own that checks\n", n, good, self);
    CHECK(good == n);
    buf_free(&pem);
    buf_free(&der);
}
static void test_random_damage(void) {
    Buf c = cert_make(&(Spec){INTER, .san = HOST " 1.2.3.4 @a@b.c", .permit = "a.b 10.0.0.0/8 /x @c", .exclude = "/y b", .eku = "sm", .ku = KU_CA});
    Cert x;
    for (int i = 0; i < 30000; i++) {
        u8 r[8];
        random_bytes(r, 8);
        Buf d = {0};
        buf_add(&d, c.p, c.n);
        for (int k = 0; k <= r[0] % 4; k++) { u8 q[3]; random_bytes(q, 3); d.p[(q[0] | q[1] << 8) % d.n] = (char)q[2]; }
        if (cert_parse((u8 *)d.p, d.n, &x)) {
            Der l[2] = {{(u8 *)d.p, d.n}, {(u8 *)c.p, c.n}};
            if (i % 50 == 0) cert_check(l, 2, HOST, time(NULL));
            cert_matches_host(&x, HOST);
        }
        buf_free(&d);
    }
    buf_free(&c);
}

// ── What a server brings along about its certificate ────────────
static const char *say_staple(const Buf *leaf, const Buf *inter_, const Buf *staple, i64 now, int *why) {
    Der chain[2] = {{(const u8 *)leaf->p, leaf->n}, {(const u8 *)inter_->p, inter_->n}};
    i64 until;
    *why = 0;
    const char *no = cert_check_stapled(chain, 2, (Der){staple ? (const u8 *)staple->p : NULL, staple ? staple->n : 0}, HOST, now, why, &until);
    CHECK(!until || (!no && until > now - 700), "good until %lld", (long long)(until - now));
    return no;
}
static void test_staple(void) {
    i64 now = time(NULL);
    int why;
    Buf ca = cert_make(&(Spec){INTER, .ku = KU_CA}), leaf = cert_make(&(Spec){LEAF, .san = HOST, .eku = "s"}), must = cert_make(&(Spec){LEAF, .san = HOST, .must_staple = true}),
        judge = cert_make(&(Spec){.subject = "Judge", .issuer = "Inter", .key = &ed, .by = &inter, .eku = "o"}),
        any = cert_make(&(Spec){.subject = "Judge", .issuer = "Inter", .key = &ed, .by = &inter, .eku = "a"}),           // "any" is not enough
        server = cert_make(&(Spec){.subject = "Judge", .issuer = "Inter", .key = &ed, .by = &inter, .eku = "s"}),
        old = cert_make(&(Spec){.subject = "Judge", .issuer = "Inter", .key = &ed, .by = &inter, .eku = "o", .from = -90, .to = -3}),
        stranger = cert_make(&(Spec){.subject = "Judge", .issuer = "Inter", .key = &ed, .by = &bad, .eku = "o"}),        // says so itself
        uncle = cert_make(&(Spec){.subject = "Judge", .issuer = "Root", .key = &ed, .by = &rootk, .eku = "o"});          // of another authority
    enum { GOOD, REVOKED, NOTHING };
    const struct { const char *what; Answer a; int says; } T[] = {
        {"by the authority", {.from = -1, .to = 24}, GOOD}, {"with SHA-256", {.from = -1, .to = 24, .hash = 256, .by_key = true}, GOOD},
        {"by its speaker", {.from = -1, .to = 24, .by = &ed, .with = {&judge}}, GOOD}, {"the speaker comes third", {.from = -1, .to = 24, .by = &ed, .with = {&any, &stranger, &judge}}, GOOD},
        {"without an end", {.from = -1, .to = -9999}, GOOD}, {"without an end, and old", {.from = -24 * 9, .to = -9999}, NOTHING},
        {"revoked", {.from = -1, .to = 24, .status = 1}, REVOKED}, {"revoked, by the speaker", {.from = -1, .to = 24, .status = 1, .by = &ed, .with = {&judge}}, REVOKED},
        {"revoked, and old", {.from = -240, .to = -100, .status = 1}, REVOKED},
        {"unknown", {.from = -1, .to = 24, .status = 2}, NOTHING}, {"out of date", {.from = -48, .to = -1}, NOTHING}, {"from the future", {.from = 5, .to = 24}, NOTHING},
        {"ends before it begins", {.from = -1, .to = -2}, NOTHING}, {"another certificate", {.from = -1, .to = 24, .other_serial = true}, NOTHING},
        {"another one is revoked", {.from = -1, .to = 24, .other_serial = true, .status = 1}, NOTHING},
        {"altered", {.from = -1, .to = 24, .damaged = true}, NOTHING}, {"revoked, altered", {.from = -1, .to = 24, .status = 1, .damaged = true}, NOTHING},
        {"signed by the server itself", {.from = -1, .to = 24, .by = &p256}, NOTHING}, {"revoked by a stranger", {.from = -1, .to = 24, .status = 1, .by = &bad}, NOTHING},
        {"a speaker for anything", {.from = -1, .to = 24, .by = &ed, .with = {&any}}, NOTHING}, {"a server speaks", {.from = -1, .to = 24, .by = &ed, .with = {&server}}, NOTHING},
        {"an expired speaker", {.from = -1, .to = 24, .by = &ed, .with = {&old}}, NOTHING}, {"a speaker nobody named", {.from = -1, .to = 24, .by = &ed, .with = {&stranger}}, NOTHING},
        {"the speaker of another authority", {.from = -1, .to = 24, .by = &ed, .with = {&uncle}}, NOTHING}, {"a speaker who is not there", {.from = -1, .to = 24, .by = &ed}, NOTHING},
        {"a rule nobody knows", {.from = -1, .to = 24, .critical = true}, NOTHING}, {"a rule nobody knows, inside", {.from = -1, .to = 24, .critical_one = true}, NOTHING},
        {"try later", {.refuses = 3}, NOTHING},
    };
    for (int i = 0; i < COUNT(T); i++)
        for (int m = 0; m < 2; m++) { // a certificate that does not ask for an answer, and one that does
            Answer a = T[i].a;
            a.of = m ? &must : &leaf; a.issuer = &ca;
            if (!a.by) a.by = &inter;
            Buf s = answer_make(&a);
            const char *no = say_staple(a.of, &ca, &s, now, &why);
            if (T[i].says == REVOKED) CHECK(no && why == 44 && strstr(no, "has been revoked by the authority \"Inter\""), "%s: %s", T[i].what, no ? no : "accepted");
            else if (T[i].says == NOTHING && m) CHECK(no && why == 113 && strstr(no, "fresh proof"), "%s, asked for: %s", T[i].what, no ? no : "accepted");
            else CHECK(!no, "%s: %s", T[i].what, no);
            for (size_t cut = 0; cut < s.n; cut += 1 + cut / 40) { // cut short, or with one byte changed, a good one never becomes a revoked one, nor the other way round
                Buf c = {0};
                buf_add(&c, s.p, cut);
                no = say_staple(a.of, &ca, &c, now, &why);
                CHECK(m ? no && why == 113 : !no, "%s cut at %zu: %s", T[i].what, cut, no ? no : "accepted");
                c.n = 0;
                buf_add(&c, s.p, s.n);
                c.p[cut] ^= (char)(1 << cut % 8);
                no = say_staple(a.of, &ca, &c, now, &why);
                CHECK(T[i].says == REVOKED ? !no || why == 44 || (m && why == 113) : m ? T[i].says == GOOD ? !no || why == 113 : no && why == 113 : !no, "%s changed at %zu: %s", T[i].what, cut, no ? no : "accepted");
                buf_free(&c);
            }
            buf_free(&s);
        }
    const char *no = say_staple(&must, &ca, NULL, now, &why);
    CHECK(no && why == 113 && strstr(no, "OCSP stapling"));
    CHECK(!say_staple(&leaf, &ca, NULL, now, &why));
    // For a certificate that is trusted by name on this computer nobody else has a say
    Buf home = {0};
    read_file(work_file("home.der"), &home);
    i64 until;
    CHECK(!cert_check_stapled(&(Der){(const u8 *)home.p, home.n}, 1, (Der){(const u8 *)leaf.p, leaf.n}, "home.example", now, &why, &until));
    Buf *all[] = {&ca, &leaf, &must, &judge, &any, &server, &old, &stranger, &uncle, &home};
    for (int i = 0; i < COUNT(all); i++) buf_free(all[i]);
}
static void test_openssl_staple(void) { // answers written by openssl's own responder
    static const struct { const char *what, *key, *args; bool own, revoked; Staple says; } T[] = {
        {"good, by the authority", "rsa:2048", "-ndays 3", true, false, STAPLE_GOOD}, {"revoked, by the authority", "rsa:2048", "-ndays 3", true, true, STAPLE_REVOKED},
        {"good, by a speaker", "rsa:2048", "-ndays 3 -resp_key_id", false, false, STAPLE_GOOD}, {"revoked, by a speaker", "rsa:3072", "-ndays 3 -rmd sha384", false, true, STAPLE_REVOKED},
        {"good, P-256", "ec -pkeyopt ec_paramgen_curve:P-256", "-ndays 3", false, false, STAPLE_GOOD}, {"good, P-384", "ec -pkeyopt ec_paramgen_curve:P-384", "-nmin 90 -rmd sha384", true, false, STAPLE_GOOD},
        {"PSS", "rsa:2048", "-ndays 3 -rsigopt rsa_padding_mode:pss", true, false, STAPLE_GOOD}, {"no end", "rsa:2048", "", true, false, STAPLE_GOOD},
        {"signed with SHA-1", "rsa:2048", "-ndays 3 -rmd sha1", true, true, STAPLE_NONE}, {"the speaker's certificate is missing", "rsa:2048", "-ndays 3 -resp_no_certs", false, true, STAPLE_NONE},
    };
    for (int i = 0; i < COUNT(T); i++) {
        char cmd[3000], day_[20];
        time_t t = time(NULL) - 86400;
        strftime(day_, sizeof day_, "%y%m%d%H%M%SZ", gmtime(&t));
        snprintf(cmd, sizeof cmd, "cd %s && exec 2>ocsp.log && %s req -x509 -nodes -newkey %s -keyout oa.key -out oa.pem -days 9 -subj /CN=authority && "
                 "%s req -x509 -nodes -newkey rsa:2048 -keyout os.key -out os.pem -days 9 -subj /CN=server -CA oa.pem -CAkey oa.key -set_serial 0x00c0ffee0042 -addext basicConstraints=CA:false && "
                 "%s req -x509 -nodes -newkey %s -keyout oj.key -out oj.pem -days 9 -subj /CN=speaker -CA oa.pem -CAkey oa.key -addext basicConstraints=CA:false -addext extendedKeyUsage=OCSPSigning && "
                 "printf '%s\\t350101000000Z\\t%s\\tC0FFEE0042\\tunknown\\t/CN=server\\n' >index.txt && "
                 "%s ocsp -issuer oa.pem -cert os.pem -reqout o.req && %s ocsp -index index.txt -CA oa.pem -rsigner %s.pem -rkey %s.key -reqin o.req -respout o.resp %s && "
                 "%s x509 -in oa.pem -outform der -out oa.der && %s x509 -in os.pem -outform der -out os.der",
                 work, openssl, T[i].key, openssl, openssl, T[i].key, T[i].revoked ? "R" : "V", T[i].revoked ? day_ : "", openssl, openssl, T[i].own ? "oa" : "oj", T[i].own ? "oa" : "oj", T[i].args, openssl, openssl);
        if (system(cmd)) { CHECK(false, "openssl made no answer: %s", T[i].what); continue; }
        Buf r = {0}, a = {0}, s = {0};
        read_file(work_file("o.resp"), &r); read_file(work_file("oa.der"), &a); read_file(work_file("os.der"), &s);
        Cert ca, leaf;
        i64 until, now = time(NULL);
        CHECK(cert_parse((const u8 *)a.p, a.n, &ca) && cert_parse((const u8 *)s.p, s.n, &leaf));
        Staple said = staple_read((Der){(const u8 *)r.p, r.n}, &leaf, &ca, now, &until);
        CHECK(said == T[i].says && !!until == (said == STAPLE_GOOD), "%s: %d", T[i].what, said);
        if (said == STAPLE_GOOD) CHECK(staple_read((Der){(const u8 *)r.p, r.n}, &leaf, &ca, now + 8 * 86400, &until) == STAPLE_NONE, "%s: still good after 8 days", T[i].what);
        CHECK(staple_read((Der){(const u8 *)r.p, r.n}, &ca, &ca, now, &until) == STAPLE_NONE);
        buf_free(&r); buf_free(&a); buf_free(&s);
    }
}
int main(void) {
    work_begin();
    ed = key_new(PK_ED25519); p256 = key_new(PK_P256); p384 = key_new(PK_P384);
    rootk = key_new(PK_P384); root2k = key_new(PK_P256); inter = key_new(PK_P256); inter2 = key_new(PK_P384); bad = key_new(PK_ED25519);
    Buf r1 = cert_make(&(Spec){.subject = "Root", .issuer = "Root", .key = &rootk, .by = &rootk, .ca = true, .ku = KU_CA});
    Buf r2 = cert_make(&(Spec){.subject = "Old root", .issuer = "Old root", .key = &root2k, .by = &root2k, .ca = true, .from = -900, .to = -3});
    Buf r3 = cert_make(&(Spec){.subject = "home", .issuer = "home", .key = &p256, .by = &p256, .san = "home.example", .no_basic = true});
    trust(&r1);
    trust(&r2);
    trust(&r3);
    write_file(work_file("roots.pem"), roots_pem.p, roots_pem.n, 0600);
    write_file(work_file("home.der"), r3.p, r3.n, 0600);
    setenv("SSL_CERT_FILE", work_file("roots.pem"), 1);
    openssl = find_tool("openssl", "openssl.bin");
    if (!openssl) puts("no openssl: skipping its part");
    CHECK(cert_roots() == 3);
    test_chains();
    test_mail_purpose();
    test_crowd();
    test_names();
    test_der();
    test_pem();
    test_system_roots();
    test_random_damage();
    test_staple();
    if (openssl) test_openssl_algorithms(), test_openssl_staple();
    buf_free(&r1);
    buf_free(&r2);
    buf_free(&r3);
    buf_free(&roots_pem);
    work_end();
    printf("%d checks, %d failed\n", checks, failures);
    return failures > 0;
}
