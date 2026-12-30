// Dates as numbers: everything the planner counts is a Day, and only the edges
// (reading an event, storing one) know about zones and daylight saving time.
#include "app/calendar.h"
#include "pim/pim.h"
#include <time.h>

// ── The calendar ────────────────────────────────────────────────
static int floor_div(int a, int b) { return a / b - (a % b < 0); }

Day day_make(int y, int month, int d) {
    int m0 = month - 1;
    y += floor_div(m0, 12);
    m0 -= floor_div(m0, 12) * 12;
    // Years that begin in March put the leap day at the end
    int yy = m0 < 2 ? y - 1 : y, mm = (m0 + 10) % 12;
    int era = floor_div(yy, 400), yoe = yy - era * 400;
    int doy = (153 * mm + 2) / 5 + d - 1;
    return era * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468;
}
void day_split(Day day, int *y, int *month, int *dom) {
    int z = day + 719468, era = floor_div(z, 146097), doe = z - era * 146097;
    int yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mm = (5 * doy + 2) / 153;
    int m = mm < 10 ? mm + 3 : mm - 9;
    if (y) *y = yoe + era * 400 + (m <= 2);
    if (month) *month = m;
    if (dom) *dom = doy - (153 * mm + 2) / 5 + 1;
}
int month_length(int y, int month) { return day_make(y, month + 1, 1) - day_make(y, month, 1); }
int day_weekday(Day d) { int w = (d + 3) % 7; return w < 0 ? w + 7 : w; }
int day_week_number(Day d) {
    // The week belongs to the year its Thursday is in
    int y;
    Day thursday = d - day_weekday(d) + 3;
    day_split(thursday, &y, NULL, NULL);
    return (thursday - day_make(y, 1, 1)) / 7 + 1;
}
Day day_add_months(Day d, int n) {
    int y, m, dom, yy, mm;
    day_split(d, &y, &m, &dom);
    Day first = day_make(y, m + n, 1);
    day_split(first, &yy, &mm, NULL);
    return first + MIN(dom, month_length(yy, mm)) - 1;
}
Day week_first(Day d, bool monday) { return d - (monday ? day_weekday(d) : (day_weekday(d) + 1) % 7); }
Day month_first(Day d) {
    int dom;
    day_split(d, NULL, NULL, &dom);
    return d - dom + 1;
}

// ── Moments ─────────────────────────────────────────────────────
Day day_of(i64 t, const char *zone, int *minute) {
    int v[6] = {1970, 1, 1, 0, 0, 0};
    zone_from_utc(zone && *zone ? zone : NULL, t, v);
    if (minute) *minute = v[3] * 60 + v[4];
    return day_make(v[0], v[1], v[2]);
}
i64 day_at(Day d, int minute, const char *zone) {
    int y, m, dom, over = floor_div(minute, DAY_MIN);
    day_split(d + over, &y, &m, &dom);
    minute -= over * DAY_MIN;
    return zone_to_utc(zone && *zone ? zone : NULL, y, m, dom, minute / 60, minute % 60, 0);
}
Day today(void) { return day_of(time(NULL), NULL, NULL); }

// ── Spans ───────────────────────────────────────────────────────
static i64 midnight_of(i64 t) { return t - ((t % 86400) + 86400) % 86400; }

Span span_of(i64 start, i64 end, bool all_day, const char *zone) {
    Span s = {.all_day = all_day};
    if (end < start) end = start;
    if (all_day) {
        // Dates are stored as midnight UTC; some calendars send local midnights
        if (start % 86400 == 0) {
            s.first = (Day)(start / 86400);
            s.last = (Day)(midnight_of(end - 1) / 86400);
        } else {
            s.first = day_of(start, zone, NULL);
            s.last = day_of(end - 1, zone, NULL);
        }
        s.last = MAX(s.last, s.first);
        s.to = DAY_MIN;
        return s;
    }
    s.first = day_of(start, zone, &s.from);
    s.last = day_of(end, zone, &s.to);
    // Ending at midnight is ending with the day before
    if (s.last > s.first && s.to == 0) s.last--, s.to = DAY_MIN;
    // When the clocks go back, a short event can end "before" it began
    if (s.last < s.first || (s.last == s.first && s.to < s.from)) {
        s.last = s.first;
        s.to = MIN(DAY_MIN, s.from + (int)((end - start) / 60));
    }
    return s;
}
void span_times(Span s, bool all_day, const char *zone, i64 *start, i64 *end) {
    if (all_day) {
        *start = (i64)s.first * 86400;
        *end = ((i64)MAX(s.last, s.first) + 1) * 86400;
        return;
    }
    *start = day_at(s.first, s.from, zone);
    *end = MAX(*start, day_at(s.last, s.to, zone));
}

// ── Words for them ──────────────────────────────────────────────
const char *weekday_name(int w) { return tr_weekday((CLAMP(w, 0, 6) + 1) % 7, false); }
const char *weekday_short(int w) { return tr_weekday((CLAMP(w, 0, 6) + 1) % 7, true); }
const char *month_name(int m) { return tr_month(CLAMP(m, 1, 12) - 1, false); }
const char *month_short(int m) { return tr_month(CLAMP(m, 1, 12) - 1, true); }
void clock_text(char *out, int n, int minute) { time_minutes(out, n, ((minute % DAY_MIN) + DAY_MIN) % DAY_MIN); }
void clock_brief(char *out, int n, int minute) {
    clock_text(out, n, minute);
    char *zeros = strstr(out, ":00");
    if (!cfg.clock24 && zeros) memmove(zeros, zeros + 3, strlen(zeros + 3) + 1);
}
void range_text(char *out, int n, int from, int to) {
    char a[24], b[24];
    clock_text(a, sizeof a, from);
    clock_text(b, sizeof b, to);
    // The half of the day is said once when it is the same
    char *half = strchr(a, ' ');
    if (!cfg.clock24 && half && from / 720 == to / 720 && to < DAY_MIN && !strcmp(half, strchr(b, ' ') ? strchr(b, ' ') : "")) *half = 0;
    snprintf(out, (size_t)n, tr("%s to %s"), a, b);
}
void day_text(char *out, int n, Day d, bool weekday) {
    int y, m, dom, now_y;
    char year[16] = "", wd[32] = "";
    day_split(d, &y, &m, &dom);
    day_split(today(), &now_y, NULL, NULL);
    if (y != now_y && abs(d - today()) > 300) snprintf(year, sizeof year, " %d", y); // "4 Jan" in December needs no year
    if (weekday) snprintf(wd, sizeof wd, "%s ", weekday_short(day_weekday(d)));
    snprintf(out, (size_t)n, "%s%d %s%s", wd, dom, month_short(m), year);
}
void day_text_long(char *out, int n, Day d) {
    int y, m, dom, now_y;
    char year[16] = "";
    day_split(d, &y, &m, &dom);
    day_split(today(), &now_y, NULL, NULL);
    if (y != now_y && abs(d - today()) > 300) snprintf(year, sizeof year, " %d", y);
    snprintf(out, (size_t)n, "%s %d %s%s", weekday_name(day_weekday(d)), dom, month_name(m), year);
}
void length_text(char *out, int n, i64 min) {
    i64 d = min / DAY_MIN, h = min % DAY_MIN / 60, m = min % 60;
    char a[24] = "", b[24] = "", c[24] = "";
    if (d) snprintf(a, sizeof a, "%lld %s", (long long)d, tr(d == 1 ? "day" : "days"));
    if (h) snprintf(b, sizeof b, "%s%lld %s", d ? " " : "", (long long)h, tr("h"));
    if (m || (!d && !h)) snprintf(c, sizeof c, "%s%lld %s", d || h ? " " : "", (long long)m, tr("min"));
    snprintf(out, (size_t)n, "%s%s%s", a, b, c);
}
void span_text(char *out, int n, Span s) {
    char a[64], b[64], from[16], to[16], range[48];
    if (s.first == s.last) day_text_long(a, sizeof a, s.first);
    else day_text(a, sizeof a, s.first, true);
    day_text(b, sizeof b, s.last, true);
    clock_text(from, sizeof from, s.from);
    clock_text(to, sizeof to, s.to);
    range_text(range, sizeof range, s.from, s.to);
    if (s.all_day && s.first == s.last) snprintf(out, (size_t)n, "%s", a);
    else if (s.all_day) snprintf(out, (size_t)n, tr("%s to %s"), a, b);
    else if (s.first == s.last && s.from == s.to) snprintf(out, (size_t)n, "%s, %s", a, from);
    else if (s.first == s.last) snprintf(out, (size_t)n, "%s, %s", a, range);
    else snprintf(out, (size_t)n, tr("%s, %s to %s, %s"), a, from, b, to);
}
