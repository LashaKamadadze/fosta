// uses: base/base.c crypto/x509.c crypto/hash.c crypto/curve.c crypto/rsa.c crypto/base64.c crypto/aead.c net/tls.c net/net.c net/url.c net/http.c draw/inflate.c draw/image.c
// Hostile and damaged input to the network code.
#include "net/server.h"
#include "net/net.h"
#include "net/tls.h"
#include "steady.h"
#include <errno.h>
#include <stdatomic.h>
#include <fcntl.h>

static Key ca_key, inter_key, key, bad_key;
static Buf ca, leaf;

// ── TLS ─────────────────────────────────────────────────────────
static size_t nonce_len;
static void put_ticket(Server *s, size_t nonce_n) { // like srv_ticket, with a nonce of any length
    Buf b = {0};
    u8 nonce[255];
    random_bytes(nonce, sizeof nonce);
    size_t mo = msg_open(&b, 4);
    w(&b, 3600, 4);
    w(&b, 5, 4);
    w(&b, (u32)nonce_n, 1);
    buf_add(&b, nonce, nonce_n);
    w(&b, 6, 2);
    buf_str(&b, "ticket");
    w(&b, 0, 2);
    wc(&b, mo, 3);
    srv_hs_bytes(s, &b);
    srv_expand(s, s->res, "resumption", nonce, nonce_n, s->psk, srv_hl(s));
    s->psk_suite = s->suite;
    s->have_psk = true;
    buf_free(&b);
}
static void ticket_then_echo(Server *s) {
    put_ticket(s, nonce_len);
    srv_echo(s);
}
static bool hello(Conn *c) {
    char b[5];
    return net_write(c, "hello", 5) && net_read(c, b, 5) == 5 && !memcmp(b, "hello", 5);
}
// RFC 8446, 4.6.1: ticket_nonce<0..255>
static void test_ticket_nonce(void) {
    static const size_t lens[] = {0, 1, 32, 64, 65, 200, 255};
    for (int i = 0; i < COUNT(lens); i++) {
        for (int suite = 0x1301; suite <= 0x1302; suite++) {
            char err[768] = "";
            nonce_len = lens[i];
            tls_forget_tickets();
            Server s = {.key = &key, .chain = {&leaf}, .serve = ticket_then_echo, .conns = 2, .suite = suite};
            srv_start(&s);
            for (int k = 0; k < 2; k++) {
                Conn *c = net_connect("localhost", s.port, true, 10, err);
                CHECK(c && hello(c), "nonce of %zu bytes: %s", lens[i], err);
                CHECK(s.resumed == k, "nonce of %zu bytes, connection %d", lens[i], k);
                net_close(c);
            }
            srv_wait(&s);
        }
    }
}
// A server that takes the ticket without knowing its secret shows no certificate: it must not get anywhere
static void echo_then_lie(Server *s) {
    put_ticket(s, 8);
    srv_echo(s);
    s->have_psk = false;
    s->bug = B_PSK_UNASKED;
}
static void test_stolen_name(void) {
    char err[768] = "";
    tls_forget_tickets();
    Server s = {.key = &bad_key, .chain = {&leaf}, .serve = echo_then_lie, .conns = 2};
    s.key = &key;
    srv_start(&s);
    Conn *c = net_connect("localhost", s.port, true, 10, err);
    CHECK(c && hello(c), "%s", err);
    net_close(c);
    c = net_connect("localhost", s.port, true, 10, err);
    CHECK(!c && s.saw_psk, "a ticket was honoured by someone who does not know its secret");
    net_close(c);
    srv_wait(&s);
}
static void test_early_data(void) { // before Finished nothing may count as data, nor may Finished be left out
    static const Bug bugs[] = {B_DATA_EARLY, B_FINISHED_SKIPPED};
    for (int i = 0; i < COUNT(bugs); i++) {
        char err[768] = "";
        tls_forget_tickets();
        Server s = {.key = &key, .chain = {&leaf}, .bug = bugs[i]};
        srv_start(&s);
        Conn *c = net_connect("localhost", s.port, true, 5, err);
        CHECK(!c && s.alert != 0 && !s.client_ok, "data before Finished: %s", err);
        net_close(c);
        srv_wait(&s);
    }
}

// ── Certificates ────────────────────────────────────────────────
#define HOST "mail.example.com"
static const char *chain_says(const Spec *a, const Spec *b, const char *host) {
    Buf c[2] = {cert_make(a), cert_make(b)};
    Der d[2] = {{(u8 *)c[0].p, c[0].n}, {(u8 *)c[1].p, c[1].n}};
    const char *err = cert_check(d, 2, host, time(NULL));
    buf_free(&c[0]);
    buf_free(&c[1]);
    return err;
}
static void test_certificates(void) {
#define LEAF .subject = "leaf", .issuer = "Inter", .key = &key, .by = &inter_key
#define INTER .subject = "Inter", .issuer = "Test CA", .key = &inter_key, .by = &ca_key, .ca = true
    static const struct { const char *what, *host, *san, *permit, *exclude; bool good; } T[] = {
        {"control", HOST, HOST, NULL, NULL, true},
        {"the name only in the subject, with a rule for names", "leaf", NULL, "example.com", NULL, false},
        {"wildcard above what is permitted", HOST, "*.example.com", "mail.example.com", NULL, false},
        {"wildcard inside what is permitted", HOST, "*.example.com", "example.com", NULL, true},
        {"wildcard next to an excluded name two levels down", HOST, "*.example.com", NULL, "a.b.example.com", true},
        {"wildcard of an excluded domain", HOST, "*.example.com", NULL, "example.com", false},
        {"another case in the rule", HOST, "MAIL.EXAMPLE.COM", NULL, "Mail.Example.Com", false},
        {"an address where only names are ruled out", "10.1.2.3", "10.1.2.3", NULL, "example.com", true},
        {"an address inside an excluded range, next to a good name", HOST, HOST " 10.1.2.3", NULL, "10.0.0.0/8", false},
        {"star alone", "localhost", "*", NULL, NULL, false},
        {"star and dot", HOST, "*.", NULL, NULL, false},
        {"two stars", HOST, "*.*.com", NULL, NULL, false},
        {"star in the middle", HOST, "mail.*.com", NULL, NULL, false},
        {"a dot in front", "example.com", ".example.com", NULL, NULL, false},
        {"a dot at the end", HOST, HOST ".", NULL, NULL, false},
        {"an address written as a name", "10.1.2.3", "10.1.2.3x", NULL, NULL, false},
    };
    for (int i = 0; i < COUNT(T); i++) {
        const char *err = chain_says(&(Spec){LEAF, .san = T[i].san}, &(Spec){INTER, .permit = T[i].permit, .exclude = T[i].exclude}, T[i].host);
        CHECK(!err == T[i].good, "%s: %s", T[i].what, err ? err : "accepted");
    }
    // An authority held to one domain signs itself a new certificate without the rule
    Buf c[3] = {cert_make(&(Spec){.subject = "leaf", .issuer = "Inter", .key = &key, .by = &bad_key, .san = HOST}),
                cert_make(&(Spec){.subject = "Inter", .issuer = "Inter", .key = &bad_key, .by = &inter_key, .ca = true}),
                cert_make(&(Spec){INTER, .permit = "example.org"})};
    Der d[3];
    for (int i = 0; i < 3; i++) d[i] = (Der){(u8 *)c[i].p, c[i].n};
    CHECK(cert_check(d, 3, HOST, time(NULL)), "a rule was shaken off");
    // A zero byte in a name
    Buf z = cert_make(&(Spec){LEAF, .san = HOST "Z.evil.test"});
    Cert parsed;
    char *at = memmem(z.p, z.n, "Z.evil", 6);
    *at = 0;
    CHECK(!cert_parse((u8 *)z.p, z.n, &parsed) || !cert_matches_host(&parsed, HOST), "zero byte");
    buf_free(&z);
    for (int i = 0; i < 3; i++) buf_free(&c[i]);
}
// Mail reaches pem_next too (S/MIME): many beginnings without an end must not take for ever
static void test_pem_time(void) {
    Buf b = {0}, der = {0};
    // The sanitizer looks at all of the text for every search, which is slow in itself
#ifdef __SANITIZE_ADDRESS__
    const size_t size = 300000;
#else
    const size_t size = 3000000;
#endif
    while (b.n < size) buf_str(&b, "-----BEGIN A-----\n");
    const char *p = b.p;
    clock_t t = clock();
    CHECK(!pem_next(&p, b.p + b.n, NULL, &der));
    double used = (double)(clock() - t) / CLOCKS_PER_SEC;
    CHECK(used < 2 || used < 2 * tired(), "%zu bytes of beginnings: %.1f s", size, used);
    buf_free(&b);
    buf_free(&der);
}

// ── HTTP ────────────────────────────────────────────────────────
typedef struct { int fd, port; pthread_t t; const char *const *answers; char seen[4][3000]; int conns, requests; atomic_bool read, late; } Web; // read: the first answer has been; late: what comes after it is on its way
static void *web_run(void *arg) { // each request gets the next answer, whatever it is
    Web *web = arg;
    int c;
    while ((c = accept(web->fd, NULL, NULL)) >= 0) {
        web->conns++;
        for (;;) {
            char *b = web->seen[web->requests & 3];
            size_t n = 0;
            const char *end = NULL, *len = NULL;
            memset(b, 0, sizeof web->seen[0]);
            for (;;) {
                ssize_t r = recv(c, b + n, sizeof web->seen[0] - 1 - n, 0);
                if (r <= 0) goto next;
                n += (size_t)r;
                if (!(end = strstr(b, "\r\n\r\n"))) continue;
                len = strstr(b, "Content-Length: ");
                if (n >= (size_t)(end + 4 - b) + (len ? strtoul(len + 16, NULL, 10) : 0)) break;
            }
            const char *a = web->answers[web->requests++], *late = strchr(a, '|');
            if (!late) send(c, a, strlen(a), MSG_NOSIGNAL);
            else { // the rest comes on its own
                send(c, a, (size_t)(late - a), MSG_NOSIGNAL);
                HAPPENS(web->read);
                send(c, late + 1, strlen(late + 1), MSG_NOSIGNAL);
                web->late = true;
            }
        }
    next:
        close(c);
    }
    return NULL;
}
static void web_start(Web *web, const char *const *answers) {
    web->answers = answers;
    web->fd = listen_here(&web->port);
    pthread_create(&web->t, NULL, web_run, web);
}
static void web_stop(Web *web) {
    shutdown(web->fd, SHUT_RDWR);
    pthread_join(web->t, NULL);
    close(web->fd);
}
#define EVIL "HTTP/1.1 200 OK\r\nContent-Length: 4\r\n\r\nevil"
#define GOOD "HTTP/1.1 200 OK\r\nContent-Length: 4\r\n\r\ngood"
// An answer nobody asked for must not be taken for the answer to the next request
static void test_answers_kept_apart(void) {
    static const struct { const char *what, *method, *first; } T[] = {
        {"after the body", "GET", "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nok" EVIL},
        {"after the body, later", "GET", "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nok|" EVIL},
        {"after a HEAD", "HEAD", "HTTP/1.1 200 OK\r\nContent-Length: 200\r\n\r\n" EVIL},
        {"after a 204", "GET", "HTTP/1.1 204 No\r\nContent-Length: 200\r\n\r\n" EVIL},
        {"after a 304, later", "GET", "HTTP/1.1 304 No\r\n\r\n|" EVIL},
        {"with two kinds of length", "GET", "HTTP/1.1 200 OK\r\nContent-Length: 2\r\nTransfer-Encoding: chunked\r\n\r\n2\r\nok\r\n0\r\n\r\n|" EVIL},
        {"after the trailers", "GET", "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n2\r\nok\r\n0\r\nA: b\r\n\r\n" EVIL},
    };
    for (int i = 0; i < COUNT(T); i++) {
        Web web = {0};
        web_start(&web, (const char *const[]){T[i].first, GOOD, GOOD});
        HttpClient *h = http_new();
        HttpRes r;
        char url[100];
        snprintf(url, sizeof url, "http://127.0.0.1:%d/", web.port);
        CHECK(http_do(h, &(HttpReq){.url = url, .method = T[i].method, .timeout = STEADY}, &r), "%s: %s", T[i].what, r.err);
        http_res_free(&r);
        web.read = true;
        if (strchr(T[i].first, '|')) CHECK(HAPPENS(web.late), "%s", T[i].what); // on the same machine it is there as soon as it is sent
        CHECK(http_do(h, &(HttpReq){.url = url, .timeout = STEADY}, &r) && r.body.n == 4 && !memcmp(r.body.p, "good", 4), "%s: %s", T[i].what, r.body.p ? r.body.p : r.err);
        http_res_free(&r);
        http_free(h);
        web_stop(&web);
    }
}
// A body belongs to the one it was written for, like a password
static void test_body_stays(void) {
    static const char *const kinds[] = {"307", "308"};
    for (int i = 0; i < 2; i++) {
        char go[200], url[100];
        Web other = {0}, web = {0};
        web_start(&other, (const char *const[]){GOOD, GOOD});
        snprintf(go, sizeof go, "HTTP/1.1 %s Go\r\nLocation: http://127.0.0.1:%d/\r\nContent-Length: 0\r\n\r\n", kinds[i], other.port);
        web_start(&web, (const char *const[]){go, GOOD});
        snprintf(url, sizeof url, "http://127.0.0.1:%d/", web.port);
        HttpClient *h = http_new();
        HttpRes r;
        bool ok = http_do(h, &(HttpReq){.url = url, .method = "POST", .body = "refresh_token=s3cret", .body_n = 20, .max_redirects = 3, .timeout = STEADY}, &r);
        CHECK(!ok && !other.requests && !strstr(other.seen[0], "s3cret"), "%s: the body went to another server", kinds[i]);
        http_res_free(&r);
        http_free(h);
        web_stop(&web);
        web_stop(&other);
    }
}
static void test_no_password_in_the_clear(void) {
    HttpClient *h = http_new();
    HttpRes r;
    const char *const hd[] = {"authorization: Basic bmlubzpw", NULL};
    double t = calm_s();
    CHECK(!http_do(h, &(HttpReq){.url = "http://192.0.2.1/", .headers = hd, .timeout = 1}, &r) && strstr(r.err, "encrypt") && calm_s() - t < 0.5, "%s", r.err);
    http_res_free(&r);
    http_free(h);
}
static void test_odd_keep_alive(void) {
    static const char *const ANSWERS[] = {
        "HTTP/1.1 200 OK\r\nKeep-Alive: timeout=-2147483648\r\nContent-Length: 0\r\n\r\n", "HTTP/1.1 200 OK\r\nKeep-Alive: timeout=99999999999999999999\r\nContent-Length: 0\r\n\r\n",
        "HTTP/1.1 200 OK\r\nKeep-Alive: timeout=\r\nContent-Length: 0\r\n\r\n", GOOD};
    Web web = {0};
    web_start(&web, ANSWERS);
    HttpClient *h = http_new();
    char url[100];
    snprintf(url, sizeof url, "http://127.0.0.1:%d/", web.port);
    for (int i = 0; i < 4; i++) {
        HttpRes r;
        CHECK(http_do(h, &(HttpReq){.url = url, .timeout = STEADY}, &r), "%s", r.err);
        http_res_free(&r);
    }
    http_free(h);
    web_stop(&web);
}

// ── What stays behind in memory ─────────────────────────────────
#ifndef __SANITIZE_ADDRESS__
static const u8 HIDDEN[24] = "\x14\x2f\x31\x36\x0b\x3f\x33\x34\x1d\x3f\x32\x3f\x33\x37\x34\x33\x29\x0b\x2f\x3f\x28\x28\x2b"; // xor 0x5A, so this is not found itself
static int copies_of_secret(void) { // read through the kernel: thread stacks have guard pages that maps does not show
    static u8 page[4096 + 23];
    int found = 0, mem = open("/proc/self/mem", O_RDONLY | O_CLOEXEC);
    FILE *f = fopen("/proc/self/maps", "r");
    char line[600];
    while (f && fgets(line, sizeof line, f)) {
        unsigned long from, to;
        char mode[8], name[300] = "";
        if (sscanf(line, "%lx-%lx %7s %*s %*s %*s %299s", &from, &to, mode, name) < 3 || mode[0] != 'r' || mode[1] != 'w') continue;
        for (unsigned long at = from; at < to; at += 4096) {
            if (at < (unsigned long)page + sizeof page && at + sizeof page > (unsigned long)page) continue; // the window itself
            ssize_t n = pread(mem, page, sizeof page, (off_t)at);
            for (ssize_t k = 0; k + 23 <= n && k < 4096; k++) {
                int i = 0;
                while (i < 23 && (page[k + i] ^ 0x5A) == HIDDEN[i]) i++;
                found += i == 23;
            }
        }
    }
    wipe(page, sizeof page);
    if (f) fclose(f);
    close(mem);
    return found;
}
static void serve_ok(Server *s) {
    static u8 b[17000];
    if (srv_read(s, b, sizeof b) > 0) srv_write(s, GOOD, strlen(GOOD));
    wipe(b, sizeof b);
    wipe(s->data, sizeof s->data);
}
static void test_traces(void) {
    char auth[100] = "Authorization: Bearer ", url[100];
    size_t n = strlen(auth);
    for (int i = 0; i < 23; i++) auth[n + (size_t)i] = (char)(HIDDEN[i] ^ 0x5A);
    CHECK(copies_of_secret() == 1, "the search itself: %d", copies_of_secret());
    Server s = {.key = &key, .chain = {&leaf}, .serve = serve_ok};
    srv_start(&s);
    snprintf(url, sizeof url, "https://localhost:%d/jmap/session/with/a/path/that/is/not/short", s.port);
    HttpClient *h = http_new();
    HttpRes r;
    void *holes[400]; // as in a program that has been running for a while: what grows has to move
    for (int i = 0; i < 400; i++) holes[i] = xmalloc(100 + (size_t)i % 20 * 50);
    for (int i = 0; i < 400; i += 2) free(holes[i]);
    char filler[600] = "X-Something: ";
    memset(filler + 13, 'x', sizeof filler - 14);
    CHECK(http_do(h, &(HttpReq){.url = url, .headers = (const char *const[]){"Accept: application/json", auth, filler, filler, NULL}}, &r), "%s", r.err);
    for (int i = 1; i < 400; i += 2) free(holes[i]);
    http_res_free(&r);
    http_free(h);
    srv_wait(&s);
    wipe(auth, sizeof auth);
    int left = copies_of_secret();
    CHECK(!left, "%d copies of the password are left after a request", left);
}
#else
static void test_traces(void) {}
#endif

int main(void) {
    work_begin();
    const char *vars[] = {"HTTPS_PROXY", "https_proxy", "ALL_PROXY", "all_proxy", "NO_PROXY", "no_proxy"};
    for (int i = 0; i < COUNT(vars); i++) unsetenv(vars[i]);
    ca_key = key_new(PK_P256); inter_key = key_new(PK_P256); key = key_new(PK_P256); bad_key = key_new(PK_P256);
    ca = cert_make(&(Spec){.subject = "Test CA", .issuer = "Test CA", .key = &ca_key, .by = &ca_key, .ca = true});
    leaf = cert_make(&(Spec){.subject = "server", .issuer = "Test CA", .key = &key, .by = &ca_key, .san = "localhost"});
    Buf pem = {0};
    pem_add(&pem, &ca);
    write_file(work_file("roots.pem"), pem.p, pem.n, 0600);
    setenv("SSL_CERT_FILE", work_file("roots.pem"), 1);
    static const struct { const char *name; void (*fn)(void); } ALL[] = {
        {"ticket", test_ticket_nonce}, {"stolen", test_stolen_name}, {"early", test_early_data}, {"certs", test_certificates}, {"pem", test_pem_time},
        {"apart", test_answers_kept_apart}, {"body", test_body_stays}, {"clear", test_no_password_in_the_clear}, {"keep", test_odd_keep_alive}, {"traces", test_traces},
    };
    const char *only = getenv("ONLY");
    for (int i = 0; i < COUNT(ALL); i++) if (!only || str_eq(only, ALL[i].name)) ALL[i].fn();
    tls_forget_tickets();
    buf_free(&pem);
    buf_free(&ca);
    buf_free(&leaf);
    work_end();
    printf("%d checks, %d failed\n", checks, failures);
    return failures > 0;
}
