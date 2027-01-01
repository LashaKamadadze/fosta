// uses: base/base.c base/loop.c crypto/hash.c crypto/aead.c draw/image.c draw/inflate.c sys/wire.c sys/conn.c sys/bus.c sys/notify.c sys/tray.c sys/dh.c sys/tpm.c sys/secret.c sys/uri.c sys/nodump.c sys/portal.c sys/instance.c sys/events.c sys/keyring.c sys/a11y.c sys/self.c sys/box.c sys/box_lock.c
// The desktop side against a private bus with a mock desktop (tests/sys_mock.py).
// What is not installed is skipped and says so; `tests/sys_env.sh make T=sys test-one` brings everything.
//   SYS_PYTHON   a python with dbus-next      SYS_KEYRING  gnome-keyring-daemon
//   SYS_SECRET_TOOL  libsecret's secret-tool  SYS_SWTPM    a software TPM
#include "sys_help.h"
#include "sys/a11y.h"
#include "sys/parts.h"
#include "sys/sys.h"
#include "sys/tpm.h"
#include <limits.h>
#include <poll.h>
#include <pthread.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/un.h>

static const char *self;
static char script[PATH_MAX]; // sys_mock.py

// ── Asking the mock ─────────────────────────────────────────────
static char *answer;
static void answered(Bus *b, const Msg *r, void *user) {
    (void)b; (void)user;
    const char *s = "no answer";
    Rd rd = msg_read(r);
    rd_get(&rd, "s", &s);
    answer = xstrdup(s);
}
static const char *ask(const char *fmt, ...) PRINTF(1, 2);
static const char *ask(const char *fmt, ...) {
    static Buf old[4];
    static int at;
    char what[2000];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(what, sizeof what, fmt, ap);
    va_end(ap);
    Msg *m = msg_call("test.Mock", "/test", "test.Mock", "Ask");
    msg_put(m, "s", what);
    answer = NULL;
    bus_call(bus_session(), m, STEADY, answered, NULL);
    COMES(answer);
    Buf *b = &old[at++ & 3];
    buf_free(b);
    buf_str(b, answer ? answer : "no answer");
    free(answer);
    return b->p;
}
static void expect(int line, const char *got, const char *want) {
    if (!strcmp(got, want)) return;
    bad++;
    printf("line %d: got  %s\n         want %s\n", line, got, want);
}
#define IS(got, want) expect(__LINE__, got, want)

// ── What the callbacks saw ──────────────────────────────────────
static struct { int n; char a[300], b[300], c[300]; void *user; int number; } saw;
static void put(char out[300], const char *s) { snprintf(out, 300, "%s", s ? s : "(null)"); }
static void on_note(const char *action, const char *token, const char *reply, void *user) {
    saw.n++;
    put(saw.a, action); put(saw.b, token); put(saw.c, reply);
    saw.user = user;
}
static void on_files(char **paths, int n, void *user) {
    saw.n++;
    saw.number = n;
    saw.user = user;
    put(saw.a, n > 0 ? paths[0] : NULL);
    put(saw.b, n > 1 ? paths[1] : NULL);
}
static void on_path(const char *p, void *user) { saw.n++; put(saw.a, p); saw.user = user; }
static void on_args(int argc, char **argv, const char *token, void *user) {
    (void)user;
    saw.n++;
    saw.number = argc;
    Buf b = {0};
    for (int i = 0; i < argc; i++) buf_fmt(&b, "%s%s", i ? "|" : "", argv[i]);
    OK(!argv[argc]);
    put(saw.a, b.p);
    put(saw.b, token);
    buf_free(&b);
}
static void on_scheme(int s, void *user) { (void)user; saw.n++; saw.number = s; }
static void on_item(int id, void *user) { (void)user; saw.n++; saw.number = id; }
static void on_activate(const char *token, void *user) { (void)user; saw.n++; put(saw.a, token); }
static void on_thing(void *user) { ++*(int *)user; }
static const char *slurp(const char *path) {
    static Buf b;
    buf_free(&b);
    buf_str(&b, "");
    read_file(path, &b);
    return b.p;
}

// ── Without a bus ───────────────────────────────────────────────
static int second(const char *a, const char *b, const char *token) { // the exit code of another copy of us
    pid_t p = fork();
    if (!p) {
        if (token) setenv("XDG_ACTIVATION_TOKEN", token, 1);
        execl(self, "fosta", "--second", a, b, (char *)NULL);
        _exit(99);
    }
    int st = 0;
    if (!COMES(waitpid(p, &st, WNOHANG))) kill(p, SIGKILL), waitpid(p, &st, 0);
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}
static void test_opening(void) { // what is let through; everything goes to a false xdg-open here
    write_text(in_tmp("xdg-open"), "#!/bin/sh\nprintf '%s|%s|%s\\n' \"$#\" \"$1\" \"$XDG_ACTIVATION_TOKEN\" >> \"$XDG_RUNTIME_DIR/opened\"\n", 0755);
    const char *log = strdup(in_tmp("run/opened"));
    static const char *const refused[] = {"file:///etc/passwd", "javascript:alert(1)", "/etc/passwd", "ftp://a/b", "https://", "http:/x", "-h", "", "data:text/html,x",
        "https://a/\nb", "mailtox:a", "vscode://x"};
    for (int i = 0; i < COUNT(refused); i++) open_uri(refused[i], "t");
    open_uri(NULL, NULL);
    open_uri("HTTPS://example.org/a b?q=\"x\"&y='$(touch /tmp/no)'`id`;é", "tok-1");
    UNTIL(strchr(slurp(log), '\n'));
    IS(slurp(log), "1|HTTPS://example.org/a%20b?q=%22x%22&y='$(touch%20/tmp/no)'%60id%60;%C3%A9|tok-1\n");
    unlink(log);
    open_uri("mailto:a@b.c?subject=x", NULL);
    UNTIL(strchr(slurp(log), '\n'));
    IS(slurp(log), "1|mailto:a@b.c?subject=x|\n");
    unlink(log);
    write_text(in_tmp("home/letter.txt"), "hello", 0600);
    write_text(in_tmp("home/virus.desktop"), "[Desktop Entry]", 0600);
    write_text(in_tmp("home/tool.txt"), "#!/bin/sh", 0700);
    open_path(in_tmp("home/letter.txt"));
    UNTIL(strchr(slurp(log), '\n'));
    char want[400];
    snprintf(want, sizeof want, "1|%s|\n", in_tmp("home/letter.txt"));
    IS(slurp(log), want);
    snprintf(want, sizeof want, "1|%s|\n", in_tmp("home"));
    static const char *const risky[] = {"home/virus.desktop", "home/tool.txt"};
    for (int i = 0; i < COUNT(risky); i++) {
        unlink(log);
        open_path(in_tmp(risky[i]));
        UNTIL(strchr(slurp(log), '\n'));
        IS(slurp(log), want);
    }
    unlink(log);
    open_path("/nonexistent");
    open_path(NULL);
    free((char *)log);
}
static void test_spawn(void) { // a program we start gets signals as usual, though we ignore SIGPIPE, and a session of its own
    void (*was)(int) = signal(SIGPIPE, SIG_IGN);
    char *argv[] = {"sh", "-c", "read -r _ _ _ _ _ session _ < /proc/self/stat; [ \"$session\" = $$ ] && grep SigIgn /proc/self/status > \"$XDG_RUNTIME_DIR/ignored.part\" && mv \"$XDG_RUNTIME_DIR/ignored.part\" \"$XDG_RUNTIME_DIR/ignored\"", NULL};
    OK(sys_spawn(argv, NULL));
    UNTIL(!access(in_tmp("run/ignored"), F_OK));
    Buf b = {0};
    OK(read_file(in_tmp("run/ignored"), &b) && strstr(b.p, "0000000000000000"));
    buf_free(&b);
    OK(!sys_spawn((char *[]){"no-such-program-here", NULL}, NULL));
    signal(SIGPIPE, was);
}
static void test_dialogs_alone(void) {
    char want[400];
    saw.n = 0;
    portal_open_files(true, on_files, &saw);
    OK(!saw.n); // never from inside the call
    UNTIL(saw.n == 1);
    OK(saw.number == -1 && saw.user == &saw);
    write_text(in_tmp("config/user-dirs.dirs"), "# x\nXDG_DESKTOP_DIR=\"$HOME/Desk\"\nXDG_DOWNLOAD_DIR=\"$HOME/Got \\\"it\\\"\"\n", 0600);
    static const char *const names[][2] = {{"report.pdf", "report.pdf"}, {"report.pdf", "report (1).pdf"}, {"../../.bashrc", "_.._.bashrc"}, {".hidden", "hidden"}, {"", "file"},
        {NULL, "file (1)"}, {"exe\xE2\x80\xAE" "fdp.a", "exefdp.a"}, {"a/b\\c\n.txt", "a_b_c.txt"}, {"x. ", "x"}};
    for (int i = 0; i < COUNT(names); i++) {
        saw.n = 0;
        portal_save_file(names[i][0], on_path, NULL);
        UNTIL(saw.n == 1);
        snprintf(want, sizeof want, "%s/%s", in_tmp("home/Got \"it\""), names[i][1]);
        IS(saw.a, want);
        write_text(saw.a, "x", 0600);
    }
    saw.n = 0;
    portal_choose_folder(on_path, NULL);
    UNTIL(saw.n == 1);
    IS(saw.a, in_tmp("home/Got \"it\""));
    unlink(in_tmp("config/user-dirs.dirs"));
}
static void test_no_dumps(void) {
    struct rlimit was, is;
    char filter[32];
    snprintf(filter, sizeof filter, "%s", slurp("/proc/self/coredump_filter"));
    OK(!getrlimit(RLIMIT_CORE, &was));
    setenv("FOSTA_DEBUG", "1", 1);
    sys_no_dumps();
    IS(slurp("/proc/self/coredump_filter"), filter);
    unsetenv("FOSTA_DEBUG");
    sys_no_dumps();
    sys_no_dumps();
    IS(slurp("/proc/self/coredump_filter"), "00000000\n");
    OK(!getrlimit(RLIMIT_CORE, &is) && is.rlim_cur == 0 && is.rlim_max == was.rlim_max);
    pid_t p = fork();
    if (!p) { pause(); _exit(0); }
    dumps_as_before(p);
    char path[64];
    snprintf(path, sizeof path, "/proc/%d/coredump_filter", (int)p);
    IS(slurp(path), filter);
    OK(!prlimit(p, RLIMIT_CORE, NULL, &is) && is.rlim_cur == was.rlim_cur);
    kill(p, SIGKILL);
    waitpid(p, NULL, 0);
}
static void test_uris(void) {
    char *p;
    IS((p = uri_to_path("file:///a%20b/%E1%83%90"), p), "/a b/ა"); free(p);
    IS((p = uri_to_path("file://localhost/x"), p), "/x"); free(p);
    OK(!uri_to_path("file://elsewhere/x") && !uri_to_path("http:///x") && !uri_to_path("file:///a%00b") && !uri_to_path("file:///a%zz") && !uri_to_path("file:///a%2") && !uri_to_path("file:"));
    IS((p = path_to_uri("/a b/%ა"), p), "file:///a%20b/%25%E1%83%90"); free(p);
}
static void test_autostart(void) {
    OK(!autostart_get());
    autostart_set(true, true);
    OK(autostart_get());
    const char *s = slurp(in_tmp("config/autostart/" APP_ID ".desktop"));
    OK(strstr(s, "[Desktop Entry]\n") && strstr(s, "\nExec=") && strstr(s, " --hidden\n"));
    autostart_set(true, false);
    OK(autostart_get() && !strstr(slurp(in_tmp("config/autostart/" APP_ID ".desktop")), "--hidden"));
    write_text(in_tmp("config/autostart/" APP_ID ".desktop"), "[Desktop Entry]\nExec=fosta\nHidden=true\n", 0600);
    OK(!autostart_get());
    autostart_set(false, false);
    OK(!autostart_get() && access(in_tmp("config/autostart/" APP_ID ".desktop"), F_OK));
}
static void test_instance(bool bus) {
    char want[700], *argv[] = {"fosta", NULL};
    OK(single_instance(1, argv, on_args, NULL));
    saw.n = 0;
    OK(!chdir(in_tmp("home")));
    OK(second("letter.txt", "mailto:x@y.z?subject=გამარჯობა", "tok 2") == 10);
    UNTIL(saw.n == 1);
    snprintf(want, sizeof want, "fosta|%s|mailto:x@y.z?subject=გამარჯობა", in_tmp("home/letter.txt"));
    IS(saw.a, want);
    IS(saw.b, "tok 2");
    OK(second("--compose", "", NULL) == 10);
    UNTIL(saw.n == 2);
    IS(saw.a, "fosta|--compose|");
    IS(saw.b, "(null)");
    OK(second("file:///a%20b/%E1%83%90.eml", "http://x/%20", NULL) == 10);
    UNTIL(saw.n == 3);
    IS(saw.a, "fosta|/a b/ა.eml|http://x/%20");
    if (bus) return;
    // Garbage at the socket
    struct sockaddr_un a = {.sun_family = AF_UNIX};
    snprintf(a.sun_path, sizeof a.sun_path, "%.60s/run/" APP_ID ".sock", tmp);
    static const char *const junk[] = {"", "\1", "\377\377\377\377zz", "\3\0\0\0abc", "\1\0\0\0\0", "\2\0\0\0\0\0more"};
    static const size_t size[] = {0, 1, 6, 7, 5, 10};
    for (int i = 0; i < COUNT(junk); i++) {
        int fd = socket(AF_UNIX, SOCK_STREAM, 0);
        OK(!connect(fd, (struct sockaddr *)&a, sizeof a) && write(fd, junk[i], size[i]) == (ssize_t)size[i]);
        for (int k = 0; k < 5; k++) loop_step(0.01);
        close(fd);
        for (int k = 0; k < 5; k++) loop_step(0.01);
    }
    OK(saw.n <= 4 && second("--again", "x", NULL) == 10);
    IS(saw.a, "fosta|--again|x");
}

// ── Secrets ─────────────────────────────────────────────────────
static void check_get(int line, const char *account, const char *kind, const char *want) {
    char *v = secret_get(account, kind);
    if (!str_eq(v, want) || !v != !want) bad++, printf("line %d: secret is %s, not %s\n", line, v ? v : "absent", want ? want : "absent");
    free(v);
}
#define SECRET(account, kind, want) check_get(__LINE__, account, kind, want)
static void check_read(int line, const char *account, const char *kind, SecretStatus want, const char *reason) {
    SecretStatus is;
    char *v = secret_read(account, kind, &is), said[400];
    snprintf(said, sizeof said, "%s", secret_why());
    if (is != want || !v != (want != SECRET_READ) || !strstr(said, reason) || (!*reason && *said)) bad++, printf("line %d: status %d, not %d; \"%s\"\n", line, is, want, said);
    free(v);
}
#define STATUS(account, kind, want, reason) check_read(__LINE__, account, kind, want, reason)
static void test_secret_calls(void) {
    char *big = xmalloc(5001);
    memset(big, 'k', 5000);
    big[5000] = 0;
    SECRET("a@b.c", "password", NULL);
    OK(secret_set("a@b.c", "password", "hunter2 ღია"));
    OK(secret_set("a@b.c", "token", big));
    OK(secret_set("d@e.f", "password", ""));
    SECRET("a@b.c", "password", "hunter2 ღია");
    SECRET("a@b.c", "token", big);
    SECRET("d@e.f", "password", "");
    SECRET("d@e.f", "token", NULL);
    STATUS("d@e.f", "token", SECRET_ABSENT, "");
    STATUS("d@e.f", "password", SECRET_READ, "");
    OK(secret_where("d@e.f", "password") == secret_store() && secret_where("d@e.f", "token") == SECRET_NOWHERE);
    OK(secret_set("a@b.c", "password", "changed"));
    SECRET("a@b.c", "password", "changed");
    secret_del("a@b.c", "token");
    secret_del("a@b.c", "nothing");
    SECRET("a@b.c", "token", NULL);
    SECRET("a@b.c", "password", "changed");
    free(big);
}
// The demo has a place of its own: nothing of it reaches the keyring or the person's file, and a thread that began there ends there
static void *of_the_demo(void *here) { dirs_stay(here); return (void *)(intptr_t)secret_set("late", "k", "of the demo"); }
static void test_apart(void) {
    OK(secret_set("mine", "k", "real"));
    char own[1024], *where = xstrdup(dir_data());
    dirs_apart(in_tmp("apart"));
    dir_own(own, DIR_DATA);
    OK(str_eq(own, where) && !str_eq(dir_data(), where) && str_starts(dir_data(), tmp) && str_starts(dir_config(), tmp) && str_starts(dir_cache(), tmp));
    SECRET("mine", "k", NULL);
    OK(secret_store() == SECRET_FILE && secret_set("mine", "k", "made up") && !secret_can_migrate());
    SECRET("mine", "k", "made up");
    secret_del("mine", "k");
    SECRET("mine", "k", NULL);
    autostart_set(true, false);
    OK(autostart_get());
    const void *here = dirs_here();
    dirs_apart(NULL);
    OK(!autostart_get() && !dirs_here() && str_eq(dir_data(), where));
    pthread_t t;
    void *ok = NULL;
    OK(!pthread_create(&t, NULL, of_the_demo, (void *)here) && !pthread_join(t, &ok) && ok);
    SECRET("late", "k", NULL);
    SECRET("mine", "k", "real");
    secret_del("mine", "k");
    free(where);
}
static void *many(void *user) {
    char name[32], v[32];
    for (int i = 0; i < 10; i++) {
        snprintf(name, sizeof name, "%s%d", (char *)user, i);
        snprintf(v, sizeof v, "v%.20s", name);
        if (!secret_set(name, "k", v)) __atomic_add_fetch(&bad, 1, __ATOMIC_SEQ_CST);
        char *got = secret_get(name, "k");
        if (!str_eq(got, v)) __atomic_add_fetch(&bad, 1, __ATOMIC_SEQ_CST);
        free(got);
        secret_del(name, "k");
    }
    return NULL;
}
static void test_threads(void) {
    pthread_t t[4];
    static char *const names[] = {"p", "q", "r", "s"};
    int before = bad;
    for (int i = 0; i < 4; i++) pthread_create(&t[i], NULL, many, names[i]);
    for (int i = 0; i < 4; i++) pthread_join(t[i], NULL);
    OK(bad == before);
}
static pid_t start_tpm(void) {
    static char path[200];
    char state[300], server[300];
    snprintf(path, sizeof path, "%s", in_tmp("tpm.sock"));
    unlink(path);
    make_dirs(in_tmp("tpm"));
    snprintf(state, sizeof state, "dir=%s", in_tmp("tpm"));
    snprintf(server, sizeof server, "type=unixio,path=%s", path);
    pid_t p = start((char *[]){getenv("SYS_SWTPM"), "socket", "--tpm2", "--tpmstate", state, "--server", server, "--flags", "not-need-init,startup-clear", NULL}, in_tmp("tpm.log"));
    OK(HAPPENS(listens(path)));
    secret_tpm_path = path;
    setenv("TEST_TPM", path, 1);
    return p;
}
static void stop_tpm(pid_t *p) { // it does not mind being asked
    kill(*p, SIGKILL);
    stop(p);
}
// The disk: what was brought to it for certain, in which order, and what goes wrong there
static bool disk_full, watch;
static int folder_no; // errno of a folder that cannot be brought to the disk
static char order[600];
ssize_t write(int fd, const void *p, size_t n) {
    struct stat st;
    if (disk_full && !fstat(fd, &st) && S_ISREG(st.st_mode)) { errno = ENOSPC; return -1; }
    return syscall(SYS_write, fd, p, n);
}
int fsync(int fd) {
    char at[40], is[300] = "";
    struct stat st;
    if (folder_no && !fstat(fd, &st) && S_ISDIR(st.st_mode)) { errno = folder_no; return -1; }
    snprintf(at, sizeof at, "/proc/self/fd/%d", fd);
    if (watch && readlink(at, is, sizeof is - 1) > 0) {
        const char *name = strrchr(is, '/');
        size_t had = strlen(order);
        snprintf(order + had, sizeof order - had, "%.*s%s ", (int)strcspn(name, "."), name, !access(in_tmp("data/fosta/secrets/store"), F_OK) ? "+" : "-"); // +: it has its name already
    }
    return (int)syscall(SYS_fsync, fd);
}
// Somebody else in the same folder at the same moment, and file systems that cannot do everything
static bool no_locks;
static const char *stays; // a file that nobody can delete
int unlink(const char *path) { if (stays && !strcmp(path, stays)) { errno = EPERM; return -1; } return (int)syscall(SYS_unlinkat, AT_FDCWD, path, 0); }
static enum { LINKS, LINK_TAKEN, NO_LINKS, NO_LINKS_TAKEN } links; // taken: another process gets the name first, once
static const char rival[] = "what another process has put there";
int flock(int fd, int how) { if (no_locks) { errno = ENOLCK; return -1; } return (int)syscall(SYS_flock, fd, how); }
int link(const char *from, const char *to) {
    const bool taken = links == LINK_TAKEN || links == NO_LINKS_TAKEN, none = links == NO_LINKS || links == NO_LINKS_TAKEN;
    if (taken) write_file(to, rival, sizeof rival, 0600), links = links == LINK_TAKEN ? LINKS : NO_LINKS;
    if (none) { errno = EPERM; return -1; }
    return (int)syscall(SYS_linkat, AT_FDCWD, from, AT_FDCWD, to, 0);
}
static bool holds(const char *path, const char *what, size_t n) { Buf b = {0}; bool is = read_file(path, &b) && b.n == n && !memcmp(b.p, what, n); buf_free(&b); return is; }
static void test_beside_others(const char *store) { // two processes, and what is there already
    char name[60];
    // Nobody writes without the lock, and says so
    Buf was = {0};
    read_file(store, &was);
    no_locks = true;
    OK(!secret_set("unlocked", "k", "v") && strstr(secret_why(), "could not be written"));
    OK(!secret_migrate() && *secret_why());
    no_locks = false;
    char lock[300];
    snprintf(lock, sizeof lock, "%s", in_tmp("data/fosta/secrets/lock"));
    OK(!unlink(lock) && !mkdir(lock, 0700)); // one that cannot be opened
    OK(!secret_set("unlocked", "k", "v") && strstr(secret_why(), "could not be written"));
    OK(holds(store, was.p, was.n));
    OK(!rmdir(lock));
    buf_free(&was);
    // With it, both have what they have saved
    fflush(stdout);
    pid_t p[2];
    for (int i = 0; i < 2; i++) if (!(p[i] = fork())) {
        bool ok = true;
        for (int k = 0; k < 15; k++) snprintf(name, sizeof name, "both-%d-%d", i, k), ok &= secret_set(name, "k", name);
        _exit(!ok);
    }
    for (int i = 0; i < 2; i++) { int st = 1; OK(p[i] > 0 && waitpid(p[i], &st, 0) == p[i] && !st); }
    for (int i = 0; i < 2; i++) for (int k = 0; k < 15; k++) snprintf(name, sizeof name, "both-%d-%d", i, k), SECRET(name, "k", name);
    // A key that both make at the same moment is one key for both, and it is the one that stands there
    for (int round = 0; round < 10; round++) {
        int go[2], back[2];
        char name_[20], got[2][20] = {"", ""};
        snprintf(name_, sizeof name_, "made-%d", round);
        OK(!pipe(go) && !pipe(back));
        for (int i = 0; i < 2; i++) if (!(p[i] = fork())) {
            char mine[20] = "", *stands = NULL;
            snprintf(mine, sizeof mine, "key %d of %d", round, i);
            close(go[1]);
            if (read(go[0], mine + 19, 1)) {} // both at once
            char say[20] = "none";
            if (secret_make(name_, "key", mine, &stands)) snprintf(say, sizeof say, "%s", stands);
            _exit(write(back[1], say, 20) != 20);
        }
        close(go[0]), close(go[1]), close(back[1]);
        for (int i = 0; i < 2; i++) OK(read(back[0], got[i], 20) == 20 && waitpid(p[i], NULL, 0) == p[i]);
        close(back[0]);
        OK(!strcmp(got[0], got[1]) && strcmp(got[0], "none"));
        SECRET(name_, "key", got[0]);
    }
    // A name for a copy that is taken in the same moment stays with whoever has taken it
    read_file(store, &was);
    int next = 121;
    for (int how = LINK_TAKEN; how <= NO_LINKS_TAKEN; how++) {
        char lost[80];
        snprintf(lost, sizeof lost, "FOSTASEC that nobody can read, number %d", how);
        write_file(store, lost, strlen(lost), 0600);
        links = how;
        OK(secret_begin_anew() == ANEW_DONE && secret_set("other", "k", "v"));
        links = LINKS;
        if (how != NO_LINKS) snprintf(name, sizeof name, "data/fosta/secrets/store.unreadable.%d", next++), OK(holds(in_tmp(name), rival, sizeof rival));
        snprintf(name, sizeof name, "data/fosta/secrets/store.unreadable.%d", next++), OK(holds(in_tmp(name), lost, strlen(lost)));
    }
    write_file(store, was.p, was.n, 0600);
    buf_free(&was);
}
static void test_file(void) {
    const char *store = strdup(in_tmp("data/fosta/secrets/store"));
    struct stat st;
    OK(secret_store() == SECRET_FILE);
    disk_full = true; // no room: it says so, and not only in words (564)
    OK(!secret_set("cache", "key", "one") && secret_full() && *secret_why());
    disk_full = false;
    OK(!secret_get("cache", "key") && !secret_full());
    watch = true; // the file, then its name, then the folder it is in: whatever is sealed with this key comes after (565)
    OK(secret_set("cache", "key", "one") && !secret_full());
    watch = false;
    IS(order, "/store- /secrets+ /fosta+ /latest+ /secrets+ "); // and after that the note of where the newest one is
    folder_no = EIO; // its name is not certain: that counts as not kept
    OK(!secret_set("cache", "key", "two") && !secret_full() && *secret_why());
    folder_no = EINVAL; // a file system that cannot do this with folders
    OK(secret_set("cache", "key", "three"));
    folder_no = 0;
    secret_del("cache", "key");
    test_secret_calls();
    test_threads();
    OK(!stat(store, &st) && (st.st_mode & 0777) == 0600);
    OK(!stat(in_tmp("data/fosta/secrets"), &st) && (st.st_mode & 0777) == 0700);
    Buf f = {0};
    read_file(store, &f);
    OK(f.p && f.n > 54 && !memmem(f.p, f.n, "changed", 7) && !memmem(f.p, f.n, "a@b.c", 5));
    OK(secret_unlocked());
    OK(!secret_can_migrate() && !secret_migrate() && strstr(secret_why(), "no keyring"));
    OK(secret_guard() == GUARD_DISK_ONLY);
    // Every damaged byte is noticed; what cannot be read is kept, not overwritten
    for (size_t i = 0; i < f.n; i++) {
        f.p[i] ^= 1;
        write_file(store, f.p, f.n, 0600);
        char *v = secret_get("a@b.c", "password");
        OK(!v);
        free(v);
        if (i == 9 && f.p[i] == 'T') bad++;
        f.p[i] ^= 1;
    }
    Buf torn = {0};
    for (size_t n = 0; n < f.n; n += 7) { // empty as well: that is not "none"
        write_file(store, f.p, n, 0600);
        SECRET("a@b.c", "password", NULL);
    }
    // What does not open stays where it is, and nothing is saved, until the person says so
    read_file(store, &torn);
    STATUS("a@b.c", "password", SECRET_LATER, "damaged");
    OK(!secret_set("new", "k", "v") && strstr(secret_why(), "damaged") && secret_file_shut() && secret_file_stuck() && holds(store, torn.p, torn.n));
    OK(secret_begin_anew() == ANEW_DONE && !secret_file_stuck() && secret_begin_anew() == ANEW_NO_NEED);
    STATUS("a@b.c", "password", SECRET_ABSENT, "");
    OK(secret_set("new", "k", "v"));
    SECRET("new", "k", "v");
    OK(holds(in_tmp("data/fosta/secrets/store.unreadable"), torn.p, torn.n));
    buf_free(&torn);
    write_file(store, "FOSTASEC broken", 15, 0600); // a second one does not take the first one's place
    OK(secret_begin_anew() == ANEW_DONE && secret_set("new", "k", "v"));
    OK(!access(in_tmp("data/fosta/secrets/store.unreadable.1"), F_OK));
    // However many there are, and also when the new one then cannot be written: what cannot be read is there to the byte, and that it was not saved is said
    char name[60];
    for (int i = 2; i < 120; i++) { snprintf(name, sizeof name, "data/fosta/secrets/store.unreadable.%d", i); write_file(in_tmp(name), name, strlen(name), 0600); }
    static const char lost[] = "FOSTASEC and all that somebody else had in it, a little longer than the others";
    write_file(store, lost, sizeof lost, 0600);
    for (int i = 0; i < 3; i++) { // it cannot be kept, or it is not certain that it has gone: then all is as it was
        folder_no = EIO;
        OK(secret_begin_anew() == ANEW_FAILED && *secret_why());
        folder_no = 0;
        OK(holds(store, lost, sizeof lost));
    }
    OK(secret_begin_anew() == ANEW_DONE && secret_set("other", "k", "v"));
    SECRET("other", "k", "v");
    Buf aside = {0};
    OK(read_file(in_tmp("data/fosta/secrets/store.unreadable.120"), &aside) && aside.n == sizeof lost && !memcmp(aside.p, lost, aside.n));
    OK(access(in_tmp("data/fosta/secrets/store.unreadable.121"), F_OK)); // once, not at every try
    buf_free(&aside);
    // More than would be read again is not written, and what was there stays
    char *large = xmalloc(2300000);
    memset(large, 'x', 2299999), large[2299999] = 0;
    OK(secret_set("large", "k", large));
    OK(!secret_set("larger", "k", large) && strstr(secret_why(), "could not be written"));
    SECRET("other", "k", "v");
    SECRET("large", "k", large);
    SECRET("larger", "k", NULL);
    free(large);
    secret_del("large", "k");
    test_beside_others(store);
    chmod(store, 0);
    if (getuid()) STATUS("other", "k", SECRET_LATER, "cannot be read");
    chmod(store, 0600);
    write_file(store, f.p, f.n, 0644), unlink(in_tmp("data/fosta/secrets/latest")); // the folder as it was before the new beginnings: after them what is in this file counts as given up
    SECRET("a@b.c", "password", "changed");
    OK(!stat(store, &st) && (st.st_mode & 0777) == 0600);
    buf_free(&f);
    // With a chip of its own
    if (getenv("SYS_SWTPM")) {
        u8 one[32] = {1}, two[32] = {2}, a[32], b[32], c[32];
        pid_t p = start_tpm();
        OK(tpm_derive(one, a) == TPM_OK);
        stop_tpm(&p);
        p = start_tpm(); // the same answer after the chip was started anew
        OK(tpm_derive(one, b) == TPM_OK && !memcmp(a, b, 32));
        stop_tpm(&p);
        p = start_tpm();
        OK(tpm_derive(two, c) == TPM_OK && memcmp(a, c, 32));
        stop_tpm(&p);
        unlink(store);
        p = start_tpm();
        OK(secret_set("chip", "k", "sealed"));
        stop_tpm(&p);
        OK(slurp(store)[9] == 'T');
        SECRET("chip", "k", "sealed");
        p = start_tpm();
        OK(second("--read-secret", "chip", NULL) == 12); // another process with the chip can read it
        stop_tpm(&p);
        OK(secret_guard() == GUARD_CHIP);
        OK(second("--read-secret", "chip", NULL) == 11); // without it, no
        // Nor is anything begun anew in silence, for it may be back tomorrow: only after a question, and then the old one is kept
        Buf sealed = {0};
        read_file(store, &sealed);
        OK(second("--no-chip", "", NULL) == 0);
        OK(holds(store, sealed.p, sealed.n));
        p = start_tpm();
        OK(second("--read-secret", "chip", NULL) == 12);
        OK(second("--anew", "", NULL) == (int)ANEW_NO_NEED && holds(store, sealed.p, sealed.n)); // the chip is there: nothing is begun anew
        stop_tpm(&p);
        OK(second("--anew", "", NULL) == 0 && access(store, F_OK));
        bool kept = false;
        for (int i = 0; i < 200 && !kept; i++) { char at_[60]; snprintf(at_, sizeof at_, i ? "data/fosta/secrets/store.unreadable.%d" : "data/fosta/secrets/store.unreadable", i); kept = holds(in_tmp(at_), sealed.p, sealed.n); }
        OK(kept);
        OK(second("--write-secret", "other", NULL) == 12);
        write_file(store, sealed.p, sealed.n, 0600);
        OK(second("--status", "chip", NULL) == 30 + SECRET_ABSENT); // given up, whether the old file is there again or not
        unlink(in_tmp("data/fosta/secrets/latest"));
        buf_free(&sealed);
        OK(second("--status", "chip", NULL) == 30 + SECRET_LATER);
        // A chip that hangs up without an answer: the file is left as it is
        int fd = socket(AF_UNIX, SOCK_STREAM, 0), status;
        struct sockaddr_un at = {.sun_family = AF_UNIX};
        snprintf(at.sun_path, sizeof at.sun_path, "%.60s/tpm.sock", tmp);
        unlink(at.sun_path);
        OK(!bind(fd, (struct sockaddr *)&at, sizeof at) && !listen(fd, 8));
        if (!(p = fork())) for (;;) close(accept(fd, NULL, NULL));
        close(fd);
        Buf before = {0}, after = {0};
        read_file(store, &before);
        OK(second("--write-secret", "other", NULL) == 11);
        OK(second("--status", "other", NULL) == 30 + SECRET_LATER); // it might be in there
        read_file(store, &after);
        OK(before.n == after.n && !memcmp(before.p, after.p, before.n));
        buf_free(&before);
        buf_free(&after);
        kill(p, SIGKILL);
        waitpid(p, &status, 0);
        secret_tpm_path = NULL;
    } else printf("skipped: no software TPM (SYS_SWTPM)\n");
    unlink(store);
    free((char *)store);
}
static void test_keyring(void) { // the real gnome-keyring, checked with libsecret's own tool
    const char *daemon = getenv("SYS_KEYRING"), *tool = getenv("SYS_SECRET_TOOL");
    if (!daemon) { printf("skipped: no gnome-keyring (SYS_KEYRING)\n"); return; }
    // First two in the file, to be moved over later
    OK(secret_set("moved@b.c", "password", "from the file") && secret_set("moved@b.c", "token", "t"));
    char cmd[600];
    write_text(in_tmp("password"), "test", 0600);
    snprintf(cmd, sizeof cmd, "exec '%s' --foreground --unlock --components=secrets < '%s/password'", daemon, tmp);
    pid_t p = start((char *[]){"sh", "-c", cmd, NULL}, in_tmp("keyring.log"));
    OK(HAPPENS(secret_can_migrate()));
    // What is new goes to the keyring, what is set anew moves there, the rest waits to be asked
    OK(secret_store() == SECRET_SERVICE && secret_guard() == GUARD_KEYRING);
    OK(secret_where("moved@b.c", "password") == SECRET_FILE);
    SECRET("moved@b.c", "password", "from the file");
    OK(secret_set("moved@b.c", "token", "t2") && secret_where("moved@b.c", "token") == SECRET_SERVICE);
    SECRET("moved@b.c", "token", "t2");
    OK(secret_where("moved@b.c", "password") == SECRET_FILE && secret_can_migrate());
    // They have moved when the file is gone for certain, and not before: as long as it is there it hides what the keyring has
    stays = in_tmp("data/fosta/secrets/store"), stays = strdup(stays);
    OK(!secret_migrate() && strstr(secret_why(), "could not be written") && !access(stays, F_OK) && secret_can_migrate());
    free((char *)stays), stays = NULL;
    SECRET("moved@b.c", "password", "from the file");
    Buf whole = {0};
    read_file(in_tmp("data/fosta/secrets/store"), &whole);
    folder_no = EIO; // it may be there again after a power cut
    OK(!secret_migrate() && *secret_why());
    folder_no = 0;
    write_file(in_tmp("data/fosta/secrets/store"), whole.p, whole.n, 0600);
    buf_free(&whole);
    OK(secret_migrate());
    OK(access(in_tmp("data/fosta/secrets/store"), F_OK));
    OK(secret_store() == SECRET_SERVICE && !secret_can_migrate());
    SECRET("moved@b.c", "password", "from the file");
    SECRET("moved@b.c", "token", "t2");
    test_secret_calls();
    test_threads();
    OK(access(in_tmp("data/fosta/secrets/store"), F_OK));
    if (tool) {
        char out[700];
        snprintf(out, sizeof out, "'%s' lookup account a@b.c kind password > '%s/looked'; printf other | '%s' store --label=x xdg:schema " APP_ID " account t@o.ol kind password",
                 tool, tmp, tool);
        pid_t t = start((char *[]){"sh", "-c", out, NULL}, in_tmp("tool.log"));
        ended(t, 30);
        IS(slurp(in_tmp("looked")), "changed");
        SECRET("t@o.ol", "password", "other");
    } else printf("skipped: no secret-tool (SYS_SECRET_TOOL)\n");
    kill(p, SIGTERM);
    stop(&p);
}
static void test_locked(void) { // the mock: speaks plain only, keeps its collection locked, asks
    IS(ask("start_secrets()"), "org.freedesktop.secrets");
    OK(secret_store() == SECRET_SERVICE);
    ask("setattr(secrets, 'dismiss', True)");
    OK(!secret_set("l", "k", "v")); // refused: and then not in a file either
    OK(strstr(secret_why(), "was not unlocked"));
    OK(access(in_tmp("data/fosta/secrets/store"), F_OK));
    ask("setattr(secrets, 'dismiss', False)");
    OK(secret_set("l", "k", "väl"));
    IS(ask("(secrets.prompts, [i.secret[2].decode() for i in secrets.items.values()])"), "(2, ['väl'])");
    test_apart();
    IS(ask("(secrets.prompts, [i.secret[2].decode() for i in secrets.items.values()])"), "(2, ['väl'])"); // it has seen none of the demo's
    ask("setattr(secrets, 'locked', True)");
    ask("setattr(secrets, 'dismiss', True)");
    STATUS("l", "k", SECRET_LATER, "was not unlocked"); // there, but not to be had: not the same as absent
    STATUS("m", "k", SECRET_ABSENT, "");
    OK(!secret_unlocked()); // and this asks nobody: see the number of prompts below
    OK(secret_where("l", "k") == SECRET_SERVICE); // without asking
    ask("setattr(secrets, 'dismiss', False)");
    SECRET("l", "k", "väl");
    IS(ask("(secrets.prompts, secrets.locked)"), "(4, False)");
    OK(secret_unlocked());
    ask("setattr(secrets, 'broken', True)");
    OK(!secret_set("l", "k", "new") && strstr(secret_why(), "The keyring refused: not today"));
    STATUS("l", "k", SECRET_LATER, "not today");
    secret_del("l", "k");
    OK(*secret_why());
    OK(secret_store() == SECRET_SERVICE && access(in_tmp("data/fosta/secrets/store"), F_OK));
    ask("setattr(secrets, 'broken', False)");
    secret_del("l", "k");
    IS(ask("len(secrets.items)"), "0");
    // Two of the same name with different values: nobody knows which one counts, until the person types it again. Then there is one
    OK(secret_set("l", "k", "one"));
    IS(ask("(twin('two'), len(secrets.items))"), "(None, 2)");
    STATUS("l", "k", SECRET_LATER, "makes no sense");
    OK(secret_set("l", "k", "typed"));
    SECRET("l", "k", "typed");
    IS(ask("[i.secret[2].decode() for i in secrets.items.values()]"), "['typed']");
    ask("(twin('two'), setattr(secrets, 'stubborn', True))"); // the other one cannot be taken away: that is said
    OK(!secret_set("l", "k", "again") && strstr(secret_why(), "it stays"));
    ask("setattr(secrets, 'stubborn', False)");
    OK(secret_set("l", "k", "again"));
    SECRET("l", "k", "again");
    secret_del("l", "k");
    IS(ask("len(secrets.items)"), "0");
    ask("stop('secrets')");
}

static void lines_of_where(int line, int want) {
    const char *s = slurp(in_tmp("data/fosta/secrets/where"));
    int n = 0;
    for (; *s; s++) n += *s == '\n';
    if (n != want + 1) bad++, printf("line %d: %d remembered, not %d\n", line, n - 1, want);
}
#define REMEMBERS(n) lines_of_where(__LINE__, n)
static void test_late(void) { // a keyring that starts after us and that the bus cannot start: KeePassXC, a slow session
    static int told;
    told = 0;
    const char *file = strdup(in_tmp("data/fosta/secrets/store")), *where = strdup(in_tmp("data/fosta/secrets/where"));
    unlink(where);
    sys_on_keyring(on_thing, &told);
    // Never a keyring: the file is the normal way
    OK(secret_store() == SECRET_FILE && secret_unlocked());
    OK(secret_set("f", "k", "in the file") && secret_where("f", "k") == SECRET_FILE);
    STATUS("nina@post.example", "password", SECRET_ABSENT, "");
    ask("1");
    OK(!told && access(where, F_OK));
    // One comes, and gets a password
    ask("start_secrets()");
    UNTIL(told);
    ask("secrets.lock(False)");
    OK(secret_set("nina@post.example", "password", "pärl") && secret_set("nina@post.example", "token", "t"));
    REMEMBERS(2);
    struct stat st;
    OK(!stat(where, &st) && (st.st_mode & 0777) == 0600 && !strstr(slurp(where), "nina") && !strstr(slurp(where), "password"));
    Buf before = {0}, after = {0};
    read_file(file, &before);
    // Fosta starts, the keyring has not yet
    for (int i = 0; i < 100; i++) loop_step(0.005);
    told = 0;
    ask("stop('secrets')");
    UNTIL(told);
    STATUS("nina@post.example", "password", SECRET_LATER, "not running");
    STATUS("never@seen.example", "password", SECRET_LATER, "not running");
    OK(secret_where("nina@post.example", "password") == SECRET_SERVICE && !secret_unlocked());
    OK(secret_store() == SECRET_UNKNOWN && secret_guard() == GUARD_KEYRING);
    OK(!secret_set("nina@post.example", "password", "typed again") && strstr(secret_why(), "not running"));
    OK(!secret_set("new@post.example", "password", "x"));
    secret_del("nina@post.example", "token");
    OK(strstr(secret_why(), "not running"));
    // The notes are there and cannot be read just now: that is not "never had one" (649)
    if (geteuid()) {
        OK(!chmod(where, 0));
        STATUS("nina@post.example", "password", SECRET_LATER, "cannot be read just now");
        OK(secret_store() == SECRET_UNKNOWN && !secret_unlocked() && !secret_set("new@post.example", "password", "x") && secret_where("nina@post.example", "password") == SECRET_UNKNOWN);
        secret_del("nina@post.example", "token");
        OK(strstr(secret_why(), "cannot be read just now") && !chmod(where, 0600));
        REMEMBERS(2);
    }
    SECRET("f", "k", "in the file"); // what lies in the file is still at hand, and may change there
    read_file(file, &after);
    OK(before.n == after.n && !memcmp(before.p, after.p, before.n));
    OK(secret_set("f", "k", "changed") && secret_where("f", "k") == SECRET_FILE);
    OK(second("--status", "nina@post.example", NULL) == 30 + SECRET_LATER); // another process knows it too
    // It comes, still locked, and does not even name what it holds
    told = 0;
    ask("start_secrets(True)");
    ask("(setattr(secrets, 'hides', True), setattr(secrets, 'dismiss', True))");
    UNTIL(told);
    OK(!secret_unlocked());
    STATUS("nina@post.example", "password", SECRET_LATER, "was not unlocked");
    OK(secret_where("nina@post.example", "password") == SECRET_SERVICE);
    OK(!secret_set("nina@post.example", "password", "typed again"));
    secret_del("nina@post.example", "token");
    OK(*secret_why());
    REMEMBERS(2);
    // Unlocked there by hand: we are told, and everything is as it was
    for (int i = 0; i < 100; i++) loop_step(0.005);
    told = 0;
    ask("secrets.lock(False)");
    UNTIL(told);
    OK(secret_unlocked());
    SECRET("nina@post.example", "password", "pärl");
    ask("(secrets.lock(True), setattr(secrets, 'dismiss', False))");
    SECRET("nina@post.example", "password", "pärl"); // or by our asking
    // One taken out by hand is absent, and may be made again
    ask("[secrets.items.pop(p) for p, i in list(secrets.items.items()) if i.attrs['kind'] == 'token']");
    STATUS("nina@post.example", "token", SECRET_ABSENT, "");
    REMEMBERS(2); // to read changes nothing
    secret_del("nina@post.example", "token");
    REMEMBERS(1);
    if (geteuid()) { // with the keyring there: nothing is written over them, and nothing is put where it may lie twice
        OK(!chmod(where, 0) && !secret_set("late@post.example", "password", "x") && strstr(secret_why(), "cannot be read just now"));
        STATUS("late@post.example", "password", SECRET_LATER, "cannot be read just now");
        STATUS("nina@post.example", "password", SECRET_LATER, "cannot be read just now"); // there is one, but without them nobody knows whether it is the newest: an older one may lie in another collection
        OK(!chmod(where, 0600));
        SECRET("nina@post.example", "password", "pärl");
        REMEMBERS(1);
    }
    secret_del("nina@post.example", "password");
    REMEMBERS(0);
    OK(!*secret_why() && !secret_get("nina@post.example", "password"));
    // Given up: the file again, but only when told so
    OK(secret_set("g", "k", "v"));
    OK(!secret_keyring_gone() && secret_without_keyring() == ANEW_NO_NEED); // it is running
    SECRET("g", "k", "v");
    ask("stop('secrets')");
    OK(!secret_set("h", "k", "v") && secret_keyring_gone());
    Buf list = {0};
    read_file(where, &list);
    folder_no = EIO;
    OK(secret_without_keyring() == ANEW_FAILED && *secret_why());
    folder_no = 0;
    OK(holds(where, list.p, list.n) && secret_keyring_gone()); // then all is as it was
    buf_free(&list);
    STATUS("g", "k", SECRET_LATER, "not running");
    OK(secret_without_keyring() == ANEW_DONE && !secret_keyring_gone() && secret_without_keyring() == ANEW_NO_NEED);
    OK(secret_store() == SECRET_FILE && secret_set("h", "k", "v") && secret_where("h", "k") == SECRET_FILE);
    STATUS("g", "k", SECRET_ABSENT, "");
    // It was not gone for good: what was typed meanwhile counts, and what was deleted stays so
    OK(secret_set("g", "k", "typed"));
    ask("start_secrets(True)");
    ask("secrets.lock(False)");
    SECRET("g", "k", "typed");
    ask("stop('secrets')");
    secret_del("g", "k");
    ask("start_secrets(True)");
    ask("secrets.lock(False)");
    STATUS("g", "k", SECRET_ABSENT, "");
    ask("stop('secrets')");
    // Rubbish in the notes is not "no notes": nobody knows what they said. The person can give them up
    write_text(where, "nonsense\n\n", 0600);
    OK(secret_store() == SECRET_UNKNOWN && secret_file_stuck());
    OK(secret_begin_anew() == ANEW_DONE && secret_store() == SECRET_FILE && holds(in_tmp("data/fosta/secrets/where.unreadable"), "nonsense\n\n", 10));
    SECRET("h", "k", "v");
    unlink(where);
    unlink(file);
    buf_free(&before);
    buf_free(&after);
    free((char *)file);
    free((char *)where);
}
static void test_keepassxc(void) { // the real one, started late, locked and open
    const char *program = getenv("SYS_KEEPASSXC");
    if (!program) { printf("skipped: no KeePassXC (SYS_KEEPASSXC)\n"); return; }
    char cmd[PATH_MAX + 400], db[300];
    static int told;
    told = 0;
    make_dirs(in_tmp("kp"));
    snprintf(db, sizeof db, "%s/kp/db.kdbx", tmp);
    snprintf(cmd, sizeof cmd, "%.*s/sys_keepassxc.sh '%s' '%s/kp'", (int)(strrchr(script, '/') - script), script, program, tmp);
    pid_t p = start((char *[]){"sh", "-c", cmd, NULL}, in_tmp("kp.log"));
    ended(p, 60);
    char open_it[700];
    write_text(in_tmp("kp/password"), "test\n", 0600);
    snprintf(open_it, sizeof open_it, "QT_QPA_PLATFORM=offscreen exec '%s' --pw-stdin '%s' < '%s/kp/password'", program, db, tmp);
    char *const opened[] = {"sh", "-c", open_it, NULL}, *const locked[] = {"env", "QT_QPA_PLATFORM=offscreen", (char *)program, db, NULL};
    sys_on_keyring(on_thing, &told);
    p = start(opened, in_tmp("kp.log"));
    UNTIL(told && bus_owner(bus_session(), "org.freedesktop.secrets"));
    OK(HAPPENS(secret_set("k@p.xc", "password", "in KeePassXC")));
    OK(secret_where("k@p.xc", "password") == SECRET_SERVICE);
    SECRET("k@p.xc", "password", "in KeePassXC");
    for (int i = 0; i < 100; i++) loop_step(0.01);
    told = 0;
    stop(&p);
    UNTIL(told);
    STATUS("k@p.xc", "password", SECRET_LATER, "not running");
    OK(!secret_set("k@p.xc", "password", "again") && access(in_tmp("data/fosta/secrets/store"), F_OK));
    told = 0;
    p = start(locked, in_tmp("kp.log"));
    UNTIL(told && bus_owner(bus_session(), "org.freedesktop.secrets"));
    OK(!secret_unlocked() && secret_where("k@p.xc", "password") == SECRET_SERVICE);
    stop(&p);
    p = start(opened, in_tmp("kp.log"));
    OK(HAPPENS(secret_unlocked()));
    SECRET("k@p.xc", "password", "in KeePassXC");
    secret_del("k@p.xc", "password");
    OK(!*secret_why());
    STATUS("k@p.xc", "password", SECRET_ABSENT, "");
    stop(&p);
    unlink(in_tmp("data/fosta/secrets/where"));
}

// ── Notifications ───────────────────────────────────────────────
static int taken;
static void on_taken(void *user) { (void)user; taken++; }
static void test_notes(void) {
    IS(ask("start_notes()"), "org.freedesktop.Notifications");
    static const char *const actions[] = {"archive", "Archive", "reply", "Reply", NULL};
    Image *im = image_new(300, 100);
    for (int i = 0; i < 300 * 100; i++) im->px[i] = 0x80400000; // half red, premultiplied
    int user;
    int first = notify(&(Note){.title = "Taken", .taken = on_taken}, NULL, NULL);
    OK(!taken); // not yet
    UNTIL(taken == 1);
    notify_close(first);
    UNTIL(!strcmp(ask("len(notes.closed)"), "1"));
    ask("notes.closed.clear()"), ask("notes.got.clear()");
    int id = notify(&(Note){.title = "Nino\nBeridze", .body = "<b>1 & 2</b>\n\"x\"\x01\xff", .icon = im, .actions = actions, .sound = "message-new-email", .resident = true}, on_note, &user);
    int again = notify(&(Note){.title = "Second", .body = "b", .replaces = id}, on_note, &user); // mostly before anything was sent: then only this one goes
    OK(id > 0 && again == id);
    UNTIL(!strcmp(ask("notes.got[-1]['title'] if notes.got else ''"), "Second"));
    IS(ask("len(notes.got) == 1 or (len(notes.got) == 2 and notes.got[1]['replaces'] == notes.got[0]['id'])"), "True"); // or it stands in the place of the first
    id = notify(&(Note){.title = "Nino\nBeridze", .body = "<b>1 & 2</b>\n\"x\"\x01\xff", .icon = im, .actions = actions, .sound = "message-new-email", .resident = true, .replaces = id}, on_note, &user);
    OK(id == again);
    UNTIL(!strcmp(ask("notes.got[-1]['title']"), "Nino Beridze"));
    IS(ask("notes.got[-1]['body']"), "&lt;b&gt;1 &amp; 2&lt;/b&gt;\n&quot;x&quot;\xEF\xBF\xBD");
    IS(ask("notes.got[-1]['actions']"), "['archive', 'Archive', 'inline-reply', 'Reply', 'default', 'Open']");
    IS(ask("(notes.got[-1]['app'], notes.got[-1]['icon'], notes.got[-1]['timeout'], notes.got[-1]['replaces'] == notes.got[-1]['id'])"), "('Fosta', '" APP_ID "', -1, True)");
    IS(ask("sorted((k, v) for k, v in notes.got[-1]['sig'].items())"),
       "[('category', 's'), ('desktop-entry', 's'), ('image-data', '(iiibiiay)'), ('resident', 'b'), ('sound-name', 's'), ('urgency', 'y')]");
    IS(ask("notes.got[-1]['hints']['image-data'][:6]"), "[192, 192, 768, True, 8, 4]");
    IS(ask("[notes.got[-1]['hints']['image-data'][6][i:i+4].hex() for i in (0, (96*192+96)*4)]"), "['00000000', '80000080']");
    image_free(im);
    OK(strlen(ask("notes.got[-1]['hints']['image-data'][6].hex()")) == 192 * 192 * 8);

    // Clicks. The server's id is the mock's; a stranger's signals must do nothing
    saw.n = 0;
    ask("spoof('%s', '/org/freedesktop/Notifications', 'org.freedesktop.Notifications', 'ActionInvoked', 'us', [notes.got[-1]['id'], 'archive'])", bus_name(bus_session()));
    ask("1");
    OK(!saw.n);
    ask("(notes.ActivationToken(notes.got[-1]['id'], 'tok'), notes.ActionInvoked(notes.got[-1]['id'], 'archive'))");
    UNTIL(saw.n == 1);
    IS(saw.a, "archive"); IS(saw.b, "tok"); IS(saw.c, "(null)");
    OK(saw.user == &user);
    ask("notes.NotificationReplied(notes.got[-1]['id'], 'thanks')");
    UNTIL(saw.n == 2);
    IS(saw.a, "reply"); IS(saw.b, "(null)"); IS(saw.c, "thanks");
    notify_close(id);
    notify_close(id);
    IS(ask("len(notes.closed)"), "1");
    ask("notes.ActionInvoked(notes.closed[-1], 'archive')");
    OK(saw.n == 2);
    // Closed before the server had named it
    id = notify(&(Note){.title = "Gone", .urgent = true}, NULL, NULL);
    notify_close(id);
    UNTIL(!strcmp(ask("len(notes.closed)"), "2"));
    IS(ask("notes.got[-1]['hints']['urgency']"), "2");
    IS(ask("notes.got[-1]['actions']"), "[]");

    // Another daemon with fewer abilities; the old one's notifications are gone with it
    id = notify(&(Note){.title = "Old"}, on_note, NULL);
    UNTIL(!strcmp(ask("notes.got[-1]['title']"), "Old"));
    ask("stop('notes')");
    ask("start_notes(['body'])");
    id = notify(&(Note){.title = "New", .body = "a < b", .actions = actions, .replaces = id}, on_note, NULL);
    UNTIL(!strcmp(ask("len(notes.got)"), "1"));
    IS(ask("(notes.got[0]['body'], notes.got[0]['actions'], notes.got[0]['replaces'])"), "('a < b', [], 0)");
    ask("notes.NotificationClosed(notes.got[-1]['id'], 2)");
    ask("stop('notes')");
    notify(&(Note){.title = "Nobody", .taken = on_taken}, on_note, NULL); // no daemon at all
    ask("1");
    OK(taken == 1); // what nobody can read has not been said
}

// ── Tray ────────────────────────────────────────────────────────
static void test_tray(void) {
    int hits = 0;
    TrayItem items[] = {{"Open _it", 5}, {.separator = true}, {"Pause", 7, .checked = true}, {"Same id", 5}, {"Off", 9, .disabled = true}, {"No id", 0}};
    Image *im = image_new(64, 64);
    for (int i = 0; i < 64 * 64; i++) im->px[i] = 0xFF112233;
    tray_menu(items, COUNT(items), on_item, on_activate, &hits);
    tray_show(im, "3 unread", false); // the watcher comes later
    ask("1");
    OK(!tray_visible()); // nobody to show it
    ask("start_watcher()");
    UNTIL(!strcmp(ask("len(watcher.items)"), "1"));
    OK(tray_visible());
    char name[64];
    snprintf(name, sizeof name, "org.kde.StatusNotifierItem-%d-1", (int)getpid());
    IS(ask("watcher.items[0]"), name);
    IS(ask("item.open(watcher.items[0])"), "ok");
    IS(ask("item.sni.get_status()"), "Active");
    IS(ask("item.sni.get_id()"), APP_ID);
    IS(ask("item.sni.get_category()"), "Communications");
    IS(ask("item.sni.get_tool_tip()"), "['', [], '3 unread', '']");
    IS(ask("item.sni.get_item_is_menu()"), "False");
    IS(ask("item.sni.get_icon_name()"), "");
    OK(strstr(ask("item.sni.get_icon_pixmap()"), "[[16, 16, b'\\xff\\x11\"3\\xff\\x11\"3"));
    IS(ask("item.layout()"), "(1, 0, {'children-display': 'submenu'}, [(5, {'label': 'Open __it'}), (1073741825, {'type': 'separator'}), "
        "(7, {'label': 'Pause', 'toggle-type': 'checkmark', 'toggle-state': 1}), (1073741827, {'label': 'Same id'}), (9, {'label': 'Off', 'enabled': False}), "
        "(1073741829, {'label': 'No id'})])");
    IS(ask("item.layout(['label'])"), "(1, 0, {}, [(5, {'label': 'Open __it'}), (1073741825, {}), (7, {'label': 'Pause'}), (1073741827, {'label': 'Same id'}), "
        "(9, {'label': 'Off'}), (1073741829, {'label': 'No id'})])");
    IS(ask("item.menu.call_get_group_properties([7, 99], [])"),
       "[[7, {'label': <dbus_next.signature.Variant ('s', Pause)>, 'toggle-type': <dbus_next.signature.Variant ('s', checkmark)>, 'toggle-state': <dbus_next.signature.Variant ('i', 1)>}]]");
    IS(ask("item.menu.call_get_property(5, 'enabled')"), "<dbus_next.signature.Variant ('b', True)>");
    IS(ask("item.menu.call_about_to_show(0)"), "False");
    IS(ask("item.menu.call_about_to_show_group([0])"), "[[], []]");
    OK(strstr(ask("item.menu.call_get_layout(77, -1, [])"), "No such menu item"));
    IS(ask("raw(watcher.items[0], '/MenuBar', 'com.canonical.dbusmenu', 'GetLayout', 's', ['x'])"), "org.freedesktop.DBus.Error.InvalidArgs");
    IS(ask("raw(watcher.items[0], '/MenuBar', 'com.canonical.dbusmenu', 'Nope')"), "org.freedesktop.DBus.Error.UnknownMethod");
    IS(ask("raw(watcher.items[0], '/MenuBar', 'a.b', 'Nope')"), "org.freedesktop.DBus.Error.UnknownInterface");
    IS(ask("raw(watcher.items[0], '/Nope', 'a.b', 'Nope')"), "org.freedesktop.DBus.Error.UnknownObject");
    IS(ask("raw(watcher.items[0], '/MenuBar', 'org.freedesktop.DBus.Properties', 'Set', 'ssv', ['com.canonical.dbusmenu', 'Version', Variant('u', 9)])"),
       "org.freedesktop.DBus.Error.PropertyReadOnly");
    IS(ask("raw(watcher.items[0], '/', 'org.freedesktop.DBus.Peer', 'Ping')"), "[]");

    saw.n = 0;
    ask("item.menu.call_event(7, 'clicked', Variant('s', ''), 0)");
    OK(saw.n == 1 && saw.number == 7);
    ask("item.menu.call_event(9, 'clicked', Variant('s', ''), 0)"); // disabled
    ask("item.menu.call_event(1073741825, 'clicked', Variant('s', ''), 0)"); // a separator
    ask("item.menu.call_event(7, 'hovered', Variant('s', ''), 0)");
    OK(saw.n == 1);
    IS(ask("item.menu.call_event_group([[1073741827, 'clicked', Variant('i', 0), 0], [55, 'clicked', Variant('i', 0), 0]])"), "[55]");
    OK(saw.n == 2 && saw.number == 5);
    ask("item.sni.call_provide_xdg_activation_token('tray-tok')");
    ask("item.sni.call_activate(3, 4)");
    OK(saw.n == 3);
    IS(saw.a, "tray-tok");
    ask("item.sni.call_secondary_activate(3, 4)");
    IS(saw.a, "(null)");
    ask("item.sni.call_scroll(120, 'vertical')");
    ask("item.sni.call_context_menu(1, 1)");

    // Only what changed is told
    tray_show(im, "3 unread", false);
    tray_menu(items, COUNT(items), on_item, on_activate, &hits);
    IS(ask("item.signals"), "[]");
    im->px[0] = 0;
    tray_show(im, "4 unread", true);
    items[0].label = "Close";
    tray_menu(items, COUNT(items), on_item, on_activate, &hits);
    UNTIL(!strcmp(ask("item.signals"), "[('icon',), ('tool_tip',), ('status', 'NeedsAttention'), ('layout', 2, 0)]"));
    image_free(im);

    // The bar restarts
    ask("stop('watcher')");
    ask("start_watcher()");
    UNTIL(!strcmp(ask("len(watcher.items)"), "1"));
    tray_hide();
    IS(ask("raw('org.freedesktop.DBus', '/', 'org.freedesktop.DBus', 'NameHasOwner', 's', [watcher.items[0]])"), "[False]");
    tray_show(NULL, NULL, false);
    UNTIL(!strcmp(ask("len(watcher.items)"), "2"));
    IS(ask("item.open(watcher.items[-1])"), "ok");
    IS(ask("item.sni.get_tool_tip()"), "['', [], 'Fosta', '']");
}

// ── Portals ─────────────────────────────────────────────────────
typedef struct { char *says; double took; pthread_t t; const char *url; } Lookup;
static void *lookup_run(void *p) { Lookup *l = p; const double begun = now_s(); l->says = portal_proxies(l->url); l->took = now_s() - begun; return NULL; }
static bool answers(const char *want) { // want NULL: there is no answer. "": there is none
    char *w = portal_proxies("https://mail.example.org:443/");
    const bool ok = want ? w && !strcmp(w, want) : !w;
    if (!ok) printf("answer: %s, wanted: %s\n", w ? w : "none", want ? want : "none");
    free(w);
    return ok;
}
static int told_sure, told_maybe;
static void ways_news(bool sure) { if (sure) told_sure++; else told_maybe++; }
static void nobody_there(void) { // before any portal has answered: then there is no proxy, and that is known at once
    char *bus = xstrdup(getenv("DBUS_SESSION_BUS_ADDRESS"));
    const double begun = now_s();
    OK(answers("?"));
    setenv("DBUS_SESSION_BUS_ADDRESS", "unix:path=/nonexistent/bus", 1);
    OK(answers("?"));
    setenv("DBUS_SESSION_BUS_ADDRESS", bus, 1);
    OK(now_s() - begun < 5);
    free(bus);
}
static void the_way_out(void) { // which proxy the desktop has set; the network asks this from its threads
    ask("stop('portal')");
    ask("start_portal(False)"); // an older one, that has no word for it
    OK(answers("?"));
    ask("stop('portal')");
    told_maybe = 0;
    portal_on_proxies(ways_news);
    ask("start_portal()");
    UNTIL(told_maybe == 1 && !told_sure); // another one is there: it may say something else
    ask("settings.SettingChanged('org.gnome.system.proxy', 'mode', Variant('s', 'manual'))");
    UNTIL(told_sure == 1);
    ask("settings.SettingChanged('org.gnome.desktop.interface', 'font-name', Variant('s', 'x'))");
    ask("settings.SettingChanged('org.gnome.system.proxy.http', 'host', Variant('s', 'x'))");
    UNTIL(told_sure == 2 && told_maybe == 1);
    portal_on_proxies(NULL);
    Lookup silent = {.url = "https://silent.example:443/"};
    ask("setattr(ProxyResolver, 'late', 60)");
    pthread_create(&silent.t, NULL, lookup_run, &silent);
    UNTIL(!strcmp(ask("len(ProxyResolver.asked)"), "1"));
    ask("ProxyResolver.asked.clear() or setattr(ProxyResolver, 'late', 0)");
    static const struct { const char *says, *want; } CASES[] = {
        {"['direct://']", "direct://\n"}, {"['http://10.0.0.1:3128', 'direct://']", "http://10.0.0.1:3128\ndirect://\n"},
        {"['socks5://10.0.0.1:1080', 'http://u:p@proxy.example:8080']", "socks5://10.0.0.1:1080\nhttp://u:p@proxy.example:8080\n"},
        {"['http://a\\nhttp://b', 'http://c']", "http://c\n"}, {"[]", ""}, {"['http://a\\nhttp://b']", NULL}, {"['']", NULL}, {"['', 'http://c']", "http://c\n"}, {"None", NULL}}; // None: the script is broken
    for (int i = 0; i < COUNT(CASES); i++) {
        ask("setattr(ProxyResolver, 'ways', %s)", CASES[i].says);
        OK(answers(CASES[i].want));
    }
    IS(ask("(set(ProxyResolver.asked), len(ProxyResolver.asked))"), "({'https://mail.example.org:443/'}, 9)");
    static const char *const ODD[][2] = {{"au", "[]"}, {"au", "[1, 2]"}, {"a{sv}", "{}"}, {"aas", "[]"}, {"s", "'direct://'"}, {"(as)", "[['direct://']]"}, {"ao", "['/direct']"}, {"asas", "[], []"}}; // not words in a list: no answer, also where it is empty
    for (int i = 0; i < COUNT(ODD); i++) {
        ask("setattr(ProxyResolver, 'odd', ('%s', [%s]))", ODD[i][0], ODD[i][1]);
        if (!answers(NULL)) printf("signature %s\n", ODD[i][0]), OK(false);
    }
    ask("setattr(ProxyResolver, 'odd', None)");
    ask("setattr(ProxyResolver, 'late', 1)"); // it runs a script, and that takes its time
    ask("setattr(ProxyResolver, 'ways', ['http://d:1'])");
    OK(answers("http://d:1\n"));
    // It never answers: how long that lasts is said in docs/architecture.md
    pthread_join(silent.t, NULL);
    OK(!silent.says && silent.took > 24 && silent.took < 27);
    // It dies over the question
    Lookup dies = {.url = "https://dies.example:443/"};
    ask("setattr(ProxyResolver, 'late', 60)");
    pthread_create(&dies.t, NULL, lookup_run, &dies);
    UNTIL(!strcmp(ask("ProxyResolver.asked[-1]"), "https://dies.example:443/"));
    ask("stop('portal')");
    pthread_join(dies.t, NULL);
    OK(!dies.says && dies.took < 20);
    ask("setattr(ProxyResolver, 'late', 0)");
    // Somebody was there: that he is away now, or has no word for it just after he started, is no answer. That is known at once
    double begun = now_s();
    OK(answers(NULL) && now_s() - begun < 5);
    ask("start_portal(False)");
    begun = now_s();
    OK(answers(NULL) && now_s() - begun < 5);
    // No bus, and one that takes the call and says nothing
    char *bus = xstrdup(getenv("DBUS_SESSION_BUS_ADDRESS")), dead[200];
    struct sockaddr_un at = {.sun_family = AF_UNIX};
    snprintf(at.sun_path, sizeof at.sun_path, "%s", in_tmp("run/deaf"));
    snprintf(dead, sizeof dead, "unix:path=%s", at.sun_path);
    setenv("DBUS_SESSION_BUS_ADDRESS", dead, 1);
    OK(answers(NULL));
    const int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    OK(!bind(fd, (struct sockaddr *)&at, sizeof at) && !listen(fd, 4));
    begun = now_s();
    OK(answers(NULL) && now_s() - begun > 4 && now_s() - begun < 7);
    close(fd);
    setenv("DBUS_SESSION_BUS_ADDRESS", bus, 1);
    free(bus);
}
static void test_portals(void) {
    char want[300];
    nobody_there();
    OK(portal_color_scheme() == 0);
    portal_on_color_scheme(on_scheme, NULL);
    saw.n = 0;
    ask("start_portal()");
    UNTIL(saw.n == 1 && saw.number == 1); // it came later, and was asked
    OK(portal_color_scheme() == 1);
    ask("settings.set(2)");
    UNTIL(saw.n == 2 && portal_color_scheme() == 2);
    ask("settings.set(9)"); // unknown: no preference
    UNTIL(saw.n == 3 && portal_color_scheme() == 0);
    ask("spoof('%s', '/org/freedesktop/portal/desktop', 'org.freedesktop.portal.Settings', 'SettingChanged', 'ssv', ['org.freedesktop.appearance', 'color-scheme', Variant('u', 1)])",
        bus_name(bus_session()));
    ask("1");
    OK(saw.n == 3);

    for (int odd = 0; odd < 2; odd++) {
        ask("setattr(Portal, 'odd_handle', %s)", odd ? "True" : "False");
        ask("setattr(Portal, 'answer', (0, {'uris': Variant('as', ['file:///a%%20b', 'http://no', 'file:///c'])}))");
        saw.n = 0;
        portal_open_files(true, on_files, NULL);
        UNTIL(saw.n == 1);
        OK(saw.number == 2);
        IS(saw.a, "/a b"); IS(saw.b, "/c");
        ask("setattr(Portal, 'answer', (1, {}))");
        portal_open_files(false, on_files, NULL);
        UNTIL(saw.n == 2);
        OK(saw.number == 0);
        portal_save_file("x/y.pdf", on_path, NULL);
        UNTIL(saw.n == 3);
        IS(saw.a, "(null)");
        ask("setattr(Portal, 'answer', (0, {'uris': Variant('as', ['file:///d'])}))");
        portal_choose_folder(on_path, NULL);
        UNTIL(saw.n == 4);
        IS(saw.a, "/d");
        IS(ask("[(c[0], c[1][0], {k: v for k, v in c[2].items() if k != 'handle_token'}) for c in Portal.calls]"),
           "[('open', '', {'multiple': True, 'directory': False, 'modal': True}), ('open', '', {'multiple': False, 'directory': False, 'modal': True}), "
           "('save', '', {'current_name': 'x_y.pdf', 'modal': True}), ('open', '', {'multiple': False, 'directory': True, 'modal': True})]");
        ask("Portal.calls.clear()");
    }
    ask("setattr(Portal, 'odd_handle', False)");
    ask("setattr(Portal, 'answer', (0, {}))");
    open_uri("https://example.org/", "act");
    open_uri("file:///etc/passwd", "act");
    UNTIL(!strcmp(ask("len(Portal.calls)"), "1"));
    IS(ask("(Portal.calls[0][0], Portal.calls[0][1], Portal.calls[0][2]['activation_token'])"), "('uri', ('', 'https://example.org/'), 'act')");
    open_path(in_tmp("home/letter.txt"));
    open_path(in_tmp("home/virus.desktop"));
    UNTIL(!strcmp(ask("len(Portal.calls)"), "3"));
    snprintf(want, sizeof want, "[('file', '%s'), ('directory', '%s')]", in_tmp("home/letter.txt"), in_tmp("home/virus.desktop"));
    IS(ask("[(c[0], c[1][1]) for c in Portal.calls[1:]]"), want);
    // A portal that cannot: the other way
    ask("setattr(Portal, 'fail', True)");
    unlink(in_tmp("run/opened"));
    open_uri("tel:+995", "t9");
    UNTIL(strchr(slurp(in_tmp("run/opened")), '\n'));
    IS(slurp(in_tmp("run/opened")), "1|tel:+995|t9\n");
    saw.n = 0;
    portal_open_files(false, on_files, NULL);
    UNTIL(saw.n == 1);
    OK(saw.number == -1);
    the_way_out();
    ask("stop('portal')");
}

// ── The app on the bus, and what happens around us ──────────────
static void test_application(void) {
    test_instance(true);
    saw.n = 0;
    const char *call = "raw('" APP_ID "', '/ge/fosta/Mail', 'org.freedesktop.Application', ";
    IS(ask("%s'Activate', 'a{sv}', [{'activation-token': Variant('s', 'zz')}])", call), "[]");
    IS(saw.a, "fosta"); IS(saw.b, "zz");
    ask("%s'Open', 'asa{sv}', [['mailto:a@b', 'file:///x%%20y', '--evil'], {}])", call);
    IS(saw.a, "fosta|mailto:a@b|/x y"); IS(saw.b, "(null)");
    ask("%s'ActivateAction', 'sava{sv}', ['compose', [Variant('s', 'p')], {'desktop-startup-id': Variant('s', 'q')}])", call);
    IS(saw.a, "fosta|--compose|p"); IS(saw.b, "q");
    IS(ask("%s'ActivateAction', 'sava{sv}', ['a b', [], {}])", call), "org.freedesktop.DBus.Error.InvalidArgs");
    OK(saw.n == 3);
    OK(strstr(ask("raw('" APP_ID "', '/ge/fosta/Mail', 'org.freedesktop.DBus.Introspectable', 'Introspect')"),
              "<method name=\"Open\"><arg name=\"uris\" type=\"as\" direction=\"in\"/><arg name=\"platform_data\" type=\"a{sv}\" direction=\"in\"/></method>"));
    OK(strstr(ask("raw('" APP_ID "', '/', 'org.freedesktop.DBus.Introspectable', 'Introspect')"), "<node name=\"ge\"/>"));
}
static void test_events(void) {
    int woke = 0, clock = 0;
    ask("start_login()");
    sys_on_wake(on_thing, &woke);
    sys_on_clock(on_thing, &clock);
    sys_on_network(NULL, NULL); // only that it starts; the network itself is not ours to change
    sys_network_up();
    ask("raw('org.freedesktop.DBus', '/', 'org.freedesktop.DBus', 'GetId')");
    for (int i = 0; i < 5; i++) loop_step(0.02);
    ask("login.PrepareForSleep(True)");
    ask("1");
    OK(!woke);
    ask("login.PrepareForSleep(False)");
    UNTIL(woke == 1);
    ask("login.PrepareForSleep(False)"); // told twice, said once
    ask("1");
    OK(woke == 1 && !clock);
}

// ── A server that lies ──────────────────────────────────────────
static void say_line(int fd, const char *expect_, const char *reply) {
    char line[256];
    size_t n = 0;
    while (n < sizeof line - 1 && read(fd, line + n, 1) == 1 && line[n++] != '\n') {}
    line[n] = 0;
    const char *s = line[0] ? line : line + 1;
    if (strncmp(s, expect_, strlen(expect_))) _exit(1);
    if (write(fd, reply, strlen(reply)) < 0) _exit(1);
}
// Accepts, says hello properly, then sends what it is given and hangs up
static pid_t false_server(const char *path, const void *junk, size_t n) {
    int l = socket(AF_UNIX, SOCK_STREAM, 0);
    struct sockaddr_un a = {.sun_family = AF_UNIX};
    snprintf(a.sun_path, sizeof a.sun_path, "%s", path);
    unlink(path);
    if (bind(l, (struct sockaddr *)&a, sizeof a) || listen(l, 1)) die("bind");
    pid_t p = fork();
    if (p) { close(l); return p; }
    signal(SIGPIPE, SIG_IGN);
    int fd = accept(l, NULL, NULL);
    say_line(fd, "AUTH EXTERNAL 3", "OK 0123456789abcdef0123456789abcdef\r\n");
    say_line(fd, "NEGOTIATE_UNIX_FD", "AGREE_UNIX_FD\r\n");
    say_line(fd, "BEGIN", "");
    char q[4096];
    if (read(fd, q, sizeof q) <= 0) _exit(1);
    Msg hello = {.serial = 1};
    Msg *r = msg_reply(&hello);
    msg_put(r, "s", ":1.7");
    Buf b = {0};
    msg_encode(r, 1, &b);
    buf_add(&b, junk, n);
    for (size_t at = 0; at < b.n;) { // in small pieces
        ssize_t w = write(fd, b.p + at, MIN(b.n - at, 13));
        if (w <= 0) break;
        at += (size_t)w;
    }
    usleep(50000);
    _exit(0);
}
static void on_error(Bus *b, const Msg *r, void *user) {
    (void)b;
    *(int *)user += r->type == MSG_ERROR && str_eq(r->error, "org.freedesktop.DBus.Error.Disconnected") ? 1 : 100;
}
static void test_liar(void) {
    Msg *m = msg_signal("/a", "a.b", "C");
    msg_put(m, "s", "text");
    Buf good = {0}, junk = {0};
    msg_encode(m, 5, &good);
    msg_free(m);
    char address[300];
    snprintf(address, sizeof address, "tcp:host=x;unix:abstract=/nope;unix:path=%s,guid=0123456789abcdef0123456789abcdef", in_tmp("liar"));
    for (int k = 0; k < 40; k++) {
        buf_drop(&junk, junk.n);
        buf_add(&junk, good.p, good.n);
        buf_add(&junk, good.p, good.n);
        junk.p[good.n + (size_t)k * 2 % good.n] ^= (char)(k % 3 ? 0xFF : 0x20);
        pid_t p = false_server(in_tmp("liar"), junk.p, junk.n);
        Bus *b = bus_open(address, false);
        OK(b);
        int lost = 0, st;
        if (b) {
            OK(!strcmp(bus_name(b), ":1.7"));
            bus_call(b, msg_call("a.b", "/", "a.b", "C"), 20, on_error, &lost);
            UNTIL(lost);
            OK(lost == 1 && !bus_alive(b));
            bus_call(b, msg_call("a.b", "/", "a.b", "C"), 20, on_error, &lost); // on a dead one: an error too, later
            OK(lost == 1);
            UNTIL(lost == 2);
        }
        bus_close(b);
        st = ended(p, 20);
        OK(WIFEXITED(st) && !WEXITSTATUS(st));
    }
    snprintf(address, sizeof address, "unix:path=%s,guid=ffff", in_tmp("liar"));
    pid_t p = false_server(in_tmp("liar"), "", 0);
    OK(!bus_open(address, false)); // not the bus it says
    stop(&p);
    OK(!bus_open("", false) && !bus_open("unix:", false) && !bus_open("unix:path=", false) && !bus_open("unix:path=%zz", false) && !bus_open(";;;", false) && !bus_open("unix:path=%", false));
    buf_free(&good);
    buf_free(&junk);
}

static char last_lap[80] = "the beginning";
static void stuck(int s) { // nothing here takes minutes: it says where it stands, before somebody ends it without a word
    static const char a[] = "stuck: nothing for four minutes after ";
    (void)s;
    if (write(1, a, sizeof a - 1) < 0 || write(1, last_lap, strlen(last_lap)) < 0 || write(1, "\n", 1) < 0) {}
    signal(SIGABRT, SIG_DFL);
    abort();
}
static void lap(const char *what) { // SYS_TIMES=1: where the time goes
    static double last;
    double t = now_s();
    snprintf(last_lap, sizeof last_lap, "%s", what);
    alarm(240);
    if (getenv("SYS_TIMES")) printf("%5.2f s %s\n", last ? t - last : 0, what);
    last = t;
}
int main(int argc, char **argv) {
    static char exe[1024];
    setvbuf(stdout, NULL, _IOLBF, 0); // one that hangs has said how far it got
    if (readlink("/proc/self/exe", exe, sizeof exe - 1) < 0) return 1;
    self = exe;
    loop_init();
    if (argc > 1 && !strcmp(argv[1], "--second")) {
        if (argc > 2 && !strcmp(argv[2], "--read-secret")) {
            secret_tpm_path = getenv("TEST_TPM");
            char *v = secret_get(argv[3], "k");
            int code = v ? 12 : 11;
            free(v);
            return code;
        }
        if (argc > 2 && !strcmp(argv[2], "--status")) {
            SecretStatus is;
            signal(SIGPIPE, SIG_IGN);
            secret_tpm_path = getenv("TEST_TPM");
            free(secret_read(argv[3], "k", &is));
            return 30 + (int)is;
        }
        if (argc > 2 && !strcmp(argv[2], "--no-chip")) return secret_tpm_path = getenv("TEST_TPM"), !(secret_file_stuck() && !secret_set("other", "k", "v") && strstr(secret_why(), "security chip") && secret_guard() == GUARD_CHIP);
        if (argc > 2 && !strcmp(argv[2], "--anew")) return secret_tpm_path = getenv("TEST_TPM"), (int)secret_begin_anew();
        if (argc > 2 && !strcmp(argv[2], "--write-secret")) {
            signal(SIGPIPE, SIG_IGN);
            secret_tpm_path = getenv("TEST_TPM");
            return secret_set(argv[3], "k", "v") ? 12 : 11;
        }
        char *args[] = {argv[0], argv[2], argv[3], NULL};
        bool first = single_instance(3, args, on_args, NULL);
        sys_stop();
        return first ? 20 : 10;
    }
    signal(SIGALRM, stuck);
    alarm(240);
    char dir[PATH_MAX];
    if (!realpath(__FILE__, dir)) die("run it from the project's directory");
    snprintf(script, sizeof script, "%.*s/sys_mock.py", (int)(strrchr(dir, '/') - dir), dir);
    secret_tpm_path = NULL; // the real chip is left alone
    new_home();
    char path[8192];
    snprintf(path, sizeof path, "%s:%s", tmp, getenv("PATH"));
    setenv("PATH", path, 1);

    test_no_dumps(); lap("test_no_dumps()");
    test_spawn(); lap("test_spawn()");
    test_uris(); lap("test_uris()");
    test_autostart(); lap("test_autostart()");
    OK(!bus_start());
    OK(!notify(&(Note){.title = "x"}, NULL, NULL) && portal_color_scheme() == 0);
    notify_close(3);
    tray_show(NULL, "x", false);
    tray_hide();
    test_opening(); lap("test_opening()");
    test_dialogs_alone(); lap("test_dialogs_alone()");
    test_instance(false); lap("test_instance(false)");
    test_file(); lap("test_file()");
    test_apart(); lap("test_apart()");
    sys_stop();
    test_liar(); lap("test_liar()");

    if (!in_path("dbus-daemon")) printf("skipped: everything on a bus (no dbus-daemon)\n");
    else {
        pid_t bus = start_bus(NULL), mock = 0;
        test_keyring(); lap("test_keyring()");
        const char *python = getenv("SYS_PYTHON");
        if (!python) printf("skipped: the mock desktop (no SYS_PYTHON)\n");
        else {
            setenv("DBUS_SYSTEM_BUS_ADDRESS", getenv("DBUS_SESSION_BUS_ADDRESS"), 1);
            char *const run[] = {(char *)python, script, NULL};
            mock = start(run, in_tmp("mock.log"));
            OK(bus_start() && bus_start());
            UNTIL(!strcmp(ask("'here'"), "here"));
            test_notes(); lap("test_notes()");
            test_tray(); lap("test_tray()");
            test_portals(); lap("test_portals()");
            test_locked(); lap("test_locked()");
            test_late(); lap("test_late()");
            test_keepassxc(); lap("test_keepassxc()");
            test_events(); lap("test_events()");
            test_application(); lap("test_application()");
            // The bus itself restarts: names, rules, the tray and the notifications come back
            stop(&bus);
            stop(&mock);
            int lost = 0;
            UNTIL(!bus_alive(bus_session()));
            bus_call(bus_session(), msg_call("a.b", "/", "a.b", "C"), 5, on_error, &lost);
            UNTIL(lost == 1);
            bus = start_bus(NULL);
            mock = start(run, in_tmp("mock.log"));
            UNTIL(bus_alive(bus_session()));
            UNTIL(!strcmp(ask("'here'"), "here"));
            ask("start_watcher()");
            UNTIL(!strcmp(ask("len(watcher.items)"), "1"));
            ask("start_notes()");
            saw.n = 0;
            notify(&(Note){.title = "After"}, on_note, NULL);
            UNTIL(!strcmp(ask("len(notes.got)"), "1"));
            ask("notes.ActionInvoked(notes.got[-1]['id'], 'default')");
            UNTIL(saw.n == 1);
            OK(second("--x", "", NULL) == 10);
            ask("start_portal()");
            UNTIL(portal_color_scheme() == 1);
            if (bad && getenv("SYS_LOG")) printf("%s", slurp(in_tmp("mock.log")));
        }
        sys_stop();
        sys_stop();
        stop(&mock);
        stop(&bus);
    }
    end_home();
    printf(bad ? "%d failed\n" : "ok\n", bad);
    return bad != 0;
}
