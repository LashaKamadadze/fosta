// Outlines: TrueType with variations, and PostScript (CFF, CFF2).
#include "font/font_i.h"
#include <math.h>

enum { MAX_POINTS = 20000, MAX_PARTS = 600, MAX_WORK = 1 << 24 }; // real glyphs stay far below

void outline_free(Outline *o) { vec_free(&o->pts); vec_free(&o->ends); }

// ── Variations of points ────────────────────────────────────────
static u32 packed_points(Tab d, u32 at, int *count, u16 **out) {
    int n = t8(d, at++);
    if (n & 0x80) n = (n & 0x7F) << 8 | t8(d, at++);
    *count = n;
    *out = NULL;
    if (!n) return at;
    u16 *p = *out = xcalloc((size_t)n, sizeof *p);
    int i = 0, v = 0;
    while (i < n && at < d.n) {
        int c = t8(d, at++), run = (c & 0x7F) + 1;
        for (int k = 0; k < run && i < n; k++) {
            if (c & 0x80) v += t16(d, at), at += 2; else v += t8(d, at++);
            p[i++] = (u16)v;
        }
    }
    return at;
}
static u32 packed_deltas(Tab d, u32 at, int n, float *out) {
    int i = 0;
    while (i < n && at < d.n) {
        int c = t8(d, at++), run = (c & 0x3F) + 1;
        for (int k = 0; k < run && i < n; k++) {
            if (c & 0x80) out[i++] = 0;
            else if (c & 0x40) out[i++] = ts16(d, at), at += 2;
            else out[i++] = (i8)t8(d, at++);
        }
    }
    return at;
}
static float iup(float v, float a, float b, float da, float db) {
    if (a > b) { float t = a; a = b; b = t; t = da; da = db; db = t; }
    if (a == b) return da == db ? da : 0;
    if (v <= a) return da;
    if (v >= b) return db;
    return da + (db - da) * (v - a) / (b - a);
}
static float tuple_scalar(Tab peak, u32 pa, Tab d, u32 inter, const Coord *c, int axes) { // inter 0: none given
    float s = 1;
    for (int a = 0; a < axes; a++) {
        float p = tf2(peak, pa + 2 * (u32)a), v = c->at[a];
        if (p == 0 || p == v) continue;
        if (v == 0) return 0;
        if (!inter) {
            if (v < MIN(0, p) || v > MAX(0, p)) return 0;
            s *= v / p;
        } else {
            float lo = tf2(d, inter + 2 * (u32)a), hi = tf2(d, inter + 2 * (u32)(axes + a));
            if (lo > p || p > hi || (lo < 0 && hi > 0)) continue;
            if (v <= lo || v >= hi) return 0;
            s *= v < p ? (v - lo) / (p - lo) : (hi - v) / (hi - p);
        }
    }
    return s;
}
// Moves the np points of a glyph (the last four are its metrics) to where
// they belong at these coordinates.
static void apply_gvar(Face *f, int glyph, const Coord *c, Pt *pts, int np, const int *ends, int ne, int *work) {
    Tab g = f->gvar;
    int axes = t16(g, 4);
    if (!g.n || glyph >= t16(g, 12) || axes != c->n) return;
    u32 shared = t32(g, 8), arr = t32(g, 16), o0, o1;
    if (t16(g, 14) & 1) o0 = t32(g, 20 + 4 * (u32)glyph), o1 = t32(g, 24 + 4 * (u32)glyph);
    else o0 = 2u * t16(g, 20 + 2 * (u32)glyph), o1 = 2u * t16(g, 22 + 2 * (u32)glyph);
    if (o1 <= o0 || arr >= g.n || o1 > g.n - arr) return;
    Tab d = {g.p + arr + o0, o1 - o0};
    int tuples = t16(d, 0), nshared = 0;
    u32 at = t16(d, 2), hdr = 4;
    u16 *spts = NULL;
    if (tuples & 0x8000) at = packed_points(d, at, &nshared, &spts);
    tuples &= 0xFFF;
    if ((i64)tuples * np > *work) tuples = 0;
    *work -= tuples * np;
    float *dx = xcalloc((size_t)np * 4, sizeof *dx), *dy = dx + np, *ax = dy + np, *ay = ax + np;
    bool *hit = xmalloc((size_t)np);
    for (int t = 0; t < tuples && hdr < d.n; t++) {
        u32 size = t16(d, hdr), idx = t16(d, hdr + 2), pa = hdr + 4, data = at;
        Tab peak = d;
        hdr += 4;
        at += size;
        if (idx & 0x8000) hdr += 2 * (u32)axes;
        else peak = g, pa = shared + 2 * (idx & 0xFFF) * (u32)axes;
        u32 inter = idx & 0x4000 ? hdr : 0;
        if (inter) hdr += 4 * (u32)axes;
        float scalar = tuple_scalar(peak, pa, d, inter, c, axes);
        if (scalar == 0) continue;
        int n = nshared;
        u16 *pp = spts, *own = NULL;
        if (idx & 0x2000) { data = packed_points(d, data, &n, &own); pp = own; }
        int m = n ? n : np;
        float *r = xcalloc((size_t)m * 2, sizeof *r);
        data = packed_deltas(d, data, m, r);
        packed_deltas(d, data, m, r + m);
        memset(dx, 0, (size_t)np * 2 * sizeof *dx);
        memset(hit, n ? 0 : 1, (size_t)np);
        for (int i = 0; i < m; i++) {
            int k = n ? pp[i] : i;
            if (k < np) dx[k] = r[i], dy[k] = r[m + i], hit[k] = true;
        }
        if (n) for (int e = 0, first = 0; e < ne; first = ends[e++] + 1) { // points nobody moved go with their neighbours
            int last = ends[e], any = -1;
            for (int i = first; i <= last; i++) if (hit[i]) { any = i; break; }
            if (any < 0) continue;
            int prev = any, len = last - first + 1;
            for (int k = 1; k <= len; k++) {
                int i = first + (any - first + k) % len;
                if (!hit[i]) continue;
                for (int j = prev == last ? first : prev + 1; j != i; j = j == last ? first : j + 1) {
                    dx[j] = prev == i ? dx[i] : iup(pts[j].x, pts[prev].x, pts[i].x, dx[prev], dx[i]);
                    dy[j] = prev == i ? dy[i] : iup(pts[j].y, pts[prev].y, pts[i].y, dy[prev], dy[i]);
                }
                prev = i;
            }
        }
        for (int i = 0; i < np; i++) ax[i] += dx[i] * scalar, ay[i] += dy[i] * scalar;
        free(r);
        free(own);
    }
    for (int i = 0; i < np; i++) pts[i].x += ax[i], pts[i].y += ay[i];
    free(dx); free(hit); free(spts);
}

// ── TrueType ────────────────────────────────────────────────────
typedef struct { Face *f; const Coord *c; Outline *o; int parts, work; } Gl;

static float hm_advance(Face *f, int g) { return f->nhm > 0 ? t16(f->hmtx, 4 * (u32)MIN(g, f->nhm - 1)) : (float)f->units; }
static void glyf_simple(Gl *q, int g, Tab t, int nc, float *adv) {
    int np = nc ? t16(t, 10 + 2 * (u32)(nc - 1)) + 1 : 0;
    if (np > MAX_POINTS - q->o->pts.n) return;
    Pt *p = xcalloc((size_t)np + 4, sizeof *p);
    int *ends = xcalloc((size_t)nc + 1, sizeof *ends);
    u8 *fl = xcalloc((size_t)np + 1, 1);
    bool good = true;
    for (int i = 0; i < nc; i++) {
        ends[i] = t16(t, 10 + 2 * (u32)i);
        if (ends[i] >= np || (i && ends[i] <= ends[i - 1])) good = false;
    }
    if (good && np) {
        u32 at = 10 + 2 * (u32)nc;
        at += 2 + t16(t, at);
        for (int i = 0; i < np && at < t.n;) {
            u8 v = t8(t, at++);
            int rep = v & 8 ? t8(t, at++) : 0;
            do fl[i++] = v; while (rep-- > 0 && i < np);
        }
        int x = 0, y = 0;
        for (int i = 0; i < np; i++) {
            if (fl[i] & 2) { int v = t8(t, at++); x += fl[i] & 16 ? v : -v; }
            else if (!(fl[i] & 16)) x += ts16(t, at), at += 2;
            p[i] = (Pt){.x = (float)x, .on = fl[i] & 1};
        }
        for (int i = 0; i < np; i++) {
            if (fl[i] & 4) { int v = t8(t, at++); y += fl[i] & 32 ? v : -v; }
            else if (!(fl[i] & 32)) y += ts16(t, at), at += 2;
            p[i].y = (float)y;
        }
    }
    p[np + 1].x = hm_advance(q->f, g);
    if (q->c->n && good) {
        apply_gvar(q->f, g, q->c, p, np + 4, ends, nc, &q->work);
        if (adv) *adv = p[np + 1].x - p[np].x;
    }
    if (good) {
        int base = q->o->pts.n;
        for (int i = 0; i < np; i++) vec_push(&q->o->pts, p[i]);
        for (int i = 0; i < nc; i++) vec_push(&q->o->ends, base + ends[i]);
    }
    free(p); free(ends); free(fl);
}
static u32 part_size(int flags) { return 4 + (flags & 1 ? 4u : 2u) + (flags & 8 ? 2u : flags & 64 ? 4u : flags & 128 ? 8u : 0); }
static void glyf_outline(Gl *q, int g, float *adv, int depth) {
    Face *f = q->f;
    if (adv) *adv = hm_advance(f, g);
    if (g < 0 || g >= f->nglyphs || depth > 6) return;
    u32 a, b;
    if (f->loca_long) a = t32(f->loca, 4 * (u32)g), b = t32(f->loca, 4 * (u32)g + 4);
    else a = 2u * t16(f->loca, 2 * (u32)g), b = 2u * t16(f->loca, 2 * (u32)g + 2);
    Tab t = {0};
    if (b > a && b <= f->glyf.n) t = (Tab){f->glyf.p + a, b - a};
    int nc = t.n ? ts16(t, 0) : 0;
    if (nc >= 0) { glyf_simple(q, g, t, nc, adv); return; }
    // Made of other glyphs: their offsets vary like points do
    int n = 0, flags;
    u32 at = 10;
    do flags = t16(t, at), at += part_size(flags), n++; while ((flags & 32) && at < t.n && n < MAX_PARTS);
    Pt *off = xcalloc((size_t)n + 4, sizeof *off);
    at = 10;
    for (int i = 0; i < n; i++) {
        flags = t16(t, at);
        if (flags & 1) off[i].x = ts16(t, at + 4), off[i].y = ts16(t, at + 6);
        else off[i].x = (i8)t8(t, at + 4), off[i].y = (i8)t8(t, at + 5);
        at += part_size(flags);
    }
    if (q->c->n) {
        off[n + 1].x = hm_advance(f, g);
        apply_gvar(f, g, q->c, off, n + 4, NULL, 0, &q->work);
        if (adv) *adv = off[n + 1].x - off[n].x;
    }
    int start = q->o->pts.n;
    at = 10;
    for (int k = 0; k < n && ++q->parts < MAX_PARTS; k++) {
        flags = t16(t, at);
        u32 m_at = at + (flags & 1 ? 8 : 6);
        float m[4] = {1, 0, 0, 1}, dx = off[k].x, dy = off[k].y;
        if (flags & 8) m[0] = m[3] = tf2(t, m_at);
        else if (flags & 64) m[0] = tf2(t, m_at), m[3] = tf2(t, m_at + 2);
        else if (flags & 128) for (u32 i = 0; i < 4; i++) m[i] = tf2(t, m_at + 2 * i);
        if (flags & 0x800) dx *= hypotf(m[0], m[1]), dy *= hypotf(m[2], m[3]);
        int from = q->o->pts.n;
        glyf_outline(q, t16(t, at + 2), NULL, depth + 1);
        for (int i = from; i < q->o->pts.n; i++) {
            Pt *p = &q->o->pts.v[i];
            float x = p->x, y = p->y;
            p->x = x * m[0] + y * m[2];
            p->y = x * m[1] + y * m[3];
        }
        if (!(flags & 2)) { // point to point
            int pa = start + (flags & 1 ? t16(t, at + 4) : t8(t, at + 4)), pb = from + (flags & 1 ? t16(t, at + 6) : t8(t, at + 5));
            dx = dy = 0;
            if (pa < from && pb < q->o->pts.n) dx = q->o->pts.v[pa].x - q->o->pts.v[pb].x, dy = q->o->pts.v[pa].y - q->o->pts.v[pb].y;
        }
        for (int i = from; i < q->o->pts.n; i++) q->o->pts.v[i].x += dx, q->o->pts.v[i].y += dy;
        at += part_size(flags);
    }
    free(off);
}

// ── PostScript: the Type 2 charstring machine ───────────────────
typedef struct {
    Face *f;
    const Coord *c;
    Outline *o;
    double st[520];
    int n, hints, depth, steps;
    double x, y;
    bool open, done;
    CffIndex subrs;
    int vsindex, nscalar; // -1: not looked up yet
    float scalar[64];
} Cs;

static void cs_add(Cs *c, double dx, double dy, u8 on) {
    c->x += dx; c->y += dy;
    if (c->open && c->o->pts.n < MAX_POINTS) vec_push(&c->o->pts, ((Pt){(float)c->x, (float)c->y, on}));
}
static void cs_curve(Cs *c, double a, double b, double d, double e, double g, double h) {
    cs_add(c, a, b, 2); cs_add(c, d, e, 2); cs_add(c, g, h, 1);
}
static void cs_close(Cs *c) {
    int first = c->o->ends.n ? c->o->ends.v[c->o->ends.n - 1] + 1 : 0, last = c->o->pts.n - 1;
    if (!c->open) return;
    c->open = false;
    if (last < first) return;
    Pt a = c->o->pts.v[first], b = c->o->pts.v[last];
    if (last > first && b.on == 1 && a.x == b.x && a.y == b.y) c->o->pts.n--, last--; // it closes by itself
    vec_push(&c->o->ends, last);
}
static void cs_move(Cs *c, double dx, double dy) {
    cs_close(c);
    c->open = true;
    cs_add(c, dx, dy, 1);
}
static void cs_run(Cs *c, Tab p) {
    if (++c->depth > 12) { c->depth--; return; }
    double *s = c->st;
    for (u32 i = 0; i < p.n && !c->done && ++c->steps < 200000;) {
        int b = t8(p, i++), n = c->n;
#define PUSH(v) do { if (c->n < 513) s[c->n++] = (v); } while (0)
        if (b == 28) { PUSH(ts16(p, i)); i += 2; continue; }
        if (b >= 32 && b <= 246) { PUSH(b - 139); continue; }
        if (b >= 247 && b <= 250) { PUSH((b - 247) * 256 + t8(p, i) + 108); i++; continue; }
        if (b >= 251 && b <= 254) { PUSH(-(b - 251) * 256 - t8(p, i) - 108); i++; continue; }
        if (b == 255) { PUSH((i32)t32(p, i) / 65536.0); i += 4; continue; }
#undef PUSH
        int k = 0;
        switch (b) {
        case 1: case 3: case 18: case 23: c->hints += n / 2; break;
        case 19: case 20: c->hints += n / 2; i += (u32)(c->hints + 7) / 8; break;
        case 21: if (n >= 2) cs_move(c, s[n - 2], s[n - 1]); break;
        case 22: if (n >= 1) cs_move(c, s[n - 1], 0); break;
        case 4: if (n >= 1) cs_move(c, 0, s[n - 1]); break;
        case 5: for (; k + 1 < n; k += 2) cs_add(c, s[k], s[k + 1], 1); break;
        case 6: case 7: for (bool h = b == 6; k < n; k++, h = !h) cs_add(c, h ? s[k] : 0, h ? 0 : s[k], 1); break;
        case 8: for (; k + 5 < n; k += 6) cs_curve(c, s[k], s[k + 1], s[k + 2], s[k + 3], s[k + 4], s[k + 5]); break;
        case 24: for (; k + 7 < n; k += 6) cs_curve(c, s[k], s[k + 1], s[k + 2], s[k + 3], s[k + 4], s[k + 5]);
            if (k + 1 < n) cs_add(c, s[k], s[k + 1], 1);
            break;
        case 25: for (; k + 7 < n; k += 2) cs_add(c, s[k], s[k + 1], 1);
            if (k + 5 < n) cs_curve(c, s[k], s[k + 1], s[k + 2], s[k + 3], s[k + 4], s[k + 5]);
            break;
        case 26: { double d = 0; if (n & 1) d = s[k++];
            for (; k + 3 < n; k += 4, d = 0) cs_curve(c, d, s[k], s[k + 1], s[k + 2], 0, s[k + 3]);
            break; }
        case 27: { double d = 0; if (n & 1) d = s[k++];
            for (; k + 3 < n; k += 4, d = 0) cs_curve(c, s[k], d, s[k + 1], s[k + 2], s[k + 3], 0);
            break; }
        case 30: case 31: for (bool h = b == 31; k + 3 < n; k += 4, h = !h) {
                double e = n - k == 5 ? s[k + 4] : 0;
                if (h) cs_curve(c, s[k], 0, s[k + 1], s[k + 2], e, s[k + 3]);
                else cs_curve(c, 0, s[k], s[k + 1], s[k + 2], s[k + 3], e);
            }
            break;
        case 10: case 29: {
            if (!n) continue;
            CffIndex ix = b == 10 ? c->subrs : c->f->gsubrs;
            int bias = ix.count < 1240 ? 107 : ix.count < 33900 ? 1131 : 32768;
            double at = s[--c->n] + bias;
            if (at >= 0 && at < ix.count) cs_run(c, cff_item(c->f->cff, ix, (u32)at));
            continue; }
        case 11: c->depth--; return;
        case 14: c->done = true; break;
        case 15: if (n && s[n - 1] >= 0 && s[n - 1] < 65536) c->vsindex = (int)s[n - 1], c->nscalar = -1; break;
        case 16: { // blend: defaults, then the deltas of each, one per region
            if (!n) continue;
            if (c->nscalar < 0) store_scalars(c->f->vstore, c->c, (u32)c->vsindex, c->scalar, COUNT(c->scalar), &c->nscalar);
            double m = s[--c->n];
            int r = c->nscalar, args = c->n;
            if (m < 0 || m * (r + 1) > args) { c->n = 0; continue; }
            int vals = (int)m, base = args - vals * (r + 1);
            for (int v = 0; v < vals; v++)
                for (int q = 0; q < r; q++) s[base + v] += s[base + vals + v * r + q] * c->scalar[q];
            c->n = base + vals;
            continue; }
        case 12: {
            int e = t8(p, i++);
            if (e == 34 && n >= 7) { cs_curve(c, s[0], 0, s[1], s[2], s[3], 0); cs_curve(c, s[4], 0, s[5], -s[2], s[6], 0); }
            else if (e == 35 && n >= 12) { cs_curve(c, s[0], s[1], s[2], s[3], s[4], s[5]); cs_curve(c, s[6], s[7], s[8], s[9], s[10], s[11]); }
            else if (e == 36 && n >= 9) { cs_curve(c, s[0], s[1], s[2], s[3], s[4], 0); cs_curve(c, s[5], 0, s[6], s[7], s[8], -(s[1] + s[3] + s[7])); }
            else if (e == 37 && n >= 11) {
                double dx = s[0] + s[2] + s[4] + s[6] + s[8], dy = s[1] + s[3] + s[5] + s[7] + s[9];
                bool h = fabs(dx) > fabs(dy);
                cs_curve(c, s[0], s[1], s[2], s[3], s[4], s[5]);
                cs_curve(c, s[6], s[7], s[8], s[9], h ? s[10] : -dx, h ? -dy : s[10]);
            }
            break; }
        }
        c->n = 0;
    }
    c->depth--;
}
static u32 cff_font_of(Face *f, int g) {
    Tab sel = tsub(f->cff, f->fdselect);
    if (!f->fdselect) return 0;
    int fmt = t8(sel, 0);
    if (fmt == 0) return t8(sel, 1 + (u32)g);
    bool wide = fmt == 4;
    if (fmt != 3 && !wide) return 0;
    u32 lo = 0, hi = wide ? t32(sel, 1) : t16(sel, 1), step = wide ? 6 : 3, base = wide ? 5 : 3;
    hi = MIN(hi, sel.n / step);
    while (hi - lo > 1 && hi) {
        u32 mid = (lo + hi) / 2, first = wide ? t32(sel, base + step * mid) : t16(sel, base + step * mid);
        if (first <= (u32)g) lo = mid; else hi = mid;
    }
    return wide ? t16(sel, base + step * lo + 4) : t8(sel, base + step * lo + 2);
}
static void cff_outline(Face *f, int g, const Coord *c, Outline *o) {
    Tab dict;
    u32 end;
    if (f->fdarray.count) dict = cff_item(f->cff, f->fdarray, cff_font_of(f, g));
    else { // a single private dictionary, named by the top one
        u32 at = t8(f->cff, 2);
        cff_index(f->cff, at, &at, false);
        dict = cff_item(f->cff, cff_index(f->cff, at, &end, false), 0);
    }
    Cs *q = xmalloc(sizeof *q);
    *q = (Cs){.f = f, .c = c, .o = o, .nscalar = -1};
    double pr[2], v;
    if (cff_dict(dict, 18, pr, 2) == 2 && pr[0] > 0 && pr[1] > 0 && pr[1] < f->cff.n) {
        u32 at = (u32)pr[1];
        Tab priv = {f->cff.p + at, (u32)MIN(pr[0], (double)(f->cff.n - at))};
        if (cff_dict(priv, 19, &v, 1) && v > 0 && v < 4e9 - at) q->subrs = cff_index(f->cff, at + (u32)v, &end, f->is_cff2);
        if (f->is_cff2 && cff_dict(priv, 22, &v, 1) && v > 0 && v < 65536) q->vsindex = (int)v;
    }
    cs_run(q, cff_item(f->cff, f->charstrings, (u32)g));
    cs_close(q);
    free(q);
    if (f->cff_scale != 1) for (int i = 0; i < o->pts.n; i++) o->pts.v[i].x *= f->cff_scale, o->pts.v[i].y *= f->cff_scale;
}
void face_outline(Face *f, int g, int weight, Outline *o, float *adv) {
    const Coord *c = face_coord(f, weight);
    if (f->cff.n) {
        cff_outline(f, g, c, o);
        if (adv) *adv = hm_advance(f, g);
        return;
    }
    Gl q = {f, c, o, 0, MAX_WORK};
    glyf_outline(&q, g, adv, 0);
}
