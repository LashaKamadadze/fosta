// The disk. Of every file two contents are kept, what a process reads and what the disk has for certain; of the names as well
#include "sim.h"
#include "real.h"

#define D (W->disk)
static Ino *ino(int i) { return &D.inos.v[i]; }

// ── Names ───────────────────────────────────────────────────────
static int name_at(const Names *n, const char *path) { for (int i = 0; i < n->n; i++) if (!strcmp(n->v[i].path, path)) return i; return -1; }
static void name_set(Names *n, const char *path, int to) {
    int i = name_at(n, path);
    if (to < 0) { if (i >= 0) w_free(n->v[i].path), n->v[i] = n->v[--n->n]; return; }
    if (i >= 0) n->v[i].ino = to; else w_push(n, ((Name){w_dup(path), to}));
}
static bool below(const char *path, const char *dir) { size_t n = strlen(dir); return !strncmp(path, dir, n) && path[n] == '/'; }
static void name_move(Names *n, const char *from, const char *to) {
    int i = name_at(n, from);
    if (i < 0) return;
    int what = n->v[i].ino;
    name_set(n, from, -1);
    name_set(n, to, what);
    for (int k = 0; k < n->n; k++) if (below(n->v[k].path, from)) {
        char p[2400];
        snprintf(p, sizeof p, "%s%s", to, n->v[k].path + strlen(from));
        w_free(n->v[k].path);
        n->v[k].path = w_dup(p);
    }
}
static void op_apply(Names *n, const NameOp *o) { if (o->to) name_move(n, o->path, o->to); else name_set(n, o->path, o->ino); }
#define NAMES ((W->mood.fs == FS_EXT4 ? 5 : 30) * SECOND) // after so long the kernel brings the names by itself
static void op_note(const char *path, const char *to, int is) {
    NameOp o = {W->now, w_dup(path), w_dup(to), is, to && is >= 0 && ino(is)->synced && ino(is)->synced > W->now - NAMES};
    w_push(&D.ops, o);
    op_apply(&D.now, &o);
}
static void ops_keep(int n) { // the first n are on the disk
    for (int i = 0; i < n; i++) { op_apply(&D.kept, &D.ops.v[i]); w_free(D.ops.v[i].path); w_free(D.ops.v[i].to); }
    memmove(D.ops.v, D.ops.v + n, (size_t)(D.ops.n - n) * sizeof *D.ops.v);
    D.ops.n -= n;
}
static void op_take(int i) { // this one alone is on the disk
    NameOp o = D.ops.v[i];
    op_apply(&D.kept, &o);
    memmove(D.ops.v + i, D.ops.v + i + 1, (size_t)(--D.ops.n - i) * sizeof o);
    w_free(o.path), w_free(o.to);
}
static bool same_name(const NameOp *a, const NameOp *b) { return !strcmp(a->path, b->path) || (a->to && !strcmp(a->to, b->path)) || (b->to && (!strcmp(a->path, b->to) || (a->to && !strcmp(a->to, b->to)))); }
static int op_take_after(int i) { // and before it what was done to the same names earlier: else a name that was used before, for a file that is gone, would take away the one that stands there now. How many went
    int gone = 0;
    for (int k = 0; k < i - gone;) if (same_name(&D.ops.v[k], &D.ops.v[i - gone])) gone += op_take_after(k), k = 0; else k++;
    op_take(i - gone);
    return gone + 1;
}
// btrfs writes to its log what concerns this file: its birth, its renaming, and the folders above it. Of other files only what the log has already:
// a file that was brought to the disk not long ago and renamed since is noted there anew (btrfs_log_new_name), and the log goes out as a whole
static void names_of(int what) {
    for (int i = 0; i < D.ops.n;) {
        const NameOp *o = &D.ops.v[i];
        bool above = false;
        for (int k = 0; k < D.now.n && !o->to && o->ino >= 0 && ino(o->ino)->dir; k++) above |= D.now.v[k].ino == what && below(D.now.v[k].path, o->path);
        for (int k = 0; k < 2 && ino(what)->dir; k++) { // the folder itself was brought: what was made, renamed or taken away in it
            const char *p = k ? o->to : o->path, *end = p ? strrchr(p, '/') : NULL;
            for (int d = 0; d < D.now.n && end; d++) above |= D.now.v[d].ino == what && strlen(D.now.v[d].path) == (size_t)(end - p) && !strncmp(D.now.v[d].path, p, (size_t)(end - p));
        }
        if (above || (W->mood.fs == FS_BTRFS && o->noted) || (o->ino == what && !(W->mood.fs == FS_ANY && o->to))) i += 1 - op_take_after(i); else i++;
    }
}
static const char *plain(const char *path, char out[1200]) { // no slash at the end, and none twice
    size_t n = 0;
    for (const char *s = path; *s && n < 1190; s++) if (*s != '/' || !n || out[n - 1] != '/') out[n++] = *s;
    while (n > 1 && out[n - 1] == '/') n--;
    out[n] = 0;
    return out;
}
int disk_find(const char *path) { char p[1200]; int i = name_at(&D.now, plain(path, p)); return i < 0 ? -1 : D.now.v[i].ino; }
static bool parent_there(const char *path) {
    char p[1200];
    snprintf(p, sizeof p, "%s", path);
    char *end = strrchr(p, '/');
    if (!end || end == p) return true;
    *end = 0;
    int i = disk_find(p);
    return i >= 0 && ino(i)->dir;
}
static int ino_new(bool dir, int mode) { w_push(&D.inos, ((Ino){.used = true, .dir = dir, .mode = mode & 0777, .mtime = W->now + W->wall})); return D.inos.n - 1; }

// ── What is not certain yet ─────────────────────────────────────
static void keep(Ino *f) { if (f->dirty) bytes_set(&f->kept, f->now.p, f->now.n), f->dirty = false; }
static void changed(Ino *f) { f->mtime = W->now + W->wall; if (!f->dirty) f->dirty = true, f->dirtied = W->now; }
const char *const FS_NAMES[FS_COUNT] = {"ext4", "btrfs", "POSIX"};
void disk_tick(void) { // by itself the kernel brings names with the next commit, after 5 seconds on ext4 and 30 on btrfs, and contents after 30
    int n = 0;
    while (n < D.ops.n && D.ops.v[n].at < W->now - NAMES) n++;
    ops_keep(n);
    for (int i = 0; i < D.inos.n; i++) if (ino(i)->dirty && ino(i)->dirtied < W->now - 30 * SECOND) keep(ino(i));
}
#define DATA "/home/sim/data/fosta/"
#define RAM "/home/sim/run/"
i64 disk_sure_to(const char *path) { int i = disk_find(path); return i < 0 ? 0 : ino(i)->dirty ? ino(i)->dirtied : W->now; }
bool disk_has_copy(i64 since) { // and the store with its key: without that nobody can open it
    const int key = name_at(&D.kept, DATA "secrets/store");
    if (key < 0 || D.kept.v[key].ino != disk_find(DATA "secrets/store") || ino(D.kept.v[key].ino)->dirty) return false;
    for (int i = 0; i < D.kept.n; i++) {
        const char *p = D.kept.v[i].path, *name = strrchr(p, '/');
        if (str_starts(p, DATA "letters/") && !strstr(name, ".new") && !strstr(name, "key") && ino(D.kept.v[i].ino)->kept.n && ino(D.kept.v[i].ino)->synced > MAX(since, W->began)) return true; // of this life: one from before may be of another letter, or sealed with a key that is lost
    }
    return false;
}
void disk_power_cut(void) {
    disk_tick();
    const int secrets = disk_find(DATA "secrets/store");
    W->log_sure = disk_sure_to(DATA "local.log");
    for (int i = D.now.n; i-- > 0;) if (str_starts(D.now.v[i].path, RAM)) name_set(&D.now, D.now.v[i].path, -1);
    for (int i = 0; i < D.inos.n; i++) if (ino(i)->ram) ino(i)->dirty = false;
    ops_keep(dice(R_DISK, D.ops.n + 1));
    for (int i = 0; i < D.inos.n; i++) {
        Ino *f = ino(i);
        if (!f->dirty) continue;
        enum { SECTOR = 512, PAGE = 4096 };
        Bytes is = {0};
        if (W->mood.fs != FS_ANY) { // what was appended is there up to some point, and right up to there: size and contents go together
            size_t same = 0;
            while (same < f->now.n && same < f->kept.n && f->now.p[same] == f->kept.p[same]) same++;
            const bool fresh = chance(R_DISK, .7);
            size_t to = same + (size_t)dice(R_DISK, (int)(f->now.n - same) + 1);
            to = chance(R_DISK, .3) ? f->now.n : MAX(to / PAGE * PAGE, same);
            if (fresh) bytes_add(&is, f->now.p, to); else bytes_add(&is, f->kept.p, f->kept.n);
            if (fresh && f->kept.n > same && f->now.n >= f->kept.n) { // written into room that was there already: its size stays, and each page goes by itself
                if (to < f->kept.n) bytes_add(&is, f->kept.p + to, f->kept.n - to);
                for (size_t at = same / PAGE * PAGE; at < f->kept.n; at += PAGE) { const Bytes *from = chance(R_DISK, .5) ? &f->now : &f->kept; memcpy(is.p + at, from->p + at, MIN(PAGE, f->kept.n - at)); }
            }
            say("disk: after the cut, file %d has %zu bytes (it had %zu, of which certain %zu), %s", i, is.n, f->now.n, f->kept.n, FS_NAMES[W->mood.fs]);
            bytes_set(&f->now, is.p, is.n), bytes_set(&f->kept, is.p, is.n), bytes_free(&is);
            f->dirty = false;
            continue;
        }
        int way = dice(R_DISK, 4); // 0 nothing of it, 1 all, else each page by itself, and one torn
        size_t size = way == 0 ? f->kept.n : way == 1 || chance(R_DISK, .5) ? f->now.n : f->kept.n;
        for (size_t at = 0; at < size; at += PAGE) {
            u8 page[PAGE] = {0};
            bool fresh = way == 1 || (way && chance(R_DISK, .5));
            const Bytes *from = fresh ? &f->now : &f->kept, *other = fresh ? &f->kept : &f->now;
            if (at < from->n) memcpy(page, from->p + at, MIN(PAGE, from->n - at));
            if (way > 1 && !dice(R_DISK, 6)) { // torn between two sectors
                size_t cut = (size_t)(1 + dice(R_DISK, 7)) * SECTOR;
                memset(page + cut, 0, PAGE - cut);
                if (at + cut < other->n) memcpy(page + cut, other->p + at + cut, MIN(PAGE - cut, other->n - at - cut));
            }
            bytes_add(&is, page, MIN(PAGE, size - at));
        }
        say("disk: after the cut, file %d has %zu bytes (it had %zu, of which certain %zu), way %d", i, is.n, f->now.n, f->kept.n, way);
        bytes_set(&f->now, is.p, is.n);
        bytes_set(&f->kept, is.p, is.n);
        bytes_free(&is);
        f->dirty = false;
    }
    while (D.now.n) name_set(&D.now, D.now.v[0].path, -1);
    for (int i = 0; i < D.kept.n; i++) name_set(&D.now, D.kept.v[i].path, D.kept.v[i].ino);
    for (int i = 0; i < D.ops.n; i++) w_free(D.ops.v[i].path), w_free(D.ops.v[i].to);
    D.ops.n = 0;
    if (disk_find(DATA "secrets/store") != secrets) W->key_old = true;
}
bool disk_full(void) { return W->now < D.full_until; }
static size_t room_for(size_t n) {
    if (!disk_full()) return n;
    n = MIN(n, D.room);
    D.room -= n;
    return n;
}
static void takes(double a, double b) { // milliseconds, or seconds while it is slow
    double ms = W->now < D.slow_until ? between(R_DISK, 200, 4000) : between(R_DISK, a, b);
    const i64 from = W->now;
    pass_time((i64)(ms * 1e6));
    still_disk(from);
}

// ── With descriptors ────────────────────────────────────────────
static struct { int ino, fd; } locks[64]; // of flock
int disk_flock(Fd *f, int how) {
    for (;;) {
        int at = -1, room = -1;
        for (int i = 0; i < COUNT(locks); i++) { if (locks[i].fd && locks[i].ino == f->ino) at = i; if (!locks[i].fd) room = i; }
        bool mine = at >= 0 && fd_of(locks[at].fd) == f;
        if (how & LOCK_UN) { if (mine) locks[at].fd = 0, rouse(locks, true); return 0; }
        if (at < 0 || mine) {
            if (at < 0) { if (room < 0) sim_bug("too many flocks"); locks[room].ino = f->ino; for (int fd = FD_FIRST; fd < FD_FIRST + FDS; fd++) if (fd_of(fd) == f) locks[room].fd = fd; }
            return 0;
        }
        if (how & LOCK_NB) { errno = EWOULDBLOCK; return -1; }
        sleep_on(locks, 0);
    }
}
static void freed(int i) { // it has lost its last name, or was closed: its room is there for others once it has neither a name nor anybody who has it open
    if (!disk_full()) return;
    for (int k = 0; k < D.now.n; k++) if (D.now.v[k].ino == i) return;
    const int error = errno; // fd_of says EBADF where there is none
    bool open_ = false;
    for (int fd = FD_FIRST; fd < FD_FIRST + FDS; fd++) open_ |= fd_of(fd) && fd_of(fd)->kind == FD_FILE && fd_of(fd)->ino == i;
    errno = error;
    if (!open_) D.room += ino(i)->now.n;
}
void disk_closed(Fd *f) { disk_flock(f, LOCK_UN); const int i = f->ino; f->kind = FD_FREE; freed(i); }
ssize_t disk_pread(Fd *f, void *p, size_t n, off_t at) {
    const Bytes *b = &ino(f->ino)->now;
    if ((size_t)at >= b->n) return 0;
    n = MIN(n, b->n - (size_t)at);
    memcpy(p, b->p + at, n);
    return (ssize_t)n;
}
static void put(Ino *i, const void *p, size_t n, size_t at) {
    static const u8 zero[4096];
    while (i->now.n < at) bytes_add(&i->now, zero, MIN(sizeof zero, at - i->now.n));
    size_t over = MIN(n, i->now.n - at);
    memcpy(i->now.p + at, p, over);
    bytes_add(&i->now, (const u8 *)p + over, n - over);
    changed(i);
}
ssize_t disk_pwrite(Fd *f, const void *p, size_t n, off_t at) {
    Strike h = effect("write", n);
    Ino *i = ino(f->ino);
    size_t want = h.kind ? h.torn : n;
    if (W->mood.short_io && !h.kind && n > 1 && !dice(R_DISK, 12)) want = 1 + (size_t)dice(R_DISK, (int)MIN(n - 1, 1 << 20));
    size_t old = (size_t)at < i->now.n ? MIN(want, i->now.n - (size_t)at) : 0, got = i->ram ? want : old + room_for(want - old); // what overwrites needs no room
    watch_bytes("the disk", p, got);
    if (got) put(i, p, got, (size_t)at);
    effect_end(h);
    if (i->ram) turn(); else takes(.004, .05);
    if (!got && n) { step("full", (i64)n, 0); errno = ENOSPC; return -1; }
    return (ssize_t)got;
}
int disk_sync(Fd *f) {
    Strike h = effect("fsync", 0);
    // What others write while the disk is busy with it may be there or not, and nobody has been promised it: only what stood there when it was asked for is certain (890)
    Bytes was = {0};
    bytes_set(&was, ino(f->ino)->now.p, ino(f->ino)->now.n);
    const i64 from = W->now;
    takes(.2, 6);
    Ino *i = ino(f->ino);
    // Two may wait for the same file, and the one that asked first be told last: what the other one was promised meanwhile stays certain
    if (i->dirty && from >= i->synced) bytes_set(&i->kept, was.p, was.n), i->dirty = i->now.n != was.n || memcmp(i->now.p, was.p, was.n), i->dirtied = from;
    bytes_free(&was);
    i->synced = MAX(i->synced, from);
    int names = 0;
    while (names < D.ops.n && D.ops.v[names].at <= from) names++;
    if (W->mood.fs == FS_EXT4) ops_keep(names); // the journal has one order: all names up to then
    else names_of(f->ino);
    effect_end(h);
    return 0;
}
int disk_allocate(Fd *f, off_t to) { // all of it, or nothing
    turn(); // somebody else may make a file in it, and all of them lie elsewhere then: none is held over a turn
    if ((size_t)to <= ino(f->ino)->now.n) return 0;
    if (disk_full() && D.room < (size_t)to - ino(f->ino)->now.n) { step("full", (i64)to, 0); errno = ENOSPC; return -1; }
    Strike h = effect("allocate", 0);
    put(ino(f->ino), "", 0, (size_t)to);
    effect_end(h);
    return 0;
}
int disk_truncate(Fd *f, off_t n) {
    Strike h = effect("truncate", 0);
    Ino *i = ino(f->ino);
    if ((size_t)n < i->now.n) i->now.n = (size_t)n; else put(i, "", 0, (size_t)n);
    changed(i);
    effect_end(h);
    turn();
    return 0;
}
void disk_stat(int i, struct stat *st) {
    const Ino *f = ino(i);
    *st = (struct stat){.st_ino = (ino_t)i + 1, .st_dev = 1, .st_mode = (mode_t)f->mode | (f->dir ? S_IFDIR : S_IFREG), .st_nlink = 1, .st_uid = 1000, .st_gid = 100, .st_size = (off_t)f->now.n,
                        .st_blksize = 4096, .st_blocks = (blkcnt_t)(f->now.n + 511) / 512, .st_mtim = {f->mtime / SECOND, f->mtime % SECOND}};
    st->st_ctim = st->st_atim = st->st_mtim;
}

// ── With paths ──────────────────────────────────────────────────
static int none(void) { errno = ENOENT; return -1; }
int __wrap_open(const char *path, int flags, ...) {
    va_list ap;
    va_start(ap, flags);
    int mode = flags & O_CREAT ? va_arg(ap, int) : 0;
    va_end(ap);
    if (!sim_on) return __real_open(path, flags, mode);
    turn();
    char p[1200];
    plain(path, p);
    int i = disk_find(p);
    if (i >= 0 && (flags & O_CREAT) && (flags & O_EXCL)) { errno = EEXIST; return -1; }
    if (i >= 0 && ino(i)->dir && (flags & (O_WRONLY | O_RDWR))) { errno = EISDIR; return -1; }
    if (i < 0) {
        if (!(flags & O_CREAT) || !parent_there(p)) return none();
        Strike h = effect("create", 0);
        i = ino_new(false, mode & ~022);
        ino(i)->ram = str_starts(p, RAM);
        if (ino(i)->ram) name_set(&D.now, p, i); else op_note(p, NULL, i);
        effect_end(h);
    } else if ((flags & O_TRUNC) && ino(i)->now.n) {
        Strike h = effect("empty", 0);
        ino(i)->now.n = 0;
        changed(ino(i));
        effect_end(h);
    }
    int fd = fd_new(FD_FILE);
    if (fd < 0) return -1;
    fd_of(fd)->ino = i, fd_of(fd)->flags = flags;
    say("open %s: %d, file %d", p, fd, i);
    return fd;
}
static int stat_path(const char *path, struct stat *st) { turn(); int i = disk_find(path); if (i < 0) return none(); disk_stat(i, st); return 0; }
int __wrap_stat(const char *path, struct stat *st) { return sim_on ? stat_path(path, st) : __real_stat(path, st); }
int __wrap_lstat(const char *path, struct stat *st) { return sim_on ? stat_path(path, st) : __real_lstat(path, st); }
int __wrap_access(const char *path, int how) { if (!sim_on) return __real_access(path, how); turn(); return disk_find(path) < 0 ? none() : 0; }
int __wrap_mkdir(const char *path, mode_t mode) {
    if (!sim_on) return __real_mkdir(path, mode);
    turn();
    char p[1200];
    if (disk_find(plain(path, p)) >= 0) { errno = EEXIST; return -1; }
    if (!parent_there(p)) return none();
    if (disk_full() && !D.room) { errno = ENOSPC; return -1; }
    Strike h = effect("mkdir", 0);
    op_note(p, NULL, ino_new(true, (int)mode));
    effect_end(h);
    return 0;
}
int __wrap_rename(const char *from, const char *to) {
    if (!sim_on) return __real_rename(from, to);
    turn();
    char a[1200], b[1200];
    if (disk_find(plain(from, a)) < 0 || !parent_there(plain(to, b))) return none();
    Strike h = effect("rename", 0);
    say("rename %s to %s", a, b);
    const int old = disk_find(b);
    op_note(a, b, disk_find(a));
    if (old >= 0) freed(old);
    effect_end(h);
    return 0;
}
static int gone(const char *path) {
    turn();
    char p[1200];
    if (disk_find(plain(path, p)) < 0) return none();
    Strike h = effect("unlink", 0);
    say("unlink %s", p);
    const int old = disk_find(p);
    if (ino(old)->ram) name_set(&D.now, p, -1); else op_note(p, NULL, -1);
    freed(old);
    effect_end(h);
    return 0;
}
int __wrap_unlink(const char *path) { return sim_on ? gone(path) : __real_unlink(path); }
int __wrap_fchmod(int fd, mode_t mode) { if (!sim_on) return __real_fchmod(fd, mode); Fd *f = fd_of(fd); if (f && f->kind == FD_FILE) ino(f->ino)->mode = (int)mode & 0777; return 0; }
int __wrap_chmod(const char *path, mode_t mode) { if (!sim_on) return __real_chmod(path, mode); turn(); int i = disk_find(path); if (i < 0) return none(); ino(i)->mode = (int)mode & 0777; return 0; }
int __wrap_utimensat(int dir, const char *path, const struct timespec t[2], int flags) {
    if (!sim_on) return __real_utimensat(dir, path, t, flags);
    int i = disk_find(path);
    if (i < 0) return none();
    ino(i)->mtime = t ? t[1].tv_sec * SECOND + t[1].tv_nsec : W->now + W->wall;
    return 0;
}
char *__wrap_realpath(const char *path, char *out) {
    if (!sim_on) return __real_realpath(path, out);
    char p[1200];
    if (disk_find(plain(path, p)) < 0) { none(); return NULL; }
    return out ? strcpy(out, p) : strdup(p);
}
char *__wrap___realpath_chk(const char *path, char *out, size_t n);
char *__wrap___realpath_chk(const char *path, char *out, size_t n) { (void)n; return __wrap_realpath(path, out); }

// ── Directories ─────────────────────────────────────────────────
typedef struct { char path[1200]; int at, n; char **names; struct dirent e; } Dir;
static int by_name(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }
DIR *__wrap_opendir(const char *path) {
    if (!sim_on) return __real_opendir(path);
    turn();
    int i = disk_find(path);
    if (i < 0) { none(); return NULL; }
    if (!ino(i)->dir) { errno = ENOTDIR; return NULL; }
    Dir *d = xcalloc(1, sizeof *d);
    plain(path, d->path);
    size_t n = strlen(d->path);
    d->names = xcalloc((size_t)D.now.n + 1, sizeof *d->names);
    for (int k = 0; k < D.now.n; k++) if (below(D.now.v[k].path, d->path) && !strchr(D.now.v[k].path + n + 1, '/')) d->names[d->n++] = xstrdup(D.now.v[k].path + n + 1);
    qsort(d->names, (size_t)d->n, sizeof *d->names, by_name);
    for (int k = d->n - 1; k > 0; k--) { int o = dice(R_DISK, k + 1); char *t = d->names[k]; d->names[k] = d->names[o]; d->names[o] = t; } // a directory has no order
    return (DIR *)d;
}
struct dirent *__wrap_readdir(DIR *dir) {
    if (!sim_on) return __real_readdir(dir);
    Dir *d = (Dir *)dir;
    if (d->at >= d->n) return NULL;
    d->e = (struct dirent){.d_ino = 1, .d_type = DT_UNKNOWN};
    snprintf(d->e.d_name, sizeof d->e.d_name, "%s", d->names[d->at++]);
    return &d->e;
}
int __wrap_closedir(DIR *dir) {
    if (!sim_on) return __real_closedir(dir);
    Dir *d = (Dir *)dir;
    for (int i = 0; i < d->n; i++) free(d->names[i]);
    free(d->names), free(d);
    return 0;
}
// "directory descriptor" of such a one is its address, looked up again below
static Dir *dir_open;
int __wrap_dirfd(DIR *dir) { if (!sim_on) return __real_dirfd(dir); dir_open = (Dir *)dir; return -100000; }
static const char *in_dir(const char *name, char out[1500]) { snprintf(out, 1500, "%s/%s", dir_open->path, name); return out; }
int __wrap_fstatat(int fd, const char *name, struct stat *st, int flags) {
    if (!sim_on) return __real_fstatat(fd, name, st, flags);
    char p[1500];
    if (fd != -100000) sim_bug("fstatat with another kind of directory");
    return stat_path(in_dir(name, p), st);
}
int __wrap_unlinkat(int fd, const char *name, int flags) {
    if (!sim_on) return __real_unlinkat(fd, name, flags);
    char p[1500];
    if (fd != -100000) sim_bug("unlinkat with another kind of directory");
    return gone(in_dir(name, p));
}
DIR *__wrap_fdopendir(int fd) { if (!sim_on) return __real_fdopendir(fd); errno = ENOTDIR; return NULL; }

void disk_put(const char *path, const void *p, size_t n, int mode) { // and it is certain
    for (const char *s = strchr(path + 1, '/'); s; s = strchr(s + 1, '/')) {
        char dir[1200];
        snprintf(dir, sizeof dir, "%.*s", (int)(s - path), path);
        if (disk_find(dir) < 0) { int i = ino_new(true, 0700); name_set(&D.now, dir, i); name_set(&D.kept, dir, i); }
    }
    int i = ino_new(!p, mode);
    if (p) bytes_set(&ino(i)->now, p, n), bytes_set(&ino(i)->kept, p, n);
    name_set(&D.now, path, i), name_set(&D.kept, path, i);
}
void disk_remove(const char *path) { name_set(&D.now, path, -1), name_set(&D.kept, path, -1); }
void disk_rot(void) { // no power cut does this, a bad block or a hand does: one byte in the middle of the letters that are kept here is another
    for (int i = 0; i < D.now.n; i++) {
        const char *name = strrchr(D.now.v[i].path, '/');
        Ino *f = ino(D.now.v[i].ino);
        if (!name || !str_starts(name, "/mail-") || f->dir || f->now.n < 200) continue;
        const int at = dice(R_ROT, W->all_rot ? 32 : (int)f->now.n); // the first 32 belong to all of it
        f->now.p[at] ^= (u8)(1 + dice(R_ROT, 255));
        keep(f), bytes_set(&f->kept, f->now.p, f->now.n);
        say("disk: byte %d of %s is another", at, D.now.v[i].path);
    }
}
