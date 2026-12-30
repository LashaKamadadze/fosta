// What goes between the program and the box in which letters are read, and the check of what comes back: numbers are finite and
// not absurd, texts are UTF-8 without a NUL, everything counted is counted again, every number of a thing names one that is there.
// Each function does both ways, see wire.h. Reading, a Wire that found something wrong gives zeros from then on.
#include "html/wire.h"
#include "html/links.h"
#include <math.h>

// ── Bytes ───────────────────────────────────────────────────────
static void raw(Wire *w, void *v, size_t n) {
    if (w->out) { buf_add(w->out, v, n); return; }
    if (w->bad || w->n - w->at < n) { w->bad = true; memset(v, 0, n); return; }
    memcpy(v, w->p + w->at, n);
    w->at += n;
}
static void refuse(Wire *w, bool wrong) { if (!w->out && wrong) w->bad = true; }
bool wire_done(Wire *w) { return !w->bad && w->at == w->n; }

static const float FAR = 1e7f;
void w_float(Wire *w, float *v) {
    float f = *v;
    if (w->out) f = f >= -FAR ? MIN(f, FAR) : f < -FAR ? -FAR : 0; // NaN is 0
    raw(w, &f, sizeof f);
    if (w->out) return;
    refuse(w, !(f >= -FAR && f <= FAR));
    *v = w->bad ? 0 : f;
}
void w_int(Wire *w, int *v, int lo, int hi) {
    i32 i = w->out ? CLAMP(*v, lo, hi) : 0;
    raw(w, &i, sizeof i);
    if (w->out) return;
    refuse(w, i < lo || i > hi);
    *v = w->bad ? CLAMP(0, lo, hi) : i;
}
void w_u8(Wire *w, u8 *v, int hi) {
    u8 b = w->out ? (u8)MIN(*v, hi) : 0;
    raw(w, &b, 1);
    if (w->out) return;
    refuse(w, b > hi);
    *v = w->bad ? 0 : b;
}
void w_yes(Wire *w, bool *v) {
    u8 b = w->out && *v;
    w_u8(w, &b, 1);
    if (!w->out) *v = b;
}
void w_color(Wire *w, u32 *v) { raw(w, v, sizeof *v); }
void w_long(Wire *w, u64 *v) { raw(w, v, sizeof *v); }

bool utf8_good(const char *s, size_t n) {
    for (const char *p = s, *end = s + n; p < end;) {
        for (u64 v; end - p >= 8; p += 8) { // plain ASCII without a NUL, eight at a time
            memcpy(&v, p, 8);
            if ((v & 0x8080808080808080u) || ((v - 0x0101010101010101u) & ~v & 0x8080808080808080u)) break;
        }
        if (p == end) break;
        if ((u8)*p < 0x80) { if (!*p++) return false; continue; }
        const char *from = p;
        if (utf8_next(&p, end) == 0xFFFD && p - from != 3) return false; // a real U+FFFD has three bytes
    }
    return true;
}
void w_text(Wire *w, const char **s, int *n, int most) {
    if (w->out) {
        int k = *s ? MIN(*n, most) : 0;
        while (k > 0 && k < *n && ((u8)(*s)[k] & 0xC0) == 0x80) k--;
        Buf mend = {0};
        const char *from = *s;
        if (!utf8_good(from, (size_t)k)) { // what the letter had broken goes over as the sign for it
            for (const char *p = from, *end = from + k; p < end;) { u32 c = utf8_next(&p, end); buf_utf8(&mend, c ? c : 0xFFFD); }
            from = mend.p, k = (int)MIN(mend.n, (size_t)most);
            while (k > 0 && (size_t)k < mend.n && ((u8)from[k] & 0xC0) == 0x80) k--;
        }
        w_int(w, &k, 0, most);
        if (k) raw(w, (void *)from, (size_t)k);
        buf_free(&mend);
        return;
    }
    *s = "", *n = 0;
    int k = 0;
    w_int(w, &k, 0, most);
    refuse(w, (size_t)k > w->n - w->at || !utf8_good((const char *)w->p + w->at, (size_t)k)); // counted before anything is asked for
    if (w->bad || !k) return;
    *s = arena_strndup(w->mem, (const char *)w->p + w->at, (size_t)k);
    *n = k;
    w->at += (size_t)k;
}
void w_bytes(Wire *w, const char **s, int *n, int most) {
    w_int(w, n, 0, most);
    if (w->out) return;
    refuse(w, (size_t)*n > w->n - w->at);
    if (w->bad) *n = 0;
    *s = w->bad ? "" : (const char *)w->p + w->at;
    w->at += (size_t)*n;
}
static void string(Wire *w, const char **s, int most) { int n = *s && w->out ? (int)MIN(strlen(*s), (size_t)INT32_MAX) : 0; w_text(w, s, &n, most); }

// ── Things that come again and again ────────────────────────────
void w_rect(Wire *w, Rect *r) { w_float(w, &r->x); w_float(w, &r->y); w_float(w, &r->w); w_float(w, &r->h); }
void w_style(Wire *w, TextStyle *ts) {
    int weight = ts->weight;
    w_float(w, &ts->size);
    w_float(w, &ts->track);
    w_int(w, &weight, 0, 1000);
    w_u8(w, &ts->family, FAM_COUNT - 1);
    w_yes(w, &ts->italic);
    w_yes(w, &ts->tabular);
    if (w->out) return;
    ts->weight = (u16)weight;
    ts->size = CLAMP(ts->size, 0, 5000);
}
void w_options(Wire *w, DocOptions *o, bool *image) {
    w_yes(w, image);
    w_yes(w, &o->dark); w_yes(w, &o->keep_colors); w_yes(w, &o->clean_links);
    w_color(w, &o->text); w_color(w, &o->link); w_color(w, &o->quote); w_color(w, &o->sheet); w_color(w, &o->select); w_color(w, &o->find);
    w_style(w, &o->body);
    w_float(w, &o->body.grown);
}
static void address(Wire *w, const char **href) { // of a link: nothing that must never be opened
    bool there = w->out && *href;
    w_yes(w, &there);
    if (!there) { if (!w->out) *href = NULL; return; }
    string(w, href, 1 << 20);
    if (!w->out) refuse(w, !link_ok(*href));
}
static void picture_from(Wire *w, const char **src) { // may be an address that leads nowhere; then only its name is shown
    bool there = w->out && *src;
    w_yes(w, &there);
    if (there) string(w, src, 1 << 20); else if (!w->out) *src = NULL;
}
void w_hit(Wire *w, DocHit *h) {
    address(w, &h->href);
    address(w, &h->raw_href);
    picture_from(w, &h->text);
    w_yes(w, &h->deceptive);
    picture_from(w, &h->image_src);
    picture_from(w, &h->alt);
    w_yes(w, &h->quote_toggle);
    w_rect(w, &h->r);
    if (!w->out && w->bad) *h = (DocHit){0};
}

// ── What is painted ─────────────────────────────────────────────
static void dim(Wire *w, Dim *d) {
    bool on = d->kind == D_LEN;
    w_yes(w, &on);
    if (!w->out) *d = (Dim){.kind = on ? D_LEN : D_AUTO};
    if (on) { w_float(w, &d->px); w_float(w, &d->pct); }
}
static void a_box(Wire *w, WBox *b) {
    enum { ROUNDED = 1, OPEN = 2, CLOSE = 4, OWN = 8, PLATE = 16, SHADED = 32, FADES = 64, FRAMED = 128 };
    int bits = (b->rounded ? ROUNDED : 0) | (b->open ? OPEN : 0) | (b->close ? CLOSE : 0) | (b->own ? OWN : 0) | (b->plate ? PLATE : 0) | (b->shaded ? SHADED : 0) | (b->fades ? FADES : 0) | (b->framed ? FRAMED : 0);
    w_rect(w, &b->r);
    w_color(w, &b->bg);
    w_int(w, &bits, 0, 255);
    w_int(w, &b->pic, -1, WIRE_PICS);
    if (!w->out) {
        b->rounded = bits & ROUNDED, b->open = bits & OPEN, b->close = bits & CLOSE, b->own = bits & OWN;
        b->plate = bits & PLATE, b->shaded = bits & SHADED, b->fades = bits & FADES, b->framed = bits & FRAMED;
    }
    if (b->rounded) for (int i = 0; i < 4; i++) dim(w, &b->radius[i]);
    if (b->shaded) { w_float(w, &b->shadow.x); w_float(w, &b->shadow.y); w_float(w, &b->shadow.blur); w_float(w, &b->shadow.spread); w_color(w, &b->shadow.c); }
    if (b->fades) {
        w_float(w, &b->grad.angle);
        w_int(w, &b->grad.n, 0, COUNT(b->grad.stop));
        for (int i = 0; i < b->grad.n; i++) { w_color(w, &b->grad.stop[i].c); w_float(w, &b->grad.stop[i].at); }
        if (!w->out) refuse(w, b->grad.n < 1);
    }
    if (b->pic >= 0) {
        w_u8(w, &b->size, BG_SIZE); w_u8(w, &b->repeat_x, 1); w_u8(w, &b->repeat_y, 1);
        dim(w, &b->w); dim(w, &b->h); dim(w, &b->x); dim(w, &b->y);
    }
    if (b->framed) for (int i = 0; i < 4; i++) { w_float(w, &b->bw[i]); w_u8(w, &b->bs[i], BS_DOUBLE); w_color(w, &b->bc[i]); }
}
static void a_text(Wire *w, WText *t) {
    enum { MIXED = 1, RTL = 2, SPACED = 4, HYPHEN = 8, NOW = 16 };
    int bits = (t->mixed ? MIXED : 0) | (t->rtl ? RTL : 0) | (t->spaced ? SPACED : 0) | (t->hyphen ? HYPHEN : 0) | (t->now ? NOW : 0);
    w_float(w, &t->x); w_float(w, &t->y); w_float(w, &t->w);
    w_style(w, &t->ts);
    w_color(w, &t->c);
    w_int(w, &bits, 0, 31);
    if (!w->out) t->mixed = bits & MIXED, t->rtl = bits & RTL, t->spaced = bits & SPACED, t->hyphen = bits & HYPHEN, t->now = bits & NOW;
    if (t->mixed) { // a place in the paragraph that came before, on whole characters
        w_int(w, &t->at, 0, WIRE_TEXT);
        w_int(w, &t->n, 1, WIRE_TEXT);
        if (!w->out) {
            refuse(w, !w->para || t->at > w->para_n || t->n > w->para_n - t->at);
            refuse(w, !w->bad && (((u8)w->para[t->at] & 0xC0) == 0x80 || ((u8)w->para[t->at + t->n] & 0xC0) == 0x80));
            t->s = w->bad ? "" : w->para + t->at;
            t->para_n = w->para_n;
            if (w->bad) t->n = 0;
        }
    } else w_text(w, &t->s, &t->n, WIRE_TEXT);
    if (t->spaced) w_float(w, &t->space);
    w_u8(w, &t->deco, DECO_UNDER | DECO_OVER | DECO_STRIKE);
    if (t->deco) w_color(w, &t->deco_c);
    if (t->now) { w_float(w, &t->a); w_float(w, &t->b); w_color(w, &t->now_c); }
}
void w_item(Wire *w, WItem *it) {
    w_u8(w, &it->kind, W_KINDS - 1);
    switch (it->kind) {
    case W_BOX: a_box(w, &it->box); break;
    case W_PIC:
        w_rect(w, &it->pic.r); w_float(w, &it->pic.radius); w_float(w, &it->pic.alpha);
        w_int(w, &it->pic.pic, 0, WIRE_PICS); w_yes(w, &it->pic.plate); w_color(w, &it->pic.ground);
        break;
    case W_GAP: w_rect(w, &it->gap.r); w_float(w, &it->gap.radius); w_float(w, &it->gap.size); w_color(w, &it->gap.c); w_text(w, &it->gap.alt, &it->gap.n, 1 << 16); break;
    case W_PARA:
        if (w->out) w->para = it->text.s, w->para_n = it->text.n; // before it may be mended, which changes its places: then nothing mixed is good
        w_text(w, &it->text.s, &it->text.n, WIRE_PARA);
        if (!w->out) w->para = it->text.s, w->para_n = it->text.n;
        break;
    case W_TEXT: a_text(w, &it->text); break;
    case W_LIT:
        w_float(w, &it->lit.x); w_float(w, &it->lit.w); w_yes(w, &it->lit.line); w_float(w, &it->lit.top); w_float(w, &it->lit.bottom);
        w_float(w, &it->lit.up); w_float(w, &it->lit.down); w_color(w, &it->lit.c); w_float(w, &it->lit.radius);
        break;
    case W_RECT: case W_SHEET: w_rect(w, &it->rect.r); w_color(w, &it->rect.c); w_float(w, &it->rect.edge); break;
    case W_MARK: case W_TOGGLE: w_u8(w, &it->mark.kind, 2); w_float(w, &it->mark.x); w_float(w, &it->mark.y); w_float(w, &it->mark.size); w_color(w, &it->mark.c); break;
    case W_CLIP: w_rect(w, &it->clip.r); w_float(w, &it->clip.radius); break;
    case W_ALPHA: w_float(w, &it->clip.alpha); break;
    default: break;
    }
}
static void reach(WItem *it) { // where it can be seen, with room to spare, so that what is out of view costs nothing
    float a = 0, b = 0, e = 0;
    switch (it->kind) {
    case W_BOX: a = it->box.r.y, b = a + it->box.r.h, e = 20 + (it->box.shaded ? fabsf(it->box.shadow.y) + 2 * fabsf(it->box.shadow.blur) + fabsf(it->box.shadow.spread) : 0) + (it->box.plate ? 100 : 0); break;
    case W_PIC: a = it->pic.r.y, b = a + it->pic.r.h, e = 40; break;
    case W_GAP: a = it->gap.r.y, b = a + it->gap.r.h, e = 4; break;
    case W_TEXT: a = b = it->text.y, e = 3 * it->text.ts.size + 4; break;
    case W_LIT: a = it->lit.top, b = it->lit.line ? it->lit.bottom : a, e = 4 + fabsf(it->lit.up) + fabsf(it->lit.down); break;
    case W_RECT: a = it->rect.r.y, b = a + it->rect.r.h, e = 4; break;
    case W_MARK: a = b = it->mark.y, e = 2 * it->mark.size + 4; break;
    default: a = -1e9f, b = 1e9f;
    }
    it->y0 = MIN(a, b) - e, it->y1 = MAX(a, b) + e;
}
bool show_read(Show *s, const void *p, size_t n, int npics) {
    arena_reset(&s->mem);
    s->items.n = 0;
    Wire w = wire_from(p, n, &s->mem);
    u8 open[64]; // which of the two is to be closed next
    int depth = 0;
    while (w.at < w.n && !w.bad) {
        WItem it = {0};
        w_item(&w, &it);
        refuse(&w, s->items.n >= WIRE_ITEMS || (it.kind == W_PIC && it.pic.pic >= npics) || (it.kind == W_BOX && it.box.pic >= npics));
        if (it.kind == W_CLIP || it.kind == W_ALPHA) { refuse(&w, depth == COUNT(open)); if (!w.bad) open[depth++] = it.kind; }
        if (it.kind == W_UNCLIP || it.kind == W_UNALPHA) { refuse(&w, !depth || open[depth - 1] != (it.kind == W_UNCLIP ? W_CLIP : W_ALPHA)); depth--; }
        if (w.bad) break;
        if (it.kind == W_PARA) continue;
        reach(&it);
        vec_push(&s->items, it);
    }
    if (wire_done(&w) && !depth) return true;
    s->items.n = 0;
    return false;
}
void show_free(Show *s) { arena_free(&s->mem); vec_free(&s->items); }

// ── How a letter stands ─────────────────────────────────────────
void w_state(Wire *w, State *s) {
    w_int(w, &s->ready, READY_OPEN, READY_LAID);
    w_yes(w, &s->designed); w_yes(w, &s->has_quote); w_yes(w, &s->folded); w_yes(w, &s->has_sel); w_yes(w, &s->paints); w_yes(w, &s->button);
    w_int(w, &s->blocked, 0, WIRE_PICS); w_int(w, &s->trackers, 0, WIRE_PICS);
    w_int(w, &s->nspies, 0, SPIES);
    for (int i = 0; i < s->nspies; i++) string(w, &s->spy[i], 1 << 14);
    w_float(w, &s->h); w_float(w, &s->w);
    w_rect(w, &s->at);
    if (!w->out) refuse(w, s->h < 0 || s->w < 0);
}
void w_answer(Wire *w, Answer *a) {
    w_yes(w, &a->there); w_yes(w, &a->pending); w_yes(w, &a->blocked); w_yes(w, &a->covers);
    w_int(w, &a->w, 0, 1 << 20); w_int(w, &a->h, 0, 1 << 20); w_int(w, &a->frames, 0, 1 << 20);
    w_int(w, &a->most, 0, 1 << 20);
    w_bytes(w, &a->p, &a->n, WIRE_BEGIN);
}

// ── Where the pointer meets something ───────────────────────────
void w_places(Wire *w, Places *p, int npics) {
    #define COUNTED(v_, most) do { int n_ = (v_)->n; w_int(w, &n_, 0, most); if (!w->out) { refuse(w, (size_t)n_ > w->n - w->at); if (w->bad) n_ = 0; (v_)->n = 0; if (n_) vec_room(v_, n_); (v_)->n = n_; if (n_) memset((v_)->v, 0, (size_t)n_ * sizeof *(v_)->v); } } while (0)
    COUNTED(&p->links, WIRE_LINKS);
    for (int i = 0; i < p->links.n && !w->bad; i++) {
        WLink *k = &p->links.v[i];
        w_int(w, &k->key, 0, INT32_MAX);
        address(w, &k->href); address(w, &k->raw);
        string(w, &k->text, 1 << 16);
        w_yes(w, &k->lies);
        if (!w->out) refuse(w, !k->href || !k->raw);
    }
    COUNTED(&p->pics, WIRE_PICS);
    for (int i = 0; i < p->pics.n && !w->bad; i++) {
        WSeen *s = &p->pics.v[i];
        w_int(w, &s->url, -1, npics - 1);
        if (s->url < 0) picture_from(w, &s->src);
        string(w, &s->alt, 1 << 16);
    }
    COUNTED(&p->areas, WIRE_ITEMS);
    for (int i = 0; i < p->areas.n && !w->bad; i++) {
        Area *a = &p->areas.v[i];
        w_u8(w, &a->kind, AREA_KINDS - 1);
        w_yes(w, &a->top);
        w_rect(w, &a->in); w_rect(w, &a->r);
        w_int(w, &a->link, -1, p->links.n - 1);
        w_int(w, &a->pic, -1, p->pics.n - 1);
        if (!w->out) refuse(w, a->kind == AREA_PIC && a->pic < 0);
    }
    #undef COUNTED
}

// ── HTML that goes on into an answer or to another program ──────
// It was cleaned in the box; whoever took the box over could write anything. Our own writers use few forms, so those alone pass:
// <name attribute="value" ...>, </name>, and in texts and values only the four entities they write. Each element ends where it began:
// one that closed more than it opened would get out of the quotation, and its words would stand there as the person's own
bool image_url_ok(const char *url) {
    return str_istarts(url, "http://") || str_istarts(url, "https://") || str_istarts(url, "cid:") || str_istarts(url, "data:image/") || str_starts(url, "//");
}
static bool word_in(const char *list, const char *s, size_t n) { // " a b c "
    char t[40] = " ";
    if (!n || n > sizeof t - 3) return false;
    memcpy(t + 1, s, n);
    t[n + 1] = ' ', t[n + 2] = 0;
    return !memchr(s, ' ', n) && strstr(list, t);
}
static bool plain_text(const char *s, size_t n, Buf *out) { // nothing but text and those entities; out, if given: what it says
    static const struct { const char *name; char c; } known[] = {{"&lt;", '<'}, {"&gt;", '>'}, {"&amp;", '&'}, {"&quot;", '"'}};
    for (size_t i = 0; i < n; i++) {
        if (s[i] == '<' || s[i] == '>' || s[i] == '"') return false;
        if (s[i] != '&') { if (out) buf_ch(out, s[i]); continue; }
        int k = 0;
        while (k < COUNT(known) && (n - i < strlen(known[k].name) || memcmp(s + i, known[k].name, strlen(known[k].name)))) k++;
        if (k == COUNT(known)) return false;
        if (out) buf_ch(out, known[k].c);
        i += strlen(known[k].name) - 1;
    }
    return true;
}
static bool attribute_ok(const char *name, size_t nn, const char *val, size_t vn, bool pictures) {
    static const char known[] = " align valign bgcolor border bordercolor cellpadding cellspacing colspan rowspan width height color face size dir start type value alt title nowrap "
                                "span text clear hspace vspace href src cite style ";
    Buf v = {0};
    bool ok = word_in(known, name, nn) && plain_text(val, vn, &v);
    buf_add(&v, "", 0);
    if (word_in(" href cite ", name, nn)) ok = ok && link_ok(v.p);
    if (word_in(" src ", name, nn)) {
        ok = ok && (image_quotable(v.p) || (pictures && str_starts(v.p, "fosta:")));
    }
    if (word_in(" style ", name, nn)) ok = ok && css_harmless(v.p, v.n);
    buf_free(&v);
    return ok;
}
bool quoted_html_ok(const char *s, size_t n, bool numbered) {
    static const char elements[] = " a abbr acronym address article aside b bdi bdo big blockquote br caption center cite code col colgroup dd del details dfn dir div dl dt em fieldset figcaption "
                                   "figure font footer h1 h2 h3 h4 h5 h6 header hr i img ins kbd legend li main mark menu nav nobr noscript ol p pre q s samp section small span strike strong sub summary "
                                   "sup table tbody td tfoot th thead time tr tt u ul var ";
    const char *end = s + n;
    struct { const char *s; size_t n; } open[256]; // the engine goes 200 deep
    int depth = 0;
    if (memchr(s, 0, n)) return false; // whoever goes on with it takes that for its end, and has half of it
    for (const char *p = s; p < end;) {
        const char *lt = memchr(p, '<', (size_t)(end - p));
        if (!plain_text(p, (size_t)((lt ? lt : end) - p), NULL)) return false;
        if (!lt) break;
        p = lt + 1;
        bool closing = p < end && *p == '/';
        p += closing;
        const char *name = p;
        while (p < end && ((*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9'))) p++;
        size_t nn = (size_t)(p - name);
        if (!word_in(elements, name, nn)) return false;
        if (closing) {
            if (!depth || open[depth - 1].n != nn || memcmp(open[depth - 1].s, name, nn)) return false;
            depth--;
        } else if (!word_in(" br hr img col ", name, nn)) { // these have no end
            if (depth == COUNT(open)) return false;
            open[depth].s = name, open[depth++].n = nn;
        }
        while (!closing && p < end && *p == ' ') {
            const char *a = ++p;
            while (p < end && *p >= 'a' && *p <= 'z') p++;
            size_t an = (size_t)(p - a);
            if (end - p < 2 || p[0] != '=' || p[1] != '"') return false;
            const char *v = p + 2, *q = memchr(v, '"', (size_t)(end - v));
            if (!q || !attribute_ok(a, an, v, (size_t)(q - v), numbered)) return false;
            p = q + 1;
        }
        if (p >= end || *p++ != '>') return false;
    }
    return !depth;
}
