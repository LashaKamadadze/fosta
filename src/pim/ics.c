// iCalendar, both ways: RFC 5545, and RFC 5546 for invitations.
#include "pim/civil.h"
#include "pim/ics_line.h"
#include "pim/zone.h"
#include <time.h>

enum { MAX_EVENTS = ICS_MOST, MAX_DATES = 5000 };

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
typedef struct { int from, to; CalEvent on; } Observance; // on: when it begins, year after year, as a series
typedef struct { int key; const char *name; } Then;
typedef struct { char *tzid; const char *name; Vec(Observance) parts; Vec(Then) then, fixed; } NamedZone; // name: known without its rules. then: what they say for events of a month, NULL: no zone does this; fixed: by offset
typedef struct { NamedZone *v; int n, cap; } Zones;

static int offset_parse(const char *s) {
    int sign = *s == '-' ? -1 : 1, h = 0, m = 0, sec = 0;
    if (*s == '+' || *s == '-') s++;
    sscanf(s, strchr(s, ':') ? "%2d:%2d:%2d" : "%2d%2d%2d", &h, &m, &sec);
    return CLAMP(sign * (h * 3600 + m * 60 + sec), -86400, 86400);
}
static char *posix_offset(int off) { // the name and the offset, which POSIX counts westward
    int a = abs(off);
    Buf b = {0};
    buf_fmt(&b, "<%c%02d%02d>%s%d:%02d:%02d", off < 0 ? '-' : '+', a / 3600, a / 60 % 60, off > 0 ? "-" : "", a / 3600, a / 60 % 60, a % 60);
    return b.p;
}
static void add_repeat(char **rrule, const char *s, size_t n) { // one more line
    Buf b = {0};
    if (*rrule) { buf_str(&b, *rrule); buf_ch(&b, '\n'); }
    for (size_t i = 0; i < n; i++) if (strchr("=;,+-:", s[i]) || (s[i] >= '0' && s[i] <= '9') || ((s[i] | 32) >= 'a' && (s[i] | 32) <= 'z')) buf_ch(&b, s[i] >= 'a' ? (char)(s[i] - 32) : s[i]);
    free(*rrule);
    *rrule = b.p;
}
static void add_dates(char **rrule, const i64 *t, int n) { // "RDATE:…" as a line of the rule, in UTC
    Buf b = {0};
    buf_str(&b, "RDATE:");
    for (int i = 0; i < n; i++) {
        int o[6];
        zone_from_utc("UTC", t[i], o);
        buf_fmt(&b, "%s%04d%02d%02dT%02d%02d%02dZ", i ? "," : "", o[0], o[1], o[2], o[3], o[4], o[5]);
    }
    if (n) add_repeat(rrule, b.p, b.n);
    buf_free(&b);
}
static void zone_drop(NamedZone *z) {
    for (int k = 0; k < z->parts.n; k++) free(z->parts.v[k].on.rrule), free(z->parts.v[k].on.zone);
    vec_free(&z->parts); vec_free(&z->then); vec_free(&z->fixed);
    free(z->tzid);
}
static Zones zones_read(const char *text, size_t n) {
    enum { MOST_ZONES = 1000, MOST_PARTS = 400 };
    Zones zs = {0};
    LineReader r = {text, text + n};
    CardLine l = {0};
    NamedZone z = {0};
    Observance now = {0};
    Vec(i64) dates = {0};
    char *place = NULL;
    bool in = false;
    while (ics_line_next(&r, &l)) {
        bool begin = str_eq(l.name, "BEGIN"), end = str_eq(l.name, "END"), part = str_ieq(l.value, "DAYLIGHT") || str_ieq(l.value, "STANDARD");
        if (begin && str_ieq(l.value, "VTIMEZONE")) in = true;
        else if (!in) continue;
        else if (begin || (end && part)) {
            if (end && now.on.busy && z.parts.n < MOST_PARTS) {
                now.on.zone = posix_offset(now.from); // its clocks before the change say when that is
                now.on.start -= now.from;
                for (int i = 0; i < dates.n; i++) dates.v[i] -= now.from;
                add_dates(&now.on.rrule, dates.v, dates.n);
                vec_push(&z.parts, now);
                now = (Observance){0};
            }
            free(now.on.rrule);
            now = (Observance){0};
            dates.n = 0;
        } else if (end) {
            if (!str_ieq(l.value, "VTIMEZONE")) continue;
            in = false;
            z.name = z.tzid ? zone_name_sure(z.tzid) : NULL;
            if (!z.name && place) z.name = zone_name_sure(place);
            if (z.tzid && zs.n < MOST_ZONES) vec_push(&zs, z); else zone_drop(&z);
            z = (NamedZone){0};
            free(place);
            place = NULL;
        } else if (str_eq(l.name, "TZID")) { free(z.tzid); z.tzid = ics_line_text(l.value); }
        else if (str_eq(l.name, "X-LIC-LOCATION") || str_eq(l.name, "X-MICROSOFT-CDO-TZID-IANA")) { free(place); place = ics_line_text(l.value); }
        else if (str_eq(l.name, "TZOFFSETTO")) now.to = offset_parse(l.value);
        else if (str_eq(l.name, "TZOFFSETFROM")) now.from = offset_parse(l.value);
        else if (str_eq(l.name, "DTSTART")) { When w = when_parse(l.value); now.on.start = w.wall; now.on.busy = w.ok; }
        else if (str_eq(l.name, "RDATE")) {
            for (const char *s = l.value; *s && dates.n < MAX_DATES; s += strcspn(s, ","), s += *s == ',') { When w = when_parse(s); if (w.ok) vec_push(&dates, w.wall); }
        } else if (str_eq(l.name, "RRULE") && strlen(l.value) < 400) add_repeat(&now.on.rrule, l.value, strcspn(l.value, "\n"));
    }
    free(now.on.rrule);
    vec_free(&dates);
    zone_drop(&z); // cut off in the middle
    free(place);
    return zs;
}
static int turn_cmp(const void *a, const void *b) { i64 x = *(const i64 *)a, y = *(const i64 *)b; return (x > y) - (x < y); }
static ZoneStep *zone_steps(const NamedZone *z, i64 from, i64 to, int *n) { // what its clocks do between the two
    typedef struct { ZoneStep s; int before; } Turn;
    enum { MOST = 1000 };
    Vec(Turn) v = {0};
    i64 at[MOST];
    for (int i = 0; i < z->parts.n; i++) {
        const Observance *o = &z->parts.v[i];
        int k = rrule_expand(&o->on, from - 400 * 86400, to, at, MOST), j = 0;
        if (!k) k = rrule_expand(&o->on, MIN(o->on.start, from), from, at, MOST), j = MAX(k - 1, 0); // it was the last time long ago
        for (; j < k; j++) vec_push(&v, ((Turn){{at[j], o->to}, o->from}));
    }
    for (int i = 0; !v.n && i < z->parts.n; i++) vec_push(&v, ((Turn){{to, z->parts.v[i].to}, z->parts.v[i].from})); // they all come later
    qsort(v.v, (size_t)v.n, sizeof *v.v, turn_cmp);
    ZoneStep *s = xmalloc((size_t)(v.n + 1) * sizeof *s);
    s[0] = (ZoneStep){INT64_MIN, v.v[0].before};
    for (int i = 0; i < v.n; i++) s[i + 1] = v.v[i].s;
    *n = v.n + 1;
    vec_free(&v);
    return s;
}
static const char *zone_named(Zones *zs, const char *tzid, i64 wall, int *shift) { // an IANA name; NULL: unknown, taken as local time. shift: what its clocks are to be read ahead
    NamedZone *z = NULL;
    *shift = 0;
    if (!tzid || !*tzid) return NULL;
    for (int i = 0; i < zs->n && !z; i++) if (str_eq(zs->v[i].tzid, tzid)) z = &zs->v[i];
    if (!z || z->name || !z->parts.n) return z && z->name ? z->name : zone_name_of(tzid);
    // The rules that the file gives, and the zone that keeps them: in the year that begins with the event, for many files know
    // nothing of the time before it, or in its own year, or else now: many write today's rules even for what is long past
    int y, m, d, now, off = 0;
    civil_from((i64)time(NULL) / 86400, &now, &m, &d);
    civil_from(floor_div(wall, 86400), &y, &m, &d);
    const Then *known = NULL;
    for (int i = z->then.n; i-- > 0 && !known;) if (z->then.v[i].key == y * 12 + m) known = &z->then.v[i];
    if (known && known->name) return known->name;
    const char *name = NULL;
    for (int k = 0; k < (known ? 1 : 3) && !name; k++) {
        const i64 from = civil_days(k < 2 ? y : now, k ? 1 : m, 1) * 86400, to = from + 365 * 86400;
        int n;
        ZoneStep *s = zone_steps(z, from, to, &n);
        if (!known) name = zone_like(tzid, s, n, from, to);
        for (int i = 0; !k && i < n; i++) if (!i || s[i].at + s[i - 1].off <= wall) off = s[i].off;
        free(s);
    }
    if (!known && z->then.n < 5000) vec_push(&z->then, ((Then){y * 12 + m, name}));
    // No such zone in the world, and a server takes no other: this time at least is right
    if (name) return name;
    for (int i = 0; i < z->fixed.n && !name; i++) if (z->fixed.v[i].key == off) name = z->fixed.v[i].name;
    if (!name) vec_push(&z->fixed, ((Then){off, name = zone_fixed(off)}));
    *shift = zone_offset(zone_find(name), wall, NULL, NULL) - off;
    return name;
}

// ── Reading events ──────────────────────────────────────────────
typedef struct { When w; char *tzid; } Stamp;
typedef Vec(Stamp) Stamps;
typedef struct {
    CalEvent *e;
    Stamp start, end, recurrence;
    int shift;
    Stamps ex, rd;
    i64 length;
    bool has_length, free_time, whole_day, tentative;
    char *html_notes, *meeting, *page;
    Vec(char *) triggers; // of alarms, resolved at the end
} Reading;

// Its times, and the name of their zone. Outlook also writes TZID=tzone://Microsoft/Utc:20270102T100000 and TZID=(UTC+01:00) Berlin:20270102T100000, without the
// quotes that a colon needs: then the rest of the name stands before the time
static const char *times_of(const CardLine *l, char **tzid) {
    const char *z = ics_line_param(l, "TZID"), *v = l->value, *colon = strrchr(v, ':');
    Buf b = {0};
    if (z) buf_str(&b, z);
    if (z && colon && !when_parse(v).ok && when_parse(colon + 1).ok) buf_fmt(&b, ":%.*s", (int)(colon - v), v), v = colon + 1;
    *tzid = b.p;
    return v;
}
static Stamp stamp(const CardLine *l) {
    Stamp s = {0};
    s.w = when_parse(times_of(l, &s.tzid));
    return s;
}
static void set_stamp(Stamp *to, const CardLine *l) {
    Stamp s = stamp(l);
    if (!s.w.ok) { free(s.tzid); return; }
    free(to->tzid);
    *to = s;
}
static void add_stamps(Stamps *to, const CardLine *l) {
    char *z;
    for (const char *s = times_of(l, &z); *s && to->n < MAX_DATES;) {
        Stamp st = {.w = when_parse(s)};
        if (st.w.ok) { st.tzid = z ? xstrdup(z) : NULL; vec_push(to, st); }
        s += strcspn(s, ",");
        s += *s == ',';
    }
    free(z);
}
typedef struct { CalEvent *e; char *tzid; i64 clock; int shift; Zones *zones; } Place; // where and when an event begins: what the times beside it are read by
static i64 resolve(const Stamp *s, const Place *at) {
    i64 wall = s->w.wall;
    if (at->e->all_day) return floor_div(wall, 86400) * 86400;
    if (s->w.utc) return wall;
    int shift = at->shift;
    if (s->w.date) wall += at->clock; // only a day: at the hour of the others
    const char *z = !s->tzid || s->w.date || str_eq(s->tzid, at->tzid) ? at->e->zone : zone_named(at->zones, s->tzid, wall, &shift);
    const Zone *zone = zone_find(z);
    return zone_wall(zone ? zone : zone_find(NULL), wall + shift);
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
// Outlook's uid of one day of a series can hold that day, where the series has zeros. Both are the same meeting ([MS-OXCICAL] 2.1.3.1.1.20.26). Not
// without a RECURRENCE-ID: the end of that day would then be the end of all
static void uid_plain(char *uid) {
    if (uid && strlen(uid) >= 82 && !strncasecmp(uid, "040000008200E00074C5B7101A82E008", 32) && strspn(uid, "0123456789abcdefABCDEF") == strlen(uid)) memset(uid + 32, '0', 8);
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
    else if (str_eq(n, "X-GOOGLE-CONFERENCE") || str_eq(n, "CONFERENCE") || str_eq(n, "X-MICROSOFT-SKYPETEAMSMEETINGURL") || str_eq(n, "X-MICROSOFT-ONLINEMEETINGCONFLINK")) { if (str_istarts(l->value, "http")) set_text(&d->meeting, l); } // not conf:sip:
    else if (str_eq(n, "ATTACH")) { // Stalwart writes the link of an event so. A file has a name or a type
        if ((str_istarts(l->value, "https://") || str_istarts(l->value, "http://")) && !ics_line_param(l, "FMTTYPE") && !ics_line_param(l, "FILENAME") && !ics_line_param(l, "X-FILENAME")) set_text(&d->page, l);
    } else if (str_eq(n, "DTSTART")) set_stamp(&d->start, l);
    else if (str_eq(n, "DTEND")) set_stamp(&d->end, l);
    else if (str_eq(n, "DURATION")) d->has_length = duration_parse(l->value, &d->length);
    else if (str_eq(n, "RECURRENCE-ID")) set_stamp(&d->recurrence, l);
    else if (str_eq(n, "RRULE")) { if (*l->value && strlen(l->value) < 4000) add_repeat(&e->rrule, l->value, strcspn(l->value, "\n")); }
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
static bool only_answer(const Reading *d, const char *method) { return !d->start.w.ok && method && str_eq(method, "REPLY") && d->e->uid && d->e->guests.n; } // it need not say when that is (RFC 5546, 3.2.3): its start stays 0
static void event_end(Reading *d, Zones *zs) {
    CalEvent *e = d->e;
    const When *s = &d->start.w;
    if (!s->ok && d->recurrence.w.ok) { // which day an answer is for is said all the same
        Stamp *x = &d->recurrence;
        const char *z = x->w.date ? NULL : x->w.utc ? "UTC" : zone_named(zs, x->tzid, x->w.wall, &d->shift);
        CalEvent of = {.zone = (char *)z, .all_day = x->w.date};
        e->recurrence = resolve(x, &(Place){&of, x->tzid, 0, d->shift, zs});
    }
    if (s->ok) {
        // Midnight to midnight, and the program says that it means the whole day
        if (d->whole_day && !s->utc && s->wall % 86400 == 0 && (!d->end.w.ok || d->end.w.wall % 86400 == 0)) d->start.w.date = true;
        e->all_day = s->date;
        if (!e->all_day) {
            const char *z = s->utc ? "UTC" : zone_named(zs, d->start.tzid, s->wall, &d->shift);
            e->zone = z ? xstrdup(z) : NULL;
            if (!z && d->start.tzid && *d->start.tzid) e->zone_odd = xstrdup(d->start.tzid);
        }
        const Place here = {e, d->start.tzid, s->wall - floor_div(s->wall, 86400) * 86400, d->shift, zs}, midnight = {e, d->start.tzid, 0, d->shift, zs};
        e->start = resolve(&d->start, &here);
        i64 end = e->start;
        if (d->end.w.ok) end = resolve(&d->end, &midnight);
        else if (d->has_length) end = e->start + d->length;
        if (e->all_day) { end = floor_div(end + 86399, 86400) * 86400; if (end <= e->start) end = e->start + 86400; }
        e->end = MAX(end, e->start);
        for (int i = 0; i < d->ex.n; i++) vec_push(&e->exdates, resolve(&d->ex.v[i], &here));
        i64 *extra = xmalloc((size_t)MAX(d->rd.n, 1) * sizeof *extra);
        for (int i = 0; i < d->rd.n; i++) extra[i] = resolve(&d->rd.v[i], &here);
        add_dates(&e->rrule, extra, d->rd.n);
        free(extra);
        if (d->recurrence.w.ok) uid_plain(e->uid);
        if (d->recurrence.w.ok) { // of the same kind as its series, whatever this day has become. As long as nobody knows that, as it is written
            Stamp *x = &d->recurrence;
            if (d->whole_day && x->w.wall % 86400 == 0) x->w.date = true;
            CalEvent of = {.zone = e->zone, .all_day = x->w.date};
            e->recurrence = resolve(x, &(Place){&of, d->start.tzid, 0, d->shift, zs});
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
        html_words(d->html_notes, strlen(d->html_notes), &b);
        e->notes = b.p;
    }
    if (!e->url && d->meeting) { e->url = d->meeting; d->meeting = NULL; }
    if (!e->url && d->page) { e->url = d->page; d->page = NULL; }
}
static void draft_clear(Reading *d) {
    free(d->start.tzid); free(d->end.tzid); free(d->recurrence.tzid);
    for (int i = 0; i < d->ex.n; i++) free(d->ex.v[i].tzid);
    for (int i = 0; i < d->rd.n; i++) free(d->rd.v[i].tzid);
    for (int i = 0; i < d->triggers.n; i++) free(d->triggers.v[i]);
    vec_free(&d->ex); vec_free(&d->rd); vec_free(&d->triggers);
    free(d->html_notes);
    free(d->meeting); free(d->page);
    *d = (Reading){0};
}
void ics_event_free(CalEvent *e) {
    if (!e) return;
    free(e->uid); free(e->title); free(e->place); free(e->notes); free(e->url); free(e->zone); free(e->zone_odd); free(e->rrule);
    for (int i = 0; i < e->guests.n; i++) { free(e->guests.v[i].name); free(e->guests.v[i].email); }
    vec_free(&e->guests); vec_free(&e->exdates); vec_free(&e->alarms);
    free(e);
}
// The events of series, in the order of their uid: a file may have 100000
typedef struct { const char *uid; int at; } Series;
typedef struct { Series *v; int n, cap; } AllSeries;
static int series_cmp(const void *a, const void *b) { return strcmp(((const Series *)a)->uid, ((const Series *)b)->uid); }
static void series_sort(CalEvent *const *e, int n, AllSeries *out) {
    for (int i = 0; i < n; i++) if (e[i]->uid && !e[i]->recurrence) vec_push(out, ((Series){e[i]->uid, i}));
    if (out->n) qsort(out->v, (size_t)out->n, sizeof *out->v, series_cmp);
}
static int series_of(const AllSeries *all, const CalEvent *day) { // -1: it is not there
    const Series key = {day->uid, 0}, *s = day->uid && day->recurrence && all->n ? bsearch(&key, all->v, (size_t)all->n, sizeof *all->v, series_cmp) : NULL;
    return s ? s->at : -1;
}
typedef struct { char *tzid; i64 clock; int shift; Stamp day; } Origin; // of an event, until its series is known
static Origin origin(Reading *d) {
    Origin o = {d->start.tzid, d->start.w.wall - floor_div(d->start.w.wall, 86400) * 86400, d->shift, d->recurrence};
    d->start.tzid = d->recurrence.tzid = NULL;
    return o;
}
static _Thread_local bool cut;
bool *ics_cut(void) { return &cut; }
int ics_parse(const char *p, size_t n, CalEvent ***out, char method[16]) {
    cut = false;
    char *text = ics_file_text(p, n);
    size_t len = strlen(text);
    Zones zs = zones_read(text, len);
    Vec(CalEvent *) events = {0};
    Vec(Origin) origins = {0};
    LineReader r = {text, text + len};
    CardLine l = {0};
    Reading d = {0};
    int inside = 0; // components within the event
    bool alarm = false;
    if (method) *method = 0;
    while (ics_line_next(&r, &l)) {
        if (str_eq(l.name, "BEGIN")) {
            if (d.e) { inside++; alarm = inside == 1 && str_ieq(l.value, "VALARM"); }
            else if (str_ieq(l.value, "VEVENT") && events.n >= MAX_EVENTS) cut = true;
            else if (str_ieq(l.value, "VEVENT")) { d.e = xcalloc(1, sizeof *d.e); inside = 0; alarm = false; }
        } else if (str_eq(l.name, "END")) {
            if (d.e && str_ieq(l.value, "VEVENT")) {
                event_end(&d, &zs);
                if (d.start.w.ok || only_answer(&d, method)) { vec_push(&events, d.e); vec_push(&origins, origin(&d)); }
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
        if (d.start.w.ok || only_answer(&d, method)) { vec_push(&events, d.e); vec_push(&origins, origin(&d)); }
        else ics_event_free(d.e);
        draft_clear(&d);
    }
    AllSeries all = {0};
    series_sort(events.v, events.n, &all);
    for (int i = 0; i < events.n; i++) { // a timed series may have a day that is a whole one, and the other way round
        int k = series_of(&all, events.v[i]);
        if (k < 0) continue;
        Stamp *day = &origins.v[i].day;
        const Place at = {events.v[k], origins.v[k].tzid, origins.v[k].clock, origins.v[k].shift, &zs};
        i64 t = resolve(day, &at), there;
        if (!day->w.utc && !day->w.date && day->w.wall % 86400 == 0 && at.clock && !rrule_expand(events.v[k], t, t + 1, &there, 1)) { // Exchange writes midnight for a day of a series that begins at another hour
            day->w.date = true;
            t = resolve(day, &at);
        }
        events.v[i]->recurrence = t;
    }
    vec_free(&all);
    for (int i = 0; i < origins.n; i++) free(origins.v[i].tzid), free(origins.v[i].day.tzid);
    vec_free(&origins);
    for (int i = 0; i < zs.n; i++) zone_drop(&zs.v[i]);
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
static void put_event(Buf *out, const CalEvent *e, const CalEvent *series, const char *method) { // series: whose day e is, if that is in the file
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
    const Zone *z = zone_find(zone); // an end in the hour that comes twice, when summer is over: its clock time would mean the first one
    if (!e->all_day && e->end > e->start && z && zone_wall(z, e->end + zone_offset(z, e->end, NULL, NULL)) != e->end) buf_fmt(out, "DURATION:PT%lldS\r\n", (long long)(e->end - e->start));
    else if (e->all_day || e->end > e->start) put_time(out, &b, "DTEND", e->all_day ? MAX(e->end, e->start + 86400) : e->end, e, zone);
    if (e->recurrence) {
        CalEvent of = series ? *series : *e; // it is told as the series tells its days, not as this one is
        if (!series && e->recurrence % 86400) of.all_day = false;
        put_time(out, &b, "RECURRENCE-ID", e->recurrence, &of, series ? event_zone(series) : of.all_day == e->all_day ? zone : "UTC");
    } else {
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
    AllSeries all = {0};
    series_sort((CalEvent *const *)e, n, &all);
    for (int i = 0; i < n; i++) { int k = series_of(&all, e[i]); put_event(out, e[i], k >= 0 ? e[k] : NULL, method ? method : ""); }
    vec_free(&all);
    buf_str(out, "END:VCALENDAR\r\n");
}
