// uses: base/base.c base/loop.c mail/store.c crypto/aead.c crypto/hash.c crypto/base64.c crypto/curve.c
// Made-up histories of the store: a program is started again and again, with the keyring open, closed, or opened on the way; it puts and deletes orders, other
// things and files, alone or several as one, while the disk is full or fails, and it is closed or killed. A plain table says what must be there.
//     store_history [first seed] [how many]        with one seed it tells everything
#define _GNU_SOURCE
#include "mail/store.h"
#include "sys/sys.h"
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

enum { ORDERS = 10, PLAIN = 4, FILES = 5, KEYS = ORDERS + PLAIN + FILES, MAY = 32 };
typedef struct { int n, v[MAY]; } Could; // what the next start may find: 0 not there, else the number of the word. One: it is certain
typedef struct {
    char key[100];      // the keyring
    Could could[KEYS];
    int boxed[KEYS];    // the last word of a file that went into the box
    int last;           // of the words
    int lives, opened, killed, full, doubts;
} World;
static World *w;
static char public[200]; // without it nothing can be sealed while the keyring is closed
static char dir[] = "/tmp/fosta-history-XXXXXX";
static u32 seed, rng;
static bool loud;
static u32 rnd(u32 n) { rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return rng % n; }
#define SAY(...) (loud ? (void)(printf("   " __VA_ARGS__), putchar('\n'), fflush(stdout)) : (void)0)
#define WRONG(...) (printf("seed %u, life %d: ", seed, w->lives), printf(__VA_ARGS__), putchar('\n'), fflush(stdout), _exit(3))

// ── The keyring and the disk ────────────────────────────────────
static bool closed, full;
static int sync_fails;
bool secret_set(const char *a, const char *k, const char *v) { (void)a; (void)k; snprintf(w->key, sizeof w->key, "%s", v); return true; }
char *secret_get(const char *a, const char *k) { (void)a; (void)k; return *w->key && !closed ? xstrdup(w->key) : NULL; }
static bool ours(int fd, struct stat *st) { return !fstat(fd, st) && S_ISREG(st->st_mode); }
#define REAL(name) static typeof(name) *real; if (!real) real = (typeof(name) *)dlsym(RTLD_NEXT, #name)
ssize_t write(int fd, const void *p, size_t n) {
    REAL(write);
    struct stat st;
    if (!full || !ours(fd, &st)) return real(fd, p, n);
    const size_t fits = rnd(3) && n ? rnd((u32)MIN(n, 1 << 20)) : 0; // a part of it, then nothing
    if (fits) return real(fd, p, fits);
    errno = ENOSPC;
    return -1;
}
ssize_t pwrite(int fd, const void *p, size_t n, off_t at) {
    REAL(pwrite);
    struct stat st;
    if (!full || !ours(fd, &st) || at + (off_t)n <= st.st_size) return real(fd, p, n, at); // over what was put by is no new room
    errno = ENOSPC;
    return -1;
}
int fallocate(int fd, int mode, off_t at, off_t n) { REAL(fallocate); return full ? (errno = ENOSPC, -1) : real(fd, mode, at, n); }
int fsync(int fd) { REAL(fsync); (void)real; (void)fd; return sync_fails && sync_fails-- ? (errno = EIO, -1) : 0; } // no power goes here, and it takes long
int fdatasync(int fd) { return fsync(fd); }

// ── What must be there ──────────────────────────────────────────
static const char *name_of(int k) {
    static char s[4][30];
    static int at;
    char *o = s[at = (at + 1) % 4];
    snprintf(o, 30, k < ORDERS ? "op/%d" : k < ORDERS + PLAIN ? "plain/%d" : "file/%d", k);
    return o;
}
static bool is_file(int k) { return k >= ORDERS + PLAIN; }
static bool is_order(int k) { return k < ORDERS; }
static void text_of(int v, Buf *b) { // its length and content follow from the number
    buf_fmt(b, "word %d ", v);
    size_t n = v % 11 == 0 ? 400000 : v % 5 == 0 ? 3000 : (size_t)(v % 40);
    b->p = xrealloc(b->p, b->cap = b->n + n + 1);
    memset(b->p + b->n, 'a' + v % 26, n);
    b->n += n;
}
static int number_of(int k, const Buf *b) {
    int v = 0;
    Buf want = {0};
    if (sscanf(b->n ? b->p : "", "word %d ", &v) != 1) WRONG("%s: that is no word", name_of(k));
    text_of(v, &want);
    if (want.n != b->n || memcmp(want.p, b->p, b->n)) WRONG("%s: word %d is not whole", name_of(k), v);
    buf_free(&want);
    return v;
}
static bool may(int k, int v) { for (int i = 0; i < w->could[k].n; i++) if (w->could[k].v[i] == v) return true; return false; }
static void also(int k, int v) {
    Could *c = &w->could[k];
    if (may(k, v)) return;
    if (c->n == MAY) c->v[MAY - 1] = v; else c->v[c->n++] = v; // more doubts than that: the test would only be too strict
}
static void surely(int k, int v) { w->could[k] = (Could){1, {v}}; }

// ── One life ────────────────────────────────────────────────────
static Db *s;
static bool open_;          // the file is
static int now[KEYS];       // what this life sees
static bool touched[KEYS];  // by this life, before the file was open
static int look(int k) {
    Buf b = {0};
    const bool there = is_file(k) ? jmap_kept_get(name_of(k), &b) : jmap_db_get(s, name_of(k), &b);
    const int v = there ? number_of(k, &b) : 0;
    if (!is_file(k) && jmap_db_has(s, name_of(k)) != there) WRONG("%s: there and not there", name_of(k));
    if (is_file(k) && jmap_key_known() && jmap_kept_has(name_of(k)) != there) WRONG("%s: there and not there", name_of(k));
    buf_free(&b);
    return v;
}
static void compare(const char *when) { for (int k = 0; k < KEYS; k++) if (!is_file(k) || open_) { const int v = look(k); if (v != now[k]) WRONG("%s: %s has word %d, and it should be %d", when, name_of(k), v, now[k]); } }
static void certain(void) { // what the store says of itself is held against it at the next start
    if (!jmap_db_kept(s)) { w->doubts++; return; }
    for (int k = 0; k < ORDERS + PLAIN; k++) if (open_ || (touched[k] && is_order(k))) surely(k, now[k]);
}
static void listed(const char *key, const char *v, size_t n, void *user) { (void)v; (void)n; ((int *)user)[atoi(key + 3)]++; }
static void opened(void) {
    int told[ORDERS] = {0};
    open_ = true;
    w->opened++;
    for (int k = 0; k < KEYS; k++) {
        const int v = look(k);
        bool ok = may(k, v);
        if (is_order(k) && touched[k]) ok = v == now[k];
        else if (!is_file(k)) ok |= touched[k] && may(k, 0) && v == now[k]; // what was not there comes from this life
        if (!ok) WRONG("after opening: %s has word %d; it could be %d%s, in this life it was %d (%s)", name_of(k), v, w->could[k].v[0], w->could[k].n > 1 ? " or another" : "", now[k], touched[k] ? "touched" : "not touched");
        now[k] = v;
        if (is_file(k)) surely(k, v); else also(k, v);
    }
    jmap_db_each(s, "op/", listed, told); // this is how the engine learns what waits to be sent
    for (int k = 0; k < ORDERS; k++) if (told[k] > !!now[k] || (now[k] && !told[k] && !touched[k])) WRONG("%s is told of %d times", name_of(k), told[k]);
    jmap_db_loaded(s);
    certain();
}
static void change(int k) {
    const int v = rnd(3) ? ++w->last : 0;
    Buf b = {0};
    if (v) text_of(v, &b);
    SAY("%s = %d%s", name_of(k), v, full ? ", full" : "");
    if (is_file(k)) {
        if (v) {
            if (!jmap_kept_put(name_of(k), b.p, b.n)) { buf_free(&b); if (!full && !access(public, F_OK)) WRONG("%s was not taken", name_of(k)); return; }
            surely(k, v);
            if (!open_) w->boxed[k] = v;
        } else {
            jmap_kept_del(name_of(k));
            if (full || access(public, F_OK)) also(k, 0), also(k, w->boxed[k]); else surely(k, 0); // the box may still have it, and that it is not wanted cannot be written down: then it is there again
        }
        now[k] = v;
    } else if (v) jmap_db_put(s, name_of(k), b.p, b.n), now[k] = v, touched[k] = true;
    else if (now[k]) jmap_db_del(s, name_of(k)), now[k] = 0; // what this life does not see it does not delete
    buf_free(&b);
    if (!is_file(k) && (open_ || is_order(k)) && (now[k] || touched[k] || open_)) also(k, now[k]);
}
static char box[200], copy[220];
static void remember_box(void) { // as it is when it is opened: that much of it is certain, so shorter it does not come back
    Buf b = {0};
    const bool was = full;
    full = false;
    unlink(copy);
    if (read_file(box, &b)) write_file(copy, b.p, b.n, 0600);
    full = was;
    buf_free(&b);
}
static void live(void) {
    for (int k = 0; k < KEYS; k++) now[k] = 0;
    closed = rnd(2);
    s = jmap_db_memory("story");
    jmap_db_early(s, "op/");
    SAY("life %d, the keyring is %s", w->lives, closed ? "closed" : "open");
    const int steps = 10 + (int)rnd(60);
    for (int i = 0; i < steps; i++) {
        if (!open_ && (i == 0 ? !closed : !rnd(25))) {
            if (!rnd(5)) sync_fails = 1 + (int)rnd(3);
            closed = false;
            remember_box();
            const bool ok = jmap_db_unlock(s, "op/", NULL);
            SAY("opened: %d%s", ok, sync_fails ? ", the disk fails" : "");
            sync_fails = 0;
            if (ok) opened();
        }
        switch (rnd(12)) {
        case 0: full = !full; w->full += full; SAY("the disk is %s", full ? "full" : "not full any more"); break;
        case 1: compare("on the way"); break;
        case 2: jmap_db_commit(s, rnd(2)); certain(); break;
        case 3: if (jmap_db_settled(s) != jmap_db_kept(s)) WRONG("settled, and not kept, or the other way round"); certain(); break;
        case 4: {
            jmap_db_together(s, true);
            for (int n = 2 + (int)rnd(3); n--;) change((int)rnd(ORDERS + PLAIN));
            jmap_db_together(s, false);
            certain();
            break;
        }
        case 5: for (int n = 0; !open_ && !rnd(4) && n < 1500; n++) { char k[30]; snprintf(k, sizeof k, "many/%d", n); jmap_db_put(s, k, "x", 1); } break; // the table grows
        default: change((int)rnd(KEYS)); jmap_db_commit(s, false); certain();
        }
    }
    compare("at the end");
    if (rnd(2)) { SAY("killed"); w->killed++; _exit(0); }
    if (rnd(2)) full = false;
    jmap_db_close(s);
    _exit(0);
}
static bool history(u32 which) {
    char cmd[200];
    seed = which;
    snprintf(cmd, sizeof cmd, "rm -rf %s/data %s/cache %s/copy", dir, dir, dir);
    if (system(cmd)) return false;
    snprintf(box, sizeof box, "%.60s/data/fosta/early.box", dir);
    snprintf(public, sizeof public, "%s/data/fosta/key.public", dir);
    snprintf(copy, sizeof copy, "%s/copy", dir);
    memset(w->could, 0, sizeof w->could);
    for (int k = 0; k < KEYS; k++) surely(k, 0);
    *w->key = 0;
    memset(w->boxed, 0, sizeof w->boxed);
    w->last = w->lives = 0;
    for (w->lives = 1; w->lives <= 14; w->lives++) {
        rng = hash_bytes((u32[]){which, (u32)w->lives}, 8, 1) & 0xFFFFFFFF;
        rng = rng ? rng : 1;
        if (!rnd(4) && access(box, F_OK) && !rename(copy, box)) SAY("the box is there again"); // it was deleted, and nobody had been certain of that
        fflush(stdout);
        pid_t p = fork();
        if (!p) live();
        int how = 1;
        if (p < 0 || waitpid(p, &how, 0) != p || how) { if (!WIFEXITED(how) || WEXITSTATUS(how) != 3) printf("seed %u, life %d: it died, %d\n", which, w->lives, how); return false; }
    }
    return true;
}
int main(int argc, char **argv) {
    const u32 first = argc > 1 ? (u32)atoi(argv[1]) : 1, n = argc > 2 ? (u32)atoi(argv[2]) : argc > 1 ? 1 : 30;
    char env[200];
    int bad = 0;
    if (!mkdtemp(dir)) return 1;
    loud = n == 1;
    snprintf(env, sizeof env, "%s/data", dir); setenv("XDG_DATA_HOME", env, 1);
    snprintf(env, sizeof env, "%s/cache", dir); setenv("XDG_CACHE_HOME", env, 1);
    w = mmap(NULL, sizeof *w, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (w == MAP_FAILED) return 1;
    for (u32 i = first; i < first + n && bad < 10; i++) bad += !history(i);
    printf("%u histories: opened %d times, killed %d, the disk full %d times, not certain %d times\n", n, w->opened, w->killed, w->full, w->doubts);
    if (!w->opened || (n > 20 && (!w->killed || !w->full || !w->doubts))) bad++;
    snprintf(env, sizeof env, "rm -rf %s", dir);
    if (system(env)) bad++;
    printf(bad ? "%d wrong\n" : "store history: good\n", bad);
    return bad != 0;
}
