// uses: base/base.c crypto/x509.c crypto/hash.c crypto/curve.c crypto/rsa.c crypto/base64.c crypto/aead.c net/tls.c net/net.c net/url.c net/http.c draw/inflate.c draw/image.c
// Addresses, the HTTP client against a server that misbehaves on request, a
// proxy, redirects, and DNS answers good and forged.
#include "net/server.h"
#include "draw/image.h"
#include "../src/net/dns.c"
#include "steady.h"
#include <poll.h>
#include <sys/syscall.h>

static atomic_int nights; // seconds the machine has slept, for those who ask
int clock_gettime(clockid_t which, struct timespec *t) {
    int r = (int)syscall(SYS_clock_gettime, which, t);
    if (which == CLOCK_BOOTTIME) t->tv_sec += atomic_load(&nights);
    return r;
}

// ── Addresses ───────────────────────────────────────────────────
static void test_urls(void) {
    static const struct { const char *in, *scheme, *host, *path; int port; } T[] = {
        {"https://Example.com", "https", "example.com", "/", 443}, {"HTTP://a.b:8080/x?y=1#z", "http", "a.b", "/x?y=1", 8080},
        {"https://a.b?q", "https", "a.b", "/?q", 443}, {"https://[::1]:4443/a", "https", "::1", "/a", 4443},
        {"https://ფოსტა.გე/ა b", "https", "xn--lodzmeh.xn--node", "/%E1%83%90%20b", 443}, {"https://a.b:/x", "https", "a.b", "/x", 443},
        {"https://a.b\\@c.d/", "https", "a.b", "/%5C@c.d/", 443},
        {"https://a.b/%41\"<>", "https", "a.b", "/%41%22%3C%3E", 443},
        {"https://user@a.b/", NULL}, {"https://a.b:99999/", NULL}, {"https://a.b:x/", NULL}, {"https:///x", NULL}, {"https://a b/", NULL},
        {"https://a.b/\r\nX: y", NULL}, {"//a.b/", NULL}, {"mailto:a@b.c", NULL}, {"", NULL}, {"https://[::1", NULL}, {"https://[a.b]/", NULL}, {"https://a.b:0/", NULL},
    };
    for (int i = 0; i < COUNT(T); i++) {
        Url u;
        bool ok = url_parse(T[i].in, &u);
        if (!T[i].scheme) { CHECK(!ok, "%s", T[i].in); if (ok) url_free(&u); continue; }
        CHECK(ok && str_eq(u.scheme, T[i].scheme) && str_eq(u.host, T[i].host) && str_eq(u.path, T[i].path) && u.port == T[i].port, "%s: %s %s %s %d", T[i].in, u.scheme, u.host, u.path, u.port);
        url_free(&u);
    }
    static const char *const J[][2] = { // RFC 3986, 5.4, from http://a/b/c/d;p?q
        {"g:h", "g:h"}, {"g", "http://a/b/c/g"}, {"./g", "http://a/b/c/g"}, {"g/", "http://a/b/c/g/"}, {"/g", "http://a/g"}, {"//g", "http://g"},
        {"?y", "http://a/b/c/d;p?y"}, {"g?y", "http://a/b/c/g?y"}, {"#s", "http://a/b/c/d;p?q#s"}, {"g#s", "http://a/b/c/g#s"}, {"g?y#s", "http://a/b/c/g?y#s"},
        {";x", "http://a/b/c/;x"}, {"g;x", "http://a/b/c/g;x"}, {"g;x?y#s", "http://a/b/c/g;x?y#s"}, {"", "http://a/b/c/d;p?q"}, {".", "http://a/b/c/"}, {"./", "http://a/b/c/"},
        {"..", "http://a/b/"}, {"../", "http://a/b/"}, {"../g", "http://a/b/g"}, {"../..", "http://a/"}, {"../../", "http://a/"}, {"../../g", "http://a/g"},
        {"../../../g", "http://a/g"}, {"../../../../g", "http://a/g"}, {"/./g", "http://a/g"}, {"/../g", "http://a/g"}, {"g.", "http://a/b/c/g."}, {".g", "http://a/b/c/.g"},
        {"g..", "http://a/b/c/g.."}, {"..g", "http://a/b/c/..g"}, {"./../g", "http://a/b/g"}, {"./g/.", "http://a/b/c/g/"}, {"g/./h", "http://a/b/c/g/h"}, {"g/../h", "http://a/b/c/h"},
        {"g;x=1/./y", "http://a/b/c/g;x=1/y"}, {"g;x=1/../y", "http://a/b/c/y"}, {"g?y/./x", "http://a/b/c/g?y/./x"}, {"g#s/../x", "http://a/b/c/g#s/../x"}, {"http:g", "http:g"},
    };
    for (int i = 0; i < COUNT(J); i++) {
        Buf b = {0};
        url_join("http://a/b/c/d;p?q", J[i][0], &b);
        CHECK(str_eq(b.p, J[i][1]), "%s: %s", J[i][0], b.p);
        buf_free(&b);
    }
    Buf b = {0};
    url_join("http://a", "g", &b);
    CHECK(str_eq(b.p, "http://a/g"), "%s", b.p);
    b.n = 0;
    url_encode(&b, "a b/ü+&", "/");
    CHECK(str_eq(b.p, "a%20b/%C3%BC%2B%26"), "%s", b.p);
    b.n = 0;
    url_decode(&b, "a%20b%zz%4", 10);
    CHECK(str_eq(b.p, "a b%zz%4"), "%s", b.p);
    buf_free(&b);
}

// ── A plain server that answers by the path ─────────────────────
typedef struct { int fd; Server *tls; } Peer;
static int web_port, connections, requests;
static atomic_int silent; // so many are there that get no answer: whoever asked waits
static char last_request[8192];
static Buf last_body;
static volatile bool stop_web;

static bool out(Peer *p, const void *d, size_t n) {
    if (p->tls) return srv_write(p->tls, d, n);
    for (const char *s = d; n;) { ssize_t r = send(p->fd, s, n, MSG_NOSIGNAL); if (r <= 0) return false; s += r; n -= (size_t)r; }
    return true;
}
static bool outs(Peer *p, const char *s) { return out(p, s, strlen(s)); }
static void stored(Buf *b, const char *s, size_t n) { // deflate without compression
    while (n) {
        size_t k = MIN(n, (size_t)65535);
        buf_add(b, (u8[]){k == n, (u8)k, (u8)(k >> 8), (u8)~k, (u8)(~k >> 8)}, 5);
        buf_add(b, s, k);
        s += k; n -= k;
    }
}
static void gz(Buf *b, const char *s, bool bad) {
    size_t n = strlen(s);
    u32 crc = crc32_of(s, n, 0) ^ bad, size = (u32)n;
    buf_add(b, "\x1f\x8b\x08\x1c\0\0\0\0\0\3\2\0xxname\0comment\0", 27);
    stored(b, s, n);
    buf_add(b, &crc, 4);
    buf_add(b, &size, 4);
}
static bool answer(Peer *p, const char *path) { // false: close
    Buf b = {0}, z = {0};
    bool keep = true;
#define IS_PATH(s) str_starts(path, s)
    if (IS_PATH("/plain")) outs(p, "HTTP/1.1 200 OK\r\nContent-Length: 5\r\nX-A: 1\r\nx-a: 2\r\n\r\nhello");
    else if (IS_PATH("/echo")) {
        buf_fmt(&b, "HTTP/1.1 200 OK\r\nContent-Length: %zu\r\n\r\n", strlen(last_request));
        buf_str(&b, last_request);
        out(p, b.p, b.n);
    } else if (IS_PATH("/chunked")) outs(p, "HTTP/1.1 200 OK\r\nTransfer-Encoding: Chunked\r\n\r\n3\r\nhel\r\n02 ;x=\"y\"\r\nlo\r\n0\r\nTrailer: 1\r\n\r\n");
    else if (IS_PATH("/slow")) {
        const char *s = "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n3\r\nhel\r\n2\r\nlo\r\n0\r\n\r\n";
        for (; *s; s++) { out(p, s, 1); usleep(200); }
    } else if (IS_PATH("/until-close")) { outs(p, "HTTP/1.1 200 OK\r\n\r\nhello"); keep = false; }
    else if (IS_PATH("/fold")) outs(p, "HTTP/1.1 200\nContent-Length:5 \nX-Long: a\n  b\n\nhello");
    else if (IS_PATH("/interim")) outs(p, "HTTP/1.1 103 Early\r\nLink: x\r\n\r\nHTTP/1.1 100 Continue\r\n\r\nHTTP/1.1 200 OK\r\nContent-Length: 5\r\n\r\nhello");
    else if (IS_PATH("/nothing")) outs(p, "HTTP/1.1 204 No\r\n\r\n");
    else if (IS_PATH("/error")) outs(p, "HTTP/1.1 500 Oops\r\nContent-Length: 4\r\n\r\noops");
    else if (IS_PATH("/head")) outs(p, "HTTP/1.1 200 OK\r\nContent-Length: 500\r\n\r\n");
    else if (IS_PATH("/twice-length")) outs(p, "HTTP/1.1 200 OK\r\nContent-Length: 5, 5\r\nContent-Length: 5\r\n\r\nhello");
    else if (IS_PATH("/gzip") || IS_PATH("/deflate") || IS_PATH("/bare") || IS_PATH("/bad-gzip") || IS_PATH("/bomb")) {
        if (IS_PATH("/deflate")) { buf_add(&z, "\x78\x01", 2); stored(&z, "hello", 5); buf_add(&z, "\x06\x2c\x02\x15", 4); }
        else if (IS_PATH("/bare")) stored(&z, "hello", 5);
        else if (IS_PATH("/bomb")) { char *big = xcalloc(1, 300000); memset(big, 'x', 299999); gz(&z, big, false); free(big); }
        else { gz(&z, "hel", false); gz(&z, "lo", IS_PATH("/bad-gzip")); }
        buf_fmt(&b, "HTTP/1.1 200 OK\r\nContent-Encoding: %s\r\nContent-Length: %zu\r\n\r\n", IS_PATH("/deflate") || IS_PATH("/bare") ? "deflate" : "GZIP", z.n);
        buf_add(&b, z.p, z.n);
        out(p, b.p, b.n);
    } else if (IS_PATH("/to/")) { // /to/303/address
        buf_fmt(&b, "HTTP/1.1 %.3s Go\r\nLocation: %s\r\nContent-Length: 3\r\n\r\nxxx", path + 4, path + 8);
        out(p, b.p, b.n);
    } else if (IS_PATH("/loop")) outs(p, "HTTP/1.1 302 Go\r\nLocation: /loop\r\nContent-Length: 0\r\n\r\n");
    else if (IS_PATH("/hang-up")) { outs(p, "HTTP/1.1 200 OK\r\nContent-Length: 5\r\n\r\nhello"); usleep(150000); keep = false; } // closes without a word
    else if (IS_PATH("/vanish")) keep = false; // takes the request, says nothing
    else if (IS_PATH("/big")) {
        outs(p, "HTTP/1.1 200 OK\r\nContent-Length: 3000000\r\n\r\n");
        char *big = xmalloc(3000000);
        memset(big, 'z', 3000000);
        out(p, big, 3000000);
        free(big);
    } else if (IS_PATH("/events")) {
        outs(p, "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nTransfer-Encoding: chunked\r\n\r\n");
        for (int i = 0; i < 100 && !stop_web; i++) { if (!outs(p, "9\r\ndata: x\n\n\r\n")) break; usleep(20000); }
        keep = false;
    } else if (IS_PATH("/silence")) { char c; silent++; while (!stop_web && recv(p->fd, &c, 1, MSG_PEEK | MSG_DONTWAIT)) usleep(20000); keep = false; } // until the other end has gone
    else if (IS_PATH("/raw/")) { // the answer is in the path itself
        url_decode(&b, path + 5, strcspn(path + 5, " "));
        out(p, b.p, b.n);
        keep = false;
    } else outs(p, "HTTP/1.1 404 No\r\nContent-Length: 0\r\n\r\n");
    buf_free(&b);
    buf_free(&z);
    return keep;
}
static ssize_t in(Peer *p, void *d, size_t n) { return p->tls ? srv_read(p->tls, d, n) : recv(p->fd, d, n, 0); }
static void talk(Peer *p) {
    Buf b = {0};
    static _Thread_local char t[20000];
    for (;;) {
        char *end;
        while (!b.n || !(end = memmem(b.p, b.n, "\r\n\r\n", 4))) {
            ssize_t r = in(p, t, sizeof t);
            if (r <= 0) goto done;
            buf_add(&b, t, (size_t)r);
        }
        size_t head = (size_t)(end - b.p) + 4;
        snprintf(last_request, sizeof last_request, "%.*s", (int)head, b.p);
        requests++;
        const char *len = str_ifind(last_request, "\r\nContent-Length: "), *path = strchr(last_request, ' ') + 1;
        size_t want = len ? strtoul(len + 18, NULL, 10) : 0;
        if (str_starts(path, "/refuse")) { // does not want to read it all
            outs(p, "HTTP/1.1 413 Too big\r\nContent-Length: 3\r\nConnection: close\r\n\r\nbig");
            shutdown(p->fd, SHUT_WR);
            while (recv(p->fd, t, 100, 0) > 0) usleep(1000);
            break;
        }
        while (b.n < head + want) {
            ssize_t r = in(p, t, sizeof t);
            if (r <= 0) goto done;
            buf_add(&b, t, (size_t)r);
        }
        last_body.n = 0;
        buf_add(&last_body, b.p + head, want);
        buf_drop(&b, head + want);
        char line[4096];
        snprintf(line, sizeof line, "%.*s", (int)strcspn(path, " "), path);
        if (!answer(p, line)) break;
    }
done:
    buf_free(&b);
}
static void *web_one(void *arg) {
    Peer p = {.fd = (int)(intptr_t)arg};
    talk(&p);
    close(p.fd);
    return NULL;
}
static void *web(void *arg) {
    int fd = (int)(intptr_t)arg, c;
    while ((c = accept(fd, NULL, NULL)) >= 0) {
        pthread_t t;
        connections++;
        pthread_create(&t, NULL, web_one, (void *)(intptr_t)c);
        pthread_detach(t);
    }
    return NULL;
}

// ── Asking it ───────────────────────────────────────────────────
static const char *at_(const char *path) {
    static char b[8][4096];
    static int i;
    i = (i + 1) % 8;
    snprintf(b[i], sizeof b[i], "http://127.0.0.1:%d%s", web_port, path);
    return b[i];
}
static void test_answers(HttpClient *h) {
    static const char *const good[] = {"/plain", "/chunked", "/slow", "/until-close", "/fold", "/interim", "/twice-length", "/gzip", "/deflate", "/bare"};
    HttpRes r;
    for (int i = 0; i < COUNT(good); i++) {
        CHECK(http_do(h, &(HttpReq){.url = at_(good[i]), .timeout = STEADY}, &r), "%s: %s", good[i], r.err);
        CHECK(r.status == 200 && r.body.n == 5 && !memcmp(r.body.p, "hello", 5), "%s: %d, %zu bytes", good[i], r.status, r.body.n);
        if (i == 0) CHECK(str_eq(http_header(&r, "x-A"), "1") && !http_header(&r, "X"));
        if (str_eq(good[i], "/fold")) CHECK(str_eq(http_header(&r, "X-Long"), "a b") && str_eq(http_header(&r, "content-length"), "5"), "%s", http_header(&r, "X-Long"));
        http_res_free(&r);
    }
    CHECK(http_do(h, &(HttpReq){.url = at_("/nothing")}, &r) && r.status == 204 && !r.body.n);
    http_res_free(&r);
    CHECK(http_do(h, &(HttpReq){.url = at_("/error")}, &r) && r.status == 500 && r.body.n == 4);
    http_res_free(&r);
    CHECK(http_do(h, &(HttpReq){.url = at_("/head"), .method = "HEAD"}, &r) && r.status == 200 && !r.body.n);
    http_res_free(&r);
    // One connection for all that allow it
    int before = connections;
    for (int i = 0; i < 5; i++) { CHECK(http_do(h, &(HttpReq){.url = at_("/plain")}, &r)); http_res_free(&r); }
    CHECK(connections <= before + 1, "%d new connections", connections - before);
}
static void test_nonsense(HttpClient *h) {
#define OK200 "HTTP/1.1 200 OK\r\n"
    static const struct { const char *raw; const char *expect; } T[] = {
        {"", "without an answer"}, {"hello\r\n\r\n", "not HTTP"}, {"HTTP/2 200\r\n\r\n", "not HTTP"}, {"HTTP/1.1 20\r\n\r\n", "not HTTP"}, {"HTTP/1.1 2000\r\n\r\n", "not HTTP"},
        {"HTTP/1.1 099 x\r\n\r\n", "bad status"}, {"HTTP/1.1 101 x\r\n\r\n", "another protocol"}, {OK200, "short"}, {OK200 "A: b", "short"},
        {OK200 "A : b\r\n\r\n", "bad header"}, {OK200 ": b\r\n\r\n", "bad header"}, {OK200 " a\r\n\r\n", "bad header"}, {OK200 "a\r\n\r\n", "bad header"}, {OK200 "A: \x01\r\n\r\n", "control character"},
        {OK200 "Content-Length: 5\r\n\r\nhell", "short"}, {OK200 "Content-Length: -5\r\n\r\nhello", "bad length"}, {OK200 "Content-Length: 5x\r\n\r\nhello", "bad length"},
        {OK200 "Content-Length: 5\r\nContent-Length: 6\r\n\r\nhello!", "bad length"}, {OK200 "Content-Length: 5, 6\r\n\r\nhello!", "bad length"}, {OK200 "Content-Length: \r\n\r\nhello!", "bad length"},
        {OK200 "Content-Length: 99999999999999999999\r\n\r\nhello", "bad length"}, {OK200 "Content-Length: 999999999999999\r\n\r\nhello", "larger than"},
        {OK200 "Transfer-Encoding: gzip\r\n\r\nhello", "transfer encoding"}, {OK200 "Transfer-Encoding: chunked, chunked\r\n\r\nhello", "transfer encoding"},
        {OK200 "Transfer-Encoding: chunked\r\nTransfer-Encoding: x\r\n\r\nhello", "transfer encoding"},
        {OK200 "Transfer-Encoding: chunked\r\n\r\nx\r\n", "bad chunk"}, {OK200 "Transfer-Encoding: chunked\r\n\r\n-1\r\n", "bad chunk"}, {OK200 "Transfer-Encoding: chunked\r\n\r\n5\r\nhello", "short"},
        {OK200 "Transfer-Encoding: chunked\r\n\r\n5\r\nhelloXX\r\n0\r\n\r\n", "bad chunk"}, {OK200 "Transfer-Encoding: chunked\r\n\r\n5\r\nhello\r\n", "short"},
        {OK200 "Transfer-Encoding: chunked\r\n\r\nffffffffffffffffff\r\nhello", "bad chunk"}, {OK200 "Transfer-Encoding: chunked\r\n\r\n5\r\nhello\r\n0\r\n", "short"},
        {OK200 "Transfer-Encoding: chunked\r\n\r\nfffffffffffffff\r\nhello", "short"},
        {OK200 "Content-Encoding: gzip\r\n\r\nhello", "damaged"}, {OK200 "Content-Encoding: br\r\n\r\nhello", "damaged"}, {OK200 "Content-Encoding: gzip, gzip\r\n\r\nhello", "damaged"},
    };
    for (int i = 0; i < COUNT(T); i++) {
        Buf p = {0};
        HttpRes r;
        buf_str(&p, "/raw/");
        url_encode(&p, T[i].raw, NULL);
        http_fault = NULL;
        CHECK(!http_do(h, &(HttpReq){.url = at_(p.p), .timeout = STEADY}, &r) && (strstr(r.err, T[i].expect) || (http_fault && strstr(http_fault, T[i].expect))), "case %d, %s: %s", i, T[i].expect, r.err);
        http_res_free(&r);
        buf_free(&p);
    }
    HttpRes r;
    CHECK(!http_do(h, &(HttpReq){.url = at_("/bad-gzip")}, &r) && strstr(r.err, "damaged"), "%s", r.err);
    http_res_free(&r);
    CHECK(!http_do(h, &(HttpReq){.url = at_("/bomb"), .max_size = 200000}, &r));
    http_res_free(&r);
    CHECK(!http_do(h, &(HttpReq){.url = at_("/big"), .max_size = 1000000}, &r) && strstr(r.err, "larger than"), "%s", r.err);
    http_res_free(&r);
    CHECK(http_do(h, &(HttpReq){.url = at_("/big"), .max_size = 3000000}, &r) && r.body.n == 3000000);
    http_res_free(&r);
}
static void test_requests(HttpClient *h) {
    HttpRes r;
    const char *hd[] = {"Authorization: Bearer x", "Content-Type: text/x", "Host: evil", "Content-Length: 7", "X-Y: z", NULL};
    int before;
    CHECK(http_do(h, &(HttpReq){.method = "POST", .url = at_("/echo"), .headers = hd, .body = "abc", .body_n = 3}, &r));
    CHECK(strstr(r.body.p, "POST /echo HTTP/1.1\r\n") && strstr(r.body.p, "Authorization: Bearer x\r\n") && strstr(r.body.p, "Content-Length: 3\r\n") &&
          !strstr(r.body.p, "evil") && !strstr(r.body.p, ": 7") && last_body.n == 3, "%s", r.body.p);
    http_res_free(&r);
    static const char *const evil[] = {"X: a\r\nY: b", "X: a\nY: b", "X y: z", "X", ": x", "X: a\x7f"};
    before = requests;
    for (int i = 0; i < COUNT(evil); i++) {
        CHECK(!http_do(h, &(HttpReq){.url = at_("/plain"), .headers = (const char *[]){evil[i], NULL}}, &r), "%s", evil[i]);
        http_res_free(&r);
    }
    CHECK(!http_do(h, &(HttpReq){.url = at_("/plain"), .method = "GET / HTTP/1.1\r\nX: y\r\n\r\nGET"}, &r));
    http_res_free(&r);
    CHECK(!http_do(h, &(HttpReq){.url = at_("/plain\r\nX: y")}, &r));
    http_res_free(&r);
    CHECK(!http_do(h, &(HttpReq){.url = "file:///etc/passwd"}, &r));
    http_res_free(&r);
    CHECK(!http_do(h, &(HttpReq){.url = "ftp://a.b/"}, &r) && strstr(r.err, "ftp"), "%s", r.err);
    http_res_free(&r);
    CHECK(requests == before, "a bad request went out");

    // A connection the server closed in the meantime
    for (int i = 0; i < 2; i++) {
        CHECK(http_do(h, &(HttpReq){.url = at_("/hang-up")}, &r)); // leaves it in the pool
        http_res_free(&r);
        if (i) usleep(300000); // noticed beforehand; without the wait only after sending
        before = requests;
        CHECK(http_do(h, &(HttpReq){.url = at_("/plain")}, &r) && r.status == 200, "%s", r.err);
        CHECK(requests == before + 1);
        http_res_free(&r);
    }
    // A POST that may have arrived is never sent again; a GET is
    for (int i = 0; i < 2; i++) {
        CHECK(http_do(h, &(HttpReq){.url = at_("/plain")}, &r));
        http_res_free(&r);
        before = requests;
        CHECK(!http_do(h, &(HttpReq){.url = at_("/vanish"), .method = i ? "POST" : "GET", .body = "x", .body_n = (size_t)i}, &r) && strstr(r.err, "without an answer"), "%s", r.err);
        CHECK(requests == before + 2 - i, "%s sent %d times", i ? "POST" : "GET", requests - before);
        http_res_free(&r);
    }
}

typedef struct { size_t calls, last, total, stop_at; bool backwards; } Meter;
static bool meter(size_t done, size_t total, void *user) {
    Meter *m = user;
    m->backwards |= done < m->last;
    m->calls++;
    m->last = done;
    m->total = total;
    return !m->stop_at || done < m->stop_at;
}
static bool no_more(size_t done, size_t total, void *user) { (void)total; size_t *most = user; *most = MAX(*most, done); return false; }
static void test_transfers(HttpClient *h) {
    enum { N = 5000000 };
    char *big = xmalloc(N);
    random_bytes(big, N);
    HttpRes r;
    Meter m = {0};
    CHECK(http_do(h, &(HttpReq){.url = at_("/plain"), .method = "POST", .body = big, .body_n = N, .progress = meter, .user = &m}, &r) && r.status == 200, "%s", r.err);
    CHECK(m.last == N && m.total == N && m.calls > 10 && !m.backwards && last_body.n == N && !memcmp(last_body.p, big, N), "%zu calls, %zu", m.calls, m.last);
    http_res_free(&r);
    m = (Meter){.stop_at = 1000000};
    CHECK(!http_do(h, &(HttpReq){.url = at_("/plain"), .method = "POST", .body = big, .body_n = N, .progress = meter, .user = &m}, &r) && str_eq(r.err, "Cancelled."), "%s", r.err);
    CHECK(m.last < 2000000);
    http_res_free(&r);
    // Whoever sends is asked before the first byte: a letter may have been encrypted meanwhile (583)
    size_t most = 0;
    CHECK(!http_do(h, &(HttpReq){.url = at_("/plain"), .method = "POST", .body = "secret", .body_n = 6, .progress = no_more, .user = &most}, &r) && str_eq(r.err, "Cancelled.") && r.unsent && !most, "%s, %zu", r.err, most);
    http_res_free(&r);
    m = (Meter){0};
    CHECK(http_do(h, &(HttpReq){.url = at_("/big"), .progress = meter, .user = &m}, &r) && m.last == 3000000 && m.total == 3000000);
    http_res_free(&r);
    CHECK(http_do(h, &(HttpReq){.url = at_("/refuse"), .method = "POST", .body = big, .body_n = N}, &r) && r.status == 413 && r.body.n == 3, "%s", r.err);
    http_res_free(&r);
    free(big);
}
static bool begun; // told before anything of the body came
static bool three_events(const void *p, size_t n, void *user) { (void)p; if (!n) { begun = !*(int *)user; return true; } return ++*(int *)user < 3; }
static double told; // when it was told something meanwhile, by its own clock
static void at_it(void) { if (!HAPPENS(atomic_load(&silent))) die("nobody asks"); atomic_store(&silent, 0); usleep(50000); told = calm_of(getpid()); }
static void *abort_soon(void *h) { at_it(); http_abort(h); return NULL; }
static void test_streams(HttpClient *h) {
    HttpRes r;
    int n = 0;
    CHECK(http_do(h, &(HttpReq){.url = at_("/events"), .on_data = three_events, .user = &n}, &r) && r.status == 200 && n == 3 && begun && !r.body.n, "%s, %d", r.err, n);
    begun = false;
    http_res_free(&r);
    n = 0;
    CHECK(http_do(h, &(HttpReq){.url = at_("/error"), .on_data = three_events, .user = &n}, &r) && r.status == 500 && !n && !begun && r.body.n == 4);
    http_res_free(&r);
    n = 0;
    CHECK(!http_do(h, &(HttpReq){.url = at_("/gzip"), .on_data = three_events, .user = &n}, &r) && str_eq(http_fault, "compressed stream") && !n, "%s", r.err);
    http_res_free(&r);
    double t = calm_s();
    CHECK(!http_do(h, &(HttpReq){.url = at_("/silence"), .timeout = 0.3}, &r) && strstr(r.err, "stopped answering"), "%s", r.err);
    CHECK(calm_s() - t < 1.5);
    http_res_free(&r);
    CHECK(HAPPENS(atomic_load(&silent))); // that one, however late it was read
    atomic_store(&silent, 0);
    pthread_t th;
    pthread_create(&th, NULL, abort_soon, h);
    CHECK(!http_do(h, &(HttpReq){.url = at_("/silence"), .timeout = 2 * STEADY}, &r) && str_eq(r.err, "Cancelled."), "%s", r.err);
    t = calm_s();
    http_res_free(&r);
    pthread_join(th, NULL);
    CHECK(t - told < 1.5, "%.1f s", t - told);
    CHECK(http_do(h, &(HttpReq){.url = at_("/plain")}, &r), "usable after an abort: %s", r.err);
    http_res_free(&r);
}

static void *wake_soon(void *h) { at_it(); http_awake(h); return NULL; }
static void *sleep_soon(void *h) { at_it(); atomic_fetch_add(&nights, 3600); http_awake(h); return NULL; }
static void test_sleep(HttpClient *h) {
    HttpRes r;
    pthread_t th;
    CHECK(http_do(h, &(HttpReq){.url = at_("/plain")}, &r)); http_res_free(&r);
    int lines = connections;
    CHECK(http_do(h, &(HttpReq){.url = at_("/plain")}, &r) && connections == lines); http_res_free(&r);
    atomic_fetch_add(&nights, 20); // whoever was at the other end may be gone, and would not say so
    http_awake(h); // nothing is running: nothing to end
    CHECK(http_do(h, &(HttpReq){.url = at_("/plain")}, &r) && connections == lines + 1, "%s, %d lines", r.err, connections - lines); http_res_free(&r);
    // It fell asleep over a request
    pthread_create(&th, NULL, sleep_soon, h);
    CHECK(!http_do(h, &(HttpReq){.url = at_("/silence"), .timeout = 2 * STEADY}, &r) && strstr(r.err, "slept"), "%s", r.err); http_res_free(&r);
    double t = calm_s();
    pthread_join(th, NULL);
    CHECK(t - told < 1.5, "%.1f s", t - told);
    CHECK(http_do(h, &(HttpReq){.url = at_("/plain")}, &r), "%s", r.err); http_res_free(&r);
    // One that began after waking up goes on
    pthread_create(&th, NULL, wake_soon, h);
    CHECK(!http_do(h, &(HttpReq){.url = at_("/silence"), .timeout = 0.4}, &r) && strstr(r.err, "stopped answering"), "%s", r.err); http_res_free(&r);
    pthread_join(th, NULL);
}

// ── Redirects ───────────────────────────────────────────────────
static void test_redirects(HttpClient *h) {
    HttpRes r;
    const char *hd[] = {"Authorization: Bearer x", "Cookie: c", "X-Y: z", "Content-Type: a/b", NULL};
    char url[4096];
    CHECK(http_do(h, &(HttpReq){.url = at_("/to/302/../echo"), .headers = hd}, &r) && r.status == 302); // not asked to follow
    http_res_free(&r);
    CHECK(http_do(h, &(HttpReq){.url = at_("/to/302/../../echo#f"), .headers = hd, .max_redirects = 3}, &r) && r.status == 200, "%s", r.err);
    CHECK(strstr(r.body.p, "Bearer x") && str_eq(r.final_url, at_("/echo")), "%s", r.final_url);
    http_res_free(&r);
    // "localhost" is another host than 127.0.0.1, though the same server
    snprintf(url, sizeof url, "/to/307/http://localhost:%d/echo", web_port);
    CHECK(!http_do(h, &(HttpReq){.url = at_(url), .headers = hd, .max_redirects = 3, .method = "POST", .body = "abc", .body_n = 3}, &r) && strstr(r.err, "refused"), "%s", r.err);
    http_res_free(&r);
    snprintf(url, sizeof url, "/to/302/http://localhost:%d/echo", web_port);
    CHECK(http_do(h, &(HttpReq){.url = at_(url), .headers = hd, .max_redirects = 3}, &r) && r.status == 200, "%s", r.err);
    CHECK(!strstr(r.body.p, "Bearer") && !strstr(r.body.p, "Cookie") && strstr(r.body.p, "X-Y: z"), "%s", r.body.p);
    http_res_free(&r);
    snprintf(url, sizeof url, "/to/302/http://localhost:%d/to/302/http://127.0.0.1:%d/echo", web_port, web_port);
    CHECK(http_do(h, &(HttpReq){.url = at_(url), .headers = hd, .max_redirects = 3}, &r) && !strstr(r.body.p, "Bearer"), "secrets come back: %s", r.body.p);
    http_res_free(&r);
    CHECK(http_do(h, &(HttpReq){.url = at_("/to/303/../../echo"), .headers = hd, .max_redirects = 3, .method = "POST", .body = "abc", .body_n = 3}, &r));
    CHECK(strstr(r.body.p, "GET /echo") && !strstr(r.body.p, "Content-") && !last_body.n, "%s", r.body.p);
    http_res_free(&r);
    CHECK(!http_do(h, &(HttpReq){.url = at_("/loop"), .max_redirects = 5}, &r) && strstr(r.err, "from one address"), "%s", r.err);
    http_res_free(&r);
    CHECK(!http_do(h, &(HttpReq){.url = at_("/to/302/file:///etc/passwd"), .max_redirects = 5}, &r));
    http_res_free(&r);
}

// ── HTTPS, and through a proxy ──────────────────────────────────
static Key key;
static Buf cert;
static char proxied_to[300], proxy_auth[300];
static int proxy_status = 200, behind_proxy;
static void serve_web(Server *s) { talk(&(Peer){.fd = s->fd, .tls = s}); }
static void pump(int a, int b) {
    char t[16384];
    struct pollfd p[2] = {{a, POLLIN, 0}, {b, POLLIN, 0}};
    int open = 3;
    while (open && poll(p, 2, STEADY * 1000) > 0)
        for (int i = 0; i < 2; i++) {
            if (!p[i].revents) continue;
            ssize_t r = recv(p[i].fd, t, sizeof t, 0);
            if (r > 0) { send(p[!i].fd, t, (size_t)r, MSG_NOSIGNAL); continue; }
            shutdown(p[!i].fd, SHUT_WR);
            p[i].fd = -1;
            open &= ~(1 << i);
            if (p[!i].fd < 0) return;
        }
}
static void *proxy(void *arg) {
    int fd = (int)(intptr_t)arg, c;
    while ((c = accept(fd, NULL, NULL)) >= 0) {
        char head[4096] = "";
        size_t n = 0;
        while (n < sizeof head - 1 && recv(c, head + n, 1, 0) == 1 && !strstr(head, "\r\n\r\n")) n++;
        sscanf(head, "CONNECT %299s", proxied_to); sscanf(head, "GET %299s", proxied_to);
        const char *a = strstr(head, "Proxy-Authorization: ");
        snprintf(proxy_auth, sizeof proxy_auth, "%.*s", a ? (int)strcspn(a, "\r") : 0, a ? a : "");
        char ans[100];
        snprintf(ans, sizeof ans, "HTTP/1.1 %d Whatever\r\nX: y\r\n\r\n", proxy_status);
        if (str_starts(head, "GET ")) snprintf(ans, sizeof ans, "HTTP/1.1 200 OK\r\nContent-Length: 5\r\nConnection: close\r\n\r\nproxy");
        send(c, ans, strlen(ans), MSG_NOSIGNAL);
        if (proxy_status == 200 && str_starts(head, "CONNECT ")) {
            struct sockaddr_in to = {.sin_family = AF_INET, .sin_port = htons((u16)behind_proxy), .sin_addr = {htonl(INADDR_LOOPBACK)}};
            int s = socket(AF_INET, SOCK_STREAM, 0);
            if (!connect(s, (struct sockaddr *)&to, sizeof to)) pump(c, s);
            close(s);
        }
        close(c);
    }
    return NULL;
}
static void test_https(void) {
    HttpClient *h = http_new();
    HttpRes r;
    char url[1000], env[100];
    Server s = {.key = &key, .chain = {&cert}, .serve = serve_web, .tickets = 1};
    srv_start(&s);
    snprintf(url, sizeof url, "https://localhost:%d/plain", s.port);
    for (int i = 0; i < 3; i++) { CHECK(http_do(h, &(HttpReq){.url = url}, &r) && r.body.n == 5, "%s", r.err); http_res_free(&r); } // same connection
    snprintf(url, sizeof url, "https://localhost:%d/to/302/http://127.0.0.1:%d/plain", s.port, web_port);
    CHECK(!http_do(h, &(HttpReq){.url = url, .max_redirects = 3}, &r) && strstr(r.err, "without encryption"), "%s", r.err);
    http_res_free(&r);
    http_free(h);
    srv_wait(&s);

    int port, fd = listen_here(&port);
    pthread_t t;
    pthread_create(&t, NULL, proxy, (void *)(intptr_t)fd);
    h = http_new();
    s = (Server){.key = &key, .chain = {&cert}, .serve = serve_web};
    srv_start(&s);
    behind_proxy = s.port;
    snprintf(env, sizeof env, "http://nino:p%%40ss@127.0.0.1:%d", port);
    setenv("HTTPS_PROXY", env, 1);
    CHECK(http_do(h, &(HttpReq){.url = "https://behind.test/plain"}, &r) && r.body.n == 5, "%s", r.err);
    CHECK(str_eq(proxied_to, "behind.test:443") && str_eq(proxy_auth, "Proxy-Authorization: Basic bmlubzpwQHNz"), "%s %s", proxied_to, proxy_auth);
    http_res_free(&r);
    http_free(h);
    srv_wait(&s);
    // The host of a picture must not know who comes back: no ticket goes along and none is kept, and the program does not say its name (667)
    tls_forget_tickets();
    s = (Server){.key = &key, .chain = {&cert}, .serve = serve_web, .tickets = 1, .conns = 5};
    srv_start(&s);
    behind_proxy = s.port;
    static const struct { bool picture, forget, known; } COMES[] = {{false}, {.known = true}, {.picture = true}, {.picture = true, .forget = true}, {false}};
    for (int i = 0; i < COUNT(COMES); i++) {
        if (COMES[i].forget) tls_forget_tickets();
        h = http_new();
        CHECK(http_do(h, &(HttpReq){.url = "https://behind.test/echo", .public_only = COMES[i].picture}, &r) && r.status == 200, "%d: %s", i, r.err);
        CHECK(r.body.p && !strstr(r.body.p, "User-Agent:") == COMES[i].picture && !strstr(r.body.p, "Cookie") && !strstr(r.body.p, "Referer"), "%d: %s", i, r.body.p);
        CHECK(s.saw_psk == COMES[i].known, "%d: the server %s", i, s.saw_psk ? "knows who comes" : "does not know who comes");
        http_res_free(&r);
        http_free(h);
    }
    srv_wait(&s);
    h = http_new();
    // Without encryption, as pictures in letters are asked for: past HTTPS_PROXY, but not past one that is meant for all
    CHECK(!http_do(h, &(HttpReq){.url = "http://behind.test/a/b.png?c"}, &r) && !str_starts(proxied_to, "http:"), "%s", r.err); http_res_free(&r);
    static const char *const NAMES[] = {"ALL_PROXY", "http_proxy"};
    for (int i = 0; i < 2; i++) {
        *proxied_to = *proxy_auth = 0;
        setenv(NAMES[i], i ? strchr(env, '@') + 1 : env, 1);
        CHECK(http_do(h, &(HttpReq){.url = "http://behind.test/a/b.png?c", .public_only = true}, &r) && r.body.n == 5 && !memcmp(r.body.p, "proxy", 5), "%s", r.err); http_res_free(&r);
        CHECK(str_eq(proxied_to, "http://behind.test:80/a/b.png?c") && str_eq(proxy_auth, i ? "" : "Proxy-Authorization: Basic bmlubzpwQHNz"), "%s %s", proxied_to, proxy_auth);
        CHECK(http_do(h, &(HttpReq){.url = at_("/plain")}, &r) && r.body.n == 5 && !str_ifind(proxied_to, "plain"), "%s", r.err); http_res_free(&r); // this computer is not behind it
        unsetenv(NAMES[i]);
    }
    proxy_status = 407;
    CHECK(!http_do(h, &(HttpReq){.url = "https://behind.test/plain"}, &r) && strstr(r.err, "name and password") && r.no_names, "%s", r.err);
    http_res_free(&r);
    proxy_status = 502;
    CHECK(!http_do(h, &(HttpReq){.url = "https://behind.test/plain"}, &r) && strstr(r.err, "refused to connect") && r.no_such && !r.no_names, "%s", r.err);
    http_res_free(&r);
    int nobody;
    close(listen_here(&nobody));
    char there[100];
    snprintf(there, sizeof there, "http://127.0.0.1:%d", nobody);
    setenv("HTTPS_PROXY", there, 1);
    CHECK(!http_do(h, &(HttpReq){.url = "https://behind.test/plain"}, &r) && strstr(r.err, "through the proxy") && strstr(r.err, "nothing answers") && r.no_names, "%s", r.err);
    http_res_free(&r);
    setenv("HTTPS_PROXY", env, 1);
    setenv("NO_PROXY", "x.example, .test", 1);
    CHECK(!http_do(h, &(HttpReq){.url = "https://behind.test:1/plain"}, &r) && !strstr(r.err, "proxy"), "%s", r.err);
    http_res_free(&r);
    unsetenv("NO_PROXY");
    setenv("HTTPS_PROXY", "socks5://127.0.0.1:1", 1);
    CHECK(!http_do(h, &(HttpReq){.url = "https://behind.test/plain"}, &r) && strstr(r.err, "http://host:port"), "%s", r.err);
    http_res_free(&r);
    unsetenv("HTTPS_PROXY");
    http_free(h);
    shutdown(fd, SHUT_RDWR);
    pthread_join(t, NULL);
    close(fd);
}

// ── DNS ─────────────────────────────────────────────────────────
static enum { D_GOOD, D_WRONG_ID, D_WRONG_NAME, D_TCP, D_LOOP, D_SELF, D_SHORT, D_NONE, D_NOISE, D_DOT, D_ALIAS } dns_mood;
static void dns_name(Buf *b, const char *s) { u8 t[256]; size_t n = put_name(t, s); buf_add(b, t, n); }
static void dns_srv_rr(Buf *b, const char *owner, int prio, int weight, int port, const char *target) {
    if (owner) dns_name(b, owner);
    else buf_add(b, "\xC0\x0C", 2);
    buf_add(b, "\0\x21\0\1\0\0\0\x3C", 8);
    size_t at = b->n + 2;
    buf_add(b, (u8[]){0, 0, (u8)(prio >> 8), (u8)prio, (u8)(weight >> 8), (u8)weight, (u8)(port >> 8), (u8)port}, 8);
    if (*target) dns_name(b, target); else buf_ch(b, 0);
    b->p[at - 1] = (char)(b->n - at);
}
static void dns_reply(const u8 *q, size_t n, bool tcp, Buf *b) {
    b->n = 0;
    buf_add(b, q, n);
    b->p[2] = (char)0x81; b->p[3] = (char)0x80;
    b->p[7] = 3;
    if (dns_mood == D_WRONG_ID) b->p[0] ^= 1;
    if (dns_mood == D_WRONG_NAME) b->p[13] ^= 1;
    if (dns_mood == D_TCP && !tcp) { b->p[2] |= 2; b->p[7] = 0; return; }
    if (dns_mood == D_NONE) { b->p[3] |= 3; b->p[7] = 0; return; }
    if (dns_mood == D_LOOP) { b->p[7] = 1; buf_add(b, "\xC0", 1); buf_ch(b, (char)(b->n - 1)); buf_add(b, "\0\x21\0\1\0\0\0\x3C\0\1x", 11); return; }
    if (dns_mood == D_DOT) { b->p[7] = 1; dns_srv_rr(b, NULL, 0, 0, 0, ""); return; }
    if (dns_mood == D_SELF) { // the target points to itself
        b->p[7] = 1;
        buf_add(b, "\xC0\x0C\0\x21\0\1\0\0\0\x3C\0\x08\0\1\0\1\1\xBB\xC0", 19);
        buf_ch(b, (char)(b->n - 1));
        return;
    }
    if (dns_mood == D_ALIAS) {
        b->p[7] = 2;
        dns_srv_rr(b, "real.example", 1, 1, 443, "a.example");
        buf_add(b, "\xC0\x0C\0\5\0\1\0\0\0\x3C\0\x0E", 12);
        dns_name(b, "real.example");
        return;
    }
    dns_srv_rr(b, NULL, 20, 0, 4443, "second.example");
    dns_srv_rr(b, NULL, 10, 5, 443, "first.example");
    dns_srv_rr(b, "forged.example", 1, 5, 443, "evil.example");
    if (dns_mood == D_SHORT) b->n -= 60;
    if (dns_mood == D_NOISE) { random_bytes(b->p + n, b->n - n); for (int i = 0; i < 3; i++) { u8 r[2]; random_bytes(r, 2); b->p[3 + r[0] % (b->n - 3)] = (char)r[1]; } }
}
static void *dns_udp(void *arg) {
    int fd = (int)(intptr_t)arg;
    u8 q[600];
    struct sockaddr_in from;
    socklen_t fl = sizeof from;
    ssize_t n;
    Buf b = {0};
    while ((n = recvfrom(fd, q, sizeof q, 0, (struct sockaddr *)&from, &fl)) > 0 && n > 1) {
        dns_reply(q, (size_t)n, false, &b);
        sendto(fd, b.p, b.n, 0, (struct sockaddr *)&from, fl);
    }
    buf_free(&b);
    return NULL;
}
static void *dns_tcp(void *arg) {
    int c = accept((int)(intptr_t)arg, NULL, NULL);
    u8 q[600];
    ssize_t n = recv(c, q, sizeof q, 0);
    Buf b = {0};
    if (n > 2) {
        dns_reply(q + 2, (size_t)n - 2, true, &b);
        u8 l[2] = {(u8)(b.n >> 8), (u8)b.n};
        send(c, l, 2, 0);
        usleep(10000);
        send(c, b.p, 20, 0);
        usleep(10000);
        send(c, b.p + 20, b.n - 20, 0);
    }
    buf_free(&b);
    close(c);
    return NULL;
}
static void test_dns(void) {
    int port, tcp = listen_here(&port), udp = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons((u16)port), .sin_addr = {htonl(INADDR_LOOPBACK)}};
    CHECK(!bind(udp, (struct sockaddr *)&a, sizeof a));
    write_file(work_file("resolv.conf"), "# x\nsearch a.b\nnameserver 127.0.0.1\noptions edns0\n", 50, 0600);
    conf_path = work_file("resolv.conf");
    dns_port = port;
    pthread_t t, t2;
    pthread_create(&t, NULL, dns_udp, (void *)(intptr_t)udp);
    pthread_create(&t2, NULL, dns_tcp, (void *)(intptr_t)tcp);
    Srv s[4];
    const char *name = "_jmap._tcp.Example.com";
    CHECK(dns_srv(name, s, 4) == 2 && str_eq(s[0].target, "first.example") && s[0].port == 443 && str_eq(s[1].target, "second.example") && s[1].port == 4443 && s[1].prio == 20);
    CHECK(dns_srv(name, s, 1) == 1);
    // Whoever has to go through a proxy does not want the name server at home to hear with whom he has his mail (671)
    setenv("ALL_PROXY", "http://127.0.0.1:1", 1);
    CHECK(dns_srv(name, s, 4) == 0);
    setenv("NO_PROXY", "example.com", 1);
    CHECK(dns_srv(name, s, 4) == 2);
    unsetenv("ALL_PROXY"), unsetenv("NO_PROXY");
    dns_mood = D_TCP;
    CHECK(dns_srv(name, s, 4) == 2 && str_eq(s[0].target, "first.example"), "over TCP");
    dns_mood = D_ALIAS;
    CHECK(dns_srv(name, s, 4) == 1 && str_eq(s[0].target, "a.example"), "alias");
    for (dns_mood = D_LOOP; dns_mood <= D_NONE; dns_mood++) if (dns_mood != D_SHORT) CHECK(dns_srv(name, s, 4) == 0, "%d", dns_mood);
    dns_mood = D_DOT;
    CHECK(dns_srv(name, s, 4) == 0);
    dns_mood = D_SHORT;
    CHECK(dns_srv(name, s, 4) <= 1);
    CHECK(dns_srv("a..b", s, 4) == 0 && dns_srv("", s, 4) == 0);
    // Forged answers: right server, wrong number or question. Read without the wait of a real question
    u8 q[] = {1, 2, 1, 0, 0, 1, 0, 0, 0, 0, 0, 0, 1, 'a', 1, 'b', 0, 0, 33, 0, 1};
    Buf b = {0};
    for (dns_mood = D_GOOD; dns_mood <= D_WRONG_NAME; dns_mood++) {
        dns_reply(q, sizeof q, false, &b);
        CHECK(answers((Packet){q, sizeof q}, (Packet){(u8 *)b.p, b.n}) == (dns_mood == D_GOOD));
    }
    dns_mood = D_NOISE;
    for (int i = 0; i < 50000; i++) {
        SrvList l = {0};
        dns_reply(q, sizeof q, false, &b);
        u8 *exact = xmalloc(b.n); // so that the sanitizer sees one byte too many
        memcpy(exact, b.p, b.n);
        each_record((Packet){exact, b.n}, "a.b", T_SRV, on_srv, &l);
        free(exact);
    }
    buf_free(&b);
    sendto(udp, "", 0, 0, (struct sockaddr *)&a, sizeof a);
    pthread_join(t, NULL);
    pthread_join(t2, NULL);
    close(udp);
    close(tcp);
}

int main(void) {
    work_begin();
    const char *vars[] = {"HTTPS_PROXY", "https_proxy", "ALL_PROXY", "all_proxy", "NO_PROXY", "no_proxy"};
    for (int i = 0; i < COUNT(vars); i++) unsetenv(vars[i]);
    Key ca_key = key_new(PK_P256);
    key = key_new(PK_P256);
    Buf ca = cert_make(&(Spec){.subject = "Test CA", .issuer = "Test CA", .key = &ca_key, .by = &ca_key, .ca = true}), pem = {0};
    cert = cert_make(&(Spec){.subject = "server", .issuer = "Test CA", .key = &key, .by = &ca_key, .san = "localhost behind.test"});
    pem_add(&pem, &ca);
    write_file(work_file("roots.pem"), pem.p, pem.n, 0600);
    setenv("SSL_CERT_FILE", work_file("roots.pem"), 1);
    int fd = listen_here(&web_port);
    pthread_t t;
    pthread_create(&t, NULL, web, (void *)(intptr_t)fd);
    HttpClient *h = http_new();
    test_urls();
    test_answers(h);
    test_nonsense(h);
    test_requests(h);
    test_transfers(h);
    test_streams(h);
    test_sleep(h);
    test_redirects(h);
    http_free(h);
    test_https();
    test_dns();
    stop_web = true;
    shutdown(fd, SHUT_RDWR);
    pthread_join(t, NULL);
    close(fd);
    usleep(50000);
    buf_free(&last_body);
    buf_free(&ca);
    buf_free(&cert);
    buf_free(&pem);
    tls_forget_tickets();
    work_end();
    printf("%d checks, %d failed\n", checks, failures);
    return failures > 0;
}
