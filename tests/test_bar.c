// uses: app/[b-l]*.c app/[n-r]*.c app/se*.c app/sha*.c app/si*.c app/[t-z]*.c base/*.c crypto/*.c draw/*.c font/*.c html/*.c mail/*.c net/*.c pim/*.c sys/*.c ui/*.c wl/*.c
// The bar over the window when there is no connection: with one account and with two, with letters that wait, and behind a proxy, which has a reason of its own.
#include "app/shell.h"
#include "base/loop.h"
#include "mail/model.h"
#include "pim/pim.h"
#include "ui/ui_impl.h"
#include "app_alone.h"
#include <unistd.h>

static bool online;
static int letters_out;
static bool bar_online(void) { return online; }
static int bar_count(void) { return letters_out; }
static OutItem bar_item(int i) { return (OutItem){.id = i + 1, .subject = "x", .to = "y", .state = 0}; }
#define mail_online bar_online
#define outbox_count bar_count
#define outbox_at bar_item
static double unsure_for;
static double bar_unsure(void) { return unsure_for; }
#define http_unsure bar_unsure
static bool unwritten;
static bool bar_unwritten(void) { return unwritten; }
#define pgp_withdrawn_unwritten bar_unwritten
static bool locked, no_room;
static int key_comes; // after so many questions. 0: it does not
static bool bar_locked(void) { const bool was = locked; if (key_comes && !--key_comes) locked = no_room = false; return was; }
static bool bar_no_room(void) { return no_room; }
#define mail_locked bar_locked
#define mail_key_full bar_no_room
#include "../src/app/shell.c"
#undef pgp_withdrawn_unwritten
#undef mail_locked
#undef mail_key_full
#undef mail_online
#undef outbox_count
#undef outbox_at
#undef http_unsure

void script_run(const char *path) { (void)path; }
static int bad;
#define CHECK(x, ...) do { if (!(x)) { bad++; printf("%s:%d: %s ", __FILE__, __LINE__, #x); printf(" " __VA_ARGS__); puts(""); } } while (0)
#define PROXY "The proxy 10.0.0.1 wants a name and password. Put them into HTTPS_PROXY: http://name:password@host:port."
static const char *bar(void) { // what it says now, when it has been so for a while
    static char text[2000];
    Banner b = {0};
    sh.offline_since = sh.apart_since = now_s() - 60;
    const Account *a = apart();
    if (a) sh.apart_since = now_s() - 60;
    snprintf(text, sizeof text, "%s", banner_now(&b) ? b.text : "");
    return text;
}
int main(void) {
    char dir[] = "/tmp/fosta-bar-XXXXXX", cmd[100];
    if (!mkdtemp(dir)) return 1;
    const char *vars[] = {"HOME", "XDG_DATA_HOME", "XDG_CONFIG_HOME", "XDG_CACHE_HOME", "XDG_RUNTIME_DIR"};
    for (int i = 0; i < COUNT(vars); i++) setenv(vars[i], dir, 1);
    setenv("DBUS_SESSION_BUS_ADDRESS", "unix:path=/nonexistent", 1);
    loop_init();
    if (!plat_init(true)) return 1;
    font_init();
    settings_load();
    mail_init(true);
    app.demo = true;
    app.win = win_open("Test", 1280, 800, 380, 480, NULL, NULL);
    app.ui = ui_new(app.win);
    CHECK(account_count() >= 2);
    Account *a = account_at(0), *b = account_at(1);
    unsure_for = 2.9; // the desktop has been asked about a proxy, and is silent
    CHECK(!*bar(), "%s", bar());
    unsure_for = 3;
    CHECK(str_starts(bar(), "Your desktop does not say whether there is a proxy."), "%s", bar());
    Banner way = {0};
    CHECK(banner_now(&way) && str_eq(way.action, "Connect without one") && way.what == 7);
    unsure_for = 0;
    unwritten = true; // a letter withdrew a key, and the disk did not take it: nobody but the bar says so
    CHECK(banner_now(&way) && strstr(way.text, "could not be written down. Until Fosta is closed it is not used.") && str_eq(way.action, "Try again") && way.what == 8, "%s", bar());
    // No bar of an account, of a proxy or of a letter hides that. Only one that says why nothing is kept goes first, and that one says it too
    for (int i = 0; i < 8; i++) {
        a->state = i == 1 ? ACC_AUTH : i == 2 ? ACC_ERROR : i == 3 ? ACC_OFFLINE : ACC_OK;
        unsure_for = i == 4 ? 3 : 0, letters_out = i == 5;
        locked = i > 5, no_room = i == 7;
        const char *says = bar(), *first = i == 6 ? "Your keyring is locked." : i == 7 ? "The disk is full." : "Somebody has withdrawn a key";
        CHECK(str_starts(says, first) && strstr(says, "Somebody has withdrawn a key, and that could not be written down."), "%d: %s", i, says);
    }
    a->state = ACC_OK, locked = no_room = unwritten = false;
    // The disk was full, and a worker finds the key while the bar is being made: nobody is told of a keyring that is locked. There may be none at all
    for (int i = 1; i < 3; i++) {
        locked = true, no_room = i == 2, key_comes = i;
        const char *says = bar();
        CHECK(i == 1 ? !*says : str_starts(says, "The disk is full."), "%d: %s", i, says);
        key_comes = 0, locked = no_room = false;
    }
    // who is away (1: the first, 2: the second), whether by a proxy, so many letters wait; what the bar has to say, and what it must not
    static const struct { int away, by, letters; const char *says, *also, *never; } CASES[] = {
        {0, 0, 0, NULL, NULL, NULL},
        {3, 0, 0, "You are offline. New mail will come", NULL, "proxy"}, {3, 0, 1, "One letter is waiting", NULL, "proxy"}, {3, 0, 4, "4 letters are waiting", NULL, "proxy"},
        {3, 3, 0, "You are offline.", PROXY, NULL}, {3, 3, 1, "One letter is waiting", PROXY, NULL}, {3, 2, 4, "4 letters are waiting", PROXY, NULL},
        {1, 0, 0, "Mail for ", NULL, "proxy"}, {1, 1, 0, "Mail for ", PROXY, NULL}, {2, 2, 2, "Mail for ", PROXY, NULL}, {2, 1, 0, "Mail for ", NULL, "proxy"}};
    for (int i = 0; i < COUNT(CASES); i++) {
        for (int k = 0; k < account_count(); k++) {
            Account *x = account_at(k);
            const int bit = x == a ? 1 : x == b ? 2 : 0;
            const bool away = CASES[i].away == 3 || CASES[i].away & bit;
            x->state = away ? ACC_OFFLINE : ACC_OK;
            x->proxy = away && CASES[i].by & bit;
            free(x->error);
            x->error = away ? xstrdup(x->proxy ? PROXY : "There is no network connection. Connect to a network and try again.") : NULL;
            x->told = x->news = false;
        }
        online = !CASES[i].away;
        letters_out = CASES[i].letters;
        const char *is = bar();
        CHECK(CASES[i].says ? strstr(is, CASES[i].says) != NULL : !*is, "%d: %s", i, is);
        CHECK(!CASES[i].also || strstr(is, CASES[i].also), "%d: %s", i, is);
        CHECK(!CASES[i].never || !strstr(is, CASES[i].never), "%d: %s", i, is);
        if (CASES[i].away == 1 || CASES[i].away == 2) CHECK(strstr(is, (CASES[i].away == 1 ? a : b)->email) != NULL, "%d: whose: %s", i, is);
    }
    mail_shutdown();
    snprintf(cmd, sizeof cmd, "rm -rf %s", dir);
    if (system(cmd)) bad++;
    printf("bar: %s\n", bad ? "not good" : "all good");
    return bad > 0;
}
