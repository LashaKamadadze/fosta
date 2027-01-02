#include "base/base.h"
#include <errno.h>
#include <fcntl.h>
#include <stdatomic.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <wctype.h>

void *xmalloc(size_t n) {
    void *p = malloc(n ? n : 1);
    if (!p) die("out of memory");
    return p;
}
void *xcalloc(size_t n, size_t size) {
    void *p = calloc(n ? n : 1, size ? size : 1);
    if (!p) die("out of memory");
    return p;
}
void *xrealloc(void *old, size_t n) {
    void *p = realloc(old, n ? n : 1);
    if (!p) die("out of memory");
    return p;
}
char *xstrndup(const char *s, size_t n) {
    char *p = xmalloc(n + 1);
    if (n) memcpy(p, s, n);
    p[n] = 0;
    return p;
}
char *xstrdup(const char *s) { return xstrndup(s ? s : "", s ? strlen(s) : 0); }

// ── Arena ───────────────────────────────────────────────────────
struct ArenaBlock { ArenaBlock *next; size_t used, cap; _Alignas(16) char data[]; };

void *arena_alloc(Arena *a, size_t n) {
    n = (n + 15) & ~(size_t)15;
    if (!a->head || a->head->used + n > a->head->cap) {
        size_t cap = MAX(a->head ? a->head->cap * 2 : 16384, n);
        ArenaBlock *b = xmalloc(sizeof *b + cap);
        *b = (ArenaBlock){.next = a->head, .cap = cap};
        a->head = b;
    }
    void *p = a->head->data + a->head->used;
    a->head->used += n;
    return memset(p, 0, n);
}
char *arena_strndup(Arena *a, const char *s, size_t n) {
    char *p = arena_alloc(a, n + 1);
    if (n) memcpy(p, s, n);
    return p;
}
char *arena_printf(Arena *a, const char *fmt, ...) {
    va_list ap, ap2;
    va_start(ap, fmt);
    va_copy(ap2, ap);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    char *p = arena_alloc(a, (size_t)n + 1);
    vsnprintf(p, (size_t)n + 1, fmt, ap2);
    va_end(ap2);
    return p;
}
const char *arena_clip(Arena *a, const char *s, size_t n) {
    if (!s || strlen(s) <= n) return s;
    n -= strlen("…");
    while (n && ((u8)s[n] & 0xC0) == 0x80) n--;
    return arena_printf(a, "%.*s…", (int)n, s);
}
void arena_reset(Arena *a) {
    if (!a->head) return;
    ArenaBlock *b = a->head->next;
    if (a->secret) explicit_bzero(a->head->data, a->head->used), regs_wipe();
    while (b) { ArenaBlock *next = b->next; if (a->secret) explicit_bzero(b->data, b->used), regs_wipe(); free(b); b = next; }
    a->head->next = NULL;
    a->head->used = 0;
}
void arena_free(Arena *a) {
    arena_reset(a);
    free(a->head);
    a->head = NULL;
}

// ── Buffer ──────────────────────────────────────────────────────
// All that a function may leave behind; of v8 to v15 that is the upper half
__attribute__((noinline)) void regs_wipe(void) {
#if defined __aarch64__
    __asm__ volatile("movi v0.2d, #0\n movi v1.2d, #0\n movi v2.2d, #0\n movi v3.2d, #0\n movi v4.2d, #0\n movi v5.2d, #0\n movi v6.2d, #0\n movi v7.2d, #0\n"
                     "mov v8.d[1], xzr\n mov v9.d[1], xzr\n mov v10.d[1], xzr\n mov v11.d[1], xzr\n mov v12.d[1], xzr\n mov v13.d[1], xzr\n mov v14.d[1], xzr\n mov v15.d[1], xzr\n"
                     "movi v16.2d, #0\n movi v17.2d, #0\n movi v18.2d, #0\n movi v19.2d, #0\n movi v20.2d, #0\n movi v21.2d, #0\n movi v22.2d, #0\n movi v23.2d, #0\n"
                     "movi v24.2d, #0\n movi v25.2d, #0\n movi v26.2d, #0\n movi v27.2d, #0\n movi v28.2d, #0\n movi v29.2d, #0\n movi v30.2d, #0\n movi v31.2d, #0\n"
                     "mov x0, #0\n mov x1, #0\n mov x2, #0\n mov x3, #0\n mov x4, #0\n mov x5, #0\n mov x6, #0\n mov x7, #0\n mov x8, #0\n"
                     "mov x9, #0\n mov x10, #0\n mov x11, #0\n mov x12, #0\n mov x13, #0\n mov x14, #0\n mov x15, #0\n mov x16, #0\n mov x17, #0\n mov x18, #0"
                     : : : "v0", "v1", "v2", "v3", "v4", "v5", "v6", "v7", "v16", "v17", "v18", "v19", "v20", "v21", "v22", "v23", "v24", "v25", "v26", "v27", "v28", "v29", "v30", "v31",
                       "x0", "x1", "x2", "x3", "x4", "x5", "x6", "x7", "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "x18");
#elif defined __x86_64__
    #define XMM "xmm0", "xmm1", "xmm2", "xmm3", "xmm4", "xmm5", "xmm6", "xmm7", "xmm8", "xmm9", "xmm10", "xmm11", "xmm12", "xmm13", "xmm14", "xmm15"
    if (__builtin_cpu_supports("avx512vl")) // memcpy takes these where it can
        __asm__ volatile(".irp n,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31\n vpxorq %%xmm\\n, %%xmm\\n, %%xmm\\n\n .endr" : : : "memory");
    if (__builtin_cpu_supports("avx")) __asm__ volatile("vzeroall" : : : XMM);
    else __asm__ volatile(".irp n,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15\n pxor %%xmm\\n, %%xmm\\n\n .endr" : : : XMM);
    __asm__ volatile("xorl %%eax, %%eax\n xorl %%ecx, %%ecx\n xorl %%edx, %%edx\n xorl %%esi, %%esi\n xorl %%edi, %%edi\n xorl %%r8d, %%r8d\n xorl %%r9d, %%r9d\n xorl %%r10d, %%r10d\n xorl %%r11d, %%r11d"
                     : : : "rax", "rcx", "rdx", "rsi", "rdi", "r8", "r9", "r10", "r11", "cc");
#endif
}
static void buf_room(Buf *b, size_t more) {
    if (b->n + more + 1 <= b->cap) return;
    const size_t had = b->cap;
    b->cap = MAX(b->cap * 2, b->n + more + 64);
    if (!b->secret || !b->p) { b->p = xrealloc(b->p, b->cap); return; }
    char *p = xmalloc(b->cap); // realloc would leave the old place as it was
    memcpy(p, b->p, MIN(had, b->n + 1));
    explicit_bzero(b->p, had);
    regs_wipe();
    free(b->p);
    b->p = p;
}
void buf_add(Buf *b, const void *p, size_t n) {
    buf_room(b, n);
    if (n) memcpy(b->p + b->n, p, n);
    if (b->secret) regs_wipe();
    b->n += n;
    b->p[b->n] = 0;
}
void buf_str(Buf *b, const char *s) { if (s) buf_add(b, s, strlen(s)); }
void buf_ch(Buf *b, char c) { // letters come one by one, and very many
    if (b->n + 2 > b->cap) buf_room(b, 1);
    b->p[b->n++] = c;
    b->p[b->n] = 0;
}
void buf_fmt(Buf *b, const char *fmt, ...) {
    va_list ap;
    buf_room(b, 40); // mostly it is a number, and fits at once
    const size_t left = b->cap - b->n;
    va_start(ap, fmt);
    const int n = vsnprintf(b->p + b->n, left, fmt, ap);
    va_end(ap);
    if ((size_t)n >= left) {
        buf_room(b, (size_t)n);
        va_start(ap, fmt);
        vsnprintf(b->p + b->n, (size_t)n + 1, fmt, ap);
        va_end(ap);
    }
    b->n += (size_t)n;
}
void buf_utf8(Buf *b, u32 cp) {
    char t[4];
    buf_add(b, t, (size_t)utf8_put(t, cp));
}
void buf_free(Buf *b) {
    if (b->secret && b->p) explicit_bzero(b->p, b->cap), regs_wipe();
    free(b->p);
    *b = (Buf){.secret = b->secret};
}
void buf_drop(Buf *b, size_t n) {
    if (n >= b->n) { b->n = 0; if (b->p) b->p[0] = 0; return; }
    memmove(b->p, b->p + n, b->n - n + 1);
    b->n -= n;
}

// ── Strings ─────────────────────────────────────────────────────
static int lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
bool str_eq(const char *a, const char *b) { return !strcmp(a ? a : "", b ? b : ""); }
bool str_ieq(const char *a, const char *b) {
    a = a ? a : ""; b = b ? b : "";
    while (*a && lower((u8)*a) == lower((u8)*b)) a++, b++;
    return lower((u8)*a) == lower((u8)*b);
}
bool str_starts(const char *s, const char *p) { return s && !strncmp(s, p, strlen(p)); }
bool str_istarts(const char *s, const char *p) {
    if (!s) return false;
    while (*p) if (lower((u8)*s++) != lower((u8)*p++)) return false;
    return true;
}
bool str_ends(const char *s, const char *suffix) {
    size_t n = s ? strlen(s) : 0, m = strlen(suffix);
    return n >= m && !strcmp(s + n - m, suffix);
}
const char *str_ifind(const char *hay, const char *needle) {
    if (!hay || !needle) return NULL;
    if (!*needle) return hay;
    const char *hend = hay + strlen(hay), *nend = needle + strlen(needle);
    const char *n1 = needle;
    u32 first = cp_lower(utf8_next(&n1, nend));
    const char low = first < 0x80 ? (char)first : 0, high = low >= 'a' && low <= 'z' ? (char)(low - 32) : low; // no other character has one of ASCII as its small letter
    for (const char *h = hay; h < hend;) {
        if (low) while (h < hend && *h != low && *h != high) h++; // most of what is asked, and of most texts: thousands of them with every letter typed
        else while (h < hend && (u8)*h < 0x80) h++;
        if (h == hend) return NULL;
        const char *start = h;
        if (cp_lower(utf8_next(&h, hend)) != first) continue;
        const char *a = h, *b = n1;
        while (b < nend && a < hend && cp_lower(utf8_next(&a, hend)) == cp_lower(utf8_next(&(const char *){b}, nend)))
            utf8_next(&b, nend);
        if (b >= nend) return start;
    }
    return NULL;
}
u64 hash_bytes(const void *p, size_t n, u64 h) {
    const u8 *s = p;
    h ^= 0x9E3779B97F4A7C15u + n;
    while (n >= 8) {
        u64 v;
        memcpy(&v, s, 8);
        h = (h ^ v) * 0xff51afd7ed558ccdu;
        h ^= h >> 32;
        s += 8; n -= 8;
    }
    u64 v = 0;
    if (n) memcpy(&v, s, n);
    h = (h ^ v) * 0xc4ceb9fe1a85ec53u;
    return h ^ (h >> 29);
}
u64 hash_str(const char *s) { return hash_bytes(s ? s : "", s ? strlen(s) : 0, 1); }
int hex_value(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; }

// ── UTF-8 ───────────────────────────────────────────────────────
u32 utf8_next(const char **sp, const char *end) {
    const u8 *s = (const u8 *)*sp;
    size_t left = (size_t)(end - *sp);
    if (!left) return 0;
    u32 c = s[0];
    int need = c < 0x80 ? 0 : c >= 0xC2 && c < 0xE0 ? 1 : c >= 0xE0 && c < 0xF0 ? 2 : c >= 0xF0 && c < 0xF5 ? 3 : -1;
    if (need == 0) { *sp += 1; return c; }
    if (need < 0 || left <= (size_t)need) { *sp += 1; return 0xFFFD; }
    u32 cp = c & (0x3Fu >> need);
    for (int i = 1; i <= need; i++) {
        if ((s[i] & 0xC0) != 0x80) { *sp += 1; return 0xFFFD; }
        cp = cp << 6 | (s[i] & 0x3F);
    }
    if ((need == 2 && cp < 0x800) || (need == 3 && (cp < 0x10000 || cp > 0x10FFFF)) || (cp >= 0xD800 && cp < 0xE000)) {
        *sp += 1;
        return 0xFFFD;
    }
    *sp += need + 1;
    return cp;
}
int utf8_put(char *o, u32 c) {
    if (c < 0x80) { o[0] = (char)c; return 1; }
    if (c < 0x800) { o[0] = (char)(0xC0 | c >> 6); o[1] = (char)(0x80 | (c & 63)); return 2; }
    if (c > 0x10FFFF || (c >= 0xD800 && c < 0xE000)) c = 0xFFFD;
    if (c < 0x10000) {
        o[0] = (char)(0xE0 | c >> 12); o[1] = (char)(0x80 | (c >> 6 & 63)); o[2] = (char)(0x80 | (c & 63));
        return 3;
    }
    o[0] = (char)(0xF0 | c >> 18); o[1] = (char)(0x80 | (c >> 12 & 63));
    o[2] = (char)(0x80 | (c >> 6 & 63)); o[3] = (char)(0x80 | (c & 63));
    return 4;
}
int utf8_prev(const char *s, int i) {
    if (i <= 0) return 0;
    int k = i - 1;
    while (k > 0 && i - k < 4 && ((u8)s[k] & 0xC0) == 0x80) k--;
    return k;
}
int utf8_after(const char *s, int n, int i) {
    if (i >= n) return n;
    const char *p = s + i;
    utf8_next(&p, s + n);
    return (int)(p - s);
}
u32 cp_lower(u32 c) {
    if (c < 0x80) return c >= 'A' && c <= 'Z' ? c + 32 : c;
    if ((c >= 0xC0 && c <= 0xDE && c != 0xD7) || (c >= 0x391 && c <= 0x3A9) || (c >= 0x410 && c <= 0x42F)) return c + 32;
    if (c >= 0x400 && c <= 0x40F) return c + 80;
    if ((c >= 0x100 && c <= 0x137) || (c >= 0x14A && c <= 0x177) || (c >= 0x460 && c <= 0x481) || (c >= 0x1E00 && c <= 0x1EFF)) return c | 1;
    if ((c >= 0x139 && c <= 0x148) || (c >= 0x179 && c <= 0x17E)) return c & 1 ? c + 1 : c;
    if (c >= 0x1C90 && c <= 0x1CBF) return c - 0x1C90 + 0x10D0; // Georgian capitals
    return c;
}
bool cp_is_space(u32 c) {
    return c == ' ' || (c >= 9 && c <= 13) || c == 0xA0 || c == 0x1680 || (c >= 0x2000 && c <= 0x200A) ||
           c == 0x2028 || c == 0x2029 || c == 0x202F || c == 0x205F || c == 0x3000;
}
bool cp_ends_line(u32 c) { return c < 32 || (c >= 127 && c < 160) || c == 0x2028 || c == 0x2029; }
bool cp_turns(u32 c) { return (c >= 0x202A && c <= 0x202E) || (c >= 0x2066 && c <= 0x2069); }
char *str_line(char *s) {
    if (!s) return NULL;
    char *out = s;
    bool gap = false;
    for (const char *p = s, *end = s + strlen(s); p < end;) {
        const char *was = p;
        u32 c = utf8_next(&p, end);
        if (cp_ends_line(c)) { gap = true; continue; }
        if (cp_turns(c)) continue;
        if (gap && c != ' ' && out > s && out[-1] != ' ') *out++ = ' '; // there is room: something was left out before
        gap = false;
        while (was < p) *out++ = *was++;
    }
    *out = 0;
    return s;
}
bool cp_is_word(u32 c) {
    if (c < 0x80) return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_';
    return !cp_is_space(c) && !(c >= 0x2010 && c <= 0x206F) && !(c >= 0x3001 && c <= 0x3003) && c != 0xAB && c != 0xBB;
}

// ── Time ────────────────────────────────────────────────────────
double now_s(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec * 1e-9;
}
i64 time_parse_iso(const char *s) {
    struct tm t = {0};
    int used = 0;
    if (!s || sscanf(s, "%4d-%2d-%2dT%2d:%2d:%2d%n", &t.tm_year, &t.tm_mon, &t.tm_mday, &t.tm_hour, &t.tm_min, &t.tm_sec, &used) < 6) return 0;
    t.tm_year -= 1900;
    t.tm_mon -= 1;
    i64 v = timegm(&t);
    s += used;
    if (*s == '.') for (s++; *s >= '0' && *s <= '9'; s++) {}
    int h, m;
    if ((*s == '+' || *s == '-') && sscanf(s + 1, "%2d:%2d", &h, &m) == 2) v -= (*s == '+' ? 1 : -1) * (h * 3600 + m * 60);
    return v;
}
void time_iso(char out[24], i64 v) {
    time_t t = (time_t)CLAMP(v, -30610224000, 253402300799);
    struct tm tm;
    gmtime_r(&t, &tm);
    strftime(out, 24, "%Y-%m-%dT%H:%M:%SZ", &tm);
}

// ── Files ───────────────────────────────────────────────────────
static int open_plain(const char *path, struct stat *st) { // a pipe or a device under the name of a file would hold us up for good
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOCTTY);
    if (fd < 0) return -1;
    if (!fstat(fd, st) && S_ISREG(st->st_mode)) return fd;
    close(fd);
    errno = EINVAL;
    return -1;
}
Map map_file(const char *path) {
    Map m = {0};
    struct stat st;
    int fd = open_plain(path, &st);
    if (fd < 0) return m;
    if (st.st_size > 0) {
        void *p = mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
        if (p != MAP_FAILED) m = (Map){p, (size_t)st.st_size};
    }
    close(fd);
    return m;
}
void unmap(Map m) { if (m.p) munmap((void *)m.p, m.n); }
bool read_file(const char *path, Buf *out) {
    struct stat st;
    int fd = open_plain(path, &st);
    if (fd < 0) return false;
    char tmp[65536];
    ssize_t r;
    buf_add(out, "", 0); // an empty file is an empty text, not NULL
    while ((r = read(fd, tmp, sizeof tmp)) > 0) buf_add(out, tmp, (size_t)r);
    close(fd);
    if (out->secret) explicit_bzero(tmp, sizeof tmp), regs_wipe();
    return r == 0;
}
typedef struct { const char *path, *how; int mode, err, fd; FILE *f; bool ok; } Chosen;
static void chosen_new(void *user) { Chosen *c = user; c->fd = open(c->path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, c->mode); c->err = errno; }
static void chosen_named(void *user) { Chosen *c = user; c->ok = !rename(c->path, c->how); c->err = errno; }
static void chosen_gone(void *user) { Chosen *c = user; c->ok = !unlink(c->path) || errno == ENOENT; c->err = errno; }
static bool write_beside(const char *path, const void *p, size_t n, int mode, bool held, bool chosen) { // chosen: where the fence does not let us its name is made outside, and no more: what may take long, the bytes and the disk, is this thread's own, and nobody else waits for it
    static atomic_uint count; // two threads may write the same file
    char tmp[4096];
    if (snprintf(tmp, sizeof tmp, "%s.new%d-%u", path, (int)getpid(), atomic_fetch_add(&count, 1)) >= (int)sizeof tmp) return false;
    Chosen c = {.path = tmp, .how = path, .mode = mode};
    chosen_new(&c);
    const bool away = c.fd < 0 && c.err == EACCES && chosen;
    if (away) run_outside(chosen_new, &c);
    const int fd = c.fd;
    if (fd < 0) { errno = c.err; return false; }
    while (held && flock(fd, LOCK_EX) && errno == EINTR) {}
    const char *s = p;
    bool ok = true;
    while (n && ok) {
        ssize_t w = write(fd, s, n);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) ok = false;
        else s += w, n -= (size_t)w;
    }
    ok = ok && !fsync(fd);
    if (!held) ok = !close(fd) && ok;
    c.err = errno;
    if (ok && away) run_outside(chosen_named, &c), ok = c.ok; else if (ok) chosen_named(&c), ok = c.ok;
    const int why = c.err;
    if (!ok && away) run_outside(chosen_gone, &c); else if (!ok) unlink(tmp);
    if (held) close(fd);
    errno = why;
    return ok;
}
bool write_file(const char *path, const void *p, size_t n, int mode) { return write_beside(path, p, n, mode, false, false); }
bool write_file_held(const char *path, const void *p, size_t n, int mode) { return write_beside(path, p, n, mode, true, false); }
bool sync_path(const char *path) { // a file, or a directory: the names in it. What is not there is not missing
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return errno == ENOENT;
    const bool ok = !fsync(fd);
    const int why = errno; // the callers ask for it, and close may say something else
    close(fd);
    errno = why;
    return ok;
}
bool folders_sure(const char *dir, int n) {
    char at[4096];
    if (snprintf(at, sizeof at, "%s", dir) >= (int)sizeof at) return false;
    for (int i = 0; i < n && *at; i++) {
        if (!sync_path(at) && errno != EINVAL && errno != ENOTSUP && errno != ENOSYS) return false; // some file systems cannot
        char *slash = strrchr(at, '/');
        if (!slash) break;
        *slash = 0;
    }
    return true;
}
static void just_run(void (*fn)(void *), void *user) { fn(user); }
void (*run_outside)(void (*fn)(void *user), void *user) = just_run;
static void chosen_open(void *user) { Chosen *c = user; errno = 0; c->f = fopen(c->path, c->how); c->err = errno; }
static void chosen_dirs(void *user) { Chosen *c = user; errno = 0; c->ok = make_dirs(c->path); c->err = errno; }
bool write_chosen(const char *path, const void *p, size_t n, int mode) { return write_beside(path, p, n, mode, false, true); }
bool write_linked(const char *path, const void *p, size_t n, int mode) {
    struct stat st;
    char *real = realpath(path, NULL);
    const int why = errno;
    if (!real && !lstat(path, &st) && S_ISLNK(st.st_mode)) { errno = why; return false; } // as a folder that is mounted later: in its place there would be a file that knows nothing of what stands there
    const bool ok = real && !str_eq(real, path) ? write_chosen(real, p, n, mode) : write_file(path, p, n, mode);
    const int no = errno;
    free(real);
    errno = no;
    return ok;
}
int file_sure(const char *path, const void *p, size_t n, int mode) {
    char *real = realpath(path, NULL), dir[1200];
    const char *at = real ? real : path;
    snprintf(dir, sizeof dir, "%s", at);
    char *slash = strrchr(dir, '/');
    if (slash) *slash = 0;
    mode &= 0777;
    Chosen c = {.path = path};
    struct stat st;
    if (!p) { chosen_gone(&c); if (!c.ok && c.err == EACCES) run_outside(chosen_gone, &c); }
    else if (!real && !lstat(path, &st) && S_ISLNK(st.st_mode)) c.err = ENOENT; // see write_linked
    else c.ok = make_dirs_chosen(dir) && write_chosen(at, p, n, mode), c.err = errno;
    if (c.ok && slash && !sync_path(dir) && errno != EINVAL && errno != ENOTSUP && errno != ENOSYS) c.ok = false, c.err = errno; // its name as well
    free(real);
    return c.ok ? 0 : c.err ? c.err : EIO;
}
static void later_now(const char *path, const void *p, size_t n, int mode, FileDone done, void *user) { const int why = file_sure(path, p, n, mode); if (done) done(user, why); }
void (*file_later)(const char *path, const void *p, size_t n, int mode, FileDone done, void *user) = later_now;
bool (*late_read)(const char *path, Buf *out) = read_file;
FILE *open_chosen(const char *path, const char *mode) { Chosen c = {.path = path, .how = mode}; run_outside(chosen_open, &c); errno = c.err; return c.f; }
bool make_dirs_chosen(const char *path) { if (make_dirs(path)) return true; Chosen c = {.path = path}; run_outside(chosen_dirs, &c); errno = c.err; return c.ok; }
bool make_dirs(const char *path) {
    char t[4096];
    if (snprintf(t, sizeof t, "%s", path) >= (int)sizeof t) return false;
    for (char *s = t + 1; *s; s++)
        if (*s == '/') { *s = 0; mkdir(t, 0700); *s = '/'; }
    return !mkdir(t, 0700) || errno == EEXIST;
}
typedef struct Dirs { char d[3][1024]; struct Dirs *before; } Dirs; // config, data, cache
static _Atomic(const Dirs *) apart;
static _Thread_local const Dirs *stays_in;
static _Thread_local bool stays;
void dir_own(char out[1024], OwnDir which) {
    static const char *const names[][2] = {{"XDG_CONFIG_HOME", ".config"}, {"XDG_DATA_HOME", ".local/share"}, {"XDG_CACHE_HOME", ".cache"}};
    const char *e = getenv(names[which][0]), *home = getenv("HOME");
    if (e && *e == '/') snprintf(out, 1024, "%s/fosta", e);
    else snprintf(out, 1024, "%s/%s/fosta", home ? home : "/tmp", names[which][1]);
}
void dirs_apart(const char *root) {
    static const char *const names[] = {"config", "data", "cache"};
    Dirs *now = NULL;
    if (root) {
        static Dirs *all;
        now = xcalloc(1, sizeof *now); // never freed: threads may still be in there
        now->before = all, all = now;
        for (int i = 0; i < 3; i++) snprintf(now->d[i], sizeof now->d[i], "%.1000s/%s", root, names[i]), make_dirs(now->d[i]);
    }
    atomic_store(&apart, now);
    stays = false; // a thread that could not be started was run here
}
const void *dirs_here(void) { return stays ? stays_in : atomic_load(&apart); }
void dirs_stay(const void *here) { stays = true, stays_in = here; }
static const char *dir_of(char *own, OwnDir which) {
    const Dirs *other = dirs_here();
    if (other) return other->d[which];
    if (!*own) dir_own(own, which), make_dirs(own);
    return own;
}
const char *dir_config(void) { static char d[1024]; return dir_of(d, DIR_CONFIG); }
const char *dir_data(void) { static char d[1024]; return dir_of(d, DIR_DATA); }
const char *dir_cache(void) { static char d[1024]; return dir_of(d, DIR_CACHE); }

void random_bytes(void *p, size_t n) {
    u8 *s = p;
    while (n) {
        ssize_t r = getrandom(s, n, 0);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) die("no randomness from the kernel");
        s += r; n -= (size_t)r;
    }
}
void log_msg(const char *fmt, ...) {
    static _Atomic int known = -1; // any thread may be the first
    int on = known;
    if (on < 0) known = on = getenv("FOSTA_LOG") != NULL;
    if (!on) return;
    va_list ap;
    va_start(ap, fmt);
    flockfile(stderr); // one line stays one line
    fprintf(stderr, "fosta %.3f ", now_s());
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    funlockfile(stderr);
    va_end(ap);
}
void die(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    fputs("fosta: ", stderr);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
    exit(1);
}
