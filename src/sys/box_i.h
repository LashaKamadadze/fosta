// What box.c and box_lock.c share with each other.
#pragma once
#include "sys/box.h"

#define BOX_WORD "--box" // our own first argument, for ourselves
enum { BOX_SOCKET = 3, BOX_MEMORY = 4 }; // the only open files of a box, besides /dev/null; the second is closed as soon as it is mapped

enum { LOCK_CALLS = 1, LOCK_FILES = 2, LOCK_NETWORK = 4, LOCK_ROOT = 8 }; // seccomp, Landlock, no network, an empty root directory
bool box_outside(void); // starts the thread that starts boxes, before the program locks itself (self.c)
int box_lock(void); // in the box, for good; what the kernel gave

// The sanitizers need a few calls more, and map terabytes: their boxes are locked too, but a call that is not allowed fails instead of killing
#if defined __SANITIZE_ADDRESS__ || defined __SANITIZE_THREAD__
#define SANITIZED true
#else
#define SANITIZED false
#endif
static inline int ceil_ms(double seconds) { return (int)(seconds * 1000) + 1; }
