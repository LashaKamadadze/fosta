// Questions to the system's name servers that getaddrinfo cannot ask: SRV and
// TXT records. RFC 1035, 2782. UDP first, TCP when the answer does not fit.
#include "net/conn.h"
#include <arpa/inet.h>
#include <errno.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

enum { T_CNAME = 5, T_SRV = 33, SERVERS = 3, ROUNDS = 2, MAX_JUMPS = 32, MAX_ALIASES = 8, MAX_SRV = 32 };
#define WAIT_FOR 2.5 // seconds per question

static const char *conf_path = "/etc/resolv.conf";
static int dns_port = 53;

typedef struct { const u8 *p; size_t n; } Packet;
static u32 u16_at(Packet m, size_t at) { return at + 2 <= m.n ? (u32)(m.p[at] << 8 | m.p[at + 1]) : 0; }

// ── Names ───────────────────────────────────────────────────────
static size_t put_name(u8 *out, const char *name) { // 0 if it is not one
    size_t at = 0;
    for (const char *s = name; *s;) {
        size_t n = strcspn(s, ".");
        if (!n || n > 63 || at + n + 2 > 255) return 0;
        out[at++] = (u8)n;
        memcpy(out + at, s, n);
        at += n;
        s += n + (s[n] == '.');
    }
    out[at++] = 0;
    return at > 1 ? at : 0;
}
// Where the name ends in the packet, or 0. Pointers may only lead backwards.
static size_t get_name(Packet m, size_t at, char out[256]) {
    size_t end = 0, n = 0, floor = at;
    int jumps = 0;
    for (;;) {
        if (at >= m.n) return 0;
        size_t len = m.p[at];
        if (len >= 0xC0) {
            size_t to = u16_at(m, at) & 0x3FFF;
            if (at + 2 > m.n || to >= floor || ++jumps > MAX_JUMPS) return 0;
            if (!end) end = at + 2;
            at = floor = to;
            continue;
        }
        if (len > 63) return 0;
        at++;
        if (!len) break;
        if (at + len > m.n || n + len + 2 > 255) return 0;
        if (n) out[n++] = '.';
        for (size_t i = 0; i < len; i++) {
            u8 c = m.p[at + i];
            if (c <= 32 || c >= 127 || c == '.') return 0; // no host or service has these
            out[n++] = (char)c;
        }
        at += len;
    }
    out[n] = 0;
    return end ? end : at;
}

// ── Asking ──────────────────────────────────────────────────────
static int servers(struct sockaddr_storage out[SERVERS]) {
    Buf b = {0};
    int n = 0;
    read_file(conf_path, &b);
    for (char *line = b.p, *next; line && *line && n < SERVERS; line = next) {
        next = strchr(line, '\n');
        if (next) *next++ = 0;
        char addr[64];
        if (sscanf(line, " nameserver %63s", addr) != 1) continue;
        char *zone = strchr(addr, '%');
        if (zone) *zone++ = 0;
        struct sockaddr_in *v4 = (struct sockaddr_in *)&out[n];
        struct sockaddr_in6 *v6 = (struct sockaddr_in6 *)&out[n];
        memset(&out[n], 0, sizeof out[n]);
        if (inet_pton(AF_INET, addr, &v4->sin_addr) == 1) {
            v4->sin_family = AF_INET;
            v4->sin_port = htons((u16)dns_port);
            n++;
        } else if (inet_pton(AF_INET6, addr, &v6->sin6_addr) == 1) {
            v6->sin6_family = AF_INET6;
            v6->sin6_port = htons((u16)dns_port);
            if (zone) v6->sin6_scope_id = (u32)atoi(zone);
            n++;
        }
    }
    buf_free(&b);
    return n;
}
static bool until(int fd, short what, double deadline, Cancel *stop) {
    for (;;) {
        double left = deadline - now_s();
        struct pollfd pf[2] = {{fd, what, 0}, {stop->fd, POLLIN, 0}};
        int r = left <= 0 || atomic_load(&stop->on) ? 0 : poll(pf, 2, (int)(left * 1000) + 1);
        if (r < 0 && errno == EINTR) continue;
        return r > 0 && !atomic_load(&stop->on);
    }
}
static bool answers(Packet q, Packet a) { // whether a is the reply to q, question and all
    if (a.n < q.n || memcmp(a.p, q.p, 2) || !(a.p[2] & 0x80) || (a.p[2] & 0x78) || u16_at(a, 4) != 1) return false;
    for (size_t i = 12; i < q.n; i++) {
        u8 x = q.p[i], y = a.p[i];
        if (x != y && !((x | 32) == (y | 32) && (x | 32) >= 'a' && (x | 32) <= 'z')) return false;
    }
    return true;
}
static int dial(const struct sockaddr_storage *to, int type) {
    int fd = socket(to->ss_family, type | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    socklen_t len = to->ss_family == AF_INET ? sizeof(struct sockaddr_in) : sizeof(struct sockaddr_in6);
    if (fd >= 0 && connect(fd, (const struct sockaddr *)to, len) && errno != EINPROGRESS) { close(fd); fd = -1; }
    return fd;
}
static bool ask_udp(const struct sockaddr_storage *to, Packet q, Buf *out, Cancel *stop) {
    int fd = dial(to, SOCK_DGRAM); // connected: only this server's packets arrive
    double deadline = now_s() + WAIT_FOR;
    bool ok = false;
    if (fd < 0) return false;
    if (send(fd, q.p, q.n, MSG_NOSIGNAL) == (ssize_t)q.n)
        while (!ok && until(fd, POLLIN, deadline, stop)) {
            u8 b[4096];
            ssize_t r = recv(fd, b, sizeof b, 0);
            if (r < 0 && errno != EAGAIN && errno != EINTR) break;
            if (r < 12 || !answers(q, (Packet){b, (size_t)r})) continue; // forged or late: go on listening
            out->n = 0;
            buf_add(out, b, (size_t)r);
            ok = true;
        }
    close(fd);
    return ok;
}
static bool ask_tcp(const struct sockaddr_storage *to, Packet q, Buf *out, Cancel *stop) {
    int fd = dial(to, SOCK_STREAM);
    double deadline = now_s() + WAIT_FOR * 2;
    if (fd < 0) return false;
    u8 msg[2 + 512] = {(u8)(q.n >> 8), (u8)q.n};
    memcpy(msg + 2, q.p, q.n);
    bool ok = until(fd, POLLOUT, deadline, stop) && send(fd, msg, q.n + 2, MSG_NOSIGNAL) == (ssize_t)q.n + 2;
    out->n = 0;
    size_t want = 2;
    while (ok && out->n < want) {
        u8 b[4096];
        ok = until(fd, POLLIN, deadline, stop);
        ssize_t r = ok ? recv(fd, b, MIN(sizeof b, want - out->n), 0) : 0;
        if (r < 0 && (errno == EAGAIN || errno == EINTR)) continue;
        if (r <= 0) { ok = false; break; }
        buf_add(out, b, (size_t)r);
        if (out->n == 2) want = 2 + ((size_t)(u8)out->p[0] << 8 | (u8)out->p[1]);
    }
    close(fd);
    if (ok) buf_drop(out, 2);
    return ok && out->n >= 12 && answers(q, (Packet){(const u8 *)out->p, out->n});
}
static bool ask(const char *name, int type, Buf *out, Cancel *stop) {
    struct sockaddr_storage to[SERVERS];
    u8 q[12 + 255 + 4] = {[2] = 1, [5] = 1}; // one question, please find out
    int n = servers(to);
    size_t len = put_name(q + 12, name);
    if (!len) return false;
    q[12 + len + 1] = (u8)type;
    q[12 + len + 3] = 1;
    for (int round = 0; round < ROUNDS; round++)
        for (int i = 0; i < n && !atomic_load(&stop->on); i++) {
            random_bytes(q, 2);
            Packet m = {q, 12 + len + 4};
            if (!ask_udp(&to[i], m, out, stop)) continue;
            if ((out->p[2] & 2) && !ask_tcp(&to[i], m, out, stop)) continue;
            int rcode = out->p[3] & 15;
            if (rcode == 0 || rcode == 3) return true;
        }
    return false;
}

// ── Reading answers ─────────────────────────────────────────────
// Calls fn for every record of the type that belongs to the name, or to what it is an alias of
static void each_record(Packet m, const char *name, int type, void (*fn)(Packet m, size_t at, size_t n, void *user), void *user) {
    char want[256], owner[256];
    size_t start = get_name(m, 12, owner);
    if (!start || (m.p[3] & 15)) return;
    start += 4;
    snprintf(want, sizeof want, "%s", name);
    size_t wn = strlen(want);
    if (wn && want[wn - 1] == '.') want[wn - 1] = 0;
    for (int alias = 0; alias < MAX_ALIASES; alias++) {
        bool found = false, moved = false;
        size_t at = start;
        for (u32 i = 0; i < u16_at(m, 6) && !moved; i++) {
            at = get_name(m, at, owner);
            if (!at || at + 10 > m.n) return;
            u32 t = u16_at(m, at), cls = u16_at(m, at + 2), len = u16_at(m, at + 8);
            at += 10;
            if (at + len > m.n) return;
            if (cls == 1 && str_ieq(owner, want)) {
                if (t == (u32)type) { found = true; fn(m, at, len, user); }
                else if (t == T_CNAME) {
                    char to[256];
                    if (get_name(m, at, to) != at + len) return;
                    memcpy(want, to, sizeof want);
                    moved = true;
                }
            }
            at += len;
        }
        if (found || !moved) return;
    }
}
typedef struct { Srv v[MAX_SRV]; int n; } SrvList;
static void on_srv(Packet m, size_t at, size_t n, void *user) {
    SrvList *l = user;
    if (l->n == MAX_SRV || n < 7) return;
    Srv s = {.prio = (int)u16_at(m, at), .weight = (int)u16_at(m, at + 2), .port = (int)u16_at(m, at + 4)};
    if (get_name(m, at + 6, s.target) != at + n || !*s.target || !s.port) return; // "." means: not offered here
    l->v[l->n++] = s;
}
static int by_prio(const void *a, const void *b) {
    const Srv *x = a, *y = b;
    return x->prio != y->prio ? x->prio - y->prio : (x->weight > 0) - (y->weight > 0);
}
static void draw_lots(SrvList *l) { // RFC 2782: by priority, then at random by weight
    qsort(l->v, (size_t)l->n, sizeof *l->v, by_prio);
    for (int i = 0; i < l->n; i++) {
        u32 sum = 0, r, k = 0;
        int end = i;
        while (end < l->n && l->v[end].prio == l->v[i].prio) sum += (u32)l->v[end++].weight;
        random_bytes(&r, sizeof r);
        r %= sum + 1;
        int pick = i;
        for (; pick < end - 1; pick++) if ((k += (u32)l->v[pick].weight) >= r) break;
        Srv s = l->v[pick];
        memmove(l->v + i + 1, l->v + i, (size_t)(pick - i) * sizeof s);
        l->v[i] = s;
    }
}
int dns_srv(HttpClient *c, const char *name, Srv *out, int max) {
    Buf b = {0};
    SrvList l = {0};
    const char *of = name;
    while (*of == '_' && strchr(of, '.')) of = strchr(of, '.') + 1; // "_jmap._tcp.x.ge" is about x.ge
    if (http_by_proxy(c, of)) return 0;
    if (ask(name, T_SRV, &b, http_stop(c))) each_record((Packet){(const u8 *)b.p, b.n}, name, T_SRV, on_srv, &l);
    buf_free(&b);
    draw_lots(&l);
    int n = CLAMP(max, 0, l.n);
    memcpy(out, l.v, (size_t)n * sizeof *out);
    return n;
}
