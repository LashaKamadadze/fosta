// An ordinary letter out of what outlook_tnef.c and outlook_msg.c have read: its head, its words, its files, and the meeting or the person that it is about.
#include "pim/outlook.h"
#include "pim/ics_line.h"
#include "pim/mime_code.h"
#include "sys/box.h"
#include <sys/mman.h>
#include <unistd.h>

// ── Properties ──────────────────────────────────────────────────
static Item *item_made(Outlook *o) {
    Item *it = arena_alloc(&o->mem, sizeof *it);
    vec_push(&o->all, it);
    return it;
}
Item *item_new(Outlook *o) { return o->all.n < OUTLOOK_ITEMS ? item_made(o) : NULL; }
void item_prop(Item *it, PropSet set, u32 id, u32 type, const void *p, size_t n) {
    if (!n || !p || set == SET_OTHER) return;
    if (it->props.n >= 5000) it->cut = true; else vec_push(&it->props, ((Prop){set, id, (u16)type, p, n}));
}
const Prop *item_find(const Item *it, PropSet set, u32 id) {
    for (int i = 0; it && i < it->props.n; i++) if (it->props.v[i].id == id && it->props.v[i].set == set) return &it->props.v[i];
    return NULL;
}
PropSet prop_set(const u8 g[16]) {
    static const u8 rest[8] = {0xC0, 0, 0, 0, 0, 0, 0, 0x46}, meeting[16] = {0x90, 0xDA, 0xD8, 0x6E, 0x0B, 0x45, 0x1B, 0x10, 0x98, 0xDA, 0, 0xAA, 0, 0x3F, 0x13, 0x05};
    if (!memcmp(g, meeting, 16)) return SET_MEETING;
    if (memcmp(g + 8, rest, 8) || le32(g + 4)) return SET_OTHER;
    switch (le32(g)) { case 0x00062002: return SET_APPOINTMENT; case 0x00062008: return SET_COMMON; case 0x00062004: return SET_ADDRESS; default: return SET_OTHER; }
}
static void no_zeros(Buf *b) { size_t k = 0; for (size_t i = 0; i < b->n; i++) if (b->p[i]) b->p[k++] = b->p[i]; b->n = k; if (b->p) b->p[k] = 0; } // what stands behind one would not be seen
static const char *text_of(Outlook *o, const Item *it, PropSet set, u32 id) { // as UTF-8; NULL: it has none, or an empty one
    const Prop *p = item_find(it, set, id);
    if (!p || (p->type != 0x1E && p->type != 0x1F)) return NULL;
    Buf b = {0};
    char name[24];
    size_t n = p->n;
    if (p->type == 0x1F) { while (n >= 2 && !le16(p->p + n - 2)) n -= 2; charset_to_utf8("utf-16le", p->p, n & ~(size_t)1, &b); }
    else {
        while (n && !p->p[n - 1]) n--;
        const int cp = it->codepage;
        if (cp >= 28591 && cp <= 28606) snprintf(name, sizeof name, "iso-8859-%d", cp - 28590); else snprintf(name, sizeof name, cp && cp != 65001 ? "cp%d" : "utf-8", cp);
        charset_to_utf8(name, p->p, n, &b);
    }
    no_zeros(&b);
    const char *s = b.n ? arena_strndup(&o->mem, b.p, b.n) : NULL;
    buf_free(&b);
    return s;
}
static const char *said(Outlook *o, const Item *it, u32 id) { return text_of(o, it, SET_PLAIN, id); }
static bool number_of(const Item *it, PropSet set, u32 id, i64 *v) {
    const Prop *p = item_find(it, set, id);
    const u32 t = p ? p->type : 0;
    if (!p || p->n < 2) return false;
    *v = t == 0x02 ? (i16)le16(p->p) : t == 0x0B ? !!le16(p->p) : t == 0x03 && p->n >= 4 ? (i32)le32(p->p) : t == 0x40 && p->n >= 8 ? (i64)MIN(le64(p->p), (u64)INT64_MAX) : INT64_MIN;
    return *v != INT64_MIN;
}
static i64 time_of(const Item *it, PropSet set, u32 id) { // seconds since 1970, 0: none
    i64 v;
    const Prop *p = item_find(it, set, id);
    return p && p->type == 0x40 && number_of(it, set, id, &v) ? CLAMP(v / 10000000 - 11644473600, -11000000000, 250000000000) : 0;
}
static bool is_set(const Item *it, PropSet set, u32 id) { i64 v; return number_of(it, set, id, &v) && v; }

// ── People ──────────────────────────────────────────────────────
static const char *address_of(Outlook *o, const Item *it, u32 smtp, u32 kind, u32 address) { // NULL: it has none of the ordinary kind
    const char *a = said(o, it, smtp), *k = said(o, it, kind), *b = said(o, it, address);
    if (a && strchr(a, '@')) return a;
    return b && strchr(b, '@') && !(k && str_ieq(k, "EX")) ? b : NULL;
}
static const char *within(Outlook *o, const char *ex) { // somebody of his own company, by the name that he has there: "/o=…/cn=Recipients/cn=petra". That is no address, and shows as one that cannot be one
    const char *last = ex ? strrchr(ex, '=') : NULL;
    Buf b = {0};
    for (const char *s = last ? last + 1 : ex; s && *s && b.n < 60; s++) if ((*s >= '0' && *s <= '9') || ((*s | 32) >= 'a' && (*s | 32) <= 'z') || strchr("-_.", *s)) buf_ch(&b, *s >= 'A' && *s <= 'Z' ? (char)(*s + 32) : *s);
    const char *s = arena_printf(&o->mem, "%s@exchange.invalid", b.n ? b.p : "unknown");
    buf_free(&b);
    return s;
}
static bool sender_of(Outlook *o, const Item *it, bool behind, Addr *a) { // behind: for whom it was sent, who is the organiser
    const u32 ids[2][4] = {{0x5D01, 0x0C1E, 0x0C1F, 0x0C1A}, {0x5D02, 0x0064, 0x0065, 0x0042}};
    const u32 *id = ids[behind];
    const char *mail = address_of(o, it, id[0], id[1], id[2]), *name = said(o, it, id[3]);
    if (!mail && !name && !said(o, it, id[2])) return false;
    *a = (Addr){(char *)(name ? name : ""), (char *)(mail ? mail : within(o, said(o, it, id[2])))};
    return true;
}
static void people_of(Outlook *o, const Item *it, Addrs *to, Addrs *cc, Addrs *bcc) {
    for (int i = 0; i < it->people.n; i++) {
        const Item *who = it->people.v[i];
        i64 kind = 1;
        number_of(who, SET_PLAIN, 0x0C15, &kind);
        const char *mail = address_of(o, who, 0x39FE, 0x3002, 0x3003), *name = said(o, who, 0x3001);
        if (!mail && !name) continue;
        Addrs *list = (kind & 15) == 2 ? cc : (kind & 15) == 3 ? bcc : to;
        vec_push(list, ((Addr){(char *)(name ? name : ""), (char *)(mail ? mail : within(o, said(o, who, 0x3003)))}));
    }
}

// ── A meeting ───────────────────────────────────────────────────
typedef struct { int bias, standard, daylight; const u8 *to_standard, *to_daylight; } Clock; // minutes; when it changes, as SYSTEMTIME: year, month, day of the week, which one, hour, minute
static bool clock_of(Outlook *o, const Item *it, Clock *c, const char **name) {
    const Prop *def = item_find(it, SET_APPOINTMENT, 0x8260), *old = item_find(it, SET_APPOINTMENT, 0x8233);
    if (!def) def = item_find(it, SET_APPOINTMENT, 0x825E);
    *name = "Customized Time Zone";
    const u8 *rule = NULL;
    if (def && def->n >= 8) { // its name, and one rule for each time that the law was changed; the one in force is marked
        const size_t head = 4 + (size_t)le16(def->p + 2), letters = le16(def->p + 6);
        if (head <= def->n && 8 + 2 * letters <= def->n) {
            Buf b = {0};
            charset_to_utf8("utf-16le", def->p + 8, 2 * letters, &b);
            if (b.n && *b.p) *name = arena_strndup(&o->mem, b.p, strcspn(b.p, "\r\n\":;,"));
            buf_free(&b);
        }
        const size_t rules = head >= 2 && head <= def->n ? le16(def->p + head - 2) : 0;
        for (size_t i = 0; i < rules && head + 66 * (i + 1) <= def->n; i++) if (!rule || le16(def->p + head + 66 * i + 4) & 2) rule = def->p + head + 66 * i;
    }
    if (rule) *c = (Clock){(int)le32(rule + 22), (int)le32(rule + 26), (int)le32(rule + 30), rule + 34, rule + 50};
    else if (old && old->n >= 48) *c = (Clock){(int)le32(old->p), (int)le32(old->p + 4), (int)le32(old->p + 8), old->p + 14, old->p + 32};
    else return false;
    return abs(c->bias) <= 1000 && abs(c->standard) <= 200 && abs(c->daylight) <= 200;
}
static i64 turn_of(const u8 *t, int year) { // by the clock before it, in seconds as if UTC
    const int month = CLAMP((int)le16(t + 2), 1, 12), day = (int)le16(t + 4) % 7, nth = CLAMP((int)le16(t + 6), 1, 5);
    const i64 first = civil_days(year, month, 1);
    i64 d = first + (day - civil_weekday(first) + 7) % 7 + 7 * (nth - 1);
    while (d >= first + month_days(year, month)) d -= 7;
    return d * 86400 + (i64)le16(t + 8) * 3600 + (i64)le16(t + 10) * 60;
}
static bool changes(const Clock *c) { return le16(c->to_standard + 2) && le16(c->to_daylight + 2); }
static i64 wall_of(const Clock *c, i64 t) { // what that clock shows
    const i64 standard = -60 * (i64)(c->bias + c->standard), daylight = -60 * (i64)(c->bias + c->daylight);
    if (!changes(c)) return t + standard;
    int y, m, d;
    civil_from(floor_div(t + standard, 86400), &y, &m, &d);
    const i64 on = turn_of(c->to_daylight, y) - standard, off = turn_of(c->to_standard, y) - daylight;
    return t + ((on < off ? t >= on && t < off : t >= on || t < off) ? daylight : standard);
}
static void line(Buf *out, const char *name, const char *value) { // "NAME:" and a text
    Buf b = {0};
    if (!value || !*value) return;
    buf_fmt(&b, "%s:", name);
    ics_line_escape(value, &b);
    ics_line_write(b.p, b.n, out);
    buf_free(&b);
}
static void moment(Buf *out, const char *name, i64 t, const char *zone, bool day) { // zone NULL: t is UTC, else what the clock shows there
    int y, m, d;
    const i64 days = floor_div(t, 86400), s = t - days * 86400;
    civil_from(days, &y, &m, &d);
    Buf b = {0};
    buf_str(&b, name);
    if (day) buf_str(&b, ";VALUE=DATE");
    else if (zone) { buf_str(&b, ";TZID="); ics_line_param_value(zone, &b); }
    buf_fmt(&b, ":%04d%02d%02d", CLAMP(y, 0, 9999), m, d);
    if (!day) buf_fmt(&b, "T%02d%02d%02d%s", (int)(s / 3600), (int)(s / 60 % 60), (int)(s % 60), zone ? "" : "Z");
    ics_line_write(b.p, b.n, out);
    buf_free(&b);
}
static void person(Buf *out, const char *role, const Addr *a) {
    Buf b = {0};
    buf_str(&b, role);
    if (a->name && *a->name) { buf_str(&b, ";CN="); ics_line_param_value(a->name, &b); }
    buf_str(&b, ":mailto:");
    for (const char *s = a->email; *s; s++) if ((u8)*s > 32) buf_ch(&b, *s);
    ics_line_write(b.p, b.n, out);
    buf_free(&b);
}
static void half_year(Buf *out, const char *kind, const u8 *turn, int from, int to, bool yearly) {
    static const char *const days[] = {"SU", "MO", "TU", "WE", "TH", "FR", "SA"};
    const int nth = CLAMP((int)le16(turn + 6), 1, 5), a = abs(from), b = abs(to);
    buf_fmt(out, "BEGIN:%s\r\nDTSTART:16010101T%02u%02u00\r\nTZOFFSETFROM:%c%02d%02d\r\nTZOFFSETTO:%c%02d%02d\r\n", kind, yearly ? le16(turn + 8) % 24 : 0, yearly ? le16(turn + 10) % 60 : 0, from < 0 ? '-' : '+', a / 60, a % 60, to < 0 ? '-' : '+', b / 60, b % 60);
    if (yearly) buf_fmt(out, "RRULE:FREQ=YEARLY;BYDAY=%d%s;BYMONTH=%d\r\n", nth == 5 ? -1 : nth, days[le16(turn + 4) % 7], CLAMP((int)le16(turn + 2), 1, 12));
    buf_fmt(out, "END:%s\r\n", kind);
}
static void zone_out(Buf *out, const Clock *c, const char *name) {
    const int standard = -(c->bias + c->standard), daylight = -(c->bias + c->daylight);
    buf_str(out, "BEGIN:VTIMEZONE\r\n");
    line(out, "TZID", name);
    half_year(out, "STANDARD", c->to_standard, changes(c) ? daylight : standard, standard, changes(c));
    if (changes(c)) half_year(out, "DAYLIGHT", c->to_daylight, standard, daylight, true);
    buf_str(out, "END:VTIMEZONE\r\n");
}
// AppointmentRecurrencePattern ([MS-OXOCAL] 2.2.1.44.5): the rule, the days that are out, and those that are not like the others. Its times are minutes since 1601, by the clock of its zone
typedef struct { const u8 *p, *end; bool bad; } Rd;
static u32 rd(Rd *r, int bytes) {
    if (r->end - r->p < bytes) { r->bad = true, r->p = r->end; return 0; }
    const u32 v = bytes == 2 ? le16(r->p) : le32(r->p);
    r->p += bytes;
    return v;
}
static void block(Rd *r) { const u32 n = rd(r, 4); if (r->end - r->p < (i64)n) r->bad = true; else r->p += n; } // of no use to anybody, with its length before it
#define MINUTE(v) ((i64)(v) * 60 - 11644473600) // seconds since 1970, by that clock
typedef struct { i64 start, end, was; char *title, *place; } Day;
typedef struct { Buf rule; i64 start, end; Vec(i64) out; Vec(Day) days; } Repeat;
static char *changed_text(Rd *r, const Item *it) {
    const u32 n = (rd(r, 2), rd(r, 2)); // its length stands there twice
    if (r->bad || r->end - r->p < (i64)n) { r->bad = true; return NULL; }
    Buf b = {0};
    char name[24];
    snprintf(name, sizeof name, it->codepage && it->codepage != 65001 ? "cp%d" : "utf-8", it->codepage);
    charset_to_utf8(name, r->p, n, &b);
    r->p += n;
    return b.p;
}
static bool repeat_read(const Item *it, const Prop *blob, Repeat *re) { // false: it repeats in a way that no rule of a calendar can say, or this cannot be read
    static const char *const days[] = {"SU", "MO", "TU", "WE", "TH", "FR", "SA"};
    Rd r = {blob->p, blob->p + blob->n, false};
    rd(&r, 4);
    const u32 often = rd(&r, 2), pattern = rd(&r, 2), calendar = rd(&r, 2);
    rd(&r, 4);
    const u32 period = rd(&r, 4);
    rd(&r, 4);
    const u32 which = pattern ? rd(&r, 4) : 0, nth = pattern == 3 ? rd(&r, 4) : 0, ends = rd(&r, 4), times = rd(&r, 4), week = rd(&r, 4);
    if (r.bad || pattern > 4 || (calendar > 2 && !(calendar >= 9 && calendar <= 12)) || !period) return false;
    Vec(i64) gone = {0};
    for (u32 n = rd(&r, 4); n-- && !r.bad;) vec_push(&gone, MINUTE(rd(&r, 4)));
    for (u32 n = rd(&r, 4); n-- && !r.bad;) rd(&r, 4); // the changed ones once more, by their new day
    const i64 first = MINUTE(rd(&r, 4)), last = MINUTE(rd(&r, 4));
    rd(&r, 4);
    const u32 writer = rd(&r, 4), from = rd(&r, 4), to = rd(&r, 4);
    if (r.bad) { vec_free(&gone); return false; }
    re->start = first + (i64)from * 60, re->end = first + (i64)MAX(to, from) * 60;
    Buf *b = &re->rule;
    Buf on = {0};
    for (int i = 0; i < 7; i++) if (which >> i & 1) buf_fmt(&on, "%s%s", on.n ? "," : "", days[i]);
    if (!pattern) buf_fmt(b, "FREQ=DAILY;INTERVAL=%u", MAX(period / 1440, 1));
    else if (pattern == 1) buf_fmt(b, "FREQ=WEEKLY;INTERVAL=%u%s%s;WKST=%s", period, on.n ? ";BYDAY=" : "", on.n ? on.p : "", days[week % 7]);
    else {
        int y, m, d;
        civil_from(floor_div(first, 86400), &y, &m, &d);
        const bool yearly = often == 0x200D && period % 12 == 0;
        buf_fmt(b, "FREQ=%s;INTERVAL=%u", yearly ? "YEARLY" : "MONTHLY", yearly ? period / 12 : period);
        if (yearly) buf_fmt(b, ";BYMONTH=%d", m);
        if (pattern == 3) buf_fmt(b, "%s%s;BYSETPOS=%d", on.n ? ";BYDAY=" : "", on.n ? on.p : "", nth >= 5 ? -1 : (int)MAX(nth, 1));
        else if (pattern == 4 || which >= 31) buf_str(b, ";BYMONTHDAY=-1"); // where a month is shorter, its last day
        else if (which > 28) { buf_str(b, ";BYMONTHDAY=28"); for (u32 i = 29; i <= which; i++) buf_fmt(b, ",%u", i); buf_str(b, ";BYSETPOS=-1"); }
        else buf_fmt(b, ";BYMONTHDAY=%u", MAX(which, 1));
    }
    buf_free(&on);
    if (ends == 0x2022) buf_fmt(b, ";COUNT=%u", MAX(times, 1));
    else if (ends == 0x2021) { int y, m, d; civil_from(floor_div(last, 86400), &y, &m, &d); buf_fmt(b, ";UNTIL=%04d%02d%02d", CLAMP(y, 0, 9999), m, d); }
    // The days of their own: once with 8-bit texts, and behind that once more, with better ones
    const u32 count = rd(&r, 2);
    Vec(u32) flags = {0};
    for (u32 i = 0; i < count && !r.bad; i++) {
        Day d = {.start = MINUTE(rd(&r, 4)), .end = MINUTE(rd(&r, 4)), .was = MINUTE(rd(&r, 4))};
        const u32 f = rd(&r, 2);
        if (f & 0x01) d.title = changed_text(&r, it);
        if (f & 0x02) rd(&r, 4);
        if (f & 0x04) rd(&r, 4);
        if (f & 0x08) rd(&r, 4);
        if (f & 0x10) d.place = changed_text(&r, it);
        for (u32 bit = 0x20; bit <= 0x100; bit <<= 1) if (f & bit) rd(&r, 4);
        if (r.bad) { free(d.title), free(d.place); break; }
        vec_push(&re->days, d), vec_push(&flags, f);
    }
    block(&r);
    for (int i = 0; i < re->days.n && !r.bad; i++) {
        if (writer >= 0x3009) block(&r);
        block(&r);
        if (!(flags.v[i] & 0x11)) continue;
        r.p += MIN(12, r.end - r.p);
        for (u32 bit = 0x01; bit <= 0x10; bit <<= 4) {
            if (!(flags.v[i] & bit)) continue;
            const size_t n = 2 * (size_t)rd(&r, 2);
            if (r.bad || (size_t)(r.end - r.p) < n) { r.bad = true; break; }
            Buf t = {0};
            charset_to_utf8("utf-16le", r.p, n, &t);
            r.p += n;
            char **to_ = bit == 1 ? &re->days.v[i].title : &re->days.v[i].place;
            free(*to_), *to_ = t.p;
        }
        block(&r);
    }
    vec_free(&flags);
    for (int i = 0; i < gone.n; i++) { // a changed one is no longer where it was, but it is not out
        bool changed = false;
        for (int k = 0; k < re->days.n; k++) changed |= floor_div(re->days.v[k].was, 86400) == floor_div(gone.v[i], 86400);
        if (!changed) vec_push(&re->out, gone.v[i] + (i64)from * 60);
    }
    vec_free(&gone);
    return true;
}
static void repeat_free(Repeat *re) {
    for (int i = 0; i < re->days.n; i++) free(re->days.v[i].title), free(re->days.v[i].place);
    vec_free(&re->days); vec_free(&re->out); buf_free(&re->rule);
}
typedef struct { Addr from, organiser; const Addrs *to, *cc; const char *title, *notes; } About;
static const char *kind_of(Outlook *o, const Item *it) { // the class, with what older programs called it
    static const char *const old[][2] = {{"IPM.Microsoft Schedule.MtgReq", "IPM.Schedule.Meeting.Request"}, {"IPM.Microsoft Schedule.MtgCncl", "IPM.Schedule.Meeting.Canceled"}, {"IPM.Microsoft Schedule.MtgRespP", "IPM.Schedule.Meeting.Resp.Pos"},
        {"IPM.Microsoft Schedule.MtgRespN", "IPM.Schedule.Meeting.Resp.Neg"}, {"IPM.Microsoft Schedule.MtgRespA", "IPM.Schedule.Meeting.Resp.Tent"}};
    const char *s = said(o, it, 0x001A);
    for (int i = 0; s && i < COUNT(old); i++) if (str_ieq(s, old[i][0])) return old[i][1];
    return s ? s : "IPM.Note";
}
static bool of_kind(const char *kind, const char *is) { const size_t n = strlen(is); return !strncasecmp(kind, is, n) && (!kind[n] || kind[n] == '.'); }
typedef enum { NO_MEETING, MEETING_OUT, MEETING_WORDS } Said_; // the last: it is one, but no calendar can be told of it. Then `out` has it in words
static Said_ meeting_out(Outlook *o, const Item *it, const char *kind, const About *a, Buf *out) {
    const bool ask = of_kind(kind, "IPM.Schedule.Meeting.Request"), off = of_kind(kind, "IPM.Schedule.Meeting.Canceled"), own = of_kind(kind, "IPM.Appointment");
    const char *part = of_kind(kind, "IPM.Schedule.Meeting.Resp.Pos") ? "ACCEPTED" : of_kind(kind, "IPM.Schedule.Meeting.Resp.Neg") ? "DECLINED" : of_kind(kind, "IPM.Schedule.Meeting.Resp.Tent") ? "TENTATIVE" : NULL;
    if (!ask && !off && !own && !part) return NO_MEETING;
    const bool wish = part && is_set(it, SET_APPOINTMENT, 0x8257);
    i64 start = time_of(it, SET_APPOINTMENT, wish ? 0x8250 : 0x820D), end = time_of(it, SET_APPOINTMENT, wish ? 0x8251 : 0x820E);
    if (!start) start = time_of(it, SET_COMMON, 0x8516), end = time_of(it, SET_COMMON, 0x8517);
    if (!start) start = time_of(it, SET_PLAIN, 0x0060), end = time_of(it, SET_PLAIN, 0x0061);
    if (!start) return NO_MEETING;
    Clock c;
    const char *zone = NULL;
    const bool zoned = clock_of(o, it, &c, &zone), whole = is_set(it, SET_APPOINTMENT, 0x8215);
    const Prop *goid = item_find(it, SET_MEETING, 0x03), *clean = item_find(it, SET_MEETING, 0x23), *blob = item_find(it, SET_APPOINTMENT, 0x8216);
    const Prop *id = clean ? clean : goid;
    // One day of a series: its day stands in the number of the meeting, its hour beside it
    i64 was = 0, hour;
    bool was_utc = false;
    if (goid && goid->n >= 20 && (goid->p[16] | goid->p[17] | goid->p[18] | goid->p[19])) {
        if ((was = time_of(it, SET_APPOINTMENT, 0x8228))) was_utc = true;
        else if (goid->p[18] >= 1 && goid->p[18] <= 12) {
            was = civil_days(goid->p[16] << 8 | goid->p[17], goid->p[18], goid->p[19]) * 86400;
            if (number_of(it, SET_MEETING, 0x0E, &hour)) was += (hour >> 12 & 31) * 3600 + (hour >> 6 & 63) * 60;
            else if (zoned) { const i64 w = wall_of(&c, start); was += w - floor_div(w, 86400) * 86400; }
        }
    }
    Repeat re = {0};
    const bool repeats = is_set(it, SET_APPOINTMENT, 0x8223) || is_set(it, SET_MEETING, 0x05), ruled = blob && blob->n > 60; // it says so, and its rule is here
    const bool series = !was && !part && (repeats || (ruled && (own || !item_find(it, SET_APPOINTMENT, 0x8223))));
    if (series && (!ruled || !repeat_read(it, blob, &re) || !zoned)) { // half of it would be a wrong meeting: by the moon, say. Outlook has its rule in words as well
        const char *where = text_of(o, it, SET_APPOINTMENT, 0x8208), *how = text_of(o, it, SET_APPOINTMENT, 0x8232);
        int y, m, d;
        const i64 at = zoned ? wall_of(&c, start) : start, days = floor_div(at, 86400);
        civil_from(days, &y, &m, &d);
        buf_fmt(out, "%s\r\n%04d-%02d-%02d %02d:%02d%s\r\n%s\r\n%s\r\n", a->title ? a->title : "", y, m, d, (int)(at - days * 86400) / 3600, (int)(at - days * 86400) / 60 % 60, zoned ? "" : " UTC", where ? where : "", how ? how : "");
        repeat_free(&re);
        return MEETING_WORDS;
    }
    Buf uid = {0};
    if (id && id->n > 52 && !memcmp(id->p + 40, "vCal-Uid\1\0\0\0", 12)) for (size_t i = 52; i < id->n && id->p[i]; i++) buf_ch(&uid, (char)id->p[i]);
    else for (size_t i = 0; id && i < id->n && i < 500; i++) buf_fmt(&uid, "%02X", i >= 16 && i < 20 ? 0 : id->p[i]);
    i64 seq = 0, busy = 2, at = time_of(it, SET_MEETING, part ? 0x01 : 0x1A);
    number_of(it, SET_APPOINTMENT, 0x8201, &seq), number_of(it, SET_APPOINTMENT, 0x8205, &busy);
    if (!at) at = time_of(it, SET_PLAIN, 0x0039);
    buf_fmt(out, "BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//Microsoft Corporation//Outlook//EN\r\n%s%s%s", own ? "" : "METHOD:", own ? "" : ask ? "REQUEST" : off ? "CANCEL" : wish ? "COUNTER" : "REPLY", own ? "" : "\r\n");
    if (zoned && (series || (was && !was_utc))) zone_out(out, &c, zone);
    const char *title = a->title, *place = text_of(o, it, SET_APPOINTMENT, 0x8208);
    for (int i = -1; i < re.days.n; i++) { // the series or the only one, then the days of their own
        const Day *d = i >= 0 ? &re.days.v[i] : NULL;
        buf_str(out, "BEGIN:VEVENT\r\n");
        line(out, "UID", uid.p);
        if (at) moment(out, "DTSTAMP", at, NULL, false);
        if (seq > 0) buf_fmt(out, "SEQUENCE:%lld\r\n", (long long)MIN(seq, 1000000));
        const bool wall = whole && zoned && !series; // whole days begin at midnight there; where nobody knows where that is, at the midnight that is nearest to it in UTC
        i64 s = d ? d->start : series ? re.start : wall ? wall_of(&c, start) : start, e = d ? d->end : series ? re.end : wall ? wall_of(&c, end) : end;
        if (whole) s += 43200, e += 43200;
        moment(out, "DTSTART", s, series ? zone : NULL, whole);
        if (e > s) moment(out, "DTEND", e, series ? zone : NULL, whole);
        if (d) moment(out, "RECURRENCE-ID", d->was, zone, whole);
        else if (was) moment(out, "RECURRENCE-ID", was, was_utc ? NULL : zoned ? zone : "", whole);
        if (series && !d) {
            buf_fmt(out, "RRULE:%s\r\n", re.rule.p);
            for (int k = 0; k < re.out.n; k++) moment(out, "EXDATE", re.out.v[k], zone, whole);
        }
        line(out, "SUMMARY", d && d->title && *d->title ? d->title : title);
        line(out, "LOCATION", d && d->place && *d->place ? d->place : place);
        if (!part) line(out, "DESCRIPTION", a->notes);
        buf_fmt(out, "STATUS:%s\r\nTRANSP:%s\r\n", off ? "CANCELLED" : "CONFIRMED", busy ? "OPAQUE" : "TRANSPARENT");
        if (part) {
            if (a->to->n) person(out, "ORGANIZER", &a->to->v[0]);
            char role[40];
            snprintf(role, sizeof role, "ATTENDEE;PARTSTAT=%s", part);
            person(out, role, &a->from);
        } else if (a->to->n + a->cc->n && a->organiser.email && (!own || it->people.n)) { // an appointment that somebody sends along is his alone
            person(out, "ORGANIZER", &a->organiser);
            for (int k = 0; k < a->to->n; k++) person(out, "ATTENDEE;ROLE=REQ-PARTICIPANT;PARTSTAT=NEEDS-ACTION", &a->to->v[k]);
            for (int k = 0; k < a->cc->n; k++) person(out, "ATTENDEE;ROLE=OPT-PARTICIPANT;PARTSTAT=NEEDS-ACTION", &a->cc->v[k]);
        }
        buf_str(out, "END:VEVENT\r\n");
    }
    buf_str(out, "END:VCALENDAR\r\n");
    repeat_free(&re);
    buf_free(&uid);
    return MEETING_OUT;
}
static void contact_out(Outlook *o, const Item *it, Buf *out) {
    static const struct { u32 id; const char *name; } plain[] = {{0x3A16, "ORG"}, {0x3A17, "TITLE"}, {0x3A08, "TEL;TYPE=WORK"}, {0x3A1B, "TEL;TYPE=WORK"}, {0x3A09, "TEL;TYPE=HOME"}, {0x3A1C, "TEL;TYPE=CELL"}, {0x3A24, "TEL;TYPE=WORK,FAX"}, {0x3A51, "URL"}, {0x3A4F, "NICKNAME"}};
    static const u32 named[][2] = {{0x8083, 0}, {0x8093, 0}, {0x80A3, 0}};
    static const struct { u32 id; const char *name; } places[] = {{0x801B, "ADR;TYPE=WORK:;;"}, {0x801A, "ADR;TYPE=HOME:;;"}, {0x801C, "ADR;TYPE=OTHER:;;"}};
    const char *name = said(o, it, 0x3001), *last = said(o, it, 0x3A11), *first = said(o, it, 0x3A06), *notes = said(o, it, 0x1000), *s;
    buf_str(out, "BEGIN:VCARD\r\nVERSION:3.0\r\n");
    line(out, "FN", name ? name : said(o, it, 0x0037));
    Buf b = {0};
    if (last || first) { buf_str(&b, "N:"); ics_line_escape(last, &b); buf_ch(&b, ';'); ics_line_escape(first, &b); buf_str(&b, ";;;"); ics_line_write(b.p, b.n, out); }
    for (int i = 0; i < COUNT(named); i++) if ((s = text_of(o, it, SET_ADDRESS, named[i][0])) && strchr(s, '@')) line(out, "EMAIL", s);
    for (int i = 0; i < COUNT(plain); i++) line(out, plain[i].name, said(o, it, plain[i].id));
    for (int i = 0; i < COUNT(places); i++) if ((s = text_of(o, it, SET_ADDRESS, places[i].id))) { b.n = 0; buf_str(&b, places[i].name); ics_line_escape(s, &b); buf_str(&b, ";;;;"); ics_line_write(b.p, b.n, out); }
    const i64 born = time_of(it, SET_PLAIN, 0x3A42);
    if (born) moment(out, "BDAY", born + 43200, NULL, true);
    line(out, "NOTE", notes);
    buf_str(out, "END:VCARD\r\n");
    for (int i = 0; i < it->props.n; i++) { // a second number at home, an assistant
        const Prop *p = &it->props.v[i];
        if (p->set != SET_PLAIN || p->id < 0x3A00 || p->id >= 0x3A60 || !(s = said(o, it, p->id))) continue;
        bool there = p->id == 0x3A06 || p->id == 0x3A11 || (name && strstr(name, s));
        for (int k = 0; k < COUNT(plain); k++) there |= plain[k].id == p->id;
        for (int k = 0; k < COUNT(places); k++) { const char *whole = text_of(o, it, SET_ADDRESS, places[k].id); there |= whole && strstr(whole, s); } // its town
        o->lost |= !there;
    }
    buf_free(&b);
}

// ── The letter ──────────────────────────────────────────────────
static void letter_out(Outlook *o, const Item *it, const char *around, bool head, int depth, Buf *out);
static void add_file(Draft *d, const char *name, const char *type, const char *cid, Buf data) { // takes the bytes
    vec_push(&d->files, ((OutFile){.name = xstrdup(name), .type = type ? xstrdup(type) : NULL, .cid = cid ? xstrdup(cid) : NULL, .data = data, .size = data.n}));
}
static void words_out(Outlook *o, const Item *it, Draft *d);
static void lines_of(const char *s, Buf *out) { // all of it but for blanks at the ends of lines, and empty lines
    while (s && *s) {
        size_t n = strcspn(s, "\n"), k = n;
        while (k && strchr(" \t\r", s[k - 1])) k--;
        if (k) buf_add(out, s, k), buf_ch(out, '\n');
        s += n + (s[n] == '\n');
    }
    buf_ch(out, 0);
}
static bool same_text(const char *a, const char *b, bool within) { // within: it is enough that the first one holds the second
    Buf x = {0}, y = {0};
    lines_of(a, &x), lines_of(b, &y);
    const bool is = within ? strstr(x.p, y.p) != NULL : !strcmp(x.p, y.p);
    buf_free(&x), buf_free(&y);
    return is;
}
static void files_out(Outlook *o, const Item *it, Draft *d, int depth) {
    for (int i = 0; i < it->files.n; i++) {
        const Item *f = it->files.v[i];
        const char *name = said(o, f, 0x3707), *type = said(o, f, 0x370E), *cid = said(o, f, 0x3712), *path = said(o, f, 0x370D);
        const Prop *data = item_find(f, SET_PLAIN, 0x3701);
        Buf b = {0};
        if (!name) name = said(o, f, 0x3704);
        if (!name) name = said(o, f, 0x3001);
        if (f->inside) {
            const char *title = said(o, f->inside, 0x0037), *kind = kind_of(o, f->inside);
            if (is_set(f, SET_PLAIN, 0x7FFE) || of_kind(kind, "IPM.OLE.CLASS")) { // a changed day of a series, which stands in its rule as well, but for its own files and words
                Draft in = {0};
                words_out(o, f->inside, &in);
                o->lost |= f->inside->files.n || (!same_text(NULL, in.text, false) && !same_text(d->text, in.text, false)) || (in.html && !same_text(d->html, in.html, false)); // else there is more in it than is here
                free(in.html), free(in.text);
                continue;
            }
            letter_out(o, f->inside, NULL, true, depth + 1, &b);
            char file[140];
            snprintf(file, sizeof file, "%.110s.eml", title ? title : name ? name : "letter");
            add_file(d, file, "message/rfc822", NULL, b);
        } else if (data && data->type != 0x1F && data->type != 0x1E) {
            buf_add(&b, data->p, data->n);
            char plain[100] = "";
            if (cid) snprintf(plain, sizeof plain, "%.*s", (int)strcspn(cid + (*cid == '<'), "> "), cid + (*cid == '<'));
            add_file(d, name ? name : "attachment", type && !str_istarts(type, "multipart/") ? type : NULL, *plain ? plain : NULL, b);
        } else if (path) { // it only says where the file is
            buf_fmt(&b, "%s\r\n", path);
            char file[140];
            snprintf(file, sizeof file, "%.120s.txt", name ? name : "link");
            add_file(d, file, "text/plain", NULL, b);
        } else o->lost = true; // an object of another program, or it is empty
    }
}
static void words_out(Outlook *o, const Item *it, Draft *d) {
    const Prop *page = item_find(it, SET_PLAIN, 0x1013), *packed = item_find(it, SET_PLAIN, 0x1009);
    const char *plain = said(o, it, 0x1000);
    Buf html = {0}, rtf = {0}, words = {0};
    i64 cp = it->codepage;
    number_of(it, SET_PLAIN, 0x3FDE, &cp);
    if (page && page->type == 0x102) {
        char name[24];
        if (cp >= 28591 && cp <= 28606) snprintf(name, sizeof name, "iso-8859-%d", (int)cp - 28590); else snprintf(name, sizeof name, cp > 0 && cp < 65000 ? "cp%d" : "utf-8", (int)CLAMP(cp, 0, 99999));
        charset_to_utf8(name, page->p, page->n, &html);
    } else if (page && (plain = plain ? plain : "")) { const char *s = said(o, it, 0x1013); if (s) buf_str(&html, s); }
    if (packed && !rtf_unpack(packed->p, packed->n, &rtf, &o->lost)) o->lost = true;
    if (rtf.n) {
        const bool page_in = rtf_words(rtf.p, rtf.n, &words, &o->lost);
        no_zeros(&words);
        if (page_in && !html.n) html = words, words = (Buf){0};
        else if (!page_in && !html.n && (!plain || !*plain)) d->text = words.p, words = (Buf){0};
        else { // the same once more, or it says something else, which nobody would see
            no_zeros(&html);
            Buf text = {0};
            if (!page_in && html.n) html_words(html.p, html.n, &text);
            o->lost |= !same_text(page_in ? html.p : plain, words.p, false) && (page_in || !same_text(text.p, words.p, false));
            buf_free(&text);
            buf_free(&words);
        }
    }
    no_zeros(&html);
    if (html.n) d->html = html.p; else buf_free(&html);
    if (plain && *plain) free(d->text), d->text = xstrdup(plain);
    else if (d->html) { html_words(d->html, strlen(d->html), &words); free(d->text), d->text = words.p, words = (Buf){0}; } // here: a box cannot ask another one
    buf_free(&rtf); buf_free(&words);
}
static void head_of(const char *h, Buf *out) { // as it came over the wire, but for what it says of the body
    bool wanted = false;
    for (const char *s = h; *s; s += *s == '\n') {
        const size_t n = strcspn(s, "\n"), k = n && s[n - 1] == '\r' ? n - 1 : n;
        if (*s != ' ' && *s != '\t') wanted = memchr(s, ':', k) && !str_istarts(s, "content-") && !str_istarts(s, "mime-version:");
        if (wanted && k) buf_add(out, s, k), buf_str(out, "\r\n");
        s += n;
    }
}
static void draft_drop(Draft *d) {
    free(d->html), free(d->text);
    for (int i = 0; i < d->files.n; i++) { OutFile *f = &d->files.v[i]; free(f->name), free(f->type), free(f->cid), buf_free(&f->data); }
    vec_free(&d->files);
    vec_free(&d->to), vec_free(&d->cc), vec_free(&d->bcc);
}
static bool signed_out(Outlook *o, const Item *it, const char *kind, Buf *out) { // signed or encrypted: one file is all there is, and it is the letter ([MS-OXOSMIME])
    const Prop *data = it->files.n == 1 && of_kind(kind, "IPM.Note.SMIME") ? item_find(it->files.v[0], SET_PLAIN, 0x3701) : NULL;
    (void)o;
    if (!data || data->type != 0x102) return false;
    if (of_kind(kind, "IPM.Note.SMIME.MultipartSigned")) { buf_add(out, data->p, data->n); return true; }
    buf_str(out, "Content-Type: application/pkcs7-mime; name=\"smime.p7m\"\r\nContent-Disposition: attachment; filename=\"smime.p7m\"\r\nContent-Transfer-Encoding: base64\r\n\r\n");
    mime_b64_lines((const char *)data->p, data->n, "\r\n", out);
    return true;
}
static void read_people(const char *headers, const char *name, Outlook *o, Addrs *out) { // of the letter around it
    char *v = mime_header(headers, name, false);
    Addrs a = {0};
    mime_addrs(v ? v : "", &a);
    for (int i = 0; i < a.n; i++) {
        char *who = a.v[i].name ? a.v[i].name : "", *mail = a.v[i].email ? a.v[i].email : "";
        if (*mail) vec_push(out, ((Addr){arena_strndup(&o->mem, who, strlen(who)), arena_strndup(&o->mem, mail, strlen(mail))}));
        free(a.v[i].name), free(a.v[i].email);
    }
    vec_free(&a);
    free(v);
}
static const char *signed_text(Outlook *o, const Item *it) { const Prop *data = item_find(it->files.v[0], SET_PLAIN, 0x3701); return data ? arena_strndup(&o->mem, (const char *)data->p, data->n) : NULL; }
static void letter_out(Outlook *o, const Item *it, const char *around, bool head, int depth, Buf *out) {
    const char *kind = kind_of(o, it), *title = said(o, it, 0x0E1D), *whole = said(o, it, 0x0037);
    Draft d = {0};
    Addr from = {(char *)"", (char *)""}, behind = {0};
    if (!title) title = said(o, it, 0x0070);
    if (!title) title = whole;
    if (whole && (u8)whole[0] == 1 && whole[1]) whole += 2; // how long "Re: " is
    Addrs sent = {0};
    if (around) { read_people(around, "From", o, &sent); read_people(around, "To", o, &d.to); read_people(around, "Cc", o, &d.cc); }
    else people_of(o, it, &d.to, &d.cc, &d.bcc);
    if (sent.n) from = sent.v[0];
    else if (!sender_of(o, it, false, &from)) sender_of(o, it, true, &from);
    vec_free(&sent);
    if (!sender_of(o, it, true, &behind) || str_ends(behind.email, ".invalid")) behind = from;
    d.subject = (char *)(whole ? whole : title);
    d.send_at = time_of(it, SET_PLAIN, 0x0039);
    if (!d.send_at) d.send_at = time_of(it, SET_PLAIN, 0x0E06);
    if (!d.send_at) d.send_at = time_of(it, SET_PLAIN, 0x3007);
    i64 weight = 1;
    number_of(it, SET_PLAIN, 0x0017, &weight);
    d.priority = (int)CLAMP(weight, 0, 2) - 1;
    words_out(o, it, &d);
    const About about = {from, behind, &d.to, &d.cc, title, d.text};
    Buf b = {0};
    const Said_ met = meeting_out(o, it, kind, &about, &b);
    static const char *const letters[] = {"IPM.Note", "IPM.Microsoft Mail", "IPM.Post", "IPM.StickyNote", "IPM.Contact"};
    bool known = met == MEETING_OUT;
    for (int i = 0; i < COUNT(letters) && met == NO_MEETING; i++) known |= of_kind(kind, letters[i]);
    o->lost |= !known; // a task, a meeting without a time
    if (met == MEETING_OUT) add_file(&d, WINMAIL_DATES, "text/calendar", NULL, b);
    else if (met == MEETING_WORDS) add_file(&d, "meeting.txt", "text/plain", NULL, b);
    else if (of_kind(kind, "IPM.Contact")) { contact_out(o, it, &b); if (!said(o, it, 0x1000) && !same_text(NULL, d.text, false)) o->lost = true; add_file(&d, "contact.vcf", "text/vcard", NULL, b); free(d.text), d.text = NULL; }
    files_out(o, it, &d, depth);
    if (o->whole && !depth) {
        char file[140];
        Buf all = {0};
        snprintf(file, sizeof file, "%.110s.msg", title ? title : "letter");
        buf_add(&all, o->whole, o->whole_n);
        add_file(&d, file, "application/vnd.ms-outlook", NULL, all);
    }
    if (around && o->worded && !d.html) { // the letter has words already. If these are others they come along as a file, for beside each other only one of two is shown
        if (!same_text(o->beside, d.text, false)) { Buf other = {0}; buf_str(&other, d.text); add_file(&d, "message.txt", "text/plain", NULL, other); }
        free(d.text), d.text = NULL;
    }
    if (head) {
        const char *wire = said(o, it, 0x007D), *ids[3] = {said(o, it, 0x1035), said(o, it, 0x1042), said(o, it, 0x1039)};
        if (wire && (str_istarts(wire, "from:") || strcasestr(wire, "\nfrom:"))) { head_of(wire, out); buf_str(out, "MIME-Version: 1.0\r\n"); }
        else mime_head_found(&d, &from, ids, out);
    }
    if (!signed_out(o, it, kind, out)) mime_body_found(&d, out); else o->lost |= !same_text(signed_text(o, it), d.text, true); // what is under the signature, as far as it can be read here
    draft_drop(&d);
}
// ── In the box, and asking for it ───────────────────────────────
bool outlook_begins(const void *p, size_t n) { const u8 *u = p; return n > 8 && (le32(u) == 0x223E9F78 || (le32(u) == 0xE011CFD0 && le32(u + 4) == 0xE11AB1A1)); }
static bool ends(const char *s, const char *end) { const size_t n = strlen(s), k = strlen(end); return n > k && !strcasecmp(s + n - k, end); }
// Whether a type says what the file is: not when it is none at all, nor the ones that only say "some bytes"
static bool kind_says(const char *type) {
    static const char *const MAJOR[] = {"application/", "audio/", "font/", "image/", "message/", "model/", "text/", "video/"};
    static const char *const NOTHING[] = {"octet-stream", "octetstream", "binary", "x-binary", "unknown", "x-unknown", "download", "x-download", "force-download", "x-force-download", "x-msdownload"};
    const char *minor = NULL;
    for (int i = 0; i < COUNT(MAJOR); i++) if (str_istarts(type, MAJOR[i])) minor = type + strlen(MAJOR[i]);
    if (!minor || !*minor || minor[strspn(minor, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789!#$&-^_.+")]) return false;
    for (int i = 0; i < COUNT(NOTHING); i++) if (str_ieq(minor, NOTHING[i])) return false;
    return true;
}
static bool ending_says(const char *name) {
    static const char KNOWN[] = " 3gp aac aif aiff amr apk avif bz2 cab cer crt deb djvu dmg docm dot dotx dwg dxf eps exe flv gpx heif ico ical icns ifc iso jar jfif jpe js key kml kmz m4b m4v mid mobi mpeg mpg numbers odg "
                                "odf otf p7s p12 pages pfx pkpass pot potx pps ppsx pptm ps psd pub py rpm sig skp sql step stl stp tgz ttf tsv vsd vsdx wma wmv woff woff2 xlsb xlsm xltx xps xz yaml yml zst "
                                "asc gpg p7m pgp "; // the last: of mail they hold nothing. Whoever asks about encryption knows them
    if (mime_type_of(name)) return true;
    const char *dot = strrchr(name, '.');
    char end[12];
    if (!dot || !dot[1] || strlen(dot) > sizeof end - 2 || strchr(dot, ' ')) return false;
    snprintf(end, sizeof end, " %s ", dot + 1);
    return str_ifind(KNOWN, end);
}
MailHeld mail_held(const char *type, const char *name, const void *p, size_t n) {
    if (!type) type = "";
    if (!name) name = "";
    if (p && outlook_begins(p, n)) return le32(p) == 0x223E9F78 ? HOLDS_TNEF : HOLDS_MSG;
    if (str_ieq(type, "application/ms-tnef") || str_ieq(type, "application/vnd.ms-tnef") || str_ieq(type, "application/x-tnef") || str_ieq(name, "winmail.dat") || ends(name, ".tnef")) return HOLDS_TNEF;
    if (str_ieq(type, "application/vnd.ms-outlook") || ends(name, ".msg")) return HOLDS_MSG;
    if (str_ieq(type, "message/rfc822") || str_ieq(type, "message/global") || ends(name, ".eml")) return HOLDS_LETTER;
    return p || kind_says(type) || ending_says(name) ? HOLDS_NO_MAIL : HOLDS_MAYBE;
}
void box_do_outlook(const u8 *p, size_t n, Buf *out) { // what stands around it, how long that is before it, and first whether there are words in it
    if (n < 5) return;
    const size_t k = le32(p + 1);
    if (k > n - 5) return;
    Outlook o = {.room = 4 * n + (1 << 16)};
    char *around = arena_strndup(&o.mem, (const char *)p + 5, k);
    const u8 *file = p + 5 + k;
    n -= 5 + k;
    o.worded = *p == 1, o.beside = strlen(around) < k ? around + strlen(around) + 1 : "";
    Item *it = item_made(&o); // the first one: there is always room for it
    mime_marks(hash_bytes(p, 5 + k + n, 7) | 1);
    const bool packed = tnef_read(&o, file, n, it, 0);
    buf_ch(out, OUTLOOK_ALL);
    if ((packed || cfb_read(&o, file, n, it)) && (it->props.n || it->files.n)) letter_out(&o, it, packed ? around : NULL, !packed, 0, out);
    for (int i = 0; i < o.all.n; i++) o.lost |= o.all.v[i]->cut;
    if (o.lost && !packed && o.worded && (it->props.n || it->files.n)) { out->n = 1; o.whole = file, o.whole_n = n; letter_out(&o, it, NULL, true, 0, out); }
    if (o.lost) out->p[0] = OUTLOOK_SOME;
    for (int i = 0; i < o.all.n; i++) vec_free(&o.all.v[i]->props), vec_free(&o.all.v[i]->people), vec_free(&o.all.v[i]->files);
    vec_free(&o.all);
    arena_free(&o.mem);
    mime_marks(0);
}
OutlookRead outlook_foreign(const void *p, size_t n, const char *around, const char *words, Buf *out) {
    const u32 head = around ? (u32)MIN(strlen(around), 1u << 20) : 0, text = around && words ? (u32)MIN(strlen(words), 4u << 20) : 0, k = head + (text ? text + 1 : 0); // a zero between the two
    Buf in = {0};
    if (n > 250u << 20) return OUTLOOK_NOT;
    buf_ch(&in, words != NULL);
    buf_add(&in, &k, sizeof k);
    if (head) buf_add(&in, around, head);
    if (text) buf_ch(&in, 0), buf_add(&in, words, text);
    buf_add(&in, p, n);
    OutlookRead is = OUTLOOK_NOT;
    if (box_job(JOB_OUTLOOK, in.p, in.n, NULL, 8 + (double)n / 2e6, out, NULL) && out->n > 1) {
        is = out->p[0] == OUTLOOK_ALL ? OUTLOOK_ALL : OUTLOOK_SOME;
        memmove(out->p, out->p + 1, out->n--); // with the 0 behind it
    }
    explicit_bzero(in.p, in.cap);
    buf_free(&in);
    return is;
}
int outlook_file(const char *path) {
    Map f = map_file(path);
    Buf letter = {0};
    int fd = f.p && outlook_foreign(f.p, f.n, NULL, "", &letter) ? memfd_create("letter", MFD_CLOEXEC) : -1;
    for (size_t at = 0; fd >= 0 && at < letter.n;) {
        const ssize_t k = write(fd, letter.p + at, letter.n - at);
        if (k <= 0) close(fd), fd = -1; else at += (size_t)k;
    }
    unmap(f);
    if (letter.p) explicit_bzero(letter.p, letter.cap);
    buf_free(&letter);
    return fd;
}
