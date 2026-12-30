#include "base/loop.h"
#include <errno.h>
#include <math.h>
#include <poll.h>
#include <pthread.h>
#include <sys/eventfd.h>
#include <unistd.h>

typedef struct { int fd, events; LoopFdFn fn; void *user; u32 serial; } Watch;
typedef struct { int id; double due; LoopFn fn; void *user; } Timer;
typedef struct { LoopFn fn; void *user; } Call;
typedef Vec(Call) Calls;

static struct {
    Vec(Watch) watches;
    Vec(Timer) timers;
    Calls hooks;
    Vec(struct pollfd) polled;
    Vec(u32) serials; // of the watch behind each polled entry
    u32 serial;
    int next_timer;
    bool quit;
} L = {.next_timer = 1};

// Shared with other threads
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static Calls posted;       // those before `head` have been taken out
static int head;
static u64 taken;          // how many ever were
static int wake_fd = -1;   // readable while something waits

static const double SLICE = 0.004; // of posted calls at a time: half of a frame at 120 Hz

void loop_init(void) {
    L.quit = false;
    pthread_mutex_lock(&lock);
    if (wake_fd < 0) wake_fd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    bool ok = wake_fd >= 0;
    pthread_mutex_unlock(&lock);
    if (!ok) die("cannot create an eventfd: %s", strerror(errno));
}

// ── File descriptors ────────────────────────────────────────────
static Watch *find_watch(int fd) {
    for (int i = 0; i < L.watches.n; i++) if (L.watches.v[i].fd == fd) return &L.watches.v[i];
    return NULL;
}
void loop_watch(int fd, int events, LoopFdFn fn, void *user) {
    if (fd < 0) return;
    // A new serial, so that an event polled for an earlier owner of this number is not delivered to us
    Watch w = {fd, events, fn, user, ++L.serial}, *old = find_watch(fd);
    if (old) *old = w;
    else vec_push(&L.watches, w);
}
void loop_unwatch(int fd) {
    Watch *w = find_watch(fd);
    if (w) vec_del(&L.watches, (int)(w - L.watches.v));
}

// ── Timers ──────────────────────────────────────────────────────
int loop_timer(double seconds, LoopFn fn, void *user) {
    if (!(seconds > 0)) seconds = 0;
    int id = L.next_timer;
    L.next_timer = id == INT32_MAX ? 1 : id + 1;
    vec_push(&L.timers, ((Timer){id, now_s() + seconds, fn, user}));
    return id;
}
void loop_cancel(int id) {
    for (int i = 0; i < L.timers.n; i++) if (L.timers.v[i].id == id) { vec_del(&L.timers, i); return; }
}
static int first_timer(double before) {
    int best = -1;
    for (int i = 0; i < L.timers.n; i++) {
        const Timer *t = &L.timers.v[i];
        if (t->due <= before && (best < 0 || t->due < L.timers.v[best].due)) best = i;
    }
    return best;
}
static void run_timers(void) {
    // Timers set by these callbacks are due after `now`, so this ends
    double now = now_s();
    for (int i; (i = first_timer(now)) >= 0;) {
        Timer t = L.timers.v[i];
        vec_del(&L.timers, i);
        t.fn(t.user);
    }
}

// ── Calls from other threads ────────────────────────────────────
void loop_post(LoopFn fn, void *user) {
    pthread_mutex_lock(&lock);
    if (head > 1024 && head > posted.n / 2) { // a queue that never runs empty
        memmove(posted.v, posted.v + head, (size_t)(posted.n - head) * sizeof *posted.v);
        posted.n -= head;
        head = 0;
    }
    vec_push(&posted, ((Call){fn, user}));
    if (wake_fd >= 0 && posted.n - head == 1) {
        u64 one = 1;
        if (write(wake_fd, &one, sizeof one) < 0) {} // full means it is awake already
    }
    pthread_mutex_unlock(&lock);
}
static bool any_posted(void) {
    pthread_mutex_lock(&lock);
    bool any = posted.n > head;
    pthread_mutex_unlock(&lock);
    return any;
}
// How many calls will have been taken when all that wait now have
static u64 posted_until(void) {
    pthread_mutex_lock(&lock);
    u64 until = taken + (u64)(posted.n - head);
    pthread_mutex_unlock(&lock);
    return until;
}
static bool take(u64 until, Call *c) { // the oldest one, if it was posted before `until`
    pthread_mutex_lock(&lock);
    bool any = posted.n > head && taken < until;
    if (any) {
        *c = posted.v[head++];
        taken++;
        u64 count;
        if (head == posted.n) {
            if (read(wake_fd, &count, sizeof count) < 0) {}
            vec_free(&posted);
            head = 0;
        }
    }
    pthread_mutex_unlock(&lock);
    return any;
}
static bool run_one(u64 until) {
    extern const char __executable_start[] __attribute__((weak));
    Call c;
    if (!take(until, &c)) return false;
    double t = now_s();
    c.fn(c.user);
    t = now_s() - t;
    if (t > SLICE) log_msg("loop: a posted call took %.1f ms: addr2line -fe fosta %#tx", t * 1000, (char *)c.fn - __executable_start);
    return true;
}
// Runs what was posted before `until`, for one slice of time; strictly in order, for the queue is one, also for a call
// that steps the loop itself
static void run_posted(u64 until) {
    for (double end = now_s() + SLICE; run_one(until) && now_s() < end;) {}
}

// ── Running ─────────────────────────────────────────────────────
void loop_before_sleep(LoopFn fn, void *user) { vec_push(&L.hooks, ((Call){fn, user})); }

static int wait_ms(double seconds) {
    if (L.quit || any_posted()) return 0;
    for (int i = 0; i < L.timers.n; i++) {
        double left = L.timers.v[i].due - now_s();
        if (seconds < 0 || left < seconds) seconds = MAX(left, 0);
    }
    if (seconds < 0) return -1;
    return seconds > 1e6 ? 1000000000 : (int)ceil(seconds * 1000);
}

// seconds < 0: as long as it takes. Returns how far the posted calls have to come for all to be run that were ready
static u64 step(double seconds) {
    if (wake_fd < 0) loop_init();
    for (int i = 0; i < L.hooks.n; i++) L.hooks.v[i].fn(L.hooks.v[i].user);
    int timeout = wait_ms(seconds);

    L.polled.n = L.serials.n = 0;
    vec_push(&L.polled, ((struct pollfd){.fd = wake_fd, .events = POLLIN}));
    vec_push(&L.serials, 0);
    for (int i = 0; i < L.watches.n; i++) {
        vec_push(&L.polled, ((struct pollfd){.fd = L.watches.v[i].fd, .events = (short)L.watches.v[i].events}));
        vec_push(&L.serials, L.watches.v[i].serial);
    }
    int n = poll(L.polled.v, (nfds_t)L.polled.n, timeout), count = L.polled.n;
    if (n < 0 && errno != EINTR) die("poll: %s", strerror(errno));

    // A callback may step the loop itself, which reuses L.polled: read by index, within bounds
    for (int i = 1; n > 0 && i < count && i < L.polled.n; i++) {
        struct pollfd p = L.polled.v[i];
        L.polled.v[i].revents = 0;
        Watch *w = p.revents ? find_watch(p.fd) : NULL;
        if (!w || w->serial != L.serials.v[i]) continue;
        if (p.revents & POLLNVAL) { log_msg("loop: fd %d was closed while watched", p.fd); loop_unwatch(p.fd); continue; }
        w->fn(p.fd, p.revents, w->user);
    }
    run_timers();
    u64 until = posted_until();
    run_posted(until);
    return until;
}
static u64 calls_taken(void) {
    pthread_mutex_lock(&lock);
    u64 n = taken;
    pthread_mutex_unlock(&lock);
    return n;
}
void loop_run(void) {
    u64 until = 0;
    while (!L.quit) until = step(-1);
    while (run_one(until)) {} // the slice in which it ended may have left some
}
void loop_quit(void) { L.quit = true; }
void loop_step(double seconds) {
    u64 until = step(MAX(seconds, 0));
    while (calls_taken() < until) step(0);
}
