// Paints command lists. The window is a grid of cells; each cell remembers a
// hash of everything drawn over it, and only cells whose hash changed are redrawn.
#include "draw/cmd.h"
#include <math.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <unistd.h>

enum { CELL = 64, TILE_W = 512 };

struct Target { u64 *cells; int w, h; };

// ── Blending: premultiplied, eight bits, the same result wherever a run starts ─
#define DIV255(v) (u16)((u16)((v) + 128 + ((u16)((v) + 128) >> 8)) >> 8)
typedef struct { u8 c[32], a[32]; u32 pm; } Ink; // a colour laid out for 8 pixels

static Ink ink_of(u32 pm) {
    Ink k = {.pm = pm};
    for (int i = 0; i < 8; i++) {
        memcpy(k.c + i * 4, &pm, 4);
        memset(k.a + i * 4, (int)(pm >> 24), 4);
    }
    return k;
}
INSIDE u32 over(u32 d, u32 s) {
    u32 ia = 255 - (s >> 24), rb = (d & 0xFF00FF) * ia + 0x800080, ag = (d >> 8 & 0xFF00FF) * ia + 0x800080;
    rb = (rb + (rb >> 8 & 0xFF00FF)) >> 8 & 0xFF00FF;
    ag = (ag + (ag >> 8 & 0xFF00FF)) & 0xFF00FF00;
    return s + (rb | ag);
}
INSIDE u32 dim(u32 s, u32 k) {
    u32 rb = (s & 0xFF00FF) * k + 0x800080, ag = (s >> 8 & 0xFF00FF) * k + 0x800080;
    rb = (rb + (rb >> 8 & 0xFF00FF)) >> 8 & 0xFF00FF;
    ag = (ag + (ag >> 8 & 0xFF00FF)) & 0xFF00FF00;
    return rb | ag;
}
WIDE static void fill(u32 *dst, int n, const Ink *k) {
    int x = 0;
    if (k->pm >> 24 == 255) {
        for (; x < n; x++) dst[x] = k->pm;
        return;
    }
    for (; x + 8 <= n; x += 8) {
        u8 d[32];
        memcpy(d, dst + x, 32);
        for (int i = 0; i < 32; i++) d[i] = (u8)(k->c[i] + DIV255((u16)(d[i] * (u16)(255 - k->a[i]))));
        memcpy(dst + x, d, 32);
    }
    for (; x < n; x++) dst[x] = over(dst[x], k->pm);
}
WIDE static void fill_cov(u32 *dst, int n, const Ink *k, const u8 *cov) {
    int x = 0;
    for (; x + 8 <= n; x += 8) {
        u64 v;
        memcpy(&v, cov + x, 8);
        if (!v) continue;
        if (v == ~(u64)0 && k->pm >> 24 == 255) { memcpy(dst + x, k->c, 32); continue; }
        u8 d[32], c[32];
        memcpy(d, dst + x, 32);
        for (int i = 0; i < 32; i++) c[i] = cov[x + (i >> 2)];
        for (int i = 0; i < 32; i++) {
            u16 s = DIV255((u16)(k->c[i] * c[i])), ia = (u16)(255 - DIV255((u16)(k->a[i] * c[i])));
            d[i] = (u8)(s + DIV255((u16)(d[i] * ia)));
        }
        memcpy(dst + x, d, 32);
    }
    for (; x < n; x++) if (cov[x]) dst[x] = over(dst[x], dim(k->pm, cov[x]));
}
WIDE static void copy_over(u32 *dst, int n, const u32 *src) { for (int x = 0; x < n; x++) dst[x] = over(dst[x], src[x]); }
static void copy(u32 *dst, int n, const u32 *src, bool opaque) {
    if (opaque) memcpy(dst, src, (size_t)n * 4);
    else copy_over(dst, n, src);
}
WIDE static void copy_cov(u32 *dst, int n, const u32 *src, const u8 *cov) {
    for (int x = 0; x < n; x++) dst[x] = over(dst[x], dim(src[x], cov[x]));
}

// Ordered dither, 0..65535, for gradients and shadows
static u32 dither[8][8];
static void dither_init(void) {
    for (int y = 0; y < 8; y++)
        for (int x = 0; x < 8; x++) {
            u32 v = 0, a = (u32)(x ^ y), b = (u32)y;
            for (int bit = 0; bit < 3; bit++) v |= ((a >> bit & 1) << 1 | (b >> bit & 1)) << (4 - 2 * bit);
            dither[y][x] = v * 1024 + 512;
        }
}

// ── Coverage of rounded rectangles: the exact area inside each pixel ─
static double under_arc(double r, double y) { return 0.5 * (y * sqrt(MAX(r * r - y * y, 0)) + r * r * asin(MIN(y / r, 1))); }
// Area of the box [x0,x1]×[y0,y1], in the positive quadrant, inside the disc of radius r about 0
static double in_disc(double r, double x0, double x1, double y0, double y1) {
    double far = x1 * x1 + y1 * y1, near = x0 * x0 + y0 * y0, rr = r * r;
    if (far <= rr) return (x1 - x0) * (y1 - y0);
    if (near >= rr) return 0;
    double full = x1 < r ? sqrt(rr - x1 * x1) : 0, none = x0 < r ? sqrt(rr - x0 * x0) : 0; // heights where the arc meets the sides
    double a = CLAMP(full, y0, y1), b = CLAMP(none, y0, y1);
    return (x1 - x0) * (a - y0) + under_arc(r, b) - under_arc(r, a) - x0 * (b - a);
}
static float rr_pixel(const RRect *q, int px, int py) {
    double l = MAX(px, q->x0), t = MAX(py, q->y0), r = MIN(px + 1, q->x1), b = MIN(py + 1, q->y1);
    if (r <= l || b <= t) return 0;
    double area = (r - l) * (b - t);
    for (int i = 0; i < 4; i++) {
        double k = q->r[i];
        if (k <= 0) continue;
        bool right = i == 1 || i == 2, low = i >= 2;
        double cx = right ? q->x1 - k : q->x0 + k, cy = low ? q->y1 - k : q->y0 + k;
        double x0 = right ? l - cx : cx - r, x1 = right ? r - cx : cx - l, y0 = low ? t - cy : cy - b, y1 = low ? b - cy : cy - t;
        if (x1 <= 0 || y1 <= 0) continue;
        x0 = MAX(x0, 0); y0 = MAX(y0, 0);
        area -= (x1 - x0) * (y1 - y0) - in_disc(k, x0, x1, y0, y1);
    }
    return (float)CLAMP(area, 0, 1);
}
static float corner_cut(float r, float far) { // how far the corner reaches in where the row is `far` from the arc's centre
    if (r <= 0 || far <= 0) return 0;
    if (far >= r) return r;
    return r - sqrtf(r * r - far * far) + 0.01f;
}
// Coverage of row y for x in [xa, xb), written to cov outside [*sa, *sb), where it is full
static bool rr_row(const RRect *q, int y, int xa, int xb, u8 *cov, int *sa, int *sb) {
    float h = MIN((float)y + 1, q->y1) - MAX((float)y, q->y0);
    *sa = *sb = xb;
    if (h <= 0 || q->x1 <= (float)xa || q->x0 >= (float)xb) return false;
    float top = MAX((float)y, q->y0), low = MIN((float)y + 1, q->y1);
    float l = q->x0 + MAX(corner_cut(q->r[0], q->y0 + q->r[0] - top), corner_cut(q->r[3], low - q->y1 + q->r[3]));
    float r = q->x1 - MAX(corner_cut(q->r[1], q->y0 + q->r[1] - top), corner_cut(q->r[2], low - q->y1 + q->r[2]));
    int first = CLAMP((int)floorf(q->x0), xa, xb), last = CLAMP((int)ceilf(q->x1), xa, xb);
    int a = CLAMP((int)ceilf(l), first, last), b = CLAMP((int)floorf(r), a, last);
    memset(cov, 0, (size_t)(first - xa));
    for (int x = first; x < a; x++) cov[x - xa] = (u8)(rr_pixel(q, x, y) * 255 + 0.5f);
    for (int x = b; x < last; x++) cov[x - xa] = (u8)(rr_pixel(q, x, y) * 255 + 0.5f);
    memset(cov + (last - xa), 0, (size_t)(xb - last));
    if (h < 1) memset(cov + (a - xa), (int)(h * 255 + 0.5f), (size_t)(b - a));
    else *sa = a, *sb = b;
    return true;
}
static RRect rr_inner(const Cmd *m) {
    RRect q = m->rr;
    q.x0 += m->width; q.y0 += m->width; q.x1 -= m->width; q.y1 -= m->width;
    for (int i = 0; i < 4; i++) q.r[i] = MAX(0, q.r[i] - m->width);
    return q;
}

// ── Shadows: a quarter of the blurred shape, the rest mirrors it ─
typedef struct { u64 key; int w, h, e; u16 *a; u32 used; } Shade;
static Vec(Shade *) shades;
static u32 frame_no;
static i64 shade_work; // what making them has cost in this frame

// NULL: one too many of the large ones in a frame. Those seen are small and made once; a letter could ask for a thousand
static const Shade *shade_get(float radius, float blur, int sw, int sh) {
    enum { ROUNDEST = 256, WORK_MOST = 1000000000 }; // about a third of a second
    radius = MIN(radius, ROUNDEST);
    float sigma = MAX(blur / 2, 0.01f);
    int e = (int)ceilf(blur * 1.5f) + 1, flat = (int)ceilf(radius) + e;
    int w = MIN(sw, 2 * flat), h = MIN(sh, 2 * flat); // beyond this the middle only gets longer
    struct { float r, b; int w, h; } k = {radius, blur, w, h};
    u64 key = hash_bytes(&k, sizeof k, 21);
    for (int i = 0; i < shades.n; i++) if (shades.v[i]->key == key) { shades.v[i]->used = frame_no; return shades.v[i]; }
    shade_work += (i64)(ceilf(radius) + 8) * (e + (w + 1) / 2) * (e + (h + 1) / 2);
    if (shade_work > WORK_MOST) return NULL;
    Shade *s = xcalloc(1, sizeof *s);
    *s = (Shade){key, e + (w + 1) / 2, e + (h + 1) / 2, e, NULL, frame_no};
    s->a = xmalloc((size_t)(s->w * s->h) * sizeof *s->a);
    int rows = MIN((int)ceilf(radius), (h + 1) / 2); // rows of the shape whose ends are curved
    float *across = xmalloc((size_t)((rows + 1) * s->w) * sizeof(float)), *sum = xmalloc((size_t)s->w * sizeof(float));
    float c = 1 / (sigma * sqrtf(2));
    for (int y = 0; y <= rows; y++) {
        float d = radius - ((float)y + 0.5f), in = y < rows && d > 0 ? radius - sqrtf(MAX(radius * radius - d * d, 0)) : 0;
        for (int x = 0; x < s->w; x++) {
            float p = (float)(x - e) + 0.5f;
            across[y * s->w + x] = 0.5f * (erff((p - in) * c) - erff((p - ((float)w - in)) * c));
        }
    }
    for (int y = 0; y < s->h; y++) {
        float p = (float)(y - e) + 0.5f;
#define UP_TO(v) (0.5f * erff((p - (v)) * c))
        float mid = UP_TO((float)rows) - UP_TO((float)(h - rows));
        const float *a = across + rows * s->w;
        for (int x = 0; x < s->w; x++) sum[x] = a[x] * mid;
        for (int r = 0; r < rows; r++) {
            float g = UP_TO((float)r) - UP_TO((float)r + 1);
            if (r < h - 1 - r) g += UP_TO((float)(h - 1 - r)) - UP_TO((float)(h - r));
            if (g < 1e-7f) continue;
            a = across + r * s->w;
            for (int x = 0; x < s->w; x++) sum[x] += a[x] * g;
        }
#undef UP_TO
        for (int x = 0; x < s->w; x++) s->a[y * s->w + x] = (u16)(CLAMP(sum[x], 0, 1) * 65535 + 0.5f);
    }
    free(across);
    free(sum);
    vec_push(&shades, s);
    return s;
}
static void shades_gc(bool all) {
    for (int i = shades.n - 1; i >= 0; i--) if (all || frame_no - shades.v[i]->used > 240) {
        free(shades.v[i]->a);
        free(shades.v[i]);
        vec_del(&shades, i);
    }
    if (all) vec_free(&shades);
}

// ── Pictures at the size they are shown ─────────────────────────
typedef struct { u64 id; int frame, w, h; u32 used; Image *im; } Scaled;
static Vec(Scaled) scaled;
static size_t scaled_bytes;

typedef struct { const Image *im; Image *o; int n; } Bands;
static void band_job(void *ctx, int i) { const Bands *b = ctx; image_scale_rows(b->im, b->o, b->o->h * i / b->n, b->o->h * (i + 1) / b->n); }
static Image *made_smaller(const Image *im, int w, int h) { // a printed page or a photograph takes 50 ms on one processor
    if ((i64)im->w * im->h < 1 << 19) return image_scale(im, w, h);
    Bands b = {im, image_new(w, h), MIN(h, 16)};
    if (!b.o) return NULL;
    b.o->opaque = im->opaque;
    pool_run(band_job, &b, b.n, true);
    return b.o;
}
static void image_resolve(Cmd *m) {
    const Image *im = m->image.im;
    int w = (int)(m->image.base_w + 0.5f), h = (int)(m->image.base_h + 0.5f);
    const u32 *px = im->px + (size_t)m->image.frame * (size_t)im->w * (size_t)im->h;
    m->image.px = px; m->image.w = im->w; m->image.h = im->h;
    if (w < 1 || h < 1 || (w >= im->w && h >= im->h)) return; // larger or equal: sampled as it is
    w = MIN(w, im->w); h = MIN(h, im->h);
    Scaled *s = NULL;
    for (int i = 0; i < scaled.n; i++) {
        Scaled *c = &scaled.v[i];
        if (c->id == im->id && c->frame == m->image.frame && c->w == w && c->h == h) s = c;
    }
    if (!s) {
        Image one = {.w = im->w, .h = im->h, .px = (u32 *)px, .opaque = im->opaque, .frames = 1};
        Image *small = made_smaller(&one, w, h);
        if (!small) return;
        vec_push(&scaled, ((Scaled){im->id, m->image.frame, w, h, 0, small}));
        scaled_bytes += (size_t)w * (size_t)h * 4;
        s = &scaled.v[scaled.n - 1];
    }
    s->used = frame_no;
    m->image.px = s->im->px; m->image.w = w; m->image.h = h;
}
static void scaled_gc(bool all) {
    for (int i = scaled.n - 1; i >= 0; i--) {
        u32 age = frame_no - scaled.v[i].used;
        if (!all && age <= (scaled_bytes > 32u << 20 ? 2 : 600)) continue;
        scaled_bytes -= (size_t)scaled.v[i].w * (size_t)scaled.v[i].h * 4;
        image_free(scaled.v[i].im);
        vec_del(&scaled, i);
    }
    if (all) vec_free(&scaled);
}

// ── Painting one command into one tile ──────────────────────────
typedef struct {
    const DrawList *d;
    u32 *px;
    int stride;
    IRect r;
    const RRect *clip[MAX_CLIPS]; // rounded clips that cut into what is being painted
    int nclip;
    u8 cov[TILE_W + 8], tmp[TILE_W + 8];
    u32 src[TILE_W + 8];
} Tile;

static inline u32 *at(Tile *t, int x, int y) { return t->px + (ptrdiff_t)y * t->stride + x; }

static void clip_row(Tile *t, int y, int xa, int xb, int *sa, int *sb) {
    if (!t->nclip) return;
    if (*sb > *sa) memset(t->cov + (*sa - xa), 255, (size_t)(*sb - *sa));
    for (int i = 0; i < t->nclip; i++) {
        int ca, cb;
        if (!rr_row(t->clip[i], y, xa, xb, t->tmp, &ca, &cb)) { memset(t->cov, 0, (size_t)(xb - xa)); *sa = *sb = xb; return; }
        for (int x = xa; x < ca; x++) t->cov[x - xa] = (u8)div255((u32)t->cov[x - xa] * t->tmp[x - xa]);
        for (int x = cb; x < xb; x++) t->cov[x - xa] = (u8)div255((u32)t->cov[x - xa] * t->tmp[x - xa]);
        *sa = MAX(*sa, ca); *sb = MIN(*sb, cb);
        if (*sa >= *sb) *sa = *sb = xb;
    }
}
static void put_ink(Tile *t, int y, int xa, int xb, int sa, int sb, const Ink *k) {
    clip_row(t, y, xa, xb, &sa, &sb);
    u32 *p = at(t, xa, y);
    if (sa > xa) fill_cov(p, sa - xa, k, t->cov);
    if (sb > sa) fill(p + (sa - xa), sb - sa, k);
    if (xb > sb) fill_cov(p + (sb - xa), xb - sb, k, t->cov + (sb - xa));
}
static void put_src(Tile *t, int y, int xa, int xb, int sa, int sb, const u32 *src, bool opaque) {
    clip_row(t, y, xa, xb, &sa, &sb);
    u32 *p = at(t, xa, y);
    if (sa > xa) copy_cov(p, sa - xa, src, t->cov);
    if (sb > sa) copy(p + (sa - xa), sb - sa, src + (sa - xa), opaque);
    if (xb > sb) copy_cov(p + (sb - xa), xb - sb, src + (sb - xa), t->cov + (sb - xa));
}

static void paint_rect(Tile *t, const Cmd *m, IRect b) {
    Ink k = ink_of(premul(m->c));
    int sa, sb;
    for (int y = b.y; y < b.y + b.h; y++)
        if (rr_row(&m->rr, y, b.x, b.x + b.w, t->cov, &sa, &sb)) put_ink(t, y, b.x, b.x + b.w, sa, sb, &k);
}
static void paint_border(Tile *t, const Cmd *m, IRect b) {
    Ink k = ink_of(premul(m->c));
    RRect in = rr_inner(m);
    bool hollow = in.x1 > in.x0 && in.y1 > in.y0;
    int xa = b.x, xb = b.x + b.w, sa, sb, ia, ib;
    for (int y = b.y; y < b.y + b.h; y++) {
        if (!rr_row(&m->rr, y, xa, xb, t->cov, &sa, &sb)) continue;
        if (!hollow || !rr_row(&in, y, xa, xb, t->tmp, &ia, &ib)) { put_ink(t, y, xa, xb, sa, sb, &k); continue; }
        if (sa < ia) memset(t->cov + (sa - xa), 255, (size_t)(MIN(sb, ia) - sa));
        if (sb > ib) memset(t->cov + (MAX(sa, ib) - xa), 255, (size_t)(sb - MAX(sa, ib)));
        for (int x = xa; x < ia; x++) t->cov[x - xa] = (u8)MAX(0, t->cov[x - xa] - t->tmp[x - xa]);
        for (int x = ib; x < xb; x++) t->cov[x - xa] = (u8)MAX(0, t->cov[x - xa] - t->tmp[x - xa]);
        if (t->nclip) {
            if (ib > ia) memset(t->cov + (ia - xa), 0, (size_t)(ib - ia));
            put_ink(t, y, xa, xb, xb, xb, &k);
        } else { // nothing to do between the two sides, which is most of it
            if (ia > xa) fill_cov(at(t, xa, y), ia - xa, &k, t->cov);
            if (xb > ib) fill_cov(at(t, ib, y), xb - ib, &k, t->cov + (ib - xa));
        }
    }
}
static void paint_gradient(Tile *t, const Cmd *m, IRect b) {
    u32 p0 = premul(m->c), p1 = premul(m->c2);
    float h = m->rr.y1 - m->rr.y0;
    bool opaque = m->c >> 24 == 255 && m->c2 >> 24 == 255;
    // Exact premultiplied ends, so slow ramps do not start with a rounding step
    float e0[4], e1[4];
    for (int i = 0; i < 4; i++) {
        float a0 = (float)(m->c >> 24) / 255, a1 = (float)(m->c2 >> 24) / 255;
        e0[i] = i == 3 ? a0 * 255 : (float)(m->c >> 8 * i & 255) * a0;
        e1[i] = i == 3 ? a1 * 255 : (float)(m->c2 >> 8 * i & 255) * a1;
    }
    bool same = p0 == p1;
    int sa, sb;
    for (int y = b.y; y < b.y + b.h; y++) {
        if (!rr_row(&m->rr, y, b.x, b.x + b.w, t->cov, &sa, &sb)) continue;
        float f = CLAMP(((float)y + 0.5f - m->rr.y0) / h, 0, 1);
        u32 row[8] = {0};
        for (int x = 0; x < 8; x++) {
            u32 n = same ? 32768 : dither[y & 7][x];
            for (int i = 0; i < 4; i++) row[x] |= MIN(((u32)((e0[i] + (e1[i] - e0[i]) * f) * 65536) + n) >> 16, 255) << 8 * i;
        }
        for (int x = 0; x < b.w; x++) t->src[x] = row[(b.x + x) & 7];
        put_src(t, y, b.x, b.x + b.w, sa, sb, t->src, opaque);
    }
}
WIDE static void shade_row(u32 *p, int n, const u32 rgb[4], const u32 *strong, const u32 *noise, int x0) {
    for (int x = 0; x < n; x++) {
        u32 d = p[x], a = strong[x], e = noise[(x0 + x) & 7];
        u32 b0 = ((d & 255) * (65536 - a) + rgb[0] * a + e) >> 16, b1 = ((d >> 8 & 255) * (65536 - a) + rgb[1] * a + e) >> 16;
        u32 b2 = ((d >> 16 & 255) * (65536 - a) + rgb[2] * a + e) >> 16, b3 = ((d >> 24) * (65536 - a) + rgb[3] * a + e) >> 16;
        p[x] = b0 | b1 << 8 | b2 << 16 | b3 << 24;
    }
}
// How strong a row of shadow is at n places from x0 on; row holds its left end, which the right one mirrors. 0: not at all
WIDE static u32 shade_strength(u32 *strong, int n, const u16 *row, int half, int x0, int w, const u8 *cov, u32 alpha) {
    u32 most = 0;
    int from = CLAMP(half - x0, 0, n), to = CLAMP(w - half - x0, from, n); // between them all are alike
    for (int x = 0; x < from; x++) strong[x] = row[MIN(x0 + x, w - 1 - x0 - x)];
    for (int x = from; x < to; x++) strong[x] = row[half - 1];
    for (int x = to; x < n; x++) strong[x] = row[w - 1 - x0 - x];
    if (cov) for (int x = 0; x < n; x++) strong[x] = strong[x] * cov[x] / 255;
    for (int x = 0; x < n; x++) {
        u32 a = (strong[x] * alpha + 127) / 255;
        strong[x] = a += a >> 15;
        most |= a;
    }
    return most;
}
static void paint_shadow(Tile *t, const Cmd *m, IRect b) {
    const Shade *s = m->res;
    if (!s) return;
    u32 rgb[4] = {m->c & 255, m->c >> 8 & 255, m->c >> 16 & 255, 255}, alpha = m->c >> 24;
    int e = s->e, w = m->shadow.sw + 2 * e, h = m->shadow.sh + 2 * e, left = m->shadow.sx - e, top = m->shadow.sy - e;
    int xb = b.x + b.w, sa, sb;
    for (int y = b.y; y < b.y + b.h; y++) {
        int ry = y - top;
        const u16 *row = s->a + MIN(MIN(ry, h - 1 - ry), s->h - 1) * s->w;
        // Not under the shape, but fully under its soft edge pixels, or a light rim would show
        if (!rr_row(&m->rr, y, b.x, xb, t->cov, &sa, &sb)) sa = sb = xb;
        int ca = b.x, cb = b.x;
        if (t->nclip) { ca = cb = xb; memset(t->cov, 255, (size_t)b.w); clip_row(t, y, b.x, xb, &ca, &cb); }
        u32 *p = at(t, b.x, y);
        u32 strong[TILE_W];
        if (!shade_strength(strong, b.w, row, s->w, b.x - left, w, t->nclip ? t->cov : NULL, alpha)) continue;
        shade_row(p, sa - b.x, rgb, strong, dither[y & 7], b.x);
        shade_row(p + (sb - b.x), xb - sb, rgb, strong + (sb - b.x), dither[y & 7], sb);
    }
}
static inline float cover(float d, float hw) { // a stroke hw to each side, d from its middle, seen by a pixel
    return CLAMP(MIN(d + 0.5f, hw) - MAX(d - 0.5f, -hw), 0, 1);
}
static void paint_line(Tile *t, const Cmd *m, IRect b) {
    Ink k = ink_of(premul(m->c));
    float ax = m->line.x0, ay = m->line.y0, vx = m->line.x1 - ax, vy = m->line.y1 - ay, vv = vx * vx + vy * vy, inv = vv > 0 ? 1 / vv : 0, hw = m->line.hw;
    for (int y = b.y; y < b.y + b.h; y++) {
        for (int x = 0; x < b.w; x++) {
            float px = (float)(b.x + x) + 0.5f - ax, py = (float)y + 0.5f - ay, u = (px * vx + py * vy) * inv;
            u = CLAMP(u, 0, 1);
            float ex = px - u * vx, ey = py - u * vy;
            t->cov[x] = (u8)(cover(sqrtf(ex * ex + ey * ey), hw) * 255 + 0.5f);
        }
        put_ink(t, y, b.x, b.x + b.w, b.x + b.w, b.x + b.w, &k);
    }
}
static void paint_arc(Tile *t, const Cmd *m, IRect b) {
    Ink k = ink_of(premul(m->c));
    float r = m->arc.r, hw = m->arc.hw, sweep = m->arc.to - m->arc.from, turn = 2 * (float)M_PI;
    float a0 = m->arc.from * turn, a1 = m->arc.to * turn;
    float x0 = r * sinf(a0), y0 = -r * cosf(a0), x1 = r * sinf(a1), y1 = -r * cosf(a1); // the round ends
    for (int y = b.y; y < b.y + b.h; y++) {
        for (int x = 0; x < b.w; x++) {
            float px = (float)(b.x + x) + 0.5f - m->arc.cx, py = (float)y + 0.5f - m->arc.cy, d = fabsf(sqrtf(px * px + py * py) - r);
            t->cov[x] = 0;
            if (d >= hw + 0.5f) continue;
            if (sweep < 1) {
                float u = atan2f(px, -py) / turn - m->arc.from;
                if (u - floorf(u) > sweep) d = sqrtf(MIN((px - x0) * (px - x0) + (py - y0) * (py - y0), (px - x1) * (px - x1) + (py - y1) * (py - y1)));
            }
            t->cov[x] = (u8)(cover(d, hw) * 255 + 0.5f);
        }
        put_ink(t, y, b.x, b.x + b.w, b.x + b.w, b.x + b.w, &k);
    }
}
static inline u32 blend2(u32 a, u32 b, u32 f) { // f of 256
    u32 rb = ((a & 0xFF00FF) * (256 - f) + (b & 0xFF00FF) * f + 0x800080) >> 8 & 0xFF00FF;
    u32 ag = ((a >> 8 & 0xFF00FF) * (256 - f) + (b >> 8 & 0xFF00FF) * f + 0x800080) & 0xFF00FF00;
    return rb | ag;
}
static void paint_image(Tile *t, const Cmd *m, IRect b) {
    int iw = m->image.w, ih = m->image.h, sa, sb;
    float w = m->rr.x1 - m->rr.x0, h = m->rr.y1 - m->rr.y0;
    bool exact = w == (float)iw && h == (float)ih && m->rr.x0 == floorf(m->rr.x0) && m->rr.y0 == floorf(m->rr.y0);
    u32 alpha = m->c >> 24;
    bool opaque = m->image.im->opaque && alpha == 255;
    for (int y = b.y; y < b.y + b.h; y++) {
        if (!rr_row(&m->rr, y, b.x, b.x + b.w, t->cov, &sa, &sb)) continue;
        const u32 *src;
        if (exact) src = m->image.px + (ptrdiff_t)(y - (int)m->rr.y0) * iw + (b.x - (int)m->rr.x0);
        else {
            float v = CLAMP(((float)y + 0.5f - m->rr.y0) * (float)ih / h - 0.5f, 0, (float)(ih - 1));
            int v0 = (int)v, v1 = MIN(v0 + 1, ih - 1);
            u32 fv = (u32)((v - (float)v0) * 256);
            const u32 *ra = m->image.px + (ptrdiff_t)v0 * iw, *rb = m->image.px + (ptrdiff_t)v1 * iw;
            for (int x = 0; x < b.w; x++) {
                float u = CLAMP(((float)(b.x + x) + 0.5f - m->rr.x0) * (float)iw / w - 0.5f, 0, (float)(iw - 1));
                int u0 = (int)u, u1 = MIN(u0 + 1, iw - 1);
                u32 fu = (u32)((u - (float)u0) * 256);
                t->src[x] = blend2(blend2(ra[u0], ra[u1], fu), blend2(rb[u0], rb[u1], fu), fv);
            }
            src = t->src;
        }
        if (alpha < 255) {
            for (int x = 0; x < b.w; x++) t->src[x] = dim(src[x], alpha);
            src = t->src;
        }
        put_src(t, y, b.x, b.x + b.w, sa, sb, src, opaque);
    }
}

static void paint_mask(Tile *t, IRect b, int x, int y, int w, int h, const u8 *mask, const u8 *lut, const Ink *k) {
    IRect g = ir_and((IRect){x, y, w, h}, b);
    for (int r = g.y; r < g.y + g.h; r++) {
        const u8 *s = mask + (ptrdiff_t)(r - y) * w + (g.x - x);
        if (lut) for (int i = 0; i < g.w; i++) t->cov[i] = lut[s[i]];
        else memcpy(t->cov, s, (size_t)g.w);
        put_ink(t, r, g.x, g.x + g.w, g.x + g.w, g.x + g.w, k);
    }
}
static void paint_picture(Tile *t, IRect b, int x, int y, int w, int h, const u32 *px, u32 alpha) {
    IRect g = ir_and((IRect){x, y, w, h}, b);
    for (int r = g.y; r < g.y + g.h; r++) {
        const u32 *s = px + (ptrdiff_t)(r - y) * w + (g.x - x);
        if (alpha < 255) {
            for (int i = 0; i < g.w; i++) t->src[i] = dim(s[i], alpha);
            s = t->src;
        }
        put_src(t, r, g.x, g.x + g.w, g.x, g.x + g.w, s, false);
    }
}
static void paint_zoomed(Tile *t, IRect b, const StampSpec *s, const StampPic *p, u32 alpha) {
    float k = 1 / s->zoom;
    for (int y = b.y; y < b.y + b.h; y++) {
        float v = ((float)y + 0.5f - s->y) * k - (float)p->y - 0.5f, vf = floorf(v);
        int v0 = (int)vf;
        for (int x = 0; x < b.w; x++) {
            float u = ((float)(b.x + x) + 0.5f - s->x) * k - (float)p->x - 0.5f, uf = floorf(u);
            int u0 = (int)uf;
#define PX(i, j) ((i) >= 0 && (j) >= 0 && (i) < p->w && (j) < p->h ? p->px[(j) * p->w + (i)] : 0)
            u32 fu = (u32)((u - uf) * 256), fv = (u32)((v - vf) * 256);
            t->src[x] = dim(blend2(blend2(PX(u0, v0), PX(u0 + 1, v0), fu), blend2(PX(u0, v0 + 1), PX(u0 + 1, v0 + 1), fu), fv), alpha);
#undef PX
        }
        put_src(t, y, b.x, b.x + b.w, b.x, b.x + b.w, t->src, false);
    }
}
static void paint_text(Tile *t, const Cmd *m, IRect b) {
    Ink k = ink_of(premul(m->c));
    const u8 *lut = m->res;
    const TextGlyph *g = t->d->glyphs.v + m->text.first;
    for (int i = 0; i < m->text.n; i++, g++) {
        if (g->px >= b.x + b.w || g->px + g->g.w <= b.x) continue;
        if (g->g.mask) paint_mask(t, b, g->px, g->py, g->g.w, g->g.h, g->g.mask, lut, &k);
        else if (g->g.color) paint_picture(t, b, g->px, g->py, g->g.w, g->g.h, g->g.color, m->c >> 24);
    }
}

static void find_clips(Tile *t, int clip, IRect b) {
    t->nclip = 0;
    for (; clip >= 0; clip = t->d->clips.v[clip].parent) {
        const Clip *c = &t->d->clips.v[clip];
        if (!c->round) continue;
        const RRect *q = &c->rr;
        float x0 = (float)b.x, y0 = (float)b.y, x1 = (float)(b.x + b.w), y1 = (float)(b.y + b.h);
        float l = MAX(q->r[0], q->r[3]), r = MAX(q->r[1], q->r[2]), u = MAX(q->r[0], q->r[1]), d = MAX(q->r[2], q->r[3]);
        bool in = x0 >= q->x0 && y0 >= q->y0 && x1 <= q->x1 && y1 <= q->y1;
        if (in && ((x0 >= q->x0 + l && x1 <= q->x1 - r) || (y0 >= q->y0 + u && y1 <= q->y1 - d))) continue;
        t->clip[t->nclip++] = q;
    }
}
static void paint_tile(Tile *t) {
    const DrawList *d = t->d;
    int first = d->cmds.n - 1;
    while (first >= 0 && !(d->cmds.v[first].solid.w && ir_has(d->cmds.v[first].solid, t->r))) first--;
    if (first < 0) {
        for (int y = t->r.y; y < t->r.y + t->r.h; y++) memset(at(t, t->r.x, y), 0, (size_t)t->r.w * 4);
        first = 0;
    }
    for (int i = first; i < d->cmds.n; i++) {
        const Cmd *m = &d->cmds.v[i];
        IRect b = ir_and(m->box, t->r);
        if (!b.w || (m->hole.w && ir_has(m->hole, b))) continue;
        find_clips(t, m->clip, b);
        switch ((Op)m->op) {
        case OP_RECT: paint_rect(t, m, b); break;
        case OP_BORDER: paint_border(t, m, b); break;
        case OP_GRADIENT: paint_gradient(t, m, b); break;
        case OP_SHADOW: paint_shadow(t, m, b); break;
        case OP_LINE: paint_line(t, m, b); break;
        case OP_ARC: paint_arc(t, m, b); break;
        case OP_IMAGE: paint_image(t, m, b); break;
        case OP_TEXT: paint_text(t, m, b); break;
        case OP_ICON: {
            const Mask *k = m->res;
            Ink c = ink_of(premul(m->c));
            if (k) paint_mask(t, b, (int)floorf(m->icon.x), (int)floorf(m->icon.y), k->w, k->h, k->a, NULL, &c);
            break;
        }
        case OP_STAMP: {
            const StampPic *p = m->res;
            const StampSpec *s = &d->stamps.v[m->stamp.index];
            if (p && s->zoom == 1) paint_picture(t, b, (int)s->x + p->x, (int)s->y + p->y, p->w, p->h, p->px, m->c >> 24);
            else if (p) paint_zoomed(t, b, s, p, m->c >> 24);
            break;
        }
        }
    }
}

// ── Worker threads: asleep unless a large area is being painted ─
static struct {
    pthread_mutex_t lock;
    pthread_cond_t wake, idle;
    pthread_t threads[7];
    int n;
    bool started, quit, open;
    u32 round;
    int busy;
    // The job
    void (*fn)(void *ctx, int i);
    void *ctx;
    int count;
    atomic_int next;
} pool = {.lock = PTHREAD_MUTEX_INITIALIZER, .wake = PTHREAD_COND_INITIALIZER, .idle = PTHREAD_COND_INITIALIZER};

static void work(void) {
    for (int i; (i = atomic_fetch_add(&pool.next, 1)) < pool.count;) pool.fn(pool.ctx, i);
}
static void *worker(void *arg UNUSED) {
    u32 seen = 0;
    pthread_mutex_lock(&pool.lock);
    while (!pool.quit) {
        if (!pool.open || pool.round == seen) { pthread_cond_wait(&pool.wake, &pool.lock); continue; }
        seen = pool.round;
        pool.busy++;
        pthread_mutex_unlock(&pool.lock);
        work();
        pthread_mutex_lock(&pool.lock);
        if (!--pool.busy) pthread_cond_signal(&pool.idle);
    }
    pthread_mutex_unlock(&pool.lock);
    return NULL;
}
static void pool_start(void) {
    pool.started = true;
    pool.quit = false;
    int want = CLAMP((int)sysconf(_SC_NPROCESSORS_ONLN) - 1, 0, COUNT(pool.threads));
    pthread_attr_t at_;
    pthread_attr_init(&at_);
    pthread_attr_setstacksize(&at_, 512 << 10);
    sigset_t all, old;
    sigfillset(&all);
    pthread_sigmask(SIG_SETMASK, &all, &old); // signals belong to the interface thread
    while (pool.n < want && !pthread_create(&pool.threads[pool.n], &at_, worker, NULL)) pool.n++;
    pthread_sigmask(SIG_SETMASK, &old, NULL);
    pthread_attr_destroy(&at_);
}
void pool_run(void (*fn)(void *ctx, int i), void *ctx, int n, bool share) {
    pool.fn = fn; pool.ctx = ctx; pool.count = n;
    atomic_store(&pool.next, 0);
    share = share && n > 1;
    if (share && !pool.started) pool_start();
    share = share && pool.n;
    if (share) {
        pthread_mutex_lock(&pool.lock);
        pool.open = true;
        pool.round++;
        pthread_cond_broadcast(&pool.wake);
        pthread_mutex_unlock(&pool.lock);
    }
    work();
    if (share) {
        pthread_mutex_lock(&pool.lock);
        pool.open = false;
        while (pool.busy) pthread_cond_wait(&pool.idle, &pool.lock);
        pthread_mutex_unlock(&pool.lock);
    }
}
typedef struct { const DrawList *d; u32 *px; int stride; const IRect *tiles; } Canvas;
static void tile_job(void *ctx, int i) {
    const Canvas *c = ctx;
    Tile t;
    t.d = c->d; t.px = c->px; t.stride = c->stride; t.r = c->tiles[i];
    paint_tile(&t);
}

// ── What changed ────────────────────────────────────────────────
Target *target_new(void) { return xcalloc(1, sizeof(Target)); }
void target_free(Target *t) { if (t) free(t->cells); free(t); }
void target_forget(Target *t) { t->w = t->h = 0; }

static inline u64 stir(u64 h, u64 v) {
    h = (h ^ v) * 0x9FB21C651E98DF25u;
    return h ^ h >> 29;
}
static void hash_cells(DrawList *d, int w, int h, int cw, int ch) {
    for (int i = 0; i < cw * ch; i++) d->cells[i] = 0x51ED270B;
    IRect win = {0, 0, w, h};
    for (int i = 0; i < d->cmds.n; i++) {
        const Cmd *m = &d->cmds.v[i];
        IRect b = ir_and(m->box, win);
        if (!b.w) continue;
        for (int y = b.y / CELL; y <= (b.y + b.h - 1) / CELL; y++)
            for (int x = b.x / CELL; x <= (b.x + b.w - 1) / CELL; x++) {
                u64 *c = &d->cells[y * cw + x];
                IRect cell = {x * CELL, y * CELL, MIN(CELL, w - x * CELL), MIN(CELL, h - y * CELL)};
                if (m->solid.w && ir_has(m->solid, cell)) *c = m->op == OP_RECT ? stir(77, m->c) : stir(78, m->hash); // hides all before it
                else if (!(m->hole.w && ir_has(m->hole, cell))) *c = stir(*c, m->hash);
            }
    }
}
// Cells that differ, as rectangles in pixels: runs, joined with an equal run above
typedef Vec(IRect) Rects;
static void changed(const u64 *now, const u64 *before, int w, int h, int cw, int ch, Rects *out) {
    if (!before) { vec_push(out, ((IRect){0, 0, w, h})); return; }
    int above = 0; // first rectangle that ends in the row above
    for (int y = 0; y < ch; y++) {
        int row = out->n;
        for (int x = 0; x < cw; x++) {
            if (now[y * cw + x] == before[y * cw + x]) continue;
            int x0 = x;
            while (x < cw && now[y * cw + x] != before[y * cw + x]) x++;
            IRect r = {x0 * CELL, y * CELL, MIN(x * CELL, w) - x0 * CELL, MIN((y + 1) * CELL, h) - y * CELL};
            for (int i = above; i < row; i++) {
                IRect *a = &out->v[i];
                if (a->x == r.x && a->w == r.w && a->y + a->h == r.y) {
                    r.y = a->y;
                    r.h += a->h;
                    a->w = 0;
                    break;
                }
            }
            vec_push(out, r);
        }
        above = row;
    }
    int n = 0;
    for (int i = 0; i < out->n; i++) if (out->v[i].w) out->v[n++] = out->v[i];
    out->n = n;
}
static IRect hull(IRect a, IRect b) {
    int x0 = MIN(a.x, b.x), y0 = MIN(a.y, b.y), x1 = MAX(a.x + a.w, b.x + b.w), y1 = MAX(a.y + a.h, b.y + b.h);
    return (IRect){x0, y0, x1 - x0, y1 - y0};
}

// Finds glyphs, masks and pictures on this thread, so that workers only read
static void resolve(DrawList *d, const Rects *dirty) {
    for (int i = 0; i < d->cmds.n; i++) {
        Cmd *m = &d->cmds.v[i];
        m->res = NULL;
        bool hit = false;
        for (int r = 0; r < dirty->n && !hit; r++) hit = ir_and(m->box, dirty->v[r]).w > 0;
        if (!hit) continue;
        switch ((Op)m->op) {
        case OP_SHADOW: m->res = shade_get(m->rr.r[0], m->shadow.blur, m->shadow.sw, m->shadow.sh); break;
        case OP_IMAGE: image_resolve(m); break;
        case OP_ICON:
            m->res = icon_mask(m->icon.ic, m->icon.size, (int)((m->icon.x - floorf(m->icon.x)) * 4), (int)((m->icon.y - floorf(m->icon.y)) * 4));
            break;
        case OP_STAMP: m->res = stamp_want(&d->stamps.v[m->stamp.index]); break;
        case OP_TEXT:
            m->res = text_coverage(m->c & 0xFFFFFF);
            for (int g = m->text.first; g < m->text.first + m->text.n; g++) {
                TextGlyph *q = &d->glyphs.v[g];
                float fx = floorf(q->x), y = floorf(m->text.y + q->y + 0.5f);
                q->g = *glyph_image(q->face, q->glyph, m->text.size, q->x - fx, m->text.weight, m->text.italic);
                q->px = (int)fx + q->g.x;
                q->py = (int)y + q->g.y;
            }
            break;
        default: break;
        }
    }
    icons_paint();
    stamps_paint();
}

int dl_render(DrawList *d, Target *t, u32 *px, int w, int h, int stride_px, IRect *dmg, int max) {
    if (w <= 0 || h <= 0 || !px) return 0;
    if (!dither[0][0]) dither_init();
    frame_no++;
    shade_work = 0;
    int cw = (w + CELL - 1) / CELL, ch = (h + CELL - 1) / CELL;
    size_t bytes = (size_t)(cw * ch) * sizeof(u64);
    d->cells = xrealloc(d->cells, bytes);
    hash_cells(d, w, h, cw, ch);

    static Rects dirty, tiles;
    dirty.n = tiles.n = 0;
    changed(d->cells, t->w == w && t->h == h ? t->cells : NULL, w, h, cw, ch, &dirty);
    if (dirty.n) {
        resolve(d, &dirty);
        i64 area = 0;
        for (int i = 0; i < dirty.n; i++) {
            IRect r = dirty.v[i];
            area += (i64)r.w * r.h;
            for (int y = r.y; y < r.y + r.h; y += CELL)
                for (int x = r.x; x < r.x + r.w; x += TILE_W)
                    vec_push(&tiles, ((IRect){x, y, MIN(TILE_W, r.x + r.w - x), MIN(CELL, r.y + r.h - y)}));
        }
        pool_run(tile_job, &(Canvas){d, px, stride_px, tiles.v}, tiles.n, area > 200000);
    }
    t->cells = xrealloc(t->cells, bytes);
    memcpy(t->cells, d->cells, bytes);
    t->w = w; t->h = h;

    // The compositor is told what differs from the frame it shows, whichever buffer that was in
    dirty.n = 0;
    changed(d->cells, d->shown_w == w && d->shown_h == h ? d->shown : NULL, w, h, cw, ch, &dirty);
    u64 *swap = d->shown;
    d->shown = d->cells; d->cells = swap;
    d->shown_w = w; d->shown_h = h;
    while (dirty.n > MAX(max, 1)) { // join the last with whichever grows least
        IRect last = dirty.v[--dirty.n];
        int best = 0;
        i64 least = INT64_MAX;
        for (int i = 0; i < dirty.n; i++) {
            IRect u = hull(dirty.v[i], last);
            i64 grow = (i64)u.w * u.h - (i64)dirty.v[i].w * dirty.v[i].h;
            if (grow < least) least = grow, best = i;
        }
        dirty.v[best] = hull(dirty.v[best], last);
    }
    int n = MIN(dirty.n, max);
    for (int i = 0; i < n; i++) dmg[i] = dirty.v[i];

    shades_gc(false);
    scaled_gc(false);
    icon_gc();
    stamp_gc();
    return n;
}
void render_shutdown(void) {
    if (pool.started) {
        pthread_mutex_lock(&pool.lock);
        pool.quit = true;
        pthread_cond_broadcast(&pool.wake);
        pthread_mutex_unlock(&pool.lock);
        for (int i = 0; i < pool.n; i++) pthread_join(pool.threads[i], NULL);
        pool.n = 0;
        pool.started = false;
    }
    shades_gc(true);
    scaled_gc(true);
    icon_free_all();
    stamp_free_all();
}
