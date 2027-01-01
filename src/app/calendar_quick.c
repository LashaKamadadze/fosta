// "What and when" on one line: understood while it is typed.
#include "app/calendar.h"
#include "app/shell.h"
#include "sys/a11y.h"
#include <math.h>
#include <time.h>

static struct {
    bool open, drawn, started;
    Span base;
    Rect anchor;
    Buf text;
    Said said;
    int calendar;
    Addrs guests;
    char dismissed[64]; // a person who was not meant
    char *uid;          // of the event that this becomes
} q;

Span said_span(const Said *w, const Span *base) {
    int minute;
    Day now = day_of(time(NULL), NULL, &minute), a, b;
    Span s;
    if (base) s = *base;
    else {
        // The next half hour, on the day that is open
        cal_period(cal.day, cal.mode, &a, &b);
        s.first = now >= a && now <= b && cal.mode != CAL_MONTH ? now : cal.day;
        s.from = s.first == now ? MIN((minute + 29) / 30 * 30, 23 * 60 + 30) : 9 * 60;
        s.last = s.first;
        s.to = MIN(s.from + 60, DAY_MIN);
        s.all_day = false;
        if (s.first == now && minute > 23 * 60 + 30 && !w->has_time) s.first = ++s.last, s.from = 0, s.to = 60; // the next half hour is tomorrow's
        if (w->has_date && !w->has_time) s.all_day = true, s.from = 0, s.to = DAY_MIN;
    }
    int len = s.all_day || !base ? 60 : (s.last - s.first) * DAY_MIN + s.to - s.from;
    if (w->has_date) {
        int days = s.all_day || s.last > s.first ? s.last - s.first : 0;
        s.first = w->date;
        s.last = w->date + (w->date_to > w->date ? w->date_to - w->date : s.all_day ? days : s.last > s.first ? days : 0);
        if (w->date_to > w->date && !w->has_time) s.all_day = true;
    } else if (w->has_time && !base && s.first == now && w->from < minute) s.first++, s.last++;
    if (w->has_time) {
        int end = w->has_end && w->to > w->from ? w->to : w->from + len, far = MAX(w->date_to - w->date, 0) * (w->has_date ? 1 : 0);
        s.all_day = false;
        s.from = w->from;
        s.last = s.first + far + (end - 1) / DAY_MIN;
        s.to = end - (end - 1) / DAY_MIN * DAY_MIN;
    }
    if (s.all_day) s.from = 0, s.to = DAY_MIN;
    return s;
}
void said_rule(const Said *w, Span s, char *out, int n) {
    Repeat r;
    repeat_parse(w->rrule, s.first, &r);
    if (w->any_day) r.days = 1u << day_weekday(s.first);
    repeat_write(&r, s.first, s.all_day, NULL, out, n);
}
CalEvent *event_from_said(const Said *w, const Span *base, int calendar) {
    CalEvent blank = {.calendar = calendar, .busy = true, .title = (char *)w->title, .place = (char *)w->place};
    CalEvent *e = event_copy(&blank);
    Span s = said_span(w, base);
    char own[200];
    said_rule(w, s, own, sizeof own);
    if (*own) e->rrule = xstrdup(own);
    e->all_day = s.all_day;
    span_times(s, s.all_day, NULL, &e->start, &e->end);
    if (!s.all_day) vec_push(&e->alarms, 10);
    Addrs who = {0};
    if (*w->guests) addrs_parse(w->guests, &who);
    for (int i = 0; i < who.n; i++) {
        Guest g = {.name = xstrdup(person_name(who.v[i].email, who.v[i].name)), .email = xstrdup(who.v[i].email)};
        vec_push(&e->guests, g);
    }
    addrs_free(&who);
    return e;
}

void cal_quick_open(Rect anchor, const Span *s) {
    if (!cal_default()) { ui_toast(app.ui, cal_nowhere(), NULL, NULL, NULL); return; }
    if (anchor.w <= 0) anchor = cal.new_at;
    if (cal.beside) anchor = cal_aside(app.ui, anchor, MIN(372, app.ui->w - 16), ui_line(app.ui, 180));
    q.open = true;
    q.started = false;
    q.drawn = s != NULL;
    q.base = s ? *s : (Span){0};
    q.anchor = anchor;
    q.calendar = cal_default();
    q.dismissed[0] = 0;
    addrs_free(&q.guests);
    q.guests = (Addrs){0};
    cal_set_text(&q.text, "");
    q.said = (Said){0};
    free(q.uid);
    q.uid = event_new_uid();
    ui_popup_open(app.ui, fixed_id("cal-quick"), anchor);
    ui_repaint(app.ui);
}
bool cal_quick_span(Span *s) {
    if (!q.open || (!q.drawn && !q.said.has_date && !q.said.has_time)) return false;
    *s = said_span(&q.said, q.drawn ? &q.base : NULL);
    return true;
}
const char *cal_quick_title(void) { return q.open ? q.said.title : ""; }
// "Lunch with Ana": who that may be
static bool guess_guest(UI *ui, Addr *out, const char **word) {
    const char *with = NULL;
    for (const char *p = q.said.title; (p = str_ifind(p, "with ")); p += 5) if (p == q.said.title || p[-1] == ' ') with = p + 5;
    if (!with || !*with) return false;
    size_t n = strcspn(with, " ,");
    if (n < 2 || n > 40) return false;
    char *name = arena_strndup(&ui->frame, with, n);
    *word = name;
    if (str_ieq(name, q.dismissed)) return false;
    Addr found[4];
    int k = contact_complete(name, found, 4);
    for (int i = 0; i < k; i++) {
        bool have = false;
        for (int g = 0; g < q.guests.n; g++) have |= str_ieq(q.guests.v[g].email, found[i].email);
        if (!have && found[i].name && str_ifind(found[i].name, name)) { *out = found[i]; return true; }
    }
    return false;
}
static CalEvent *make(void) {
    CalEvent *e = event_from_said(&q.said, q.drawn ? &q.base : NULL, q.calendar);
    for (int i = 0; i < q.guests.n; i++) {
        Guest g = {.name = xstrdup(q.guests.v[i].name), .email = xstrdup(q.guests.v[i].email)};
        vec_push(&e->guests, g);
    }
    e->uid = xstrdup(q.uid);
    return e;
}
bool cal_quick_is_open(void) { return q.open; }
char *cal_quick_form(void) { // as the large form would have it: "tomorrow" is another day at the next start
    if (!q.open || !q.text.n) return NULL;
    CalEvent *e = make();
    char *text = event_form_of(e);
    event_free(e);
    return text;
}
void cal_quick_view(void) {
    UI *ui = app.ui;
    const Theme *t = ui->t;
    Id id = fixed_id("cal-quick");
    if (!q.open) return;
    if (!ui_popup_is_open(ui, id)) { q.open = false; form_closed(FORM_EVENT, false); return; }
    form_look(FORM_EVENT);
    words_parse(q.text.p ? q.text.p : "", time(NULL), NULL, &q.said);
    Span s = said_span(&q.said, q.drawn ? &q.base : NULL);
    bool written = q.text.n > 0;

    // What there is to say, line by line
    typedef struct { Icon ic; const char *text; bool warn; } Line;
    Line lines[6];
    int n = 0;
    char when[160], rule[200];
    span_text(when, sizeof when, s);
    if (written || q.drawn) lines[n++] = (Line){IC_CLOCK, arena_printf(&ui->frame, "%s", when)};
    if (*q.said.rrule) {
        Repeat r;
        said_rule(&q.said, s, rule, sizeof rule);
        repeat_parse(rule, s.first, &r);
        repeat_text(&r, s.first, rule, sizeof rule);
        lines[n++] = (Line){IC_REPEAT, rule};
    }
    if (*q.said.place) lines[n++] = (Line){IC_LOCATION, q.said.place};
    Buf names = {0};
    for (int i = 0; i < q.guests.n; i++) buf_fmt(&names, "%s%s", names.n ? ", " : "", q.guests.v[i].name && *q.guests.v[i].name ? q.guests.v[i].name : q.guests.v[i].email);
    if (*q.said.guests) buf_fmt(&names, "%s%s", names.n ? ", " : "", q.said.guests);
    if (names.n) lines[n++] = (Line){IC_PEOPLE, arena_strndup(&ui->frame, names.p, names.n)};
    buf_free(&names);
    if (!s.all_day && (written || q.drawn)) {
        i64 a, b;
        span_times(s, false, NULL, &a, &b);
        Item *it;
        int k = items_between(s.first, s.last, &it);
        for (int i = 0; i < k; i++)
            if (!it[i].span.all_day && it[i].e->busy && it[i].start < b && it[i].end > a && event_look(it[i].e) != LOOK_DECLINED) {
                lines[n++] = (Line){IC_WARNING, arena_printf(&ui->frame, tr("At the same time as “%s”"), event_title(it[i].e)), true};
                break;
            }
    }
    const char *hint = tr("Write what and when, in your own words.");
    Addr person;
    const char *word = "";
    bool guess = guess_guest(ui, &person, &word);
    // Nothing is cut in little room with large text: a line runs on, the calendar and the second button go below
    const float w = MIN(372, ui->w - 16), room = w - 24, lh = ui_line(ui, 20);
    float line_h[COUNT(lines)], all = 0;
    for (int i = 0; i < n; i++) all += line_h[i] = MAX(24, dl_paragraph(NULL, ui_type(ui, T_BODY), rect(0, 0, room - 30, 0), lh, 4, 0, lines[i].text, -1) + 4);
    const char *label = tr("Create"), *more = tr("More details");
    if (q.guests.n || *q.said.guests) { // it says what it does
        CalEvent *e = make();
        if (event_others(e) && event_tells(e) == TELLS) label = tr("Send invitations");
        event_free(e);
    }
    const Calendar *own = cal_get(q.calendar);
    const float bw = ui_button_width(ui, IC_NONE, label, BTN_PRIMARY), mw = ui_button_width(ui, IC_NONE, more, BTN_PLAIN), cw = own ? ceilf(text_width_l(ui->d, ui_type(ui, T_SMALL), own->name, -1)) + 48 : 0;
    const bool under = bw + 8 + mw > room, below = own && (under || bw + mw + 16 + cw > room);
    float h = 12 + 40 + (n ? 8 + all : MAX(28, dl_paragraph(NULL, ui_type(ui, T_SMALL), rect(0, 0, room, 0), ui_line(ui, 18), 3, 0, hint, -1) + 10)) + (guess ? 36 : 0) + 12 + (below ? 36 : 0) + (under ? 40 : 0) + 32 + 12;
    Rect body;
    if (!ui_popup_begin(ui, id, w, h, &body)) return;
    bool leave = ui_key(ui, KEY_ESC, 0);
    Rect in = inset(body, 12, 12);
    Id field = ID("cal-quick-text");
    if (!q.started) ui_focus(ui, field), q.started = true;
    int got = ui_field(ui, field, cut_top(&in, 40), &q.text, (FieldOpt){.placeholder = q.drawn || text_width_l(ui->d, ui_type(ui, T_READ), tr("Lunch with Ana tomorrow 1pm"), -1) > room - 24 ? tr("What is planned?") : tr("Lunch with Ana tomorrow 1pm"), .type = T_READ});
    ui_access(ui, field, rect(body.x + 12, body.y + 12, body.w - 24, 40), "text", tr("What and when"), q.text.p);
    if (got & FIELD_CHANGED) { // Enter may have come in the same frame: it means what is written now. The lines follow in the next
        words_parse(q.text.p ? q.text.p : "", time(NULL), NULL, &q.said);
        written = q.text.n > 0;
        ui_repaint(ui);
    }
    // What is understood, for who cannot see it: once the hands rest
    static double typed;
    if (!written) typed = 0;
    if (got & FIELD_CHANGED) typed = ui_access_wanted(ui) ? ui->now : 0;
    if (typed > 0 && ui->now - typed < .8) ui_repaint_in(ui, typed + .81 - ui->now);
    else if (typed > 0) {
        Buf told = {0};
        for (int i = 0; i < n; i++) buf_fmt(&told, "%s%s", i ? ". " : "", lines[i].text);
        if (told.n) a11y_say(told.p, false);
        buf_free(&told);
        typed = 0;
    }
    if (n) cut_top(&in, 8);
    else {
        Rect hr = cut_top(&in, 28);
        TextStyle st = ui_type(ui, T_SMALL);
        if (text_width_l(ui->d, st, hint, -1) > hr.w) dl_paragraph(ui->d, st, rect(hr.x, hr.y + 6, hr.w, 0), ui_line(ui, 18), 3, t->text2, hint, -1);
        else ui_text(ui, hr, T_SMALL, t->text2, -1, hint);
    }
    for (int i = 0; i < n; i++) {
        Rect r = cut_top(&in, line_h[i]);
        Color c = lines[i].warn ? t->warn : i == 0 ? t->text : t->text2;
        dl_icon(ui->d, lines[i].ic, r.x + 4, r.y + 4, 16, lines[i].warn ? t->warn : t->text3);
        if (r.h > 24) dl_paragraph(ui->d, ui_type(ui, T_BODY), rect(r.x + 30, r.y + 2, r.w - 30, 0), lh, 4, c, lines[i].text, -1);
        else ui_text(ui, rect(r.x + 30, r.y, r.w - 30, r.h), T_BODY, c, -1, lines[i].text);
        ui_access(ui, ID("quick-line%d", i), r, "label", lines[i].text, NULL);
    }
    bool create = got & FIELD_ENTER, details = false;
    if (guess) {
        cut_top(&in, 4);
        Rect r = cut_top(&in, 32);
        stamp_view(rect(r.x + 2, r.y + 4, 20, 24), &person, 0, 0);
        const char *ask = arena_printf(&ui->frame, tr("Invite %s"), person.name);
        float iw = MIN(ui_button_width(ui, IC_NONE, ask, BTN_QUIET), r.w - 64);
        if (ui_button(ui, ID("quick-invite"), rect(r.x + 24, r.y, iw, 32), IC_NONE, ask, BTN_QUIET | BTN_LEFT_ALIGN)) {
            Addr a = {xstrdup(person.name), xstrdup(person.email)};
            vec_push(&q.guests, a);
            ui_focus(ui, field);
        }
        if (ui_icon_button(ui, ID("quick-not"), rect(r.x + 26 + iw, r.y + 2, 28, 28), IC_CLOSE, tr("Do not invite"), BTN_SMALL)) snprintf(q.dismissed, sizeof q.dismissed, "%s", word), ui_focus(ui, field);
    }
    in = rect(body.x + 12, body.y + body.h - 44, body.w - 24, 32);
    bool can = written && (*q.said.title || q.drawn);
    Rect first = under ? rect(in.x, in.y - 40, in.w, 32) : cut_left(&in, bw), second = under ? in : (cut_left(&in, 8), cut_left(&in, mw));
    if (ui_button(ui, ID("quick-create"), first, IC_NONE, label, BTN_PRIMARY | (can ? 0 : BTN_DISABLED))) create = true;
    if (ui_button(ui, ID("quick-more"), second, IC_NONE, more, BTN_PLAIN)) details = true;
    // Which calendar, by the colour of its ink
    Calendar *c = cal_get(q.calendar);
    if (c) {
        Rect r = below ? rect(body.x + 4, first.y - 38, MIN(cw, room), 32) : cut_right(&in, MAX(cw, MIN(in.w - 8, 130)));
        Hit hc = ui_hit(ui, ID("quick-cal"), r);
        if (hc.hover) dl_rect(ui->d, r, t->hover, 6);
        if (ui_focus_visible(ui, ID("quick-cal"))) ui_focus_ring(ui, r, 6);
        dl_rect(ui->d, rect(r.x + 8, r.y + 11, 10, 10), cal_tint(c->color), 3);
        ui_text(ui, rect(r.x + 26, r.y, r.w - 44, r.h), T_SMALL, t->text2, -1, c->name);
        dl_icon(ui->d, IC_CHEVRON_DOWN, r.x + r.w - 18, r.y + 10, 12, t->text3);
        ui_access(ui, ID("quick-cal"), r, "button", tr("Calendar"), c->name);
        if (hc.clicked) ui_menu_open_rect(ui, ID("quick-cals"), r);
        MenuItem items[64];
        int k = 0;
        for (int i = 0; i < cal_count() && k < COUNT(items); i++) {
            Calendar *o = cal_at(i);
            if (!o->readonly) items[k++] = (MenuItem){.label = o->name, .id = o->id, .dot = cal_tint(o->color), .checked = o->id == q.calendar};
        }
        int pick = ui_menu(ui, ID("quick-cals"), items, k, false);
        if (pick) q.calendar = pick, ui_focus(ui, field);
    }
    ui_popup_end(ui);
    if (leave) q.open = false, form_closed(FORM_EVENT, false), ui_popup_close(ui, id);
    else if ((create && can) || details) {
        CalEvent *e = make();
        q.open = false;
        ui_popup_close(ui, id);
        if (details) { event_editor_open(e, e->start, e->end), event_free(e); if (written) event_editor_typed(); }
        else {
            Span made = said_span(&q.said, q.drawn ? &q.base : NULL);
            if (cal.mode != CAL_MONTH || made.first != cal.day) cal_go(made.first, cal.mode);
            if (!made.all_day && !q.drawn) grid_scroll_to(made.from);
            cal_save_event(e, 0, true);
            form_closed(FORM_EVENT, true);
        }
    }
}
