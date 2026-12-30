// A crash must not write passwords and letters to the disk.
#include "sys/parts.h"
#include "sys/sys.h"
#include <sys/resource.h>

static struct rlimit before;
static Buf filter;
static bool changed;

// Two ways, as a dump can go three: to a file, to a program, to a socket. The limit
// stops the first, and systemd-coredump honours it for the others, but the kernel
// itself sends it all the same. The empty filter leaves no memory in it, wherever it goes.
// Not PR_SET_DUMPABLE: xdg-desktop-portal then cannot open our /proc/PID/root, and
// refuses every call, file dialogs and links included (tried with 1.22).
void sys_no_dumps(void) {
    if (getenv("FOSTA_DEBUG") || changed || getrlimit(RLIMIT_CORE, &before)) return;
    struct rlimit none = {0, before.rlim_max};
    changed = !setrlimit(RLIMIT_CORE, &none);
    read_file("/proc/self/coredump_filter", &filter);
    FILE *f = fopen("/proc/self/coredump_filter", "we");
    if (!f) return;
    fputs("0", f);
    fclose(f);
}
// Programs we start are none of our business: they get back what we were given
void dumps_as_before(pid_t child) {
    if (!changed) return;
    char path[64];
    prlimit(child, RLIMIT_CORE, &before, NULL);
    snprintf(path, sizeof path, "/proc/%d/coredump_filter", (int)child);
    FILE *f = filter.n ? fopen(path, "we") : NULL;
    if (!f) return;
    fprintf(f, "0x%s", filter.p);
    fclose(f);
}
