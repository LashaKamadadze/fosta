// For tests that must say the same however busy the machine is.
//   COMES(x)  turns the loop until x holds, and is x; HAPPENS(x) where no loop runs. Whatever comes at all comes well before its end, so no test measures with it
//   live(s)   turns the loop for so many seconds in which it really turned: a moment in which the machine stood still is not one of them, and a
//             timer that was due in it still has its turn
//   calm_s()  the clock, without the time in which this thread wanted to go on and no processor was free: "nobody stands still for that long"
//   calm_of() the same for another thread that waits: what is told to it from here is timed by its own clock
//   work_s()  what this thread has worked: "this is not slow"
//   tired()   even that takes two or three times as long on a busy machine, for two threads share a core, and all of them the caches and the
//             clock rate: how many times it is just now, 1 at rest. For limits that are not far above what the thing takes
#pragma once
#include "base/loop.h"
#include <fcntl.h>
#include <time.h>
#include <unistd.h>

enum { STEADY = 90 }; // seconds, and only until something is called broken
#define COMES(x) ({ for (double end_ = now_s() + STEADY; !(x) && now_s() < end_;) loop_step(.01); (x); })
#define HAPPENS(x) ({ for (double end_ = now_s() + STEADY; !(x) && now_s() < end_;) usleep(1000); (x); })
#define live(s) do { double lived_ = 0; while (lived_ < (s)) { double at_ = now_s(); loop_step(MIN(.01, (s) - lived_)); lived_ += MIN(now_s() - at_, .015); } } while (0)
static inline double work_s(void) { struct timespec t; clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t); return (double)t.tv_sec + (double)t.tv_nsec / 1e9; }
static inline double calm_of(pid_t thread) {
    char at[64], said[100] = "";
    unsigned long long waited = 0; // nanoseconds; a kernel that does not count them leaves the clock as it is
    snprintf(at, sizeof at, "/proc/self/task/%d/schedstat", (int)thread);
    int fd = open(at, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return now_s();
    if (read(fd, said, sizeof said - 1) > 0) sscanf(said, "%*u %llu", &waited);
    close(fd);
    return now_s() - (double)waited / 1e9;
}
static inline double calm_s(void) { return calm_of(gettid()); }
__attribute__((noinline, no_sanitize("address", "undefined"), unused)) static double tired(void) {
    static volatile u32 seen;
    double least = 1e9;
    for (int try_ = 0; try_ < 4; try_++) {
        double t = work_s();
        u32 a = 1, b = 2, c = 3, d = 4, s = 0;
        float f = 1;
        for (u32 i = 0; i < 2000000; i++) {
            a = a * 1664525 + 1013904223, b += a >> 7 ^ i, c = (c ^ b) + (c >> 3), d = d * 5 + (b & c), f = f * .999f + (float)(c & 15);
            if (d & 64) s += a; else s ^= b;
        }
        seen = a + b + c + d + s + (u32)f;
        t = work_s() - t;
        least = MIN(least, t);
    }
    (void)seen;
    return CLAMP(least / .0045, 1, 4); // seconds for this piece of work, on the machine for which the limits were chosen, at rest
}
