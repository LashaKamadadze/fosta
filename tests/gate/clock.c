// The clock on the wall stands still, for pictures that can be compared (golden.py):
// LD_PRELOAD=clock.so GATE_NOW=1791959040. What measures time passing, animations and
// timers, uses CLOCK_MONOTONIC and is left alone.
// With GATE_SHIFT=seconds it goes on, but is that much ahead: the demo's letters lie around the time of day, so
// that scripts which count rows would find others at two in the night (gate.py). All programs of a script agree.
// With GATE_NOW there is no security chip either: a page says how a password is kept, and that must not depend on the computer.
// GATE_NOW comes first: a script may stop the clock of its own programs (tests/app/calendar_clock.sh)
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/timerfd.h>
#include <time.h>

static time_t still(void) {
    static time_t t;
    if (!t) t = getenv("GATE_NOW") ? atoll(getenv("GATE_NOW")) : 1791959040;
    return t;
}
static bool shifted(time_t *by) {
    static int known;
    static time_t s;
    if (!known) { const char *e = getenv("GATE_NOW") ? NULL : getenv("GATE_SHIFT"); s = e ? atoll(e) : 0; known = e ? 2 : 1; }
    *by = s;
    return known == 2;
}
static int clock_real(clockid_t id, struct timespec *t) {
    static int (*real)(clockid_t, struct timespec *);
    if (!real) real = (typeof(real))dlsym(RTLD_NEXT, "clock_gettime");
    return real(id, t);
}
int clock_gettime(clockid_t id, struct timespec *t) {
    time_t by;
    int r = clock_real(id, t);
    if (!r && (id == CLOCK_REALTIME || id == CLOCK_REALTIME_COARSE) && shifted(&by)) t->tv_sec += by;
    return r;
}
static struct timespec now(void) {
    time_t by;
    struct timespec t = {.tv_sec = still()};
    if (shifted(&by)) { clock_real(CLOCK_REALTIME, &t); t.tv_sec += by; }
    return t;
}
int stat(const char *restrict path, struct stat *restrict st) {
    if (getenv("GATE_NOW") && !strcmp(path, "/dev/tpmrm0")) { errno = ENOENT; return -1; }
    return fstatat(AT_FDCWD, path, st, 0);
}
time_t time(time_t *out) {
    time_t t = now().tv_sec;
    if (out) *out = t;
    return t;
}
int gettimeofday(struct timeval *restrict tv, void *restrict zone) {
    (void)zone;
    struct timespec t = now();
    *tv = (struct timeval){t.tv_sec, t.tv_nsec / 1000};
    return 0;
}
int pthread_cond_timedwait(pthread_cond_t *restrict c, pthread_mutex_t *restrict m, const struct timespec *restrict until) {
    static int (*real)(pthread_cond_t *restrict, pthread_mutex_t *restrict, const struct timespec *restrict);
    if (!real) real = (typeof(real))dlsym(RTLD_NEXT, "pthread_cond_timedwait");
    time_t by;
    struct timespec t = *until;
    if (shifted(&by) && t.tv_sec > 1000000000) t.tv_sec -= by; // counted from the shifted clock, but the kernel has the other
    return real(c, m, &t);
}
// Waiting until an absolute moment of the wall clock would never end or never wait: far away instead
int timerfd_settime(int fd, int flags, const struct itimerspec *to, struct itimerspec *old) {
    static int (*real)(int, int, const struct itimerspec *, struct itimerspec *);
    if (!real) real = (typeof(real))dlsym(RTLD_NEXT, "timerfd_settime");
    struct itimerspec t = *to;
    if (flags & TFD_TIMER_ABSTIME && t.it_value.tv_sec > 1000000000) {
        struct timespec real_now;
        time_t by;
        clock_real(CLOCK_REALTIME, &real_now);
        t.it_value.tv_sec += shifted(&by) ? -by : real_now.tv_sec - still();
    }
    return real(fd, flags, &t, old);
}
