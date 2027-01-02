// The runner: prepares a world once, and gives it to as many seeds as are asked for.
//   sim SEED                 this one, with its log
//   sim run FROM COUNT [JOBS]
//   sim sweep BASE [JOBS]    the run of BASE without a fault, and then one fault at every single step of it
//   sim again FROM COUNT     each twice, and the logs are compared
//   sim self                 the simulator itself is tested
//   sim serve PORT [STYLE]   the server alone, on localhost, for compare.py
#include "jmap.h"
#include "person.h"
#include "real.h"
#include <malloc.h>
#include <sched.h>
#include <stdatomic.h>
#include <sys/mount.h>
#include <sys/personality.h>
#include <sys/resource.h>
#include <sys/wait.h>

int fosta_main(int argc, char **argv);
void font_put(void);
void guard_on(void);
int self_test(void);
int serve_port(int port);
extern char **environ;

static char *known_text;
static int only_fs;
static bool all_rot, all_files, all_encrypt, all_photos, all_slow, all_moves, all_full, all_busy, all_choices, all_closes, all_cards, all_events;
static int all_at;
static const char *given[16]; // SIM_FS and so on, see elsewhere
static const char *tests_dir(void) { const char *d = getenv("SIM_DIR"); return d ? d : SIM_DIR; }
static u8 *kept;      // the world as it was prepared
static size_t kept_n;
static void world_map(void) {
    W = NULL;
    void *p = __real_mmap(WORLD_AT, (size_t)WORLD_MB << 20, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED, -1, 0);
    if (p == MAP_FAILED) die("no memory for the world");
    W = p;
}
static void streams(u64 seed) {
    W->seed = seed;
    for (int i = 0; i < R_COUNT; i++) { W->chance[i] = seed * 0x9E3779B97F4A7C15u ^ (u64)i * 0xD1342543DE82EF95u; dice64((Stream)i); }
}
void life_ends(int how) { person_last_look(); say("life ends: %d", how); W->last_end = how; sim_syscall(SYS_exit_group, how, 0, 0, 0, 0, 0); __builtin_unreachable(); }

static void one_life(void) {
    char *argv[] = {(char *)"fosta", (char *)"--headless", (char *)"-", (char *)"--size", (char *)"1300x1000", NULL};
    alarm(60); // of real time: a loop without a single step in it
    cpu_set_t here; // its threads take turns, so one processor serves them best: the one that the kernel has chosen for this life
    CPU_ZERO(&here);
    CPU_SET(sched_getcpu(), &here);
    sched_setaffinity(0, sizeof here, &here);
    order_begin();
    guard_on();
    sim_on = true;
    fosta_main(5, argv);
    life_ends(END_QUIT);
}
static void world_goes_on(double seconds) { // while the program is not running
    const i64 to = W->now + (i64)(seconds * 1e9);
    while (!W->failed[0] && due_next() <= to) { W->now = MAX(W->now, due_next()); due_run(); }
    W->now = to;
}
static int lives(void) { // until the person is done
    for (W->life = 1; W->life < 25; W->life++) {
        fflush(NULL);
        pid_t p = fork();
        if (p < 0) die("no process left");
        if (!p) W->began = W->starts[W->life] = W->now, one_life();
        int st;
        while (waitpid(p, &st, 0) < 0 && errno == EINTR) {}
        int how = WIFEXITED(st) ? WEXITSTATUS(st) : -1;
        if (how < 0 && !W->failed[0]) wrong(WTERMSIG(st) == SIGALRM ? "the program computes for ever, or waits for something that is not simulated" : "the program has crashed, signal %d", WTERMSIG(st));
        else if (how < END_QUIT || how > END_BUG) wrong("the program ended with %d", how);
        W->ends[W->life] = W->now, W->hows[W->life] = how;
        W->last_end = how, W->ended = W->now, W->ended_full = disk_full();
        if (!W->first_end) W->first_end = W->now;
        if (W->failed[0]) return END_WRONG;
        if (how == END_QUIT && W->person) W->person->quit_took = (double)(W->now - W->person->quit_at) / 1e9;
        if (how == END_QUIT && W->at == 5 && !W->n_cuts && !setting_up) how = END_CUT; // SIM_AT=off: he ends the program, and switches the computer off at once
        if (how == END_CUT) W->lit[W->n_cuts % COUNT(W->cuts)] = W->began, W->cuts[W->n_cuts % COUNT(W->cuts)] = W->now, disk_power_cut(), W->sures[W->n_cuts++ % COUNT(W->cuts)] = W->log_sure;
        wire_life_over();
        if (setting_up && how != END_QUIT) wrong("it ended with %d", how);
        if (how == END_DONE || setting_up) { world_goes_on(3600); return W->failed[0] ? END_WRONG : END_DONE; }
        if (W->mood.rot && how != END_DONE) disk_rot(), W->mood.rot = W->all_rot;
        world_goes_on(dice(R_PERSON, 3) ? between(R_PERSON, .2, 3) : between(R_PERSON, 3, 200));
    }
    wrong("it was started 25 times and does not come to an end");
    return END_WRONG;
}
static void prepare(void) {
    world_map();
    W->heap = (sizeof *W + 4095) & ~4095ull;
    W->wall = 1798617600ll * SECOND; // 29 December 2026, 08:00
    W->now = 1000 * SECOND;
    W->armed_at = -1;
    W->mood.stay = 1;
    streams(1);
    W->known = w_dup(known_text);
    server_new();
    W->server->style = 1;
    static const char id[] = "0123456789abcdef0123456789abcdef\n";
    disk_put("/etc/machine-id", id, sizeof id - 1, 0444);
    font_put();
    disk_put("/home/sim/config/fosta/settings", "undo_send = 5\n", 14, 0600);
    disk_put("/home/sim/run", NULL, 0, 0700);
    setting_up = true, W->loud = getenv("SIM_LOUD") != NULL;
    if (lives() != END_DONE) die("the world could not be prepared: %s", W->failed);
    setting_up = false;
    for (int i = 0; i < W->wires.n; i++) w_free(W->wires.v[i]);
    W->wires.n = 0;
    disk_tick();
    kept_n = W->heap;
    kept = malloc(kept_n);
    memcpy(kept, W, kept_n);
}
// A seed of the sweep: 1 | fault | arg | at | base
#define SWEEP (1ull << 60)
static u64 sweep_seed(Fault f, int arg, int at, u64 base) { return SWEEP | (u64)f << 52 | (u64)arg << 44 | (u64)at << 28 | base; }
static void run(u64 seed, bool loud) {
    memcpy(W, kept, kept_n);
    memset(W->met, 0, sizeof W->met);
    W->only_fs = only_fs, W->all_rot = all_rot, W->all_files = all_files || all_photos, W->all_photos = all_photos, W->all_encrypt = all_encrypt, W->all_choices = all_choices, W->at = all_at, W->all_slow = all_slow, W->all_full = all_full, W->all_moves = all_moves, W->all_busy = all_busy, W->all_closes = all_closes, W->all_cards = all_cards, W->all_events = all_events;
    const bool sweep = seed & SWEEP;
    streams(sweep ? seed & 0xFFFFFFF : seed);
    W->seed = seed, W->loud = loud, W->hash = 0, W->steps = 0, W->armed_at = -1;
    person_new(sweep);
    if (sweep) {
        static const u32 args[] = {0, 1, 2 + 3 * 500, 3, 300, 1201, 7000, 13003};
        W->plan[0] = (Plan){.kind = (Fault)(seed >> 52 & 0xFF), .at = (int)(seed >> 28 & 0xFFFF), .arg = args[(seed >> 44 & 0xFF) % COUNT(args)]};
        if (W->plan[0].at == 0) W->plan[0].kind = F_NONE;
    }
    if (W->person->kind == 1) { // nothing is there yet
        for (int i = W->disk.now.n; i-- > 0;) if (strstr(W->disk.now.v[i].path, "/data/fosta/")) { Name *n = &W->disk.now.v[i]; w_free(n->path); *n = W->disk.now.v[--W->disk.now.n]; }
        for (int i = W->disk.kept.n; i-- > 0;) if (strstr(W->disk.kept.v[i].path, "/data/fosta/")) { Name *n = &W->disk.kept.v[i]; w_free(n->path); *n = W->disk.kept.v[--W->disk.kept.n]; }
    }
    say("seed %llu: undo %d s, pace %.2f, %d letters, order %.2f%s, slowness %d, server %d", (unsigned long long)seed, W->person->undo, W->person->pace, W->person->letters, W->mood.stay, W->mood.ranks ? " by rank" : "", W->mood.slowness, W->server->style);
    lives();
    say("hash %016llx after %llu steps, %d effects, %llu threads, %llu switches", (unsigned long long)W->hash, (unsigned long long)W->steps, W->effects, (unsigned long long)W->threads, (unsigned long long)W->switches);
}

// ── Many ────────────────────────────────────────────────────────
typedef struct { u64 seed; char what[300], at[200]; } Bad;
typedef struct { _Atomic long next; _Atomic int bads, knowns; _Atomic long came[4], did[8]; _Atomic long done, lives, met[F_KINDS]; _Atomic u64 ns; double first; Bad bad[4000], known[8000]; } Shared;
static double real_s(void) { struct timespec t; __real_clock_gettime(CLOCK_MONOTONIC, &t); return (double)t.tv_sec + (double)t.tv_nsec / 1e9; }
static int by_what(const void *a, const void *b) { const Bad *x = a, *y = b; int c = strcmp(x->what, y->what); return c ? c : (x->seed > y->seed) - (x->seed < y->seed); }
static void plainly(char *s) { // so that the same mistake has the same words
    char *w = s;
    char last = 0; // what stood before, in the text as it was
    for (char *p = s; *p; p++) {
        const char ch = *p, was = last;
        last = ch;
        if (ch == '"' && !strncmp(p, "\"Letter ", 8)) { p += 11; w = stpcpy(w, "A letter"); continue; }
        if (ch == '"' && (!strncmp(p, "\"Nino ", 6) || !strncmp(p, "\"Meet ", 6)) && p[6] && p[7] == '"') { w = stpcpy(w, p[1] == 'N' ? "a card" : "a date"), p += 7; continue; }
        if (ch < '0' || ch > '9' || was == 't') { *w++ = ch; continue; } // ext4
        if (w == s || w[-1] != 'N') *w++ = 'N';
    }
    *w = 0;
    char *c = strstr(s, "as it is: "); if (c) c[8] = 0;
    c = strstr(s, "its word N, "); if (c) c[10] = 0;
}
static void table(Bad *v, int n) { // by what was wrong
    for (int i = 0; i < n; i++) plainly(v[i].what);
    qsort(v, (size_t)n, sizeof *v, by_what);
    for (int i = 0, k; i < n; i = k) {
        for (k = i; k < n && str_eq(v[k].what, v[i].what); k++) {}
        printf("%6d  %s\n        seed %llu%s%s%s\n", k - i, v[i].what, (unsigned long long)v[i].seed, v[i].at[0] ? " (" : "", v[i].at, v[i].at[0] ? ")" : "");
        for (int j = i + 1; j < MIN(k, i + 16); j++) printf("%s%llu%s", j == i + 1 ? "        also " : " ", (unsigned long long)v[j].seed, j + 1 == MIN(k, i + 16) ? "\n" : "");
    }
}
static int many(const u64 *seeds, u64 from, long n, int jobs, double seconds, long least) { // seconds 0: until all are done; else so long, and until there are so many
    Shared *sh = __real_mmap(NULL, sizeof *sh, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    const double start = real_s();
    pid_t kids[64];
    fflush(NULL);
    for (int j = 0; j < jobs; j++) if (!(kids[j] = fork())) {
        world_map();
        for (long i; (seconds <= 0 || real_s() - start < seconds || atomic_load(&sh->next) < least) && (i = atomic_fetch_add(&sh->next, 1)) < n;) {
            const u64 seed = seeds ? seeds[i] : from + (u64)i;
            run(seed, false);
            atomic_fetch_add(&sh->done, 1), atomic_fetch_add(&sh->lives, W->life), atomic_fetch_add(&sh->ns, (u64)(W->now - 1000 * SECOND));
            for (int k = 0; k < F_KINDS; k++) atomic_fetch_add(&sh->met[k], W->met[k]);
            for (int k = 0; k < 4; k++) atomic_fetch_add(&sh->came[k], W->came[k]);
            for (int k = 0; k < 8; k++) atomic_fetch_add(&sh->did[k], W->did[k]);
            if (W->knowns) { int b = atomic_fetch_add(&sh->knowns, 1); if (b < COUNT(sh->known)) sh->known[b].seed = seed, memcpy(sh->known[b].what, W->known_what, sizeof sh->known[b].what); }
            if (W->failed[0]) {
                int b = atomic_fetch_add(&sh->bads, 1);
                if (b < COUNT(sh->bad)) { sh->bad[b].seed = seed; snprintf(sh->bad[b].what, sizeof sh->bad[b].what, "%.299s", W->failed); snprintf(sh->bad[b].at, sizeof sh->bad[b].at, "%s", W->failed_at); if (!b) sh->first = real_s() - start; }
                if (getenv("SIM_FIRST")) atomic_store(&sh->next, n);
            }
        }
        _exit(0);
    }
    for (int j = 0; j < jobs; j++) waitpid(kids[j], NULL, 0);
    const double took = real_s() - start;
    struct rusage used;
    getrusage(RUSAGE_CHILDREN, &used);
    const double cpu = (double)(used.ru_utime.tv_sec + used.ru_stime.tv_sec) + (double)(used.ru_utime.tv_usec + used.ru_stime.tv_usec) / 1e6;
    printf("%ld seeds in %.1f s, %.0f a second with %d at once, %.0f ms of processor time each; %.0f hours of the simulated clock, %ld lives of the program\nletters: %ld arrived, %ld in doubt, %ld refused and said so, %ld still open\n", sh->done, took, (double)sh->done / took, jobs, cpu * 1000 / (double)sh->done, (double)sh->ns / 3.6e12, sh->lives, sh->came[0], sh->came[1], sh->came[2], sh->came[3]);
    printf("the person: Undo %ld, taken back otherwise %ld, sent again %ld, let be %ld; what came back was changed and sent %ld, sent as it was %ld; files taken out again %ld; opened from the message that it did not go %ld\n", sh->did[0], sh->did[1], sh->did[2], sh->did[3], sh->did[4], sh->did[5], sh->did[6], sh->did[7]);
    printf("met:");
    for (int k = 1; k < F_KINDS; k++) printf(" %s %ld%s", FAULTS[k], sh->met[k], k < F_KINDS - 1 ? "," : "\n");
    if (sh->knowns) { printf("%d did what is known (known.txt):\n", sh->knowns); table(sh->known, MIN(sh->knowns, COUNT(sh->known))); }
    if (sh->bads) { printf("%d of them broke a rule, the first after %.1f s:\n", sh->bads, sh->first); table(sh->bad, MIN(sh->bads, COUNT(sh->bad))); printf("FAILED: seed %llu: %s\n", (unsigned long long)sh->bad[0].seed, sh->bad[0].what); } // the gate shows this line
    return sh->bads ? 1 : 0;
}
static int list(const char *path, int jobs) { // seeds.txt: first those as they are, then those of each kind
    static const char *const KIND[] = {"", "files", "moves", "moves+encrypt", "moves+busy", "busy", "encrypt", "full", "full+files", "slow+files", "slow+encrypt", "busy+encrypt", "closes+encrypt", "cards", "events", "cards+busy", "events+busy", "cards+slow", "events+slow", "cards+full", "events+full"};
    Buf t = {0};
    static u64 v[COUNT(KIND)][1000];
    int n[COUNT(KIND)] = {0}, bad = 0;
    if (!read_file(path, &t)) die("cannot read %s", path);
    buf_ch(&t, 0);
    for (char *at = t.p, *line; (line = strsep(&at, "\n"));) {
        char what[16] = "";
        u64 seed = 0;
        if (sscanf(line, "%llu %15s", (unsigned long long *)&seed, what) < 1) continue;
        int k = COUNT(KIND) - 1;
        while (k && strcmp(what, KIND[k])) k--;
        if (n[k] < COUNT(v[0])) v[k][n[k]++] = seed;
    }
    for (int i = 0; i < COUNT(KIND); i++) {
        if (!n[i] && i > 12) continue;
        #define HAS(x) (strstr(KIND[i], x) != NULL)
        all_files = HAS("files"), all_moves = HAS("moves"), all_encrypt = HAS("encrypt"), all_busy = HAS("busy"), all_full = HAS("full"), all_slow = HAS("slow"), all_closes = HAS("closes"), all_cards = HAS("cards"), all_events = HAS("events");
        #undef HAS
        printf("%d seeds that are always run%s%s\n", n[i], i ? ": " : "", KIND[i]);
        bad |= many(v[i], 0, n[i], jobs, 0, 0);
    }
    printf("%s\n", bad ? "FAILED: one of the seeds that are always run" : "all of them went well");
    return bad;
}
static int sweep(u64 base, int jobs) {
    static u64 v[400000];
    long n = 0;
    run(sweep_seed(F_NONE, 0, 0, base), false);
    if (W->failed[0]) { printf("it goes wrong without any fault: %s\n", W->failed); return 1; }
    const int steps = MIN(W->effects - W->armed_at, COUNT(W->kinds) - 1);
    for (int at = 1; at <= steps; at++) {
        for (int a = 0; a < 3; a++) v[n++] = sweep_seed(F_KILL, a, at, base), v[n++] = sweep_seed(F_CUT, a, at, base);
        if (W->kinds[at] == 'd') for (int a = 1; a < 8; a += 3) v[n++] = sweep_seed(F_FULL, a, at, base);
        if (W->kinds[at] == 'r') for (int f = F_REQ_BEFORE; f < F_KINDS; f++) for (int a = 0; a < 8; a++) v[n++] = sweep_seed((Fault)f, a, at, base);
        v[n++] = sweep_seed(F_DOWN, 4, at, base);
    }
    printf("base %llu: %d effects after the arming, %ld runs\n", (unsigned long long)base, steps, n);
    return many(v, 0, n, jobs, 0, 0);
}
static void elsewhere(u64 seed) { // as on another machine, and by another start: whatever may come in from there is different
    char number[24], *argv[] = {(char *)"/proc/self/exe", number, NULL}, junk[3000];
    snprintf(number, sizeof number, "%llu", (unsigned long long)seed);
    memset(junk, 'x', sizeof junk - 1), junk[sizeof junk - 1] = 0;
    static const char *const names[] = {"SIM_FS", "SIM_ROT", "SIM_FILES", "SIM_ENCRYPT", "SIM_STRICT", "SIM_DIR", "SIM_PHOTOS", "SIM_SLOW", "SIM_MOVES", "SIM_FULL", "SIM_BUSY", "SIM_CHOICES", "SIM_AT", "SIM_CLOSES", "SIM_CARDS", "SIM_EVENTS"}; // these belong to the story
    char *env[COUNT(names) + 12], pair[COUNT(names)][400];
    int n = 0;
    for (int i = 0; i < COUNT(names); i++) if (given[i]) snprintf(pair[i], sizeof pair[i], "%s=%s", names[i], given[i]), env[n++] = pair[i];
    static const char *const other[] = {"HOME=/root", "LANG=ka_GE.UTF-8", "TZ=Asia/Tokyo", "FONTCONFIG_FILE=/nowhere.conf", "XDG_CACHE_HOME=/dev/null", "MALLOC_PERTURB_=77", "GLIBC_TUNABLES=glibc.cpu.hwcaps=-AVX2,-FMA,-AVX,-BMI2,-ERMS,-SSE4_2,-SSSE3"};
    for (int i = 0; i < COUNT(other); i++) env[n++] = (char *)other[i];
    env[n++] = junk, env[n] = NULL;
    setrlimit(RLIMIT_STACK, &(struct rlimit){64 << 20, RLIM_INFINITY});
    if (chdir("/")) die("no /");
    if (unshare(CLONE_NEWUSER | CLONE_NEWNS) || mount("/dev/shm", "/etc", NULL, MS_BIND, NULL)) fputs("again: the host's /etc cannot be hidden here, so nobody looks whether it comes in\n", stderr);
    execve(argv[0], argv, env);
    die("cannot start again");
}
static int again(u64 from, long n) { // the whole log, twice: here, and as if it were another machine
    long same = 0;
    u64 bytes = 0, all = 0;
    for (long i = 0; i < n; i++) {
        Buf text[2] = {0};
        for (int k = 0; k < 2; k++) {
            FILE *f = tmpfile();
            if (!f) die("no temporary file");
            fflush(stdout);
            pid_t p = fork();
            if (p < 0) die("no process left");
            if (!p) {
                dup2(fileno(f), 1);
                if (k) elsewhere(from + (u64)i);
                run(from + (u64)i, true);
                fflush(NULL);
                _exit(0);
            }
            int st;
            while (waitpid(p, &st, 0) < 0 && errno == EINTR) {}
            fseek(f, 0, SEEK_END);
            size_t size = (size_t)ftell(f);
            rewind(f);
            char *t = malloc(size + 1);
            if (fread(t, 1, size, f) != size) die("cannot read the log back");
            buf_add(&text[k], t, size);
            free(t), fclose(f);
        }
        const bool is = text[0].n && text[1].n >= text[0].n && !memcmp(text[0].p, text[1].p, text[0].n); // the other one says at the end how it went
        same += is, bytes += text[0].n;
        const char *steps = text[0].n > 120 ? memmem(text[0].p + text[0].n - 120, 120, " hash ", 6) : NULL; // of the steps: the words of a log may name an address in the program, and that depends on how it was linked
        if (!steps) die("no hash at the end of a log");
        all = hash_bytes(steps, 22, all);
        if (!is) printf("seed %llu is not the same twice\n", (unsigned long long)(from + (u64)i));
        buf_free(&text[0]), buf_free(&text[1]);
    }
    printf("%ld of %ld seeds gave the same log twice, byte for byte, %.1f MB of it\n", same, n, (double)bytes / 1e6);
    printf("their number: %016llx. The same sources give the same one on every machine\n", (unsigned long long)all);
    return same != n;
}

int main(int argc, char **argv) {
    if (!(personality(0xffffffff) & ADDR_NO_RANDOMIZE)) { // the same addresses in every run
        personality(ADDR_NO_RANDOMIZE);
        execv("/proc/self/exe", argv);
        die("cannot start again without random addresses");
    }
    const char *first = getenv("SIM_FIRST"), *dir = tests_dir();
    const bool strict = getenv("SIM_STRICT");
    const char *fs = getenv("SIM_FS"); // only power cuts of this file system: ext4, btrfs or POSIX
    for (int i = 0; fs && i < FS_COUNT; i++) if (str_eq(fs, FS_NAMES[i])) only_fs = i + 1;
    all_rot = getenv("SIM_ROT"), all_files = getenv("SIM_FILES"), all_encrypt = getenv("SIM_ENCRYPT"), all_photos = getenv("SIM_PHOTOS"), all_slow = getenv("SIM_SLOW"), all_moves = getenv("SIM_MOVES"), all_full = getenv("SIM_FULL"), all_busy = getenv("SIM_BUSY");
    given[0] = fs, given[1] = getenv("SIM_ROT"), given[2] = getenv("SIM_FILES"), given[3] = getenv("SIM_ENCRYPT"), given[4] = getenv("SIM_STRICT"), given[5] = getenv("SIM_DIR"), given[6] = getenv("SIM_PHOTOS"), given[7] = getenv("SIM_SLOW"), given[8] = getenv("SIM_MOVES"), given[9] = getenv("SIM_FULL"), given[10] = getenv("SIM_BUSY");
    given[11] = getenv("SIM_CHOICES"), given[12] = getenv("SIM_AT"), all_at = !given[12] ? 0 : str_eq(given[12], "sent") ? 1 : str_eq(given[12], "back") ? 2 : str_eq(given[12], "gone") ? 3 : str_eq(given[12], "still") ? 4 : str_eq(given[12], "off") ? 5 : 0, all_choices = given[11];
    given[13] = getenv("SIM_CLOSES"), all_closes = given[13];
    given[14] = getenv("SIM_CARDS"), all_cards = given[14], given[15] = getenv("SIM_EVENTS"), all_events = given[15];
    if (fs && !only_fs) return fputs("SIM_FS: ext4, btrfs or POSIX\n", stderr), 2;
    static char *env[] = {(char *)"HOME=/home/sim", (char *)"XDG_CONFIG_HOME=/home/sim/config", (char *)"XDG_DATA_HOME=/home/sim/data", (char *)"XDG_CACHE_HOME=/home/sim/cache", (char *)"XDG_RUNTIME_DIR=/home/sim/run",
                          (char *)"FOSTA_HOME_OK=1", (char *)"LANG=C.UTF-8", (char *)"TZ=UTC0", (char *)"PATH=/none", NULL, NULL, NULL};
    int n = 9;
    if (first) env[n++] = (char *)"SIM_FIRST=1";
    if (getenv("SIM_LOUD")) env[n++] = (char *)"SIM_LOUD=1";
    environ = env;
    tzset();
    mallopt(M_ARENA_MAX, 1); // more of them look into /proc when they shrink
    if (argc < 2) return fputs("sim SEED | run FROM COUNT [JOBS] | for SECONDS FROM [JOBS [AT LEAST]] | list [JOBS] | sweep BASE [JOBS] | again FROM COUNT | self | serve PORT\n", stderr), 2;
    const char *a = argv[1];
    u64 x = argc > 2 ? strtoull(argv[2], NULL, 0) : 0;
    if (str_eq(a, "serve")) { world_map(); W->heap = (sizeof *W + 4095) & ~4095ull; W->armed_at = -1; server_new(); W->server->style = argc > 3 ? atoi(argv[3]) : 1; return serve_port((int)x); }
    if (!strict) { Buf b = {0}; buf_fmt(&b, "%s/known.txt", dir); Buf t = {0}; if (read_file(b.p, &t)) known_text = t.p; } // SIM_STRICT=1: they count like all others
    if (str_eq(a, "prepare")) { world_map(); prepare(); printf("%zu bytes of world\n", kept_n); return 0; }
    prepare();
    if (str_eq(a, "run")) return many(NULL, x, argc > 3 ? atol(argv[3]) : 1000, argc > 4 ? atoi(argv[4]) : 4, 0, 0);
    if (str_eq(a, "for")) { const u64 from = argc > 3 ? strtoull(argv[3], NULL, 0) : 1; printf("seeds from %llu on\n", (unsigned long long)from); return many(NULL, from, 1 << 30, argc > 4 ? atoi(argv[4]) : 4, (double)x, argc > 5 ? atol(argv[5]) : 0); }
    if (str_eq(a, "list")) { Buf b = {0}; buf_fmt(&b, "%s/seeds.txt", dir); return list(b.p, argc > 2 ? atoi(argv[2]) : 4); }
    if (str_eq(a, "sweep")) return sweep(x, argc > 3 ? atoi(argv[3]) : 4);
    if (str_eq(a, "again")) return again(x, argc > 3 ? atol(argv[3]) : 20);
    if (str_eq(a, "self")) return self_test();
    run(strtoull(a, NULL, 0), true);
    printf("%s%s%s%s\n", W->failed[0] ? "WRONG: " : "well", W->failed, W->failed[0] ? ", at " : "", W->failed_at);
    return W->failed[0] != 0;
}
