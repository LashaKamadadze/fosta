// Layout: widths from the outside in, heights from the inside out.
#include "html/layout.h"
#include <math.h>

float dim_px(Dim v, float of, float otherwise) { return v.kind == D_LEN ? v.px + v.pct / 100 * of : otherwise; }

float box_height_of_line(const Style *st, float *asc, float *desc) {
    TextStyle ts = text_style(st);
    float a = text_ascent(ts), d = text_descent(ts), h;
    if (st->line_kind == LH_FACTOR) h = st->line * st->size;
    else if (st->line_kind == LH_PX) h = st->line;
    else h = MAX(a + d, st->size * 1.17f);
    float lead = (h - a - d) / 2;
    *asc = a + lead;
    *desc = d + lead;
    return h;
}
void edges(Box *x, float cw) {
    const Style *s = x->st;
    float *pad[4] = {&x->pt, &x->pr, &x->pb, &x->pl};
    for (int i = 0; i < 4; i++) *pad[i] = MAX(0, dim_px(s->pad[i], cw, 0)) + s->bwidth[i];
    x->ml = dim_px(s->margin[LEFT], cw, 0);
    x->mr = dim_px(s->margin[RIGHT], cw, 0);
    if (x->kind == BX_TABLE && s->collapse) x->pt = x->pr = x->pb = x->pl = 0; // the cells draw that border
}

// ── Margins that run together ───────────────────────────────────
static Margin margin_of(Dim v, float cw, bool quirk) {
    float m = dim_px(v, cw, 0);
    return (Margin){MAX(m, 0), MIN(m, 0), quirk};
}
static Margin join(Margin a, Margin b) {
    return (Margin){MAX(a.pos, b.pos), MIN(a.neg, b.neg), b.pos > a.pos ? b.quirk : a.pos > b.pos ? a.quirk : a.quirk && b.quirk};
}
static float value(Margin m) { return m.pos + m.neg; }
static bool in_flow(const Box *x) { return !x->abs && !x->floats; }
static bool holds_nothing(Box *x) { // both margins of an empty block meet
    if (x->nothing) return x->nothing == 1;
    const Style *s = x->st;
    bool r = x->kind == BX_BLOCK && !x->bfc && !s->height.kind && !s->min_h.kind && !x->marker && s->bwidth[TOP] + s->bwidth[BOTTOM] <= 0 &&
             s->pad[TOP].px <= 0 && s->pad[TOP].pct <= 0 && s->pad[BOTTOM].px <= 0 && s->pad[BOTTOM].pct <= 0;
    for (Box *c = x->first; r && c; c = c->next) if (in_flow(c) && !holds_nothing(c)) r = false;
    x->nothing = r ? 1 : 2;
    return r;
}
static Margin top_margin(Box *x, float cw) {
    if (x->kind == BX_LINES) return (Margin){0};
    if (x->top_cw == cw) return x->top;
    edges(x, cw);
    Margin m = margin_of(x->st->margin[TOP], cw, x->st->quirk_mt);
    if (x->kind == BX_BLOCK && !x->bfc && x->pt <= 0) for (Box *c = x->first; c; c = c->next) {
        if (!in_flow(c)) continue;
        if (c->kind == BX_LINES) break;
        m = join(m, top_margin(c, cw));
        if (!holds_nothing(c)) break;
        m = join(m, margin_of(c->st->margin[BOTTOM], cw, c->st->quirk_mb));
    }
    x->top_cw = cw;
    return x->top = m;
}
static Margin bottom_margin(Box *x, float cw) {
    if (x->kind == BX_LINES) return (Margin){0};
    if (x->bottom_cw == cw) return x->bottom;
    Margin m = margin_of(x->st->margin[BOTTOM], cw, x->st->quirk_mb);
    if (x->kind == BX_BLOCK && !x->bfc && x->pb <= 0 && !x->st->height.kind) {
        Box *last = NULL;
        for (Box *c = x->first; c; c = c->next) if (in_flow(c) && !holds_nothing(c)) last = c;
        if (last) m = join(m, bottom_margin(last, cw));
    }
    x->bottom_cw = cw;
    return x->bottom = m;
}

// ── Pictures ────────────────────────────────────────────────────
static void natural(const Box *x, float zoom, float *w, float *h) { // what the picture would like to be
    *w = (float)x->img.w * zoom, *h = (float)x->img.h * zoom;
}
static bool alt_line(const Box *x) { return !x->img.w && *x->img.alt; }
static void image_size(Lay *l, Box *x, float cw) {
    const Style *s = x->st;
    float nw, nh, z = l->d->zoom;
    natural(x, z, &nw, &nh);
    edges(x, cw);
    float ex = x->pl + x->pr, ey = x->pt + x->pb;
    bool has_w = s->width.kind && (s->width.pct == 0 || cw > 0), has_h = s->height.kind && s->height.pct == 0;
    float w = dim_px(s->width, cw, 0) - (s->border_box && has_w ? ex : 0), h = has_h ? s->height.px - (s->border_box ? ey : 0) : 0;
    float ratio = nw > 0 && nh > 0 ? nh / nw : 0;
    const char *aw = attr_get(x->node, A_width), *ah = attr_get(x->node, A_height);
    if (!ratio && aw && ah && atof(aw) > 0 && atof(ah) > 0 && !strchr(aw, '%') && !strchr(ah, '%')) ratio = (float)(atof(ah) / atof(aw));
    if (!has_w && !has_h) {
        w = nw, h = nh;
        if (!x->img.w) { // not here: room for its description
            TextStyle ts = {.size = CLAMP(s->size, 11 * z, 14 * z), .weight = 400, .family = FAM_UI};
            w = alt_line(x) ? MIN(text_width(ts, x->img.alt, -1) + 36 * z, 320 * z) : x->blocked || x->pending ? 24 * z : 0;
            h = w > 0 ? 28 * z : 0;
        }
    } else if (!has_h) h = ratio ? w * ratio : x->img.w ? nh : w > 0 ? CLAMP(w * 0.3f, 28 * z, 120 * z) : 0;
    else if (!has_w) w = ratio ? h / ratio : x->img.w ? nw : MIN(h * 2, 200 * z);
    if (!x->img.w && !x->blocked && !x->pending && !alt_line(x) && !(has_w && has_h)) w = h = 0; // broken and silent
    float max = MIN(dim_px(s->max_w, cw, 1e9f), MAX(l->view - ex - MAX(x->ml, 0) - MAX(x->mr, 0), 16)), mh = s->max_h.pct == 0 ? dim_px(s->max_h, 0, 1e9f) : 1e9f;
    if (w > max) { if (ratio || !has_h) h = w > 0 ? h * max / w : h; w = max; }
    if (h > mh) { if (ratio && !has_w) w = h > 0 ? w * mh / h : w; h = mh; }
    w = MAX(w, dim_px(s->min_w, cw, 0));
    h = MAX(h, s->min_h.pct == 0 ? dim_px(s->min_h, 0, 0) : 0);
    x->w = CLAMP(w, 0, 20000) + ex;
    x->h = CLAMP(h, 0, 50000) + ey;
}

// ── Intrinsic widths ────────────────────────────────────────────
static void lines_intrinsic(Lay *l, Box *x) {
    float word = 0, line = 0, trail = 0, min = 0, max = 0;
    const Lines *L = x->lines;
#define WORD_END (min = MAX(min, word), word = 0)
#define LINE_END (WORD_END, max = MAX(max, line - trail), line = trail = 0)
    line = word = MAX(x->st->indent, 0);
    for (int i = 0; i < L->items.n; i++) {
        const Item *it = &L->items.v[i];
        Box *b = it->box;
        switch (it->kind) {
        case IT_TEXT: {
            bool wrap = b->st->ws != WS_NOWRAP && b->st->ws != WS_PRE;
            for (int k = 0; k < b->t.ntok; k++) {
                const Token *t = &b->t.tok[k];
                if (t->kind == TK_BREAK) { LINE_END; continue; }
                float w = t->kind == TK_TAB ? b->st->size * 4 : t->w;
                line += w;
                if (t->kind != TK_WORD) { trail += w; if (wrap) WORD_END; else word += w; continue; }
                trail = 0;
                if (t->brk) WORD_END;
                word += b->st->wbreak == WB_ANYWHERE && wrap ? MIN(w, b->st->size) : w;
            }
            break;
        }
        case IT_OPEN: case IT_CLOSE:
            if (it->cont) break;
            edges(b, 0);
            { float w = it->kind == IT_OPEN ? b->ml + b->pl : b->mr + b->pr; word += w; line += w; if (w > 0) trail = 0; }
            break;
        case IT_ATOM: case IT_FLOAT: {
            intrinsic(l, b);
            float m = b->ml + b->mr;
            if (it->kind == IT_ATOM) {
                bool wrap = x->st->ws != WS_NOWRAP;
                if (wrap) WORD_END;
                word += b->min_c + m;
                if (wrap) WORD_END;
                trail = 0;
            } else min = MAX(min, b->min_c + m);
            line += b->max_c + m;
            break;
        }
        case IT_BR: LINE_END; break;
        case IT_WBR: WORD_END; break;
        default: break;
        }
    }
    LINE_END;
    x->min_c = min;
    x->max_c = MAX(min, max);
}
void intrinsic(Lay *l, Box *x) {
    if (x->min_c >= 0) return;
    if (++l->depth > MAX_DEPTH * 3) { l->depth--; x->min_c = x->max_c = 0; return; }
    const Style *s = x->st;
    float min = 0, max = 0;
    switch (x->kind) {
    case BX_LINES: lines_intrinsic(l, x); l->depth--; return;
    case BX_IMAGE: {
        image_size(l, x, 0);
        max = x->w;
        // a share of the container can shrink to nothing
        min = (s->width.kind && s->width.pct > 0) || (s->max_w.kind && s->max_w.pct > 0) ? 0 : max;
        if (s->width.kind && s->width.pct > 0) { float nw, nh; natural(x, l->d->zoom, &nw, &nh); max = MIN(nw, l->view) + x->pl + x->pr; }
        x->min_c = min;
        x->max_c = max;
        l->depth--;
        return;
    }
    case BX_TABLE: edges(x, 0); table_measure(l, x); l->depth--; return;
    default: break;
    }
    edges(x, 0);
    float gaps = 0, floats = 0;
    bool row = x->kind == BX_FLEX && !s->fdir;
    int n = 0;
    for (Box *c = x->first; c; c = c->next) {
        if (c->abs) continue;
        intrinsic(l, c);
        float m = c->kind == BX_LINES ? 0 : c->ml + c->mr, cmin = c->min_c + m, cmax = c->max_c + m;
        if (row) {
            min = s->fwrap ? MAX(min, cmin) : min + cmin;
            max += cmax;
            gaps += n++ ? s->gap_x : 0;
        } else if (c->floats) {
            min = MAX(min, cmin);
            floats += cmax;
            max = MAX(max, floats);
        } else {
            if (c->st->clear) floats = 0;
            min = MAX(min, cmin);
            max = MAX(max, cmax + (c->bfc || c->kind == BX_LINES ? floats : 0));
            if (c->kind != BX_LINES || !floats) floats = 0;
        }
    }
    if (x->kind == BX_TOGGLE) min = max = 40 * l->d->zoom;
    float e = x->pl + x->pr;
    min += e + (s->fwrap ? 0 : gaps);
    max += e + gaps;
    if (x->kind != BX_CELL) {
        float add = s->border_box ? 0 : e;
        if (s->width.kind && s->width.pct == 0) min = max = MAX(s->width.px + add, e);
        if (s->max_w.kind && s->max_w.pct == 0) min = MIN(min, s->max_w.px + add), max = MIN(max, s->max_w.px + add);
        if (s->min_w.kind && s->min_w.pct == 0) min = MAX(min, s->min_w.px + add), max = MAX(max, s->min_w.px + add);
    }
    x->min_c = MAX(min, 0);
    x->max_c = MAX(max, x->min_c);
    l->depth--;
}
void width_set(Lay *l, Box *x, float cw, bool shrink) {
    if (x->kind == BX_LINES) { x->w = cw; x->ml = x->mr = 0; return; }
    if (x->kind == BX_IMAGE) { image_size(l, x, cw); return; }
    const Style *s = x->st;
    edges(x, cw);
    float e = x->pl + x->pr, add = s->border_box ? 0 : e, room = cw - x->ml - x->mr, w;
    bool given = s->width.kind == D_LEN;
    if (x->kind == BX_TABLE) {
        intrinsic(l, x);
        edges(x, cw);
        w = table_fit(l, x, given ? dim_px(s->width, cw, 0) : MIN(room, dim_px(s->max_w, cw, 1e9f)), given);
        if (s->max_w.kind && w > dim_px(s->max_w, cw, 0)) w = MAX(table_fit(l, x, dim_px(s->max_w, cw, 0), true), 0);
        if (s->min_w.kind && w < dim_px(s->min_w, cw, 0)) w = table_fit(l, x, dim_px(s->min_w, cw, 0), true);
        x->w = w;
        return;
    }
    if (given) w = MAX(dim_px(s->width, cw, 0) + add, e);
    else if (shrink) {
        intrinsic(l, x);
        edges(x, cw);
        w = MIN(x->max_c, MAX(x->min_c, room));
    } else w = room;
    if (s->max_w.kind) w = MIN(w, dim_px(s->max_w, cw, 0) + add);
    if (s->min_w.kind) w = MAX(w, dim_px(s->min_w, cw, 0) + add);
    x->w = CLAMP(w, e, 1e6f);
}

// ── Floats ──────────────────────────────────────────────────────
static void room_at(const Flow *f, float y, float h, float *left, float *right) {
    for (int i = 0; i < f->f.n; i++) {
        const Floated *b = &f->f.v[i];
        if (b->y >= y + MAX(h, 0.5f) || b->y + b->h <= y) continue;
        if (b->side == SIDE_LEFT) *left = MAX(*left, b->x + b->w); else *right = MIN(*right, b->x);
    }
}
static float next_edge(const Flow *f, float y) { // where the nearest float ends, or y
    float best = 1e9f;
    for (int i = 0; i < f->f.n; i++) {
        float e = f->f.v[i].y + f->f.v[i].h;
        if (e > y + 0.01f && e < best) best = e;
    }
    return best < 1e9f ? best : y;
}
static float clear_to(const Flow *f, int side, float y) {
    if (side & SIDE_LEFT) y = MAX(y, f->low[0]);
    if (side & SIDE_RIGHT) y = MAX(y, f->low[1]);
    return y;
}
// Lays out a float whose container starts at (fx, fy) in the flow and is cw wide; y0: not above this
static void place_float(Lay *l, Box *b, Flow *flow, float fx, float fy, float cw, float y0) {
    width_set(l, b, cw, true);
    layout_inside(l, b, NULL, 0, 0);
    float mt = dim_px(b->st->margin[TOP], cw, 0), mb = dim_px(b->st->margin[BOTTOM], cw, 0);
    float w = b->w + b->ml + b->mr, h = MAX(b->h + mt + mb, 0), y = fy + y0;
    if (b->st->clear) y = clear_to(flow, b->st->clear, y);
    for (int i = 0; i < flow->f.n; i++) y = MAX(y, flow->f.v[i].y); // never above an earlier one
    float left, right;
    for (int guard = 0; guard < 200; guard++) {
        left = fx, right = fx + cw;
        room_at(flow, y, h, &left, &right);
        if (right - left >= w - 0.1f || (left <= fx && right >= fx + cw)) break;
        float n = next_edge(flow, y);
        if (n <= y) break;
        y = n;
    }
    float x = b->st->floats == SIDE_LEFT ? left : right - w;
    flow->low[b->st->floats == SIDE_RIGHT] = MAX(flow->low[b->st->floats == SIDE_RIGHT], y + h);
    if (flow->f.n >= flow->sweep) { // those that ended above the text are of no more use
        int k = 0;
        for (int i = 0; i < flow->f.n; i++) if (flow->f.v[i].y + flow->f.v[i].h > fy + y0 || i == flow->f.n - 1) flow->f.v[k++] = flow->f.v[i];
        flow->f.n = k;
        flow->sweep = MIN(k * 2 + 16, 2000);
    }
    if (flow->f.n < 2000) vec_push(&flow->f, ((Floated){x, y, w, h, b->st->floats}));
    b->x = x - fx + b->ml;
    b->y = y - fy + mt;
}

// ── Lines ───────────────────────────────────────────────────────
typedef struct { int it, tk, off; } Place;
typedef struct {
    Lay *l;
    Box *x;
    Lines *L;
    Flow *flow;
    float fx, fy, cw;
    Place at;
    // The line being filled
    int first;           // its first piece
    float pen, trail, left, width, y;
    bool content, may;   // something is on it; the next thing may start a new one
    // The last place it could have ended
    bool bp, since;
    Place bp_at;
    int bp_frags;
    Frag bp_last;
    float bp_pen, bp_trail;
    Boxes open;
    int bp_open;
    Box *bp_stack[64];
    Boxes later;   // floats that did not fit beside the line
} Fill;

static Frag *frag_add(Fill *f, int kind, Box *b, float w) {
    vec_push(&f->L->frags, ((Frag){.box = b, .x = f->pen, .w = w, .kind = (u8)kind}));
    return &f->L->frags.v[f->L->frags.n - 1];
}
static void frag_text(Fill *f, Box *b, const Token *t, int off, int n, float w) {
    Frag *last = f->L->frags.n > f->first ? &f->L->frags.v[f->L->frags.n - 1] : NULL;
    if (last && !f->L->has_rtl && t->kind != TK_TAB && last->kind == FR_TEXT && last->box == b && last->at + last->n == t->at + off &&
        !last->hyphen && b->t.text[last->at] != '\t' && fabsf(last->x + last->w - f->pen) < 0.01f) {
        last->n += n;
        last->w += w;
    } else {
        last = frag_add(f, FR_TEXT, b, w);
        last->at = t->at + off;
        last->n = n;
        last->level = t->level;
        last->rtl = t->level & 1;
    }
    f->pen += w;
}
static void remember(Fill *f, Place at) { // the line may end before this place
    if (f->bp && !f->since) return;
    f->bp = true;
    f->since = false;
    f->bp_at = at;
    f->bp_frags = f->L->frags.n;
    if (f->L->frags.n) f->bp_last = f->L->frags.v[f->L->frags.n - 1];
    f->bp_pen = f->pen;
    f->bp_trail = f->trail;
    f->bp_open = MIN(f->open.n, COUNT(f->bp_stack));
    if (f->bp_open) memcpy(f->bp_stack, f->open.v, (size_t)f->bp_open * sizeof *f->bp_stack);
}
static bool decorated(const Style *s) {
    return s->bg >> 24 || s->grad || s->bg_url || s->bwidth[0] + s->bwidth[1] + s->bwidth[2] + s->bwidth[3] > 0;
}
static float shift_of(const Box *in, const Style *root) { // how far below the line's baseline this element's own is
    float dy = 0;
    for (int k = 0; in && k < 64; in = in->in, k++) {
        const Style *s = in->st, *p = in->in ? in->in->st : root;
        if (s->position == POS_RELATIVE) dy += s->inset[TOP].kind ? s->inset[TOP].px : -s->inset[BOTTOM].px;
        switch (s->valign) {
        case VA_SUB: dy += p->size * 0.18f; break;
        case VA_SUPER: dy -= p->size * 0.36f; break;
        case VA_LEN: dy -= s->valign_len.px + s->valign_len.pct / 100 * s->size * 1.2f; break;
        case VA_MIDDLE: dy += (s->size - p->size) * 0.36f - p->size * 0.02f; break;
        default: break;
        }
    }
    return dy;
}
static void atom_extent(const Box *b, const Style *root, float *asc, float *desc) {
    float mt = dim_px(b->st->margin[TOP], 0, 0), mb = dim_px(b->st->margin[BOTTOM], 0, 0), h = b->h + mt + mb, base = h;
    const Style *p = b->in ? b->in->st : root;
    if (b->kind == BX_TABLE) base = b->base >= 0 ? b->base + mt : h;
    else if (b->kind != BX_IMAGE && !b->st->clip) { float lb = last_base(b); base = lb >= 0 ? lb + mt : h; }
    switch (b->st->valign) {
    case VA_MIDDLE: *asc = h / 2 + p->size * 0.27f; break;
    case VA_SUB: *asc = base - p->size * 0.18f; break;
    case VA_SUPER: *asc = base + p->size * 0.36f; break;
    case VA_LEN: *asc = base + b->st->valign_len.px + b->st->valign_len.pct / 100 * p->size * 1.2f; break;
    case VA_TEXT_TOP: *asc = text_ascent(text_style(p)); break;
    case VA_TEXT_BOTTOM: *asc = h - text_descent(text_style(p)); break;
    default: *asc = base;
    }
    float s = shift_of(b->in, root);
    *asc -= s;
    *desc = h - *asc;
}

static void reorder(Fill *f, int from, int to) { // pieces as the eye meets them, from the order they are read
    enum { MAX_PIECES = 1000 };
    int n = to - from, base = f->L->rtl;
    if (n < 1 || n > MAX_PIECES) return;
    Frag *v = f->L->frags.v + from;
    static int order[MAX_PIECES];
    float x = 1e9f;
    int next = base, m = 0;
    for (int i = n - 1; i >= 0; i--) { // the room before a word goes with the word, the room behind it too
        if (v[i].kind == FR_GAP && !v[i].close) v[i].level = (u8)next;
        else if (v[i].kind == FR_TEXT || v[i].kind == FR_ATOM) next = v[i].level;
    }
    next = base;
    int top = base;
    for (int i = 0; i < n; i++) {
        if (v[i].kind == FR_BOX) continue;
        if (v[i].kind == FR_GAP && v[i].close) v[i].level = (u8)next; else next = v[i].level;
        x = MIN(x, v[i].x);
        top = MAX(top, v[i].level);
        order[m++] = i;
    }
    for (int i = m - 1; i >= 0 && v[order[i]].kind == FR_TEXT && v[order[i]].box->t.text[v[order[i]].at] == ' '; i--) v[order[i]].level = (u8)base;
    for (int lv = top; lv >= 1; lv--)
        for (int i = 0; i < m; i++) if (v[order[i]].level >= lv) {
            int j = i;
            while (j < m && v[order[j]].level >= lv) j++;
            for (int a = i, b = j - 1; a < b; a++, b--) { int t = order[a]; order[a] = order[b]; order[b] = t; }
            i = j;
        }
    for (int k = 0; k < m; k++) { v[order[k]].x = x; x += v[order[k]].w; }
    for (int i = 0; i < n; i++) if (v[i].kind == FR_BOX) {
        float a = 1e9f, z = -1e9f;
        for (int k = i + 1; k < (v[i].n > 0 ? MIN(v[i].n - from, n) : n); k++) if (v[k].kind != FR_BOX) a = MIN(a, v[k].x), z = MAX(z, v[k].x + v[k].w);
        if (a <= z) v[i].x = a, v[i].w = z - a;
        if (base) { bool t = v[i].open; v[i].open = v[i].close; v[i].close = t; }
    }
}

static void line_end(Fill *f, bool hard, const Style *br) {
    Lines *L = f->L;
    const Style *root = f->x->st;
    float asc = -1e9f, desc = -1e9f, tall = 0;
    int from = f->first, to = L->frags.n;
    // Spaces at the end hang out of the line
    if (to > from && f->trail > 0) {
        Frag *g = &L->frags.v[to - 1];
        if (g->kind == FR_TEXT && g->box->st->ws != WS_PRE && g->box->st->ws != WS_PRE_WRAP) {
            while (g->n && g->box->t.text[g->at + g->n - 1] == ' ') g->n--;
            g->w = MAX(g->w - f->trail, 0);
        }
    }
    float content = MAX(f->pen - f->trail, 0);
    bool own_text = !f->l->d->tree.quirks;
    const Box *seen = NULL;
    for (int i = from; i < to; i++) {
        Frag *g = &L->frags.v[i];
        float a, d;
        if (g->kind == FR_TEXT) {
            if (!g->box->in) { own_text = true; continue; }
            if (g->box->in == seen) continue; // the same as the piece before
            seen = g->box->in;
            box_height_of_line(g->box->st, &a, &d);
            float s = shift_of(g->box->in, root);
            a -= s, d += s;
        } else if (g->kind == FR_ATOM) {
            if (g->box->st->valign == VA_TOP || g->box->st->valign == VA_BOTTOM) {
                tall = MAX(tall, g->box->h + dim_px(g->box->st->margin[TOP], 0, 0) + dim_px(g->box->st->margin[BOTTOM], 0, 0));
                continue;
            }
            atom_extent(g->box, root, &a, &d);
        } else continue;
        asc = MAX(asc, a);
        desc = MAX(desc, d);
    }
    if (own_text || (asc < -1e8f && !tall)) {
        float a, d;
        box_height_of_line(asc < -1e8f && br && !own_text ? br : root, &a, &d);
        asc = MAX(asc, a);
        desc = MAX(desc, d);
    }
    if (asc < -1e8f) asc = tall, desc = 0;
    if (asc + desc < tall) desc = tall - asc;
    float h = MAX(asc + desc, 0), base = f->y + asc;
    // Across
    const Style *s = root;
    int al = s->align;
    bool rtl = L->rtl;
    float spare = f->width - content, off = 0;
    if (al == AL_START) al = rtl ? AL_RIGHT : AL_LEFT;
    else if (al == AL_END) al = rtl ? AL_LEFT : AL_RIGHT;
    if (L->has_rtl) reorder(f, from, to);
    if (spare > 0) {
        if (al == AL_CENTER || al == AL_WK_CENTER) off = spare / 2;
        else if (al == AL_RIGHT || al == AL_WK_RIGHT || (al == AL_JUSTIFY && rtl)) off = spare;
        else if (al == AL_JUSTIFY && !hard && !L->has_rtl) {
            int gaps = 0;
            for (int i = from; i < to; i++) {
                const Frag *g = &L->frags.v[i];
                if (g->kind == FR_TEXT) for (int k = 0; k < g->n; k++) gaps += g->box->t.text[g->at + k] == ' ';
            }
            float sp = gaps ? spare / (float)gaps : 0, add = 0;
            if (sp < s->size * 2) for (int i = from; i < to; i++) {
                Frag *g = &L->frags.v[i];
                g->x += add;
                if (g->kind != FR_TEXT) continue;
                int k0 = 0;
                for (int k = 0; k < g->n; k++) k0 += g->box->t.text[g->at + k] == ' ';
                g->sp = sp;
                g->w += sp * (float)k0;
                add += sp * (float)k0;
            }
        }
    }
    for (int i = from; i < to; i++) {
        Frag *g = &L->frags.v[i];
        g->x += f->left + off;
        if (g->kind == FR_ATOM) {
            float a, d, mt = dim_px(g->box->st->margin[TOP], 0, 0), mb = dim_px(g->box->st->margin[BOTTOM], 0, 0);
            atom_extent(g->box, root, &a, &d);
            float top = g->box->st->valign == VA_TOP ? f->y : g->box->st->valign == VA_BOTTOM ? f->y + h - g->box->h - mt - mb : base - a;
            g->box->x = g->x + g->box->ml;
            g->box->y = top + mt;
            g->y = top;
        } else g->y = base + shift_of(g->kind == FR_TEXT ? g->box->in : g->box, root);
    }
    vec_push(&L->lines, ((Line){f->y, h, base, f->left + off, content, from, to - from}));
    f->y += h;
}

static void line_begin(Fill *f, float want) { // how much room is beside the floats
    float strut_a, strut_d, h = box_height_of_line(f->x->st, &strut_a, &strut_d);
    f->left = 0;
    f->width = f->cw;
    if (f->flow && f->flow->f.n) for (int guard = 0; guard < 500; guard++) {
        float l = f->fx, r = f->fx + f->cw;
        room_at(f->flow, f->fy + f->y, h, &l, &r);
        f->left = l - f->fx;
        f->width = r - l;
        if (f->width >= want || (l <= f->fx && r >= f->fx + f->cw)) break;
        float n = next_edge(f->flow, f->fy + f->y);
        if (n <= f->fy + f->y) break;
        f->y = n - f->fy;
    }
    f->first = f->L->frags.n;
    f->pen = f->L->lines.n ? 0 : f->x->st->indent;
    f->trail = 0;
    f->content = f->may = f->bp = f->since = false;
    for (int i = 0; i < f->open.n; i++) if (decorated(f->open.v[i]->st)) { // elements that go on from the line above
        Frag *g = frag_add(f, FR_BOX, f->open.v[i], 0);
        g->n = -1;
    }
}
static void close_boxes(Fill *f) { // the decorated elements still open end with the line for now
    for (int i = f->first; i < f->L->frags.n; i++) {
        Frag *g = &f->L->frags.v[i];
        if (g->kind == FR_BOX && g->n == -1) g->w = MAX(f->pen - f->trail - g->x, 0);
    }
}
static void lines_layout(Lay *l, Box *x, Flow *flow, float fx, float fy) {
    Lines *L = x->lines;
    L->frags.n = L->lines.n = 0;
    Fill ff = {.l = l, .x = x, .L = L, .flow = flow, .fx = fx, .fy = fy, .cw = x->w}, *f = &ff;
    line_begin(f, 0);
    int n = L->items.n;
    const Style *br = x->st;
    while (f->at.it < n) {
        Item it = L->items.v[f->at.it];
        Box *b = it.box;
        float room = f->width;
        bool wrapped = false, hard = false;
        switch (it.kind) {
        case IT_TEXT: {
            const Style *s = b->st;
            bool wrap = s->ws != WS_NOWRAP && s->ws != WS_PRE, keep = s->ws == WS_PRE || s->ws == WS_PRE_WRAP;
            br = s;
            while (f->at.tk < b->t.ntok) {
                const Token *t = &b->t.tok[f->at.tk];
                if (t->kind == TK_BREAK) { f->at.tk++; hard = true; break; }
                if (t->kind == TK_SPACE || t->kind == TK_TAB) {
                    float w = t->w;
                    if (t->kind == TK_TAB) { float stop = s->size * 4.4f; w = stop - fmodf(f->pen, stop); if (w < s->size * 0.3f) w += stop; }
                    if (f->content || keep) frag_text(f, b, t, 0, t->n, w), f->trail += w;
                    if (keep) f->content = true;
                    f->may = wrap;
                    f->at.tk++;
                    continue;
                }
                if (((t->brk && !f->at.off) || f->may) && f->content) remember(f, f->at);
                f->may = false;
                int len = t->n - f->at.off;
                const char *word = b->t.text + t->at; // measured whole, once, however many lines it is cut into
                float done = f->at.off ? text_pos(text_style(s), word, t->n, f->at.off) : 0, w = MAX(t->w - done, 0);
                if (wrap && f->pen + w > room + 0.05f && !(f->cw < 1 && !f->content)) { // no room at all is a way to hide words, not a reason to cut them up
                    if (f->bp) { wrapped = true; break; }
                    if (!f->content && f->flow && f->width < f->cw - 0.5f && next_edge(f->flow, f->fy + f->y) > f->fy + f->y) { // below the float
                        L->frags.n = f->first;
                        line_begin(f, w);
                        room = f->width;
                        if (f->pen + w <= room + 0.05f) continue;
                    }
                    const char *p = word + f->at.off;
                    int fit = text_fit(text_style(s), word, t->n, done + MAX(room - f->pen, 0)) - f->at.off;
                    while (fit > 0 && fit < len && ((u8)p[fit] & 0xC0) == 0x80) fit--;
                    if (fit <= 0) {
                        if (f->content) { // nothing fits here: the rest starts a line of its own
                            wrapped = true;
                            f->bp = false;
                            break;
                        }
                        fit = text_next_cluster(p, len, 0); // one character at least, whole
                    }
                    if (fit < len) {
                        frag_text(f, b, t, f->at.off, fit, MAX(text_pos(text_style(s), word, t->n, f->at.off + fit) - done, 0));
                        f->trail = 0;
                        f->content = true;
                        f->at.off += fit;
                        wrapped = true;
                        f->bp = false;
                        break;
                    }
                }
                frag_text(f, b, t, f->at.off, len, w);
                f->trail = 0;
                f->content = f->since = true;
                f->at.tk++;
                f->at.off = 0;
            }
            if (!wrapped && f->at.tk >= b->t.ntok) f->at = (Place){f->at.it + 1, 0, 0};
            break;
        }
        case IT_OPEN:
            if (f->may && f->content) remember(f, f->at);
            if (!it.cont) edges(b, f->cw);
            {
                bool rtl = L->rtl;
                float before = it.cont ? 0 : rtl ? b->mr : b->ml, inner = it.cont ? 0 : rtl ? b->pr : b->pl;
                if (L->has_rtl && before != 0) frag_add(f, FR_GAP, b, before);
                f->pen += before;
                if (decorated(b->st)) { Frag *g = frag_add(f, FR_BOX, b, 0); g->n = -1; g->open = !it.cont; }
                if (L->has_rtl && inner > 0) frag_add(f, FR_GAP, b, inner);
                f->pen += inner;
                if (inner > 0) f->content = f->since = true, f->trail = 0;
            }
            vec_push(&f->open, b);
            br = b->st;
            f->at.it++;
            break;
        case IT_CLOSE:
            if (!it.cont) {
                float inner = L->rtl ? b->pl : b->pr;
                if (L->has_rtl && inner > 0) frag_add(f, FR_GAP, b, inner)->close = true;
                f->pen += inner;
            }
            for (int i = L->frags.n - 1; i >= f->first; i--) {
                Frag *g = &L->frags.v[i];
                if (g->kind != FR_BOX || g->box != b || g->n != -1) continue;
                g->w = f->pen - g->x;
                g->n = L->frags.n;
                g->close = !it.cont;
                break;
            }
            if (!it.cont) {
                float outer = L->rtl ? b->ml : b->mr;
                if (L->has_rtl && outer != 0) frag_add(f, FR_GAP, b, outer)->close = true;
                f->pen += outer;
            }
            for (int i = f->open.n - 1; i >= 0; i--) if (f->open.v[i] == b) { f->open.n = i; break; }
            f->at.it++;
            break;
        case IT_ATOM: {
            bool wrap = (b->in ? b->in->st : x->st)->ws != WS_NOWRAP;
            if ((f->may || wrap) && f->content) remember(f, f->at);
            width_set(l, b, f->cw, true);
            layout_inside(l, b, NULL, 0, 0);
            float w = b->w + b->ml + b->mr;
            if (f->pen + w > room + 0.05f && f->bp) { wrapped = true; break; }
            if (f->pen + w > room + 0.05f && !f->content && f->flow && f->width < f->cw - 0.5f && next_edge(f->flow, f->fy + f->y) > f->fy + f->y) {
                L->frags.n = f->first;
                line_begin(f, w);
            }
            frag_add(f, FR_ATOM, b, w)->level = b->level;
            f->pen += w;
            f->trail = 0;
            f->content = f->since = true;
            f->may = wrap;
            f->at.it++;
            break;
        }
        case IT_FLOAT:
            f->at.it++;
            if (!flow) break;
            width_set(l, b, f->cw, true);
            if (f->content && f->pen + b->w + b->ml + b->mr > room) { vec_push(&f->later, b); break; }
            place_float(l, b, flow, fx, fy, f->cw, f->y);
            {
                float a, d, h = box_height_of_line(x->st, &a, &d), le = fx, r = fx + f->cw;
                room_at(flow, fy + f->y, h, &le, &r);
                f->left = le - fx;
                f->width = r - le;
            }
            break;
        case IT_BR:
            hard = true;
            f->at.it++;
            break;
        case IT_ABS: b->x = f->left + f->pen; b->y = f->y; f->at.it++; break;
        default: f->may = true; f->at.it++;
        }
        if (!wrapped && !hard && f->at.it < n) continue;
        if (wrapped && f->bp) { // back to where it could end
            L->frags.n = f->bp_frags;
            if (f->bp_frags > f->first) L->frags.v[f->bp_frags - 1] = f->bp_last;
            f->pen = f->bp_pen;
            f->trail = f->bp_trail;
            f->at = f->bp_at;
            f->open.n = 0;
            for (int i = 0; i < f->bp_open; i++) vec_push(&f->open, f->bp_stack[i]);
            for (int i = f->first; i < L->frags.n; i++) { // elements that ended behind that place are open again
                Frag *o = &L->frags.v[i];
                if (o->kind == FR_BOX && o->n > L->frags.n) o->n = -1, o->close = false;
            }
            Frag *g = L->frags.n > f->first ? &L->frags.v[L->frags.n - 1] : NULL;
            if (g && g->kind == FR_TEXT) { // a soft hyphen shows now
                const Token *t = g->box->t.tok;
                int lo = 0, hi = g->box->t.ntok, e = g->at + g->n;
                while (lo < hi) { int mid = (lo + hi) / 2; if (t[mid].at + t[mid].n < e) lo = mid + 1; else hi = mid; }
                for (; lo < g->box->t.ntok && t[lo].at + t[lo].n == e; lo++) if (t[lo].soft) g->hyphen = true;
            }
        }
        if (!wrapped && !hard && !f->content && L->frags.n == f->first && L->lines.n) break; // nothing after the last break
        close_boxes(f);
        line_end(f, hard || !wrapped, br);
        if (hard && it.kind == IT_BR && b && b->st->clear && flow) f->y = MAX(f->y, clear_to(flow, b->st->clear, fy + f->y) - fy);
        for (int i = 0; i < f->later.n; i++) place_float(l, f->later.v[i], flow, fx, fy, f->cw, f->y);
        f->later.n = 0;
        if (f->at.it >= n) break;
        line_begin(f, 0);
    }
    vec_free(&f->open);
    vec_free(&f->later);
    x->h = L->lines.n ? L->lines.v[L->lines.n - 1].y + L->lines.v[L->lines.n - 1].h : 0;
    x->base = L->lines.n ? L->lines.v[0].base : -1;
}
float last_base(const Box *x) {
    if (x->kind == BX_LINES) return x->lines->lines.n ? x->lines->lines.v[x->lines->lines.n - 1].base : -1;
    if (x->kind == BX_IMAGE || x->kind == BX_RULE) return -1;
    if (x->kind == BX_TABLE || x->kind == BX_FLEX) return x->base;
    float r = -1;
    for (const Box *c = x->first; c; c = c->next) {
        float b = in_flow(c) ? last_base(c) : -1;
        if (b >= 0) r = c->y + b;
    }
    return r;
}

// ── Blocks ──────────────────────────────────────────────────────
static float height_for(const Lay *l, const Box *x, float content) { // with the padding
    const Style *s = x->st;
    float e = x->pt + x->pb, add = s->border_box || (l->quirks && x->kind == BX_CELL) ? 0 : e, h = content + e;
    if (s->height.kind && s->height.pct == 0) h = MAX(s->height.px + add, e);
    if (s->max_h.kind && s->max_h.pct == 0 && x->kind != BX_CELL) h = MIN(h, s->max_h.px + add);
    if (s->min_h.kind && s->min_h.pct == 0) h = MAX(h, s->min_h.px + add);
    return MAX(h, e);
}
static void block_layout(Lay *l, Box *x, Flow *flow, float fx, float fy) {
    const Style *s = x->st;
    float cw = MAX(x->w - x->pl - x->pr, 0), y = x->pt, bottom = x->pt;
    bool at_top = !x->bfc && x->kind == BX_BLOCK && x->pt == 0; // its first margin was already given away
    bool root = x == l->d->root, quirky = root || (x->kind == BX_CELL && l->d->tree.quirks);
    Margin m = {0};
    bool any = false;
    x->base = -1;
    for (Box *c = x->first; c; c = c->next) {
        if (c->abs) { c->x = x->pl; c->y = y + value(m); continue; }
        if (c->floats) { place_float(l, c, flow, fx + x->pl, fy, cw, y + (at_top ? 0 : value(m))); c->x += x->pl; continue; }
        if (c->kind == BX_LINES) {
            if (!at_top) y += value(m);
            m = (Margin){0};
            at_top = false;
            c->x = x->pl; c->y = y; c->w = cw;
            layout_inside(l, c, flow, fx + c->x, fy + y);
        } else {
            Margin t = top_margin(c, cw);
            if (!any && quirky && t.quirk) t.pos = 0;
            bool empty = holds_nothing(c);
            m = join(m, t);
            float cy = y + (at_top ? 0 : value(m));
            if (c->st->clear && flow) { float to = clear_to(flow, c->st->clear, fy + cy) - fy; if (to > cy) cy = to, m = (Margin){0}, y = cy; }
            width_set(l, c, cw, c->kind == BX_TABLE);
            float left = 0, room = cw;
            if (c->bfc && flow && flow->f.n) { // stands beside floats, or below them
                for (int guard = 0; guard < 500; guard++) {
                    float a = fx + x->pl, b = a + cw;
                    room_at(flow, fy + cy, 1, &a, &b);
                    left = a - fx - x->pl;
                    room = b - a;
                    if (room >= cw - 0.5f) break;
                    if (!c->st->width.kind || c->st->width.pct > 0) {
                        intrinsic(l, c);
                        if (room >= MIN(c->min_c + c->ml + c->mr, cw)) { width_set(l, c, room, c->kind == BX_TABLE); break; }
                    } else if (room >= c->w + c->ml + c->mr) break;
                    float e = next_edge(flow, fy + cy) - fy;
                    if (e <= cy) break;
                    cy = e;
                }
            }
            float spare = room - c->w - c->ml - c->mr;
            const Dim *mg = c->st->margin;
            bool al = mg[LEFT].kind == D_AUTO, ar = mg[RIGHT].kind == D_AUTO;
            if (spare > 0 && al && ar) c->ml = spare / 2;
            else if (spare > 0 && al) c->ml = spare;
            else if (spare > 0 && !ar) {
                if (s->align == AL_WK_CENTER) c->ml += spare / 2;
                else if (s->align == AL_WK_RIGHT || (s->dir && s->align != AL_WK_LEFT)) c->ml += spare;
            }
            c->x = x->pl + left + c->ml;
            c->y = cy;
            layout_inside(l, c, flow, fx + c->x, fy + cy);
            if (empty && c->h < 0.01f) {
                m = join(m, margin_of(c->st->margin[BOTTOM], cw, c->st->quirk_mb));
                continue;
            }
            y = cy;
            at_top = false;
            m = bottom_margin(c, cw);
        }
        y += c->h;
        bottom = y;
        if (x->base < 0 && c->base >= 0) x->base = c->y + c->base;
        any = true;
    }
    // The last margin leaves the block, unless something keeps it in
    if ((x->bfc || x->pb > 0 || s->height.kind) && any && !(quirky && m.quirk) && !(root && !l->d->designed)) bottom = MAX(bottom, bottom + value(m));
    if (x->bfc && flow) bottom = MAX(bottom, MAX(flow->low[0], flow->low[1]) - fy);
    x->full = bottom + x->pb;
    x->h = height_for(l, x, bottom - x->pt);
}

// ── Flex ────────────────────────────────────────────────────────
static float flex_vm(const Box *c, int side, float cw) { return dim_px(c->st->margin[side], cw, 0); }
static void flex_layout(Lay *l, Box *x) {
    const Style *s = x->st;
    float cw = MAX(x->w - x->pl - x->pr, 0);
    Vec(Box *) it = {0};
    for (Box *c = x->first; c; c = c->next) {
        if (c->abs) { c->x = x->pl; c->y = x->pt; continue; }
        vec_push(&it, c);
    }
    for (int i = 1; i < it.n && it.n < 2000; i++) { // by order, stable
        Box *c = it.v[i];
        int k = i;
        for (; k > 0 && it.v[k - 1]->st->forder > c->st->forder; k--) it.v[k] = it.v[k - 1];
        it.v[k] = c;
    }
    if (s->frev) for (int a = 0, b = it.n - 1; a < b; a++, b--) { Box *t = it.v[a]; it.v[a] = it.v[b]; it.v[b] = t; }
    x->base = -1;
    float y = x->pt;
    if (s->fdir) { // a column
        float total = 0;
        for (int i = 0; i < it.n; i++) {
            Box *c = it.v[i];
            int al = c->kind == BX_LINES ? s->items : c->st->self != FX_AUTO ? c->st->self : s->items;
            bool stretch = al == FX_STRETCH || al == FX_AUTO || al == FX_BASELINE;
            width_set(l, c, cw, !stretch || c->kind == BX_IMAGE);
            if (c->kind == BX_LINES && !stretch) { intrinsic(l, c); c->w = MIN(cw, c->max_c); }
            float spare = cw - c->w - c->ml - c->mr;
            bool la = c->kind != BX_LINES && !c->st->margin[LEFT].kind, ra = c->kind != BX_LINES && !c->st->margin[RIGHT].kind;
            c->x = x->pl + c->ml + (la && ra ? spare / 2 : la ? spare : al == FX_CENTER ? spare / 2 : al == FX_END ? spare : 0);
            layout_inside(l, c, NULL, 0, 0);
            if (i) y += s->gap_y;
            y += c->kind == BX_LINES ? 0 : flex_vm(c, TOP, cw);
            c->y = y;
            if (x->base < 0 && c->base >= 0) x->base = y + c->base;
            y += c->h + (c->kind == BX_LINES ? 0 : flex_vm(c, BOTTOM, cw));
        }
        total = y - x->pt;
        x->h = height_for(l, x, total);
        float spare = x->h - x->pt - x->pb - total;
        if (spare > 0.5f && (s->justify == FX_CENTER || s->justify == FX_END))
            for (int i = 0; i < it.n; i++) it.v[i]->y += s->justify == FX_CENTER ? spare / 2 : spare;
        vec_free(&it);
        return;
    }
    float *base = xcalloc((size_t)it.n + 1, sizeof *base);
    for (int i = 0; i < it.n; i++) {
        Box *c = it.v[i];
        intrinsic(l, c);
        const Dim b = c->kind == BX_LINES ? (Dim){0} : c->st->basis.kind ? c->st->basis : c->st->width;
        if (c->kind != BX_LINES) edges(c, cw);
        float e = c->kind == BX_LINES || c->st->border_box ? 0 : c->pl + c->pr;
        base[i] = b.kind && c->kind != BX_IMAGE ? MAX(dim_px(b, cw, 0) + e, c->kind == BX_LINES ? 0 : c->pl + c->pr) : c->max_c;
        if (c->kind != BX_LINES && c->st->max_w.kind) base[i] = MIN(base[i], dim_px(c->st->max_w, cw, 0) + e);
        if (c->kind != BX_LINES && c->st->min_w.kind) base[i] = MAX(base[i], dim_px(c->st->min_w, cw, 0) + e);
        if (c->kind == BX_LINES) c->ml = c->mr = 0;
    }
    for (int from = 0, line = 0; from < it.n; line++) {
        int to = from;
        float used = 0, grow = 0, shrink = 0;
        for (; to < it.n; to++) {
            float w = base[to] + it.v[to]->ml + it.v[to]->mr + (to > from ? s->gap_x : 0);
            if (s->fwrap && to > from && used + w > cw + 0.05f) break;
            used += w;
            if (it.v[to]->kind != BX_LINES) grow += it.v[to]->st->grow;
            shrink += (it.v[to]->kind == BX_LINES ? 1 : it.v[to]->st->shrink) * base[to];
        }
        float spare = cw - used;
        for (int i = from; i < to; i++) {
            Box *c = it.v[i];
            float w = base[i], e = c->kind == BX_LINES || c->st->border_box ? 0 : c->pl + c->pr;
            if (spare > 0 && grow > 0 && c->kind != BX_LINES) w += spare * c->st->grow / MAX(grow, 1);
            if (spare < 0 && shrink > 0) w += spare * (c->kind == BX_LINES ? 1 : c->st->shrink) * base[i] / shrink;
            if (spare < 0) w = MAX(w, MIN(c->min_c, base[i]));
            if (c->kind != BX_LINES && c->st->max_w.kind) w = MIN(w, dim_px(c->st->max_w, cw, 0) + e);
            c->w = MAX(w, 0);
        }
        float width = 0, tall = 0;
        int autos = 0;
        for (int i = from; i < to; i++) {
            Box *c = it.v[i];
            if (c->kind == BX_IMAGE) { float w = c->w; image_size(l, c, cw); if (w < c->w) { c->h *= w / c->w; c->w = w; } }
            else if (c->kind == BX_TABLE) c->w = table_fit(l, c, c->w, true), layout_inside(l, c, NULL, 0, 0);
            else layout_inside(l, c, NULL, 0, 0);
            width += c->w + c->ml + c->mr + (i > from ? s->gap_x : 0);
            float mv = c->kind == BX_LINES ? 0 : flex_vm(c, TOP, cw) + flex_vm(c, BOTTOM, cw);
            tall = MAX(tall, c->h + mv);
            if (c->kind != BX_LINES) autos += !c->st->margin[LEFT].kind + !c->st->margin[RIGHT].kind;
        }
        if (!s->fwrap) tall = MAX(tall, height_for(l, x, tall) - x->pt - x->pb);
        spare = MAX(cw - width, 0);
        int k = to - from;
        float px = x->pl, gap = s->gap_x, each = autos ? spare / (float)autos : 0;
        if (!autos) switch (s->justify) {
        case FX_CENTER: px += spare / 2; break;
        case FX_END: px += spare; break;
        case FX_BETWEEN: if (k > 1) gap += spare / (float)(k - 1); break;
        case FX_AROUND: px += spare / (float)k / 2; gap += spare / (float)k; break;
        case FX_EVENLY: px += spare / (float)(k + 1); gap += spare / (float)(k + 1); break;
        default: if (s->dir) px += spare;
        }
        if (line) y += s->gap_y;
        for (int i = from; i < to; i++) {
            Box *c = it.v[i];
            bool lines = c->kind == BX_LINES;
            int al = lines || c->st->self == FX_AUTO ? s->items : c->st->self;
            float mt = lines ? 0 : flex_vm(c, TOP, cw), mb = lines ? 0 : flex_vm(c, BOTTOM, cw), room = tall - mt - mb;
            if (i > from) px += gap;
            if (!lines && !c->st->margin[LEFT].kind) px += each;
            c->x = px + c->ml;
            px += c->ml + c->w + c->mr;
            if (!lines && !c->st->margin[RIGHT].kind) px += each;
            if ((al == FX_AUTO || al == FX_STRETCH) && !lines && !c->st->height.kind && c->kind != BX_IMAGE) c->h = MAX(c->h, room);
            c->y = y + mt + (al == FX_CENTER ? (room - c->h) / 2 : al == FX_END ? room - c->h : 0);
            if (x->base < 0 && c->base >= 0) x->base = c->y + c->base;
        }
        y += tall;
        from = to;
    }
    free(base);
    vec_free(&it);
    x->h = height_for(l, x, y - x->pt);
}

// ── Any box ─────────────────────────────────────────────────────
void layout_inside(Lay *l, Box *x, Flow *flow, float fx, float fy) {
    if (x->kind == BX_IMAGE) return;
    if (x->laid && x->avail == x->w && (x->bfc || x->kind == BX_TABLE || !flow || !flow->f.n)) { x->h = x->forced_h; return; }
    if (++l->depth > MAX_DEPTH * 3) { l->depth--; x->h = 0; return; }
    Flow own = {.low = {-1e9f, -1e9f}, .sweep = 16};
    bool fresh = !flow || x->bfc;
    if (fresh) flow = &own, fx = fy = 0;
    int before = flow->f.n;
    switch (x->kind) {
    case BX_LINES: lines_layout(l, x, flow, fx, fy); break;
    case BX_TABLE: table_layout(l, x); break;
    case BX_FLEX: flex_layout(l, x); break;
    case BX_RULE: x->h = height_for(l, x, 0); break;
    case BX_TOGGLE: x->h = 30 * l->d->zoom; x->w = MIN(x->w, 40 * l->d->zoom); break;
    default: block_layout(l, x, flow, fx, fy);
    }
    x->laid = (fresh || (!before && !flow->f.n)) && x->kind != BX_TOGGLE;
    x->avail = x->w;
    x->forced_h = x->h;
    vec_free(&own.f);
    l->depth--;
}

// ── Absolute boxes and what is drawn where ──────────────────────
static Rect cover(Rect a, Rect b) {
    if (b.w <= 0 || b.h <= 0) return a;
    if (a.w <= 0 || a.h <= 0) return b;
    float x = MIN(a.x, b.x), y = MIN(a.y, b.y);
    return rect(x, y, MAX(a.x + a.w, b.x + b.w) - x, MAX(a.y + a.h, b.y + b.h) - y);
}
typedef struct { float x, y, w, h; } Host; // the positioned box around, from the letter's corner
static void finish(Lay *l, Box *x, float ax, float ay, Host host);
static void finish_child(Lay *l, Box *x, Box *c, float ax, float ay, Host host) {
    if (c->abs) {
        width_set(l, c, host.w, true);
        const Style *s = c->st;
        bool lr = s->inset[LEFT].kind && s->inset[RIGHT].kind;
        if (lr && !s->width.kind && c->kind != BX_IMAGE) c->w = MAX(host.w - dim_px(s->inset[LEFT], host.w, 0) - dim_px(s->inset[RIGHT], host.w, 0) - c->ml - c->mr, 0);
        layout_inside(l, c, NULL, 0, 0);
        float mt = dim_px(s->margin[TOP], host.w, 0), mb = dim_px(s->margin[BOTTOM], host.w, 0);
        if (s->inset[LEFT].kind) c->x = host.x + dim_px(s->inset[LEFT], host.w, 0) + c->ml - ax;
        else if (s->inset[RIGHT].kind) c->x = host.x + host.w - dim_px(s->inset[RIGHT], host.w, 0) - c->w - c->mr - ax;
        if (s->inset[TOP].kind) c->y = host.y + dim_px(s->inset[TOP], host.h, 0) + mt - ay;
        else if (s->inset[BOTTOM].kind) c->y = host.y + host.h - dim_px(s->inset[BOTTOM], host.h, 0) - c->h - mb - ay;
        c->x = CLAMP(c->x, -1e5f, 1e5f);
        c->y = CLAMP(c->y, -1e5f, 1e6f);
    } else if (c->kind != BX_LINES && c->st->position == POS_RELATIVE) {
        const Style *s = c->st;
        float dx = s->inset[LEFT].kind ? dim_px(s->inset[LEFT], x->w, 0) : -dim_px(s->inset[RIGHT], x->w, 0);
        float dy = s->inset[TOP].kind ? dim_px(s->inset[TOP], 0, 0) : -dim_px(s->inset[BOTTOM], 0, 0);
        c->dx = CLAMP(dx, -5000, 5000);
        c->dy = CLAMP(dy, -5000, 5000);
    }
    finish(l, c, ax + c->x + c->dx, ay + c->y + c->dy + x->drop, host);
    Rect k = c->ink;
    if (!x->st->clip || x->kind == BX_LINES) k.x += c->x + c->dx, k.y += c->y + c->dy + x->drop, x->ink = cover(x->ink, k);
}
static void finish(Lay *l, Box *x, float ax, float ay, Host host) {
    x->ink = rect(0, 0, x->w, x->h);
    if (x->marker) x->ink.x -= 60, x->ink.w += 60;
    if (x->kind != BX_LINES && x->st->has_shadow) {
        const Shadow *s = &x->st->shadow;
        float r = s->blur + MAX(s->spread, 0) + fabsf(s->x) + fabsf(s->y);
        x->ink = inset(x->ink, -r, -r);
    }
    if (x->kind != BX_LINES && (x->st->position || x == l->d->root)) host = (Host){ax, ay, x->w, x->h};
    if (x->kind == BX_LINES) {
        const Lines *L = x->lines;
        for (int i = 0; i < L->lines.n; i++) {
            const Line *n = &L->lines.v[i];
            x->ink = cover(x->ink, rect(n->x, n->y, n->w, n->h));
        }
        for (int i = 0; i < L->items.n; i++) if (L->items.v[i].kind >= IT_ATOM && L->items.v[i].kind != IT_BR && L->items.v[i].kind != IT_WBR) {
            finish_child(l, x, L->items.v[i].box, ax, ay, host);
        }
        return;
    }
    for (Box *c = x->first; c; c = c->next) finish_child(l, x, c, ax, ay, host);
    if (x->kind == BX_TABLE && x->table->caption) finish_child(l, x, x->table->caption, ax, ay, host);
}

void layout_root(Page *d, float width) {
    Lay l = {.d = d, .view = width, .quirks = d->tree.quirks};
    Box *r = d->root;
    edges(r, width);
    r->w = width;
    layout_inside(&l, r, NULL, 0, 0);
    finish(&l, r, 0, 0, (Host){0, 0, r->w, r->h});
}
