// uses: base/base.c base/loop.c
#include "steady.h"
#include <assert.h>
#include <poll.h>
#include <pthread.h>
#include <unistd.h>

static char order[64];
static void note(void *s) { strcat(order, s); }
static int a_timer;
static void cancel_a(void *s) { note(s); loop_cancel(a_timer); }
static void again(void *user) { int *n = user; if (++*n < 5) loop_post(again, n); }
static int fds[2], got;
static void readable(int fd, int ev, void *user UNUSED) {
    assert(ev & POLLIN);
    char c;
    got += (int)read(fd, &c, 1);
    loop_unwatch(fd);
}
static void other(int fd UNUSED, int ev UNUSED, void *user UNUSED) { assert(!"a removed watch was called"); }
static int count;
static void add(void *user) { count++; if (count == 4000) loop_quit(); (void)user; }
static void *thread(void *p) { for (int i = 0; i < 1000; i++) loop_post(add, NULL); return p; }
static int hooks;
static void hook(void *user UNUSED) { hooks++; }

// Much posted work: in order, and with turns for the others in between
static struct { int next, wrong, late, timers, reads, frames, inner, last; bool stop; } slow; // last: the timer that ends it
static void busy(double seconds) { for (double end = now_s() + seconds; now_s() < end;) {} }
static void posted_later(void *user) { slow.late++; if ((intptr_t)user != slow.next++) slow.wrong++; }
static void numbered(void *user) {
    intptr_t i = (intptr_t)user;
    if (i != slow.next++) slow.wrong++;
    if (i == 10) for (intptr_t k = 0; k < 5; k++) loop_post(posted_later, (void *)(200 + k)); // behind all that wait
    if (i == 20) { // steps the loop itself: the older ones still come first
        loop_step(0);
        slow.inner = slow.next;
    }
    busy(0.001);
}
static void posting(void *user) { for (intptr_t k = 0; k < 5; k++) loop_post(posted_later, (void *)(200 + k)); numbered(user); }
static void tick(void *user UNUSED) { if (++slow.timers == slow.last) loop_quit(); if (!slow.stop) loop_timer(0.002, tick, NULL); }
static void drip(int fd, int ev UNUSED, void *user UNUSED) { char c; if (read(fd, &c, 1) == 1) slow.reads++; }
static void frame(void *user UNUSED) { slow.frames++; if (slow.reads < 1000 && write(fds[1], "z", 1) < 0) abort(); }
static void quit_soon(void *user UNUSED) { loop_quit(); }
static void slices(void) {
    loop_init();
    assert(!pipe(fds));
    loop_watch(fds[0], POLLIN, drip, NULL);
    loop_before_sleep(frame, NULL);
    loop_timer(0, tick, NULL);
    for (intptr_t i = 0; i < 200; i++) loop_post(numbered, (void *)i);
    double t = calm_s();
    loop_step(0); // all that is ready has run when it returns, and nothing waited for anything
    assert(slow.next == 205 && slow.late == 5 && !slow.wrong && calm_s() - t < 5);
    assert(slow.inner == 205); // the step inside of call 20 ran the rest, and in order
    assert(slow.timers > 10 && slow.reads > 10 && slow.frames > 10);

    // The same without a step inside, through loop_run; calls posted meanwhile come after those that waited
    slow.next = 21, slow.late = slow.timers = slow.frames = slow.reads = 0;
    loop_post(numbered, (void *)21);
    for (intptr_t i = 22; i < 200; i++) loop_post(i == 100 ? posting : numbered, (void *)i);
    slow.last = 10; // in the middle of it, counted in turns and not in time: a timer has its turn, and what was ready is not left behind
    loop_run();
    slow.last = 0;
    assert(slow.next == 200 && !slow.wrong && slow.timers >= 10 && slow.timers < 20 && slow.frames > 5 && slow.reads > 5);
    loop_init();
    loop_step(0);
    assert(slow.next == 205 && slow.late == 5 && !slow.wrong);

    // loop_run: what was ready when it ends is not left behind
    slow.next = slow.timers = slow.frames = 0;
    loop_post(quit_soon, NULL);
    for (intptr_t i = 0; i < 100; i++) if (i != 10 && i != 20) loop_post(posted_later, (void *)(intptr_t)(i - (i > 10) - (i > 20)));
    loop_run();
    assert(slow.next == 98 && !slow.wrong);
    slow.stop = true;
    loop_unwatch(fds[0]);
    loop_init();
}

int main(void) {
    loop_post(note, "early,");
    loop_init();
    loop_step(0);
    loop_timer(0.02, note, "c,");
    loop_timer(0, note, "a,");
    a_timer = loop_timer(0.03, note, "never,");
    loop_timer(0.01, cancel_a, "b,");
    double t = now_s();
    while (now_s() - t < 0.05) loop_step(0.05);
    assert(!strcmp(order, "early,a,b,c,"));

    int n = 0;
    loop_post(again, &n);
    loop_step(1);
    assert(n == 1); // a call that posts itself does not starve the rest
    for (int i = 0; i < 4; i++) loop_step(1);
    assert(n == 5);

    // The first callback removes the second watch, whose event was polled already
    int more[2];
    assert(!pipe(fds) && !pipe(more));
    loop_watch(fds[0], POLLIN, other, NULL);
    loop_watch(fds[0], POLLIN, readable, NULL); // replaces
    assert(write(fds[1], "xy", 2) == 2);
    loop_step(1);
    assert(got == 1);
    loop_step(0);
    assert(got == 1);

    loop_before_sleep(hook, NULL);
    pthread_t th[4];
    for (int i = 0; i < 4; i++) pthread_create(&th[i], NULL, thread, NULL);
    loop_run();
    for (int i = 0; i < 4; i++) pthread_join(th[i], NULL);
    assert(count == 4000 && hooks > 0);

    slices();

    // At rest it sleeps
    loop_init();
    loop_step(0.02); // the last tick
    hooks = 0;
    slow.reads = 1000;
    t = now_s();
    loop_step(0.05);
    assert(now_s() - t >= 0.049 && hooks == 1);
    puts("loop: ok");
}
