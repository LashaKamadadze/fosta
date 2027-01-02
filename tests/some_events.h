// Calendars as they come, for the tests that send them somewhere and back: rules, single dates, deleted and changed days, whole
// days in timed series and the other way round. The same number gives the same calendar
#pragma once
#include "pim/civil.h"
#include "pim/pim.h"

static u32 some_seed;
static u32 some(u32 n) { some_seed ^= some_seed << 13; some_seed ^= some_seed >> 17; some_seed ^= some_seed << 5; return some_seed % n; }
static CalEvent *some_event(const char *uid, const CalEvent *of) {
    static const char *const ZONES[] = {"Europe/Berlin", "America/New_York", "Asia/Tbilisi", "Australia/Lord_Howe", "America/St_Johns", "Africa/Casablanca", "UTC", "Asia/Kolkata", "Pacific/Auckland", "Europe/London"};
    static const char *const RULES[] = {"FREQ=DAILY;COUNT=9", "FREQ=WEEKLY;BYDAY=TU,TH;COUNT=30", "FREQ=MONTHLY;BYMONTHDAY=13", "FREQ=MONTHLY;BYDAY=-1FR", "FREQ=WEEKLY;INTERVAL=2", "FREQ=YEARLY", NULL};
    CalEvent *e = xcalloc(1, sizeof *e);
    e->uid = xstrdup(uid);
    e->all_day = some(4) == 0;
    if (!e->all_day) e->zone = xstrdup(ZONES[some(COUNT(ZONES))]);
    const i64 day = 20000 + some(4000), clock = e->all_day ? 0 : some(288) * 300;
    if (of) { // one of its days, on that day or the next
        i64 t[12];
        int n = rrule_expand(of, 0, 1ll << 40, t, 12);
        e->recurrence = t[some((u32)n)];
        e->start = floor_div(e->recurrence, 86400) * 86400 + some(2) * 86400 + clock;
    } else e->start = day * 86400 + clock;
    e->end = e->start + (e->all_day ? (1 + some(3)) * 86400 : some(40) * 900);
    e->busy = true;
    if (of) { e->title = xstrdup("Not like the others"); return e; }
    const char *rule = RULES[some(COUNT(RULES))];
    if (rule) e->rrule = xstrdup(rule);
    if (some(3) == 0) { // single dates
        Buf b = {0};
        buf_fmt(&b, "%s%sRDATE:", rule ? rule : "", rule ? "\n" : "");
        for (int i = 0, n = 1 + (int)some(3); i < n; i++) {
            int o[6];
            zone_from_utc("UTC", e->start + (3 + i * 5) * 86400 + (e->all_day ? 0 : some(9) * 3600), o);
            buf_fmt(&b, "%s%04d%02d%02dT%02d%02d%02dZ", i ? "," : "", o[0], o[1], o[2], o[3], o[4], o[5]);
        }
        free(e->rrule);
        e->rrule = b.p;
    }
    if (e->rrule && some(2)) { i64 t[8]; int n = rrule_expand(e, e->start + 1, 1ll << 40, t, 8); if (n) vec_push(&e->exdates, t[some((u32)n)]); }
    return e;
}
typedef Vec(CalEvent *) SomeEvents;
static SomeEvents some_calendar(u32 number) {
    SomeEvents v = {0};
    some_seed = number * 2654435761u;
    for (int i = 0; i < 6; i++) {
        char uid[8];
        snprintf(uid, sizeof uid, "e%d", i);
        CalEvent *e = some_event(uid, NULL);
        vec_push(&v, e);
        for (int k = e->rrule ? (int)some(3) : 0; k-- > 0;) {
            CalEvent *x = some_event(uid, e);
            for (int j = 0; j < v.n && x; j++) if (str_eq(v.v[j]->uid, uid) && v.v[j]->recurrence == x->recurrence) ics_event_free(x), x = NULL;
            if (x) vec_push(&v, x);
        }
    }
    for (int i = v.n - 1; i > 0; i--) { int k = (int)some((u32)i + 1); CalEvent *t = v.v[i]; v.v[i] = v.v[k]; v.v[k] = t; } // in any order
    return v;
}
static bool same_zone_name(const char *a, const char *b) { return str_eq(str_eq(a, "Etc/UTC") ? "UTC" : a, str_eq(b, "Etc/UTC") ? "UTC" : b); }
UNUSED static bool same_event(const CalEvent *a, const CalEvent *b, bool same_zone, int number, int line) { // the same moments, whatever the rule is written like
    i64 x[60], y[60];
    int n = rrule_expand(a, 0, 1ll << 40, x, 60), k = rrule_expand(b, 0, 1ll << 40, y, 60);
    bool ok = str_eq(a->uid, b->uid) && a->start == b->start && a->end == b->end && a->all_day == b->all_day && a->recurrence == b->recurrence && a->exdates.n == b->exdates.n && n == k && !memcmp(x, y, (size_t)n * sizeof *x);
    for (int i = 0; ok && i < a->exdates.n; i++) ok = a->exdates.v[i] == b->exdates.v[i];
    if (ok && (!same_zone || same_zone_name(a->zone, b->zone))) return true;
    char t[4][24];
    time_iso(t[0], a->start); time_iso(t[1], b->start); time_iso(t[2], a->recurrence); time_iso(t[3], b->recurrence);
    printf("line %d, calendar %d: %s: %s, %s; %s, %s; %s, %s; \"%s\", \"%s\"; %d, %d days\n", line, number, a->uid, t[0], t[1], t[2], t[3], a->zone ? a->zone : "-", b->zone ? b->zone : "-", a->rrule ? a->rrule : "", b->rrule ? b->rrule : "", n, k);
    return false;
}
