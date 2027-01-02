// The wire: sockets of the program, the way to the server and back, and all that can happen on it
#include "sim.h"
#include "jmap.h"
#include "real.h"
#include <netinet/in.h>

Wire *wire_of(int id) { for (int i = 0; i < W->wires.n; i++) if (W->wires.v[i]->id == id) return W->wires.v[i]; return NULL; }
static i64 later(i64 *last, double ms) { return *last = MAX(*last + 1000, W->now + (i64)(ms * 1e6)); } // in order
static double way(void) { return chance(R_NET, W->mood.late) ? between(R_NET, 20, 900) : between(R_NET, .05, 3); } // milliseconds
static void breaks(Wire *w, bool tell) { // tell: the server hears of it as well
    if (!w->broken) say("wire %d: broken", w->id);
    w->broken = true, W->bad_wire = W->now;
    if (tell && !w->told) { w->told = true; server_gone(w); }
    polls_look();
}

// ── Faults of a request ─────────────────────────────────────────
static bool asked_now; // the next effect is the first of a request
static Plan *waiting(void) { for (int i = 0; i < PLANS; i++) if (W->plan[i].kind >= F_REQ_BEFORE && W->plan[i].done == 0 && W->plan[i].at < 0) return &W->plan[i]; return NULL; }
static void asks(Wire *w, const void *q, size_t n) { // a request begins
    w->asking = true, w->asked++, w->sent = 0, w->fault = F_NONE;
    W->requests++;
    Plan *p = waiting();
    if (p) p->done = true, w->fault = p->kind, w->fault_arg = (int)(p->arg & 0xFFFF);
    else if (!W->quiet_faults && W->armed_at >= 0 && chance(R_FAULT, W->mood.requests)) w->fault = F_REQ_BEFORE + (Fault)dice(R_FAULT, F_KINDS - F_REQ_BEFORE), w->fault_arg = dice(R_FAULT, 1 << 16);
    if (!w->fault && !W->quiet_faults && W->armed_at >= 0 && W->mood.doubt > 0 && memmem(q, n, "EmailSubmission/set", 19) && memmem(q, n, "\"create\"", 8) && chance(R_FAULT, W->mood.doubt)) { // just when a letter goes
        static const Fault kinds[] = {F_REQ_HALF, F_REQ_HALF, F_REQ_HALF, F_REQ_LATE, F_REQ_GONE, F_REQ_ANSWER, F_REQ_SILENT};
        w->fault = kinds[dice(R_FAULT, COUNT(kinds))], w->fault_arg = dice(R_FAULT, 1 << 16);
    }
    const char *id = memmem(q, n, "EmailSubmission/set", 19) ? memmem(q, n, "\"emailId\":\"m", 12) : NULL;
    if (!id && memmem(q, n, "\"emailId\":\"#e\"", 14) && (id = memmem(q, n, "\"destroy\":[\"m", 13))) id++; // made anew in the same request, in the place of this one
    w->sends = id ? person_sends(atoi(id + 12)) : 0, w->plain = false;
    W->met[w->fault]++;
    if (w->fault) W->bad_wire = W->now;
    if (w->fault) say("wire %d: request %d meets with \"%s\", %d", w->id, W->requests, FAULTS[w->fault], w->fault_arg);
    step("asks", W->requests, w->fault);
    w->fault_at = w->fault == F_REQ_PART ? 1 + (size_t)w->fault_arg % 900 : 0;
}

// ── The program's side ──────────────────────────────────────────
int __wrap_socket(int family, int type, int proto) {
    if (!sim_on) return __real_socket(family, type, proto);
    if (family != AF_INET && family != AF_INET6) { errno = EACCES; return -1; }
    int fd = fd_new(FD_WIRE);
    if (fd >= 0) fd_of(fd)->wire = 0;
    return fd;
}
int __wrap_connect(int fd, const struct sockaddr *a, socklen_t n) {
    if (!sim_on) return __real_connect(fd, a, n);
    turn();
    Fd *f = fd_of(fd);
    if (!f || f->kind != FD_WIRE) { errno = EBADF; return -1; }
    if (a->sa_family != AF_INET || ntohs(((const struct sockaddr_in *)a)->sin_port) != 8080) { errno = ECONNREFUSED; return -1; }
    if (W->now < W->down_until && chance(R_NET, .5)) { W->bad_wire = W->now; errno = ENETUNREACH; return -1; }
    static int last; // ids live in the world
    Wire *w = w_alloc(sizeof *w);
    last = W->wires.n ? W->wires.v[W->wires.n - 1]->id : 0;
    *w = (Wire){.id = last + 1, .life = W->life, .refused = W->now < W->down_until};
    w->up_at = w->down_at = w->opens_at = W->now + (i64)(way() * 1e6);
    if (w->refused) W->bad_wire = W->now;
    if (w->refused && chance(R_NET, .5)) w->opens_at = W->now + 3600 * SECOND; // nobody answers at all
    w_push(&W->wires, w);
    f->wire = w->id;
    due_add(w->opens_at, EV_ARRIVES, w->id, 0, NULL);
    step("connect", w->id, w->refused);
    errno = EINPROGRESS;
    return -1;
}
ssize_t sock_send(Fd *f, const void *p, size_t n) {
    Wire *w = wire_of(f->wire);
    if (!w || !w->open) { errno = ENOTCONN; return -1; }
    if (w->broken) { errno = EPIPE; return -1; } // after the other side's goodbye the kernel still takes what is sent, and hears a moment later that nobody wants it
    const bool first = asked_now = !w->asking;
    Strike h = effect("send", n);
    if (first) asks(w, p, n); // after the plans were looked at: one that is due now meets this request
    size_t much = h.kind ? h.torn : n;
    if (!h.kind && W->mood.short_io && n > 1 && !dice(R_NET, 6)) much = 1 + (size_t)dice(R_NET, (int)MIN(n - 1, 1 << 20));
    if (w->fault == F_REQ_BEFORE) { breaks(w, true); effect_end(h); errno = ECONNRESET; return -1; }
    if (w->fault == F_REQ_PART && w->sent >= w->fault_at) { effect_end(h); turn(); return (ssize_t)MAX(much, 1); } // the kernel still takes it, and it gets nowhere
    bool cut = w->fault == F_REQ_PART && w->sent + much >= w->fault_at;
    if (cut) much = w->fault_at > w->sent ? w->fault_at - w->sent : 0;
    watch_bytes("the server", p, much);
    if (much) {
        void *copy = w_alloc(much);
        memcpy(copy, p, much);
        due_add(later(&w->up_at, way()), EV_ARRIVES, w->id, much, copy);
        w->sent += much;
    }
    if (cut) due_add(later(&w->up_at, 0), EV_BREAKS, w->id, 1, NULL);
    effect_end(h);
    turn();
    if (!much) { errno = EAGAIN; return -1; }
    return (ssize_t)much;
}
ssize_t sock_recv(Fd *f, void *p, size_t n, int flags) {
    Wire *w = wire_of(f->wire);
    if (!w || !w->open) { errno = ENOTCONN; return -1; }
    size_t left = w->there - w->took;
    if (!left) {
        if (w->broken) { errno = ECONNRESET; return -1; }
        if (w->eof) return 0;
        errno = EAGAIN;
        return -1;
    }
    n = MIN(n, left);
    if (W->mood.short_io && n > 1 && !dice(R_NET, 6)) n = 1 + (size_t)dice(R_NET, (int)n - 1);
    memcpy(p, w->down.p + w->took, n);
    if (flags & MSG_PEEK) return (ssize_t)n;
    w->took += n;
    if (w->took == w->down.n) {
        if (w->sends && w->plain) person_answered(w->sends), w->sends = 0;
        w->took = w->there = w->down.n = 0;
    }
    step("recv", w->id, (i64)n);
    return (ssize_t)n;
}
ssize_t __wrap_send(int fd, const void *p, size_t n, int flags) { if (!sim_on) return __real_send(fd, p, n, flags); turn(); Fd *f = fd_of(fd); return f ? sock_send(f, p, n) : -1; }
ssize_t __wrap_recv(int fd, void *p, size_t n, int flags) { if (!sim_on) return __real_recv(fd, p, n, flags); turn(); Fd *f = fd_of(fd); return f ? sock_recv(f, p, n, flags) : -1; }
ssize_t __wrap___recv_chk(int fd, void *p, size_t n, size_t size, int flags);
ssize_t __wrap___recv_chk(int fd, void *p, size_t n, size_t size, int flags) { (void)size; return __wrap_recv(fd, p, n, flags); }
short sock_ready(Fd *f, short want) {
    Wire *w = wire_of(f->wire);
    if (!w) return 0;
    if (w->refused && W->now >= w->opens_at) return POLLERR | POLLHUP | POLLOUT;
    if (!w->open) return 0;
    return (short)((want & POLLOUT) | (w->there > w->took || w->broken || w->eof ? POLLIN : 0) | (w->broken ? POLLHUP : 0));
}
void sock_closed(Fd *f) {
    Wire *w = wire_of(f->wire);
    if (!w) return;
    say("wire %d: closed by the program", w->id);
    if (w->fault == F_REQ_SILENT || w->mute) W->bad_wire = W->now; // only now has it given up waiting for an answer
    w->program_gone = true;
    due_add(later(&w->up_at, way()), EV_BREAKS, w->id, 1, NULL);
}
int __wrap_setsockopt(int fd, int level, int name, const void *v, socklen_t n) { return sim_on ? 0 : __real_setsockopt(fd, level, name, v, n); }
int __wrap_getsockopt(int fd, int level, int name, void *v, socklen_t *n) {
    if (!sim_on) return __real_getsockopt(fd, level, name, v, n);
    Fd *f = fd_of(fd);
    Wire *w = f ? wire_of(f->wire) : NULL;
    if (level == SOL_SOCKET && name == SO_ERROR) *(int *)v = w && w->refused ? ECONNREFUSED : 0;
    return 0;
}
int __wrap_getaddrinfo(const char *host, const char *port, const struct addrinfo *hint, struct addrinfo **out) {
    if (!sim_on) return __real_getaddrinfo(host, port, hint, out);
    pass_time((i64)(way() * 1e6));
    if (W->now < W->down_until && !str_eq(host, "localhost")) return EAI_AGAIN;
    if (!str_eq(host, "localhost") && !str_eq(host, "127.0.0.1")) return EAI_NONAME;
    struct { struct addrinfo a; struct sockaddr_in in; } *r = xcalloc(1, sizeof *r);
    r->in = (struct sockaddr_in){.sin_family = AF_INET, .sin_port = htons((u16)atoi(port ? port : "0")), .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    r->a = (struct addrinfo){.ai_family = AF_INET, .ai_socktype = SOCK_STREAM, .ai_addrlen = sizeof r->in, .ai_addr = (struct sockaddr *)&r->in};
    *out = &r->a;
    return 0;
}
void __wrap_freeaddrinfo(struct addrinfo *a) { if (sim_on) free(a); else __real_freeaddrinfo(a); }

// ── What arrives ────────────────────────────────────────────────
void wire_ev(const Ev *e) {
    Wire *w = wire_of(e->wire);
    if (!w || e->kind == EV_KINDS) { w_free(e->data); polls_look(); return; }
    if (e->kind == EV_ARRIVES && !e->n) { // the connection stands, or does not
        if (!w->refused) w->open = true;
        polls_look();
    } else if (e->kind == EV_ARRIVES) {
        step("arrives", w->id, (i64)e->n);
        if (w->eof && !w->mute) due_add(W->now + (i64)(way() * 1e6), EV_BREAKS, w->id, 0, NULL); // the server had closed it
        else if (!w->told && !w->mute) { bytes_add(&w->up, e->data, e->n); server_bytes(w); }
    } else if (e->kind == EV_ANSWERS) {
        if (!w->broken) { w->there += e->n; if (e->data) w->eof = true; }
        polls_look();
    } else if (e->kind == EV_IDLE) { // the server closes what nobody uses, as every one does after a while
        if (w->asking || w->asked != (int)e->n || w->told || w->mute || w->stream) return;
        say("wire %d: closed by the server, nobody has used it", w->id);
        w->told = true, W->bad_wire = W->now;
        due_add(later(&w->down_at, way()), EV_ANSWERS, w->id, 0, W);
    } else if (e->n && w->program_gone) { // the server hears that the program has gone
        if (!w->told) { w->told = true; server_gone(w); }
    } else breaks(w, e->n);
    if (e->kind == EV_ARRIVES) w_free(e->data);
}
void wire_answer(Wire *w, const void *p, size_t n, bool last) {
    if (w->told || w->broken || w->program_gone) return;
    bool cut = false;
    if (w->fault == F_REQ_SILENT) { say("wire %d: the answer never comes", w->id); return; }
    if (w->fault == F_REQ_GONE) { due_add(later(&w->down_at, way()), EV_BREAKS, w->id, 1, NULL); return; }
    if (w->fault == F_REQ_ANSWER) n = n > 1 ? 1 + (size_t)w->fault_arg % (n - 1) : n, cut = true;
    w->plain = !cut && n > 12 && !memcmp(p, "HTTP/1.1 200", 12);
    bytes_add(&w->down, p, n);
    for (size_t at = 0; at < n;) { // in pieces, now and then
        size_t k = W->mood.short_io && !dice(R_NET, 4) ? 1 + (size_t)dice(R_NET, (int)(n - at)) : n - at;
        due_add(later(&w->down_at, way()), EV_ANSWERS, w->id, k, NULL);
        at += k;
    }
    if (cut && w->fault_arg >> 12 & 1) { w->told = true; due_add(later(&w->down_at, 0), EV_ANSWERS, w->id, 0, W); } // a goodbye in the middle, as when the server is stopped
    else if (cut) due_add(later(&w->down_at, 0), EV_BREAKS, w->id, 1, NULL);
    else if (last) due_add(later(&w->down_at, 0), EV_ANSWERS, w->id, 0, W);
    if (!w->stream) w->asking = false;
    if (W->mood.idle > 0 && !w->stream && !cut) due_add(W->now + (i64)((W->quiet_faults ? MAX(W->mood.idle, 5) : W->mood.idle) * 1e9), EV_IDLE, w->id, (size_t)w->asked, NULL);
}
void wire_life_over(void) { // the kernel closes all of them; what is on its way still arrives
    for (int i = 0; i < W->wires.n; i++) {
        Wire *w = W->wires.v[i];
        if (!w->program_gone) { w->program_gone = true; due_add(later(&w->up_at, way()), EV_BREAKS, w->id, 1, NULL); }
    }
}

// ── Effects, and the faults that are planned at them ────────────
static void line_down(double seconds) {
    say("no network for %.1f s", seconds);
    W->bad_wire = W->down_until = W->now + (i64)(seconds * 1e9);
    for (int i = 0; i < W->wires.n; i++) {
        Wire *w = W->wires.v[i];
        if (w->program_gone || w->broken) continue;
        if (chance(R_NET, .5)) breaks(w, true);
        else { say("wire %d: silent from now on", w->id); w->mute = true; if (!w->told) w->told = true, server_gone(w); } // nobody is told, as when a cable is pulled
    }
}
Strike effect(const char *what, size_t n) {
    Strike h = {0};
    W->effects++;
    if (W->armed_at >= 0 && W->effects - W->armed_at < COUNT(W->kinds)) W->kinds[W->effects - W->armed_at] = str_eq(what, "send") ? n && asked_now ? 'r' : 's' : 'd';
    asked_now = false;
    step(what, W->effects, (i64)n);
    for (int i = 0; i < PLANS && W->armed_at >= 0; i++) {
        Plan *p = &W->plan[i];
        if (!p->kind || p->done || p->at < 0 || p->at != W->effects - W->armed_at) continue;
        say("planned: %s, %u", FAULTS[p->kind], p->arg);
        step("fault", p->kind, p->arg);
        if (p->kind >= F_REQ_BEFORE) { p->at = -1; continue; } // the next request meets with it
        p->done = true, W->met[p->kind]++;
        double seconds = (double)(1 + p->arg % 97) * .4;
        if (p->kind == F_FULL) W->disk.full_until = W->now + (i64)(seconds * 3 * 1e9), W->disk.room = p->arg / 97 % 3 ? 0 : p->arg % 3000;
        else if (p->kind == F_SLOW) W->disk.slow_until = W->now + (i64)(seconds * 1e9);
        else if (p->kind == F_DOWN) line_down(seconds);
        else if (p->arg % 3 == 0) life_ends(p->kind == F_CUT ? END_CUT : END_KILLED);
        else h = (Strike){p->kind, p->arg % 3 == 1 ? n : (size_t)((double)n * (double)(p->arg / 3 % 1000) / 1000)};
    }
    return h;
}
void effect_end(Strike h) { if (h.kind) life_ends(h.kind == F_CUT ? END_CUT : END_KILLED); }
