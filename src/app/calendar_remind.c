// Reminders: planned for the next hours, planned again when anything changes,
// shown by the desktop whether or not the window is open.
#include "app/calendar.h"
#include "app/shell.h"
#include "base/loop.h"
#include "sys/sys.h"
#include <poll.h>
#include <sys/timerfd.h>
#include <time.h>
#include <unistd.h>

enum { AHEAD = 6 * 3600, LATE = 15 * 60, SOON = 60 }; // planned; how late one still counts; how late it is as if on time
static struct {
    int clock;              // a timer on the wall clock: right after sleep and when the time is set
    u64 seen;
    i64 since;              // everything before was shown
} rem;

static void plan(void);
static void wake_at(i64 t) {
    struct itimerspec at = {.it_value.tv_sec = MAX(t, 1)};
    timerfd_settime(rem.clock, TFD_TIMER_ABSTIME | TFD_TIMER_CANCEL_ON_SET, &at, NULL);
}
static void on_clock(int fd, int revents, void *user) {
    (void)revents; (void)user;
    u64 n;
    if (read(fd, &n, sizeof n) < 0) { /* the clock was set: planning again is all there is to do */ }
    plan();
}

// ── Showing one ─────────────────────────────────────────────────
// A notification may be answered twice or never: what it was about is kept in a ring, found by its number
typedef struct { int event; i64 start; intptr_t serial; int note, missed; } Ref; // missed: it says of so many that they are over
enum { REFS = 64 };
static Ref refs[REFS];
static intptr_t ref_last;
static void on_action(const char *action, const char *token, const char *reply, void *user) {
    (void)reply;
    const Ref *ref = &refs[(intptr_t)user % REFS];
    if (ref->serial != (intptr_t)user) return; // long gone
    CalEvent *e = event_get(ref->event);
    int later = str_eq(action, "snooze5") ? 5 : str_eq(action, "snooze15") ? 15 : str_eq(action, "snooze60") ? 60 : 0;
    if (later) {
        if (e) due_note(e, ref->start, time(NULL) + later * 60, true);
        plan();
    } else if (str_eq(action, "join") && e && e->url) open_uri(e->url, token);
    else if (str_eq(action, "default") && e) {
        app_raise(token);
        calendar_show(ref->start);
        cal.event = ref->event;
        cal.occurrence = ref->start;
    }
}
static bool hidden(void) { return app.locked || !cfg.notify_shows; }
static Ref *ref_new(const CalEvent *e, i64 start) {
    ref_last++;
    refs[ref_last % REFS] = (Ref){e->id, start, ref_last, 0, 0};
    return &refs[ref_last % REFS];
}
static void show(const CalEvent *e, i64 start, Ref *instead) { // instead: takes the place of that one
    i64 now = time(NULL), left = (start - now + 30) / 60;
    char when[160], len[48];
    Span s = span_of(start, start + (e->end - e->start), e->all_day, NULL);
    span_text(when, sizeof when, s);
    Buf body = {0};
    if (!e->all_day) {
        length_text(len, sizeof len, left > 0 ? left : -left);
        if (left > 0) buf_fmt(&body, tr("Begins in %s"), len);
        else if (left == 0) buf_str(&body, tr("Now"));
        else buf_fmt(&body, tr("Began %s ago"), len);
        buf_ch(&body, '\n');
    }
    buf_str(&body, when);
    if (e->place && *e->place) buf_fmt(&body, "\n%s", e->place);
    bool link = e->url && str_starts(e->url, "https://");
    const char *actions[] = {"default", tr("Open"), "snooze5", tr("In 5 minutes"), "snooze15", tr("In 15 minutes"), link ? "join" : "snooze60", link ? tr("Join") : tr("In an hour"), NULL};
    Note n = {.title = hidden() ? tr("Reminder") : event_title(e), .body = hidden() ? "" : body.p, .actions = actions, .sound = cfg.notify_sound && !instead ? "alarm-clock-elapsed" : NULL, .resident = false, .urgent = true,
              .replaces = instead ? instead->note : 0};
    Ref *me = instead ? instead : ref_new(e, start);
    me->note = notify(&n, on_action, (void *)me->serial);
    buf_free(&body);
}
typedef Vec(Due) Dues;
static void missed_say(int count, const char *names, Ref *me, bool again) {
    char title[80];
    if (count == 1) snprintf(title, sizeof title, "%s", tr("You missed a reminder")); else snprintf(title, sizeof title, tr("You missed %d reminders"), count);
    Note n = {.title = title, .body = hidden() ? "" : names, .actions = (const char *[]){"default", tr("Open"), NULL}, .sound = cfg.notify_sound && !again ? "alarm-clock-elapsed" : NULL, .replaces = again ? me->note : 0};
    me->missed = count;
    me->note = notify(&n, on_action, (void *)me->serial);
}
static void show_missed(const Dues *v) { // they are over: one word for all of them, and it leads to the last one
    enum { NAMED = 3 };
    char when[160];
    Buf names = {0}, body = {0};
    const CalEvent *last = event_get(v->v[v->n - 1].event);
    const i64 start = v->v[v->n - 1].start;
    if (v->n == 1) {
        span_text(when, sizeof when, span_of(start, start + (last->end - last->start), last->all_day, NULL));
        buf_fmt(&names, "%s, %s", event_title(last), when);
    } else for (int i = 0; i < MIN(v->n, NAMED); i++) buf_fmt(&names, "%s%s", i ? ", " : "", event_title(event_get(v->v[i].event)));
    if (v->n > NAMED) buf_fmt(&body, tr("%s and %d more"), names.p, v->n - NAMED); else buf_str(&body, names.p);
    missed_say(v->n, body.p, ref_new(last, start), false);
    buf_free(&names); buf_free(&body);
}
void reminders_away(void) {
    if (!cfg.notify_shows) return; // they have never said more
    for (int i = 0; i < REFS; i++) {
        Ref *r = &refs[i];
        if (!r->note || !notify_there(r->note)) continue;
        const CalEvent *e = event_get(r->event);
        if (r->missed) missed_say(r->missed, "", r, true);
        else if (e) show(e, r->start, r); else notify_close(r->note), r->note = 0;
    }
}

// ── Planning ────────────────────────────────────────────────────
static bool was_told(const CalEvent *e, const Due *d) {
    const DueNote *v;
    const Calendar *c = cal_get(e->calendar);
    for (int i = 0, n = due_notes(&v); i < n; i++) if (!v[i].snoozed && v[i].start == d->start && v[i].at == d->at && v[i].account == (c ? c->account : 0) && str_eq(v[i].uid, e->uid ? e->uid : "")) return true;
    return false;
}
static bool is_over(const CalEvent *e, i64 start, i64 now) {
    const i64 end = start + (e->end - e->start);
    return (e->all_day ? day_at(span_of(end, end, true, NULL).first, 0, NULL) : end) <= now;
}
static bool among(const Dues *v, const Due *d) { for (int i = 0; i < v->n; i++) if (v->v[i].event == d->event && v->v[i].start == d->start) return true; return false; }

static void plan(void) {
    enum { MOST = 1024 };
    i64 now = time(NULL), next = now + AHEAD;
    static Due due[MOST]; // cfg.notify is not asked: it is about new mail, and nothing would say that meetings are kept quiet as well (1042)
    Dues shown = {0}, missed = {0}; // the machine may have slept: of two reminders of one event it says one, and none of what is over
    int n = cal_due(rem.since - LATE, next, due, MOST);
    if (n == MOST) next = MAX(due[n - 1].at, now + 1);
    for (int i = 0; i < n; i++) {
        const Due *d = &due[i];
        const CalEvent *e = event_get(d->event);
        if (!e || e->cancelled || event_says(e, d->says) == 2) continue;
        if (d->at > now) { next = MIN(next, d->at); break; }
        if (was_told(e, d)) continue;
        due_note(e, d->start, d->at, false);
        if ((d->at < rem.since && d->start <= now) || among(&shown, d) || among(&missed, d)) continue;
        if (is_over(e, d->start, now) && d->at < now - SOON) { vec_push(&missed, *d); continue; }
        vec_push(&shown, *d);
        show(e, d->start, NULL);
    }
    const DueNote *v;
    for (int i = 0; i < due_notes(&v); i++) {
        if (!v[i].snoozed) continue;
        if (v[i].at > now) { next = MIN(next, v[i].at); continue; }
        const CalEvent *e = event_get(event_find(v[i].account, v[i].uid, v[i].day));
        if (!e && v[i].at > now - 86400) continue; // after a start it may come in a moment
        Due d = {e ? e->id : 0, v[i].start, v[i].at};
        due_forget(i--);
        if (!e || e->cancelled || event_says(e, event_day_said(e, d.start) + 1) == 2) continue;
        if (!event_begins(e, d.start)) { // moved since, or that day is gone (836)
            if (event_series(e) || e->start <= now) continue;
            d.start = e->start;
        }
        if (among(&shown, &d) || among(&missed, &d)) continue;
        if (is_over(e, d.start, now) && d.at < now - SOON) vec_push(&missed, d); else show(e, d.start, NULL);
    }
    if (missed.n) show_missed(&missed);
    vec_free(&shown); vec_free(&missed);
    for (int i = 0; i < due_notes(&v); i++) if (!v[i].snoozed && v[i].at < now - 2 * 86400) due_forget(i--);
    rem.since = MAX(rem.since, now - LATE);
    rem.seen = mail_version();
    wake_at(next);
}
// Changes move the plan; checked before each sleep, which costs one comparison
static void watch(void *user) {
    (void)user;
    if (rem.seen == mail_version()) return;
    rem.seen = mail_version();
    wake_at(time(NULL) + 1); // a sync changes many things at once
}
void calendar_start(void) {
    if (rem.since) return;
    rem.since = time(NULL);
    rem.clock = timerfd_create(CLOCK_REALTIME, TFD_NONBLOCK | TFD_CLOEXEC);
    if (rem.clock < 0) return;
    loop_watch(rem.clock, POLLIN, on_clock, NULL);
    loop_before_sleep(watch, NULL);
    wake_at(time(NULL) + 1);
}
