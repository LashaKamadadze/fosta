// Starting: options, the one instance, signals. The program itself is app.c.
#include "app/reader.h"
#include "app/shell.h"
#include "base/loop.h"
#include "sys/box.h"
#include <ftw.h>
#include <poll.h>
#include <signal.h>
#include <unistd.h>


static const char *private_dir;
static int gone(const char *path, const struct stat *st, int kind, struct FTW *at) { (void)st, (void)kind, (void)at; return remove(path); }
static void private_remove(void *unused) { (void)unused; nftw(private_dir, gone, 16, FTW_DEPTH | FTW_PHYS); }
static void private_gone(void) { run_outside(private_remove, NULL); } // the folder that it lies in is not ours
// A headless run must never touch the real settings, and leaves nothing behind
static void private_home(void) {
    if (getenv("XDG_CONFIG_HOME") && getenv("FOSTA_HOME_OK")) return;
    static char dir[] = "/tmp/fosta-headless-XXXXXX";
    if (!mkdtemp(dir)) die("cannot create %s", dir);
    private_dir = dir;
    atexit(private_gone);
    static const char *const vars[] = {"XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_CACHE_HOME", "XDG_STATE_HOME"};
    for (int i = 0; i < COUNT(vars); i++) setenv(vars[i], dir, 1);
}

static int signal_pipe[2];
static void on_signal(int s) {
    (void)s;
    static const char bye = 1;
    if (write(signal_pipe[1], &bye, 1) < 0) _exit(1);
}
static void quit_soon(void *user) { (void)user; app_quit_sure(true); }
static void on_signal_fd(int fd, int revents, void *user) {
    (void)revents, (void)user;
    char c[8];
    if (read(fd, c, sizeof c) > 0) loop_post(quit_soon, NULL); // after the input that came together with it
}

static const char help[] =
    APP_NAME " " APP_VERSION ", mail for Wayland\n\n"
    "fosta [options] [mailto:address] [file ...]\n\n"
    "  --compose            start with a new letter\n"
    "  --calendar           start with the calendar\n"
    "  --hidden             start in the tray, without a window\n"
    "  --theme dark|light   instead of the system's setting\n"
    "  --demo               a made-up mailbox; no account, no network\n"
    "  --size WxH           size of the window\n"
    "  --headless SCRIPT    no window; run the commands in SCRIPT (see docs/headless.md in the source)\n"
    "  --scale S            scale of the headless window\n"
    "  --version, --help\n\n"
    "Files: .eml, .msg and .mbox are imported, .ics too, and address books as .vcf, .csv or\n"
    ".ldif; any other file is attached to a new letter.\n";

int main(int argc, char **argv) {
    app_run.start = now_s();
    sys_no_dumps(); // a crash must not write passwords and letters to the disk
    const char *script = NULL, *theme = NULL;
    bool demo = false;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i], *value = i + 1 < argc ? argv[i + 1] : NULL;
        if (str_eq(a, "--help") || str_eq(a, "-h")) return fputs(help, stdout), 0;
        if (str_eq(a, "--version")) return puts(APP_NAME " " APP_VERSION), 0;
        if (str_eq(a, "--demo")) demo = true;
        else if (str_eq(a, "--hidden")) app_run.hidden = true;
        else if (str_eq(a, "--compose") || str_eq(a, "--calendar")) continue;
        else if (str_eq(a, "--headless") && value) script = value, i++;
        else if (str_eq(a, "--theme") && value) theme = value, i++;
        else if (str_eq(a, "--size") && value) {
            if (sscanf(value, "%dx%d", &app_run.w, &app_run.h) != 2 || app_run.w < 200 || app_run.h < 200 || app_run.w > 8192 || app_run.h > 8192) return fprintf(stderr, "--size wants WxH, like 1280x800\n"), 2;
            i++;
        } else if (str_eq(a, "--scale") && value) {
            app_run.scale = (float)atof(value);
            if (!(app_run.scale >= .5f && app_run.scale <= 4)) return fprintf(stderr, "--scale wants a number from 0.5 to 4\n"), 2;
            i++;
        } else if (a[0] == '-') return fprintf(stderr, "Fosta does not know the option %s\n\n%s", a, help), 2;
    }
    app_run.headless = script != NULL;
    self_lock();
    if (app_run.headless) private_home();
    else if (demo) demo_home_begin(); // so the fence below leaves the person's own folders outside
    char handed[1000];
    handed_dir(handed, sizeof handed);
    const char *const ours[] = {dir_config(), dir_data(), dir_cache(), handed};
    for (int i = 0; i < COUNT(ours); i++) make_dirs(ours[i]);
    self_fence(ours, COUNT(ours));
    signal(SIGPIPE, SIG_IGN);
    signal(SIGXFSZ, SIG_IGN); // under a small ulimit -f a write fails and says so, instead of ending us
    loop_init();
    if (pipe(signal_pipe) == 0) {
        loop_watch(signal_pipe[0], POLLIN, on_signal_fd, NULL);
        struct sigaction sa = {.sa_handler = on_signal};
        sigaction(SIGTERM, &sa, NULL);
        sigaction(SIGINT, &sa, NULL);
    }
    if (!app_run.headless) {
        bus_start();
        if (!demo && !single_instance(argc, argv, second_start, NULL)) {
            if (!instance_silent()) return 0;
            settings_load(); // for the language
            instance_say(tr("Fosta is running already and does not answer. Wait a moment, or end it and start it again."));
            return 1;
        }
    }
    mail_files_begin(); // before anybody reads a file: the settings, the lock
    settings_load();
    if (theme) app_run.look = str_eq(theme, "light") ? 1 : str_eq(theme, "dark") ? 2 : 3;
    else if (app_run.headless) app_run.look = 2;
    if (!plat_init(app_run.headless)) die("no Wayland compositor was found; check that WAYLAND_DISPLAY is set");
    font_init();
    log_msg("fonts after %.1f ms", (now_s() - app_run.start) * 1000);
    app_begin(demo, argc, argv);
    box_warm(); // after the first window: the boxes that wait ready take nothing from its time
    if (app_run.headless) script_run(script);
    else loop_run();
    app_end();
    mail_files_end(5);
    loop_asides_end(5); // what is just being saved where the person chose
    return 0;
}
