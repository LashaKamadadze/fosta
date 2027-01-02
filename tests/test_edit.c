// uses: base/base.c sys/box_image.c base/loop.c draw/*.c font/*.c wl/*.c ui/*.c crypto/base64.c crypto/hash.c
// The editor: what editing does to text, HTML and selection, by commands and
// by keys and pointer in a window; random edits against its invariants with
// undo back to the start; HTML from outside; speed; pictures of a letter.
// SHOTS=dir keeps the pictures. ROUNDS=n more random edits, SEED=n begins there.
#include "steady.h"
#include "crypto/crypto.h"
#include "sys/a11y.h"
#include "ui/edit_int.h"
#include "ui/ui_impl.h"
#include "wl/plat.h"
#include "toolkit_alone.h"
#include <unistd.h>

static int bad, checks;
// The application's part: no other language, nobody reads the screen
const char *tr(const char *english) { return english; }
void a11y_start(void (*w)(void *), A11yAct act, void *user) { (void)w; (void)act; (void)user; }
bool a11y_active(void) { return false; }
void a11y_gone(void *w) { (void)w; }
void a11y_say(const char *text, bool urgent) { (void)text; (void)urgent; }
void a11y_frame(void *w, const char *title, float ww, float h, bool active, const A11yNode *nodes, int n, u64 focus) {
    (void)w; (void)title; (void)ww; (void)h; (void)active; (void)nodes; (void)n; (void)focus;
}
#define CHECK(c, ...) do { checks++; if (!(c)) { bad++; printf("%s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); puts(""); } } while (0)
static bool same(int line, const char *what, const char *got, const char *want) {
    checks++;
    if (str_eq(got, want)) return true;
    bad++;
    int k = 0;
    if (strlen(want) > 300) { while (got[k] && got[k] == want[k]) k++; k = MAX(0, k - 60); }
    printf("%s:%d: %s\n   got  %.300s\n   want %.300s\n", __FILE__, line, what, got + k, want + k);
    return false;
}

// ── Without a window ────────────────────────────────────────────
static Editor *e;
static char *take(void (*fn)(Editor *, Buf *), Editor *of) { // in a few buffers that go round
    static Buf b[6];
    static int i;
    Buf *o = &b[i++ % 6];
    if (!of) { for (int k = 0; k < 6; k++) buf_free(&b[k]); return NULL; }
    o->n = 0;
    buf_add(o, "", 0);
    fn(of, o);
    return o->p;
}
#define TEXT() take(editor_text, e)
#define HTML() take(editor_html, e)
#define IS(t) (same(__LINE__, "text", TEXT(), t), sound(__LINE__))
#define ISH(t) (same(__LINE__, "html", HTML(), t), sound(__LINE__))
#define SEL(a, b) do { int x_, y_; editor_selection(e, &x_, &y_); CHECK(x_ == (a) && y_ == (b), "selection %d..%d, not %d..%d", x_, y_, a, b); } while (0)
static void sound(int line) { const char *w = editor_broken(e); checks++; if (w) { bad++; printf("line %d: %s\n", line, w); } }
static void new_text(bool rich, const char *s) {
    editor_free(e);
    e = editor_new(rich);
    editor_set_text(e, s, -1);
}
static void new_html(const char *s) {
    editor_free(e);
    e = editor_new(true);
    editor_set_html(e, s, -1);
}
static void at_(int from, int to) { editor_select(e, from, to); }
static void types(const char *s) { // one character after the other
    for (const char *p = s, *end = s + strlen(s); p < end;) {
        int n = text_next_cluster(p, (int)(end - p), 0);
        e->now += .1;
        if (*p == '\n') cmd_enter(e, false);
        else cmd_type(e, p, n);
        p += n;
    }
}

static void test_typing(void) {
    new_text(false, "");
    CHECK(editor_empty(e), "a new editor is empty");
    types("hello"); IS("hello"); SEL(5, 5);
    cmd_backspace(e, false); IS("hell");
    at_(1, 3); types("i"); IS("hil"); SEL(2, 2);
    cmd_delete(e, false); IS("hi");
    types("\nthere"); IS("hi\nthere"); SEL(8, 8);
    at_(3, 3); cmd_backspace(e, false); IS("hithere"); SEL(2, 2);
    at_(2, 2); cmd_enter(e, false); at_(2, 2); cmd_delete(e, false); IS("hithere");
    editor_insert_text(e, "a\r\nb\rc\x01\x7F\xFF", -1); IS("hia\nb\nc\xEF\xBF\xBDthere");
    // Words
    new_text(false, "one two,  don't 3.14 stop");
    at_(25, 25); cmd_backspace(e, true); IS("one two,  don't 3.14 ");
    cmd_backspace(e, true); IS("one two,  don't ");
    cmd_backspace(e, true); IS("one two,  ");
    cmd_backspace(e, true); IS("one ");
    at_(0, 0); cmd_delete(e, true); IS(" ");
    new_text(false, "日本語テスト mixed");
    at_(0, 0); cmd_delete(e, true); IS("テスト mixed");
    // Characters as people see them
    new_text(false, "a👨‍👩‍👧‍👦b🇬🇪c👍🏽e\xCC\x81z");
    at_((int)strlen(e->doc.v[0]->s), -1); editor_select(e, 1000, 1000);
    cmd_backspace(e, false); cmd_backspace(e, false); IS("a👨‍👩‍👧‍👦b🇬🇪c👍🏽");
    cmd_backspace(e, false); cmd_backspace(e, false); cmd_backspace(e, false); IS("a👨‍👩‍👧‍👦b");
    cmd_backspace(e, false); cmd_backspace(e, false); IS("a");
    new_text(false, "ქართული");
    at_(3, 3); cmd_delete(e, false); IS("ქრთული"); SEL(3, 3);
    at_(4, 4); SEL(3, 3); // never inside a character
}
static void test_undo(void) {
    new_text(false, "");
    types("one two three"); editor_undo(e); IS("one two "); editor_undo(e); IS("one "); editor_undo(e); IS("");
    editor_undo(e); IS("");
    editor_redo(e); IS("one "); SEL(4, 4); editor_redo(e); editor_redo(e); IS("one two three"); SEL(13, 13);
    editor_redo(e); IS("one two three");
    cmd_backspace(e, false); cmd_backspace(e, false); IS("one two thr");
    editor_undo(e); IS("one two three");
    cmd_backspace(e, false); types("X"); editor_redo(e); IS("one two threX");
    editor_undo(e); IS("one two thre"); editor_undo(e); IS("one two three");
    e->now += 5; types("!"); e->now += 5; types("?"); editor_undo(e); IS("one two three!");
    u64 v = editor_version(e);
    at_(2, 2); CHECK(v == editor_version(e), "moving the cursor is not an edit");
    editor_undo(e); CHECK(v != editor_version(e), "undo is one");
    new_text(true, "abc def");
    at_(0, 3); editor_toggle(e, ST_BOLD); ISH("<div><b>abc</b> def</div>"); SEL(0, 3);
    editor_undo(e); ISH("<div>abc def</div>"); SEL(0, 3);
    editor_redo(e); ISH("<div><b>abc</b> def</div>");
    at_(0, 7); types("z"); IS("z"); editor_undo(e); ISH("<div><b>abc</b> def</div>"); SEL(0, 7);
}
static void test_styles(void) {
    new_text(true, "one two three");
    at_(4, 7); editor_toggle(e, ST_ITALIC); editor_toggle(e, ST_UNDERLINE);
    ISH("<div>one <i><u>two</u></i> three</div>");
    CHECK(editor_style(e).flags == (ST_ITALIC | ST_UNDERLINE), "flags of the selection");
    at_(0, 7); CHECK(!editor_style(e).flags, "only what all of it has");
    editor_toggle(e, ST_ITALIC); ISH("<div><i>one <u>two</u></i> three</div>");
    editor_toggle(e, ST_ITALIC); ISH("<div>one <u>two</u> three</div>");
    at_(4, 7); editor_clear_format(e); ISH("<div>one two three</div>");
    editor_set_color(e, 0xFFC8385A, 0); editor_set_size(e, 20);
    ISH("<div>one <span style=\"color:#c8385a;font-size:20px\">two</span> three</div>");
    CHECK(editor_style(e).color == 0xFFC8385A && editor_style(e).size == 20, "colour and size are told");
    editor_set_color(e, 1, 0xFFFFF176); editor_set_size(e, 0);
    ISH("<div>one <span style=\"background-color:#fff176\">two</span> three</div>");
    editor_set_color(e, 0, 1); ISH("<div>one two three</div>");
    // For what is typed next
    new_text(true, "");
    types("a"); editor_toggle(e, ST_BOLD); CHECK(editor_style(e).flags == ST_BOLD, "chosen before typing");
    types("b"); editor_toggle(e, ST_BOLD); types("c"); ISH("<div>a<b>b</b>c</div>");
    at_(2, 2); types("x"); ISH("<div>a<b>bx</b>c</div>");
    new_text(true, ""); editor_toggle(e, ST_BOLD); types("a\nb"); ISH("<div><b>a</b></div>\n<div><b>b</b></div>");
    // Links
    new_text(true, "see here now");
    at_(4, 8); editor_set_link(e, "fosta.ge/x?a=1&b=2");
    ISH("<div>see <a href=\"https://fosta.ge/x?a=1&amp;b=2\">here</a> now</div>");
    at_(6, 6); CHECK(str_eq(editor_style(e).link, "https://fosta.ge/x?a=1&b=2") && editor_style(e).flags & ST_LINK, "the link under the cursor");
    at_(8, 8); types("!"); ISH("<div>see <a href=\"https://fosta.ge/x?a=1&amp;b=2\">here</a>! now</div>");
    at_(5, 5); editor_set_link(e, NULL); ISH("<div>see here! now</div>");
    at_(4, 8); editor_set_link(e, "javascript:alert(1)"); ISH("<div>see here! now</div>");
    editor_set_link(e, "nino@example.org"); ISH("<div>see <a href=\"mailto:nino@example.org\">here</a>! now</div>");
    at_(0, 0); editor_set_link(e, "https://a.org"); ISH("<div><a href=\"https://a.org\">https://a.org</a>see <a href=\"mailto:nino@example.org\">here</a>! now</div>");
}
static void test_paragraphs(void) {
    new_text(true, "one\ntwo\nthree");
    at_(0, 6); editor_set_para(e, P_BULLET);
    ISH("<ul style=\"margin:0;padding-left:24px\"><li>one</li>\n<li>two</li></ul><div>three</div>");
    CHECK(editor_para(e).kind == P_BULLET, "kind");
    at_(5, 5); editor_indent(e, 1); CHECK(editor_para(e).level == 1, "level");
    ISH("<ul style=\"margin:0;padding-left:24px\"><li>one<ul style=\"margin:0;padding-left:24px\"><li>two</li></ul></li></ul><div>three</div>");
    editor_indent(e, 1); CHECK(editor_para(e).level == 1, "an item goes only one deeper than the one above");
    CHECK(cmd_tab(e, true) && editor_para(e).level == 0, "Shift+Tab");
    at_(3, 3); CHECK(cmd_tab(e, false) && editor_para(e).level == 0, "the first item stays, Tab is used");
    at_(0, 6); editor_set_para(e, P_NUMBER);
    ISH("<ol style=\"margin:0;padding-left:24px\"><li>one</li>\n<li>two</li></ol><div>three</div>");
    editor_set_para(e, P_NUMBER); ISH("<div>one</div>\n<div>two</div>\n<div>three</div>");
    editor_set_para(e, P_QUOTE); CHECK(editor_para(e).kind == P_QUOTE && editor_para(e).level == 0, "a quote");
    ISH("<blockquote style=\"margin:0;padding-left:14px;border-left:2px solid #c5ccd6\">\n<div>one</div>\n<div>two</div>\n</blockquote>\n<div>three</div>");
    editor_set_para(e, P_QUOTE); ISH("<div>one</div>\n<div>two</div>\n<div>three</div>");
    at_(5, 5); editor_set_para(e, P_H1); editor_align(e, 0);
    ISH("<div>one</div>\n<h1 style=\"margin:20px 0 8px;font-size:28px;line-height:1.3;text-align:center\">two</h1>\n<div>three</div>");
    CHECK(editor_para(e).align == 0, "align");
    // Enter
    at_(7, 7); types("\n"); CHECK(editor_para(e).kind == P_BODY, "after a heading comes text");
    new_text(true, "item"); editor_set_para(e, P_BULLET); at_(4, 4);
    types("\nsub"); cmd_tab(e, false); types("\n"); CHECK(editor_para(e).level == 1, "the list goes on");
    types("\n"); CHECK(editor_para(e).kind == P_BULLET && editor_para(e).level == 0, "an empty item goes up a level");
    types("\n"); CHECK(editor_para(e).kind == P_BODY, "and then leaves the list"); IS("item\nsub\n");
    new_text(true, "ab"); editor_set_para(e, P_BULLET); at_(0, 0);
    cmd_backspace(e, false); CHECK(editor_para(e).kind == P_BODY, "Backspace turns an item into text"); IS("ab");
    new_text(true, "q"); editor_set_para(e, P_QUOTE); at_(1, 1); types("\n"); CHECK(editor_para(e).kind == P_QUOTE, "the quote goes on");
    types("\n"); CHECK(editor_para(e).kind == P_BODY, "an empty line leaves it"); IS("q\n");
    new_text(true, "a\nb"); at_(0, 1); editor_set_para(e, P_H2); at_(2, 2); cmd_backspace(e, false); IS("ab"); CHECK(editor_para(e).kind == P_H2, "joined to the heading");
    new_text(true, "\nhead"); at_(1, 1); editor_set_para(e, P_H2); cmd_backspace(e, false); IS("head"); CHECK(editor_para(e).kind == P_H2, "the empty line went, not the heading");
    new_text(true, "ab"); at_(1, 1); cmd_enter(e, true); ISH("<div>a<br>b</div>"); IS("a\nb"); CHECK(e->doc.n == 1, "a soft line end");
    // Rules and code
    new_text(true, "ab"); at_(1, 1); editor_insert_rule(e); types("c");
    ISH("<div>a</div>\n<hr style=\"border:0;border-top:1px solid #c5ccd6;margin:12px 0\">\n<div>cb</div>");
    at_(3, 3); cmd_backspace(e, false); ISH("<div>a</div>\n<div>cb</div>");
    new_text(true, "x"); editor_set_para(e, P_CODE); at_(1, 1); types("\n  y <z>\nw");
    IS("x\n  y <z>\n  w");
    CHECK(strstr(HTML(), "white-space:pre-wrap\">x\n  y &lt;z&gt;\n  w</pre>") != NULL, "code: %s", HTML());
    types("\n"); cmd_tab(e, true); types("\n"); CHECK(editor_para(e).kind == P_BODY, "an empty line leaves the code");
}
static void test_markdown(void) {
    new_text(true, ""); types("# Title"); IS("Title"); CHECK(editor_para(e).kind == P_H1, "heading");
    new_text(true, ""); types("### x"); CHECK(editor_para(e).kind == P_H3, "heading 3");
    new_text(true, ""); types("- a\nb"); IS("a\nb"); CHECK(editor_para(e).kind == P_BULLET, "bullets");
    new_text(true, ""); types("- "); editor_undo(e); IS("- "); CHECK(editor_para(e).kind == P_BODY, "undo gives back what was typed");
    new_text(true, ""); types("3. a\nb"); CHECK(strstr(HTML(), "<ol start=\"3\"") != NULL, "a list from 3: %s", HTML()); IS("a\nb");
    new_text(true, ""); types("> q"); CHECK(editor_para(e).kind == P_QUOTE, "quote");
    new_text(true, ""); types("```\nint x;"); CHECK(editor_para(e).kind == P_CODE, "code"); IS("int x;");
    new_text(true, ""); types("---\nx"); CHECK(str_starts(HTML(), "<hr"), "rule: %s", HTML());
    new_text(true, ""); types("a **bold** b"); ISH("<div>a <b>bold</b> b</div>");
    new_text(true, ""); types("a *it* _u_ ~~s~~ b"); ISH("<div>a <i>it</i> <i>u</i> <s>s</s> b</div>");
    new_text(true, ""); types("`x*y*` z"); ISH("<div><code style=\"font-family:monospace;background-color:#eef1f4;border-radius:3px;padding:1px 4px\">x*y*</code> z</div>");
    new_text(true, ""); types("[our site](fosta.ge) ok"); ISH("<div><a href=\"https://fosta.ge\">our site</a> ok</div>");
    new_text(true, ""); types("2*3*4 snake_case_name ** x **"); ISH("<div>2*3*4 snake_case_name ** x **</div>");
    new_text(true, ""); types("[x](javascript:1) "); ISH("<div>[x](javascript:1)&nbsp;</div>");
    new_text(true, ""); editor_set_markdown(e, false); types("# a **b** "); ISH("<div># a **b**&nbsp;</div>");
    // Links by themselves
    new_text(true, ""); types("see https://a.org/x(1). or www.b.ge, me@c.org\n");
    ISH("<div>see <a href=\"https://a.org/x(1)\">https://a.org/x(1)</a>. or <a href=\"https://www.b.ge\">www.b.ge</a>, <a href=\"mailto:me@c.org\">me@c.org</a></div>\n<div><br></div>");
    new_text(true, ""); types("no.link here 3.5 a@b "); CHECK(!strstr(HTML(), "<a "), "not links: %s", HTML());
    new_text(false, ""); types("# **a** www.b.ge "); IS("# **a** www.b.ge ");
}

// ── HTML ────────────────────────────────────────────────────────
static void steady(int line) { // out, in and out again is the same
    char *first = xstrdup(HTML()), *text = xstrdup(TEXT());
    Editor *was = e;
    e = editor_new(true);
    editor_set_html(e, first, -1);
    same(line, "html after a round trip", HTML(), first);
    Buf t = {0}, g = {0};
    for (int k = 0; k < 2; k++) // fixed spaces may have become plain ones
        for (const char *s = k ? TEXT() : text; *s; s++) if ((u8)s[0] == 0xC2 && (u8)s[1] == 0xA0) { buf_ch(k ? &g : &t, ' '); s++; } else buf_ch(k ? &g : &t, *s);
    const char *a = t.p ? t.p : "", *b = g.p ? g.p : "";
    if (strcmp(a, b) && strcmp(a, " ") && !strstr(a, "\n \n") && !str_starts(a, " \n") && !str_ends(a, "\n ") && !strstr(a, "\t ") && !strstr(a, " \t")) same(line, "text after a round trip", b, a);
    sound(line);
    buf_free(&t); buf_free(&g);
    editor_free(e);
    e = was;
    free(first);
    free(text);
}
#define IN(html, text) (new_html(html), IS(text), steady(__LINE__))
static void test_html(void) {
    IN("<p>One</p><p>Two</p>", "One\n\nTwo");
    IN("<p style='margin:0'>One</p><p style='margin:0'>Two</p>", "One\nTwo");
    IN("a  \n b<br>c<br><br>d", "a b\nc\n\nd");
    IN("<div>a</div><div><br></div><div>b</div>", "a\n\nb");
    IN("x &amp;&lt;&#8364;&#x10D0;&eacute;&nbsp;y &bogus; &#128;", "x &<€აé\xC2\xA0y &bogus; €");
    IN("a &nbsp; b", "a   b");
    IN("<b>b<i>bi</b>i</i> n", "bbii n");
    IN("<ul><li>a<li>b<ul><li>c</ul><li>d</ul>e", "a\nb\nc\nd\ne");
    IN("<ol><li><p>a</p><p>b</p></li><li>c</li></ol>", "a\nb\nc");
    CHECK(strstr(HTML(), "<li>a<div>b</div></li>") != NULL, "a second paragraph stays in its item: %s", HTML());
    IN("<blockquote>a<blockquote>b</blockquote></blockquote>c", "a\nb\nc");
    IN("<table border=1><tr><td>1<td>2<tr><td>3</table>", "1\t2\n3\t\n");
    IN("<table><tr><td><table><tr><td>lay</td><td>out</td></tr></table></td></tr></table>", "lay\tout\n");
    IN("<table><tr><td>only</td></tr><tr><td>text</td></tr></table>", "only\ntext");
    IN("<script>evil()</script><style>x{}</style><title>t</title>ok<iframe>no</iframe>", "ok");
    IN("<a href='javascript:x'>a</a><a href=https://b.org>b</a><img src=file:///etc/passwd>", "ab");
    CHECK(!strstr(HTML(), "javascript") && !strstr(HTML(), "file:") && strstr(HTML(), "href=\"https://b.org\""), "links: %s", HTML());
    IN("<pre>\na\n  b\n</pre>c", "a\n  b\nc");
    IN("<h2>H</h2>text<hr>more", "H\ntext\n\nmore");
    IN("<font color=red size=5>r</font><span style='font-weight:700;FONT-SIZE:12pt'>b</span>", "rb");
    ISH("<div><span style=\"color:#ff0000;font-size:24px\">r</span><span style=\"font-size:16px\"><b>b</b></span></div>");
    IN("<p align=center>c</p><div style='text-align:right'>r</div>", "c\n\nr");
    IN("<!-- a --><!DOCTYPE x><?php ?><o:p>w</o:p><unknown>x</unknown> < 3 <", "wx < 3 <");
    IN("<div style='display:none'>hidden</div>seen<img src='http://t/x' width=1 height=1>", "seen");
    IN("<b style='font-weight:normal'><p>docs</p></b>", "docs");
    IN("", "");
    IN("<td>loose</td></tr></table></div>text", "loose\ntext");
    IN("<p class=MsoListParagraph style='mso-list:l0 level1 lfo1'><span style='mso-list:Ignore'>·</span>w</p>", "w");
    CHECK(editor_para(e).kind == P_BULLET, "Word's lists");
    new_html("<img src=\"cid:abc@x\" width=\"200\" alt=\"A &quot;cat&quot;\">");
    ISH("<div><img src=\"cid:abc@x\" alt=\"A &quot;cat&quot;\" width=\"200\" style=\"max-width:100%;height:auto\"></div>");
    CHECK(editor_para(e).kind == P_IMAGE, "a paragraph that is a picture");
    steady(__LINE__);
    // Text for people
    new_html("<ol><li>a<li><a href='https://x.org/y'>b</a></ol><blockquote>q<br>r</blockquote><hr><table border=1><tr><td>1<td>2</table>");
    same(__LINE__, "plain", take(editor_plain, e), "1. a\n2. b <https://x.org/y>\n> q\n> r\n----------\n1\t2\n");
    // Hostile
    Buf b = {0};
    for (int i = 0; i < 20000; i++) buf_str(&b, "<div><b><ul><table><tr><td>");
    buf_str(&b, "deep");
    new_html(b.p); sound(__LINE__); CHECK(strstr(TEXT(), "deep") != NULL, "deep nesting");
    b.n = 0;
    for (int i = 0; i < 100000; i++) buf_str(&b, "<a href=\"x ");
    double t = work_s();
    new_html(b.p); sound(__LINE__); t = work_s() - t; CHECK(t < 2, "quotes without an end take %.1f s", t);
    static const char bits[][48] = {"<", ">", "\"", "'", "=", "&", "<p", "</", "<td>", "<tr>", "<table border=1>", "</table>", "<li>", "<ul>", "</ul>", "<b>", "</b>", "a ", "&#", "x;",
        "<pre>", "</pre>", "\n", "<img src=", "cid:x ", "style=", "<br>", "<blockquote>", "</div>", "<!--", "-->", "\xFF", "\xF0\x9F", "é", "<span style='color:", "red;'>", "<hr>", "<ol start=7>",
        "<sup>", "</sup>", "<sub>", "<td rowspan=2>", "<td rowspan=0 colspan=2>", "<td bgcolor=#036>", "<div style='background:#036;color:#fff'>", "<div style='white-space:pre-wrap'>", "  \n "};
    srand(7);
    for (int i = 0; i < 1500; i++) {
        b.n = 0;
        for (int k = rand() % 60; k >= 0; k--) buf_str(&b, bits[rand() % COUNT(bits)]);
        new_html(b.p);
        const char *w = editor_broken(e);
        int was = bad;
        if (w) { bad++; printf("%s: %s\n", w, b.p); }
        steady(__LINE__);
        if (bad != was) { printf("from: %s\n", b.p); break; }
    }
    checks++;
    buf_free(&b);
}
#define HAS(what) CHECK(strstr(HTML(), what) != NULL, "%s is not in %s", what, HTML())
#define PLAIN(want) same(__LINE__, "plain", take(editor_plain, e), want)
static void paste_in(const char *s) { new_text(true, ""); put_html(e, s, -1, true); sound(__LINE__); }
static void test_grounds(void) { // 753: words never go without the ground that their colour was made for
    static const char head[] = "<table><tr><td bgcolor=\"#003366\" style=\"color:#fff\">Order</td></tr></table>";
    IN(head, "Order"); HAS("background-color:#003366"); HAS("color:#ffffff");
    IN("<div style='background:#036'><div style='color:#fff'>a</div><ul><li><span style='color:#fff'>b</span></ul></div>", "a\nb");
    CHECK(at(e, 0)->ground == 0xFF003366 && at(e, 1)->ground == 0xFF003366, "of everything in it");
    IN("<table border=1><tr><td bgcolor=003366><font color=white>1</font><td>2</table>", "1\t2\n"); HAS("vertical-align:top;background-color:#003366");
    // Without a ground of its own nobody could read it: then the ink gives way, and the writer sees that as well
    new_html("<div style='color:#ffffff'>white</div>"); CHECK(!strstr(HTML(), "color:#ffffff"), "white on white goes out: %s", HTML());
    new_html("<h2 style='background:#222;color:#eee'>dark</h2>"); HAS("background-color:#222222"); HAS("color:#eeeeee"); steady(__LINE__);
    new_html("<div style='background:#036'>black on dark blue</div>"); CHECK(strstr(HTML(), "<span style=\"color:#") != NULL, "no ink is black in every program: %s", HTML());
    new_html("<a href=https://b.org style='background:#036;color:#fff'>Pay</a>"); HAS("color:#ffffff;background-color:#003366"); steady(__LINE__); // a button
    // Pasted: the greys of a page stay behind, and what was light on a dark one can be read on ours
    paste_in("<div style='background-color:#1f1f1f;color:#ccc'><span style='color:#dcdcaa'>print</span> x</div>");
    CHECK(!at(e, 0)->ground && !strstr(HTML(), "#dcdcaa") && !strstr(HTML(), "#cccccc") && strstr(HTML(), "</span> x"), "from a dark editor: %s", HTML());
    paste_in(head); HAS("background-color:#003366"); HAS("color:#ffffff");
    // It can be taken away: clearing the look, Enter on an empty line
    new_html(head); at_(0, 5); editor_clear_format(e); ISH("<div>Order</div>"); editor_undo(e); HAS("background-color:#003366");
    at_(5, 5); types("\n\nplain"); IS("Order\nplain"); CHECK(!at(e, 1)->ground, "a way out of it"); steady(__LINE__);
    new_html(head); at_(5, 5); types(" 7"); HAS("Order 7</span>"); steady(__LINE__);
}
static void test_scripts(void) { // 754: 10²³ is not 1023
    IN("6 × 10<sup>23</sup> H<sub>2</sub>O", "6 × 1023 H2O");
    ISH("<div>6 × 10<sup>23</sup> H<sub>2</sub>O</div>"); PLAIN("6 × 10²³ H₂O");
    IN("x<span style='vertical-align:super;font-size:70%'>n+1</span>", "xn+1"); ISH("<div>x<sup>n+1</sup></div>"); PLAIN("xⁿ⁺¹");
    new_html("a<sub>max</sub> b<sup>−1</sup> c<sup>[4]</sup> d<sup><b>1</b>2</sup> <a href='https://b.org'>e<sup>2</sup></a>"); PLAIN("a_(max) b⁻¹ c[4] d¹² e² <https://b.org>"); steady(__LINE__);
    new_html("the 1<sup>st</sup>, x<sup>T</sup>"); PLAIN("the 1st, x^(T)");
    paste_in("10<sup>6</sup>"); ISH("<div>10<sup>6</sup></div>"); types(" cells"); ISH("<div>10<sup>6</sup> cells</div>"); // one gets out of it
    at_(3, 3); types("7"); ISH("<div>10<sup>6</sup>7 cells</div>"); editor_undo(e);
    new_html("x<sup>12</sup>"); at_(2, 2); types("0"); ISH("<div>x<sup>102</sup></div>");
}
static void test_spans(void) { // 755: what stands beside a cell of two rows stays in its column
    IN("<table border=1><tr><td rowspan=2>Ana<td>Mon<td>10<tr><td>Tue<td>20<tr><td>Beka<td>Wed<td>30</table>", "Ana\tMon\t10\n\tTue\t20\nBeka\tWed\t30\n");
    HAS("<td rowspan=\"2\""); CHECK(!strstr(HTML(), "<br></td>"), "no empty cell in its place: %s", HTML());
    IN("<table border=1><tr><td colspan=2 rowspan=2>big<td>a<tr><td>b<tr><td>c<td>d<td>e</table>", "big\t\ta\n\t\tb\nc\td\te\n"); HAS("colspan=\"2\" rowspan=\"2\"");
    IN("<table border=1><tr><td>1<td rowspan=0>end<tr><td>2<tr><td>3</table>", "1\tend\n2\t\n3\t\n"); HAS("rowspan=\"3\"");
    // Words in what it covers: then the cell ends above them, and nothing is lost
    new_html("<table border=1><tr><td rowspan=2>Ana<td>Mon<tr><td>Tue</table>"); at_(8, 8); types("x"); IS("Ana\tMon\nx\tTue\n"); CHECK(!strstr(HTML(), "rowspan"), "%s", HTML()); steady(__LINE__);
    new_html("<table border=1><tr><td rowspan=2>Ana<td>Mon<tr><td>Tue</table>"); at_(8, 8); types("\nlate"); HAS("late"); steady(__LINE__); // in a second line of it (855)
    new_html("<table border=1><tr><td colspan=2 rowspan=2>Ana<td>Mon<tr><td>Tue</table>"); at_(4, 4); types("\nlate"); HAS("late"); steady(__LINE__);
    for (int op = TB_ROW_ABOVE; op <= TB_DEL_COL; op++) for (int at__ = 0; at__ < 11; at__ += 3) {
        new_html("<table border=1><tr><td rowspan=2>Ana<td>Mon<tr><td>Tue<tr><td>B<td>W</table>"); at_(at__, at__); cmd_table(e, op); sound(__LINE__); steady(__LINE__);
    }
}
// Every word of a table arrives, wherever it stands and however large the table is (850)
static void many_cells(Buf *b, int rows, int cols) { b->n = 0; buf_str(b, "<table border=1>"); for (int r = 0; r < rows; r++) { buf_str(b, "<tr>"); for (int c = 0; c < cols; c++) buf_fmt(b, "<td>r%dc%d", r, c); } buf_str(b, "</table>end"); }
static void test_loose(void) {
    IN("<table border=1><caption>Prices</caption><tr><td>a<td>b</table>", "Prices\na\tb\n");
    IN("<table border=1><form action=x><tr><td>a<td>b</tr></form></table>", "a\tb\n"); // as a browser does: the rows are the table's
    IN("<div>x<table border=1><div><tr><td>a</div><td>b</tr></div><b><tr><td>c</b></table>y</div>", "x\na\tb\nc\t\ny");
    IN("<table border=1>one<tr>two<td>a</td>three<td>b</tr>\n four</table>", "one two three four\na\tb\n");
    IN("<table border=1><td>a<td>b<tr><td>c<td>d<tbody><td>e</table>", "a\tb\nc\td\ne\t\n"); // cells without a row, and rows behind them
    Buf b = {0};
    many_cells(&b, 2, 40); new_html(b.p); steady(__LINE__); CHECK(strstr(TEXT(), "r0c31\nr0c32\n") && strstr(TEXT(), "r0c39\nr1c0\t") && strstr(TEXT(), "r1c39"), "more columns than it has: %s", TEXT());
    IN("<table border=1><tr><td colspan=31 rowspan=2>a<td>b<td>c<tr><td>d<td>e</table>", "a\tb\nc\n\td\ne\n");
    IN("<table border=1><tr><td colspan=32 rowspan=2>a<tr><td>b</table>", "a\t\n\tb\n");
    // colspan=1000 means "all of them": it makes no room that no cell stands in, or there would be none for the words (856)
    IN("<table border=1><tr><td colspan=1000>head<tr><td>a<td colspan=1000>b<tr><td>c<td>d<td colspan=1000>e</table>", "head\t\t\na\tb\t\nc\td\te\n"); HAS("colspan=\"3\""); steady(__LINE__);
    IN("<table border=1><tr><td colspan=1000>a<td colspan=1000>b<tr><td colspan=1000>c</table>", "a\tb\nc\t\n"); steady(__LINE__);
    IN("<table border=1><tr><td colspan=1000>alone</table>", "alone\n"); CHECK(!strstr(HTML(), "colspan"), "%s", HTML()); steady(__LINE__);
    new_html("<table border=1><tr><td colspan=1000 style='width:60%'>a<td style='width:40%'>b</table>"); HAS("width:60%"); HAS("width:40%"); steady(__LINE__);
    many_cells(&b, 2500, 2); new_html(b.p); steady(__LINE__); CHECK(strstr(TEXT(), "r999c1\n\nr1000c0\tr1000c1\n") && strstr(TEXT(), "r2499c0\tr2499c1\n"), "more rows than a table has: they go on in another one");
    // Tables as nobody should write them: none of the words is gone, and out and in again it is the same
    static const char *const odd[] = {"<table border=1>", "<table>", "</table>", "<tr>", "</tr>", "<td>", "<td>", "</td>", "<th>", "<tbody>", "</thead>", "<caption>", "</caption>", "<td rowspan=2>", "<td rowspan=0 colspan=3>", "<td colspan=31 rowspan=65534>", "<td rowspan=-1 colspan=0>",
        "<form>", "</form>", "<div>", "</div>", "<b>", "</b>", "<sup>", "</sup>", "<ul>", "<li>", "</ul>", "<p>", "<center>", "<pre>", "</pre>", "<br>", "<hr>", "<blockquote>", "</blockquote>", "<h2>", "</h2>", "<div style='white-space:pre'>", "<col>", " \n "};
    for (int i = 0; i < 1500; i++) {
        srand((unsigned)i + 1); b.n = 0; int words = 0, there = 0;
        for (int k = rand() % 90; k >= 0; k--) if (rand() % 3) buf_str(&b, odd[rand() % COUNT(odd)]); else buf_fmt(&b, "w%d ", words++);
        new_html(b.p); const int was = bad; char w[16]; const char *t = TEXT();
        for (int k = 0; k < words; k++) { snprintf(w, sizeof w, "w%d", k); for (const char *at__ = t; (at__ = strstr(at__, w)); at__++) if (at__[strlen(w)] < '0' || at__[strlen(w)] > '9') { there++; break; } }
        CHECK(there == words, "%d of %d words", there, words); steady(__LINE__); sound(__LINE__);
        if (bad != was) { printf("from: %s\n", b.p); break; }
    }
    // More than it takes at all: every word, and it says that its looks are missing
    b.n = 0; buf_str(&b, "<p>first</p>"); for (int i = 0; i < 210000; i++) buf_str(&b, "<hr>"); buf_str(&b, "<table><tr><td>10</td><td>last</td></tr></table>");
    editor_free(e); e = editor_new(true); editor_set_html(e, b.p, (int)b.n); CHECK(e->late && editor_late(e), "it does not say so"); CHECK(str_starts(TEXT(), "first") && str_ends(TEXT(), "10 last"), "%.20s", TEXT() + MAX(0, (int)strlen(TEXT()) - 20));
    buf_free(&b);
}
static void test_lines_kept(void) { // 757: white-space
    IN("<div style='white-space:pre-wrap'>Mon 10\n  Tue 11\n\nWed</div>", "Mon 10\n  Tue 11\n\nWed");
    paste_in("<span style='color:rgb(17,27,33);white-space:pre-wrap'>Mon 10\nTue 11</span>"); IS("Mon 10\nTue 11");
    IN("<div style='white-space:pre-line'>a   b\nc</div>", "a b\nc");
    IN("<div style='white-space:pre'><div>if x:</div><div>    y</div></div>", "if x:\n    y");
    IN("<div style='white-space:pre-wrap'><p style='white-space:normal'>a\nb</p>\n</div>", "a b");
    IN("<div style='white-space:pre-wrap'>\n<div>a</div>\n<div>b</div>\n</div>", "a\nb");
}
static void test_turned(void) { // 760: which way each block runs is said, as the first letter shows it here
    IN("<div>שלום John!</div><div>Hi שלום</div>", "שלום John!\nHi שלום"); ISH("<div dir=\"rtl\">שלום John!</div>\n<div>Hi שלום</div>");
    IN("<ul><li>ראשון<li>second<li>3</ul>", "ראשון\nsecond\n3");
    ISH("<ul dir=\"rtl\" style=\"margin:0;padding-left:0;padding-right:24px\"><li>ראשון</li>\n<li dir=\"ltr\" style=\"margin-left:24px\">second</li>\n<li>3</li></ul>");
    IN("<div style='margin-left:24px'>مرحبا</div><h2>שלום</h2>", "مرحبا\nשלום"); HAS("<div dir=\"rtl\" style=\"margin-right:24px\">"); HAS("<h2 dir=\"rtl\"");
    IN("<table border=1><tr><td>שלום<td>5</table>", "שלום\t5\n"); HAS("<td dir=\"rtl\"");
    IN("<table dir=rtl border=1><tr><td>שלום<td>Hi<td>5</table>", "שלום\tHi\t5\n"); HAS("<td dir=\"ltr\" style=\"border:1px solid #c5ccd6;padding:6px 10px;vertical-align:top;width:33.3%\">Hi"); CHECK(!strstr(HTML(), "\"rtl\" style=\"border:"), "said once for all: %s", HTML());
    IN("<div dir=rtl style='text-align:right'>שלום</div>", "שלום"); ISH("<div dir=\"rtl\">שלום</div>"); // there it stands anyway
}
static void test_numbers(void) { // 763: who wrote "see b" or "step 5" means that one
    IN("<ol type=a><li>x<li value=5>y<li>z</ol>", "x\ny\nz"); PLAIN("a. x\ne. y\nf. z"); ISH("<ol type=\"a\" style=\"margin:0;padding-left:24px\"><li>x</li>\n<li value=\"5\">y</li>\n<li>z</li></ol>");
    IN("<ol style='list-style-type:upper-roman' start=4><li>x<ol><li>y</ol></ol>", "x\ny"); PLAIN("IV. x\n  1. y");
    at_(1, 1); types("\nnew"); PLAIN("IV. x\nV. new\n  1. y"); steady(__LINE__);
    editor_set_para(e, P_BULLET); PLAIN("IV. x\n• new\n  1. y"); editor_set_para(e, P_NUMBER); PLAIN("IV. x\n5. new\n  1. y"); steady(__LINE__);
    #define WORD(level, mark, s) "<p class=MsoListParagraph style='mso-list:l0 level" level " lfo1'><span><span style='mso-list:Ignore'>" mark "<span>&nbsp; </span></span></span>" s "</p>"
    paste_in(WORD("1", "1.", "one") WORD("2", "a)", "sub") WORD("2", "b)", "sub") WORD("1", "2.", "two") "<p class=MsoNormal>between</p>" WORD("1", "3.", "three") WORD("2", "3.1.", "part") WORD("1", "·", "dot"));
    PLAIN("1. one\n  a. sub\n  b. sub\n2. two\nbetween\n3. three\n  1. part\n• dot"); steady(__LINE__);
    paste_in(WORD("1", "h.", "h") WORD("1", "i.", "i") WORD("1", "j.", "j")); PLAIN("h. h\ni. i\nj. j"); CHECK(at(e, 1)->count == 'a', "that is no Roman one");
    paste_in(WORD("1", "i.", "one") WORD("1", "ii.", "two")); PLAIN("i. one\nii. two"); CHECK(at(e, 0)->count == 'i' && at(e, 1)->count == 'i', "but these are");
}
static void out_(const char *mime, const void *p, size_t n, char cid[64], void *user) { ++*(int *)user; CHECK(str_eq(mime, "image/png") && n == 3 && !memcmp(p, "abc", 3), "its bytes"); snprintf(cid, 64, "p%d@x", *(int *)user); }
static void test_small_ones(void) { // 764, 771
    new_text(true, ""); editor_insert_text(e, "a\tb\nabc\td\nაბ\tგ", -1); IS("a       b\nabc     d\nაბ      გ"); // columns
    new_html("now <s>100 <b>GEL</b></s> 80"); PLAIN("now ~100 GEL~ 80");
    int taken = 0;
    new_html("<img src='data:image/png;base64,YWJj'>x<img src='data:image/png;base64,YWJj'><img src='https://a.org/b.png'><img src='cid:c@x'>");
    editor_pictures_out(e, out_, &taken); CHECK(taken == 1 && strstr(HTML(), "src=\"cid:p1@x\"") && !strstr(HTML(), "data:") && strstr(HTML(), "https://a.org/b.png") && strstr(HTML(), "cid:c@x"), "%d: %s", taken, HTML());
    editor_pictures_out(e, out_, &taken); CHECK(taken == 1, "once");
    sound(__LINE__);
}
static void test_tables(void) {
    new_text(true, "before after");
    at_(7, 7); editor_insert_table(e, 2, 3); IS("before \n\t\t\n\t\t\nafter"); CHECK(editor_in_table(e), "the cursor is in the first cell");
    types("a"); cmd_tab(e, false); types("b"); cmd_tab(e, false); cmd_tab(e, false); types("c"); IS("before \na\tb\t\nc\t\t\nafter");
    cmd_tab(e, true); cmd_tab(e, true); SEL(10, 11); // Tab chooses what the cell holds
    types("B\nBB"); IS("before \na\tB\nBB\t\nc\t\t\nafter");
    cmd_table(e, TB_ROW_BELOW); types("n"); IS("before \na\tB\nBB\t\nn\t\t\nc\t\t\nafter");
    cmd_table(e, TB_COL_LEFT); types("l"); IS("before \n\ta\tB\nBB\t\nl\tn\t\t\n\tc\t\t\nafter");
    cmd_table(e, TB_DEL_COL); IS("before \na\tB\nBB\t\nn\t\t\nc\t\t\nafter");
    at_(8, 8); cmd_table(e, TB_DEL_ROW); IS("before \nn\t\t\nc\t\t\nafter");
    steady(__LINE__);
    editor_undo(e); IS("before \na\tB\nBB\t\nn\t\t\nc\t\t\nafter"); editor_redo(e);
    // Cells keep apart
    at_(10, 10); cmd_backspace(e, false); IS("before \nn\t\t\nc\t\t\nafter");
    at_(9, 9); cmd_delete(e, false); IS("before \nn\t\t\nc\t\t\nafter");
    at_(3, 13); cmd_backspace(e, false); IS("bef\n\t\t\n\t\t\nafter"); SEL(3, 3);
    editor_undo(e); at_(3, 18); cmd_backspace(e, false); IS("befter"); editor_undo(e);
    at_(8, 8); for (int i = 0; i < 6; i++) cmd_tab(e, false);
    IS("before \nn\t\t\nc\t\t\n\t\t\nafter"); // Tab in the last cell makes a row
    cmd_table(e, TB_DEL); IS("before \nafter"); editor_undo(e); IS("before \nn\t\t\nc\t\t\n\t\t\nafter");
    new_text(true, ""); editor_insert_table(e, 1, 1); IS("\n"); types("x\n"); CHECK(!strstr(TEXT(), "\t"), "one cell");
    new_html("<table border=1><tr><td>a<td>b</table>"); IS("a\tb\n"); at_(0, 0); types("\nt"); CHECK(strstr(TEXT(), "t\na\tb\n") != NULL, "a line above a table at the top: %s", TEXT());
    new_html("<table border=1><tr><td>a<td>b</table>x"); at_(0, 3); cmd_backspace(e, false); IS("\nx"); // the whole table was chosen
    // Written from right to left: said by the table, or by what is around it; new columns, and out again
    new_html("<div dir=rtl><table border=1><tr><td>a<td>b<tr><td>c<td>d</table></div>"); IS("a\tb\nc\td\n");
    CHECK(at(e, 0)->mirror && at(e, 3)->mirror && strstr(HTML(), "<table dir=\"rtl\""), "it stays so: %.60s", HTML());
    steady(__LINE__);
    at_(0, 0); cmd_table(e, TB_COL_LEFT); types("l"); IS("a\tl\tb\nc\t\td\n"); // left of the first column is the second
    cmd_table(e, TB_COL_RIGHT); types("r"); IS("a\tr\tl\tb\nc\t\t\td\n");
    cmd_table(e, TB_ROW_BELOW);
    for (int i = 0; i < e->doc.n - 1; i++) CHECK(at(e, i)->mirror, "every cell: %d", i);
    new_html("<table border=1 dir=rtl><tr><td>a<td colspan=2>b<tr><td>c<td>d<td>e</table>x"); CHECK(at(e, 2)->mirror && !at(e, e->doc.n - 1)->mirror, "also the cells that were missing");
    new_html("<div dir=rtl><div dir=ltr><table border=1><tr><td>a<td>b</table></div></div>"); CHECK(!at(e, 0)->mirror && !strstr(HTML(), "dir="), "the innermost counts");
}
static bool waiting(const Editor *of) {
    for (int i = 1; i < of->pics.n; i++) if (of->pics.v[i].state == PIC_WAIT) return true;
    return false;
}
static void arrive(void) { CHECK(COMES(!waiting(e)), "the pictures do not come"); } // the pictures, from their thread
static void test_api(void) {
    new_text(false, "The quick Brown fox");
    CHECK(editor_find(e, "brown", 0) == 10, "find"); SEL(10, 15);
    CHECK(editor_find(e, "brown", 15) == -1 && editor_find(e, "", 0) == -1, "not found");
    editor_replace_selection(e, "red"); IS("The quick red fox"); SEL(13, 13);
    Buf b = {0};
    at_(4, 9); editor_selected_text(e, &b); CHECK(str_eq(b.p, "quick"), "selected text"); buf_free(&b);
    new_text(true, "hi :smi"); at_(7, 7);
    char w[16];
    CHECK(editor_word_before(e, w, sizeof w, NULL) == 4 && str_eq(w, ":smi"), "word before the cursor: %s", w);
    new_text(true, "to @ana.b"); at_(9, 9); CHECK(editor_word_before(e, w, sizeof w, NULL) == 6 && str_eq(w, "@ana.b"), "%s", w);
    new_text(true, "x "); at_(2, 2); CHECK(editor_word_before(e, w, sizeof w, NULL) == 0, "%s", w);
    new_html("<b>wrogn</b> word"); at_(0, 5); editor_replace_selection(e, "wrong"); ISH("<div><b>wrong</b> word</div>");
    // Paste into the model
    new_text(true, "ab"); at_(1, 1); editor_insert_html(e, "<b>X</b>", -1); ISH("<div>a<b>X</b>b</div>"); SEL(2, 2);
    new_text(true, "ab"); at_(1, 1); editor_insert_html(e, "<h1>H</h1><ul><li>i</ul>", -1); IS("aH\nib");
    new_text(true, ""); editor_insert_html(e, "<h1>H</h1><p>t</p>", -1); IS("H\nt"); at_(0, 0); CHECK(editor_para(e).kind == P_H1, "an empty line takes the kind");
    // Pictures
    Image *im = image_new(40, 20);
    for (int i = 0; i < 800; i++) im->px[i] = 0xFF23806B;
    new_text(true, "ab"); at_(1, 1); editor_insert_image(e, "p1@fosta", im, 30); IS("a\xEF\xBF\xBC" "b"); SEL(4, 4);
    ISH("<div>a<img src=\"cid:p1@fosta\" alt=\"\" width=\"30\" style=\"max-width:100%;height:auto\">b</div>");
    cmd_backspace(e, false); IS("ab");
    editor_insert_image(e, NULL, im, 0); CHECK(strstr(HTML(), "src=\"data:image/png;base64,iVBOR") != NULL, "its own bytes: %.80s", HTML());
    steady(__LINE__);
    char *h = xstrdup(HTML());
    new_html(h); free(h);
    CHECK(e->pics.n == 2 && !e->pics.v[1].im, "nobody waits for it");
    arrive();
    CHECK(e->pics.n == 2 && e->pics.v[1].im && e->pics.v[1].im->w == 40 && e->pics.v[1].im->px[5] == 0xFF23806B, "and back again");
    new_html("<img src=cid:later>"); editor_set_image(e, "later", im); CHECK(e->pics.v[1].im == im, "pixels that come later");
    editor_set_image(e, "later", NULL);
    image_free(im);
}

// ── Random edits ────────────────────────────────────────────────
static void random_edit(void) {
    static const char *const words[] = {"a", "b", " ", "  ", "é", "e\xCC\x81", "👨‍👩‍👧", "🇬🇪", "წერილი", "日本", "שלום", "\n", "x\ny", "**", "*", "`", "- ", "# ", "https://a.org ", "\xC2\xA0", "<&>\"", "word", ")", "1. "};
    static const char *const htmls[] = {"<b>B</b>", "<ul><li>one<li>two<ul><li>three</ul></ul>", "<table border=1><tr><td>1<td>2<tr><td>3<td>4</table>", "<blockquote><p>q</p><p>r</p></blockquote>",
        "<h2>head</h2>", "<hr>", "<pre>c\n d</pre>", "<img src=cid:z width=50>", "x<br>y", "<ol><li>a<p>b</ol>", "<a href=http://l.org>link</a>", "<div style='text-align:center;margin-left:48px'>c</div>",
        "<table border=1><tr><td rowspan=2>big<td>1<td>2<tr><td colspan=2 rowspan=2>3<tr><td>4</table>", "10<sup>23</sup>x<sub>i</sub>", "<div style='background:#036;color:#fff'>dark<br>two</div><ul><li style='background:#ffc'>l</ul>", "<div style='white-space:pre-wrap'>p  q\n  r</div>"};
    Buf t = {0};
    editor_text(e, &t);
    int n = (int)t.n;
    buf_free(&t);
    e->now += rand() % 3 * .7;
    if (rand() % 3 == 0) editor_select(e, rand() % (n + 1), rand() % (n + 1));
    else if (rand() % 3 == 0) { int p = rand() % (n + 1); editor_select(e, p, p); }

    switch (rand() % 26) {
    default: { const char *w = words[rand() % COUNT(words)]; cmd_type(e, w, -1); break; }
    case 0: case 1: cmd_enter(e, rand() % 5 == 0); break;
    case 2: case 3: cmd_backspace(e, rand() % 3 == 0); break;
    case 4: cmd_delete(e, rand() % 3 == 0); break;
    case 5: cmd_tab(e, rand() % 2); break;
    case 6: editor_toggle(e, 1u << rand() % 6); break;
    case 7: editor_set_para(e, (ParaKind)(rand() % (P_RULE + 1))); break;
    case 8: editor_indent(e, rand() % 2 ? 1 : -1); break;
    case 9: editor_align(e, rand() % 3 - 1); break;
    case 10: case 11: editor_insert_html(e, htmls[rand() % COUNT(htmls)], -1); break;
    case 12: cmd_table(e, TB_ROW_ABOVE + rand() % 7); break;
    case 13: editor_insert_table(e, 1 + rand() % 3, 1 + rand() % 3); break;
    case 14: editor_set_link(e, rand() % 3 ? "https://k.org" : NULL); break;
    case 15: editor_set_color(e, rand() % 2 ? 0xFFAA0000 : 1, rand() % 2 ? 0xFFFFFF00 : 0); break;
    case 16: editor_set_size(e, rand() % 2 ? 20 : 0); break;
    case 17: editor_clear_format(e); break;
    case 18: { // cut and paste by our own HTML
        Buf h = {0};
        editor_selected_html(e, &h);
        if (h.n) editor_insert_html(e, h.p, (int)h.n);
        buf_free(&h);
        break;
    }
    case 19: editor_undo(e); break;
    case 20: editor_redo(e); break;
    }
}
static void test_random(void) {
    int rounds = getenv("ROUNDS") ? atoi(getenv("ROUNDS")) : 60;
    for (int seed = getenv("SEED") ? atoi(getenv("SEED")) : 1; seed <= rounds; seed++) {
        srand((unsigned)seed);
        new_html("<p>Start <b>here</b></p><ul><li>a<li>b</ul>");
        char *start = xstrdup(HTML());
        int was = bad;
        for (int i = 0; i < 250 && bad == was; i++) {
            random_edit();
            const char *w = editor_broken(e);
            checks++;
            if (w) { bad++; printf("seed %d, edit %d: %s\n", seed, i, w); }
            if (i % 25 == 24) steady(__LINE__);
        }
        if (bad != was) { printf("seed %d\n", seed); free(start); return; }
        char *last = xstrdup(HTML()), *text = xstrdup(TEXT());
        int done = e->done;
        while (e->done) { editor_undo(e); if (editor_broken(e)) break; }
        ISH(start);
        while (e->done < done) editor_redo(e);
        ISH(last);
        IS(text);
        free(start); free(last); free(text);
    }
}

// ── What the box answers ────────────────────────────────────────
static u32 dice;
static u32 throw_(u32 n) { dice = dice * 1664525 + 1013904223; return (dice >> 8) % n; }
static void answer(Buf *out, const char *html, bool rich) {
    Buf ask = {0};
    buf_ch(&ask, rich ? 2 : 0);
    buf_str(&ask, html);
    out->n = 0;
    box_do_paste((const u8 *)ask.p, ask.n, out);
    buf_free(&ask);
}
static void test_wire(void) {
    static const char page[] =
        "<h1>Head <a href='https://a.org/x?y=1&amp;z'>link</a></h1><p>one <b>bold <i>both</i></b> <span style='color:#c8385a;font-size:18px;background-color:#ffeeaa'>red</span></p>"
        "<ol start=4><li>four<ul><li>deep ღრმა</ul><li>five</ol><blockquote>said<blockquote>before</blockquote></blockquote><pre>  code\n\ttab</pre><hr>"
        "<table dir=rtl border=1><tr><td style='width:30%'>a<td>b<tr><td colspan=2>c<tr><td>d<td>e</table><p>x<br>y <img src='cid:p1@x' alt='a view' width=40 height=20>"
        "<table border=1><tr><td>only<td></table><img src='https://a.org/p.png'><u>end</u><s>.</s>"
        "<table border=1><tr><td rowspan=2 bgcolor='#003366'><font color=white>10<sup>6</sup><td>e<tr><td>f</table><div style='background:#036;color:#fff'>x<sub>2</sub></div>";
    Buf good = {0}, bad_ = {0};
    answer(&good, page, true);
    // The good one is taken over, and is the same as what the parser made
    editor_free(e);
    e = editor_new(true);
    Paras v, w = html_parse(e, page, -1, false, NULL);
    Buf one = {0}, two = {0};
    paras_html(e, &w, 0, w.n, &one);
    CHECK(wire_take(e, (const u8 *)good.p, good.n, &v), "a good answer");
    paras_html(e, &v, 0, v.n, &two);
    same(__LINE__, "through the wire", two.p, one.p);
    paras_free(&v), paras_free(&w);
    // Cut off anywhere, or with something behind it
    int cuts = 0;
    for (size_t n = 0; n < good.n; n++) cuts += wire_take(e, (const u8 *)good.p, n, &v), paras_free(&v);
    CHECK(!cuts, "%d of the cut ones were taken", cuts);
    buf_add(&bad_, good.p, good.n);
    buf_ch(&bad_, 0);
    CHECK(!wire_take(e, (const u8 *)bad_.p, bad_.n, &v) && !v.n, "something behind the end");
    // Damaged: refused, or a sound document whatever it says
    int rounds = getenv("ROUNDS") ? atoi(getenv("ROUNDS")) * 20 : 20000, taken = 0;
    static const u32 odd[] = {0, 1, 2, 7, 8, 9, 31, 32, 255, 1000, 0x7F, 0x7FFFFFFF, 0x80000000, 0xFFFFFFFF, 0x7FC00000, 0x7F800000, 0xFF800000, 0x42C80000, 0xFFFC, 0x31454C50};
    dice = getenv("SEED") ? (u32)atoi(getenv("SEED")) : 1;
    for (int i = 0; i < rounds; i++) {
        bad_.n = 0;
        buf_add(&bad_, good.p, good.n);
        for (int k = 1 + (int)throw_(3); k > 0; k--) {
            size_t at_ = throw_((u32)bad_.n);
            switch (throw_(4)) {
            case 0: bad_.p[at_] = (char)throw_(256); break;
            case 1: bad_.p[at_] ^= (char)(1 << throw_(8)); break;
            case 2: at_ &= ~(size_t)3; if (at_ + 4 <= bad_.n) memcpy(bad_.p + at_, &odd[throw_(COUNT(odd))], 4); break;
            case 3: { size_t from = throw_((u32)bad_.n), n = MIN(MIN(bad_.n - from, bad_.n - at_), (size_t)throw_(60)); memmove(bad_.p + at_, bad_.p + from, n); break; }
            }
        }
        u8 *exact = xmalloc(bad_.n); // so that the sanitizer sees a byte too many
        memcpy(exact, bad_.p, bad_.n);
        if (i % 500 == 0) { editor_free(e); e = editor_new(true); } // it gathers styles and links
        bool ok = wire_take(e, exact, bad_.n, &v);
        free(exact);
        taken += ok;
        if (!ok) { CHECK(!v.n && !v.v, "refused, and nothing left"); continue; }
        for (int k = 0; k < v.n; k++) for (int z = 0; z < v.v[k]->nspan; z++) {
            const Sty *s = sty_at(e, v.v[k]->span[z].sty);
            if (s->link && !link_safe(e->links.v[s->link])) CHECK(false, "round %d: a link that runs something: %s", i, e->links.v[s->link]);
        }
        step_begin(e, STEP_OTHER);
        Pos p = doc_delete(e, (Pos){0, 0}, (Pos){e->doc.n - 1, at(e, e->doc.n - 1)->n});
        p = doc_insert(e, p, &v);
        e->a = e->c = p;
        step_end(e);
        const char *why = editor_broken(e);
        CHECK(!why, "round %d: %s", i, why);
        paras_free(&v);
        two.n = 0;
        editor_html(e, &two);
    }
    CHECK(taken > rounds / 50 && taken < rounds, "%d of %d damaged ones were taken", taken, rounds);
    // The box died: the words are there, and it is told
    editor_free(e);
    e = editor_new(true);
    box_dead = true;
    editor_set_html(e, "<style>p{x}</style><p>one &amp; two</p><div>three<br>four &lt;five&gt;</div><img src=cid:x>&unknown; 5 < 6<h2>end</h2>", -1);
    CHECK(locked(e), "it says so");
    IS("one & two\nthree\nfour <five>\n&unknown; 5 < 6\nend");
    editor_set_html(e, "<p", -1);
    CHECK(locked(e) && !editor_empty(e) && !editor_broken(e), "nothing to be seen in it, which is not to say that it is empty");
    box_dead = false;
    editor_set_html(e, "<b>back</b>", -1);
    CHECK(!e->late, "and the next one is read again");
    ISH("<div><b>back</b></div>");
    buf_free(&good), buf_free(&bad_), buf_free(&one), buf_free(&two);
}

// The box is late or fails: what was set is given back, and nothing can be changed, until it has come or the person takes the words (364)
static void test_late(void) {
    static const char *const own = "<div>Some <b>heavy</b> words</div><ul><li>one</li></ul><img src=\"cid:p@x\">";
    Buf b = {0};
    double patience = html_patience;
    editor_free(e);
    e = editor_new(true);
    box_hangs = true, html_patience = .01;
    double from = calm_s();
    editor_set_html(e, own, -1);
    CHECK(calm_s() - from < 1, "it does not wait for ever");
    CHECK(locked(e) && !editor_empty(e), "late");
    IS("Some heavy words\none");
    u64 version = editor_version(e);
    Image *im = image_new(4, 4);
    editor_set_image(e, "p@x", im); // ready before the letter
    editor_select(e, 20, 20);
    editor_insert_text(e, "x", 1); editor_insert_html(e, "<b>x</b>", -1); editor_replace_selection(e, "x"); editor_insert_rule(e); editor_insert_table(e, 2, 2);
    editor_insert_image(e, "q@x", im, 0); editor_undo(e); editor_redo(e);
    editor_select(e, 0, 4); editor_toggle(e, ST_BOLD); editor_set_color(e, 0xFF112233, 0); editor_set_size(e, 30); editor_set_link(e, "https://x.example");
    editor_set_para(e, P_H1); editor_indent(e, 1); editor_align(e, 1); editor_clear_format(e); editor_menu_run(NULL, NULL, 0);
    CHECK(editor_version(e) == version && !editor_broken(e), "nothing changes it");
    editor_html(e, &b); CHECK(str_eq(b.p, own), "what was set comes back: %s", b.p);
    editor_select(e, 20, 20); // at the end
    box_hangs = false;
    CHECK(COMES(!e->late) && editor_version(e) == version, "it has come, and is the text that it was");
    ISH("<div>Some <b>heavy</b> words</div>\n<ul style=\"margin:0;padding-left:24px\"><li>one</li></ul><div><img src=\"cid:p@x\" alt=\"\" style=\"max-width:100%;height:auto\"></div>");
    CHECK(e->pics.n > 1 && e->pics.v[1].im == im, "with its picture");
    CHECK(e->c.p == e->doc.n - 1 && e->c.b == at(e, e->c.p)->n, "the cursor is still at the end");
    editor_insert_text(e, "!", 1); CHECK(editor_version(e) != version, "it can be written on");
    // Another text takes its place, or the editor goes, while the box is at it
    box_hangs = true; editor_set_html(e, own, -1); editor_set_text(e, "new", 3); CHECK(!e->late, "given up"); IS("new");
    editor_set_html(e, own, -1); editor_free(e); e = editor_new(true); box_hangs = false;
    for (int i = 0; i < 20; i++) loop_step(.01);
    IS("");
    // It fails: nothing is lost before the person has said so and has changed something
    html_patience = 60;
    box_dead = true; editor_set_html(e, own, -1); box_dead = false;
    CHECK(locked(e) && !e->late->job, "failed");
    e->late->open = true;
    b.n = 0; editor_html(e, &b); CHECK(str_eq(b.p, own), "still what was set");
    editor_insert_text(e, "I ", 2); CHECK(!as_set(e), "now it is theirs"); ISH("<div>I Some heavy words</div>\n<div>one</div>");
    html_patience = patience;
    editor_free(e); e = editor_new(true);
    image_free(im); buf_free(&b);
}

// ── In a window ─────────────────────────────────────────────────
static Window *win;
static UI *ui;
static double fake = 1000;
static double clock_fake(void) { return fake; }
static EditOpt opt;
static Rect area = {20, 20, 400, 0};
static bool scrolls, changed_any, neighbour;
static int frames;
static void draw(void) {
    frames++;
    ui_begin(ui);
    dl_rect(ui->d, rect(0, 0, ui->w, ui->h), ui->t->sheet, 0);
    bool changed = false;
    if (scrolls) {
        Rect v = rect(area.x, area.y, area.w, ui->h - 2 * area.y);
        float h = editor_height(ui, e, v.w, opt);
        Scroll s = ui_scroll_begin(ui, ID("scroll"), v, MAX(h, v.h));
        editor_view(ui, ID("ed"), e, rect(v.x, v.y - *s.offset, v.w, MAX(h, v.h)), opt, &changed);
        ui_scroll_end(ui, &s);
    } else editor_view(ui, ID("ed"), e, rect(area.x, area.y, area.w, area.h ? area.h : ui->h - 2 * area.y), opt, &changed);
    changed_any |= changed;
    if (neighbour) ui_button(ui, ID("next"), rect(500, 20, 100, 32), IC_NONE, "Next", 0);
    ui_end(ui);
}
static void on_event(Window *w, const Event *ev, void *user) {
    (void)user;
    if (ev->type == EV_FRAME) { draw(); win_present(w, ui->d); return; }
    ui_event(ui, ev);
}
// A frame as the screen shows it: those before it, one for each event that waits, are not seen
static void shown(void) { draw(); for (int i = 0; i < 1000 && ui->s->q.n && ui->s->held <= fake; i++) draw(); }
static void step(double dt) { fake += dt; shown(); }
static void settle(double most) { for (double t = 0; t < most; t += 1 / 60.0) { step(1 / 60.0); if (!ui->s->was_moving && !ui->s->q.n) break; } }
static void ev(Event x) { headless_event(win, &x); }
static void move(float x, float y) { ev((Event){.type = EV_MOTION, .x = x, .y = y}); step(1 / 60.0); }
static void button(int b, bool down, int clicks, int mods) {
    ev((Event){.type = EV_BUTTON, .x = ui->mx, .y = ui->my, .button = b, .down = down, .clicks = clicks, .mods = mods});
    step(1 / 60.0);
}
static void click(float x, float y, int clicks) { move(x, y); for (int i = 1; i <= clicks; i++) { button(BTN_LEFT, true, i, 0); button(BTN_LEFT, false, i, 0); } }
static void drag(float x0, float y0, float x1, float y1, int mods) {
    move(x0, y0); button(BTN_LEFT, true, 1, 0);
    move((x0 + x1) / 2, (y0 + y1) / 2); move(x1, y1); step(1 / 60.0);
    button(BTN_LEFT, false, 1, mods); step(1 / 60.0);
}
static void key(int k, int mods) {
    ev((Event){.type = EV_KEY, .key = k, .mods = mods, .down = true});
    ev((Event){.type = EV_KEY, .key = k, .mods = mods});
    step(1 / 60.0); step(1 / 60.0);
}
static void keys(const char *s) {
    for (const char *p = s, *end = s + strlen(s); p < end;) {
        const char *q = p;
        u32 cp = utf8_next(&p, end);
        char t[5] = "";
        memcpy(t, q, (size_t)(p - q));
        ev((Event){.type = EV_KEY, .key = (int)cp_lower(cp), .down = true});
        ev((Event){.type = EV_TEXT, .text = t});
    }
    settle(.3);
}
static void show(bool rich, const char *html, float w) { // a new editor in the window, with the focus
    double patience = html_patience;
    html_patience = 60; // this one is to be there, whatever the case before was about
    if (rich) new_html(html); else new_text(false, html);
    html_patience = patience;
    area = (Rect){20, 20, w, 0};
    opt = (EditOpt){.type = T_READ};
    scrolls = changed_any = false;
    ui_begin(ui); ui_focus(ui, ID("ed")); ui_end(ui);
    settle(.3);
}
static Rect place(int offset) { // of the cursor at an offset, in the window
    Rect r = lay_caret(e, pos_of(e, offset), false);
    return rect(r.x + area.x, r.y + area.y, r.w, r.h);
}
static void click_at(int offset, int clicks) { Rect r = place(offset); click(r.x + .5f, r.y + r.h / 2, clicks); }
static char *clip_text;
static void got_clip(const char *mime, const void *data, size_t n, void *user) { (void)mime; (void)user; free(clip_text); clip_text = data ? xstrndup(data, n) : NULL; }
static const char *clip(const char *mime) { free(clip_text); clip_text = NULL; clip_get((const char *[]){mime, NULL}, got_clip, NULL); loop_step(0); return clip_text; }
static const char *primary(void) { free(clip_text); clip_text = NULL; clip_get_primary(got_clip, NULL); loop_step(0); return clip_text; }
static void pump(void) { for (int i = 0; i < 3; i++) { loop_step(0); settle(.2); } } // the second of two pastes waits for the first

static bool spells(const char *w, int n, void *user) { ++*(int *)user; return !(n == 5 && !memcmp(w, "wrogn", 5)); }

static void test_keys(void) {
    show(false, "", 400);
    keys("Hello world"); IS("Hello world"); CHECK(changed_any, "told that it changed");
    changed_any = false; key(KEY_LEFT, 0); CHECK(!changed_any, "moving is no change");
    key(KEY_HOME, 0); SEL(0, 0); key(KEY_END, MOD_SHIFT); SEL(0, 11);
    key(KEY_RIGHT, 0); SEL(11, 11); key(KEY_LEFT, MOD_CTRL); SEL(6, 6); key(KEY_LEFT, MOD_CTRL | MOD_SHIFT); SEL(0, 6);
    key('c', MOD_CTRL); CHECK(str_eq(clip("text/plain"), "Hello "), "copied %s", clip_text);
    key('x', MOD_CTRL); IS("world"); key('v', MOD_CTRL); key('v', MOD_CTRL); pump(); IS("Hello Hello world");
    key('z', MOD_CTRL); IS("Hello world"); key('z', MOD_CTRL | MOD_SHIFT); IS("Hello Hello world"); key('z', MOD_CTRL); key('y', MOD_CTRL); IS("Hello Hello world");
    key('a', MOD_CTRL); SEL(0, 17); key(KEY_DELETE, 0); IS("");
    // Up and down keep the column, through a short line
    show(false, "a long first line\nab\nanother long line", 400);
    at_(10, 10); step(.1);
    float x = place(10).x;
    key(KEY_DOWN, 0); SEL(20, 20); key(KEY_DOWN, 0);
    int from; editor_selection(e, &from, NULL);
    CHECK(fabsf(place(from).x - x) < 6 && from > 21, "the column: %g and %g", place(from).x, x);
    key(KEY_UP, 0); key(KEY_UP, 0); SEL(10, 10); key(KEY_UP, 0); SEL(0, 0);
    key(KEY_END, MOD_CTRL); SEL(38, 38); key(KEY_DOWN, 0); SEL(38, 38); key(KEY_HOME, MOD_CTRL); SEL(0, 0);
    // Wrapped lines: End stays on its line
    show(false, "aaaa bbbb cccc dddd eeee ffff gggg hhhh", 120);
    const Lay *l = lay_of(e, 0);
    CHECK(l->n >= 3, "%d lines", l->n);
    int second = l->line[1].from, third = l->line[2].from;
    at_(second + 1, second + 1); step(.1); key(KEY_HOME, 0); SEL(second, second); key(KEY_END, 0); SEL(third - 1, third - 1);
    key(KEY_DOWN, 0); key(KEY_UP, 0); SEL(third - 1, third - 1);
    show(false, "日本語日本語日本語日本語日本語日本語", 100);
    l = lay_of(e, 0); second = l->line[1].from;
    at_(0, 0); step(.1); key(KEY_END, 0); SEL(second, second); CHECK(e->eol && lay_caret(e, e->c, e->eol).y < lay_caret(e, e->c, false).y, "the end of a line without a space");
    key(KEY_HOME, 0); SEL(0, 0);
    // Keys that are not for us stay
    show(false, "x", 200); opt.single_line = true;
    ev((Event){.type = EV_KEY, .key = KEY_ENTER, .down = true}); step(.01);
    IS("x");
    // Formatting
    show(true, "one two", 400);
    at_(0, 3); key('b', MOD_CTRL); key('i', MOD_CTRL); ISH("<div><b><i>one</i></b> two</div>");
    key('8', MOD_CTRL | MOD_SHIFT); CHECK(editor_para(e).kind == P_BULLET, "ctrl+shift+8"); key('7', MOD_CTRL | MOD_SHIFT); CHECK(editor_para(e).kind == P_NUMBER, "ctrl+shift+7");
    key('7', MOD_CTRL | MOD_SHIFT); key('9', MOD_CTRL | MOD_SHIFT); CHECK(editor_para(e).kind == P_QUOTE, "ctrl+shift+9");
    // The link box
    show(true, "see here", 400);
    at_(4, 8); key('k', MOD_CTRL); settle(.4); keys("fosta.ge"); key(KEY_ENTER, 0); settle(.4);
    ISH("<div>see <a href=\"https://fosta.ge\">here</a></div>");
    keys("!"); IS("see !");
}
static void test_paste(void) {
    show(true, "x", 400);
    at_(1, 1);
    const char *html = "<meta charset=utf-8><span style='color:#000;font-size:15px'>plain <b>bold</b></span><script>1</script>";
    clip_set((ClipItem[]){{"text/html", html, strlen(html)}, {"text/plain", "plain bold", 10}}, 2);
    key('v', MOD_CTRL); pump(); ISH("<div>xplain <b>bold</b></div>");
    key('v', MOD_CTRL | MOD_SHIFT); pump(); ISH("<div>xplain <b>bold</b>plain bold</div>");
    clip_set(&(ClipItem){"text/plain", "https://a.org\nand www.b.ge", 26}, 1);
    show(true, "", 400); key('v', MOD_CTRL); pump();
    ISH("<div><a href=\"https://a.org\">https://a.org</a></div>\n<div>and <a href=\"https://www.b.ge\">www.b.ge</a></div>");
    show(true, "a word b", 400); at_(2, 6); clip_set(&(ClipItem){"text/plain", "https://a.org", 13}, 1); key('v', MOD_CTRL); pump();
    ISH("<div>a <a href=\"https://a.org\">word</a> b</div>");
    show(true, "<h2>Head</h2><ul><li>one<li><span style='color:#c8385a'>two</span></ul>end", 400);
    key('a', MOD_CTRL); key('c', MOD_CTRL);
    char *was = xstrdup(HTML());
    show(true, "", 400); key('v', MOD_CTRL); pump(); ISH(was); free(was);
    show(false, "", 400); key('v', MOD_CTRL); pump(); IS("Head\none\ntwo\nend");
    // A picture
    Buf png = {0};
    u32 px[16];
    for (int i = 0; i < 16; i++) px[i] = 0xFFC8385A;
    png_encode(px, 4, 4, 4, &png);
    clip_set(&(ClipItem){"image/png", png.p, png.n}, 1);
    show(true, "", 400); key('v', MOD_CTRL);
    for (int i = 0; i < 500 && !*TEXT(); i++) loop_step(.01);
    pump(); IS("\xEF\xBF\xBC");
    CHECK(strstr(HTML(), "width=\"4\"") && strstr(HTML(), "data:image/png;base64,") != NULL, "a pasted picture");
    buf_free(&png);
    // Primary selection
    show(false, "alpha beta", 400);
    click_at(7, 2); SEL(6, 10); CHECK(str_eq(primary(), "beta"), "chosen with two clicks: %s", clip_text);
    Rect r = place(0); move(r.x, r.y + 8); button(BTN_MIDDLE, true, 1, 0); button(BTN_MIDDLE, false, 1, 0); pump(); IS("betaalpha beta");
}
static void test_pointer(void) {
    show(true, "<div>one two three</div><div>four five six</div>", 400);
    click_at(5, 1); SEL(5, 5);
    click_at(5, 2); SEL(4, 7);
    click_at(5, 3); SEL(0, 13);
    click_at(16, 1); ev((Event){.type = EV_MOTION, .x = place(2).x + .5f, .y = place(2).y + 5, .mods = MOD_SHIFT}); step(.01);
    button(BTN_LEFT, true, 1, MOD_SHIFT); button(BTN_LEFT, false, 1, MOD_SHIFT); SEL(2, 16);
    step(1); click_at(27, 1); step(1);
    Rect a = place(2), b = place(20);
    drag(a.x, a.y + 8, b.x, b.y + 8, 0); SEL(2, 20); CHECK(str_eq(primary(), "e two three\nfour f"), "primary: %s", clip_text);
    step(1); click_at(27, 1); step(1); drag(b.x, b.y + 8, a.x, a.y + 8, 0); SEL(2, 20); CHECK(pos_cmp(e->c, e->a) < 0, "backwards");
    // By words after two clicks
    step(1); click_at(27, 1); step(1); a = place(5); b = place(15); move(a.x, a.y + 8);
    button(BTN_LEFT, true, 1, 0); button(BTN_LEFT, false, 1, 0); button(BTN_LEFT, true, 2, 0); move(b.x, b.y + 8); step(.02); SEL(4, 18);
    a = place(1); move(a.x, a.y + 8); step(.02); SEL(0, 7); button(BTN_LEFT, false, 2, 0);
    // Below the text: its end; dragging what is chosen
    click(300, 400, 1); SEL(27, 27);
    step(1); click_at(5, 2); SEL(4, 7); step(1); a = place(5); b = place(18);
    drag(a.x, a.y + 8, b.x, b.y + 8, 0); IS("one  three\nfourtwo five six"); SEL(15, 18);
    editor_undo(e); IS("one two three\nfour five six"); SEL(4, 7); step(1);
    ui->mods = 0; drag(a.x, a.y + 8, b.x, b.y + 8, MOD_CTRL); IS("one two three\nfourtwo five six");
    editor_undo(e); step(1); click_at(5, 1); SEL(5, 5); // a click on the selection only puts the cursor
    // From another program
    ev((Event){.type = EV_DRAG_OVER, .x = place(3).x, .y = place(3).y + 8, .mimes = (const char *[]){"text/plain", NULL}}); step(.02); CHECK(e->drop_on, "shows where it would go");
    ev((Event){.type = EV_DROP, .x = place(3).x, .y = place(3).y + 8, .mime = "text/plain", .data = "NEW", .size = 3}); step(.02); step(.02); IS("oneNEW two three\nfour five six");
    // A picture: one click takes it, a corner resizes it
    Image *im = image_new(200, 100);
    for (int i = 0; i < 20000; i++) im->px[i] = 0xFF23806B;
    show(true, "<div>x</div><div><img src='cid:a' width=200></div>", 400);
    editor_set_image(e, "a", im); step(.02);
    Rect p = lay_picture_rect(e, (Pos){1, 0});
    p.x += area.x; p.y += area.y;
    CHECK(p.w == 200 && p.h == 100, "%g x %g", p.w, p.h);
    click(p.x + 50, p.y + 50, 1); SEL(2, 5); CHECK(editor_para(e).kind == P_IMAGE, "picture");
    step(1); drag(p.x + p.w, p.y + p.h, p.x + p.w - 80, p.y + p.h - 40, 0);
    CHECK(strstr(HTML(), "width=\"120\"") != NULL, "resized: %s", HTML()); SEL(2, 5);
    editor_undo(e); CHECK(strstr(HTML(), "width=\"200\"") != NULL, "one step to undo: %s", HTML());
    show(true, "", 400); image_free(im);
    // Columns
    show(true, "<table border=1><tr><td>a<td>b</table>x", 400);
    const Grid *g = &e->grid.v[0];
    CHECK(e->grid.n == 1 && fabsf(g->x[1] - 200) < 1, "two halves");
    drag(area.x + 200, area.y + g->y[0] + 10, area.x + 100, area.y + g->y[0] + 10, 0);
    CHECK(fabsf(e->grid.v[0].x[1] - 100) < 2 && strstr(HTML(), "width:25%"), "a column of %g: %s", e->grid.v[0].x[1], HTML());
    click(area.x + 250, area.y + g->y[0] + 12, 1); keys("!"); IS("a\tb!\nx");
    // The menu
    opt.menu = true; step(.02); Rect r = place(2); move(r.x, r.y + 5); button(BTN_RIGHT, true, 1, 0); button(BTN_RIGHT, false, 1, 0); settle(.4);
    CHECK(ui_access_find(ui, "Insert row below", NULL, &r), "the menu has table commands");
    click(r.x + 20, r.y + r.h / 2, 1); settle(.4); IS("a\tb!\n\t\nx");
    // A long letter in a scroll area: dragging to the edge moves on, typing brings the cursor back
    Buf t = {0};
    for (int i = 0; i < 200; i++) buf_fmt(&t, "<div>line %d</div>", i);
    show(true, t.p, 300); scrolls = true; settle(.2);
    float *off = ui_scroll_offset(ui, ID("scroll"));
    move(60, 40); button(BTN_LEFT, true, 1, 0); move(80, ui->h + 30);
    for (int i = 0; i < 60; i++) step(1 / 60.0);
    int to; editor_selection(e, NULL, &to);
    CHECK(*off > 200 && to > 200, "scrolled to %g, chosen to %d", *off, to);
    button(BTN_LEFT, false, 1, 0); step(1); key(KEY_HOME, MOD_CTRL); settle(1); CHECK(*off < 30, "back at the top: %g", *off);
    key(KEY_PGDN, 0); key(KEY_PGDN, 0); settle(1); CHECK(*off > 100, "page down: %g", *off);
    key(KEY_END, MOD_CTRL); settle(1); keys("!"); CHECK(str_ends(TEXT(), "line 199!"), "typed at the end"); Rect c = e->caret; CHECK(c.y > 0 && c.y + c.h < ui->h, "the cursor is in sight at %g", c.y);
    buf_free(&t);
}
static void test_view(void) {
    // Input method: shown, not in the text, then typed
    show(false, "ab", 300); at_(1, 1); step(.02);
    float x = place(1).x;
    ev((Event){.type = EV_PREEDIT, .text = "かな", .cursor = 6}); step(.02); IS("ab");
    CHECK(shown_para(e, 0)->n == 8 && e->caret.x > x + 15, "preedit is shown, the cursor behind it");
    ev((Event){.type = EV_PREEDIT, .text = "", .cursor = 0}); ev((Event){.type = EV_TEXT, .text = "仮名"}); settle(.2); IS("a仮名b"); CHECK(!e->shown, "gone again");
    ev((Event){.type = EV_DELETE_AROUND, .before = 3, .after = 1}); step(.02); IS("a仮");
    // Password
    show(false, "", 300); opt.single_line = opt.password = true; keys("gé1"); IS("gé1");
    CHECK(str_eq(shown_para(e, 0)->s, "•••"), "dots: %s", shown_para(e, 0)->s);
    clip_set(&(ClipItem){"text/plain", "before", 6}, 1); key('a', MOD_CTRL); key('c', MOD_CTRL); key('x', MOD_CTRL); CHECK(str_eq(clip("text/plain"), "before"), "a password is not copied: %s", clip_text); IS("gé1");
    key(KEY_END, 0); key(KEY_LEFT, 0); SEL(3, 3); int n; const AccessNode *a = ui_access_nodes(ui, &n);
    for (int i = 0; i < n; i++) CHECK(!strstr(a[i].value, "1"), "a password is not read aloud");
    // One line, scrolled sideways
    show(false, "", 120); opt.single_line = true; keys("a line that is much longer than its field"); CHECK(e->sx > 50 && e->caret.x < area.x + 120, "scrolled by %g, cursor at %g", e->sx, e->caret.x);
    key(KEY_HOME, 0); CHECK(e->sx == 0, "and back");
    clip_set(&(ClipItem){"text/plain", "x\ny", 3}, 1); key('v', MOD_CTRL); pump(); CHECK(str_starts(TEXT(), "x ya line"), "line ends become spaces: %s", TEXT());
    // Read only
    show(true, "fixed <a href=https://a.org>link</a>", 300); opt.readonly = true; keys("x"); key(KEY_BACKSPACE, 0); key('v', MOD_CTRL); pump(); IS("fixed link");
    key('a', MOD_CTRL); key('c', MOD_CTRL); CHECK(str_eq(clip("text/plain"), "fixed link"), "but can be copied");
    // Spelling: asked once per word, not for the one being typed
    int asked = 0;
    show(true, "a wrogn word and wrogn", 300); editor_set_spell(e, spells, &asked); step(.02);
    CHECK(asked == 3 && e->doc.v[0]->nbad == 2, "asked %d times, %d bad", asked, e->doc.v[0]->nbad);
    step(.02); at_(22, 22); keys(" x"); CHECK(asked == 3, "asked again: %d", asked);
    // The cursor blinks, and rests; nothing is drawn in between
    show(false, "x", 300); keys("y"); settle(1);
    CHECK(!ui->s->was_moving, "still");
    int most = 0;
    for (frames = 0; ui->s->timer_due > 0 && ui->s->timer && frames < 60; ) { fake = MAX(fake, ui->s->timer_due); int was = ui->s->timer; draw(); if (ui->s->timer == was) break; most++; }
    CHECK(most <= 25, "%d frames for a cursor at rest", most);
}
// Every place in random letters: its cursor can be clicked, lines keep to their width, nothing breaks under random input
// A cell over several columns and rows lies over them all: its words have the room, nobody gets into what is under it, and no line goes through it
static void test_wide_cells(void) {
    for (int rtl = 0; rtl < 2; rtl++) {
        Buf h = {0};
        buf_fmt(&h, "<div>up</div><table border=1%s><tr><td colspan=3>This head goes over all three of them<tr><td rowspan=2>two rows, a word or more in each<td>b<td>c<tr><td>d<td>e</table><div>below</div>", rtl ? " dir=rtl" : "");
        show(true, h.p, 400);
        buf_free(&h);
        const Grid *g = &e->grid.v[0];
        const int head = 1, tall = 4, b = 5, d = 8, below = e->doc.n - 1; // paragraphs: 2, 3 lie under the head, 7 under the tall one
        CHECK(g->rows == 3 && g->cols == 3 && lay_covered(e, 2) && lay_covered(e, 3) && lay_covered(e, 7) && !lay_covered(e, head) && !lay_covered(e, tall) && !lay_covered(e, d), "what lies under what");
        CHECK(e->box.v[head].w > 370 && lay_of(e, head)->n == 1, "the head has all the room: %.0f, %d lines", e->box.v[head].w, lay_of(e, head)->n);
        CHECK(fabsf(e->box.v[head].x - g->x[0] - (e->box.v[tall].x - g->x[rtl ? 2 : 0])) < 1, "and begins at the edge: %.0f", e->box.v[head].x);
        CHECK(e->box.v[tall].y + e->box.v[tall].h <= g->y[3] && g->y[2] - g->y[1] < e->box.v[tall].h, "the tall one stands in both rows");
        for (int k = 0; k < 3; k++) { click(area.x + 60 + 130 * (float)k, area.y + (g->y[0] + g->y[1]) / 2, 1); CHECK(e->c.p == head, "a click anywhere in it: %d", e->c.p); }
        click(area.x + (rtl ? 380 : 20), area.y + g->y[3] - 6, 1); CHECK(e->c.p == tall, "low in the tall one: %d", e->c.p);
        // By the arrows from cell to cell, forward and back, never into what nobody sees
        key(KEY_HOME, MOD_CTRL);
        int seen = 0;
        for (int i = 0; i < 300 && e->c.p < below; i++) { key(KEY_RIGHT, 0); CHECK(!lay_covered(e, e->c.p), "the arrow is under a cell"); seen |= 1 << e->c.p; }
        CHECK(e->c.p == below && seen & 1 << head && seen & 1 << tall && seen & 1 << b && seen & 1 << d, "through all of them: %x", seen);
        for (int i = 0; i < 300 && (e->c.p || e->c.b); i++) { key(KEY_LEFT, 0); CHECK(!lay_covered(e, e->c.p), "back, the arrow is under a cell"); }
        CHECK(!e->c.p && !e->c.b, "and back again");
        key(KEY_DOWN, 0); CHECK(e->c.p == head, "down: the head, %d", e->c.p); key(KEY_DOWN, 0); CHECK(at(e, e->c.p)->row == 1, "down: the second row");
        set_sel(e, (Pos){tall, at(e, tall)->n}, (Pos){tall, at(e, tall)->n}); key(KEY_DOWN, 0); CHECK(e->c.p == below, "down from the tall one: out of the table, %d", e->c.p);
        key(KEY_UP, 0); CHECK(at(e, e->c.p)->row > 0 && !lay_covered(e, e->c.p), "up into it again");
        set_sel(e, (Pos){head, 0}, (Pos){head, 0});
        key(KEY_TAB, 0); CHECK(e->c.p == tall, "Tab: %d", e->c.p); key(KEY_TAB, 0); CHECK(e->c.p == b, "Tab: %d", e->c.p); key(KEY_TAB, 0); key(KEY_TAB, 0); CHECK(e->c.p == d, "Tab over the tall one: %d", e->c.p);
        key(KEY_TAB, MOD_SHIFT); key(KEY_TAB, MOD_SHIFT); key(KEY_TAB, MOD_SHIFT); CHECK(e->c.p == tall, "and back: %d", e->c.p); key(KEY_TAB, MOD_SHIFT); CHECK(e->c.p == head, "and back: %d", e->c.p);
        key(KEY_END, 0); keys("x"); HAS("<td colspan=\"3\""); HAS("of themx"); HAS("rowspan=\"2\""); // it goes out as it stands here
        steady(__LINE__);
        // Backspace at the beginning of what follows a table goes into its last cell, and that may be one that reaches there from the left (or from above)
        for (int last = 0; last < 2; last++) {
            show(true, last ? "<table border=1><tr><td>a<td rowspan=2>tall<tr><td>b</table><div>below</div>" : "<table border=1><tr><td>a<td>b<tr><td colspan=2>wide</table><div>below</div>", 400);
            set_sel(e, (Pos){e->doc.n - 1, 0}, (Pos){e->doc.n - 1, 0});
            key(KEY_BACKSPACE, 0);
            CHECK(!lay_covered(e, e->c.p) && !strcmp(at(e, e->c.p)->s, last ? "tall" : "wide") && e->c.b == 4, "backspace after the table: in '%s'", at(e, e->c.p)->s);
            keys("!"); CHECK(strstr(TEXT(), last ? "tall!" : "wide!"), "and what is typed stands there: %s", TEXT());
            steady(__LINE__);
        }
        show(true, rtl ? "<div>up</div><table border=1 dir=rtl><tr><td colspan=3>head<tr><td>a<td>b<td>c</table>" : "<div>up</div><table border=1><tr><td colspan=3>head<tr><td>a<td>b<td>c</table>", 400);
        g = &e->grid.v[0];
        // The line between two columns is no handle where a cell goes over it
        const float line = g->x[1], was = line, high = area.y + (g->y[0] + g->y[1]) / 2;
        drag(area.x + line, high, area.x + line + 40, high, 0); CHECK(fabsf(e->grid.v[0].x[1] - was) < 1, "nothing to be drawn there");
        drag(area.x + line, area.y + g->y[1] + 8, area.x + line + 40, area.y + g->y[1] + 8, 0); CHECK(fabsf(e->grid.v[0].x[1] - was - 40) < 3, "but here: %.0f", e->grid.v[0].x[1] - was);
    }
    // A number alone runs as its table does, here as in what goes out (with 279)
    show(true, "<table border=1 dir=rtl><tr><td>\u05D0\u05D1<td>36<td>ab</table>", 400);
    CHECK(lay_of(e, 1)->rtl && lay_of(e, 0)->rtl && !lay_of(e, 2)->rtl, "numbers in a table from right to left");
    { const Lay *l = lay_of(e, 1); CHECK(l->piece[0].x + l->piece[0].w > e->box.v[1].w - 2, "stand at the right: %.0f of %.0f", l->piece[0].x + l->piece[0].w, e->box.v[1].w); }
    // Any table: no two cells lie over each other, each is there where it is clicked, and none is lost
    for (int seed = 1; seed <= 150; seed++) {
        srand((unsigned)seed * 31);
        Buf h = {0};
        int words = 0;
        buf_fmt(&h, "<table border=1%s>", rand() % 3 ? "" : " dir=rtl");
        for (int r = 1 + rand() % 5; r > 0; r--) {
            buf_str(&h, "<tr>");
            for (int c = 1 + rand() % 4; c > 0; c--) buf_fmt(&h, "<td colspan=%d rowspan=%d%s>w%dw%s</td>", rand() % 3 ? 1 : 1 + rand() % 4, rand() % 3 ? 1 : 1 + rand() % 3, rand() % 4 ? "" : " bgcolor=#ffeecc", ++words, rand() % 4 ? "" : " and some more words that need a second line");
        }
        buf_str(&h, "</table>");
        show(true, h.p, (float)(250 + rand() % 400));
        for (int w = 1; w <= words; w++) { char is[20]; snprintf(is, sizeof is, "w%dw", w); CHECK(strstr(TEXT(), is), "seed %d: %s is lost", seed, is); }
        for (int p = 0; e->grid.n && p < e->grid.v[0].end; p++) {
            const ParaBox *b = &e->box.v[p];
            if (lay_covered(e, p)) { CHECK(!at(e, p)->n, "seed %d: words under a cell", seed); continue; }
            bool eol;
            if (b->w > 25) CHECK(lay_hit(e, b->x + b->w / 2, b->y + b->h / 2, &eol).p == p, "seed %d: cell %d is not where it is clicked", seed, p);
            for (int q = p + 1; q < e->grid.v[0].end; q++) if (!lay_covered(e, q)) {
                const ParaBox *z = &e->box.v[q];
                CHECK(b->x + b->w <= z->x + 1 || z->x + z->w <= b->x + 1 || b->y + b->h <= z->y + 1 || z->y + z->h <= b->y + 1 || b->w <= 21 || z->w <= 21, "seed %d: %d lies over %d: %s", seed, p, q, h.p);
            }
        }
        for (int i = 0; i < 25; i++) { // changed, it is still a table that can be shown and written out
            key(((int[]){KEY_RIGHT, KEY_DOWN, KEY_TAB, KEY_UP, KEY_LEFT})[rand() % 5], 0); CHECK(!lay_covered(e, e->c.p), "seed %d: under a cell", seed);
            if (!(rand() % 4) && at(e, e->c.p)->tab) cmd_table(e, TB_ROW_ABOVE + rand() % 6);
            if (!(rand() % 4)) keys("z");
            step(.01); sound(__LINE__);
        }
        steady(__LINE__);
        buf_free(&h);
    }
}
static void test_places(void) {
    // The first column of a table from right to left stands at the right; clicks and the line between columns know it
    show(true, "<table dir=rtl border=1><tr><td style='width:25%'>aa<td style='width:75%'>bb<tr><td>cc<td>dd</table>", 400);
    CHECK(e->box.v[0].x > e->box.v[1].x + 200 && e->box.v[0].w < 110 && e->box.v[1].w > 250, "mirrored: %.0f %.0f", e->box.v[0].x, e->box.v[1].x);
    click_at(4, 1); SEL(4, 4);
    click(area.x + 380, area.y + e->box.v[2].y + 5, 1); CHECK(at(e, e->c.p)->col == 0 && at(e, e->c.p)->row == 1, "a click at the right is in the first column: %d", at(e, e->c.p)->col);
    float line = area.x + e->grid.v[0].x[1], level = area.y + e->grid.v[0].y[1];
    drag(line, level, line - 100, level, 0);
    CHECK(e->box.v[0].w > 170 && fabsf(area.x + e->grid.v[0].x[1] - line + 100) < 3, "the line follows the pointer: %.0f, %.0f wide", area.x + e->grid.v[0].x[1], e->box.v[0].w);
    for (int seed = 1; seed <= 25; seed++) {
        srand((unsigned)seed * 77);
        show(true, "<p>Start <b>here</b> and there</p>", (float)(90 + rand() % 400));
        for (int i = 0; i < 120; i++) random_edit();
        step(.02);
        int wrong = 0;
        for (int p = 0; p < e->doc.n; p++) {
            const Para *q = at(e, p);
            if (q->tab && e->box.v[p].w < 24) continue; // columns narrower than a letter
            if (lay_covered(e, p)) continue; // nobody sees it
            u8 lv[4096];
            if (q->n < 4096 && text_levels(q->s, q->n, -1, lv)) continue; // between two directions a cursor has two places
            for (int b = 0;; b = text_next_cluster(q->s, q->n, b)) {
                Rect c = lay_caret(e, (Pos){p, b}, false);
                bool eol;
                Pos h = lay_hit(e, c.x + c.w / 2, c.y + c.h / 2, &eol);
                Rect d = lay_caret(e, h, eol);
                if (fabsf(c.x - d.x) > 1.5f || fabsf(c.y - d.y) > 12) { if (!wrong++) printf("seed %d: place %d.%d of %d at %g,%g is hit as %d.%d at %g,%g in '%s'\n", seed, p, b, q->n, c.x, c.y, h.p, h.b, d.x, d.y, q->s); }
                if (b >= q->n) break;
            }
            if (q->kind == P_RULE) continue;
            const Lay *l = lay_of(e, p);
            for (int i = 0; i < l->n; i++)
                CHECK(l->line[i].w <= e->box.v[p].w + 1 || text_next_cluster(q->s, q->n, l->line[i].from) >= l->line[i].to - 1, "a line of %g in %g", l->line[i].w, e->box.v[p].w);
        }
        CHECK(!wrong, "%d places cannot be clicked", wrong);
        // Down from the top reaches the end
        key(KEY_HOME, MOD_CTRL);
        int guard = 0;
        for (Pos was = {-1, 0}; !pos_eq(was, e->c) && guard < 2000; guard++) {
            was = e->c;
            bool eol = e->eol;
            Pos n = lay_vertical(e, e->c, &eol, 5, 1);
            set_sel(e, n, n);
            e->eol = eol;
        }
        CHECK(guard < 2000 && e->c.p == e->doc.n - 1, "going down stops in %d of %d", e->c.p, e->doc.n);
        static const int some[] = {KEY_LEFT, KEY_RIGHT, KEY_UP, KEY_DOWN, KEY_HOME, KEY_END, KEY_PGUP, KEY_PGDN, KEY_BACKSPACE, KEY_DELETE, KEY_ENTER, KEY_TAB, 'z', 'y', 'b', 'x', 'v', 'a', '7', '9'};
        for (int i = 0; i < 150; i++) {
            int k = some[rand() % COUNT(some)];
            switch (rand() % 5) {
            case 0: move(area.x + (float)(rand() % 500), area.y + (float)(rand() % 400)); button(BTN_LEFT, true, 1 + rand() % 3, rand() % 2); move((float)(rand() % 600), (float)(rand() % 470)); step(.02); button(BTN_LEFT, false, 1, 0); break;
            case 1: keys("ab c"); break;
            case 2: ev((Event){.type = EV_PREEDIT, .text = rand() % 2 ? "にほん" : "", .cursor = rand() % 12 - 2}); step(.02); break;
            default: key(k, k < 0x110000 && k > 32 && k != KEY_DELETE ? MOD_CTRL : rand() % 4); break;
            }
            loop_step(0);
        }
        const char *w = editor_broken(e);
        CHECK(!w, "after random input: %s", w);
    }
}
// ── The way out, by keyboard ────────────────────────────────────
static void test_way_out(void) {
    static const struct { const char *html; bool tab, back; } at_[] = { // does Tab, does Shift+Tab stay in the text?
        {"<div>plain</div>", false, false}, {"<ul><li>one</li></ul>", true, false}, {"<ul><li>a<ul><li>deep</li></ul></li></ul>", true, true},
        {"<pre>code</pre>", true, false}, {"<pre>    code</pre>", true, true}, {"<table><tr><td>a</td><td>b</td></tr></table>", true, false}};
    neighbour = true;
    for (int i = 0; i < COUNT(at_); i++)
        for (int back = 0; back < 2; back++) {
            show(true, at_[i].html, 400);
            ui_focus(ui, ID("ed"));
            step(.02);
            if (i == 2) { key(KEY_END, MOD_CTRL); }
            bool stays = back ? at_[i].back : at_[i].tab;
            key(KEY_TAB, back ? MOD_SHIFT : 0);
            CHECK(ui_has_focus(ui, ID("ed")) == stays, "%s, %s: %s", at_[i].html, back ? "Shift+Tab" : "Tab", stays ? "left" : "stayed");
            if (!at_[i].tab) continue;
            ui_focus(ui, ID("ed"));
            step(.02);
            char *was = xstrdup(HTML());
            ev((Event){.type = EV_KEY, .key = KEY_ESC, .down = true});
            step(.02);
            CHECK(ui_has_focus(ui, ID("ed")) && e->leave, "Escape stays, and is heard");
            key(KEY_TAB, back ? MOD_SHIFT : 0);
            CHECK(ui_has_focus(ui, ID("next")), "%s: Escape, then %s leaves", at_[i].html, back ? "Shift+Tab" : "Tab");
            ISH(was);
            free(was);
        }
    // Any other key and Tab is the text's again; a second Escape is for whoever stands around
    show(true, "<ul><li>one</li><li>two</li></ul>", 400);
    ui_focus(ui, ID("ed"));
    step(.02);
    key(KEY_ESC, 0); key(KEY_DOWN, 0); key(KEY_TAB, 0);
    CHECK(ui_has_focus(ui, ID("ed")) && editor_para(e).level == 1, "Escape is forgotten");
    key(KEY_ESC, 0);
    settle(.2);
    ev((Event){.type = EV_KEY, .key = KEY_ESC, .down = true});
    fake += .05;
    ui_begin(ui);
    editor_view(ui, ID("ed"), e, rect(20, 20, 400, 400), opt, NULL);
    CHECK(ui_key(ui, KEY_ESC, 0), "the second Escape is not the text's");
    ui_end(ui);
    neighbour = false;
}

// ── Out of the window ───────────────────────────────────────────
static void test_drag_out(void) {
    show(true, "<div>One <b>two</b> three</div>", 400);
    step(.02);
    Rect c = lay_caret(e, (Pos){0, 5}, false);
    click(area.x + c.x, area.y + c.y + 8, 2);
    SEL(4, 7);
    move(area.x + c.x + 4, area.y + c.y + 8); button(BTN_LEFT, true, 1, 0);
    move(area.x + c.x + 40, area.y + c.y + 8); step(.02);
    CHECK(ui_dragging(ui, "text/html") && !own_drag.active, "dragged inside");
    move(-6, 100);
    CHECK(own_drag.active && !ui->s->drag.active && !ui->s->active, "outside it is a drag of the desktop");
    Blob *b = clip_store_get(&own_drag, "text/plain");
    CHECK(b && b->n == 3 && !memcmp(b->data, "two", 3), "as plain text");
    blob_unref(b);
    b = clip_store_get(&own_drag, "text/html");
    CHECK(b && memmem(b->data, b->n, "<b>two</b>", 10), "and with its style");
    blob_unref(b);
    // Back in and dropped: it comes from outside now, so it is copied
    Rect z = lay_caret(e, (Pos){0, 0}, false);
    ev((Event){.type = EV_MOTION, .x = area.x + z.x, .y = area.y + z.y + 8}); step(.02);
    ev((Event){.type = EV_BUTTON, .button = BTN_LEFT, .x = area.x + z.x, .y = area.y + z.y + 8}); step(.02); step(.02);
    IS("twoOne two three");
    // A picture, as it came and as PNG
    Image *im = image_new(40, 30);
    for (int i = 0; i < 1200; i++) im->px[i] = 0xFF3060A0;
    show(true, "<div>x</div>", 400);
    key(KEY_HOME, MOD_CTRL);
    editor_insert_image(e, NULL, im, 40);
    step(.02);
    Rect r = lay_picture_rect(e, (Pos){0, 0});
    move(area.x + r.x + 15, area.y + r.y + 15); button(BTN_LEFT, true, 1, 0);
    move(area.x + r.x + 60, area.y + r.y + 15); step(.02);
    move(700, 100);
    b = clip_store_get(&own_drag, "image/png");
    Image *got = b ? png_decode((const u8 *)b->data, b->n) : NULL;
    CHECK(got && got->w == 40 && got->h == 30 && got->px[600] == 0xFF3060A0, "a picture for others");
    image_free(got);
    blob_unref(b);
    ev((Event){.type = EV_BUTTON, .button = BTN_LEFT, .x = 700, .y = 100});
    step(.02);
    CHECK(!own_drag.active, "let go outside");
    image_free(im);
    // Nothing leaves a password
    show(false, "secret", 400);
    opt.password = opt.single_line = true;
    ui_focus(ui, ID("ed"));
    step(.02);
    key('a', MOD_CTRL);
    move(area.x + 20, area.y + 8); button(BTN_LEFT, true, 1, 0); move(area.x + 60, area.y + 8); move(-6, 8);
    CHECK(!own_drag.active, "a password stays");
    button(BTN_LEFT, false, 1, 0);
    opt = (EditOpt){0};
}

// ── A long letter, laid out little by little ────────────────────
static float *offset_of_view(void) { return ui_scroll_offset(ui, ID("scroll")); }
static float on_screen(int p) { return area.y - *offset_of_view() + e->box.v[p].y; }
static int seen_first(void) {
    for (int i = 0; i < e->doc.n; i++) if (on_screen(i) > area.y + 20) return i;
    return 0;
}
static void one_frame(void) { fake += 1 / 60.0; shown(); }
static void test_long(void) {
    Buf b = {0};
    for (int i = 0; i < 3000; i++) {
        buf_fmt(&b, i % 7 ? "<div>Paragraph %d" : "<h2>Chapter %d", i);
        for (int k = 0; k < i * 7 % 23; k++) buf_str(&b, k % 5 ? " iiillll and" : " <b>WWWWMMMM</b> და");
        buf_str(&b, i % 7 ? "</div>" : "</h2>");
    }
    show(true, b.p, 400); scrolls = true;
    CHECK(e->pending > 1500 && !e->box.v[0].guess, "the first frame does not lay out everything: %d wait", e->pending);
    // In the middle: what is read does not move while the rest is worked out
    *offset_of_view() = 30000;
    one_frame(); one_frame();
    int p = seen_first(), jumps = 0, n = 0;
    float y = on_screen(p), was = y;
    for (; n < 600 && e->pending; n++) {
        one_frame();
        if (fabsf(on_screen(p) - was) > 1.5f) jumps++;
        was = on_screen(p);
    }
    CHECK(!e->pending && n > 5, "done after %d frames, %d wait", n, e->pending);
    CHECK(!jumps && fabsf(was - y) < 3, "paragraph %d stood at %.1f, then at %.1f, %d jumps", p, y, was, jumps);
    float low = 0;
    for (int i = 0; i < e->doc.n; i++) {
        const ParaBox *q = &e->box.v[i];
        checks++;
        if (q->guess || fabsf(q->h - lay_of(e, i)->h) > .01f || q->y < low - .01f) { bad++; printf("paragraph %d is not where it belongs\n", i); break; }
        low = q->y + q->h;
    }
    settle(1);
    CHECK(!ui->s->was_moving, "and then it rests");
    // Upwards, into what nobody has seen: by as much as the wheel says
    show(true, b.p, 400); scrolls = true;
    *offset_of_view() = 25000;
    one_frame(); one_frame();
    move(200, 200);
    int wrong = 0;
    for (int i = 0; i < 40; i++) {
        p = seen_first(); was = on_screen(p);
        ev((Event){.type = EV_SCROLL, .x = 200, .y = 200, .dy = -30, .smooth = true});
        one_frame();
        if (fabsf(on_screen(p) - was - 60) > 1.5f) wrong++; // twice the way of the fingers
    }
    CHECK(!wrong, "%d of 40 steps upwards jumped", wrong);
    // To the end by key: it gets there, however wrong the guesses were
    show(true, b.p, 400); scrolls = true;
    ui_focus(ui, ID("ed"));
    key(KEY_END, MOD_CTRL);
    for (int i = 0; i < 900 && (e->pending || ui->s->was_moving); i++) one_frame();
    CHECK(e->caret.y > area.y && e->caret.y + e->caret.h <= ui->h - area.y + 1, "the cursor is in sight at the end: %.0f", e->caret.y);
    // Edits while it is still going on
    show(true, b.p, 400); scrolls = true;
    ui_focus(ui, ID("ed"));
    for (int i = 0; i < 10; i++) { ev((Event){.type = EV_TEXT, .text = "x"}); one_frame(); }
    CHECK(e->pending && str_starts(TEXT(), "xxxxxxxxxx"), "typing goes on meanwhile: %d wait, %.12s", e->pending, TEXT());
    while (e->pending) one_frame();
    sound(__LINE__);
    scrolls = false;
    buf_free(&b);
}

// Pictures in the letter itself: read by a thread, whatever becomes of the editor meanwhile
static void add_picture(Buf *b, int w, int h, u32 color, const char *more) {
    Image *im = image_new(w, h);
    for (int i = 0; i < w * h; i++) im->px[i] = color;
    Buf png = {0};
    png_encode(im->px, w, h, w, &png);
    buf_fmt(b, "<div><img %s src=\"data:image/png;base64,", more);
    base64_encode(png.p, png.n, false, b);
    buf_str(b, "\"></div>");
    buf_free(&png);
    image_free(im);
}
static float drawn_at(int p) { return e->box.v[p].y - e->top; } // the scroll area follows one frame later
static void test_pictures(void) {
    Buf b = {0};
    for (int i = 0; i < 40; i++) buf_str(&b, "<div>above</div>");
    int at_text = 42;
    add_picture(&b, 300, 200, 0xFF23806B, "");
    add_picture(&b, 100, 5000, 0xFF23806C, "width=50 height=70");
    for (int i = 0; i < 60; i++) buf_str(&b, "<div>below</div>");
    show(true, "", 400); // the frames come by hand from here on, so that nothing arrives before it is looked for
    new_html(b.p); scrolls = true;
    CHECK(waiting(e), "on its way");
    draw();
    *offset_of_view() = 1600;
    one_frame(); one_frame();
    if (waiting(e)) {
        int p = seen_first(), jumps = 0;
        float was = drawn_at(p), height = e->box.v[40].h, kept = e->box.v[41].h;
        CHECK(p > at_text && height > 90 && height < 120 && kept > 70, "frames in their places: %d, %.0f, %.0f", p, height, kept);
        for (double end = now_s() + STEADY; waiting(e) && now_s() < end;) { loop_step(.005); one_frame(); if (fabsf(drawn_at(p) - was) > 1.5f) jumps++; }
        one_frame(); one_frame();
        CHECK(e->box.v[40].h > 200 && !jumps && fabsf(drawn_at(p) - was) < 1.5f, "it is there, and what is read stays: %.0f, %d jumps, %.1f then %.1f", e->box.v[40].h, jumps, was, drawn_at(p));
    }
    scrolls = false;
    // Larger than any letter shows them
    b.n = 0;
    add_picture(&b, 4000, 3000, 0xFFC8385A, "");
    double t = calm_s();
    new_html(b.p);
    t = calm_s() - t;
#ifdef __SANITIZE_ADDRESS__
    const double most = .4; // to read it here would take seconds then
#else
    const double most = .05;
#endif
    CHECK(waiting(e) && t < most, "the interface goes on: %.0f ms", t * 1000);
    arrive();
    const Picture *q = &e->pics.v[1];
    CHECK(q->im && q->im->w == 1600 && q->im->h == 1200 && q->nw == 4000 && q->im->px[7] == 0xFFC8385A, "scaled down: %d", q->im ? q->im->w : 0);
    // The box gives no answer: it is asked again by itself; what is broken is not
    b.n = 0;
    add_picture(&b, 30, 30, 0xFFC8385C, "width=30 height=30");
    box_blind = true; new_html(b.p); arrive();
    CHECK(e->pics.v[1].state == PIC_LOST && !e->pics.v[1].im, "lost: %d", e->pics.v[1].state);
    box_blind = false; t = calm_s();
    CHECK(COMES(e->pics.v[1].im) && calm_s() - t < 10, "there at the second try");
    box_blind = true; new_html(b.p); arrive(); editor_free(e); e = editor_new(true); box_blind = false; // the letter goes meanwhile
    for (int i = 0; i < 120; i++) loop_step(.01);
    new_html("<img src=\"data:image/png;base64,iVBORw0KGgoAAAAN\">"); arrive(); CHECK(e->pics.v[1].state == PIC_BAD, "broken is broken");
    b.n = 0; add_picture(&b, 4000, 3000, 0xFFC8385A, ""); new_html(b.p); arrive();
    // A letter may not ask for ever more time
    e->pic_worked = 3000000000;
    b.n = 0;
    add_picture(&b, 20, 20, 0xFFC8385B, "width=20 height=20");
    editor_insert_html(e, b.p, (int)b.n);
    CHECK(!waiting(e) && !e->pics.v[2].im, "the rest stay frames");
    CHECK(strstr(HTML(), "width=\"20\" height=\"20\""), "and go out as they came");
    b.n = 0;
    buf_str(&b, "<img src=\"data:image/png;base64,iVBORw0KGgoAAAAAAAAAAAAA\">x");
    new_html(b.p); arrive();
    CHECK(!e->pics.v[1].im && !waiting(e), "a broken one");
    // The editor goes, or its window, while they are being read
    b.n = 0;
    add_picture(&b, 2000, 1500, 0xFF23806B, "");
    add_picture(&b, 2000, 1500, 0xFF23806C, "");
    for (int i = 0; i < 60; i++) {
        Editor *two[2] = {editor_new(true), editor_new(true)};
        for (int k = 0; k < 2; k++) editor_set_html(two[k], b.p, (int)b.n);
        usleep((unsigned)(i * 700));
        if (i % 3 == 0) loop_step(0);
        editor_free(two[i & 1]);
        if (i % 5 == 0) loop_step(.01);
        editor_free(two[!(i & 1)]);
    }
    Window *w2 = win_open("other", 300, 200, 100, 100, on_event, NULL);
    UI *was_ui = ui, *other = ui_new(w2);
    ui = other;
    new_html(b.p);
    draw();
    ui = was_ui;
    ui_free(other);
    win_close(w2);
    CHECK(waiting(e) && !e->ui, "its window is gone");
    arrive();
    CHECK(e->pics.v[1].im && e->pics.v[2].im, "and the pictures came all the same");
    draw();
    // Pasted, and the editor is gone
    Buf png = {0};
    u32 px[4] = {0xFF000000, 0xFF000000, 0xFF000000, 0xFF000000};
    png_encode(px, 2, 2, 2, &png);
    clip_set(&(ClipItem){"image/png", png.p, png.n}, 1);
    show(true, "", 400); key('v', MOD_CTRL); loop_step(0);
    show(true, "", 400);
    for (int i = 0; i < 20; i++) loop_step(.005);
    IS("");
    buf_free(&png);
    buf_free(&b);
}

static void test_speed(void) {
    Buf b = {0};
    for (int i = 0; i < 5000; i++) buf_fmt(&b, "<div>Paragraph %d of a very long letter, with <b>some bold words</b> and enough text that it has to be wrapped onto a second line at this width, more or less.</div>", i);
    double t0 = now_s();
    Editor *x = editor_new(true);
    editor_set_html(x, b.p, -1);
    double read = now_s() - t0;
    t0 = now_s();
    editor_height(ui, x, 400, (EditOpt){.type = T_READ});
    double first = now_s() - t0;
    editor_free(x);
    show(true, b.p, 400); scrolls = true; opt.type = T_READ;
    step(.02);
    double t1;
    int slices = 0;
    double most = 0, all = now_s();
    for (; e->pending && slices < 2000; slices++) { double a = now_s(); step(1 / 60.0); most = MAX(most, now_s() - a); }
    all = now_s() - all;
    t1 = now_s();
    for (int i = 0; i < 20; i++) step(1 / 60.0);
    double t2 = now_s();
    key(KEY_END, MOD_CTRL); settle(1);
    double t3 = calm_s();
    for (int i = 0; i < 40; i++) { ev((Event){.type = EV_TEXT, .text = "x"}); step(1 / 60.0); }
    double t4 = calm_s();
    key('a', MOD_CTRL); key('b', MOD_CTRL);
    double t5 = calm_s();
    area.w = 350; step(.02);
    double t6 = calm_s();
    printf("5000 paragraphs: read in %.0f ms, first layout %.0f ms, the rest in %d slices of %.1f ms (at most %.1f), at rest %.2f ms, a key %.2f ms, all bold %.0f ms, new width %.0f ms\n",
           read * 1e3, first * 1e3, slices, all / MAX(1, slices) * 1e3, most * 1e3, (t2 - t1) / 20 * 1e3, (t4 - t3) / 40 * 1e3, (t5 - t4) * 1e3, (t6 - t5) * 1e3);
#ifndef __SANITIZE_ADDRESS__
    CHECK((t4 - t3) / 40 < .016, "a key takes %.1f ms", (t4 - t3) / 40 * 1e3);
#endif
    buf_free(&b);
}

// ── Pictures ────────────────────────────────────────────────────
static const char *shots;
static const char letter[] =
    "<h1>Notes from Tbilisi</h1>"
    "<div>Dear Ana, the <b>drawings</b> arrived <i>yesterday</i>, and they are <u>better</u> than I <s>feared</s> hoped. The full set is on "
    "<a href='https://example.org/set'>our shared page</a>, and the file you want is <code>plan-04.svg</code>.</div><div><br></div>"
    "<h2>What is left</h2>"
    "<ul><li>Choose the paper; the <span style='background-color:#fff176'>warm white</span> looks best</li>"
    "<li>Ask the printer about<ul><li>the price for 500 copies, folded once and packed so that they survive the post</li><li>dates in January</li></ul></li>"
    "<li>წერილი ქართულად, 日本語、 and שלום עולם too 👩‍🎨🇬🇪</li></ul><div><br></div>"
    "<ol><li>First this</li><li>then that</li></ol><div><br></div>"
    "<blockquote>Can we see the second colour in <span style='color:#1c5c9e'>Prussian blue</span>?<blockquote>And in <span style='color:#c8385a'>carmine</span>?</blockquote></blockquote><div><br></div>"
    "<table border=1><tr><th style='width:46%'>Sheet</th><th style='width:27%'>Size</th><th>Copies</th></tr><tr><td>Cover</td><td>A5</td><td align=right>500</td></tr><tr><td>Inside pages, printed on both sides</td><td>A4</td><td align=right>2 000</td></tr></table>"
    "<pre>for (int i = 0; i < 4; i++)\n    fold(sheet[i]);</pre>"
    "<h3>A picture</h3><div><img src='cid:pic' width='240'></div><hr>"
    "<div style='text-align:center'>With best wishes</div><div style='text-align:right'>Nino, with a wrogn word</div>";
static void shot(const char *name) {
    char p[512];
    snprintf(p, sizeof p, "%s/%s.png", shots, name);
    win_redraw(win);
    CHECK(headless_shot(win, p), "no picture %s", p);
}
static void pictures(void) {
    int asked = 0;
    Image *im = image_new(480, 270);
    for (int y = 0; y < 270; y++)
        for (int x = 0; x < 480; x++) {
            bool hill = y > 180 + 40 * sinf((float)x / 70) , sun = hypotf((float)x - 350, (float)y - 80) < 38;
            im->px[y * 480 + x] = hill ? 0xFF23806B - (u32)(y / 12) * 0x010101 : sun ? 0xFFFFCB2E : 0xFF2C5F93 + (u32)(y / 4) * 0x010101;
        }
    for (int dark = 0; dark < 2; dark++)
        for (int scale = 1; scale <= 2; scale++) {
            char name[64];
            ui_set_theme(dark);
            headless_set_size(win, 640, 1180, (float)scale);
            show(true, letter, 580);
            area.x = 30;
            opt.placeholder = "Write your letter";
            editor_set_image(e, "pic", im);
            editor_set_spell(e, spells, &asked);
            editor_find(e, "arrived", 0);
            Pos p = e->c;
            editor_select(e, 0, 0);
            e->a = (Pos){p.p, 9}; e->c = (Pos){p.p + 0, 60};
            step(.02);
            snprintf(name, sizeof name, "letter-%s-%d", dark ? "dark" : "light", scale);
            shot(name);
            for (int i = 0; i < e->doc.n; i++) if (e->doc.v[i]->n == 3 && !strcmp(e->doc.v[i]->s, OBJ)) { e->a = (Pos){i, 0}; e->c = (Pos){i, 3}; }
            step(.02);
            snprintf(name, sizeof name, "picture-%s-%d", dark ? "dark" : "light", scale);
            shot(name);
        }
    show(true, "", 580); opt.placeholder = "Write your letter"; step(.02); shot("empty-dark");
    ui_set_theme(false); step(.02); shot("empty-light");
    keys("See here"); at_(4, 8); key('k', MOD_CTRL); settle(.5); shot("link-light");
    key(KEY_ESC, 0);
    show(true, "", 580);
    image_free(im);
}

// The line above the text: while it is read nothing that is typed gets into it, then "Try again" and "Remove them and edit"
static bool named(const char *name, Rect *r) {
    for (int i = 0; i < ui->s->nodes.n; i++) if (!strncmp(ui->s->nodes.v[i].name, name, strlen(name))) { if (r) *r = ui->s->nodes.v[i].r; return true; }
    return false;
}
static void press_named(const char *name) { Rect r = {0}; CHECK(named(name, &r), "no %s", name); click(r.x + 20, r.y + 10, 1); settle(.3); }
static void wait_real(bool (*fn)(void)) { for (int i = 0; i < 1000 && !fn(); i++) { loop_step(.005); step(.02); } }
static bool said(void) { return named("The formatting and the pictures are still", NULL); }
static bool whole(void) { return !e->late; }
static bool failed(void) { return e->late && !e->late->job; }
static void test_late_seen(void) {
    static const char *const own = "<div>Some <b>heavy</b> words</div>";
    html_patience = .01;
    show(true, "", 400);
    box_hangs = true;
    editor_set_html(e, own, -1);
    step(.02); CHECK(!said(), "no word about what may come at once");
    wait_real(said); CHECK(said(), "it is said"); shot("late-reads");
    u64 version = editor_version(e);
    keys("typed"); key(KEY_BACKSPACE, 0); key(KEY_ENTER, 0); key('b', MOD_CTRL); key('v', MOD_CTRL); loop_step(0); step(.02);
    CHECK(editor_version(e) == version && !changed_any, "nothing that is typed gets into it");
    box_hangs = false; wait_real(whole); step(.02);
    CHECK(!e->late && !said(), "it has come"); ISH(own);
    key(KEY_END, MOD_CTRL); keys("!"); ISH("<div>Some <b>heavy</b> words!</div>");
    html_patience = 60;
    box_dead = true; editor_set_html(e, own, -1); step(.02);
    CHECK(named("The formatting and the pictures could not", NULL), "it failed, and says so"); shot("late-failed");
    ui_set_theme(false); step(.02); shot("late-failed-light"); ui_set_theme(true);
    box_dead = false; press_named("Try again"); wait_real(whole); CHECK(!e->late, "a second try"); ISH(own);
    box_dead = true; editor_set_html(e, own, -1); step(.02); press_named("Try again"); wait_real(failed); CHECK(failed(), "in vain"); step(.02);
    press_named("Remove them and edit"); CHECK(!named("The formatting", NULL), "no line any more"); ISH(own);
    key(KEY_END, MOD_CTRL); keys("!"); ISH("<div>Some heavy words!</div>");
    box_dead = false; html_patience = 60;
}

// Pasted, or a template: its words stand there at once, and the rest takes their place when it comes (401)
static bool part_told(void) { return !e->late || !e->late->job; }
static bool part_said(void) { return named("Only the words were put in", NULL); }
static void test_late_part(void) {
    static const char *const part = "<b>bold</b> and <a href=\"https://x.example/\">a link</a>";
    Buf got = {0};
    show(true, "<div>Before after</div>", 400);
    editor_select(e, 7, 7); editor_insert_html(e, part, -1);
    editor_html(e, &got); // when the box is in time
    char *want = xstrdup(got.p);
    CHECK(strstr(want, "<b>bold</b>") && strstr(want, "x.example"), "%s", want);
    html_patience = .01;
    for (int own = 0; own < 2; own++) {
        show(true, "<div>Before after</div>", 400); html_patience = .01;
        editor_select(e, 7, 7);
        box_hangs = true;
        if (own) editor_insert_html(e, part, -1);
        else { ClipItem it = {"text/html", (char *)part, strlen(part)}; clip_set(&it, 1); key('v', MOD_CTRL); loop_step(0); step(.02); }
        CHECK(e->late && !locked(e) && !strcmp(TEXT(), "Before bold and a linkafter"), "its words at once: %s", TEXT());
        got.n = 0; editor_html(e, &got); CHECK(strstr(got.p, "Before bold and a link"), "and they are what is saved: %s", got.p);
        CHECK(!editor_broken(e), "whole");
        if (!own) {
            step(1); keys("z"); CHECK(!strcmp(TEXT(), "Before bold and a linkzafter"), "one goes on writing: %s", TEXT());
            editor_select(e, 0, 0); keys("Y"); editor_select(e, 25, 25);
        }
        if (own) { wait_real(said); CHECK(said(), "it is said"); shot("late-part"); }
        changed_any = false;
        box_hangs = false; wait_real(whole); settle(.8);
        CHECK(!e->late && changed_any, "it has come, and the letter is told");
        if (!own) {
            CHECK(!strcmp(TEXT(), "YBefore bold and a linkzafter"), "what was typed stands where it was: %s", TEXT());
            got.n = 0; editor_html(e, &got); CHECK(strstr(got.p, "YBefore <b>bold</b>") && strstr(got.p, "x.example"), "around it: %s", got.p);
            int a, b; editor_selection(e, &a, &b); CHECK(a == 25 && b == 25, "the cursor too: %d", a);
        }
        else { got.n = 0; editor_html(e, &got); CHECK(str_eq(got.p, want), "as if it had been in time: %s", got.p); }
        if (own) { editor_undo(e); CHECK(!strcmp(TEXT(), "Before after"), "one step to undo: %s", TEXT()); editor_redo(e); got.n = 0; editor_html(e, &got); CHECK(str_eq(got.p, want), "and back"); }
    }
    // Typed right behind a list: it goes on in its last item, as if it had been in time. In the middle of a line the line goes on
    for (int mid = 0; mid < 2; mid++) {
        show(true, mid ? "<div>ab</div>" : "<div>a</div>", 400); html_patience = .01; editor_select(e, 1, 1); box_hangs = true;
        editor_insert_html(e, "<b>x</b><ul><li>one</li><li>two</li></ul>", -1); keys("more"); box_hangs = false; wait_real(whole);
        CHECK(!strcmp(TEXT(), mid ? "ax\none\ntwomoreb" : "ax\none\ntwomore") && strstr(HTML(), "<b>x</b>"), "%s", HTML());
        if (!mid) CHECK(strstr(HTML(), "<li>twomore</li>"), "%s", HTML());
        editor_undo(e); CHECK(!strcmp(TEXT(), mid ? "ax\none\ntwomoreb" : "ax\none\ntwomore") && !strstr(HTML(), "<li>"), "one step: %s", HTML());
        CHECK(!editor_broken(e), "whole");
    }
    // Nothing but a picture: there are no words, and still it comes
    show(true, "<div>x</div>", 400); html_patience = .01; box_hangs = true; editor_insert_html(e, "<img src=\"https://x.example/p.png\">", -1);
    CHECK(e->late && !strcmp(TEXT(), "x"), "nothing to be seen"); keys("w"); box_hangs = false; wait_real(whole); got.n = 0; editor_html(e, &got); CHECK(strstr(got.p, "p.png") != NULL, "there: %s", got.p);
    // Changed among its own words, or taken back: nothing is overwritten. The first is told
    for (int undone = 0; undone < 2; undone++) {
        show(true, "<div>Before after</div>", 400); html_patience = .01; editor_select(e, 7, 7); box_hangs = true; editor_insert_html(e, part, -1); step(.02);
        if (undone) editor_undo(e); else { editor_select(e, 9, 9); keys("X"); editor_select(e, 0, 0); keys("Y"); }
        char *is = xstrdup(TEXT()); box_hangs = false; wait_real(part_told); step(.02);
        if (!undone) CHECK(!strcmp(TEXT(), is) && part_said() && !named("Try again", NULL), "kept as it was changed, and told: %s", TEXT());
        else CHECK(!strcmp(TEXT(), "Before after") && !part_said(), "taken back: %s", TEXT());
        free(is);
    }
    // A second one before the first has come: that one keeps only its words, and it is told
    show(true, "<div>Before after</div>", 400); html_patience = .01; editor_select(e, 7, 7); box_hangs = true;
    editor_insert_html(e, part, -1); editor_insert_html(e, "<i>two</i>", -1); box_hangs = false; wait_real(part_told); step(.02);
    CHECK(strstr(HTML(), "a link<i>two</i>") && part_said(), "%s", HTML());
    keys("!"); CHECK(part_said(), "whoever types on sees it"); press_named("Close"); CHECK(!part_said(), "until it is closed");
    // It fails: that is said, nothing is locked, the line goes with the next change; or it is tried again
    html_patience = 60;
    for (int again = 0; again < 2; again++) {
        show(true, "<div>Before after</div>", 400); editor_select(e, 7, 7);
        box_dead = true; editor_insert_html(e, part, -1); box_dead = false; step(.02);
        CHECK(part_said() && !locked(e), "only the words, and it says so"); if (!again) shot("late-part-failed");
        CHECK(!named("Remove them and edit", NULL), "nothing to be chosen there");
        if (again) { press_named("Try again"); wait_real(whole); got.n = 0; editor_html(e, &got); CHECK(str_eq(got.p, want), "a second try: %s", got.p); }
        else { keys("z"); CHECK(part_said() && !strcmp(TEXT(), "Before bold and a linkzafter"), "written on: %s", TEXT()); }
        CHECK(!editor_broken(e), "whole");
        if (!again) { Rect r = {0}; CHECK(named("Close", &r), "it can be closed"); click(r.x + 10, r.y + 10, 1); settle(.3); keys("z"); CHECK(!part_said(), "and stays closed"); }
    }
    // Taken back while the line stands there: it goes too
    show(true, "<div>Before after</div>", 400); editor_select(e, 7, 7); box_dead = true; editor_insert_html(e, part, -1); box_dead = false; step(.02);
    CHECK(part_said(), "there"); editor_undo(e); step(.02); CHECK(!part_said(), "and gone with them");
    // One has gone on writing before it failed: it is said all the same, once for whoever sends the letter, and it can still be tried again
    show(true, "<div>Before after</div>", 400); html_patience = .01; editor_select(e, 7, 7); box_hangs = true; editor_insert_html(e, part, -1);
    CHECK(editor_part_coming(e) && !editor_part_lost(e), "on its way");
    keys("z"); box_dead = true; box_hangs = false; wait_real(part_told); box_dead = false; step(.02);
    CHECK(part_said() && !editor_part_coming(e) && editor_part_lost(e) && !editor_part_lost(e), "said, and once to be stopped for");
    press_named("Try again"); wait_real(whole); CHECK(strstr(HTML(), "<b>bold</b>") && !strcmp(TEXT(), "Before bold and a linkzafter"), "%s", HTML());
    // Taken back before it failed: there is nothing to be said
    show(true, "<div>Before after</div>", 400); html_patience = .01; editor_select(e, 7, 7); box_hangs = true; editor_insert_html(e, part, -1); editor_undo(e);
    box_dead = true; box_hangs = false; wait_real(part_told); box_dead = false; step(.02); CHECK(!part_said() && !editor_part_lost(e), "nothing");
    html_patience = 60;
    // Into a letter whose own looks failed, when the person has taken its words
    show(true, "", 400); box_dead = true; editor_set_html(e, "<b>own</b>", -1); box_dead = false; e->late->open = true;
    editor_select(e, 3, 3); editor_insert_html(e, "<i>more</i>", -1); ISH("<div>own<i>more</i></div>");
    free(want); buf_free(&got);
}

int main(void) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    char dir[] = "/tmp/fosta-edit-XXXXXX";
    if (!mkdtemp(dir)) return 1;
    shots = getenv("SHOTS");
    if (!shots) shots = dir;
    setenv("HOME", dir, 1);
    setenv("XDG_CONFIG_HOME", dir, 1);
    setenv("XDG_CACHE_HOME", dir, 1);
    test_typing();
    test_undo();
    test_styles();
    test_paragraphs();
    test_markdown();
    test_html();
    test_grounds();
    test_scripts();
    test_spans();
    test_loose();
    test_lines_kept();
    test_turned();
    test_numbers();
    test_small_ones();
    test_tables();
    test_api();
    test_random();
    test_wire();
    if (!plat_init(true)) return 1;
    font_init();
    ui_clock = clock_fake;
    win = win_open("test", 640, 480, 100, 100, on_event, NULL);
    ui = ui_new(win);
    headless_set_size(win, 640, 480, 1);
    box_apart = true;
    test_late();
    test_late_seen();
    test_late_part();
    box_apart = false;
    test_keys();
    test_paste();
    test_pointer();
    test_view();
    test_wide_cells();
    test_places();
    test_way_out();
    test_drag_out();
    test_long();
    test_pictures();
    test_speed();
    pictures();
    editor_free(e);
    take(NULL, NULL);
    free(clip_text);
    ui_free(ui);
    win_close(win);
    plat_shutdown();
    render_shutdown();
    char cmd[64];
    snprintf(cmd, sizeof cmd, "rm -rf %s", dir);
    if (system(cmd)) bad++;
    printf("%d checks, %d bad\n", checks, bad);
    return bad != 0;
}
