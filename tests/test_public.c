// uses: base/base.c net/http.c net/tls.c net/url.c net/dns.c crypto/*.c draw/image*.c draw/inflate.c
// Addresses out of letters must not lead to this computer or the home network,
// by whatever name; checked where the connection is made.
#include "../src/net/net.c"
#include "steady.h"
#include <arpa/inet.h>

static int bad;
#define CHECK(c) ((c) ? (void)0 : (void)(bad++, printf("line %d: %s\n", __LINE__, #c)))
static atomic_int visits;
static int listener;
static void *serve(void *user) {
    (void)user;
    for (int c; (c = accept(listener, NULL, NULL)) >= 0; close(c)) {
        char t[2048];
        atomic_fetch_add(&visits, 1);
        if (read(c, t, sizeof t) > 0) (void)!write(c, "HTTP/1.1 200 OK\r\nContent-Length: 2\r\nKeep-Alive: timeout=30\r\n\r\nhi", 65);
        usleep(200000);
    }
    return NULL;
}
static bool open_to_all(const char *text) {
    struct sockaddr_in a = {.sin_family = AF_INET};
    struct sockaddr_in6 b = {.sin6_family = AF_INET6};
    if (inet_pton(AF_INET, text, &a.sin_addr) == 1) return public_address((struct sockaddr *)&a);
    CHECK(inet_pton(AF_INET6, text, &b.sin6_addr) == 1);
    return public_address((struct sockaddr *)&b);
}
int main(void) {
    static const char *const CLOSED[] = {"127.0.0.1", "127.9.9.9", "0.0.0.0", "10.1.2.3", "172.16.0.1", "172.31.255.255", "192.168.1.1", "169.254.169.254", "100.64.0.1", "100.127.0.1", "224.0.0.1",
        "255.255.255.255", "198.18.0.1", "192.0.0.8", "::1", "::", "fe80::1", "fc00::1", "fd12:3456::1", "ff02::1", "::ffff:127.0.0.1", "::ffff:192.168.0.1", "64:ff9b::a00:1", "2002:c0a8:101::1", "::127.0.0.1", "2001::1"};
    static const char *const OPEN[] = {"1.1.1.1", "172.15.0.1", "172.32.0.1", "100.63.0.1", "100.128.0.1", "192.167.1.1", "2606:4700::1111", "2a00:1450:4001::1", "::ffff:8.8.8.8", "64:ff9b::808:808"};
    for (int i = 0; i < COUNT(CLOSED); i++) if (open_to_all(CLOSED[i])) { bad++; printf("%s passes\n", CLOSED[i]); }
    for (int i = 0; i < COUNT(OPEN); i++) if (!open_to_all(OPEN[i])) { bad++; printf("%s does not pass\n", OPEN[i]); }

    struct sockaddr_in at = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    socklen_t n = sizeof at;
    listener = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    CHECK(!bind(listener, (struct sockaddr *)&at, sizeof at) && !listen(listener, 5) && !getsockname(listener, (struct sockaddr *)&at, &n));
    pthread_t t;
    pthread_create(&t, NULL, serve, NULL);
    HttpClient *c = http_new();
    static const char *const NAMES[] = {"127.0.0.1", "localhost", "2130706433", "0x7f.1", "[::ffff:127.0.0.1]"};
    char url[100];
    for (int i = -1; i < COUNT(NAMES); i++) { // first without the rule: that leaves a connection behind, which must not be used
        HttpRes r;
        snprintf(url, sizeof url, "http://%s:%d/x.png", NAMES[MAX(i, 0)], ntohs(at.sin_port));
        bool ok = http_do(c, &(HttpReq){.url = url, .timeout = STEADY, .public_only = i >= 0}, &r);
        if (ok != (i < 0)) { bad++; printf("%s: %d %s\n", url, r.status, r.err); }
        if (i == 0) CHECK(strstr(r.err, "private network"));
        http_res_free(&r);
    }
    CHECK(atomic_load(&visits) == 1);
    http_free(c);
    printf(bad ? "%d wrong\n" : "public: good\n", bad);
    return bad != 0;
}
