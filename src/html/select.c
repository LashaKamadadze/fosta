// Selecting, finding and hitting: positions are a text box and a byte in it, in reading order.
#include "html/internal.h"
#include <math.h>

int spot_cmp(Spot a, Spot b) { return a.leaf != b.leaf ? (a.leaf < b.leaf ? -1 : 1) : a.at < b.at ? -1 : a.at > b.at; }
static void ordered(const Page *d, Spot *a, Spot *b) {
    *a = d->sel_a, *b = d->sel_b;
    if (spot_cmp(*a, *b) > 0) *a = d->sel_b, *b = d->sel_a;
}
bool page_selected(Page *d, int leaf, int len, int *from, int *to) {
    if (!d->has_sel) return false;
    Spot a, b;
    ordered(d, &a, &b);
    if (leaf < a.leaf || leaf > b.leaf) return false;
    *from = leaf == a.leaf ? CLAMP(a.at, 0, len) : 0;
    *to = leaf == b.leaf ? CLAMP(b.at, 0, len) : len;
    return *to > *from;
}
static int leaf_len(const Box *b) { return b->kind == BX_TEXT ? b->t.n : 1; }
static const Box *run_of(const Page *d, int leaf, int *first, int *last) { // the leafs on the same run of lines
    // Text boxes of one run stand next to each other; pictures and inline blocks may lie between
    const Box *b = d->leafs.v[leaf];
    *first = *last = leaf;
    while (*first > 0 && d->leafs.v[*first - 1]->run == b->run) --*first;
    while (*last + 1 < d->leafs.n && d->leafs.v[*last + 1]->run == b->run) ++*last;
    return b;
}

// ── From a point to a place ─────────────────────────────────────
typedef struct { float x, y, best; Spot at; bool any; const Box *hit; const Frag *frag; float fx, fy, fh; bool exact; } Near;
static bool near_line(void *user, const Box *b, const Line *l, float ox, float oy) {
    Near *q = user;
    float top = oy + l->y, bottom = top + l->h;
    float dy = q->y < top ? top - q->y : q->y > bottom ? q->y - bottom : 0;
    for (int i = l->frag; i < l->frag + l->nfrag; i++) {
        const Frag *f = &b->lines->frags.v[i];
        bool image = f->kind == FR_ATOM && f->box->kind == BX_IMAGE;
        if ((f->kind != FR_TEXT && !image) || f->box->st->hidden) continue;
        float x0 = ox + f->x, x1 = x0 + f->w, dx = q->x < x0 ? x0 - q->x : q->x > x1 ? q->x - x1 : 0;
        float far = dy * 1000 + dx; // the line counts first, then the distance along it
        if (q->any && far >= q->best) continue;
        q->any = true;
        q->best = far;
        q->exact = dx == 0 && dy == 0;
        q->frag = f;
        q->fx = x0; q->fy = top; q->fh = l->h;
        q->hit = f->box;
        q->at = (Spot){f->box->seq, image ? q->x > (x0 + x1) / 2 : 0};
    }
    return true;
}
static bool spot_at(Page *d, float x, float y, Near *q) {
    *q = (Near){.x = x, .y = y};
    for (float reach = 60; !q->any && reach < d->out_h * 2 + 200; reach *= 6) lines_each(d, y - reach, y + reach, near_line, q);
    if (!q->any) return false;
    if (q->frag->kind == FR_TEXT) q->at.at = q->frag->at + frag_at(q->frag, x - q->fx);
    return true;
}

// ── Selecting ───────────────────────────────────────────────────
static u32 char_at(const Box *b, int at) {
    if (b->kind != BX_TEXT || at >= b->t.n) return ' ';
    const char *p = b->t.text + at;
    return utf8_next(&p, b->t.text + b->t.n);
}
static Span unit(const Page *d, Spot at, int clicks) { // the word or paragraph around a place
    Span s = {at, at};
    if (clicks < 2 || at.leaf >= d->leafs.n) return s;
    int first, last;
    const Box *b = run_of(d, at.leaf, &first, &last);
    if (clicks > 2) {
        s.a = (Spot){first, 0};
        s.b = (Spot){last, leaf_len(d->leafs.v[last])};
        if (b->kind != BX_TEXT) return s;
        // In kept line ends one line is a paragraph
        for (int i = at.leaf, k = at.at; i >= first; i--, k = i >= first ? leaf_len(d->leafs.v[i]) : 0) {
            const Box *t = d->leafs.v[i];
            if (t->kind != BX_TEXT) continue;
            while (k > 0 && t->t.text[k - 1] != '\n') k--;
            if (k > 0) { s.a = (Spot){i, k}; break; }
        }
        for (int i = at.leaf, k = at.at; i <= last; i++, k = 0) {
            const Box *t = d->leafs.v[i];
            if (t->kind != BX_TEXT) continue;
            const char *nl = memchr(t->t.text + k, '\n', (size_t)(t->t.n - k));
            if (nl) { s.b = (Spot){i, (int)(nl - t->t.text)}; break; }
        }
        return s;
    }
    if (b->kind != BX_TEXT) { s.a.at = 0; s.b.at = 1; return s; }
    int p = at.at;
    if (p >= b->t.n || !cp_is_word(char_at(b, p))) {
        int q = utf8_prev(b->t.text, p);
        if (p > 0 && cp_is_word(char_at(b, q))) p = q;
        else { s.a.at = p; s.b.at = p < b->t.n ? utf8_after(b->t.text, b->t.n, p) : p; return s; }
    }
    s.a.at = s.b.at = p;
    for (;;) { // a word may go on in the next element
        const Box *t = d->leafs.v[s.a.leaf];
        if (s.a.at > 0) { int q = utf8_prev(t->t.text, s.a.at); if (!cp_is_word(char_at(t, q))) break; s.a.at = q; }
        else if (s.a.leaf > first && d->leafs.v[s.a.leaf - 1]->kind == BX_TEXT && d->leafs.v[s.a.leaf - 1]->t.n) s.a.leaf--, s.a.at = d->leafs.v[s.a.leaf]->t.n;
        else break;
        if (s.a.at == d->leafs.v[s.a.leaf]->t.n && !cp_is_word(char_at(d->leafs.v[s.a.leaf], utf8_prev(d->leafs.v[s.a.leaf]->t.text, s.a.at)))) { s.a = (Spot){s.a.leaf + 1, 0}; break; }
    }
    for (;;) {
        const Box *t = d->leafs.v[s.b.leaf];
        if (s.b.at < t->t.n) { if (!cp_is_word(char_at(t, s.b.at))) break; s.b.at = utf8_after(t->t.text, t->t.n, s.b.at); }
        else if (s.b.leaf < last && d->leafs.v[s.b.leaf + 1]->kind == BX_TEXT && d->leafs.v[s.b.leaf + 1]->t.n && cp_is_word(char_at(d->leafs.v[s.b.leaf + 1], 0))) s.b = (Spot){s.b.leaf + 1, 0};
        else break;
    }
    return s;
}
void page_select_start(Page *d, float x, float y, int clicks) {
    Near q;
    d->has_sel = false;
    if (!d->laid || !spot_at(d, x, y, &q)) return;
    d->sel_clicks = clicks > 3 ? 3 : MAX(clicks, 1);
    d->sel_unit = unit(d, q.at, d->sel_clicks);
    d->sel_a = d->sel_unit.a;
    d->sel_b = d->sel_unit.b;
    d->has_sel = true; // empty until it grows
}
void page_select_to(Page *d, float x, float y) {
    Near q;
    if (!d->laid || !d->has_sel || !spot_at(d, x, y, &q)) return;
    Span u = unit(d, q.at, d->sel_clicks);
    if (spot_cmp(u.a, d->sel_unit.a) < 0) d->sel_a = d->sel_unit.b, d->sel_b = u.a;
    else d->sel_a = d->sel_unit.a, d->sel_b = spot_cmp(u.b, d->sel_unit.b) > 0 ? u.b : d->sel_unit.b;
}
void page_select_all(Page *d) {
    if (!d->leafs.n) return;
    d->sel_clicks = 1;
    d->sel_a = (Spot){0, 0};
    d->sel_b = (Spot){d->leafs.n - 1, leaf_len(d->leafs.v[d->leafs.n - 1])};
    d->sel_unit = (Span){d->sel_a, d->sel_a};
    d->has_sel = true;
}
void page_select_clear(Page *d) { d->has_sel = false; }
bool page_has_selection(Page *d) { return d->has_sel && spot_cmp(d->sel_a, d->sel_b); }

// ── Copying ─────────────────────────────────────────────────────
// What leaves the letter is what one sees: the words in reading order, without those nobody can see, and the cells of a
// table where they stood, the empty ones as well
static const Node *line_owner(const Node *n) { // the nearest element that stands on lines of its own
    for (n = n ? n->parent : NULL; n; n = n->parent) if (n->st && n->st->display != DISP_INLINE && n->st->display != DISP_CONTENTS) return n;
    return NULL;
}
static bool set_apart(const Node *a, const Node *b) { // a blank line between them, as a margin makes one
    int da = 0, db = 0;
    for (const Node *x = a; x; x = x->parent) da++;
    for (const Node *x = b; x; x = x->parent) db++;
    while (a != b) {
        const Node **up = da >= db ? &a : &b;
        const Style *s = (*up)->st;
        if (s->display != DISP_INLINE && s->margin[up == &a ? BOTTOM : TOP].px > s->size * 0.6f) return true;
        *up = (*up)->parent;
        if (up == &a) da--; else db--;
        if (!a || !b) return false;
    }
    return false;
}
static const Node *up_to(const Node *n, int tag) {
    while (n && n->tag != tag) n = n->parent;
    return n;
}
static bool is_cell(const Node *n) { return n->tag == T_td || n->tag == T_th; }
static bool is_section(const Node *n) { return n->tag == T_tbody || n->tag == T_thead || n->tag == T_tfoot || n->tag == T_table; }
static const Node *owner(const Box *x) { return x->node ? x->node : x->in ? x->in->node : NULL; } // the marks around <q> have no node
static const Node *child_towards(const Node *top, const Node *n) { // the child of top that n is in
    while (n && n->parent != top) n = n->parent;
    return n;
}
static const Node *common(const Node *a, const Node *b) {
    int da = 0, db = 0;
    for (const Node *x = a; x; x = x->parent) da++;
    for (const Node *x = b; x; x = x->parent) db++;
    for (; da > db; da--) a = a->parent;
    for (; db > da; db--) b = b->parent;
    while (a != b) a = a->parent, b = b->parent;
    return a;
}
static bool holds_data(const Node *table) { // rows and columns of words, not a frame to put things into
    int rows = 0, cols = 0;
    for (Node *n = node_next((Node *)table, table); n; n = node_next(n, table)) {
        if (n->tag == T_table) return false;
        if (n->tag == T_tr) rows++;
        if (is_cell(n)) cols = MAX(cols, n->number + 1);
    }
    return rows > 1 && cols > 1 && !str_ieq(attr_named(table, "role"), "presentation");
}
static void copy_text(Buf *out, const char *s, int n) { // soft hyphens and invisible spaces stay behind
    for (int i = 0; i < n; i++) {
        u8 c = (u8)s[i];
        if (c == 0xC2 && i + 1 < n && (u8)s[i + 1] == 0xAD) { i++; continue; }
        if (c == 0xC2 && i + 1 < n && (u8)s[i + 1] == 0xA0) { buf_ch(out, ' '); i++; continue; }
        if (c == 0xE2 && i + 2 < n && (u8)s[i + 1] == 0x80 && (u8)s[i + 2] == 0x8B) { i += 2; continue; }
        buf_ch(out, s[i]);
    }
}
static bool one_run(const Box *a, const Box *b) { return a->run && a->run == b->run; }
static bool beside(const Box *a, const Box *b) { return a->ends - b->begins > MIN(a->ends - a->begins, b->ends - b->begins) * 0.5f && b->ends > a->begins; } // on one line, though not in one run
static void text_between(Page *d, Spot a, Spot b, Buf *out) {
    const Box *last = NULL;
    const Node *asked = NULL; // the table looked at last
    bool data = false;
    sight_mark(d);
    for (int i = a.leaf; i <= b.leaf && i < d->leafs.n; i++) {
        const Box *x = d->leafs.v[i];
        if (x->unseen && x->kind == BX_TEXT && last && one_run(last, x) && x->node && x->node->st && x->node->st->ws != WS_NORMAL && x->t.n == (int)strspn(x->t.text, " \n") && memchr(x->t.text, '\n', (size_t)x->t.n)) { // the end of a line between two links: nothing to be seen, but it is there
            for (const char *c = x->t.text; (c = memchr(c, '\n', (size_t)(x->t.text + x->t.n - c))); c++) buf_ch(out, '\n');
            continue;
        }
        if (x->unseen) continue;
        int from = i == a.leaf ? a.at : 0, to = i == b.leaf ? b.at : leaf_len(x);
        if (last) {
            const Node *n = owner(x), *o = owner(last), *both = n && o ? common(o, n) : NULL;
            int breaks = x->br_before, tabs = 0;
            if (both && both->tag == T_tr && !one_run(last, x)) { // another cell of the row
                const Node *c = child_towards(both, n), *e = child_towards(both, o);
                breaks = 0;
                tabs = c && e && is_cell(c) && is_cell(e) ? CLAMP(c->number - e->number, 1, 100) : 1;
            } else if (!one_run(last, x)) {
                const Node *p = line_owner(last->node), *q = line_owner(x->node), *cell = n;
                breaks = d->sighted && beside(last, x) ? 0 : p && q && p != q && set_apart(p, q) ? 2 : 1;
                if (!breaks && out->n && (u8)out->p[out->n - 1] > ' ') buf_ch(out, ' ');
                while (cell && cell != both && !(is_cell(cell) && up_to(cell, T_table) == up_to(both, T_table))) cell = cell->parent;
                if (cell && cell != both && is_section(both)) { // another row
                    const Node *table = up_to(both, T_table);
                    if (table != asked) asked = table, data = table && holds_data(table);
                    if (data) breaks = 1, tabs = MIN(cell->number, 100);
                }
            }
            while (out->n && (breaks || tabs) && out->p[out->n - 1] == ' ') out->n--;
            for (int k = 0; k < breaks; k++) buf_ch(out, '\n');
            for (int k = 0; k < tabs; k++) buf_ch(out, '\t');
        }
        const Box *before = last;
        last = x;
        if (from >= to) continue;
        if (x->kind == BX_TEXT) {
            const Node *li = from == 0 && x->node ? up_to(x->node, T_li) : NULL;
            if (li && x->marker && (!before || up_to(before->node, T_li) != li)) buf_str(out, x->marker), buf_ch(out, ' ');
            copy_text(out, x->t.text + from, to - from);
        } else if (*x->img.alt) buf_str(out, x->img.alt);
    }
    buf_add(out, "", 0);
}
void page_selection_text(Page *d, Buf *out) {
    if (!page_has_selection(d)) return;
    Spot a, b;
    ordered(d, &a, &b);
    text_between(d, a, b, out);
}
void page_plain(Page *d, Buf *out) {
    if (d->leafs.n) text_between(d, (Spot){0, 0}, (Spot){d->leafs.n - 1, leaf_len(d->leafs.v[d->leafs.n - 1])}, out);
}

// As HTML: the elements around the words, opened and closed as the words need them
typedef struct { const Node *v[MAX_DEPTH + 8]; int n; } Path;
typedef struct {
    Page *d;
    Buf *out;
    Path open;
    const Node *last[MAX_DEPTH + 8]; // of each open row the cell that came last, of each open table the row
    const Style *base;               // around all of it
    bool apart;                      // a block has begun or ended since the last words
    bool alone;                      // for another program: pictures go along
} Copy;
static void path_of(const Node *n, const Node *body, Path *p) { // from the outside inwards, n included
    int k = 0;
    p->n = 0;
    for (const Node *x = n; x && x != body; x = x->parent) k++;
    if (k > COUNT(p->v)) return;
    for (const Node *x = n; x && x != body; x = x->parent) p->v[--k] = x, p->n++;
}
static const char *copy_tag(const Node *n) {
    static const u16 keep[] = {T_a, T_b, T_i, T_u, T_s, T_em, T_strong, T_code, T_sub, T_sup, T_table, T_caption, T_tr, T_td, T_th, T_tbody, T_thead, T_tfoot, T_small, T_big,
                               T_strike, T_del, T_ins};
    if (n->tag == T_OTHER && n->text && str_starts(n->text, "x-")) return strcmp(n->text, "x-quote") ? "div" : "blockquote";
    bool ok = tag_flags(n->tag) & TF_B && n->tag != T_form;
    for (int i = 0; i < COUNT(keep) && !ok; i++) ok = n->tag == keep[i];
    return ok ? tag_name(n) : "span";
}
static void copy_link(Copy *c, const char *href) { // whole, so that it leads to the same place from anywhere
    Buf whole = {0}, clean = {0};
    while (*href && (u8)*href <= ' ') href++;
    if (str_istarts(href, "www.")) buf_str(&whole, "https://");
    else if (str_starts(href, "//")) buf_str(&whole, "https:");
    buf_str(&whole, href);
    if (c->d->o.clean_links) link_clean(whole.p, &clean);
    buf_str(c->out, " href=\"");
    html_escape(c->out, clean.n ? clean.p : whole.p, -1);
    buf_ch(c->out, '"');
    buf_free(&whole);
    buf_free(&clean);
}
static void copy_dir(Buf *out, const Style *st, const Style *above) { // said only where it turns
    if (st->dir_auto && !above->dir_auto) buf_str(out, " dir=\"auto\"");
    else if (st->dir != above->dir || (above->dir_auto && !st->dir_auto)) buf_str(out, st->dir ? " dir=\"rtl\"" : " dir=\"ltr\"");
}
static const char *list_name(int list) {
    static const char *const names[] = {"none", "disc", "circle", "square", "decimal", "lower-alpha", "upper-alpha", "lower-roman", "upper-roman", "decimal-leading-zero", "lower-greek"};
    return list < COUNT(names) ? names[list] : "disc";
}
static bool stands_apart(const Node *n) { return tag_flags(n->tag) & (TF_B | TF_S) || is_section(n) || n->tag == T_tr || (n->tag == T_OTHER && n->text && str_starts(n->text, "x-")); } // in the copy
static void html_open(Copy *c, const Node *n, const Node *inner) { // inner: the element inside of it that comes first, or NULL
    static const char *const at[] = {NULL, "left", "center", "right", "justify", "end", "left", "center", "right"};
    Buf *out = c->out;
    const Style *st = n->st, *above = c->open.n ? c->open.v[c->open.n - 1]->st : c->base;
    const char *v;
    buf_fmt(out, "<%s", copy_tag(n));
    if (n->tag == T_a && (v = attr_get(n, A_href)) && link_ok(v)) copy_link(c, v);
    if (is_cell(n) && (v = attr_get(n, A_colspan))) buf_fmt(out, " colspan=\"%d\"", CLAMP(atoi(v), 1, MAX_SPAN));
    if (is_cell(n) && (v = attr_get(n, A_rowspan))) buf_fmt(out, " rowspan=\"%d\"", CLAMP(atoi(v), 1, MAX_SPAN));
    if (n->tag == T_ol && inner && inner->tag == T_li && li_number((Node *)inner) != 1) buf_fmt(out, " start=\"%d\"", li_number((Node *)inner));
    if (n->tag == T_li && attr_get(n, A_value)) buf_fmt(out, " value=\"%d\"", li_number((Node *)n));
    copy_dir(out, st, above);
    Buf css = {0};
    css_inline(&css, st, above, c->d->zoom);
    if (n->tag == T_a && attr_get(n, A_href)) { // other programs make links blue and underlined, on whatever ground
        if (!st->ink_auto && st->ink_src >> 24 && st->ink_src == above->ink_src) buf_fmt(&css, "color:#%06x;", st->ink_src & 0xFFFFFF);
        if (!(st->deco & DECO_UNDER)) buf_str(&css, "text-decoration:none;");
    }
    if (st->ws >= WS_PRE && above->ws != st->ws) buf_str(&css, "white-space:pre-wrap;");
    if ((tag_flags(n->tag) & (TF_B | TF_S) || is_section(n) || n->tag == T_tr) && st->align < COUNT(at) && at[st->align] && (n->tag == T_th ? st->align != AL_WK_CENTER : st->align != above->align)) // heads stand in the middle elsewhere
         buf_fmt(&css, "text-align:%s;", at[st->align]);
    if (n->tag == T_ul || n->tag == T_ol ? st->list != (n->tag == T_ul ? LS_DISC : LS_DECIMAL) : n->tag == T_li && st->list != above->list) buf_fmt(&css, "list-style-type:%s;", list_name(st->list));
    if (css.n) buf_fmt(out, " style=\"%s\"", css.p);
    buf_free(&css);
    buf_ch(out, '>');
    c->apart |= stands_apart(n);
    c->last[c->open.n] = NULL;
    c->open.v[c->open.n++] = n;
}
static void empty_cells(Copy *c, const Node *from, const Node *to) { // those without words in between, as many as there are
    for (const Node *n = from; n && n != to; n = n->next) {
        if (n->tag == T_TEXT || !is_cell(n) || n->st->display != DISP_CELL) continue;
        html_open(c, n, NULL);
        c->open.n--;
        buf_fmt(c->out, "</%s>", copy_tag(n));
    }
}
static void html_close(Copy *c) {
    const Node *n = c->open.v[c->open.n - 1];
    if (n->tag == T_tr && c->last[c->open.n - 1]) empty_cells(c, c->last[c->open.n - 1]->next, NULL);
    c->open.n--;
    c->apart |= stands_apart(n);
    buf_fmt(c->out, "</%s>", copy_tag(n));
}
static void html_enter(Copy *c, const Node *n, const Node *inner) {
    const Node *in = c->open.n ? c->open.v[c->open.n - 1] : NULL, **last = c->open.n ? &c->last[c->open.n - 1] : NULL;
    if (in && in->tag == T_tr && is_cell(n)) empty_cells(c, *last ? (*last)->next : in->first, n), *last = n;
    else if (in && is_section(in) && n->tag == T_tr) {
        for (const Node *r = *last ? (*last)->next : n; r && r != n; r = r->next) { // rows without words between two that have some
            if (r->tag != T_tr || r->st->display != DISP_ROW) continue;
            html_open(c, r, NULL);
            empty_cells(c, r->first, NULL);
            c->last[c->open.n - 1] = NULL;
            html_close(c);
        }
        *last = n;
    }
    html_open(c, n, inner);
}
static void copy_picture(Copy *c, const Box *x, i64 *room) {
    const char *src = image_url(x->node);
    const Image *im = x->img.im;
    if (!src || !image_quotable(src)) return;
    if (c->alone && x->blocked) { html_escape(c->out, x->img.alt, -1); return; } // the program it goes to would fetch what is kept back here
    buf_str(c->out, "<img src=\"");
    if (c->alone && im && x->pic_no >= 0 && str_istarts(src, "cid:") && (*room -= (i64)im->w * im->h) >= 0) { // this name means nothing outside of the letter
        buf_fmt(c->out, "fosta:%d", x->pic_no);
    } else {
        if (str_starts(src, "//")) buf_str(c->out, "https:");
        html_escape(c->out, src, -1);
    }
    buf_str(c->out, "\" alt=\"");
    html_escape(c->out, x->img.alt, -1);
    buf_fmt(c->out, "\" width=\"%d\">", (int)(x->w / c->d->zoom));
}
static void copy_html(Page *d, bool alone, Buf *out) {
    if (!page_has_selection(d)) return;
    Spot a, b;
    ordered(d, &a, &b);
    sight_mark(d);
    while (a.leaf < b.leaf && (d->leafs.v[a.leaf]->unseen || a.at >= leaf_len(d->leafs.v[a.leaf]))) a = (Spot){a.leaf + 1, 0};
    while (b.leaf > a.leaf && (d->leafs.v[b.leaf]->unseen || !b.at)) b.leaf--, b.at = leaf_len(d->leafs.v[b.leaf]);
    static Copy copy; // kept off the stack: long, and nothing here calls itself
    static Path want;
    Copy *c = &copy;
    const Node *body = d->tree.body, *first = owner(d->leafs.v[a.leaf]), *last = owner(d->leafs.v[b.leaf]);
    c->d = d, c->out = out, c->open.n = 0, c->alone = alone, c->base = body->st;
    if (!first || !last) return;
    // What lies around all of it: the cell or the item it is from does not go along, nor the frames around a table
    path_of(common(first, last), body, &want);
    int floor = 0;
    if (want.n && want.v[want.n - 1]->tag == T_TEXT) want.n--;
    for (int i = want.n - 1; i >= 0 && !floor; i--) {
        const Node *n = want.v[i];
        if (is_cell(n) || n->tag == T_li) floor = i + 1;
        else if (is_section(n) || n->tag == T_tr) { while (i > 0 && want.v[i]->tag != T_table) i--; floor = i; break; }
        else if (n->tag == T_ul || n->tag == T_ol) { floor = i; break; }
    }
    const Node *frame = floor ? want.v[floor - 1] : body;
    const char *wrap = NULL;
    { // but how it looks and reads there does
        Buf head = {0}, css = {0};
        if (frame->st->dir || frame->st->dir_auto) buf_fmt(&head, " dir=\"%s\"", frame->st->dir_auto ? "auto" : "rtl");
        css_inline(&css, frame->st, body->st, d->zoom);
        wrap = d->leafs.v[a.leaf]->run == d->leafs.v[b.leaf]->run ? "span" : "div";
        if (head.n || css.n) {
            buf_fmt(out, "<%s%s", wrap, head.n ? head.p : "");
            if (css.n) buf_fmt(out, " style=\"%s\"", css.p);
            buf_ch(out, '>');
        } else wrap = NULL;
        buf_free(&head);
        buf_free(&css);
        c->base = frame->st;
    }
    i64 room = 6 << 20; // pixels of pictures
    const Box *before = NULL;
    for (int i = a.leaf; i <= b.leaf && i < d->leafs.n; i++) {
        const Box *x = d->leafs.v[i];
        const Node *n = x->node ? x->node->parent : owner(x);
        if (!n || x->unseen) continue;
        int from = i == a.leaf ? a.at : 0, to = i == b.leaf ? b.at : leaf_len(x);
        path_of(n, body, &want);
        c->apart = false;
        int kept = 0;
        for (int k = 0; k < want.n; k++) if (k >= floor || (want.v[k]->tag == T_a && attr_get(want.v[k], A_href))) want.v[kept++] = want.v[k]; // a link around it still leads there
        want.n = kept;
        int same = 0;
        while (same < c->open.n && same < want.n && c->open.v[same] == want.v[same]) same++;
        while (c->open.n > same) html_close(c);
        if (before && !one_run(before, x)) { // inline by its name, but a line or a column of its own by its style
            bool block = c->apart;
            for (int k = c->open.n; k < want.n; k++) block |= stands_apart(want.v[k]);
            if (!block) buf_str(out, beside(before, x) ? " " : "<br>");
        }
        while (c->open.n < want.n) html_enter(c, want.v[c->open.n], c->open.n + 1 < want.n ? want.v[c->open.n + 1] : NULL);
        for (int k = 0; before && k < x->br_before; k++) buf_str(out, "<br>");
        before = x;
        if (from >= to) continue;
        if (x->kind == BX_TEXT) html_escape(out, x->t.text + from, to - from); else copy_picture(c, x, &room);
    }
    while (c->open.n) html_close(c);
    if (wrap) buf_fmt(out, "</%s>", wrap);
    buf_add(out, "", 0);
}
void page_selection_html(Page *d, Buf *out) { copy_html(d, false, out); }
void page_selection_clip(Page *d, Buf *out) { copy_html(d, true, out); }

// ── Finding ─────────────────────────────────────────────────────
static bool unseen_sign(u32 c) { return c == 0xAD || (c >= 0x200B && c <= 0x200D) || c == 0x2060 || c == 0xFEFF || c == 0xFE0F; } // neither in the letter nor in what is looked for
static void find_in_run(Page *d, int first, int last, const u32 *want, int nw) { // words may run over several elements
    static Vec(u32) cp;
    static Vec(Spot) at;
    cp.n = at.n = 0;
    for (int i = first; i <= last; i++) {
        const Box *b = d->leafs.v[i];
        if (b->kind != BX_TEXT) { if (cp.n && cp.v[cp.n - 1] != ' ') { vec_push(&cp, ' '); vec_push(&at, ((Spot){i, 0})); } continue; }
        for (int k = 0; k < b->br_before; k++) { vec_push(&cp, ' '); vec_push(&at, ((Spot){i, 0})); }
        const char *s = b->t.text, *end = s + b->t.n;
        while (s < end) {
            int from = (int)(s - b->t.text);
            u32 c = utf8_next(&s, end);
            if (unseen_sign(c)) continue;
            c = cp_is_space(c) ? ' ' : c == 0x2019 ? '\'' : cp_lower(c);
            if (c == ' ' && cp.n && cp.v[cp.n - 1] == ' ') continue;
            vec_push(&cp, c);
            vec_push(&at, ((Spot){i, from}));
        }
    }
    vec_push(&at, ((Spot){last, leaf_len(d->leafs.v[last])}));
    for (int i = 0; i + nw <= cp.n && d->marks.n < 20000;) {
        int k = 0;
        while (k < nw && cp.v[i + k] == want[k]) k++;
        if (k < nw) { i++; continue; }
        Spot a = at.v[i], z = at.v[i + nw - 1]; // the end of the last character
        const Box *b = d->leafs.v[z.leaf];
        z.at = b->kind == BX_TEXT ? utf8_after(b->t.text, b->t.n, z.at) : z.at;
        vec_push(&d->marks, ((Span){a, z}));
        i += nw;
    }
}
void find_again(Page *d) {
    d->marks.n = 0;
    d->mark_now = -1;
    if (!d->needle || !*d->needle || !d->built) return;
    u32 want[256];
    int nw = 0;
    for (const char *s = d->needle, *end = s + strlen(s); s < end && nw < COUNT(want);) {
        u32 c = utf8_next(&s, end);
        if (unseen_sign(c)) continue;
        c = cp_is_space(c) ? ' ' : c == 0x2019 ? '\'' : cp_lower(c);
        if (c == ' ' && nw && want[nw - 1] == ' ') continue;
        want[nw++] = c;
    }
    if (!nw) return;
    for (int i = 0; i < d->leafs.n;) {
        int j = i;
        while (j + 1 < d->leafs.n && d->leafs.v[j + 1]->run == d->leafs.v[i]->run) j++;
        find_in_run(d, i, j, want, nw);
        i = j + 1;
    }
}
int page_find(Page *d, const char *needle) {
    free(d->needle);
    d->needle = needle && *needle ? xstrdup(needle) : NULL;
    page_build(d);
    find_again(d);
    return d->marks.n;
}
typedef struct { Spot at; Rect r; bool found; } Seek;
static bool seek_line(void *user, const Box *b, const Line *l, float ox, float oy) {
    Seek *q = user;
    for (int i = l->frag; i < l->frag + l->nfrag; i++) {
        const Frag *f = &b->lines->frags.v[i];
        if (f->kind != FR_TEXT || f->box->seq != q->at.leaf || q->at.at < f->at || q->at.at >= f->at + MAX(f->n, 1)) continue;
        q->r = rect(ox + f->x + frag_x(f, q->at.at - f->at), oy + l->y, 1, l->h);
        q->found = true;
        return false;
    }
    return true;
}
bool page_find_goto(Page *d, int index, Rect *where) {
    if (index < 0 || index >= d->marks.n || !d->laid) return false;
    d->mark_now = index;
    Seek q = {.at = d->marks.v[index].a}, e = {.at = d->marks.v[index].b};
    lines_each(d, -1e9f, 1e9f, seek_line, &q);
    if (!q.found) return false;
    if (e.at.at > 0) e.at.at--;
    lines_each(d, q.r.y - 10, q.r.y + q.r.h * 3, seek_line, &e);
    if (e.found && fabsf(e.r.y - q.r.y) < 1) q.r.w = MAX(e.r.x + e.r.h * 0.4f - q.r.x, 1);
    if (where) *where = q.r;
    return true;
}

// ── What is under the pointer ───────────────────────────────────
static const Box *box_at(const Box *b, float x, float y, const Box **toggle, Rect *r, float ox, float oy) { // a picture or the toggle
    if (!inside(rect(b->ink.x + ox, b->ink.y + oy, b->ink.w, b->ink.h), x, y)) return NULL;
    Rect own = rect(ox, oy, b->w, b->h);
    if (b->kind == BX_IMAGE) { if (!inside(own, x, y) || b->st->hidden) return NULL; *r = own; return b; }
    if (b->kind == BX_TOGGLE) { if (inside(own, x, y)) *toggle = b, *r = own; return NULL; }
    if (b->kind == BX_LINES) {
        for (int i = b->lines->items.n - 1; i >= 0; i--) {
            const Item *it = &b->lines->items.v[i];
            if (it->kind != IT_ATOM && it->kind != IT_FLOAT && it->kind != IT_ABS) continue;
            const Box *f = box_at(it->box, x, y, toggle, r, ox + it->box->x + it->box->dx, oy + it->box->y + it->box->dy);
            if (f || *toggle) return f;
        }
        return NULL;
    }
    if (b->kind == BX_TABLE && b->table->caption) { const Box *f = box_at(b->table->caption, x, y, toggle, r, ox, oy); if (f) return f; }
    const Box *found = NULL;
    for (const Box *c = b->first; c && !*toggle; c = c->next) {
        const Box *f = box_at(c, x, y, toggle, r, ox + c->x + c->dx, oy + c->y + c->dy + b->drop);
        if (f) found = f;
    }
    return found;
}
static bool block_link(const Box *b, float x, float y, float ox, float oy, const Node **a, Rect *r) { // a button: padding around a link counts too
    if (!inside(rect(b->ink.x + ox, b->ink.y + oy, b->ink.w, b->ink.h), x, y)) return false;
    if (b->kind == BX_LINES) {
        const Lines *L = b->lines;
        for (int i = 0; i < L->frags.n; i++) {
            const Frag *f = &L->frags.v[i];
            if (f->kind != FR_BOX || !f->box->node || f->box->node->tag != T_a) continue;
            TextStyle ts = text_style(f->box->st);
            float asc = text_ascent(ts);
            Rect q = rect(ox + f->x, oy + f->y - asc - f->box->pt, f->w, asc + text_descent(ts) + f->box->pt + f->box->pb);
            if (inside(q, x, y)) { *a = f->box->node; *r = q; return true; }
        }
        for (int i = 0; i < L->items.n; i++) {
            const Box *c = L->items.v[i].box;
            if (L->items.v[i].kind == IT_ATOM && c->kind != BX_IMAGE && block_link(c, x, y, ox + c->x + c->dx, oy + c->y + c->dy, a, r)) return true;
        }
        return false;
    }
    if (b->kind == BX_IMAGE) return false;
    for (const Box *c = b->first; c; c = c->next) if (block_link(c, x, y, ox + c->x + c->dx, oy + c->y + c->dy + b->drop, a, r)) return true;
    if (b->node && b->node->tag == T_a && inside(rect(ox, oy, b->w, b->h), x, y)) { *a = b->node; *r = rect(ox, oy, b->w, b->h); return true; }
    return false;
}
static const Node *link_of(const Node *n) {
    while (n && !(n->tag == T_a && attr_get(n, A_href))) n = n->parent;
    return n;
}
static void link_fill(Page *d, const Node *a, DocHit *out) { // the strings live until the next call
    const char *href = attr_get(a, A_href);
    if (!href || !link_ok(href)) return;
    while (*href && (u8)*href <= ' ') href++;
    d->hit_raw.n = d->hit_href.n = d->hit_text.n = 0;
    if (str_istarts(href, "www.")) buf_str(&d->hit_raw, "https://");
    else if (str_starts(href, "//")) buf_str(&d->hit_raw, "https:");
    for (const char *s = href; *s; s++) if (*s != '\n' && *s != '\r' && *s != '\t') buf_ch(&d->hit_raw, *s == ' ' ? '+' : *s);
    while (d->hit_raw.n && d->hit_raw.p[d->hit_raw.n - 1] == '+') d->hit_raw.p[--d->hit_raw.n] = 0;
    if (d->o.clean_links) link_clean(d->hit_raw.p, &d->hit_href); else buf_str(&d->hit_href, d->hit_raw.p);
    for (Node *t = (Node *)a; t && d->hit_text.n < 2000;) { // without what the letter hides in it, to make the address look like one word of many
        if (t->tag != T_TEXT && t->st && (t->st->display == DISP_NONE || t->st->hidden || t->st->size < 1)) { t = node_skip(t, a); continue; }
        if (t->tag == T_TEXT) buf_add(&d->hit_text, t->text, (size_t)t->n);
        t = node_next(t, a);
    }
    buf_add(&d->hit_text, "", 0);
    out->raw_href = d->hit_raw.p;
    out->href = d->hit_href.p;
    out->text = d->hit_text.p;
    out->deceptive = link_deceptive(d->hit_text.p, d->hit_raw.p);
}
bool page_hit(Page *d, float x, float y, DocHit *out) {
    *out = (DocHit){0};
    if (!d->laid || !d->root) return false;
    const Box *toggle = NULL, *image = box_at(d->root, x, y, &toggle, &out->r, 0, 0);
    if (toggle) { out->quote_toggle = true; return true; }
    const Node *n = NULL;
    if (image && image->node->tag == T_img) {
        n = image->node;
        out->image_src = image_url(n);
        out->alt = image->img.alt;
    }
    if (!n) {
        Near q = {.x = x, .y = y};
        lines_each(d, y - 1, y + 1, near_line, &q);
        if (q.any && q.exact) n = q.hit->node, out->r = rect(q.fx, q.fy, q.frag->w, q.fh);
    }
    const Node *a = link_of(n);
    if (!a && !image) block_link(d->root, x, y, 0, 0, &a, &out->r);
    if (a) link_fill(d, a, out);
    return out->href || out->image_src;
}
// ── Links and other places a key goes to ────────────────────────
// All the pieces of a link are one rectangle: of its first line, when it is broken over several
static bool link_line(void *user, const Box *b, const Line *l, float ox, float oy) {
    Page *d = user;
    for (int i = l->frag; i < l->frag + l->nfrag; i++) {
        const Frag *f = &b->lines->frags.v[i];
        if ((f->kind != FR_TEXT && !(f->kind == FR_ATOM && f->box->kind == BX_IMAGE)) || f->w <= 0) continue;
        int lo = 0, hi = d->links.n;
        while (lo < hi) { int mid = (lo + hi) / 2; if (d->links.v[mid].last < f->box->seq) lo = mid + 1; else hi = mid; }
        if (lo == d->links.n || d->links.v[lo].first > f->box->seq) continue;
        LinkSpot *k = &d->links.v[lo];
        Rect r = rect(ox + f->x, oy + l->y, f->w, l->h);
        if (!k->found) k->r = r, k->found = true;
        else if (fabsf(r.y - k->r.y) < 1) {
            float x = MIN(k->r.x, r.x), e = MAX(k->r.x + k->r.w, r.x + r.w);
            k->r.x = x, k->r.w = e - x;
        }
    }
    return true;
}
static void links_place(Page *d) {
    d->links.n = 0;
    const Node *before = NULL;
    for (int i = 0; i < d->leafs.n && d->links.n < 5000; i++) {
        const Node *a = link_of(d->leafs.v[i]->node);
        if (a && a == before) d->links.v[d->links.n - 1].last = i;
        else if (a && link_ok(attr_get(a, A_href))) vec_push(&d->links, ((LinkSpot){.a = a, .first = i, .last = i}));
        else a = NULL;
        before = a;
    }
    if (d->links.n) lines_each(d, -1e9f, 1e9f, link_line, d);
    d->linked = true;
}
bool page_link(Page *d, int index, DocHit *out) {
    *out = (DocHit){0};
    if (!d->laid || index < 0) return false;
    if (!d->linked) links_place(d);
    if (index >= d->links.n) return false;
    link_fill(d, d->links.v[index].a, out);
    out->r = d->links.v[index].r;
    return true;
}
bool page_link_place(Page *d, int index, Rect *r) {
    if (!d->laid || index < 0) return false;
    if (!d->linked) links_place(d);
    if (index < d->links.n) *r = d->links.v[index].r;
    return index < d->links.n;
}
int page_deceptive(Page *d, DocHit *first) {
    int n = 0;
    *first = (DocHit){0};
    page_build(d); // what is not shown cannot deceive
    for (Node *a = d->tree.body; a;) {
        if (a->tag != T_TEXT && a->tag != T_toggle && a->st && a->st->display == DISP_NONE) { a = node_skip(a, d->tree.body); continue; }
        DocHit h = {0};
        if (a->tag == T_a && attr_get(a, A_href)) link_fill(d, a, &h);
        if (h.deceptive && !n++) d->lie_href = arena_strndup(&d->dom, h.raw_href, strlen(h.raw_href)), d->lie_text = arena_strndup(&d->dom, h.text, strlen(h.text));
        a = node_next(a, d->tree.body);
    }
    if (n) *first = (DocHit){.href = d->lie_href, .raw_href = d->lie_href, .text = d->lie_text, .deceptive = true};
    return n;
}
int page_tracker_urls(Page *d, const char **url, int max) {
    int n = 0;
    for (Node *x = page_trackers(d) ? d->tree.body : NULL; x && n < max; x = node_next(x, d->tree.body)) if (x->tracker || x->ground_spy) url[n++] = x->tracker ? attr_get(x, A_src) : x->st->bg_url;
    return n;
}
static bool toggle_at(const Box *b, float ox, float oy, Rect *r) {
    if (b->kind == BX_TOGGLE) { *r = rect(ox, oy, b->w, b->h); return true; }
    if (b->kind == BX_LINES) {
        for (int i = 0; i < b->lines->items.n; i++) {
            const Item *it = &b->lines->items.v[i];
            if ((it->kind == IT_ATOM || it->kind == IT_FLOAT || it->kind == IT_ABS) && toggle_at(it->box, ox + it->box->x + it->box->dx, oy + it->box->y + it->box->dy, r)) return true;
        }
        return false;
    }
    if (b->kind == BX_IMAGE) return false;
    for (const Box *c = b->first; c; c = c->next) if (toggle_at(c, ox + c->x + c->dx, oy + c->y + c->dy + b->drop, r)) return true;
    return false;
}
bool page_quote_button(Page *d, bool *folded, Rect *r) {
    if (!d->has_quote || !d->laid || !d->root) return false;
    if (folded) *folded = d->folded;
    return toggle_at(d->root, 0, 0, r);
}

// ── Where the pointer meets something ───────────────────────────
// What page_hit finds in a band of the letter, as rectangles: so the program answers for every move of the pointer without asking
typedef struct { Page *d; Places *to; float y0, y1; const Node *link[2]; int at[2]; } Find;
static int place_link(Find *f, const Node *a) { // its number in the table, -1 when it leads nowhere
    if (!a) return -1;
    for (int i = 0; i < 2; i++) if (f->link[i] == a) return f->at[i];
    int n = -1;
    DocHit h = {0};
    if (f->to->links.n < WIRE_LINKS) link_fill(f->d, a, &h);
    for (int i = 0; h.href && i < f->to->links.n && n < 0; i++) if (f->to->links.v[i].key == a->number) n = i;
    if (h.href && n < 0) {
        Arena *m = &f->to->mem;
        n = f->to->links.n;
        vec_push(&f->to->links, ((WLink){a->number, arena_strndup(m, h.href, strlen(h.href)), arena_strndup(m, h.raw_href, strlen(h.raw_href)), arena_strndup(m, h.text, strlen(h.text)), h.deceptive}));
    }
    f->link[1] = f->link[0], f->at[1] = f->at[0];
    f->link[0] = a, f->at[0] = n;
    return n;
}
static void place(Find *f, Area a, Rect clip) {
    a.in = rect_and(a.in, clip);
    if (a.in.w > 0 && a.in.h > 0 && f->to->areas.n < WIRE_ITEMS) vec_push(&f->to->areas, a);
}
static void places_in(Find *f, const Box *b, float ox, float oy, Rect clip) { // clip: the ink of everything around it
    Rect ink = rect(b->ink.x + ox, b->ink.y + oy, b->ink.w, b->ink.h), own = rect(ox, oy, b->w, b->h);
    if (ink.y > f->y1 || ink.y + ink.h < f->y0) return;
    clip = rect_and(clip, ink);
    if (clip.w <= 0 || clip.h <= 0) return;
    if (b->kind == BX_TOGGLE) { place(f, (Area){.kind = AREA_TOGGLE, .in = own, .r = own, .link = -1, .pic = -1}, clip); return; }
    if (b->kind == BX_IMAGE) {
        if (b->st->hidden || !b->node || b->node->tag != T_img) return;
        WSeen s = {.url = b->pic_no, .src = image_url(b->node), .alt = b->img.alt};
        vec_push(&f->to->pics, s);
        place(f, (Area){.kind = AREA_PIC, .in = own, .r = own, .link = place_link(f, link_of(b->node)), .pic = f->to->pics.n - 1}, clip);
        return;
    }
    if (b->kind == BX_LINES) {
        const Lines *L = b->lines;
        for (int i = 0; i < L->frags.n; i++) {
            const Frag *k = &L->frags.v[i];
            if (k->kind != FR_BOX || !k->box->node || k->box->node->tag != T_a || oy + k->y < f->y0 - 200 || oy + k->y > f->y1 + 200) continue;
            TextStyle ts = text_style(k->box->st);
            float asc = text_ascent(ts);
            Rect q = rect(ox + k->x, oy + k->y - asc - k->box->pt, k->w, asc + text_descent(ts) + k->box->pt + k->box->pb);
            place(f, (Area){.kind = AREA_BUTTON, .in = q, .r = q, .link = place_link(f, k->box->node), .pic = -1}, clip);
        }
        for (int i = 0; i < L->items.n; i++) {
            const Item *it = &L->items.v[i];
            if (it->kind == IT_ATOM || it->kind == IT_FLOAT || it->kind == IT_ABS) places_in(f, it->box, ox + it->box->x + it->box->dx, oy + it->box->y + it->box->dy, clip);
        }
        return;
    }
    for (const Box *c = b->first; c; c = c->next) places_in(f, c, ox + c->x + c->dx, oy + c->y + c->dy + b->drop, clip);
    if (b->kind == BX_TABLE && b->table->caption) places_in(f, b->table->caption, ox, oy, clip);
    if (b->node && b->node->tag == T_a) place(f, (Area){.kind = AREA_BUTTON, .in = own, .r = own, .link = place_link(f, b->node), .pic = -1}, clip);
}
static bool place_words(void *user, const Box *b, const Line *l, float ox, float oy) {
    Find *f = user;
    bool top = l == b->lines->lines.v || l[-1].y + l[-1].h < l->y;
    for (int i = l->frag; i < l->frag + l->nfrag; i++) {
        const Frag *k = &b->lines->frags.v[i];
        bool image = k->kind == FR_ATOM && k->box->kind == BX_IMAGE;
        if ((k->kind != FR_TEXT && !image) || k->box->st->hidden) continue;
        const Node *a = link_of(k->box->node);
        if (!a) continue;
        Rect r = rect(ox + k->x, oy + l->y, k->w, l->h);
        place(f, (Area){.kind = AREA_WORDS, .top = top, .in = r, .r = r, .link = place_link(f, a), .pic = -1}, rect(-1e7f, -1e7f, 2e7f, 2e7f));
    }
    return true;
}
void page_places(Page *d, float y0, float y1, Buf *out) {
    Places p = {0};
    if (d->laid && d->root) {
        Find f = {.d = d, .to = &p, .y0 = y0, .y1 = y1};
        places_in(&f, d->root, 0, 0, rect(-1e7f, -1e7f, 2e7f, 2e7f));
        lines_each(d, y0, y1, place_words, &f);
    }
    Wire w = wire_to(out);
    w_places(&w, &p, d->easel.pics.n);
    vec_free(&p.areas); vec_free(&p.links); vec_free(&p.pics);
    arena_free(&p.mem);
}
