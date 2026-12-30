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
void loop_before_sleep(LoopFn fn, void *user); // run before each wait (flushing, drawing)
void loop_run(void);
void loop_quit(void);
// Runs all that is ready, waits at most `seconds`; for tests and headless mode
void loop_step(double seconds);
