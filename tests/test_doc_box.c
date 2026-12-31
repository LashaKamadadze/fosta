// uses: base/base.c base/loop.c draw/*.c font/*.c html/*.c sys/box.c sys/box_lock.c
// Letters and their box: the program sees what the engine says, believes nothing that is wrong, and gets over the end of a box.
//   test_doc_box [seed]
#include "html/wire.h"
#include "html/page.h"
#include "html/links.h"
#include "base/loop.h"
#include "draw/draw.h"
#include "font/font.h"
#include "box_here.h"
#include "steady.h"
#include <dirent.h>
#include <math.h>
#include <signal.h>
#include <unistd.h>

static int passed, failed;
#define CHECK(c, ...) do { if (c) passed++; else { failed++; printf("FAILED %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); puts(""); } } while (0)
#if defined __SANITIZE_ADDRESS__ || defined __SANITIZE_THREAD__
#define SLOW true
#else
#define SLOW false
#endif
static u64 state = 331;
static u32 dice(u32 n) { state ^= state << 13; state ^= state >> 7; state ^= state << 17; return (u32)(state >> 33) % n; }

static Image *dot, *large; // clear, both
static Vec(char *) asked;
static int news;
static const Image *picture(const char *url, bool *pending, bool *blocked, void *user) {
    (void)user, (void)pending;
    vec_push(&asked, xstrdup(url));
    if (str_istarts(url, "http")) { *blocked = true; return NULL; }
    return !strcmp(url, "cid:large") ? large : dot;
}
static void asked_none(void) { for (int i = 0; i < asked.n; i++) free(asked.v[i]); asked.n = 0; }
static void on_news(void *user) { (void)user; news++; }
static DocOptions options(void) {
    return (DocOptions){.image = picture, .news = on_news, .dark = true, .text = 0xFFEDF1F5, .link = 0xFF7FB2EE, .quote = 0xFFA6AFB9, .sheet = 0xFF263445, .select = 0x477FB2EE,
                        .find = 0x73FFCB2E, .body = {.size = 15, .weight = 400}, .clean_links = true};
}
static DrawList *dl;
static void draw(Doc *d, float at) { dl_begin(dl, 800, 600, 1); doc_draw(d, dl, 20, 20 - at, rect(0, 0, 800, 600)); }
static bool same(const char *a, const char *b) { return a && b ? !strcmp(a, b) : a == b; }
static bool like(Rect a, Rect b) { return fabsf(a.x - b.x) + fabsf(a.y - b.y) + fabsf(a.w - b.w) + fabsf(a.h - b.h) < .01f; }
static bool same_hit(const DocHit *a, const DocHit *b) {
    return same(a->href, b->href) && same(a->raw_href, b->raw_href) && same(a->text, b->text) && a->deceptive == b->deceptive && same(a->image_src, b->image_src) &&
           same(a->alt, b->alt) && a->quote_toggle == b->quote_toggle && like(a->r, b->r);
}
static bool same_words(const Buf *a, const Buf *b) { return a->n == b->n && !memcmp(a->p ? a->p : "", b->p ? b->p : "", a->n); }

// ── The same answers as the engine gives ────────────────────────
#define SAME_WORDS(name, what) do { Buf a_ = {0}, b_ = {0}; page_##what(p, &a_); doc_##what(d, &b_); CHECK(same_words(&a_, &b_), "%s: " #what " differs", name); buf_free(&a_); buf_free(&b_); } while (0)
static void compare(const char *name, const char *s, size_t n, bool text) {
    DocOptions o = options();
    Page *p = text ? page_text(s, n, false, &o) : page_html(s, n, &o);
    Doc *d = text ? doc_text(s, n, false, &o) : doc_html(s, n, &o);
    for (int round = 0; round < 3; round++) {
        float w = round == 1 ? 340 : 700, z = round == 2 ? 1.3f : 1, h = page_layout(p, w, z), got = doc_layout(d, w, z);
        CHECK(h == got && page_width(p) == doc_width(d), "%s: %g high, not %g", name, (double)got, (double)h);
        CHECK(page_has_quote(p) == doc_has_quote(d) && page_designed(p) == doc_designed(d) && page_paints_page(p) == doc_paints_page(d) && page_trackers(p) == doc_trackers(d) &&
              page_blocked_images(p) == doc_blocked_images(d), "%s: what it is", name);
        Rect a = {0}, b = {0};
        bool fa = false, fb = false, qa = page_quote_button(p, &fa, &a), qb = doc_quote_button(d, &fb, &b);
        CHECK(qa == qb && fa == fb && like(a, b), "%s: the button of the quote", name);
        int wrong = 0, hits = 0, drawn = -1;
        for (float y = 3; y < MIN(h, 3000); y += h < 600 ? 7 : 31) {
            if ((int)(y / 600) != drawn) drawn = (int)(y / 600), draw(d, (float)drawn * 600);
            for (float x = 5; x < 700; x += 23) {
                DocHit k = {0}, m = {0};
                bool ka = page_hit(p, x, y, &k), kb = doc_hit(d, x, y, &m);
                bool no = ka != kb || (ka && !same_hit(&k, &m));
                if (no && !wrong && getenv("SHOW")) printf("  %s at %g %g: %d %s %s %s [%g %g %g %g] / %d %s %s %s [%g %g %g %g]\n", name, (double)x, (double)y, ka, k.href, k.text, k.image_src, (double)k.r.x, (double)k.r.y, (double)k.r.w, (double)k.r.h,
                                                             kb, m.href, m.text, m.image_src, (double)m.r.x, (double)m.r.y, (double)m.r.w, (double)m.r.h);
                hits += ka, wrong += no;
            }
        }
        CHECK(!wrong, "%s: %d places under the pointer differ, %d have something", name, wrong, hits);
        for (int i = 0;; i++) {
            DocHit k = {0}, m = {0};
            bool ka = page_link(p, i, &k), kb = doc_link(d, i, &m), pa = page_link_place(p, i, &a), pb = doc_link_place(d, i, &b);
            if (ka != kb || pa != pb || (ka && !same_hit(&k, &m)) || (pa && !like(a, b))) { CHECK(false, "%s: link %d", name, i); break; }
            if (!ka) break;
        }
        DocHit k = {0}, m = {0};
        CHECK(page_deceptive(p, &k) == doc_deceptive(d, &m) && same(k.href, m.href) && same(k.text, m.text), "%s: links that lie", name);
        page_select_start(p, 30, 10, 1), page_select_to(p, 300, h / 2);
        doc_select_start(d, 30, 10, 1), doc_select_to(d, 300, h / 2);
        CHECK(page_has_selection(p) == doc_has_selection(d), "%s: a selection", name);
        SAME_WORDS(name, selection_text);
        SAME_WORDS(name, selection_html);
        page_select_all(p), doc_select_all(d);
        SAME_WORDS(name, selection_text);
        SAME_WORDS(name, selection_html);
        SAME_WORDS(name, plain);
        CHECK(page_find(p, "th") == doc_find(d, "th"), "%s: found", name);
        CHECK(page_find_goto(p, 1, &a) == doc_find_goto(d, 1, &b) && like(a, b), "%s: the second match", name);
        Buf c = {0};
        doc_selection_clip(d, &c);
        CHECK(!c.n || !memmem(c.p, c.n, "fosta:", 6), "%s: a number of ours in a copy", name);
        buf_free(&c);
        page_toggle_quote(p), doc_toggle_quote(d);
    }
    CHECK(!doc_lost(d), "%s: its box was lost", name);
    doc_free(d);
    page_free(p);
    if (!text) {
        Buf a = {0}, b = {0};
        page_sanitize(s, n, &a);
        CHECK(html_sanitize(s, n, &b) && same_words(&a, &b), "%s: made safe", name); // our own check believes our own writer
        a.n = b.n = 0;
        page_to_text(s, n, &a);
        CHECK(html_to_text(s, n, &b) && same_words(&a, &b), "%s: as text", name);
        buf_free(&a), buf_free(&b);
    }
    text_gc();
}
static int each_letter(const char *dir) {
    int letters = 0;
    DIR *d = opendir(dir);
    for (struct dirent *e; d && (e = readdir(d));) {
        bool text = str_ends(e->d_name, ".txt");
        char path[512];
        Buf b = {0};
        if ((!text && !str_ends(e->d_name, ".html")) || snprintf(path, sizeof path, "%s/%s", dir, e->d_name) < 0 || !read_file(path, &b)) continue;
        if (b.n < 300000) compare(e->d_name, b.p, b.n, text), letters++;
        buf_free(&b);
    }
    if (d) closedir(d);
    return letters;
}

// ── The checker ─────────────────────────────────────────────────
static bool show_ok(const WItem *v, int n, int npics) {
    Buf b = {0};
    Wire w = wire_to(&b);
    for (int i = 0; i < n; i++) { WItem it = v[i]; w_item(&w, &it); }
    Show s = {0};
    bool ok = show_read(&s, b.p ? b.p : "", b.n, npics);
    CHECK(ok || !s.items.n, "a show that was refused is not empty");
    show_free(&s);
    buf_free(&b);
    return ok;
}
#define SHOW(pics, ...) show_ok((WItem[]){__VA_ARGS__}, COUNT(((WItem[]){__VA_ARGS__})), pics)
static bool state_with(float h, float width) { // how a letter stands, as the box would tell it
    Buf b = {0};
    Arena mem = {0};
    State s = {.ready = READY_LAID, .h = h, .w = width}, back = {0};
    Wire w = wire_to(&b);
    w_state(&w, &s);
    w = wire_from(b.p, b.n, &mem);
    w_state(&w, &back);
    bool ok = wire_done(&w);
    buf_free(&b), arena_free(&mem);
    return ok;
}
static bool raw_show(const void *p, size_t n) { Show s = {0}; bool ok = show_read(&s, p, n, 0); show_free(&s); return ok; }
static void checker(void) {
    #define CLIP {.kind = W_CLIP}
    #define UNCLIP {.kind = W_UNCLIP}
    #define DIM {.kind = W_ALPHA}
    #define UNDIM {.kind = W_UNALPHA}
    CHECK(show_ok(NULL, 0, 0), "nothing at all");
    CHECK(SHOW(0, CLIP, DIM, UNDIM, UNCLIP), "one in the other");
    CHECK(!SHOW(0, CLIP), "not closed");
    CHECK(!SHOW(0, UNCLIP), "never opened");
    CHECK(!SHOW(0, CLIP, DIM, UNCLIP, UNDIM), "crossed");
    CHECK(!SHOW(0, CLIP, UNCLIP, UNCLIP, CLIP), "closed first");
    WItem deep[130];
    for (int i = 0; i < 65; i++) deep[i] = (WItem)CLIP, deep[65 + i] = (WItem)UNCLIP;
    CHECK(!show_ok(deep, 130, 0) && show_ok(deep + 1, 128, 0), "64 deep and not more");
    CHECK(SHOW(1, {.kind = W_PIC, .pic = {.pic = 0}}) && !SHOW(1, {.kind = W_PIC, .pic = {.pic = 1}}) && !SHOW(0, {.kind = W_PIC, .pic = {.pic = 0}}), "a picture that is not there");
    CHECK(SHOW(0, {.kind = W_BOX, .box = {.pic = -1}}) && !SHOW(0, {.kind = W_BOX, .box = {.pic = 0}}), "a ground that is not there");
    static const char para[] = "ab\xE1\x83\x90z"; // ab, a Georgian letter, z
    #define PARA {.kind = W_PARA, .text = {.s = para, .n = 6}}
    #define PIECE(at_, n_) {.kind = W_TEXT, .text = {.mixed = true, .at = at_, .n = n_}}
    CHECK(SHOW(0, PARA, PIECE(0, 6)) && SHOW(0, PARA, PIECE(2, 3)) && SHOW(0, PARA, PIECE(5, 1)), "pieces of a paragraph");
    CHECK(!SHOW(0, PIECE(0, 1)), "a piece without a paragraph");
    CHECK(!SHOW(0, PARA, PIECE(0, 7)) && !SHOW(0, PARA, PIECE(6, 1)) && !SHOW(0, PARA, PIECE(WIRE_TEXT, WIRE_TEXT)), "beyond its end");
    CHECK(!SHOW(0, PARA, PIECE(3, 2)) && !SHOW(0, PARA, PIECE(0, 3)), "in the middle of a letter");
    // Bytes that our own writer would never write
    static const u8 kind = W_KINDS;
    CHECK(!raw_show(&kind, 1), "a kind there is not");
    CHECK(state_with(10, 20) && state_with(0, 0) && !state_with(-1, 20) && !state_with(10, -1), "a letter of less than no size");
    static const float bad[] = {NAN, INFINITY, -INFINITY, 1.1e7f, -1e30f};
    u8 m[25] = {W_RECT};
    CHECK(raw_show(m, sizeof m) && !raw_show(m, sizeof m - 1), "a thing, and a piece of it");
    for (int i = 0; i < COUNT(bad); i++) for (int at = 0; at < 6; at++) {
        if (at == 4) continue; // the colour: any number is one
        memset(m + 1, 0, sizeof m - 1);
        memcpy(m + 1 + at * 4, &bad[i], 4);
        CHECK(!raw_show(m, sizeof m), "the number %g at %d", (double)bad[i], at);
    }
    Arena mem = {0};
    static const struct { const char *s; int n; bool ok; } texts[] = {{"abc", 3, true}, {"", 0, true}, {"a\0b", 3, false}, {"\xC3\xA9", 2, true}, {"\xC3", 1, false}, {"\xED\xA0\x80", 3, false}, {"\xC0\xAF", 2, false},
        {"\xF5\x80\x80\x80", 4, false}, {"\xEF\xBF\xBD", 3, true}, {"12345678\xFF", 9, false}, {"1234567\0", 8, false}};
    for (int i = 0; i < COUNT(texts); i++) {
        Buf b = {0};
        const char *s;
        int n;
        buf_add(&b, &texts[i].n, 4), buf_add(&b, texts[i].s, (size_t)texts[i].n);
        Wire w = wire_from(b.p, b.n, &mem);
        w_text(&w, &s, &n, 100);
        CHECK(wire_done(&w) == texts[i].ok && s && (int)strlen(s) == n && (texts[i].ok || !n), "text %d", i);
        static const int most = INT32_MAX, less = -1; // lengths that are not true
        memcpy(b.p, i & 1 ? &most : &less, 4);
        w = wire_from(b.p, b.n, &mem);
        w_text(&w, &s, &n, INT32_MAX);
        CHECK(w.bad && !n, "text %d with a wrong length", i);
        buf_free(&b);
    }
    // Places: links and pictures by number, addresses
    static const struct { int link, pic, url; u8 kind; const char *href; bool ok; } places[] = {{0, 0, 0, AREA_WORDS, "https://a.example/", true}, {-1, -1, -1, AREA_BUTTON, "mailto:a@b.example", true},
        {1, 0, 0, AREA_WORDS, "https://a.example/", false}, {0, 1, 0, AREA_WORDS, "https://a.example/", false}, {0, 0, 1, AREA_WORDS, "https://a.example/", false}, {0, -1, 0, AREA_PIC, "https://a.example/", false},
        {0, 0, 0, AREA_KINDS, "https://a.example/", false}, {0, 0, 0, AREA_WORDS, "javascript:alert(1)", false}, {0, 0, 0, AREA_WORDS, "file:///etc/passwd", false}, {0, 0, 0, AREA_WORDS, " \tjava\nscript:x", false},
        {0, 0, 0, AREA_WORDS, "data:text/html,x", false}};
    for (int i = 0; i < COUNT(places); i++) {
        Buf b = {0};
        Wire w = wire_to(&b);
        int one = 1, key = 7, link = places[i].link, pic = places[i].pic, url = places[i].url, n = 0;
        const char *none = "", *href = places[i].href;
        bool yes = true, no = false;
        u8 k = places[i].kind;
        Rect r = {1, 2, 3, 4};
        w_int(&w, &one, 0, 9), w_int(&w, &key, 0, 9);
        for (int j = 0; j < 2; j++) { int len = (int)strlen(href); w_yes(&w, &yes), w_text(&w, &href, &len, 1000); }
        w_text(&w, &none, &n, 9), w_yes(&w, &no);
        w_int(&w, &one, 0, 9), w_int(&w, &url, -1, 9);
        if (url < 0) w_yes(&w, &no);
        w_text(&w, &none, &n, 9);
        w_int(&w, &one, 0, 9), w_u8(&w, &k, 255), w_yes(&w, &no), w_rect(&w, &r), w_rect(&w, &r), w_int(&w, &link, -1, 9), w_int(&w, &pic, -1, 9);
        Places p = {0};
        Wire q = wire_from(b.p, b.n, &mem);
        w_places(&q, &p, 1);
        CHECK(wire_done(&q) == places[i].ok, "places %d", i);
        vec_free(&p.areas), vec_free(&p.links), vec_free(&p.pics);
        buf_free(&b);
    }
    static const u8 many[8] = {0xFF, 0xFF, 0xFF, 0x7F}, some[8] = {0x88, 0x13}; // links in four bytes: two thousand million, five thousand
    for (int i = 0; i < 2; i++) {
        Places p = {0};
        Wire q = wire_from(i ? some : many, 8, &mem);
        w_places(&q, &p, 1);
        CHECK(q.bad && !p.links.n && !p.links.v, "room for links that are not there");
    }
    arena_free(&mem);
}
static void quoted(void) {
    static const char *const fine[] = {"", "words &amp; more", "<p style=\"color:#fff\">a<br>b</p>", "<a href=\"https://a.example/?a=1&amp;b=2\">x</a>", "<img src=\"cid:1\" alt=\"&quot;\">", "<img src=\"https://a.example/1.png\" width=\"3\">", "<div><p>a<br></p><hr></div>"};
    static const char *const bad[] = {
        "</div>", "<div>", "<div><p></div></p>", "<b></i>", "</blockquote></div>words<div><blockquote>", "</br>", "<br></br>", "<td></tdx>",
        "<script>x</script>", "<SCRIPT>", "<p onclick=\"x\">", "<p onclick=x>", "<iframe src=\"https://a\">", "<object>", "<embed>", "<form>", "<input>", "<style>p{}</style>", "<link>", "<meta>", "<base href=\"https://a\">", "<svg>", "<math>",
        "<a href=\"javascript:x\">", "<a href=\"java&#10;script:x\">", "<a href=\" javascript:x\">", "<a href=\"file:///etc/passwd\">", "<img src=\"file:///etc/passwd\">", "<img src=\"javascript:x\">", "<img src=\"/etc/passwd\">", "<img src=\"fosta:1\">",
        "<img src=\"data:image/svg+xml,&lt;svg&gt;\">", "<img src=\"data:text/html,x\">", "<p style=\"background:url(https://a.example/x)\">", "<p style=\"background:u\\72l(https://a.example/x)\">", "<p style=\"width:expression(1)\">", "<p style=\"@import 'x'\">",
        "<!-- x -->", "<!doctype html>", "<?xml?>", "<p", "<p ", "<p a", "<p title=\"x", "<p title=x>", "<p  title=\"x\">", "a > b", "a & b", "a &nbsp; b", "&#60;", "\"", "<p title=\"a<b\">", "< p>", "<>", "</>", "</p title=\"x\">", "<p/>", "<p title='x'>", "<a style title=\"x\">"};
    for (int i = 0; i < COUNT(fine); i++) CHECK(quoted_html_ok(fine[i], strlen(fine[i]), false), "refused: %s", fine[i]);
    for (int i = 0; i < COUNT(bad); i++) CHECK(!quoted_html_ok(bad[i], strlen(bad[i]), false), "believed: %s", bad[i]);
    CHECK(quoted_html_ok("<img src=\"fosta:1\">", 19, true), "a picture by its number, in a copy");
    CHECK(!quoted_html_ok("<b>a\0</b>", 9, false), "a NUL inside");
}

// ── A box that lies ─────────────────────────────────────────────
static const char letter[] = "<p>Dear Nino, <a href='https://a.example/one?x=1&amp;y=2'>the kiln</a> is warm. <img src='https://a.example/p.png?q=1&amp;r=2' alt=pot> <img src=cid:7 width=40 height=40></p><p style='background:#eee;border:1px solid #123'>"
                             "გამარჯობა <b>second</b> &#x5D0;&#x5D1; mixed</p><div class=gmail_quote>On Monday Ana wrote:<blockquote class=gmail_quote>the <a href=https://b.example/>old</a> words</blockquote></div>";
static int spoil;          // which answer
static int only, damage;   // of this kind, 255: any; and how often
static const char *wanted; // the address that is asked for in the place of the true one
static int miscount; // by so much is the number of a picture wrong
static void forge(Buf *m) {
    if (miscount) {
        int number;
        if (m->p[0] == BACK_ASK && m->n > 13 && spoil-- == 0) { memcpy(&number, m->p + 5, 4); number += miscount; memcpy(m->p + 5, &number, 4); }
        return;
    }
    if (wanted) { // letter, number, address, whether it is new, and then it
        if (m->p[0] == BACK_ASK && m->n > 14 && m->p[13] && spoil-- == 0) { m->n = 14; int n = (int)strlen(wanted); buf_add(m, &n, 4); buf_add(m, wanted, (size_t)n); }
        return;
    }
    if ((only != 255 && m->p[0] != only) || spoil-- != 0) return;
    static const u32 odd[] = {0x7FFFFFFF, 0xFFFFFFFF, 0x80000000, 0x7FC00000, 0x7F800000, 0, 1, 100000, 0x4B189680};
    for (int i = 0; i < damage && m->n; i++) {
        size_t at = dice((u32)m->n);
        switch (dice(6)) {
        case 0: m->p[at] = (char)dice(256); break;
        case 1: m->p[at] = (char)(m->p[at] ^ 1 << dice(8)); break;
        case 2: if (at + 4 <= m->n) memcpy(m->p + at, &odd[dice(COUNT(odd))], 4); break;
        case 3: m->n = at; break;
        case 4: buf_add(m, "\0\1\2\3\377\377\377\177", dice(8) + 1); break;
        default: { size_t from = dice((u32)m->n), n = MIN((size_t)dice(40), m->n - MAX(from, at)); memmove(m->p + at, m->p + from, n); }
        }
    }
}
static size_t eyes; // so that every string is read to its end
static void see(const char *s) { if (s) eyes += strlen(s); }
static void everything(Doc *d) { // each call, whatever has become of its box
    DocHit h = {0};
    Rect r = {0};
    bool folded;
    Buf b = {0};
    const char *url[4];
    DocOptions o = options();
    doc_has_quote(d), doc_designed(d), doc_paints_page(d);
    float high = doc_layout(d, 600, 1);
    CHECK(isfinite(high) && high >= 0 && isfinite(doc_width(d)), "a height of %g", (double)high);
    draw(d, 0);
    for (int i = 0; i < 6; i++) if (doc_hit(d, (float)dice(600), (float)dice(200), &h)) see(h.href), see(h.raw_href), see(h.text), see(h.image_src), see(h.alt);
    for (int i = 0; i < 50 && doc_link(d, i, &h); i++) { see(h.href), see(h.text); CHECK(!h.href || link_ok(h.href), "a link to %s", h.href); doc_link_place(d, i, &r); }
    if (doc_deceptive(d, &h)) see(h.href), see(h.text);
    doc_quote_button(d, &folded, &r), doc_blocked_images(d);
    for (int i = doc_tracker_urls(d, url, 4); i--;) see(url[i]);
    doc_select_start(d, 5, 5, 2), doc_select_to(d, 300, 90), doc_has_selection(d);
    draw(d, 10);
    doc_selection_text(d, &b), doc_selection_html(d, &b), doc_selection_clip(d, &b), doc_plain(d, &b);
    doc_find(d, "the"), doc_find_goto(d, 0, &r);
    draw(d, 0);
    doc_toggle_quote(d), doc_set_options(d, &o), doc_images_changed(d), doc_select_all(d), doc_select_clear(d);
    doc_layout(d, 400, 1.5f);
    draw(d, 30);
    see(b.p);
    buf_free(&b);
    text_gc();
}
static bool ours(const char *url) { return !strcmp(url, "https://a.example/p.png?q=1&r=2") || str_istarts(url, "cid:") || str_istarts(url, "data:"); }
static void lies(int rounds) {
    doc_box_test(&box_here);
    here_forge = forge;
    int lost = 0, believed = 0;
    for (int i = 0; i < rounds; i++) {
        only = i % 3 ? 255 : BACK_ASK;
        spoil = (int)dice(20), damage = 1 + (int)dice(i & 1 ? 3 : 30);
        DocOptions o = options();
        Doc *d = doc_html(letter, sizeof letter - 1, &o);
        everything(d);
        lost += doc_lost(d), believed += !doc_lost(d);
        if (doc_lost(d)) { everything(d); CHECK(doc_layout(d, 300, 1) == 0 && doc_lost_by(d), "a lost letter is empty"); }
        doc_free(d);
        for (int k = 0; k < asked.n; k++) CHECK(ours(asked.v[k]), "asked for %s", asked.v[k]);
        asked_none();
    }
    CHECK(lost > rounds / 4 && believed > 0, "%d lost and %d not: the lies are not good ones", lost, believed);
    static const struct { const char *url; bool lost; } urls[] = {{"https://evil.example/?words=Dear+Nino", false}, {"https://a.example/p.png?q=1&r=2&s=3", false}, {"https://a.example/p.png?q=1 &r=2", false}, {"https://a.example/p.png?q=1\x01&r=2", false}, {"http://a.example/p.png?q=1&r=2", false}, {" https://a.exa\nmple/p.png?q=1&r=2 \t", false}, {"https://a.example/", false},
        {"file:///etc/passwd", true}, {"file://a.example/p.png?q=1&r=2", true}, {"javascript://a.example/p.png?q=1&r=2", true}, {"/etc/passwd", true}, {"javascript:x", true}, {"fosta:1", true}, {"ftp://a.example/p.png", true}, {"\\\\host\\x", true}, {"", true}};
    for (int i = 0; i < COUNT(urls); i++) {
        wanted = urls[i].url, spoil = 0;
        DocOptions o = options();
        Doc *d = doc_html(letter, sizeof letter - 1, &o);
        doc_layout(d, 500, 1);
        for (int k = 0; k < asked.n; k++) CHECK(ours(asked.v[k]), "asked for %s", asked.v[k]);
        CHECK(spoil < 0, "nothing was forged");
        CHECK(doc_lost(d) == urls[i].lost, "%s: %s", urls[i].url, doc_lost(d) ? "lost" : "goes on");
        doc_free(d);
        asked_none();
    }
    wanted = NULL;
    for (int i = 0; i < 4; i++) { // the first or the second picture has the number of another one
        miscount = i & 1 ? 1 : 2, spoil = i / 2;
        DocOptions o = options();
        Doc *d = doc_html(letter, sizeof letter - 1, &o);
        doc_layout(d, 500, 1);
        CHECK(spoil < 0 && doc_lost(d), "a picture out of turn: %d", spoil);
        doc_free(d);
        asked_none();
    }
    miscount = 0, here_forge = NULL;
    CHECK(!here_open_boxes, "%d boxes are left", here_open_boxes);
    doc_box_test(NULL);
}
static void in_time(void) { // answers that take their time, and who shares a box
    doc_box_test(&box_here);
    DocOptions o = options();
    DocBox *b = doc_box_new();
    CHECK(!here_open_boxes, "a box before there is a letter");
    o.box = b;
    Doc *a = doc_html(letter, sizeof letter - 1, &o), *c = doc_text("plain words", 11, false, &o);
    o.box = NULL;
    Doc *other = doc_html(letter, sizeof letter - 1, &o);
    CHECK(here_open_boxes == 2, "%d boxes for two conversations", here_open_boxes);
    doc_layout(a, 600, 1), doc_layout(c, 600, 1), doc_layout(other, 600, 1);
    draw(a, 0), draw(c, 0);
    int said = here_said;
    Rect r;
    DocHit h;
    for (int i = 0; i < 100; i++) { doc_layout(a, 600, 1); draw(a, (float)(i % 20)); doc_hit(a, 90, 30, &h); doc_link_place(a, 1, &r); doc_link(a, 0, &h); doc_has_quote(a); doc_has_selection(a); doc_find_goto(c, 0, &r); }
    CHECK(here_said - said <= 3, "%d answers for frames in which nothing happened", here_said - said);
    doc_free(c);
    CHECK(here_open_boxes == 2 && !doc_lost(a), "the other letter stays");
    doc_box_patient(false);
    here_late = 40;
    doc_select_start(a, 5, 20, 1), doc_select_to(a, 200, 20);
    double t = calm_s();
    draw(a, 0);
    t = calm_s() - t;
    CHECK(t < (SLOW ? 1 : .2), "a frame waited %.0f ms for a selection", t * 1e3);
    CHECK(!doc_lost(a), "late is not lost");
    here_late = 0;
    doc_box_patient(true);
    draw(a, 0);
    CHECK(doc_has_selection(a), "it came");
    doc_box_free(b);
    CHECK(doc_lost(a) && !doc_lost_by(a) && !doc_lost(other) && here_open_boxes == 1, "the conversation is over");
    everything(a);
    doc_free(a), doc_free(other);
    CHECK(!here_open_boxes, "%d boxes are left", here_open_boxes);
    doc_box_test(NULL);
}

// ── Real boxes, and their end ───────────────────────────────────
static bool living(int pid) { // a child of ours
    char path[64], line[256], how = 0;
    int of = 0;
    snprintf(path, sizeof path, "/proc/%d/stat", pid);
    FILE *f = fopen(path, "r");
    if (!f) return false;
    const char *p = fgets(line, sizeof line, f) ? strrchr(line, ')') : NULL;
    fclose(f);
    return p && sscanf(p + 1, " %c %d", &how, &of) == 2 && of == getpid() && how != 'Z';
}
static int boxes(int sig) { // to our children that live: all of them are boxes
    int all[64], n = 0;
    DIR *d = opendir("/proc");
    for (struct dirent *e; d && (e = readdir(d));) { int pid = atoi(e->d_name); if (pid > 0 && n < COUNT(all) && living(pid)) all[n++] = pid, kill(pid, sig); }
    if (d) closedir(d);
    // Until these are gone: one that dies while a letter is handed to it takes that along. Not until there is none, for a new one may have been laid ready meanwhile
    for (int i = 0; sig == SIGKILL && i < n; i++) CHECK(HAPPENS(!living(all[i])), "a box does not end");
    return n;
}
static void ends(void) {
    DocOptions o = options();
    // What the engine writes into a copy the program takes: a picture that may not go along is left out, and the letter stays (409)
    static const char odd[] = "a<img src='data:image/svg+xml,x'><img src=' https://a.example/p.png'><img src='file:///x'><img src='//a.example/q.png'>b";
    Doc *copied = doc_html(odd, sizeof odd - 1, &o);
    Buf words = {0};
    doc_layout(copied, 600, 1), doc_select_all(copied);
    doc_selection_html(copied, &words), doc_selection_clip(copied, &words);
    CHECK(words.n && !doc_lost(copied) && !strstr(words.p, "svg") && strstr(words.p, "https://a.example/q.png"), "copied: %s", words.p ? words.p : "");
    doc_free(copied), buf_free(&words);
    // Its pixels are not in the box: whoever reads them there falls over the edge
    static const char seen[] = "<p>one <img src=cid:large width=300 height=200> two</p><div style='background:url(cid:large);height:90px'>three</div>";
    Doc *l = doc_html(seen, sizeof seen - 1, &o);
    CHECK(doc_layout(l, 600, 1) > 280 && !doc_lost(l), "a letter with a large picture");
    draw(l, 0);
    CHECK(!doc_lost(l), "and drawn");
    doc_free(l);
    // Killed while it had nothing to do: nobody's fault, and a new letter is read at once
    Doc *d = doc_html(letter, sizeof letter - 1, &o);
    CHECK(doc_layout(d, 600, 1) > 40, "it is there");
    draw(d, 0);
    news = 0;
    CHECK(boxes(SIGKILL) >= 1, "a letter without a process of its own");
    COMES(news); // by the clock, not by turns: a turn is short when there is something to look at
    CHECK(news == 1 && doc_lost(d) && !doc_lost_by(d), "the news of its end: %d, %s", news, !doc_lost(d) ? "not lost" : doc_lost_by(d) ? "and it is blamed" : "fine");
    everything(d);
    doc_free(d);
    d = doc_html(letter, sizeof letter - 1, &o);
    CHECK(doc_layout(d, 600, 1) > 40 && !doc_lost(d), "the next letter");
    doc_free(d);
    // Killed with a letter in its hands
    for (int i = 0; i < (SLOW ? 3 : 12); i++) {
        o.box = doc_box_new();
        Doc *one = doc_html(letter, sizeof letter - 1, &o), *two;
        doc_layout(one, 600, 1), draw(one, 0);
        boxes(SIGSTOP);
        two = doc_html(letter, sizeof letter - 1, &o);
        boxes(SIGKILL);
        doc_layout(two, 600, 1);
        CHECK(doc_lost(one) && doc_lost(two) && doc_lost_by(two) && !doc_lost_by(one), "whose fault it is");
        everything(one), everything(two);
        DocBox *b = o.box;
        o.box = NULL;
        if (i & 1) doc_box_free(b);
        doc_free(one), doc_free(two);
        if (!(i & 1)) doc_box_free(b);
    }
    d = doc_html(letter, sizeof letter - 1, &o);
    CHECK(doc_layout(d, 600, 1) > 40, "after all of it");
    doc_free(d);
    asked_none();
}

// ── A box that only asks ────────────────────────────────────────
static int asks;
static void *ask_open(void) { return &asks; }
static bool ask_send(void *box, const void *head, size_t hn, const void *p, size_t n) { (void)box, (void)head, (void)hn, (void)p, (void)n; return true; }
static int ask_receive(void *box, Buf *out, double seconds) { // for the same picture, again and again
    (void)box, (void)seconds;
    Wire w = wire_to(out);
    int id = 1, none = 0, n = 5;
    u8 back = BACK_ASK;
    bool fresh = !asks++;
    const char *url = "cid:7";
    w_u8(&w, &back, 9), w_int(&w, &id, 0, 9), w_int(&w, &none, 0, 9), w_int(&w, &none, 0, 9), w_yes(&w, &fresh);
    if (fresh) w_text(&w, &url, &n, 9);
    return 1;
}
static void ask_close(void *box) { (void)box; }
static void questions(void) {
    doc_box_patient(false);
    sleep(1);
    doc_box_test(&(BoxCalls){.open = ask_open, .send = ask_send, .receive = ask_receive, .close = ask_close});
    DocOptions o = options();
    Doc *d = doc_html(letter, sizeof letter - 1, &o);
    double t = now_s(), calm = calm_s(), longest = 0;
    while (!doc_lost(d) && now_s() - t < STEADY) { double u = calm_s(); doc_layout(d, 600, 1); longest = MAX(longest, calm_s() - u); usleep(5000); }
    t = now_s() - t, calm = calm_s() - calm;
    CHECK(asks > 10 && t > 7 && calm < 10 && longest < .2, "%d questions, %.1f s, one call up to %.0f ms", asks, t, longest * 1e3);
    doc_free(d);
    asked_none();
    doc_box_test(NULL);
    doc_box_patient(true);
}

// ── A box that takes its time ───────────────────────────────────
static void painted_to(Doc *d, u32 *px) {
    IRect dmg[8];
    Target *t = target_new();
    draw(d, 0);
    dl_render(dl, t, px, 800, 600, 800, dmg, COUNT(dmg));
    target_free(t);
}
static u64 painted(Doc *d) {
    static u32 px[800 * 600];
    painted_to(d, px);
    return hash_bytes(px, sizeof px, 1);
}
static bool until_news(void) { int n = news; return COMES(news != n); }
static void slowly(void) {
    doc_box_patient(false);
    DocOptions o = options();
    double hold = SLOW ? 1.5 : .15, t; // a tenth of a second, and room for the test itself
    sleep(1);
    boxes(SIGCONT);
    // The first opening: nothing yet, then all of it
    Doc *d = doc_html(letter, sizeof letter - 1, &o);
    Doc *e = doc_html(letter, sizeof letter - 1, &o); // to know what is right
    doc_box_patient(true);
    float h = doc_layout(e, 600, 1), h3 = doc_layout(e, 300, 1);
    doc_layout(e, 600, 1);
    draw(e, 0);
    u64 right = painted(e);
    doc_box_patient(false);
    boxes(SIGSTOP);
    t = calm_s();
    CHECK(!doc_layout(d, 600, 1) && doc_waits(d) && !doc_lost(d), "a letter that is still being read has no height");
    for (int i = 0; i < 50; i++) { DocHit k; doc_layout(d, 600, 1), draw(d, 0), doc_blocked_images(d), doc_hit(d, 90, 30, &k), doc_designed(d), doc_deceptive(d, &k), doc_find(d, "the"); }
    t = calm_s() - t;
    CHECK(t < hold, "50 frames stood still for %.0f ms", t * 1e3);
    boxes(SIGCONT);
    news = 0;
    CHECK(until_news(), "no news");
    CHECK(doc_layout(d, 600, 1) == h, "%g high, then %g", (double)h, (double)doc_layout(d, 600, 1));
    for (int i = 0; i < 20; i++) { draw(d, 0); if (!doc_waits(d)) break; until_news(); }
    CHECK(!doc_waits(d) && painted(d) == right, "and painted as it should be");
    // Many answers side by side, each of them late: they do not wait for each other for ever
    doc_select_all(d);
    Buf want[3] = {0}, got[3] = {0};
    doc_box_patient(true);
    doc_select_all(e), doc_selection_text(e, &want[0]), doc_selection_clip(e, &want[1]), doc_plain(e, &want[2]);
    int all_found = doc_find(e, "the");
    doc_box_patient(false);
    CHECK(want[0].n && want[1].n && want[2].n, "something to copy");
    int rounds = 0, found = 0, lies_ = 0;
    DocHit lie = {0};
    for (bool all = false; !all && rounds < 40; rounds++) {
        boxes(SIGSTOP);
        for (int i = 0; i < 3; i++) got[i].n = 0;
        doc_selection_text(d, &got[0]), doc_selection_clip(d, &got[1]), doc_plain(d, &got[2]);
        lies_ = doc_deceptive(d, &lie), found = doc_find(d, "the"), doc_paints_page(d);
        all = !doc_waits(d);
        boxes(SIGCONT);
        if (!all) until_news();
    }
    CHECK(rounds > 3 && rounds < 40, "%d rounds for six answers", rounds);
    for (int i = 0; i < 3; i++) { CHECK(same_words(&got[i], &want[i]), "words %d that came late: %zu bytes, not %zu", i, got[i].n, want[i].n); buf_free(&got[i]), buf_free(&want[i]); }
    CHECK(found && found == all_found && !lies_, "found %d, lies %d", found, lies_);
    doc_select_clear(d);
    doc_find(d, "");
    CHECK(COMES(painted(d) == right), "as before");
    // Another width: the one before is shown until the new one is there
    boxes(SIGSTOP);
    CHECK(doc_layout(d, 300, 1) == h && doc_waits(d), "the old height");
    DocHit k;
    CHECK(painted(d) == right, "the old picture");
    CHECK(doc_hit(d, 90, 20, &k) && !strcmp(k.href, "https://a.example/one?x=1&y=2"), "and what is under the pointer");
    doc_images_changed(d); // while it is at it
    asked_none();
    CHECK(painted(d) == right && asked.n > 0, "the pictures of the old one are asked for again: they may be gone");
    CHECK(doc_layout(d, 600, 1) == h, "and back");
    boxes(SIGCONT);
    for (int i = 0; i < 20 && (doc_layout(d, 300, 1) != h3 || doc_waits(d)); i++) until_news();
    CHECK(doc_layout(d, 300, 1) == h3 && doc_width(d) == 300, "the new one: %g high, not %g", (double)doc_layout(d, 300, 1), (double)h3);
    draw(d, 0);
    CHECK(!doc_lost(d), "slow is not lost");
    doc_free(e);
    // Another theme: the old colours stay on their old ground until the new ones are there
    static u32 dark[800 * 600], now[800 * 600];
    for (int i = 0; i < 20; i++) { doc_layout(d, 300, 1), draw(d, 0); if (!doc_waits(d)) break; until_news(); }
    painted_to(d, dark);
    DocOptions day = options();
    day.dark = false, day.sheet = 0xFFFFFFFF, day.text = 0xFF17202C, day.link = 0xFF1C5C9E;
    boxes(SIGSTOP);
    doc_set_options(d, &day);
    doc_layout(d, 300, 1);
    painted_to(d, now);
    CHECK(doc_waits(d) && now[300 * 800 + 700] == 0xFF263445, "the ground of the old theme, not %08x", now[300 * 800 + 700]);
    int off = 0;
    for (int i = 0; i < 800 * 600; i++) off += now[i] != dark[i] && dark[i] >> 24 == 0xFF; // where the letter is painted it is as before
    CHECK(!off, "%d pixels of the old picture differ", off);
    boxes(SIGCONT);
    for (int i = 0; i < 20; i++) { doc_layout(d, 300, 1), draw(d, 0); if (!doc_waits(d)) break; until_news(); }
    painted_to(d, now);
    CHECK(!doc_waits(d) && now[300 * 800 + 700] != 0xFF263445, "the old ground is still there");
    // It hangs: ended by the clock, although nobody asks any more
    boxes(SIGSTOP);
    double from = now_s(), calm = calm_s();
    doc_layout(d, 500, 1);
    t = calm_s() - calm;
    CHECK(t < hold && !doc_lost(d), "a box that hangs held the window for %.0f ms", t * 1e3);
    if (!SLOW) {
        news = 0;
        CHECK(until_news() && doc_lost(d) && doc_lost_by(d), "nobody was told");
        from = now_s() - from, calm = calm_s() - calm;
        CHECK(from > 7 && calm < 10, "it was ended after %.1f s", from);
    }
    doc_free(d);
    // Some HTML on its own, for the interface
    Buf b = {0};
    t = calm_s();
    bool ok = html_to_text("<b>x</b>", 8, &b); // perhaps in one that waited and was stopped with the others
    t = calm_s() - t;
    CHECK((ok ? b.n == 1 : !b.n) && t < (SLOW ? 5 : .6), "words of a box that hangs: %.0f ms", t * 1e3);
    buf_free(&b);
    boxes(SIGCONT);
    asked_none();
    doc_box_patient(true);
}

// Pictures that are still coming (459): their place is kept free as soon as their size is known, or their first bytes tell it
static int stage_; // 0: nothing is known; 1: the size; 2: the first bytes; 3: the picture
static int began;
static Buf png_;
static Image *wide;
static const Image *comes(const char *url, bool *pending, bool *blocked, void *user) {
    (void)url, (void)blocked, (void)user;
    *pending = stage_ < 3;
    return stage_ < 3 ? NULL : wide;
}
static void begins(const char *url, DocBegin *b, void *user) {
    (void)url, (void)user;
    began++;
    if (stage_ == 1) b->w = wide->w, b->h = wide->h;
    if (stage_ == 2) b->p = png_.p, b->n = 60, b->most = 2600;
}
static float after(Doc *d) { // where the words behind the pictures stand
    Rect r = {0};
    doc_layout(d, 600, 1);
    CHECK(doc_link_place(d, 0, &r), "the link is gone");
    return r.x + r.y;
}
static void places_kept(void) {
    wide = image_new(1200, 480);
    png_encode(wide->px, 1200, 480, 1200, &png_);
    static const char *const T[] = {
        "<img src='cid:a' width=500 alt='The kiln'><p><a href='https://a.example/'>below</a>", "<img src='cid:a' style='width:100%'><p><a href='https://a.example/'>below</a>",
        "<table width=600><tr><td><img src='cid:a' width=200><td><img src='cid:b' width=200></table><a href='https://a.example/'>below</a>",
        "<img src='cid:a'><p><a href='https://a.example/'>below</a>", "<img src='cid:a' height=48> <a href='https://a.example/'>beside</a>", "<img src='cid:a' style='max-width:300px'><br><a href='https://a.example/'>below</a>"};
    for (int i = 0; i < COUNT(T); i++) for (int k = 0; k < 3; k++) {
        DocOptions o = options();
        o.image = comes, o.begin = begins;
        stage_ = k, began = 0;
        Doc *d = doc_html(T[i], strlen(T[i]), &o);
        float before = after(d);
        draw(d, 0);
        CHECK(k != 2 || began == (i == 2 ? 2 : 1), "asked %d times", began);
        doc_images_changed(d);
        if (k) stage_ = 1; // a change while it is still coming
        CHECK(after(d) == before, "letter %d: another layout moves it", i);
        doc_images_changed(d);
        stage_ = 3;
        float there = after(d);
        draw(d, 0);
        CHECK(!k == (before != there), "letter %d, step %d: from %g to %g", i, k, (double)before, (double)there);
        doc_free(d);
    }
    // A broken one does not stand there for ever; bytes that are no picture tell nothing
    DocOptions o = options();
    o.image = comes, o.begin = begins;
    memset(png_.p, 'x', 60);
    stage_ = 0;
    Doc *d = doc_html(T[0], strlen(T[0]), &o);
    float unknown = after(d);
    doc_free(d);
    stage_ = 2;
    d = doc_html(T[0], strlen(T[0]), &o);
    CHECK(after(d) == unknown, "a size out of nothing");
    doc_free(d);
    buf_free(&png_);
    image_free(wide);
}

static void as_it_is(void) { // the source of a letter, a table in a file: no line is joined, folded or left out (1045)
    static const char file[] = "\nDate: Thu, 31 Dec 2026 07:06:18 +0400 (a comment that goes on for so long)\nAuthentication-Results: in.post.example; spf=pass <b>&amp;\n> a sign, and no quotation\n\n\n\n\n  indented\n-- \nend";
    DocOptions o = options();
    Doc *d = doc_lines(file, sizeof file - 1, &o);
    doc_layout(d, 1400, 1);
    Buf got = {0};
    doc_select_all(d);
    doc_selection_text(d, &got);
    buf_str(&got, "");
    CHECK(str_eq(got.p, file) || str_eq(got.p, file + 1), "a file is shown as\n%s", got.p);
    CHECK(!doc_has_quote(d), "it is folded");
    buf_free(&got);
    doc_free(d);
}
int main(int argc, char **argv) {
    if (argc > 1) state = strtoull(argv[1], NULL, 0) | 1;
    font_init();
    loop_init();
    box_warm();
    doc_box_patient(true); // as much in a second as nobody sees in a day
    dl = dl_new();
    dot = image_new(20, 10);
    large = image_new(3000, 2000);
    checker();
    quoted();
    static const char *const odd[] = { // what the engine writes and the program would refuse: found by tests/letter/fuzz.sh html
        "<a href='https://a.example/' style='color:#fff;border:1px solid #e@4572e;padding:3px'>x</a>", "<p style='border-binding:1px;margin-behavior:2px;color:red'>x"};
    for (int i = 0; i < COUNT(odd); i++) compare("an odd letter", odd[i], strlen(odd[i]), false);
    static const char far_[] = "x 日日日日日日日日日日日日日日日日日日日日日日日日@example.com \u05D0\n"; // the name before the @ is cut at 64 bytes: in the middle of a character
    compare("a long name", far_, sizeof far_ - 1, true);
    int n = each_letter("tests/html");
    CHECK(n > 15, "only %d letters", n);
    each_letter("tests/html/real");
    asked_none();
    lies(SLOW ? 300 : 3000);
    as_it_is();
    in_time();
    places_kept();
    if (!SLOW) questions();
    slowly();
    ends();
    vec_free(&asked);
    dl_free(dl);
    image_free(dot), image_free(large);
    printf("%d passed, %d failed\n", passed, failed);
    return failed > 0;
}
