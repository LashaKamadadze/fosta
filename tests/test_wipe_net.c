// uses: base/base.c base/json.c crypto/*.c net/url.c draw/inflate.c draw/image.c mail/jmap_net.c mail/principal.c
// What goes over the network: the keys of TLS, and the passwords and tokens in what is sent and read. Nothing of it stays on a stack, in the registers or in memory
// that is given back (tests/crypto/left.h). The other side has been heard once, and then says the same again: with one secret and with another
#include "../src/net/tls.c"
#undef Rd // both have a reader of their own
#define Rd HttpRd
#define fail http_fail
#define said http_said // jmap_auth.c below has names like that of its own
#include "../src/net/http.c"
#undef said
#undef fail
#define lists offer_lists
#include "../src/mail/jmap_auth.c"
#undef lists
#undef Rd
#include "crypto/left.h"
#include "net/server.h"
#include <sys/wait.h>

const char *tr(const char *s) { return s; }
// ── The clock ───────────────────────────────────────────────────
static i64 later_ns; // whoever sleeps here does not wait
int clock_gettime(clockid_t which, struct timespec *t) {
    if (which == CLOCK_REALTIME) return (int)syscall(SYS_clock_gettime, which, t);
    *t = (struct timespec){1000 + later_ns / 1000000000, later_ns % 1000000000};
    return 0;
}
int usleep(useconds_t us) { later_ns += (i64)us * 1000; return 0; }

// ── What they say ───────────────────────────────────────────────
enum { LONG = 40 };
static char secret[2][3][LONG + 1], now_[3][LONG + 1]; // for the one and the other run; now: at one place for both, or their addresses would differ as well
static int who, wrong;
static void fresh(char out[LONG + 1]) { for (int i = 0; i < LONG; i++) { u8 b; random_bytes(&b, 1); out[i] = (char)('A' + b % 26); } out[LONG] = 0; }
static void must(bool yes, int line_, const char *what) { if (!yes) wrong++, printf("%s:%d: %s\n", __FILE__, line_, what); }
#define MUST(x) must(x, __LINE__, #x)

// ── TLS: once with a server of flesh and blood, then from memory ─
typedef struct { const char *name; int suite, group, retry; bool again, asked; Bug bug; } Talk;
static const Talk TALKS[] = {
    {"aes-128", AES128_GCM}, {"aes-256", AES256_GCM}, {"chacha20", CHACHA_POLY}, {"p-256", AES128_GCM, .group = SECP256}, {"p-384 after a retry", AES256_GCM, .retry = SECP384},
    {"with a ticket", AES128_GCM, .again = true}, {"with a ticket, sha-384", AES256_GCM, .again = true}, {"asked for a certificate", CHACHA_POLY, .asked = true},
    {"a wrong end", AES128_GCM, .bug = B_FINISHED_BAD}, {"a wrong signature", CHACHA_POLY, .bug = B_VERIFY_BAD}, {"a damaged record", AES256_GCM, .bug = B_ALTERED},
};
static const Talk *talk;
typedef struct { Buf bytes; size_t ends[200]; int n; } Said_; // in the pieces in which it came
static Said_ heard[2][2]; // of the one and the other; the first connection, and the one with the ticket
static Said_ *ear;
static int ear_at, line = -1; // line: to the living one
static Buf open_[2], open_now; // all that went over the wire, which everybody may see
static ssize_t io_read(void *user, void *p, size_t n) {
    (void)user;
    if (line >= 0) {
        const ssize_t r = recv(line, p, n, 0);
        if (r <= 0 || ear->n == COUNT(ear->ends)) return r < 0 ? -1 : 0;
        buf_add(&ear->bytes, p, (size_t)r), buf_add(&open_[who], p, (size_t)r);
        ear->ends[ear->n++] = ear->bytes.n;
        return r;
    }
    if (ear_at == ear->n) return 0;
    const size_t from = ear_at ? ear->ends[ear_at - 1] : 0, k = ear->ends[ear_at++] - from;
    if (k > n) die("it reads in other pieces than before");
    memcpy(p, ear->bytes.p + from, k);
    return (ssize_t)k;
}
static bool io_write(void *user, const void *p, size_t n) {
    (void)user;
    if (line < 0) return true;
    buf_add(&open_[who], p, n);
    return send(line, p, n, MSG_NOSIGNAL) == (ssize_t)n;
}
static Key ca_key, leaf_key;
static Buf ca, leaf;
static void server(const int fds[2], int conns) {
    static Server s;
    s = (Server){.suite = talk->suite, .group = talk->group, .retry_group = talk->retry, .request_cert = talk->asked, .bug = talk->bug, .key = &leaf_key, .other_key = &ca_key, .chain = {&leaf}};
    for (int i = 0; i < conns; i++) {
        s.fd = fds[i], s.rx.on = s.tx.on = s.resumed = s.client_ok = false, s.in.n = 0;
        if (!srv_handshake(&s)) _exit(talk->bug ? 0 : 3);
        if (i && !s.resumed) _exit(4);
        srv_ticket(&s, false);
        srv_write(&s, secret[who][0], LONG);
        srv_record(&s, 22, "\x18\0\0\1\1", 5, 0), srv_roll(&s, &s.tx, s.tx_secret); // new keys, and it wants some of us
        srv_write(&s, secret[who][1], LONG);
        static u8 got[17000];
        if (srv_read(&s, got, sizeof got) != LONG || memcmp(got, secret[who][2], LONG)) _exit(5);
        srv_read(&s, got, sizeof got);
    }
    _exit(0);
}
static Tls *t_;
static char got_[2][LONG];
static bool good; // the last answer
static void t_new(void) { t_ = tls_new("localhost", 443, (TlsIo){.read = io_read, .write = io_write}); }
static void t_shake(void) { good = tls_handshake(t_); }
static void t_read(void) { good = tls_read(t_, got_[0], LONG) == LONG; }   // the ticket comes before it
static void t_read_2(void) { good = tls_read(t_, got_[1], LONG) == LONG; } // and here new keys
static void t_state(void) { good = tls_fill(t_) > 0; }
static void t_write(void) { good = tls_write(t_, now_[2], LONG); }
static void t_free(void) { tls_free(t_, true), t_ = NULL; }
static void t_forget(void) { tls_forget_tickets(); }
static void (*const STEPS[])(void) = {t_shake, t_read, t_read_2, t_write, t_free};
static void t_all(void) { t_new(); for (int i = 0; i < COUNT(STEPS); i++) STEPS[i](); }
static int steps_before; // what has happened when the one that is looked at begins
static void t_before(void) { t_new(); for (int i = 0; i < steps_before; i++) STEPS[i](); }
static void t_first(void) { t_new(), t_shake(), t_read(), t_free(); } // for its ticket
static void dice(int which) { who = which; memcpy(now_, secret[which], sizeof now_); left_seed = 77 + (u64)which; open_now.n = 0; buf_add(&open_now, open_[which].p, open_[which].n); }
static void t_be(int which) {
    dice(which);
    if (t_) tls_free(t_, false), t_ = NULL;
    tls_forget_tickets();
    if (talk->again) ear = &heard[which][0], ear_at = 0, left_same_dice(t_first);
    ear = &heard[which][talk->again], ear_at = 0;
    left_same_dice(t_before);
}
static void t_hear(int which) {
    int a[2], b[2], st;
    dice(which);
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, a) || socketpair(AF_UNIX, SOCK_STREAM, 0, b)) die("no line");
    const pid_t p = fork();
    if (!p) { close(a[0]), close(b[0]); server((const int[]){a[1], b[1]}, 1 + talk->again); }
    close(a[1]), close(b[1]);
    tls_forget_tickets();
    open_[which].n = 0;
    for (int i = 0; i <= talk->again; i++) {
        ear = &heard[which][i], ear->bytes.n = 0, ear->n = 0, line = i ? b[0] : a[0];
        if (!i && talk->again) { // what is not needed for the ticket is done as well, or the server would wait
            left_same_dice(t_all);
        } else {
            left_same_dice(t_all);
            if (!talk->bug) MUST(!memcmp(got_[0], secret[which][0], LONG) && !memcmp(got_[1], secret[which][1], LONG));
        }
        close(line), line = -1;
    }
    close(b[0]);
    if (waitpid(p, &st, 0) != p || st) die("%s: the server ends with %x", talk->name, st);
}
static void t_look(int before, const char *what, void (*fn)(void)) {
    char name[100];
    snprintf(name, sizeof name, "tls, %s: %s", talk->name, what);
    steps_before = before;
    left_differs(name, fn, t_be, &open_now);
    MUST(good == !talk->bug);
}
static void test_tls(void) {
    for (int i = 0; i < COUNT(TALKS); i++) {
        talk = &TALKS[i];
        for (int w = 0; w < 2; w++) t_hear(w);
        t_look(0, "the handshake", t_shake);
        if (talk->bug) { t_look(1, "given up", t_free); continue; }
        t_look(1, "looked whether there is something", t_state), t_look(1, "read", t_read), t_look(2, "read, with new keys", t_read_2), t_look(3, "written", t_write), t_look(4, "closed", t_free), t_look(2, "broken off", t_free);
        good = true, t_look(5, "the tickets forgotten", t_forget);
    }
}

// ── HTTP: what comes from the connection is told beforehand ─────
struct Conn { int nr; };
_Thread_local bool net_no_names, net_no_such;
static Buf answers[2][3]; // one for each request
static int asked, answer_n;
static size_t answer_at;
static Conn the_conn;
void net_cancel_init(Cancel *c) { *c = (Cancel){.fd = -1}; }
void net_cancel_fire(Cancel *c) { atomic_store(&c->on, true); }
void net_cancel_reset(Cancel *c) { atomic_store(&c->on, false); }
void net_cancel_free(Cancel *c) { (void)c; }
Conn *net_open(const char *host, int port, double timeout, Cancel *stop, char err[ERR_TEXT]) { (void)host, (void)port, (void)timeout, (void)stop, (void)err; return &the_conn; }
Conn *net_open_public(const char *host, int port, double timeout, Cancel *stop, char err[ERR_TEXT]) { return net_open(host, port, timeout, stop, err); }
void net_apart(Conn *c) { (void)c; }
bool net_start_tls(Conn *c, const char *host, int port, double timeout, char err[ERR_TEXT]) { (void)c, (void)host, (void)port, (void)timeout, (void)err; return true; }
NetState net_state(Conn *c) { (void)c; return NET_IDLE; }
bool net_timed_out(const Conn *c) { (void)c; return false; }
void net_set_timeout(Conn *c, double s) { (void)c, (void)s; }
void net_close(Conn *c) { (void)c; }
const char *net_error(Conn *c) { (void)c; return ""; }
static bool tunnel;
bool net_write(Conn *c, const void *p, size_t n) {
    (void)c;
    tunnel = n > 8 && !memcmp(p, "CONNECT ", 8);
    if (!tunnel && n > 5 && (!memcmp(p, "POST ", 5) || !memcmp(p, "GET ", 4))) asked++, answer_at = 0;
    return true;
}
ssize_t net_read(Conn *c, void *p, size_t n) { // in pieces, as they come
    (void)c;
    static const char yes[] = "HTTP/1.1 200 Yes\r\n\r\n";
    static size_t at;
    if (tunnel) { *(char *)p = yes[at++]; if (!yes[at]) at = 0, tunnel = false; return 1; }
    const Buf *b = &answers[who][CLAMP(asked - 1, 0, answer_n - 1)];
    const size_t k = MIN(MIN(n, (size_t)700), b->n - answer_at);
    memcpy(p, b->p + answer_at, k), answer_at += k;
    return (ssize_t)k;
}
typedef enum { WHOLE, CHUNKS, GZIP, TILL_THE_END, KINDS } Kind;
static void answer_put(Buf *out, Kind k, int status, const char *body) {
    const size_t n = strlen(body);
    out->n = 0;
    buf_fmt(out, "HTTP/1.1 %d X\r\nContent-Type: application/json\r\nX-Token: %s\r\n", status, secret[out >= answers[1]][1]);
    if (k == WHOLE) buf_fmt(out, "Content-Length: %zu\r\n\r\n%s", n, body);
    else if (k == CHUNKS) { buf_str(out, "Transfer-Encoding: chunked\r\n\r\n"); for (size_t i = 0; i < n; i += 50) buf_fmt(out, "%zx\r\n%.50s\r\n", MIN(n - i, (size_t)50), body + i); buf_str(out, "0\r\n\r\n"); }
    else if (k == TILL_THE_END) buf_fmt(out, "Connection: close\r\n\r\n%s", body);
    else {
        const u32 sum = crc32_of(body, n, 0), size = (u32)n;
        buf_fmt(out, "Content-Encoding: gzip\r\nContent-Length: %zu\r\n\r\n", n + 23);
        buf_add(out, "\x1F\x8B\x08\0\0\0\0\0\0\3\1", 11), buf_add(out, (u8[]){(u8)n, (u8)(n >> 8), (u8)~n, (u8)(~n >> 8)}, 4), buf_add(out, body, n), buf_add(out, &sum, 4), buf_add(out, &size, 4);
    }
}
static HttpClient *client;
static HttpRes res;
static bool over_proxy, in_clear;
static char auth[2][200], auth_now[200];
static void h_do(void) {
    const char *headers[] = {auth_now, "Accept: application/json", NULL};
    good = http_do(client, &(HttpReq){.method = "POST", .url = in_clear ? "http://localhost/token" : "https://mail.test/token", .headers = headers, .body = now_[2], .body_n = LONG}, &res);
}
static void h_res(void) { http_res_free(&res); }
static void h_free(void) { http_free(client), client = NULL; }
static bool h_done;
static void h_be(int which) {
    dice(which);
    memcpy(auth_now, auth[which], sizeof auth_now);
    http_res_free(&res);
    if (client) http_free(client);
    client = http_new(), asked = 0, tunnel = false;
    if (over_proxy) { char to[200]; snprintf(to, sizeof to, "http://me:%s@proxy.test:3128", secret[which][1]); setenv("HTTPS_PROXY", to, 1); } else unsetenv("HTTPS_PROXY");
    if (h_done) left_same_dice(h_do);
}
static bool kept_clean(void) { // a connection that waits for the next request
    for (int i = 0; i < LINKS; i++) if (client->idle[i]) for (size_t k = 0; k < sizeof client->idle[i]->buf; k++) if (client->idle[i]->buf[k]) return false;
    return true;
}
static void token(char *out, size_t n, int w) { // longer than one piece, and than the first place of a buffer
    snprintf(out, n, "{\"access_token\": \"%s\", \"token_type\": \"Bearer\", \"expires_in\": 3600, \"scope\": \"%01500d\", \"refresh_token\": \"%s\"}", secret[w][0], 7, secret[w][1]);
}
static void test_http(void) {
    static const char *const NAMES[KINDS] = {"whole", "in chunks", "compressed", "till the end"};
    for (int w = 0; w < 2; w++) snprintf(auth[w], sizeof auth[w], "Authorization: Bearer %s", secret[w][1]);
    answer_n = 1;
    for (Kind k = 0; k < KINDS; k++) for (over_proxy = false;; over_proxy = true) {
        char name[100], body[3000];
        for (int w = 0; w < 2; w++) token(body, sizeof body, w), answer_put(&answers[w][0], k, 200, body);
        snprintf(name, sizeof name, "http, %s%s", NAMES[k], over_proxy ? ", by a proxy" : ""), h_done = false;
        left_differs(name, h_do, h_be, NULL);
        MUST(good && strstr(res.body.p, secret[who][0]) && strstr(http_header(&res, "X-Token"), secret[who][1]));
        if (!kept_clean()) left_bad++, printf("%s: in the connection that is kept\n", name);
        left_cases++;
        snprintf(name, sizeof name, "http, %s: the answer given back", NAMES[k]), h_done = true;
        left_differs(name, h_res, h_be, NULL), left_differs("http, closed", h_free, h_be, NULL);
        if (over_proxy) break;
    }
    over_proxy = false;
}

// ── Signing in ──────────────────────────────────────────────────
int dns_srv(HttpClient *c, const char *name, Srv *out, int max) { (void)c, (void)name, (void)out, (void)max; return 0; }
void jmap_strs_add(Strs *s, const char *x) { vec_push(s, xstrdup(x)); }
bool jmap_set_add(Set *s, const char *x) { (void)s; (void)x; return true; } // for what a server answers (jmap_net.c); nobody asks it here
bool jmap_set_has(const Set *s, const char *x) { (void)s; (void)x; return true; }
void jmap_set_free(Set *s) { (void)s; }
void jmap_strs_free(Strs *s) { for (int i = 0; i < s->n; i++) free(s->v[i]); vec_free(s); }
void jmap_secret_coming(bool yes) { (void)yes; }
bool jmap_secret_save(const char *name, const char *kind, const char *value, char why[ERR_TEXT], const atomic_bool *stop) { (void)name, (void)kind, (void)why, (void)stop; return *value; }
char *jmap_secret_read(const char *name, const char *kind, SecretStatus *is, char why[ERR_TEXT], const atomic_bool *stop) {
    (void)name, (void)why, (void)stop;
    Buf b = {.p = xmalloc(400), .cap = 400};
    if (!strcmp(kind, "password")) buf_str(&b, secret[who][0]);
    else buf_fmt(&b, "{\"access\": \"%s\", \"refresh\": \"%s\", \"endpoint\": \"https://mail.test/token\", \"client\": \"c\", \"expires\": 5}", secret[who][0], secret[who][1]);
    *is = SECRET_READ;
    return b.p;
}
void jmap_secret_delete(const char *name, const char *kind, const atomic_bool *stop) { (void)name, (void)kind, (void)stop; }
SecretStore secret_where(const char *a, const char *k) { (void)a, (void)k; return SECRET_NOWHERE; }
static Told told;
static int browser = -1;
Told *jmap_told_new(SetupState *st, int step_, const char *text) { told = (Told){.st = st, .step = step_}; snprintf(told.text, sizeof told.text, "%s", text); return &told; }
void jmap_told_free(Told *t) { (void)t; }
void jmap_told_send(Told *t) { // the person signs in at once, and the browser comes back
    const char *back = strstr(t->visit, "127.0.0.1%3A"), *state = strstr(t->visit, "&state=");
    if (!t->open || !back || !state) return;
    open_now.n = 0, buf_str(&open_now, t->visit); // the browser and the server see it
    struct sockaddr_in to = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK), .sin_port = htons((u16)atoi(back + 12))};
    if (browser >= 0) close(browser);
    browser = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    char say_[300];
    const int n = snprintf(say_, sizeof say_, "GET /callback?state=%.43s&code=%s HTTP/1.1\r\nHost: x\r\n\r\n", state + 7, secret[who][2]);
    if (connect(browser, (struct sockaddr *)&to, sizeof to) || send(browser, say_, (size_t)n, MSG_NOSIGNAL) != n) die("no browser");
}
static Cred *cred;
static Grant grant;
static Flow flow = {.email = (char *)"me@mail.test"};
static char err_[ERR_TEXT];
static char *header_, *copy_;
static const Offer offer = {.issuer = (char *)"https://mail.test", .authorize = (char *)"https://mail.test/login", .token = (char *)"https://mail.test/token", .device = (char *)"https://mail.test/device"};
static void a_header(void) { header_ = jmap_auth_header("me@mail.test", now_[0], false); good = header_; }
static void a_load(void) { bool unsaved; good = jmap_cred_load(cred, err_, &unsaved, NULL); }
static void a_secret(void) { copy_ = jmap_cred_secret(cred, NULL, NULL); good = copy_; }
static void a_renew(void) {
    bool ours, unsaved;
    good = jmap_cred_renew(cred, client, 1, &(Trust){"mail.test", &(Strs){0}}, &ours, &unsaved, err_, NULL) == NET_OK && ours && !unsaved;
}
static void a_drop(void) { jmap_cred_drop(cred), cred = NULL; }
static void by_browser_(void) { good = by_browser(&flow, &offer, "c", &grant, err_) == NET_OK && str_eq(grant.access, secret[who][0]); wipe_below(BELOW_64K); } // as in flow_main, which is CLEAN
static void by_code_(void) { good = by_code(&flow, &offer, "c", &grant, err_) == NET_OK && str_eq(grant.refresh, secret[who][1]); wipe_below(BELOW_64K); }
static bool oauth, have;
static void a_be(int which) {
    dice(which);
    if (cred) jmap_cred_drop(cred);
    if (client) http_free(client);
    jmap_grant_free(&grant), drop_secret(&header_), drop_secret(&copy_);
    client = flow.http = http_new(), asked = 0, flow.stop = false;
    Grant g = {have ? secret[which][0] : NULL, have ? secret[which][1] : NULL, (char *)"https://mail.test/token", (char *)"c", 0};
    cred = jmap_cred_new("me", have ? secret[which][0] : NULL, false, oauth ? &g : NULL);
    later_ns = 0;
}
static void test_sign_in(void) {
    char body[3000];
    answer_n = 1;
    for (int w = 0; w < 2; w++) token(body, sizeof body, w), answer_put(&answers[w][0], WHOLE, 200, body);
    left_differs("the header", a_header, a_be, NULL), MUST(good);
    for (int i = 0; i < 4; i++) {
        oauth = i & 1, have = i & 2;
        left_differs(oauth ? "a grant, loaded" : "a password, loaded", a_load, a_be, NULL), MUST(good);
        left_differs("let go", a_drop, a_be, NULL);
        if (have) left_differs("a copy of it", a_secret, a_be, NULL), MUST(good);
    }
    left_differs("renewed", a_renew, a_be, NULL), MUST(good);
    left_differs("in the browser", by_browser_, a_be, &open_now), MUST(good);
    for (int w = 0; w < 2; w++) {
        answers[w][1].n = 0;
        answer_put(&answers[w][2], WHOLE, 200, body + 0), token(body, sizeof body, w), answer_put(&answers[w][2], WHOLE, 200, body);
        answer_put(&answers[w][1], WHOLE, 400, "{\"error\": \"authorization_pending\"}");
        snprintf(body, sizeof body, "{\"device_code\": \"%s\", \"user_code\": \"AB-CD\", \"verification_uri\": \"https://mail.test/code\", \"interval\": 1}", secret[w][2]), answer_put(&answers[w][0], WHOLE, 200, body);
    }
    answer_n = 3;
    left_differs("with a code", by_code_, a_be, NULL), MUST(good);
}

int main(void) {
    signal(SIGPIPE, SIG_IGN);
    for (int w = 0; w < 2; w++) for (int i = 0; i < 3; i++) fresh(secret[w][i]);
    work_begin();
    ca_key = key_new(PK_P256), leaf_key = key_new(PK_ED25519);
    ca = cert_make(&(Spec){.subject = "Test CA", .issuer = "Test CA", .key = &ca_key, .by = &ca_key, .ca = true});
    leaf = cert_make(&(Spec){.subject = "server", .issuer = "Test CA", .key = &leaf_key, .by = &ca_key, .san = "localhost", .from = -5, .to = 30, .eku = "s", .ku = KU_SIGN});
    Buf pem = {0};
    pem_add(&pem, &ca);
    write_file(work_file("roots.pem"), pem.p, pem.n, 0600);
    setenv("SSL_CERT_FILE", work_file("roots.pem"), 1);
    buf_free(&pem);
    unsetenv("no_proxy"), unsetenv("NO_PROXY"), unsetenv("https_proxy"), unsetenv("HTTPS_PROXY"), unsetenv("all_proxy"), unsetenv("ALL_PROXY");
    test_tls(), test_http(), test_sign_in();
    work_end();
    printf("%d cases, %d leave something, %d went wrong\n", left_cases, left_bad, wrong + failures);
    return left_bad || wrong || failures;
}
