// PDF: pictures and shadings.
#include "pim/pdf_paint.h"
#include <math.h>

static const Obj *either(Pdf *p, const Obj *d, const char *a, const char *b) { const Obj *o = pdf_get(p, d, a); return o->kind == O_NULL ? pdf_get(p, d, b) : o; }
static bool is_true(const Obj *o) { return o->kind == O_BOOL && o->i; }

// ── Samples ─────────────────────────────────────────────────────
typedef struct { int w, h, bits, comps; Buf data; LastFilter filter; const Obj *parms; } Samples;
static bool read_samples(Pdf *p, const Obj *d, const Buf *bytes, Samples *s) {
    s->w = pdf_int(either(p, d, "Width", "W"), 0);
    s->h = pdf_int(either(p, d, "Height", "H"), 0);
    s->bits = is_true(either(p, d, "ImageMask", "IM")) ? 1 : pdf_int(either(p, d, "BitsPerComponent", "BPC"), 8);
    if (s->w < 1 || s->h < 1 || (i64)s->w * s->h > MAX_PIXELS || (s->bits != 1 && s->bits != 2 && s->bits != 4 && s->bits != 8 && s->bits != 16)) return false;
    if (bytes) {
        const Obj *f = either(p, d, "Filter", "F"), *parm = either(p, d, "DecodeParms", "DP");
        buf_add(&s->data, bytes->p, bytes->n);
        for (int i = 0; i < (f->kind == O_ARRAY ? MIN(f->n, 8) : f->kind == O_NAME); i++) {
            const Obj *name = f->kind == O_ARRAY ? pdf_item(p, f, i) : f;
            if (pdf_is(name, "DCT") || pdf_is(name, "DCTDecode")) { s->filter = F_DCT; break; }
            if (name->kind != O_NAME || !pdf_filter(p, name->s, parm->kind == O_ARRAY ? pdf_item(p, parm, i) : parm, &s->data)) return false;
        }
    } else if (!pdf_stream(p, d, &s->data, &s->filter, &s->parms) && !s->data.n) return false;
    if (s->filter == F_DCT) {
        int w, h, n;
        u8 *px = jpeg_samples((const u8 *)s->data.p, s->data.n, pdf_int(pdf_get(p, s->parms, "ColorTransform"), -1), &w, &h, &n);
        buf_free(&s->data);
        if (!px) return false;
        s->w = w; s->h = h; s->comps = n; s->bits = 8;
        s->data = (Buf){(char *)px, (size_t)w * (size_t)h * (size_t)n, (size_t)w * (size_t)h * (size_t)n};
        return true;
    }
    if (s->filter == F_JBIG2) {
        const Obj *shared = pdf_get(p, s->parms, "JBIG2Globals");
        Buf globals = {0}, rows = {0};
        if (shared->kind == O_STREAM) pdf_stream(p, shared, &globals, NULL, NULL);
        bool ok = jbig2_decode((const u8 *)globals.p, globals.n, (const u8 *)s->data.p, s->data.n, s->w, s->h, &rows);
        buf_free(&globals);
        buf_free(&s->data);
        s->data = rows;
        s->bits = 1;
        return ok;
    }
    return s->filter == F_NONE; // JPEG 2000 is not read
}
size_t pdf_image_size(Pdf *p, const Obj *d, const Obj *res) {
    if (either(p, d, "Filter", "F")->kind != O_NULL) return 0;
    bool mask = is_true(either(p, d, "ImageMask", "IM"));
    i64 w = pdf_int(either(p, d, "Width", "W"), 0), h = pdf_int(either(p, d, "Height", "H"), 0), bits = mask ? 1 : pdf_int(either(p, d, "BitsPerComponent", "BPC"), 8);
    const Obj *cs = pdf_raw(d, "ColorSpace");
    i64 n = mask ? 1 : cs_open(p, cs ? cs : pdf_raw(d, "CS"), res, 0)->n;
    if (w < 1 || h < 1 || w * h > MAX_PIXELS || bits < 1 || bits > 16) return 0;
    return (size_t)((w * n * bits + 7) / 8 * h);
}
static inline int sample(const u8 *row, int i, int bits) {
    if (bits == 8) return row[i];
    if (bits == 16) return row[2 * i] << 8 | row[2 * i + 1];
    return row[i * bits / 8] >> (8 - bits - i * bits % 8) & ((1 << bits) - 1);
}
static void whole_rows(Buf *b, size_t stride) { // the last row may be cut off
    static const char zero[256];
    while (b->n % stride) buf_add(b, zero, MIN(stride - b->n % stride, sizeof zero));
}
static Image *to_size(Image *im, int w, int h) {
    if (im->w == w && im->h == h) return im;
    Image *o = image_scale(im, w, h);
    image_free(im);
    return o; // NULL when there is no time left
}
static Image *grays(Pdf *p, const Obj *d, bool stencil) { // a mask as a picture whose alpha is what counts
    Samples s = {0};
    if (d->kind != O_STREAM || !read_samples(p, d, NULL, &s)) { buf_free(&s.data); return NULL; }
    int n = MAX(s.comps, 1);
    double dec[2] = {0, 1};
    pdf_nums(p, pdf_get(p, d, "Decode"), dec, 2);
    size_t stride = ((size_t)s.w * (size_t)n * (size_t)s.bits + 7) / 8;
    whole_rows(&s.data, stride);
    if (!work(6 * (i64)s.w * s.h)) { buf_free(&s.data); return NULL; }
    Image *im = image_new(s.w, s.h);
    double top = (1 << s.bits) - 1;
    u8 map[256];
    for (int i = 0; i < 256; i++) { double v = dec[0] + MIN(i / (s.bits > 8 ? 255 : top), 1) * (dec[1] - dec[0]); map[i] = (u8)(CLAMP(stencil ? 1 - v : v, 0, 1) * 255 + .5); }
    for (int y = 0; y < s.h && ((size_t)y + 1) * stride <= s.data.n; y++) for (int x = 0; x < s.w; x++) {
        int v = sample((const u8 *)s.data.p + (size_t)y * stride, x * n, s.bits);
        im->px[(size_t)y * (size_t)s.w + (size_t)x] = (u32)map[s.bits > 8 ? v >> 8 : v] << 24;
    }
    buf_free(&s.data);
    return im;
}
Image *pdf_image(Pdf *p, const Obj *d, const Buf *bytes, const Obj *res, u32 color) {
    Samples s = {0};
    if (!read_samples(p, d, bytes, &s)) { buf_free(&s.data); return NULL; }
    double dec[64];
    int given = pdf_nums(p, either(p, d, "Decode", "D"), dec, 64);
    if (!work(8 * (i64)s.w * s.h)) { buf_free(&s.data); return NULL; }
    Image *im = image_new(s.w, s.h);
    if (is_true(either(p, d, "ImageMask", "IM"))) {
        int paint = given >= 2 && dec[0] > dec[1]; // the sample that leaves ink
        size_t stride = ((size_t)s.w * (size_t)s.bits + 7) / 8;
        whole_rows(&s.data, stride);
        for (int y = 0; y < s.h && ((size_t)y + 1) * stride <= s.data.n; y++) for (int x = 0; x < s.w; x++)
            if ((sample((const u8 *)s.data.p + (size_t)y * stride, x, s.bits) != 0) == paint) im->px[(size_t)y * (size_t)s.w + (size_t)x] = 0xFF000000u | color;
        buf_free(&s.data);
        return im;
    }
    const Obj *cso = pdf_raw(d, "ColorSpace") ? pdf_raw(d, "ColorSpace") : pdf_raw(d, "CS");
    const ColorSpace *cs = cs_open(p, cso, res, 0);
    if (s.comps && (!cso || cs->n != s.comps)) cs = s.comps == 1 ? &CS_GRAY_ : s.comps == 3 ? &CS_RGB_ : &CS_CMYK_;
    int n = cs->n;
    double top = (double)((1u << s.bits) - 1), key[64];
    if (n < 1 || n > 32) { image_free(im); buf_free(&s.data); return NULL; }
    bool usual = given < 2 * n;
    if (usual) for (int i = 0; i < n; i++) {
        dec[2 * i] = 0;
        dec[2 * i + 1] = cs->kind == CS_INDEXED ? top : 1;
        if (cs->kind == CS_LAB) { dec[2 * i] = i ? cs->range[2 * i - 2] : 0; dec[2 * i + 1] = i ? cs->range[2 * i - 1] : 100; }
    }
    const Obj *mask = pdf_get(p, d, "Mask"), *soft = pdf_get(p, d, "SMask");
    bool keyed = mask->kind == O_ARRAY && pdf_nums(p, mask, key, 64) >= 2 * n;
    size_t stride = ((size_t)s.w * (size_t)n * (size_t)s.bits + 7) / 8;
    whole_rows(&s.data, stride);
    u32 lut[256];
    if (n == 1) for (int i = 0; i < 256; i++) { double v = dec[0] + MIN(i / (s.bits > 8 ? 255 : top), 1) * (dec[1] - dec[0]); lut[i] = 0xFF000000u | cs_color(cs, &v); }
    struct { u32 from, to; } *seen = n > 1 ? xcalloc(4096, sizeof *seen) : NULL; // colours already worked out
    for (int y = 0; y < s.h && (size_t)y * stride < s.data.n; y++) {
        const u8 *row = (const u8 *)s.data.p + (size_t)y * stride;
        if (((size_t)y + 1) * stride > s.data.n) break;
        u32 *out = im->px + (size_t)y * (size_t)s.w;
        for (int x = 0; x < s.w; x++) {
            if (n == 1) { int v = sample(row, x, s.bits); out[x] = lut[s.bits > 8 ? v >> 8 : v]; }
            else if (n == 3 && s.bits == 8 && usual && cs->kind == CS_RGB) out[x] = 0xFF000000u | (u32)row[3 * x] << 16 | (u32)row[3 * x + 1] << 8 | row[3 * x + 2];
            else {
                double v[32];
                u32 k = 0, h;
                for (int i = 0; i < n; i++) { int q = sample(row, x * n + i, s.bits); k = n <= 4 ? k << 8 | (u32)(s.bits > 8 ? q >> 8 : q) : k; v[i] = dec[2 * i] + q / top * (dec[2 * i + 1] - dec[2 * i]); }
                h = (k * 2654435761u) >> 20;
                if (n <= 4 && seen[h].to && seen[h].from == k) out[x] = seen[h].to;
                else { out[x] = 0xFF000000u | cs_color(cs, v); seen[h].from = k; seen[h].to = out[x]; }
            }
            if (keyed) {
                bool gone = true;
                for (int i = 0; i < n && gone; i++) { int q = sample(row, x * n + i, s.bits); gone = q >= key[2 * i] && q <= key[2 * i + 1]; }
                if (gone) out[x] = 0;
            }
        }
    }
    free(seen);
    buf_free(&s.data);
    Image *a = soft->kind == O_STREAM ? grays(p, soft, false) : mask->kind == O_STREAM ? grays(p, mask, true) : NULL;
    if (!a) return im;
    int w = MAX(im->w, a->w), h = MAX(im->h, a->h); // the finer of the two decides
    if ((i64)w * h > MAX_PIXELS) w = im->w, h = im->h;
    im = to_size(im, w, h);
    a = to_size(a, w, h);
    if (!im || !a) { image_free(im); image_free(a); return NULL; }
    for (size_t i = 0; i < (size_t)w * (size_t)h; i++) {
        u32 c = im->px[i];
        im->px[i] = premul(c >> 16 & 255, c >> 8 & 255, c & 255, a->px[i] >> 24);
    }
    image_free(a);
    return im;
}

// ── Shadings ────────────────────────────────────────────────────
typedef struct { const ColorSpace *cs; const Fn *fn; } Inks;
static u32 ink(const Inks *k, const double *v) { // from what a shading gives, a parameter or a colour
    double c[32] = {0};
    if (!k->fn) return 0xFF000000u | cs_color(k->cs, v);
    fn_run(k->fn, v, c);
    return 0xFF000000u | cs_color(k->cs, c);
}
typedef struct { Inks inks; Mat inv; double domain[4]; } ByPlace; // type 1: a function of x and y
static void place_shade(const void *ctx, int x, int y, int n, u32 *out) {
    const ByPlace *f = ctx;
    for (int i = 0; i < n; i++) {
        double v[2] = {x + i + .5, y + .5};
        mat_apply(&f->inv, &v[0], &v[1]);
        out[i] = v[0] < f->domain[0] || v[0] > f->domain[1] || v[1] < f->domain[2] || v[1] > f->domain[3] ? 0 : ink(&f->inks, v);
    }
}
// Meshes are drawn as triangles whose corners have colours
typedef struct { double x, y, c[32]; } Corner;
static void triangle(Canvas *to, const Inks *k, int nc, const Corner *a, const Corner *b, const Corner *c) {
    double det = (b->x - a->x) * (c->y - a->y) - (c->x - a->x) * (b->y - a->y);
    if (!isfinite(det) || fabs(det) < 1e-9) return;
    double box[4] = {MIN(a->x, MIN(b->x, c->x)) - .5, MIN(a->y, MIN(b->y, c->y)) - .5, MAX(a->x, MAX(b->x, c->x)) + .5, MAX(a->y, MAX(b->y, c->y)) + .5};
    Area r = area_and(area_of(box), canvas_area(to));
    double slack = .5 * (fabs(b->x - a->x) + fabs(c->x - a->x) + fabs(b->y - a->y) + fabs(c->y - a->y)) / fabs(det); // half a pixel, against gaps between neighbours
    slack = MIN(slack, .5);
    if (!work(200 + (area_empty(r) ? 0 : 6 * (i64)(r.x1 - r.x0) * (r.y1 - r.y0)))) return;
    for (int y = r.y0; y < r.y1; y++) for (int x = r.x0; x < r.x1; x++) {
        double px = x + .5 - a->x, py = y + .5 - a->y;
        double u = (px * (c->y - a->y) - py * (c->x - a->x)) / det, v = (py * (b->x - a->x) - px * (b->y - a->y)) / det;
        u32 *d = &to->px[(size_t)(y - to->y) * (size_t)to->w + (size_t)(x - to->x)];
        bool inside = u >= 0 && v >= 0 && u + v <= 1;
        if (!inside && (*d || u < -slack || v < -slack || u + v > 1 + slack)) continue;
        u = CLAMP(u, 0, 1);
        v = CLAMP(v, 0, 1 - u);
        double q[32];
        for (int i = 0; i < nc; i++) q[i] = a->c[i] + u * (b->c[i] - a->c[i]) + v * (c->c[i] - a->c[i]);
        *d = ink(k, q);
    }
}
typedef struct { const u8 *p; size_t n, at; } BitIn;
static double mesh_bits(BitIn *b, int n, double lo, double hi) {
    u64 v = 0;
    for (int i = 0; i < n; i++, b->at++) v = v << 1 | (b->at / 8 < b->n ? b->p[b->at / 8] >> (7 - b->at % 8) & 1 : 0);
    return lo + (double)v * (hi - lo) / (double)((1ull << n) - 1);
}
static void patch(Canvas *to, const Inks *k, int nc, double (*g)[2], double (*col)[32]) { // 16 points in rows of 4, and 4 corners
    enum { STEPS = 10 };
    Corner row[2][STEPS + 1];
    for (int i = 0; i <= STEPS; i++) {
        double u = (double)i / STEPS, bu[4] = {(1 - u) * (1 - u) * (1 - u), 3 * u * (1 - u) * (1 - u), 3 * u * u * (1 - u), u * u * u};
        for (int j = 0; j <= STEPS; j++) {
            double v = (double)j / STEPS, bv[4] = {(1 - v) * (1 - v) * (1 - v), 3 * v * (1 - v) * (1 - v), 3 * v * v * (1 - v), v * v * v};
            Corner *c = &row[i & 1][j];
            c->x = c->y = 0;
            for (int a = 0; a < 4; a++) for (int b = 0; b < 4; b++) c->x += bu[a] * bv[b] * g[4 * a + b][0], c->y += bu[a] * bv[b] * g[4 * a + b][1];
            for (int q = 0; q < nc; q++) c->c[q] = (1 - u) * ((1 - v) * col[0][q] + v * col[1][q]) + u * ((1 - v) * col[3][q] + v * col[2][q]);
        }
        if (i) for (int j = 0; j < STEPS; j++) {
            triangle(to, k, nc, &row[0][j], &row[0][j + 1], &row[1][j]);
            triangle(to, k, nc, &row[1][j], &row[1][j + 1], &row[0][j + 1]);
        }
    }
}
static void mesh(Pdf *p, const Obj *sh, int type, Mat m, const Inks *k, Canvas *to) {
    double dec[4 + 64];
    int bc = pdf_int(pdf_get(p, sh, "BitsPerCoordinate"), 0), bk = pdf_int(pdf_get(p, sh, "BitsPerComponent"), 0), bf = pdf_int(pdf_get(p, sh, "BitsPerFlag"), 0);
    int nd = pdf_nums(p, pdf_get(p, sh, "Decode"), dec, 68), nc = k->fn ? 1 : k->cs->n, across = pdf_int(pdf_get(p, sh, "VerticesPerRow"), 0);
    if (bc < 1 || bc > 32 || bk < 1 || bk > 16 || bf < 0 || bf > 8 || nd < 4 + 2 * nc || nc > 32 || nc < 1) return;
    Buf b = {0};
    pdf_stream(p, sh, &b, NULL, NULL);
    BitIn in = {(const u8 *)b.p, b.n, 0};
    #define POINT(q) do { (q)[0] = mesh_bits(&in, bc, dec[0], dec[1]); (q)[1] = mesh_bits(&in, bc, dec[2], dec[3]); mat_apply(&m, &(q)[0], &(q)[1]); } while (0)
    #define COLOR(q) do { for (int i_ = 0; i_ < nc; i_++) (q)[i_] = mesh_bits(&in, bk, dec[4 + 2 * i_], dec[5 + 2 * i_]); } while (0)
    if (type == 4 || type == 5) {
        Vec(Corner) v = {0};
        int have = 0;
        Corner t[3];
        while (in.at + (size_t)(bc * 2 + bk * nc) <= 8 * in.n && v.n < 1 << 20 && work(200)) {
            Corner c = {0};
            int flag = type == 4 ? (int)mesh_bits(&in, bf, 0, (1 << bf) - 1) & 3 : 0;
            double xy[2];
            POINT(xy);
            c.x = xy[0];
            c.y = xy[1];
            COLOR(c.c);
            in.at = (in.at + 7) & ~(size_t)7;
            if (type == 5) { vec_push(&v, c); continue; }
            if (flag == 0 || have < 3) { if (have >= 3) have = 0; t[have++] = c; }
            else { if (flag == 1) t[0] = t[1]; t[1] = t[2]; t[2] = c; }
            if (have == 3) triangle(to, k, nc, &t[0], &t[1], &t[2]);
        }
        if (type == 5 && across > 1) for (int i = across; i < v.n; i++) {
            if (i % across == 0) continue;
            triangle(to, k, nc, &v.v[i - across - 1], &v.v[i - across], &v.v[i - 1]);
            triangle(to, k, nc, &v.v[i - across], &v.v[i - 1], &v.v[i]);
        }
        vec_free(&v);
    } else {
        // Twelve points around the edge, for type 7 four more inside; shared edges are not repeated
        double q[16][2] = {0}, col[4][32] = {0};
        while (in.at + (size_t)bf < 8 * in.n && work(500)) {
            int flag = (int)mesh_bits(&in, bf, 0, (1 << bf) - 1) & 3, from = 0;
            if (flag) {
                double e[4][2], c[2][32];
                for (int i = 0; i < 4; i++) memcpy(e[i], q[(flag * 3 + i) % 12], sizeof e[i]);
                memcpy(c[0], col[flag], sizeof c[0]);
                memcpy(c[1], col[(flag + 1) % 4], sizeof c[1]);
                memcpy(q, e, sizeof e);
                memcpy(col, c, sizeof c);
                from = 4;
            }
            for (int i = from; i < (type == 7 ? 16 : 12); i++) POINT(q[i]);
            for (int i = from / 2; i < 4; i++) COLOR(col[i]);
            in.at = (in.at + 7) & ~(size_t)7;
            if (in.at > 8 * in.n) break;
            static const u8 place[16] = {0, 1, 2, 3, 7, 11, 15, 14, 13, 12, 8, 4, 5, 6, 10, 9}; // around the edge, then inside
            double g[16][2];
            for (int i = 0; i < 16; i++) memcpy(g[place[i]], q[i], sizeof q[i]);
            if (type == 6) for (int a = 0; a < 2; a++) { // the inner points follow from the edge
                #define G(r, c) g[4 * (r) + (c)][a]
                G(1, 1) = (-4 * G(0, 0) + 6 * (G(0, 1) + G(1, 0)) - 2 * (G(0, 3) + G(3, 0)) + 3 * (G(3, 1) + G(1, 3)) - G(3, 3)) / 9;
                G(1, 2) = (-4 * G(0, 3) + 6 * (G(0, 2) + G(1, 3)) - 2 * (G(0, 0) + G(3, 3)) + 3 * (G(3, 2) + G(1, 0)) - G(3, 0)) / 9;
                G(2, 1) = (-4 * G(3, 0) + 6 * (G(3, 1) + G(2, 0)) - 2 * (G(3, 3) + G(0, 0)) + 3 * (G(0, 1) + G(2, 3)) - G(0, 3)) / 9;
                G(2, 2) = (-4 * G(3, 3) + 6 * (G(3, 2) + G(2, 3)) - 2 * (G(3, 0) + G(0, 3)) + 3 * (G(0, 2) + G(2, 0)) - G(0, 0)) / 9;
                #undef G
            }
            patch(to, k, nc, g, col);
        }
    }
    #undef POINT
    #undef COLOR
    buf_free(&b);
}
void pdf_shading(Pdf *p, const Obj *sh, Mat m, const Obj *res, Canvas *to, const Paint *paint, bool as_pattern, i64 *pixels) {
    int type = pdf_int(pdf_get(p, sh, "ShadingType"), 0);
    const Obj *fo = pdf_raw(sh, "Function"), *back = pdf_get(p, sh, "Background");
    Inks k = {cs_open(p, pdf_raw(sh, "ColorSpace"), res, 0), fo ? fn_open(p, fo, 0) : NULL};
    if (k.cs->kind == CS_PATTERN || (fo && !k.fn)) return;
    Paint paint2 = *paint;
    Clip clip = clip_copy(paint->clip);
    double b[4], v[32] = {0};
    if (pdf_nums(p, pdf_get(p, sh, "BBox"), b, 4) == 4) {
        Path box = {0};
        path_rect(&box, b[0], b[1], b[2] - b[0], b[3] - b[1]);
        Clip in = clip_path(&clip, &box, m, false);
        path_free(&box);
        clip_free(&clip);
        clip = in;
    }
    paint2.clip = &clip;
    Area area = area_and(clip.box, canvas_area(to));
    if (area_empty(area)) { clip_free(&clip); return; }
    if (as_pattern && back->kind == O_ARRAY) {
        pdf_nums(p, back, v, 32);
        paint2.color = cs_color(k.cs, v) | (u32)(CLAMP(paint->alpha, 0, 1) * 255 + .5f) << 24;
        canvas_area_fill(to, area, &paint2);
    }
    if (type == 1) {
        ByPlace f = {.inks = k, .domain = {0, 1, 0, 1}};
        pdf_nums(p, pdf_get(p, sh, "Domain"), f.domain, 4);
        if (k.fn && mat_inv(mat_mul(pdf_mat(p, pdf_get(p, sh, "Matrix")), m), &f.inv)) {
            paint2.shade = place_shade;
            paint2.ctx = &f;
            canvas_area_fill(to, area, &paint2);
        }
    } else if (type == 2 || type == 3) {
        Gradient g = {.radial = type == 3, .stop0 = true, .stop1 = true};
        double c[6], t[2] = {0, 1};
        int need = type == 2 ? 4 : 6;
        const Obj *ext = pdf_get(p, sh, "Extend");
        pdf_nums(p, pdf_get(p, sh, "Domain"), t, 2);
        if (pdf_nums(p, pdf_get(p, sh, "Coords"), c, 6) >= need && k.fn && mat_inv(m, &g.inv)) {
            if (type == 2) g.x0 = c[0], g.y0 = c[1], g.x1 = c[2], g.y1 = c[3];
            else g.x0 = c[0], g.y0 = c[1], g.r0 = c[2], g.x1 = c[3], g.y1 = c[4], g.r1 = c[5];
            g.stop0 = !is_true(pdf_item(p, ext, 0));
            g.stop1 = !is_true(pdf_item(p, ext, 1));
            for (int i = 0; i < 256; i++) { double at = t[0] + (t[1] - t[0]) * i / 255; g.colors[i] = ink(&k, &at); }
            paint2.shade = gradient_shade;
            paint2.ctx = &g;
            canvas_area_fill(to, area, &paint2);
        }
    } else if (type >= 4 && type <= 7 && sh->kind == O_STREAM && (*pixels -= (i64)(area.x1 - area.x0) * (area.y1 - area.y0)) >= 0) {
        Canvas layer = canvas_new(area);
        mesh(p, sh, type, m, &k, &layer);
        canvas_layer(to, &layer, &paint2);
        canvas_free(&layer);
    }
    clip_free(&clip);
}
