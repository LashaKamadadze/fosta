// Calendars and events: series with their exceptions, invitations in letters,
// and what lies in a stretch of time.
#include "mail/model.h"
#include "mail/jmap_map.h"
#include "pim/ics_line.h"
#include "pim/pim.h"
#include <errno.h>
#include <pthread.h>
#include <time.h>

static Vec(Calendar *) cals;
static CalEvent **event; // by id
static int n_event, cap_event, cal_last;
static Dict by_uid, by_ejid;
static u64 cal_version = 1;

static void index_event(const CalEvent *e, bool on);
typedef struct { int email; char method[16]; CalEvent *event; bool asked, slow; int lost; } Invite; // lost: 1: could not be read, 2: there is nothing to be read, or too much
static Vec(Invite *) invites;
static void kev_free(void *p) { event_free(p); }
static void changed(void) { cal_version++; touch(CH_CALENDAR); }

// ── Calendars ───────────────────────────────────────────────────
int cal_count(void) { return cals.n; }
Calendar *cal_at(int i) { return i >= 0 && i < cals.n ? cals.v[i] : NULL; }
Calendar *cal_get(int id) { for (int i = 0; i < cals.n; i++) if (cals.v[i]->id == id) return cals.v[i]; return NULL; }
static void *kcal_get(int id) { return cal_get(id); }
static void *kcal_copy(const void *p) {
    const Calendar *c = p;
    Calendar *n = xmalloc(sizeof *n);
    *n = *c;
    n->jid = xstrdup(c->jid);
    n->name = xstrdup(c->name);
    return n;
}
static void kcal_free(void *p) { Calendar *c = p; free(c->jid); free(c->name); free(c); }
static Calendar *cal_place(Calendar *c) {
    int at = cals.n;
    while (at > 0 && cals.v[at - 1]->id > c->id) at--;
    vec_push(&cals, NULL);
    memmove(cals.v + at + 1, cals.v + at, (size_t)(cals.n - 1 - at) * sizeof *cals.v);
    cals.v[at] = c;
    cal_last = MAX(cal_last, c->id);
    return c;
}
static void kcal_put(int id, const void *from, const void *to) {
    (void)from;
    Calendar *c = cal_get(id);
    const Calendar *t = to;
    if (!t) {
        if (!c) return;
        Op *o = op_new(OP_DEL, c->account);
        o->kind = xstrdup("Calendar");
        op_id(o, &o->jids, &o->n, c->account, c->jid);
        send_op(o);
        for (int i = 0; i < cals.n; i++) if (cals.v[i] == c) { vec_del(&cals, i); break; }
        after_frame(kcal_free, c);
        changed();
        return;
    }
    Op *o = op_new(OP_PUT, t->account);
    o->kind = xstrdup("Calendar");
    Calendar *n = kcal_copy(t);
    n->id = id;
    if (c) {
        op_id(o, &o->jids, &o->n, c->account, c->jid);
        set_str(&n->jid, c->jid);
        o->json = calendar_to_json(n, c);
        for (int i = 0; i < cals.n; i++) if (cals.v[i] == c) cals.v[i] = n;
        after_frame(kcal_free, c);
    } else {
        o->temp = temp_next();
        free(n->jid);
        n->jid = temp_ref(o->temp);
        o->json = calendar_to_json(n, NULL);
        cal_place(n);
    }
    send_op(o);
    changed();
}
const KindInfo kind_calendar = {kcal_get, kcal_copy, kcal_free, kcal_put};
int cal_save(const Calendar *c) {
    Calendar t = *c;
    Calendar *old = cal_get(c->id);
    if (!old) { t.id = cal_last + 1; if (!account_of(t.account)) t.account = m.accounts.n ? m.accounts.v[0]->id : 0; }
    char *name = xstrdup(c->name);
    // Only showing and hiding is no deed that one takes back
    bool quiet = old && str_eq(old->name, c->name) && old->color == c->color && old->is_default == c->is_default;
    act_begin();
    change(K_CALENDAR, t.id, &t);
    act_end(quiet ? NULL : old ? tr("Changed the calendar %s") : tr("Created the calendar %s"), name);
    free(name);
    return t.id;
}
void cal_delete(int id) {
    Calendar *c = cal_get(id);
    if (!c) return;
    char *name = xstrdup(c->name);
    act_begin();
    for (int i = 1; i < n_event; i++) if (event[i] && event[i]->calendar == id && event[i]->recurrence) change(K_EVENT, i, NULL);
    for (int i = 1; i < n_event; i++) if (event[i] && event[i]->calendar == id) change(K_EVENT, i, NULL);
    change(K_CALENDAR, id, NULL);
    act_end(tr("Deleted the calendar %s"), name);
    free(name);
}
Calendar *model_calendar(int account, const char *jid) {
    for (int i = 0; i < cals.n; i++) if (cals.v[i]->account == account && str_eq(cals.v[i]->jid, jid)) { changed(); return cals.v[i]; }
    Calendar *c = xcalloc(1, sizeof *c);
    *c = (Calendar){.id = cal_last + 1, .account = account, .jid = xstrdup(jid), .name = xstrdup(""), .visible = true, .color = 0xFF2C5F93};
    changed();
    return cal_place(c);
}

void model_calendar_gone(int account, const char *jid) {
    for (int i = 0; i < cals.n; i++) {
        Calendar *c = cals.v[i];
        if (c->account != account || !str_eq(c->jid, jid)) continue;
        for (int k = 1; k < n_event; k++) if (event[k] && event[k]->calendar == c->id) { index_event(event[k], false); after_frame(kev_free, event[k]); event[k] = NULL; }
        vec_del(&cals, i);
        after_frame(kcal_free, c);
        changed();
        return;
    }
}

// ── Events ──────────────────────────────────────────────────────
static void guests_free(CalEvent *e) { for (int i = 0; i < e->guests.n; i++) { free(e->guests.v[i].name); free(e->guests.v[i].email); } vec_free(&e->guests); }
void event_free(CalEvent *e) {
    if (!e) return;
    free(e->jid); free(e->uid); free(e->title); free(e->place); free(e->notes); free(e->url); free(e->zone); free(e->rrule);
    vec_free(&e->exdates); vec_free(&e->alarms);
    guests_free(e);
    free(e);
}
static char *dup_or(const char *s) { return s ? xstrdup(s) : NULL; }
CalEvent *event_copy(const CalEvent *e) {
    CalEvent *n = xmalloc(sizeof *n);
    *n = *e;
    n->jid = dup_or(e->jid); n->uid = dup_or(e->uid); n->title = dup_or(e->title); n->place = dup_or(e->place); n->notes = dup_or(e->notes);
    n->url = dup_or(e->url); n->zone = dup_or(e->zone); n->rrule = dup_or(e->rrule);
    memset(&n->exdates, 0, sizeof n->exdates);
    memset(&n->guests, 0, sizeof n->guests);
    memset(&n->alarms, 0, sizeof n->alarms);
    for (int i = 0; i < e->exdates.n; i++) vec_push(&n->exdates, e->exdates.v[i]);
    for (int i = 0; i < e->alarms.n; i++) vec_push(&n->alarms, e->alarms.v[i]);
    for (int i = 0; i < e->guests.n; i++) {
        Guest g = e->guests.v[i];
        g.name = dup_or(g.name); g.email = dup_or(g.email);
        vec_push(&n->guests, g);
    }
    return n;
}
CalEvent *event_get(int id) { return id > 0 && id < n_event ? event[id] : NULL; }
static int event_room(int id) {
    if (!id) id = MAX(n_event, 1);
    if (id >= cap_event) {
        int cap = MAX(cap_event * 2, id + 64);
        event = xrealloc(event, (size_t)cap * sizeof *event);
        memset(event + cap_event, 0, (size_t)(cap - cap_event) * sizeof *event);
        cap_event = cap;
    }
    n_event = MAX(n_event, id + 1);
    return id;
}
static CalEvent *exception_at(const CalEvent *master, i64 occurrence);
static bool repeats(const CalEvent *e) { return e->rrule && *e->rrule; }
static int account_of_event(const CalEvent *e) { Calendar *c = cal_get(e->calendar); return c ? c->account : 0; }
static const char *cal_jid(const CalEvent *e) { Calendar *c = cal_get(e->calendar); return c ? c->jid : ""; }
static CalEvent *master_of(const CalEvent *x) { // of an exception
    for (int i = 1; i < n_event; i++)
        if (event[i] && !event[i]->recurrence && str_eq(event[i]->uid, x->uid) && event[i]->calendar == x->calendar) return event[i];
    return NULL;
}
static void index_event(const CalEvent *e, bool on) {
    if (!e->recurrence && e->uid) {
        u64 h = jid_hash(0, e->uid);
        if (on ? !dict_get(&by_uid, h) : dict_get(&by_uid, h) == e->id) dict_set(&by_uid, h, on ? e->id : 0);
    }
    if (e->jid) dict_set(&by_ejid, jid_hash(account_of_event(e), e->jid), on ? e->id : 0);
}
int event_find_uid(const char *uid) {
    if (!uid || !*uid) return 0;
    int id = dict_get(&by_uid, jid_hash(0, uid));
    if (event_get(id)) return id;
    // The engine fills events in after they were made
    for (int i = 1; i < n_event; i++) if (event[i] && !event[i]->recurrence && str_eq(event[i]->uid, uid)) { dict_set(&by_uid, jid_hash(0, uid), i); return i; }
    return 0;
}
static int event_in(int account, const char *uid) { // the same one may lie in the calendars of two of our accounts
    int id = event_find_uid(uid);
    if (!id || account_of_event(event[id]) == account) return id;
    for (int i = 1; i < n_event; i++) if (event[i] && !event[i]->recurrence && str_eq(event[i]->uid, uid) && account_of_event(event[i]) == account) return i;
    return 0;
}

// ── Who is invited ──────────────────────────────────────────────
static const Guest *guest_in(const CalEvent *e, int account) { // one of its guests who is us there; who has answered already comes first
    const Guest *first = NULL;
    for (int i = 0; i < e->guests.n; i++) {
        const Guest *g = &e->guests.v[i];
        if (!me_in_account(account, g->email)) continue;
        if (g->status) return g;
        if (!first) first = g;
    }
    return first;
}
static int invited_account(const CalEvent *e, int letter) { // the account that the letter came to, if it is a guest, else another one of ours; 0: nobody of us
    const Account *a = account_of(letter);
    if (a && !a->parent && guest_in(e, letter)) return letter;
    for (int i = 0; i < m.accounts.n; i++) if (!m.accounts.v[i]->parent && guest_in(e, m.accounts.v[i]->id)) return m.accounts.v[i]->id;
    return 0;
}
static int account_of_guest(const CalEvent *e) {
    const Account *a = account_of(account_of_event(e));
    const Email *l = a ? NULL : email_get(e->letter);
    return a ? a->parent ? a->parent : a->id : invited_account(e, l ? l->account : 0); // in a calendar that somebody shares with us we are still ourselves
}
const Guest *event_me(const CalEvent *e) { return guest_in(e, account_of_guest(e)); }
static const Guest *organiser(const CalEvent *e) {
    for (int i = 0; i < e->guests.n; i++) if (e->guests.v[i].organizer) return &e->guests.v[i];
    return NULL;
}
bool event_foreign(const CalEvent *e) {
    const Guest *o = organiser(e);
    return o && !me_in_account(account_of_guest(e), o->email);
}
int event_find(int account, const char *uid, i64 day) {
    int id = uid && *uid ? event_in(account, uid) : 0;
    CalEvent *x = id && day ? exception_at(event[id], day) : NULL;
    return x ? x->id : id;
}
int event_others(const CalEvent *e) {
    int account = account_of_guest(e), n = 0;
    for (int i = 0; i < e->guests.n; i++) n += !me_in_account(account, e->guests.v[i].email);
    return n;
}
static i64 last_end(const CalEvent *e) { // of a series: far away, unless its last day is over
    if (!e->rrule || !*e->rrule) return e->end;
    i64 now = clock_now(), len = MAX(e->end - e->start, 0), t;
    return rrule_expand(e, now - len, now + 40 * 366 * (i64)86400, &t, 1) ? t + len : 0;
}
Tells event_tells(const CalEvent *e) { // as both kinds of Stalwart do it
    const Account *a = account_of(account_of_event(e));
    return event_foreign(e) ? TELLS_THEIRS : a && a->parent ? TELLS_SHARED : last_end(e) <= clock_now() ? TELLS_OVER : TELLS;
}
void event_organise(CalEvent *e) {
    const int account = account_of_guest(e);
    const Account *a = account_of(account);
    if (!a || event_tells(e) != TELLS) return;
    if (!event_others(e)) { // the last one has been taken out: we do not meet ourselves
        if (organiser(e)) guests_free(e);
        return;
    }
    const Guest *is = organiser(e);
    if (is) return;
    for (int i = e->guests.n; i-- > 0;) if (me_in_account(account, e->guests.v[i].email)) { free(e->guests.v[i].name), free(e->guests.v[i].email); vec_del(&e->guests, i); }
    const char *name = a->name;
    for (int i = 0; i < a->identities.n; i++) if (str_ieq(a->identities.v[i].email, a->email) && a->identities.v[i].name && *a->identities.v[i].name) name = a->identities.v[i].name;
    vec_push(&e->guests, ((Guest){.name = xstrdup(name && !str_ieq(name, a->email) ? name : ""), .email = xstrdup(a->email), .status = 1, .organizer = true}));
    for (int i = e->guests.n - 1; i > 0; i--) { Guest g = e->guests.v[i]; e->guests.v[i] = e->guests.v[i - 1]; e->guests.v[i - 1] = g; }
    e->my_status = 1;
}
int event_known(const CalEvent *e) {
    if (e->id) return e->id;
    int account = account_of_guest(e), id = event_in(account, e->uid);
    CalEvent *day = id && e->recurrence ? exception_at(event[id], e->recurrence) : NULL;
    return day ? day->id : id;
}
// "2026-12-24T10:00:00", the time of an occurrence where the event takes place
static void recurrence_id(const CalEvent *e, i64 t, char out[24]) {
    if (e->all_day) { time_iso(out, t); out[19] = 0; return; }
    int d[6];
    zone_from_utc(e->zone && *e->zone ? e->zone : NULL, t, d);
    snprintf(out, 24, "%04d-%02d-%02dT%02d:%02d:%02d", CLAMP(d[0], 0, 9999), CLAMP(d[1], 0, 99), CLAMP(d[2], 0, 99), CLAMP(d[3], 0, 99), CLAMP(d[4], 0, 99), CLAMP(d[5], 0, 99));
}
static void *kev_get(int id) { return event_get(id); }
static void *kev_copy(const void *p) { return event_copy(p); }
// To a calendar of another account: there it has to be made anew, as the server knew it, with all it holds that is not
// shown here. The old one stays until that is done (op_moves). On its way back it simply is what it was
static Op *kev_move(CalEvent *n, const CalEvent *old) {
    int there = account_of_event(n), here = account_of_event(old);
    Op *o = op_new(OP_PUT, there);
    o->kind = xstrdup("CalendarEvent");
    batch_forget(here, old->jid);
    char *was = engine_move_back(here, o->kind, old->jid, there), *raw = engine_object(was ? there : here, o->kind, was ? was : old->jid), *patch;
    Arena a = {0};
    CalEvent known = {0};
    if (was) {
        const Json *j = raw ? json_parse(&a, raw, strlen(raw)) : NULL;
        patch = event_to_json(n, j && jmap_event_from_json(j, &known, NULL, NULL) ? &known : old, cal_jid(n));
        op_id(o, &o->jids, &o->n, there, was);
        free(n->jid);
        n->jid = xstrdup(was);
        o->json = patch;
    } else {
        CalEvent bare = *old; // its deleted days are told anew, its changed ones come after it
        memset(&bare.exdates, 0, sizeof bare.exdates);
        patch = event_to_json(n, raw ? &bare : NULL, cal_jid(n));
        o->json = object_moved_json(raw, patch, n->start - old->start, repeats(n));
        free(patch);
        o->temp = temp_next();
        op_moves(o, here, old->jid);
        free(n->jid);
        n->jid = temp_ref(o->temp);
    }
    event_clear(&known);
    arena_free(&a);
    free(was); free(raw);
    return o;
}
static void json_version(char **json, int depth, const CalEvent *e, const CalEvent *old) { // into the object that ends with the last `depth` brackets
    Buf more = {0};
    if (e->sequence != (old ? old->sequence : 0)) buf_fmt(&more, ",\"sequence\":%d", e->sequence);
    if (e->stamp && e->stamp != (old ? old->stamp : 0)) { char t[24]; time_iso(t, e->stamp); buf_fmt(&more, ",\"updated\":\"%s\"", t); }
    size_t at = strlen(*json) - (size_t)depth;
    if (more.n) {
        Buf b = {0};
        buf_fmt(&b, "%.*s%s%s", (int)at, *json, more.p + ((*json)[at - 1] == '{'), *json + at);
        free(*json);
        *json = b.p;
    }
    buf_free(&more);
}
static bool same_or_none(const char *a, const char *b) { return str_eq(a ? a : "", b ? b : ""); }
static bool same_for_guests(const CalEvent *a, const CalEvent *b) { // nothing that a guest hears of. Asked to write all the same, Stalwart 0.15 takes the first change of an event for news, whatever it is
    bool same = same_or_none(a->title, b->title) && same_or_none(a->place, b->place) && same_or_none(a->notes, b->notes) && same_or_none(a->rrule, b->rrule) && a->start == b->start && a->end == b->end
             && a->all_day == b->all_day && a->cancelled == b->cancelled && a->exdates.n == b->exdates.n && a->guests.n == b->guests.n;
    for (int i = 0; same && i < a->exdates.n; i++) same = a->exdates.v[i] == b->exdates.v[i];
    for (int i = 0; same && i < a->guests.n; i++) same = str_ieq(a->guests.v[i].email, b->guests.v[i].email) && a->guests.v[i].optional == b->guests.v[i].optional && a->guests.v[i].organizer == b->guests.v[i].organizer;
    return same;
}
static Vec(int) untold; // what came out of a file in this run, or was put here without a word: nobody was asked by it, and nobody has to be told that it is gone again
static int untold_at(int id) { for (int i = 0; i < untold.n; i++) if (untold.v[i] == id) return i; return -1; }
static bool any_others(const CalEvent *e, int id) { // of a series: also those who are asked for one day
    if (event_others(e)) return true;
    for (int i = 1; id && !e->recurrence && i < n_event; i++) if (event[i] && event[i]->recurrence && event[i]->calendar == e->calendar && str_eq(event[i]->uid, e->uid) && event_others(event[i])) return true;
    return false;
}
Hears event_hears(int id, const CalEvent *now) {
    const CalEvent *old = event_get(id), *any = now ? now : old;
    if (!any) return HEARS_NOBODY;
    const Account *a = account_of(account_of_event(any));
    if (event_foreign(any)) { // who has said yes and deletes it is taken off the list, and the organiser gets to know
        const bool coming = !now && (old->my_status == 1 || old->my_status == 3);
        return coming && untold_at(id) < 0 && event_me(old) && !(a && a->parent) && last_end(old) > clock_now() ? HEARS_ORGANISER : HEARS_NOBODY;
    }
    if (!organiser(any) && !(old && organiser(old))) return HEARS_NOBODY;
    if (event_tells(any) != TELLS || ((!now || !old) && untold_at(id) >= 0) || (old && now && (account_of_event(old) != account_of_event(now) || same_for_guests(old, now)))) return HEARS_NOBODY;
    return any_others(any, id) || (old && now && any_others(old, id)) ? HEARS_GUESTS : HEARS_NOBODY;
}
static void kev_put(int id, const void *from, const void *to) {
    (void)from;
    CalEvent *old = event_get(id);
    const CalEvent *t = to;
    if (!t && !old) return;
    const CalEvent *any = t ? t : old;
    CalEvent *master = any->recurrence ? master_of(any) : NULL;
    bool return_day = false, theirs = act_quiet || (t && !old && event_foreign(t)); // somebody else's event, put into our calendar
    // And nobody is told by the server of guests whom nobody has asked: some would do that by themselves
    // One that is over is nobody's news either: one kind of Stalwart writes about it all the same, the other does not
    const bool hush = theirs || (any->guests.n && !organiser(any)) || (t && old && same_for_guests(old, t)) || (!event_foreign(any) && event_tells(any) == TELLS_OVER) || ((!t || !old) && untold_at(id) >= 0);
    if (act_quiet && t && !old) { if (untold_at(id) < 0) vec_push(&untold, id); }
    else if (!hush && untold_at(id) >= 0) vec_del(&untold, untold_at(id));
    if (master) { // told as a change to its series
        Op *o = op_new(OP_PUT, account_of_event(master));
        o->kind = xstrdup("CalendarEvent");
        o->quiet = hush;
        op_id(o, &o->jids, &o->n, account_of_event(master), master->jid);
        if (t) {
            o->json = event_exception_json(master, t->recurrence, t);
            if (theirs) json_version(&o->json, 2, t, master); // the whole day is written anew, and what it does not name is the series'
            if (!old && batch_day(o)) return_day = true; // the series is being changed as a whole, and this day comes along
        } else {
            char rid[24], path[64];
            recurrence_id(master, old->recurrence, rid);
            snprintf(path, sizeof path, "recurrenceOverrides/%s", rid);
            JW w = {0};
            jw_obj(&w);
            jw_key(&w, path);
            jw_null(&w);
            jw_end_obj(&w);
            o->json = w.b.p;
        }
        if (!return_day) send_op(o);
    } else if (!t) {
        Op *o = op_new(OP_DEL, account_of_event(old));
        o->kind = xstrdup("CalendarEvent");
        o->quiet = hush;
        op_id(o, &o->jids, &o->n, account_of_event(old), old->jid);
        send_op(o);
    }
    if (!t) {
        index_event(old, false);
        event[id] = NULL;
        after_frame(kev_free, old);
        changed();
        return;
    }
    CalEvent *n = event_copy(t);
    n->id = id;
    if (master) {
        char rid[24];
        recurrence_id(master, t->recurrence, rid);
        Buf j = {0};
        buf_fmt(&j, "%s/%s", master->jid, rid);
        free(n->jid);
        n->jid = j.p;
    } else {
        bool moves = old && account_of_event(old) != account_of_event(n);
        Op *o = moves ? kev_move(n, old) : op_new(OP_PUT, account_of_event(n));
        if (!moves) {
            o->kind = xstrdup("CalendarEvent");
            if (old) { set_str(&n->jid, old->jid); op_id(o, &o->jids, &o->n, account_of_event(old), old->jid); }
            else { o->temp = temp_next(); free(n->jid); n->jid = temp_ref(o->temp); }
            o->json = event_to_json(n, old, cal_jid(n));
            if (theirs) json_version(&o->json, 1, n, old); // our own are counted by the server
            o->quiet = hush;
        }
        send_op(o);
    }
    if (old) index_event(old, false);
    event_room(id);
    event[id] = n;
    index_event(n, true);
    after_frame(kev_free, old);
    changed();
}
const KindInfo kind_event = {kev_get, kev_copy, kev_free, kev_put};
void calendar_made(const char *ref, const char *jid) {
    for (int i = 0; i < cals.n; i++) if (str_eq(cals.v[i]->jid, ref)) set_str(&cals.v[i]->jid, jid);
    size_t n = strlen(ref);
    for (int i = 1; i < n_event; i++) {
        CalEvent *e = event[i];
        if (!e || !e->jid || strncmp(e->jid, ref, n) || (e->jid[n] && e->jid[n] != '/')) continue;
        Buf b = {0};
        buf_fmt(&b, "%s%s", jid, e->jid + n);
        int twin = dict_get(&by_ejid, jid_hash(account_of_event(e), b.p));
        if (twin && twin != i && event_get(twin)) { after_frame(kev_free, event[twin]); event[twin] = NULL; }
        dict_set(&by_ejid, jid_hash(account_of_event(e), e->jid), 0);
        after_frame(free, e->jid);
        e->jid = b.p;
        dict_set(&by_ejid, jid_hash(account_of_event(e), e->jid), i);
    }
    changed();
}
CalEvent *model_event(int account, const char *jid) {
    u64 h = jid_hash(account, jid);
    int id = dict_get(&by_ejid, h);
    changed();
    if (event_get(id)) return event[id];
    id = event_room(0);
    event[id] = xcalloc(1, sizeof(CalEvent));
    event[id]->id = id;
    event[id]->jid = xstrdup(jid);
    event[id]->busy = true;
    dict_set(&by_ejid, h, id);
    return event[id];
}
void event_moved_back(int account, const char *ref, int from, const char *jid) { // it could not be made in the other account
    size_t n = strlen(ref);
    int id = dict_get(&by_ejid, jid_hash(account, ref));
    for (int i = 1; i < n_event; i++) if (event[i] && i != id && event[i]->jid && !strncmp(event[i]->jid, ref, n) && event[i]->jid[n] == '/' && account_of_event(event[i]) == account) model_event_gone(account, event[i]->jid);
    CalEvent *e = event_get(id);
    if (!e) return;
    dict_set(&by_ejid, jid_hash(account, ref), 0);
    set_str(&e->jid, jid); // the engine fills it in as the old server has it
    dict_set(&by_ejid, jid_hash(from, jid), id);
    changed();
}
void model_event_gone(int account, const char *jid) {
    u64 h = jid_hash(account, jid);
    int id = dict_get(&by_ejid, h);
    CalEvent *e = event_get(id);
    if (!e) return;
    index_event(e, false);
    dict_set(&by_ejid, h, 0);
    event[id] = NULL;
    after_frame(kev_free, e);
    changed();
}
char *event_new_uid(void) {
    u8 r[16];
    Buf b = {0};
    random_bytes(r, sizeof r);
    r[6] = (u8)((r[6] & 15) | 64);
    r[8] = (u8)((r[8] & 63) | 128);
    for (int i = 0; i < 16; i++) buf_fmt(&b, "%s%02x", i == 4 || i == 6 || i == 8 || i == 10 ? "-" : "", r[i]);
    return b.p;
}
static int calendar_in(int account) { // 0: of any
    int first = 0;
    for (int i = 0; i < cals.n; i++) {
        if (cals.v[i]->readonly || (account && cals.v[i]->account != account)) continue;
        if (cals.v[i]->is_default) return cals.v[i]->id;
        if (!first) first = cals.v[i]->id;
    }
    return first;
}
static int default_calendar(void) { return calendar_in(0); }
// The rule with an end just before `t`, in place of its UNTIL or COUNT. More lines may
// follow the first: another rule, or RDATE with single times, of which the earlier stay
static char *rule_until(const CalEvent *e, i64 t) {
    Buf b = {0};
    char iso[24];
    time_iso(iso, e->all_day ? t - 86400 : t - 1);
    for (const char *s = e->rrule; *s;) {
        const char *end = s + strcspn(s, "\r\n");
        size_t start = b.n;
        if (str_istarts(s, "RDATE")) {
            const char *v = memchr(s, ':', (size_t)(end - s));
            int kept = 0;
            for (const char *d = v ? v + 1 : end; d < end;) {
                size_t n = strcspn(d, ",\r\n");
                int y, mo, da, h = 0, mi = 0, se = 0;
                int got = sscanf(d, "%4d%2d%2dT%2d%2d%2d", &y, &mo, &da, &h, &mi, &se);
                bool utc = n && (d[n - 1] == 'Z' || got == 3);
                if (got >= 3 && zone_to_utc(utc ? "UTC" : e->zone, y, mo, da, h, mi, se) < t) {
                    if (!kept) buf_fmt(&b, "%s%.*s", start ? "\n" : "", (int)(v + 1 - s), s);
                    buf_fmt(&b, "%s%.*s", kept++ ? "," : "", (int)n, d);
                }
                d += n;
                d += d < end;
            }
        } else if (end > s) {
            if (start) buf_ch(&b, '\n');
            for (bool first = true; s < end;) {
                size_t n = strcspn(s, ";\r\n");
                if (n && !str_istarts(s, "UNTIL=") && !str_istarts(s, "COUNT=")) { buf_fmt(&b, "%s%.*s", first ? "" : ";", (int)n, s); first = false; }
                s += n;
                s += s < end;
            }
            if (e->all_day) buf_fmt(&b, ";UNTIL=%.4s%.2s%.2s", iso, iso + 5, iso + 8);
            else buf_fmt(&b, ";UNTIL=%.4s%.2s%.2sT%.2s%.2s%.2sZ", iso, iso + 5, iso + 8, iso + 11, iso + 14, iso + 17);
        }
        s = end + strspn(end, "\r\n");
    }
    return b.p;
}
// How many occurrences a COUNT has left from `t` on
static void rule_rest(const CalEvent *old, CalEvent *later, i64 t) {
    const char *c = later->rrule ? str_ifind(later->rrule, "COUNT=") : NULL;
    if (!c || !str_eq(old->rrule, later->rrule)) return;
    int total = atoi(c + 6);
    i64 *v = xmalloc(4096 * sizeof *v);
    CalEvent whole = *old;
    memset(&whole.exdates, 0, sizeof whole.exdates);
    int gone = rrule_expand(&whole, old->start, t, v, 4096);
    while (gone && v[gone - 1] >= t) gone--;
    free(v);
    Buf b = {0};
    buf_fmt(&b, "%.*sCOUNT=%d%s", (int)(c - later->rrule), later->rrule, MAX(total - gone, 1), c + 6 + strspn(c + 6, "0123456789"));
    free(later->rrule);
    later->rrule = b.p;
}
static CalEvent *exception_at(const CalEvent *master, i64 occurrence) {
    for (int i = 1; i < n_event; i++)
        if (event[i] && event[i]->recurrence == occurrence && occurrence && event[i]->calendar == master->calendar && str_eq(event[i]->uid, master->uid)) return event[i];
    return NULL;
}
int event_save(const CalEvent *e, int scope, i64 occurrence) {
    CalEvent *old = event_get(e->id), *t = event_copy(e);
    int id = e->id;
    if (!cal_get(t->calendar)) t->calendar = default_calendar();
    if (!cal_get(t->calendar)) { event_free(t); return 0; }
    if (t->end < t->start) t->end = t->start;
    bool series = old && repeats(old) && occurrence;
    if (old) t->sequence = event_foreign(old) ? MAX(old->sequence, e->sequence) : old->sequence + 1; // theirs is counted by them
    act_begin();
    if (!old) {
        id = event_room(0);
        t->recurrence = 0;
        if (!t->uid || !*t->uid || event_in(account_of_event(t), t->uid)) { free(t->uid); t->uid = event_new_uid(); }
        change(K_EVENT, id, t);
    } else if (series && scope == 1) {
        CalEvent *x = exception_at(old, occurrence);
        if (organiser(t) && !organiser(old)) { // asked for one day only: the organiser stands in the series, or the server writes to nobody
            CalEvent *whole = event_copy(old);
            const Guest *o = organiser(t);
            guests_free(whole);
            vec_push(&whole->guests, ((Guest){.name = xstrdup(o->name), .email = xstrdup(o->email), .status = 1, .organizer = true}));
            change(K_EVENT, old->id, whole);
            event_free(whole);
            old = event_get(e->id);
        }
        id = x ? x->id : event_room(0);
        t->recurrence = occurrence;
        set_str(&t->uid, old->uid);
        t->calendar = old->calendar;
        free(t->rrule);
        t->rrule = NULL;
        t->exdates.n = 0;
        change(K_EVENT, id, t);
    } else if (series && scope == 2 && occurrence > old->start) {
        rule_rest(old, t, occurrence);
        // Deleted days and exceptions after the cut go with the new series
        CalEvent *before = event_copy(old);
        free(before->rrule);
        before->rrule = rule_until(old, occurrence);
        for (int i = before->exdates.n; i-- > 0;) if (before->exdates.v[i] >= occurrence) vec_del(&before->exdates, i);
        t->exdates.n = 0;
        i64 shift = t->start - occurrence;
        for (int i = 0; i < old->exdates.n; i++) if (old->exdates.v[i] >= occurrence) vec_push(&t->exdates, old->exdates.v[i] + shift);
        for (int i = 1; i < n_event; i++)
            if (event[i] && event[i]->recurrence >= occurrence && event[i]->recurrence && event[i]->calendar == old->calendar && str_eq(event[i]->uid, old->uid)) change(K_EVENT, i, NULL);
        int master = old->id;
        change(K_EVENT, master, before);
        event_free(before);
        id = event_room(0);
        free(t->uid);
        t->uid = event_new_uid();
        change(K_EVENT, id, t);
    } else {
        if (old->recurrence) { t->recurrence = old->recurrence; set_str(&t->uid, old->uid); t->calendar = old->calendar; }
        i64 shift = t->start - old->start;
        // Exceptions belong to the occurrence they replace, which has moved; without a rule there is none
        bool rework = !old->recurrence && (shift || t->calendar != old->calendar || !repeats(t));
        Vec(CalEvent *) ex = {0};
        for (int i = 1; rework && i < n_event; i++) {
            if (!event[i] || !event[i]->recurrence || event[i]->calendar != old->calendar || !str_eq(event[i]->uid, old->uid)) continue;
            CalEvent *x = event_copy(event[i]);
            x->recurrence += shift; x->start += shift; x->end += shift;
            x->calendar = t->calendar;
            vec_push(&ex, x);
        }
        for (int i = 0; i < ex.n; i++) change(K_EVENT, ex.v[i]->id, NULL);
        change(K_EVENT, id, t);
        for (int i = 0; i < ex.n; i++) { if (repeats(t)) change(K_EVENT, ex.v[i]->id, ex.v[i]); event_free(ex.v[i]); }
        vec_free(&ex);
    }
    const char *title = event[id] && event[id]->title && *event[id]->title ? event[id]->title : tr("the event");
    act_end(old ? tr("Changed %s") : tr("Added %s to the calendar"), title);
    event_free(t);
    return id;
}
void event_take_in(const CalEvent *e) {
    act_quiet = true;
    event_save(e, 0, 0);
    act_quiet = false;
}
void event_delete(int id, int scope, i64 occurrence) {
    CalEvent *e = event_get(id);
    if (!e) return;
    char *title = xstrdup(e->title && *e->title ? e->title : tr("the event"));
    act_begin();
    CalEvent *master = e->recurrence ? master_of(e) : NULL;
    if (master) { occurrence = e->recurrence; e = master; id = master->id; if (scope == 0 && !repeats(master)) master = NULL; }
    bool series = repeats(e) && occurrence;
    if (series && scope >= 1 && !(scope == 2 && occurrence <= e->start)) {
        for (int i = 1; i < n_event; i++) { // exceptions there go too
            CalEvent *x = event[i];
            if (x && x->recurrence && x->calendar == e->calendar && str_eq(x->uid, e->uid) && (scope == 1 ? x->recurrence == occurrence : x->recurrence >= occurrence)) change(K_EVENT, i, NULL);
        }
        CalEvent *t = event_copy(e);
        if (scope == 1) vec_push(&t->exdates, occurrence);
        else { free(t->rrule); t->rrule = rule_until(e, occurrence); }
        change(K_EVENT, id, t);
        event_free(t);
    } else {
        for (int i = 1; i < n_event; i++)
            if (event[i] && event[i]->recurrence && i != id && event[i]->calendar == e->calendar && str_eq(event[i]->uid, e->uid)) change(K_EVENT, i, NULL);
        change(K_EVENT, id, NULL);
    }
    act_end(tr("Deleted %s"), title);
    free(title);
}
// ── Answering ───────────────────────────────────────────────────
// The answer goes out as a letter of our own (RFC 6047), and the server is asked to be quiet: Stalwart 0.15 sends none for
// an event that it has not put into the calendar itself, and does not say so. In the REPLY is nobody but us and the organiser
static void reply_text(const CalEvent *e, const char *who, int status, const char *comment, Buf *out) {
    static const char *const month[] = {"January", "February", "March", "April", "May", "June", "July", "August", "September", "October", "November", "December"};
    int t[6];
    const char *zone = e->zone && *e->zone ? e->zone : "UTC";
    zone_from_utc(e->all_day ? "UTC" : zone, e->start, t);
    buf_fmt(out, "%s %s: %s\n%d %s %d", who, status == 1 ? "has accepted" : status == 2 ? "has declined" : "may come", e->title && *e->title ? e->title : "the event", t[2], month[CLAMP(t[1] - 1, 0, 11)], t[0]);
    if (!e->all_day) buf_fmt(out, ", %02d:%02d (%s)", t[3], t[4], zone);
    if (comment && *comment) buf_fmt(out, "\n\n%s", comment);
    buf_str(out, "\n");
}
// The answers of this run, by the letter that carries them. One that has not left yet is replaced by the next answer: who says
// yes and then no without a connection sends one letter, not two
typedef struct { u64 what; int outbox; } Answer;
static Vec(Answer) answers;
static u64 answer_key(const CalEvent *e, int account) { return hash_bytes(&e->recurrence, sizeof e->recurrence, jid_hash(account, e->uid ? e->uid : "")); }
static int answer_waiting(const CalEvent *e, int account) { // its place in the list, or -1
    for (int i = answers.n; i-- > 0;) if (answers.v[i].what == answer_key(e, account)) return i;
    return -1;
}
OutItem event_reply(const CalEvent *e) {
    int i = answer_waiting(e, account_of_guest(e));
    for (int k = 0; i >= 0 && k < outbox_count(); k++) if (outbox_at(k).id == answers.v[i].outbox) return outbox_at(k);
    return (OutItem){0};
}
static bool reply_send(const CalEvent *e, int account, const Guest *me, int status, const char *comment) {
    const Guest *to = organiser(e);
    const Account *a = account_of(account);
    if (!a || !me || !to || !addr_valid(to->email) || me_in_account(account, to->email)) return false;
    Identity plain = {.name = a->name, .email = a->email}, *from = a->identities.n ? &a->identities.v[0] : &plain;
    for (int i = 0; i < a->identities.n; i++) if (str_ieq(a->identities.v[i].email, me->email)) { from = &a->identities.v[i]; break; }
    CalEvent *r = event_copy(e);
    char **unsaid[] = {&r->place, &r->notes, &r->url, &r->rrule};
    for (int i = 0; i < COUNT(unsaid); i++) set_str(unsaid[i], NULL);
    r->exdates.n = r->alarms.n = 0;
    r->cancelled = false;
    guests_free(r);
    vec_push(&r->guests, ((Guest){.name = dup_or(to->name), .email = xstrdup(to->email), .organizer = true}));
    vec_push(&r->guests, ((Guest){.name = xstrdup(from->name && *from->name ? from->name : me->name ? me->name : ""), .email = xstrdup(me->email), .status = status}));
    Buf ics = {0}, text = {0}, subject = {0}, whole = {0}, sealed = {0};
    ics_write((const CalEvent *const *)&r, 1, "REPLY", &ics);
    char *end = comment && *comment ? strstr(ics.p, "\r\nEND:VEVENT") : NULL;
    if (end) {
        Buf line = {0}, more = {0};
        buf_str(&line, "COMMENT:");
        ics_line_escape(comment, &line);
        buf_add(&more, ics.p, (size_t)(end + 2 - ics.p));
        ics_line_write(line.p, line.n, &more);
        buf_str(&more, end + 2);
        buf_free(&line); buf_free(&ics);
        ics = more;
    }
    Draft d = {.account = account, .identity = from->id ? xstrdup(from->id) : NULL, .plain = true};
    addr_push(&d.to, to->name, to->email);
    buf_fmt(&subject, "%s: %s", status == 1 ? "Accepted" : status == 2 ? "Declined" : "Tentative", e->title && *e->title ? e->title : "event");
    d.subject = str_line(subject.p);
    reply_text(e, *r->guests.v[1].name ? r->guests.v[1].name : me->email, status, comment, &text);
    d.text = text.p;
    vec_push(&d.files, ((OutFile){.name = xstrdup("answer.ics"), .type = xstrdup("text/calendar"), .data = ics, .size = ics.n}));
    mime_build(&d, from, &whole);
    static const char KIND[] = "Content-Type: text/calendar";
    char *at = NULL;
    for (char *s = whole.p; (s = strstr(s, KIND)); s++) at = s; // the last one: after it there is only base64
    if (at) {
        at += sizeof KIND - 1;
        buf_add(&sealed, whole.p, (size_t)(at - whole.p));
        buf_str(&sealed, "; method=REPLY; charset=utf-8");
        buf_str(&sealed, at);
        d.sealed = sealed.p;
    }
    buf_free(&whole);
    while (d.files.n) { OutFile *f = &d.files.v[--d.files.n]; free(f->name); free(f->type); buf_free(&f->data); } // it is inside
    int box = 0, was = at ? answer_waiting(e, account) : -1;
    if (at) {
        Draft old = {0};
        draft_name(&d); // so that it can be forgotten as well
        box = mail_send(&d, 0); // first the new one: if it ends here both go, in their order
        if (box && was >= 0) {
            if (mail_unsend(answers.v[was].outbox, &old)) { mail_have_again(mail_taken_back()); draft_free(&old); } // it is not wanted back
            vec_del(&answers, was);
        }
        if (box) vec_push(&answers, ((Answer){answer_key(e, account), box}));
    }
    draft_free(&d);
    event_free(r);
    return box;
}
static void status_set(CalEvent *e, const char *email, int status) {
    e->my_status = status;
    for (int i = 0; i < e->guests.n; i++) if (str_ieq(e->guests.v[i].email, email)) e->guests.v[i].status = status;
}
static bool answered(int id, const CalEvent *asked, int status, const char *comment, bool fresh) {
    CalEvent *e = event_get(id);
    const Guest *me = e ? event_me(e) : NULL, *to = e ? organiser(e) : NULL;
    if (!me) return false;
    if (!fresh && me->status == status && e->my_status == status && !(comment && *comment)) return to && addr_valid(to->email); // it has been said
    char *email = xstrdup(me->email);
    status_set(e, email, status);
    if (untold_at(id) >= 0) vec_del(&untold, untold_at(id)); // from now on the organiser counts on it
    Op *o = op_new(OP_ANSWER, account_of_event(e));
    op_id(o, &o->jids, &o->n, account_of_event(e), e->jid);
    o->name = xstrdup(email);
    o->quiet = true;
    o->json = event_answer_json(status, comment);
    send_op(o);
    free(email);
    changed();
    return reply_send(asked ? asked : e, account_of_guest(e), event_me(e), status, comment);
}
bool event_answer(int id, int status, const char *comment) { return answered(id, NULL, status, comment, false); }
static bool same_words(const char *a, const char *b) { return str_eq(a ? a : "", b ? b : ""); }
static bool same_days(const CalEvent *a, const CalEvent *b) { // a rule can be written in many ways: what counts are the days that it gives. One that we deleted is still one of them
    enum { LOOK = 40 };
    i64 x[LOOK], y[LOOK];
    CalEvent p = *a, q = *b;
    p.exdates.n = q.exdates.n = 0;
    if (repeats(a) != repeats(b)) return false;
    if (!repeats(a) || same_words(a->rrule, b->rrule)) return true;
    int n = rrule_expand(&p, a->start, a->start + 1500 * (i64)86400, x, LOOK), k = rrule_expand(&q, a->start, a->start + 1500 * (i64)86400, y, LOOK);
    return n == k && !memcmp(x, y, (size_t)MAX(n, 0) * sizeof *x);
}
static int version_order(const CalEvent *e, const CalEvent *known) { // RFC 5546: first the sequence, then the stamp. 0: both are the same
    bool bare = known->cancelled && !known->sequence && known->stamp; // Stalwart forgets the number when it calls an event off by itself
    if (e->sequence != known->sequence && !bare) return e->sequence > known->sequence ? 1 : -1;
    return !e->stamp || !known->stamp || e->stamp == known->stamp ? 0 : e->stamp > known->stamp ? 1 : -1;
}
int event_version(const CalEvent *e) {
    const CalEvent *known = event_get(event_known(e));
    if (!known || known == e) return 0;
    // Every guest knows the uid, so whoever names it could change or delete what is here. Only its organiser may; and our own
    // events, and those that nobody else has asked us to, are not changed by any letter
    const Guest *theirs = organiser(e), *ours = organiser(known);
    if (!event_foreign(known)) return event_foreign(e) ? 2 : 0;
    if (!theirs || !str_ieq(theirs->email, ours->email)) return 2;
    int order = version_order(e, known);
    if (e->cancelled) return order < 0 && !known->cancelled ? -1 : 0;
    CalEvent there = *known;
    bool day = e->recurrence && !known->recurrence; // one day of the series, as the series has it
    if (day) there.start = e->recurrence, there.end = e->recurrence + known->end - known->start;
    bool moved = there.start != e->start || there.end != e->end || there.all_day != e->all_day || !same_words(there.place, e->place) || known->cancelled || (!e->recurrence && !same_days(e, known));
    if (!moved && (!order || same_words(there.title, e->title))) return 0; // a title that we have changed ourselves is no question
    return order ? order : 3;
}
bool event_answer_to(const CalEvent *asked, int status, const char *comment) {
    int account = account_of_guest(asked), id = event_known(asked);
    const Guest *me = event_me(asked);
    const CalEvent *known = event_get(id);
    int version = event_version(asked);
    if (!me || version == 2 || version < 0) return false;
    CalEvent *series = asked->recurrence ? event_get(event_in(account, asked->uid)) : NULL;
    bool day = series && id == series->id, fresh = !known || day || version > 0;
    if (fresh || version_order(asked, known) > 0) { // the last: sent once more with the same words, which makes what lies between them old
        CalEvent *t = event_copy(asked);
        if (!t->calendar) t->calendar = calendar_in(account);
        if (known) { // the reminders are ours
            t->calendar = known->calendar;
            t->alarms.n = 0;
            for (int i = 0; i < known->alarms.n; i++) vec_push(&t->alarms, known->alarms.v[i]);
        }
        t->id = day ? series->id : id;
        act_begin();
        act_quiet = true;
        id = t->calendar ? event_save(t, day ? 1 : 0, asked->recurrence) : 0;
        act_quiet = false;
        act_end(NULL); // no Undo: the organiser cannot be told that nothing was said. Another answer takes this one back
        event_free(t);
    }
    if (id) return answered(id, asked, status, comment, fresh);
    // This account has no calendar. The answer goes out all the same, and is known as long as Fosta runs
    for (int i = 0; i < invites.n; i++) if (invites.v[i]->event && str_eq(invites.v[i]->event->uid, asked->uid)) status_set(invites.v[i]->event, me->email, status);
    changed();
    return reply_send(asked, account, me, status, comment);
}
void event_called_off(const CalEvent *asked) {
    int id = event_known(asked);
    const CalEvent *e = event_get(id);
    int version = event_version(asked);
    if (!e || !event_foreign(e) || version == 2 || version < 0) return; // an old letter: it has been set up anew since
    act_quiet = true;
    event_delete(id, asked->recurrence && !e->recurrence ? 1 : 0, asked->recurrence);
    act_quiet = false;
}

// ── What lies between two times ─────────────────────────────────
static int occ_cmp(const void *a, const void *b) {
    const Occurrence *x = a, *y = b;
    if (x->start != y->start) return x->start < y->start ? -1 : 1;
    if (x->end != y->end) return x->end > y->end ? -1 : 1; // the longer one first
    return x->event - y->event;
}
typedef Vec(Occurrence) Occs;
static void collect(i64 from, i64 to, Occs *out) {
    enum { MOST = 4096 };
    static i64 at[MOST];
    // Which occurrences have an exception of their own
    Vec(CalEvent *) ex = {0};
    for (int i = 1; i < n_event; i++) if (event[i] && event[i]->recurrence) vec_push(&ex, event[i]);
    for (int i = 1; i < n_event; i++) {
        const CalEvent *e = event[i];
        Calendar *c = e ? cal_get(e->calendar) : NULL;
        if (!c || !c->visible) continue;
        i64 len = MAX(e->end - e->start, 0);
        if (!repeats(e) || e->recurrence) {
            if (e->start < to && (e->start + len > from || (!len && e->start >= from))) vec_push(out, ((Occurrence){i, e->start, e->start + len}));
            continue;
        }
        int n = rrule_expand(e, from - len, to, at, MOST);
        for (int k = 0; k < n; k++) {
            i64 s = at[k];
            if (s >= to || (len ? s + len <= from : s < from)) continue;
            bool skip = false;
            for (int x = 0; x < e->exdates.n && !skip; x++) skip = e->exdates.v[x] == s;
            for (int x = 0; x < ex.n && !skip; x++) skip = ex.v[x]->recurrence == s && ex.v[x]->calendar == e->calendar && str_eq(ex.v[x]->uid, e->uid);
            if (!skip) vec_push(out, ((Occurrence){i, s, s + len}));
        }
    }
    vec_free(&ex);
    if (out->n) qsort(out->v, (size_t)out->n, sizeof(Occurrence), occ_cmp);
}
static struct { i64 from, to; u64 version; Occs occ; } ranges[4]; // views ask for the same in every frame
static int next_range;
int cal_range(i64 from, i64 to, Occurrence *out, int max) {
    if (to <= from) return 0;
    typeof(&ranges[0]) r = NULL;
    for (int i = 0; i < COUNT(ranges); i++) if (ranges[i].version == cal_version && ranges[i].from == from && ranges[i].to == to) r = &ranges[i];
    if (!r) {
        r = &ranges[next_range++ % COUNT(ranges)];
        r->occ.n = 0;
        r->from = from; r->to = to; r->version = cal_version;
        collect(from, to, &r->occ);
    }
    int n = MIN(r->occ.n, max);
    if (n > 0) memcpy(out, r->occ.v, (size_t)n * sizeof *out);
    return MAX(n, 0);
}
int event_conflicts(i64 from, i64 to, int except) {
    int n = 0;
    Occs o = {0};
    if (to <= from) return 0;
    collect(from, to, &o);
    for (int i = 0; i < o.n; i++) {
        const CalEvent *e = event[o.v[i].event];
        n += e->id != except && e->busy && !e->cancelled && !e->all_day && e->my_status != 2 && o.v[i].start < o.v[i].end;
    }
    vec_free(&o);
    return n;
}

// ── Invitations in letters ──────────────────────────────────────
static Invite *invite_for(int email) { for (int i = 0; i < invites.n; i++) if (invites.v[i]->email == email) return invites.v[i]; return NULL; }
static void invite_read(Invite *v, const char *p, size_t n) {
    CalEvent **all = NULL;
    int k = ics_parse(p, n, &all, v->method);
    for (int i = 0; i < k; i++) { if (i || v->event) event_free(all[i]); else v->event = all[i]; }
    free(all);
}
typedef struct { int email, n; Buf file; CalEvent **all; char method[16]; } InviteJob;
static void invite_done(void *user) {
    InviteJob *j = user;
    Invite *v = invite_for(j->email); // it may be gone by now
    if (v && !v->event && j->n > 0) {
        v->event = j->all[0];
        j->all[0] = NULL;
        memcpy(v->method, j->method, sizeof v->method);
        touch(CH_BODY | CH_CALENDAR);
    } else if (v && !v->event) {
        v->lost = j->n < 0 ? 1 : 2;
        touch(CH_BODY);
    }
    for (int i = 0; i < j->n; i++) event_free(j->all[i]);
    if (j->n > 0) free(j->all);
    buf_free(&j->file);
    free(j);
}
static void *invite_run(void *user) { // it comes from anybody, so it is read in a box (sys/box.h), and nobody waits for that
    InviteJob *j = user;
    j->n = ics_foreign(j->file.p, j->file.n, &j->all, j->method, 15);
    loop_post(invite_done, j);
    return NULL;
}
static void invite_slow(void *user) { // a box that hangs does so for a while: until then the file is there
    Invite *v = invite_for((int)(intptr_t)user);
    if (v && !v->event && !v->lost) v->slow = true, touch(CH_BODY);
}
static void invite_got(const void *p, size_t n, const char *err, void *user) {
    Invite *v = invite_for((int)(intptr_t)user);
    if (!v || v->event) return;
    if (err || !n) { v->lost = err ? 1 : 2; touch(CH_BODY); return; }
    loop_timer(1, invite_slow, user);
    InviteJob *j = xcalloc(1, sizeof *j);
    j->email = v->email;
    buf_add(&j->file, p, n);
    pthread_t t;
    if (pthread_create(&t, NULL, invite_run, j)) j->n = -1, invite_done(j); else pthread_detach(t);
}
int event_unread(int email) { const Invite *v = invite_for(email); return !v || v->event ? 0 : v->lost ? v->lost : v->slow ? 2 : 0; }
void event_again(int email) {
    Invite *v = invite_for(email);
    if (v && v->lost && !v->event) v->asked = v->slow = false, v->lost = 0, touch(CH_BODY);
}
static bool sent_to(const Addrs *a, const char *email) { for (int i = 0; i < a->n; i++) if (str_ieq(a->v[i].email, email)) return true; return false; }
int event_from_email(int id, CalEvent *out, char method[16]) {
    Email *e = email_get(id);
    if (!e) return 0;
    Invite *v = invite_for(id);
    if (e->body == BODY_NONE && e->flags & F_INVITE) mail_want_body(id); // says CH_BODY when it is here
    if (!v) { v = xcalloc(1, sizeof *v); v->email = id; vec_push(&invites, v); }
    for (int i = 0; !v->event && !v->asked && i < e->files.n; i++) {
        const Attachment *f = &e->files.v[i];
        if (!f->type || (!str_istarts(f->type, "text/calendar") && !str_istarts(f->type, "application/ics") && !str_ends(f->name ? f->name : "", ".ics"))) continue;
        if (f->size > 4 << 20) { if (!v->lost) v->lost = 2; continue; }
        v->lost = 0;
        const Buf *b = m.demo ? demo_data(f->blob) : NULL;
        if (b) invite_read(v, b->p, b->n);
        else { v->asked = true; mail_blob(id, f->blob, invite_got, (void *)(intptr_t)id); } // CH_BODY when it is here
    }
    if (!v->event) return 0;
    CalEvent *c = event_copy(v->event);
    int account = invited_account(c, e->account);
    for (int i = 1; account && i < c->guests.n; i++) { // two of them are ours: the one that it was sent to
        Guest g = c->guests.v[i];
        if (!me_in_account(account, g.email) || !(sent_to(&e->to, g.email) || sent_to(&e->cc, g.email))) continue;
        memmove(c->guests.v + 1, c->guests.v, (size_t)i * sizeof g);
        c->guests.v[0] = g;
        break;
    }
    const Account *a = account_of(e->account);
    c->calendar = calendar_in(account ? account : a && a->parent ? a->parent : e->account);
    c->id = 0;
    c->letter = id;
    // None, or one from the future (a wrong clock, or somebody who wants all later letters to look old): the letter's own date
    // counts, and of the two the one that its sender could not choose is the last word
    if (!c->stamp) c->stamp = e->sent;
    if (!c->stamp || (e->date && c->stamp > e->date + 86400)) c->stamp = e->date;
    if (str_ieq(v->method, "CANCEL")) c->cancelled = true;
    const CalEvent *known = event_get(event_known(c));
    if (known) {
        int version = event_version(c);
        c->calendar = known->calendar;
        c->cancelled = (known->cancelled && version <= 0) || (c->cancelled && version != 2 && event_foreign(known)); // version -1 with it: an old one, set up anew since
        if (version <= 0) c->my_status = known->my_status;
        c->id = known->id;
    } else if (event_me(c)) c->my_status = event_me(c)->status;
    *out = *c;
    free(c); // what it holds belongs to `out` now
    if (method) snprintf(method, 16, "%s", v->method);
    return 1;
}

// ── From and to files ───────────────────────────────────────────
static Vec(int) imported; // by the last cal_import
int cal_imported(const int **ids) { *ids = imported.v; return imported.n; }
double import_seconds(size_t n) { return 2 + (double)n / 4e6; } // a file that somebody chose is waited for, but not for ever
typedef struct { CalEvent **v; int n; char err[256]; } CalRead; // n -1: err says why
void *cal_read(const char *path) {
    CalRead *r = xcalloc(1, sizeof *r);
    char method[16] = "";
    Map f = map_file(path);
    if (!f.p) { file_unread(path, r->err); r->n = -1; return r; }
    r->n = ics_foreign((const char *)f.p, f.n, &r->v, method, import_seconds(f.n));
    if (r->n < 0) snprintf(r->err, sizeof r->err, "%s", tr("This file could not be read."));
    unmap(f);
    return r;
}
static void cal_read_free(CalRead *r) {
    for (int i = 0; i < r->n; i++) event_free(r->v[i]);
    free(r->v);
    free(r);
}
typedef struct { char *path; CalRead *read; } AtHand;
static Vec(AtHand) at_hand;
void cal_at_hand(const char *path, void *read) {
    if (path) { vec_push(&at_hand, ((AtHand){xstrdup(path), read})); return; }
    for (int i = 0; i < at_hand.n; i++) free(at_hand.v[i].path), cal_read_free(at_hand.v[i].read);
    vec_free(&at_hand);
}
static CalRead *cal_read_of(const char *path) {
    for (int i = 0; i < at_hand.n; i++) {
        if (strcmp(at_hand.v[i].path, path)) continue;
        CalRead *r = at_hand.v[i].read;
        free(at_hand.v[i].path);
        vec_del(&at_hand, i);
        return r;
    }
    return cal_read(path);
}
bool cal_import(const char *path, int calendar, char err[256]) {
    imported.n = 0;
    CalRead *r = cal_read_of(path);
    if (r->n < 0) { snprintf(err, 256, "%s", r->err); cal_read_free(r); return false; }
    if (!cal_get(calendar)) calendar = default_calendar();
    CalEvent **v = r->v;
    const int n = cal_get(calendar) ? r->n : 0;
    int added = 0;
    act_begin();
    act_quiet = true; // nobody is invited anew by a file
    for (int pass = 0; pass < 2; pass++) // the series before their exceptions
        for (int i = 0; i < n; i++) {
            if (!!v[i]->recurrence != pass) continue;
            v[i]->calendar = calendar;
            if (!v[i]->uid || !*v[i]->uid) { free(v[i]->uid); v[i]->uid = event_new_uid(); }
            int id = 0;
            for (int k = 1; k < n_event && !id; k++)
                if (event[k] && event[k]->calendar == calendar && event[k]->recurrence == v[i]->recurrence && str_eq(event[k]->uid, v[i]->uid)) id = k;
            if (!id) id = event_room(0);
            change(K_EVENT, id, v[i]);
            vec_push(&imported, id);
            added++;
        }
    act_quiet = false;
    act_end(added == 1 ? tr("Imported 1 event") : tr("Imported %d events"), added);
    cal_read_free(r);
    if (!added) snprintf(err, 256, "%s", tr("There are no events in this file."));
    return added > 0;
}
bool cal_export(int calendar, const char *path, char err[256]) {
    const CalEvent **v = xmalloc((size_t)MAX(n_event, 1) * sizeof *v);
    int n = 0;
    for (int i = 1; i < n_event; i++) if (event[i] && event[i]->calendar == calendar) v[n++] = event[i];
    Buf b = {0};
    ics_write(v, n, NULL, &b);
    free(v);
    bool ok = write_chosen(path, b.p ? b.p : "", b.n, 0600);
    if (!ok) file_unwritten(err);
    buf_free(&b);
    return ok;
}
void calendar_reset(void) {
    for (int i = 0; i < cals.n; i++) after_frame(kcal_free, cals.v[i]);
    for (int i = 1; i < n_event; i++) after_frame(kev_free, event[i]);
    for (int i = 0; i < invites.n; i++) { event_free(invites.v[i]->event); free(invites.v[i]); }
    for (int i = 0; i < COUNT(ranges); i++) { vec_free(&ranges[i].occ); ranges[i].version = 0; }
    vec_free(&cals); vec_free(&invites); vec_free(&answers); vec_free(&untold);
    free(event);
    event = NULL;
    n_event = cap_event = cal_last = 0;
    dict_free(&by_uid); dict_free(&by_ejid);
    cal_version++;
}
