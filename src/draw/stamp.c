// Postage stamps and postmarks. A stamp is painted once per size and kept; so
// is its postmark, which is then laid over it, turned and scaled as it lands.
// stamp_want notes what is missing, stamps_paint paints all of it on every core.
// What touches every pixel goes row by row, one plain loop for each step, with everything decided outside of it: the
// compiler then does eight pixels at once. The order of the arithmetic matters: a stamp is the same to the bit everywhere
#if defined __GNUC__ && !defined __clang__
#pragma GCC optimize("O2", "tree-vectorize", "vect-cost-model=dynamic", "no-math-errno", "no-trapping-math")
#endif
#include "draw/cmd.h"
#include <math.h>
#include <time.h>

#define PI 3.14159265f
#define TAU 6.2831853f
typedef struct { float r, g, b; } Rgb;

INSIDE float clamp01(float v) { return CLAMP(v, 0, 1); }
INSIDE float lerp(float a, float b, float t) { return a + (b - a) * t; }
INSIDE float ramp(float a, float b, float v) { v = clamp01((v - a) / (b - a)); return v * v * (3 - 2 * v); }
INSIDE float cover(float d, float hw) { return clamp01(MIN(fabsf(d) + 0.5f, hw) - MAX(fabsf(d) - 0.5f, -hw)); } // a line, as a pixel sees it
// These run for every pixel, and libm's are function calls. Good to 1e-5, far less than anybody sees
INSIDE float down(float v) { float i = (float)(int)v; return i > v ? i - 1 : i; }
INSIDE float whole(float v) { return down(v + 0.5f); }
INSIDE float wave_sin(float a) {
    a -= TAU * whole(a * (1 / TAU));
    a = a > PI / 2 ? PI - a : a < -PI / 2 ? -PI - a : a;
    float q = a * a;
    return a * (1 + q * (-1.6666654e-1f + q * (8.3321608e-3f + q * -1.9515296e-4f)));
}
INSIDE float wave_cos(float a) { return wave_sin(a + PI / 2); }
INSIDE float angle(float y, float x) { // atan2
    float ax = fabsf(x), ay = fabsf(y), hi = MAX(ax, ay), t = hi > 0 ? MIN(ax, ay) / hi : 0, q = t * t;
    float a = t * (0.99997726f + q * (-0.33262347f + q * (0.19354346f + q * (-0.11643287f + q * (0.05265332f + q * -0.01172120f)))));
    if (ay > ax) a = PI / 2 - a;
    if (x < 0) a = PI - a;
    return y < 0 ? -a : a;
}
INSIDE float len(float x, float y) { return sqrtf(x * x + y * y); }
INSIDE Rgb rgb(Color c) { return (Rgb){(float)(c >> 16 & 255) / 255, (float)(c >> 8 & 255) / 255, (float)(c & 255) / 255}; }
INSIDE Rgb blend(Rgb a, Rgb b, float t) { return (Rgb){lerp(a.r, b.r, t), lerp(a.g, b.g, t), lerp(a.b, b.b, t)}; }
INSIDE u32 pack(Rgb c, float a) { // premultiplied
    return (u32)(int)(a * 255 + 0.5f) << 24 | (u32)(int)(c.r * a * 255 + 0.5f) << 16 | (u32)(int)(c.g * a * 255 + 0.5f) << 8 | (u32)(int)(c.b * a * 255 + 0.5f);
}

// ── What belongs to a person ────────────────────────────────────
static const Color inks[8] = {0xFFC8385A, 0xFF2C5F93, 0xFF23806B, 0xFFB9791F, 0xFF7B4A8E, 0xFF50677F, 0xFFA94F35, 0xFF5E7A32};
static u64 next(u64 *s) { // splitmix
    u64 z = *s += 0x9E3779B97F4A7C15u;
    z = (z ^ z >> 30) * 0xBF58476D1CE4E5B9u;
    z = (z ^ z >> 27) * 0x94D049BB133111EBu;
    return z ^ z >> 31;
}
static float between(u64 *s, float lo, float hi) { return lo + (hi - lo) * (float)(next(s) >> 40) / 16777216; }
static int among(u64 *s, int lo, int hi) { return lo + (int)(next(s) >> 33) % (hi - lo + 1); }

static Color ink_for(u64 seed, bool dark) {
    Color c = inks[next(&seed) >> 32 & 7];
    return dark ? mix(c, 0xFFFFFFFF, 0.06f) : c;
}
Color stamp_ink(const char *seed, bool dark) { return ink_for(hash_str(seed), dark); }

// ── The engraving: how much paper shows through the ink at a point ─
typedef enum { ENG_SPIRO, ENG_RINGS, ENG_RAYS, ENG_MOIRE, ENG_WAVES, ENG_BAND, ENG_BARLEY, ENG_LATTICE, ENG_COUNT } Engraving;
typedef struct {
    Engraving kind;
    int n, k;
    float a, b, c, turn;
    float unit; // half the field's width, in pixels
    float period, width; // of the lines, in pixels
    int frame;
    Rgb ink;
    float ca, sa;        // of its slant
    int lines;           // how many curves of one shape, and for each of them:
    float ox[32], oy[32]; // the centre of a circle, or cosine and sine of its shift
} Plate;

static Plate plate_for(u64 seed, float unit, bool dark) {
    Plate p = {.unit = unit};
    u64 s = seed;
    p.ink = rgb(ink_for(seed, dark));
    next(&s);
    p.kind = (Engraving)among(&s, 0, ENG_COUNT - 1);
    p.a = between(&s, 0, 1); p.b = between(&s, 0, 1); p.c = between(&s, 0, 1);
    p.turn = between(&s, 0, TAU);
    p.k = among(&s, 0, 100);
    p.frame = among(&s, 0, 3);
    // As fine as this size can show
    p.period = MAX(unit * 0.105f, 2.6f);
    p.width = MAX(unit * 0.02f, 0.5f);
    float slant = p.kind == ENG_WAVES ? p.a * PI : p.turn;
    p.ca = cosf(slant); p.sa = sinf(slant);
    bool spiro = p.kind == ENG_SPIRO;
    if (spiro) p.lines = (10 + p.k % 4 * 2) * (unit > 34 ? 2 : 1);
    if (p.kind == ENG_BAND) p.lines = unit > 34 ? 6 : unit < 24 ? 2 : 3;
    for (int i = 0; i < p.lines; i++) {
        float a = p.turn + TAU * (float)i / (float)p.lines, at = spiro ? unit * (0.42f + 0.2f * p.a) : 1;
        p.ox[i] = at * cosf(a);
        p.oy[i] = at * sinf(a);
    }
    return p;
}
// Lines at whole numbers of f, whose slope is g per pixel; tone is the part of the period they fill
INSIDE float ruled(float f, float g, float tone) {
    float period = 1 / MAX(g, 1e-4f), d = (f - down(f + 0.5f)) * period;
    float line = cover(d, period * tone / 2);
    return lerp(tone, line, ramp(1.5f, 2.4f, period)); // too fine to be drawn: an even tone
}
INSIDE float field(const Plate *p, Engraving kind, float x, float y, int layer) { // kind is p's, but known when this is compiled
    float r = len(x, y), t = kind == ENG_MOIRE || kind == ENG_WAVES || kind == ENG_LATTICE ? 0 : angle(y, x);
    switch (kind) {
    case ENG_RINGS: return (r + p->unit * (0.045f + 0.05f * p->a) * wave_sin((float)(5 + p->k % 8) * t + p->turn)) / p->period;
    case ENG_RAYS: return whole(MIN((float)(28 + p->k % 5 * 4), p->unit * 1.6f)) * (t / TAU + (p->a - 0.5f) * 0.55f * r / p->unit * (layer ? -1 : 1));
    case ENG_MOIRE: {
        float off = p->unit * (0.35f + 0.5f * p->a) * (layer ? 1 : -1);
        return len(x - off * p->ca, y - off * p->sa) / (p->period * 1.25f);
    }
    case ENG_WAVES: {
        float u = x * p->ca + y * p->sa, v = y * p->ca - x * p->sa;
        float len = p->unit * (0.7f + 0.6f * p->b);
        return (v + p->unit * 0.11f * wave_sin(TAU * u / len + (layer ? PI : 0) + p->turn)) / (p->period * 1.35f);
    }
    case ENG_BARLEY: {
        float per = p->period * (p->unit < 24 ? 1.5f : 1), row = r / (per * 1.9f), arch = fabsf(wave_sin((float)(p->unit < 24 ? 8 + p->k % 3 * 2 : 12 + p->k % 4 * 4) * t / 2 + (((int)down(row)) & 1 ? PI / 2 : 0)));
        return (r - per * 0.95f * arch) / (per * 0.95f);
    }
    case ENG_LATTICE: {
        float u = x * p->ca + y * p->sa, v = y * p->ca - x * p->sa;
        return (layer ? u - v : u + v) / (p->period * 1.75f);
    }
    default: return 0;
    }
}
INSIDE float ruled_layer(const Plate *p, Engraving kind, int l, float share, float x, float y, float q, float tone) {
    float f = field(p, kind, x, y, l), gx = field(p, kind, x + 0.25f, y, l) - f, gy = field(p, kind, x, y + 0.25f, l) - f, w = tone * share;
    bool wraps = fabsf(gx) > 0.5f || fabsf(gy) > 0.5f; // where the angle does
    gx = wraps ? 0.25f / p->period : gx;
    gy = wraps ? 0 : gy;
    if (kind == ENG_LATTICE) w *= 0.65f + 0.6f * wave_sin((float)(4 + p->k % 5) * angle(y, x) + TAU * q * p->b);
    return ruled(f, len(gx, gy) * 4, w);
}
INSIDE float ruled_at(const Plate *p, Engraving kind, bool twice, float x, float y) {
    float q = len(x, y) / p->unit, tone = ramp(0.38f, 1.0f, q), share = twice ? 0.34f : 0.5f; // the lines thin out towards the letters
    float best = MAX(0, ruled_layer(p, kind, 0, share, x, y, q, tone));
    if (twice) best = MAX(best, ruled_layer(p, kind, 1, share, x, y, q, tone));
    return tone > 0 ? best : 0;
}
// The engraving along one row: e[i] for the points (x[i], y). All three have room up to the next multiple of eight, so
// that no loop needs an end of its own; tmp has it three times over
WIDE static void engrave_row(const Plate *p, const float *restrict x, float y, int n, float *restrict e, float *restrict tmp) {
    n = (n + 7) & ~7;
#define ROW(kind, twice) for (int i = 0; i < n; i++) e[i] = ruled_at(p, kind, twice, x[i], y); break
    switch (p->kind) {
    case ENG_RINGS: ROW(ENG_RINGS, false);
    case ENG_RAYS: if (p->c > 0.5f) { ROW(ENG_RAYS, true); } ROW(ENG_RAYS, false);
    case ENG_MOIRE: ROW(ENG_MOIRE, true);
    case ENG_WAVES: ROW(ENG_WAVES, true);
    case ENG_BARLEY: ROW(ENG_BARLEY, false);
    case ENG_LATTICE: ROW(ENG_LATTICE, true);
    case ENG_SPIRO: { // one circle, turned about the centre
        float rad = p->unit * (0.5f + 0.28f * p->b);
        for (int i = 0; i < n; i++) tmp[i] = 1e9f;
        for (int c = 0; c < p->lines; c++) {
            float ox = p->ox[c], oy = p->oy[c];
            for (int i = 0; i < n; i++) { float d = fabsf(len(x[i] - ox, y - oy) - rad); tmp[i] = MIN(tmp[i], d); }
        }
        for (int i = 0; i < n; i++) {
            float q = len(x[i], y) / p->unit, tone = ramp(0.38f, 1.0f, q);
            e[i] = tone > 0 ? cover(tmp[i], p->width * lerp(0.5f, 1.25f, tone)) * ramp(0.3f, 0.6f, q) : 0;
        }
        break;
    }
    case ENG_BAND: { // a braid of sine curves around the centre, twice
        bool fine = p->unit > 34, tiny = p->unit < 24;
        int k = tiny ? 5 + p->k % 4 : 7 + p->k % 6;
        float *restrict sn = tmp, *restrict cs = tmp + n, *restrict r = tmp + 2 * n, thick = p->width * (fine ? 0.72f : 1);
        for (int i = 0; i < n; i++) {
            float t = angle(y, x[i]);
            r[i] = len(x[i], y); sn[i] = wave_sin((float)k * t); cs[i] = wave_cos((float)k * t);
            e[i] = 0;
        }
        for (int ring = 0; ring < (tiny ? 1 : 2); ring++) {
            float mid = p->unit * (tiny ? 0.92f : ring ? 1.12f : 0.74f), amp = p->unit * (tiny ? 0.24f : ring ? 0.18f : 0.16f);
            for (int c = 0; c < p->lines; c++) {
                float ox = p->ox[c], oy = p->oy[c];
                for (int i = 0; i < n; i++) {
                    float slope = amp * (float)k * (cs[i] * ox - sn[i] * oy) / MAX(r[i], 1), at = mid + amp * (sn[i] * ox + cs[i] * oy);
                    float v = cover((r[i] - at) / sqrtf(1 + slope * slope), thick);
                    e[i] = MAX(e[i], v);
                }
            }
        }
        for (int i = 0; i < n; i++) {
            float q = r[i] / p->unit;
            e[i] = ramp(0.38f, 1.0f, q) > 0 ? e[i] * ramp(0.3f, 0.6f, q) : 0;
        }
        break;
    }
    default: for (int i = 0; i < n; i++) e[i] = 0;
    }
#undef ROW
}

// ── Letters ─────────────────────────────────────────────────────
typedef struct { int w, h; float *a; } Plane;
static Plane plane(int w, int h) { return (Plane){w, h, xcalloc((size_t)w * (size_t)h, sizeof(float))}; }
// Sets s so that the middle of its ink is at cx, cy, no wider than fit; cap: centre as if it were capitals
static void set_type(Plane *p, TextStyle st, const char *s, float cx, float cy, float fit, bool cap) {
    float wide = text_width(st, s, -1);
    if (wide > fit) st.size *= fit / wide;
    Run r = *text_run(st, s, -1);
    float x0 = 1e9f, x1 = -1e9f, y0 = 1e9f, y1 = -1e9f;
    for (int pass = 0; pass < 2; pass++) {
        float ox = pass ? cx - (x0 + x1) / 2 : 0, oy = pass ? cy - (y0 + y1) / 2 : 0;
        if (pass && cap) oy = cy + st.size * 0.364f;
        if (pass && x1 < x0) return;
        for (int i = 0; i < r.n; i++) {
            float px = r.g[i].x + ox, fx = floorf(px);
            const GlyphImage *g = glyph_image(r.g[i].face, r.g[i].glyph, st.size, px - fx, st.weight, st.italic);
            int gx = (int)fx + g->x, gy = (int)floorf(oy + r.g[i].y + 0.5f) + g->y;
            for (int y = 0; y < g->h; y++)
                for (int x = 0; x < g->w; x++) {
                    float a = g->mask ? (float)g->mask[y * g->w + x] / 255 : g->color ? (float)(g->color[y * g->w + x] >> 24) / 255 : 0;
                    if (a <= 0) continue;
                    if (!pass) {
                        x0 = MIN(x0, (float)(gx + x)); x1 = MAX(x1, (float)(gx + x + 1));
                        y0 = MIN(y0, (float)(gy + y)); y1 = MAX(y1, (float)(gy + y + 1));
                        continue;
                    }
                    int tx = gx + x, ty = gy + y;
                    if (tx >= 0 && ty >= 0 && tx < p->w && ty < p->h) p->a[ty * p->w + tx] = MIN(1, p->a[ty * p->w + tx] + a);
                }
        }
    }
}

// How near the ink of p is, 1 on it and 0 at the given distance: distances handed from pixel to pixel, there and back
static void spread(const Plane *p, Plane *out, float reach) {
    int w = p->w, n = p->w * p->h;
    float *d = out->a;
    for (int i = 0; i < n; i++) d[i] = p->a[i] > 0 ? 1 - p->a[i] : 1e6f;
    for (int back = 0; back < 2; back++) {
        int s = back ? 1 : -1;
        for (int row = 0; row < p->h; row++) {
            float *at = d + (back ? p->h - 1 - row : row) * w, *near = row ? at + s * w : NULL;
            for (int k = 0; k < w; k++) {
                int x = back ? w - 1 - k : k;
                if (k) at[x] = MIN(at[x], at[x + s] + 1);
                if (!near) continue;
                at[x] = MIN(at[x], near[x] + 1);
                if (k) at[x] = MIN(at[x], near[x + s] + 1.414f);
                if (k < w - 1) at[x] = MIN(at[x], near[x - s] + 1.414f);
            }
        }
    }
    for (int i = 0; i < n; i++) d[i] = clamp01(1.4f - 1.4f * d[i] / reach);
}

// ── Paper: a rectangle with half circles punched out of its edges ─
typedef struct { float w, h, hole, px, py, x0, y0; int nx, ny; } Paper;
static Paper paper_for(int w, int h) {
    // Teeth and holes in one rhythm on both sides, and corners as wide as every other tooth
    const float tooth = 0.44f;
    Paper p = {.w = (float)w, .h = (float)h};
    float want = MAX(0.88f * sqrtf((float)MIN(w, h)), 3.8f);
    p.nx = MAX(3, (int)roundf(p.w / want - tooth));
    p.ny = MAX(3, (int)roundf(p.h / want - tooth));
    p.px = p.w / ((float)p.nx + tooth);
    p.py = p.h / ((float)p.ny + tooth);
    p.hole = MIN(p.px, p.py) * (1 - tooth) / 2;
    p.x0 = p.px * (1 + tooth) / 2; // the first hole
    p.y0 = p.py * (1 + tooth) / 2;
    return p;
}
INSIDE float paper_dist(const Paper *p, float x, float y) { // under 0 inside
    float ex = fabsf(x - p->w / 2) - p->w / 2, ey = fabsf(y - p->h / 2) - p->h / 2;
    float far = MAX(ex, ey), d = far > 0 ? len(MAX(ex, 0), MAX(ey, 0)) : far;
    float hx = p->x0 + CLAMP(whole((x - p->x0) / p->px), 0, (float)(p->nx - 1)) * p->px;
    float hy = p->y0 + CLAMP(whole((y - p->y0) / p->py), 0, (float)(p->ny - 1)) * p->py;
    float ox = len(x - hx, y < p->h / 2 ? y : y - p->h), oy = len(x < p->w / 2 ? x : x - p->w, y - hy);
    return far < -p->hole - 2 ? far : MAX(d, p->hole - MIN(ox, oy)); // no hole reaches that far in
}

// ── The clean stamp ─────────────────────────────────────────────
typedef struct { u64 key; u32 used; StampPic pic; } Kept;
static Vec(Kept *) kept;
static size_t kept_bytes;
static u32 frame_no;

static Kept *find(u64 key) {
    for (int i = kept.n - 1; i >= 0; i--) if (kept.v[i]->key == key) { kept.v[i]->used = frame_no; return kept.v[i]; }
    return NULL;
}
static Kept *keep(u64 key, IRect r) {
    Kept *k = xcalloc(1, sizeof *k);
    *k = (Kept){key, frame_no, {r.x, r.y, r.w, r.h, xcalloc((size_t)r.w * (size_t)r.h, 4)}};
    kept_bytes += (size_t)r.w * (size_t)r.h * 4;
    vec_push(&kept, k);
    return k;
}

// The window that the engraving is seen through; over 0 inside
INSIDE float window_dist(int frame, float x, float y, float w, float h) {
    float dx = fabsf(x) - w, dy = fabsf(y) - h, small = MIN(w, h);
    switch (frame) {
    case 1: { // round corners
        float r = small * 0.34f, qx = dx + r, qy = dy + r;
        return r - MIN(MAX(qx, qy), 0) - len(MAX(qx, 0), MAX(qy, 0));
    }
    case 2: return MIN(-MAX(dx, dy), len(dx, dy) - small * 0.24f); // corners bitten off
    case 3: { // an oval
        float k = len(x / w, y / h), g = len(x / (w * w), y / (h * h)) / MAX(k, 1e-3f);
        return (1 - k) / MAX(g, 1e-3f);
    }
    default: return -MAX(dx, dy);
    }
}
static Rgb paper_colour(bool dark) { return rgb(dark ? 0xFFF1ECE1 : 0xFFFCF9F2); }

// Where the print stands: its middle, half its size, and what the engraving and the letters turn about
typedef struct { float cx, cy, w, h; } Field;
static Field field_for(const StampSpec *s) {
    float w = (float)s->w, h = (float)s->h, margin = roundf(paper_for(s->w, s->h).hole + MAX(1, MIN(w, h) * 0.035f));
    return (Field){w / 2, roundf(h * (s->big ? 0.445f : 0.47f)), w / 2 - margin, h / 2 - margin};
}

// What a stamp needs before its rows can be painted, by several threads at once
typedef struct {
    StampSpec s;
    const StampPic *pic;
    Plane type, halo;
    Image *photo;
} Clean;
static Vec(Clean) cleans;

static const StampPic *clean_want(const StampSpec *s) {
    struct { u64 seed, photo; char letters[16]; int w, h, dark, big; } k = {s->seed, s->photo ? s->photo->id : 0, {0}, s->w, s->h, s->dark, s->big};
    memcpy(k.letters, s->letters, sizeof k.letters);
    u64 key = hash_bytes(&k, sizeof k, 31);
    Kept *have = find(key);
    if (have) return &have->pic;
    have = keep(key, stamp_reach(s->w, s->h, s->big, 0));
    Clean c = {.s = *s, .pic = &have->pic, .type = plane(s->w, s->h), .halo = plane(s->w, s->h)};
    float small = (float)MIN(s->w, s->h);
    bool one = s->letters[0] && s->letters[utf8_after(s->letters, (int)strlen(s->letters), 0)] == 0;
    if (!s->photo && s->letters[0]) { // glyphs come from a cache that only this thread may touch
        Field f = field_for(s);
        set_type(&c.type, (TextStyle){.size = small * (one ? 0.52f : 0.44f), .weight = 600, .family = FAM_DISPLAY, .track = -0.01f * small * 0.44f}, s->letters, f.cx, f.cy, f.w * 1.62f, false);
    }
    vec_push(&cleans, c);
    return &have->pic;
}
static void clean_begin(Clean *c) {
    const Image *im = c->s.photo;
    if (!im) { // ink kept clean around the letters
        spread(&c->type, &c->halo, (float)MIN(c->s.w, c->s.h) * 0.07f);
        return;
    }
    Field f = field_for(&c->s); // the middle of the picture, filling the field
    int iw = (int)(2 * f.w), ih = (int)(2 * f.h);
    if (iw <= 0 || ih <= 0) return;
    float z = MAX((float)iw / (float)im->w, (float)ih / (float)im->h);
    Image *middle = NULL;
    if ((float)im->w * z > 4.f * (float)iw || (float)im->h * z > 4.f * (float)ih) { // a ribbon: only what will be seen of it is made larger
        int w = CLAMP((int)ceilf((float)iw / z) + 2, 1, im->w), h = CLAMP((int)ceilf((float)ih / z) + 2, 1, im->h), x = (im->w - w) / 2, y = (im->h - h) / 2;
        middle = image_new(w, h);
        if (!middle) return;
        for (int k = 0; k < h; k++) memcpy(middle->px + (size_t)k * (size_t)w, im->px + (size_t)(y + k) * (size_t)im->w + x, (size_t)w * 4);
        middle->opaque = im->opaque;
        im = middle;
    }
    c->photo = image_scale(im, MAX(iw, (int)ceilf((float)im->w * z)), MAX(ih, (int)ceilf((float)im->h * z)));
    image_free(middle);
}
WIDE static void clean_rows(const Clean *job, int from, int to) {
    const StampSpec *s = &job->s;
    const StampPic *pic = job->pic;
    const Image *photo = job->photo;
    float w = (float)s->w, h = (float)s->h, small = MIN(w, h);
    Paper paper = paper_for(s->w, s->h);
    Field f = field_for(s);
    Plate plate = plate_for(s->seed, MIN(f.w, f.h), s->dark);
    Rgb pale = paper_colour(s->dark), line = blend(plate.ink, pale, 0.66f);
    float soft = MAX(small * 0.016f, 0.8f), drop = MAX(small * 0.012f, 0.4f), dim = s->dark ? 0.5f : 0.34f;
    bool framed = small >= 56;
    float key_at = MAX(2, small * 0.03f), key_w = MAX(0.5f, small * 0.0055f); // the fine line inside the field's edge
    int n = pic->w;
    size_t wide = (size_t)n + 8;
    float *room = xcalloc(wide * 14, sizeof *room); // ten rows, and four more for the engraving
    float *restrict xs = room, *restrict on = xs + wide, *restrict shade = on + wide, *restrict e = shade + wide, *restrict edge = e + wide;
    float *restrict r = edge + wide, *restrict g = r + wide, *restrict b = g + wide, *restrict in = b + wide, *restrict tmp = in + wide;
    int left = CLAMP(-pic->x, 0, n), right = CLAMP(s->w - pic->x, left, n); // the columns that lie on the stamp
    for (int j = from; j < to; j++) {
        int ty = pic->y + j;
        float y = (float)ty + 0.5f, dy = fabsf(y - h / 2) - f.h, in_y = clamp01(0.5f - dy);
        for (int i = 0; i < n; i++) {
            xs[i] = (float)(pic->x + i) + 0.5f;
            on[i] = clamp01(0.5f - paper_dist(&paper, xs[i], y));
            shade[i] = 0;
            r[i] = pale.r; g[i] = pale.g; b[i] = pale.b;
        }
        for (int i = 0; i < n; i++) if (on[i] < 1) {
            float under = MAX(paper_dist(&paper, xs[i], y - drop), 0);
            shade[i] = dim * expf(-under * under / (soft * soft)) * (1 - on[i]);
        }
        if (in_y > 0 && ty >= 0 && ty < s->h) {
            for (int i = left; i < right; i++) in[i] = clamp01(0.5f - (fabsf(xs[i] - f.cx) - f.w)) * in_y;
            if (photo) for (int i = left; i < right; i++) {
                int px = CLAMP((int)(xs[i] - f.cx + (float)photo->w / 2), 0, photo->w - 1), py = CLAMP((int)(y - h / 2 + (float)photo->h / 2), 0, photo->h - 1);
                u32 v = photo->px[py * photo->w + px];
                float a = (float)(v >> 24) / 255;
                Rgb over = rgb(v); // premultiplied: ink shows through what is clear
                r[i] = over.r + plate.ink.r * (1 - a); g[i] = over.g + plate.ink.g * (1 - a); b[i] = over.b + plate.ink.b * (1 - a);
            } else {
                const float *halo = job->halo.a + ty * s->w - left;
                for (int i = left; i < right; i++) tmp[i] = xs[i] - f.cx;
                engrave_row(&plate, tmp + left, y - f.cy, right - left, e + left, tmp + wide);
                for (int i = left; i < right; i++) e[i] = halo[i] < 1 ? e[i] * (1 - halo[i]) : 0;
                if (framed) {
#define EDGE(frame) for (int i = left; i < right; i++) edge[i] = window_dist(frame, xs[i] - f.cx, y - h / 2, f.w - key_at, f.h - key_at); break
                    switch (plate.frame) { // pixels in from the fine line
                    case 1: EDGE(1);
                    case 2: EDGE(2);
                    case 3: EDGE(3);
                    default: EDGE(0);
                    }
#undef EDGE
                    for (int i = left; i < right; i++) {
                        float v = e[i] * clamp01(edge[i] - key_w * 3), key = cover(edge[i], key_w);
                        v = MAX(v, key);
                        float dx = fabsf(xs[i] - f.cx) - f.w, around = 0.8f * cover(-MAX(dx, dy) - key_at, key_w); // and once around it
                        e[i] = plate.frame && edge[i] < 0 ? MAX(v, around) : v;
                    }
                }
                Rgb ink = blend(plate.ink, (Rgb){0, 0, 0}, 0.10f * clamp01(y / h)); // a little heavier below
                for (int i = left; i < right; i++) { r[i] = lerp(ink.r, line.r, e[i]); g[i] = lerp(ink.g, line.g, e[i]); b[i] = lerp(ink.b, line.b, e[i]); }
            }
            const float *type = job->type.a + ty * s->w - left;
            for (int i = left; i < right; i++) {
                Rgb c = blend(blend(pale, (Rgb){r[i], g[i], b[i]}, in[i]), pale, type[i]);
                bool printed = in[i] > 0 && on[i] > 0;
                r[i] = printed ? c.r : pale.r; g[i] = printed ? c.g : pale.g; b[i] = printed ? c.b : pale.b;
            }
        }
        u32 *restrict out = pic->px + j * n;
        for (int i = 0; i < n; i++) {
            float a = on[i] + shade[i], k = on[i] / MAX(a, 1e-4f);
            out[i] = pack((Rgb){r[i] * k, g[i] * k, b[i] * k}, a);
        }
    }
    free(room);
}
static void clean_end(Clean *c) {
    free(c->type.a);
    free(c->halo.a);
    image_free(c->photo);
}

// ── The postmark ────────────────────────────────────────────────
// Painted upright at twice the size, around the middle of its ring.
typedef struct {
    u64 key;
    u32 used;
    int w, h;
    float ox, oy, *ink, *clear;
    // Only until it is painted
    StampSpec s;
    Plane type, around;
    bool dated, coarse;    // coarse: no room for the inner ring
    float r, band, in;     // the ring, half the height of the bridge, the inner ring
} Postmark;
static Vec(Postmark *) marks, new_marks;

static float grain(float x, float y, u32 seed) { // smooth noise, 0..1
    float fx = down(x), fy = down(y), u = x - fx, v = y - fy, c[4];
    u = u * u * (3 - 2 * u); v = v * v * (3 - 2 * v);
    for (int i = 0; i < 4; i++) {
        u32 h = (u32)((int)fx + (i & 1)) * 0x9E3779B1u ^ (u32)((int)fy + (i >> 1)) * 0x85EBCA77u ^ seed;
        h = (h ^ h >> 15) * 0x2C1B3C6Du;
        c[i] = (float)((h ^ h >> 13) & 0xFFFF) / 65535;
    }
    return lerp(lerp(c[0], c[1], u), lerp(c[2], c[3], u), v);
}

static float plane_at(const Plane *p, float x, float y) { // between its pixels
    x -= 0.5f; y -= 0.5f;
    int i = (int)down(x), j = (int)down(y);
    if (i < 0 || j < 0 || i + 1 >= p->w || j + 1 >= p->h) return 0;
    const float *a = p->a + j * p->w + i;
    return lerp(lerp(a[0], a[1], x - (float)i), lerp(a[p->w], a[p->w + 1], x - (float)i), y - (float)j);
}

typedef struct { float cx, cy, r, turn; } Place; // of the ring on the stamp
static Place mark_place(const StampSpec *s) {
    float w = (float)s->w, h = (float)s->h;
    u64 rng = s->seed ^ 0xCA9CE1;
    float lean = between(&rng, -0.05f, 0.05f);
    // On the corner, below the letters or the chin. With a date, the stamp's edge comes to lie after the day
    // and, where it has room, before the time
    float up = w * 0.33f < 27 && s->date ? 0.20f : 0.09f;
    if (s->big) return (Place){w * 0.11f, h - w * up, w * 0.33f, -0.15f + lean};
    return (Place){w * 0.10f, h - w * 0.09f, w * 0.30f, -0.18f + lean};
}

static const Postmark *mark_want(const StampSpec *s) {
    struct { u64 seed; i64 minute; int w, h, big; int zero; } k = {s->seed, s->date / 60, s->w, s->h, s->big, 0};
    u64 key = hash_bytes(&k, sizeof k, 32);
    for (int i = 0; i < marks.n; i++) if (marks.v[i]->key == key) { marks.v[i]->used = frame_no; return marks.v[i]; }
    Postmark *m = xcalloc(1, sizeof *m);
    Place at = mark_place(s);
    float r = at.r * 2, right = (float)s->w * 2 * 1.12f - at.cx * 2; // in the mark's own, doubled pixels
    m->key = key; m->used = frame_no;
    m->s = *s;
    m->ox = r + 4; m->oy = r + 4;
    m->w = (int)ceilf(m->ox + right); m->h = (int)ceilf(2 * r + 8);
    m->ink = plane(m->w, m->h).a; m->clear = plane(m->w, m->h).a;
    struct tm tm = {0};
    time_t when = (time_t)s->date;
    bool dated = s->big && s->date && localtime_r(&when, &tm), coarse = dated && at.r < 27;
    float band = r * (coarse ? 0.50f : 0.27f), in = r * (coarse ? 0.92f : 0.74f);
    m->r = r; m->band = band; m->in = in; m->dated = dated; m->coarse = coarse;
    m->type = plane(m->w, m->h);
    if (s->big && s->place[0] && r - in > 19) {
        m->around = plane((int)(r * 2.05f), (int)(r - in));
        set_type(&m->around, (TextStyle){.size = (r - in) * 0.72f, .weight = 700, .family = FAM_UI, .track = r * 0.012f}, s->place,
                 (float)m->around.w / 2, (float)m->around.h / 2, (float)m->around.w * 0.96f, false);
    }
    if (dated) {
        char day[48], clock[32];
        snprintf(day, sizeof day, "%02d.%02d.%02d", tm.tm_mday, tm.tm_mon + 1, tm.tm_year % 100);
        snprintf(clock, sizeof clock, "%02d:%02d", tm.tm_hour, tm.tm_min);
        TextStyle st = {.size = r * (coarse ? 0.52f : 0.47f), .weight = 700, .family = FAM_UI, .tabular = true};
        set_type(&m->type, st, day, m->ox, m->oy - (coarse ? r * 0.16f : 0), r * (coarse ? 1.7f : 1.8f), true);
        st.size = r * (coarse ? 0.40f : 0.32f);
        set_type(&m->type, st, clock, m->ox, m->oy + (coarse ? r * 0.27f : band + (in - band) * 0.47f), r, true);
    }
    vec_push(&marks, m);
    vec_push(&new_marks, m);
    return m;
}
static void mark_rows(const Postmark *m, int from, int to) {
    const StampSpec *s = &m->s;
    float w = (float)s->w * 2, r = m->r, band = m->band, in = m->in;
    float line = MAX(w * (s->big ? 0.010f : 0.020f), s->big ? 0.9f : 1.15f); // half the width of a line
    float wave = w * (s->big ? 0.30f : 0.42f), amp = w * (s->big ? 0.016f : 0.022f), gap = s->big ? r * 0.30f : r * 0.46f;
    int waves = s->big ? 5 : 3;
    u32 salt = (u32)(s->seed >> 20);
    float *bends = xmalloc((size_t)m->w * 2 * sizeof(float)), *lean = bends + m->w; // of the waves, by column
    for (int i = 0; i < m->w; i++) {
        float a = TAU * ((float)i + 0.5f - m->ox - r) / wave, slope = amp * TAU / wave * wave_cos(a);
        bends[i] = amp * wave_sin(a);
        lean[i] = 1 / sqrtf(1 + slope * slope);
    }
    float reach = (float)(waves / 2) * gap + amp + line + 1;
    for (int j = from; j < to; j++)
        for (int i = 0; i < m->w; i++) {
            float x = (float)i + 0.5f - m->ox, y = (float)j + 0.5f - m->oy, q = len(x, y), v = 0, type = m->type.a[j * m->w + i];
            if (q > r + 1 && (x < 0 || fabsf(y) > reach)) continue;
            v = MAX(v, cover(q - (r - line), line * 1.15f));
            if (!s->big) v = MAX(v, cover(q - r * 0.68f, line * 0.8f));
            else if (!m->dated) { // a mute postmark: only bars
                if (q < in) v = MAX(v, cover(y - whole(y / (r * 0.24f)) * r * 0.24f, line * 1.1f));
                v = MAX(v, cover(q - in, line * 0.8f));
            } else {
                if (fabsf(y) > band && !m->coarse) v = MAX(v, cover(q - in, line * 0.8f));
                if (q < r) v = MAX(v, cover(fabsf(y) - band, line * 0.8f)); // the bridge that holds the date
                m->clear[j * m->w + i] = MAX(clamp01(r - line - q) * clamp01(band - fabsf(y)), y > 0 ? 0.55f * clamp01(in - q) : 0); // paler where there is small type
            }
            if (m->around.w && q > in && q < r && y < 0) v = MAX(v, plane_at(&m->around, angle(x, -y) * (r + in) / 2 + (float)m->around.w / 2, r - q)); // the place, along the ring
            if (x > 0 && q > r + line * 2.5f) {
                float n = CLAMP(whole((y - bends[i]) / gap), -(float)(waves / 2), (float)(waves / 2));
                v = MAX(v, cover((y - bends[i] - n * gap) * lean[i], line));
            }
            v = MAX(v, type);
            if (v <= 0) continue;
            // Ink never takes evenly: patches a little thinner, and here and there a speck missing
            float patch = grain(x / (w * 0.09f), y / (w * 0.09f), salt), speck = grain(x / 2.4f, y / 2.4f, salt + 9);
            v *= 1 - 0.32f * ramp(0.45f, 0.95f, patch) - (type > 0 ? 0.1f : 0.35f) * ramp(0.72f, 0.98f, speck);
            m->ink[j * m->w + i] = v;
        }
    free(bends);
}
INSIDE float sample(const Postmark *m, const float *a, float x, float y) { // the mean of about one final pixel
    x += m->ox - 1; y += m->oy - 1;
    if (x < 0 || y < 0 || x >= (float)(m->w - 2) || y >= (float)(m->h - 2)) return 0;
    int i = (int)x, j = (int)y;
    float u = x - (float)i, v = y - (float)j, ku[3] = {1 - u, 1, u}, sum = 0;
    const float *p = a + j * m->w + i;
    for (int c = 0; c < 3; c++) sum += ku[c] * (p[c] * (1 - v) + p[c + m->w] + p[c + 2 * m->w] * v);
    return sum / 4;
}

IRect stamp_reach(int w, int h, bool big, float cancel) {
    int e = MAX(2, (int)ceilf((float)MIN(w, h) * 0.08f)); // for its shadow
    if (cancel <= 0 || !big) return (IRect){-e, -e, w + 2 * e, h + 2 * e};
    int near = (int)ceilf((float)w * (cancel < 1 ? 0.42f : 0.25f)), far = (int)ceilf((float)w * (cancel < 1 ? 0.45f : 0.125f)); // the ring; the waves
    return (IRect){-near, -e, w + near + far, h + e + near};
}

// ── A stamp with its postmark ───────────────────────────────────
typedef struct { StampSpec s; const StampPic *pic, *base; const Postmark *mark; } Used;
static Vec(Used) useds;

const StampPic *stamp_want(const StampSpec *s) {
    if (s->cancel <= 0) return clean_want(s);
    struct { u64 seed, photo; char letters[16]; i64 minute; int w, h, dark, big; float cancel; int zero; } k =
        {s->seed, s->photo ? s->photo->id : 0, {0}, s->date / 60, s->w, s->h, s->dark, s->big, s->cancel, 0};
    memcpy(k.letters, s->letters, sizeof k.letters);
    u64 key = hash_bytes(&k, sizeof k, 33);
    Kept *have = find(key);
    if (have) return &have->pic;
    Used u = {.s = *s, .base = clean_want(s), .mark = mark_want(s)};
    have = keep(key, stamp_reach(s->w, s->h, s->big, s->cancel));
    u.pic = &have->pic;
    vec_push(&useds, u);
    return u.pic;
}
WIDE static void used_rows(const Used *job, int from, int to) {
    const StampSpec *s = &job->s;
    const StampPic *pic = job->pic, *base = job->base;
    const Postmark *m = job->mark;
    Place at = mark_place(s);
    // It comes down: larger and lighter at first, then square on the paper
    float t = s->cancel, zoom = 2 / (1 + 0.45f * (1 - t) * (1 - t)), strength = ramp(0, 0.75f, t), turn = at.turn - 0.12f * (1 - t);
    float ca = cosf(turn), sa = sinf(turn), fade = 0.20f * t;
    Rgb pale = paper_colour(s->dark), black = rgb(0xFF10161E), beside = rgb(s->dark ? 0xFFC4CED9 : 0xFF17202C);
    Paper paper = paper_for(s->w, s->h);
    int n = pic->w;
    float *restrict on = xmalloc((size_t)n * 5 * sizeof *on), *restrict ink = on + n, *restrict clear = ink + n, *restrict bar = clear + n;
    u32 *restrict under = (u32 *)(bar + n);
    // In the dark the ink is pale beside the stamp and black on it. The date must not change halfway: its band is paper all the way
    const float barred = s->dark && s->big && m->dated ? strength : 0;
    for (int j = from; j < to; j++) {
        float y = (float)(pic->y + j) + 0.5f, dy = y - at.cy;
        for (int i = 0; i < n; i++) on[i] = clamp01(0.5f - paper_dist(&paper, (float)(pic->x + i) + 0.5f, y));
        int by = pic->y + j - base->y;
        for (int i = 0; i < n; i++) {
            int bx = pic->x + i - base->x;
            under[i] = bx >= 0 && by >= 0 && bx < base->w && by < base->h ? base->px[by * base->w + bx] : 0;
            float dx = (float)(pic->x + i) + 0.5f - at.cx, u = (dx * ca + dy * sa) * zoom, v = (dy * ca - dx * sa) * zoom;
            ink[i] = sample(m, m->ink, u, v) * strength;
            bar[i] = barred * clamp01((m->r - len(u, v)) / 2) * clamp01((m->band - fabsf(v)) / 2 + 0.5f);
            clear[i] = s->big && on[i] > 0 && u * u + v * v < m->r * m->r ? sample(m, m->clear, u, v) * strength * on[i] * 0.80f : 0;
        }
        u32 *restrict out = pic->px + j * n;
        float solid = s->big ? 0.78f : 0;
        for (int i = 0; i < n; i++) {
            Rgb c = rgb(under[i]); // premultiplied from here on
            float a = (float)(under[i] >> 24) / 255, f = MAX(MAX(fade, clear[i]) * on[i], bar[i]), p = MAX(on[i], bar[i]);
            a = a + (1 - a) * bar[i];
            c = blend(c, (Rgb){pale.r * a, pale.g * a, pale.b * a}, f); // used stamps are paler
            float d = ink[i] * lerp(solid, 0.86f, p);
            c = blend(c, blend(beside, black, p), d);
            a = a + (1 - a) * d;
            out[i] = (u32)(int)(a * 255 + 0.5f) << 24 | (u32)(int)(c.r * 255 + 0.5f) << 16 | (u32)(int)(c.g * 255 + 0.5f) << 8 | (u32)(int)(c.b * 255 + 0.5f);
        }
    }
    free(on);
}

// ── Painting what was wanted, a few rows at a time ──────────────
typedef struct { u8 kind; int index, from, to; } Rows; // kind 0: clean, 1: postmark, 2: both together
static Vec(Rows) rows;
static void add_rows(int kind, int index, int w, int h) {
    int step = MAX(8, 6000 / MAX(w, 1));
    for (int y = 0; y < h; y += step) vec_push(&rows, ((Rows){(u8)kind, index, y, MIN(y + step, h)}));
}
static void begin_job(void *ctx UNUSED, int i) { clean_begin(&cleans.v[i]); }
static void rows_job(void *ctx, int i) {
    const Rows *r = (const Rows *)ctx + i;
    if (r->kind == 0) clean_rows(&cleans.v[r->index], r->from, r->to);
    else if (r->kind == 1) mark_rows(new_marks.v[r->index], r->from, r->to);
    else used_rows(&useds.v[r->index], r->from, r->to);
}
void stamps_paint(void) {
    if (!cleans.n && !new_marks.n && !useds.n) return;
    pool_run(begin_job, NULL, cleans.n, cleans.n > 1);
    rows.n = 0;
    for (int i = 0; i < new_marks.n; i++) add_rows(1, i, new_marks.v[i]->w, new_marks.v[i]->h);
    for (int i = 0; i < cleans.n; i++) add_rows(0, i, cleans.v[i].pic->w, cleans.v[i].pic->h);
    pool_run(rows_job, rows.v, rows.n, rows.n > 2);
    rows.n = 0;
    for (int i = 0; i < useds.n; i++) add_rows(2, i, useds.v[i].pic->w, useds.v[i].pic->h);
    pool_run(rows_job, rows.v, rows.n, rows.n > 2);
    for (int i = 0; i < cleans.n; i++) clean_end(&cleans.v[i]);
    for (int i = 0; i < new_marks.n; i++) {
        free(new_marks.v[i]->type.a); free(new_marks.v[i]->around.a);
        new_marks.v[i]->type = new_marks.v[i]->around = (Plane){0};
    }
    cleans.n = new_marks.n = useds.n = 0;
}

static void drop_old(bool all) {
    int n = 0;
    u32 limit = kept_bytes > 12u << 20 ? 30 : 600;
    for (int i = 0; i < kept.n; i++) {
        Kept *k = kept.v[i];
        if (!all && frame_no - k->used <= limit) { kept.v[n++] = k; continue; }
        kept_bytes -= (size_t)k->pic.w * (size_t)k->pic.h * 4;
        free(k->pic.px);
        free(k);
    }
    kept.n = n;
    n = 0;
    for (int i = 0; i < marks.n; i++) {
        Postmark *m = marks.v[i];
        if (!all && frame_no - m->used <= 30) { marks.v[n++] = m; continue; }
        free(m->ink); free(m->clear);
        free(m);
    }
    marks.n = n;
    if (!all) return;
    vec_free(&kept); vec_free(&marks); vec_free(&new_marks); vec_free(&cleans); vec_free(&useds); vec_free(&rows);
}
void stamp_gc(void) { if (++frame_no % 32 == 0) drop_old(false); }
void stamp_free_all(void) { drop_old(true); }
