// The second layer, around the program itself. It cannot be shut in as a box is: it has the keys, writes where the person says and
// starts other programs. But a hundred system calls that a mail program never needs are where most holes in kernels were, memory
// that can be both written and run is what an intruder needs first, and a file name that somebody else chose is how a mail
// program writes where it should not. All three are taken away. It is a fence, not a wall: whoever already runs in here can
// reach the threads outside, and the session bus. The wall is the box.
#include "sys/box_i.h"
#include "sys/sys.h"
#include <errno.h>
#include <fcntl.h>
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

// ── The threads outside ─────────────────────────────────────────
// What a thread may not do, the programs it starts may not do either: a browser could not put up its own walls, and nothing
// with rights of its own (sudo, a browser's helper) would work. It counts for each thread alone, though, and for those it
// starts. So these two, and the one that starts the boxes (box.c), begin before the lock, and do nothing but start programs and
// what has to do with names elsewhere: open, move, delete. The window has one of them for itself: the others may be at a stick or
// a disk that hangs, and it would stand behind them
typedef struct { pthread_mutex_t one, lock; pthread_cond_t asked, done; void (*fn)(void *); void *user; } Out;
#define OUT {.one = PTHREAD_MUTEX_INITIALIZER, .lock = PTHREAD_MUTEX_INITIALIZER, .asked = PTHREAD_COND_INITIALIZER, .done = PTHREAD_COND_INITIALIZER}
static Out outs[2] = {OUT, OUT}; // the window's, and that of all others
static bool out_on;
static void *outside(void *user) {
    Out *out = user;
    pthread_mutex_lock(&out->lock);
    for (;;) {
        while (!out->fn) pthread_cond_wait(&out->asked, &out->lock);
        out->fn(out->user);
        out->fn = NULL;
        pthread_cond_signal(&out->done);
    }
    return NULL;
}
void sys_outside(void (*fn)(void *user), void *user) {
    if (!out_on) { fn(user); return; }
    Out *out = &outs[gettid() != getpid()];
    pthread_mutex_lock(&out->one);
    pthread_mutex_lock(&out->lock);
    out->fn = fn, out->user = user;
    pthread_cond_signal(&out->asked);
    while (out->fn) pthread_cond_wait(&out->done, &out->lock);
    pthread_mutex_unlock(&out->lock);
    pthread_mutex_unlock(&out->one);
}

// ── What is taken away ──────────────────────────────────────────
#if defined __x86_64__
#define OUR_ARCH AUDIT_ARCH_X86_64
#elif defined __aarch64__ && defined __AARCH64EL__
#define OUR_ARCH AUDIT_ARCH_AARCH64
#endif
bool self_locked;
#ifdef OUR_ARCH
static const u16 forbidden[] = {
    // Other programs: they are started by the threads outside alone
    SYS_execve, SYS_execveat,
    // Other processes
    SYS_process_vm_readv, SYS_process_vm_writev, SYS_kcmp, SYS_pidfd_getfd, SYS_process_madvise, SYS_move_pages, SYS_migrate_pages,
    // Large parts of the kernel that are open to everybody
    SYS_bpf, SYS_perf_event_open, SYS_userfaultfd, SYS_io_uring_setup, SYS_io_uring_enter, SYS_io_uring_register, SYS_add_key, SYS_request_key, SYS_keyctl, SYS_fanotify_init,
    // Other views of the system, which bring rights that only count within them, and with those the rest of the kernel
    SYS_unshare, SYS_setns, SYS_mount, SYS_umount2, SYS_pivot_root, SYS_chroot, SYS_fsopen, SYS_fsmount, SYS_fsconfig, SYS_fspick, SYS_move_mount, SYS_open_tree, SYS_mount_setattr,
    // The machine
    SYS_kexec_load, SYS_kexec_file_load, SYS_init_module, SYS_finit_module, SYS_delete_module, SYS_reboot, SYS_swapon, SYS_swapoff, SYS_acct, SYS_quotactl, SYS_syslog,
    SYS_settimeofday, SYS_clock_settime, SYS_clock_adjtime, SYS_adjtimex, SYS_sethostname, SYS_setdomainname, SYS_vhangup, SYS_open_by_handle_at, SYS_personality,
#ifdef __x86_64__
    SYS_iopl, SYS_ioperm, SYS_modify_ldt, SYS_uselib, SYS_ustat, SYS_sysfs,
#endif
};
static bool filter_on(void) {
    struct sock_filter f[COUNT(forbidden) + 40];
    int n = 0;
    #define DO(...) f[n++] = (struct sock_filter)BPF_STMT(__VA_ARGS__)
    #define IF(...) f[n++] = (struct sock_filter)BPF_JUMP(__VA_ARGS__)
    #define NO(why) DO(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | (why)) // it goes on: a call that somebody's C library tries is no reason to lose a letter
    #define ARG(i) DO(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, args[i]))
    #define YES DO(BPF_RET | BPF_K, SECCOMP_RET_ALLOW)
    DO(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, arch));
    IF(BPF_JMP | BPF_JEQ | BPF_K, OUR_ARCH, 1, 0);
    NO(ENOSYS); // the numbers of another kind of program would pass by this list
    DO(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr));
#ifdef __x86_64__
    IF(BPF_JMP | BPF_JGE | BPF_K, 0x40000000, 0, 1); // x32, likewise
    NO(ENOSYS);
#endif
    IF(BPF_JMP | BPF_JEQ | BPF_K, SYS_clone3, 0, 1); // what it is asked for lies in memory and cannot be seen here; everybody then uses clone
    NO(ENOSYS);
    if (!SANITIZED) { // the leak sanitizer looks at us through it
        IF(BPF_JMP | BPF_JEQ | BPF_K, SYS_ptrace, 0, 1);
        NO(EPERM);
    }
    IF(BPF_JMP | BPF_JEQ | BPF_K, SYS_clone, 0, 4);
    ARG(0);
    IF(BPF_JMP | BPF_JSET | BPF_K, CLONE_NEWUSER | CLONE_NEWNET | CLONE_NEWNS | CLONE_NEWIPC | CLONE_NEWUTS | CLONE_NEWCGROUP | CLONE_NEWPID, 0, 1);
    NO(EPERM);
    YES;
    IF(BPF_JMP | BPF_JEQ | BPF_K, SYS_ioctl, 0, 5);
    ARG(1);
    IF(BPF_JMP | BPF_JEQ | BPF_K, TIOCSTI, 1, 0); // typing into the terminal we were started from
    IF(BPF_JMP | BPF_JEQ | BPF_K, 0x541C /* TIOCLINUX */, 0, 1);
    NO(EPERM);
    YES;
    // Memory to run: code comes from files (iconv and the name service load theirs), never out of what we have written
    IF(BPF_JMP | BPF_JEQ | BPF_K, SYS_mprotect, 1, 0);
    IF(BPF_JMP | BPF_JEQ | BPF_K, SYS_pkey_mprotect, 0, 4);
    ARG(2);
    IF(BPF_JMP | BPF_JSET | BPF_K, PROT_EXEC, 0, 1);
    NO(EPERM);
    YES;
    IF(BPF_JMP | BPF_JEQ | BPF_K, SYS_mmap, 0, 7);
    ARG(2);
    IF(BPF_JMP | BPF_JSET | BPF_K, PROT_EXEC, 0, 4);
    IF(BPF_JMP | BPF_JSET | BPF_K, PROT_WRITE, 2, 0);
    ARG(3);
    IF(BPF_JMP | BPF_JSET | BPF_K, MAP_ANONYMOUS, 0, 1);
    NO(EPERM);
    YES;
    for (int i = 0; i < COUNT(forbidden); i++) IF(BPF_JMP | BPF_JEQ | BPF_K, forbidden[i], (u8)(COUNT(forbidden) - i), 0);
    YES;
    NO(EPERM);
    #undef DO
    #undef IF
    #undef NO
    #undef ARG
    #undef YES
    struct sock_fprog p = {.len = (u16)n, .filter = f};
    return !prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) && !prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &p);
}
#else
static bool filter_on(void) { return false; }
#endif
void self_lock(void) {
    pthread_t t;
    sigset_t all, old;
    sigfillset(&all);
    pthread_sigmask(SIG_SETMASK, &all, &old); // signals are for the others
    bool on = true;
    for (int i = 0; i < COUNT(outs) && on; i++) if ((on = !pthread_create(&t, NULL, outside, &outs[i]))) pthread_detach(t);
    pthread_sigmask(SIG_SETMASK, &old, NULL);
    out_on = on;
    if (!on || !box_outside()) return; // without them no box and no browser would start
    run_outside = sys_outside;
    self_locked = filter_on();
    if (!self_locked) log_msg("self: the kernel does not lock us: %s", strerror(errno));
}

// ── Where it writes ─────────────────────────────────────────────
// Landlock, for every way to change something in a file system; reading stays free, for a person attaches files from anywhere
enum { FS_WRITE = 1 << 1, FS_REMOVE_DIR = 1 << 4, FS_REMOVE_FILE = 1 << 5, FS_MAKE = 0x1FC0, FS_REFER = 1 << 13, FS_TRUNCATE = 1 << 14 };
static bool gate(int rules, const char *path, u64 rights) {
    int fd = open(path, O_PATH | O_CLOEXEC); // follows links: folders of settings are often kept elsewhere
    if (fd < 0) return false;
    struct { u64 rights; i32 fd; } __attribute__((packed)) r = {rights, fd};
    bool ok = !syscall(SYS_landlock_add_rule, rules, 1 /* below a path */, &r, 0);
    close(fd);
    return ok;
}
bool self_fenced;
void self_fence(const char *const *folders, int n) {
    if (!self_locked || SANITIZED) return; // the threads outside are needed for the rest; and from behind the fence the leak sanitizer cannot look at those
    long abi = syscall(SYS_landlock_create_ruleset, NULL, 0, 1 /* which version */);
    if (abi < 2) return; // the first one forbids moving a file from one folder of ours to another
    u64 all = FS_WRITE | FS_REMOVE_DIR | FS_REMOVE_FILE | FS_MAKE | FS_REFER | (abi >= 3 ? FS_TRUNCATE : 0);
    int rules = (int)syscall(SYS_landlock_create_ruleset, &all, sizeof all, 0);
    if (rules < 0) return;
    bool ok = true; // a folder that gets no gate (it could not be made: a full disk) may do so later, so then no fence at all: letters come first
    for (int i = 0; i < n && ok; i++) ok = gate(rules, folders[i], all);
    static const char *const devices[] = {"/dev/null", "/dev/tpmrm0"};
    for (int i = 0; i < COUNT(devices); i++) gate(rules, devices[i], all & (FS_WRITE | FS_TRUNCATE));
    self_fenced = ok && !syscall(SYS_landlock_restrict_self, rules, 0);
    close(rules);
    if (!self_fenced) log_msg("self: no fence around what we write");
}
