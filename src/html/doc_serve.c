// Inside of the box: does what the program says with the letters of one conversation, and answers. What comes from the program is
// read with the same care as the other way round; it costs nothing.
#include "html/internal.h"
#include "html/serve.h"
#include "sys/box.h"
#include <malloc.h>
#include <sys/mman.h>

typedef struct { u64 key; int id, w, h; } Address; // w, h: how large the picture will be, where that was found out before it came
typedef struct {
    int id;
    Page *page;
    Serve *serve;
    Vec(Image *) stubs;   // stand for the pictures, which stay in the program: only their size is known here
    Address *known;       // the addresses the program has seen, open addressing
    int nknown, addresses;
} Letter;
struct Serve { ServeEnd end; Vec(Letter *) letters; bool gone; };

// ── Pictures ────────────────────────────────────────────────────
static Address *address_of(Letter *l, const char *url, bool *fresh) { // so that a picture of five megabytes in an address goes over once
    if (l->addresses * 2 >= l->nknown) {
        int n = MAX(64, l->nknown * 2);
        Address *t = xcalloc((size_t)n, sizeof *t);
        for (int i = 0; i < l->nknown; i++) if (l->known[i].key) {
            u32 k = (u32)(l->known[i].key >> 20) & (u32)(n - 1);
            while (t[k].key) k = (k + 1) & (u32)(n - 1);
            t[k] = l->known[i];
        }
        free(l->known);
        l->known = t, l->nknown = n;
    }
    u64 key = hash_str(url) | 1;
    u32 k = (u32)(key >> 20) & (u32)(l->nknown - 1);
    for (; l->known[k].key; k = (k + 1) & (u32)(l->nknown - 1)) if (l->known[k].key == key) return &l->known[k];
    *fresh = true;
    l->known[k] = (Address){key, l->addresses++, 0, 0};
    return &l->known[k];
}
static void stubs_free(Letter *l) {
    for (int i = 0; i < l->stubs.n; i++) free(l->stubs.v[i]);
    l->stubs.n = 0;
}
static const Image *ask_picture(const char *url, bool *pending, bool *blocked, void *user) {
    Letter *l = user;
    Serve *s = l->serve;
    int number = l->page ? l->page->easel.pics.n : 0, n = (int)MIN(strlen(url), (size_t)WIRE_TEXT);
    if (s->gone || !l->page || l->addresses >= WIRE_PICS) return NULL;
    if (!number) stubs_free(l); // built anew: nothing holds them any more
    Buf m = {0};
    Wire w = wire_to(&m);
    u8 back = BACK_ASK;
    bool fresh = false;
    Address *at = address_of(l, url, &fresh);
    int id = at->id;
    w_u8(&w, &back, 255);
    w_int(&w, &l->id, 0, INT32_MAX); w_int(&w, &number, 0, WIRE_PICS); w_int(&w, &id, 0, WIRE_PICS);
    w_yes(&w, &fresh);
    if (fresh) w_text(&w, &url, &n, WIRE_TEXT);
    s->gone = !s->end.write(s->end.end, m.p, m.n);
    m.n = 0;
    s->gone = s->gone || !s->end.read(s->end.end, &m);
    Answer a = {0};
    u8 say = 0;
    Wire r = wire_from(m.p, m.n, NULL);
    w_u8(&r, &say, SAY_COUNT);
    w_answer(&r, &a);
    if (s->gone || !wire_done(&r) || say != SAY_PICTURE) a = (Answer){0};
    if (a.n && image_size_of(a.p, (size_t)a.n, &at->w, &at->h)) image_size_fit(&at->w, &at->h, a.most, a.most, 0);
    buf_free(&m);
    *pending = a.pending, *blocked = a.blocked;
    if (a.pending && !a.there && !a.w) a.w = at->w, a.h = at->h;
    if (!a.there && !(a.pending && a.w > 0 && a.h > 0)) return NULL;
    Image *im = xcalloc(1, sizeof *im);
    *im = (Image){.w = a.w, .h = a.h, .frames = a.frames, .opaque = a.covers}; // no pixels; opaque: whether it covers its ground
    vec_push(&l->stubs, im);
    return im;
}

// ── Orders and questions ────────────────────────────────────────
static void letter_free(Letter *l) {
    page_free(l->page);
    stubs_free(l);
    vec_free(&l->stubs);
    free(l->known);
    free(l);
}
static Letter *letter_of(Serve *s, int id) {
    for (int i = 0; i < s->letters.n; i++) if (s->letters.v[i]->id == id) return s->letters.v[i];
    return NULL;
}
static DocOptions options_of(Wire *w, Letter *l) {
    DocOptions o = {0};
    bool image = false;
    w_options(w, &o, &image);
    if (image) o.image = ask_picture, o.user = l;
    return o;
}
static void state_of(Page *p, int ready, float width, float zoom, State *s) {
    *s = (State){.ready = ready};
    if (ready == READY_STYLE) s->paints = page_paints_page(p);
    if (ready == READY_LAID) s->h = page_layout(p, width, zoom), s->w = page_width(p);
    if (ready >= READY_BUILT) {
        s->blocked = page_blocked_images(p), s->trackers = page_trackers(p);
        s->nspies = page_tracker_urls(p, s->spy, SPIES);
    }
    s->designed = page_designed(p), s->has_quote = page_has_quote(p), s->has_sel = page_has_selection(p);
    s->folded = p->folded;
    s->button = page_quote_button(p, NULL, &s->at);
}
static void words(Wire *a, Buf *b) {
    const char *t = b->p;
    int n = (int)MIN(b->n, (size_t)WIRE_TEXT);
    w_text(a, &t, &n, WIRE_TEXT);
    buf_free(b);
}
static void answer(Page *p, int ask, Wire *w, Wire *a) {
    Buf b = {0};
    DocHit h = {0};
    Rect r = {0};
    const char *t = "";
    float x = 0, y = 0;
    int i = 0;
    bool yes = false;
    switch (ask) {
    case ASK_STATE: {
        static State s; // large, and nothing here calls itself
        w_int(w, &i, READY_OPEN, READY_LAID); w_float(w, &x); w_float(w, &y);
        state_of(p, i, x, y, &s);
        w_state(a, &s);
        break;
    }
    case ASK_SHOW: // from and to; whether the places for the pointer are wanted as well
        w_float(w, &x); w_float(w, &y); w_yes(w, &yes);
        if (yes) page_places(p, x, y, &b);
        yes = page_has_selection(p);
        w_yes(a, &yes);
        i = (int)b.n;
        w_int(a, &i, 0, INT32_MAX);
        if (b.n) buf_add(a->out, b.p, b.n);
        buf_free(&b);
        page_show(p, x, y, a->out);
        break;
    case ASK_LINKS:
        for (int n = 0; page_link_place(p, n, &r); n++) { Spotted s = {r, p->links.v[n].a->number}; w_rect(a, &s.r); w_int(a, &s.key, 0, INT32_MAX); }
        break;
    case ASK_LINK: w_int(w, &i, 0, WIRE_LINKS); page_link(p, i, &h); w_hit(a, &h); break;
    case ASK_HIT: w_float(w, &x); w_float(w, &y); page_hit(p, x, y, &h); w_hit(a, &h); break;
    case ASK_LIES: i = page_deceptive(p, &h); w_int(a, &i, 0, INT32_MAX); w_hit(a, &h); break;
    case ASK_WORDS:
        w_int(w, &i, WORDS_SELECTED, WORDS_ALL);
        if (i == WORDS_SELECTED) page_selection_text(p, &b);
        else if (i == WORDS_HTML) page_selection_html(p, &b);
        else if (i == WORDS_CLIP) page_selection_clip(p, &b);
        else page_plain(p, &b);
        words(a, &b);
        break;
    case ASK_FIND: w_text(w, &t, &i, 1 << 16); i = page_find(p, t); w_int(a, &i, 0, INT32_MAX); break;
    case ASK_GOTO: w_int(w, &i, INT32_MIN, INT32_MAX); yes = page_find_goto(p, i, &r); w_yes(a, &yes); w_rect(a, &r); break;
    default: break;
    }
}
bool serve_message(Serve *s, const void *p, size_t n) {
    Arena mem = {0};
    Wire w = wire_from(p, n, &mem);
    int id = 0;
    w_int(&w, &id, 0, INT32_MAX);
    Letter *l = letter_of(s, id);
    while (w.at < w.n && !w.bad && !s->gone) {
        u8 say = 0;
        float x = 0, y = 0;
        int k = 0;
        w_u8(&w, &say, SAY_COUNT - 1);
        bool opens = say == SAY_HTML || say == SAY_TEXT;
        if (say == SAY_PICTURE || opens == (l != NULL)) w.bad = true;
        if (w.bad) break;
        switch (say) {
        case SAY_HTML: case SAY_TEXT: {
            l = xcalloc(1, sizeof *l);
            l->id = id, l->serve = s;
            DocOptions o = options_of(&w, l);
            bool flowed = false;
            const char *t;
            w_yes(&w, &flowed);
            w_bytes(&w, &t, &k, WIRE_TEXT);
            l->page = say == SAY_HTML ? page_html(t, (size_t)k, &o) : page_text(t, (size_t)k, flowed, &o);
            vec_push(&s->letters, l);
            break;
        }
        case SAY_OPTIONS: { DocOptions o = options_of(&w, l); page_set_options(l->page, &o); break; }
        case SAY_PICTURES: page_images_changed(l->page); break;
        case SAY_TOGGLE: page_toggle_quote(l->page); break;
        case SAY_SELECT: w_float(&w, &x); w_float(&w, &y); w_int(&w, &k, 0, 1000); page_select_start(l->page, x, y, k); break;
        case SAY_SELECT_TO: w_float(&w, &x); w_float(&w, &y); page_select_to(l->page, x, y); break;
        case SAY_SELECT_ALL: page_select_all(l->page); break;
        case SAY_SELECT_NONE: page_select_clear(l->page); break;
        case SAY_CLOSE:
            for (int i = 0; i < s->letters.n; i++) if (s->letters.v[i] == l) { vec_del(&s->letters, i); break; }
            letter_free(l);
            l = NULL;
            break;
        default: {
            Buf out = {0};
            Wire a = wire_to(&out);
            u8 back = BACK_ANSWER;
            w_int(&w, &k, 0, INT32_MAX); // the number of the question
            w_u8(&a, &back, 255);
            w_int(&a, &k, 0, INT32_MAX);
            answer(l->page, say, &w, &a);
            s->gone = s->gone || !s->end.write(s->end.end, out.p, out.n);
            buf_free(&out);
        }
        }
    }
    arena_free(&mem);
    s->gone |= w.bad;
    return !s->gone;
}
Serve *serve_new(const ServeEnd *end) {
    Serve *s = xcalloc(1, sizeof *s);
    s->end = *end;
    return s;
}
void serve_free(Serve *s) {
    if (!s) return;
    for (int i = 0; i < s->letters.n; i++) letter_free(s->letters.v[i]);
    vec_free(&s->letters);
    free(s);
}

// Some HTML on its own, each in a new box. The first byte says that there is an answer, which may be empty
void box_do_html_clean(const u8 *p, size_t n, Buf *out) {
    bool was = text_rough(true); // no fonts are open here
    buf_ch(out, 1);
    page_sanitize((const char *)p, n, out);
    text_rough(was);
}
void box_do_html_text(const u8 *p, size_t n, Buf *out) { buf_ch(out, 1); page_to_text((const char *)p, n, out); }

static bool end_read(void *end, Buf *out) { return box_read(end, out); }
static bool end_write(void *end, const void *p, size_t n) { return box_write(end, p, n); }
// A box waits before it is needed. It uses the time to read a letter of our own, so that fonts, styles and the code itself are
// at hand and the first letter does not pay for them
static void warm_up(void) {
    static const char letter[] = "<style>.a{color:#444;padding:4px}@media(max-width:400px){.a{padding:0}}</style><div class=a><h1>Dear Nino,</h1><h2>გამარჯობა, Привет</h2><p>The kiln is <b>warm</b>, "
        "<i>the first</i> letters <b><i>are</i></b> drying: <a href='https://fosta.example/?a=1'>look</a>, 0123456789 &amp; more; (see you) \"soon\"!</p><ul><li>a<li>b</ul><table border=1 width=100%><tr><th>One<td "
        "style='font-size:13px;font-family:Arial;border:1px solid #ddd;background:#eee'>two</table><code>mono</code><p style='font-family:Georgia;font-size:14px'>serif</p><blockquote type=cite>quoted</blockquote></div>";
    static const float sizes[] = {13, 14, 15, 16};
    for (int i = 0; i < 2 * COUNT(sizes); i++) {
        DocOptions o = {.dark = i & 1, .text = 0xFF17202C, .link = 0xFF1C5C9E, .quote = 0xFF6F7680, .sheet = i & 1 ? 0xFF263445 : 0xFFFFFFFF, .body = {.size = sizes[i / 2], .weight = 400}, .clean_links = true};
        Page *p = page_html(letter, sizeof letter - 1, &o);
        Buf b = {0};
        page_paints_page(p);
        page_layout(p, 700, 1);
        page_show(p, 0, 1000, &b);
        page_places(p, 0, 1000, &b);
        buf_free(&b);
        page_free(p);
    }
}
// A letter becomes about twenty times as much memory, and a new process gets each page of it one by one: large ones are asked for
// at once, in large pages where the kernel has them
static void make_room(size_t letter) {
    if (letter < 256 << 10) return;
    size_t n = MIN(letter * 20, (size_t)256 << 20), huge = 2 << 20;
    char *p = malloc(n);
    if (!p) return;
    char *from = p + (huge - (uintptr_t)p % huge) % huge;
    if (from + huge < p + n) madvise(from, (size_t)(p + n - from) / huge * huge, MADV_HUGEPAGE);
    free(p);
}
void letter_box(BoxEnd *e) {
    mallopt(M_MMAP_THRESHOLD, 1 << 30); // all in one heap, which keeps what it has
    mallopt(M_TRIM_THRESHOLD, 1 << 30);
    warm_up();
    Serve *s = serve_new(&(ServeEnd){end_read, end_write, e});
    Buf m = {0};
    while (box_read(e, &m) && (make_room(m.n), serve_message(s, m.p, m.n))) {
        text_gc();
        if (m.cap > 4 << 20) buf_free(&m); else m.n = 0;
    }
    buf_free(&m);
    serve_free(s);
}
