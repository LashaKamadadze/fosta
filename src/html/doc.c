// A letter from bytes to pixels: parse once, style when colours, width or zoom ask
// for it, build boxes, lay them out when the width changes.
#include "html/style.h"
#include <math.h>

static bool declares(const char *s, size_t n, const char *what) { return find_ci(s, s + n, what) != NULL; }
static bool looks_designed(const Tree *t) { // a newsletter or a form letter, or something a person typed
    int tables = 0, grounds = 0;
    for (int i = 0; i < t->sheets.n; i++) {
        const Sheet *s = &t->sheets.v[i];
        if (declares(s->p, s->n, "@media") || declares(s->p, s->n, "max-width") || declares(s->p, s->n, "background")) return true;
    }
    for (Node *n = t->body; n; n = node_next(n, t->body)) {
        if (n->quote || n->tag == T_TEXT) continue;
        const char *st = attr_get(n, A_style);
        if (attr_get(n, A_bgcolor) || attr_get(n, A_background)) grounds++;
        if (st && (declares(st, strlen(st), "background") || declares(st, strlen(st), "max-width"))) {
            const char *b = find_ci(st, st + strlen(st), "background");
            if (!b || !(find_ci(b, b + strlen(b), "white") || find_ci(b, b + strlen(b), "#fff") || find_ci(b, b + strlen(b), "transparent") ||
                        find_ci(b, b + strlen(b), "rgb(255"))) grounds++;
        }
        if (n->tag == T_table && (attr_get(n, A_width) || attr_get(n, A_align) || (st && declares(st, strlen(st), "width")))) tables++;
        if (n->tag == T_center) tables++;
    }
    return tables > 1 || grounds > 2;
}
static Page *page_new(const DocOptions *o) {
    Page *d = xcalloc(1, sizeof *d);
    d->o = *o;
    d->zoom = 1;
    d->mark_now = -1;
    d->css = css_new(&d->dom);
    return d;
}
const char *whole_text(const char *s, size_t *n, Buf *mend) { // what is no UTF-8 is replaced once, here, and every NUL goes: from now on each text is whole
    *n = MIN(*n, (size_t)MAX_INPUT);
    if (utf8_good(s, *n)) return s;
    for (const char *p = s, *end = s + *n; p < end;) { u32 c = utf8_next(&p, end); if (c) buf_utf8(mend, c); }
    *n = mend->n;
    return mend->p ? mend->p : "";
}
static void open_letter(Page *d, const char *html, size_t n, bool bare) {
    Buf mend = {0};
    html = whole_text(html, &n, &mend);
    parse_html(&d->tree, &d->dom, html, n);
    for (int i = 0; i < d->tree.sheets.n; i++) css_add(d->css, d->tree.sheets.v[i].p, d->tree.sheets.v[i].n, d->tree.sheets.v[i].media, false);
    buf_free(&mend);
    if (bare) return;
    autolink(&d->tree);
    quotes_mark(d);
    d->designed = !d->is_text && looks_designed(&d->tree);
    int links = 0;
    for (Node *x = d->tree.body; x; x = node_next(x, d->tree.body)) {
        if (x->tag == T_select) { // shows one of its choices
            Node *pick = NULL;
            for (Node *o = node_next(x, x); o; o = node_next(o, x)) if (o->tag == T_option && (!pick || attr_named(o, "selected"))) pick = o;
            for (Node *o = node_next(x, x); o; o = node_next(o, x)) if (o->tag == T_option && o != pick) attr_set(&d->dom, o, A_hidden, "");
        }
        if (x->tag == T_a) x->number = ++links;
        if (x->tag == T_a) for (int i = 0; i < x->nattr; i++) // what may not be opened does not look like a link either
            if (x->attr[i].id == A_href && !link_ok(x->attr[i].val)) x->attr[i].id = A_OTHER, x->attr[i].name = "x-href";
    }
}
static const Image *stand_in(const char *url, bool *pending, bool *blocked, void *user) { // no picture is here: any one of a size that can be seen
    (void)url, (void)pending, (void)blocked, (void)user;
    static const Image any = {.w = 100, .h = 100, .frames = 1, .opaque = true};
    return &any;
}
Page *page_bare(const char *html, size_t n) {
    Page *d = page_new(&(DocOptions){.image = stand_in, .body = {.size = 15, .weight = 400}});
    open_letter(d, html, n, true);
    return d;
}
Page *page_html(const char *html, size_t n, const DocOptions *o) {
    Page *d = page_new(o);
    open_letter(d, html, n, false);
    return d;
}
Page *page_text(const char *text, size_t n, bool flowed, const DocOptions *o) {
    Page *d = page_new(o);
    d->is_text = true;
    Buf b = {0};
    text_to_html(text, n, flowed, &b);
    open_letter(d, b.p ? b.p : "", b.n, false);
    buf_free(&b);
    return d;
}
void page_free(Page *d) {
    if (!d) return;
    boxes_free(d);
    easel_free(&d->easel);
    vec_free(&d->all_lines);
    vec_free(&d->all_tables);
    vec_free(&d->leafs);
    vec_free(&d->grounds);
    vec_free(&d->marks);
    vec_free(&d->links);
    vec_free(&d->tree.sheets);
    css_free(d->css);
    arena_free(&d->boxes);
    arena_free(&d->dom);
    buf_free(&d->hit_text);
    buf_free(&d->hit_href);
    buf_free(&d->hit_raw);
    free(d->needle);
    free(d);
}
void page_set_options(Page *d, const DocOptions *o) {
    const DocOptions *a = &d->o;
    bool same = a->dark == o->dark && a->keep_colors == o->keep_colors && a->text == o->text && a->link == o->link && a->quote == o->quote && a->sheet == o->sheet &&
                a->body.size == o->body.size && a->body.family == o->body.family && a->body.weight == o->body.weight && a->body.italic == o->body.italic &&
                a->image == o->image && a->user == o->user;
    d->o = *o;
    if (!same) d->styled = d->built = d->laid = false;
}
void page_images_changed(Page *d) { d->built = d->laid = false; }

const char *image_url(const Node *n) {
    const char *src = attr_get(n, n->tag == T_video ? A_poster : A_src);
    while (src && *src && (u8)*src <= ' ') src++;
    return src && *src ? src : NULL;
}
bool from_web(const char *url) {
    while (*url && (u8)*url <= ' ') url++;
    return str_istarts(url, "http:") || str_istarts(url, "https:") || str_starts(url, "//");
}
const Image *page_image(Page *d, const char *url, bool *pending, bool *blocked, int *number, const Image **size) {
    *size = NULL;
    while (*url && (u8)*url <= ' ') url++;
    if (!image_url_ok(url) || !d->o.image || d->easel.pics.n >= WIRE_PICS) return NULL; // file:, relative and unknown addresses lead nowhere
    char full[4096];
    if (str_starts(url, "//") && snprintf(full, sizeof full, "https:%s", url) < (int)sizeof full) url = full;
    const Image *im = d->o.image(url, pending, blocked, d->o.user);
    if (!(im && im->w > 0 && im->h > 0)) im = NULL;
    *size = im;
    if (*pending) im = NULL;
    *number = d->easel.pics.n;
    vec_push(&d->easel.pics, im);
    return im;
}

// ── Pictures that report back ───────────────────────────────────
// By their size, their address, or because nobody would see them. That is decided when the letter has its styles: many
// bring a second logo for the dark, hidden by the element's own style until a sheet shows it. Trackers are never asked for
static bool sheet_shows(const Page *d, const Node *n, i64 *left) { // some rule for its class or id, for whatever screen, gives it a place
    static const AttrId by[] = {A_class, A_id};
    for (int k = 0; k < 2; k++) for (const char *w = attr_get(n, by[k]); w && *w;) {
        while (space(*w)) w++;
        size_t len = strcspn(w, " \t\r\n\f");
        for (int i = 0; i < d->tree.sheets.n && len; i++) {
            const Sheet *s = &d->tree.sheets.v[i];
            for (const char *p = s->p, *end = p + s->n; p < end && (*left -= end - p) > 0;) {
                const char *at = memmem(p, (size_t)(end - p), w, len);
                if (!at) break;
                p = at + len;
                if (at == s->p || at[-1] != (k ? '#' : '.') || (p < end && ((low(*p) >= 'a' && low(*p) <= 'z') || (*p >= '0' && *p <= '9') || *p == '-' || *p == '_'))) continue;
                const char *open = memchr(p, '{', (size_t)(end - p)), *close = open ? memchr(open, '}', (size_t)(end - open)) : NULL, *body = open ? open + 1 : NULL, *name, *val;
                size_t nn, vn;
                bool imp;
                while (close && decl_next(&body, close, &name, &nn, &val, &vn, &imp))
                    if (nn == 7 && find_ci(name, name + 7, "display") && !find_ci(val, val + vn, "none")) return true;
            }
        }
        w += len;
    }
    return false;
}
static void find_trackers(Page *d) {
    float px = d->zoom;
    i64 left = 64 << 20;
    d->trackers = 0;
    d->hides = false;
    for (Node *x = d->tree.body; x; x = node_next(x, d->tree.body)) {
        x->cleared = x->ground_cleared = x->ground_spy = false; // other styles, another look
        if (x->tag != T_img) continue;
        const char *url = image_url(x);
        const Style *s = x->st;
        x->tracker = image_is_tracker(x, url);
        if (!x->tracker && s->display == DISP_NONE) x->tracker = image_declares_hidden(x) && !sheet_shows(d, x, &left);
        else if (!x->tracker && url && !str_istarts(url, "cid:") && !str_istarts(url, "data:")) { // shown, but to nobody's eye
            #define UPTO(v, most) ((v).kind && !(v).pct && (v).px <= (most) * px)
            bool thin = UPTO(s->width, 2) || UPTO(s->max_w, 2), low_ = UPTO(s->height, 2) || UPTO(s->max_h, 2);
            x->tracker = s->hidden || s->opacity <= 0.01f || (thin && low_) || UPTO(s->max_w, 0) || UPTO(s->max_h, 0) || UPTO(s->width, 0) || UPTO(s->height, 0);
            #undef UPTO
        }
        d->trackers += x->tracker;
    }
}

// What styles alone do not tell: a picture may lie outside of the letter, or inside of a box that is clear, clipped or has no
// size. So the boxes are laid out once without the pictures from the web, and only those that somebody can see are asked for
typedef struct { float from, to; } Lies;
typedef struct { Page *d; float x0, y0, x1, y1, alpha; bool leafs; struct Along { Vec(Lies) v; } *along; } Eye; // the part that can be seen; leafs: only looks which of them can. along: only notes where they lie
static void spy(Page *d, Node *n, bool ground) {
    if (ground) n->ground_spy = true; else n->tracker = true;
    d->trackers++;
    d->hides = true;
}
static bool in_sight(const Eye *e, float x, float y, float w, float h) {
    float x0 = MAX(x, e->x0), y0 = MAX(y, e->y0), x1 = MIN(x + w, e->x1), y1 = MIN(y + h, e->y1), px = e->d->zoom;
    return e->alpha > 0.01f && x1 - x0 > 0.5f * px && y1 - y0 > 0.5f * px && (x1 - x0 > 2 * px || y1 - y0 > 2 * px);
}
static void look(const Box *b, float x, float y, Eye e) {
    Page *d = e.d;
    const Style *s = b->st;
    Node *n = b->node;
    if (b->kind == BX_LINES) {
        for (int i = 0; e.leafs && i < b->lines->lines.n; i++) {
            const Line *l = &b->lines->lines.v[i];
            for (int k = l->frag; k < l->frag + l->nfrag; k++) {
                const Frag *f = &b->lines->frags.v[k];
                if (f->kind == FR_TEXT && !f->box->st->hidden && f->box->st->size >= 1 && in_sight(&e, x + f->x, y + l->y, MAX(f->w, 1), l->h)) {
                    if (e.along) { vec_push(&e.along->v, ((Lies){x + f->x, x + f->x + f->w})); continue; }
                    if (f->box->unseen) f->box->begins = y + l->y;
                    f->box->unseen = false;
                    f->box->ends = y + l->y + l->h;
                }
            }
        }
        for (int i = 0; i < b->lines->items.n; i++) {
            const Item *it = &b->lines->items.v[i];
            if (it->kind == IT_ATOM || it->kind == IT_FLOAT || it->kind == IT_ABS) look(it->box, x + it->box->x + it->box->dx, y + it->box->y + it->box->dy, e);
        }
        return;
    }
    if (s->cut && b->abs) e.alpha = 0;
    e.alpha *= s->opacity;
    bool seen = in_sight(&e, x, y, b->w, b->h) && !s->hidden;
    if (e.along && b->kind == BX_IMAGE) { if (seen) vec_push(&e.along->v, ((Lies){x, x + b->w})); return; }
    if (e.leafs && b->kind == BX_IMAGE) { Box *p = (Box *)b; p->unseen = !seen; p->begins = y, p->ends = y + b->h; return; }
    if (!e.leafs && n && s->bg_url && from_web(s->bg_url) && !n->ground_spy && !n->ground_cleared) { if (seen || b == d->root) n->ground_cleared = true; else spy(d, n, true); }
    if (b->kind == BX_IMAGE) {
        const char *url = image_url(n);
        if (!url || !from_web(url) || n->cleared || n->tracker) return;
        if (in_sight(&e, x + b->pl, y + b->pt, b->w - b->pl - b->pr, b->h - b->pt - b->pb) && !s->hidden) n->cleared = true; else spy(d, n, false);
        return;
    }
    if (s->clip && b != d->root) e.x0 = MAX(e.x0, x), e.y0 = MAX(e.y0, y), e.x1 = MIN(e.x1, x + b->w), e.y1 = MIN(e.y1, y + b->h);
    if (b->kind == BX_TABLE && b->table->caption) look(b->table->caption, x + b->table->caption->x, y, e);
    for (const Box *c = b->first; c; c = c->next) look(c, x + c->x + c->dx, y + c->y + c->dy + b->drop, e);
}
static void decide_pictures(Page *d, float width) {
    layout_root(d, width);
    // One can scroll to the right and down, but not that far; and never to the left or up
    look(d->root, 0, 0, (Eye){d, 0, 0, width + 2000 * d->zoom, 1e9f, 1, false, NULL});
}
static int by_place(const void *a, const void *b) { const float x = ((const Lies *)a)->from, y = ((const Lies *)b)->from; return (x > y) - (x < y); }
void sight_mark(Page *d) {
    if (d->sighted || !d->laid) return;
    d->sighted = true;
    for (int i = 0; i < d->leafs.n; i++) d->leafs.v[i]->unseen = d->leafs.v[i]->kind == BX_TEXT;
    // A table of forty columns is wider than one scrolls to a word that stands alone. One goes on as long as something follows: its last column is no secret (854)
    const float gap = 2000 * d->zoom;
    float right = d->width + gap;
    struct Along all = {0};
    look(d->root, 0, 0, (Eye){d, 0, 0, 1e9f, 1e9f, 1, true, &all});
    if (all.v.n) qsort(all.v.v, (size_t)all.v.n, sizeof *all.v.v, by_place);
    for (int i = 0; i < all.v.n && all.v.v[i].from < right; i++) right = MAX(right, all.v.v[i].to + gap);
    vec_free(&all.v);
    look(d->root, 0, 0, (Eye){d, 0, 0, right, 1e9f, 1, true, NULL});
}

// A bar code made of table cells: dark ones without words, with gaps between them. No scanner reads it dark on dark
static bool find_codes(Page *d) {
    bool found = false;
    for (Node *row = d->tree.body; row; row = node_next(row, d->tree.body)) {
        if (row->tag != T_tr) continue;
        int bars = 0;
        bool dark = false;
        for (const Node *c = row->first; c && bars < 3; c = c->next) {
            if (c->tag != T_td) continue;
            const Node *in = c->first;
            if (in && (in->next || in->tag != T_TEXT || !(in->ws || str_eq(in->text, "\xC2\xA0")))) { bars = 0; dark = false; continue; }
            bool now = c->st->bg >> 24 > 200 && c->st->display == DISP_CELL && oklab(c->st->bg_src).L < 0.35f;
            bars += now && !dark;
            dark = now;
        }
        Node *t = row;
        while (bars >= 3 && t && t->tag != T_table) t = t->parent;
        if (bars >= 3 && t && !t->code && !t->st->kept) t->code = found = true;
    }
    return found;
}

static bool ground_there(void *user, const char *url) {
    const Page *d = user;
    u64 h = hash_str(url);
    for (int i = 0; i < d->grounds.n; i++) if (d->grounds.v[i] == h) return true;
    return false;
}
static StyleEnv env_of(const Page *d, float width) {
    const DocOptions *o = &d->o;
    StyleEnv e = {.width = width / d->zoom, .zoom = d->zoom, .dark = o->dark && !o->keep_colors, .recolor = o->dark && !o->keep_colors, .quirks = d->tree.quirks,
                  .reader = !d->designed, .text = o->text, .link = o->link, .quote = o->quote, .sheet = o->sheet, .body = o->body, .there = ground_there, .user = (void *)d};
    if (o->dark && o->keep_colors) e.text = 0xFF17202C, e.link = 0xFF1C5C9E, e.sheet = 0xFFFFFFFF, e.dark = false;
    if (e.body.size < 6) e.body.size = 15;
    return e;
}
static void restyle(Page *d, float width) {
    StyleEnv e = env_of(d, width);
    css_apply(d->css, &d->tree, &e);
    if (e.recolor && find_codes(d)) css_apply(d->css, &d->tree, &e);
    find_trackers(d);
    d->media = css_media_state(d->css, &e);
    d->styled = true;
    d->built = false;
}
static float measure_of(const Page *d) { // plain letters keep to a line one can read
    float width = d->width > 0 ? d->width : 700;
    return d->designed ? width : MIN(width, 72 * d->o.body.size * d->zoom * 0.62f);
}
void page_build(Page *d) { // boxes, for those who want to look before the first layout
    if (!d->styled) restyle(d, d->width > 0 ? d->width : 700);
    if (d->built) return;
    int leafs = d->leafs.n;
    for (int round = 0; round < 5; round++) {
        d->grounds_new = false;
        d->undecided = 0;
        boxes_build(d);
        if (d->folded && !d->button) { d->has_quote = d->folded = false; continue; } // nothing may be folded that nobody can unfold
        if (d->undecided) decide_pictures(d, measure_of(d));
        else if (d->grounds_new && d->o.dark && !d->o.keep_colors) restyle(d, d->width > 0 ? d->width : 700); // now there are pictures behind the words
        else break;
    }
    d->built = true;
    d->laid = false;
    if (d->has_sel && leafs != d->leafs.n) d->has_sel = false; // places have moved
    if (d->needle) { int now = d->mark_now; find_again(d); if (now < d->marks.n) d->mark_now = now; }
}
float page_layout(Page *d, float width, float zoom) {
    width = CLAMP(width, 40, 20000);
    zoom = CLAMP(zoom, 0.1f, 10);
    if (d->laid && d->width == width && d->zoom == zoom) return d->out_h;
    if (zoom != d->zoom) d->styled = false;
    d->zoom = zoom;
    if (d->styled && width != d->width) { // another width may bring other rules
        StyleEnv e = env_of(d, width);
        if (d->hides || css_uses_viewport(d->css) || css_media_state(d->css, &e) != d->media) d->styled = false;
    }
    d->width = width;
    if (!d->styled) restyle(d, width);
    page_build(d);
    layout_root(d, measure_of(d));
    d->out_h = ceilf(d->root->h);
    d->out_w = d->root->ink.x + d->root->ink.w;
    d->laid = true;
    d->linked = d->sighted = false;
    return d->out_h;
}
float page_width(Page *d) { return d->laid ? MAX(d->width, ceilf(d->out_w - 0.5f)) : d->width; }
void page_toggle_quote(Page *d) {
    if (!d->has_quote) return;
    d->folded = !d->folded;
    d->built = d->laid = false;
    d->has_sel = false;
}
bool page_has_quote(Page *d) { return d->has_quote; }
bool page_designed(Page *d) { return d->designed; }
// Whether a letter colours the ground of all of it, not only of boxes in it
static bool painted(const Page *d, const Node *n) {
    const Style *st = n->st;
    if (!st || st->display == DISP_NONE) return false;
    if (st->bg_url || st->grad) return true;
    Color c = d->o.dark && !d->o.keep_colors ? st->bg_src : st->bg;
    return c >> 24 > 8 && (c & 0xFFFFFF) != 0xFFFFFF;
}
bool page_paints_page(Page *d) {
    if (!d->tree.body) return false;
    if (!d->styled) restyle(d, d->width > 0 ? d->width : 700);
    if (painted(d, d->tree.body)) return true;
    bool table = false, div = false; // the first of each: the frame that everything else stands in
    for (Node *n = d->tree.body; n && !(table && div); n = node_next(n, d->tree.body)) {
        if ((n->tag != T_table || table) && (n->tag != T_div || div)) continue;
        if (n->tag == T_div) div = true; else table = true;
        const Style *st = n->st;
        bool wide = st && (n->tag == T_div ? st->max_w.kind != D_LEN && (st->width.kind != D_LEN || st->width.pct >= 100) : st->width.kind == D_LEN && st->width.pct >= 100);
        if (wide && painted(d, n)) return true;
    }
    return false;
}
int page_blocked_images(Page *d) { page_build(d); return d->blocked; }
int page_trackers(Page *d) {
    page_build(d);
    return d->trackers;
}
