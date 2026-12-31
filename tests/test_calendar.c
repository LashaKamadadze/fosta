// uses: base/base.c app/calendar_date.c app/calendar_layout.c app/calendar_repeat.c app/calendar_words.c app/calendar_ink.c app/settings.c app/tr.c app/tr_ka.c base/loop.c pim/zone.c pim/ics_line.c pim/charset.c
// Dates, zones, layout, repeat rules and plain words of the planner.
#include "app/calendar.h"
#include <math.h>
#include <time.h>
bool addr_valid(const char *s) { const char *at = strchr(s, '@'); return at && at > s && strchr(at, '.'); }
static int bad;
#define CHECK(c, ...) do { if (!(c)) { bad++; printf("%s:%d: %s ", __FILE__, __LINE__, #c); printf(" " __VA_ARGS__); puts(""); } } while (0)
#define SAME(got, want) CHECK(!strcmp(got, want), "got \"%s\", want \"%s\"", got, want)

static void test_days(void) {
    // Against libc, every day of 400 years
    for (Day d = day_make(1800, 1, 1); d < day_make(2200, 1, 1); d++) {
        time_t t = (time_t)d * 86400;
        struct tm m;
        int y, mo, dom;
        gmtime_r(&t, &m);
        day_split(d, &y, &mo, &dom);
        char iso[8];
        strftime(iso, sizeof iso, "%V", &m);
        if (y != m.tm_year + 1900 || mo != m.tm_mon + 1 || dom != m.tm_mday || day_weekday(d) != (m.tm_wday + 6) % 7 || day_week_number(d) != atoi(iso) || day_make(y, mo, dom) != d) {
            CHECK(false, "day %d", d);
            break;
        }
    }
    CHECK(day_make(2026, 13, 1) == day_make(2027, 1, 1));
    CHECK(day_make(2026, 0, 31) == day_make(2025, 12, 31));
    CHECK(day_make(2026, -11, 1) == day_make(2025, 1, 1));
    CHECK(day_add_months(day_make(2026, 1, 31), 1) == day_make(2026, 2, 28));
    CHECK(day_add_months(day_make(2028, 1, 31), 1) == day_make(2028, 2, 29));
    CHECK(day_add_months(day_make(2026, 11, 30), 3) == day_make(2027, 2, 28));
    CHECK(day_add_months(day_make(2026, 1, 15), -1) == day_make(2025, 12, 15));
    CHECK(week_first(day_make(2026, 12, 24), true) == day_make(2026, 12, 21));
    CHECK(week_first(day_make(2026, 12, 24), false) == day_make(2026, 12, 20));
    CHECK(week_first(day_make(2026, 12, 20), false) == day_make(2026, 12, 20));
    CHECK(month_length(2028, 2) == 29 && month_length(2100, 2) == 28 && month_length(2026, 12) == 31);
}

static void test_zones(void) {
    const char *b = "Europe/Berlin", *ny = "America/New_York";
    // Berlin: 29 March 2026 has 23 hours, 25 October 25
    CHECK(day_at(day_make(2026, 3, 30), 0, b) - day_at(day_make(2026, 3, 29), 0, b) == 23 * 3600);
    CHECK(day_at(day_make(2026, 10, 26), 0, b) - day_at(day_make(2026, 10, 25), 0, b) == 25 * 3600);
    // 09:00 stays 09:00 across the change
    int m;
    for (Day d = day_make(2026, 3, 27); d < day_make(2026, 4, 1); d++) CHECK(day_of(day_at(d, 540, b), b, &m) == d && m == 540, "%d", m);
    CHECK(day_at(day_make(2026, 12, 24), 25 * 60, b) == day_at(day_make(2026, 12, 25), 60, b));
    CHECK(day_at(day_make(2026, 12, 24), -30, b) == day_at(day_make(2026, 12, 23), 23 * 60 + 30, b));
    // New year's eve in New York is already 2027 in Berlin
    i64 t = day_at(day_make(2026, 12, 31), 20 * 60, ny);
    CHECK(day_of(t, b, &m) == day_make(2027, 1, 1) && m == 120);

    Span s = span_of(day_at(day_make(2026, 12, 31), 22 * 60, b), day_at(day_make(2027, 1, 1), 120, b), false, b);
    CHECK(s.first == day_make(2026, 12, 31) && s.last == day_make(2027, 1, 1) && s.from == 1320 && s.to == 120);
    s = span_of(day_at(day_make(2026, 12, 31), 22 * 60, b), day_at(day_make(2027, 1, 1), 0, b), false, b);
    CHECK(s.first == s.last && s.to == 1440); // until midnight is still that day
    // 02:30 to 02:15 on the night with 25 hours: 45 minutes long
    i64 a = day_at(day_make(2026, 10, 25), 60, b) + 5400;
    s = span_of(a, a + 2700, false, b);
    CHECK(s.first == s.last && s.from == 150 && s.to == 195, "%d %d", s.from, s.to);
    // All day: dates, whatever the zone
    i64 x = (i64)day_make(2026, 12, 24) * 86400;
    s = span_of(x, x + 3 * 86400, true, ny);
    CHECK(s.first == day_make(2026, 12, 24) && s.last == day_make(2026, 12, 26));
    s = span_of(x, x, true, ny);
    CHECK(s.first == s.last);
    s = span_of(day_at(day_make(2026, 12, 24), 0, b), day_at(day_make(2026, 12, 25), 0, b), true, b);
    CHECK(s.first == day_make(2026, 12, 24) && s.last == s.first);
    // There and back
    i64 st, en;
    s = (Span){day_make(2026, 3, 28), day_make(2026, 3, 29), 1380, 240, false};
    span_times(s, false, b, &st, &en);
    CHECK(en - st == 4 * 3600); // 23:00 to 04:00 with an hour missing
    Span r = span_of(st, en, false, b);
    CHECK(r.first == s.first && r.last == s.last && r.from == s.from && r.to == s.to);
}

static void test_layout(void) {
    Slot a[] = {{540, 600, .tag = 0}, {570, 660, .tag = 1}, {600, 660, .tag = 2}, {700, 760, .tag = 3}};
    slots_layout(a, 4, 15);
    CHECK(a[0].col == 0 && a[1].col == 1 && a[2].col == 0 && a[0].cols == 2 && a[3].cols == 1 && a[3].col == 0 && a[3].span == 1);
    // Three at once, and one that only meets the first: it takes the room of two
    Slot b[] = {{540, 720, .tag = 0}, {540, 600, .tag = 1}, {540, 590, .tag = 2}, {620, 700, .tag = 3}};
    slots_layout(b, 4, 15);
    CHECK(b[3].tag == 3 && b[3].col == 1 && b[3].cols == 3 && b[3].span == 2, "%d %d %d", b[3].col, b[3].cols, b[3].span);
    // Touching is not overlapping; a very short one counts as min_len
    Slot c[] = {{540, 545, .tag = 0}, {550, 600, .tag = 1}};
    slots_layout(c, 2, 20);
    CHECK(c[0].cols == 2 && c[1].col == 1);
    Slot d[] = {{540, 560, .tag = 0}, {560, 600, .tag = 1}};
    slots_layout(d, 2, 20);
    CHECK(d[0].cols == 1 && d[1].cols == 1);
    slots_layout(NULL, 0, 15);
    // No two that overlap may share a place, whatever comes
    u32 seed = 7;
    for (int round = 0; round < 300; round++) {
        Slot s[40];
        int n = 1 + round % 40;
        for (int i = 0; i < n; i++) {
            seed = seed * 1103515245 + 12345;
            int from = (int)(seed >> 8) % 1200;
            seed = seed * 1103515245 + 12345;
            s[i] = (Slot){from, from + (int)(seed >> 8) % 240, .tag = i};
        }
        slots_layout(s, n, 20);
        for (int i = 0; i < n; i++) {
            CHECK(s[i].col + s[i].span <= s[i].cols);
            for (int k = 0; k < i; k++) {
                bool time = s[i].from < MAX(s[k].to, s[k].from + 20) && s[k].from < MAX(s[i].to, s[i].from + 20);
                bool place = s[i].col < s[k].col + s[k].span && s[k].col < s[i].col + s[i].span;
                CHECK(!time || (!place && s[i].cols == s[k].cols));
            }
        }
    }
    Bar r[] = {{0, 2, .tag = 0}, {1, 1, .tag = 1}, {2, 5, .tag = 2}, {3, 3, .tag = 3}};
    CHECK(bars_layout(r, 4) == 2);
    CHECK(r[0].row == 0 && r[1].row == 1 && r[2].row == 1 && r[3].row == 0);
    CHECK(snap(7, 15) == 0 && snap(8, 15) == 15 && snap(-8, 15) == -15 && snap(1439, 15) == 1440);
}

static void repeat_case(const char *rule, Day start, const char *text, bool custom) {
    Repeat r;
    char out[256];
    repeat_parse(rule, start, &r);
    repeat_text(&r, start, out, sizeof out);
    SAME(out, text);
    CHECK(r.custom == custom, "%s", rule);
    if (custom || !*rule) return;
    repeat_write(&r, start, false, NULL, out, sizeof out);
    SAME(out, rule);
}
static void test_repeat(void) {
    Day thu = day_make(2026, 12, 24); // the fourth Thursday, not the last
    repeat_case("", thu, "Does not repeat", false);
    repeat_case("FREQ=DAILY", thu, "Every day", false);
    repeat_case("FREQ=WEEKLY;BYDAY=TH", thu, "Every Thursday", false);
    repeat_case("FREQ=WEEKLY;BYDAY=MO,TH", thu, "Every Monday and Thursday", false);
    repeat_case("FREQ=WEEKLY;BYDAY=SA,SU;COUNT=3", thu, "Every Saturday and Sunday, 3 times", false);
    repeat_case("FREQ=WEEKLY;INTERVAL=2;BYDAY=TU,FR", thu, "Every other week on Tuesday and Friday", false);
    repeat_case("FREQ=WEEKLY;BYDAY=MO,TU,WE,TH,FR", thu, "Every weekday", false);
    repeat_case("FREQ=MONTHLY;INTERVAL=3", thu, "Every 3 months on day 24", false);
    repeat_case("FREQ=MONTHLY;BYDAY=4TH;COUNT=6", thu, "Every month on the fourth Thursday, 6 times", false);
    repeat_case("FREQ=MONTHLY;BYDAY=-1TH", thu + 7, "Every month on the last Thursday", false);
    repeat_case("FREQ=YEARLY", thu, "Every year on 24 December", false);
    repeat_case("FREQ=MONTHLY;BYSETPOS=-1;BYDAY=MO,TU", thu, "Every month on day 24, with exceptions", true);
    repeat_case("FREQ=DAILY\nRDATE:20270101T100000Z", thu, "Every day, with exceptions", true);
    repeat_case("FREQ=HOURLY", thu, "Repeats by its own rule", true);
    strcpy(cfg.language, "ka"); // whole sentences, with one day and with several
    repeat_case("FREQ=DAILY;INTERVAL=2", thu, "2 დღეში ერთხელ", false);
    repeat_case("FREQ=WEEKLY;BYDAY=TH", thu, "ყოველ ხუთშაბათს", false);
    repeat_case("FREQ=WEEKLY;INTERVAL=2;BYDAY=TH", thu, "კვირაგამოშვებით ხუთშაბათს", false);
    repeat_case("FREQ=WEEKLY;INTERVAL=3;BYDAY=TU,FR", thu, "ყოველ 3 კვირაში სამშაბათსა და პარასკევს", false);
    repeat_case("FREQ=WEEKLY;BYDAY=MO,WE,FR", thu, "ყოველ ორშაბათს, ოთხშაბათსა და პარასკევს", false);
    repeat_case("FREQ=WEEKLY;BYDAY=MO,TU,WE,SA", thu, "ყოველ ორშ, სამ, ოთხ და შაბ", false);
    repeat_case("FREQ=WEEKLY;INTERVAL=2;BYDAY=SU", thu, "კვირაგამოშვებით კვირას", false);
    repeat_case("FREQ=MONTHLY;INTERVAL=3", thu, "3 თვეში ერთხელ 24 რიცხვში", false);
    repeat_case("FREQ=YEARLY;INTERVAL=2", thu, "2 წელიწადში ერთხელ (24 დეკემბერი)", false);
    strcpy(cfg.language, "en");
    // The end is the end of that day where the event lives
    Repeat r;
    char out[128];
    repeat_parse("FREQ=DAILY", thu, &r);
    r.end = 1; r.until = day_make(2027, 6, 3);
    repeat_write(&r, thu, false, "America/New_York", out, sizeof out);
    SAME(out, "FREQ=DAILY;UNTIL=20270604T035959Z");
    repeat_write(&r, thu, true, NULL, out, sizeof out);
    SAME(out, "FREQ=DAILY;UNTIL=20270603");
    repeat_parse(out, thu, &r);
    CHECK(r.end == 1 && r.until == day_make(2027, 6, 3));
}

// Now is Thursday 24 December 2026, 10:07, for the program as well
static i64 now;
time_t time(time_t *out) {
    if (out) *out = now;
    return now;
}
static void say(const char *text, const char *want) {
    Said s;
    char out[1000], a[40] = "-", b[40] = "-", c[40] = "-", d[40] = "-";
    int y, m, dd;
    words_parse(text, now, NULL, &s);
    if (s.has_date) day_split(s.date, &y, &m, &dd), snprintf(a, sizeof a, "%d-%02d-%02d", y, m, dd);
    if (s.has_date && s.date_to != s.date) day_split(s.date_to, &y, &m, &dd), snprintf(b, sizeof b, "%d-%02d-%02d", y, m, dd);
    if (s.has_time) snprintf(c, sizeof c, "%d:%02d", s.from / 60, s.from % 60);
    if (s.has_time && s.has_end) snprintf(d, sizeof d, "%d:%02d", s.to / 60, s.to % 60);
    snprintf(out, sizeof out, "%s|%s|%s|%s|%s|%s|%s|%s", s.title, a, b, c, d, s.place, s.rrule, s.guests);
    if (strcmp(out, want)) { bad++; printf("\"%s\"\n   got %s\n  want %s\n", text, out, want); }
}
static void test_words(void) {
    now = day_at(day_make(2026, 12, 24), 607, NULL);
    say("Lunch with Ana tomorrow 1pm", "Lunch with Ana|2026-12-25|-|13:00|-|||");
    say("Lunch with Ana tomorrow 1pm for 2 hours at Cafe Stamba", "Lunch with Ana|2026-12-25|-|13:00|15:00|Cafe Stamba||");
    say("Dentist at 3", "Dentist|-|-|15:00|-|||");
    say("Dentist on 5 january at 9:30", "Dentist|2027-01-05|-|9:30|-|||");
    say("Call 9-10:30 friday", "Call|2026-12-25|-|9:00|10:30|||");
    say("Review 3-4pm", "Review|-|-|15:00|16:00|||");
    say("Review 11-1pm", "Review|-|-|11:00|13:00|||");
    say("Review from 3 to 4", "Review|-|-|15:00|16:00|||");
    say("Flight 23:30 to 2:15 tomorrow", "Flight|2026-12-25|-|23:30|26:15|||");
    say("Holiday 24-27 Dec", "Holiday|2026-12-24|2026-12-27|-|-|||");
    say("Skiing Jan 3 to Jan 9", "Skiing|2027-01-03|2027-01-09|-|-|||");
    say("Trip 30 Dec to 2 Jan", "Trip|2026-12-30|2027-01-02|-|-|||");
    say("Holiday 24 to 27 march 2031", "Holiday|2031-03-24|2031-03-27|-|-|||");
    say("Holiday march 24-27 2031", "Holiday|2031-03-24|2031-03-27|-|-|||");
    say("Trip 30 Dec to 2 Jan 2031", "Trip|2030-12-30|2031-01-02|-|-|||");
    say("Conference monday to wednesday", "Conference|2026-12-28|2026-12-30|-|-|||");
    say("Stand-up every weekday 9:15 for 15 min", "Stand-up|2026-12-24|-|9:15|9:30||FREQ=WEEKLY;BYDAY=MO,TU,WE,TH,FR|");
    say("Piano every mon and wed at 17:00", "Piano|2026-12-28|-|17:00|-||FREQ=WEEKLY;BYDAY=MO,WE|");
    say("Rent every month", "Rent|-|-|-|-||FREQ=MONTHLY|");
    say("Yoga every other week 6 times", "Yoga|-|-|-|-||FREQ=WEEKLY;INTERVAL=2;BYDAY=TH;COUNT=6|");
    say("Choir 4 march 2031 18:00 every week", "Choir|2031-03-04|-|18:00|-||FREQ=WEEKLY;BYDAY=TU|");
    say("Choir every tuesday from 5 march 2031", "Choir|2031-03-11|-|-|-||FREQ=WEEKLY;BYDAY=TU|");
    say("Course every monday until 3 june", "Course|2026-12-28|-|-|-||FREQ=WEEKLY;BYDAY=MO;UNTIL=20270603|");
    say("Call mum in 2 hours", "Call mum|2026-12-24|-|12:10|-|||");
    say("Pay bill in 3 days", "Pay bill|2026-12-27|-|-|-|||");
    say("Review next friday 14:30", "Review|2027-01-01|-|14:30|-|||");
    say("Thursday run", "run|2026-12-31|-|-|-|||");
    say("Dinner tonight at 8", "Dinner|2026-12-24|-|20:00|-|||");
    say("Party 31.12.2026 8pm-1am", "Party|2026-12-31|-|20:00|25:00|||");
    say("Party 2027-02-03 noon", "Party|2027-02-03|-|12:00|-|||");
    say("Meet ana@post.example and dato@post.example monday 10 am", "Meet|2026-12-28|-|10:00|-|||ana@post.example, dato@post.example");
    say("Morning run tomorrow 7am", "Morning run|2026-12-25|-|7:00|-|||");
    say("Coffee tomorrow morning", "Coffee|2026-12-25|-|9:00|-|||");
    say("Read 100 pages", "Read 100 pages|-|-|-|-|||");
    say("Buy 2 tickets", "Buy 2 tickets|-|-|-|-|||");
    say("March planning", "March planning|-|-|-|-|||");
    say("May day", "May day|-|-|-|-|||");
    say("Leap party 29 feb", "Leap party|2028-02-29|-|-|-|||");
    say("Bad 31 feb", "Bad 31 feb|-|-|-|-|||");
    say("სადილი ხვალ 14:00-ზე", "სადილი|2026-12-25|-|14:00|-|||");
    say("შეხვედრა ორშაბათს 3 საათზე", "შეხვედრა|2026-12-28|-|15:00|-|||");
    say("ექიმი 5 იანვარს", "ექიმი|2027-01-05|-|-|-|||");
    say("", "|-|-|-|-|||");
    say("  at  ", "at|-|-|-|-|||");
    Said s;
    CHECK(words_when("tomorrow 3pm", now, NULL, &s) && s.date == day_make(2026, 12, 25) && s.from == 900);
    CHECK(words_when("Thu 3 Dec 14:00", now, NULL, &s) && s.date == day_make(2026, 12, 3)); // as we write it ourselves
    CHECK(words_when("15", now, NULL, &s) && !s.has_date && s.from == 900);
    CHECK(words_when("3", now, NULL, &s) && s.from == 900);
    CHECK(words_when("24.12", now, NULL, &s) && s.has_date && !s.has_time);
    CHECK(!words_when("whenever", now, NULL, &s));
    CHECK(!words_when("", now, NULL, &s));
    // What we write, we can read
    for (int k = 0; k < 2; k++) {
        cfg.clock24 = !k;
        for (int m = 0; m < 1440; m += 5) {
            char t[64], u[32];
            day_text(t, sizeof t, day_make(2026, 11, 1) + m / 5, true);
            clock_text(u, sizeof u, m);
            strcat(t, " "); strcat(t, u);
            if (!words_when(t, now, NULL, &s) || s.from != m || s.date != day_make(2026, 11, 1) + m / 5) { CHECK(false, "%s", t); break; }
        }
    }
    strcpy(cfg.language, "ka");
    for (Day d = day_make(2027, 1, 1); d < day_make(2027, 12, 31); d++) {
        char t[96];
        day_text(t, sizeof t, d, true);
        if (!words_when(t, now, NULL, &s) || s.date != d) { CHECK(false, "%s", t); break; }
        day_text_long(t, sizeof t, d);
        if (!words_when(t, now, NULL, &s) || s.date != d) { CHECK(false, "%s", t); break; }
    }
    strcpy(cfg.language, "en");
    cfg.clock24 = true;
    // Rubbish must not hurt
    u32 seed = 3;
    static const char *const bits[] = {"at", "3", "9-", "-9", "24.12", "every", "for", "next", "the", "dec", "to", "until", "9999999999", "in", "\xff\xfe", "a@b.c", "times", "of", "@", "pm", "hour", "0", "24:00", "friday"};
    for (int i = 0; i < 20000; i++) {
        char t[600] = "";
        for (int k = 0; k < 1 + i % 70; k++) {
            seed = seed * 1103515245 + 12345;
            const char *b = bits[(seed >> 10) % COUNT(bits)];
            if (strlen(t) + strlen(b) + 2 < sizeof t) strcat(strcat(t, b), " ");
        }
        words_parse(t, now, NULL, &s);
        CHECK(!s.has_time || (s.from >= 0 && s.from <= DAY_MIN));
    }
}
// The date a field shows is read back as the same date, whenever that is
static void test_read_back(void) {
    static const int days[][3] = {{2026, 12, 24}, {2026, 12, 31}, {2027, 1, 1}, {2027, 2, 28}, {2028, 2, 29}, {2026, 6, 1}, {2026, 3, 29}, {2026, 8, 31}, {2026, 10, 25}};
    for (int i = 0; i < COUNT(days); i++) {
        Day d0 = day_make(days[i][0], days[i][1], days[i][2]);
        now = day_at(d0, 607, NULL);
        for (int k = 0; k < 2; k++)
            for (Day d = k ? d0 - 800 : d0; d <= d0 + 800; d++) { // without the day of the week only what is to come is clear
                char t[96], said[160];
                Said s;
                day_text(t, sizeof t, d, k);
                snprintf(said, sizeof said, "%s, 14:00", t);
                if (!words_when(said, now, NULL, &s) || s.date != d || s.from != 840) { CHECK(false, "%s on %d-%d-%d, off by %d", said, days[i][0], days[i][1], days[i][2], s.date - d); break; }
            }
    }
}
static float lum(Color c) {
    float v[3];
    for (int i = 0; i < 3; i++) { float x = (float)(c >> (16 - 8 * i) & 255) / 255; v[i] = x <= .04045f ? x / 12.92f : powf((x + .055f) / 1.055f, 2.4f); }
    return .2126f * v[0] + .7152f * v[1] + .0722f * v[2];
}
static void test_ink(void) {
    // Every ink, and some a server may send, on its own wash in both themes: words reach 4.5 to 1
    static const Color inks[] = {0xC8385A, 0x2C5F93, 0x23806B, 0xB9791F, 0x7B4A8E, 0x50677F, 0xA94F35, 0x5E7A32, 0xFFFF00, 0x00FF00, 0x000001, 0xFFFFFF, 0x808080, 0xFF0000, 0x0000FF};
    for (int dark = 0; dark < 2; dark++)
        for (int i = 0; i < COUNT(inks); i++)
            for (int k = 0; k <= 16; k++) {
                Color sheet = dark ? 0xFF263445 : 0xFFFFFFFF, text = dark ? 0xFFEDF1F5 : 0xFF17202C, ground = ink_wash(inks[i], sheet, dark, (float)k / 10);
                float a = lum(ink_on(inks[i], ground, text, dark)), b = lum(ground), r = (MAX(a, b) + .05f) / (MIN(a, b) + .05f);
                CHECK(r >= 4.5f, "ink %06x strength %d dark %d: %.2f", inks[i], k, dark, r);
            }
}
static void test_text(void) {
    char t[128];
    clock_text(t, sizeof t, 0); SAME(t, "00:00");
    cfg.clock24 = false;
    clock_text(t, sizeof t, 0); SAME(t, "12:00 AM");
    clock_text(t, sizeof t, 745); SAME(t, "12:25 PM");
    clock_brief(t, sizeof t, 840); SAME(t, "2 PM");
    cfg.clock24 = true;
    length_text(t, sizeof t, 90); SAME(t, "1 h 30 min");
    length_text(t, sizeof t, 2880); SAME(t, "2 days");
    length_text(t, sizeof t, 0); SAME(t, "0 min");
}
int main(void) {
    strcpy(cfg.language, "en");
    cfg.clock24 = true;
    now = 1798092420;
    test_days();
    test_zones();
    test_layout();
    test_repeat();
    test_words();
    test_read_back();
    test_text();
    test_ink();
    printf(bad ? "%d failures\n" : "calendar ok\n", bad);
    return bad != 0;
}
