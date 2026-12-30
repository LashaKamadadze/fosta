// Tables, as browsers do them: columns share the width by what is in them.
#include "html/layout.h"
#include <math.h>

static float gap_x(const Box *x) { return x->st->collapse ? 0 : x->st->spacing_h; }
static float gap_y(const Box *x) { return x->st->collapse ? 0 : x->st->spacing_v; }

static int by_span(const void *a, const void *b) { return ((const Cell *)a)->cs - ((const Cell *)b)->cs; }

// A cell over several columns asks for more than they have: who gives
static void spread(Table *t, const Cell *c, float *v, float need, bool is_min) {
    float have = 0, auto_max = 0, all_max = 0;
    int autos = 0;
    for (int k = c->col; k < c->col + c->cs; k++) {
        have += v[k];
        all_max += t->max[k];
        if (!t->pct[k] && !t->fix[k]) autos++, auto_max += t->max[k];
    }
    float more = need - have;
    if (more <= 0.01f) return;
    for (int k = c->col; k < c->col + c->cs; k++) {
        bool a = !t->pct[k] && !t->fix[k];
        if (autos && !a) continue;
        float share = autos ? (auto_max > 0 ? t->max[k] / auto_max : 1 / (float)autos) : all_max > 0 ? t->max[k] / all_max : 1 / (float)c->cs;
        v[k] += more * share;
        if (is_min) t->max[k] = MAX(t->max[k], v[k]);
    }
}
void table_measure(Lay *l, Box *x) {
    Table *t = x->table;
    int n = t->cols;
    float gap = gap_x(x), around = x->pl + x->pr + (n ? gap * (float)(n + 1) : 0);
    if (!t->ready) {
        t->ready = true;
        t->min = xcalloc((size_t)(n * 5 + t->rows.n + 1), sizeof(float));
        t->max = t->min + n; t->pct = t->max + n; t->fix = t->pct + n; t->w = t->fix + n; t->rowh = t->w + n;
        for (int k = 0; k < n; k++) {
            Dim d = t->colw[k];
            if (d.kind && d.pct > 0) t->pct[k] = MIN(d.pct, 100);
            else if (d.kind && d.px > 0) t->fix[k] = t->max[k] = d.px;
        }
        Vec(Cell) wide = {0};
        for (int i = 0; i < t->cells.n; i++) {
            Cell *c = &t->cells.v[i];
            intrinsic(l, c->box);
            if (c->cs > 1) { vec_push(&wide, *c); continue; }
            const Dim w = c->box->st->width;
            float e = c->box->st->border_box ? 0 : c->box->pl + c->box->pr, min = c->box->min_c;
            if (c->box->st->min_w.kind && c->box->st->min_w.pct == 0) min = MAX(min, c->box->st->min_w.px + e);
            t->min[c->col] = MAX(t->min[c->col], min);
            if (w.kind && w.pct > 0) t->pct[c->col] = MAX(t->pct[c->col], MIN(w.pct, 100));
            if (w.kind && w.pct == 0 && w.px > 0) {
                float f = MAX(w.px + e, min);
                t->fix[c->col] = MAX(t->fix[c->col], f);
                t->max[c->col] = MAX(t->max[c->col], f);
            } else t->max[c->col] = MAX(t->max[c->col], MAX(c->box->max_c, min));
        }
        for (int k = 0; k < n; k++) if (t->fix[k] > 0) t->max[k] = t->fix[k] = MAX(t->fix[k], t->min[k]);
        if (wide.n > 1) qsort(wide.v, (size_t)wide.n, sizeof *wide.v, by_span);
        for (int i = 0; i < wide.n; i++) {
            const Cell *c = &wide.v[i];
            const Dim w = c->box->st->width;
            float e = c->box->st->border_box ? 0 : c->box->pl + c->box->pr, inner = gap * (float)(c->cs - 1), pct = 0;
            int free_ = 0;
            for (int k = c->col; k < c->col + c->cs; k++) pct += t->pct[k], free_ += !t->pct[k];
            if (w.kind && w.pct > pct && free_) for (int k = c->col; k < c->col + c->cs; k++) if (!t->pct[k]) t->pct[k] = (w.pct - pct) / (float)free_;
            spread(t, c, t->min, c->box->min_c - inner, true);
            spread(t, c, t->max, MAX(w.kind && w.pct == 0 ? w.px + e : c->box->max_c, c->box->min_c) - inner, false);
        }
        vec_free(&wide);
        float sum = 0;
        for (int k = 0; k < n; k++) {
            t->max[k] = MAX(t->max[k], t->min[k]);
            if (sum + t->pct[k] > 100) t->pct[k] = MAX(100 - sum, 0);
            sum += t->pct[k];
        }
        float lo = 0, hi = 0, rest = 0, by_pct = 0;
        for (int k = 0; k < n; k++) {
            lo += t->min[k];
            hi += t->max[k];
            if (t->pct[k] > 0) by_pct = MAX(by_pct, t->max[k] * 100 / t->pct[k]); else rest += t->max[k];
        }
        if (sum > 0) hi = MAX(hi, MAX(by_pct, rest > 0 ? (sum < 99.5f ? rest * 100 / (100 - sum) : 1e5f) : 0));
        t->lo = lo + around;
        t->hi = MIN(hi, 1e5f) + around;
        if (t->caption) { intrinsic(l, t->caption); t->lo = MAX(t->lo, t->caption->min_c); }
    }
    const Dim w = x->st->width;
    x->min_c = x->st->fixed_table && w.kind && w.pct > 0 ? around : t->lo; // its columns do not ask what is in them
    x->max_c = MAX(t->hi, t->lo);
    if (w.kind && w.pct == 0 && w.px > 0) x->min_c = x->max_c = MAX(w.px + (x->st->border_box ? 0 : x->pl + x->pr), x->st->fixed_table ? 0 : t->lo);
}
float table_fit(Lay *l, Box *x, float want, bool given) {
    if (!x->table->ready) table_measure(l, x);
    const Table *t = x->table;
    if (given && x->st->fixed_table) return MAX(want, x->pl + x->pr);
    if (!given) want = MIN(want, t->hi);
    return MAX(want, t->lo);
}

static void columns(Box *x, float room) { // room: for the columns alone
    Table *t = x->table;
    int n = t->cols;
    float *w = t->w;
    if (x->st->fixed_table && x->st->width.kind) {
        float used = 0;
        int open = 0;
        for (int k = 0; k < n; k++) w[k] = t->colw[k].kind ? dim_px(t->colw[k], room, 0) : -1;
        for (int i = 0; i < t->cells.n && t->cells.v[i].row == 0; i++) {
            const Cell *c = &t->cells.v[i];
            const Dim d = c->box->st->width;
            if (!d.kind) continue;
            float each = (dim_px(d, room, 0) + (d.pct > 0 || c->box->st->border_box ? 0 : c->box->pl + c->box->pr)) / (float)c->cs;
            for (int k = c->col; k < c->col + c->cs; k++) if (w[k] < 0) w[k] = each;
        }
        for (int k = 0; k < n; k++) if (w[k] < 0) open++; else used += w[k];
        for (int k = 0; k < n; k++) {
            if (w[k] < 0) w[k] = MAX(room - used, 0) / (float)open;
            else if (!open && used > 0) w[k] *= room / used;
        }
        return;
    }
    float left = room;
    for (int k = 0; k < n; k++) w[k] = t->min[k], left -= w[k];
    if (left <= 0) return;
    // First the shares, then the fixed widths, then what the content would like
    for (int kind = 0; kind < 3 && left > 0.01f; kind++) {
        float want = 0;
#define TARGET(k) (kind == 0 ? (t->pct[k] > 0 ? t->pct[k] / 100 * room : 0) : t->pct[k] > 0 ? 0 : (kind == 1) == (t->fix[k] > 0) ? t->max[k] : 0)
        for (int k = 0; k < n; k++) want += MAX(TARGET(k) - w[k], 0);
        if (want <= 0) continue;
        float part = MIN(left / want, 1);
        for (int k = 0; k < n; k++) { float m = MAX(TARGET(k) - w[k], 0) * part; w[k] += m; left -= m; }
#undef TARGET
    }
    if (left <= 0.01f) return;
    // Still room: columns without a wish take it, then the fixed ones, then all
    for (int kind = 0; kind < 3; kind++) {
        float sum = 0;
        int m = 0;
#define TAKES(k) (kind == 0 ? !t->pct[k] && !t->fix[k] : kind == 1 ? !t->pct[k] : true)
        for (int k = 0; k < n; k++) if (TAKES(k)) sum += kind == 2 ? t->pct[k] : t->max[k], m++;
        if (!m || (kind < 2 && sum <= 0 && m < n)) continue; // empty columns do not grow while others can
        for (int k = 0; k < n; k++) if (TAKES(k)) w[k] += left * (sum > 0 ? (kind == 2 ? t->pct[k] : t->max[k]) / sum : 1 / (float)m);
        return;
#undef TAKES
    }
}

void table_layout(Lay *l, Box *x) {
    Table *t = x->table;
    if (!t->ready) table_measure(l, x);
    float gx = gap_x(x), gy = gap_y(x);
    int n = t->cols, rows = t->rows.n;
    columns(x, MAX(x->w - x->pl - x->pr - gx * (float)(n + 1), 0));
    float top = 0;
    if (t->caption) {
        width_set(l, t->caption, x->w, false);
        layout_inside(l, t->caption, NULL, 0, 0);
        t->caption->x = t->caption->y = 0;
        top = t->caption->h;
    }
    Vec(float) at = {0}; // left edge of every column
    float cx = x->pl + gx;
    for (int k = 0; k < n; k++) { vec_push(&at, cx); cx += t->w[k] + gx; }
    vec_push(&at, cx);
    float *base = xcalloc((size_t)rows + 1, sizeof *base);
    for (int r = 0; r < rows; r++) {
        const Dim h = t->rows.v[r]->st->height;
        t->rowh[r] = h.kind && h.pct == 0 ? h.px : 0;
    }
    for (int i = 0; i < t->cells.n; i++) {
        const Cell *c = &t->cells.v[i];
        Box *b = c->box;
        b->w = MAX(at.v[c->col + c->cs] - gx - at.v[c->col], 0);
        edges(b, x->w);
        layout_inside(l, b, NULL, 0, 0);
        b->drop = 0;
        if (b->st->valign == VA_BASELINE && b->base >= 0) base[c->row] = MAX(base[c->row], b->base);
    }
    for (int pass = 0; pass < 2; pass++) for (int i = 0; i < t->cells.n; i++) { // single rows first
        const Cell *c = &t->cells.v[i];
        Box *b = c->box;
        if ((c->rs > 1) != pass) continue;
        float h = b->h;
        if (b->st->valign == VA_BASELINE && b->base >= 0) h += base[c->row] - b->base;
        if (pass) {
            float have = gy * (float)(c->rs - 1);
            for (int r = c->row; r < c->row + c->rs; r++) have += t->rowh[r];
            if (h > have) { // shared by the rows it covers
                float full = have - gy * (float)(c->rs - 1), more = h - have;
                if (full > 0) for (int r = c->row; r < c->row + c->rs; r++) t->rowh[r] += more * t->rowh[r] / full;
                else t->rowh[c->row + c->rs - 1] += more;
            }
        } else t->rowh[c->row] = MAX(t->rowh[c->row], h);
    }
    float sum = 0, frame = x->pt + x->pb + (rows ? gy * (float)(rows + 1) : 0);
    for (int r = 0; r < rows; r++) sum += t->rowh[r];
    const Dim want = x->st->height.kind ? x->st->height : x->st->min_h;
    if (want.kind && want.pct == 0 && rows) {
        float more = want.px + (x->st->border_box ? 0 : x->pt + x->pb) - frame - sum;
        if (more > 0) for (int r = 0; r < rows; r++) t->rowh[r] += sum > 0 ? more * t->rowh[r] / sum : more / (float)rows;
    }
    float y = top + x->pt + gy;
    x->base = -1;
    for (int r = 0; r < rows; r++) {
        Box *b = t->rows.v[r];
        b->x = x->pl + gx;
        b->y = y;
        b->w = MAX(x->w - x->pl - x->pr - 2 * gx, 0);
        b->h = t->rowh[r];
        y += b->h + gy;
    }
    for (int i = 0; i < t->cells.n; i++) {
        const Cell *c = &t->cells.v[i];
        Box *b = c->box, *row = t->rows.v[c->row];
        float natural = b->full, h = t->rowh[c->row];
        for (int r = c->row + 1; r < c->row + c->rs; r++) h += t->rowh[r] + gy;
        b->x = (x->st->dir ? x->w - at.v[c->col] - b->w : at.v[c->col]) - row->x;
        b->y = 0;
        b->h = h;
        switch (b->st->valign) {
        case VA_MIDDLE: b->drop = (h - natural) / 2; break;
        case VA_BOTTOM: b->drop = h - natural; break;
        case VA_BASELINE: b->drop = b->base >= 0 ? base[c->row] - b->base : 0; break;
        default: break;
        }
        b->drop = MAX(b->drop, 0);
        if (x->base < 0 && c->row == 0 && b->base >= 0) x->base = row->y + b->base + b->drop;
    }
    free(base);
    vec_free(&at);
    x->h = rows ? y + x->pb : MAX(top + x->pt + x->pb, want.kind && want.pct == 0 ? want.px : 0);
}
