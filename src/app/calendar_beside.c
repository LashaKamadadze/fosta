// The calendar beside the mail: one day in a column at the right, by the same planner that fills the calendar's own view.
// It lies beside the letter where there is room for both, and over it for a moment where there is not.
#include "app/calendar.h"
#include "app/reader.h"
#include "app/shell.h"
#include "sys/a11y.h"
#include <math.h>

enum { MIN_W = 240, MAX_W = 480, USUAL_W = 300 };
static struct {
    CalView view;       // its own planner: `cal` while it is drawn, see lend
    CalView kept;       // and the calendar's meanwhile
    bool ready;
    bool on, fits, over; // it is wanted beside the mail; there is room for it; it lies over the letter instead
    bool away;          // the calendar itself was looked at in between
    bool focus;         // it came over the letter: the keys are its own now
    int turn;           // asked for by the command, for the next frame: 1 the other way round, 2 open
    float w, seen;      // as wide as it was set; as wide as it is now
    Rect r;             // where it stands, w 0: nowhere
    Rect stood;         // and stood in the last frame: the keys are given out before it is drawn
    Day now, shows;     // the day it was when we last looked; the month in the popup
    u64 about; Day went, back; // the invitation it has gone to, the day of that, and where it was before
} b;

// ── A planner of its own ────────────────────────────────────────
static void read_settings(void *user) {
    (void)user;
    const char *w = setting_get("calendar.beside_w");
    b.w = CLAMP(w ? (float)atoi(w) : USUAL_W, MIN_W, MAX_W);
    b.on = str_eq(setting_get("calendar.beside"), "yes");
}
static void lend(void) {
    cal_setup();
    if (!b.ready) {
        b.ready = true;
        b.now = today();
        b.view = (CalView){.mode = CAL_DAY, .day = b.now, .week_days = 7, .beside = true, .ready = true, .hour_to = -1, .hour_wanted = true};
    }
    b.kept = cal;
    cal = b.view;
    cal.hour_h = b.kept.hour_h;
}
static void give_back(void) {
    b.view = cal;
    cal = b.kept;
    cal.hour_h = b.view.hour_h;
    b.view.asked = NULL, b.view.asked_only = false; // it belongs to its letter, and only this frame knows that one
}
static void to_today(void) { cal_go(today(), CAL_DAY), grid_scroll_to(-1); }

void beside_toggle(void) {
    b.turn = app.view == VIEW_MAIL ? 1 : 2;
    if (app.ui) ui_repaint(app.ui);
}
bool beside_shown(void) { return b.r.w > 0; }
bool beside_over(void) { return b.over; }
float beside_seen(void) { return b.r.w > 0 && !b.over ? b.seen : 0; }
bool beside_wanted(void) { return b.over || (b.fits && b.on); }
bool beside_shut(void) {
    const bool was = b.over;
    b.over = false;
    return was;
}
bool beside_has_keys(void) { return b.stood.w > 0 && !app_lent() && ui_focus_within(app.ui, b.stood); }
bool beside_new_event(void) {
    if (!b.r.w || app.view != VIEW_MAIL || app_lent()) return false;
    lend();
    cal_quick_open((Rect){0}, NULL);
    give_back();
    return true;
}
void beside_show(Span s) {
    if (!b.r.w || app.view != VIEW_MAIL) return;
    lend();
    cal_go(s.first, CAL_DAY);
    if (!s.all_day) grid_scroll_to(s.from);
    give_back();
}

void beside_imported(void) {
    i64 at;
    const CalEvent *e = event_get(imported_first(&at));
    if (e) beside_show(span_of(at, at + e->end - e->start, e->all_day, NULL));
}

// ── Its place ───────────────────────────────────────────────────
static void opened(void) { // today first; an open invitation is looked at anew
    lend();
    b.about = 0;
    cal.turned = 0;
    cal.day = today();
    grid_scroll_to(-1);
    give_back();
}
static void told_of(bool on) { a11y_say(arena_printf(&app.ui->frame, "%s: %s", tr(cmd_info(CMD_BESIDE)->name), on ? tr("On") : tr("Off")), false); } // the keyboard is with the letters, so nothing else tells it
float beside_cut(Rect *r, float need) {
    UI *ui = app.ui;
    static bool begun;
    if (!begun) begun = true, read_settings(NULL), settings_on_change(read_settings, NULL);
    b.r = (Rect){0};
    b.fits = r->w - need >= MIN_W;
    const int turn = b.turn;
    b.turn = 0;
    if (turn && b.fits) {
        const bool on = turn == 2 || !b.on;
        if (on && !b.on) opened();
        b.on = on;
        setting_set("calendar.beside", on ? "yes" : NULL);
        told_of(on);
    } else if (turn) {
        b.over = turn == 2 || !b.over;
        if (b.over) opened(), b.focus = true;
        else told_of(false);
    }
    if (b.fits) b.over = false;
    const float shown = ui_anim(ui, ID("beside shown"), b.fits && b.on, b.fits ? .16f : 0);
    b.seen = CLAMP(b.w, MIN_W, MAX(r->w - need, MIN_W));
    if (shown <= 0) return 0;
    const Rect all = *r;
    cut_right(r, floorf(b.seen * shown));
    b.r = rect(r->x + r->w, all.y, b.seen, all.h);
    return shown;
}

// ── What stands in it ───────────────────────────────────────────
// While an invitation is open its day is shown, and the time it asks for among what is there already. Afterwards it is again
// the day that was looked at before, unless somebody has turned the page meanwhile
static void follow_letter(void) {
    const CalEvent *e = reader_invitation();
    if (!e) {
        if (b.about && cal.day == b.went) cal_go(b.back, CAL_DAY), grid_scroll_to(cal.day == today() ? -1 : 7 * 60);
        b.about = 0;
        return;
    }
    const Span s = span_of(e->start, e->end, e->all_day, NULL);
    const i64 what[] = {app.thread, e->start, e->end, e->uid ? (i64)hash_str(e->uid) : 0};
    const u64 about = hash_bytes(what, sizeof what, 1) | 1;
    if (about != b.about) {
        if (!b.about || cal.day != b.went) b.back = cal.day;
        b.about = about;
        b.went = s.first;
        cal_choose(NULL);
        cal_go(s.first, CAL_DAY);
        if (!s.all_day) grid_scroll_to(s.from);
    }
    Item *it;
    const int n = items_between(s.first, s.last, &it);
    for (int i = 0; i < n && !cal.asked; i++) if (it[i].start == e->start && it[i].end == e->end && str_eq(it[i].e->uid, e->uid)) cal.asked = it[i].e;
    if (!cal.asked && !e->cancelled) cal.asked = e, cal.asked_only = true;
}
static void which_day(UI *ui, Rect head) { // the small month hangs from the name of the day
    const Id id = ID("beside month");
    const bool fresh = cal.pick;
    if (fresh) b.shows = cal.day, ui_popup_open(ui, id, head);
    cal.pick = false;
    Rect body;
    if (!ui_popup_begin(ui, id, MINI_W + 24, MINI_H + 24, &body)) return;
    if (fresh) mini_month_focus(ui, ID("beside mini"), cal.day);
    const Day got = mini_month(ui, ID("beside mini"), body.x + 12, body.y + 12, &b.shows, cal.day, cal.day, cal.day, false);
    ui_popup_end(ui);
    if (got == INT32_MIN) return;
    ui_popup_close(ui, id);
    cal_go(got, CAL_DAY);
}
static void column(UI *ui, Rect r) {
    const Theme *t = ui->t;
    const Rect whole = r;
    dl_rect(ui->d, r, t->desk, 0);
    dl_rect(ui->d, rect(r.x, r.y, 1, r.h), t->line, 0);
    cut_left(&r, 1);
    if (b.now != today()) { // it was open over midnight
        if (cal.day == b.now) cal_go(today(), CAL_DAY);
        b.now = today();
    }
    follow_letter();

    const Rect bar = cut_top(&r, BAR_H), head = rect(r.x, r.y, r.w, 35 + ui_line(ui, 33));
    const float y = bar.y + (BAR_H - 32) / 2;
    if (ui_icon_button(ui, ID("beside previous"), rect(bar.x + 8, y, 32, 32), IC_CHEVRON_LEFT, tr("Previous day"), 0)) cal_go(cal.day - 1, CAL_DAY);
    if (ui_icon_button(ui, ID("beside next"), rect(bar.x + 40, y, 32, 32), IC_CHEVRON_RIGHT, tr("Next day"), 0)) cal_go(cal.day + 1, CAL_DAY);
    if (cal.day != today()) {
        const char *name = tr("Today");
        const Rect at = rect(bar.x + 80, y, MIN(ui_button_width(ui, IC_NONE, name, BTN_PLAIN), bar.w - 80 - 52), 32);
        if (ui_button(ui, ID("beside today"), at, IC_NONE, name, BTN_PLAIN)) to_today();
        ui_tooltip(ui, ID("beside today"), at, tr("Go to today"));
    }

    // One stop of the Tab key for the whole day, and the arrows do the rest
    const Id day = ID("beside day");
    const Rect hours = rect(r.x, head.y + head.h, r.w, r.h - head.h);
    char name[96];
    day_text_long(name, sizeof name, cal.day);
    ui_focusable(ui, day, hours);
    if (b.focus) ui_focus(ui, day), a11y_say(name, false); // Orca names the drawer, and calls this a "grouping"
    b.focus = false;
    ui_access(ui, day, hours, "group", name, NULL);
    cal.new_at = head;
    cal.chosen_id = cal.day_id = 0;
    cal_planner(ui, r, 0);
    if (ui_has_focus(ui, day) && cal.chosen_id) ui_access_active(ui, day, cal.chosen_id);
    if (!cal.event && ui_focus_visible(ui, day)) ui_focus_ring(ui, inset(hours, 2, 2), 6);
    which_day(ui, rect(head.x + 56, head.y, MIN(head.w - 56, 180), head.h - 4));
    cal_take_files(ui, whole, inset(whole, 2, 2), 0);
    if (!b.over && !ui_focus_within(ui, whole)) return;
    cal_keys(ui);
    if (ui_typing(ui) || !ui_key(ui, KEY_ESC, 0)) return;
    if (b.over) told_of(false);
    b.over = false;
    if (app.thread) reader_focus(); else list_focus();
}
void beside_away(void) { b.away = true; }
static void planner(void) {
    UI *ui = app.ui;
    const bool came = b.away; // from the calendar: what hangs open there stays there. Here it would take the first click
    b.away = false;
    ui_push_id(ui, ID("beside"));
    lend();
    if (b.r.w > 0) column(ui, b.r);
    b.stood = b.r;
    if (!came) cal_card_view(), cal_quick_view();
    give_back();
    ui_pop_id(ui);
}
void beside_view(void) { if (!b.over) planner(); }
void beside_edge(Rect r, float need) { // r: all that it shares with the mail
    UI *ui = app.ui;
    const Id id = ID("beside split");
    const Rect at = rect(b.r.x - 1, r.y, 2, r.h);
    const float w = ui_splitter_right(ui, id, at, b.seen, MIN_W, MIN(MAX_W, r.w - need), USUAL_W);
    ui_access(ui, id, at, "splitter", tr("Width of the calendar"), NULL);
    if (fabsf(w - b.seen) >= 1) {
        b.w = w;
        setting_set("calendar.beside_w", arena_printf(&ui->frame, "%.0f", (double)w));
        ui_repaint(ui);
    }
    if (ui_let_go(ui, id)) settings_now(); // now, and not in a moment that may not come
}
void beside_drawer(Rect r) {
    UI *ui = app.ui;
    if (app.view != VIEW_MAIL) b.over = false, b.r = b.stood = (Rect){0};
    if (!ui_drawer_begin(ui, ID("beside over"), &b.over, r, MIN(b.w + 24, r.w - 56), true, &b.r)) return;
    ui_access(ui, ID("beside over"), b.r, "dialog", tr(cmd_info(CMD_BESIDE)->name), NULL);
    planner();
    beside_button(r);
    commands_keys_over();
    ui_modal_end(ui);
}

// ── An event about a letter ─────────────────────────────────────
const char *cal_letter_title(void) {
    const int *v;
    const Email *e = list_dragged(&v) ? email_get(v[0]) : NULL;
    return subject_base(e ? e->subject : "");
}
static int calendar_for(int account) { // that of the account the letter came to, or else where new ones go
    const Calendar *usual = cal_get(cal_default());
    const Account *a = account_get(account);
    if (a && a->parent) account = a->parent;
    for (int i = 0; usual && usual->account != account && i < cal_count(); i++) if (cal_at(i)->account == account && !cal_at(i)->readonly) return cal_at(i)->id;
    return usual ? usual->id : 0;
}
void cal_event_from(const int *emails, int n, const Span *s) {
    const Email *e = NULL;
    for (int i = 0; i < n; i++) {
        const Email *x = email_get(emails[i]);
        if (!x) continue;
        if (e && x->thread != e->thread) { ui_toast(app.ui, tr("This is for one conversation. Several are selected."), NULL, NULL, NULL); return; }
        if (!e || (e->flags & F_DRAFT && !(x->flags & F_DRAFT)) || (x->date >= e->date && !(x->flags & F_DRAFT))) e = x;
    }
    if (!e) return;
    if (!cal_default()) { ui_toast(app.ui, cal_nowhere(), NULL, NULL, NULL); return; }
    Span when;
    if (s) when = *s;
    else { // the next half hour of the day that is looked at
        lend();
        const Day looked = cal.day;
        if (!b.r.w) cal.day = today();
        when = said_span(&(Said){0}, NULL);
        cal.day = looked;
        give_back();
    }
    CalEvent blank = {.calendar = calendar_for(e->account), .busy = true, .title = (char *)subject_base(e->subject), .all_day = when.all_day}, *new = event_copy(&blank);
    span_times(when, when.all_day, NULL, &new->start, &new->end);
    if (!when.all_day) vec_push(&new->alarms, 10);
    Addrs to = {0}, cc = {0};
    if (!(e->flags & (F_BULK | F_NOTICE))) draft_answers(e->id, true, &to, &cc); // a machine does not come to a meeting
    const Addrs *who[] = {&to, &cc};
    for (int k = 0; k < 2; k++) for (int i = 0; i < who[k]->n; i++) {
        const Addr *a = &who[k]->v[i];
        if (addr_valid(a->email) && !email_is_mine(a->email)) vec_push(&new->guests, ((Guest){.name = xstrdup(person_name(a->email, a->name)), .email = xstrdup(a->email)}));
    }
    addrs_free(&to), addrs_free(&cc);
    event_editor_open(new, new->start, new->end);
    event_editor_uninvited();
    event_free(new);
}
