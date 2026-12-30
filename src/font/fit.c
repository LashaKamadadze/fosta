// Fits letters to the pixel rows, so that small text is crisp: the lines that
// letters share (baseline, x-height, capitals) and their horizontal strokes
// come to rest on whole pixels. Only heights change; widths, and with them the
// spacing, stay exactly as they were drawn.
#include "font/font_i.h"
#include <math.h>

typedef struct { float y, x0, x1; bool top; } Edge; // the upper or the lower side of a stroke
typedef struct { float from, to; } Knot;
enum { MAX_EDGES = 48 };

// Flat or round extremes of the outline: runs of points at one height
static int find_edges(const Outline *o, float units, Edge *e) {
    int n = 0, first = 0;
    float tol = units / 180, min_w = units / 28;
    float area = 0; // which way round the outer contours go
    for (int c = 0; c < o->ends.n; first = o->ends.v[c++] + 1)
        for (int i = first, last = o->ends.v[c]; i <= last; i++) {
            Pt a = o->pts.v[i], b = o->pts.v[i == last ? first : i + 1];
            area += a.x * b.y - b.x * a.y;
        }
    first = 0;
    for (int c = 0; c < o->ends.n; first = o->ends.v[c++] + 1) {
        int len = o->ends.v[c] - first + 1;
        if (len < 3) continue;
#define P(i) o->pts.v[first + (i) % len]
        int start = 0; // begin where a run begins
        while (start < len && fabsf(P(start).y - P(start + len - 1).y) <= tol) start++;
        if (start == len) continue;
        for (int i = start; i < start + len;) {
            float y = P(i).y, lo = y, hi = y;
            int j = i;
            while (j + 1 < start + len) {
                float v = P(j + 1).y;
                if (MAX(hi, v) - MIN(lo, v) > tol) break;
                lo = MIN(lo, v); hi = MAX(hi, v);
                j++;
            }
            float dx = P(j).x - P(i).x;
            if (j > i && fabsf(dx) >= min_w && n < MAX_EDGES) {
                bool top = (dx < 0) == (area > 0);
                e[n++] = (Edge){top ? hi : lo, MIN(P(i).x, P(j).x), MAX(P(i).x, P(j).x), top};
            }
            i = j + 1;
        }
#undef P
    }
    return n;
}
static bool sample(Face *f, int weight, u32 cp, float *lo, float *hi) {
    int g = face_glyph(f, cp);
    if (!g) return false;
    Outline o = {0};
    face_outline(f, g, weight, &o, NULL);
    Edge e[MAX_EDGES];
    int n = find_edges(&o, (float)f->units, e);
    *lo = 1e9f; *hi = -1e9f;
    for (int i = 0; i < o.pts.n; i++) if (o.pts.v[i].on) *lo = MIN(*lo, o.pts.v[i].y), *hi = MAX(*hi, o.pts.v[i].y);
    // Only what ends in an edge counts; a spike does not
    bool a = false, b = false;
    for (int i = 0; i < n; i++) a |= !e[i].top && e[i].y - *lo < (float)f->units / 100, b |= e[i].top && *hi - e[i].y < (float)f->units / 100;
    if (!a) *lo = NAN;
    if (!b) *hi = NAN;
    outline_free(&o);
    return true;
}
static void add_zone(Zones *z, float flat, float round, float tol) {
    if (isnan(flat)) return;
    for (int i = 0; i < z->n; i++) if (fabsf(z->flat[i] - flat) < tol) return;
    if (z->n == COUNT(z->flat)) return;
    z->flat[z->n] = flat;
    z->round[z->n++] = isnan(round) || fabsf(round - flat) > 2 * tol ? flat : round;
}
static void find_zones(Face *f, int weight, Zones *z) {
    z->looked = true;
    static const struct { u32 flat, round; bool low; } at[] = {
        {'H', 'O', true}, {'x', 'o', false}, {'H', 'O', false}, {'d', 0, false}, {'p', 0, true}, {'1', '0', false},
        {0x10D8, 0x10D0, true}, {0x10D8, 0x10D0, false}, {0x10D1, 0, false}, {0x10E7, 0, true}, // Georgian
    };
    float tol = (float)f->units / 90;
    for (int i = 0; i < COUNT(at); i++) {
        float lo, hi, rlo, rhi;
        if (!sample(f, weight, at[i].flat, &lo, &hi)) continue;
        if (!at[i].round || !sample(f, weight, at[i].round, &rlo, &rhi)) rlo = rhi = NAN;
        if (at[i].low) add_zone(z, lo, rlo, tol); else add_zone(z, hi, rhi, tol);
    }
}
static int by_height(const void *a, const void *b) {
    const Edge *p = a, *q = b;
    return p->y < q->y ? -1 : p->y > q->y;
}
static bool zone_of(const Zones *z, float y, float reach, float scale, float *to) {
    int best = -1;
    float near = reach;
    for (int i = 0; i < z->n; i++) {
        float lo = MIN(z->flat[i], z->round[i]), hi = MAX(z->flat[i], z->round[i]), d = y < lo ? lo - y : y > hi ? y - hi : 0;
        if (d <= near) near = d, best = i;
    }
    if (best < 0) return false;
    float flat = z->flat[best] * scale, fit = floorf(flat + 0.5f);
    if (best == 1) fit = floorf(flat + 0.6f); // small letters rather a little too large
    float over = (y - z->flat[best]) * scale; // rounds reach past the line; at small sizes that is only a blur
    *to = fit + (fabsf(over) < 0.45f ? 0 : over);
    return true;
}
void outline_fit(Face *f, int weight, Outline *o, float scale) {
    Zones *z = face_zones(f, weight);
    if (!z->looked) find_zones(f, weight, z);
    if (!z->n || !o->pts.n) return;
    Edge e[MAX_EDGES];
    int n = find_edges(o, (float)f->units, e);
    if (!n || n == MAX_EDGES) return; // nothing to hold on to, or a picture rather than a letter
    qsort(e, (size_t)n, sizeof *e, by_height);
    Knot k[MAX_EDGES * 2];
    int nk = 0;
    float reach = (float)f->units / 160, widest = (float)f->units * 0.22f;
    // Edges at one height are one
    int m = 0;
    for (int i = 0; i < n; i++) {
        if (m && e[i].y - e[m - 1].y < 0.12f / scale && e[i].top == e[m - 1].top) {
            e[m - 1].x0 = MIN(e[m - 1].x0, e[i].x0); e[m - 1].x1 = MAX(e[m - 1].x1, e[i].x1);
        } else e[m++] = e[i];
    }
    n = m;
    bool used[MAX_EDGES] = {0};
    // Strokes: a lower side and the next upper side over it
    struct { int lo, hi; } st[MAX_EDGES];
    int ns = 0;
    for (int i = 0; i < n; i++) {
        if (e[i].top || used[i]) continue;
        for (int j = i + 1; j < n && e[j].y - e[i].y < widest; j++) {
            if (!e[j].top || used[j] || MIN(e[i].x1, e[j].x1) - MAX(e[i].x0, e[j].x0) <= 0) continue;
            used[i] = used[j] = true;
            st[ns].lo = i; st[ns++].hi = j;
            break;
        }
    }
    bool set[MAX_EDGES] = {0};
    float at[MAX_EDGES];
    for (int i = 0; i < n; i++) set[i] = zone_of(z, e[i].y, reach, scale, &at[i]);
    float shift_lo = 0, shift_hi = 0, first_y = 1e9f, last_y = -1e9f; // how far the outermost fixed edges moved
    for (int i = 0; i < n; i++) if (set[i]) {
        float d = at[i] - e[i].y * scale;
        if (e[i].y < first_y) first_y = e[i].y, shift_lo = d;
        if (e[i].y > last_y) last_y = e[i].y, shift_hi = d;
    }
    for (int s = 0; s < ns; s++) {
        int a = st[s].lo, b = st[s].hi;
        float w = (e[b].y - e[a].y) * scale, near = floorf(w + 0.5f);
        if (near >= 1 && fabsf(w - near) < 0.18f) w = near;
        else if (w < 0.8f) w = MIN(0.8f, w * 1.25f); // hairlines would fade away
        if (set[a] && set[b] && at[b] - at[a] > 0.5f * w) continue;
        if (set[a]) at[b] = at[a] + w;
        else if (set[b]) at[a] = at[b] - w;
        else {
            float mid = (e[a].y + e[b].y) / 2, c = mid * scale;
            if (last_y > first_y) c += mid <= first_y ? shift_lo : mid >= last_y ? shift_hi : shift_lo + (shift_hi - shift_lo) * (mid - first_y) / (last_y - first_y);
            float lo = c - w / 2, d0 = floorf(lo + 0.5f) - lo, d1 = floorf(lo + w + 0.5f) - lo - w;
            at[a] = lo + (fabsf(d0) <= fabsf(d1) ? d0 : d1);
            at[b] = at[a] + w;
        }
        set[a] = set[b] = true;
    }
    for (int i = 0; i < n; i++) if (set[i]) {
        // Never closer together than half of what they were, never out of order
        if (nk && at[i] - k[nk - 1].to < (e[i].y - k[nk - 1].from) * scale * 0.5f) at[i] = k[nk - 1].to + (e[i].y - k[nk - 1].from) * scale * 0.5f;
        if (nk && e[i].y - k[nk - 1].from < 1e-3f) continue;
        k[nk++] = (Knot){e[i].y, at[i]};
    }
    if (!nk) return;
    for (int i = 0; i < o->pts.n; i++) {
        float y = o->pts.v[i].y, r;
        if (y <= k[0].from) r = y * scale + k[0].to - k[0].from * scale;
        else if (y >= k[nk - 1].from) r = y * scale + k[nk - 1].to - k[nk - 1].from * scale;
        else {
            int q = 0;
            while (y > k[q + 1].from) q++;
            r = k[q].to + (k[q + 1].to - k[q].to) * (y - k[q].from) / (k[q + 1].from - k[q].from);
        }
        o->pts.v[i].y = r / scale;
    }
}
