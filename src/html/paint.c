// What a letter that has been laid out shows: the items of wire.h, in the coordinates of the letter. Only what is near the band
// asked for is touched. Nothing here knows the pixel grid or a picture's pixels: show.c, in the program, puts it on the screen.
#include "html/internal.h"
#include <math.h>

typedef struct { Page *d; Wire w; Rect see; int count; } Paint;
static void put(Paint *p, WItem it) {
    if (p->count >= WIRE_ITEMS - 1000 && it.kind < W_CLIP) return; // more than anybody could look at; what is open is still closed
    p->count++;
    w_item(&p->w, &it);
}
static bool seen(const Paint *p, Rect r) {
    return r.x < p->see.x + p->see.w && r.x + r.w > p->see.x && r.y < p->see.y + p->see.h && r.y + r.h > p->see.y;
}

// ── Grounds ─────────────────────────────────────────────────────
static WBox ground(const Style *s, Rect r) {
    WBox b = {.r = r, .bg = s->bg, .pic = -1, .open = true, .close = true};
    if (s->grad) b.fades = true, b.grad = *s->grad;
    return b;
}
static void behind(WBox *b, const Style *s, int pic) { // the picture behind it
    b->pic = pic;
    b->size = s->bg_size, b->repeat_x = s->bg_repeat_x, b->repeat_y = s->bg_repeat_y;
    b->w = s->bg_w, b->h = s->bg_h, b->x = s->bg_x, b->y = s->bg_y;
}
static void rounded(WBox *b, const Style *s) {
    for (int i = 0; i < 4; i++) b->radius[i] = s->radius[i], b->rounded |= s->radius[i].kind != 0;
}
static void framed(WBox *b, const Style *s) {
    b->framed = true;
    for (int i = 0; i < 4; i++) b->bw[i] = s->bwidth[i], b->bs[i] = s->bstyle[i], b->bc[i] = s->bcolor[i];
}
static float round_of(const Style *s, float w, float h) { // the largest radius
    float max = 0, half = MIN(w, h) / 2;
    for (int i = 0; i < 4; i++) if (s->radius[i].kind) max = MAX(max, CLAMP(s->radius[i].px + s->radius[i].pct / 100 * MIN(w, h), 0, half));
    return max;
}
static void decorate(Paint *p, Box *b, Rect r) {
    const Style *s = b->st;
    if (s->hidden) return;
    WItem it = {.kind = W_BOX, .box = ground(s, r)};
    WBox *q = &it.box;
    q->own = true;
    q->plate = s->plate;
    rounded(q, s);
    if (b->paint) behind(q, s, b->paint_no);
    if (s->has_shadow) q->shaded = true, q->shadow = s->shadow;
    if (!(b->kind == BX_TABLE && s->collapse && b->table->cells.n) && b->kind != BX_ROW && s->bwidth[0] + s->bwidth[1] + s->bwidth[2] + s->bwidth[3] > 0) framed(q, s);
    if (q->bg >> 24 || q->fades || q->pic >= 0 || q->shaded || q->framed || q->plate) put(p, it);
}

// ── Pictures ────────────────────────────────────────────────────
static void picture(Paint *p, Box *b, float x, float y) {
    const Style *s = b->st;
    if (s->hidden || b->w <= 0 || b->h <= 0) return;
    decorate(p, b, rect(x, y, b->w, b->h));
    Rect r = rect(x + b->pl, y + b->pt, b->w - b->pl - b->pr, b->h - b->pt - b->pb);
    float max = round_of(s, b->w, b->h);
    if (b->img.im) {
        bool plate = !s->kept && p->d->o.dark && !p->d->o.keep_colors;
        put(p, (WItem){.kind = W_PIC, .pic = {.r = r, .radius = max, .alpha = s->opacity, .pic = b->pic_no, .plate = plate, .ground = s->bg_new | 0xFF000000}});
    } else if (*b->img.alt || b->blocked || b->pending)
        put(p, (WItem){.kind = W_GAP, .gap = {.r = r, .radius = max, .size = s->size, .c = s->color, .alt = b->img.alt, .n = (int)strlen(b->img.alt)}});
}

// ── Text ────────────────────────────────────────────────────────
static bool mixed(const Frag *f) { return f->box->run && f->box->run->has_rtl; } // then every piece is shaped as part of its paragraph
static const Run *shaped(const Frag *f, TextStyle ts) { return text_run_in(ts, f->box->t.text, f->box->t.n, f->at, f->at + f->n, f->rtl); }
static bool by_word(const Frag *f) { return f->sp != 0 || f->box->st->word != 0; }
float frag_x(const Frag *f, int byte) {
    const Box *b = f->box;
    TextStyle ts = text_style(b->st);
    const char *s = b->t.text + f->at;
    byte = CLAMP(byte, 0, f->n);
    if (s[0] == '\t') return byte ? f->w : 0;
    if (mixed(f)) return run_pos(shaped(f, ts), s, byte);
    if (!by_word(f)) return byte == f->n ? f->w : text_pos(ts, s, f->n, byte);
    float x = 0, space = text_width(ts, " ", 1) + b->st->word + f->sp;
    for (int i = 0; i < f->n && i < byte;) {
        if (s[i] == ' ') { x += space; i++; continue; }
        int j = i;
        while (j < f->n && s[j] != ' ') j++;
        x += byte < j ? text_pos(ts, s + i, j - i, byte - i) : text_width(ts, s + i, j - i);
        i = j;
    }
    return x;
}
int frag_at(const Frag *f, float x) {
    const Box *b = f->box;
    TextStyle ts = text_style(b->st);
    const char *s = b->t.text + f->at;
    if (s[0] == '\t') return x > f->w / 2;
    if (mixed(f)) return run_hit(shaped(f, ts), s, x);
    if (!by_word(f)) return x >= f->w ? f->n : text_hit(ts, s, f->n, x);
    float at = 0, space = text_width(ts, " ", 1) + b->st->word + f->sp;
    for (int i = 0; i < f->n;) {
        if (s[i] == ' ') { if (x < at + space / 2) return i; at += space; i++; continue; }
        int j = i;
        while (j < f->n && s[j] != ' ') j++;
        float w = text_width(ts, s + i, j - i);
        if (x < at + w) return i + text_hit(ts, s + i, j - i, x - at);
        at += w;
        i = j;
    }
    return f->n;
}
static void lit(Paint *p, const Frag *f, WLit k, int from, int to) { // a stretch of text gets a ground
    if (from >= to) return;
    float a = frag_x(f, from), b = frag_x(f, to);
    if (a > b) { float t = a; a = b; b = t; }
    if (f->rtl && from == 0 && to == f->n) a = 0, b = f->w;
    k.x += a;
    k.w = b - a;
    put(p, (WItem){.kind = W_LIT, .lit = k});
}
static void text(Paint *p, const Frag *f, float ox, float oy, const Line *line) {
    const Box *b = f->box;
    const Style *s = b->st;
    if (s->hidden || !f->n) return;
    TextStyle ts = text_style(s);
    float x = ox + f->x, y = oy + f->y, a = text_ascent(ts), d = text_descent(ts);
    int from, to, now_from = 0, now_to = 0;
    if (p->d->marks.n) {
        int lo = 0, hi = p->d->marks.n;
        while (lo < hi) {
            int mid = (lo + hi) / 2;
            const Spot e = p->d->marks.v[mid].b;
            if (e.leaf < b->seq || (e.leaf == b->seq && e.at <= f->at)) lo = mid + 1; else hi = mid;
        }
        for (; lo < p->d->marks.n; lo++) {
            const Span m = p->d->marks.v[lo];
            if (m.a.leaf > b->seq || (m.a.leaf == b->seq && m.a.at >= f->at + f->n)) break;
            from = m.a.leaf < b->seq ? 0 : m.a.at - f->at;
            to = m.b.leaf > b->seq ? f->n : m.b.at - f->at;
            Color c = p->d->o.find;
            from = CLAMP(from, 0, f->n), to = CLAMP(to, 0, f->n);
            if (lo == p->d->mark_now) now_from = from, now_to = to;
            lit(p, f, (WLit){.x = x, .top = y, .up = a, .down = d, .c = lo == p->d->mark_now ? c | 0xFF000000 : with_alpha(c, 0.4f), .radius = 2}, from, to);
        }
    }
    if (page_selected(p->d, b->seq, b->t.n, &from, &to))
        lit(p, f, (WLit){.x = x, .line = true, .top = oy + line->y, .bottom = oy + line->y + line->h, .c = p->d->o.select}, CLAMP(from - f->at, 0, f->n), CLAMP(to - f->at, 0, f->n));
    WText t = {.x = x, .y = y, .w = f->w, .ts = ts, .c = s->color, .s = b->t.text + f->at, .n = f->n, .hyphen = f->hyphen, .deco = s->deco, .deco_c = s->deco_color ? s->deco_color : s->color};
    if (mixed(f)) { // shaped as a part of its paragraph
        t.mixed = true, t.rtl = f->rtl, t.at = f->at;
        const char *all = b->t.text;
        int n = b->t.n;
        if (n > WIRE_PARA) { // of one that never ends what is around it
            int lo = MAX(f->at - 256, 0), hi = MIN(f->at + f->n + 256, n);
            while (lo > 0 && ((u8)all[lo] & 0xC0) == 0x80) lo--;
            while (hi < n && ((u8)all[hi] & 0xC0) == 0x80) hi++;
            all += lo, n = hi - lo, t.at -= lo;
        }
        if (p->w.para != all || p->w.para_n != n) put(p, (WItem){.kind = W_PARA, .text = {.s = all, .n = n}});
    } else if (by_word(f)) t.spaced = true, t.space = s->word + f->sp;
    if (now_to > now_from) { // the match one stands on: dark on the bright mark
        float l = frag_x(f, now_from), r = frag_x(f, now_to);
        t.now = true, t.a = MIN(l, r), t.b = MAX(l, r);
        t.now_c = oklab(p->d->o.find).L > 0.6f ? 0xFF17202C : 0xFFFFFFFF;
    }
    put(p, (WItem){.kind = W_TEXT, .text = t});
}

// ── Boxes ───────────────────────────────────────────────────────
static void box(Paint *p, Box *b, float x, float y);
static int line_from(const Lines *L, float y) { // the first line that ends below y
    int lo = 0, hi = L->lines.n;
    while (lo < hi) {
        int mid = (lo + hi) / 2;
        if (L->lines.v[mid].y + L->lines.v[mid].h * 2 + 40 < y) lo = mid + 1; else hi = mid;
    }
    return lo;
}
static void lines(Paint *p, Box *b, float x, float y) {
    const Lines *L = b->lines;
    for (int i = line_from(L, p->see.y - y); i < L->lines.n; i++) {
        const Line *n = &L->lines.v[i];
        if (y + n->y - n->h - 40 > p->see.y + p->see.h) break;
        for (int k = n->frag; k < n->frag + n->nfrag; k++) { // grounds first, then what stands on them
            const Frag *f = &L->frags.v[k];
            if (f->kind != FR_BOX || f->w <= 0) continue;
            const Style *s = f->box->st;
            if (s->hidden) continue;
            TextStyle ts = text_style(s);
            float a = text_ascent(ts), d = text_descent(ts), top = f->box->pt, bottom = f->box->pb;
            WItem it = {.kind = W_BOX, .box = ground(s, rect(x + f->x, y + f->y - a - top, f->w, a + d + top + bottom))};
            it.box.open = f->open, it.box.close = f->close;
            rounded(&it.box, s);
            if (s->bwidth[0] + s->bwidth[1] + s->bwidth[2] + s->bwidth[3] > 0) framed(&it.box, s);
            if (it.box.bg >> 24 || it.box.fades || it.box.framed) put(p, it);
        }
        for (int k = n->frag; k < n->frag + n->nfrag; k++) {
            const Frag *f = &L->frags.v[k];
            if (f->kind == FR_TEXT) text(p, f, x, y, n);
            else if (f->kind == FR_ATOM) {
                Box *a = f->box;
                box(p, a, x + a->x + a->dx, y + a->y + a->dy);
                int from, to;
                if (a->kind == BX_IMAGE && page_selected(p->d, a->seq, 1, &from, &to) && to > from)
                    put(p, (WItem){.kind = W_RECT, .rect = {.r = rect(x + a->x, y + a->y, a->w, a->h), .c = with_alpha(p->d->o.select, 0.6f)}});
            }
        }
    }
    for (int i = 0; i < L->items.n; i++) if (L->items.v[i].kind == IT_FLOAT || L->items.v[i].kind == IT_ABS) {
        Box *a = L->items.v[i].box;
        box(p, a, x + a->x + a->dx, y + a->y + a->dy);
    }
}
static const Line *first_line(const Box *b, float *y) { // for the marker of a list item
    if (b->kind == BX_LINES) return b->lines->lines.n ? &b->lines->lines.v[0] : NULL;
    if (b->kind == BX_TABLE || b->kind == BX_IMAGE) return NULL;
    for (const Box *c = b->first; c; c = c->next) {
        if (c->floats || c->abs) continue;
        const Line *l = first_line(c, y);
        if (l) { *y += c->y; return l; }
        if (c->h > 0) return NULL;
    }
    return NULL;
}
static void marker(Paint *p, const Box *b, float x, float y) {
    float ly = 0, asc, desc;
    const Line *l = first_line(b, &ly);
    const Style *s = b->st;
    box_height_of_line(s, &asc, &desc);
    float base = y + (l ? ly + l->base : b->pt + asc), z = s->size, gap = z * 0.5f;
    bool rtl = s->dir;
    if (s->list <= LS_SQUARE) { // drawn, so that every font gives the same
        float r = z * 0.17f;
        put(p, (WItem){.kind = W_MARK, .mark = {.kind = s->list == LS_DISC ? 0 : s->list == LS_CIRCLE ? 1 : 2, .x = rtl ? x + b->w + gap + r : x - gap - r, .y = base, .size = z, .c = s->color}});
        return;
    }
    TextStyle ts = text_style(s);
    ts.tabular = true;
    float w = text_width(ts, b->marker, -1);
    put(p, (WItem){.kind = W_TEXT, .text = {.x = rtl ? x + b->w + gap : x - gap - w, .y = base, .ts = ts, .c = s->color, .s = b->marker, .n = (int)strlen(b->marker)}});
}
static void box(Paint *p, Box *b, float x, float y) {
    Rect ink = b->ink;
    ink.x += x; ink.y += y;
    if (!seen(p, inset(ink, -2, -2))) return;
    if (b->kind == BX_LINES) { lines(p, b, x, y); return; }
    if (b->kind == BX_IMAGE) { picture(p, b, x, y); return; }
    if (b->kind == BX_TOGGLE) { put(p, (WItem){.kind = W_TOGGLE, .mark = {.x = x, .y = y, .c = b->st->color}}); return; }
    const Style *s = b->st;
    if (s->opacity <= 0.01f || (s->cut && b->abs)) return;
    if (s->opacity < 1) put(p, (WItem){.kind = W_ALPHA, .clip.alpha = s->opacity});
    bool bare = b->kind == BX_CELL && s->empty_hide && !b->first;
    if (b == p->d->root) {} // its ground covers the whole letter, page_show saw to it
    else if (b->kind == BX_TABLE && b->table->caption) { // the caption stands outside of the frame
        float c = b->table->caption->h;
        decorate(p, b, rect(x, y + c, b->w, b->h - c));
    } else if (!bare) decorate(p, b, rect(x, y, b->w, b->h));
    if (b->marker && !s->hidden) marker(p, b, x, y);
    if (s->clip && b != p->d->root)
        put(p, (WItem){.kind = W_CLIP, .clip = {.r = rect(x + s->bwidth[LEFT], y + s->bwidth[TOP], b->w - s->bwidth[LEFT] - s->bwidth[RIGHT], b->h - s->bwidth[TOP] - s->bwidth[BOTTOM]), .radius = round_of(s, b->w, b->h)}});
    if (b->kind == BX_TABLE && b->table->caption) box(p, b->table->caption, x + b->table->caption->x, y);
    for (int pass = 0; pass < 3; pass++) { // blocks, then floats, then what was placed by hand
        bool more = false;
        for (Box *c = b->first; c; c = c->next) {
            int when = c->abs ? 2 : c->floats ? 1 : 0;
            if (when > pass) more = true;
            if (when == pass) box(p, c, x + c->x + c->dx, y + c->y + c->dy + b->drop);
        }
        if (!more) break;
    }
    if (s->clip && b != p->d->root) put(p, (WItem){.kind = W_UNCLIP});
    if (s->opacity < 1) put(p, (WItem){.kind = W_UNALPHA});
}

void page_show(Page *d, float y0, float y1, Buf *out) {
    if (!d->laid || !d->root) return;
    Paint p = {.d = d, .w = wire_to(out), .see = rect(-1e7f, y0, 2e7f, y1 - y0)};
    const Style *s = d->root->st;
    Rect all = rect(0, 0, MAX(d->out_w, d->width), d->out_h);
    if (d->o.dark && d->o.keep_colors) // white paper with a margin, where the design has none
        put(&p, (WItem){.kind = W_SHEET, .rect = {.r = all, .c = 0xFFFFFFFF, .edge = d->designed ? 0 : 12 * d->zoom}});
    if (s->bg >> 24 || s->grad || d->root->paint) {
        WItem it = {.kind = W_BOX, .box = ground(s, all)};
        it.box.own = true;
        if (d->root->paint) behind(&it.box, s, d->root->paint_no);
        put(&p, it);
    }
    box(&p, d->root, 0, 0);
}
void page_draw(Page *d, DrawList *dl, float x, float y, Rect visible) {
    if (!d->laid || !d->root || visible.w <= 0 || visible.h <= 0) return;
    Buf b = {0};
    Show s = {0};
    page_show(d, visible.y - y, visible.y + visible.h - y, &b);
    if (show_read(&s, b.p, b.n, d->easel.pics.n)) show_draw(&s, &d->easel, &d->o, d->zoom, dl, x, y, visible);
    show_free(&s);
    buf_free(&b);
}

// ── Finding lines ───────────────────────────────────────────────
typedef struct { float y0, y1; LineFn *fn; void *user; } Each;
static bool each(const Each *e, const Box *b, float x, float y) {
    if (b->ink.y + y > e->y1 || b->ink.y + b->ink.h + y < e->y0) return true;
    if (b->kind == BX_LINES) {
        const Lines *L = b->lines;
        for (int i = line_from(L, e->y0 - y); i < L->lines.n; i++) {
            if (y + L->lines.v[i].y - L->lines.v[i].h - 40 > e->y1) break;
            if (!e->fn(e->user, b, &L->lines.v[i], x, y)) return false;
        }
        for (int i = 0; i < L->items.n; i++) {
            const Item *it = &L->items.v[i];
            if ((it->kind == IT_ATOM || it->kind == IT_FLOAT || it->kind == IT_ABS) && it->box->kind != BX_IMAGE &&
                !each(e, it->box, x + it->box->x + it->box->dx, y + it->box->y + it->box->dy)) return false;
        }
        return true;
    }
    if (b->kind == BX_IMAGE) return true;
    if (b->kind == BX_TABLE && b->table->caption && !each(e, b->table->caption, x, y)) return false;
    for (const Box *c = b->first; c; c = c->next) if (!each(e, c, x + c->x + c->dx, y + c->y + c->dy + b->drop)) return false;
    return true;
}
bool lines_each(const Page *d, float y0, float y1, LineFn *fn, void *user) {
    Each e = {y0, y1, fn, user};
    return !d->root || each(&e, d->root, 0, 0);
}
