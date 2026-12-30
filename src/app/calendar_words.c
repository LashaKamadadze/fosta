// "Lunch with Ana tomorrow 1pm for 2 hours at Stamba": finds the time, the
// place and the repetition in a sentence. What is left is the title.
#include "app/calendar.h"

enum { MAX_WORDS = 64 };
typedef struct { const char *s; int n; char low[64]; bool used; } Word; // s, n: as typed; low: folded, no punctuation around it
typedef struct { Word w[MAX_WORDS]; int n; Day today; int minute; Said *out; int len; int len_days; bool tonight; Repeat rep; } Words;

// ── Vocabulary ──────────────────────────────────────────────────
typedef struct { const char *word; int value; } Entry;
static const Entry weekdays[] = {
    {"monday", 0}, {"mon", 0}, {"mondays", 0}, {"tuesday", 1}, {"tue", 1}, {"tues", 1}, {"tuesdays", 1}, {"wednesday", 2}, {"wed", 2}, {"wednesdays", 2},
    {"thursday", 3}, {"thu", 3}, {"thur", 3}, {"thurs", 3}, {"thursdays", 3}, {"friday", 4}, {"fri", 4}, {"fridays", 4}, {"saturday", 5}, {"sat", 5},
    {"saturdays", 5}, {"sunday", 6}, {"sun", 6}, {"sundays", 6}, {"ორშაბათი", 0}, {"ორშაბათს", 0}, {"სამშაბათი", 1}, {"სამშაბათს", 1}, {"ოთხშაბათი", 2},
    {"ოთხშაბათს", 2}, {"ხუთშაბათი", 3}, {"ხუთშაბათს", 3}, {"პარასკევი", 4}, {"პარასკევს", 4}, {"შაბათი", 5}, {"შაბათს", 5}, {"კვირას", 6}};
static const Entry months[] = {
    {"january", 1}, {"jan", 1}, {"february", 2}, {"feb", 2}, {"march", 3}, {"mar", 3}, {"april", 4}, {"apr", 4}, {"may", 5}, {"june", 6}, {"jun", 6},
    {"july", 7}, {"jul", 7}, {"august", 8}, {"aug", 8}, {"september", 9}, {"sep", 9}, {"sept", 9}, {"october", 10}, {"oct", 10}, {"november", 11},
    {"nov", 11}, {"december", 12}, {"dec", 12}, {"იანვარი", 1}, {"იანვარს", 1}, {"იან", 1}, {"თებერვალი", 2}, {"თებერვალს", 2}, {"თებ", 2}, {"მარტი", 3},
    {"მარტს", 3}, {"მარ", 3}, {"აპრილი", 4}, {"აპრილს", 4}, {"აპრ", 4}, {"მაისი", 5}, {"მაისს", 5}, {"მაი", 5}, {"ივნისი", 6}, {"ივნისს", 6}, {"ივნ", 6},
    {"ივლისი", 7}, {"ივლისს", 7}, {"ივლ", 7}, {"აგვისტო", 8}, {"აგვისტოს", 8}, {"აგვ", 8}, {"სექტემბერი", 9}, {"სექტემბერს", 9}, {"სექ", 9},
    {"ოქტომბერი", 10}, {"ოქტომბერს", 10}, {"ოქტ", 10}, {"ნოემბერი", 11}, {"ნოემბერს", 11}, {"ნოე", 11}, {"დეკემბერი", 12}, {"დეკემბერს", 12}, {"დეკ", 12}};
// Minutes for lengths of time; days and longer are counted in days, below zero
enum { U_DAY = -1, U_WEEK = -7, U_MONTH = -30, U_YEAR = -365 };
static const Entry units[] = {
    {"minute", 1}, {"minutes", 1}, {"min", 1}, {"mins", 1}, {"hour", 60}, {"hours", 60}, {"hr", 60}, {"hrs", 60}, {"h", 60}, {"day", U_DAY},
    {"days", U_DAY}, {"week", U_WEEK}, {"weeks", U_WEEK}, {"month", U_MONTH}, {"months", U_MONTH}, {"year", U_YEAR}, {"years", U_YEAR},
    {"წუთი", 1}, {"წუთში", 1}, {"საათი", 60}, {"საათში", 60}, {"დღე", U_DAY}, {"დღეში", U_DAY}, {"კვირა", U_WEEK}, {"კვირაში", U_WEEK}, {"თვე", U_MONTH},
    {"თვეში", U_MONTH}, {"წელი", U_YEAR}, {"წელს", U_YEAR}};
static const Entry numbers[] = {{"a", 1}, {"an", 1}, {"one", 1}, {"two", 2}, {"three", 3}, {"four", 4}, {"five", 5}, {"six", 6}, {"seven", 7},
    {"eight", 8}, {"nine", 9}, {"ten", 10}, {"twelve", 12}};
static const Entry dayparts[] = {{"morning", 9 * 60}, {"afternoon", 15 * 60}, {"evening", 19 * 60}, {"night", 21 * 60}, {"დილით", 9 * 60}, {"საღამოს", 19 * 60}};

#define LOOKUP(table, word, value) lookup(table, COUNT(table), word, value)
static bool lookup(const Entry *t, int n, const char *word, int *value) {
    for (int i = 0; i < n; i++) if (!strcmp(t[i].word, word)) { *value = t[i].value; return true; }
    return false;
}

// Months and weekdays, also as the interface writes them itself
static bool month_word(const char *s, int *m) {
    if (LOOKUP(months, s, m)) return true;
    for (*m = 1; *s && *m <= 12; ++*m) if (str_ieq(s, month_name(*m)) || str_ieq(s, month_short(*m))) return true;
    return false;
}
static bool weekday_word(const char *s, int *d) {
    if (LOOKUP(weekdays, s, d)) return true;
    for (*d = 0; *s && *d < 7; ++*d) if (str_ieq(s, weekday_name(*d)) || str_ieq(s, weekday_short(*d))) return true;
    return false;
}

// ── Words ───────────────────────────────────────────────────────
static void split(Words *w, const char *s) {
    while (*s && w->n < MAX_WORDS) {
        s += strspn(s, " \t\r\n");
        size_t n = strcspn(s, " \t\r\n");
        if (!n) break;
        Word *t = &w->w[w->n++];
        *t = (Word){.s = s, .n = (int)n};
        const char *p = s, *end = s + n;
        while (p < end && strchr("(\"'", *p)) p++;
        while (end > p && strchr(",;!?)\"'", end[-1])) end--;
        if (end > p + 1 && end[-1] == '.') end--;
        int k = 0;
        while (p < end && k < (int)sizeof t->low - 5) {
            u32 c = cp_lower(utf8_next(&p, end));
            if (c == 0x2013 || c == 0x2014) c = '-';
            k += utf8_put(t->low + k, c);
        }
        t->low[k] = 0;
        s += n;
    }
}
static const char *word(const Words *w, int i) { return i >= 0 && i < w->n && !w->w[i].used ? w->w[i].low : ""; }
static bool is(const Words *w, int i, const char *s) { return !strcmp(word(w, i), s); }
static bool is_any(const Words *w, int i, const char *list) { // "on|at|from"
    const char *s = word(w, i);
    size_t n = strlen(s);
    for (const char *p = list; n && *p; p += strcspn(p, "|"), p += *p == '|')
        if (strcspn(p, "|") == n && !memcmp(p, s, n)) return true;
    return false;
}
static void take(Words *w, int from, int n) { for (int i = from; i < from + n && i < w->n; i++) if (i >= 0) w->w[i].used = true; }

// "12", at most `max` digits; *rest points behind it
static bool digits(const char *s, int max, int *v, const char **rest) {
    int n = 0;
    *v = 0;
    while (s[n] >= '0' && s[n] <= '9' && n < max) *v = *v * 10 + s[n++] - '0';
    *rest = s + n;
    return n && !(s[n] >= '0' && s[n] <= '9');
}
static bool number(const char *s, int *v) {
    const char *rest;
    return (digits(s, 4, v, &rest) && !*rest) || LOOKUP(numbers, s, v);
}

// ── Clock times ─────────────────────────────────────────────────
// How sure we are that a word is a time
enum { NO_TIME, BARE, CLOCK, HALF_DAY }; // "3", "15:00", "3pm"
static int clock_word(const char *s, int n, bool dotted, int *minute) {
    char t[24];
    const char *p;
    int h, m = 0;
    if (n <= 0 || n >= (int)sizeof t) return NO_TIME;
    snprintf(t, sizeof t, "%.*s", n, s);
    if (!strcmp(t, "noon") || !strcmp(t, "midday")) { *minute = 720; return CLOCK; }
    if (!strcmp(t, "midnight")) { *minute = 0; return CLOCK; }
    if (!digits(t, 2, &h, &p)) return NO_TIME;
    int kind = BARE;
    if (*p == ':' || (dotted && *p == '.')) {
        const char *q = p + 1;
        if (!digits(q, 2, &m, &p) || p != q + 2 || m > 59) return NO_TIME;
        kind = CLOCK;
    }
    if (!strcmp(p, "-ზე") || !strcmp(p, "ზე")) kind = CLOCK, p = "";
    if (!strcmp(p, "am") || !strcmp(p, "a") || !strcmp(p, "a.m") || !strcmp(p, "pm") || !strcmp(p, "p") || !strcmp(p, "p.m")) {
        if (h < 1 || h > 12) return NO_TIME;
        *minute = (h % 12 + (*p == 'p' ? 12 : 0)) * 60 + m;
        return HALF_DAY;
    }
    if (*p || h > 24 || (h == 24 && m)) return NO_TIME;
    *minute = h * 60 + m;
    return kind;
}
// Bare small hours are taken for the afternoon: nobody plans lunch at 1:00
static int likely(int minute) { return minute > 0 && minute < 8 * 60 ? minute + 720 : minute; }

// A time at word i, "am" possibly apart. Returns the words used
static int clock_at(const Words *w, int i, bool sure, int *minute, int *kind) {
    const char *s = word(w, i);
    *kind = clock_word(s, (int)strlen(s), sure, minute);
    if (*kind == NO_TIME) return 0;
    if (*kind != HALF_DAY && is_any(w, i + 1, "am|pm|a.m|p.m") && *minute >= 60 && *minute < 13 * 60) {
        *minute = *minute % 720 + (word(w, i + 1)[0] == 'p' ? 720 : 0);
        *kind = HALF_DAY;
        return 2;
    }
    if (*kind == BARE && is_any(w, i + 1, "o'clock|oclock|საათზე")) { *minute = likely(*minute); *kind = CLOCK; return 2; }
    if (*kind == BARE && !sure) return 0;
    return 1;
}
static void set_time(Words *w, int from, int kind_from, int to, int kind_to) {
    Said *o = w->out;
    if (to >= 0) {
        // "3 to 4pm", "3pm to 4", "3-4": one half of the day carries over to the other
        if (kind_to == HALF_DAY && kind_from == BARE && from < 720 && to >= 720 && from + 720 <= to) from += 720;
        else if (kind_from == BARE && kind_to != HALF_DAY) from = likely(from);
        if (kind_to == BARE && to <= from && to + 720 > from && to < 720) to += 720;
        if (to <= from) to += DAY_MIN;
        o->to = to;
        o->has_end = true;
    } else if (kind_from == BARE) from = likely(from);
    o->from = from;
    o->has_time = true;
}
static bool find_time(Words *w, int i) {
    bool lead = is_any(w, i, "at|from|between|@");
    int k = i + lead, a, b, ka, kb, used;
    const char *s = word(w, k), *dash = strchr(s, '-');
    if (w->out->has_time) return false;
    // "9-10:30", "3-4pm" in one word. Two bare numbers only after "at" or "from"
    if (dash && dash > s && dash[1]) {
        ka = clock_word(s, (int)(dash - s), true, &a);
        kb = clock_word(dash + 1, (int)strlen(dash + 1), true, &b);
        bool apart = kb == BARE && is_any(w, k + 1, "am|pm");
        if (apart && b >= 60 && b < 13 * 60) b = b % 720 + (word(w, k + 1)[0] == 'p' ? 720 : 0), kb = HALF_DAY;
        if (ka && kb && (lead || ka > BARE || kb > BARE)) {
            set_time(w, a, ka, b, kb);
            take(w, i, 1 + lead + (kb == HALF_DAY && apart));
            return true;
        }
    }
    used = clock_at(w, k, lead, &a, &ka);
    // "3 to 4pm" without "from": the second one makes the first a time
    if (!used && clock_word(s, (int)strlen(s), false, &a) == BARE && is_any(w, k + 1, "to|until|till|-") && clock_at(w, k + 2, false, &b, &kb))
        used = 1, ka = BARE;
    if (!used) return false;
    if (is_any(w, k + used, "to|until|till|and|-")) {
        int more = clock_at(w, k + used + 1, true, &b, &kb);
        if (more) {
            set_time(w, a, ka, b, kb);
            take(w, i, lead + used + 1 + more);
            return true;
        }
    }
    set_time(w, a, ka, -1, 0);
    take(w, i, lead + used);
    return true;
}

// ── Dates ───────────────────────────────────────────────────────
static bool ordinal(const char *s, int *dom) { // "24", "24th"
    const char *rest;
    return digits(s, 2, dom, &rest) && *dom >= 1 && *dom <= 31 && (!*rest || !strcmp(rest, "st") || !strcmp(rest, "nd") || !strcmp(rest, "rd") || !strcmp(rest, "th"));
}
static bool real_date(int y, int m, int d) { return y >= 1900 && y <= 2200 && m >= 1 && m <= 12 && d >= 1 && d <= month_length(y, m); }
// Without a year: the next one to come, unless the weekday that was said fits another year
static bool guess_year(const Words *w, int m, int d, int weekday, Day *out) {
    int y;
    day_split(w->today, &y, NULL, NULL);
    if (weekday >= 0)
        for (int k = 0; k < 3; k++) {
            int yy = y + (k == 2 ? -1 : k);
            if (real_date(yy, m, d) && day_weekday(day_make(yy, m, d)) == weekday) { *out = day_make(yy, m, d); return true; }
        }
    for (int k = 0; k < 9; k++) // 29 February can be far away
        if (real_date(y + k, m, d) && day_make(y + k, m, d) >= w->today) { *out = day_make(y + k, m, d); return true; }
    return false;
}
// "24.12.2026", "24/12", "2026-12-24"
static bool numeric_date(const Words *w, const char *s, int weekday, Day *out) {
    int a, b, c = 0;
    const char *p;
    if (!digits(s, 4, &a, &p) || !strchr("./-", *p) || !*p) return false;
    char sep = *p;
    if (!digits(p + 1, 2, &b, &p)) return false;
    if (sep == '-' && a < 1000) return false; // 9-10 is not a date
    if (a >= 1000) {
        if (*p != sep || !digits(p + 1, 2, &c, &p) || *p || !real_date(a, b, c)) return false;
        *out = day_make(a, b, c);
        return true;
    }
    if (b > 12 && a <= 12) { int t = a; a = b; b = t; } // 12/24: the other order, clearly
    if (*p == sep && p[1]) {
        if (!digits(p + 1, 4, &c, &p) || *p) return false;
        if (c < 100) c += 2000;
        if (!real_date(c, b, a)) return false;
        *out = day_make(c, b, a);
        return true;
    }
    return (!*p || !strcmp(p, ".")) && b >= 1 && b <= 12 && a >= 1 && guess_year(w, b, a, weekday, out);
}
// A date at word i. Returns the words used, 0 for none
static int date_at(Words *w, int i, Day *out) {
    int v, m, d, y, wd = -1, k = i, used = 0;
    const char *rest;
    if (is_any(w, i, "today|დღეს")) { *out = w->today; return 1; }
    if (is(w, i, "tonight")) { *out = w->today; w->tonight = true; return 1; }
    if (is_any(w, i, "tomorrow|tmrw|ხვალ")) { *out = w->today + 1; return 1; }
    if (is(w, i, "ზეგ")) { *out = w->today + 2; return 1; }
    if (is(w, i, "yesterday")) { *out = w->today - 1; return 1; }
    if (is(w, i, "the")) k++;
    if (is(w, k, "day") && is(w, k + 1, "after") && is(w, k + 2, "tomorrow")) { *out = w->today + 2; return k - i + 3; }
    if (is_any(w, i, "next|this") && LOOKUP(units, word(w, i + 1), &v) && v < 0 && is(w, i, "next")) {
        *out = v == U_MONTH ? day_add_months(w->today, 1) : v == U_YEAR ? day_add_months(w->today, 12) : w->today - v;
        return 2;
    }
    // [next] Friday [24 December]
    bool next = is(w, i, "next"), thisone = is_any(w, i, "this|coming");
    if (weekday_word(word(w, i + (next || thisone)), &wd)) {
        used = 1 + (next || thisone);
        Day d0 = w->today + (wd - day_weekday(w->today) + 7) % 7;
        if (next) d0 = w->today - day_weekday(w->today) + 7 + wd;
        else if (d0 == w->today && !thisone) d0 += 7;
        *out = d0;
        k = i + used;
        if (is(w, k, "the")) k++;
    } else wd = -1;
    if (numeric_date(w, word(w, k), wd, out)) return k - i + 1;
    if (ordinal(word(w, k), &d)) {
        int j = k + 1 + is(w, k + 1, "of");
        if (month_word(word(w, j), &m)) {
            j++;
            if (digits(word(w, j), 4, &y, &rest) && !*rest && real_date(y, m, d)) { *out = day_make(y, m, d); return j - i + 1; }
            if (d <= 31 && guess_year(w, m, d, wd, out)) return j - i;
        } else if (word(w, k)[strlen(word(w, k)) - 1] > '9' && (is(w, i, "the") || is(w, i - 1, "on") || wd >= 0)) {
            // "the 24th"
            int ty, tm;
            day_split(w->today, &ty, &tm, NULL);
            for (int n = 0; n < 12; n++) {
                Day first = day_make(ty, tm + n, 1);
                int yy, mm;
                day_split(first, &yy, &mm, NULL);
                if (d <= month_length(yy, mm) && first + d - 1 >= w->today) { *out = first + d - 1; return k - i + 1; }
            }
        }
    }
    if (month_word(word(w, k), &m) && ordinal(word(w, k + 1), &d)) {
        if (digits(word(w, k + 2), 4, &y, &rest) && !*rest && real_date(y, m, d)) { *out = day_make(y, m, d); return k - i + 3; }
        if (guess_year(w, m, d, wd, out)) return k - i + 2;
    }
    return used;
}
// "24-27 March 2031": the year at the end, if there is one, counts for both days. Returns the words it takes
static int days_of_month(const Words *w, int i, int m, int d1, int d2, Day *a, Day *b) {
    int y;
    const char *rest;
    if (digits(word(w, i), 4, &y, &rest) && !*rest && real_date(y, m, d1) && real_date(y, m, d2)) { *a = day_make(y, m, d1); *b = day_make(y, m, d2); return 1; }
    return guess_year(w, m, d1, -1, a) && guess_year(w, m, d2, -1, b) && *b > *a ? 0 : -1;
}
static void set_date(Words *w, Day a, Day b) {
    Said *o = w->out;
    o->date = a;
    o->has_date = true;
    if (b >= a && b != INT32_MAX) o->date_to = b;
    else o->date_to = a;
}
static bool find_date(Words *w, int i) {
    Day a, b;
    int v, u, m, d1, d2, used;
    Said *o = w->out;
    if (o->has_date) return false;
    bool lead = is_any(w, i, "on|from|by");
    int k = i + lead;
    // "in 3 days", "in half an hour", "2 კვირაში"
    int in = is(w, k, "in");
    if ((in || str_ends(word(w, k + 1), "ში")) && number(word(w, k + in), &v) && LOOKUP(units, word(w, k + in + 1), &u) && v <= 1000) {
        if (u > 0 && !o->has_time) {
            i64 t = (i64)w->minute + (i64)v * u;
            t = (t + 4) / 5 * 5;
            set_date(w, w->today + (Day)(t / DAY_MIN), INT32_MAX);
            o->from = (int)(t % DAY_MIN);
            o->has_time = true;
        } else if (u > 0) return false;
        else set_date(w, u == U_MONTH ? day_add_months(w->today, v) : u == U_YEAR ? day_add_months(w->today, v * 12) : w->today - v * u, INT32_MAX);
        take(w, i, lead + in + 2);
        return true;
    }
    // "24-27 Dec", "Dec 24-27", "24 to 27 Dec"
    const char *s = word(w, k), *p;
    bool month_before = month_word(s, &m);
    if (month_before) s = word(w, k + 1);
    if (digits(s, 2, &d1, &p) && *p == '-' && digits(p + 1, 2, &d2, &p) && !*p && d2 > d1 && (month_before || month_word(word(w, k + 1), &m)) &&
        (used = days_of_month(w, k + 2, m, d1, d2, &a, &b)) >= 0) {
        set_date(w, a, b);
        o->has_end = true;
        take(w, i, lead + 2 + used);
        return true;
    }
    if (ordinal(word(w, k), &d1) && is_any(w, k + 1, "to|until|till|-") && ordinal(word(w, k + 2), &d2) && month_word(word(w, k + 3), &m) && d2 > d1 &&
        (used = days_of_month(w, k + 4, m, d1, d2, &a, &b)) >= 0) {
        set_date(w, a, b);
        o->has_end = true;
        take(w, i, lead + 4 + used);
        return true;
    }
    if (!(used = date_at(w, k, &a))) return false;
    k += used;
    if (is_any(w, k, "to|until|till|through|-")) {
        int more = date_at(w, k + 1, &b);
        while (more && b < a && weekday_word(word(w, k + 1), &v)) b += 7; // Friday to Monday
        if (more && b - a > 366 && b > w->today + 366) { // "30 Dec to 2 Jan 2031": the year was said at the end
            int bm, bd, by, am, ad;
            day_split(a, NULL, &am, &ad);
            day_split(b, &by, &bm, &bd);
            by -= am * 100 + ad > bm * 100 + bd;
            if (real_date(by, am, ad)) a = day_make(by, am, ad);
        }
        if (more && b >= a) {
            set_date(w, a, b);
            o->has_end = true;
            take(w, i, lead + used + 1 + more);
            return true;
        }
    }
    set_date(w, a, INT32_MAX);
    // "tomorrow morning", "Friday evening", "tomorrow evening 8"
    if (LOOKUP(dayparts, word(w, k), &v)) {
        if (!o->has_time) {
            int minute, kind, n = clock_at(w, k + 1 + is(w, k + 1, "at"), true, &minute, &kind);
            if (n) {
                if (kind != HALF_DAY && v >= 720 && minute < 720) minute += 720;
                o->from = minute;
                take(w, k + 1, n + is(w, k + 1, "at"));
            } else o->from = v;
            o->has_time = true;
        }
        used++;
    }
    take(w, i, lead + used);
    return true;
}

// ── Lengths, repetition ─────────────────────────────────────────
static bool find_length(Words *w, int i) {
    int v, u, k = i + is(w, i, "for"), half = 0;
    const char *rest, *s = word(w, k);
    if (w->len || w->len_days) return false;
    if (is(w, k, "half") && is_any(w, k + 1, "an|a") && is(w, k + 2, "hour")) { w->len = 30; take(w, i, k - i + 3); return true; }
    if (digits(s, 4, &v, &rest) && *rest) {
        if (*rest == '.' && rest[1] == '5') half = 1, rest += 2; // 1.5h
        if (*rest) {
            if (!LOOKUP(units, rest, &u) || u < 0) return false;
            w->len = v * u + half * u / 2;
            take(w, i, k - i + 1);
            return true;
        }
    } else if (!number(s, &v)) return false;
    if (!LOOKUP(units, word(w, k + 1), &u) || (k == i && u < 0)) return false;
    if (k == i && LOOKUP(numbers, s, &u)) return false; // "an hour of peace" is a title
    LOOKUP(units, word(w, k + 1), &u);
    int used = 2;
    if (is(w, k + 2, "and") && is(w, k + 3, "a") && is(w, k + 4, "half")) half = 1, used = 5;
    if (u > 0) w->len = v * u + half * u / 2;
    else w->len_days = v * (u == U_MONTH ? 30 : u == U_YEAR ? 365 : -u);
    take(w, i, k - i + used);
    return true;
}
static bool find_repeat(Words *w, int i) {
    static const Entry whole[] = {{"daily", 1}, {"weekly", 2}, {"monthly", 3}, {"yearly", 4}, {"annually", 4}, {"ყოველდღე", 1}, {"ყოველკვირა", 2}, {"ყოველწლიურად", 4}};
    Repeat r = {.every = 1};
    int k = i, v, u, wd;
    if (w->rep.freq) return false;
    if (LOOKUP(whole, word(w, i), &v)) { r.freq = v; k++; }
    else if (is_any(w, i, "every|each|ყოველ")) {
        k++;
        if (is(w, k, "other")) r.every = 2, k++;
        else if (number(word(w, k), &v) && v > 0 && v < 1000 && LOOKUP(units, word(w, k + 1), &u)) r.every = v, k++;
        if (is_any(w, k, "weekday|workday|weekdays")) r.freq = 2, r.days = 0x1f, k++;
        else if (is(w, k, "weekend")) r.freq = 2, r.days = 0x60, k++;
        else if (weekday_word(word(w, k), &wd)) {
            r.freq = 2;
            do {
                r.days |= 1u << wd;
                k++;
                if (is(w, k, "and") && weekday_word(word(w, k + 1), &v)) k++;
            } while (weekday_word(word(w, k), &wd));
        } else if (LOOKUP(units, word(w, k), &u) && u < 0) r.freq = u == U_DAY ? 1 : u == U_WEEK ? 2 : u == U_MONTH ? 3 : 4, k++;
        else return false;
    } else return false;
    Day until;
    int used;
    if (is_any(w, k, "until|till") && (used = date_at(w, k + 1, &until))) r.end = 1, r.until = until, k += 1 + used;
    else if (number(word(w, k + is(w, k, "for")), &v) && v > 0 && is(w, k + is(w, k, "for") + 1, "times")) r.end = 2, r.count = v, k += 2 + is(w, k, "for");
    w->rep = r; // written down when the date is known too
    take(w, i, k - i);
    return true;
}

// ── The whole sentence ──────────────────────────────────────────
static void add_word(char *out, size_t max, const char *s, int n) {
    size_t have = strlen(out);
    if (have + (size_t)n + 2 > max) return;
    snprintf(out + have, max - have, "%s%.*s", have ? " " : "", n, s);
}
static void trim_end(char *s) {
    size_t n = strlen(s);
    while (n && strchr(" ,;-", s[n - 1])) s[--n] = 0;
}
static void find_place(Words *w) {
    for (int i = 1; i < w->n; i++) {
        if (!is_any(w, i, "at|@") || i + 1 >= w->n || w->w[i + 1].used) continue;
        bool title = false;
        for (int k = 0; k < i; k++) title |= !w->w[k].used;
        if (!title) return;
        take(w, i, 1);
        for (int k = i + 1; k < w->n && !w->w[k].used && !is(w, k, "with"); k++) {
            add_word(w->out->place, sizeof w->out->place, w->w[k].s, w->w[k].n);
            w->w[k].used = true;
        }
        trim_end(w->out->place);
        return;
    }
}
static void find_guests(Words *w) {
    char *g = w->out->guests;
    for (int i = 0; i < w->n; i++) {
        const char *s = word(w, i);
        if (!strchr(s, '@') || !addr_valid(s) || strlen(g) + strlen(s) + 3 > sizeof w->out->guests) continue;
        snprintf(g + strlen(g), sizeof w->out->guests - strlen(g), "%s%s", *g ? ", " : "", s);
        if (is_any(w, i - 1, "with|and")) take(w, i - 1, 1);
        take(w, i, 1);
    }
}
static void read_all(Words *w, const char *s, i64 now, const char *zone, Said *out) {
    memset(out, 0, sizeof *out);
    memset(w, 0, sizeof *w);
    w->out = out;
    w->today = day_of(now, zone, &w->minute);
    split(w, s ? s : "");
    // Repetition first: "every Monday" holds a weekday that is not a date
    for (int i = 0; i < w->n; i++) if (!w->w[i].used) find_repeat(w, i);
    for (int i = 0; i < w->n; i++) if (!w->w[i].used) find_date(w, i);
    for (int i = 0; i < w->n; i++) if (!w->w[i].used) find_length(w, i);
    for (int i = 0; i < w->n; i++) if (!w->w[i].used) find_time(w, i);
    if (w->rep.freq) {
        // The first one falls on a day that was named
        Day start = out->has_date ? out->date : w->today;
        if (w->rep.freq == 2 && !w->rep.days) w->rep.days = 1u << day_weekday(start), out->any_day = true;
        else if (w->rep.freq == 2) {
            while (!(w->rep.days & 1u << day_weekday(start))) start++;
            if (out->has_date) out->date_to += start - out->date, out->date = start;
            else set_date(w, start, INT32_MAX);
        }
        repeat_write(&w->rep, start, !out->has_time, zone, out->rrule, sizeof out->rrule);
    }
    if (w->tonight && out->has_time && out->from < 720 && out->from > 0) out->from += 720, out->to += out->has_end && out->to < out->from ? 720 : 0;
    if (w->tonight && !out->has_time) out->from = 19 * 60, out->has_time = true;
    if (w->len && !out->has_end && out->has_time) out->to = out->from + w->len, out->has_end = true;
    if (w->len_days && !out->has_end) {
        if (!out->has_date) set_date(w, w->today, INT32_MAX);
        out->date_to = out->date + w->len_days - 1;
        out->has_end = true;
    }
}
void words_parse(const char *s, i64 now, const char *zone, Said *out) {
    Words w;
    read_all(&w, s, now, zone, out);
    find_guests(&w);
    find_place(&w);
    for (int i = 0; i < w.n; i++) if (!w.w[i].used) add_word(out->title, sizeof out->title, w.w[i].s, w.w[i].n);
    trim_end(out->title);
}
bool words_when(const char *s, i64 now, const char *zone, Said *out) {
    Words w;
    read_all(&w, s, now, zone, out);
    for (int i = 0; i < w.n; i++) if (!w.w[i].used) {
        // A lone number is an hour here: there is no title it could belong to
        int minute, kind;
        if (!out->has_time && clock_at(&w, i, true, &minute, &kind)) out->from = likely(minute), out->has_time = true, take(&w, i, 1);
        else if (!is_any(&w, i, "at|on|,")) return false;
    }
    return out->has_date || out->has_time || w.len || w.len_days;
}
