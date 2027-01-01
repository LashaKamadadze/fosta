// For libFuzzer: bash tests/net/fuzz.sh cert|staple|names|tls|record|http|dns|url [seconds]
#include "base/base.h"
#ifdef FUZZ_CERT
#include "crypto/x509.h"
int LLVMFuzzerTestOneInput(const u8 *p, size_t n) {
    Cert a, b;
    Der c[3] = {{p, n}, {p, n}, {p, n}};
    if (n > 4) { // two certificates in one input: a chain
        size_t cut = MIN((size_t)(p[0] << 8 | p[1]), n - 2);
        c[0] = (Der){p + 2, cut};
        c[1] = (Der){p + 2 + cut, n - 2 - cut};
    }
    if (cert_parse(c[0].p, c[0].n, &a)) {
        cert_matches_host(&a, "mail.example.com");
        cert_verify_sig(&a, &a);
        if (cert_parse(c[1].p, c[1].n, &b)) cert_verify_sig(&a, &b);
        cert_check(c, 3, "mail.example.com", a.not_before);
        cert_check(c, 3, NULL, a.not_before);
    }
    cert_parse(p, n, &a);
    return 0;
}
#elif defined FUZZ_STAPLE // an answer about revocation: any bytes, and good ones with some bytes put over them, or left out
#include "pki.h"
int LLVMFuzzerTestOneInput(const u8 *p, size_t n) {
    static Buf cert[3], answers[4];
    static Cert ca, leaf;
    if (!cert[0].n) {
        static Key k[3];
        for (int i = 0; i < 3; i++) k[i] = key_new(i < 2 ? PK_P256 : PK_ED25519);
        cert[0] = cert_make(&(Spec){.subject = "CA", .issuer = "CA", .key = &k[0], .by = &k[0], .ca = true});
        cert[1] = cert_make(&(Spec){.subject = "leaf", .issuer = "CA", .key = &k[1], .by = &k[0], .san = "mail.example.com", .must_staple = true});
        cert[2] = cert_make(&(Spec){.subject = "speaker", .issuer = "CA", .key = &k[2], .by = &k[0], .eku = "o"});
        for (int i = 0; i < 4; i++) answers[i] = answer_make(&(Answer){.of = &cert[1], .issuer = &cert[0], .by = &k[i & 2], .with = {i & 2 ? &cert[2] : NULL}, .status = i & 1, .from = -1, .to = 24, .hash = i & 2 ? 256 : 160});
        if (!cert_parse((u8 *)cert[0].p, cert[0].n, &ca) || !cert_parse((u8 *)cert[1].p, cert[1].n, &leaf)) abort();
        for (int i = 0; i < 4; i++) { i64 until; if (staple_read((Der){(u8 *)answers[i].p, answers[i].n}, &leaf, &ca, time(NULL), &until) != (i & 1 ? STAPLE_REVOKED : STAPLE_GOOD)) abort(); }
    }
    if (!n) return 0;
    i64 until, now = time(NULL);
    if (p[0] & 4) return staple_read((Der){p + 1, n - 1}, &leaf, &ca, now, &until) != STAPLE_NONE ? abort(), 0 : 0; // nobody has signed that
    const Buf *was = &answers[p[0] & 3];
    Buf b = {0};
    buf_add(&b, was->p, was->n);
    for (const u8 *q = p + 1; q + 3 <= p + n && b.n; q += 3) {
        size_t at = (size_t)(q[0] << 8 | q[1]) % b.n;
        if (q[0] & 0x80) memmove(b.p + at, b.p + at + 1, b.n - at - 1), b.n--; else b.p[at] = (char)q[2];
    }
    u8 *exact = xmalloc(b.n); // so that a read beyond the end is seen
    if (b.n) memcpy(exact, b.p, b.n);
    Staple s = staple_read((Der){exact, b.n}, &leaf, &ca, now, &until);
    if (s != STAPLE_NONE && s != (p[0] & 1 ? STAPLE_REVOKED : STAPLE_GOOD)) abort(); // no change turns the one into the other
    if (s == STAPLE_GOOD && until > now + 25 * 3600) abort();
    free(exact);
    buf_free(&b);
    return 0;
}
#elif defined FUZZ_NAMES // the part of path building that signatures normally shield
#include "../../src/crypto/x509.c"
int LLVMFuzzerTestOneInput(const u8 *p, size_t n) {
    if (n < 2) return 0;
    size_t cut = MIN((size_t)p[0], n - 1);
    char s[300];
    snprintf(s, sizeof s, "%.*s", (int)MIN(n, (size_t)290), (const char *)p);
    char out[256];
    if (host_ascii(s, out)) { char again[256]; if (!host_ascii(out, again) || strcmp(out, again)) abort(); }
    const char *q = (const char *)p;
    Buf d = {0};
    while (pem_next(&q, (const char *)p + n, NULL, &d)) {}
    buf_free(&d);
    Cert c = {.subject = {p + 1, 0}, .san = {p + 1 + cut, n - 1 - cut}};
    if (!valid_general_names(c.san)) return 0;
    int budget = MAX_COMPARE;
    constraints_allow((Der){p + 1, cut}, &c, &budget);
    cert_matches_host(&c, "a.example.com");
    return 0;
}
#elif defined FUZZ_TLS // messages as they are after decryption, in any state
#include "../../src/net/tls.c"
static ssize_t none(void *u, void *p, size_t n) { (void)u; (void)p; (void)n; return 0; }
static bool swallow(void *u, const void *p, size_t n) { (void)u; (void)p; (void)n; return true; }
int LLVMFuzzerTestOneInput(const u8 *p, size_t n) {
    if (n < 6) return 0;
    Tls *t = tls_new("mail.example.com", 443, (TlsIo){none, swallow, NULL});
    t->suite = AES128_GCM + p[0] % 3;
    t->kind = kind_of(t->suite);
    t->state = (State)(p[1] % 7);
    t->hello_sent = true;
    t->resumed = p[2] & 1;
    t->x_share = true;
    if (p[2] & 2) { t->psk.id = (Buf){0}; buf_str(&t->psk.id, "id"); t->psk.suite = AES128_GCM; t->offered_psk = true; }
    t->trusted_until = INT64_MAX;
    memset(t->x_priv, 9, 32);
    memset(t->session, 0, 32);
    buf_str(&t->hello1, "hello");
    hash_init(&t->transcript, t->kind);
    if (t->state != WAIT_HELLO) { set_keys(t, &t->rx, t->s_hs); set_keys(t, &t->tx, t->c_hs); }
    p += 3; n -= 3;
    while (n >= 3 && !t->dead) { // each: type, length, body
        size_t len = MIN((size_t)(p[1] << 8 | p[2]), n - 3);
        t->hs.n = 0;
        put(&t->hs, p[0], 1);
        put(&t->hs, (u32)len, 3);
        buf_add(&t->hs, p + 3, len);
        Msg m;
        if (!have_msg(t, &m) || !on_msg(t, &m)) break;
        p += 3 + len; n -= 3 + len;
    }
    tls_free(t, true);
    return 0;
}
#elif defined FUZZ_RECORD // bytes from the wire
#include "net/tls.h"
typedef struct { const u8 *p; size_t n; } In;
static ssize_t give(void *u, void *p, size_t n) {
    In *s = u;
    n = MIN(MIN(n, s->n), (size_t)(1 + s->n % 97));
    memcpy(p, s->p, n);
    s->p += n; s->n -= n;
    return (ssize_t)n;
}
static bool swallow(void *u, const void *p, size_t n) { (void)u; (void)p; (void)n; return true; }
int LLVMFuzzerTestOneInput(const u8 *p, size_t n) {
    In s = {p, n};
    Tls *t = tls_new("mail.example.com", 443, (TlsIo){give, swallow, &s});
    if (tls_handshake(t)) abort();
    tls_free(t, true);
    return 0;
}
#elif defined FUZZ_HTTP
#include "net/conn.h"
struct Conn { const u8 *p; size_t n; };
static const u8 *data;
static size_t left;
_Thread_local bool net_no_names, net_no_such;
void net_cancel_init(Cancel *c) { atomic_init(&c->on, false); }
void net_cancel_fire(Cancel *c) { (void)c; }
void net_cancel_reset(Cancel *c) { (void)c; }
void net_cancel_free(Cancel *c) { (void)c; }
Conn *net_open(const char *h, int port, double t, Cancel *s, char err[768]) {
    (void)h; (void)port; (void)t; (void)s; (void)err;
    return xcalloc(1, sizeof(Conn));
}
Conn *net_open_public(const char *h, int port, double t, Cancel *s, char err[768]) { return net_open(h, port, t, s, err); }
bool net_start_tls(Conn *c, const char *h, int port, double t, char err[768]) { (void)c; (void)h; (void)port; (void)t; (void)err; return true; }
NetState net_state(Conn *c) { (void)c; return NET_IDLE; }
bool net_timed_out(const Conn *c) { (void)c; return false; }
ssize_t net_read(Conn *c, void *p, size_t n) {
    (void)c;
    n = MIN(MIN(n, left), (size_t)(1 + left % 89));
    if (n) memcpy(p, data, n);
    data += n; left -= n;
    return (ssize_t)n;
}
bool net_write(Conn *c, const void *p, size_t n) { // whatever goes out is one request, however the last answer looked
    (void)c;
    const char *e = memmem(p, n, "\r\n\r\n", 4);
    if (!e || e + 4 != (const char *)p + n) abort();
    if (memmem(p, n, "\r\nAuthorization:", 16) && !memmem(p, n, "\r\nHost: mail.example.com\r\n", 26)) abort(); // secrets stay at home
    for (const u8 *q = p; q < (const u8 *)e; q++) if (*q >= 127 || (*q < 32 && *q != '\r' && *q != '\n')) abort();
    return true;
}
void net_close(Conn *c) { free(c); }
void net_apart(Conn *c) { (void)c; }
void net_set_timeout(Conn *c, double s) { (void)c; (void)s; }
const char *net_error(Conn *c) { (void)c; return ""; }
static bool some(const void *p, size_t n, void *u) { (void)p; (void)n; return ++*(int *)u < 5; }
int LLVMFuzzerTestOneInput(const u8 *p, size_t n) {
    if (!n) return 0;
    int count = 0;
    data = p + 1; left = n - 1;
    HttpClient *h = http_new();
    for (int i = 0; i < 2; i++) {
        HttpRes r;
        http_do(h, &(HttpReq){.url = "https://mail.example.com/a/b?c", .headers = (const char *[]){"Authorization: Bearer x", NULL}, .max_size = 100000, .max_redirects = 4,
                              .on_data = p[0] & 1 ? some : NULL, .user = &count, .method = p[0] & 2 ? "HEAD" : "GET"}, &r);
        http_header(&r, "Content-Type");
        http_res_free(&r);
    }
    http_free(h);
    return 0;
}
#elif defined FUZZ_DNS
#include "../../src/net/dns.c"
bool http_by_proxy(HttpClient *c, const char *host) { return !c && !host; }
Cancel *http_stop(HttpClient *c) { static Cancel none = {-1, false}; (void)c; return &none; }
int LLVMFuzzerTestOneInput(const u8 *p, size_t n) {
    SrvList l = {0};
    Buf b = {0};
    if (n < 12) return 0;
    each_record((Packet){p, n}, "a.b", T_SRV, on_srv, &l);
    draw_lots(&l);
    buf_free(&b);
    return 0;
}
#elif defined FUZZ_URL
#include "net/conn.h"
int LLVMFuzzerTestOneInput(const u8 *p, size_t n) {
    char *s = xstrndup((const char *)p, n), *cut = strchr(s, '\n');
    Buf b = {0};
    Url u;
    if (cut) *cut++ = 0;
    url_join(s, cut ? cut : "", &b);
    if (url_parse(b.p ? b.p : "", &u)) {
        for (const char *q = u.path; *q; q++) if (*q <= 32 || *q >= 127) abort();
        char *o = url_scheme_host(&u);
        free(o);
        url_free(&u);
    }
    b.n = 0;
    url_encode(&b, s, "/");
    Buf back = {0};
    url_decode(&back, b.p ? b.p : "", b.n);
    if (back.n != strlen(s) || (back.n && memcmp(back.p, s, back.n))) abort();
    buf_free(&b);
    buf_free(&back);
    free(s);
    return 0;
}
#endif
