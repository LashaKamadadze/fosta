// The running program: its window, the tray, the system's colours, what the
// mail engine and the desktop tell us. main.c only reads the options.
#include "mail/draft_json.h"
#include "app/calendar.h"
#include "app/compose.h"
#include "app/contacts.h"
#include "app/prefs.h"
#include "app/reader.h"
#include "app/shell.h"
#include "base/loop.h"
#include "pim/pim.h"
#include "net/net.h"
#include <math.h>
#include <sys/stat.h>

App app;
AppRun app_run = {.w = 1280, .h = 800, .scale = 1, .tray_unread = -1};

// ── Theme ───────────────────────────────────────────────────────
bool app_dark(void) {
    const int look = app_run.look ? app_run.look % 3 : cfg.theme;
    return look == 2 || (look != 1 && app_run.scheme != 2);
}
void app_theme_apply(void) {
    ui_set_accent(accent_color());
    ui_set_theme(app_dark());
    views_repaint();
}
static void on_scheme(int scheme, void *user) {
    (void)user;
    app_run.scheme = scheme;
    app_theme_apply();
}

// What is typed in the settings is written a moment later, and a name in the sidebar when its field is left. Nobody waits
// for that when the window goes, Fosta locks or the program ends (371). A rule that is not complete could only be thrown
// away, so it stays open as long as there is somebody who may come back to it
static void typed_kept(bool ends) {
    forms_keep();
    if (ends || !prefs_unfinished()) prefs_leave();
    sidebar_names_leave();
    calendar_names_leave();
}
static void letters_away(void *user) { (void)user; if (app.locked) typed_kept(false), reader_away(NULL), toasts_away(), notes_away(), reminders_away(); }
static void lock_now(void *user) {
    (void)user;
    app.locked = true;
    loop_post(letters_away, NULL); // the letters go out of memory, with the processes they are read in; not in the middle of a frame, where "Lock now" was pressed
    views_repaint();
}
void app_lock(void) { if (ui_finish_all(lock_now, NULL)) lock_now(NULL); } // what was typed before it goes where it was meant

// ── Lock after a while without input ────────────────────────────
static void idle_check(void *user) {
    (void)user;
    app_run.idle_timer = 0;
    if (!cfg.lock_on_idle || !lock_enabled() || cfg.lock_minutes <= 0 || app.locked) return;
    double left = cfg.lock_minutes * 60.0 - (now_s() - app_run.input);
    if (left <= 0) app_lock();
    else app_run.idle_timer = loop_timer(left + .5, idle_check, NULL);
}
static void idle_arm(void) {
    if (!app_run.idle_timer && cfg.lock_on_idle && cfg.lock_minutes > 0 && !app.locked) app_run.idle_timer = loop_timer(cfg.lock_minutes * 60.0, idle_check, NULL);
}

// ── The window ──────────────────────────────────────────────────
void frame_draw(void) {
    app.ui->reduce_motion = cfg.reduce_motion;
    app.ui->text_scale = cfg.text_scale > 0 ? cfg.text_scale : 1;
    ui_begin(app.ui);
    view_shell();
    ui_end(app.ui);
    win_present(app.win, app.ui->d);
    text_gc();
    if (!app_run.frames++) log_msg("first frame after %.1f ms", (now_s() - app_run.start) * 1000);
}

static void close_now(void *user) {
    (void)user;
    if (!ui_finish(app.ui, close_now, NULL)) return; // what was typed before it comes first
    if (cfg.tray && app_run.tray && tray_visible() && app.win) { // stays in the tray, where somebody can see it
        typed_kept(false);
        compose_window_gone();
        reader_away(app.ui);
        ui_free(app.ui);
        app.ui = NULL;
        win_close(app.win);
        app.win = NULL;
    } else app_quit();
}
static void unsure_say(void *user) { (void)user; if (app.ui) ui_repaint(app.ui); if (!http_unsure()) mail_sync_now(); }
static void unsure_news(void) { loop_post(unsure_say, NULL); } // from a thread of the network
void app_close(void) { loop_post(close_now, NULL); }

static bool in_front;
bool app_in_front(void) { return app.win && in_front; }
static void on_event(Window *w, const Event *e, void *user) {
    (void)user;
    if (w != app.win || !app.ui) return;
    switch (e->type) {
    case EV_FOCUS: in_front = e->focused; break;
    case EV_FRAME: frame_draw(); return;
    case EV_CLOSE: app_close(); return;
    case EV_KEY: case EV_TEXT: case EV_BUTTON: case EV_SCROLL: case EV_MOTION:
        app_run.input = now_s();
        idle_arm();
        break;
    default: break;
    }
    window_used(app.ui, e);
    if (key_held(app.ui, e) || lock_tail(e) || ahead_takes(app.ui, e)) return;
    if (!shell_event(e)) ui_event(app.ui, e);
}

static void window_show(void) {
    if (app.win) return;
    in_front = app_run.headless; // nobody else is there
    app.win = win_open(APP_NAME, app_run.w, app_run.h, 380, 480, on_event, NULL);
    app.ui = ui_new(app.win);
    app.ui->reduce_motion = cfg.reduce_motion;
    app.ui->text_scale = cfg.text_scale > 0 ? cfg.text_scale : 1;
    shell_reset();
    if (app_run.headless) headless_set_size(app.win, app_run.w, app_run.h, app_run.scale);
    win_redraw(app.win);
}
void app_raise(const char *token) {
    if (app_run.headless && app.win) return;
    window_show();
    win_activate(app.win, token);
}

// ── Tray ────────────────────────────────────────────────────────
enum { TRAY_OPEN = 1, TRAY_COMPOSE, TRAY_INBOX, TRAY_SYNC, TRAY_QUIT };
static void new_letter(void) { // from outside it is always a letter, also while the calendar is showing
    Draft d = {.account = account_first() ? account_first()->id : 0};
    if (app.ui && !app.locked) compose_open(&d);
}
static void tray_do(int id, void *user) {
    (void)user;
    switch (id) {
    case TRAY_OPEN: app_raise(NULL); break;
    case TRAY_COMPOSE: app_raise(NULL); new_letter(); break;
    case TRAY_INBOX: app_raise(NULL); cmd_run(CMD_GO_INBOX); break;
    case TRAY_SYNC: mail_sync_now(); break;
    case TRAY_QUIT: app_quit(); break;
    }
}
static void tray_activate(const char *token, void *user) {
    (void)user;
    app_raise(token);
}
static void tray_update(void) {
    if (app_run.headless) return;
    if (!cfg.tray) {
        if (app_run.tray) tray_hide();
        app_run.tray = false;
        app_run.tray_unread = -1;
        return;
    }
    int unread = smart_unread(SMART_ALL_INBOXES);
    if (app_run.tray && unread == app_run.tray_unread) return;
    app_run.tray = true;
    app_run.tray_unread = unread;
    char tip[200], inbox[200];
    if (unread) snprintf(tip, sizeof tip, tr("%d unread"), unread);
    else snprintf(tip, sizeof tip, "%s", tr("No unread mail"));
    if (unread) snprintf(inbox, sizeof inbox, "%s (%d)", tr("Inbox"), unread);
    else snprintf(inbox, sizeof inbox, "%s", tr("Inbox"));
    tray_show(brand_image(unread ? BRAND_TRAY_UNREAD : BRAND_TRAY, 64), tip, false);
    const TrayItem items[] = {
        {tr("Open Fosta"), TRAY_OPEN}, {inbox, TRAY_INBOX}, {.separator = true}, {tr("New letter"), TRAY_COMPOSE},
        {tr("Check for mail"), TRAY_SYNC}, {.separator = true}, {tr("Quit"), TRAY_QUIT},
    };
    tray_menu(items, COUNT(items), tray_do, tray_activate, NULL);
}

// ── What the mail engine tells us ───────────────────────────────
static void on_change(u32 what, void *user) {
    (void)user;
    if (what & (CH_BOXES | CH_EMAILS | CH_ACCOUNTS | CH_SETTINGS)) tray_update();
    if (what & CH_OUTBOX) stuck_check();
    if (what & CH_CERTS) letters_look_again(), pgp_stale();
    views_repaint();
}
static void on_settings(void *user) {
    (void)user;
    app_theme_apply();
    tray_update();
    idle_arm();
    smime_lists_allow(cfg.withdrawn);
}
static void on_clock(void *user) {
    (void)user;
    list_stale();
    views_repaint();
}
// The connection is another one, or stood still while the machine slept: no waiting for the engine's next attempt
static void on_network(bool up, void *user) { (void)user; if (up) mail_sync_now(); }
static void on_wake(void *user) { (void)user; mail_sync_now(); }
static void on_new(const Email *e, void *user) {
    (void)user;
    app_notify(e);
}

// ── Arguments, ours or those of a second start ──────────────────
static int newest_in(int box) { // the letter that came last, by our own numbers
    Query q = {.box = box};
    List l = mail_list(&q);
    int best = 0;
    for (int i = 0; i < l.n; i++) best = MAX(best, l.v[i]);
    return best;
}
static void argument_read(char **paths, int n, void *user) {
    (void)n, (void)user;
    const bool dates = str_ends(paths[0], ".ics");
    char err[256] = "", said[400] = "";
    contacts_brought(NULL, 0);
    if (!(dates ? cal_import(paths[0], files_calendar(), err) : contacts_bring(paths[0], err))) { shell_error(err[0] ? err : tr("This file could not be read.")); return; }
    int fresh = 0, newer = 0, known = 0;
    if (dates) cal_brought(&fresh, &newer, &known), events_said(fresh, newer, known, said, sizeof said);
    else contacts_brought(said, sizeof said); // how many there were, and what was left out
    if (!app.ui) return;
    ui_toast(app.ui, *said ? said : tr("Imported"), NULL, NULL, NULL);
    if (compose_busy(NULL)) return; // reading took a while, and something is being written by now: it stays in view
    if (dates) calendar_imported(); // to what came with it, not only to the calendar
    else cmd_run(CMD_GO_CONTACTS);
}
static void letter_read(char **paths, int n, void *user) {
    (void)n, (void)user;
    char err[256] = "";
    Mailbox *inbox = account_first() ? box_role(account_first()->id, ROLE_INBOX) : NULL;
    int before = inbox ? newest_in(inbox->id) : 0;
    if (!mail_import(paths[0], inbox ? inbox->id : 0, err)) { shell_error(err[0] ? err : tr("This file could not be read.")); return; }
    if (mail_imported()) ui_toast(app.ui, tr("Imported"), NULL, NULL, NULL); // else it was there already, which is said (mail_imports_over)
    go_box(inbox->id);
    int now = newest_in(inbox->id);
    const Email *there = email_get(mail_import_there()); // it was here already (788)
    if (now > before) open_thread(email_get(now)->thread); // it may lie far down by its date
    else if (there) open_thread(there->thread);
}
typedef struct { char *given, *path; struct stat st; } Opening; // path: NULL: it is no file, or not there
static void opening_look(void *user) { // on a worker: it may lie in a network folder that does not answer
    Opening *o = user;
    o->path = realpath(o->given, NULL);
    if (o->path && (stat(o->path, &o->st) || !S_ISREG(o->st.st_mode))) free(o->path), o->path = NULL;
}
static void opening_over(void *user) {
    Opening *o = user;
    if (o->path) { // anything else: a letter with the file attached
        Draft d = {0};
        OutFile f = {.path = o->path, .name = xstrdup(strrchr(o->path, '/') + 1), .size = (u64)o->st.st_size, .stamp = draft_stamp_of(&o->st)};
        vec_push(&d.files, f);
        compose_open(&d);
    } else {
        char text[768];
        snprintf(text, sizeof text, tr("“%.200s” could not be opened. Check that the file is still there."), o->given);
        shell_error(text);
    }
    free(o->given), free(o);
}
static void open_argument(const char *a) {
    if (str_istarts(a, "mailto:")) {
        Draft d = {0};
        draft_mailto(a, &d);
        compose_open(&d);
        return;
    }
    char *decoded = str_istarts(a, "file:") ? uri_to_path(a) : NULL;
    if (decoded) {
        open_argument(decoded);
        free(decoded);
        return;
    }
    if (str_ends(a, ".mbox")) { // into a mailbox with its name, and says so
        bring_over(&(char *){(char *)a}, 1);
        return;
    }
    if (str_ends(a, ".ics") || contacts_file(a)) files_read(&(char *){(char *)a}, 1, argument_read, NULL);
    else if (str_ends(a, ".eml") || str_ends(a, ".msg")) files_read(&(char *){(char *)a}, 1, letter_read, NULL);
    else {
        Opening *o = xcalloc(1, sizeof *o);
        o->given = xstrdup(a);
        work_post(opening_look, opening_over, o);
    }
}
static void act_on_arguments(int argc, char **argv) {
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (str_eq(a, "--compose")) new_letter();
        else if (str_eq(a, "--calendar")) cmd_run(CMD_GO_CALENDAR);
        else if (str_eq(a, "--size") || str_eq(a, "--scale") || str_eq(a, "--theme") || str_eq(a, "--headless")) i++;
        else if (a[0] != '-') open_argument(a);
    }
}
void second_start(int argc, char **argv, const char *token, void *user) {
    (void)user;
    app_raise(token);
    act_on_arguments(argc, argv);
}

// ── Beginning and end ───────────────────────────────────────────
static double sure; // until then nobody is asked about forms: it has been answered, or nobody is there to answer
static void quit_now(void *user) { (void)user; app_quit(); }
static bool say_unsaved(const char *why) { if (!app.ui) return false; ui_toast(app.ui, why, NULL, NULL, NULL); return true; }
void app_quit_sure(bool nobody) { sure = nobody ? INFINITY : now_s() + 30; app_quit(); }
void app_quit(void) {
    if (app_run.quitting || wipe_running(sure == INFINITY)) return; // it ends by itself when everything is deleted
    if (!ui_finish_all(quit_now, NULL)) return; // what was typed before it comes first, in every window
    if (now_s() > sure && forms_unsaved()) { // as Esc asks in each of them
        app_raise(NULL);
        ask_quit();
        return;
    }
    answers_flush(); // before the letters are closed: one of them may have to open
    if (!compose_close_all()) return;
    if (sure != INFINITY) forms_let_go(); // there was nothing in them, or it has been said
    app_run.quitting = true;
    loop_quit();
}

// The compositor has died or ended the session, and the program ends when this returns: nobody can be asked any more,
// so everything is kept as it is. The letters first, they lie open again at the next start
static void screen_gone(void) {
    ui_finish_now(); // what was typed and not looked at yet
    answers_flush();
    compose_send_rest(false);
    for (int i = 0; i < app.composers.n; i++) {
        Composer *c = app.composers.v[i];
        if (c->dead || !(c->touched || c->dirty) || (compose_empty(c) && !c->saved_once)) continue;
        for (int f = 0; f < FL_N; f++) field_commit(c, f);
        c->dirty = true; // also what was typed since the last frame looked
        compose_save(c);
    }
    typed_kept(true);
    keep_flush(2);
    settings_flush();
    keep_leave(.5);
    mail_shutdown(); // drafts, and what waits to be sent
    forms_end();
    keep_flush(1);
}

void app_begin(bool demo, int argc, char **argv) {
    plat_on_lost(screen_gone);
    if (!app_run.headless) {
        app_run.scheme = portal_color_scheme();
        portal_on_color_scheme(on_scheme, NULL);
        sys_on_clock(on_clock, NULL);
        sys_on_network(on_network, NULL);
        sys_on_wake(on_wake, NULL);
    }
    ui_set_accent(accent_color());
    ui_set_theme(app_dark());
    http_ask_desktop = portal_proxies;
    portal_on_proxies(http_ways_changed);
    http_unsure_news = unsure_news;
    app.demo = demo;
    app.sidebar_shown = true;
    app.query = (Query){.box = SMART_ALL_INBOXES, .threads = cfg.threads};
    app.locked = lock_enabled();
    settings_on_change(on_settings, NULL);
    settings_on_unsaved(say_unsaved);
    mail_on_change(on_change, NULL);
    mail_on_new(on_new, NULL);
    smime_lists_allow(cfg.withdrawn);
    mail_init(demo);
    cache_limit_apply();
    log_msg("mail after %.1f ms", (now_s() - app_run.start) * 1000);
    calendar_start();
    stuck_check();
    if (accounts_own() == 1) {
        Mailbox *inbox = box_role(account_first()->id, ROLE_INBOX);
        if (inbox) app.query.box = inbox->id;
    }
    app.setup_open = account_count() == 0;
    app_run.input = now_s();
    tray_update();
    if (!(app_run.hidden || (cfg.start_hidden && cfg.tray && argc == 1)) || app_run.headless || !cfg.tray) {
        window_show();
        act_on_arguments(argc, argv);
        idle_arm();
    }
    log_msg("ready to draw after %.1f ms", (now_s() - app_run.start) * 1000);
}
void app_end(void) {
    typed_kept(true);
    windows_close();
    settings_flush();
    list_clean_up();
    if (app.ui) ui_free(app.ui);
    if (app.win) win_close(app.win);
    vec_free(&app.selected);
    vec_free(&app.composers);
    tray_hide();
    plat_flush(); // off the screen at once: a letter on its way or a password may take some seconds yet, and nobody listens at the window (488)
    keep_leave(.5);
    mail_shutdown();
    forms_end();
    sys_stop();
    render_shutdown();
    plat_shutdown();
}
