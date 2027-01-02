// Where a photo or a film was taken does not leave this computer. photo_keep.c writes it anew from what shows it; that is the whole safety, and nothing here adds to it.
// Here it is only told apart whether the part that was left out said where, for the words beside a file that stays as it is: one that was signed, or came with a letter.
// So it is looked for broadly, and only in what was left out, never in the picture
#include "crypto/crypto.h"
#include "pim/photo.h"

static u32 be16(const u8 *p) { return (u32)p[0] << 8 | p[1]; }
static bool blank(const u8 *p, size_t n) { for (size_t i = 0; i < n; i++) if (p[i] > ' ') return false; return true; }

// ── IPTC: city, street, state and country, as agencies and photo programs write them ─
static bool iptc(const u8 *p, size_t n) { // 0x1C, record, number, length, text. A long one says first how many bytes its length has
    const u8 *end = p + n;
    for (const u8 *s = p; s < end && (s = memmem(s, (size_t)(end - s), "\x1C\x02", 2)); s++) {
        if (end - s < 6 || !memchr("\x1A\x1B\x5A\x5C\x5F\x64\x65", s[2], 7)) continue;
        u64 len = be16(s + 3), head = 5;
        if (len & 0x8000) { const size_t of = len & 15; len = 0, head += of; for (size_t i = 0; i < of && 5 + i < (size_t)(end - s); i++) len = len << 8 | s[5 + i]; }
        const size_t room = (size_t)(end - s) > head ? (size_t)(end - s) - head : 0;
        if (len && len <= room && !blank(s + head, (size_t)len)) return true;
    }
    return false;
}

// ── Exif ────────────────────────────────────────────────────────
typedef struct { const u8 *p; size_t n; bool big; } Tiff;
static u32 num(const Tiff *t, u64 at, int bytes) { // 0 outside
    u32 v = 0;
    if (at > t->n || t->n - at < (size_t)bytes) return 0;
    for (int i = 0; i < bytes; i++) v |= (u32)t->p[at + (u64)i] << 8 * (t->big ? bytes - 1 - i : i);
    return v;
}
static bool names(const Tiff *t, u32 at, u32 n) { // the part of a camera's maker: some know the names of places
    const u8 *p = t->p + at;
    if (n > 20 && !memcmp(p, "Panasonic\0\0\0", 12)) for (u32 i = 0, e = at + 14; i < num(t, at + 12, 2); i++, e += 12) {
        const u32 tag = num(t, e, 2), len = num(t, e + 4, 4), to = num(t, e + 8, 4);
        if (tag >= 0x67 && tag <= 0x6F && tag & 1 && len > 4 && to < t->n && t->p[to] > ' ' && t->p[to] != '-') return true;
    }
    if (n > 20 && !memcmp(p, "Nikon\0\2", 7)) {
        const Tiff own = {p + 10, n - 10, p[10] == 'M'};
        const u32 list = num(&own, 4, 4);
        for (u32 i = 0; i < num(&own, list, 2); i++) {
            const u32 e = list + 2 + 12 * i, len = num(&own, e + 4, 4), to = num(&own, e + 8, 4);
            if (num(&own, e, 2) == 0x39 && len > 9 && to < own.n && len <= own.n - to && (!blank(own.p + to + 5, 3) || !blank(own.p + to + 9, len - 9))) return true;
        }
    }
    return false;
}
static bool exif(const u8 *p, size_t n, int *left) { // all its lists, however many there are. left: of what is looked at in one file; where that is not enough it counts as a place, for nobody has seen that there is none
    const Tiff t = {p, n, p[0] == 'M'};
    Vec(u32) lists = {0};
    bool found = false;
    vec_push(&lists, num(&t, 4, 4));
    for (int k = 0; k < lists.n && !found; k++) {
        bool again = false; // in a circle
        for (int i = 0; i < k && !again; i++) again = lists.v[i] == lists.v[k];
        if ((*left -= 1 + k / 16) < 0) { found = true; break; }
        if (again) continue;
        const u32 at = lists.v[k], count = at >= 8 ? num(&t, at, 2) : 0;
        for (u32 i = 0; i < count && !found && (u64)at + 2 + 12 * ((u64)i + 1) <= n; i++) {
            if (--*left < 0) { found = true; break; }
            const u32 e = at + 2 + 12 * i, tag = num(&t, e, 2), many = num(&t, e + 4, 4), to = num(&t, e + 8, 4);
            if (tag == 0x8825) for (u32 q = 0; q < num(&t, to, 2); q++) { const u32 g = num(&t, to + 2 + 12 * q, 2); found |= g == 2 || g == 4 || g == 20 || g == 22 || g == 27 || g == 28; }
            if (tag == 0x8769 || (tag == 0x14A && many == 1)) vec_push(&lists, to);
            if (tag == 0x927C && to < n) found |= names(&t, to, MIN(many, (u32)(n - to)));
        }
        if (count) vec_push(&lists, num(&t, at + 2 + 12 * (u64)count, 4));
    }
    vec_free(&lists);
    return found;
}

// ── Words, in the one and the other alphabet, and with two bytes to a letter ─
static bool letter(u8 c) { return (c | 32) >= 'a' && (c | 32) <= 'z'; }
static bool words(const u8 *p, size_t n) { // exif:GPSLatitude="41,43.2N", <photoshop:City>, latitude: 41.7, com.apple.quicktime.location.name
    static const char *const whole[] = {"City", "State", "Country", "CountryCode", "CountryName", "Location", "LocationName", "LocationCreated", "LocationShown", "Sublocation"}, *const part[] = {"latitude", "longitude", "longtitude", "gpsl", "gpscoord", "gpspos", "gps(", "geotag", "location"};
    for (size_t i = 0; i + 4 < n; i++) {
        const u8 c = p[i] | 32;
        if (c == 'l' || c == 'g') for (int k = 0; k < COUNT(part); k++) {
            const size_t len = strlen(part[k]);
            if (len > n - i || strncasecmp((const char *)p + i, part[k], len)) continue;
            size_t q = i + len;
            while (q < n && (letter(p[q]) || (p[q] >= '0' && p[q] <= '9') || p[q] == '_' || p[q] == '.')) q++;
            if (!(n - q >= 3 && !memcmp(p + q, "=\"\"", 3)) && !(n - q >= 2 && !memcmp(p + q, "/>", 2))) return true; // said, and not empty
        }
        if (p[i] != ':') continue;
        for (int k = 0; k < COUNT(whole); k++) {
            const size_t len = strlen(whole[k]), q = i + 1 + len;
            if (q >= n || memcmp(p + i + 1, whole[k], len) || letter(p[q])) continue;
            if (!(n - q >= 3 && !memcmp(p + q, "=\"\"", 3)) && !(n - q >= 2 && !memcmp(p + q, "/>", 2)) && !(n - q >= 3 && !memcmp(p + q, "></", 3))) return true;
        }
    }
    return false;
}
static bool words_wide(const u8 *p, size_t n) {
    bool found = false;
    for (size_t from = 0; from < 2 && !found; from++) {
        Buf narrow = {0};
        size_t wide = 0;
        for (size_t i = from; i + 1 < n; i += 2) buf_ch(&narrow, p[i] && p[i + 1] ? 1 : (char)(p[i] | p[i + 1])), wide += !p[i] != !p[i + 1];
        found = wide > 40 && words((const u8 *)narrow.p, narrow.n);
        buf_free(&narrow);
    }
    return found;
}

// ── Numbers of films ────────────────────────────────────────────
static bool position(const u8 *p, size_t n) { // "+41.7151+044.8271/" (ISO 6709)
    const u8 *end = p + n;
    for (const u8 *s = p; s < end && (s = memchr(s, '.', (size_t)(end - s))); s++) {
        const u8 *q = s + 1;
        if (s - p < 3 || (s[-3] != '+' && s[-3] != '-')) continue;
        while (q < end && *q >= '0' && *q <= '9') q++;
        if (end - q > 5 && (*q == '+' || *q == '-') && q[1] >= '0' && q[1] <= '1' && q[2] >= '0' && q[2] <= '9' && q[4] == '.') return true;
    }
    return false;
}
static bool numbers(const u8 *p, size_t n) { // in tracks of data: what GoPro and Sony call it, and kinds of tracks that are about nothing else
    static const struct { const char *is; u8 n; } marks[] = {{"GPS5", 4}, {"GPS9", 4}, {"\x85\x02\0\x18", 4}, {"\x85\x04\0\x18", 4}, {"camm", 4}, {"djmd", 4}, {"dbgi", 4}, {"loci", 4}, {"\xA9xyz", 4}, {"gps0", 4}, {"freeGPS ", 8}, {"brobExif", 8}, {"brobxml ", 8}};
    for (int i = 0; i < COUNT(marks); i++) if (memmem(p, n, marks[i].is, marks[i].n)) return true;
    return false;
}
static bool says_where(const Buf *gone) {
    const u8 *p = (const u8 *)gone->p, *end = p + gone->n;
    if (!gone->n) return false;
    int left = 20000000;
    for (int k = 0; k < 2; k++) for (const u8 *s = p; s < end && (s = memmem(s, (size_t)(end - s), k ? "MM\0*" : "II*\0", 4)); s++) if (exif(s, (size_t)(end - s), &left)) return true;
    return iptc(p, gone->n) || words(p, gone->n) || words_wide(p, gone->n) || position(p, gone->n) || numbers(p, gone->n);
}

bool photo_signed(const void *p, size_t n) { // Content Credentials: a signature over the whole file
    const u8 *end = (const u8 *)p + n;
    for (const u8 *s = p; s < end && (s = memmem(s, (size_t)(end - s), "jumd", 4)); s++) if (memmem(s, MIN((size_t)(end - s), (size_t)40), "c2pa", 4)) return true;
    return n > 12 && !memcmp((const u8 *)p + 4, "JXL ", 4) && memmem(p, n, "brobjumb", 8);
}
PhotoIs photo_bare(const void *p, size_t n, Buf *out) {
    Buf made = {0}, gone = {0};
    const KeepIs is = n ? photo_keep(p, n, &made, &gone) : KEEP_NO_PHOTO;
    int left = 20000000;
    const bool tiff = is == KEEP_WRITTEN && (!memcmp(p, "II*", 3) || !memcmp(p, "MM\0*", 4));
    // What goes is decided by the writer alone: wherever something was written, that goes, also when nothing was found in what was left out. This here only chooses the words
    const PhotoIs r = is == KEEP_NO_PHOTO ? PHOTO_NONE : is == KEEP_UNSURE ? PHOTO_UNSURE : !gone.n && made.n >= n ? PHOTO_CLEAN : says_where(&gone) || (tiff && exif(p, n, &left)) ? PHOTO_PLACE : PHOTO_DETAILS;
    if (out && is == KEEP_WRITTEN) *out = made; else buf_free(&made);
    buf_free(&gone);
    return r;
}

// ── Pictures inside of a text ───────────────────────────────────
void photo_places_in_text(Buf *html) {
    if (!html->n) return;
    const char *const end = html->p + html->n, *from = html->p;
    Buf out = {0};
    for (const char *s = from; s < end && (s = strcasestr(s, "data:"));) {
        const char *stop = s + data_url_end(s, (size_t)(end - s), s > html->p ? s[-1] : 0);
        char type[48];
        Buf in = {0}, bare = {0};
        if (data_url(s, (size_t)(stop - s), type, &in) && photo_bare(in.p, in.n, &bare) > PHOTO_NONE && bare.n) {
            buf_add(&out, from, (size_t)(s - from)), buf_fmt(&out, "data:%s;base64,", type), base64_encode(bare.p, bare.n, false, &out);
            from = stop;
        }
        buf_free(&in), buf_free(&bare);
        s = MAX(stop, s + 5);
    }
    if (!out.n) return;
    buf_add(&out, from, (size_t)(end - from));
    buf_free(html), *html = out;
}
