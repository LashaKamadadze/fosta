// A D-Bus connection: finding the socket, saying who we are, bytes to messages.
#include "sys/dbus.h"
#include <errno.h>
#include <math.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

enum { MAX_QUEUED_OUT = 1 << 27, MAX_QUEUED_FDS = 1024 };

// ── Addresses ───────────────────────────────────────────────────
char *dbus_session_address(void) {
    const char *a = getenv("DBUS_SESSION_BUS_ADDRESS"), *run = getenv("XDG_RUNTIME_DIR");
    if (a && *a) return xstrdup(a);
    if (!run || *run != '/') return NULL;
    Buf b = {0};
    buf_fmt(&b, "unix:path=%s/bus", run);
    return b.p;
}
char *dbus_system_address(void) {
    const char *a = getenv("DBUS_SYSTEM_BUS_ADDRESS");
    return xstrdup(a && *a ? a : "unix:path=/run/dbus/system_bus_socket");
}
// The value of a key in "path=/run/bus,guid=12", %xx undone; false if absent or malformed
static bool address_value(const char *s, const char *end, const char *key, char *out, size_t cap) {
    size_t kn = strlen(key), n = 0;
    while (s < end) {
        const char *stop = memchr(s, ',', (size_t)(end - s));
        if (!stop) stop = end;
        if ((size_t)(stop - s) <= kn || memcmp(s, key, kn) || s[kn] != '=') { s = stop + 1; continue; }
        for (s += kn + 1; s < stop; s++) {
            int c = (u8)*s;
            if (c == '%') {
                if (stop - s < 3 || hex_value(s[1]) < 0 || hex_value(s[2]) < 0) return false;
                c = hex_value(s[1]) << 4 | hex_value(s[2]);
                s += 2;
            }
            if (!c || n + 1 >= cap) return false;
            out[n++] = (char)c;
        }
        out[n] = 0;
        return n > 0;
    }
    return false;
}
static int connect_unix(const char *path, bool abstract) {
    struct sockaddr_un a = {.sun_family = AF_UNIX};
    size_t n = strlen(path);
    if (n + 1 >= sizeof a.sun_path) return -1;
    memcpy(a.sun_path + abstract, path, n);
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0) return -1;
    if (!connect(fd, (struct sockaddr *)&a, (socklen_t)(offsetof(struct sockaddr_un, sun_path) + abstract + n + !abstract))) return fd;
    close(fd);
    return -1;
}

static int connect_entry(const char *s, const char *end, const char **values) {
    char path[200];
    if (!str_starts(s, "unix:")) return -1; // tcp and the like cannot prove who we are
    *values = s += 5;
    return address_value(s, end, "path", path, sizeof path) ? connect_unix(path, false) :
           address_value(s, end, "abstract", path, sizeof path) ? connect_unix(path, true) : -1;
}
bool dbus_there(const char *address) {
    const char *values;
    for (const char *s = address; s && *s;) {
        const char *end = strchrnul(s, ';');
        errno = 0; // an entry of an unknown kind leaves it alone
        int fd = connect_entry(s, end, &values);
        if (fd >= 0) { close(fd); return true; }
        if (errno == EAGAIN) return true; // too many wait to be let in
        s = *end ? end + 1 : end;
    }
    return false;
}

// ── Bytes ───────────────────────────────────────────────────────
bool conn_wait(Conn *c, short events, double until) {
    for (;;) {
        double left = until - now_s();
        if (left <= 0) return false;
        struct pollfd p = {.fd = c->fd, .events = events};
        int r = poll(&p, 1, (int)ceil(MIN(left, 1e6) * 1000));
        if (r > 0) return true;
        if (r < 0 && errno != EINTR) return false;
    }
}
int conn_fill(Conn *c) {
    char data[32768];
    union { struct cmsghdr h; char room[CMSG_SPACE(253 * sizeof(int))]; } ctl;
    int got = 0;
    size_t most = 0;
    // A megabyte at a time, so that a flood does not keep the loop here
    for (size_t total = 0; !c->broken && total < 1 << 20;) {
        struct iovec io = {data, sizeof data};
        struct msghdr h = {.msg_iov = &io, .msg_iovlen = 1, .msg_control = ctl.room, .msg_controllen = sizeof ctl.room};
        ssize_t n = recvmsg(c->fd, &h, MSG_CMSG_CLOEXEC);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && errno == EAGAIN) break;
        if (n <= 0) { c->broken = true; break; }
        for (struct cmsghdr *m = CMSG_FIRSTHDR(&h); m; m = CMSG_NXTHDR(&h, m)) {
            if (m->cmsg_level != SOL_SOCKET || m->cmsg_type != SCM_RIGHTS) continue;
            for (size_t i = 0; i < (m->cmsg_len - CMSG_LEN(0)) / sizeof(int); i++) {
                int fd;
                memcpy(&fd, CMSG_DATA(m) + i * sizeof fd, sizeof fd);
                vec_push(&c->in_fds, fd);
            }
        }
        if (h.msg_flags & MSG_CTRUNC || c->in_fds.n > MAX_QUEUED_FDS) c->broken = true;
        buf_add(&c->in, data, (size_t)n);
        total += (size_t)n;
        most = MAX(most, (size_t)n);
        got = 1;
    }
    explicit_bzero(data, most);
    regs_wipe();
    return c->broken && !got ? -1 : got;
}
static void out_free(struct Outgoing *o) {
    for (int i = 0; i < o->nfds; i++) close(o->fds[i]);
    free(o->fds);
    buf_free(&o->b);
}
static ssize_t send_some(Conn *c, struct Outgoing *o) {
    union { struct cmsghdr h; char room[CMSG_SPACE(MSG_MAX_FDS * sizeof(int))]; } ctl = {0};
    struct iovec io = {o->b.p + o->at, o->b.n - o->at};
    struct msghdr h = {.msg_iov = &io, .msg_iovlen = 1};
    if (!o->at && o->nfds) { // they travel with the first byte
        size_t n = (size_t)o->nfds * sizeof(int);
        h.msg_control = ctl.room;
        h.msg_controllen = CMSG_SPACE(n);
        ctl.h.cmsg_level = SOL_SOCKET;
        ctl.h.cmsg_type = SCM_RIGHTS;
        ctl.h.cmsg_len = CMSG_LEN(n);
        memcpy(CMSG_DATA(&ctl.h), o->fds, n);
    }
    return sendmsg(c->fd, &h, MSG_NOSIGNAL);
}
int conn_flush(Conn *c) {
    int done = 0;
    while (!c->broken && done < c->out.n) {
        struct Outgoing *o = &c->out.v[done];
        ssize_t n = send_some(c, o);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && errno == EAGAIN) break;
        if (n < 0) { c->broken = true; break; }
        o->at += (size_t)n;
        c->out_bytes -= (size_t)n;
        if (o->at >= o->b.n) out_free(o), done++;
    }
    if (done) {
        c->out.n -= done;
        memmove(c->out.v, c->out.v + done, (size_t)c->out.n * sizeof *c->out.v);
    }
    return c->broken ? -1 : !c->out.n;
}
u32 conn_send(Conn *c, Msg *m) {
    struct Outgoing o = {.b.secret = true};
    u32 serial = c->serial + 1 ? c->serial + 1 : 1; // never 0
    bool ok = !c->broken && (!m->nfds || c->fds_ok) && msg_encode(m, serial, &o.b);
    if (ok && c->out_bytes + o.b.n > MAX_QUEUED_OUT) c->broken = true, ok = false;
    if (ok) {
        c->serial = serial;
        o.fds = m->fds, o.nfds = m->nfds;
        m->fds = NULL, m->nfds = 0;
        c->out_bytes += o.b.n;
        vec_push(&c->out, o);
        conn_flush(c);
    } else buf_free(&o.b);
    msg_free(m);
    return ok && !c->broken ? serial : 0;
}
Msg *conn_next(Conn *c) {
    const u8 *p = (const u8 *)c->in.p + c->in_at;
    size_t have = c->in.n - c->in_at, need = 16;
    if (have >= 16) need = msg_size(p);
    if (need && have < need) {
        buf_drop(&c->in, c->in_at);
        c->in_at = 0;
        return NULL;
    }
    Msg *m = need ? msg_decode(p, need) : NULL;
    if (!m || m->nfds > c->in_fds.n) {
        log_msg("dbus: malformed message, closing the connection");
        c->broken = true;
        c->in.n = c->in_at = 0;
        msg_free(m);
        return NULL;
    }
    c->in_at += need;
    if (m->nfds) {
        memcpy(m->fds, c->in_fds.v, sizeof(int) * (size_t)m->nfds);
        c->in_fds.n -= m->nfds;
        memmove(c->in_fds.v, c->in_fds.v + m->nfds, sizeof(int) * (size_t)c->in_fds.n);
    }
    return m;
}

// ── Opening ─────────────────────────────────────────────────────
// One line of the authentication, both ways. The answers are short; more is not an answer
static bool auth_step(Conn *c, const char *say, size_t n, const char *expect, char line[256], double until) {
    while (n) {
        ssize_t w = send(c->fd, say, n, MSG_NOSIGNAL);
        if (w > 0) { say += w; n -= (size_t)w; continue; }
        if (errno != EINTR && (errno != EAGAIN || !conn_wait(c, POLLOUT, until))) return false;
    }
    if (!expect) return true;
    for (size_t k = 0; k < 255;) { // by single bytes: what follows the line is not ours to take
        ssize_t r = recv(c->fd, line + k, 1, 0);
        if (r == 0) return false;
        if (r < 0) {
            if (errno != EINTR && (errno != EAGAIN || !conn_wait(c, POLLIN, until))) return false;
            continue;
        }
        if (line[k++] != '\n') continue;
        line[k] = 0;
        return str_starts(line, expect);
    }
    return false;
}
static bool authenticate(Conn *c, const char *guid, double until) {
    // EXTERNAL: the socket already proves the user; we name it, in hex digits of its decimal digits
    char uid[24], say[128] = "", line[256];
    snprintf(uid, sizeof uid, "%u", (unsigned)geteuid());
    size_t n = 1 + (size_t)snprintf(say + 1, sizeof say - 1, "AUTH EXTERNAL ");
    for (const char *d = uid; *d; d++) n += (size_t)snprintf(say + n, sizeof say - n, "%02x", (u8)*d);
    n += (size_t)snprintf(say + n, sizeof say - n, "\r\n");
    if (!auth_step(c, say, n, "OK ", line, until)) return false;
    if (*guid && (strncmp(line + 3, guid, strlen(guid)) || (line[3 + strlen(guid)] != '\r' && line[3 + strlen(guid)] != '\n'))) return false;
    c->fds_ok = auth_step(c, "NEGOTIATE_UNIX_FD\r\n", 19, "AGREE_UNIX_FD", line, until);
    return auth_step(c, "BEGIN\r\n", 7, NULL, line, until);
}
static Conn *open_one(const char *s, const char *end, double until) {
    char guid[64] = "";
    int fd = connect_entry(s, end, &s);
    if (fd < 0) return NULL;
    address_value(s, end, "guid", guid, sizeof guid);
    Conn *c = xcalloc(1, sizeof *c);
    c->in.secret = true; // it may be: a keyring's answer
    c->fd = fd;
    Msg *r = NULL;
    const char *name;
    if (authenticate(c, guid, until)) r = conn_call(c, msg_call("org.freedesktop.DBus",
        "/org/freedesktop/DBus", "org.freedesktop.DBus", "Hello"), until - now_s(), NULL, NULL);
    Rd rd = r ? msg_read(r) : (Rd){0};
    if (r && r->type == MSG_RETURN && rd_get(&rd, "s", &name) && *name == ':' && dbus_name_ok(name)) c->name = xstrdup(name);
    msg_free(r);
    if (c->name) return c;
    conn_close(c);
    return NULL;
}
Conn *conn_open(const char *address, double timeout) {
    double until = now_s() + timeout;
    for (const char *s = address; s && *s;) {
        const char *end = strchrnul(s, ';');
        Conn *c = open_one(s, end, until);
        if (c) return c;
        s = *end ? end + 1 : end;
    }
    return NULL;
}
void conn_close(Conn *c) {
    if (!c) return;
    close(c->fd);
    for (int i = 0; i < c->in_fds.n; i++) close(c->in_fds.v[i]);
    for (int i = 0; i < c->out.n; i++) out_free(&c->out.v[i]);
    vec_free(&c->in_fds);
    vec_free(&c->out);
    buf_free(&c->in);
    free(c->name);
    free(c);
}

Msg *conn_call(Conn *c, Msg *m, double timeout, void (*other)(Msg *m, void *user), void *user) {
    double until = now_s() + timeout;
    u32 serial = conn_send(c, m);
    while (serial) {
        for (Msg *r; (r = conn_next(c));) {
            if ((r->type == MSG_RETURN || r->type == MSG_ERROR) && r->reply_to == serial) return r;
            if (other) other(r, user);
            else msg_free(r);
        }
        if (c->broken || conn_flush(c) < 0) return NULL;
        if (!conn_wait(c, (short)(POLLIN | (c->out.n ? POLLOUT : 0)), until)) return NULL;
        conn_fill(c);
    }
    return NULL;
}
