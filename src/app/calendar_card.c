// The card of an event: a leaf of the calendar with everything about it. It
// opens over the planner, and lies inside letters that bring an invitation.
#include "app/calendar.h"
#include "app/shell.h"
#include "pim/pim.h"
#include "sys/sys.h"
#include <math.h>
#include <time.h>

static struct {
    CalEvent *e;                  // the open one, with the times of its occurrence
    i64 occurrence;
    CalEvent *was;                // as it lay in the calendar when that was so
    Rect anchor;
    int said;                     // for this day alone, where the calendar cannot say it: see event_day_said
    int noting;                   // event with an open note to the organiser
    Buf note;
} c;
static const char *const answers[] = {"Yes", "Maybe", "No"};
static const int answer_status[] = {1, 3, 2};

bool email_is_mine(const char *email) {
    for (int i = 0; email && i < account_count(); i++) {
        Account *a = account_at(i);
        if (str_ieq(a->email, email)) return true;
        for (int k = 0; k < a->identities.n; k++) if (str_ieq(a->identities.v[k].email, email)) return true;
    }
    return false;
}
bool event_invited(const CalEvent *e) {
    return event_foreign(e); // with two accounts one of mine may have asked the other
}
// A letter and the calendar say two things, and nothing tells which is newer: the person says it once for each such letter
enum { SAYS_SAME, SAYS_NEWER, SAYS_STRANGER, SAYS_UNCLEAR, SAYS_KEPT };
static Vec(struct { u64 what; int then; }) decided;
static u64 letter_key(const CalEvent *e) {
    const CalEvent *there = event_get(event_known(e)); // when that says something else by now, it is another question
    i64 k[6] = {e->start, e->end, e->stamp};
    if (there) k[3] = there->start, k[4] = there->end, k[5] = there->stamp;
    return hash_bytes(k, sizeof k, e->uid ? hash_bytes(e->uid, strlen(e->uid), 7) : 7);
}
static int version_of(const CalEvent *e) {
    int v = event_version(e);
    for (int i = decided.n; v == SAYS_UNCLEAR && i-- > 0;) if (decided.v[i].what == letter_key(e)) return decided.v[i].then;
    return v;
}
static CalEvent *in_calendar(const CalEvent *e) { // the same, with what the calendar says of it; NULL: it is not there
    const CalEvent *k = event_get(event_known(e));
    if (!k) return NULL;
    CalEvent *n = event_copy(k);
    if (e->recurrence && !k->recurrence) { // that day of a series
        n->start = n->recurrence = e->recurrence;
        n->end = e->recurrence + k->end - k->start;
        free(n->rrule);
        n->rrule = NULL;
        n->id = 0;
    }
    return n;
}
static const char *calendar_says(UI *ui, const CalEvent *e) { // where the two differ
    CalEvent *k = in_calendar(e);
    if (!k) return "";
    char when[160];
    bool title = !str_eq(k->title ? k->title : "", e->title ? e->title : ""), place = k->place && *k->place && !str_eq(k->place, e->place);
    span_text(when, sizeof when, span_of(k->start, k->end, k->all_day, NULL));
    const char *out = arena_printf(&ui->frame, "%.120s%s%s%s%.120s", title ? event_title(k) : "", title ? ", " : "", when, place ? ", " : "", place ? k->place : "");
    event_free(k);
    return out;
}
static const CalEvent *answered(const CalEvent *e) { int v = version_of(e); return v > 0 && v != SAYS_KEPT ? NULL : event_get(event_known(e)); } // that answer still holds for this one
static int my_answer(const CalEvent *e) {
    if (e == c.e && c.said >= 0) return c.said;
    const CalEvent *saved = answered(e);
    return saved ? event_my_answer(saved, e) : e->my_status;
}
// What a guest said. My own answer stands in the calendar; the copy in a letter or in an open card is older
static int guest_answer(const CalEvent *e, const Guest *g) {
    if (e == c.e && c.said >= 0 && event_me(e) == g) return c.said;
    const CalEvent *saved = event_me(e) == g ? answered(e) : NULL;
    return saved ? event_my_answer(saved, e) : g->status;
}
static void days_became(Buf *out, int n, const AnswerDay *days, const char *what) {
    enum { NAMED = 4 };
    Buf names = {0};
    char when[160];
    for (int i = 0; i < n && i < NAMED; i++) span_text(when, sizeof when, span_of(days[i].start, days[i].end, days[i].all_day, NULL)), buf_fmt(&names, "%s%s", i ? "; " : "", when);
    if (n > NAMED) buf_str(&names, " "), buf_fmt(&names, tr("and %d more"), n - NAMED);
    if (n) buf_str(out, out->n ? "\n" : ""), buf_fmt(out, what, names.p);
    buf_free(&names);
}
static void answer_for(const CalEvent *e, i64 day, int status, const char *note) { // day: of a series of the calendar that one alone
    bool ours = event_get(e->id) == e || e == c.e;
    const CalEvent *there = answered(e); // it may hold for the whole series, and one day of it is asked about
    bool again = there && event_my_answer(there, e) == status && !(note && *note) && (ours || there->recurrence == e->recurrence);
    CalEvent *kept = !ours && version_of(e) == SAYS_KEPT ? in_calendar(e) : NULL;
    bool told = day ? event_answer_day(e->id, day, status, note) : ours ? event_answer_all(e->id, status, note) : event_answer_as(kept ? kept : e, e, status, note);
    CalEvent of = *e; // it borrows
    if (day) of.recurrence = day, of.start = day, of.end = day + e->end - e->start;
    bool later = event_reply(&of).offline;
    const AnswerWent *went = event_answered();
    later |= went->offline;
    if (kept) event_free(kept);
    if ((went->n > 0) + (went->n_told > 0) + (went->n_said > 0) > 1) { // not the same became of all days: each is named
        Buf all = {0};
        days_became(&all, went->n_told, went->told, later ? tr("The organiser will be told when you are online: %s.") : tr("The organiser will be told: %s."));
        days_became(&all, went->n_said, went->said, tr("This was your answer already: %s."));
        days_became(&all, went->n, went->missed, tr("The organiser is not told: %s."));
        if (went->after) buf_fmt(&all, "\n%s", tr("Your earlier answer may have gone out already. This one goes after it, and it is the one that counts."));
        ui_toast(app.ui, arena_printf(&app.ui->frame, "%s", all.p), NULL, NULL, NULL);
        buf_free(&all);
    } else if ((again || went->n_said) && !went->n_told) ui_toast(app.ui, tr("This is your answer already."), NULL, NULL, NULL); // nothing goes out
    else if (told && went->after) ui_toast(app.ui, tr("Your earlier answer may have gone out already. This one goes after it, and it is the one that counts."), NULL, NULL, NULL);
    else if (told && later) ui_toast(app.ui, tr(status == 1 ? "Accepted. The organiser will be told when you are online." : status == 2 ? "Declined. The organiser will be told when you are online." : "You said maybe. The organiser will be told when you are online."), NULL, NULL, NULL);
    else ui_toast(app.ui, !told ? tr(status == 1 ? "Accepted. The organiser cannot be told: the invitation has no address for that." : status == 2 ? "Declined. The organiser cannot be told: the invitation has no address for that." : "You said maybe. The organiser cannot be told: the invitation has no address for that.")
                           : tr(status == 1 ? "Accepted. The organiser will be told." : status == 2 ? "Declined. The organiser will be told." : "You said maybe. The organiser will be told."), NULL, NULL, NULL);
}

static void answer(const CalEvent *e, int status, const char *note) { answer_for(e, 0, status, note); }
void cal_answer(const CalEvent *e, i64 day, int status, const char *note) { answer_for(e, day, status, note); }
// From the calendar, where one day of it was chosen: of a series it is asked which ones are meant
static const CalEvent *own_day(const CalEvent *e, i64 day) { // what stands in the calendar for this day of a series alone. NULL: it is as the others
    const Calendar *in = e && !e->recurrence ? cal_get(e->calendar) : NULL;
    const CalEvent *x = in ? event_get(event_find(in->account, e->uid, day)) : NULL;
    return x && x->recurrence == day && x->calendar == e->calendar ? x : NULL;
}
bool cal_answer_anew(const CalEvent *e, i64 day, bool other, const char *note) { // is this day by itself by now, maybe with other guests? Then it is shown, and nothing goes out before that
    const CalEvent *own = own_day(e, day), *is = own ? own : e;
    if (!own && !other) return false;
    const i64 start = own ? own->start : day;
    cal_open_card(&(Item){.e = (CalEvent *)is, .start = start, .end = start + is->end - is->start}, (Rect){0});
    if (note) c.noting = is->id, cal_set_text(&c.note, note);
    return true;
}
static void answer_chosen(const CalEvent *e, i64 day, int status, const char *note) {
    if (cal_answer_anew(e, day, false, note)) return;
    if (event_series(e) && !e->recurrence) cal_answer_ask(e, day, status, note); else answer(e, status, note);
}

// ── Links ───────────────────────────────────────────────────────
static const char *link_in(UI *ui, const char *s) { // the first web address in a text
    const char *p = s ? strstr(s, "https://") : NULL;
    if (!p) return NULL;
    size_t n = strcspn(p, " \t\r\n<>\"'");
    while (n && strchr(".,;)", p[n - 1])) n--;
    return n > 10 && n < 1000 ? arena_strndup(&ui->frame, p, n) : NULL;
}
static bool is_meeting(const char *url) {
    static const char *const hosts[] = {"://meet.", "://call.", "zoom.us", "teams.microsoft.", "teams.live.", "whereby.com", "jit.si", "webex.com"};
    for (int i = 0; url && i < COUNT(hosts); i++) if (str_ifind(url, hosts[i])) return true;
    return false;
}
static void open_map(const char *place) {
    Buf b = {0};
    buf_str(&b, "https://www.openstreetmap.org/search?query=");
    for (const u8 *p = (const u8 *)place; *p; p++) {
        if ((*p >= '0' && *p <= '9') || ((*p | 32) >= 'a' && (*p | 32) <= 'z')) buf_ch(&b, (char)*p);
        else buf_fmt(&b, "%%%02X", *p);
    }
    open_uri(b.p, NULL);
    buf_free(&b);
}
static void alarm_text(char *out, int n, int minutes) {
    char len[48];
    if (minutes <= 0) { snprintf(out, (size_t)n, "%s", tr("when it begins")); return; }
    length_text(len, sizeof len, minutes);
    snprintf(out, (size_t)n, tr("%s before"), len);
}

// ── Drawing: the same code measures and draws ───────────────────
typedef struct { UI *ui; Rect r; float y; bool draw; } Pen;

static float leaf_w(const UI *ui) { return roundf(48 * CLAMP(ui->text_scale, 1, 1.25f)); }
static float leaf_h(const UI *ui) { return roundf(14 + 42 * MAX(ui->text_scale, 1)); }
static void leaf(UI *ui, float x, float y, Day d, Color pen) {
    const Theme *t = ui->t;
    int dom;
    day_split(d, NULL, NULL, &dom);
    float s = ui->text_scale, w = leaf_w(ui);
    Rect r = rect(x, y, w, leaf_h(ui));
    dl_rect(ui->d, r, mix(t->sheet, t->text, t->dark ? .05f : .025f), 8);
    dl_border(ui->d, r, t->line, 8, 1);
    ui_text(ui, rect(x, y + 6, w, roundf(14 * s)), T_TINY, pen, 0, weekday_short(day_weekday(d)));
    TextStyle st = ui_type(ui, T_TITLE);
    const char *n = arena_printf(&ui->frame, "%d", dom);
    dl_label(ui->d, st, rect(x, y + roundf(7 + 14 * s), w, roundf(28 * s)), 0, t->text, n, (int)strlen(n));
}
static float line_of(TextStyle st, float least) { return MAX(least, roundf(st.size * 1.4f)); } // large text needs more room between its lines
static bool row(Pen *p, Icon ic, const char *text, int max_lines, Color color, const char *tip) {
    UI *ui = p->ui;
    TextStyle st = ui_type(ui, T_BODY);
    int n = (int)strlen(text);
    float w = p->r.w - 28, lh = line_of(st, 20), h = dl_paragraph(NULL, st, rect(0, 0, w, 0), lh, max_lines, 0, text, n);
    bool clicked = false;
    if (p->draw) {
        Rect r = rect(p->r.x + 28, p->y, w, h);
        dl_icon(ui->d, ic, p->r.x + 1, p->y + 2, 16, ui->t->text3);
        if (tip) {
            Id id = ID("row%d", ic);
            Hit hit = ui_hit(ui, id, r);
            if (hit.hover) ui_cursor(ui, CUR_POINTER);
            if (ui_focus_visible(ui, id)) ui_focus_ring(ui, r, 4);
            ui_tooltip(ui, id, r, tip);
            ui_access(ui, id, r, "link", text, NULL);
            clicked = hit.clicked;
            if (hit.hover) color = mix(color, ui->t->text, .4f);
        }
        else ui_access(ui, ID("row%d", ic), r, "label", text, NULL);
        dl_paragraph(ui->d, st, r, lh, max_lines, color, text, n);
    }
    p->y += h + 6;
    return clicked;
}
// When it is, for lines that may break: a time never does inside of itself, so its spaces are of the kind that hold. On one
// day that goes for all of "12:00 to 1:00 PM", which moves below the date as a whole
static const char *when_lines(UI *ui, const char *s, bool one_day) {
    size_t n = strlen(s), k = 0, range = n;
    for (size_t i = 0; one_day && i + 1 < n; i++) if (s[i] == ',' && s[i + 1] == ' ') range = i + 2;
    char *out = arena_alloc(&ui->frame, 2 * n + 1);
    for (size_t i = 0; i < n; i++) {
        bool half = i && s[i - 1] >= '0' && s[i - 1] <= '9' && (s[i + 1] == 'A' || s[i + 1] == 'P') && s[i + 2] == 'M';
        if (s[i] == ' ' && (half || i > range)) out[k++] = '\xC2', out[k++] = '\xA0';
        else out[k++] = s[i];
    }
    out[k] = 0;
    return out;
}
// A title in full. It gives way to the button in its corner, but only on the lines beside it
static float title_view(DrawList *d, TextStyle st, Rect r, float narrow, float beside, float lh, Color ink, const char *s) {
    float h = 0;
    while (narrow < r.w && h < beside && *s) {
        int n = (int)strlen(s), k = text_fit(st, s, n, narrow);
        if (k < n) {
            while (k > 0 && s[k] != ' ') k--;
            if (!k) break; // one long word: broken where it must be
        }
        dl_paragraph(d, st, rect(r.x, r.y + h, narrow + 2, 0), lh, 1, ink, s, k);
        h += lh;
        s += k + (k < n);
    }
    return *s ? h + dl_paragraph(d, st, rect(r.x, r.y + h, h < beside ? narrow : r.w, 0), lh, 8, ink, s, (int)strlen(s)) : h;
}
static void say(Pen *p, const char *text) { // a few words of ours about it, in full
    UI *ui = p->ui;
    TextStyle st = ui_type(ui, T_BODY);
    p->y += 6;
    Rect r = rect(p->r.x + 28, p->y, p->r.w - 28, 0);
    r.h = dl_paragraph(p->draw ? ui->d : NULL, st, r, line_of(st, 20), 8, ui->t->text, text, (int)strlen(text));
    if (p->draw) {
        dl_icon(ui->d, IC_INFO, p->r.x + 1, r.y + 2, 16, ui->t->text3);
        ui_access(ui, ID("card-say%s", text), r, "label", text, NULL);
    }
    p->y += r.h + 8;
}
static void card_head(Pen *p, const CalEvent *e, bool off, bool leads) { // the leaf, what it is and when
    UI *ui = p->ui;
    const Theme *t = ui->t;
    const Rect r = p->r;
    const bool draw = p->draw;
    const Span s = span_of(e->start, e->end, e->all_day, NULL);
    const Color pen = cal_pen(e, 0);
    char when[160];
    const float side = 28; // the button to the calendar; only the title gives way to it
    float in = leaf_w(ui) + 14, tx = r.x + in, tw = r.w - in - (leads ? side + 8 : 0);
    TextStyle head = ui_type(ui, T_HEAD), body = ui_type(ui, T_BODY);
    const char *title = event_title(e);
    float lh = head.size * 1.35f, th = title_view(draw ? ui->d : NULL, head, rect(tx, p->y, r.w - in, 0), tw, side - 4, lh, off ? t->text2 : t->text, title);
    if (draw) leaf(ui, r.x, p->y + 1, s.first, pen);
    if (draw && leads && ui_icon_button(ui, ID("show-day"), rect(r.x + r.w - side, p->y - 4, side, side), IC_CALENDAR, tr("Show in the calendar"), BTN_SMALL)) {
        calendar_show_event(event_known(e), e->start, e->all_day);
        if (app.ui != ui) app_raise(NULL); // from a letter in a window of its own
    }
    span_text(when, sizeof when, s);
    float title_w = tw;
    if (th + 3 >= side - 4) tw = r.w - in;
    const char *lines = when_lines(ui, when, !s.all_day && s.first == s.last);
    float wh = dl_paragraph(draw ? ui->d : NULL, body, rect(tx, p->y + th + 3, tw, 0), line_of(body, 20), 3, t->text, lines, (int)strlen(lines));
    float y2 = p->y + th + 3 + wh;
    char len[48], rel[64];
    length_text(len, sizeof len, (e->end - e->start) / 60);
    time_relative(rel, sizeof rel, e->start);
    i64 now = time(NULL);
    const char *sub = off ? tr("Cancelled by the organiser") : e->start <= now && e->end > now && !e->all_day ? tr("Happening now")
                    : s.all_day ? rel : arena_printf(&ui->frame, "%s, %s", len, rel);
    float sub_h = line_of(ui_type(ui, T_SMALL), 18);
    if (draw) dl_label(ui->d, ui_type(ui, T_SMALL), rect(tx, y2, tw, sub_h), -1, off ? t->danger : t->text2, sub, (int)strlen(sub));
    if (draw) {
        ui_access(ui, ID("card-title"), rect(tx, p->y, title_w, th), "heading", title, NULL);
        ui_access(ui, ID("card-when"), rect(tx, p->y + th + 3, tw, wh), "label", when, NULL);
        ui_access(ui, ID("card-sub"), rect(tx, y2, tw, sub_h), "label", sub, NULL);
    }
    p->y = MAX(p->y + leaf_h(ui) + 2, y2 + sub_h) + 14;
}
static const char *said_words(int said) { return tr(said == 1 ? "Yes" : said == 2 ? "No" : said == 3 ? "Maybe" : "No answer yet"); }
static void guest_row(Pen *p, Id id, const Guest *g, const char *name, const char *state, int said) {
    UI *ui = p->ui;
    const Theme *t = ui->t;
    Addr who = {g->name, g->email};
    Rect gr = rect(p->r.x + 24, p->y, p->r.w - 24, 30);
    Hit h = ui_hit(ui, id, gr);
    if (h.hover) dl_rect(ui->d, gr, t->hover, 6);
    if (ui_focus_visible(ui, id)) ui_focus_ring(ui, gr, 6);
    stamp_view(rect(gr.x + 4, gr.y + 3, 20, 24), &who, 0, 0);
    TextStyle st = ui_type(ui, T_SMALL);
    float sw = text_width_l(ui->d, st, state, (int)strlen(state));
    label_struck(ui, ui_type(ui, T_BODY), rect(gr.x + 34, gr.y, gr.w - 34 - sw - 20, gr.h), said == 2 ? t->text2 : t->text, name, said == 2);
    dl_label(ui->d, st, rect(gr.x + gr.w - sw - 8, gr.y, sw + 8, gr.h), -1, said == 1 ? t->ok : t->text2, state, (int)strlen(state));
    ui_access(ui, id, gr, "button", name, state);
    if (h.clicked) contact_card_open(g->email, g->name, gr);
}
static void day_row(Pen *p, const CalEvent *e, const CalEvent *d, int i) {
    UI *ui = p->ui;
    const Theme *t = ui->t;
    TextStyle st = ui_type(ui, T_BODY);
    char when[160];
    const i64 start = d->start ? d->start : d->recurrence; // not every program says in an answer when it was
    span_text(when, sizeof when, span_of(start, MAX(d->end, start), d->all_day, NULL));
    const bool title = !str_eq(event_title(d), event_title(e)), place = d->place && *d->place && !str_eq(d->place, e->place);
    const char *s = arena_printf(&ui->frame, "%s%s%s%s%.120s%s%.120s", when, d->cancelled ? ". " : "", d->cancelled ? tr("Cancelled by the organiser") : "", title ? ", " : "", title ? event_title(d) : "", place ? ", " : "", place ? d->place : "");
    Rect r = rect(p->r.x + 28, p->y - 4, p->r.w - 28, 0);
    r.h = dl_paragraph(p->draw ? ui->d : NULL, st, r, line_of(st, 20), 8, d->cancelled ? t->danger : t->text, s, (int)strlen(s));
    if (p->draw) ui_access(ui, ID("day%d", i), r, "label", s, NULL);
    p->y += r.h + 2;
}
// The other days that an answer to the letter is given for as well: each with its time, and with what is not as in the others
static bool by_itself(const CalEvent *e, const CalEvent *d) { return e->cancelled && !d->cancelled; } // all else is off, and this day takes place: it has its own buttons
static void day_rows(Pen *p, const CalEvent *e, bool said) {
    CalEvent *d;
    int n = 0;
    for (int i = 0; (d = event_letter_day(e, i)); i++, event_free(d)) n += event_same_guest(e, d) && !by_itself(e, d);
    if (!n) return;
    row(p, IC_CALENDAR, n == 1 ? said ? tr("This letter also answers for 1 other day") : tr("This letter also changes 1 other day") : arena_printf(&p->ui->frame, said ? tr("This letter also answers for %d other days") : tr("This letter also changes %d other days"), n), 2, p->ui->t->text2, NULL);
    for (int i = 0; (d = event_letter_day(e, i)); i++, event_free(d)) if (event_same_guest(e, d) && !by_itself(e, d)) day_row(p, e, d, i);
    p->y += 2;
}
static void answer(const CalEvent *e, int status, const char *note);
static void answer_buttons(Pen *p, const CalEvent *d, int i) {
    UI *ui = p->ui;
    const Rect r = p->r;
    const int now = my_answer(d);
    float x = r.x + 28;
    for (int k = 0; k < 3; k++) {
        const bool on = now == answer_status[k];
        const float w = MAX(72, ui_button_width(ui, on ? IC_CHECK : IC_NONE, tr(answers[k]), BTN_PLAIN));
        if (x > r.x + 28 && x + w > r.x + r.w) x = r.x + 28, p->y += 38;
        if (p->draw && ui_button(ui, ID("day%d-answer%d", i, k), rect(x, p->y, w, 32), on ? IC_CHECK : IC_NONE, tr(answers[k]), on ? BTN_ON : BTN_PLAIN)) answer(d, answer_status[k], NULL);
        if (p->draw) ui_access_name(ui, ID("day%d-answer%d", i, k), arena_printf(&ui->frame, "%s, %.200s", tr(answers[k]), event_me(d)->email)); // whose it is: the others are called the same
        x += w + 6;
    }
    p->y += 38;
}
// Days of the same letter that another address of ours is asked to, or somebody else: one click is the word of one guest, so each has its own
static void day_rows_apart(Pen *p, const CalEvent *e) {
    UI *ui = p->ui;
    CalEvent *d;
    for (int i = 0; (d = event_letter_day(e, i)); i++, event_free(d)) {
        if (event_same_guest(e, d) && !by_itself(e, d)) continue;
        const Guest *me = event_me(d);
        const int version = event_version(d);
        p->y += 6;
        ui_push_id(ui, ID("apart%d", i)); // or a screen reader hears only the last of several
        row(p, IC_CALENDAR, me ? arena_printf(&ui->frame, tr("In the same letter, for %.200s:"), me->email) : tr("In the same letter. Somebody else is invited that day, not you:"), 3, ui->t->text2, NULL);
        day_row(p, e, d, i);
        ui_pop_id(ui);
        p->y += 4;
        if (!me) continue;
        if (version == SAYS_STRANGER) say(p, tr("Your calendar has this event from another organiser. This letter changes nothing there."));
        else if (version < 0) say(p, arena_printf(&ui->frame, tr("This has changed since. Your calendar says: %.420s."), calendar_says(ui, d)));
        else if (!d->cancelled) answer_buttons(p, d, i);
        else if (event_known(d)) {
            const char *label = tr("Remove from the calendar");
            if (p->draw && ui_button(ui, ID("day%d-off", i), rect(p->r.x + 28, p->y, ui_button_width(ui, IC_NONE, label, BTN_PLAIN), 32), IC_NONE, label, BTN_PLAIN)) { event_called_off(d); toast_undo(); }
            p->y += 38;
        }
    }
}
static const Guest *who_proposes(const CalEvent *e, const Email *from) { // whoever wrote the letter; else the only guest, or the only one with an answer. NULL: nobody knows
    const Guest *is = NULL, *said = NULL;
    int n = 0, k = 0;
    for (int i = 0; i < e->guests.n; i++) {
        const Guest *g = &e->guests.v[i];
        if (g->organizer) continue;
        if (from && from->from.n && str_ieq(from->from.v[0].email, g->email)) return g;
        is = g, n++;
        if (g->status) said = g, k++;
    }
    return n == 1 ? is : k == 1 ? said : NULL;
}
static float card(UI *ui, const CalEvent *e, Rect r, bool draw) {
    const Theme *t = ui->t;
    Pen p = {ui, r, r.y, draw};
    Span s = span_of(e->start, e->end, e->all_day, NULL);
    char text[256];
    const bool off = e->cancelled && !(e != c.e && event_version(e) < 0);
    bool in_letter = e != c.e, leads = in_letter && e->calendar; // in an open file there is no calendar yet, and it would lie over ours

    card_head(&p, e, off, leads);

    if (e->zone && strchr(e->zone, '/') && !str_istarts(e->zone, "Etc/") && !e->all_day) { // UTC is how it was stored, not where it is
        // Elsewhere the clock shows something else
        Span there = span_of(e->start, e->end, false, e->zone);
        if (there.from != s.from || there.first != s.first) {
            char a[16];
            const char *slash = strrchr(e->zone, '/');
            clock_text(a, sizeof a, there.from);
            snprintf(text, sizeof text, tr("%s in %s"), a, slash ? slash + 1 : e->zone);
            for (char *q = text; *q; q++) if (*q == '_') *q = ' ';
            row(&p, IC_GLOBE, text, 1, t->text2, NULL);
        }
    }
    const char *call = is_meeting(e->url) ? e->url : is_meeting(link_in(ui, e->place)) ? link_in(ui, e->place) : is_meeting(link_in(ui, e->notes)) ? link_in(ui, e->notes) : NULL;
    bool web_place = e->place && str_istarts(e->place, "http");
    if (e->place && *e->place && !(call && strstr(e->place, call)) && !(web_place && e->url && *e->url)) {
        if (row(&p, IC_LOCATION, e->place, 12, t->text, tr("Show on a map"))) open_map(e->place);
    }
    if (call) {
        if (draw) {
            dl_icon(ui->d, IC_VIDEO, r.x + 1, p.y + 8, 16, t->text3);
            if (ui_button(ui, ID("join"), rect(r.x + 28, p.y, ui_button_width(ui, IC_NONE, tr("Join the call"), BTN_PLAIN), 32), IC_NONE, tr("Join the call"), BTN_PLAIN)) open_uri(call, NULL);
        }
        p.y += 32 + 8;
    } else if (e->url && *e->url && row(&p, IC_LINK, e->url, 1, t->link, tr("Open the link"))) open_uri(e->url, NULL);
    if (e->rrule && *e->rrule) {
        Repeat rep;
        CalEvent *series = event_get(e->id);
        Day from = series ? span_of(series->start, series->end, series->all_day, series->zone).first : s.first;
        repeat_parse(e->rrule, from, &rep);
        repeat_text(&rep, from, text, sizeof text);
        row(&p, IC_REPEAT, text, 2, t->text2, NULL);
    }
    const int days = in_letter ? event_letter_days(e) : 0;
    if (days && days <= LETTER_DAYS) day_rows(&p, e, false);
    if (e->alarms.n && !in_letter) {
        Buf b = {0};
        for (int i = 0; i < e->alarms.n && i < 4; i++) {
            char one[64];
            alarm_text(one, sizeof one, e->alarms.v[i]);
            buf_fmt(&b, "%s%s", b.n ? tr(" and ") : "", one);
        }
        snprintf(text, sizeof text, tr("Reminder %s"), b.p);
        buf_free(&b);
        row(&p, IC_BELL, text, 2, t->text2, NULL);
    }
    if (e->notes && *e->notes) row(&p, IC_FILE_TEXT, e->notes, in_letter ? 6 : 10, t->text, NULL);

    // Who comes: their stamps, and what they said
    if (e->guests.n > 1 || (e->guests.n && event_others(e))) { // not we alone: of a series with a guest for one day
        p.y += 6;
        int yes = 0, shown = MIN(e->guests.n, 6);
        for (int i = 0; i < e->guests.n; i++) yes += e->guests.v[i].organizer || (guest_answer(e, &e->guests.v[i]) == 1 && (in_letter || !event_late(e, &e->guests.v[i]))); // who has answered for another time does not come to this one
        if (draw) {
            dl_icon(ui->d, IC_PEOPLE, r.x + 1, p.y + 2, 16, t->text3);
            Rect cr = rect(r.x + 28, p.y, r.w - 28, 20);
            const char *coming = e->guests.n == 1 ? tr("One guest") : arena_printf(&ui->frame, tr("%d guests, %d coming"), e->guests.n, yes);
            ui_text(ui, cr, T_BODY, t->text2, -1, coming);
            ui_access(ui, ID("card-guests"), cr, "label", coming, NULL);
        }
        p.y += 26;
        for (int i = 0; i < shown; i++, p.y += 32) {
            if (!draw) continue;
            const Guest *g = &e->guests.v[i];
            int said = guest_answer(e, g);
            guest_row(&p, ID("guest%d", i), g, event_me(e) == g || (g->organizer && !event_invited(e)) ? tr("You") : person_name(g->email, g->name), g->organizer ? tr("Organiser") : said_words(said), g->organizer ? 0 : said);
        }
        if (e->guests.n > shown) {
            if (draw) ui_textf(ui, rect(r.x + 58, p.y, r.w - 58, 22), T_SMALL, t->text2, -1, tr("and %d more"), e->guests.n - shown);
            p.y += 24;
        }
        p.y += 4;
        for (int i = 0; i < e->guests.n && !in_letter; i++) { // the server has counted it all the same (990); his letter offers to take it out
            const Guest *g = &e->guests.v[i];
            if (event_late(e, g)) say(&p, arena_printf(&ui->frame, tr("%.200s answered for another time."), person_name(g->email, g->name)));
        }
    }
    if (!in_letter) {
        Calendar *k = cal_get(e->calendar);
        if (k) {
            if (draw) {
                dl_rect(ui->d, rect(r.x + 4, p.y + 5, 10, 10), cal_tint(k->color), 3);
                ui_text(ui, rect(r.x + 28, p.y, r.w - 28, 20), T_BODY, t->text2, -1, k->name);
                ui_access(ui, ID("card-calendar"), rect(r.x + 28, p.y, r.w - 28, 20), "label", k->name, NULL);
            }
            p.y += 26;
        }
    }
    int version = in_letter ? version_of(e) : 0;
    const Email *from = email_get(e->letter);
    const Guest *host = NULL;
    for (int i = 0; i < e->guests.n && !host; i++) if (e->guests.v[i].organizer) host = &e->guests.v[i];
    const bool wish = in_letter && event_proposed(e), keep = in_letter && from && e->calendar && !wish && !off && event_invited(e) && !event_me(e) && (version == SAYS_NEWER || (!version && !event_known(e)));
    const Guest *guest = wish ? who_proposes(e, from) : NULL;
    const char *who = guest ? person_name(guest->email, guest->name) : from && from->from.n ? person_name(from->from.v[0].email, from->from.v[0].name) : "?";
    const char *why = wish ? arena_printf(&ui->frame, event_known(e) ? tr("%.200s proposes this instead. Your calendar says: %.420s.") : tr("%.200s proposes this instead."), who, calendar_says(ui, e))
                    : version == SAYS_STRANGER ? tr("Your calendar has this event from another organiser. This letter changes nothing there.") : !event_invited(e) || off ? NULL : !event_me(e) ? tr("Somebody else is invited here, not you.")
                    : version < 0 ? arena_printf(&ui->frame, tr("This has changed since. Your calendar says: %.420s."), calendar_says(ui, e)) : NULL;
    if (in_letter && from && from->from.n && host && host->email && event_invited(e) && !str_ieq(from->from.v[0].email, host->email)) { // an answer goes to the organiser, whoever wrote
        p.y += 6;
        row(&p, IC_INFO, arena_printf(&ui->frame, tr("Sent by %.200s. The organiser is %.200s."), from->from.v[0].email, host->email), 3, t->text, NULL);
    }
    if (days > LETTER_DAYS) say(&p, arena_printf(&ui->frame, tr("This letter names %d other days, too many to show them here. Open its file to see all of them."), days));
    if (in_letter && event_letter_others(e)) say(&p, tr("There is more in the file of this letter than is shown here. Open it to see everything."));
    if (from && !e->zone && !e->all_day && !off) say(&p, e->zone_odd ? arena_printf(&ui->frame, tr("The letter names a time zone that nobody here knows: %.100s. The time is shown as if it were yours."), e->zone_odd) : tr("The letter does not say in which time zone. The time is shown as if it were yours."));
    if (why) say(&p, why);
    else if (in_letter && event_day_new(e)) say(&p, tr("This day is not in your calendar yet. Your answer adds it."));
    const CalEvent *ours = wish ? event_get(event_known(e)) : NULL;
    const i64 there = !ours ? 0 : e->recurrence && !ours->recurrence ? e->recurrence : ours->start;
    if (ours && cal_can_edit(ours) && !event_foreign(ours) && (e->start != there || e->end != there + ours->end - ours->start)) { // as if it were dragged there: with the same questions, and Undo
        p.y += 6;
        const char *label = tr("Move the event there");
        if (draw && ui_button(ui, ID("counter"), rect(r.x, p.y, ui_button_width(ui, IC_NONE, label, BTN_PLAIN), 32), IC_NONE, label, BTN_PLAIN)) {
            cal_move(ours, there, s);
            if (app.ui != ui) app_raise(NULL); // the question stands in the main window
        }
        p.y += 38;
    }
    if (keep) { // whoever is on a list that is asked, or has it from a friend, may want to come all the same
        if (version == SAYS_NEWER) say(&p, arena_printf(&ui->frame, tr("Your calendar still says: %.420s."), calendar_says(ui, e)));
        p.y += 6;
        const char *label = version == SAYS_NEWER ? tr("Take the letter's") : tr("Add to the calendar");
        if (draw && ui_button(ui, ID("keep"), rect(r.x, p.y, ui_button_width(ui, IC_NONE, label, BTN_PLAIN), 32), IC_NONE, label, BTN_PLAIN) && event_keep(e)) toast_undo();
        p.y += 38;
    }
    if (in_letter && off && version != SAYS_STRANGER && version >= 0 && event_invited(e) && event_known(e)) {
        p.y += 6;
        const char *label = tr("Remove from the calendar");
        if (draw && ui_button(ui, ID("called-off"), rect(r.x, p.y, ui_button_width(ui, IC_NONE, label, BTN_PLAIN), 32), IC_NONE, label, BTN_PLAIN)) {
            event_called_off(e);
            toast_undo();
        }
        p.y += 38;
    }
    if (event_invited(e) && !off && !why && days <= LETTER_DAYS) { // nobody answers for a day that he does not see
        int now_status = my_answer(e), id = event_known(e);
        if (version == SAYS_NEWER) say(&p, arena_printf(&ui->frame, tr("Your calendar still says: %.420s. Your answer brings it up to date."), calendar_says(ui, e)));
        if (version == SAYS_KEPT) say(&p, arena_printf(&ui->frame, tr("You keep what your calendar says: %.420s."), calendar_says(ui, e)));
        if (version == SAYS_UNCLEAR) say(&p, arena_printf(&ui->frame, tr("Your calendar says: %.420s. The letter does not tell which of the two is newer."), calendar_says(ui, e)));
        OutItem out = event_reply(e);
        if (out.id && out.state == 2) say(&p, arena_printf(&ui->frame, out.doubt ? tr("Your answer may not have arrived. It lies in Sent: %.300s") : tr("Your answer could not be sent. It lies in Sent: %.300s"), out.error ? out.error : ""));
        else if (out.id && out.offline) say(&p, tr("Your answer goes out when you are online."));
        if (from && !e->calendar) say(&p, tr("This account has no calendar. Your answer goes out, but the event stands in this letter only."));
        // What else is planned then
        const char *other = NULL;
        Item *it;
        int n = e->busy && e->end > time(NULL) ? items_between(s.first, s.last, &it) : 0;
        for (int i = 0; i < n && !other; i++)
            if (it[i].e->id != id && !(e->uid && str_eq(it[i].e->uid, e->uid)) && it[i].e->busy && it[i].start < e->end && it[i].end > e->start && event_look(&it[i]) != LOOK_DECLINED)
                other = event_title(it[i].e);
        if (other) {
            snprintf(text, sizeof text, tr("At the same time as “%s”"), other);
            if (draw) dl_icon(ui->d, IC_WARNING, r.x + 1, p.y + 2, 16, t->warn), ui_text(ui, rect(r.x + 28, p.y, r.w - 28, 20), T_BODY, t->text, -1, text), ui_access(ui, ID("card-clash"), rect(r.x + 28, p.y, r.w - 28, 20), "label", text, NULL);
            p.y += 28;
        }
        p.y += 6;
        if (version == SAYS_UNCLEAR) { // first which one holds, then the answer
            const char *const which[] = {tr("Take the letter's"), tr("Keep the calendar's")};
            float x = r.x;
            for (int i = 0; i < 2; i++) {
                float w = ui_button_width(ui, IC_NONE, which[i], BTN_PLAIN);
                if (i && x + w > r.x + r.w) x = r.x, p.y += 38;
                if (draw && ui_button(ui, ID("which%d", i), rect(x, p.y, w, 32), IC_NONE, which[i], BTN_PLAIN)) {
                    vec_push(&decided, ((typeof(*decided.v)){letter_key(e), i ? SAYS_KEPT : SAYS_NEWER}));
                    ui_repaint(ui);
                }
                x += w + 6;
            }
        } else {
            float x = r.x;
            for (int i = 0; i < 3; i++) {
                bool on = now_status == answer_status[i];
                float w = MAX(72, ui_button_width(ui, on ? IC_CHECK : IC_NONE, tr(answers[i]), BTN_PLAIN));
                int look = on ? BTN_ON : i == 0 && !now_status ? BTN_PRIMARY : BTN_PLAIN;
                if (x > r.x && x + w > r.x + r.w) x = r.x, p.y += 38;
                if (draw && ui_button(ui, ID("answer%d", i), rect(x, p.y, w, 32), on ? IC_CHECK : IC_NONE, tr(answers[i]), look)) {
                    const char *note = c.noting && c.noting == id && c.note.n ? c.note.p : NULL;
                    if (e == c.e) answer_chosen(event_get(e->id), c.occurrence, answer_status[i], note); else answer(e, answer_status[i], note);
                    c.noting = 0;
                }
                x += w + 6;
            }
            char when[160];
            span_text(when, sizeof when, s);
            if (draw) ui_access_hint(ui, ID("answer0"), arena_printf(&ui->frame, "%s, %s%s%s", event_title(e), when, other ? ". " : "", other ? text : "")); // Tab comes here past all that says what it is about
            if (id && x + 32 > r.x + r.w) x = r.x, p.y += 38;
            if (id && draw && ui_icon_button(ui, ID("answer-note"), rect(x, p.y, 32, 32), IC_COMPOSE, tr("Answer with a note"), c.noting == id ? BTN_ON : 0)) {
                c.noting = c.noting == id ? 0 : id;
                cal_set_text(&c.note, "");
                ui_focus(ui, c.noting ? ID("answer-text") : 0);
            }
        }
        p.y += 32;
        if (id && c.noting == id) {
            if (draw) ui_field(ui, ID("answer-text"), rect(r.x, p.y + 8, r.w, 34), &c.note, (FieldOpt){.placeholder = tr("A note to the organiser")});
            p.y += 42;
        }
        p.y += 6;
    }
    if (days && days <= LETTER_DAYS) day_rows_apart(&p, e);
    return p.y - r.y;
}

// ── What a guest has said, in his letter ────────────────────────
static float said_card(UI *ui, const CalEvent *e, Rect r, bool draw) {
    GuestSaid s;
    if (!event_said(e, &s)) return 0;
    Pen p = {ui, r, r.y, draw};
    CalEvent *here = s.event ? in_calendar(e) : NULL;
    const Email *from = email_get(e->letter);
    const char *email = s.who->email, *sent = from && from->from.n ? from->from.v[0].email : NULL;
    char when[160];
    card_head(&p, here ? here : e, false, here);
    if (draw) guest_row(&p, ID("said"), s.who, person_name(email, s.who->name), said_words(s.said), s.said);
    p.y += 36;
    const int days = event_letter_days(e);
    if (days && days <= LETTER_DAYS) day_rows(&p, e, true);
    if (days > LETTER_DAYS) say(&p, arena_printf(&ui->frame, tr("This letter names %d other days, too many to show them here. Open its file to see all of them."), days));
    if (event_letter_others(e)) say(&p, tr("There is more in the file of this letter than is shown here. Open it to see everything."));
    if (sent && !str_ieq(sent, email)) row(&p, IC_INFO, arena_printf(&ui->frame, tr("Sent by %.200s."), sent), 3, ui->t->text, NULL);
    const Span then = span_of(e->start, e->end, e->all_day, NULL);
    span_text(when, sizeof when, then);
    const bool there = s.has == s.said, other = s.old && e->start && s.has >= 0;
    if (other) say(&p, arena_printf(&ui->frame, tr("The answer was given for another time: %s."), when_lines(ui, when, !then.all_day && then.first == then.last)));
    else if (s.old && s.has >= 0) say(&p, tr("The answer was given for an earlier version."));
    say(&p, !s.event ? tr("This event is not in your calendar.") : s.has < 0 ? arena_printf(&ui->frame, tr("%.200s is not on the list of guests."), email)
            : there && s.old ? tr("Your calendar counts it all the same.") : there && !s.more ? tr("Your calendar has this answer.")
            : s.has && !there ? arena_printf(&ui->frame, tr("Your calendar has another answer: %s."), said_words(s.has)) : tr("Your calendar does not have this answer yet."));
    const Calendar *in = here ? cal_get(here->calendar) : NULL;
    const bool enter = (!there || s.more) && days <= LETTER_DAYS, out = there && s.old;
    if (s.has >= 0 && in && !in->readonly && (enter || out)) {
        if (enter && from && from->judged && from->dmarc != 1) say(&p, arena_printf(&ui->frame, tr("It is not certain that it comes from %.200s."), email)); // else the server had entered it
        const char *label = enter ? tr("Enter the answer") : tr("Take the answer out");
        p.y += 6;
        if (draw && ui_button(ui, ID("said-enter"), rect(r.x, p.y, ui_button_width(ui, IC_NONE, label, BTN_PLAIN), 32), IC_NONE, label, enter && !s.old && !s.has ? BTN_PRIMARY : BTN_PLAIN)) {
            event_said_enter(e, enter);
            toast_undo();
        }
        p.y += 38;
    }
    if (here) event_free(here);
    return p.y - r.y;
}

float event_card_height(const CalEvent *e, bool said, float w) {
    if (!app.ui) return 0;
    return (said ? said_card : card)(app.ui, e, rect(0, 0, w - 32, 0), false) + 28;
}
void view_event_card(const CalEvent *e, bool said, Rect r) {
    UI *ui = app.ui;
    if (!e || !ui) return;
    dl_border(ui->d, r, ui->t->line, 10, 1);
    ui_push_id(ui, ID("event-card-in-%s", e->uid ? e->uid : ""));
    (said ? said_card : card)(ui, e, rect(r.x + 16, r.y + 16, r.w - 32, r.h - 28), true);
    ui_pop_id(ui);
}

// ── Over the planner ────────────────────────────────────────────
enum { CARD_W = 376, CARD_FOOT = 48 };
static float card_full(UI *ui) { return 16 + card(ui, c.e, rect(0, 0, CARD_W - 32, 0), false) + 6 + CARD_FOOT; }
// A card that is too tall for the room above and below stands beside its event, not on it: a popup hangs from the
// lower left corner of what it is given
Rect cal_aside(UI *ui, Rect r, float w, float h) { // in the narrow column beside the mail always: the day is to be seen meanwhile
    const float gap = 6, edge = 8;
    if (!cal.beside && (h <= ui->h - edge - (r.y + r.h + gap) || h <= r.y - gap - edge)) return r;
    float left = (cal.beside ? cal.new_at.x : r.x) - gap - w, right = r.x + r.w + gap, y = MAX(edge, MIN(r.y, ui->h - edge - h));
    bool on_right = right + w <= ui->w - edge;
    if (!on_right && left < edge) return r;
    return rect(on_right ? right : left, y - gap, 0, 0);
}
void cal_open_card(const Item *it, Rect anchor) {
    cal_choose(it);
    if (c.e) event_free(c.e);
    c.e = event_copy(it->e);
    c.e->start = it->start;
    c.e->end = it->end;
    c.occurrence = it->start;
    event_free(c.was), c.was = event_copy(event_get(it->e->id) ? event_get(it->e->id) : it->e);
    c.noting = 0;
    c.said = event_day_said(c.e, c.occurrence);
    if (anchor.w <= 0) anchor = cal.chosen_at;
    c.anchor = anchor = cal_aside(app.ui, anchor, CARD_W, card_full(app.ui));
    ui_popup_open(app.ui, fixed_id("event-card"), anchor);
    ui_repaint(app.ui);
}
static void copy_details(const CalEvent *e) {
    char when[160];
    span_text(when, sizeof when, span_of(e->start, e->end, e->all_day, NULL));
    Buf b = {0}, u = {0};
    buf_fmt(&b, "%s\n%s\n", event_title(e), when);
    if (e->place && *e->place) buf_fmt(&b, "%s\n", e->place);
    if (e->url && *e->url) buf_fmt(&b, "%s\n", e->url);
    if (e->notes && *e->notes) buf_fmt(&b, "\n%s\n", e->notes);
    clip_set(&(ClipItem){"text/plain;charset=utf-8", b.p, b.n}, 1);
    buf_free(&b);
    buf_free(&u);
    ui_toast(app.ui, tr("Copied"), NULL, NULL, NULL);
}
static void write_guests(const CalEvent *e) {
    Draft d = {.account = cal_get(e->calendar) ? cal_get(e->calendar)->account : 0};
    for (int i = 0; i < e->guests.n; i++) {
        const Guest *g = &e->guests.v[i];
        if (g == event_me(e) || (g->organizer && !event_invited(e))) continue;
        Addr a = {xstrdup(e->guests.v[i].name), xstrdup(e->guests.v[i].email)};
        vec_push(&d.to, a);
    }
    d.subject = xstrdup(event_title(e));
    compose_open(&d);
}
enum { EM_OPEN = 1, EM_EDIT, EM_COPY, EM_DUPLICATE, EM_WRITE, EM_DELETE, EM_ANSWER = 10, EM_CAL = 100 };
static int event_items(const CalEvent *e, int says, MenuItem *items, bool in_card) { // says: our answer
    int n = 0, cals = -1;
    bool edit = cal_can_edit(e);
    if (!in_card) {
        items[n++] = (MenuItem){.label = tr("Open"), .icon = IC_EXPAND, .id = EM_OPEN, .shortcut = "enter"};
        items[n++] = (MenuItem){.label = tr("Edit"), .icon = IC_COMPOSE, .id = EM_EDIT, .shortcut = "e", .disabled = !edit};
    }
    items[n++] = (MenuItem){.label = tr("Duplicate"), .icon = IC_COPY, .id = EM_DUPLICATE};
    if (edit && cal_count() > 1) cals = n, items[n++] = (MenuItem){.label = tr("Move to calendar"), .icon = IC_CALENDAR};
    items[n++] = (MenuItem){.label = tr("Copy as text"), .icon = IC_FILE_TEXT, .id = EM_COPY};
    if (e->guests.n > 1) items[n++] = (MenuItem){.label = tr("Write to the guests"), .icon = IC_SEND, .id = EM_WRITE};
    if (!in_card && edit) {
        items[n++] = (MenuItem){0};
        items[n++] = (MenuItem){.label = tr("Delete"), .icon = IC_TRASH, .id = EM_DELETE, .danger = true, .shortcut = "delete"};
    }
    if (!in_card && event_invited(e) && event_me(e)) {
        items[n++] = (MenuItem){0};
        for (int i = 0; i < 3; i++) items[n++] = (MenuItem){.label = tr(i == 0 ? "Answer yes" : i == 1 ? "Answer maybe" : "Answer no"), .id = EM_ANSWER + i, .checked = says == answer_status[i]};
    }
    if (cals >= 0) {
        items[cals].submenu = n;
        for (int i = 0; i < cal_count() && i < 24; i++) {
            Calendar *k = cal_at(i);
            if (!k->readonly) items[n + items[cals].submenu_n++] = (MenuItem){.label = k->name, .id = EM_CAL + k->id, .dot = cal_tint(k->color), .checked = k->id == e->calendar};
        }
    }
    return n;
}
static struct { int event; i64 occurrence; } menu;
static void event_menu_do(int got, const CalEvent *e, i64 occurrence) {
    if (got >= EM_CAL) {
        CalEvent *n = event_copy(e); // a changed day takes its series along: it cannot lie anywhere else
        n->calendar = got - EM_CAL;
        event_save(n, 0, 0);
        event_free(n);
        toast_undo();
        return;
    }
    if (got >= EM_ANSWER) { answer_chosen(e, occurrence, answer_status[got - EM_ANSWER], NULL); return; }
    Item it = {.e = (CalEvent *)e, .start = occurrence, .end = occurrence + (e->end - e->start)};
    CalEvent *n;
    switch (got) {
    case EM_OPEN: cal_open_card(&it, (Rect){0}); break;
    case EM_EDIT: event_editor_open(e, occurrence, it.end); break;
    case EM_COPY: n = event_copy(e); n->start = occurrence; n->end = it.end; copy_details(n); event_free(n); break;
    case EM_DUPLICATE: cal_duplicate(e, occurrence); break;
    case EM_WRITE: write_guests(e); break;
    case EM_DELETE: cal_delete_event(e, occurrence); break;
    }
}
void cal_menu(const Item *it) {
    cal_choose(it);
    menu.event = it->e->id;
    menu.occurrence = it->start;
    ui_menu_open(app.ui, fixed_id("event-menu"), app.ui->mx, app.ui->my);
}
void cal_card_view(void) {
    UI *ui = app.ui;
    MenuItem items[64] = {0};
    CalEvent *live = event_get(menu.event);
    if (live) {
        int n = event_items(live, event_says(live, event_day_said(live, menu.occurrence) + 1), items, false), got = ui_menu(ui, fixed_id("event-menu"), items, n, false);
        if (got) event_menu_do(got, live, menu.occurrence);
    }
    if (!c.e) return;
    Id id = fixed_id("event-card");
    if (!ui_popup_is_open(ui, id)) { event_free(c.e); c.e = NULL; return; }
    // It may have been answered or changed since it opened
    live = event_get(c.e->id);
    if (!live) { ui_popup_close(ui, id); return; }
    const CalEvent *own = own_day(live, c.occurrence);
    if (own) { // somebody has changed this day alone: it stands here now, with whoever is asked to it
        if (c.noting == live->id) c.noting = own->id;
        live = event_get(own->id);
        c.occurrence = live->start;
        event_free(c.was), c.was = event_copy(live);
    }
    if (live->start != c.was->start || live->end != c.was->end || !rrule_same(live, c.was)) { // it was moved meanwhile: what stands here is what is answered
        i64 day = live->recurrence || !event_series(live) ? 0 : c.occurrence;
        CalEvent *now = event_meanwhile(c.was, c.was, &day);
        if (!now) { ui_popup_close(ui, id); return; }
        event_free(now);
        c.occurrence = day ? day : live->start;
    }
    event_free(c.was), c.was = event_copy(live);
    CalEvent *fresh = event_copy(live);
    fresh->start = c.occurrence;
    fresh->end = c.occurrence + (live->end - live->start);
    event_free(c.e);
    c.e = fresh;
    c.said = event_day_said(live, c.occurrence);
    bool edit = cal_can_edit(live), close = false;
    int got = 0;
    i64 occurrence = c.occurrence;
    float w = CARD_W, full = card_full(ui), h = full - 16 - 6 - CARD_FOOT, max = ui->h - 40;
    Rect body;
    if (!ui_popup_begin(ui, id, w, MIN(full, max), &body)) return;
    Rect foot = cut_bottom(&body, CARD_FOOT), in = body;
    Scroll s = ui_scroll_begin(ui, ID("event-card-scroll"), in, 16 + h + 6);
    card(ui, c.e, rect(in.x + 16, in.y + 16 - *s.offset, w - 32, h), true);
    ui_scroll_end(ui, &s);
    dl_rect(ui->d, rect(foot.x + 1, foot.y, foot.w - 2, 1), ui->t->line, 0);
    foot = inset(foot, 8, 8);
    if (edit) {
        if (ui_button(ui, ID("card-edit"), cut_left(&foot, ui_button_width(ui, IC_COMPOSE, tr("Edit"), BTN_QUIET)), IC_COMPOSE, tr("Edit"), BTN_QUIET)) got = EM_EDIT;
        if (ui_icon_button(ui, ID("card-delete"), cut_left(&foot, 32), IC_TRASH, tr("Delete|delete"), 0)) got = EM_DELETE;
    }
    Rect more = cut_left(&foot, 32);
    if (ui_icon_button(ui, ID("card-more"), more, IC_MORE, tr("More"), 0)) ui_menu_open_rect(ui, fixed_id("card-menu"), more);
    int n = event_items(live, live->my_status, items, true), pick = ui_menu(ui, fixed_id("card-menu"), items, n, false);
    if (pick) got = pick;
    if (!ui_typing(ui)) {
        if (edit && ui_shortcut(ui, "e")) got = EM_EDIT;
        if (edit && (ui_key(ui, KEY_DELETE, 0) || ui_key(ui, KEY_BACKSPACE, 0))) got = EM_DELETE;
    }
    close = got != 0;
    const Cmd back = close ? CMD_NONE : cmd_undo_key(); // an import opens the card of one event, and offers Undo below
    ui_popup_end(ui);
    if (back) { cmd_run(back); return; }
    if (close) ui_popup_close(ui, id), event_menu_do(got, live, occurrence);
    else if (cal_asking()) ui_popup_close(ui, id); // which days an answer is for
}
