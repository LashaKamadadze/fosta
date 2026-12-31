// Where a photo was taken stands in it, to a few metres: in its Exif data (the part with the tag 0x8825), in the XMP text beside
// that, and with a phone that keeps a second of film in the picture, in there as well. It is written over where it stands, so
// nothing else in the file moves or changes. Only a PNG has sums over its parts, which are made anew, and old programs that wrote
// the Exif data into it as text: such a text goes whole.
#include "pim/pim.h"

typedef struct { u8 *p; size_t n; bool found, wipe; } Photo; // wipe: not only looked at

// ── Exif: a TIFF file without a picture ─────────────────────────
typedef struct { u8 *p; size_t n; bool big; } Tiff;
static u32 num(const Tiff *t, size_t at, int bytes) { // 0 outside
    u32 v = 0;
    if (at > t->n || t->n - at < (size_t)bytes) return 0;
    for (int i = 0; i < bytes; i++) v |= (u32)t->p[at + (size_t)i] << 8 * (t->big ? bytes - 1 - i : i);
    return v;
}
static bool tiff_at(u8 *p, size_t n, Tiff *t) {
    *t = (Tiff){p, n, n >= 8 && !memcmp(p, "MM\0*", 4)};
    return n >= 8 && (t->big || !memcmp(p, "II*\0", 4));
}
enum { ENTRY = 12, GPS = 0x8825, MORE = 0x8769, MOST_TAGS = 400, MOST_VALUE = 1 << 16 };
static void clear(Tiff *t, size_t at, size_t n) { if (at < t->n) memset(t->p + at, 0, MIN(n, t->n - at)); }
static void gps(Photo *f, Tiff *t, size_t at) {
    static const u8 wide[] = {1, 1, 1, 2, 4, 8, 1, 1, 2, 4, 8, 4, 8};
    const u32 count = num(t, at, 2);
    if (count > MOST_TAGS || at + 2 + count * ENTRY > t->n) return;
    for (u32 i = 0; i < count; i++) {
        const size_t e = at + 2 + i * ENTRY;
        const u32 tag = num(t, e, 2), type = num(t, e + 2, 2);
        const u64 size = (u64)num(t, e + 4, 4) * (type < COUNT(wide) ? wide[type] : 1);
        f->found |= tag == 2 || tag == 4 || tag == 20 || tag == 22 || tag == 27 || tag == 28; // latitude, longitude, of the goal, and in words
        if (f->wipe && size > 4 && size <= MOST_VALUE) clear(t, num(t, e + 8, 4), (size_t)size);
    }
    if (f->wipe) clear(t, at, 2 + count * ENTRY + 4);
}
static void tiff(Photo *f, u8 *p, size_t n) {
    Tiff t;
    if (!tiff_at(p, n, &t)) return;
    size_t next = num(&t, 4, 4), more = 0;
    for (int k = 0; k < 8 && next; k++) {
        const size_t at = next;
        const u32 count = num(&t, at, 2);
        if (at < 8 || !count || count > MOST_TAGS || at + 2 + count * ENTRY + 4 > t.n) next = 0;
        else {
            next = num(&t, at + 2 + count * ENTRY, 4);
            for (u32 i = 0; i < count; i++) {
                const size_t e = at + 2 + i * ENTRY;
                const u32 tag = num(&t, e, 2);
                if (tag == MORE) more = num(&t, e + 8, 4);
                if (tag != GPS) continue;
                const bool before = f->found;
                f->found = false;
                gps(f, &t, num(&t, e + 8, 4));
                if (f->wipe) { // what follows moves up, the way to the next part with it, and it is one less
                    memmove(t.p + e, t.p + e + ENTRY, (count - i - 1) * ENTRY + 4);
                    clear(&t, at + 2 + (count - 1) * ENTRY + 4, ENTRY);
                    t.p[at + (t.big ? 1 : 0)] = (u8)(count - 1), t.p[at + (t.big ? 0 : 1)] = (u8)((count - 1) >> 8);
                }
                f->found |= before;
                break;
            }
        }
        if (!next) next = more, more = 0; // the second list hangs on the first
    }
}

// ── XMP: exif:GPSLatitude="41,43.2N", or <exif:GPSLatitude>…</exif:GPSLatitude> ─
static bool name_char(u8 c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_'; }
static void xmp(Photo *f, u8 *p, size_t n) {
    enum { LONGEST = 4096 };
    u8 *end = p + n;
    for (u8 *s = p; (s = memchr(s, ':', (size_t)(end - s))); s++) {
        if (end - s < 12 || (s[1] | 32) != 'g' || (s[2] | 32) != 'p' || (s[3] | 32) != 's') continue;
        u8 *from = s, *name_end = s + 1, *stop = NULL;
        while (from > p && name_char(from[-1])) from--;
        while (name_end < end && name_char(*name_end)) name_end++;
        if (from == s || from == p || name_end - s > 40 || end - name_end < 3) continue;
        const size_t most = MIN((size_t)(end - name_end), (size_t)LONGEST), len = (size_t)(name_end - from);
        if (from[-1] == '<') { // an element, up to its end
            from--;
            for (u8 *q = name_end; q + 2 + len < name_end + most && !stop; q++) if (q[0] == '<' && q[1] == '/' && !memcmp(q + 2, from + 1, len)) stop = memchr(q, '>', (size_t)(name_end + most - q));
            u8 *shut = memchr(name_end, '>', most);
            if (shut && shut[-1] == '/') stop = shut;
        } else if (from[-1] == ' ' || from[-1] == '\n' || from[-1] == '\t' || from[-1] == '\r') { // an attribute, with its value
            u8 *q = name_end;
            while (q < name_end + most && (*q == '=' || *q == ' ')) q++;
            if (q > name_end && q < name_end + most && (*q == '"' || *q == '\'')) stop = memchr(q + 1, *q, (size_t)(name_end + most - q - 1));
        }
        if (!stop) continue;
        f->found |= name_end - s > 6 && ((s[5] | 32) == 'a' || (s[5] | 32) == 'o') && (s[4] | 32) == 'l'; // GPSLa…, GPSLo…
        if (f->wipe) memset(from, ' ', (size_t)(stop + 1 - from));
        s = stop;
    }
}

// ── JPEG and HEIC: no sums, so each is looked for where it may be ─
static void film(Photo *f) { // "©xyz" in the film that some phones hang behind the picture: +41.7151+044.8271/
    u8 *end = f->p + f->n;
    for (u8 *s = f->p; s < end && (s = memmem(s, (size_t)(end - s), "\xA9xyz", 4)); s++) {
        if (s - f->p < 4 || end - s < 10 || (s[8] != '+' && s[8] != '-')) continue;
        const size_t n = (size_t)s[4] << 8 | s[5];
        if (n < 8 || n > 200 || (size_t)(end - s) < 8 + n) continue;
        f->found = true;
        if (f->wipe) memcpy(s, "free", 4), memset(s + 4, 0, 4 + n);
    }
}
static void anywhere(Photo *f) {
    u8 *end = f->p + f->n;
    for (u8 *s = f->p; s < end && (s = memmem(s, (size_t)(end - s), "Exif\0\0", 6)); s++) { // small pictures inside have their own
        size_t n = MIN((size_t)(end - s - 6), (size_t)1 << 20);
        if (s - f->p >= 4 && s[-4] == 0xFF && s[-3] == 0xE1) n = MIN(n, (size_t)MAX((s[-2] << 8 | s[-1]) - 8, 0)); // in a JPEG its length stands before it
        tiff(f, s + 6, n);
    }
    xmp(f, f->p, f->n);
    film(f);
}

// ── PNG and WebP: parts with a name and a length ────────────────
static u32 be32(const u8 *p) { return (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3]; }
static bool text_tells(const u8 *p, size_t n, const char *type) { // a text in which Exif or XMP is packed
    const u8 *zero = memchr(p, 0, MIN(n, (size_t)80));
    if (!zero) return false;
    const char *key = (const char *)p;
    if (strstr(key, ":GPS")) return true; // ImageMagick writes each of them once more as a text
    const bool raw = str_starts(key, "Raw profile type "), packet = str_eq(key, "XML:com.adobe.xmp");
    if (!raw && !packet) return false;
    size_t at = (size_t)(zero - p) + 1;
    bool packed = !memcmp(type, "zTXt", 4);
    if (packed) at++;
    if (!memcmp(type, "iTXt", 4)) {
        if (n - at < 2) return false;
        packed = p[at], at += 2;
        for (int k = 0; k < 2; k++) { const u8 *z = at < n ? memchr(p + at, 0, n - at) : NULL; if (!z) return false; at = (size_t)(z - p) + 1; }
    }
    if (at >= n) return false;
    Buf b = {0};
    if (!packed) buf_add(&b, p + at, n - at);
    else if (!zlib_inflate(p + at, n - at, &b, 4 << 20)) { buf_free(&b); return false; }
    Photo in = {0};
    if (raw && b.p) { // "\nexif\n     1234\n4578…", in hexadecimal digits
        const char *s = b.p, *end = b.p + b.n;
        for (int lines = 0; s < end && lines < 3; s++) lines += *s == '\n';
        Buf bytes = {0};
        for (int high = -1; s < end; s++) { const int v = hex_value(*s); if (v < 0) continue; if (high < 0) high = v; else buf_ch(&bytes, (char)(high << 4 | v)), high = -1; }
        in.p = (u8 *)bytes.p, in.n = bytes.n;
        if (in.p) anywhere(&in), tiff(&in, in.p, in.n);
        buf_free(&bytes);
    } else if (b.p) in.p = (u8 *)b.p, in.n = b.n, xmp(&in, in.p, in.n);
    buf_free(&b);
    return in.found;
}
static void png(Photo *f) {
    size_t to = 8;
    for (size_t at = 8; f->n - at >= 12;) {
        u8 *c = f->p + at;
        const size_t n = be32(c);
        if (n > f->n - at - 12) { memmove(f->p + to, c, f->n - at); to += f->n - at; f->n = to; return; } // damaged: the rest as it is
        const bool text = !memcmp(c + 4, "tEXt", 4) || !memcmp(c + 4, "zTXt", 4) || !memcmp(c + 4, "iTXt", 4);
        const bool plain = !memcmp(c + 4, "iTXt", 4) && n > 20 && !memcmp(c + 8, "XML:com.adobe.xmp\0", 18) && !c[26];
        bool gone = false;
        if (!memcmp(c + 4, "eXIf", 4)) tiff(f, c + 8, n);
        else if (plain) xmp(f, c + 8, n);
        else if (text && text_tells(c + 8, n, (const char *)c + 4)) f->found = true, gone = f->wipe;
        if (f->wipe && (plain || !memcmp(c + 4, "eXIf", 4))) {
            const u32 sum = crc32_of(c + 4, n + 4, 0);
            for (int i = 0; i < 4; i++) c[8 + n + (size_t)i] = (u8)(sum >> (24 - 8 * i));
        }
        if (!gone) { if (to != at) memmove(f->p + to, c, n + 12); to += n + 12; }
        at += n + 12;
        if (f->n - at < 12) { memmove(f->p + to, f->p + at, f->n - at); to += f->n - at; break; }
    }
    if (f->wipe) f->n = to;
}
static void webp(Photo *f) {
    for (size_t at = 12; f->n - at >= 8;) {
        u8 *c = f->p + at;
        const size_t n = (size_t)c[4] | (size_t)c[5] << 8 | (size_t)c[6] << 16 | (size_t)c[7] << 24;
        if (n > f->n - at - 8) return;
        if (!memcmp(c, "EXIF", 4)) { const size_t skip = n > 6 && !memcmp(c + 8, "Exif\0\0", 6) ? 6 : 0; tiff(f, c + 8 + skip, n - skip); }
        if (!memcmp(c, "XMP ", 4)) xmp(f, c + 8, n);
        at += 8 + n + (n & 1);
        if (at > f->n) return;
    }
}
static void look(Photo *f) {
    if (f->n > 8 && !memcmp(f->p, "\x89PNG\r\n\x1A\n", 8)) png(f);
    else if (f->n > 12 && !memcmp(f->p, "RIFF", 4) && !memcmp(f->p + 8, "WEBP", 4)) webp(f);
    else if (f->n > 12 && (!memcmp(f->p, "\xFF\xD8\xFF", 3) || !memcmp(f->p + 4, "ftyp", 4))) anywhere(f);
}
bool photo_signed(const void *p, size_t n) { // Content Credentials: a signature over the whole file
    const u8 *end = (const u8 *)p + n;
    for (const u8 *s = p; s < end && (s = memmem(s, (size_t)(end - s), "jumd", 4)); s++) if (memmem(s, MIN((size_t)(end - s), (size_t)40), "c2pa", 4)) return true;
    return false;
}
PhotoPlace photo_place_out(Buf *b, bool only_look) {
    Photo f = {.p = (u8 *)b->p, .n = b->n, .wipe = false};
    if (!b->n) return PHOTO_NOWHERE;
    look(&f);
    if (!f.found) return PHOTO_NOWHERE;
    if (only_look) return PHOTO_PLACE_THERE;
    f.found = false, f.wipe = true;
    look(&f);
    b->n = f.n;
    f = (Photo){.p = (u8 *)b->p, .n = b->n};
    look(&f);
    return f.found ? PHOTO_PLACE_THERE : PHOTO_PLACE_GONE;
}
