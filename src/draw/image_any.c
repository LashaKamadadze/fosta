// Any picture, by what the file begins with. Apart from image.c, so that a program which only writes PNG does not bring all readers along.
#include "draw/image_priv.h"

static bool looks_like_svg(const char *s, size_t n) {
    size_t i = 0;
    if (n > 3 && !memcmp(s, "\xEF\xBB\xBF", 3)) i = 3;
    while (i < n && strchr(" \t\r\n", s[i])) i++;
    return i < n && s[i] == '<' && memmem(s, MIN(n, 65536), "<svg", 4);
}
static Image *read_any(const void *data, size_t n) {
    const u8 *p = data;
    if (p[0] == 0x89) return png_decode(p, n);
    if (p[0] == 0xFF) return jpeg_decode(p, n);
    if (p[0] == 'G') return gif_decode(p, n);
    if (p[0] == 'B') return bmp_decode(p, n);
    if (!memcmp(p, "RIFF", 4)) return webp_decode(p, n);
    if (!p[0] && !p[1]) return ico_decode(p, n);
    if (p[0] == 0x1F && p[1] == 0x8B) {
        Buf b = {0};
        gzip_inflate(p, n, &b, 16 << 20);
        Image *im = b.n && looks_like_svg(b.p, b.n) ? svg_decode(b.p, b.n, 0, 0) : NULL;
        buf_free(&b);
        return im;
    }
    return looks_like_svg(data, n) ? svg_decode(data, n, 0, 0) : NULL;
}

// ── Only how large it will be ───────────────────────────────────
static bool png_size(const u8 *p, size_t n, i64 *w, i64 *h) {
    if (n < 26 || memcmp(p, "\x89PNG\r\n\x1a\n", 8) || memcmp(p + 12, "IHDR", 4)) return false;
    *w = be32(p + 16), *h = be32(p + 20);
    return true;
}
static bool bmp_size(const u8 *p, size_t n, i64 *w, i64 *h) {
    if (n < 26 || p[1] != 'M') return false;
    if (le32(p + 14) == 12) *w = le16(p + 18), *h = le16(p + 20);
    else *w = (i32)le32(p + 18), *h = llabs((i64)(i32)le32(p + 22));
    return true;
}
static bool webp_size(const u8 *p, size_t n, i64 *w, i64 *h) {
    if (memcmp(p + 8, "WEBP", 4)) return false;
    if (n >= 30 && !memcmp(p + 12, "VP8X", 4) && p[20] & 2) { *w = le24(p + 24) + 1, *h = le24(p + 27) + 1; return true; } // moves: the frames may be smaller
    for (size_t at = 12; at + 18 <= n; at += 8 + ((size_t)le32(p + at + 4) + 1) / 2 * 2) {
        const u8 *d = p + at + 8;
        if (!memcmp(p + at, "VP8L", 4)) { u32 v = le32(d + 1); *w = (v & 0x3FFF) + 1, *h = (v >> 14 & 0x3FFF) + 1; return d[0] == 0x2F; }
        if (!memcmp(p + at, "VP8 ", 4)) { *w = le16(d + 6) & 0x3FFF, *h = le16(d + 8) & 0x3FFF; return !memcmp(d + 3, "\x9d\x01\x2a", 3); }
    }
    return false;
}
bool image_size_of(const void *data, size_t n, int *w, int *h) { // not those of icons and of packed SVG: nobody puts them into a letter
    const u8 *p = data;
    i64 x = 0, y = 0;
    bool ok = false;
    if (n < 12) return false;
    if (p[0] == 0xFF || looks_like_svg(data, n)) { ok = p[0] == 0xFF ? jpeg_size(p, n, w, h) : svg_size(data, n, w, h), x = *w, y = *h; }
    else if (p[0] == 0x89) ok = png_size(p, n, &x, &y);
    else if (!memcmp(p, "GIF8", 4)) x = le16(p + 6), y = le16(p + 8), ok = true;
    else if (p[0] == 'B') ok = bmp_size(p, n, &x, &y);
    else if (!memcmp(p, "RIFF", 4)) ok = webp_size(p, n, &x, &y);
    if (!ok || x < 1 || y < 1 || x > MAX_PIXELS || y > MAX_PIXELS || x * y > MAX_PIXELS) return false;
    *w = (int)x, *h = (int)y;
    return true;
}

Image *image_decode(const void *data, size_t n) {
    if (n < 12 || work_cancelled()) return NULL;
    work_for_file(n);
    return image_work_done(read_any(data, n));
}
