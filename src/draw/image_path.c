#include "draw/image_path.h"
#include "draw/image_priv.h"
#include <math.h>

// ── Matrices ────────────────────────────────────────────────────
Mat mat_mul(Mat m, Mat t) {
    return (Mat){m.a * t.a + m.b * t.c, m.a * t.b + m.b * t.d, m.c * t.a + m.d * t.c, m.c * t.b + m.d * t.d,
                 m.e * t.a + m.f * t.c + t.e, m.e * t.b + m.f * t.d + t.f};
}
bool mat_inv(Mat m, Mat *o) {
    double det = m.a * m.d - m.b * m.c;
    if (!isfinite(det) || fabs(det) < 1e-18) return false;
    *o = (Mat){m.d / det, -m.b / det, -m.c / det, m.a / det, (m.c * m.f - m.d * m.e) / det, (m.b * m.e - m.a * m.f) / det};
    return isfinite(o->a) && isfinite(o->b) && isfinite(o->c) && isfinite(o->d) && isfinite(o->e) && isfinite(o->f);
}
double mat_scale(Mat m) { return sqrt(fabs(m.a * m.d - m.b * m.c)); }

// ── Building paths ──────────────────────────────────────────────
void path_free(Path *p) { free(p->op); free(p->pt); *p = (Path){0}; }
void path_clear(Path *p) { p->n = p->pn = 0; p->x = p->y = p->sx = p->sy = 0; p->open = false; }
static float *path_op(Path *p, char op, int points) {
    if (p->n >= p->cap) p->op = xrealloc(p->op, (size_t)(p->cap = p->cap * 2 + 16));
    if (p->pn + 6 > p->pcap) p->pt = xrealloc(p->pt, (size_t)(p->pcap = p->pcap * 2 + 32) * sizeof *p->pt);
    p->op[p->n++] = (u8)op;
    float *at = p->pt + p->pn;
    p->pn += 2 * points;
    return at;
}
static float sane(double v) { return isfinite(v) ? (float)CLAMP(v, -1e9, 1e9) : 0; }
void path_move(Path *p, double x, double y) {
    float *q = p->n && p->op[p->n - 1] == 'M' ? p->pt + p->pn - 2 : path_op(p, 'M', 1);
    q[0] = p->x = p->sx = sane(x);
    q[1] = p->y = p->sy = sane(y);
    p->open = true;
}
static void path_start(Path *p) { if (!p->open) path_move(p, p->sx, p->sy); }
void path_line(Path *p, double x, double y) {
    path_start(p);
    float *q = path_op(p, 'L', 1);
    q[0] = p->x = sane(x);
    q[1] = p->y = sane(y);
}
void path_curve(Path *p, double x1, double y1, double x2, double y2, double x, double y) {
    path_start(p);
    float *q = path_op(p, 'C', 3);
    q[0] = sane(x1); q[1] = sane(y1); q[2] = sane(x2); q[3] = sane(y2);
    q[4] = p->x = sane(x);
    q[5] = p->y = sane(y);
}
void path_quad(Path *p, double x1, double y1, double x, double y) {
    path_start(p);
    path_curve(p, p->x + (x1 - p->x) * 2 / 3, p->y + (y1 - p->y) * 2 / 3, x + (x1 - x) * 2 / 3, y + (y1 - y) * 2 / 3, x, y);
}
void path_close(Path *p) {
    if (!p->open) return;
    path_op(p, 'Z', 0);
    p->x = p->sx;
    p->y = p->sy;
    p->open = false;
}
void path_rect(Path *p, double x, double y, double w, double h) {
    path_move(p, x, y);
    path_line(p, x + w, y);
    path_line(p, x + w, y + h);
    path_line(p, x, y + h);
    path_close(p);
}
void path_ellipse(Path *p, double cx, double cy, double rx, double ry) {
    double kx = rx * 0.5522847498, ky = ry * 0.5522847498;
    path_move(p, cx + rx, cy);
    path_curve(p, cx + rx, cy + ky, cx + kx, cy + ry, cx, cy + ry);
    path_curve(p, cx - kx, cy + ry, cx - rx, cy + ky, cx - rx, cy);
    path_curve(p, cx - rx, cy - ky, cx - kx, cy - ry, cx, cy - ry);
    path_curve(p, cx + kx, cy - ry, cx + rx, cy - ky, cx + rx, cy);
    path_close(p);
}
void path_arc(Path *p, double rx, double ry, double turn, bool large, bool sweep, double x, double y) {
    path_start(p);
    double x0 = p->x, y0 = p->y, co = cos(turn * M_PI / 180), si = sin(turn * M_PI / 180);
    rx = fabs(rx);
    ry = fabs(ry);
    if (x0 == x && y0 == y) return;
    if (!(rx > 0) || !(ry > 0)) { path_line(p, x, y); return; }
    // From end points to a centre (SVG, appendix F.6)
    double dx = (x0 - x) / 2, dy = (y0 - y) / 2, ux = (co * dx + si * dy) / rx, uy = (co * dy - si * dx) / ry, len = ux * ux + uy * uy;
    if (len > 1) { rx *= sqrt(len); ry *= sqrt(len); ux /= sqrt(len); uy /= sqrt(len); len = 1; }
    double k = sqrt(MAX(0, 1 / len - 1)) * (large == sweep ? -1 : 1), cx = k * uy, cy = -k * ux;
    double from = atan2(uy - cy, ux - cx), span = atan2(-uy - cy, -ux - cx) - from;
    if (sweep && span < 0) span += 2 * M_PI;
    if (!sweep && span > 0) span -= 2 * M_PI;
    double mx = (x0 + x) / 2 + co * cx * rx - si * cy * ry, my = (y0 + y) / 2 + si * cx * rx + co * cy * ry;
    int n = MAX(1, (int)ceil(fabs(span) / (M_PI / 2) - 1e-6));
    double step = span / n, h = 4.0 / 3 * tan(step / 4);
    for (int i = 0; i < n; i++) {
        double a = from + i * step, b = a + step, ca = cos(a), sa = sin(a), cb = cos(b), sb = sin(b);
        double q[6] = {ca - h * sa, sa + h * ca, cb + h * sb, sb - h * cb, cb, sb};
        for (int j = 0; j < 6; j += 2) {
            double qx = q[j] * rx, qy = q[j + 1] * ry;
            q[j] = mx + co * qx - si * qy;
            q[j + 1] = my + si * qx + co * qy;
        }
        if (i == n - 1) q[4] = x, q[5] = y;
        path_curve(p, q[0], q[1], q[2], q[3], q[4], q[5]);
    }
}
void path_add(Path *p, const Path *q, Mat m) {
    const float *s = q->pt;
    for (int i = 0; i < q->n; i++) {
        double v[6];
        int k = q->op[i] == 'C' ? 6 : q->op[i] == 'Z' ? 0 : 2;
        for (int j = 0; j < k; j += 2) { v[j] = s[j]; v[j + 1] = s[j + 1]; mat_apply(&m, &v[j], &v[j + 1]); }
        s += k;
        switch (q->op[i]) {
        case 'M': path_move(p, v[0], v[1]); break;
        case 'L': path_line(p, v[0], v[1]); break;
        case 'C': path_curve(p, v[0], v[1], v[2], v[3], v[4], v[5]); break;
        default: path_close(p);
        }
    }
}
bool path_bounds(const Path *p, Mat m, double b[4]) {
    b[0] = b[1] = 1e30;
    b[2] = b[3] = -1e30;
    for (int i = 0; i < p->pn; i += 2) {
        double x = p->pt[i], y = p->pt[i + 1];
        mat_apply(&m, &x, &y);
        b[0] = MIN(b[0], x); b[1] = MIN(b[1], y); b[2] = MAX(b[2], x); b[3] = MAX(b[3], y);
    }
    return p->pn > 0;
}

// ── Flattening ──────────────────────────────────────────────────
typedef struct { double x, y; } Pt;
typedef void LineTo(void *ctx, Pt p, bool smooth); // smooth: the curve goes on from here
static int curve_steps(const Pt q[4], double tolerance) {
    double a = hypot(q[0].x - 2 * q[1].x + q[2].x, q[0].y - 2 * q[1].y + q[2].y), b = hypot(q[1].x - 2 * q[2].x + q[3].x, q[1].y - 2 * q[2].y + q[3].y);
    double n = ceil(sqrt(MAX(a, b) * 0.75 / tolerance));
    return n >= 1 ? (int)MIN(n, 300) : 1;
}
static Pt curve_at(const Pt q[4], double t) {
    double u = 1 - t, a = u * u * u, b = 3 * u * u * t, c = 3 * u * t * t, d = t * t * t;
    return (Pt){a * q[0].x + b * q[1].x + c * q[2].x + d * q[3].x, a * q[0].y + b * q[1].y + c * q[2].y + d * q[3].y};
}

// ── Coverage: 16 lines per pixel, exact along each ──────────────
enum { SUB = 16 };
typedef struct { double x, dx; int y0, y1, dir; } Line; // in sixteenths of a row; x at the middle of the current one
typedef struct { Vec(Line) v; double top, bottom; } Lines;
static void add_line(Lines *l, Pt a, Pt b) {
    int dir = 1;
    if (a.y > b.y) { Pt t = a; a = b; b = t; dir = -1; }
    if (!(b.y > l->top) || !(a.y < l->bottom) || l->v.n > 1 << 22) return;
    double y0 = ceil(MAX(a.y, l->top) * SUB - .5), y1 = ceil(MIN(b.y, l->bottom) * SUB - .5);
    if (y0 >= y1) return;
    double k = (b.x - a.x) / (b.y - a.y);
    vec_push(&l->v, ((Line){a.x + ((y0 + .5) / SUB - a.y) * k, k / SUB, (int)y0, (int)y1, dir}));
}
static void path_lines(const Path *p, Mat m, Lines *l) {
    if (!work(10 * (i64)p->n)) return;
    Pt at = {0}, start = {0};
    const float *s = p->pt;
    for (int i = 0; i < p->n; i++) {
        Pt q[4];
        int k = p->op[i] == 'C' ? 3 : p->op[i] == 'Z' ? 0 : 1;
        for (int j = 1; j <= k; j++, s += 2) { q[j] = (Pt){s[0], s[1]}; mat_apply(&m, &q[j].x, &q[j].y); }
        if (p->op[i] == 'L') { add_line(l, at, q[1]); at = q[1]; }
        else if (p->op[i] == 'C') {
            q[0] = at;
            int n = curve_steps(q, 0.1);
            if (!work(25 * n)) return;
            for (int j = 1; j <= n; j++) {
                Pt next = j < n ? curve_at(q, (double)j / n) : q[3];
                add_line(l, at, next);
                at = next;
            }
        } else {
            add_line(l, at, start);
            at = start;
            if (k) at = start = q[1];
        }
    }
    add_line(l, at, start);
}
static int by_x(const void *a, const void *b) {
    double x = ((const Line *)a)->x, y = ((const Line *)b)->x;
    return x < y ? -1 : x > y;
}
void path_cover(const Path *p, Mat m, bool evenodd, Area box, CoverRow *row, void *ctx) {
    if (area_empty(box)) return;
    double bounds[4];
    if (!path_bounds(p, m, bounds) || !(bounds[3] > box.y0) || !(bounds[1] < box.y1) || !(bounds[2] > box.x0) || !(bounds[0] < box.x1)) return;
    Lines l = {.top = box.y0, .bottom = box.y1};
    path_lines(p, m, &l);
    if (!l.v.n || !work(30 * (i64)l.v.n + 20 * (i64)(box.y1 - box.y0))) { vec_free(&l.v); return; }
    // Lines in the order they start, by counting
    int rows = (box.y1 - box.y0) * SUB, base = box.y0 * SUB, width = box.x1 - box.x0, first = rows;
    int *begin = xcalloc((size_t)rows + 1, sizeof *begin);
    for (int i = 0; i < l.v.n; i++) begin[CLAMP(l.v.v[i].y0 - base, 0, rows - 1) + 1]++;
    for (int i = 0; i < rows; i++) { if (begin[i + 1] && i < first) first = i; begin[i + 1] += begin[i]; }
    Line *sorted = xmalloc((size_t)l.v.n * sizeof *sorted), *act = xmalloc((size_t)l.v.n * sizeof *act); // act: those on this row
    int *fill = xmalloc((size_t)rows * sizeof *fill);
    memcpy(fill, begin, (size_t)rows * sizeof *fill);
    for (int i = 0; i < l.v.n; i++) sorted[fill[CLAMP(l.v.v[i].y0 - base, 0, rows - 1)]++] = l.v.v[i];
    int *diff = xcalloc((size_t)width + 2, sizeof *diff), n = 0;
    u8 *cover = xmalloc((size_t)width);
    bool go = true;
    for (int y = first / SUB; y < rows / SUB && go; y++) {
        int lo = width, hi = -1;
        for (int sub = y * SUB; sub < (y + 1) * SUB; sub++) {
            int fresh = begin[sub + 1] - begin[sub], keep = 0;
            i64 steps = 0;
            for (int i = 0; i < n && go; i++) { // drop what has ended, keep the rest in order of x
                if (act[i].y1 <= sub + base) continue;
                int j = keep++;
                if (j != i) act[j] = act[i];
                if (!j || act[j - 1].x <= act[j].x) continue;
                Line e = act[j];
                for (; j > 0 && act[j - 1].x > e.x; j--) act[j] = act[j - 1];
                act[j] = e;
                if ((steps += keep - j) > 1 << 20) { go = work(3 * steps); steps = 0; }
            }
            n = keep;
            if (fresh) { // those that start here, put in order and then among the others
                Line *add = sorted + begin[sub];
                if (fresh > 1) qsort(add, (size_t)fresh, sizeof *add, by_x);
                for (int i = n - 1, j = fresh - 1, k = n + fresh - 1; j >= 0; k--) act[k] = i >= 0 && act[i].x > add[j].x ? act[i--] : add[j--];
                n += fresh;
            }
            if (!(go = go && work(7 * (i64)n + 3 * steps + 120 * (i64)fresh + 5))) break;
            for (int i = 0, wind = 0; i < n; i++) {
                bool was = evenodd ? wind & 1 : wind != 0;
                wind += act[i].dir;
                bool is = evenodd ? wind & 1 : wind != 0;
                double x = act[i].x - box.x0;
                act[i].x += act[i].dx;
                if (was == is) continue;
                int fx = x <= 0 ? 0 : x >= width ? width << 8 : (int)(x * 256), px = fx >> 8, part = fx & 255, sign = is ? 1 : -1;
                diff[px] += sign * (256 - part); // everything right of x is covered, or no longer
                diff[px + 1] += sign * part;
                lo = MIN(lo, px);
                hi = MAX(hi, px);
            }
        }
        if (hi >= lo) {
            work(2 * (hi - lo) + 10);
            int sum = 0, end = MIN(hi + 1, width - 1);
            for (int x = lo; x <= end; x++) {
                sum += diff[x];
                diff[x] = 0;
                cover[x] = (u8)((sum * 255 + 2048) >> 12);
            }
            diff[width] = diff[width + 1] = 0;
            if (lo <= end) row(ctx, y + box.y0, lo + box.x0, end - lo + 1, cover + lo);
        }
        if (!n && begin[(y + 1) * SUB] == l.v.n) break;
    }
    vec_free(&l.v);
    free(begin);
    free(sorted);
    free(act);
    free(fill);
    free(diff);
    free(cover);
}

// ── Strokes ─────────────────────────────────────────────────────
// Every piece of a line, every corner and every end is a small convex shape;
// all turn the same way, so filled together they become one.
typedef struct { const Stroke *s; Mat m; Path *out; double r, step; } Pen;
typedef struct { Pt p; bool smooth; } Joint;
typedef Vec(Joint) Joints;

static void pen_shape(Pen *w, const Pt *p, int n) {
    if (!work(30 * n)) return;
    double area = 0;
    for (int i = 0; i < n; i++) { const Pt *a = &p[i], *b = &p[(i + 1) % n]; area += a->x * b->y - b->x * a->y; }
    for (int i = 0; i < n; i++) {
        Pt q = p[area < 0 ? n - 1 - i : i];
        mat_apply(&w->m, &q.x, &q.y);
        if (i) path_line(w->out, q.x, q.y);
        else path_move(w->out, q.x, q.y);
    }
    path_close(w->out);
}
static void pen_fan(Pen *w, Pt c, double from, double span) { // a piece of cake
    Pt p[66];
    int n = CLAMP((int)ceil(fabs(span) / w->step), 1, 64);
    p[0] = c;
    for (int i = 0; i <= n; i++) p[i + 1] = (Pt){c.x + w->r * cos(from + span * i / n), c.y + w->r * sin(from + span * i / n)};
    pen_shape(w, p, n + 2);
}
static void pen_join(Pen *w, Pt c, Pt u, Pt v, Join join) { // u, v: directions in and out
    double cross = u.x * v.y - u.y * v.x, dot = u.x * v.x + u.y * v.y, side = cross > 0 ? -1 : 1, r = w->r * side;
    if (fabs(cross) < 1e-6 && dot > 0) return;
    if (join == JOIN_ROUND) { // the outer side lies at right angles to both directions
        double from = atan2(u.x * side, -u.y * side), span = atan2(cross, dot);
        pen_fan(w, c, from, span);
        return;
    }
    Pt a = {c.x - u.y * r, c.y + u.x * r}, b = {c.x - v.y * r, c.y + v.x * r}, p[4] = {c, a, b};
    double half = sqrt(MAX(0, (1 + dot) / 2)); // of the turn: 1 / half is how far the point sticks out
    if (join == JOIN_MITER && half > 1e-6 && 1 / half <= w->s->miter) {
        Pt mid = {(a.x + b.x) / 2 - c.x, (a.y + b.y) / 2 - c.y};
        double k = 1 / (half * half);
        p[2] = (Pt){c.x + mid.x * k, c.y + mid.y * k};
        p[3] = b;
        pen_shape(w, p, 4);
    } else pen_shape(w, p, 3);
}
static void pen_cap(Pen *w, Pt c, Pt u) { // u points outwards
    if (w->s->cap == CAP_BUTT) return;
    if (w->s->cap == CAP_ROUND) { pen_fan(w, c, atan2(-u.x, u.y), M_PI); return; }
    double r = w->r;
    Pt p[4] = {{c.x - u.y * r, c.y + u.x * r}, {c.x + u.y * r, c.y - u.x * r}, {c.x + (u.y + u.x) * r, c.y - (u.x - u.y) * r}, {c.x + (u.x - u.y) * r, c.y + (u.y + u.x) * r}};
    pen_shape(w, p, 4);
}
static void pen_run(Pen *w, const Joint *q, int n, bool closed) {
    Pt first = {0}, last = {0};
    int drawn = 0;
    for (int i = 0; i + 1 < n; i++) {
        Pt a = q[i].p, b = q[i + 1].p;
        double dx = b.x - a.x, dy = b.y - a.y, len = hypot(dx, dy);
        if (!(len > 1e-9)) continue;
        Pt u = {dx / len, dy / len};
        double ox = -u.y * w->r, oy = u.x * w->r;
        pen_shape(w, (Pt[]){{a.x + ox, a.y + oy}, {b.x + ox, b.y + oy}, {b.x - ox, b.y - oy}, {a.x - ox, a.y - oy}}, 4);
        if (drawn++) pen_join(w, a, last, u, q[i].smooth ? JOIN_ROUND : w->s->join);
        else first = u;
        last = u;
    }
    if (!drawn) { // a dot: shown when the ends have a shape
        if (n && w->s->cap != CAP_BUTT) { pen_cap(w, q[0].p, (Pt){1, 0}); pen_cap(w, q[0].p, (Pt){-1, 0}); }
    } else if (closed) pen_join(w, q[0].p, last, first, w->s->join);
    else { pen_cap(w, q[0].p, (Pt){-first.x, -first.y}); pen_cap(w, q[n - 1].p, last); }
}
static void pen_line(Pen *w, Joints *j, bool closed) {
    const Stroke *s = w->s;
    double total = 0;
    for (int i = 0; i < s->dashes; i++) total += s->dash[i];
    double length = 0;
    for (int i = 0; i + 1 < j->n; i++) length += hypot(j->v[i + 1].p.x - j->v[i].p.x, j->v[i + 1].p.y - j->v[i].p.y);
    if (!s->dashes || !(total > 0) || length / total * s->dashes > 100000) { pen_run(w, j->v, j->n, closed); return; }
    // Find where in the pattern the line starts
    double left = fmod(s->phase, total * 2);
    if (left < 0) left += total * 2;
    int k = 0;
    while (left >= s->dash[k % s->dashes] && k < 2 * s->dashes) left -= s->dash[k++ % s->dashes];
    left = s->dash[k % s->dashes] - left;
    Joints run = {0};
    if (j->n && !(k & 1)) vec_push(&run, j->v[0]);
    for (int i = 0; i + 1 < j->n; i++) {
        Pt a = j->v[i].p, b = j->v[i + 1].p;
        double len = hypot(b.x - a.x, b.y - a.y), at = 0;
        while (len - at > left && work(50)) {
            at += left;
            Joint cut = {{a.x + (b.x - a.x) * at / len, a.y + (b.y - a.y) * at / len}, false};
            if (!(k & 1)) { vec_push(&run, cut); pen_run(w, run.v, run.n, false); }
            run.n = 0;
            if (++k & 1) {} else vec_push(&run, cut);
            left = s->dash[k % s->dashes];
        }
        left -= len - at;
        if (!(k & 1)) vec_push(&run, j->v[i + 1]);
    }
    if (run.n > 1) pen_run(w, run.v, run.n, false);
    vec_free(&run);
}
void path_stroke(const Path *p, const Stroke *s, Mat m, Path *out) {
    double scale = MAX(mat_scale(m), 1e-9), r = s->width / 2;
    Pen w = {.s = s, .m = m, .out = out, .r = r, .step = CLAMP(2 * acos(1 - MIN(1, 0.1 / MAX(r * scale, 0.1))), 0.05, M_PI / 4)};
    Joints j = {0};
    const float *pt = p->pt;
    bool closed = false;
    for (int i = 0; i <= p->n && work(20); i++) {
        char op = i < p->n ? (char)p->op[i] : 'M';
        if (op == 'M' || op == 'Z') {
            closed = op == 'Z';
            if (closed && j.n) vec_push(&j, ((Joint){j.v[0].p, false}));
            if (j.n > 1) pen_line(&w, &j, closed);
            j.n = 0;
            if (closed || i == p->n) continue;
        }
        Pt q[4] = {j.n ? j.v[j.n - 1].p : (Pt){0}};
        for (int k = 1; k <= (op == 'C' ? 3 : 1); k++, pt += 2) q[k] = (Pt){pt[0], pt[1]};
        if (op != 'C') { vec_push(&j, ((Joint){q[1], false})); continue; }
        int n = curve_steps(q, 0.1 / scale);
        if (r * scale > 2) n = (int)MIN(300, n + r * scale / 8); // wide pens show the corners of the outer side
        for (int k = 1; k <= n; k++) vec_push(&j, ((Joint){k < n ? curve_at(q, (double)k / n) : q[3], k < n}));
    }
    vec_free(&j);
}

// ── Clips ───────────────────────────────────────────────────────
Area area_and(Area a, Area b) { return (Area){MAX(a.x0, b.x0), MAX(a.y0, b.y0), MIN(a.x1, b.x1), MIN(a.y1, b.y1)}; }
Area area_of(const double b[4]) {
    enum { FAR = 1 << 24 };
    return (Area){(int)floor(CLAMP(b[0], -FAR, FAR)), (int)floor(CLAMP(b[1], -FAR, FAR)), (int)ceil(CLAMP(b[2], -FAR, FAR)), (int)ceil(CLAMP(b[3], -FAR, FAR))};
}
Clip clip_copy(const Clip *c) {
    Clip o = *c;
    if (!c->cover) return o;
    size_t n = (size_t)(c->box.x1 - c->box.x0) * (size_t)(c->box.y1 - c->box.y0);
    work((i64)n / 16);
    o.cover = xmalloc(n);
    memcpy(o.cover, c->cover, n);
    return o;
}
void clip_free(Clip *c) { free(c->cover); c->cover = NULL; }
static void clip_row(void *ctx, int y, int x, int n, const u8 *cover) {
    Clip *c = ctx;
    memcpy(c->cover + (size_t)(y - c->box.y0) * (size_t)(c->box.x1 - c->box.x0) + (size_t)(x - c->box.x0), cover, (size_t)n);
}
bool path_is_rect(const Path *p, Mat m, double b[4]) {
    if (p->n < 4 || p->n > 6 || p->op[0] != 'M' || p->op[1] != 'L' || p->op[2] != 'L' || p->op[3] != 'L') return false;
    if (p->n == 5 && p->op[4] != 'Z' && !(p->op[4] == 'L' && p->pt[8] == p->pt[0] && p->pt[9] == p->pt[1])) return false;
    if (p->n == 6 && (p->op[4] != 'L' || p->op[5] != 'Z' || p->pt[8] != p->pt[0] || p->pt[9] != p->pt[1])) return false;
    const float *q = p->pt;
    bool a = q[1] == q[3] && q[2] == q[4] && q[5] == q[7] && q[6] == q[0], c = q[0] == q[2] && q[3] == q[5] && q[4] == q[6] && q[7] == q[1];
    bool straight = (fabs(m.b) < 1e-9 && fabs(m.c) < 1e-9) || (fabs(m.a) < 1e-9 && fabs(m.d) < 1e-9);
    return (a || c) && straight && path_bounds(p, m, b);
}
Clip clip_path(const Clip *old, const Path *p, Mat m, bool evenodd) {
    double b[4];
    if (!path_bounds(p, m, b)) return (Clip){{old->box.x0, old->box.y0, old->box.x0, old->box.y0}, NULL};
    bool plain = path_is_rect(p, m, b);
    if (plain) b[0] += 0.02, b[1] += 0.02, b[2] -= 0.02, b[3] -= 0.02; // whole pixels, and none for a hair's breadth
    Clip c = {area_and(old->box, area_of(b)), NULL};
    if (area_empty(c.box)) { c.box.x1 = c.box.x0; c.box.y1 = c.box.y0; return c; }
    if (plain && !old->cover) return c;
    size_t w = (size_t)(c.box.x1 - c.box.x0), h = (size_t)(c.box.y1 - c.box.y0);
    work((i64)(w * h) * (old->cover ? 2 : 1) / 2);
    c.cover = xcalloc(w, h);
    if (plain) memset(c.cover, 255, w * h);
    else path_cover(p, m, evenodd, c.box, clip_row, &c);
    if (old->cover) for (size_t y = 0; y < h; y++) {
        const u8 *o = old->cover + ((size_t)(c.box.y0 - old->box.y0) + y) * (size_t)(old->box.x1 - old->box.x0) + (size_t)(c.box.x0 - old->box.x0);
        for (size_t x = 0; x < w; x++) c.cover[y * w + x] = (u8)((c.cover[y * w + x] * o[x] + 127) / 255);
    }
    return c;
}

// ── Mixing colours ──────────────────────────────────────────────
Canvas canvas_new(Area b) {
    Canvas c = {b.x0, b.y0, MAX(0, b.x1 - b.x0), MAX(0, b.y1 - b.y0), NULL};
    if ((i64)c.w * c.h > MAX_PIXELS || !work(2 * (i64)c.w * c.h)) c.w = c.h = 0;
    c.px = xcalloc((size_t)c.w * (size_t)c.h, 4);
    return c;
}
void canvas_free(Canvas *c) { free(c->px); c->px = NULL; }
static inline u32 scale_px(u32 c, u32 a) { // a 0..255
    u32 rb = (c & 0xFF00FF) * a + 0x800080, ag = (c >> 8 & 0xFF00FF) * a + 0x800080;
    rb = (rb + (rb >> 8 & 0xFF00FF)) >> 8 & 0xFF00FF;
    ag = (ag + (ag >> 8 & 0xFF00FF)) & 0xFF00FF00u;
    return rb | ag;
}
static float lum(const float *c) { return 0.3f * c[0] + 0.59f * c[1] + 0.11f * c[2]; }
static void set_lum(float *c, float l) {
    float d = l - lum(c);
    for (int i = 0; i < 3; i++) c[i] += d;
    float lo = MIN(c[0], MIN(c[1], c[2])), hi = MAX(c[0], MAX(c[1], c[2]));
    if (lo < 0) for (int i = 0; i < 3; i++) c[i] = l + (c[i] - l) * l / (l - lo);
    if (hi > 1) for (int i = 0; i < 3; i++) c[i] = l + (c[i] - l) * (1 - l) / (hi - l);
}
static void set_sat(float *c, float s) {
    float lo = MIN(c[0], MIN(c[1], c[2])), hi = MAX(c[0], MAX(c[1], c[2]));
    for (int i = 0; i < 3; i++) c[i] = hi > lo ? (c[i] - lo) * s / (hi - lo) : 0;
}
static float sat(const float *c) { return MAX(c[0], MAX(c[1], c[2])) - MIN(c[0], MIN(c[1], c[2])); }
static float blend_one(Blend m, float b, float s) { // b below, s on top
    switch (m) {
    case BL_MULTIPLY: return b * s;
    case BL_SCREEN: return b + s - b * s;
    case BL_OVERLAY: return blend_one(BL_HARD, s, b);
    case BL_DARKEN: return MIN(b, s);
    case BL_LIGHTEN: return MAX(b, s);
    case BL_DODGE: return b <= 0 ? 0 : s >= 1 ? 1 : MIN(1, b / (1 - s));
    case BL_BURN: return b >= 1 ? 1 : s <= 0 ? 0 : 1 - MIN(1, (1 - b) / s);
    case BL_HARD: return s <= .5f ? b * 2 * s : blend_one(BL_SCREEN, b, 2 * s - 1);
    case BL_SOFT: return s <= .5f ? b - (1 - 2 * s) * b * (1 - b) : b + (2 * s - 1) * ((b <= .25f ? ((16 * b - 12) * b + 4) * b : sqrtf(b)) - b);
    case BL_DIFFERENCE: return fabsf(b - s);
    case BL_EXCLUSION: return b + s - 2 * b * s;
    default: return s;
    }
}
static u32 blended(Blend m, u32 below, u32 top) { // what `top` becomes before it is laid over `below`
    float ab = (float)(below >> 24) / 255, as = (float)(top >> 24) / 255, b[3], s[3], r[3];
    if (ab <= 0 || as <= 0) return top;
    for (int i = 0; i < 3; i++) b[i] = MIN(1, (float)(below >> (16 - 8 * i) & 255) / 255 / ab), s[i] = MIN(1, (float)(top >> (16 - 8 * i) & 255) / 255 / as);
    if (m < BL_HUE) for (int i = 0; i < 3; i++) r[i] = blend_one(m, b[i], s[i]);
    else {
        memcpy(r, m == BL_HUE || m == BL_COLOR ? s : b, sizeof r);
        if (m == BL_HUE) set_sat(r, sat(b));
        if (m == BL_SATURATION) set_sat(r, sat(s));
        set_lum(r, lum(m == BL_LUMINOSITY ? s : b));
    }
    u32 o = top & 0xFF000000u;
    for (int i = 0; i < 3; i++) o |= (u32)CLAMP(((1 - ab) * s[i] + ab * r[i]) * as * 255 + .5f, 0, 255) << (16 - 8 * i);
    return o;
}

// ── Painting rows ───────────────────────────────────────────────
typedef struct { Canvas *c; const Paint *p; u32 solid, *line; u8 *cover; u32 alpha; } Painter;
static void paint_row(void *ctx, int y, int x, int n, const u8 *cover) {
    const Painter *w = ctx;
    const Paint *p = w->p;
    work(n * (p->blend != BL_NORMAL ? 60 : p->shade ? 9 : w->solid >> 24 == 255 ? 2 : 6));
    u32 *d = w->c->px + (size_t)(y - w->c->y) * (size_t)w->c->w + (x - w->c->x);
    if (p->clip && p->clip->cover) {
        const Clip *k = p->clip;
        const u8 *q = k->cover + (size_t)(y - k->box.y0) * (size_t)(k->box.x1 - k->box.x0) + (x - k->box.x0);
        for (int i = 0; i < n; i++) w->cover[i] = (u8)((cover[i] * q[i] + 127) / 255);
        cover = w->cover;
    }
    if (p->mask) {
        const Canvas *k = p->mask;
        bool in = y >= k->y && y < k->y + k->h;
        for (int i = 0; i < n; i++) {
            u32 a = in && x + i >= k->x && x + i < k->x + k->w ? k->px[(size_t)(y - k->y) * (size_t)k->w + (size_t)(x + i - k->x)] >> 24 : 0;
            w->cover[i] = (u8)((cover[i] * a + 127) / 255);
        }
        cover = w->cover;
    }
    if (!p->shade && p->blend == BL_NORMAL) {
        u32 s = w->solid, opaque = s >> 24 == 255;
        for (int i = 0; i < n; i++) {
            if (!cover[i]) continue;
            if (cover[i] == 255 && opaque) { d[i] = s; continue; }
            u32 t = scale_px(s, cover[i]);
            d[i] = t + scale_px(d[i], 255 - (t >> 24));
        }
        return;
    }
    if (p->shade) p->shade(p->ctx, x, y, n, w->line);
    for (int i = 0; i < n; i++) {
        if (!cover[i]) continue;
        u32 t = p->shade ? w->line[i] : w->solid, a = p->shade ? (cover[i] * w->alpha + 127) / 255 : cover[i];
        if (!(t >> 24)) continue;
        if (p->blend != BL_NORMAL) t = blended(p->blend, d[i], t);
        if (a != 255) t = scale_px(t, a);
        d[i] = t + scale_px(d[i], 255 - (t >> 24));
    }
}
static Painter painter(Canvas *c, const Paint *p) {
    return (Painter){.c = c, .p = p, .solid = premul(p->color >> 16 & 255, p->color >> 8 & 255, p->color & 255, p->color >> 24),
                     .line = p->shade ? xmalloc((size_t)c->w * 4) : NULL, .cover = xmalloc((size_t)c->w), .alpha = (u32)lrintf(CLAMP(p->alpha, 0, 1) * 255)};
}
static Area paint_box(const Canvas *c, const Paint *p) { return p->clip ? area_and(canvas_area(c), p->clip->box) : canvas_area(c); }
void canvas_fill(Canvas *c, const Path *p, Mat m, bool evenodd, const Paint *paint) {
    Area b = paint_box(c, paint);
    if (area_empty(b)) return;
    Painter w = painter(c, paint);
    path_cover(p, m, evenodd, b, paint_row, &w);
    free(w.line);
    free(w.cover);
}
void canvas_area_fill(Canvas *c, Area b, const Paint *paint) {
    b = area_and(b, paint_box(c, paint));
    if (area_empty(b)) return;
    Painter w = painter(c, paint);
    u8 *full = xmalloc((size_t)(b.x1 - b.x0));
    memset(full, 255, (size_t)(b.x1 - b.x0));
    for (int y = b.y0; y < b.y1 && work(20); y++) paint_row(&w, y, b.x0, b.x1 - b.x0, full);
    free(full);
    free(w.line);
    free(w.cover);
}
static void layer_shade(const void *ctx, int x, int y, int n, u32 *out) {
    const Canvas *l = ctx;
    memcpy(out, l->px + (size_t)(y - l->y) * (size_t)l->w + (x - l->x), (size_t)n * 4);
}
void canvas_layer(Canvas *c, const Canvas *layer, const Paint *how) {
    Paint p = *how;
    p.shade = layer_shade;
    p.ctx = layer;
    canvas_area_fill(c, canvas_area(layer), &p);
}

// ── Pictures ────────────────────────────────────────────────────
typedef struct { const Image *im; Mat inv; float ku, kv; } Sampler; // ku, kv: how steep the change from pixel to pixel is
static inline u32 mix_px(u32 a, u32 b, u32 t) { // t 0..256
    u32 rb = ((a & 0xFF00FF) * (256 - t) + (b & 0xFF00FF) * t) >> 8 & 0xFF00FF;
    u32 ag = ((a >> 8 & 0xFF00FF) * (256 - t) + (b >> 8 & 0xFF00FF) * t) & 0xFF00FF00u;
    return rb | ag;
}
static void sample(const void *ctx, int x, int y, int n, u32 *out) {
    const Sampler *s = ctx;
    const Image *im = s->im;
    work(15 * n);
    for (int i = 0; i < n; i++) {
        double px = x + i + .5, py = y + .5;
        mat_apply(&s->inv, &px, &py);
        double u = CLAMP(px - .5, 0, im->w - 1), v = CLAMP(py - .5, 0, im->h - 1);
        int x0 = (int)u, y0 = (int)v, x1 = MIN(x0 + 1, im->w - 1), y1 = MIN(y0 + 1, im->h - 1);
        float fu = CLAMP(((float)(u - x0) - .5f) * s->ku + .5f, 0, 1), fv = CLAMP(((float)(v - y0) - .5f) * s->kv + .5f, 0, 1);
        const u32 *a = im->px + (size_t)y0 * (size_t)im->w, *b = im->px + (size_t)y1 * (size_t)im->w;
        u32 tu = (u32)(fu * 256), tv = (u32)(fv * 256);
        out[i] = mix_px(mix_px(a[x0], a[x1], tu), mix_px(b[x0], b[x1], tu), tv);
    }
}
void canvas_image(Canvas *c, const Image *im, Mat m, bool crisp, bool snap, const Paint *how) {
    double b[4], sx = hypot(m.a, m.b), sy = hypot(m.c, m.d);
    Path square = {0};
    path_rect(&square, 0, 0, im->w, im->h);
    path_bounds(&square, m, b);
    Area area = paint_box(c, how);
    Image *small = NULL;
    if (!isfinite(sx) || !isfinite(sy) || !(b[2] > area.x0 && b[0] < area.x1 && b[3] > area.y0 && b[1] < area.y1)) goto out;
    bool upright = snap && fabs(m.b) * im->w < .05 && fabs(m.c) * im->h < .05;
    Area to = {0};
    if (upright) {
        double e = .05, grown[4] = {b[0] + e, b[1] + e, b[2] - e, b[3] - e};
        to = area_of(grown);
        if (to.x1 <= to.x0) to.x0 = area_of(b).x0, to.x1 = to.x0 + 1;
        if (to.y1 <= to.y0) to.y0 = area_of(b).y0, to.y1 = to.y0 + 1;
        bool fx = m.a < 0, fy = m.d < 0;
        m = (Mat){(double)(to.x1 - to.x0) / im->w * (fx ? -1 : 1), 0, 0, (double)(to.y1 - to.y0) / im->h * (fy ? -1 : 1), fx ? to.x1 : to.x0, fy ? to.y1 : to.y0};
        sx = fabs(m.a);
        sy = fabs(m.d);
    }
    if (sx < .999 || sy < .999) { // make it smaller first, each pixel counting for its share
        int w = MAX(1, (int)lrint(im->w * MIN(sx, 1))), h = MAX(1, (int)lrint(im->h * MIN(sy, 1)));
        small = image_scale(im, w, h);
        if (!small) goto out;
        m = mat_mul((Mat){(double)im->w / w, 0, 0, (double)im->h / h, 0, 0}, m);
        im = small;
        sx = hypot(m.a, m.b);
        sy = hypot(m.c, m.d);
    }
    Sampler s = {.im = im, .ku = crisp ? (float)MAX(sx, 1) : 1, .kv = crisp ? (float)MAX(sy, 1) : 1};
    if (!mat_inv(m, &s.inv)) goto out;
    Paint p = *how;
    p.shade = sample;
    p.ctx = &s;
    if (upright) canvas_area_fill(c, to, &p);
    else {
        path_clear(&square);
        path_rect(&square, 0, 0, im->w, im->h);
        canvas_fill(c, &square, m, false, &p);
    }
out:
    image_free(small);
    path_free(&square);
}

// ── Gradients ───────────────────────────────────────────────────
void gradient_shade(const void *ctx, int x, int y, int n, u32 *out) {
    const Gradient *g = ctx;
    work(15 * n);
    double dx = g->x1 - g->x0, dy = g->y1 - g->y0, dr = g->r1 - g->r0, len = dx * dx + dy * dy, a = len - dr * dr;
    for (int i = 0; i < n; i++) {
        double px = x + i + .5, py = y + .5, t = 0;
        mat_apply(&g->inv, &px, &py);
        px -= g->x0;
        py -= g->y0;
        bool none = false;
        if (!g->radial) t = len > 0 ? (px * dx + py * dy) / len : 1;
        else { // the last circle through this point: |p - t d| = r0 + t dr
            double b = px * dx + py * dy + g->r0 * dr, c = px * px + py * py - g->r0 * g->r0, root[2];
            if (fabs(a) < 1e-9 * (len + dr * dr) + 1e-30) {
                if (fabs(b) < 1e-30) none = true;
                root[0] = root[1] = none ? 0 : c / (2 * b);
            } else {
                double q = b * b - a * c;
                if (q < 0) none = true;
                q = none ? 0 : sqrt(q);
                root[0] = (b + q) / a;
                root[1] = (b - q) / a;
                if (a < 0) { double s = root[0]; root[0] = root[1]; root[1] = s; }
            }
            if (!none) {
                none = true;
                for (int k = 0; k < 2 && none; k++) {
                    t = root[k];
                    if (g->r0 + t * dr < 0 || (g->stop0 && t < 0) || (g->stop1 && t > 1)) continue;
                    none = false;
                }
            }
        }
        if (none || !isfinite(t) || (g->stop0 && t < 0) || (g->stop1 && t > 1)) { out[i] = 0; continue; }
        if (g->spread == SPREAD_REPEAT) t -= floor(t);
        else if (g->spread == SPREAD_REFLECT) { t = fabs(fmod(t, 2)); if (t > 1) t = 2 - t; }
        out[i] = g->colors[(int)(CLAMP(t, 0, 1) * 255 + .5)];
    }
}
