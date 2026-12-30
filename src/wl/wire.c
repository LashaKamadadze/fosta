#include "wl/wire.h"
#include "base/loop.h"
#include "wl/plat.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

enum { FDS_AT_ONCE = 28, OUT_MAX = 64 << 20, SERVER_IDS = 1 << 16 };
static const u32 SERVER_FIRST = 0xFF000000;

typedef struct { ObjFn fn; void *user; int fd_event; enum { FREE, ALIVE, DEAD } state; } Obj;

static struct {
    int fd;
    Vec(Obj) own, theirs; // by number: from 1, and from SERVER_FIRST
    Vec(u32) unused;
    Buf in, out;
    Vec(int) in_fds, out_fds;
    bool want_write, failing;
} W = {.fd = -1};

// ── Connecting ──────────────────────────────────────────────────
static int open_socket(void) {
    const char *given = getenv("WAYLAND_SOCKET");
    if (given && *given) {
        char *end;
        long fd = strtol(given, &end, 10);
        unsetenv("WAYLAND_SOCKET"); // not for the programs that we start
        if (!*end && fd >= 0 && fd < INT32_MAX && fcntl((int)fd, F_SETFD, FD_CLOEXEC) == 0) return (int)fd;
    }
    const char *name = getenv("WAYLAND_DISPLAY"), *dir = getenv("XDG_RUNTIME_DIR");
    if (!name || !*name) name = "wayland-0";
    struct sockaddr_un a = {.sun_family = AF_UNIX};
    int n = name[0] == '/' ? snprintf(a.sun_path, sizeof a.sun_path, "%s", name)
                           : snprintf(a.sun_path, sizeof a.sun_path, "%s/%s", dir ? dir : "", name);
    if (n < 0 || (size_t)n >= sizeof a.sun_path || (name[0] != '/' && !dir)) return -1;
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    if (connect(fd, (struct sockaddr *)&a, sizeof a) == 0) return fd;
    close(fd);
    return -1;
}
static void on_socket(int fd, int revents, void *user);
static void watch(void) { loop_watch(W.fd, POLLIN | (W.want_write ? POLLOUT : 0), on_socket, NULL); }

bool wire_connect(void) {
    if ((W.fd = open_socket()) < 0) return false;
    fcntl(W.fd, F_SETFL, fcntl(W.fd, F_GETFL) | O_NONBLOCK);
    vec_push(&W.own, (Obj){0}); // number 0 is "none", 1 the display
    vec_push(&W.own, (Obj){0});
    watch();
    return true;
}
bool wire_connected(void) { return W.fd >= 0; }
void wire_close(void) {
    if (W.fd < 0) return;
    if (!W.failing) wire_flush();
    loop_unwatch(W.fd);
    close(W.fd);
    for (int i = 0; i < W.in_fds.n; i++) close(W.in_fds.v[i]);
    for (int i = 0; i < W.out_fds.n; i++) close(W.out_fds.v[i]);
    vec_free(&W.in_fds);
    vec_free(&W.out_fds);
    vec_free(&W.own);
    vec_free(&W.theirs);
    vec_free(&W.unused);
    buf_free(&W.in);
    buf_free(&W.out);
    W.want_write = W.failing = false;
    W.fd = -1;
}
static _Noreturn void lost(const char *why) {
    W.failing = true;
    if (W.fd >= 0) loop_unwatch(W.fd); // the application may run the loop once more to save, and has heard of this then
    lost_connection("%s", why);
}

// ── Objects ─────────────────────────────────────────────────────
static Obj *object(u32 id) {
    if (id >= SERVER_FIRST) return id - SERVER_FIRST < (u32)W.theirs.n ? &W.theirs.v[id - SERVER_FIRST] : NULL;
    return id && id < (u32)W.own.n ? &W.own.v[id] : NULL;
}
u32 wire_new(ObjFn fn, void *user, int fd_event) {
    Obj o = {fn, user, fd_event, ALIVE};
    if (W.unused.n) {
        u32 id = W.unused.v[--W.unused.n];
        W.own.v[id] = o;
        return id;
    }
    vec_push(&W.own, o);
    return (u32)W.own.n - 1;
}
void wire_adopt(u32 id, ObjFn fn, void *user) {
    if (id < SERVER_FIRST || id - SERVER_FIRST >= SERVER_IDS) lost("The compositor sent an object with an impossible number.");
    while ((u32)W.theirs.n <= id - SERVER_FIRST) vec_push(&W.theirs, (Obj){0});
    W.theirs.v[id - SERVER_FIRST] = (Obj){fn, user, -1, ALIVE};
}
void wire_dead(u32 id) {
    Obj *o = object(id);
    if (o && o->state == ALIVE) o->state = id >= SERVER_FIRST ? FREE : DEAD;
}
static void deleted(u32 id) {
    Obj *o = id < SERVER_FIRST ? object(id) : NULL;
    if (!o || o->state != DEAD) return;
    o->state = FREE;
    vec_push(&W.unused, id);
}
void wire_destroy(u32 *id, int op) {
    if (!*id) return;
    if (op >= 0) wire_send(*id, op, "");
    wire_dead(*id);
    *id = 0;
}

// ── Sending ─────────────────────────────────────────────────────
void wire_flush(void) {
    while (W.fd >= 0 && !W.failing && W.out.n) {
        // With more descriptors than fit, a single byte carries the first ones
        int nfds = MIN(W.out_fds.n, FDS_AT_ONCE);
        struct iovec io = {W.out.p, W.out_fds.n > nfds ? 1 : W.out.n};
        union { struct cmsghdr h; char room[CMSG_SPACE(FDS_AT_ONCE * sizeof(int))]; } c = {0};
        struct msghdr m = {.msg_iov = &io, .msg_iovlen = 1};
        if (nfds) {
            m.msg_control = c.room;
            m.msg_controllen = CMSG_SPACE((size_t)nfds * sizeof(int));
            struct cmsghdr *h = CMSG_FIRSTHDR(&m);
            h->cmsg_level = SOL_SOCKET;
            h->cmsg_type = SCM_RIGHTS;
            h->cmsg_len = CMSG_LEN((size_t)nfds * sizeof(int));
            memcpy(CMSG_DATA(h), W.out_fds.v, (size_t)nfds * sizeof(int));
        }
        ssize_t r = sendmsg(W.fd, &m, MSG_NOSIGNAL | MSG_DONTWAIT);
        if (r < 0 && errno == EINTR) continue;
        if (r < 0 && errno == EAGAIN) {
            if (W.out.n > OUT_MAX) lost("The compositor does not answer.");
            if (!W.want_write) { W.want_write = true; watch(); }
            return;
        }
        if (r < 0) { // gone, but it may have said why: reading reports that
            W.failing = true;
            loop_watch(W.fd, POLLIN, on_socket, NULL);
            return;
        }
        for (int i = 0; i < nfds; i++) close(W.out_fds.v[i]);
        W.out_fds.n -= nfds;
        if (W.out_fds.n) memmove(W.out_fds.v, W.out_fds.v + nfds, (size_t)W.out_fds.n * sizeof(int));
        buf_drop(&W.out, (size_t)r);
    }
    if (W.want_write && !W.failing) { W.want_write = false; watch(); }
}
static void put32(u32 v) { buf_add(&W.out, &v, 4); }
void wire_send(u32 id, int op, const char *sig, ...) {
    if (!id || W.fd < 0) return; // an interface that the compositor does not have
    size_t start = W.out.n;
    put32(id);
    put32(0);
    va_list ap;
    va_start(ap, sig);
    for (; *sig; sig++) {
        if (*sig == 'f') {
            put32((u32)(i32)(va_arg(ap, double) * 256));
        } else if (*sig == 's') {
            const char *s = va_arg(ap, const char *);
            if (!s) { put32(0); continue; }
            size_t n = strnlen(s, 4000) + 1; // messages have a limit of 4096 bytes
            put32((u32)n);
            buf_add(&W.out, s, n - 1);
            buf_add(&W.out, "\0\0\0", 1 + (-n & 3));
        } else if (*sig == 'h') {
            vec_push(&W.out_fds, va_arg(ap, int));
        } else put32(va_arg(ap, u32));
    }
    va_end(ap);
    u32 head = (u32)(W.out.n - start) << 16 | (u32)op;
    memcpy(W.out.p + start + 4, &head, 4);
    if (W.out.n > 32768 || W.out_fds.n >= FDS_AT_ONCE) wire_flush();
}

// ── Receiving ───────────────────────────────────────────────────
u32 msg_u32(Msg *m) {
    u32 v;
    if (m->end - m->p < 4) { m->bad = true; m->p = m->end; return 0; }
    memcpy(&v, m->p, 4);
    m->p += 4;
    return v;
}
static const void *msg_bytes(Msg *m, u32 n) {
    size_t left = (size_t)(m->end - m->p), padded = ((size_t)n + 3) & ~(size_t)3;
    if (padded > left) { m->bad = true; m->p = m->end; return NULL; }
    const void *p = m->p;
    m->p += padded;
    return p;
}
const char *msg_str(Msg *m) {
    u32 n = msg_u32(m);
    const char *s = n ? msg_bytes(m, n) : NULL;
    if (s && !memchr(s, 0, n)) { m->bad = true; return ""; }
    return s ? s : "";
}
const u32 *msg_array(Msg *m, int *n) {
    u32 bytes = msg_u32(m);
    const u32 *a = bytes ? msg_bytes(m, bytes) : NULL; // the message was copied to where words are aligned
    *n = a ? (int)(bytes / 4) : 0;
    return a;
}

static void display_event(int op, Msg *m) {
    if (op == 1) return deleted(msg_u32(m));
    if (op != 0) return;
    u32 id = msg_u32(m), code = msg_u32(m);
    char why[600];
    snprintf(why, sizeof why, "The compositor closed the connection: %.500s (object %u, error %u)", msg_str(m), id, code);
    lost(why);
}
static void dispatch(u32 id, int op, const u8 *body, size_t n) {
    Msg m = {.p = body, .end = body + n, .fd = -1};
    if (id == 1) return display_event(op, &m);
    const Obj *o = object(id);
    if (!o || o->state == FREE) return; // sent before the compositor saw that we were done with it
    if (o->fd_event == op && W.in_fds.n) {
        m.fd = W.in_fds.v[0];
        vec_del(&W.in_fds, 0);
    }
    if (o->state == ALIVE) o->fn(id, op, &m, o->user);
    if (m.fd >= 0) close(m.fd); // the handler sets it to -1 when it keeps it
    if (m.bad) log_msg("bad event %d for object %u, %zu bytes", op, id, n), lost("The compositor sent a message that makes no sense.");
}
static void dispatch_all(void) {
    while (W.fd >= 0 && W.in.n >= 8) {
        u32 head[2];
        memcpy(head, W.in.p, 8);
        size_t size = head[1] >> 16;
        if (size < 8 || size & 3) lost("The compositor sent a message that makes no sense.");
        if (W.in.n < size) break;
        // Copied out: the handler may run the loop and read more
        _Alignas(8) u8 small[1024], *body = size > sizeof small ? xmalloc(size) : small;
        memcpy(body, W.in.p + 8, size - 8);
        buf_drop(&W.in, size);
        dispatch(head[0], (int)(head[1] & 0xFFFF), body, size - 8);
        if (body != small) free(body);
    }
}
// Returns false at the end of the stream
static bool receive(void) {
    char data[16384];
    union { struct cmsghdr h; char room[CMSG_SPACE(253 * sizeof(int))]; } c;
    for (int round = 0; round < 64; round++) {
        struct iovec io = {data, sizeof data};
        struct msghdr m = {.msg_iov = &io, .msg_iovlen = 1, .msg_control = c.room, .msg_controllen = sizeof c.room};
        ssize_t r = recvmsg(W.fd, &m, MSG_CMSG_CLOEXEC | MSG_DONTWAIT);
        if (r < 0 && errno == EINTR) continue;
        if (r < 0 && errno == EAGAIN) return true;
        if (r <= 0) return false;
        for (struct cmsghdr *h = CMSG_FIRSTHDR(&m); h; h = CMSG_NXTHDR(&m, h)) {
            if (h->cmsg_level != SOL_SOCKET || h->cmsg_type != SCM_RIGHTS) continue;
            size_t n = (h->cmsg_len - CMSG_LEN(0)) / sizeof(int);
            for (size_t i = 0; i < n; i++) {
                int fd;
                memcpy(&fd, CMSG_DATA(h) + i * sizeof fd, sizeof fd);
                vec_push(&W.in_fds, fd);
            }
        }
        if (W.in_fds.n > 1024) lost("The compositor sent a message that makes no sense.");
        buf_add(&W.in, data, (size_t)r);
        if (W.in.n > 65536) return true; // work through that first
    }
    return true;
}
static void on_socket(int fd UNUSED, int revents, void *user UNUSED) {
    if (revents & POLLOUT && !W.failing) wire_flush();
    if (!(revents & (POLLIN | POLLHUP | POLLERR))) return;
    bool more = receive();
    dispatch_all();
    if (W.fd >= 0 && !more) lost("The compositor is gone.");
}
bool wire_wait(double seconds) {
    wire_flush();
    struct pollfd p = {W.fd, POLLIN, 0};
    int r = poll(&p, 1, (int)(seconds * 1000));
    if (r > 0) on_socket(W.fd, p.revents, NULL);
    return r > 0 || (r < 0 && errno == EINTR);
}
