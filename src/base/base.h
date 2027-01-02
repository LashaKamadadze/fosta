// Memory, strings, UTF-8, time and files: what every other module stands on.
#pragma once
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int8_t i8;
typedef int16_t i16;
typedef int32_t i32;
typedef int64_t i64;

#define APP_NAME "Fosta"
#define APP_ID "ge.fosta.Mail"
#define APP_VERSION "0.2.1" // semver.org: another one for each state that is published. nix/package.nix and packaging/ say it too, and tests/gate (source) compares the three

#define COUNT(a) ((int)(sizeof(a) / sizeof((a)[0])))
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define CLAMP(v, lo, hi) ((v) < (lo) ? (lo) : (v) > (hi) ? (hi) : (v))
#define UNUSED __attribute__((unused))
#define PRINTF(a, b) __attribute__((format(printf, a, b)))

// ── Allocation: never returns NULL ──────────────────────────────
void *xmalloc(size_t n);
void *xcalloc(size_t n, size_t size);
void *xrealloc(void *p, size_t n);
char *xstrdup(const char *s);
char *xstrndup(const char *s, size_t n);

// A growable array: struct { T *v; int n, cap; }
#define Vec(T) struct { T *v; int n, cap; }
#define vec_push(a, x) (vec_room((a), 1), (a)->v[(a)->n++] = (x))
#define vec_room(a, more) \
    ((a)->n + (more) > (a)->cap ? ((a)->cap = MAX((a)->cap * 2, (a)->n + (more) + 8), \
                                   (a)->v = xrealloc((a)->v, (size_t)(a)->cap * sizeof *(a)->v)) : (void *)0)
#define vec_free(a) (free((a)->v), (a)->v = NULL, (a)->n = (a)->cap = 0)
#define vec_del(a, i) \
    (memmove((a)->v + (i), (a)->v + (i) + 1, (size_t)((a)->n - (i) - 1) * sizeof *(a)->v), (a)->n--)

// ── Arena: everything freed at once ─────────────────────────────
typedef struct ArenaBlock ArenaBlock;
typedef struct { ArenaBlock *head; bool secret; } Arena; // secret: as in Buf, for what a token or a password has been read from
void *arena_alloc(Arena *a, size_t n); // zeroed, 16-byte aligned
char *arena_strndup(Arena *a, const char *s, size_t n);
char *arena_printf(Arena *a, const char *fmt, ...) PRINTF(2, 3);
const char *arena_clip(Arena *a, const char *s, size_t n); // in n bytes at most, whole letters, "…" at the end where something is left out
void arena_reset(Arena *a); // keeps the largest block
void arena_free(Arena *a);

// ── Byte buffer; always has a NUL after the last byte ───────────
typedef struct { char *p; size_t n, cap; bool secret; } Buf; // secret: holds a key or a passphrase, so nothing of it stays in memory that is given back
void buf_add(Buf *b, const void *p, size_t n);
void buf_str(Buf *b, const char *s);
void buf_ch(Buf *b, char c);
void buf_fmt(Buf *b, const char *fmt, ...) PRINTF(2, 3);
void buf_utf8(Buf *b, u32 cp);
void buf_free(Buf *b);
void buf_drop(Buf *b, size_t n); // remove the first n bytes
// A copy leaves in the registers what it has copied last, and there it stays until somebody puts it on a stack: a function with "..." begins with that,
// needed or not. What our own code leaves there is gone when a function returns (Makefile: -fzero-call-used-regs); this is for memcpy and the rest of libc
void regs_wipe(void);

// ── Strings ─────────────────────────────────────────────────────
bool str_eq(const char *a, const char *b); // NULL counts as ""
bool str_ieq(const char *a, const char *b);
bool str_starts(const char *s, const char *prefix);
bool str_istarts(const char *s, const char *prefix);
bool str_ends(const char *s, const char *suffix);
const char *str_ifind(const char *hay, const char *needle); // UTF-8, case folded
u64 hash_bytes(const void *p, size_t n, u64 seed);
u64 hash_str(const char *s);
int hex_value(char c); // its value, or -1

// ── UTF-8: malformed input decodes to U+FFFD, one byte at a time ─
u32 utf8_next(const char **s, const char *end);
int utf8_put(char *out, u32 cp);
int utf8_prev(const char *s, int i); // start of the character before i
int utf8_after(const char *s, int n, int i);
u32 cp_lower(u32 cp);
bool cp_is_space(u32 cp);
bool cp_is_word(u32 cp);
bool cp_ends_line(u32 cp); // C0, DEL, C1, U+2028 and U+2029: they end a line, or are nothing one could see
bool cp_turns(u32 cp);     // turns the direction of what follows, until something ends it: U+202A to 202E, U+2066 to 2069. Not the marks U+200E, 200F and 061C, which honest Hebrew and Arabic have
// Names, addresses, subjects, titles, file names, however they come in from outside: one line, in place. What ends a line becomes one
// space, what turns the direction goes, for it would turn what stands behind the name as well. Joined emoji stay whole. Returns s, also NULL
char *str_line(char *s);

// ── Time ────────────────────────────────────────────────────────
double now_s(void);       // monotonic seconds
i64 time_parse_iso(const char *s); // "2026-12-24T10:00:00Z" → unix time, or 0
void time_iso(char out[24], i64 t); // the years 1000 to 9999; what lies outside becomes the nearest

// ── Files ───────────────────────────────────────────────────────
typedef struct { const u8 *p; size_t n; } Map;
Map map_file(const char *path); // read-only; p is NULL on failure
void unmap(Map m);
bool read_file(const char *path, Buf *out);
bool write_file(const char *path, const void *p, size_t n, int mode); // whole or not at all
bool folders_sure(const char *dir, int n); // this folder and the n - 1 above it: what was just put there has its name for certain only when each new one of them has, too. Asked each time: an earlier try may have failed half way
bool sync_path(const char *path); // what others have written to this file, or the names in this directory, are on the disk for certain. Waits for it: never on the interface thread
bool write_file_held(const char *path, const void *p, size_t n, int mode); // the temporary file is locked (flock) until it has its name: whoever clears up sees that somebody is at it
bool make_dirs(const char *path);
// The program locks itself out of every folder but its own (sys/self.c), so that no mistake of ours, a strange name of an
// attachment for one, writes over somebody's files. What a person asks for elsewhere goes by these; errno is as usual
extern void (*run_outside)(void (*fn)(void *user), void *user); // runs fn without that lock, and waits for it
bool write_chosen(const char *path, const void *p, size_t n, int mode); // write_file
bool write_linked(const char *path, const void *p, size_t n, int mode); // a link (dotfiles kept elsewhere) stays one: written is what it points to. False with ENOENT when that is not there just now
// Of ours, written by the window: a disk may hang, and nobody can press anything meanwhile. So another thread writes it, after all that was given to it before (mail/store.c); NULL for p: it goes.
// done, in the loop: it is there for certain (0), or why it is not (errno). Until then late_read gives what it is to be, and a program that is killed leaves it to the next one. Alone,
// as in small tests, it is written at once
typedef void (*FileDone)(void *user, int why); // may be NULL
enum { FILE_KEEP = 1 << 16, FILE_FIRST = 1 << 17 }; // beside the mode: should the disk refuse it, it stays where a hanging disk leaves it as well, is tried again, and the next start finds it FIRST: it hangs on nothing that was given before, and goes before all of that
extern void (*file_later)(const char *path, const void *p, size_t n, int mode, FileDone done, void *user);
extern bool (*late_read)(const char *path, Buf *out); // read_file; false with ENOENT for one that is to go
int file_sure(const char *path, const void *p, size_t n, int mode); // does it now, for certain, and waits; also through a link, and outside our own folders. 0, or errno
FILE *open_chosen(const char *path, const char *mode);                  // fopen
bool make_dirs_chosen(const char *path);
const char *dir_config(void); // ~/.config/fosta
const char *dir_data(void);   // ~/.local/share/fosta
const char *dir_cache(void);  // ~/.cache/fosta
// The demo has folders of its own, which go away with it, and the keyring is not asked there (secret.c): nothing that is done in it
// may touch what is the person's. A thread that begins in the one place ends its work there, wherever the program is by then:
// it is given dirs_here() at the start, and says dirs_stay() with it first of all
void dirs_apart(const char *root); // from now on they lie in root; NULL: where they were
const void *dirs_here(void);       // NULL: the person's own. Else the demo's, and never the same for two of them
void dirs_stay(const void *here);
typedef enum { DIR_CONFIG, DIR_DATA, DIR_CACHE } OwnDir;
void dir_own(char out[1024], OwnDir which); // the person's own, also from within the demo; it is not made

void random_bytes(void *p, size_t n);
void log_msg(const char *fmt, ...) PRINTF(1, 2); // stderr, with FOSTA_LOG=1
_Noreturn void die(const char *fmt, ...) PRINTF(1, 2);
