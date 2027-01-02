// uses: app/[a-l]*.c app/pa*.c app/prefs_*.c app/prev*.c app/print.c app/r*.c app/s[ce]*.c app/sh*.c app/si*.c app/[t-z]*.c base/*.c crypto/*.c draw/*.c font/*.c html/*.c mail/*.c net/*.c pim/*.c sys/*.c ui/*.c wl/*.c
// "Delete everything": nothing asks to be saved behind it, nothing is written after it, and what a keyring keeps that is not running just now is said
#include "sys/sys.h"
static void test_del(const char *account, const char *kind);
static SecretStore test_where(const char *account, const char *kind);
#define secret_del test_del
#define secret_where test_where
#include "app/prefs.c"
#undef secret_del
#undef secret_where
#include "app/compose.h"
#include "app/shell.h"
#include "steady.h"
#include <sys/stat.h>

static int bad;
#define CHECK(c) do { if (!(c)) bad++, printf("%s:%d: %s\n", __FILE__, __LINE__, #c); } while (0)
static bool elsewhere; // the keys are in a keyring that does not run. Only the list "where" knows of them, as in sys/secret.c
static bool knows(void) { char p[1200]; snprintf(p, sizeof p, "%s/secrets/where", dir_data()); return elsewhere && !access(p, F_OK); }
static void test_del(const char *account, const char *kind) { if (!elsewhere) secret_del(account, kind); }
static SecretStore test_where(const char *account, const char *kind) { return knows() ? SECRET_SERVICE : elsewhere ? SECRET_NOWHERE : secret_where(account, kind); }
static int there; // files
static int count_one(const char *path, const struct stat *sb, int flag, struct FTW *f) {
    (void)sb, (void)f;
    if (flag == FTW_F) there++, printf("  %s\n", path);
    return 0;
}
static bool nothing_left(void) {
    there = 0;
    nftw(dir_data(), count_one, 16, FTW_PHYS), nftw(dir_cache(), count_one, 16, FTW_PHYS), nftw(dir_config(), count_one, 16, FTW_PHYS);
    return !there;
}
static void begin_again(void) {
    char p[1200];
    snprintf(p, sizeof p, "%s/secrets", dir_data());
    make_dirs(p), make_dirs(dir_config()), make_dirs(dir_cache());
    app_run.quitting = false;
}
int main(void) {
    char dir[] = "/tmp/test-wipe-all-XXXXXX", p[1200];
    if (!mkdtemp(dir)) return 1;
    static const char *const vars[] = {"HOME", "XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_CACHE_HOME", "XDG_STATE_HOME", "XDG_RUNTIME_DIR"};
    for (int i = 0; i < COUNT(vars); i++) setenv(vars[i], dir, 1);
    setenv("DBUS_SESSION_BUS_ADDRESS", "unix:path=/nonexistent/bus", 1); // the keys lie in a file
    app_run.headless = true;
    loop_init();
    settings_load();
    CHECK(plat_init(true));
    font_init();
    app_begin(false, 1, (char *[]){"fosta", NULL});
    live(.3);
    app.setup_open = false;

    // A letter lies open, and its last words are not on the disk yet. The question has said that it goes
    Draft d = {0};
    Composer *c = compose_open(&d);
    live(.2);
    addr_add(&c->d.to, NULL, "zaza@example.org");
    editor_insert_text(c->ed, "Private", 7);
    c->dirty = true, compose_save(c);
    CHECK(COMES(keep_state(c->num) == KEEP_DONE));
    editor_insert_text(c->ed, " and more", 9);
    c->dirty = c->touched = true;
    autostart_set(true, false);
    CHECK(autostart_get());
    wipe_everything();
    CHECK(COMES(!wipe.on));
    live(1.5);
    CHECK(app_run.quitting);
    for (int i = 0; i < app.composers.n; i++) CHECK(app.composers.v[i]->dead && !app.composers.v[i]->asking);
    keep_flush(5);
    CHECK(nothing_left() && !autostart_get()); // or it would welcome him at every login

    // The keyring that has the keys is not running: that is said, and nobody is told that all of it is gone
    begin_again();
    elsewhere = true;
    snprintf(p, sizeof p, "%s/secrets/where", dir_data());
    CHECK(write_file(p, "x", 1, 0600));
    wipe_everything();
    CHECK(COMES(wipe.files && !wipe.keys));
    live(.3);
    CHECK(wipe.left && !access(p, F_OK));
    CHECK(wipe_running(true) == false);
    // It runs, and everything goes, also the list that says what it has
    begin_again();
    elsewhere = false;
    static const char list[] = "fosta-where 1 0123456789abcdef0123456789abcdef\n"; // one that can be read: with rubbish in it nobody could say that all is gone
    CHECK(write_file(p, list, sizeof list - 1, 0600));
    wipe_everything();
    CHECK(COMES(!wipe.on));
    CHECK(!wipe.left && nothing_left());

    char cmd[100];
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", dir);
    if (system(cmd)) bad++;
    puts(bad ? "wrong" : "ok");
    fflush(stdout);
    _exit(bad > 0);
}
