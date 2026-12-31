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
static void left_forget(void) { memset(left_table, 0, sizeof left_table); left_n = left_randoms = 0; }
static void left_secret(const char *name, const void *p, size_t n) { // whatever may not stay
    const u8 *s = p;
    if (left_n == LEFT_NAMES) die("too many secrets");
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
    left_n++;
}

#ifdef __SANITIZE_ADDRESS__ // it has a malloc and a stack of its own: the functions run, and nobody looks
static void left_case(const char *what, void (*fn)(void), const Buf *out) { (void)what; (void)out; (void)left_find; (void)left_random; fn(); left_cases++; }
#else
// ── Memory that is given back ───────────────────────────────────
void __libc_free(void *);
void *__libc_malloc(size_t);
static void left_look(const void *p) {
    if (!left_on || !p) return;
    const size_t n = malloc_usable_size((void *)p);
    for (size_t i = 0; i + 8 <= n; i++) {
        const int h = left_find((const u8 *)p + i);
        if (h >= 0) { if (!left_heap_hits++) left_heap_name = h, left_heap_at = (int)i, left_heap_size = n; i += 7; }
    }
}
void free(void *p) { left_look(p); __libc_free(p); }
void *realloc(void *p, size_t n) { // always moves
    if (!p) return __libc_malloc(n);
    void *q = __libc_malloc(n);
    if (q) { memcpy(q, p, MIN(n, malloc_usable_size(p))); free(p); }
    return q;
}
ssize_t getrandom(void *p, size_t n, unsigned flags) {
    const ssize_t r = syscall(SYS_getrandom, p, n, flags);
    if (left_on && r > 12 && r <= 64 && left_randoms < LEFT_NAMES) { memcpy(left_random[left_randoms].b, p, (size_t)r); left_random[left_randoms++].n = (size_t)r; }
    return r;
}

// ── One case ────────────────────────────────────────────────────
static ucontext_t left_main, left_there;
static void (*left_fn)(void);
static void left_enter(void) { left_fn(); }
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
static void left_case(const char *what, void (*fn)(void), const Buf *out) {
    static u8 *stack;
    if (!stack) stack = __libc_malloc(LEFT_STACK);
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
    left_cases++;
    if (hits || left_heap_hits) left_bad++;
    if (hits) printf("%s: %d pieces left on the stack, the first %zu deep: %s%s + %d\n", what, hits, at, left_table[first].how, left_names[left_table[first].name], left_table[first].at);
    if (left_heap_hits) printf("%s: %d pieces in memory given back, the first in a block of %zu at %d: %s%s + %d\n", what, left_heap_hits, left_heap_size, left_heap_at,
                               left_table[left_heap_name].how, left_names[left_table[left_heap_name].name], left_table[left_heap_name].at);
    if (told != left_n) { // the random ones belong to this case only: begin the table anew is up to whoever told us
        for (int h = 0; h < LEFT_TABLE; h++) if (left_table[h].how && left_table[h].name >= told) left_table[h].name = -1;
        left_n = told;
    }
}
#endif
