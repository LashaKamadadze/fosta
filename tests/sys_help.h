// For tests that need a session of their own: a temporary home and a private
// dbus-daemon that knows no services, so nothing of the user's is started or touched.
#pragma once
#include "steady.h"
#include "sys/dbus.h"
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static int bad;
#define OK(x) ((x) ? 0 : (bad++, printf("line %d: %s\n", __LINE__, #x)))
#define UNTIL(x) do { if (!COMES(x)) bad++, printf("line %d: not in time: %s\n", __LINE__, #x); } while (0)

static char tmp[64];

static const char *in_tmp(const char *name) {
    static char out[8][200];
    static int at;
    char *p = out[at++ & 7];
    snprintf(p, 200, "%s/%s", tmp, name);
    return p;
}
static pid_t start(char *const argv[], const char *log) {
    fflush(stdout);
    pid_t pid = fork();
    if (pid) return pid;
    prctl(PR_SET_PDEATHSIG, SIGKILL);
    int fd = open(log ? log : "/dev/null", O_WRONLY | O_CREAT | O_APPEND, 0600);
    dup2(fd, 1);
    dup2(fd, 2);
    execvp(argv[0], argv);
    _exit(127);
}
static int ended(pid_t pid, double seconds) { // its status; whoever takes longer is killed, and it is said: no foreign program may hold a test up for good
    int status = 0;
    for (double end = now_s() + seconds; waitpid(pid, &status, WNOHANG) == 0; usleep(2000)) {
        if (now_s() < end) continue;
        char name[64] = "";
        Buf b = {0};
        snprintf(name, sizeof name, "/proc/%d/comm", (int)pid);
        printf("note: %.40s did not end within %.0f s and was killed\n", read_file(name, &b) && b.n ? b.p : "a program", seconds);
        buf_free(&b);
        kill(pid, SIGKILL);
        waitpid(pid, &status, 0);
        break;
    }
    return status;
}
static void stop(pid_t *pid) {
    if (*pid <= 0) return;
    kill(*pid, SIGTERM);
    ended(*pid, 15); // KeePassXC 2.8.0 does not always listen
    *pid = 0;
}
static bool in_path(const char *name) {
    char p[4096];
    for (const char *s = getenv("PATH"); s && *s;) {
        size_t n = strcspn(s, ":");
        snprintf(p, sizeof p, "%.*s/%s", (int)n, s, name);
        if (!access(p, X_OK)) return true;
        s += n + (s[n] == ':');
    }
    return false;
}
static void write_text(const char *path, const char *text, int mode) {
    if (!write_file(path, text, strlen(text), mode)) bad++, printf("cannot write %s\n", path);
    chmod(path, (mode_t)mode);
}
static void new_home(void) {
    snprintf(tmp, sizeof tmp, "/tmp/fosta-test-XXXXXX");
    if (!mkdtemp(tmp)) die("mkdtemp");
    static const char *const dirs[][2] = {{"HOME", "home"}, {"XDG_CONFIG_HOME", "config"}, {"XDG_DATA_HOME", "data"}, {"XDG_CACHE_HOME", "cache"}, {"XDG_RUNTIME_DIR", "run"},
        {"TMPDIR", "tmp"}}; // KeePassXC keeps its lock and its socket there: else ours would talk to one of the person's, or of another test
    for (int i = 0; i < COUNT(dirs); i++) {
        make_dirs(in_tmp(dirs[i][1]));
        setenv(dirs[i][0], in_tmp(dirs[i][1]), 1);
    }
    // No screen, and no way back to the real session
    static const char *const off[] = {"WAYLAND_DISPLAY", "DISPLAY", "XDG_ACTIVATION_TOKEN", "DESKTOP_STARTUP_ID", "AT_SPI_BUS_ADDRESS", "DBUS_STARTER_ADDRESS", "LC_ALL"};
    for (int i = 0; i < COUNT(off); i++) unsetenv(off[i]);
    setenv("DBUS_SESSION_BUS_ADDRESS", "unix:path=/nonexistent/bus", 1);
    setenv("DBUS_SYSTEM_BUS_ADDRESS", "unix:path=/nonexistent/system", 1);
}
static void end_home(void) {
    pid_t p = start((char *[]){"rm", "-rf", tmp, NULL}, NULL);
    ended(p, 60);
}
static bool listens(const char *path) { // bound is not enough; who only looks takes nobody's place
    Buf b = {0};
    bool yes = false;
    char *save = NULL;
    for (char *l = read_file("/proc/net/unix", &b) ? strtok_r(b.p, "\n", &save) : NULL; l; l = strtok_r(NULL, "\n", &save)) {
        unsigned flags = 0; // "0000000012345678: 00000002 00000000 00010000 0001 01 12345 /path"; those who are connected have the path too
        yes |= str_ends(l, path) && sscanf(l, "%*s %*x %*x %x", &flags) == 1 && flags & 0x10000; // __SO_ACCEPTCON
    }
    buf_free(&b);
    return yes;
}
static pid_t start_bus(const char *services) { // services: a directory of .service files, or NULL
    Buf c = {0};
    char address[256];
    snprintf(address, sizeof address, "unix:path=%s", in_tmp("bus"));
    buf_fmt(&c, "<!DOCTYPE busconfig PUBLIC \"-//freedesktop//DTD D-Bus Bus Configuration 1.0//EN\" \"http://www.freedesktop.org/standards/dbus/1.0/busconfig.dtd\">"
            "<busconfig><type>session</type><listen>%s</listen><auth>EXTERNAL</auth>%s%s%s"
            "<policy context=\"default\"><allow send_destination=\"*\" eavesdrop=\"true\"/><allow eavesdrop=\"true\"/><allow own=\"*\"/></policy></busconfig>",
            address, services ? "<servicedir>" : "", services ? services : "", services ? "</servicedir>" : "");
    write_text(in_tmp("bus.conf"), c.p, 0600);
    buf_free(&c);
    unlink(in_tmp("bus"));
    char conf[256];
    snprintf(conf, sizeof conf, "--config-file=%s", in_tmp("bus.conf"));
    pid_t pid = start((char *[]){"dbus-daemon", conf, "--nofork", NULL}, in_tmp("bus.log"));
    if (!HAPPENS(listens(in_tmp("bus")))) bad++, printf("the bus does not start\n");
    setenv("DBUS_SESSION_BUS_ADDRESS", address, 1);
    return pid;
}
