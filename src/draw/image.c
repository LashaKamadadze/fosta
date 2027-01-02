#include "draw/image_priv.h"
#include <math.h>

Image *image_new(int w, int h) {
    static u64 ids;
    if (w <= 0 || h <= 0 || (i64)w * h > MAX_PIXELS) return NULL;
    Image *im = xcalloc(1, sizeof *im);
    *im = (Image){.w = w, .h = h, .px = xcalloc((size_t)w * (size_t)h, 4), .frames = 1, .id = __atomic_add_fetch(&ids, 1, __ATOMIC_RELAXED)};
    return im;
}
void image_free(Image *im) {
    if (!im || __atomic_fetch_sub(&im->held, 1, __ATOMIC_ACQ_REL) > 0) return;
    free(im->px);
    free(im->file); free(im->kept);
    free(im->delay_ms);
    free(im);
}
Image *image_hold(Image *im) {
    if (im) __atomic_fetch_add(&im->held, 1, __ATOMIC_RELAXED);
    return im;
}
Image *image_work_done(Image *im) {
    bool stop = work_cancelled();
    image_work_end();
    if (stop) { image_free(im); return NULL; }
    return im;
}
void work_for_pixels(i64 pixels) { // 60 a pixel is what the slowest format needs; the largest pictures get less
    i64 more = MIN(60 * pixels, MAX(image_work.most, image_work.left) - image_work.granted);
    if (more <= 0) return;
    image_work.granted += more;
    image_work.left += more;
}
void image_check_opaque(Image *im) {
    size_t n = (size_t)im->w * (size_t)im->h * (size_t)im->frames;
    u32 all = 0xFF000000u;
    for (size_t i = 0; i < n; i++) all &= im->px[i];
    im->opaque = all == 0xFF000000u;
}

// ── PNG ─────────────────────────────────────────────────────────
static inline int paeth(int a, int b, int c) {
    int pa = abs(b - c), pb = abs(a - c), pc = abs(a + b - 2 * c);
    return pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
}
// One row, given the row above (zeros for the first). Inlined for the common widths.
static inline __attribute__((always_inline)) void unfilter_row(int type, u8 *row, const u8 *up, size_t n, size_t bpp) {
    size_t lead = MIN(bpp, n);
    switch (type) {
    case 1: for (size_t x = bpp; x < n; x++) row[x] = (u8)(row[x] + row[x - bpp]); break;
    case 2: for (size_t x = 0; x < n; x++) row[x] = (u8)(row[x] + up[x]); break;
    case 3:
        for (size_t x = 0; x < lead; x++) row[x] = (u8)(row[x] + up[x] / 2);
        for (size_t x = bpp; x < n; x++) row[x] = (u8)(row[x] + (row[x - bpp] + up[x]) / 2);
        break;
    case 4:
        for (size_t x = 0; x < lead; x++) row[x] = (u8)(row[x] + up[x]);
        for (size_t x = bpp; x < n; x++) row[x] = (u8)(row[x] + paeth(row[x - bpp], up[x], up[x - bpp]));
        break;
    }
}
static bool png_unfilter(u8 *d, size_t stride, int rows, int bpp) {
    u8 *zero = xcalloc(stride, 1);
    const u8 *up = zero;
    bool ok = true;
    for (int y = 0; y < rows && ok; y++) {
        u8 *row = d + (size_t)y * (stride + 1), type = *row++;
        if (bpp == 3) unfilter_row(type, row, up, stride, 3);
        else if (bpp == 4) unfilter_row(type, row, up, stride, 4);
        else unfilter_row(type, row, up, stride, (size_t)bpp);
        ok = type <= 4;
        up = row;
    }
    free(zero);
    return ok;
}
typedef struct { int w, h, depth, ct, lace, ch; u32 pal[256]; int key[3]; } Png;
static void png_row(const Png *g, const u8 *row, u32 *dst, int step, int n) {
    int ct = g->ct, depth = g->depth, ch = g->ch;
    if (ct == 3) {
        int m = (1 << depth) - 1;
        for (int x = 0; x < n; x++, dst += step) *dst = g->pal[row[x * depth / 8] >> (8 - depth - x * depth % 8) & m];
        return;
    }
    if (depth == 8 && ct == 6) { for (int x = 0; x < n; x++, dst += step, row += 4) *dst = premul(row[0], row[1], row[2], row[3]); return; }
    if (depth == 8 && ct == 2 && g->key[2] < 0) { for (int x = 0; x < n; x++, dst += step, row += 3) *dst = premul(row[0], row[1], row[2], 255); return; }
    for (int x = 0; x < n; x++, dst += step) {
        int v[4] = {0}, wide[4] = {0};
        for (int c = 0; c < ch; c++) {
            int i = x * ch + c;
            if (depth == 8) v[c] = wide[c] = row[i];
            else if (depth == 16) wide[c] = (int)be16(row + i * 2), v[c] = (wide[c] * 255 + 32895) >> 16;
            else {
                int m = (1 << depth) - 1;
                wide[c] = row[x * depth / 8] >> (8 - depth - x * depth % 8) & m;
                v[c] = wide[c] * 255 / m;
            }
        }
        u32 a = 255;
        if (ch == 2) a = (u32)v[1];
        else if (ch == 4) a = (u32)v[3];
        else if (wide[0] == g->key[0] && (ch == 1 || (wide[1] == g->key[1] && wide[2] == g->key[2]))) a = 0;
        *dst = ch <= 2 ? premul((u32)v[0], (u32)v[0], (u32)v[0], a) : premul((u32)v[0], (u32)v[1], (u32)v[2], a);
    }
}
static Image *png_read(const u8 *p, size_t n) {
    if (n < 45 || memcmp(p, "\x89PNG\r\n\x1a\n", 8)) return NULL;
    Png g = {.key = {-1, -1, -1}};
    u8 alpha[256];
    memset(alpha, 255, sizeof alpha);
    Buf z = {0}, raw = {0};
    for (size_t at = 8; at + 12 <= n;) {
        size_t len = be32(p + at);
        const u8 *tag = p + at + 4, *d = p + at + 8;
        if (len > n - at - 12) len = n - at - 8; // cut off: what there is, without a checksum
        if (!memcmp(tag, "IHDR", 4) && len >= 13) g.w = (int)be32(d), g.h = (int)be32(d + 4), g.depth = d[8], g.ct = d[9], g.lace = d[12];
        else if (!memcmp(tag, "PLTE", 4)) for (size_t i = 0; i < len / 3 && i < 256; i++) g.pal[i] = be32(d + i * 3 - 1) & 0xFFFFFF;
        else if (!memcmp(tag, "tRNS", 4)) {
            if (g.ct == 3) memcpy(alpha, d, MIN(len, 256));
            else for (size_t i = 0; i < len / 2 && i < 3; i++) g.key[i] = (int)be16(d + i * 2);
        }
        else if (!memcmp(tag, "IDAT", 4)) buf_add(&z, d, len);
        else if (!memcmp(tag, "IEND", 4)) break;
        if (len >= n - at - 12) break;
        at += len + 12;
    }
    static const int chans[7] = {1, 0, 3, 1, 2, 0, 4};
    Image *im = NULL;
    bool small = g.depth == 1 || g.depth == 2 || g.depth == 4;
    if (g.w <= 0 || g.h <= 0 || (i64)g.w * g.h > MAX_PIXELS || g.ct > 6 || !chans[g.ct] || (!small && g.depth != 8 && g.depth != 16)) goto out;
    if ((small && g.ct != 0 && g.ct != 3) || (g.depth == 16 && g.ct == 3)) goto out;
    for (int i = 0; i < 256; i++) g.pal[i] = premul(g.pal[i] >> 16, g.pal[i] >> 8 & 255, g.pal[i] & 255, alpha[i]);
    g.ch = chans[g.ct];
    int bits = g.ch * g.depth;
    // The seven passes of an interlaced picture: start, step, and the block one pixel stands for until the rest arrives
    static const int X0[7] = {0, 4, 0, 2, 0, 1, 0}, Y0[7] = {0, 0, 4, 0, 2, 0, 1}, DX[7] = {8, 8, 4, 4, 2, 2, 1}, DY[7] = {8, 8, 8, 4, 4, 2, 2};
    static const int BW[7] = {8, 4, 4, 2, 2, 1, 1}, BH[7] = {8, 8, 4, 4, 2, 2, 1};
    struct { int w, h; size_t stride; } pass[7];
    size_t total = 0;
    int passes = g.lace ? 7 : 1;
    for (int k = 0; k < passes; k++) {
        int x0 = g.lace ? X0[k] : 0, y0 = g.lace ? Y0[k] : 0, dx = g.lace ? DX[k] : 1, dy = g.lace ? DY[k] : 1;
        pass[k].w = (g.w - x0 + dx - 1) / dx;
        pass[k].h = (g.h - y0 + dy - 1) / dy;
        pass[k].stride = ((size_t)pass[k].w * (size_t)bits + 7) / 8;
        if (pass[k].w > 0 && pass[k].h > 0) total += (pass[k].stride + 1) * (size_t)pass[k].h;
    }
    work_for_pixels((i64)g.w * g.h);
    zlib_inflate((u8 *)z.p, z.n, &raw, total); // a cut-off file still shows what it has
    if (!raw.n) goto out;
    im = image_new(g.w, g.h);
    size_t at = 0;
    for (int k = 0; k < passes; k++) {
        int x0 = g.lace ? X0[k] : 0, y0 = g.lace ? Y0[k] : 0, dx = g.lace ? DX[k] : 1, dy = g.lace ? DY[k] : 1;
        if (pass[k].w <= 0 || pass[k].h <= 0) continue;
        size_t stride = pass[k].stride;
        int rows = (int)MIN((size_t)pass[k].h, (raw.n - MIN(at, raw.n)) / (stride + 1));
        if (rows <= 0 || !png_unfilter((u8 *)raw.p + at, stride, rows, MAX(1, bits / 8))) break;
        for (int y = 0; y < rows; y++) {
            u32 *dst = im->px + (size_t)(y0 + y * dy) * (size_t)g.w;
            png_row(&g, (u8 *)raw.p + at + (size_t)y * (stride + 1) + 1, dst + x0, dx, pass[k].w);
            if (raw.n >= total || !g.lace) continue;
            for (int x = x0; x < g.w; x += dx) for (int j = x + 1; j < MIN(g.w, x + BW[k]); j++) dst[j] = dst[x];
            for (int j = 1; j < BH[k] && y0 + y * dy + j < g.h; j++) memcpy(dst + (size_t)j * (size_t)g.w, dst, (size_t)g.w * 4);
        }
        at += (size_t)pass[k].h * (stride + 1);
    }
    image_check_opaque(im);
out:
    buf_free(&z);
    buf_free(&raw);
    return im;
}

Image *png_decode(const u8 *p, size_t n) {
    work_for_file(n);
    return image_work_done(png_read(p, n));
}

// ── GIF, with its animation ─────────────────────────────────────
// Unpacks the sub-blocks at p into out; returns how many pixels came out and moves *at past them.
static size_t gif_lzw(const u8 *p, size_t n, size_t *pos, int min, u8 *out, size_t total) {
    u16 prefix[4096], len[4096];
    u8 suffix[4096], first[4096];
    u32 clear = 1u << min, next = clear + 2, bits = 0;
    int size = min + 1, nb = 0;
    i64 old = -1;
    size_t at = *pos, made = 0;
    bool stop = false;
    for (u32 i = 0; i < clear + 2; i++) prefix[i] = 0, len[i] = 1, suffix[i] = first[i] = (u8)i;
    while (at < n && p[at]) {
        size_t end = MIN(n, at + 1 + p[at]);
        for (at++; at < end && !stop; at++) {
            bits |= (u32)p[at] << nb;
            nb += 8;
            while (nb >= size) {
                u32 code = bits & ((1u << size) - 1);
                bits >>= size;
                nb -= size;
                if (code == clear) { size = min + 1; next = clear + 2; old = -1; continue; }
                if (code == clear + 1 || code > next || (code == next && old < 0) || made >= total) { stop = true; break; }
                if (old >= 0 && next < 4096) {
                    prefix[next] = (u16)old;
                    len[next] = (u16)(len[old] + 1);
                    first[next] = first[old];
                    suffix[next] = first[code == next ? old : code];
                    if (++next == 1u << size && size < 12) size++;
                } else if (code >= next) { stop = true; break; }
                size_t l = len[code];
                u32 c = code;
                if (!work(8 + 2 * (i64)l)) { stop = true; break; }
                for (size_t k = l; k-- > 0; c = prefix[c]) if (made + k < total) out[made + k] = suffix[c];
                made = MIN(total, made + l);
                old = code;
            }
        }
        at = end;
    }
    *pos = at + 1;
    return made;
}
static Image *gif_read(const u8 *p, size_t n) {
    if (n < 13 || memcmp(p, "GIF8", 4)) return NULL;
    int w = (int)le16(p + 6), h = (int)le16(p + 8);
    Image *im = image_new(w, h);
    if (!im) return NULL;
    size_t at = 13, area = (size_t)w * (size_t)h, room = area; // room: in pixels
    work_for_pixels((i64)area);
    const u8 *gpal = NULL;
    int gn = 0;
    if (p[10] & 0x80) gn = 2 << (p[10] & 7), gpal = p + 13, at += 3 * (size_t)gn;
    u32 *canvas = xcalloc(area, 4), *before = NULL;
    int frames = 0, trans = -1, delay = 100, dispose = 0;
    Vec(int) delays = {0};
    while (at + 1 < n && p[at] != 0x3B) {
        if (p[at] == 0x21) {
            if (p[at + 1] == 0xF9 && at + 7 < n) {
                dispose = p[at + 3] >> 2 & 7;
                delay = (int)le16(p + at + 4) * 10;
                trans = p[at + 3] & 1 ? p[at + 6] : -1;
            }
            at += 2;
            while (at < n && p[at]) at += p[at] + 1u;
            at++;
            continue;
        }
        if (p[at] != 0x2C || at + 11 > n) break;
        int fx = (int)le16(p + at + 1), fy = (int)le16(p + at + 3), fw = (int)le16(p + at + 5), fh = (int)le16(p + at + 7), fl = p[at + 9];
        at += 10;
        const u8 *pal = gpal;
        int pn = gn;
        if (fl & 0x80) pn = 2 << (fl & 7), pal = p + at, at += 3 * (size_t)pn;
        if (!pal || at + 1 >= n || (size_t)(pal - p) + 3 * (size_t)pn > n || (i64)fw * fh > MAX_PIXELS || (i64)area * (frames + 1) > MAX_PIXELS) break;
        int min = p[at++];
        if (min < 1 || min > 11 || !work((i64)area + 2 * (i64)fh + 1000)) break;
        work_for_pixels((i64)area);
        if (dispose == 3) {
            if (!before) before = xmalloc(area * 4);
            memcpy(before, canvas, area * 4);
        }
        u8 *index = xmalloc((size_t)fw * (size_t)fh);
        size_t got = gif_lzw(p, n, &at, min, index, (size_t)fw * (size_t)fh);
        for (int row = 0; row < fh; row++) {
            int a = (fh + 7) / 8, b = a + (fh + 3) / 8, d = b + (fh + 1) / 4;
            int y = fy + (!(fl & 0x40) ? row : row < a ? row * 8 : row < b ? (row - a) * 8 + 4 : row < d ? (row - b) * 4 + 2 : (row - d) * 2 + 1);
            const u8 *src = index + (size_t)row * (size_t)fw;
            if (y >= h) continue;
            for (int x = 0; x < fw && fx + x < w && (size_t)(src - index) + (size_t)x < got; x++) {
                int c = src[x];
                if (c != trans && c < pn) canvas[(size_t)y * (size_t)w + (size_t)(fx + x)] = premul(pal[c * 3], pal[c * 3 + 1], pal[c * 3 + 2], 255);
            }
        }
        free(index);
        if (area * (size_t)(frames + 1) > room) im->px = xrealloc(im->px, 4 * (room = area * (size_t)(frames + 1) * 3 / 2 + 1));
        memcpy(im->px + area * (size_t)frames, canvas, area * 4);
        vec_push(&delays, delay < 20 ? 100 : delay); // what browsers do with frames that ask for no time at all
        frames++;
        if (dispose == 2) {
            for (int y = fy; y < MIN(h, fy + fh); y++) for (int x = fx; x < MIN(w, fx + fw); x++) canvas[(size_t)y * (size_t)w + (size_t)x] = 0;
        } else if (dispose == 3) memcpy(canvas, before, area * 4);
        trans = -1; delay = 100; dispose = 0;
    }
    free(canvas);
    free(before);
    im->frames = MAX(1, frames);
    im->delay_ms = delays.v;
    if (!frames) { image_free(im); return NULL; }
    im->px = xrealloc(im->px, area * 4 * (size_t)frames);
    image_check_opaque(im);
    return im;
}
Image *gif_decode(const u8 *p, size_t n) {
    work_for_file(n);
    return image_work_done(gif_read(p, n));
}

// ── BMP and ICO ─────────────────────────────────────────────────
static u32 masked(u32 v, u32 m) { // the bits of v under m, stretched to 0..255
    if (!m) return 0;
    int sh = __builtin_ctz(m);
    u32 top = m >> sh;
    return (u32)(((u64)((v & m) >> sh) * 255 + top / 2) / top);
}
static void rle_rows(const u8 *p, size_t n, bool four, int w, int h, u8 *out) {
    int x = 0, y = 0;
    for (size_t at = 0; at + 1 < n && y < h;) {
        int c = p[at++], v = p[at++];
        if (c) { // a run
            for (int i = 0; i < c && x < w; i++) out[(size_t)y * (size_t)w + (size_t)x++] = (u8)(four ? i & 1 ? v & 15 : v >> 4 : v);
        } else if (v == 0) x = 0, y++;
        else if (v == 1) return;
        else if (v == 2) { if (at + 1 >= n) return; x += p[at]; y += p[at + 1]; at += 2; }
        else { // v pixels as they are, padded to two bytes
            size_t len = four ? (size_t)(v + 1) / 2 : (size_t)v;
            for (int i = 0; i < v && x < w && at + (size_t)i / (four ? 2 : 1) < n; i++)
                out[(size_t)y * (size_t)w + (size_t)x++] = (u8)(four ? i & 1 ? p[at + (size_t)i / 2] & 15 : p[at + (size_t)i / 2] >> 4 : p[at + (size_t)i]);
            at += (len + 1) & ~(size_t)1;
        }
    }
}
// A bitmap header and what follows. off: where the pixels are, 0 for right after the palette (ICO)
static Image *dib_decode(const u8 *p, size_t n, size_t off, bool icon) {
    if (n < 16) return NULL;
    size_t hs = le32(p), entry = 4;
    int w, h, bits;
    u32 pack = 0, colors = 0, mask[4] = {0};
    if (hs == 12) w = (int)le16(p + 4), h = (int)le16(p + 6), bits = (int)le16(p + 10), entry = 3;
    else {
        if (hs < 40 || hs > n) return NULL;
        w = (int)le32(p + 4); h = (int)le32(p + 8); bits = (int)le16(p + 14); pack = le32(p + 16); colors = le32(p + 32);
    }
    bool down = h < 0;
    if (h == INT32_MIN || w <= 0) return NULL;
    h = abs(h);
    if (icon) h /= 2;
    if (h <= 0 || (i64)w * h > MAX_PIXELS || (bits != 1 && bits != 4 && bits != 8 && bits != 16 && bits != 24 && bits != 32)) return NULL;
    size_t at = hs;
    if (bits == 16) mask[0] = 0x7C00, mask[1] = 0x3E0, mask[2] = 0x1F;
    else if (bits == 32) mask[0] = 0xFF0000, mask[1] = 0xFF00, mask[2] = 0xFF, mask[3] = icon ? 0xFF000000u : 0;
    if ((pack == 3 || pack == 6) && (bits == 16 || bits == 32)) {
        if (n < 40 + 16) return NULL;
        for (int i = 0; i < 3; i++) mask[i] = le32(p + 40 + 4 * i);
        if (hs >= 56 || pack == 6) mask[3] = le32(p + 52);
        if (hs == 40) at += pack == 6 ? 16 : 12;
        pack = 0;
    }
    if (pack && !(pack == 1 && bits == 8) && !(pack == 2 && bits == 4)) return NULL;
    u32 pal[256] = {0};
    if (bits <= 8) {
        size_t count = colors && colors < 1u << bits ? colors : 1u << bits;
        for (size_t i = 0; i < count && at + entry <= n; i++, at += entry) pal[i] = le24(p + at) | 0xFF000000u;
    }
    if (!off) off = at;
    if (off >= n) return NULL;
    size_t stride = ((size_t)w * (size_t)bits + 31) / 32 * 4;
    work_for_pixels((i64)w * h);
    if (!work(12 * (i64)w * h)) return NULL;
    Image *im = image_new(w, h);
    u8 *plain = NULL;
    if (pack) {
        plain = xcalloc((size_t)w, (size_t)h);
        rle_rows(p + off, n - off, bits == 4, w, h, plain);
        bits = 8; stride = (size_t)w; p = plain; n = stride * (size_t)h; off = 0;
    }
    bool alpha = false;
    for (int y = 0; y < h; y++) {
        size_t start = off + stride * (size_t)y;
        if (start + stride > n) break;
        const u8 *r = p + start;
        u32 *dst = im->px + (size_t)(down ? y : h - 1 - y) * (size_t)w;
        for (int x = 0; x < w; x++) {
            if (bits <= 8) dst[x] = pal[r[x * bits / 8] >> (8 - bits - x * bits % 8) & ((1 << bits) - 1)];
            else if (bits == 24) dst[x] = le24(r + 3 * x) | 0xFF000000u;
            else {
                u32 v = bits == 16 ? le16(r + 2 * x) : le32(r + 4 * x), a = masked(v, mask[3]);
                if (a) alpha = true;
                dst[x] = a << 24 | masked(v, mask[0]) << 16 | masked(v, mask[1]) << 8 | masked(v, mask[2]);
            }
        }
    }
    if (bits == 16 || bits == 32) for (size_t i = 0; i < (size_t)w * (size_t)h; i++) { // an alpha that is 0 everywhere means there is none
        u32 v = im->px[i];
        im->px[i] = premul(v >> 16 & 255, v >> 8 & 255, v & 255, alpha ? v >> 24 : 255);
    }
    if (icon && !alpha) { // then the mask below the picture says what is not there
        size_t mo = off + stride * (size_t)h, ms = ((size_t)w + 31) / 32 * 4;
        for (int y = 0; y < h && mo + ms <= n; y++, mo += ms)
            for (int x = 0; x < w; x++) if (p[mo + (size_t)x / 8] >> (7 - x % 8) & 1) im->px[(size_t)(down ? y : h - 1 - y) * (size_t)w + (size_t)x] = 0;
    }
    free(plain);
    image_check_opaque(im);
    return im;
}
Image *bmp_decode(const u8 *p, size_t n) {
    if (n < 26 || p[0] != 'B' || p[1] != 'M') return NULL;
    u32 off = le32(p + 10);
    work_for_file(n);
    return image_work_done(dib_decode(p + 14, n - 14, off > 14 ? off - 14 : 0, false));
}
static Image *ico_read(const u8 *p, size_t n) {
    if (n < 22 || le16(p) || (le16(p + 2) != 1 && le16(p + 2) != 2)) return NULL;
    int count = (int)le16(p + 4);
    Image *best = NULL;
    // From the largest down, until one can be read
    for (int limit = 1 << 30, tries = 0; !best && tries < 20; tries++) {
        int top = -1, at = -1;
        for (int i = 0; i < count && 6 + 16 * (size_t)(i + 1) <= n; i++) {
            const u8 *e = p + 6 + 16 * i;
            int score = ((e[0] ? e[0] : 256) * (e[1] ? e[1] : 256) * 64 + (int)MIN(le16(e + 6), 32u)) * 32 + (31 - MIN(i, 31));
            if (score < limit && score > top) top = score, at = i;
        }
        if (at < 0) return NULL;
        limit = top;
        const u8 *e = p + 6 + 16 * at;
        size_t len = le32(e + 8), off = le32(e + 12);
        if (off >= n) continue;
        len = MIN(len, n - off);
        best = len > 8 && !memcmp(p + off, "\x89PNG", 4) ? png_decode(p + off, len) : dib_decode(p + off, len, 0, true);
    }
    return best;
}
Image *ico_decode(const u8 *p, size_t n) {
    work_for_file(n);
    return image_work_done(ico_read(p, n));
}

// ── Scaling ─────────────────────────────────────────────────────
void image_size_fit(int *w, int *h, int most_w, int most_h, i64 most_area) {
    double k = 1;
    if (*w < 1 || *h < 1) return;
    if (most_w > 0) k = MIN(k, (double)most_w / *w);
    if (most_h > 0) k = MIN(k, (double)most_h / *h);
    if (most_area > 0) k = MIN(k, sqrt((double)most_area / ((double)*w * *h)));
    if (k < 1) *w = MAX(1, (int)(*w * k)), *h = MAX(1, (int)(*h * k));
}
typedef float v4 __attribute__((vector_size(16)));
typedef struct { int from, n; float *k; } Span; // an output pixel is the weighted mean of n input pixels
static Span *spans(int in, int out, float **weights) {
    float scale = (float)in / (float)out, r = scale > 1 ? scale / 2 : 1;
    int most = (int)ceilf(2 * r) + 2;
    Span *s = xmalloc((size_t)out * sizeof *s);
    float *w = *weights = xcalloc((size_t)out * (size_t)most, sizeof *w);
    for (int i = 0; i < out; i++, w += most) {
        float c = ((float)i + .5f) * scale, sum = 0;
        int a = CLAMP((int)floorf(c - r), 0, in - 1), b = CLAMP((int)ceilf(c + r), a + 1, MIN(in, a + most));
        s[i] = (Span){a, b - a, w};
        for (int j = a; j < b; j++) {
            float k = scale > 1 ? MIN((float)j + 1, c + r) - MAX((float)j, c - r) : 1 - fabsf((float)j + .5f - c);
            w[j - a] = MAX(k, 0);
            sum += w[j - a];
        }
        if (sum <= 0) w[0] = sum = 1;
        for (int j = 0; j < b - a; j++) w[j] /= sum;
        while (s[i].n > 1 && s[i].k[s[i].n - 1] <= 0) s[i].n--;
        while (s[i].n > 1 && s[i].k[0] <= 0) s[i].k++, s[i].from++, s[i].n--;
    }
    return s;
}
static inline v4 unpack(u32 c) { return (v4){(float)(c & 255), (float)(c >> 8 & 255), (float)(c >> 16 & 255), (float)(c >> 24)}; }
static inline u32 pack(v4 v) {
    typedef int i4 __attribute__((vector_size(16)));
    i4 i = __builtin_convertvector(v + 0.5f, i4);
    return (u32)i[0] | (u32)i[1] << 8 | (u32)i[2] << 16 | (u32)i[3] << 24;
}
static bool scale_frame(const u32 *in, int iw, const Span *sx, const Span *sy, u32 *out, int w, int h) {
    // The last two rows made narrow are kept: growing a picture needs each of them many times
    v4 *row[2] = {xmalloc((size_t)w * sizeof(v4)), xmalloc((size_t)w * sizeof(v4))}, *sum = xmalloc((size_t)w * sizeof(v4));
    int have[2] = {-1, -1};
    int y = 0;
    for (; y < h && work(4 * (i64)w); y++, out += w) {
        memset(sum, 0, (size_t)w * sizeof *sum);
        for (int j = 0; j < sy[y].n; j++) {
            int src = sy[y].from + j, slot = src & 1;
            v4 *r = row[slot];
            if (have[slot] != src) {
                work(iw + w);
                const u32 *p = in + (size_t)src * (size_t)iw;
                for (int x = 0; x < w; x++) {
                    const u32 *q = p + sx[x].from;
                    const float *k = sx[x].k;
                    v4 s = {0};
                    for (int i = 0; i < sx[x].n; i++) s += unpack(q[i]) * k[i];
                    r[x] = s;
                }
                have[slot] = src;
            }
            float k = sy[y].k[j];
            for (int x = 0; x < w; x++) sum[x] += r[x] * k;
        }
        for (int x = 0; x < w; x++) out[x] = pack(sum[x]);
    }
    free(row[0]);
    free(row[1]);
    free(sum);
    return y == h;
}
void image_scale_rows(const Image *im, Image *o, int from, int to) {
    float *wx, *wy;
    Span *sx = spans(im->w, o->w, &wx), *sy = spans(im->h, o->h, &wy);
    scale_frame(im->px, im->w, sx, sy + from, o->px + (size_t)from * (size_t)o->w, o->w, to - from);
    free(sx); free(sy); free(wx); free(wy);
}
Image *image_scale(const Image *im, int w, int h) {
    if (!im) return NULL;
    Image *o = image_new(w, h);
    if (!o) return NULL;
    o->opaque = im->opaque;
    size_t in_area = (size_t)im->w * (size_t)im->h, area = (size_t)w * (size_t)h;
    if (im->frames > 1 && im->delay_ms && area * (size_t)im->frames <= MAX_PIXELS) {
        o->frames = im->frames;
        o->px = xrealloc(o->px, area * 4 * (size_t)o->frames);
        o->delay_ms = xmalloc((size_t)o->frames * sizeof *o->delay_ms);
        memcpy(o->delay_ms, im->delay_ms, (size_t)o->frames * sizeof *o->delay_ms);
    }
    float *wx, *wy;
    Span *sx = spans(im->w, w, &wx), *sy = spans(im->h, h, &wy);
    bool ok = true;
    for (int f = 0; f < o->frames && ok; f++) ok = scale_frame(im->px + in_area * (size_t)f, im->w, sx, sy, o->px + area * (size_t)f, w, h);
    free(sx);
    free(sy);
    free(wx);
    free(wy);
    if (!ok) { image_free(o); return NULL; }
    return o;
}
