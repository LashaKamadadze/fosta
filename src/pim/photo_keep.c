// A photo or a film is written anew from the parts that are needed to show it: size, colours, how it is turned, the picture, the frames, the sound. Each of them stands
// here by its name. Whatever else is in the file is left out without being understood: Exif, XMP, IPTC, comments, what the maker wrote, tracks of data, what hangs
// behind it. Nothing is looked for in the picture itself, and nothing in it changes. Where this list is not certain (raw files, .mkv, .avi, something broken), nothing
// is written, and it is said that it could not be checked
#include "pim/photo.h"

typedef struct { const u8 *p; size_t n; Buf out, *gone; bool unsure, other; int turned; u64 taken; } Keep; // taken: see takes. gone: what was left out, one part behind the other, for photo_place.c to look at. other: it is no photo and no film after all. turned: 1 to 8, as Exif counts
static u32 be16(const u8 *p) { return (u32)p[0] << 8 | p[1]; }
static u32 be32(const u8 *p) { return be16(p) << 16 | be16(p + 2); }
static u64 be64(const u8 *p) { return (u64)be32(p) << 32 | be32(p + 4); }
static u32 le16(const u8 *p) { return (u32)p[1] << 8 | p[0]; }
static u32 le32(const u8 *p) { return le16(p + 2) << 16 | le16(p); }
static const u8 NOTHING[64];
static void put(Buf *b, u64 v, int bytes) { for (int i = bytes; i--;) buf_ch(b, (char)(v >> 8 * i)); }
static void put_le(Buf *b, u64 v, int bytes) { for (int i = 0; i < bytes; i++) buf_ch(b, (char)(v >> 8 * i)); }
static void left_out(Keep *k, const void *p, size_t n) { buf_add(k->gone, "\0\0\0\0", 4), buf_add(k->gone, p, n), buf_ch(k->gone, 0); }
static bool takes(Keep *k, u64 n) { k->unsure |= (k->taken += n) > k->n; return !k->unsure; } // before a piece is copied. No file shows more than it has: pieces that lie one over the other could make gigabytes of a few bytes
static bool is(const u8 *p, const char *name) { return !memcmp(p, name, 4); }
static bool one_of(const u8 *p, const char *names) { for (; *names; names += 4) if (is(p, names)) return true; return false; } // names of four letters, one behind the other

// ── How it is turned: all that is written anew of Exif ──────────
int photo_turned(const u8 *p, size_t n) { // in a TIFF; 1 when nothing is said
    if (n < 14) return 1; // as generous as whoever shows it (image_jpeg.c): else it would be turned in another way afterwards
    u32 (*const two)(const u8 *) = *p == 'I' ? le16 : be16, (*const four)(const u8 *) = *p == 'I' ? le32 : be32;
    const size_t at = four(p + 4);
    if (at < 8 || at > n - 2) return 1;
    for (size_t i = 0; i < two(p + at) && at + 2 + 12 * (i + 1) <= n; i++) {
        const u8 *e = p + at + 2 + 12 * i;
        if (two(e) == 0x112) return two(e + 8) >= 1 && two(e + 8) <= 8 ? (int)two(e + 8) : 1;
    }
    return 1;
}
static bool ours(const u8 *p, size_t n) { return n == 26 && !memcmp(p, "II*\0\x08\0\0\0\x01\0\x12\x01\x03\0\x01\0\0\0", 18) && p[18] >= 1 && p[18] <= 8 && !memcmp(p + 19, NOTHING, 7); } // just what exif writes: nothing that would have to go
static void exif(Buf *b, int turned) { buf_add(b, "II*\0\x08\0\0\0\x01\0\x12\x01\x03\0\x01\0\0\0", 18), put_le(b, (u64)turned, 4), put_le(b, 0, 4); }

// ── ICC: a profile of colours, by the names of its tables ───────
static void profile(Keep *k, const u8 *p, size_t n, Buf *out) { // what is no colour in it becomes zeros: nothing moves
    static const char names[] = "rXYZgXYZbXYZrTRCgTRCbTRCwtptbkptkTRCchadlumimeastechviewA2B0A2B1A2B2B2A0B2A1B2A2D2B0D2B1D2B2D2B3B2D0B2D1B2D2B2D3gamtpre0pre1pre2cicpaabgaaggaargvcgtndinchrm";
    if (n < 132 || be32(p) > n || be32(p + 128) > (n - 132) / 12) { k->unsure = true; return; }
    const u32 count = be32(p + 128);
    const size_t at = out->n;
    buf_add(out, p, 48), buf_add(out, NOTHING, 16), buf_add(out, p + 64, 16), buf_add(out, NOTHING, 48), buf_add(out, p + 128, 4); // without the maker of the device, its model and the sum
    for (size_t i = 132 + 12 * (size_t)count; i < n; i++) buf_ch(out, 0);
    Buf list = {0}, all = {0};
    for (u32 i = 0; i < count; i++) {
        const u8 *e = p + 132 + 12 * i;
        const size_t from = be32(e + 4), len = be32(e + 8);
        if (from > n || len > n - from || from < 132) { k->unsure = true; continue; }
        buf_add(&list, e, 12);
        if (one_of(e, names)) continue;
        const bool text = is(e, "desc") || is(e, "cprt"); // must be there, and may be empty
        if (!text) left_out(k, p + from, len);
    }
    buf_add(&all, out->p + at, 132), buf_add(&all, list.p, list.n);
    while (all.n < n) buf_ch(&all, 0);
    for (u32 i = 0; i < count && !k->unsure; i++) {
        const u8 *e = p + 132 + 12 * i;
        const size_t from = be32(e + 4), len = be32(e + 8);
        if (one_of(e, names)) memcpy(all.p + from, p + from, len);
        else if (is(e, "desc") || is(e, "cprt")) { if (len >= 28 && is(p + from, "mluc")) memcpy(all.p + from, "mluc\0\0\0\0\0\0\0\0\0\0\0\x0C", 16); else if (len >= 12) memcpy(all.p + from, is(p + from, "desc") ? "desc\0\0\0\0\0\0\0\x01" : "text\0\0\0\0\0\0\0\0", 12); }
    }
    out->n = at, buf_add(out, all.p, n);
    buf_free(&list), buf_free(&all);
}

// ── JPEG ────────────────────────────────────────────────────────
enum { TABLES = 1, INSIDE = 2 }; // INSIDE: a strip of a TIFF: nothing is written that was not in it, and the tables may stand elsewhere
static size_t jpeg(Keep *k, const u8 *p, size_t n, int how) { // how much of it was the picture; 0: it is broken
    size_t at = 2;
    bool begun = false, head = false;
    Buf *out = &k->out, icc = {0};
    Vec(size_t) parts = {0}; // of a profile: where each begins in `icc`
    size_t app = 0;
    if (n < 4 || p[0] != 0xFF || p[1] != 0xD8) return 0;
    buf_add(out, p, 2), app = out->n;
    for (;;) {
        while (at + 1 < n && p[at] == 0xFF && p[at + 1] == 0xFF) at++;
        if (at + 2 > n || p[at] != 0xFF) goto broken;
        const u8 m = p[at + 1];
        if (m == 0xD9) { buf_add(out, p + at, 2), at += 2; break; }
        if (at + 4 > n || (m >= 0xD0 && m <= 0xD8) || m < 0xC0) goto broken;
        const size_t len = be16(p + at + 2);
        if (len < 2 || len > n - at - 2) goto broken;
        const u8 *in = p + at + 4;
        const size_t has = len - 2;
        const bool frame = m >= 0xC0 && m <= 0xCF && m != 0xC4 && m != 0xC8 && m != 0xCC;
        if (m == 0xE0 && has >= 14 && !memcmp(in, "JFIF", 5) && !head && !(how & INSIDE)) {
            buf_add(out, "\xFF\xE0\0\x10", 4), buf_add(out, in, 12), put(out, 0, 2), app = out->n; // without the small picture
            if (has > 14) left_out(k, in + 14, has - 14);
        } else if (m == 0xEE && has >= 12 && !memcmp(in, "Adobe", 5)) buf_add(out, "\xFF\xEE\0\x0E", 4), buf_add(out, in, 12); // how the colours are mixed
        else if (m == 0xE2 && has > 14 && !memcmp(in, "ICC_PROFILE", 12)) { if (in[12] != parts.n + 1) k->unsure = true; vec_push(&parts, icc.n); buf_add(&icc, in + 14, has - 14); }
        else if ((m >= 0xE0 && m <= 0xEF) || m == 0xFE) {
            if (m == 0xE1 && has > 6 && !memcmp(in, "Exif\0\0", 6) && k->turned == 1) k->turned = photo_turned(in + 6, has - 6);
            if (m != 0xE1 || has != 32 || memcmp(in, "Exif\0\0", 6) || !ours(in + 6, 26)) left_out(k, in, has);
        } else if (frame || m == 0xC4 || m == 0xCC || m == 0xDB || m == 0xDC || m == 0xDD || m == 0xDA) {
            if (frame && has < 6) goto broken;
            head |= frame, begun |= m == 0xDA;
            buf_add(out, p + at, 2 + len);
        } else left_out(k, in, has); // nobody knows what it is, so it is not needed
        at += 2 + len;
        if (m != 0xDA) continue;
        if (!head) goto broken;
        size_t end = at; // the picture itself: up to a mark that is none of its own
        while (end < n) { const u8 *q = memchr(p + end, 0xFF, n - end); if (!q || q + 1 >= p + n) { end = n; break; } end = (size_t)(q - p); if (q[1] && (q[1] < 0xD0 || q[1] > 0xD7) && q[1] != 0xFF) break; end += 1 + (q[1] != 0xFF); }
        buf_add(out, p + at, end - at);
        at = end;
        if (end == n) { buf_add(out, "\xFF\xD9", 2); break; } // it was cut off: shown up to there
    }
    if (!(how & TABLES) && (!head || !begun)) goto broken;
    if (icc.n || (k->turned != 1 && !how)) {
        Buf front = {0}, clean = {0}, all = {0};
        if (k->turned != 1 && !how) { Buf e = {0}; exif(&e, k->turned); buf_add(&front, "\xFF\xE1", 2), put(&front, 2 + 6 + e.n, 2), buf_add(&front, "Exif\0\0", 6), buf_add(&front, e.p, e.n); buf_free(&e); }
        if (icc.n) profile(k, (const u8 *)icc.p, icc.n, &clean);
        for (int i = 0; i < parts.n && clean.n == icc.n; i++) {
            const size_t from = parts.v[i], to = i + 1 < parts.n ? parts.v[i + 1] : icc.n;
            buf_add(&front, "\xFF\xE2", 2), put(&front, 2 + 14 + to - from, 2), buf_add(&front, "ICC_PROFILE", 12), put(&front, (u64)i + 1, 1), put(&front, (u64)parts.n, 1), buf_add(&front, clean.p + from, to - from);
        }
        buf_add(&all, out->p, app), buf_add(&all, front.p, front.n), buf_add(&all, out->p + app, out->n - app);
        buf_free(out), *out = all;
        buf_free(&front), buf_free(&clean);
    }
    buf_free(&icc), vec_free(&parts);
    return at;
broken:
    buf_free(&icc), vec_free(&parts);
    return 0;
}
static void jpeg_file(Keep *k) {
    const size_t used = jpeg(k, k->p, k->n, 0);
    if (!used) k->unsure = true;
    else if (used < k->n) left_out(k, k->p + used, k->n - used); // a second picture, the seconds before it as a film, what the maker hangs on
}

// ── PNG ─────────────────────────────────────────────────────────
static void chunk(Buf *out, const u8 *name, const void *p, size_t n) {
    put(out, n, 4), buf_add(out, name, 4), buf_add(out, p, n), put(out, crc32_of(p, n, crc32_of(name, 4, 0)), 4);
}
static void png(Keep *k) {
    size_t at = 8;
    bool ended = false, pixels = false;
    buf_add(&k->out, k->p, 8);
    for (const u8 *c; !ended && k->n - at >= 12; at += 12 + be32(c)) {
        c = k->p + at;
        const size_t n = be32(c);
        if (n > k->n - at - 12) break;
        const u8 *in = c + 8;
        if (is(c + 4, "IDAT") && !pixels) { // all that stands before the pixels has been seen
            pixels = true;
            if (k->turned != 1) { Buf e = {0}; exif(&e, k->turned); chunk(&k->out, (const u8 *)"eXIf", e.p, e.n); buf_free(&e); }
        }
        if (is(c + 4, "iCCP")) { // its name is a text, and so are parts of what is in it
            const u8 *zero = memchr(in, 0, MIN(n, (size_t)80));
            Buf icc = {0}, clean = {0}, all = {0};
            if (zero && zero + 2 < in + n && zlib_inflate(zero + 2, (size_t)(in + n - zero - 2), &icc, 16 << 20)) profile(k, (const u8 *)icc.p, icc.n, &clean);
            else k->unsure = true;
            if (clean.n) buf_add(&all, "icc\0\0", 5), zlib_deflate((const u8 *)clean.p, clean.n, &all), chunk(&k->out, c + 4, all.p, all.n);
            buf_free(&icc), buf_free(&clean), buf_free(&all);
        } else if (one_of(c + 4, "IHDRPLTEIDATIENDtRNScHRMgAMAsRGBcICPmDCVcLLIsBITbKGDpHYsacTLfcTLfdAT")) {
            static const struct { const char *name; size_t most; } sizes[] = {{"IHDR", 13}, {"PLTE", 768}, {"IEND", 0}, {"tRNS", 256}, {"cHRM", 32}, {"gAMA", 4}, {"sRGB", 1}, {"cICP", 4}, {"mDCV", 24}, {"cLLI", 8}, {"sBIT", 4}, {"bKGD", 6}, {"pHYs", 9}, {"acTL", 8}, {"fcTL", 26}};
            for (int i = 0; i < COUNT(sizes); i++) k->unsure |= is(c + 4, sizes[i].name) && n > sizes[i].most;
            chunk(&k->out, c + 4, in, n);
        } else {
            if (!(c[4] & 32)) k->unsure = true; // one that whoever shows the picture has to understand
            if (is(c + 4, "eXIf") && k->turned == 1 && !pixels) k->turned = photo_turned(in, n);
            if (!is(c + 4, "eXIf") || pixels || !ours(in, n)) left_out(k, c + 4, n + 4);
        }
        ended = is(c + 4, "IEND");
    }
    k->unsure |= !ended || !pixels;
    if (ended && at < k->n) left_out(k, k->p + at, k->n - at);
}

// ── WebP ────────────────────────────────────────────────────────
static void riff(Buf *out, const u8 *name, const void *p, size_t n) { buf_add(out, name, 4), put_le(out, n, 4), buf_add(out, p, n); if (n & 1) buf_ch(out, 0); }
static void webp(Keep *k) {
    const size_t all = MIN(k->n, 8 + (size_t)le32(k->p + 4));
    Buf body = {0};
    bool picture = false;
    for (size_t at = 12; at < all; ) {
        const u8 *c = k->p + at;
        if (all - at < 8 || le32(c + 4) > all - at - 8) { k->unsure = true; break; }
        const size_t n = le32(c + 4);
        if (is(c, "VP8X") && n == 10) { Buf x = {0}; buf_add(&x, c + 8, 10), x.p[0] &= 0x32, x.p[1] = x.p[2] = x.p[3] = 0; riff(&body, c, x.p, 10); buf_free(&x); } // ICC, alpha, frames; no Exif, no XMP
        else if (is(c, "ICCP")) { Buf clean = {0}; profile(k, c + 8, n, &clean); riff(&body, c, clean.p, clean.n); buf_free(&clean); }
        else if (is(c, "ANMF") && n > 24) {
            Buf frame = {0};
            buf_add(&frame, c + 8, 16);
            for (size_t i = 16; i < n;) {
                const u8 *q = c + 8 + i;
                if (n - i < 8 || le32(q + 4) > n - i - 8) { k->unsure = true; break; }
                if (one_of(q, "ALPHVP8 VP8L")) riff(&frame, q, q + 8, le32(q + 4)), picture = true; else left_out(k, q, 8 + (size_t)le32(q + 4));
                i += 8 + le32(q + 4) + (le32(q + 4) & 1);
            }
            riff(&body, c, frame.p, frame.n), buf_free(&frame);
        } else if (one_of(c, "VP8 VP8LALPHANIM")) picture |= c[3] == ' ' || c[3] == 'L', riff(&body, c, c + 8, n);
        else { if (is(c, "EXIF")) k->turned = photo_turned(c + 8 + (n > 6 && !memcmp(c + 8, "Exif\0\0", 6) ? 6 : 0), n - (n > 6 && !memcmp(c + 8, "Exif\0\0", 6) ? 6 : 0)); if (!is(c, "EXIF") || !ours(c + 8, n)) left_out(k, c, 8 + n); }
        at += 8 + n + (n & 1);
    }
    if (k->turned != 1 && body.n > 18 && is((const u8 *)body.p, "VP8X")) { Buf e = {0}; exif(&e, k->turned); body.p[8] |= 8; riff(&body, (const u8 *)"EXIF", e.p, e.n); buf_free(&e); }
    k->unsure |= !picture;
    buf_str(&k->out, "RIFF"), put_le(&k->out, 4 + body.n, 4), buf_str(&k->out, "WEBP"), buf_add(&k->out, body.p, body.n);
    if (all + (all & 1) < k->n) left_out(k, k->p + all, k->n - all);
    buf_free(&body);
}

// ── GIF ─────────────────────────────────────────────────────────
static size_t blocks(const u8 *p, size_t n, size_t at) { // behind them; 0: they go on behind the end
    while (at < n && p[at]) at += 1u + p[at];
    return at < n ? at + 1 : 0;
}
static void gif(Keep *k) {
    const u8 *p = k->p;
    const size_t n = k->n;
    size_t at = 13 + (n > 13 && p[10] & 0x80 ? (size_t)3 << ((p[10] & 7) + 1) : 0);
    if (n < 14 || at >= n) { k->unsure = true; return; }
    buf_add(&k->out, p, at);
    while (at < n && p[at] != 0x3B) {
        size_t end = 0;
        bool keep = false;
        if (p[at] == 0x2C && n - at > 11) { const size_t data = at + 10 + (p[at + 9] & 0x80 ? (size_t)3 << ((p[at + 9] & 7) + 1) : 0) + 1; end = data < n ? blocks(p, n, data) : 0, keep = true; }
        else if (p[at] == 0x21 && n - at > 3) {
            end = blocks(p, n, at + 2);
            keep = (p[at + 1] == 0xF9 && p[at + 2] == 4 && !p[at + 7]) || (p[at + 1] == 0xFF && p[at + 2] == 11 && (!memcmp(p + at + 3, "NETSCAPE2.0", 11) || !memcmp(p + at + 3, "ANIMEXTS1.0", 11)) && end == at + 19); // how long it stands, how often it runs
        }
        if (!end) { k->unsure = true; return; }
        if (keep) buf_add(&k->out, p + at, end - at); else left_out(k, p + at, end - at);
        at = end;
    }
    buf_ch(&k->out, 0x3B);
    if (at + 1 < n) left_out(k, p + at + 1, n - at - 1);
}

// ── BMP ─────────────────────────────────────────────────────────
static void bmp(Keep *k) {
    const u8 *p = k->p;
    const size_t n = k->n, head = n > 54 ? le32(p + 14) : 0, from = n > 54 ? le32(p + 10) : 0;
    if ((head != 40 && head != 108 && head != 124 && head != 52 && head != 56) || from < 14 + head || from > n) { k->unsure = true; return; }
    const i64 w = (i32)le32(p + 18), h = llabs((i64)(i32)le32(p + 22));
    const u32 bits = le16(p + 28), how = le32(p + 30), colours = le32(p + 46) ? le32(p + 46) : bits <= 8 ? 1u << bits : 0;
    const u64 size = how == 1 || how == 2 ? le32(p + 34) : w > 0 ? (((u64)w * bits + 31) / 32 * 4) * (u64)h : 0, table = 14 + head + 4 * (u64)colours + (how == 3 && head == 40 ? 12 : 0);
    if (!size || size > n - from || colours > 256 || table > from || (how > 3 && how != 6) || (head == 124 && (is(p + 70, "DEKL") || is(p + 70, "DEBM")))) { k->unsure = true; return; } // the last: a profile, or the way to one
    buf_add(&k->out, p, (size_t)table);
    while (k->out.n < from) buf_ch(&k->out, 0);
    for (size_t i = (size_t)table; i < from; i++) if (p[i]) { left_out(k, p + table, from - (size_t)table); break; }
    buf_add(&k->out, p + from, (size_t)size);
    if (n > from + size + 3) left_out(k, p + from + size, n - from - (size_t)size);
    for (int i = 0; i < 4; i++) k->out.p[2 + i] = (char)(k->out.n >> 8 * i);
}

// ── TIFF ────────────────────────────────────────────────────────
typedef struct { const u8 *p; size_t n; bool big, wide; } Tiff; // big: the large end first; wide: eight bytes to a place
static u64 num(const Tiff *t, u64 at, int bytes) { // 0 outside
    u64 v = 0;
    if (at > t->n || t->n - at < (size_t)bytes) return 0;
    for (int i = 0; i < bytes; i++) v |= (u64)t->p[at + (u64)i] << 8 * (t->big ? bytes - 1 - i : i);
    return v;
}
static void put_num(Keep *k, const Tiff *t, u64 v, int bytes) { if (t->big) put(&k->out, v, bytes); else put_le(&k->out, v, bytes); }
static void tiff_page(Keep *k, const Tiff *t, u64 at, size_t *link) {
    enum { NEEDED = 1, PLACES = 2, SIZES = 4 };
    static const struct { u16 tag, kind; } tags[] = {{254, 0}, {255, 0}, {256, NEEDED}, {257, NEEDED}, {258, 0}, {259, 0}, {262, NEEDED}, {263, 0}, {264, 0}, {265, 0}, {266, 0}, {273, PLACES}, {274, 0}, {277, 0}, {278, 0}, {279, SIZES}, {280, 0}, {281, 0},
        {282, 0}, {283, 0}, {284, 0}, {290, 0}, {291, 0}, {292, 0}, {293, 0}, {296, 0}, {297, 0}, {301, 0}, {317, 0}, {318, 0}, {319, 0}, {320, 0}, {321, 0}, {322, 0}, {323, 0}, {324, PLACES}, {325, SIZES}, {326, 0}, {327, 0}, {328, 0}, {332, 0}, {334, 0},
        {336, 0}, {338, 0}, {339, 0}, {340, 0}, {341, 0}, {342, 0}, {347, 0}, {529, 0}, {530, 0}, {531, 0}, {532, 0}, {34675, 0}};
    static const u8 sizes[] = {0, 1, 1, 2, 4, 8, 1, 1, 2, 4, 8, 4, 8, 4, 0, 0, 8};
    static const u16 packed[] = {1, 2, 3, 4, 5, 7, 8, 32773, 32946, 34925, 50000};
    typedef struct { u16 tag, type; u64 count, at; size_t n; int kind; } Entry;
    const int w = t->wide ? 8 : 4, each = t->wide ? 20 : 12, head = t->wide ? 8 : 2;
    const u64 count = num(t, at, head);
    Vec(Entry) v = {0};
    const Entry *places = NULL, *lens = NULL;
    u64 how = 1, seen = 0, shown = 0;
    if (at < 8 || at >= t->n || count > (t->n - at) / (u64)each || !count) { k->unsure = true; return; }
    for (u64 i = 0; i < count; i++) {
        const u64 e = at + (u64)head + i * (u64)each;
        const u16 tag = (u16)num(t, e, 2), type = (u16)num(t, e + 2, 2);
        const u64 many = num(t, e + 4, w), one = type < COUNT(sizes) ? sizes[type] : 0;
        const u64 size = many > t->n ? t->n + 1 : many * one, from = size <= (u64)w ? e + 4 + (u64)w : num(t, e + 4 + (u64)w, w);
        int kind = -1;
        for (int q = 0; q < COUNT(tags); q++) if (tags[q].tag == tag) kind = tags[q].kind;
        if (tag == 330 || tag == 50706 || tag == 34310 || tag == 33421) k->unsure = true; // pictures inside, as raw files have them
        if (from > t->n || size > t->n - from) { if (kind >= 0) k->unsure = true; else left_out(k, t->p + e, (size_t)each); continue; }
        if (kind < 0) { left_out(k, t->p + from, (size_t)size); if (tag == 0x8825 && t->wide) left_out(k, "gpslatitude", 11); continue; }
        if (!size || (type == 16 && !(kind & (PLACES | SIZES)))) k->unsure = true;
        if (tag == 259) how = num(t, from, type == 3 ? 2 : 4);
        if (tag == 262) shown = num(t, from, type == 3 ? 2 : 4);
        seen += kind == NEEDED;
        vec_push(&v, ((Entry){tag, type, many, from, (size_t)size, kind}));
    }
    bool known = false;
    for (int i = 0; i < COUNT(packed); i++) known |= packed[i] == how;
    for (int i = 0; i < v.n; i++) { if (v.v[i].kind & PLACES) places = places ? k->unsure = true, places : &v.v[i]; if (v.v[i].kind & SIZES) lens = lens ? k->unsure = true, lens : &v.v[i]; }
    if (!known || seen != 3 || shown > 10 || !places || !lens || places->count != lens->count || k->unsure) { k->unsure = true; vec_free(&v); return; }
    Vec(u64) where = {0}, long_ = {0};
    for (u64 i = 0; i < places->count; i++) {
        const int a = sizes[places->type], b = sizes[lens->type];
        const u64 from = num(t, places->at + i * (u64)a, a), len = num(t, lens->at + i * (u64)b, b);
        if (from > t->n || len > t->n - from) k->unsure = true;
        if (k->unsure || !takes(k, len)) break;
        if (k->out.n & 1) buf_ch(&k->out, 0);
        const size_t start = k->out.n;
        if (how == 7 && len) { if (jpeg(k, t->p + from, (size_t)len, TABLES | INSIDE) == 0) { k->unsure = true; break; } } // each strip is one of its own
        else buf_add(&k->out, t->p + from, (size_t)len);
        vec_push(&where, start), vec_push(&long_, k->out.n - start);
    }
    Vec(u64) blob = {0};
    for (int i = 0; i < v.n && !k->unsure; i++) {
        const Entry *e = &v.v[i];
        if (!takes(k, e->n)) break;
        if (k->out.n & 1) buf_ch(&k->out, 0);
        vec_push(&blob, k->out.n);
        if (e->kind & (PLACES | SIZES)) { if (e->count > 1) for (u64 q = 0; q < e->count; q++) put_num(k, t, e->kind & PLACES ? where.v[q] : long_.v[q], 4); }
        else if (e->tag == 347) { if (jpeg(k, t->p + e->at, e->n, TABLES | INSIDE) == 0) k->unsure = true; }
        else if (e->tag == 34675) profile(k, t->p + e->at, e->n, &k->out);
        else if (e->n > 4) buf_add(&k->out, t->p + e->at, e->n);
    }
    if (!k->unsure && k->out.n < 0xF0000000u) {
        if (k->out.n & 1) buf_ch(&k->out, 0);
        const size_t list = k->out.n;
        for (int i = 0; i < 4; i++) k->out.p[*link + (size_t)i] = (char)(list >> 8 * (t->big ? 3 - i : i));
        put_num(k, t, (u64)v.n, 2);
        for (int i = 0; i < v.n; i++) {
            const Entry *e = &v.v[i];
            const bool place = e->kind & (PLACES | SIZES);
            const u64 n = place ? e->count * 4 : e->tag == 347 || e->tag == 34675 ? (i + 1 < v.n ? blob.v[i + 1] : list) - blob.v[i] : e->n; // tables may have become shorter
            put_num(k, t, e->tag, 2), put_num(k, t, place ? 4 : e->type, 2), put_num(k, t, e->tag == 347 ? n : e->count, 4);
            if (n > 4) put_num(k, t, blob.v[i], 4);
            else if (place) put_num(k, t, e->kind & PLACES ? where.v[0] : long_.v[0], 4);
            else { buf_add(&k->out, t->p + e->at, (size_t)n); for (u64 q = n; q < 4; q++) buf_ch(&k->out, 0); }
        }
        *link = k->out.n, put(&k->out, 0, 4);
    } else k->unsure = true;
    vec_free(&v), vec_free(&where), vec_free(&long_), vec_free(&blob);
}
static void tiff(Keep *k) {
    Tiff t = {k->p, k->n, k->p[0] == 'M', k->p[k->p[0] == 'M' ? 3 : 2] == 43};
    enum { MOST = 5000 };
    size_t link = 4;
    u64 at = num(&t, t.wide ? 8 : 4, t.wide ? 8 : 4);
    if (is(k->p + 8, "CR\2\0") || is(k->p + 8, "IIII") || is(k->p + 8, "MMMM")) k->unsure = true; // raw, from Canon and Phase One
    buf_add(&k->out, t.big ? "MM\0*\0\0\0\0" : "II*\0\0\0\0\0", 8);
    Vec(u64) pages = {0};
    while (at && !k->unsure) {
        for (int i = 0; i < pages.n; i++) k->unsure |= pages.v[i] == at; // in a circle
        if (k->unsure || pages.n >= MOST) { k->unsure = true; break; }
        vec_push(&pages, at);
        tiff_page(k, &t, at, &link);
        at = num(&t, at + (t.wide ? 8 + 20 * num(&t, at, 8) : 2 + 12 * num(&t, at, 2)), t.wide ? 8 : 4);
    }
    k->unsure |= !pages.n;
    vec_free(&pages);
    if (k->n > 2 * k->out.n + 200000) k->unsure = true; // most of it is something else, and perhaps the picture itself: another kind of raw file
    if (!k->unsure && !k->gone->n && k->n > k->out.n + 64) left_out(k, "room", 4); // something lay there that no page names
}

// ── Boxes: HEIC, AVIF, .mp4, .mov, .3gp, JPEG XL, JPEG 2000 ─────
typedef struct { const u8 *box, *in, *end; } Box; // box: with its length and name; in: what is in it
static bool atom(const u8 *p, const u8 *end, Box *b) {
    if (p >= end || end - p < 8) return false;
    u64 n = be32(p);
    b->box = p, b->in = p + 8;
    if (n == 1) { if (end - p < 16) return false; n = be64(p + 8), b->in = p + 16; }
    if (!n) n = (u64)(end - p);
    if (n < (u64)(b->in - p) || n > (u64)(end - p)) return false;
    b->end = p + n;
    return true;
}
static size_t len_of(const Box *b) { return (size_t)(b->end - b->in); }
static bool child(const Box *of, const char *name, Box *out) {
    const u8 *const end = of->end;
    for (const u8 *p = of->in; p < end && atom(p, end, out); p = out->end) if (is(out->box + 4, name)) return true;
    return false;
}
static void drop(Keep *k, const Box *b) { left_out(k, b->box, (size_t)(b->end - b->box)); }
static size_t open_(Buf *o, const char *name) { const size_t at = o->n; put(o, 0, 4), buf_str(o, name); return at; }
static void close_(Buf *o, size_t at) { const size_t n = o->n - at; for (int i = 0; i < 4; i++) o->p[at + (size_t)i] = (char)(n >> 8 * (3 - i)); }
static void whole(Buf *o, const Box *b) { const size_t at = open_(o, ""); buf_add(o, b->box + 4, 4), buf_add(o, b->in, len_of(b)), close_(o, at); }
static void handler(Buf *o, const char *kind, const u8 *made) { const size_t at = open_(o, "hdlr"); put(o, 0, 4), buf_add(o, made, 4), buf_str(o, kind), put(o, 0, 8), put(o, 0, 5), close_(o, at); }

// The stream of a picture is made of units. Those that only say something about it are left out, but for what tells how to show it
enum { H264, HEVC, AV1, PLAIN };
static bool message_shows(const u8 *p, size_t n) { // SEI: every message in it is about time or light. Words of the maker, and the place that camcorders write there, are others
    size_t at = 0;
    while (n - at > 1) {
        u32 kind = 0, len = 0;
        while (at < n && p[at] == 0xFF) kind += 255, at++;
        if (at >= n) return false;
        kind += p[at++];
        while (at < n && p[at] == 0xFF) len += 255, at++;
        if (at >= n) return false;
        len += p[at++];
        if (kind != 0 && kind != 1 && kind != 6 && kind != 45 && kind != 129 && kind != 136 && kind != 137 && kind != 144 && kind != 147) return false;
        if (len > n - at) return false;
        at += len;
    }
    return true;
}
static bool av1_units(Keep *k, const u8 *p, size_t n, Buf *out) {
    for (size_t at = 0; at < n;) {
        const int kind = p[at] >> 3 & 15, more = p[at] >> 2 & 1;
        size_t head = at + 1 + (size_t)more, len = 0;
        if (head > n) return false;
        if (p[at] & 2) { int shift = 0; for (;; head++, shift += 7) { if (head >= n || shift > 28) return false; len |= (size_t)(p[head] & 127) << shift; if (!(p[head] & 128)) { head++; break; } } }
        else len = n - head;
        if (len > n - head) return false;
        const int about = kind == 5 && len ? p[head] : 0; // what is known of the light, and of the layers
        if (kind != 15 && (kind != 5 || (about >= 1 && about <= 3))) buf_add(out, p + at, head + len - at); else if (kind != 15) left_out(k, p + head, len);
        at = head + len;
    }
    return true;
}
static bool units(Keep *k, int codec, int width, const u8 *p, size_t n, Buf *out) { // one frame; false: it is not made as it should be
    if (codec == PLAIN) { buf_add(out, p, n); return true; }
    if (codec == AV1) return av1_units(k, p, n, out);
    for (size_t at = 0; at < n;) {
        u32 len = 0;
        if (n - at < (size_t)width) return false;
        for (int i = 0; i < width; i++) len = len << 8 | p[at + (size_t)i];
        if (len > n - at - (size_t)width) return false;
        const u8 *q = p + at + width;
        const int kind = !len ? -1 : codec == H264 ? q[0] & 31 : q[0] >> 1 & 63, head = codec == H264 ? 1 : 2;
        const bool shows = codec == H264 ? (kind >= 1 && kind <= 5) || (kind >= 7 && kind <= 11) || (kind >= 13 && kind <= 15) || kind == 19 || kind == 20 : (kind >= 0 && kind <= 37 && (kind <= 9 || (kind >= 16 && kind <= 21) || (kind >= 32 && kind <= 37))) || kind == 62; // 62: the layer of Dolby Vision
        const bool says = codec == H264 ? kind == 6 : kind == 39 || kind == 40;
        if (shows || (says && len > (u32)head && message_shows(q + head, len - (u32)head))) buf_add(out, p + at, (size_t)width + len); else left_out(k, q, len);
        at += (size_t)width + len;
    }
    return true;
}
static bool set_of(Keep *k, const Box *b, int *codec, int *width, Buf *out) { // avcC, hvcC, av1C: how the stream begins
    const u8 *p = b->in;
    const size_t n = len_of(b);
    if (is(b->box + 4, "avcC") && n >= 7) {
        size_t at = 6;
        for (int part = 0, i = p[5] & 31; part < 2; part++) {
            for (; i > 0; i--) { if (n - at < 2 || be16(p + at) > n - at - 2) return false; at += 2 + be16(p + at); }
            if (!part) { if (at >= n) return false; i = p[at++]; }
        }
        const bool more = p[1] == 100 || p[1] == 110 || p[1] == 122 || p[1] == 144;
        const size_t o = open_(out, "avcC");
        *codec = H264, *width = (p[4] & 3) + 1;
        buf_add(out, p, at);
        if (more && n - at >= 4) buf_add(out, p + at, 3), buf_ch(out, 0); // depth and colours; the parts that may follow are not used by cameras
        else if (n > at) left_out(k, p + at, n - at);
        close_(out, o);
        return true;
    }
    if (is(b->box + 4, "hvcC") && n >= 23) {
        size_t at = 23;
        int arrays = 0;
        Buf all = {0};
        for (int i = p[22]; i > 0; i--) {
            if (n - at < 3) { buf_free(&all); return false; }
            const size_t from = at;
            const int kind = p[at] & 63;
            at += 3;
            for (u32 q = be16(p + from + 1); q > 0; q--) { if (n - at < 2 || be16(p + at) > n - at - 2) { buf_free(&all); return false; } at += 2 + be16(p + at); }
            if (kind >= 32 && kind <= 34) buf_add(&all, p + from, at - from), arrays++; else left_out(k, p + from, at - from);
        }
        const size_t o = open_(out, "hvcC");
        *codec = HEVC, *width = (p[21] & 3) + 1;
        buf_add(out, p, 22), buf_ch(out, (char)arrays), buf_add(out, all.p, all.n), close_(out, o);
        buf_free(&all);
        return true;
    }
    if (is(b->box + 4, "av1C") && n >= 4) { const size_t o = open_(out, "av1C"); *codec = AV1; buf_add(out, p, 4); const bool ok = av1_units(k, p + 4, n - 4, out); close_(out, o); return ok; }
    return false;
}
static void colours(Keep *k, const Box *b, Buf *out) { // colr
    const u8 *p = b->in;
    const size_t n = len_of(b);
    const size_t o = open_(out, "colr");
    if (n >= 10 && one_of(p, "nclxnclc")) buf_add(out, p, MIN(n, is(p, "nclx") ? (size_t)11 : (size_t)10));
    else if (n > 4 && one_of(p, "profrICC")) buf_add(out, p, 4), profile(k, p + 4, n - 4, out);
    else k->unsure = true;
    close_(out, o);
}

// A picture with its items: what is no picture among them (Exif, XMP) is left out, and where each lies is written anew
typedef struct { u64 at, n; } Part;
typedef struct { u32 id; u8 type[4]; bool keep, hidden; Vec(Part) parts; int codec, width; u64 to, long_; } Item;
typedef Vec(Item) Items;
static Item *item_of(Items *v, u32 id) { for (int i = 0; i < v->n; i++) if (v->v[i].id == id) return &v->v[i]; return NULL; }
static void still(Keep *k, const Box *file, const Box *meta) {
    Box in = {meta->box, meta->in + 4, meta->end}, b, list, idat = {0};
    Items items = {0};
    Buf head = {0}, *o = &k->out;
    u32 first = 0;
    k->unsure |= len_of(meta) < 12 || !child(&in, "hdlr", &b) || len_of(&b) < 12 || !is(b.in + 8, "pict");
    if (k->unsure) return;
    child(&in, "idat", &idat);
    if (!child(&in, "pitm", &b) || len_of(&b) < 6) { k->unsure = true; return; }
    first = b.in[0] && len_of(&b) >= 8 ? be32(b.in + 4) : be16(b.in + 4);
    if (!child(&in, "iinf", &list) || len_of(&list) < 6) { k->unsure = true; return; }
    for (const u8 *p = list.in + (list.in[0] ? 8 : 6); p < list.end && atom(p, list.end, &b); p = b.end) {
        const size_t n = len_of(&b);
        if (!is(b.box + 4, "infe") || n < 12 || b.in[0] < 2 || b.in[0] > 3 || (b.in[0] == 3 && n < 14)) { k->unsure = true; break; }
        Item it = {.id = b.in[0] == 3 ? be32(b.in + 4) : be16(b.in + 4), .hidden = b.in[3] & 1, .codec = PLAIN};
        const u8 *at = b.in + (b.in[0] == 3 ? 8 : 6);
        if (be16(at)) k->unsure = true; // protected
        memcpy(it.type, at + 2, 4);
        it.keep = one_of(it.type, "hvc1av01avc1gridideniovltmap");
        if (!it.keep) { drop(k, &b); if (!one_of(it.type, "Exifmimeuri ")) k->unsure |= it.id == first; }
        vec_push(&items, it);
    }
    if (!child(&in, "iloc", &list) || len_of(&list) < 8) k->unsure = true;
    else {
        const u8 *p = list.in;
        const int version = p[0], on = p[4] >> 4, ln = p[4] & 15, bn = p[5] >> 4, xn = version ? p[5] & 15 : 0;
        const Tiff t = {p, len_of(&list), true, false};
        u64 at = version < 2 ? 8 : 10;
        k->unsure |= version > 2 || (on && on != 4 && on != 8) || (ln && ln != 4 && ln != 8) || (bn && bn != 4 && bn != 8) || (xn && xn != 4 && xn != 8);
        for (u64 i = version < 2 ? num(&t, 6, 2) : num(&t, 6, 4); i > 0 && !k->unsure; i--) {
            const u32 id = (u32)num(&t, at, version < 2 ? 2 : 4);
            at += version < 2 ? 2 : 4;
            const int way = version ? (int)num(&t, at, 2) & 15 : 0;
            at += version ? 2 : 0;
            const u64 elsewhere = num(&t, at, 2), base = bn ? num(&t, at + 2, bn) : 0;
            at += 2 + (u64)bn;
            Item *it = item_of(&items, id);
            u64 n = num(&t, at, 2);
            at += 2;
            if (at > t.n || way > 1 || elsewhere || !it) { k->unsure = true; break; }
            for (; n > 0; n--, at += (u64)(xn + on + ln)) {
                if (at + (u64)(xn + on + ln) > t.n) { k->unsure = true; break; }
                const u64 from = base + (on ? num(&t, at + (u64)xn, on) : 0), len = ln ? num(&t, at + (u64)(xn + on), ln) : 0;
                const u8 *src = way ? idat.in : k->p;
                const u64 room = way ? idat.in ? (u64)len_of(&idat) : 0 : (u64)k->n;
                if (from > room || len > room - from || !len) { k->unsure |= it->keep; continue; }
                if (it->keep) vec_push(&it->parts, ((Part){(u64)(src - k->p) + from, len})); else left_out(k, src + from, (size_t)len);
            }
        }
    }
    // What is known of each picture, by its number in a list: one that is left out leaves an empty one there
    Box prop, all_props, which;
    Buf props = {0}, rest = {0};
    Vec(int) codecs = {0};
    Vec(int) widths = {0};
    if (!child(&in, "iprp", &prop) || !child(&prop, "ipco", &all_props)) k->unsure = true;
    else for (const u8 *p = all_props.in; p < all_props.end; p = b.end) {
        if (!atom(p, all_props.end, &b)) { k->unsure = true; break; }
        int codec = -1, width = 0;
        if (one_of(b.box + 4, "avcChvcCav1C")) { if (!set_of(k, &b, &codec, &width, &props)) k->unsure = true; }
        else if (is(b.box + 4, "colr")) colours(k, &b, &props);
        else if (is(b.box + 4, "auxC")) { const size_t n = strnlen((const char *)b.in + MIN((size_t)4, len_of(&b)), len_of(&b) - MIN((size_t)4, len_of(&b))), at = open_(&props, "auxC"); put(&props, 0, 4), buf_add(&props, b.in + 4, n), buf_ch(&props, 0), close_(&props, at); } // what the second picture is for
        else if (one_of(b.box + 4, "ispepixipaspirotimirclapcllimdcvlsela1lxa1oprrefcclvamve")) whole(&props, &b);
        else { if (!is(b.box + 4, "free") || len_of(&b)) drop(k, &b); put(&props, 8, 4), buf_str(&props, "free"); }
        vec_push(&codecs, codec), vec_push(&widths, width);
    }
    for (Box m = prop; !k->unsure && child(&m, "ipma", &which); m.in = which.end) {
        const Tiff t = {which.in, len_of(&which), true, false};
        const int idn = t.p[0] ? 4 : 2, each = t.n > 3 && t.p[3] & 1 ? 2 : 1;
        u64 at = 8, count = 0;
        const size_t ipma = open_(&rest, "ipma");
        buf_add(&rest, t.p, 4), put(&rest, 0, 4);
        for (u64 i = num(&t, 4, 4); i > 0; i--) {
            const u64 n = num(&t, at + (u64)idn, 1), size = (u64)idn + 1 + n * (u64)each;
            if (at > t.n || size > t.n - at) { k->unsure = true; break; }
            Item *it = item_of(&items, (u32)num(&t, at, idn));
            for (u64 q = 0; it && q < n; q++) { const u64 no = num(&t, at + (u64)idn + 1 + q * (u64)each, each) & (each == 2 ? 0x7FFF : 0x7F); if (no && no <= (u64)codecs.n && codecs.v[no - 1] >= 0) it->codec = codecs.v[no - 1], it->width = widths.v[no - 1]; }
            if (it && it->keep) buf_add(&rest, t.p + at, (size_t)size), count++;
            at += size;
        }
        for (int i = 0; i < 4; i++) rest.p[ipma + 12 + (size_t)i] = (char)(count >> 8 * (3 - i));
        close_(&rest, ipma);
    }
    Item *main_ = item_of(&items, first);
    k->unsure |= !main_ || !main_->keep || !main_->parts.n;
    if (!k->unsure) {
        // First where things lie is not known yet: the head is written twice, and is as long both times
        Buf data = {0};
        for (int i = 0; i < items.n; i++) {
            Item *it = &items.v[i];
            if (!it->keep) continue;
            Buf bytes = {0};
            for (int q = 0; q < it->parts.n && takes(k, it->parts.v[q].n); q++) buf_add(&bytes, k->p + it->parts.v[q].at, (size_t)it->parts.v[q].n);
            it->to = data.n;
            if (!units(k, one_of(it->type, "hvc1av01avc1") ? it->codec : PLAIN, it->width, (const u8 *)bytes.p, bytes.n, &data)) k->unsure = true;
            if (one_of(it->type, "hvc1av01avc1") && it->codec == PLAIN) k->unsure = true;
            it->long_ = data.n - it->to;
            buf_free(&bytes);
        }
        for (int round = 0; round < 2 && !k->unsure; round++) {
            const u64 base = round ? head.n + 8 : 0;
            head.n = 0;
            whole(&head, file);
            const size_t m = open_(&head, "meta");
            put(&head, 0, 4), handler(&head, "pict", NOTHING);
            size_t at = open_(&head, "pitm");
            put(&head, 1, 1), put(&head, 0, 3), put(&head, first, 4), close_(&head, at);
            at = open_(&head, "iinf");
            int many = 0;
            for (int i = 0; i < items.n; i++) many += items.v[i].keep;
            put(&head, 1, 1), put(&head, 0, 3), put(&head, (u64)many, 4);
            for (int i = 0; i < items.n; i++) if (items.v[i].keep) { const size_t e = open_(&head, "infe"); put(&head, 3, 1), put(&head, items.v[i].hidden, 3), put(&head, items.v[i].id, 4), put(&head, 0, 2), buf_add(&head, items.v[i].type, 4), buf_ch(&head, 0), close_(&head, e); }
            close_(&head, at);
            at = open_(&head, "iloc");
            put(&head, 2, 1), put(&head, 0, 3), put(&head, 0x4400, 2), put(&head, (u64)many, 4);
            for (int i = 0; i < items.n; i++) if (items.v[i].keep) put(&head, items.v[i].id, 4), put(&head, 0, 2), put(&head, 0, 2), put(&head, 1, 2), put(&head, base + items.v[i].to, 4), put(&head, items.v[i].long_, 4);
            close_(&head, at);
            if (child(&in, "iref", &list) && len_of(&list) >= 4) {
                const int idn = list.in[0] ? 4 : 2;
                at = open_(&head, "iref");
                buf_add(&head, list.in, 4);
                for (const u8 *p = list.in + 4; p < list.end && atom(p, list.end, &b); p = b.end) {
                    const Tiff t = {b.in, len_of(&b), true, false};
                    bool all = one_of(b.box + 4, "dimgthmbauxlprembase");
                    for (u64 q = 0; q <= num(&t, (u64)idn, 2) && all; q++) { const Item *it = item_of(&items, (u32)num(&t, q ? (u64)idn + 2 + (q - 1) * (u64)idn : 0, idn)); all = it && it->keep; }
                    if (all && t.n == (u64)idn + 2 + num(&t, (u64)idn, 2) * (u64)idn) whole(&head, &b); else if (!round) drop(k, &b);
                }
                close_(&head, at);
            }
            if (child(&in, "grpl", &list)) { // which of two pictures may stand for the other
                at = open_(&head, "grpl");
                for (const u8 *p = list.in; p < list.end && atom(p, list.end, &b); p = b.end) {
                    const Tiff t = {b.in, len_of(&b), true, false};
                    bool all = is(b.box + 4, "altr") && t.n == 12 + 4 * num(&t, 8, 4);
                    for (u64 q = 0; all && q < num(&t, 8, 4); q++) { const Item *it = item_of(&items, (u32)num(&t, 12 + 4 * q, 4)); all = it && it->keep; }
                    if (all) whole(&head, &b); else if (!round) drop(k, &b);
                }
                close_(&head, at);
            }
            at = open_(&head, "iprp");
            const size_t co = open_(&head, "ipco");
            buf_add(&head, props.p, props.n), close_(&head, co), buf_add(&head, rest.p, rest.n), close_(&head, at), close_(&head, m);
        }
        if (!k->unsure) { buf_add(o, head.p, head.n); const size_t at = open_(o, "mdat"); buf_add(o, data.p, data.n), close_(o, at); }
        buf_free(&data);
    }
    for (const u8 *p = in.in; p < in.end && atom(p, in.end, &b); p = b.end) if (!one_of(b.box + 4, "hdlrpitmiinfilocirefiprpidatgrplfreedinf")) drop(k, &b);
    for (int i = 0; i < items.n; i++) vec_free(&items.v[i].parts);
    vec_free(&items), vec_free(&codecs), vec_free(&widths), buf_free(&head), buf_free(&props), buf_free(&rest);
}

// A film: pictures and sound, each with what says when and how they are shown. All other tracks (data, time codes, words) and all that is said about the film go
typedef struct { u64 from; u32 first, many; } Chunk; // which samples lie there one behind the other
typedef struct { Box trak, stbl, media; bool sound; int codec, width; Buf stsd; Vec(u32) sizes; Vec(Chunk) chunks; Vec(u64) to; } Track;
static bool entry(Keep *k, const Box *e, Track *t, Buf *out) { // how one kind of picture or sound in the track is packed
    static const char pictures[] = "avc1avc3hvc1hev1dvh1dvhedvavdva1av01vp08vp09h263s263apchapcnapcsapcoap4hap4x", sounds[] = "mp4aalacac-3ec-3ac-4OpusfLaCsamrsawbsowttwoslpcmin24in32fl32fl64ulawalawima4raw NONE.mp3";
    const size_t n = len_of(e);
    size_t head = t->sound ? 28 : 78;
    Box b;
    if (!one_of(e->box + 4, t->sound ? sounds : pictures) || n < head) return false;
    if (t->sound && be16(e->in + 8) == 1) head += 16;
    if (t->sound && be16(e->in + 8) == 2) head += 36;
    if (n < head) return false;
    const size_t o = open_(out, "");
    buf_add(out, e->box + 4, 4), buf_add(out, e->in, head);
    if (!t->sound) memset(out->p + o + 8 + 42, 0, 32); // the name of the program that packed it
    int codec = PLAIN, width = 0;
    bool said = false;
    for (const u8 *p = e->in + head; p < e->end; p = b.end) {
        if (!atom(p, e->end, &b)) { bool zero = true; for (; p < e->end; p++) zero &= !*p; if (!zero) return false; break; }
        if (one_of(b.box + 4, "avcChvcCav1C")) { if (!set_of(k, &b, &codec, &width, out)) return false; said = true; }
        else if (is(b.box + 4, "colr")) colours(k, &b, out);
        else if (is(b.box + 4, "dfLa")) { // FLAC: of its parts only the first, which says how the sound is made
            if (len_of(&b) < 42 || (b.in[4] & 127) || (be32(b.in + 4) & 0xFFFFFF) != 34) return false;
            const size_t at = open_(out, "dfLa"); put(out, 0, 4), put(out, 0x80000022, 4), buf_add(out, b.in + 8, 34), close_(out, at);
            if (len_of(&b) > 42) left_out(k, b.in + 42, len_of(&b) - 42);
        } else if (is(b.box + 4, "wave")) {
            Box w;
            const size_t at = open_(out, "wave");
            for (const u8 *q = b.in; q < b.end && atom(q, b.end, &w); q = w.end) if (one_of(w.box + 4, "frmaendaesdsalacmp4a")) whole(out, &w); else if (len_of(&w)) drop(k, &w);
            put(out, 8, 4), put(out, 0, 4), close_(out, at);
        } else if (one_of(b.box + 4, "vpcCdvcCdvvCdvwChvcEpaspclapbtrtfielmdcvclliSmDmCoLLcclvamved263esdschandac3dec3dac4dOpsalacdamrst3dpcmC")) whole(out, &b);
        else drop(k, &b);
    }
    close_(out, o);
    if (one_of(e->box + 4, "avc1avc3hvc1hev1dvh1dvhedvavdva1av01") && !said) return false;
    if (t->codec >= 0 && (t->codec != codec || t->width != width)) return false; // it changes on the way
    t->codec = codec, t->width = width;
    return true;
}
static bool track(Keep *k, const Box *trak, Track *t, bool *needed) {
    Box media, hdlr, info, b, where, runs;
    *needed = false, t->trak = *trak, t->codec = -1;
    if (!child(trak, "mdia", &media) || !child(&media, "hdlr", &hdlr) || len_of(&hdlr) < 12) return false;
    t->media = media, t->sound = is(hdlr.in + 8, "soun");
    const bool shown = t->sound || is(hdlr.in + 8, "vide");
    if (!child(&media, "minf", &info) || !child(&info, "stbl", &t->stbl)) return !shown;
    const bool wide = !child(&t->stbl, "stco", &where);
    if ((wide && !child(&t->stbl, "co64", &where)) || !child(&t->stbl, "stsc", &runs) || !child(&t->stbl, "stsz", &b) || len_of(&b) < 12 || len_of(&where) < 8 || len_of(&runs) < 8) return !shown;
    const u32 one = be32(b.in + 4), all = be32(b.in + 8), chunks = be32(where.in + 4), steps = be32(runs.in + 4);
    if (all > k->n || (!one && (u64)all * 4 > len_of(&b) - 12) || (u64)chunks * (wide ? 8 : 4) > len_of(&where) - 8 || (u64)steps * 12 > len_of(&runs) - 8) return !shown;
    u32 s = 0, step = 0;
    for (u32 c = 0; c < chunks && s < all; c++) {
        while (step + 1 < steps && be32(runs.in + 8 + 12 * (size_t)(step + 1)) <= c + 1) step++;
        const u32 many = steps ? MIN(be32(runs.in + 8 + 12 * (size_t)step + 4), all - s) : 0;
        const u64 from = wide ? be64(where.in + 8 + 8 * (size_t)c) : be32(where.in + 8 + 4 * (size_t)c);
        u64 at = from;
        for (u32 i = 0; i < many; i++) at += one ? one : be32(b.in + 12 + 4 * (size_t)(s + i));
        if (at > k->n || at < from || !many) return !shown;
        vec_push(&t->chunks, ((Chunk){from, s, many}));
        s += many;
    }
    if (s != all) return !shown;
    for (u32 i = 0; i < all; i++) vec_push(&t->sizes, one ? one : be32(b.in + 12 + 4 * (size_t)i));
    if (!shown) { // it goes, and what it says is looked at
        for (int i = 0; i < t->chunks.n; i++) { u64 n = 0; for (u32 q = 0; q < t->chunks.v[i].many; q++) n += t->sizes.v[t->chunks.v[i].first + q]; left_out(k, k->p + t->chunks.v[i].from, (size_t)n); }
        return true;
    }
    if (!child(&t->stbl, "stsd", &b) || len_of(&b) < 8 || !be32(b.in + 4) || be32(b.in + 4) > 16) return false;
    Box list = {b.box, b.in + 8, b.end}, e;
    buf_add(&t->stsd, "\0\0\0\0stsd", 8), buf_add(&t->stsd, b.in, 8);
    for (u32 i = be32(b.in + 4); i > 0; i--, list.in = e.end) if (!atom(list.in, list.end, &e) || !entry(k, &e, t, &t->stsd)) return false;
    close_(&t->stsd, 0);
    return *needed = true;
}
static bool table(const Box *of, const char *name, Buf *out, size_t head, size_t each, size_t count_at) { // as long as it says itself, and no longer
    Box b;
    if (!child(of, name, &b)) return true;
    if (len_of(&b) < head) return false;
    const u64 n = head + (each ? (u64)be32(b.in + count_at) * each : 0);
    if (n > len_of(&b)) return false;
    const size_t at = open_(out, name);
    buf_add(out, b.in, (size_t)n), close_(out, at);
    return true;
}
static bool dated(const Box *of, const char *name, Buf *out) { // mvhd, tkhd, mdhd: without the days on which it was made and changed
    Box b;
    if (!child(of, name, &b) || len_of(&b) < 20) return false;
    const bool wide = b.in[0] == 1;
    const size_t at = open_(out, name), times = wide ? 16 : 8, all = (is(b.box + 4, "mvhd") ? 100u : is(b.box + 4, "tkhd") ? 84u : 24u) + (is(b.box + 4, "tkhd") || is(b.box + 4, "mvhd") || is(b.box + 4, "mdhd") ? wide ? 12u : 0u : 0u);
    if (len_of(&b) < all) return false;
    buf_add(out, b.in, 4), buf_add(out, NOTHING, times), buf_add(out, b.in + 4 + times, all - 4 - times), close_(out, at);
    return true;
}
static bool track_out(Keep *k, Track *t, u64 base, bool old, Buf *out) {
    (void)k;
    Box b, info;
    const Box *m = &t->media, *s = &t->stbl;
    const size_t trak = open_(out, "trak");
    bool ok = dated(&t->trak, "tkhd", out);
    if (child(&t->trak, "edts", &b)) { const size_t at = open_(out, "edts"); Box e; ok &= child(&b, "elst", &e) && len_of(&e) >= 8 && table(&b, "elst", out, 8, e.in[0] ? 20 : 12, 4), close_(out, at); }
    const size_t mdia = open_(out, "mdia");
    ok &= dated(m, "mdhd", out);
    handler(out, t->sound ? "soun" : "vide", (const u8 *)(old ? "mhlr" : "\0\0\0\0"));
    ok &= child(m, "minf", &info);
    const size_t minf = open_(out, "minf");
    size_t at = open_(out, t->sound ? "smhd" : "vmhd");
    if (child(&info, t->sound ? "smhd" : "vmhd", &b) && len_of(&b) >= (t->sound ? 8u : 12u)) buf_add(out, b.in, t->sound ? 8 : 12); else buf_add(out, t->sound ? "\0\0\0\0" : "\0\0\0\1", 4), buf_add(out, NOTHING, t->sound ? 4 : 8);
    close_(out, at);
    if (old) handler(out, "alis", (const u8 *)"dhlr");
    buf_add(out, "\0\0\0\x24" "dinf" "\0\0\0\x1C" "dref" "\0\0\0\0\0\0\0\1" "\0\0\0\x0C" "url \0\0\0\1", 36);
    const size_t stbl = open_(out, "stbl");
    buf_add(out, t->stsd.p, t->stsd.n);
    ok &= table(s, "stts", out, 8, 8, 4) && table(s, "ctts", out, 8, 8, 4) && table(s, "stss", out, 8, 4, 4) && table(s, "stps", out, 8, 4, 4) && table(s, "stsc", out, 8, 12, 4);
    if (child(s, "cslg", &b)) ok &= len_of(&b) >= 24, at = open_(out, "cslg"), buf_add(out, b.in, MIN(len_of(&b), b.in[0] ? (size_t)44 : (size_t)24)), close_(out, at);
    if (child(s, "sdtp", &b)) ok &= len_of(&b) >= 4 + (size_t)t->sizes.n, at = open_(out, "sdtp"), buf_add(out, b.in, MIN(len_of(&b), 4 + (size_t)t->sizes.n)), close_(out, at);
    at = open_(out, "stsz"), put(out, 0, 8), put(out, (u64)t->sizes.n, 4);
    for (int i = 0; i < t->sizes.n; i++) put(out, t->sizes.v[i], 4);
    close_(out, at);
    at = open_(out, "co64"), put(out, 0, 4), put(out, (u64)t->to.n, 4);
    for (int i = 0; i < t->to.n; i++) put(out, base + t->to.v[i], 8);
    close_(out, at);
    close_(out, stbl), close_(out, minf), close_(out, mdia), close_(out, trak);
    return ok;
}
static void film(Keep *k, const Box *file, const Box *moov) {
    Vec(Track) v = {0};
    Box b;
    Buf data = {0}, head = {0};
    for (const u8 *p = moov->in; p < moov->end && !k->unsure; p = b.end) {
        if (!atom(p, moov->end, &b)) { for (; p < moov->end; p++) k->unsure |= *p; break; } // zeros are how some end a list
        if (is(b.box + 4, "trak")) {
            Track t = {0};
            bool needed;
            if (!track(k, &b, &t, &needed)) k->unsure = true;
            if (needed) vec_push(&v, t); else vec_free(&t.sizes), vec_free(&t.chunks), buf_free(&t.stsd);
            if (!needed) drop(k, &b);
        } else if (one_of(b.box + 4, "mvexcmovpssh")) k->unsure = true; // in pieces, packed, or locked
        else if (!one_of(b.box + 4, "mvhdfreeskipiods")) drop(k, &b);
    }
    k->unsure |= !v.n;
    bool pictures = false;
    for (int i = 0; i < v.n; i++) pictures |= !v.v[i].sound;
    if (v.n && !pictures) k->other = true; // music, or somebody speaking: its title is not for us to take
    // The parts of pictures and sound in the order in which they lay, so that it can be shown while it is loaded
    Vec(int) at = {0};
    for (int i = 0; i < v.n; i++) vec_push(&at, 0);
    while (!k->unsure) {
        int next = -1;
        for (int i = 0; i < v.n; i++) if (at.v[i] < v.v[i].chunks.n && (next < 0 || v.v[i].chunks.v[at.v[i]].from < v.v[next].chunks.v[at.v[next]].from)) next = i;
        if (next < 0) break;
        Track *t = &v.v[next];
        const Chunk c = t->chunks.v[at.v[next]++];
        u64 from = c.from;
        vec_push(&t->to, data.n);
        for (u32 i = 0; i < c.many; i++) {
            u32 *size = &t->sizes.v[c.first + i];
            const size_t begin = data.n;
            if (!takes(k, *size) || !units(k, t->codec, t->width, k->p + from, *size, &data)) { k->unsure = true; break; }
            from += *size, *size = (u32)(data.n - begin);
        }
    }
    for (int round = 0; round < 2 && !k->unsure; round++) {
        const u64 base = round ? head.n + 8 : 0;
        head.n = 0;
        if (file->box) whole(&head, file);
        const size_t m = open_(&head, "moov");
        k->unsure |= !dated(moov, "mvhd", &head);
        for (int i = 0; i < v.n; i++) k->unsure |= !track_out(k, &v.v[i], base, !file->box || (len_of(file) >= 4 && is(file->in, "qt  ")), &head);
        close_(&head, m);
    }
    if (!k->unsure) { buf_add(&k->out, head.p, head.n); const size_t o = open_(&k->out, "mdat"); buf_add(&k->out, data.p, data.n), close_(&k->out, o); }
    for (int i = 0; i < v.n; i++) vec_free(&v.v[i].sizes), vec_free(&v.v[i].chunks), vec_free(&v.v[i].to), buf_free(&v.v[i].stsd);
    vec_free(&v), vec_free(&at), buf_free(&data), buf_free(&head);
}
static void boxes(Keep *k) {
    const u8 *end = k->p + k->n;
    Box b, file = {0}, meta = {0}, moov = {0};
    size_t rest = 0;
    for (const u8 *p = k->p; p < end; p = b.end) {
        if (!atom(p, end, &b)) { rest = (size_t)(end - p); break; }
        Box *const to = is(b.box + 4, "ftyp") ? &file : is(b.box + 4, "meta") ? &meta : is(b.box + 4, "moov") ? &moov : NULL;
        if (to && to->box) k->unsure = true;
        if (to) *to = b;
        else if (one_of(b.box + 4, "moofsidxstypmfra")) k->unsure = true; // a film in pieces
        else if (!one_of(b.box + 4, "mdatfreeskipwide")) drop(k, &b);
    }
    k->unsure |= file.box && len_of(&file) < 8;
    if (k->unsure) return;
    if (file.box && is(file.in, "crx ")) k->unsure = true; // raw, from Canon
    else if (moov.box) { if (meta.box && len_of(&meta) > 24 && is(meta.in + 20, "pict")) k->unsure = true; else { if (meta.box) drop(k, &meta); film(k, &file, &moov); } }
    else if (meta.box && file.box) still(k, &file, &meta);
    else k->unsure = true;
    if (rest) left_out(k, end - rest, rest);
}
static void jpeg_xl(Keep *k) {
    const u8 *end = k->p + k->n;
    Box b;
    bool picture = false;
    for (const u8 *p = k->p; p < end; p = b.end) {
        if (!atom(p, end, &b)) { k->unsure = true; break; }
        if (one_of(b.box + 4, "JXL ftypjxllcjxpjxlcjxlpjxli")) whole(&k->out, &b), picture |= one_of(b.box + 4, "jxlcjxlp");
        else drop(k, &b);
    }
    k->unsure |= !picture;
}
static bool j2k(Keep *k, const u8 *p, size_t n) { // the stream of a JPEG 2000: comments stand before the picture, or before a part of it, and then it stays as it is not known
    size_t at = 2;
    if (n < 4 || be16(p) != 0xFF4F) return false;
    buf_add(&k->out, p, 2);
    for (; n - at >= 4 && be16(p + at) != 0xFF90; ) {
        const size_t len = be16(p + at + 2);
        if (p[at] != 0xFF || len < 2 || len > n - at - 2) return false;
        if (p[at + 1] == 0x64) left_out(k, p + at, 2 + len); else if ((p[at + 1] >= 0x50 && p[at + 1] <= 0x5F) || p[at + 1] == 0x63) buf_add(&k->out, p + at, 2 + len); else return false;
        at += 2 + len;
    }
    while (n - at >= 12 && be16(p + at) == 0xFF90) {
        const size_t all = be32(p + at + 6) ? be32(p + at + 6) : n - at;
        if (all < 14 || all > n - at) return false;
        for (size_t q = at + 12; be16(p + q) != 0xFF93;) { const size_t len = at + all - q >= 4 ? be16(p + q + 2) : 0; if (p[q] != 0xFF || p[q + 1] == 0x64 || len < 2 || len + 4 > at + all - q) return false; q += 2 + len; }
        buf_add(&k->out, p + at, all), at += all;
    }
    if (n - at >= 2 && be16(p + at) == 0xFFD9) at += 2;
    buf_add(&k->out, "\xFF\xD9", 2);
    if (at < n) left_out(k, p + at, n - at);
    return true;
}
static void jpeg_2000(Keep *k) {
    const u8 *end = k->p + k->n;
    Box b, h;
    int pictures = 0;
    for (const u8 *p = k->p; p < end; p = b.end) {
        if (!atom(p, end, &b)) { k->unsure = true; break; }
        if (one_of(b.box + 4, "jP  ftyp")) whole(&k->out, &b);
        else if (is(b.box + 4, "jp2h")) {
            const size_t at = open_(&k->out, "jp2h");
            for (const u8 *q = b.in; q < b.end; q = h.end) {
                if (!atom(q, b.end, &h)) { k->unsure = true; break; }
                if (is(h.box + 4, "colr") && len_of(&h) > 3 && h.in[0] == 2) { const size_t c = open_(&k->out, "colr"); buf_add(&k->out, h.in, 3), profile(k, h.in + 3, len_of(&h) - 3, &k->out), close_(&k->out, c); }
                else if (one_of(h.box + 4, "ihdrbpcccolrpclrcmapcdefres ")) whole(&k->out, &h); else drop(k, &h);
            }
            close_(&k->out, at);
        } else if (is(b.box + 4, "jp2c")) { const size_t at = open_(&k->out, "jp2c"); k->unsure |= !j2k(k, b.in, len_of(&b)); close_(&k->out, at), pictures++; }
        else drop(k, &b);
    }
    k->unsure |= pictures != 1;
}

// ── What it is ──────────────────────────────────────────────────
static bool strange(const u8 *p, size_t n) { // pictures and films whose parts are not listed here
    static const struct { const char *head; u8 n, at; } heads[] = {{"\x1A\x45\xDF\xA3", 4, 0}, {"RIFF", 4, 0}, {"FLIF", 4, 0}, {"BPG\xFB", 4, 0}, {"\xC5\xD0\xD3\xC6", 4, 0}, {"\x30\x26\xB2\x75\x8E\x66\xCF\x11", 8, 0}, {"FLV\1", 4, 0},
        {"\0\0\1\xBA", 4, 0}, {"\0\0\1\xB3", 4, 0}, {"8BPS", 4, 0}, {"FUJIFILMCCD-RAW", 15, 0}, {"\0MRM", 4, 0}, {"FOVb", 4, 0}, {"HEAPCCDR", 8, 6}, {"IIU\0", 4, 0}, {"IIRO", 4, 0}, {"IIRS", 4, 0}, {"MMOR", 4, 0}, {"II\xBC\1", 4, 0},
        {"\x76\x2F\x31\x01", 4, 0}, {"gimp xcf", 8, 0}, {"DICM", 4, 128}, {"DDS ", 4, 0}, {"#?RADIANCE", 10, 0}, {"SIMPLE  =", 9, 0}, {"<?xpacket", 9, 0}, {"<x:xmpmeta", 10, 0}, {"qoif", 4, 0}, {"icns", 4, 0}};
    if (n > 10 && !memcmp(p, "%!PS-Adobe", 10)) return memmem(p, MIN(n, (size_t)40), "EPSF", 4); // else it is a document, or a font
    for (int i = 0; i < COUNT(heads); i++) if (n > (size_t)heads[i].at + heads[i].n && !memcmp(p + heads[i].at, heads[i].head, heads[i].n)) return !(i == 1 && n > 12 && !one_of(p + 8, "AVI ACON")); // RIFF: a film, or a sound, which is none of ours
    if (n > 4 && p[0] == 'P' && p[1] >= '1' && p[1] <= '7' && (p[2] == '\n' || p[2] == ' ' || p[2] == '\r')) return true;
    if ((n >= 3 * 188 && p[0] == 0x47 && p[188] == 0x47 && p[376] == 0x47) || (n >= 3 * 192 && p[4] == 0x47 && p[196] == 0x47 && p[388] == 0x47)) return true; // a camcorder's
    size_t i = n > 3 && !memcmp(p, "\xEF\xBB\xBF", 3) ? 3 : 0;
    while (i < n && p[i] <= ' ') i++;
    return i < n && p[i] == '<' && memmem(p + i, MIN(n - i, (size_t)8192), "<svg", 4) && (memmem(p, n, "data:", 5) || memmem(p, n, "<metadata", 9) || memmem(p, n, "RDF", 3) || strncasecmp((const char *)p + i, "<svg", 4)); // a drawing: with photos in it, or with words about it
}
KeepIs photo_keep(const u8 *p, size_t n, Buf *out, Buf *gone) {
    Keep k = {.p = p, .n = n, .gone = gone, .turned = 1};
    if (n > 3 && !memcmp(p, "\xFF\xD8\xFF", 3)) jpeg_file(&k);
    else if (n > 8 && !memcmp(p, "\x89PNG\r\n\x1A\n", 8)) png(&k);
    else if (n > 20 && is(p, "RIFF") && is(p + 8, "WEBP")) webp(&k);
    else if (n > 13 && (!memcmp(p, "GIF87a", 6) || !memcmp(p, "GIF89a", 6))) gif(&k);
    else if (n > 54 && p[0] == 'B' && p[1] == 'M' && le32(p + 6) == 0 && le32(p + 10) < n) bmp(&k);
    else if (n > 16 && (is(p, "II*\0") || is(p, "MM\0*") || is(p, "II+\0") || is(p, "MM\0+"))) tiff(&k);
    else if (n > 12 && !memcmp(p, "\0\0\0\x0CJXL ", 8)) jpeg_xl(&k);
    else if (n > 12 && !memcmp(p, "\0\0\0\x0CjP  ", 8)) jpeg_2000(&k);
    else if (n > 4 && be16(p) == 0xFF4F && p[2] == 0xFF) k.unsure = !j2k(&k, p, n);
    else if (n > 2 && p[0] == 0xFF && p[1] == 0x0A) { buf_add(&k.out, p, n); } // JPEG XL without boxes: there is nothing but the picture
    else if (n > 12 && one_of(p + 4, "ftypmoovmdatwidefreeskippnot")) boxes(&k);
    else return strange(p, n) ? KEEP_UNSURE : KEEP_NO_PHOTO;
    if (k.other) { buf_free(&k.out); return KEEP_NO_PHOTO; }
    if (k.unsure) { buf_free(&k.out); return KEEP_UNSURE; }
    *out = k.out;
    return KEEP_WRITTEN;
}
