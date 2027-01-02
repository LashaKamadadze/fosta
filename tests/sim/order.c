// Threads and time. The threads are real ones, but only one holds the baton; whoever gives it away chooses the next by the seed.
// When all of them wait, the clock jumps to whatever is due first.
#include "jmap.h"
#include "real.h"
#include <limits.h>
#include <linux/futex.h>
#include <poll.h>
#include <stdatomic.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

enum { THREADS = 512 };
typedef enum { FREE, READY, WAITS, OVER } State;
typedef struct {
    int no;
    State state;
    _Atomic u32 baton;
    pthread_t real;
    void *(*fn)(void *);
    void *arg, *ret;
    const void *what;        // it waits for this
    i64 until;               // 0: for ever
    bool roused, loose;      // loose: nobody will join it
    struct pollfd *poll; nfds_t polls;
    int rank;
    pthread_mutex_t *lock;   // it waits for whoever holds this
    i64 ready;               // since when it could go on, and somebody else does; 0: it is its turn, or it waits
} Th;
static Th th[THREADS];
static int threads;          // so many entries were ever used
static _Thread_local Th *me;
static Th *left;             // its thread has just ended: the next one waits until it is truly gone, so that nothing of it runs beside
bool sim_on;

int thread_no(void) { return me ? me->no : 0; }
static void futex(_Atomic u32 *at, int op, u32 v) { sim_syscall(SYS_futex, (long)at, op | FUTEX_PRIVATE_FLAG, v, 0, 0, 0); }

// ── What is due ─────────────────────────────────────────────────
void due_add(i64 at, EvKind kind, int wire, size_t n, void *data) { w_push(&W->due, ((Ev){at, ++W->order, kind, wire, n, data})); }
static int first_due(void) {
    int best = -1;
    for (int i = 0; i < W->due.n; i++) {
        const Ev *e = &W->due.v[i], *b = &W->due.v[MAX(best, 0)];
        if (best < 0 || e->at < b->at || (e->at == b->at && e->order < b->order)) best = i;
    }
    return best;
}
i64 due_next(void) { int i = first_due(); return i < 0 ? INT64_MAX : W->due.v[i].at; }
void due_run(void) {
    for (int i; (i = first_due()) >= 0 && W->due.v[i].at <= W->now;) {
        Ev e = W->due.v[i];
        W->due.v[i] = W->due.v[--W->due.n];
        if (e.kind == EV_WORK || e.kind == EV_PUSH) server_ev(&e); else if (e.kind == EV_OTHER) things_other(false); else wire_ev(&e);
    }
}

// ── The baton ───────────────────────────────────────────────────
static void wait_for_baton(Th *t) {
    while (!atomic_exchange(&t->baton, 0)) futex(&t->baton, FUTEX_WAIT, 0);
    t->ready = 0;
    if (left) { Th *gone = left; left = NULL; __real_pthread_join(gone->real, NULL); if (gone->loose) gone->state = FREE; }
}
static Th *choose(bool must) { // must: this one cannot go on
    Th *ready[THREADS];
    for (;;) {
        due_run();
        int n = 0;
        for (int i = 0; i < threads; i++) {
            Th *t = &th[i];
            if (t->state == WAITS && t->until && t->until <= W->now) t->state = READY, t->roused = false;
            if (t->state != READY) t->ready = 0; else if (t != me && !t->ready) t->ready = W->now;
            if (t->state == READY) ready[n++] = t;
        }
        if (!n) {
            i64 next = due_next();
            for (int i = 0; i < threads; i++) if (th[i].state == WAITS && th[i].until) next = MIN(next, th[i].until);
            if (next == INT64_MAX) wrong("every thread waits, and nothing will ever wake one of them");
            W->now = MAX(W->now, next);
            continue;
        }
        // On no computer does one that draws all the time keep the others from the processor for long: whoever could have gone on for a second does
        for (int i = 0; !must && i < n; i++) if (ready[i] != me && W->now - ready[i]->ready > SECOND) return ready[i];
        if (!must && (n == 1 || chance(R_ORDER, W->mood.stay))) return me;
        if (!W->mood.ranks) return ready[dice(R_ORDER, n)];
        Th *best = ready[0]; // the one with the highest rank, and now and then the ranks change
        for (int i = 1; i < n; i++) if (ready[i]->rank > best->rank) best = ready[i];
        if (!dice(R_ORDER, 40)) best->rank = dice(R_ORDER, 1000);
        return best;
    }
}
static void give(Th *t) { atomic_store(&t->baton, 1); futex(&t->baton, FUTEX_WAKE, 1); }
static void go_to(Th *t) {
    if (t == me) return;
    W->switches++;
    step("switch", t->no, 0);
    Th *mine = me;
    give(t);
    wait_for_baton(mine);
}
void turn(void) {
    static const int cost[] = {2000, 20000, 200000}; // nanoseconds for a step, on a computer that is fast, busy, or on its knees
    W->now += dice(R_TIME, cost[W->mood.slowness]) + 200;
    if (W->mood.hiccups && !dice(R_TIME, 3000)) W->now += (i64)(between(R_TIME, .001, .3) * 1e9);
    if (W->steps > 30000000) wrong("the program runs in circles");
    go_to(choose(false));
}
bool sleep_on(const void *what, i64 until) {
    me->what = what, me->until = until, me->roused = false;
    me->state = WAITS;
    go_to(choose(true));
    me->what = NULL, me->until = 0;
    return me->roused;
}
void pass_time(i64 ns) { if (ns > 0) sleep_on(NULL, W->now + ns); else turn(); }
void rouse(const void *what, bool all) {
    Th *waits[THREADS];
    int n = 0;
    for (int i = 0; i < threads; i++) if (th[i].state == WAITS && th[i].what == what && what) waits[n++] = &th[i];
    if (!n) return;
    if (!all) waits[0] = waits[dice(R_ORDER, n)], n = 1;
    for (int i = 0; i < n; i++) waits[i]->state = READY, waits[i]->roused = true;
}
void order_begin(void) {
    threads = 0;
    me = &th[threads++];
    *me = (Th){.no = 0, .state = READY, .rank = dice(R_ORDER, 1000)};
}

// ── pthread ─────────────────────────────────────────────────────
static void *begins(void *arg) {
    Th *t = me = arg;
    wait_for_baton(t);
    t->ret = t->fn(t->arg);
    step("ends", t->no, 0);
    t->state = OVER;
    rouse(t, true);
    left = t;
    Th *next = choose(true);
    give(next);
    return NULL;
}
int __wrap_pthread_create(pthread_t *out, const pthread_attr_t *attr, void *(*fn)(void *), void *arg) {
    if (!sim_on) return __real_pthread_create(out, attr, fn, arg);
    int i = 1, loose = 0;
    while (i < threads && th[i].state != FREE) i++;
    if (i == THREADS) return EAGAIN;
    threads = MAX(threads, i + 1);
    if (attr) pthread_attr_getdetachstate(attr, &loose);
    Th *t = &th[i];
    *t = (Th){.no = i, .state = READY, .fn = fn, .arg = arg, .loose = loose == PTHREAD_CREATE_DETACHED, .rank = dice(R_ORDER, 1000)};
    if (__real_pthread_create(&t->real, NULL, begins, t)) { t->state = FREE; return EAGAIN; }
    *out = (pthread_t)t;
    W->threads++;
    step("thread", i, 0);
    turn();
    return 0;
}
static Th *th_of(pthread_t t) { return (Th *)t; }
int __wrap_pthread_join(pthread_t p, void **ret) {
    if (!sim_on) return __real_pthread_join(p, ret);
    Th *t = th_of(p);
    turn();
    while (t->state != OVER) sleep_on(t, 0);
    if (ret) *ret = t->ret;
    t->state = FREE;
    return 0;
}
int __wrap_pthread_detach(pthread_t p) {
    if (!sim_on) return __real_pthread_detach(p);
    Th *t = th_of(p);
    t->loose = true;
    if (t->state == OVER) t->state = FREE;
    return 0;
}
// glibc keeps the kind in __kind, its lowest bits: 1 is one that may be taken again by its owner. We are the only ones who
// touch the rest of it, so it serves us as well
enum { AGAIN = PTHREAD_MUTEX_RECURSIVE };
static bool held(const pthread_mutex_t *m) { return m->__data.__owner; }
static bool take(pthread_mutex_t *m) {
    if (held(m) && !(m->__data.__owner == me->no + 1 && (m->__data.__kind & 3) == AGAIN)) return false;
    m->__data.__owner = me->no + 1;
    m->__data.__count++;
    return true;
}
// The window may never wait for the disk, neither until it has something for certain nor until it takes what is written: neither itself, nor for a lock whose holder does, however many others wait in between
// (890). Counted from one look at what there is to do (poll) to the next. Not at the start and at the end, where nobody has a window that he could press anything in
static struct { i64 since, stood; } still;
void still_disk(i64 from) { // the disk has kept this thread since then
    const Th *t = &th[0];
    i64 since = from;
    while (t != me && t->state == WAITS && t->lock && held(t->lock)) since = MAX(since, t == &th[0] ? still.since : 0), t = &th[t->lock->__data.__owner - 1];
    if (t != me || !window_up()) return;
    still.stood += W->now - since;
    if (still.stood <= SECOND / 2) return;
    still.stood = 0;
    wrong(me->no ? "the window stands still for more than half a second, for a lock whose holder waits for the disk" : "the window stands still for more than half a second, for it waits for the disk itself");
}
static void lock(pthread_mutex_t *m) {
    if (m->__data.__owner == me->no + 1 && (m->__data.__kind & 3) != AGAIN) wrong("a thread waits for a lock that it holds itself: addr2line %#lx", (long)__builtin_return_address(0));
    if (!me->no) still.since = W->now;
    me->lock = m;
    while (!take(m)) sleep_on(m, 0);
    me->lock = NULL;
}
static void unlock(pthread_mutex_t *m) {
    if (m->__data.__owner != me->no + 1) wrong("a lock is opened by a thread that does not hold it");
    if (--m->__data.__count) return;
    m->__data.__owner = 0;
    rouse(m, false);
}
int __wrap_pthread_mutex_lock(pthread_mutex_t *m) { if (!sim_on) return __real_pthread_mutex_lock(m); turn(); lock(m); return 0; }
int __wrap_pthread_mutex_trylock(pthread_mutex_t *m) { if (!sim_on) return __real_pthread_mutex_trylock(m); turn(); return take(m) ? 0 : EBUSY; }
int __wrap_pthread_mutex_unlock(pthread_mutex_t *m) { if (!sim_on) return __real_pthread_mutex_unlock(m); unlock(m); turn(); return 0; }

static i64 wall_to_now(i64 t) { return t - W->wall; }
static int cond_wait(pthread_cond_t *c, pthread_mutex_t *m, i64 until) {
    unsigned depth = m->__data.__count;
    m->__data.__count = 1;
    unlock(m);
    bool roused = sleep_on(c, until);
    lock(m);
    m->__data.__count = depth;
    step(roused ? "woken" : "late", 0, 0);
    return roused ? 0 : ETIMEDOUT;
}
int __wrap_pthread_cond_wait(pthread_cond_t *c, pthread_mutex_t *m) {
    if (!sim_on) return __real_pthread_cond_wait(c, m);
    cond_wait(c, m, 0);
    return 0;
}
int __wrap_pthread_cond_timedwait(pthread_cond_t *c, pthread_mutex_t *m, const struct timespec *t) {
    if (!sim_on) return __real_pthread_cond_timedwait(c, m, t);
    i64 until = t->tv_sec * SECOND + t->tv_nsec;
    if (!(c->__data.__wrefs & 2)) until = wall_to_now(until); // where glibc notes that it goes by CLOCK_MONOTONIC
    if (until <= W->now) { turn(); return ETIMEDOUT; }
    return cond_wait(c, m, until);
}
int __wrap_pthread_cond_signal(pthread_cond_t *c) { if (!sim_on) return __real_pthread_cond_signal(c); rouse(c, false); turn(); return 0; }
int __wrap_pthread_cond_broadcast(pthread_cond_t *c) { if (!sim_on) return __real_pthread_cond_broadcast(c); rouse(c, true); turn(); return 0; }

static struct { pthread_rwlock_t *at; int readers, writer; } rw[64]; // few, and they stay
static int rw_of(pthread_rwlock_t *l) {
    for (int i = 0; i < COUNT(rw); i++) { if (!rw[i].at) rw[i].at = l; if (rw[i].at == l) return i; }
    sim_bug("too many rwlocks");
}
int __wrap_pthread_rwlock_rdlock(pthread_rwlock_t *l) { if (!sim_on) return __real_pthread_rwlock_rdlock(l); turn(); int i = rw_of(l); while (rw[i].writer) sleep_on(l, 0); rw[i].readers++; return 0; }
int __wrap_pthread_rwlock_wrlock(pthread_rwlock_t *l) { if (!sim_on) return __real_pthread_rwlock_wrlock(l); turn(); int i = rw_of(l); while (rw[i].writer || rw[i].readers) sleep_on(l, 0); rw[i].writer = 1; return 0; }
int __wrap_pthread_rwlock_unlock(pthread_rwlock_t *l) { if (!sim_on) return __real_pthread_rwlock_unlock(l); int i = rw_of(l); if (rw[i].writer) rw[i].writer = 0; else rw[i].readers--; rouse(l, true); turn(); return 0; }
int __wrap_pthread_once(pthread_once_t *o, void (*fn)(void)) { // 2 is what glibc has there when it is done
    if (!sim_on) return __real_pthread_once(o, fn);
    turn();
    while (*o == 1) sleep_on(o, 0);
    if (*o & 2) return 0;
    *o = 1;
    fn();
    *o = 2;
    rouse(o, true);
    return 0;
}
int __wrap_pthread_sigmask(int how, const sigset_t *set, sigset_t *old) { return sim_on ? 0 : __real_pthread_sigmask(how, set, old); }

// ── Clocks and naps ─────────────────────────────────────────────
int __wrap_clock_gettime(clockid_t c, struct timespec *t) {
    if (!sim_on) return __real_clock_gettime(c, t);
    W->now += 60; // whoever only looks at the clock gets on as well
    i64 v = W->now + (c == CLOCK_REALTIME || c == CLOCK_REALTIME_COARSE ? W->wall : 0);
    *t = (struct timespec){v / SECOND, v % SECOND};
    return 0;
}
time_t __wrap_time(time_t *t) {
    if (!sim_on) return __real_time(t);
    time_t v = (W->now + W->wall) / SECOND;
    if (t) *t = v;
    return v;
}
int __wrap_nanosleep(const struct timespec *t, struct timespec *left_) { if (!sim_on) return __real_nanosleep(t, left_); pass_time(t->tv_sec * SECOND + t->tv_nsec); return 0; }
int __wrap_usleep(useconds_t us) { if (!sim_on) return __real_usleep(us); pass_time((i64)us * 1000); return 0; }

// ── poll: what lies ready is known by wire.c ────────────────────
int fds_ready(struct pollfd *p, nfds_t n);
void polls_look(void) { // something about a descriptor has changed
    for (int i = 0; i < threads; i++) if (th[i].state == WAITS && th[i].poll && fds_ready(th[i].poll, th[i].polls)) th[i].state = READY, th[i].roused = true;
}
int __wrap_poll(struct pollfd *p, nfds_t n, int ms) {
    if (!sim_on) return __real_poll(p, n, ms);
    turn();
    if (!me->no) still.stood = 0;
    i64 until = ms > 0 ? W->now + (i64)ms * 1000000 : 0;
    int r = fds_ready(p, n);
    while (!r && ms && !(until && until <= W->now)) {
        me->poll = p, me->polls = n;
        sleep_on(NULL, until);
        me->poll = NULL;
        r = fds_ready(p, n);
    }
    step("poll", r, ms);
    return r;
}
int __wrap___poll_chk(struct pollfd *p, nfds_t n, int ms, size_t size) { (void)size; return __wrap_poll(p, n, ms); }
