// uses: base/base.c base/loop.c mail/store.c crypto/aead.c crypto/hash.c crypto/base64.c crypto/curve.c
#define _GNU_SOURCE
#include "mail/store.h"
#include "crypto/crypto.h"
#include "sys/sys.h"
#include "steady.h"
#include "lock_order.h"
#include "base/loop.h"
#include <dlfcn.h>
#include <malloc.h>
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <fcntl.h>
#include <signal.h>
#include <dirent.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static int bad;
#define CHECK(c) ((c) ? (void)0 : (void)(bad++, printf("line %d: %s\n", __LINE__, #c)))

static char *kept; // stands in for the Secret Service
static bool full_disk; // the file that stands in for it
static bool half_kept; // it is written, and not on the disk for certain
static int sets; // so often it was to be saved
static bool sealed_before; // and something was sealed by then
bool secret_set(const char *a, const char *k, const char *v) { CHECK(str_eq(a, "cache") && str_eq(k, "key")); sets++, sealed_before |= jmap_anything_kept(); if (full_disk) return false; free(kept); kept = xstrdup(v); return !half_kept; }
static bool no_more; // the disk fails while a folder is being read
static atomic_bool hangs_dir, reads_dir; // the disk takes its time with a folder; and somebody is at it
struct dirent *readdir(DIR *d) {
    static struct dirent *(*real)(DIR *);
    if (!real) real = (struct dirent *(*)(DIR *))dlsym(RTLD_NEXT, "readdir");
    if (no_more) { errno = EIO; return NULL; }
    if (hangs_dir) for (reads_dir = true; hangs_dir;) usleep(1000);
    return real(d);
}
static bool closed; // the keyring
bool secret_full(void) { return full_disk; }
char *secret_get(const char *a, const char *k) { (void)a; (void)k; return kept && !closed ? xstrdup(kept) : NULL; }

static int fail_after = -1; // so many reads go well, then one does not
ssize_t pread(int fd, void *p, size_t n, off_t at) {
    static ssize_t (*real)(int, void *, size_t, off_t);
    if (!real) real = dlsym(RTLD_NEXT, "pread");
    if (fail_after >= 0 && fail_after-- == 0) { errno = EIO; return -1; }
    return real(fd, p, n, at);
}

static const char *bad_sector; // the disk does not give the file with this in its name. mmap alone does not notice that
static bool no_map; // and here it does
static char mapped[300];
void *mmap(void *at, size_t n, int prot, int flags, int fd, off_t from) {
    static void *(*real)(void *, size_t, int, int, int, off_t);
    if (!real) real = (typeof(real))dlsym(RTLD_NEXT, "mmap");
    if (fd >= 0 && bad_sector) {
        char link[40];
        snprintf(link, sizeof link, "/proc/self/fd/%d", fd);
        const ssize_t k = readlink(link, mapped, sizeof mapped - 1);
        mapped[MAX(k, 0)] = 0;
        if (no_map && strstr(mapped, bad_sector)) { errno = ENOMEM; return MAP_FAILED; }
    }
    return real(at, n, prot, flags, fd, from);
}
int madvise(void *p, size_t n, int what) {
    static int (*real)(void *, size_t, int);
    if (!real) real = (typeof(real))dlsym(RTLD_NEXT, "madvise");
    if (what == MADV_POPULATE_READ && bad_sector && strstr(mapped, bad_sector)) { errno = EFAULT; return -1; }
    return real(p, n, what);
}
static ino_t synced, named_file; // the file that was brought to the disk last, and the one that got a name last
static _Atomic i64 renamed; // how large the last file was that took another one's place
static int small_as; // so often small-a was written
static bool dies_anew; // killed in the moment when a store that was written anew has taken the place of the old one
int rename(const char *a, const char *b) {
    static int (*real)(const char *, const char *);
    if (!real) real = (int (*)(const char *, const char *))dlsym(RTLD_NEXT, "rename");
    struct stat st;
    named_file = lstat(a, &st) ? 0 : st.st_ino;
    renamed = stat(a, &st) ? 0 : (i64)st.st_blocks * 512; // what the disk has set aside, not what it is called to have
    const int done = real(a, b);
    small_as += !done && str_ends(b, "/small-a");
    if (dies_anew && !done && strstr(a, ".log.new")) kill(getpid(), SIGKILL);
    return done;
}
static atomic_bool no_sync; // the disk takes it, and cannot say that it has it
// A slow disk: whoever waits for it waits, for a store or for one that is written anew. Not for ever: a wrong program is to be found, and not to stand still
static atomic_bool hangs, hangs_anew, hangs_out, hangs_write, hangs_first, no_room; // hangs_first: looked at after hangs_write, so that one write can be let go and the next one not
static atomic_bool slow_write, hangs_seal; // hangs_seal: whoever opens key.public, to seal an entry for the box
static bool dies_unboxed; // killed in the moment when the box has just gone
static bool dies_without; // killed in the moment when the file in memory has just gone
static const char *no_room_for; // a file with these words in it does not fit any more
static atomic_int file_gone_after; // so many writes into a store were done when a kept file was deleted last
static atomic_int store_writes;
static atomic_int waiting, syncs;
static int part_of, room_left; // the disk takes so many bytes of a frame, and then it is full
static int line_takes = -1; // the file in memory takes so many bytes more. -1: all
static size_t line_most; // and nothing larger than this. 0: all
static const char *not_read; // whoever reads the file with this in its name hears that the disk fails
static const char *not_known; // and how large this one is nobody says
static atomic_bool dies_writing; // killed when half an entry is in the box
static int data_fails; // so many times a store is not brought to the disk
static atomic_int data_syncs; // so often the folder of all of them was
static void hang(atomic_bool *on);
static bool of_store(int fd, const char *what) { char link[40], path[300] = ""; snprintf(link, sizeof link, "/proc/self/fd/%d", fd); return readlink(link, path, sizeof path - 1) > 0 && strstr(path, what); }
ssize_t pwrite(int fd, const void *p, size_t n, off_t at) {
    static ssize_t (*real)(int, const void *, size_t, off_t);
    if (!real) real = (ssize_t (*)(int, const void *, size_t, off_t))dlsym(RTLD_NEXT, "pwrite");
    if (of_store(fd, ".log")) { hang(&hangs_write); hang(&hangs_first); if (slow_write) usleep(20000); if (no_room) { errno = ENOSPC; return -1; } if (part_of) { if (room_left <= 0) { room_left = part_of; errno = ENOSPC; return -1; } n = MIN(n, (size_t)room_left), room_left = 0; } store_writes++; }
    if (line_most && n > line_most && of_store(fd, ".line")) { errno = ENOSPC; return -1; }
    if (line_takes >= 0 && of_store(fd, ".line")) { if (!line_takes) { errno = ENOSPC; return -1; } n = MIN(n, (size_t)line_takes), line_takes = 0; }
    return real(fd, p, n, at);
}
ssize_t write(int fd, const void *p, size_t n) {
    static ssize_t (*real)(int, const void *, size_t);
    if (!real) real = (ssize_t (*)(int, const void *, size_t))dlsym(RTLD_NEXT, "write");
    if (hangs_write && of_store(fd, "/early.box")) hang(&hangs_write);
    if (dies_writing && of_store(fd, "/early.box")) real(fd, p, n / 2), kill(getpid(), SIGKILL);
    if ((no_room && of_store(fd, "/early.box")) || (no_room_for && n && memmem(p, n, no_room_for, strlen(no_room_for)))) { errno = ENOSPC; return -1; }
    return real(fd, p, n);
}
static ssize_t read_it(int fd, void *p, size_t n) {
    static ssize_t (*real)(int, void *, size_t);
    if (!real) real = (ssize_t (*)(int, void *, size_t))dlsym(RTLD_NEXT, "read");
    if (hangs_seal && of_store(fd, "/key.public")) hang(&hangs_seal);
    if (not_read && of_store(fd, not_read)) { errno = EIO; return -1; }
    return real(fd, p, n);
}
int fstat(int fd, struct stat *st) {
    if (not_known && of_store(fd, not_known)) { errno = EIO; return -1; }
    return fstatat(fd, "", st, AT_EMPTY_PATH);
}
ssize_t read(int fd, void *p, size_t n) { return read_it(fd, p, n); }
ssize_t __read_chk(int fd, void *p, size_t n, size_t room) { (void)room; return read_it(fd, p, n); } // clang calls this one wherever the size of the buffer is known. Not through read(): it takes that for a call of itself that never comes back
int unlink(const char *path) {
    static int (*real)(const char *);
    if (!real) real = (int (*)(const char *))dlsym(RTLD_NEXT, "unlink");
    if (strstr(path, "/out/")) { hang(&hangs_write); file_gone_after = (int)store_writes; }
    const int done = real(path);
    if (dies_without && str_ends(path, ".line")) kill(getpid(), SIGKILL);
    if (dies_unboxed && str_ends(path, "/early.box")) kill(getpid(), SIGKILL);
    return done;
}
static void hang(atomic_bool *on) { if (!*on) return; waiting++; for (double end = now_s() + 5; *on && now_s() < end;) usleep(1000); waiting--; }
static bool dies_syncing; // killed while the disk is asked
int fdatasync(int fd) { if (dies_syncing) kill(getpid(), SIGKILL); syncs++; hang(&hangs); return no_sync || (data_fails && data_fails--) ? (errno = EIO, -1) : fsync(fd); }
static Buf box_sure; // what a power cut would leave of the box: its content when it was last brought to the disk
static atomic_int box_syncs;
static int box_fails; // so many times that fails
static atomic_int secrets_synced; static atomic_bool secrets_fail; // the folder of the passwords
static Buf log_sure; static const char *log_named; // what a power cut would leave of this store
static int log_fails; // so many times its file is not brought to the disk, whoever asks for that
int fsync(int fd) {
    static int (*real)(int);
    if (!real) real = (int (*)(int))dlsym(RTLD_NEXT, "fsync");
    struct stat of;
    if (!fstat(fd, &of) && S_ISREG(of.st_mode)) synced = of.st_ino;
    char link[40], path[300] = "";
    snprintf(link, sizeof link, "/proc/self/fd/%d", fd);
    const bool named = readlink(link, path, sizeof path - 1) > 0;
    if (named && str_ends(path, "/secrets")) { secrets_synced++; if (secrets_fail) { errno = EIO; return -1; } }
    data_syncs += named && str_ends(path, "/data/fosta");
    if (named && log_fails && str_ends(path, "/local.log") && log_fails--) { errno = EIO; return -1; }
    if (named && log_named && strstr(path, log_named)) log_sure.n = 0, read_file(path, &log_sure);
    if (named && strstr(path, ".log.new")) hang(&hangs_anew);
    if (named && strstr(path, "/out/")) hang(&hangs_out);
    if (named && strstr(path, "/early.box")) {
        box_syncs++;
        if (box_fails && box_fails--) { errno = EIO; return -1; }
        struct stat st;
        char *all = !fstat(fd, &st) && st.st_size ? malloc((size_t)st.st_size) : NULL; // by the name: it may be open only for writing
        int in = all ? open(link, O_RDONLY) : -1;
        box_sure.n = 0;
        if (in >= 0 && read(in, all, (size_t)st.st_size) == st.st_size) buf_add(&box_sure, all, (size_t)st.st_size);
        if (in >= 0) close(in);
        free(all);
    }
    return real(fd);
}

static char dir[] = "/tmp/fosta-store-XXXXXX";
static const char *file(const char *name) {
    static char p[200];
    snprintf(p, sizeof p, "%s/data/fosta/%s.log", dir, name);
    return p;
}
static bool is(Db *s, const char *k, const char *want) {
    Buf b = {0};
    bool got = jmap_db_get(s, k, &b), ok = want ? got && str_eq(b.p, want) : !got;
    buf_free(&b);
    return ok && jmap_db_has(s, k) == (want != NULL);
}
static void put(Db *s, const char *k, const char *v) { jmap_db_put(s, k, v, strlen(v)); }

static void count_one(const char *k, const char *v, size_t n, void *user) { (void)k; (void)v; (void)n; ++*(int *)user; }

static void not_certain_yet(void) { // the run before has written it, and was killed before it was certain. This one finds it done, and has nothing to write: certain it has to be made all the same
    Db *s = jmap_db_open("before");
    put(s, "letter", "1");
    CHECK(jmap_db_commit(s, true));
    no_sync = true;
    jmap_db_del(s, "letter");
    CHECK(jmap_db_commit(s, false));
    jmap_db_close(s);
    s = jmap_db_open("before");
    jmap_db_del(s, "letter");
    CHECK(!jmap_db_commit(s, true)); // and not said to be before it is true
    no_sync = false;
    const int n = syncs;
    CHECK(jmap_db_commit(s, true) && syncs == n + 1 && jmap_db_commit(s, true) && syncs == n + 1 && is(s, "letter", NULL));
    jmap_db_close(s);
}
static void basics(void) {
    Db *s = jmap_db_open("basic");
    CHECK(s && !jmap_db_open("basic")); // one owner at a time
    put(s, "a", "1"); put(s, "b", "2"); put(s, "a", "3");
    CHECK(is(s, "a", "3") && is(s, "b", "2") && is(s, "c", NULL));
    CHECK(jmap_db_commit(s, false));
    jmap_db_del(s, "b"); put(s, "c", ""); jmap_db_del(s, "nothing");
    CHECK(is(s, "a", "3") && is(s, "b", NULL) && is(s, "c", "") && jmap_db_count(s) == 2);
    jmap_db_close(s);
    s = jmap_db_open("basic");
    int n = 0, as = 0;
    jmap_db_each(s, "", count_one, &n);
    jmap_db_each(s, "a", count_one, &as);
    CHECK(n == 2 && as == 1);
    jmap_db_loaded(s);
    CHECK(is(s, "a", "3") && is(s, "b", NULL) && is(s, "c", "") && !jmap_db_damaged(s));
    // The same keys over and over: the file must not grow without end, and keep its content
    char v[1000];
    memset(v, 'x', sizeof v);
    for (int i = 0; i < 40000; i++) {
        char k[20];
        snprintf(k, sizeof k, "k%d", i % 300);
        snprintf(v, 20, "%d", i);
        jmap_db_put(s, k, v, sizeof v);
        if (i % 10 == 0) jmap_db_commit(s, false), jmap_db_tidy(s);
    }
    jmap_db_commit(s, true);
    struct stat st;
    CHECK(!stat(file("basic"), &st) && st.st_size < 8 << 20);
    CHECK((st.st_mode & 0777) == 0600);
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 39700; i < 40000; i++) {
            char k[20], want[20];
            snprintf(k, sizeof k, "k%d", i % 300);
            snprintf(want, sizeof want, "%d", i);
            CHECK(is(s, k, want)); // the value goes on after its NUL
        }
        CHECK(is(s, "a", "3") && jmap_db_count(s) == 302);
        jmap_db_close(s);
        s = jmap_db_open("basic");
        jmap_db_loaded(s);
    }
    jmap_db_close(s);
    jmap_db_put(NULL, "a", "b", 1); jmap_db_del(NULL, "a"); CHECK(jmap_db_commit(NULL, true) && !jmap_db_has(NULL, "a"));
    // Nothing readable in the file
    Buf raw = {0};
    CHECK(read_file(file("basic"), &raw) && !memmem(raw.p, raw.n, "xxxxxxxx", 8));
    buf_free(&raw);
}

// What waits to be sent has room put by for when the disk is full. A file written anew has it before it takes the old one's place (545)
static void room_put_by(void) {
    for (int dear = 0; dear < 2; dear++) {
        const char *name = dear ? "dear" : "cheap";
        Db *s = jmap_db_open(name);
        if (dear) jmap_db_early(s, "op");
        char v[1000];
        memset(v, 'x', sizeof v);
        renamed = 0;
        int i = 0;
        for (; i < 40000 && !renamed; i++) { jmap_db_put(s, "op/1", v, sizeof v); if (i % 10 == 0) jmap_db_commit(s, false), jmap_db_tidy(s); }
        CHECK(renamed && (dear ? renamed >= 1 << 20 : renamed < 1 << 19));
        put(s, "op/2", "after it"); CHECK(jmap_db_commit(s, true));
        jmap_db_close(s);
        s = jmap_db_open(name);
        jmap_db_loaded(s);
        CHECK(is(s, "op/2", "after it") && jmap_db_has(s, "op/1") && !jmap_db_damaged(s));
        jmap_db_close(s);
    }
}
// The disk fails for a moment while the file is written anew: the old one stays, and nothing is missing from it
static void not_certain(void) { // whoever asks for it to be on the disk for certain hears when it is not
    Db *s = jmap_db_open("certain");
    put(s, "a", "1");
    no_sync = true;
    CHECK(!jmap_db_commit(s, true) && !jmap_db_commit(s, true) && jmap_db_commit(s, false) && is(s, "a", "1"));
    no_sync = false;
    CHECK(jmap_db_commit(s, true));
    jmap_db_close(s);
}
static void unread(void) {
    static const char v[200000];
    int failed = 0;
    for (int at = 0; at < 4; at++) { // the head or the text, of the first frame or the second
        Db *s = jmap_db_open("unread");
        put(s, "precious", "mail");
        CHECK(jmap_db_commit(s, true));
        put(s, "second", "too");
        CHECK(jmap_db_commit(s, true));
        fail_after = at;
        for (int i = 0; i < 200 && fail_after >= 0; i++) {
            jmap_db_put(s, "x", v, sizeof v);
            CHECK(jmap_db_commit(s, false));
            jmap_db_tidy(s);
        }
        failed += fail_after < 0;
        fail_after = -1;
        CHECK(is(s, "precious", "mail") && is(s, "second", "too") && jmap_db_count(s) == 3);
        jmap_db_close(s);
        s = jmap_db_open("unread");
        CHECK(!jmap_db_damaged(s) && is(s, "precious", "mail") && is(s, "second", "too") && jmap_db_count(s) == 3);
        jmap_db_loaded(s);
        jmap_db_close(s);
        jmap_db_remove("unread");
    }
    CHECK(failed == 4);
}

// The disk does not give a file just now, or a part of it. It stays where it is, and is there when the disk gives it again: nothing takes its place, and nobody dies of it
static void not_given(void) {
    Db *s = jmap_db_open("given");
    put(s, "op/1", "precious"), jmap_db_close(s);
    CHECK(jmap_kept_put("given-file", "precious", 8));
    for (int way = 0; way < 2; way++) {
        bad_sector = "/given.log", no_map = way;
        s = jmap_db_open("given");
        CHECK(!s);
        jmap_db_close(s);
        bad_sector = NULL;
        s = jmap_db_open("given");
        CHECK(is(s, "op/1", "precious") && !jmap_db_damaged(s));
        jmap_db_loaded(s), jmap_db_close(s);
        Buf b = {0};
        bad_sector = "/out/";
        CHECK(!jmap_kept_get("given-file", &b));
        bad_sector = NULL;
        CHECK(jmap_kept_get("given-file", &b) && b.n == 8);
        buf_free(&b);
    }
    jmap_db_remove("given"), jmap_kept_del("given-file");
}
// The disk fails to make it certain. The kernel takes the pages for clean then, and a second question would be answered with yes, whatever the disk has: so all of it is written once more before that
static void unsure_once(void) {
    Db *s = jmap_db_open("unsure");
    jmap_db_loaded(s);
    put(s, "op/1", "one");
    no_sync = true;
    CHECK(!jmap_db_commit(s, true));
    no_sync = false;
    const int wrote = store_writes;
    CHECK(jmap_db_commit(s, true) && store_writes == wrote + 1);
    CHECK(jmap_db_commit(s, true) && store_writes == wrote + 1);
    jmap_db_close(s);
    s = jmap_db_open("unsure");
    CHECK(is(s, "op/1", "one") && !jmap_db_damaged(s));
    jmap_db_loaded(s), jmap_db_close(s), jmap_db_remove("unsure");
}

// The same of the store that mail_to_disk speaks of, which asks for the file by its name: nothing is certain until all of it is written once more, and the worker sees to that (jmap_db_settled)
bool mail_to_disk(void);
static void unsure_by_name(void) {
    Db *s = jmap_db_open("local");
    jmap_db_early(s, "op"), jmap_db_loaded(s);
    CHECK(jmap_db_commit(s, true) && mail_to_disk());
    for (int way = 0; way < 2; way++) { // the commit hears of it; mail_to_disk does
        put(s, "op/1", way ? "one" : "two");
        if (way) { CHECK(jmap_db_commit(s, false)); log_fails = 1; CHECK(!mail_to_disk()); }
        else { no_sync = true; CHECK(!jmap_db_commit(s, true)); no_sync = false; }
        CHECK(!mail_to_disk() && !mail_to_disk());
        const int wrote = store_writes;
        CHECK(jmap_db_settled(s) && store_writes > wrote && mail_to_disk());
    }
    jmap_db_close(s), jmap_db_remove("local");
}
// Two power cuts. The first leaves whole frames behind a piece that is none: they are dropped. The second comes when the new frame that stands there now is half on the disk: what was dropped stays away. Also when the disk fails to make the dropping certain:
// then nothing is written there before it is
static void dropped_for_good(void) {
    for (int way = 0; way < 2; way++) {
    char path[300];
    snprintf(path, sizeof path, "%s/data/fosta/twice.log", dir);
    Db *s = jmap_db_open("twice");
    jmap_db_loaded(s);
    put(s, "op/1", "precious"), jmap_db_commit(s, true);
    struct stat st;
    CHECK(!stat(path, &st));
    const size_t at = (size_t)st.st_size;
    for (int i = 1; i < 4; i++) { char k[20]; snprintf(k, sizeof k, "old/%d", i); put(s, k, "never heard of"); jmap_db_commit(s, false); }
    jmap_db_close(s);
    Buf now = {0};
    log_sure.n = 0;
    CHECK(read_file(path, &log_sure));
    memset(log_sure.p + at, 0, 28);
    CHECK(write_file(path, log_sure.p, log_sure.n, 0600));
    log_named = "/twice.log", no_sync = way;
    s = jmap_db_open("twice");
    CHECK(is(s, "op/1", "precious") && jmap_db_count(s) == 1);
    jmap_db_loaded(s);
    put(s, "new", "and a little longer"), CHECK(jmap_db_commit(s, false) == !way && jmap_db_kept(s) == !way);
    log_named = NULL;
    CHECK(read_file(path, &now) && (way || now.n > at + 40));
    while (log_sure.n < at + 40) buf_ch(&log_sure, 0);
    if (now.n > at + 40) memcpy(log_sure.p + at, now.p + at, 40);
    no_sync = false;
    CHECK(jmap_db_commit(s, false) && jmap_db_kept(s) && is(s, "new", "and a little longer"));
    jmap_db_close(s);
    s = jmap_db_open("twice"), CHECK(is(s, "new", "and a little longer") && jmap_db_count(s) == 2), jmap_db_loaded(s), jmap_db_close(s);
    CHECK(write_file(path, log_sure.p, log_sure.n, 0600));
    s = jmap_db_open("twice");
    CHECK(is(s, "op/1", "precious") && !jmap_db_has(s, "old/2") && !jmap_db_has(s, "old/3") && jmap_db_count(s) == 1);
    jmap_db_loaded(s), jmap_db_close(s), jmap_db_remove("twice");
    buf_free(&now), buf_free(&log_sure);
    }
}

// One byte of the head of a frame is another one: what stands behind that frame was on the disk for certain, and stays. Zeros there are a power cut: what was behind it nobody was promised
static void head_damaged(void) {
    char path[300];
    snprintf(path, sizeof path, "%s/data/fosta/head.log", dir);
    for (int way = 0; way < 3; way++) { // the sign by which it is known; how long it is; zeros
        Db *s = jmap_db_open("head");
        for (int i = 1; i <= 5; i++) { char k[20]; snprintf(k, sizeof k, "op/%d", i); put(s, k, "precious"); CHECK(jmap_db_commit(s, true)); }
        jmap_db_close(s);
        Buf b = {0};
        CHECK(read_file(path, &b));
        size_t at = 32;
        for (int i = 1; i < 3; i++) { u32 n; memcpy(&n, b.p + at + 4, 4); at += 28 + n + 16; } // the third
        if (way < 2) b.p[at + (way ? 6 : 1)] ^= 0x41; else memset(b.p + at, 0, 28);
        CHECK(write_file(path, b.p, b.n, 0600));
        buf_free(&b);
        for (int again = 0; again < 2; again++) {
            s = jmap_db_open("head");
            CHECK((is(s, "op/1", "precious") && is(s, "op/2", "precious") && !is(s, "op/3", "precious") && is(s, "op/4", "precious") == (way < 2) && is(s, "op/5", "precious") == (way < 2) && jmap_db_damaged(s) == (way < 2)) || (printf("    way %d, %d\n", way, again), false));
            jmap_db_loaded(s);
            put(s, "op/6", "after that"), CHECK(jmap_db_commit(s, true) && is(s, "op/6", "after that"));
            jmap_db_close(s);
        }
        jmap_db_remove("head");
    }
}
// The keyring opens while others are at the file: none of them may be left waiting
static Db *shared;
static atomic_long beats;
static atomic_bool enough;
static void *hammer(void *user) {
    while (!atomic_load(&enough)) { jmap_db_has(shared, "a"); atomic_fetch_add((atomic_long *)user, 1); }
    return NULL;
}
static void opened_among_others(void) {
    for (int round = 0; round < 60; round++) {
        pthread_t t[4];
        shared = jmap_db_memory("shared");
        put(shared, "a", "1");
        atomic_store(&enough, false);
        for (int k = 0; k < 4; k++) pthread_create(&t[k], NULL, hammer, &beats);
        CHECK(jmap_db_unlock(shared, "op", NULL) && !jmap_db_in_memory(shared) && is(shared, "a", "1"));
        long before = atomic_load(&beats);
        if (!HAPPENS(atomic_load(&beats) >= before + 50)) die("round %d: nobody gets the lock any more", round);
        atomic_store(&enough, true);
        for (int k = 0; k < 4; k++) pthread_join(t[k], NULL);
        jmap_db_loaded(shared);
        jmap_db_close(shared);
        jmap_db_remove("shared");
    }
}

// Commit i sets "n" to i and "k<i>" in one frame, and deletes "k<i-50>"
static void one_step(Db *s, int i) {
    char k[20], v[20];
    snprintf(v, sizeof v, "%d", i);
    snprintf(k, sizeof k, "k%d", i);
    put(s, "n", v); put(s, k, v);
    snprintf(k, sizeof k, "k%d", i - 50);
    jmap_db_del(s, k);
    jmap_db_commit(s, false);
}
// Whatever was cut off, what is there must be exactly the state after some step
static int whole(Db *s) {
    Buf b = {0};
    int n = jmap_db_get(s, "n", &b) ? atoi(b.p) : 0;
    buf_free(&b);
    for (int i = MAX(n - 60, 1); i <= n + 3; i++) {
        char k[20], v[20];
        snprintf(k, sizeof k, "k%d", i);
        snprintf(v, sizeof v, "%d", i);
        CHECK(is(s, k, i > n - 50 && i <= n ? v : NULL));
    }
    return n;
}
static void killed(void) {
    int last = 0;
    srand(3);
    for (int round = 0; round < 25; round++) {
        int fd[2];
        CHECK(!pipe(fd));
        pid_t p = fork();
        if (!p) {
            Db *s = jmap_db_open("killed");
            Buf b = {0};
            int n = jmap_db_get(s, "n", &b) ? atoi(b.p) : 0;
            jmap_db_loaded(s);
            for (;;) {
                one_step(s, ++n);
                if (write(fd[1], &n, sizeof n) < 0) _exit(1);
            }
        }
        close(fd[1]);
        int told = 0, v;
        for (int i = 0; i < 5; i++) if (read(fd[0], &v, sizeof v) == sizeof v) told = v;
        usleep((useconds_t)(rand() % 20000));
        kill(p, SIGKILL);
        while (read(fd[0], &v, sizeof v) == sizeof v) told = v;
        close(fd[0]);
        waitpid(p, NULL, 0);
        Db *s = jmap_db_open("killed");
        CHECK(s && !jmap_db_damaged(s));
        int n = whole(s);
        CHECK(n >= told && n > last); // everything it had reported is there
        last = n;
        jmap_db_close(s);
    }
    printf("killed 25 times, %d commits, none lost\n", last);
}
static void torn(void) {
    Db *s = jmap_db_open("torn");
    for (int i = 1; i <= 8; i++) one_step(s, i);
    jmap_db_close(s);
    Buf all = {0};
    char path[200];
    snprintf(path, sizeof path, "%s", file("torn"));
    read_file(path, &all);
    int seen = 8;
    for (size_t cut = all.n; cut > 32; cut--) { // every length it could have been left at
        write_file(path, all.p, cut, 0600);
        s = jmap_db_open("torn");
        CHECK(s);
        jmap_db_loaded(s);
        int n = whole(s);
        CHECK(n <= seen);
        seen = n;
        put(s, "more", "x"); // and it goes on from there
        jmap_db_close(s);
        s = jmap_db_open("torn");
        CHECK(is(s, "more", "x") && whole(s) == n);
        jmap_db_close(s);
    }
    CHECK(seen == 0);
    // A bit flipped anywhere: never a crash, never a wrong value taken for a good one
    int noticed = 0;
    for (size_t at = 0; at < all.n; at += 7) {
        all.p[at] ^= 0x10;
        write_file(path, all.p, all.n, 0600);
        all.p[at] ^= 0x10;
        s = jmap_db_open("torn");
        CHECK(s);
        if (!s) continue;
        noticed += jmap_db_damaged(s);
        for (int i = 1; i <= 8; i++) {
            char k[20], v[20];
            Buf b = {0};
            snprintf(k, sizeof k, "k%d", i);
            snprintf(v, sizeof v, "%d", i);
            if (jmap_db_get(s, k, &b)) CHECK(str_eq(b.p, v));
            buf_free(&b);
        }
        jmap_db_close(s);
    }
    CHECK(noticed > 5);
    buf_free(&all);
}

typedef struct { int n; size_t bytes; } Sum;
static void sum(const char *k, const char *v, size_t n, void *user) { (void)k; (void)v; Sum *s = user; s->n++; s->bytes += n; }
static void large(void) {
    Db *s = jmap_db_open("large");
    char v[400], k[30];
    for (int i = 0; i < 50000; i++) {
        memset(v, 'a' + i % 26, sizeof v);
        snprintf(k, sizeof k, "Eeaaa%d", i);
        jmap_db_put(s, k, v, sizeof v);
        snprintf(k, sizeof k, "Meaaa%d", i);
        jmap_db_put(s, k, v, 40);
        if (i % 500 == 0) jmap_db_commit(s, false);
    }
    jmap_db_close(s);
    double t = now_s();
    s = jmap_db_open("large");
    Sum x = {0};
    jmap_db_each(s, "", sum, &x);
    jmap_db_loaded(s);
    t = now_s() - t;
    CHECK(x.n == 100000 && x.bytes == 50000 * 440);
    printf("50 000 emails (%zu MB) read in %.0f ms\n", x.bytes >> 20, t * 1000);
    jmap_db_close(s);
}
static void *trims(void *user) { jmap_cache_trim(); return user; }
static void size_asked(void) { // by the window, while a slow disk is still being looked through
    pthread_t t;
    CHECK(jmap_cache_put("size", "x", 1));
    reads_dir = false; hangs_dir = true;
    CHECK(!pthread_create(&t, NULL, trims, NULL) && HAPPENS(reads_dir));
    alarm(30); // the old way it would stand here for ever
    CHECK(jmap_cache_size() > 0);
    alarm(0);
    hangs_dir = false;
    pthread_join(t, NULL);
}
static void blobs(void) {
    Buf b = {0};
    CHECK(!jmap_cache_get("1/x", &b));
    CHECK(jmap_cache_put("1/x", "hello\0there", 11) && jmap_cache_get("1/x", &b) && b.n == 11 && !memcmp(b.p, "hello\0there", 12));
    CHECK(jmap_cache_put("1/empty", NULL, 0) && jmap_cache_get("1/empty", &b) && b.n == 11);
    jmap_cache_del("1/x");
    CHECK(!jmap_cache_get("1/x", &b));
    CHECK(jmap_kept_put("o", "keep", 4) && jmap_kept_get("o", &b) && b.n == 15);
    jmap_kept_del("o");
    CHECK(!jmap_kept_get("o", &b));
    buf_free(&b);
    jmap_cache_limit(1 << 20);
    char *big = xcalloc(1, 100000), k[20];
    for (int i = 0; i < 30; i++) {
        snprintf(k, sizeof k, "b%d", i);
        CHECK(jmap_cache_put(k, big, 100000));
        CHECK(jmap_cache_get("b0", &b)); // in use all the time: stays
        b.n = 0;
        usleep(3000);
    }
    jmap_cache_trim();
    CHECK(jmap_cache_get("b0", &b) && jmap_cache_get("b29", &b) && !jmap_cache_get("b1", &b) && !jmap_cache_get("b10", &b));
    free(big);
    buf_free(&b);
}
// Killed again and again while the keyring is closed: what was done is there when it opens
static void before_the_key(void) {
    char path[200], k[20];
    int done = 0;
    snprintf(path, sizeof path, "%s/data/fosta/early.box", dir);
    for (int round = 0; round < 8; round++) {
        int fd[2];
        CHECK(!pipe(fd));
        pid_t p = fork();
        if (!p) {
            closed = true;
            jmap_key_forget();
            Db *s = jmap_db_memory("early");
            jmap_db_early(s, "op");
            for (int i = done; i < 100000; i++) {
                snprintf(k, sizeof k, "op/%d", i);
                put(s, k, "do this");
                if (i % 3 == 0) jmap_db_del(s, k); // done already, or taken back
                put(s, "label", "of the closed time");
                snprintf(k, sizeof k, "file/%d", i);
                jmap_kept_put(k, "content", 7);
                if (write(fd[1], &i, sizeof i) < 0) _exit(1);
            }
            _exit(0);
        }
        close(fd[1]);
        int v;
        for (int i = 0; i < 10; i++) if (read(fd[0], &v, sizeof v) == sizeof v) done = v + 1;
        usleep((useconds_t)(rand() % 5000));
        kill(p, SIGKILL);
        while (read(fd[0], &v, sizeof v) == sizeof v) done = v + 1;
        close(fd[0]);
        waitpid(p, NULL, 0);
    }
    Buf raw = {0};
    CHECK(read_file(path, &raw) && !memmem(raw.p, raw.n, "do this", 7) && !memmem(raw.p, raw.n, "of the closed", 13) && !memmem(raw.p, raw.n, "label", 5)); // nothing readable in it
    for (int i = 10; i < MAX(done, 11); i++) { // whole names: three letters alone come up by chance, once in some hundred runs
        snprintf(k, sizeof k, "op/%d", i); CHECK(!memmem(raw.p, raw.n, k, strlen(k)));
        snprintf(k, sizeof k, "file/%d", i); CHECK(!memmem(raw.p, raw.n, k, strlen(k)));
    }
    // One entry spoilt, and the last one torn
    raw.p[44 + 5] ^= 1;
    write_file(path, raw.p, raw.n - 9, 0600);
    closed = true;
    jmap_key_forget();
    Db *s = jmap_db_memory("early");
    CHECK(!jmap_db_unlock(s, "op", NULL) && jmap_db_in_memory(s) && !access(path, F_OK));
    // The disk does not take one more: known, and made good
    char box[220];
    snprintf(box, sizeof box, "%s.aside", path);
    jmap_db_early(s, "op");
    CHECK(jmap_db_kept(s) && !rename(path, box) && !mkdir(path, 0700));
    put(s, "op/late", "do this");
    CHECK(!jmap_db_kept(s) && !jmap_db_settled(s) && !jmap_db_kept(s));
    CHECK(!rmdir(path) && !rename(box, path) && jmap_db_settled(s) && jmap_db_kept(s));
    jmap_db_close(s); // and the program ends
    s = jmap_db_memory("early");
    closed = false;
    CHECK(jmap_db_unlock(s, "op", NULL) && !jmap_db_in_memory(s) && access(path, F_OK));
    CHECK(is(s, "op/late", "do this") && jmap_db_kept(s));
    jmap_db_del(s, "op/late");
    jmap_db_commit(s, false);
    int lost = 0, wrong = 0, told = 0;
    jmap_db_each(s, "op/", count_one, &told); // this is how the engine learns what waits to be sent
    for (int i = 0; i < done; i++) {
        snprintf(k, sizeof k, "op/%d", i);
        bool there = jmap_db_has(s, k);
        lost += !there && i % 3 != 0;
        told -= there;
        wrong += there && i % 3 == 0;
        Buf f = {0};
        snprintf(k, sizeof k, "file/%d", i);
        lost += !jmap_kept_get(k, &f) && i < done - 1;
        buf_free(&f);
    }
    CHECK(told >= 0 && told <= 1); // one more may have got into the box than the dying one could report
    CHECK(lost == 0 && wrong <= 1 && !jmap_db_has(s, "label")); // the entry that was spoilt is the first one, which was deleted anyway
    printf("%d things done with the keyring closed, 8 times killed: %d lost\n", done, lost);
    jmap_db_loaded(s);
    jmap_db_close(s);
    s = jmap_db_open("early");
    CHECK(jmap_db_has(s, "op/1") && jmap_db_has(s, "op/2"));
    jmap_db_loaded(s);
    // One is carried out. Then the power goes, and the box is there again, for nobody was certain that it had gone: it is not done a second time
    jmap_db_del(s, "op/1");
    jmap_db_close(s);
    write_file(path, raw.p, raw.n - 9, 0600);
    s = jmap_db_memory("early");
    CHECK(jmap_db_unlock(s, "op", NULL) && !jmap_db_has(s, "op/1") && jmap_db_has(s, "op/2") && access(path, F_OK));
    jmap_db_loaded(s);
    jmap_db_close(s);
    buf_free(&raw);
}
// What belongs together is one entry of the box: cut off anywhere, all of it is there or nothing (613). Beside it lie entries of one record each, as before
static void box_as_one(void) {
    char box[200];
    snprintf(box, sizeof box, "%s/data/fosta/early.box", dir);
    for (int cut = 0; cut < 2; cut++) {
        closed = true;
        jmap_key_forget();
        Db *s = jmap_db_memory("asone");
        jmap_db_early(s, "op");
        put(s, "op/alone", "before");
        struct stat was, is;
        CHECK(!stat(box, &was));
        jmap_db_together(s, true);
        put(s, "op/one", "do this");
        put(s, "label", "not for the box");
        put(s, "op/two", "and this");
        jmap_db_del(s, "op/alone");
        CHECK(!stat(box, &is) && is.st_size == was.st_size); // not before the end
        jmap_db_together(s, false);
        CHECK(jmap_db_kept(s) && !stat(box, &is) && is.st_size > was.st_size);
        jmap_db_close(s);
        if (cut) CHECK(!truncate(box, is.st_size - 1));
        closed = false;
        s = jmap_db_memory("asone");
        CHECK(jmap_db_unlock(s, "op", NULL));
        CHECK(jmap_db_has(s, "op/one") == !cut && jmap_db_has(s, "op/two") == !cut && jmap_db_has(s, "op/alone") == cut);
        jmap_db_loaded(s);
        jmap_db_del(s, "op/one"); jmap_db_del(s, "op/two"); jmap_db_del(s, "op/alone");
        jmap_db_close(s);
    }
}
// The keyring opens, and the disk does not take a file that the box has: the box stays, for that file is nowhere else. What it orders is done once all the same
static void box_and_full_disk(void) {
    char box[200], out[200], aside[220];
    snprintf(box, sizeof box, "%s/data/fosta/early.box", dir); snprintf(out, sizeof out, "%s/data/fosta/out", dir); snprintf(aside, sizeof aside, "%s.aside", out);
    closed = true;
    jmap_key_forget();
    Db *s = jmap_db_memory("fullbox");
    jmap_db_early(s, "op");
    put(s, "op/first", "do this");
    CHECK(jmap_kept_put("the only one", "content", 7) && jmap_kept_put("sent soon", "content too", 11));
    jmap_db_close(s);
    CHECK((!rename(out, aside) || errno == ENOENT) && write_file(out, "", 0, 0600)); // no file can be put there
    closed = false;
    s = jmap_db_memory("fullbox");
    CHECK(jmap_db_unlock(s, "op", NULL) && is(s, "op/first", "do this") && !access(box, F_OK));
    jmap_db_loaded(s);
    Buf f = {0};
    CHECK(jmap_kept_has("the only one") && jmap_kept_get("the only one", &f) && f.n == 7 && !memcmp(f.p, "content", 7)); // or the letter would be refused: "The attachment is no longer there" (645)
    f.n = 0;
    CHECK(jmap_kept_get("sent soon", &f) && f.n == 11);
    f.n = 0;
    jmap_kept_del("sent soon"); // it has gone, from the box as it is
    CHECK(!jmap_kept_has("sent soon"));
    jmap_db_del(s, "op/first"); // carried out
    jmap_db_close(s);
    CHECK(!unlink(out) && (!rename(aside, out) || errno == ENOENT));
    s = jmap_db_memory("fullbox");
    CHECK(!jmap_kept_has("sent soon") && jmap_db_unlock(s, "op", NULL) && !jmap_db_has(s, "op/first") && access(box, F_OK) && jmap_kept_get("the only one", &f) && f.n == 7 && !jmap_kept_has("sent soon"));
    buf_free(&f);
    jmap_db_loaded(s);
    jmap_kept_del("the only one");
    jmap_db_close(s);
}
static void shut_again(void) { closed = true; jmap_key_forget(); } // the next start, with the keyring closed
static Db *start(const char *name, bool open) {
    if (open) closed = false; else shut_again();
    Db *s = jmap_db_memory(name);
    jmap_db_early(s, "op");
    if (open) { CHECK(jmap_db_unlock(s, "op", NULL)); jmap_db_loaded(s); }
    return s;
}
// The keyring opens, and the power goes when the log has the mark and the box is not certain to be gone. It is there again as the disk had it, and to that comes what is done
// before the keyring opens the next time: a letter among it, which must not count as taken (638)
static void box_cut_short(void) {
    char box[200];
    struct stat st;
    snprintf(box, sizeof box, "%s/data/fosta/early.box", dir);
    Db *s = start("cut", false);
    put(s, "op/1", "one");
    CHECK(sync_path(box)); // some other time it was
    put(s, "op/2", "two");
    jmap_db_close(s);
    s = start("cut", true);
    CHECK(access(box, F_OK) && is(s, "op/1", "one") && is(s, "op/2", "two"));
    jmap_db_del(s, "op/1"), jmap_db_del(s, "op/2"); // done
    jmap_db_close(s);
    CHECK(write_file(box, box_sure.p, box_sure.n, 0600)); // the power is back
    s = start("cut", false);
    put(s, "op/3", "a letter");
    CHECK(jmap_db_kept(s));
    jmap_db_close(s);
    s = start("cut", true);
    CHECK(is(s, "op/3", "a letter") && !jmap_db_has(s, "op/1") && !jmap_db_has(s, "op/2") && access(box, F_OK));
    jmap_db_close(s);
    // The disk fails with the box: it stays, nothing of it is taken or marked, and everything goes on as with a closed keyring
    s = start("cut", false);
    put(s, "op/4", "four");
    CHECK(jmap_kept_put("file/4", "old", 3) && !stat(box, &st));
    closed = false;
    box_fails = 2; // also with a new file in its place
    CHECK(!jmap_db_unlock(s, "op", NULL) && !box_fails && jmap_db_in_memory(s) && jmap_key_known() && !access(box, F_OK));
    put(s, "op/5", "five");
    CHECK(jmap_kept_put("file/4", "new", 3) && jmap_db_kept(s)); // into the box, behind the older one
    const ino_t first = st.st_ino;
    CHECK(jmap_db_unlock(s, "op", NULL) && access(box, F_OK) && is(s, "op/4", "four") && is(s, "op/5", "five")); // the second time the disk says yes, and has forgotten what it lost
    Buf f = {0};
    CHECK(jmap_kept_get("file/4", &f) && f.n == 3 && !memcmp(f.p, "new", 3) && st.st_ino == first);
    buf_free(&f);
    jmap_kept_del("file/4");
    jmap_db_loaded(s);
    jmap_db_close(s);
}
// With the keyring closed and a full disk an order is deleted: it is not there again when the keyring opens (641)
static void deleted_on_full_disk(void) {
    char box[200], aside[220];
    snprintf(box, sizeof box, "%s/data/fosta/early.box", dir); snprintf(aside, sizeof aside, "%s.aside", box);
    static char big[1 << 20];
    for (int how = 0; how < 4; how++) {
        Db *s = start("gone", false);
        put(s, "op/1", "send this");
        CHECK(jmap_db_kept(s) && !rename(box, aside) && !mkdir(box, 0700));
        jmap_db_del(s, "op/1");
        CHECK(!jmap_db_kept(s));
        for (int i = 0; how & 1 && i < 8; i++) { jmap_db_put(s, "outbox", big, sizeof big - 100 + (size_t)i); jmap_db_commit(s, false); } // what is overwritten is thrown away
        if (how & 1) put(s, "outbox", "");
        for (int i = 0; how & 1 && i < 3000; i++) { char k[20]; snprintf(k, sizeof k, "other/%d", i); put(s, k, "x"); } // the table of the keys grows
        CHECK(!rmdir(box) && !rename(aside, box));
        if (how & 2) { // there is room again: now it is written down, and the program ends
            CHECK(jmap_db_settled(s) && jmap_db_kept(s));
            jmap_db_close(s);
            s = start("gone", true);
        } else { closed = false; CHECK(jmap_db_unlock(s, "op", NULL)); jmap_db_loaded(s); }
        CHECK(!jmap_db_has(s, "op/1"));
        jmap_db_close(s);
        jmap_db_remove("gone");
    }
}
// The box is there again after everything in it was done: the file of a letter that has gone does not come back, and one that was kept since then stays (644)
static void files_of_old(void) {
    char box[200];
    snprintf(box, sizeof box, "%s/data/fosta/early.box", dir);
    Buf raw = {0}, f = {0};
    Db *s = start("files", false);
    put(s, "op/1", "send this");
    CHECK(jmap_kept_put("of 1", "attachment", 10) && jmap_kept_put("again", "old", 3));
    jmap_kept_del("again");
    jmap_db_close(s);
    CHECK(read_file(box, &raw));
    s = start("files", true);
    CHECK(jmap_kept_has("of 1") && !jmap_kept_has("again"));
    jmap_kept_del("of 1"); jmap_db_del(s, "op/1"); // it has gone
    CHECK(jmap_kept_put("again", "new", 3));
    jmap_db_close(s);
    CHECK(write_file(box, raw.p, raw.n, 0600));
    jmap_key_forget();
    s = start("files", true);
    CHECK(!jmap_kept_has("of 1") && !jmap_db_has(s, "op/1") && jmap_kept_get("again", &f) && f.n == 3 && !memcmp(f.p, "new", 3) && access(box, F_OK));
    jmap_kept_del("again");
    jmap_db_close(s);
    buf_free(&raw); buf_free(&f);
}
// ── Two things in one step ──────────────────────────────────────
static atomic_bool stop_it;
static void *others(void *arg) { // another thread, which puts and commits all the time
    Db *s = arg;
    for (int i = 0; !atomic_load(&stop_it); i++) { char k[20]; snprintf(k, sizeof k, "other/%d", i % 9); put(s, k, "x"); jmap_db_commit(s, false); }
    return NULL;
}
static void as_one(Db *s, int i, size_t n) { // an order, and the outbox that says so
    char k[20], *v = xmalloc(n + 20);
    memset(v, 'o', n + 20);
    int len = snprintf(v, 20, "%d ", i);
    v[len] = 'o';
    snprintf(k, sizeof k, "op/%d", i);
    jmap_db_together(s, true);
    jmap_db_put(s, "outbox", v, n + 10);
    CHECK(jmap_db_commit(s, false) && is(s, k, NULL)); // that waits for the end
    put(s, k, "go"); if (i > 1) { char was[20]; snprintf(was, sizeof was, "op/%d", i - 1); jmap_db_del(s, was); }
    jmap_db_commit(s, false);
    jmap_db_together(s, false);
    free(v);
}
static int said(Db *s) { // what the outbox says; the order has to be there with it, and no other
    Buf b = {0};
    int n = jmap_db_get(s, "outbox", &b) ? atoi(b.p) : 0, orders = 0;
    char k[20];
    snprintf(k, sizeof k, "op/%d", n);
    jmap_db_each(s, "op/", count_one, &orders);
    CHECK(orders == (n > 0) && (!n || jmap_db_has(s, k)));
    buf_free(&b);
    return n;
}
static void one_step_only(void) {
    char path[200];
    Db *s = jmap_db_open("one");
    pthread_t t;
    atomic_store(&stop_it, false);
    CHECK(!pthread_create(&t, NULL, others, s));
    for (int i = 1; i <= 300; i++) as_one(s, i, 100);
    atomic_store(&stop_it, true);
    pthread_join(t, NULL);
    CHECK(jmap_late_through()), jmap_db_tidy(s); // on a quick disk the other thread has written so much that the store would be written anew when it is closed, and the steps would be gone that are looked at
    for (int i = 300; i <= 304; i++) { if (i > 300) as_one(s, i, 100); CHECK(jmap_late_through()); } // each a frame of its own: a disk that is behind gets what waits as one
    jmap_db_close(s);
    // The file ends at any byte whatever: all of a step, or nothing of it
    Buf all = {0};
    snprintf(path, sizeof path, "%s", file("one"));
    CHECK(read_file(path, &all) && all.n > 900);
    int last = -1, steps = 0;
    for (size_t n = all.n - 900; n <= all.n; n++) {
        CHECK(write_file(path, all.p, n, 0600));
        s = jmap_db_open("one");
        int now = said(s);
        jmap_db_loaded(s);
        CHECK(now >= last);
        steps += now > last;
        last = now;
        jmap_db_close(s);
    }
    CHECK((last == 304 && steps > 3) || (printf("    last %d, %d steps, %zu bytes\n", last, steps, all.n), false));
    // In the middle, over a frame of another thread: each frame that names the outbox names its order
    for (size_t n = 32; n < all.n; n += MAX(97, all.n / 3000)) { // how much the other thread has written hangs on how busy the computer is: a megabyte took a quarter of an hour
        CHECK(write_file(path, all.p, n, 0600)); s = jmap_db_open("one"); said(s); jmap_db_loaded(s); jmap_db_close(s); }
    // Large ones, up to what one record may hold
    unlink(path);
    s = jmap_db_open("one");
    for (int i = 1; i <= 3; i++) as_one(s, i, 15 << 20);
    jmap_db_close(s);
    s = jmap_db_open("one");
    CHECK(said(s) == 3 && !jmap_db_damaged(s));
    jmap_db_loaded(s);
    jmap_db_close(s);
    unlink(path);
    // Killed at any moment
    for (int round = 0; round < 25; round++) {
        int fd[2];
        CHECK(!pipe(fd));
        pid_t p = fork();
        if (!p) { s = jmap_db_open("one"); int n = said(s); jmap_db_loaded(s); for (;;) { as_one(s, ++n, 3000); if (write(fd[1], &n, sizeof n) < 0) _exit(1); } }
        close(fd[1]);
        int told = 0, v;
        if (read(fd[0], &v, sizeof v) == sizeof v) told = v; // it is at it
        usleep((useconds_t)(rand() % 12000));
        kill(p, SIGKILL);
        while (read(fd[0], &v, sizeof v) == sizeof v) told = v;
        close(fd[0]);
        waitpid(p, NULL, 0);
        s = jmap_db_open("one");
        CHECK(s && !jmap_db_damaged(s));
        int now = said(s);
        CHECK(told && now >= told); // and everything it had reported is there
        jmap_db_loaded(s);
        jmap_db_close(s);
        if (round == 24) printf("%d steps, killed 25 times: each whole or not there\n", now);
    }
    unlink(path);
    Db *m = jmap_db_memory("one"); // while the keyring is closed it does no harm
    as_one(m, 1, 10);
    CHECK(jmap_db_has(m, "outbox") && jmap_db_has(m, "op/1"));
    jmap_db_together(NULL, true); jmap_db_together(NULL, false);
    jmap_db_close(m);
    buf_free(&all);
}
// ── What a killed run leaves half-written ───────────────────────
typedef char Name[100];
static const char *out(const char *name) {
    static char p[4][400];
    static int turn;
    char *to = p[turn = (turn + 1) % 4];
    snprintf(to, 400, "%.100s/data/fosta/out/%.200s", dir, name);
    return to;
}
static bool lies(const char *name) { struct stat st; return !lstat(out(name), &st); }
static void lay(const char *name, const void *p, size_t n) { // without write_file, which would lay a temporary one itself
    int fd = open(out(name), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    CHECK(fd >= 0 && write(fd, p, n) == (ssize_t)n);
    close(fd);
}
static int listed(Name *names, int max) { // so many at most
    int n = 0;
    DIR *d = opendir(out(""));
    for (struct dirent *e; d && (e = readdir(d));) if (e->d_name[0] != '.' && n < max) snprintf(names[n++], sizeof(Name), "%.99s", e->d_name);
    if (d) closedir(d);
    return n;
}
static int over(void) { // the number of a process that is no more
    pid_t p = fork();
    if (!p) _exit(0);
    waitpid(p, NULL, 0);
    return p;
}
static void fill(const char *key, int keys, size_t n) { // writes kept files until it is killed
    char *big = xmalloc(n), k[40];
    memset(big, 'y', n);
    for (int i = 0;; i++) { snprintf(k, sizeof k, "%s/%d", key, i % keys); jmap_kept_put(k, big, n); }
}
static bool halfway(void) { Name all[40]; bool any = false; for (int i = listed(all, 40); i--;) any |= strstr(all[i], ".new") != NULL; return any; }
static void sweeping(void) {
    static const char *const KEYS[] = {"1/77/-1", "1/77/0", "doubt/1/5"};
    Name name[3], all[40], files[43], half;
    for (int n; (n = listed(all, 40)) > 0;) for (int i = 0; i < n; i++) CHECK(!unlink(out(all[i]))); // of the tests before
    Db *s = jmap_db_open("sweep");
    put(s, "op/1/77", "x");
    jmap_db_commit(s, true);
    CHECK(jmap_kept_sweep(s, NULL, 0) == 0);
    int had = 0;
    for (int i = 0; i < 3; i++) { // how the three are called on the disk
        CHECK(jmap_kept_put(KEYS[i], "whole", 5));
        int n = listed(all, 40);
        for (int k = 0; k < n; k++) {
            bool old = false;
            for (int x = 0; x < had; x++) old |= str_eq(files[x], all[k]);
            if (!old) memcpy(name[i], all[k], sizeof(Name)), memcpy(files[had++], all[k], sizeof(Name));
        }
        CHECK(strlen(name[i]) == 40 && had == i + 1);
    }
    Buf whole = {0};
    CHECK(read_file(out(name[0]), &whole));
    int dead = over();
    // Half-written, of a run that is over: goes. The finished one beside it stays, named or not
    #define HALF(of, pid, n) snprintf(half, sizeof half, "%.40s.new%d-%d", of, (int)(pid), n)
    HALF(name[0], dead, 3);
    lay(half, whole.p, whole.n - 7);
    CHECK(jmap_kept_sweep(s, KEYS, 3) == 1 && !lies(half) && lies(name[0]) && lies(name[1]) && lies(name[2]));
    lay(half, whole.p, whole.n); // whole, but the finished one is there
    CHECK(jmap_kept_sweep(s, KEYS, 3) == 1 && !lies(half) && lies(name[0]));
    lay(half, "", 0);
    CHECK(jmap_kept_sweep(s, NULL, 0) == 1 && !lies(half));
    struct timespec long_ago[2] = {{.tv_sec = 1000}, {.tv_sec = 1000}};
    for (int i = 0; i < 3; i++) CHECK(!utimensat(AT_FDCWD, out(name[i]), long_ago, 0));
    CHECK(jmap_kept_sweep(s, NULL, 0) == 0 && lies(name[0]) && lies(name[1]) && lies(name[2])); // that nobody names them is no reason
    static const char LOST[] = "00112233445566778899aabbccddeeff00112233"; // one of an earlier run, a second old: its age says nothing
    lay(LOST, whole.p, whole.n);
    CHECK(jmap_kept_sweep(s, KEYS, 1) == 0 && lies(LOST)); // no account was removed
    CHECK(jmap_kept_forgotten_gone() == 1 && !lies(LOST) && lies(name[0]) && lies(name[1]) && lies(name[2]) && jmap_kept_forgotten_gone() == 0); // now one is, while others remain
    lay(LOST, whole.p, whole.n);
    bool certain = false;
    CHECK(jmap_kept_sweep_all(s, KEYS, 1, &certain) == 1 && certain && !lies(LOST) && lies(name[0]) && lies(name[1]) && lies(name[2])); // or was: what this run wrote itself stays, however old it looks
    // One that cannot be deleted, or is still being written by somebody, or a box that is not empty yet: then nothing is certain, and the next start tries again
    lay(LOST, whole.p, whole.n);
    char out_[300], early[300];
    snprintf(out_, sizeof out_, "%s/data/fosta/out", dir), snprintf(early, sizeof early, "%s/data/fosta/early.box", dir);
    if (getuid()) { CHECK(!chmod(out_, 0500) && jmap_kept_sweep_all(s, KEYS, 3, &certain) == 0 && !certain && lies(LOST)); CHECK(!chmod(out_, 0700)); }
    CHECK(write_file(early, "x", 1, 0600) && jmap_kept_sweep_all(s, KEYS, 3, &certain) == 0 && !certain && lies(LOST) && !unlink(early));
    no_more = true; CHECK(jmap_kept_sweep_all(s, KEYS, 3, &certain) == 0 && !certain); no_more = false; CHECK(lies(LOST));
    CHECK(jmap_kept_sweep_all(s, KEYS, 3, &certain) == 1 && certain && !lies(LOST));
    // What was written and deleted is not remembered for ever
    const int noted = jmap_kept_noted();
    for (int i = 0; i < 300; i++) { char k[40]; snprintf(k, sizeof k, "9/%d/0", i); CHECK(jmap_kept_put(k, "some", 4)); jmap_kept_del(k); }
    CHECK(jmap_kept_noted() == noted);
    // Whole, still needed, and the finished one is not there: killed just before it got its name. Not needed: it goes
    CHECK(!unlink(out(name[0])));
    lay(half, whole.p, whole.n);
    Buf found = {0};
    CHECK(jmap_kept_sweep(s, KEYS, 3) == 0 && !lies(half) && lies(name[0]) && jmap_kept_get(KEYS[0], &found) && found.n == 5 && !memcmp(found.p, "whole", 5)); // it gets it now (588)
    CHECK(named_file && synced == named_file); // but not before the disk has it: after a power cut an empty file with its name would be taken for the copy (1100)
    buf_free(&found);
    CHECK(!unlink(out(name[0])));
    lay(half, whole.p, whole.n);
    CHECK(jmap_kept_sweep(s, KEYS + 1, 2) == 1 && !lies(half));
    lay(half, whole.p, whole.n - 1); // needed, but not whole
    CHECK(jmap_kept_sweep(s, KEYS, 3) == 1 && !lies(half));
    CHECK(jmap_kept_put(KEYS[0], "whole", 5));
    // Names that only look like it, a directory, a link
    static const char *const ODD[] = {"%.40s.new%d-", "%.40s.new%d", "%.40s.new-%d", "%.40s.new%d-3x", "%.39s.new%d-3", "%.40sa.new%d-3", "%.39sG.new%d-3", "%.40s.new%d-3.new4-4", "%.40s.old%d-3"};
    Name odd[COUNT(ODD)], folder, link;
    #pragma GCC diagnostic push
    #pragma GCC diagnostic ignored "-Wformat-nonliteral"
    for (int i = 0; i < COUNT(ODD); i++) snprintf(odd[i], sizeof odd[i], ODD[i], name[0], dead), lay(odd[i], "xxxxxxxxxx", 10);
    #pragma GCC diagnostic pop
    snprintf(folder, sizeof folder, "%.40s.new%d-8", name[1], dead); snprintf(link, sizeof link, "%.40s.new%d-9", name[1], dead);
    CHECK(!mkdir(out(folder), 0700) && !symlink(out(name[2]), out(link)));
    CHECK(jmap_kept_sweep(s, KEYS, 3) == 0 && lies(folder) && lies(link) && lies(name[2]));
    for (int i = 0; i < COUNT(ODD); i++) CHECK(lies(odd[i]) && !unlink(out(odd[i])));
    CHECK(!rmdir(out(folder)) && !unlink(out(link)));
    // A second copy that is running: its number lives; and in another container the number says nothing, but it holds the file
    pid_t p = fork();
    if (!p) for (;;) pause();
    HALF(name[0], p, 1);
    lay(half, whole.p, 20);
    CHECK(jmap_kept_sweep(s, KEYS, 3) == 0 && lies(half));
    kill(p, SIGKILL); waitid(P_PID, (id_t)p, NULL, WEXITED | WNOWAIT); // dead, but nobody has collected it: its number is still taken
    CHECK(!kill(p, 0) && jmap_kept_sweep(s, KEYS, 3) == 1 && !lies(half));
    waitpid(p, NULL, 0);
    lay(half, whole.p, 20);
    int fd = open(out(half), O_WRONLY);
    CHECK(fd >= 0 && !flock(fd, LOCK_EX) && jmap_kept_sweep(s, KEYS, 3) == 0 && lies(half));
    close(fd);
    CHECK(jmap_kept_sweep(s, KEYS, 3) == 1 && !lies(half));
    // Whoever writes a kept file does hold it, up to the moment in which it gets its name
    p = fork();
    if (!p) fill("big", 1, 40 << 20);
    int seen = 0, loose = 0;
    for (double from = now_s(); now_s() < from + 2 || (seen <= 3 && now_s() < from + STEADY);) {
        int n = listed(all, 40);
        for (int i = 0; i < n; i++) {
            struct stat st;
            if (!strstr(all[i], ".new") || (fd = open(out(all[i]), O_RDONLY)) < 0) continue;
            if (flock(fd, LOCK_EX | LOCK_NB)) seen++;
            else if (!fstat(fd, &st) && st.st_nlink && st.st_size && lies(all[i])) loose++;
            close(fd);
        }
    }
    CHECK(seen > 3 && !loose);
    kill(p, SIGKILL); waitpid(p, NULL, 0);
    // Killed in the middle, again and again: afterwards nothing half-written is left, and what has a name opens
    int swept = jmap_kept_sweep(s, KEYS, 3);
    for (int round = 0; round < 12; round++) {
        p = fork();
        if (!p) fill("many", 3, 8 << 20);
        CHECK(HAPPENS(halfway()));
        for (double end = now_s() + STEADY;;) { // held where it is, and let on again if that was between two files
            usleep((useconds_t)(rand() % 20000));
            kill(p, SIGSTOP); waitpid(p, NULL, WUNTRACED);
            if (halfway() || now_s() > end) break;
            kill(p, SIGCONT);
        }
        kill(p, SIGKILL); waitpid(p, NULL, 0);
        int one = jmap_kept_sweep(s, KEYS, 3);
        CHECK(one == 1);
        swept += one;
    }
    int n = listed(all, 40);
    for (int i = 0; i < n; i++) CHECK(!strstr(all[i], ".new"));
    for (int i = 0; i < 3; i++) {
        char k[20];
        Buf got = {0};
        snprintf(k, sizeof k, "many/%d", i);
        CHECK(!jmap_kept_get(k, &got) || got.n == 8 << 20);
        buf_free(&got); jmap_kept_del(k);
    }
    jmap_kept_del("big/0");
    printf("killed 13 times while writing, %d half-written files cleared up\n", swept);
    // Not certain what is needed: nothing is touched
    HALF(name[0], dead, 3);
    lay(half, whole.p, 20);
    CHECK(jmap_kept_sweep(NULL, KEYS, 3) == 0 && lies(half));
    Db *memory = jmap_db_memory("other"); // the keyring has not answered, or another process has the file
    CHECK(jmap_kept_sweep(memory, KEYS, 3) == 0 && lies(half));
    jmap_db_close(memory);
    char box[300], path[200];
    snprintf(box, sizeof box, "%s/data/fosta/early.box", dir);
    CHECK(write_file(box, "x", 1, 0600) && jmap_kept_sweep(s, KEYS, 3) == 0 && lies(half) && !unlink(box));
    closed = true;
    jmap_key_forget(); // locked again
    CHECK(jmap_kept_sweep(s, KEYS, 3) == 0 && lies(half));
    closed = false;
    jmap_db_close(s);
    // The store ends in the middle of something: not now, but at the next start, when it is whole again
    Buf log = {0};
    snprintf(path, sizeof path, "%s", file("sweep"));
    CHECK(read_file(path, &log));
    fd = open(path, O_WRONLY | O_APPEND);
    CHECK(fd >= 0 && write(fd, log.p + 32, 20) == 20);
    close(fd);
    s = jmap_db_open("sweep");
    CHECK(s && !jmap_db_damaged(s) && jmap_kept_sweep(s, KEYS, 3) == 0 && lies(half));
    for (int i = 0; i < 6; i++) { char k[20]; snprintf(k, sizeof k, "op/1/%d", i); put(s, k, "do this"); jmap_db_commit(s, true); }
    jmap_db_close(s);
    s = jmap_db_open("sweep");
    CHECK(jmap_kept_sweep(s, KEYS, 3) == 1 && !lies(half));
    jmap_db_close(s);
    // Damaged in the middle: never
    lay(half, whole.p, 20);
    log.n = 0;
    CHECK(read_file(path, &log));
    log.p[32 + 30] ^= 1;
    CHECK(write_file(path, log.p, log.n, 0600));
    for (int i = 0; i < 2; i++) {
        s = jmap_db_open("sweep");
        CHECK(s && jmap_db_damaged(s) && jmap_kept_sweep(s, KEYS, 3) == 0 && lies(half));
        jmap_db_close(s);
    }
    CHECK(lies(name[0]) && lies(name[1]) && lies(name[2]));
    unlink(out(half));
    for (int i = 0; i < 3; i++) jmap_kept_del(KEYS[i]);
    buf_free(&log); buf_free(&whole);
}
// The run that made the key was killed between the renaming of its file and the sync of the folder (612). It can be read, and nobody knows that it is not certain: so it is
// saved once more before anything is sealed with it, and if that fails nothing is. Only at the very first: key_unsure says it within one run
static void made_and_killed(void) {
    u8 key[32];
    Buf text = {0};
    char path[200];
    random_bytes(key, 32);
    base64_encode(key, 32, false, &text);
    kept = xstrdup(text.p);
    half_kept = true;
    Db *s = jmap_db_open("first");
    CHECK(sets == 1 && jmap_db_in_memory(s) && !jmap_key_known() && !jmap_anything_kept());
    CHECK(!jmap_kept_put("a file", "x", 1) && !jmap_anything_kept());
    half_kept = false;
    full_disk = true; // the keyring is open, and it is the disk that has no room: that is said, and not that the keyring is locked (678)
    CHECK(!jmap_db_unlock(s, "", NULL) && !jmap_key_known() && jmap_key_full());
    full_disk = false;
    const int sets_ = sets;
    CHECK(jmap_db_unlock(s, "", NULL) && sets == sets_ + 1 && !sealed_before && jmap_key_known() && str_eq(kept, text.p));
    jmap_db_close(s);
    jmap_key_forget();
    s = jmap_db_open("first"); // from then on it is known to be the one
    CHECK(!jmap_db_in_memory(s) && sets == sets_ + 1);
    jmap_db_close(s);
    jmap_db_remove("first"); // and all is as before for those that follow
    static const char *const FILES[] = {"key.check", "key.public"};
    for (int i = 0; i < 2; i++) { snprintf(path, sizeof path, "%s/data/fosta/%s", dir, FILES[i]); unlink(path); }
    jmap_key_forget();
    free(kept), kept = NULL;
    buf_free(&text);
    CHECK(!jmap_anything_kept());
}
static void no_room_for_the_key(void) { // it is the disk, and no keyring that is locked; with room on it there is a key (564)
    full_disk = true;
    Db *s = jmap_db_open("first");
    CHECK(jmap_db_in_memory(s) && !jmap_key_known() && jmap_key_full() && !jmap_key_lost());
    full_disk = false;
    half_kept = true; // read back or not: nothing is sealed with a key that a power cut could still take away (565)
    for (int i = 0; i < 3; i++) CHECK(!jmap_db_unlock(s, "", NULL) && !jmap_key_known() && !jmap_key_full() && !jmap_anything_kept());
    char *same = xstrdup(kept);
    half_kept = false;
    CHECK(jmap_db_unlock(s, "", NULL) && jmap_key_known() && !jmap_key_full() && !jmap_db_in_memory(s));
    CHECK(str_eq(kept, same)); // and it was not replaced
    free(same);
    jmap_db_close(s);
}
// ── Nobody but who wants it waits for the disk (890) ────────────
#define QUICK(what) do { const double t_ = now_s(); what; const double took = now_s() - t_; CHECK(took < 1 || (printf("    %s: %.0f ms\n", #what, took * 1000), false)); } while (0)
typedef struct { Db *s; const char *key; atomic_bool ok, done; } Sure;
static void *makes_sure(void *u) { Sure *w = u; if (w->key) put(w->s, w->key, "1"); w->ok = jmap_db_commit(w->s, true); w->done = true; return NULL; }
static void *writes_it(void *u) { Sure *w = u; put(w->s, w->key, "1"); w->ok = jmap_db_commit(w->s, false); w->done = true; return NULL; }
static void *tidies(void *s) { jmap_db_tidy(s); return NULL; }
bool mail_to_disk(void);
void mail_files_begin(void), mail_files_end(double seconds);
static void *all_to_disk(void *u) { atomic_store((atomic_bool *)u, mail_to_disk()); return NULL; }
static void order_of(const char *k, const char *v, size_t n, void *user) { (void)v; (void)n; buf_fmt(user, "%s ", k); }
static void slow_disk(void) {
    Db *s = jmap_db_open("slow");
    jmap_db_early(s, "op");
    jmap_db_loaded(s);
    put(s, "op/1", "one"); CHECK(jmap_db_commit(s, true));
    for (int way = 0; way < 4; way++) { // the disk says that it has it, or that it has not; and the second one has something of his own, or wants what is there already to be certain
        const bool fails = way % 2, own = way < 2;
        Sure a = {.s = s, .key = "op/a"}, b = {.s = s, .key = own ? "op/b" : NULL};
        pthread_t t[2];
        hangs = true; no_sync = fails;
        pthread_create(&t[0], NULL, makes_sure, &a);
        CHECK(HAPPENS(waiting == 1));
        // The window goes on, and what it does is in the file, in its order, as if nothing were
        QUICK(CHECK(is(s, "op/1", "one") && is(s, "op/a", "1") && jmap_db_count(s) >= 2 && !jmap_db_in_memory(s)));
        QUICK(put(s, "op/2", "two"); CHECK(jmap_db_commit(s, false) && jmap_db_kept(s)));
        QUICK(jmap_db_together(s, true); put(s, "op/3", "three"); jmap_db_del(s, "op/2"); put(s, "outbox", "three"); jmap_db_together(s, false); CHECK(jmap_db_kept(s)));
        // Somebody else who wants to be certain is not told so before it is true, also when it is the first one's disk that he waits for
        pthread_create(&t[1], NULL, makes_sure, &b);
        usleep(50000);
        CHECK(!a.done && !b.done);
        int n = syncs;
        hangs = false;
        pthread_join(t[0], NULL), pthread_join(t[1], NULL);
        CHECK(a.ok == !fails && b.ok == !fails && syncs == n + 1); // the second one had it done again, for the window has written meanwhile
        no_sync = false;
        n = syncs;
        if (!fails) put(s, "op/4", "four"), CHECK(jmap_db_commit(s, false)); // and then the disk is asked once more, and not a second time
        CHECK(jmap_db_commit(s, true) && syncs == n + 1 && jmap_db_commit(s, true) && syncs == n + 1);
    }
    Buf all = {0};
    jmap_db_close(s);
    s = jmap_db_open("slow");
    jmap_db_each(s, "", order_of, &all);
    CHECK(str_eq(all.p, "op/1 op/b op/4 op/a op/3 outbox ") || (printf("    %s\n", all.p), false));
    buf_free(&all);
    jmap_db_loaded(s);
    jmap_db_close(s);
}
// What the window does while a store is written anew: it does not wait, the old file stays, whole, and the next time all of it is in the new one. Killed when that has just taken
// the old one's place, everything is there (1060)
static void swell(Db *s) { // most of it is history now
    static const char big[3 << 20];
    for (int i = 0; i < 2; i++) jmap_db_put(s, "big", big, sizeof big), CHECK(jmap_db_commit(s, false));
    put(s, "big", ""); CHECK(jmap_db_commit(s, false));
}
static void slow_and_anew(void) {
    for (int way = 0; way < 4; way++) { // 0: nobody comes in between. 1: something is written. 2: only put. 3: two things in one step, and written
        const pid_t pid = fork();
        if (!pid) {
            bad = 0;
            Db *s = jmap_db_open("anew-slow");
            jmap_db_early(s, "op");
            jmap_db_loaded(s);
            put(s, "op/1", "send this"); put(s, "outbox", "one letter"); CHECK(jmap_db_commit(s, false));
            swell(s);
            hangs_anew = true; renamed = 0;
            pthread_t t;
            pthread_create(&t, NULL, tidies, s);
            CHECK(HAPPENS(waiting == 1));
            QUICK(CHECK(is(s, "op/1", "send this") && jmap_db_kept(s)));
            if (way == 1) QUICK(put(s, "op/2", "and this"); CHECK(jmap_db_commit(s, false)));
            if (way == 2) QUICK(jmap_db_del(s, "op/1"));
            if (way == 3) QUICK(jmap_db_together(s, true); put(s, "op-sent/1", "it has failed"); jmap_db_del(s, "op/1"); put(s, "outbox", "it has failed"); jmap_db_together(s, false));
            hangs_anew = false;
            pthread_join(t, NULL);
            CHECK(!renamed == (way > 0));
            if (way == 2) CHECK(jmap_db_commit(s, false));
            dies_anew = true;
            if (!bad && !way) kill(getpid(), SIGKILL);
            if (!bad) jmap_db_tidy(s);
            _exit(1);
        }
        int st;
        waitpid(pid, &st, 0);
        CHECK(WIFSIGNALED(st));
        Db *s = jmap_db_open("anew-slow");
        jmap_db_loaded(s);
        CHECK(is(s, "op/1", way < 2 ? "send this" : NULL) && is(s, "op/2", way == 1 ? "and this" : NULL) && is(s, "op-sent/1", way == 3 ? "it has failed" : NULL)
            && is(s, "outbox", way == 3 ? "it has failed" : "one letter") && is(s, "big", "") && !jmap_db_damaged(s));
        jmap_db_close(s);
        jmap_db_remove("anew-slow");
    }
}
// The file of a letter goes to a slow disk, and meanwhile the window deletes it, or asks for it: it counts as gone at once, and does not come back when it gets there. Written anew after that
// it stays, whichever is done first
typedef struct { const char *key, *text; atomic_bool ok, done; } Keeps;
static void *keeps(void *u) { Keeps *k = u; k->ok = jmap_kept_put(k->key, k->text, strlen(k->text)); k->done = true; return NULL; }
static void slow_files(void) {
    Db *s = jmap_db_memory("files-slow"); // opened by hand: from then on the box has been taken
    CHECK(jmap_db_unlock(s, "op", NULL));
    jmap_db_loaded(s);
    CHECK(jmap_kept_put("back/a", "older", 5) && jmap_kept_put("back/other", "paper", 5));
    for (int way = 0; way < 4; way++) { // nothing more; written anew at once; deleted twice, and written anew; not deleted, and written anew
        Keeps one = {.key = "back/a", .text = "paper"}, two = {.key = "back/a", .text = "newer"}, far = {.key = "back/b", .text = "b"};
        pthread_t t, u, v;
        hangs_out = true;
        pthread_create(&t, NULL, keeps, &one);
        CHECK(HAPPENS(waiting == 1));
        if (way < 3) QUICK(jmap_kept_del("back/a"); CHECK(!jmap_kept_has("back/a") && jmap_kept_has("back/other")));
        if (way == 2) QUICK(jmap_kept_del("back/a"));
        if (way) pthread_create(&u, NULL, keeps, &two);
        pthread_create(&v, NULL, keeps, &far); // another one does not wait for it
        CHECK(HAPPENS(waiting == 2));
        usleep(20000);
        CHECK(!one.done && !two.done && !jmap_kept_has("back/a") == (way < 3));
        hangs_out = false;
        pthread_join(t, NULL), pthread_join(v, NULL);
        if (way) pthread_join(u, NULL);
        Buf b = {0};
        CHECK(one.ok && far.ok && jmap_kept_has("back/b") && jmap_kept_get("back/a", &b) == (way > 0) && (!way || str_eq(b.p, "newer")));
        buf_free(&b);
        jmap_kept_del("back/b");
        CHECK(!jmap_kept_has("back/b"));
    }
    jmap_kept_del("back/a"), jmap_kept_del("back/other");
    jmap_db_close(s);
    jmap_db_remove("files-slow");
}
// ── The window does not wait even for a write (890) ─────────────
// The disk takes nothing for a while. The window puts, commits, deletes and reads, and what it reads is what it has put. Nothing of it is called kept. Then all of it gets there, in its order;
// killed before that, a beginning of it is there, and what belongs together as one
static void in_line(void) {
    Db *s = jmap_db_open("line");
    jmap_db_early(s, "op");
    jmap_db_loaded(s);
    jmap_db_hurry(true);
    put(s, "op/1", "one");
    CHECK(jmap_db_commit(s, false) && jmap_db_kept(s)); // a disk that is well: written when that returns
    CHECK(jmap_kept_put("back/a", "paper", 5) && jmap_kept_put("back/b", "paper", 5) && jmap_kept_put("back/c", "paper", 5));
    hangs_write = true;
    put(s, "op/2", "two");
    QUICK(CHECK(!jmap_db_commit(s, false) && !jmap_db_kept(s))); // waited for a moment, once
    const double t = now_s();
    for (int i = 0; i < 200; i++) { put(s, "outbox", i % 2 ? "odd" : "even"); jmap_db_commit(s, false); CHECK(is(s, "outbox", i % 2 ? "odd" : "even")); }
    jmap_db_together(s, true); put(s, "op/3", "three"); jmap_db_del(s, "op/1"); put(s, "outbox", "last"); jmap_db_together(s, false);
    CHECK(now_s() - t < 1 || (printf("    200 commits: %.1f s\n", now_s() - t), false));
    CHECK(is(s, "op/1", NULL) && is(s, "op/2", "two") && is(s, "op/3", "three") && is(s, "outbox", "last") && jmap_db_count(s) == 3);
    // Files: gone at once, and after what was written before; written anew they stay
    QUICK(jmap_kept_del("back/a"); jmap_kept_del("back/b"); jmap_kept_del("back/c"));
    CHECK(!jmap_kept_has("back/a") && !jmap_kept_has("back/b") && !jmap_kept_has("back/c"));
    // Somebody who wants to be certain waits for all that stands before him, and is not told so earlier. So does whoever brings it to the disk by the names of the files
    Sure a = {.s = s, .key = "op/worker"};
    Keeps k = {.key = "back/c", .text = "newer"};
    pthread_t w[3];
    pthread_create(&w[0], NULL, makes_sure, &a);
    pthread_create(&w[1], NULL, keeps, &k);
    atomic_bool sure = false;
    pthread_create(&w[2], NULL, all_to_disk, &sure);
    usleep(100000);
    CHECK(!a.done && !sure && !jmap_db_kept(s));
    // The disk is full for a while: nothing of it is forgotten or called kept
    no_room = true; hangs_write = false;
    for (int i = 0; i < 3; i++) pthread_join(w[i], NULL);
    CHECK(!a.ok && !sure && k.ok && !jmap_db_kept(s) && !jmap_db_settled(s) && is(s, "op/2", "two") && is(s, "op/worker", "1") && jmap_kept_has("back/c"));
    no_room = false;
    CHECK(HAPPENS(jmap_db_settled(s) && jmap_db_kept(s)) && jmap_db_commit(s, true) && mail_to_disk());
    CHECK(!jmap_kept_has("back/a") && jmap_kept_has("back/c") && file_gone_after >= 203);
    jmap_db_close(s);
    s = jmap_db_open("line");
    Buf all = {0};
    jmap_db_each(s, "", order_of, &all);
    CHECK((str_eq(all.p, "op/2 op/3 outbox op/worker ") && !jmap_db_damaged(s)) || (printf("    %s\n", all.p), false));
    buf_free(&all);
    jmap_db_loaded(s);
    CHECK(is(s, "outbox", "last") && is(s, "op/1", NULL));
    jmap_db_close(s);
    jmap_db_hurry(false);
    // Before the keyring is there it goes into the box, in the same way
    closed = true;
    jmap_key_forget();
    s = jmap_db_memory("line-early");
    jmap_db_early(s, "op");
    jmap_db_hurry(true);
    hangs_write = true;
    QUICK(put(s, "op/1", "early"); jmap_db_commit(s, false); jmap_db_together(s, true); put(s, "op/2", "both"); jmap_db_del(s, "op/1"); jmap_db_together(s, false));
    CHECK(!jmap_db_kept(s) && is(s, "op/2", "both"));
    hangs_write = false;
    CHECK(HAPPENS(jmap_db_kept(s)));
    jmap_db_hurry(false);
    const int brought = box_syncs;
    CHECK(jmap_db_commit(s, true) && box_syncs == brought + 1); // certain is certain here, too
    closed = false;
    CHECK(jmap_db_unlock(s, "op", NULL) && is(s, "op/2", "both") && is(s, "op/1", NULL));
    jmap_db_loaded(s);
    jmap_db_close(s);
}

static bool reads(const char *path, const char *what), line_left(mode_t *mode);
static void in_line_and_killed(void) {
    for (int round = 0; round < 12; round++) {
        const pid_t pid = fork();
        if (!pid) {
            Db *s = jmap_db_open("line-killed");
            jmap_db_early(s, "op");
            jmap_db_loaded(s);
            jmap_db_hurry(true);
            for (int i = 1; i <= 60; i++) {
                char v[20], k[20];
                snprintf(v, sizeof v, "%d-%d", round, i), snprintf(k, sizeof k, "op/%d", i);
                if (i == 10 + round * 3) hangs_write = true;
                if (i == 40) hangs_write = round % 2; // it goes on, and is killed in the middle of catching up
                jmap_db_together(s, true); put(s, k, v); put(s, "last", v); jmap_db_together(s, false);
            }
            kill(getpid(), SIGKILL);
        }
        int st;
        waitpid(pid, &st, 0);
        mail_files_begin(); // as main does
        Db *s = jmap_db_open("line-killed");
        jmap_db_loaded(s);
        Buf last = {0};
        int r = -1, n = 0;
        CHECK(jmap_db_get(s, "last", &last) && sscanf(last.p, "%d-%d", &r, &n) == 2 && !jmap_db_damaged(s));
        CHECK((r == round && n == 60) || (printf("    round %d: %s\n", round, last.p), false)); // what the disk did not take lay in memory, and outlived the program
        for (int i = 1; i <= 60; i++) { char k[20], v[20]; snprintf(k, sizeof k, "op/%d", i), snprintf(v, sizeof v, "%d-%d", round, i); Buf b = {0}; const bool got = jmap_db_get(s, k, &b); CHECK((got && str_eq(b.p, v)) == (i <= n)); buf_free(&b); }
        buf_free(&last);
        jmap_db_close(s);
    }
}
// Killed while the disk hung, and at the next start it is full: what lies in memory stays there, can be read, goes before what is new, and is thrown away only when it stands where it belongs.
// Also after a second kill. box: the keyring was closed
static void killed_and_full(void) {
    for (int box = 0; box < 2; box++) {
        const char *name = box ? "twice-box" : "twice";
        int st;
        for (int run = 0; run < 2; run++) {
            const pid_t pid = fork();
            if (!pid) {
                no_room = run;
                if (box) closed = true, jmap_key_forget();
                mail_files_begin();
                Db *s = box ? jmap_db_memory(name) : jmap_db_open(name);
                jmap_db_early(s, "op");
                if (!box) jmap_db_loaded(s);
                jmap_db_hurry(true);
                bool ok = true;
                if (run && !box) for (int i = 1; i <= 9; i++) { char k[20]; snprintf(k, sizeof k, "op/%d", i), ok &= is(s, k, "undo"); }
                if (run && box) { closed = false; ok = !jmap_db_unlock(s, "op", NULL) && !mail_to_disk(); }
                for (int i = 1; !run && i <= 9; i++) {
                    char k[20];
                    snprintf(k, sizeof k, "op/%d", i);
                    if (i == 5) hangs_write = true;
                    put(s, k, "undo"), jmap_db_commit(s, false);
                }
                if (run && !box) put(s, "op/10", "newer"), jmap_db_commit(s, false), ok &= !mail_to_disk() && is(s, "op/9", "undo");
                ok &= line_left(NULL);
                if (!ok) _exit(3);
                kill(getpid(), SIGKILL);
            }
            waitpid(pid, &st, 0);
            CHECK((WIFSIGNALED(st) && line_left(NULL)) || (printf("    box %d, run %d: %x, %d\n", box, run, st, line_left(NULL)), false));
        }
        mail_files_begin();
        Db *s = box ? jmap_db_memory(name) : jmap_db_open(name);
        jmap_db_early(s, "op");
        if (box) CHECK(jmap_db_unlock(s, "op", NULL));
        jmap_db_loaded(s);
        for (int i = 1; i <= 9; i++) { char k[20]; snprintf(k, sizeof k, "op/%d", i); CHECK(is(s, k, "undo") || (printf("    %d %s\n", box, k), false)); }
        CHECK((box || is(s, "op/10", "newer")) && !jmap_db_damaged(s) && jmap_db_commit(s, true) && mail_to_disk() && !line_left(NULL));
        jmap_db_close(s);
    }
}
// The disk is full, and the program is ended in peace. What was still waiting is there at the next start, as after a kill; and a store that is opened again in the same run has it too
static void ended_while_full(void) {
    for (int way = 0; way < 3; way++) { // given by the window; by a worker; by him, and opened once more
        const pid_t pid = fork();
        if (!pid) {
            Db *s = jmap_db_open("ended-full");
            jmap_db_early(s, "op"), jmap_db_loaded(s);
            jmap_db_hurry(!way);
            char k[20];
            snprintf(k, sizeof k, "op/%d", way);
            put(s, k, "there"), jmap_db_commit(s, true);
            no_room = true;
            put(s, k, "send this"), jmap_db_commit(s, false);
            put(s, "op/more", k), jmap_db_commit(s, false);
            if (jmap_db_kept(s)) _exit(3);
            jmap_db_close(s);
            if (way == 2) {
                s = jmap_db_open("ended-full");
                jmap_db_early(s, "op"), jmap_db_loaded(s);
                if (!is(s, k, "send this") || !is(s, "op/more", k)) _exit(4);
                jmap_db_close(s);
            }
            mail_files_end(.2);
            _exit(0);
        }
        int st;
        waitpid(pid, &st, 0);
        CHECK(WIFEXITED(st) && !WEXITSTATUS(st) && line_left(NULL));
        mail_files_begin();
        char k[20];
        snprintf(k, sizeof k, "op/%d", way);
        Db *s = jmap_db_open("ended-full");
        jmap_db_early(s, "op"), jmap_db_loaded(s);
        CHECK((is(s, k, "send this") && is(s, "op/more", k)) || (printf("    way %d\n", way), false));
        CHECK(jmap_db_commit(s, true) && mail_to_disk() && !line_left(NULL));
        jmap_db_close(s);
    }
    jmap_db_remove("ended-full");
}
// More than may stand in line, each of it something else, and then the program is ended in peace: there is no later any more, and all of it is there at the next start
static void ended_with_much(void) {
    enum { MANY = 40, EACH = 1 << 20 };
    char k[20];
    const pid_t pid = fork();
    if (!pid) {
        char *v = xmalloc(EACH);
        Db *s = jmap_db_open("ended-much");
        jmap_db_early(s, "op"), jmap_db_loaded(s);
        no_room = true;
        for (int i = 0; i < MANY; i++) snprintf(k, sizeof k, "op/%d", i), memset(v, 'a' + i % 26, EACH), jmap_db_put(s, k, v, EACH), jmap_db_commit(s, false);
        if (jmap_db_kept(s)) _exit(3);
        jmap_db_close(s), mail_files_end(.2);
        _exit(0);
    }
    int st;
    waitpid(pid, &st, 0);
    CHECK(WIFEXITED(st) && !WEXITSTATUS(st));
    mail_files_begin();
    Db *s = jmap_db_open("ended-much");
    jmap_db_early(s, "op"), jmap_db_loaded(s);
    CHECK(jmap_db_count(s) == MANY || (printf("    %d of %d\n", jmap_db_count(s), MANY), false));
    jmap_db_close(s), jmap_db_remove("ended-much");
}
// The disk is full, and for a moment the memory for files is, too: it takes a piece of one frame, or nothing of it, and the next one again. Ended in peace or killed, nothing is lost: the one that had
// no room comes there first. And what the last run left does not come over what the next one writes
static void line_in_part(void) {
    for (int way = 0; way < 3; way++) {
        const pid_t pid = fork();
        if (!pid) {
            Db *s = jmap_db_open("in-part");
            jmap_db_early(s, "op"), jmap_db_loaded(s);
            put(s, "op/0", "there"), jmap_db_commit(s, true);
            no_room = true;
            put(s, "op/1", "one"), jmap_db_commit(s, false), jmap_db_hurry(true);
            jmap_db_commit(s, false);
            line_takes = way == 2 ? 0 : 50, put(s, "op/2", "two"), jmap_db_commit(s, false);
            line_takes = -1, put(s, "op/3", "three"), jmap_db_commit(s, false);
            if (way) kill(getpid(), SIGKILL);
            jmap_db_hurry(false), jmap_db_close(s), mail_files_end(.2);
            _exit(0);
        }
        int st;
        waitpid(pid, &st, 0);
        CHECK(way ? WIFSIGNALED(st) : WIFEXITED(st) && !WEXITSTATUS(st));
        no_room = way;
        mail_files_begin();
        Db *s = jmap_db_open("in-part");
        jmap_db_early(s, "op"), jmap_db_loaded(s);
        no_room = false;
        CHECK((is(s, "op/0", "there") && is(s, "op/1", "one") && is(s, "op/2", "two") && is(s, "op/3", "three")) || (printf("    way %d\n", way), false));
        const char *const more = "of the second run, and as long as that which was there, and somewhat longer than that, so that it lies over both of them";
        put(s, "op/4", more), CHECK(jmap_db_commit(s, true));
        for (int again = 0; again < 2; again++) {
            jmap_db_close(s);
            s = jmap_db_open("in-part");
            jmap_db_early(s, "op"), jmap_db_loaded(s);
            CHECK((is(s, "op/4", more) && is(s, "op/1", "one") && !jmap_db_damaged(s)) || (printf("    way %d, %d\n", way, again), false));
        }
        CHECK(jmap_db_commit(s, true) && !line_left(NULL));
        jmap_db_close(s), jmap_db_remove("in-part");
    }
}
// ── What the disk says about the box, and what the next run knows ──
static Db *shut_store(const char *name) { closed = true, jmap_key_forget(); Db *s = jmap_db_memory(name); jmap_db_early(s, "op"); return s; }
static Db *opened_store(Db *s) { closed = false; for (int i = 0; i < 3 && !jmap_db_unlock(s, "op", NULL); i++) {} jmap_db_loaded(s); return s; }
static void box_gone(const char *name) { char p[300]; snprintf(p, sizeof p, "%s/early.box", dir_data()); unlink(p); jmap_db_remove(name); }
static ino_t box_ino(void) { char p[300]; struct stat st; snprintf(p, sizeof p, "%s/early.box", dir_data()); return stat(p, &st) ? 0 : st.st_ino; }
static bool dies(pid_t pid) { int st; waitpid(pid, &st, 0); if (!WIFSIGNALED(st) || WTERMSIG(st) != SIGKILL) printf("    ended with %x\n", st); return WIFSIGNALED(st) && WTERMSIG(st) == SIGKILL; }
// An order has no room in the file in memory, and that it was taken back has. Then there is room: the order does not come after that, or it would be there again after a kill
static void taken_back_in_order(void) {
    const pid_t pid = fork();
    if (!pid) {
        static char much[5000];
        memset(much, 'x', sizeof much - 1);
        Db *s = shut_store("back");
        jmap_db_hurry(true), hangs_write = true;
        put(s, "op/0", "first"), jmap_db_commit(s, false);
        line_most = 2000, put(s, "op/x", much), jmap_db_del(s, "op/x"), line_most = 0;
        put(s, "op/y", "last"), jmap_db_commit(s, false);
        kill(getpid(), SIGKILL);
    }
    CHECK(dies(pid));
    mail_files_begin();
    Db *s = opened_store(shut_store("back"));
    CHECK(is(s, "op/0", "first") && !jmap_db_has(s, "op/x") && is(s, "op/y", "last"));
    jmap_db_close(s), box_gone("back");
}
// The disk does not give the box, or the file in memory, just now: nothing in them is lost by that, nor done twice
static void not_read_now(void) {
    jmap_db_close(jmap_db_open("unread-box")); // there is a key
    for (int way = 0; way < 4; way++) {
        pid_t pid = fork();
        if (!pid) {
            Db *s = shut_store("unread-box");
            put(s, "op/1", "one"), put(s, "op/2", "two"), jmap_db_commit(s, true);
            if (way > 1) {
                jmap_db_hurry(true);
                hangs_write = true; put(s, "op/3", "older"), jmap_db_commit(s, false); // it has its copy
                hangs_write = false; jmap_db_hurry(false), jmap_late_through(), jmap_db_hurry(true);
                hangs_write = true; put(s, "op/3", "three"), jmap_db_commit(s, false);
                if (way == 2) { hangs_write = false; jmap_db_hurry(false), jmap_late_through(); }
            }
            kill(getpid(), SIGKILL);
        }
        CHECK(dies(pid));
        pid = fork();
        if (!pid) {
            if (way == 1) fail_after = 0;
            not_read = way == 2 ? "/early.box" : way == 3 ? ".line" : NULL;
            mail_files_begin();
            not_read = NULL;
            Db *s = shut_store("unread-box");
            if (!way) fail_after = 0; // the first time that anybody looks at it
            put(s, "op/4", "four"), jmap_db_settled(s), jmap_db_commit(s, true);
            kill(getpid(), SIGKILL);
        }
        CHECK(dies(pid));
        mail_files_begin();
        Db *s = opened_store(shut_store("unread-box"));
        CHECK((is(s, "op/1", "one") && is(s, "op/2", "two") && is(s, "op/4", "four") && (way < 2 || way == 3 || is(s, "op/3", "three"))) || (printf("    way %d\n", way), false));
        if (way == 3) { // what could not be read was not thrown away
            char c[300];
            snprintf(c, sizeof c, "ls \"$XDG_RUNTIME_DIR\"/fosta-open/ | grep -q unreadable && rm \"$XDG_RUNTIME_DIR\"/fosta-open/*unreadable*");
            CHECK(!system(c));
        }
        jmap_db_close(s), box_gone("unread-box");
    }
}
// An order is in the box, and that it was taken back the full disk did not take. Then there is room, and the keyring opens. Killed when the box has just gone, the order does not stand there alone
static void taken_back_on_full_disk(void) {
    const pid_t pid = fork();
    if (!pid) {
        Db *s = shut_store("taken-back");
        put(s, "op/1", "send this"), put(s, "op/2", "and this");
        if (!jmap_db_commit(s, true)) _exit(1);
        no_room = true; jmap_db_del(s, "op/1"), jmap_db_commit(s, false);
        if (jmap_db_kept(s)) _exit(2);
        no_room = false; dies_unboxed = true;
        opened_store(s), _exit(3);
    }
    CHECK(dies(pid));
    mail_files_begin();
    Db *s = opened_store(shut_store("taken-back"));
    CHECK(!jmap_db_has(s, "op/1") && is(s, "op/2", "and this"));
    jmap_db_close(s), box_gone("taken-back");
}
// The box was taken, and stays for a file that the disk did not take. How far it was taken cannot be read just now: then nothing is, and what was carried out since does not come back
static void mark_not_read(void) {
    char out[300], aside[320];
    snprintf(out, sizeof out, "%s/out", dir_data()), snprintf(aside, sizeof aside, "%s.aside", out);
    Db *s = shut_store("mark");
    put(s, "op/1", "do this");
    CHECK(jmap_kept_put("of the mark", "content", 7) && jmap_db_commit(s, true));
    CHECK((!rename(out, aside) || errno == ENOENT) && write_file(out, "", 0, 0600)); // no file can be put there
    s = opened_store(s);
    CHECK(is(s, "op/1", "do this") && box_ino());
    jmap_db_del(s, "op/1"), jmap_db_close(s);
    s = shut_store("mark"), closed = false;
    fail_after = 0;
    CHECK(!jmap_db_unlock(s, "op", NULL) && jmap_db_in_memory(s));
    fail_after = -1;
    CHECK(!unlink(out) && (!rename(aside, out) || errno == ENOENT));
    opened_store(s);
    CHECK(!jmap_db_in_memory(s) && !jmap_db_has(s, "op/1") && jmap_kept_has("of the mark"));
    jmap_kept_del("of the mark"), jmap_db_close(s), box_gone("mark");
}
// Killed when half of an entry is in the box: all of it is in memory still, and comes there
static void half_in_the_box(void) {
    const pid_t pid = fork();
    if (!pid) {
        Db *s = shut_store("half");
        put(s, "op/1", "one"), jmap_db_commit(s, true);
        jmap_db_hurry(true), hangs_write = true;
        put(s, "op/2", "two"), jmap_db_commit(s, false);
        dies_writing = true; hangs_write = false;
        sleep(20), _exit(1);
    }
    CHECK(dies(pid));
    mail_files_begin();
    Db *s = opened_store(shut_store("half"));
    CHECK(is(s, "op/1", "one") && is(s, "op/2", "two"));
    jmap_db_close(s), box_gone("half");
}
// How large the file in memory is nobody says for a moment: what stands there stays
static void not_known_now(void) {
    const pid_t pid = fork();
    if (!pid) {
        Db *s = shut_store("unknown");
        jmap_db_hurry(true), hangs_write = true;
        put(s, "op/1", "one"), jmap_db_commit(s, false);
        not_known = ".line", put(s, "op/2", "two"), not_known = NULL;
        kill(getpid(), SIGKILL);
    }
    CHECK(dies(pid));
    mail_files_begin();
    Db *s = opened_store(shut_store("unknown"));
    CHECK(is(s, "op/1", "one"));
    jmap_db_close(s), box_gone("unknown");
}
// The disk fails with the box: asked again it says yes, whatever it has. So the box is written anew before anybody is told that it is certain. And a new one has its name in the folder by then
static void box_certain(void) {
    for (int way = 0; way < 4; way++) { // mail_to_disk asks, or the commit; the next run does
        const pid_t pid = fork();
        if (!pid) {
            Db *s = shut_store("sure-box");
            const int before = data_syncs;
            put(s, "op/1", "one");
            if (!jmap_db_commit(s, true) || data_syncs == before) printf("    the folder was not asked for\n"), fflush(stdout), _exit(1);
            put(s, "op/2", "two");
            const ino_t was = box_ino();
            box_fails = 2; // with the new one as well
            if (way % 2 ? jmap_db_commit(s, true) : mail_to_disk()) _exit(2);
            box_fails = 0;
            if (way > 1) kill(getpid(), SIGKILL);
            if (!(way % 2 ? jmap_db_commit(s, true) : mail_to_disk()) || box_ino() == was) _exit(3);
            kill(getpid(), SIGKILL);
        }
        CHECK(dies(pid) || (printf("    way %d\n", way), false));
        if (way < 2) { box_gone("sure-box"); continue; }
        mail_files_begin();
        Db *s = shut_store("sure-box");
        const ino_t was = box_ino();
        put(s, "op/3", "three");
        CHECK((way % 2 ? jmap_db_commit(s, true) : mail_to_disk()) && box_ino() != was);
        opened_store(s);
        CHECK(is(s, "op/1", "one") && is(s, "op/2", "two") && is(s, "op/3", "three"));
        jmap_db_close(s), box_gone("sure-box");
    }
}
// The disk could not say that it has a store, and the program is killed. The next one asks the same kernel, which has forgotten it: the store is written once more before it is called certain
static void unsure_next_run(void) {
    for (int way = 0; way < 2; way++) { // it hears the answer; it is killed before that
        const pid_t pid = fork();
        if (!pid) {
            Db *s = jmap_db_open("next-run");
            put(s, "op/1", "one"), no_sync = true; dies_syncing = way;
            if (jmap_db_commit(s, true)) _exit(1);
            kill(getpid(), SIGKILL);
        }
        CHECK(dies(pid));
        for (int again = 0; again < 2; again++) {
            Db *s = jmap_db_open("next-run");
            const int wrote = store_writes;
            CHECK(is(s, "op/1", "one") && jmap_db_commit(s, true) && (store_writes > wrote) == !again);
            jmap_db_loaded(s), jmap_db_close(s);
        }
        jmap_db_remove("next-run");
    }
}
// An order is in the box for certain. Two runs take it, and the disk can say of neither that it has the store: so the box stays. Then the power goes, and of the store only what the second run wrote is there
static void taken_twice(void) {
    char path[300];
    snprintf(path, sizeof path, "%s/data/fosta/twice-taken.log", dir);
    jmap_db_close(jmap_db_open("twice-taken"));
    for (int run = 0; run < 3; run++) {
        const pid_t pid = fork();
        if (!pid) {
            Db *s = shut_store("twice-taken");
            if (!run) { put(s, "op/1", "certain"); if (!jmap_db_commit(s, true)) _exit(1); }
            else { no_sync = true; opened_store(s); if (!is(s, "op/1", "certain")) _exit(2); }
            kill(getpid(), SIGKILL);
        }
        CHECK(dies(pid));
    }
    CHECK(!system("rm -rf \"$XDG_RUNTIME_DIR/fosta-open\""));
    Buf b = {0};
    CHECK(read_file(path, &b) && b.n > 100);
    b.p[32 + 40] ^= 1; // the first frame
    CHECK(write_file(path, b.p, b.n, 0600));
    buf_free(&b);
    Db *s = opened_store(shut_store("twice-taken"));
    CHECK(is(s, "op/1", "certain"));
    jmap_db_close(s), box_gone("twice-taken");
}
// The store fails once while the box is taken: it is written anew with the lock of the box held. Whoever does what stands in line takes that one as well (lock_order.h sees it)
static void taken_by_a_bad_disk(void) {
    const pid_t pid = fork();
    if (!pid) {
        Db *s = shut_store("bad-disk");
        put(s, "op/1", "one"), jmap_db_commit(s, true);
        jmap_db_hurry(true), jmap_kept_del("nothing"), jmap_db_hurry(false), jmap_late_through();
        closed = false, data_fails = 1;
        for (int i = 0; i < 3 && !jmap_db_unlock(s, "op", NULL); i++) {}
        if (!is(s, "op/1", "one")) _exit(1);
        kill(getpid(), SIGKILL);
    }
    CHECK(dies(pid));
    closed = true, jmap_key_forget(), closed = false;
    box_gone("bad-disk");
}
// What belongs together is more than one frame takes. The power goes when the first of them is on the disk: then it is as if nothing of it had been
static void together_in_several(void) {
    enum { EACH = 12 << 20, MANY = 7 };
    char path[300], k[20], *v = xmalloc(EACH);
    memset(v, 'x', EACH);
    snprintf(path, sizeof path, "%s/data/fosta/several.log", dir);
    for (int way = 0; way < 4; way++) { // all of it there; the last frame missing; half of that one there; and the first one is not whole, but the last
        Db *s = jmap_db_open("several");
        jmap_db_loaded(s);
        put(s, "before", "that"), jmap_db_commit(s, true);
        jmap_db_together(s, true);
        for (int i = 0; i < MANY; i++) snprintf(k, sizeof k, "op/%d", i), jmap_db_put(s, k, v, EACH);
        jmap_db_together(s, false);
        CHECK(jmap_db_commit(s, true) && jmap_db_count(s) == MANY + 1);
        jmap_db_close(s);
        struct stat st;
        CHECK(!stat(path, &st));
        int fd = open(path, O_RDWR);
        i64 at = 32, last = 0, first = 0;
        for (u32 n; pread(fd, &n, 4, at + 4) == 4 && n; at += 28 + n + 16) first = first || n < 200 ? first : at, last = at;
        CHECK(last > first && first && (!way || (way == 3 ? pwrite(fd, "1234", 4, first + 5000) == 4 : !ftruncate(fd, way == 1 ? last : (last + at) / 2))));
        close(fd);
        for (int again = 0; again < 2; again++) {
            s = jmap_db_open("several");
            CHECK((is(s, "before", "that") && jmap_db_count(s) == (way ? 1 : MANY + 1) + again && !jmap_db_damaged(s)) || (printf("    way %d: %d\n", way, jmap_db_count(s)), false));
            jmap_db_loaded(s);
            put(s, "after", "it"), CHECK(jmap_db_commit(s, true));
            jmap_db_close(s);
        }
        jmap_db_remove("several");
    }
    free(v);
}
// Little that is still wanted, then a frame as large as one may be, and much that is not wanted any more: written anew the two do not become one that nobody reads
static void anew_and_large(void) {
    enum { EACH = 16750000, FEW = 200000 };
    char *v = xmalloc(EACH), k[20];
    memset(v, 'x', EACH);
    Db *s = jmap_db_open("anew-large");
    jmap_db_loaded(s);
    jmap_db_put(s, "few", v, FEW), CHECK(jmap_db_commit(s, false));
    for (int i = 0; i < 12; i++) {
        if (i % 4 == 0) jmap_db_together(s, true);
        snprintf(k, sizeof k, "k%d", i % 4), jmap_db_put(s, k, v, EACH);
        if (i % 4 == 3) jmap_db_together(s, false);
    }
    CHECK(jmap_db_commit(s, false));
    named_file = 0; // not by comparing: the file that is deleted may give its number to the next one
    jmap_db_tidy(s);
    CHECK(named_file && jmap_db_count(s) == 5);
    jmap_db_close(s);
    s = jmap_db_open("anew-large");
    CHECK(jmap_db_count(s) == 5 && !jmap_db_damaged(s));
    jmap_db_loaded(s), jmap_db_close(s), jmap_db_remove("anew-large");
    free(v);
}
// No thread is to be had: the window does not wait for the disk in its place, and what it gave is written as soon as there is one
static bool no_threads;
int pthread_create(pthread_t *t, const pthread_attr_t *attr, void *(*fn)(void *), void *arg) {
    static int (*real)(pthread_t *, const pthread_attr_t *, void *(*)(void *), void *);
    if (!real) real = (typeof(real))dlsym(RTLD_NEXT, "pthread_create");
    return no_threads ? EAGAIN : real(t, attr, fn, arg);
}
static pthread_t ran_by;
static void aside_ran(void *user) { ran_by = pthread_self(); *(bool *)user = true; }
static void without_threads(void) {
    char a[1100];
    snprintf(a, sizeof a, "%s/without", dir_data());
    Db *s = jmap_db_open("line-threads");
    jmap_db_early(s, "op");
    jmap_db_loaded(s);
    jmap_db_hurry(true);
    bool ran = false;
    no_threads = true;
    slow_write = true;
    hangs_write = true;
    alarm(60); // the old way it would stand here for ever
    QUICK(put(s, "op/1", "one"); jmap_db_commit(s, false); file_later(a, "one", 3, 0600, NULL, NULL); loop_aside(aside_ran, NULL, &ran));
    CHECK(!ran && is(s, "op/1", "one") && !jmap_db_kept(s));
    hangs_write = slow_write = no_threads = false;
    for (double end = now_s() + 20; now_s() < end && !(ran && reads(a, "one") && jmap_db_kept(s)); ) loop_step(.02);
    alarm(0);
    CHECK(ran && !pthread_equal(ran_by, pthread_self()) && reads(a, "one") && jmap_db_kept(s));
    jmap_db_hurry(false);
    jmap_db_close(s);
}
// The list of the accounts waits until the folder of their passwords is certain: also where an earlier run saved those, and was killed right then. Any other file does not
static void passwords_first(void) {
    char list[1100], other[1100], secrets[1100];
    snprintf(list, sizeof list, "%s/accounts.json", dir_data()), snprintf(other, sizeof other, "%s/other", dir_data()), snprintf(secrets, sizeof secrets, "%s/secrets", dir_data());
    make_dirs(secrets);
    mail_files_begin();
    CHECK(!file_sure(list, "before", 6, 0600));
    secrets_fail = true;
    file_later(list, "after", 5, 0600 | FILE_KEEP, NULL, NULL), file_later(other, "x", 1, 0600, NULL, NULL), mail_files_end(5);
    CHECK(reads(list, "before") && reads(other, "x"));
    Buf b = {0};
    CHECK(late_read(list, &b) && str_eq(b.p, "after") && line_left(NULL)); // it is known all the same, and outlives the program
    buf_free(&b);
    secrets_fail = false;
    const int was = secrets_synced;
    file_later(list, "after", 5, 0600 | FILE_KEEP, NULL, NULL), mail_files_end(5);
    CHECK(reads(list, "after") && secrets_synced == was + 1 && !line_left(NULL));
    CHECK(!rmdir(secrets)); // where the keyring has all of them there is no such folder: the list is written all the same
    file_later(list, "alone", 5, 0600 | FILE_KEEP, NULL, NULL), mail_files_end(60);
    CHECK(reads(list, "alone") && !line_left(NULL));
    unlink(list);
}
// The window's small files (1189): in the same line, read from there, told when they are certain, and there after a kill. What somebody else has written since stays
static bool reads(const char *path, const char *what) { Buf b = {0}; const bool ok = read_file(path, &b); const bool same = ok ? what && str_eq(b.p ? b.p : "", what) : !what; buf_free(&b); return same; }
static int said_why = -1;
static void small_done(void *user, int why) { said_why = why; (void)user; }
static bool line_left(mode_t *mode) { // the file in memory
    char p[1200];
    struct stat st;
    snprintf(p, sizeof p, "%s/fosta-open/%016llx.line", getenv("XDG_RUNTIME_DIR"), (unsigned long long)hash_str(dir_data()));
    const bool there = !stat(p, &st);
    if (mode) *mode = st.st_mode & 0777;
    return there;
}
// What goes first (that Encrypt is on, that a file was taken out) goes before what waits, and in the order in which it was given: a later one does not hold up the one before it
static char came[10];
static void came_done(void *user, int why) { const size_t n = strlen(came); if (!why && n + 1 < sizeof came) came[n] = (char)(intptr_t)user, came[n + 1] = 0; }
static void first_in_order(void) {
    const char *const ALL = "hn123";
    no_threads = true;
    for (const char *w = ALL; *w; w++) {
        char at[1100];
        snprintf(at, sizeof at, "%s/first-%c", dir_data(), *w);
        file_later(at, "x", 1, 0600 | (*w < 'a' ? FILE_KEEP | FILE_FIRST : 0), came_done, (void *)(intptr_t)*w);
    }
    no_threads = false;
    for (double end = now_s() + 20; now_s() < end && strlen(came) < strlen(ALL);) loop_step(.02);
    CHECK(str_eq(came, "h123n") || (printf("    %s\n", came), false));
    // Encrypt is off, and the word that it was on is to go; then it is switched on once more, and that word goes before what waits. It stays: the older order must not come after it
    char head[1100], word[1100];
    snprintf(head, sizeof head, "%s/first-h", dir_data()), snprintf(word, sizeof word, "%s/first-word", dir_data());
    no_threads = true;
    file_later(head, "x", 1, 0600, NULL, NULL), file_later(word, NULL, 0, 0, NULL, NULL), file_later(word, "", 0, 0600 | FILE_KEEP | FILE_FIRST, NULL, NULL);
    Buf b = {0};
    CHECK(late_read(word, &b));
    buf_free(&b);
    no_threads = false;
    mail_files_end(60);
    CHECK(!access(word, F_OK));
}
static void small_files(void) {
    char a[1100], b[1100], no[1100];
    snprintf(a, sizeof a, "%s/small-a", dir_config()), snprintf(b, sizeof b, "%s/small-b", dir_data());
    snprintf(no, sizeof no, "%s/small-b/below-a-file", dir_data());
    mail_files_begin();
    file_later(a, "one", 3, 0600, small_done, NULL);
    for (int i = 0; i < 500 && said_why < 0; i++) loop_step(.01);
    CHECK(!said_why && reads(a, "one"));
    file_later(b, "two", 3, 0600, NULL, NULL), mail_files_end(60); // it is over at once; the rest is for a busy computer
    CHECK(reads(b, "two") && !line_left(NULL));
    char demo[1100]; // somebody looks around while it is on its way: our folders are the demo's by the time it is there, and it goes from where it was all the same
    snprintf(demo, sizeof demo, "%s/small-demo", dir_data());
    no_threads = true, file_later(b, "two", 3, 0600, NULL, NULL), no_threads = false;
    CHECK(line_left(NULL));
    dirs_apart(demo), mail_files_end(60), dirs_apart(NULL);
    CHECK(reads(b, "two") && !line_left(NULL));
    said_why = -1;
    file_later(no, "x", 1, 0600, small_done, NULL); // it cannot be written, and holds up nobody
    file_later(a, "three", 5, 0600, NULL, NULL), mail_files_end(60);
    for (int i = 0; i < 500 && said_why < 0; i++) loop_step(.01);
    CHECK(said_why > 0 && reads(a, "three"));
    for (int way = 0; way < 3; way++) { // killed while the disk hangs; the same, and somebody has written one of them since; ended in peace
        CHECK(!file_sure(a, "old", 3, 0600) && !file_sure(b, "old", 3, 0600));
        const pid_t pid = fork();
        if (!pid) {
            Db *s = jmap_db_open("small-killed");
            jmap_db_early(s, "op");
            jmap_db_loaded(s);
            jmap_db_hurry(true);
            hangs_write = true;
            put(s, "op/1", "before");
            jmap_db_commit(s, false);
            file_later(a, "new", 3, 0600, small_done, NULL), file_later(a, "newer", 5, 0600, small_done, NULL), file_later(b, NULL, 0, 0, NULL, NULL);
            Buf t = {0};
            mode_t mode = 0;
            const bool ok = late_read(a, &t) && str_eq(t.p, "newer") && !late_read(b, &t) && errno == ENOENT && reads(a, "old") && reads(b, "old") && said_why && line_left(&mode) && mode == 0600;
            if (way == 2) mail_files_end(.2);
            if (!ok) _exit(3);
            kill(getpid(), SIGKILL);
        }
        int st;
        waitpid(pid, &st, 0);
        CHECK(WIFSIGNALED(st) && reads(a, "old") && reads(b, "old") && line_left(NULL));
        if (way == 1) usleep(20000), CHECK(!file_sure(a, "by hand", 7, 0600));
        small_as = 0;
        mail_files_begin();
        CHECK(small_as == (way != 1)); // not the older one first: the newer one may have been certain, and the power may go between the two
        CHECK(reads(a, way == 1 ? "by hand" : "newer") && reads(b, NULL) && !line_left(NULL));
        Db *s = jmap_db_open("small-killed");
        jmap_db_loaded(s);
        CHECK(jmap_db_has(s, "op/1"));
        jmap_db_close(s);
    }
    // What was left cannot be written at the next start either, for that place is full: it stays in memory, is read from there, and is written as soon as there is room
    char full[1200], dir_[1100];
    snprintf(dir_, sizeof dir_, "%s/small-full", dir_data()), snprintf(full, sizeof full, "%s/file", dir_);
    const pid_t pid = fork();
    if (!pid) {
        Db *s = jmap_db_open("small-killed");
        jmap_db_early(s, "op"), jmap_db_loaded(s), jmap_db_hurry(true);
        hangs_write = true;
        put(s, "op/2", "before"), jmap_db_commit(s, false);
        file_later(full, "kept", 4, 0600, NULL, NULL);
        kill(getpid(), SIGKILL);
    }
    int st;
    waitpid(pid, &st, 0);
    CHECK(write_file(dir_, "", 0, 0600)); // no folder can be there: as good as no room
    mail_files_begin();
    Buf t = {0};
    CHECK(late_read(full, &t) && str_eq(t.p, "kept") && line_left(NULL));
    buf_free(&t);
    unlink(dir_);
    Db *s = jmap_db_open("small-killed");
    jmap_db_loaded(s);
    for (int i = 0; i < 200 && !reads(full, "kept"); i++) usleep(100000), jmap_db_settled(s);
    CHECK(reads(full, "kept") && !line_left(NULL));
    jmap_db_close(s);
    // The list of accounts: who waits for the answer hears that there is no room, and it is kept in memory all the same, also for the program after a kill
    unlink(full), rmdir(dir_);
    CHECK(write_file(dir_, "", 0, 0600));
    const pid_t told = fork();
    if (!told) {
        mail_files_begin();
        said_why = -1, dies_without = true; // at no moment is it nowhere
        file_later(full, "told", 4, 0600 | FILE_KEEP, small_done, NULL);
        for (int i = 0; i < 500 && said_why < 0; i++) loop_step(.01);
        Buf now = {0};
        if (said_why <= 0 || !late_read(full, &now) || !str_eq(now.p, "told")) _exit(3);
        kill(getpid(), SIGKILL);
    }
    waitpid(told, &st, 0);
    CHECK(WIFSIGNALED(st) && line_left(NULL));
    unlink(dir_);
    mail_files_begin();
    CHECK(reads(full, "told") && !line_left(NULL));
    // Two lists, one after the other. The disk has no room for the first and takes the second: the first is tried again later, and never takes the place of the second
    said_why = -1, no_room_for = "list A";
    Db *l = jmap_db_open("small-killed");
    jmap_db_early(l, "op"), jmap_db_loaded(l);
    const bool had = jmap_db_hurry(true);
    hangs_first = true;
    put(l, "op/before", "x"), jmap_db_commit(l, false);
    file_later(full, "list A", 6, 0600 | FILE_KEEP, small_done, NULL), file_later(full, "list B", 6, 0600 | FILE_KEEP, NULL, NULL);
    hangs_first = false;
    for (int i = 0; i < 500 && said_why < 0; i++) loop_step(.01);
    mail_files_end(5);
    no_room_for = NULL;
    CHECK(said_why == ENOSPC && reads(full, "list B"));
    jmap_db_hurry(had);
    for (int i = 0; i < 115; i++) usleep(100000), jmap_db_settled(l); // it is tried again after ten seconds
    CHECK(reads(full, "list B"));
    jmap_db_close(l);
    // A new passphrase: who chose it heard that it is not set. Then the disk hangs at the next thing, and the program is killed: the next start does not set it all the same
    unlink(full), rmdir(dir_);
    CHECK(write_file(dir_, "", 0, 0600));
    const pid_t not_set = fork();
    if (!not_set) {
        mail_files_begin();
        Db *t_ = jmap_db_open("small-killed");
        jmap_db_early(t_, "op"), jmap_db_loaded(t_), jmap_db_hurry(true);
        said_why = -1, hangs_first = true;
        put(t_, "op/3", "before it"), jmap_db_commit(t_, false);
        file_later(full, "not set", 7, 0600, small_done, NULL);
        put(t_, "op/4", "behind it"), jmap_db_commit(t_, false);
        hangs_write = true;
        hangs_first = false;
        for (int i = 0; i < 500 && said_why < 0; i++) loop_step(.01);
        if (said_why <= 0 || !line_left(NULL)) _exit(3);
        kill(getpid(), SIGKILL);
    }
    waitpid(not_set, &st, 0);
    CHECK(WIFSIGNALED(st) && line_left(NULL));
    unlink(dir_);
    mail_files_begin();
    CHECK(reads(full, NULL) && !line_left(NULL));
    unlink(a);
}
// Somebody comes in between every time: when so much has come together, he waits, or it would never be done
static void anew_at_last(void) {
    static const char big[3 << 20];
    Db *s = jmap_db_open("at-last");
    jmap_db_loaded(s);
    put(s, "op/1", "one");
    pthread_t t, w;
    for (int way = 0; way < 2; way++) { // not enough yet, and enough
        for (int i = 0; i < (way ? 22 : 3); i++) jmap_db_put(s, "big", big, sizeof big), CHECK(jmap_db_commit(s, false));
        put(s, "big", ""); CHECK(jmap_db_commit(s, false));
        Sure a = {.s = s, .key = way ? "op/3" : "op/2"};
        renamed = 0;
        hangs_anew = true;
        pthread_create(&t, NULL, tidies, s);
        CHECK(HAPPENS(waiting == 1));
        pthread_create(&w, NULL, writes_it, &a);
        if (way) usleep(50000), CHECK(!a.done); else CHECK(HAPPENS(a.done));
        hangs_anew = false;
        pthread_join(t, NULL), pthread_join(w, NULL);
        CHECK(!renamed == !way && is(s, "op/1", "one") && is(s, "op/2", "1") && is(s, "op/3", way ? "1" : NULL) && is(s, "big", ""));
    }
    jmap_db_close(s);
    s = jmap_db_open("at-last");
    CHECK(is(s, "op/1", "one") && is(s, "op/2", "1") && is(s, "op/3", "1") && is(s, "big", "") && !jmap_db_damaged(s));
    jmap_db_loaded(s);
    jmap_db_close(s);
}
// The file is written anew again and again while others go on putting, taking away and reading: nothing gets lost, and nothing old comes back
static atomic_bool calm;
static void *works(void *arg) {
    Db *s = arg;
    char v[3000];
    memset(v, 'w', sizeof v);
    for (int i = 0; !atomic_load(&enough); i++) {
        char k[20];
        snprintf(k, sizeof k, "w%d", i % 50), snprintf(v, 20, "%d", i);
        jmap_db_put(s, k, v, sizeof v);
        if (i % 7 == 0) jmap_db_commit(s, i % 70 == 0);
        if (i % 11 == 0) { jmap_db_del(s, k); CHECK(!jmap_db_has(s, k)); }
        if (calm) for (jmap_db_commit(s, false); calm;) usleep(1000);
    }
    return NULL;
}
static void *tidies_always(void *s) { while (!atomic_load(&enough)) jmap_db_tidy(s), usleep(500); return NULL; }
static void anew_among_others(void) {
    Db *s = jmap_db_open("anew");
    jmap_db_early(s, "op");
    jmap_db_loaded(s);
    pthread_t t[2];
    atomic_store(&enough, false);
    pthread_create(&t[0], NULL, works, s), pthread_create(&t[1], NULL, tidies_always, s);
    char v[3000], now[100][24] = {{0}};
    memset(v, 'x', sizeof v);
    int times = 0;
    for (int i = 0; i < 20000; i++) {
        char k[20];
        const int at = i * 7 % 100, look = i * 31 % 100;
        snprintf(k, sizeof k, "op/%d", at);
        if (i % 13 == 0) jmap_db_del(s, k), now[at][0] = 0;
        else snprintf(now[at], 24, "%d", i), snprintf(v, 24, "%d", i), jmap_db_put(s, k, v, sizeof v);
        if (i % 3 == 0) jmap_db_commit(s, false);
        snprintf(k, sizeof k, "op/%d", look);
        CHECK(is(s, k, now[look][0] ? now[look] : NULL));
        if (i % 2000 == 1999) { calm = true; jmap_db_commit(s, false); for (int ms = 0; ms < 500 && !renamed; ms++) usleep(1000); calm = false; }
        if (renamed) times++, renamed = 0;
    }
    atomic_store(&enough, true);
    pthread_join(t[0], NULL), pthread_join(t[1], NULL);
    jmap_db_commit(s, false);
    jmap_db_tidy(s);
    CHECK(times > 4 || (printf("    written anew %d times\n", times), false));
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < 100; i++) { char k[20]; snprintf(k, sizeof k, "op/%d", i); CHECK(is(s, k, now[i][0] ? now[i] : NULL)); }
        jmap_db_close(s);
        s = jmap_db_open("anew");
        CHECK(!jmap_db_damaged(s));
        jmap_db_loaded(s);
    }
    jmap_db_close(s);
}
// The person gives the old key up, and the program ends before a new one is there. What is done with the keyring closed after that is not written down for the old key,
// which nobody has: it counts as not kept, and that is said
static void gave_the_key_up(void) {
    char public[200];
    snprintf(public, sizeof public, "%s/data/fosta/key.public", dir);
    CHECK(!access(public, F_OK));
    closed = full_disk = true;
    jmap_key_forget();
    CHECK(!jmap_key_afresh(NULL) && access(public, F_OK));
    Db *s = jmap_db_memory("early");
    jmap_db_early(s, "op");
    put(s, "op/1", "do this");
    CHECK(!jmap_db_kept(s) && !mail_to_disk());
    jmap_db_close(s);
    CHECK(mail_to_disk());
    closed = full_disk = false;
}
// Two threads have to be certain of the same store. One syncs while the frame of the other still waits for its turn to be written: that one is not certain with it, and the other brings it to the
// disk himself. Else a letter would go on the wire, and a power cut could take the note that it was tried
static void *sure_too(void *user) { const bool ok = jmap_db_commit(user, true); return ok ? user : NULL; }
static void two_are_certain(void) {
    Db *s = jmap_db_open("two");
    CHECK(s && !jmap_db_in_memory(s));
    jmap_db_early(s, "op"), jmap_db_loaded(s);
    const bool had = jmap_db_hurry(true);
    put(s, "op/1", "of the first");
    hangs_write = true;
    pthread_t t;
    void *ok = NULL;
    const int wrote = store_writes;
    CHECK(!pthread_create(&t, NULL, sure_too, s));
    CHECK(HAPPENS(waiting));
    jmap_db_together(s, true); // the lock: the first one waits for it as soon as his frame is written
    put(s, "op/2", "of the second");
    hangs_write = false;
    CHECK(HAPPENS(store_writes > wrote));
    usleep(50000);
    hangs_write = true;
    const int n = syncs;
    jmap_db_together(s, false); // his frame is in line, and not in the file yet
    pthread_join(t, &ok);
    CHECK(ok && syncs == n + 1); // the first one is certain
    hangs_write = false;
    CHECK(jmap_db_commit(s, true) && syncs == n + 2); // and the second one only with a sync of his own
    jmap_db_hurry(had);
    jmap_db_close(s);
    jmap_db_remove("two");
}
// The disk is slow, and there is always something more to be written. What was given before is certain nevertheless, and is heard of: nobody waits for the others
static atomic_bool feeds;
static void *feeder(void *user) {
    Db *s = user;
    jmap_db_hurry(true);
    for (double end = now_s() + 25; feeds && now_s() < end;) for (int i = 0; feeds && i < 50; i++) { char k[20]; snprintf(k, sizeof k, "op/%d", i); put(s, k, "more"), jmap_db_commit(s, false); usleep(5000); }
    return NULL;
}
static void line_never_empty(void) {
    Db *s = jmap_db_open("never-empty");
    CHECK(s && !jmap_db_in_memory(s));
    jmap_db_early(s, "op"), jmap_db_loaded(s);
    pthread_t t;
    feeds = true;
    slow_write = true;
    hangs_first = true; // long enough for the window to give up waiting: from then on it puts things in faster than they go
    CHECK(!pthread_create(&t, NULL, feeder, s));
    usleep(400000);
    hangs_first = false;
    const double began = now_s();
    CHECK(mail_to_disk() && feeds);
    CHECK(now_s() - began < 20); // one after the other, and not when all is quiet
    feeds = false;
    slow_write = false;
    pthread_join(t, NULL);
    CHECK(mail_to_disk());
    jmap_db_close(s);
    jmap_db_remove("never-empty");
}
// The keyring is closed, and a letter that waits lies in the box. It is taken back, and the full disk does not take that: nothing is certain as long as it is so, whatever the files say that are
// there, for the next run would send it
static void *settles(void *user) { jmap_db_settled(user); return NULL; }
static void box_full(void) {
    Db *s = jmap_db_open("first"); // the key is there
    jmap_db_close(s);
    closed = true, jmap_key_forget();
    s = jmap_db_memory("box-full");
    jmap_db_early(s, "op");
    put(s, "op/1", "send this");
    CHECK(jmap_db_kept(s) && mail_to_disk());
    no_room = true;
    put(s, "op/1", "taken back"), jmap_db_commit(s, false);
    CHECK(!jmap_db_kept(s) && !mail_to_disk() && !mail_to_disk());
    no_room = false;
    CHECK(!mail_to_disk()); // room alone does not bring it there
    // It is written once more, and somebody asks in the moment before it is sealed: it is still missing
    hangs_seal = true;
    const int before = waiting;
    pthread_t again_;
    CHECK(!pthread_create(&again_, NULL, settles, s));
    CHECK(HAPPENS(waiting > before));
    CHECK(!mail_to_disk());
    hangs_seal = false;
    pthread_join(again_, NULL);
    CHECK(jmap_db_settled(s) && jmap_db_kept(s) && mail_to_disk());
    jmap_db_close(s);
    closed = false;
    s = jmap_db_open("first"); // the key again
    jmap_db_close(s);
    // A record that is too large is not kept, and that is said (RECORD_MAX)
    s = jmap_db_open("large");
    char *big = xcalloc(1, RECORD_MAX + 2);
    memset(big, 'x', RECORD_MAX + 1);
    CHECK(jmap_db_put(s, "a", big, RECORD_MAX) && !jmap_db_put(s, "b", big, RECORD_MAX + 1) && jmap_db_has(s, "a") && !jmap_db_has(s, "b"));
    free(big);
    jmap_db_close(s);
    jmap_db_remove("large");
}
// An address book with its pictures comes as one, and is larger than half a frame may be. The store that took it goes on, and the next run finds all of it
static void much_at_once(void) {
    enum { MANY = 40, EACH = 1 << 20 };
    char *v = xmalloc(EACH), k[20];
    memset(v, 'x', EACH);
    Db *s = jmap_db_open("much");
    jmap_db_loaded(s);
    for (int i = 0; i < MANY; i++) snprintf(k, sizeof k, "K%d", i), CHECK(jmap_db_put(s, k, v, EACH));
    CHECK(jmap_db_commit(s, true) && jmap_db_kept(s));
    put(s, "state", "after that");
    CHECK(jmap_db_commit(s, true) && jmap_db_kept(s) && jmap_db_has(s, "state"));
    jmap_db_close(s);
    s = jmap_db_open("much");
    CHECK(jmap_db_count(s) == MANY + 1 && jmap_db_has(s, "state") && !jmap_db_damaged(s));
    jmap_db_loaded(s);
    // Much more than may wait in line, on a full disk, and then there is room: all of it is there, in this run already
    no_room = true;
    for (int i = 0; i < 2 * MANY; i++) snprintf(k, sizeof k, "L%d", i), jmap_db_put(s, k, v, EACH), CHECK(!jmap_db_commit(s, false));
    CHECK(!jmap_db_kept(s) && jmap_db_count(s) == 3 * MANY + 1 && is(s, "state", "after that"));
    no_room = false;
    CHECK(jmap_db_commit(s, true) && jmap_db_kept(s));
    put(s, "last", "one"), CHECK(jmap_db_commit(s, true) && jmap_db_kept(s));
    jmap_db_close(s);
    s = jmap_db_open("much");
    CHECK(jmap_db_count(s) == 3 * MANY + 2 && jmap_db_has(s, "L79") && is(s, "last", "one") && !jmap_db_damaged(s));
    jmap_db_close(s);
    jmap_db_remove("much");
    free(v);
}
// A full disk, and somebody writes on in a long letter: each time the whole of it is written down. Only the last version waits, whatever belongs to it with it, and in little memory. Then there is room; or the
// program is ended, or killed, or the power goes, which takes with it what was only in memory: then it is what the disk had before, all of one time
static i64 line_size(void) {
    char p[1200];
    struct stat st;
    snprintf(p, sizeof p, "%s/fosta-open/%016llx.line", getenv("XDG_RUNTIME_DIR"), (unsigned long long)hash_str(dir_data()));
    return stat(p, &st) ? 0 : st.st_size;
}
static bool is_all_of(Db *s, int i) { // version i, and what was written down with it
    char n[20];
    Buf b = {0};
    snprintf(n, sizeof n, "%d", i);
    const bool letter = jmap_db_get(s, "op/letter", &b) && b.n > 20 && atoi(b.p) == i;
    buf_free(&b);
    return letter && is(s, "op/a", n) && is(s, "op/b", n) && is(s, "op/odd", i % 2 ? n : NULL) && is(s, "op/old", i ? NULL : "0") && is(s, "op/once", i < 7 ? NULL : "7");
}
static void version(Db *s, int i, char *letter, size_t size) {
    char n[20];
    snprintf(n, sizeof n, "%d", i);
    memset(letter, ' ', size), memcpy(letter, n, strlen(n));
    jmap_db_together(s, true);
    jmap_db_put(s, "op/letter", letter, size), put(s, "op/a", n), put(s, "op/b", n);
    if (i % 2) put(s, "op/odd", n); else jmap_db_del(s, "op/odd");
    if (!i) put(s, "op/old", n); else jmap_db_del(s, "op/old");
    if (i == 7) put(s, "op/once", n);
    jmap_db_together(s, false);
}
static void versions_wait(void) {
    enum { MB = 1 << 20, TIMES = 300 };
    for (int way = 0; way < 8; way++) { // room again; ended; killed; the power goes. And all that with the first one of them written in part, and the worker at it as well
        const int how = way % 4;
        const pid_t pid = fork();
        if (!pid) {
            char *letter = xmalloc(MB);
            Db *s = jmap_db_open("versions");
            jmap_db_early(s, "op"), jmap_db_loaded(s);
            jmap_db_hurry(true);
            version(s, 0, letter, MB);
            jmap_db_commit(s, true);
            if (way > 3) part_of = 300000; else no_room = true;
            i64 most = 0;
            double slowest = 0;
            for (int i = 1; i <= TIMES; i++) {
                { const double t_ = now_s(); version(s, i, letter, MB); slowest = MAX(slowest, now_s() - t_); }
                if (way > 3 && i % 10 == 0) jmap_db_hurry(false), jmap_db_settled(s), jmap_db_hurry(true);
                most = MAX(most, line_size());
                if (i % 50 == 0 && !is_all_of(s, i)) _exit(3);
            }
            if (most > 12 * MB || most < MB || mallinfo2().uordblks + mallinfo2().hblkhd > 24 * MB) { printf("    %lld bytes in line, %zu in all\n", (long long)most, mallinfo2().uordblks + mallinfo2().hblkhd); fflush(stdout), _exit(4); }
            if (getenv("TIMES")) printf("way %d: at most %lld KB in line, %zu KB in all, %.0f ms for one\n", way, (long long)most >> 10, (mallinfo2().uordblks + mallinfo2().hblkhd) >> 10, slowest * 1000), fflush(stdout);
            if (jmap_db_kept(s)) _exit(5);
            if (how == 0) {
                no_room = false; part_of = 0; jmap_db_hurry(false);
                if (!jmap_db_settled(s) || !jmap_db_commit(s, true) || !jmap_db_kept(s) || !is_all_of(s, TIMES)) _exit(6);
                version(s, TIMES + 1, letter, MB);
                if (!jmap_db_kept(s)) _exit(7);
            }
            if (how == 1) jmap_db_close(s), mail_files_end(.2), _exit(0);
            kill(getpid(), SIGKILL);
        }
        int st;
        waitpid(pid, &st, 0);
        CHECK(how == 1 ? WIFEXITED(st) && !WEXITSTATUS(st) : WIFSIGNALED(st) || (printf("    way %d: %d\n", way, WEXITSTATUS(st)), false));
        if (how == 3) CHECK(!system("rm -rf \"$XDG_RUNTIME_DIR/fosta-open\""));
        mail_files_begin();
        Db *s = jmap_db_open("versions");
        jmap_db_early(s, "op"), jmap_db_loaded(s);
        CHECK((is_all_of(s, how == 3 ? 0 : TIMES + !how) && !jmap_db_damaged(s)) || (printf("    way %d\n", way), false));
        put(s, "op/after", "that");
        CHECK(jmap_db_commit(s, true) && mail_to_disk() && !line_size());
        jmap_db_close(s);
        s = jmap_db_open("versions");
        CHECK(is(s, "op/after", "that") && is_all_of(s, how == 3 ? 0 : TIMES + !how) && !jmap_db_damaged(s));
        jmap_db_close(s);
        jmap_db_remove("versions");
    }
}
static void read_far_and_wide(void) { // thousands, each from another place, between writings: each is what was put last
    enum { KEYS = 3000 };
    static int is[KEYS];
    Db *s = jmap_db_open("wide");
    jmap_db_loaded(s);
    u32 luck = 5;
    int other = 0, anew = 0;
    char *pad = xmalloc(4001);
    memset(pad, 'x', 4000), pad[4000] = 0;
    for (int round = 1; round <= 40; round++) {
        for (int i = 0; i < 400; i++) {
            char k[20];
            luck = luck * 1103515245u + 12345u;
            const int at = (int)((luck >> 16) % KEYS);
            Buf b = {0};
            buf_fmt(&b, "%d %d %.*s", at, round, (int)(luck >> 20), pad);
            snprintf(k, sizeof k, "k%d", at);
            if (luck >> 28) jmap_db_put(s, k, b.p, b.n), is[at] = round; else jmap_db_del(s, k), is[at] = 0;
            buf_free(&b);
            if (i % 37 == 0) jmap_db_commit(s, false);
        }
        if (round % 13 == 0) jmap_db_close(s), s = jmap_db_open("wide"), jmap_db_loaded(s);
        for (int i = 0; i < 2 * KEYS; i++) {
            if (i == KEYS) { jmap_db_commit(s, false); renamed = 0; jmap_db_tidy(s); anew += renamed > 0; } // and once more out of the file that was written anew: what was kept of the old one is of no use there
            char k[20], want[40];
            Buf b = {0};
            const int at = (i * 1237) % KEYS;
            snprintf(k, sizeof k, "k%d", at); snprintf(want, sizeof want, "%d %d ", at, is[at]);
            const bool there = jmap_db_get(s, k, &b);
            other += there != (is[at] > 0) || (there && !str_starts(b.p, want));
            buf_free(&b);
        }
    }
    CHECK(!other && anew > 0);
    free(pad);
    jmap_db_close(s);
}
// ── What stood open until the 2nd of January ────────────────────
static bool no_mode; // nobody can write anything down with the file itself
int chmod(const char *path, mode_t mode) { if (no_mode) { errno = EPERM; return -1; } return fchmodat(AT_FDCWD, path, mode, 0); }
static void no_notes(bool on) { // nothing can be made in $XDG_RUNTIME_DIR: no inode is left there
    CHECK(!system(on ? "rm -rf \"$XDG_RUNTIME_DIR/fosta-open\" && : > \"$XDG_RUNTIME_DIR/fosta-open\"" : "rm -rf \"$XDG_RUNTIME_DIR/fosta-open\""));
}
// The disk could not say that it has the file, and that cannot be noted in $XDG_RUNTIME_DIR. The next run writes it once more all the same, and only once
static void no_room_for_the_note(void) {
    no_notes(true);
    for (int way = 0; way < 5; way++) { // a store: it hears the answer, or is killed before; the one that mail_to_disk speaks of, which asks by its name; the box; and a store that was sure before
        const char *const name = way == 2 ? "local" : "no-note";
        pid_t pid = fork();
        if (!pid) {
            Db *s = way == 3 ? shut_store(name) : jmap_db_open(name);
            put(s, "op/1", "one");
            if (way == 4 && !jmap_db_commit(s, true)) _exit(2);
            put(s, "op/2", "two");
            if (way == 2) { jmap_db_commit(s, false), log_fails = 1; if (mail_to_disk()) _exit(1); }
            else { no_sync = true; dies_syncing = way == 1; box_fails = 2; if (jmap_db_commit(s, true)) _exit(1); }
            kill(getpid(), SIGKILL);
        }
        CHECK(dies(pid));
        for (int again = 0; again < 2; again++) {
            pid = fork();
            if (!pid) {
                mail_files_begin();
                Db *s = way == 3 ? shut_store(name) : jmap_db_open(name);
                const int wrote = store_writes;
                const ino_t was = box_ino();
                if (!(way == 3 || is(s, "op/2", "two")) || !jmap_db_commit(s, true) || (way == 2 && !mail_to_disk())) _exit(3);
                if ((way == 3 ? box_ino() != was : store_writes > wrote) != !again) _exit(4);
                kill(getpid(), SIGKILL);
            }
            CHECK(dies(pid) || (printf("    way %d, %d\n", way, again), false));
        }
        box_gone(name);
    }
    no_notes(false);
}
// The same within one run: signed out and in again. Neither the folder nor the file takes a note
static void unsure_and_opened_again(void) {
    for (int way = 0; way < 2; way++) { // the commit hears it; only the closing does
        no_notes(true), no_mode = true;
        Db *s = jmap_db_open("signed-out");
        jmap_db_loaded(s), put(s, "op/1", "one");
        no_sync = true;
        if (!way) CHECK(!jmap_db_commit(s, true));
        jmap_db_close(s);
        no_sync = false;
        for (int again = 0; again < 2; again++) {
            s = jmap_db_open("signed-out");
            const int wrote = store_writes;
            CHECK((is(s, "op/1", "one") && jmap_db_commit(s, true) && (store_writes > wrote) == !again) || (printf("    way %d, %d\n", way, again), false));
            jmap_db_loaded(s), jmap_db_close(s);
        }
        jmap_db_remove("signed-out");
        no_notes(false), no_mode = false;
    }
}
// Frames that belong together, and beside them one that does not
static size_t frame_at(const Buf *f, int i) { size_t at = 32; for (u32 n; i--; at += 28 + n + 16) memcpy(&n, f->p + at + 4, 4); return at; }
static void as_before(const char *path, const char *name) { // the marks as they were until now: without a name of the group
    Buf f = {0}, out = {0}, raw = {0};
    u8 prk[64], key[32];
    CHECK(read_file(path, &f) && base64_decode(kept, strlen(kept), &raw) && raw.n == 32);
    hkdf_extract(256, (const u8 *)f.p + 16, 16, (const u8 *)raw.p, 32, prk), hkdf_expand(256, prk, "fosta log", 9, key, 32);
    buf_add(&out, f.p, 32);
    for (size_t at = 32, size; at + 44 <= f.n; at += size) {
        u32 n;
        memcpy(&n, f.p + at + 4, 4), size = 28 + (size_t)n + 16;
        if (!n || at + size > f.n) break;
        u8 aad[128];
        char *text = xmalloc(n);
        memcpy(aad, f.p + at, 16);
        size_t an = 16 + (size_t)snprintf((char *)aad + 16, 112, "fosta 2 %s", name);
        CHECK(chapoly_open(key, (u8 *)f.p + at + 16, aad, an, (u8 *)f.p + at + 28, n, (u8 *)f.p + at + 28 + n, (u8 *)text));
        Buf t = {0};
        for (size_t in = 0; in + 9 <= n;) { // the records
            u32 kn, vn;
            memcpy(&kn, text + in + 1, 4), memcpy(&vn, text + in + 5, 4);
            if (text[in] == 'D' && !kn) buf_add(&t, (char[9]){'D'}, 9); else buf_add(&t, text + in, 9 + (size_t)kn + vn);
            in += 9 + (size_t)kn + vn;
        }
        const u32 tn = (u32)t.n;
        u8 head[28], tag[16];
        memcpy(head, f.p + at, 28), memcpy(head + 4, &tn, 4), memcpy(aad, head, 16);
        u8 *c = xmalloc(t.n);
        chapoly_seal(key, head + 16, aad, an, (u8 *)t.p, t.n, c, tag);
        buf_add(&out, head, 28), buf_add(&out, c, t.n), buf_add(&out, tag, 16);
        free(c), free(text), buf_free(&t);
    }
    CHECK(write_file(path, out.p, out.n, 0600));
    buf_free(&f), buf_free(&out), buf_free(&raw);
}
static void of_another_group(void) {
    enum { EACH = 12 << 20, MANY = 7 };
    char path[300], k[20], *v = xmalloc(EACH);
    snprintf(path, sizeof path, "%s/data/fosta/groups.log", dir);
    Buf start_ = {0}, a = {0}, b = {0};
    for (int old = 0; old < 2; old++) { // with the names of the groups, and as it was written until now
        Db *s = jmap_db_open("groups");
        jmap_db_loaded(s), put(s, "before", "that"), jmap_db_close(s);
        start_.n = a.n = b.n = 0;
        CHECK(read_file(path, &start_));
        for (int history = 0; history < 2; history++) { // the same place, the same numbers, the same lengths
            CHECK(write_file(path, start_.p, start_.n, 0600));
            s = jmap_db_open("groups"), jmap_db_loaded(s);
            jmap_db_together(s, true);
            for (int i = 0; i < MANY; i++) memset(v, 'a' + history, EACH), snprintf(k, sizeof k, "op/%d", i), jmap_db_put(s, k, v, EACH);
            jmap_db_together(s, false), jmap_db_close(s);
            if (old) as_before(path, "groups");
            s = jmap_db_open("groups"), CHECK(jmap_db_count(s) == MANY + 1 && !jmap_db_damaged(s)), jmap_db_loaded(s), jmap_db_close(s);
            CHECK(read_file(path, history ? &b : &a));
        }
        // The power goes: the first frame is of the one history, and what stands behind it of the other
        const size_t second = frame_at(&a, 2);
        CHECK(second == frame_at(&b, 2) && a.n == b.n);
        if (!old) {
            memcpy(a.p + second, b.p + second, b.n - second);
            CHECK(write_file(path, a.p, a.n, 0600));
            s = jmap_db_open("groups");
            CHECK((is(s, "before", "that") && jmap_db_count(s) == 1) || (printf("    half of each: %d\n", jmap_db_count(s)), false));
            jmap_db_loaded(s), jmap_db_close(s);
        }
        // Or it is a frame that belongs to no group
        CHECK(write_file(path, start_.p, start_.n, 0600));
        s = jmap_db_open("groups"), jmap_db_loaded(s);
        put(s, "x", "1"), jmap_db_commit(s, false), put(s, "y", "2"), jmap_db_commit(s, false), jmap_db_close(s);
        b.n = 0, CHECK(read_file(path, &b));
        const size_t from = frame_at(&b, 2), to = frame_at(&b, 3);
        a.n = second, buf_add(&a, b.p + from, to - from);
        CHECK(write_file(path, a.p, a.n, 0600));
        s = jmap_db_open("groups");
        CHECK((is(s, "before", "that") && !jmap_db_has(s, "op/0") && is(s, "y", "2")) || (printf("    beside a single one, %d: %d\n", old, jmap_db_count(s)), false));
        jmap_db_loaded(s), jmap_db_close(s), jmap_db_remove("groups");
    }
    buf_free(&start_), buf_free(&a), buf_free(&b), free(v);
}
// One entry of the box is damaged: those behind it are taken, and what comes later is added to them
static size_t entry_at(const Buf *b, int i) { size_t at = 0; for (u32 n; i--; at += 40 + n + 16) memcpy(&n, b->p + at + 4, 4); return at; }
static void box_damaged(void) {
    char box[300];
    snprintf(box, sizeof box, "%s/early.box", dir_data());
    jmap_db_close(jmap_db_open("damaged")); // there is a key
    for (int way = 0; way < 7; way++) { // the sign by which it is known; its length: beyond the end, longer, shorter; its text; and half an entry at the end as well; only that
        pid_t pid = fork();
        if (!pid) {
            Db *s = shut_store("damaged");
            for (int i = 1; i < 6; i++) { char k[20]; snprintf(k, sizeof k, "op/%d", i), put(s, k, "a letter that waits to be sent"); }
            _exit(!jmap_db_commit(s, true));
        }
        int st;
        waitpid(pid, &st, 0), CHECK(!st);
        Buf b = {0};
        CHECK(read_file(box, &b));
        const size_t at = entry_at(&b, 2);
        u32 n;
        memcpy(&n, b.p + at + 4, 4);
        if (way == 0 || way == 5) b.p[at + 1] ^= 1;
        if (way == 1) b.p[at + 6] ^= 1;
        if (way == 2) n += 70, memcpy(b.p + at + 4, &n, 4);
        if (way == 3) n -= 20, memcpy(b.p + at + 4, &n, 4);
        if (way == 4) b.p[at + 50] ^= 1;
        if (way > 4) { const size_t size = entry_at(&b, 1); char *half = xmalloc(size); memcpy(half, b.p, size), buf_add(&b, half, size / 2), free(half); }
        CHECK(write_file(box, b.p, b.n, 0600));
        buf_free(&b);
        pid = fork();
        if (!pid) { mail_files_begin(); Db *s = shut_store("damaged"); put(s, "op/6", "the next run"), jmap_db_commit(s, true); kill(getpid(), SIGKILL); }
        CHECK(dies(pid));
        mail_files_begin();
        Db *s = opened_store(shut_store("damaged"));
        int there = 0;
        for (int i = 1; i < 7; i++) { char k[20]; snprintf(k, sizeof k, "op/%d", i), there |= jmap_db_has(s, k) << i; }
        CHECK(there == (way == 6 ? 126 : 126 - 8) || (printf("    way %d: %x\n", way, there), false));
        jmap_db_close(s), box_gone("damaged");
    }
}
// The box was taken, and stays for a file. Then its first entry is damaged, or its last one: what was carried out long ago does not come back, and what is new is taken
static void box_damaged_and_taken(void) {
    char out[300], aside[320], box[300];
    snprintf(out, sizeof out, "%s/out", dir_data()), snprintf(aside, sizeof aside, "%s.aside", out), snprintf(box, sizeof box, "%s/early.box", dir_data());
    for (int way = 0; way < 3; way++) { // the first; the last; both
        Db *s = shut_store("half-taken");
        put(s, "op/1", "one"), put(s, "op/2", "two");
        CHECK(jmap_kept_put("of the box", "content", 7));
        put(s, "op/3", "three"), CHECK(jmap_db_commit(s, true));
        CHECK((!rename(out, aside) || errno == ENOENT) && write_file(out, "", 0, 0600)); // no file can be put there
        s = opened_store(s);
        CHECK(is(s, "op/1", "one") && is(s, "op/2", "two") && is(s, "op/3", "three") && box_ino());
        for (int i = 1; i < 4; i++) { char k[20]; snprintf(k, sizeof k, "op/%d", i), jmap_db_del(s, k); } // done
        jmap_db_close(s);
        Buf b = {0};
        CHECK(read_file(box, &b));
        if (way != 1) b.p[20] ^= 1;
        if (way) b.p[entry_at(&b, 3) + 20] ^= 1;
        CHECK(write_file(box, b.p, b.n, 0600));
        buf_free(&b);
        s = shut_store("half-taken");
        put(s, "op/4", "four"), CHECK(jmap_db_commit(s, true));
        jmap_db_close(s), s = shut_store("half-taken");
        CHECK(!unlink(out) && (!rename(aside, out) || errno == ENOENT));
        s = opened_store(s);
        CHECK((!jmap_db_has(s, "op/1") && !jmap_db_has(s, "op/2") && !jmap_db_has(s, "op/3") && is(s, "op/4", "four") && jmap_kept_has("of the box")) || (printf("    way %d: %d %d %d %d\n", way, jmap_db_has(s, "op/1"), jmap_db_has(s, "op/2"), jmap_db_has(s, "op/3"), jmap_db_has(s, "op/4")), false));
        jmap_kept_del("of the box"), jmap_db_close(s), box_gone("half-taken");
    }
}
// The keyring is closed, the disk is full, and the program is killed or ended: what the box refused is there at the next start, in its order. Where nothing takes it, that is said
static void refused_by_the_box(void) {
    jmap_db_close(jmap_db_open("refused")); // there is a key
    for (int way = 0; way < 6; way++) { // killed; ended in peace; the next run finds the disk full too; then the keyring opens on that full disk, which has room put by; asked again and again; with room in between
        pid_t pid = fork();
        int st;
        if (!pid) {
            mail_files_begin();
            Db *s = shut_store("refused");
            put(s, "op/1", "send this"), put(s, "op/2", "and this");
            if (!jmap_db_commit(s, true)) _exit(1);
            jmap_db_hurry(way % 2), no_room = true;
            jmap_db_del(s, "op/1"), put(s, "op/2", "older"), put(s, "op/2", "changed"), put(s, "op/3", "new"), jmap_db_commit(s, false);
            if (jmap_db_kept(s) || mail_to_disk()) _exit(2);
            if (way == 4) for (int i = 0; i < 200; i++) if (jmap_db_settled(s)) _exit(3);
            if (way == 5) { no_room = false; put(s, "op/4", "later"); jmap_late_through(); no_room = true; jmap_db_del(s, "op/4"), jmap_db_commit(s, false); }
            if (way == 1) { jmap_db_close(s), mail_files_end(.2); _exit(0); }
            kill(getpid(), SIGKILL);
        }
        if (way == 1) waitpid(pid, &st, 0), CHECK(!st); else CHECK(dies(pid) || (printf("    way %d\n", way), false));
        if (way == 2) {
            pid = fork();
            if (!pid) {
                no_room = true;
                mail_files_begin();
                Db *s = shut_store("refused");
                put(s, "op/3", "newer"), jmap_db_commit(s, false);
                kill(getpid(), SIGKILL);
            }
            CHECK(dies(pid));
        }
        mail_files_begin();
        const i64 size = line_left(NULL) ? 1 : 0;
        CHECK(!size || (printf("    way %d: it still waits\n", way), false));
        Db *s = opened_store(shut_store("refused"));
        CHECK((!jmap_db_has(s, "op/1") && is(s, "op/2", "changed") && is(s, "op/3", way == 2 ? "newer" : "new") && !jmap_db_has(s, "op/4")) || (printf("    way %d: %d %d %d %d\n", way, jmap_db_has(s, "op/1"), is(s, "op/2", "changed"), is(s, "op/3", "new"), jmap_db_has(s, "op/4")), false));
        for (int i = 1; i < 5; i++) { char k[20]; snprintf(k, sizeof k, "op/%d", i), jmap_db_del(s, k); } // all of it is done
        CHECK(jmap_db_commit(s, true) && mail_to_disk());
        jmap_db_close(s), mail_files_begin();
        s = opened_store(shut_store("refused")); // and does not come back
        CHECK(!jmap_db_count(s) || jmap_db_count(s) == 1 || (printf("    way %d: %d came back\n", way, jmap_db_count(s)), false)); // the one: how far the box was taken
        jmap_db_close(s), box_gone("refused");
    }
    // The disk has no room for a new entry of the box, and the store has some put by: the keyring opens, and all goes on there. Killed in any case, nothing of it is done twice
    const pid_t pid = fork();
    if (!pid) {
        mail_files_begin();
        Db *s = shut_store("refused");
        put(s, "op/1", "send this"), jmap_db_commit(s, true);
        no_room_for = "EARL", put(s, "op/2", "refused"), jmap_db_del(s, "op/1"), jmap_db_commit(s, false);
        if (jmap_db_kept(s)) _exit(1);
        kill(getpid(), SIGKILL);
    }
    CHECK(dies(pid));
    for (int run = 0; run < 2; run++) {
        const pid_t next = fork();
        if (!next) {
            no_room_for = "EARL";
            mail_files_begin();
            Db *s = opened_store(shut_store("refused"));
            if (jmap_db_in_memory(s) || jmap_db_has(s, "op/1") || is(s, "op/2", "refused") != !run) _exit(4 + run);
            jmap_db_del(s, "op/2"), jmap_db_commit(s, true);
            kill(getpid(), SIGKILL);
        }
        CHECK(dies(next));
    }
    box_gone("refused");
    // Neither the disk nor the memory takes it: it does not count as kept, before and after the program was asked again
    const pid_t none = fork();
    if (!none) {
        mail_files_begin();
        Db *s = shut_store("refused");
        no_room = true; line_takes = 0; line_most = 1;
        put(s, "op/1", "nowhere"), jmap_db_commit(s, false);
        if (jmap_db_kept(s) || mail_to_disk() || jmap_db_settled(s) || jmap_db_kept(s) || mail_to_disk()) _exit(1);
        line_takes = -1, line_most = 0; // there is room there after all: it is used as soon as somebody asks again
        jmap_db_settled(s);
        if (!line_left(NULL) || jmap_db_kept(s)) _exit(2);
        kill(getpid(), SIGKILL);
    }
    CHECK(dies(none));
    mail_files_begin();
    Db *s = opened_store(shut_store("refused"));
    CHECK(is(s, "op/1", "nowhere"));
    jmap_db_close(s), box_gone("refused");
}
// Much is refused while the keyring is closed and the disk is full for long: of several versions only the last one waits
static void refused_for_long(void) {
    enum { EACH = 1 << 20 };
    static char v[EACH];
    jmap_db_close(jmap_db_open("refused-long"));
    const pid_t pid = fork();
    if (!pid) {
        mail_files_begin();
        Db *s = shut_store("refused-long");
        no_room = true;
        for (int i = 0; i < 60; i++) memset(v, 'a' + i % 26, EACH - 1), jmap_db_put(s, "op/1", v, EACH - 1), jmap_db_commit(s, false), jmap_db_settled(s);
        char p[300];
        struct stat st;
        snprintf(p, sizeof p, "%s/run/fosta-open/%016llx.line", dir, (unsigned long long)hash_str(dir_data()));
        if (stat(p, &st) || st.st_size > 20 * EACH) printf("    %lld bytes wait\n", (long long)st.st_size), fflush(stdout), _exit(1);
        kill(getpid(), SIGKILL);
    }
    CHECK(dies(pid));
    mail_files_begin();
    Db *s = opened_store(shut_store("refused-long"));
    memset(v, 'a' + 59 % 26, EACH - 1);
    CHECK(is(s, "op/1", v));
    jmap_db_close(s), box_gone("refused-long");
}
// Thousands of entries, and the box is there again after it was taken: the second time takes about as long as the first
static void box_with_thousands(void) {
    enum { MANY = 6000 };
    char k[20], box[300];
    Buf b = {0};
    snprintf(box, sizeof box, "%s/early.box", dir_data());
    Db *s = shut_store("thousands");
    for (int i = 0; i < MANY; i++) snprintf(k, sizeof k, "op/%d", i), put(s, k, "x");
    CHECK(read_file(box, &b));
    clock_t took[2];
    for (int again = 0; again < 2; again++) {
        const clock_t from = clock();
        s = opened_store(s), took[again] = clock() - from;
        CHECK(jmap_db_count(s) == (again ? 1 : MANY + 1)); // and how far the box was taken
        for (int i = 0; i < MANY && !again; i++) snprintf(k, sizeof k, "op/%d", i), jmap_db_del(s, k);
        jmap_db_close(s);
        if (!again) CHECK(write_file(box, b.p, b.n, 0600)), s = shut_store("thousands");
    }
    CHECK(took[1] < 3 * took[0] || (printf("    %.2f s, and then %.2f s\n", (double)took[0] / CLOCKS_PER_SEC, (double)took[1] / CLOCKS_PER_SEC), false));
    buf_free(&b), box_gone("thousands");
}
static void stood_open(void) { jmap_db_close(jmap_db_open("first")); no_room_for_the_note(); unsure_and_opened_again(); of_another_group(); box_damaged(); box_damaged_and_taken(); refused_by_the_box(); refused_for_long(); box_with_thousands(); }
int main(int argc, char **argv) {
    char env[200];
    if (!mkdtemp(dir)) return 1;
    snprintf(env, sizeof env, "%s/data", dir); setenv("XDG_DATA_HOME", env, 1);
    snprintf(env, sizeof env, "%s/cache", dir); setenv("XDG_CACHE_HOME", env, 1);
    snprintf(env, sizeof env, "%s/config", dir); setenv("XDG_CONFIG_HOME", env, 1);
    snprintf(env, sizeof env, "%s/run", dir); setenv("XDG_RUNTIME_DIR", env, 1), mkdir(env, 0700);
    if (argc > 1 && str_eq(argv[1], "open")) { stood_open(); printf(bad ? "%d wrong\n" : "store, what stood open: good\n", bad); return bad != 0; }
    if (argc > 1) { not_read_now(); basics(); versions_wait(); much_at_once(); size_asked(); head_damaged(); not_given(); unsure_once(); unsure_by_name(); dropped_for_good(); killed_and_full(); ended_while_full(); ended_with_much(); line_in_part(); taken_back_in_order(); taken_back_on_full_disk(); mark_not_read(); half_in_the_box(); not_read_now(); not_known_now(); box_certain(); unsure_next_run(); taken_twice(); taken_by_a_bad_disk(); together_in_several(); anew_and_large(); first_in_order(); passwords_first(); without_threads(); printf(bad ? "%d wrong\n" : "store, a part: good\n", bad); return bad != 0; }
    made_and_killed();
    no_room_for_the_key();
    not_certain_yet(); basics(); room_put_by();
    killed();
    torn();
    unread(); head_damaged(); not_given(); unsure_once(); unsure_by_name(); dropped_for_good();
    not_certain();
    opened_among_others();
    before_the_key(); box_as_one(); box_and_full_disk(); box_cut_short(); deleted_on_full_disk(); files_of_old();
    read_far_and_wide(); much_at_once(); versions_wait();
    large();
    size_asked(); blobs();
    sweeping();
    one_step_only();
    slow_disk(); slow_and_anew(); slow_files(); in_line(); in_line_and_killed(); killed_and_full(); ended_while_full(); ended_with_much(); line_in_part(); taken_back_in_order(); taken_back_on_full_disk(); mark_not_read(); half_in_the_box(); not_read_now(); not_known_now(); box_certain(); unsure_next_run(); taken_twice(); taken_by_a_bad_disk(); together_in_several(); anew_and_large(); first_in_order(); small_files(); passwords_first(); without_threads(); two_are_certain(); box_full(); line_never_empty(); anew_at_last(); anew_among_others();
    stood_open();
    gave_the_key_up();
    snprintf(env, sizeof env, "rm -rf %s", dir);
    if (system(env)) bad++;
    free(kept);
    buf_free(&box_sure);
    printf(bad ? "%d wrong\n" : "store: good\n", bad);
    return bad != 0;
}
