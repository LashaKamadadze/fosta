// One font file: its tables, characters, axes and advances.
#include "font/font_i.h"
#include <math.h>

Tab find_table(Tab f, u32 off, const char *tag) {
    int n = t16(f, off + 4);
    for (int i = 0; i < n; i++) {
        u32 e = off + 12 + 16 * (u32)i;
        if (e < off || e + 16 > f.n) break;
        if (memcmp(f.p + e, tag, 4)) continue;
        u32 o = t32(f, e + 8), len = t32(f, e + 12);
        return o < f.n ? (Tab){f.p + o, MIN(len, f.n - o)} : (Tab){0};
    }
    return (Tab){0};
}

// ── CFF containers ──────────────────────────────────────────────
static u32 cff_off(Tab c, CffIndex ix, u32 i) {
    u32 v = 0;
    for (u32 k = 0; k < ix.off_size; k++) v = v << 8 | t8(c, ix.offsets + i * ix.off_size + k);
    return v;
}
CffIndex cff_index(Tab c, u32 at, u32 *end, bool cff2) {
    CffIndex ix = {.count = cff2 ? t32(c, at) : t16(c, at)};
    at += cff2 ? 4 : 2;
    *end = at;
    if (!ix.count || at >= c.n) return (CffIndex){0};
    ix.off_size = t8(c, at);
    if (ix.off_size < 1 || ix.off_size > 4 || ix.count > (c.n - at) / ix.off_size) return (CffIndex){0};
    ix.offsets = at + 1;
    ix.data = ix.offsets + (ix.count + 1) * ix.off_size - 1;
    u32 last = cff_off(c, ix, ix.count);
    *end = last <= c.n - MIN(ix.data, c.n) ? ix.data + last : c.n;
    return ix;
}
Tab cff_item(Tab c, CffIndex ix, u32 i) {
    if (i >= ix.count) return (Tab){0};
    u32 a = cff_off(c, ix, i), b = cff_off(c, ix, i + 1);
    if (b < a || ix.data > c.n || b > c.n - ix.data) return (Tab){0};
    return (Tab){c.p + ix.data + a, b - a};
}
// The operands of one DICT operator (two-byte ones as 1200 + second byte)
int cff_dict(Tab d, int want, double *out, int max) {
    double st[64];
    int n = 0;
    for (u32 i = 0; i < d.n;) {
        int b = t8(d, i++);
        double v = 0;
        if (b == 28) v = ts16(d, i), i += 2;
        else if (b == 29) v = (i32)t32(d, i), i += 4;
        else if (b == 30) {
            char s[64]; int k = 0; bool done = false;
            while (!done && i < d.n) {
                int two = t8(d, i++);
                for (int h = 0; h < 2 && !done; h++) {
                    int q = h ? two & 15 : two >> 4;
                    if (q == 15) done = true;
                    else if (k < 60) {
                        if (q < 10) s[k++] = (char)('0' + q);
                        else if (q == 10) s[k++] = '.';
                        else if (q == 11) s[k++] = 'e';
                        else if (q == 12) { s[k++] = 'e'; s[k++] = '-'; }
                        else if (q == 14) s[k++] = '-';
                    }
                }
            }
            s[k] = 0;
            v = strtod(s, NULL);
            if (!isfinite(v)) v = 0;
        }
        else if (b >= 32 && b <= 246) v = b - 139;
        else if (b >= 247 && b <= 250) v = (b - 247) * 256 + t8(d, i++) + 108;
        else if (b >= 251 && b <= 254) v = -(b - 251) * 256 - t8(d, i++) - 108;
        else {
            int op = b == 12 ? 1200 + t8(d, i++) : b;
            if (op == want) {
                n = MIN(n, max);
                memcpy(out, st, (size_t)n * sizeof *out);
                return n;
            }
            n = 0;
            continue;
        }
        if (n < 64) st[n++] = v;
    }
    return 0;
}
static u32 dict_off(Tab d, int op) { // an offset, or 0
    double v;
    return cff_dict(d, op, &v, 1) && v > 0 && v < 4e9 ? (u32)v : 0;
}
static double dict_scale(Tab d) {
    double m[6];
    return cff_dict(d, 1207, m, 6) == 6 && m[0] > 1e-7 && m[0] < 10 ? m[0] : 0;
}
static void open_cff(Face *f) {
    Tab c = f->cff, top;
    u32 at = t8(c, 2), end;
    if (f->is_cff2) {
        u32 len = t16(c, 3);
        top = tsub(c, at);
        top.n = MIN(top.n, len);
        f->gsubrs = cff_index(c, at + len, &end, true);
        u32 vs = dict_off(top, 24);
        if (vs) f->vstore = tsub(c, vs + 2);
    } else {
        cff_index(c, at, &at, false); // names
        CffIndex tops = cff_index(c, at, &at, false);
        cff_index(c, at, &at, false); // strings
        f->gsubrs = cff_index(c, at, &at, false);
        top = cff_item(c, tops, 0);
    }
    u32 o;
    if ((o = dict_off(top, 17))) f->charstrings = cff_index(c, o, &end, f->is_cff2);
    if ((o = dict_off(top, 1236))) f->fdarray = cff_index(c, o, &end, f->is_cff2);
    f->fdselect = f->fdarray.count ? dict_off(top, 1237) : 0;
    double a = dict_scale(top), b = f->fdarray.count ? dict_scale(cff_item(c, f->fdarray, 0)) : 0;
    f->cff_scale = (float)((a && b ? a * b : a ? a : b ? b : 1.0 / f->units) * f->units);
}

// ── Opening ─────────────────────────────────────────────────────
static void pick_cmap(Face *f) {
    int n = t16(f->cmap, 2), best = 0;
    for (int i = 0; i < n; i++) {
        u32 r = 4 + 8 * (u32)i;
        if (r + 8 > f->cmap.n) break;
        int plat = t16(f->cmap, r), enc = t16(f->cmap, r + 2);
        u32 sub = t32(f->cmap, r + 4);
        int fmt = t16(f->cmap, sub), score = 0;
        bool unicode = plat == 0 || (plat == 3 && (enc == 1 || enc == 10));
        if (plat == 0 && enc == 5) { if (fmt == 14) f->cmap_uvs = sub; continue; }
        if (fmt == 12 || fmt == 13) score = unicode ? 6 : 0;
        else if (fmt == 4) score = unicode ? 5 : plat == 3 && enc == 0 ? 3 : 0;
        else if (fmt == 6 || fmt == 10) score = unicode ? 4 : plat == 1 ? 1 : 0;
        else if (fmt == 0) score = 1;
        if (score > best) best = score, f->cmap_sub = sub, f->cmap_format = fmt, f->symbol = plat == 3 && enc == 0;
    }
    f->ok = best > 0;
}
static void read_axes(Face *f) {
    f->wght_axis = f->opsz_axis = -1;
    u32 axes = t16(f->fvar, 4), size = t16(f->fvar, 10);
    int n = t16(f->fvar, 8);
    if (n > MAX_AXES || size < 20 || (u64)axes + (u64)n * size > f->fvar.n) return;
    f->naxes = n;
    for (int i = 0; i < n; i++) {
        const u8 *a = f->fvar.p + axes + (u32)i * size;
        if (!memcmp(a, "wght", 4)) f->wght_axis = i;
        if (!memcmp(a, "opsz", 4)) f->opsz_axis = i;
    }
    f->var = n > 0;
}
static bool open_tables(Face *f, u32 index) {
    Tab file = {f->map.p, (u32)MIN(f->map.n, (size_t)UINT32_MAX)};
    u32 off = file.n > 16 && !memcmp(file.p, "ttcf", 4) ? t32(file, 12 + 4 * index) : 0;
#define T(tag) find_table(file, off, tag)
    Tab head = T("head"), hhea = T("hhea"), maxp = T("maxp"), os2 = T("OS/2");
    f->cmap = T("cmap"); f->glyf = T("glyf"); f->loca = T("loca"); f->hmtx = T("hmtx"); f->hvar = T("HVAR");
    f->gpos = T("GPOS"); f->gsub = T("GSUB"); f->gdef = T("GDEF"); f->kern = T("kern");
    f->gvar = T("gvar"); f->avar = T("avar"); f->fvar = T("fvar");
    f->cblc = T("CBLC"); f->cbdt = T("CBDT");
    f->cff = T("CFF2");
    f->is_cff2 = f->cff.n > 0;
    if (!f->cff.n) f->cff = T("CFF ");
#undef T
    f->units = t16(head, 18);
    if (f->units < 16 || f->units > 16384) f->units = 1000;
    f->loca_long = t16(head, 50);
    f->nglyphs = t16(maxp, 4);
    f->nhm = MIN(t16(hhea, 34), (int)(f->hmtx.n / 4));
    float u = (float)f->units;
    f->ascent = (float)ts16(hhea, 4) / u;
    f->descent = -(float)ts16(hhea, 6) / u;
    if (f->ascent <= 0 && os2.n) f->ascent = (float)ts16(os2, 68) / u, f->descent = -(float)ts16(os2, 70) / u;
    if (f->ascent <= 0 || f->ascent > 4 || f->descent < 0 || f->descent > 4) f->ascent = 0.95f, f->descent = 0.25f;
    pick_cmap(f);
    if (f->fvar.n) read_axes(f);
    if (f->cff.n) open_cff(f);
    for (u32 c = 0; c < 128 && f->ok; c++) f->ascii[c] = 0xFFFF;
    return f->ok;
}
Face *face_from(Map m, u32 index) {
    if (!m.p) return NULL;
    Face *f = xcalloc(1, sizeof *f);
    f->map = m;
    if (open_tables(f, index)) return f;
    free(f);
    return NULL;
}

// ── Characters to glyphs ────────────────────────────────────────
static int cmap_find(const Face *f, u32 cp) {
    Tab c = tsub(f->cmap, f->cmap_sub);
    switch (f->cmap_format) {
    case 0: return cp < 256 ? t8(c, 6 + cp) : 0;
    case 6: { u32 a = t16(c, 6); return cp >= a && cp - a < t16(c, 8) ? t16(c, 10 + 2 * (cp - a)) : 0; }
    case 10: { u32 a = t32(c, 12); return cp >= a && cp - a < t32(c, 16) && cp - a < c.n / 2 ? t16(c, 20 + 2 * (cp - a)) : 0; }
    case 12: case 13: {
        u32 lo = 0, hi = c.n > 16 ? MIN(t32(c, 12), (c.n - 16) / 12) : 0;
        while (lo < hi) {
            u32 mid = (lo + hi) / 2, r = 16 + 12 * mid;
            if (cp < t32(c, r)) hi = mid;
            else if (cp > t32(c, r + 4)) lo = mid + 1;
            else { u32 g = t32(c, r + 8) + (f->cmap_format == 12 ? cp - t32(c, r) : 0); return g <= 0xFFFF ? (int)g : 0; }
        }
        return 0; }
    }
    if (cp > 0xFFFF) return 0;
    u32 sx2 = t16(c, 6) & ~1u, lo = 0, hi = sx2 / 2;
    while (lo < hi) {
        u32 mid = (lo + hi) / 2;
        if (cp > t16(c, 14 + 2 * mid)) lo = mid + 1; else hi = mid;
    }
    if (lo * 2 >= sx2) return 0;
    u32 start = t16(c, 16 + sx2 + 2 * lo), delta = t16(c, 16 + 2 * sx2 + 2 * lo), ro = 16 + 3 * sx2 + 2 * lo, r = t16(c, ro);
    if (cp < start) return 0;
    if (!r) return (int)((cp + delta) & 0xFFFF);
    u32 g = t16(c, ro + r + 2 * (cp - start));
    return g ? (int)((g + delta) & 0xFFFF) : 0;
}
int face_glyph(Face *f, u32 cp) {
    if (cp < 128 && f->ascii[cp] != 0xFFFF) return f->ascii[cp];
    int g = cmap_find(f, cp);
    if (!g && f->symbol && cp < 256) g = cmap_find(f, 0xF000 + cp);
    if (g >= f->nglyphs) g = 0;
    if (cp < 128) f->ascii[cp] = (u16)g;
    return g;
}
static u32 t24(Tab t, u32 o) { return t32(t, o) >> 8; }
int face_variant(Face *f, u32 cp, u32 sel) {
    if (!f->cmap_uvs) return 0;
    Tab c = tsub(f->cmap, f->cmap_uvs);
    u32 lo = 0, hi = MIN(t32(c, 6), c.n / 11);
    while (lo < hi) {
        u32 mid = (lo + hi) / 2, r = 10 + 11 * mid, v = t24(c, r);
        if (v < sel) { lo = mid + 1; continue; }
        if (v > sel) { hi = mid; continue; }
        Tab d = toff32(c, r + 3), o = toff32(c, r + 7);
        u32 a = 0, b = MIN(t32(d, 0), d.n / 4);
        while (a < b) {
            u32 m = (a + b) / 2, s = t24(d, 4 + 4 * m);
            if (cp < s) b = m; else if (cp > s + t8(d, 7 + 4 * m)) a = m + 1; else return -1;
        }
        a = 0; b = MIN(t32(o, 0), o.n / 5);
        while (a < b) {
            u32 m = (a + b) / 2, s = t24(o, 4 + 5 * m);
            if (cp < s) b = m; else if (cp > s) a = m + 1; else return t16(o, 7 + 5 * m);
        }
        return 0;
    }
    return 0;
}

// ── Axes ────────────────────────────────────────────────────────
static float axis_place(Face *f, int axis, float want, Tab map) {
    u32 a = t16(f->fvar, 4) + (u32)axis * t16(f->fvar, 10);
    float lo = (float)(i32)t32(f->fvar, a + 4) / 65536, def = (float)(i32)t32(f->fvar, a + 8) / 65536, hi = (float)(i32)t32(f->fvar, a + 12) / 65536;
    if (!(lo <= def && def <= hi)) return 0;
    want = CLAMP(want, lo, hi);
    float v = want < def ? (want - def) / (def - lo) : want > def ? (want - def) / (hi - def) : 0;
    v = roundf(v * 16384) / 16384;
    int n = t16(map, 0);
    for (int i = 0; i + 1 < n; i++) {
        u32 r = 2 + 4 * (u32)i;
        float a0 = tf2(map, r), b0 = tf2(map, r + 2), a1 = tf2(map, r + 4), b1 = tf2(map, r + 6);
        if (v >= a0 && v <= a1) return a1 > a0 ? roundf((b0 + (b1 - b0) * (v - a0) / (a1 - a0)) * 16384) / 16384 : b0;
    }
    return v;
}
const Coord *face_coord(Face *f, int weight) {
    static const Coord none;
    if (!f->var) return &none;
    for (int i = 0; i < f->ninst; i++) if (f->inst[i].weight == weight) return &f->inst[i].c;
    int k = f->ninst < COUNT(f->inst) ? f->ninst++ : (f->last_inst = (f->last_inst + 1) % COUNT(f->inst));
    f->inst[k].weight = (u16)weight;
    f->inst[k].z = (Zones){0};
    Coord *c = &f->inst[k].c;
    *c = (Coord){.n = f->naxes};
    Tab map = tsub(f->avar, 8);
    bool any = false;
    for (int i = 0; i < f->naxes; i++) {
        if (i == f->wght_axis) c->at[i] = axis_place(f, i, (float)weight, map);
        if (i == f->opsz_axis && f->opsz > 0) c->at[i] = axis_place(f, i, f->opsz, map);
        any |= c->at[i] != 0;
        map = tsub(map, 2 + 4 * (u32)t16(map, 0));
    }
    if (!any) c->n = 0;
    return c;
}
Zones *face_zones(Face *f, int weight) {
    if (!f->var) weight = 0, f->ninst = 1;
    else face_coord(f, weight);
    for (int i = 0; i < f->ninst; i++) if (f->inst[i].weight == weight) return &f->inst[i].z;
    return &f->inst[0].z;
}
static float region_scalar(Tab regions, const Coord *c, u32 r) {
    u32 axes = t16(regions, 0);
    if (r >= t16(regions, 2)) return 0;
    float s = 1;
    for (u32 a = 0; a < axes; a++) {
        u32 at = 4 + (r * axes + a) * 6;
        float lo = tf2(regions, at), peak = tf2(regions, at + 2), hi = tf2(regions, at + 4), v = a < (u32)c->n ? c->at[a] : 0;
        if (peak == 0 || lo > peak || peak > hi || (lo < 0 && hi > 0)) continue;
        if (v == peak) continue;
        if (v <= lo || v >= hi) return 0;
        s *= v < peak ? (v - lo) / (peak - lo) : (hi - v) / (hi - peak);
    }
    return s;
}
void store_scalars(Tab store, const Coord *c, u32 outer, float *out, int max, int *n) {
    Tab regions = toff32(store, 2), d = outer < t16(store, 6) ? toff32(store, 8 + 4 * outer) : (Tab){0};
    *n = MIN(t16(d, 4), max);
    for (int i = 0; i < *n; i++) out[i] = c->n ? region_scalar(regions, c, t16(d, 6 + 2 * (u32)i)) : 0;
}
float store_delta(Tab store, const Coord *c, u32 outer, u32 inner) {
    if (!c->n || !store.n || outer >= t16(store, 6)) return 0;
    Tab regions = toff32(store, 2), d = toff32(store, 8 + 4 * outer);
    u32 items = t16(d, 0), words = t16(d, 2), nr = t16(d, 4);
    bool wide = words & 0x8000;
    words &= 0x7FFF;
    if (inner >= items || words > nr) return 0;
    u32 big = wide ? 4 : 2, small = wide ? 2 : 1, row = words * big + (nr - words) * small;
    u64 at = 6 + 2 * (u64)nr + (u64)inner * row;
    if (at + row > d.n) return 0;
    float sum = 0;
    for (u32 i = 0, o = (u32)at; i < nr; i++) {
        float v;
        if (i < words) v = wide ? (float)(i32)t32(d, o) : ts16(d, o), o += big;
        else v = wide ? ts16(d, o) : (i8)t8(d, o), o += small;
        if (v != 0) sum += v * region_scalar(regions, c, t16(d, 6 + 2 * i));
    }
    return sum;
}
float face_advance(Face *f, int g, int weight) {
    if (f->nhm <= 0) return (float)f->units;
    float a = t16(f->hmtx, 4 * (u32)MIN(g, f->nhm - 1));
    if (!f->var) return a;
    const Coord *c = face_coord(f, weight);
    if (!c->n) return a;
    if (f->hvar.n) {
        Tab map = toff32(f->hvar, 8);
        u32 outer = 0, inner = (u32)g;
        if (map.n) {
            u32 fmt = t8(map, 1), count = t8(map, 0) ? t32(map, 2) : t16(map, 2), at = t8(map, 0) ? 6 : 4;
            u32 size = (fmt >> 4 & 3) + 1, bits = (fmt & 15) + 1, k = count ? MIN((u32)g, count - 1) : 0, v = 0;
            for (u32 i = 0; i < size; i++) v = v << 8 | t8(map, at + k * size + i);
            outer = v >> bits;
            inner = v & ((1u << bits) - 1);
        }
        return a + roundf(store_delta(toff32(f->hvar, 4), c, outer, inner));
    }
    if (f->gvar.n) {
        Outline o = {0};
        face_outline(f, g, weight, &o, &a);
        outline_free(&o);
    }
    return a;
}
