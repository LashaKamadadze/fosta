// Moving, deleting and saving events, and the question that comes with a
// repeating one: only this, this and later, or all of them.
#include "app/calendar.h"
#include "app/shell.h"
#include "pim/pim.h"

static struct {
    CalEvent *e;           // as it should become, with the times of this occurrence
    CalEvent *was;         // as it was when that was asked: only the difference is meant (839). NULL: a new one
    i64 occurrence;
    bool deleting, open;
    bool series;           // which ones are meant
    bool can[3];           // which of scopes may be chosen
    bool rule_stays;       // it is moved, and its rule cannot go with it: the others would stay where they are, whatever was chosen
    Hears hears, each[3];  // somebody gets a letter: by any choice, by each of scopes
    enum { ASK_CHANGE, ASK_UNDO, ASK_REDO, ASK_ANSWER } what;
    int status; char *note; // the answer
    const char *name;      // of the action that is to be undone or done again
    u64 seen;              // how things stood when it was weighed who hears of it
} ask;

static bool answered = true;
// ── Carrying it out ─────────────────────────────────────────────
// What each choice does to a series, its days and its rule, and who hears of it, stands in calmodel.c: event_save, event_save_hears
static void ask_end(void) { free(ask.note); event_free(ask.e); event_free(ask.was); ask = (typeof(ask)){0}; }
static const char *who_hears(Hears who, int scope) { // the last words about it: no question may have come before, only a button
    if (who == HEARS_ORGANISER) return tr("The organiser gets a letter about it.");
    const CalEvent *each[] = {ask.e, event_get(ask.e->id)}; // who is no longer asked hears of it, too
    const Guest *one = NULL;
    const bool own = ask.series && scope; // a day that becomes one of its own asks everybody anew (1092)
    const bool same = ask.was && (ask.deleting || (!own && ask.e->start == (ask.occurrence ? ask.occurrence : ask.was->start) && ask.e->end - ask.e->start == ask.was->end - ask.was->start));
    for (int k = 0; k < 2; k++) for (int i = 0; each[k] && i < each[k]->guests.n; i++) {
        const Guest *g = &each[k]->guests.v[i];
        if (g->organizer || email_is_mine(g->email) || (g->status == 2 && same)) continue; // who has said no hears nothing, until it moves and he is asked anew (983)
        if (one && !str_ieq(one->email, g->email)) return tr("The guests get a letter about it.");
        one = g;
    }
    return one ? arena_printf(&app.ui->frame, tr("%s gets a letter about it."), person_name(one->email, one->name)) : NULL;
}
static void apply(int scope) {
    CalEvent *e = ask.e, *now = ask.was ? event_meanwhile(ask.was, ask.deleting ? ask.was : e, &ask.occurrence) : NULL;
    if (ask.was && !now) {
        answered = false; // the form comes back, if it was one, and says it itself
        ask_end();
        if (app.ui && !event_form_open()) ui_toast(app.ui, tr("This event is no longer there."), NULL, NULL, NULL);
        return;
    }
    if (now) event_free(e), ask.e = e = now;
    const Hears who = !ask.series ? ask.hears : ask.each[scope == 1 ? 0 : scope == 2 ? 1 : 2];
    const char *hears = who && app.ui ? who_hears(who, scope) : NULL;
    if (ask.deleting) event_delete(e->id, scope, ask.occurrence);
    else {
        cal.event = event_save(e, scope, ask.occurrence);
        cal.occurrence = e->start;
    }
    ask_end();
    toast_undo_and(hears);
}
static const int scopes[] = {1, 2, 0};
static const char *const scope_names[] = {"Only this one", "This and later ones", "All of them"};
// A new rule, and another calendar, cannot be for one day only. A changed day is alone already
static bool one_can(const CalEvent *e) {
    const CalEvent *old = event_get(e->id);
    return !old || old->recurrence || (rrule_same(old, e) && old->calendar == e->calendar);
}
static bool rule_stays(const CalEvent *e, i64 occurrence) { // on "the last workday of the month", say (858)
    const CalEvent *old = event_get(e->id);
    return old && occurrence && one_can(e) && !old->recurrence && !rrule_follows(old, occurrence, e, e->start);
}
static Hears ask_hears(const CalEvent *e, i64 occurrence, bool deleting, Hears each[3], bool can[3]) { // whoever hears of it by one of the choices
    Hears who = HEARS_NOBODY;
    const bool stays = !deleting && rule_stays(e, occurrence);
    for (int i = 0; i < 3; i++) {
        can[i] = i ? !stays : deleting || one_can(e);
        each[i] = can[i] ? deleting ? event_delete_hears(e->id, scopes[i], occurrence) : event_save_hears(e, scopes[i], occurrence) : HEARS_NOBODY;
        if (!who) who = each[i];
    }
    return who;
}
static bool many(const CalEvent *e, bool deleting) { // is it asked which ones are meant
    const CalEvent *old = event_get(e->id);
    return old && event_series(old) && (deleting || !old->recurrence);
}
Hears cal_change_hears(const CalEvent *e, i64 occurrence) {
    Hears each[3];
    bool can[3];
    return many(e, false) && occurrence ? ask_hears(e, occurrence, false, each, can) : event_save_hears(e, 0, 0);
}
static bool same_people(const CalEvent *a, const CalEvent *b) { // who of us answers, and whom: what was written is for him and for nobody else
    const Guest *me[2] = {event_me(a), event_me(b)}, *to[2] = {0};
    for (int k = 0; k < 2; k++) for (int i = 0; i < (k ? b : a)->guests.n; i++) if ((k ? b : a)->guests.v[i].organizer) to[k] = &(k ? b : a)->guests.v[i];
    return me[0] && me[1] && str_ieq(me[0]->email, me[1]->email) && to[0] && to[1] && str_ieq(to[0]->email, to[1]->email);
}
// Guests may be asked to it elsewhere while the question stands open, and they get a letter as well: then it says so (955)
static void weigh_again(void) {
    if (!ask.was || ask.seen == mail_version()) return;
    ask.seen = mail_version();
    if (ask.what == ASK_ANSWER) { // what stands in the question is what is answered
        CalEvent *is = event_meanwhile(ask.was, ask.was, &ask.occurrence);
        const CalEvent *e = is ? event_get(is->id) : NULL;
        if (!e || cal_answer_anew(e, ask.occurrence, !same_people(ask.was, e), ask.note)) ask.open = false;
        else event_free(ask.was), ask.was = event_copy(e);
        event_free(is);
        return;
    }
    i64 day = ask.occurrence;
    CalEvent *now = event_meanwhile(ask.was, ask.deleting ? ask.was : ask.e, &day);
    if (now && ask.series) ask.hears = ask_hears(now, day, ask.deleting, ask.each, ask.can); // else it is asked only because somebody hears of it
    event_free(now);
}
bool cal_asking(void) { return ask.open; }
bool cal_answered(void) { return answered; }
// told: it has been said already that the guests hear of it, by the button that was pressed
static void begin(CalEvent *e, i64 occurrence, bool deleting, bool told) {
    ask_end();
    const CalEvent *old = event_get(e->id);
    if (deleting && old && old->recurrence) occurrence = old->recurrence;
    ask = (typeof(ask)){.e = e, .was = old ? event_copy(old) : NULL, .occurrence = occurrence, .deleting = deleting, .rule_stays = !deleting && rule_stays(e, occurrence)};
    answered = true;
    ask.series = many(e, deleting) && occurrence;
    ask.hears = ask.series ? ask_hears(e, occurrence, deleting, ask.each, ask.can) : deleting ? event_delete_hears(e->id, 0, 0) : event_save_hears(e, 0, 0);
    if (!ask.series) ask.occurrence = 0;
    if (ask.series || (ask.hears && !told)) ask.open = true; // one question, for both
    else apply(0);
    if (app.ui) ui_repaint(app.ui);
}
void cal_answer_ask(const CalEvent *e, i64 day, int status, const char *note) {
    ask_end();
    ask = (typeof(ask)){.e = event_copy(e), .was = event_copy(e), .occurrence = day, .open = true, .series = true, .can = {true, false, true}, .hears = HEARS_ORGANISER, .each = {HEARS_ORGANISER, HEARS_NOBODY, HEARS_ORGANISER},
                        .what = ASK_ANSWER, .status = status, .note = note ? xstrdup(note) : NULL};
    if (app.ui) ui_repaint(app.ui);
}
bool cal_undo_asks(bool back) {
    const char *name;
    const Hears who = act_hears(back, &name);
    if (!who) return false;
    if (ask.open) return true;
    ask_end();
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
    begin(c, occurrence, false, false);
}
void cal_delete_event(const CalEvent *e, i64 occurrence) { begin(event_copy(e), occurrence, true, false); }
void cal_save_event(CalEvent *e, i64 occurrence, bool invite) {
    if (invite) event_organise(e);
    begin(e, occurrence, false, invite);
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
    if (event_foreign(c)) { // the organiser knows nothing of a second one, and would get answers to it: it is ours, and we have not asked anybody (984)
        while (c->guests.n) { Guest *g = &c->guests.v[--c->guests.n]; free(g->name), free(g->email); }
        c->my_status = 0;
    }
    event_editor_open(c, c->start, c->end);
    event_free(c);
}

// ── The question ────────────────────────────────────────────────
static void done_asking(int pick) { // -1: it stays as it is
    if (ask.what == ASK_ANSWER) {
        const CalEvent *e = event_get(ask.was->id);
        const i64 day = pick == 1 ? ask.occurrence : 0;
        char *note = ask.note;
        const int status = ask.status;
        ask.note = NULL;
        ask_end();
        if (pick >= 0 && e) cal_answer(e, day, status, note);
        free(note);
        return;
    }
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
    ask_end();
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
    weigh_again();
    const Theme *t = ui->t;
    Rect body;
    int pick = -1;
    char day[96];
    day_text_long(day, sizeof day, span_of(ask.occurrence, ask.occurrence, ask.e->all_day, NULL).first);
    const char *title = tr(ask.what == ASK_ANSWER ? ask.status == 1 ? "Answer yes" : ask.status == 2 ? "Answer no" : "Answer maybe" : ask.deleting ? "Delete a repeating event" : "Change a repeating event"), *text = arena_printf(&ui->frame, tr("“%s” on %s belongs to a series."), event_title(ask.e), day);
    if (ask.hears) { // by some of the choices nobody is told: then it says by which one is
        const char *told = ask.hears == HEARS_ORGANISER ? tr("The organiser gets a letter about it.") : tr("The guests get a letter about it."), *by = "";
        bool all = true;
        for (int i = 0; i < 3; i++) if (ask.can[i] && !ask.each[i]) all = false; else if (ask.can[i]) by = arena_printf(&ui->frame, "%s%s“%s”", by, *by ? ", " : "", tr(scope_names[i]));
        text = all ? arena_printf(&ui->frame, "%s %s", text, told) : arena_printf(&ui->frame, "%s %s: %s", text, by, told);
    }
    if (ask.rule_stays) text = arena_printf(&ui->frame, "%s %s", text, tr("The others keep their days: a rule like theirs cannot be moved to another day."));
    TextStyle head = ui_type(ui, T_HEAD), words = ui_type(ui, T_BODY);
    float w = MIN(400, ui->w - 32), tw = w - 48, lh = ui_line(ui, 22), row = ui_line(ui, 20);
    float hh = dl_paragraph(NULL, head, rect(0, 0, tw, 0), lh, 3, 0, title, -1), th = dl_paragraph(NULL, words, rect(0, 0, tw, 0), row, 9, 0, text, -1);
    if (ui_modal_begin(ui, ID("cal-scope"), &ask.open, w, 20 + hh + 8 + th + 12 + 42 * (float)(ask.can[0] + ask.can[1] + ask.can[2]) + 32 + 20, &body)) {
        Rect in = inset(body, 24, 20), hr = cut_top(&in, hh);
        dl_paragraph(ui->d, head, hr, lh, 3, t->text, title, -1);
        ui_access(ui, ID("scope-title"), hr, "heading", title, NULL);
        cut_top(&in, 8);
        Rect p = cut_top(&in, th);
        dl_paragraph(ui->d, words, p, row, 9, t->text2, text, -1);
        ui_access(ui, ID("scope-text"), p, "label", text, NULL);
        cut_top(&in, 4);
        cut_top(&in, 8);
        const int first = ask.can[0] ? 0 : 1;
        const bool safe = !ask.deleting && !ask.hears; // else Enter deletes nothing, and sends nothing to anybody
        if (ui_enter_is(ui, safe ? ID("scope%d", first) : ID("scope-no"))) { if (safe) pick = scopes[first]; else ask.open = false; }
        for (int i = first; i < 3; i++) {
            if (!ask.can[i]) continue;
            if (ui_button(ui, ID("scope%d", i), cut_top(&in, 36), IC_NONE, tr(scope_names[i]), BTN_LEFT_ALIGN | (i == first ? ask.deleting ? BTN_DANGER : BTN_PRIMARY : BTN_PLAIN))) pick = scopes[i];
            cut_top(&in, 6);
        }
        if (ui_button(ui, ID("scope-no"), cut_top(&in, 32), IC_NONE, tr("Cancel"), BTN_QUIET | BTN_LEFT_ALIGN)) ask.open = false;
        ui_modal_end(ui);
    }
    if (pick >= 0 || !ask.open) done_asking(pick);
}
