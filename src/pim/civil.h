// Days of the Gregorian calendar as numbers; 1 January 1970 is 0.
#pragma once
#include "base/base.h"

static inline i64 civil_days(i64 y, int m, int d) {
    y -= m <= 2;
    i64 era = (y >= 0 ? y : y - 399) / 400, yoe = y - era * 400;
    i64 doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    return era * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468;
}
static inline void civil_from(i64 days, int *y, int *m, int *d) {
    days += 719468;
    i64 era = (days >= 0 ? days : days - 146096) / 146097, doe = days - era * 146097;
    i64 yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365, doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    int mp = (int)((5 * doy + 2) / 153);
    *d = (int)(doy - (153 * mp + 2) / 5 + 1);
    *m = mp + (mp < 10 ? 3 : -9);
    *y = (int)(yoe + era * 400 + (*m <= 2));
}
static inline int civil_weekday(i64 days) { return (int)((days % 7 + 11) % 7); } // 0 Sunday
static inline bool leap_year(int y) { return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0; }
static inline int month_days(int y, int m) {
    static const char d[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    return m == 2 && leap_year(y) ? 29 : d[m - 1];
}
static inline i64 floor_div(i64 a, i64 b) { return a / b - (a % b < 0); }
