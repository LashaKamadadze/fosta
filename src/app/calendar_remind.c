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

enum { AHEAD = 6 * 3600, FAR = 8 * 86400, LATE = 15 * 60 }; // planned; furthest alarm looked for; how late one still counts
typedef struct { int event; i64 start, at; int note; } Told; // at: when it was, or will be, shown again
static struct {
    int clock;              // a timer on the wall clock: right after sleep and when the time is set
    u64 seen;
    i64 since;              // everything before was shown
    Vec(Told) told, snoozed;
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
typedef struct { int event; i64 start; intptr_t serial; } Ref;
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
        Told t = {ref->event, ref->start, time(NULL) + later * 60, 0};
        vec_push(&rem.snoozed, t);
        plan();
    } else if (str_eq(action, "join") && e && e->url) open_uri(e->url, token);
    else if (str_eq(action, "default") && e) {
        app_raise(token);
        calendar_show(ref->start);
        cal.event = ref->event;
        cal.occurrence = ref->start;
    }
}
static void show(const CalEvent *e, i64 start) {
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
    bool hidden = app.locked || !cfg.notify_shows;
    Note n = {.title = hidden ? tr("Reminder") : event_title(e), .body = hidden ? "" : body.p, .actions = actions, .sound = cfg.notify_sound ? "alarm-clock-elapsed" : NULL, .resident = false, .urgent = true};
    ref_last++;
    refs[ref_last % REFS] = (Ref){e->id, start, ref_last};
    notify(&n, on_action, (void *)ref_last);
    buf_free(&body);
}

// ── Planning ────────────────────────────────────────────────────
static bool was_told(int event, i64 start, i64 at) {
    for (int i = 0; i < rem.told.n; i++) if (rem.told.v[i].event == event && rem.told.v[i].start == start && rem.told.v[i].at == at) return true;
    return false;
}
static i64 begins(const CalEvent *e, i64 start) { return e->all_day ? day_at(span_of(start, start, true, NULL).first, 0, NULL) : start; }

static void plan(void) {
    enum { MAX_OCC = 1024 };
    i64 now = time(NULL), next = now + AHEAD;
    static Occurrence occ[MAX_OCC];
    if (cfg.notify) {
        int n = cal_range(now - LATE - 86400, now + FAR, occ, MAX_OCC);
        for (int i = 0; i < n; i++) {
            const CalEvent *e = event_get(occ[i].event);
            if (!e || e->cancelled || e->my_status == 2) continue;
            for (int k = 0; k < e->alarms.n; k++) {
                i64 at = begins(e, occ[i].start) - (i64)e->alarms.v[k] * 60;
                if (at <= rem.since - LATE || was_told(e->id, occ[i].start, at)) continue;
                if (at > now) { next = MIN(next, at); continue; }
                Told t = {e->id, occ[i].start, at, 0};
                vec_push(&rem.told, t);
                if (at >= rem.since || occ[i].start > now) show(e, occ[i].start);
            }
        }
        for (int i = 0; i < rem.snoozed.n; i++) {
            Told t = rem.snoozed.v[i];
            if (t.at > now) { next = MIN(next, t.at); continue; }
            const CalEvent *e = event_get(t.event);
            if (e) show(e, t.start);
            vec_del(&rem.snoozed, i);
            i--;
        }
    }
    for (int i = 0; i < rem.told.n; i++) if (rem.told.v[i].at < now - 2 * 86400) vec_del(&rem.told, i), i--;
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
