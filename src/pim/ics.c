// iCalendar, both ways: RFC 5545, and RFC 5546 for invitations.
#include "pim/civil.h"
#include "pim/ics_line.h"
#include "pim/zone.h"
#include <time.h>

enum { MAX_EVENTS = 100000, MAX_DATES = 5000 };

// ── Values ──────────────────────────────────────────────────────
typedef struct { bool ok, date, utc; i64 wall; } When;
static When when_parse(const char *s) {
    When w = {0};
    int y, mo, d, h = 0, mi = 0, sec = 0;
    while (*s == ' ') s++;
    int got = sscanf(s, "%4d%2d%2dT%2d%2d%2d", &y, &mo, &d, &h, &mi, &sec);
    if (got < 3) got = sscanf(s, "%4d-%2d-%2dT%2d:%2d:%2d", &y, &mo, &d, &h, &mi, &sec);
    if (got < 3 || y < 1 || mo < 1 || mo > 12 || d < 1 || d > 31 || h < 0 || h > 24 || mi < 0 || mi > 59 || sec < 0 || sec > 60) return w;
    w.ok = true;
    w.date = got == 3;
    size_t n = strcspn(s, ",/");
    w.utc = memchr(s, 'Z', n) != NULL;
    w.wall = civil_days(y, mo, d) * 86400 + h * 3600 + mi * 60 + sec;
    return w;
}
static bool duration_parse(const char *s, i64 *out) { // -P1DT2H30M
    int sign = 1;
    i64 v = 0;
    while (*s == ' ') s++;
    if (*s == '+' || *s == '-') sign = *s++ == '-' ? -1 : 1;
    if ((*s | 32) != 'p') return false;
    for (s++; *s;) {
        if ((*s | 32) == 't') { s++; continue; }
        i64 n = 0;
        int digits = 0;
        for (; *s >= '0' && *s <= '9'; s++, digits++) if (n < 100000000) n = n * 10 + *s - '0';
        if (!digits) break;
        int c = *s | 32;
        v += n * (c == 'w' ? 604800 : c == 'd' ? 86400 : c == 'h' ? 3600 : c == 'm' ? 60 : c == 's' ? 1 : 0);
        if (*s) s++;
    }
    *out = sign * v;
    return true;
}

// ── Zones that the file defines ─────────────────────────────────
typedef struct { char *tzid, *name; } NamedZone;
typedef struct { NamedZone *v; int n, cap; } Zones;
typedef struct { i64 start; int from, to; char rule[160]; bool dst, set; } Observance;

static int offset_parse(const char *s) {
    int sign = *s == '-' ? -1 : 1, h = 0, m = 0, sec = 0;
    if (*s == '+' || *s == '-') s++;
    sscanf(s, strchr(s, ':') ? "%2d:%2d:%2d" : "%2d%2d%2d", &h, &m, &sec);
    return CLAMP(sign * (h * 3600 + m * 60 + sec), -86400, 86400);
}
static void posix_offset(Buf *b, int off) { // the name and the offset, which POSIX counts westward
    int a = abs(off);
    buf_fmt(b, "<%c%02d", off < 0 ? '-' : '+', a / 3600);
    if (a / 60 % 60) buf_fmt(b, "%02d", a / 60 % 60);
    buf_fmt(b, ">%s%d", off > 0 ? "-" : "", a / 3600);
    if (a % 3600) buf_fmt(b, ":%02d", a / 60 % 60);
    if (a % 60) buf_fmt(b, ":%02d", a % 60);
}
static void posix_turn(Buf *b, const Observance *o) {
    static const char *const days[] = {"SU", "MO", "TU", "WE", "TH", "FR", "SA"};
    int y, m, d, week = 0, wd = -1;
    i64 day = floor_div(o->start, 86400);
    civil_from(day, &y, &m, &d);
    const char *bm = strstr(o->rule, "BYMONTH="), *bd = strstr(o->rule, "BYDAY="), *md = strstr(o->rule, "BYMONTHDAY=");
    if (bm && atoi(bm + 8) >= 1 && atoi(bm + 8) <= 12) m = atoi(bm + 8);
    if (bd) {
        char *e;
        week = (int)strtol(bd + 6, &e, 10);
        for (int i = 0; i < 7; i++) if (!strncmp(e, days[i], 2)) wd = i;
        if (md) { int first = atoi(md + 11); week = first < 0 ? 5 : (first + 6) / 7; }
    }
    if (wd < 0) { wd = civil_weekday(day); week = d > month_days(y, m) - 7 ? 5 : (d + 6) / 7; } // a single date: the same week each year
    if (week < 0) week = week == -1 ? 5 : 5 + week;
    int t = (int)(o->start - day * 86400);
    buf_fmt(b, ",M%d.%d.%d/%d", m, CLAMP(week, 1, 5), wd, t / 3600);
    if (t % 3600) buf_fmt(b, ":%02d", t / 60 % 60);
}
static char *zone_from_rules(const Observance *std, const Observance *dst) {
    if (!std->set && !dst->set) return NULL;
    Buf b = {0};
    if (std->set && dst->set && *std->rule && *dst->rule && std->to != dst->to) {
        posix_offset(&b, std->to);
        posix_offset(&b, dst->to);
        posix_turn(&b, dst);
        posix_turn(&b, std);
    } else posix_offset(&b, !std->set || (dst->set && dst->start > std->start) ? dst->to : std->to); // the latest change stays
    const Zone *z = zone_find(b.p);
    if (!z) { buf_free(&b); return NULL; }
    const char *like = strchr(b.p, ',') ? zone_like(z, (i64)time(NULL) - 400 * 86400) : NULL; // a city reads better than a formula
    if (like) { buf_free(&b); return xstrdup(like); }
    return b.p;
}
static void zones_add(Zones *zs, const char *tzid, const char *place, const Observance *std, const Observance *dst) {
    if (!tzid || zs->n >= 1000) return;
    const char *name = zone_name_of(tzid);
    if (!name && place) name = zone_name_of(place);
    char *own = name ? xstrdup(name) : zone_from_rules(std, dst);
    if (own) vec_push(zs, ((NamedZone){xstrdup(tzid), own}));
}
static Zones zones_read(const char *text, size_t n) {
    Zones zs = {0};
    LineReader r = {text, text + n};
    CardLine l = {0};
    Observance now = {0}, std = {0}, dst = {0};
    char *tzid = NULL, *place = NULL;
    bool in = false;
    while (ics_line_next(&r, &l)) {
        if (str_eq(l.name, "BEGIN") && str_ieq(l.value, "VTIMEZONE")) { in = true; std = dst = now = (Observance){0}; continue; }
        if (!in) continue;
        if (str_eq(l.name, "BEGIN")) { now = (Observance){.dst = str_ieq(l.value, "DAYLIGHT")}; continue; }
        if (str_eq(l.name, "END")) {
            if (str_ieq(l.value, "VTIMEZONE")) {
                zones_add(&zs, tzid, place, &std, &dst);
                free(tzid); free(place);
                tzid = place = NULL;
                in = false;
            } else {
                Observance *best = now.dst ? &dst : &std;
                if (!best->set || now.start >= best->start) { *best = now; best->set = true; }
            }
        } else if (str_eq(l.name, "TZID")) { free(tzid); tzid = ics_line_text(l.value); }
        else if (str_eq(l.name, "X-LIC-LOCATION") || str_eq(l.name, "X-MICROSOFT-CDO-TZID-IANA")) { free(place); place = ics_line_text(l.value); }
        else if (str_eq(l.name, "TZOFFSETTO")) now.to = offset_parse(l.value);
        else if (str_eq(l.name, "TZOFFSETFROM")) now.from = offset_parse(l.value);
        else if (str_eq(l.name, "DTSTART")) now.start = when_parse(l.value).wall;
        else if (str_eq(l.name, "RRULE")) {
            const char *until = strstr(l.value, "UNTIL=");
            if (!until || atoi(until + 6) > 20200000 || strncmp(until + 6, "20", 2)) snprintf(now.rule, sizeof now.rule, "%s", l.value);
        }
    }
    free(tzid);
    free(place);
    return zs;
}
static const char *zone_named(const Zones *zs, const char *tzid) { // NULL: unknown, taken as local time
    if (!tzid || !*tzid) return NULL;
    for (int i = 0; i < zs->n; i++) if (str_eq(zs->v[i].tzid, tzid)) return zs->v[i].name;
    return zone_name_of(tzid);
}

// ── Reading events ──────────────────────────────────────────────
typedef struct { When w; char *tzid; } Stamp;
typedef Vec(Stamp) Stamps;
typedef struct {
    CalEvent *e;
    Stamp start, end, recurrence;
    Stamps ex, rd;
    i64 length;
    bool has_length, free_time, whole_day, tentative;
    char *html_notes, *meeting;
    Vec(char *) triggers; // of alarms, resolved at the end
} Reading;

static Stamp stamp(const CardLine *l) {
    Stamp s = {.w = when_parse(l->value)};
    const char *z = ics_line_param(l, "TZID");
    s.tzid = z ? xstrdup(z) : NULL;
    return s;
}
static void set_stamp(Stamp *to, const CardLine *l) {
    Stamp s = stamp(l);
    if (!s.w.ok) { free(s.tzid); return; }
    free(to->tzid);
    *to = s;
}
static void add_stamps(Stamps *to, const CardLine *l) {
    for (const char *s = l->value; *s && to->n < MAX_DATES;) {
        Stamp st = {.w = when_parse(s)};
        const char *z = ics_line_param(l, "TZID");
        if (st.w.ok) { st.tzid = z ? xstrdup(z) : NULL; vec_push(to, st); }
        s += strcspn(s, ",");
        s += *s == ',';
    }
}
static i64 resolve(const Stamp *s, const Zones *zs, const char *fallback) {
    if (s->w.utc) return s->w.wall;
    const char *z = s->tzid ? zone_named(zs, s->tzid) : fallback;
    const Zone *zone = zone_find(z);
    return zone_wall(zone ? zone : zone_find(NULL), s->w.wall);
}
static char *address_of(const char *v) {
    char *s = ics_line_text(v);
    if (str_istarts(s, "mailto:")) memmove(s, s + 7, strlen(s) - 6);
    size_t k = 0;
    for (size_t i = 0; s[i]; i++) if ((u8)s[i] > 32 && s[i] != '<' && s[i] != '>') s[k++] = s[i];
    s[k] = 0;
    return s;
}
static void add_guest(CalEvent *e, const CardLine *l, bool organizer) {
    if (e->guests.n >= 5000) return;
    Guest g = {.organizer = organizer};
    const char *mail = ics_line_param(l, "EMAIL"), *role = ics_line_param(l, "ROLE"), *kind = ics_line_param(l, "CUTYPE"), *name = ics_line_param(l, "CN"), *st = ics_line_param(l, "PARTSTAT");
    g.email = address_of(l->value);
    if ((!strchr(g.email, '@') || strchr(g.email, '/')) && mail) { free(g.email); g.email = address_of(mail); }
    if (!strchr(g.email, '@') && !name) { free(g.email); return; }
    g.optional = (role && (str_ieq(role, "OPT-PARTICIPANT") || str_ieq(role, "NON-PARTICIPANT"))) || (kind && (str_ieq(kind, "ROOM") || str_ieq(kind, "RESOURCE")));
    g.status = !st ? 0 : str_ieq(st, "ACCEPTED") ? 1 : str_ieq(st, "DECLINED") ? 2 : str_ieq(st, "TENTATIVE") ? 3 : 0;
    char *clean = name ? xstrdup(name) : xstrdup("");
    size_t n = strlen(clean);
    if (n > 1 && clean[0] == '\'' && clean[n - 1] == '\'') { clean[n - 1] = 0; memmove(clean, clean + 1, n - 1); }
    if (str_ieq(clean, g.email)) *clean = 0;
    g.name = clean;
    for (int i = 0; i < e->guests.n; i++) { // the organiser is usually among the guests as well
        Guest *old = &e->guests.v[i];
        if (!*g.email || !str_ieq(old->email, g.email)) continue;
        if (!*old->name && *g.name) { free(old->name); old->name = g.name; g.name = NULL; }
        old->organizer |= organizer;
        if (!organizer) old->status = g.status, old->optional = g.optional;
        free(g.name);
        free(g.email);
        return;
    }
    vec_push(&e->guests, g);
}
static void set_text(char **to, const CardLine *l) {
    if (*to) return;
    char *s = ics_line_text(l->value);
    if (*s) *to = s;
    else free(s);
}
static void add_repeat(CalEvent *e, const char *s, size_t n) {
    Buf b = {0};
    if (e->rrule) { buf_str(&b, e->rrule); buf_ch(&b, '\n'); }
    for (size_t i = 0; i < n; i++) if (strchr("=;,+-:", s[i]) || (s[i] >= '0' && s[i] <= '9') || ((s[i] | 32) >= 'a' && (s[i] | 32) <= 'z')) buf_ch(&b, s[i] >= 'a' ? (char)(s[i] - 32) : s[i]);
    free(e->rrule);
    e->rrule = b.p;
}
static void event_line(Reading *d, const CardLine *l) {
    CalEvent *e = d->e;
    const char *n = l->name;
    if (str_eq(n, "UID")) set_text(&e->uid, l);
    else if (str_eq(n, "SUMMARY")) set_text(&e->title, l);
    else if (str_eq(n, "LOCATION")) set_text(&e->place, l);
    else if (str_eq(n, "DESCRIPTION")) set_text(&e->notes, l);
    else if (str_eq(n, "X-ALT-DESC")) set_text(&d->html_notes, l);
    else if (str_eq(n, "URL")) set_text(&e->url, l);
    else if (str_eq(n, "X-GOOGLE-CONFERENCE") || str_eq(n, "CONFERENCE") || str_eq(n, "X-MICROSOFT-SKYPETEAMSMEETINGURL") || str_eq(n, "X-MICROSOFT-ONLINEMEETINGCONFLINK")) set_text(&d->meeting, l);
    else if (str_eq(n, "DTSTART")) set_stamp(&d->start, l);
    else if (str_eq(n, "DTEND")) set_stamp(&d->end, l);
    else if (str_eq(n, "DURATION")) d->has_length = duration_parse(l->value, &d->length);
    else if (str_eq(n, "RECURRENCE-ID")) set_stamp(&d->recurrence, l);
    else if (str_eq(n, "RRULE")) { if (*l->value && strlen(l->value) < 4000) add_repeat(e, l->value, strcspn(l->value, "\n")); }
    else if (str_eq(n, "EXDATE")) add_stamps(&d->ex, l);
    else if (str_eq(n, "RDATE")) add_stamps(&d->rd, l);
    else if (str_eq(n, "STATUS")) { if (str_ieq(l->value, "CANCELLED")) e->cancelled = true; }
    else if (str_eq(n, "TRANSP")) d->free_time |= str_ieq(l->value, "TRANSPARENT");
    else if (str_eq(n, "X-MICROSOFT-CDO-BUSYSTATUS")) d->free_time |= str_ieq(l->value, "FREE");
    else if (str_eq(n, "X-MICROSOFT-CDO-ALLDAYEVENT")) d->whole_day = str_ieq(l->value, "TRUE");
    else if (str_eq(n, "DTSTAMP")) { When w = when_parse(l->value); if (w.ok && !w.date) e->stamp = MAX(w.wall, 0); } // always UTC
    else if (str_eq(n, "SEQUENCE")) e->sequence = CLAMP(atoi(l->value), 0, 1000000000);
    else if (str_eq(n, "ORGANIZER")) add_guest(e, l, true);
    else if (str_eq(n, "ATTENDEE")) add_guest(e, l, false);
}
static void event_end(Reading *d, const Zones *zs) {
    CalEvent *e = d->e;
    const When *s = &d->start.w;
    if (s->ok) {
        // Midnight to midnight, and the program says that it means the whole day
        if (d->whole_day && !s->utc && s->wall % 86400 == 0 && (!d->end.w.ok || d->end.w.wall % 86400 == 0)) d->start.w.date = true;
        e->all_day = s->date;
        if (!e->all_day) {
            const char *z = s->utc ? "UTC" : zone_named(zs, d->start.tzid);
            e->zone = z ? xstrdup(z) : NULL;
        }
        e->start = e->all_day ? s->wall : resolve(&d->start, zs, e->zone);
        i64 end = e->start;
        if (d->end.w.ok) end = e->all_day ? floor_div(d->end.w.wall, 86400) * 86400 : resolve(&d->end, zs, e->zone);
        else if (d->has_length) end = e->start + d->length;
        if (e->all_day) { end = floor_div(end + 86399, 86400) * 86400; if (end <= e->start) end = e->start + 86400; }
        e->end = MAX(end, e->start);
        for (int i = 0; i < d->ex.n; i++) {
            Stamp *x = &d->ex.v[i];
            i64 t;
            if (e->all_day) t = floor_div(x->w.wall, 86400) * 86400;
            else if (x->w.date) { x->w.wall += s->wall - floor_div(s->wall, 86400) * 86400; x->w.utc = s->utc; t = resolve(x, zs, e->zone); } // that day's occurrence
            else t = resolve(x, zs, e->zone);
            vec_push(&e->exdates, t);
        }
        if (d->rd.n) {
            Buf b = {0};
            buf_str(&b, "RDATE:");
            for (int i = 0; i < d->rd.n; i++) {
                i64 t = e->all_day ? floor_div(d->rd.v[i].w.wall, 86400) * 86400 : resolve(&d->rd.v[i], zs, e->zone);
                int o[6];
                zone_from_utc("UTC", t, o);
                buf_fmt(&b, "%s%04d%02d%02dT%02d%02d%02dZ", i ? "," : "", o[0], o[1], o[2], o[3], o[4], o[5]);
            }
            add_repeat(e, b.p, b.n);
            buf_free(&b);
        }
        if (d->recurrence.w.ok) {
            Stamp *x = &d->recurrence;
            e->recurrence = x->w.date || e->all_day ? floor_div(x->w.wall, 86400) * 86400 : resolve(x, zs, e->zone);
        }
        for (int i = 0; i < d->triggers.n && e->alarms.n < 20; i++) {
            char *t = d->triggers.v[i]; // "S" or "E" for what it counts from, then the value
            i64 sec;
            When w = when_parse(t + 1);
            if (duration_parse(t + 1, &sec)) sec += *t == 'E' ? e->end - e->start : 0;
            else if (w.ok) sec = w.wall - e->start;
            else continue;
            int minutes = (int)CLAMP(floor_div(-sec, 60), -1000000, 10000000);
            bool twice = false;
            for (int k = 0; k < e->alarms.n; k++) twice |= e->alarms.v[k] == minutes;
            if (!twice) vec_push(&e->alarms, minutes);
        }
    }
    e->busy = !d->free_time;
    if (!e->notes && d->html_notes) {
        Buf b = {0};
        const char *p = d->html_notes;
        bool tag = false; // rough: the page is only there when the text is missing
        for (; *p; p++) { if (*p == '<') tag = true; else if (*p == '>') tag = false; else if (!tag) buf_ch(&b, *p); }
        e->notes = b.p;
    }
    if (!e->url && d->meeting) { e->url = d->meeting; d->meeting = NULL; }
}
static void draft_clear(Reading *d) {
    free(d->start.tzid); free(d->end.tzid); free(d->recurrence.tzid);
    for (int i = 0; i < d->ex.n; i++) free(d->ex.v[i].tzid);
    for (int i = 0; i < d->rd.n; i++) free(d->rd.v[i].tzid);
    for (int i = 0; i < d->triggers.n; i++) free(d->triggers.v[i]);
    vec_free(&d->ex); vec_free(&d->rd); vec_free(&d->triggers);
    free(d->html_notes);
    free(d->meeting);
    *d = (Reading){0};
}
void ics_event_free(CalEvent *e) {
    if (!e) return;
    free(e->uid); free(e->title); free(e->place); free(e->notes); free(e->url); free(e->zone); free(e->rrule);
    for (int i = 0; i < e->guests.n; i++) { free(e->guests.v[i].name); free(e->guests.v[i].email); }
    vec_free(&e->guests); vec_free(&e->exdates); vec_free(&e->alarms);
    free(e);
}
int ics_parse(const char *p, size_t n, CalEvent ***out, char method[16]) {
    char *text = ics_file_text(p, n);
    size_t len = strlen(text);
    Zones zs = zones_read(text, len);
    Vec(CalEvent *) events = {0};
    LineReader r = {text, text + len};
    CardLine l = {0};
    Reading d = {0};
    int inside = 0; // components within the event
    bool alarm = false;
    if (method) *method = 0;
    while (ics_line_next(&r, &l)) {
        if (str_eq(l.name, "BEGIN")) {
            if (d.e) { inside++; alarm = inside == 1 && str_ieq(l.value, "VALARM"); }
            else if (str_ieq(l.value, "VEVENT") && events.n < MAX_EVENTS) { d.e = xcalloc(1, sizeof *d.e); inside = 0; alarm = false; }
        } else if (str_eq(l.name, "END")) {
            if (d.e && str_ieq(l.value, "VEVENT")) {
                event_end(&d, &zs);
                if (d.start.w.ok) vec_push(&events, d.e);
                else ics_event_free(d.e);
                draft_clear(&d);
            } else if (inside) { inside--; alarm = false; }
        } else if (d.e && !inside) event_line(&d, &l);
        else if (d.e && alarm && str_eq(l.name, "TRIGGER") && d.triggers.n < 50) {
            const char *rel = ics_line_param(&l, "RELATED");
            Buf b = {0};
            buf_ch(&b, rel && str_ieq(rel, "END") ? 'E' : 'S');
            buf_str(&b, l.value);
            vec_push(&d.triggers, b.p);
        } else if (!d.e && method && str_eq(l.name, "METHOD")) {
            snprintf(method, 16, "%s", l.value);
            for (char *c = method; *c; c++) if (*c >= 'a' && *c <= 'z') *c -= 32;
        }
    }
    if (d.e) { // cut off: what came through may still be an event
        event_end(&d, &zs);
        if (d.start.w.ok) vec_push(&events, d.e);
        else ics_event_free(d.e);
        draft_clear(&d);
    }
    for (int i = 0; i < zs.n; i++) { free(zs.v[i].tzid); free(zs.v[i].name); }
    vec_free(&zs);
    free(text);
    *out = events.v;
    return events.n;
}

// ── Writing ─────────────────────────────────────────────────────
static void put(Buf *out, Buf *line) { ics_line_write(line->p, line->n, out); line->n = 0; }
static void put_text(Buf *out, Buf *b, const char *name, const char *value) {
    if (!value || !*value) return;
    buf_fmt(b, "%s:", name);
    ics_line_escape(value, b);
    put(out, b);
}
static void add_time(Buf *b, i64 t, const char *zone, bool date) {
    int o[6];
    zone_from_utc(date ? "UTC" : zone, t, o);
    buf_fmt(b, "%04d%02d%02d", CLAMP(o[0], 0, 9999), o[1], o[2]);
    if (!date) buf_fmt(b, "T%02d%02d%02d", o[3], o[4], o[5]);
}
static const char *event_zone(const CalEvent *e) { // the name to write; "UTC" also where there is none
    const char *z = zone_name_of(e->zone);
    if (!z) z = zone_name_of(NULL);
    return !z || str_eq(z, "Etc/UTC") || str_eq(z, "UTC") ? "UTC" : z;
}
static void put_time(Buf *out, Buf *b, const char *name, i64 t, const CalEvent *e, const char *zone) {
    bool utc = str_eq(zone, "UTC");
    buf_str(b, name);
    if (e->all_day) buf_str(b, ";VALUE=DATE");
    else if (!utc) { buf_str(b, ";TZID="); ics_line_param_value(zone, b); }
    buf_ch(b, ':');
    add_time(b, t, zone, e->all_day);
    if (!e->all_day && utc) buf_ch(b, 'Z');
    put(out, b);
}
static void put_rules(Buf *out, Buf *b, const CalEvent *e, const char *zone) {
    for (const char *s = e->rrule; s && *s;) {
        size_t n = strcspn(s, "\n");
        if (str_istarts(s, "RDATE:")) {
            const char *stop = s + n;
            for (const char *p = s + 6; p < stop;) { // one line each: every program reads that
                When w = when_parse(p);
                if (w.ok) put_time(out, b, "RDATE", w.wall, e, zone);
                p += strcspn(p, ",\n");
                p += *p == ',';
                if (*p == '\n') break;
            }
        } else if (n) {
            buf_str(b, "RRULE:");
            if (str_istarts(s, "RRULE:")) s += 6, n -= 6;
            for (size_t i = 0; i < n;) {
                size_t k = i;
                while (k < n && s[k] != ';') k++;
                if (i) buf_ch(b, ';');
                When w = k - i > 6 && !strncasecmp(s + i, "UNTIL=", 6) ? when_parse(s + i + 6) : (When){0};
                if (w.ok) { // of the same kind as the start, and in UTC
                    buf_str(b, "UNTIL=");
                    const Zone *z = zone_find(zone);
                    i64 t = e->all_day || w.utc || !z ? w.wall : zone_wall(z, w.wall + (w.date ? 86399 : 0));
                    add_time(b, t, "UTC", e->all_day);
                    if (!e->all_day) buf_ch(b, 'Z');
                } else for (size_t j = i; j < k; j++) if ((u8)s[j] > 32) buf_ch(b, s[j]);
                i = k + 1;
            }
            put(out, b);
        }
        s += n + (s[n] == '\n');
    }
}
static void put_guest(Buf *out, Buf *b, const Guest *g, bool organizer, bool request) {
    static const char *const status[] = {"NEEDS-ACTION", "ACCEPTED", "DECLINED", "TENTATIVE"};
    if (!g->email || !strchr(g->email, '@')) return;
    buf_str(b, organizer ? "ORGANIZER" : "ATTENDEE");
    if (g->name && *g->name) { buf_str(b, ";CN="); ics_line_param_value(g->name, b); }
    if (!organizer) {
        buf_fmt(b, ";ROLE=%s;PARTSTAT=%s", g->optional ? "OPT-PARTICIPANT" : "REQ-PARTICIPANT", status[CLAMP(g->status, 0, 3)]);
        if (request && !g->status) buf_str(b, ";RSVP=TRUE");
    }
    buf_str(b, ":mailto:");
    for (const char *s = g->email; *s; s++) if ((u8)*s > 32 && *s != 127) buf_ch(b, *s);
    put(out, b);
}
static void put_event(Buf *out, const CalEvent *e, const char *method) {
    Buf b = {0};
    const char *zone = event_zone(e);
    bool reply = str_ieq(method, "REPLY");
    buf_str(out, "BEGIN:VEVENT\r\n");
    if (e->uid && *e->uid) put_text(out, &b, "UID", e->uid);
    else {
        u8 r[16];
        random_bytes(r, sizeof r);
        buf_str(&b, "UID:");
        for (int i = 0; i < 16; i++) buf_fmt(&b, "%02x", r[i]);
        put(out, &b);
    }
    buf_str(&b, "DTSTAMP:");
    add_time(&b, (i64)time(NULL), "UTC", false);
    buf_ch(&b, 'Z');
    put(out, &b);
    if (e->sequence > 0) buf_fmt(out, "SEQUENCE:%d\r\n", e->sequence);
    put_time(out, &b, "DTSTART", e->start, e, zone);
    if (e->all_day || e->end > e->start) put_time(out, &b, "DTEND", e->all_day ? MAX(e->end, e->start + 86400) : e->end, e, zone);
    if (e->recurrence) put_time(out, &b, "RECURRENCE-ID", e->recurrence, e, zone);
    else {
        put_rules(out, &b, e, zone);
        for (int i = 0; i < e->exdates.n; i++) put_time(out, &b, "EXDATE", e->exdates.v[i], e, zone);
    }
    put_text(out, &b, "SUMMARY", e->title);
    put_text(out, &b, "LOCATION", e->place);
    put_text(out, &b, "DESCRIPTION", e->notes);
    if (e->url && *e->url) { buf_str(&b, "URL:"); for (const char *s = e->url; *s; s++) if ((u8)*s > 32) buf_ch(&b, *s); put(out, &b); }
    bool cancel = e->cancelled || str_ieq(method, "CANCEL");
    buf_fmt(out, "STATUS:%s\r\nTRANSP:%s\r\n", cancel ? "CANCELLED" : "CONFIRMED", e->busy ? "OPAQUE" : "TRANSPARENT");
    for (int i = 0; i < e->guests.n; i++) if (e->guests.v[i].organizer) { put_guest(out, &b, &e->guests.v[i], true, false); break; }
    for (int i = 0; i < e->guests.n; i++) if (!reply || !e->guests.v[i].organizer) put_guest(out, &b, &e->guests.v[i], false, str_ieq(method, "REQUEST"));
    for (int i = 0; i < e->alarms.n && (!method || !*method); i++) { // reminders are nobody else's business
        int m = e->alarms.v[i];
        buf_str(out, "BEGIN:VALARM\r\nACTION:DISPLAY\r\n");
        put_text(out, &b, "DESCRIPTION", e->title && *e->title ? e->title : "Reminder");
        if (m && m % 1440 == 0) buf_fmt(out, "TRIGGER:%sP%dD\r\n", m > 0 ? "-" : "", abs(m) / 1440);
        else buf_fmt(out, "TRIGGER:%sPT%dM\r\n", m > 0 ? "-" : "", abs(m));
        buf_str(out, "END:VALARM\r\n");
    }
    buf_str(out, "END:VEVENT\r\n");
    buf_free(&b);
}
void ics_write(const CalEvent *const *e, int n, const char *method, Buf *out) {
    buf_str(out, "BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//" APP_NAME "//Calendar//EN\r\nCALSCALE:GREGORIAN\r\n");
    if (method && *method) {
        buf_str(out, "METHOD:");
        for (const char *s = method; *s; s++) if ((*s | 32) >= 'a' && (*s | 32) <= 'z') buf_ch(out, *s);
        buf_str(out, "\r\n");
    }
    struct { const char *name; i64 from; } seen[600];
    int zones = 0;
    for (int i = 0; i < n; i++) {
        const char *z = e[i]->all_day ? "UTC" : event_zone(e[i]);
        int k = 0;
        while (k < zones && strcmp(seen[k].name, z)) k++;
        if (k < zones) seen[k].from = MIN(seen[k].from, e[i]->start);
        else if (!str_eq(z, "UTC") && zones < COUNT(seen)) { seen[zones].name = z; seen[zones++].from = e[i]->start; }
    }
    for (int i = 0; i < zones; i++) zone_vtimezone(zone_find(seen[i].name), seen[i].name, seen[i].from, out);
    for (int i = 0; i < n; i++) put_event(out, e[i], method ? method : "");
    buf_str(out, "END:VCALENDAR\r\n");
}
