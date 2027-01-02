// Time zones from the system's TZif files (RFC 9636), with the POSIX rules at
// their end for the years they do not list.
#include "pim/zone.h"
#include "pim/civil.h"
#include "pim/ics_line.h"
#include <dirent.h>
#include <pthread.h>
#include <sys/stat.h>
#include <time.h>

typedef struct { char kind; int m, w, d; int time; } Turn; // Mm.w.d, Jn or n
typedef struct { bool set, has_dst; int std, dst; char std_name[12], dst_name[12]; Turn start, end; } Posix;
typedef struct { int off; bool dst; const char *abbr; } Type;
struct Zone { Zone *next; char *name; int n, types; i64 *at; u8 *type; Type *t; char *abbrs; Posix rule; };

// ── POSIX rules: CET-1CEST,M3.5.0,M10.5.0/3 ─────────────────────
static bool px_name(const char **s, char out[12]) {
    int n = 0;
    bool angle = **s == '<';
    if (angle) ++*s;
    while (**s && n < 11) {
        char c = **s;
        bool letter = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
        if (!letter && !(angle && ((c >= '0' && c <= '9') || c == '+' || c == '-'))) break;
        out[n++] = c;
        ++*s;
    }
    out[n] = 0;
    if (angle) { if (**s != '>') return false; ++*s; }
    return n >= 3;
}
static bool px_time(const char **s, int *out) { // [+-]h[h][:mm[:ss]]
    int sign = 1, v[3] = {0};
    if (**s == '-' || **s == '+') sign = *(*s)++ == '-' ? -1 : 1;
    for (int i = 0; i < 3; i++) {
        int n = 0;
        while (**s >= '0' && **s <= '9' && n < 3) { v[i] = v[i] * 10 + *(*s)++ - '0'; n++; }
        if (!n) return false;
        if (**s != ':' || i == 2) break;
        ++*s;
    }
    *out = sign * (v[0] * 3600 + v[1] * 60 + v[2]);
    return v[0] <= 167 && v[1] < 60 && v[2] < 60;
}
static bool px_number(const char **s, int lo, int hi, int *out) {
    int v = 0, n = 0;
    while (**s >= '0' && **s <= '9' && n < 4) { v = v * 10 + *(*s)++ - '0'; n++; }
    *out = v;
    return n && v >= lo && v <= hi;
}
static bool px_turn(const char **s, Turn *t) {
    t->time = 7200;
    if (*(*s)++ != ',') return false;
    if (**s == 'M') {
        t->kind = 'M'; ++*s;
        if (!px_number(s, 1, 12, &t->m) || *(*s)++ != '.' || !px_number(s, 1, 5, &t->w) || *(*s)++ != '.' || !px_number(s, 0, 6, &t->d)) return false;
    } else {
        t->kind = **s == 'J' ? 'J' : '0';
        if (**s == 'J') ++*s;
        if (!px_number(s, t->kind == 'J', 365, &t->d)) return false;
    }
    if (**s == '/') { ++*s; return px_time(s, &t->time); }
    return true;
}
static bool px_parse(const char *s, Posix *p) {
    *p = (Posix){0};
    if (!px_name(&s, p->std_name) || !px_time(&s, &p->std)) return false;
    p->std = -p->std;
    if (*s) {
        if (!px_name(&s, p->dst_name)) return false;
        p->dst = p->std + 3600;
        if (*s && *s != ',') { if (!px_time(&s, &p->dst)) return false; p->dst = -p->dst; }
        if (!*s) s = ",M3.2.0,M11.1.0";
        if (!px_turn(&s, &p->start) || !px_turn(&s, &p->end) || *s) return false;
        p->has_dst = true;
    }
    p->set = true;
    return abs(p->std) <= 93600 && abs(p->dst) <= 93600;
}
static i64 turn_at(const Turn *t, int y) { // wall clock seconds
    i64 day;
    if (t->kind == 'M') {
        i64 first = civil_days(y, t->m, 1);
        int d = 1 + (t->d - civil_weekday(first) + 7) % 7 + (t->w - 1) * 7;
        while (d > month_days(y, t->m)) d -= 7;
        day = first + d - 1;
    } else day = civil_days(y, 1, 1) + (t->kind == 'J' ? t->d - 1 + (leap_year(y) && t->d >= 60) : t->d);
    return day * 86400 + t->time;
}
static int year_of(i64 t) { int y, m, d; civil_from(floor_div(t, 86400), &y, &m, &d); return y; }
static bool px_is_dst(const Posix *p, i64 t) {
    if (!p->has_dst) return false;
    int y = year_of(t + p->std);
    i64 a = turn_at(&p->start, y) - p->std, b = turn_at(&p->end, y) - p->dst;
    return a < b ? t >= a && t < b : !(t >= b && t < a);
}

// ── Files ───────────────────────────────────────────────────────
static u32 be32(const u8 *p) { return (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3]; }
static i64 be64(const u8 *p) { return (i64)((u64)be32(p) << 32 | be32(p + 4)); }
static Zone *zone_parse(const u8 *p, size_t n) {
    const u8 *end = p + n;
    for (int pass = 0; pass < 2; pass++) {
        if (end - p < 44 || memcmp(p, "TZif", 4)) return NULL;
        size_t isut = be32(p + 20), isstd = be32(p + 24), leap = be32(p + 28), times = be32(p + 32), types = be32(p + 36), chars = be32(p + 40);
        size_t w = pass ? 8 : 4;
        bool v2 = p[4] >= '2';
        if (isut > 65536 || isstd > 65536 || leap > 65536 || times > 65536 || types > 256 || chars > 65536) return NULL;
        size_t size = times * (w + 1) + types * 6 + chars + leap * (w + 4) + isstd + isut;
        p += 44;
        if ((size_t)(end - p) < size) return NULL;
        if (!pass && v2) { p += size; continue; }
        if (!types) return NULL;
        Zone *z = xcalloc(1, sizeof *z);
        z->n = (int)times;
        z->types = (int)types;
        z->at = xcalloc(times, sizeof *z->at);
        z->type = xcalloc(times, 1);
        z->t = xcalloc(types, sizeof *z->t);
        z->abbrs = xcalloc(chars + 1, 1);
        const u8 *idx = p + times * w, *ty = idx + times, *ab = ty + types * 6;
        memcpy(z->abbrs, ab, chars);
        for (size_t i = 0; i < times; i++) {
            z->at[i] = pass ? be64(p + i * 8) : (i32)be32(p + i * 4);
            z->type[i] = idx[i] < types ? idx[i] : 0;
            if (i && z->at[i] < z->at[i - 1]) z->at[i] = z->at[i - 1];
        }
        for (size_t i = 0; i < types; i++) {
            int off = (i32)be32(ty + i * 6);
            z->t[i] = (Type){CLAMP(off, -93600, 93600), ty[i * 6 + 4] != 0, z->abbrs + MIN(ty[i * 6 + 5], chars)};
        }
        p += size;
        if (pass && p < end && *p == '\n') {
            const u8 *nl = memchr(p + 1, '\n', (size_t)(end - p - 1));
            char *s = xstrndup((const char *)p + 1, nl ? (size_t)(nl - p - 1) : 0);
            if (!px_parse(s, &z->rule)) z->rule.set = false;
            free(s);
        }
        return z;
    }
    return NULL;
}
static bool good_name(const char *s) { // letters, digits and single words between slashes: never out of the directory
    if (!*s || strlen(s) > 60 || *s == '/' || *s == '.') return false;
    for (const char *c = s; *c; c++) {
        bool ok = (*c >= '0' && *c <= '9') || ((*c | 32) >= 'a' && (*c | 32) <= 'z') || strchr("/_+-", *c);
        if (!ok || (*c == '/' && !(((c[1] | 32) >= 'a' && (c[1] | 32) <= 'z')))) return false;
    }
    return true;
}
static const char *const *zone_dirs(void) {
    static const char *dirs[6];
    if (!dirs[0]) {
        const char *e = getenv("TZDIR");
        int n = e && *e == '/' ? 1 : 0;
        dirs[n] = "/etc/zoneinfo"; dirs[n + 1] = "/usr/share/zoneinfo"; dirs[n + 2] = "/usr/lib/zoneinfo";
        if (n) dirs[0] = xstrdup(e);
    }
    return dirs;
}
static bool boxed; // no file can be opened any more: all zones there are have been read
static Zone *zone_read(const char *name) {
    if (boxed) return NULL;
    char path[4096];
    for (const char *const *d = zone_dirs(); *d; d++) {
        snprintf(path, sizeof path, "%s/%s", *d, name);
        Map m = map_file(path);
        Zone *z = m.p ? zone_parse(m.p, m.n) : NULL;
        unmap(m);
        if (z) return z;
    }
    return NULL;
}

// ── Names ───────────────────────────────────────────────────────
// What Windows, Outlook and Exchange call them
static const char *const windows[][2] = {
    {"Dateline Standard Time", "Etc/GMT+12"}, {"UTC-11", "Etc/GMT+11"}, {"Aleutian Standard Time", "America/Adak"}, {"Hawaiian Standard Time", "Pacific/Honolulu"},
    {"Marquesas Standard Time", "Pacific/Marquesas"}, {"Alaskan Standard Time", "America/Anchorage"}, {"UTC-09", "Etc/GMT+9"},
    {"Pacific Standard Time (Mexico)", "America/Tijuana"}, {"UTC-08", "Etc/GMT+8"}, {"Pacific Standard Time", "America/Los_Angeles"},
    {"US Mountain Standard Time", "America/Phoenix"}, {"Mountain Standard Time (Mexico)", "America/Mazatlan"}, {"Mountain Standard Time", "America/Denver"},
    {"Yukon Standard Time", "America/Whitehorse"}, {"British Columbia Standard Time", "America/Vancouver"}, {"Alberta Standard Time", "America/Edmonton"}, {"Manitoba Standard Time", "America/Winnipeg"}, {"Central America Standard Time", "America/Guatemala"}, {"Central Standard Time", "America/Chicago"},
    {"Easter Island Standard Time", "Pacific/Easter"}, {"Central Standard Time (Mexico)", "America/Mexico_City"}, {"Canada Central Standard Time", "America/Regina"},
    {"SA Pacific Standard Time", "America/Bogota"}, {"Eastern Standard Time (Mexico)", "America/Cancun"}, {"Eastern Standard Time", "America/New_York"},
    {"Haiti Standard Time", "America/Port-au-Prince"}, {"Cuba Standard Time", "America/Havana"}, {"US Eastern Standard Time", "America/Indiana/Indianapolis"},
    {"Turks And Caicos Standard Time", "America/Grand_Turk"}, {"Paraguay Standard Time", "America/Asuncion"}, {"Atlantic Standard Time", "America/Halifax"},
    {"Venezuela Standard Time", "America/Caracas"}, {"Central Brazilian Standard Time", "America/Cuiaba"}, {"SA Western Standard Time", "America/La_Paz"},
    {"Pacific SA Standard Time", "America/Santiago"}, {"Newfoundland Standard Time", "America/St_Johns"}, {"Tocantins Standard Time", "America/Araguaina"},
    {"E. South America Standard Time", "America/Sao_Paulo"}, {"SA Eastern Standard Time", "America/Cayenne"}, {"Argentina Standard Time", "America/Argentina/Buenos_Aires"},
    {"Greenland Standard Time", "America/Nuuk"}, {"Montevideo Standard Time", "America/Montevideo"}, {"Magallanes Standard Time", "America/Punta_Arenas"},
    {"Saint Pierre Standard Time", "America/Miquelon"}, {"Bahia Standard Time", "America/Bahia"}, {"UTC-02", "Etc/GMT+2"}, {"Mid-Atlantic Standard Time", "Etc/GMT+2"},
    {"Azores Standard Time", "Atlantic/Azores"}, {"Cape Verde Standard Time", "Atlantic/Cape_Verde"}, {"UTC", "Etc/UTC"}, {"Coordinated Universal Time", "Etc/UTC"},
    {"GMT Standard Time", "Europe/London"}, {"Greenwich Standard Time", "Atlantic/Reykjavik"}, {"Sao Tome Standard Time", "Africa/Sao_Tome"},
    {"Morocco Standard Time", "Africa/Casablanca"}, {"W. Europe Standard Time", "Europe/Berlin"}, {"Central Europe Standard Time", "Europe/Budapest"},
    {"Romance Standard Time", "Europe/Paris"}, {"Central European Standard Time", "Europe/Warsaw"}, {"W. Central Africa Standard Time", "Africa/Lagos"},
    {"Jordan Standard Time", "Asia/Amman"}, {"GTB Standard Time", "Europe/Bucharest"}, {"Middle East Standard Time", "Asia/Beirut"}, {"Egypt Standard Time", "Africa/Cairo"},
    {"E. Europe Standard Time", "Europe/Chisinau"}, {"Syria Standard Time", "Asia/Damascus"}, {"West Bank Standard Time", "Asia/Hebron"}, {"South Africa Standard Time", "Africa/Johannesburg"},
    {"FLE Standard Time", "Europe/Kyiv"}, {"Israel Standard Time", "Asia/Jerusalem"}, {"South Sudan Standard Time", "Africa/Juba"}, {"Kaliningrad Standard Time", "Europe/Kaliningrad"},
    {"Sudan Standard Time", "Africa/Khartoum"}, {"Libya Standard Time", "Africa/Tripoli"}, {"Namibia Standard Time", "Africa/Windhoek"}, {"Arabic Standard Time", "Asia/Baghdad"},
    {"Turkey Standard Time", "Europe/Istanbul"}, {"Arab Standard Time", "Asia/Riyadh"}, {"Belarus Standard Time", "Europe/Minsk"}, {"Russian Standard Time", "Europe/Moscow"},
    {"E. Africa Standard Time", "Africa/Nairobi"}, {"Volgograd Standard Time", "Europe/Volgograd"}, {"Iran Standard Time", "Asia/Tehran"}, {"Arabian Standard Time", "Asia/Dubai"},
    {"Astrakhan Standard Time", "Europe/Astrakhan"}, {"Azerbaijan Standard Time", "Asia/Baku"}, {"Russia Time Zone 3", "Europe/Samara"}, {"Mauritius Standard Time", "Indian/Mauritius"},
    {"Saratov Standard Time", "Europe/Saratov"}, {"Georgian Standard Time", "Asia/Tbilisi"}, {"Caucasus Standard Time", "Asia/Yerevan"}, {"Afghanistan Standard Time", "Asia/Kabul"},
    {"West Asia Standard Time", "Asia/Tashkent"}, {"Ekaterinburg Standard Time", "Asia/Yekaterinburg"}, {"Pakistan Standard Time", "Asia/Karachi"}, {"Qyzylorda Standard Time", "Asia/Qyzylorda"},
    {"India Standard Time", "Asia/Kolkata"}, {"Sri Lanka Standard Time", "Asia/Colombo"}, {"Nepal Standard Time", "Asia/Kathmandu"}, {"Central Asia Standard Time", "Asia/Bishkek"},
    {"Bangladesh Standard Time", "Asia/Dhaka"}, {"Omsk Standard Time", "Asia/Omsk"}, {"Myanmar Standard Time", "Asia/Yangon"}, {"SE Asia Standard Time", "Asia/Bangkok"},
    {"Altai Standard Time", "Asia/Barnaul"}, {"W. Mongolia Standard Time", "Asia/Hovd"}, {"North Asia Standard Time", "Asia/Krasnoyarsk"}, {"N. Central Asia Standard Time", "Asia/Novosibirsk"},
    {"Tomsk Standard Time", "Asia/Tomsk"}, {"China Standard Time", "Asia/Shanghai"}, {"North Asia East Standard Time", "Asia/Irkutsk"}, {"Singapore Standard Time", "Asia/Singapore"},
    {"W. Australia Standard Time", "Australia/Perth"}, {"Taipei Standard Time", "Asia/Taipei"}, {"Ulaanbaatar Standard Time", "Asia/Ulaanbaatar"},
    {"Aus Central W. Standard Time", "Australia/Eucla"}, {"Transbaikal Standard Time", "Asia/Chita"}, {"Tokyo Standard Time", "Asia/Tokyo"}, {"North Korea Standard Time", "Asia/Pyongyang"},
    {"Korea Standard Time", "Asia/Seoul"}, {"Yakutsk Standard Time", "Asia/Yakutsk"}, {"Cen. Australia Standard Time", "Australia/Adelaide"}, {"AUS Central Standard Time", "Australia/Darwin"},
    {"E. Australia Standard Time", "Australia/Brisbane"}, {"AUS Eastern Standard Time", "Australia/Sydney"}, {"West Pacific Standard Time", "Pacific/Port_Moresby"},
    {"Tasmania Standard Time", "Australia/Hobart"}, {"Vladivostok Standard Time", "Asia/Vladivostok"}, {"Lord Howe Standard Time", "Australia/Lord_Howe"},
    {"Bougainville Standard Time", "Pacific/Bougainville"}, {"Russia Time Zone 10", "Asia/Srednekolymsk"}, {"Magadan Standard Time", "Asia/Magadan"}, {"Norfolk Standard Time", "Pacific/Norfolk"},
    {"Sakhalin Standard Time", "Asia/Sakhalin"}, {"Central Pacific Standard Time", "Pacific/Guadalcanal"}, {"Russia Time Zone 11", "Asia/Kamchatka"}, {"Kamchatka Standard Time", "Asia/Kamchatka"},
    {"New Zealand Standard Time", "Pacific/Auckland"}, {"UTC+12", "Etc/GMT-12"}, {"Fiji Standard Time", "Pacific/Fiji"}, {"Chatham Islands Standard Time", "Pacific/Chatham"},
    {"UTC+13", "Etc/GMT-13"}, {"Tonga Standard Time", "Pacific/Tongatapu"}, {"Samoa Standard Time", "Pacific/Apia"}, {"Line Islands Standard Time", "Pacific/Kiritimati"},
    // Short ones from old Outlook and other programs
    {"Eastern", "America/New_York"}, {"Central", "America/Chicago"}, {"Mountain", "America/Denver"}, {"Pacific", "America/Los_Angeles"}, {"Alaska", "America/Anchorage"},
    {"Hawaii", "Pacific/Honolulu"}, {"Atlantic", "America/Halifax"}, {"Eastern Time", "America/New_York"}, {"Central Time", "America/Chicago"}, {"Mountain Time", "America/Denver"},
    {"Pacific Time", "America/Los_Angeles"}, {"Eastern Time (US & Canada)", "America/New_York"}, {"Central Time (US & Canada)", "America/Chicago"},
    {"Mountain Time (US & Canada)", "America/Denver"}, {"Pacific Time (US & Canada)", "America/Los_Angeles"}, {"Amsterdam, Berlin, Bern, Rome, Stockholm, Vienna", "Europe/Berlin"},
    {"Brussels, Copenhagen, Madrid, Paris", "Europe/Paris"}, {"Belgrade, Bratislava, Budapest, Ljubljana, Prague", "Europe/Budapest"}, {"Sarajevo, Skopje, Warsaw, Zagreb", "Europe/Warsaw"},
    {"Dublin, Edinburgh, Lisbon, London", "Europe/London"}, {"Greenwich Mean Time : Dublin, Edinburgh, Lisbon, London", "Europe/London"},
    {"Helsinki, Kyiv, Riga, Sofia, Tallinn, Vilnius", "Europe/Kyiv"}, {"Athens, Bucharest", "Europe/Bucharest"}, {"Moscow, St. Petersburg", "Europe/Moscow"},
    {"Moscow, St. Petersburg, Volgograd", "Europe/Moscow"}, {"Tbilisi", "Asia/Tbilisi"}, {"Chennai, Kolkata, Mumbai, New Delhi", "Asia/Kolkata"},
    {"Beijing, Chongqing, Hong Kong, Urumqi", "Asia/Shanghai"}, {"Osaka, Sapporo, Tokyo", "Asia/Tokyo"}, {"Canberra, Melbourne, Sydney", "Australia/Sydney"},
    {"Z", "Etc/UTC"}, {"GMT", "Etc/GMT"}, {"UCT", "Etc/UTC"}, {"CEST", "Europe/Berlin"}, {"EDT", "America/New_York"}, {"CDT", "America/Chicago"}, {"MDT", "America/Denver"},
    {"PST", "America/Los_Angeles"}, {"PDT", "America/Los_Angeles"}, {"CST", "America/Chicago"}, {"BST", "Europe/London"}, {"MSK", "Europe/Moscow"}, {"JST", "Asia/Tokyo"},
};
// Names that a city or a country had before, and the one it has now: the links of the time zone database (2026f, public domain). Some systems (Ubuntu, Debian) leave the
// old ones out, others are too old for the new ones: whoever asks for one of the two gets the other
static const char *const renamed[][2] = {
    {"Africa/Accra", "Africa/Abidjan"}, {"Africa/Addis_Ababa", "Africa/Nairobi"}, {"Africa/Asmara", "Africa/Nairobi"}, {"Africa/Asmera", "Africa/Nairobi"},
    {"Africa/Bamako", "Africa/Abidjan"}, {"Africa/Bangui", "Africa/Lagos"}, {"Africa/Banjul", "Africa/Abidjan"}, {"Africa/Blantyre", "Africa/Maputo"},
    {"Africa/Brazzaville", "Africa/Lagos"}, {"Africa/Bujumbura", "Africa/Maputo"}, {"Africa/Conakry", "Africa/Abidjan"}, {"Africa/Dakar", "Africa/Abidjan"},
    {"Africa/Dar_es_Salaam", "Africa/Nairobi"}, {"Africa/Djibouti", "Africa/Nairobi"}, {"Africa/Douala", "Africa/Lagos"}, {"Africa/Freetown", "Africa/Abidjan"},
    {"Africa/Gaborone", "Africa/Maputo"}, {"Africa/Harare", "Africa/Maputo"}, {"Africa/Kampala", "Africa/Nairobi"}, {"Africa/Kigali", "Africa/Maputo"},
    {"Africa/Kinshasa", "Africa/Lagos"}, {"Africa/Libreville", "Africa/Lagos"}, {"Africa/Lome", "Africa/Abidjan"}, {"Africa/Luanda", "Africa/Lagos"},
    {"Africa/Lubumbashi", "Africa/Maputo"}, {"Africa/Lusaka", "Africa/Maputo"}, {"Africa/Malabo", "Africa/Lagos"}, {"Africa/Maseru", "Africa/Johannesburg"},
    {"Africa/Mbabane", "Africa/Johannesburg"}, {"Africa/Mogadishu", "Africa/Nairobi"}, {"Africa/Niamey", "Africa/Lagos"}, {"Africa/Nouakchott", "Africa/Abidjan"},
    {"Africa/Ouagadougou", "Africa/Abidjan"}, {"Africa/Porto-Novo", "Africa/Lagos"}, {"Africa/Timbuktu", "Africa/Abidjan"}, {"America/Anguilla", "America/Puerto_Rico"},
    {"America/Antigua", "America/Puerto_Rico"}, {"America/Argentina/ComodRivadavia", "America/Argentina/Catamarca"}, {"America/Aruba", "America/Puerto_Rico"},
    {"America/Atikokan", "America/Panama"}, {"America/Atka", "America/Adak"}, {"America/Blanc-Sablon", "America/Puerto_Rico"},
    {"America/Buenos_Aires", "America/Argentina/Buenos_Aires"}, {"America/Catamarca", "America/Argentina/Catamarca"}, {"America/Cayman", "America/Panama"},
    {"America/Coral_Harbour", "America/Panama"}, {"America/Cordoba", "America/Argentina/Cordoba"}, {"America/Creston", "America/Phoenix"},
    {"America/Curacao", "America/Puerto_Rico"}, {"America/Dominica", "America/Puerto_Rico"}, {"America/Ensenada", "America/Tijuana"},
    {"America/Fort_Wayne", "America/Indiana/Indianapolis"}, {"America/Godthab", "America/Nuuk"}, {"America/Grenada", "America/Puerto_Rico"},
    {"America/Guadeloupe", "America/Puerto_Rico"}, {"America/Indianapolis", "America/Indiana/Indianapolis"}, {"America/Jujuy", "America/Argentina/Jujuy"},
    {"America/Knox_IN", "America/Indiana/Knox"}, {"America/Kralendijk", "America/Puerto_Rico"}, {"America/Louisville", "America/Kentucky/Louisville"},
    {"America/Lower_Princes", "America/Puerto_Rico"}, {"America/Marigot", "America/Puerto_Rico"}, {"America/Mendoza", "America/Argentina/Mendoza"},
    {"America/Montreal", "America/Toronto"}, {"America/Montserrat", "America/Puerto_Rico"}, {"America/Nassau", "America/Toronto"}, {"America/Nipigon", "America/Toronto"},
    {"America/Pangnirtung", "America/Iqaluit"}, {"America/Port_of_Spain", "America/Puerto_Rico"}, {"America/Porto_Acre", "America/Rio_Branco"},
    {"America/Rainy_River", "America/Winnipeg"}, {"America/Rosario", "America/Argentina/Cordoba"}, {"America/Santa_Isabel", "America/Tijuana"},
    {"America/Shiprock", "America/Denver"}, {"America/St_Barthelemy", "America/Puerto_Rico"}, {"America/St_Kitts", "America/Puerto_Rico"},
    {"America/St_Lucia", "America/Puerto_Rico"}, {"America/St_Thomas", "America/Puerto_Rico"}, {"America/St_Vincent", "America/Puerto_Rico"},
    {"America/Thunder_Bay", "America/Toronto"}, {"America/Tortola", "America/Puerto_Rico"}, {"America/Virgin", "America/Puerto_Rico"},
    {"America/Yellowknife", "America/Edmonton"}, {"Antarctica/DumontDUrville", "Pacific/Port_Moresby"}, {"Antarctica/McMurdo", "Pacific/Auckland"},
    {"Antarctica/South_Pole", "Pacific/Auckland"}, {"Antarctica/Syowa", "Asia/Riyadh"}, {"Arctic/Longyearbyen", "Europe/Berlin"}, {"Asia/Aden", "Asia/Riyadh"},
    {"Asia/Ashkhabad", "Asia/Ashgabat"}, {"Asia/Bahrain", "Asia/Qatar"}, {"Asia/Brunei", "Asia/Kuching"}, {"Asia/Calcutta", "Asia/Kolkata"},
    {"Asia/Choibalsan", "Asia/Ulaanbaatar"}, {"Asia/Chongqing", "Asia/Shanghai"}, {"Asia/Chungking", "Asia/Shanghai"}, {"Asia/Dacca", "Asia/Dhaka"},
    {"Asia/Harbin", "Asia/Shanghai"}, {"Asia/Istanbul", "Europe/Istanbul"}, {"Asia/Kashgar", "Asia/Urumqi"}, {"Asia/Katmandu", "Asia/Kathmandu"},
    {"Asia/Kuala_Lumpur", "Asia/Singapore"}, {"Asia/Kuwait", "Asia/Riyadh"}, {"Asia/Macao", "Asia/Macau"}, {"Asia/Muscat", "Asia/Dubai"},
    {"Asia/Phnom_Penh", "Asia/Bangkok"}, {"Asia/Rangoon", "Asia/Yangon"}, {"Asia/Saigon", "Asia/Ho_Chi_Minh"}, {"Asia/Tel_Aviv", "Asia/Jerusalem"},
    {"Asia/Thimbu", "Asia/Thimphu"}, {"Asia/Ujung_Pandang", "Asia/Makassar"}, {"Asia/Ulan_Bator", "Asia/Ulaanbaatar"}, {"Asia/Vientiane", "Asia/Bangkok"},
    {"Atlantic/Faeroe", "Atlantic/Faroe"}, {"Atlantic/Jan_Mayen", "Europe/Berlin"}, {"Atlantic/Reykjavik", "Africa/Abidjan"}, {"Atlantic/St_Helena", "Africa/Abidjan"},
    {"Australia/ACT", "Australia/Sydney"}, {"Australia/Canberra", "Australia/Sydney"}, {"Australia/Currie", "Australia/Hobart"}, {"Australia/LHI", "Australia/Lord_Howe"},
    {"Australia/NSW", "Australia/Sydney"}, {"Australia/North", "Australia/Darwin"}, {"Australia/Queensland", "Australia/Brisbane"},
    {"Australia/South", "Australia/Adelaide"}, {"Australia/Tasmania", "Australia/Hobart"}, {"Australia/Victoria", "Australia/Melbourne"},
    {"Australia/West", "Australia/Perth"}, {"Australia/Yancowinna", "Australia/Broken_Hill"}, {"Brazil/Acre", "America/Rio_Branco"},
    {"Brazil/DeNoronha", "America/Noronha"}, {"Brazil/East", "America/Sao_Paulo"}, {"Brazil/West", "America/Manaus"}, {"CET", "Europe/Brussels"},
    {"Canada/Atlantic", "America/Halifax"}, {"Canada/Central", "America/Winnipeg"}, {"Canada/Eastern", "America/Toronto"}, {"Canada/Mountain", "America/Edmonton"},
    {"Canada/Newfoundland", "America/St_Johns"}, {"Canada/Pacific", "America/Vancouver"}, {"Canada/Saskatchewan", "America/Regina"},
    {"Canada/Yukon", "America/Whitehorse"}, {"Chile/Continental", "America/Santiago"}, {"Chile/EasterIsland", "Pacific/Easter"}, {"Cuba", "America/Havana"},
    {"EET", "Europe/Athens"}, {"EST", "America/Panama"}, {"Egypt", "Africa/Cairo"}, {"Eire", "Europe/Dublin"}, {"Etc/GMT+0", "Etc/GMT"}, {"Etc/GMT-0", "Etc/GMT"},
    {"Etc/GMT0", "Etc/GMT"}, {"Etc/Greenwich", "Etc/GMT"}, {"Etc/UCT", "Etc/UTC"}, {"Etc/Universal", "Etc/UTC"}, {"Etc/Zulu", "Etc/UTC"},
    {"Europe/Amsterdam", "Europe/Brussels"}, {"Europe/Belfast", "Europe/London"}, {"Europe/Bratislava", "Europe/Prague"}, {"Europe/Busingen", "Europe/Zurich"},
    {"Europe/Copenhagen", "Europe/Berlin"}, {"Europe/Guernsey", "Europe/London"}, {"Europe/Isle_of_Man", "Europe/London"}, {"Europe/Jersey", "Europe/London"},
    {"Europe/Kiev", "Europe/Kyiv"}, {"Europe/Ljubljana", "Europe/Belgrade"}, {"Europe/Luxembourg", "Europe/Brussels"}, {"Europe/Mariehamn", "Europe/Helsinki"},
    {"Europe/Monaco", "Europe/Paris"}, {"Europe/Nicosia", "Asia/Nicosia"}, {"Europe/Oslo", "Europe/Berlin"}, {"Europe/Podgorica", "Europe/Belgrade"},
    {"Europe/San_Marino", "Europe/Rome"}, {"Europe/Sarajevo", "Europe/Belgrade"}, {"Europe/Skopje", "Europe/Belgrade"}, {"Europe/Stockholm", "Europe/Berlin"},
    {"Europe/Tiraspol", "Europe/Chisinau"}, {"Europe/Uzhgorod", "Europe/Kyiv"}, {"Europe/Vaduz", "Europe/Zurich"}, {"Europe/Vatican", "Europe/Rome"},
    {"Europe/Zagreb", "Europe/Belgrade"}, {"Europe/Zaporozhye", "Europe/Kyiv"}, {"GB", "Europe/London"}, {"GB-Eire", "Europe/London"}, {"GMT", "Etc/GMT"},
    {"GMT+0", "Etc/GMT"}, {"GMT-0", "Etc/GMT"}, {"GMT0", "Etc/GMT"}, {"Greenwich", "Etc/GMT"}, {"HST", "Pacific/Honolulu"}, {"Hongkong", "Asia/Hong_Kong"},
    {"Iceland", "Africa/Abidjan"}, {"Indian/Antananarivo", "Africa/Nairobi"}, {"Indian/Christmas", "Asia/Bangkok"}, {"Indian/Cocos", "Asia/Yangon"},
    {"Indian/Comoro", "Africa/Nairobi"}, {"Indian/Kerguelen", "Indian/Maldives"}, {"Indian/Mahe", "Asia/Dubai"}, {"Indian/Mayotte", "Africa/Nairobi"},
    {"Indian/Reunion", "Asia/Dubai"}, {"Iran", "Asia/Tehran"}, {"Israel", "Asia/Jerusalem"}, {"Jamaica", "America/Jamaica"}, {"Japan", "Asia/Tokyo"},
    {"Kwajalein", "Pacific/Kwajalein"}, {"Libya", "Africa/Tripoli"}, {"MET", "Europe/Brussels"}, {"MST", "America/Phoenix"}, {"Mexico/BajaNorte", "America/Tijuana"},
    {"Mexico/BajaSur", "America/Mazatlan"}, {"Mexico/General", "America/Mexico_City"}, {"NZ", "Pacific/Auckland"}, {"NZ-CHAT", "Pacific/Chatham"},
    {"Navajo", "America/Denver"}, {"PRC", "Asia/Shanghai"}, {"Pacific/Chuuk", "Pacific/Port_Moresby"}, {"Pacific/Enderbury", "Pacific/Kanton"},
    {"Pacific/Funafuti", "Pacific/Tarawa"}, {"Pacific/Johnston", "Pacific/Honolulu"}, {"Pacific/Majuro", "Pacific/Tarawa"}, {"Pacific/Midway", "Pacific/Pago_Pago"},
    {"Pacific/Pohnpei", "Pacific/Guadalcanal"}, {"Pacific/Ponape", "Pacific/Guadalcanal"}, {"Pacific/Saipan", "Pacific/Guam"}, {"Pacific/Samoa", "Pacific/Pago_Pago"},
    {"Pacific/Truk", "Pacific/Port_Moresby"}, {"Pacific/Wake", "Pacific/Tarawa"}, {"Pacific/Wallis", "Pacific/Tarawa"}, {"Pacific/Yap", "Pacific/Port_Moresby"},
    {"Poland", "Europe/Warsaw"}, {"Portugal", "Europe/Lisbon"}, {"ROC", "Asia/Taipei"}, {"ROK", "Asia/Seoul"}, {"Singapore", "Asia/Singapore"},
    {"Turkey", "Europe/Istanbul"}, {"UCT", "Etc/UTC"}, {"US/Alaska", "America/Anchorage"}, {"US/Aleutian", "America/Adak"}, {"US/Arizona", "America/Phoenix"},
    {"US/Central", "America/Chicago"}, {"US/East-Indiana", "America/Indiana/Indianapolis"}, {"US/Eastern", "America/New_York"}, {"US/Hawaii", "Pacific/Honolulu"},
    {"US/Indiana-Starke", "America/Indiana/Knox"}, {"US/Michigan", "America/Detroit"}, {"US/Mountain", "America/Denver"}, {"US/Pacific", "America/Los_Angeles"},
    {"US/Samoa", "Pacific/Pago_Pago"}, {"UTC", "Etc/UTC"}, {"Universal", "Etc/UTC"}, {"W-SU", "Europe/Moscow"}, {"WET", "Europe/Lisbon"}, {"Zulu", "Etc/UTC"},
};
static bool human_offset(const char *s, Posix *p) { // UTC+3, GMT-05:30, (UTC+01:00) …, (UTC) …
    bool inside = *s == '(';
    s += inside;
    if (!str_istarts(s, "UTC") && !str_istarts(s, "GMT")) return false;
    s += 3;
    if (inside && *s == ')') { *p = (Posix){.set = true, .std_name = "UTC"}; return true; }
    if (*s != '+' && *s != '-') return false;
    const char *d = s + 1;
    int n = (int)strspn(d, "0123456789"), v = atoi(n && n <= 4 ? d : "x"), h = n > 2 ? v / 100 : v, m = n > 2 ? v % 100 : 0;
    if (!n || n > 4) return false;
    if ((d[n] == ':' || d[n] == '.') && n <= 2) m = atoi(d + n + 1);
    if (h > 14 || m < 0 || m > 59) return false;
    *p = (Posix){.set = true, .std = (*s == '-' ? -1 : 1) * (h * 3600 + m * 60)};
    snprintf(p->std_name, sizeof p->std_name, "%c%02u%02u", *s, (unsigned)h % 24, (unsigned)m % 60);
    return true;
}

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static Zone *known;
static Zone *lookup(const char *name) { // under the lock
    Zone *z;
    int count = 0;
    for (z = known; z; z = z->next, count++) if (!strcmp(z->name, name)) return z;
    if (count > 2000) return NULL; // more names than there are zones: somebody is playing
    z = good_name(name) ? zone_read(name) : NULL;
    if (!z) {
        Posix p;
        if (!human_offset(name, &p) && !(strpbrk(name, "0123456789") && px_parse(name, &p))) return NULL;
        z = xcalloc(1, sizeof *z);
        z->rule = p;
    }
    z->name = xstrdup(name);
    z->next = known;
    known = z;
    return z;
}
static Zone *resolve(const char *name) {
    Zone *z = lookup(name);
    if (z && z->n + z->types) return z;
    const char *s = name;
    if (*s == '(') { const char *c = strstr(s, ") "); if (c) s = c + 2; } // (UTC+01:00) Amsterdam, …
    for (int i = 0; i < COUNT(windows); i++) if (str_ieq(s, windows[i][0])) { Zone *w = lookup(windows[i][1]); if (w) return w; }
    if (z) return z;
    for (int way = 0; way < 2; way++) for (int i = 0; i < COUNT(renamed); i++) if (!strcmp(name, renamed[i][way])) { Zone *w = lookup(renamed[i][!way]); if (w && w->n + w->types) return w; }
    // /mozilla.org/20050126_1/Europe/Berlin, tzone://Microsoft/Utc
    for (const char *c = strchr(name, '/'); c; c = strchr(c + 1, '/')) if (strchr(c + 1, '/') || str_ieq(c + 1, "UTC")) if ((z = lookup(strchr(c + 1, '/') ? c + 1 : "UTC"))) return z;
    // The daylight name of a Windows zone, and names in quotes
    size_t n = strlen(name);
    char t[80];
    if (n > 2 && n < 70 && name[0] == '"' && name[n - 1] == '"') { snprintf(t, sizeof t, "%.*s", (int)n - 2, name + 1); return resolve(t); }
    const char *day = strcasestr(name, " Daylight Time");
    if (!day) day = strcasestr(name, " Summer Time");
    if (n > 3 && n < 70 && name[n - 1] >= '1' && name[n - 1] <= '9' && name[n - 2] == ' ') { snprintf(t, sizeof t, "%.*s", (int)n - 2, name); return resolve(t); } // Outlook's second copy
    if (day && n < 70) { snprintf(t, sizeof t, "%.*s Standard Time", (int)(day - name), name); return resolve(t); }
    return NULL;
}
static const Zone *local_zone(void) {
    static Zone *local, *file; // file: what /etc/localtime said, kept while TZ says something else
    static struct stat was;
    static double checked;
    double now = now_s();
    if (local && (boxed || now - checked < 5)) return local;
    checked = now;
    const char *e = getenv("TZ");
    if (e && *e) {
        if (*e == ':') e++;
        if (*e != '/') { Zone *z = lookup(*e ? e : "UTC"); if (z) return local = z; }
    }
    const char *path = e && *e == '/' ? e : "/etc/localtime";
    struct stat st = {0};
    if (!stat(path, &st) && file && st.st_ino == was.st_ino && st.st_dev == was.st_dev && st.st_mtime == was.st_mtime) return local = file;
    was = st;
    Map m = map_file(path);
    Zone *z = m.p ? zone_parse(m.p, m.n) : NULL;
    unmap(m);
    if (!z) { z = xcalloc(1, sizeof *z); z->rule = (Posix){.set = true, .std_name = "UTC"}; }
    // Its name, for writing events: from where the link points
    char real[4096];
    const char *at = realpath(path, real) ? strstr(real, "/zoneinfo/") : NULL;
    z->name = xstrdup(at ? at + 10 : "");
    if (str_starts(z->name, "posix/")) memmove(z->name, z->name + 6, strlen(z->name) - 5);
    if (file && !strcmp(file->name, z->name) && file->n == z->n) return local = file; // the same again; the few bytes stay
    z->next = NULL;
    return local = file = z;
}
const Zone *zone_find(const char *name) {
    pthread_mutex_lock(&lock);
    const Zone *z = name && *name ? resolve(name) : local_zone();
    pthread_mutex_unlock(&lock);
    return z;
}
const char *zone_name_sure(const char *name) {
    const Zone *z = zone_find(name);
    return z && z->n + z->types && *z->name ? z->name : NULL;
}

static void read_all(const char *top, const char *in, int depth) {
    char path[4096], name[200];
    snprintf(path, sizeof path, "%s/%s", top, in);
    DIR *d = depth < 4 ? opendir(path) : NULL;
    for (struct dirent *e; d && (e = readdir(d));) {
        if (e->d_name[0] < 'A' || snprintf(name, sizeof name, "%s%s%s", in, *in ? "/" : "", e->d_name) >= (int)sizeof name || str_eq(name, "posix") || str_eq(name, "right")) continue;
        struct stat st;
        snprintf(path, sizeof path, "%s/%s", top, name);
        if (e->d_type != DT_REG && !stat(path, &st) && S_ISDIR(st.st_mode)) read_all(top, name, depth + 1);
        else if (!strchr(name, '.')) lookup(name);
    }
    if (d) closedir(d);
}
void zone_box_init(void) {
    const char **unused;
    zone_list(&unused);
    for (const char *const *d = zone_dirs(); *d && !known; d++) read_all(*d, "", 0);
    local_zone();
    boxed = true;
}

// ── Offsets ─────────────────────────────────────────────────────
int zone_offset(const Zone *z, i64 t, bool *dst, const char **abbr) {
    const Type *ty;
    if (z->rule.set && (!z->n || t >= z->at[z->n - 1])) {
        bool d = px_is_dst(&z->rule, t);
        if (dst) *dst = d;
        if (abbr) *abbr = d ? z->rule.dst_name : z->rule.std_name;
        return d ? z->rule.dst : z->rule.std;
    }
    if (!z->n || t < z->at[0]) ty = z->types ? &z->t[0] : NULL;
    else {
        int lo = 0, hi = z->n; // the last change not after t
        while (hi - lo > 1) { int mid = (lo + hi) / 2; if (z->at[mid] <= t) lo = mid; else hi = mid; }
        ty = &z->t[z->type[lo]];
    }
    if (dst) *dst = ty && ty->dst;
    if (abbr) *abbr = ty ? ty->abbr : "UTC";
    return ty ? ty->off : 0;
}
bool zone_change(const Zone *z, i64 after, i64 *at) {
    for (int i = 0; i < z->n; i++)
        if (z->at[i] > after && zone_offset(z, z->at[i], NULL, NULL) != zone_offset(z, z->at[i] - 1, NULL, NULL)) { *at = z->at[i]; return true; }
    if (!z->rule.set || !z->rule.has_dst) return false;
    if (z->n) after = MAX(after, z->at[z->n - 1]);
    for (int y = year_of(after) - 1, last = y + 3; y <= last; y++) {
        i64 a = turn_at(&z->rule.start, y) - z->rule.std, b = turn_at(&z->rule.end, y) - z->rule.dst;
        if (MIN(a, b) > after) { *at = MIN(a, b); return true; }
        if (MAX(a, b) > after) { *at = MAX(a, b); return true; }
    }
    return false;
}
i64 zone_wall(const Zone *z, i64 wall) {
    int before = zone_offset(z, wall - 86400, NULL, NULL), after = zone_offset(z, wall + 86400, NULL, NULL);
    int near = zone_offset(z, wall - before, NULL, NULL); // two changes within two days have happened
    i64 best = INT64_MAX;
    int off[3] = {before, near, after};
    for (int i = 0; i < 3; i++) if (zone_offset(z, wall - off[i], NULL, NULL) == off[i]) best = MIN(best, wall - off[i]); // twice: the first
    return best != INT64_MAX ? best : wall - before; // never: as if the clock had not been put forward
}
i64 zone_to_utc(const char *zone, int y, int mo, int d, int h, int mi, int s) {
    const Zone *z = zone_find(zone);
    if (!z) z = zone_find(NULL);
    i64 m = (i64)y * 12 + mo - 1; // months and days beyond their range roll over
    return zone_wall(z, (civil_days(floor_div(m, 12), (int)(m - floor_div(m, 12) * 12) + 1, 1) + d - 1) * 86400 + (i64)h * 3600 + (i64)mi * 60 + s);
}
void zone_from_utc(const char *zone, i64 t, int out[6]) {
    const Zone *z = zone_find(zone);
    if (!z) z = zone_find(NULL);
    t = CLAMP(t, -62000000000, 253402300799);
    t += zone_offset(z, t, NULL, NULL);
    i64 day = floor_div(t, 86400);
    int sec = (int)(t - day * 86400);
    civil_from(day, &out[0], &out[1], &out[2]);
    out[3] = sec / 3600; out[4] = sec / 60 % 60; out[5] = sec % 60;
}

// ── A zone by what its clocks do ────────────────────────────────
static bool names_city(const char *text, const char *zone) { // "(UTC+01:00) Amsterdam, Berlin, Bern, Rom, …" names Europe/Berlin
    const char *slash = strrchr(zone, '/');
    char city[64];
    if (!text || !slash || str_starts(zone, "Etc/")) return false;
    snprintf(city, sizeof city, "%s", slash + 1);
    for (char *c = city; *c; c++) if (*c == '_') *c = ' ';
    #define LETTER(c) (((c) | 32) >= 'a' && ((c) | 32) <= 'z') || (u8)(c) >= 0x80
    for (const char *s = text; (s = strcasestr(s, city)); s++) if (!(s > text && (LETTER(s[-1]))) && !(LETTER(s[strlen(city)]))) return true;
    #undef LETTER
    return false;
}
static int same_steps(const Zone *z, const ZoneStep *s, int n, i64 from, i64 to) { // 0: no, 1: but for the hour of a change, 2: to the second
    int k = 0, same = 2;
    for (i64 t = from + 43200; t < to; t += 86400) {
        while (k + 1 < n && s[k + 1].at <= t) k++;
        if (zone_offset(z, t, NULL, NULL) != s[k].off) return 0;
    }
    for (k = 1; k < n; k++) if (s[k].at > from && s[k].at < to && (zone_offset(z, s[k].at, NULL, NULL) != s[k].off || zone_offset(z, s[k].at - 1, NULL, NULL) != s[k - 1].off)) same = 1;
    return same;
}
const char *zone_like(const char *text, const ZoneStep *s, int n, i64 from, i64 to) {
    const char **all, *near = NULL;
    const int m = COUNT(windows) + zone_list(&all);
    for (int named = 1; named >= 0; named--) // first those that the text names, then ours, then the great ones, then all there are
        for (int i = -1; i < m; i++) {
            const char *name = i < 0 ? "" : i < COUNT(windows) ? windows[i][1] : all[i - COUNT(windows)];
            if (named && !names_city(text, name)) continue;
            const Zone *z = zone_find(name);
            if (!z || !(z->n + z->types) || !*z->name) continue;
            int same = same_steps(z, s, n, from, to);
            if (same == 2) return z->name;
            if (same && !near) near = z->name;
        }
    return near;
}
static i64 year_begins(int y) { return civil_days(y, 1, 1) * 86400; }
const char *zone_fixed(int off) {
    char name[16];
    if (off && off % 3600 == 0 && off >= -12 * 3600 && off <= 14 * 3600) snprintf(name, sizeof name, "Etc/GMT%+d", -off / 3600); // counted westward
    else snprintf(name, sizeof name, "UTC");
    const char *z = zone_name_sure(name);
    if (off && off % 3600) { int y = year_of(time(NULL)); z = zone_like(NULL, &(ZoneStep){INT64_MIN, off}, 1, year_begins(y), year_begins(y + 1)); }
    return z ? z : "UTC";
}
const char *zone_name_of(const char *name) {
    const Zone *z = zone_find(name);
    if (!z || z->n + z->types) return z && *z->name ? z->name : NULL;
    // Only an offset is understood, or a rule. The city beside it knows when its clocks change
    const char **all;
    const int y = year_of(time(NULL)), n = zone_list(&all), std = z->rule.std;
    for (int i = 0; i < n && !z->rule.has_dst; i++) {
        const Zone *c = names_city(name, all[i]) ? zone_find(all[i]) : NULL;
        if (c && c->n + c->types && MIN(zone_offset(c, year_begins(y), NULL, NULL), zone_offset(c, year_begins(y) + 182 * 86400, NULL, NULL)) == std) return c->name;
    }
    ZoneStep s[8] = {{INT64_MIN, zone_offset(z, year_begins(y), NULL, NULL)}};
    int k = 1;
    for (i64 at = year_begins(y); k < COUNT(s) && zone_change(z, at, &at); k++) s[k] = (ZoneStep){at, zone_offset(z, at, NULL, NULL)};
    const char *like = z->rule.has_dst ? zone_like(name, s, k, year_begins(y), year_begins(y + 1)) : NULL;
    return like ? like : zone_fixed(std);
}

// ── VTIMEZONE ───────────────────────────────────────────────────
static void put_line(Buf *out, const char *fmt, ...) PRINTF(2, 3);
static void put_line(Buf *out, const char *fmt, ...) {
    char t[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(t, sizeof t, fmt, ap);
    va_end(ap);
    ics_line_write(t, strlen(t), out);
}
static void put_change(Buf *out, bool dst, i64 wall, int from, int to, const char *abbr, const char *rule) {
    int y, m, d, s = (int)(wall - floor_div(wall, 86400) * 86400);
    civil_from(floor_div(wall, 86400), &y, &m, &d);
    put_line(out, "BEGIN:%s", dst ? "DAYLIGHT" : "STANDARD");
    put_line(out, "DTSTART:%04d%02d%02dT%02d%02d%02d", y, m, d, s / 3600, s / 60 % 60, s % 60);
    if (rule) put_line(out, "RRULE:%s", rule);
    for (int i = 0; i < 2; i++) {
        int v = i ? to : from, a = abs(v);
        char sec[4] = "";
        if (a % 60) snprintf(sec, sizeof sec, "%02d", a % 60);
        put_line(out, "%s:%c%02d%02d%s", i ? "TZOFFSETTO" : "TZOFFSETFROM", v < 0 ? '-' : '+', a / 3600, a / 60 % 60, sec);
    }
    if (abbr && *abbr) put_line(out, "TZNAME:%s", abbr);
    put_line(out, "END:%s", dst ? "DAYLIGHT" : "STANDARD");
}
static bool turn_rule(const Turn *t, char out[80]) {
    static const char *const days[] = {"SU", "MO", "TU", "WE", "TH", "FR", "SA"};
    if (t->kind != 'M' || t->time < 0 || t->time >= 86400) return false;
    snprintf(out, 80, "FREQ=YEARLY;BYMONTH=%d;BYDAY=%d%s", t->m, t->w == 5 ? -1 : t->w, days[t->d]);
    return true;
}
void zone_vtimezone(const Zone *z, const char *tzid, i64 from, Buf *out) {
    Buf id = {0};
    buf_str(&id, "TZID:");
    ics_line_escape(tzid, &id);
    put_line(out, "BEGIN:VTIMEZONE");
    ics_line_write(id.p, id.n, out);
    buf_free(&id);
    // From the change before the first event on: each change, until the yearly rule holds
    const Posix *r = &z->rule;
    char a[80], b[80];
    bool yearly = r->set && r->has_dst && turn_rule(&r->start, a) && turn_rule(&r->end, b);
    i64 at, begin = from, stop = from + 20 * 366 * 86400ll;
    for (i64 back = 400 * 86400ll; back < 40000 * 86400ll; back *= 4) { i64 t = from - back; if (zone_change(z, t, &at) && at <= from) { begin = at - 1; break; } }
    for (i64 t = begin; zone_change(z, t, &at) && at <= from; t = at) begin = at - 1;
    bool dst;
    const char *abbr;
    int count = 0, was = zone_offset(z, begin, &dst, &abbr);
    i64 t = begin;
    if (!zone_change(z, begin, &at) || at > from) put_change(out, dst, begin + was, was, was, abbr, NULL), count++; // nothing changed since long ago
    while (count < 100 && zone_change(z, t, &at) && at < stop) {
        bool ruled = yearly && (!z->n || at > z->at[z->n - 1]);
        if (yearly && !ruled) { // the file may list years that follow the rule anyway
            ruled = true;
            for (i64 u = at - 86400; ruled && u < z->at[z->n - 1] + 86400; u += 5 * 86400) ruled = (px_is_dst(r, u) ? r->dst : r->std) == zone_offset(z, u, NULL, NULL);
        }
        if (ruled) {
            for (int i = 0; i < 2 && zone_change(z, t, &at); i++, t = at) {
                int before = zone_offset(z, at - 1, NULL, NULL), after = zone_offset(z, at, &dst, &abbr);
                put_change(out, dst, at + before, before, after, abbr, dst ? a : b);
            }
            break;
        }
        int before = zone_offset(z, at - 1, NULL, NULL), after = zone_offset(z, at, &dst, &abbr);
        put_change(out, dst, at + before, before, after, abbr, NULL);
        count++;
        t = at;
    }
    put_line(out, "END:VTIMEZONE");
}

// ── The list to choose from ─────────────────────────────────────
static int by_name(const void *a, const void *b) { return strcmp(*(const char *const *)a, *(const char *const *)b); }
int zone_list(const char ***out) {
    static Vec(const char *) list;
    pthread_mutex_lock(&lock);
    if (!list.n) {
        Buf b = {0};
        char path[4096];
        for (const char *const *d = zone_dirs(); *d && !b.n; d++) {
            snprintf(path, sizeof path, "%s/zone.tab", *d);
            read_file(path, &b);
        }
        for (char *s = b.p; s && *s;) { // country, place, name, remark
            size_t n = strcspn(s, "\n");
            char *a = memchr(s, '\t', n), *c = a ? memchr(a + 1, '\t', n - (size_t)(a + 1 - s)) : NULL;
            if (*s != '#' && c) {
                size_t k = strcspn(c + 1, "\t\n");
                char *name = xstrndup(c + 1, k);
                if (good_name(name)) vec_push(&list, name);
                else free(name);
            }
            s += n + (s[n] == '\n');
        }
        buf_free(&b);
        vec_push(&list, "UTC");
        qsort(list.v, (size_t)list.n, sizeof *list.v, by_name);
    }
    pthread_mutex_unlock(&lock);
    *out = list.v;
    return list.n;
}
