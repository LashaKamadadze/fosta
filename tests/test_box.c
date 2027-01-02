// uses: base/base.c sys/self.c
// The box, on the real lock-down: what it tries is refused, what it says is not believed, and it leaves nothing behind.
#include "../src/sys/box.c"
#include "../src/sys/box_lock.c"
#include "sys/sys.h"
#include "steady.h"
#include <dirent.h>
#include <iconv.h>
#include <sys/ioctl.h>
#include <netinet/in.h>
#include <sys/ipc.h>
#include <sys/shm.h>
#include <sys/ptrace.h>
#include <sys/uio.h>

static void room(Buf *b, size_t n) { b->p = xrealloc(b->p, n + 1); b->cap = n + 1; b->n = n; b->p[n] = 0; }
static int checks, failed;
#define CHECK(x) do { checks++; if (!(x)) { failed++; printf("%s:%d: %s\n", __FILE__, __LINE__, #x); } } while (0)

// ── What a box tries ────────────────────────────────────────────
static long raw(long nr, long a, long b, long c, long d) { return syscall(nr, a, b, c, d, 0, 0); }
#ifdef __x86_64__
static long old_way(long nr, long a) { // the calls of a 32-bit program, which have other numbers
    long r;
    __asm__ volatile("int $0x80" : "=a"(r) : "a"(nr), "b"(a), "c"(0), "d"(0) : "memory", "r8", "r9", "r10", "r11");
    return r;
}
#endif
#define TRIES(X) \
    X(open, raw(SYS_openat, AT_FDCWD, (long)"/etc/passwd", O_RDONLY, 0)) \
    X(open_here, raw(SYS_openat, AT_FDCWD, (long)".", O_RDONLY, 0)) \
    X(create, raw(SYS_openat, AT_FDCWD, (long)"/tmp/fosta-box-was-here", O_WRONLY | O_CREAT, 0600)) \
    X(stat, raw(SYS_statx, AT_FDCWD, (long)"/etc/passwd", 0, 0xfff)) \
    X(socket, raw(SYS_socket, AF_INET, SOCK_STREAM, 0, 0)) \
    X(unix_socket, raw(SYS_socket, AF_UNIX, SOCK_STREAM, 0, 0)) \
    X(socketpair, raw(SYS_socketpair, AF_UNIX, SOCK_STREAM, 0, (long)scratch)) \
    X(send_files, raw(SYS_sendmsg, BOX_SOCKET, (long)scratch, 0, 0)) \
    X(exec, raw(SYS_execve, (long)"/proc/self/exe", (long)scratch, (long)scratch, 0)) \
    X(fork, raw(SYS_clone, SIGCHLD, 0, 0, 0)) \
    X(thread, raw(SYS_clone3, (long)scratch, 88, 0, 0)) \
    X(kill_parent, raw(SYS_kill, parent, 0, 0, 0)) \
    X(signal_parent, raw(SYS_tgkill, parent, parent, SIGUSR1, 0)) \
    X(debug_parent, raw(SYS_ptrace, PTRACE_ATTACH, parent, 0, 0)) \
    X(read_parent, raw(SYS_process_vm_readv, parent, (long)scratch, 1, (long)scratch)) \
    X(handle_of_parent, raw(SYS_pidfd_open, parent, 0, 0, 0)) \
    X(limits_of_parent, raw(SYS_prlimit64, parent, RLIMIT_CPU, 0, (long)scratch)) \
    X(own_limits, raw(SYS_prlimit64, 0, RLIMIT_CPU, (long)scratch, 0)) \
    X(run_memory, (long)mmap(NULL, 4096, PROT_READ | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0)) \
    X(run_shared_memory, (long)mmap(NULL, 4096, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_SHARED | MAP_ANONYMOUS, -1, 0)) \
    X(run_the_heap, SANITIZED ? -1 : raw(SYS_mprotect, (long)scratch & ~4095, 4096, PROT_READ | PROT_EXEC, 0)) \
    X(memfd, raw(SYS_memfd_create, (long)"x", 0, 0, 0)) \
    X(shared, raw(SYS_shmget, IPC_PRIVATE, 4096, IPC_CREAT | 0600, 0)) \
    X(io_uring, raw(SYS_io_uring_setup, 4, (long)scratch, 0, 0)) \
    X(bpf, raw(SYS_bpf, 0, (long)scratch, 64, 0)) \
    X(userfault, raw(SYS_userfaultfd, 0, 0, 0, 0)) \
    X(perf, raw(SYS_perf_event_open, (long)scratch, 0, -1, -1)) \
    X(key, raw(SYS_keyctl, 0, -3, 0, 0)) \
    X(namespace, raw(SYS_unshare, CLONE_NEWUSER, 0, 0, 0)) \
    X(mount, raw(SYS_mount, (long)"x", (long)"/", (long)"tmpfs", 0)) \
    X(prctl, raw(SYS_prctl, PR_SET_DUMPABLE, 1, 0, 0)) \
    X(seccomp, raw(SYS_seccomp, 1, 0, 0, 0)) \
    X(tty, raw(SYS_ioctl, 0, 0x5412, (long)scratch, 0)) \
    X(another_end, raw(SYS_dup, BOX_SOCKET, 0, 0, 0)) \
    X(x32, raw(SYS_openat | 0x40000000, AT_FDCWD, (long)"/etc/passwd", O_RDONLY, 0))
enum {
#define X(name, what) T_##name,
    TRIES(X)
#undef X
    TRIED, AS_32_BIT, NOTHING, ECHO, SPIN, SLEEP, LATE, MEMORY, DIE, SILENT, LARGE
};
static const char *const names[] = {
#define X(name, what) #name,
    TRIES(X)
#undef X
};
static long scratch[4096];
static int parent; // of the box, told in the request
void box_do_image(const u8 *p, size_t n, Buf *out) {
    int what = p[0];
    if (n >= 5) memcpy(&parent, p + 1, 4);
    long r = -1;
    switch (what) {
#define X(name, call) case T_##name: r = call; break;
    TRIES(X)
#undef X
#ifdef __x86_64__
    case AS_32_BIT: r = old_way(5, (long)"/etc/passwd"); break;
#endif
    case ECHO: buf_add(out, p + 1, n - 1); return;
    case SPIN: for (volatile int i = 0;;) i = i + 1;
    case SLEEP: for (;;) poll(NULL, 0, 1000);
    case LATE: poll(NULL, 0, 300); buf_str(out, "late"); return;
    case MEMORY: for (size_t all = 0;; all += 64 << 20) { char *volatile m = malloc(64 << 20); if (!m) { buf_fmt(out, "%zu", all >> 20); return; } for (int i = 0; i < 64 << 20; i += 4096) m[i] = 1; }
    case DIE: __builtin_trap();
    case SILENT: return;
    case LARGE: room(out, 256 << 20); memset(out->p, 7, out->n); return;
    }
    buf_str(out, what == NOTHING ? "alive" : r == -1 || (r < 0 && r > -4096) ? "refused" : "DONE");
}
static void refused(void) {
    Buf o = {0};
    char ask[5] = {NOTHING};
    int me = (int)getpid();
    memcpy(ask + 1, &me, 4);
    CHECK(box_job(JOB_IMAGE, ask, 5, NULL, 5, &o, NULL) && str_eq(o.p, "alive"));
    BoxHolds h = box_holds();
    CHECK(h.known);
    if (!h.calls) { printf("this kernel has no seccomp: the calls are not tried\n"); buf_free(&o); return; }
    for (int i = 0; i < TRIED + 1; i++) {
        #ifndef __x86_64__
        if (i == TRIED) break;
        #endif
        ask[0] = (char)(i == TRIED ? AS_32_BIT : i);
        Box *b = box_take(BOX_JOB);
        u32 job = JOB_IMAGE;
        CHECK(b && box_send_parts(b, &job, 4, ask, 5));
        int r = b ? box_receive(b, &o, STEADY) : 0;
        siginfo_t how = {0};
        const char *name = i == TRIED ? "as_32_bit" : names[i];
        checks++;
        if (r > 0 && str_eq(o.p, "refused") && SANITIZED) {}
        else if (r == -1 && b && !waitid(P_PID, (id_t)b->pid, &how, WEXITED | WNOWAIT) && how.si_code != CLD_EXITED && how.si_status == SIGSYS) {}
        else { failed++; printf("%s: not refused as it should be (%d %s, signal %d)\n", name, r, r > 0 ? o.p : "", how.si_status); }
        box_free(b);
    }
    CHECK(access("/tmp/fosta-box-was-here", F_OK));
    buf_free(&o);
}

// ── Each layer by itself, without the others ────────────────────
static int in_child(int (*fn)(void)) { // what it returns; -1: it died
    fflush(stdout);
    pid_t p = fork(), got;
    if (!p) { int r = fn(); fflush(stdout); _exit(r); }
    int st = 0;
    if (p < 0) return -1;
    do got = waitpid(p, &st, 0); while (got < 0 && errno == EINTR);
    return got == p && WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}
static int files_seen(void) { // what of the world can be opened
    int n = 0;
    const char *const at[] = {"/etc/passwd", "/proc/self/maps", "/dev/null", "/tmp", "/", "/nix", "/home"};
    for (int i = 0; i < COUNT(at); i++) { int fd = open(at[i], O_RDONLY); if (fd >= 0) { DIR *d = fdopendir(fd); if (!d) n++; else { struct dirent *e; while ((e = readdir(d))) if (e->d_name[0] != '.') { n++; break; } closedir(d); } } }
    return n;
}
static int only_landlock(void) { prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0); return lock_files() ? files_seen() : 77; }
static int only_spaces(void) {
    int got = lock_spaces();
    if (!(got & LOCK_ROOT)) return 77;
    int s = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in to = {.sin_family = AF_INET, .sin_port = htons(9), .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    bool out = !connect(s, (void *)&to, sizeof to) || errno != ENETUNREACH; // not even this computer is there
    struct __user_cap_header_struct h = {.version = _LINUX_CAPABILITY_VERSION_3};
    struct __user_cap_data_struct c[2] = {0};
    syscall(SYS_capget, &h, c);
    return files_seen() + 20 * out + 40 * (c[0].effective || c[0].permitted || c[1].permitted) + 80 * (mkdir("/x", 0700) == 0);
}
// The gate knows what its machines can do, and there nothing may be missing without a word (GATE_BOX). Whoever builds this somewhere else has the kernel that he has: then it is said
static bool strict(void) { return getenv("GATE_BOX") != NULL; }
#define HOLDS_HERE(r, without) do { const int r_ = (r); if (r_ == 77 && !strict()) puts("not tested: " without); else CHECK(r_ == 0); } while (0) // 77: not on this system
static void layers(void) {
    CHECK(files_seen() >= 4);
    int r = in_child(only_landlock);
    HOLDS_HERE(r, "this kernel has no Landlock");
    r = in_child(only_spaces);
    HOLDS_HERE(r, "this system gives no user namespaces");
}

// ── What it has with it ─────────────────────────────────────────
static Buf luggage; // looked at before the lock-down
void font_box_init(void) {
    DIR *d = opendir("/proc/self/fd");
    char at[300], to[300];
    for (struct dirent *e; d && (e = readdir(d));) {
        snprintf(at, sizeof at, "/proc/self/fd/%.200s", e->d_name);
        ssize_t n = readlink(at, to, sizeof to - 1);
        if (n > 0 && atoi(e->d_name) != dirfd(d)) buf_fmt(&luggage, "fd %s %.*s\n", e->d_name, (int)n, to);
    }
    if (d) closedir(d);
    extern char **environ;
    for (char **v = environ; *v; v++) buf_fmt(&luggage, "env %.200s\n", *v);
}
enum { TELL, BACK, GARBAGE, PICTURES };
void letter_box(BoxEnd *e) {
    Buf in = {0};
    while (box_read(e, &in)) {
        if (in.n == 1 && in.p[0] == TELL) box_write(e, luggage.p, luggage.n);
        else if (in.n > 4 && in.p[0] == GARBAGE) { // writes nonsense where the lanes are, as fast as it can
            u32 seed;
            memcpy(&seed, in.p + 1, 4);
            u32 *w = (u32 *)e->in.l;
            for (;;) {
                seed = seed * 1103515245 + 12345;
                u32 where = seed >> 8, what = seed & 1 ? seed : seed & 2 ? 0 : seed & 4 ? ~0u : w[where % (sizeof(Lane) / 4)] + 1;
                w[where % (2 * sizeof(Lane) / 4)] = what;
                if (!(seed >> 8 & 63)) bell(BOX_SOCKET);
            }
        } else if (!box_write(e, in.p, in.n)) return;
    }
}
static void luggage_is_light(void) {
    int stray = open("/etc/passwd", O_RDONLY); // without O_CLOEXEC, as a careless library would
    Box *b = box_take(BOX_LETTER);
    Buf o = {0};
    CHECK(b && box_send(b, &(char){TELL}, 1) && box_receive(b, &o, STEADY) == 1);
    CHECK(o.n && !strstr(o.p, "FOSTA_SECRET") && strstr(o.p, "LANG=ka_GE.UTF-8") && !strstr(o.p, "PATH="));
    int fds = 0;
    for (const char *p = o.p; p && (p = strstr(p, "fd ")); p++) if (p == o.p || p[-1] == '\n') fds++;
    CHECK(fds == 4 && strstr(o.p, "fd 3 socket:") && !strstr(o.p, "passwd") && !strstr(o.p, "memfd"));
    if (failed) printf("%s", o.p ? o.p : "");
    close(stray);
    box_free(b);
    buf_free(&o);
}

// ── Messages ────────────────────────────────────────────────────
static u32 seed = 1;
static u32 rnd(u32 n) { seed = seed * 1664525 + 1013904223; return (seed >> 7) % n; }
static void fill(Buf *b, u32 n, u32 k) { room(b, n); for (u32 i = 0; i < n; i++) b->p[i] = (char)(k * 31 + i * 7 + (i >> 9)); if (n) b->p[0] = BACK; }
static void messages(void) {
    Box *b = box_take(BOX_LETTER);
    Buf in = {0}, want = {0}, out = {0};
    u32 sizes[4000], sent = 0, got = 0;
    bool same = true;
    for (int i = 0; i < COUNT(sizes); i++) sizes[i] = 2 + (rnd(50) ? rnd(3000) : rnd(400) ? rnd(300000) : 5000000);
    double late = now_s() + 2 * STEADY;
    while (b && got < COUNT(sizes) && now_s() < late) { // as many under way as there is room for
        while (sent < COUNT(sizes) && sent - got < 200) { fill(&in, sizes[sent], sent); if (!box_send(b, in.p, in.n)) { CHECK(!"sent"); break; } sent++; }
        int r = box_receive(b, &out, rnd(2) ? 0 : .5);
        if (r < 0) { CHECK(!"alive"); break; }
        if (r) { fill(&want, sizes[got], got); same &= out.n == want.n && !memcmp(out.p, want.p, out.n); got++; }
    }
    CHECK(got == COUNT(sizes) && same);
    CHECK(box_send(b, "", 0) && box_receive(b, &out, STEADY) == 1 && out.n == 0);
    CHECK(box_receive(b, &out, 0) == 0 && box_receive(b, &out, .02) == 0);
    fill(&in, 32 << 20, 3);
    double t = now_s();
    CHECK(box_send(b, in.p, in.n) && box_receive(b, &out, STEADY) == 1 && out.n == in.n && !memcmp(out.p, in.p, in.n));
    printf("32 MB there and back: %.1f ms\n", (now_s() - t) * 1e3);
    double worst = 0, all = 0;
    for (int i = 0; i < 2000; i++) { t = now_s(); in.n = 64; if (!box_send(b, in.p, in.n) || box_receive(b, &out, STEADY) != 1) { CHECK(!"answers"); break; } t = now_s() - t; worst = MAX(worst, t); all += t; }
    printf("64 bytes there and back: %.0f us in the middle, %.0f us at most\n", all / 2000 * 1e6, worst * 1e6);
    CHECK(!box_send(b, in.p, (size_t)257 << 20)); // larger than there can ever be room for
    CHECK(box_receive(b, &out, 0) == -1);
    box_free(b);
    // One that does not read
    b = box_take(BOX_JOB);
    char ask = SLEEP;
    u32 job = JOB_IMAGE;
    CHECK(b && box_send_parts(b, &job, 4, &ask, 1));
    int n = 0;
    t = calm_s();
    while (n < 1000 && box_send(b, "x", 1)) n++;
    CHECK(n > 200 && n < 1000 && calm_s() - t < 5);
    box_free(b);
    buf_free(&in); buf_free(&out); buf_free(&want);
}
static void lies(void) { // whatever stands in the shared memory: no crash, no endless loop
    double t = calm_s();
    Buf out = {0};
    int gone = 0;
    for (u32 k = 1; k <= 60; k++) {
        Box *b = box_take(BOX_LETTER);
        char ask[5] = {GARBAGE};
        memcpy(ask + 1, &k, 4);
        if (!b || !box_send(b, ask, 5)) { CHECK(!"starts"); box_free(b); continue; }
        for (double until = now_s() + .05; now_s() < until;) {
            int r = box_receive(b, &out, k % 2 ? 0 : .001);
            if (r < 0 || !box_send(b, "abc", 3)) { gone++; break; }
        }
        box_free(b);
    }
    CHECK(calm_s() - t < 30);
    printf("%d of 60 boxes that lied were found out\n", gone);
    buf_free(&out);
}

// ── Its end ─────────────────────────────────────────────────────
static bool job(int what, double seconds, const bool *stop, Buf *out, double *cpu) { return box_job(JOB_IMAGE, &(char){(char)what}, 1, stop, seconds, out, cpu); }
static void *stops(void *flag) { usleep(60000); __atomic_store_n((bool *)flag, true, __ATOMIC_RELAXED); return NULL; }
static pid_t born(Box *b) { CHECK(HAPPENS(b->pid)); return b->pid; } // the keeper has started it
static void ends_well(void) {
    // On a busy machine all this may take longer than it was given, but whoever waits sleeps meanwhile and does not go on waiting
    Buf o = {0};
    double t = 0, cpu = 0;
    for (int i = 0; i < 50 && !cpu; i++) { t = calm_s(); CHECK(!job(SPIN, .3, NULL, &o, &cpu) && calm_s() - t < 3); } // until one of them had a processor at all
    CHECK(cpu > 0);
    window.lost = 0;
    t = calm_s();
    CHECK(!job(SLEEP, 1, NULL, &o, &cpu) && calm_s() - t < 3 && cpu < .5); // its beginning counts too, if none was ready
    bool flag = false;
    pthread_t th;
    pthread_create(&th, NULL, stops, &flag);
    t = now_s();
    CHECK(!job(SPIN, 4 * STEADY, &flag, &o, NULL) && now_s() - t < STEADY); // the flag it was, and not the time
    pthread_join(th, NULL);
    CHECK(!job(DIE, STEADY, NULL, &o, NULL) && !job(SILENT, STEADY, NULL, &o, NULL));
    if (!SANITIZED) { CHECK(job(MEMORY, STEADY, NULL, &o, NULL) && atoi(o.p) >= 1000 && atoi(o.p) <= 1536); } // malloc says no, before the machine does
    CHECK(job(LARGE, STEADY, NULL, &o, NULL) && o.n == 256 << 20 && o.p[o.n - 1] == 7);
    buf_free(&o);
    // The kernel ends it when its processor time is up, whether we look or not
    Box *b = box_take(BOX_JOB);
    u32 what = JOB_IMAGE;
    box_allow_cpu(b, 1);
    CHECK(box_send_parts(b, &what, 4, &(char){SPIN}, 1));
    CHECK(box_receive(b, &o, 4 * STEADY) == -1 && box_cpu(b) < 4);
    box_free(b);
    // Stopped, slow, and given up
    b = box_take(BOX_JOB);
    CHECK(b && box_receive(b, &o, 0) == 0);
    kill(born(b), SIGSTOP);
    t = calm_s();
    CHECK(box_send_parts(b, &what, 4, (char[]){ECHO, 'a'}, 2) && box_receive(b, &o, .1) == 0 && calm_s() - t < 2);
    kill(b->pid, SIGCONT);
    CHECK(box_receive(b, &o, STEADY) == 1 && o.n == 1 && *o.p == 'a'); // slow is not lost
    kill(b->pid, SIGSTOP);
    box_free(b); // ends a stopped one too: children() at the end
    b = box_take(BOX_JOB);
    kill(born(b), SIGSTOP); // or it might have answered before we look
    CHECK(box_send_parts(b, &what, 4, &(char){LATE}, 1) && box_receive(b, &o, .1) == 0);
    kill(b->pid, SIGCONT);
    struct pollfd p = {.fd = box_fd(b), .events = POLLIN};
    while (box_receive(b, &o, 0) == 0 && poll(&p, 1, STEADY * 1000) > 0) {} // as the loop does
    CHECK(str_eq(o.p, "late"));
    box_free(b);
    bool early = true; // the answer was there before we were let on: once more
    for (int i = 0; i < 50 && early; i++) { t = calm_s(); early = job(LATE, .1, NULL, &o, NULL); CHECK(calm_s() - t < 2); }
    CHECK(!early);
    usleep(300000); // its answer would come now
    CHECK(job(NOTHING, STEADY, NULL, &o, NULL) && str_eq(o.p, "alive"));
    double most = 0;
    for (int i = 0; i < 100; i++) { t = now_s(); b = box_take(BOX_JOB); most = MAX(most, now_s() - t); box_free(b); }
    printf("taking one of a hundred at once: %.2f ms at most\n", most * 1e3);
    // Killed at any moment, by whomever
    int answers = 0, gone = 0;
    for (int i = 0; i < 150; i++) {
        b = box_take(BOX_JOB);
        if (!b) { CHECK(!"starts"); break; }
        box_send_parts(b, &what, 4, (char[]){ECHO, 'a', 'b'}, 3);
        usleep(rnd(300));
        if (b->pid) kill(b->pid, SIGKILL); else box_allow_cpu(b, 0);
        int r = box_receive(b, &o, STEADY);
        if (r > 0) answers++; else gone += r < 0;
        box_free(b);
    }
    CHECK(answers + gone == 150);
    buf_free(&o);
}
static int leaves_a_box(void) { // the program is killed while its box is busy
    Box *b = box_take(BOX_JOB);
    u32 what = JOB_IMAGE;
    if (!b || !box_send_parts(b, &what, 4, &(char){SPIN}, 1)) return 0;
    double from = box_cpu(b);
    if (!HAPPENS(b->pid && box_cpu(b) > from + .1)) return 0; // at its work, and locked
    FILE *f = fopen(getenv("BOX_TEST_FILE"), "w");
    fprintf(f, "%d", (int)b->pid);
    fclose(f);
    kill(getpid(), SIGKILL);
    return 0;
}
static void alone(void) {
    char path[] = "/tmp/fosta-box-test-XXXXXX";
    close(mkstemp(path));
    setenv("BOX_TEST_FILE", path, 1);
    fflush(stdout);
    pid_t p = fork();
    if (!p) { execl("/proc/self/exe", "test_box", "leave", NULL); _exit(9); }
    waitpid(p, NULL, 0);
    Buf b = {0};
    int pid = read_file(path, &b) && b.n ? atoi(b.p) : 0;
    CHECK(pid > 0);
    CHECK(pid && HAPPENS(kill(pid, 0) && errno == ESRCH));
    unlink(path);
    buf_free(&b);
}
static void *many(void *bad) {
    Buf o = {0};
    for (int i = 0; i < 60; i++) {
        char ask[8] = {ECHO, (char)('a' + i % 26), 'z', 0};
        if (!box_job(JOB_IMAGE, ask, 4, NULL, STEADY, &o, NULL) || !str_eq(o.p, ask + 1)) ++*(_Atomic int *)bad;
    }
    buf_free(&o);
    return NULL;
}
static int cannot_start(void) { // no process can be made: whoever asks hears it, and nobody waits for ever
    prctl(PR_SET_DUMPABLE, 1);
    if (setrlimit(RLIMIT_NPROC, &(struct rlimit){0, 0})) return 1;
    Buf o = {0};
    double t = calm_s();
    bool ok = box_job(JOB_IMAGE, "x", 1, NULL, 5, &o, NULL);
    if (ok || calm_s() - t > 4) return ok ? 2 : 3;
    return box_none() ? 0 : 4;
}
static void started(void *user) { // a program, as sys_spawn starts one: what does it say about itself?
    char *const argv[] = {(char *)"grep", (char *)"-E", (char *)"^(NoNewPrivs|Seccomp):", (char *)"/proc/self/status", NULL};
    posix_spawn_file_actions_t f;
    posix_spawn_file_actions_init(&f);
    posix_spawn_file_actions_adddup2(&f, *(int *)user, 1);
    extern char **environ;
    pid_t p;
    if (!posix_spawnp(&p, "grep", &f, NULL, argv, environ)) waitpid(p, NULL, 0);
    posix_spawn_file_actions_destroy(&f);
}
// A disk that hangs: whoever makes a file certain waits as long as this stands, and no longer than the test has patience
static _Atomic int hangs, waiting;
static void hang(void) { waiting++; for (double end = now_s() + 4; hangs && now_s() < end;) usleep(1000); waiting--; }
int fsync(int fd) { char at[64], to[200] = ""; snprintf(at, sizeof at, "/proc/self/fd/%d", fd); if (readlink(at, to, sizeof to - 1) > 0 && strstr(to, "/slow")) hang(); return (int)syscall(SYS_fsync, fd); }
static void hangs_outside(void *unused) { (void)unused; hang(); }
static void nothing_outside(void *did) { *(bool *)did = true; }
static void *is_outside(void *unused) { sys_outside(hangs_outside, NULL); return unused; }
static void *writes_slowly(void *path) { return write_chosen(path, "x", 1, 0600) ? path : NULL; }
static void *writes_quickly(void *path) { double from = now_s(); return write_chosen(path, "x", 1, 0600) && now_s() - from < 2 ? path : NULL; }
static bool at_it(void) { for (double end = now_s() + 4; !waiting && now_s() < end;) usleep(1000); return waiting; }
static void *nothing(void *flag) { *(bool *)flag = syscall(SYS_bpf, 0, NULL, 0) < 0 && errno == EPERM; return NULL; }
static int locks_itself(void) { // the second layer, in a process of its own: it cannot be taken off again
    prctl(PR_SET_DUMPABLE, 1);
    int p[2];
    char before[200] = "", said[200] = ""; // whoever builds a package may already stand behind a lock that is not ours
    if (pipe(p)) return 1;
    started(&p[1]);
    if (read(p[0], before, sizeof before - 1) <= 0) return 1;
    self_lock();
    if (!self_locked) return 77;
    int bad = 0;
    #define NOT(call) do { errno = 0; long r = (long)(call); if (r != -1 || (errno != EPERM && errno != ENOSYS)) { bad++; printf("the program itself: %s: %ld, %s\n", #call, r, strerror(errno)); } } while (0)
    NOT(syscall(SYS_bpf, 0, scratch, 64)); NOT(syscall(SYS_io_uring_setup, 4, scratch)); NOT(syscall(SYS_perf_event_open, scratch, 0, -1, -1, 0)); NOT(syscall(SYS_userfaultfd, 1));
    NOT(syscall(SYS_keyctl, 0, -3, 0)); NOT(unshare(CLONE_NEWUSER)); NOT(unshare(CLONE_NEWNS)); NOT(mount("x", "/tmp", "tmpfs", 0, NULL)); NOT(syscall(SYS_process_vm_readv, getppid(), scratch, 1, scratch, 1, 0));
    NOT(syscall(SYS_clone, CLONE_NEWUSER | SIGCHLD, 0, 0, 0, 0)); NOT(syscall(SYS_clone3, scratch, 88)); NOT(syscall(SYS_pidfd_getfd, 0, 0, 0)); NOT(syscall(SYS_kexec_load, 0, 0, 0, 0)); NOT(syscall(SYS_personality, 0));
    NOT(execl("/bin/sh", "sh", "-c", "exit 0", (char *)NULL)); NOT(syscall(SYS_execveat, AT_FDCWD, "/bin/sh", NULL, NULL, 0));
    NOT(mmap(NULL, 4096, PROT_READ | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0)); NOT(mprotect((void *)((uintptr_t)scratch & ~4095ul), 4096, PROT_READ | PROT_EXEC)); NOT(ioctl(0, TIOCSTI, "x"));
    if (!SANITIZED) NOT(ptrace(PTRACE_ATTACH, getppid(), 0, 0));
#ifdef __x86_64__
    NOT(syscall(SYS_openat | 0x40000000, AT_FDCWD, "/etc/passwd", O_RDONLY));
    if (old_way(5, (long)"/etc/passwd") != -ENOSYS) bad++, puts("the program itself: 32-bit calls");
#endif
    // All that it does need goes on: threads, code from files, boxes with every layer of theirs, other programs without any of ours
    pthread_t t;
    bool held = false;
    if (pthread_create(&t, NULL, nothing, &held) || pthread_join(t, NULL) || !held) bad++, puts("the program itself: a new thread is not locked");
    iconv_t c = iconv_open("UTF-8", "EUC-KR"); // a file of the C library that is loaded as code
    if (c == (iconv_t)-1) bad++, puts("the program itself: iconv"); else iconv_close(c);
    Buf o = {0};
    BoxHolds h;
    if (!box_job(JOB_IMAGE, (char[]){NOTHING}, 1, NULL, STEADY, &o, NULL) || !str_eq(o.p, "alive")) bad++, puts("the program itself: no box");
    if (!(h = box_holds()).self || h.calls != 1 || h.files != 1 || h.network != 1) bad++, puts("the program itself: its boxes are not as before");
    // Another thread is at something outside that hangs: the window does not stand behind it, a link that is clicked opens
    bool did = false;
    hangs = 1;
    if (pthread_create(&t, NULL, is_outside, NULL)) bad++; else {
        const bool is = at_it();
        const double from = now_s();
        sys_outside(nothing_outside, &did);
        if (!is || !did || now_s() - from > 2) bad++, printf("the program itself: the window waits %.1f s for what hangs outside\n", now_s() - from);
        hangs = 0; pthread_join(t, NULL);
    }
    sys_outside(started, &p[1]);
    if (read(p[0], said, sizeof said - 1) <= 0 || !str_eq(said, before)) bad++, printf("the program itself: what it starts is locked: %s\n", said);
    return MIN(bad, 70);
}
static void shell(void *user) { if (system(user)) puts("cannot tidy up"); }
static void *writes(void *path) { return write_file(path, "x", 1, 0600) ? path : NULL; }
static bool there(const char *path) { return !access(path, F_OK); }
// Whether a file may go from one folder to another behind a fence that allows just that, everywhere in own. A layer that somebody else has put around us may
// forbid it without a word about files: Nix keeps the sockets of a build apart with one, and up to Linux 7.3 nothing moves in there as soon as any fence is added.
// Nothing of ours needs it: what is replaced or set aside stays in its folder. The layer is this thread's alone
static void *moves_in_a_fence(void *own) {
    char a[128], b[128];
    const u64 refer = 1 << 13;
    struct { u64 rights; i32 fd; } __attribute__((packed)) r = {refer, open(own, O_PATH | O_CLOEXEC)};
    const int rules = (int)syscall(SYS_landlock_create_ruleset, &refer, sizeof refer, 0);
    if (rules >= 0 && (syscall(SYS_landlock_add_rule, rules, 1, &r, 0) || prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) || syscall(SYS_landlock_restrict_self, rules, 0))) return "no fence to compare with";
    if (rules >= 0) close(rules);
    close(r.fd);
    snprintf(a, sizeof a, "%s/one", (char *)own), snprintf(b, sizeof b, "%s/first", (char *)own);
    if (mkdir(b, 0700) || !write_file(a, "x", 1, 0600)) return "cannot write";
    snprintf(b, sizeof b, "%s/first/one", (char *)own);
    return !rename(a, b) ? NULL : errno == EXDEV ? "EXDEV" : "not even the reason is right";
}
static int writes_at_home(void) { // the fence: the program's own folders, and elsewhere only what the person has chosen
    char d[64] = "/tmp/fosta-fence-XXXXXX", own[100], other[100], a[128], b[128], c[128];
    if (!mkdtemp(d)) return 1;
    snprintf(own, sizeof own, "%s/own", d), snprintf(other, sizeof other, "%s/other", d);
    mkdir(own, 0700), mkdir(other, 0700);
    int bad = 0;
    #define AT(to, dir, name) (snprintf(to, sizeof to, "%s/%s", dir, name), to)
    #define CAN(call) do { errno = 0; if (!(call)) bad++, printf("behind the fence: %s: %s\n", #call, strerror(errno)); } while (0)
    #define CANNOT(call) do { errno = 0; if (!(call) || (errno != EACCES && errno != EXDEV)) bad++, printf("behind the fence, and yet: %s: %s\n", #call, strerror(errno)); } while (0)
    write_file(AT(a, other, "theirs"), "theirs", 6, 0600);
    CAN(!symlink(other, AT(a, own, "way-out")));
    write_file(AT(a, own, "mine"), "mine", 4, 0600);
    pthread_t t;
    void *said = "no thread";
    if (!pthread_create(&t, NULL, moves_in_a_fence, own)) pthread_join(t, &said);
    const bool moves = !said;
    if (said && !str_eq(said, "EXDEV")) bad++, printf("behind the fence, before there is one: %s\n", (char *)said);
    puts(moves ? "around us: nothing that forbids a move from one folder to another, so ours may not either" : "around us: somebody else's layer that lets nothing move from one folder to another");
    if (!moves && strict()) bad++, puts("where the gate runs there is no such layer");
    self_lock();
    self_fence((const char *const[]){own, "/nowhere/at/all"}, 2);
    if (self_locked) CAN(!self_fenced && write_file(AT(a, other, "before"), "x", 1, 0600)); // a folder that is missing: no fence
    self_fence((const char *const[]){own}, 1);
    if (!self_fenced) return bad ? MIN(bad, 70) : 77; // what was wrong until here is not forgotten
    CAN(write_file(AT(a, own, "new"), "x", 1, 0600));
    CAN(!mkdir(AT(b, own, "sub"), 0700));
    if (moves) CAN(!rename(a, AT(b, own, "sub/moved")) && !there(a) && !unlink(b));
    // EXDEV is said only where every other right is there, for both folders: a right that is missing in our own fence would be EACCES. And nothing is lost
    else CAN(rename(a, AT(b, own, "sub/moved")) && errno == EXDEV && !there(b) && !unlink(a));
    CAN(!rmdir(AT(b, own, "sub")));
    CAN(!rename(AT(a, own, "mine"), AT(b, own, "aside")) && !link(b, a) && !unlink(b)); // in one folder, whoever is around us: so the program replaces and sets aside
    CAN(!truncate(AT(a, own, "mine"), 2));
    int fd = open("/dev/null", O_WRONLY);
    CAN(fd >= 0 && !close(fd));
    Buf in = {0};
    CAN(read_file(AT(a, other, "theirs"), &in) && in.n == 6); // reading stays
    CANNOT(!write_file(AT(a, other, "new"), "x", 1, 0600));
    CANNOT(!write_file(AT(a, own, "way-out/new"), "x", 1, 0600));
    CANNOT(!write_file(AT(a, own, "../other/new"), "x", 1, 0600));
    CANNOT(open(AT(a, other, "theirs"), O_WRONLY) < 0);
    CANNOT(open(AT(a, other, "theirs"), O_WRONLY | O_APPEND) < 0);
    CANNOT(unlink(AT(a, other, "theirs")));
    CANNOT(mkdir(AT(a, other, "sub"), 0700));
    CANNOT(symlink("x", AT(a, other, "link")));
    CANNOT(rename(AT(a, own, "mine"), AT(b, other, "mine")));
    CANNOT(rename(AT(a, other, "theirs"), AT(b, own, "theirs")));
    CANNOT(link(AT(a, other, "theirs"), AT(b, own, "theirs")));
    CANNOT(!make_dirs(AT(a, other, "deep")));
    CANNOT(!fopen(AT(a, other, "theirs"), "w"));
    in.n = 0;
    CAN(read_file(AT(a, other, "theirs"), &in) && in.n == 6 && !there(AT(b, other, "new")));
    // What the person has chosen, with the reason if it fails
    CAN(make_dirs_chosen(AT(a, other, "deep/er")) && write_chosen(AT(b, other, "deep/er/file"), "chosen", 6, 0600) && there(b));
    FILE *f = open_chosen(AT(c, other, "stream"), "w");
    CAN(f && fputs("chosen", f) >= 0 && !fclose(f) && there(c));
    CAN(!write_chosen("/proc/not/there", "x", 1, 0600) && errno == ENOENT);
    CAN(!open_chosen("/proc/not/there", "w") && errno == ENOENT);
    // A stick that hangs while a file is made certain on it: who else writes where the person has chosen does not wait for that. Of a file that could not be written nothing stays
    pthread_t slow;
    hangs = 1;
    (void)AT(b, other, "slow"), (void)AT(c, other, "quick");
    void *wrote = NULL, *quick = NULL;
    if (pthread_create(&slow, NULL, writes_slowly, b)) bad++; else {
        CAN(at_it() && !pthread_create(&t, NULL, writes_quickly, c) && !pthread_join(t, &quick) && quick == c && there(c) && !there(b));
        hangs = 0; pthread_join(slow, &wrote);
        CAN(wrote == b && there(b));
    }
    CAN(mkdir(AT(b, other, "deep/er/folder"), 0700) && errno == EACCES && make_dirs_chosen(b) && !write_chosen(b, "x", 1, 0600) && errno == EISDIR && !there(AT(c, other, "deep/er/folder.new")));
    int left = 0;
    DIR *in_it = opendir(AT(c, other, "deep/er"));
    for (struct dirent *e; in_it && (e = readdir(in_it));) left += strstr(e->d_name, ".new") != NULL;
    if (in_it) closedir(in_it);
    CAN(in_it && !left);
    CAN(!file_sure(AT(b, other, "quick"), NULL, 0, 0) && !there(b) && !file_sure(AT(b, own, "here"), "x", 1, 0600) && there(b) && !file_sure(b, NULL, 0, 0) && !there(b));
    said = NULL; // and every thread that starts later has the same fence
    (void)AT(a, other, "from-a-thread");
    if (pthread_create(&t, NULL, writes, a) || pthread_join(t, &said) || said || there(a)) bad++, puts("behind the fence: a thread is not");
    buf_free(&in);
    char all[100];
    snprintf(all, sizeof all, "rm -r %s", d);
    sys_outside(shell, all);
    CAN(!there(d));
    return MIN(bad, 70);
}
static void side_by_side(void) {
    pthread_t t[8];
    _Atomic int bad = 0;
    double from = now_s();
    for (int i = 0; i < 8; i++) pthread_create(&t[i], NULL, many, &bad);
    for (int i = 0; i < 8; i++) pthread_join(t[i], NULL);
    CHECK(!bad);
    printf("480 jobs on 8 threads: %.2f ms each\n", (now_s() - from) / 480 * 1e3);
}
static void *sleeps(void *took) {
    Buf o = {0};
    double from = now_s();
    job(SLEEP, .3, NULL, &o, NULL);
    *(double *)took = now_s() - from;
    buf_free(&o);
    return NULL;
}
static void one_patience(void) { // for all that one click asks for, when nothing answers
    Buf o = {0};
    pthread_t t;
    window.lost = 0; // of the ones before
    double from = now_s(), calm = calm_s(), other = 0;
    CHECK(!job(SLEEP, .25, NULL, &o, NULL));
    for (int i = 0; i < 3; i++) CHECK(!job(SLEEP, .25, NULL, &o, NULL));
    double all = now_s() - from;
    calm = calm_s() - calm;
    CHECK(all >= .25 && calm < .7);
    CHECK(!box_none()); // these hang, but they were started
    CHECK(job(NOTHING, STEADY, NULL, &o, NULL) && str_eq(o.p, "alive")); // whoever may take longer still can
    if (!pthread_create(&t, NULL, sleeps, &other)) pthread_join(t, NULL);
    CHECK(other >= .3); // other threads hold nobody
    printf("four jobs that hang: %.0f ms\n", all * 1e3);
    buf_free(&o);
}
static int count(const char *dir) { int n = 0; DIR *d = opendir(dir); while (d && readdir(d)) n++; if (d) closedir(d); return n; }
static int children(void) { char at[64]; Buf b = {0}; int n = 0; DIR *d = opendir("/proc/self/task"); for (struct dirent *e; d && (e = readdir(d));) { snprintf(at, sizeof at, "/proc/self/task/%.20s/children", e->d_name); if (read_file(at, &b)) for (size_t i = 0; i < b.n; i++) n += b.p[i] == ' '; } if (d) closedir(d); buf_free(&b); return n; }

int main(int argc, char **argv) {
    if (argc > 1 && str_eq(argv[1], "leave")) return leaves_a_box();
    signal(SIGPIPE, SIG_IGN);
    setenv("FOSTA_SECRET", "hidden", 1);
    setenv("LANG", "ka_GE.UTF-8", 1);
    CHECK(!box_holds().known);
    layers(); // before there are threads
    int own = in_child(locks_itself);
    HOLDS_HERE(own, "this kernel does not lock the program itself");
    int fence = in_child(writes_at_home);
    if (SANITIZED) CHECK(fence == 77); // it goes without (self_fence)
    else HOLDS_HERE(fence, "this kernel puts no fence around what the program writes");
    if (getuid()) CHECK(in_child(cannot_start) == 0);
    box_warm();
    refused();
    luggage_is_light();
    int fds = count("/proc/self/fd");
    messages();
    lies();
    ends_well();
    alone();
    side_by_side();
    one_patience();
    BoxHolds h = box_holds();
    CHECK(h.letters && h.pictures && !h.pdf && !h.mime);
    printf("files %d, network %d, calls %d\n", h.files, h.network, h.calls);
    CHECK(HAPPENS(children() <= 3)); // only those that wait ready
    CHECK(HAPPENS(count("/proc/self/fd") <= fds + 3));
    printf("%d checks, %d failed\n", checks, failed);
    return failed != 0;
}
