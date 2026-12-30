// What a box may still do, which is next to nothing. Each layer is enough by itself against most of it; where a kernel does
// not have one, the others hold. Runs in the box only, before it sees a foreign byte.
#include "sys/box_i.h"
#include <errno.h>
#include <fcntl.h>
#include <linux/audit.h>
#include <linux/capability.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <sched.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>

// ── Namespaces: no network, and a root directory with nothing in it ─
static void put(const char *path, const char *what) {
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0) return;
    if (write(fd, what, strlen(what)) < 0) {} // then the mounts below fail, and that is seen
    close(fd);
}
static int lock_spaces(void) {
    char map[40];
    unsigned uid = getuid(), gid = getgid();
    // All or, where a system forbids some, as many as it gives: the first brings the right to the others
    if (unshare(CLONE_NEWUSER | CLONE_NEWNET | CLONE_NEWNS | CLONE_NEWIPC | CLONE_NEWUTS | CLONE_NEWCGROUP)) return 0;
    put("/proc/self/setgroups", "deny");
    snprintf(map, sizeof map, "%u %u 1", uid, uid);
    put("/proc/self/uid_map", map);
    snprintf(map, sizeof map, "%u %u 1", gid, gid);
    put("/proc/self/gid_map", map);
    int got = LOCK_NETWORK;
    if (!mount(NULL, "/", NULL, MS_REC | MS_PRIVATE, NULL)) {
        const char *const at[] = {"/tmp", "/dev", "/proc"}; // any directory will do: it is only a place to stand on
        for (int i = 0; i < COUNT(at); i++) {
            if (mount("box", at[i], "tmpfs", MS_RDONLY | MS_NOSUID | MS_NODEV | MS_NOEXEC, "size=4k,nr_inodes=1,mode=0")) continue;
            if (!chdir(at[i]) && !syscall(SYS_pivot_root, ".", ".") && !umount2(".", MNT_DETACH) && !chdir("/")) got |= LOCK_ROOT;
            break;
        }
    }
    struct __user_cap_header_struct h = {.version = _LINUX_CAPABILITY_VERSION_3};
    struct __user_cap_data_struct none[2] = {0};
    if (syscall(SYS_capset, &h, none)) return 0; // never seen; then it would hold rights in its own space, so nothing is promised
    return got;
}

// ── Landlock: every right that this kernel knows is taken, and none is given back ─
static int lock_files(void) {
    u64 all[3] = {0}; // files, network, and reaching out to other processes; the kernel says how many bits it knows
    int fd = -1;
    for (int k = 0; k < 3; k++) {
        for (int bits = 40; bits > 0; bits--) {
            u64 one[3] = {0};
            one[k] = (1ull << bits) - 1;
            fd = (int)syscall(SYS_landlock_create_ruleset, one, sizeof one, 0);
            if (fd < 0) continue;
            close(fd);
            all[k] = one[k];
            break;
        }
    }
    if (!all[0] || (fd = (int)syscall(SYS_landlock_create_ruleset, all, sizeof all, 0)) < 0) return 0;
    bool ok = !syscall(SYS_landlock_restrict_self, fd, 0);
    close(fd);
    return ok ? LOCK_FILES : 0;
}

// ── Limits ──────────────────────────────────────────────────────
static void lock_limits(void) {
    #define LIMIT(what, most) setrlimit(what, &(struct rlimit){most, most})
    LIMIT(RLIMIT_CORE, 0);
    LIMIT(RLIMIT_NPROC, 0);
    LIMIT(RLIMIT_FSIZE, 0);
    LIMIT(RLIMIT_MEMLOCK, 0);
    LIMIT(RLIMIT_MSGQUEUE, 0);
    LIMIT(RLIMIT_NOFILE, 1); // what is open stays open, nothing new has a number (0 would forbid poll as well)
    if (!SANITIZED) LIMIT(RLIMIT_DATA, 3ul << 29); // the largest picture has 256 MB, and is there more than once while it is turned and made smaller
    #undef LIMIT
    // Processor time: the program sets it from outside, anew for each request (box_allow_cpu)
}

// ── seccomp: a list of what is allowed ──────────────────────────
#if defined __x86_64__
#define OUR_ARCH AUDIT_ARCH_X86_64
#elif defined __aarch64__ && defined __AARCH64EL__
#define OUR_ARCH AUDIT_ARCH_AARCH64
#endif
#ifdef OUR_ARCH
static const u16 allowed[] = {
    SYS_read, SYS_write, SYS_ppoll, // on what is open: the socket and /dev/null
#ifdef SYS_poll
    SYS_poll,
#endif
    SYS_munmap, SYS_mremap, SYS_madvise, SYS_brk, SYS_futex, // memory; mmap is looked at more closely below
    SYS_clock_gettime, SYS_clock_getres, SYS_gettimeofday,
#ifdef SYS_time
    SYS_time,
#endif
    SYS_getrandom, SYS_sysinfo, // malloc, and qsort of some C libraries, which asks how much memory there is
    SYS_restart_syscall, SYS_rt_sigreturn, SYS_exit, SYS_exit_group,
};
static const u16 for_sanitizers[] = {SYS_mprotect, SYS_sigaltstack, SYS_rt_sigaction, SYS_rt_sigprocmask, SYS_getpid, SYS_gettid, SYS_sched_yield, SYS_close};
static int lock_calls(void) {
    struct sock_filter f[COUNT(allowed) * 2 + 40];
    int n = 0;
    #define DO(...) f[n++] = (struct sock_filter)BPF_STMT(__VA_ARGS__)
    #define IF(...) f[n++] = (struct sock_filter)BPF_JUMP(__VA_ARGS__)
    const u32 no = SANITIZED ? SECCOMP_RET_ERRNO | EPERM : SECCOMP_RET_KILL_PROCESS;
    DO(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, arch));
    IF(BPF_JMP | BPF_JEQ | BPF_K, OUR_ARCH, 1, 0);
    DO(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS); // the same number means something else for another kind of program
    DO(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr)); // the x32 calls have a bit more in it, so they are not on the list
    for (int i = 0; i < COUNT(allowed) + (SANITIZED ? COUNT(for_sanitizers) : 0); i++) {
        IF(BPF_JMP | BPF_JEQ | BPF_K, i < COUNT(allowed) ? allowed[i] : for_sanitizers[i - COUNT(allowed)], 0, 1);
        DO(BPF_RET | BPF_K, SECCOMP_RET_ALLOW);
    }
    IF(BPF_JMP | BPF_JEQ | BPF_K, SYS_mmap, 1, 0);
    DO(BPF_RET | BPF_K, no);
    DO(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, args[2])); // both kinds of processor have the low half first
    IF(BPF_JMP | BPF_JSET | BPF_K, PROT_EXEC, 0, 1);
    DO(BPF_RET | BPF_K, no); // memory that can be run is never made
    DO(BPF_RET | BPF_K, SECCOMP_RET_ALLOW);
    #undef DO
    #undef IF
    struct sock_fprog p = {.len = (u16)n, .filter = f};
    return prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &p) ? 0 : LOCK_CALLS;
}
#else
static int lock_calls(void) { return 0; }
#endif

static int by_value(const void *a, const void *b) { return *(const int *)a - *(const int *)b; }
int box_lock(void) {
    prctl(PR_SET_NAME, "fosta-box"); // else ps calls it "exe"
    int many[1024];
    for (int i = 0; i < COUNT(many); i++) many[i] = i * 7919 % 1024;
    qsort(many, COUNT(many), sizeof *many, by_value); // some C libraries look into /proc the first time
    int got = lock_spaces();
    prctl(PR_SET_DUMPABLE, 0); // no debugger, no core dump. After the namespaces: /proc/self is not ours any more then
    if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0)) return got;
    got |= lock_files();
    lock_limits();
    prctl(PR_SET_PDEATHSIG, SIGKILL); // after the namespaces too, they take it back. If the program went before this, its socket has ended
    return got | lock_calls();
}
