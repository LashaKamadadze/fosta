// Nothing gets past the simulator: from here on the kernel answers only our own gate, and a few calls that say nothing about
// the world (memory, threads, the end). Every other one ends the run and is named
#include "sim.h"
#include "real.h"
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <sys/syscall.h>
#include <ucontext.h>

#ifdef __aarch64__
__asm__(".pushsection .text.simgate,\"ax\",@progbits\n.globl sim_syscall\n.type sim_syscall,@function\nsim_syscall:\n"
        "mov x8,x0\nmov x0,x1\nmov x1,x2\nmov x2,x3\nmov x3,x4\nmov x4,x5\nmov x5,x6\nsvc #0\n.globl sim_gate\nsim_gate:\nret\n.popsection\n");
#define AT(u) ((unsigned long long)(u)->uc_mcontext.pc)
#define ARG(u, i) ((unsigned long long)(u)->uc_mcontext.regs[i])
#else
__asm__(".pushsection .text.simgate,\"ax\",@progbits\n.globl sim_syscall\n.type sim_syscall,@function\nsim_syscall:\n"
        "mov %rdi,%rax\nmov %rsi,%rdi\nmov %rdx,%rsi\nmov %rcx,%rdx\nmov %r8,%r10\nmov %r9,%r8\nmov 8(%rsp),%r9\nsyscall\n.globl sim_gate\nsim_gate:\nret\n.popsection\n");
#define AT(u) ((unsigned long long)(u)->uc_mcontext.gregs[REG_RIP])
#define ARG(u, i) ((unsigned long long)(u)->uc_mcontext.gregs[(i) ? REG_RSI : REG_RDI])
#endif
extern const char sim_gate[]; // the address that the kernel sees when we ask

static void past(int sig, siginfo_t *info, void *at) {
    (void)sig;
    const ucontext_t *u = at;
    if (info->si_syscall == SYS_openat) sim_bug("libc wants to open %s by itself", (const char *)ARG(u, 1));
#ifdef SYS_open
    if (info->si_syscall == SYS_open) sim_bug("libc wants to open %s by itself", (const char *)ARG(u, 0));
#endif
    sim_bug("system call %d got past it, from %#llx (addr2line), with %#llx", info->si_syscall, AT(u), ARG(u, 0));
}
void guard_on(void) {
    static const int fine[] = {SYS_mmap, SYS_munmap, SYS_mprotect, SYS_mremap, SYS_brk, SYS_madvise, SYS_futex, SYS_exit, SYS_exit_group, SYS_rt_sigreturn, SYS_rt_sigprocmask, SYS_rt_sigaction,
                               SYS_clone3, SYS_clone, SYS_set_robust_list, SYS_rseq, SYS_sched_yield, SYS_tgkill, SYS_gettid, SYS_getpid};
    struct sigaction sa = {.sa_sigaction = past, .sa_flags = SA_SIGINFO | SA_NODEFER};
    __real_sigaction(SIGSYS, &sa, NULL);
    struct sock_filter f[80];
    int n = 0;
    const u64 gate = (u64)sim_gate;
#define LOAD(off) f[n++] = (struct sock_filter)BPF_STMT(BPF_LD | BPF_W | BPF_ABS, off)
#define ELSE(v, skip) f[n++] = (struct sock_filter)BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, v, 0, skip)
#define OK f[n++] = (struct sock_filter)BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW)
    LOAD(offsetof(struct seccomp_data, instruction_pointer)); ELSE((u32)gate, 3); LOAD(offsetof(struct seccomp_data, instruction_pointer) + 4); ELSE((u32)(gate >> 32), 1); OK;
    LOAD(offsetof(struct seccomp_data, nr));
    for (int i = 0; i < COUNT(fine); i++) { ELSE((u32)fine[i], 1); OK; }
    ELSE(SYS_prctl, 3); LOAD(offsetof(struct seccomp_data, args)); ELSE(0x53564d41, 1); OK; // libc gives the stacks of threads a name
    LOAD(offsetof(struct seccomp_data, nr));
    ELSE(SYS_write, 5); LOAD(offsetof(struct seccomp_data, args)); ELSE(1, 1); OK; ELSE(2, 1); OK; // the log, and what is said on the terminal
    f[n++] = (struct sock_filter)BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_TRAP);
    struct sock_fprog p = {(unsigned short)n, f};
    if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) || prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &p)) sim_bug("no seccomp here");
}
