// The event loop of the interface thread. loop_post is the only call that
// other threads may make.
#pragma once
#include "base/base.h"
typedef void (*LoopFn)(void *user);
typedef void (*LoopFdFn)(int fd, int revents, void *user);
void loop_init(void);
void loop_watch(int fd, int events, LoopFdFn fn, void *user); // replaces an earlier watch on fd
void loop_unwatch(int fd);
int loop_timer(double seconds, LoopFn fn, void *user); // once; returns an id
void loop_cancel(int timer);
// Thread-safe; runs soon on the loop, strictly in the order of posting. Many calls run a few milliseconds at a time, and
// events, timers and frames have their turn in between: post much work in small parts (FOSTA_LOG=1 names calls over 4 ms)
void loop_post(LoopFn fn, void *user);
// A thread of its own for what may take long or wait for a disk: that never runs in the loop itself. Where none is to be had just now it begins as soon as there is one (thread-safe, detached)
void loop_thread(void *(*fn)(void *user), void *user);
void loop_threads_now(void); // tries those again that could not begin yet: for the end of the program, when no timer runs any more
// For files that are written where the person chose, on a stick or in a network folder: `run` on a thread of its own, one after the other, then `done` in the loop (1224)
void loop_aside(LoopFn run, LoopFn done, void *user);
void loop_save(const char *path, Buf *data, int mode, void (*done)(void *user, int why), void *user); // write_chosen by it. data is taken; why: 0, or errno
int loop_asides(void);               // so many are not through
bool loop_aside_hangs(void);         // the first of them has been at it for half a second
bool loop_asides_end(double seconds); // waits for them, at the end of the program. False: one hangs still
void loop_before_sleep(LoopFn fn, void *user); // run before each wait (flushing, drawing)
void loop_run(void);
void loop_quit(void);
// Runs all that is ready, waits at most `seconds`; for tests and headless mode
void loop_step(double seconds);
