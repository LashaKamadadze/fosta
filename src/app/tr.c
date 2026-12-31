// The interface language, and the words for times and sizes in it.
#include "app/settings.h"
#include "app/tr.h"
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <time.h>
#include <unistd.h>

// ── Strings ─────────────────────────────────────────────────────
static const TrPair **table; // open addressing over tr_ka
static u32 mask;

static void build(void) {
    u32 n = 64;
    while (n < (u32)tr_ka_count * 2) n *= 2;
    table = xcalloc(n, sizeof *table);
    mask = n - 1;
    for (int i = 0; i < tr_ka_count; i++) {
        u32 h = (u32)hash_str(tr_ka[i].en) & mask;
        while (table[h] && strcmp(table[h]->en, tr_ka[i].en)) h = (h + 1) & mask;
        table[h] = &tr_ka[i];
    }
}
static bool system_is_ka(void) {
    const char *names[] = {"LC_ALL", "LC_MESSAGES", "LANG"}, *v = "";
    for (int i = 0; i < 3 && !*v; i++) { v = getenv(names[i]); if (!v) v = ""; }
    return str_starts(v, "ka");
}
// Asked on every thread. The settings belong to the first one, which leaves its answer for the others
bool lang_is_ka(void) {
    static atomic_int now = -1;
    static _Thread_local int first = -1, system = -1;
    if (first < 0) first = gettid() == getpid();
    if (!first) {
        int v = atomic_load_explicit(&now, memory_order_relaxed);
        if (v >= 0) return v;
    }
    bool chosen = first && *cfg.language;
    if (!chosen && system < 0) system = system_is_ka();
    int v = chosen ? str_starts(cfg.language, "ka") : system;
    if (!first) return v;
    atomic_store_explicit(&now, v, memory_order_relaxed);
    return v;
}
static const char *find(const char *en) {
    static pthread_once_t once = PTHREAD_ONCE_INIT; // other threads word their errors through tr() as well
    pthread_once(&once, build);
    for (u32 h = (u32)hash_str(en) & mask; table[h]; h = (h + 1) & mask) if (!strcmp(table[h]->en, en)) return table[h]->ka;
    return NULL;
}
const char *tr(const char *en) {
    if (!en || !*en) return en;
    const bool ka_now = lang_is_ka();
    const char *bar = strchr(en, '|');
    if (!ka_now && !bar) return en;
    const char *ka = find(en);
    if (ka_now && ka) return ka;
    if (!ka_now && !ka) return en;
    ka = NULL;
    // "Archive|e": a tooltip and its shortcut. "Archive|verb", in the table as a whole: one English word that is two in
    // Georgian, and in English only what is before the bar. Put together once and kept
    if (bar && bar > en && bar[1]) {
        static struct { char *en, *ka; } made[256];
        static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
        char head[256];
        snprintf(head, sizeof head, "%.*s", (int)(bar - en), en);
        const char *h = ka_now ? find(head) : head, *tail = ka_now ? bar : "";
        if (h) {
            u32 at = (u32)hash_str(en);
            pthread_mutex_lock(&lock);
            for (int i = 0; i < COUNT(made) && !ka; i++) {
                u32 k = (at + (u32)i) % COUNT(made);
                if (!made[k].en) {
                    size_t n = strlen(h) + strlen(tail) + 1;
                    made[k].en = xstrdup(en);
                    made[k].ka = xmalloc(n);
                    snprintf(made[k].ka, n, "%s%s", h, tail);
                }
                if (!strcmp(made[k].en, en)) ka = made[k].ka;
            }
            pthread_mutex_unlock(&lock);
            if (ka) return ka;
        }
    }
    static _Thread_local int tell = -1; // FOSTA_TR=1: what was asked for and is not in the table
    if (tell < 0) tell = getenv("FOSTA_TR") != NULL;
    if (tell) fprintf(stderr, "tr: %s\n", en);
    return en;
}

// ── Names of days and months ────────────────────────────────────
static const char *const months_en[] = {"January", "February", "March", "April", "May", "June", "July", "August", "September", "October", "November", "December"};
static const char *const months_en_s[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
static const char *const months_ka[] = {"იანვარი", "თებერვალი", "მარტი", "აპრილი", "მაისი", "ივნისი", "ივლისი", "აგვისტო", "სექტემბერი", "ოქტომბერი", "ნოემბერი", "დეკემბერი"};
static const char *const months_ka_s[] = {"იან", "თებ", "მარ", "აპრ", "მაი", "ივნ", "ივლ", "აგვ", "სექ", "ოქტ", "ნოე", "დეკ"};
static const char *const days_en[] = {"Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"};
static const char *const days_en_s[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
static const char *const days_ka[] = {"კვირა", "ორშაბათი", "სამშაბათი", "ოთხშაბათი", "ხუთშაბათი", "პარასკევი", "შაბათი"};
static const char *const days_ka_s[] = {"კვი", "ორშ", "სამ", "ოთხ", "ხუთ", "პარ", "შაბ"};
const char *tr_month(int m, bool brief) {
    m = (m % 12 + 12) % 12;
    return lang_is_ka() ? (brief ? months_ka_s : months_ka)[m] : (brief ? months_en_s : months_en)[m];
}
const char *tr_weekday(int d, bool brief) {
    d = (d % 7 + 7) % 7;
    return lang_is_ka() ? (brief ? days_ka_s : days_ka)[d] : (brief ? days_en_s : days_en)[d];
}

// ── Times ───────────────────────────────────────────────────────
static struct tm local(i64 t) {
    time_t v = (time_t)t;
    struct tm tm = {0};
    localtime_r(&v, &tm);
    return tm;
}
static i64 day_number(struct tm tm) { // counts days, whatever the clocks do in summer
    tm.tm_hour = tm.tm_min = tm.tm_sec = 0;
    tm.tm_isdst = 0;
    return timegm(&tm) / 86400;
}
void time_minutes(char *out, int n, int m) {
    m = (m % 1440 + 1440) % 1440;
    int h = m / 60;
    if (cfg.clock24) snprintf(out, (size_t)n, "%02d:%02d", h, m % 60);
    else snprintf(out, (size_t)n, "%d:%02d %s", h % 12 ? h % 12 : 12, m % 60, h < 12 ? "AM" : "PM");
}
void time_clock(char *out, int n, i64 t) {
    struct tm tm = local(t);
    time_minutes(out, n, tm.tm_hour * 60 + tm.tm_min);
}
void time_short(char *out, int n, i64 t) {
    i64 now = time(NULL);
    struct tm a = local(t), b = local(now);
    i64 days = day_number(b) - day_number(a);
    char clock[24];
    time_clock(clock, sizeof clock, t);
    if (days == 0) snprintf(out, (size_t)n, "%s", clock);
    else if (days > 0 && days < 7) snprintf(out, (size_t)n, "%s", tr_weekday(a.tm_wday, true));
    else if (days < 0 && days > -7) snprintf(out, (size_t)n, "%s %s", tr_weekday(a.tm_wday, true), clock);
    else if (a.tm_year == b.tm_year) snprintf(out, (size_t)n, "%d %s", a.tm_mday, tr_month(a.tm_mon, true));
    else snprintf(out, (size_t)n, "%s %d", tr_month(a.tm_mon, true), a.tm_year + 1900);
}
void time_day(char *out, int n, i64 t) {
    struct tm a = local(t), b = local(time(NULL));
    char year[24] = "";
    bool ka = lang_is_ka();
    if (a.tm_year != b.tm_year) snprintf(year, sizeof year, ka ? ", %d" : " %d", a.tm_year + 1900);
    snprintf(out, (size_t)n, ka ? "%s, %d %s%s" : "%s %d %s%s", tr_weekday(a.tm_wday, false), a.tm_mday, tr_month(a.tm_mon, false), year);
}
void time_long(char *out, int n, i64 t) {
    struct tm a = local(t);
    char clock[24];
    time_clock(clock, sizeof clock, t);
    snprintf(out, (size_t)n, lang_is_ka() ? "%s, %d %s, %d, %s" : "%s %d %s %d, %s", tr_weekday(a.tm_wday, false), a.tm_mday,
             tr_month(a.tm_mon, false), a.tm_year + 1900, clock);
}
void time_exact(char *out, int n, i64 t) {
    struct tm a = local(t);
    char clock[24];
    time_clock(clock, sizeof clock, t);
    snprintf(out, (size_t)n, "%d %s %d, %s", a.tm_mday, tr_month(a.tm_mon, true), a.tm_year + 1900, clock);
}
void time_relative(char *out, int n, i64 t) {
    // English one, English many, and in Georgian the forms after "in" and before "ago"
    static const struct { const char *one, *many, *ka_in, *ka_ago; } units[] = {
        {"minute", "minutes", "წუთში", "წუთის"}, {"hour", "hours", "საათში", "საათის"}, {"day", "days", "დღეში", "დღის"},
        {"week", "weeks", "კვირაში", "კვირის"}, {"month", "months", "თვეში", "თვის"}, {"year", "years", "წელიწადში", "წლის"},
    };
    i64 now = time(NULL), d = t - now, a = d < 0 ? -d : d;
    i64 days = day_number(local(t)) - day_number(local(now)), ad = days < 0 ? -days : days;
    bool ka = lang_is_ka();
    if (a < 45) { snprintf(out, (size_t)n, "%s", ka ? "ახლა" : "now"); return; }
    int unit;
    i64 count;
    if (a < 3570) unit = 0, count = MAX(1, (a + 30) / 60);
    else if (a < 86400 - 1800 && (ad == 0 || a < 12 * 3600)) unit = 1, count = MAX(1, (a + 1800) / 3600);
    else if (ad <= 1) { snprintf(out, (size_t)n, "%s", d < 0 ? (ka ? "გუშინ" : "yesterday") : (ka ? "ხვალ" : "tomorrow")); return; }
    else if (ad < 14) unit = 2, count = ad;
    else if (ad < 60) unit = 3, count = ad / 7;
    else if (ad < 365) unit = 4, count = MIN(11, ad * 12 / 365);
    else unit = 5, count = ad * 100 / 36525;
    count = MAX(count, 1);
    if (ka) snprintf(out, (size_t)n, d < 0 ? "%lld %s წინ" : "%lld %s", (long long)count, d < 0 ? units[unit].ka_ago : units[unit].ka_in);
    else snprintf(out, (size_t)n, d < 0 ? "%lld %s ago" : "in %lld %s", (long long)count, count == 1 ? units[unit].one : units[unit].many);
}

// ── Sizes ───────────────────────────────────────────────────────
void size_text(char *out, int n, u64 bytes) {
    static const char *const en[] = {"KB", "MB", "GB", "TB"}, *const ka[] = {"კბ", "მბ", "გბ", "ტბ"};
    bool k = lang_is_ka();
    if (bytes < 1000) {
        snprintf(out, (size_t)n, "%d %s", (int)bytes, k ? "ბაიტი" : bytes == 1 ? "byte" : "bytes");
        return;
    }
    double v = (double)bytes / 1000;
    int u = 0;
    while (v >= 999.5 && u < 3) v /= 1000, u++;
    // One figure after the point below ten, none for whole ones
    double tenths = round(v * 10) / 10;
    if (v < 9.95 && tenths != floor(tenths)) snprintf(out, (size_t)n, "%d%c%d %s", (int)tenths, k ? ',' : '.', (int)lround(tenths * 10) % 10, (k ? ka : en)[u]);
    else snprintf(out, (size_t)n, "%.0f %s", v, (k ? ka : en)[u]);
}
