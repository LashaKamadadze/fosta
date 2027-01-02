// Repeat rules between RFC 5545 and what a person can choose and read.
#include "app/calendar.h"

static const char *const day_codes[] = {"MO", "TU", "WE", "TH", "FR", "SA", "SU"};
static const char *const freq_codes[] = {"", "DAILY", "WEEKLY", "MONTHLY", "YEARLY"};

static int nth_in_month(Day d) {
    int dom;
    day_split(d, NULL, NULL, &dom);
    return (dom - 1) / 7 + 1;
}
static bool last_in_month(Day d) {
    int a, b;
    day_split(d, NULL, &a, NULL);
    day_split(d + 7, NULL, &b, NULL);
    return a != b;
}
static int day_code(const char *s) {
    for (int i = 0; i < 7; i++) if (!strncmp(s, day_codes[i], 2)) return i;
    return -1;
}

// Reads one part of a rule. False: the editor has no control for it
static bool part_parse(const char *key, const char *val, Day start, Repeat *r) {
    int y, m, dom;
    day_split(start, &y, &m, &dom);
    if (str_ieq(key, "FREQ")) {
        for (int i = 1; i <= 4; i++) if (str_ieq(val, freq_codes[i])) r->freq = i;
        return r->freq > 0;
    }
    if (str_ieq(key, "INTERVAL")) { r->every = CLAMP(atoi(val), 1, 999); return true; }
    if (str_ieq(key, "COUNT")) { r->end = 2; r->count = CLAMP(atoi(val), 1, 9999); return true; }
    if (str_ieq(key, "WKST")) return true;
    if (str_ieq(key, "UNTIL")) {
        int uy, um, ud, hh = 0, mm = 0, ss = 0;
        int got = sscanf(val, "%4d%2d%2dT%2d%2d%2d", &uy, &um, &ud, &hh, &mm, &ss);
        if (got < 3 || um < 1 || um > 12 || ud < 1 || ud > 31) return false;
        r->end = 1;
        r->until = day_make(uy, um, ud);
        // With a clock time it is a moment in UTC: take the date it falls on here
        if (got >= 6) r->until = day_of((i64)r->until * 86400 + hh * 3600 + mm * 60 + ss, NULL, NULL);
        return true;
    }
    if (str_ieq(key, "BYDAY")) {
        if (strlen(val) == 2 && r->freq == 3) return false; // every such weekday of the month
        for (const char *p = val; *p;) {
            char *end;
            long nth = strtol(p, &end, 10);
            int wd = day_code(end);
            if (wd < 0) return false;
            if (nth) {
                if (r->freq != 3 || wd != day_weekday(start) || strchr(val, ',')) return false;
                if (nth == -1 && last_in_month(start)) r->by = 2;
                else if (nth == nth_in_month(start)) r->by = 1;
                else return false;
            } else if (r->freq == 2) r->days |= 1u << wd;
            else return false;
            p = end + 2;
            if (*p == ',') p++;
            else if (*p) return false;
        }
        return true;
    }
    if (str_ieq(key, "BYMONTHDAY")) return r->freq == 3 && atoi(val) == dom && !strchr(val, ',');
    if (str_ieq(key, "BYMONTH")) return r->freq == 4 && atoi(val) == m && !strchr(val, ',');
    return false;
}
void repeat_parse(const char *rule, Day start, Repeat *r) {
    *r = (Repeat){.every = 1, .count = 10, .until = day_add_months(start, 3)};
    if (!rule || !*rule) return;
    if (str_istarts(rule, "RRULE:")) rule += 6;
    char first[512];
    size_t line = strcspn(rule, "\r\n");
    if (rule[line + strspn(rule + line, "\r\n")]) r->custom = true; // more rules or single dates follow
    snprintf(first, sizeof first, "%.*s", (int)MIN(line, sizeof first - 1), rule);
    rule = first;
    // FREQ decides how the rest is read, and may stand anywhere
    for (int pass = 0; pass < 2; pass++)
        for (const char *p = rule; *p;) {
            char key[24], val[96];
            size_t len = strcspn(p, ";"), eq = strcspn(p, "=;");
            if (eq < len && eq < sizeof key && len - eq <= sizeof val) {
                snprintf(key, sizeof key, "%.*s", (int)eq, p);
                snprintf(val, sizeof val, "%.*s", (int)(len - eq - 1), p + eq + 1);
                if (str_ieq(key, "FREQ") == (pass == 0) && !part_parse(key, val, start, r)) r->custom = true;
            } else if (len) r->custom = true;
            p += len + (p[len] == ';');
        }
    if (r->freq == 2 && !r->days) r->days = 1u << day_weekday(start);
    if (!r->freq) r->custom = true;
}
void repeat_write(const Repeat *r, Day start, bool all_day, const char *zone, char *out, int n) {
    Buf b = {0};
    int wd = day_weekday(start);
    if (r->freq) {
        buf_fmt(&b, "FREQ=%s", freq_codes[CLAMP(r->freq, 1, 4)]);
        if (r->every > 1) buf_fmt(&b, ";INTERVAL=%d", r->every);
        if (r->freq == 2 && r->days) {
            const char *sep = ";BYDAY=";
            for (int i = 0; i < 7; i++) if (r->days & 1u << i) buf_fmt(&b, "%s%s", sep, day_codes[i]), sep = ",";
        }
        if (r->freq == 3 && r->by == 1) buf_fmt(&b, ";BYDAY=%d%s", nth_in_month(start), day_codes[wd]);
        if (r->freq == 3 && r->by == 2) buf_fmt(&b, ";BYDAY=-1%s", day_codes[wd]);
        if (r->end == 2) buf_fmt(&b, ";COUNT=%d", MAX(1, r->count));
        if (r->end == 1) {
            int y, m, d;
            if (all_day) {
                day_split(r->until, &y, &m, &d);
                buf_fmt(&b, ";UNTIL=%04d%02d%02d", y, m, d);
            } else {
                // The last second of that day where the event lives, told in UTC
                i64 t = day_at(r->until + 1, 0, zone) - 1;
                Day ud = (Day)(t / 86400);
                int s = (int)(t % 86400);
                day_split(ud, &y, &m, &d);
                buf_fmt(&b, ";UNTIL=%04d%02d%02dT%02d%02d%02dZ", y, m, d, s / 3600, s / 60 % 60, s % 60);
            }
        }
    }
    snprintf(out, (size_t)n, "%s", b.p ? b.p : "");
    buf_free(&b);
}

// "Friday", or as Georgian says it after "every": პარასკევს
static void day_name(int i, bool brief, bool every, Buf *b) {
    const char *s = brief ? weekday_short(i) : weekday_name(i);
    size_t n = strlen(s), end = strlen("ი");
    if (!every || brief || !lang_is_ka()) { buf_str(b, s); return; }
    buf_fmt(b, "%.*sს", (int)(n > end && !strcmp(s + n - end, "ი") ? n - end : n), s);
}
static void days_list(u32 days, bool every, Buf *b) {
    int n = __builtin_popcount(days), k = 0;
    for (int i = 0; i < 7; i++) {
        if (!(days & 1u << i)) continue;
        if (k && k == n - 1 && every && n <= 3 && lang_is_ka()) buf_str(b, "ა"); // სამშაბათსა და პარასკევს
        if (k) buf_str(b, k == n - 1 ? tr(" and ") : ", ");
        day_name(i, n > 3, every, b);
        k++;
    }
}
static void days_text(u32 days, Buf *b) {
    if (days == 0x1f) { buf_str(b, tr("on weekdays")); return; }
    if (days == 0x60) { buf_str(b, tr("at weekends")); return; }
    if (days == 0x7f) { buf_str(b, tr("on every day")); return; }
    if (!lang_is_ka()) buf_str(b, "on "); // Georgian says it with the ending of the day
    days_list(days, true, b);
}
void repeat_text(const Repeat *r, Day start, char *out, int n) {
    static const char *const one[] = {"", "Every day", "Every week", "Every month", "Every year"};
    static const char *const many[] = {"", "Every %d days", "Every %d weeks", "Every %d months", "Every %d years"};
    static const char *const nth[] = {"", "first", "second", "third", "fourth", "fifth"};
    Buf b = {0};
    int m, d, f = CLAMP(r->freq, 0, 4);
    if (!f) { snprintf(out, (size_t)n, "%s", tr(r->custom ? "Repeats by its own rule" : "Does not repeat")); return; }
    bool plain = f == 2 && r->every == 1 && (r->days == 0x1f || r->days == 0x7f); // says it all by itself
    bool named = f == 2 && r->every == 1 && !plain && r->days; // "Every Monday and Friday"
    if (plain) buf_str(&b, tr(r->days == 0x1f ? "Every weekday" : "Every day"));
    else if (named) buf_fmt(&b, "%s ", tr("Every")), days_list(r->days, true, &b);
    else if (r->every == 1) buf_str(&b, tr(one[f]));
    else if (r->every == 2 && f == 2) buf_str(&b, tr("Every other week"));
    else buf_fmt(&b, tr(many[f]), r->every); // NOLINT: the table above holds the formats
    day_split(start, NULL, &m, &d);
    if (!plain && !named && f != 1) buf_ch(&b, ' ');
    if (f == 2 && !plain && !named && r->days) days_text(r->days, &b);
    else if (f == 3 && r->by == 0) buf_fmt(&b, tr("on day %d"), d);
    else if (f == 3 && r->by == 1) buf_fmt(&b, tr("on the %s %s"), tr(nth[nth_in_month(start)]), weekday_name(day_weekday(start)));
    else if (f == 3) buf_fmt(&b, tr("on the last %s"), weekday_name(day_weekday(start)));
    else if (f == 4) buf_fmt(&b, tr("on %d %s"), d, month_name(m));
    if (r->custom) buf_str(&b, tr(", with exceptions"));
    if (r->end == 1) {
        char t[64];
        day_text(t, sizeof t, r->until, false);
        buf_fmt(&b, tr(", until %s"), t);
    } else if (r->end == 2) buf_fmt(&b, r->count == 1 ? tr(", once") : tr(", %d times"), r->count);
    snprintf(out, (size_t)n, "%s", b.p);
    buf_free(&b);
}
