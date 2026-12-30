// The world's memory, its chance, and its log
#include "sim.h"
#include "person.h"
#include <stdio.h>
#include "real.h"
#include <sys/syscall.h>

World *W;
const char *const FAULTS[F_KINDS] = {"none", "killed", "power cut", "disk full", "disk slow", "no network", "broken before", "broken within", "broken after", "broken, and done later",
                                     "answer cut", "no answer", "half done", "busy"};

// ── Memory ──────────────────────────────────────────────────────
// Sizes are powers of two; what is freed waits for the next of its size
typedef struct { u64 next; u32 cls, magic; } Block;
void *w_alloc(size_t n) {
    int c = 4;
    while (((size_t)1 << c) < n) c++;
    Block *b;
    if (W->free[c]) { b = (Block *)W->free[c]; W->free[c] = b->next; }
    else {
        b = (Block *)((u8 *)W + W->heap);
        W->heap += sizeof(Block) + ((size_t)1 << c);
        if (W->heap > (u64)WORLD_MB << 20) sim_bug("the world has no memory left");
    }
    *b = (Block){0, (u32)c, 0xB10C};
    return memset(b + 1, 0, (size_t)1 << c);
}
void w_free(void *p) {
    if (!p) return;
    Block *b = (Block *)p - 1;
    if (b->magic != 0xB10C) sim_bug("something is freed that is no block");
    b->magic = 0, b->next = W->free[b->cls], W->free[b->cls] = (u64)b;
}
void *w_grow(void *p, size_t n) {
    size_t had = p ? (size_t)1 << ((Block *)p - 1)->cls : 0;
    if (n <= had) return p;
    void *q = w_alloc(n);
    if (p) memcpy(q, p, had);
    w_free(p);
    return q;
}
char *w_dup(const char *s) { return s ? strcpy(w_alloc(strlen(s) + 1), s) : NULL; }
void bytes_add(Bytes *b, const void *p, size_t n) {
    if (b->n + n + 1 > b->cap) { b->cap = MAX(b->n + n + 1, b->cap * 2); b->p = w_grow(b->p, b->cap); }
    if (n) memcpy(b->p + b->n, p, n);
    b->n += n;
    b->p[b->n] = 0;
}
void bytes_set(Bytes *b, const void *p, size_t n) { b->n = 0; bytes_add(b, p, n); }
void bytes_free(Bytes *b) { w_free(b->p); *b = (Bytes){0}; }

// ── Chance ──────────────────────────────────────────────────────
u64 dice64(Stream s) { // splitmix64
    u64 z = W->chance[s] += 0x9E3779B97F4A7C15u;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9u;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBu;
    return z ^ (z >> 31);
}
int dice(Stream s, int n) { return n > 1 ? (int)(dice64(s) % (u64)n) : 0; }
bool chance(Stream s, double p) { return p > 0 && (double)(dice64(s) >> 11) * 0x1p-53 < p; }
double between(Stream s, double a, double b) { return a + (b - a) * (double)(dice64(s) >> 11) * 0x1p-53; }

// ── The log ─────────────────────────────────────────────────────
static void mix(u64 v) { W->hash = (W->hash ^ v) * 0xff51afd7ed558ccdu, W->hash ^= W->hash >> 32; }
void step(const char *what, i64 a, i64 b) {
    W->steps++;
    u64 w = 0;
    for (int i = 0; i < 8 && what[i]; i++) w |= (u64)(u8)what[i] << 8 * i;
    mix(w), mix((u64)W->now), mix((u64)a), mix((u64)b ^ (u64)thread_no() << 56);
    if (W->loud) say("%s %lld %lld", what, (long long)a, (long long)b);
}
static void out(const char *s, size_t n) { while (n) { ssize_t r = sim_syscall(SYS_write, 1, (long)s, (long)n, 0, 0, 0); if (r <= 0) break; s += r, n -= (size_t)r; } }
void say(const char *fmt, ...) {
    if (!W->loud) return;
    char line[1400];
    int n = snprintf(line, sizeof line, "%12.6f %d.%d ", (double)W->now / 1e9, W->life, thread_no());
    va_list ap;
    va_start(ap, fmt);
    n += vsnprintf(line + n, sizeof line - (size_t)n - 1, fmt, ap);
    va_end(ap);
    n = MIN(n, (int)sizeof line - 2);
    for (int i = 0; i < n; i++) if ((u8)line[i] < 32) line[i] = ' ';
    line[n++] = '\n';
    out(line, (size_t)n);
}
static bool is_known(const char *what) { // a line of known.txt: parts that stand in it in this order, with * between
    for (const char *l = W->known; l && *l;) {
        size_t n = strcspn(l, "\n");
        const char *at = what;
        bool is = n && *l != '#';
        for (const char *p = l; is && p < l + n;) {
            size_t k = strcspn(p, "*\n");
            char part[300];
            snprintf(part, sizeof part, "%.*s", (int)MIN(k, sizeof part - 1), p);
            at = strstr(at, part);
            if (!at) is = false; else at += k;
            p += k + 1;
        }
        if (is) return true;
        l += n + (l[n] != 0);
    }
    return false;
}
static const char *const CUT[FS_COUNT] = {" [after a power cut, ext4]", " [after a power cut, btrfs]", " [after a power cut, POSIX]"};
void wrong(const char *fmt, ...) {
    char s[1400];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(s, sizeof s, fmt, ap);
    va_end(ap);
    n = MIN(n, (int)sizeof s - 1);
    if (!setting_up) snprintf(s + n, sizeof s - (size_t)n, "%s%s%s", W->met[F_CUT] ? CUT[W->mood.fs] : W->met[F_KILL] ? " [after it was killed]" : "", W->met[F_FULL] ? " [the disk was full]" : "", W->met[F_SLOW] ? " [the disk was slow]" : "");
    if (is_known(s)) {
        W->knowns++;
        snprintf(W->known_what, sizeof W->known_what, "%.290s", s);
        say("KNOWN %s", s);
        return;
    }
    if (!W->failed[0]) {
        memcpy(W->failed, s, sizeof s);
        snprintf(W->failed_at, sizeof W->failed_at, "life %d, %.3f s, effect %d, step %llu", W->life, (double)W->now / 1e9, W->effects, (unsigned long long)W->steps);
        say("WRONG %s", W->failed);
    }
    if (sim_on) life_ends(END_WRONG);
}
void sim_bug(const char *fmt, ...) {
    char s[1200];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(s, sizeof s, fmt, ap);
    va_end(ap);
    n = MIN(n, (int)sizeof s - 1);
    out("sim: ", 5), out(s, (size_t)n), out("\n", 1);
    if (W) snprintf(W->failed, sizeof W->failed, "the simulator: %s", s);
    if (sim_on) life_ends(END_BUG);
    _exit(END_BUG);
}
