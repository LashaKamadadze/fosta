// Sockets: names looked up in a thread that can be left behind, IPv6 and IPv4
// tried side by side (RFC 8305), every wait with an end and a way out.
#include "net/conn.h"
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <unistd.h>

enum { MAX_TRIES = 10 };
#define TRY_DELAY 0.25 // seconds until the next address gets its chance

struct Conn {
    int fd, layers;
    Tls *tls[2];
    struct Layer { Conn *c; int level; } layer[2];
    double timeout, deadline; // deadline 0: none
    bool timed_out, at_once, apart;
    Cancel own, *stop;
    char host[256], err[ERR_TEXT];
};

// ── Stopping from outside ───────────────────────────────────────
void net_cancel_init(Cancel *c) {
    c->fd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (c->fd < 0) die("too many open files");
    atomic_init(&c->on, false);
}
void net_cancel_fire(Cancel *c) {
    atomic_store(&c->on, true);
    (void)!write(c->fd, &(u64){1}, 8);
}
void net_cancel_reset(Cancel *c) {
    u64 v;
    atomic_store(&c->on, false);
    (void)!read(c->fd, &v, 8);
}
void net_cancel_free(Cancel *c) { if (c->fd >= 0) close(c->fd); c->fd = -1; }

// Milliseconds for poll until a deadline
static int left_ms(double deadline) {
    if (deadline <= 0) return -1;
    double d = deadline - now_s();
    return d <= 0 ? 0 : d > 1e6 ? 1000000000 : (int)(d * 1000) + 1;
}

// ── Looking up names ────────────────────────────────────────────
// getaddrinfo cannot be interrupted, so it runs apart; whoever is last cleans up
typedef struct {
    atomic_int refs; atomic_bool ready;
    int fd, rc, sys;
    char host[256], port[8];
    struct addrinfo *res;
} Lookup;

static void lookup_drop(Lookup *l) {
    if (atomic_fetch_sub(&l->refs, 1) != 1) return;
    if (l->res) freeaddrinfo(l->res);
    close(l->fd);
    free(l);
}
static void *lookup_run(void *p) {
    Lookup *l = p;
    struct addrinfo hint = {.ai_family = AF_UNSPEC, .ai_socktype = SOCK_STREAM, .ai_flags = AI_ADDRCONFIG};
    l->rc = getaddrinfo(l->host, l->port, &hint, &l->res);
    if (l->rc == EAI_NONAME || l->rc == EAI_FAMILY || l->rc == EAI_NODATA) { // without any network, loopback still counts
        hint.ai_flags = 0;
        l->rc = getaddrinfo(l->host, l->port, &hint, &l->res);
    }
    l->sys = errno;
    atomic_store(&l->ready, true);
    (void)!write(l->fd, &(u64){1}, 8);
    lookup_drop(l);
    return NULL;
}
_Thread_local bool net_no_names, net_no_such;
static Lookup *look_up(const char *host, int port, double deadline, Cancel *stop, char err[ERR_TEXT]) {
    net_no_names = net_no_such = false;
    Lookup *l = xcalloc(1, sizeof *l);
    l->fd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (l->fd < 0) { free(l); snprintf(err, ERR_TEXT, "%s", tr("Too many files are open. Close some programs and try again.")); return NULL; }
    atomic_init(&l->refs, 1);
    snprintf(l->host, sizeof l->host, "%s", host);
    snprintf(l->port, sizeof l->port, "%d", port);
    u8 addr[16];
    if (host_address(host, addr)) {
        struct addrinfo hint = {.ai_socktype = SOCK_STREAM, .ai_flags = AI_NUMERICHOST | AI_NUMERICSERV};
        l->rc = getaddrinfo(l->host, l->port, &hint, &l->res);
    } else {
        pthread_t th;
        pthread_attr_t at;
        pthread_attr_init(&at);
        pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
        pthread_attr_setstacksize(&at, 512 * 1024);
        atomic_store(&l->refs, 2);
        int r = pthread_create(&th, &at, lookup_run, l);
        pthread_attr_destroy(&at);
        if (r) {
            atomic_store(&l->refs, 1);
            lookup_drop(l);
            snprintf(err, ERR_TEXT, "%s", tr("The computer is short of memory. Close some programs and try again."));
            return NULL;
        }
        struct pollfd pf[2] = {{l->fd, POLLIN, 0}, {stop->fd, POLLIN, 0}};
        while ((r = poll(pf, 2, left_ms(deadline))) < 0 && errno == EINTR) {}
        if (atomic_load(&stop->on) || !(pf[0].revents & POLLIN) || !atomic_load(&l->ready)) {
            if (atomic_load(&stop->on)) snprintf(err, ERR_TEXT, "%s", tr("Cancelled."));
            else net_no_names = true, snprintf(err, ERR_TEXT, tr("Looking up %.150s took too long. Check your network connection."), host);
            lookup_drop(l);
            return NULL;
        }
    }
    if (!l->rc && l->res) return l;
    if (l->rc == EAI_NONAME || l->rc == EAI_NODATA) net_no_such = true, snprintf(err, ERR_TEXT, tr("There is no server called %.150s. Check the spelling, or your network connection."), host);
    else net_no_names = true, snprintf(err, ERR_TEXT, tr("The name %.150s could not be looked up. Check your network connection."), host);
    lookup_drop(l);
    return NULL;
}

// ── Connecting ──────────────────────────────────────────────────
static int start_connect(const struct addrinfo *a, int *why) {
    int fd = socket(a->ai_family, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, a->ai_protocol);
    if (fd < 0) { *why = errno; return -1; }
    int on = 1, idle = 60, every = 15, times = 4;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof on);
    setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &on, sizeof on);
    setsockopt(fd, IPPROTO_TCP, TCP_KEEPIDLE, &idle, sizeof idle);
    setsockopt(fd, IPPROTO_TCP, TCP_KEEPINTVL, &every, sizeof every);
    setsockopt(fd, IPPROTO_TCP, TCP_KEEPCNT, &times, sizeof times);
    if (!connect(fd, a->ai_addr, a->ai_addrlen) || errno == EINPROGRESS) return fd;
    *why = errno;
    close(fd);
    return -1;
}
static bool public_v4(const u8 a[4]) {
    return !(a[0] == 0 || a[0] == 10 || a[0] == 127 || a[0] >= 224 || (a[0] == 100 && (a[1] & 0xC0) == 64) || (a[0] == 169 && a[1] == 254) ||
             (a[0] == 172 && (a[1] & 0xF0) == 16) || (a[0] == 192 && a[1] == 168) || (a[0] == 192 && a[1] == 0 && a[2] == 0) || (a[0] == 198 && (a[1] & 0xFE) == 18));
}
static bool public_address(const struct sockaddr *sa) {
    static const u8 mapped[12] = {[10] = 0xFF, [11] = 0xFF}, nat64[12] = {0x00, 0x64, 0xFF, 0x9B}, zero[12];
    if (sa->sa_family == AF_INET) return public_v4((const u8 *)&((const struct sockaddr_in *)sa)->sin_addr);
    if (sa->sa_family != AF_INET6) return false;
    const u8 *a = ((const struct sockaddr_in6 *)sa)->sin6_addr.s6_addr;
    if (!memcmp(a, mapped, 12) || !memcmp(a, nat64, 12)) return public_v4(a + 12); // an IPv4 address in disguise
    if (a[0] == 0x20 && a[1] == 0x02) return public_v4(a + 2);
    if (a[0] == 0x20 && a[1] == 0x01 && !a[2] && !a[3]) return false; // Teredo
    return memcmp(a, zero, 12) && (a[0] & 0xE0) == 0x20; // 2000::/3: all that is given out. Neither ::1, fe80::, fc00:: nor ff00::
}
// The system has sorted the addresses; alternate between the two kinds
static int order_addresses(const struct addrinfo *res, bool open_net, const struct addrinfo **out) {
    const struct addrinfo *first[MAX_TRIES], *other[MAX_TRIES];
    int nf = 0, no = 0, n = 0;
    for (const struct addrinfo *a = res; a; a = a->ai_next) {
        if (a->ai_family != AF_INET && a->ai_family != AF_INET6) continue;
        if (open_net && !public_address(a->ai_addr)) continue;
        if (a->ai_family == res->ai_family) { if (nf < MAX_TRIES) first[nf++] = a; }
        else if (no < MAX_TRIES) other[no++] = a;
    }
    for (int i = 0; n < MAX_TRIES && (i < nf || i < no); i++) {
        if (i < nf) out[n++] = first[i];
        if (i < no && n < MAX_TRIES) out[n++] = other[i];
    }
    return n;
}
static int race(const struct addrinfo *res, bool open_net, double deadline, Cancel *stop, int *why) { // the socket, or -1 and why (0: timeout)
    const struct addrinfo *addr[MAX_TRIES];
    struct pollfd pf[MAX_TRIES + 1];
    int n = order_addresses(res, open_net, addr), next = 0, open = 0, won = -1;
    double next_at = 0;
    *why = n ? 0 : EPERM;
    while (won < 0 && !atomic_load(&stop->on)) {
        double now = now_s();
        if (now >= deadline) { *why = 0; break; }
        if (next < n && (now >= next_at || !open)) {
            int fd = start_connect(addr[next++], why);
            if (fd >= 0) pf[open++] = (struct pollfd){fd, POLLOUT, 0};
            next_at = now + TRY_DELAY;
            continue;
        }
        if (!open) break;
        pf[open] = (struct pollfd){stop->fd, POLLIN, 0};
        if (poll(pf, (nfds_t)open + 1, left_ms(next < n ? MIN(next_at, deadline) : deadline)) <= 0) continue;
        for (int i = 0; i < open && won < 0; i++) {
            if (!pf[i].revents) continue;
            int e = 0;
            socklen_t len = sizeof e;
            getsockopt(pf[i].fd, SOL_SOCKET, SO_ERROR, &e, &len);
            if (!e) won = pf[i].fd;
            else {
                *why = e;
                close(pf[i].fd);
                pf[i--] = pf[--open];
            }
        }
    }
    for (int i = 0; i < open; i++) if (pf[i].fd != won) close(pf[i].fd);
    return won;
}
static void explain(char err[ERR_TEXT], const char *host, int port, int why) {
    switch (why) {
    case 0: case ETIMEDOUT:
        snprintf(err, ERR_TEXT, tr("%.150s does not answer on port %d. Check the server name, the port and your network connection."), host, port);
        break;
    case ECONNREFUSED: snprintf(err, ERR_TEXT, tr("%.150s is there, but nothing answers on port %d. Check the port, or try again later."), host, port); break;
    case ENETUNREACH: case EADDRNOTAVAIL: case ENETDOWN: net_no_names = true; snprintf(err, ERR_TEXT, "%s", tr("There is no network connection. Connect to a network and try again.")); break;
    case EHOSTUNREACH: snprintf(err, ERR_TEXT, tr("%.150s cannot be reached from this network. Check your network connection."), host); break;
    case EMFILE: case ENFILE: snprintf(err, ERR_TEXT, "%s", tr("Too many files are open. Close some programs and try again.")); break;
    case EPERM: snprintf(err, ERR_TEXT, tr("%.120s leads into a private network. It was not opened."), host); break;
    default: snprintf(err, ERR_TEXT, tr("%.120s could not be reached. Try again later."), host);
    }
}
static Conn *open_to(const char *host, int port, bool open_net, double timeout, Cancel *stop, char err[ERR_TEXT]) {
    Conn *c = xcalloc(1, sizeof *c);
    c->own.fd = -1;
    if (!stop) net_cancel_init(stop = &c->own);
    c->stop = stop;
    c->fd = -1;
    c->timeout = timeout > 0 ? timeout : 30;
    double deadline = now_s() + c->timeout;
    if (!host || port < 1 || port > 65535 || !host_ascii(host, c->host)) {
        snprintf(err, ERR_TEXT, tr("\"%.100s\" is not a valid server name. Check the spelling."), host ? host : "");
        net_close(c);
        return NULL;
    }
    Lookup *l = look_up(c->host, port, deadline, stop, err);
    if (l) {
        int why = 0;
        c->fd = race(l->res, open_net, deadline, stop, &why);
        if (c->fd < 0 && atomic_load(&stop->on)) snprintf(err, ERR_TEXT, "%s", tr("Cancelled."));
        else if (c->fd < 0) explain(err, c->host, port, why);
        lookup_drop(l);
    }
    if (c->fd < 0) { net_close(c); return NULL; }
    return c;
}

Conn *net_open(const char *host, int port, double timeout, Cancel *stop, char err[ERR_TEXT]) { return open_to(host, port, false, timeout, stop, err); }
Conn *net_open_public(const char *host, int port, double timeout, Cancel *stop, char err[ERR_TEXT]) { return open_to(host, port, true, timeout, stop, err); }

// ── Reading and writing ─────────────────────────────────────────
static bool wait_for(Conn *c, short events) {
    for (;;) {
        if (atomic_load(&c->stop->on)) { snprintf(c->err, sizeof c->err, "%s", tr("Cancelled.")); return false; }
        struct pollfd pf[2] = {{c->fd, events, 0}, {c->stop->fd, POLLIN, 0}};
        int r = poll(pf, 2, c->at_once ? 0 : left_ms(c->deadline));
        if (r < 0 && errno == EINTR) continue;
        if (pf[1].revents) continue;
        if (r > 0) return true;
        c->timed_out = true;
        snprintf(c->err, sizeof c->err, tr("%.150s stopped answering. Check your network connection and try again."), c->host);
        return false;
    }
}
static void lost(Conn *c) {
    if (errno == ECONNRESET || errno == EPIPE) snprintf(c->err, sizeof c->err, tr("%.150s closed the connection. Try again."), c->host);
    else snprintf(c->err, sizeof c->err, tr("The connection to %.120s was lost. Try again."), c->host);
}
static ssize_t raw_read(Conn *c, void *p, size_t n) {
    for (;;) {
        if (atomic_load(&c->stop->on) && !wait_for(c, POLLIN)) return -1;
        ssize_t r = recv(c->fd, p, n, 0);
        if (r >= 0) return r;
        if (errno == EINTR) continue;
        if (errno != EAGAIN) { lost(c); return -1; }
        if (!wait_for(c, POLLIN)) return -1;
    }
}
static bool raw_write(Conn *c, const void *p, size_t n) {
    const char *s = p;
    while (n) {
        if (atomic_load(&c->stop->on) && !wait_for(c, POLLOUT)) return false;
        ssize_t r = send(c->fd, s, n, MSG_NOSIGNAL);
        if (r > 0) {
            s += r;
            n -= (size_t)r;
            if (c->deadline > 0 && c->timeout > 0) c->deadline = MAX(c->deadline, now_s() + c->timeout); // it does move
            continue;
        }
        if (r < 0 && errno == EINTR) continue;
        if (r < 0 && errno != EAGAIN) { lost(c); return false; }
        bool was = c->at_once;
        c->at_once = false; // what is begun must be finished
        bool ok = wait_for(c, POLLOUT);
        c->at_once = was;
        if (!ok) return false;
    }
    return true;
}
static ssize_t layer_read(Conn *c, int level, void *p, size_t n) { // level 0: the socket
    if (!level) return raw_read(c, p, n);
    Tls *t = c->tls[level - 1];
    ssize_t r = tls_read(t, p, n);
    if (r < 0 && *tls_error(t)) snprintf(c->err, sizeof c->err, "%s", tls_error(t));
    return r;
}
static bool layer_write(Conn *c, int level, const void *p, size_t n) {
    if (!level) return raw_write(c, p, n);
    Tls *t = c->tls[level - 1];
    if (tls_write(t, p, n)) return true;
    if (*tls_error(t)) snprintf(c->err, sizeof c->err, "%s", tls_error(t));
    else if (!*c->err) snprintf(c->err, sizeof c->err, tr("The connection to %.120s is closed. Try again."), c->host);
    return false;
}
static ssize_t io_read(void *user, void *p, size_t n) {
    struct Layer *l = user;
    return layer_read(l->c, l->level, p, n);
}
static bool io_write(void *user, const void *p, size_t n) {
    struct Layer *l = user;
    return layer_write(l->c, l->level, p, n);
}
void net_apart(Conn *c) { c->apart = true; }
bool net_start_tls(Conn *c, const char *host, int port, double timeout, char err[ERR_TEXT]) {
    char ascii[256];
    if (c->layers == 2 || !host_ascii(host, ascii)) {
        snprintf(err, ERR_TEXT, tr("\"%.100s\" is not a valid server name. Check the spelling."), host);
        return false;
    }
    int i = c->layers;
    c->layer[i] = (struct Layer){c, i};
    c->tls[i] = tls_new(ascii, port, (TlsIo){io_read, io_write, &c->layer[i]});
    if (c->apart) tls_apart(c->tls[i]);
    snprintf(c->host, sizeof c->host, "%s", ascii);
    double keep = c->timeout;
    c->timeout = 0;
    c->deadline = now_s() + (timeout > 0 ? timeout : 30); // for all of the handshake
    *c->err = 0;
    bool ok = tls_handshake(c->tls[i]);
    c->timeout = keep;
    if (ok) { c->layers++; return true; }
    snprintf(err, ERR_TEXT, "%s", *tls_error(c->tls[i]) ? tls_error(c->tls[i]) : c->err);
    snprintf(c->err, sizeof c->err, "%s", err);
    tls_free(c->tls[i], false);
    c->tls[i] = NULL;
    return false;
}
Conn *net_connect(const char *host, int port, bool tls, double timeout, char err[ERR_TEXT]) {
    double start = now_s();
    timeout = timeout > 0 ? timeout : 30;
    Conn *c = net_open(host, port, timeout, NULL, err);
    if (c && tls && !net_start_tls(c, host, port, MAX(timeout - (now_s() - start), 0.1), err)) {
        net_close(c);
        return NULL;
    }
    return c;
}
static void begin(Conn *c) {
    c->timed_out = false;
    c->deadline = c->timeout > 0 ? now_s() + c->timeout : 0;
}
ssize_t net_read(Conn *c, void *p, size_t n) {
    begin(c);
    return layer_read(c, c->layers, p, n);
}
bool net_write(Conn *c, const void *p, size_t n) {
    begin(c);
    return layer_write(c, c->layers, p, n);
}
void net_set_timeout(Conn *c, double seconds) { c->timeout = seconds; }
const char *net_error(Conn *c) { return c->err; }
bool net_timed_out(const Conn *c) { return c->timed_out; }
void net_abort(Conn *c) { net_cancel_fire(c->stop); }
NetState net_state(Conn *c) {
    NetState s;
    begin(c);
    c->at_once = true;
    if (c->layers) {
        int r = tls_fill(c->tls[c->layers - 1]);
        s = r > 0 ? NET_DATA : r < 0 && c->timed_out && !tls_dead(c->tls[c->layers - 1]) ? NET_IDLE : NET_DEAD;
    } else {
        char b;
        ssize_t r = recv(c->fd, &b, 1, MSG_PEEK);
        s = r > 0 ? NET_DATA : r < 0 && (errno == EAGAIN || errno == EINTR) ? NET_IDLE : NET_DEAD;
    }
    c->at_once = c->timed_out = false;
    *c->err = 0;
    return s;
}
void net_close(Conn *c) {
    if (!c) return;
    c->timeout = 1; // a goodbye is not worth a wait
    begin(c);
    for (int i = c->layers - 1; i >= 0; i--) tls_free(c->tls[i], true);
    if (c->fd >= 0) close(c->fd);
    net_cancel_free(&c->own);
    free(c);
}
