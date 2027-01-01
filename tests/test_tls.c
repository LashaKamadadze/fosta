// uses: base/base.c crypto/x509.c crypto/hash.c crypto/curve.c crypto/rsa.c crypto/base64.c crypto/aead.c
// TLS 1.3 against the server in tests/net/server.h, which can get everything
// wrong, and against openssl s_server.
#include "net/net.h"
#include "net/server.h"
#include "net/tls.h"
#include "../src/net/net.c"
#include <time.h>
// The clock of src/net/tls.c: the real one, or one that the test moves itself
static i64 given_ms;
static int test_clock(clockid_t of, struct timespec *t) { if (!given_ms || of != CLOCK_BOOTTIME) return clock_gettime(of, t); t->tv_sec = given_ms / 1000; t->tv_nsec = given_ms % 1000 * 1000000; return 0; }
#define clock_gettime test_clock
#include "../src/net/tls.c"
#undef clock_gettime
#include "steady.h"
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/wait.h>

static Key ca_key, wrong_key, keys[3];
static Buf ca, leaf[3], expired, wrong_host, untrusted, client_only, unsigned_key, must;
static const char *const KEY_NAMES[] = {"Ed25519", "P-256", "P-384"};

static bool say(Conn *c, const void *p, size_t n) { // sends and expects the same back
    u8 *b = xmalloc(n);
    size_t at = 0;
    bool ok = net_write(c, p, n);
    while (ok && at < n) {
        ssize_t r = net_read(c, b + at, n - at);
        if (r <= 0) ok = false;
        else at += (size_t)r;
    }
    ok = ok && !memcmp(b, p, n);
    free(b);
    return ok;
}
static Server good_server(void) { return (Server){.key = &keys[1], .other_key = &keys[0], .chain = {&leaf[1]}}; }

// ── What must work ──────────────────────────────────────────────
static void run_good(Server s, const char *what, int rounds) {
    char err[768] = "";
    s.conns = rounds;
    srv_start(&s);
    for (int i = 0; i < rounds; i++) {
        Conn *c = net_connect("localhost", s.port, true, STEADY, err);
        CHECK(c, "%s: %s", what, err);
        if (!c) break;
        CHECK(say(c, "hello", 5) && say(c, "again", 5), "%s: %s", what, net_error(c));
        CHECK(str_eq(s.sni, "localhost") && s.saw_alpn && s.saw_status && !s.saw_early && s.client_ok, "%s", what);
        if (i) CHECK(s.saw_psk == (s.tickets > 0) && s.resumed == (s.tickets > 0 && !s.refuse_tickets), "%s: resumed %d", what, s.resumed);
        net_close(c);
    }
    srv_wait(&s);
    CHECK(s.alert == 0, "%s: goodbye missing (%d)", what, s.alert);
}
static void test_good(void) {
    static const int suites[] = {0x1301, 0x1302, 0x1303}, groups[] = {0x1D, 0x17, 0x18};
    char what[100];
    for (int i = 0; i < 27; i++) { // every suite with every group and every kind of key
        int k = i / 9, g = groups[i / 3 % 3];
        Server s = {.suite = suites[i % 3], .key = &keys[k], .chain = {&leaf[k]}};
        if (g == 0x18) s.retry_group = g;
        else s.group = g;
        snprintf(what, sizeof what, "suite %x, group %x, %s", s.suite, g, KEY_NAMES[k]);
        run_good(s, what, 1);
    }
    Server s = good_server();
    s.retry_cookie = true;
    run_good(s, "retry with a cookie only", 1);
    s.retry_group = 0x18;
    run_good(s, "retry with cookie and group", 1);
    s = good_server(); s.request_cert = true;
    run_good(s, "server asks for a certificate", 1);
    s = good_server(); s.dribble = true;
    run_good(s, "messages in pieces", 1);
    s = good_server(); s.pad = true;
    run_good(s, "padding", 1);
    s = good_server(); s.update = 1;
    run_good(s, "new keys all the time", 1);
    // The version in a record says at the first one whether this is TLS, and nothing after that (5.1): also behind a request for another key share
    for (int i = 0; i < 4; i++) {
        s = good_server(); s.odd = true; s.retry_group = i & 1 ? 0x18 : 0; s.dribble = i & 2;
        run_good(s, "records of version 9.9", 1);
    }
    // Whoever is asked several times before he has something to say answers once (RFC 8446, 4.6.3): BoGo's KeyUpdate-Requested
    s = good_server(); s.update = 3;
    srv_start(&s);
    char err[768] = "";
    Conn *c = net_connect("localhost", s.port, true, STEADY, err);
    CHECK(c && say(c, "hello", 5) && say(c, "again", 5) && say(c, "more", 4), "%s", err);
    net_close(c);
    srv_wait(&s);
    CHECK(s.updates == 2 && s.alert == 0, "%d times new keys", s.updates);
    for (int i = 0; i < 3; i++) {
        s = good_server(); s.tickets = 1 + i; s.suite = suites[i];
        run_good(s, "resumption", 3);
        s.retry_group = 0x18;
        run_good(s, "resumption after a retry", 2);
        s.retry_group = 0; s.refuse_tickets = true;
        run_good(s, "ticket refused", 2);
    }
}
static void test_large(void) {
    enum { N = 3000000 };
    u8 *p = xmalloc(N);
    random_bytes(p, N);
    for (int suite = 0x1301; suite <= 0x1303; suite++) {
        Server s = good_server();
        s.suite = suite;
        s.dribble = true;
        srv_start(&s);
        char err[768];
        Conn *c = net_connect("localhost", s.port, true, STEADY, err);
        CHECK(c, "%s", err);
        double t = now_s();
        bool ok = c != NULL;
        for (int at = 0; ok && at < N; at += 100000) ok = say(c, p + at, 100000);
        CHECK(ok, "%s", c ? net_error(c) : "");
        printf("suite %x: %.0f MB/s there and back\n", suite, N / 1e6 / (now_s() - t));
        net_close(c);
        srv_wait(&s);
    }
    free(p);
}

// ── What must fail ──────────────────────────────────────────────
typedef struct { const char *what; Bug bug; int alert; const char *text; bool later; } Bad; // alert -1: none is sent
static const Bad BAD[] = {
    {"wrong session id", B_SESSION, 47, "session id"}, {"suite not offered", B_SUITE, 47, "cipher"}, {"compression", B_COMPRESSION, 47, "ServerHello"},
    {"TLS 1.2 only", B_OLD, 70, "TLS 1.3; the server has to be updated"}, {"downgrade", B_DOWNGRADE, 47, "weakening the encryption"},
    {"version 1.2 in the extension", B_VERSION, 47, "version"}, {"another old number", B_OLD_NUMBER, 47, "version"}, {"extension twice", B_EXT_TWICE, 47, "repeated"}, {"unknown extension", B_EXT_UNKNOWN, 110, "nobody asked"},
    {"no key share", B_NO_SHARE, 109, "no key share"}, {"group not offered", B_GROUP, 47, "key share"}, {"all-zero point", B_ZERO_POINT, 47, "key share"},
    {"point off the curve", B_OFF_CURVE, 47, "key share"}, {"hello cut short", B_HELLO_SHORT, 50, "malformed"}, {"hello too long", B_HELLO_LONG, 50, "malformed"},
    {"ticket accepted that was not sent", B_PSK_UNASKED, 110, "nobody asked"}, {"hello and more in one record", B_HELLO_JOINED, 10, "change of keys"},
    {"cookie in the hello", B_HELLO_COOKIE, 47, "misplaced"},
    {"second retry", B_RETRY_TWICE, 10, "second retry"}, {"retry for the same group", B_RETRY_SAME, 47, "retry"}, {"retry for nothing", B_RETRY_NOTHING, 47, "retry"},
    {"suite changed after the retry", B_RETRY_SUITE, 47, "cipher changed"}, {"retry for an unknown group", B_RETRY_GROUP, 47, "retry"},
    {"other protocol", B_ALPN, 47, "protocol nobody"}, {"unknown extension inside", B_EE_UNKNOWN, 110, "nobody asked"}, {"key share inside", B_EE_SHARE, 47, "misplaced"},
    {"extensions left out", B_EE_SKIPPED, 10, "out of order"}, {"no certificate", B_CERT_EMPTY, 50, "no certificate"}, {"certificate with a context", B_CERT_CONTEXT, 47, "context"},
    {"certificate left out", B_CERT_SKIPPED, 10, "out of order"}, {"certificate twice", B_CERT_TWICE, 10, "out of order"}, {"broken certificate", B_CERT_GARBAGE, 42, "damaged"},
    {"extension at the certificate", B_CERT_EXT, 110, "nobody asked"}, {"certificate request without types", B_REQUEST_BARE, 109, "signature types"},
    {"bad signature", B_VERIFY_BAD, 51, "could not prove"}, {"PKCS#1 signature", B_VERIFY_PKCS1, 47, "signature type"}, {"signed by another key", B_VERIFY_OTHER_KEY, 51, "could not prove"},
    {"signed as a client", B_VERIFY_CLIENT, 51, "could not prove"}, {"signature left out", B_VERIFY_SKIPPED, 10, "out of order"},
    {"wrong Finished", B_FINISHED_BAD, 51, "altered on the way"}, {"short Finished", B_FINISHED_SHORT, 50, "malformed Finished"}, {"more after Finished", B_FINISHED_JOINED, 10, "change of keys"},
    {"altered record", B_ALTERED, 20, "damaged or altered"}, {"tiny record", B_TINY, 20, "too short"}, {"oversize record", B_OVERSIZE, 22, "too long"}, {"oversize content", B_OVERSIZE_INSIDE, 22, "too long"},
    {"record of zeros", B_ZEROS, 10, "without a type"}, {"unknown record type", B_TYPE, 10, "unknown record"}, {"not encrypted", B_UNENCRYPTED, 10, "unencrypted"},
    {"empty record", B_EMPTY, 10, "empty record"}, {"interrupted message", B_INTERRUPTED, 10, "ChangeCipherSpec"}, {"bad ChangeCipherSpec", B_CCS_BAD, 10, "ChangeCipherSpec"},
    {"16 MB message", B_HUGE_MESSAGE, 47, "too long"},
    {"closed at once", B_CLOSE_EARLY, -1, "instead of starting"}, {"closed in the middle", B_CLOSE_MIDDLE, -1, "instead of starting"}, {"goodbye in the middle", B_NOTIFY_EARLY, -1, "before it was ready"},
    {"plain text", B_TEXT, -1, "does not answer with TLS"}, {"alert: version", B_ALERT_VERSION, -1, "needs TLS 1.3"}, {"alert: handshake", B_ALERT_HANDSHAKE, -1, "does not support TLS 1.3"},
    {"alert: name", B_ALERT_NAME, -1, "does not know the name"}, {"silence", B_SILENT, -1, "stopped answering"},
    {"cut off", B_CUT, -1, "cut off", true}, {"cut off inside a record", B_CUT_RECORD, -1, "cut off", true}, {"altered data", B_DATA_ALTERED, 20, "damaged or altered", true},
    {"record again", B_REPLAY, 20, "damaged or altered", true}, {"bad key update", B_UPDATE_BAD, 47, "key update", true}, {"flood of key updates", B_UPDATE_FLOOD, 10, "too many", true},
    {"more after a key update", B_UPDATE_JOINED, 10, "change of keys", true}, {"late certificate request", B_LATE_REQUEST, 10, "out of order", true},
    {"late ChangeCipherSpec", B_LATE_CCS, 10, "ChangeCipherSpec", true}, {"unknown message", B_LATE_HELLO, 10, "out of order", true}, {"bad ticket", B_TICKET_BAD, 50, "ticket", true},
    {"flood of nothing", B_EMPTY_FLOOD, 10, "too many", true}, {"unencrypted data", B_LATE_PLAIN, 20, "too short", true},
};
static void run_bad(Server *s, const char *what, int alert, const char *text, bool later) {
    char err[768] = "", big[512] = {0};
    tls_fault = NULL;
    srv_start(s);
    Conn *c = net_connect("localhost", s->port, true, s->bug == B_SILENT ? 0.4 : STEADY, err);
    CHECK(!!c == later, "%s: %s", what, c ? "accepted" : err);
    if (c && later) {
        bool ok = say(c, "hello", 5);
        ssize_t r = ok ? net_read(c, big, sizeof big) : -1;
        CHECK(r < 0, "%s: went unnoticed", what);
        CHECK(net_read(c, big, 1) < 0 && !net_write(c, "x", 1), "%s: goes on after an error", what);
        snprintf(err, sizeof err, "%s", net_error(c));
    }
    net_close(c);
    srv_wait(s);
    CHECK(strstr(err, text) || (tls_fault && strstr(tls_fault, text)), "%s: %s (%s)", what, err, tls_fault ? tls_fault : "");
    CHECK(s->alert == alert, "%s: alert %d, not %d", what, s->alert, alert);
}
static void test_bad(void) {
    int n = COUNT(BAD);
    for (int i = 0; i < COUNT(BAD); i++) {
        Server s = good_server();
        s.bug = BAD[i].bug;
        if (s.bug == B_OFF_CURVE) s.group = 0x17;
        if (s.bug == B_RETRY_SUITE) s.retry_group = 0x18;
        run_bad(&s, BAD[i].what, BAD[i].alert, BAD[i].text, BAD[i].later);
    }
    for (int i = 0; i < 2; i++) { // "I know this name" is right only where one was said, and an address is none
        Server s = good_server();
        char err[768] = "";
        s.bug = B_EE_NAME;
        srv_start(&s);
        tls_fault = NULL;
        Conn *c = net_connect(i ? "127.0.0.1" : "localhost", s.port, true, STEADY, err);
        CHECK(!!c == !i && (!i || (str_eq(tls_fault, "extension nobody asked for"))), "the name taken note of, %d: %s", i, err);
        net_close(c);
        srv_wait(&s);
        CHECK(s.alert == (i ? 110 : 0), "the name taken note of, %d: alert %d", i, s.alert);
    }
    const struct { const char *what; const Buf *cert; int alert; const char *text; } certs[] = {
        {"expired", &expired, 45, "expired on"}, {"other host", &wrong_host, 42, "not for localhost"}, {"unknown authority", &untrusted, 48, "does not trust"},
        {"for clients", &client_only, 43, "not meant for servers"}, {"key may not sign", &unsigned_key, 43, "to sign"},
    };
    for (int i = 0; i < COUNT(certs); i++, n++) {
        Server s = good_server();
        s.chain[0] = certs[i].cert;
        run_bad(&s, certs[i].what, certs[i].alert, certs[i].text, false);
    }
    printf("%d ways to be wrong\n", n);
    // A ticket accepted under a number that was never sent
    Server s = good_server();
    char err[768];
    s.tickets = 1; s.conns = 2;
    srv_start(&s);
    Conn *c = net_connect("localhost", s.port, true, STEADY, err);
    CHECK(c && say(c, "x", 1));
    s.bug = B_PSK_INDEX;
    net_close(c);
    CHECK(!net_connect("localhost", s.port, true, STEADY, err) && str_eq(tls_fault, "ticket nobody offered"), "%s", err);
    srv_wait(&s);
}

// Whether the certificate was revoked: the answer that the server brings along
static void test_staple(void) {
    enum { FINE, REVOKED, MISSING, BROKEN };
    Answer good = {.of = &leaf[1], .issuer = &ca, .by = &ca_key, .from = -1, .to = 24}, revoked = good, old = good, for_must = good;
    revoked.status = 1; old.from = -90; old.to = -30; for_must.of = &must;
    Buf a_good = answer_make(&good), a_revoked = answer_make(&revoked), a_old = answer_make(&old), a_must = answer_make(&for_must), junk = {0};
    buf_str(&junk, "nonsense");
    const struct { const char *what; const Buf *cert, *answer, *second; Bug bug; int alert; const char *text; } T[] = {
        {"a good answer", &leaf[1], &a_good}, {"an old answer", &leaf[1], &a_old}, {"nonsense", &leaf[1], &junk}, {"the answer to another one", &leaf[1], &a_must},
        {"an answer about the authority", &leaf[1], &a_good, &junk}, {"asked for, and there", &must, &a_must},
        {"revoked", &leaf[1], &a_revoked, NULL, 0, 44, "has been revoked"},
        {"asked for, and missing", &must, NULL, NULL, 0, 113, "fresh proof"}, {"asked for, and nonsense", &must, &junk, NULL, 0, 113, "fresh proof"},
        {"another kind", &leaf[1], &a_good, NULL, B_STAPLE_KIND, 50, "certificate status"}, {"empty", &leaf[1], &a_good, NULL, B_STAPLE_EMPTY, 50, "certificate status"},
        {"too long", &leaf[1], &a_good, NULL, B_STAPLE_LONG, 50, "certificate status"}, {"twice", &leaf[1], &a_good, NULL, B_STAPLE_TWICE, 47, "repeated"},
        {"in the wrong place", &leaf[1], &a_good, NULL, B_STAPLE_EARLY, 47, "misplaced"},
    };
    for (int i = 0; i < COUNT(T); i++) {
        Server s = good_server();
        s.chain[0] = T[i].cert; s.staple[0] = T[i].answer; s.bug = T[i].bug;
        if (T[i].second) s.chain[1] = &ca, s.staple[1] = T[i].second;
        if (T[i].alert) run_bad(&s, T[i].what, T[i].alert, T[i].text, false);
        else run_good(s, T[i].what, 1);
    }
    // A ticket does not outlive the answer: this one ends in a moment, and within the allowance for clocks that are wrong
    Answer brief = good;
    brief.from = -5; brief.to = 0;
    Buf a_brief = answer_make(&brief);
    for (int i = 0; i < 2; i++) {
        char err[768] = "";
        Server s = good_server();
        s.staple[0] = i ? &a_good : &a_brief; s.tickets = 1; s.conns = 2;
        srv_start(&s);
        for (int k = 0; k < 2; k++) {
            Conn *c = net_connect("localhost", s.port, true, STEADY, err);
            CHECK(c && say(c, "x", 1), "%s", err);
            CHECK(s.saw_psk == (k && i), "answer %d, time %d: ticket %d", i, k, s.saw_psk);
            net_close(c);
        }
        srv_wait(&s);
        tls_forget_tickets();
    }
    Buf *all[] = {&a_good, &a_revoked, &a_old, &a_must, &a_brief, &junk};
    for (int i = 0; i < COUNT(all); i++) buf_free(all[i]);
}

// How old the ticket is, to the millisecond (RFC 8446, 4.2.11.1), by a clock that this test gives (test_clock): it stands still while the two talk, and goes on by
// so much in between. BoGo's runner counts in whole seconds of a clock of its own, so it cannot tell this (tests/net/bogo.py)
static void test_ticket_age(void) {
    static const u32 LATER[] = {0, 1, 999, 1000, 1001, 1234567, 3599999, 3600000, 3600001, 7654321, 86399999}; // the server's ticket holds for an hour, and not a millisecond more: seven ages, and four that are over
    for (int i = 0; i < COUNT(LATER); i++) {
        char err[768] = "";
        Server s = good_server();
        const bool over = LATER[i] >= 3600000;
        s.tickets = 1; s.conns = 2;
        given_ms = 1000000007;
        srv_start(&s);
        Conn *c = net_connect("localhost", s.port, true, STEADY, err);
        CHECK(c && say(c, "x", 1), "%s", err);
        net_close(c);
        given_ms += LATER[i];
        c = net_connect("localhost", s.port, true, STEADY, err);
        CHECK(c && say(c, "x", 1) && s.resumed == !over, "%u ms: %s", LATER[i], err);
        if (!over) CHECK(s.ticket_age == LATER[i], "%u ms, and it is %u", s.ticket_age, LATER[i]);
        net_close(c);
        srv_wait(&s);
        tls_forget_tickets();
    }
    given_ms = 0;
}

// ── Sockets ─────────────────────────────────────────────────────
static double told; // when it was, by the clock of whoever waits
static void *abort_soon(void *p) { usleep(100000); told = calm_of(getpid()); net_abort(p); return NULL; }
static void test_sockets(void) {
    char err[768] = "", b[10];
    int port;
    int fd = listen_here(&port);
    Conn *c = net_connect("127.0.0.1", port, false, STEADY, err);
    CHECK(c, "%s", err);
    net_set_timeout(c, 0.1);
    double t = calm_s();
    CHECK(net_read(c, b, 1) < 0 && strstr(net_error(c), "stopped answering"));
    CHECK(calm_s() - t < 1);
    pthread_t th;
    net_set_timeout(c, 2 * STEADY);
    pthread_create(&th, NULL, abort_soon, c);
    CHECK(net_read(c, b, 1) < 0 && str_eq(net_error(c), "Cancelled."), "%s", net_error(c));
    t = calm_s();
    pthread_join(th, NULL);
    CHECK(t - told < 1.5, "%.1f s", t - told);
    net_close(c);
    close(fd);
    CHECK(!net_connect("127.0.0.1", port, false, STEADY, err) && strstr(err, "nothing answers on port"), "%s", err);
    CHECK(!net_connect("a b", 443, false, 5, err) && strstr(err, "not a valid server name"), "%s", err);
    CHECK(!net_connect("127.0.0.1", 0, false, 5, err));
}

// Which addresses a picture in a letter may lead to: judged by what is connected to
static struct addrinfo *address(const char *text, int port, struct addrinfo *next) {
    struct addrinfo hint = {.ai_socktype = SOCK_STREAM, .ai_flags = AI_NUMERICHOST | AI_NUMERICSERV}, *a = NULL;
    char p[12];
    snprintf(p, sizeof p, "%d", port);
    if (getaddrinfo(text, p, &hint, &a)) die("bad address in the test: %s", text);
    a->ai_next = next;
    return a;
}
static void test_open_net(void) {
    static const char *const CLOSED[] = {
        "127.0.0.1", "127.255.1.2", "0.0.0.0", "::1", "::",                     // this computer
        "10.0.0.1", "172.16.0.1", "172.31.255.254", "192.168.1.1", "100.64.0.1", // private
        "169.254.169.254", "fe80::1", "febf::1",                                // link-local
        "fc00::1", "fdff:1::1",                                                 // unique-local
        "::ffff:127.0.0.1", "::ffff:10.0.0.1", "::ffff:192.168.0.1", "::ffff:169.254.1.1", "64:ff9b::7f00:1", "2002:7f00:1::", // IPv4 inside IPv6
        "224.0.0.1", "255.255.255.255", "ff02::1"};
    static const char *const OPEN_NET[] = {"9.9.9.9", "172.15.0.1", "172.32.0.1", "192.169.0.1", "100.128.0.1", "2620:fe::fe", "::ffff:9.9.9.9"};
    const struct addrinfo *out[MAX_TRIES];
    int port, why, fd = listen_here(&port), won;
    Cancel stop;
    net_cancel_init(&stop);
    for (int i = 0; i < COUNT(CLOSED); i++) {
        struct addrinfo *a = address(CLOSED[i], port, NULL);
        CHECK(!order_addresses(a, true, out) && order_addresses(a, false, out) == 1, "%s", CLOSED[i]);
        CHECK(race(a, true, now_s() + STEADY, &stop, &why) < 0 && why == EPERM, "%s", CLOSED[i]);
        freeaddrinfo(a);
    }
    for (int i = 0; i < COUNT(OPEN_NET); i++) { // only sorted, not connected to
        struct addrinfo *a = address(OPEN_NET[i], 443, NULL);
        CHECK(order_addresses(a, true, out) == 1, "%s", OPEN_NET[i]);
        freeaddrinfo(a);
    }
    // A name with a public and a private address: only the public one is ever tried, wherever it stands
    for (int first = 0; first < 2; first++) {
        struct addrinfo *b = address(first ? "9.9.9.9" : "127.0.0.1", port, NULL), *a = address(first ? "127.0.0.1" : "9.9.9.9", port, b);
        CHECK(order_addresses(a, true, out) == 1 && ((const struct sockaddr_in *)out[0]->ai_addr)->sin_addr.s_addr == htonl(0x09090909));
        CHECK(order_addresses(a, false, out) == 2);
        a->ai_next = NULL;
        freeaddrinfo(a);
        freeaddrinfo(b);
    }
    // The listener is really there: without the rule it is reached, with it nobody has knocked
    char err[768] = "";
    CHECK(!net_open_public("localhost", port, STEADY, NULL, err) && strstr(err, "private network"), "%s", err);
    fcntl(fd, F_SETFL, O_NONBLOCK);
    CHECK(accept(fd, NULL, NULL) < 0 && errno == EAGAIN);
    struct addrinfo *a = address("127.0.0.1", port, NULL);
    CHECK((won = race(a, false, now_s() + STEADY, &stop, &why)) >= 0);
    close(won);
    freeaddrinfo(a);
    net_cancel_free(&stop);
    close(fd);
}
static void test_race(void) { // the first address swallows everything, the second one answers
    int port, port2, fd = listen_here(&port), mute = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0), full[4], why;
    struct sockaddr_in a[2] = {{.sin_family = AF_INET, .sin_addr = {htonl(INADDR_LOOPBACK + 1)}}, {.sin_family = AF_INET, .sin_port = htons((u16)port), .sin_addr = {htonl(INADDR_LOOPBACK)}}};
    socklen_t len = sizeof a[0];
    CHECK(!bind(mute, (struct sockaddr *)&a[0], len) && !listen(mute, 0) && !getsockname(mute, (struct sockaddr *)&a[0], &len));
    for (int i = 0; i < 4; i++) { // fill its queue
        full[i] = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0);
        connect(full[i], (struct sockaddr *)&a[0], len);
    }
    struct addrinfo ai[2] = {{.ai_family = AF_INET, .ai_addr = (struct sockaddr *)&a[0], .ai_addrlen = len, .ai_next = &ai[1]}, {.ai_family = AF_INET, .ai_addr = (struct sockaddr *)&a[1], .ai_addrlen = len}};
    Cancel stop;
    net_cancel_init(&stop);
    double t = now_s(), calm = calm_s();
    int won = race(ai, false, t + STEADY, &stop, &why);
    struct sockaddr_in peer;
    CHECK(won >= 0 && !getpeername(won, (struct sockaddr *)&peer, &len) && peer.sin_port == a[1].sin_port, "%s", strerror(why));
    CHECK(now_s() - t > 0.2 && calm_s() - calm < 3, "%.2f s", now_s() - t);
    close(won);
    ai[0].ai_next = NULL;
    calm = calm_s();
    CHECK(race(ai, false, now_s() + 0.4, &stop, &why) < 0 && !why && calm_s() - calm < 2);
    close(listen_here(&port2)); // nobody there: the second is tried at once
    a[0] = a[1];
    a[0].sin_port = htons((u16)port2);
    ai[0].ai_next = &ai[1];
    t = calm_s();
    won = race(ai, false, now_s() + STEADY, &stop, &why);
    t = calm_s() - t;
    CHECK(won >= 0 && t < 0.2, "%.2f s", t);
    close(won);
    net_cancel_fire(&stop);
    CHECK(race(ai, false, now_s() + STEADY, &stop, &why) < 0);
    net_cancel_free(&stop);
    for (int i = 0; i < 4; i++) close(full[i]);
    close(mute);
    close(fd);
}

// ── Damaged records from a recorded conversation ────────────────
typedef struct { const u8 *p; size_t n; } Script;
static ssize_t script_read(void *user, void *p, size_t n) {
    Script *s = user;
    n = MIN(n, MIN(s->n, (size_t)(1 + s->n % 700)));
    memcpy(p, s->p, n);
    s->p += n;
    s->n -= n;
    return (ssize_t)n;
}
static bool script_write(void *user, const void *p, size_t n) { (void)user; (void)p; (void)n; return true; }
static void test_noise(void) { // before there are keys, so it reaches the parsers; tests/net/fuzz.c goes deeper
    for (int i = 0; i < 1000; i++) {
        u8 b[600];
        random_bytes(b, sizeof b);
        size_t n = 100 + b[0] % 100u;
        memcpy(b, (u8[]){22, 3, 3, 0, (u8)n, 2, 0, 0, (u8)(n - 4), 3, 3}, 11);
        b[11 + 32] = 32;
        Script s = {b, sizeof b};
        Tls *t = tls_new("x.example", 443, (TlsIo){script_read, script_write, &s});
        CHECK(!tls_handshake(t));
        tls_free(t, false);
    }
}

// ── openssl s_server ────────────────────────────────────────────
static const char *openssl;
static pid_t spawn(const char *cmd) {
    pid_t p = fork();
    if (!p) {
        int fd = open("/dev/null", O_RDWR);
        dup2(fd, 0); dup2(fd, 1); dup2(fd, 2);
        execl("/bin/sh", "sh", "-c", cmd, NULL);
        _exit(127);
    }
    return p;
}
static bool reachable(int port) {
    for (double end = now_s() + STEADY; now_s() < end;) {
        struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons((u16)port), .sin_addr = {htonl(INADDR_LOOPBACK)}};
        int fd = socket(AF_INET, SOCK_STREAM, 0);
        bool ok = !connect(fd, (struct sockaddr *)&a, sizeof a);
        close(fd);
        if (ok) return true;
        usleep(20000);
    }
    return false;
}
static void test_openssl(void) {
    static const struct { const char *key, *sign, *args; const char *expect; } T[] = {
        {"rsa:2048", "-sha256", "-ciphersuites TLS_AES_128_GCM_SHA256 -groups X25519", NULL},
        {"rsa:2048", "-sha256", "-ciphersuites TLS_AES_256_GCM_SHA384 -groups P-256", NULL},
        {"rsa:2048", "-sha256", "-ciphersuites TLS_CHACHA20_POLY1305_SHA256 -groups P-384", NULL},
        {"rsa:2048", "-sha256", "-sigalgs rsa_pss_rsae_sha384", NULL}, {"rsa:2048", "-sha256", "-sigalgs rsa_pss_rsae_sha512", NULL},
        {"rsa-pss -pkeyopt rsa_keygen_bits:2048", "-sha256", "-sigalgs rsa_pss_pss_sha256", NULL},
        {"ec -pkeyopt ec_paramgen_curve:P-256", "", "", NULL}, {"ec -pkeyopt ec_paramgen_curve:P-384", "", "", NULL}, {"ed25519", "", "", NULL},
        {"rsa:2048", "-sha256", "-Verify 1", "client certificate"},
        {"ed25519", "", "-tls1_2", "TLS 1.3"},
        {"ec -pkeyopt ec_paramgen_curve:P-256", "", "-groups X448", "TLS 1.3"},
        {"ec -pkeyopt ec_paramgen_curve:P-256", "", "-ciphersuites TLS_AES_128_CCM_SHA256", "TLS 1.3"},
    };
    char cmd[1500];
    Buf pem = {0};
    pem_add(&pem, &ca);
    write_file(work_file("ca.pem"), pem.p, pem.n, 0600);
    buf_free(&pem);
    for (int i = 0; i < COUNT(T); i++) {
        // The authority is openssl's own here, and is trusted under the name "openssl"
        snprintf(cmd, sizeof cmd, "cd %s && %s req -x509 -new -nodes -newkey %s %s -keyout s.key -out s.pem -days 9 -subj /CN=s -CA o.pem -CAkey o.key "
                 "-addext subjectAltName=DNS:localhost -addext basicConstraints=critical,CA:false 2>/dev/null", work, openssl, T[i].key, T[i].sign);
        if (system(cmd)) { CHECK(false, "openssl could not make a certificate for %s", T[i].key); continue; }
        int port;
        close(listen_here(&port));
        snprintf(cmd, sizeof cmd, "cd %s && exec %s s_server -accept 127.0.0.1:%d -key s.key -cert s.pem -alpn http/1.1 -www %s", work, openssl, port, T[i].args);
        pid_t p = spawn(cmd);
        CHECK(reachable(port));
        for (int round = 0; round < (T[i].expect ? 1 : 2); round++) { // the second time with a ticket
            char err[768] = "", b[8000];
            Conn *c = net_connect("localhost", port, true, STEADY, err);
            ssize_t r = -1;
            size_t n = 0;
            if (c && net_write(c, "GET / HTTP/1.0\r\n\r\n", 18)) while (n < sizeof b - 1 && (r = net_read(c, b + n, sizeof b - 1 - n)) > 0) n += (size_t)r;
            b[n] = 0;
            if (c && r < 0) snprintf(err, sizeof err, "%s", net_error(c));
            if (T[i].expect) CHECK(strstr(err, T[i].expect), "%s %s: %s", T[i].key, T[i].args, err);
            else CHECK(r == 0 && strstr(b, "HTTP/1.0 200") && strstr(b, round ? "Reused, TLSv1.3" : "New, TLSv1.3"), "%s %s round %d: %s", T[i].key, T[i].args, round, err);
            net_close(c);
        }
        kill(p, SIGTERM);
        waitpid(p, NULL, 0);
    }
}

static void test_openssl_staple(void) { // openssl writes the answer, and brings it along
    for (int i = 0; i < 3; i++) { // good; revoked; must have one, and has none
        char cmd[3000], day[20], err[768] = "", b[100];
        time_t t = time(NULL) - 86400;
        strftime(day, sizeof day, "%y%m%d%H%M%SZ", gmtime(&t));
        snprintf(cmd, sizeof cmd, "cd %s && exec 2>ocsp.log && %s req -x509 -nodes -newkey rsa:2048 -keyout s.key -out s.pem -days 9 -subj /CN=s -CA o.pem -CAkey o.key -set_serial 0x7788 "
                 "-addext subjectAltName=DNS:localhost -addext basicConstraints=critical,CA:false %s && "
                 "printf '%s\\t350101000000Z\\t%s\\t7788\\tunknown\\t/CN=s\\n' >index.txt && %s ocsp -issuer o.pem -cert s.pem -reqout o.req && "
                 "%s ocsp -index index.txt -CA o.pem -rsigner o.pem -rkey o.key -reqin o.req -respout o.resp -ndays 2", work, openssl, i ? "-addext tlsfeature=status_request" : "", i == 1 ? "R" : "V", i == 1 ? day : "", openssl, openssl);
        if (system(cmd)) { CHECK(false, "openssl made no answer"); continue; }
        int port;
        close(listen_here(&port));
        snprintf(cmd, sizeof cmd, "cd %s && exec %s s_server -accept 127.0.0.1:%d -key s.key -cert s.pem -www %s", work, openssl, port, i < 2 ? "-status_file o.resp" : "");
        pid_t p = spawn(cmd);
        CHECK(reachable(port));
        Conn *c = net_connect("localhost", port, true, STEADY, err);
        if (!i) CHECK(c && net_write(c, "GET / HTTP/1.0\r\n\r\n", 18) && net_read(c, b, sizeof b) > 0, "%s", err);
        else CHECK(!c && strstr(err, i == 1 ? "has been revoked by the authority \"openssl\"" : "fresh proof"), "%s", c ? "accepted" : err);
        net_close(c);
        kill(p, SIGTERM);
        waitpid(p, NULL, 0);
    }
}

static Buf issue(const Key *k, const char *san, const char *issuer, const Key *by, int to, const char *eku, int ku) {
    return cert_make(&(Spec){.subject = "server", .issuer = issuer, .key = k, .by = by, .san = san, .from = -5, .to = to, .eku = eku, .ku = ku});
}
int main(void) {
    work_begin();
    ca_key = key_new(PK_P256);
    wrong_key = key_new(PK_P256);
    ca = cert_make(&(Spec){.subject = "Test CA", .issuer = "Test CA", .key = &ca_key, .by = &ca_key, .ca = true});
    for (int i = 0; i < 3; i++) {
        keys[i] = key_new(i == 0 ? PK_ED25519 : i == 1 ? PK_P256 : PK_P384);
        leaf[i] = issue(&keys[i], "localhost", "Test CA", &ca_key, 30, "s", KU_SIGN);
    }
    expired = issue(&keys[1], "localhost", "Test CA", &ca_key, -1, "s", 0);
    wrong_host = issue(&keys[1], "other.example", "Test CA", &ca_key, 30, "s", 0);
    untrusted = issue(&keys[1], "localhost", "Test CA", &wrong_key, 30, "s", 0);
    client_only = issue(&keys[1], "localhost", "Test CA", &ca_key, 30, "c", 0);
    unsigned_key = issue(&keys[1], "localhost", "Test CA", &ca_key, 30, "s", KU_ENCIPHER);
    must = cert_make(&(Spec){.subject = "server", .issuer = "Test CA", .key = &keys[1], .by = &ca_key, .san = "localhost", .must_staple = true});
    Buf pem = {0};
    pem_add(&pem, &ca);
    openssl = find_tool("openssl", "openssl.bin");
    if (openssl) {
        char cmd[600];
        snprintf(cmd, sizeof cmd, "cd %s && %s req -x509 -nodes -newkey rsa:2048 -sha256 -keyout o.key -out o.pem -days 9 -subj /CN=openssl 2>/dev/null", work, openssl);
        CHECK(!system(cmd));
        read_file(work_file("o.pem"), &pem);
    } else puts("no openssl: skipping its part");
    write_file(work_file("roots.pem"), pem.p, pem.n, 0600);
    setenv("SSL_CERT_FILE", work_file("roots.pem"), 1);
    buf_free(&pem);
    test_good();
    test_ticket_age();
    test_large();
    test_bad();
    test_staple();
    test_sockets();
    test_race();
    test_open_net();
    test_noise();
    if (openssl) test_openssl(), test_openssl_staple();
    tls_forget_tickets();
    Buf *bufs[] = {&ca, &leaf[0], &leaf[1], &leaf[2], &expired, &wrong_host, &untrusted, &client_only, &unsigned_key, &must};
    for (int i = 0; i < COUNT(bufs); i++) buf_free(bufs[i]);
    work_end();
    printf("%d checks, %d failed\n", checks, failures);
    return failures > 0;
}
