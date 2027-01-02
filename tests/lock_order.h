// Every pthread_mutex_lock of a test comes by here. When a thread takes B while it holds A, that is noted for good; whoever takes A while he holds B, on
// any thread and at any time, could stand still for ever with the other one, and the test ends there and says where both were taken (676). So the two need not
// meet in the same millisecond, and none of what is shipped is built in another way. LOCKS=1 in the environment lists all pairs at the end
#pragma once
#include <dlfcn.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

enum { LO_HELD = 16, LO_MOST = 4096 };
typedef struct { const void *a, *b, *at_a, *at_b; } LockPair; // b was taken at at_b, while a was held since at_a
static LockPair lo_pairs[LO_MOST];
static int lo_n;
static atomic_flag lo_busy = ATOMIC_FLAG_INIT;
static _Thread_local struct { const void *lock, *at; int times; } lo_held[LO_HELD];
static _Thread_local int lo_top;
static int (*lo_real[4])(pthread_mutex_t *);
static int lo_call(int which, pthread_mutex_t *l) {
    static const char *const NAMES[] = {"pthread_mutex_lock", "pthread_mutex_trylock", "pthread_mutex_unlock", "pthread_mutex_destroy"};
    if (!lo_real[which]) *(void **)&lo_real[which] = dlsym(RTLD_NEXT, NAMES[which]);
    return lo_real[which](l);
}
static bool lo_leads(const void *from, const void *to, int deep) { // by any number of steps
    if (from == to) return true;
    for (int i = 0; i < lo_n && deep < 8; i++) if (lo_pairs[i].a == from && lo_leads(lo_pairs[i].b, to, deep + 1)) return true;
    return false;
}
static void lo_say(const char *what, const LockPair *p) {
    Dl_info in = {0};
    dladdr(p->at_b, &in);
    const char *base = in.dli_fbase;
    fprintf(stderr, "    %s: %p since %#tx, then %p at %#tx (addr2line -fpe %s)\n", what, p->a, (const char *)p->at_a - base, p->b, (const char *)p->at_b - base, in.dli_fname ? in.dli_fname : "?");
}
static void lo_wants(const void *l, const void *at) {
    for (int i = 0; i < lo_top; i++) if (lo_held[i].lock == l) return; // once more: one that allows it
    for (int i = 0; i < lo_top; i++) {
        LockPair now = {lo_held[i].lock, l, lo_held[i].at, at};
        while (atomic_flag_test_and_set(&lo_busy)) {}
        bool known = false;
        for (int k = 0; k < lo_n && !known; k++) known = lo_pairs[k].a == now.a && lo_pairs[k].b == now.b;
        if (!known && lo_leads(l, now.a, 0)) {
            lo_say("locks in the wrong order", &now);
            for (int k = 0; k < lo_n; k++) if (lo_pairs[k].a == l || lo_pairs[k].b == now.a) lo_say("elsewhere", &lo_pairs[k]);
            abort();
        }
        if (!known && lo_n < LO_MOST) lo_pairs[lo_n++] = now;
        atomic_flag_clear(&lo_busy);
    }
}
static void lo_has(const void *l, const void *at) {
    for (int i = 0; i < lo_top; i++) if (lo_held[i].lock == l) { lo_held[i].times++; return; }
    if (lo_top < LO_HELD) lo_held[lo_top].lock = l, lo_held[lo_top].at = at, lo_held[lo_top++].times = 1;
}
static void (*lo_before)(void); // whoever wants to know that a thread comes to a lock
int pthread_mutex_lock(pthread_mutex_t *l) {
    if (lo_before) lo_before();
    if (lo_top) lo_wants(l, __builtin_return_address(0));
    const int r = lo_call(0, l);
    if (!r) lo_has(l, __builtin_return_address(0));
    return r;
}
int pthread_mutex_trylock(pthread_mutex_t *l) { // it does not wait, so it cannot stand still
    if (lo_before) lo_before(); // but who tries again and again does (line_seen_to)
    const int r = lo_call(1, l);
    if (!r) lo_has(l, __builtin_return_address(0));
    return r;
}
int pthread_mutex_unlock(pthread_mutex_t *l) {
    for (int i = lo_top; i-- > 0;) if (lo_held[i].lock == l) { if (!--lo_held[i].times) { for (lo_top--; i < lo_top; i++) lo_held[i] = lo_held[i + 1]; } break; }
    return lo_call(2, l);
}
int pthread_mutex_destroy(pthread_mutex_t *l) { // its place in memory will be another one's
    while (atomic_flag_test_and_set(&lo_busy)) {}
    for (int i = lo_n; i-- > 0;) if (lo_pairs[i].a == l || lo_pairs[i].b == l) { if (getenv("LOCKS")) lo_say("pair", &lo_pairs[i]); lo_pairs[i] = lo_pairs[--lo_n]; }
    atomic_flag_clear(&lo_busy);
    return lo_call(3, l);
}
__attribute__((destructor)) static void lo_list(void) { for (int i = 0; getenv("LOCKS") && i < lo_n; i++) lo_say("pair", &lo_pairs[i]); }
