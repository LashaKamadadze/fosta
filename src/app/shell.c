// The window: columns that fold as it gets narrow, the banner, our own title
// bar where the compositor draws none, and everything that lies on top.
#include "app/contacts.h"
#include "app/shell.h"
#include <math.h>
#include <time.h>

#define TITLE_H 36.0f
#define LIST_MIN 300.0f
#define READER_MIN 420.0f
#define LETTER_KEEP 500.0f // what a letter keeps at least beside the calendar: about 60 characters in a line

static struct {
    float lead, tail;
    float beside;         // so much of the window at the right belongs to the calendar beside the mail
    bool single, drawer, drawer_shown, button;
    char error[768];
    double error_at, error_until, offline_since, crossing_since, apart_since; // apart: one account has no connection while another one has
    int apart, apart_seen; // which one, and the one whose bar was closed
    Vec(char *) cut_short; // what stood in the bar when something newer came, and had not had its time
    Rect reader;          // where the open letter stands
    char title[200];
} sh;

float shell_lead(void) { return sh.lead; }
float shell_tail(void) { return app_lent() ? 0 : sh.tail; }
bool shell_single(void) { return sh.single; }
Rect reader_place(void) { return app_lent() ? rect(0, 0, app.ui->w, app.ui->h) : sh.reader; }
bool reader_has_keys(void) { return app.thread && ui_focus_within(app.ui, sh.reader); }
bool shell_drawer(void) { return sh.drawer; }
void shell_drawer_set(bool open) {
    sh.drawer = open && !sh.drawer_shown ? true : open;
    if (app.ui) ui_repaint(app.ui);
}
void shell_reset(void) { sh.title[0] = 0; sh.drawer = false; }
void shell_error(const char *text) {
    if (text && *text && sh.error[0] && !str_eq(text, sh.error) && now_s() < sh.error_at + ui_reading(sh.error)) vec_push(&sh.cut_short, xstrdup(sh.error));
    for (int i = sh.cut_short.n; text && i-- > 0;) if (str_eq(sh.cut_short.v[i], text)) free(sh.cut_short.v[i]), vec_del(&sh.cut_short, i);
    snprintf(sh.error, sizeof sh.error, "%s", text ? text : "");
    sh.error_at = now_s(), sh.error_until = sh.error_at + MAX(20, ui_reading(sh.error));
    if (app.ui) ui_repaint(app.ui);
}

static int fingers;
int shell_fingers(void) { return fingers; }
bool shell_event(const Event *e) {
    if (e->type == EV_SCROLL && e->smooth && !e->touch) fingers = 2;
    else if (fingers && (e->type == EV_BUTTON || e->type == EV_KEY)) fingers = 1;
    if (app.locked || app.palette_open || app.settings_open || app.shortcuts_open || app.setup_open) return false;
    if (e->type == EV_BUTTON && e->button == BTN_BACK) {
        if (e->down) cmd_run(CMD_BACK);
        return true;
    }
    return list_event(e) || reader_event(e);
}

// ── Our own title bar ───────────────────────────────────────────
void shell_edges(Rect full) {
    UI *ui = app.ui;
    static const struct { Cursor c; int dx, dy; } zones[] = { // corners last: they lie on top
        {CUR_N, 0, -1}, {CUR_S, 0, 1}, {CUR_W, -1, 0}, {CUR_E, 1, 0}, {CUR_NW, -1, -1}, {CUR_NE, 1, -1}, {CUR_SW, -1, 1}, {CUR_SE, 1, 1},
    };
    for (int i = 0; i < COUNT(zones); i++) {
        float g = zones[i].dx && zones[i].dy ? 10 : 5;
        Rect z = rect(zones[i].dx > 0 ? full.x + full.w - g : full.x, zones[i].dy > 0 ? full.y + full.h - g : full.y, zones[i].dx ? g : full.w, zones[i].dy ? g : full.h);
        Hit h = ui_hit(ui, ID("edge %d", i), z);
        if (h.hover) ui_cursor(ui, zones[i].c);
        if (h.pressed) win_start_resize(app.win, zones[i].c);
    }
}
bool shell_title(Rect *area, const char *title, void (*close)(void *user), void *user) {
    UI *ui = app.ui;
    if (win_decorated(app.win)) return false;
    Rect r = cut_top(area, TITLE_H);
    const Theme *t = ui->t;
    dl_rect(ui->d, r, t->ink, 0);
    Hit h = ui_hit(ui, ID("title bar"), r);
    if (h.double_clicked) win_toggle_maximize(app.win);
    else if (h.dragging) win_start_move(app.win);
    if (h.right_clicked) win_show_menu(app.win, ui->mx, ui->my);
    ui_text(ui, rect(r.x + 20, r.y, r.w - 160, r.h), T_SMALL, t->text2, -1, title);
    const struct { Icon icon; const char *name; } buttons[] = {
        {IC_CLOSE, tr("Close")}, {win_maximized(app.win) ? IC_COLLAPSE : IC_EXPAND, win_maximized(app.win) ? tr("Restore") : tr("Maximise")}, {IC_MINUS, tr("Minimise")},
    };
    for (int i = 0; i < COUNT(buttons); i++) {
        if (!ui_icon_button(ui, ID("window %d", i), rect(r.x + r.w - 12 - 32 * (float)(i + 1), r.y + 4, 28, 28), buttons[i].icon, buttons[i].name, BTN_SMALL)) continue;
        if (i == 0) close(user);
        else if (i == 1) win_toggle_maximize(app.win);
        else win_minimize(app.win);
    }
    return true;
}
static void close_main(void *user) { (void)user; app_close(); }
static void set_title(void) {
    char text[sizeof sh.title];
    const char *where = app.view == VIEW_CALENDAR ? tr("Calendar") : app.view == VIEW_CONTACTS ? tr("Contacts")
        : app.search[0] ? tr("Search") : app.query.label && label_get(app.query.label) ? label_get(app.query.label)->name : box_title(app.query.box);
    int unread = app.view == VIEW_MAIL && !app.search[0] && !app.query.label ? box_unread(app.query.box) : 0;
    if (unread) snprintf(text, sizeof text, "%.140s (%d) – %s", where, unread, APP_NAME);
    else snprintf(text, sizeof text, "%.140s – %s", where, APP_NAME);
    if (!strcmp(text, sh.title)) return;
    strcpy(sh.title, text);
    win_set_title(app.win, text);
}

// ── What is wrong, and what to do ───────────────────────────────
typedef struct { Icon icon; Color color; const char *text, *action; int what; bool closable; } Banner; // what: 1 accounts, 2 try again, 3 new files, 4 a letter that has not gone, 5 try again, for one of several
static const char *disk_words(void) { return tr("The disk is full. Nothing is kept on this computer until there is room on it."); }
static const char *named(const Account *a, const char *text) { // with several accounts: which of them it is about
    return accounts_own() < 2 || strstr(text, a->email) ? text : arena_printf(&app.ui->frame, "%s: %s", a->name && *a->name ? a->name : a->email, text);
}
// One server is out of reach and another one answers: nothing else in the window says that the mail of the first does not come (1040)
static const Account *apart(void) {
    const Account *a = NULL;
    for (int i = 0; i < account_count() && !a; i++) if (!account_at(i)->parent && account_at(i)->state == ACC_OFFLINE) a = account_at(i);
    if (!a || a->id != sh.apart) sh.apart = a ? a->id : 0, sh.apart_since = now_s();
    if (!a) sh.apart_seen = 0;
    return a && a->id != sh.apart_seen ? a : NULL;
}
// Letters on their way into another account. Most are there before anybody asks; more than a few take their time, and that is said, with how far they are
static const char *and_waiting(const char *text) {
    int to, all;
    bool slow;
    const int n = mail_crossing(&to, &all, &slow);
    return !n ? text : arena_printf(&app.ui->frame, "%s %s", text, n == 1 ? tr("A letter waits to go to another account.") : arena_printf(&app.ui->frame, tr("%d letters wait to go to another account."), n));
}
static bool crossing(Banner *b) {
    enum { SOON = 2, ONE = 5 };
    UI *ui = app.ui;
    int to, all;
    bool slow;
    const int n = mail_crossing(&to, &all, &slow);
    if (!n) { sh.crossing_since = 0; return false; }
    if (!sh.crossing_since) sh.crossing_since = now_s();
    const double shown = sh.crossing_since + (all > 1 ? SOON : ONE);
    if (now_s() < shown) { ui_repaint_in(ui, shown + .05 - now_s()); return false; }
    const Account *a = account_get(to);
    const char *where = !a ? NULL : a->parent ? sharer_name(a) : a->name && *a->name ? a->name : a->email;
    const char *text = all == 1 ? tr("A letter is still on its way to another account.")
        : where ? arena_printf(&ui->frame, tr("Letters on their way to %s: %d of %d are there."), where, all - n, all) : arena_printf(&ui->frame, tr("Letters on their way to other accounts: %d of %d are there."), all - n, all);
    if (slow) text = arena_printf(&ui->frame, "%s %s", text, tr("The server takes only so many in an hour. The others follow by themselves."));
    *b = (Banner){IC_FOLDER, ui->t->text2, text, NULL, 0, false};
    return true;
}
static bool banner_now(Banner *b) {
    UI *ui = app.ui;
    const Theme *t = ui->t;
    if (sh.error[0]) {
        *b = (Banner){IC_WARNING, t->danger, sh.error, NULL, 0, true};
        ui_repaint_in(ui, sh.error_until - now_s() + .01);
        return true;
    }
    for (int i = 0; i < account_count(); i++) {
        Account *a = account_at(i);
        if (a->state == ACC_AUTH) {
            *b = (Banner){IC_KEY, t->warn, a->error && *a->error ? named(a, a->error) : arena_printf(&ui->frame, tr("The server does not accept the password of %s any more."), a->email), tr("Sign in again"), 1, false};
            return true;
        }
        if (a->state == ACC_ERROR) {
            *b = (Banner){IC_WARNING, t->warn, a->error && *a->error ? named(a, a->error) : arena_printf(&ui->frame, tr("Mail for %s cannot be fetched just now. Fosta keeps trying."), a->email), tr("Try again"), 2, false};
            return true;
        }
    }
    if (mail_locked()) { // a keyring that is closed, or gone with the key in it
        if (mail_key_full()) { // no keyring to unlock (564)
            *b = (Banner){IC_WARNING, t->warn, disk_words(), tr("Try again"), 2, false};
            return true;
        }
        bool lost = mail_key_lost();
        *b = (Banner){IC_KEY, t->warn, lost ? tr("The key to the mail kept on this computer is gone. Nothing new is kept until you begin new files.")
            : tr("Your keyring is locked. Until you unlock it nothing is kept on this computer, and letters written earlier are not sent."), lost ? tr("Use new files") : tr("Unlock"), lost ? 3 : 2, false};
        return true;
    }
    OutItem o;
    int stuck;
    if (stuck_letter(&o, &stuck)) {
        bool same = true; // or no sentence but the last one is true of them all
        for (int i = 0; i < outbox_count(); i++) { OutItem x = outbox_at(i); same &= x.state != 2 || (x.doubt == o.doubt && !x.partly); }
        const char *text = stuck > 1 ? arena_printf(&ui->frame, !same ? tr("Something went wrong with %d letters you sent.") : o.doubt ? tr("%d letters may not have arrived.") : tr("%d letters could not be sent."), stuck)
            : arena_printf(&ui->frame, o.partly && !o.again ? tr("Your letter “%.120s” went out, but not to everybody.") : o.partly ? tr("Your letter “%.120s” went out, but at least one Bcc copy may not have arrived.") : o.doubt ? tr("Your letter “%.120s” may not have arrived.") : tr("Your letter “%.120s” could not be sent."), arena_clip(&ui->frame, o.subject, 120));
        *b = (Banner){IC_WARNING, o.doubt ? t->warn : t->danger, text, tr("Show"), 4, true};
        return true;
    }
    bool offline = account_count() && !mail_online();
    for (int i = 0; i < account_count(); i++) if (account_at(i)->state != ACC_OFFLINE) offline = false; // connecting for the first time is not being offline
    if (!offline) {
        enum { HICCUP = 10 };
        const Account *a = apart();
        sh.offline_since = 0;
        if (!a) return crossing(b);
        if (now_s() - sh.apart_since < HICCUP) { ui_repaint_in(ui, sh.apart_since + HICCUP + .05 - now_s()); return crossing(b); }
        *b = (Banner){IC_CLOUD_OFF, t->warn, and_waiting(arena_printf(&ui->frame, tr("Mail for %s cannot be fetched just now. Fosta keeps trying."), a->email)), tr("Try now"), 5, true};
        return true;
    }
    if (!sh.offline_since) sh.offline_since = now_s();
    if (now_s() - sh.offline_since < 2) { ui_repaint_in(ui, 2.05); return false; } // a hiccup is not worth a word
    int waiting = mail_pending(), letters = 0;
    for (int i = 0; i < outbox_count(); i++) letters += outbox_at(i).state <= 1;
    const char *text = letters == 1 ? tr("You are offline. One letter is waiting and will be sent when the connection is back.")
        : letters ? arena_printf(&ui->frame, tr("You are offline. %d letters are waiting and will be sent when the connection is back."), letters)
        : !waiting ? tr("You are offline. New mail will come when the connection is back.")
        : waiting == 1 ? tr("You are offline. One change is waiting and will be sent when the connection is back.")
        : arena_printf(&ui->frame, tr("You are offline. %d changes are waiting and will be sent when the connection is back."), waiting);
    *b = (Banner){IC_CLOUD_OFF, t->text2, text, tr("Try now"), 2, false};
    return true;
}
// The server would not do one thing for good, and in the window it has jumped back. The bar says why as soon as somebody is
// there to read it, one after the other
static const char *refused_words(const Account *a, const Heard *s) { // the disk is no account's, and a letter has its own name
    return arena_printf(&app.ui->frame, "%s", s->letter || str_eq(s->text, disk_words()) ? s->text : named(a, s->text));
}
static bool stands(const char *text) { return str_eq(text, sh.error) || (mail_key_full() && str_eq(text, disk_words())); } // the bar for a full disk says it as long as it is so
static void refused_say(void) {
    for (const char *said; app_in_front() && (said = mail_imports_over());) ui_toast(app.ui, said, NULL, NULL, NULL);
    if (sh.error[0] && now_s() > sh.error_until) sh.error[0] = 0;
    if (sh.error[0] && mail_key_full() && str_eq(sh.error, disk_words())) sh.error[0] = 0;
    if (!app_in_front()) return;
    if (!sh.error[0] && sh.cut_short.n) {
        char *again = sh.cut_short.v[sh.cut_short.n - 1];
        sh.cut_short.n--;
        shell_error(again);
        free(again);
    }
    for (int i = 0; i < account_count(); i++) {
        Account *a = account_at(i);
        while (a->news) { // said once, however often it comes meanwhile
            const char *words = a->says.n ? refused_words(a, &a->says.v[0]) : "";
            if (sh.error[0] && !stands(words)) break;
            bool letter;
            free(account_heard(a, &letter));
            if (*words && !stands(words)) shell_error(words);
        }
    }
}
static void banner(Rect *area) {
    UI *ui = app.ui;
    const Theme *t = ui->t;
    Banner b;
    refused_say();
    bool on = banner_now(&b);
    float grow = ui_anim(ui, ID("banner"), on ? 1 : 0, .16f);
    if (!on || grow <= 0) return;
    TextStyle st = ui_type(ui, T_BODY);
    const float line = roundf(19 * ui->text_scale), action = b.action ? ui_button_width(ui, IC_NONE, b.action, BTN_SMALL) : 0, close = b.closable ? 40 : 0;
    float room = area->w - 48 - action - close - 32;
    int lines = (int)lroundf(dl_paragraph(NULL, st, rect(0, 0, room, 0), line, 0, 0, b.text, -1) / line);
    const bool below = action > 0 && lines > 4; // beside the button there is too little room for the whole sentence
    if (below) room = area->w - 48 - close - 20, lines = (int)lroundf(dl_paragraph(NULL, st, rect(0, 0, room, 0), line, 0, 0, b.text, -1) / line);
    lines = CLAMP(lines, 1, 12); // large text in a narrow window: the end says what to do
    const float words = lines > 1 ? (float)lines * line + 22 : 40, whole = words + (below ? 32 : 0);
    Rect r = cut_top(area, roundf(whole * grow));
    dl_push_clip(ui->d, r, 0);
    dl_rect(ui->d, r, t->sheet, 0);
    dl_rect(ui->d, rect(r.x, r.y + r.h - 1, r.w, 1), t->line, 0);
    dl_icon(ui->d, b.icon, r.x + 20, r.y + (lines > 2 ? 11 + (line - 18) / 2 : (words - 18) / 2), 18, b.color); // beside the first line of a long one
    float x = r.x + 48;
    if (lines > 1) dl_paragraph(ui->d, st, rect(x, r.y + 11, room, words - 22), line, 12, t->text, b.text, -1);
    else ui_text(ui, rect(x, r.y, room, words), T_BODY, t->text, -1, b.text);
    const float right = r.x + r.w - 12 - (b.closable ? 32 : 0);
    if (b.action && ui_button(ui, ID("banner action"), below ? rect(x, r.y + words - 5, action, 28) : rect(right - action, r.y + (words - 28) / 2, action, 28), IC_NONE, b.action, BTN_SMALL)) {
        if (b.what == 1) settings_open(PAGE_ACCOUNTS);
        else if (b.what == 3) ask_new_key();
        else if (b.what == 4) stuck_show();
        else mail_sync_now();
    }
    if (b.closable && ui_icon_button(ui, ID("banner close"), rect(right, r.y + (lines > 2 ? 4 : (words - 32) / 2), 32, 32), IC_CLOSE, tr("Close"), 0)) { if (b.what == 4) stuck_seen(); else if (b.what == 5) sh.apart_seen = sh.apart; else sh.error[0] = 0; }
    ui_access(ui, ID("banner text"), r, "alert", b.text, NULL);
    dl_pop_clip(ui->d);
}

// ── Columns ─────────────────────────────────────────────────────
static void lead_button(Rect column, bool back) {
    UI *ui = app.ui;
    Rect r = rect(column.x + 12, column.y + 10, 32, 32);
    if (back) {
        const char *key = cmd_key(CMD_BACK);
        if (ui_icon_button(ui, ID("lead back"), r, IC_ARROW_LEFT, key ? arena_printf(&ui->frame, "%s|%s", tr("Back to the list"), key) : tr("Back to the list"), 0)) app.thread = 0;
    } else { // what it opens belongs to the view
        const char *name = app.view == VIEW_CALENDAR ? tr("Calendars") : app.view == VIEW_CONTACTS ? tr("Groups") : tr("Mailboxes");
        if (ui_icon_button(ui, ID("lead menu"), r, IC_SPLIT, name, 0)) sh.drawer = true;
    }
}
static float saved_height(void) {
    const char *v = setting_get("window.list_h");
    float share = v ? (float)atof(v) : .42f;
    return isfinite(share) ? CLAMP(share, .2f, .7f) : .42f;
}

static bool list_only_chosen(int thread) { // the one that is chosen is the one that is open
    const int one = app.selected.v[0];
    return app.query.threads ? one == thread : one == app.cursor && row_thread(one) == thread;
}
static void beside_button(Rect r) { // at the same place, whether it opens or closes
    UI *ui = app.ui;
    const char *key = cmd_key(CMD_BESIDE), *name = cmd_label(CMD_BESIDE);
    if (ui_icon_button(ui, ID("beside button"), rect(r.x + r.w - 44, r.y + 10, 32, 32), IC_CALENDAR, key ? arena_printf(&ui->frame, "%s|%s", name, key_text(key)) : name, beside_wanted() ? BTN_ON : 0)) cmd_run(CMD_BESIDE);
}
static void mail_columns(Rect r, bool folded) {
    UI *ui = app.ui;
    float lead = folded ? 44 : 0;
    int layout = cfg.layout;
    if (layout == 0 && r.w < LIST_MIN + READER_MIN) layout = 2; // no room for two columns
    if (layout == 1 && r.h < 560) layout = 2;
    sh.single = layout == 2;
    // The calendar takes from the list first and never from what the letter needs: rather than that it steps aside
    const Rect all = r;
    const float need = layout == 0 ? LIST_MIN + LETTER_KEEP : LETTER_KEEP, out = beside_cut(&r, need), least = READER_MIN + out * (LETTER_KEEP - READER_MIN);
    sh.button = all.w >= 480; // else the list's menu has it
    const float tail = sh.button && r.w == all.w ? 48 : 0;
    sh.beside = all.w - r.w;
    if (out >= 1) beside_edge(all, need);
    sh.tail = layout == 0 ? 0 : tail; // the list has the right end, until a letter has it
    if (layout == 2) {
        sh.lead = app.thread ? 44 : lead;
        sh.reader = app.thread ? r : (Rect){0};
        const int open = app.thread;
        const bool other = open && app.selected.n == 1 && !list_only_chosen(open); // what stands here is what the keys mean
        if (!open) view_list(r);
        else {
            if (other) app.thread = 0;
            view_reader(r);
            if (other && !app.thread) app.thread = open;
        }
        if (app.thread || folded) lead_button(r, app.thread != 0);
        return;
    }
    Rect list, reader = r, handle;
    if (layout == 0) {
        float w = CLAMP((float)cfg.list_w, LIST_MIN, r.w - least);
        list = cut_left(&reader, floorf(w));
        handle = rect(list.x + list.w - 1, r.y, 2, r.h);
    } else {
        list = cut_top(&reader, floorf(r.h * saved_height()));
        handle = rect(r.x, list.y + list.h - 1, r.w, 2);
    }
    sh.lead = lead;
    ui_toast_area(ui, list); // at the foot of the list, where one is looking; not across it and the letter
    view_list(list);
    if (folded) lead_button(list, false);
    sh.lead = 0;
    sh.tail = layout == 0 ? tail : 0;
    // One is chosen, and another one is open: what stands here is what the keys and the buttons mean
    int thread = app.thread;
    const bool one = app.selected.n == 1;
    bool aside = thread && one && !list_only_chosen(thread);
    if (aside) app.thread = 0;
    sh.reader = reader;
    if (!app.thread && !app.selected.n && app.search[0] && list_empty()) dl_rect(ui->d, reader, ui->t->ink, 0); // the list says it: one empty page is enough
    else view_reader(reader);
    if (aside && !app.thread) app.thread = thread;
    if (layout == 0) {
        dl_rect(ui->d, rect(list.x + list.w - 1, r.y, 1, r.h), ui->t->line, 0);
        float w = ui_splitter_to(ui, ID("list split"), handle, list.w, LIST_MIN, MIN(640, r.w - least), 384);
        ui_access(ui, ID("list split"), handle, "splitter", tr("Width of the list"), NULL);
        if (fabsf(w - list.w) >= 1) cfg.list_w = (int)w, settings_save(), ui_repaint(ui);
    } else {
        dl_rect(ui->d, rect(r.x, list.y + list.h - 1, r.w, 1), ui->t->line, 0);
        float h = ui_splitter_to(ui, ID("list split"), handle, list.h, r.h * .2f, r.h * .7f, r.h * .42f);
        ui_access(ui, ID("list split"), handle, "splitter", tr("Height of the list"), NULL);
        if (fabsf(h - list.h) >= 1) setting_set("window.list_h", arena_printf(&ui->frame, "%.3f", (double)(h / r.h))), ui_repaint(ui);
    }
}

static void columns(Rect r) {
    UI *ui = app.ui;
    float side = (float)CLAMP(cfg.side_w, 200, 320);
    float rest = app.view == VIEW_MAIL ? (cfg.layout == 0 ? LIST_MIN + READER_MIN : 480) : 600;
    bool fits = r.w >= side + rest, docked = fits && app.sidebar_shown;
    float shown = ui_anim(ui, ID("sidebar shown"), docked ? 1 : 0, fits ? .16f : 0);
    if (docked) sh.drawer = false;
    if (shown > 0) {
        Rect s = rect(r.x - side * (1 - shown), r.y, side, r.h);
        cut_left(&r, floorf(side * shown));
        if (docked || shown > 0) view_sidebar(s);
        if (docked && shown >= 1) {
            float w = ui_splitter_to(ui, ID("side split"), rect(s.x + side - 1, r.y, 2, r.h), side, 200, 320, 232);
            ui_access(ui, ID("side split"), rect(s.x + side - 1, r.y, 2, r.h), "splitter", tr("Width of the sidebar"), NULL);
            if (fabsf(w - side) >= 1) cfg.side_w = (int)w, settings_save(), ui_repaint(ui);
        }
    }
    sh.beside = 0;
    if (app.view == VIEW_MAIL) mail_columns(r, !docked);
    else {
        sh.single = false;
        sh.lead = docked ? 0 : 44;
        if (app.view == VIEW_CALENDAR) view_calendar(r);
        else view_contacts(r);
        if (!docked) lead_button(r, false);
    }
}

static void drawer(Rect r) {
    UI *ui = app.ui;
    float open = ui_anim(ui, ID("drawer"), sh.drawer ? 1 : 0, .18f);
    sh.drawer_shown = open > 0;
    if (open <= 0) return;
    float w = MIN((float)CLAMP(cfg.side_w, 200, 320) + 24, r.w - 56);
    dl_rect(ui->d, r, with_alpha(0xFF0A0F16, .5f * open), 0);
    Hit h = ui_hit(ui, ID("drawer ground"), r);
    Rect s = rect(r.x - w * (1 - open), r.y, w, r.h);
    dl_shadow(ui->d, s, 0, 28, 0, ui->t->shadow);
    ui_hit(ui, ID("drawer sheet"), s); // what lies under it stays out of reach
    view_sidebar(s);
    if (h.clicked || (sh.drawer && !ui_typing(ui) && ui_key(ui, KEY_ESC, 0))) sh.drawer = false;
}

// What was open or shown may be gone: deleted on another device, or an account came or went
static void keep_true(void) {
    list_has(0); // the rows as they are now, also where only the letter is showing: the selection and the cursor follow them
    const Thread *t = app.thread ? thread_get(app.thread) : NULL;
    if (app.thread && (!t || !t->emails.n)) app.thread = 0;
    // Nor does the cursor stand on a row that has gone, unless that is the letter that lies open beside a search
    if (app.view == VIEW_MAIL && app.cursor && !(app.thread && row_thread(app.cursor) == app.thread) && !list_has(app.cursor)) app.cursor = 0;
    // The mailbox one looks at has gone: its owner does not share it any more, or it was deleted on another device
    static struct { int box; char name[120], who[120]; } last;
    const Mailbox *at = app.query.box > 0 ? box_get(app.query.box) : NULL;
    if (at) {
        const Account *whose = account_get(at->account);
        last.box = at->id;
        snprintf(last.name, sizeof last.name, "%s", box_title(at->id));
        snprintf(last.who, sizeof last.who, "%s", whose && whose->parent ? sharer_name(whose) : "");
    } else if (app.query.box > 0 && app.query.box == last.box && !app.query.label && account_count()) {
        if (*last.who) ui_toast(app.ui, arena_printf(&app.ui->frame, tr("%s no longer shares “%s” with you."), last.who, last.name), NULL, NULL, NULL);
        last.box = app.thread = 0;
        const Mailbox *home = accounts_own() == 1 ? box_role(account_first()->id, ROLE_INBOX) : NULL;
        if (app.search[0]) search_home = app.query.box = home ? home->id : SMART_ALL_INBOXES; else go_box(home ? home->id : SMART_ALL_INBOXES);
    }
    // With one account its inbox is the place; the mailboxes may come only after the keyring has been opened
    const Mailbox *inbox = accounts_own() == 1 ? box_role(account_first()->id, ROLE_INBOX) : NULL;
    if (!inbox) return;
    if (app.query.box == SMART_ALL_INBOXES && !app.query.label) app.query.box = inbox->id, list_place_set(list_place());
    if (search_home == SMART_ALL_INBOXES) search_home = inbox->id;
}

// ── All of it ───────────────────────────────────────────────────
void view_shell(void) {
    UI *ui = app.ui;
    Rect full = rect(0, 0, ui->w, ui->h), r = full;
    dl_rect(ui->d, full, ui->t->ink, 0);
    static bool was_locked;
    if (was_locked != app.locked) was_locked = app.locked, windows_repaint();
    bool here = window_in_use(ui); // or the dialogs stand in a letter's window
    undo_check();
    keep_true();
    set_title();
    bool own = shell_title(&r, sh.title, close_main, NULL);
    if (app.locked) {
        view_lock();
        view_quit_question();
        if (own && !win_maximized(app.win)) shell_edges(full);
        return;
    }
    if (!setup_covers() && !(app.setup_open && !account_count())) { // behind that page nothing lives, or its keys would go there, and a letter that comes back would find it in the way
        banner(&r);
        columns(r);
        beside_drawer(r);
        if (app.view == VIEW_MAIL) {
            beside_view();
            if (sh.button || beside_shown()) beside_button(r);
        } else beside_away();
        drawer(r);
        compose_views(rect(r.x, r.y, r.w - sh.beside, r.h)); // beside the calendar, which is looked at while one writes. Over the columns, and before the shortcuts: Ctrl+K is a link while writing
        if (here) share_view();
        if (!letter_in_front()) reader_keys();
        commands_keys();
        if (here) forms_back(), view_event_editor(), view_contact_editor(), view_contact_card();
        view_palette();
        view_shortcuts();
    }
    view_settings();
    view_setup();
    if (here) view_preview();
    contacts_set_question();
    view_pickers();
    if (own && !win_maximized(app.win)) {
        shell_edges(full);
        dl_border(ui->d, full, ui->t->line, 0, 1);
    }
}
