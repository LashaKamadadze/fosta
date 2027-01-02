// uses: base/base.c base/loop.c draw/*.c font/*.c html/*.c sys/box.c sys/box_lock.c
// The letter engine: tree, cascade, layout of tables, quotes, links, selection, sanitising.
//   test_html            checks
//   test_html bench      times for a letter of 1 MB
//   test_html fuzz SECONDS [seed]   mutates the letters in tests/html and everything the API does with them
#include "html/internal.h"
#include "steady.h"
#include <dirent.h>
#include <math.h>
#include <unistd.h>

static int failed, passed;
#define CHECK(c, ...) do { if (c) passed++; else { failed++; printf("FAILED %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); puts(""); } } while (0)

static int asked;
static char last_url[600];
static Image *square; // what every picture shows
static const Image *image(const char *url, bool *pending, bool *blocked, void *user) {
    (void)user;
    asked++;
    snprintf(last_url, sizeof last_url, "%s", url);
    if (str_starts(url, "http")) *blocked = true;
    else if (str_starts(url, "cid:late")) *pending = true;
    else return square;
    return NULL;
}
static DocOptions options(bool dark) {
    return (DocOptions){.image = image, .dark = dark, .body = {.size = 15, .weight = 400, .family = FAM_UI}, .clean_links = true,
                        .text = dark ? 0xFFEDF1F5 : 0xFF17202C, .link = dark ? 0xFF7FB2EE : 0xFF1C5C9E, .quote = 0xFF7FB2EE, .sheet = dark ? 0xFF263445 : 0xFFFFFFFF,
                        .select = 0x667FB2EE, .find = 0xFFFFCB2E};
}
static Page *html(const char *s, float width) {
    DocOptions o = options(false);
    Page *d = page_html(s, strlen(s), &o);
    page_layout(d, width, 1);
    return d;
}

// ── Tree ────────────────────────────────────────────────────────
static void dump(const Node *n, Buf *out) {
    for (const Node *c = n->first; c; c = c->next) {
        if (c->tag == T_TEXT) { buf_str(out, c->text); continue; }
        buf_fmt(out, "<%s>", tag_name(c));
        dump(c, out);
        if (!(tag_flags(c->tag) & TF_V)) buf_fmt(out, "</%s>", tag_name(c));
    }
}
static void tree(const char *in, const char *want) {
    Arena mem = {0};
    Tree t;
    Buf b = {0};
    parse_html(&t, &mem, in, strlen(in));
    dump(t.body, &b);
    CHECK(str_eq(b.p, want), "tree of %s\n   is   %s\n   want %s", in, b.p ? b.p : "", want);
    buf_free(&b);
    vec_free(&t.sheets);
    arena_free(&mem);
}
static void test_tree(void) { // checked against document.body.innerHTML in Chromium by tests/tools/html_verify.py
    tree("<p>a<p>b", "<p>a</p><p>b</p>");
    tree("<ul><li>a<li>b<ul><li>c</ul><li>d</ul>", "<ul><li>a</li><li>b<ul><li>c</li></ul></li><li>d</li></ul>");
    tree("<b>a<i>b</b>c</i>d", "<b>a<i>b</i></b><i>c</i>d");
    tree("<b><p>a</b>b</p>", "<b></b><p><b>a</b>b</p>");
    tree("<a>x<div>y</a>z</div>", "<a>x</a><div><a>y</a>z</div>");
    tree("<table><tr><td>a<td>b<tr><td>c</table>d", "<table><tbody><tr><td>a</td><td>b</td></tr><tr><td>c</td></tr></tbody></table>d");
    tree("<table>x<tr><td>a</td></tr></table>", "x<table><tbody><tr><td>a</td></tr></tbody></table>");
    tree("<table><td>a<table><td>b</table>c</table>", "<table><tbody><tr><td>a<table><tbody><tr><td>b</td></tr></tbody></table>c</td></tr></tbody></table>");
    tree("<dl><dt>a<dd>b<dt>c</dl>", "<dl><dt>a</dt><dd>b</dd><dt>c</dt></dl>");
    tree("a</p>b", "a<p></p>b");
    tree("<a href=1>x<a href=2>y", "<a>x</a><a>y</a>");
    tree("<font><p>a<p>b</font>c", "<font><p>a</p></font><p><font>b</font>c</p>");
    tree("a<!-- b -->c<!-->d<![if x]>e<?xml f?>g</>h", "acdegh");
    tree("<!--[if mso]><p>no</p><![endif]--><!--[if !mso]><!--><i>yes</i><!--<![endif]-->", "<i>yes</i>");
    tree("a<script>if (a < b) document.write('</p>')</script>b<style>x{}</style>c", "abc");
    tree("a < b <3 &amp;&lt;&nbsp;&copy&eacute;&#8364;&#x41;&#150;&bogus;", "a < b <3 &< ©é€A–&bogus;");
    tree("<h1>a<h2>b</h2>", "<h1>a</h1><h2>b</h2>");
    tree("<td>a</td>", "a");
    tree("<svg><title>no</title><text>no</text></svg>yes", "yes");
    tree("<pre>\na\n</pre>", "<pre>a\n</pre>");
    tree("<div>a</span>b</div>c", "<div>ab</div>c");
    Buf deep = {0};
    for (int i = 0; i < 100000; i++) buf_str(&deep, "<div><b>");
    Page *d = html(deep.p, 400);
    CHECK(d->out_h >= 0, "deep nesting");
    page_free(d);
    buf_free(&deep);
}

// ── Cascade ─────────────────────────────────────────────────────
static const Node *by_id(const Page *d, const char *id) {
    for (Node *n = d->tree.html; n; n = node_next(n, d->tree.html)) if (str_eq(attr_get(n, A_id), id)) return n;
    return NULL;
}
static void color_is(const char *css, const char *body, Color want) {
    Buf b = {0};
    buf_fmt(&b, "<style>%s</style>%s", css, body);
    Page *d = html(b.p, 500);
    const Node *n = by_id(d, "x");
    CHECK(n && n->st->color == want, "%s %s: color %08X, want %08X", css, body, n ? n->st->color : 0, want);
    page_free(d);
    buf_free(&b);
}
static void test_cascade(void) {
    const Color R = 0xFFFF0000, G = 0xFF008000, B = 0xFF0000FF;
    color_is("p{color:red}", "<p id=x>", R);
    color_is("p{color:red}.a{color:green}", "<p id=x class='b a'>", G);
    color_is("#x{color:blue}.a{color:green}p{color:red}", "<p id=x class=a>", B);
    color_is("#x{color:blue}", "<p id=x style='color:green'>", G);
    color_is("p{color:blue!important}", "<p id=x style='color:green'>", B);
    color_is("p{color:blue ! important}", "<p id=x style='color:green!important'>", G);
    color_is("div p{color:red}div>p{color:green}", "<div><p id=x>", G);
    color_is("div>p{color:red}p{color:green}", "<div><span><p id=x>", G);
    color_is("p{color:red}", "<font color=green><b id=x>", G);
    color_is("a[href^='http']{color:green}", "<a id=x href='http://a.example'>", G);
    color_is("td:nth-child(2n+1){color:red}td:nth-child(even){color:blue}", "<table><tr><td>a<td id=x>b", B);
    color_is("td:first-child{color:red}td:last-child{color:green}", "<table><tr><td>a<td id=x>b", G);
    color_is("p:hover{color:red}p{color:green}", "<p id=x>", G);
    color_is("p::before{color:red}p,h1{color:green}", "<p id=x>", G);
    color_is("p:not(.a){color:green}", "<p id=x>", G);
    color_is("b+i{color:green}", "<b>a</b><i id=x>", G);
    color_is("@media (max-width:600px){p{color:green}}@media (min-width:601px){p{color:red}}", "<p id=x>", G);
    color_is("@media screen and (min-width:600px){p{color:red}}p{color:rgb(0 128 0)}", "<p id=x>", G);
    color_is("@media print{p{color:red}}@media only screen{p{color:green}}", "<p id=x>", G);
    color_is("@media (width<=500px){p{color:green}}", "<p id=x>", G);
    color_is("@media (prefers-color-scheme:dark){p{color:red}}p{color:hsl(120,100%,25.1%)}", "<p id=x>", G);
    color_is("@font-face{src:url(x)}/* } */p{color:green}", "<p id=x>", G);
    color_is("p{color:green;color:nonsense}", "<p id=x>", G);
    color_is(":root{--c:green}p{color:var(--c)}", "<p id=x>", G);
    color_is("p{color:var(--none, blue)}", "<p id=x>", B);
    color_is("p{color:red} broken { {} } p{color:green}", "<p id=x>", G);
    color_is("<!-- p{color:green} -->", "<p id=x>", G);
    Color c;
    CHECK(css_color("#0f08", 5, &c) && c == 0x8800FF00, "#rgba");
    CHECK(css_color("rgba(255,0,0,.5)", 16, &c) && c == 0x80FF0000, "rgba %08X", c);
    CHECK(css_color("RebeccaPurple", 13, &c) && c == 0xFF663399, "name");
    CHECK(css_color("oklch(0.62796 0.25768 29.2339)", 30, &c) && abs((int)(c >> 16 & 255) - 255) < 2 && (c & 255) < 3, "oklch %08X", c);
    CHECK(!css_color("bl", 2, &c) && !css_color("ue 0000ff brow", 14, &c), "no colour");
    Page *d = html("<div id=a style='width:calc(50% - 20px);padding:0 10px'><div id=b style='width:10em;font-size:20px'></div></div><div id=c style='max-width:min(100%,300px)'>", 500);
    CHECK(by_id(d, "a")->st->width.pct == 50 && by_id(d, "a")->st->width.px == -20, "calc");
    CHECK(by_id(d, "b")->st->width.px == 200, "em");
    CHECK(by_id(d, "c")->st->max_w.px == 300, "min()");
    page_free(d);
}

// ── Layout ──────────────────────────────────────────────────────
static const Box *find_box(const Box *b, const char *id, float *x, float *y) {
    if (b->node && str_eq(attr_get(b->node, A_id), id)) { *x += b->x, *y += b->y; return b; }
    if (b->kind == BX_LINES) {
        for (int i = 0; i < b->lines->items.n; i++) if (b->lines->items.v[i].kind >= IT_ATOM && b->lines->items.v[i].kind <= IT_FLOAT) {
            const Box *f = find_box(b->lines->items.v[i].box, id, x, y);
            if (f) { *x += b->x, *y += b->y; return f; }
        }
        return NULL;
    }
    if (b->kind == BX_IMAGE) return NULL;
    for (const Box *c = b->first; c; c = c->next) {
        const Box *f = find_box(c, id, x, y);
        if (f) { *x += b->x, *y += b->y + b->drop; return f; }
    }
    return NULL;
}
static void box_is(const char *s, float width, const char *id, float x, float y, float w, float h) { // -1: any
    Page *d = html(s, width);
    float bx = 0, by = 0;
    const Box *b = find_box(d->root, id, &bx, &by);
    CHECK(b, "no box %s in %s", id, s);
    if (b) CHECK((x < 0 || fabsf(bx - x) < 0.6f) && (y < 0 || fabsf(by - y) < 0.6f) && (w < 0 || fabsf(b->w - w) < 0.6f) && (h < 0 || fabsf(b->h - h) < 0.6f),
                 "%s of %s: %.1f %.1f %.1f %.1f, want %.0f %.0f %.0f %.0f", id, s, bx, by, b->w, b->h, x, y, w, h);
    page_free(d);
}
// Places checked against getBoundingClientRect in Chromium by tests/tools/html_verify.py
#define D(w, h) "<div style='width:" #w "px;height:" #h "px'></div>"
static void test_layout(void) {
    const char *t = "<!DOCTYPE html><table cellspacing=0 cellpadding=0 width=600><tr><td id=a width=100>" D(10, 10) "<td id=b>" D(10, 10) "<td id=c width='25%'>" D(10, 10) "</table>";
    box_is(t, 800, "a", 0, 0, 100, 10);
    box_is(t, 800, "b", 100, 0, 350, 10);
    box_is(t, 800, "c", 450, 0, 150, 10);
    t = "<!DOCTYPE html><table cellspacing=10 cellpadding=5><tr><td id=a rowspan=2>" D(20, 100) "<td id=b colspan=2>" D(100, 20) "<tr><td id=c>" D(30, 20) "<td id=d>" D(30, 20) "</table>";
    box_is(t, 800, "a", 10, 10, 30, 110);
    box_is(t, 800, "b", 50, 10, 110, 50);
    box_is(t, 800, "c", 50, 70, 50, 50);
    box_is(t, 800, "d", 110, 70, 50, 50);
    t = "<!DOCTYPE html><table id=t cellspacing=0 cellpadding=0 width=100% style='table-layout:fixed'><tr><td id=a style='width:100px'><div style='width:300px;height:5px'></div><td id=b>x</table>";
    box_is(t, 400, "t", 0, 0, 400, -1);
    box_is(t, 400, "a", 0, 0, 100, -1);
    box_is(t, 400, "b", 100, 0, 300, -1);
    t = "<!DOCTYPE html><table cellspacing=0 cellpadding=0><tr><td><table id=n width=100% cellspacing=0 cellpadding=0><tr><td>" D(50, 5) "</table><tr><td>" D(200, 5) "</table>";
    box_is(t, 800, "n", 0, 0, 200, 5);
    t = "<!DOCTYPE html><table align=center width=300 cellspacing=0><tr><td id=a height=80 valign=bottom style='padding:0'><div id=i style='width:10px;height:10px'></div></table>";
    box_is(t, 600, "i", 150, 70, 10, 10);
    box_is("<!DOCTYPE html><div id=a style='margin:20px 0;height:10px'></div><div id=b style='margin:30px 0;height:10px'></div>", 300, "b", 0, 60, 300, 10);
    box_is("<!DOCTYPE html><div style='margin-top:10px'><div id=b style='margin-top:30px;height:10px'></div></div>", 300, "b", 0, 30, 300, 10);
    box_is("<!DOCTYPE html><div style='height:5px;margin-bottom:10px'></div><div style='margin:15px 0'></div><div id=b style='height:5px'></div>", 300, "b", 0, 20, 300, 5);
    box_is("<!DOCTYPE html><div id=a style='width:100px;padding:10px;border:5px solid'></div>", 300, "a", 0, 0, 130, 30);
    box_is("<!DOCTYPE html><div id=a style='width:100px;padding:10px;border:5px solid;box-sizing:border-box'></div>", 300, "a", 0, 0, 100, 30);
    box_is("<!DOCTYPE html><div id=a style='width:50%;max-width:100px;margin:0 auto;height:1px'></div>", 300, "a", 100, 0, 100, 1);
    box_is("<!DOCTYPE html><div style='float:left;width:100px;height:50px'></div><div id=a style='float:left;width:250px;height:10px'></div>", 300, "a", 0, 50, 250, 10);
    box_is("<!DOCTYPE html><div style='float:right;width:100px;height:50px'></div><div id=a style='overflow:hidden;height:10px'></div>", 300, "a", 0, 0, 200, 10);
    box_is("<!DOCTYPE html><div style='float:left;width:100px;height:50px'></div><div id=a style='clear:both;height:10px'></div>", 300, "a", 0, 50, 300, 10);
    t = "<!DOCTYPE html><div style='display:flex;gap:10px;width:400px'><div id=a style='flex:1;height:20px'></div><div id=b style='flex:2'></div><div id=c style='width:60px'></div></div>";
    box_is(t, 800, "a", 0, 0, 320 / 3.f, 20);
    box_is(t, 800, "b", 320 / 3.f + 10, 0, 640 / 3.f, 20);
    box_is(t, 800, "c", 340, 0, 60, 20);
    box_is("<!DOCTYPE html><center><table id=a width=100 cellspacing=0><tr><td>x</table></center>", 300, "a", 100, 0, 100, -1);
    box_is("<!DOCTYPE html><div style='text-align:right'><img id=a src='cid:x' width=50 height=20></div>", 300, "a", 250, -1, 50, 20);
    // Not as in a browser: a picture is never wider than the view
    box_is("<img id=a src='cid:x' width=900 height=300>", 300, "a", 0, 0, 300, 100);
    Page *d = html("<div style='white-space:nowrap'>aaaa bbbb cccc dddd eeee ffff</div>", 100);
    CHECK(page_width(d) > 100, "a line that may not break makes the letter wide: %.0f", page_width(d));
    page_free(d);
    d = html("<p>aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa</p>", 100);
    CHECK(page_width(d) <= 100, "a long word breaks: %.0f", page_width(d));
    float h = d->out_h;
    page_layout(d, 300, 1);
    CHECK(d->out_h < h, "wider is lower");
    page_layout(d, 100, 1);
    CHECK(d->out_h == h, "and back: %.1f %.1f", d->out_h, h);
    page_free(d);
    // Whatever a wider or narrower layout left behind must not show
    DIR *dir = opendir("tests/html");
    for (struct dirent *e; dir && (e = readdir(dir));) {
        char path[600];
        snprintf(path, sizeof path, "tests/html/%s", e->d_name);
        Buf b = {0};
        if (!str_ends(path, ".html") || !read_file(path, &b)) continue;
        DocOptions o = options(true);
        Page *one = page_html(b.p, b.n, &o), *two = page_html(b.p, b.n, &o);
        page_layout(one, 1000, 1); page_layout(one, 380, 1); page_layout(one, 700, 1);
        page_layout(two, 700, 1);
        CHECK(one->out_h == two->out_h && page_width(one) == page_width(two), "%s: resized %.1f x %.1f, fresh %.1f x %.1f", e->d_name, page_width(one), one->out_h, page_width(two), two->out_h);
        page_free(one);
        page_free(two);
        buf_free(&b);
    }
    CHECK(dir, "tests/html is missing: run from the top of the tree");
    if (dir) closedir(dir);
}

// ── Dark ────────────────────────────────────────────────────────
static void test_dark(void) {
    DocOptions o = options(true);
    const char *s = "<body bgcolor=white><table><tr><td id=a bgcolor='#ffffff' style='color:#333'>x<td id=b bgcolor='#002244' style='color:#fff'>y<td id=c bgcolor='#eeeeee' style='color:#777'>z"
                    "<td id=d>plain<td id=e bgcolor='#ffcc00'>on yellow</table>";
    Page *d = page_html(s, strlen(s), &o);
    page_layout(d, 500, 1);
    const Style *a = by_id(d, "a")->st, *b = by_id(d, "b")->st, *c = by_id(d, "c")->st, *p = by_id(d, "d")->st, *e = by_id(d, "e")->st;
    CHECK(a->bg == o.sheet, "white becomes the sheet: %08X", a->bg);
    CHECK(color_contrast(a->color, a->bg) > 7, "dark grey on white stays readable: %.1f", color_contrast(a->color, a->bg));
    CHECK(b->bg == 0xFF002244 && b->color == 0xFFFFFFFF, "a dark cell is left alone");
    CHECK(oklab(c->bg).L < 0.5f && color_contrast(c->color, c->bg) > 3, "a light grey one turns dark");
    CHECK(p->color == o.text, "no colour: the reader's");
    CHECK(e->bg == 0xFFFFCC00 && color_contrast(e->color, e->bg) > 7, "vivid grounds stay, with dark text: %08X", e->color);
    o.keep_colors = true;
    page_set_options(d, &o);
    page_layout(d, 500, 1);
    CHECK(by_id(d, "a")->st->bg == 0xFFFFFFFF && by_id(d, "a")->st->color == 0xFF333333, "original colours on request");
    page_free(d);
}

// ── Links ───────────────────────────────────────────────────────
static void found(const char *text, const char *want) { // want: links joined with a space
    Buf b = {0};
    size_t at = 0, s, e, n = strlen(text);
    bool mail;
    while (find_link(text, n, at, &s, &e, &mail)) { if (b.n) buf_ch(&b, ' '); buf_add(&b, text + s, e - s); at = e; }
    CHECK(str_eq(b.p, want), "links in \"%s\": %s", text, b.p ? b.p : "none");
    buf_free(&b);
}
static void cleaned(const char *in, const char *want) {
    Buf b = {0};
    bool c = link_clean(in, &b);
    CHECK(str_eq(b.p, want) && c == !!strcmp(in, want), "clean %s\n   gives %s", in, b.p ? b.p : "");
    buf_free(&b);
}
static void test_links(void) {
    found("see https://example.com/a. Or (http://b.example/x_(y)), ok", "https://example.com/a http://b.example/x_(y)");
    found("www.example.org, example.com/path?x=1! and a@b.example.", "www.example.org example.com/path?x=1 a@b.example");
    found("<https://a.example/?q=1&b=2>\"https://c.example\"", "https://a.example/?q=1&b=2 https://c.example");
    found("e.g. this, 3.14, file.txt, v1.2.3, foo@bar, a.b", "");
    found("https://ka.example/გამარჯობა და", "https://ka.example/გამარჯობა");
    found("„https://q.example“ …", "https://q.example");
    cleaned("https://a.example/x?utm_source=n&id=3&fbclid=zz#top", "https://a.example/x?id=3#top");
    cleaned("https://a.example/x?utm_source=n", "https://a.example/x");
    cleaned("https://a.example/x?id=3&name=utm_source", "https://a.example/x?id=3&name=utm_source");
    cleaned("https://www.google.com/url?q=https%3A%2F%2Fb.example%2Fp%3Fgclid%3D1%26z%3D2&sa=D", "https://b.example/p?z=2");
    cleaned("https://eur01.safelinks.protection.outlook.com/?url=https%3A%2F%2Fc.example%2F&data=05", "https://c.example/");
    cleaned("https://urldefense.proofpoint.com/v2/url?u=http-3A__d.example_a-2Db&d=Dw", "http://d.example/a-b");
    cleaned("https://urldefense.com/v3/__https://e.example/x__;!!abc", "https://e.example/x");
    cleaned("https://x.r.eu-west-1.awstrack.me/L0/https:%2F%2Ff.example%2Fz/1/010", "https://f.example/z");
    cleaned("https://www.google.com/url?q=javascript:alert(1)", "https://www.google.com/url?q=javascript:alert(1)");
    cleaned("https://evil.example/url?q=https://a.example", "https://evil.example/url?q=https://a.example");
    cleaned("mailto:a@b.example?subject=x", "mailto:a@b.example?subject=x");
    CHECK(link_ok("https://a.example") && link_ok(" mailto:x@y.example") && link_ok("tel:+995") && link_ok("//cdn.example/x"), "schemes that are links");
    static const char *bad[] = {"javascript:alert(1)", " JavaScript:x", "java\nscript:x", "data:text/html,x", "file:///etc/passwd", "vbscript:x", "#top", "", "page.html", "/x", "http:", "about:blank", "\x01javascript:x", "blob:x"};
    for (int i = 0; i < COUNT(bad); i++) CHECK(!link_ok(bad[i]), "not a link: %s", bad[i]);
    CHECK(link_deceptive("https://bank.example", "http://evil.test/bank.example"), "another site");
    CHECK(link_deceptive("www.paypal.com", "https://paypal.com@evil.test/"), "a name before the @");
    CHECK(link_deceptive("paypal.com", "https://paypal.com.evil.test/"), "a longer name");
    CHECK(link_deceptive("info@bank.test", "mailto:info@bank.example"), "another address");
    CHECK(!link_deceptive("https://www.bank.example/a", "https://login.bank.example/b"), "the same owner");
    CHECK(link_deceptive("a.co.uk", "https://b.co.uk"), "co.uk belongs to nobody");
    CHECK(!link_deceptive("a.example/x", "https://www.google.com/url?q=https://a.example/x") && !link_deceptive("click here", "https://x.test"), "wrapped, and no address at all");
    CHECK(!link_deceptive("https://bücher.de", "https://xn--bcher-kva.de/"), "the same in ASCII");
    CHECK(link_deceptive("https://apple.com", "https://аpple.com"), "a Cyrillic a");
}

// ── The text size of the settings (451) ─────────────────────────
static float tall(const char *s, float k) { // as doc_options makes them: our own size has grown, and says by how much
    DocOptions o = options(false);
    o.body.size *= k, o.body.grown = k;
    Page *d = page_html(s, strlen(s), &o);
    float h = page_layout(d, 600, 1);
    page_free(d);
    return h;
}
static float size_at(const char *s, float k, float zoom) { // of the last words of a letter
    DocOptions o = options(false);
    o.body.size *= k, o.body.grown = k;
    Page *d = page_html(s, strlen(s), &o);
    page_layout(d, 600, zoom);
    Node *last = d->tree.body;
    for (Node *n = last; n; n = node_next(n, d->tree.body)) if (n->tag == T_TEXT && !n->ws) last = n;
    float size = last->st->size;
    page_free(d);
    return size;
}
static void test_shrunk(void) { // below 100 % small print stays as it is, and nothing becomes smaller than it (500)
    static const struct { const char *html; float at85, at150; } T[] = {
        {"<p style='font-size:9px'>x", 9, 13.5f}, {"<p style='font-size:12px'>x", 12, 18}, {"<p style='font-size:13px'>x", 12, 19.5f}, {"<p style='font-size:20px'>x", 17, 30},
        {"<div style='font-size:14px'><p style='font-size:.8em'>x</div>", 11.2f, 16.8f}, {"<div style='font-size:14px'><p style='font-size:50%'>x</div>", 7, 10.5f},
        {"<div style='font-size:20px'><p style='font-size:.9em'>x</div>", 15.3f, 27}, {"<div style='font-size:10px'><p>x</div>", 10, 15}, {"<p>x", 12.75f, 22.5f}, {"<p style='font-size:inherit'>x", 12.75f, 22.5f}};
    for (int i = 0; i < COUNT(T); i++) for (int z = 1; z < 3; z++) {
        float a = size_at(T[i].html, .85f, (float)z), b = size_at(T[i].html, 1.5f, (float)z);
        CHECK(fabsf(a - T[i].at85 * (float)z) < .02f && fabsf(b - T[i].at150 * (float)z) < .02f, "%s: %g at 85 %%, %g at 150 %%, zoom %d", T[i].html, (double)a, (double)b, z);
    }
    const char *foot = "<p style='font-size:11px;line-height:16px;margin:0'>Small print</p>", *text = "<p style='font-size:20px;line-height:40px;margin:0'>Words</p>", *button = "<div style='height:30px;line-height:30px;font-size:12px'>Pay</div>";
    CHECK(tall(foot, .85f) == tall(foot, 1) && fabsf(tall(text, 1) - tall(text, .85f) - 6) < 1.1f && tall(button, .85f) == tall(button, 1), "a line goes with its words: %g, %g", (double)tall(foot, .85f), (double)tall(text, .85f));
}
static void test_grown(void) {
    const char *own = "<table width=600><tr><td style='font-size:14px;line-height:20px;padding:0'>One line</td></tr></table>", *box = "<table width=600 cellpadding=0><tr><td><div style='height:100px;width:80px;background:#c00'></div></td></tr></table>";
    CHECK(fabsf(tall(own, 1.5f) - tall(own, 1) - 10) < 1, "20 px of a line become 30: %g, %g", (double)tall(own, 1), (double)tall(own, 1.5f));
    CHECK(tall(box, 1.5f) == tall(box, 1), "what is no text keeps its size");
    // A button: as high as before with its words in the middle of it, higher only for a second line; what is cut off on purpose stays so
    const char *button = "<div style='width:180px;height:44px;line-height:44px;font-size:14px;text-align:center'>Pay the bill</div>";
    CHECK(fabsf(tall(button, 1.5f) - tall(button, 1)) < 1 && fabsf(tall(button, .8f) - tall(button, 1)) < 1, "44 px stay 44: %g, %g, %g", (double)tall(button, .8f), (double)tall(button, 1), (double)tall(button, 1.5f));
    const char *two = "<div style='width:120px;height:40px;line-height:40px;font-size:14px'>See the whole order</div>";
    CHECK(fabsf(tall(two, 1.5f) - tall(two, 1) - 40) < 1, "a second line has its place: %g, %g", (double)tall(two, 1), (double)tall(two, 1.5f));
    const char *preheader = "<div style='height:1px;line-height:1px;font-size:1px;overflow:hidden'>Words for the list of letters, and many more of them, so that they need several lines</div>";
    CHECK(tall(preheader, 1.5f) == tall(preheader, 1), "%g, %g", (double)tall(preheader, 1), (double)tall(preheader, 1.5f));
    CHECK(tall("<p style='font-size:2em'>Twice ours</p>", 1.5f) < tall("<p style='font-size:2em'>Twice ours</p>", 1) * 1.6f, "nothing grows twice");
    CHECK(tall("<p><font size=5>Ours</font></p>", 1.5f) < tall("<p><font size=5>Ours</font></p>", 1) * 1.6f, "nor by its name");
}

// ── Quotes, trackers, hits ──────────────────────────────────────
static bool folds(const char *s, bool text) {
    DocOptions o = options(false);
    Page *d = text ? page_text(s, strlen(s), false, &o) : page_html(s, strlen(s), &o);
    float a = page_layout(d, 600, 1);
    bool q = page_has_quote(d);
    if (q) {
        page_toggle_quote(d);
        CHECK(page_layout(d, 600, 1) > a + 5, "unfolding shows more: %s", s);
        page_toggle_quote(d);
        CHECK(page_layout(d, 600, 1) == a, "folding again");
    }
    page_free(d);
    return q;
}
static void test_quotes(void) {
    CHECK(folds("Yes.<br><div class=gmail_quote>On Mon, Ana wrote:<blockquote class=gmail_quote>Shall we?</blockquote></div>", false), "gmail");
    CHECK(folds("Yes.<blockquote type=cite><div>On 1 Jan, Ana wrote:</div>Shall we?</blockquote>", false), "apple");
    // Outlook on the desktop marks nothing of what is typed into the letter before: nobody can tell, so all of it stays in sight
    CHECK(!folds("<p>Yes.</p><div style='border:none;border-top:solid #E1E1E1 1.0pt'><p><b>From:</b> Ana<br><b>Sent:</b> today</p></div><p>Shall we?</p>", false), "outlook");
    CHECK(!folds("<p>Да.</p><div style='border:none;border-top:solid #B5C4DF 1.0pt'><p><b>От:</b> Ана</p></div><p>Пойдём?</p>", false), "outlook in Russian");
    CHECK(folds("<div>კი.</div><div>2026 წლის 21 დეკემბერს ანა დაწერა:</div><blockquote>წავიდეთ?</blockquote>", false), "Georgian");
    CHECK(!folds("See:<div class=gmail_quote>---------- Forwarded message ---------<br>From: Ana<br>Hello</div>", false), "a forwarded letter stays open");
    CHECK(!folds("<blockquote type=cite>Tuesday?</blockquote>Yes.<blockquote type=cite>Where?</blockquote>Here.", false), "answers in between");
    CHECK(!folds("<div class=gmail_quote>On Mon, Ana wrote:<blockquote>Shall we?</blockquote></div>", false), "nothing but the quotation");
    CHECK(!folds("He said:<blockquote>Two is enough.</blockquote>I agree.", false), "an ordinary quotation");
    CHECK(folds("Yes.\n\nOn 1 Jan 2026, Ana wrote:\n> Shall we?\n", true), "text");
    CHECK(folds("Да.\n\n1 янв. 2026 г., Ана написал(а):\n> Пойдём?\n", true), "Russian text");
    CHECK(!folds("Yes.\n\n-----Original Message-----\nFrom: Ana\n\nShall we?", true), "Outlook text");
    CHECK(!folds("Yes.\n\n________________________________\nFrom: Ana\nSent: today\n\nShall we?", true), "Outlook text with a rule");
    CHECK(!folds("Hello,\n\nplain text.\n", true), "nothing quoted");
    // What the sender wrote below a quotation answers it: neither may be hidden
    CHECK(!folds("Hello,\n\n> can you come at eight?\n\nYes, gladly.\n", true), "an answer below, in text");
    CHECK(!folds("Hello,\n\n> can you come at eight?\n\nYes, gladly.\n-- \nAna\n", true), "an answer below, and a signature");
    CHECK(!folds("> can you come at eight?\n\nYes, gladly.\n", true), "only an answer below");
    CHECK(!folds("Hello,<blockquote type=cite>Can you come at eight?</blockquote><p>Yes, gladly.</p>", false), "an answer below, in HTML");
    CHECK(!folds("<div>Hello,</div><div class=gmail_quote><div class=gmail_attr>On Mon, 1 Jan, Ana wrote:<br></div><blockquote class=gmail_quote>At eight?</blockquote><div>Yes.</div>"
                 "<blockquote class=gmail_quote>Where?</blockquote><div>Here.</div></div>", false), "answers inside of Gmail's box");
    // What is no word of the sender changes nothing
    CHECK(folds("Yes.\n\nOn 1 Jan 2026, Ana wrote:\n> Shall we?\n\n-- \nBeka\nTbilisi\n", true), "a signature below, in text");
    CHECK(folds("Yes.\n\nOn 1 Jan 2026, Ana wrote:\n> Shall we?\n\n_______________________________________________\nclub mailing list\nclub@a.example\n", true), "the footer of a list");
    CHECK(folds("Yes.<div class=gmail_quote>On Mon, 1 Jan, Ana wrote:<blockquote class=gmail_quote>Shall we?</blockquote></div><br>-- <br>You received this message because you subscribed", false),
          "the footer of a group");
    CHECK(folds("Yes.<blockquote type=cite>Shall we?</blockquote><div class=gmail_signature>Beka</div><p>&nbsp;</p><img src='https://t.example/p' width=1 height=1>", false), "a signature, an empty line, a tracker");
    CHECK(!folds("Yes.<div class=yahoo_quoted><div>On Mon, 1 Jan, Ana wrote:</div><div>Shall we?<blockquote>said Beka</blockquote>I think so.</div></div>", false), "a box without a quotation in it may hold answers");
}
static void test_hits(void) {
    const char *s = "<p><a href='https://a.example/?utm_source=x&k=1'>https://b.example</a></p><img src='cid:one' width=40 height=40 alt='A thing'>"
                    "<img src='https://t.example/o.gif' width=1 height=1><img src='https://t.example/pic.png' width=50 height=50><img src='file:///etc/passwd'>"
                    "<p><a href='javascript:x()'>no</a></p>";
    asked = 0;
    Page *d = html(s, 400);
    CHECK(asked == 3 && str_eq(last_url, "https://t.example/pic.png"), "asked %d times, last for %s", asked, last_url); // the own one again for the second layout
    CHECK(page_trackers(d) == 1 && page_blocked_images(d) == 1, "one tracker, one blocked: %d %d", page_trackers(d), page_blocked_images(d));
    DocHit h;
    CHECK(page_hit(d, 20, 8, &h) && str_eq(h.href, "https://a.example/?k=1") && str_eq(h.raw_href, "https://a.example/?utm_source=x&k=1") && h.deceptive, "the link: %s", h.href ? h.href : "");
    float x = 0, y = 0;
    const Box *img = d->leafs.v[1];
    CHECK(img->kind == BX_IMAGE, "the picture");
    for (float yy = 0; yy < d->out_h; yy += 4) if (page_hit(d, 20, yy, &h) && h.image_src) { y = yy; break; }
    CHECK(y > 0 && str_eq(h.image_src, "cid:one") && str_eq(h.alt, "A thing") && !h.href, "hit the picture at %.0f %.0f", x, y);
    int links = 0;
    for (float yy = 0; yy < d->out_h; yy += 3) for (float xx = 0; xx < 400; xx += 5) if (page_hit(d, xx, yy, &h) && h.href) links += !str_starts(h.href, "https://a.example");
    CHECK(!links, "javascript is not a link");
    page_free(d);
    d = html("<a href='https://a.example' style='display:block;padding:20px'>x</a>", 300);
    CHECK(page_hit(d, 150, 5, &h) && h.href, "the padding of a button");
    page_free(d);
    d = html("a <a href='https://one.example'>on<b>e</b></a> <a href='javascript:x'>no</a><p>tel: <a href='https://two.example'><img src='cid:x' width=20 height=20></a></p>", 300);
    CHECK(page_link(d, 0, &h) && str_eq(h.href, "https://one.example") && str_eq(h.text, "one") && h.r.x > 5 && h.r.w > 15, "the first link");
    CHECK(page_link(d, 1, &h) && str_eq(h.href, "https://two.example") && fabsf(h.r.w - 20) < 1 && h.r.y > 20, "a picture as a link");
    CHECK(!page_link(d, 2, &h), "no third one");
    page_free(d);
}

// ── Selecting, finding ──────────────────────────────────────────
static void text_is(Page *d, const char *want, const char *what) {
    Buf b = {0};
    page_selection_text(d, &b);
    CHECK(str_eq(b.p, want), "%s: \"%s\", want \"%s\"", what, b.p ? b.p : "", want);
    buf_free(&b);
}
static void test_select(void) {
    Page *d = html("<p>One <b>two</b> three.</p><ul><li>four<li>five</ul><table><tr><td>a<td>b<tr><td>c<td>d</table>line<br>break", 500);
    page_select_all(d);
    text_is(d, "One two three.\n\n• four\n• five\n\na\tb\nc\td\nline\nbreak", "everything");
    page_select_start(d, 1, 8, 2);
    text_is(d, "One", "a word");
    page_select_start(d, 1, 8, 3);
    text_is(d, "One two three.", "a paragraph");
    page_select_start(d, 0, 8, 1);
    CHECK(!page_has_selection(d), "a click selects nothing");
    page_select_to(d, 499, 8);
    text_is(d, "One two three.", "dragged to the end of the line");
    page_select_start(d, 1, 8, 3);
    Buf b = {0};
    page_selection_html(d, &b);
    CHECK(str_eq(b.p, "<p>One <b style=\"font-weight:700;\">two</b> three.</p>"), "as HTML: %s", b.p);
    buf_free(&b);
    CHECK(page_find(d, "ONE  two THREE") == 1, "found over elements");
    CHECK(page_find(d, "e") == 6, "every one: %d", page_find(d, "e"));
    Rect r;
    CHECK(page_find_goto(d, 5, &r) && r.y > 100 && r.h > 5, "the last one is far down: %.0f", r.y);
    CHECK(!page_find_goto(d, 6, &r) && !page_find(d, "") && !page_find(d, "zebra"), "nothing there");
    page_free(d);
    d = html("<p>დილა მშვიდობისა, <i>ქარ</i>თული სიტყვა</p>", 500);
    CHECK(page_find(d, "ქართული") == 1, "Georgian over elements");
    page_free(d);
    d = html("<div dir=auto><p id=x>שלום עולם</p></div><div dir=auto><p>hello</p></div>", 500);
    CHECK(d->all_lines.n == 2 && d->all_lines.v[0]->rtl && !d->all_lines.v[1]->rtl, "dir=auto goes by the first letter, also inside");
    CHECK(d->all_lines.v[0]->lines.v[0].x > 300, "and such a line begins on the right");
    page_free(d);
    DocOptions o = options(false);
    const char *t = "one\ntwo\n\nthree\n";
    d = page_text(t, strlen(t), false, &o);
    page_layout(d, 400, 1);
    page_select_all(d);
    CHECK(page_has_selection(d), "selected");
    page_plain(d, &b);
    CHECK(str_starts(b.p, "one\ntwo\n") && str_ends(b.p, "three"), "plain: %s", b.p);
    buf_free(&b);
    page_select_start(d, 1, 30, 3);
    text_is(d, "two", "a line of text");
    page_free(d);
}

// ── Sanitising ──────────────────────────────────────────────────
static void safe(const char *in, const char *want) {
    Buf b = {0};
    page_sanitize(in, strlen(in), &b);
    CHECK(str_eq(b.p, want), "sanitize %s\n   gives %s\n   want  %s", in, b.p, want);
    buf_free(&b);
}
static void test_sanitize(void) {
    safe("<p onclick=x()>a<script>b</script></p>", "<p>a</p>");
    safe("<a href='javascript:x'>a</a><a href='https://b.example' target=_blank>b</a>", "<a>a</a><a href=\"https://b.example\">b</a>");
    safe("<img src='https://a.example/x.png' onerror=x width=20><img src='file:///x'><img src='https://t.example/' width=1 height=1>", "<img src=\"https://a.example/x.png\" width=\"20\">");
    safe("<div style='color:red;background:url(https://x.example);position:fixed;width:20px'>a</div>", "<div style=\"color:red;width:20px\">a</div>");
    safe("<style>.r{color:red}</style><p class=r>a", "<p style=\"color:red\">a</p>");
    safe("<form action=x>a<input name=b><button>c</button></form>", "a");
    // What a sender hides is not sent on (363), and what was seen is not lost
    safe("<div style='display:none'>x<p>y</p></div>a", "a");
    safe("<p style='display:none;display:block'>a</p>", "<p style=\"display:none;display:block\">a</p>");
    safe("<p style='display:none !important;display:block'>x</p>a", "a");
    safe("<p hidden>x</p><p hidden style='display:block'>a</p>", "<p style=\"display:block\">a</p>");
    safe("<style>.n{display:none}</style><p class=n>x</p><p>a", "<p>a</p>");
    safe("<style>@media (max-width:600px){.wide{display:none!important}}</style><p>a</p><p class=wide>b</p>", "<p>a</p><p>b</p>");
    // Whatever way it is hidden: the reader's own look at the letter says so, not a list of styles
    static const char *const hide[] = {"visibility:hidden", "max-height:0;overflow:hidden", "opacity:0", "font-size:0", "height:0;overflow:hidden", "position:absolute;left:-9999px", "text-indent:-9999px;overflow:hidden", "width:0;overflow:hidden",
        "line-height:0;font-size:0;max-height:0px;opacity:0;mso-hide:all", "display:none", "opacity:0.001"};
    for (int i = 0; i < COUNT(hide); i++) for (int rough = 0; rough < 2; rough++) {
        Buf in = {0}, out = {0};
        text_rough(rough);
        buf_fmt(&in, "<p>seen</p><div style=\"%s\">HID <b>DEN</b></div><img src=cid:2><img src='https://a.example/p.png'><hr>", hide[i]);
        page_sanitize(in.p, in.n, &out);
        CHECK(str_eq(out.p, "<p>seen</p><img src=\"cid:2\"><img src=\"https://a.example/p.png\"><hr>"), "%s, %s fonts: %s", hide[i], rough ? "without" : "with", out.p);
        // Nothing else in it: nothing is left, and the text part is taken instead
        in.n = out.n = 0;
        buf_fmt(&in, "<html><body><div style=\"%s\">hidden words here</div></body></html>", hide[i]);
        page_sanitize(in.p, in.n, &out);
        CHECK(!out.n, "%s, alone: %s", hide[i], out.p);
        buf_free(&in), buf_free(&out);
    }
    text_rough(false);
    safe("<div style='font-size:0'>x<img src=cid:1 width=40 height=40></div>", "<div style=\"font-size:0\"><img src=\"cid:1\" width=\"40\" height=\"40\"></div>"); // the words are hidden, the picture is not
    safe("<div style='opacity:0'><img src=cid:1 width=40 height=40></div>a", "a");
    safe("<table><tr><td bgcolor=red height=9></td><td>a</td></tr></table><div style='height:9px;background:#ccc'></div>", "<table><tbody><tr><td bgcolor=\"red\" height=\"9\"></td><td>a</td></tr></tbody></table><div style=\"height:9px;background:#ccc\"></div>");
    safe("<select><option>a<option>b</select><textarea>c</textarea>d", "d");
    safe("a & b < c \"d\"", "a &amp; b &lt; c &quot;d&quot;");
    safe("<img alt='\"><script>x</script>' src='cid:1'>", "<img alt=\"&quot;&gt;&lt;script&gt;x&lt;/script&gt;\" src=\"cid:1\">");
    safe("<x<y onload=1>a", "a");
    safe("<iframe src=x></iframe><object data=x></object><svg onload=x><a>b</a></svg>c<meta http-equiv=refresh content=0>", "c");
    safe("<div style=\"width:expression(alert(1));color:blue\">a</div>", "<div style=\"color:blue\">a</div>");
    Buf b = {0};
    const char *s = "<h1>Title</h1><p>One<br>two <a href='https://a.example/x'>here</a>.</p><ul><li>a<li>b</ul><blockquote>q<br>r</blockquote><table><tr><td>1<td>2</table>";
    page_to_text(s, strlen(s), &b);
    CHECK(str_eq(b.p, "Title\n\nOne\ntwo here <https://a.example/x>.\n\n* a\n* b\n\n> q\n> r\n\n1 2"), "to text: %s", b.p);
    buf_free(&b);
}

// ── Letters made to be slow ─────────────────────────────────────
static void slow(const char *what, const char *head, const char *again, int times, const char *tail) {
    Buf b = {0};
    buf_str(&b, head);
    for (int i = 0; i < times; i++) buf_str(&b, again);
    buf_str(&b, tail);
    double t = work_s();
    Page *d = html(b.p, 500);
    page_layout(d, 300, 1);
    t = work_s() - t;
    CHECK(t < 4, "%s took %.1f s", what, t); // far below without sanitizers; quadratic would be minutes
    page_free(d);
    buf_free(&b);
}
static void test_wide(void) { // 854: a column far to the right is no secret, a word that lies there alone is
    for (int kind = 0; kind < 3; kind++) {
        Buf b = {0}, o = {0}, sel = {0};
        buf_str(&b, kind == 2 ? "<pre>" : kind ? "<table border=1 dir=rtl><tr>" : "<table border=1 width=5120><tr>");
        for (int i = 0; i < 60; i++) buf_fmt(&b, kind == 2 ? "<span style=\"color:#a00\">w%02d = a_long_name</span> " : "<td nowrap>w%02d 12345.67</td>", i);
        buf_str(&b, kind == 2 ? "</pre>" : "</tr></table>");
        page_sanitize(b.p, b.n, &o);
        Page *d = html(b.p, 700); page_plain(d, &sel);
        int quoted = 0, copied = 0; char w[8];
        for (int i = 0; i < 60; i++) snprintf(w, sizeof w, "w%02d", i), quoted += strstr(o.p, w) != NULL, copied += sel.p && strstr(sel.p, w);
        CHECK(quoted == 60 && copied == 60, "%d: %d of 60 are quoted, %d copied", kind, quoted, copied);
        page_free(d), buf_free(&b), buf_free(&o), buf_free(&sel);
    }
    static const char *const away[] = {"<div style=\"position:absolute;left:4000px\">SECRET</div>", "<div style=\"margin-left:9999px\">SECRET</div>", "<div style=\"text-indent:-9999px\">SECRET</div>",
        "<table width=5000><tr><td width=4900>a</td><td>SECRET</td></tr></table>"};
    for (int i = 0; i < COUNT(away); i++) { Buf b = {0}, o = {0}; buf_fmt(&b, "<p>words of the letter</p>%s", away[i]); page_sanitize(b.p, b.n, &o); CHECK(!strstr(o.p, "SECRET") && strstr(o.p, "words"), "%s: %s", away[i], o.p); buf_free(&b), buf_free(&o); }
}
static void test_as_text(void) { // 754, 757: the text part says the same as the letter
    static const char *const of[][2] = {{"6 × 10<sup>23</sup>, H<sub>2</sub>O", "6 × 10²³, H₂O"}, {"x<sup>n+1</sup> a<sub>max</sub> b <sup>[4]</sup>", "xⁿ⁺¹ a_(max) b [4]"},
        {"<div style=\"white-space:pre-wrap\">Mon 10\n  Tue 11\n\nWed</div><p>x\ny</p>", "Mon 10\n  Tue 11\n\nWed\n\nx y"}, {"<div style=\"white-space:pre-wrap\">\n<div>a</div>\n<div>b</div>\n</div>", "a\nb"},
        {"\U0001F468\u200D\U0001F469\u200D\U0001F467 می\u200Cروم a\u200Bb", "\U0001F468\u200D\U0001F469\u200D\U0001F467 می\u200Cروم ab"},
        {"The price is <s>100</s> <del>90</del> 80", "The price is ~100~ ~90~ 80"}, {"<ol type=\"a\"><li>x</li><li value=\"5\">y</li></ol><ol style=\"list-style-type:upper-roman\"><li>z</li></ol>", "a. x\ne. y\n\nI. z"},
        {"<blockquote><sup>1</sup> theirs</blockquote>", "> ¹ theirs"}, {"<p>x</p><p><sup>2</sup> note<br><sup>n+1</sup></p>", "x\n\n² note\nⁿ⁺¹"}, {"a<br><sup> </sup><sup><p>b</p></sup>", "a\n\nb"}}; // 853
    for (int i = 0; i < COUNT(of); i++) {
        Buf b = {0};
        page_to_text(of[i][0], strlen(of[i][0]), &b);
        CHECK(str_eq(b.p, of[i][1]), "%s: %s", of[i][0], b.p);
        buf_free(&b);
    }
}
static void lines_are(const char *text, int want) { // how many of its lines stand on one of their own
    DocOptions o = options(false);
    Page *d = page_text(text, strlen(text), false, &o);
    Buf b = {0};
    page_layout(d, 700, 1);
    page_plain(d, &b);
    int n = 1;
    for (const char *k = b.p; *k; k++) n += *k == '\n';
    buf_free(&b);
    CHECK(n == want, "%d lines, not %d: %s", n, want, text);
    page_free(d);
}
static void test_lines_apart(void) { // 769: what nobody's program has broken is not put together
    lines_are("https://example.com/files/annual-report-2025-final-version-for-print.pdf\nhttps://example.com/files/annual-report-2025-final-version-for-screen.pdf\nhttps://example.com/files/annual-report-2025-final-version-for-blind.pdf", 3);
    lines_are("Bring to the meeting on Monday, everyone from the first floor (kitchen):\nKnives\nForks", 3);
    lines_are("https://example.com/files/annual-report-2025-final-version-for-print.pdf\nTamar will bring it.", 2);
    lines_are("This paragraph was broken by the program of whoever wrote it, which does so\nbehind every seventy-second letter or a little later: it is a single paragraph\nfor whoever reads it: not three lines.", 1);
}
static void test_slow(void) {
    slow("nested blocks", "", "<div>", 100000, "");
    slow("a long list", "<ol>", "<li>x", 20000, "");
    slow("nth-child", "<style>p:nth-child(3n+1){color:red}p:last-child{color:blue}</style>", "<p>x</p>", 20000, "");
    slow("floats", "", "<div style='float:left;width:30%'>x</div>", 5000, "");
    slow("nested tables", "", "<table><tr><td>", 5000, "x");
    slow("one long word", "<p>", "aaaaaaaaaa", 20000, "");
    slow("comments that never end", "", "<!-- ", 50000, "");
    slow("tags that never end", "", "<a ", 50000, "");
    slow("ancestors", "<style>div div div div div div div span b{color:red}</style><div><div><div><div><div><div><div><div>", "<i><b>x</b></i>", 5000, "");
}

// ── Time ────────────────────────────────────────────────────────
static void bench(void) {
    Buf b = {0};
    buf_str(&b, "<html><head><style>.c{padding:4px;border:1px solid #ddd}.d{color:#444}</style></head><body><table width=600 align=center><tr><td>");
    u32 r = 1;
    static const char *words[] = {"letter", "the", "of", "mountain", "and", "answer", "river", "to", "a", "train", "invoice", "with", "Tbilisi", "yesterday", "number", "is"};
    for (int i = 0; b.n < 1 << 20; i++) {
        buf_fmt(&b, "<table width=100%% cellpadding=4 class=c><tr><td width=80><b>%d</b></td><td class=d style='font-family:Arial;font-size:14px;line-height:20px'><p>", i);
        for (int k = 0; k < 60; k++) { r = r * 1103515245 + 12345; buf_str(&b, words[r >> 16 & 15]); if (!(r >> 20 & 63)) buf_fmt(&b, "%d", r >> 22); buf_ch(&b, ' '); }
        buf_fmt(&b, "<a href='https://example.com/%d'>more</a></p></td></tr></table>", i);
    }
    DocOptions o = options(true);
    for (int k = 0; k < 2; k++) {
        double t0 = now_s();
        Page *d = page_html(b.p, b.n, &o);
        double t1 = now_s();
        page_layout(d, 700, 1);
        double t2 = now_s();
        page_layout(d, 640, 1);
        double t3 = now_s();
        page_layout(d, 380, 1);
        double t4 = now_s();
        page_layout(d, 1000, 1.25f);
        double t5 = now_s();
        page_find(d, "mountain");
        double t6 = now_s();
        printf("table letter of %.1f MB: parse %.1f ms, layout %.1f ms, other widths %.1f and %.1f ms, zoom %.1f ms, find %.1f ms, height %.0f\n", (double)b.n / 1e6, (t1 - t0) * 1e3,
               (t2 - t1) * 1e3, (t3 - t2) * 1e3, (t4 - t3) * 1e3, (t5 - t4) * 1e3, (t6 - t5) * 1e3, d->out_h);
        page_free(d);
    }
    b.n = 0;
    while (b.n < 1 << 20) {
        for (int k = 0; k < 90; k++) { r = r * 1103515245 + 12345; buf_str(&b, words[r >> 16 & 15]); buf_ch(&b, k % 12 == 11 ? '\n' : ' '); }
        buf_str(&b, "\n\n");
    }
    for (int k = 0; k < 2; k++) {
        double t0 = now_s();
        Page *d = page_text(b.p, b.n, false, &o);
        double t1 = now_s();
        page_layout(d, 700, 1);
        double t2 = now_s();
        page_layout(d, 600, 1);
        double t3 = now_s();
        printf("text letter of %.1f MB: parse %.1f ms, layout %.1f ms, another width %.1f ms\n", (double)b.n / 1e6, (t1 - t0) * 1e3, (t2 - t1) * 1e3, (t3 - t2) * 1e3);
        page_free(d);
    }
    buf_free(&b);
}

// ── Fuzzing ─────────────────────────────────────────────────────
static u64 seed = 1;
static u32 rnd(u32 n) {
    seed ^= seed << 13; seed ^= seed >> 7; seed ^= seed << 17;
    return n ? (u32)(seed >> 20) % n : 0;
}
static void exercise(const char *p, size_t n, bool text) {
    DocOptions o = options(rnd(2));
    o.keep_colors = !rnd(6);
    Page *d = text ? page_text(p, n, rnd(2), &o) : page_html(p, n, &o);
    DrawList *dl = dl_new();
    for (int k = 0; k < 2; k++) {
        float w = (float)(40 + rnd(1100)), h = page_layout(d, w, rnd(3) ? 1 : 0.5f + (float)rnd(20) / 10);
        CHECK(h >= 0 && h < 1e9f && isfinite(h) && isfinite(page_width(d)), "height %f", h);
        dl_begin(dl, 800, 600, rnd(2) ? 1 : 1.5f);
        float y = rnd(2) ? 0 : -(float)rnd((u32)MIN(h, 1e6f) + 1);
        page_select_start(d, (float)rnd(800), (float)rnd((u32)MIN(h, 1e6f) + 1), 1 + (int)rnd(3));
        page_select_to(d, (float)rnd(800), (float)rnd((u32)MIN(h, 1e6f) + 1));
        page_find(d, rnd(2) ? "a" : "е");
        page_find_goto(d, (int)rnd(5), &(Rect){0});
        page_draw(d, dl, 0, y, rect(0, 0, 800, 600));
        DocHit hit;
        for (int i = 0; i < 6; i++) page_hit(d, (float)rnd(800), (float)rnd((u32)MIN(h, 1e6f) + 1), &hit);
        if (!rnd(3)) page_toggle_quote(d);
        if (!rnd(4)) page_images_changed(d);
    }
    Buf b = {0};
    page_selection_text(d, &b);
    b.n = 0;
    page_selection_html(d, &b);
    page_select_all(d);
    page_selection_clip(d, &b);
    page_plain(d, &b);
    page_free(d);
    dl_free(dl);
    b.n = 0;
    page_sanitize(p, n, &b);
    CHECK(!b.p || (!find_ci(b.p, b.p + b.n, "<script") && !find_ci(b.p, b.p + b.n, "<iframe")), "sanitising left something in");
    Buf again = {0};
    page_to_text(b.p ? b.p : "", b.n, &again);
    buf_free(&b);
    buf_free(&again);
    text_gc();
}
static void fuzz(double seconds) {
    Vec(Buf) in = {0};
    Vec(bool) text = {0};
    DIR *dir = opendir("tests/html");
    for (struct dirent *e; dir && (e = readdir(dir));) {
        char path[600];
        snprintf(path, sizeof path, "tests/html/%s", e->d_name);
        Buf b = {0};
        if ((str_ends(path, ".html") || str_ends(path, ".txt")) && read_file(path, &b)) { vec_push(&in, b); vec_push(&text, str_ends(path, ".txt")); }
    }
    if (dir) closedir(dir);
    if (!in.n) { puts("no letters in tests/html"); failed++; return; }
    static const char *bits[] = {"<table>", "</table>", "<td>", "<tr>", "</td>", "<div style='float:left;width:50%'>", "<b>", "</b>", "<a href=x>", "</a>", "<p>", "</p>", "<ul><li>", "<!--", "-->",
        "<td colspan=999 rowspan=999>", "<td width=100%>", "style='display:flex'", "style='position:absolute;left:-9999px'", "style='width:1e30px'", "style='font-size:9999em'", "style='line-height:-5'",
        "style='margin:-500px'", "&#x10FFFF;", "&#0;", "\xF0\x9F\x91\x8D", "\xFF\xC0", "\u202E", "ال", "​", "­", "<style>*{display:table-cell}</style>", "<style>div{display:inline}</style>",
        "style='background:red 0/1px/2px/3px/4px,url(x) 0/1/2,0/1px 0/2px'",
        "<style>td{display:block;float:right}</style>", "<style>*{width:calc(100% - 1px / 0)}</style>", "<style>*{padding:50%}</style>", "<blockquote type=cite>", "<pre>\t", "<svg>", "<br clear=all>",
        "style='letter-spacing:-20px'", "style='background:linear-gradient(1e9deg,red 1e30%,blue)'", "<img src=cid:x width=0 height=99999>", "style='opacity:0.5;overflow:hidden;border-radius:900px;border:9px dashed'",
        "style='white-space:pre'", "style='direction:rtl'", "<input type=checkbox>", "<ol start=2147483647><li>", "style='display:table-row'", "<style>@media (max-width:500px){*{display:none}}</style>", "\n> ", "\n-- \n"};
    char keep[64], slow[64];
    snprintf(keep, sizeof keep, "/tmp/fosta-html-%d.last", (int)getpid());
    snprintf(slow, sizeof slow, "/tmp/fosta-html-%d.slow", (int)getpid());
    double until = now_s() + seconds, slowest = 0;
    long runs = 0;
    for (; now_s() < until && failed < 5; runs++) {
        int i = (int)rnd((u32)in.n);
        Buf m = {0};
        buf_add(&m, in.v[i].p, in.v[i].n);
        for (int k = 1 + (int)rnd(12); k > 0 && m.n; k--) {
            size_t at = rnd((u32)m.n), len = rnd(rnd(4) ? 20 : 2000);
            len = MIN(len, m.n - at);
            Buf t = {0};
            switch (rnd(7)) {
            case 0: m.p[at] = (char)rnd(256); break;
            case 1: memmove(m.p + at, m.p + at + len, m.n - at - len); m.n -= len; break;                        // cut
            case 2: case 3: case 4: {                                                                          // put something in
                const char *s = bits[rnd(COUNT(bits))];
                int times = rnd(20) ? 1 : (int)rnd(300);
                buf_add(&t, m.p, at);
                while (times--) buf_str(&t, s);
                buf_add(&t, m.p + at, m.n - at);
                buf_free(&m); m = t; break;
            }
            case 5: {                                                                                          // from another letter
                const Buf *o = &in.v[rnd((u32)in.n)];
                size_t from = rnd((u32)o->n);
                buf_add(&t, m.p, at); buf_add(&t, o->p + from, MIN(len, o->n - from)); buf_add(&t, m.p + at, m.n - at);
                buf_free(&m); m = t; break;
            }
            default: if (m.n < 200000) { buf_add(&t, m.p + at, len); for (int q = (int)rnd(8); q > 0; q--) buf_add(&m, t.p, t.n); buf_free(&t); } // over and over
            }
        }
        char *exact = xmalloc(MAX(m.n, 1)); // no byte behind the end, so that reading too far is noticed
        if (m.n) memcpy(exact, m.p, m.n);
        FILE *last = fopen(keep, "w"); // what it was when it crashed
        if (last) fwrite(exact, 1, m.n, last), fclose(last);
        double t0 = now_s();
        exercise(exact, m.n, text.v[i]);
        double t = now_s() - t0;
        if (t > slowest) { slowest = t; if (t > 1) { write_file(slow, exact, m.n, 0600); printf("slow: %.2f s for %zu bytes, in %s\n", t, m.n, slow); } }
        free(exact);
        buf_free(&m);
    }
    if (!failed) unlink(keep);
    printf("%ld letters, slowest %.2f s\n", runs, slowest);
    for (int i = 0; i < in.n; i++) buf_free(&in.v[i]);
    vec_free(&in);
    vec_free(&text);
}

// ── Letters as they come ───────────────────────────────────────
// Each with its letter from tests/html/real. The pictures come once they are allowed, and every address asked for is written down
static Buf asked_for;
static bool allowed;
static Image *logo; // letters on a clear ground
static const Image *post(const char *url, bool *pending, bool *blocked, void *user) {
    (void)pending, (void)user;
    buf_fmt(&asked_for, "%s\n", url);
    if (allowed) return strstr(url, "logo") ? logo : square;
    *blocked = true;
    return NULL;
}
static bool was_asked(const char *what) { return asked_for.p && strstr(asked_for.p, what); }
static Page *letter(const char *text, const char *file, bool dark, bool allow, float width) { // the text, or what is in the file
    Buf b = {0};
    char path[300];
    if (file) { snprintf(path, sizeof path, "tests/html/real/%s", file); CHECK(read_file(path, &b), "no %s", path); }
    if (file && str_ends(file, ".eml") && b.p && strstr(b.p, "\n\n")) buf_drop(&b, (size_t)(strstr(b.p, "\n\n") - b.p)); // the letter below its head
    else buf_str(&b, text);
    asked_for.n = 0;
    buf_add(&asked_for, "", 0);
    allowed = allow;
    DocOptions o = options(dark);
    o.image = post;
    Page *d = file && str_ends(file, ".txt") ? page_text(b.p, b.n, false, &o) : page_html(b.p ? b.p : "", b.n, &o);
    page_layout(d, width, 1);
    buf_free(&b);
    return d;
}
static Node *nth_node(Page *d, int tag, int nth) {
    for (Node *n = d->tree.body; n; n = node_next(n, d->tree.body)) if (n->tag == tag && !nth--) return n;
    return NULL;
}
static bool reads(Page *d, const char *words) {
    Buf b = {0};
    page_plain(d, &b);
    bool yes = b.p && strstr(b.p, words);
    buf_free(&b);
    return yes;
}
static u32 pixel(Page *d, int x, int y) { // of the letter drawn on its sheet at 10, 10
    int w = 640, h = 300;
    u32 *px = xcalloc((size_t)w * (size_t)h, 4);
    DrawList *dl = dl_new();
    Target *t = target_new();
    IRect dmg[8];
    dl_begin(dl, (float)w, (float)h, 1);
    dl_rect(dl, rect(0, 0, (float)w, (float)h), d->o.sheet, 0);
    page_draw(d, dl, 10, 10, rect(0, 0, (float)w, (float)h));
    dl_render(dl, t, px, w, h, w, dmg, 8);
    u32 r = px[(y + 10) * w + x + 10] & 0xFFFFFF;
    free(px);
    dl_free(dl);
    target_free(t);
    return r;
}
static void test_trackers(void) { // 196: allowed pictures come, trackers never, and the count is right
    Page *d = letter(NULL, "dark-logo.html", true, false, 600);
    CHECK(was_asked("logo-white") && !was_asked("logo-black") && !page_trackers(d) && page_blocked_images(d) == 1, "the logo for the dark is kept back, but no tracker: %s", asked_for.p);
    allowed = true;
    page_images_changed(d);
    page_layout(d, 600, 1);
    CHECK(!page_blocked_images(d) && d->leafs.n && d->leafs.v[0]->kind == BX_IMAGE && d->leafs.v[0]->img.im == logo, "and comes when it is allowed");
    page_free(d);
    d = letter(NULL, "dark-logo.html", false, true, 600);
    CHECK(was_asked("logo-black") && !was_asked("logo-white") && !page_trackers(d), "in the light the other one, and no word of a tracker");
    page_free(d);
    static const char *const spies[] = {
        "<img src=https://t.example/spy style='display:none'>", "<img src=https://t.example/spy width=1 height=1>", "<img src=https://t.example/spy style='width:1px;height:1px'>",
        "<img src=https://t.example/spy style='visibility:hidden'>", "<img src=https://t.example/spy style='max-height:0'>", "<img src=https://t.example/spy style='opacity:0'>",
        "<style>.a{display:none}</style><img class=a src=https://t.example/spy style='display:none'>",
        "<style>.a{display:block!important;width:1px;height:1px}</style><img class=a src=https://t.example/spy style='display:none'>",
        "<style>.a{display:block!important;opacity:0}</style><img class=a src=https://t.example/spy style='display:none'>",
        "<style>.a{display:block!important;visibility:hidden}</style><img class=a src=https://t.example/spy style='display:none'>",
        "<style>.a{display:block!important}</style><img class=a width=1 height=1 src=https://t.example/spy style='display:none'>",
        "<style>.a{display:block!important}</style><img class=a width=1 src=https://t.example/wf/open?u=1 style='display:none'>"};
    for (int i = 0; i < COUNT(spies); i++) for (int k = 0; k < 4; k++) {
        d = letter(spies[i], NULL, k & 1, k & 2, 600);
        const char *url[4];
        CHECK(!asked_for.n && page_trackers(d) == 1 && page_tracker_urls(d, url, 4) == 1 && !page_blocked_images(d), "a tracker, never asked for: %s", spies[i]);
        page_free(d);
    }
    // Out of sight for other reasons than its own style (spies.eml): beside the letter, clipped, in a box that is clear, small or flat
    static const char *const hiding[] = {
        "<img class=a src=https://t.example/spy style='display:none'><style>.a{display:block!important;position:absolute!important;left:-9999px!important}</style>",
        "<img class=a src=https://t.example/spy style='display:none'><style>.a{display:block!important;position:absolute!important;top:-9999px!important}</style>",
        "<img class=a src=https://t.example/spy style='display:none'><style>.a{display:block!important;margin-left:-9999px!important}</style>",
        "<img class=a src=https://t.example/spy style='display:none'><style>.a{display:block!important;position:absolute!important;clip:rect(0,0,0,0)!important}</style>",
        "<img src=https://t.example/spy style='position:absolute;clip-path:inset(50%)'>", "<img src=https://t.example/spy style='position:absolute;left:99999px'>",
        "<div style='opacity:0'><img src=https://t.example/spy></div>", "<div style='width:1px;height:1px;overflow:hidden'><img src=https://t.example/spy></div>",
        "<div style='max-height:0;overflow:hidden'><p><img src=https://t.example/spy width=50></p></div>", "<div style='opacity:.05'><div style='opacity:.05'><img src=https://t.example/spy></div></div>",
        "<div style='width:1px;height:1px;background:url(https://t.example/spy)'></div>", "<div style='height:0;background-image:url(https://t.example/spy)'></div>",
        "<div style='opacity:0;background:url(https://t.example/spy)'>words</div>", "<table style='position:absolute;left:-500px'><tr><td background=https://t.example/spy>a</table>",
        "<div style='height:0;overflow:hidden'><table><tr><td><img src=https://t.example/spy width=50 height=50></table></div>"};
    for (int i = 0; i < COUNT(hiding); i++) for (int k = 0; k < 4; k++) {
        Buf b = {0};
        buf_fmt(&b, "<p>Hello</p>%s<p>and more</p>", hiding[i]);
        d = letter(b.p, NULL, k & 1, k & 2, 600);
        const char *url[4];
        CHECK(!was_asked("spy") && page_trackers(d) == 1 && page_tracker_urls(d, url, 4) == 1 && strstr(url[0], "spy") && !page_blocked_images(d), "nobody can see it, so it is never asked for: %s", hiding[i]);
        page_layout(d, 300, 1.5f);
        page_images_changed(d);
        page_layout(d, 900, 1);
        CHECK(!was_asked("spy") && page_trackers(d) == 1, "nor at another width: %s", hiding[i]);
        page_free(d);
        buf_free(&b);
    }
    for (int k = 0; k < 4; k++) {
        d = letter(NULL, "spies.eml", k & 1, k & 2, 600);
        for (char *line = asked_for.p; line && *line; line = strchr(line, '\n') + 1)
            CHECK(strstr(line, "product1.jpg") == strstr(line, "product") || str_starts(line, "https://img.tamta.example/m/spy-thin"), "a letter of spies: %.60s", line);
        CHECK(was_asked("product1.jpg") && (k & 2 || page_blocked_images(d) == 2), "and one honest picture");
        page_free(d);
    }
    // What can be seen is asked for, wherever it stands
    d = letter("<div style='width:300px;overflow:hidden'><img src=https://a.example/a width=900></div><table><tr><td background=https://a.example/b height=40>x<td><img src=https://a.example/c></table>"
               "<div style='position:relative;opacity:.5'><img src=https://a.example/d style='position:absolute;left:-20px'></div><span style='display:inline-block'><img src=https://a.example/e></span>"
               "<img src=https://a.example/f width=100% height=1><div style='float:left'><img src=https://a.example/g></div>", NULL, false, false, 600);
    CHECK(was_asked("/a") && was_asked("example/b") && was_asked("example/c") && was_asked("example/d") && was_asked("example/e") && was_asked("example/f") && was_asked("example/g") && page_blocked_images(d) == 7 &&
          !page_trackers(d), "seven honest pictures: %d kept back, %d trackers, asked %s", page_blocked_images(d), page_trackers(d), asked_for.p);
    page_free(d);
    d = letter("<style>.a{display:none}@media(max-width:480px){.a{display:block!important}}</style><img class=a src=https://t.example/small style='display:none'>x", NULL, false, true, 600);
    CHECK(!asked_for.n && !page_trackers(d), "a picture for narrow windows is neither asked for nor called a tracker");
    page_layout(d, 400, 1);
    CHECK(was_asked("small") && !page_trackers(d), "until the window is narrow");
    page_free(d);
}
static void test_accordion(void) { // 197
    Page *d = letter(NULL, "accordion.html", false, false, 600);
    CHECK(reads(d, "A year in the tin") && page_find(d, "less once it is open") == 1, "what a closed accordion holds can be read and found");
    page_free(d);
    d = letter("<style>.p{display:none;max-height:0;overflow:hidden}#c:checked~.t{display:none}#c:checked~.a{max-height:500px;opacity:1}.a{max-height:0;overflow:hidden;opacity:0}.x{display:none}#c:checked~.x{display:block}"
               "input:not(:checked)~.o{color:red}</style><input id=c type=checkbox style='display:none'><div class=p>preheader</div><div class=t>teaser</div><div class=a>answer</div><div class=x>✕</div><div class=o>o</div>",
               NULL, false, false, 600);
    CHECK(!reads(d, "preheader") && reads(d, "teaser") && reads(d, "answer") && !reads(d, "✕"), "opens what has words, hides nothing, and leaves alone what no click opens");
    CHECK(nth_node(d, T_div, 2)->st->max_h.kind == D_AUTO && nth_node(d, T_div, 4)->st->ink_src == 0xFFFF0000, "without a limit; and nothing is ticked");
    page_free(d);
}
static void test_accordion_quoted(void) {
    Buf page = {0}, b = {0};
    read_file("tests/html/real/accordion.html", &page);
    page_sanitize(page.p ? page.p : "", page.n, &b);
    Page *d = letter(b.p, NULL, false, false, 600);
    CHECK(reads(d, "A year in the tin"), "and goes along in an answer: %s", b.p);
    page_free(d);
    buf_free(&page);
    buf_free(&b);
}
static void test_dark_grounds(void) { // 223, 222, 224
    Page *d = letter(NULL, "body-background.html", true, false, 600);
    CHECK(!(d->tree.body->st->bg >> 24) && !d->tree.body->st->kept && pixel(d, 300, 5) == 0x263445, "no white sheet while the picture is not there: %06x", pixel(d, 300, 5));
    CHECK(page_blocked_images(d) == 1, "and it counts as kept back");
    allowed = true;
    page_images_changed(d);
    page_layout(d, 600, 1);
    CHECK(d->tree.body->st->kept && color_contrast(nth_node(d, T_p, 0)->st->color, 0xFFFFFFFF) > 4.5f, "with it, dark words on light paper");
    allowed = false;
    page_images_changed(d);
    page_free(d);
    d = letter("<img src=https://a.example/logo.png>", NULL, true, true, 600);
    CHECK(pixel(d, 1, 1) == 0xE6EBF0, "a logo with letters of middle tone on a clear ground gets a plate: %06x", pixel(d, 1, 1));
    page_free(d);
    d = letter("<img src=https://a.example/logo.png>", NULL, false, true, 600);
    CHECK(pixel(d, 1, 1) == 0xFFFFFF, "none in the light");
    page_free(d);
    d = letter(NULL, "clear-pictures.html", true, true, 600);
    const Box *face = d->leafs.v[1], *line = d->leafs.v[d->leafs.n - 1];
    CHECK(face->kind == BX_IMAGE && line->kind == BX_IMAGE && !face->pending, "a face, initials, a line");
    CHECK(pixel(d, 0, 35) == 0x263445 && pixel(d, 0, 100) == 0x263445, "faces and initials stand by themselves: %06x %06x", pixel(d, 0, 35), pixel(d, 0, 100));
    for (int y = 160; y < 200; y++) CHECK(pixel(d, 100, y) != 0xE6EBF0, "no plate behind a thin line");
    page_free(d);
    d = letter("<img src=https://a.example/logo.png style='border-radius:20px'>", NULL, true, true, 600);
    CHECK(pixel(d, -3, -3) == 0x263445 && pixel(d, 61, 1) == 0xE6EBF0, "the plate has the round of the picture");
    page_free(d);
    d = letter(NULL, "table-barcode.html", true, false, 600);
    CHECK(nth_node(d, T_table, 0)->code && nth_node(d, T_td, 0)->st->bg == 0xFF000000 && pixel(d, 5, 60) == 0xFFFFFF && pixel(d, 1, 60) == 0, "bars black on white: %06x %06x", pixel(d, 5, 60), pixel(d, 1, 60));
    page_free(d);
    d = letter("<table><tr><td bgcolor=#000000>a<td>b<td bgcolor=#000000>c<td>d<td bgcolor=#000000>e</table><table width=300><tr><td bgcolor=#000000 height=1></table>", NULL, true, false, 600);
    CHECK(!nth_node(d, T_table, 0)->code && !nth_node(d, T_table, 1)->code, "cells with words and lines are no bar code");
    page_free(d);
}
static void test_find(void) { // 277
    static const char *const T[][2] = {{NULL, "می‌خواهم"}, {NULL, "میخواهم"}, {"a 👨‍🚒 b ❤️ c", "👨‍🚒"}, {"a 👨‍🚒 b ❤️ c", "❤️"}, {"a 👨‍🚒 b ❤️ c", "❤ c"}, {"Donau&shy;dampf", "Donau\xC2\xAD" "dampf"}};
    for (int i = 0; i < COUNT(T); i++) {
        Page *d = letter(T[i][0], T[i][0] ? NULL : "persian.html", false, false, 600);
        CHECK(page_find(d, T[i][1]) == 1, "found: %s", T[i][1]);
        page_free(d);
    }
    Page *d = html("abc", 300);
    CHECK(!page_find(d, "\xE2\x80\x8C"), "nothing but a sign nobody sees");
    page_free(d);
}
// ── What leaves by copying (288) ────────────────────────────────
static Buf copied, copied_text;
static void copy_part(Page *d, const char *from, const char *to, bool alone) { // from the first word to the last; NULL: all
    copied.n = copied_text.n = 0;
    buf_add(&copied, "", 0), buf_add(&copied_text, "", 0);
    page_select_all(d);
    for (int i = 0; from && i < d->leafs.n; i++) {
        const Box *x = d->leafs.v[i];
        const char *at = x->kind == BX_TEXT ? strstr(x->t.text, from) : NULL;
        if (at) { d->sel_a = (Spot){i, (int)(at - x->t.text)}; break; }
    }
    for (int i = d->leafs.n - 1; to && i >= 0; i--) {
        const Box *x = d->leafs.v[i];
        const char *at = x->kind == BX_TEXT ? strstr(x->t.text, to) : NULL;
        if (at) { d->sel_b = (Spot){i, (int)(at - x->t.text + (int)strlen(to))}; break; }
    }
    if (alone) page_selection_clip(d, &copied), clip_pictures(&d->easel, &copied); else page_selection_html(d, &copied);
    page_selection_text(d, &copied_text);
}
static void copies(const char *in, const char *from, const char *to, const char *want, const char *text) {
    Page *d = letter(in, NULL, false, true, 600);
    copy_part(d, from, to, true);
    CHECK(str_eq(copied.p, want), "a copy of %s\n   is   %s\n   want %s", in, copied.p, want);
    CHECK(str_eq(copied_text.p, text), "the text of %s\n   is   <%s>\n   want <%s>", in, copied_text.p, text);
    page_free(d);
}
static void test_copies(void) {
    #define INVOICE "<table dir=rtl><tr><th>x<th>n<th>p<tr><td>t<td>2<td>6<tr><td>sum<td><td>6</table>"
    copies(INVOICE, NULL, NULL, "<table dir=\"rtl\"><tbody><tr><th style=\"font-weight:700;\">x</th><th style=\"font-weight:700;\">n</th><th style=\"font-weight:700;\">p</th></tr><tr><td>t</td><td>2</td><td>6</td></tr>"
           "<tr><td>sum</td><td></td><td>6</td></tr></tbody></table>", "x\tn\tp\nt\t2\t6\nsum\t\t6");
    copies(INVOICE, "2", "sum", "<table dir=\"rtl\"><tbody><tr><td></td><td>2</td><td>6</td></tr><tr><td>sum</td><td></td><td></td></tr></tbody></table>", "2\t6\nsum");
    copies(INVOICE, "sum", "sum", "<span dir=\"rtl\">sum</span>", "sum");
    copies("<table><tr><td><td>a<tr><td><td><tr><td colspan=2>b<td>c</table>", NULL, NULL,
           "<table><tbody><tr><td></td><td>a</td></tr><tr><td></td><td></td></tr><tr><td colspan=\"2\">b</td><td>c</td></tr></tbody></table>", "a\nb\t\tc");
    copies("<table><tr><td rowspan=2>a<td>b<tr><td>c</table>", NULL, NULL, "<table><tbody><tr><td rowspan=\"2\">a</td><td>b</td></tr><tr><td>c</td></tr></tbody></table>", "a\tb\n\tc");
    copies("<table><tr><td>a<td style='display:none'>x<td>b</table>", NULL, NULL, "<table><tbody><tr><td>a</td><td>b</td></tr></tbody></table>", "a\tb");
    copies("<p dir=rtl>abc</p><p>def</p>", NULL, NULL, "<p dir=\"rtl\">abc</p><p>def</p>", "abc\n\ndef");
    copies("<body dir=rtl><p>abc</p><p dir=ltr>def</p>", NULL, NULL, "<div dir=\"rtl\"><p>abc</p><p dir=\"ltr\">def</p></div>", "abc\n\ndef");
    // Links whole and clean, lists with their numbers, words that stand side by side by style alone
    copies("<p>See <a href='//a.example/x?utm_source=y&amp;k=1'>this</a></p>", NULL, NULL, "<p>See <a href=\"https://a.example/x?k=1\">this</a></p>", "See this");
    copies("<table><tr><td bgcolor=#000000><a href=https://a.example/ style='color:#ffffff;text-decoration:none'>Follow</a><td style='color:#ffffff'><a href=https://a.example/ style='color:#ffffff'>it</a></table>", NULL, NULL, // 298
           "<table><tbody><tr><td style=\"background-color:#000000;\"><a href=\"https://a.example/\" style=\"color:#ffffff;text-decoration:none;\">Follow</a></td>"
           "<td style=\"color:#ffffff;\"><a href=\"https://a.example/\" style=\"color:#ffffff;\">it</a></td></tr></tbody></table>", "Follow\tit");
    copies("<table style='text-align:left'><tr><th>a<th align=right>b<tr><td>c<td>d</table>", NULL, NULL, "<table style=\"text-align:left;\"><tbody><tr><th style=\"font-weight:700;text-align:left;\">a</th>"
           "<th style=\"font-weight:700;text-align:right;\">b</th></tr><tr><td>c</td><td>d</td></tr></tbody></table>", "a\tb\nc\td");
    copies("<ol><li>a<li>b<li value=7>c</ol>", "b", "c", "<ol start=\"2\"><li>b</li><li value=\"7\">c</li></ol>", "2. b\n7. c");
    copies("<ul style='list-style:none'><li>abc</ul>", "b", "b", "b", "b");
    copies("<div style='display:flex'><span>a</span><span>b</span></div><span style='display:block'>c</span>d", NULL, NULL, "<div><span>a</span> <span>b</span></div><span>c</span><br>d", "a b\nc\nd");
    copies("<table style='font-size:0'><tr><td><div style='font-size:16px'>a</div><div style='font-size:16px'>b</div></table>", NULL, NULL,
           "<div style=\"font-size:16.0px;\">a</div><div style=\"font-size:16.0px;\">b</div>", "a\nb");
    copies("<p>He said <q>yes</q>.</p>", NULL, NULL, "<p>He said <span>“yes”</span>.</p>", "He said “yes”.");
    // Words nobody can see are not smuggled along
    copies("<p>pay <span style='visibility:hidden'>not</span><span style='font-size:0'>one</span> now</p><div style='max-height:0;overflow:hidden'>hidden</div><div style='opacity:0'>clear</div><p>end</p>", NULL, NULL,
           "<p>pay  now</p><p>end</p>", "pay  now\n\nend");
    // Pictures: from the web by address, the letter's own with their pixels, those kept back by their description
    Page *d = letter("<p><img src='//a.example/p.png' width=30 alt=one><img src=cid:two width=40 alt='t\"wo'></p>", NULL, false, true, 600);
    copy_part(d, NULL, NULL, true);
    CHECK(strstr(copied.p, "<img src=\"https://a.example/p.png\" alt=\"one\" width=\"30\">") && strstr(copied.p, "<img src=\"data:image/jpeg;base64,/9j/") && strstr(copied.p, "alt=\"t&quot;wo\" width=\"40\">"), "pictures: %.200s", copied.p);
    copy_part(d, NULL, NULL, false);
    CHECK(strstr(copied.p, "src=\"cid:two\""), "an answer keeps their names: %s", copied.p);
    page_free(d);
    d = letter("<p>x<img src='https://a.example/p.png' width=30 alt=one></p>", NULL, false, false, 600);
    copy_part(d, NULL, NULL, true);
    CHECK(str_eq(copied.p, "<p>xone</p>"), "what is kept back here is not fetched by another program: %s", copied.p);
    page_free(d);
    // Every letter we have, copied and laid out again: the same words, pictures and links
    static const char *const dirs[] = {"tests/html", "tests/html/real"};
    for (int k = 0; k < 2; k++) {
        DIR *dir = opendir(dirs[k]);
        for (struct dirent *e; dir && (e = readdir(dir));) {
            char path[600];
            Buf b = {0}, was = {0};
            snprintf(path, sizeof path, "%s/%s", dirs[k], e->d_name);
            if (!str_ends(path, ".html") || !read_file(path, &b)) continue;
            d = letter(b.p, NULL, k, true, 700);
            if (page_has_quote(d)) page_toggle_quote(d), page_layout(d, 700, 1);
            copy_part(d, NULL, NULL, true);
            DocHit h;
            int links = 0, again = 0;
            while (page_link(d, links, &h)) links++;
            buf_add(&was, copied_text.p, copied_text.n);
            page_free(d);
            d = letter(copied.p, NULL, k, true, 700);
            if (page_has_quote(d)) page_toggle_quote(d), page_layout(d, 700, 1);
            copy_part(d, NULL, NULL, true);
            while (page_link(d, again, &h)) again++;
            size_t i = 0, j = 0;
            for (;;) { // white space aside
                while (i < was.n && (u8)was.p[i] <= ' ') i++;
                while (j < copied_text.n && (u8)copied_text.p[j] <= ' ') j++;
                if (i >= was.n || j >= copied_text.n || was.p[i] != copied_text.p[j]) break;
                i++, j++;
            }
            CHECK(i >= was.n && j >= copied_text.n && links == again, "%s copied and pasted: %d links, %d; from <%.40s> <%.40s>", path, links, again, was.p + MIN(i, was.n), copied_text.p + MIN(j, copied_text.n));
            page_free(d);
            buf_free(&b);
            buf_free(&was);
        }
        if (dir) closedir(dir);
    }
    buf_free(&copied);
    buf_free(&copied_text);
}
static void test_carousel(void) { // 290
    Page *d = letter(NULL, "carousel.html", false, false, 600);
    CHECK(was_asked("product1") && !was_asked("product2") && page_blocked_images(d) == 1, "what is ticked from the start counts: %s", asked_for.p);
    page_free(d);
    d = html("<style>input:not(:checked)~.o{color:red}#a:checked~.t{display:none}</style><input id=a type=checkbox checked><div class=o>o</div><div class=t>teaser</div>", 600);
    CHECK(nth_node(d, T_div, 0)->st->ink_src != 0xFFFF0000 && !reads(d, "teaser"), "both ways, as in a browser");
    page_free(d);
}
static void test_boxes(void) { // 194, 195, 229
    Page *d = letter(NULL, "head-row-left.html", false, false, 600);
    CHECK(nth_node(d, T_th, 0)->st->align == AL_LEFT && nth_node(d, T_th, 2)->st->align == AL_LEFT, "heads of tables stand where the letter says");
    page_free(d);
    d = html("<table width=300><tr><th>a<th align=right>b</table>", 600);
    CHECK(nth_node(d, T_th, 0)->st->align == AL_WK_CENTER && nth_node(d, T_th, 1)->st->align == AL_WK_RIGHT, "in the middle when it says nothing");
    page_free(d);
    d = letter(NULL, "spacer-max-height.html", false, false, 700);
    CHECK(d->root->h > 105, "a row of 32 px stays that high: %g", (double)d->root->h);
    page_free(d);
    d = html("<select><option>One<option selected>Two<option>Three</select><select><option>Four<option>Five</select>", 600);
    CHECK(reads(d, "Two") && reads(d, "Four") && !reads(d, "One") && !reads(d, "Three") && !reads(d, "Five"), "one choice of each");
    page_free(d);
    d = html("<p style='font-variant-numeric:tabular-nums'><b>1</b></p><div style='width:0;overflow:hidden'>hidden by width</div>", 600);
    CHECK(text_style(nth_node(d, T_b, 0)->st).tabular && d->root->h < 130, "figures of one width; words nobody sees are not cut up: %g", (double)d->root->h);
    page_free(d);
    d = html("<table width=100% style='table-layout:fixed'><tr><td style='padding:0 200px'>a</table>", 300);
    CHECK(page_width(d) <= 301, "a fixed table keeps its width: %g", (double)page_width(d));
    page_free(d);
    d = html("<div style='display:grid;grid-template-columns:repeat(2,1fr);gap:20px'><p style='margin:0'>a</p><p style='margin:0'>b</p><p style='margin:0;grid-column:1/-1'>c</p></div>", 420);
    const Box *g = d->root->first, *a = g->first, *b = a->next, *c = b->next;
    CHECK(a->y == b->y && fabsf(b->x - 220) < 1 && fabsf(a->w - 200) < 1 && c->y > a->y && fabsf(c->w - 420) < 1, "a grid of two columns: %g %g %g", (double)b->x, (double)a->w, (double)c->w);
    page_free(d);
}
static bool mono_holds(Page *d, const char *words) { // whether these words are set in letters of one width
    for (const Node *n = d->tree.body; n; n = node_next((Node *)n, d->tree.body))
        if (n->tag == T_TEXT && strstr(n->text, words)) return n->st->family == FAM_MONO;
    return false;
}
static bool stays_open(const char *text, const char *file) { Page *d = letter(text, file, false, false, 600); bool q = page_has_quote(d); page_free(d); return !q; }
static void test_histories(void) { // 225, 226, 220
    CHECK(!stays_open(NULL, "outlook-web-reply.html") && stays_open(NULL, "answers-between.html"), "Outlook on the web folds, answers in between do not");
    #define OWA "<div class=elementToProof>Yes, thank you.</div><div id=appendonsend></div><hr><div id=divRplyFwdMsg><b>From:</b> A<br><b>Sent:</b> today</div>"
    CHECK(stays_open(OWA "<p>When?</p><p><span style='color:rgb(192,0,0)'>At nine.</span></p><p>Where?</p>", NULL), "answers in red stay in sight");
    CHECK(stays_open(OWA "<p>When?</p><p class='x_a elementToProof'>At nine.</p><p>Where?</p>", NULL), "answers Outlook has marked, too");
    CHECK(!stays_open(OWA "<p>When?</p><p>Best, Ana</p>", NULL) && stays_open(OWA "<p>When?</p><p style='color:#1F497D'>Best, Ana</p>", NULL), "a letter that looks alike folds, one with a signature in blue does not");
    CHECK(!stays_open("<div>Да.</div><div>17.12.2026, 16:02, \"Мариам\" &lt;m@a.example&gt;:</div><blockquote><p>Билеты у вас?</p></blockquote>", NULL), "Yandex");
    CHECK(!stays_open("<div>Да.</div><blockquote>Четверг, 17 декабря 2026, 16:02 +04:00 от Мариам &lt;m@a.example&gt;:<br><div>Пришла?</div></blockquote>", NULL), "Mail.ru");
    #define NOTES "<table width=100%><tr><td><b>Ana &lt;a@b.example&gt;</b><p>17.12.2026 16:02<td><table><tr><td>To<td>Hubert<tr><td>Subject<td>Lift</table></table><tt>Is it working?</tt>"
    CHECK(stays_open("Yes.<br>" NOTES, NULL) && stays_open("Yes.<br>" NOTES "<br>At noon.", NULL), "Lotus Notes has no marks");
    static const char *const files[] = {"answers-between.html", "answers-blue.html", "answers-red-after-table.html", "answers-marked-after-table.html", "answers-notes.html", "answers-announced.html"};
    for (int i = 0; i < COUNT(files); i++) CHECK(stays_open(NULL, files[i]), "answers stay in sight: %s", files[i]);
    // Every way to set answers apart, and some words that announce them
    static const char *const ways[] = {"<p style='font-size:13pt'>ANSWER</p>",
        "<p style='color:red'>ANSWER</p>", "<p><font color=blue>ANSWER</font></p>", "<p><span style='color:#0070C0'>ANSWER</span></p>", "<p><span style='color:#00B050'>ANSWER</span></p>",
        "<p><span style='background:yellow;mso-highlight:yellow'>ANSWER</span></p>", "<p><b>ANSWER at nine</b></p>", "<p><i>ANSWER at nine</i></p>", "<p><u>1.</u> <mark>ANSWER</mark></p>",
        "<p><tt>ANSWER</tt></p>", "<p style='font-family:Georgia,serif'>ANSWER</p>", "<table><tr><td>a<td><font color=green>ANSWER</font></table>", "<style>.EmailStyle18{color:#1F497D}</style><p><span class=EmailStyle18>ANSWER</span></p>",
        "<table bgcolor=yellow><tr><td>ANSWER</table>", "<blockquote>Where?</blockquote><p>ANSWER</p>", "<p><ins>ANSWER</ins></p>"};
    for (int i = 0; i < COUNT(ways); i++) for (int k = 0; k < 2; k++) {
        Buf b = {0};
        buf_fmt(&b, OWA "<p>1. When does it leave?</p>%s%s", ways[i], k ? "<p>2. Is there a kitchen?</p>" : "");
        CHECK(stays_open(b.p, NULL), "an answer set apart stays in sight: %s", ways[i]);
        buf_free(&b);
    }
    CHECK(stays_open("<div class=elementToProof>See my answers below.</div><div id=appendonsend></div><hr><div id=divRplyFwdMsg><b>From:</b> A</div><p>When? At nine.</p>", NULL), "announced, though nothing marks them");
    CHECK(stays_open("<div>Fine.</div><div id=appendonsend></div><hr><div id=divRplyFwdMsg><b>From:</b> A</div><p>When? At nine.</p>", NULL), "an Outlook that marks nothing");
    CHECK(stays_open("Yes.<blockquote type=cite>When?<br><font color=red>At nine.</font><br>Where?</blockquote>", NULL), "an answer in another colour, typed into the quotation");
    static const char *const says[] = {"See my answers below.", "Antworten siehe unten.", "Mes réponses ci-dessous.", "Мои ответы ниже.", "ჩემი პასუხები ქვემოთ.", "See inside."};
    for (int i = 0; i < COUNT(says); i++) {
        Buf b = {0};
        buf_fmt(&b, "%s<blockquote type=cite>When?<br>At nine.<br>Where?</blockquote>", says[i]);
        CHECK(stays_open(b.p, NULL), "announced: %s", says[i]);
        buf_free(&b);
    }
    CHECK(stays_open(OWA "<p>When?</p><p style='font-family:Aptos;font-size:12pt'>At nine.</p><p>Where?</p>", NULL) && stays_open(OWA "<p>When?</p><p><font face=Arial>At nine.</font></p><p>Where?</p>", NULL),
          "answers in another font or size");
    CHECK(!stays_open("Yes.<blockquote type=cite>When? See <a href='https://a.example'>here</a>.<br><span style='color:#000'>Ana</span></blockquote>", NULL), "links and black are no other colour");
    // Whatever is folded has its button, and unfolds to all of it
    static const char *const folding[] = {NULL, "Yes.<table><tr><td><blockquote type=cite>Shall we?</blockquote></table>", "Yes.<table><tr><blockquote type=cite>Shall we?</blockquote><tr><td></table>",
        "Yes.<div style='display:none'><blockquote type=cite>Shall we?</blockquote></div><blockquote type=cite>Shall we?</blockquote>", "Yes.<span><b><blockquote type=cite>Shall we?</blockquote></b></span>",
        "<div>Yes.</div><div><br><blockquote type=cite>On 1 Jan 2026, at 10:00, Ana &lt;a@b.example&gt; wrote:<br></blockquote></div><blockquote type=cite><div>Shall we?</div></blockquote>",
        "Yes.<div style='display:flex'><blockquote type=cite>Shall we?</blockquote></div>", "Yes.<ul><li><blockquote type=cite>Shall we?</blockquote></ul>"};
    for (int i = 0; i < COUNT(folding); i++) {
        Page *f = letter(folding[i], folding[i] ? NULL : "iphone-reply.html", false, false, 600);
        const char *words = folding[i] ? "Shall we?" : "Where are you?";
        bool folded = false;
        Rect r = {0};
        CHECK(page_quote_button(f, &folded, &r) ? folded && r.w > 0 && !reads(f, words) : reads(f, words), "folded only with a button: %s", folding[i] ? folding[i] : "iPhone");
        CHECK(i || page_has_quote(f), "the iPhone's history folds");
        if (page_has_quote(f)) page_toggle_quote(f), page_layout(f, 600, 1);
        CHECK(reads(f, words), "and can be read: %s", folding[i] ? folding[i] : "iPhone");
        page_free(f);
    }
    CHECK(stays_open("<p>He wrote:</p><blockquote>Two is enough.<br>At 16:02.</blockquote>", NULL), "an ordinary quotation");
    Page *d = letter(NULL, "drawing.txt", false, false, 600);
    CHECK(mono_holds(d, "server") && mono_holds(d, "report.txt") && !mono_holds(d, "Here is the plan"), "a drawing in letters of one width");
    page_free(d);
    const char *patch = "Mend it.\n\n- one\n- two\n\n-----\nTitle\n-----\n\ndiff --git a/x.c b/x.c\n@@ -1,3 +1,3 @@\n int a;\n \n-int b;\n+int c;\n-- \n2.43";
    DocOptions o = options(false);
    d = page_text(patch, strlen(patch), false, &o);
    page_layout(d, 600, 1);
    CHECK(mono_holds(d, "@@ -1,3") && mono_holds(d, "+int c") && !mono_holds(d, "- one") && !mono_holds(d, "Title") && !mono_holds(d, "2.43"), "a patch to its end, and nothing else");
    page_free(d);
    Buf b = {0};
    const char *t = "<table style='border:1px solid #4472C4;border-collapse:collapse'><tr><td style='border:dashed red 2px'>a</table>";
    page_sanitize(t, strlen(t), &b);
    CHECK(b.p && strstr(b.p, "border:1px solid #4472C4") && strstr(b.p, "border:dashed red 2px"), "a quoted table keeps its lines: %s", b.p);
    buf_free(&b);
}
static void test_styles_interned(void) { // 189: the same style is found again, whatever lay in memory before
    Buf b = {0};
    for (int i = 0; i < 400; i++) buf_str(&b, "<p style='margin:3px;padding:1px 2px;width:50%;background-size:3px 4px;border:1px solid red'><b>x</b></p>");
    Page *d = html(b.p, 600);
    const Style *p = nth_node(d, T_p, 0)->st, *in = nth_node(d, T_b, 0)->st;
    bool same = true;
    for (Node *n = d->tree.body; n; n = node_next(n, d->tree.body)) same &= (n->tag != T_p || n->st == p) && (n->tag != T_b || n->st == in);
    CHECK(same, "one style for the same declarations");
    page_free(d);
    buf_free(&b);
}

int main(int argc, char **argv) {
    font_init();
    square = image_new(80, 80);
    memset(square->px, 0xFF, 80 * 80 * 4);
    square->opaque = true;
    logo = image_new(120, 40);
    for (int i = 0; i < 120 * 40; i++) logo->px[i] = i % 120 > 10 && i % 5 == 0 ? (i % 120 < 80 ? 0xFFF59E0B : 0xFF0F766E) : 0; // a third of it green, the rest a bright sign
    if (argc > 1 && !strcmp(argv[1], "bench")) { bench(); return 0; }
    if (argc > 1 && !strcmp(argv[1], "file") && argc > 2) { // one letter, as the fuzzer treats it
        Buf b = {0};
        read_file(argv[2], &b);
        exercise(b.p ? b.p : "", b.n, false);
        exercise(b.p ? b.p : "", b.n, true);
        buf_free(&b);
        return failed != 0;
    }
    if (argc > 1 && !strcmp(argv[1], "fuzz")) {
        if (argc > 3) seed = strtoull(argv[3], NULL, 10) | 1;
        fuzz(argc > 2 ? atof(argv[2]) : 60);
        return failed != 0;
    }
    test_tree();
    test_cascade();
    test_layout();
    test_grown();
    test_shrunk();
    test_dark();
    test_links();
    test_quotes();
    test_hits();
    test_select();
    test_sanitize();
    test_trackers();
    test_accordion();
    test_accordion_quoted();
    test_dark_grounds();
    test_boxes();
    test_find();
    test_copies();
    test_carousel();
    test_histories();
    test_styles_interned();
    test_as_text();
    test_wide();
    test_lines_apart();
    test_slow();
    image_free(square);
    image_free(logo);
    buf_free(&asked_for);
    printf("%d passed, %d failed\n", passed, failed);
    return failed != 0;
}
