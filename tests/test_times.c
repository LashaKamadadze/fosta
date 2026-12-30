// uses: base/base.c base/loop.c app/settings.c app/tr.c app/tr_ka.c
// Times and sizes in words, in both languages, 12 and 24 hours.
#include "app/settings.h"
#include <time.h>

static int bad;
static void is(const char *got, const char *want, int line) {
    if (!strcmp(got, want)) return;
    fprintf(stderr, "line %d: \"%s\", wanted \"%s\"\n", line, got, want);
    bad++;
}
#define T(fn, t, want) (fn(s, sizeof s, t), is(s, want, __LINE__))
// The clock stands still for the test
static i64 fake;
time_t time(time_t *out) { if (out) *out = (time_t)fake; return (time_t)fake; }

int main(void) {
    char s[128];
    setenv("TZ", "Asia/Tbilisi", 1);
    tzset();
    fake = time_parse_iso("2026-12-24T14:02:00+04:00");
    i64 now = fake, h = 3600, d = 86400;
    strcpy(cfg.language, "en");
    cfg.clock24 = true;
    T(time_short, now, "14:02");
    T(time_short, now - 14 * h, "00:02");
    T(time_short, now - 15 * h, "Wed");
    T(time_short, now - 6 * d, "Fri");
    T(time_short, now - 7 * d, "17 Dec");
    T(time_short, now - 400 * d, "Nov 2025");
    T(time_short, now + d, "Fri 14:02");
    T(time_short, now + 9 * d, "Jan 2027");
    T(time_long, now, "Thursday 24 December 2026, 14:02");
    T(time_exact, now, "24 Dec 2026, 14:02");
    T(time_day, now, "Thursday 24 December");
    T(time_day, now + 30 * d, "Saturday 23 January 2027");
    T(time_relative, now, "now");
    T(time_relative, now - 60, "1 minute ago");
    T(time_relative, now + 3 * h, "in 3 hours");
    T(time_relative, now - h, "1 hour ago");
    T(time_relative, now - 3599, "1 hour ago");
    T(time_relative, now - 20 * h, "yesterday");
    T(time_relative, now + 20 * h, "tomorrow");
    T(time_relative, now - 2 * d, "2 days ago");
    T(time_relative, now + 20 * d, "in 2 weeks");
    T(time_relative, now - 100 * d, "3 months ago");
    T(time_relative, now - 364 * d, "11 months ago");
    T(time_relative, now - 800 * d, "2 years ago");
    cfg.clock24 = false;
    T(time_clock, now, "2:02 PM");
    T(time_minutes, 0, "12:00 AM");
    T(time_minutes, 12 * 60, "12:00 PM");
    T(time_minutes, 11 * 60 + 59, "11:59 AM");
    T(time_long, now, "Thursday 24 December 2026, 2:02 PM");
    T(size_text, 0, "0 bytes");
    T(size_text, 1, "1 byte");
    T(size_text, 999, "999 bytes");
    T(size_text, 1000, "1 KB");
    T(size_text, 1234, "1.2 KB");
    T(size_text, 9940, "9.9 KB");
    T(size_text, 9960, "10 KB");
    T(size_text, 999499, "999 KB");
    T(size_text, 999501, "1 MB");
    T(size_text, 25000000, "25 MB");
    T(size_text, 3400000000, "3.4 GB");
    T(size_text, ~0ull, "18446744 TB");

    strcpy(cfg.language, "ka");
    cfg.clock24 = true;
    T(time_short, now - d, "ოთხ");
    T(time_short, now - 7 * d, "17 დეკ");
    T(time_long, now, "ხუთშაბათი, 24 დეკემბერი, 2026, 14:02");
    T(time_day, now, "ხუთშაბათი, 24 დეკემბერი");
    T(time_relative, now, "ახლა");
    T(time_relative, now + 3 * h, "3 საათში");
    T(time_relative, now - 3 * h, "3 საათის წინ");
    T(time_relative, now - 2 * d, "2 დღის წინ");
    T(time_relative, now - d, "გუშინ");
    T(time_relative, now + d, "ხვალ");
    T(time_relative, now - 800 * d, "2 წლის წინ");
    T(size_text, 1234567, "1,2 მბ");
    T(size_text, 12, "12 ბაიტი");
    is(tr("Settings"), "პარამეტრები", __LINE__);
    is(tr("No such text"), "No such text", __LINE__);
    *cfg.language = 0;
    setenv("LC_ALL", "ka_GE.UTF-8", 1);
    is(tr("Settings"), "პარამეტრები", __LINE__);

    // The night the clocks change: still whole days
    setenv("TZ", "Europe/Berlin", 1);
    tzset();
    strcpy(cfg.language, "en");
    fake = time_parse_iso("2026-10-26T00:30:00+01:00");
    T(time_relative, time_parse_iso("2026-10-24T00:10:00+02:00"), "2 days ago");
    T(time_short, time_parse_iso("2026-10-25T02:30:00+01:00"), "Sun");
    return bad != 0;
}
