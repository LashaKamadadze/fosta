// Descriptors, and all else that libc is asked for: chance, process numbers, memory of files
#include "sim.h"
#include "real.h"

static Fd fds[FDS];
Fd *fd_of(int fd) {
    if (fd >= FD_FIRST && fd < FD_FIRST + FDS && fds[fd - FD_FIRST].kind) return &fds[fd - FD_FIRST];
    errno = EBADF;
    return NULL;
}
int fd_new(FdKind kind) {
    for (int i = 0; i < FDS; i++) if (!fds[i].kind) { fds[i] = (Fd){.kind = kind}; return i + FD_FIRST; }
    errno = EMFILE;
    return -1;
}
static bool may(const Fd *f, bool write) { // as it was opened
    if (f->kind != FD_FILE || (f->flags & O_ACCMODE) == O_RDWR || (f->flags & O_ACCMODE) == (write ? O_WRONLY : O_RDONLY)) return true;
    errno = EBADF;
    return false;
}
static ssize_t again(Fd *f) { (void)f; errno = EAGAIN; return -1; }
static ssize_t from_count(Fd *f, void *p, size_t n) { // an eventfd, or a timer
    if (f->kind == FD_TIMER) {
        if (!f->due || f->due > W->now) return again(f);
        f->count = 1;
        if (f->every) while (f->due <= W->now) f->due += f->every; else f->due = 0;
    }
    if (n < 8) { errno = EINVAL; return -1; }
    if (!f->count) return again(f);
    memcpy(p, &f->count, 8);
    f->count = 0;
    return 8;
}
static Bytes pipes[FDS];
ssize_t __wrap_read(int fd, void *p, size_t n) {
    if (!sim_on) return __real_read(fd, p, n);
    turn();
    Fd *f = fd_of(fd);
    if (!f || !may(f, false)) return -1;
    switch (f->kind) {
    case FD_FILE: { ssize_t r = disk_pread(f, p, n, f->at); if (r > 0) f->at += r; return r; }
    case FD_WIRE: return sock_recv(f, p, n, 0);
    case FD_EVENT: case FD_TIMER: return from_count(f, p, n);
    case FD_PIPE_R: {
        Bytes *b = &pipes[fd - FD_FIRST];
        if (!b->n) return again(f);
        n = MIN(n, b->n);
        memcpy(p, b->p, n);
        memmove(b->p, b->p + n, b->n -= n);
        return (ssize_t)n;
    }
    default: return again(f);
    }
}
ssize_t __wrap_write(int fd, const void *p, size_t n) {
    if (!sim_on) return __real_write(fd, p, n);
    turn();
    Fd *f = fd_of(fd);
    if (!f || !may(f, true)) return -1;
    switch (f->kind) {
    case FD_FILE: {
        struct stat st;
        if (f->flags & O_APPEND) disk_stat(f->ino, &st), f->at = st.st_size;
        ssize_t r = disk_pwrite(f, p, n, f->at);
        if (r > 0) f->at += r;
        return r;
    }
    case FD_WIRE: return sock_send(f, p, n);
    case FD_EVENT: { u64 v; memcpy(&v, p, 8); f->count += v; polls_look(); return 8; }
    case FD_PIPE_W: bytes_add(&pipes[f->peer - FD_FIRST], p, n); polls_look(); return (ssize_t)n;
    default: errno = EBADF; return -1;
    }
}
ssize_t __wrap_pread(int fd, void *p, size_t n, off_t at) {
    if (!sim_on) return __real_pread(fd, p, n, at);
    turn();
    Fd *f = fd_of(fd);
    if (!f || f->kind != FD_FILE || !may(f, false)) { errno = EBADF; return -1; }
    return disk_pread(f, p, n, at);
}
ssize_t __wrap_pwrite(int fd, const void *p, size_t n, off_t at) {
    if (!sim_on) return __real_pwrite(fd, p, n, at);
    turn();
    Fd *f = fd_of(fd);
    if (!f || f->kind != FD_FILE || !may(f, true)) { errno = EBADF; return -1; }
    struct stat st;
    if (f->flags & O_APPEND) disk_stat(f->ino, &st), at = st.st_size; // Linux does so, whatever POSIX says
    return disk_pwrite(f, p, n, at);
}
int __wrap_close(int fd) {
    if (!sim_on) return __real_close(fd);
    Fd *f = fd_of(fd);
    if (!f) return -1;
    if (f->kind == FD_FILE) disk_closed(f);
    if (f->kind == FD_WIRE) sock_closed(f);
    f->kind = FD_FREE;
    turn();
    return 0;
}
static int sync_of(int fd) { turn(); Fd *f = fd_of(fd); if (!f || f->kind != FD_FILE) { errno = EINVAL; return -1; } return disk_sync(f); }
int __wrap_fsync(int fd) { return sim_on ? sync_of(fd) : __real_fsync(fd); }
int __wrap_fdatasync(int fd) { return sim_on ? sync_of(fd) : __real_fdatasync(fd); }
int __wrap_fallocate(int fd, int mode, off_t at, off_t n);
int __wrap_fallocate(int fd, int mode, off_t at, off_t n) { if (!sim_on) return __real_fallocate(fd, mode, at, n); Fd *f = fd_of(fd); if (mode || !f || f->kind != FD_FILE || !may(f, true)) { errno = EINVAL; return -1; } return disk_allocate(f, at + n); }
int __wrap_ftruncate(int fd, off_t n) { if (!sim_on) return __real_ftruncate(fd, n); Fd *f = fd_of(fd); if (!f || f->kind != FD_FILE || !may(f, true)) { errno = EINVAL; return -1; } return disk_truncate(f, n); }
int __wrap_fstat(int fd, struct stat *st) {
    if (!sim_on) return __real_fstat(fd, st);
    Fd *f = fd_of(fd);
    if (!f) return -1;
    if (f->kind == FD_FILE) disk_stat(f->ino, st); else *st = (struct stat){.st_mode = S_IFIFO};
    return 0;
}
int __wrap_flock(int fd, int how) { if (!sim_on) return __real_flock(fd, how); turn(); Fd *f = fd_of(fd); if (!f || f->kind != FD_FILE) { errno = EBADF; return -1; } return disk_flock(f, how); }
int __wrap_fcntl(int fd, int cmd, ...) { (void)fd; if (sim_on && cmd != F_SETFL && cmd != F_GETFL && cmd != F_SETFD) sim_bug("fcntl %d", cmd); return 0; }
int __wrap_eventfd(unsigned v, int flags) { if (!sim_on) return __real_eventfd(v, flags); int fd = fd_new(FD_EVENT); if (fd >= 0) fd_of(fd)->count = v; return fd; }
int __wrap_pipe(int p[2]) { if (!sim_on) return __real_pipe(p); p[0] = fd_new(FD_PIPE_R), p[1] = fd_new(FD_PIPE_W); fd_of(p[1])->peer = p[0]; pipes[p[0] - FD_FIRST].n = 0; return 0; }
int __wrap_timerfd_create(int clock, int flags) { return sim_on ? fd_new(FD_TIMER) : __real_timerfd_create(clock, flags); }
int __wrap_timerfd_settime(int fd, int flags, const struct itimerspec *t, struct itimerspec *old) {
    if (!sim_on) return __real_timerfd_settime(fd, flags, t, old);
    Fd *f = fd_of(fd);
    if (!f) return -1;
    i64 v = t->it_value.tv_sec * SECOND + t->it_value.tv_nsec;
    f->due = !v ? 0 : flags & TFD_TIMER_ABSTIME ? MAX(v - W->wall, 1) : W->now + v; // the only clock used with it is the one on the wall
    f->every = t->it_interval.tv_sec * SECOND + t->it_interval.tv_nsec;
    if (f->due) due_add(f->due, EV_KINDS, 0, 0, NULL); // so that the clock stops there
    return 0;
}
int __wrap_inotify_init1(int flags) { return sim_on ? fd_new(FD_WATCH) : __real_inotify_init1(flags); }
int __wrap_inotify_add_watch(int fd, const char *path, u32 mask) { return sim_on ? 1 : __real_inotify_add_watch(fd, path, mask); }

int fds_ready(struct pollfd *p, nfds_t n) {
    int ready = 0;
    for (nfds_t i = 0; i < n; i++) {
        p[i].revents = 0;
        if (p[i].fd < 0) continue;
        Fd *f = fd_of(p[i].fd);
        if (!f) { p[i].revents = POLLNVAL; ready++; continue; }
        short r = 0;
        switch (f->kind) {
        case FD_FILE: case FD_PIPE_W: r = POLLIN | POLLOUT; break;
        case FD_EVENT: r = (short)((f->count ? POLLIN : 0) | POLLOUT); break;
        case FD_PIPE_R: r = pipes[p[i].fd - FD_FIRST].n ? POLLIN : 0; break;
        case FD_TIMER: r = f->due && f->due <= W->now ? POLLIN : 0; break;
        case FD_WIRE: r = sock_ready(f, p[i].events); break;
        default: break;
        }
        p[i].revents = (short)(r & (p[i].events | POLLERR | POLLHUP));
        ready += p[i].revents != 0;
    }
    return ready;
}

// ── Memory of files ─────────────────────────────────────────────
void *__wrap_mmap(void *at, size_t n, int prot, int flags, int fd, off_t off) {
    if (!sim_on || fd < 0) return __real_mmap(at, n, prot, flags, fd, off);
    Fd *f = fd_of(fd);
    if (!f) return MAP_FAILED;
    if (f->kind != FD_FILE || (flags & MAP_SHARED && prot & PROT_WRITE)) sim_bug("mmap of a kind that is not made here");
    void *p = __real_mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p != MAP_FAILED) disk_pread(f, p, n, off);
    return p;
}
int __wrap_mincore(void *at, size_t n, unsigned char *v) { (void)at; memset(v, 1, (n + 4095) / 4096); return 0; } // ahead.c: all of it is there
FILE *__wrap_fopen(const char *path, const char *how) { if (!sim_on) return __real_fopen(path, how); say("fopen %s: there is none", path); errno = ENOENT; return NULL; }

// ── The rest ────────────────────────────────────────────────────
ssize_t __wrap_getrandom(void *p, size_t n, unsigned flags) {
    if (!sim_on) return __real_getrandom(p, n, flags);
    u8 *s = p;
    for (size_t i = 0; i < n; i += 8) { u64 v = dice64(R_PROGRAM); memcpy(s + i, &v, MIN(8, n - i)); }
    return (ssize_t)n;
}
pid_t __wrap_getpid(void) { return sim_on ? 1000 + W->life : __real_getpid(); }
pid_t __wrap_gettid(void) { return sim_on ? 1000 + W->life + thread_no() * 10000 : __real_gettid(); }
uid_t __wrap_getuid(void) { return sim_on ? 1000 : __real_getuid(); }
uid_t __wrap_geteuid(void) { return sim_on ? 1000 : __real_geteuid(); }
gid_t __wrap_getgid(void) { return sim_on ? 100 : __real_getgid(); }
struct passwd *__wrap_getpwuid(uid_t u) { return sim_on ? NULL : __real_getpwuid(u); }
int __wrap_gethostname(char *s, size_t n) { if (!sim_on) return __real_gethostname(s, n); snprintf(s, n, "sim"); return 0; }
int __wrap_kill(pid_t p, int s) { if (!sim_on) return __real_kill(p, s); if (p == __wrap_getpid() && !s) return 0; errno = ESRCH; return -1; }
sighandler_t __wrap_signal(int s, sighandler_t h) { return sim_on ? SIG_DFL : __real_signal(s, h); }
int __wrap_sigaction(int s, const struct sigaction *a, struct sigaction *old) { return sim_on ? 0 : __real_sigaction(s, a, old); }
long __wrap_sysconf(int what) { return what == _SC_NPROCESSORS_ONLN ? 1 : __real_sysconf(what); } // painting and reading fonts need no help here
void __wrap_exit(int code) { if (!sim_on) __real_exit(code); wrong("the program ended with exit(%d)", code); __builtin_unreachable(); }
