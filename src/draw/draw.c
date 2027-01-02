#include "draw/cmd.h"
#include <math.h>

// ── Rectangles and colours ──────────────────────────────────────
Rect rect_and(Rect a, Rect b) {
    float x0 = MAX(a.x, b.x), y0 = MAX(a.y, b.y), x1 = MIN(a.x + a.w, b.x + b.w), y1 = MIN(a.y + a.h, b.y + b.h);
    return (Rect){x0, y0, MAX(0, x1 - x0), MAX(0, y1 - y0)};
}
Rect cut_left(Rect *r, float w) {
    w = CLAMP(w, 0, MAX(r->w, 0));
    Rect c = {r->x, r->y, w, r->h};
    r->x += w; r->w -= w;
    return c;
}
Rect cut_right(Rect *r, float w) {
    w = CLAMP(w, 0, MAX(r->w, 0));
    r->w -= w;
    return (Rect){r->x + r->w, r->y, w, r->h};
}
Rect cut_top(Rect *r, float h) {
    h = CLAMP(h, 0, MAX(r->h, 0));
    Rect c = {r->x, r->y, r->w, h};
    r->y += h; r->h -= h;
    return c;
}
Rect cut_bottom(Rect *r, float h) {
    h = CLAMP(h, 0, MAX(r->h, 0));
    r->h -= h;
    return (Rect){r->x, r->y + r->h, r->w, h};
}
Color with_alpha(Color c, float a) {
    float v = (float)(c >> 24) * a + 0.5f;
    return (c & 0xFFFFFF) | (u32)CLAMP(v, 0, 255) << 24;
}
Color mix(Color a, Color b, float t) {
    t = CLAMP(t, 0, 1);
    Color c = 0;
    for (int s = 0; s < 32; s += 8) {
        float x = (float)(a >> s & 255), y = (float)(b >> s & 255);
        c |= (u32)(x + (y - x) * t + 0.5f) << s;
    }
    return c;
}

// ── Numbers within reason ───────────────────────────────────────
// A letter may ask for anything (docs/sandbox.md). What is recorded is always a number the painter can count on: places
// at most FAR pixels away, zoom and letters of a size that fits a screen. Nothing that can be seen is changed by it
#define FAR 1e6f
enum { ZOOM_MOST = 64, TEXT_MOST = 2048 };
static inline float tame(float v, float lo, float hi) { return v >= lo ? v <= hi ? v : hi : v < lo ? lo : CLAMP(0, lo, hi); } // also of what is no number
static inline int to_int(float v) { return (int)tame(v, -FAR, FAR); }

// ── The list ────────────────────────────────────────────────────
DrawList *dl_new(void) {
    DrawList *d = xcalloc(1, sizeof *d);
    dl_begin(d, 0, 0, 1);
    return d;
}
static void drop_own(DrawList *d) {
    for (int i = 0; i < d->own.n; i++) image_free(d->own.v[i]);
    d->own.n = 0;
}
void dl_free(DrawList *d) {
    if (!d) return;
    vec_free(&d->cmds); vec_free(&d->glyphs); vec_free(&d->clips); vec_free(&d->stamps);
    drop_own(d);
    vec_free(&d->own);
    vec_free(&d->clip_stack); vec_free(&d->alpha_stack); vec_free(&d->xf_stack);
    free(d->shown); free(d->cells);
    free(d);
}
void dl_begin(DrawList *d, float w, float h, float scale) {
    drop_own(d);
    d->w = w = tame(w, 0, FAR); d->h = h = tame(h, 0, FAR);
    d->scale = scale > 0 ? tame(scale, 1.f / ZOOM_MOST, ZOOM_MOST) : 1;
    d->cmds.n = d->glyphs.n = d->clips.n = d->stamps.n = d->clip_stack.n = d->alpha_stack.n = d->xf_stack.n = 0;
    d->xf = (Xform){d->scale, 0, 0, true};
    d->alpha = 1;
    d->clip = 0;
    // The window itself; a little more than its size, since that rounds in the renderer's favour
    vec_push(&d->clips, ((Clip){.box = {0, 0, to_int(ceilf(w * d->scale)) + 1, to_int(ceilf(h * d->scale)) + 1}, .parent = -1, .hash = 1}));
}
float dl_scale(DrawList *d) { return d->scale; }

// ── Placing things on the pixel grid ────────────────────────────
static inline float rnd(float v) { return floorf(v + 0.5f); }
static inline float dx(const DrawList *d, float x) { return tame(x * d->xf.z + d->xf.tx, -FAR, FAR); }
static inline float dy(const DrawList *d, float y) { return tame(y * d->xf.z + d->xf.ty, -FAR, FAR); }
static inline float dlen(const DrawList *d, float v) { return tame(v * d->xf.z, 0, 2 * FAR); }

// Thin things keep their thickness wherever they fall; hairlines are never thinner than a pixel
static void span(const DrawList *d, float a, float len, float t, float *lo, float *hi) {
    float p = tame(a * d->xf.z + t, -FAR, FAR), l = dlen(d, len);
    if (!d->xf.crisp) { *lo = p; *hi = p + l; return; }
    *lo = rnd(p);
    if (len <= 0) *hi = *lo;
    else if (len <= 1.01f) *hi = *lo + MAX(1, floorf(l + 0.05f));
    else if (len <= 4) *hi = *lo + MAX(1, rnd(l));
    else *hi = rnd(p + l);
}
static RRect rr_of(const DrawList *d, Rect r, const float radius[4]) {
    RRect q;
    span(d, r.x, r.w, d->xf.tx, &q.x0, &q.x1);
    span(d, r.y, r.h, d->xf.ty, &q.y0, &q.y1);
    float most = MAX(0, MIN(q.x1 - q.x0, q.y1 - q.y0) / 2);
    for (int i = 0; i < 4; i++) q.r[i] = tame(radius[i] * d->xf.z, 0, most);
    return q;
}
static IRect ir_out(float x0, float y0, float x1, float y1) {
    int x = to_int(floorf(x0)), y = to_int(floorf(y0));
    return (IRect){x, y, to_int(ceilf(x1)) - x, to_int(ceilf(y1)) - y};
}
// The whole pixels of a rounded rectangle that no corner touches (the taller of the two such boxes)
static IRect rr_solid(const RRect *q) {
    float l = MAX(q->r[0], q->r[3]), r = MAX(q->r[1], q->r[2]), t = MAX(q->r[0], q->r[1]), b = MAX(q->r[2], q->r[3]);
    float w = q->x1 - q->x0, h = q->y1 - q->y0;
    bool tall = (w - l - r) * h >= w * (h - t - b);
    float x0 = ceilf(q->x0 + (tall ? l : 0)), x1 = floorf(q->x1 - (tall ? r : 0));
    float y0 = ceilf(q->y0 + (tall ? 0 : t)), y1 = floorf(q->y1 - (tall ? 0 : b));
    if (x1 <= x0 || y1 <= y0) return (IRect){0};
    return (IRect){to_int(x0), to_int(y0), to_int(x1) - to_int(x0), to_int(y1) - to_int(y0)};
}
// Where the clip lets everything through; good enough to know what hides what
static IRect clip_solid(const DrawList *d, int clip) {
    IRect r = d->clips.v[clip].box;
    for (; clip >= 0 && r.w; clip = d->clips.v[clip].parent)
        if (d->clips.v[clip].round) r = ir_and(r, rr_solid(&d->clips.v[clip].rr));
    return r;
}

static Color fade(const DrawList *d, Color c) { return d->alpha >= 1 ? c : with_alpha(c, d->alpha); }
static Cmd *add(DrawList *d, Op op, Color c, IRect box) {
    const Clip *k = &d->clips.v[d->clip];
    box = ir_and(box, k->box);
    if (!box.w || !(c >> 24)) return NULL;
    vec_push(&d->cmds, ((Cmd){.op = (u8)op, .clip = d->clip, .box = box, .c = c}));
    return &d->cmds.v[d->cmds.n - 1];
}
static void seal(DrawList *d, Cmd *q, const void *p, size_t n) {
    struct { u32 op, c, c2, zero; RRect rr; IRect box; u64 clip; } k = {q->op, q->c, q->c2, 0, q->rr, q->box, d->clips.v[q->clip].hash};
    q->hash = hash_bytes(p, n, hash_bytes(&k, sizeof k, 11));
}

// ── Shapes ──────────────────────────────────────────────────────
void dl_rect4(DrawList *d, Rect r, Color c, const float radius[4]) {
    if (!(r.w > 0 && r.h > 0)) return;
    RRect q = rr_of(d, r, radius);
    Cmd *m = add(d, OP_RECT, fade(d, c), ir_out(q.x0, q.y0, q.x1, q.y1));
    if (!m) return;
    m->rr = q;
    if (m->c >> 24 == 255) m->solid = ir_and(ir_and(rr_solid(&q), m->box), clip_solid(d, d->clip));
    seal(d, m, NULL, 0);
}
void dl_rect(DrawList *d, Rect r, Color c, float radius) { dl_rect4(d, r, c, (float[4]){radius, radius, radius, radius}); }
void dl_border(DrawList *d, Rect r, Color c, float radius, float width) {
    if (!(r.w > 0 && r.h > 0 && width > 0)) return;
    RRect q = rr_of(d, r, (float[4]){radius, radius, radius, radius});
    Cmd *m = add(d, OP_BORDER, fade(d, c), ir_out(q.x0, q.y0, q.x1, q.y1));
    if (!m) return;
    m->rr = q;
    m->width = dlen(d, width);
    if (d->xf.crisp) m->width = MAX(1, width <= 1.01f ? floorf(m->width + 0.05f) : rnd(m->width));
    RRect in = q;
    in.x0 += m->width; in.y0 += m->width; in.x1 -= m->width; in.y1 -= m->width;
    for (int i = 0; i < 4; i++) in.r[i] = MAX(0, in.r[i] - m->width);
    if (in.x1 > in.x0 && in.y1 > in.y0) m->hole = rr_solid(&in);
    seal(d, m, &m->width, sizeof m->width);
}
void dl_gradient(DrawList *d, Rect r, Color top, Color bottom, float radius) {
    if (!(r.w > 0 && r.h > 0)) return;
    top = fade(d, top); bottom = fade(d, bottom);
    RRect q = rr_of(d, r, (float[4]){radius, radius, radius, radius});
    Cmd *m = add(d, OP_GRADIENT, top | 1u << 24, ir_out(q.x0, q.y0, q.x1, q.y1)); // the top may be clear
    if (!m) return;
    m->c = top;
    m->c2 = bottom;
    m->rr = q;
    if (top >> 24 == 255 && bottom >> 24 == 255) m->solid = ir_and(ir_and(rr_solid(&q), m->box), clip_solid(d, d->clip));
    seal(d, m, NULL, 0);
}
void dl_shadow(DrawList *d, Rect r, float radius, float blur, float down, Color c) {
    if (!(r.w > 0 && r.h > 0 && blur >= 0)) return;
    RRect q = rr_of(d, r, (float[4]){radius, radius, radius, radius});
    float b = tame(blur * d->xf.z, 0, 400), fall = tame(down * d->xf.z, -FAR, FAR);
    int sx = to_int(rnd(q.x0)), sy = to_int(rnd(q.y0 + fall)), sw = to_int(rnd(q.x1)) - sx, sh = to_int(rnd(q.y1 + fall)) - sy;
    int e = (int)ceilf(b * 1.5f) + 1;
    if (sw <= 0 || sh <= 0) return;
    Cmd *m = add(d, OP_SHADOW, fade(d, c), (IRect){sx - e, sy - e, sw + 2 * e, sh + 2 * e});
    if (!m) return;
    m->rr = q;
    m->hole = rr_solid(&q);
    m->shadow.blur = b;
    m->shadow.sx = sx; m->shadow.sy = sy; m->shadow.sw = sw; m->shadow.sh = sh;
    seal(d, m, &m->shadow, sizeof m->shadow);
}
void dl_line(DrawList *d, float x0, float y0, float x1, float y1, float width, Color c) {
    if (!(width > 0)) return;
    if (x0 == x1 || y0 == y1) { // upright and level lines are rectangles, so they are crisp
        Rect r = x0 == x1 ? rect(x0 - width / 2, MIN(y0, y1), width, fabsf(y1 - y0)) : rect(MIN(x0, x1), y0 - width / 2, fabsf(x1 - x0), width);
        dl_rect4(d, r, c, (float[4]){0});
        return;
    }
    float ax = dx(d, x0), ay = dy(d, y0), bx = dx(d, x1), by = dy(d, y1), hw = dlen(d, width) / 2, e = hw + 1;
    Cmd *m = add(d, OP_LINE, fade(d, c), ir_out(MIN(ax, bx) - e, MIN(ay, by) - e, MAX(ax, bx) + e, MAX(ay, by) + e));
    if (!m) return;
    m->line.x0 = ax; m->line.y0 = ay; m->line.x1 = bx; m->line.y1 = by; m->line.hw = hw;
    seal(d, m, &m->line, sizeof m->line);
}
void dl_circle(DrawList *d, float cx, float cy, float radius, Color c) {
    if (!(radius > 0)) return;
    float x = dx(d, cx), y = dy(d, cy), r = dlen(d, radius);
    Cmd *m = add(d, OP_RECT, fade(d, c), ir_out(x - r, y - r, x + r, y + r));
    if (!m) return;
    m->rr = (RRect){x - r, y - r, x + r, y + r, {r, r, r, r}};
    seal(d, m, NULL, 0);
}
void dl_arc(DrawList *d, float cx, float cy, float radius, float width, float from, float to, Color c) {
    if (!(radius > 0 && width > 0)) return;
    if (to < from) { float t = from; from = to; to = t; }
    to = tame(to - from, 0, 1); // how far around; and from where, within the first turn
    from = tame(from, -FAR, FAR);
    if (from < -1 || from > 1) from -= floorf(from);
    to += from;
    float x = dx(d, cx), y = dy(d, cy), r = dlen(d, radius), hw = dlen(d, width) / 2, e = r + hw + 1;
    Cmd *m = add(d, OP_ARC, fade(d, c), ir_out(x - e, y - e, x + e, y + e));
    if (!m) return;
    m->arc.cx = x; m->arc.cy = y; m->arc.r = r; m->arc.hw = hw; m->arc.from = from; m->arc.to = to;
    seal(d, m, &m->arc, sizeof m->arc);
}
void dl_image(DrawList *d, const Image *im, int frame, Rect r, float radius, float alpha) {
    if (!im || !im->px || im->w <= 0 || im->h <= 0 || !(r.w > 0 && r.h > 0)) return;
    alpha = tame(alpha * d->alpha, 0, 1);
    RRect q = rr_of(d, r, (float[4]){radius, radius, radius, radius});
    Cmd *m = add(d, OP_IMAGE, (u32)(alpha * 255 + 0.5f) << 24, ir_out(q.x0, q.y0, q.x1, q.y1));
    if (!m) return;
    m->rr = q;
    m->image.im = im;
    m->image.frame = im->frames > 1 ? CLAMP(frame, 0, im->frames - 1) : 0;
    m->image.alpha = alpha;
    m->image.base_w = d->xf.crisp ? q.x1 - q.x0 : tame(r.w * d->scale, 0, FAR);
    m->image.base_h = d->xf.crisp ? q.y1 - q.y0 : tame(r.h * d->scale, 0, FAR);
    if (im->opaque && m->c >> 24 == 255) m->solid = ir_and(ir_and(rr_solid(&q), m->box), clip_solid(d, d->clip));
    struct { u64 id; i64 frame; } k = {im->id, m->image.frame};
    seal(d, m, &k, sizeof k);
}

// ── State ───────────────────────────────────────────────────────
void dl_push_clip(DrawList *d, Rect r, float radius) {
    vec_push(&d->clip_stack, d->clip);
    RRect q = rr_of(d, rect(r.x, r.y, MAX(r.w, 0), MAX(r.h, 0)), (float[4]){radius, radius, radius, radius});
    int depth = d->clips.v[d->clip].depth;
    // Its parent is the next round one: of the plain ones only the box matters, so a chain is never longer than MAX_CLIPS
    Clip k = {.rr = q, .parent = d->clips.v[d->clip].round ? d->clip : d->clips.v[d->clip].parent, .round = (q.r[0] > 0 || !d->xf.crisp) && depth < MAX_CLIPS};
    k.depth = depth + k.round;
    k.box = ir_and(ir_out(q.x0, q.y0, q.x1, q.y1), d->clips.v[d->clip].box);
    // A plain clip only matters through its box, which is part of every command already
    k.hash = k.round ? hash_bytes(&q, sizeof q, d->clips.v[d->clip].hash) : d->clips.v[d->clip].hash;
    vec_push(&d->clips, k);
    d->clip = d->clips.n - 1;
}
void dl_pop_clip(DrawList *d) { if (d->clip_stack.n) d->clip = d->clip_stack.v[--d->clip_stack.n]; }
void dl_push_alpha(DrawList *d, float alpha) {
    vec_push(&d->alpha_stack, d->alpha);
    d->alpha *= tame(alpha, 0, 1);
}
void dl_pop_alpha(DrawList *d) { if (d->alpha_stack.n) d->alpha = d->alpha_stack.v[--d->alpha_stack.n]; }
void dl_push_offset(DrawList *d, float x, float y) {
    vec_push(&d->xf_stack, d->xf);
    x = tame(x * d->xf.z, -FAR, FAR); y = tame(y * d->xf.z, -FAR, FAR);
    // Whole pixels: what scrolls together keeps its distances
    d->xf.tx = tame(d->xf.tx + (d->xf.crisp ? rnd(x) : x), -FAR, FAR);
    d->xf.ty = tame(d->xf.ty + (d->xf.crisp ? rnd(y) : y), -FAR, FAR);
}
void dl_pop_offset(DrawList *d) { if (d->xf_stack.n) d->xf = d->xf_stack.v[--d->xf_stack.n]; }
void dl_push_zoom(DrawList *d, float cx, float cy, float zoom) {
    vec_push(&d->xf_stack, d->xf);
    if (zoom == 1 || !(zoom > 0)) return;
    zoom = tame(zoom, d->scale / ZOOM_MOST / d->xf.z, d->scale * ZOOM_MOST / d->xf.z);
    d->xf.tx = tame(d->xf.tx + cx * d->xf.z * (1 - zoom), -FAR, FAR);
    d->xf.ty = tame(d->xf.ty + cy * d->xf.z * (1 - zoom), -FAR, FAR);
    d->xf.z *= zoom;
    d->xf.crisp = false;
}
void dl_pop_zoom(DrawList *d) { dl_pop_offset(d); }

// ── Text ────────────────────────────────────────────────────────
static TextStyle at_scale(TextStyle st, float scale) {
    st.size = tame(st.size * scale, 0, TEXT_MOST);
    st.track = tame(st.track * scale, -TEXT_MOST, TEXT_MOST);
    return st;
}
float text_width_l(DrawList *d, TextStyle st, const char *s, int n) {
    float k = d ? d->scale : 1;
    return text_width(at_scale(st, k), s, n) / k;
}
static float put_run(DrawList *d, TextStyle st, Run r, float x, float y, Color c) {
    float zoom = d->xf.z / d->scale, px = dx(d, x), py = dy(d, y), size = tame(st.size * d->xf.z, 0, TEXT_MOST), w = r.width / d->scale;
    if (d->xf.crisp) py = rnd(py);
    else size = MAX(1, rnd(size * 4) / 4); // while zooming: not a new set of glyphs for every frame
    float up = 0, low = 0; // marks that are moved
    for (int i = 0; i < r.n; i++) up = MIN(up, r.g[i].y), low = MAX(low, r.g[i].y);
    IRect box = ir_out(px - size * 0.5f, py - size * 1.4f + up * zoom, px + r.width * zoom + size * 0.5f, py + size * 0.65f + low * zoom);
    Cmd *m = r.n ? add(d, OP_TEXT, fade(d, c), box) : NULL;
    if (!m) return w;
    m->text.first = d->glyphs.n;
    m->text.size = size;
    m->text.y = py;
    m->text.weight = st.weight;
    m->text.italic = st.italic;
    vec_room(&d->glyphs, r.n);
    float left = (float)m->box.x - size, right = (float)(m->box.x + m->box.w) + size;
    u64 h = 5;
    for (int i = 0; i < r.n; i++) {
        float gx = px + r.g[i].x * zoom;
        if (gx < left - r.g[i].advance * zoom || gx > right) continue;
        gx = floorf(gx * 4 + 0.5f) / 4;
        d->glyphs.v[d->glyphs.n++] = (TextGlyph){.face = r.g[i].face, .glyph = r.g[i].glyph, .x = gx, .y = r.g[i].y * zoom};
        struct { Face *f; float x, y; u64 g; } k = {r.g[i].face, gx, r.g[i].y * zoom, r.g[i].glyph};
        h = hash_bytes(&k, sizeof k, h);
    }
    m->text.n = d->glyphs.n - m->text.first;
    if (!m->text.n) { d->cmds.n--; return w; }
    struct { u64 h; float size, y; u32 weight, italic; } k = {h, size, py, st.weight, st.italic};
    seal(d, m, &k, sizeof k);
    return w;
}
float dl_run(DrawList *d, TextStyle st, const Run *r, float x, float y, Color c) { return put_run(d, st, *r, x, y, c); }
float dl_text(DrawList *d, TextStyle st, float x, float y, Color c, const char *s, int n) {
    if (n < 0) n = s ? (int)strlen(s) : 0;
    return n ? put_run(d, st, *text_run(at_scale(st, d->scale), s, n), x, y, c) : 0;
}

static const char ellipsis[] = "…";
// s cut to fit w device pixels, with an ellipsis, in out
static int shorten(TextStyle dev, const char *s, int n, float w, char *out, int cap) {
    int fit = text_fit(dev, s, CLAMP(n, 0, cap - 4), MAX(0, w - text_width(dev, ellipsis, 3)));
    fit = CLAMP(fit, 0, cap - 4);
    while (fit > 0 && (s[fit - 1] == ' ' || s[fit - 1] == ',')) fit--;
    memcpy(out, s, (size_t)fit);
    memcpy(out + fit, ellipsis, 4);
    return fit + 3;
}
static float label_dev(DrawList *d, TextStyle st, Rect r, int align, float baseline, Color c, const char *s, int n, bool cut) {
    TextStyle dev = at_scale(st, d->scale);
    float avail = r.w * d->scale, w = text_width(dev, s, n);
    char tmp[1024];
    if (cut || w > avail + 0.5f) {
        n = shorten(dev, s, n, avail, tmp, sizeof tmp);
        s = tmp;
        w = text_width(dev, s, n);
        if (n == 3 && w > avail) return 0;
    }
    float x = r.x + (align < 0 ? 0 : align == 0 ? (r.w - w / d->scale) / 2 : r.w - w / d->scale);
    return dl_text(d, st, x, baseline, c, s, n);
}
float dl_label(DrawList *d, TextStyle st, Rect r, int align, Color c, const char *s, int n) {
    if (n < 0) n = s ? (int)strlen(s) : 0;
    if (!n || r.w <= 0) return 0;
    char tmp[1024];
    for (int i = 0; i < n; i++) if ((u8)s[i] < 32) { // one line: breaks and tabs become spaces
        n = MIN(n, (int)sizeof tmp - 1);
        for (int k = 0; k < n; k++) tmp[k] = (u8)s[k] < 32 ? ' ' : s[k];
        s = tmp;
        break;
    }
    // Capitals look centred when their middle is; that is 0.364 em over the baseline in Inter
    return label_dev(d, st, r, align, r.y + r.h / 2 + st.size * 0.364f, c, s, n, false);
}

// The end of the line that starts at a; *next is where the one after it starts
static int line_end(const char *s, int n, int a, const float *adv, float avail, int *next) {
    float x = 0;
    int fits = -1, i = a; // fits: the last place to break at that still fits
    while (i < n) {
        int brk = text_next_break(s, n, i);
        brk = CLAMP(brk, i + 1, n);
        int ink = brk; // spaces at the end of a line may stick out
        while (ink > i && (s[ink - 1] == ' ' || s[ink - 1] == '\t')) ink--;
        float w = x;
        for (int b = i; b < ink; b++) w += adv[b];
        if (w > avail + 0.01f) break;
        for (int b = ink; b < brk; b++) w += adv[b];
        x = w;
        fits = i = brk;
    }
    if (fits < 0) { // one word wider than the line
        x = 0;
        for (i = a; i < n;) {
            int c = CLAMP(text_next_cluster(s, n, i), i + 1, n);
            float w = 0;
            for (int b = i; b < c; b++) w += adv[b];
            if (x + w > avail && i > a) break;
            x += w;
            i = c;
        }
        fits = i;
    }
    *next = fits;
    while (fits > a && (s[fits - 1] == ' ' || s[fits - 1] == '\t')) fits--;
    return fits;
}
// Line s[a..b) of a paragraph, in the order it is read by people
static void put_line(DrawList *d, TextStyle st, Rect r, float base, Color c, const char *s, int n, int a, int b, const u8 *level, int dir) {
    TextStyle dev = at_scale(st, d->scale);
    TextPiece one = {a, b, false}, many[64], *p = &one;
    int np = 1;
    if (level) p = many, np = text_visual(s, level, a, b, dir, many, COUNT(many));
    float w = 0, x = r.x;
    if (dir > 0) { // flush right
        for (int i = 0; i < np; i++) w += text_run_in(dev, s, n, p[i].from, p[i].to, p[i].rtl)->width;
        x = r.x + r.w - w / d->scale;
    }
    for (int i = 0; i < np; i++) x += put_run(d, st, *text_run_in(dev, s, n, p[i].from, p[i].to, p[i].rtl), x, base, c);
}
float dl_paragraph(DrawList *d, TextStyle st, Rect r, float line_height, int max_lines, Color c, const char *s, int n) {
    if (n < 0) n = s ? (int)strlen(s) : 0;
    // A height that was meant for the normal size of text grows with it; one that has grown already is wide enough
    if (st.grown > 1 && line_height < st.size * 1.24f) line_height = roundf(MIN(line_height * st.grown, st.size * 1.4f));
    float k = d ? d->scale : 1, avail = MAX(r.w, 1) * k;
    TextStyle dev = at_scale(st, k);
    int lines = 0;
    bool full = false;
    Vec(float) adv = {0}; // by byte
    Vec(u8) level = {0};
    for (int i = 0; i < n && !full;) {
        const char *nl = memchr(s + i, '\n', (size_t)(n - i)), *p = s + i;
        int end = nl ? (int)(nl - s) : n, len = end - i, a = 0, dir = 0;
        if (len && p[len - 1] == '\r') len--;
        adv.n = level.n = 0;
        vec_room(&adv, len + 1);
        vec_room(&level, len + 1);
        memset(adv.v, 0, (size_t)(len + 1) * sizeof *adv.v);
        bool mixed = false;
        if (len) {
            Run run = *text_run(dev, p, len);
            for (int g = 0; g < run.n; g++) adv.v[CLAMP(run.g[g].byte, 0, len)] += run.g[g].advance;
            dir = d ? text_base_dir(p, len) : 0;
            mixed = d && text_levels(p, len, dir, level.v);
        }
        do {
            int next = len, stop = len ? line_end(p, len, a, adv.v, avail, &next) : 0;
            float base = r.y + (float)lines * line_height + line_height / 2 + st.size * 0.364f;
            lines++;
            full = max_lines > 0 && lines >= max_lines;
            if (d && full && (next < len || end < n)) label_dev(d, st, r, dir ? 1 : -1, base, c, p + a, (next < len ? len : stop) - a, true);
            else if (d && stop > a) put_line(d, st, r, base, c, p, len, a, stop, mixed ? level.v : NULL, dir);
            a = next;
        } while (a < len && !full);
        i = end + 1;
    }
    vec_free(&adv);
    vec_free(&level);
    return (float)lines * line_height;
}

// ── Lists into lists ────────────────────────────────────────────
void dl_append(DrawList *to, DrawList *from) { dl_append_alpha(to, from, 1); }
void dl_append_alpha(DrawList *to, DrawList *from, float alpha) {
    alpha = tame(alpha, 0, 1);
    int clips = to->clips.n, glyphs = to->glyphs.n, stamps = to->stamps.n;
    vec_room(&to->cmds, from->cmds.n);
    vec_room(&to->glyphs, from->glyphs.n);
    vec_room(&to->clips, from->clips.n);
    vec_room(&to->stamps, from->stamps.n);
    for (int i = 0; i < from->clips.n; i++) {
        Clip k = from->clips.v[i];
        if (k.parent >= 0) k.parent += clips;
        to->clips.v[to->clips.n++] = k;
    }
    for (int i = 0; i < from->glyphs.n; i++) to->glyphs.v[to->glyphs.n++] = from->glyphs.v[i];
    for (int i = 0; i < from->stamps.n; i++) to->stamps.v[to->stamps.n++] = from->stamps.v[i];
    for (int i = 0; i < from->cmds.n; i++) {
        Cmd m = from->cmds.v[i];
        m.clip += clips;
        if (m.op == OP_TEXT) m.text.first += glyphs;
        if (m.op == OP_STAMP) m.stamp.index += stamps;
        if (alpha < 1) {
            m.c = with_alpha(m.c, alpha);
            m.c2 = with_alpha(m.c2, alpha);
            if (!(m.c >> 24) && !(m.c2 >> 24)) continue;
            m.solid = (IRect){0};
            struct { u64 hash; Color c, c2; } k = {m.hash, m.c, m.c2};
            m.hash = hash_bytes(&k, sizeof k, 12);
        }
        to->cmds.v[to->cmds.n++] = m;
    }
}

// The picture a command points at, or NULL
static const Image **picture_of(DrawList *d, Cmd *m) {
    return m->op == OP_IMAGE ? &m->image.im : m->op == OP_STAMP && d->stamps.v[m->stamp.index].photo ? &d->stamps.v[m->stamp.index].photo : NULL;
}
bool dl_own_images(DrawList *d, size_t max_pixels) {
    Vec(const Image *) seen = {0};
    size_t sum = 0;
    for (int i = 0; i < d->cmds.n; i++) {
        const Image **p = picture_of(d, &d->cmds.v[i]);
        bool known = !p;
        for (int k = 0; k < seen.n && !known; k++) known = seen.v[k] == *p;
        for (int k = 0; k < d->own.n && !known; k++) known = d->own.v[k] == *p;
        if (known) continue;
        sum += (size_t)(*p)->w * (size_t)(*p)->h * (size_t)MAX((*p)->frames, 1);
        vec_push(&seen, *p);
    }
    bool fits = sum <= max_pixels;
    for (int s = 0; fits && s < seen.n; s++) {
        const Image *im = seen.v[s];
        size_t bytes = (size_t)im->w * (size_t)im->h * (size_t)MAX(im->frames, 1) * 4;
        Image *copy = xcalloc(1, sizeof *copy);
        // The id too, so that what was scaled for it is found again. Its file, its name and who holds it stay its own: a copy with those would free them with the next frame, or never go
        *copy = (Image){.w = im->w, .h = im->h, .opaque = im->opaque, .frames = im->frames, .id = im->id, .px = xmalloc(bytes)};
        memcpy(copy->px, im->px, bytes);
        for (int i = 0; i < d->cmds.n; i++) {
            const Image **p = picture_of(d, &d->cmds.v[i]);
            if (p && *p == im) *p = copy;
        }
        vec_push(&d->own, copy);
    }
    vec_free(&seen);
    return fits;
}

// ── Icons and stamps ────────────────────────────────────────────
void dl_icon(DrawList *d, Icon ic, float x, float y, float size, Color c) {
    if (ic <= IC_NONE || ic >= IC_COUNT || !(size > 0)) return;
    float px = dx(d, x), py = dy(d, y), s = tame(size * d->xf.z, 0, 512);
    if (d->xf.crisp) px = rnd(px), py = rnd(py), s = rnd(s);
    else px = floorf(px * 4) / 4, py = floorf(py * 4) / 4, s = rnd(s * 4) / 4;
    Cmd *m = add(d, OP_ICON, fade(d, c), ir_out(px - 1, py - 1, px + s + 1, py + s + 1));
    if (!m) return;
    m->icon.x = px; m->icon.y = py; m->icon.size = s; m->icon.ic = ic;
    seal(d, m, &m->icon, sizeof m->icon);
}
void dl_stamp(DrawList *d, Rect r, const char *seed, const char *letters, float cancel, i64 date, const Image *photo, bool dark) {
    if (!(r.w > 1 && r.h > 1)) return;
    StampSpec s;
    memset(&s, 0, sizeof s); // hashed as bytes
    s.seed = hash_str(seed);
    if (letters) {
        const char *p = letters, *end = letters + strlen(letters);
        while (p < end) { const char *q = p; utf8_next(&q, end); if (q - letters > 12) break; p = q; }
        memcpy(s.letters, letters, (size_t)(p - letters));
    }
    const char *place = seed ? strrchr(seed, '@') : NULL;
    if (place && strlen(place) - 1 < sizeof s.place) strcpy(s.place, place + 1);
    s.zoom = d->xf.z / d->scale;
    s.x = dx(d, r.x);
    s.y = dy(d, r.y);
    s.w = (int)tame(rnd(r.w * d->scale), 0, 1024);
    s.h = (int)tame(rnd(r.h * d->scale), 0, 1024);
    if (d->xf.crisp) s.x = rnd(s.x), s.y = rnd(s.y), s.zoom = 1;
    s.cancel = rnd(tame(cancel, 0, 1) * 64) / 64;
    s.big = r.w >= 44;
    s.date = s.big && s.cancel > 0 ? date : 0;
    s.photo = photo;
    s.dark = dark;
    IRect a = stamp_reach(s.w, s.h, s.big, s.cancel);
    float x0 = s.x + (float)a.x * s.zoom, y0 = s.y + (float)a.y * s.zoom;
    Cmd *m = add(d, OP_STAMP, (u32)(d->alpha * 255 + 0.5f) << 24, ir_out(x0, y0, x0 + (float)a.w * s.zoom, y0 + (float)a.h * s.zoom));
    if (!m) return;
    m->stamp.index = d->stamps.n;
    vec_push(&d->stamps, s);
    s.photo = NULL;
    if (photo) s.seed ^= photo->id * 0x9E3779B97F4A7C15u;
    seal(d, m, &s, sizeof s);
}
