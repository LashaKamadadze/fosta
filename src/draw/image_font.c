#include "draw/image_font.h"
#include "draw/image_priv.h"
#include <dirent.h>
#include <math.h>
#include <pthread.h>
#include <sys/stat.h>

// ── Bytes, always inside their bounds ───────────────────────────
typedef struct { const u8 *p; u32 n; } Tab;
static inline u32 g8(Tab t, u32 o) { return o < t.n ? t.p[o] : 0; }
static inline u32 g16(Tab t, u32 o) { return o + 2 <= t.n && o + 2 > o ? (u32)t.p[o] << 8 | t.p[o + 1] : 0; }
static inline int s16(Tab t, u32 o) { return (i16)g16(t, o); }
static inline u32 g32(Tab t, u32 o) { return g16(t, o) << 16 | g16(t, o + 2); }
static Tab cut(Tab t, u32 o, u32 n) { return o < t.n ? (Tab){t.p + o, MIN(n, t.n - o)} : (Tab){0}; }

typedef struct { u32 count, size, offsets, data; } Index; // a CFF INDEX
typedef struct { Tab name, code; } Char;                   // Type 1: a glyph
typedef struct { Tab subrs_in; Index subrs; double nominal, standard; Mat m; } Private;
struct OFont {
    enum { TRUETYPE, CFF, TYPE1 } kind;
    int glyphs, units;
    // TrueType, and whatever wraps a CFF table
    Tab glyf, loca, hmtx, cmap, post;
    int long_loca, metrics;
    u32 unicode, symbol, mac; // places of the character maps
    // CFF
    Tab cff;
    Index strings, chars, gsubrs;
    u32 charset, encoding, fdselect;
    bool cid;
    Private *priv;
    int privs;
    // Type 1
    char *plain; // decrypted
    Vec(Char) t1;
    Vec(Tab) subrs;
    Mat m;
    int code_glyph[256];
};

// ── Charstrings ─────────────────────────────────────────────────
typedef struct {
    const OFont *f;
    const Private *priv;
    Path *out;
    Mat m;
    double st[513], ps[32], x, y, width, flex[14], bearing;
    int n, pn, hints, flexing, budget, depth;
    bool open, ended, has_width;
} Cs;
static void cs_move(Cs *c, double dx, double dy) {
    c->x += dx;
    c->y += dy;
    if (c->flexing) {
        if (c->flexing <= 7) c->flex[2 * c->flexing - 2] = c->x, c->flex[2 * c->flexing - 1] = c->y;
        c->flexing++;
        return;
    }
    if (c->open) path_close(c->out);
    double x = c->x, y = c->y;
    mat_apply(&c->m, &x, &y);
    path_move(c->out, x, y);
    c->open = true;
}
static void cs_line(Cs *c, double dx, double dy) {
    double x = c->x += dx, y = c->y += dy;
    mat_apply(&c->m, &x, &y);
    path_line(c->out, x, y);
}
static void cs_curve(Cs *c, double a, double b, double d, double e, double g, double h) {
    double x1 = c->x + a, y1 = c->y + b, x2 = x1 + d, y2 = y1 + e, x = x2 + g, y = y2 + h;
    c->x = x;
    c->y = y;
    mat_apply(&c->m, &x1, &y1);
    mat_apply(&c->m, &x2, &y2);
    mat_apply(&c->m, &x, &y);
    path_curve(c->out, x1, y1, x2, y2, x, y);
}
static void cs_push(Cs *c, double v) { if (c->n < COUNT(c->st)) c->st[c->n++] = v; }
static Tab index_get(Tab t, Index ix, u32 i) {
    if (i >= ix.count) return (Tab){0};
    u32 a = 0, b = 0;
    for (u32 k = 0; k < ix.size; k++) a = a << 8 | g8(t, ix.offsets + i * ix.size + k), b = b << 8 | g8(t, ix.offsets + (i + 1) * ix.size + k);
    return b > a && ix.data + a >= a ? cut(t, ix.data + a, b - a) : (Tab){0};
}
static Index index_read(Tab t, u32 at, u32 *end) {
    Index ix = {.count = g16(t, at)};
    *end = at + 2;
    if (!ix.count) return ix;
    ix.size = g8(t, at + 2);
    ix.offsets = at + 3;
    if (ix.size < 1 || ix.size > 4 || ix.offsets + (ix.count + 1) * ix.size > t.n) return (Index){0};
    ix.data = ix.offsets + (ix.count + 1) * ix.size - 1;
    u32 last = 0;
    for (u32 k = 0; k < ix.size; k++) last = last << 8 | g8(t, ix.offsets + ix.count * ix.size + k);
    *end = last < t.n ? ix.data + last : t.n;
    return ix;
}
static void cs_run2(Cs *c, Tab p);
static void cs_run1(Cs *c, Tab p);
static void type2_flex(Cs *c, int op) {
    double *s = c->st, x0 = c->x, y0 = c->y;
    memset(s + c->n, 0, sizeof *s * (size_t)MAX(0, 13 - c->n));
    if (op == 35) { cs_curve(c, s[0], s[1], s[2], s[3], s[4], s[5]); cs_curve(c, s[6], s[7], s[8], s[9], s[10], s[11]); }
    else if (op == 34) { cs_curve(c, s[0], 0, s[1], s[2], s[3], 0); cs_curve(c, s[4], 0, s[5], -s[2], s[6], 0); }
    else if (op == 36) { cs_curve(c, s[0], s[1], s[2], s[3], s[4], 0); cs_curve(c, s[5], 0, s[6], s[7], s[8], y0 - (c->y + s[7])); }
    else {
        double dx = s[0] + s[2] + s[4] + s[6] + s[8], dy = s[1] + s[3] + s[5] + s[7] + s[9];
        cs_curve(c, s[0], s[1], s[2], s[3], s[4], s[5]);
        double x2 = c->x + s[6] + s[8], y2 = c->y + s[7] + s[9];
        if (fabs(dx) > fabs(dy)) cs_curve(c, s[6], s[7], s[8], s[9], s[10], y0 - y2);
        else cs_curve(c, s[6], s[7], s[8], s[9], x0 - x2, s[10]);
    }
}
static void accent(Cs *c, double asb, double adx, double ady, int base, int mark) { // two glyphs of the standard encoding in one
    int n;
    if (c->depth > 8) return;
    for (int k = 0; k < 2; k++) {
        const char *s = standard_name(k ? mark : base, &n);
        int g = s ? ofont_by_name(c->f, s, n) : -1;
        if (g < 0) continue;
        Cs d = {.f = c->f, .priv = c->priv, .out = c->out, .m = c->m, .budget = c->budget / 4, .depth = c->depth + 4};
        if (k) d.m = mat_mul((Mat){1, 0, 0, 1, adx + c->bearing - asb, ady}, c->m);
        if (c->f->kind == TYPE1) cs_run1(&d, c->f->t1.v[g].code);
        else cs_run2(&d, index_get(c->f->cff, c->f->chars, (u32)g));
        if (d.open) path_close(d.out);
    }
}
static void width_first(Cs *c, bool odd) { // the first operator may carry the width in front
    if (c->has_width) return;
    c->has_width = true;
    if (!odd || !c->n) return;
    c->width = c->priv->nominal + c->st[0];
    memmove(c->st, c->st + 1, (size_t)--c->n * sizeof *c->st);
}
static void cs_run2(Cs *c, Tab p) {
    if (++c->depth > 12) { c->depth--; return; }
    for (u32 i = 0; i < p.n && !c->ended && c->budget-- > 0;) {
        u32 b = p.p[i++];
        double *s = c->st;
        if (b >= 32 || b == 28) {
            if (b == 28) { cs_push(c, s16(p, i)); i += 2; }
            else if (b < 247) cs_push(c, (int)b - 139);
            else if (b < 251) cs_push(c, ((int)b - 247) * 256 + (int)g8(p, i++) + 108);
            else if (b < 255) cs_push(c, -((int)b - 251) * 256 - (int)g8(p, i++) - 108);
            else { cs_push(c, (i32)g32(p, i) / 65536.0); i += 4; }
            continue;
        }
        int k = 0, n = c->n;
        switch (b) {
        case 1: case 3: case 18: case 23: width_first(c, n & 1); c->hints += c->n / 2; c->n = 0; break;
        case 19: case 20:
            width_first(c, n & 1);
            c->hints += c->n / 2;
            c->n = 0;
            i += (u32)(c->hints + 7) / 8;
            break;
        case 21: width_first(c, n > 2); if (c->n >= 2) cs_move(c, s[c->n - 2], s[c->n - 1]); c->n = 0; break;
        case 22: width_first(c, n > 1); if (c->n) cs_move(c, s[c->n - 1], 0); c->n = 0; break;
        case 4: width_first(c, n > 1); if (c->n) cs_move(c, 0, s[c->n - 1]); c->n = 0; break;
        case 5: for (; k + 1 < n; k += 2) cs_line(c, s[k], s[k + 1]); c->n = 0; break;
        case 6: case 7: for (bool h = b == 6; k < n; k++, h = !h) cs_line(c, h ? s[k] : 0, h ? 0 : s[k]); c->n = 0; break;
        case 8: for (; k + 5 < n; k += 6) cs_curve(c, s[k], s[k + 1], s[k + 2], s[k + 3], s[k + 4], s[k + 5]); c->n = 0; break;
        case 24: for (; k + 7 < n; k += 6) cs_curve(c, s[k], s[k + 1], s[k + 2], s[k + 3], s[k + 4], s[k + 5]); if (k + 1 < n) cs_line(c, s[k], s[k + 1]); c->n = 0; break;
        case 25: for (; k + 7 < n; k += 2) cs_line(c, s[k], s[k + 1]); if (k + 5 < n) cs_curve(c, s[k], s[k + 1], s[k + 2], s[k + 3], s[k + 4], s[k + 5]); c->n = 0; break;
        case 26: case 27: {
            double first = n & 1 ? s[k++] : 0;
            for (; k + 3 < n; k += 4, first = 0) {
                if (b == 26) cs_curve(c, first, s[k], s[k + 1], s[k + 2], 0, s[k + 3]);
                else cs_curve(c, s[k], first, s[k + 1], s[k + 2], s[k + 3], 0);
            }
            c->n = 0;
            break; }
        case 30: case 31:
            for (bool h = b == 31; k + 3 < n; k += 4, h = !h) {
                double last = n - k == 5 ? s[k + 4] : 0;
                if (h) cs_curve(c, s[k], 0, s[k + 1], s[k + 2], last, s[k + 3]);
                else cs_curve(c, 0, s[k], s[k + 1], s[k + 2], s[k + 3], last);
            }
            c->n = 0;
            break;
        case 10: case 29: {
            if (!n) break;
            Index ix = b == 10 ? c->priv->subrs : c->f->gsubrs;
            int at = (int)s[--c->n] + (ix.count < 1240 ? 107 : ix.count < 33900 ? 1131 : 32768);
            if (at >= 0) cs_run2(c, index_get(c->f->cff, ix, (u32)at));
            break; }
        case 11: c->depth--; return;
        case 14:
            width_first(c, n == 1 || n == 5);
            if (c->n >= 4) accent(c, 0, s[c->n - 4], s[c->n - 3], (int)s[c->n - 2], (int)s[c->n - 1]);
            c->ended = true;
            break;
        case 12: {
            u32 op = g8(p, i++);
            if (op >= 34 && op <= 37) { type2_flex(c, (int)op); c->n = 0; }
            else if (op == 12 && n > 1) { s[n - 2] = s[n - 1] != 0 ? s[n - 2] / s[n - 1] : 0; c->n--; }
            else if (op == 10 && n > 1) { s[n - 2] += s[n - 1]; c->n--; }
            else if (op == 11 && n > 1) { s[n - 2] -= s[n - 1]; c->n--; }
            else if (op == 24 && n > 1) { s[n - 2] *= s[n - 1]; c->n--; }
            else if (op == 9 && n) s[n - 1] = fabs(s[n - 1]);
            else if (op == 14 && n) s[n - 1] = -s[n - 1];
            else if (op == 18 && n) c->n--;
            else if (op == 27 && n) cs_push(c, s[n - 1]);
            else if (op == 28 && n > 1) { double t = s[n - 1]; s[n - 1] = s[n - 2]; s[n - 2] = t; }
            break; }
        default: c->n = 0;
        }
    }
    c->depth--;
}
static void cs_run1(Cs *c, Tab p) {
    if (++c->depth > 12) { c->depth--; return; }
    for (u32 i = 0; i < p.n && !c->ended && c->budget-- > 0;) {
        u32 b = p.p[i++];
        double *s = c->st;
        int n = c->n;
        if (b >= 32) {
            if (b < 247) cs_push(c, (int)b - 139);
            else if (b < 251) cs_push(c, ((int)b - 247) * 256 + (int)g8(p, i++) + 108);
            else if (b < 255) cs_push(c, -((int)b - 251) * 256 - (int)g8(p, i++) - 108);
            else { cs_push(c, (i32)g32(p, i)); i += 4; }
            continue;
        }
        memset(s + n, 0, 6 * sizeof *s * (n + 6 <= COUNT(c->st)));
        bool clear = true;
        switch (b) {
        case 4: cs_move(c, 0, s[0]); break;
        case 5: cs_line(c, s[0], s[1]); break;
        case 6: cs_line(c, s[0], 0); break;
        case 7: cs_line(c, 0, s[0]); break;
        case 8: cs_curve(c, s[0], s[1], s[2], s[3], s[4], s[5]); break;
        case 9: if (c->open) path_close(c->out); c->open = false; break;
        case 10:
            clear = false;
            if (!n) break;
            c->n--;
            if (s[n - 1] >= 0 && s[n - 1] < c->f->subrs.n) cs_run1(c, c->f->subrs.v[(int)s[n - 1]]);
            break;
        case 11: c->depth--; return;
        case 13: c->x = c->bearing = s[0]; c->width = s[1]; break;
        case 14: c->ended = true; break;
        case 21: cs_move(c, s[0], s[1]); break;
        case 22: cs_move(c, s[0], 0); break;
        case 30: cs_curve(c, 0, s[0], s[1], s[2], s[3], 0); break;
        case 31: cs_curve(c, s[0], 0, s[1], s[2], 0, s[3]); break;
        case 12: {
            u32 op = g8(p, i++);
            if (op == 6) { accent(c, s[0], s[1], s[2], (int)s[3], (int)s[4]); c->ended = true; }
            else if (op == 7) { c->x = c->bearing = s[0]; c->y = s[1]; c->width = s[2]; }
            else if (op == 12) { clear = false; if (n > 1) { s[n - 2] = s[n - 1] != 0 ? s[n - 2] / s[n - 1] : 0; c->n--; } }
            else if (op == 16) {
                clear = false;
                if (n < 2) break;
                int which = (int)s[n - 1], args = CLAMP((int)CLAMP(s[n - 2], 0, 24), 0, n - 2);
                c->n = n - 2 - args;
                c->pn = 0;
                for (int k = args; k-- > 0;) c->ps[c->pn++] = s[c->n + k];
                if (which == 1) c->flexing = 1;
                else if (which == 0 && c->flexing) {
                    const double *q = c->flex;
                    bool whole = c->flexing >= 8;
                    c->flexing = 0;
                    if (whole) {
                        double x = q[12], y = q[13], v[12];
                        for (int k = 0; k < 6; k++) { v[2 * k] = q[2 * k + 2]; v[2 * k + 1] = q[2 * k + 3]; mat_apply(&c->m, &v[2 * k], &v[2 * k + 1]); }
                        path_curve(c->out, v[0], v[1], v[2], v[3], v[4], v[5]);
                        path_curve(c->out, v[6], v[7], v[8], v[9], v[10], v[11]);
                        c->x = x;
                        c->y = y;
                    }
                }
            } else if (op == 17) { clear = false; cs_push(c, c->pn ? c->ps[--c->pn] : 0); }
            break; }
        default: break;
        }
        if (clear) c->n = 0;
    }
    c->depth--;
}

// ── CFF ─────────────────────────────────────────────────────────
static int dict_get(Tab d, int want, double *out, int max) { // operands of an operator (12 x: 1200 + x); returns how many
    double st[48];
    int n = 0;
    for (u32 i = 0; i < d.n;) {
        u32 b = d.p[i++];
        if (b <= 21) {
            int op = b == 12 ? 1200 + (int)g8(d, i++) : (int)b;
            if (op == want) { n = MIN(n, max); memcpy(out, st, (size_t)n * sizeof *out); return n; }
            n = 0;
            continue;
        }
        double v = 0;
        if (b == 28) { v = s16(d, i); i += 2; }
        else if (b == 29) { v = (i32)g32(d, i); i += 4; }
        else if (b == 30) {
            char t[40];
            int k = 0;
            for (bool end = false; !end && i < d.n;) {
                u32 q = d.p[i++];
                for (int h = 4; h >= 0; h -= 4) {
                    u32 c = q >> h & 15;
                    if (c == 15) { end = true; break; }
                    if (k < 36) { t[k++] = "0123456789.EE -"[c]; if (c == 12) t[k++] = '-'; }
                }
            }
            t[k] = 0;
            v = strtod(t, NULL);
        }
        else if (b >= 32 && b < 247) v = (int)b - 139;
        else if (b >= 247 && b < 251) v = ((int)b - 247) * 256 + (int)g8(d, i++) + 108;
        else if (b >= 251 && b < 255) v = -((int)b - 251) * 256 - (int)g8(d, i++) - 108;
        if (n < COUNT(st)) st[n++] = v;
    }
    return 0;
}
static u32 dict_u32(Tab d, int want) { double v = 0; return dict_get(d, want, &v, 1) && v > 0 && v < 4e9 ? (u32)v : 0; }
static Private read_private(Tab cff, Tab dict, Mat m) {
    Private p = {.m = m};
    double v[2];
    if (dict_get(dict, 18, v, 2) < 2 || v[0] < 0 || v[1] < 0 || v[0] > cff.n || v[1] > cff.n) return p;
    Tab d = cut(cff, (u32)v[1], (u32)v[0]);
    u32 at = dict_u32(d, 19), end;
    if (at) p.subrs = index_read(cff, (u32)v[1] + at, &end);
    dict_get(d, 20, &p.standard, 1);
    dict_get(d, 21, &p.nominal, 1);
    return p;
}
static bool open_cff(OFont *f, Tab c) {
    u32 at = g8(c, 2), end;
    index_read(c, at, &end);
    Index tops = index_read(c, end, &end);
    f->strings = index_read(c, end, &end);
    f->gsubrs = index_read(c, end, &end);
    Tab top = index_get(c, tops, 0);
    u32 chars = dict_u32(top, 17);
    if (!chars) return false;
    f->chars = index_read(c, chars, &end);
    if (!f->chars.count) return false;
    f->kind = CFF;
    f->cff = c;
    f->glyphs = (int)f->chars.count;
    f->charset = dict_u32(top, 15);
    f->encoding = dict_u32(top, 16);
    double v[6];
    Mat m = {.001, 0, 0, .001, 0, 0};
    bool own = dict_get(top, 1207, v, 6) == 6;
    if (own) m = (Mat){v[0], v[1], v[2], v[3], v[4], v[5]};
    f->cid = dict_get(top, 1230, v, 3) == 3;
    if (!f->cid) {
        f->priv = xmalloc(sizeof *f->priv);
        f->priv[f->privs++] = read_private(c, top, m);
        return true;
    }
    f->fdselect = dict_u32(top, 1237);
    Index fds = index_read(c, dict_u32(top, 1236), &end);
    f->priv = xcalloc(MAX(fds.count, 1), sizeof *f->priv);
    f->privs = (int)MAX(fds.count, 1);
    f->priv[0].m = m;
    for (u32 i = 0; i < fds.count; i++) {
        Tab d = index_get(c, fds, i);
        Mat fm = m;
        if (dict_get(d, 1207, v, 6) == 6) { fm = (Mat){v[0], v[1], v[2], v[3], v[4], v[5]}; if (own) fm = mat_mul(fm, m); }
        f->priv[i] = read_private(c, d, fm);
    }
    return true;
}
static const Private *cff_private(const OFont *f, int g) {
    if (!f->cid || !f->fdselect) return f->priv;
    Tab c = f->cff;
    u32 at = f->fdselect, fd = 0;
    if (g8(c, at) == 0) fd = g8(c, at + 1 + (u32)g);
    else {
        u32 n = g16(c, at + 1), lo = 0, hi = n;
        while (lo < hi) { u32 mid = (lo + hi) / 2; if (g16(c, at + 3 + 3 * mid) <= (u32)g) lo = mid + 1; else hi = mid; }
        if (lo) fd = g8(c, at + 5 + 3 * (lo - 1));
    }
    return &f->priv[fd < (u32)f->privs ? fd : 0];
}
// Goes through the charset; stops at the glyph, or at the first glyph with that SID or CID. Returns the other one, or -1.
static int charset_walk(const OFont *f, int glyph, int sid) {
    work(f->glyphs / 4);
    Tab c = f->cff;
    if (f->charset <= 2) return glyph >= 0 ? glyph : sid < f->glyphs ? sid : -1;
    if (glyph == 0 || sid == 0) return 0;
    u32 at = f->charset, fmt = g8(c, at++);
    for (int g = 1; g < f->glyphs && at < c.n;) {
        int first = (int)g16(c, at), left = 0;
        at += 2;
        if (fmt == 1) left = (int)g8(c, at++);
        else if (fmt == 2) { left = (int)g16(c, at); at += 2; }
        if (glyph >= g && glyph <= g + left) return first + glyph - g;
        if (sid >= first && sid <= first + left) return g + sid - first < f->glyphs ? g + sid - first : -1;
        g += left + 1;
    }
    return -1;
}

// ── Type 1 ──────────────────────────────────────────────────────
static const char *find(const char *p, const char *end, const char *what) {
    return p && p < end ? memmem(p, (size_t)(end - p), what, strlen(what)) : NULL;
}
static bool blank(char c) { return c == ' ' || c == '\n' || c == '\r' || c == '\t' || c == '\f' || !c; }
static Tab word(const char **s, const char *end) { // the next word; a / starts one
    const char *p = *s;
    while (p < end && blank(*p)) p++;
    const char *w = p;
    if (p < end) p++;
    while (p < end && !blank(*p) && !strchr("/[]{}()", *p)) p++;
    *s = p;
    return (Tab){(const u8 *)w, (u32)(p - w)};
}
static int word_int(Tab w) {
    int v = 0;
    bool neg = w.n && w.p[0] == '-';
    for (u32 i = neg; i < w.n && i < 9; i++) { if (w.p[i] < '0' || w.p[i] > '9') return -1; v = v * 10 + w.p[i] - '0'; }
    return neg ? -v : v;
}
static size_t decrypt(u8 *p, size_t n, u32 key, int skip) { // in place; returns the new length
    for (size_t i = 0; i < n; i++) {
        u8 c = p[i];
        p[i] = (u8)(c ^ key >> 8);
        key = ((c + key) * 52845 + 22719) & 0xFFFF;
    }
    if (skip < 0 || (size_t)skip > n) return 0;
    memmove(p, p + skip, n - (size_t)skip);
    return n - (size_t)skip;
}
static bool open_type1(OFont *f, const u8 *p, size_t n) {
    Buf all = {0};
    if (p[0] == 0x80) { // in pieces, as on a PC
        for (size_t at = 0; at + 6 <= n && p[at] == 0x80 && p[at + 1] != 3;) {
            size_t len = p[at + 2] | (size_t)p[at + 3] << 8 | (size_t)p[at + 4] << 16 | (size_t)p[at + 5] << 24;
            len = MIN(len, n - at - 6);
            buf_add(&all, p + at + 6, len);
            at += 6 + len;
        }
    } else buf_add(&all, p, n);
    const char *end = all.p + all.n, *e = find(all.p, end, "eexec");
    if (!e) { buf_free(&all); return false; }
    const char *s = e + 5;
    while (s < end && blank(*s)) s++;
    // The secret part, in bytes or in hexadecimal
    size_t start = (size_t)(s - all.p), len = all.n - start;
    bool text = len >= 4;
    for (size_t i = 0; i < 4 && text; i++) text = hex_value(s[i]) >= 0;
    if (text) {
        size_t k = 0;
        int hi = -1;
        for (size_t i = 0; i < len; i++) {
            int d = hex_value(all.p[start + i]);
            if (d < 0) continue;
            if (hi < 0) hi = d;
            else { all.p[start + k++] = (char)(hi << 4 | d); hi = -1; }
        }
        len = k;
    }
    len = decrypt((u8 *)all.p + start, len, 55665, 4);
    f->plain = all.p;
    f->kind = TYPE1;
    const char *clear_end = e, *q = all.p + start;
    end = q + len;
    f->m = (Mat){.001, 0, 0, .001, 0, 0};
    const char *m = find(all.p, clear_end, "/FontMatrix");
    if (m && (m = memchr(m, '[', (size_t)(clear_end - m)))) {
        double v[6];
        char num[256], *a = num;
        snprintf(num, sizeof num, "%.*s", (int)MIN(clear_end - m - 1, 255), m + 1);
        int k = 0;
        for (; k < 6; k++) { char *b; v[k] = strtod(a, &b); if (a == b) break; a = b; }
        if (k == 6 && v[0] != 0) f->m = (Mat){v[0], v[1], v[2], v[3], v[4], v[5]};
    }
    int leniv = 4;
    const char *t = find(q, end, "/lenIV");
    if (t) { t += 6; leniv = word_int(word(&t, end)); }
    #define CODE(where, count) ({ /* a word like RD, one space, then the bytes */ \
        word(&where, end); \
        size_t len_ = (size_t)(count) < (size_t)(end - where) ? (size_t)(count) : 0; \
        u8 *b_ = (u8 *)where + 1; \
        where += 1 + len_; \
        if (where > end) where = end; \
        (Tab){b_, (u32)(leniv < 0 ? len_ : decrypt(b_, len_, 4330, leniv))}; })
    const char *chars = find(q, end, "/CharStrings");
    t = find(q, chars ? chars : end, "/Subrs");
    if (t) {
        t += 6;
        int count = word_int(word(&t, end));
        count = CLAMP(count, 0, 65535);
        for (int i = 0; i < count; i++) vec_push(&f->subrs, (Tab){0});
        while (t < end) {
            Tab w = word(&t, end);
            if (!w.n || w.p[0] == '/' || (w.n == 3 && !memcmp(w.p, "def", 3))) break;
            if (w.n == 2 && (!memcmp(w.p, "ND", 2) || !memcmp(w.p, "|-", 2))) break;
            if (w.n != 3 || memcmp(w.p, "dup", 3)) continue;
            int i = word_int(word(&t, end)), size = word_int(word(&t, end));
            if (size < 0 || t >= end) break;
            Tab code = CODE(t, size);
            if (i >= 0 && i < count) f->subrs.v[i] = code;
        }
    }
    if (chars) {
        t = chars + 12;
        while (t < end && *t != '/') { // its size, "dict dup begin"
            Tab w = word(&t, end);
            if (w.n == 5 && !memcmp(w.p, "begin", 5)) break;
        }
        while (t < end) {
            Tab w = word(&t, end);
            if (!w.n || (w.n == 3 && !memcmp(w.p, "end", 3))) break;
            if (w.p[0] != '/') continue;
            int size = word_int(word(&t, end));
            if (size < 0 || t >= end || f->t1.n > 65535) break;
            Tab code = CODE(t, size);
            vec_push(&f->t1, ((Char){{w.p + 1, w.n - 1}, code}));
        }
    }
    #undef CODE
    f->glyphs = f->t1.n;
    for (int i = 0; i < 256; i++) f->code_glyph[i] = -1;
    const char *enc = find(f->plain, clear_end, "/Encoding");
    if (enc) {
        enc += 9;
        Tab w = word(&enc, clear_end);
        if (w.n == 16 && !memcmp(w.p, "StandardEncoding", 16)) for (int i = 0; i < 256; i++) {
            int k;
            const char *name = standard_name(i, &k);
            if (name) f->code_glyph[i] = ofont_by_name(f, name, k);
        }
        else while (enc < clear_end) {
            w = word(&enc, clear_end);
            if (!w.n || (w.n == 3 && !memcmp(w.p, "def", 3)) || (w.n == 8 && !memcmp(w.p, "readonly", 8))) break;
            if (w.n != 3 || memcmp(w.p, "dup", 3)) continue;
            int code = word_int(word(&enc, clear_end));
            w = word(&enc, clear_end);
            if (code >= 0 && code < 256 && w.n > 1 && w.p[0] == '/') f->code_glyph[code] = ofont_by_name(f, (const char *)w.p + 1, (int)w.n - 1);
        }
    }
    return f->glyphs > 0;
}

// ── TrueType ────────────────────────────────────────────────────
static Tab sfnt_table(Tab f, u32 off, const char *tag) {
    u32 n = g16(f, off + 4);
    for (u32 i = 0; i < n; i++) {
        u32 e = off + 12 + 16 * i;
        if (e + 16 <= f.n && !memcmp(f.p + e, tag, 4)) return cut(f, g32(f, e + 8), g32(f, e + 12));
    }
    return (Tab){0};
}
static bool open_sfnt(OFont *f, Tab file, u32 off) {
    Tab head = sfnt_table(file, off, "head"), hhea = sfnt_table(file, off, "hhea"), maxp = sfnt_table(file, off, "maxp"), cff = sfnt_table(file, off, "CFF ");
    f->units = head.n >= 54 ? (int)g16(head, 18) : 1000;
    if (f->units < 16) f->units = 1000;
    f->hmtx = sfnt_table(file, off, "hmtx");
    f->metrics = (int)MIN(g16(hhea, 34), f->hmtx.n / 4);
    f->cmap = sfnt_table(file, off, "cmap");
    f->post = sfnt_table(file, off, "post");
    int best = 0;
    for (u32 i = 0, n = g16(f->cmap, 2); i < n; i++) {
        u32 plat = g16(f->cmap, 4 + 8 * i), enc = g16(f->cmap, 6 + 8 * i), at = g32(f->cmap, 8 + 8 * i);
        int rank = plat == 3 && enc == 10 ? 4 : plat == 0 && enc >= 4 && enc != 5 ? 3 : plat == 3 && enc == 1 ? 2 : plat == 0 && enc != 5 ? 1 : 0;
        if (at >= f->cmap.n) continue;
        if (rank > best) best = rank, f->unicode = at;
        if (plat == 3 && enc == 0) f->symbol = at;
        if (plat == 1 && enc == 0) f->mac = at;
    }
    if (cff.n) return open_cff(f, cff);
    f->kind = TRUETYPE;
    f->glyf = sfnt_table(file, off, "glyf");
    f->loca = sfnt_table(file, off, "loca");
    f->long_loca = (int)g16(head, 50);
    f->glyphs = (int)MIN(g16(maxp, 4), f->loca.n / (f->long_loca ? 4 : 2));
    return f->glyf.n && f->glyphs > 0;
}
static u32 cmap_look(Tab c, u32 at, u32 cp) {
    u32 fmt = g16(c, at);
    if (!at) return 0;
    if (fmt == 0) return cp < 256 ? g8(c, at + 6 + cp) : 0;
    if (fmt == 6) { u32 first = g16(c, at + 6); return cp >= first && cp - first < g16(c, at + 8) ? g16(c, at + 10 + 2 * (cp - first)) : 0; }
    if (fmt == 4) {
        if (cp > 0xFFFF) return 0;
        u32 n = g16(c, at + 6) / 2, lo = 0, hi = n;
        while (lo < hi) { u32 mid = (lo + hi) / 2; if (g16(c, at + 14 + 2 * mid) < cp) lo = mid + 1; else hi = mid; }
        if (lo >= n) return 0;
        u32 start = g16(c, at + 16 + 2 * n + 2 * lo), delta = g16(c, at + 16 + 4 * n + 2 * lo), ro = at + 16 + 6 * n + 2 * lo, range = g16(c, ro);
        if (cp < start) return 0;
        if (!range) return (cp + delta) & 0xFFFF;
        u32 g = g16(c, ro + range + 2 * (cp - start));
        return g ? (g + delta) & 0xFFFF : 0;
    }
    if (fmt == 12) {
        u32 lo = 0, hi = MIN(g32(c, at + 12), c.n / 12);
        while (lo < hi) { u32 mid = (lo + hi) / 2; if (g32(c, at + 20 + 12 * mid) < cp) lo = mid + 1; else hi = mid; }
        u32 e = at + 16 + 12 * lo;
        return lo < g32(c, at + 12) && cp >= g32(c, e) && cp <= g32(c, e + 4) ? g32(c, e + 8) + cp - g32(c, e) : 0;
    }
    return 0;
}
typedef struct { float x, y; bool on; } GPt;
static void contour(Path *out, const GPt *p, int n, Mat m) { // quadratic, with the points in between left out
    if (n < 2) return;
    double q[2], c[2] = {0}, start[2];
    int first = 0;
    while (first < n && !p[first].on) first++;
    if (first == n) { start[0] = (p[0].x + p[n - 1].x) / 2; start[1] = (p[0].y + p[n - 1].y) / 2; first = n - 1; }
    else start[0] = p[first].x, start[1] = p[first].y;
    mat_apply(&m, &start[0], &start[1]);
    path_move(out, start[0], start[1]);
    bool held = false;
    for (int i = 1; i <= n; i++) {
        GPt a = p[(first + i) % n];
        q[0] = a.x;
        q[1] = a.y;
        mat_apply(&m, &q[0], &q[1]);
        if (i == n && a.on) break;
        if (a.on) {
            if (held) path_quad(out, c[0], c[1], q[0], q[1]);
            else path_line(out, q[0], q[1]);
            held = false;
        } else {
            if (held) path_quad(out, c[0], c[1], (c[0] + q[0]) / 2, (c[1] + q[1]) / 2);
            c[0] = q[0];
            c[1] = q[1];
            held = true;
        }
    }
    if (held) path_quad(out, c[0], c[1], start[0], start[1]);
    path_close(out);
}
static void glyf_outline(const OFont *f, int g, Mat m, Path *out, int depth, int *budget) {
    if (g < 0 || g >= f->glyphs || depth > 6 || --*budget < 0) return;
    u32 a = f->long_loca ? g32(f->loca, 4 * (u32)g) : 2 * g16(f->loca, 2 * (u32)g), b = f->long_loca ? g32(f->loca, 4 * (u32)g + 4) : 2 * g16(f->loca, 2 * (u32)g + 2);
    if (b <= a) b = (u32)g + 1 < (u32)f->glyphs ? a : f->glyf.n;
    if (b <= a) return;
    Tab t = cut(f->glyf, a, b - a);
    int nc = s16(t, 0);
    if (nc < 0) {
        for (u32 at = 10, flags = 32; flags & 32 && at + 4 <= t.n;) {
            flags = g16(t, at);
            int sub = (int)g16(t, at + 2);
            at += 4;
            Mat s = MAT_ONE;
            double dx, dy;
            if (flags & 1) dx = s16(t, at), dy = s16(t, at + 2), at += 4;
            else dx = (i8)g8(t, at), dy = (i8)g8(t, at + 1), at += 2;
            if (flags & 2) s.e = dx, s.f = dy;
            #define F2(o) (s16(t, o) / 16384.0)
            if (flags & 8) { s.a = s.d = F2(at); at += 2; }
            else if (flags & 0x40) { s.a = F2(at); s.d = F2(at + 2); at += 4; }
            else if (flags & 0x80) { s.a = F2(at); s.b = F2(at + 2); s.c = F2(at + 4); s.d = F2(at + 6); at += 8; }
            #undef F2
            glyf_outline(f, sub, mat_mul(s, m), out, depth + 1, budget);
        }
        return;
    }
    int n = nc ? (int)g16(t, 10 + 2 * (u32)(nc - 1)) + 1 : 0;
    u32 at = 10 + 2 * (u32)nc;
    at += 2 + g16(t, at);
    if (!n || (u32)n > t.n * 256u || at >= t.n || !work(200 + 25 * n)) return;
    u8 *flag = xmalloc((size_t)n);
    GPt *p = xmalloc((size_t)n * sizeof *p);
    for (int i = 0; i < n;) {
        u32 v = g8(t, at++), rep = v & 8 ? g8(t, at++) : 0;
        for (rep++; rep-- && i < n;) flag[i++] = (u8)v;
    }
    for (int axis = 0, v = 0; axis < 2; axis++, v = 0) for (int i = 0; i < n; i++) {
        u32 small = axis ? 4 : 2, same = axis ? 32 : 16;
        if (flag[i] & small) { int d = (int)g8(t, at++); v += flag[i] & same ? d : -d; }
        else if (!(flag[i] & same)) { v += s16(t, at); at += 2; }
        if (axis) p[i].y = (float)v;
        else p[i].x = (float)v;
        p[i].on = flag[i] & 1;
    }
    for (int i = 0, from = 0; i < nc; i++) {
        int end = MIN((int)g16(t, 10 + 2 * (u32)i) + 1, n);
        if (end > from) contour(out, p + from, end - from, m);
        from = MAX(from, end);
    }
    free(flag);
    free(p);
}

// ── What others see ─────────────────────────────────────────────
OFont *ofont_open(const u8 *p, size_t n) {
    if (n < 16 || n > UINT32_MAX) return NULL;
    OFont *f = xcalloc(1, sizeof *f);
    Tab t = {p, (u32)n};
    bool ok = false;
    if (!memcmp(p, "ttcf", 4)) ok = open_sfnt(f, t, g32(t, 12));
    else if (!memcmp(p, "\0\1\0\0", 4) || !memcmp(p, "true", 4) || !memcmp(p, "OTTO", 4)) ok = open_sfnt(f, t, 0);
    else if (p[0] == '%' || p[0] == 0x80) ok = open_type1(f, p, n);
    else if (p[0] == 1) f->units = 1000, ok = open_cff(f, t);
    else if (find((const char *)p, (const char *)p + MIN(n, 2048), "%!")) ok = open_type1(f, p, n);
    if (ok) return f;
    ofont_free(f);
    return NULL;
}
void ofont_free(OFont *f) {
    if (!f) return;
    free(f->priv);
    free(f->plain);
    vec_free(&f->t1);
    vec_free(&f->subrs);
    free(f);
}
int ofont_glyphs(const OFont *f) { return f->glyphs; }
bool ofont_is_cid(const OFont *f) { return f->kind == CFF && f->cid; }
bool ofont_has_names(const OFont *f) { return f->kind == TYPE1 || (f->kind == CFF && !f->cid); }
bool ofont_symbolic_cmap(const OFont *f) { return f->symbol != 0; }
static bool run_glyph(const OFont *f, int g, Path *out, double *width) {
    Cs *c = xcalloc(1, sizeof *c);
    c->f = f;
    c->out = out;
    c->budget = 100000;
    if (f->kind == TYPE1) { c->m = f->m; cs_run1(c, f->t1.v[g].code); }
    else {
        c->priv = cff_private(f, g);
        c->m = c->priv->m;
        c->width = c->priv->standard;
        cs_run2(c, index_get(f->cff, f->chars, (u32)g));
    }
    if (c->open) path_close(out);
    work(500 + 10 * (100000 - (i64)MAX(c->budget, 0)));
    *width = c->width * c->m.a;
    free(c);
    return true;
}
bool ofont_outline(const OFont *f, int g, Path *out) {
    if (g < 0 || g >= f->glyphs) return false;
    double width;
    if (f->kind != TRUETYPE) return run_glyph(f, g, out, &width);
    double k = 1.0 / f->units;
    int budget = 200;
    // Glyphs start where hmtx says, not where their points do
    u32 at = f->long_loca ? g32(f->loca, 4 * (u32)g) : 2 * g16(f->loca, 2 * (u32)g);
    double shift = 0;
    if (f->metrics > 0) {
        int lsb = g < f->metrics ? s16(f->hmtx, 4 * (u32)g + 2) : s16(f->hmtx, 4 * (u32)f->metrics + 2 * (u32)(g - f->metrics));
        if (g < f->metrics || 4 * (u32)f->metrics + 2 * (u32)(g - f->metrics) + 2 <= f->hmtx.n) shift = lsb - s16(f->glyf, at + 2);
    }
    glyf_outline(f, g, (Mat){k, 0, 0, k, shift * k, 0}, out, 0, &budget);
    return true;
}
double ofont_advance(const OFont *f, int g) {
    if (g < 0 || g >= f->glyphs) return -1;
    if (f->metrics > 0) return g16(f->hmtx, 4 * (u32)MIN(g, f->metrics - 1)) / (double)f->units;
    if (f->kind == TRUETYPE) return -1;
    Path p = {0};
    double w;
    run_glyph(f, g, &p, &w);
    path_free(&p);
    return w;
}
int ofont_by_name(const OFont *f, const char *s, int n) {
    if (!work(3 * (i64)f->glyphs + 3 * (i64)f->strings.count + 500)) return -1;
    if (f->kind == TYPE1) {
        for (int i = 0; i < f->t1.n; i++) if (f->t1.v[i].name.n == (u32)n && !memcmp(f->t1.v[i].name.p, s, (size_t)n)) return i;
        return -1;
    }
    if (f->kind == CFF && !f->cid) {
        for (int i = 0; i < 391; i++) {
            int k;
            const char *q = cff_string(i, &k);
            if (k == n && !memcmp(q, s, (size_t)n)) return charset_walk(f, -1, i);
        }
        for (u32 i = 0; i < f->strings.count; i++) {
            Tab q = index_get(f->cff, f->strings, i);
            if (q.n == (u32)n && !memcmp(q.p, s, (size_t)n)) return charset_walk(f, -1, 391 + (int)i);
        }
        return -1;
    }
    if (g32(f->post, 0) != 0x20000) return -1;
    u32 count = g16(f->post, 32), at = 34 + 2 * count;
    for (u32 k = 258; at < f->post.n; k++) {
        u32 len = f->post.p[at++];
        if (len == (u32)n && at + len <= f->post.n && !memcmp(f->post.p + at, s, len)) {
            for (u32 g = 0; g < count; g++) if (g16(f->post, 34 + 2 * g) == k) return (int)g;
            return -1;
        }
        at += len;
    }
    return -1;
}
int ofont_by_cp(const OFont *f, u32 cp) {
    if (f->unicode) return (int)cmap_look(f->cmap, f->unicode, cp);
    if (ofont_has_names(f)) {
        int n;
        const char *s = glyph_cp_name(cp, &n);
        return s ? MAX(0, ofont_by_name(f, s, n)) : 0;
    }
    if (f->mac) for (int i = 0; i < 256; i++) if (encoding_cp(ENC_MAC, i) == cp) return (int)cmap_look(f->cmap, f->mac, (u32)i);
    return 0;
}
int ofont_by_code(const OFont *f, int code) {
    if (code < 0 || code > 255) return -1;
    if (f->kind == TYPE1) return f->code_glyph[code];
    if (f->symbol) {
        for (u32 base = 0; base <= 0xF200; base = base ? base + 0x100 : 0xF000) {
            u32 g = cmap_look(f->cmap, f->symbol, base + (u32)code);
            if (g) return (int)g;
        }
    }
    if (f->mac) { u32 g = cmap_look(f->cmap, f->mac, (u32)code); if (g) return (int)g; }
    if (f->kind == CFF && !f->cid) {
        if (f->encoding <= 1) {
            int n;
            const char *s = standard_name(code, &n);
            return s ? ofont_by_name(f, s, n) : -1;
        }
        Tab c = f->cff;
        u32 at = f->encoding, fmt = g8(c, at), n = g8(c, at + 1);
        at += 2;
        if ((fmt & 127) == 0) { for (u32 i = 0; i < n; i++) if (g8(c, at + i) == (u32)code) return (int)i + 1; at += n; }
        else for (u32 i = 0, g = 1; i < n; i++, at += 2) {
            u32 first = g8(c, at), left = g8(c, at + 1);
            if ((u32)code >= first && (u32)code <= first + left) return (int)(g + (u32)code - first);
            g += left + 1;
            if (i == n - 1) { at += 2; break; }
        }
        if (fmt & 128) for (u32 i = 0, k = g8(c, at++); i < k; i++, at += 3) if (g8(c, at) == (u32)code) return charset_walk(f, -1, (int)g16(c, at + 1));
        return -1;
    }
    if (f->unicode) { u32 g = cmap_look(f->cmap, f->unicode, (u32)code); return g ? (int)g : -1; }
    return -1;
}
int ofont_by_cid(const OFont *f, int cid) { return ofont_is_cid(f) ? charset_walk(f, -1, cid) : cid; }

// ── The system's fonts ──────────────────────────────────────────
typedef struct { char *path, *key; int index, weight; bool italic, mono, serif, variable, tried; Map map; OFont *font; } Sys;
static Vec(Sys) sys;
static pthread_mutex_t sys_lock = PTHREAD_MUTEX_INITIALIZER;

static void squeeze(const char *s, int n, char *out, int max) { // letters and digits only, in lower case
    int k = 0;
    for (int i = 0; i < n && k < max - 1; i++) {
        char c = s[i];
        if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) out[k++] = c;
    }
    out[k] = 0;
}
static void sys_file(const char *path) {
    Map m = map_file(path);
    if (!m.p || m.n < 16) { unmap(m); return; }
    Tab f = {m.p, (u32)MIN(m.n, (size_t)UINT32_MAX)};
    int n = !memcmp(m.p, "ttcf", 4) ? 1 : 0; // of a collection only the first
    u32 off = n ? g32(f, 12) : 0;
    Tab name = sfnt_table(f, off, "name"), os2 = sfnt_table(f, off, "OS/2");
    char family[2][128] = {{0}};
    for (u32 i = 0, count = g16(name, 2), store = g16(name, 4); i < count; i++) {
        u32 r = 6 + 12 * i, plat = g16(name, r), id = g16(name, r + 6), len = g16(name, r + 8);
        Tab s = cut(name, store + g16(name, r + 10), len);
        if ((id != 1 && id != 16) || (plat != 3 && plat != 1) || (plat == 3 && g16(name, r + 4) != 0x409)) continue;
        char t[128];
        int k = 0;
        for (u32 j = plat == 3; j < s.n && k < 127; j += plat == 3 ? 2 : 1) t[k++] = (char)s.p[j];
        squeeze(t, k, family[id == 16], 128);
    }
    const char *key = family[1][0] ? family[1] : family[0];
    if (*key && sfnt_table(f, off, "cmap").n)
        vec_push(&sys, ((Sys){.path = xstrdup(path), .key = xstrdup(key), .weight = os2.n ? (int)g16(os2, 4) : 400, .italic = g16(os2, 62) & 0x201,
            .mono = g32(sfnt_table(f, off, "post"), 12) != 0, .serif = strstr(key, "serif") || strstr(key, "roman") || strstr(key, "times"),
            .variable = sfnt_table(f, off, "fvar").n > 0}));
    unmap(m);
}
static void sys_dir(const char *dir, int depth) {
    DIR *d = depth < 8 ? opendir(dir) : NULL;
    if (!d) return;
    for (struct dirent *e; (e = readdir(d));) {
        char p[4096];
        struct stat st;
        if (e->d_name[0] == '.' || snprintf(p, sizeof p, "%s/%s", dir, e->d_name) >= (int)sizeof p) continue;
        if (str_ends(p, ".ttf") || str_ends(p, ".otf") || str_ends(p, ".ttc") || str_ends(p, ".otc")) sys_file(p);
        else if (e->d_type != DT_REG && !stat(p, &st) && S_ISDIR(st.st_mode)) sys_dir(p, depth + 1);
    }
    closedir(d);
}
static void sys_top(const char *dir, void *seen) {
    char key[4200];
    snprintf(key, sizeof key, "\n%s\n", dir);
    if (((Buf *)seen)->p && strstr(((Buf *)seen)->p, key)) return;
    buf_str(seen, key);
    sys_dir(dir, 0);
}
static void sys_scan(void) {
    static bool done;
    if (done) return;
    done = true;
    Buf seen = {0};
    font_dirs(sys_top, NULL, &seen);
    if (!sys.n) sys_dir("/usr/share/fonts", 0);
    buf_free(&seen);
}
void ofont_box_init(void) {
    sys_scan();
    for (int i = 0; i < sys.n; i++) sys.v[i].map = map_file(sys.v[i].path);
}
static const OFont *sys_open(Sys *s) {
    if (!s->tried) {
        s->tried = true;
        if (!s->map.p) s->map = map_file(s->path);
        if (s->map.p) s->font = ofont_open(s->map.p, s->map.n);
    }
    return s->font;
}
static const OFont *sys_family(const char *key, int weight, bool italic) { // the closest face of that family
    Sys *best = NULL;
    int least = 1 << 30;
    for (int i = 0; i < sys.n; i++) {
        Sys *s = &sys.v[i];
        if (strcmp(s->key, key)) continue;
        int far = abs(s->weight - weight) + (s->italic != italic) * 2000 + s->variable * 50;
        if (far < least) least = far, best = s;
    }
    return best ? sys_open(best) : NULL;
}
// What to take for fonts everyone names and hardly anyone has: same widths first
static const char *const STAND_INS[][8] = {
    {"liberationsans", "arimo", "nimbussans", "texgyreheros", "freesans", "helvetica", "dejavusans", "notosans"},
    {"liberationserif", "tinos", "nimbusroman", "texgyretermes", "freeserif", "times", "dejavuserif", "notoserif"},
    {"liberationmono", "cousine", "nimbusmonops", "texgyrecursor", "freemono", "courier", "dejavusansmono", "notosansmono"},
    {"standardsymbolsps", "freeserif", "dejavusans", "notosansmath", "notosanssymbols2", "notosanssymbols"},
};
const OFont *ofont_system(const char *name, Generic generic, int weight, bool italic) {
    static const struct { const char *start, *use; } same[] = {
        {"calibri", "carlito"}, {"cambria", "caladea"}, {"georgia", "gelasio"}, {"verdana", "dejavusans"}, {"tahoma", "dejavusans"},
        {"palatino", "texgyrepagella"}, {"bookantiqua", "texgyrepagella"}, {"avantgarde", "texgyreadventor"}, {"bookman", "texgyrebonum"},
        {"newcenturyschlbk", "texgyreschola"}, {"consolas", "liberationmono"}};
    char key[128];
    const char *plus = name ? strchr(name, '+') : NULL;
    if (plus && plus - name == 6) name = plus + 1;
    if (!name) name = "";
    int len = (int)strcspn(name, "-,");
    squeeze(name, (int)strlen(name), key, sizeof key);
    if (strstr(key, "bold") || strstr(key, "black") || strstr(key, "heavy")) weight = MAX(weight, 700);
    if (strstr(key, "italic") || strstr(key, "oblique")) italic = true;
    squeeze(name, len, key, sizeof key);
    for (int n = (int)strlen(key), again = 1; again;) { // "ArialMT", "TimesNewRomanPSMT", "Arial Bold"
        again = 0;
        static const char *const tails[] = {"mt", "ps", "std", "pro", "regular", "bold", "italic", "oblique"};
        for (int i = 0; i < COUNT(tails); i++) if (n > (int)strlen(tails[i]) + 3 && str_ends(key, tails[i])) { key[n -= (int)strlen(tails[i])] = 0; again = 1; }
    }
    if (!strncmp(key, "helvetica", 9) || !strncmp(key, "arial", 5)) generic = GENERIC_SANS, key[0] = 0;
    else if (!strncmp(key, "times", 5)) generic = GENERIC_SERIF, key[0] = 0;
    else if (!strncmp(key, "courier", 7)) generic = GENERIC_MONO, key[0] = 0;
    else if (!strcmp(key, "symbol") || strstr(key, "dingbats") || !strncmp(key, "wingdings", 9)) generic = GENERIC_SYMBOL, key[0] = 0;
    pthread_mutex_lock(&sys_lock);
    sys_scan();
    const OFont *f = *key ? sys_family(key, weight, italic) : NULL;
    for (int i = 0; i < COUNT(same) && !f && *key; i++) if (!strncmp(key, same[i].start, strlen(same[i].start))) f = sys_family(same[i].use, weight, italic);
    for (int i = 0; i < 8 && !f; i++) if (STAND_INS[generic][i]) f = sys_family(STAND_INS[generic][i], weight, italic);
    for (int i = 0; i < sys.n && !f; i++) f = sys_open(&sys.v[i]);
    pthread_mutex_unlock(&sys_lock);
    return f;
}
const OFont *ofont_with(u32 cp, bool serif, int weight) {
    static struct { u32 cp; bool serif, bold; const OFont *f; } known[256]; // answers are remembered, also when there is none
    int slot = (int)(cp * 31 + serif * 7 + (weight > 550) * 13) & 255;
    pthread_mutex_lock(&sys_lock);
    const OFont *found = NULL;
    if (known[slot].cp == cp && known[slot].serif == serif && known[slot].bold == (weight > 550)) found = known[slot].f;
    else {
        sys_scan();
        work(250 * (i64)sys.n);
        int least = 1 << 30;
        for (int i = 0; i < sys.n; i++) {
            Sys *s = &sys.v[i];
            int far = abs(s->weight - weight) + s->italic * 3000 + (s->serif != serif) * 500 + s->mono * 800 + s->variable * 20 + (strncmp(s->key, "noto", 4) != 0) * 10;
            if (far >= least || strstr(s->key, "emoji")) continue;
            const OFont *f = sys_open(s);
            if (!f || !ofont_by_cp(f, cp)) continue;
            least = far;
            found = f;
        }
        known[slot].cp = cp;
        known[slot].serif = serif;
        known[slot].bold = weight > 550;
        known[slot].f = found;
    }
    pthread_mutex_unlock(&sys_lock);
    return found;
}
