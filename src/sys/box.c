// Starting boxes, talking to them, and their end. What they may not do is in box_lock.c.
#include "sys/box.h"
#include "sys/box_i.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <stdatomic.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

// ── The shared memory ───────────────────────────────────────────
// Two lanes, one for each direction: where the messages lie, and the messages themselves. Both ends can write all of it at
// any time, so nothing that counts is read from it twice, and what an end needs to know of its own it remembers itself.
// A byte on the socket says that something is there; when the socket ends, so did the other side.
enum { SLOTS = 256, ALIGN = 64, IN_MB = 256, OUT_MB = 300 };
typedef struct { _Atomic u32 put, took; u32 unused[14]; struct { _Atomic u64 at, n; } m[SLOTS]; } Lane;
#define HEAD (((sizeof(Lane) * 2) + 0xFFFF) & ~(size_t)0xFFFF) // whole pages, also where they have 64 KB
#define IN_SIZE ((size_t)IN_MB << 20)
#define OUT_SIZE ((size_t)OUT_MB << 20)
#define SHARED (HEAD + IN_SIZE + OUT_SIZE) // only addresses: memory it takes where something was written

typedef struct { // the end that writes a lane
    Lane *l;
    u8 *data;
    size_t size, high; // high: how far it was written since the last fresh start
    u32 put;
    struct { size_t at, n; } m[SLOTS];
} Out;
typedef struct { Lane *l; const u8 *data; size_t size; u32 took; } In;
typedef enum { PUT, FULL, LIES } Put;

static Put lane_put(Out *o, const void *head, size_t hn, const void *p, size_t n) {
    size_t all = hn + n, space = (MAX(all, (size_t)1) + ALIGN - 1) & ~(size_t)(ALIGN - 1), at = 0;
    if (n > o->size || all > o->size) return FULL;
    u32 took = atomic_load_explicit(&o->l->took, memory_order_acquire), waits = o->put - took;
    if (waits > SLOTS) return LIES;
    if (waits == SLOTS) return FULL;
    if (!waits) {
        if (o->high > 4 << 20) madvise(o->data, o->high, MADV_REMOVE); // one large message does not keep its memory for ever
        o->high = 0;
    } else {
        size_t oldest = o->m[took % SLOTS].at, last = o->m[(o->put - 1) % SLOTS].at, end = last + o->m[(o->put - 1) % SLOTS].n;
        if (last >= oldest) at = o->size - end >= space ? end : 0;
        else at = end;
        if ((last < oldest || !at) && oldest - at < space) return FULL;
    }
    if (hn) memcpy(o->data + at, head, hn);
    if (n) memcpy(o->data + at + hn, p, n);
    o->high = MAX(o->high, at + space);
    u32 i = o->put % SLOTS;
    o->m[i].at = at, o->m[i].n = space;
    atomic_store_explicit(&o->l->m[i].at, at, memory_order_relaxed);
    atomic_store_explicit(&o->l->m[i].n, all, memory_order_relaxed);
    atomic_store_explicit(&o->l->put, ++o->put, memory_order_release);
    return PUT;
}
static int lane_take(In *in, Buf *out) { // 1, 0 nothing there, -1 the other end lies
    u32 there = atomic_load_explicit(&in->l->put, memory_order_acquire) - in->took;
    if (!there) return 0;
    if (there > SLOTS) return -1;
    u32 i = in->took % SLOTS;
    size_t at = atomic_load_explicit(&in->l->m[i].at, memory_order_relaxed), n = atomic_load_explicit(&in->l->m[i].n, memory_order_relaxed);
    if (at > in->size || n > in->size - at) return -1;
    out->n = 0;
    buf_add(out, in->data + at, n);
    atomic_store_explicit(&in->l->took, ++in->took, memory_order_release);
    return 1;
}
static bool bell(int fd) { return write(fd, "", 1) == 1 || errno == EAGAIN || errno == EINTR; } // full of bells: it will look anyway
static bool hear(int fd) { // takes the bells; false: the other end is gone
    char c[256];
    for (int i = 0; i < 16; i++) { // a flood of them does not keep us here
        ssize_t n = read(fd, c, sizeof c);
        if (n == (ssize_t)sizeof c || (n < 0 && errno == EINTR)) continue;
        return n > 0 || (n < 0 && errno == EAGAIN);
    }
    return true;
}

// ── In the program: one box ─────────────────────────────────────
struct Box {
    Box *next;
    BoxKind kind;
    _Atomic pid_t pid; // 0: not started yet, or it could not be
    int fd, give[2];   // our end; its end of the socket and the memory, until it is started
    u8 *mem;
    Out out;
    In in;
    bool gone, greeted, bells; // bells: some may lie on the socket of messages that were taken already
    double looked, cpu;
    bool unborn, unwanted; // with the lock: the keeper has not started it yet; it need not any more
    double allowed;        // processor seconds it gets as soon as it is there
};
static struct {
    pthread_mutex_t lock;
    pthread_cond_t work; // for the keeper
    Box *ready[BOX_KINDS], *unborn, *dead;
    int n[BOX_KINDS], spare[BOX_KINDS];
    bool running;
    BoxHolds holds;
} pool = {.lock = PTHREAD_MUTEX_INITIALIZER, .work = PTHREAD_COND_INITIALIZER};

static void greet(Box *b, const Buf *hello) { // its first message is ours: what the kernel gave it
    b->greeted = true;
    int got = hello->n == 1 ? hello->p[0] : 0;
    pthread_mutex_lock(&pool.lock);
    pool.holds.known = true;
    pool.holds.calls = got & LOCK_CALLS;
    pool.holds.files = got & (LOCK_CALLS | LOCK_FILES | LOCK_ROOT);
    pool.holds.network = got & (LOCK_CALLS | LOCK_NETWORK);
    pthread_mutex_unlock(&pool.lock);
}
bool box_send_parts(Box *b, const void *head, size_t hn, const void *p, size_t n) {
    if (!b || b->gone) return false;
    if (lane_put(&b->out, head, hn, p, n) != PUT || !bell(b->fd)) b->gone = true;
    return !b->gone;
}
bool box_send(Box *b, const void *p, size_t n) { return box_send_parts(b, NULL, 0, p, n); }

int box_receive(Box *b, Buf *out, double seconds) {
    double now = now_s(), until = now + seconds;
    for (bool last = false;;) {
        int r = b->fd < 0 ? -1 : lane_take(&b->in, out);
        if (r > 0) {
            b->bells = true;
            if (b->greeted) return 1;
            greet(b, out);
            continue;
        }
        if (r < 0) b->gone = true;
        if (b->gone || last) return b->gone ? -1 : 0;
        // Nothing there. The socket is asked only when there is a reason to: bells to take away, time to wait, or a while without a look
        if (b->bells || seconds > 0 || now - b->looked > .05) {
            if (seconds > 0 && now < until) {
                struct pollfd p = {.fd = b->fd, .events = POLLIN};
                poll(&p, 1, ceil_ms(MIN(until - now, 60)));
                now = now_s();
            }
            b->bells = false;
            b->looked = now;
            bool alive = hear(b->fd);
            if (!alive) { // what it said before its end still counts
                if (lane_take(&b->in, out) > 0 && b->greeted) return 1;
                b->gone = true;
                continue;
            }
        }
        last = now >= until;
    }
}
int box_fd(const Box *b) { return b->fd; }
void box_woken(Box *b) { b->looked = 0; }

static double cpu_of(pid_t pid) {
    clockid_t c;
    struct timespec t;
    return clock_getcpuclockid(pid, &c) || clock_gettime(c, &t) ? 0 : (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}
double box_cpu(const Box *b) { return b->pid ? MAX(b->cpu, cpu_of(b->pid)) : 0; }
static void limit(Box *b, double seconds) { // whole seconds are all the kernel knows here
    b->cpu = box_cpu(b);
    prlimit(b->pid, RLIMIT_CPU, &(struct rlimit){(rlim_t)(b->cpu + seconds) + 1, RLIM_INFINITY}, NULL);
}
void box_allow_cpu(Box *b, double seconds) {
    pthread_mutex_lock(&pool.lock);
    if (b->unborn) b->allowed = seconds;
    else if (b->pid) limit(b, seconds);
    pthread_mutex_unlock(&pool.lock);
}

// ── Starting ────────────────────────────────────────────────────
static const char *const passed_on[] = {"LANG", "LC_ALL", "LC_CTYPE", "HOME", "XDG_CACHE_HOME", "XDG_DATA_HOME", "XDG_CONFIG_HOME", "FONTCONFIG_FILE",
                                        "FONTCONFIG_PATH", "TZ", "TZDIR", "FOSTA_LOG", "ASAN_OPTIONS", "UBSAN_OPTIONS"}; // where the fonts are; nothing else
static _Atomic bool none_starts;
bool box_none(void) { return none_starts; }
static bool spawn(BoxKind kind, int sock, int mem, pid_t *pid) {
    char *env[COUNT(passed_on) + 1], name[] = "0";
    int n = 0;
    for (int i = 0; i < COUNT(passed_on); i++) {
        const char *v = getenv(passed_on[i]);
        if (v && asprintf(&env[n], "%s=%s", passed_on[i], v) > 0) n++;
    }
    env[n] = NULL;
    name[0] = (char)('0' + kind);
    posix_spawnattr_t a;
    posix_spawn_file_actions_t f;
    sigset_t none, all;
    sigemptyset(&none);
    sigfillset(&all);
    posix_spawnattr_init(&a);
    posix_spawnattr_setflags(&a, POSIX_SPAWN_SETSID | POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF);
    posix_spawnattr_setsigmask(&a, &none);
    posix_spawnattr_setsigdefault(&a, &all);
    posix_spawn_file_actions_init(&f);
    posix_spawn_file_actions_addopen(&f, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&f, 1, "/dev/null", O_WRONLY, 0);
    if (!SANITIZED && !getenv("FOSTA_LOG")) posix_spawn_file_actions_adddup2(&f, 1, 2); // it has nothing to say to a terminal or a journal
    posix_spawn_file_actions_adddup2(&f, sock, BOX_SOCKET);
    posix_spawn_file_actions_adddup2(&f, mem, BOX_MEMORY);
    posix_spawn_file_actions_addclosefrom_np(&f, BOX_MEMORY + 1);
    int err = posix_spawn(pid, "/proc/self/exe", &f, &a, (char *[]){(char *)"fosta-box", (char *)BOX_WORD, name, NULL}, env);
    posix_spawn_file_actions_destroy(&f);
    posix_spawnattr_destroy(&a);
    while (n) free(env[--n]);
    if (err) log_msg("box: it cannot be started: %s", strerror(err));
    none_starts = err != 0;
    return !err;
}
static int up_high(int fd) { // where the numbers of the box are not in the way
    int h = fcntl(fd, F_DUPFD_CLOEXEC, 16);
    close(fd);
    return h;
}
static void ends(Lane *l, u8 *mem, Out *o, In *i, bool program) {
    u8 *to = mem + HEAD, *back = to + IN_SIZE;
    *o = program ? (Out){.l = &l[0], .data = to, .size = IN_SIZE} : (Out){.l = &l[1], .data = back, .size = OUT_SIZE};
    *i = program ? (In){.l = &l[1], .data = back, .size = OUT_SIZE} : (In){.l = &l[0], .data = to, .size = IN_SIZE};
}
static void given(Box *b) { for (int i = 0; i < 2; i++) { if (b->give[i] >= 0) close(b->give[i]); b->give[i] = -1; } }
static void box_end(Box *b) { // on the keeper's thread
    given(b);
    if (b->pid > 0) { kill(b->pid, SIGKILL); while (waitpid(b->pid, NULL, 0) < 0 && errno == EINTR) {} }
    if (b->fd >= 0) close(b->fd);
    if (b->mem) munmap(b->mem, SHARED);
    free(b);
}
static Box *box_make(BoxKind kind) { // all but the process: what is sent to it lies ready
    Box *b = xcalloc(1, sizeof *b);
    int s[2];
    b->kind = kind;
    b->fd = b->give[0] = b->give[1] = -1;
    b->allowed = 10;
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0, s)) { free(b); none_starts = true; return NULL; }
    b->fd = s[0];
    b->give[0] = up_high(s[1]);
    int m = memfd_create("fosta-box", MFD_CLOEXEC | MFD_ALLOW_SEALING | MFD_NOEXEC_SEAL);
    if (m < 0) m = memfd_create("fosta-box", MFD_CLOEXEC | MFD_ALLOW_SEALING); // before Linux 6.3
    b->give[1] = m = m < 0 ? m : up_high(m);
    // Sealed: a box that made it shorter would let the program fall over its end
    bool ok = b->give[0] >= 0 && m >= 0 && !ftruncate(m, (off_t)SHARED) && !fcntl(m, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_SEAL);
    void *mem = ok ? mmap(NULL, SHARED, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_NORESERVE, m, 0) : MAP_FAILED;
    if (mem == MAP_FAILED) { box_end(b); none_starts = true; return NULL; }
    b->mem = mem;
    madvise(mem, SHARED, MADV_DONTDUMP);
    ends(mem, mem, &b->out, &b->in, true);
    return b;
}
static void bury(Box *b) { b->next = pool.dead; pool.dead = b; } // with the lock
// One thread starts them all and buries them all. A box asks the kernel to end it together with the thread that started it,
// so that has to be one that stays. Nobody waits for it: starting a program takes long on a busy machine
static void *keeper(void *unused) {
    pthread_mutex_lock(&pool.lock);
    for (;;) {
        Box *b = pool.unborn;
        int kind = -1;
        for (int i = 0; !b && i < BOX_KINDS; i++) if (pool.n[i] < pool.spare[i]) { kind = i; break; }
        if (b) {
            pool.unborn = b->next;
            b->next = NULL;
        } else if (kind >= 0) {
            pthread_mutex_unlock(&pool.lock);
            b = box_make((BoxKind)kind);
            pthread_mutex_lock(&pool.lock);
            if (!b) { pool.spare[kind] = 0; continue; } // whoever asks next tries again
            b->unborn = true;
        } else if ((b = pool.dead)) {
            pool.dead = b->next;
            pthread_mutex_unlock(&pool.lock);
            box_end(b);
            pthread_mutex_lock(&pool.lock);
            continue;
        } else {
            pthread_cond_wait(&pool.work, &pool.lock);
            continue;
        }
        pid_t pid = 0;
        if (!b->unwanted) {
            pthread_mutex_unlock(&pool.lock);
            if (!spawn(b->kind, b->give[0], b->give[1], &pid)) pid = 0;
            given(b); // where it could not be started, our end hears that the other one is gone
            pthread_mutex_lock(&pool.lock);
        }
        b->pid = pid;
        b->unborn = false;
        if (pid) limit(b, b->allowed);
        if (b->unwanted) { if (pid) kill(pid, SIGKILL); bury(b); }
        else if (kind >= 0 && !pid) { pool.spare[kind] = 0; bury(b); }
        else if (kind >= 0) {
            Box **at = &pool.ready[kind];
            while (*at) at = &(*at)->next;
            *at = b;
            pool.n[kind]++;
        }
    }
    return unused;
}
static bool keeper_on(void) { // with the lock
    if (pool.running) return true;
    pthread_t t;
    sigset_t all, old;
    sigfillset(&all);
    pthread_sigmask(SIG_SETMASK, &all, &old); // signals are for the others
    pool.running = !pthread_create(&t, NULL, keeper, NULL);
    pthread_sigmask(SIG_SETMASK, &old, NULL);
    if (pool.running) pthread_detach(t);
    return pool.running;
}
bool box_outside(void) {
    pthread_mutex_lock(&pool.lock);
    bool on = keeper_on();
    pthread_mutex_unlock(&pool.lock);
    return on;
}
static const int spares[BOX_KINDS] = {[BOX_LETTER] = 1, [BOX_JOB] = 2, [BOX_TEXT] = 1}; // from the first time on. The others take 10 to 25 ms to begin, but are seldom wanted
void box_warm(void) {
    pthread_mutex_lock(&pool.lock);
    pool.spare[BOX_JOB] = spares[BOX_JOB];
    if (letter_box) pool.spare[BOX_LETTER] = spares[BOX_LETTER];
    if (keeper_on()) pthread_cond_signal(&pool.work);
    pthread_mutex_unlock(&pool.lock);
}
static bool died(const Box *b) {
    siginfo_t s = {0};
    return !waitid(P_PID, (id_t)b->pid, &s, WEXITED | WNOHANG | WNOWAIT) && s.si_pid;
}
Box *box_take(BoxKind kind) {
    pthread_mutex_lock(&pool.lock);
    if (!keeper_on()) { pthread_mutex_unlock(&pool.lock); none_starts = true; return NULL; }
    Box *b;
    while ((b = pool.ready[kind])) {
        pool.ready[kind] = b->next;
        pool.n[kind]--;
        b->next = NULL;
        if (!died(b)) break;
        bury(b); // while it waited: the letter that is put into it would get the blame
    }
    pthread_mutex_unlock(&pool.lock);
    bool fresh = !b;
    if (fresh) b = box_make(kind);
    pthread_mutex_lock(&pool.lock);
    if (b && fresh) {
        Box **at = &pool.unborn;
        while (*at) at = &(*at)->next;
        *at = b;
        b->unborn = true;
    }
    pool.spare[kind] = spares[kind];
    pthread_cond_signal(&pool.work);
    pthread_mutex_unlock(&pool.lock);
    return b;
}
void box_free(Box *b) {
    if (!b) return;
    pthread_mutex_lock(&pool.lock);
    if (b->unborn) b->unwanted = true;
    else {
        if (b->pid) kill(b->pid, SIGKILL); // its number is still its own: only the keeper buries it
        bury(b);
    }
    pthread_cond_signal(&pool.work);
    pthread_mutex_unlock(&pool.lock);
}
__attribute__((weak)) bool self_locked, self_fenced;
BoxHolds box_holds(void) {
    pthread_mutex_lock(&pool.lock);
    BoxHolds h = pool.holds;
    pthread_mutex_unlock(&pool.lock);
    h.self = self_locked;
    h.fenced = self_fenced;
    h.letters = letter_box; h.pictures = box_do_image; h.pdf = pdf_box; h.mime = box_do_mime;
    h.calendars = box_do_ics; h.contacts = vcard_box; h.pasted = box_do_paste;
    return h;
}

// ── Jobs ────────────────────────────────────────────────────────
// The window stands still while the first thread waits for a job. One click can ask for several (Reply: clean the quotation, take its
// words, read it into the editor), and when boxes hang each would run out of its own time. So what was waited for nothing is
// taken off the next ones; a tenth of the time that passes comes back. Jobs that are answered cost nothing, however long they take
static struct { double lost, at; } window; // touched by the first thread alone
static double window_patience(double seconds) {
    double now = now_s();
    window.lost = MAX(window.lost - (now - window.at) / 10, 0), window.at = now;
    return MAX(seconds - window.lost, MIN(seconds, .02));
}
static bool do_it(BoxJob job, const void *p, size_t n, const bool *stop, double work, double seconds, Buf *out, double *cpu) {
    if (cpu) *cpu = 0;
    out->n = 0;
    static const BoxKind in[JOB_KINDS] = {BOX_JOB, BOX_SVG, BOX_TEXT, BOX_DATES, BOX_TEXT, BOX_JOB, BOX_JOB, BOX_JOB, BOX_TEXT, BOX_JOB, BOX_TEXT}; // a table may be written in a set that libc has to read
    Box *b = box_take(in[job]);
    if (!b) return false;
    u32 what = (u32)job;
    bool first = gettid() == getpid();
    box_allow_cpu(b, work);
    if (first) seconds = window_patience(seconds);
    double from = box_cpu(b), start = now_s(), until = start + seconds;
    int r = box_send_parts(b, &what, sizeof what, p, n) ? 0 : -1;
    while (!r && now_s() < until && !(stop && __atomic_load_n(stop, __ATOMIC_RELAXED))) r = box_receive(b, out, stop ? .004 : until - now_s());
    if (first && !r && now_s() >= until) window.lost = MIN(window.lost + now_s() - start, .5);
    if (cpu) *cpu = MAX(0, box_cpu(b) - from);
    box_free(b);
    if (r > 0 && out->n) return true;
    out->n = 0;
    return false;
}
bool box_job(BoxJob job, const void *p, size_t n, const bool *stop, double seconds, Buf *out, double *cpu) { return do_it(job, p, n, stop, seconds, seconds, out, cpu); }
bool box_work(BoxJob job, const void *p, size_t n, double seconds, Buf *out) { return do_it(job, p, n, NULL, seconds, MAX(seconds, BOX_PATIENCE), out, NULL); }

// ── In the box ──────────────────────────────────────────────────
struct BoxEnd { Out out; In in; };
static void wait_a_bit(int ms, short events) {
    struct pollfd p = {.fd = BOX_SOCKET, .events = events};
    poll(&p, 1, ms);
}
bool box_read(BoxEnd *e, Buf *out) {
    for (;;) {
        int r = lane_take(&e->in, out);
        if (r) return r > 0;
        if (!hear(BOX_SOCKET)) return false;
        r = lane_take(&e->in, out);
        if (r) return r > 0;
        wait_a_bit(-1, POLLIN);
    }
}
bool box_write(BoxEnd *e, const void *p, size_t n) {
    if (n > OUT_SIZE) return false;
    for (;;) {
        Put r = lane_put(&e->out, NULL, 0, p, n);
        if (r == PUT) return bell(BOX_SOCKET);
        if (r == LIES || !hear(BOX_SOCKET)) return false;
        wait_a_bit(2, 0);
    }
}
static void do_job(BoxEnd *e) {
    static void (*const jobs[JOB_KINDS])(const u8 *, size_t, Buf *) = {box_do_image, box_do_image, box_do_mime, box_do_ics, NULL, box_do_paste, box_do_html_clean, box_do_html_text, box_do_table, box_do_crl, box_do_outlook};
    Buf in = {0}, out = {0};
    u32 what;
    if (!box_read(e, &in) || in.n < sizeof what) return;
    memcpy(&what, in.p, sizeof what);
    if (what == JOB_VCARD && vcard_box) vcard_box(e, (const u8 *)in.p + sizeof what, in.n - sizeof what);
    else {
        if (what < JOB_KINDS && jobs[what]) jobs[what]((const u8 *)in.p + sizeof what, in.n - sizeof what, &out);
        if (out.n > OUT_SIZE) out.n = 0;
        box_write(e, out.p, out.n);
    }
    box_read(e, &in); // until the program has taken it and ends us
}
// Before main() and before everything else that runs there: read_ahead (ahead.c) starts threads, and with threads there is no new user namespace
__attribute__((constructor(101))) static void box_begins(int argc, char **argv) {
    if (argc != 3 || strcmp(argv[1], BOX_WORD)) return;
    struct stat st;
    int kind = argv[2][0] - '0';
    if (kind < 0 || kind >= BOX_KINDS || fstat(BOX_MEMORY, &st) || (size_t)st.st_size != SHARED) _exit(2); // somebody typed it
    void *mem = mmap(NULL, SHARED, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_NORESERVE, BOX_MEMORY, 0);
    if (mem == MAP_FAILED) _exit(2);
    close(BOX_MEMORY);
    BoxEnd e;
    ends(mem, mem, &e.out, &e.in, false);
    if (kind == BOX_LETTER && font_box_init) font_box_init();
    if ((kind == BOX_PDF || kind == BOX_SVG) && ofont_box_init) ofont_box_init();
    if (kind == BOX_PDF && pdf_box_init) pdf_box_init();
    if ((kind == BOX_TEXT || kind == BOX_DATES) && charset_box_init) charset_box_init();
    if (kind == BOX_DATES && zone_box_init) zone_box_init();
    char got = (char)box_lock();
    if (box_write(&e, &got, 1)) {
        if (kind == BOX_LETTER) { if (letter_box) letter_box(&e); }
        else if (kind == BOX_PDF) { if (pdf_box) pdf_box(&e); }
        else do_job(&e);
    }
    _exit(0);
}
