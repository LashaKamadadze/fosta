// uses: base/base.c base/loop.c crypto/aead.c crypto/hash.c crypto/base64.c crypto/curve.c
// Made-up histories of the store that the power cuts short. test_store_history.c kills and closes; here the disk is a model: what a process wrote is in memory, and only an fsync that went well brings it
// to the disk. One that failed has forgotten what it lost, and says yes the next time. $XDG_RUNTIME_DIR may be full, outlives a kill, and goes with the power. Frames are small, so that groups are split.
// A plain table says what may be there at each start: of each order the last word that counted as kept (killed) or as certain (power), or a later one; and of what was written as one all or nothing.
//     store_power [first seed] [how many]        with one seed it tells everything. singles: only the single cases at the end
#define _GNU_SOURCE
#define STORE_FRAME 2400 // larger than the list of what was taken out of the box may get here: a record has to fit
#define STORE_FEW 300
#define STORE_SPARE 1500
#include "../src/mail/store.c"
#include <sys/syscall.h>
#include <sys/wait.h>

enum { KEYS = 7, HIST = 400, GROUPS = 400, INOS = 1500, SECTOR = 512, SECTORS = 6000, OPS = 3000, NAME = 60 };
typedef struct { int n, kept, sure, v[HIST]; bool seen, touched; } Key; // v: its words one after the other, 0: deleted; kept, sure: from there on. seen: this life knows what is there
typedef struct { int n, key[3], at[3]; } Group;
typedef struct { u64 ino; i64 size; bool size_new; u8 dirty[SECTORS]; } Ino;
typedef struct { char a[NAME], b[NAME]; u64 ino; } NameOp; // b: renamed to; neither: made; ino 0: deleted
typedef struct {
    char key[100];
    Key k[KEYS];
    Group g[GROUPS]; int n_g;
    Ino ino[INOS]; int n_ino;
    NameOp op[OPS]; int n_op, sure_op;
    atomic_flag mu;
    atomic_int left;    // so many effects until it is killed
    int last, lives, power, kills, opened, groups, fails, notes_full;
} World;
static World *w;
static char root[] = "/tmp/fosta-power-XXXXXX", data[200];
static u32 seed;
static _Atomic u32 rng; // the thread that writes for the window asks too
static bool loud;
static atomic_bool closed, full, bad, run_full;
static u32 rnd(u32 n) { u32 x = rng; x ^= x << 13; x ^= x >> 17; x ^= x << 5; rng = x; return x % n; }
#define SAY(...) (loud ? (void)(printf("   " __VA_ARGS__), putchar('\n'), fflush(stdout)) : (void)0)
#define WRONG(...) (printf("seed %u, life %d: ", seed, w->lives), printf(__VA_ARGS__), putchar('\n'), fflush(stdout), _exit(3))

// ── The disk ────────────────────────────────────────────────────
bool secret_set(const char *a, const char *k, const char *v) { (void)a; (void)k; snprintf(w->key, sizeof w->key, "%s", v); return true; }
char *secret_get(const char *a, const char *k) { (void)a; (void)k; return *w->key && !closed ? xstrdup(w->key) : NULL; }
static void in(void) { while (atomic_flag_test_and_set(&w->mu)) sched_yield(); }
static void out(void) { atomic_flag_clear(&w->mu); }
static void effect(void) { if (atomic_load(&w->left) > 0 && atomic_fetch_sub(&w->left, 1) == 1) kill(getpid(), SIGKILL); }
static const char *side(char p[300], const char *what, u64 ino) { snprintf(p, 300, "%s/%s/%llu", root, what, (unsigned long long)ino); return p; }
static const char *ours(const char *path) { // its name, when it is one of the files that the power may take
    const size_t n = strlen(data);
    return *data && !strncmp(path, data, n) && path[n] == '/' && !strchr(path + n + 1, '/') && !str_starts(path + n + 1, "key.") ? path + n + 1 : NULL;
}
static bool of_run(const char *path) { return strstr(path, "/run/fosta-open") != NULL; }
static bool path_of(int fd, char p[400]) { char l[40]; snprintf(l, sizeof l, "/proc/self/fd/%d", fd); const ssize_t n = readlink(l, p, 399); p[MAX(n, 0)] = 0; return n > 0; }
static Ino *ino_of(u64 ino) { for (int i = w->n_ino; i--;) if (w->ino[i].ino == ino) return &w->ino[i]; return NULL; }
static void name_op(const char *a, const char *b, u64 ino) {
    if (w->n_op == OPS) WRONG("too many names");
    NameOp *o = &w->op[w->n_op++];
    memset(o, 0, sizeof *o), snprintf(o->a, NAME, "%s", a), snprintf(o->b, NAME, "%s", b ? b : ""), o->ino = ino;
}
static void ino_new(const char *path, u64 ino) { // and its name
    char p[300];
    if (w->n_ino == INOS) WRONG("too many files");
    w->ino[w->n_ino++] = (Ino){.ino = ino};
    syscall(SYS_linkat, AT_FDCWD, path, AT_FDCWD, side(p, "live", ino), 0);
    const int fd = (int)syscall(SYS_openat, AT_FDCWD, side(p, "sure", ino), O_CREAT | O_RDWR | O_TRUNC, 0600);
    close(fd);
}
static void dirty(Ino *i, i64 at, i64 n) { for (i64 s = at / SECTOR; i && n > 0 && s <= (at + n - 1) / SECTOR; s++) { if (s >= SECTORS) WRONG("too long a file"); i->dirty[s] = 1; } }
int open(const char *path, int flags, ...) {
    va_list ap;
    va_start(ap, flags);
    const int mode = flags & O_CREAT ? va_arg(ap, int) : 0;
    va_end(ap);
    struct stat st;
    const bool there = !syscall(SYS_newfstatat, AT_FDCWD, path, &st, 0), makes = flags & O_CREAT && !there, cuts = flags & O_TRUNC && there && st.st_size;
    const char *name = ours(path);
    if (makes && ((name && full) || (of_run(path) && run_full))) { errno = ENOSPC; return -1; }
    if (!name || !(makes || cuts)) return (int)syscall(SYS_openat, AT_FDCWD, path, flags, mode);
    effect(), in();
    const int fd = (int)syscall(SYS_openat, AT_FDCWD, path, flags, mode), e = errno;
    if (fd >= 0 && makes) { syscall(SYS_newfstatat, fd, "", &st, AT_EMPTY_PATH); ino_new(path, st.st_ino), name_op(name, NULL, st.st_ino); }
    if (fd >= 0 && cuts) { Ino *i = ino_of(st.st_ino); dirty(i, 0, st.st_size); if (i) i->size_new = true; }
    out(), errno = e;
    return fd;
}
static bool (*on_write)(const char *path, off_t at, i64 size); // for a single case: what happens just before. True: now there is room
static ssize_t puts_it(int fd, const void *p, size_t n, off_t at, bool end) {
    char path[400];
    struct stat st;
    if (!path_of(fd, path) || syscall(SYS_newfstatat, fd, "", &st, AT_EMPTY_PATH)) return -1;
    const bool room = on_write && on_write(path, end ? st.st_size : at, st.st_size);
    if (full && !room && strstr(path, "/out/")) { errno = ENOSPC; return -1; }
    if (end) at = st.st_size;
    const bool its = ours(path), full_ = !room && at + (off_t)n > st.st_size && (its ? full : of_run(path) && run_full); // over what is there already is no new room
    if (full_) { const size_t fits = rnd(3) || n < 2 ? 0 : rnd((u32)n); if (!fits) { errno = ENOSPC; return -1; } n = fits; }
    if (!its) return end ? syscall(SYS_write, fd, p, n) : syscall(SYS_pwrite64, fd, p, n, at);
    if (atomic_load(&w->left) == 1 && n > 1) n = 1 + n / 2; // killed in the middle of it
    in();
    const ssize_t did = end ? syscall(SYS_write, fd, p, n) : syscall(SYS_pwrite64, fd, p, n, at);
    Ino *i = ino_of(st.st_ino);
    if (did > 0) { dirty(i, at, did); if (i && at + did > st.st_size) i->size_new = true; }
    out(), effect();
    return did;
}
ssize_t write(int fd, const void *p, size_t n) { return fd < 3 ? syscall(SYS_write, fd, p, n) : puts_it(fd, p, n, 0, true); }
ssize_t pwrite(int fd, const void *p, size_t n, off_t at) { return puts_it(fd, p, n, at, false); }
int ftruncate(int fd, off_t n) {
    struct stat st;
    syscall(SYS_newfstatat, fd, "", &st, AT_EMPTY_PATH), effect(), in();
    Ino *i = ino_of(st.st_ino);
    if (i) i->size_new |= n != st.st_size, dirty(i, n, st.st_size - n);
    const int did = (int)syscall(SYS_ftruncate, fd, n);
    out();
    return did;
}
int fallocate(int fd, int mode, off_t at, off_t n) {
    struct stat st;
    if (full) { errno = ENOSPC; return -1; }
    syscall(SYS_newfstatat, fd, "", &st, AT_EMPTY_PATH), effect(), in();
    Ino *i = ino_of(st.st_ino);
    if (i && at + n > st.st_size) i->size_new = true;
    out();
    return (int)syscall(SYS_fallocate, fd, mode, at, n);
}
static void sector(int to, int from, i64 s) { char b[SECTOR] = {0}; const ssize_t n = syscall(SYS_pread64, from, b, SECTOR, s * SECTOR); if (n >= 0) syscall(SYS_pwrite64, to, b, SECTOR, s * SECTOR); }
static int side_open(const char *what, u64 ino) { char p[300]; return (int)syscall(SYS_openat, AT_FDCWD, side(p, what, ino), O_RDWR, 0); }
static void kept_by(Ino *i, int some) { // what is dirty gets to the disk. some: of so many one does not
    const int from = side_open("live", i->ino), to = side_open("sure", i->ino);
    struct stat st;
    syscall(SYS_newfstatat, from, "", &st, AT_EMPTY_PATH);
    for (int s = 0; s < SECTORS; s++) if (i->dirty[s]) { if (!some || rnd((u32)some)) sector(to, from, s); i->dirty[s] = 0; }
    if (!some || !i->size_new || rnd(2)) i->size = st.st_size;
    i->size_new = false;
    syscall(SYS_ftruncate, to, i->size);
    close(from), close(to);
}
int fsync(int fd) {
    char path[400];
    struct stat st;
    if (!path_of(fd, path) || syscall(SYS_newfstatat, fd, "", &st, AT_EMPTY_PATH)) return -1;
    effect();
    if (S_ISDIR(st.st_mode)) { if (str_eq(path, data)) in(), w->sure_op = w->n_op, out(); return 0; }
    in();
    Ino *i = ino_of(st.st_ino);
    const bool fails = i && bad && rnd(3);
    bool any = false;
    for (int s = 0; i && !any && s < SECTORS; s++) any = i->dirty[s];
    if (i) kept_by(i, fails ? 2 : 0);
    out(), effect();
    if (fails && any) { w->fails++, errno = EIO; return -1; } // clean it says yes, whatever it has lost
    return 0;
}
int fdatasync(int fd) { return fsync(fd); }
int rename(const char *a, const char *b) {
    const char *na = ours(a), *nb = ours(b);
    if (!na || !nb) return (int)syscall(SYS_renameat2, AT_FDCWD, a, AT_FDCWD, b, 0);
    effect(), in();
    const int did = (int)syscall(SYS_renameat2, AT_FDCWD, a, AT_FDCWD, b, 0), e = errno;
    if (!did) name_op(na, nb, 1);
    out(), effect(), errno = e;
    return did;
}
int unlink(const char *path) {
    const char *n = ours(path);
    if (!n) return (int)syscall(SYS_unlinkat, AT_FDCWD, path, 0);
    effect(), in();
    const int did = (int)syscall(SYS_unlinkat, AT_FDCWD, path, 0), e = errno;
    if (!did) name_op(n, NULL, 0);
    out(), effect(), errno = e;
    return did;
}
static void power_goes(void) { // in the parent: nobody else is there
    typedef struct { char name[NAME]; u64 ino; } Entry;
    static Entry v[OPS]; // the files of the folder
    int n = 0;
    const int upto = w->sure_op + (int)rnd((u32)(w->n_op - w->sure_op + 1));
    for (int i = 0; i < upto; i++) {
        const NameOp *o = &w->op[i];
        int at = 0, to = 0;
        while (at < n && !str_eq(v[at].name, o->a)) at++;
        if (*o->b) { if (at == n) continue; while (to < n && !str_eq(v[to].name, o->b)) to++; const u64 ino = v[at].ino; if (to == n) n++, snprintf(v[to].name, NAME, "%s", o->b); v[to].ino = ino, v[at] = v[--n]; }
        else if (!o->ino) { if (at < n) v[at] = v[--n]; }
        else { if (at == n) n++; snprintf(v[at].name, NAME, "%s", o->a), v[at].ino = o->ino; }
    }
    DIR *d = opendir(data);
    for (struct dirent *e; d && (e = readdir(d));) if (*e->d_name != '.' && !str_starts(e->d_name, "key.")) syscall(SYS_unlinkat, dirfd(d), e->d_name, 0);
    if (d) closedir(d);
    u64 now[OPS];
    for (int i = 0; i < n; i++) {
        Ino *o = ino_of(v[i].ino);
        for (int s = 0; s < SECTORS; s++) if (o->dirty[s] && rnd(2)) o->dirty[s] = 0; // it does not get there
        const i64 was = o->size;
        const bool grew = o->size_new;
        kept_by(o, 0);
        if (grew && rnd(2)) o->size = was;
        char p[900];
        snprintf(p, sizeof p, "%.400s/%.60s", data, v[i].name);
        const int to = (int)syscall(SYS_openat, AT_FDCWD, p, O_RDWR | O_CREAT | O_TRUNC, 0600), from = side_open("sure", o->ino);
        for (i64 s = 0; s * SECTOR < o->size; s++) sector(to, from, s);
        syscall(SYS_ftruncate, to, o->size);
        struct stat st;
        syscall(SYS_newfstatat, to, "", &st, AT_EMPTY_PATH), now[i] = st.st_ino;
        close(to), close(from);
    }
    char c[300];
    snprintf(c, sizeof c, "rm -rf %s/live/* %s/sure/* %s/run/*", root, root, root);
    if (system(c)) WRONG("cannot clear up");
    w->n_op = w->n_ino = 0;
    for (int i = 0; i < n; i++) {
        char p[900];
        struct stat st;
        snprintf(p, sizeof p, "%.400s/%.60s", data, v[i].name);
        ino_new(p, now[i]), name_op(v[i].name, NULL, now[i]);
        stat(p, &st), dirty(&w->ino[i], 0, st.st_size), kept_by(&w->ino[i], 0);
    }
    w->sure_op = w->n_op;
}

// ── What has to be there ────────────────────────────────────────
static const char *key_of(int i, char k[20]) { snprintf(k, 20, "op/%d", i); return k; }
static int there(Db *s, int i) { // its word, 0: none
    char k[20];
    Buf b = {0};
    const int is = jmap_db_get(s, key_of(i, k), &b) ? atoi(b.p) : jmap_db_has(s, k) ? -1 : 0;
    buf_free(&b);
    return is;
}
static bool outlives(const Db *s, bool seals) { // has all that is written here a place by now that a kill does not take? s NULL: it is closed
    bool yes = !s || (s->fd < 0 ? seals : !s->pending.n && !s->own.n && !s->broken);
    pthread_mutex_lock(&line_mu);
    for (int i = 0; i < ram_most(); i++) yes &= !ram_lacks(ram_job(i));
    pthread_mutex_unlock(&line_mu);
    return yes;
}
static void looked(Db *s) { // the store is open: each order has a word that may be there, and from now on this one stands
    for (int i = 0; i < KEYS; i++) {
        Key *k = &w->k[i];
        const int is = there(s, i);
        int at = k->n - 1;
        const int low = k->seen || k->touched ? k->n - 1 : k->kept;
        while (at >= low && k->v[at] != is) at--;
        if (at < low) { int was = k->n; while (was-- && k->v[was] != is) {} WRONG("op/%d is %d, its word no. %d; from %d on to %d it may be (certain from %d)%s", i, is, was, low, k->n - 1, k->sure, k->touched ? ", and was written in this life" : ""); }
        k->n = at + 1, k->kept = outlives(s, true) ? at : MIN(at, k->kept), k->seen = true; // else it may be in the memory of this process alone
        if (k->sure > at) k->sure = at;
    }
    for (int i = 0; i < w->n_g; i++) {
        const Group *g = &w->g[i];
        bool any = false, all = true, gone = false;
        for (int j = 0; j < g->n; j++) { const Key *k = &w->k[g->key[j]]; any |= k->n - 1 == g->at[j] && k->v[g->at[j]], all &= k->n - 1 >= g->at[j], gone |= k->n - 1 < g->at[j]; }
        if (any && !all) {
            Buf b = {0};
            for (int j = 0; j < g->n; j++) { const Key *k = &w->k[g->key[j]]; buf_fmt(&b, " op/%d: word no. %d is there (%d), no. %d was of the group (certain from %d)", g->key[j], k->n - 1, k->v[k->n - 1], g->at[j], k->sure); }
            WRONG("of a group only a part is there:%s", b.p);
        }
        if (gone) w->g[i--] = w->g[--w->n_g];
    }
}
static void stands(bool certain) { for (int i = 0; i < KEYS; i++) { Key *k = &w->k[i]; if (k->touched || k->seen) { k->kept = k->n - 1; if (certain) k->sure = k->n - 1; } } }
static int word(int i, int v) { Key *k = &w->k[i]; if (k->n == HIST) { const int cut = MIN(k->sure, k->kept); if (!cut) WRONG("too many words"); memmove(k->v, k->v + cut, sizeof *k->v * (size_t)(k->n -= cut)); k->sure -= cut, k->kept -= cut; for (int g = w->n_g; g--;) for (int j = 0; j < w->g[g].n; j++) if (w->g[g].key[j] == i && (w->g[g].at[j] -= cut) < 0) { w->g[g] = w->g[--w->n_g]; break; } } k->v[k->n++] = v, k->touched = true; return k->n - 1; }
static void writes(Db *s, int i, bool del, int size) {
    char k[20], v[1600];
    key_of(i, k);
    if (del) { SAY("del %s", k); word(i, 0), jmap_db_del(s, k); return; }
    const int no = ++w->last;
    memset(v, '.', sizeof v), v[snprintf(v, sizeof v, "%d", no)] = ' ';
    SAY("put %s = %d, %d bytes", k, no, size);
    word(i, no), jmap_db_put(s, k, v, (size_t)size);
}
static bool sealed(void) { char p[1100]; return !access(early_path(p, "key.public"), F_OK); } // without it nothing can be written down while the keyring is closed, and a killed first run may have left none
static void *seen_to(void *s) { jmap_db_settled(s); return NULL; }
static void opens(Db *s) {
    closed = false;
    SAY("the keyring opens");
    for (int i = 0; i < 2 && !jmap_db_unlock(s, "op", NULL); i++) {}
    if (jmap_db_in_memory(s)) { SAY("the disk does not let it"); return; }
    if (loud) for (int i = 0; i < KEYS; i++) { const Slot *e = find(s, key_hash(s, (char[5]){'o', 'p', '/', (char)('0' + i)}, 4)); printf("   op/%d is %d: frame %d of %d, at %lld\n", i, there(s, i), e->size ? (int)e->frame : -1, s->frames.n, e->size && e->frame != PENDING ? (long long)s->frames.v[e->frame] : 0); }
    jmap_db_loaded(s), looked(s), w->opened++;
}
static Db *starts(void) { Db *s = jmap_db_memory("local"); jmap_db_early(s, "op"); for (int i = 0; i < KEYS; i++) w->k[i].seen = w->k[i].touched = false; return s; }
static void life(bool last) {
    const bool window = !last && rnd(2);
    full = !last && !rnd(3); bad = !last && !rnd(3); run_full = !last && !rnd(4);
    SAY("── life %d%s%s%s%s", w->lives, window ? ", the window writes" : "", full ? ", full" : "", bad ? ", bad" : "", run_full ? ", no room in memory" : "");
    mail_files_begin();
    Db *s = starts();
    const bool seals = sealed(); // from the beginning
    jmap_db_hurry(window);
    closed = w->lives > 1 && !last && rnd(2);
    if (!closed) opens(s);
    for (int step = last ? 0 : 5 + (int)rnd(40); step-- > 0;) {
        const bool shut = jmap_db_in_memory(s);
        switch (rnd(20)) {
        case 0: case 1: case 2: case 3: case 4: { const int i = (int)rnd(KEYS); char k[20]; if (!rnd(3) && jmap_db_has(s, key_of(i, k))) writes(s, i, true, 0); else writes(s, i, false, 12 + (int)rnd(rnd(6) ? 60 : 500)); break; }
        case 5: case 6: case 7: {
            Group g = {.n = 3};
            const int first = (int)rnd(KEYS);
            SAY("as one:");
            jmap_db_together(s, true);
            const int size = rnd(3) ? 30 : 1200; // the second: more than one frame takes
            for (int j = 0; j < 3; j++) { g.key[j] = (first + j) % KEYS; char k[20]; writes(s, g.key[j], j && !rnd(3) && jmap_db_has(s, key_of(g.key[j], k)), size); g.at[j] = w->k[g.key[j]].n - 1; }
            if (w->n_g < GROUPS) w->g[w->n_g++] = g; else w->g[rnd(GROUPS)] = g;
            jmap_db_together(s, false), w->groups++;
            break;
        }
        case 8: case 9: case 10: {
            const bool window_ = window && rnd(2);
            jmap_db_hurry(window_);
            const bool ok = jmap_db_commit(s, false);
            SAY("commit: %d", ok);
            if (!shut && ok) stands(false);
            jmap_db_hurry(window);
            break;
        }
        case 11: case 12: jmap_db_hurry(false); { const bool ok = jmap_db_commit(s, true); SAY("for certain: %d", ok); if (ok && (!shut || sealed())) stands(true); } jmap_db_hurry(window); break;
        case 13: jmap_db_hurry(false); { const bool ok = mail_to_disk(); SAY("all to the disk: %d, kept %d", ok, jmap_db_kept(s)); if (ok && jmap_db_kept(s)) stands(true); } jmap_db_hurry(window); break;
        case 14: { jmap_db_hurry(false); pthread_t t; if (rnd(2) && !pthread_create(&t, NULL, seen_to, s)) { writes(s, (int)rnd(KEYS), false, 40); pthread_join(t, NULL); } else seen_to(s); jmap_db_hurry(window); SAY("settled, kept %d", jmap_db_kept(s)); break; }
        case 15: full = !rnd(3); bad = !rnd(3); SAY("the disk: %s%s", full ? "full " : "", bad ? "bad" : ""); break;
        case 16: if (!rnd(3)) { run_full = !run_full; w->notes_full += run_full; SAY("the memory: %s", run_full ? "full" : "has room"); } break;
        case 17: if (shut) opens(s); else jmap_db_hurry(false), jmap_db_tidy(s), jmap_db_hurry(window), SAY("tidied"); break;
        case 18: if (!shut && !rnd(3)) { // signed out and in, within the run
            jmap_db_hurry(false);
            SAY("closed");
            jmap_db_close(s), s = starts();
            jmap_db_hurry(window), opens(s);
            break;
        }
        }
        if (jmap_db_kept(s) || outlives(s, seals)) stands(false); // also what the full disk refuses
    }
    if (last) {
        if (jmap_db_in_memory(s)) WRONG("the store does not open");
        if (!jmap_db_commit(s, true) || !mail_to_disk()) WRONG("nothing is certain on a disk that is well");
        jmap_db_close(s);
        return;
    }
    atomic_store(&w->left, -1);
    if (!rnd(3)) { SAY("ends in peace"); jmap_db_close(s), mail_files_end(.3); if (sealed() && outlives(NULL, true)) stands(false); return; } // here all of it is given once more
    SAY("killed");
    kill(getpid(), SIGKILL);
}
// ── Single cases ────────────────────────────────────────────────
static Db *shut(void) { closed = true; jmap_key_forget(); Db *s = jmap_db_memory("local"); jmap_db_early(s, "op"); return s; }
static void puts_one(Db *s, const char *k, const char *v) { jmap_db_put(s, k, v, strlen(v)); }
static bool has(Db *s, const char *k, const char *want) { Buf b = {0}; const bool is = jmap_db_get(s, k, &b) ? want && str_eq(b.p, want) : !want; buf_free(&b); return is; }
#define MUST(c) ((c) ? (void)0 : WRONG("line %d: %s", __LINE__, #c))
static atomic_int step, log_tries;
static pthread_t other;
static void *deletes(void *u) { jmap_kept_del("letter/1"); return u; }
static bool two_at_it(const char *path, off_t at, i64 size) {
    (void)at, (void)size;
    if (str_ends(path, "/local.log") && atomic_fetch_add(&log_tries, 1) == 1) { // the second try, in jmap_db_unlock: early_lock is free
        atomic_store(&step, 1), pthread_create(&other, NULL, deletes, NULL);
        for (int i = 0; i < 300 && atomic_load(&step) < 2; i++) usleep(1000);
    }
    if (!str_ends(path, "/early.box") || atomic_load(&step) != 1) return atomic_load(&step) > 1 && str_ends(path, "/early.box");
    atomic_store(&step, 2), usleep(300000); // the other thread is in left_box
    return true;
}
static void race(int run) { // the keyring opens, and a file is deleted that the box has kept: both are at what the full disk refused
    (void)run;
    mail_files_begin();
    Db *s = shut();
    MUST(jmap_kept_put("letter/1", "a file", 6));
    puts_one(s, "op/1", "one");
    full = true;
    puts_one(s, "op/2", "two"), puts_one(s, "op/3", "three"), jmap_db_commit(s, false);
    MUST(atomic_load(&left_boxes) == 2);
    closed = false; on_write = two_at_it;
    MUST(jmap_db_unlock(s, "op", NULL));
    MUST(atomic_load(&step));
    pthread_join(other, NULL), on_write = NULL;
    MUST(!atomic_load(&left_boxes) && has(s, "op/1", "one") && has(s, "op/2", "two") && has(s, "op/3", "three"));
    full = false;
    MUST(jmap_db_commit(s, true));
    jmap_db_close(s);
}
static void memory_full_too(int run) { // what the full disk refused has its copy; then there is no room for another one, the keyring opens, the store takes nothing either, and the program is killed
    mail_files_begin();
    Db *s = shut();
    if (!run) {
        full = true; puts_one(s, "op/1", "one"), jmap_db_commit(s, false);
        run_full = true; closed = false;
        MUST(jmap_db_unlock(s, "op", NULL) && has(s, "op/1", "one") && !jmap_db_kept(s));
        kill(getpid(), SIGKILL);
    }
    closed = false;
    MUST(jmap_db_unlock(s, "op", NULL) && has(s, "op/1", run == 1 ? "one" : NULL));
    jmap_db_del(s, "op/1"), jmap_db_commit(s, true), jmap_db_close(s); // and it does not come back
}
static bool frame_goes(const char *path, off_t at, i64 size) { (void)path, (void)at, (void)size; on_write = NULL; left_done("/x/mail-1.log", 100, 10); return false; }
static Job waits(const char *path, u64 at) { Job j = {.at = at, .n = 10, .path = path ? xstrdup(path) : NULL, .p = xmalloc(10)}; memset(j.p, 'x', 10); return j; }
static void place_moves(int run) { // the disk takes a frame that stood before the entry which is being written: that one goes, and not the next
    (void)run;
    vec_push(&left, waits("/x/mail-1.log", 100)), vec_push(&left, waits(NULL, 0)), vec_push(&left, waits("/x/mail-2.log", 500));
    atomic_store(&left_boxes, 1), on_write = frame_goes;
    pthread_mutex_lock(&early_lock);
    MUST(left_box());
    pthread_mutex_unlock(&early_lock);
    MUST(left.n == 1 && left.v[0].at == 500 && !atomic_load(&left_boxes));
}
static bool first_is_certain(const char *path, off_t at, i64 size) { // the first frame with what came out of the box does not go; then there is room
    (void)size;
    if (!str_ends(path, "/local.log")) return false;
    static off_t first;
    if (!first) { first = at; return false; }
    struct stat st;
    stat(path, &st);
    const Ino *i = ino_of(st.st_ino);
    if (at > first) for (i64 k = first / SECTOR; k < at / SECTOR; k++) if (i->dirty[k]) WRONG("a frame goes behind the one with the box, which is not certain"); // the power would take that one and leave this
    return true;
}
static void sync_between(int run) {
    (void)run;
    mail_files_begin();
    Db *s = shut();
    char v[401]; // all of it in one frame
    memset(v, 'v', 400), v[400] = 0;
    puts_one(s, "op/1", v);
    MUST(jmap_db_commit(s, true));
    full = true; jmap_db_del(s, "op/1"), puts_one(s, "op/2", v), jmap_db_commit(s, false);
    closed = false; on_write = first_is_certain;
    MUST(jmap_db_unlock(s, "op", NULL) && has(s, "op/1", NULL) && has(s, "op/2", v));
    puts_one(s, "op/3", "later"), jmap_db_commit(s, false);
}
static atomic_bool hangs;
static bool stands_still(const char *path, off_t at, i64 size) { (void)at, (void)size; while (atomic_load(&hangs) && ours(path)) usleep(1000); return false; }
static void *closes(void *s) { jmap_db_close(s); return NULL; }
static void ends_while_hanging(int run) { // another thread closes the store (end_all), and the disk hangs: the window does not stand there longer than it was told, and nothing is lost
    mail_files_begin();
    Db *s = shut();
    if (!run) {
        puts_one(s, "op/0", "there"), full = true; puts_one(s, "op/1", "refused"), jmap_db_commit(s, false);
        atomic_store(&hangs, true), on_write = stands_still;
        pthread_t t;
        pthread_create(&t, NULL, closes, s), pthread_detach(t), usleep(200000);
        const double from = now_s();
        mail_files_end(.3);
        if (now_s() - from > 3) WRONG("the window stood for %.1f s", now_s() - from);
        kill(getpid(), SIGKILL);
    }
    closed = false;
    MUST(jmap_db_unlock(s, "op", NULL) && has(s, "op/0", "there") && has(s, "op/1", "refused"));
    jmap_db_close(s);
}
static bool second_hangs(const char *path, off_t at, i64 size) { (void)at, (void)size; if (strstr(path, "/chosen.new")) { usleep(20000); if (atomic_fetch_add(&step, 1)) pause(); } return false; }
static void chosen_twice(int run) { // a small file is chosen twice: the disk has the first word, hangs with the second, and what waits has been put together since. Killed then, the second one is there
    char path[300];
    Buf b = {0};
    snprintf(path, sizeof path, "%s/chosen", root);
    if (!run) {
        mail_files_begin(), on_write = second_hangs;
        small_up(path, "one", 3, 0600, NULL, NULL), small_up(path, "two", 3, 0600, NULL, NULL);
        for (int i = 0; i < 5000 && atomic_load(&step) < 2; i++) usleep(1000);
        pthread_mutex_lock(&line_mu);
        MUST(line.n == 1 && ram_over());
        kill(getpid(), SIGKILL);
    }
    mail_files_begin();
    MUST(read_file(path, &b) && str_eq(b.p, "two"));
}
static bool fresh(void) {
    char c[600];
    memset(w, 0, sizeof *w);
    snprintf(c, sizeof c, "rm -rf %s/* && mkdir -p %s/live %s/sure && mkdir -m 700 %s/run", root, root, root, root);
    return !system(c);
}
static bool single(const char *name, void (*fn)(int run), int runs) {
    bool ok = fresh();
    atomic_store(&w->left, -1);
    for (int run = -1; ok && run < runs; run++) { // first of all there is a key
        w->lives++, atomic_flag_clear(&w->mu);
        const pid_t pid = fork();
        if (!pid) { alarm(60); snprintf(data, sizeof data, "%s", dir_data()); if (run < 0) jmap_db_close(jmap_db_open("local")); else fn(run); fflush(stdout); _exit(0); }
        int st;
        waitpid(pid, &st, 0);
        ok = WIFEXITED(st) ? !WEXITSTATUS(st) : WTERMSIG(st) == SIGKILL;
        if (!ok) printf("%s, run %d: ended with %x\n", name, run, st);
    }
    return ok;
}
static int singles(void) {
    return !single("race", race, 1) + !single("memory full too", memory_full_too, 3) + !single("place moves", place_moves, 1) + !single("sync between", sync_between, 1) + !single("ends while hanging", ends_while_hanging, 2) + !single("chosen twice", chosen_twice, 2);
}
static bool history(u32 no) {
    if (!fresh()) return false;
    seed = no, rng = no * 2654435761u | 1;
    for (int i = 0; i < 5; i++) rnd(2);
    for (int i = 0; i < KEYS; i++) w->k[i].n = 1; // it is not there
    const int lives = 3 + (int)rnd(8);
    for (int l = 0; l <= lives; l++) {
        w->lives++, atomic_flag_clear(&w->mu);
        atomic_store(&w->left, l < lives && rnd(2) ? 1 + (int)rnd(rnd(2) ? 40 : 300) : -1);
        const u32 next = rnd(1u << 31);
        const pid_t pid = fork();
        if (!pid) { rng = next | 1; alarm(40); snprintf(data, sizeof data, "%s", dir_data()); life(l == lives); fflush(stdout); _exit(0); }
        int st;
        waitpid(pid, &st, 0);
        snprintf(data, sizeof data, "%s/data/fosta", root);
        if (WIFEXITED(st) ? WEXITSTATUS(st) != 0 : WTERMSIG(st) != SIGKILL) { if (!WIFEXITED(st) || WEXITSTATUS(st) != 3) printf("seed %u, life %d: ended with %x\n", no, w->lives, st); return false; }
        if (l < lives && rnd(2)) {
            SAY("the power goes"), w->power++;
            atomic_store(&w->left, -1), atomic_flag_clear(&w->mu), power_goes();
            for (int i = 0; i < KEYS; i++) w->k[i].kept = w->k[i].sure;
        } else w->kills++;
    }
    return true;
}
int main(int argc, char **argv) {
    w = mmap(NULL, sizeof *w, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (w == MAP_FAILED || !mkdtemp(root)) return 1;
    char env[200];
    snprintf(env, sizeof env, "%s/data", root); setenv("XDG_DATA_HOME", env, 1);
    snprintf(env, sizeof env, "%s/cache", root); setenv("XDG_CACHE_HOME", env, 1);
    snprintf(env, sizeof env, "%s/config", root); setenv("XDG_CONFIG_HOME", env, 1);
    snprintf(env, sizeof env, "%s/run", root); setenv("XDG_RUNTIME_DIR", env, 1);
    const u32 first = argc > 1 ? (u32)strtoul(argv[1], NULL, 10) : 1, many = argc > 1 && str_eq(argv[1], "singles") ? 0 : argc > 2 ? (u32)strtoul(argv[2], NULL, 10) : argc > 1 ? 1 : 100;
    loud = argc == 2;
    if (!loud) { const int none = (int)syscall(SYS_openat, AT_FDCWD, "/dev/null", O_WRONLY, 0); dup2(none, 2); }
    int wrong = argc == 1 || str_eq(argv[1], "singles") ? singles() : 0, power = 0, kills = 0, opened = 0, groups = 0, fails = 0, notes = 0;
    for (u32 i = first; i < first + many; i++) wrong += !history(i), power += w->power, kills += w->kills, opened += w->opened, groups += w->groups, fails += w->fails, notes += w->notes_full;
    for (int i = 0; argc == 1 && i < 2; i++) wrong += !history((const u32[]){824, 3538}[i]); // of a group taken out of the box a part was there
    snprintf(env, sizeof env, "rm -rf %s", root);
    if (system(env)) wrong++;
    printf("%u histories: %d power cuts, %d kills or ends, %d times opened, %d groups, the disk failed %d times, no room in memory %d times; %d wrong\n", many, power, kills, opened, groups, fails, notes, wrong);
    return wrong != 0;
}
