#include "ui/edit_int.h"
#include <math.h>

void lay_free(Lay *l) {
    if (!l) return;
    free(l->line);
    free(l->piece);
    free(l->first);
    free(l);
}

// ── What is shown for a paragraph ───────────────────────────────
const Para *shown_para(const Editor *e, int p) { return e->shown && p == e->shown_at ? e->shown : at(e, p); }
static int dots_before(const Para *p, int b) {
    int n = 0;
    for (int i = 0; i < b; i = text_next_cluster(p->s, p->n, i)) n++;
    return n;
}
#define DOT "•"
int to_shown(const Editor *e, Pos p) {
    if (!e->shown || p.p != e->shown_at) return p.b;
    if (e->opt.password) return dots_before(at(e, p.p), p.b) * 3;
    return p.b < e->c.b ? p.b : p.b == e->c.b ? p.b + e->pre_cursor : p.b + (int)e->pre.n;
}
static Pos from_shown(const Editor *e, int p, int b) {
    if (!e->shown || p != e->shown_at) return (Pos){p, b};
    const Para *q = at(e, p);
    if (e->opt.password) {
        int i = 0;
        for (int k = b / 3; k > 0 && i < q->n; k--) i = text_next_cluster(q->s, q->n, i);
        return (Pos){p, i};
    }
    return (Pos){p, b <= e->c.b ? b : MAX(e->c.b, b - (int)e->pre.n)};
}
static void make_shown(Editor *e) {
    para_unref(e->shown);
    e->shown = NULL;
    if (!e->pre.n && !e->opt.password) return;
    const Para *p = at(e, e->c.p);
    e->shown_at = e->c.p;
    if (e->opt.password) {
        e->shown = para_like(p);
        for (int i = dots_before(p, p->n) + (e->pre.n ? 1 : 0); i > 0; i--) para_add(e->shown, DOT, 3, 0);
        return;
    }
    Sty s = STY(e, para_sty_before(p, e->c.b));
    s.flags |= ST_UNDERLINE;
    s.pic = 0;
    s.pic_w = 0;
    e->shown = para_cut(p, 0, e->c.b);
    para_add(e->shown, e->pre.p, (int)e->pre.n, sty_of(e, s));
    para_append(e->shown, p, e->c.b, p->n);
}

// ── Styles ──────────────────────────────────────────────────────
TextStyle lay_style(const Editor *e, const Para *p, int sty) {
    const Sty *s = &STY(e, sty);
    bool heading = p->kind >= P_H1 && p->kind <= P_H3;
    float size = e->base.size;
    TextStyle t = heading ? ui_type(e->ui, p->kind == P_H1 ? T_HERO : p->kind == P_H2 ? T_TITLE : T_HEAD) : e->base;
    if (p->kind == P_CODE || s->flags & ST_CODE) {
        float ratio = p->kind == P_CODE ? .88f : .92f;
        size = t.size;
        t = ui_type(e->ui, T_MONO);
        t.size = roundf(size * ratio * 2) / 2;
    }
    if (s->size > 0) { t.size = s->size * e->ui->text_scale; t.track = 0; }
    if (s->flags & (ST_SUP | ST_SUB)) t.size = roundf(t.size * 1.5f) / 2, t.track = 0;
    if (s->flags & ST_BOLD) t.weight = heading ? 700 : 600;
    if (s->flags & ST_ITALIC) t.italic = true;
    return t;
}
static TextStyle device(const Editor *e, TextStyle t) { t.size *= e->scale; t.track *= e->scale; return t; }
static void picture_size(const Editor *e, const Sty *s, float most, float *w, float *h) {
    const Picture *p = &e->pics.v[s->pic];
    float nw = p->im && p->nw > 0 ? p->nw : p->im ? (float)p->im->w : p->w > 0 ? p->w : 160, nh = p->im && p->nw > 0 ? p->nh : p->im ? (float)p->im->h : p->h > 0 ? p->h : 100;
    *w = MAX(8, MIN(s->pic_w > 0 ? s->pic_w : nw, most));
    *h = MAX(8, *w * nh / MAX(1, nw));
}

// ── Lines ───────────────────────────────────────────────────────
static float *adv;    // the width of every character, at its first byte
static int adv_cap;
static u8 *levels;

static void scratch(int n) {
    if (n <= adv_cap) return;
    adv_cap = MAX(n, adv_cap * 2);
    adv = xrealloc(adv, (size_t)adv_cap * sizeof *adv);
    levels = xrealloc(levels, (size_t)adv_cap);
}
static void measure(Editor *e, const Para *p, float most, bool mixed) {
    memset(adv, 0, (size_t)(p->n + 1) * sizeof *adv);
    for (int k = 0, f = 0; k < p->nspan; f = p->span[k++].end) {
        int end = p->span[k].end;
        const Sty *s = &STY(e, p->span[k].sty);
        if (s->pic) {
            float w, h;
            picture_size(e, s, most, &w, &h);
            for (int i = f; i < end; i += 3) adv[i] = w;
            continue;
        }
        TextStyle st = device(e, lay_style(e, p, p->span[k].sty));
        for (int i = f, j; i < end; i = j) {
            for (j = i + 1; j < end && (!mixed || levels[j] == levels[i]); j++) {}
            const Run *r = text_run_in(st, p->s, p->n, i, j, mixed && levels[i] & 1);
            for (int g = 0; g < r->n; g++) if (r->g[g].byte >= 0 && r->g[g].byte < j - i) adv[i + r->g[g].byte] += r->g[g].advance / e->scale;
        }
    }
}
static bool blank(const Para *p, int from, int to) {
    for (; from < to; from++) if (!strchr(" \n", p->s[from])) return false;
    return true;
}
static float line_width(const Para *p, int from, int to) { // without the spaces at its end
    float w = 0;
    while (to > from && strchr(" \n", p->s[to - 1])) to--;
    for (int i = from; i < to; i++) w += adv[i];
    return w;
}
static void line_height(Editor *e, const Para *p, Line *l, float most) {
    float up = 0, down = 0;
    for (int k = 0, f = 0; k < p->nspan || !k; f = p->nspan ? p->span[k].end : 0, k++) {
        int end = p->nspan ? p->span[k].end : 0, sty = p->nspan ? p->span[k].sty : p->sty;
        bool empty = l->from >= l->to;
        if (!empty && (end <= l->from || f >= l->to)) continue;
        if (empty && k + 1 < p->nspan) continue;
        const Sty *s = &STY(e, sty);
        if (s->pic && !empty) {
            float w, h;
            picture_size(e, s, most, &w, &h);
            up = MAX(up, h + 4);
            down = MAX(down, 6);
            continue;
        }
        TextStyle t = lay_style(e, p, sty);
        float a = text_ascent(device(e, t)) / e->scale, d = text_descent(device(e, t)) / e->scale;
        bool heading = p->kind >= P_H1 && p->kind <= P_H3;
        float h = t.size * (heading ? 1.3f : e->lead);
        if (p->kind != P_CODE && !heading) h = MAX(h, e->base.size * e->lead); // inline code does not pull lines together
        if (s->flags & ST_CODE && p->kind != P_CODE) h = e->base.size * e->lead;
        h = roundf(h);
        up = MAX(up, (h - a - d) / 2 + a);
        down = MAX(down, h - ((h - a - d) / 2 + a));
    }
    l->base = roundf(up * e->scale) / e->scale;
    l->h = roundf((up + down) * e->scale) / e->scale;
}
static Lay *wrap(Editor *e, const Para *p, float most) {
    const int dir = turns(p, p->tab && p->mirror); // as it goes out
    scratch(p->n + 1);
    bool mixed = p->n && text_levels(p->s, p->n, dir, levels);
    measure(e, p, most, mixed);
    Vec(Line) v = {0};
    float x = 0;
    int from = 0;
#define END_LINE(b) (vec_push(&v, ((Line){.from = from, .to = (b), .w = line_width(p, from, (b))})), from = (b), x = 0)
    for (int i = 0, j; i < p->n; i = j) {
        j = text_next_break(p->s, p->n, i);
        float all = 0, ink = line_width(p, i, j);
        for (int k = i; k < j; k++) all += adv[k];
        if (x + ink > most + .1f && i > from && !blank(p, i, j)) END_LINE(i);
        if (x + ink > most + .1f) { // one word wider than the line: cut it where it must be
            for (int k = i, next; k < j; k = next) {
                next = text_next_cluster(p->s, p->n, k);
                float w = 0;
                for (int m = k; m < next; m++) w += adv[m];
                if (x + w > most + .1f && k > from && !blank(p, k, j)) END_LINE(k);
                x += w;
            }
        } else x += all;
        if (p->s[j - 1] == '\n') END_LINE(j);
    }
    if (from < p->n || !p->n || p->s[p->n - 1] == '\n') END_LINE(p->n);
#undef END_LINE
    Lay *l = xcalloc(1, sizeof *l);
    l->line = v.v;
    l->n = v.n;
    l->rtl = dir > 0;
    for (int i = 0; i < v.n; i++) {
        line_height(e, p, &v.v[i], most);
        v.v[i].y = l->h;
        l->h += v.v[i].h;
    }
    if (e->opt.secret) explicit_bzero(adv, (size_t)(p->n + 1) * sizeof *adv); // how wide each character is says which one it is
    return l;
}
static u64 lay_key(const Editor *e, const Para *p, float most) {
    u64 key = hash_bytes(&most, sizeof most, e->look + (p->tab && p->mirror));
    for (int k = 0; k < p->nspan && e->pics.n > 1; k++) { // only where the picture is things change when it comes
        if (!STY(e, p->span[k].sty).pic) continue;
        float size[2];
        picture_size(e, &STY(e, p->span[k].sty), most, &size[0], &size[1]);
        key = hash_bytes(size, sizeof size, key);
    }
    return key | 1;
}
static Lay *wrapped(Editor *e, const Para *p, float most) {
    u64 key = lay_key(e, p, most);
    Para *q = (Para *)p; // what is worked out for it is not part of it
    if (!q->lay || q->lay_key != key) {
        lay_free(q->lay);
        q->lay = wrap(e, p, most);
        q->lay_key = key;
    }
    return q->lay;
}
static void add_piece(Editor *e, const Para *p, Lay *l, int *cap, int from, int to, int sty, bool rtl, float most, float *x) {
    if (to <= from) return;
    const Sty *s = &STY(e, sty);
    float w, h;
    if (s->pic) picture_size(e, s, most, &w, &h);
    else w = text_run_in(device(e, lay_style(e, p, sty)), p->s, p->n, from, to, rtl)->width / e->scale;
    if (l->npiece == *cap) l->piece = xrealloc(l->piece, (size_t)(*cap = *cap * 2 + 4) * sizeof *l->piece);
    l->piece[l->npiece++] = (Piece){.from = from, .to = to, .sty = sty, .x = *x, .w = w, .rtl = rtl};
    *x += w;
}
static void make_pieces(Editor *e, const Para *p, Lay *l, float most) { // only for lines that are looked at
    enum { MOST = 256 };
    TextPiece out[MOST];
    int cap = 0;
    l->first = xcalloc((size_t)l->n + 1, sizeof *l->first);
    u8 *lv = xmalloc((size_t)p->n + 1);
    bool mixed = p->n && text_levels(p->s, p->n, l->rtl, lv);
    for (int i = 0; i < l->n; i++) {
        const Line *q = &l->line[i];
        int to = q->to > q->from && p->s[q->to - 1] == '\n' ? q->to - 1 : q->to, n = 1;
        out[0] = (TextPiece){q->from, to, false};
        if (mixed && to > q->from) n = text_visual(p->s, lv, q->from, to, l->rtl, out, MOST);
        int align = p->align < 0 && l->rtl ? 1 : p->align;
        float x = align < 0 || most > 1e6f ? 0 : align ? most - q->w : (most - q->w) / 2;
        x = MAX(0, roundf(x));
        l->first[i] = l->npiece;
        for (int k = 0; k < n; k++) {
            int a = 0, b = p->nspan; // the styles this piece runs through
            while (a < b && p->span[a].end <= out[k].from) a++;
            while (b > a && (b > 1 ? p->span[b - 2].end : 0) >= out[k].to) b--;
            for (int m = 0; m < b - a; m++) {
                int z = out[k].rtl ? b - 1 - m : a + m, f = z ? p->span[z - 1].end : 0;
                int pf = MAX(f, out[k].from), pt = MIN(p->span[z].end, out[k].to);
                if (STY(e, p->span[z].sty).pic) for (int c = pf; c < pt; c += 3) add_piece(e, p, l, &cap, c, c + 3, p->span[z].sty, false, most, &x);
                else add_piece(e, p, l, &cap, pf, pt, p->span[z].sty, out[k].rtl, most, &x);
            }
        }
    }
    l->first[l->n] = l->npiece;
    free(lv);
}
const Lay *lay_of(Editor *e, int p) {
    const Para *q = shown_para(e, p);
    float most = e->opt.single_line ? 1e9f : e->box.v[p].w;
    Lay *l = wrapped(e, q, most);
    if (e->box.v[p].guess) { // now its height is known: the others move
        e->key = 0;
        lay_again(e);
    }
    if (!l->first) make_pieces(e, q, l, most);
    return l;
}

// ── The whole document ──────────────────────────────────────────
// A long letter is not laid out at once: what can be seen comes first, the rest
// has a guessed height until its turn comes, a slice in every frame. What is
// on the screen stays where it is meanwhile: lay_seen and lay_more tell by how
// much it moved from the top of the text, and the view scrolls along.
enum { AT_ONCE = 40000, SLICE = 12000, EXTRA = 32, NEAR = 400 }; // bytes of text (and for every paragraph); pixels
static float guess(const Editor *e, const Para *p, float most) {
    TextStyle t = lay_style(e, p, p->nspan ? p->span[0].sty : p->sty);
    float chars = 0, lines = 1, pics = 0;
    for (int i = 0; i < p->n; i++) {
        chars += ((u8)p->s[i] & 0xC0) != 0x80;
        lines += p->s[i] == '\n';
    }
    for (int k = 0; k < p->nspan; k++) {
        float w, h;
        if (!STY(e, p->span[k].sty).pic) continue;
        picture_size(e, &STY(e, p->span[k].sty), most, &w, &h);
        pics += h + 10;
    }
    return (lines + floorf(chars * t.size * .5f / most)) * roundf(t.size * e->lead) + pics;
}
static bool may_wait(Editor *e, const Para *p, float y, float most) {
    if (e->opt.single_line || p == e->shown || (p->lay && p->lay_key == lay_key(e, p, most))) return false;
    if (e->budget > 0) { e->budget -= p->n + EXTRA; return false; }
    float low = e->low > 0 ? e->low : e->ui->h;
    return y > low + NEAR || y + guess(e, p, most) < e->top - NEAR;
}
static float space_above(const Para *p) {
    return p->kind == P_H1 ? 20 : p->kind == P_H2 ? 16 : p->kind == P_H3 ? 12 : p->kind == P_CODE ? 8 : p->kind == P_RULE ? 12 : 0;
}
static float space_below(const Para *p) {
    return p->kind == P_H1 ? 8 : p->kind == P_H2 ? 6 : p->kind == P_H3 ? 4 : p->kind == P_CODE ? 8 : p->kind == P_RULE ? 12 : 0;
}
static bool one_block(const Para *a, const Para *b) { return a->kind == P_CODE && b->kind == P_CODE && a->quote == b->quote && same_cell(a, b); }
// Paragraphs that follow each other in one place: the text around the tables, or one cell
static float stack(Editor *e, int from, int to, float x, float y, float w, int quote) {
    for (int i = from; i < to; i++) {
        const Para *p = shown_para(e, i), *q = i > from ? at(e, i - 1) : NULL, *n = i + 1 < to ? at(e, i + 1) : NULL;
        ParaBox *b = &e->box.v[i];
        float in = (float)((p->quote - quote) * QUOTE_IN + (is_list(p) ? p->level + 1 : p->kind == P_BODY ? p->level : 0) * LIST_IN), right = 0;
        if (q && !one_block(q, p)) y += MAX(space_above(p), space_below(q));
        if (p->kind == P_CODE) { in += CODE_X; right = CODE_X; if (!q || !one_block(q, p)) y += CODE_Y; }
        *b = (ParaBox){x + in, y, MAX(20, w - in - right), 1, false};
        if (p->kind != P_RULE && may_wait(e, p, y, b->w)) {
            b->h = guess(e, p, b->w);
            b->guess = true;
            e->pending++;
        } else if (p->kind != P_RULE) {
            const Lay *l = wrapped(e, p, e->opt.single_line ? 1e9f : b->w);
            b->h = l->h;
            if (l->rtl && in > 0) b->x -= is_list(p) || p->kind == P_BODY ? in - (float)((p->quote - quote) * QUOTE_IN) : 0;
        }
        y += b->h;
        if (p->kind == P_CODE && (!n || !one_block(p, n))) y += CODE_Y;
    }
    return y;
}
static float table_lay(Editor *e, int from, float y) {
    int first, end;
    Grid g = {.first = from, .mirror = at(e, from)->mirror};
    table_bounds(e, from, &first, &end, &g.rows, &g.cols);
    g.end = end;
    g.x = xcalloc((size_t)g.cols + 1, sizeof *g.x);
    g.y = xcalloc((size_t)g.rows + 1, sizeof *g.y);
    int quote = table_quote(e->doc.v + from, end - from);
    float left = (float)(quote * QUOTE_IN), sum = 0, w = MAX(e->width - left, 40);
    bool given = true;
    for (int i = from, c = 0; c < g.cols; i = cell_end(e, i), c++) {
        int k = grid_place(&g, c);
        g.x[k] = at(e, i)->weight;
        given = given && g.x[k] > 0;
        sum += g.x[k];
    }
    for (int c = 0; c < g.cols; c++) {
        float part = roundf(given ? w * g.x[c] / sum : w / (float)g.cols);
        g.x[c] = left;
        left += part;
    }
    g.x[g.cols] = (float)(quote * QUOTE_IN) + w;
    g.y[0] = y;
    g.of = table_cells(&e->doc, from, end, g.rows, g.cols);
    float *need = xcalloc((size_t)g.rows, sizeof *need); // how far down the cells go that end in this row and began in an earlier one
    for (int i = from, r = 0; r < g.rows; r++) {
        float low = need[r];
        for (int c = 0; c < g.cols; c++) {
            int to = cell_end(e, i), right = 1, down = 1;
            if (g.of[r * g.cols + c] != r * g.cols + c) { // another one lies over it: it has a place, and nobody sees it
                for (; i < to; i++) e->box.v[i] = (ParaBox){g.x[grid_place(&g, c)] + CELL_X, g.y[r] + CELL_Y, 20, 0, false};
                continue;
            }
            while (c + right < g.cols && grid_one(&g, r, c, r, c + right)) right++;
            while (r + down < g.rows && grid_one(&g, r, c, r + down, c)) down++;
            const int k = MIN(grid_place(&g, c), grid_place(&g, c + right - 1));
            const float ends = stack(e, i, to, g.x[k] + CELL_X, g.y[r] + CELL_Y, g.x[k + right] - g.x[k] - 2 * CELL_X, quote);
            if (down == 1) low = MAX(low, ends); else need[r + down - 1] = MAX(need[r + down - 1], ends);
            i = to;
        }
        g.y[r + 1] = roundf(MAX(low, g.y[r] + CELL_Y) + CELL_Y);
    }
    free(need);
    vec_push(&e->grid, g);
    return g.y[g.rows];
}
static void grids_free(Editor *e) {
    for (int i = 0; i < e->grid.n; i++) { free(e->grid.v[i].x); free(e->grid.v[i].y); free(e->grid.v[i].of); }
    e->grid.n = 0;
}
void lay_again(Editor *e) {
    if (!e->ui) return;
    u64 k[] = {e->look, e->version, e->pic_serial, e->pre.n ? hash_bytes(e->pre.p, e->pre.n, 5) : 0, (u64)(e->width * 64),
               e->pre.n || e->opt.password ? (u64)e->c.p : 0, e->pre.n ? (u64)e->c.b : 0, (u64)e->pre_cursor};
    u64 key = hash_bytes(k, sizeof k, 11) | 1;
    if (key == e->key && e->box.n == e->doc.n) return;
    make_shown(e);
    grids_free(e);
    e->budget = e->pending ? 0 : AT_ONCE;
    e->pending = 0;
    e->box.n = 0;
    e->number.n = 0;
    vec_room(&e->box, e->doc.n);
    vec_room(&e->number, e->doc.n);
    e->box.n = e->number.n = e->doc.n;
    list_numbers(&e->doc, 0, e->doc.n, e->number.v);
    float y = 0;
    for (int i = 0; i < e->doc.n;) {
        if (at(e, i)->tab) {
            y = table_lay(e, i, y + (i ? MAX(8, space_below(at(e, i - 1))) : 1)) + 8;
            i = e->grid.v[e->grid.n - 1].end;
            continue;
        }
        int j = i;
        while (j < e->doc.n && !at(e, j)->tab) j++;
        if (i) y += MAX(0, space_above(at(e, i)) - 8);
        y = stack(e, i, j, 0, y, e->width, 0);
        i = j;
    }
    e->height = ceilf(y);
    e->key = key;
}
void lay_doc(Editor *e, UI *ui, float width, EditOpt opt) {
    e->ui = ui;
    e->opt = opt;
    e->opt.readonly |= locked(e);
    e->width = MAX(width, 24);
    e->base = ui_type(ui, opt.type);
    e->scale = MAX(dl_scale(ui->d), .1f);
    e->lead = opt.line_height > 4 ? opt.line_height / e->base.size : opt.line_height > 0 ? opt.line_height : e->base.size > 14 ? 1.6f : 1.5f;
    float f[] = {e->base.size, e->base.track, e->scale, e->lead, ui->text_scale};
    u64 k[] = {hash_bytes(f, sizeof f, 3), e->base.weight, e->base.family, opt.single_line, opt.password};
    e->look = hash_bytes(k, sizeof k, 3);
    lay_again(e);
}
static float place(const Editor *e, int *anchor) { // of the first paragraph that is seen
    if (*anchor < 0) {
        int i = 0;
        while (i < e->doc.n && e->box.v[i].y + e->box.v[i].h <= e->top) i++;
        *anchor = i;
    }
    return *anchor < e->doc.n ? e->box.v[*anchor].y : e->height;
}
static float moved_by(Editor *e, int anchor, float was) {
    e->key = 0;
    lay_again(e);
    float by = place(e, &anchor) - was;
    e->top += by;
    e->low += by;
    return by;
}
float lay_seen(Editor *e, float top, float low) {
    float by = 0;
    e->top = top;
    e->low = MAX(low, 1);
    for (int round = 0; e->pending && round < 8; round++) {
        bool any = false;
        for (int i = 0; i < e->doc.n && !any; i++) {
            const ParaBox *b = &e->box.v[i];
            any = b->guess && b->y + b->h >= e->top - NEAR && b->y <= e->low + NEAR;
        }
        if (!any) break;
        int anchor = -1;
        float was = place(e, &anchor);
        by += moved_by(e, anchor, was);
    }
    return by;
}
float lay_more(Editor *e) {
    if (!e->pending) return 0;
    int anchor = -1, left = SLICE;
    float was = place(e, &anchor);
    for (int k = 0; k < e->doc.n && left > 0; k++) { // from what is seen downwards, then from the top
        int i = (anchor + k) % e->doc.n;
        if (!e->box.v[i].guess) continue;
        const Para *p = shown_para(e, i);
        wrapped(e, p, e->box.v[i].w);
        left -= p->n + EXTRA;
    }
    return moved_by(e, anchor, was);
}
float lay_place(Editor *e, int *first) {
    lay_again(e);
    return place(e, first);
}
float editor_height(UI *ui, Editor *e, float width, EditOpt opt) {
    lay_doc(e, ui, width, opt);
    return e->height + late_bar(ui, 0, e, (Rect){0, 0, width, 0}, false);
}

// ── Places on the screen ────────────────────────────────────────
static int line_at(const Lay *l, int b, bool eol) {
    int i = 0;
    while (i + 1 < l->n && l->line[i + 1].from <= b) i++;
    return i && eol && l->line[i].from == b ? i - 1 : i;
}
static Run piece_run(const Editor *e, const Para *p, const Piece *q) {
    return *text_run_in(device(e, lay_style(e, p, q->sty)), p->s, p->n, q->from, q->to, q->rtl);
}
static float piece_x(const Editor *e, const Para *p, const Piece *q, int b) {
    if (STY(e, q->sty).pic) return q->x + (b > q->from ? q->w : 0);
    Run r = piece_run(e, p, q);
    return q->x + run_pos(&r, p->s + q->from, b - q->from) / e->scale;
}
static float line_start(const Para *p, const Lay *l, float most) { // of a line without pieces
    int align = p->align < 0 && l->rtl ? 1 : p->align;
    return align < 0 || most > 1e6f ? 0 : align ? most : most / 2;
}
Rect lay_caret(Editor *e, Pos pos, bool eol) {
    lay_again(e);
    const Para *p = shown_para(e, pos.p);
    const ParaBox *box = &e->box.v[pos.p];
    float thin = MAX(1, roundf(1.5f * e->scale)) / e->scale;
    if (p->kind == P_RULE) return rect(box->x, box->y - 9, thin, 19);
    const Lay *l = lay_of(e, pos.p);
    int b = to_shown(e, pos), i = line_at(l, b, eol);
    const Line *q = &l->line[i];
    const Piece *in = NULL;
    for (int k = l->first[i]; k < l->first[i + 1]; k++) { // the character before the cursor decides, at the start the one behind it
        const Piece *z = &l->piece[k];
        if (z->from < b && b <= z->to) { in = z; break; }
        if (z->from == b && (!in || b == q->from)) in = z;
    }
    float x = in ? piece_x(e, p, in, b) : line_start(p, l, box->w);
    if (!e->opt.single_line) x = CLAMP(x, 0, box->w);
    int sty = in ? in->sty : p->sty;
    if (in && STY(e, sty).pic) return rect(box->x + x, box->y + q->y + 4, thin, MAX(12, q->h - 10));
    TextStyle t = device(e, lay_style(e, p, sty));
    float a = text_ascent(t) / e->scale, d = text_descent(t) / e->scale;
    return rect(box->x + x, box->y + q->y + q->base - a, thin, a + d);
}
static Pos hit_line(Editor *e, int p, int line, float x, bool *eol) { // x from the left of the editor
    const Para *q = shown_para(e, p);
    *eol = false;
    if (q->kind == P_RULE) return (Pos){p, 0};
    const Lay *l = lay_of(e, p);
    line = CLAMP(line, 0, l->n - 1);
    const Line *n = &l->line[line];
    x -= e->box.v[p].x;
    const Piece *best = NULL;
    float far = 1e30f;
    for (int k = l->first[line]; k < l->first[line + 1]; k++) {
        const Piece *z = &l->piece[k];
        float d = x < z->x ? z->x - x : x > z->x + z->w ? x - z->x - z->w : 0;
        if (d < far) far = d, best = z;
    }
    int b = n->from;
    if (best) {
        if (STY(e, best->sty).pic) b = x > best->x + best->w / 2 ? best->to : best->from;
        else {
            Run r = piece_run(e, q, best);
            b = best->from + CLAMP(run_hit(&r, q->s + best->from, (x - best->x) * e->scale), 0, best->to - best->from);
        }
    }
    if (b == n->to && line + 1 < l->n && b > n->from) { // the place at the end of a wrapped line belongs to the next one
        if (q->s[b - 1] == ' ' && b - 1 > n->from) b--;
        else *eol = true;
    }
    return from_shown(e, p, b);
}
static int line_by_y(const Lay *l, float y) {
    int i = 0;
    while (i + 1 < l->n && y >= l->line[i + 1].y) i++;
    return i;
}
static const Grid *grid_of(const Editor *e, int p) {
    for (int i = 0; i < e->grid.n; i++) if (p >= e->grid.v[i].first && p < e->grid.v[i].end) return &e->grid.v[i];
    return NULL;
}
static int cell_para(const Editor *e, const Grid *g, int row, int col) { // the first paragraph of a cell
    for (int i = g->first; i < g->end; i++) if (at(e, i)->row == row && at(e, i)->col == col) return i;
    return g->first;
}
static int cell_shown(const Editor *e, const Grid *g, int row, int col) { // the same, of the one that lies over it, if there is one
    const int is = g->of[row * g->cols + col];
    return cell_para(e, g, is / g->cols, is % g->cols);
}
bool lay_covered(Editor *e, int p) { // an empty cell under one that reaches over it: nobody sees it, so nobody gets into it
    if (!at(e, p)->over) return false;
    lay_again(e);
    const Grid *g = grid_of(e, p);
    return g && g->of[at(e, p)->row * g->cols + at(e, p)->col] != at(e, p)->row * g->cols + at(e, p)->col;
}
Pos lay_shown(Editor *e, Pos p) { // the end of the cell that lies over it
    if (!lay_covered(e, p.p)) return p;
    const Grid *g = grid_of(e, p.p);
    const int last = cell_end(e, cell_shown(e, g, at(e, p.p)->row, at(e, p.p)->col)) - 1;
    return (Pos){last, at(e, last)->n};
}
static int col_by_x(const Grid *g, float x) {
    int c = 0;
    while (c + 1 < g->cols && x >= g->x[c + 1]) c++;
    return grid_place(g, c);
}
Pos lay_hit(Editor *e, float x, float y, bool *eol) {
    lay_again(e);
    int p = 0, end = e->doc.n;
    for (int i = 0; i < e->doc.n; p = i, i++) { // the last one that begins above y, or the first; then to the nearest
        const Grid *g = at(e, i)->tab ? grid_of(e, i) : NULL;
        if (g) {
            if (y < g->y[0] - 4) break;
            if (y < g->y[g->rows] + 4) {
                int r = 0;
                while (r + 1 < g->rows && y >= g->y[r + 1]) r++;
                p = cell_shown(e, g, r, col_by_x(g, x));
                end = cell_end(e, p);
                while (p + 1 < end && y >= e->box.v[p + 1].y) p++;
                break;
            }
            i = g->end - 1;
            continue;
        }
        if (i && y < e->box.v[i].y) {
            const ParaBox *up = &e->box.v[i - 1];
            if (at(e, i - 1)->tab || y > (up->y + up->h + e->box.v[i].y) / 2) p = i;
            break;
        }
    }
    if (shown_para(e, p)->kind == P_RULE) { *eol = false; return (Pos){p, 0}; }
    return hit_line(e, p, line_by_y(lay_of(e, p), y - e->box.v[p].y), x, eol);
}
Pos lay_vertical(Editor *e, Pos pos, bool *eol, float goal, int dir) {
    lay_again(e);
    const Para *p = at(e, pos.p);
    int lines = 1, line = 0, to = pos.p + dir;
    if (p->kind != P_RULE) {
        const Lay *l = lay_of(e, pos.p);
        lines = l->n;
        line = line_at(l, to_shown(e, pos), *eol);
    }
    if (line + dir >= 0 && line + dir < lines) return hit_line(e, pos.p, line + dir, goal, eol);
    const Grid *g = p->tab ? grid_of(e, pos.p) : NULL;
    if (g && (to < g->first || to >= g->end || !same_cell(p, at(e, to)))) { // to the same column of the next row, or out
        int row = p->row + dir;
        while (dir > 0 && row < g->rows && grid_one(g, row, p->col, p->row, p->col)) row++;
        to = row < 0 ? g->first - 1 : row >= g->rows ? g->end : cell_shown(e, g, row, p->col);
        if (dir < 0 && row >= 0) to = cell_end(e, to) - 1;
    } else if (!g && to >= 0 && to < e->doc.n && at(e, to)->tab) {
        g = grid_of(e, to);
        to = cell_shown(e, g, dir > 0 ? 0 : g->rows - 1, col_by_x(g, goal));
        if (dir < 0) to = cell_end(e, to) - 1;
    }
    *eol = false;
    if (to < 0) return (Pos){pos.p, 0};
    if (to >= e->doc.n) return (Pos){pos.p, p->n};
    return hit_line(e, to, dir > 0 || at(e, to)->kind == P_RULE ? 0 : lay_of(e, to)->n - 1, goal, eol);
}
Pos lay_edge(Editor *e, Pos pos, bool *eol, bool end) {
    lay_again(e);
    const Para *p = shown_para(e, pos.p);
    bool was = *eol;
    *eol = false;
    if (p->kind == P_RULE) return pos;
    const Lay *l = lay_of(e, pos.p);
    const Line *q = &l->line[line_at(l, to_shown(e, pos), was)];
    int b = end ? q->to : q->from;
    if (end && b > q->from && p->s[b - 1] == '\n') b--;
    else if (end && b < p->n) {
        if (p->s[b - 1] == ' ') b--;
        else *eol = true;
    }
    return from_shown(e, pos.p, b);
}
Rect lay_picture_rect(Editor *e, Pos pos) {
    lay_again(e);
    const Lay *l = lay_of(e, pos.p);
    for (int i = 0; i < l->n; i++)
        for (int k = l->first[i]; k < l->first[i + 1]; k++) {
            const Piece *q = &l->piece[k];
            float w, h;
            if (q->from != pos.b || !STY(e, q->sty).pic) continue;
            picture_size(e, &STY(e, q->sty), e->opt.single_line ? 1e9f : e->box.v[pos.p].w, &w, &h);
            return rect(e->box.v[pos.p].x + q->x, e->box.v[pos.p].y + l->line[i].y + l->line[i].base - h, w, h);
        }
    return (Rect){0};
}
bool lay_picture(Editor *e, float x, float y, Pos *out) {
    if (e->pics.n < 2) return false;
    bool eol;
    Pos p = lay_hit(e, x, y, &eol);
    const Para *q = at(e, p.p);
    for (int b = MAX(0, p.b - 3); b <= p.b && b + 3 <= q->n; b += 3) {
        if (memcmp(q->s + b, OBJ, 3) || !inside(lay_picture_rect(e, (Pos){p.p, b}), x, y)) continue;
        *out = (Pos){p.p, b};
        return true;
    }
    return false;
}
int lay_spans(Editor *e, int p, int line, int from, int to, float (*out)[2], int max) {
    const Para *q = shown_para(e, p);
    const Lay *l = lay_of(e, p);
    int n = 0;
    for (int k = l->first[line]; k < l->first[line + 1] && n < max; k++) {
        const Piece *z = &l->piece[k];
        int a = MAX(from, z->from), b = MIN(to, z->to), first = n;
        if (a >= b) continue;
        if ((a == z->from && b == z->to) || STY(e, z->sty).pic) out[n][0] = z->x, out[n++][1] = z->x + z->w;
        else {
            Run r = piece_run(e, q, z);
            n += run_spans(&r, q->s + z->from, a - z->from, b - z->from, out + n, max - n);
            for (int i = first; i < n; i++) out[i][0] = z->x + out[i][0] / e->scale, out[i][1] = z->x + out[i][1] / e->scale;
        }
        if (first && fabsf(out[first][0] - out[first - 1][1]) < .5f) { // one stretch, not two that touch
            out[first - 1][1] = out[first][1];
            memmove(out + first, out + first + 1, (size_t)(n - first - 1) * sizeof *out);
            n--;
        }
    }
    return n;
}
