// The first start after a boot finds the program on the disk. Its code is then
// read where execution happens to go, in some fifty small pieces, each of them
// waited for: 40 ms on an encrypted disk. Such a disk takes its time over each
// piece, not over the amount, so a few threads fetch all of it at once.
#include "base/base.h"
#include <pthread.h>
#include <sys/mman.h>
#include <unistd.h>

enum { PIECE = 128 << 10, THREADS = 6 }; // the kernel reads no more than such a piece at a time
extern const char __executable_start[], etext[]; // set by the linker
static uintptr_t from, end;
static _Atomic uintptr_t next;

static void *fetch(void *arg) {
    for (uintptr_t at; (at = next += PIECE) - PIECE < end;) madvise((void *)(at - PIECE), MIN(end - at + PIECE, (uintptr_t)PIECE), MADV_POPULATE_READ);
    return arg;
}
__attribute__((constructor)) static void read_ahead(void) {
    uintptr_t page = (uintptr_t)sysconf(_SC_PAGESIZE);
    unsigned char there[4096];
    from = (uintptr_t)__executable_start & ~(page - 1);
    end = ((uintptr_t)etext + page - 1) & ~(page - 1);
    next = from;
    size_t pages = MIN((end - from) / page, sizeof there), have = 0;
    if (mincore((void *)from, pages * page, there)) return;
    for (size_t i = 0; i < pages; i++) have += there[i] & 1;
    if (have * 8 >= pages * 7) return; // the usual case, known in a few microseconds
    pthread_attr_t small;
    pthread_attr_init(&small);
    pthread_attr_setstacksize(&small, 64 << 10);
    pthread_attr_setdetachstate(&small, PTHREAD_CREATE_DETACHED);
    pthread_t t;
    for (int i = 0; i < THREADS; i++) if (pthread_create(&t, &small, fetch, NULL)) break;
    pthread_attr_destroy(&small);
}
