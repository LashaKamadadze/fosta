// Moving, deleting and saving events, and the question that comes with a
// repeating one: only this, this and later, or all of them.
#include "app/calendar.h"
#include "app/shell.h"
#include "pim/pim.h"

static struct {
    CalEvent *e;           // as it should become, with the times of this occurrence
    i64 occurrence;
    bool deleting, open, rule_changed;
    bool series;           // which ones are meant
    Hears hears;           // somebody gets a letter
    enum { ASK_CHANGE, ASK_UNDO, ASK_REDO } what;
    const char *name;      // of the action that is to be undone or done again
} ask;

// ── Series ──────────────────────────────────────────────────────
// Someone moved Tuesday's meeting to Wednesday at three and wants all of them
// there: the first one moves by as many days and clock minutes.
void series_shift(CalEvent *e, i64 occurrence, i64 start, i64 end) {
    const char *z = e->zone;
    Span was = span_of(occurrence, occurrence + (e->end - e->start), e->all_day, z), now = span_of(start, end, e->all_day, z), first = span_of(e->start, e->end, e->all_day, z);
    int days = now.first - was.first, minutes = now.from - was.from;
    i64 len = end - start;
    if (e->rrule && *e->rrule && days) {
        Repeat r;
        repeat_parse(e->rrule, first.first, &r);
        if (!r.custom) {
            if (r.freq == 2) {
                int by = ((days % 7) + 7) % 7;
                r.days = ((r.days << by) | (r.days >> (7 - by))) & 0x7f;
            }
            char rule[200];
            repeat_write(&r, first.first + days, e->all_day, z, rule, sizeof rule);
            free(e->rrule);
            e->rrule = xstrdup(rule);
        }
    }
    for (int i = 0; i < e->exdates.n; i++) {
        Span x = span_of(e->exdates.v[i], e->exdates.v[i], e->all_day, z);
        e->exdates.v[i] = e->all_day ? (i64)(x.first + days) * 86400 : day_at(x.first + days, x.from + minutes, z);
    }
    e->start = e->all_day ? (i64)(first.first + days) * 86400 : day_at(first.first + days, first.from + minutes, z);
    e->end = e->start + len;
}

// ── Carrying it out ─────────────────────────────────────────────
static bool asks_first(const CalEvent *e, i64 occurrence, bool deleting) {
    CalEvent *old = event_get(e->id);
    if (old && old->recurrence && deleting) return true; // a day that differs from its series
    return old && old->rrule && *old->rrule && occurrence;
}
// The rest of a series goes on from another day: its rule names that day now
static void rule_from_here(CalEvent *e, i64 occurrence) {
    CalEvent *old = event_get(e->id);
    if (!old || old->all_day != e->all_day) return;
    CalEvent *t = event_copy(e);
    t->start = occurrence;
    t->end = occurrence + (old->end - old->start);
    series_shift(t, occurrence, e->start, e->end);
    if (!str_eq(t->rrule, e->rrule)) {
        Repeat r;
        Day first = span_of(t->start, t->end, t->all_day, t->zone).first;
        repeat_parse(t->rrule, first, &r);
        if (r.end == 2) {
            enum { MAX_GONE = 4096 };
            i64 *v = arena_alloc(&app.ui->frame, MAX_GONE * sizeof *v);
            int n = rrule_expand(old, old->start, occurrence, v, MAX_GONE), gone = old->exdates.n;
            for (int i = 0; i < n; i++) gone += v[i] < occurrence;
            r.count = MAX(1, r.count - gone);
        }
        char rule[200];
        repeat_write(&r, first, t->all_day, t->zone, rule, sizeof rule);
        free(e->rrule);
        e->rrule = xstrdup(rule);
    }
    event_free(t);
}
static void apply(int scope) {
    CalEvent *e = ask.e;
    if (ask.deleting) event_delete(e->id, scope, ask.occurrence);
    else {
        if (scope == 0 && ask.occurrence && e->rrule && *e->rrule) {
            // The rule was written for this day; the series begins earlier
            CalEvent *old = event_get(e->id);
            if (old) {
                i64 start = e->start, end = e->end;
                if (old->all_day == e->all_day) {
                    e->start = old->start;
                    e->end = old->end;
                    if (!ask.rule_changed) free(e->rrule), e->rrule = xstrdup(old->rrule);
                    series_shift(e, ask.occurrence, start, end);
                }
            }
        }
        if (scope == 2 && !ask.rule_changed && e->rrule && *e->rrule) rule_from_here(e, ask.occurrence);
        int id = event_save(e, scope, ask.occurrence);
        cal.event = id;
        cal.occurrence = e->start;
    }
    event_free(ask.e);
    ask = (typeof(ask)){0};
    toast_undo();
}
static bool answered = true;
bool cal_asking(void) { return ask.open; }
bool cal_answered(void) { return answered; }
// told: it has been said already that the guests hear of it, by the button that was pressed
static void begin(CalEvent *e, i64 occurrence, bool deleting, bool rule_changed, bool told) {
    if (ask.e) event_free(ask.e);
    const CalEvent *old = event_get(e->id);
    if (deleting && old && old->recurrence) occurrence = old->recurrence;
    ask = (typeof(ask)){.e = e, .occurrence = occurrence, .deleting = deleting, .rule_changed = rule_changed};
    answered = true;
    ask.series = asks_first(e, occurrence, deleting);
    CalEvent now = *e;
    if (ask.series && !deleting && old) now.start += old->start - occurrence, now.end += old->start - occurrence; // as the series would have it
    ask.hears = event_hears(e->id, deleting ? NULL : &now);
    if (!ask.series) ask.occurrence = 0;
    if (ask.series || (ask.hears && !told)) ask.open = true; // one question, for both
    else apply(0);
    if (app.ui) ui_repaint(app.ui);
}
bool cal_undo_asks(bool back) {
    const char *name;
    const Hears who = act_hears(back, &name);
    if (!who) return false;
    if (ask.open) return true;
    if (ask.e) event_free(ask.e);
    ask = (typeof(ask)){.open = true, .hears = who, .what = back ? ASK_UNDO : ASK_REDO, .name = name};
    if (app.ui) ui_repaint(app.ui);
    return true;
}
void cal_move(const CalEvent *e, i64 occurrence, Span to) {
    CalEvent *c = event_copy(e);
    c->all_day = to.all_day;
    span_times(to, to.all_day, NULL, &c->start, &c->end);
    if (!to.all_day && !e->all_day) {
        // What the pointer did not touch stays exact, seconds and all
        Span was = span_of(occurrence, occurrence + (e->end - e->start), false, NULL);
        if (was.first == to.first && was.from == to.from) c->start = occurrence;
        if (was.last - was.first == to.last - to.first && was.to - was.from == to.to - to.from) c->end = c->start + (e->end - e->start);
    }
    begin(c, occurrence, false, false, false);
}
void cal_delete_event(const CalEvent *e, i64 occurrence) { begin(event_copy(e), occurrence, true, false, false); }
void cal_save_event(CalEvent *e, i64 occurrence, bool invite) {
    if (invite) event_organise(e);
    CalEvent *old = event_get(e->id);
    begin(e, occurrence, false, old && !str_eq(old->rrule, e->rrule), invite);
}
void cal_duplicate(const CalEvent *e, i64 occurrence) {
    CalEvent *c = event_copy(e);
    c->id = 0;
    free(c->jid); c->jid = NULL;
    free(c->uid); c->uid = NULL;
    c->recurrence = 0;
    c->end = occurrence + (e->end - e->start);
    c->start = occurrence;
    vec_free(&c->exdates);
    event_editor_open(c, c->start, c->end);
    event_free(c);
}

// ── The question ────────────────────────────────────────────────
static void done_asking(int pick) { // -1: it stays as it is
    if (ask.what != ASK_CHANGE) {
        const bool back = ask.what == ASK_UNDO;
        const char *name = ask.name, *now;
        ask = (typeof(ask)){0};
        act_hears(back, &now);
        if (pick >= 0 && now == name) undo_told(back); // else something else was done meanwhile
        return;
    }
    if (pick >= 0) { answered = true, apply(pick); return; }
    answered = false;
    event_free(ask.e);
    ask = (typeof(ask)){0};
}
static void tell_view(UI *ui) { // before a letter goes out that nobody has asked for by a button
    const char *title, *text, *yes, *no;
    const bool organiser = ask.hears == HEARS_ORGANISER;
    if (ask.what != ASK_CHANGE) {
        const bool back = ask.what == ASK_UNDO;
        title = back ? tr("Undo this?") : tr("Do this again?");
        text = arena_printf(&ui->frame, "%s. %s", ask.name, organiser ? tr("The organiser gets a letter about it.") : tr("The guests get a letter about it."));
        yes = organiser ? back ? tr("Undo and tell the organiser") : tr("Redo and tell the organiser") : back ? tr("Undo and tell the guests") : tr("Redo and tell the guests");
        no = tr("Leave it");
    } else if (ask.deleting) {
        title = arena_printf(&ui->frame, tr("Delete “%s”?"), event_title(ask.e));
        text = organiser ? tr("The organiser gets a letter that you are not coming.") : tr("The guests get a letter that it is cancelled.");
        yes = organiser ? tr("Delete and tell the organiser") : tr("Delete and tell the guests");
        no = tr("Keep it");
    } else {
        char when[160];
        span_text(when, sizeof when, span_of(ask.e->start, ask.e->end, ask.e->all_day, NULL));
        title = tr("Tell the guests?");
        text = arena_printf(&ui->frame, tr("“%s” would then be: %s. The guests get a letter about it."), event_title(ask.e), when);
        yes = tr("Change and tell the guests");
        no = tr("Put it back");
    }
    const int said = ui_confirm_ex(ui, ID("cal-tell"), &ask.open, title, text, yes, no, true); // Enter does not send
    if (said) done_asking(said == 1 ? 0 : -1);
}
void cal_change_dialogs(void) {
    UI *ui = app.ui;
    if (!ask.open) return;
    if (!ask.series) { tell_view(ui); return; }
    const Theme *t = ui->t;
    Rect body;
    int pick = -1;
    bool one = !ask.rule_changed || ask.deleting; // a new rule cannot be for one day only
    char day[96];
    day_text_long(day, sizeof day, span_of(ask.occurrence, ask.occurrence, ask.e->all_day, NULL).first);
    const char *title = tr(ask.deleting ? "Delete a repeating event" : "Change a repeating event"), *text = arena_printf(&ui->frame, tr("“%s” on %s belongs to a series."), event_title(ask.e), day);
    if (ask.hears) text = arena_printf(&ui->frame, "%s %s", text, ask.hears == HEARS_ORGANISER ? tr("The organiser gets a letter about it.") : tr("The guests get a letter about it."));
    TextStyle head = ui_type(ui, T_HEAD), words = ui_type(ui, T_BODY);
    float w = MIN(400, ui->w - 32), tw = w - 48, lh = ui_line(ui, 22), row = ui_line(ui, 20);
    float hh = dl_paragraph(NULL, head, rect(0, 0, tw, 0), lh, 3, 0, title, -1), th = dl_paragraph(NULL, words, rect(0, 0, tw, 0), row, 9, 0, text, -1);
    if (ui_modal_begin(ui, ID("cal-scope"), &ask.open, w, 20 + hh + 8 + th + 12 + (one ? 126 : 84) + 32 + 20, &body)) {
        Rect in = inset(body, 24, 20), hr = cut_top(&in, hh);
        dl_paragraph(ui->d, head, hr, lh, 3, t->text, title, -1);
        ui_access(ui, ID("scope-title"), hr, "heading", title, NULL);
        cut_top(&in, 8);
        Rect p = cut_top(&in, th);
        dl_paragraph(ui->d, words, p, row, 9, t->text2, text, -1);
        ui_access(ui, ID("scope-text"), p, "label", text, NULL);
        cut_top(&in, 4);
        cut_top(&in, 8);
        static const char *const names[] = {"Only this one", "This and later ones", "All of them"};
        static const int scopes[] = {1, 2, 0};
        for (int i = one ? 0 : 1; i < 3; i++) {
            if (ui_button(ui, ID("scope%d", i), cut_top(&in, 36), IC_NONE, tr(names[i]), BTN_LEFT_ALIGN | (i == (one ? 0 : 1) ? ask.deleting ? BTN_DANGER : BTN_PRIMARY : BTN_PLAIN))) pick = scopes[i];
            cut_top(&in, 6);
        }
        if (ui_button(ui, ID("scope-no"), cut_top(&in, 32), IC_NONE, tr("Cancel"), BTN_QUIET | BTN_LEFT_ALIGN)) ask.open = false;
        ui_modal_end(ui);
    }
    if (pick >= 0 || !ask.open) done_asking(pick);
}
