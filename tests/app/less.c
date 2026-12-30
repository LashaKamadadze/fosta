// Runs a program on a system that lacks something: less landlock,spaces,seccomp,memfd,processes,exec PROGRAM ARGUMENTS...
// For tests of the boxes (docs/sandbox.md, rule 6): a filter answers the calls as such a system would.
#define _GNU_SOURCE
#include <errno.h>
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <sched.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <unistd.h>

static struct sock_filter f[100];
static int n;
#define DO(...) f[n++] = (struct sock_filter)BPF_STMT(__VA_ARGS__)
#define IF(...) f[n++] = (struct sock_filter)BPF_JUMP(__VA_ARGS__)
static void refuse(int call, int with) {
    IF(BPF_JMP | BPF_JEQ | BPF_K, (unsigned)call, 0, 1);
    DO(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | (unsigned)with);
}
int main(int argc, char **argv) {
    if (argc < 3) return fprintf(stderr, "less WHAT,WHAT PROGRAM ...\n"), 2;
    const char *w = argv[1];
    DO(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr));
    if (strstr(w, "landlock")) for (int i = 0; i < 3; i++) refuse(SYS_landlock_create_ruleset + i, ENOSYS);
    if (strstr(w, "spaces")) refuse(SYS_unshare, EPERM);
    if (strstr(w, "memfd")) refuse(SYS_memfd_create, ENOSYS);
    if (strstr(w, "seccomp")) {
        refuse(SYS_seccomp, ENOSYS);
        IF(BPF_JMP | BPF_JEQ | BPF_K, SYS_prctl, 0, 4);
        DO(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, args[0]));
        IF(BPF_JMP | BPF_JEQ | BPF_K, PR_SET_SECCOMP, 0, 1);
        DO(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EINVAL);
        DO(BPF_RET | BPF_K, SECCOMP_RET_ALLOW);
    }
    if (strstr(w, "processes")) { // threads yes, processes no
        refuse(SYS_clone3, ENOSYS); // its flags lie in memory: the C library takes clone then
        refuse(SYS_fork, EAGAIN);
        refuse(SYS_vfork, EAGAIN);
        IF(BPF_JMP | BPF_JEQ | BPF_K, SYS_clone, 0, 4);
        DO(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, args[0]));
        IF(BPF_JMP | BPF_JSET | BPF_K, CLONE_THREAD, 1, 0);
        DO(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EAGAIN);
        DO(BPF_RET | BPF_K, SECCOMP_RET_ALLOW);
    }
    DO(BPF_RET | BPF_K, SECCOMP_RET_ALLOW);
    struct sock_fprog p = {.len = (unsigned short)n, .filter = f};
    if (*w != '-' && (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) || prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &p))) return perror("less"), 2;
    execv(argv[2], argv + 2);
    return perror(argv[2]), 127;
}
