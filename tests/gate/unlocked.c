// For the tour under valgrind alone (gate.py). The program forbids itself memory that is run (sys/self.c), and valgrind lives of that; and
// there /proc/self/exe is valgrind's own program, so a box would be that. LD_PRELOAD=unlocked.so BOX_PROGRAM=path: no lock for the
// program, and the box is the program itself, with its own lock, not under valgrind
#define _GNU_SOURCE
#include <dlfcn.h>
#include <spawn.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <unistd.h>
int posix_spawn(pid_t *pid, const char *path, const posix_spawn_file_actions_t *f, const posix_spawnattr_t *a, char *const argv[], char *const env[]) {
    typeof(posix_spawn) *real = (typeof(real))dlsym(RTLD_NEXT, "posix_spawn");
    const char *own = getenv("BOX_PROGRAM");
    return real(pid, own && !strcmp(path, "/proc/self/exe") ? own : path, f, a, argv, env);
}
int prctl(int what, ...) {
    va_list v;
    va_start(v, what);
    unsigned long a = va_arg(v, unsigned long), b = va_arg(v, unsigned long), c = va_arg(v, unsigned long), d = va_arg(v, unsigned long);
    va_end(v);
    return what == PR_SET_SECCOMP ? 0 : (int)syscall(SYS_prctl, what, a, b, c, d); // the box gets none of this file: its environment is made new (box.c)
}
