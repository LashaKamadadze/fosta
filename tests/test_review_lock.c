// uses: app/[b-l]*.c app/[n-r]*.c app/se*.c app/sharing.c app/shell.c app/sidebar.c app/[t-z]*.c base/*.c crypto/*.c draw/*.c font/*.c html/*.c mail/*.c net/*.c pim/*.c sys/*.c ui/*.c wl/*.c
// The app lock has to cover a letter that stands in a window of its own.
#include "../src/app/shared.c"
#include "app_alone.h"
#include "review.h"
#include "steady.h"

static bool now_there(const char *what) { return ui_access_find(letters.v[0]->ui, what, NULL, &(Rect){0}); }
static bool shows(const char *what) { win_redraw(letters.v[0]->win); return COMES(now_there(what)); }
static bool hides(const char *what) { win_redraw(letters.v[0]->win); return COMES(!now_there(what)); }
int main(void) {
    char dir[] = "/tmp/fosta-review-XXXXXX", cmd[100];
    if (!mkdtemp(dir)) return 1;
    const char *vars[] = {"HOME", "XDG_DATA_HOME", "XDG_CONFIG_HOME", "XDG_CACHE_HOME", "XDG_RUNTIME_DIR"};
    for (int i = 0; i < COUNT(vars); i++) setenv(vars[i], dir, 1);
    setenv("DBUS_SESSION_BUS_ADDRESS", "unix:path=/nonexistent", 1);
    loop_init();
    if (!plat_init(true)) return 1;
    font_init();
    ui_set_theme(true);
    settings_load();
    mail_init(true);
    app.demo = true;
    Email *e = NULL;
    for (int i = 1; !e && i < 6000; i++) { e = email_get(i); if (e && (!e->subject || !*e->subject || !e->thread)) e = NULL; }
    open_message_window(e->thread, 0);
    HOLDS(shows(e->subject), "the letter is there while nothing is locked");
    app.locked = true;
    HOLDS(hides(e->subject), "a letter in a window of its own stays readable while the app is locked");
    app.locked = false;
    HOLDS(shows(e->subject), "and it comes back");
    windows_close();
    mail_shutdown();
    snprintf(cmd, sizeof cmd, "rm -rf %s", dir);
    if (system(cmd)) puts("could not clean up");
    return review_end();
}
