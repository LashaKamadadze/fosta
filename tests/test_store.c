// uses: base/base.c mail/store.c crypto/aead.c crypto/hash.c crypto/base64.c crypto/curve.c
#define _GNU_SOURCE
#include "mail/store.h"
#include "sys/sys.h"
#include "steady.h"
#include <dlfcn.h>
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <fcntl.h>
#include <signal.h>
#include <dirent.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static int bad;
#define CHECK(c) ((c) ? (void)0 : (void)(bad++, printf("line %d: %s\n", __LINE__, #c)))

static char *kept; // stands in for the Secret Service
static bool full_disk; // the file that stands in for it
static bool half_kept; // it is written, and not on the disk for certain
bool secret_set(const char *a, const char *k, const char *v) { CHECK(str_eq(a, "cache") && str_eq(k, "key")); if (full_disk) return false; free(kept); kept = xstrdup(v); return !half_kept; }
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

static i64 renamed; // how large the last file was that took another one's place
int rename(const char *a, const char *b) {
    static int (*real)(const char *, const char *);
    if (!real) real = (int (*)(const char *, const char *))dlsym(RTLD_NEXT, "rename");
    struct stat st;
    renamed = stat(a, &st) ? 0 : (i64)st.st_blocks * 512; // what the disk has set aside, not what it is called to have
    return real(a, b);
}
static bool no_sync; // the disk takes it, and cannot say that it has it
int fdatasync(int fd) { return no_sync ? (errno = EIO, -1) : fsync(fd); }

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
        if (i % 10 == 0) jmap_db_commit(s, false);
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
        for (; i < 40000 && !renamed; i++) { jmap_db_put(s, "op/1", v, sizeof v); if (i % 10 == 0) jmap_db_commit(s, false); }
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
    CHECK(read_file(path, &raw) && !memmem(raw.p, raw.n, "do this", 7) && !memmem(raw.p, raw.n, "op/", 3)); // nothing readable in it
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
    jmap_db_close(s);
    buf_free(&raw);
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
    for (int i = 301; i <= 304; i++) as_one(s, i, 100);
    jmap_db_close(s);
    // The file ends at any byte whatever: all of a step, or nothing of it
    Buf all = {0};
    snprintf(path, sizeof path, "%s", file("one"));
    CHECK(read_file(path, &all));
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
    CHECK(last == 304 && steps > 3);
    // In the middle, over a frame of another thread: each frame that names the outbox names its order
    for (size_t n = 32; n < all.n; n += 97) { CHECK(write_file(path, all.p, n, 0600)); s = jmap_db_open("one"); said(s); jmap_db_loaded(s); jmap_db_close(s); }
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
    // Whole, still needed, and the finished one is not there: killed just before it got its name. Not needed: it goes
    CHECK(!unlink(out(name[0])));
    lay(half, whole.p, whole.n);
    CHECK(jmap_kept_sweep(s, KEYS, 3) == 0 && lies(half));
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
int main(void) {
    char env[200];
    if (!mkdtemp(dir)) return 1;
    snprintf(env, sizeof env, "%s/data", dir); setenv("XDG_DATA_HOME", env, 1);
    snprintf(env, sizeof env, "%s/cache", dir); setenv("XDG_CACHE_HOME", env, 1);
    no_room_for_the_key();
    basics(); room_put_by();
    killed();
    torn();
    unread();
    not_certain();
    opened_among_others();
    before_the_key();
    large();
    blobs();
    sweeping();
    one_step_only();
    snprintf(env, sizeof env, "rm -rf %s", dir);
    if (system(env)) bad++;
    free(kept);
    printf(bad ? "%d wrong\n" : "store: good\n", bad);
    return bad != 0;
}
