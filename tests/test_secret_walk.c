// uses: base/base.c crypto/*.c sys/wire.c sys/dh.c
// The store of passwords in every world it may find itself in: what it held before, how it stands with the file, the chip and the keyring, what is asked of it, and at every
// single step a failure, the end of the program, or another program that does something of its own. tests/secret_judge.h says what may be true afterwards.
// WALK=n takes every n-th case only (and SEED the first one); WORKERS=n so many processes. LOUD=number: that one case, with what happens in it
#include "base/base.h"
#include "secret_judge.h"
#include "sys/dbus.h"
#include "sys/dh.h"
#include "sys/tpm.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <setjmp.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <ucontext.h>
#include <unistd.h>

// ── The world ───────────────────────────────────────────────────
typedef enum { CHIP_NONE, CHIP_THERE, CHIP_GONE, CHIP_BACK, CHIP_SLOW, CHIPS } Chip;            // back: it returns in the middle
typedef enum { RING_IS_NONE, RING_IS_THERE, RING_IS_LOCKED, RING_IS_MAD, RING_IS_DYING, RINGS } Ring; // mad: answers that mean nothing; dying: gone after some calls
typedef enum { FILE_IS_GOOD, FILE_IS_DAMAGED, FILE_IS_UNREADABLE, FILES_ } Disk;
enum { COLLECTIONS = 2, ITEMS = 6 };
typedef struct { bool used; int collection; char account[40], kind[20], value[40]; } Item;
typedef struct { Chip chip; Ring ring; Disk disk; bool no_id, plain_disk; int calls; Item item[ITEMS]; } World; // plain_disk: no hard links, and folders cannot be synced
static World the;
static char root[60], secrets[120];

// ── What happens at a step ──────────────────────────────────────
typedef enum { CALM, KILL, CUT, FAIL_CUT, FAIL, ACT_AND_FAIL, RUBBISH, OTHER, WHATS } What; // cut: the power. What a folder has been told since it was last brought to the disk is gone, and what of a file was not brought there. Fail cut: first something fails, and when all has been said the power goes
static struct { bool on; What what; int at, step; bool other_runs, fired; } now;
static jmp_buf ended;
static int fds[64], n_fds;      // what the killed one had open
static bool loud;
static void switch_to_other(void);
static bool step(const char *name) { // true: this one fails
    if (!now.on || now.other_runs) { if (loud && now.on) printf("      other: %s\n", name); return false; }
    now.step++;
    if (loud) printf("   %3d %s%s\n", now.step, name, now.step == now.at ? "   <---" : "");
    if (the.chip == CHIP_BACK && now.step == 6) the.chip = CHIP_THERE;
    if (now.step != now.at) return false;
    now.fired = true;
    switch (now.what) {
    case CALM: case WHATS: return false;
    case KILL: case CUT: for (int i = 0; i < n_fds; i++) syscall(SYS_close, fds[i]); n_fds = 0; longjmp(ended, 1);
    case FAIL: case FAIL_CUT: case ACT_AND_FAIL: case RUBBISH: errno = EIO; return true;
    case OTHER: switch_to_other(); return false;
    }
    return false;
}
#define CUTS(what) ((what) == CUT || (what) == FAIL_CUT)
static bool ours(const char *path) { return path && !strncmp(path, secrets, strlen(secrets)); }
static int open_it(const char *path, int flags, int mode) {
    if (ours(path)) {
        if (step("open")) return -1;
        if (the.disk == FILE_IS_UNREADABLE && str_ends(path, "/store") && (flags & O_ACCMODE) == O_RDONLY) { errno = EACCES; return -1; }
    }
    if (!strcmp(path, "/etc/machine-id")) {
        if (step("open machine-id") || the.no_id) { errno = EIO; return -1; }
        static char id[90];
        snprintf(id, sizeof id, "%s/id", root);
        path = id;
    }
    const int fd = (int)syscall(SYS_openat, AT_FDCWD, path, flags, mode);
    if (fd >= 0 && now.on && !now.other_runs && n_fds < COUNT(fds)) fds[n_fds++] = fd;
    return fd;
}
int open(const char *path, int flags, ...) {
    va_list ap;
    va_start(ap, flags);
    const int mode = flags & O_CREAT ? va_arg(ap, int) : 0;
    va_end(ap);
    return open_it(path, flags, mode);
}
int __open_2(const char *path, int flags) { return open_it(path, flags, 0); } // the names under which clang calls them with _FORTIFY_SOURCE
int close(int fd) { for (int i = 0; i < n_fds && !now.other_runs; i++) if (fds[i] == fd) fds[i] = fds[--n_fds]; return (int)syscall(SYS_close, fd); }
static ssize_t read_it(int fd, void *p, size_t n) { if (now.on && step("read")) return -1; return syscall(SYS_read, fd, p, n); }
ssize_t read(int fd, void *p, size_t n) { return read_it(fd, p, n); }
static ino_t unwritten_ones[16]; // files with something in them that is not on the disk yet
static ino_t ino_of(int fd) { struct stat st; return fstat(fd, &st) ? 0 : st.st_ino; }
static void mark(ino_t which, bool dirty) {
    for (int i = 0; i < COUNT(unwritten_ones); i++) if (unwritten_ones[i] == which) unwritten_ones[i] = 0;
    for (int i = 0; dirty; i++) {
        if (i == COUNT(unwritten_ones)) die("too many files");
        if (!unwritten_ones[i]) { unwritten_ones[i] = which; return; }
    }
}
static bool marked(ino_t which) { for (int i = 0; i < COUNT(unwritten_ones); i++) if (unwritten_ones[i] == which) return true; return false; }
ssize_t __read_chk(int fd, void *p, size_t n, size_t room) { (void)room; return read_it(fd, p, n); }
ssize_t write(int fd, const void *p, size_t n) { if (now.on && fd > 2) mark(ino_of(fd), true); if (now.on && fd > 2 && step("write")) { if (now.what == ACT_AND_FAIL) syscall(SYS_write, fd, p, n / 2); return -1; } return syscall(SYS_write, fd, p, n); }
static void folder_on_disk(void);
int fsync(int fd) {
    struct stat st;
    if (now.on && step("fsync")) return -1;
    if (fstat(fd, &st)) return 0;
    if (!S_ISDIR(st.st_mode)) { mark(st.st_ino, false); return 0; }
    if (the.plain_disk) { errno = EINVAL; return -1; }
    if (now.on && CUTS(now.what)) folder_on_disk();
    return 0;
}
#define ACTS(name, ...) do { const bool no = step(#name); if (no && now.what != ACT_AND_FAIL) return -1; const int r = (int)syscall(__VA_ARGS__); if (no) { errno = EIO; return -1; } return r; } while (0)
int rename(const char *a, const char *b) { ACTS(rename, SYS_renameat2, AT_FDCWD, a, AT_FDCWD, b, 0); }
int unlink(const char *a) { ACTS(unlink, SYS_unlinkat, AT_FDCWD, a, 0); }
int link(const char *a, const char *b) { if (the.plain_disk) { errno = EPERM; return -1; } ACTS(link, SYS_linkat, AT_FDCWD, a, AT_FDCWD, b, 0); }
static void other_waits(void);
int flock(int fd, int how) {
    if (step("flock")) return -1;
    while (syscall(SYS_flock, fd, how | LOCK_NB)) {
        if (!now.other_runs) die("the first one waits for a lock that nobody gives back");
        other_waits(); // until the first one has ended
    }
    return 0;
}
int usleep(useconds_t us) { (void)us; return 0; }

double tpm_patience;
TpmAnswer tpm_derive(const u8 label[32], u8 out_[32]) {
    if (step("chip")) return TPM_SILENT;
    switch (the.chip) {
    case CHIP_NONE: case CHIP_GONE: case CHIP_BACK: case CHIPS: return TPM_NONE;
    case CHIP_SLOW: return TPM_SILENT;
    case CHIP_THERE: break;
    }
    for (int i = 0; i < 32; i++) out_[i] = label[i] ^ 0x5A;
    return TPM_OK;
}

// ── The keyring ─────────────────────────────────────────────────
static const char *const collections[COLLECTIONS] = {"/org/freedesktop/secrets/collection/main", "/org/freedesktop/secrets/collection/second"};
static Conn the_line;
static bool completed;
char *dbus_session_address(void) { return xstrdup("here"); }
bool dbus_there(const char *address) { (void)address; return true; } // the bus is there, if it answers or not
Conn *conn_open(const char *address, double timeout) { (void)address, (void)timeout; return step("connect") ? NULL : &the_line; } // the bus itself is always there
void conn_close(Conn *c) { (void)c; }
int conn_fill(Conn *c) { (void)c; return 0; }
bool conn_wait(Conn *c, short events, double until) { (void)c, (void)events, (void)until; return false; }
Msg *conn_next(Conn *c) {
    (void)c;
    if (!completed) return NULL;
    completed = false;
    Msg *m = msg_signal("/org/freedesktop/secrets/prompt/p1", "org.freedesktop.Secret.Prompt", "Completed");
    const bool dismissed = the.ring == RING_IS_LOCKED;
    msg_put(m, "bv", dismissed, "s", "");
    return m;
}
static int path_item(const char *path) { const char *at = strrchr(path, '/'); return at && strstr(path, "/collection/") ? atoi(at + 1) - 1 : -1; }
static bool locked(void) { return the.ring == RING_IS_LOCKED; }
static Msg *answer(const Msg *m) {
    Rd rd = msg_read(m), list, pair;
    const char *a, *b, *name = m->member;
    Msg *r = msg_reply(m);
    if (str_eq(name, "NameHasOwner")) { msg_put(r, "b", the.ring != RING_IS_NONE); return r; }
    if (str_eq(name, "ListActivatableNames")) { msg_open_array(r, "s"); msg_close(r); return r; }
    if (str_eq(name, "AddMatch")) return r;
    if (the.ring == RING_IS_NONE) { msg_free(r); return msg_error(m, "org.freedesktop.DBus.Error.ServiceUnknown", "nobody"); }
    if (the.ring == RING_IS_MAD && !str_eq(name, "OpenSession")) { msg_put(r, "s", "what?"); return r; }
    if (str_eq(name, "OpenSession")) {
        rd_get(&rd, "s", &a);
        if (strcmp(a, "plain")) { msg_free(r); return msg_error(m, "org.freedesktop.DBus.Error.NotSupported", "plain only"); }
        msg_put(r, "vo", "s", "", "/session");
    } else if (str_eq(name, "ReadAlias")) msg_put(r, "o", collections[0]);
    else if (str_eq(name, "SearchItems")) {
        char account[40] = "", kind[20] = "";
        rd_into(&rd, &list);
        while (rd_more(&list) && rd_into(&list, &pair) && rd_get(&pair, "ss", &a, &b)) {
            if (str_eq(a, "account")) snprintf(account, sizeof account, "%s", b);
            if (str_eq(a, "kind")) snprintf(kind, sizeof kind, "%s", b);
        }
        for (int shut = 0; shut < 2; shut++) {
            msg_open_array(r, "o"); // at the top the signature grows with each
            for (int i = 0; i < ITEMS; i++) {
                char path[100];
                if (!the.item[i].used || locked() != shut || strcmp(the.item[i].account, account) || (*kind && strcmp(the.item[i].kind, kind))) continue;
                snprintf(path, sizeof path, "%s/%d", collections[the.item[i].collection], i + 1);
                msg_put(r, "o", path);
            }
            msg_close(r);
        }
    } else if (str_eq(name, "Get")) { msg_open_variant(r, "b"); msg_put(r, "b", locked()); msg_close(r); }
    else if (str_eq(name, "Unlock")) { msg_open_array(r, "o"); msg_close(r); msg_put(r, "o", locked() ? "/org/freedesktop/secrets/prompt/p1" : "/"); }
    else if (str_eq(name, "Prompt")) completed = true;
    else if (str_eq(name, "GetSecret")) {
        const int i = path_item(m->path);
        if (i < 0 || i >= ITEMS || !the.item[i].used || locked()) { msg_free(r); return msg_error(m, "org.freedesktop.Secret.Error.NoSuchObject", "no"); }
        msg_open_struct(r, "(oayays)");
        msg_put(r, "oayays", "/session", "", (size_t)0, the.item[i].value, strlen(the.item[i].value), "text/plain");
        msg_close(r);
    } else if (str_eq(name, "Delete")) {
        const int i = path_item(m->path);
        if (i < 0 || i >= ITEMS || !the.item[i].used || locked()) { msg_free(r); return msg_error(m, "org.freedesktop.Secret.Error.IsLocked", "no"); }
        the.item[i].used = false;
        msg_put(r, "o", "/");
    } else if (str_eq(name, "CreateItem")) {
        if (locked()) { msg_free(r); return msg_error(m, "org.freedesktop.Secret.Error.IsLocked", "no"); }
        const int c = str_eq(m->path, collections[1]);
        char account[40] = "", kind[20] = "";
        Rd props, secret;
        rd_into(&rd, &props);
        while (rd_more(&props) && rd_into(&props, &pair) && rd_get(&pair, "s", &a)) {
            Rd v, attrs, one;
            const char *k, *x;
            if (!str_ends(a, "Attributes") || !rd_into(&pair, &v) || !rd_into(&v, &attrs)) continue;
            while (rd_more(&attrs) && rd_into(&attrs, &one) && rd_get(&one, "ss", &k, &x)) {
                if (str_eq(k, "account")) snprintf(account, sizeof account, "%s", x);
                if (str_eq(k, "kind")) snprintf(kind, sizeof kind, "%s", x);
            }
        }
        const u8 *iv, *v;
        size_t in, n;
        rd_into(&rd, &secret), rd_get(&secret, "o", NULL), rd_bytes(&secret, &iv, &in), rd_bytes(&secret, &v, &n);
        int at = -1;
        for (int i = 0; i < ITEMS; i++) if (the.item[i].used && the.item[i].collection == c && !strcmp(the.item[i].account, account) && !strcmp(the.item[i].kind, kind)) at = i;
        for (int i = 0; i < ITEMS && at < 0; i++) if (!the.item[i].used) at = i;
        if (at < 0) die("the keyring is full");
        the.item[at] = (Item){.used = true, .collection = c};
        snprintf(the.item[at].account, 40, "%s", account), snprintf(the.item[at].kind, 20, "%s", kind), snprintf(the.item[at].value, 40, "%.*s", (int)n, (const char *)v);
        char path[100];
        snprintf(path, sizeof path, "%s/%d", collections[c], at + 1);
        msg_put(r, "oo", path, "/");
    } else if (str_eq(name, "CreateCollection")) msg_put(r, "oo", collections[0], "/");
    else die("the keyring does not know %s", name);
    return r;
}
Msg *conn_call(Conn *c, Msg *m, double timeout, void (*other)(Msg *m, void *user), void *user) {
    (void)c, (void)timeout, (void)other, (void)user;
    const bool no = step(m->member);
    if (the.ring == RING_IS_DYING && ++the.calls > 6) { msg_free(m); return NULL; }
    Msg *r = NULL;
    if (!no || now.what == ACT_AND_FAIL) r = answer(m);
    if (no && r) msg_free(r), r = NULL;
    if (no && now.what == RUBBISH) { r = msg_reply(m); msg_put(r, "s", "what?"); }
    msg_free(m);
    return r;
}
static void no_exchange(u8 secret[128], u8 public[128]) { memset(secret, 1, 128), memset(public, 2, 128); } // this keyring speaks in the clear, and the numbers for the other way take time
#define dh_start no_exchange
#include "../src/sys/secret.c"
#undef dh_start

// ── Two programs ────────────────────────────────────────────────
// Each has the variables of secret.c for itself. The other one runs on a stack of its own, so that it can wait for a lock while the first one goes on
typedef struct { pthread_mutex_t lock; int held, holds; char why[sizeof why]; bool full, shut_file; char last[sizeof last]; } Own;
static void own_take(Own *o) { memcpy(&o->lock, &lock, sizeof lock); o->held = held, o->holds = holds, o->full = full, o->shut_file = shut_file; memcpy(o->why, why, sizeof why), memcpy(o->last, &last, sizeof last); }
static void own_give(const Own *o) { memcpy(&lock, &o->lock, sizeof lock); held = o->held, holds = o->holds, full = o->full, shut_file = o->shut_file; memcpy(why, o->why, sizeof why), memcpy(&last, o->last, sizeof last); }
static Own fresh;
static struct { Said said; Own own, first; ucontext_t its, back; bool begun, over; } other;
static u8 other_stack[1 << 20];

static const char *const NAME_OF[OPS] = {"read", "save", "delete", "move", "start anew", "give up the keyring", "make a key"};
#define WHO "ana@example.org"
static void value_text(int v, char out_[40]) { snprintf(out_, 40, "value number %d", v); }
static int value_of(const char *s) { int v = 0; if (sscanf(s, "value number %d", &v) != 1 || v <= 0 || v >= VALUES) die("a value that nobody has saved: %s", s); return v; }
static int silent; // calls that said no, and not why
static void does(Said *s) {
    char text[40], *got = NULL;
    SecretStatus is;
    value_text(s->value, text);
    switch (s->op) {
    case OP_READ:
        got = secret_read(WHO, "key", &is);
        switch (is) {
        case SECRET_READ: s->got = value_of(got); break;
        case SECRET_ABSENT: s->got = NOTHING; break;
        case SECRET_LATER: s->untold = true; break;
        }
        s->yes = !s->untold;
        break;
    case OP_SAVE: s->yes = secret_set(WHO, "key", text); break;
    case OP_DELETE: secret_del(WHO, "key"); s->yes = !*secret_why(); break;
    case OP_MOVE: s->yes = secret_migrate(); break;
    case OP_ANEW: switch (secret_begin_anew()) { case ANEW_DONE: s->yes = true; break; case ANEW_NO_NEED: s->got = 1; break; case ANEW_FAILED: break; } break;
    case OP_WITHOUT: switch (secret_without_keyring()) { case ANEW_DONE: s->yes = true; break; case ANEW_NO_NEED: s->got = 1; break; case ANEW_FAILED: break; } break;
    case OP_MAKE: if ((s->yes = secret_make(WHO, "key", text, &got))) s->got = value_of(got); break;
    case OPS: break;
    }
    if (!s->yes && !((s->op == OP_ANEW || s->op == OP_WITHOUT) && s->got) && !*secret_why()) silent++;
    if (s->yes && *secret_why()) silent++;
    s->killed = false;
    free(got);
}
static void other_main(void) { does(&other.said); other.over = true; own_take(&other.own); own_give(&other.first); now.other_runs = false; }
static void switch_to_other(void) {
    own_take(&other.first);
    own_give(other.begun ? &other.own : &fresh);
    now.other_runs = true;
    if (!other.begun) {
        other.begun = true;
        getcontext(&other.its);
        other.its.uc_stack = (stack_t){.ss_sp = other_stack, .ss_size = sizeof other_stack};
        other.its.uc_link = &other.back;
        makecontext(&other.its, other_main, 0);
    }
    swapcontext(&other.back, &other.its);
}
static void other_waits(void) {
    own_take(&other.own), own_give(&other.first);
    now.other_runs = false;
    swapcontext(&other.its, &other.back);
}

// ── What it held before ─────────────────────────────────────────
// Made by the calls themselves in a world where nothing fails. may: what is true then
typedef enum { HAD_NOTHING, HAD_FILE, HAD_RING, HAD_RING_NEWER, HAD_FILE_NEWER, HAD_OLD_FILE, HAD_OLD_RING, HAD_DELETED, HAD_BARE_RING, HAD_TWINS, HADS } Had;
static const char *const HAD_[HADS] = {"nothing", "one in the file", "one in the keyring", "an old one in the file, a newer one in the keyring", "an old one in the keyring, a newer one in the file",
                                       "one in the file, from before there were numbers", "one in the keyring, from before there were notes", "one deleted while the file could not be read", "one in the keyring, and all notes are gone", "two of the same name in the keyring"};
static May calm(Op op, int value, May may) {
    Said s = {.op = op, .value = value};
    own_give(&fresh);
    now.on = false;
    does(&s);
    const May after = after_one(may, &s);
    if (!after || (op != OP_DELETE && !s.yes)) die("%s, in a calm world: %s", NAME_OF[op], secret_why());
    return after;
}
static void no_numbers(const char *name) { char p[200]; snprintf(p, sizeof p, "%s/%s", secrets, name); unlink(p); }
static const char *const BESIDE = "value number 7"; // another secret, of which nobody speaks: it lies where the first one was put first
static int beside(void) { // 1: there and right, 0: certainly not there, -1: cannot be told, -2: wrong
    SecretStatus is;
    own_give(&fresh);
    char *v = secret_read("dato@example.org", "password", &is);
    int got = -2;
    switch (is) {
    case SECRET_READ: got = !strcmp(v, BESIDE) ? 1 : -2; break;
    case SECRET_ABSENT: got = 0; break;
    case SECRET_LATER: got = -1; break;
    }
    free(v);
    return got;
}
static void put_beside(void) { own_give(&fresh); now.on = false; if (!secret_set("dato@example.org", "password", BESIDE)) die("not beside: %s", secret_why()); }
static May history(Had had, Chip chip) {
    May may = IS_(NOTHING);
    the = (World){.chip = chip == CHIP_NONE ? CHIP_NONE : CHIP_THERE};
    switch (had) {
    case HAD_NOTHING: case HADS: break;
    case HAD_FILE: put_beside(), may = calm(OP_SAVE, 1, may); break;
    case HAD_RING: the.ring = RING_IS_THERE, put_beside(), may = calm(OP_SAVE, 1, may); break;
    case HAD_FILE_NEWER: case HAD_RING_NEWER:
        put_beside();
        may = calm(OP_SAVE, 1, may);
        the.disk = FILE_IS_UNREADABLE, the.ring = RING_IS_THERE;
        may = calm(OP_SAVE, 2, may);
        if (had == HAD_RING_NEWER) break;
        the.disk = FILE_IS_GOOD, the.ring = RING_IS_NONE;
        may = calm(OP_SAVE, 3, may);
        break;
    case HAD_OLD_FILE: {
        Buf t = {0};
        u8 head[HEAD + SALT] = {0};
        buf_add(&t, WHO "\0key\0value number 1", sizeof WHO + 4 + 15);
        own_give(&fresh);
        if (!make_dirs(secrets) || !file_save(&t, head)) die("no old file");
        buf_free(&t);
        may = IS_(1);
        break;
    }
    case HAD_OLD_RING: the.ring = RING_IS_THERE, may = calm(OP_SAVE, 1, may), no_numbers("latest"); break;
    case HAD_BARE_RING: the.ring = RING_IS_THERE, may = calm(OP_SAVE, 1, may), no_numbers("latest"), no_numbers("where"); break;
    case HAD_TWINS:
        the.ring = RING_IS_THERE, may = calm(OP_SAVE, 1, may) | IS_(2);
        the.item[1] = the.item[0], value_text(2, the.item[1].value);
        break;
    case HAD_DELETED:
        put_beside();
        may = calm(OP_SAVE, 1, may);
        the.disk = FILE_IS_UNREADABLE;
        calm(OP_DELETE, 0, may); // it says that it is not certain, for the file still has it
        may |= IS_(NOTHING);
        break;
    }
    return may;
}
typedef struct { struct { char name[40]; Buf b; } v[16]; int n; } Kept; // the folder, to begin from it again
static Kept kept, on_disk; // before the call; and as a power cut would leave it
static void folder_empty(void) {
    DIR *d = opendir(secrets);
    if (!d && errno != ENOENT) die("the folder does not open");
    for (struct dirent *e; d && (e = readdir(d));) if (e->d_name[0] != '.') syscall(SYS_unlinkat, dirfd(d), e->d_name, 0);
    if (d) closedir(d);
}
static void folder_keep(Kept *k) {
    const bool was = now.on;
    now.on = false;
    for (int i = 0; i < k->n; i++) buf_free(&k->v[i].b);
    k->n = 0;
    DIR *d = opendir(secrets);
    for (struct dirent *e; d && (e = readdir(d));) {
        char p[400];
        if (e->d_name[0] == '.' || k->n == COUNT(k->v)) continue;
        snprintf(p, sizeof p, "%s/%s", secrets, e->d_name), snprintf(k->v[k->n].name, 40, "%.39s", e->d_name);
        const int fd = (int)syscall(SYS_openat, AT_FDCWD, p, O_RDONLY);
        char part[4096];
        for (ssize_t n; (n = syscall(SYS_read, fd, part, sizeof part)) > 0;) buf_add(&k->v[k->n].b, part, (size_t)n);
        if (k == &on_disk && marked(ino_of(fd))) k->v[k->n].b.n = 0; // its name has come there, and nothing else
        syscall(SYS_close, fd);
        k->n++;
    }
    if (d) closedir(d);
    now.on = was;
}
static void folder_on_disk(void) { folder_keep(&on_disk); }
static void folder_again(const Kept *k) {
    folder_empty();
    mkdir(secrets, 0700);
    for (int i = 0; i < k->n; i++) {
        char p[200];
        snprintf(p, sizeof p, "%s/%.39s", secrets, k->v[i].name);
        const int fd = (int)syscall(SYS_openat, AT_FDCWD, p, O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (k->v[i].b.n && syscall(SYS_write, fd, k->v[i].b.p, k->v[i].b.n) < 0) die("no room");
        syscall(SYS_close, fd);
    }
}

// ── One case ────────────────────────────────────────────────────
static u64 cases, wrong_ones, steps_all, said_yes;
typedef struct { Had had; Disk disk; Chip chip; Ring ring; Op op; What what; int at; Op second; bool plain; } Case;
static void tell(const Case *c, u64 number, const char *what, const Said *a, const Said *b, May may) {
    static const char *const CHIP_[] = {"none", "there", "gone", "back in the middle", "slow"}, *const RING_[] = {"none", "there", "locked", "talks nonsense", "dies"}, *const DISK_[] = {"good", "damaged", "unreadable"},
                             *const WHAT_[] = {"nothing happens", "killed", "the power goes", "fails, and then the power goes", "fails", "acts and fails", "nonsense", "another program"};
    if (wrong_ones++ < 12) printf("LOUD=%llu: %s\n    it had %s; file %s, chip %s, keyring %s%s; %s, %s at step %d%s%s\n    the first said %s (%d), the second %s (%d); may be: %02x\n", (unsigned long long)number, what,
        HAD_[c->had], DISK_[c->disk], CHIP_[c->chip], RING_[c->ring], c->plain ? ", a poor disk" : "", NAME_OF[c->op], WHAT_[c->what], c->at, c->what == OTHER ? ": " : "", c->what == OTHER ? NAME_OF[c->second] : "",
        a->killed ? "nothing" : a->yes ? "yes" : "no", a->got, !other.begun ? "-" : b->yes ? "yes" : "no", b->got, may);
}
static int aside_count(void) { int n = 0; DIR *d = opendir(secrets); for (struct dirent *e; d && (e = readdir(d));) n += strstr(e->d_name, "store.unreadable") != NULL; if (d) closedir(d); return n; }
static bool calm_told; // of this row, when nothing happens
static bool one(const Case *c, u64 number, May may, const World *then) { // false: it ended before that step
    folder_again(&kept);
    if (CUTS(c->what)) folder_keep(&on_disk);
    the = *then;
    the.disk = c->disk, the.ring = c->ring, the.chip = c->chip, the.plain_disk = c->plain;
    if (c->disk == FILE_IS_DAMAGED) for (int i = 0; i < kept.n; i++) if (!strcmp(kept.v[i].name, "store")) {
        char p[200];
        snprintf(p, sizeof p, "%s/store", secrets);
        const int fd = (int)syscall(SYS_openat, AT_FDCWD, p, O_WRONLY);
        syscall(SYS_pwrite64, fd, "!", 1, 60), syscall(SYS_close, fd);
        if (CUTS(c->what)) folder_keep(&on_disk);
    }
    const bool has_file = c->had != HAD_NOTHING && c->had != HAD_RING && c->had != HAD_OLD_RING && c->had != HAD_BARE_RING && c->had != HAD_TWINS;
    Said a = {.op = c->op, .value = 5, .killed = true};
    memset(&other.said, 0, sizeof other.said);
    other.said = (Said){.op = c->second, .value = 6, .killed = true}, other.begun = other.over = completed = false;
    own_give(&fresh);
    memset(unwritten_ones, 0, sizeof unwritten_ones);
    now = (typeof(now)){.on = true, .what = c->what, .at = c->at};
    n_fds = 0;
    const int before = silent;
    if (!setjmp(ended)) does(&a);
    if (other.begun && !other.over) own_give(&fresh), switch_to_other(); // it has waited for a lock
    if (other.begun && !other.over) die("the other one waits for ever");
    now.on = false;
    const bool there = now.fired || c->what == CUT; // the power may also go when all has been said
    if (CUTS(c->what)) folder_again(&on_disk);
    steps_all += (u64)now.step;
    if (c->what != CALM && !there) return false;
    cases++, said_yes += a.yes;
    const Said *b = &other.said;
    if (c->what == CALM) calm_told = !a.untold;
    // Without notes, from before there were any, it sees only that the keyring did not give what it had just named; then that is a true answer
    if (c->what == OTHER && c->op == OP_READ && a.untold && calm_told && c->ring != RING_IS_DYING && c->had != HAD_OLD_RING && c->had != HAD_BARE_RING && (b->op == OP_SAVE || b->op == OP_MOVE || b->op == OP_DELETE) && b->yes) tell(c, number, "it cannot tell, only because another program has changed it meanwhile", &a, b, may);
    May after = other.begun ? after_two(may, &a, b) : after_one(may, &a);
    if (!after) { tell(c, number, "an answer that cannot be right", &a, b, may); return true; }
    if (silent != before) tell(c, number, "it says no and not why, or yes and why", &a, b, after);
    const bool anew = (a.op == OP_ANEW && (a.yes || a.killed)) || (other.begun && b->op == OP_ANEW && b->yes);
    if (anew && ((a.op == OP_ANEW && a.yes) || (b->op == OP_ANEW && b->yes)) && !aside_count()) tell(c, number, "begun anew, and the old file is not kept", &a, b, after);
    const bool given = (a.op == OP_WITHOUT && (a.yes || a.killed)) || (other.begun && b->op == OP_WITHOUT && b->yes);
    if (c->ring != RING_IS_NONE && ((a.op == OP_WITHOUT && a.yes) || (other.begun && b->op == OP_WITHOUT && b->yes))) tell(c, number, "the keyring was given up, and it is running", &a, b, after);
    const bool one_again = c->had != HAD_TWINS || ((a.op == OP_SAVE || a.op == OP_DELETE) && a.yes) || (other.begun && (b->op == OP_SAVE || b->op == OP_DELETE) && b->yes);
    Buf now_there = {0};
    char its[200];
    snprintf(its, sizeof its, "%s/store", secrets);
    if (c->had == HAD_NOTHING && (c->chip == CHIP_THERE || c->chip == CHIP_SLOW) && !access(its, F_OK)) {
        the.disk = FILE_IS_GOOD;
        if (read_file(its, &now_there) && now_there.n > 10 && now_there.p[9] != 'T') tell(c, number, "there is a chip, and the file is locked without it", &a, b, after);
        the.disk = c->disk;
    }
    buf_free(&now_there);
    const bool opens = c->disk != FILE_IS_DAMAGED && c->chip != CHIP_GONE && c->chip != CHIP_BACK;
    if (opens && ((a.op == OP_ANEW && a.yes) || (other.begun && b->op == OP_ANEW && b->yes))) tell(c, number, "begun anew, though there is nothing wrong with the file", &a, b, after);
    if (!anew && aside_count()) tell(c, number, "a file was put aside, and nobody has wanted that", &a, b, after);
    // As the world is then, for a program that has just been started; and when everything is well again. A file that is damaged stays so
    for (int well = 0; well < 2; well++) {
        if (well) {
            the.chip = then->chip, the.disk = FILE_IS_GOOD, the.calls = 0;
            bool any = false;
            for (int i = 0; i < ITEMS; i++) any |= the.item[i].used;
            if (any || the.ring != RING_IS_NONE) the.ring = RING_IS_THERE;
        }
        if (well && given && c->had == HAD_OLD_RING) after |= may; // no note knows of it, so it is there again with the keyring; whatever is saved meanwhile counts before it
        Said r = {.op = OP_READ};
        own_give(&fresh);
        does(&r);
        const May now_ = after_one(after, &r);
        if (!now_) { tell(c, number, well ? "when all is well again it gives what cannot be true" : "then it gives what cannot be true", &a, b, after); if (wrong_ones < 12) printf("    it gives %d\n", r.got); return true; }
        if (well && r.untold && one_again && !(c->disk == FILE_IS_DAMAGED && has_file)) { tell(c, number, "all is well again, and it cannot tell", &a, b, after); if (wrong_ones < 12) printf("    %s\n", secret_why()); return true; }
        after = now_;
    }
    if (c->had == HAD_NOTHING || c->had == HAD_OLD_FILE || c->had == HAD_OLD_RING || c->had == HAD_BARE_RING || c->had == HAD_TWINS) return true;
    const int other_one = beside(); // given up with the file, or as it was
    if (other_one != 1 && !((anew || given) && !other_one) && !(other_one == -1 && c->disk == FILE_IS_DAMAGED && has_file)) tell(c, number, "another secret, which nobody has touched, is not as it was", &a, b, after), printf("    %d %s\n", other_one, secret_why());
    return true;
}
// A row is everything but the step; its number times a thousand, and the step, is the number of the case. How many steps there are says the run in which nothing happens
static void walk(int worker, int workers, u64 every, u64 seed, u64 only) {
    u64 row = 0;
    for (Had had = 0; had < HADS; had++) for (Chip chip = 0; chip < CHIPS; chip++) {
        folder_empty();
        now.on = false;
        const May may = history(had, chip);
        the.disk = FILE_IS_GOOD; // or it could not be read here either
        folder_keep(&kept);
        World then = the;
        then.chip = chip == CHIP_NONE ? CHIP_NONE : CHIP_THERE;
        for (Disk disk = 0; disk < FILES_; disk++) for (Ring ring = 0; ring < RINGS; ring++) for (Op op = 0; op < OPS; op++) for (int plain = 0; plain < 2; plain++) {
            Case c = {had, disk, chip, ring, op, CALM, 0, OP_READ, plain};
            if (had == HAD_BARE_RING && (ring == RING_IS_NONE || ring == RING_IS_DYING)) continue; // where it is not running nobody can know of it
            const u64 calm_row = ++row;
            const bool mine = only ? only / 1000 >= row && only / 1000 <= row + 6 + OPS : calm_row / (7 + OPS) % (u64)workers == (u64)worker;
            int most = 0;
            if (mine) loud = only == row * 1000, one(&c, row * 1000, may, &then), most = now.step;
            for (c.what = KILL; c.what < WHATS; c.what++) for (c.second = 0; c.second < (c.what == OTHER ? OPS : 1); c.second++) {
                row++;
                if (!mine || (c.what == OTHER && plain)) continue;
                if (CUTS(c.what) && plain) continue; // there nobody can promise anything
                for (c.at = 1; c.at <= most + (c.what == CUT); c.at++) {
                    const u64 number = row * 1000 + (u64)c.at;
                    if (only ? number != only : (row * 7919 + (u64)c.at + seed) % every != 0) continue;
                    loud = only;
                    one(&c, number, may, &then);
                }
            }
        }
    }
}
int main(void) {
    const char *e = getenv("WALK"), *f = getenv("WORKERS"), *g = getenv("LOUD"), *h = getenv("SEED");
#ifdef __SANITIZE_ADDRESS__
    enum { USUAL = 97 }; // twenty times as slow; the build that is shipped goes through all of them
#else
    enum { USUAL = 1 };
#endif
    const u64 every = e ? strtoull(e, NULL, 10) : USUAL, only = g ? strtoull(g, NULL, 10) : 0;
    const int workers = only ? 1 : f ? atoi(f) : (int)CLAMP(sysconf(_SC_NPROCESSORS_ONLN), 1L, 4L);
    const double from = now_s();
    typedef struct { u64 cases, wrong, steps, yes; } Sum;
    Sum *sum = mmap(NULL, sizeof *sum * (size_t)workers, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    own_take(&fresh);
    pid_t p[64];
    for (int i = 0; i < workers && i < 64; i++) if (!(p[i] = fork())) {
        snprintf(root, sizeof root, "%s/fosta-walk-XXXXXX", access("/dev/shm", W_OK) ? "/tmp" : "/dev/shm");
        if (!mkdtemp(root)) return 2;
        setenv("XDG_DATA_HOME", root, 1);
        snprintf(secrets, sizeof secrets, "%.100s/secrets", dir_data());
        make_dirs(secrets);
        char id[90], all[100];
        snprintf(id, sizeof id, "%s/id", root);
        write_file(id, "0123456789abcdef0123456789abcdef\n", 33, 0600);
        walk(i, workers, every, h ? strtoull(h, NULL, 10) : 0, only);
        sum[i] = (Sum){cases, wrong_ones, steps_all, said_yes};
        snprintf(all, sizeof all, "rm -r %s", root);
        fflush(stdout);
        if (system(all)) puts("cannot tidy up");
        _exit(0);
    }
    Sum s = {0};
    for (int i = 0; i < workers; i++) { int st = 1; if (waitpid(p[i], &st, 0) != p[i] || st) s.wrong++, printf("worker %d ended with %x\n", i, st); s.cases += sum[i].cases, s.wrong += sum[i].wrong, s.steps += sum[i].steps, s.yes += sum[i].yes; }
    printf("%llu cases, %llu steps, %llu times yes; %llu wrong; %.0f s\n", (unsigned long long)s.cases, (unsigned long long)s.steps, (unsigned long long)s.yes, (unsigned long long)s.wrong, now_s() - from);
    return s.wrong != 0 || !s.cases;
}
