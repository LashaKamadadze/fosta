// From outlines to coverage, and the cache of glyph pictures.
#include "font/font_i.h"
#include "draw/image.h"
#include <math.h>

typedef struct { float x0, y0, x1, y1; } Seg;
typedef Vec(Seg) Segs;

static void flat_quad(Segs *s, float x0, float y0, float x1, float y1, float x2, float y2) {
    float ddx = x0 - 2 * x1 + x2, ddy = y0 - 2 * y1 + y2;
    int n = 1 + (int)sqrtf(MIN(sqrtf(ddx * ddx + ddy * ddy) * 2, 900.0f));
    float px = x0, py = y0;
    for (int i = 1; i <= n; i++) {
        float t = (float)i / (float)n, u = 1 - t;
        float x = u * u * x0 + 2 * u * t * x1 + t * t * x2, y = u * u * y0 + 2 * u * t * y1 + t * t * y2;
        vec_push(s, ((Seg){px, py, x, y}));
        px = x; py = y;
    }
}
static void flat_cubic(Segs *s, const float *p) {
    float d = fabsf(p[0] - 2 * p[2] + p[4]) + fabsf(p[1] - 2 * p[3] + p[5]) + fabsf(p[2] - 2 * p[4] + p[6]) + fabsf(p[3] - 2 * p[5] + p[7]);
    int n = 1 + (int)sqrtf(MIN(d * 2, 900.0f));
    float px = p[0], py = p[1];
    for (int i = 1; i <= n; i++) {
        float t = (float)i / (float)n, u = 1 - t, a = u * u * u, b = 3 * u * u * t, c = 3 * u * t * t, e = t * t * t;
        float x = a * p[0] + b * p[2] + c * p[4] + e * p[6], y = a * p[1] + b * p[3] + c * p[5] + e * p[7];
        vec_push(s, ((Seg){px, py, x, y}));
        px = x; py = y;
    }
}
static void outline_segs(const Outline *o, float scale, float skew, float ox, Segs *s) {
    for (int c = 0, first = 0; c < o->ends.n; first = o->ends.v[c++] + 1) {
        int n = o->ends.v[c] - first + 1;
        if (n < 2) continue;
#define P(i) o->pts.v[first + ((i) % n)]
#define X(p) ((p).x * scale + (p).y * skew + ox)
#define Y(p) (-(p).y * scale)
        int st = 0, count = n;
        while (st < n && P(st).on != 1) st++;
        float x0, y0;
        if (st == n) st = 0, x0 = (X(P(0)) + X(P(n - 1))) / 2, y0 = (Y(P(0)) + Y(P(n - 1))) / 2; // no point on the curve
        else x0 = X(P(st)), y0 = Y(P(st)), st++, count--;
        float cx = x0, cy = y0;
        for (int i = 0; i < count; i++) {
            Pt p = P(st + i);
            float ex = x0, ey = y0;
            if (p.on == 1) { ex = X(p); ey = Y(p); vec_push(s, ((Seg){cx, cy, ex, ey})); }
            else if (p.on == 2) {
                if (i + 1 >= count) break;
                Pt q = P(st + i + 1);
                if (i + 2 < count) ex = X(P(st + i + 2)), ey = Y(P(st + i + 2));
                flat_cubic(s, (float[]){cx, cy, X(p), Y(p), X(q), Y(q), ex, ey});
                i += 2;
            } else {
                if (i + 1 < count) {
                    Pt q = P(st + i + 1);
                    if (q.on) ex = X(q), ey = Y(q), i++;
                    else ex = (X(p) + X(q)) / 2, ey = (Y(p) + Y(q)) / 2;
                }
                flat_quad(s, cx, cy, X(p), Y(p), ex, ey);
            }
            cx = ex; cy = ey;
        }
        if (cx != x0 || cy != y0) vec_push(s, ((Seg){cx, cy, x0, y0}));
#undef P
#undef X
#undef Y
    }
}

// Exact area coverage, summed along each row
static void acc_line(float *a, int w, int h, Seg s) {
    if (s.y0 == s.y1) return;
    float dir = 1;
    if (s.y0 > s.y1) { dir = -1; s = (Seg){s.x1, s.y1, s.x0, s.y0}; }
    float dxdy = (s.x1 - s.x0) / (s.y1 - s.y0), x = s.x0, right = (float)(w - 1);
    for (int y = MAX(0, (int)s.y0), ye = MIN(h, (int)ceilf(s.y1)); y < ye; y++) {
        float *row = a + y * w;
        float dy = MIN((float)y + 1, s.y1) - MAX((float)y, s.y0), xn = x + dxdy * dy, d = dy * dir;
        float x0 = CLAMP(MIN(x, xn), 0, right), x1 = CLAMP(MAX(x, xn), 0, right), x0f = floorf(x0), x1c = ceilf(x1);
        int xi = (int)x0f, x1i = (int)x1c;
        if (x1i <= xi + 1) {
            float xmf = 0.5f * (x0 + x1) - x0f;
            row[xi] += d - d * xmf;
            if (xi + 1 < w) row[xi + 1] += d * xmf;
        } else {
            float k = 1 / (x1 - x0), x0r = x0 - x0f, a0 = 0.5f * k * (1 - x0r) * (1 - x0r), x1f = x1 - x1c + 1, am = 0.5f * k * x1f * x1f;
            row[xi] += d * a0;
            if (x1i == xi + 2) row[xi + 1] += d * (1 - a0 - am);
            else {
                float a1 = k * (1.5f - x0r);
                row[xi + 1] += d * (a1 - a0);
                for (int q = xi + 2; q < x1i - 1; q++) row[q] += d * k;
                float a2 = a1 + (float)(x1i - xi - 3) * k;
                row[x1i - 1] += d * (1 - a2 - am);
            }
            row[x1i] += d * am;
        }
        x = xn;
    }
}
// smear > 0 thickens strokes sideways by that much, for fonts without a bold cut
static void raster_segs(const Segs *s, float size, float smear, GlyphImage *g) {
    if (!s->n) return;
    float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f, work = 0;
    for (int i = 0; i < s->n; i++) {
        Seg q = s->v[i];
        x0 = MIN(x0, MIN(q.x0, q.x1)); x1 = MAX(x1, MAX(q.x0, q.x1));
        y0 = MIN(y0, MIN(q.y0, q.y1)); y1 = MAX(y1, MAX(q.y0, q.y1));
        work += fabsf(q.x1 - q.x0) + fabsf(q.y1 - q.y0);
    }
    float far = size * 24 + 64; // larger than any letter: a broken font
    if (!(x0 > -far && y0 > -far && x1 < far && y1 < far && work < 4e6f) || x1 <= x0 || y1 <= y0) return;
    g->x = (int)floorf(x0); g->y = (int)floorf(y0);
    g->w = (int)ceilf(x1 + smear) - g->x + 2; g->h = (int)ceilf(y1) - g->y;
    if (g->h <= 0 || g->w > 4096 || g->h > 4096) { *g = (GlyphImage){0}; return; }
    size_t cells = (size_t)g->w * (size_t)g->h;
    float *a = xmalloc(cells * sizeof *a);
    g->mask = xcalloc(cells, 1);
    int steps = smear > 0 ? 1 + (int)ceilf(smear * 4) : 1;
    for (int k = 0; k < steps; k++) {
        float ox = (float)g->x - (steps > 1 ? smear * (float)k / (float)(steps - 1) : 0);
        memset(a, 0, cells * sizeof *a);
        for (int i = 0; i < s->n; i++) {
            Seg q = s->v[i];
            acc_line(a, g->w, g->h, (Seg){q.x0 - ox, q.y0 - (float)g->y, q.x1 - ox, q.y1 - (float)g->y});
        }
        for (int y = 0; y < g->h; y++) {
            float sum = 0;
            for (int x = 0; x < g->w; x++) {
                sum += a[y * g->w + x];
                u8 v = (u8)(MIN(fabsf(sum), 1) * 255 + 0.5f), *t = &g->mask[y * g->w + x];
                if (v > *t) *t = v;
            }
        }
    }
    free(a);
    // Empty columns at the right are common, and cost the renderer time
    int w = g->w;
    for (bool empty = true; w > 1 && empty; w -= empty) for (int y = 0; y < g->h && empty; y++) empty = !g->mask[y * g->w + w - 1];
    if (w == g->w) return;
    for (int y = 1; y < g->h; y++) memmove(g->mask + y * w, g->mask + y * g->w, (size_t)w);
    g->w = w;
}

// ── Colour emoji: PNG pictures in CBDT ──────────────────────────
static bool cbdt_glyph(Face *f, u32 g, float size, Tab *png, int *ppem, int *bx, int *by) {
    Tab t = f->cblc;
    u32 n = MIN(t32(t, 4), 64u), best = 0;
    int have = 0;
    for (u32 i = 0; i < n; i++) { // the smallest strike that is large enough, else the largest
        u32 r = 8 + 48 * i;
        int p = t8(t, r + 45);
        if (g < t16(t, r + 40) || g > t16(t, r + 42) || !p) continue;
        if (!best || ((float)have < size ? p > have : (float)p >= size && p < have)) best = r, have = p;
    }
    if (!best) return false;
    *ppem = have;
    Tab arr = tsub(t, t32(t, best));
    u32 ns = MIN(t32(t, best + 8), arr.n / 8);
    for (u32 i = 0; i < ns; i++) {
        u32 a = t16(arr, 8 * i), b = t16(arr, 8 * i + 2);
        if (g < a || g > b) continue;
        Tab sub = tsub(arr, t32(arr, 8 * i + 4));
        u32 img = t32(sub, 4), k = g - a, o0, o1;
        int ifmt = t16(sub, 0), dfmt = t16(sub, 2);
        if (ifmt == 1) o0 = t32(sub, 8 + 4 * k), o1 = t32(sub, 12 + 4 * k);
        else if (ifmt == 3) o0 = t16(sub, 8 + 2 * k), o1 = t16(sub, 10 + 2 * k);
        else return false;
        Tab d = tsub(tsub(f->cbdt, img), o0);
        if (o1 <= o0 || o1 - o0 > d.n) return false;
        d.n = o1 - o0;
        u32 hdr = dfmt == 17 ? 5 : dfmt == 18 ? 8 : 0, len = t32(d, hdr);
        if (!hdr || d.n < hdr + 4 || len > d.n - hdr - 4) return false;
        *bx = (i8)t8(d, 2); *by = (i8)t8(d, 3);
        *png = (Tab){d.p + hdr + 4, len};
        return true;
    }
    return false;
}
static void color_image(Face *f, u16 glyph, float size, GlyphImage *im) {
    Tab png;
    int ppem, bx, by;
    if (!cbdt_glyph(f, glyph, size, &png, &ppem, &bx, &by)) return;
    Image *src = png_decode(png.p, png.n);
    if (!src || src->w > 1024 || src->h > 1024) { image_free(src); return; }
    float s = size / (float)ppem;
    int w = MAX(1, (int)lroundf((float)src->w * s)), h = MAX(1, (int)lroundf((float)src->h * s));
    Image *sc = image_scale(src, w, h);
    if (sc) {
        *im = (GlyphImage){(int)lroundf((float)bx * s), -(int)lroundf((float)by * s), w, h, NULL, sc->px};
        sc->px = NULL;
        image_free(sc);
    }
    image_free(src);
}

// ── The cache ───────────────────────────────────────────────────
typedef struct { GlyphImage im; u64 key; u32 used; } GlyphSlot;
static GlyphSlot **slots;
static int cap, count;
static size_t bytes;
static u32 now;

static void slot_put(GlyphSlot **t, int size, GlyphSlot *s) {
    u32 h = (u32)(s->key >> 7) & (u32)(size - 1);
    while (t[h]) h = (h + 1) & (u32)(size - 1);
    t[h] = s;
}
static size_t image_bytes(const GlyphImage *im) { return sizeof(GlyphSlot) + (size_t)im->w * (size_t)im->h * (im->color ? 4 : 1); }
static void slots_resize(int size, u32 oldest) { // drops what was not used since `oldest`
    GlyphSlot **t = xcalloc((size_t)size, sizeof *t);
    count = 0;
    bytes = 0;
    for (int i = 0; i < cap; i++) {
        GlyphSlot *s = slots[i];
        if (!s) continue;
        if (s->used < oldest) { free(s->im.mask); free(s->im.color); free(s); continue; }
        slot_put(t, size, s);
        count++;
        bytes += image_bytes(&s->im);
    }
    free(slots);
    slots = t;
    cap = size;
}
const GlyphImage *glyph_image(Face *f, u16 glyph, float size, float frac, u16 weight, bool italic) {
    static const GlyphImage none;
    if (!f || !(size > 0.5f && size < 2000)) return &none;
    int q = f->cbdt.n ? 0 : CLAMP((int)(frac * 4 + 0.5f), 0, 3); // a quarter of a pixel is as fine as eyes can tell
    struct { Face *f; u32 a, b; } k = {f, (u32)glyph << 16 | (u32)(weight & 0x1FFF) << 3 | (u32)(q << 1) | italic, (u32)(size * 64)};
    u64 key = hash_bytes(&k, sizeof k, 7);
    if (count * 2 >= cap) slots_resize(cap ? cap * 2 : 1024, 0);
    for (u32 h = (u32)(key >> 7) & (u32)(cap - 1); slots[h]; h = (h + 1) & (u32)(cap - 1))
        if (slots[h]->key == key) { slots[h]->used = now; return &slots[h]->im; }
    GlyphSlot *s = xcalloc(1, sizeof *s);
    s->key = key;
    s->used = now;
    if (f->cbdt.n) color_image(f, glyph, size, &s->im);
    else {
        float scale = size / (float)f->units;
        bool slanted = f->info && f->info->italic;
        Outline o = {0};
        face_outline(f, glyph, weight, &o, NULL);
        if (size <= 64) outline_fit(f, weight, &o, scale);
        Segs segs = {0};
        outline_segs(&o, scale, italic && !slanted ? scale * 0.2f : 0, (float)q / 4, &segs);
        bool thin = weight >= 600 && f->wght_axis < 0 && f->info && f->info->weight < 550;
        raster_segs(&segs, size, thin ? size / 28 : 0, &s->im);
        vec_free(&segs);
        outline_free(&o);
    }
    bytes += image_bytes(&s->im);
    count++;
    slot_put(slots, cap, s);
    return &s->im;
}
void glyphs_drop(void) { slots_resize(1024, UINT32_MAX); }
void glyphs_gc(void) {
    now++;
    if (bytes > 5u << 20) slots_resize(cap, now > 60 ? now - 60 : 0);
    if (bytes > 10u << 20) slots_resize(1024, now - 1);
}

// Dark text on light looks thinner than the same text light on dark, because
// eyes and screens do not see coverage as a straight line. A gentle curve per
// brightness evens that out.
const u8 *text_coverage(u32 rgb) {
    static u8 table[9][256];
    static bool made;
    if (!made) {
        for (int l = 0; l < 9; l++) {
            float g = 0.82f + 0.15f * (float)l / 8; // under 1: more coverage
            for (int i = 0; i < 256; i++) table[l][i] = (u8)(255 * powf((float)i / 255, g) + 0.5f);
        }
        made = true;
    }
    u32 lum = ((rgb >> 16 & 255) * 54 + (rgb >> 8 & 255) * 183 + (rgb & 255) * 19) >> 8;
    return table[(lum + 16) / 32];
}
