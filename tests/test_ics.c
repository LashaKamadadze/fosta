// uses: base/base.c pim/ics.c pim/ics_line.c pim/ics_rule.c pim/zone.c pim/charset.c mail/plain.c
#include "pim/ics_line.h"
#include "pim/zone.h"
#include "some_events.h"
#include "zone_names.h"
#include <time.h>

static int bad, checks;
#define CHECK(x) (checks++, (x) ? 0 : (bad++, printf("%s:%d: %s\n", __FILE__, __LINE__, #x)))
static void same(const char *got, const char *want, const char *what, int line) {
    checks++;
    if (got && want ? !strcmp(got, want) : got == want) return;
    bad++;
    printf("line %d, %s:\n  got  %s\n  want %s\n", line, what, got ? got : "(null)", want ? want : "(null)");
}
#define SAME(got, want) same(got, want, #got, __LINE__)
static void drop(CalEvent *e) {
    free(e->uid); free(e->title); free(e->place); free(e->notes); free(e->url); free(e->zone); free(e->zone_odd); free(e->rrule);
    for (int i = 0; i < e->guests.n; i++) { free(e->guests.v[i].name); free(e->guests.v[i].email); }
    vec_free(&e->guests); vec_free(&e->exdates); vec_free(&e->alarms);
    free(e);
}
static void drop_all(CalEvent **v, int n) { for (int i = 0; i < n; i++) drop(v[i]); free(v); }

// ── Zones; the moments are from Python's zoneinfo ───────────────
static void test_zones(void) {
    CHECK(zone_to_utc("UTC", 1970, 1, 1, 0, 0, 0) == 0);
    CHECK(zone_to_utc("Europe/Berlin", 2026, 7, 1, 12, 0, 0) == 1782900000);
    CHECK(zone_to_utc("Europe/Berlin", 2026, 3, 29, 2, 30, 0) == 1774747800);  // does not exist: 3:30
    CHECK(zone_to_utc("Europe/Berlin", 2026, 10, 25, 2, 30, 0) == 1792888200); // twice: the first
    CHECK(zone_to_utc("America/New_York", 2050, 7, 1, 12, 0, 0) == 2540304000); // from the rule at the end of the file
    CHECK(zone_to_utc("Europe/London", 1970, 6, 1, 12, 0, 0) == 13086000);      // an hour ahead all year
    CHECK(zone_to_utc(NULL, 2026, 12, 24, 14, 0, 0) == 1798106400);             // TZ is Tbilisi here
    CHECK(zone_to_utc("UTC", 2026, 14, 32, 0, 0, 0) == zone_to_utc("UTC", 2027, 3, 4, 0, 0, 0));
    int o[6];
    zone_from_utc("Asia/Kathmandu", 1798106400, o);
    CHECK(o[0] == 2026 && o[1] == 12 && o[2] == 24 && o[3] == 15 && o[4] == 45 && o[5] == 0);
    zone_from_utc("UTC", -1, o);
    CHECK(o[0] == 1969 && o[1] == 12 && o[2] == 31 && o[3] == 23 && o[5] == 59);
    SAME(zone_name_of("W. Europe Standard Time"), "Europe/Berlin");
    SAME(zone_name_of("(UTC-05:00) Eastern Time (US & Canada)"), "America/New_York");
    SAME(zone_name_of("/mozilla.org/20050126_1/America/Argentina/Ushuaia"), "America/Argentina/Ushuaia");
    SAME(zone_name_of("Georgian Standard Time"), "Asia/Tbilisi");
    SAME(zone_name_of(NULL), "Asia/Tbilisi");
    CHECK(!zone_name_of("../../etc/passwd") && !zone_name_of("/etc/passwd") && !zone_name_of("Mars/Olympus") && !zone_name_of("Europe"));
    CHECK(zone_to_utc("UTC+3", 2026, 1, 1, 3, 0, 0) == zone_to_utc("UTC", 2026, 1, 1, 0, 0, 0));
    CHECK(zone_to_utc("<+0330>-3:30", 2026, 1, 1, 3, 30, 0) == zone_to_utc("UTC", 2026, 1, 1, 0, 0, 0));
    CHECK(zone_to_utc("CET-1CEST,M3.5.0,M10.5.0/3", 2026, 7, 1, 12, 0, 0) == 1782900000);
    const char **list;
    int n = zone_list(&list);
    bool tbilisi = false;
    for (int i = 0; i < n; i++) { tbilisi |= str_eq(list[i], "Asia/Tbilisi"); if (i) CHECK(strcmp(list[i - 1], list[i]) < 0); }
    CHECK(n > 400 && tbilisi);
}

// ── Rules: the examples of RFC 5545 and some more, dates from python-dateutil
static const char *const rules[][3] = {
    {"19970902T090000", "FREQ=DAILY;COUNT=10", "19970902 19970903 19970904 19970905 19970906 19970907 19970908 19970909 19970910 19970911"},
    {"19970902T090000", "FREQ=DAILY;INTERVAL=10;COUNT=5", "19970902 19970912 19970922 19971002 19971012"},
    {"19970902T090000", "FREQ=WEEKLY;INTERVAL=2;WKST=SU", "19970902 19970916 19970930 19971014 19971028 19971111 19971125 19971209 19971223 19980106 19980120 19980203"},
    {"19970902T090000", "FREQ=WEEKLY;COUNT=10;WKST=SU;BYDAY=TU,TH", "19970902 19970904 19970909 19970911 19970916 19970918 19970923 19970925 19970930 19971002"},
    {"19970902T090000", "FREQ=WEEKLY;INTERVAL=2;COUNT=8;WKST=SU;BYDAY=TU,TH", "19970902 19970904 19970916 19970918 19970930 19971002 19971014 19971016"},
    {"19970902T090000", "FREQ=MONTHLY;BYMONTHDAY=2,15;COUNT=10", "19970902 19970915 19971002 19971015 19971102 19971115 19971202 19971215 19980102 19980115"},
    {"19970902T090000", "FREQ=MONTHLY;INTERVAL=2;BYDAY=TU", "19970902 19970909 19970916 19970923 19970930 19971104 19971111 19971118 19971125 19980106 19980113 19980120"},
    {"19970902T090000", "FREQ=YEARLY;INTERVAL=2;BYMONTH=9,1;BYDAY=TU", "19970902 19970909 19970916 19970923 19970930 19990105 19990112 19990119 19990126 19990907 19990914 19990921"},
    {"19970902T090000", "FREQ=MONTHLY;BYDAY=TU,WE,TH;BYSETPOS=1;COUNT=6", "19970902 19971001 19971104 19971202 19980101 19980203"},
    {"19970902T090000", "FREQ=HOURLY;INTERVAL=3;COUNT=6", "19970902T0900 19970902T1200 19970902T1500 19970902T1800 19970902T2100 19970903T0000"},
    {"19970902T090000", "FREQ=MINUTELY;INTERVAL=90;COUNT=4", "19970902T0900 19970902T1030 19970902T1200 19970902T1330"},
    {"19970902T090000", "FREQ=DAILY;BYHOUR=9,10,11;BYMINUTE=0,20,40;COUNT=12", "19970902T0900 19970902T0920 19970902T0940 19970902T1000 19970902T1020 19970902T1040 19970902T1100 19970902T1120 19970902T1140 19970903T0900 19970903T0920 19970903T0940"},
    {"19970905T090000", "FREQ=MONTHLY;COUNT=10;BYDAY=1FR", "19970905 19971003 19971107 19971205 19980102 19980206 19980306 19980403 19980501 19980605"},
    {"19970907T090000", "FREQ=MONTHLY;INTERVAL=2;COUNT=10;BYDAY=1SU,-1SU", "19970907 19970928 19971102 19971130 19980104 19980125 19980301 19980329 19980503 19980531"},
    {"19970922T090000", "FREQ=MONTHLY;COUNT=6;BYDAY=-2MO", "19970922 19971020 19971117 19971222 19980119 19980216"},
    {"19970928T090000", "FREQ=MONTHLY;BYMONTHDAY=-3", "19970928 19971029 19971128 19971229 19980129 19980226 19980329 19980428 19980529 19980628 19980729 19980829"},
    {"19970930T090000", "FREQ=MONTHLY;COUNT=10;BYMONTHDAY=1,-1", "19970930 19971001 19971031 19971101 19971130 19971201 19971231 19980101 19980131 19980201"},
    {"19970910T090000", "FREQ=MONTHLY;INTERVAL=18;COUNT=10;BYMONTHDAY=10,11,12,13,14,15", "19970910 19970911 19970912 19970913 19970914 19970915 19990310 19990311 19990312 19990313"},
    {"19970610T090000", "FREQ=YEARLY;COUNT=10;BYMONTH=6,7", "19970610 19970710 19980610 19980710 19990610 19990710 20000610 20000710 20010610 20010710"},
    {"19970101T090000", "FREQ=YEARLY;INTERVAL=3;COUNT=10;BYYEARDAY=1,100,200", "19970101 19970410 19970719 20000101 20000409 20000718 20030101 20030410 20030719 20060101"},
    {"19970519T090000", "FREQ=YEARLY;BYDAY=20MO", "19970519 19980518 19990517 20000515 20010514 20020520 20030519 20040517 20050516 20060515 20070514 20080519"},
    {"19970512T090000", "FREQ=YEARLY;BYWEEKNO=20;BYDAY=MO", "19970512 19980511 19990517 20000515 20010514 20020513 20030512 20040510 20050516 20060515 20070514 20080512"},
    {"19970313T090000", "FREQ=YEARLY;BYMONTH=3;BYDAY=TH", "19970313 19970320 19970327 19980305 19980312 19980319 19980326 19990304 19990311 19990318 19990325 20000302"},
    {"19980213T090000", "FREQ=MONTHLY;BYDAY=FR;BYMONTHDAY=13", "19980213 19980313 19981113 19990813 20001013 20010413 20010713 20020913 20021213 20030613 20040213 20040813"},
    {"19970913T090000", "FREQ=MONTHLY;BYDAY=SA;BYMONTHDAY=7,8,9,10,11,12,13", "19970913 19971011 19971108 19971213 19980110 19980207 19980307 19980411 19980509 19980613 19980711 19980808"},
    {"19961105T090000", "FREQ=YEARLY;INTERVAL=4;BYMONTH=11;BYDAY=TU;BYMONTHDAY=2,3,4,5,6,7,8", "19961105 20001107 20041102 20081104 20121106 20161108 20201103 20241105 20281107 20321102 20361104 20401106"},
    {"19970929T090000", "FREQ=MONTHLY;BYDAY=MO,TU,WE,TH,FR;BYSETPOS=-2", "19970929 19971030 19971127 19971230 19980129 19980226 19980330 19980429 19980528 19980629 19980730 19980828"},
    {"19970805T090000", "FREQ=WEEKLY;INTERVAL=2;COUNT=4;BYDAY=TU,SU;WKST=MO", "19970805 19970810 19970819 19970824"},
    {"19970805T090000", "FREQ=WEEKLY;INTERVAL=2;COUNT=4;BYDAY=TU,SU;WKST=SU", "19970805 19970817 19970819 19970831"},
    {"20070115T090000", "FREQ=MONTHLY;BYMONTHDAY=15,30;COUNT=5", "20070115 20070130 20070215 20070315 20070330"},
    {"20240229T090000", "FREQ=YEARLY", "20240229 20280229 20320229 20360229 20400229 20440229 20480229 20520229 20560229 20600229 20640229 20680229"},
    {"20240131T090000", "FREQ=MONTHLY", "20240131 20240331 20240531 20240731 20240831 20241031 20241231 20250131 20250331 20250531 20250731 20250831"},
    {"20241231T090000", "FREQ=YEARLY;BYYEARDAY=-1,366", "20241231 20251231 20261231 20271231 20281231 20291231 20301231 20311231 20321231 20331231 20341231 20351231"},
};
static void expect(const CalEvent *e, const char *want, bool hours, int line) {
    i64 t[12];
    int n = rrule_expand(e, 0, 1ll << 40, t, 12);
    Buf b = {0};
    buf_add(&b, "", 0);
    for (int i = 0; i < n; i++) {
        int o[6];
        zone_from_utc(e->all_day ? "UTC" : e->zone, t[i], o);
        buf_fmt(&b, "%s%04d%02d%02d", i ? " " : "", o[0], o[1], o[2]);
        if (hours) buf_fmt(&b, "T%02d%02d", o[3], o[4]);
    }
    same(b.p, want, e->rrule, line);
    buf_free(&b);
}
static i64 at(const char *zone, const char *s) {
    int y, m, d, h = 0, mi = 0, sec = 0;
    sscanf(s, "%4d%2d%2dT%2d%2d%2d", &y, &m, &d, &h, &mi, &sec);
    return zone_to_utc(zone, y, m, d, h, mi, sec);
}
static void test_rules(void) {
    for (int i = 0; i < COUNT(rules); i++) {
        CalEvent e = {.zone = "America/New_York", .rrule = (char *)rules[i][1], .start = at("America/New_York", rules[i][0])};
        expect(&e, rules[i][2], strstr(rules[i][2], "T") != NULL, __LINE__);
    }
    CalEvent e = {.zone = "America/New_York", .start = at("America/New_York", "19970902T090000"), .rrule = "FREQ=DAILY;UNTIL=19970905T130000Z"};
    expect(&e, "19970902 19970903 19970904 19970905", false, __LINE__);
    e.rrule = "FREQ=DAILY;UNTIL=19970904"; expect(&e, "19970902 19970903 19970904", false, __LINE__);
    e.rrule = "FREQ=WEEKLY;BYDAY=WE;COUNT=3"; expect(&e, "19970902 19970903 19970910", false, __LINE__); // a start outside its rule still happens
    e.rrule = "FREQ=DAILY;COUNT=4\nRDATE:19970901T130000Z,19970930T130000Z";
    vec_push(&e.exdates, at("America/New_York", "19970903T090000"));
    expect(&e, "19970901 19970902 19970904 19970905 19970930", false, __LINE__);
    vec_free(&e.exdates);
    e.rrule = NULL; expect(&e, "19970902", false, __LINE__);
    e.rrule = "nonsense"; expect(&e, "19970902", false, __LINE__);
    e.rrule = "FREQ=YEARLY;BYMONTH=2;BYMONTHDAY=30"; expect(&e, "19970902", false, __LINE__);              // never: must end
    e.rrule = "FREQ=SECONDLY;BYMONTH=2;BYMONTHDAY=30"; expect(&e, "19970902", false, __LINE__);
    e.rrule = "FREQ=SECONDLY;INTERVAL=1;COUNT=999999999";
    i64 t[4];
    CHECK(rrule_expand(&e, 1798106400, 1798106500, t, 4) == 0);                                            // too far away to count to
    // Over the change of the clocks: nine in the morning stays nine, half past two moves
    CalEvent z = {.zone = "Europe/Berlin", .start = at("Europe/Berlin", "20260328T023000"), .rrule = "FREQ=DAILY;COUNT=3"};
    CHECK(rrule_expand(&z, 0, 1ll << 40, t, 4) == 3 && t[0] == 1774661400 && t[1] == 1774747800 && t[2] == 1774830600);
    CalEvent a = {.all_day = true, .start = 1798070400, .rrule = "FREQ=YEARLY"}; // 24 December, whichever zone
    CHECK(rrule_expand(&a, 4000000000, 4070000000, t, 4) == 2 && t[0] % 86400 == 0);
    // A window far from the start, and few wanted
    z.rrule = "FREQ=MONTHLY;BYDAY=-1FR";
    CHECK(rrule_expand(&z, at("UTC", "20900101"), at("UTC", "20910101"), t, 4) == 4 && t[0] == at("Europe/Berlin", "20900127T023000"));
}
static const char *const texts[][2] = {
    {"FREQ=DAILY", "Every day"}, {"FREQ=DAILY;INTERVAL=3", "Every 3 days"}, {"FREQ=WEEKLY", "Every week"}, {"FREQ=WEEKLY;BYDAY=TU", "Every week on Tuesday"},
    {"FREQ=WEEKLY;INTERVAL=2;BYDAY=TH,MO", "Every 2 weeks on Monday and Thursday"}, {"FREQ=WEEKLY;BYDAY=MO,WE,FR;WKST=SU", "Every week on Monday, Wednesday and Friday"},
    {"FREQ=WEEKLY;BYDAY=MO,TU,WE,TH,FR", "Every weekday"}, {"FREQ=WEEKLY;INTERVAL=2;BYDAY=MO,TU,WE,TH,FR", "Every 2 weeks on weekdays"},
    {"FREQ=WEEKLY;BYDAY=MO,TU,WE,TH,FR,SA,SU", "Every day"}, {"FREQ=WEEKLY;COUNT=10", "Every week, 10 times"}, {"FREQ=DAILY;UNTIL=20270305T220000Z", "Every day until 5 March 2027"},
    {"FREQ=MONTHLY;BYMONTHDAY=15", "Every month on the 15th"}, {"FREQ=MONTHLY;BYMONTHDAY=1,22,-1", "Every month on the 1st, 22nd and the last day"},
    {"FREQ=MONTHLY;BYDAY=2TU", "Every month on the second Tuesday"}, {"FREQ=MONTHLY;BYDAY=-1FR", "Every month on the last Friday"}, {"FREQ=MONTHLY;BYDAY=1MO,3MO", "Every month on the first and third Monday"},
    {"FREQ=MONTHLY;BYDAY=MO,TU,WE,TH,FR;BYSETPOS=-1", "Every month on the last weekday"}, {"FREQ=MONTHLY;BYDAY=TU;BYSETPOS=2", "Every month on the second Tuesday"},
    {"FREQ=MONTHLY;BYDAY=-2SU", "Every month on the second to last Sunday"}, {"FREQ=MONTHLY;BYDAY=FR;BYMONTHDAY=13", "Every month on Friday when it is the 13th"},
    {"FREQ=YEARLY;BYMONTH=12;BYMONTHDAY=24", "Every year on 24 December"}, {"FREQ=YEARLY;BYMONTH=11;BYDAY=4TH", "Every year on the fourth Thursday of November"}, {"FREQ=YEARLY", "Every year"},
    {"FREQ=YEARLY;BYMONTH=3,6", "Every year in March and June"}, {"FREQ=HOURLY;INTERVAL=6", "Every 6 hours"}, {"FREQ=DAILY;BYHOUR=9,14;BYMINUTE=30", "Every day at 9:30 and 14:30"},
    {"FREQ=WEEKLY\nRDATE:20260101T100000Z,20260105T100000Z", "Every week, and on 2 other days"}, {"RDATE:20260101T100000Z", "Also on 1 other day"}, {"", "Does not repeat"}};
static void test_texts(void) {
    char t[200];
    for (int i = 0; i < COUNT(texts); i++) { rrule_text(texts[i][0], t, sizeof t); same(t, texts[i][1], texts[i][0], __LINE__); }
    rrule_text("FREQ=WEEKLY;BYDAY=TU", t, 8);
    SAME(t, "Every w");
}

// ── Moving a series, and rules in other words ───────────────────
static i64 berlin(int m, int d, int h, int mi) { return zone_to_utc("Europe/Berlin", 2031, m, d, h, mi, 0); }
static void test_moving(void) {
    static const struct { const char *rule; int d; const char *moved; } DAYS[] = { // Tuesday 4 March 2031, 9:00, by so many days and to 10:30
        {"FREQ=WEEKLY", 1, "FREQ=WEEKLY"}, {"FREQ=WEEKLY;BYDAY=TU", 1, "FREQ=WEEKLY;BYDAY=WE"}, {"FREQ=WEEKLY;COUNT=5;BYDAY=TU,SU", 1, "FREQ=WEEKLY;COUNT=5;BYDAY=MO,WE"},
        {"FREQ=WEEKLY;INTERVAL=2;BYDAY=TU,SU", 1, "FREQ=WEEKLY;INTERVAL=2;BYDAY=MO,WE;WKST=TU"}, {"FREQ=WEEKLY;INTERVAL=2;BYDAY=TU;WKST=SU", -1, "FREQ=WEEKLY;INTERVAL=2;BYDAY=MO;WKST=SA"},
        {"FREQ=DAILY;BYDAY=MO,TU,WE,TH,FR", 7, "FREQ=DAILY;BYDAY=MO,TU,WE,TH,FR"}, {"FREQ=MONTHLY;BYDAY=1TU", 7, "FREQ=MONTHLY;BYDAY=2TU"}, {"FREQ=MONTHLY;BYDAY=-1TU", 2, "FREQ=MONTHLY;BYDAY=-1TH"},
        {"FREQ=MONTHLY;BYMONTHDAY=4", 3, "FREQ=MONTHLY;BYMONTHDAY=7"}, {"FREQ=MONTHLY;BYDAY=FR;BYMONTHDAY=13", 3, "FREQ=MONTHLY;BYDAY=FR;BYMONTHDAY=13"}, {"FREQ=YEARLY;BYMONTHDAY=4;BYMONTH=3", 28, "FREQ=YEARLY;BYMONTHDAY=1;BYMONTH=4"},
        {"FREQ=DAILY;UNTIL=20310311T080000Z", 1, "FREQ=DAILY;UNTIL=20310312T093000Z"}, {"FREQ=DAILY;UNTIL=20310311", 0, "FREQ=DAILY;UNTIL=20310311T235959Z"}, // the whole of that day: till 0:59:59 in Berlin, and a half more
        {"FREQ=DAILY;COUNT=2\nRDATE:20310310T080000Z,20310404T070000Z", 0, "FREQ=DAILY;COUNT=2\nRDATE:20310310T093000Z,20310404T083000Z"}};
    CalEvent a = {.zone = "Europe/Berlin", .start = berlin(3, 4, 9, 0)}, day = {.all_day = true, .start = berlin(3, 4, 1, 0)}, b = a;
    for (int i = 0; i < COUNT(DAYS); i++) {
        a.rrule = (char *)DAYS[i].rule;
        char *is = rrule_moved(&a, a.start, &a, berlin(3, 4 + DAYS[i].d, 10, 30));
        if (!strcmp(DAYS[i].rule, "FREQ=DAILY;UNTIL=20310311")) SAME(is, "FREQ=DAILY;UNTIL=20310312T002959Z"); else same(is, DAYS[i].moved, DAYS[i].rule, __LINE__);
        free(is);
    }
    // Whether the others go along with one that is moved (858)
    static const struct { const char *rule; int from, to; bool follows; } GOES[] = { // March 2031
        {"FREQ=MONTHLY;BYDAY=MO,TU,WE,TH,FR;BYSETPOS=-1", 31, 28, false}, {"FREQ=MONTHLY;BYDAY=MO,TU,WE,TH,FR;BYSETPOS=-1;COUNT=6", 31, 28, false}, {"FREQ=MONTHLY;BYDAY=MO,TU,WE,TH,FR;BYSETPOS=-1", 31, 31, true}, {"FREQ=MONTHLY;BYDAY=MO,TU,WE,TH,FR;BYSETPOS=1", 3, 4, false},
        {"FREQ=MONTHLY;BYDAY=FR;BYMONTHDAY=13,14,15,16,17,18,19,20", 14, 17, false}, {"FREQ=YEARLY;BYYEARDAY=63", 4, 5, false}, {"FREQ=MONTHLY;BYDAY=FR;BYSETPOS=-1", 28, 27, true}, {"FREQ=MONTHLY;BYDAY=2TU", 11, 12, true}, {"FREQ=MONTHLY;BYMONTHDAY=-1", 31, 30, true},
        {"FREQ=WEEKLY;BYDAY=TU", 4, 5, true}, {"FREQ=WEEKLY;BYDAY=TU", 4, 11, true}, {"FREQ=DAILY", 4, 5, true}, {"FREQ=DAILY;BYDAY=MO,TU,WE,TH,FR", 4, 5, true}, {"FREQ=DAILY;BYDAY=MO,TU,WE,TH,FR", 4, 11, true}, {"FREQ=MONTHLY", 4, 20, true}, {"FREQ=YEARLY", 4, 20, true},
        {"FREQ=MONTHLY;BYDAY=MO,TU,WE,TH,FR;BYSETPOS=-1;COUNT=1", 31, 28, true}, {NULL, 4, 5, true}};
    for (int i = 0; i < COUNT(GOES); i++) {
        CalEvent e = {.zone = "Europe/Berlin", .start = berlin(3, GOES[i].from, 9, 0), .rrule = (char *)GOES[i].rule}, all = {.all_day = true, .start = civil_days(2031, 3, GOES[i].from) * 86400, .rrule = (char *)GOES[i].rule};
        checks++;
        if (rrule_follows(&e, e.start, &e, berlin(3, GOES[i].to, 10, 30)) != GOES[i].follows) { bad++; printf("%s from %d to %d\n", GOES[i].rule, GOES[i].from, GOES[i].to); }
        CHECK(rrule_follows(&all, all.start, &all, civil_days(2031, 3, GOES[i].to) * 86400) == GOES[i].follows);
    }
    // Days and the clock, not seconds: over the night of 30 March, into another zone, to a date and back
    CHECK(event_shifted(&a, berlin(3, 28, 9, 0), &a, berlin(3, 31, 9, 0), berlin(4, 4, 9, 0)) == berlin(4, 7, 9, 0));
    CHECK(event_shifted(&a, berlin(3, 25, 2, 30), &a, berlin(3, 25, 4, 0), berlin(3, 30, 2, 30)) == berlin(3, 30, 4, 0)); // that night 2:30 was 3:30
    CHECK(event_shifted(&a, berlin(4, 1, 9, 0), &a, berlin(4, 1, 9, 0), berlin(3, 30, 3, 30)) == berlin(3, 30, 3, 30));
    b.zone = "America/New_York";
    CHECK(event_shifted(&a, berlin(4, 8, 9, 0), &b, zone_to_utc("America/New_York", 2031, 4, 8, 9, 0, 0), berlin(3, 25, 9, 0)) == zone_to_utc("America/New_York", 2031, 3, 25, 9, 0, 0));
    CHECK(event_shifted(&a, berlin(3, 18, 9, 0), &day, day.start + 14 * 86400, berlin(4, 1, 0, 30)) == day.start + 28 * 86400);
    CHECK(event_shifted(&day, day.start + 14 * 86400, &a, berlin(3, 18, 10, 0), day.start + 28 * 86400) == berlin(4, 1, 10, 0));
    a.rrule = "FREQ=DAILY;UNTIL=20310329T080000Z";
    char *is = rrule_moved(&a, a.start, &day, day.start); SAME(is, "FREQ=DAILY;UNTIL=20310329"); free(is);
    a.rrule = "FREQ=DAILY;UNTIL=20310329T075959Z"; is = rrule_moved(&a, a.start, &day, day.start); SAME(is, "FREQ=DAILY;UNTIL=20310328"); free(is); // a second before that one began
    // The same rule, as one's own form, the server and others write it; and what only looks like it
    static const struct { const char *a, *b; bool same; } WORDS[] = {
        {"FREQ=WEEKLY;BYDAY=TU;COUNT=10", "FREQ=WEEKLY;COUNT=10;BYDAY=TU", true}, {"FREQ=WEEKLY", "RRULE:FREQ=WEEKLY;INTERVAL=1;BYDAY=TU;WKST=SU", true}, {"FREQ=MONTHLY", "FREQ=MONTHLY;BYMONTHDAY=4", true},
        {"FREQ=YEARLY", "FREQ=YEARLY;BYMONTH=3;BYMONTHDAY=4", true}, {"FREQ=DAILY;UNTIL=20310311", "UNTIL=20310311T225959Z;FREQ=DAILY", true}, {"FREQ=MONTHLY;BYDAY=1TU,-1FR", "FREQ=MONTHLY;BYDAY=-1FR,1TU", true},
        {"FREQ=WEEKLY;INTERVAL=2;BYDAY=TU,SU", "FREQ=WEEKLY;INTERVAL=2;BYDAY=TU,SU;WKST=SU", false}, {"FREQ=WEEKLY;COUNT=10", "FREQ=WEEKLY;COUNT=9", false}, {"FREQ=WEEKLY;BYDAY=TU", "FREQ=WEEKLY;BYDAY=TU,TH", false},
        {"FREQ=WEEKLY", "FREQ=WEEKLY\nRDATE:20310310T080000Z", false}, {"FREQ=DAILY", "", false}, {"FREQ=DAILY;UNTIL=20310311", "FREQ=DAILY;UNTIL=20310312", false}, {NULL, "", true}};
    for (int i = 0; i < COUNT(WORDS); i++) {
        a.rrule = (char *)WORDS[i].a; b = a; b.rrule = (char *)WORDS[i].b;
        if (CHECK(rrule_same(&a, &b) == WORDS[i].same && rrule_same(&b, &a) == WORDS[i].same)) printf("    %s and %s\n", WORDS[i].a, WORDS[i].b);
    }
}

// ── Files as other programs write them ──────────────────────────
static const char outlook[] =
    "BEGIN:VCALENDAR\r\nMETHOD:REQUEST\r\nPRODID:Microsoft Exchange Server 2010\r\nVERSION:2.0\r\nBEGIN:VTIMEZONE\r\nTZID:Customized Time Zone\r\n"
    "BEGIN:STANDARD\r\nDTSTART:16010101T030000\r\nTZOFFSETFROM:+0200\r\nTZOFFSETTO:+0100\r\nRRULE:FREQ=YEARLY;INTERVAL=1;BYDAY=-1SU;BYMONTH=10\r\nEND:STANDARD\r\n"
    "BEGIN:DAYLIGHT\r\nDTSTART:16010101T020000\r\nTZOFFSETFROM:+0100\r\nTZOFFSETTO:+0200\r\nRRULE:FREQ=YEARLY;INTERVAL=1;BYDAY=-1SU;BYMONTH=3\r\nEND:DAYLIGHT\r\nEND:VTIMEZONE\r\n"
    "BEGIN:VEVENT\r\nORGANIZER;CN=\"Beridze, Nino\":MAILTO:nino@x.ge\r\nATTENDEE;ROLE=REQ-PARTICIPANT;PARTSTAT=NEEDS-ACTION;RSVP=TRUE;CN=me@x.ge:MAILTO:me@x.ge\r\n"
    "ATTENDEE;ROLE=OPT-PARTICIPANT;PARTSTAT=ACCEPTED;CN='Giorgi':MAILTO:g@x.ge\r\nDESCRIPTION;LANGUAGE=en-US:Line one\\nline two\\, with a comma\\; and \\\\ more te\r\n xt that is folded\r\n"
    "RRULE:FREQ=WEEKLY;UNTIL=20270301T080000Z;INTERVAL=1;BYDAY=TU;WKST=MO\r\nEXDATE;TZID=Customized Time Zone:20260113T090000,20260120T090000\r\nUID:040000008200E00074C5B7101A82E008\r\n"
    "SUMMARY;LANGUAGE=en-US:Planning ქართულად\r\nDTSTART;TZID=Customized Time Zone:20260106T090000\r\nDTEND;TZID=Customized Time Zone:20260106T100000\r\n"
    "DTSTAMP:20260101T000000Z\r\nSEQUENCE:3\r\nSTATUS:CONFIRMED\r\nTRANSP:OPAQUE\r\nX-MICROSOFT-CDO-BUSYSTATUS:TENTATIVE\r\nLOCATION;LANGUAGE=en-US:Room 1\r\n"
    "BEGIN:VALARM\r\nDESCRIPTION:REMINDER\r\nTRIGGER;RELATED=START:-PT15M\r\nACTION:DISPLAY\r\nEND:VALARM\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n";
static void test_parse(void) {
    CalEvent **v;
    char method[16];
    int n = ics_parse(outlook, strlen(outlook), &v, method);
    CHECK(n == 1); SAME(method, "REQUEST");
    CalEvent *e = v[0];
    SAME(e->title, "Planning ქართულად"); SAME(e->notes, "Line one\nline two, with a comma; and \\ more text that is folded"); SAME(e->place, "Room 1");
    SAME(e->zone, "Europe/Berlin"); // found by its rules
    CHECK(e->start == 1767686400 && e->end == 1767690000); CHECK(e->busy && !e->all_day && !e->cancelled);
    CHECK(e->exdates.n == 2 && e->exdates.v[0] == e->start + 7 * 86400); CHECK(e->alarms.n == 1 && e->alarms.v[0] == 15);
    CHECK(e->guests.n == 3 && e->guests.v[0].organizer && e->guests.v[2].optional && e->guests.v[2].status == 1);
    SAME(e->guests.v[0].name, "Beridze, Nino"); SAME(e->guests.v[0].email, "nino@x.ge"); SAME(e->guests.v[1].name, ""); SAME(e->guests.v[2].name, "Giorgi");
    SAME(e->rrule, "FREQ=WEEKLY;UNTIL=20270301T080000Z;INTERVAL=1;BYDAY=TU;WKST=MO");
    // And back, twice
    Buf b = {0};
    ics_write((const CalEvent *const *)v, n, "REQUEST", &b);
    for (const char *s = b.p; *s;) { size_t k = strcspn(s, "\r"); CHECK(k <= 75 && s[k + 1] == '\n'); s += k + 2; }
    CHECK(strstr(b.p, "BEGIN:VTIMEZONE\r\nTZID:Europe/Berlin\r\n") && strstr(b.p, "RRULE:FREQ=YEARLY;BYMONTH=3;BYDAY=-1SU\r\n") && strstr(b.p, "DTSTART;TZID=Europe/Berlin:20260106T090000\r\n"));
    CHECK(strstr(b.p, "ORGANIZER;CN=\"Beridze, Nino\":mailto:nino@x.ge\r\n") != NULL); CHECK(!strstr(b.p, "VALARM"));
    CalEvent **w;
    CHECK(ics_parse(b.p, b.n, &w, method) == 1); SAME(method, "REQUEST");
    CHECK(e->stamp == time_parse_iso("2026-01-01T00:00:00Z"));
    CHECK(w[0]->sequence == 3 && w[0]->start == e->start && w[0]->end == e->end && w[0]->exdates.n == 2 && w[0]->exdates.v[1] == e->exdates.v[1] && w[0]->guests.n == 3);
    SAME(w[0]->notes, e->notes); SAME(w[0]->rrule, e->rrule); SAME(w[0]->uid, e->uid); SAME(w[0]->zone, e->zone);
    drop_all(v, 1); drop_all(w, 1);
    buf_free(&b);

    static const char mixed[] =
        "BEGIN:VCALENDAR\nBEGIN:VEVENT\nUID:a\nDTSTART;VALUE=DATE:20261224\nDTEND;VALUE=DATE:20261226\nSUMMARY:Holiday\nTRANSP:TRANSPARENT\nRRULE:FREQ=YEARLY\nEXDATE;VALUE=DATE:20271224\nEND:VEVENT\n"
        "BEGIN:VEVENT\nUID:b\nDTSTART:20261224T100000Z\nDURATION:PT1H30M\nSUMMARY:A\nSTATUS:CANCELLED\nRECURRENCE-ID:20261217T100000Z\nBEGIN:VALARM\nTRIGGER:-P1DT2H\nEND:VALARM\n"
        "BEGIN:VALARM\nTRIGGER;RELATED=END:PT0S\nEND:VALARM\nBEGIN:VALARM\nTRIGGER;VALUE=DATE-TIME:20261224T093000Z\nEND:VALARM\nEND:VEVENT\n"
        "BEGIN:VEVENT\nUID:c\nDTSTART:20261224T100000\nSUMMARY:Floating\nDESCRIPTION:not escaped\nthe second line, https://x.ge/a\nhttps://x.ge/b\nRDATE:20261225T100000,20261226T110000\nEXDATE;VALUE=DATE:20261225\nEND:VEVENT\n"
        "BEGIN:VEVENT\nUID:d\nSUMMARY:no start\nEND:VEVENT\nBEGIN:VTODO\nDTSTART:20261224T100000Z\nEND:VTODO\n"
        "BEGIN:VEVENT\nUID:e\nDTSTART;TZID=Nowhere/Known:20261224T100000\nDTSTART;TZID=Eastern Standard Time:20261224T100000\nSUMMARY:cut off";
    n = ics_parse(mixed, strlen(mixed), &v, method);
    CHECK(n == 4); SAME(method, "");
    CHECK(v[0]->all_day && v[0]->start == 1798070400 && v[0]->end == v[0]->start + 2 * 86400 && !v[0]->busy && v[0]->exdates.v[0] == 1829606400);
    CHECK(v[1]->start == 1798106400 && v[1]->end == v[1]->start + 5400 && v[1]->cancelled && v[1]->recurrence == v[1]->start - 7 * 86400); SAME(v[1]->zone, "UTC");
    CHECK(v[1]->alarms.n == 3 && v[1]->alarms.v[0] == 26 * 60 && v[1]->alarms.v[1] == -90 && v[1]->alarms.v[2] == 30);
    SAME(v[2]->zone, NULL); CHECK(v[2]->start == 1798092000); SAME(v[2]->notes, "not escaped\nthe second line, https://x.ge/a\nhttps://x.ge/b");
    i64 t[8];
    CHECK(rrule_expand(v[2], 0, 1ll << 40, t, 8) == 2 && t[1] == v[2]->start + 2 * 86400 + 3600);
    SAME(v[3]->zone, "America/New_York"); CHECK(v[3]->start == 1798124400); SAME(v[3]->title, "cut off");
    ics_write((const CalEvent *const *)v, n, NULL, &b);
    CHECK(strstr(b.p, "DTSTART;VALUE=DATE:20261224\r\nDTEND;VALUE=DATE:20261226\r\n") && strstr(b.p, "EXDATE;VALUE=DATE:20271224\r\n"));
    CHECK(strstr(b.p, "DTSTART:20261224T100000Z\r\n") && strstr(b.p, "RECURRENCE-ID:20261217T100000Z\r\n") && strstr(b.p, "TRIGGER:-PT1560M\r\n") && strstr(b.p, "TRIGGER:PT90M\r\n"));
    CHECK(strstr(b.p, "DTSTART;TZID=Asia/Tbilisi:20261224T100000\r\n") && strstr(b.p, "RDATE;TZID=Asia/Tbilisi:20261226T110000\r\n"));
    CHECK(ics_parse(b.p, b.n, &w, method) == 4);
    for (int i = 0; i < 4; i++) { CHECK(w[i]->start == v[i]->start && w[i]->end == v[i]->end && w[i]->alarms.n == v[i]->alarms.n && w[i]->exdates.n == v[i]->exdates.n); SAME(w[i]->rrule, v[i]->rrule); SAME(w[i]->notes, v[i]->notes); }
    drop_all(v, 4); drop_all(w, 4);
    b.n = 0;
    // Hostile text stays inside its own line; an UNTIL of the wrong kind is put right
    CalEvent x = {.title = "a\r\nATTENDEE:mailto:x", .uid = "u\nX:1", .start = 1798106400, .end = 1798110000, .zone = "Europe/Paris", .rrule = "FREQ=DAILY;UNTIL=20261230", .place = "p\r\nX:2", .url = "https://x.example/\r\nX:3"};
    vec_push(&x.guests, ((Guest){.name = "Eve\r\nX:4\nX:5", .email = "eve@x.example\r\nX:6", .organizer = true}));
    vec_push(&x.guests, ((Guest){.name = "\"\nX:7", .email = "b@x.example"}));
    const CalEvent *px = &x;
    ics_write(&px, 1, "PUB\r\nLISH", &b);
    CHECK(!strstr(b.p, "\nATTENDEE:") && !strstr(b.p, "\nX:") && strstr(b.p, "METHOD:PUBLISH\r\n") && strstr(b.p, "UNTIL=20261230T225959Z\r\n"));
    vec_free(&x.guests);
    buf_free(&b);
}

// ── Zones by other names ────────────────────────────────────────
static CalEvent **read_ics(const char *text, int want) {
    CalEvent **v;
    char method[16];
    int n = ics_parse(text, strlen(text), &v, method);
    CHECK(n == want);
    if (n == want) return v;
    printf("  %d events in\n%s\n", n, text);
    exit(1);
}
static bool a_real_zone(const char *name) { return name && zone_name_sure(name) && !strpbrk(name, "() ") && str_eq(zone_name_sure(name), name); }
static void one_name(const char *name, const char *is, bool with_rules) { // monthly, and once in the summer; the rules of that zone beside it under another name
    const Zone *z = zone_find(is);
    const i64 start = zone_to_utc(is, 2027, 1, 13, 9, 30, 0);
    Buf b = {0};
    buf_str(&b, "BEGIN:VCALENDAR\r\n");
    if (with_rules) zone_vtimezone(z, name, start, &b);
    for (int i = 0; i < 2; i++) {
        buf_fmt(&b, "BEGIN:VEVENT\r\nUID:%d\r\n", i);
        for (int k = 0; k < 2; k++) { Buf l = {0}; buf_fmt(&l, "DT%s;TZID=", k ? "END" : "START"); ics_line_param_value(name, &l); buf_fmt(&l, ":2027%s13T1%d3000", i ? "07" : "01", k); ics_line_write(l.p, l.n, &b); buf_free(&l); }
        buf_fmt(&b, "%sEND:VEVENT\r\n", i ? "" : "RRULE:FREQ=MONTHLY;COUNT=12\r\n");
    }
    CalEvent **v = read_ics(b.p, 2);
    i64 t[12];
    if (!a_real_zone(v[0]->zone) || !a_real_zone(v[1]->zone)) CHECK(!"the name of a real zone"), printf("  \"%s\" became %s\n", name, v[0]->zone ? v[0]->zone : "nothing");
    if (with_rules) {
        bool ok = rrule_expand(v[0], 0, 1ll << 40, t, 12) == 12 && v[1]->start == zone_to_utc(is, 2027, 7, 13, 10, 30, 0) && v[1]->end == v[1]->start + 3600;
        for (int i = 0; i < 12; i++) ok &= t[i] == zone_to_utc(is, 2027, i + 1, 13, 10, 30, 0);
        if (!ok) CHECK(!"its hours"), printf("  \"%s\" is not %s but %s\n", name, is, v[0]->zone ? v[0]->zone : "nothing");
    }
    checks += 2;
    drop_all(v, 2);
    buf_free(&b);
}
static void test_names(void) {
    // Names of before, which some systems leave out, and new ones, which old systems do not know yet: one of the two is enough
    static const char *const pairs[][2] = {{"US/Eastern", "America/New_York"}, {"Asia/Calcutta", "Asia/Kolkata"}, {"America/Indianapolis", "America/Indiana/Indianapolis"}, {"Europe/Kiev", "Europe/Kyiv"}, {"Asia/Saigon", "Asia/Ho_Chi_Minh"}};
    for (int i = 0; i < COUNT(pairs); i++) for (int m = 1; m <= 12; m++) CHECK(zone_name_sure(pairs[i][0]) && zone_name_sure(pairs[i][1]) && zone_to_utc(pairs[i][0], 2027, m, 15, 12, 0, 0) == zone_to_utc(pairs[i][1], 2027, m, 15, 12, 0, 0));
    for (int i = 0; i < COUNT(zone_names); i++) {
        const char *is = zone_names[i][3];
        for (int m = 1; m <= 12; m++) CHECK(zone_name_sure(zone_names[i][0]) && zone_to_utc(zone_name_sure(zone_names[i][0]), 2027, m, 15, 12, 0, 0) == zone_to_utc(is, 2027, m, 15, 12, 0, 0)); // known by its key alone
        for (int k = 0; k < 3; k++) {
            const char *name = zone_names[i][k];
            if (!*name) continue;
            for (int r = 0; r < 2; r++) one_name(name, is, r);
            char old[200] = ""; // "(GMT+01.00) Paris/Madrid/Brussels/Copenhagen"
            if (!k || name[4] == ')') continue;
            snprintf(old, sizeof old, "(GMT%.3s.%s", name + 4, name + 8);
            for (char *c; (c = strstr(old, ", "));) *c = '/', memmove(c + 1, c + 2, strlen(c + 1));
            for (int r = 0; r < 2; r++) one_name(old, is, r);
        }
    }
    one_name("Custom, as in the head office", "America/New_York", true);
    // Without its rules, a city that is named knows them
    SAME(zone_name_of("(GMT+01.00) Paris/Madrid/Brussels/Copenhagen"), "Europe/Brussels");
    CHECK(zone_to_utc(zone_name_of("(UTC+01:00) Amsterdam, Berlin, Bern, Rom, Stockholm, Wien"), 2027, 7, 1, 12, 0, 0) == zone_to_utc("Europe/Berlin", 2027, 7, 1, 12, 0, 0));
    SAME(zone_name_of("UTC+3"), "Etc/GMT-3"); SAME(zone_name_of("(UTC+01:00) Nowhere"), "Etc/GMT-1"); SAME(zone_name_of("GMT-05:30"), "UTC");
    CHECK(!zone_name_sure("UTC+3") && !zone_name_sure("(UTC+01:00) Nowhere") && !zone_name_sure("Nowhere"));
    // The rules of that time: the clocks of America changed in April and October until 2006. And those of no zone at all: this hour is right
    #define OLD(day) "BEGIN:VCALENDAR\r\nBEGIN:VTIMEZONE\r\nTZID:(GMT-05.00) Eastern\r\nBEGIN:STANDARD\r\nDTSTART:19671029T020000\r\nRRULE:FREQ=YEARLY;BYDAY=-1SU;BYMONTH=10;UNTIL=20061029T060000Z\r\nTZOFFSETFROM:-0400\r\nTZOFFSETTO:-0500\r\nEND:STANDARD\r\n" \
        "BEGIN:DAYLIGHT\r\nDTSTART:19870405T020000\r\nRRULE:FREQ=YEARLY;BYDAY=1SU;BYMONTH=4;UNTIL=20060402T070000Z\r\nTZOFFSETFROM:-0500\r\nTZOFFSETTO:-0400\r\nEND:DAYLIGHT\r\n" \
        "BEGIN:DAYLIGHT\r\nDTSTART:20070311T020000\r\nRRULE:FREQ=YEARLY;BYDAY=2SU;BYMONTH=3\r\nTZOFFSETFROM:-0500\r\nTZOFFSETTO:-0400\r\nEND:DAYLIGHT\r\n" \
        "BEGIN:STANDARD\r\nDTSTART:20071104T020000\r\nRRULE:FREQ=YEARLY;BYDAY=1SU;BYMONTH=11\r\nTZOFFSETFROM:-0400\r\nTZOFFSETTO:-0500\r\nEND:STANDARD\r\nEND:VTIMEZONE\r\n" \
        "BEGIN:VEVENT\r\nUID:o\r\nDTSTART;TZID=(GMT-05.00) Eastern:" day "\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n"
    static const struct { const char *text, *at; } old[] = {{OLD("20060320T090000"), "2006-03-20T14:00:00Z"}, {OLD("20061030T090000"), "2006-10-30T14:00:00Z"}, {OLD("20070320T090000"), "2007-03-20T13:00:00Z"}, {OLD("20301101T090000"), "2030-11-01T13:00:00Z"}};
    for (int i = 0; i < COUNT(old); i++) {
        CalEvent **v = read_ics(old[i].text, 1);
        CHECK(v[0]->start == time_parse_iso(old[i].at) && a_real_zone(v[0]->zone));
        drop_all(v, 1);
    }
    #define ODD(from, to) "BEGIN:VCALENDAR\r\nBEGIN:VTIMEZONE\r\nTZID:Ship\r\nBEGIN:STANDARD\r\nDTSTART:19700101T000000\r\nTZOFFSETFROM:" from "\r\nTZOFFSETTO:" to "\r\nEND:STANDARD\r\nEND:VTIMEZONE\r\n" \
        "BEGIN:VEVENT\r\nUID:o\r\nDTSTART;TZID=Ship:20270713T090000\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n"
    CalEvent **v = read_ics(ODD("+0200", "+0200"), 1);
    CHECK(v[0]->start == time_parse_iso("2027-07-13T07:00:00Z") && a_real_zone(v[0]->zone));
    drop_all(v, 1);
    v = read_ics(ODD("+0217", "+0217"), 1);
    CHECK(v[0]->start == time_parse_iso("2027-07-13T06:43:00Z") && str_eq(v[0]->zone, "UTC"));
    drop_all(v, 1);
}

static void test_twice(void) { // half past two comes twice on that night, and the event ends at the second one
    CalEvent e = {.uid = "t", .zone = "Europe/Berlin", .start = time_parse_iso("2032-10-30T20:00:00Z"), .end = time_parse_iso("2032-10-31T01:30:00Z")};
    const CalEvent *p = &e;
    Buf b = {0};
    ics_write(&p, 1, NULL, &b);
    CalEvent **v = read_ics(b.p, 1);
    CHECK(v[0]->start == e.start && v[0]->end == e.end && strstr(b.p, "DURATION:PT19800S\r\n") && !strstr(b.p, "DTEND"));
    drop_all(v, 1);
    buf_free(&b);
}

// ── Days of a series that are of another kind ───────────────────
static const char *line_of(const char *text, const char *name) { // the last one that begins so
    static char out[200];
    const char *at = NULL;
    for (const char *s = text; (s = strstr(s, name)); s++) at = s;
    snprintf(out, sizeof out, "%.*s", at ? (int)strcspn(at, "\r\n") : 0, at ? at : "");
    return out;
}
static void test_kinds(void) {
    #define DAY(series, day) "BEGIN:VCALENDAR\r\nBEGIN:VEVENT\r\nUID:s\r\n" day "\r\nEND:VEVENT\r\nBEGIN:VEVENT\r\nUID:s\r\n" series "\r\nRRULE:FREQ=WEEKLY;COUNT=6\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n"
    static const struct { const char *text, *day, *written; bool all_day; } CASES[] = {
        {DAY("DTSTART;TZID=Europe/Berlin:20310304T100000", "RECURRENCE-ID;TZID=Europe/Berlin:20310311T100000\r\nDTSTART;VALUE=DATE:20310311"), "2031-03-11T09:00:00Z", "RECURRENCE-ID;TZID=Europe/Berlin:20310311T100000", true},
        {DAY("DTSTART;TZID=Europe/Berlin:20310304T100000", "RECURRENCE-ID:20310311T090000Z\r\nDTSTART;VALUE=DATE:20310311"), "2031-03-11T09:00:00Z", "RECURRENCE-ID;TZID=Europe/Berlin:20310311T100000", true},
        {DAY("DTSTART;TZID=Europe/Berlin:20310304T100000", "RECURRENCE-ID;VALUE=DATE:20310311\r\nDTSTART;VALUE=DATE:20310311"), "2031-03-11T09:00:00Z", "RECURRENCE-ID;TZID=Europe/Berlin:20310311T100000", true}, // as we wrote it
        {DAY("DTSTART;TZID=Europe/Berlin:20310304T100000", "RECURRENCE-ID;TZID=Europe/Berlin:20310401T100000\r\nDTSTART;TZID=America/New_York:20310401T100000"), "2031-04-01T08:00:00Z", "RECURRENCE-ID;TZID=Europe/Berlin:20310401T100000", false},
        {DAY("DTSTART;VALUE=DATE:20310304", "RECURRENCE-ID;VALUE=DATE:20310311\r\nDTSTART;TZID=Europe/Berlin:20310311T100000"), "2031-03-11T00:00:00Z", "RECURRENCE-ID;VALUE=DATE:20310311", false},
        {DAY("DTSTART;TZID=Europe/Berlin:20310304T000000\r\nX-MICROSOFT-CDO-ALLDAYEVENT:TRUE", "RECURRENCE-ID;TZID=Europe/Berlin:20310311T000000\r\nDTSTART;TZID=Europe/Berlin:20310311T100000"), "2031-03-11T00:00:00Z", "RECURRENCE-ID;VALUE=DATE:20310311", false}};
    for (int i = 0; i < COUNT(CASES); i++) {
        CalEvent **v = read_ics(CASES[i].text, 2);
        Buf b = {0};
        for (int k = 0; k < 2; k++) {
            i64 t[6];
            bool there = false;
            for (int j = rrule_expand(v[1], 0, 1ll << 40, t, 6); j-- > 0;) there |= t[j] == v[0]->recurrence;
            if (v[0]->recurrence != time_parse_iso(CASES[i].day) || v[0]->all_day != CASES[i].all_day || !there) CHECK(!"the day that it stands for"), printf("  case %d, pass %d\n", i, k);
            b.n = 0;
            ics_write((const CalEvent *const *)v, 2, NULL, &b);
            SAME(line_of(b.p, "RECURRENCE-ID"), CASES[i].written);
            drop_all(v, 2);
            v = read_ics(b.p, 2);
        }
        // By itself, as an answer goes out: a moment stays a moment
        b.n = 0;
        ics_write((const CalEvent *const *)v, 1, "REPLY", &b);
        CHECK(!v[0]->recurrence || (strstr(line_of(b.p, "RECURRENCE-ID"), "VALUE=DATE") != NULL) == (v[0]->all_day && v[0]->recurrence % 86400 == 0) || !v[0]->all_day);
        drop_all(v, 2);
        buf_free(&b);
    }
}

// An answer need not say when the meeting is (RFC 5546, 3.2.3); anything else without a start is no event. And Stalwart writes the link of an event as something attached, which a file with a name is not
static void test_answers(void) {
    #define ANSWER(method, more) "BEGIN:VCALENDAR\r\nMETHOD:" method "\r\nBEGIN:VEVENT\r\nUID:s\r\nATTENDEE;PARTSTAT=DECLINED:mailto:b@x.example\r\nORGANIZER:mailto:a@x.example\r\nDTSTAMP:20310301T080000Z\r\n" more "END:VEVENT\r\nEND:VCALENDAR\r\n"
    static const struct { const char *text; int n; const char *day; } CASES[] = {
        {ANSWER("REPLY", ""), 1, NULL}, {ANSWER("reply", "RECURRENCE-ID:20310311T090000Z\r\n"), 1, "2031-03-11T09:00:00Z"}, {ANSWER("REPLY", "RECURRENCE-ID;TZID=Europe/Berlin:20310311T100000\r\n"), 1, "2031-03-11T09:00:00Z"},
        {ANSWER("REQUEST", ""), 0, NULL}, {ANSWER("PUBLISH", ""), 0, NULL}, {"BEGIN:VCALENDAR\r\nMETHOD:REPLY\r\nBEGIN:VEVENT\r\nUID:s\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n", 0, NULL}};
    for (int i = 0; i < COUNT(CASES); i++) {
        CalEvent **v;
        char method[16];
        const int n = ics_parse(CASES[i].text, strlen(CASES[i].text), &v, method);
        CHECK(n == CASES[i].n);
        if (n == 1 && CASES[i].n) { CHECK(!v[0]->start && v[0]->guests.n && v[0]->recurrence == (CASES[i].day ? time_parse_iso(CASES[i].day) : 0)); }
        drop_all(v, n);
    }
    static const struct { const char *line, *url; } LINKS[] = {{"ATTACH:https://meet.example/a", "https://meet.example/a"}, {"ATTACH:https://meet.example/a\r\nURL:https://b.example/", "https://b.example/"}, {"ATTACH;FMTTYPE=application/pdf:https://x.example/a.pdf", NULL},
        {"ATTACH;FILENAME=a.pdf:https://x.example/a", NULL}, {"ATTACH:cid:part3@x.example", NULL}, {"ATTACH:javascript:alert(1)", NULL}};
    for (int i = 0; i < COUNT(LINKS); i++) {
        Buf b = {0};
        buf_fmt(&b, "BEGIN:VCALENDAR\r\nBEGIN:VEVENT\r\nUID:s\r\nDTSTART:20310311T090000Z\r\n%s\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n", LINKS[i].line);
        CalEvent **v = read_ics(b.p, 1);
        SAME(v[0]->url ? v[0]->url : "", LINKS[i].url ? LINKS[i].url : "");
        drop_all(v, 1);
        buf_free(&b);
    }
}

// ── Noise ───────────────────────────────────────────────────────
static u32 seed = 7;
static u32 rnd(void) { seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5; return seed; }
static void test_noise(void) {
    static const char *const bits[] = {"BEGIN:VEVENT\n", "END:VEVENT\n", "BEGIN:VTIMEZONE\nTZID:x\n", "BEGIN:DAYLIGHT\n", "END:DAYLIGHT\nBEGIN:STANDARD\n", "END:STANDARD\nEND:VTIMEZONE\n", "DTSTART;TZID=x:", "DTSTART:",
        "DTEND:", "20260101T100000", "19970102", "99999999T999999Z", "00010101", "RRULE:FREQ=", "YEARLY", "MONTHLY", "SECONDLY", "HOURLY", ";BYDAY=-1SU", ";BYMONTH=", "3", "-53", ";BYSETPOS=", ";BYMONTHDAY=31", ";COUNT=",
        ";UNTIL=", ";INTERVAL=", "999999999", "TZOFFSETTO:+", "TZOFFSETFROM:-9999\n", "RDATE:", "EXDATE:", "DURATION:-P", "W", "T", "\n", "\n ", ",", ";", ":", "\"", "\\", "ATTENDEE;CN=", "BEGIN:VALARM\nTRIGGER:", "\xE1\x83", "RECURRENCE-ID:"};
    Buf b = {0}, o = {0};
    for (int i = 0; i < 20000; i++) {
        b.n = 0;
        buf_str(&b, "BEGIN:VEVENT\nDTSTART:20260101T100000Z\n");
        for (int k = (int)(rnd() % 40); k > 0; k--) if (rnd() % 10) buf_str(&b, bits[rnd() % COUNT(bits)]); else buf_ch(&b, (char)rnd());
        char *exact = malloc(b.n);
        memcpy(exact, b.p, b.n);
        CalEvent **v;
        char method[16], t[64];
        int n = ics_parse(exact, b.n, &v, method);
        free(exact);
        for (int k = 0; k < n; k++) {
            i64 at_[50], from = v[k]->start + (i64)(rnd() % 100000000);
            rrule_expand(v[k], from, from + 86400 * 1000, at_, 50);
            rrule_text(v[k]->rrule, t, sizeof t);
        }
        o.n = 0;
        if (i % 20 == 0) ics_write((const CalEvent *const *)v, n, "", &o);
        drop_all(v, n);
    }
    buf_free(&b);
    buf_free(&o);
}
// ── There and back ──────────────────────────────────────────────
static void test_back(void) {
    for (int c = 1; c <= 400; c++) {
        SomeEvents v = some_calendar((u32)c);
        Buf b = {0};
        ics_write((const CalEvent *const *)v.v, v.n, NULL, &b);
        CalEvent **w = read_ics(b.p, v.n);
        for (int i = 0; i < v.n; i++) { CHECK(same_event(v.v[i], w[i], true, c, __LINE__)); SAME(w[i]->rrule, v.v[i]->rrule); }
        drop_all(w, v.n);
        // The same out of Outlook: Berlin and New York by the names that people see
        Buf o = {0};
        for (const char *s = b.p; *s;) {
            static const char *const NAMES[][2] = {{"Europe/Berlin", "(UTC+01:00) Amsterdam, Berlin, Bern, Rom, Stockholm, Wien"}, {"America/New_York", "(UTC-05:00) Eastern Zeit (USA & Kanada)"}, {"Asia/Kolkata", "(GMT+05.30) Neu-Delhi/Mumbai"}};
            int k = 0;
            while (k < COUNT(NAMES) && !(s > b.p + 5 && !strncmp(s, NAMES[k][0], strlen(NAMES[k][0])) && (!strncmp(s - 5, "TZID", 4)))) k++;
            if (k == COUNT(NAMES)) { buf_ch(&o, *s++); continue; }
            if (s[-1] == ':') ics_line_escape(NAMES[k][1], &o); else ics_line_param_value(NAMES[k][1], &o);
            s += strlen(NAMES[k][0]);
        }
        w = read_ics(o.p, v.n);
        for (int i = 0; i < v.n; i++) { CHECK(same_event(v.v[i], w[i], false, c, __LINE__)); CHECK(w[i]->all_day || a_real_zone(w[i]->zone)); }
        drop_all(w, v.n);
        drop_all(v.v, v.n);
        buf_free(&b); buf_free(&o);
    }
}
// ── As Outlook, Exchange and Google write it ────────────────────
// Our own texts, of the shape that [MS-OXCICAL], [MS-STANOICAL] and public bug reports show. The zone is Tbilisi here, four hours ahead
#define MS "BEGIN:VCALENDAR\r\nMETHOD:REQUEST\r\nPRODID:Microsoft Exchange Server 2010\r\nVERSION:2.0\r\n"
#define EAST "BEGIN:VTIMEZONE\r\nTZID:%s\r\nBEGIN:STANDARD\r\nDTSTART:16010101T020000\r\nTZOFFSETFROM:-0400\r\nTZOFFSETTO:-0500\r\nRRULE:FREQ=YEARLY;INTERVAL=1;BYDAY=1SU;BYMONTH=11\r\nEND:STANDARD\r\n" \
    "BEGIN:DAYLIGHT\r\nDTSTART:16010101T020000\r\nTZOFFSETFROM:-0500\r\nTZOFFSETTO:-0400\r\nRRULE:FREQ=YEARLY;INTERVAL=1;BYDAY=2SU;BYMONTH=3\r\nEND:DAYLIGHT\r\nEND:VTIMEZONE\r\n"
#define GOID(date) "040000008200E00074C5B7101A82E008" date "00000000A0B1C2D3E4F5DC0100000000000000001000000000112233445566778899AABBCCDDEE"
static void test_outlook(void) {
    static const struct { const char *tzid; bool defined; const char *zone; i64 utc; } ZONES[] = { // at ten o'clock on 2 February 2031, and whether the file says what the name means
        {"Eastern Standard Time", true, "America/New_York", 15}, {"Eastern Standard Time", false, "America/New_York", 15}, {"\"(UTC-05:00) Eastern Time (US & Canada)\"", false, "America/New_York", 15},
        {"(UTC-05:00) Eastern Time (US & Canada)", true, "America/New_York", 15}, {"(UTC-05:00) Eastern Time (US & Canada)", false, "America/New_York", 15}, // with a colon, and no quotes
        {"Customized Time Zone", true, "America/New_York", 15}, {"tzone://Microsoft/Custom", true, "America/New_York", 15}, {"\"tzone://Microsoft/Custom\"", true, "America/New_York", 15},
        {"tzone://Microsoft/Utc", false, "UTC", 10}, {"\"tzone://Microsoft/Utc\"", false, "UTC", 10},
        {"/America/New_York", false, "America/New_York", 15}, {"/freeassociation.sourceforge.net/Tzfile/America/New_York", false, "America/New_York", 15},
        {"Customized Time Zone", false, NULL, 6}, {"tzone://Microsoft/Custom", false, NULL, 6}}; // nobody knows: as if it were ours, and there is no zone, so that the letter can say so
    CalEvent **v;
    char method[16];
    for (int i = 0; i < COUNT(ZONES); i++) {
        const char *z = ZONES[i].tzid;
        char plain[80];
        snprintf(plain, sizeof plain, "%.*s", (int)strcspn(z + (*z == '"'), "\""), z + (*z == '"'));
        Buf b = {0};
        buf_str(&b, MS);
        if (ZONES[i].defined) buf_fmt(&b, EAST, plain);
        buf_fmt(&b, "BEGIN:VEVENT\r\nUID:z\r\nDTSTART;TZID=%s:20310202T100000\r\nDTEND;TZID=%s:20310202T113000\r\nEXDATE;TZID=%s:20310209T100000,20310216T100000\r\nRRULE:FREQ=WEEKLY;COUNT=5\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n", z, z, z);
        int n = ics_parse(b.p, b.n, &v, method);
        const i64 day = time_parse_iso("2031-02-02T00:00:00Z");
        same(n == 1 ? v[0]->zone : "there is no event", ZONES[i].zone, z, __LINE__);
        CHECK(n == 1 && v[0]->start == day + ZONES[i].utc * 3600 && v[0]->end - v[0]->start == 5400 && v[0]->exdates.n == 2 && v[0]->exdates.v[1] == v[0]->start + 14 * 86400);
        drop_all(v, n);
        buf_free(&b);
    }
    // One day of a series: at midnight, as Exchange publishes it, and by a uid that holds the day. Without a RECURRENCE-ID such a uid is not touched
    static const char series[] = "BEGIN:VEVENT\r\nUID:" GOID("00000000") "\r\nSUMMARY:All\r\nDTSTART;TZID=Eastern Standard Time:20310204T100000\r\nRRULE:FREQ=WEEKLY;COUNT=5\r\nEND:VEVENT\r\n";
    static const char *const DAYS[] = {"UID:" GOID("00000000") "\r\nRECURRENCE-ID;TZID=Eastern Standard Time:20310211T100000", "UID:" GOID("00000000") "\r\nRECURRENCE-ID;TZID=Eastern Standard Time:20310211T000000",
        "UID:" GOID("07EF020B") "\r\nRECURRENCE-ID;TZID=Eastern Standard Time:20310211T100000", "UID:" GOID("00000000") "\r\nRECURRENCE-ID:20310211T150000Z"};
    for (int i = 0; i < COUNT(DAYS); i++) {
        Buf b = {0};
        buf_str(&b, MS); buf_str(&b, series);
        buf_fmt(&b, "BEGIN:VEVENT\r\n%s\r\nSUMMARY:One\r\nDTSTART;TZID=Eastern Standard Time:20310212T140000\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n", DAYS[i]);
        int n = ics_parse(b.p, b.n, &v, method);
        CHECK(n == 2 && v[1]->recurrence == time_parse_iso("2031-02-11T15:00:00Z") && v[1]->start == time_parse_iso("2031-02-12T19:00:00Z"));
        if (n == 2) SAME(v[1]->uid, v[0]->uid);
        drop_all(v, n);
        buf_free(&b);
    }
    static const char dated[] = MS "BEGIN:VEVENT\r\nUID:" GOID("07EF020B") "\r\nDTSTART:20310212T140000Z\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n";
    int n = ics_parse(dated, sizeof dated - 1, &v, method);
    CHECK(n == 1); if (n) SAME(v[0]->uid, GOID("07EF020B"));
    drop_all(v, n);
    // A series at midnight has its days at midnight
    static const char night[] = MS "BEGIN:VEVENT\r\nUID:n\r\nDTSTART;TZID=Eastern Standard Time:20310204T000000\r\nRRULE:FREQ=DAILY;COUNT=5\r\nEND:VEVENT\r\nBEGIN:VEVENT\r\nUID:n\r\nRECURRENCE-ID;TZID=Eastern Standard Time:20310205T000000\r\nDTSTART;TZID=Eastern Standard Time:20310205T030000\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n";
    n = ics_parse(night, sizeof night - 1, &v, method);
    CHECK(n == 2 && v[1]->recurrence == time_parse_iso("2031-02-05T05:00:00Z"));
    drop_all(v, n);
    // Folded by octets, within a letter: with a space and with a tab. One such place must not turn all the others into something else
    static const char *const LETTERS[] = {"Fahrpläne und გთხოვთ მოიტანეთ", "Übung €", "Встреча"};
    for (int i = 0; i < COUNT(LETTERS); i++) for (size_t cut = 1; cut < strlen(LETTERS[i]); cut++) for (int tab = 0; tab < 2; tab++) {
        Buf b = {0};
        buf_fmt(&b, MS "BEGIN:VEVENT\r\nUID:f\r\nLOCATION:ოთახი 2\r\nDTSTART:20310202T100000Z\r\nSUMMARY:%.*s%s%s\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n", (int)cut, LETTERS[i], tab ? "\r\n\t" : "\r\n ", LETTERS[i] + cut);
        n = ics_parse(b.p, b.n, &v, method);
        CHECK(n == 1); if (n) { SAME(v[0]->title, LETTERS[i]); SAME(v[0]->place, "ოთახი 2"); }
        drop_all(v, n);
        buf_free(&b);
    }
    // What Outlook adds: whole days by its own word for it; the call, not the address of a telephone exchange; words that are only there as a page
    static const char extras[] = MS "BEGIN:VEVENT\r\nUID:x\r\nDTSTART;TZID=Eastern Standard Time:20310202T000000\r\nDTEND;TZID=Eastern Standard Time:20310204T000000\r\nX-MICROSOFT-CDO-ALLDAYEVENT:TRUE\r\nX-MICROSOFT-CDO-BUSYSTATUS:FREE\r\n"
        "X-MICROSOFT-ONLINEMEETINGCONFLINK:conf:sip:petra@contoso.example\\;gruu\r\nX-MICROSOFT-SKYPETEAMSMEETINGURL:https://teams.microsoft.com/l/meetup-join/19%3ameeting_X%40thread.v2/0\r\n"
        "X-ALT-DESC;FMTTYPE=text/html:<html><head><style>p{color:red}</style></head><body><p>Caf&eacute\\; &amp\\; more</p><p>Second</p></body></html>\r\n"
        "ORGANIZER;CN=Boss;SENT-BY=\"mailto:secretary@contoso.example\":mailto:boss@contoso.example\r\nATTENDEE;PARTSTAT=ACCEPTED:MAILTO:Ana@Example.org\r\nATTENDEE;CUTYPE=ROOM;ROLE=NON-PARTICIPANT;PARTSTAT=ACCEPTED;CN=Room 2:mailto:room2@contoso.example\r\n"
        "ATTENDEE;ROLE=REQ-PARTICIPANT;CN=\"Wyss, Petra\":mailto:petra@contoso.example\r\nATTENDEE;PARTSTAT=TENTATIVE;DELEGATED-FROM=\"mailto:dato@example.org\":mailto:beka@example.org\r\nSEQUENCE:2\r\nDTSTAMP:20310101T000000Z\r\nDTSTAMP:20310102T000000Z\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n";
    n = ics_parse(extras, sizeof extras - 1, &v, method);
    CHECK(n == 1);
    if (n) {
        const CalEvent *e = v[0];
        CHECK(e->all_day && e->start == time_parse_iso("2031-02-02T00:00:00Z") && e->end - e->start == 2 * 86400 && !e->busy && e->sequence == 2 && e->stamp == time_parse_iso("2031-01-02T00:00:00Z"));
        SAME(e->url, "https://teams.microsoft.com/l/meetup-join/19%3ameeting_X%40thread.v2/0");
        CHECK(e->notes && strstr(e->notes, "Café & more") && strstr(e->notes, "Second") && !strstr(e->notes, "color"));
        CHECK(e->guests.n == 5 && e->guests.v[0].organizer && e->guests.v[1].status == 1 && e->guests.v[2].optional && e->guests.v[4].status == 3);
        if (e->guests.n == 5) { SAME(e->guests.v[0].email, "boss@contoso.example"); SAME(e->guests.v[1].email, "Ana@Example.org"); SAME(e->guests.v[3].name, "Wyss, Petra"); }
    }
    drop_all(v, n);
}
int main(void) {
    setenv("TZ", "Asia/Tbilisi", 1);
    test_zones(); test_rules(); test_moving(); test_texts(); test_parse(); test_names(); test_twice(); test_kinds(); test_answers(); test_back(); test_noise(); test_outlook();
    printf("ics: %d checks, %d bad\n", checks, bad);
    return bad != 0;
}
