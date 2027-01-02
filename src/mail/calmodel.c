// Calendars and events: series with their changed days, invitations in letters,
// and what lies in a stretch of time.
#include "mail/model.h"
#include "mail/jmap_map.h"
#include "crypto/crypto.h"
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
typedef struct { int email; char method[16], head[16]; CalEvent *event; Vec(CalEvent *) days; int others, file; bool within, asked, slow; int lost; } Invite; // days: of the same series and the same organiser, that the letter names beside it. others: what else stands in that file. file: which one that is of those of the letter that may hold dates; within: of those that were in winmail.dat. head: the method that stands around the file, for one that says none itself. lost: 1: could not be read, 2: there is nothing to be read, or too much
static Vec(Invite *) invites;
static Invite *invite_for(int email) { for (int i = 0; i < invites.n; i++) if (invites.v[i]->email == email) return invites.v[i]; return NULL; }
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
    if (from && !c) return; // it was only to be changed, and is gone
    Calendar now = *t; // only what this change is about: the rest may have changed since, on another computer
    if (from) {
        const Calendar *f = from;
        if (str_eq(f->name, t->name)) now.name = c->name;
        if (f->color == t->color) now.color = c->color;
        if (f->visible == t->visible) now.visible = c->visible;
        now.readonly = c->readonly, now.may_share = c->may_share, now.shared = c->shared;
        if (f->is_default == t->is_default) now.is_default = c->is_default;
    }
    Op *o = op_new(OP_PUT, t->account);
    o->kind = xstrdup("Calendar");
    Calendar *n = kcal_copy(&now);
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
Calendar *model_calendar(int account, const char *jid) {
    for (int i = 0; i < cals.n; i++) if (cals.v[i]->account == account && str_eq(cals.v[i]->jid, jid)) { changed(); return cals.v[i]; }
    Calendar *c = xcalloc(1, sizeof *c);
    static const u32 INKS[] = {0xFF2C5F93, 0xFF23806B, 0xFFC8385A, 0xFFB9791F, 0xFF7B4A8E, 0xFF5E7A32}; // until the server says one: two accounts often have calendars of the same id
    *c = (Calendar){.id = cal_last + 1, .account = account, .jid = xstrdup(jid), .name = xstrdup(""), .visible = true, .color = INKS[((u32)account + (u32)hash_str(jid)) % COUNT(INKS)]};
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
    free(e->jid); free(e->uid); free(e->title); free(e->place); free(e->notes); free(e->url); free(e->zone); free(e->zone_odd); free(e->rrule); free(e->raw);
    vec_free(&e->exdates); vec_free(&e->alarms);
    guests_free(e);
    free(e);
}
static char *dup_or(const char *s) { return s ? xstrdup(s) : NULL; }
CalEvent *event_copy(const CalEvent *e) {
    CalEvent *n = xmalloc(sizeof *n);
    *n = *e;
    n->jid = dup_or(e->jid); n->uid = dup_or(e->uid); n->title = dup_or(e->title); n->place = dup_or(e->place); n->notes = dup_or(e->notes);
    n->url = dup_or(e->url); n->zone = dup_or(e->zone); n->zone_odd = dup_or(e->zone_odd); n->rrule = dup_or(e->rrule); n->raw = dup_or(e->raw);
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
static int event_in(int account, const char *uid);
static int day_alone(int account, const char *uid, i64 day);
static bool repeats(const CalEvent *e) { return e->rrule && *e->rrule; }
static int with_uid(const char *uid, int after);
static int account_of_event(const CalEvent *e) { Calendar *c = cal_get(e->calendar); return c ? c->account : 0; }
static const char *cal_jid(const CalEvent *e) { Calendar *c = cal_get(e->calendar); return c ? c->jid : ""; }
static const Guest *organiser(const CalEvent *e);
static const Guest *guest_of(const CalEvent *e, const char *email);
static bool same_mail(const Guest *a, const Guest *b) { return a && b ? str_ieq(a->email, b->email) : a == b; }
static bool one_answer(const CalEvent *a, const CalEvent *b) { return a->recurrence == b->recurrence && str_eq(a->uid, b->uid) && same_mail(organiser(a), organiser(b)); } // whoever answers one of them has answered the other
static CalEvent *master_of(const CalEvent *x) { // of an exception
    for (int i = 0; (i = with_uid(x->uid, i));) if (!event[i]->recurrence && event[i]->calendar == x->calendar) return event[i];
    return NULL;
}
// Who has this uid, one after the other as they stand in `event`: series, single days, and the same one in several calendars. A file brings thousands, and each asks more than once: for
// so long (uids.on) they are chained by their uid. Otherwise all are looked at, for the engine fills events in after they were made
static struct { bool on; Dict first, last; Ints next; } uids;
static int with_uid(const char *uid, int after) { // 0: no more
    const bool chained = uids.on && uid && *uid;
    int i = !chained ? after + 1 : after ? uids.next.v[after] : dict_get(&uids.first, jid_hash(0, uid));
    for (; i && i < n_event; i = chained ? uids.next.v[i] : i + 1) if (event[i] && str_eq(event[i]->uid, uid)) return i;
    return 0;
}
static void uids_add(int id, const char *uid) {
    while (uids.next.n < n_event) vec_push(&uids.next, 0);
    const u64 h = jid_hash(0, uid);
    const int last = dict_get(&uids.last, h);
    if (last >= id) return; // changed, and in there already
    if (last) uids.next.v[last] = id; else dict_set(&uids.first, h, id);
    dict_set(&uids.last, h, id);
}
static void uids_begin(void) {
    uids.on = true;
    for (int i = 1; i < n_event; i++) if (event[i] && event[i]->uid) uids_add(i, event[i]->uid);
}
static bool uids_kept(int n) { // for as long as n of them are only looked at. True: whoever asked ends it
    if (uids.on || !n) return false;
    uids_begin();
    return true;
}
static void uids_end(void) { uids.on = false; dict_free(&uids.first); dict_free(&uids.last); vec_free(&uids.next); }
static void index_event(const CalEvent *e, bool on) {
    if (on && uids.on && e->uid) uids_add(e->id, e->uid);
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
    for (int i = 0; (i = with_uid(uid, i));) if (!event[i]->recurrence) { dict_set(&by_uid, jid_hash(0, uid), i); return i; }
    return 0;
}
static int day_alone(int account, const char *uid, i64 day) { // of a series that is not here: we were asked for that day only. day 0: any
    for (int i = 0; uid && *uid && (i = with_uid(uid, i));)
        if (event[i]->recurrence && (!day || event[i]->recurrence == day) && account_of_event(event[i]) == account && !master_of(event[i])) return i;
    return 0;
}
static int event_in(int account, const char *uid) { // the same one may lie in the calendars of two of our accounts; and in two of one, where that which we may write to counts
    int id = event_find_uid(uid), closed = 0;
    if (id && account_of_event(event[id]) == account) { if (!cal_get(event[id]->calendar)->readonly) return id; closed = id; }
    for (int i = 0; id && (i = with_uid(uid, i));) if (!event[i]->recurrence && account_of_event(event[i]) == account) { if (!cal_get(event[i]->calendar)->readonly) return i; if (!closed) closed = i; }
    return closed;
}

// ── Who is invited ──────────────────────────────────────────────
static const char *speaks; // while an answer is given: the address of ours that the card shows. Nobody else of us answers then, whoever else is a guest
static const Guest *guest_in(const CalEvent *e, int account) { // one of its guests who is us there; who has answered already comes first
    const Guest *first = NULL;
    if (speaks && me_in_account(account, speaks)) return guest_of(e, speaks);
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
int event_my_answer(const CalEvent *saved, const CalEvent *shown) {
    const Guest *me = event_me(shown), *there = me ? guest_of(saved, me->email) : NULL;
    if (there && event_me(saved) == there) { // where the calendar cannot say it
        const int said = event_day_said(saved, shown->recurrence);
        if (said >= 0) return said;
    }
    return !me ? saved->my_status : there ? there->status : 0;
}
const Guest *event_me(const CalEvent *e) { return guest_in(e, account_of_guest(e)); }
static const Guest *organiser(const CalEvent *e) {
    for (int i = 0; i < e->guests.n; i++) if (e->guests.v[i].organizer) return &e->guests.v[i];
    return NULL;
}
const Guest *event_organiser(const CalEvent *e) { return organiser(e); }
bool event_foreign(const CalEvent *e) {
    const Guest *o = organiser(e);
    return o && !me_in_account(account_of_guest(e), o->email);
}
int event_find(int account, const char *uid, i64 day) {
    int id = uid && *uid ? event_in(account, uid) : 0;
    CalEvent *x = id && day ? exception_at(event[id], day) : NULL;
    return x ? x->id : id || !day ? id : day_alone(account, uid, day);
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
void event_organise(CalEvent *e) { event_organise_as(e, NULL); }
void event_organise_as(CalEvent *e, const char *email) {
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
    if (!email || !me_in_account(account, email)) email = a->email;
    const char *name = a->name;
    for (int i = 0; i < a->identities.n; i++) if (str_ieq(a->identities.v[i].email, email) && a->identities.v[i].name && *a->identities.v[i].name) name = a->identities.v[i].name;
    vec_push(&e->guests, ((Guest){.name = xstrdup(name && !str_ieq(name, email) ? name : ""), .email = xstrdup(email), .status = 1, .organizer = true}));
    for (int i = e->guests.n - 1; i > 0; i--) { Guest g = e->guests.v[i]; e->guests.v[i] = e->guests.v[i - 1]; e->guests.v[i - 1] = g; }
    e->my_status = 1;
}
static bool has_day(const CalEvent *e, i64 day) { // by its rule, also when it has been deleted since
    CalEvent whole = *e;
    i64 t;
    memset(&whole.exdates, 0, sizeof whole.exdates);
    return rrule_expand(&whole, day, day + 1, &t, 1) == 1;
}
// Exchange names a day of a series by its midnight, whenever that begins. With the series in the same file it is known which one is meant (ics.c); of a day that comes alone only the calendar knows it
static void day_of_series(CalEvent *e, int account) {
    const CalEvent *is = e->recurrence ? event_get(event_in(account, e->uid)) : NULL;
    if (!is || !repeats(is) || exception_at(is, e->recurrence) || has_day(is, e->recurrence)) return;
    const char *const in[] = {e->zone, is->zone};
    CalEvent whole = *is;
    whole.exdates.n = 0;
    for (int i = 0; i < COUNT(in); i++) {
        int d[6];
        i64 t[2];
        zone_from_utc(in[i], e->recurrence, d);
        if (d[3] || d[4] || d[5]) continue;
        const char *zone = is->all_day ? "UTC" : in[i];
        const i64 from = zone_to_utc(zone, d[0], d[1], d[2], 0, 0, 0);
        if (rrule_expand(&whole, from, zone_to_utc(zone, d[0], d[1], d[2] + 1, 0, 0, 0), t, 2) != 1) continue;
        e->recurrence = t[0];
        return;
    }
}
int event_known(const CalEvent *e) {
    if (e->id) return e->id;
    int account = account_of_guest(e), id = event_in(account, e->uid);
    if (!e->recurrence) return id;
    if (!id) return day_alone(account, e->uid, e->recurrence);
    CalEvent *day = exception_at(event[id], e->recurrence);
    return day ? day->id : has_day(event[id], e->recurrence) ? id : 0; // of a series that has no such day nothing is known of it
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
    char *base = engine_moved_from(here, o->kind, old->jid, there); // asked first: then it is not on its way any more
    char *was = engine_move_back(here, o->kind, old->jid, there), *raw = was ? engine_object(there, o->kind, was) : engine_object_goes(here, o->kind, old->jid), *patch;
    Arena a = {0};
    CalEvent known = {0};
    if (was) {
        // Held against what set out, and not against what lies there by now: another computer may have written into it, and its words would be written over
        const Json *j = base || raw ? json_parse(&a, base ? base : raw, strlen(base ? base : raw)) : NULL;
        patch = event_to_json(n, j && jmap_event_from_json(j, &known, NULL, NULL) ? &known : old, cal_jid(n));
        op_id(o, &o->jids, &o->n, there, was);
        free(n->jid);
        n->jid = xstrdup(was);
        o->json = patch;
    } else {
        CalEvent bare = *old; // its deleted days are told anew, its changed ones come after it
        memset(&bare.exdates, 0, sizeof bare.exdates);
        patch = event_to_json(n, raw ? &bare : NULL, cal_jid(n));
        o->json = object_moved_json(raw, patch, old, n);
        free(patch);
        o->temp = temp_next();
        op_moves(o, here, old->jid);
        free(n->jid);
        n->jid = temp_ref(o->temp);
    }
    event_clear(&known);
    arena_free(&a);
    free(was); free(raw); free(base);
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
// One that was deleted comes back: with all that the server had of it, also what is not shown here, and under a higher number than its guests have heard. An
// invitation that begins again at 0 is older to them than the letter that called it off, and they would leave it at that
static char *event_again_json(CalEvent *n, bool theirs) {
    Arena a = {0};
    CalEvent known = {0};
    const Json *j = json_parse(&a, n->raw, strlen(n->raw));
    char *json = NULL;
    if (j && jmap_event_from_json(j, &known, NULL, NULL)) {
        if (!theirs) n->sequence = MAX(n->sequence, known.sequence) + 2; // the letter that called it off had one more than the server had (981)
        CalEvent bare = known; // its deleted days are told anew, its changed ones come after it
        memset(&bare.exdates, 0, sizeof bare.exdates);
        char *patch = event_to_json(n, &bare, cal_jid(n));
        json_version(&patch, 1, &(CalEvent){.sequence = n->sequence, .stamp = theirs ? n->stamp : 0}, NULL);
        json = object_moved_json(n->raw, patch, &known, n);
        free(patch);
    }
    event_clear(&known);
    arena_free(&a);
    return json;
}
static bool same_or_none(const char *a, const char *b) { return str_eq(a ? a : "", b ? b : ""); }
static bool has_time(const CalEvent *e, i64 t) { for (int i = 0; i < e->exdates.n; i++) if (e->exdates.v[i] == t) return true; return false; }
static const Guest *guest_of(const CalEvent *e, const char *email) { for (int i = 0; i < e->guests.n; i++) if (str_ieq(e->guests.v[i].email, email)) return &e->guests.v[i]; return NULL; }
// Nothing that a guest hears of: the servers write about these, and are not asked to for anything else. About the link and the zone they do since something is said along with them (702, see
// jmap_link_told). A rule and a list come back from the server in other words and another order; and a day has the zone of its series
static bool same_for_guests(const CalEvent *a, const CalEvent *b) {
    bool same = same_or_none(a->title, b->title) && same_or_none(a->place, b->place) && same_or_none(a->notes, b->notes) && a->start == b->start && a->end == b->end
             && a->all_day == b->all_day && a->cancelled == b->cancelled && a->exdates.n == b->exdates.n && a->guests.n == b->guests.n && rrule_same(a, b);
    same = same && same_or_none(a->url, b->url) && (a->recurrence || b->recurrence || same_or_none(a->zone, b->zone));
    for (int i = 0; same && i < a->exdates.n; i++) same = has_time(b, a->exdates.v[i]);
    for (int i = 0; same && i < a->guests.n; i++) { const Guest *g = guest_of(b, a->guests.v[i].email); same = g && a->guests.v[i].optional == g->optional && a->guests.v[i].organizer == g->organizer; }
    return same;
}
static Vec(int) untold; // what came out of a file in this run, or was put here without a word: nobody was asked by it, and nobody has to be told that it is gone again
static int untold_at(int id) { for (int i = 0; i < untold.n; i++) if (untold.v[i] == id) return i; return -1; }

// ── What a gesture does, and who hears of it ────────────────────
// Each change of events, its Undo and its Redo is first a list of steps: which event becomes what. Who gets a letter is read from this list and from
// nowhere else: for the question before it (event_save_hears, event_delete_hears, act_hears) and for the orders (kev_put), so that the two cannot differ
typedef struct {
    int id;
    const CalEvent *was, *is;   // NULL: it is new, it goes
    bool quiet;                 // done without a word: see act_quiet
    Hears left, hears;          // of the series that it was in, and of the one it is in now
} Step;
typedef Vec(Step) Steps;
static const Steps *now_done;   // the list that is being carried out
static int step_of(const Steps *p, int id) { for (int i = 0; i < p->n; i++) if (p->v[i].id == id) return i; return -1; }
static bool one_series(const CalEvent *a, const CalEvent *b) { return a->calendar == b->calendar && str_eq(a->uid, b->uid); }
static const CalEvent *head_of(const Steps *p, const CalEvent *e, bool after) { // the series of a changed day; e itself if it is none
    if (!e || !e->recurrence) return e;
    for (int i = 0; i < p->n; i++) { const CalEvent *h = after ? p->v[i].is : p->v[i].was; if (h && !h->recurrence && one_series(h, e)) return h; }
    for (int i = 1; i < n_event; i++) if (event[i] && !event[i]->recurrence && one_series(event[i], e) && step_of(p, i) < 0) return event[i];
    return e;
}
typedef struct { int id; const CalEvent *was, *is; } Whole; // the same thing on the server, before and after
static Whole whole_of(const Steps *p, const CalEvent *head, bool after) {
    for (int i = 0; i < p->n; i++) if ((after ? p->v[i].is : p->v[i].was) == head) return (Whole){p->v[i].id, p->v[i].was, p->v[i].is};
    return (Whole){head->id, head, head};
}
static CalEvent plain_day(const CalEvent *head, i64 day) { // borrows what it holds
    CalEvent e = *head;
    e.start = day; e.end = day + head->end - head->start;
    e.rrule = NULL;
    memset(&e.exdates, 0, sizeof e.exdates);
    return e;
}
static bool coming(const CalEvent *e) { return e->my_status == 1 || e->my_status == 3; }
// Who has said no is left in peace by both kinds of Stalwart, whatever becomes of it, until he is asked anew (983). That is for the words only: he may have said yes since, and we do not know
// it yet, so the order is given all the same
static bool any_told(const CalEvent *e, bool words) {
    const int account = account_of_guest(e);
    for (int i = 0; i < e->guests.n; i++) if (!(words && e->guests.v[i].status == 2) && !me_in_account(account, e->guests.v[i].email)) return true;
    return false;
}
// Whether that server writes about a day that goes only to who was asked to it. Stalwart 1 does; 0.15 tells all of them which days there are (1095)
static bool told_by_day(const CalEvent *e) {
    static struct { int id; u64 at; bool is; } last; // it is asked in every frame of a form
    if (e->id && last.id == e->id && last.at == cal_version) return last.is;
    char *raw = e->jid ? engine_object(account_of_event(e), "CalendarEvent", e->jid) : NULL;
    if (!raw) return false;
    Arena a = {0};
    const bool is = json_get(json_parse(&a, raw, strlen(raw)), "version") != NULL;
    arena_free(&a);
    free(raw);
    last.id = e->id, last.at = cal_version, last.is = is;
    return is;
}
static const CalEvent *in_steps(const Steps *p, const CalEvent *series, i64 day) { // that day, if it is among them itself
    for (int i = 0; i < p->n; i++) for (int k = 0; k < 2; k++) { const CalEvent *x = k ? p->v[i].is : p->v[i].was; if (x && x->recurrence == day && one_series(x, series)) return x; }
    return NULL;
}
static bool days_of_nobody(const Steps *p, const CalEvent *a, const CalEvent *b) { // is nobody asked to any of the days that go or come back between the two
    for (int k = 0; k < 2; k++)
        for (int i = 0; i < (k ? b : a)->exdates.n; i++) {
            const i64 day = (k ? b : a)->exdates.v[i];
            const CalEvent *x = has_time(k ? a : b, day) ? NULL : in_steps(p, a, day);
            if (!has_time(k ? a : b, day) && event_others(x ? x : a)) return false;
        }
    return true;
}
static Hears heard(const Steps *p, const Ints *days, Whole w, bool words) { // days: all changed days there are
    const CalEvent *a = w.was, *b = w.is, *any = b ? b : a;
    const Account *in = account_of(account_of_event(any));
    if ((in && in->parent) || (a && b && account_of_event(a) != account_of_event(b))) return HEARS_NOBODY;
    if (event_foreign(any)) { // who has said yes and deletes it, or one day of it, is taken off the list, and the organiser gets to know. Nobody hears that all later ones are gone: both kinds of Stalwart say nothing then
        if (!a || !event_me(a) || untold_at(w.id) >= 0 || last_end(a) <= clock_now()) return HEARS_NOBODY;
        bool out = !b && coming(a);
        for (int i = 0; !b && i < days->n; i++) out |= one_series(event[days->v[i]], a) && coming(event[days->v[i]]);
        for (int i = 0; b && a->start == b->start && a->all_day == b->all_day && rrule_same(a, b) && i < b->exdates.n; i++) {
            if (has_time(a, b->exdates.v[i])) continue;
            const CalEvent *day = a;
            for (int k = 0; k < days->n; k++) if (one_series(event[days->v[k]], a) && event[days->v[k]]->recurrence == b->exdates.v[i]) day = event[days->v[k]];
            out |= coming(day);
        }
        return out ? HEARS_ORGANISER : HEARS_NOBODY;
    }
    // Guests whom nobody has asked are told nothing: some servers would write to them all the same. Nor is one that is over anybody's news
    if ((!organiser(any) && !(a && organiser(a))) || event_tells(any) != TELLS || ((!a || !b) && untold_at(w.id) >= 0)) return HEARS_NOBODY;
    const bool whole = !a || !b || !same_for_guests(a, b); // else single days are all there is to tell, and only those hear of it who are asked to them (1086)
    // Days that go, and nothing else: who has said no to such a day hears nothing of it, whatever he has said to the others, nor who was not asked to it
    CalEvent but = b ? *b : (CalEvent){0};
    if (a) but.exdates.v = a->exdates.v, but.exdates.n = a->exdates.n;
    if (whole && a && b && same_for_guests(a, &but) && days_of_nobody(p, a, b)) return HEARS_NOBODY; // the others are not asked to them, and would get a letter that tells them nothing
    const bool by_day = !words || !whole || told_by_day(any), only_days = words && whole && by_day && a && b && b->exdates.n > a->exdates.n && same_for_guests(a, &but);
    bool others = whole && !only_days && (a ? any_told(any, words) || any_told(a, words) : event_others(b)), news = whole;
    for (int i = 0; only_days && i < b->exdates.n && !others; i++) others = !has_time(a, b->exdates.v[i]) && !in_steps(p, a, b->exdates.v[i]) && any_told(a, words);
    for (int i = 0; i < days->n && whole && !only_days && !others; i++) { // some may be asked for one day only; who is asked to all of them has said no to them there, or not
        const CalEvent *x = event[days->v[i]];
        if (!one_series(x, a ? a : b)) continue;
        CalEvent alone = *x;
        memset(&alone.guests, 0, sizeof alone.guests);
        for (int k = 0; k < x->guests.n; k++) if (!by_day || !guest_of(a ? a : b, x->guests.v[k].email)) vec_push(&alone.guests, x->guests.v[k]);
        others = any_told(&alone, words);
        vec_free(&alone.guests);
    }
    for (int i = 0; i < p->n; i++) {
        const Step *s = &p->v[i];
        const CalEvent *x = a && s->was && s->was->recurrence && one_series(s->was, a) ? s->was : NULL, *y = b && s->is && s->is->recurrence && one_series(s->is, b) ? s->is : NULL;
        if (!x && !y) continue;
        others |= any_told(x ? x : a ? a : y, words) || (!(only_days && !y) && any_told(y ? y : b ? b : x, words));
        if (news) continue;
        const i64 day = x ? x->recurrence : y->recurrence;
        const CalEvent before = plain_day(a, day), then = plain_day(b, day);
        news = (!x && !has_day(a, day)) || (!y && !has_day(b, day)) || (x && y && x->recurrence != y->recurrence) || !same_for_guests(x ? x : &before, y ? y : &then);
    }
    return others && news ? HEARS_GUESTS : HEARS_NOBODY;
}
static void steps_weigh(Steps *p, bool words) { // words: for what is said, else for what is done
    Ints days = {0};
    bool all_quiet = true;
    for (int i = 0; i < p->n; i++) all_quiet &= p->v[i].quiet;
    if (all_quiet) return;
    for (int i = 1; i < n_event; i++) if (event[i] && event[i]->recurrence) vec_push(&days, i);
    for (int i = 0; i < p->n; i++) {
        Step *s = &p->v[i];
        s->left = s->hears = HEARS_NOBODY;
        if (s->quiet) continue;
        if (s->was) s->left = heard(p, &days, whole_of(p, head_of(p, s->was, false), false), words);
        s->hears = s->is ? heard(p, &days, whole_of(p, head_of(p, s->is, true), true), words) : s->left;
    }
    vec_free(&days);
}
static void step(Steps *p, int id, CalEvent *is) { vec_push(p, ((Step){.id = id, .was = event_get(id), .is = is, .quiet = act_quiet})); }
static int step_new(const Steps *p) { int id = MAX(n_event, 1); for (int i = 0; i < p->n; i++) id = MAX(id, p->v[i].id + 1); return id; }
static void steps_free(Steps *p) { for (int i = 0; i < p->n; i++) event_free((CalEvent *)p->v[i].is); vec_free(p); }
static bool event_day(const CalEvent *e) { return e && e->recurrence; }
// Who is taken out of the series (a, then b) and stays asked to one day of it (x, then y), as by Undo. The server would write both to him at once and under one number, and whoever reads the
// cancellation last has lost that day as well. So he goes from both first, and is asked to that day after it (1088)
static bool asked_after(const CalEvent *a, const CalEvent *b, const CalEvent *x, const CalEvent *y, const Guest *g) {
    const Guest *in = guest_of(a, g->email), *at = guest_of(x, g->email);
    return a != x && b != y && in && at && !g->organizer && in->status != 2 && at->status != 2 && !guest_of(b, g->email) && guest_of(y, g->email);
}
// A meeting that the server makes invites only those who have not answered: it takes it that the others know of it. But of one that was called off and comes back they have heard the
// opposite, and of a series that is split off nothing; and Stalwart 0.15 does the same with one day that becomes different from the others. So each of them is asked, and nobody stands
// there with a yes that belongs to something else
static void asked_anew(Steps *p) {
    for (int i = 0; i < p->n; i++) {
        const Step *s = &p->v[i];
        if (!s->is || s->hears != HEARS_GUESTS) continue;
        const CalEvent *b = head_of(p, s->is, true), *a = s->was ? head_of(p, s->was, false) : NULL;
        CalEvent *e = (CalEvent *)s->is; // ours, like all of them
        for (int k = 0; a && k < e->guests.n; k++) if (asked_after(a, b, s->was, e, &e->guests.v[k])) e->guests.v[k].status = 0;
        if (event_get(whole_of(p, b, true).id) && (s->was || !event_day(s->is))) continue;
        for (int k = 0; k < e->guests.n; k++) if (!e->guests.v[k].organizer) e->guests.v[k].status = 0;
    }
}
// When the last guest is taken out, whoever has asked him stays: both kinds of Stalwart write to nobody any more when an event that had lost its organiser gets guests
// again, by hand, by Undo or by Redo, and the button says that they do (980)
static void organiser_stays(Steps *p) {
    for (int i = 0; i < p->n; i++) {
        const CalEvent *is = p->v[i].is, *was = p->v[i].was ? p->v[i].was : event_day(is) ? head_of(p, is, false) : NULL; // a day that was like all others until now
        const Guest *o = was && is && !event_foreign(was) && (!p->v[i].was || was->recurrence == is->recurrence) && account_of_event(was) == account_of_event(is) ? organiser(was) : NULL;
        if (o && !is->guests.n) vec_push(&((CalEvent *)is)->guests, ((Guest){.name = dup_or(o->name), .email = dup_or(o->email), .status = o->status, .organizer = true}));
    }
}
static void steps_ready(Steps *p) { const bool chained = uids_kept(p->n); steps_weigh(p, false); organiser_stays(p); asked_anew(p); if (chained) uids_end(); } // the last that is changed on them: what is said is weighed by this very list, too (1092)
static Hears steps_heard(Steps *p) {
    steps_ready(p);
    steps_weigh(p, true);
    Hears who = HEARS_NOBODY;
    for (int i = 0; i < p->n && !who; i++) who = p->v[i].left ? p->v[i].left : p->v[i].hears;
    return who;
}
static void days_out_noted(const Steps *p);
static void delete_steps(Steps *p, int id, int scope, i64 occurrence);
static void steps_do(Steps *p) { // the series before its days
    steps_ready(p);
    for (int i = 0; i < p->n; i++) {
        const CalEvent *day = p->v[i].is, *all = !p->v[i].was && event_day(day) ? head_of(p, day, false) : NULL;
        for (int k = 0; all && all != day && k < day->guests.n; k++) { const Guest *g = guest_of(all, day->guests.v[k].email); if (g) day->guests.v[k].said = (u8)(1 + g->status); }
    }
    now_done = p;
    for (int days = 0; days < 2; days++)
        for (int i = 0; i < p->n; i++) if (event_day(p->v[i].is ? p->v[i].is : p->v[i].was) == days) change(K_EVENT, p->v[i].id, p->v[i].is);
    now_done = NULL;
    days_out_noted(p);
}

// ── Undo and Redo ───────────────────────────────────────────────
// An action knows what each event was before and after it. Others may have changed the same event since: a guest has answered, another computer has moved it. So only
// the difference is carried over. One that was only changed and is gone since stays gone, or it would be made again, and its guests asked once more
static void kev_put(int id, const void *from, const void *to);
typedef struct { int id; const CalEvent *from, *to; bool quiet; } Turn;
static Vec(Turn) turns;
static Ints coming_cals; // calendars that the same action brings back
static Steps undone_now;
static bool taking_back;
static int events_gone;
static bool alarms_alike(const CalEvent *a, const CalEvent *b);
static bool guests_alike(const CalEvent *a, const CalEvent *b);
static void guests_carried(CalEvent *n, const CalEvent *a, const CalEvent *b, bool moved) { // who was added or taken out, and what was changed of one; what they have answered since is theirs
    // moved: our own event goes to another time with it. Who has answered since a, has said it to a time that it is not at any more, and is asked anew (872)
    for (int i = n->guests.n; i-- > 0;) {
        Guest *g = &n->guests.v[i];
        const Guest *x = guest_of(a, g->email), *y = guest_of(b, g->email);
        if (x && !y) { free(g->name); free(g->email); vec_del(&n->guests, i); continue; }
        if (!x && moved && !g->organizer) g->status = 0;
        if (!x || !y) continue;
        if (!same_or_none(x->name, y->name)) set_str(&g->name, y->name);
        if (x->status != y->status || moved) g->status = g->status == x->status ? y->status : moved ? 0 : g->status;
        if (moved && g->status == 2 && !g->organizer) g->status = 0; // his no belongs to this time, but he has been asked to another one since, and the server would not tell him that it is off (1081)
        if (x->optional != y->optional) g->optional = y->optional;
        if (x->organizer != y->organizer) g->organizer = y->organizer;
    }
    for (int i = 0; i < b->guests.n; i++) {
        const Guest *y = &b->guests.v[i];
        if (!guest_of(a, y->email) && !guest_of(n, y->email)) vec_push(&n->guests, ((Guest){dup_or(y->name), dup_or(y->email), y->status, y->organizer, y->optional}));
    }
}
typedef Vec(i64) Dates;
static bool in_dates(const Dates *v, i64 t) { for (int i = 0; i < v->n; i++) if (v->v[i] == t) return true; return false; }
// Dates of a series, told by where they lie in each: all of them may have moved since, or move now. A time that there is not in the night when the clocks go forward is put an hour on, and
// from there the way back leads to another time: so two dates are one if either way leads from this to that (954)
static const i64 *same_date(const CalEvent *a, i64 t, const CalEvent *b, const Dates *of_b) {
    for (int i = 0; i < of_b->n; i++) if (event_shifted(b, b->start, a, a->start, of_b->v[i]) == t) return &of_b->v[i];
    for (int i = 0; i < of_b->n; i++) if (event_shifted(a, a->start, b, b->start, t) == of_b->v[i]) return &of_b->v[i];
    return NULL;
}
static void dates_carried(const CalEvent *now, const CalEvent *a, const CalEvent *b, const CalEvent *n, const Dates *of_now, const Dates *of_a, const Dates *of_b, Dates *out) {
    for (int i = 0; i < of_now->n; i++) {
        const i64 t = of_now->v[i], *was = same_date(now, t, a, of_a), *is = was ? same_date(a, *was, b, of_b) : NULL;
        const i64 to = is ? event_shifted(b, b->start, n, n->start, *is) : event_shifted(now, now->start, n, n->start, t);
        if ((!was || is) && !in_dates(out, to)) vec_push(out, to);
    }
    for (int i = 0; i < of_b->n; i++) {
        const i64 t = event_shifted(b, b->start, n, n->start, of_b->v[i]);
        if (!same_date(b, of_b->v[i], a, of_a) && !in_dates(out, t)) vec_push(out, t);
    }
}
static char *rule_apart(const CalEvent *e, Dates *single) { // the rule, NULL: none; and the single dates beside it that have not been deleted. The server writes a deleted one and a changed one otherwise than we do
    Buf b = {0};
    for (const char *s = e->rrule ? e->rrule : ""; *s; s += strcspn(s, "\n"), s += *s == '\n') {
        const char *end = s + strcspn(s, "\n");
        if (!str_istarts(s, "RDATE:")) { buf_fmt(&b, "%s%.*s", b.n ? "\n" : "", (int)(end - s), s); continue; }
        for (const char *d = s + 6; d < end; d += strcspn(d, ",\n") + 1) {
            int o[6] = {0};
            if (sscanf(d, "%4d%2d%2dT%2d%2d%2d", o, o + 1, o + 2, o + 3, o + 4, o + 5) < 3) continue;
            const i64 t = zone_to_utc("UTC", o[0], o[1], o[2], o[3], o[4], o[5]);
            if (!has_time(e, t) && !in_dates(single, t)) vec_push(single, t);
        }
    }
    return b.p;
}
static char *rule_joined(const char *rule, const Dates *all) { // the other way round
    Buf out = {0};
    if (rule) buf_str(&out, rule);
    for (int i = 0; i < all->n; i++) {
        char t[24];
        time_iso(t, all->v[i]);
        buf_fmt(&out, "%s%.4s%.2s%.2sT%.2s%.2s%.2sZ", i ? "," : out.n ? "\nRDATE:" : "RDATE:", t, t + 5, t + 8, t + 11, t + 14, t + 17);
    }
    return out.p;
}
static void clock_once(CalEvent *e) { // the server is told what the clock shows. In the hour that comes twice that is the first one, so it is shown so at once, and not only after the next sync (804)
    if (e->all_day) return;
    const i64 at = event_unwall(e, event_wall(e, e->start));
    e->end += at - e->start, e->start = at;
    for (int i = 0; i < e->exdates.n; i++) e->exdates.v[i] = event_unwall(e, event_wall(e, e->exdates.v[i]));
    if (e->recurrence || !str_ifind(e->rrule, "RDATE:")) return;
    Dates v = {0}, all = {0};
    char *rule = rule_apart(e, &v);
    for (int i = 0; i < v.n; i++) { const i64 t = event_unwall(e, event_wall(e, v.v[i])); if (!in_dates(&all, t)) vec_push(&all, t); }
    if (all.n) free(e->rrule), e->rrule = rule_joined(rule, &all);
    free(rule);
    vec_free(&v); vec_free(&all);
}
static void rule_carried(const CalEvent *now, const CalEvent *a, const CalEvent *b, CalEvent *n) {
    Dates of_now = {0}, of_a = {0}, of_b = {0}, all = {0};
    CalEvent x = *a, y = *b;
    char *mine = rule_apart(now, &of_now);
    x.rrule = rule_apart(a, &of_a), y.rrule = rule_apart(b, &of_b);
    dates_carried(now, a, b, n, &of_now, &of_a, &of_b, &all);
    for (int i = 0; i < of_b.n; i++) { // one that the rule gives as well, where the series lies now, is not told by the server: it is there all the same
        const i64 s = event_shifted(b, b->start, a, a->start, of_b.v[i]), at = event_shifted(a, a->start, now, now->start, s), t = event_shifted(b, b->start, n, n->start, of_b.v[i]);
        if (in_dates(&of_a, s) && !in_dates(&of_now, at) && has_day(now, at) && !has_time(now, at) && !in_dates(&all, t)) vec_push(&all, t);
    }
    const char *rule = rrule_same(&x, &y) ? mine : y.rrule;
    free(n->rrule);
    n->rrule = rule_joined(rule, &all);
    free(mine), free(x.rrule), free(y.rrule);
    vec_free(&of_now); vec_free(&of_a); vec_free(&of_b); vec_free(&all);
}
static CalEvent *event_carried(const CalEvent *now, const CalEvent *a, const CalEvent *b) { // now, with what is different between a and b
    CalEvent *n = event_copy(now);
    char *const *const x[] = {&a->title, &a->place, &a->notes, &a->url}, *const *const y[] = {&b->title, &b->place, &b->notes, &b->url};
    char **const z[] = {&n->title, &n->place, &n->notes, &n->url};
    for (int i = 0; i < COUNT(z); i++) if (!same_or_none(*x[i], *y[i])) set_str(z[i], *y[i]);
    if (a->all_day != b->all_day || !same_or_none(a->zone, b->zone)) { n->all_day = b->all_day; set_str(&n->zone, b->zone); n->start = b->start; n->end = b->end; }
    else if (a->start != b->start) { const i64 len = a->end - a->start == b->end - b->start ? now->end - now->start : b->end - b->start; n->start = b->start; n->end = n->start + len; }
    else if (a->end != b->end) n->end = n->start + b->end - b->start;
    n->end = MAX(n->end, n->start);
    if (a->recurrence != b->recurrence) n->recurrence = b->recurrence;
    if (!same_or_none(a->uid, b->uid)) set_str(&n->uid, b->uid); // a changed day goes back to the series that it was of
    rule_carried(now, a, b, n);
    Dates gone = {0};
#define GONE(e) (&(Dates){.v = (e)->exdates.v, .n = (e)->exdates.n, .cap = (e)->exdates.cap})
    dates_carried(now, a, b, n, GONE(now), GONE(a), GONE(b), &gone);
#undef GONE
    n->exdates.n = 0;
    for (int i = 0; i < gone.n; i++) vec_push(&n->exdates, gone.v[i]);
    vec_free(&gone);
    guests_carried(n, a, b, !event_foreign(now) && (n->start != now->start || n->end - n->start != now->end - now->start));
    if (!alarms_alike(a, b)) { n->alarms.n = 0; for (int i = 0; i < b->alarms.n; i++) vec_push(&n->alarms, b->alarms.v[i]); }
    if (a->busy != b->busy) n->busy = b->busy;
    if (a->cancelled != b->cancelled) n->cancelled = b->cancelled;
    if (a->my_status != b->my_status) n->my_status = b->my_status;
    if (a->calendar != b->calendar && cal_get(b->calendar)) n->calendar = b->calendar;
    if (a->sequence != b->sequence && event_foreign(b)) n->sequence = b->sequence; // our own are counted on
    if (a->stamp != b->stamp) n->stamp = b->stamp;
    return n;
}
CalEvent *event_meanwhile(const CalEvent *was, const CalEvent *is, i64 *occurrence) {
    const CalEvent *now = event_get(is->id);
    if (!now) return NULL;
    CalEvent a = *was, n = *now; // they borrow
    if (*occurrence && !was->recurrence) { // is has the times of that one
        const i64 day = has_day(now, *occurrence) ? *occurrence : event_shifted(was, was->start, now, now->start, *occurrence);
        if (!has_day(now, day) || has_time(now, day)) return NULL;
        a.start = *occurrence, a.end = a.start + was->end - was->start;
        n.start = day, n.end = day + now->end - now->start;
        *occurrence = day;
    }
    CalEvent *e = event_carried(&n, &a, is);
    if (rrule_same(was, is)) set_str(&e->rrule, now->rrule); // event_save moves the rule and the deleted days along
    e->exdates.n = 0;
    for (int i = 0; i < now->exdates.n; i++) vec_push(&e->exdates, now->exdates.v[i]);
    return e;
}
static Dict turn_of; // by the event, its place in turns, counted from 1
static void turns_end(void) { steps_free(&undone_now); turns.n = coming_cals.n = 0; events_gone = 0; dict_free(&turn_of); }
void events_begin(bool back) { turns_end(); taking_back = back; }
void events_calendar(int id) { vec_push(&coming_cals, id); }
void events_turn(int id, const CalEvent *from, const CalEvent *to, bool quiet) { // in the order in which it was done, also for Undo
    const int at = dict_get(&turn_of, dict_of(id));
    if (at) { // changed twice by the same action: from the last to the first, or the other way round
        Turn *t = &turns.v[at - 1];
        if (taking_back) t->from = from; else t->to = to;
        t->quiet &= quiet;
        return;
    }
    vec_push(&turns, ((Turn){id, from, to, quiet}));
    dict_set(&turn_of, dict_of(id), turns.n);
}
static bool in_series(const CalEvent *e) { return e->recurrence && e->jid && strchr(e->jid, '/'); } // when it was kept. Else we were asked for that day alone
static bool finds_place(const CalEvent *e) { // of one that comes back: its calendar, and of a day its series
    if (!cal_get(e->calendar) && !ints_has(coming_cals.v, coming_cals.n, e->calendar)) return false;
    if (!in_series(e)) return true;
    for (int i = 0; i < turns.n; i++) if (turns.v[i].to && !turns.v[i].to->recurrence && one_series(turns.v[i].to, e) && (!turns.v[i].from || event_get(turns.v[i].id))) return true;
    const CalEvent *s = master_of(e);
    return s && step_of(&undone_now, s->id) < 0;
}
static void day_follows(CalEvent *x, const CalEvent *old, const CalEvent *t, i64 was, i64 is);
static void another_time(CalEvent *e, const CalEvent *was);
static int turn_id(const Turn *t) { // one that was deleted here and is there again, as another computer has it, came under a number of its own: that is the one it is about (1090)
    const CalEvent *e = t->from ? t->from : t->to;
    const int id = event_get(t->id) || !e ? 0 : event_find(account_of_event(e), e->uid, e->recurrence);
    return id && event[id]->recurrence == e->recurrence ? id : t->id;
}
int events_ready(void) { // how many there are to change; what others have done since is taken in
    steps_free(&undone_now);
    events_gone = 0;
    const bool chained = uids_kept(turns.n);
    for (int i = 0; i < turns.n; i++) {
        Turn *t = &turns.v[i];
        const int id = t->id;
        t->id = turn_id(t);
        const CalEvent *now = event_get(t->id);
        if ((!t->from && !t->to) || (!t->to && !now) || (!t->from && taking_back && t->id != id)) continue; // the last: it is back already
        if (t->to && !now && (t->from || !finds_place(t->to))) { events_gone++; continue; }
        CalEvent *is = !t->to ? NULL : now && t->from ? event_carried(now, t->from, t->to) : event_copy(t->to);
        vec_push(&undone_now, ((Step){.id = t->id, .was = now, .is = is, .quiet = t->quiet}));
    }
    Ints days = {0}; // all changed days there are: few, and each series asks
    for (int k = 1; k < n_event; k++) if (event_day(event[k])) vec_push(&days, k);
    for (int i = 0, n = undone_now.n; i < n; i++) { // a day that has become one of its own since goes with its series, or it would be there twice. What the action left standing beside its rule stands there still
        const Step s = undone_now.v[i];
        for (int d = 0; s.was && !s.was->recurrence && !event_day(s.is) && d < days.n; d++) {
            const int k = days.v[d];
            if (!one_series(event[k], s.was) || step_of(&undone_now, k) >= 0) continue;
            CalEvent *x = s.is ? event_copy(event[k]) : NULL;
            if (x) day_follows(x, s.was, s.is, s.was->start, s.is->start), another_time(x, event[k]);
            if (x && has_time(s.is, x->recurrence)) event_free(x), x = NULL;
            vec_push(&undone_now, ((Step){.id = k, .was = event[k], .is = x, .quiet = s.quiet}));
        }
    }
    vec_free(&days);
    if (chained) uids_end();
    return undone_now.n;
}
int events_lost(void) { return events_gone; }
static CalEvent *exception_of(const CalEvent *head, i64 day) { // a new one, like the others so far
    const CalEvent plain = plain_day(head, day);
    CalEvent *e = event_copy(&plain);
    e->recurrence = day;
    return e;
}
static void days_named(Steps *p) { // Undo of the change of one day: with guests it stays a day of its own, though nothing is different on it any more
    for (int i = 0; i < p->n; i++) {
        Step *s = &p->v[i];
        const CalEvent *head = event_day(s->was) && !s->is && s->left == HEARS_GUESTS ? head_of(p, s->was, true) : NULL;
        if (!head || head->recurrence || !has_day(head, s->was->recurrence) || has_time(head, s->was->recurrence)) continue;
        CalEvent *day = exception_of(head, s->was->recurrence);
        for (int k = 0; k < turns.n; k++) // who has answered since, has answered to what the day was then
            for (int g = 0; turns.v[k].id == s->id && turns.v[k].from && g < day->guests.n; g++) {
                const Guest *x = guest_of(turns.v[k].from, day->guests.v[g].email), *y = guest_of(s->was, day->guests.v[g].email);
                if (x && y && !y->organizer && (x->status != y->status || (x->said && x->said != 1 + day->guests.v[g].status))) day->guests.v[g].status = 0; // or to all of them, while this one was elsewhere (seed 3118)
            }
        // Who has said no to all of them has heard of this day since, and would not hear that it is again as it was: as in guests_carried (1097)
        const bool moved = s->was->start != day->start || s->was->end != day->end;
        for (int g = 0; g < day->guests.n; g++) {
            const Guest *y = guest_of(s->was, day->guests.v[g].email);
            if (day->guests.v[g].status == 2 && !day->guests.v[g].organizer && y && (moved || y->status != 2)) day->guests.v[g].status = 0;
        }
        s->is = day, s->hears = s->left;
    }
}
Hears events_weigh(void) {
    steps_ready(&undone_now);
    days_named(&undone_now);
    return steps_heard(&undone_now);
}
static void status_set(CalEvent *e, const char *email, int status);
static void unanswered(CalEvent *e) { const Guest *me = event_me(e); if (me && coming(e)) { char *email = xstrdup(me->email); status_set(e, email, 0); free(email); } }
// Undo of the deletion of somebody else's meeting, or of one day of it, to which we had said yes: the organiser has got the letter that we are not coming. So it comes back without an answer
static void not_coming(Steps *p) {
    for (int i = 0, n = p->n; i < n; i++) {
        const Step s = p->v[i];
        if (s.quiet || !s.is || !event_foreign(s.is) || untold_at(s.id) >= 0 || last_end(s.is) <= clock_now()) continue;
        if (!s.was) unanswered((CalEvent *)s.is);
        for (int x = 0; s.was && !event_day(s.is) && coming(s.is) && x < s.was->exdates.n; x++) {
            const i64 day = s.was->exdates.v[x];
            if (has_time(s.is, day) || !has_day(s.is, day) || exception_at(s.is, day)) continue;
            bool there = false; // one that had been changed comes back as a step of its own
            for (int k = 0; k < p->n; k++) there |= event_day(p->v[k].is) && p->v[k].is->recurrence == day && one_series(p->v[k].is, s.is);
            if (there) continue;
            CalEvent *e = exception_of(s.is, day);
            unanswered(e);
            const int id = step_new(p);
            vec_push(p, ((Step){.id = id, .is = e, .quiet = true}));
        }
    }
}
static bool uids_begin_for(const Steps *p) { // the same while very many are taken back or done again: those that come back stand in their chain from the start, in the order of their numbers
    bool plain = p->n && !uids.on; // none gets another uid, for each stands in one chain only
    for (int i = 0; i < p->n && plain; i++) plain = p->v[i].id < n_event && (!p->v[i].was || !p->v[i].is || str_eq(p->v[i].was->uid, p->v[i].is->uid));
    if (!plain) return false;
    const char **comes = xcalloc((size_t)n_event, sizeof *comes);
    for (int i = 0; i < p->n; i++) if (p->v[i].is) comes[p->v[i].id] = p->v[i].is->uid;
    uids.on = true;
    for (int i = 1; i < n_event; i++) { const char *uid = event[i] ? event[i]->uid : comes[i]; if (uid) uids_add(i, uid); }
    free(comes);
    return true;
}
// ── Days that we have deleted from somebody else's series ───────
// The next version of the series brings them back: both kinds of Stalwart write it into the calendar as the organiser sends it, and so does an answer to its letter. What was deleted here is noted
// here, then, and goes again as long as nothing is new about it. A day that has moved is another question, and one that is back without a newer version was brought back by somebody (Undo at
// another computer)
typedef struct { char *who, *uid; i64 day, start, end; u64 mark; int sequence; bool later; } DayOut; // who: the address of the account. later: that day and all after it. mark: what the series was
static Vec(DayOut) days_out;
static u64 series_mark(const CalEvent *e) {
    Buf b = {0};
    buf_fmt(&b, "%s|%s|%s|%s|%s|%lld|%lld", e->title ? e->title : "", e->place ? e->place : "", e->notes ? e->notes : "", e->url ? e->url : "", e->zone ? e->zone : "", (long long)e->start, (long long)e->end);
    const u64 h = hash_str(b.p);
    buf_free(&b);
    return h;
}
static void day_out_drop(int i) { free(days_out.v[i].who), free(days_out.v[i].uid); vec_del(&days_out, i); keep(KEEP_DAYS_OUT); }
static void day_out_forget(const char *who, const char *uid, i64 day, bool later) { // day 0: all of that kind
    for (int i = days_out.n; i-- > 0;) if (days_out.v[i].later == later && (!day || days_out.v[i].day == day) && str_eq(days_out.v[i].uid, uid) && str_eq(days_out.v[i].who, who)) day_out_drop(i);
}
static void day_out_note(const char *who, const CalEvent *e, i64 day, i64 start, i64 end, bool later) {
    day_out_forget(who, e->uid, day, later); // and none is ever dropped for another: only when it is over (days_out_again)
    vec_push(&days_out, ((DayOut){xstrdup(who), xstrdup(e->uid), day, start, end, series_mark(e), e->sequence, later}));
    keep(KEEP_DAYS_OUT);
}
static i64 first_cut(const CalEvent *a, const CalEvent *b) { // the first day that the rule of a has and the shorter one of b has not. 0: there is none
    CalEvent all = *a, less = *b;
    memset(&all.exdates, 0, sizeof all.exdates);
    memset(&less.exdates, 0, sizeof less.exdates);
    enum { LOOK = 1000 };
    static i64 x[LOOK], y[LOOK];
    const i64 end = a->start + 200 * 366 * (i64)86400;
    for (i64 from = a->start;;) {
        const int n = rrule_expand(&all, from, end, x, LOOK), k = rrule_expand(&less, from, end, y, LOOK);
        for (int i = 0; i < n; i++) if (i >= k || x[i] != y[i]) return i >= k || y[i] > x[i] ? x[i] : 0;
        if (n < LOOK) return 0;
        from = x[n - 1] + 1;
    }
}
static void days_out_noted(const Steps *p) { // what this gesture, its Undo or its Redo has taken out and put back
    for (int i = 0; i < p->n; i++) {
        const CalEvent *a = p->v[i].was, *b = p->v[i].is;
        const Account *in = a ? account_of(account_of_event(a)) : NULL;
        if (p->v[i].quiet || !b || !in || in->parent || a->recurrence || !event_foreign(a) || !a->uid || !*a->uid || account_of_event(b) != in->id) continue;
        for (int k = 0; k < b->exdates.n; k++) {
            const i64 day = b->exdates.v[k];
            if (has_time(a, day)) continue;
            const CalEvent plain = plain_day(a, day), *x = &plain;
            for (int s = 0; s < p->n; s++) if (event_day(p->v[s].was) && p->v[s].was->recurrence == day && one_series(p->v[s].was, a)) x = p->v[s].was;
            day_out_note(in->email, a, day, x->start, x->end, false);
        }
        for (int k = 0; k < a->exdates.n; k++) if (!has_time(b, a->exdates.v[k])) day_out_forget(in->email, a->uid, a->exdates.v[k], false);
        if (rrule_same(a, b)) continue;
        day_out_forget(in->email, a->uid, 0, true);
        if (!has_day(b, a->start)) continue;
        const i64 first = first_cut(a, b); // this and all later ones: one line, however many there are
        if (first) day_out_note(in->email, a, first, first, first + a->end - a->start, true);
    }
}
void days_out_again(void) {
    static bool busy;
    if (busy) return;
    busy = true;
    for (int i = days_out.n; i-- > 0;) {
        const DayOut *d = &days_out.v[i];
        int account = 0;
        for (int k = 0; k < m.accounts.n; k++) if (!m.accounts.v[k]->parent && str_eq(m.accounts.v[k]->email, d->who)) account = m.accounts.v[k]->id;
        if (!d->later && d->end < clock_now() - 7 * 86400) { day_out_drop(i); continue; }
        const CalEvent *e = account ? event_get(event_in(account, d->uid)) : NULL, *x = e ? exception_at(e, d->day) : NULL;
        if (!e || account_of_event(e) != account || !event_foreign(e) || !has_day(e, d->day) || has_time(e, d->day)) continue;
        const bool newer = e->sequence > d->sequence || series_mark(e) != d->mark, moved = (x ? x->start : d->day) != d->start || (x ? x->end : d->day + e->end - e->start) != d->end;
        if (!newer || moved) { day_out_drop(i); continue; }
        const bool later = d->later;
        const i64 day = d->day;
        days_out.v[i].sequence = e->sequence, days_out.v[i].mark = series_mark(e);
        keep(KEEP_DAYS_OUT);
        Steps p = {0};
        const bool quiet = act_quiet;
        act_quiet = true; // the organiser has heard it
        delete_steps(&p, e->id, later ? 2 : 1, day);
        act_begin();
        steps_do(&p);
        act_end(NULL);
        act_quiet = quiet;
        steps_free(&p);
        log_msg("calendar: a day that was deleted here came back with a newer version, and goes again");
    }
    busy = false;
}
void days_out_account_gone(const char *email) { for (int i = days_out.n; i-- > 0;) if (str_eq(days_out.v[i].who, email)) day_out_drop(i); }
void days_out_save(JW *w) {
    jw_key(w, "days"); jw_arr(w);
    for (int i = 0; i < days_out.n; i++) {
        const DayOut *d = &days_out.v[i];
        char mark[24];
        snprintf(mark, sizeof mark, "%016llx", (unsigned long long)d->mark);
        jw_obj(w); jw_kstr(w, "who", d->who); jw_kstr(w, "uid", d->uid); jw_kint(w, "day", d->day); jw_kint(w, "start", d->start); jw_kint(w, "end", d->end); jw_kint(w, "sequence", d->sequence); jw_kstr(w, "mark", mark); jw_kbool(w, "later", d->later); jw_end_obj(w);
    }
    jw_end_arr(w);
}
void days_out_load(const Json *j) {
    const Json *all = json_get(j, "days");
    for (const Json *d = all && all->type == J_ARR ? all->child : NULL; d; d = d->next) {
        const char *who = json_str(d, "who"), *uid = json_str(d, "uid"), *mark = json_str(d, "mark");
        const i64 day = json_int(d, "day", 0);
        bool there = false; // of this run: the keyring opened late
        for (int i = 0; i < days_out.n; i++) there |= days_out.v[i].day == day && str_eq(days_out.v[i].uid, uid) && str_eq(days_out.v[i].who, who);
        if (who && uid && day && !there) vec_push(&days_out, ((DayOut){xstrdup(who), xstrdup(uid), day, json_int(d, "start", 0), json_int(d, "end", 0), mark ? strtoull(mark, NULL, 16) : 0, (int)json_int(d, "sequence", 0), json_bool(d, "later", false)}));
    }
}
void events_do(void) {
    steps_ready(&undone_now);
    not_coming(&undone_now);
    days_named(&undone_now);
    now_done = &undone_now;
    const bool chained = uids_begin_for(&undone_now);
    for (int days = 0; days < 2; days++) // a changed day is told as part of its series, so that goes first, either way
        for (int i = 0; i < undone_now.n; i++) {
            const Step *s = &undone_now.v[i];
            if (event_day(s->is ? s->is : s->was) != days) continue;
            act_quiet = s->quiet;
            const int at = dict_get(&turn_of, dict_of(s->id));
            const CalEvent *from = at ? turns.v[at - 1].from : NULL;
            kev_put(s->id, from, s->is);
        }
    if (chained) uids_end();
    act_quiet = false;
    now_done = NULL;
    taking_back = false;
    days_out_noted(&undone_now);
    turns_end();
}

// One name in a patch of the series: null, or what is different on that day
static void day_order(int account, const char *series, char *json, bool quiet, bool fresh, bool apart) {
    Op *o = op_new(OP_PUT, account);
    o->apart = apart;
    o->kind = xstrdup("CalendarEvent");
    o->quiet = quiet;
    op_id(o, &o->jids, &o->n, account, series);
    o->json = json;
    if (!fresh || !batch_day(o)) send_op(o); // else the series is being made anew, and this day comes along
}
// Does the server have something under this day that has just changed for the whole series? It would go on being so on that day
static bool day_keeps(const char *raw, const char *rid, const CalEvent *was, const CalEvent *is) {
    Arena a = {0};
    const Json *day = raw ? json_get(json_get(json_parse(&a, raw, strlen(raw)), "recurrenceOverrides"), rid) : NULL;
    bool guests = false; // "participants", or one name in it: "participants/p2/participationStatus". Of somebody who is no guest any more the server takes no such thing, and refuses all of it (987)
    for (const Json *x = day ? day->child : NULL; x; x = x->next) guests |= str_starts(x->key, "participants");
    const bool keeps = (guests && !guests_alike(was, is)) || (json_get(day, "freeBusyStatus") && was->busy != is->busy);
    arena_free(&a);
    return keeps;
}
static bool day_taken(const Steps *p, const CalEvent *head, const char *rid) { // is something else to be said about it: deleted, or another day has come there
    char other[24];
    for (int i = 0; i < head->exdates.n; i++) { recurrence_id(head, head->exdates.v[i], other); if (str_eq(other, rid)) return true; }
    for (int i = 0; i < p->n; i++) {
        const CalEvent *x = p->v[i].is;
        if (!x || !x->recurrence || !one_series(x, head)) continue;
        recurrence_id(head, x->recurrence, other);
        if (str_eq(other, rid)) return true;
    }
    return false;
}
// Those that were given out here and stand in no order yet: the first one that makes such an event may say so (Op.fresh). A copy of it, or one that comes back, may not
static struct { char *uid[64]; int at; } invented;
static bool uid_fresh(const char *uid) {
    for (int i = 0; uid && *uid && i < COUNT(invented.uid); i++) if (str_eq(invented.uid[i], uid)) { free(invented.uid[i]); invented.uid[i] = NULL; return true; }
    return !uid || !*uid; // event_to_json makes one
}
static bool one_goes(const CalEvent *was, const CalEvent *is) { for (int i = 0; i < was->guests.n; i++) if (!was->guests.v[i].organizer && !guest_of(is, was->guests.v[i].email)) return true; return false; }
// Who is asked to one day of a series and not to the others knows it by its old name only. When all of them move he gets a letter about the new day, and none that the old one is off: he would
// come to both (1087). So he is taken off that day first, by a letter of its own, and asked to the new one like the others
static void single_guests_off(const Steps *p, const CalEvent *old, const CalEvent *now, const char *series) {
    for (int i = 0; i < p->n; i++) {
        const CalEvent *x = p->v[i].was, *y = p->v[i].is;
        char was[24], is[24];
        if (!event_day(x) || !event_day(y) || !one_series(x, old) || !one_series(y, now)) continue;
        recurrence_id(old, x->recurrence, was); recurrence_id(now, y->recurrence, is);
        if (str_eq(was, is)) continue;
        CalEvent *day = event_copy(x);
        bool alone = false;
        for (int k = day->guests.n; k-- > 0;) {
            Guest *g = &day->guests.v[k];
            if (g->organizer || guest_of(old, g->email)) continue;
            alone |= g->status != 2;
            free(g->name), free(g->email);
            vec_del(&day->guests, k);
        }
        if (alone) day_order(account_of_event(old), series, event_told_json(old, x->recurrence, day), false, false, true);
        event_free(day);
    }
}
static bool stays_for_one(const CalEvent *old, const CalEvent *now, const CalEvent *x, const CalEvent *y, const char *series) { // see asked_after. series: he is taken off that day now, without a word: the one about all of them says it
    CalEvent *day = event_copy(x);
    bool any = false;
    for (int k = day->guests.n; k-- > 0;) {
        Guest *g = &day->guests.v[k];
        if (!asked_after(old, now, x, y, g)) continue;
        any = true;
        free(g->name), free(g->email);
        vec_del(&day->guests, k);
    }
    if (any && series) day_order(account_of_event(old), series, event_told_json(old, x->recurrence, day), true, false, true);
    event_free(day);
    return any;
}
static void single_guests_stay(const Steps *p, const CalEvent *old, const CalEvent *now, const char *series) {
    for (int i = 0; i < p->n; i++) {
        const Step *s = &p->v[i];
        if (event_day(s->was) && event_day(s->is) && s->hears == HEARS_GUESTS && one_series(s->was, old) && one_series(s->is, now)) stays_for_one(old, now, s->was, s->is, series);
    }
}
static bool answer_makes; // this day becomes one of its own by an answer alone: that order makes it at the server, if the series still has it then
static void kev_put(int id, const void *from, const void *to) {
    CalEvent *old = event_get(id), *last = (CalEvent *)from; // what the action keeps of it. The difference to it has been carried over by events_do
    const CalEvent *t = to;
    if (!t && !old) return;
    Step alone = {.id = id, .was = old, .is = t, .quiet = act_quiet};
    Steps one = {.v = &alone, .n = 1, .cap = 1};
    const Steps *p = now_done && step_of(now_done, id) >= 0 ? now_done : &one;
    if (p == &one) steps_weigh(&one, false); // whoever comes by another way: it is weighed all the same
    const Step *s = &p->v[step_of(p, id)];
    const bool theirs = act_quiet || (t && !old && event_foreign(t)); // somebody else's event, put into our calendar
    const bool hush_left = act_quiet || !s->left, hush = act_quiet || !s->hears;
    if (act_quiet && t && !old) { if (untold_at(id) < 0 && !(now_done && taking_back)) vec_push(&untold, id); } // one that was deleted without a word and is back is what it was
    else if (!hush && untold_at(id) >= 0) vec_del(&untold, untold_at(id));
    const CalEvent *a = head_of(p, s->was, false), *b = head_of(p, s->is, true);
    const bool was_day = a != s->was, is_day = b != s->is;
    char rid[24] = "", rid_was[24] = "";
    bool stays = false; // the same day of the same series
    if (is_day) recurrence_id(b, t->recurrence, rid);
    if (was_day) {
        const Whole w = whole_of(p, a, false);
        recurrence_id(a, old->recurrence, rid_was);
        const bool there = w.is && !w.is->recurrence && account_of_event(w.is) == account_of_event(a); // else it went with its series
        if (!t && last && there) { char *all = engine_object_goes(account_of_event(a), "CalendarEvent", event[w.id]->jid); free(last->raw), last->raw = event_day_there_json(all, rid_was); free(all); }
        stays = there && is_day && b == w.is && str_eq(rid, rid_was);
        if (there && !stays && !day_taken(p, w.is, rid_was)) {
            char path[64];
            snprintf(path, sizeof path, "recurrenceOverrides/%s", rid_was);
            JW j = {0};
            jw_obj(&j); jw_key(&j, path);
            if (event_extra(w.is, old->recurrence)) { jw_obj(&j); jw_end_obj(&j); } else jw_null(&j); // a single date is there only as long as it is named
            jw_end_obj(&j);
            day_order(account_of_event(w.is), event[w.id]->jid, j.b.p, hush_left, false, false);
        }
    } else if (!t) {
        if (last) free(last->raw), last->raw = engine_object_goes(account_of_event(old), "CalendarEvent", old->jid); // of one that is only on its way there its order has all of it: what is not shown here would be lost with Undo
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
    if (is_day) set_str(&n->zone, n->all_day ? NULL : b->zone); // not every server keeps another zone for one day (event_exception_json): the same moment, by the clock of its series
    clock_once(n);
    if (is_day) n->recurrence = event_unwall(b, event_wall(b, n->recurrence)); // and so it goes on being that day of its series (951)
    if (is_day) { // told as a change to its series
        const CalEvent *series = event[whole_of(p, b, true).id];
        // Into another account the whole series goes as the server has it, its days with all that is not shown here, as a file: one that has nothing new is not told again, or that is lost (1093)
        const bool along = old && was_day && a->id == b->id && account_of_event(a) != account_of_event(b);
        char *json = event_exception_json(b, t->recurrence, t), *before = stays || along ? event_exception_json(a, old->recurrence, old) : NULL;
        char *raw = stays && str_eq(json, before) && (t->busy != old->busy || !guests_alike(old, t)) ? engine_object(account_of_event(b), "CalendarEvent", series->jid) : NULL;
        const bool after = was_day && !hush && s->hears == HEARS_GUESTS && whole_of(p, b, true).id == whole_of(p, a, false).id && stays_for_one(a, b, old, t, NULL);
        if (str_eq(json, before) && !after && !day_keeps(raw, rid, old, t)) free(json); // what it has of its own is the same: the rest is the series'
        else {
            if (!hush && s->hears == HEARS_GUESTS) free(json), json = event_told_json(b, t->recurrence, t);
            const CalEvent *before_it = !old && !hush && s->hears == HEARS_GUESTS ? whole_of(p, b, true).was : NULL;
            if (before_it && has_day(before_it, t->recurrence) && !has_time(before_it, t->recurrence) && one_goes(before_it, t)) { // Stalwart writes to who goes only where the day stood for itself: first it does, as it was, without a word (1082)
                const CalEvent plain = plain_day(before_it, t->recurrence);
                day_order(account_of_event(b), series->jid, event_told_json(b, t->recurrence, &plain), true, false, true);
            }
            if (!old && t->raw) json = event_day_again_json(json, t->raw);
            if (along) { char *all = engine_object(account_of_event(a), "CalendarEvent", a->jid), *there = event_day_there_json(all, rid_was); if (there) json = event_day_again_json(json, there); free(all); free(there); }
            if (theirs) json_version(&json, 2, t, b); // the whole day is written anew, and what it does not name is the series'
            if (answer_makes) free(json); else day_order(account_of_event(b), series->jid, json, hush, !stays, after);
        }
        free(before); free(raw);
        Buf j = {0};
        buf_fmt(&j, "%s/%s", series->jid, rid);
        free(n->jid);
        n->jid = j.p;
    } else {
        bool moves = old && account_of_event(old) != account_of_event(n);
        if (old && !moves && !hush && s->hears == HEARS_GUESTS) single_guests_off(p, old, t, old->jid), single_guests_stay(p, old, t, old->jid);
        Op *o = moves ? kev_move(n, old) : op_new(OP_PUT, account_of_event(n));
        if (!moves) {
            o->kind = xstrdup("CalendarEvent");
            if (old) { set_str(&n->jid, old->jid); op_id(o, &o->jids, &o->n, account_of_event(old), old->jid); }
            else { o->temp = temp_next(); free(n->jid); n->jid = temp_ref(o->temp); o->fresh = uid_fresh(n->uid); }
            char *raw = old ? engine_object(account_of_event(old), o->kind, old->jid) : NULL, *again = !old && n->raw ? event_again_json(n, theirs) : NULL;
            o->json = again ? again : old ? event_patch_json(raw, n, old, cal_jid(n), cal_jid(old)) : event_to_json(n, NULL, cal_jid(n));
            if (theirs && !again) json_version(&o->json, 1, n, old); // our own are counted by the server
            free(raw);
        }
        o->quiet = hush;
        send_op(o);
    }
    free(n->raw), n->raw = NULL;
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
    free(invented.uid[invented.at]);
    invented.uid[invented.at] = xstrdup(b.p);
    invented.at = (invented.at + 1) % COUNT(invented.uid);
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
    buf_add(&b, "", 0);
    for (const char *s = e->rrule ? e->rrule : ""; *s;) {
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
static CalEvent *exception_at(const CalEvent *master, i64 occurrence) {
    for (int i = 0; occurrence && (i = with_uid(master->uid, i));) if (event[i]->recurrence == occurrence && event[i]->calendar == master->calendar) return event[i];
    return NULL;
}
static bool has_days(const CalEvent *e) { for (int i = 1; i < n_event; i++) if (event[i] && event[i]->recurrence && one_series(event[i], e)) return true; return false; }
bool event_series(const CalEvent *e) { return e->recurrence ? master_of(e) != NULL : repeats(e) || has_days(e); }
// The rule from `t` on, for a series of its own that begins there: how many are left of a COUNT, and which single dates
static char *rule_from(const CalEvent *e, i64 t) {
    Buf b = {0};
    buf_add(&b, "", 0);
    for (const char *s = e->rrule ? e->rrule : ""; *s; s += strcspn(s, "\n"), s += *s == '\n') {
        const size_t n = strcspn(s, "\n");
        const char *c = str_ifind(s, "COUNT=");
        if (str_istarts(s, "RDATE:")) {
            const char *sep = b.n ? "\nRDATE:" : "RDATE:";
            for (const char *d = s + 6; d < s + n; d += strcspn(d, ",\n") + 1) {
                int o[6] = {0};
                if (sscanf(d, "%4d%2d%2dT%2d%2d%2d", o, o + 1, o + 2, o + 3, o + 4, o + 5) >= 3 && zone_to_utc("UTC", o[0], o[1], o[2], o[3], o[4], o[5]) >= t) buf_fmt(&b, "%s%.*s", sep, (int)strcspn(d, ",\n"), d), sep = ",";
            }
            continue;
        }
        if (b.n) buf_ch(&b, '\n');
        if (!c || c >= s + n) { buf_add(&b, s, n); continue; }
        enum { MOST = 4096 };
        CalEvent alone = *e;
        char *line = xstrndup(s, n);
        i64 *v = xmalloc(MOST * sizeof *v);
        memset(&alone.exdates, 0, sizeof alone.exdates); // a deleted day has been counted
        alone.rrule = line;
        const int gone = rrule_expand(&alone, e->start, t, v, MOST);
        buf_fmt(&b, "%.*sCOUNT=%d", (int)(c - s), s, MAX(atoi(c + 6) - gone, 1));
        c += 6 + strspn(c + 6, "0123456789");
        buf_add(&b, c, (size_t)(s + n - c));
        free(v); free(line);
    }
    return b.p;
}
static i64 day_by_rule(const CalEvent *e, i64 t) { // the first day from `t` on that the rule itself gives: a single date beside it says nothing about the others (831). None: t
    Buf rules = {0};
    for (const char *s = e->rrule ? e->rrule : ""; *s; s += strcspn(s, "\n"), s += *s == '\n') if (!str_istarts(s, "RDATE:")) { if (rules.n) buf_ch(&rules, '\n'); buf_add(&rules, s, strcspn(s, "\n")); }
    CalEvent alone = *e;
    i64 day = t;
    memset(&alone.exdates, 0, sizeof alone.exdates);
    alone.rrule = rules.p;
    if (!rules.n || !rrule_expand(&alone, t, t + 200 * 366 * (i64)86400, &day, 1)) day = t;
    buf_free(&rules);
    return day;
}
static bool guests_alike(const CalEvent *a, const CalEvent *b) {
    bool same = a->guests.n == b->guests.n;
    for (int i = 0; same && i < a->guests.n; i++) {
        const Guest *x = &a->guests.v[i], *y = guest_of(b, x->email);
        same = y && same_or_none(x->name, y->name) && x->status == y->status && x->optional == y->optional && x->organizer == y->organizer;
    }
    return same;
}
static bool alarms_alike(const CalEvent *a, const CalEvent *b) {
    bool same = a->alarms.n == b->alarms.n;
    for (int i = 0; same && i < a->alarms.n; i++) same = a->alarms.v[i] == b->alarms.v[i];
    return same;
}
static i64 date_of(i64 wall) { return wall / 86400 - (wall % 86400 < 0); }
static void words_follow(char **x, const char *was, const char *is) { if (same_or_none(*x, was)) set_str(x, is); }
// A changed day of `old`, which becomes `t` (a day of it that was at `was` is at `is` now): what it has of its own stays, by days and by the clock where it goes with
// them, and the rest is that of the series, as the server sees it too
static void day_follows(CalEvent *x, const CalEvent *old, const CalEvent *t, i64 was, i64 is) {
    const CalEvent had = {.all_day = x->all_day, .zone = x->zone};
    const i64 len = x->end - x->start, day = x->recurrence;
    const bool as_all = x->all_day == old->all_day, its_len = len != old->end - old->start;
    char *zone = same_or_none(x->zone, old->zone) || !x->zone ? dup_or(t->zone) : xstrdup(x->zone);
    const bool here = !x->all_day && !x->zone && old->all_day; // beside whole days it had the clock of this place, and keeps that moment
    const CalEvent has = {.all_day = as_all ? t->all_day : x->all_day, .zone = here ? NULL : zone};
    x->recurrence = event_shifted(old, was, t, is, day);
    const i64 w = event_wall(old, was), to = event_wall(t, is), mine = event_wall(&had, x->start), date = (date_of(mine) + date_of(to) - date_of(w)) * 86400;
    if (x->start == day && as_all && same_or_none(x->zone, old->zone)) x->start = x->recurrence;
    else x->start = event_unwall(&has, has.all_day ? date : !as_all ? date + mine - date_of(mine) * 86400 : had.all_day ? date + to - date_of(to) * 86400 : mine + to - w); // of another kind than the others: it keeps its clock
    x->all_day = has.all_day;
    if (has.all_day) free(zone), zone = NULL; // a date is one everywhere
    if (!as_all) x->end = x->start + len;
    else if (!its_len || had.all_day != has.all_day) x->end = x->start + (its_len && has.all_day ? MAX((len + 86399) / 86400, 1) * 86400 : t->end - t->start);
    else x->end = x->start + len;
    free(x->zone);
    x->zone = zone;
    words_follow(&x->title, old->title, t->title); words_follow(&x->place, old->place, t->place); words_follow(&x->notes, old->notes, t->notes); words_follow(&x->url, old->url, t->url);
    if (x->busy == old->busy) x->busy = t->busy;
    if (x->cancelled == old->cancelled) x->cancelled = t->cancelled;
    if (alarms_alike(x, old)) { x->alarms.n = 0; for (int i = 0; i < t->alarms.n; i++) vec_push(&x->alarms, t->alarms.v[i]); }
    if (guests_alike(x, old)) {
        guests_free(x);
        for (int i = 0; i < t->guests.n; i++) vec_push(&x->guests, ((Guest){dup_or(t->guests.v[i].name), dup_or(t->guests.v[i].email), t->guests.v[i].status, t->guests.v[i].organizer, t->guests.v[i].optional}));
        x->my_status = t->my_status;
    } else guests_carried(x, old, t, false); // who is asked to all of them, or not any more, is so on this day, too: only what is different on it stays (985)
    x->calendar = t->calendar;
    set_str(&x->uid, t->uid);
}
static void another_time(CalEvent *e, const CalEvent *was) { // of our own: who has said yes, said it to the old one (RFC 5546, 3.2.2.1). See save_steps
    if (event_foreign(was) || (e->start == was->start && e->end - e->start == was->end - was->start)) return;
    for (int i = 0; i < e->guests.n; i++) if (!e->guests.v[i].organizer) e->guests.v[i].status = 0;
}
static void exdates_from(CalEvent *t, const CalEvent *old, i64 was, i64 is, i64 from) {
    t->exdates.n = 0;
    for (int i = 0; i < old->exdates.n; i++) if (old->exdates.v[i] >= from) vec_push(&t->exdates, event_shifted(old, was, t, is, old->exdates.v[i]));
}
// Whoever sends a newer version of a series says when its days are, and not by how much they have moved: it may only begin on another date. The day `t` of the old one is still there, or
// has the new hour, or has moved with all of them. 0: there is none any more
static enum { BY_HAND, BY_LETTER, BY_FILE } told_by;
static i64 day_told(const CalEvent *old, const CalEvent *now, i64 t) {
    if (has_day(now, t)) return t;
    const i64 date = date_of(event_wall(old, t)) * 86400, begins = event_wall(now, now->start), hour = event_unwall(now, date + begins - date_of(begins) * 86400), moved = event_shifted(old, old->start, now, now->start, t);
    const i64 clock = event_wall(old, old->start), before = event_unwall(old, date_of(begins) * 86400 + clock - date_of(clock) * 86400); // that it begins on a day which it had already is no move
    return has_day(now, hour) ? hour : !has_day(old, t) ? t : !has_day(old, before) && has_day(now, moved) ? moved : 0;
}
static void days_along(Steps *p, const CalEvent *old, const CalEvent *t, i64 was, i64 is, i64 from, bool kept) { // kept: the rule says the same as before
    for (int i = 1; i < n_event; i++) {
        if (!event[i] || !event[i]->recurrence || event[i]->recurrence < from || !one_series(event[i], old)) continue;
        const i64 day = event[i]->recurrence, to = told_by ? day_told(old, t, day) : 0;
        if (told_by == BY_FILE && to == day && !has_time(t, day)) continue; // the file names it itself if there is anything new
        CalEvent *x = event_copy(event[i]);
        if (!told_by) day_follows(x, old, t, was, is); else if (to) day_follows(x, old, t, day, to);
        another_time(x, event[i]);
        // It happens once now, or its rule has no such day any more, or it has been taken out
        if ((repeats(old) && !repeats(t)) || has_time(t, x->recurrence) || (told_by && !to) || (!kept && has_day(old, event[i]->recurrence) && !has_day(t, x->recurrence))) { event_free(x); x = NULL; }
        step(p, i, x);
    }
}
static bool only_asked; // who would hear of it, in every frame of a form: no name is made up for that
static char *uid_for(void) { return only_asked ? xstrdup("new") : event_new_uid(); }
static int save_new(Steps *p, CalEvent *t) {
    const int account = account_of_event(t);
    const bool named = t->uid && *t->uid;
    if (repeats(t) || !named) t->recurrence = 0;
    const int series = named ? event_in(account, t->uid) : 0, alone = !named || series ? 0 : day_alone(account, t->uid, 0);
    if (t->recurrence && series) t->calendar = event[series]->calendar; // one more day of what is here
    else if (t->recurrence && alone) {
        // We are asked for a second single day of a series that we do not have. A server keeps only one thing of a name: the first
        // becomes a series without a rule, which is never seen, and both are days of it, each with its own answer
        const CalEvent *first = event[alone];
        CalEvent *head = event_copy(first), *day = event_copy(first);
        head->recurrence = 0;
        head->start = first->recurrence, head->end = head->start + first->end - first->start;
        head->all_day = first->all_day && head->start % 86400 == 0;
        head->my_status = 0;
        for (int i = 0; i < head->guests.n; i++) if (me_in_account(account, head->guests.v[i].email)) head->guests.v[i].status = 0;
        step(p, alone, head);
        step(p, step_new(p), day);
        t->calendar = first->calendar;
    } else if (series || !named) { free(t->uid); t->uid = uid_for(); }
    else for (int i = 1; !t->recurrence && alone && i < n_event; i++) if (event[i] && event[i]->recurrence && str_eq(event[i]->uid, t->uid) && account_of_event(event[i]) == account) step(p, i, NULL); // now all of it is here
    const int id = step_new(p);
    step(p, id, t);
    return id;
}
static bool asked_alone(const CalEvent *series, const CalEvent *day) { return organiser(day) && !organiser(series); }
static CalEvent *asked_for_one(const CalEvent *series, const CalEvent *day) { // the organiser stands in the series, or the server writes to nobody, also where that day stands for itself already (1099)
    CalEvent *whole = event_copy(series);
    const Guest *o = organiser(day);
    guests_free(whole), vec_push(&whole->guests, ((Guest){.name = dup_or(o->name), .email = dup_or(o->email), .status = 1, .organizer = true}));
    return whole;
}
// The steps of a change. With an `occurrence` e has the new times of that one, whichever are meant; without, those of the whole event
static int save_steps(Steps *p, const CalEvent *e, int scope, i64 occurrence) {
    const CalEvent *old = event_get(e->id);
    CalEvent *t = event_copy(e);
    int id = e->id;
    if (!cal_get(t->calendar)) t->calendar = default_calendar();
    if (!cal_get(t->calendar)) { event_free(t); return 0; }
    if (t->end < t->start) t->end = t->start;
    if (t->all_day) set_str(&t->zone, NULL); // a date is one everywhere, and so the server has it
    if (!old) return save_new(p, t);
    t->sequence = event_foreign(old) ? MAX(old->sequence, e->sequence) : old->sequence + 1; // theirs is counted by them
    // Who said yes said it to the old time (RFC 5546, 3.2.2.1): a new one is asked anew
    if (!event_foreign(old) && (t->start != (occurrence && event_series(old) ? occurrence : old->start) || t->end - t->start != old->end - old->start))
        for (int i = 0; i < t->guests.n; i++) if (!t->guests.v[i].organizer) t->guests.v[i].status = 0;
    if (old->recurrence) {
        t->recurrence = old->recurrence;
        set_str(&t->uid, old->uid);
        set_str(&t->rrule, NULL);
        t->exdates.n = 0;
        const CalEvent *series = master_of(old);
        const bool asks = series && asked_alone(series, t);
        if (asks && series->calendar == t->calendar) step(p, series->id, asked_for_one(series, t));
        for (int i = 1; series && series->calendar != t->calendar && i < n_event; i++) { // a day lies where its series does: they all go
            if (!event[i] || i == id || !one_series(event[i], series)) continue;
            CalEvent *x = asks && event[i] == series ? asked_for_one(series, t) : event_copy(event[i]);
            x->calendar = t->calendar;
            step(p, i, x);
        }
        step(p, id, t);
        return id;
    }
    const bool series = occurrence && event_series(old);
    if (series && (scope == 1 || (scope == 2 && !repeats(old)))) {
        CalEvent *x = exception_at(old, occurrence);
        const bool asks = asked_alone(old, t); // asked for one day only
        if (asks || has_time(old, occurrence)) {
            CalEvent *whole = asks ? asked_for_one(old, t) : event_copy(old);
            for (int i = whole->exdates.n; i-- > 0;) if (whole->exdates.v[i] == occurrence) vec_del(&whole->exdates, i); // it had been deleted, and is wanted after all
            step(p, old->id, whole);
        }
        id = x ? x->id : step_new(p);
        t->recurrence = occurrence;
        set_str(&t->uid, old->uid);
        t->calendar = old->calendar;
        set_str(&t->rrule, NULL);
        t->exdates.n = 0;
        step(p, id, t);
        return id;
    }
    const bool kept = rrule_same(old, t);
    i64 any;
    if (series && scope == 2 && rrule_expand(old, old->start, occurrence, &any, 1)) { // else all days before it are deleted: then all are meant, and nothing would stay of the old one that its guests could be told of (1085)
        CalEvent *before = event_copy(old), from = *old;
        free(before->rrule);
        before->rrule = rule_until(old, occurrence);
        for (int i = before->exdates.n; i-- > 0;) if (before->exdates.v[i] >= occurrence) vec_del(&before->exdates, i);
        step(p, id, before);
        const i64 now = t->start, first = kept ? day_by_rule(old, occurrence) : occurrence, len = t->end - t->start;
        from.start = first;
        from.rrule = rule_from(old, occurrence);
        if (kept) free(t->rrule), t->rrule = rrule_moved(&from, occurrence, t, now);
        free(from.rrule);
        exdates_from(t, old, occurrence, now, occurrence);
        if (first != occurrence) t->start = event_shifted(old, occurrence, t, now, first), t->end = t->start + len;
        free(t->uid);
        t->uid = uid_for();
        id = step_new(p);
        step(p, id, t);
        days_along(p, old, t, occurrence, now, occurrence, kept); // with what is deleted and changed after the cut
        return id;
    }
    i64 was = old->start, is = t->start;
    if (series && repeats(old) && !repeats(t)) t->exdates.n = 0; // once: on the day that was looked at
    else if (series) {
        const i64 len = t->end - t->start;
        was = occurrence;
        if (kept) free(t->rrule), t->rrule = rrule_moved(old, was, t, is);
        exdates_from(t, old, was, is, INT64_MIN);
        t->start = event_shifted(old, was, t, is, old->start);
        t->end = t->start + len;
    }
    step(p, id, t);
    days_along(p, old, t, was, is, INT64_MIN, kept);
    return id;
}
static void delete_steps(Steps *p, int id, int scope, i64 occurrence) {
    const CalEvent *e = event_get(id), *series = e && e->recurrence ? master_of(e) : NULL;
    if (!e) return;
    if (series) { occurrence = e->recurrence; e = series; }
    if (e->recurrence) { step(p, id, NULL); return; }
    const bool some = occurrence && scope >= 1 && event_series(e) && !(scope == 2 && occurrence <= e->start);
    int left = 0;
    CalEvent *t = some ? event_copy(e) : NULL;
    if (some && scope == 1) { if (has_day(e, occurrence) && !has_time(e, occurrence)) vec_push(&t->exdates, occurrence); }
    else if (some && repeats(e)) { free(t->rrule); t->rrule = rule_until(e, occurrence); }
    for (int i = 1; i < n_event; i++) {
        const CalEvent *x = event[i];
        if (!x || !x->recurrence || !one_series(x, e)) continue;
        if (!some || (scope == 1 ? x->recurrence == occurrence : x->recurrence >= occurrence)) step(p, i, NULL);
        else left++;
    }
    i64 any;
    if (some && !left && !rrule_expand(t, t->start, t->start + 200 * 366 * (i64)86400, &any, 1)) event_free(t), t = NULL; // that was the last of them: nothing is left that nobody sees
    step(p, e->id, t);
}
int event_save(const CalEvent *e, int scope, i64 occurrence) {
    Steps p = {0};
    const bool there = event_get(e->id);
    const int id = save_steps(&p, e, scope, occurrence);
    act_begin();
    steps_do(&p);
    const CalEvent *now = event_get(id);
    act_end(there ? tr("Changed %s") : tr("Added %s to the calendar"), now && now->title && *now->title ? now->title : tr("the event"));
    steps_free(&p);
    return id;
}
void event_delete(int id, int scope, i64 occurrence) {
    const CalEvent *e = event_get(id);
    if (!e) return;
    Steps p = {0};
    char *title = xstrdup(e->title && *e->title ? e->title : tr("the event"));
    delete_steps(&p, id, scope, occurrence);
    act_begin();
    steps_do(&p);
    act_end(tr("Deleted %s"), title);
    steps_free(&p);
    free(title);
}
Hears event_save_hears(const CalEvent *e, int scope, i64 occurrence) {
    Steps p = {0};
    only_asked = true;
    save_steps(&p, e, scope, occurrence);
    only_asked = false;
    const Hears who = steps_heard(&p);
    steps_free(&p);
    return who;
}
Hears event_delete_hears(int id, int scope, i64 occurrence) {
    Steps p = {0};
    delete_steps(&p, id, scope, occurrence);
    const Hears who = steps_heard(&p);
    steps_free(&p);
    return who;
}
Hears event_hears(int id, const CalEvent *now) {
    if (!now) return event_delete_hears(id, 0, 0);
    CalEvent e = *now;
    e.id = id;
    return event_save_hears(&e, 0, 0);
}
static int lies_too(const CalEvent *e) { // another calendar in which the server has it as well; 0: none
    const Calendar *in = cal_get(e->calendar);
    char *raw = in ? engine_object(in->account, "CalendarEvent", e->jid) : NULL;
    if (!raw) return 0;
    Arena a = {0};
    int other = 0;
    const Json *all = json_get(json_parse(&a, raw, strlen(raw)), "calendarIds");
    for (const Json *x = all && all->type == J_OBJ ? all->child : NULL; x && !other; x = x->next)
        for (int i = 0; i < cals.n && !other; i++) if (cals.v[i] != in && cals.v[i]->account == in->account && str_eq(cals.v[i]->jid, x->key)) other = cals.v[i]->id;
    arena_free(&a);
    free(raw);
    return other;
}
static void calendar_steps(Steps *p, int id, bool sure) { // sure: it is done. What lies in another calendar too stays there; it is not looked for in every frame of the question
    for (int i = 1; i < n_event; i++) {
        if (!event[i] || event[i]->calendar != id) continue;
        const CalEvent *head = sure ? event[i]->recurrence ? master_of(event[i]) : event[i] : NULL;
        const int other = head ? lies_too(head) : 0;
        CalEvent *t = other ? event_copy(event[i]) : NULL;
        if (t) t->calendar = other;
        step(p, i, t);
    }
}
void cal_delete_hears(int id, int *guests, int *organisers) {
    Steps p = {0};
    calendar_steps(&p, id, false);
    steps_weigh(&p, true);
    *guests = *organisers = 0;
    for (int i = 0; i < p.n; i++) if (head_of(&p, p.v[i].was, false) == p.v[i].was) *guests += p.v[i].left == HEARS_GUESTS, *organisers += p.v[i].left == HEARS_ORGANISER; // a series is one
    steps_free(&p);
}
void cal_delete(int id, bool tell) {
    const Calendar *c = cal_get(id);
    if (!c) return;
    char *name = xstrdup(c->name);
    Steps p = {0};
    const bool quiet = act_quiet;
    act_quiet |= !tell;
    calendar_steps(&p, id, true);
    act_begin();
    steps_do(&p);
    change(K_CALENDAR, id, NULL);
    act_quiet = quiet;
    act_end(tr("Deleted the calendar %s"), name);
    steps_free(&p);
    free(name);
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
// Two answers of one guest to one organiser about the same event or day are the same letter in two versions, and have one name. One that has not left yet is replaced by
// the next: who says yes and then no without a connection sends one letter, not two. The outbox keeps the name, so that holds after a new start as well (draft.c, outdated)
static void answer_name(const char *me, const char *to, const CalEvent *e, char out[17]) {
    u8 sum[32];
    Buf b = {0};
    buf_fmt(&b, "%s\n%s\n%lld\n%s", me, to, (long long)e->recurrence, e->uid ? e->uid : "");
    for (size_t i = 0; b.p[i] && i < strlen(me) + strlen(to) + 1; i++) if (b.p[i] >= 'A' && b.p[i] <= 'Z') b.p[i] |= 32;
    sha256(b.p, b.n, sum);
    buf_free(&b);
    out[0] = ANSWER_NAME;
    for (int i = 0; i < 7; i++) snprintf(out + 1 + 2 * i, 3, "%02x", sum[i]);
    snprintf(out + 15, 2, "%x", sum[7] & 15);
}
OutItem event_reply(const CalEvent *e) {
    const Guest *me = event_me(e), *to = organiser(e);
    char name[17];
    if (!me || !to) return (OutItem){0};
    answer_name(me->email, to->email, e, name);
    return outbox_last(name, 0);
}
bool event_answer_name(const char *letter, char out[17]) {
    char *text = xstrdup(letter);
    Mime *mail = mime_parse(text, strlen(text));
    CalEvent **v = NULL;
    char method[16] = "";
    int n = 0;
    for (const Mime *p = mail; p && !n; p = p->child ? p->child : p->next) if (str_istarts(p->type, "text/calendar") && p->body.n) n = ics_parse(p->body.p, p->body.n, &v, method);
    const Guest *to = n > 0 ? organiser(v[0]) : NULL, *me = NULL;
    for (int i = 0; to && i < v[0]->guests.n; i++) if (!v[0]->guests.v[i].organizer) me = &v[0]->guests.v[i];
    const bool is = me && str_ieq(method, "REPLY");
    if (is) answer_name(me->email, to->email, v[0], out);
    for (int i = 0; i < n; i++) ics_event_free(v[i]);
    free(v);
    if (mail) mime_free(mail);
    free(text);
    return is;
}
static AnswerWent last;
const AnswerWent *event_answered(void) { return &last; }
static bool was_said; // the last one had been said before, and nothing went out
static void answer_day(AnswerDay *days, int *n, const CalEvent *e) { if (*n < COUNT(last.missed)) days[(*n)++] = (AnswerDay){e->start, e->end, e->all_day}; }
static void answer_became(const CalEvent *e, bool told) { if (!told) answer_day(last.missed, &last.n, e); else if (was_said) answer_day(last.said, &last.n_said, e); else answer_day(last.told, &last.n_told, e); }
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
    Buf ics = {0}, text = {0}, subject = {0}, whole = {0};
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
    mime_build_answer(&d, from, &ics, &whole);
    d.sealed = whole.p;
    buf_free(&ics);
    answer_name(me->email, to->email, e, d.letter);
    d.rev = mail_next_rev(d.letter);
    draft_name(&d); // so that it can be forgotten as well
    const int box = mail_send_instead(&d, &last.after);
    last.offline |= outbox_last(d.letter, 0).offline;
    draft_free(&d);
    event_free(r);
    return box;
}
static void status_set(CalEvent *e, const char *email, int status) {
    e->my_status = status;
    for (int i = 0; i < e->guests.n; i++) if (str_ieq(e->guests.v[i].email, email)) e->guests.v[i].status = status;
}
static bool shut(const CalEvent *e);
static bool note_answer(const CalEvent *e, i64 day, const CalEvent *asked, int status, const char *comment, bool fresh);
static bool answered(int id, const CalEvent *asked, int status, const char *comment, bool fresh) {
    CalEvent *e = event_get(id);
    const Guest *shown = asked ? event_me(asked) : NULL, *to = e ? organiser(e) : NULL, *me = !e ? NULL : shown ? guest_of(e, shown->email) : event_me(e); // the one that the card shows, and no other
    if (!me || e->cancelled) return false; // nobody accepts what is called off
    if (shut(e) && !m.demo) return note_answer(e, asked && !e->recurrence ? asked->recurrence : 0, asked, status, comment, fresh); // the server would refuse it
    if (!fresh && me->status == status && (shown || speaks || e->my_status == status) && !(comment && *comment)) { was_said = true; return to && addr_valid(to->email); } // it has been said
    char *email = xstrdup(me->email);
    status_set(e, email, status);
    if (untold_at(id) >= 0) vec_del(&untold, untold_at(id)); // from now on the organiser counts on it
    Op *o = op_new(OP_ANSWER, account_of_event(e));
    op_id(o, &o->jids, &o->n, account_of_event(e), e->jid);
    o->name = xstrdup(email);
    o->quiet = true;
    o->json = event_answer_json(status, comment);
    o->seen[0] = e->start, o->seen[1] = e->end;
    if (asked) o->seen[2] = asked->start, o->seen[3] = asked->end;
    free(email);
    // The letter first: if the end comes in between, the calendar still asks, and it is answered once more. The other way round it would say "accepted", and the
    // organiser would never hear of it
    const bool told = reply_send(asked ? asked : e, account_of_guest(e), me, status, comment);
    send_op(o);
    changed();
    return told;
}
// ── Where the calendar cannot say it ────────────────────────────
// A calendar that nobody may write to, a colleague's that we only see, does not say what we have answered. Where one of our own has the same meeting, that one says it: an answer given here is one
// to that (own_copy). Else it is noted, all of a meeting in one list: a line with the day (0: all of it), the answer, what the event said itself then, and when that is over. Answer 0: the
// letter that said it was taken back, and nobody knows what holds
typedef struct { i64 day, until; int said; u32 mark; } Said; // mark: even, of a day that is like the others: from when to when it was. Else of what its own event said: when that says something else it is the newer one
static bool shut(const CalEvent *e) { const Calendar *c = cal_get(e->calendar); return c && c->readonly; }
static bool own_one(const CalEvent *x, const char *me, const Guest *to) { // in a calendar of our own, and the same one of us is asked by the same
    const Account *a = account_of(account_of_event(x));
    return a && !a->parent && !shut(x) && me_in_account(a->id, me) && guest_of(x, me) && same_mail(organiser(x), to);
}
static const CalEvent *own_copy(const CalEvent *e, i64 day) { // day: of a series; then it is that day by itself or the series that has it. NULL: there is none
    const Guest *me = shut(e) ? event_me(e) : NULL, *to = organiser(e);
    const CalEvent *whole = NULL;
    if (!me || !to || !e->uid || !*e->uid) return NULL;
    if (e->recurrence) day = e->recurrence;
    for (int i = 0; (i = with_uid(e->uid, i));) {
        if (event[i]->recurrence != day && (event[i]->recurrence || whole)) continue;
        if (!own_one(event[i], me->email, to)) continue;
        if (event[i]->recurrence == day) return event[i];
        whole = event[i];
    }
    return whole && !exception_at(whole, day) && has_day(whole, day) && !has_time(whole, day) ? whole : NULL;
}
static void said_key(const char *me, const char *to, const char *uid, char out[40]) {
    char name[17];
    answer_name(me, to, &(CalEvent){.uid = (char *)uid}, name);
    snprintf(out, 40, "op-said/%s", name);
}
static char *said_days(const CalEvent *e, const Guest *me, char key[40]) { // malloc'd. NULL: nothing is noted of this one
    const Guest *to = organiser(e);
    if (m.demo || !shut(e) || !me || !to) return NULL;
    said_key(me->email, to->email, e->uid, key);
    char *s = engine_load_blob(key);
    return s ? s : xstrdup("");
}
static const char *said_next(const char *s, Said *x) { // what comes after this line. NULL: there is none
    long long day, until;
    const char *end = s ? strchr(s, '\n') : NULL;
    if (!end || sscanf(s, "%lld %d %u %lld", &day, &x->said, &x->mark, &until) != 4) return NULL;
    x->day = day, x->until = until;
    return end + 1;
}
static bool said_find(const char *s, i64 day, Said *x) { while ((s = said_next(s, x))) if (x->day == day) return true; return false; }
static u32 said_mark(const CalEvent *e) { const Guest *me = event_me(e); return (u32)hash_bytes(&(i64[]){e->start, e->end, me ? me->status : 0}, 3 * sizeof(i64), 11) | 1; }
static u32 day_mark(const CalEvent *e, i64 day) { return (u32)hash_bytes(&(i64[]){day, day + e->end - e->start}, 2 * sizeof(i64), 11) & ~1u; }
static struct { char **of; int n; u64 version; } noted; // by the event, as the lists are on the disk: each is read once until something changes, for the calendar asks in every frame
static void said_forget(void) { for (int i = 0; i < noted.n; i++) free(noted.of[i]); free(noted.of); memset(&noted, 0, sizeof noted); }
static void said_write(const char *key, const char *s, const Said *x) { // what is over goes, and at the start of the program the list with its last line (jmap.c)
    Buf b = {0};
    Said o;
    while ((s = said_next(s, &o))) if (o.day != x->day && o.until > clock_now()) buf_fmt(&b, "%lld %d %u %lld\n", (long long)o.day, o.said, o.mark, (long long)o.until);
    buf_fmt(&b, "%lld %d %u %lld\n", (long long)x->day, x->said, x->mark, (long long)x->until);
    engine_save_blob(key, b.p);
    said_forget();
    buf_free(&b);
}
static i64 all_over(const CalEvent *e) { // when its last day ends. INT64_MAX: it has none, or it is far away
    enum { LOOK = 2000 };
    static i64 at[LOOK];
    const i64 len = MAX(e->end - e->start, 0);
    if (!repeats(e)) return e->end;
    const int n = rrule_expand(e, clock_now() - len, clock_now() + 40 * 366 * (i64)86400, at, LOOK);
    return n == LOOK ? INT64_MAX : n ? at[n - 1] + len : e->end;
}
static const char *said_list(const CalEvent *e) { // NULL: there is none
    char key[40];
    if (!shut(e) || e->id <= 0 || e->id >= n_event) return NULL;
    if (noted.version != cal_version || noted.n < n_event) said_forget(), noted = (typeof(noted)){xcalloc((size_t)n_event, sizeof *noted.of), n_event, cal_version};
    char **s = &noted.of[e->id];
    if (!*s && !(*s = said_days(e, event_me(e), key))) *s = xstrdup("");
    return **s ? *s : NULL;
}
static int said_there(const CalEvent *e, i64 day, const char *s) { // by this list
    Said x;
    if (day && !e->recurrence && event_series(e)) {
        if (s && exception_at(e, day)) return -1;
        if (said_find(s, day, &x) && (!x.mark || x.mark == day_mark(e, day))) return x.said; // a longer one is another question. 0: noted by a Fosta that did not write down from when to when it was
    }
    if (said_find(s, e->recurrence, &x) && x.mark == said_mark(e)) return x.said;
    // The organiser has given that day an entry of its own since, for another room perhaps: it is still the day that was answered as long as it is when it was. What the entry says of us it has from the
    // series, or it says nothing; something else is the newer word. What was said of that day alone goes before what was said of all
    const CalEvent *whole = s && e->recurrence ? master_of(e) : NULL;
    const Guest *me = whole ? event_me(e) : NULL, *there = me ? guest_of(whole, me->email) : NULL;
    if (!there || e->cancelled || (me->status && me->status != there->status) || e->start != e->recurrence || e->end - e->start != whole->end - whole->start) return -1;
    if (said_find(s, e->recurrence, &x)) return !x.mark || x.mark == day_mark(whole, e->recurrence) ? x.said : -1;
    return said_find(s, 0, &x) && x.mark == said_mark(whole) ? x.said : -1;
}
int event_day_said(const CalEvent *e, i64 day) {
    if (!shut(e)) return -1;
    const CalEvent *own = own_copy(e, e->recurrence || event_series(e) ? day : 0);
    return own ? guest_of(own, event_me(e)->email)->status : said_there(e, day, said_list(e));
}
static const char *speak(const char *who) { // gives back who spoke before. The lists are those of one of us
    const char *was = speaks;
    speaks = who;
    said_forget();
    return was;
}
static bool note_answer(const CalEvent *e, i64 day, const CalEvent *asked, int status, const char *comment, bool fresh) { // to an event there. day: of a series that one alone; asked: the letter that it was given to
    const Guest *shown = asked ? event_me(asked) : NULL, *to = organiser(e), *me = shown ? guest_of(e, shown->email) : event_me(e);
    char key[40], *s = said_days(e, me, key);
    const int said = said_there(e, day, s);
    const i64 alone = day ? day : e->recurrence;
    Said o;
    fresh |= alone && said_find(s, alone, &o) && o.said != status; // also to what it was before: the organiser has that
    if (!me || (!fresh && (said < 0 ? me->status : said) == status && !(comment && *comment))) { free(s); was_said = me; return me && to && addr_valid(to->email); }
    const CalEvent plain = plain_day(e, day);
    CalEvent *d = asked ? event_copy(asked) : event_copy(day ? &plain : e);
    if (day) d->recurrence = day;
    const bool told = reply_send(d, account_of_guest(e), me, status, comment);
    if (told && s) said_write(key, s, &(Said){day ? day : e->recurrence, day ? day + e->end - e->start : all_over(e), status, day ? day_mark(e, day) : said_mark(e)});
    for (int i = 0; asked && i < invites.n; i++) if (invites.v[i]->event && one_answer(invites.v[i]->event, asked)) status_set(invites.v[i]->event, me->email, status);
    changed();
    free(s);
    event_free(d);
    return told;
}
// All of a series: also the days that we have answered by themselves, for they say something else here and to the organiser. Not what is over
static bool days_answered(int id, int status, const char *comment) {
    const CalEvent *e = event_get(id);
    const Guest *me = e && !e->recurrence && !e->cancelled ? event_me(e) : NULL, *to = me ? organiser(e) : NULL;
    const i64 now = clock_now();
    bool told = false;
    if (!me) return false;
    char *who = xstrdup(me->email);
    Vec(int) own = {0};
    for (int i = 0; e->uid && (i = with_uid(e->uid, i));) {
        const CalEvent *x = event[i];
        if (!x->recurrence || x->cancelled || x->end <= now || !guest_of(x, who) || !same_mail(organiser(x), to)) continue; // nor is a day that somebody else has asked us to one of these
        if (one_series(x, e) ? own_copy(x, 0) != NULL : !shut(e) || !own_one(x, who, to)) continue; // of a series that we only see, one day may lie in a calendar of ours
        const int said = event_day_said(x, x->recurrence);
        if ((said < 0 ? guest_of(x, who)->status : said) != status) vec_push(&own, i);
    }
    const char *was = speak(who); // another one of us who is asked that day answers for himself
    for (int i = 0; i < own.n; i++) {
        const bool goes = answered(own.v[i], NULL, status, comment, false);
        answer_became(event_get(own.v[i]), goes), told |= goes;
    }
    char key[40], *notes = said_days(e, guest_of(e, who), key); // as they were: each answer writes them anew
    Said x;
    for (const char *s = notes; (s = said_next(s, &x));) {
        const CalEvent plain = plain_day(e, x.day);
        if (!x.day || x.said == status || plain.end <= now || !has_day(e, x.day) || has_time(e, x.day) || exception_at(e, x.day) || own_copy(e, x.day)) continue;
        const bool goes = note_answer(e, x.day, NULL, status, comment, false);
        answer_became(&plain, goes), told |= goes;
    }
    speak(was);
    free(notes), free(who);
    vec_free(&own);
    return told;
}
// Given to our own copy: as the one of us who is asked in that on the screen. In ours another one may be asked as well, and have answered already
static bool own_answer(const CalEvent *e, const CalEvent *own, i64 day, bool all, int status, const char *comment) {
    char *who = xstrdup(event_me(e)->email);
    const char *was = speak(who);
    const bool told = day && !own->recurrence ? event_answer_day(own->id, day, status, comment) : all ? event_answer_all(own->id, status, comment) : event_answer(own->id, status, comment);
    speak(was);
    free(who);
    return told;
}
bool event_answer(int id, int status, const char *comment) {
    const CalEvent *e = event_get(id), *own = e ? own_copy(e, 0) : NULL;
    if (own) return own_answer(e, own, e->recurrence, false, status, comment);
    last = (AnswerWent){0}, was_said = false;
    const bool told = answered(id, NULL, status, comment, false);
    if (told && event_get(id)) answer_became(event_get(id), true);
    return told;
}
bool event_answer_all(int id, int status, const char *comment) {
    const CalEvent *e = event_get(id), *own = e && !e->recurrence ? own_copy(e, 0) : NULL;
    if (own) return own_answer(e, own, 0, true, status, comment);
    if (e && e->recurrence) return event_answer(id, status, comment);
    last = (AnswerWent){0}, was_said = false;
    const bool told = answered(id, NULL, status, comment, false), said = was_said;
    was_said = false;
    const bool days = days_answered(id, status, comment);
    was_said = said && !days; // of the series it had been said before, and it is news for some of its days: then that is what is told
    if (told && event_get(id) && !(said && days)) answer_became(event_get(id), true);
    return told || days;
}
bool event_answer_day(int id, i64 day, int status, const char *comment) { // as to a letter that asks for this day alone
    const CalEvent *e = event_get(id);
    if (!e || e->recurrence || !has_day(e, day) || has_time(e, day)) return false;
    const CalEvent *x = exception_at(e, day), *own = x ? NULL : own_copy(e, day);
    if (x) return event_answer(x->id, status, comment);
    if (own) return own_answer(e, own, day, false, status, comment);
    last = (AnswerWent){0}, was_said = false;
    const CalEvent plain = plain_day(e, day);
    const Guest *me = event_me(e);
    const AnswerDay when = {plain.start, plain.end, plain.all_day};
    if (!me || e->cancelled) return false;
    bool told;
    if (shut(e)) told = note_answer(e, day, NULL, status, comment, false);
    else if (me->status == status && !(comment && *comment)) was_said = true, told = true;
    else {
        CalEvent *d = event_copy(&plain);
        d->recurrence = day;
        act_begin();
        act_quiet = answer_makes = true, told_by = BY_LETTER;
        id = event_save(d, 1, day);
        event_free(d);
        answer_makes = false;
        act_quiet = false, told_by = BY_HAND;
        act_end(NULL);
        told = answered(id, NULL, status, comment, true);
    }
    if (told && was_said) last.said[last.n_said++] = when; else if (told) last.told[last.n_told++] = when;
    return told;
}
// Which event it was stands in the letter itself, so it is known after a new start as well (707)
int event_answer_back(int outbox) {
    const char *whole = outbox_message(outbox);
    char *text = whole ? xstrdup(whole) : NULL;
    Mime *mail = text ? mime_parse(text, strlen(text)) : NULL;
    CalEvent **v = NULL;
    char method[16] = "";
    int n = 0, was = 2;
    for (const Mime *p = mail; p && !n; p = p->child ? p->child : p->next) if (str_istarts(p->type, "text/calendar") && p->body.n) n = ics_parse(p->body.p, p->body.n, &v, method);
    Draft old = {0};
    if (!mail_unsend(outbox, &old)) was = 0;
    const CalEvent *asked = was && n && str_ieq(method, "REPLY") ? v[0] : NULL;
    const char *me = NULL;
    int told = 0;
    for (int i = 0; asked && i < asked->guests.n; i++) if (!asked->guests.v[i].organizer) me = asked->guests.v[i].email, told = asked->guests.v[i].status;
    if (me && asked->uid) {
        char key[40], *notes = NULL;
        Said x;
        if (!m.demo && organiser(asked)) said_key(me, organiser(asked)->email, asked->uid, key), notes = engine_load_blob(key);
        if (told && said_find(notes, asked->recurrence, &x) && x.said == told) x.said = 0, said_write(key, notes, &x), was = 1; // else a later one is noted, and that counts
        free(notes);
        CalEvent *e = event_get(event_find(old.account, asked->uid, asked->recurrence)); // also a day whose series is not here
        if (e && (e->recurrence != asked->recurrence || shut(e))) e = NULL;
        const Guest *is = e ? event_me(e) : NULL;
        if (is && is->status != told) {} // another answer has been given since, and that one counts
        else if (e) {
            status_set(e, me, 0);
            Op *o = op_new(OP_ANSWER, account_of_event(e));
            op_id(o, &o->jids, &o->n, account_of_event(e), e->jid);
            o->name = xstrdup(me);
            o->quiet = true;
            o->json = event_answer_json(0, NULL);
            send_op(o);
            was = 1;
        }
        for (int i = 0; i < invites.n && (was == 1 || !is); i++) if (invites.v[i]->event && str_eq(invites.v[i]->event->uid, asked->uid) && invites.v[i]->event->recurrence == asked->recurrence) status_set(invites.v[i]->event, me, 0), was = 1;
        changed();
    }
    if (was) mail_have_again(mail_taken_back()); // last of all: until here the outbox says at the next start that it was taken back
    draft_free(&old);
    for (int i = 0; i < n; i++) ics_event_free(v[i]);
    free(v);
    if (mail) mime_free(mail);
    free(text);
    return was;
}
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
static bool day_out(const CalEvent *e, const CalEvent *known) { // the organiser has taken a day out that is in the calendar still (835)
    for (int i = 0; i < e->exdates.n; i++) if (!has_time(known, e->exdates.v[i]) && has_day(known, e->exdates.v[i])) return true;
    return false;
}
static int version_order(const CalEvent *e, const CalEvent *known) { // RFC 5546: first the sequence, then the stamp. 0: both are the same
    bool bare = known->cancelled && !known->sequence && known->stamp; // Stalwart forgets the number when it calls an event off by itself
    if (bare && !e->cancelled && e->stamp == known->stamp) return -1; // the version that was called off has the same stamp: its letter is no news, and a yes to it would bring the meeting back (1089)
    if (e->sequence != known->sequence && !bare) return e->sequence > known->sequence ? 1 : -1;
    return !e->stamp || !known->stamp || e->stamp == known->stamp ? 0 : e->stamp > known->stamp ? 1 : -1;
}
static void of_letter(CalEvent *c, const Invite *v, const Email *e) { // what the letter says of an event in it
    c->id = 0;
    c->letter = e->id;
    // None, or one from the future (a wrong clock, or somebody who wants all later letters to look old): the letter's own date
    // counts, and of the two the one that its sender could not choose is the last word
    if (!c->stamp) c->stamp = e->sent;
    if (!c->stamp || (e->date && c->stamp > e->date + 86400)) c->stamp = e->date;
    if (str_ieq(v->method, "CANCEL")) c->cancelled = true;
}
static const Invite *brought(const CalEvent *e) { // the letter that says this
    const Invite *v = e->letter ? invite_for(e->letter) : NULL;
    return v && v->event && one_answer(v->event, e) ? v : NULL;
}
CalEvent *event_letter_day(const CalEvent *e, int i) {
    const Invite *v = brought(e);
    const Email *l = v ? email_get(e->letter) : NULL;
    if (!l || i >= v->days.n) return NULL;
    CalEvent *c = event_copy(v->days.v[i]);
    of_letter(c, v, l);
    c->calendar = e->calendar;
    const Guest *me = event_me(e);
    for (int k = 1; me && k < c->guests.n; k++) if (str_ieq(c->guests.v[k].email, me->email)) { Guest g = c->guests.v[k]; c->guests.v[k] = c->guests.v[0], c->guests.v[0] = g; }
    if (me && !event_same_guest(e, c)) { // for another one of us, or for nobody
        const int account = invited_account(c, l->account);
        if (account) c->calendar = calendar_in(account);
    }
    return c;
}
bool event_same_guest(const CalEvent *e, const CalEvent *day) { // one click is the word of one guest
    const Invite *v = e->letter ? invite_for(e->letter) : NULL;
    const Guest *a = event_me(e);
    const char *who = speaks;
    speaks = NULL; // for whom that day is says the day, as on the card, also while another one of us answers
    const Guest *b = event_me(day);
    speaks = who;
    return (v && str_ieq(v->method, "REPLY")) || (a && b ? str_ieq(a->email, b->email) && account_of_guest(e) == account_of_guest(day) : a == b);
}
static bool moved_from(const CalEvent *e, const CalEvent *there) { return there->start != e->start || there->end != e->end || there->all_day != e->all_day || !same_words(there->place, e->place) || there->cancelled != e->cancelled; }
static bool days_news(const CalEvent *e) { // does the letter tell of its other days what the calendar does not know?
    bool news = false;
    CalEvent *d;
    for (int i = 0; !news && (d = event_letter_day(e, i)); i++, event_free(d)) {
        if (e->recurrence && !event_same_guest(e, d)) continue;
        d->calendar = e->calendar; // of a series the calendar wants to know it also when somebody else is asked to that day
        const CalEvent *known = event_get(event_known(d));
        if (!known) news = !d->cancelled; // one that is off and is not here is no news
        else if (known->recurrence) news = version_order(d, known) > 0 && moved_from(d, known);
        else { const CalEvent plain = plain_day(known, d->recurrence); news = !has_time(known, d->recurrence) && moved_from(d, &plain); }
    }
    return news;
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
    bool moved = there.start != e->start || there.end != e->end || there.all_day != e->all_day || !same_words(there.place, e->place) || known->cancelled || (!e->recurrence && (!same_days(e, known) || day_out(e, known)));
    if (!moved && order >= 0 && days_news(e)) return 1;
    if (!moved && (!order || same_words(there.title, e->title))) return 0; // a title that we have changed ourselves is no question
    return order ? order : 3;
}
// before: its days as they were here until now. Where one of them had an answer of its own that was another one, the organiser has that, so he hears of it
static void days_follow(const CalEvent *asked, int id, int status, const char *comment, CalEvent *const *before, int n) { // the series is in the calendar and answered: so are the days that came in the same letter
    const CalEvent *series = event_get(id);
    const Guest *we = event_me(asked);
    Steps p = {0};
    CalEvent *d;
    Vec(CalEvent *) news = {0};
    if (!series || series->recurrence) return;
    act_begin();
    act_quiet = true;
    for (int i = 0; (d = event_letter_day(asked, i)); i++) {
        const CalEvent *known = exception_at(series, d->recurrence), *ours = known ? known : series; // the reminders are ours
        if (known && version_order(d, known) < 0) { event_free(d); continue; }
        d->calendar = series->calendar;
        d->alarms.n = 0;
        for (int k = 0; k < ours->alarms.n; k++) vec_push(&d->alarms, ours->alarms.v[k]);
        int told = 0; // to an earlier version: that is not our answer any more, and the organiser may have it still
        for (int b = 0; b < n; b++) { // the same version: what another one of us has answered for that day stands
            if (before[b]->recurrence != d->recurrence) continue;
            const Guest *was = we && same_mail(organiser(before[b]), organiser(d)) ? guest_of(before[b], we->email) : NULL;
            if (was && was->status) told = was->status;
            if (version_order(d, before[b])) continue;
            for (int k = 0; k < d->guests.n; k++) {
                const Guest *there = guest_of(before[b], d->guests.v[k].email);
                if (there && there->status && me_in_account(account_of_event(before[b]), there->email)) d->guests.v[k].status = there->status, d->my_status = before[b]->my_status;
            }
        }
        const Guest *me = event_me(d);
        if (me && we && !d->cancelled && str_ieq(me->email, we->email)) { // not one that is called off, nor another one of us
            const int said = me->status ? me->status : told;
            const bool other = said && said != status;
            if (!other || d->end > clock_now()) status_set(d, me->email, status); // what is over stays as it was told
            if (other && d->end > clock_now()) vec_push(&news, event_copy(d));
        }
        step(&p, known ? known->id : step_new(&p), d);
    }
    steps_do(&p);
    act_quiet = false;
    act_end(NULL);
    steps_free(&p);
    for (int i = 0; i < news.n; i++) {
        const bool goes = reply_send(news.v[i], account_of_guest(news.v[i]), event_me(news.v[i]), status, comment);
        answer_day(goes ? last.told : last.missed, goes ? &last.n_told : &last.n, news.v[i]);
        event_free(news.v[i]);
    }
    vec_free(&news);
}
static void days_noted_follow(const CalEvent *asked, const CalEvent *series, int status, const char *comment) { // the same where nothing can be written: what was said of them alone, here and to the organiser
    CalEvent *d;
    for (int i = 0; (d = event_letter_day(asked, i)); i++, event_free(d)) {
        if (d->cancelled || d->end <= clock_now() || !event_same_guest(asked, d)) continue;
        const CalEvent *x = exception_at(series, d->recurrence), *on = x ? x : series;
        const Guest *me = event_me(d), *there = guest_of(on, me->email);
        int said = event_day_said(on, d->recurrence);
        if (said < 0 && x && there) said = there->status;
        Said o;
        if ((said <= 0 || !x) && said_find(said_list(on), d->recurrence, &o)) said = o.said; // to an earlier version of it: that is what the organiser has, whatever was said to the others
        if (!there || said <= 0 || said == status) continue;
        const bool goes = note_answer(on, x ? 0 : d->recurrence, d, status, comment, false);
        answer_day(goes ? last.told : last.missed, goes ? &last.n_told : &last.n, d);
    }
}
static bool answer_to(const CalEvent *asked, int status, const char *comment) {
    int account = account_of_guest(asked), id = event_known(asked);
    const Guest *me = event_me(asked);
    const CalEvent *known = event_get(id);
    int version = event_version(asked);
    if (!me || asked->cancelled || version == 2 || version < 0) return false;
    CalEvent *series = asked->recurrence ? event_get(event_in(account, asked->uid)) : NULL;
    const bool closed = known && shut(known) && !m.demo; // nothing can be saved there
    bool day = series && id == series->id, fresh = !known || (day && !closed) || version > 0;
    Vec(CalEvent *) days = {0}; // a day that came alone goes when its series is saved
    for (int i = 0; !asked->recurrence && asked->uid && (i = with_uid(asked->uid, i));) if (event[i]->recurrence && account_of_event(event[i]) == account) vec_push(&days, event_copy(event[i]));
    if (!closed && (fresh || version_order(asked, known) > 0)) { // the last: sent once more with the same words, which makes what lies between them old
        CalEvent *t = event_copy(asked);
        if (!t->calendar) t->calendar = calendar_in(account);
        if (known) { // the reminders are ours
            t->calendar = known->calendar;
            t->alarms.n = 0;
            for (int i = 0; i < known->alarms.n; i++) vec_push(&t->alarms, known->alarms.v[i]);
        }
        t->id = day ? series->id : id;
        act_begin();
        act_quiet = true, told_by = BY_LETTER;
        id = t->calendar ? event_save(t, day ? 1 : 0, asked->recurrence) : 0;
        act_quiet = false, told_by = BY_HAND;
        act_end(NULL); // no Undo: the organiser cannot be told that nothing was said. Another answer takes this one back
        event_free(t);
    }
    else if (!closed && known && !guest_of(known, me->email) && cal_get(known->calendar) && !cal_get(known->calendar)->readonly) { // the same version, and another address of ours is asked by it: it comes to the guests that are here
        CalEvent *t = event_copy(known);
        vec_push(&t->guests, ((Guest){.name = dup_or(me->name), .email = xstrdup(me->email), .optional = me->optional}));
        act_begin();
        act_quiet = true, told_by = BY_LETTER;
        id = event_save(t, 0, 0);
        act_quiet = false, told_by = BY_HAND;
        act_end(NULL);
        event_free(t);
        fresh = true;
    }
    if (id && guest_of(event_get(id), me->email)) {
        const bool told = answered(id, asked, status, comment, fresh);
        const bool was = was_said;
        if (!asked->recurrence && closed) days_noted_follow(asked, known, status, comment);
        else if (!asked->recurrence) days_follow(asked, id, status, comment, days.v, days.n), days_out_again();
        was_said = was;
        for (int i = 0; i < days.n; i++) event_free(days.v[i]);
        vec_free(&days);
        return told;
    }
    for (int i = 0; i < days.n; i++) event_free(days.v[i]);
    vec_free(&days);
    // This account has no calendar, or only one that cannot be written to. The answer goes out all the same, and is known as long as Fosta runs
    for (int i = 0; i < invites.n; i++) if (invites.v[i]->event && one_answer(invites.v[i]->event, asked)) status_set(invites.v[i]->event, me->email, status);
    changed();
    return reply_send(asked, account, me, status, comment);
}
static void called_off(const CalEvent *asked);
static bool answer_all(const CalEvent *asked, int status, const char *comment) {
    last = (AnswerWent){0}, was_said = false;
    const bool told = answer_to(asked, status, comment);
    if (told) answer_became(asked, true);
    CalEvent *d;
    for (int i = 0; asked->recurrence && (d = event_letter_day(asked, i)); i++, event_free(d)) { // several days without their series: each has its own answer
        if (!event_same_guest(asked, d)) continue;
        was_said = false;
        if (d->cancelled) called_off(d);
        else answer_became(d, answer_to(d, status, comment));
    }
    if (!told && (last.n || last.n_told || last.n_said)) answer_became(asked, false);
    return told;
}
bool event_answer_as(const CalEvent *asked, const CalEvent *shown, int status, const char *comment) {
    const Guest *me = event_me(shown);
    char *who = me ? xstrdup(me->email) : NULL;
    CalEvent *as = event_copy(asked);
    if (me && !guest_of(as, me->email)) vec_push(&as->guests, ((Guest){.name = dup_or(me->name), .email = xstrdup(me->email), .optional = me->optional}));
    speak(who);
    const bool told = answer_all(as, status, comment);
    speak(NULL);
    event_free(as);
    free(who);
    return told;
}
bool event_answer_to(const CalEvent *asked, int status, const char *comment) { return event_answer_as(asked, asked, status, comment); }
static void called_off(const CalEvent *asked) {
    int id = event_known(asked);
    const CalEvent *e = event_get(id);
    int version = event_version(asked);
    if (!e || !event_foreign(e) || version == 2 || version < 0) return; // an old letter: it has been set up anew since
    if (asked->recurrence && !e->recurrence && has_time(e, asked->recurrence)) return; // that day is gone already
    act_quiet = true;
    event_delete(id, asked->recurrence && event_series(e) ? 1 : 0, asked->recurrence); // a day, whether it had been changed or not; else all there is
    act_quiet = false;
}
static const Guest *who_said(const CalEvent *e) { for (int i = 0; i < e->guests.n; i++) if (!e->guests.v[i].organizer && e->guests.v[i].status) return &e->guests.v[i]; return NULL; }
static bool said_of(const CalEvent *e, GuestSaid *out) {
    const Guest *who = who_said(e);
    if (!who || !cal_get(e->calendar)) return false;
    const CalEvent *known = event_get(event_known(e));
    if (known && (event_foreign(known) || (e->recurrence && !known->recurrence && has_time(known, e->recurrence)))) known = NULL;
    *out = (GuestSaid){.event = known ? known->id : 0, .who = who, .said = who->status, .has = -1};
    if (!known) return e->start > 0;
    const Guest *there = guest_of(known, who->email);
    if (there) out->has = there->status;
    const CalEvent is = e->recurrence && !known->recurrence ? plain_day(known, e->recurrence) : *known;
    if (!e->start) out->old = e->sequence < known->sequence; // not every program says when it was
    else if (repeats(&is)) out->old = e->sequence < known->sequence && !has_day(&is, e->start);
    else out->old = e->start != is.start || (e->end > e->start && e->end != is.end);
    return true;
}
bool event_said(const CalEvent *e, GuestSaid *out) {
    if (!said_of(e, out)) return false;
    GuestSaid s;
    CalEvent *d;
    for (int i = 0; (d = event_letter_day(e, i)); i++, event_free(d)) out->more += said_of(d, &s) && s.has >= 0 && s.has != s.said;
    return true;
}
// The answer that counts is the last letter of this guest that names this event and says what the calendar has. It is known by the event's uid, and so all his letters with an invitation in them are
// gone through, the last ones first, a few at a time where they have to be fetched
static struct { u64 at; Ints letters; Vec(struct LateOne { int id; u64 who; bool late; }) v; } lates; // what was found, as long as nothing changes. letters: all that may be an answer
static int newer_letter(const void *a, const void *b) { const i64 x = email_get(*(const int *)a)->date, y = email_get(*(const int *)b)->date; return (x < y) - (x > y); }
static bool on_its_way(int letter) { const Invite *v = invite_for(letter); const Email *e = email_get(letter); return v && !v->event && !v->lost && (v->asked || e->body == BODY_NONE || e->body == BODY_LOADING); }
bool event_late(const CalEvent *e, const Guest *g) {
    enum { AT_ONCE = 8 };
    if (!e->id || !g->email || g->organizer || !g->status || event_foreign(e)) return false;
    const u64 who = hash_str(g->email);
    if (lates.at != mail_version() || !lates.letters.cap) {
        lates.at = mail_version(), lates.v.n = lates.letters.n = 0;
        for (int i = 1; i < m.n_em; i++) { const Email *l = email_get(i); if (l && l->flags & F_INVITE && l->from.n) vec_push(&lates.letters, i); }
    }
    for (int i = 0; i < lates.v.n; i++) if (lates.v.v[i].id == e->id && lates.v.v[i].who == who) return lates.v.v[i].late;
    Ints his = {0};
    for (int i = 0; i < lates.letters.n; i++) { const Email *l = email_get(lates.letters.v[i]); if (l && str_ieq(l->from.v[0].email, g->email)) vec_push(&his, lates.letters.v[i]); }
    if (his.n) qsort(his.v, (size_t)his.n, sizeof *his.v, newer_letter);
    int coming = 0;
    bool late = false, over = false;
    for (int i = 0; i < his.n && !over && coming < AT_ONCE; i++) {
        CalEvent c = {0}, *d;
        char method[16] = "";
        if (!event_from_email(his.v[i], &c, method)) { coming += on_its_way(his.v[i]); continue; } // CH_BODY when it is here
        for (int k = -1; str_ieq(method, "REPLY") && str_eq(c.uid, e->uid) && (d = k < 0 ? event_copy(&c) : event_letter_day(&c, k)); k++) {
            GuestSaid s;
            if (!over && d->recurrence == e->recurrence && said_of(d, &s) && s.said == g->status) over = true, late = s.old;
            event_free(d);
        }
        event_clear(&c); free(c.jid);
    }
    vec_free(&his);
    late &= !coming; // a newer one may say otherwise
    vec_push(&lates.v, ((struct LateOne){e->id, who, late}));
    return late;
}
bool event_day_new(const CalEvent *e) { return e->recurrence && !e->cancelled && !event_known(e) && day_alone(account_of_guest(e), e->uid, 0); }
static void said_enter(const CalEvent *e, bool in) {
    GuestSaid s;
    if (!said_of(e, &s) || s.has < 0 || s.has == (in ? s.said : 0)) return;
    const CalEvent *known = event_get(s.event);
    const bool day = e->recurrence && !known->recurrence; // it was like the others until now
    CalEvent *is = day ? exception_of(known, e->recurrence) : event_copy(known);
    for (int i = 0; i < is->guests.n; i++) if (str_ieq(is->guests.v[i].email, s.who->email)) is->guests.v[i].status = in ? s.said : 0;
    Steps p = {0};
    step(&p, day ? step_new(&p) : s.event, is);
    steps_do(&p);
    steps_free(&p);
}
void event_said_enter(const CalEvent *e, bool in) {
    const Guest *who = who_said(e);
    if (!who) return;
    char name[400];
    snprintf(name, sizeof name, in ? tr("Entered the answer of %s") : tr("Took out the answer of %s"), who->name && *who->name ? who->name : who->email);
    CalEvent *d;
    act_begin();
    act_quiet = true;
    said_enter(e, in);
    for (int i = 0; (d = event_letter_day(e, i)); i++, event_free(d)) said_enter(d, in);
    act_quiet = false;
    act_end("%s", name);
}
void event_called_off(const CalEvent *asked) {
    Vec(CalEvent *) days = {0}; // several of them can be called off in one letter
    CalEvent *d;
    for (int i = 0; asked->recurrence && (d = event_letter_day(asked, i)); i++) if (event_same_guest(asked, d)) vec_push(&days, d); else event_free(d);
    char name[400];
    snprintf(name, sizeof name, tr("Deleted %s"), asked->title && *asked->title ? asked->title : tr("the event"));
    if (days.n) act_group_begin();
    called_off(asked);
    for (int i = 0; i < days.n; i++) called_off(days.v[i]), event_free(days.v[i]);
    if (days.n) act_group_end(name);
    vec_free(&days);
}

// ── What lies between two times ─────────────────────────────────
static int occ_cmp(const void *a, const void *b) {
    const Occurrence *x = a, *y = b;
    if (x->start != y->start) return x->start < y->start ? -1 : 1;
    if (x->end != y->end) return x->end > y->end ? -1 : 1; // the longer one first
    return x->event - y->event;
}
typedef Vec(Occurrence) Occs;
typedef Vec(CalEvent *) Changed; // the occurrences that have an exception of their own
static Changed changed_days(void) {
    Changed ex = {0};
    for (int i = 1; i < n_event; i++) if (event[i] && event[i]->recurrence) vec_push(&ex, event[i]);
    return ex;
}
static bool in_sight(const CalEvent *e) { const Calendar *c = e ? cal_get(e->calendar) : NULL; return c && c->visible; }
static void occurrences(const CalEvent *e, i64 from, i64 to, const Changed *ex, Occs *out) {
    enum { MOST = 4096 };
    static i64 at[MOST];
    i64 len = MAX(e->end - e->start, 0);
    if (e->recurrence || (!repeats(e) && !e->exdates.n && !ex->n)) {
        if (e->start < to && (e->start + len > from || (!len && e->start >= from))) vec_push(out, ((Occurrence){e->id, e->start, e->start + len, event_day_said(e, e->recurrence) + 1}));
        return;
    }
    int n = rrule_expand(e, from - len, to, at, MOST);
    const bool ask = shut(e);
    for (int k = 0; k < n; k++) {
        i64 s = at[k];
        if (s >= to || (len ? s + len <= from : s < from)) continue;
        bool skip = false;
        for (int x = 0; x < e->exdates.n && !skip; x++) skip = e->exdates.v[x] == s;
        for (int x = 0; x < ex->n && !skip; x++) skip = ex->v[x]->recurrence == s && ex->v[x]->calendar == e->calendar && str_eq(ex->v[x]->uid, e->uid);
        if (!skip) vec_push(out, ((Occurrence){e->id, s, s + len, ask ? event_day_said(e, s) + 1 : 0}));
    }
}
bool event_begins(const CalEvent *e, i64 start) {
    Occs o = {0};
    Changed ex = changed_days();
    bool there = false;
    occurrences(e, start, start + 1, &ex, &o);
    for (int i = 0; i < o.n; i++) there |= o.v[i].start == start;
    vec_free(&o); vec_free(&ex);
    return there;
}
static void collect(i64 from, i64 to, Occs *out) {
    Changed ex = changed_days();
    for (int i = 1; i < n_event; i++) if (in_sight(event[i])) occurrences(event[i], from, to, &ex, out);
    vec_free(&ex);
    if (out->n) qsort(out->v, (size_t)out->n, sizeof(Occurrence), occ_cmp);
}
static struct { i64 from, to; u64 version; Occs occ; } ranges[4]; // views ask for the same in every frame
static int next_range;
int cal_range_all(i64 from, i64 to, const Occurrence **out) {
    if (to <= from) return 0;
    typeof(&ranges[0]) r = NULL;
    for (int i = 0; i < COUNT(ranges); i++) if (ranges[i].version == cal_version && ranges[i].from == from && ranges[i].to == to) r = &ranges[i];
    if (!r) {
        r = &ranges[next_range++ % COUNT(ranges)];
        r->occ.n = 0;
        r->from = from; r->to = to; r->version = cal_version;
        collect(from, to, &r->occ);
    }
    *out = r->occ.v;
    return r->occ.n;
}
int cal_range(i64 from, i64 to, Occurrence *out, int max) {
    const Occurrence *v;
    const int n = CLAMP(cal_range_all(from, to, &v), 0, MAX(max, 0));
    if (n > 0) memcpy(out, v, (size_t)n * sizeof *out);
    return n;
}
static int due_cmp(const void *a, const void *b) { const Due *x = a, *y = b; return x->at != y->at ? (x->at > y->at) - (x->at < y->at) : x->event != y->event ? x->event - y->event : (x->start > y->start) - (x->start < y->start); }
int cal_due(i64 after, i64 until, Due *out, int max) {
    Vec(Due) due = {0};
    Occs occ = {0};
    Changed ex = changed_days();
    for (int i = 1; i < n_event; i++) {
        const CalEvent *e = event[i];
        for (int k = 0; in_sight(e) && k < e->alarms.n; k++) { // each looks as far ahead as it has to
            const i64 before = (i64)e->alarms.v[k] * 60, day = e->all_day ? 86400 : 0; // a whole day begins with the day here
            occ.n = 0;
            occurrences(e, after + before - day, until + before + day + 1, &ex, &occ);
            for (int o = 0; o < occ.n; o++) {
                int d[6];
                i64 begins = occ.v[o].start;
                if (e->all_day) zone_from_utc("UTC", begins, d), begins = zone_to_utc(NULL, d[0], d[1], d[2], 0, 0, 0);
                if (begins - before > after && begins - before <= until) vec_push(&due, ((Due){i, occ.v[o].start, begins - before, occ.v[o].says}));
            }
        }
    }
    if (due.n) qsort(due.v, (size_t)due.n, sizeof *due.v, due_cmp);
    const int n = MIN(due.n, max);
    if (n > 0) memcpy(out, due.v, (size_t)n * sizeof *out);
    vec_free(&due); vec_free(&occ); vec_free(&ex);
    return MAX(n, 0);
}
int event_conflicts(i64 from, i64 to, int except) {
    int n = 0;
    Occs o = {0};
    if (to <= from) return 0;
    collect(from, to, &o);
    for (int i = 0; i < o.n; i++) {
        const CalEvent *e = event[o.v[i].event];
        n += e->id != except && e->busy && !e->cancelled && !e->all_day && event_says(e, o.v[i].says) != 2 && o.v[i].start < o.v[i].end;
    }
    vec_free(&o);
    return n;
}

// ── Invitations in letters ──────────────────────────────────────
static void invite_take(Invite *v, CalEvent **all, int n) { // the series, wherever it stands, and the days of it that are not like the others. A day of somebody else is none of them, whatever it calls itself: one answer goes to one organiser
    int main = 0;
    if (n > 0 && !v->event && !*v->method) memcpy(v->method, v->head, sizeof v->method);
    for (int i = n; i-- > 0;) if (!all[i]->cancelled) main = i; // of single days the first that takes place, for the buttons are for that
    for (int i = n; i-- > 0;) if (!all[i]->recurrence) main = i;
    for (int i = 0; i < n; i++) {
        if (v->event || i == main) continue;
        bool ours = all[i]->recurrence && str_eq(all[i]->uid, all[main]->uid) && same_mail(organiser(all[i]), organiser(all[main])) && (!str_ieq(v->method, "REPLY") || same_mail(who_said(all[i]), who_said(all[main])));
        if (all[i]->recurrence == all[main]->recurrence) ours = false; // the same day once more: one answer is enough
        for (int k = 0; k < v->days.n; k++) ours &= v->days.v[k]->recurrence != all[i]->recurrence;
        if (ours) vec_push(&v->days, all[i]);
        else event_free(all[i]), v->others++;
    }
    if (n > 0 && !v->event) v->event = all[main]; else for (int i = 0; i < n; i++) event_free(all[i]);
    if (n > 0) free(all);
}
static void invite_read(Invite *v, const char *p, size_t n) {
    CalEvent **all = NULL;
    int k = ics_parse(p, n, &all, v->method);
    invite_take(v, all, k);
}
typedef struct { int email, n; Buf file; CalEvent **all; char method[16]; } InviteJob;
static void invite_done(void *user) {
    InviteJob *j = user;
    Invite *v = invite_for(j->email); // it may be gone by now
    if (v && !v->event && j->n > 0) {
        memcpy(v->method, j->method, sizeof v->method);
        invite_take(v, j->all, j->n);
        j->n = 0;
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
int event_letter_days(const CalEvent *e) { const Invite *v = brought(e); return v ? v->days.n : 0; }
int event_letter_others(const CalEvent *e) { const Invite *v = brought(e); return v ? v->others : 0; }
bool event_dates_in(const Attachment *f) { return f->type && (str_istarts(f->type, "text/calendar") || str_istarts(f->type, "application/ics") || str_ends(f->name ? f->name : "", ".ics")); }
bool event_letter_file(int email, int at, bool within) {
    const Invite *v = invite_for(email);
    return !v || !v->event || (!v->others && v->days.n <= LETTER_DAYS && v->file == at && v->within == within);
}
int event_unread(int email) { const Invite *v = invite_for(email); return !v || v->event ? 0 : v->lost ? v->lost : v->slow ? 2 : 0; }
void event_again(int email) {
    Invite *v = invite_for(email);
    if (v && v->lost && !v->event) v->asked = v->slow = false, v->lost = 0, touch(CH_BODY);
}
void event_letter_brings(int email, int at, const void *p, size_t n) {
    Invite *v = invite_for(email);
    if (!v) { v = xcalloc(1, sizeof *v); v->email = email; vec_push(&invites, v); }
    if (v->event || v->asked || n > 4 << 20) return;
    v->asked = v->within = true, v->file = at;
    invite_got(p, n, NULL, (void *)(intptr_t)email);
}
static bool sent_to(const Addrs *a, const char *email) { for (int i = 0; i < a->n; i++) if (str_ieq(a->v[i].email, email)) return true; return false; }
int event_from_email(int id, CalEvent *out, char method[16]) {
    Email *e = email_get(id);
    if (!e) return 0;
    Invite *v = invite_for(id);
    if (e->body == BODY_NONE && e->flags & F_INVITE) mail_want_body(id); // says CH_BODY when it is here
    if (!v) { v = xcalloc(1, sizeof *v); v->email = id; vec_push(&invites, v); }
    for (int i = 0, at = 0; !v->event && !v->asked && i < e->files.n; i++) {
        const Attachment *f = &e->files.v[i];
        if (!event_dates_in(f)) continue;
        v->file = at++, v->within = false;
        if (f->size > 4 << 20) { if (!v->lost) v->lost = 2; continue; }
        v->lost = 0;
        memcpy(v->head, f->method, sizeof v->head);
        const Buf *b = m.demo ? demo_data(f->blob) : NULL;
        if (b) invite_read(v, b->p, b->n);
        else { v->asked = true; mail_blob(id, f->blob, invite_got, (void *)(intptr_t)id); } // CH_BODY when it is here
    }
    if (!v->event) return 0;
    if (!v->event->uid || !*v->event->uid) { // it has no name of its own: then one out of its letter and of what tells meetings apart, for a program may give many letters one Message-ID. It is the same at each start (a second look finds it in the calendar, and an answer replaces only its own)
        u8 sum[32];
        char uid[60];
        Buf b = {0};
        buf_fmt(&b, "%s\n%s\n%lld %lld\n%s", e->message_id && *e->message_id ? e->message_id : e->jid ? e->jid : "", organiser(v->event) ? organiser(v->event)->email : "", (long long)v->event->start, (long long)v->event->recurrence, v->event->title ? v->event->title : "");
        sha256(b.p ? b.p : "", b.n, sum);
        buf_free(&b);
        for (int i = 0; i < 16; i++) snprintf(uid + 2 * i, 3, "%02x", sum[i]);
        snprintf(uid + 32, sizeof uid - 32, "@letter.invalid");
        set_str(&v->event->uid, uid);
        for (int i = 0; i < v->days.n; i++) set_str(&v->days.v[i]->uid, uid);
    }
    day_of_series(v->event, invited_account(v->event, e->account));
    for (int i = 0; i < v->days.n; i++) day_of_series(v->days.v[i], invited_account(v->days.v[i], e->account));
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
    of_letter(c, v, e);
    const CalEvent *known = event_get(event_known(c));
    if (known) {
        int version = event_version(c);
        c->calendar = known->calendar;
        c->cancelled = (known->cancelled && version <= 0) || (c->cancelled && version != 2 && event_foreign(known)); // version -1 with it: an old one, set up anew since
        if (version <= 0) c->my_status = event_my_answer(known, c);
        c->id = known->id;
    } else if (event_me(c)) c->my_status = event_me(c)->status;
    *out = *c;
    free(c); // what it holds belongs to `out` now
    if (method) snprintf(method, 16, "%s", v->method);
    return 1;
}

// ── From and to files ───────────────────────────────────────────
static Vec(int) imported; // by the last cal_import
static Vec(int) imported_series; // those of them that are now as the file has them
static int came_new, came_newer; // of them; the others were there as they are
int cal_imported(const int **ids) { *ids = imported.v; return imported.n; }
void cal_brought(int *fresh, int *newer, int *known) { *fresh += came_new; *newer += came_newer; *known += imported.n - came_new - came_newer; }
double import_seconds(size_t n) { // a file that somebody chose is waited for, but not for ever
    #ifdef __SANITIZE_ADDRESS__
    return 10 * (2 + (double)n / 4e6); // where the same work takes ten times as long
    #else
    return 2 + (double)n / 4e6;
    #endif
}
extern __typeof(ics_cut) ics_cut __attribute__((weak)); // tests without pim
typedef struct { CalEvent **v; int n; char err[256]; } CalRead; // n -1: err says why
void *cal_read_text(const char *p, size_t n) {
    CalRead *r = xcalloc(1, sizeof *r);
    char method[16] = "";
    r->n = ics_foreign(p, n, &r->v, method, import_seconds(n));
    if (r->n < 0) snprintf(r->err, sizeof r->err, "%s", tr("This file could not be read."));
    else if (ics_cut && *ics_cut()) {
        snprintf(r->err, sizeof r->err, tr("There are more than %d events in this file. Nothing was imported. Split it into smaller files."), ICS_MOST);
        for (int i = 0; i < r->n; i++) event_free(r->v[i]);
        free(r->v), r->v = NULL, r->n = -1;
    }
    return r;
}
void *cal_read(const char *path) {
    Map f = map_file(path);
    CalRead *r = f.p ? cal_read_text((const char *)f.p, f.n) : xcalloc(1, sizeof *r);
    if (!f.p) file_unread(path, r->err), r->n = -1;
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
bool event_proposed(const CalEvent *e) { const Invite *v = e->letter ? invite_for(e->letter) : NULL; return v && str_ieq(v->method, "COUNTER"); }
static int same_event(const CalEvent *e, int calendar) { // the one with this uid in the account of that calendar, where a server takes only one, in that calendar if it can be; 0: none
    const int account = cal_get(calendar)->account;
    int id = 0;
    for (int i = 0; (i = with_uid(e->uid, i));) {
        if (event[i]->recurrence || account_of_event(event[i]) != account) continue;
        if (event[i]->calendar == calendar) return i;
        if (!id) id = i;
    }
    return id;
}
static void bring(int id, CalEvent *e) { // id: what it is here; 0: it is new
    const CalEvent *known = event_get(id);
    bool wanted = true;
    if (known) {
        e->calendar = known->calendar; // it stays where somebody has put it
        for (int i = 0; !e->alarms.n && i < known->alarms.n; i++) vec_push(&e->alarms, known->alarms.v[i]); // a file without reminders does not take ours away
        const Guest *me = event_me(e);
        if (me && !me->status && known->my_status) status_set(e, me->email, known->my_status); // nor our answer
        char *news = event_to_json(e, known, NULL);
        wanted = version_order(e, known) > 0 && !cal_get(e->calendar)->readonly && !str_eq(news, "{}");
        free(news);
    }
    if (wanted) {
        const Guest *me = event_me(e);
        e->my_status = me ? me->status : 0;
        if (known) came_newer++; else came_new++;
        Steps p = {0};
        if (known) {
            CalEvent *t = event_copy(e);
            step(&p, id, t);
            told_by = BY_FILE;
            if (!known->recurrence) days_along(&p, known, t, known->start, t->start, INT64_MIN, rrule_same(known, t)); // the days that were changed here: the file may name them by their new time (832)
            told_by = BY_HAND;
        } else id = save_new(&p, event_copy(e)); // which knows what becomes of a day whose series is not here
        steps_do(&p);
        for (int i = 0; !known && e->recurrence && i < imported.n; i++) if (p.n == 3 && imported.v[i] == p.v[0].id) imported.v[i] = p.v[1].id; // the first of two such days has gone into a series of theirs
        steps_free(&p);
    }
    vec_push(&imported, id);
}
static void bring_day(CalEvent *e, int calendar) { // one of a series, which has come before it, or is here, or not at all
    const int account = cal_get(calendar)->account, id = same_event(e, calendar);
    day_of_series(e, account);
    const CalEvent *series = event_get(id), *known = series ? exception_at(series, e->recurrence) : event_get(day_alone(account, e->uid, e->recurrence));
    bool fresh = !series;
    for (int i = 0; i < imported_series.n; i++) fresh |= imported_series.v[i] == id;
    if (series) e->calendar = series->calendar;
    // Not there: it is one of the days that were deleted here, or are like the others in a later version
    if (known || fresh || (!has_time(series, e->recurrence) && version_order(e, series) >= 0 && !cal_get(series->calendar)->readonly)) bring(known ? known->id : 0, e);
    else vec_push(&imported, id);
}
bool cal_take(CalEvent *const *v, int n, int calendar) {
    imported.n = imported_series.n = came_new = came_newer = 0;
    if (!calendar) calendar = default_calendar(); // another one that has gone is not replaced: its events would come to somebody else in silence
    if (!cal_get(calendar)) n = 0;
    act_begin();
    uids_begin();
    act_quiet = true; // nobody is invited anew by a file
    for (int pass = 0; pass < 2; pass++) // the series before their exceptions
        for (int i = 0; i < n; i++) {
            if (!!v[i]->recurrence != pass) continue;
            v[i]->id = 0;
            v[i]->calendar = calendar;
            if (!v[i]->uid || !*v[i]->uid) { free(v[i]->uid); v[i]->uid = event_new_uid(); }
            if (pass) { bring_day(v[i], calendar); continue; }
            const int before = came_new + came_newer;
            bring(same_event(v[i], calendar), v[i]);
            if (came_new + came_newer > before) vec_push(&imported_series, imported.v[imported.n - 1]);
        }
    act_quiet = false;
    uids_end();
    if (came_new) act_end(came_new == 1 ? tr("Imported 1 event") : tr("Imported %d events"), came_new);
    else act_end(came_newer == 1 ? tr("Updated 1 event") : tr("Updated %d events"), came_newer); // or nothing at all, and then there is nothing to take back
    return n > 0;
}
bool event_keep(const CalEvent *asked) {
    Vec(CalEvent *) v = {0};
    vec_push(&v, event_copy(asked));
    CalEvent *d;
    for (int i = 0; (d = event_letter_day(asked, i)); i++) vec_push(&v, d);
    const bool kept = cal_take(v.v, v.n, asked->calendar);
    for (int i = 0; i < v.n; i++) event_free(v.v[i]);
    vec_free(&v);
    return kept;
}
bool cal_import(const char *path, int calendar, char err[256]) {
    CalRead *r = cal_read_of(path);
    imported.n = came_new = came_newer = 0;
    if (r->n < 0) { snprintf(err, 256, "%s", r->err); cal_read_free(r); return false; }
    if (calendar && !cal_get(calendar)) {
        snprintf(err, 256, "%s", calendar < 0 ? tr("Add a calendar first. The ones you have are read-only.") : tr("The calendar that this file was for is no longer here."));
        cal_read_free(r);
        return false;
    }
    const bool any = cal_take(r->v, r->n, calendar);
    cal_read_free(r);
    if (!any) snprintf(err, 256, "%s", calendars_kept() ? tr("There are no events in this file.") : tr("Your mail server keeps no calendars."));
    return any;
}
void cal_export(int calendar, const char *path, ExportDone done, void *user) {
    const CalEvent **v = xmalloc((size_t)MAX(n_event, 1) * sizeof *v);
    int n = 0;
    for (int i = 1; i < n_event; i++) if (event[i] && event[i]->calendar == calendar) v[n++] = event[i];
    Buf b = {0};
    ics_write(v, n, NULL, &b);
    free(v);
    export_save(path, &b, "", done, user);
}
void calendar_reset(void) {
    for (int i = 0; i < cals.n; i++) after_frame(kcal_free, cals.v[i]);
    for (int i = 1; i < n_event; i++) after_frame(kev_free, event[i]);
    for (int i = 0; i < invites.n; i++) {
        Invite *v = invites.v[i];
        for (int k = 0; k < v->days.n; k++) event_free(v->days.v[k]);
        vec_free(&v->days);
        event_free(v->event);
        free(v);
    }
    for (int i = 0; i < COUNT(ranges); i++) { vec_free(&ranges[i].occ); ranges[i].version = 0; }
    turns_end(); vec_free(&turns); vec_free(&coming_cals);
    for (int i = 0; i < days_out.n; i++) free(days_out.v[i].who), free(days_out.v[i].uid);
    vec_free(&days_out);
    vec_free(&lates.letters); vec_free(&lates.v); memset(&lates, 0, sizeof lates);
    said_forget();
    vec_free(&cals); vec_free(&invites); vec_free(&untold);
    free(event);
    event = NULL;
    n_event = cap_event = cal_last = 0;
    for (int i = 0; i < COUNT(invented.uid); i++) free(invented.uid[i]), invented.uid[i] = NULL;
    dict_free(&by_uid); dict_free(&by_ejid);
    cal_version++;
}
