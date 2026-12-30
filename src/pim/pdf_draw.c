// PDF: drawing a page. Reads the content streams and paints what they say.
#include "pim/pdf_priv.h"
#include "pim/pdf_paint.h"
#include <math.h>

typedef struct Soft { struct Soft *next; const Obj *dict; Mat ctm; Canvas mask; bool ready; } Soft; // a soft mask, made when it is needed
typedef struct { const ColorSpace *cs; double v[32]; const Obj *pattern; u32 rgb; } Color;
typedef struct {
    Mat ctm;
    Clip clip;
    Color fill, stroke;
    double width, miter, dash[16], phase, fill_alpha, stroke_alpha;
    int dashes, cap, join;
    Blend blend;
    Soft *soft;
    PdfFont *font;
    double size, char_space, word_space, stretch, leading, rise;
    int mode;
} State;
typedef struct { const Obj *key; u32 color; Image *im; } Kept;
typedef struct { // what is shared by everything on a page
    Pdf *p;
    TextOut *text;
    Soft *softs;
    Kept kept[8];
    int kept_next;
    i64 pixels;         // of layers, still allowed
    int forms;          // drawn so far: they can multiply
    const Obj *off;     // optional content that is switched off
} Page;
typedef struct Run {
    Page *g;
    Pdf *p;
    Canvas *to;         // NULL when only the text is wanted
    const Obj *res;
    State s;
    Vec(State) stack;
    Mat base;           // where patterns start from
    Mat tm, line;
    Path path, text_clip;
    int clip_next;      // 1 non-zero, 2 even-odd: after the next painting operator
    int hidden, marks;  // depth of marked content, and where it was switched off
    int depth;
    const Obj *form;    // the one this is the content of
    struct Run *up;
    bool plain;         // colours are ignored: an uncoloured pattern or glyph
} Run;
static void run_stream(Run *r, const u8 *bytes, size_t n);
static void draw_form(Run *r, const Obj *form, const Clip *cut);

static const Obj *resource(const Run *r, const char *kind, const char *name) { // forms that forgot to list something get it from around them
    for (; r; r = r->up) {
        const Obj *o = pdf_get(r->p, pdf_get(r->p, r->res, kind), name);
        if (o->kind != O_NULL) return o;
    }
    return &OBJ_NULL;
}

// ── State ───────────────────────────────────────────────────────
static State start_state(Mat m, Area all) {
    static const Color black = {.cs = &CS_GRAY_};
    return (State){.ctm = m, .clip = {all, NULL}, .fill = black, .stroke = black, .width = 1, .miter = 10, .fill_alpha = 1, .stroke_alpha = 1, .stretch = 1};
}
static void save(Run *r) {
    if (r->stack.n > 500) return;
    vec_push(&r->stack, r->s);
    r->s.clip = clip_copy(&r->s.clip);
}
static void restore(Run *r) {
    if (!r->stack.n) return;
    clip_free(&r->s.clip);
    r->s = r->stack.v[--r->stack.n];
}
static void set_clip(Run *r, const Path *p, Mat m, bool even) {
    Clip c = clip_path(&r->s.clip, p, m, even);
    clip_free(&r->s.clip);
    r->s.clip = c;
}
static Run child(Run *r, const Obj *res) { // for content inside of content
    Run c = {.g = r->g, .up = r, .p = r->p, .to = r->to, .res = res && res->kind == O_DICT ? res : r->res, .s = r->s, .depth = r->depth + 1, .plain = r->plain, .tm = MAT_ONE, .line = MAT_ONE, .hidden = r->hidden};
    c.s.clip = clip_copy(&r->s.clip);
    return c;
}
static void run_free(Run *r) {
    while (r->stack.n) restore(r);
    clip_free(&r->s.clip);
    vec_free(&r->stack);
    path_free(&r->path);
    path_free(&r->text_clip);
}

// ── Soft masks and layers ───────────────────────────────────────
static const Canvas *soft_mask(Run *r, Soft *s) {
    if (!s || s->ready) return s ? &s->mask : NULL;
    s->ready = true;
    const Obj *form = pdf_get(r->p, s->dict, "G"), *back = pdf_get(r->p, s->dict, "BC"), *tr = pdf_get(r->p, s->dict, "TR");
    bool alpha = pdf_is(pdf_get(r->p, s->dict, "S"), "Alpha");
    Area all = canvas_area(r->to);
    if ((r->g->pixels -= (i64)r->to->w * r->to->h) < 0) return NULL;
    s->mask = canvas_new(all);
    if (!alpha) {
        const ColorSpace *cs = cs_open(r->p, pdf_raw(pdf_get(r->p, form, "Group"), "CS"), r->res, 0);
        double v[32];
        cs_start(cs, v);
        pdf_nums(r->p, back, v, 32);
        u32 rgb = 0xFF000000u | cs_color(cs, v);
        for (size_t i = 0; i < (size_t)s->mask.w * (size_t)s->mask.h; i++) s->mask.px[i] = rgb;
    }
    Run c = child(r, NULL);
    clip_free(&c.s.clip);
    c.s = start_state(s->ctm, all);
    c.to = &s->mask;
    draw_form(&c, form, NULL);
    run_free(&c);
    const Fn *f = tr->kind == O_NAME || tr->kind == O_NULL ? NULL : fn_open(r->p, tr, 0);
    u8 map[256];
    for (int i = 0; i < 256; i++) {
        double in = i / 255.0, out[32] = {in};
        if (f) fn_run(f, &in, out);
        map[i] = (u8)(CLAMP(out[0], 0, 1) * 255 + .5);
    }
    for (size_t i = 0; i < (size_t)s->mask.w * (size_t)s->mask.h; i++) {
        u32 v = s->mask.px[i];
        s->mask.px[i] = (u32)map[alpha ? v >> 24 : MIN(255, ((v >> 16 & 255) * 77 + (v >> 8 & 255) * 151 + (v & 255) * 28 + 128) >> 8)] << 24;
    }
    return &s->mask;
}
static Paint paint_of(Run *r, bool stroke) {
    const State *s = &r->s;
    double a = stroke ? s->stroke_alpha : s->fill_alpha;
    return (Paint){.color = (stroke ? s->stroke : s->fill).rgb | (u32)(CLAMP(a, 0, 1) * 255 + .5) << 24, .alpha = (float)a, .blend = s->blend, .clip = &s->clip, .mask = soft_mask(r, s->soft)};
}

// ── Patterns ────────────────────────────────────────────────────
typedef struct { Canvas tile; Mat inv; } Tiles;
static void tile_shade(const void *ctx, int x, int y, int n, u32 *out) {
    const Tiles *t = ctx;
    for (int i = 0; i < n; i++) {
        double u = x + i + .5, v = y + .5;
        mat_apply(&t->inv, &u, &v);
        int px = (int)((u - floor(u)) * t->tile.w), py = (int)((v - floor(v)) * t->tile.h);
        out[i] = t->tile.px[(size_t)MIN(py, t->tile.h - 1) * (size_t)t->tile.w + (size_t)MIN(px, t->tile.w - 1)];
    }
}
static void run_tile(Run *r, const Obj *pat, const Color *color, Mat m, Canvas *to, const Clip *clip, bool plain) {
    Run c = child(r, pdf_get(r->p, pat, "Resources"));
    Clip own = clip_copy(clip);
    clip_free(&c.s.clip);
    double alpha = c.s.fill_alpha;
    Blend blend = c.s.blend;
    Soft *soft = c.s.soft;
    c.s = start_state(m, own.box);
    c.s.clip = own;
    c.base = m;
    c.to = to;
    if (to == r->to) c.s.fill_alpha = c.s.stroke_alpha = alpha, c.s.blend = blend, c.s.soft = soft;
    if (plain) c.s.fill.rgb = c.s.stroke.rgb = color->rgb;
    c.plain = plain;
    double b[4];
    if (pdf_nums(r->p, pdf_get(r->p, pat, "BBox"), b, 4) == 4) {
        path_rect(&c.path, b[0], b[1], b[2] - b[0], b[3] - b[1]);
        set_clip(&c, &c.path, m, false);
        path_clear(&c.path);
    }
    Buf code = {0};
    if (!area_empty(c.s.clip.box) && pdf_stream(r->p, pat, &code, NULL, NULL)) run_stream(&c, (u8 *)code.p, code.n);
    buf_free(&code);
    run_free(&c);
}
static void fill_tiles(Run *r, const Obj *pat, const Color *color, const Path *shape, Mat m, bool even, const Paint *paint) {
    double b[4], step[2] = {pdf_num(pdf_get(r->p, pat, "XStep"), 0), pdf_num(pdf_get(r->p, pat, "YStep"), 0)};
    Mat to = mat_mul(pdf_mat(r->p, pdf_get(r->p, pat, "Matrix")), r->base), back;
    bool plain = pdf_int(pdf_get(r->p, pat, "PaintType"), 1) == 2;
    if (pdf_nums(r->p, pdf_get(r->p, pat, "BBox"), b, 4) != 4 || r->depth > 12 || !work(500)) return;
    if (step[0] == 0) step[0] = b[2] - b[0];
    if (step[1] == 0) step[1] = b[3] - b[1];
    step[0] = fabs(step[0]);
    step[1] = fabs(step[1]);
    if (!(step[0] > 0) || !(step[1] > 0) || !mat_inv(to, &back)) return;
    // Which tiles does the shape touch?
    Clip clip = clip_path(paint->clip, shape, m, even);
    Path corners = {0};
    double q[4];
    path_rect(&corners, clip.box.x0, clip.box.y0, clip.box.x1 - clip.box.x0, clip.box.y1 - clip.box.y0);
    path_bounds(&corners, back, q);
    path_free(&corners);
    double x0 = floor((q[0] - b[2]) / step[0]) + 1, x1 = ceil((q[2] - b[0]) / step[0]) - 1, y0 = floor((q[1] - b[3]) / step[1]) + 1, y1 = ceil((q[3] - b[1]) / step[1]) - 1;
    double count = (x1 - x0 + 1) * (y1 - y0 + 1);
    if (area_empty(clip.box) || !(count > 0)) {}
    else if (count <= 36) {
        for (double y = y0; y <= y1; y++) for (double x = x0; x <= x1; x++)
            run_tile(r, pat, color, mat_mul((Mat){1, 0, 0, 1, x * step[0], y * step[1]}, to), r->to, &clip, plain);
    } else { // one is drawn, then repeated
        double sx = step[0] * hypot(to.a, to.b), sy = step[1] * hypot(to.c, to.d);
        int w = (int)CLAMP(lrint(sx), 1, 3000), h = (int)CLAMP(lrint(sy), 1, 3000);
        Tiles t;
        Mat cell = {step[0], 0, 0, step[1], b[0], b[1]}; // from the unit square
        if ((r->g->pixels -= (i64)w * h) >= 0 && mat_inv(mat_mul(cell, to), &t.inv)) {
            t.tile = canvas_new((Area){0, 0, w, h});
            if (!t.tile.w) { clip_free(&clip); return; }
            Clip all = {canvas_area(&t.tile), NULL};
            Mat in = {w / step[0], 0, 0, h / step[1], -b[0] * w / step[0], -b[1] * h / step[1]};
            int over = b[2] - b[0] > step[0] * 1.01 || b[3] - b[1] > step[1] * 1.01; // tiles that reach into the next ones
            for (int y = -over; y <= 0; y++) for (int x = -over; x <= 0; x++)
                run_tile(r, pat, color, mat_mul((Mat){1, 0, 0, 1, x * step[0], y * step[1]}, in), &t.tile, &all, plain);
            Paint p = *paint;
            p.clip = &clip;
            p.shade = tile_shade;
            p.ctx = &t;
            canvas_area_fill(r->to, clip.box, &p);
            canvas_free(&t.tile);
        }
    }
    clip_free(&clip);
}
static void fill_shape(Run *r, const Path *p, Mat m, bool even, bool stroke) {
    if (!r->to || r->hidden) return;
    const Color *c = stroke ? &r->s.stroke : &r->s.fill;
    Paint paint = paint_of(r, stroke);
    if (c->cs->kind != CS_PATTERN || r->plain) {
        if (c->cs->kind == CS_TINT && c->cs->none) return;
        canvas_fill(r->to, p, m, even, &paint);
        return;
    }
    if (!c->pattern) return;
    if (pdf_int(pdf_get(r->p, c->pattern, "PatternType"), 0) == 1) { fill_tiles(r, c->pattern, c, p, m, even, &paint); return; }
    Mat to = mat_mul(pdf_mat(r->p, pdf_get(r->p, c->pattern, "Matrix")), r->base);
    Clip clip = clip_path(paint.clip, p, m, even);
    paint.clip = &clip;
    if (!area_empty(clip.box)) pdf_shading(r->p, pdf_get(r->p, c->pattern, "Shading"), to, r->res, r->to, &paint, true, &r->g->pixels);
    clip_free(&clip);
}

// ── Paths ───────────────────────────────────────────────────────
static double on_pixel(double c, double w) { return w < 1.2 ? floor(c) + .5 : floor(c - w / 2 + .5) + w / 2; } // the middle of a line, moved so that it is sharp
static bool sharp_lines(Run *r, double width, Path *out) { // upright lines, as in tables and frames
    const Path *p = &r->path;
    if (p->n > 12 || width > 4 || r->s.dashes) return false;
    Path q = {0};
    path_add(&q, p, r->s.ctm);
    bool ok = q.n == p->n;
    float *v = q.pt;
    for (int i = 0, k = 0; i < q.n && ok; i++) {
        if (q.op[i] == 'C') ok = false;
        if (q.op[i] == 'L') ok = fabsf(v[k] - v[k - 2]) < .02f || fabsf(v[k + 1] - v[k - 1]) < .02f;
        k += q.op[i] == 'Z' ? 0 : 2;
    }
    if (ok) {
        for (int i = 0; i < q.pn; i++) v[i] = (float)on_pixel(v[i], width);
        path_stroke(&q, &(Stroke){width, r->s.miter, (Cap)r->s.cap, (Join)r->s.join, NULL, 0, 0}, MAT_ONE, out);
    }
    path_free(&q);
    return ok;
}
static void paint_path(Run *r, bool fill, bool stroke, bool even) {
    if (r->to && !r->hidden && r->path.n) {
        if (fill) {
            // Rules are often drawn as very thin boxes: keep them from fading away.
            // Large ones are set on whole pixels, so that the cells of a table join without a seam.
            double b[4];
            Path *p = &r->path, box = {0};
            if (path_is_rect(p, r->s.ctm, b) && b[2] - b[0] + b[3] - b[1] > .7) {
                for (int k = 0; k < 2; k++) {
                    double size = b[2 + k] - b[k], mid = (b[k] + b[2 + k]) / 2;
                    if (size < 1.1 && b[3 - k] - b[1 - k] > 20) mid = on_pixel(mid, 1);
                    if (size < 1.1) size = MAX(size, .7), b[k] = mid - size / 2, b[2 + k] = mid + size / 2;
                    else if (size > 6) b[k] = floor(b[k] + .5), b[2 + k] = floor(b[2 + k] + .5);
                }
                path_rect(&box, b[0], b[1], b[2] - b[0], b[3] - b[1]);
                fill_shape(r, &box, MAT_ONE, false, false);
                path_free(&box);
            } else fill_shape(r, p, r->s.ctm, even, false);
        }
        if (stroke) {
            double k = MAX(mat_scale(r->s.ctm), 1e-6);
            Path o = {0};
            if (!sharp_lines(r, MAX(r->s.width * k, .7), &o)) path_stroke(&r->path, &(Stroke){MAX(r->s.width, .7 / k), r->s.miter, (Cap)r->s.cap, (Join)r->s.join, r->s.dash, r->s.dashes, r->s.phase}, r->s.ctm, &o);
            fill_shape(r, &o, MAT_ONE, false, true);
            path_free(&o);
        }
    }
    if (r->clip_next) {
        if (r->to) set_clip(r, &r->path, r->s.ctm, r->clip_next == 2);
        r->clip_next = 0;
    }
    path_clear(&r->path);
}

// ── Text ────────────────────────────────────────────────────────
static void type3_char(Run *r, PdfFont *f, const PdfChar *c, Mat m) {
    const Obj *proc = f->proc[c->code & 255];
    if (!proc || proc->kind != O_STREAM || r->depth > 8 || r->g->text) return;
    Run k = child(r, f->resources);
    k.s.ctm = mat_mul(f->matrix, m);
    k.base = k.s.ctm;
    k.s.stroke = k.s.fill;
    k.s.width = 1;
    k.s.dashes = 0;
    Buf b = {0};
    if (pdf_stream(r->p, proc, &b, NULL, NULL)) run_stream(&k, (u8 *)b.p, b.n);
    buf_free(&b);
    run_free(&k);
}
static void note_text(Run *r, const PdfChar *c, Mat m, double advance) {
    TextOut *t = r->g->text;
    double x = 0, y = 0, x1 = advance, y1 = 0, ux = 0, uy = 1;
    if (t->v.n > 500000) return;
    mat_apply(&m, &x, &y);
    mat_apply(&m, &x1, &y1);
    mat_apply(&m, &ux, &uy);
    TextBit b = {.x = (float)x, .y = (float)y, .x1 = (float)x1, .y1 = (float)y1, .size = (float)hypot(ux - x, uy - y), .dx = (float)m.a, .dy = (float)m.b, .at = (int)t->text.n};
    for (int i = 0; i < c->ncp; i++) if (c->cp[i] >= 32 && !(c->cp[i] >= 0xE000 && c->cp[i] < 0xF900)) buf_utf8(&t->text, c->cp[i] == 0xAD ? '-' : c->cp[i]);
    b.n = (int)t->text.n - b.at;
    b.space = !b.n || cp_is_space(c->cp[0]);
    vec_push(&t->v, b);
}
static void show(Run *r, const Obj *o) {
    State *s = &r->s;
    PdfFont *f = s->font;
    if (!f || o->kind != O_STR) return;
    PdfChar c;
    for (int at = 0; pdf_next_char(f, (const u8 *)o->s, o->n, &at, &c);) {
        Mat m = mat_mul(mat_mul((Mat){s->size * s->stretch, 0, 0, s->size, 0, s->rise}, r->tm), s->ctm);
        if (r->g->text && !r->hidden) note_text(r, &c, m, c.width);
        else if (f->type3) { if (s->mode != 3 && !r->hidden) type3_char(r, f, &c, m); }
        else if (r->to && !r->hidden) {
            double squeeze;
            const Path *p = pdf_glyph(f, &c, &squeeze);
            Mat g = mat_mul((Mat){squeeze, 0, 0, 1, f->vertical ? -c.width / 2 : 0, f->vertical ? -.88 : 0}, m);
            int mode = s->mode & 3;
            if (p && p->n) {
                if (mode == 0 || mode == 2) fill_shape(r, p, g, false, false);
                if (mode == 1 || mode == 2) {
                    Path user = {0}, line = {0};
                    path_add(&user, p, mat_mul((Mat){squeeze * s->size * s->stretch, 0, 0, s->size, 0, s->rise}, r->tm));
                    path_stroke(&user, &(Stroke){MAX(s->width, .5 / MAX(mat_scale(s->ctm), 1e-6)), s->miter, (Cap)s->cap, (Join)s->join, s->dash, s->dashes, s->phase}, s->ctm, &line);
                    fill_shape(r, &line, MAT_ONE, false, true);
                    path_free(&user);
                    path_free(&line);
                }
                if (s->mode >= 4 && r->text_clip.pn < 4000000) path_add(&r->text_clip, p, g);
            }
        }
        double gap = s->char_space + (c.bytes == 1 && c.code == 32 ? s->word_space : 0);
        if (f->vertical) r->tm = mat_mul((Mat){1, 0, 0, 1, 0, -s->size + gap}, r->tm);
        else r->tm = mat_mul((Mat){1, 0, 0, 1, (c.width * s->size + gap) * s->stretch, 0}, r->tm);
    }
}
static void next_line(Run *r, double x, double y) { r->tm = r->line = mat_mul((Mat){1, 0, 0, 1, x, y}, r->line); }

// ── Objects from outside the stream ─────────────────────────────
static bool switched_off(Run *r, const Obj *oc) { // optional content
    const Obj *off = r->g->off;
    if (!oc || !off || off->kind != O_ARRAY) return false;
    const Obj *d = pdf_deref(r->p, oc);
    if (pdf_is(pdf_get(r->p, d, "Type"), "OCMD")) {
        const Obj *list = pdf_raw(d, "OCGs"), *all = pdf_deref(r->p, list);
        if (all->kind != O_ARRAY) return switched_off(r, list);
        for (int i = 0; i < all->n; i++) if (!pdf_is(pdf_get(r->p, pdf_item(r->p, all, i), "Type"), "OCG") || !switched_off(r, &all->v[i])) return false;
        return all->n > 0;
    }
    if (oc->kind != O_REF) return false;
    work(3 * off->n);
    for (int i = 0; i < off->n; i++) if (off->v[i].kind == O_REF && off->v[i].num == oc->num) return true;
    return false;
}
static void draw_form(Run *r, const Obj *form, const Clip *cut) {
    if (form->kind != O_STREAM || r->depth > 20 || !work(2000) || ++r->g->forms > 50000) return;
    for (const Run *o = r; o; o = o->up) if (o->form == form) return; // inside of itself
    const Obj *group = pdf_get(r->p, form, "Group");
    State *s = &r->s;
    bool apart = r->to && group->kind == O_DICT && (s->fill_alpha < 1 || s->blend != BL_NORMAL || s->soft);
    Run c = child(r, pdf_get(r->p, form, "Resources"));
    c.s.ctm = mat_mul(pdf_mat(r->p, pdf_get(r->p, form, "Matrix")), s->ctm);
    c.base = c.s.ctm;
    c.form = form;
    double b[4];
    if (cut) { clip_free(&c.s.clip); c.s.clip = clip_copy(cut); }
    if (r->to && pdf_nums(r->p, pdf_get(r->p, form, "BBox"), b, 4) == 4) {
        path_rect(&c.path, b[0], b[1], b[2] - b[0], b[3] - b[1]);
        set_clip(&c, &c.path, c.s.ctm, false);
        path_clear(&c.path);
    }
    Canvas layer = {0};
    Area box = c.s.clip.box;
    if (r->to && area_empty(box)) { run_free(&c); return; }
    if (apart) {
        box = area_and(box, canvas_area(r->to));
        if (area_empty(box) || (r->g->pixels -= (i64)(box.x1 - box.x0) * (box.y1 - box.y0)) < 0) apart = false;
        else {
            layer = canvas_new(box);
            c.to = &layer;
            c.s.fill_alpha = c.s.stroke_alpha = 1;
            c.s.blend = BL_NORMAL;
            c.s.soft = NULL;
        }
    }
    Buf code = {0};
    if (pdf_stream(r->p, form, &code, NULL, NULL) || code.n) run_stream(&c, (u8 *)code.p, code.n);
    buf_free(&code);
    if (apart) {
        Paint p = paint_of(r, false);
        canvas_layer(r->to, &layer, &p);
        canvas_free(&layer);
    }
    run_free(&c);
}
static void draw_image(Run *r, const Obj *dict, const Buf *inline_bytes) {
    if (!r->to || r->hidden || !work(500)) return;
    State *s = &r->s;
    u32 color = s->fill.rgb;
    const Obj *stencil = pdf_get(r->p, dict, "ImageMask");
    if (stencil->kind == O_NULL) stencil = pdf_get(r->p, dict, "IM");
    bool mask = stencil->kind == O_BOOL && stencil->i, patterned = mask && s->fill.cs->kind == CS_PATTERN && !r->plain;
    Image *im = NULL;
    for (int i = 0; i < 8 && !im && !inline_bytes; i++) if (r->g->kept[i].key == dict && (!mask || r->g->kept[i].color == color)) im = r->g->kept[i].im;
    bool kept = im != NULL;
    if (!im) im = pdf_image(r->p, dict, inline_bytes, r->res, color);
    if (!im) { // a format we cannot read: better a grey field than nothing at all
        Path square = {0};
        path_rect(&square, 0, 0, 1, 1);
        Paint gray = paint_of(r, false);
        gray.color = 0xFFE4E6E9u;
        if (!mask) canvas_fill(r->to, &square, s->ctm, false, &gray);
        path_free(&square);
        return;
    }
    const Obj *smooth = pdf_get(r->p, dict, inline_bytes ? "I" : "Interpolate");
    // The unit square has its origin at the bottom, pictures start at the top
    Mat m = mat_mul((Mat){1.0 / im->w, 0, 0, -1.0 / im->h, 0, 1}, s->ctm);
    double grow = MAX(hypot(m.a, m.b), hypot(m.c, m.d));
    bool crisp = grow > 1.5 && !(smooth->kind == O_BOOL && smooth->i) && (mask || pdf_int(pdf_get(r->p, dict, "BitsPerComponent"), 8) < 8 || im->w * im->h < 20000 || grow > 4);
    Paint paint = paint_of(r, false);
    if (patterned) { // the picture is a hole through which the pattern shows
        Area box = area_and(canvas_area(r->to), s->clip.box);
        if (!area_empty(box) && (r->g->pixels -= 2 * (i64)(box.x1 - box.x0) * (box.y1 - box.y0)) >= 0) {
            Canvas hole = canvas_new(box), layer = canvas_new(box), *to = r->to;
            canvas_image(&hole, im, m, crisp, false, &(Paint){.alpha = 1});
            Path all = {0};
            path_rect(&all, box.x0, box.y0, box.x1 - box.x0, box.y1 - box.y0);
            r->to = &layer;
            State keep = *s;
            s->fill_alpha = 1; s->blend = BL_NORMAL; s->soft = NULL;
            fill_shape(r, &all, MAT_ONE, false, false);
            *s = keep;
            r->to = to;
            for (size_t i = 0; i < (size_t)layer.w * (size_t)layer.h; i++) if (hole.px[i] >> 24 < 128) layer.px[i] = 0;
            canvas_layer(r->to, &layer, &paint);
            path_free(&all);
            canvas_free(&hole);
            canvas_free(&layer);
        }
    } else canvas_image(r->to, im, m, crisp, !mask || MIN(im->w, im->h) >= 64, &paint); // small stencils are letters
    if (kept) return;
    if (inline_bytes) { image_free(im); return; }
    Kept *k = &r->g->kept[r->g->kept_next++ % 8];
    image_free(k->im);
    *k = (Kept){dict, color, im};
}
static void do_object(Run *r, const char *name) {
    const Obj *x = resource(r, "XObject", name);
    if (x->kind != O_STREAM || switched_off(r, pdf_raw(x, "OC"))) return;
    if (pdf_is(pdf_get(r->p, x, "Subtype"), "Image")) draw_image(r, x, NULL);
    else if (pdf_is(pdf_get(r->p, x, "Subtype"), "Form") || pdf_raw(x, "BBox")) draw_form(r, x, NULL);
}
static void graphics_state(Run *r, const Obj *d) {
    State *s = &r->s;
    if (d->kind != O_DICT) return;
    for (int i = 0; i < d->n; i++) {
        const char *k = d->v[2 * i].s;
        const Obj *v = pdf_deref(r->p, &d->v[2 * i + 1]);
        if (!strcmp(k, "LW")) s->width = fabs(pdf_num(v, 1));
        else if (!strcmp(k, "LC")) s->cap = CLAMP(pdf_int(v, 0), 0, 2);
        else if (!strcmp(k, "LJ")) s->join = CLAMP(pdf_int(v, 0), 0, 2);
        else if (!strcmp(k, "ML")) s->miter = pdf_num(v, 10);
        else if (!strcmp(k, "ca")) s->fill_alpha = CLAMP(pdf_num(v, 1), 0, 1);
        else if (!strcmp(k, "CA")) s->stroke_alpha = CLAMP(pdf_num(v, 1), 0, 1);
        else if (!strcmp(k, "Font") && v->kind == O_ARRAY) { const Obj *f = pdf_item(r->p, v, 0); if (f->kind == O_DICT) s->font = pdf_font(r->p, f); s->size = pdf_num(pdf_item(r->p, v, 1), 1); }
        else if (!strcmp(k, "D") && v->kind == O_ARRAY) {
            s->dashes = pdf_nums(r->p, pdf_item(r->p, v, 0), s->dash, 16);
            s->phase = pdf_num(pdf_item(r->p, v, 1), 0);
        }
        else if (!strcmp(k, "BM")) {
            static const char *const names[] = {"Normal", "Multiply", "Screen", "Overlay", "Darken", "Lighten", "ColorDodge", "ColorBurn", "HardLight",
                "SoftLight", "Difference", "Exclusion", "Hue", "Saturation", "Color", "Luminosity"};
            const Obj *b = v->kind == O_ARRAY ? pdf_item(r->p, v, 0) : v;
            s->blend = BL_NORMAL;
            for (int j = 0; j < COUNT(names); j++) if (pdf_is(b, names[j])) s->blend = (Blend)j;
        }
        else if (!strcmp(k, "SMask")) {
            s->soft = NULL;
            if (v->kind != O_DICT || !r->to) continue;
            for (Soft *f = r->g->softs; f && !s->soft; f = f->next)
                if (f->dict == v && !memcmp(&f->ctm, &s->ctm, sizeof f->ctm) && (!f->ready || (f->mask.w == r->to->w && f->mask.h == r->to->h && f->mask.x == r->to->x && f->mask.y == r->to->y))) s->soft = f;
            if (s->soft) continue;
            Soft *f = arena_alloc(&r->p->mem, sizeof *f);
            *f = (Soft){.next = r->g->softs, .dict = v, .ctm = s->ctm};
            r->g->softs = s->soft = f;
        }
    }
}

// ── The operators ───────────────────────────────────────────────
static void set_color(Run *r, bool stroke, const ColorSpace *cs, const Obj *args, int n) { // args NULL: its first colour
    Color *c = stroke ? &r->s.stroke : &r->s.fill;
    if (r->plain) return;
    if (cs) { c->cs = cs; cs_start(cs, c->v); c->pattern = NULL; }
    if (args) {
        const Obj *last = n ? &args[n - 1] : NULL;
        if (last && last->kind == O_NAME) {
            const Obj *p = resource(r, "Pattern", last->s);
            c->pattern = p->kind == O_DICT || p->kind == O_STREAM ? p : NULL;
            n--;
        }
        for (int i = 0; i < n && i < 32; i++) c->v[i] = pdf_num(&args[i], 0);
    }
    const ColorSpace *real = c->cs->kind == CS_PATTERN ? c->cs->base : c->cs;
    if (real) c->rgb = cs_color(real, c->v);
}
static void inline_image(Run *r, Lex *l, Arena *mem) {
    Vec(Obj) d = {0};
    for (;;) {
        Obj k = pdf_lex(r->p, l, mem, false, 0);
        if (k.kind == O_END || (k.kind == O_OP && !strcmp(k.s, "ID"))) break;
        if (k.kind != O_NAME) continue;
        Obj v = pdf_lex(r->p, l, mem, false, 0);
        vec_push(&d, k);
        vec_push(&d, v);
    }
    Obj dict = {.kind = O_DICT, .n = d.n / 2, .v = d.v};
    if (l->at < l->n) l->at++;
    // Its length is not written anywhere: known when there is no filter, else up to an EI that looks like the end
    size_t start = l->at, end = start + pdf_image_size(r->p, &dict, r->res);
    if (end == start || end > l->n) end = start;
    for (;; end++) {
        while (end + 1 < l->n && !(l->p[end] == 'E' && l->p[end + 1] == 'I')) end++;
        if (end + 1 >= l->n) { end = l->n; break; }
        if (end > start && !strchr(" \n\r\t", l->p[end - 1]) && end - start != pdf_image_size(r->p, &dict, r->res)) continue;
        if (end + 2 < l->n && !strchr(" \n\r\t", l->p[end + 2])) continue;
        bool text = true;
        for (size_t i = end + 2; i < MIN(l->n, end + 12); i++) text &= (l->p[i] >= 32 && l->p[i] < 127) || strchr("\n\r\t", l->p[i]);
        if (text) break;
    }
    Buf b = {0};
    buf_add(&b, l->p + start, end - start);
    draw_image(r, &dict, &b);
    buf_free(&b);
    vec_free(&d);
    l->at = MIN(l->n, end + 2);
}
static void marked(Run *r, const Obj *tag, const Obj *props) {
    r->marks++;
    if (r->hidden || !tag || !pdf_is(tag, "OC") || !props || props->kind != O_NAME) return;
    if (switched_off(r, pdf_raw(pdf_get(r->p, r->res, "Properties"), props->s))) r->hidden = r->marks;
}
#define OP(a, b, c) ((u32)(a) | (u32)(b) << 8 | (u32)(c) << 16)
static void run_op(Run *r, const char *w, int wn, const Obj *a, int n) {
    State *s = &r->s;
    double v[6] = {0};
    for (int i = 0; i < n && i < 6; i++) v[i] = pdf_num(&a[i], 0);
    Path *p = &r->path;
    if (wn > 3) return;
    switch (OP(w[0], wn > 1 ? w[1] : 0, wn > 2 ? w[2] : 0)) {
    case OP('q', 0, 0): save(r); break;
    case OP('Q', 0, 0): restore(r); break;
    case OP('c', 'm', 0): if (n >= 6) s->ctm = mat_mul((Mat){v[0], v[1], v[2], v[3], v[4], v[5]}, s->ctm); break;
    case OP('w', 0, 0): s->width = fabs(v[0]); break;
    case OP('J', 0, 0): s->cap = CLAMP((int)v[0], 0, 2); break;
    case OP('j', 0, 0): s->join = CLAMP((int)v[0], 0, 2); break;
    case OP('M', 0, 0): s->miter = v[0]; break;
    case OP('d', 0, 0): if (n > 1) { s->dashes = pdf_nums(r->p, &a[0], s->dash, 16); s->phase = v[1]; for (int i = 0; i < s->dashes; i++) s->dash[i] = MAX(0, s->dash[i]); } break;
    case OP('g', 's', 0): if (n && a[0].kind == O_NAME) graphics_state(r, resource(r, "ExtGState", a[0].s)); break;
    // Paths
    case OP('m', 0, 0): path_move(p, v[0], v[1]); break;
    case OP('l', 0, 0): path_line(p, v[0], v[1]); break;
    case OP('c', 0, 0): path_curve(p, v[0], v[1], v[2], v[3], v[4], v[5]); break;
    case OP('v', 0, 0): path_curve(p, p->x, p->y, v[0], v[1], v[2], v[3]); break;
    case OP('y', 0, 0): path_curve(p, v[0], v[1], v[2], v[3], v[2], v[3]); break;
    case OP('h', 0, 0): path_close(p); break;
    case OP('r', 'e', 0): path_rect(p, v[0], v[1], v[2], v[3]); break;
    case OP('S', 0, 0): paint_path(r, false, true, false); break;
    case OP('s', 0, 0): path_close(p); paint_path(r, false, true, false); break;
    case OP('f', 0, 0): case OP('F', 0, 0): paint_path(r, true, false, false); break;
    case OP('f', '*', 0): paint_path(r, true, false, true); break;
    case OP('B', 0, 0): paint_path(r, true, true, false); break;
    case OP('B', '*', 0): paint_path(r, true, true, true); break;
    case OP('b', 0, 0): path_close(p); paint_path(r, true, true, false); break;
    case OP('b', '*', 0): path_close(p); paint_path(r, true, true, true); break;
    case OP('n', 0, 0): paint_path(r, false, false, false); break;
    case OP('W', 0, 0): r->clip_next = 1; break;
    case OP('W', '*', 0): r->clip_next = 2; break;
    // Colours
    case OP('C', 'S', 0): case OP('c', 's', 0): if (n) set_color(r, w[0] == 'C', cs_open(r->p, &a[0], r->res, 0), NULL, 0); break;
    case OP('S', 'C', 0): case OP('S', 'C', 'N'): set_color(r, true, NULL, a, n); break;
    case OP('s', 'c', 0): case OP('s', 'c', 'n'): set_color(r, false, NULL, a, n); break;
    case OP('G', 0, 0): case OP('g', 0, 0): set_color(r, w[0] == 'G', &CS_GRAY_, a, n); break;
    case OP('R', 'G', 0): case OP('r', 'g', 0): set_color(r, w[0] == 'R', &CS_RGB_, a, n); break;
    case OP('K', 0, 0): case OP('k', 0, 0): set_color(r, w[0] == 'K', &CS_CMYK_, a, n); break;
    case OP('s', 'h', 0):
        if (n && a[0].kind == O_NAME && r->to && !r->hidden && work(500)) {
            Paint paint = paint_of(r, false);
            pdf_shading(r->p, resource(r, "Shading", a[0].s), s->ctm, r->res, r->to, &paint, false, &r->g->pixels);
        }
        break;
    case OP('D', 'o', 0): if (n && a[0].kind == O_NAME) do_object(r, a[0].s); break;
    // Text
    case OP('B', 'T', 0): r->tm = r->line = MAT_ONE; break;
    case OP('E', 'T', 0):
        if (r->text_clip.n && r->to) set_clip(r, &r->text_clip, MAT_ONE, false);
        path_clear(&r->text_clip);
        break;
    case OP('T', 'c', 0): s->char_space = v[0]; break;
    case OP('T', 'w', 0): s->word_space = v[0]; break;
    case OP('T', 'z', 0): s->stretch = v[0] / 100; break;
    case OP('T', 'L', 0): s->leading = v[0]; break;
    case OP('T', 's', 0): s->rise = v[0]; break;
    case OP('T', 'r', 0): s->mode = CLAMP((int)v[0], 0, 7); break;
    case OP('T', 'f', 0):
        if (n > 1 && a[0].kind == O_NAME) {
            const Obj *f = resource(r, "Font", a[0].s);
            s->font = f->kind == O_DICT ? pdf_font(r->p, f) : NULL;
            s->size = v[1];
        }
        break;
    case OP('T', 'd', 0): next_line(r, v[0], v[1]); break;
    case OP('T', 'D', 0): s->leading = -v[1]; next_line(r, v[0], v[1]); break;
    case OP('T', 'm', 0): if (n >= 6) r->tm = r->line = (Mat){v[0], v[1], v[2], v[3], v[4], v[5]}; break;
    case OP('T', '*', 0): next_line(r, 0, -s->leading); break;
    case OP('T', 'j', 0): if (n) show(r, &a[n - 1]); break;
    case OP('\'', 0, 0): next_line(r, 0, -s->leading); if (n) show(r, &a[n - 1]); break;
    case OP('"', 0, 0): s->word_space = v[0]; s->char_space = v[1]; next_line(r, 0, -s->leading); if (n) show(r, &a[n - 1]); break;
    case OP('T', 'J', 0):
        if (n && a[n - 1].kind == O_ARRAY) for (int i = 0; i < a[n - 1].n; i++) {
            const Obj *o = &a[n - 1].v[i];
            if (o->kind == O_STR) { show(r, o); continue; }
            double d = -pdf_num(o, 0) / 1000 * s->size;
            r->tm = mat_mul(s->font && s->font->vertical ? (Mat){1, 0, 0, 1, 0, d} : (Mat){1, 0, 0, 1, d * s->stretch, 0}, r->tm);
        }
        break;
    case OP('d', '1', 0): r->plain = true; break;
    case OP('B', 'M', 'C'): marked(r, NULL, NULL); break;
    case OP('B', 'D', 'C'): marked(r, n ? &a[0] : NULL, n > 1 ? &a[1] : NULL); break;
    case OP('E', 'M', 'C'): if (r->hidden && r->hidden == r->marks) r->hidden = 0; if (r->marks) r->marks--; break;
    }
}
static void run_stream(Run *r, const u8 *bytes, size_t n) {
    Lex l = {bytes, n, 0};
    Arena mem = {0};
    Obj args[64];
    int count = 0;
    size_t bottom = (size_t)r->stack.n;
    while (work(20)) {
        Obj o = pdf_lex(r->p, &l, &mem, false, 0);
        if (o.kind == O_END) break;
        if (o.kind != O_OP) { if (count < COUNT(args)) args[count++] = o; continue; }
        if (!strcmp(o.s, "BI")) inline_image(r, &l, &mem);
        else if (!(o.n == 1 && o.s[0] == 'Q' && (size_t)r->stack.n <= bottom)) run_op(r, o.s, o.n, args, count);
        count = 0;
        arena_reset(&mem);
    }
    arena_free(&mem);
}

// ── A page ──────────────────────────────────────────────────────
static void draw_notes(Run *r, const Obj *list) { // filled-in forms, stamps, signatures: each has a picture of itself
    for (int i = 0; list->kind == O_ARRAY && i < MIN(list->n, 5000) && work(500); i++) {
        const Obj *a = pdf_item(r->p, list, i), *look = pdf_get(r->p, pdf_get(r->p, a, "AP"), "N"), *as = pdf_get(r->p, a, "AS");
        double at[4], b[4], q[4];
        if (pdf_int(pdf_get(r->p, a, "F"), 0) & (2 | 32) || pdf_is(pdf_get(r->p, a, "Subtype"), "Popup") || switched_off(r, pdf_raw(a, "OC"))) continue;
        if (look->kind == O_DICT) look = as->kind == O_NAME ? pdf_get(r->p, look, as->s) : &OBJ_NULL;
        if (look->kind != O_STREAM || pdf_nums(r->p, pdf_get(r->p, a, "Rect"), at, 4) != 4 || pdf_nums(r->p, pdf_get(r->p, look, "BBox"), b, 4) != 4) continue;
        Path box = {0};
        path_rect(&box, b[0], b[1], b[2] - b[0], b[3] - b[1]);
        path_bounds(&box, pdf_mat(r->p, pdf_get(r->p, look, "Matrix")), q);
        path_free(&box);
        double w = q[2] - q[0], h = q[3] - q[1], sx = w > 0 ? fabs(at[2] - at[0]) / w : 1, sy = h > 0 ? fabs(at[3] - at[1]) / h : 1;
        save(r);
        r->s.ctm = mat_mul((Mat){sx, 0, 0, sy, MIN(at[0], at[2]) - q[0] * sx, MIN(at[1], at[3]) - q[1] * sy}, r->s.ctm);
        draw_form(r, look, NULL);
        restore(r);
    }
}
void pdf_draw_page(Pdf *p, const PdfPage *page, Canvas *to, Mat m, TextOut *text) {
    Page g = {.p = p, .text = text, .pixels = to ? 60 * MAX((i64)to->w * to->h, 1 << 20) : 0};
    const Obj *d = pdf_get(p, pdf_get(p, pdf_get(p, &p->trailer, "Root"), "OCProperties"), "D");
    g.off = pdf_get(p, d, "OFF");
    Area all = to ? canvas_area(to) : (Area){0, 0, 1, 1};
    Run r = {.g = &g, .p = p, .to = to, .res = page->resources ? page->resources : &OBJ_NULL, .s = start_state(m, all), .base = m, .tm = MAT_ONE, .line = MAT_ONE};
    // The contents may be cut into pieces anywhere between two words
    const Obj *c = pdf_get(p, page->dict, "Contents");
    Buf code = {0};
    for (int i = 0; i < (c->kind == O_ARRAY ? c->n : 1); i++) {
        Buf b = {0};
        pdf_stream(p, c->kind == O_ARRAY ? pdf_item(p, c, i) : c, &b, NULL, NULL);
        if (b.n) buf_add(&code, b.p, b.n);
        buf_ch(&code, '\n');
        buf_free(&b);
    }
    run_stream(&r, (u8 *)code.p, code.n);
    buf_free(&code);
    while (r.stack.n) restore(&r);
    clip_free(&r.s.clip);
    r.s = start_state(m, all);
    r.hidden = 0;
    draw_notes(&r, pdf_get(p, page->dict, "Annots"));
    run_free(&r);
    for (Soft *s = g.softs; s; s = s->next) canvas_free(&s->mask);
    for (int i = 0; i < 8; i++) image_free(g.kept[i].im);
}
