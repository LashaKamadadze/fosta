// For libFuzzer, everything a letter or a program on the bus can bring:
// bash tests/letter/fuzz.sh html|text|wire|talk|answers|mime|header|cal|card|crl|outlook|image|svg|pdf|json|bus|link|words|parts|split [seconds]
#include "base/base.h"
int LLVMFuzzerTestOneInput(const u8 *p, size_t n);
// Before the first input of each run: what has been wrong once. keep.sh keeps only examples that reach a new place, and drops those that alone hold a rule
#define INPUT(...) do { Buf b_ = {0}; __VA_ARGS__; LLVMFuzzerTestOneInput((const u8 *)(b_.p ? b_.p : ""), b_.n); buf_free(&b_); } while (0)
#define FIRST(...) do { static const char *const v_[] = {__VA_ARGS__}; for (int i_ = 0; i_ < COUNT(v_); i_++) LLVMFuzzerTestOneInput((const u8 *)v_[i_], strlen(v_[i_])); } while (0)
static void times(Buf *b, int n, const char *s) { while (n-- > 0) buf_str(b, s); }
static bool begins(void) { static bool on; bool was = on; on = true; return !was; }
#if defined FUZZ_HTML || defined FUZZ_TEXT
#include "font/font.h"
#include "html/html.h"
#include "../box_here.h" // both sides here: a crash is seen, and so is whatever the program refuses of what the engine wrote
static const Image *none(const char *url, bool *pending, bool *blocked, void *user) { (void)url; (void)pending; (void)user; *blocked = true; return NULL; }
int LLVMFuzzerTestOneInput(const u8 *p, size_t n) {
    static DrawList *dl;
    if (begins()) {
        font_init(); dl = dl_new(); doc_box_test(&box_here);
        FIRST("<!--x--!", "<!--x--", "<!--x-", "<!", "<", "</", "</p", "<p", "<p a", "<p a=", "<p a=\"", "<p a='x", "&", "&#", "&#x", "&#x1", "<style>x</style", "<title>x</titl", "<svg/>x", "<textarea>a", "a\xFF\xFE" "b<p title=\"\xC3\">\xE2\x82</p>\xF0\x9F", "\xC3",
              "<img src=\"file:///etc/passwd\"><img src=\"/x\"><img src=\"javascript:x\"><img src=\"data:text/html,x\"><img src=\"data:image/svg+xml,x\"><img src=\" https://a.example/x\">",
              "<a href=\"javascript:x\">a</a><a href=\" java\nscript:x\">b</a><a href=\"data:text/html,x\">c</a><a href=\"file:///x\">d</a>", "<p title='a\"b'>x</p><img alt='\"><script>x</script>' src=cid:1>",
              "<p style=\"background:url(https://a.example/x)\">x</p><p style=\"width:expression(1)\">x</p>", "<style>p{background:url(https://a.example/x);color:red}</style><p>x", "<button>b</button><input value=v><select><option>o</select><textarea>t</textarea><embed>",
              "<table><tr><td rowspan=70000 colspan=70000>x", "<div style=\"width:1e9px;height:1e9px;margin:-1e9px\">x", "<ol start=2147483647><li>a<li>b", "https://a.example/\xFF\xE2 a@b.example", "\n> > a\n> b\nc\n-- \nd");
        for (int i = 60; i < 70; i++) INPUT(buf_str(&b_, "<p"), times(&b_, 1, ""), ({ for (int k = 0; k < i; k++) buf_fmt(&b_, " a%d=1", k); }), buf_str(&b_, ">x"));
        for (int i = 99; i < 103; i++) INPUT(buf_str(&b_, "<p "), times(&b_, i, "a"), buf_str(&b_, "=1>x"));
        for (int i = 20; i < 24; i++) INPUT(buf_str(&b_, "x "), times(&b_, i, "\xE6\x97\xA5"), buf_str(&b_, "@example.com \xD7\x90 y")); // in two directions: only there the program looks at each place
        static const char *const deep[] = {"<b>", "<div>", "<blockquote>", "<table><tr><td>", "<ul><li>"};
        for (int i = 0; i < COUNT(deep); i++) INPUT(times(&b_, 3000, deep[i]), buf_str(&b_, "x"));
    }
    DocOptions o = {.image = none, .dark = n & 1, .text = 0xFFEDF1F5, .link = 0xFF7FB2EE, .quote = 0xFF999999, .sheet = 0xFF263445, .body = {.family = FAM_UI, .size = 15, .weight = 400}, .clean_links = true};
    char *s = xstrndup((const char *)p, n);
#ifdef FUZZ_HTML
    Doc *d = doc_html(s, n, &o);
    Buf b = {0}, c = {0};
    if (!html_sanitize(s, n, &b)) abort();
    for (const char *t = b.p; t && (t = strchr(t, '<')); t++) { // text has no bare "<", and an attribute no bare quote
        if (str_istarts(t, "<script") || str_istarts(t, "<iframe") || str_istarts(t, "<object") || str_istarts(t, "<form")) abort();
        const char *e = strchr(t, '>'), *st = strstr(t, " style=\""), *q = st && st < e ? strchr(st + 8, '"') : NULL, *u = q ? strcasestr(st, "url(") : NULL;
        if (u && u < q) abort();
    }
    if (!html_to_text(s, n, &c)) abort();
    buf_free(&b);
    buf_free(&c);
#else
    { // no words are lost: what stands last arrives, whatever is before it
        Buf t = {0}, seen = {0};
        buf_add(&t, p, n), buf_str(&t, "\n\nQZX last\n");
        Doc *e = doc_text(t.p, t.n, false, &o);
        doc_layout(e, 600, 1);
        bool folded = false;
        if (doc_quote_button(e, &folded, NULL) && folded) doc_toggle_quote(e), doc_layout(e, 600, 1);
        doc_plain(e, &seen);
        if (doc_lost(e) || !seen.p || !strstr(seen.p, "QZX last")) abort();
        doc_free(e), buf_free(&t), buf_free(&seen);
    }
    Doc *d = doc_text(s, n, n & 2, &o);
#endif
    float h = doc_layout(d, 600, 1);
    dl_begin(dl, 600, 800, 1);
    doc_draw(d, dl, 0, 0, (Rect){0, 0, 600, 800});
    DocHit hit;
    for (int i = 0; i < 12; i++) doc_hit(d, (float)(i * 47 % 600), h * (float)i / 12, &hit);
    doc_toggle_quote(d);
    doc_layout(d, 90, 1.5f);
    doc_select_start(d, 3, 3, 1);
    doc_select_to(d, 80, h);
    Buf sel = {0};
    doc_selection_html(d, &sel);
    doc_selection_text(d, &sel);
    doc_find(d, "a");
    buf_free(&sel);
    if (doc_lost(d)) abort();
    doc_free(d);
    free(s);
    text_gc();
    return 0;
}
#elif defined FUZZ_WIRE
// What comes back from the box of a letter. First byte: which kind of answer; from 'a' on: the true answer about the letter
// that follows, damaged as the next twelve bytes say
#include "font/font.h"
#include "html/internal.h"
#include "html/page.h"
#include "html/wire.h"
#include "html/links.h"
static Image *pics[2];
static const Image *some(const char *url, bool *pending, bool *blocked, void *user) { (void)blocked, (void)user; *pending = strlen(url) % 3 == 0; return *pending ? NULL : pics[strlen(url) % 2]; }
static void read_whole(const char *s) { if (s && (strlen(s) > WIRE_TEXT || !utf8_good(s, strlen(s)))) abort(); }
// What the program promises itself of all that has passed the check, asked once more in other words
static void sane(int n, const float *v) { for (int i = 0; i < n; i++) if (!(v[i] >= -1e7f && v[i] <= 1e7f)) abort(); }
#define SANE(...) sane((int)(sizeof (float[]){__VA_ARGS__} / sizeof(float)), (float[]){__VA_ARGS__})
static void words_whole(const char *s, int n) { // whole characters, and nothing else, inside of their text
    if (n < 0 || !utf8_good(s, (size_t)n)) abort();
}
static void look(const Show *s, int npics) {
    u8 open[80];
    int depth = 0;
    for (int i = 0; i < s->items.n; i++) {
        const WItem *it = &s->items.v[i];
        const Rect *q = it->kind == W_BOX ? &it->box.r : it->kind == W_PIC ? &it->pic.r : it->kind == W_GAP ? &it->gap.r : it->kind == W_RECT || it->kind == W_SHEET ? &it->rect.r : it->kind == W_CLIP ? &it->clip.r : NULL;
        if (q) SANE(q->x, q->y, q->w, q->h);
        switch (it->kind) {
        case W_BOX:
            if (it->box.pic < -1 || it->box.pic >= npics || it->box.grad.n < 0 || it->box.grad.n > COUNT(it->box.grad.stop)) abort();
            SANE(it->box.shadow.x, it->box.shadow.y, it->box.shadow.blur, it->box.shadow.spread, it->box.grad.angle, it->box.bw[0], it->box.bw[1], it->box.bw[2], it->box.bw[3], it->box.w.px, it->box.h.pct);
            break;
        case W_PIC: if (it->pic.pic < 0 || it->pic.pic >= npics) abort(); SANE(it->pic.radius, it->pic.alpha); break;
        case W_GAP: SANE(it->gap.radius, it->gap.size); words_whole(it->gap.alt, it->gap.n); break;
        case W_TEXT:
            SANE(it->text.x, it->text.y, it->text.w, it->text.ts.size, it->text.ts.track, it->text.space, it->text.a, it->text.b);
            words_whole(it->text.s, it->text.n);
            if (it->text.ts.family >= FAM_COUNT || (it->text.mixed && (it->text.at < 0 || it->text.at > it->text.para_n || it->text.n > it->text.para_n - it->text.at))) abort();
            break;
        case W_LIT: SANE(it->lit.x, it->lit.w, it->lit.top, it->lit.bottom, it->lit.up, it->lit.down, it->lit.radius); break;
        case W_MARK: case W_TOGGLE: SANE(it->mark.x, it->mark.y, it->mark.size); break;
        case W_CLIP: case W_ALPHA: if (depth == 64) abort(); open[depth++] = it->kind; break;
        case W_UNCLIP: case W_UNALPHA: if (!depth || open[--depth] != (it->kind == W_UNCLIP ? W_CLIP : W_ALPHA)) abort(); break;
        default: if (it->kind >= W_KINDS) abort();
        }
    }
    if (depth) abort();
}
// HTML that may go on: read by the engine's own parser, not by the check. Known elements, addresses that may be opened, styles that fetch nothing, and nothing open
static void harmless(const char *s, size_t n, bool numbered) {
    Buf b = {0};
    Arena mem = {0};
    Tree t;
    buf_add(&b, s, n), buf_str(&b, "");
    size_t to = 0; // our own count of what is open: by name, so that any order that is wrong shows
    char open[300][16];
    for (const char *q = b.p; (q = strchr(q, '<')); ) {
        char name[16] = "";
        bool closing = *++q == '/';
        q += closing;
        for (size_t k = 0; ((*q >= 'a' && *q <= 'z') || (*q >= '0' && *q <= '9')); q++) { if (k == 15) abort(); name[k++] = *q, name[k] = 0; }
        if (!strcmp(name, "br") || !strcmp(name, "hr") || !strcmp(name, "img") || !strcmp(name, "col")) continue;
        if (!closing) { if (to == COUNT(open)) abort(); memcpy(open[to++], name, sizeof name); }
        else if (!to || strcmp(open[--to], name)) abort();
    }
    if (to) abort();
    parse_html(&t, &mem, b.p, b.n);
    if (t.sheets.n) abort();
    for (const Node *x = t.body; x; x = node_next(x, t.body)) for (int i = 0; x->tag != T_TEXT && i < x->nattr; i++) {
        const char *a = x->attr[i].name, *v = x->attr[i].val;
        if (!v) continue;
        if (str_istarts(a, "on") || !strcmp(a, "srcset") || !strcmp(a, "background") || !strcmp(a, "action") || !strcmp(a, "class") || !strcmp(a, "id")) abort();
        if ((!strcmp(a, "href") || !strcmp(a, "cite")) && !link_ok(v)) abort();
        if (!strcmp(a, "src") && !image_quotable(v) && !(numbered && str_starts(v, "fosta:"))) abort();
        if (!strcmp(a, "style") && (strcasestr(v, "url") || strcasestr(v, "expression") || strchr(v, '\\') || strchr(v, '@'))) abort();
    }
    vec_free(&t.sheets), arena_free(&mem), buf_free(&b);
}
static void put_links(Buf *b, const char *href, int link, int kind) { // one link, one picture, one area, as w_places writes them
    Wire w = wire_to(b);
    Places t = {0};
    buf_ch(b, 1); // the kind of answer
    vec_push(&t.links, ((WLink){1, href, href, "words", false}));
    vec_push(&t.pics, ((WSeen){.url = 0, .alt = "a"}));
    vec_push(&t.areas, ((Area){.in = {1, 1, 9, 9}, .r = {1, 1, 9, 9}, .link = 0, .pic = 0, .kind = (u8)kind}));
    w_places(&w, &t, 3);
    memcpy(b->p + b->n - 8, &link, 4);
    vec_free(&t.areas), vec_free(&t.links), vec_free(&t.pics);
}
static void put_item(Buf *b, WItem it) { Wire w = wire_to(b); w_item(&w, &it); }
static void once_wrong(void) {
    static const char *const html[] = {"<b><i>x</b></i>", "</b>", "<b>", "<a href=\"javascript:x\">x</a>", "<p style=\"background:url(x)\">x</p>", "<img src=\"file:///x\">", "<img src=\"data:image/svg+xml,x\">", "<img src=\"/x\">", "<p title=\"a\">&amp;</p>",
        "<blockquote cite=\"javascript:x\">x</blockquote>", "<p style=\"width:expression(1)\">x</p>", "<img src=\"fosta:1\">", "<p onclick=\"x\">x</p>", "<style>x</style>"};
    for (int i = 0; i < COUNT(html); i++) for (int k = 6; k < 8; k++) INPUT(buf_ch(&b_, (char)k), buf_str(&b_, html[i]));
    for (int i = 254; i < 259; i++) INPUT(buf_ch(&b_, 6), times(&b_, i, "<b>"), times(&b_, i, "</b>"));
    static const char *const href[] = {"https://a.example/", "javascript:x", "file:///x", "data:text/html,x"};
    for (int i = 0; i < COUNT(href); i++) INPUT(put_links(&b_, href[i], 0, AREA_WORDS));
    for (int i = -2; i < 3; i++) INPUT(put_links(&b_, href[0], i, AREA_WORDS));
    static const u32 odd[] = {0x7FC00000, 0x7F800000, 0xFF800000, 0x4B7FFFFF, 0x7F7FFFFF, 0x4B189680, 0x4B189681};
    for (int k = 0; k < COUNT(odd); k++) for (int at = 0; at < 4; at++) INPUT(buf_ch(&b_, 0), put_item(&b_, (WItem){.kind = W_RECT}), memcpy(b_.p + 2 + at * 4, &odd[k], 4));
    for (int k = 0; k < 5; k++) INPUT(buf_ch(&b_, 0), put_item(&b_, (WItem){.kind = W_PIC, .pic = {.r = {0, 0, 9, 9}, .alpha = 1, .pic = k}}));
    for (int k = 0; k < 16; k++) INPUT(buf_ch(&b_, 0), ({ for (int i = 0; i < 4; i++) put_item(&b_, (WItem){.kind = (u8[]){W_CLIP, W_ALPHA, W_UNCLIP, W_UNALPHA}[(k >> (i / 2 * 2) & 3) ^ (i & 1 ? 1 : 0)]}); }));
    INPUT(buf_ch(&b_, 0), put_item(&b_, (WItem){.kind = W_CLIP}), put_item(&b_, (WItem){.kind = W_ALPHA}), put_item(&b_, (WItem){.kind = W_UNCLIP}), put_item(&b_, (WItem){.kind = W_UNALPHA}));
    for (int at = 0; at < 8; at++) for (int n = 1; n < 9; n++) INPUT(buf_ch(&b_, 0), put_item(&b_, (WItem){.kind = W_PARA, .text = {.s = "ab\xE1\x83\x90z", .n = 6}}), put_item(&b_, (WItem){.kind = W_TEXT, .text = {.mixed = true, .at = at, .n = n, .ts = {.size = 15, .weight = 400}}}));
    static const char *const texts[] = {"abc", "\xC3\xA9", "a\xFF" "c", "\xED\xA0\x80", "a\xE1\x83"};
    for (int i = 0; i < COUNT(texts); i++) INPUT(buf_ch(&b_, 0), put_item(&b_, (WItem){.kind = W_TEXT, .text = {.s = "\xC3\xA9 long enough words", .n = 21, .ts = {.size = 15, .weight = 400}}}), ({ char *at = memmem(b_.p, b_.n, "long", 4); memcpy(at, texts[i], strlen(texts[i])); }));
    for (int k = 0; k < 6; k++) INPUT(buf_ch(&b_, 0), put_item(&b_, (WItem){.kind = W_TEXT, .text = {.s = "words", .n = 5, .ts = {.size = 15}}}), ({ char *at = memmem(b_.p, b_.n, "words", 5); int n = (int[]){-1, 6, 5000, INT32_MAX, WIRE_TEXT, 1 << 20}[k]; memcpy(at - 4, &n, 4); }));
    // The same where the words are the last thing: behind others there is always a zero, which is no text
    for (int k = 0; k < 6; k++) INPUT(buf_ch(&b_, 0), put_item(&b_, (WItem){.kind = W_GAP, .gap = {.size = 15, .alt = "words", .n = 5}}), ({ char *at = memmem(b_.p, b_.n, "words", 5); int n = (int[]){-1, 6, 5000, INT32_MAX, WIRE_TEXT, 1 << 20}[k]; memcpy(at - 4, &n, 4); }));
    for (int k = 0; k < 3; k++) for (int at = 0; at < 3; at++) INPUT(buf_ch(&b_, 1), buf_add(&b_, (int[3]){0}, (size_t)at * 4), buf_add(&b_, (int[]){5000, 100000, INT32_MAX}[k] > 0 ? &(int){(int[]){5000, 100000, INT32_MAX}[k]} : NULL, 4));
}
int LLVMFuzzerTestOneInput(const u8 *p, size_t n) {
    static DrawList *dl;
    if (!dl) { font_init(); dl = dl_new(); pics[0] = image_new(9, 7); pics[1] = image_new(300, 2); memset(pics[0]->px, 0x7f, 9 * 7 * 4); }
    if (begins()) once_wrong();
    if (n < 1) return 0;
    DocOptions o = {.image = some, .dark = n & 1, .text = 0xFFEDF1F5, .sheet = 0xFF263445, .select = 0x447FB2EE, .find = 0x44FFFF00, .body = {.size = 15, .weight = 400}};
    int kind = *p % 8;
    Buf b = {0};
    if (*p >= 'a' && *p <= 'h' && n > 13) {
        const u8 *hurt = p + 1;
        Page *d = page_html((const char *)p + 13, n - 13, &o);
        page_layout(d, 500, 1);
        page_select_start(d, 3, 3, 1), page_select_to(d, 300, 90);
        if (*p & 1) page_show(d, 0, 900, &b), kind = 0;
        else page_places(d, 0, 900, &b), kind = 1;
        page_free(d);
        for (int i = 0; i < 3 && b.n; i++) { size_t at = (size_t)(hurt[i * 4] | hurt[i * 4 + 1] << 8 | hurt[i * 4 + 2] << 16) % b.n; if (i || hurt[3]) b.p[at] = (char)(b.p[at] ^ hurt[i * 4 + 3]); }
    } else buf_add(&b, p + 1, n - 1);
    Arena mem = {0};
    Wire w = wire_from(b.p ? b.p : "", b.n, &mem);
    switch (kind) {
    case 0: {
        Show s = {0};
        Easel e = {0};
        vec_push(&e.pics, pics[0]), vec_push(&e.pics, NULL), vec_push(&e.pics, pics[1]);
        if (show_read(&s, b.p ? b.p : "", b.n, e.pics.n)) {
            look(&s, e.pics.n);
            static u32 px[200 * 160];
            static Target *t;
            if (!t) t = target_new();
            IRect dmg[8];
            dl_begin(dl, 200, 160, 1);
            show_draw(&s, &e, &o, 1, dl, 3.5f, -7, rect(0, 0, 200, 160));
            dl_render(dl, t, px, 200, 160, 200, dmg, COUNT(dmg));
            show_draw(&s, &e, &o, 2.5f, dl, 0, -400, rect(20, 20, 100, 100));
        } else if (s.items.n) abort();
        show_free(&s);
        easel_free(&e);
        break;
    }
    case 1: {
        Places t = {0};
        w_places(&w, &t, 3);
        if (t.links.n > (int)b.n || t.pics.n > (int)b.n || t.areas.n > (int)b.n) abort(); // room only for what may be there
        if (wire_done(&w)) {
            for (int i = 0; i < t.links.n; i++) { if (!link_ok(t.links.v[i].href) || !link_ok(t.links.v[i].raw)) abort(); read_whole(t.links.v[i].text); }
            for (int i = 0; i < t.pics.n; i++) { if (t.pics.v[i].url >= 3) abort(); read_whole(t.pics.v[i].src), read_whole(t.pics.v[i].alt); }
            for (int i = 0; i < t.areas.n; i++) { Area *a = &t.areas.v[i]; if (a->link >= t.links.n || a->pic >= t.pics.n || (a->kind == AREA_PIC && a->pic < 0)) abort(); }
        }
        vec_free(&t.areas), vec_free(&t.links), vec_free(&t.pics);
        break;
    }
    case 2: {
        static State s;
        s = (State){0};
        w_state(&w, &s);
        if (wire_done(&w)) { for (int i = 0; i < s.nspies; i++) read_whole(s.spy[i]); if (!(s.h >= 0 && s.h <= 1e7f)) abort(); }
        break;
    }
    case 3: { DocHit h = {0}; w_hit(&w, &h); if (h.href && !link_ok(h.href)) abort(); read_whole(h.text), read_whole(h.alt), read_whole(h.image_src); break; }
    case 4: { Answer a = {0}; w_answer(&w, &a); break; }
    case 5: { bool image; DocOptions x = {0}; w_options(&w, &x, &image); break; }
    default: // HTML for an answer: what passes comes out of the cleaning engine as harmless as before
        if (quoted_html_ok(b.p ? b.p : "", b.n, kind == 7)) {
            for (const char *t = b.p; t && (t = strchr(t, '<')); t++) {
                static const char *const never[] = {"script", "iframe", "object", "form", "style", "link", "meta", "base", "svg", "embed", "input"};
                for (int i = 0; i < COUNT(never); i++) if (str_istarts(t + 1, never[i]) && strchr(" >/", t[1 + strlen(never[i])])) abort();
            }
            harmless(b.p ? b.p : "", b.n, kind == 7);
        }
    }
    arena_free(&mem);
    buf_free(&b);
    text_gc();
    return 0;
}
#elif defined FUZZ_TALK || defined FUZZ_ANSWERS
// What a box says that somebody has taken over. Both sides are in this process; between them the true answer is damaged:
// where (3 bytes), how (1), with what (4). So the lies begin where the honest checks have already said yes
static void hurt(Buf *b, const u8 *how) {
    static const u32 odd[] = {0, 1, 2, 3, 7, 8, 0x7F, 0xFF, 0xFFFF, 0x10000, 0x7FFFFFFF, 0x80000000, 0xFFFFFFFF, 0x7FC00000, 0x7F800000, 0xFF800000};
    if (!b->n) return;
    size_t at = (size_t)(how[0] | how[1] << 8 | how[2] << 16) % b->n, left = b->n - at;
    u32 v;
    u64 w;
    if (how[3] % 12 > 9) { // aimed at a number: one that stands there as small ones do in four bytes (counts, places in a list), or a digit, as in part:2
        bool digit = how[3] % 12 == 10;
        size_t k = (size_t)(how[0] | how[1] << 8 | how[2] << 16);
        for (int round = 0; round < 2; round++) {
            size_t seen = 0;
            for (size_t i = 0; i < b->n; i++) {
                if (digit ? !(b->p[i] >= '0' && b->p[i] <= '9') || (how[5] & 1 && (!i || b->p[i - 1] != ':')) : (i + 4 > b->n || (memcpy(&v, b->p + i, 4), v + 1 > 64))) continue;
                if (seen++ != k) continue;
                if (digit) { b->p[i] = (char)('0' + how[4] % 10); return; }
                v = how[5] & 1 ? odd[how[4] % COUNT(odd)] : v + (u32)((i8)how[4] % 9);
                memcpy(b->p + i, &v, 4);
                return;
            }
            if (!seen) return;
            k %= seen;
        }
        return;
    }
    memcpy(&v, how + 4, 4);
    switch (how[3] % 12) {
    case 0: return;
    case 1: b->p[at] = (char)(b->p[at] ^ how[4]); break;
    case 2: memcpy(b->p + at, &v, MIN(sizeof v, left)); break;
    case 3: memcpy(b->p + at, &odd[v % COUNT(odd)], MIN(sizeof v, left)); break;
    case 4: w = v & 1 ? ~0ull : v & 2 ? 1ull << (v >> 8) % 64 : v >> 8; memcpy(b->p + at, &w, MIN(sizeof w, left)); break;
    case 5: b->n = at; break;
    case 6: { size_t from = v % b->n, n = MIN(MIN(left, b->n - from), (size_t)how[3] * 8); memmove(b->p + at, b->p + from, n); break; }
    case 7: { size_t n = MIN(left, (size_t)v % 64); memmove(b->p + at, b->p + at + n, left - n); b->n -= n; break; }
    case 8: { u32 n = v % 64; for (u32 i = 0; i < n; i++) buf_ch(b, 0); memmove(b->p + at + n, b->p + at, left); break; }
    case 9: memcpy(&v, b->p + at, MIN(sizeof v, left)); v += (u32)(i8)how[4]; memcpy(b->p + at, &v, MIN(sizeof v, left)); break; // a number that is a little off
    }
}
#ifdef FUZZ_TALK // a whole conversation about two letters: any call after any other, whatever the box says, and whenever
#include "font/font.h"
#include "html/links.h"
#include "html/wire.h"
#include "../box_here.h"
static const u8 *script; // the step under way
static Buf plain_, before_, spare_;
static bool names_ok, honest;
static void (*heard)(void *);
static void *heard_user;
static void lie(Buf *m, const u8 *how) { // one address of the message becomes another one, well formed and with the right length: what random damage never writes
    static const char *const put[] = {" ", "\x01", "?words=of+the+letter", "/", "\t", "#"};
    for (int round = 0, k = how[0] % 8, seen = 0; round < 2; round++, k %= MAX(seen, 1), seen = 0) {
        for (size_t i = 0; i + 8 < m->n; i++) {
            i32 n;
            memcpy(&n, m->p + i, 4);
            if (n < 5 || n > 4000 || (size_t)n > m->n - i - 4 || strncasecmp(m->p + i + 4, "http", 4) || seen++ != k) continue;
            Buf b = {0};
            const char *url = m->p + i + 4, *word = put[how[2] % COUNT(put)];
            int at = how[1] % (n + 1), grown = n;
            buf_add(&b, m->p, i + 4);
            if (how[3] & 1) { buf_add(&b, url, (size_t)at), buf_str(&b, word), buf_add(&b, url + at, (size_t)(n - at)); grown += (int)strlen(word); }
            else if (how[3] & 2 && url[4] == 's') buf_add(&b, url, 4), buf_add(&b, url + 5, (size_t)n - 5), grown--;
            else if (how[3] & 4 && memmem(url, (size_t)n, "//", 2)) { const char *rest = memmem(url, (size_t)n, "//", 2); buf_str(&b, "file:"), buf_add(&b, rest, (size_t)(url + n - rest)); grown = 5 + (int)(url + n - rest); }
            else buf_str(&b, "https://evil.example/?dear=Nino"), grown = 31;
            memcpy(b.p + i, &grown, 4);
            buf_add(&b, url + n, m->n - i - 4 - (size_t)n);
            m->n = 0;
            buf_add(m, b.p, b.n);
            buf_free(&b);
            return;
        }
    }
}
static void forge(Buf *m) { // every message that goes back
    if (honest) return;
    if (script[1] & 32) lie(m, script + 12);
    if (script[1] & 1) hurt(m, script + 4);
    if (script[1] & 2) { spare_.n = 0; buf_add(&spare_, m->p, m->n); m->n = 0; buf_add(m, before_.p ? before_.p : "", before_.n); before_.n = 0; buf_add(&before_, spare_.p, spare_.n); } // the one before
    else { before_.n = 0; buf_add(&before_, m->p, m->n); }
}
static int receive(void *box, Buf *out, double seconds) {
    if (honest) return here_receive(box, out, seconds);
    if (script[1] & 4) return 0;                    // it lets us wait
    if (script[1] & 8) return -1;                   // it dies
    if (script[1] & 16) { buf_add(out, script, 16); return 1; } // nobody asked for this
    return here_receive(box, out, 0) > 0 ? 1 : 0;
}
static void watch(void *box, void (*fn)(void *), void *user) { (void)box; heard = fn, heard_user = user; }
static void in_letter(const char *url) { // or words of the letter are on their way out
    if (str_istarts(url, "cid:") || str_istarts(url, "data:")) return;
    const char *rest = strstr(url, "//");
    if (!rest) abort();
    bool plain = str_istarts(url, "http:"), found = !names_ok;
    for (const char *at = plain_.p; !found && at && (at = memmem(at, (size_t)(plain_.p + plain_.n - at), rest, strlen(rest))); at++)
        found = plain == (at - plain_.p >= 5 && str_istarts(at - 5, "http:"));
    if (!found) abort();
}
static const Image *asked(const char *url, bool *pending, bool *blocked, void *user) { // a picture is only ever asked for by an address that stands in the letter
    static Image *im[2];
    if (!im[0]) im[0] = image_new(9, 7), im[1] = image_new(300, 2);
    size_t n = strlen(url);
    if (n > WIRE_TEXT || !image_url_ok(url)) abort(); // file: and the like never get here
    in_letter(url);
    if (n % 3 == 0) { *pending = true; return NULL; }
    if (n % 3 == 1) { *blocked = true; return NULL; }
    return user ? im[n / 3 % 2] : NULL;
}
static void begins_with(const char *url, DocBegin *b, void *user) { // of those that are pending: a size, or a header that promises one
    static const u8 png[33] = "\x89PNG\r\n\x1a\n\0\0\0\rIHDR\0\0\x10\0\0\0\x0c\0\x08\x02";
    size_t n = strlen(url);
    in_letter(url);
    if (n % 2) b->w = 300, b->h = 200;
    else if (user) b->p = png, b->n = sizeof png, b->most = 2600;
}
static void look(const DocHit *h) { // whatever is said about a place in the letter is whole, and leads nowhere it may not
    const char *s[] = {h->href, h->raw_href, h->text, h->alt, h->image_src};
    for (int i = 0; i < COUNT(s); i++) if (s[i] && strlen(s[i]) > WIRE_TEXT) abort();
    if (h->image_src && str_istarts(h->image_src, "http")) in_letter(h->image_src); // reader.c fetches it to save it
    if ((h->href && !link_ok(h->href)) || h->r.x != h->r.x || h->r.w != h->r.w) abort();
}
int LLVMFuzzerTestOneInput(const u8 *p, size_t n) { // how many steps; the steps; the letter
    static DrawList *dl;
    static BoxCalls c;
    static Target *t;
    static u32 px[200 * 160];
    enum { STEP = 16 };
    if (!dl) {
        font_init();
        dl = dl_new(), t = target_new();
        c = box_here, c.receive = receive, c.watch = watch;
        doc_box_test(&c);
        here_forge = forge;
    }
    if (n < 2 + STEP) return 0;
    int steps = MIN(1 + *p % 40, (int)((n - 1) / STEP));
    const u8 *at = p + 1, *html = at + steps * STEP;
    n -= 1 + (size_t)steps * STEP;
    char *s = xstrndup((const char *)html, n);
    plain_.n = before_.n = 0;
    for (size_t i = 0; i < n; i++) if (!strchr("\t\r\n", s[i])) buf_ch(&plain_, s[i]);
    names_ok = !memchr(s, '&', n) && !memchr(s, 0, n);
    honest = true;
    script = at;
    DocBox *box = doc_box_new();
    DocOptions o = {.image = asked, .begin = begins_with, .user = s, .dark = *p >> 7, .text = 0xFFEDF1F5, .link = 0xFF7FB2EE, .sheet = 0xFF263445, .select = 0x447FB2EE, .find = 0x44FFFF00, .body = {.size = 15, .weight = 400}, .clean_links = true, .box = box};
    Doc *d[2] = {doc_html(s, n, &o), doc_text(s, n, true, &o)};
    honest = !(*p & 64);
    doc_layout(d[0], 500, 1);
    for (int i = 0; i < steps; i++, at += STEP) {
        script = at, honest = false;
        Doc *e = d[at[0] >> 7];
        float x = at[2] * 3.f, y = at[3] * 4.f;
        DocHit hit;
        Rect r = {0};
        Buf b = {0};
        IRect dmg[8];
        if (!e) continue;
        switch ((at[0] & 127) % 24) {
        case 0: { float h = doc_layout(e, at[2] * 4.f, .5f + at[3] / 64.f); if (!(h >= 0 && h <= 1e7f)) abort(); break; }
        case 1: case 2: dl_begin(dl, 200, 160, 1); doc_draw(e, dl, 1.5f, -y * 3, rect(0, 0, 200, 160)); dl_render(dl, t, px, 200, 160, 200, dmg, COUNT(dmg));
            honest = true; // the pointer over all that is on the screen: answers from what was said before
            for (int k = 0; k < 13 * 14 && !doc_lost(e); k++) if (doc_hit(e, (float)(k % 13) * 41, y * 3 + 4 + (float)(k / 13) * 11, &hit)) look(&hit);
            break;
        case 3: if (doc_hit(e, x, y, &hit)) look(&hit); break;
        case 4: for (int k = 0; k < 5 && doc_link(e, k, &hit); k++) look(&hit); break;
        case 5: doc_link_place(e, at[2], &r); break;
        case 6: if (doc_deceptive(e, &hit)) look(&hit); break;
        case 7: { bool f; doc_quote_button(e, &f, &r); doc_toggle_quote(e); break; }
        case 8: doc_select_start(e, x, y, at[2] % 4); doc_select_to(e, y, x); break;
        case 9: doc_select_all(e); break;
        case 10: doc_select_clear(e); break;
        case 11: doc_has_selection(e); doc_selection_text(e, &b); if (b.n && !utf8_good(b.p, b.n)) abort(); break;
        case 12: doc_selection_html(e, &b); if (b.n && !quoted_html_ok(b.p, b.n, false)) abort(); break;
        case 13: doc_selection_clip(e, &b); break;
        case 14: doc_find(e, at[2] & 1 ? "a" : "the"); break;
        case 15: doc_find_goto(e, (i8)at[2], &r); break;
        case 16: doc_plain(e, &b); break;
        case 17: { const char *url[8]; int k = doc_tracker_urls(e, url, 8); while (k-- > 0) if (strlen(url[k]) > WIRE_TEXT) abort(); if (doc_blocked_images(e) < 0 || doc_trackers(e) < 0) abort(); break; }
        case 18: doc_paints_page(e), doc_designed(e), doc_has_quote(e); break;
        case 19: doc_images_changed(e); break;
        case 20: o.dark = at[2] & 1, o.find = 0x44000000u | at[3], o.user = at[2] & 2 ? s : NULL; doc_set_options(e, &o); break;
        case 21: if (heard) heard(heard_user); break; // something came
        case 22: honest = true; doc_layout(e, 300, 1); break;
        case 23: if (at[2] < 40) { doc_free(e); d[at[0] >> 7] = NULL; } break;
        }
        buf_free(&b);
    }
    for (int i = 0; i < 2; i++) doc_free(d[i]);
    doc_box_free(box);
    if (here_open_boxes || heard) abort(); // each one was closed, and nobody listens to it any more
    free(s);
    text_gc();
    return 0;
}
#else // pictures, letters in files, calendars and contacts; and then whoever works with them, for a tree of parts may come that no parser makes
#include "sys/box.h"
#define box_job box_job_here // letters within letters: read here as well
static bool box_job_here(BoxJob job, const void *p, size_t n, const bool *stop, double seconds, Buf *out, double *cpu);
#include "../../src/pim/box_text.c"
#include "draw/image_priv.h"
#include <unistd.h>
static void walk(const Mime *m, int *left) { // every byte that it says it has
    static volatile u32 all;
    for (; m && --*left > 0; m = m->next) {
        for (size_t i = 0; i < m->raw_n; i += 1 + m->raw_n / 4096) all += (u8)m->raw[i];
        if (m->raw_n) all += (u8)m->raw[m->raw_n - 1];
        for (size_t i = 0; i < m->body.n; i += 1 + m->body.n / 4096) all += (u8)m->body.p[i];
        free(mime_header(m->headers, "Content-Type;name", true));
        walk(m->child, left);
    }
}
static void opened(const Mime *m, int *left) { // as the reader does with whatever is sealed in it
    for (; m && --*left > 0; m = m->next) {
        CryptoResult r = {0};
        char begin[8];
        pgp_open(m, NULL, &r); buf_free(&r.plain);
        smime_open(m, NULL, &r); buf_free(&r.plain);
        pgp_autocrypt_is_setup(m, begin);
        opened(m->child, left);
    }
}
static bool box_job_here(BoxJob job, const void *p, size_t n, const bool *stop, double seconds, Buf *out, double *cpu) {
    (void)stop, (void)seconds, (void)cpu;
    if (job != JOB_MIME) return false;
    box_do_mime(p, n, out);
    return out->n > 0;
}
int LLVMFuzzerTestOneInput(const u8 *p, size_t n) { // which kind, and 0x80: the rest is the answer itself; five times what is done to it; what the box was given
    static bool ready;
    if (!ready) {
        ready = true;
        static char dir[] = "/tmp/fosta-answers-XXXXXX";
        if (!mkdtemp(dir)) exit(2);
        setenv("HOME", dir, 1); setenv("XDG_DATA_HOME", dir, 1); setenv("XDG_CONFIG_HOME", dir, 1); setenv("XDG_CACHE_HOME", dir, 1); setenv("TZ", "UTC", 1);
    }
    enum { HEAD = 1 + 5 * 8 };
    if (n <= HEAD) return 0;
    int kind = (*p & 127) % 4, all = -1;
    const u8 *in = p + HEAD;
    size_t k = n - HEAD;
    Buf b = {0};
    if (*p & 128) buf_add(&b, in, k);
    else if (kind == 0 && k > 30 && !memcmp(in + 8, "WEBPVP8 ", 8) && ((in[26] | in[27] << 8) & 0x3FFF) * ((in[28] | in[29] << 8) & 0x3FFF) > 4 << 20) return 0; // half a minute here for a giant (0.2 s without the sanitizer): that is for the target image
    else if (kind == 0) { Buf ask = {0}; const i64 no[3] = {0}; buf_add(&ask, no, sizeof no); buf_add(&ask, in, k); box_do_image((u8 *)ask.p, ask.n, &b); buf_free(&ask); }
    else if (kind == 1) { u8 *ask = xmalloc(k + 1); *ask = 1; memcpy(ask + 1, in, k); box_do_mime(ask, k + 1, &b); free(ask); }
    else if (kind == 2) box_do_ics(in, k, &b);
    else {
        Contact **v = NULL;
        int c = vcard_parse((const char *)in, k, &v);
        put_i64(&b, c);
        for (int i = 0; i < c; i++) { put_contact(&b, v[i]); vcard_contact_free(v[i]); }
        free(c ? v : NULL);
    }
    for (int i = 0; i < 5; i++) hurt(&b, p + 1 + i * 8);
    Buf t = {.p = xmalloc(b.n), .n = b.n}; // exactly as long as it is: one byte too far is seen
    if (b.n) memcpy(t.p, b.p, b.n);
    if (kind == 0) {
        ImageGot got;
        Image *im = image_from_box(t.p, t.n, &got);
        if (im) {
            i64 pixels = (i64)im->w * im->h * im->frames;
            if (im->w < 1 || im->h < 1 || im->frames < 1 || pixels > MAX_PIXELS || (im->frames > 1 && !im->delay_ms)) abort();
            static volatile u32 seen;
            seen += im->px[0] + im->px[pixels - 1];
            if (pixels < 100000) image_free(image_scale(im, 7, 5));
        }
        image_free(im);
    } else if (kind == 1) {
        Email *e = NULL;
        Mime *m = mime_from_box((const char *)in, k, &t, &e);
        if (m) {
            int left = 100000, few = 30;
            walk(m, &left);
            for (int i = 0; i < e->files.n; i++) if (!mime_part(m, atoi(e->files.v[i].blob + 5))) abort();
            if (e->flags & ~MIME_FLAGS || !e->subject || !e->headers) abort();
            opened(m, &few);
        }
        mime_free(m), email_drop(e);
    } else if (kind == 2) {
        CalEvent **v;
        char method[16], say[200];
        int c = ics_from_box(&t, &v, method), o[6];
        for (int i = 0; i < MIN(c, 20); i++) {
            i64 at[64];
            rrule_expand(v[i], v[i]->start, v[i]->start + 86400 * 400, at, COUNT(at));
            rrule_text(v[i]->rrule ? v[i]->rrule : "", say, sizeof say);
            zone_from_utc(v[i]->zone, v[i]->start, o);
        }
        Buf w = {0};
        if (c > 0) ics_write((const CalEvent *const *)v, MIN(c, 20), method, &w);
        buf_free(&w);
        for (int i = 0; i < c; i++) ics_event_free(v[i]);
        free(c > 0 ? v : NULL);
    } else {
        Vec(Contact *) v = {0};
        In r = {t.p, t.p + t.n, false};
        if (vcards_from_box(&r, &all, 0, &v)) {
            Buf w = {0};
            if (v.n) vcard_write((const Contact *const *)v.v, v.n, &w);
            for (int i = 0; i < v.n; i++) for (int j = 0; j < v.v[i]->members.n; j++) if (v.v[i]->members.v[j] >= 0 || v.v[i]->members.v[j] < -all) abort();
            buf_free(&w);
        }
        for (int i = 0; i < v.n; i++) vcard_contact_free(v.v[i]);
        vec_free(&v);
    }
    free(t.p);
    buf_free(&b);
    return 0;
}
#endif
#elif defined FUZZ_WORDS // plain.c, the one reader of HTML that is not in the box: it never misses words that the parser finds
#include "html/page.h"
#include "mail/model.h"
int LLVMFuzzerTestOneInput(const u8 *p, size_t n) {
    if (begins())
        FIRST("<!--a-->b <p>c", "<!--a-->b", "<!--a--!>b", "<!-->a", "<!--->a", "<!-- a > b", "<p a=\"b>c</p>", "<p a='b>c</p>", "<a title='>' b=\">\">x</a>", "<svg/>a", "<svg>a</svg>b", "<svg><svg/></svg>a", "<title>a</title>b", "<title>a</title >b",
              "<title>a", "<style>a</style\n>b", "&#97;", "&#x61;", "&#1", "&#", "&#x", "&", "&am", "a<", "a</", "<p", "<!", "&#8203;", "&nbsp;", "\xC2\xA0", "\xE2\x82");
    char *s = xmalloc(n + 1); // no byte more than there is
    memcpy(s, p, n);
    s[n] = 0;
    char *bare = xmalloc(MAX(n, 1));
    memcpy(bare, p, n);
    Buf mine = {0}, theirs = {0};
    html_words(bare, n, &mine);
    page_to_text(bare, n, &theirs); // the parser itself, not through its box
    bool has = html_has_words(bare, n), any = false;
    if (words_in(mine.p) && !has) abort();
    if (mine.n > n * 4) abort();
    for (char *t = theirs.p; t && *t; t++) if (*t == '>') *t = ' '; // before quoted lines, also empty ones
    any = words_in(theirs.p);
    bool whole = !memchr(p, 0, n); // the engine drops them before it reads
    for (const char *t = s; t < s + n;) whole &= utf8_next(&t, s + n) != 0xFFFD;
    if (any && !has && whole && !strcasestr(s, "href")) abort(); // half a character before a comment and half behind it; where a link of blanks leads is written out there
    html_hollow(s, "w");
    buf_free(&mine); buf_free(&theirs);
    free(s); free(bare);
    return 0;
}
#elif defined FUZZ_SPLIT // compose_split.c: what we write reads back to the same three parts, and whatever a stranger wrote stays in his
#define T_COUNT T_COUNT_OF_THE_INTERFACE // html/internal.h has one, too
#include "app/compose.h"
#undef T_COUNT
#include "html/internal.h"
#include "mail/model.h"
#include "../box_here.h"
#define DIE(...) do { fprintf(stderr, "BROKEN: " __VA_ARGS__); fputc('\n', stderr); abort(); } while (0)
static const char OWN[] = "<div>Mine</div>", ME[] = "Me", HERS[] = "<div class=\"fosta-quote\">Hers</div>";
static const Node *mark_around(const Node *n, const char *mark) {
    for (; n; n = n->parent) { const char *c = n->tag == T_div ? attr_named(n, "class") : NULL; if (c && !strcmp(c, mark)) return n; }
    return NULL;
}
// Put together out of these three, and taken apart again: the same, to the byte; and a parser sees nothing of the quotation outside of it
static void beside(const char *own, const char *sig, const char *quote) {
    Buf one = {0}, two = {0}, whole = {0}, seen = {0};
    char *b, *s, *q;
    letter_join(own, sig, quote, &one);
    letter_split(one.p, &b, &s, &q);
    if (!s) DIE("the signature is gone: %s", one.p);
    buf_fmt(&whole, "%s<div class=\"fosta-signature\">%s</div>%s", b, s, q);
    if (strcmp(whole.p, one.p)) DIE("not cut where it was put together:\n%s\n%s", one.p, whole.p);
    if (own == OWN && strcmp(b, OWN)) DIE("something else in the person's words: %s", b);
    if (sig == ME && strcmp(s, ME)) DIE("something else in the signature: %s", s);
    if (quote == HERS && strcmp(q, HERS)) DIE("something else in the quotation: %s", q);
    char *sealed = quote ? letter_seal_quote(quote, NULL) : xstrdup("");
    if (strcmp(sealed, q)) DIE("the quotation is another one:\n%s\n%s", sealed, q);
    letter_join(b, s, *q ? q : NULL, &two);
    if (strcmp(one.p, two.p)) DIE("another one the second time:\n%s\n%s", one.p, two.p);
    if (own == OWN && sig == ME) {
        Arena mem = {0};
        Tree t;
        buf_str(&one, "<p>below</p>");
        parse_html(&t, &mem, one.p, one.n);
        for (const Node *x = t.body; x; x = node_next(x, t.body)) if (x->tag == T_TEXT && !mark_around(x, "fosta-quote")) buf_add(&seen, x->text, (size_t)x->n);
        buf_str(&seen, "");
        if (strcmp(seen.p, "MineMebelow")) DIE("the parser sees outside of the quotation: %s\n%s", seen.p, one.p);
        vec_free(&t.sheets);
        arena_free(&mem);
    }
    free(b), free(s), free(q), free(sealed);
    buf_free(&one), buf_free(&two), buf_free(&whole), buf_free(&seen);
}
static void squeeze(Buf *b) { size_t k = 0; for (size_t i = 0; i < b->n; i++) if ((u8)b->p[i] > ' ') b->p[k++] = b->p[i]; b->n = k; buf_str(b, ""); if (b->p) b->p[k] = 0; }
static bool says(const char *html, const char *words) {
    Buf b = {0};
    html_words(html, strlen(html), &b);
    while (b.n && b.p[b.n - 1] == '\n') b.p[--b.n] = 0;
    bool same = str_eq(b.p, words);
    buf_free(&b);
    return same;
}
int LLVMFuzzerTestOneInput(const u8 *p, size_t n) {
    if (begins()) {
        doc_box_test(&box_here);
        FIRST("</div>his<svg>", "</div>his<object>", "</div>his<style>", "</div>his</", "</div>his<a title=", "</div>his<xml>", "</div>his<!--", "</div>his<", "</div>his<div>", "</blockquote></div>his<div><blockquote>",
              "</div><div class=\"fosta-signature\">his</div>x<svg>", "<title><title></title></title></div>his<div>", "<title><title></title></title>", "<svg><svg></svg></svg>", "<b><i>x</b></i>", "<p>x", "x</p>",
              "<table><tr><td></div>his", "</body></html>his", "<div/>his", "<div class=\"fosta-quote\">a</div>behind it", "<div class=\"gmail_signature\">a</div>", "<blockquote type=\"cite\">a</blockquote>", "<b>a &amp; b</b><br>\n c",
              "a<br><br> b<br>  c", "<pre>a\n b</pre>", "a < b\n<b>x</b>\n&lt;", "On Monday Ana wrote:\n> a\n\n> b", "x\n\nOn Monday Ana wrote:\n\n> a\n>> b", "Mine\n-- \nMe\n\nForwarded message\nFrom: Eve\n\nhis\n-- \nEve", "-- \nMe", "> a", ">", "a\r\n> b\r\n");
        for (int i = 247; i < 258; i++) INPUT(times(&b_, i, "<b>"), buf_str(&b_, "x"), times(&b_, i, "</b>"));
    }
    char *h = xstrndup((const char *)p, n), *b, *s, *q;
    letter_lost = 0;
    // Any draft
    HtmlPart sp, qp;
    size_t len = strlen(h);
    html_parts(h, len, &sp, &qp);
    letter_split(h, &b, &s, &q);
    if (strlen(b) + (sp.end - sp.at) + strlen(q) != len || (s && strlen(s) != sp.in_end - sp.in)) DIE("bytes lost, or there twice");
    beside(b, s ? s : "", *q ? q : NULL);
    free(b), free(s), free(q);
    // As each of the three
    beside(h, ME, HERS);
    beside(OWN, h, HERS);
    beside(OWN, ME, h);
    // The same while the box hangs: a quotation that needs it is packed whole, to the byte, and cleaned when the box is back (400)
    letter_lost = now_s() + 1000;
    beside(OWN, ME, h);
    beside(h, ME, HERS);
    bool rough = false;
    char *held = letter_seal_quote(h, &rough);
    if (rough != raw_packed(held)) DIE("rough %d, packed %d: %s", rough, raw_packed(held), held);
    if (rough && !raw_packed(h)) {
        Buf raw = {0};
        HtmlPart in;
        html_parts(h, len, &sp, &in);
        bool ours = in.ours && !in.at;
        raw_pack(ours ? "" : h, &raw);
        if (!ours && !strstr(held, raw.p)) DIE("not whole: %s", held);
        buf_free(&raw);
        char *again = letter_seal_quote(held, &rough);
        if (strcmp(again, held)) DIE("packed otherwise the second time:\n%s\n%s", held, again);
        free(again);
    }
    letter_lost = 0;
    char *back = letter_seal_quote(held, NULL);
    if (raw_packed(back) && !raw_packed(h)) DIE("still packed: %s", back);
    beside(OWN, ME, back);
    free(back), free(held);
    if (html_closed(h, len, true)) { // simple HTML: not a word gets lost on the way into our quotation, but those that nobody could see where another program wrote it (851)
        Buf was = {0}, is = {0}, clean = {0};
        char *in = letter_seal_quote(h, NULL);
        html_parts(h, len, &sp, &qp);
        if (qp.ours && !qp.at && qp.end == len) buf_str(&clean, h); else html_sanitize(h, len, &clean);
        html_words(clean.p, clean.n, &was), html_words(in, strlen(in), &is), buf_free(&clean);
        squeeze(&was), squeeze(&is);
        if (strcmp(was.p, is.p)) DIE("words are lost: %s\n%s", h, in);
        free(in), buf_free(&was), buf_free(&is);
    }
    // As another program kept it: his from the mark on, now and after we have kept it
    static const char *const MARK[] = {"<div class=\"gmail_quote\">", "<div class=\"moz-cite-prefix\">", "<blockquote type=\"cite\">", "<blockquote cite=\"mid:1\">"};
    Buf k = {0};
    buf_fmt(&k, "%s%s%s</div>", OWN, MARK[len % COUNT(MARK)], h);
    for (int i = 0; i < 2; i++) {
        letter_split(k.p, &b, &s, &q);
        if (!says(b, "Mine") || (s && *s)) DIE("opened %d times, the person says: %s | %s", i + 1, b, s ? s : "");
        k.n = 0;
        letter_join(b, s ? s : "", q, &k);
        free(b), free(s), free(q);
    }
    // Our answer as text: behind the line that introduces it each line has its sign, and the text comes apart in the same way
    k.n = 0;
    char *in = letter_seal_quote(h, NULL);
    buf_fmt(&k, "<div class=\"fosta-quote\"><p>Ana wrote:</p><blockquote>%s</blockquote></div>", in);
    char *t = quote_sure(quote_to_text(k.p));
    bool signs = str_starts(t, "Ana wrote:\n>") || *t == '>'; // or the introduction has one as well, where it would not be found (391)
    for (const char *l = signs ? strchr(t, '\n') : NULL; l; l = strchr(l + 1, '\n')) if (l[1] != '>') DIE("a line without a sign: %s", t);
    if (!signs && !str_eq(t, "Ana wrote:")) DIE("the introduction is gone: %s", t);
    k.n = 0;
    buf_fmt(&k, "Mine\n\n-- \nMe\n\n%s", t);
    letter_split_text(k.p, &b, &s, &q);
    if (!str_eq(b, "Mine") || !str_eq(s, "Me") || !str_eq(q, t)) DIE("text: %s | %s | %s", b, s ? s : "", q);
    free(b), free(s), free(q);
    free(in), free(t);
    // Any text, and as HTML
    letter_split_text(h, &b, &s, &q);
    char *lf = xstrdup(h), *to = lf;
    for (const char *f = h; *f; *to++ = *f++) if (*f == '\n') while (to > lf && to[-1] == '\r') to--;
    *to = 0;
    const char *there = *q ? strstr(lf, q) : NULL; // or only a signature stands behind it, where somebody has answered in it (761)
    if (!str_ends(lf, q) && !(s && there && str_starts(there + strlen(q), "\n\n-- \n") && quote_answered(q))) DIE("text: the quotation is not the end of it");
    free(lf);
    k.n = 0;
    buf_str(&k, b);
    if (s) buf_fmt(&k, "\n\n-- \n%s", s);
    if (*q) buf_fmt(&k, "\n\n%s", q);
    char *b2, *s2, *q2;
    letter_split_text(k.p, &b2, &s2, &q2);
    if (!str_eq(b, b2) || !str_eq(s ? s : "", s2 ? s2 : "") || !str_eq(q, q2)) DIE("text, the second time:\n[%s]\n[%s]\n[%s]\n[%s]\n[%s]\n[%s]", b, s ? s : "(none)", q, b2, s2 ? s2 : "(none)", q2);
    Buf lb = {0}, ls = {0};
    lines_to_html(b, &lb), lines_to_html(s ? s : "", &ls);
    char *hq = quote_to_html(q);
    if (!html_closed(lb.p, lb.n, false) || !html_closed(ls.p, ls.n, false) || !html_closed(hq, strlen(hq), true)) DIE("our own HTML is not closed");
    k.n = 0;
    letter_join(lb.p, ls.p, hq, &k);
    if (k.n != lb.n + ls.n + strlen(hq) + strlen("<div class=\"fosta-signature\"></div>")) DIE("our own HTML was changed");
    if (letter_lost > 0) DIE("the program refused what the box had cleaned");
    free(b), free(s), free(q), free(b2), free(s2), free(q2), free(hq), free(h);
    buf_free(&k), buf_free(&lb), buf_free(&ls);
    return 0;
}
#elif defined FUZZ_PARTS // plain.c, html_parts: whatever stands in a letter that is quoted, its words never become those of whoever answers
#include "font/font.h"
#include "html/internal.h"
#include "html/wire.h"
#include "mail/model.h"
static void in_order(const HtmlPart *p, size_t n) { if (p->at > p->in || p->in > p->in_end || p->in_end > p->end || p->end > n) abort(); }
static const char SIGNED[] = "<div>own words</div><div class=\"fosta-signature\"><p>me</p></div>", OURS[] = "<div class=\"fosta-quote\"><p>Ana wrote:</p>", BELOW[] = "<p>below</p>";
static void quoted(const char *s, size_t n) { // checked HTML in our own frame: found to the byte, with words before and behind it
    Buf b = {0};
    HtmlPart sig, q, in;
    buf_str(&b, SIGNED), buf_str(&b, OURS), buf_str(&b, "<blockquote>"), buf_add(&b, s, n), buf_str(&b, "</blockquote></div>");
    size_t end = b.n;
    buf_str(&b, BELOW);
    html_parts(b.p, b.n, &sig, &q);
    if (!q.ours || q.at != sizeof SIGNED - 1 || q.end != end || sig.end != q.at || sig.at != 20) abort();
    if (!html_element(b.p + q.at, q.end - q.at, "blockquote", &in) || in.at != sizeof OURS - 1 || in.in_end != in.in + n) abort();
    buf_free(&b);
}
static bool in_ours(const Node *n) {
    for (; n; n = n->parent) { const char *c = n->tag == T_div ? attr_named(n, "class") : NULL; if (c && !strcmp(c, "fosta-quote")) return true; }
    return false;
}
#define A_QUOTE(in_) "<div class=\"fosta-quote\">" in_ "</div>"
int LLVMFuzzerTestOneInput(const u8 *p, size_t n) {
    if (begins()) {
        text_rough(true); // no fonts, as in the box that cleans
        FIRST(A_QUOTE("x") "b</div>c", A_QUOTE("x") "</div>", A_QUOTE("x") "<div class=\"fosta-signature\">y</div></div>", "a" A_QUOTE("x") "b" A_QUOTE("y") "c", A_QUOTE("x") "b<div class=\"gmail_quote\">y</div>",
              "<blockquote type=\"cite\">x</blockquote>y", "<blockquote cite=\"a\">x</blockquote>y", "<div class=\"moz-cite-prefix\">On</div>y", "<div class=\"gmail_quote\">x</div>y", "<div class=\"moz-signature\">me</div>",
              "<div class=\"fosta-signature\">me" A_QUOTE("x") "</div>", "<div class=\"gmail_signature\">me<div class=\"gmail_quote\">x</div></div>", "<div class=\"fosta-quote\"><b>x</div>y", "<div class=\"fosta-quote\"><p>x</p></p></div>y",
              "<div class=\"gmail_quote\">x</body></html>y", "<div class=\"gmail_quote\">x</div></body></html>", "<p title=\"fosta-quote\">x</p>", A_QUOTE("<table><tr><td></div>x") "y", A_QUOTE("<div/>x") "y");
        for (int i = 247; i < 258; i++) {
            INPUT(buf_str(&b_, "a<div class=\"fosta-quote\">"), times(&b_, i, "<b>"), times(&b_, i, "</b>"), buf_str(&b_, "</div>z"));
            INPUT(buf_str(&b_, "a<div class=\"fosta-signature\">"), times(&b_, i, "<b>"), times(&b_, i, "</b>"), buf_str(&b_, "</div>z"));
        }
    }
    char *bare = xmalloc(MAX(n, 1)); // no byte more than there is
    memcpy(bare, p, n);
    HtmlPart sig, q, e;
    Buf rest = {0};
    html_parts(bare, n, &sig, &q);
    in_order(&sig, n), in_order(&q, n);
    if (sig.end && q.end && sig.at < q.end && q.at < sig.end) abort(); // one in the other
    HtmlPart s2, q2;
    if (sig.end) { html_parts(bare + sig.in, sig.in_end - sig.in, &s2, &q2); if (q2.end) abort(); } // a quotation in a signature: his words in it
    html_parts(bare, q.end ? q.at : 0, &s2, &q2);
    if (q2.end) abort(); // it did not begin with the first mark
    if (q.end && q.ours && q.end < n) { // behind it nothing that says that it was longer
        html_parts(bare + q.end, n - q.end, &s2, &q2);
        if (q2.end) abort();
        buf_str(&rest, "<div>"), buf_add(&rest, bare + q.end, n - q.end);
        if (html_closed(rest.p, rest.n, true) && html_closed(bare, q.at, true)) abort(); // one </div> more than begins there, and none was open before
        rest.n = 0;
    }
    if (html_closed(bare, n, true)) { // simple HTML: a parser and the scan see the same marks
        Arena mem = {0};
        Tree t;
        bool any = false;
        parse_html(&t, &mem, (buf_add(&rest, bare, n), buf_str(&rest, ""), rest.p), n);
        for (const Node *x = t.body; x; x = node_next(x, t.body)) {
            const char *c = x->tag == T_TEXT ? NULL : attr_named(x, "class"), *type = x->tag == T_blockquote ? attr_named(x, "type") : NULL;
            any |= (c && (!strcmp(c, "fosta-quote") || !strcmp(c, "gmail_quote") || !strcmp(c, "moz-cite-prefix"))) || (type && !strcasecmp(type, "cite")) || (x->tag == T_blockquote && attr_named(x, "cite"));
        }
        if (any && !q.end) abort();
        vec_free(&t.sheets);
        arena_free(&mem);
    }
    buf_free(&rest);
    if (html_element(bare, n, "blockquote", &e)) in_order(&e, n);
    if (html_is_blank(bare, n) && html_has_words(bare, n)) abort();
    html_has_format(bare, n);
    Buf clean = {0}, b = {0};
    page_sanitize(bare, n, &clean);
    if (!quoted_html_ok(clean.p ? clean.p : "", clean.n, false)) abort();
    quoted(clean.p ? clean.p : "", clean.n);
    if (quoted_html_ok(bare, n, false)) quoted(bare, n); // from a box that somebody has taken over
    // As it came, in a draft of another program: where the parser sees the last word in the quotation, so does the scan
    if (!memchr(p, 0, n) && !memmem(p, n, "QZX", 3)) {
        buf_str(&b, "<div>own words</div>");
        size_t from = b.n;
        buf_str(&b, OURS), buf_add(&b, p, n);
        size_t word = b.n;
        buf_str(&b, "QZX</div>"), buf_str(&b, BELOW);
        html_parts(b.p, b.n, &sig, &q);
        in_order(&sig, b.n), in_order(&q, b.n);
        if (q.at != from) abort();
        Arena mem = {0};
        Tree t;
        parse_html(&t, &mem, b.p, b.n);
        for (const Node *x = t.body; x; x = node_next(x, t.body)) if (x->tag == T_TEXT && memmem(x->text, (size_t)x->n, "QZX", 3) && in_ours(x) && q.end <= word) abort();
        vec_free(&t.sheets);
        arena_free(&mem);
    }
    buf_free(&clean), buf_free(&b);
    free(bare);
    return 0;
}
#elif defined FUZZ_MIME
#include "pim/pim.h"
int LLVMFuzzerTestOneInput(const u8 *p, size_t n) {
    Mime *m = mime_parse((const char *)p, n);
    if (!m) return 0;
    Email e = {0};
    mime_to_email(m, &e);
    for (int i = 0; i < e.files.n; i++) if (str_starts(e.files.v[i].blob, "part:")) mime_part(m, atoi(e.files.v[i].blob + 5));
    char *s[] = {e.subject, e.preview, e.message_id, e.in_reply_to, e.references, e.html, e.text, e.headers, e.list_unsub, e.list_unsub_post, e.list_id};
    for (int i = 0; i < COUNT(s); i++) free(s[i]);
    Addrs *a[] = {&e.from, &e.to, &e.cc, &e.bcc, &e.reply_to};
    for (int i = 0; i < COUNT(a); i++) { for (int k = 0; k < a[i]->n; k++) { free(a[i]->v[k].name); free(a[i]->v[k].email); } vec_free(a[i]); }
    for (int i = 0; i < e.files.n; i++) { Attachment *f = &e.files.v[i]; free(f->part); free(f->blob); free(f->name); free(f->type); free(f->cid); }
    vec_free(&e.files);
    mime_free(m);
    return 0;
}
#elif defined FUZZ_HEADER
#include "pim/mime_code.h"
int LLVMFuzzerTestOneInput(const u8 *p, size_t n) {
    char *s = xstrndup((const char *)p, n);
    static const char *const names[] = {"A", "A;charset", "A;name", "A;filename"};
    for (int i = 0; i < 8; i++) free(mime_header(s, names[i / 2], i & 1));
    mime_date(s);
    Addrs a = {0};
    mime_addrs(s, &a);
    for (int k = 0; k < a.n; k++) { free(a.v[k].name); free(a.v[k].email); }
    vec_free(&a);
    static const char *const sets[] = {"utf-8", "utf-16", "utf-7", "gb18030", "shift_jis", "iso-2022-jp", "euc-kr", "big5", "koi8-r", "windows-1252"};
    Buf b = {0};
    charset_to_utf8(sets[n % COUNT(sets)], p, n, &b);
    buf_free(&b);
    free(s);
    return 0;
}
#elif defined FUZZ_CAL
#include "pim/pim.h"
void event_free(CalEvent *e);
int LLVMFuzzerTestOneInput(const u8 *p, size_t n) {
    CalEvent **v = NULL;
    char method[16];
    int k = ics_parse((const char *)p, n, &v, method);
    for (int i = 0; i < k; i++) {
        i64 at[64];
        char t[200];
        rrule_expand(v[i], v[i]->start, v[i]->start + 86400 * 400, at, COUNT(at));
        rrule_text(v[i]->rrule ? v[i]->rrule : "", t, sizeof t);
    }
    Buf b = {0};
    if (k) ics_write((const CalEvent *const *)v, k, "REQUEST", &b);
    buf_free(&b);
    for (int i = 0; i < k; i++) event_free(v[i]);
    free(v);
    return 0;
}
#elif defined FUZZ_CARD
#include "pim/pim.h"
const char *__asan_default_options(void) { return "detect_leaks=0"; } // the contacts are not freed here
int LLVMFuzzerTestOneInput(const u8 *p, size_t n) {
    Contact **v = NULL;
    int k = vcard_parse((const char *)p, n, &v);
    Buf b = {0};
    if (k) vcard_write((const Contact *const *)v, k, &b);
    buf_free(&b);
    return 0;
}
#elif defined FUZZ_IMAGE || defined FUZZ_SVG
#include "draw/image.h"
int LLVMFuzzerTestOneInput(const u8 *p, size_t n) {
#ifdef FUZZ_SVG
    int w = 0, h = 0;
    Image *own = svg_decode((const char *)p, n, 0, 0);
    if (n && *p == '<' && image_size_of(p, n, &w, &h) && own && (own->w != w || own->h != h)) abort(); // the place kept free for it (doc_serve.c)
    image_free(own);
    image_free(svg_decode((const char *)p, n, 64, 64));
#else
    int w = 0, h = 0;
    Image *im = image_decode(p, n);
    if (image_size_of(p, n, &w, &h) && im && (im->w != w || im->h != h)) abort(); // the place kept free for it (doc_serve.c)
    if (im && im->w > 0) image_free(image_scale(im, MAX(1, im->w / 3), MAX(1, im->h / 2)));
    image_free(im);
#endif
    return 0;
}
#elif defined FUZZ_PDF
#include "pim/pim.h"
int LLVMFuzzerTestOneInput(const u8 *p, size_t n) {
    Pdf *d = pdf_open(p, n);
    if (!d) return 0;
    int pages = MIN(pdf_pages(d), 3);
    for (int i = 0; i < pages; i++) {
        Buf b = {0};
        image_free(pdf_render(d, i, 200));
        pdf_text(d, i, &b);
        buf_free(&b);
    }
    pdf_close(d);
    return 0;
}
#elif defined FUZZ_JSON
#include "base/json.h"
#include "mail/jmap.h"
void addrs_free(Addrs *a) { for (int i = 0; i < a->n; i++) { free(a->v[i].name); free(a->v[i].email); } vec_free(a); }
static bool me(const char *email, void *user) { return !strcmp(email, user); }
static void events(Arena *a, const Json *j) { // {"now": an event, "was": it before, "patch": an order for it}, each as a server or a file may have it
    const Json *now = json_get(j, "now") ? json_get(j, "now") : j, *was = json_get(j, "was") ? json_get(j, "was") : now, *to = json_get(j, "patch") ? json_get(j, "patch") : now;
    for (int k = 0; k < 2; k++, now = jmap_event_sound(a, now)) {
        Json **days, *x = NULL, *y = NULL;
        const char **ids;
        jmap_event_exceptions(a, now, &days, &ids); jmap_days_mine(a, now, me, (void *)"me@x"); jmap_days_healed(a, was, now);
        const Json *order = jmap_event_fitted(a, was, now, to);
        jmap_days_stand(a, now, order); jmap_days_single(a, now, order, &x, &y); jmap_days_first(a, now, order, &x); jmap_days_whole(a, now, order, true); jmap_days_stay(a, now, order); jmap_day_left(a, now, order);
        jmap_answers_kept(a, now, order); jmap_order_there(a, now, order); jmap_link_told(a, now, order); jmap_guest_again(a, now, order); jmap_day_asked(a, now, to, order); jmap_unasked_kept(a, now, order, true);
        jmap_back_patch(a, now, was); jmap_off_again(a, now, was); jmap_back_joined(a, now, was); jmap_guests_off(a, now, was); free(answer_patch_json(now, "D", to, me, (void *)"me@x"));
    }
}
int LLVMFuzzerTestOneInput(const u8 *p, size_t n) {
    Arena a = {0};
    const Json *j = json_parse(&a, (const char *)p, n);
    if (j && n < 8192) events(&a, j);
    if (j) {
        Buf b = {0};
        json_write(j, &b);
        Arena c = {0};
        if (!json_parse(&c, b.p, b.n)) abort(); // what we write, we read
        arena_free(&c);
        buf_free(&b);
        Mail m = {0};
        if (jmap_mail_from_json(&a, j, &m)) {
            Buf k = {0};
            jmap_mail_pack(&m, &k);
            for (size_t cut = 0; cut <= k.n; cut += 1 + k.n / 7) { Mail x = {0}; if (jmap_mail_unpack(&a, k.p, cut, &x)) jmap_mail_free(&x); }
            jmap_mail_free(&m);
            buf_free(&k);
        }
        Email e = {0};
        jmap_body_from_json(j, &e);
        email_clear_body(&e);
    }
    Mail x = {0};
    if (jmap_mail_unpack(&a, (const char *)p, n, &x)) jmap_mail_free(&x);
    arena_free(&a);
    return 0;
}
#elif defined FUZZ_BUS
#include "sys/dbus.h"
static void read_all(Rd *r, int depth) {
    for (int i = 0; i < 1000 && rd_more(r) && !r->bad; i++) {
        Rd s;
        const char *t;
        char c = rd_type(r);
        if (!c) return;
        if ((c == 'a' || c == '(' || c == 'v' || c == '{') && depth < 70) { if (!rd_into(r, &s)) return; read_all(&s, depth + 1); }
        else if (c == 's' || c == 'o' || c == 'g') { char sig[2] = {c}; if (!rd_get(r, sig, &t)) return; if (strlen(t) > 1 << 20) abort(); }
        else if (!rd_skip(r)) return;
    }
}
int LLVMFuzzerTestOneInput(const u8 *p, size_t n) {
    if (n >= 16) msg_size(p);
    Msg *m = msg_decode(p, n);
    if (m) {
        Rd r = msg_read(m), v;
        rd_find(r, "x", &v);
        read_all(&r, 0);
        msg_free(m);
    }
    return 0;
}
#elif defined FUZZ_CRL // lists of withdrawn certificates, what is made of them, and the places that a certificate names
#include "../../src/pim/smime_crl.c"
static const u8 CA[] = {0x30, 0x0D, 0x31, 0x0B, 0x30, 0x09, 6, 3, 0x55, 4, 3, 0x0C, 2, 'C', 'A'}, KEEPER[] = {0x30, 0x0D, 0x31, 0x0B, 0x30, 0x09, 6, 3, 0x55, 4, 3, 0x0C, 2, 'K', 'P'}, place[] = {0x86, 10, 'h', 't', 't', 'p', ':', '/', '/', 'a', '/', 'b'};
static void unheard(Der s, i64 when, int reason, void *user) { (void)s, (void)when, (void)reason, (void)user; }
static void find_all(const Buf *b, const Head *h) { // each once, in order, to be found, and with a reason that exists
    for (u32 i = 0; i < h->n; i++) {
        Entry e, x;
        memcpy(&e, b->p + sizeof *h + i * sizeof e, sizeof e);
        if (e.reason > 10 || (i && memcmp(b->p + sizeof *h + (i - 1) * sizeof e, &e, KEY) >= 0) || !table_find(b, h, (Der){e.serial, e.n}, &x) || memcmp(&e, &x, sizeof e)) abort();
    }
}
int LLVMFuzzerTestOneInput(const u8 *p, size_t n) {
    if (n < 2) return 0;
    const int how = *p++, kind = how % 5;
    n--;
    u8 *own = xmalloc(n); // so that a read beyond the end is seen
    memcpy(own, p, n);
    Buf in = {0}, out = {0};
    Head h;
    if (kind == 0) { // a list, signed or not: that is looked at before. Kept by the issuer himself or by somebody else
        const Der by = how & 0x80 ? (Der){KEEPER, sizeof KEEPER} : (Der){CA, sizeof CA}, of = {CA, sizeof CA}, at = {place, sizeof place};
        buf_add(&in, (u32[]){(u32)by.n, (u32)of.n, (u32)at.n}, 12);
        buf_add(&in, by.p, by.n), buf_add(&in, of.p, of.n), buf_add(&in, at.p, at.n), buf_add(&in, own, n);
        box_do_crl((u8 *)in.p, in.n, &out);
        CrlHead c;
        const bool good = crl_read((Der){own, n}, &(CrlWant){by, of, at}, &c, unheard, NULL);
        if (good != (out.n > 0)) abort();
        if (out.n && !head_sound(&out, &h, 0)) { if (c.from >= 0) abort(); } // begins before 1970
        else if (out.n) {
            if (h.fresh_n > n || h.fresh_at > n - h.fresh_n) abort();
            find_all(&out, &h);
        }
    } else if (kind == 1) box_do_crl(own, n, &out); // all of what goes into the box
    else if (kind == 2) { // what a box says that lies, or a file: as it comes, and with what the program puts behind it
        buf_add(&out, own, n);
        if (n > sizeof h + 24 && head_sound(&out, &h, 0)) { Entry e; const Der serial = {own + sizeof h + 1, own[sizeof h] % 24}; if (table_find(&out, &h, serial, &e) && (e.n != serial.n || memcmp(e.serial, serial.p, serial.n))) abort(); }
        if (table_sound(&out, &h)) {
            const Der f = table_fresh(&out, &h), s = table_signer(&out, &h);
            if (f.p < (u8 *)out.p + sizeof h || f.p + f.n != s.p || s.p + s.n != (u8 *)out.p + out.n) abort();
            goes_with(&out, &h, &out, &h);
        }
    } else if (kind == 3) { // the places
        Der places = {own, n};
        DerItem it;
        CrlPlace at = {0};
        while (crl_place(&places, (Der){CA, sizeof CA}, &at)) {
            if (!at.names.n || at.reasons & ~CRL_ALL || (at.by.n && (at.by.p < own || at.by.p + at.by.n > own + n))) abort();
            for (Der d = buf_der(&at.names); d.n;) if (!der_next(&d, &it)) abort(); // what is written out can be read again
            web_of(buf_der(&at.names), &in);
            for (const char *s = in.p; s && in.n && *s; s += strcspn(s, "\n"), s += *s == '\n') if (!str_istarts(s, "http://") && !str_istarts(s, "https://")) abort();
        }
        buf_free(&at.names);
    } else { // the outside: nobody has signed that
        Cert c = {.key_type = PK_ED25519, .key_usage = -1, .key_point = {(const u8 *)"\x3b\x6a\x27\xbc\xce\xb6\xa4\x2d\x62\xa3\xa8\xd0\x2a\x6f\x0d\x73\x65\x32\x15\x77\x1d\xe2\x43\xa6\x3a\xc0\x48\xa1\x8b\x59\xda\x29", 32}};
        Der tbs;
        crl_issuer((Der){own, n}, &tbs);
        if (crl_signed((Der){own, n}, &c, &tbs)) abort();
    }
    free(own);
    buf_free(&in), buf_free(&out);
    return 0;
}
#elif defined FUZZ_OUTLOOK // winmail.dat and .msg (outlook.c): what goes into the box, and whoever reads what comes out of it
#include "pim/pim.h"
#include "sys/box.h"
void event_free(CalEvent *e);
static void meetings(const Mime *m, int *left) {
    for (; m && --*left > 0; m = m->next) {
        if (str_eq(m->type, "text/calendar")) {
            CalEvent **v;
            char method[16];
            i64 at[32];
            const int c = ics_parse(m->body.p ? m->body.p : "", m->body.n, &v, method);
            if (c < 1) abort(); // it was written by us: one that nobody can read is none
            for (int i = 0; i < c; i++) { rrule_expand(v[i], v[i]->start, v[i]->start + 400 * 86400, at, COUNT(at)); if (v[i]->end < v[i]->start) abort(); event_free(v[i]); }
            free(v);
        }
        meetings(m->child, left);
    }
}
int LLVMFuzzerTestOneInput(const u8 *p, size_t n) {
    u8 *own = xmalloc(n ? n : 1); // exactly as long as it is
    if (n) memcpy(own, p, n);
    Buf out = {0};
    outlook_begins(own, n); // which brings the file along: box_do_outlook alone is weak
    box_do_outlook(own, n, &out);
    if (out.n > 60 * n + 20000) abort(); // it cannot be made to grow without end
    if (out.n) {
        int left = 3000;
        if (*out.p != OUTLOOK_ALL && *out.p != OUTLOOK_SOME) abort();
        Mime *m = mime_parse(out.p + 1, out.n - 1);
        meetings(m, &left);
        mime_free(m);
    }
    free(own), buf_free(&out);
    return 0;
}
#elif defined FUZZ_LINK
#include "html/internal.h"
int LLVMFuzzerTestOneInput(const u8 *p, size_t n) {
    char *s = xstrndup((const char *)p, n), host[300];
    Buf b = {0};
    size_t from, to;
    bool mail;
    link_clean(s, &b);
    link_ok(s);
    url_host(s, host, sizeof host);
    link_deceptive("paypal.com", s);
    link_deceptive(s, "https://evil.test/");
    if (find_link(s, strlen(s), 0, &from, &to, &mail) && (to > strlen(s) || from >= to)) abort();
    buf_free(&b);
    free(s);
    return 0;
}
#endif
