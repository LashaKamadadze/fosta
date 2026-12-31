// Repeating events: RFC 5545, 3.3.10. CalEvent.rrule holds the rule; further
// lines may follow it: another rule, or "RDATE:" with moments in UTC.
#include "pim/civil.h"
#include "pim/ics_line.h"
#include "pim/zone.h"

typedef enum { SECONDLY, MINUTELY, HOURLY, DAILY, WEEKLY, MONTHLY, YEARLY } Freq;
enum { MAX_LIST = 64, MAX_STEPS = 1000000, LAST_YEAR = 2600 };
typedef struct { i8 day; i16 n; } Nth;
typedef struct {
    Freq freq;
    i64 interval, count;            // count 0: no end
    bool has_until, until_date, until_utc;
    i64 until;                      // as written, wall clock or UTC
    int wkst;                       // 0 Sunday
    u64 seconds, minutes;
    u32 hours, months;              // bit n: value n
    u32 days, days_back;            // of the month; back: bit 1 is the last day
    u64 weeks, weeks_back;
    u8 year_days[47], year_days_back[47];
    bool by_year_day;
    u8 weekdays;                    // without a number
    int n_nth; Nth nth[MAX_LIST];
    int n_pos; int pos[MAX_LIST];
} Repeat;

// ── Reading ─────────────────────────────────────────────────────
static const char day_names[7][3] = {"SU", "MO", "TU", "WE", "TH", "FR", "SA"};
static int weekday_of(const char *s) { for (int i = 0; i < 7; i++) if (!strncasecmp(s, day_names[i], 2)) return i; return -1; }
static bool number(const char **s, int *out) {
    int sign = 1, v = 0, n = 0;
    while (**s == ' ') ++*s;
    if (**s == '+' || **s == '-') sign = *(*s)++ == '-' ? -1 : 1;
    while (**s >= '0' && **s <= '9') { if (v < 100000000) v = v * 10 + **s - '0'; ++*s; n++; }
    *out = sign * v;
    return n > 0;
}
static bool repeat_parse(const char *s, Repeat *r) {
    static const char *const freqs[] = {"SECONDLY", "MINUTELY", "HOURLY", "DAILY", "WEEKLY", "MONTHLY", "YEARLY"};
    *r = (Repeat){.freq = -1, .interval = 1, .wkst = 1};
    if (str_istarts(s, "RRULE:")) s += 6;
    while (*s && *s != '\n') {
        size_t n = strcspn(s, ";\n");
        char part[1024];
        snprintf(part, sizeof part, "%.*s", (int)MIN(n, 1023), s);
        s += n + (s[n] == ';');
        char *v = strchr(part, '=');
        if (!v) continue;
        *v++ = 0;
        const char *p = v;
        int x;
        if (str_ieq(part, "FREQ")) { for (int i = 0; i < 7; i++) if (str_ieq(v, freqs[i])) r->freq = i; }
        else if (str_ieq(part, "INTERVAL")) { if (number(&p, &x) && x > 0) r->interval = x; }
        else if (str_ieq(part, "COUNT")) { if (number(&p, &x) && x > 0) r->count = x; }
        else if (str_ieq(part, "WKST")) { if ((x = weekday_of(v)) >= 0) r->wkst = x; }
        else if (str_ieq(part, "UNTIL")) {
            int y, mo, d, h = 0, mi = 0, sec = 0;
            int got = sscanf(v, "%4d%2d%2dT%2d%2d%2d", &y, &mo, &d, &h, &mi, &sec);
            if (got < 3 && (got = sscanf(v, "%4d-%2d-%2dT%2d:%2d:%2d", &y, &mo, &d, &h, &mi, &sec)) < 3) continue;
            if (mo < 1 || mo > 12 || d < 1 || d > 31 || y < 0) continue;
            r->has_until = true;
            r->until_date = got == 3;
            r->until_utc = strpbrk(v, "Zz") != NULL;
            r->until = civil_days(y, mo, d) * 86400 + h * 3600 + mi * 60 + sec;
        } else {
            for (; *p; p += *p == ',') {
                bool num = number(&p, &x);
                if (str_ieq(part, "BYDAY")) {
                    while (*p == ' ') p++;
                    int d = weekday_of(p);
                    if (d >= 0 && (!num || !x)) r->weekdays |= (u8)(1 << d);
                    else if (d >= 0 && r->n_nth < MAX_LIST && abs(x) <= 53) { r->nth[r->n_nth].day = (i8)d; r->nth[r->n_nth++].n = (i16)x; }
                } else if (!num) {}
                else if (str_ieq(part, "BYSECOND")) { if (x >= 0 && x <= 60) r->seconds |= 1ull << MIN(x, 59); }
                else if (str_ieq(part, "BYMINUTE")) { if (x >= 0 && x < 60) r->minutes |= 1ull << x; }
                else if (str_ieq(part, "BYHOUR")) { if (x >= 0 && x < 24) r->hours |= 1u << x; }
                else if (str_ieq(part, "BYMONTH")) { if (x >= 1 && x <= 12) r->months |= 1u << x; }
                else if (str_ieq(part, "BYMONTHDAY")) { if (x && abs(x) <= 31) *(x > 0 ? &r->days : &r->days_back) |= 1u << abs(x); }
                else if (str_ieq(part, "BYWEEKNO")) { if (x && abs(x) <= 53) *(x > 0 ? &r->weeks : &r->weeks_back) |= 1ull << abs(x); }
                else if (str_ieq(part, "BYYEARDAY")) { if (x && abs(x) <= 366) { (x > 0 ? r->year_days : r->year_days_back)[abs(x) / 8] |= (u8)(1 << abs(x) % 8); r->by_year_day = true; } }
                else if (str_ieq(part, "BYSETPOS")) { if (x && abs(x) <= 100000 && r->n_pos < MAX_LIST) r->pos[r->n_pos++] = x; }
                p += strcspn(p, ",");
            }
        }
    }
    return (int)r->freq >= 0;
}

// ── Which days ──────────────────────────────────────────────────
static int weeks_in(int y, int wkst) { // of the year whose weeks begin on wkst
    int jan1 = (civil_weekday(civil_days(y, 1, 1)) - wkst + 7) % 7; // week 1 has at least four days
    return jan1 == 3 || (jan1 == 2 && leap_year(y)) ? 53 : 52;
}
static bool day_match(const Repeat *r, i64 day) {
    int y, m, d;
    civil_from(day, &y, &m, &d);
    if (r->months && !(r->months >> m & 1)) return false;
    int wd = civil_weekday(day), mdays = month_days(y, m), yday = (int)(day - civil_days(y, 1, 1)) + 1, ydays = 365 + leap_year(y);
    if ((r->days || r->days_back) && !(r->days >> d & 1) && !(r->days_back >> (mdays - d + 1) & 1)) return false;
    if (r->by_year_day) {
        int back = ydays - yday + 1;
        if (!(r->year_days[yday / 8] >> yday % 8 & 1) && !(r->year_days_back[back / 8] >> back % 8 & 1)) return false;
    }
    if (r->weeks || r->weeks_back) {
        int wy = y, from_start = (wd - r->wkst + 7) % 7;          // the fourth day of its week names the year
        i64 fourth = day - from_start + 3;
        int fm, fd;
        civil_from(fourth, &wy, &fm, &fd);
        int week = (int)(fourth - civil_days(wy, 1, 1)) / 7 + 1, back = weeks_in(wy, r->wkst) - week + 1;
        if (!(r->weeks >> week & 1) && !(r->weeks_back >> back & 1)) return false;
    }
    if (r->weekdays || r->n_nth) {
        bool ok = r->weekdays >> wd & 1;
        bool month = r->freq == MONTHLY || (r->freq == YEARLY && r->months), year = r->freq == YEARLY && !r->months;
        for (int i = 0; !ok && i < r->n_nth; i++) {
            if (r->nth[i].day != wd) continue;
            int n = r->nth[i].n;
            if (month) ok = n > 0 ? (d - 1) / 7 + 1 == n : (mdays - d) / 7 + 1 == -n;
            else if (year) ok = n > 0 ? (yday - 1) / 7 + 1 == n : (ydays - yday) / 7 + 1 == -n;
            else ok = true; // a number says nothing here
        }
        if (!ok) return false;
    }
    return true;
}

// ── Expanding ───────────────────────────────────────────────────
typedef Vec(i64) Times;
typedef struct { const Repeat *r; const Zone *z; bool utc; i64 start, from, to, until, count; int max; Times *out; } Run;
static i64 to_utc(const Run *u, i64 wall) { return u->utc ? wall : zone_wall(u->z, wall); }
// One occurrence, in order; false when there are no more to come
static bool found(Run *u, i64 wall, i64 wall_start) {
    if (wall <= wall_start) return true; // the start itself has been counted
    i64 t = to_utc(u, wall);
    if (t > u->until || t >= u->to) return false;
    if (u->r->count && ++u->count > u->r->count) return false;
    if (t >= u->from) vec_push(u->out, t);
    return u->out->n < u->max;
}
static bool period(Run *u, const i64 *day, int days, i64 wall_start) {
    const Repeat *r = u->r;
    int clock = (int)(wall_start - floor_div(wall_start, 86400) * 86400);
    u32 hours = r->hours ? r->hours : 1u << (clock / 3600);
    u64 minutes = r->minutes ? r->minutes : 1ull << (clock / 60 % 60), seconds = r->seconds ? r->seconds : 1ull << (clock % 60);
    i64 total = (i64)days * __builtin_popcount(hours) * __builtin_popcountll(minutes) * __builtin_popcountll(seconds), at = 0;
    for (int i = 0; i < days; i++)
        for (u32 h = hours; h; h &= h - 1)
            for (u64 m = minutes; m; m &= m - 1)
                for (u64 s = seconds; s; s &= s - 1) {
                    at++;
                    if (r->n_pos) {
                        bool ok = false;
                        for (int k = 0; k < r->n_pos; k++) ok |= r->pos[k] > 0 ? r->pos[k] == at : r->pos[k] == at - total - 1;
                        if (!ok) continue;
                    }
                    if (!found(u, day[i] * 86400 + __builtin_ctz(h) * 3600 + __builtin_ctzll(m) * 60 + __builtin_ctzll(s), wall_start)) return false;
                }
    return true;
}
static void run_days(Run *u, i64 wall_start, i64 wall_from, i64 wall_to) {
    const Repeat *r = u->r;
    i64 day0 = floor_div(wall_start, 86400), last = MIN(floor_div(wall_to, 86400), civil_days(LAST_YEAR, 1, 1)), skip = 0;
    int y0, m0, d0;
    civil_from(day0, &y0, &m0, &d0);
    if (!r->count && wall_from > wall_start) { // nothing to count: begin close to where it is wanted
        i64 gone = floor_div(wall_from, 86400) - day0;
        i64 unit = r->freq == YEARLY ? 366 : r->freq == MONTHLY ? 31 : r->freq == WEEKLY ? 7 : 1;
        skip = MAX(gone / unit / r->interval - 2, 0);
    }
    i64 week0 = day0 - (civil_weekday(day0) - r->wkst + 7) % 7;
    for (i64 k = skip;; k++) {
        i64 a, b, step = k * r->interval;
        if (step > 1000000) return;
        if (r->freq == YEARLY) { i64 y = y0 + step; if (y > LAST_YEAR) return; a = civil_days(y, 1, 1); b = civil_days(y + 1, 1, 1); }
        else if (r->freq == MONTHLY) {
            i64 m = (i64)y0 * 12 + m0 - 1 + step;
            if (m / 12 > LAST_YEAR) return;
            a = civil_days(m / 12, (int)(m % 12) + 1, 1);
            b = a + month_days((int)(m / 12), (int)(m % 12) + 1);
        } else if (r->freq == WEEKLY) { a = week0 + step * 7; b = a + 7; }
        else { a = day0 + step; b = a + 1; }
        if (a > last) return;
        i64 day[366];
        int n = 0;
        for (i64 d = a; d < b; d++) if (day_match(r, d)) day[n++] = d;
        if (n && !period(u, day, n, wall_start)) return;
    }
}
static void run_clock(Run *u, i64 wall_start, i64 wall_from, i64 wall_to) { // hourly and faster
    const Repeat *r = u->r;
    i64 unit = r->freq == HOURLY ? 3600 : r->freq == MINUTELY ? 60 : 1, step = unit * r->interval;
    i64 base = floor_div(wall_start, unit) * unit, t = base;
    if (!r->count && wall_from > base) t = base + MAX((wall_from - base) / step - 2, 0) * step;
    i64 seen = INT64_MIN;
    bool day_ok = false;
    for (int i = 0; i < MAX_STEPS && t <= wall_to; i++) {
        i64 day = floor_div(t, 86400), next = 0;
        int clock = (int)(t - day * 86400);
        if (day != seen) { day_ok = day_match(r, day); seen = day; }
        if (!day_ok) next = (day + 1) * 86400;
        else if (r->hours && !(r->hours >> (clock / 3600) & 1)) next = t - clock % 3600 + 3600;
        else if (unit < 3600 && r->minutes && !(r->minutes >> (clock / 60 % 60) & 1)) next = t - clock % 60 + 60;
        if (next) { t += MAX((next - t + step - 1) / step, 1) * step; continue; }
        if (unit > 1 || !r->seconds || (r->seconds >> (clock % 60) & 1)) {
            u64 minutes = unit < 3600 ? 1 : r->minutes ? r->minutes : 1ull << (wall_start - floor_div(wall_start, 3600) * 3600) / 60;
            u64 seconds = unit < 60 ? 1 : r->seconds ? r->seconds : 1ull << (wall_start - floor_div(wall_start, 60) * 60);
            int total = __builtin_popcountll(minutes) * __builtin_popcountll(seconds), at = 0;
            for (u64 m = minutes; m; m &= m - 1)
                for (u64 s = seconds; s; s &= s - 1) {
                    at++;
                    bool ok = !r->n_pos;
                    for (int k = 0; k < r->n_pos; k++) ok |= r->pos[k] > 0 ? r->pos[k] == at : r->pos[k] == at - total - 1;
                    if (ok && !found(u, t + __builtin_ctzll(m) * 60 + __builtin_ctzll(s), wall_start)) return;
                }
        }
        t += step;
    }
}
static i64 until_of(const Repeat *r, const Run *u) { // the last moment
    if (!r->has_until) return INT64_MAX;
    if (r->until_date) return u->utc ? r->until : to_utc(u, r->until + 86399);
    return r->until_utc || u->utc ? r->until : to_utc(u, r->until);
}
static void open_ends(Repeat *r, i64 wall, bool all_day) { // what the rule leaves open comes from the start
    int y, m, d;
    civil_from(floor_div(wall, 86400), &y, &m, &d);
    int wd = civil_weekday(floor_div(wall, 86400));
    bool by_weekday = r->weekdays || r->n_nth, by_month_day = r->days || r->days_back, by_week = r->weeks || r->weeks_back;
    if (!by_weekday && !by_month_day && !r->by_year_day) {
        if (r->freq == WEEKLY || by_week) r->weekdays = (u8)(1 << wd);
        else if (r->freq == MONTHLY) r->days = 1u << d;
        else if (r->freq == YEARLY) { r->days = 1u << d; if (!r->months) r->months = 1u << m; }
    }
    if (all_day) r->hours = 0, r->minutes = r->seconds = 0;
}
static void run_rule(Repeat *r, const CalEvent *e, const Zone *z, i64 from, i64 to, int max, Times *out) {
    Run u = {.r = r, .z = z, .utc = e->all_day, .start = e->start, .from = from, .to = to, .count = 1, .max = max, .out = out};
    if (r->count == 1) return;
    i64 wall = e->start + (e->all_day ? 0 : zone_offset(z, e->start, NULL, NULL));
    u.until = until_of(r, &u);
    open_ends(r, wall, e->all_day);
    i64 lo = from - 2 * 86400, hi = MIN(MIN(to, u.until), (i64)1 << 40) + 2 * 86400;
    if (r->freq >= DAILY) run_days(&u, wall, lo, hi);
    else if (!e->all_day) run_clock(&u, wall, lo, hi);
}
static int by_time(const void *a, const void *b) { i64 x = *(const i64 *)a, y = *(const i64 *)b; return (x > y) - (x < y); }
int rrule_expand(const CalEvent *e, i64 from, i64 to, i64 *out, int max) {
    if (max <= 0 || from >= to) return 0;
    Times t = {0};
    if (e->start >= from && e->start < to) vec_push(&t, e->start);
    const Zone *z = zone_find(e->zone);
    if (!z) z = zone_find(NULL);
    int room = max + e->exdates.n + 1;
    int lines = 0;
    for (const char *s = e->rrule; s && *s && lines < 100; lines++) {
        size_t n = strcspn(s, "\n");
        if (str_istarts(s, "RDATE:")) {
            for (const char *p = s + 6; p < s + n;) {
                i64 v;
                int y, mo, d, h = 0, mi = 0, sec = 0;
                if (sscanf(p, "%4d%2d%2dT%2d%2d%2d", &y, &mo, &d, &h, &mi, &sec) >= 3 && mo >= 1 && mo <= 12) {
                    v = civil_days(y, mo, d) * 86400 + h * 3600 + mi * 60 + sec;
                    if (v >= from && v < to) vec_push(&t, v);
                }
                p += strcspn(p, ",\n") + 1;
            }
        } else {
            Repeat r;
            Times one = {0};
            if (repeat_parse(s, &r)) run_rule(&r, e, z, from, to, room, &one);
            for (int i = 0; i < one.n; i++) vec_push(&t, one.v[i]);
            vec_free(&one);
        }
        s += n + (s[n] == '\n');
    }
    if (t.n) qsort(t.v, (size_t)t.n, sizeof *t.v, by_time);
    int n = 0;
    for (int i = 0; i < t.n && n < max; i++) {
        bool skip = n && out[n - 1] == t.v[i];
        for (int k = 0; !skip && k < e->exdates.n; k++) skip = e->exdates.v[k] == t.v[i];
        if (!skip) out[n++] = t.v[i];
    }
    vec_free(&t);
    return n;
}

// ── Moving, and comparing ───────────────────────────────────────
static const Zone *zone_here(const CalEvent *e) { const Zone *z = zone_find(e->zone); return z ? z : zone_find(NULL); }
i64 event_wall(const CalEvent *e, i64 t) { return e->all_day ? t : t + zone_offset(zone_here(e), t, NULL, NULL); }
i64 event_unwall(const CalEvent *e, i64 wall) { return e->all_day ? floor_div(wall, 86400) * 86400 : zone_wall(zone_here(e), wall); }
static bool same_clock(const CalEvent *a, const CalEvent *b) { return a->all_day == b->all_day && (a->all_day || str_eq(a->zone ? a->zone : "", b->zone ? b->zone : "")); }
i64 event_shifted(const CalEvent *from, i64 was, const CalEvent *to, i64 is, i64 t) {
    if (was == is && same_clock(from, to)) return t;
    const i64 w = event_wall(from, was), i = event_wall(to, is), day = floor_div(event_wall(from, t), 86400);
    i64 clock = event_wall(from, t) - day * 86400, usual = w - floor_div(w, 86400) * 86400;
    if (event_unwall(from, day * 86400 + usual) == t) clock = usual; // put forward by a gap that day, it is at its usual time all the same
    const i64 there = (day + floor_div(i, 86400) - floor_div(w, 86400)) * 86400;
    return to->all_day ? there : event_unwall(to, there + clock + (i - floor_div(i, 86400) * 86400) - usual);
}
static void put_until(Buf *b, i64 t, bool date) {
    int y, m, d, sec = (int)(t - floor_div(t, 86400) * 86400);
    civil_from(floor_div(t, 86400), &y, &m, &d);
    buf_fmt(b, "%04d%02d%02d", CLAMP(y, 0, 9999), m, d);
    if (!date) buf_fmt(b, "T%02d%02d%02dZ", sec / 3600, sec / 60 % 60, sec % 60);
}
static bool between(i64 x, i64 least, i64 most) { return x >= least && x <= most; }
char *rrule_moved(const CalEvent *from, i64 was, const CalEvent *to, i64 is) {
    if (!from->rrule || (was == is && same_clock(from, to))) return from->rrule ? xstrdup(from->rrule) : NULL;
    const i64 days = floor_div(event_wall(to, is), 86400) - floor_div(event_wall(from, was), 86400), first = event_wall(from, from->start), clock = first - floor_div(first, 86400) * 86400;
    const i64 day = floor_div(first, 86400), then = event_wall(to, event_shifted(from, was, to, is, from->start));
    const int turned = (int)(then - floor_div(then, 86400) * 86400);
    const int by = (int)((days % 7 + 7) % 7), wd = civil_weekday(day);
    int y, m, d, y2, m2, d2;
    civil_from(day, &y, &m, &d);
    civil_from(day + days, &y2, &m2, &d2);
    Buf b = {0};
    buf_add(&b, "", 0);
    for (const char *s = from->rrule; *s;) {
        const char *end = s + strcspn(s, "\r\n");
        if (b.n) buf_ch(&b, '\n');
        if (str_istarts(s, "RDATE:")) {
            buf_str(&b, "RDATE:");
            bool any = false;
            for (const char *p = s + 6; p < end; p += strcspn(p, ",\r\n") + 1) {
                int o[6] = {0};
                if (sscanf(p, "%4d%2d%2dT%2d%2d%2d", o, o + 1, o + 2, o + 3, o + 4, o + 5) < 3 || o[1] < 1 || o[1] > 12) continue;
                if (any) buf_ch(&b, ',');
                put_until(&b, event_shifted(from, was, to, is, civil_days(o[0], o[1], o[2]) * 86400 + o[3] * 3600 + o[4] * 60 + o[5]), false);
                any = true;
            }
            s = end + strspn(end, "\r\n");
            continue;
        }
        Repeat r;
        const bool rule = repeat_parse(s, &r);
        const Run u = {.z = zone_here(from), .utc = from->all_day};
        if (str_istarts(s, "RRULE:")) s += 6;
        bool begun = false, week = false;
        // By a weekday with a number, "the second Tuesday" or "the last one", in either way of writing it: in every month, or in one month of the year (833)
        const bool in_month = rule && (r.freq == MONTHLY || (r.freq == YEARLY && r.months == 1u << m && !r.weeks && !r.weeks_back)), pos = in_month && !r.n_nth && r.n_pos == 1 && r.weekdays == 1u << wd;
        const bool lone = rule && !r.days && !r.days_back && !r.by_year_day && !r.weeks && !r.weeks_back, numbered = in_month && lone && !r.weekdays && !r.n_pos && r.n_nth;
        const int nth = (d - 1) / 7 + 1, more = (d2 - 1) / 7 + 1 - nth; // which Tuesday of the month it is, and by how many that changes
        bool ours = pos && lone && (r.pos[0] == -1 || r.pos[0] == nth), all = numbered;
        for (int i = 0; numbered && i < r.n_nth; i++) ours |= r.nth[i].day == wd && (r.nth[i].n == -1 || r.nth[i].n == nth), all &= r.nth[i].day == wd && (r.nth[i].n == -1 || (r.nth[i].n > 0 && between(r.nth[i].n + more, 1, 5)));
        const bool turn = ours && (pos || all);
        #define TURNED(x) ((x) == -1 ? -1 : (x) + more)
        // Days of the month: all of them are put on as many days, as long as each month has every one of them; the last day of it counts from its end
        const int length = month_days(y, m);
        bool dated = rule && r.freq >= MONTHLY && r.days >> d & 1 && !r.days_back && !r.weekdays && !r.n_nth && !r.n_pos && __builtin_popcount(r.days) > 1;
        for (int k = 1; dated && k < 32; k++) if (r.days >> k & 1) dated = between(k + days, 1, 28);
        const bool from_end = rule && r.freq == MONTHLY && !r.days && !r.weekdays && !r.n_nth && !r.n_pos && length - d + 1 < 28 && r.days_back == 1u << (length - d + 1) && between(days, -20, 20);
        while (s < end) {
            const size_t n = strcspn(s, ";\r\n");
            if (begun) buf_ch(&b, ';');
            begun = true;
            if (rule && str_istarts(s, "UNTIL=") && r.has_until) { // the last one moves as they all do
                const i64 last = r.until_date ? floor_div(r.until, 86400) * 86400 + 86399 : from->all_day ? r.until : event_wall(from, until_of(&r, &u));
                const i64 on = floor_div(last, 86400) - (!from->all_day && last - floor_div(last, 86400) * 86400 < clock) + days, wall = last + event_wall(to, is) - event_wall(from, was); // the date of the last there can be
                i64 t = to->all_day ? on * 86400 : event_unwall(to, from->all_day ? on * 86400 + 86399 : wall);
                if (!to->all_day && !from->all_day && event_wall(to, t) != wall) t = event_unwall(to, on * 86400 + turned); // there is no such time that night, and the next one may be nearer than that
                buf_str(&b, "UNTIL=");
                put_until(&b, t, to->all_day);
            } else if (rule && days && str_istarts(s, "BYDAY=") && (r.freq == WEEKLY || r.freq == DAILY || (lone && !r.n_nth && !r.n_pos))) {
                const char *sep = "BYDAY=";
                for (int k = 1; k < 8; k++) { // from Monday on
                    int from_day = (k - by + 7) % 7, on = r.weekdays >> from_day & 1;
                    for (int i = 0; i < r.n_nth; i++) on |= r.nth[i].day == from_day;
                    if (on) buf_fmt(&b, "%s%s", sep, day_names[k % 7]), sep = ",";
                }
            } else if (rule && days && str_istarts(s, "BYDAY=") && turn) {
                if (pos) buf_fmt(&b, "BYDAY=%s", day_names[(wd + by) % 7]);
                for (int i = 0; i < r.n_nth; i++) buf_fmt(&b, "%s%d%s", i ? "," : "BYDAY=", TURNED(r.nth[i].n), day_names[(wd + by) % 7]);
            } else if (rule && days && str_istarts(s, "BYSETPOS=") && turn && pos) buf_fmt(&b, "BYSETPOS=%d", TURNED(r.pos[0]));
            else if (rule && days && str_istarts(s, "BYMONTHDAY=") && dated) { const char *sep = "BYMONTHDAY="; for (int k = 1; k < 32; k++) if (r.days >> k & 1) buf_fmt(&b, "%s%d", sep, (int)(k + days)), sep = ","; }
            else if (rule && days && str_istarts(s, "BYMONTHDAY=") && from_end) { const int k = (int)days - (length - d + 1); buf_fmt(&b, "BYMONTHDAY=%d", k < 0 ? k : k + 1); }
            else if (rule && days && str_istarts(s, "BYMONTH=") && turn && r.freq == YEARLY) buf_fmt(&b, "BYMONTH=%d", m2);
            else if (rule && days && str_istarts(s, "BYMONTHDAY=") && r.days == 1u << d && !r.days_back && r.freq >= MONTHLY) buf_fmt(&b, "BYMONTHDAY=%d", d2);
            else if (rule && days && str_istarts(s, "BYMONTH=") && r.months == 1u << m && r.freq == YEARLY) buf_fmt(&b, "BYMONTH=%d", m2);
            else if (rule && !to->all_day && !from->all_day && str_istarts(s, "BYHOUR=") && r.hours == 1u << clock / 3600) buf_fmt(&b, "BYHOUR=%d", turned / 3600);
            else if (rule && !to->all_day && !from->all_day && str_istarts(s, "BYMINUTE=") && r.minutes == 1ull << clock / 60 % 60) buf_fmt(&b, "BYMINUTE=%d", turned / 60 % 60);
            else if (rule && str_istarts(s, "WKST=")) week = true, buf_fmt(&b, "WKST=%s", day_names[(r.wkst + (r.freq == WEEKLY ? by : 0)) % 7]);
            else buf_add(&b, s, n);
            s += n + (s + n < end);
        }
        if (rule && !week && by && r.freq == WEEKLY && r.interval > 1) buf_fmt(&b, ";WKST=%s", day_names[(r.wkst + by) % 7]); // every other week: which days are of one
        s = end + strspn(end, "\r\n");
    }
    return b.p;
}
static bool has_start(const CalEvent *e, i64 t) { i64 any; return rrule_expand(e, t, t + 1, &any, 1) == 1; }
bool rrule_follows(const CalEvent *from, i64 was, const CalEvent *to, i64 is) {
    const i64 w = event_wall(from, was), i = event_wall(to, is), days = floor_div(i, 86400) - floor_div(w, 86400), after = MAX(was, is) + 86400;
    if (!days || !from->rrule) return true;
    CalEvent old = *from, now = *to; // they borrow
    memset(&old.exdates, 0, sizeof old.exdates); memset(&now.exdates, 0, sizeof now.exdates);
    char *rule = now.rrule = rrule_moved(from, was, to, is);
    now.start = event_shifted(from, was, to, is, from->start);
    i64 next[4];
    const int n = rrule_expand(&old, after, after + 20 * 366 * (i64)86400, next, COUNT(next));
    bool stays = n > 0, follows = true;
    for (int k = 0; k < n; k++) {
        const i64 there = event_shifted(from, was, to, is, next[k]), date = floor_div(event_wall(to, there), 86400) - days;
        follows &= has_start(&now, there);
        stays &= has_start(&now, event_unwall(to, date * 86400 + i - floor_div(i, 86400) * 86400));
    }
    free(rule);
    return follows || !stays;
}
static int by_nth(const void *a, const void *b) { const Nth *x = a, *y = b; return x->n != y->n ? x->n - y->n : x->day - y->day; }
static int by_number(const void *a, const void *b) { return *(const int *)a - *(const int *)b; }
static bool rule_eq(const char *s, const CalEvent *a, const char *t, const CalEvent *b) {
    Repeat r[2];
    i64 until[2];
    if (!repeat_parse(s, &r[0]) || !repeat_parse(t, &r[1])) return !strncmp(s, t, MAX(strcspn(s, "\n"), strcspn(t, "\n")));
    for (int i = 0; i < 2; i++) {
        const CalEvent *e = i ? b : a;
        const Run u = {.z = zone_here(e), .utc = e->all_day};
        open_ends(&r[i], event_wall(e, e->start), e->all_day);
        until[i] = until_of(&r[i], &u);
        if ((r[i].freq != WEEKLY || r[i].interval == 1) && !r[i].weeks && !r[i].weeks_back) r[i].wkst = 1; // says nothing here
        qsort(r[i].nth, (size_t)r[i].n_nth, sizeof r[i].nth[0], by_nth);
        qsort(r[i].pos, (size_t)r[i].n_pos, sizeof r[i].pos[0], by_number);
    }
    const Repeat *x = &r[0], *y = &r[1];
    bool same = x->freq == y->freq && x->interval == y->interval && x->count == y->count && until[0] == until[1] && x->wkst == y->wkst && x->seconds == y->seconds && x->minutes == y->minutes && x->hours == y->hours &&
                x->months == y->months && x->days == y->days && x->days_back == y->days_back && x->weeks == y->weeks && x->weeks_back == y->weeks_back && x->weekdays == y->weekdays && x->n_nth == y->n_nth && x->n_pos == y->n_pos &&
                !memcmp(x->year_days, y->year_days, sizeof x->year_days) && !memcmp(x->year_days_back, y->year_days_back, sizeof x->year_days_back);
    for (int i = 0; same && i < x->n_nth; i++) same = x->nth[i].day == y->nth[i].day && x->nth[i].n == y->nth[i].n;
    for (int i = 0; same && i < x->n_pos; i++) same = x->pos[i] == y->pos[i];
    return same;
}
bool rrule_same(const CalEvent *a, const CalEvent *b) {
    const char *s = a->rrule ? a->rrule : "", *t = b->rrule ? b->rrule : "";
    if (!strcmp(s, t)) return true;
    while (*s && *t) {
        if (str_istarts(s, "RDATE:") != str_istarts(t, "RDATE:") || !(str_istarts(s, "RDATE:") ? strcspn(s, "\n") == strcspn(t, "\n") && !strncmp(s, t, strcspn(s, "\n")) : rule_eq(s, a, t, b))) return false;
        s += strcspn(s, "\n"), t += strcspn(t, "\n");
        s += *s == '\n', t += *t == '\n';
    }
    return !*s && !*t;
}

// ── In words ────────────────────────────────────────────────────
static const char *const day_full[] = {"Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"};
static const char *const month_full[] = {"January", "February", "March", "April", "May", "June", "July", "August", "September", "October", "November", "December"};
static void join(Buf *b, int i, int n, const char *last) { if (i) buf_str(b, i == n - 1 ? last : ", "); } // a, b and c
static void ordinal(Buf *b, int n) {
    int t = n % 100, u = n % 10;
    buf_fmt(b, "%d%s", n, t >= 11 && t <= 13 ? "th" : u == 1 ? "st" : u == 2 ? "nd" : u == 3 ? "rd" : "th");
}
static void place(Buf *b, int n) { // first, second, last
    static const char *const words[] = {"first", "second", "third", "fourth", "fifth"};
    if (n > 0 && n <= 5) buf_str(b, words[n - 1]);
    else if (n > 0) ordinal(b, n);
    else if (n == -1) buf_str(b, "last");
    else { place(b, -n); buf_str(b, " to last"); }
}
static void weekday_list(Buf *b, u8 mask, int wkst, const char *last) {
    int n = __builtin_popcount(mask), i = 0;
    for (int k = 0; k < 7; k++) { int d = (wkst + k) % 7; if (mask >> d & 1) { join(b, i++, n, last); buf_str(b, day_full[d]); } }
}
static void month_list(Buf *b, u32 months, const char *before) {
    int n = __builtin_popcount(months), i = 0;
    if (!n || n == 12) return;
    buf_str(b, before);
    for (int m = 1; m <= 12; m++) if (months >> m & 1) { join(b, i++, n, " and "); buf_str(b, month_full[m - 1]); }
}
static void month_days_list(Buf *b, const Repeat *r) {
    int n = __builtin_popcount(r->days) + __builtin_popcount(r->days_back), i = 0;
    for (int d = 1; d <= 31; d++) if (r->days >> d & 1) { join(b, i++, n, " and "); if (!i || i == 1) buf_str(b, "the "); ordinal(b, d); }
    for (int d = 1; d <= 31; d++) if (r->days_back >> d & 1) { join(b, i++, n, " and "); buf_str(b, "the "); place(b, -d); buf_str(b, " day"); }
}
void rrule_text(const char *rrule, char *out, int max) {
    Buf b = {0};
    Repeat r;
    int extra = 0;
    if (max <= 0) return;
    buf_add(&b, "", 0);
    for (const char *s = rrule; s && *s; ) {
        if (str_istarts(s, "RDATE:")) { extra++; for (const char *p = s; *p && *p != '\n'; p++) extra += *p == ','; }
        s = strchr(s, '\n');
        if (s) s++;
    }
    if (!rrule || !*rrule || !repeat_parse(rrule, &r)) {
        if (extra) buf_fmt(&b, "Also on %d other day%s", extra, extra == 1 ? "" : "s");
        else buf_str(&b, "Does not repeat");
        snprintf(out, (size_t)max, "%s", b.p);
        buf_free(&b);
        return;
    }
    static const char *const units[] = {"second", "minute", "hour", "day", "week", "month", "year"};
    const u8 work = 0x3E, all = 0x7F, rest = 0x41;
    bool by_month_day = r.days || r.days_back, monthly = r.freq == MONTHLY || r.freq == YEARLY;
    if ((r.freq == WEEKLY || r.freq == DAILY) && r.interval == 1 && r.weekdays == work && !r.n_pos) buf_str(&b, "Every weekday");
    else if (r.freq == WEEKLY && r.interval == 1 && r.weekdays == all) buf_str(&b, "Every day");
    else {
        if (r.interval == 1) buf_fmt(&b, "Every %s", units[r.freq]);
        else buf_fmt(&b, "Every %lld %ss", (long long)r.interval, units[r.freq]);
        if (monthly && (r.weekdays || r.n_nth)) {
            if (by_month_day && r.weekdays && !r.n_nth) { // Friday the 13th
                buf_str(&b, " on ");
                weekday_list(&b, r.weekdays, r.wkst, " or ");
                buf_str(&b, " when it is ");
                month_days_list(&b, &r);
            } else if (r.weekdays && !r.n_nth && r.n_pos) { // the last weekday
                buf_str(&b, " on the ");
                for (int i = 0; i < r.n_pos; i++) { join(&b, i, r.n_pos, " and "); place(&b, r.pos[i]); }
                buf_ch(&b, ' ');
                if (r.weekdays == work) buf_str(&b, "weekday");
                else if (r.weekdays == all) buf_str(&b, "day");
                else if (r.weekdays == rest) buf_str(&b, "weekend day");
                else weekday_list(&b, r.weekdays, r.wkst, " or ");
            } else {
                buf_str(&b, r.weekdays ? " on every " : " on the ");
                if (r.weekdays) weekday_list(&b, r.weekdays, r.wkst, " and ");
                if (r.weekdays && r.n_nth) buf_str(&b, " and the ");
                for (int i = 0; i < r.n_nth; i++) {
                    join(&b, i, r.n_nth, " and ");
                    place(&b, r.nth[i].n);
                    if (i + 1 >= r.n_nth || r.nth[i + 1].day != r.nth[i].day) buf_fmt(&b, " %s", day_full[(int)r.nth[i].day]);
                }
            }
            month_list(&b, r.months, r.freq == YEARLY ? " of " : " in ");
        } else if (r.freq == YEARLY && __builtin_popcount(r.months) == 1 && __builtin_popcount(r.days) == 1 && !r.days_back) {
            buf_fmt(&b, " on %d %s", __builtin_ctz(r.days), month_full[__builtin_ctz(r.months) - 1]);
        } else if (monthly && by_month_day) {
            buf_str(&b, " on ");
            month_days_list(&b, &r);
            month_list(&b, r.months, r.freq == YEARLY ? " of " : " in ");
        } else {
            u8 days = r.weekdays;
            for (int i = 0; i < r.n_nth; i++) days |= (u8)(1 << r.nth[i].day);
            if (days == work) buf_str(&b, " on weekdays");
            else if (days && days != all) { buf_str(&b, " on "); weekday_list(&b, days, r.wkst, " and "); }
            else if (by_month_day) { buf_str(&b, " on "); month_days_list(&b, &r); }
            month_list(&b, r.months, " in ");
        }
        if (r.weeks || r.weeks_back) {
            int n = __builtin_popcountll(r.weeks) + __builtin_popcountll(r.weeks_back), i = 0;
            buf_str(&b, n > 1 ? " in weeks " : " in week ");
            for (int w = 1; w <= 53; w++) if (r.weeks >> w & 1) { join(&b, i++, n, " and "); buf_fmt(&b, "%d", w); }
            for (int w = 1; w <= 53; w++) if (r.weeks_back >> w & 1) { join(&b, i++, n, " and "); buf_fmt(&b, "%d from the end", w); }
        }
        if (r.by_year_day) {
            int i = 0;
            buf_str(&b, " on day ");
            for (int d = 1; d <= 366 && i < 10; d++) if (r.year_days[d / 8] >> d % 8 & 1) { if (i++) buf_str(&b, ", "); buf_fmt(&b, "%d", d); }
            for (int d = 1; d <= 366 && i < 10; d++) if (r.year_days_back[d / 8] >> d % 8 & 1) { if (i++) buf_str(&b, ", "); buf_fmt(&b, "%d from the end", d); }
            buf_str(&b, " of the year");
        }
    }
    if (r.hours && r.freq >= DAILY) {
        int n = __builtin_popcount(r.hours), i = 0, minute = r.minutes ? __builtin_ctzll(r.minutes) : 0;
        buf_str(&b, " at ");
        for (int h = 0; h < 24; h++) if (r.hours >> h & 1) { join(&b, i++, n, " and "); buf_fmt(&b, "%d:%02d", h, minute); }
    }
    if (r.count) buf_fmt(&b, r.count == 1 ? ", once" : ", %lld times", (long long)r.count);
    else if (r.has_until) {
        int y, m, d;
        civil_from(floor_div(r.until, 86400), &y, &m, &d);
        buf_fmt(&b, " until %d %s %d", d, month_full[m - 1], y);
    }
    if (extra) buf_fmt(&b, ", and on %d other day%s", extra, extra == 1 ? "" : "s");
    size_t n = MIN(b.n, (size_t)max - 1);
    while (n < b.n && n && ((u8)b.p[n] & 0xC0) == 0x80) n--;
    memcpy(out, b.p, n);
    out[n] = 0;
    buf_free(&b);
}
