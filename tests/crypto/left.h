// Finds what a function leaves behind: runs it on a stack of its own, then looks through that stack, and through every
// block of memory when it is given back, for pieces of the secrets it was told about. Eight bytes in a row are a piece,
// also with the bytes turned round as SHA-2 and the big numbers hold them, and as HMAC's pads.
#pragma once
#include "base/base.h"
#include <dlfcn.h>
#include <malloc.h>
#include <sys/syscall.h>
#include <ucontext.h>
#include <unistd.h>

enum { LEFT_STACK = 1 << 20, LEFT_TABLE = 1 << 16, LEFT_NAMES = 400 };
static struct { u64 key; short name; int at; const char *how; } left_table[LEFT_TABLE];
static char left_names[LEFT_NAMES][24];
static struct { u8 b[64]; size_t n; } left_random[LEFT_NAMES]; // what the kernel gave
static int left_n, left_randoms, left_bad, left_cases;
static bool left_on; // a case is running
static int left_heap_hits, left_heap_name, left_heap_at;
static size_t left_heap_size;

static u64 left_word(const u8 *p) { u64 v; memcpy(&v, p, 8); return v; }
static void left_put(u64 v, int name, int at, const char *how) {
    u8 b[8];
    int kinds = 0;
    memcpy(b, &v, 8);
    for (int i = 0; i < 8; i++) { bool seen = false; for (int k = 0; k < i; k++) seen |= b[k] == b[i]; kinds += !seen; }
    if (kinds < 5) return; // might stand there by chance
    for (u32 h = (u32)((v * 0x9E3779B97F4A7C15u) >> 48);; h = (h + 1) % LEFT_TABLE) {
        if (left_table[h].how && left_table[h].name >= 0 && left_table[h].key != v) continue;
        if (!left_table[h].how || left_table[h].name < 0) { left_table[h].key = v; left_table[h].name = (short)name; left_table[h].at = at; left_table[h].how = how; }
        return;
    }
}
static int left_find(const u8 *p) {
    const u64 v = left_word(p);
    for (u32 h = (u32)((v * 0x9E3779B97F4A7C15u) >> 48); left_table[h].how; h = (h + 1) % LEFT_TABLE) if (left_table[h].key == v && left_table[h].name >= 0) return (int)h;
    return -1;
}
UNUSED static void left_forget(void) { memset(left_table, 0, sizeof left_table); left_n = left_randoms = 0; }
UNUSED static void left_secret(const char *name, const void *p, size_t n) { // whatever may not stay
    const u8 *s = p;
    if (left_n == LEFT_NAMES) die("too many secrets");
    regs_wipe(); // whoever tells us has just made it, and the snprintf below would put what is left of that on our own stack
    snprintf(left_names[left_n], sizeof *left_names, "%s", name);
    u8 all[4096] = {0};
    n = MIN(n, sizeof all);
    memcpy(all, s, n);
    for (size_t at = 0; at + 8 <= n; at += at + 16 <= n || at + 8 == n ? 8 : n - 8 - at) {
        u64 v = left_word(all + at), r = __builtin_bswap64(v), h = r >> 32 | r << 32; // h: two words of 32 bits, each turned round
        const u64 o = 0x5C5C5C5C5C5C5C5C, i = 0x3636363636363636;
        left_put(v, left_n, (int)at, "");
        left_put(r, left_n, (int)at, "turned, ");
        left_put(h, left_n, (int)at, "turned by fours, ");
        left_put(v ^ o, left_n, (int)at, "outer pad, "); left_put(v ^ i, left_n, (int)at, "inner pad, ");
        left_put(r ^ o, left_n, (int)at, "outer pad, turned, "); left_put(r ^ i, left_n, (int)at, "inner pad, turned, ");
        left_put(h ^ o, left_n, (int)at, "outer pad, turned by fours, "); left_put(h ^ i, left_n, (int)at, "inner pad, turned by fours, ");
    }
    explicit_bzero(all, sizeof all);
    regs_wipe();
    left_n++;
}

#ifdef __SANITIZE_ADDRESS__ // it has a malloc and a stack of its own: the functions run, and nobody looks
static u64 left_dice, UNUSED left_seed = 1;
static bool left_thrown;
ssize_t getrandom(void *p, size_t n, unsigned flags) {
    if (!left_thrown) return syscall(SYS_getrandom, p, n, flags);
    for (size_t i = 0; i < n; i++) left_dice = left_dice * 6364136223846793005u + 1442695040888963407u, ((u8 *)p)[i] = (u8)(left_dice >> 56);
    return (ssize_t)n;
}
UNUSED static void left_same_dice(void (*fn)(void)) { left_thrown = true, left_dice = left_seed; fn(); left_thrown = false; }
static void left_case(const char *what, void (*fn)(void), const Buf *out) { (void)what; (void)out; (void)left_find; (void)left_random; fn(); left_cases++; }
UNUSED static void left_differs(const char *what, void (*fn)(void), void (*be)(int which), const Buf *open) { (void)what; (void)open; be(0); left_same_dice(fn); left_cases++; }
UNUSED static void left_empty(const char *what, void (*fn)(void), size_t below) { (void)what; (void)below; fn(); left_cases++; }
#else
// ── Memory that is given back ───────────────────────────────────
void __libc_free(void *);
void *__libc_malloc(size_t);
enum { LEFT_LOG = 1 << 22 };
static u8 *left_log; // left_differs: all that is given back, one after the other
static size_t left_logged;
static u64 left_dice, UNUSED left_seed = 1; // the kernel's random numbers there: the same in every run with the same seed
static void left_look(const void *p) {
    if (left_log && p) {
        const size_t m = malloc_usable_size((void *)p);
        if (m > LEFT_LOG - left_logged) die("more memory is given back than left_differs can look at");
        memcpy(left_log + left_logged, p, m), left_logged += m;
    }
    if (!left_on || !p) return;
    const size_t n = malloc_usable_size((void *)p);
    for (size_t i = 0; i + 8 <= n; i++) {
        const int h = left_find((const u8 *)p + i);
        if (h >= 0) { if (!left_heap_hits++) left_heap_name = h, left_heap_at = (int)i, left_heap_size = n; i += 7; }
    }
}
void free(void *p) { left_look(p); __libc_free(p); }
void *malloc(size_t n) { // what an earlier one has left there was looked at when it was given back
    void *p = __libc_malloc(n);
    if (left_log && p) memset(p, 0, malloc_usable_size(p));
    return p;
}
void *realloc(void *p, size_t n) { // always moves
    if (!p) return malloc(n);
    void *q = malloc(n);
    if (q) { memcpy(q, p, MIN(n, malloc_usable_size(p))); free(p); }
    return q;
}
ssize_t getrandom(void *p, size_t n, unsigned flags) {
    if (left_log) { for (size_t i = 0; i < n; i++) left_dice = left_dice * 6364136223846793005u + 1442695040888963407u, ((u8 *)p)[i] = (u8)(left_dice >> 56); return (ssize_t)n; }
    const ssize_t r = syscall(SYS_getrandom, p, n, flags);
    if (left_on && r > 12 && r <= 64 && left_randoms < LEFT_NAMES) { memcpy(left_random[left_randoms].b, p, (size_t)r); left_random[left_randoms++].n = (size_t)r; }
    return r;
}

// ── One case ────────────────────────────────────────────────────
static ucontext_t left_main, left_there;
static void (*left_fn)(void);
static u8 left_regs[32 * 64]; // what the function leaves in the registers, all that it need not restore: whoever saves them next puts it on the stack. See regs_wipe
static int left_wide UNUSED; // 1: the vectors have 32 bytes, 2: and there are 32 of them, of 64
static void left_enter(void) {
    regs_wipe(); // what is there is not from the function
    left_fn();
#if defined __aarch64__ // x19 is not one of them. Of v8 to v15 the lower half belongs to whoever called; it does no harm to look
    register u8 *at __asm__("x19") = left_regs;
    __asm__ volatile("stp x0, x1, [%0]\n stp x2, x3, [%0, #16]\n stp x4, x5, [%0, #32]\n stp x6, x7, [%0, #48]\n stp x8, x9, [%0, #64]\n stp x10, x11, [%0, #80]\n"
                     "stp x12, x13, [%0, #96]\n stp x14, x15, [%0, #112]\n stp x16, x17, [%0, #128]\n str x18, [%0, #144]\n"
                     "stp q0, q1, [%0, #160]\n stp q2, q3, [%0, #192]\n stp q4, q5, [%0, #224]\n stp q6, q7, [%0, #256]\n stp q8, q9, [%0, #288]\n stp q10, q11, [%0, #320]\n"
                     "stp q12, q13, [%0, #352]\n stp q14, q15, [%0, #384]\n stp q16, q17, [%0, #416]\n stp q18, q19, [%0, #448]\n stp q20, q21, [%0, #480]\n stp q22, q23, [%0, #512]\n"
                     "stp q24, q25, [%0, #544]\n stp q26, q27, [%0, #576]\n stp q28, q29, [%0, #608]\n stp q30, q31, [%0, #640]" : : "r"(at) : "memory");
#elif defined __x86_64__
    __asm__ volatile("movq %%rax, (%0)\n movq %%rcx, 8(%0)\n movq %%rdx, 16(%0)\n movq %%rsi, 24(%0)\n movq %%rdi, 32(%0)\n movq %%r8, 40(%0)\n movq %%r9, 48(%0)\n movq %%r10, 56(%0)\n movq %%r11, 64(%0)\n"
                     ".irp n,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15\n movups %%xmm\\n, 128+16*\\n(%0)\n .endr" : : "b"(left_regs) : "memory");
    if (left_wide > 0) __asm__ volatile(".irp n,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15\n vmovups %%ymm\\n, 384+32*\\n(%0)\n .endr" : : "b"(left_regs) : "memory");
    if (left_wide > 1) __asm__ volatile(".irp n,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31\n vmovups %%zmm\\n, 896-1024+64*\\n(%0)\n .endr" : : "b"(left_regs) : "memory");
#endif
}
static void left_run(void (*fn)(void), u8 *stack) {
    memset(stack, 0xEE, LEFT_STACK);
    getcontext(&left_there);
    left_there.uc_stack = (stack_t){.ss_sp = stack, .ss_size = LEFT_STACK};
    left_there.uc_link = &left_main;
    left_fn = fn;
    makecontext(&left_there, left_enter, 0);
    swapcontext(&left_main, &left_there);
}
// out: what everybody may see. What the kernel gave and is not in there is a secret as well
UNUSED static void left_case(const char *what, void (*fn)(void), const Buf *out) {
    static u8 *stack;
    if (!stack) stack = __libc_malloc(LEFT_STACK);
#ifdef __x86_64__
    left_wide = __builtin_cpu_supports("avx512f") ? 2 : __builtin_cpu_supports("avx") ? 1 : 0;
#endif
    left_run(fn, stack); // once for the linker, which looks up names at the first call and saves registers on the stack
    left_randoms = 0;
    left_heap_hits = 0;
    left_on = true;
    left_run(fn, stack);
    left_on = false;
    const int told = left_n;
    for (int i = 0; i < left_randoms; i++) {
        const u8 *b = left_random[i].b;
        const size_t n = left_random[i].n;
        if (out && out->n && memmem(out->p, out->n, b, MIN(n, (size_t)12))) continue;
        char name[24];
        snprintf(name, sizeof name, "random %d (%zu)", i, n);
        left_secret(name, b, n);
    }
    int hits = 0, first = -1;
    size_t at = 0;
    for (size_t i = 0; i + 8 <= LEFT_STACK; i++) {
        const int h = left_find(stack + i);
        if (h < 0) continue;
        if (getenv("LEFT_ALL")) printf("    stack, %zu deep: %s%s + %d\n", LEFT_STACK - i, left_table[h].how, left_names[left_table[h].name], left_table[h].at);
        if (!hits++) first = h, at = LEFT_STACK - i;
        i += 7;
    }
    int in_regs = -1;
    for (size_t i = 0; i + 8 <= sizeof left_regs && in_regs < 0; i++) in_regs = left_find(left_regs + i);
    left_cases++;
    if (hits || left_heap_hits || in_regs >= 0) left_bad++;
    if (in_regs >= 0) printf("%s: left in the registers: %s%s + %d\n", what, left_table[in_regs].how, left_names[left_table[in_regs].name], left_table[in_regs].at);
    if (hits) printf("%s: %d pieces left on the stack, the first %zu deep: %s%s + %d\n", what, hits, at, left_table[first].how, left_names[left_table[first].name], left_table[first].at);
    if (left_heap_hits) printf("%s: %d pieces in memory given back, the first in a block of %zu at %d: %s%s + %d\n", what, left_heap_hits, left_heap_size, left_heap_at,
                               left_table[left_heap_name].how, left_names[left_table[left_heap_name].name], left_table[left_heap_name].at);
    if (told != left_n) { // the random ones belong to this case only: begin the table anew is up to whoever told us
        for (int h = 0; h < LEFT_TABLE; h++) if (left_table[h].how && left_table[h].name >= told) left_table[h].name = -1;
        left_n = told;
    }
}
// For a function that is CLEAN with so much below it: there is nothing at all, whatever it was. The part on top is that of fn itself, which is not: LEFT_TOP bytes, and
// what it has there left_case has to look at. Deeper than it says stand only the addresses with which the wiping itself, and that of the functions inside, went on
enum { LEFT_TOP = 256 };
static bool left_address(const void *at) { // where a function goes on, or a place on the stack
    u64 v;
    Dl_info of;
    memcpy(&v, at, 8);
#ifdef __aarch64__
    if (v != 0xEEEEEEEEEEEEEEEE) v &= 0xFFFFFFFFFFFF; // above it is the signature of a return address (-mbranch-protection)
#endif
    return !v || v == 0xEEEEEEEEEEEEEEEE || (v >= (u64)left_there.uc_stack.ss_sp && v < (u64)left_there.uc_stack.ss_sp + LEFT_STACK) || dladdr((void *)v, &of);
}
UNUSED static void left_empty(const char *what, void (*fn)(void), size_t below) {
    static u8 *stack;
    if (!stack) stack = __libc_malloc(LEFT_STACK);
    size_t n = 0, first = 0, deeper = 0;
    left_run(fn, stack);
    left_run(fn, stack);
    for (size_t deep = LEFT_STACK; deep > LEFT_TOP; deep--) {
        const u8 b = stack[LEFT_STACK - deep];
        if (b == 0xEE || !b) continue;
        if (deep > below) { deeper += !left_address(stack + ((LEFT_STACK - deep) & ~(size_t)7)); continue; }
        if (getenv("LEFT_ALL")) printf("    %zu deep: %02x\n", deep, b);
        if (!n++) first = deep;
    }
    left_cases++;
    if (n || deeper) left_bad++;
    if (n) printf("%s: %zu bytes on the stack that nobody has wiped, the first %zu deep\n", what, n, first);
    if (deeper) printf("%s: it has been deeper than the %zu bytes that are wiped (%zu bytes there)\n", what, below, deeper);
}

// ── What depends on a secret, without knowing it ────────────────
// left_case finds what it was told about, in pieces of eight bytes. This finds everything: the function runs with one secret and with another, each four times, and all
// else is the same. A byte on its stack, in the registers or in memory given back that is the same for the same secret and another for the other one is made of it:
// half a block, a subkey, a sum, whatever the compiler has put there. be(0), be(1): sets the one or the other. open: what everybody may see of it then
UNUSED static void left_same_dice(void (*fn)(void)) { static u8 log[LEFT_LOG]; left_log = log, left_logged = 0, left_dice = left_seed; fn(); left_log = NULL; } // to know beforehand what comes out
UNUSED static void left_differs(const char *what, void (*fn)(void), void (*be)(int which), const Buf *open) {
    enum { ALL = LEFT_STACK + sizeof left_regs + LEFT_LOG, RUNS = 8 };
    static const volatile u8 order[2 + RUNS] = {0, 1, 0, 1, 1, 0, 1, 0, 0, 1}; // no rhythm of twos or threes: what comes back with one, like the place of a block of memory, is not taken for the secret. The first two are for names that are looked up, and memory that finds its places
    static u8 *stack, *seen[RUNS];
    static Buf told[2];
    size_t logged = 0, n = 0, first = 0;
    if (!stack) { stack = __libc_malloc(LEFT_STACK); for (int i = 0; i < RUNS; i++) seen[i] = __libc_malloc(ALL); }
#ifdef __x86_64__
    left_wide = __builtin_cpu_supports("avx512f") ? 2 : __builtin_cpu_supports("avx") ? 1 : 0;
#endif
    for (int run = -2; run < RUNS; run++) {
        const int at = MAX(run, 0);
        be(order[run + 2]); // which one it is stands in no register of ours afterwards, or the function would save it on its stack
        memset(seen[at] + LEFT_STACK, 0, sizeof left_regs + LEFT_LOG);
        left_log = seen[at] + LEFT_STACK + sizeof left_regs, left_logged = 0, left_dice = left_seed;
        left_run(fn, stack);
        left_log = NULL, logged = MAX(run > 0 ? logged : 0, left_logged);
        memcpy(seen[at], stack, LEFT_STACK), memcpy(seen[at] + LEFT_STACK, left_regs, sizeof left_regs);
        Buf *of = &told[order[run + 2]];
        of->n = 0;
        if (open && open->n) buf_add(of, open->p, open->n);
    }
    const u8 *a = seen[0], *b = seen[1];
    const size_t all = LEFT_STACK + sizeof left_regs + logged;
    for (size_t i = 0; i < all; i++) {
        bool same = a[i] != b[i];
        for (int run = 2; same && run < RUNS; run++) same = seen[run][i] == (order[run + 2] ? b : a)[i];
        if (!same) continue;
        bool known = false; // eight bytes around it are open
        for (size_t k = i < 7 ? 0 : i - 7; !known && k <= i && k + 8 <= all && told[0].n; k++) known = memmem(told[0].p, told[0].n, a + k, 8) && memmem(told[1].p, told[1].n, b + k, 8);
        if (known) continue;
        if (getenv("LEFT_ALL")) printf("    %s %zu: %02x, %02x\n", i < LEFT_STACK ? "stack, deep" : i < LEFT_STACK + sizeof left_regs ? "registers" : "given back", i < LEFT_STACK ? LEFT_STACK - i : i < LEFT_STACK + sizeof left_regs ? i - LEFT_STACK : i - LEFT_STACK - sizeof left_regs, a[i], b[i]);
        if (!n++) first = i;
    }
    left_cases++;
    if (!n) return;
    left_bad++;
    if (first < LEFT_STACK) printf("%s: %zu bytes that depend on the secret, the first %zu deep on the stack\n", what, n, LEFT_STACK - first);
    else printf("%s: %zu bytes that depend on the secret, the first %s, %zu\n", what, n, first < LEFT_STACK + sizeof left_regs ? "in the registers" : "in memory given back", first - LEFT_STACK - (first < LEFT_STACK + sizeof left_regs ? 0 : sizeof left_regs));
}
#endif
