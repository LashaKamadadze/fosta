// The event editor. Times are typed as people say them and shown back as they
// were understood; everything else is one row each.
#include "app/calendar.h"
#include "app/shell.h"
#include "pim/pim.h"
#include <math.h>
#include <time.h>

enum { ICON_COL = 36, ROW = 36, GAP = 10 };
static struct {
    bool open, started, shut;   // shut: asked to close with changes
    bool waiting;               // for the answer which ones of a series are meant
    CalEvent *e;                // the copy being changed
    i64 occurrence;
    char *before;               // everything as it was, to know about changes
    char *first;                // the form as it was opened: what differs from it has been written by somebody here
    CalEvent *raw;              // the event as it was in the calendar then; NULL: a new one
    bool back;                  // it came back after a sudden end: Enter alone does not save it
    char *told;                 // the same of what guests are told
    int others;                 // guests beside us when it was opened
    bool uninvited;             // and nobody has invited them
    Span s;                     // the times on the clock of its zone
    char zone[64];              // "" for here
    struct { Span s; char zone[64]; i64 start, end; } was; // when it was opened
    Buf title, place, start, end, notes, url, guest, every, times, until;
    bool start_bad, end_bad;
    Repeat rep;
    Repeat rep_own;             // as it is when nobody touches it: the rule of the series, whose weekday goes with the day
    bool own_rule;              // the repeat editor is open
    char from[256];             // the address that the guests are invited from, when somebody has chosen one
    int guest_row;
    Day pick_shows;
    int picking;                // 1 start, 2 end
    bool pick_fresh;            // it has just been opened: the keyboard goes there
    int scroll_to_guests;
    double turned;              // when saving came to mean something else for the guests, without the person: follow
    bool invite;                // Send invitations was pressed in the list of guests
} ed;

// ── Times ───────────────────────────────────────────────────────
static const char *zone_arg(void) { return *ed.zone ? ed.zone : NULL; }
static void show_times(void) { // the fields say what is set
    char d[64], c[24], t[96];
    day_text(d, sizeof d, ed.s.first, true);
    clock_text(c, sizeof c, ed.s.from);
    snprintf(t, sizeof t, ed.s.all_day ? "%s" : "%s, %s", d, c);
    cal_set_text(&ed.start, t);
    day_text(d, sizeof d, ed.s.last, true);
    clock_text(c, sizeof c, ed.s.to);
    if (ed.s.all_day) snprintf(t, sizeof t, "%s", d);
    else if (ed.s.first == ed.s.last) snprintf(t, sizeof t, "%s", c);
    else snprintf(t, sizeof t, "%s, %s", d, c);
    cal_set_text(&ed.end, t);
    ed.start_bad = ed.end_bad = false;
}
static bool same_repeat(const Repeat *a, const Repeat *b) { return a->custom == b->custom && a->freq == b->freq && a->every == b->every && a->days == b->days && a->by == b->by && a->end == b->end && (a->end != 1 || a->until == b->until) && (a->end != 2 || a->count == b->count); }
static int minutes_long(void) { return (ed.s.last - ed.s.first) * DAY_MIN + ed.s.to - ed.s.from; }
static void set_start(Day d, int minute) { // the end moves along
    const int by = ((d - ed.s.first) % 7 + 7) % 7;
    int len = minutes_long();
    ed.s.last += d - ed.s.first;
    ed.s.first = d;
    if (!ed.s.all_day) {
        ed.s.from = minute;
        int end = minute + MAX(len, 0);
        ed.s.last = d + (end > 0 ? (end - 1) / DAY_MIN : 0);
        ed.s.to = end - (ed.s.last - d) * DAY_MIN;
    }
    if (ed.rep.freq != 2) return;
    const bool own = same_repeat(&ed.rep, &ed.rep_own);
    if (own && ed.occurrence) ed.rep.days = ((ed.rep.days << by) | (ed.rep.days >> (7 - by))) & 0x7f; // all its days move along
    else if (!ed.own_rule) ed.rep.days = 1u << day_weekday(d);
    if (own) ed.rep_own = ed.rep;
}
static void set_end(Day d, int minute) {
    if (ed.s.all_day) { ed.s.last = MAX(d, ed.s.first); return; }
    ed.s.last = d;
    ed.s.to = minute;
    if (minute == 0 && d > ed.s.first) ed.s.last--, ed.s.to = DAY_MIN;
    if (ed.s.last < ed.s.first || minutes_long() < 0) ed.s.last = ed.s.first + (ed.s.to <= ed.s.from); // "to 1:00" is after midnight
}
static void read_start(void) {
    Said w;
    ed.start_bad = !words_when(ed.start.p ? ed.start.p : "", time(NULL), zone_arg(), &w);
    if (ed.start_bad) return;
    if (w.has_time && ed.s.all_day) ed.s.all_day = false, ed.s.last = ed.s.first, ed.s.to = 60, ed.s.from = 0;
    set_start(w.has_date ? w.date : ed.s.first, w.has_time ? w.from : ed.s.from);
    if (w.has_end) { // "tomorrow 3 to 5pm" says both
        Span s = said_span(&w, &ed.s);
        ed.s = s;
    }
}
static void read_end(void) {
    Said w;
    const char *p = ed.end.p ? ed.end.p : "";
    // "2 hours" is a length here
    char as_length[128];
    snprintf(as_length, sizeof as_length, "at 0:00 for %s", p);
    ed.end_bad = false;
    if (words_when(as_length, time(NULL), zone_arg(), &w) && w.has_end && w.to > 0 && !strchr(p, ':')) {
        int end = ed.s.from + w.to;
        ed.s.last = ed.s.first + (end - 1) / DAY_MIN;
        ed.s.to = end - (ed.s.last - ed.s.first) * DAY_MIN;
        return;
    }
    ed.end_bad = !words_when(p, time(NULL), zone_arg(), &w);
    if (ed.end_bad) return;
    set_end(w.has_date ? w.date : ed.s.first, w.has_time ? w.from : ed.s.to);
}

// ── Opening, saving ─────────────────────────────────────────────
static void collect(CalEvent *e) {
    struct { char **to; Buf *from; } texts[] = {{&e->title, &ed.title}, {&e->place, &ed.place}, {&e->notes, &ed.notes}, {&e->url, &ed.url}};
    for (int i = 0; i < COUNT(texts); i++) {
        free(*texts[i].to);
        *texts[i].to = xstrdup(texts[i].from->n ? texts[i].from->p : "");
    }
    e->all_day = ed.s.all_day;
    const Span *a = &ed.s, *b = &ed.was.s;
    if (a->first == b->first && a->last == b->last && a->from == b->from && a->to == b->to && a->all_day == b->all_day && str_eq(ed.zone, ed.was.zone))
        e->start = ed.was.start, e->end = ed.was.end; // to the second, and in the right one of two hours when the clocks go back
    else span_times(ed.s, ed.s.all_day, zone_arg(), &e->start, &e->end);
    free(e->zone);
    e->zone = *ed.zone ? xstrdup(ed.zone) : NULL;
    char rule[200];
    if (!ed.rep.custom && !(ed.occurrence && same_repeat(&ed.rep, &ed.rep_own))) { // else the rule of the series stands as it is written, and moves with its days (event_save)
        repeat_write(&ed.rep, ed.s.first, ed.s.all_day, zone_arg(), rule, sizeof rule);
        free(e->rrule);
        e->rrule = *rule ? xstrdup(rule) : NULL;
    }
}
static char *state_text(bool told) { // two of these are equal when nothing changed. told: nothing that a guest hears of
    CalEvent *e = event_copy(ed.e);
    collect(e);
    Buf b = {0};
    buf_fmt(&b, "%s|%s|%s|%s|%s|%s|%s|%lld|%lld|%d|%d|%d", told ? "" : ed.from, e->title, e->place, e->notes, e->url, e->zone ? e->zone : "", e->rrule ? e->rrule : "",
            (long long)e->start, (long long)e->end, e->all_day, !told && e->busy, told ? 0 : e->calendar);
    for (int i = 0; i < e->guests.n; i++) buf_fmt(&b, "|%s%s", e->guests.v[i].email, told && e->guests.v[i].optional ? "?" : "");
    for (int i = 0; i < e->alarms.n && !told; i++) buf_fmt(&b, "|%d", e->alarms.v[i]);
    event_free(e);
    return b.p;
}
static bool organised(const CalEvent *e) { for (int i = 0; i < e->guests.n; i++) if (e->guests.v[i].organizer) return true; return false; }
static bool ok_times(void) { return !ed.start_bad && !ed.end_bad; }
static bool ed_over(void) { const Calendar *c = cal_get(ed.e->calendar); const Account *a = c ? account_get(c->account) : NULL; return !(a && a->parent); }
// What becomes of the guests when it is saved
typedef enum { ASK_NOBODY, ASK_INVITE, ASK_TELL, ASK_UNINVITED, ASK_CANNOT, ASK_LATER } Asks; // uninvited: they are in the list, and nobody has ever asked them; that is not done unasked. cannot: see event_tells. later: it goes to another account with the same save, and nobody is written to by a move
static int account_of(int calendar) { const Calendar *c = cal_get(calendar); return c ? c->account : 0; }
static bool goes_over(void) { return ed.e->id && ed.raw && account_of(ed.raw->calendar) != account_of(ed.e->calendar); }
static const char *from_other(void) { // it lies in the calendar of one of our accounts, and the guests were asked from another: only that one could tell them
    for (int i = 0; i < ed.e->guests.n; i++) if (ed.e->guests.v[i].organizer) return event_foreign(ed.e) && email_is_mine(ed.e->guests.v[i].email) ? ed.e->guests.v[i].email : NULL;
    return NULL;
}
static Asks asks(void) {
    if (!event_others(ed.e) && !ed.others) return ASK_NOBODY;
    CalEvent *e = event_copy(ed.e);
    collect(e);
    const Tells can = event_tells(e);
    event_free(e);
    if (can == TELLS_THEIRS) return from_other() ? ASK_CANNOT : ASK_NOBODY;
    if (can != TELLS) return ASK_CANNOT;
    if (goes_over() && !organised(ed.e)) return ASK_LATER;
    if (ed.uninvited) return ASK_UNINVITED;
    if (!ed.others) return ASK_INVITE;
    char *now = state_text(true);
    bool news = !str_eq(now, ed.told);
    free(now);
    if (news) { // the last word has whoever makes the orders
        e = event_copy(ed.e);
        collect(e);
        event_organise(e);
        news = cal_change_hears(e, ed.occurrence);
        event_free(e);
    }
    return news ? ASK_TELL : ASK_NOBODY;
}
// From which address: each account has some, and a calendar that the event lies in then, as its server is the one that writes. Of an event that is there already only those of its own account
enum { MAX_FROM = 32 };
typedef struct { const char *email; int calendar; } From;
static int froms(From *out, int max) {
    int n = 0;
    for (int i = 0; i < account_count(); i++) {
        const Account *a = account_at(i);
        int calendar = account_of(ed.e->calendar) == a->id ? ed.e->calendar : 0;
        if (a->parent || (ed.e->id && !calendar)) continue;
        for (int pass = 0; pass < 2; pass++) for (int k = 0; !calendar && k < cal_count(); k++) if (cal_at(k)->account == a->id && !cal_at(k)->readonly && (pass || cal_at(k)->is_default)) calendar = cal_at(k)->id;
        if (!calendar) continue;
        for (int k = -1; k < a->identities.n && n < max; k++) {
            const char *email = k < 0 ? a->email : a->identities.v[k].email;
            bool new = addr_valid(email) && !strchr(email, '*');
            for (int x = 0; x < n && new; x++) new = out[x].calendar != calendar || !str_ieq(out[x].email, email);
            if (new) out[n++] = (From){email, calendar};
        }
    }
    return n;
}
static int from_chosen(const From *v, int n) { // -1: none of them
    int at = -1;
    for (int i = n; i-- > 0;) if (v[i].calendar == ed.e->calendar && (at < 0 || !str_ieq(v[at].email, ed.from) || str_ieq(v[i].email, ed.from))) at = i;
    return at;
}
static void set_before(const char *s) { free(ed.before); ed.before = xstrdup(s); }
bool event_editor_unsaved(void) { // also while it is asked which ones of a series are meant
    if ((!ed.open && !ed.waiting) || !ed.e) return false;
    if (ed.guest.n) return true;
    char *now = state_text(false);
    const bool changed = !str_eq(now, ed.before);
    free(now);
    return changed;
}
// ── The form as it stands ───────────────────────────────────────
// Kept while it is open (compose_keep.c), and laid over the event again when that has changed meanwhile: in groups, and only
// those that somebody has changed here. The rest is the event's, as it is now
static void guests_put(JW *w, const CalEvent *e) {
    jw_key(w, "guests");
    jw_arr(w);
    for (int i = 0; i < e->guests.n; i++) {
        const Guest *g = &e->guests.v[i];
        jw_obj(w); jw_kstr(w, "name", g->name ? g->name : ""); jw_kstr(w, "email", g->email ? g->email : ""); jw_kint(w, "status", g->status); jw_kbool(w, "organizer", g->organizer); jw_kbool(w, "optional", g->optional); jw_end_obj(w);
    }
    jw_end_arr(w);
}
static void guests_take(CalEvent *e, const Json *list) {
    CalEvent was = {.guests = e->guests}; // what they have answered since is known here
    memset(&e->guests, 0, sizeof e->guests);
    for (const Json *j = list ? list->child : NULL; j; j = j->next) {
        const char *email = json_str(j, "email");
        if (!email) continue;
        Guest g = {.name = xstrdup(json_str(j, "name") ? json_str(j, "name") : ""), .email = xstrdup(email), .status = (int)CLAMP(json_int(j, "status", 0), 0, 3), .organizer = json_bool(j, "organizer", false), .optional = json_bool(j, "optional", false)};
        for (int i = 0; i < was.guests.n; i++) if (str_ieq(was.guests.v[i].email, email)) g.status = was.guests.v[i].status;
        vec_push(&e->guests, g);
    }
    for (int i = 0; i < was.guests.n; i++) free(was.guests.v[i].name), free(was.guests.v[i].email);
    vec_free(&was.guests);
}
static void place_put(JW *w, int calendar) {
    const Calendar *c = cal_get(calendar);
    const Account *a = c ? account_get(c->account) : NULL;
    jw_key(w, "calendar");
    jw_obj(w); jw_kint(w, "account", c ? c->account : 0); jw_kstr(w, "email", a ? a->email : ""); jw_kstr(w, "jid", c && c->jid ? c->jid : ""); jw_end_obj(w);
}
static const Account *place_account(const Json *c) { // the same one, not another that has its number by now
    const Account *a = account_get((int)json_int(c, "account", 0));
    return a && str_eq(a->email, json_str(c, "email")) ? a : NULL;
}
static int place_calendar(const Json *c) {
    const Account *a = place_account(c);
    for (int i = 0; a && i < cal_count(); i++) if (cal_at(i)->account == a->id && str_eq(cal_at(i)->jid, json_str(c, "jid"))) return cal_at(i)->id;
    return 0;
}
static const char *const written[] = {"title", "place", "notes", "url", "guest"};
static Buf *written_in(int i) { Buf *const v[] = {&ed.title, &ed.place, &ed.notes, &ed.url, &ed.guest}; return v[i]; }
static void put_buf(JW *w, const char *key, const Buf *b) { jw_kstr(w, key, b->n ? b->p : ""); }
static char *form_text(void) {
    JW w = {0};
    jw_obj(&w);
    for (int i = 0; i < COUNT(written); i++) put_buf(&w, written[i], written_in(i));
    jw_key(&w, "when");
    jw_obj(&w);
    jw_kint(&w, "first", ed.s.first); jw_kint(&w, "last", ed.s.last); jw_kint(&w, "from", ed.s.from); jw_kint(&w, "to", ed.s.to); jw_kbool(&w, "allDay", ed.s.all_day); jw_kstr(&w, "zone", ed.zone);
    if (ed.start_bad) put_buf(&w, "start", &ed.start); // not understood yet
    if (ed.end_bad) put_buf(&w, "end", &ed.end);
    jw_end_obj(&w);
    jw_key(&w, "repeat");
    jw_obj(&w);
    const Repeat *p = &ed.rep;
    jw_kint(&w, "freq", p->freq); jw_kint(&w, "every", p->every); jw_kint(&w, "days", p->days); jw_kint(&w, "by", p->by); jw_kint(&w, "end", p->end); jw_kint(&w, "until", p->until); jw_kint(&w, "count", p->count);
    jw_kbool(&w, "custom", p->custom); jw_kbool(&w, "own", ed.own_rule); jw_kbool(&w, "untouched", same_repeat(p, &ed.rep_own));
    if (p->custom) jw_kstr(&w, "rule", ed.e->rrule ? ed.e->rrule : "");
    put_buf(&w, "everyText", &ed.every); put_buf(&w, "timesText", &ed.times); put_buf(&w, "untilText", &ed.until);
    jw_end_obj(&w);
    guests_put(&w, ed.e);
    jw_key(&w, "alarms");
    jw_arr(&w);
    for (int i = 0; i < ed.e->alarms.n; i++) jw_int(&w, ed.e->alarms.v[i]);
    jw_end_arr(&w);
    jw_kbool(&w, "busy", ed.e->busy);
    jw_kstr(&w, "from", ed.from);
    place_put(&w, ed.e->calendar);
    jw_end_obj(&w);
    return w.b.p;
}
static bool same_json(const Json *a, const Json *b) {
    if (!a || !b) return a == b;
    Buf x = {0}, y = {0};
    json_write(a, &x), json_write(b, &y);
    bool same = str_eq(x.p, y.p);
    buf_free(&x), buf_free(&y);
    return same;
}
static void form_lay(const Json *now, const Json *was) { // was NULL: all of it
    #define MINE(key) (json_get(now, key) && (!was || !same_json(json_get(now, key), json_get(was, key))))
    for (int i = 0; i < COUNT(written); i++) if (MINE(written[i])) cal_set_text(written_in(i), json_str(now, written[i]));
    const Json *j = json_get(now, "when");
    if (MINE("when")) {
        ed.s = (Span){(Day)CLAMP(json_int(j, "first", ed.s.first), -700000, 3000000), 0, (int)CLAMP(json_int(j, "from", 0), 0, DAY_MIN), (int)CLAMP(json_int(j, "to", 0), 0, DAY_MIN), json_bool(j, "allDay", false)};
        ed.s.last = (Day)CLAMP(json_int(j, "last", ed.s.first), ed.s.first, ed.s.first + 100000);
        snprintf(ed.zone, sizeof ed.zone, "%s", json_str(j, "zone") ? json_str(j, "zone") : "");
        show_times();
        if (json_str(j, "start")) cal_set_text(&ed.start, json_str(j, "start")), ed.start_bad = true;
        if (json_str(j, "end")) cal_set_text(&ed.end, json_str(j, "end")), ed.end_bad = true;
    }
    if (MINE("repeat")) {
        j = json_get(now, "repeat");
        ed.rep = (Repeat){(int)CLAMP(json_int(j, "freq", 0), 0, 4), (int)CLAMP(json_int(j, "every", 1), 1, 999), (u32)json_int(j, "days", 0) & 0x7f, (int)CLAMP(json_int(j, "by", 0), 0, 2), (int)CLAMP(json_int(j, "end", 0), 0, 2),
                          (Day)CLAMP(json_int(j, "until", 0), -700000, 3000000), (int)CLAMP(json_int(j, "count", 1), 1, 100000), json_bool(j, "custom", false)};
        ed.own_rule = json_bool(j, "own", false);
        if (json_bool(j, "untouched", false)) ed.rep_own = ed.rep;
        if (ed.rep.custom) { free(ed.e->rrule); ed.e->rrule = xstrdup(json_str(j, "rule") ? json_str(j, "rule") : ""); }
        cal_set_text(&ed.every, json_str(j, "everyText")); cal_set_text(&ed.times, json_str(j, "timesText")); cal_set_text(&ed.until, json_str(j, "untilText"));
    }
    if (MINE("guests")) guests_take(ed.e, json_get(now, "guests"));
    if (MINE("alarms")) {
        ed.e->alarms.n = 0;
        for (j = json_get(now, "alarms")->child; j; j = j->next) if (j->type == J_NUM) vec_push(&ed.e->alarms, (int)CLAMP(j->num, -525600, 5256000));
    }
    if (MINE("from")) snprintf(ed.from, sizeof ed.from, "%s", json_str(now, "from") ? json_str(now, "from") : "");
    if (MINE("busy")) ed.e->busy = json_bool(now, "busy", true);
    if (MINE("calendar") && place_calendar(json_get(now, "calendar"))) ed.e->calendar = place_calendar(json_get(now, "calendar"));
    #undef MINE
}
static bool same_raw(const CalEvent *a, const CalEvent *b) { // as far as the form shows it
    #define SAME(f) str_eq(a->f ? a->f : "", b->f ? b->f : "")
    bool same = SAME(title) && SAME(place) && SAME(notes) && SAME(url) && SAME(zone) && rrule_same(a, b) && a->start == b->start && a->end == b->end && a->all_day == b->all_day && a->busy == b->busy && a->calendar == b->calendar
             && a->guests.n == b->guests.n && a->alarms.n == b->alarms.n && a->exdates.n == b->exdates.n;
    #undef SAME
    for (int i = 0; same && i < a->guests.n; i++) same = str_ieq(a->guests.v[i].email, b->guests.v[i].email) && a->guests.v[i].status == b->guests.v[i].status;
    for (int i = 0; same && i < a->alarms.n; i++) same = a->alarms.v[i] == b->alarms.v[i];
    return same;
}
static bool day_is_there(const CalEvent *e, i64 day) { // of a series, as its rule is now
    i64 t;
    for (int i = 0; i < e->exdates.n; i++) if (e->exdates.v[i] == day) return false;
    return e->rrule && *e->rrule && rrule_expand(e, day, day + 1, &t, 1) == 1 && t == day;
}
static void as_new(bool foreign) { // the event it was is gone: what was written is kept as one of its own
    ed.e->id = 0;
    ed.occurrence = 0;
    ed.e->recurrence = 0;
    free(ed.e->jid); ed.e->jid = NULL;
    free(ed.e->uid); ed.e->uid = event_new_uid();
    if (ed.raw) event_free(ed.raw), ed.raw = NULL;
    if (foreign) for (int i = ed.e->guests.n; i-- > 0;) { free(ed.e->guests.v[i].name), free(ed.e->guests.v[i].email); vec_del(&ed.e->guests, i); } // somebody else had asked them
    if (!cal_can_edit(ed.e)) ed.e->calendar = cal_default();
    ed.others = 0, ed.uninvited = false;
}
static char *form_whole(void) {
    const Calendar *c = cal_get(ed.raw ? ed.raw->calendar : ed.e->calendar);
    char *now = form_text();
    JW w = {0};
    jw_obj(&w);
    jw_kstr(&w, "uid", ed.e->uid ? ed.e->uid : "");
    jw_kbool(&w, "new", !ed.e->id);
    if (!ed.e->id) jw_kbool(&w, "uninvited", ed.uninvited);
    if (ed.e->id) {
        jw_kint(&w, "day", ed.occurrence ? ed.occurrence : ed.e->recurrence);
        jw_kbool(&w, "foreign", event_foreign(ed.raw ? ed.raw : ed.e));
        if (c) place_put(&w, c->id); // where it lies; where it shall lie is in the form
    }
    if (ed.first) jw_key(&w, "was"), jw_raw(&w, ed.first);
    jw_key(&w, "now"); jw_raw(&w, now);
    jw_end_obj(&w);
    free(now);
    return w.b.p;
}
char *event_form_text(void) { return event_editor_unsaved() ? form_whole() : ed.open || ed.waiting ? NULL : cal_quick_form(); }
void event_form_shut(void) { ed.open = false; if (ed.e) event_free(ed.e), ed.e = NULL; }
void event_editor_uninvited(void) { ed.uninvited = true; }
void event_editor_typed(void) { set_before(""); } // what it was opened with has been typed a moment ago, and is nowhere else
static void fill(const CalEvent *e, i64 start, i64 end) {
    CalEvent blank = {.busy = true, .start = start, .end = end > start ? end : start + 3600};
    if (ed.e) event_free(ed.e);
    ed.e = event_copy(e ? e : &blank);
    if (!e) vec_push(&ed.e->alarms, 10);
    if (!ed.e->calendar) ed.e->calendar = cal_default();
    if (!ed.e->id && !(ed.e->uid && *ed.e->uid)) free(ed.e->uid), ed.e->uid = event_new_uid(); // it is known by that before it is saved
    if (ed.raw) event_free(ed.raw);
    ed.raw = event_get(ed.e->id) ? event_copy(event_get(ed.e->id)) : NULL;
    if (start) ed.e->start = start, ed.e->end = end > start ? end : start + (e ? e->end - e->start : 3600);
    else if (!e) {
        Said none = {0};
        Span s = said_span(&none, NULL);
        span_times(s, false, NULL, &ed.e->start, &ed.e->end);
    }
    ed.occurrence = ed.e->id && !ed.e->recurrence && event_series(ed.e) ? ed.e->start : 0;
    // A zone that shows the same time as here needs no mention
    i64 off_there, off_here;
    int m1, m2;
    snprintf(ed.zone, sizeof ed.zone, "%s", ed.e->zone && !ed.e->all_day ? ed.e->zone : "");
    off_there = (i64)day_of(ed.e->start, zone_arg(), &m1) * DAY_MIN + m1;
    off_here = (i64)day_of(ed.e->start, NULL, &m2) * DAY_MIN + m2;
    CalEvent here = {.all_day = ed.e->all_day}; // but in the hour that comes twice here the clock alone does not say which of the two it is
    if (off_there == off_here && !(ed.e->rrule && *ed.e->rrule) && event_unwall(&here, event_wall(&here, ed.e->start)) == ed.e->start) ed.zone[0] = 0;
    ed.s = span_of(ed.e->start, ed.e->end, ed.e->all_day, zone_arg());
    ed.was.s = ed.s;
    ed.was.start = ed.e->start;
    ed.was.end = ed.e->end;
    snprintf(ed.was.zone, sizeof ed.was.zone, "%s", ed.zone);
    cal_set_text(&ed.title, ed.e->title);
    cal_set_text(&ed.place, ed.e->place);
    cal_set_text(&ed.notes, ed.e->notes);
    cal_set_text(&ed.url, ed.e->url);
    cal_set_text(&ed.guest, "");
    *ed.from = 0;
    // Rules are told from the first day of the series: "the second Tuesday"
    CalEvent *series = event_get(ed.e->id);
    Day from = series && ed.occurrence ? span_of(series->start, series->end, series->all_day, series->zone).first : ed.s.first;
    repeat_parse(ed.e->rrule, from, &ed.rep);
    if (ed.e->rrule && *ed.e->rrule && ed.rep.freq == 0) ed.rep.custom = true;
    if (!ed.e->rrule || !*ed.e->rrule) ed.rep.custom = false;
    ed.rep_own = ed.rep;
    ed.own_rule = ed.rep.freq && (ed.rep.every > 1 || ed.rep.end || (ed.rep.freq == 2 && ed.rep.days != 1u << day_weekday(ed.s.first)));
    cal_set_text(&ed.every, ed.rep.every > 1 ? (char[8]){(char)('0' + ed.rep.every % 10)} : "1");
    if (ed.rep.every >= 10) { char t[12]; snprintf(t, sizeof t, "%d", ed.rep.every); cal_set_text(&ed.every, t); }
    char t[64];
    snprintf(t, sizeof t, "%d", ed.rep.count);
    cal_set_text(&ed.times, t);
    day_text(t, sizeof t, ed.rep.until, false);
    cal_set_text(&ed.until, t);
    show_times();
    free(ed.before);
    ed.before = state_text(false);
    free(ed.told);
    ed.told = state_text(true);
    ed.others = ed.e->id ? event_others(ed.e) : 0;
    ed.uninvited = ed.others && !organised(ed.e);
    free(ed.first);
    ed.first = form_text();
}
char *event_form_of(const CalEvent *e) {
    fill(e, e->start, e->end);
    event_editor_typed();
    char *text = form_whole();
    event_form_shut();
    return text;
}
void event_editor_open(const CalEvent *e, i64 start, i64 end) {
    if (!e && !cal_default()) { if (app.ui) ui_toast(app.ui, cal_nowhere(), NULL, NULL, NULL); return; }
    fill(e, start, end);
    ed.open = true;
    ed.started = ed.shut = ed.waiting = ed.back = false;
    ed.picking = 0;
    if (app.ui) ui_repaint(app.ui);
}
// The event has changed while the form is open, here or on another device: what was written stays, the rest follows
static bool lay_over(const Json *now, const Json *was, i64 occurrence) {
    const CalEvent *e = event_get(ed.e ? ed.e->id : 0);
    if (!e || !cal_can_edit(e) || (occurrence && !day_is_there(e, occurrence))) return false;
    CalEvent *n = event_copy(e);
    i64 start = occurrence ? occurrence : e->start;
    event_editor_open(n, start, start + (e->end - e->start));
    event_free(n);
    form_lay(now, was);
    return true;
}
static void follow(void) {
    const CalEvent *e = event_get(ed.e->id);
    if (!ed.e->id || (e && ed.raw && same_raw(e, ed.raw))) return;
    char *text = form_text();
    Arena a = {0};
    const Json *now = json_parse(&a, text, strlen(text)), *was = ed.first ? json_parse(&a, ed.first, strlen(ed.first)) : NULL;
    const Asks how = asks();
    const bool mine = event_editor_unsaved(), foreign = event_foreign(ed.raw ? ed.raw : ed.e), started = ed.started, back = ed.back, shut = ed.shut;
    if (lay_over(now, was, ed.occurrence)) {
        ed.started = started, ed.back = back, ed.shut = shut;
        if (mine && event_editor_unsaved()) ui_toast(app.ui, tr("This event was changed meanwhile. What you wrote stays."), NULL, NULL, NULL);
    } else if (mine) {
        as_new(foreign);
        set_before("");
        ui_toast(app.ui, tr("This event is no longer there. Create it again to keep what you wrote."), NULL, NULL, NULL);
    } else {
        ui_toast(app.ui, tr("This event is no longer there."), NULL, NULL, NULL);
        form_closed(FORM_EVENT, false);
        event_free(ed.e), ed.e = NULL;
        ed.open = ed.shut = false;
    }
    if (ed.e && asks() != how) ed.turned = now_s();
    free(text);
    arena_free(&a);
}
static bool is_there(void) { // for a form without a uid that can be looked for: one that is the same in everything was saved a moment before the end. Rather a form too many than one that is lost
    if (!ok_times() || ed.guest.n) return false;
    CalEvent *e = event_copy(ed.e);
    collect(e);
    static Occurrence o[256];
    const int n = cal_range(e->start, e->start + 1, o, COUNT(o));
    bool there = false;
    for (int i = 0; i < n && !there; i++) there = event_get(o[i].event) && same_raw(event_get(o[i].event), e);
    event_free(e);
    return there;
}
bool event_form_open(void) { return ed.open || ed.waiting || cal_quick_is_open(); }
FormBack event_form_back(const Json *o, bool late, const char **back) {
    const Json *now = json_get(o, "now"), *at = json_get(o, "calendar") ? json_get(o, "calendar") : json_get(now, "calendar");
    if (!now) return FORM_NOTHING;
    const Account *a = place_account(at);
    if (a && !a->loaded) return FORM_LATER;
    const bool settled = !a || late || (a->state == ACC_OK && a->sync >= 1), fresh = json_bool(o, "new", true);
    const i64 day = json_int(o, "day", 0);
    const CalEvent *e = event_get(a ? event_find(a->id, json_str(o, "uid"), day) : 0);
    if (fresh && e) return FORM_NOTHING; // it was saved
    if (!fresh && !e && !settled) return FORM_LATER;
    if (fresh && !place_calendar(at) && !settled) return FORM_LATER;
    if (!cal_default()) return FORM_LATER; // no calendar at all: it waits for one, on the disk
    const char *say = tr("The event you were writing is back. It is not saved yet.");
    if (e) {
        ed.e = event_copy(e); // lay_over asks for its number
        if (lay_over(now, json_get(o, "was"), e->recurrence == day ? 0 : day)) {
            if (!event_editor_unsaved()) { event_form_shut(); return FORM_NOTHING; }
            Arena arena = {0};
            const Json *first = json_parse(&arena, ed.first, strlen(ed.first));
            if (!same_json(first, json_get(o, "was"))) say = tr("The event you were changing is back, not saved yet. It was changed elsewhere meanwhile.");
            arena_free(&arena);
        } else e = NULL;
    }
    if (!e) {
        event_editor_open(NULL, 0, 0);
        form_lay(now, NULL);
        if (fresh && json_str(o, "uid") && *json_str(o, "uid")) free(ed.e->uid), ed.e->uid = xstrdup(json_str(o, "uid")); // by that it was looked for above
        else if (is_there()) { event_form_shut(); return FORM_NOTHING; }
        if (!fresh) as_new(json_bool(o, "foreign", false)), say = tr("The event you were changing is no longer there. What you wrote is back as a new one, not saved yet.");
        event_editor_typed();
        ed.uninvited = json_bool(o, "uninvited", false);
    }
    ed.back = true;
    *back = say;
    return FORM_OPENED;
}
static void add_guest(const char *name, const char *email) {
    if (!addr_valid(email)) return;
    for (int i = 0; i < ed.e->guests.n; i++) if (str_ieq(ed.e->guests.v[i].email, email)) return;
    Guest g = {.name = xstrdup(name ? name : ""), .email = xstrdup(email)};
    vec_push(&ed.e->guests, g);
}
static void commit_guest(void) {
    Addrs who = {0};
    if (ed.guest.n) addrs_parse(ed.guest.p, &who);
    bool any = false;
    for (int i = 0; i < who.n; i++) if (addr_valid(who.v[i].email)) add_guest(who.v[i].name, who.v[i].email), any = true;
    addrs_free(&who);
    if (any) cal_set_text(&ed.guest, "");
}
static void finish(bool save, bool invite) {
    if (save) {
        commit_guest();
        invite |= asks() == ASK_INVITE || asks() == ASK_TELL;
        CalEvent *e = ed.e;
        collect(e);
        ed.e = event_copy(e);
        From from[MAX_FROM];
        const int at = from_chosen(from, froms(from, MAX_FROM));
        if (invite) event_organise_as(e, at < 0 ? NULL : from[at].email);
        const Span s = span_of(e->start, e->end, e->all_day, NULL);
        if (!e->id) cal_go(s.first, cal.mode), beside_show(s);
        cal_save_event(e, ed.occurrence, invite);
        ed.waiting = cal_asking();
    }
    ed.open = false;
    if (!ed.waiting) form_closed(FORM_EVENT, save), event_free(ed.e), ed.e = NULL;
}
// Cancel at the question which ones are meant leads back here, with everything that was written
static void back_again(void) {
    if (!ed.waiting || cal_asking()) return;
    ed.waiting = false;
    if (!cal_answered()) { ed.open = true; return; }
    form_closed(FORM_EVENT, true);
    event_free(ed.e);
    ed.e = NULL;
}

// ── Pieces ──────────────────────────────────────────────────────
typedef struct { UI *ui; float x, w, y; } Form;
static bool notes_done; // Ctrl+Enter in the notes: the field has taken the key (791)
static Rect line(Form *f, Icon ic, float h) {
    if (ic) dl_icon(f->ui->d, ic, f->x, f->y + (ROW - 16) / 2, 16, f->ui->t->text3);
    Rect r = rect(f->x + ICON_COL, f->y, f->w - ICON_COL, h);
    f->y += h + GAP;
    return r;
}
static int text_row(Form *f, Icon ic, const char *name, Buf *b, float h) {
    Rect r = line(f, ic, h);
    Id id = ui_id(f->ui, "ed-%s", name);
    int got = ui_field(f->ui, id, r, b, (FieldOpt){.placeholder = tr(name), .multiline = h > ROW});
    ui_access(f->ui, id, r, "text", tr(name), b->p);
    if (h > ROW && got & FIELD_ENTER) notes_done = true;
    return got;
}

// A day and an hour to pick instead of typing them
static void picker(UI *ui) {
    Id id = ID("ed-pick");
    Rect body;
    if (!ed.picking) return;
    if (!ui_popup_is_open(ui, id)) { ed.picking = 0; return; }
    bool timed = !ed.s.all_day;
    if (!ui_popup_begin(ui, id, MINI_W + 24 + (timed ? 108 : 0), MINI_H + 24, &body)) return;
    bool start = ed.picking == 1;
    if (ed.pick_fresh) mini_month_focus(ui, ID("ed-month"), start ? ed.s.first : ed.s.last), ed.pick_fresh = false;
    Day d = start ? ed.s.first : ed.s.last, got = mini_month(ui, ID("ed-month"), body.x + 12, body.y + 12, &ed.pick_shows, d, ed.s.first, ed.s.last, false);
    int minute = start ? ed.s.from : ed.s.to;
    bool done = false;
    if (got != INT32_MIN) {
        if (start) set_start(got, minute);
        else set_end(got, minute);
        show_times();
        done = !timed;
    }
    if (timed) {
        Rect lr = rect(body.x + MINI_W + 24, body.y + 8, 100, body.h - 16);
        dl_rect(ui->d, rect(lr.x - 1, body.y + 12, 1, body.h - 24), ui->t->line, 0);
        Id sid = ID("ed-times%d", ed.picking);
        Scroll s = ui_scroll_begin(ui, sid, lr, 48 * 28);
        // An end is chosen by how long it makes the event
        for (int i = 0; i < 48; i++) {
            int m = start ? i * 30 : (ed.s.from + (i + 1) * 30) % DAY_MIN;
            Rect r = rect(lr.x + 4, lr.y - *s.offset + (float)i * 28, lr.w - 14, 27);
            if (r.y > lr.y + lr.h || r.y + r.h < lr.y) continue;
            Id rid = ID("ed-time%d", i);
            Hit h = ui_hit(ui, rid, r);
            char t[16];
            clock_text(t, sizeof t, m);
            bool on = m == minute % DAY_MIN;
            if (on || h.hover) dl_rect(ui->d, r, on ? ui->t->select : ui->t->hover, 6);
            if (ui_focus_visible(ui, rid)) ui_focus_ring(ui, r, 6);
            ui_text(ui, inset(r, 8, 0), T_BODY, ui->t->text, -1, t);
            ui_access(ui, rid, r, "button", t, NULL);
            if (!h.clicked) continue;
            if (start) set_start(ed.s.first, m);
            else {
                int end = ed.s.from + (i + 1) * 30;
                ed.s.last = ed.s.first + (end - 1) / DAY_MIN;
                ed.s.to = end - (ed.s.last - ed.s.first) * DAY_MIN;
            }
            show_times();
            done = true;
        }
        ui_scroll_end(ui, &s);
    }
    ui_popup_end(ui);
    if (done) ui_popup_close(ui, id), ed.picking = 0;
}
static void time_field(UI *ui, Rect r, bool start) {
    Buf *b = start ? &ed.start : &ed.end;
    const char *name = start ? "Starts" : "Ends";
    Id id = ID("ed-when%d", start);
    int got = ui_field(ui, id, r, b, (FieldOpt){.placeholder = tr(start ? "tomorrow 3pm" : "4pm, or 2 hours"), .select_all_on_focus = true});
    ui_access(ui, id, r, "text", tr(name), b->p);
    if (got & FIELD_CHANGED) { if (start) { read_start(); Buf keep = ed.start; ed.start = (Buf){0}; bool bad = ed.start_bad; show_times(); buf_free(&ed.start); ed.start = keep; ed.start_bad = bad; } else read_end(); }
    if (got & (FIELD_BLUR | FIELD_ENTER) && !(start ? ed.start_bad : ed.end_bad)) show_times();
    Rect pick = rect(r.x + r.w - 32, r.y + (r.h - 28) / 2, 28, 28);
    if (ui_icon_button(ui, ID("ed-pick%d", start), pick, IC_CALENDAR, tr(start ? "Choose when it starts" : "Choose when it ends"), BTN_SMALL)) {
        ed.picking = start ? 1 : 2, ed.pick_fresh = true;
        ed.pick_shows = start ? ed.s.first : ed.s.last;
        ui_popup_open(ui, ID("ed-pick"), r);
        float *off = ui_scroll_offset(ui, ID("ed-times%d", ed.picking));
        *off = start ? CLAMP((float)ed.s.from / 30 * 28 - 80, 0, 48 * 28 - MINI_H) : 0;
    }
}
static float words_width(UI *ui, const char *s) { return ceilf(text_width_l(ui->d, ui_type(ui, T_BODY_MED), s, (int)strlen(s))); }
static const char *zone_label(UI *ui) {
    const char *slash = strrchr(ed.zone, '/');
    char *label = arena_printf(&ui->frame, "%s", *ed.zone ? slash ? slash + 1 : ed.zone : tr("My time zone"));
    for (char *p = label; *p; p++) if (*p == '_') *p = ' ';
    return label;
}
static float zone_width(UI *ui) { return ui_button_width(ui, IC_GLOBE, zone_label(ui), BTN_QUIET | BTN_SMALL); }
static void zones(UI *ui, Rect r) {
    const char *label = zone_label(ui);
    r.w = MIN(r.w, zone_width(ui));
    if (ui_button(ui, ID("ed-zone"), r, IC_GLOBE, label, BTN_QUIET | BTN_SMALL)) ui_menu_open_rect(ui, ID("ed-zones"), r);
    if (!ui_menu_is_open(ui, ID("ed-zones"))) return;
    const char **z;
    int n = MIN(zone_list(&z), 700), k = 0;
    MenuItem *items = arena_alloc(&ui->frame, (size_t)(n + 1) * sizeof *items);
    items[k++] = (MenuItem){.label = tr("My time zone"), .id = 1, .checked = !*ed.zone};
    for (int i = 0; i < n; i++) items[k++] = (MenuItem){.label = z[i], .id = i + 2, .checked = str_eq(z[i], ed.zone)};
    int got = ui_menu(ui, ID("ed-zones"), items, k, true);
    if (got) snprintf(ed.zone, sizeof ed.zone, "%s", got == 1 ? "" : z[got - 2]);
}

// ── Repeating ───────────────────────────────────────────────────
static void small_number(UI *ui, Id id, Rect r, Buf *b, int *v, int max) {
    int got = ui_field(ui, id, r, b, (FieldOpt){.select_all_on_focus = true});
    int n = b->n ? atoi(b->p) : 0;
    if (got & FIELD_CHANGED && n > 0) *v = MIN(n, max);
    if (got & FIELD_BLUR) { char t[12]; snprintf(t, sizeof t, "%d", *v); cal_set_text(b, t); }
}
// A day of the week that is in or out: inked when it is in
static bool day_toggle(UI *ui, Id id, Rect r, const char *label, bool on) {
    const Theme *t = ui->t;
    Hit h = ui_hit(ui, id, r);
    dl_rect(ui->d, r, on ? mix(t->raised, t->text, h.hover ? .9f : 1) : mix(t->raised, t->text, h.hover ? .12f : .06f), 6);
    ui_text(ui, r, T_SMALL, on ? t->raised : t->text, 0, label);
    if (ui_focus_visible(ui, id)) ui_focus_ring(ui, r, 6);
    ui_access(ui, id, r, "checkbox", label, on ? "on" : "off");
    return h.clicked;
}
// A row of choices, or a menu where their words would be cut: a narrow window, large text
static bool one_of(UI *ui, Id id, Rect r, const char *const *items, int n, int *sel) {
    float w = 0;
    for (int i = 0; i < n; i++) w = MAX(w, words_width(ui, items[i]));
    return (w + 12) * (float)n + 4 <= r.w ? ui_segmented(ui, id, r, items, n, sel) : ui_select(ui, id, r, items, n, sel);
}
static void repeat_rows(Form *f) {
    UI *ui = f->ui;
    const Theme *t = ui->t;
    Day d = ed.s.first;
    enum { PRESETS = 6 };
    Repeat p[PRESETS] = {{.every = 1}, {.freq = 1, .every = 1}, {.freq = 2, .every = 1, .days = 1u << day_weekday(d)}, {.freq = 2, .every = 1, .days = 0x1f}, {.freq = 3, .every = 1}, {.freq = 4, .every = 1}};
    const char *names[PRESETS + 2];
    int sel = ed.own_rule ? PRESETS : 0, n = PRESETS;
    for (int i = 0; i < PRESETS; i++) {
        char text[160];
        repeat_text(&p[i], d, text, sizeof text);
        names[i] = i == 0 ? tr("Does not repeat") : arena_printf(&ui->frame, "%s", text);
        if (!ed.own_rule && !ed.rep.custom && ed.rep.freq == p[i].freq && (p[i].freq != 2 || ed.rep.days == p[i].days) && ed.rep.by == 0) sel = i;
    }
    if (!ed.own_rule && ed.rep.freq == 3 && ed.rep.by) ed.own_rule = true, sel = PRESETS;
    names[n++] = tr("Custom");
    if (ed.rep.custom) names[n++] = tr("Keep its own rule"), sel = n - 1;
    Rect r = line(f, IC_REPEAT, ROW);
    r.w = MIN(r.w, 320);
    int was = sel;
    if (ui_select(ui, ID("ed-repeat"), r, names, n, &sel) && sel != was) {
        if (sel < PRESETS) ed.rep.freq = p[sel].freq, ed.rep.days = p[sel].days, ed.rep.every = 1, ed.rep.by = 0, ed.rep.end = 0, ed.own_rule = false;
        else {
            ed.own_rule = true;
            if (!ed.rep.freq) ed.rep.freq = 2, ed.rep.days = 1u << day_weekday(d);
        }
        ed.rep.custom = false;
    }
    if (!ed.own_rule || ed.rep.custom) return;

    // Every [2] [weeks]
    r = line(f, IC_NONE, ROW);
    TextStyle st = ui_type(ui, T_BODY);
    const char *every = tr("Every|number");
    float w = text_width_l(ui->d, st, every, (int)strlen(every)) + 10;
    ui_text(ui, rect(r.x, r.y, w, r.h), T_BODY, t->text2, -1, every);
    small_number(ui, ID("ed-every"), rect(r.x + w, r.y, 52, ROW), &ed.every, &ed.rep.every, 999);
    static const char *const one[] = {"day", "week", "month", "year"}, *const many[] = {"days", "weeks", "months", "years"};
    const char *u[4];
    for (int i = 0; i < 4; i++) u[i] = tr(ed.rep.every == 1 ? one[i] : many[i]);
    int unit = CLAMP(ed.rep.freq, 1, 4) - 1;
    if (one_of(ui, ID("ed-unit"), rect(r.x + w + 62, r.y + 2, MIN(r.w - w - 62, 288), 32), u, 4, &unit)) {
        ed.rep.freq = unit + 1;
        if (unit == 1 && !ed.rep.days) ed.rep.days = 1u << day_weekday(d);
    }
    if (ed.rep.freq == 2) {
        float need = 0;
        for (int i = 0; i < 7; i++) need = MAX(need, ceilf(text_width_l(ui->d, ui_type(ui, T_SMALL), weekday_short(i), -1)) + 10);
        const int in_row = need * 7 + 24 <= f->w - ICON_COL ? 7 : 4; // two rows where the names would be cut: a narrow window, large text
        r = line(f, IC_NONE, in_row < 7 ? 68 : 32);
        float bw = MIN(MAX(44, need), (r.w - 4 * (float)(in_row - 1)) / (float)in_row);
        for (int i = 0; i < 7; i++) {
            int wd = cfg.week_monday ? i : (i + 6) % 7;
            bool on = ed.rep.days & 1u << wd;
            Rect b = rect(r.x + (float)(i % in_row) * (bw + 4), r.y + (float)(i / in_row) * 36, bw, 32);
            if (day_toggle(ui, ID("ed-wd%d", wd), b, weekday_short(wd), on)) {
                u32 days = ed.rep.days ^ 1u << wd;
                if (days) ed.rep.days = days; // at least one stays
            }
        }
    }
    if (ed.rep.freq == 3) {
        static const char *const nth[] = {"", "first", "second", "third", "fourth", "fifth"};
        int dom, m, m2;
        day_split(d, NULL, &m, &dom);
        day_split(d + 7, NULL, &m2, NULL);
        const char *choice[3] = {arena_printf(&ui->frame, tr("On day %d"), dom), arena_printf(&ui->frame, tr("On the %s %s"), tr(nth[(dom - 1) / 7 + 1]), weekday_name(day_weekday(d))),
                                 arena_printf(&ui->frame, tr("On the last %s"), weekday_name(day_weekday(d)))};
        for (int i = 0; i < 2 + (m != m2); i++) {
            r = line(f, IC_NONE, 28);
            f->y -= GAP - 2;
            if (ui_radio(ui, ID("ed-by%d", i), r, ed.rep.by == i, choice[i])) ed.rep.by = i;
        }
        f->y += GAP - 2;
    }
    r = line(f, IC_NONE, ROW);
    const char *ends[3] = {tr("No end"), tr("Until"), tr("Times")};
    float ew = MIN(216, r.w * .55f);
    one_of(ui, ID("ed-ends"), rect(r.x, r.y + 2, ew, 32), ends, 3, &ed.rep.end);
    Rect er = rect(r.x + ew + 10, r.y, MIN(140, r.w - ew - 10), ROW);
    if (ed.rep.end == 1) {
        Id id = ID("ed-until");
        int got = ui_field(ui, id, er, &ed.until, (FieldOpt){.placeholder = tr("3 June"), .select_all_on_focus = true});
        Said said;
        if (got & FIELD_CHANGED && words_when(ed.until.p ? ed.until.p : "", time(NULL), NULL, &said) && said.has_date) ed.rep.until = MAX(said.date, d);
        if (got & FIELD_BLUR) { char s[64]; day_text(s, sizeof s, ed.rep.until, false); cal_set_text(&ed.until, s); }
        ui_access(ui, id, er, "text", tr("Until"), ed.until.p);
    } else if (ed.rep.end == 2) small_number(ui, ID("ed-times"), rect(er.x, er.y, 64, ROW), &ed.times, &ed.rep.count, 9999);
    char text[256];
    repeat_text(&ed.rep, d, text, sizeof text);
    r = line(f, IC_NONE, 20);
    ui_text(ui, r, T_SMALL, t->text2, -1, text);
    ui_access(ui, ID("ed-rule-text"), r, "status", text, NULL);
}

// ── Guests, and when they have time ─────────────────────────────
typedef enum { KNOWN, ASKED, UNKNOWN } Knowing;
// The hours are taken by the very event that is being edited: the guest was asked to it before
static bool this_event(const char *email, i64 from, i64 to) {
    const CalEvent *old = event_get(ed.e->id);
    if (!old) return false;
    i64 start = ed.occurrence ? ed.occurrence : old->start;
    if (from != start || to != start + old->end - old->start) return false;
    for (int i = 0; i < old->guests.n; i++) if (str_ieq(old->guests.v[i].email, email)) return true;
    return false;
}
// What is known about somebody, email NULL: about me. The server's word, or else the events we share
static int busy_spans(const char *email, Day d, Span **spans, Knowing *how) { // all of them: the one that is left out would be the clash
    const Busy *v = NULL;
    const Calendar *c = cal_get(ed.e->calendar);
    int n = email ? guest_busy(c ? c->account : 0, email, day_at(d, 0, zone_arg()), day_at(d + 1, 0, zone_arg()), &v) : GUEST_UNKNOWN, k = 0;
    *how = n >= 0 || !email ? KNOWN : n == GUEST_ASKED ? ASKED : UNKNOWN;
    Span *out = *spans = arena_alloc(&app.ui->frame, (size_t)(MAX(n, 0) + 1) * sizeof *out);
    for (int i = 0; i < n; i++) {
        if (this_event(email, v[i].from, v[i].to)) continue;
        Span s = span_of(v[i].from, v[i].to, false, zone_arg());
        if (s.first <= d && s.last >= d) out[k++] = (Span){d, d, s.first < d ? 0 : s.from, s.last > d ? DAY_MIN : s.to, false};
    }
    if (n >= 0) return k;
    Item *it;
    int m = items_between(d - 1, d + 1, &it);
    out = *spans = arena_alloc(&app.ui->frame, (size_t)(m + 1) * sizeof *out);
    for (int i = 0; i < m; i++) {
        const CalEvent *e = it[i].e;
        if (e->all_day || !e->busy || e->id == ed.e->id || (!email && event_look(&it[i]) == LOOK_DECLINED)) continue;
        bool with = !email;
        for (int g = 0; g < e->guests.n; g++) with |= email && str_ieq(e->guests.v[g].email, email) && e->guests.v[g].status != 2;
        Span s = span_of(it[i].start, it[i].end, false, zone_arg());
        if (with && s.first <= d && s.last >= d) out[k++] = (Span){d, d, s.first < d ? 0 : s.from, s.last > d ? DAY_MIN : s.to, false};
    }
    return k;
}
static bool overlaps(const Span *s, int n, int from, int to) {
    for (int i = 0; i < n; i++) if (s[i].from < to && s[i].to > from) return true;
    return false;
}
static void free_busy(Form *f) {
    UI *ui = f->ui;
    const Theme *t = ui->t;
    const Guest *asked[8] = {0}; // the first row is mine
    int rows = 1, len = minutes_long();
    for (int i = 0; i < ed.e->guests.n && rows < 8; i++) if (!email_is_mine(ed.e->guests.v[i].email)) asked[rows++] = &ed.e->guests.v[i];
    if (rows < 2 || ed.s.all_day || len <= 0 || ed.s.last > ed.s.first) return;
    int lo = MIN(8 * 60, ed.s.from / 60 * 60), hi = MAX(20 * 60, (ed.s.to + 59) / 60 * 60);
    float nw = 116, h = 20 + (float)rows * 26;
    Rect r = line(f, IC_NONE, h + 34), bars = rect(r.x + nw, r.y + 20, r.w - nw, (float)rows * 26);
    float per = bars.w / (float)(hi - lo);
    Span *busy[8];
    int n[8], heard = 0, asked_for = 0; // guests of whom something is known, or soon will be
    for (int m = lo; m <= hi; m += 120) {
        char c[16];
        clock_brief(c, sizeof c, m);
        float x = bars.x + (float)(m - lo) * per;
        if (m + 60 <= hi) ui_text(ui, rect(x, r.y, 60, 16), T_TINY, t->text3, -1, c);
        dl_rect(ui->d, rect(x, bars.y, 1, bars.h), t->line, 0);
    }
    Id id = ID("ed-free");
    Hit hit = ui_hit(ui, id, bars);
    ui_focusable(ui, id, bars);
    if (ui_has_focus(ui, id)) {
        ui_access_quiet(ui, ID("ed-understood")); // the new time is read out from the bars already
        // To the next quarter of an hour, or the one before: 10:07 becomes 10:15 or 10:00, as a click would have it
        const int to = ui_key(ui, KEY_LEFT, 0) ? (ed.s.from + 14) / 15 * 15 - 15 : ui_key(ui, KEY_RIGHT, 0) ? ed.s.from / 15 * 15 + 15 : -1;
        if (to >= 0) set_start(ed.s.first, MIN(to, MAX(0, DAY_MIN - len))), show_times();
    }
    for (int i = 0; i < rows; i++) {
        const Guest *g = asked[i];
        Knowing how;
        float y = bars.y + (float)i * 26;
        n[i] = busy_spans(g ? g->email : NULL, ed.s.first, &busy[i], &how);
        heard += g && (how == KNOWN || n[i]);
        asked_for += how == ASKED;
        if (g) {
            Addr who = {g->name, g->email};
            stamp_view(rect(r.x, y + 3, 16, 19), &who, 0, 0);
        } else dl_icon(ui->d, IC_PERSON, r.x, y + 5, 16, t->text3);
        ui_text(ui, rect(r.x + 24, y, nw - 32, 26), T_SMALL, t->text2, -1, g ? person_name(g->email, g->name) : tr("You"));
        for (int k = 0; k < n[i]; k++) {
            int a = CLAMP(busy[i][k].from, lo, hi), b = CLAMP(busy[i][k].to, lo, hi);
            if (b > a) dl_rect(ui->d, rect(bars.x + (float)(a - lo) * per, y + 5, (float)(b - a) * per - 1, 16), with_alpha(t->text, .16f), 4);
        }
        if (g && how == UNKNOWN && !n[i]) { // beside the time that is meant, not under it
            const float from = bars.x + (float)(ed.s.from - lo) * per, w = text_width_l(ui->d, ui_type(ui, T_TINY), tr("Not known"), -1) + 16;
            ui_text(ui, rect(from < bars.x + w ? MAX(bars.x, from + MAX(4, (float)len * per)) + 8 : bars.x + 8, y, w, 26), T_TINY, t->text3, -1, tr("Not known"));
        }
        if (g) ui_access(ui, ID("ed-busy%d", i), rect(r.x, y, r.w, 26), "status", person_name(g->email, g->name), how == ASKED ? "" : how == UNKNOWN && !n[i] ? tr("Not known") : tr(overlaps(busy[i], n[i], ed.s.from, ed.s.to) ? "Busy" : "Free"));
    }
    Rect mine = rect(bars.x + (float)(ed.s.from - lo) * per, bars.y + 1, MAX(4, (float)len * per), bars.h - 2);
    bool clash = false;
    for (int i = 0; i < rows; i++) clash |= overlaps(busy[i], n[i], ed.s.from, ed.s.to);
    dl_rect(ui->d, mine, with_alpha(clash ? t->warn : t->accent, .14f), 5);
    if (clash) dl_border(ui->d, mine, t->warn, 5, 1.5f);
    else ui_frame(ui, mine, 5, 1.5f);
    if (ui_focus_visible(ui, id)) ui_focus_ring(ui, bars, 6);
    char from[16];
    clock_text(from, sizeof from, ed.s.from);
    ui_access(ui, id, bars, "slider", tr("When everyone is free"), from);
    if (hit.hover) ui_cursor(ui, CUR_POINTER);
    if (hit.held || (hit.clicked && !hit.keyed)) {
        // Point at a gap: it goes there
        int m = lo + snap((int)((ui->mx - bars.x) / per) - len / 2, 15);
        set_start(ed.s.first, CLAMP(m, 0, MAX(0, DAY_MIN - len)));
        show_times();
        ui_track(ui);
    }
    int next = -1;
    for (int m = snap(ed.s.from + 14, 15); m + len <= 19 * 60 && next < 0 && clash; m += 15) {
        bool ok = true;
        for (int i = 0; i < rows; i++) ok &= !overlaps(busy[i], n[i], m, m + len);
        if (ok) next = m;
    }
    Rect foot = rect(r.x, bars.y + bars.h + 6, r.w, 28);
    if (!clash || next < 0) {
        const char *say = clash ? tr("Someone is busy then, and no later time that day suits everyone.") : asked_for ? "" : heard ? tr("Everyone is free, as far as Fosta can see.") : tr("Their calendars cannot be seen from here.");
        ui_text(ui, foot, T_SMALL, t->text2, -1, say);
        ui_access(ui, ID("ed-free-says"), foot, "status", say, NULL);
    }
    else {
        char c[16];
        clock_text(c, sizeof c, next);
        const char *label = arena_printf(&ui->frame, tr("Someone is busy. Move to %s"), c);
        if (ui_button(ui, ID("ed-next-free"), rect(foot.x - 8, foot.y, MIN(foot.w, ui_button_width(ui, IC_CLOCK, label, BTN_QUIET | BTN_SMALL)), 28), IC_CLOCK, label, BTN_QUIET | BTN_SMALL)) set_start(ed.s.first, next), show_times();
    }
}
// Who may be meant, below the field r; row is the one Enter takes. Returns the one clicked, or -1
int cal_people_list(UI *ui, Id list, Rect r, const Addr *found, int n, int row) {
    const Theme *t = ui->t;
    int take = -1;
    Rect body;
    if (!n || !ui_popup_begin(ui, list, r.w, (float)n * 40 + 8, &body)) return -1;
    for (int i = 0; i < n; i++) {
        Rect line = rect(body.x + 4, body.y + 4 + (float)i * 40, body.w - 8, 40);
        Id id = ID("found%d", i);
        Hit h = ui_hit(ui, id, line);
        if (h.hover || i == row) dl_rect(ui->d, line, i == row ? t->select : t->hover, 6);
        stamp_view(rect(line.x + 8, line.y + 6, 23, 28), &found[i], 0, 0);
        bool named = found[i].name && *found[i].name;
        ui_text(ui, rect(line.x + 42, line.y + 3, line.w - 50, 18), T_BODY, t->text, -1, named ? found[i].name : found[i].email);
        ui_text(ui, rect(line.x + 42, line.y + 20, line.w - 50, 16), T_SMALL, t->text2, -1, named ? found[i].email : "");
        ui_access(ui, id, line, "option", named ? found[i].name : found[i].email, found[i].email);
        if (h.clicked) take = i;
    }
    ui_popup_end(ui);
    return take;
}
static void guests_rows(Form *f) {
    UI *ui = f->ui;
    const Theme *t = ui->t;
    Rect r = line(f, IC_PEOPLE, ROW);
    Id id = ID("ed-guest"), list = ID("ed-guest-list");
    // Keys of the list, before the field takes them
    Addr found[6];
    int n = ed.guest.n ? contact_complete(ed.guest.p, found, 6) : 0;
    bool open = n > 0 && ui_has_focus(ui, id);
    int take = -1;
    if (open) {
        if (ui_key(ui, KEY_DOWN, 0)) ed.guest_row++;
        if (ui_key(ui, KEY_UP, 0)) ed.guest_row--;
        ed.guest_row = CLAMP(ed.guest_row, 0, n - 1);
        if (!strchr(ed.guest.p, '@') || !addr_valid(ed.guest.p)) {
            if (ui_key(ui, KEY_ENTER, 0) || ui_key(ui, KEY_TAB, 0)) take = ed.guest_row;
        }
    }
    int got = ui_field(ui, id, r, &ed.guest, (FieldOpt){.placeholder = text_width_l(ui->d, ui_type(ui, T_BODY), tr("Add guests by name or address"), -1) + 24 > r.w ? tr("Add guests") : tr("Add guests by name or address")});
    ui_access(ui, id, r, "text", tr("Guests"), ed.guest.p);
    if (got & FIELD_CHANGED) {
        ed.guest_row = 0;
        if (ed.guest.n && strchr(",;", ed.guest.p[ed.guest.n - 1])) commit_guest();
        if (ed.guest.n && !ui_popup_is_open(ui, list)) ui_popup_open(ui, list, r);
    }
    if (got & (FIELD_ENTER | FIELD_BLUR) && take < 0 && ed.guest.n && !(open && got & FIELD_BLUR)) commit_guest();
    int clicked = cal_people_list(ui, list, r, found, n, ed.guest_row);
    if (clicked >= 0) take = clicked;
    if (take >= 0) {
        add_guest(found[take].name, found[take].email);
        cal_set_text(&ed.guest, "");
        ui_popup_close(ui, list);
        ui_focus(ui, id);
    }
    if (!ed.guest.n && ui_popup_is_open(ui, list)) ui_popup_close(ui, list);
    // Those who are asked
    int gone = -1;
    for (int i = 0; i < ed.e->guests.n; i++) {
        Guest *g = &ed.e->guests.v[i];
        Rect row = line(f, IC_NONE, 30);
        f->y -= GAP - 2;
        Addr who = {g->name, g->email};
        stamp_view(rect(row.x, row.y + 2, 21, 25), &who, 0, 0);
        const char *name = email_is_mine(g->email) ? tr("You") : person_name(g->email, g->name);
        TextStyle st = ui_type(ui, T_BODY);
        float w = MIN(text_width_l(ui->d, st, name, (int)strlen(name)), row.w * .5f);
        ui_text(ui, rect(row.x + 32, row.y, w + 2, row.h), T_BODY, t->text, -1, name);
        if (!str_ieq(name, g->email)) ui_text(ui, rect(row.x + 32 + w + 10, row.y, row.w - w - 32 - 10 - 170, row.h), T_SMALL, t->text2, -1, g->email);
        ui_access(ui, ID("ed-asked%d", i), rect(row.x + 32, row.y, row.w - 32 - 170, row.h), "label", str_ieq(name, g->email) ? name : arena_printf(&ui->frame, "%s, %s", name, g->email), g->organizer ? tr("Organiser") : NULL);
        if (g->organizer) ui_text(ui, rect(row.x + row.w - 104, row.y, 104, row.h), T_SMALL, t->text2, -1, tr("Organiser"));
        else {
            int optional = g->optional;
            Rect cb = rect(row.x + row.w - 128, row.y, 92, row.h);
            if (ui_checkbox(ui, ID("ed-opt%d", i), cb, &optional, tr("Optional"))) g->optional = optional == 1;
            if (ui_icon_button(ui, ID("ed-out%d", i), rect(row.x + row.w - 30, row.y + 1, 28, 28), IC_CLOSE, tr("Remove this guest"), BTN_SMALL)) gone = i;
        }
    }
    if (gone >= 0) {
        free(ed.e->guests.v[gone].name);
        free(ed.e->guests.v[gone].email);
        vec_del(&ed.e->guests, gone);
    }
    if (ed.e->guests.n) f->y += GAP - 2;
    const Asks how = event_others(ed.e) || ed.guest.n ? asks() : ASK_NOBODY;
    From from[MAX_FROM];
    const int many = how == ASK_INVITE || how == ASK_UNINVITED ? froms(from, MAX_FROM) : 0;
    if (many > 1) {
        const char *name = tr("Invitations from"), *names[MAX_FROM];
        int at = MAX(from_chosen(from, many), 0);
        for (int i = 0; i < many; i++) names[i] = from[i].email;
        Rect fr = line(f, IC_NONE, ROW);
        const float nw = text_width_l(ui->d, ui_type(ui, T_BODY), name, -1) + 12;
        const bool under = nw + 200 > fr.w; // large text
        ui_text(ui, rect(fr.x, fr.y, fr.w, fr.h), T_BODY, t->text2, -1, name);
        if (under) fr = line(f, IC_NONE, ROW); else cut_left(&fr, nw);
        const int was = at;
        ui_select(ui, ID("ed-from"), rect(fr.x, fr.y, MIN(fr.w, 320), ROW), names, many, &at);
        ui_access(ui, ID("ed-from"), rect(fr.x, fr.y, MIN(fr.w, 320), ROW), "combobox", name, names[at]);
        if (at != was) snprintf(ed.from, sizeof ed.from, "%s", from[at].email), ed.e->calendar = from[at].calendar;
    }
    const char *why = how == ASK_UNINVITED ? tr("These guests have not been invited yet.") : how == ASK_LATER ? tr("The event goes to another account first. When it is there, you can invite the guests.") : how != ASK_CANNOT ? NULL
                    : from_other() ? arena_printf(&ui->frame, tr("The guests were invited from %s. They are not told what changes here."), from_other())
                    : ed_over() ? tr("It is over, so the guests are not told.") : tr("Guests are not told of events in a calendar that somebody shares with you.");
    if (why) {
        TextStyle st = ui_type(ui, T_SMALL);
        Rect wr = line(f, IC_NONE, 0);
        dl_icon(ui->d, IC_INFO, f->x, wr.y + (ui_line(ui, 18) - 16) / 2, 16, t->text3);
        wr.h = dl_paragraph(ui->d, st, wr, ui_line(ui, 18), 4, t->text2, why, -1);
        ui_access(ui, ID("ed-asks"), wr, "status", why, NULL);
        f->y += wr.h;
        if (how == ASK_UNINVITED) {
            const char *label = tr("Send invitations");
            Rect br = line(f, IC_NONE, 32);
            if (ui_button(ui, ID("ed-invite"), rect(br.x, br.y, ui_button_width(ui, IC_SEND, label, BTN_PLAIN), 32), IC_SEND, label, BTN_PLAIN)) ed.invite = true;
        }
    }
    free_busy(f);
}

// ── Reminders ───────────────────────────────────────────────────
static void alarm_label(char *out, int n, int m) {
    char len[48];
    if (m <= 0) { snprintf(out, (size_t)n, "%s", tr("When it begins")); return; }
    length_text(len, sizeof len, m);
    snprintf(out, (size_t)n, tr("%s before"), len);
}
static void reminder_rows(Form *f) {
    UI *ui = f->ui;
    static const int choices[] = {0, 5, 10, 15, 30, 60, 120, 1440, 2880, 10080};
    Rect r = line(f, IC_BELL, ROW);
    float x = r.x;
    int gone = -1;
    for (int i = 0; i < ed.e->alarms.n; i++) {
        char t[64];
        alarm_label(t, sizeof t, ed.e->alarms.v[i]);
        TextStyle st = ui_type(ui, T_SMALL);
        float w = text_width_l(ui->d, st, t, (int)strlen(t)) + 48;
        if (x > r.x && x + w > r.x + r.w - 110) { r = line(f, IC_NONE, ROW); x = r.x; }
        bool close = false;
        Hit h;
        x += ui_chip(ui, ID("ed-alarm%d", i), x, r.y + 5, IC_NONE, t, 0, true, &h, &close) + 6;
        if (close) gone = i;
    }
    if (gone >= 0) vec_del(&ed.e->alarms, gone);
    const char *label = tr(ed.e->alarms.n ? "Add another" : "Add a reminder");
    float bw = ui_button_width(ui, IC_PLUS, label, BTN_QUIET | BTN_SMALL);
    if (x > r.x && x + bw > r.x + r.w) r = line(f, IC_NONE, ROW), x = r.x - 8;
    Rect b = rect(x, r.y + 3, bw, 30);
    if (ui_button(ui, ID("ed-alarm-add"), b, IC_PLUS, label, BTN_QUIET | BTN_SMALL)) ui_menu_open_rect(ui, ID("ed-alarm-menu"), b);
    MenuItem items[COUNT(choices)];
    int n = 0;
    for (int i = 0; i < COUNT(choices); i++) {
        char t[64];
        bool have = false;
        for (int k = 0; k < ed.e->alarms.n; k++) have |= ed.e->alarms.v[k] == choices[i];
        alarm_label(t, sizeof t, choices[i]);
        if (!have) items[n++] = (MenuItem){.label = arena_printf(&ui->frame, "%s", t), .id = i + 1};
    }
    int got = ui_menu(ui, ID("ed-alarm-menu"), items, n, false);
    if (got) vec_push(&ed.e->alarms, choices[got - 1]);
}

// ── The dialog ──────────────────────────────────────────────────
static void remark(Form *f, Id id, const char *text) { // in full, below the line that it is about
    UI *ui = app.ui;
    const TextStyle st = ui_type(ui, T_SMALL);
    Rect r = line(f, IC_NONE, 20);
    r.h = MAX(20, dl_paragraph(NULL, st, r, ui_line(ui, 18), 3, 0, text, -1));
    dl_paragraph(ui->d, st, r, ui_line(ui, 18), 3, ui->t->text2, text, -1);
    ui_access(ui, id, r, "status", text, NULL);
    f->y += r.h - 20;
}
static bool comes_twice(Day d, int minute) {
    if (ed.s.all_day) return false;
    const Span one = {.first = d, .last = d, .from = minute, .to = minute};
    i64 t, end;
    span_times(one, false, zone_arg(), &t, &end);
    int a[6], b[6];
    zone_from_utc(zone_arg(), t, a);
    for (int by = 1800; by <= 7200; by += 1800) { zone_from_utc(zone_arg(), t + by, b); if (!memcmp(a, b, sizeof a)) return true; }
    return false;
}
static float fields(UI *ui, float x, float y, float w) {
    const Theme *t = ui->t;
    Form f = {ui, x, w, y};

    // When: two fields that understand words
    Rect r = line(&f, IC_CLOCK, ROW);
    bool narrow = r.w < 420;
    float fw = narrow ? r.w : (r.w - 34) * .54f;
    time_field(ui, rect(r.x, r.y, fw, ROW), true);
    if (narrow) r = line(&f, IC_NONE, ROW), time_field(ui, r, false);
    else {
        ui_text(ui, rect(r.x + fw, r.y, 34, ROW), T_BODY, t->text2, 0, tr("to"));
        time_field(ui, rect(r.x + fw + 34, r.y, r.w - fw - 34, ROW), false);
    }
    r = line(&f, IC_NONE, 20);
    if (ed.start_bad || ed.end_bad) {
        ui_textf(ui, r, T_SMALL, t->danger, -1, tr("“%s” is not a time. Write “tomorrow 3pm”, “24 Dec 14:00” or “friday”."), ed.start_bad ? ed.start.p : ed.end.p);
    } else {
        char when[160], len[48];
        span_text(when, sizeof when, ed.s);
        if (ed.s.all_day) length_text(len, sizeof len, (i64)(ed.s.last - ed.s.first + 1) * DAY_MIN);
        else length_text(len, sizeof len, minutes_long());
        const char *text = arena_printf(&ui->frame, "%s (%s)", when, len);
        TextStyle st = ui_type(ui, T_SMALL);
        r.h = dl_paragraph(NULL, st, r, ui_line(ui, 18), 3, 0, text, -1);
        if (r.h > 20) f.y += r.h - 20, dl_paragraph(ui->d, st, r, ui_line(ui, 18), 3, t->text2, text, -1); // it is there to be checked: in full
        else r.h = 20, ui_text(ui, r, T_SMALL, t->text2, -1, text);
        ui_access(ui, ID("ed-understood"), r, "status", text, NULL);
        if (comes_twice(ed.s.first, ed.s.from) || comes_twice(ed.s.last, ed.s.to)) { // the server is told what the clock shows, and that cannot say which of the two it is (804)
            remark(&f, ID("ed-twice"), tr("The clocks go back that night, so this time comes twice. The first one is meant."));
        }
    }
    f.y -= 4;
    r = line(&f, IC_NONE, 28);
    int all = ed.s.all_day;
    float aw = MAX(100, words_width(ui, tr("All day")) + 28);
    if (ui_checkbox(ui, ID("ed-all"), rect(r.x, r.y, aw, 28), &all, tr("All day"))) {
        ed.s.all_day = all == 1;
        if (ed.s.all_day) ed.s.from = 0, ed.s.to = DAY_MIN;
        else {
            Said none = {0};
            Span s = said_span(&none, NULL);
            ed.s.from = s.from;
            ed.s.to = MIN(s.from + 60, DAY_MIN);
            ed.s.last = ed.s.first;
        }
        show_times();
    }
    if (!ed.s.all_day) {
        bool beside = aw + 8 + zone_width(ui) <= r.w;
        if (!beside) r = line(&f, IC_NONE, 28);
        zones(ui, rect(r.x + (beside ? aw + 8 : -8), r.y, r.w - (beside ? aw + 8 : -8), 28));
    }
    f.y += 4;
    repeat_rows(&f);
    text_row(&f, IC_LOCATION, "Place", &ed.place, ROW);
    guests_rows(&f);
    text_row(&f, IC_LINK, "Link to a call or a page", &ed.url, ROW);
    text_row(&f, IC_FILE_TEXT, "Notes", &ed.notes, 92);
    reminder_rows(&f);

    // Where it is written, and whether that time is taken
    r = line(&f, IC_CALENDAR, ROW);
    const char *names[64];
    int ids[64], n = 0, sel = 0;
    for (int i = 0; i < cal_count() && n < 64; i++) {
        Calendar *c = cal_at(i);
        if (c->readonly && c->id != ed.e->calendar) continue;
        if (c->id == ed.e->calendar) sel = n;
        ids[n] = c->id;
        names[n++] = c->name;
    }
    float half = narrow ? r.w : (r.w - 12) / 2;
    if (n && ui_select(ui, ID("ed-cal"), rect(r.x, r.y, half, ROW), names, n, &sel)) ed.e->calendar = ids[sel];
    if (narrow) r = line(&f, IC_NONE, ROW), r.x -= half + 12;
    const char *busy[2] = {tr("Busy"), tr("Free")};
    int b = !ed.e->busy;
    Rect br = rect(r.x + half + 12, r.y + 2, MIN(half, MAX(180, 2 * ceilf(MAX(words_width(ui, busy[0]), words_width(ui, busy[1])) + 24))), 32);
    if (ui_segmented(ui, ID("ed-busy"), br, busy, 2, &b)) ed.e->busy = !b;
    ui_access(ui, ID("ed-busy"), br, "tablist", tr("Busy or free"), busy[b]);
    return f.y - y;
}
void view_event_editor(void) {
    UI *ui = app.ui;
    back_again();
    if (ed.open && ui) follow();
    if (ed.open || ed.waiting) form_look(FORM_EVENT);
    if (ui && app.view != VIEW_CALENDAR) cal_change_dialogs(); // a form that has come back stands over whatever is open; its question, too
    if (!ed.open || !ui) return;
    const Theme *t = ui->t;
    static float content = 560;
    float w = 600, foot_h = 64, head_h = 68, h = MIN(head_h + content + foot_h + 8, MIN(ui->h - 48, 760));
    Rect body;
    bool keep = true;
    int end = 0; // 1 save, 2 throw away
    const Asks how = asks();
    if (ui_modal_begin(ui, ID("event-editor"), &keep, w, h, &body)) {
        ui_access(ui, ID("event-editor"), body, "dialog", ed.e->id ? event_title(ed.e) : tr("New event"), NULL);
        const bool asleep = form_asleep(ui, FORM_EVENT, body);
        if (ui_key(ui, KEY_ESC, 0)) keep = false; // before the fields take it
        Rect head = cut_top(&body, head_h), foot = cut_bottom(&body, foot_h);
        Id title = ID("ed-title");
        if (!ed.started && !asleep) ui_focus(ui, title);
        ed.started = true;
        Rect tr_ = rect(head.x + 24, head.y + 18, head.w - 48, 40);
        int got = ui_field(ui, title, tr_, &ed.title, (FieldOpt){.placeholder = tr("What is planned?"), .borderless = true, .type = T_TITLE});
        ui_access(ui, title, tr_, "text", tr("Title"), ed.title.p);
        Scroll s = ui_scroll_begin(ui, ID("ed-scroll"), body, content);
        notes_done = false;
        float used = fields(ui, body.x + 24, body.y + 4 - *s.offset, body.w - 48) + 8;
        if (fabsf(used - content) > .5f) content = used, ui_repaint(ui);
        ui_scroll_end(ui, &s);
        dl_rect(ui->d, rect(foot.x + 1, foot.y, foot.w - 2, 1), t->line, 0);
        foot = rect(foot.x + 24, foot.y + 14, foot.w - 48, 36);
        const char *label = tr(how == ASK_INVITE ? "Send invitations" : how == ASK_TELL ? "Save and tell the guests" : ed.e->id ? "Save" : "Create");
        bool ok = !ed.start_bad && !ed.end_bad;
        if (ui_button(ui, ID("ed-save"), cut_left(&foot, ui_button_width(ui, IC_NONE, label, BTN_PRIMARY)), IC_NONE, label, BTN_PRIMARY | (ok ? 0 : BTN_DISABLED))) end = 1;
        cut_left(&foot, 8);
        if (ui_button(ui, ID("ed-cancel"), cut_left(&foot, ui_button_width(ui, IC_NONE, tr("Cancel"), BTN_PLAIN)), IC_NONE, tr("Cancel"), BTN_PLAIN)) end = 2;
        if (ed.e->id && ui_icon_button(ui, ID("ed-delete"), rect(foot.x + foot.w - 36, foot.y, 36, 36), IC_TRASH, tr("Delete"), 0)) end = 3;
        if (((got & FIELD_ENTER && !ed.back) || ui_key(ui, KEY_ENTER, MOD_CTRL) || notes_done) && ok) end = 1; // one that has come back by itself may have caught an Enter that was meant for something else
        picker(ui);
        if (asleep) end = 0, keep = true, ed.invite = false;
        if (now_s() - ed.turned < 1.5 && end == 1) end = 0; // it was pressed for what was there before
        ui_modal_end(ui);
    }
    if (!keep && !ed.shut) {
        char *now = state_text(false);
        if (str_eq(now, ed.before)) end = 2;
        else ed.shut = true, ui_repaint(ui);
        free(now);
    } else if (ed.shut) { // a frame later: a press beside the editor has closed it for this one, and the question has to lie above it
        int yes = ui_confirm_ex(ui, ID("ed-shut"), &ed.shut, tr("Leave without saving?"), tr("What you changed in this event will be lost."), tr("Leave"), tr("Keep editing"), true);
        if (yes == 1) end = 2;
    }
    if (end == 3) {
        ed.open = false;
        cal_delete_event(ed.e, ed.occurrence);
        ed.waiting = cal_asking();
        if (!ed.waiting) form_closed(FORM_EVENT, false), event_free(ed.e), ed.e = NULL;
    } else if (end || (ed.invite && ok_times())) finish(end != 2, ed.invite);
    ed.invite = false;
}
