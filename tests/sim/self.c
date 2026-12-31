// The simulator is tested itself: its disk beside a real one, its threads and clock, and that nothing gets past it
#include "sim.h"
#include "real.h"
#include <stdatomic.h>
#include <sys/syscall.h>
int self_test(void);
void guard_on(void);

static int bad, good;
#define CHECK(x) ((x) ? good++ : (bad++, printf("self: line %d: %s\n", __LINE__, #x)))

// ── The disk, step by step beside the real file system ──────────
static char root[2][100]; // 0: the real one (in memory: a busy disk would only make it slow), 1: ours
static long both(int what, const char *a, const char *b, int n, int at, int where, char *seen, size_t *seen_n) { // one step there or here; the answer, errno in the upper half
    static int fd[2][8];
    char p[300], q[300];
    snprintf(p, sizeof p, "%s/%s", root[where], a), snprintf(q, sizeof q, "%s/%s", root[where], b);
    struct stat st = {0};
    static char data[9000];
    long r = 0;
    int i = n % 8;
    *seen_n = 0;
    sim_on = where;
    errno = 0;
    for (int k = 0; k < (int)sizeof data; k++) data[k] = (char)(n * 31 + k * 7);
    switch (what) {
    case 0: case 1: { static const int how[] = {O_RDWR | O_CREAT, O_RDWR | O_CREAT | O_TRUNC, O_RDONLY, O_WRONLY | O_CREAT | O_EXCL, O_RDWR | O_CREAT | O_APPEND}; if (fd[where][i]) close(fd[where][i]); fd[where][i] = open(p, how[at % 5] | O_CLOEXEC, 0600); r = fd[where][i] >= 0; if (r) errno = 0; else fd[where][i] = 0; break; }
    case 2: case 3: r = fd[where][i] ? write(fd[where][i], data, (size_t)(at % 9000)) : 0; break;
    case 4: r = fd[where][i] ? pwrite(fd[where][i], data, (size_t)(at % 5000), at % 7000) : 0; break;
    case 5: r = fd[where][i] ? pread(fd[where][i], seen, (size_t)(at % 9000), n * 13 % 7000) : 0; *seen_n = r > 0 ? (size_t)r : 0; break;
    case 6: r = rename(p, q); break;
    case 7: r = unlink(p); break;
    case 8: r = stat(p, &st); if (!r) r = st.st_size * 2 + S_ISDIR(st.st_mode); break;
    case 9: r = fd[where][i] ? ftruncate(fd[where][i], at % 6000) : 0; break;
    case 10: r = mkdir(p, 0700); break;
    case 11: { // the names, sorted
        DIR *d = opendir(root[where]);
        char *v[200]; int k = 0;
        for (struct dirent *e; d && (e = readdir(d));) if (e->d_name[0] != '.' && k < 200) v[k++] = strdup(e->d_name);
        if (d) closedir(d);
        for (int x = 0; x < k; x++) for (int y = x + 1; y < k; y++) if (strcmp(v[x], v[y]) > 0) { char *t = v[x]; v[x] = v[y]; v[y] = t; }
        for (int x = 0; x < k; x++) { *seen_n += (size_t)sprintf(seen + *seen_n, "%s/", v[x]); free(v[x]); }
        r = k; break; }
    case 12: r = fd[where][i] ? fsync(fd[where][i]) : 0; break;
    case 13: { r = fd[where][i] ? read(fd[where][i], seen, (size_t)(at % 3000)) : 0; *seen_n = r > 0 ? (size_t)r : 0; break; }
    case 14: r = access(p, F_OK); break;
    case 15: { Buf t = {0}; r = read_file(p, &t); *seen_n = MIN(t.n, 20000); if (t.n) memcpy(seen, t.p, *seen_n); buf_free(&t); if (r) errno = 0; break; }
    }
    int e = r < 0 || !r ? errno : 0;
    sim_on = false;
    return r | (long)e << 40;
}
static void disk_beside(void) {
    static char seen[2][40000];
    strcpy(root[0], "/dev/shm/fosta-simself-XXXXXX");
    if (!mkdtemp(root[0])) { bad++; return; }
    strcpy(root[1], "/self");
    disk_put("/self/x", "", 0, 0600);
    sim_on = true; unlink("/self/x"); sim_on = false;
    long steps = 0;
    for (int i = 0; i < 20000 && bad < 5; i++, steps++) {
        char a[8], b[8];
        snprintf(a, sizeof a, "f%d", dice(R_PERSON, 7)), snprintf(b, sizeof b, "f%d", dice(R_PERSON, 7));
        int what = dice(R_PERSON, 16), n = dice(R_PERSON, 1000), at = dice(R_PERSON, 100000);
        if (what == 10) snprintf(a, sizeof a, "d%d", dice(R_PERSON, 3));
        size_t k[2];
        long r[2];
        for (int w = 0; w < 2; w++) r[w] = both(what, a, b, n, at, w, seen[w], &k[w]);
        if (r[0] != r[1] || k[0] != k[1] || memcmp(seen[0], seen[1], k[0])) { bad++; printf("self: step %d, kind %d of %s: the real one says %#lx and %zu bytes, ours %#lx and %zu\n", i, what, a, r[0], k[0], r[1], k[1]); }
    }
    printf("disk: %ld steps beside the real one\n", steps);
    good++;
    char cmd[200];
    snprintf(cmd, sizeof cmd, "/run/current-system/sw/bin/rm -r %s", root[0]);
    if (__real_access("/run/current-system/sw/bin/rm", X_OK) || system(cmd)) printf("self: %s stays\n", root[0]);
}
// ── What a power cut may take ───────────────────────────────────
static void cuts(void) {
    W->mood.fs = FS_ANY;
    int old = 0, new = 0, half = 0;
    for (int i = 0; i < 900 && bad < 5; i++) {
        char path[60], want[2][5000];
        snprintf(path, sizeof path, "/cut/a%d", i);
        memset(want[0], 'a' + i % 20, sizeof want[0]), memset(want[1], 'B' + i % 20, sizeof want[1]);
        size_t n0 = 1 + (size_t)dice(R_PERSON, 4999), n1 = 1 + (size_t)dice(R_PERSON, 4999);
        disk_put(path, want[0], n0, 0600);
        sim_on = true;
        W->mood.fs = i / 3 % FS_COUNT;
        bool safe = i % 3 == 0;
        int fd = -1;
        if (i % 3 < 2) { // beside it, fsync, rename; the folder is not brought
            char beside[70];
            snprintf(beside, sizeof beside, "%s.new", path);
            int in = open(beside, O_RDWR | O_CREAT, 0600);
            CHECK(write(in, want[1], n1) == (ssize_t)n1 && !fsync(in) && !rename(beside, path));
            close(in);
        }
        else { fd = open(path, O_RDWR); CHECK(pwrite(fd, want[1], n1, (off_t)n0) == (ssize_t)n1); } // more at the end, and not confirmed
        if (safe) { fd = open("/cut", O_RDONLY); int other = open("/cut/other", O_RDWR | O_CREAT, 0600); W->mood.fs = FS_EXT4; fsync(other); close(other); } // any fsync brings the names before it, as on ext4
        if (fd >= 0) close(fd);
        sim_on = false;
        disk_power_cut();
        const Bytes *is = &W->disk.inos.v[disk_find(path)].now;
        bool a = is->n == n0 && !memcmp(is->p, want[0], n0), b = is->n == n1 && !memcmp(is->p, want[1], n1);
        if (i % 3 < 2) { CHECK(a || b); if (safe) CHECK(b); old += a, new += b; } // never a mixture, never nothing
        else { CHECK(is->n >= MIN(n0, 1) && !memcmp(is->p, want[0], MIN(MIN(is->n, n0), 512))); half += !a && !(is->n == n0 + n1 && !memcmp(is->p + n0, want[1], n1)); }
    }
    CHECK(old > 40 && new > 40 && half > 20); // all of it does happen
    // A name beside it is used twice, the first time for nothing, and then the folder is brought: what has its place now is there after the cut
    for (int fs = 0; fs < FS_COUNT; fs++) {
        char path[60], beside[70];
        snprintf(path, sizeof path, "/cut/twice%d", fs), snprintf(beside, sizeof beside, "%s.new", path);
        disk_put(path, "old", 3, 0600);
        sim_on = true;
        W->mood.fs = (Fs)fs;
        close(open(beside, O_RDWR | O_CREAT, 0600));
        CHECK(!unlink(beside));
        const int in = open(beside, O_RDWR | O_CREAT, 0600), dir = open("/cut", O_RDONLY);
        CHECK(write(in, "new", 3) == 3 && !fsync(in) && !rename(beside, path) && !fsync(dir));
        close(in), close(dir);
        sim_on = false;
        disk_power_cut();
        CHECK(disk_find(path) >= 0 && W->disk.inos.v[disk_find(path)].now.n == 3 && !memcmp(W->disk.inos.v[disk_find(path)].now.p, "new", 3));
    }
}
// ── Threads and the clock ───────────────────────────────────────
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cv = PTHREAD_COND_INITIALIZER;
static int inside, most, count, order[64], orders;
static void *worker(void *arg) {
    for (int i = 0; i < 5; i++) {
        pthread_mutex_lock(&mu);
        inside++, most = MAX(most, inside);
        nanosleep(&(struct timespec){0, 1000000}, NULL);
        order[orders++ % 64] = (int)(intptr_t)arg;
        inside--, count++;
        pthread_cond_signal(&cv);
        pthread_mutex_unlock(&mu);
    }
    return arg;
}
static int in_child(void (*fn)(void)) { fflush(NULL); pid_t p = fork(); if (!p) { order_begin(); guard_on(); sim_on = true; fn(); life_ends(END_DONE); } int st; waitpid(p, &st, 0); return WIFEXITED(st) ? WEXITSTATUS(st) : -1; }
static void threads_run(void) {
    pthread_t t[4];
    double from = now_s();
    for (int i = 0; i < 4; i++) pthread_create(&t[i], NULL, worker, (void *)(intptr_t)i);
    pthread_mutex_lock(&mu);
    while (count < 20) pthread_cond_wait(&cv, &mu);
    pthread_mutex_unlock(&mu);
    for (int i = 0; i < 4; i++) { void *r; pthread_join(t[i], &r); if (r != (void *)(intptr_t)i) wrong("join gives another answer"); }
    if (most != 1) wrong("%d threads held one lock", most);
    if (now_s() - from < .02) wrong("twenty milliseconds took %f", now_s() - from);
    struct timespec until;
    clock_gettime(CLOCK_REALTIME, &until);
    until.tv_sec += 30;
    from = now_s();
    pthread_mutex_lock(&mu);
    int r = pthread_cond_timedwait(&cv, &mu, &until);
    pthread_mutex_unlock(&mu);
    if (r != ETIMEDOUT || now_s() - from < 29.9 || now_s() - from > 30.5) wrong("30 seconds took %f", now_s() - from);
    u64 h = 1;
    for (int i = 0; i < 20; i++) h = h * 31 + (u64)order[i];
    W->requests = (int)(h & 0xFFFFFF); // out to whoever looks
}
// What is ours of the world, without the program: chance and its fractions, the order of threads, the clock, the font. One number, and it has to be this
// one on every machine (570). It changes when somebody changes one of these on purpose, and not with src/
static const u64 EVERYWHERE = 0x51c303073f734025;
static u64 number_of_it(void) {
    W->due.n = 0, W->hash = 0, W->life = 1, W->now = 5000 * SECOND, W->mood.stay = .5, W->mood.ranks = false, W->mood.slowness = 1, W->mood.hiccups = true;
    for (int i = 0; i < R_COUNT; i++) W->chance[i] = (u64)i * 7919 + 1;
    if (in_child(threads_run) != END_DONE) return 1;
    for (int i = 0; i < 1000; i++) { const double x = between(R_TIME, .001, 7) * between(R_NET, 3, 5); u64 v; memcpy(&v, &x, 8); step("chance", (i64)v, dice(R_DISK, 1 + i)); }
    const Bytes *font = &W->disk.inos.v[disk_find("/usr/share/fonts/simulated.ttf")].now;
    step("font", (i64)hash_bytes(font->p, font->n, 1), (i64)font->n);
    return W->hash;
}
// Two bring one file to the disk at the same time, as mail_to_disk and a worker do with local.log. Whoever asked first may be told last; what the other one was promised, and has built on
// since, stays certain all the same, the file's new name too. Else a letter that was noted as tried goes out twice after a power cut, and only here
static atomic_bool told;
static void *asks_first(void *path) {
    const int fd = open(path, O_RDWR);
    atomic_store(&told, false);
    fsync(fd);
    atomic_store(&told, true);
    close(fd);
    return NULL;
}
static bool brought(const char *path, const char *want) { // it has this name on the disk, and begins so there
    const Disk *d = &W->disk;
    for (int i = 0; i < d->kept.n; i++) if (!strcmp(d->kept.v[i].path, path)) { const Bytes *is = &d->inos.v[d->kept.v[i].ino].kept; return is->n >= strlen(want) && !memcmp(is->p, want, strlen(want)); }
    return false;
}
static void two_at_once(void) {
    int late = 0;
    for (int i = 0; i < 300; i++) {
        char path[60], as[70];
        snprintf(path, sizeof path, "/cut/two%d", i), snprintf(as, sizeof as, "%s.is", path);
        W->mood.fs = i % FS_COUNT;
        const int fd = open(path, O_RDWR | O_CREAT, 0600), dir = open("/cut", O_RDONLY);
        if (pwrite(fd, "a", 1, 0) != 1) wrong("nothing can be written");
        pthread_t t;
        atomic_store(&told, true);
        pthread_create(&t, NULL, asks_first, path);
        while (atomic_load(&told)) nanosleep(&(struct timespec){0, 1000}, NULL);
        nanosleep(&(struct timespec){0, 50000}, NULL);
        if (pwrite(fd, "b", 1, 1) != 1) wrong("nothing can be written");
        rename(path, as);
        fsync(fd);
        fsync(dir);
        const i64 sure = W->now;
        if (!brought(as, "ab")) wrong("what was brought to the disk is not there");
        if (pwrite(fd, "c", 1, 2) != 1) wrong("nothing can be written"); // from here on it is not all there any more
        const bool before = atomic_load(&told);
        pthread_join(t, NULL);
        late += !before;
        if (!brought(as, "ab")) wrong("what one fsync has brought to the disk is taken away by an older one that ends later");
        if (disk_sure_to(as) < sure - SECOND / 50) wrong("it is certain only up to an earlier moment than it was");
        close(fd), close(dir);
        unlink(as);
    }
    W->requests = late;
}
static void sleeps_for_ever(void) { pthread_mutex_lock(&mu); pthread_cond_wait(&cv, &mu); }
static void sneaks_out(void) { syscall(SYS_fchmodat, AT_FDCWD, "/tmp", 0777); }
static void takes_time(void) { sleep(1); } // of libc, not one of ours
static void holds_twice(void) { pthread_mutex_lock(&mu); pthread_mutex_lock(&mu); }
static void clear(void) { W->failed[0] = 0; }

int self_test(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    order_begin();
    W->mood.stay = .5;
    disk_beside();
    cuts();
    u64 seen[6];
    int kinds = 0;
    for (int i = 0; i < 6; i++) {
        W->chance[R_ORDER] = (u64)(i / 2) * 7919 + 5, W->chance[R_TIME] = 1;
        i64 now = W->now;
        CHECK(in_child(threads_run) == END_DONE);
        W->now = now;
        seen[i] = (u64)W->requests;
        if (i % 2) CHECK(seen[i] == seen[i - 1]); else kinds += !i || seen[i] != seen[i - 2];
    }
    CHECK(kinds == 3); // another seed, another order; the same seed, the same one
    const u64 is = number_of_it();
    if (is != EVERYWHERE) printf("self: the number of the world is %#llx here\n", (unsigned long long)is);
    CHECK(is == EVERYWHERE);
    CHECK(in_child(two_at_once) == END_DONE || (printf("self: %s\n", W->failed), false));
    CHECK(W->requests > 10 || (printf("self: only %d times the older one ended later\n", W->requests), false));
    clear();
    W->loud = false;
    printf("four runs end on purpose now, two of them say so:\n");
    CHECK(in_child(sleeps_for_ever) == END_WRONG && strstr(W->failed, "every thread waits")); clear();
    CHECK(in_child(holds_twice) == END_WRONG && strstr(W->failed, "holds itself")); clear();
    char call[30];
    snprintf(call, sizeof call, "system call %d", SYS_fchmodat);
    CHECK(in_child(sneaks_out) == END_BUG && strstr(W->failed, call)); clear();
    CHECK(in_child(takes_time) == END_BUG && strstr(W->failed, "system call")); clear();
    printf("self: %d good, %d bad\n", good, bad);
    return bad != 0;
}
