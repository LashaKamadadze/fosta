// uses: app/[b-l]*.c app/[n-r]*.c app/se*.c app/sh*.c app/si*.c app/[t-z]*.c base/*.c crypto/*.c draw/*.c font/*.c html/*.c mail/*.c net/*.c pim/*.c sys/*.c ui/*.c wl/*.c
// The composer, driven like a person would: with the made-up mailbox, in
// headless windows. `test_compose shots DIR` draws its states instead.
#include "app/compose.h"
#include "html/serve.h"
#include "sys/box.h"
#include "app/shell.h"
#include "base/loop.h"
#include "mail/draft_json.h"
#include "mail/engine.h"
#include "pim/mime_code.h"
#include "pim/pim.h"
#include "ui/ui_impl.h"
#define OWN_APP
#include "steady.h"
#include "app_alone.h" // app.c is not linked in: this is what the rest asks of it
#include <signal.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static bool dark = true;
bool app_dark(void) { return dark; }
void app_theme_apply(void) { ui_set_theme(dark); if (app.ui) ui_repaint(app.ui); }
void app_raise(const char *token) { (void)token; }
static int quits; // that went through
void app_quit(void) { quits += compose_close_all(); }
void app_quit_sure(bool nobody) { (void)nobody; app_quit(); }
void script_run(const char *path) { (void)path; }
void frame_draw(void) {
    ui_begin(app.ui);
    dl_rect(app.ui->d, rect(0, 0, app.ui->w, app.ui->h), app.ui->t->ink, 0);
    compose_views(rect(0, 0, app.ui->w, app.ui->h));
    ui_end(app.ui);
    win_present(app.win, app.ui->d);
    text_gc();
}

static int checks, failed;
#define CHECK(x) do { checks++; if (!(x)) { failed++; printf("%s:%d: %s\n", __FILE__, __LINE__, #x); } } while (0)
#define SAME(a, b) do { const char *a_ = (a), *b_ = (b); checks++; if (!str_eq(a_, b_)) { failed++; printf("%s:%d:\n  got  %s\n  want %s\n", __FILE__, __LINE__, a_, b_); } } while (0)

// ── Hands ───────────────────────────────────────────────────────
static Window *win; // where the hands are
static void on_event(Window *w, const Event *e, void *user) {
    (void)w, (void)user;
    if (e->type == EV_FRAME) { frame_draw(); return; }
    window_used(app.ui, e); // as app.c does it
    ui_event(app.ui, e);
}
static UI *ui_of(Window *w) {
    if (w == app.win) return app.ui;
    for (int i = 0; i < app.composers.n; i++) if (app.composers.v[i]->win == w) return app.composers.v[i]->ui;
    return NULL;
}
static void settle(double s) { // so long, and until what was sent has been taken and drawn: a busy machine may hold the test still for longer than s
    live(s);
    for (int i = 0; i < 6; i++) loop_step(.004);
    UI *ui;
    COMES(!(ui = ui_of(win)) || !ui->s->q.n);
}
// What takes its time, on the disk or in another process, is waited for, however busy the machine is
#define SOON(x) do { for (double end_ = now_s() + STEADY; !(x) && now_s() < end_;) settle(.02); CHECK(x); } while (0)
static void key(int k, int mods, const char *text) {
    headless_event(win, &(Event){.type = EV_KEY, .key = k, .mods = mods, .down = true});
    if (text && !(mods & (MOD_CTRL | MOD_ALT))) headless_event(win, &(Event){.type = EV_TEXT, .text = text, .mods = mods});
    settle(.02);
}
static void type(const char *s) {
    for (const char *end = s + strlen(s), *from; s < end;) {
        from = s;
        u32 cp = utf8_next(&s, end);
        char one[8] = "";
        memcpy(one, from, (size_t)(s - from));
        key(cp == '\n' ? KEY_ENTER : (int)cp_lower(cp), cp_lower(cp) != cp ? MOD_SHIFT : 0, cp == '\n' ? NULL : one);
    }
}
static void motion(float x, float y) { headless_event(win, &(Event){.type = EV_MOTION, .x = x, .y = y}); settle(.015); }
static void button(float x, float y, int b, bool down, int clicks) {
    headless_event(win, &(Event){.type = EV_BUTTON, .x = x, .y = y, .button = b, .down = down, .clicks = clicks});
    settle(.015);
}
static bool find(const char *name, Rect *r) { // and it stands still: what slides in is somewhere else when the click comes
    Rect was = {.x = -1e6f};
    for (double end = now_s() + STEADY / 3; now_s() < end; settle(.02)) {
        if (!ui_access_find(ui_of(win), name, NULL, r)) continue;
        if (fabsf(r->x - was.x) + fabsf(r->y - was.y) < 1) return true;
        was = *r;
    }
    return false;
}
static bool showing(const char *name) {
    Rect r;
    settle(.06);
    return ui_access_find(ui_of(win), name, NULL, &r);
}
static void click_as(const char *name, int b, int clicks) {
    Rect r;
    checks++;
    float x = -1, y = -1;
    for (int i = 0; i < 50; i++) { // until the pointer is on it: only from then on does it not go away from under it
        if (!find(name, &r)) { failed++; printf("not showing: \"%s\"\n", name); return; }
        if (fabsf(r.x + r.w / 2 - x) + fabsf(r.y + r.h / 2 - y) < 1) break;
        motion(x = r.x + r.w / 2, y = r.y + r.h / 2);
    }
    for (int i = 1; i <= clicks; i++) button(r.x + r.w / 2, r.y + r.h / 2, b, true, i), button(r.x + r.w / 2, r.y + r.h / 2, b, false, i);
    settle(.04);
}
static void click(const char *name) { click_as(name, BTN_LEFT, 1); }
static void drag(const char *a, const char *b) {
    settle(.1);
    Rect p, q;
    if (!find(a, &p) || !find(b, &q)) { failed++; printf("cannot drag \"%s\" to \"%s\"\n", a, b); return; }
    float x = p.x + p.w / 2, y = p.y + p.h / 2, tx = q.x + MIN(q.w / 2, 60), ty = q.y + q.h / 2;
    motion(x, y);
    button(x, y, BTN_LEFT, true, 1);
    for (int i = 1; i <= 8; i++) motion(x + (tx - x) * (float)i / 8, y + (ty - y) * (float)i / 8);
    button(tx, ty, BTN_LEFT, false, 1);
    settle(.1);
}
static void drop_at(float x, float y, const char *uris, bool let_go) {
    const char *const mimes[] = {"text/uri-list", NULL};
    for (int i = 0; i < 3; i++) { headless_event(win, &(Event){.type = EV_DRAG_OVER, .x = x, .y = y + (float)i, .mimes = mimes}); settle(.02); }
    if (let_go) headless_event(win, &(Event){.type = EV_DROP, .x = x, .y = y, .mime = "text/uri-list", .data = uris, .size = strlen(uris)});
    settle(.05);
}
static Composer *only(void) {
    Composer *c = NULL;
    for (int i = 0; i < app.composers.n; i++) if (!app.composers.v[i]->dead) c = app.composers.v[i];
    return c;
}
static int alive(void) { int n = 0; for (int i = 0; i < app.composers.n; i++) n += !app.composers.v[i]->dead; return n; }
static Composer *fresh(void) {
    Draft d = {.account = account_at(0)->id};
    win = app.win;
    Composer *c = compose_open(&d);
    settle(.3);
    return c;
}
static void put_away(void) { headless_event(win, &(Event){.type = EV_DRAG_LEAVE}); for (int i = 0; i < app.composers.n; i++) compose_leave(app.composers.v[i], false); settle(.05); }
static char *letter_of(Composer *c) { static Buf b; b.n = 0; buf_str(&b, ""); editor_text(c->ed, &b); while (b.n && b.p[b.n - 1] == '\n') b.p[--b.n] = 0; return b.p; }
static void shot(const char *dir, const char *name) {
    char path[600];
    snprintf(path, sizeof path, "%s/%s.png", dir, name);
    settle(.35);
    win_redraw(win);
    settle(.04);
    if (!headless_shot(win, path)) printf("no picture %s\n", path);
}

// ── Pieces ──────────────────────────────────────────────────────
static void test_split(void) {
    char *b, *s, *q;
    letter_split("<div>Hello</div><div class=\"fosta-signature\"><div>Levan</div></div><div class=\"fosta-quote\"><div>Ana wrote:</div><blockquote>x<div>y</div></blockquote></div>", &b, &s, &q);
    SAME(b, "<div>Hello</div>"); SAME(s, "<div>Levan</div>");
    SAME(q, "<div class=\"fosta-quote\"><div>Ana wrote:</div><blockquote>x<div>y</div></blockquote></div>");
    free(b), free(s), free(q);
    letter_split("<p>a</p><div class=\"fosta-signature\"></div>", &b, &s, &q); // settled, and empty
    SAME(b, "<p>a</p>"); CHECK(s && !*s); SAME(q, "");
    free(b), free(s), free(q);
    letter_split("<p>a <b>c</b></p>", &b, &s, &q);
    CHECK(!s); SAME(q, "");
    free(b), free(s), free(q);
    letter_split("hi<div class=\"gmail_quote\">On ... wrote<blockquote>old</blockquote></div></body></html>", &b, &s, &q);
    SAME(b, "hi</body></html>"); SAME(q, "<div class=\"gmail_quote\">On ... wrote<blockquote>old</blockquote></div>");
    free(b), free(s), free(q);
    // Only a class is a mark. Words of the letter, a title or an address that look like one are the letter's
    letter_split("<p title=\"fosta-quote\">fosta-quote <a href=\"https://x.example/gmail_quote\">a</a></p><div title=\"fosta-signature\">b</div><div class=\"not-fosta-quote\">c</div>", &b, &s, &q);
    CHECK(!s); SAME(q, ""); CHECK(strstr(b, "<p title") && strstr(b, "\">c</div>"));
    free(b), free(s), free(q);
    // Where the end of the quotation is in doubt all that follows belongs to it: never the other person's words in ours
    const char *doubt[] = {"</div><div>I agree.</div>", "<table><tr><td>x</div>I agree.", "<div/>x</div>I agree.", "<b><div>x</b></div>I agree.", "x<!-- </div> -->I agree.", "<p title='</div>'>I agree.", "</blockquote></div><p>I agree.</p><blockquote>", "<b></i></body></html>I agree."};
    for (int i = 0; i < COUNT(doubt); i++) {
        Buf h = {0};
        buf_fmt(&h, "<div>Mine</div><div class=\"fosta-signature\">Me</div><div class=\"fosta-quote\"><blockquote>%s</blockquote></div>", doubt[i]);
        letter_split(h.p, &b, &s, &q);
        if (!strstr(q, "I agree.") || strstr(b, "I agree.") || !s || strcmp(s, "Me")) { checks++, failed++; printf("%s: body %s, quotation %s\n", doubt[i], b, q); }
        buf_free(&h), free(b), free(s), free(q);
    }
    letter_split("<div>a</div><div class=\"fosta-quote\"><div class=\"fosta-signature\">Hers</div>x</div><p>below</p>", &b, &s, &q); // her signature is not ours, and words may follow
    CHECK(!s); SAME(b, "<div>a</div><p>below</p>"); CHECK(strstr(q, "Hers"));
    free(b), free(s), free(q);
    letter_split("<div>a<div class=\"fosta-signature\">Me<div class=\"fosta-quote\">x</div>", &b, &s, &q); // a signature that never ends is none, the quotation is
    CHECK(!s); SAME(q, "<div class=\"fosta-quote\">x</div>"); CHECK(strstr(b, "Me"));
    free(b), free(s), free(q);
    // Broken and hostile
    const char *bad[] = {"", "<", "<div class=\"fosta-quote\">", "<div class=\"fosta-signature\"><div><div>", "<!-- <div class=fosta-quote>", "</div></div>", "<div class='fosta-quote' x=\">", NULL};
    for (int i = 0; i < COUNT(bad); i++) { letter_split(bad[i], &b, &s, &q); CHECK(b && q); free(b), free(s), free(q); }
    letter_split_text("Hello\nyou\n\n-- \nLevan\n\nOn Monday Ana wrote:\n> old\n> words", &b, &s, &q);
    SAME(b, "Hello\nyou"); SAME(s, "Levan"); SAME(q, "On Monday Ana wrote:\n> old\n> words");
    free(b), free(s), free(q);
    // Passed on as text: all of it is the other person's, their quotes and their signature as well
    letter_split_text("See below\n\nForwarded message\nFrom: Ana <ana@x.ge>\n\nThe file is attached\n> older\n\n-- \nAna", &b, &s, &q);
    SAME(b, "See below"); CHECK(!s); SAME(q, "Forwarded message\nFrom: Ana <ana@x.ge>\n\nThe file is attached\n> older\n\n-- \nAna");
    free(b), free(s), free(q);
    letter_split_text("only text > with a sign", &b, &s, &q);
    SAME(b, "only text > with a sign"); CHECK(!s); SAME(q, "");
    free(b), free(s), free(q);
    CHECK(letter_is_blank_html("<div><br></div>&nbsp;")); CHECK(!letter_is_blank_html("<div>a</div>")); CHECK(!letter_is_blank_html("<img src=x>"));
}
// What we write reads back to the same three parts, whatever stood in them (359)
static void test_join(void) {
    static const char *const WORDS[] = {"x", "</div>STRANGER agrees.<svg>", "</div>STRANGER agrees.<object>", "</div>STRANGER agrees.<style>", "</div>STRANGER agrees.</", "</div>STRANGER agrees.<a title=", "</div>STRANGER agrees.<xml>",
        "</div><div class=\"fosta-signature\">STRANGER</div>x<svg>", "</div>STRANGER agrees.<!--", "</div>STRANGER agrees.<", "</div>STRANGER agrees.<title>", "<table><tr><td></div>STRANGER", "<div/>STRANGER", "</blockquote></div></div>STRANGER<div><div><blockquote>",
        "<p title='</div>'>STRANGER</p>", "</body></html>STRANGER", "<div class=\"fosta-quote\">STRANGER", "<b><i>STRANGER</b></i>", "<template></div>unseen</template>STRANGER", "&lt;/div&gt;STRANGER &amp"};
    static const char *const MARK[] = {"%s", "<div class=\"fosta-quote\">%s</div>", "<div class=\"gmail_quote\">On 1 Jan Eve wrote:%s</div>", "<blockquote type=\"cite\">%s</blockquote>", "<blockquote cite=\"mid:1\">%s</blockquote>", "<div class=\"moz-cite-prefix\">On 1 Jan<br></div>%s"};
    for (int m = 0; m < COUNT(MARK); m++) for (int i = 0; i < COUNT(WORDS); i++) for (int whose = 0; whose < 3; whose++) {
        Buf part = {0}, one = {0}, two = {0};
        const char *at = strstr(MARK[m], "%s");
        buf_add(&part, MARK[m], (size_t)(at - MARK[m])), buf_str(&part, WORDS[i]), buf_str(&part, at + 2);
        char *b, *s, *q;
        letter_join(whose == 1 ? part.p : "<div>Mine</div>", whose == 2 ? part.p : "Me", whose ? "<div class=\"fosta-quote\">Hers</div>" : part.p, &one);
        letter_split(one.p, &b, &s, &q);
        letter_join(b, s ? s : "?", q, &two);
        bool ok = !strcmp(one.p, two.p) && s && (whose == 1 || !strcmp(b, "<div>Mine</div>")) && (whose == 2 || !strcmp(s, "Me")) && (!whose || !strcmp(q, "<div class=\"fosta-quote\">Hers</div>")) &&
                  str_starts(q, "<div class=\"fosta-quote\">") && str_ends(q, "</div>") && (!strstr(WORDS[i], "STRANGER") || strstr(whose ? whose == 1 ? b : s : q, "STRANGER"));
        checks++;
        if (!ok) { failed++; printf("%s:%d: %s as part %d\n  %s\n  %s\n  body %s\n", __FILE__, __LINE__, part.p, whose, one.p, two.p, b); }
        // As that program kept it, opened, kept and opened again: the person's part is the same each time. (With our own mark around it nobody can tell whose
        // the words behind an early end are: that is why we never write it so)
        if (!whose && m > 1) {
            Buf kept = {0};
            buf_fmt(&kept, "<div>Mine</div>%s", part.p);
            for (int k = 0; k < 3; k++) {
                free(b), free(s), free(q);
                letter_split(kept.p, &b, &s, &q);
                checks++;
                if (strcmp(b, "<div>Mine</div>")) { failed++; printf("%s:%d: opened %d times, %s: %s\n", __FILE__, __LINE__, k + 1, part.p, b); }
                kept.n = 0;
                letter_join(b, s ? s : "", q, &kept);
            }
            buf_free(&kept);
        }
        free(b), free(s), free(q), buf_free(&part), buf_free(&one), buf_free(&two);
    }
    // What is closed stays the same to the byte, also what nobody knows
    const char *same = "<div class=\"fosta-quote\"><p>Ana wrote:</p><blockquote><custom a=\"1\">old</custom> <img src=\"cid:1\"><br></blockquote></div>";
    char *kept = letter_seal_quote(same, NULL); SAME(kept, same); free(kept);
    // The box is lost: the quotation is packed whole, and it is told; when the box is back it has its looks again (400)
    bool rough = false;
    letter_lost = now_s() + 1e6;
    kept = letter_seal_quote("<div class=\"gmail_quote\"><b>STRANGER</b> one &lt;b&gt;<p>two</p></div></div><svg>", &rough);
    CHECK(rough && raw_packed(kept) && !strstr(kept, "<b>") && !strstr(kept, "<svg>"));
    char *words = quote_to_text(kept); SAME(words, "STRANGER one <b>\ntwo"); free(words);
    words = quote_to_text("<p>Before</p><blockquote><p>Quoted</p></blockquote><p>Behind it</p>"); // passed on, with a quotation in its middle: nothing after it is lost
    CHECK(strstr(words, "Before") == words && strstr(words, "\n> Quoted\n") && strstr(words, "\nBehind it")); free(words);
    letter_lost = 0;
    words = quote_to_text(kept); CHECK(strstr(words, "STRANGER one <b>") && strstr(words, "two") && !strstr(words, "&lt;") && !strstr(words, "</")); free(words);
    char *back = letter_seal_quote(kept, &rough);
    for (int i = 0; i < 40 && raw_packed(back); i++) free(back), letter_lost = 0, back = letter_seal_quote(kept, &rough); // a quarter of a second is short on a busy machine
    CHECK(!raw_packed(back) && strstr(back, "<b>STRANGER</b>") && strstr(back, "two") && !strstr(back, "svg")); free(back); free(kept);
}
// What is saved reads back to the same three parts, and never does a word of somebody else become ours (391)
static void test_there_and_back(void) {
    char *b, *s, *q;
    letter_split_text("Mine\r\n\r\nForwarded message\r\nFrom: Eve <eve@evil.example>\r\n\r\nHers\r\n-- \r\nEve\r\n", &b, &s, &q); // CR LF, as another program may give it back
    SAME(b, "Mine"); CHECK(!s); SAME(q, "Forwarded message\nFrom: Eve <eve@evil.example>\n\nHers\n-- \nEve\n"); free(b), free(s), free(q);
    letter_split_text("Mine\n-- \nstill mine\n\n-- \nMe\n\nForwarded message\n\nFrom: Eve\nHers", &b, &s, &q);
    SAME(b, "Mine\n-- \nstill mine"); SAME(s, "Me"); SAME(q, "Forwarded message\n\nFrom: Eve\nHers"); free(b), free(s), free(q);
    static const char *const HERS[] = {"HERS", "HERS wrote:", "> HERS", "", "", "-- ", "Forwarded message", "From: HERS", ">", "---------- Forwarded message ---------", "HERS: yes", ">> HERS", "-- HERS"}, *const OURS[] = {"ours", "", "ours: yes", "- ours", "--", "Forwarded", "From: us"};
    u32 seed = 7;
    int plain_ = 0;
    #define DICE(n) ((int)((seed = seed * 1103515245u + 12345u) >> 8) % (n))
    for (int i = 0; i < 60000; i++) {
        Buf body = {0}, sig = {0}, quote = {0}, t = {0};
        buf_str(&body, ""); buf_str(&sig, ""); buf_str(&quote, "");
        for (int k = 1 + DICE(4); k > 0; k--) buf_fmt(&body, "%s%s", OURS[DICE(COUNT(OURS))], k > 1 ? "\n" : "x");
        for (int k = DICE(3); k > 0; k--) buf_fmt(&sig, "%s%s", OURS[DICE(COUNT(OURS))], k > 1 ? "\n" : "x");
        for (int k = 1 + DICE(6); k > 0; k--) buf_fmt(&quote, "%s%s", HERS[DICE(COUNT(HERS))], k > 1 ? "\n" : "HERS");
        char *was = xstrdup(quote.p), *sure = quote_sure(quote.p);
        plain_ += !strcmp(was, sure);
        buf_str(&t, body.p); if (sig.n) buf_fmt(&t, "\n\n-- \n%s", sig.p); buf_fmt(&t, "\n\n%s", sure);
        letter_split_text(t.p, &b, &s, &q);
        bool good = !strcmp(q, sure) && !strcmp(b, body.p) && (sig.n ? s && !strcmp(s, sig.p) : !s) && !strstr(b, "HERS") && !(s && strstr(s, "HERS"));
        checks++;
        if (!good) { if (failed++ < 5) printf("── written\n%s\n── own [%s]\n── signature [%s]\n── quotation [%s]\n", t.p, b, s ? s : "none", q); }
        free(b), free(s), free(q), free(was), free(sure); buf_free(&body); buf_free(&sig); buf_free(&t);
    }
    if (getenv("VERBOSE")) printf("%d of 60000 quotations went as they were\n", plain_);
    // A forward made here, and one begun elsewhere, to plain text, saved, opened again
    static const char *const HTML[] = {
        "<div>Mine</div><div class=\"fosta-quote\"><p>Forwarded message</p><p><b>From:</b> Eve<br><b>Subject:</b> News</p><blockquote><p>HERS</p><p>-- <br>HERS too</p></blockquote></div>",
        "<div>Mine</div><div class=\"gmail_quote\"><div class=\"gmail_attr\">---------- Forwarded message ---------<br>From: Eve<br></div><br><div>HERS</div><div>-- <br>HERS too</div></div>",
        "<div>Mine</div><div class=\"moz-cite-prefix\">On 1 Jan Eve wrote:<br></div><blockquote type=\"cite\"><p>HERS</p></blockquote>"};
    for (int i = 0; i < COUNT(HTML); i++) {
        Draft d = {.account = account_at(0)->id, .html = xstrdup(HTML[i]), .subject = xstrdup("x"), .draft_email = 1};
        win = app.win;
        Composer *c = compose_open(&d);
        settle(.1); SOON(!editor_late(c->ed)); letter_plain(c, true); letter_collect(c);
        char *kept = xstrdup(c->d.text);
        put_away();
        d = (Draft){.account = account_at(0)->id, .text = kept, .plain = true, .subject = xstrdup("x"), .draft_email = 1};
        c = compose_open(&d);
        settle(.1);
        SAME(letter_of(c), "Mine"); CHECK(editor_empty(c->sig) && strstr(c->quote_raw, "HERS") && strstr(c->quote_raw, i == 2 ? "Eve wrote:" : "From: Eve"));
        letter_collect(c); CHECK(strstr(c->d.text, "HERS"));
        put_away();
    }
}
static void test_words(void) {
    CHECK(mentions_attachment("Please find attached the report")); CHECK(mentions_attachment("see the enclosed letter"));
    CHECK(mentions_attachment("ფაილი მიმაგრებულია")); CHECK(mentions_attachment("იხილეთ დანართი")); CHECK(mentions_attachment("თანდართული ფაილი"));
    CHECK(mentions_attachment("ფაილი თან ერთვის")); CHECK(mentions_attachment("წერილს თან ახლავს გეგმა")); CHECK(mentions_attachment("გიგზავნით ფაილს")); CHECK(mentions_attachment("ფოტოებს გიგზავნი"));
    CHECK(!mentions_attachment("გიგზავნით მოკითხვას")); CHECK(!mentions_attachment("ფაილი ხვალ მექნება"));
    CHECK(mentions_attachment("Файл прикреплён к письму")); CHECK(mentions_attachment("Документы во вложении")); CHECK(mentions_attachment("Прилагаю счёт"));
    CHECK(mentions_attachment("Im Anhang findest du den Plan")); CHECK(mentions_attachment("Den Vertrag habe ich angehängt")); CHECK(mentions_attachment("Anbei die Rechnung"));
    CHECK(!mentions_attachment("See you tomorrow at five")); CHECK(!mentions_attachment("Скачай приложение")); CHECK(!mentions_attachment("> attached is the file\nthanks"));
    CHECK(!mentions_attachment("the military attaché came")); CHECK(!mentions_attachment("ხვალ შევხვდებით")); CHECK(!mentions_attachment(""));
    int m = -1;
    CHECK(parse_clock("8", &m) && m == 480); CHECK(parse_clock("8:30", &m) && m == 510); CHECK(parse_clock("17.45", &m) && m == 1065); CHECK(parse_clock("0830", &m) && m == 510);
    CHECK(parse_clock("5pm", &m) && m == 1020); CHECK(parse_clock("12 am", &m) && m == 0); CHECK(parse_clock(" 23:59 ", &m) && m == 1439);
    CHECK(!parse_clock("24:00", &m)); CHECK(!parse_clock("8:3", &m)); CHECK(!parse_clock("", &m)); CHECK(!parse_clock("noon", &m)); CHECK(!parse_clock("13pm", &m));
    char s[200];
    CHECK(addr_better("ana@gmial.com", s, sizeof s)); SAME(s, "ana@gmail.com");
    CHECK(addr_better("ana@gmail.con", s, sizeof s)); SAME(s, "ana@gmail.com");
    CHECK(addr_better("ana@hotmial.com", s, sizeof s)); SAME(s, "ana@hotmail.com");
    CHECK(!addr_better("ana@gmail.com", s, sizeof s)); CHECK(!addr_better("ana@post.example", s, sizeof s)); CHECK(!addr_better("ana@mail.example", s, sizeof s)); CHECK(!addr_better("nobody", s, sizeof s));
    char **p;
    static const char list[] = "file:///home/ana/a%20b.pdf\r\n# note\r\nhttp://x/y\r\nfile://host/tmp/c%2";
    int n = uri_list_paths(list, sizeof list - 1, &p);
    CHECK(n == 2); if (n == 2) { SAME(p[0], "/home/ana/a b.pdf"); SAME(p[1], "/tmp/c%2"); }
    for (int i = 0; i < n; i++) free(p[i]);
    free(p);
    Identity me = {.name = "Levan Kapanadze"};
    Addr to = {"Zaza <b>", "zaza@example.org"};
    char *f = fill_variables("Dear {first name}, {name} {nothing} {email} {My Name}", &to, &me);
    SAME(f, "Dear Zaza, Zaza &lt;b&gt; {nothing} zaza@example.org Levan Kapanadze"); free(f);
    f = fill_variables("Dear {first name}", NULL, &me); SAME(f, "Dear {first name}"); free(f);
    // Times: always ahead, in order
    for (int h = 0; h < 24 * 8; h++) {
        i64 now = 1798000000 + h * 3600;
        When w[8];
        int k = times_later(now, w, 8);
        CHECK(k >= 2);
        for (int i = 0; i < k; i++) if (w[i].t <= now || (i && w[i].t <= w[i - 1].t)) { failed++; printf("times at %d: %s\n", h, w[i].name); }
        k = times_remind(now, w, 8);
        for (int i = 0; i < k; i++) if (w[i].t <= now) failed++;
    }
}
static void test_emoji(void) {
    CHECK(emoji_count() > 1800);
    int f[40], n = emoji_search("smile", f, 40);
    CHECK(n > 5);
    char s[64];
    CHECK(emoji_exact("tada") >= 0); emoji_with_tone(emoji_at(emoji_exact("tada")), 3, s); SAME(s, "🎉");
    CHECK(emoji_exact("+1") >= 0); emoji_with_tone(emoji_at(emoji_exact("+1")), 3, s); SAME(s, "👍🏽");
    CHECK(emoji_exact("red_heart") >= 0); CHECK(emoji_exact("technologist") >= 0);
    emoji_with_tone(emoji_at(emoji_exact("technologist")), 1, s); SAME(s, "🧑🏻‍💻");
    emoji_with_tone(emoji_at(emoji_exact("people holding hands")), 5, s); SAME(s, "🧑🏿‍🤝‍🧑🏿");
    CHECK(emoji_exact("index_pointing_up") >= 0); emoji_with_tone(emoji_at(emoji_exact("index_pointing_up")), 2, s); SAME(s, "☝🏼");
    static const char *const short_names[][2] = {{"rocket", "🚀"}, {"heart", "❤️"}, {"fire", "🔥"}, {"dog", "🐕"}, {"tada", "🎉"}, {"joy", "😂"}, {"thumbsup", "👍"}, {"cat", "🐈"}, {"sun", "☀️"}, {"smile", "😄"}, {"thinking", "🤔"}, {"eyes", "👀"}, {"clap", "👏"}, {"wave", "👋"}, {"coffee", "☕"}};
    for (int i = 0; i < COUNT(short_names); i++) {
        int e = emoji_exact(short_names[i][0]), top = emoji_search(short_names[i][0], f, 1) ? f[0] : -1;
        s[0] = 0;
        if (e >= 0) emoji_with_tone(emoji_at(e), 0, s);
        checks++;
        if (e < 0 || !str_eq(s, short_names[i][1])) { failed++; printf(":%s: is %s, not %s (the list begins with number %d, this is %d)\n", short_names[i][0], s, short_names[i][1], top, e); }
    }
    // In Georgian as well: every one has its name (CLDR), and the lines stand beside the right ones
    static const char *const in_georgian[][2] = {{"გული", "❤️"}, {"ცეცხლი", "🔥"}, {"ძაღლი", "🐕"}, {"კატა", "🐈"}, {"რაკეტა", "🚀"}, {"მზე", "☀️"}, {"საქართველო", "🇬🇪"}, {"ყავა", "☕"}, {"სიცილი", "😂"}};
    for (int i = 0; i < COUNT(in_georgian); i++) {
        n = emoji_search(in_georgian[i][0], f, 12);
        bool there = false;
        for (int k = 0; k < n; k++) { emoji_with_tone(emoji_at(f[k]), 0, s); there |= str_eq(s, in_georgian[i][1]); if (getenv("VERBOSE")) printf("%s ", s); }
        if (getenv("VERBOSE")) printf("%s\n", in_georgian[i][0]);
        checks++;
        if (!there) { failed++; printf("%s does not find %s among its first %d\n", in_georgian[i][0], in_georgian[i][1], n); }
    }
    CHECK(emoji_search("გული", f, 1) == 1); emoji_with_tone(emoji_at(f[0]), 0, s); SAME(s, "❤️");
    char spoken[sizeof cfg.language]; memcpy(spoken, cfg.language, sizeof spoken);
    int said_n;
    snprintf(cfg.language, sizeof cfg.language, "en"); const char *said = emoji_name(emoji_exact("rocket"), &said_n); CHECK(said_n == 6 && !memcmp(said, "rocket", 6));
    snprintf(cfg.language, sizeof cfg.language, "ka"); said = emoji_name(emoji_exact("rocket"), &said_n); CHECK(said_n == (int)strlen("რაკეტა") && !memcmp(said, "რაკეტა", (size_t)said_n));
    memcpy(cfg.language, spoken, sizeof spoken);
    SAME(emoji_short(emoji_exact("red heart")), "heart"); SAME(emoji_short(emoji_exact("rocket")), "rocket");
    int unnamed = 0;
    for (int i = 0; i < emoji_count(); i++) { const char *w = emoji_short(i); if (!*w) unnamed++; else if (emoji_exact(w) != i) { SAME(w, "the name of this one"); break; } }
    if (getenv("VERBOSE")) printf("%d of %d emoji cannot be typed\n", unnamed, emoji_count());
    CHECK(unnamed < emoji_count() / 5);
    CHECK(emoji_exact("no such") < 0); CHECK(emoji_search("zzzzqq", f, 40) == 0);
    n = emoji_search("geor", f, 40); CHECK(n > 0); if (n) { bool ge = false; for (int i = 0; i < n; i++) ge |= !memcmp(emoji_at(f[i])->s, "🇬🇪", 8); CHECK(ge); }
}
static void test_json(void) {
    Draft d = {.account = 3, .identity = xstrdup("i1"), .subject = xstrdup("A \"b\"\n"), .html = xstrdup("<p>გამარჯობა</p>"), .plain = false, .priority = 1, .ask_receipt = true, .remind_at = 99};
    addr_add(&d.to, "Ana", "a@x.ge"); addr_add(&d.bcc, NULL, "b@x.ge");
    OutFile f = {.name = xstrdup("p.png"), .type = xstrdup("image/png"), .cid = xstrdup("c1")};
    buf_add(&f.data, "\0\1\2binary", 9); f.size = 9;
    vec_push(&d.files, f);
    Buf b = {0};
    draft_to_json(&d, &b);
    Draft e;
    CHECK(draft_from_json(b.p, b.n, &e));
    SAME(e.subject, "A \"b\""); // a subject is one line, also one that was stored before (389)
    SAME(e.html, "<p>გამარჯობა</p>"); SAME(e.identity, "i1"); CHECK(e.priority == 1 && e.ask_receipt && e.remind_at == 99 && !e.plain);
    CHECK(e.to.n == 1 && str_eq(e.to.v[0].name, "Ana") && e.bcc.n == 1 && str_eq(e.bcc.v[0].email, "b@x.ge"));
    CHECK(e.files.n == 1 && e.files.v[0].data.n == 9 && !memcmp(e.files.v[0].data.p, "\0\1\2binary", 9) && str_eq(e.files.v[0].cid, "c1"));
    Draft x;
    CHECK(!draft_from_json("[1,2", 4, &x)); CHECK(!draft_from_json("[]", 2, &x));
    draft_free(&d), draft_free(&e);
    buf_free(&b);
}

// ── Flows ───────────────────────────────────────────────────────
static char dir[] = "/tmp/fosta-compose-XXXXXX";
static char file_a[80], file_png[80];
static const char *first_name, *first_email; // somebody the made-up mailbox knows

static void test_long_paste(void) { // 478: a very long text is looked through once, not again at every blank
    Buf far = {0};
    for (int i = 0; i < 300000; i++) buf_str(&far, "word12 ");
    Composer *c = fresh();
    double from = work_s();
    CHECK(field_paste(c, FL_TO, far.p) && work_s() - from < 1 && c->d.to.n == 1);
    buf_free(&far);
    put_away();
}
static void test_recipients(void) {
    Composer *c = fresh();
    CHECK(alive() == 1);
    char start[5] = "";
    memcpy(start, first_email, 4);
    type(start);
    CHECK(showing(first_name)); // the list of people
    key(KEY_ENTER, 0, NULL);
    CHECK(c->d.to.n == 1 && !c->f[FL_TO].in.n);
    type("zaza@example.org,");
    CHECK(c->d.to.n == 2);
    type("not-an-address");
    key(KEY_TAB, 0, NULL); settle(.06);
    CHECK(c->d.to.n == 3); if (c->d.to.n == 3) SAME(c->d.to.v[2].email, "not-an-address");
    send_check(c);
    bool stops = false;
    for (int i = 0; i < c->problems.n; i++) stops |= c->problems.v[i].stops;
    CHECK(stops);
    click("not-an-address"); settle(.05);
    key(KEY_BACKSPACE, 0, NULL); settle(.03);
    CHECK(c->d.to.n == 2);
    // Backspace selects the last, then removes it
    key(KEY_BACKSPACE, 0, NULL); CHECK(c->d.to.n == 2 && c->f[FL_TO].sel_b == 1);
    key(KEY_BACKSPACE, 0, NULL); CHECK(c->d.to.n == 1);
    // Many at once, as copied from a table or another program
    CHECK(field_paste(c, FL_TO, "\"Lomidze, Tamar\" <tamar@lomidze.example>; Zaza <zaza@example.org>\nb@y.ge c@y.ge, Nino Ann Lee <nal@y.ge>"));
    CHECK(c->d.to.n == 6);
    if (c->d.to.n == 6) { SAME(c->d.to.v[1].name, "Lomidze, Tamar"); SAME(c->d.to.v[3].email, "b@y.ge"); SAME(c->d.to.v[5].name, "Nino Ann Lee"); }
    settle(.05);
    // From To into Cc
    key('c', MOD_CTRL | MOD_SHIFT, NULL);
    CHECK(c->f[FL_CC].shown);
    drag("Zaza", "Cc");
    CHECK(c->d.cc.n == 1 && c->d.to.n == 5);
    // Double click edits
    click_as("Zaza", BTN_LEFT, 2);
    CHECK(c->d.cc.n == 0); SAME(c->f[FL_CC].in.p, "Zaza <zaza@example.org>");
    type(","); CHECK(c->d.cc.n == 1);
    key('b', MOD_CTRL | MOD_SHIFT, NULL); type("secret@y.ge "); CHECK(c->d.bcc.n == 1);
    put_away();
    CHECK(alive() == 0);
}
// Whatever was typed as a whole address is who the letter goes to, however the field is left
static void test_typed_address(void) {
    static const char *const known[][2] = {{"Levan Chelidze", "levan.chelidze@post.example"}, {"Levan Abashidze", "levana@post.example"}, {"Levan", "levan@post.example.org"},
                                           {"Boss <boss@post.example>", "boss2@post.example"}};
    for (int i = 0; i < COUNT(known); i++) {
        Field f = {"home", (char *)known[i][1]};
        Contact k = {.account = account_at(0)->id, .name = (char *)known[i][0]};
        vec_push(&k.emails, f);
        contact_save(&k);
        vec_free(&k.emails);
    }
    // The rule by itself
    const Addr v[] = {{"Levan Chelidze", "levan.chelidze@post.example"}, {"Levan", "levan@post.example.org"}, {"The team", NULL}};
    static const struct { const char *typed; int want; } rule[] = {
        {"levan@post.example", -1}, {"LEVAN@Post.Example", -1}, {" levan@post.example ", -1}, {"Levan <levan@post.example>", -1}, {"Levan <levan@post.example", -1},
        {"mailto:levan@post.example", -1}, {"Levan levan@post.example", -1}, {"levan+a@post.example", -1}, {"l@post.example", -1}, {"levan@post.test", -1},
        {"levan@", 1}, {"levan@post", 1}, {"levan.chel", 0}, {"levan.chelidze@", 0}, {"levan.chelidze@po", 0}, {"levn@post", -1}, {"levan@pots", -1}, {"@post", -1}, {"lev", 0}, {"", 0},
    };
    for (int i = 0; i < COUNT(rule); i++) {
        checks++;
        int got = suggested(rule[i].typed, v, COUNT(v));
        if (got != rule[i].want) { failed++; printf("suggested(\"%s\") is %d, not %d\n", rule[i].typed, got, rule[i].want); }
    }
    CHECK(suggested("lev", v, 0) == -1);
    // And with the hands
    enum { BY_ENTER, BY_TAB, BY_COMMA, BY_SEMICOLON, BY_SPACE, BY_CLICK, BY_SHIFT_TAB, BY_SENDING, WAYS };
    static const char *const way_names[] = {"Enter", "Tab", "comma", "semicolon", "space", "a click elsewhere", "Shift Tab", "sending"};
    static const struct { const char *typed, *want; } cases[] = {
        {"levan@post.example", "levan@post.example"}, {"Levan@Post.Example", "Levan@Post.Example"}, {"boss@post.example", "boss@post.example"},
        {"nino@post.example", "nino@post.example"}, {"levan+shop@post.example", "levan+shop@post.example"}, {"levan.chelidze@post.example", "levan.chelidze@post.example"},
        {"levan@post.example.org", "levan@post.example.org"}, {"a@b.ge", "a@b.ge"},
    };
    for (int w = 0; w < WAYS; w++) for (int i = 0; i < COUNT(cases); i++) for (int fast = 0; fast < 2; fast++) {
        if (w == BY_ENTER ? false : !fast || (w > BY_TAB && i > 3)) continue;
        Draft d = {.account = account_at(0)->id};
        Composer *c = compose_open(&d);
        settle(.06);
        if (fast) { // everything within one frame, as from a scanner or a slow machine
            for (const char *q = cases[i].typed; *q; q++) {
                char one[2] = {*q, 0};
                headless_event(win, &(Event){.type = EV_KEY, .key = (int)cp_lower((u8)*q), .down = true});
                headless_event(win, &(Event){.type = EV_TEXT, .text = one});
            }
        } else type(cases[i].typed);
        if (fast && w >= BY_CLICK) for (int k = 0; k < 100 && c->f[FL_TO].in.n < strlen(cases[i].typed); k++) settle(.02); // these do not wait in the queue
        switch (w) {
        case BY_ENTER: key(KEY_ENTER, 0, NULL); break;
        case BY_TAB: key(KEY_TAB, 0, NULL); break;
        case BY_COMMA: type(","); break;
        case BY_SEMICOLON: type(";"); break;
        case BY_SPACE: type(" "); break;
        case BY_CLICK: motion(c->sheet.x + c->sheet.w - 60, c->sheet.y + 480); button(c->sheet.x + c->sheet.w - 60, c->sheet.y + 480, BTN_LEFT, true, 1), button(c->sheet.x + c->sheet.w - 60, c->sheet.y + 480, BTN_LEFT, false, 1); break;
        case BY_SHIFT_TAB: key(KEY_TAB, MOD_SHIFT, NULL); break;
        case BY_SENDING: send_check(c); break;
        }
        for (int k = 0; k < 40 && !c->d.to.n; k++) settle(.02);
        checks++;
        if (c->d.to.n != 1 || !str_eq(c->d.to.v[0].email, cases[i].want)) {
            failed++;
            printf("\"%s\" and %s%s went to %s\n", cases[i].typed, way_names[w], fast ? ", fast" : "", c->d.to.n ? c->d.to.v[0].email : "nobody");
        }
        put_away();
    }
    // Pasted, too
    Composer *c = fresh();
    clip_set(&(ClipItem){"text/plain;charset=utf-8", "levan@post.example", 18}, 1);
    key('v', MOD_CTRL, NULL); settle(.05); key(KEY_ENTER, 0, NULL); settle(.05);
    CHECK(c->d.to.n == 1); if (c->d.to.n) SAME(c->d.to.v[0].email, "levan@post.example");
    put_away();
    // A suggestion counts when somebody goes to it, or when only a piece was typed
    c = fresh(); type("levan@post.example"); settle(.05); key(KEY_DOWN, 0, NULL); key(KEY_ENTER, 0, NULL); settle(.05);
    CHECK(c->d.to.n == 1 && !str_eq(c->d.to.v[0].email, "levan@post.example")); put_away();
    c = fresh(); type("levan@post.exampl"); settle(.05); key(KEY_DOWN, 0, NULL); type("e"); key(KEY_ENTER, 0, NULL); settle(.05); // typing on takes the choice back
    CHECK(c->d.to.n == 1); if (c->d.to.n) SAME(c->d.to.v[0].email, "levan@post.example");
    put_away();
    c = fresh(); type("levan.chel"); settle(.05); key(KEY_ENTER, 0, NULL); settle(.05);
    CHECK(c->d.to.n == 1); if (c->d.to.n) SAME(c->d.to.v[0].email, "levan.chelidze@post.example");
    put_away();
}
// A slow frame: words and what follows them reach the program together. Nothing of the words is lost
static void at_once(const char *words) {
    for (const char *q = words; *q; q++) {
        char one[2] = {*q, 0};
        headless_event(win, &(Event){.type = EV_KEY, .key = (int)cp_lower((u8)*q), .down = true});
        headless_event(win, &(Event){.type = EV_TEXT, .text = one});
    }
}
static void test_one_frame(void) {
    for (int way = 0; way < 4; way++) { // Ctrl+Enter, the button, Ctrl+K, a click on the subject
        Composer *c = fresh();
        type("zaza@example.org,");
        buf_str(&c->subject, "Together");
        c->focus_next = 3; compose_redraw(c); settle(.1);
        type("first words"); settle(.05);
        Rect r;
        CHECK(find(way == 3 ? "Subject" : "Send", &r));
        at_once(" and the last");
        if (way == 0) key(KEY_ENTER, MOD_CTRL, NULL);
        else if (way == 2) key('k', MOD_CTRL, NULL);
        else {
            float x = r.x + r.w / 2, y = r.y + r.h / 2;
            headless_event(win, &(Event){.type = EV_MOTION, .x = x, .y = y});
            for (int down = 1; down >= 0; down--) headless_event(win, &(Event){.type = EV_BUTTON, .x = x, .y = y, .button = BTN_LEFT, .down = down, .clicks = 1});
        }
        settle(.1);
        CHECK(way == 2 ? c->link_from == 24 : way == 3 || c->sent_at > 0);
        SAME(letter_of(c), "first words and the last");
        if (way < 2) { CHECK(c->d.html && strstr(c->d.html, "first words and the last")); settle(.6); CHECK(alive() == 0); }
        put_away();
    }
}
// Tab leads from the text to Send, never into the signature by itself; the arrow down does
static void test_order(void) {
    Composer *c = fresh();
    editor_set_html(c->sig, "<p>Mariam</p>", 13); c->sig_ver = editor_version(c->sig);
    c->focus_next = 3; compose_redraw(c); settle(.1);
    type("BODY"); key(KEY_TAB, 0, NULL); settle(.05);
    CHECK(ui_has_focus(app.ui, comp_id(c, "send")));
    type("x");
    SAME(letter_of(c), "BODY");
    Buf b = {0}; editor_text(c->sig, &b); CHECK(b.p && str_starts(b.p, "Mariam")); buf_free(&b);
    c->focus_next = 3; compose_redraw(c); settle(.1);
    key(KEY_END, 0, NULL); key(KEY_DOWN, 0, NULL); settle(.05);
    CHECK(ui_has_focus(app.ui, comp_id(c, "signature")));
    // Plain text and back: the caret stays where it was, in the text
    ui_focus(app.ui, comp_id(c, "letter")); compose_redraw(c); settle(.1);
    key(KEY_LEFT, 0, NULL);
    for (int back = 0; back < 2; back++) {
        letter_plain(c, !back); settle(.1);
        CHECK(ui_has_focus(app.ui, comp_id(c, "letter")));
        type(back ? "2" : "1");
        SAME(letter_of(c), back ? "BOD12Y" : "BOD1Y");
    }
    // In a list Tab belongs to the text
    ui_focus(app.ui, comp_id(c, "letter")); compose_redraw(c); settle(.1);
    editor_set_para(c->ed, P_BULLET); type("one"); key(KEY_ENTER, 0, NULL); type("two"); key(KEY_TAB, 0, NULL);
    CHECK(ui_has_focus(app.ui, comp_id(c, "letter")));
    put_away();
    // A group typed by its whole name wins over people who have the word somewhere
    c = fresh();
    Contact one = {.account = account_at(0)->id, .name = "Ketevan J", .company = "Kvali Zestudio"}, group = {.account = account_at(0)->id, .name = "Zestudio", .is_group = true};
    Field mail = {"work", "ketevan.j@x.ge"}, other = {"work", "tamar.z@x.ge"};
    vec_push(&one.emails, mail);
    int k1 = contact_save(&one);
    Contact two = {.account = account_at(0)->id, .name = "Tamar Z"};
    vec_push(&two.emails, other);
    int k2 = contact_save(&two);
    vec_push(&group.members, k2);
    int g = contact_save(&group);
    type("zestudio"); settle(.05); key(KEY_ENTER, 0, NULL); settle(.05);
    CHECK(c->d.to.n == 1); if (c->d.to.n) SAME(c->d.to.v[0].email, "tamar.z@x.ge");
    put_away();
    contact_delete(g), contact_delete(k1), contact_delete(k2);
    vec_free(&one.emails), vec_free(&two.emails), vec_free(&group.members);
    // An address and Enter in one frame
    c = fresh();
    at_once("beka@example.org"); key(KEY_ENTER, 0, NULL); settle(.1);
    CHECK(c->d.to.n == 1); if (c->d.to.n) SAME(c->d.to.v[0].email, "beka@example.org");
    put_away();
}
static void test_writing(void) {
    Composer *c = fresh();
    type("zaza@example.org\n");
    key(KEY_ENTER, 0, NULL); // on to the subject
    type("Dinner\n");
    SAME(c->subject.p, "Dinner");
    type("Hello ");
    key('b', MOD_CTRL, NULL); type("you"); key('b', MOD_CTRL, NULL);
    type(" :tada:"); settle(.06);
    SAME(letter_of(c), "Hello you 🎉");
    CHECK(letter_has_format(c));
    type("\n:smil"); settle(.05); CHECK(c->completing == CMP_EMOJI);
    key(KEY_ESC, 0, NULL); settle(.05); CHECK(c->completing == CMP_NONE); CHECK(alive() == 1); // Esc closes the list, not the letter
    for (int i = 0; i < 6; i++) key(KEY_BACKSPACE, 0, NULL);
    letter_collect(c);
    CHECK(strstr(c->d.html, "<b") || strstr(c->d.html, "font-weight"));
    // Plain text asks first; back again brings the bold
    letter_plain(c, true); settle(.05);
    CHECK(c->d.plain); SAME(letter_of(c), "Hello you 🎉");
    letter_plain(c, false); settle(.05);
    CHECK(letter_has_format(c)); SAME(letter_of(c), "Hello you 🎉");
    // A link over the selected word
    editor_select(c->ed, 0, 5);
    key('k', MOD_CTRL, NULL); settle(.1); CHECK(c->link_open);
    type("example.com\n"); settle(.1);
    letter_collect(c);
    CHECK(strstr(c->d.html, "https://example.com"));
    // Saved by itself after a moment
    settle(1.3);
    CHECK(!c->dirty && c->saved_once);
    put_away();
}
static void test_signature(void) {
    Account *a = account_at(0);
    Identity one = {.id = "t1", .name = "Levan K", .email = "one@x.ge", .signature_html = "<div>Best wishes, One</div>"}, two = one;
    two.id = "t2", two.email = "two@x.ge", two.signature_html = "<div>Cheers, Two</div>";
    vec_push(&a->identities, one); vec_push(&a->identities, two);
    Draft d = {.account = a->id, .identity = xstrdup("t1")};
    win = app.win;
    Composer *c = compose_open(&d);
    settle(.25);
    letter_collect(c);
    CHECK(strstr(c->d.text, "Best wishes, One"));
    free(c->d.identity); c->d.identity = xstrdup("t2");
    letter_signature(c); letter_signature(c);
    letter_collect(c);
    CHECK(strstr(c->d.text, "Cheers, Two") && !strstr(c->d.text, "One"));
    // Reopened as a draft: still one signature
    Draft again = {.account = a->id, .identity = xstrdup("t2"), .html = xstrdup(c->d.html)};
    put_away();
    c = compose_open(&again);
    letter_collect(c);
    const char *p = strstr(c->d.html, "Cheers, Two");
    CHECK(p && !strstr(p + 1, "Cheers, Two"));
    // Changed by hand it stays when the sender changes
    editor_insert_text(c->sig, "PS ", 3);
    free(c->d.identity); c->d.identity = xstrdup("t1");
    letter_signature(c); letter_collect(c);
    CHECK(strstr(c->d.text, "PS ") && strstr(c->d.text, "Cheers, Two"));
    put_away();
    a->identities.n -= 2;
}
static void test_spelling(void) {
    CHECK(spell_load("en_US"));
    Composer *c = fresh();
    c->focus_next = 3; compose_redraw(c); settle(.1);
    type("write the leter slowly");
    Rect caret;
    editor_select(c->ed, 12, 12); compose_redraw(c); settle(.25); // the caret is where it was last drawn
    editor_word_before(c->ed, NULL, 0, &caret);
    motion(caret.x, caret.y + caret.h / 2);
    button(caret.x, caret.y + caret.h / 2, BTN_RIGHT, true, 1); button(caret.x, caret.y + caret.h / 2, BTN_RIGHT, false, 1);
    settle(.1);
    CHECK(str_eq(c->spell_word, "leter"));
    click("letter"); settle(.1);
    SAME(letter_of(c), "write the letter slowly");
    key(KEY_END, 0, NULL); type(" zzyx");
    editor_select(c->ed, 26, 26); compose_redraw(c); settle(.25);
    editor_word_before(c->ed, NULL, 0, &caret);
    motion(caret.x, caret.y + caret.h / 2);
    button(caret.x, caret.y + caret.h / 2, BTN_RIGHT, true, 1); button(caret.x, caret.y + caret.h / 2, BTN_RIGHT, false, 1);
    settle(.1);
    click("Add “zzyx” to the dictionary"); settle(.1);
    CHECK(spell_ok("zzyx", 4));
    put_away();
}
static void test_quote(void) {
    const char *raw = "<div class=\"fosta-quote\"><div>Ana wrote:</div><blockquote type=\"cite\"><table bgcolor=\"#eee\"><tr><td>old <custom>words</custom></td></tr></table></blockquote></div>";
    Draft d = {.account = account_at(0)->id, .html = xstrdup(raw), .subject = xstrdup("Re: x")};
    addr_add(&d.to, "Ana", "ana@example.org");
    win = app.win;
    Composer *c = compose_open(&d);
    settle(.25);
    type("New words");
    letter_collect(c);
    CHECK(strstr(c->d.html, raw)); // untouched, to the letter
    CHECK(strstr(c->d.text, "Ana wrote:\n> old words"));
    click("Show the quoted text"); settle(.1);
    CHECK(c->quote_open && c->quote);
    letter_collect(c); CHECK(strstr(c->d.html, raw)); // looking does not change it
    editor_insert_text(c->quote, "X", 1);
    letter_collect(c); CHECK(!strstr(c->d.html, raw) && strstr(c->d.html, "fosta-quote"));
    click("Leave the quoted text out"); settle(.05);
    letter_collect(c); CHECK(!strstr(c->d.html, "old") && !strstr(c->d.html, "Ana wrote"));
    put_away();
}
static void test_redirect(void) {
    const char *raw = "<table bgcolor=\"#eee\"><tr><td>As <b>written</b></td></tr></table><blockquote>older</blockquote>";
    int some = 0;
    for (int i = 1; i < 500 && !some; i++) if (email_get(i)) some = i;
    Draft d = {.account = account_at(0)->id, .html = xstrdup(raw), .subject = xstrdup("News"), .forward_email = some, .redirect = true};
    addr_add(&d.reply_to, "Ana", "ana@example.org");
    win = app.win;
    Composer *c = compose_open(&d);
    settle(.3);
    CHECK(c->redirect);
    letter_collect(c);
    SAME(c->d.html, raw); // no word, no signature of ours
    // Plain text and back: the letter stays in sight, whole, and in one piece (295)
    letter_plain(c, true); compose_redraw(c); settle(.2);
    CHECK(c->quote && c->quote_open); letter_collect(c); CHECK(c->d.plain && !c->d.html && strstr(c->d.text, "As written") && strstr(c->d.text, "older"));
    letter_plain(c, false); compose_redraw(c); settle(.2);
    CHECK(c->quote && c->quote_open); letter_collect(c); SAME(c->d.html, raw);
    letter_plain(c, true); compose_redraw(c); settle(.1);
    editor_insert_text(c->quote, "Changed ", 8); compose_touch(c); settle(.1);
    letter_plain(c, false); compose_redraw(c); settle(.2);
    letter_collect(c); CHECK(c->quote && strstr(c->d.html, "Changed") && strstr(c->d.html, "older"));
    put_away();
    // Saved and opened again it is still theirs, to the byte; also when it looks like something of ours, or begins like a letter
    // that is passed on (391)
    static const char *const LIKE[] = {"<div>HERS</div><div class=\"fosta-signature\">HERS</div><div class=\"fosta-quote\"><blockquote>older</blockquote></div>", "<p>HERS</p>"},
        *const TEXT = "Forwarded message, says HERS\n\n-- \nHERS\n> older";
    for (int i = 0; i < 3; i++) {
        Draft r = {.account = account_at(0)->id, .plain = i == 2, .html = i < 2 ? xstrdup(LIKE[i]) : NULL, .text = i == 2 ? xstrdup(TEXT) : NULL, .subject = xstrdup("News"), .forward_email = some, .redirect = true};
        addr_add(&r.reply_to, "Ana", "ana@example.org");
        c = compose_open(&r);
        settle(.2);
        CHECK(c->redirect && editor_empty(c->ed) && editor_empty(c->sig));
        addr_add(&c->d.to, "", "zaza@example.org"); c->dirty = true; compose_save(c); settle(.1);
        int saved = c->d.draft_email;
        CHECK(saved);
        compose_leave(c, true); settle(.2);
        Draft again = {0};
        CHECK(draft_from_email(saved, &again) && again.redirect);
        c = compose_open(&again);
        settle(.2);
        CHECK(c->redirect && editor_empty(c->ed) && editor_empty(c->sig) && c->quote_open);
        letter_collect(c);
        if (i < 2) SAME(c->d.html, LIKE[i]); else SAME(c->d.text, TEXT);
        put_away();
    }
    Draft o = {0}; // one of our own that is passed on is none, whoever is to get the answers
    draft_forward(some, false, &o); addr_add(&o.reply_to, "Ana", "ana@example.org");
    c = compose_open(&o); settle(.2);
    CHECK(!c->redirect); c->dirty = true; compose_save(c);
    Draft mine = {0};
    CHECK(draft_from_email(c->d.draft_email, &mine) && !mine.redirect); draft_free(&mine);
    put_away();
    Draft f = {.account = account_at(0)->id, .subject = xstrdup("Fwd: News"), .forward_email = some, .as_attachment = true};
    c = compose_open(&f);
    settle(.3);
    CHECK(!c->redirect && showing(email_get(some)->subject));
    put_away();
}
static void test_files(void) {
    Composer *c = fresh();
    char uris[400];
    snprintf(uris, sizeof uris, "file://%s\r\nfile://%s\r\nfile:///no/such/file\r\n", file_a, file_png);
    Rect r = c->sheet;
    drop_at(r.x + r.w / 2, r.y + r.h - 80, uris, true); // the lower block: attach
    CHECK(c->d.files.n == 2 && !c->d.files.v[0].cid && !c->d.files.v[1].cid);
    for (int i = 0; i < 60 && files_waiting(c); i++) settle(.05); // the uploads
    click("Remove"); CHECK(c->d.files.n == 1);
    snprintf(uris, sizeof uris, "file://%s\r\n", file_png);
    drop_at(r.x + r.w / 2, r.y + 120, uris, true); // the upper one: into the text
    settle(.4);
    CHECK(c->d.files.n == 2 && c->d.files.v[1].cid);
    letter_collect(c);
    CHECK(c->d.files.n == 2 && c->d.files.v[1].cid && strstr(c->d.html, c->d.files.v[1].cid));
    // Pasted from another program
    Buf b = {0};
    CHECK(read_file(file_png, &b));
    clip_set(&(ClipItem){"image/png", b.p, b.n}, 1);
    ui_focus(app.ui, comp_id(c, "letter")); settle(.05);
    key('v', MOD_CTRL, NULL); settle(.4);
    CHECK(c->d.files.n == 3 && c->d.files.v[2].cid && c->d.files.v[2].data.n == b.n);
    buf_free(&b);
    put_away();
    // A large picture stands by itself, and what is written next goes under it
    c = fresh();
    c->focus_next = 3; compose_redraw(c); settle(.1);
    type("Above");
    file_add_path(c, file_png, true); settle(.4);
    type("Below");
    letter_collect(c);
    const char *img = strstr(c->d.html, "<img"), *above = strstr(c->d.html, "Above"), *below = strstr(c->d.html, "Below");
    CHECK(img && above && below && above < img && img < below);
    if (img && above && below) {
        const char *cut = strpbrk(above, "<"), *after = strchr(img, '>');
        CHECK(cut && cut < img && (str_starts(cut, "</div>") || str_starts(cut, "</p>") || str_starts(cut, "<br>"))); CHECK(after && after[1] == '<' && after + 1 < below);
    }
    put_away();
}
static bool problem_with(Composer *c, const char *words) {
    for (int i = 0; i < c->problems.n; i++) if (str_ifind(c->problems.v[i].title, words)) return true;
    return false;
}
void demo_blob_put(const char *id, const void *p, size_t n);
// What lies in somebody else's account comes here first, and what has failed is tried again (437)
static void test_files_again(void) {
    #define FROM(id) ((OutFile){.name = xstrdup("tide.txt"), .type = xstrdup("text/plain"), .blob = xstrdup(id), .size = 9, .progress = 1, .blob_in = 77})
    const int home = account_at(0)->id;
    demo_blob_put("fa-1", "low water", 9);
    Draft d = {.account = home, .html = xstrdup("<p>Hers</p>"), .subject = xstrdup("Shared")}; // a draft from a mailbox that is shared: no letter stands behind it
    vec_push(&d.files, FROM("fa-1"));
    win = app.win;
    Composer *c = compose_open(&d);
    SOON(c->d.files.n == 1 && c->d.files.v[0].data.n == 9 && c->d.files.v[0].blob && c->d.files.v[0].blob_in == home && !c->d.files.v[0].error);
    put_away();
    // It did not come: it is not sent without it, keeps where it lies, also over a restart, and comes when there is a connection
    d = (Draft){.account = home, .html = xstrdup("<p>Hers</p>"), .subject = xstrdup("Shared")};
    addr_add(&d.to, "", "ana@example.org");
    vec_push(&d.files, FROM("fa-2"));
    c = compose_open(&d);
    SOON(c->d.files.v[0].error); CHECK(str_eq(c->d.files.v[0].blob, "fa-2") && file_failed(c, 0));
    send_try(c, 0); CHECK(c->wait_files); SOON(c->checking && problem_with(c, "tide.txt")); CHECK(c->sent_at <= 0);
    c->checking = false;
    Buf j = {0}; draft_to_json(&c->d, &j);
    put_away();
    demo_blob_put("fa-2", "low water", 9);
    Draft again; CHECK(draft_from_json(j.p, j.n, &again)); buf_free(&j);
    c = compose_open(&again);
    SOON(c->d.files.v[0].data.n == 9 && c->d.files.v[0].blob_in == home);
    put_away();
    c = fresh();
    vec_push(&c->d.files, FROM("fa-3"));
    files_from_elsewhere(c); SOON(c->d.files.v[0].error);
    demo_blob_put("fa-3", "low water", 9); c->online = false; compose_redraw(c); // the line is there again
    SOON(!c->d.files.v[0].error && c->d.files.v[0].data.n == 9 && c->d.files.v[0].blob_in == home);
    // The copy that was made when it was sent did not get onto a full disk: it was never on the server, and that is not said
    c->d.files.v[0].error = NULL, buf_free(&c->d.files.v[0].data), free(c->d.files.v[0].blob), c->d.files.v[0].blob = xstrdup("#kept/back/0123456789abcdef/2/0"), c->d.files.v[0].blob_in = 77;
    files_from_elsewhere(c); SOON(c->d.files.v[0].error); SAME(c->d.files.v[0].error, "This file is no longer there.");
    free(c->d.files.v[0].error), c->d.files.v[0].error = NULL;
    put_away();
    // But the one from the time before did, and is still there: it was brought from that, and sent again (580)
    demo_blob_put("#kept/back/0123456789abcdef/1/0", "low water", 9);
    c = fresh();
    vec_push(&c->d.files, FROM("#kept/back/0123456789abcdef/1/0"));
    files_from_elsewhere(c); SOON(c->d.files.v[0].data.n == 9 && !c->d.files.v[0].blob);
    buf_free(&c->d.files.v[0].data);
    c->d.files.v[0].blob = xstrdup("#kept/back/0123456789abcdef/2/0"), c->d.files.v[0].blob_in = home;
    draft_to_json(&c->d, &j); CHECK(draft_from_json(j.p, j.n, &again)); buf_free(&j); // as it comes out of the outbox at the next start
    put_away();
    c = compose_open(&again);
    SOON(c->d.files.v[0].data.n == 9 && !c->d.files.v[0].error);
    // An upload that failed goes as well
    free(c->d.files.v[0].blob); c->d.files.v[0].blob = NULL; c->d.files.v[0].error = xstrdup("The connection broke."); c->online = false; compose_redraw(c);
    SOON(!c->d.files.v[0].error && c->d.files.v[0].blob);
    // A picture has no card: taken out of the text it holds nothing up
    c->d.files.v[0].cid = xstrdup("pic@x"); c->d.files.v[0].error = xstrdup("The connection broke."); letter_collect(c); CHECK(!file_failed(c, 0));
    free(c->d.html), c->d.html = xstrdup("<img src=\"cid:pic@x\">"); CHECK(file_failed(c, 0));
    put_away();
}
// Who writes is not known before the account has been connected once: Send of an encrypted letter says that, and not something about a key of nobody (562)
static void test_not_ready(void) {
    Account *a = account_get(account_at(0)->id);
    const int n = a->identities.n;
    Composer *c = fresh();
    addr_add(&c->d.to, "", "ana@example.org");
    encrypt_set(c, true);
    a->identities.n = 0;
    CHECK(!seal_letter(c) && c->seal_ask && !c->sealing && !c->d.sealed && strstr(c->seal_error, "not ready yet"));
    a->identities.n = n;
    c->seal_ask = false;
    CHECK(!seal_letter(c) && !strstr(c->seal_error, "not ready yet"));
    for (double end = now_s() + STEADY; c->sealing && now_s() < end;) loop_step(.001);
    CHECK(!c->sealing);
    put_away();
}
// A file that went up before Encrypt was on: the open draft goes, and the file with it. So nothing of the letter counts on that, also when it comes back at a
// start; and a file that is nowhere any more is said at once, not at Send (524)
static void test_files_inside(void) {
    const int home = account_at(0)->id;
    char here[] = "/tmp/fosta-inside-XXXXXX";
    int fd = mkstemp(here);
    CHECK(fd >= 0 && write(fd, "low water", 9) == 9);
    close(fd);
    demo_blob_put("fi-1", "low water", 9);
    for (int gone = 0; gone < 2; gone++) {
        Draft d = {.account = home, .encrypt = true, .html = xstrdup("<p>Sealed</p>"), .subject = xstrdup("Inside"), .mark = xstrdup("0123456789abcdef01234567")};
        vec_push(&d.files, FROM("fi-1"));
        d.files.v[0].blob_in = home, d.files.v[0].path = xstrdup(gone ? "/tmp/fosta-none/tide.txt" : here);
        win = app.win;
        Composer *c = compose_open(&d);
        const OutFile *f = &c->d.files.v[0];
        if (gone) SOON(f->data.n == 9); else CHECK(str_eq(f->path, here));
        CHECK(!f->blob && !f->error && (!gone || !f->path));
        put_away();
    }
    unlink(here);
    Composer *c = fresh();
    vec_push(&c->d.files, ((OutFile){.name = xstrdup("tide.txt"), .path = xstrdup(here), .size = 9, .progress = 1}));
    encrypt_set(c, true);
    CHECK(c->d.files.v[0].error && file_failed(c, 0));
    put_away();
}
// Sent, and a file is still on its way: written down at once, not only with the next rest (448)
static void test_waits_kept(void) {
    app.demo = false;
    Composer *c = fresh();
    field_paste(c, FL_TO, "zaza@example.org");
    buf_str(&c->subject, "Tide");
    editor_insert_text(c->ed, "Heterodontosaurus", 17);
    vec_push(&c->d.files, ((OutFile){.name = xstrdup("late.txt"), .type = xstrdup("text/plain"), .size = 9, .progress = -1}));
    CHECK(keep_state(c->num) == KEEP_NEVER);
    send_try(c, 0);
    CHECK(c->wait_files && c->sent_at <= 0 && keep_state(c->num) != KEEP_NEVER);
    for (double end = now_s() + STEADY; keep_state(c->num) != KEEP_DONE && now_s() < end;) loop_step(.01);
    CHECK(keep_state(c->num) == KEEP_DONE && c->wait_files);
    c->wait_files = false;
    put_away(); keep_flush(2);
    app.demo = true;
}
static void test_sending(void) {
    double undo = cfg.undo_send;
    cfg.undo_send = 3;
    Composer *c = fresh();
    key(KEY_ENTER, MOD_CTRL, NULL); settle(.1);
    CHECK(c->checking && problem_with(c, "Who is it for"));
    key(KEY_ESC, 0, NULL); settle(.05); CHECK(!c->checking && alive() == 1);
    field_paste(c, FL_TO, "ana@gmial.com");
    editor_insert_text(c->ed, "The report is attached.", 23);
    key(KEY_ENTER, MOD_CTRL, NULL); settle(.1);
    CHECK(c->checking && problem_with(c, "no subject") && problem_with(c, "attachment") && problem_with(c, "ana@gmail.com"));
    click("Keep writing"); settle(.05); CHECK(!c->checking);
    free(c->d.to.v[0].email); c->d.to.v[0].email = xstrdup("ana@example.org");
    buf_str(&c->subject, "Report"); file_add_path(c, file_a, false); settle(.8);
    key(KEY_ENTER, MOD_CTRL, NULL);
    CHECK(!c->checking);
    settle(1.6);
    CHECK(alive() == 0 && outbox_count() >= 1);
    click("Undo"); settle(.3);
    c = only();
    CHECK(c != NULL);
    if (c) { SAME(c->subject.p, "Report"); SAME(letter_of(c), "The report is attached."); CHECK(c->d.files.n == 1 && c->d.to.n == 1); }
    // Later
    if (c) {
        key(KEY_ENTER, MOD_CTRL | MOD_SHIFT, NULL); settle(.15);
        click("Tomorrow morning"); settle(1.2);
        CHECK(alive() == 0);
        bool waiting = false;
        for (int i = 0; i < outbox_count(); i++) waiting |= outbox_at(i).state == 3 && outbox_at(i).when > time(NULL);
        CHECK(waiting);
    }
    cfg.undo_send = undo;
    for (int i = 0; i < 60 && showing("Undo"); i++) settle(.1); // until the toasts are gone
    put_away();
}
static void test_places(void) {
    Composer *a = fresh(), *b = fresh(), *c = fresh();
    settle(.2);
    CHECK(alive() == 3 && !c->squeezed);       // the newest has room
    CHECK(a->squeezed);                        // the oldest waits as a tab
    click("Put aside"); settle(.2);
    CHECK(a->place == PLACE_TAB || b->place == PLACE_TAB || c->place == PLACE_TAB);
    put_away();
    c = fresh();
    type("x@y.ge\n"); type("\nMoves\nText");
    click("Enlarge"); settle(.3); CHECK(c->place == PLACE_LARGE); SAME(letter_of(c), "Text");
    click("Open in a new window"); settle(.4);
    CHECK(c->win && c->ui != app.ui);
    win = c->win;
    settle(.1); type(" more"); SAME(letter_of(c), "Text more");
    win_size(win, &(float){0}, &(float){0}, &(float){0});
    click("More"); settle(.1); click("Back into the main window"); settle(.3);
    win = app.win;
    CHECK(!c->win && c->ui == app.ui && c->place == PLACE_DOCK);
    type("!"); SAME(letter_of(c), "Text more!");
    key(KEY_ESC, 0, NULL); settle(.1);
    CHECK(alive() == 0); // closed, and kept as a draft
    // An untouched letter leaves nothing
    fresh(); key(KEY_ESC, 0, NULL); settle(.1); CHECK(alive() == 0);
    // Thrown away, and back
    c = fresh(); type("x@y.ge\n\nBin me\nWords");
    click("Throw away"); settle(.1); CHECK(alive() == 0);
    click("Undo"); SOON(alive() == 1); c = only(); if (c) { SAME(c->subject.p, "Bin me"); SAME(letter_of(c), "Words"); }
    put_away();
}
// 530: a letter that has something to ask waits until it is its turn. PASS: what a key says that wants its passphrase
#define PASS "That is not the right passphrase."
static void speaks(Composer *c, const char *why) { snprintf(c->seal_error, sizeof c->seal_error, "%s", why); c->seal_ask = c->seal_new = true; compose_speaks(c); }
static void test_turns(void) {
    Composer *a = fresh(); type("x@y.ge\n"); type("\nAsks\nAwords");
    Composer *b = fresh(); type("x@y.ge\n"); type("\nTyped\none ");
    a->pressed = window_presses(); type("two ");
    speaks(a, PASS); type("three "); settle(.3); type("four"); // while somebody types in another one: a word in its tab and in a message, and nothing else
    CHECK(a->hushed && a->place == PLACE_TAB && b->place == PLACE_DOCK && compose_front(b) && !showing("Open your key")); CHECK(showing("“Asks” was not sent yet."));
    SAME(letter_of(b), "one two three four"); SAME(letter_of(a), "Awords"); CHECK(!a->seal_pass.n);
    settle(2.3); CHECK(a->hushed && !showing("Open your key")); type("!"); SAME(letter_of(b), "one two three four!"); // B lies open, however long nothing is typed
    click("Open"); settle(.2); CHECK(!a->hushed && showing("Open your key") && !b->seal_ask); type("secret"); SAME(a->seal_pass.p, "secret"); // asked for: it takes every key
    click("Keep writing"); settle(.1); CHECK(!a->seal_ask); type("+"); CHECK(strstr(letter_of(a), "+") && !strstr(letter_of(b), "+"));
    // With B gone it comes by itself when all is still, and a word that is on its way just then goes nowhere, not into the passphrase
    button(b->body.x + b->body.w / 2, b->body.y + b->body.h - 20, BTN_LEFT, true, 1), button(b->body.x + b->body.w / 2, b->body.y + b->body.h - 20, BTN_LEFT, false, 1); settle(.1); type("?"); CHECK(strstr(letter_of(b), "?")); a->pressed = 0; speaks(a, PASS); settle(.2); CHECK(a->hushed); compose_leave(b, false); SOON(!a->hushed);
    headless_event(win, &(Event){.type = EV_KEY, .key = 'q', .down = true}); headless_event(win, &(Event){.type = EV_TEXT, .text = "q"}); settle(.1); CHECK(a->seal_ask && showing("Open your key") && !a->seal_pass.n);
    settle(1.2); type("now"); SAME(a->seal_pass.p, "now"); click("Keep writing"); settle(.1);
    // Nothing was pressed since it was sent: at once, as ever
    a->pressed = window_presses(); speaks(a, "Broken."); CHECK(!a->hushed); settle(.1); CHECK(showing("The letter was not sent")); click("Keep writing"); settle(.1); put_away();
    // A in a window of its own, B in the main one: A's question stands in A's window, and B goes on
    a = fresh(); type("x@y.ge\n"); type("\nWindow\nAwords"); click("Enlarge"); settle(.3); click("Open in a new window"); settle(.4); CHECK(a->win);
    b = fresh(); type("x@y.ge\n"); type("\nMain\none "); a->pressed = 0; speaks(a, PASS); type("two "); settle(.3); type("three"); SAME(letter_of(b), "one two three"); CHECK(showing("“Window” was not sent yet.") && !showing("Open your key"));
    win = a->win; CHECK(showing("Open your key") && !a->seal_pass.n); click("Keep writing"); settle(.1);
    // And the other way round: B's words in the window, A in the main one
    type(" more"); b->pressed = 0; speaks(b, PASS); type(" and more"); settle(.3); CHECK(strstr(letter_of(a), "more and more") && b->hushed && showing("“Main” was not sent yet.")); CHECK(!b->seal_pass.n && str_eq(letter_of(b), "one two three"));
    win = app.win; put_away(); settle(.2);
}
static void test_templates(void) {
    int id = template_save(0, "Many thanks", "Thanks", "<div>Dear {first name},</div><div>thank you.</div>", "manythanks");
    Composer *c = fresh();
    type("zaza@example.org\n"); ui_focus(app.ui, comp_id(c, "letter")); settle(.05);
    free(c->d.to.v[0].name); c->d.to.v[0].name = xstrdup("Zaza Gelashvili");
    type(";manyth"); settle(.05); CHECK(c->completing == CMP_SNIPPET);
    key(KEY_ENTER, 0, NULL); settle(.05);
    SAME(letter_of(c), "Dear Zaza,\nthank you."); SAME(c->subject.p, "Thanks");
    put_away();
    template_delete(id);
}
static bool no_box(bool clean, const char *html, size_t n, double seconds, Buf *out) { (void)clean; (void)html; (void)n; (void)seconds; (void)out; return false; }
static void test_sealed(void) {
    char err[CRYPT_ERR];
    const Identity *me;
    Composer *c = fresh();
    me = letter_identity(c);
    CHECK(pgp_generate(me->name, me->email, "open sesame", err)); CHECK(pgp_generate("Zaza", "zaza@example.org", "", err));
    field_paste(c, FL_TO, "zaza@example.org");
    buf_str(&c->subject, "Secret"); editor_insert_text(c->ed, "Meet at noon", 12);
    c->d.sign = true; encrypt_set(c, true);
    file_add_path(c, file_a, false); settle(.1);
    CHECK(c->d.files.n == 1 && !c->d.files.v[0].blob && !files_waiting(c)); // nothing goes to the server in the clear
    CHECK(can_encrypt(c, NULL));
    send_try(c, 0); for (int i = 0; i < 1000 && !c->seal_ask; i++) settle(.02);
    CHECK(c->seal_ask && alive() == 1); // the key is locked
    settle(.2);
    type("wrong\n"); for (int i = 0; i < 1000 && !c->seal_ask; i++) settle(.02);
    CHECK(c->seal_ask); settle(.2);
    type("open sesame\n");
    for (double end = now_s() + STEADY; !c->d.sealed && now_s() < end;) loop_step(.001); // step by step: soon afterwards it is gone
    CHECK(c->d.sealed && strstr(c->d.sealed, "multipart/encrypted") && strstr(c->d.sealed, "BEGIN PGP MESSAGE") && !strstr(c->d.sealed, "Meet at noon"));
    if (c->d.sealed) { // the other side can read it
        Mime *m = mime_parse(c->d.sealed, strlen(c->d.sealed));
        CryptoResult r = {0};
        pgp_open(m, "", &r);
        CHECK(r.decrypted && r.plain.p && strstr(r.plain.p, "Meet at noon")); CHECK(r.sig == SIG_GOOD || r.sig == SIG_UNTRUSTED);
        buf_free(&r.plain);
        mime_free(m);
    }
    settle(1); CHECK(alive() == 0);
    // It quotes a letter that was taken over while the box hung (400): it is not sealed before that is clean, for nobody opens it again afterwards
    for (int back = 0; back < 2; back++) {
        Buf h = {0};
        buf_str(&h, "<div>mine</div><div class=\"fosta-signature\"></div><div class=\"fosta-quote\"><p>Ana wrote:</p><blockquote>");
        raw_pack("<p>so <b>heavy</b></p></blockquote></div><script>x()</script>", &h);
        buf_str(&h, "</blockquote></div>");
        Draft d = {.account = account_at(0)->id, .html = h.p, .subject = xstrdup("Packed"), .encrypt = true};
        addr_add(&d.to, NULL, "zaza@example.org");
        c = compose_open(&d);
        settle(.2);
        doc_box_test(&(BoxCalls){.job = no_box}); letter_lost = 0;
        letter_collect(c); CHECK(raw_packed(c->d.html));
        if (back) doc_box_test(NULL), letter_lost = now_s() + 1e6; // the window has not asked again yet
        send_try(c, 0);
        for (double end = now_s() + STEADY; !c->d.sealed && !c->seal_ask && now_s() < end;) loop_step(.001);
        doc_box_test(NULL); letter_lost = 0;
        if (!back) { CHECK(c->seal_ask && !c->d.sealed && strstr(c->seal_error, "could not be read") && alive() == 1); c->seal_ask = false; put_away(); continue; }
        CHECK(c->d.sealed && !strstr(c->d.sealed, "fosta-raw"));
        if (c->d.sealed) {
            Mime *m = mime_parse(c->d.sealed, strlen(c->d.sealed));
            CryptoResult r = {0};
            pgp_open(m, "", &r);
            CHECK(r.plain.p && strstr(r.plain.p, "<b>heavy</b>") && !strstr(r.plain.p, "fosta-raw") && !strstr(r.plain.p, "<script") && strstr(r.plain.p, "mine"));
            buf_free(&r.plain);
            mime_free(m);
        }
        settle(1); CHECK(alive() == 0);
    }
    c = fresh(); // S/MIME and PGP both missing
    field_paste(c, FL_TO, "nokey@example.org"); buf_str(&c->subject, "x"); editor_insert_text(c->ed, "y", 1);
    encrypt_set(c, true);
    send_check(c);
    bool stops = false;
    for (int i = 0; i < c->problems.n; i++) stops |= c->problems.v[i].stops;
    CHECK(stops); CHECK(!can_encrypt(c, NULL));
    put_away();
}
static bool run_child(const char *what) {
    pid_t p = fork();
    if (!p) { execl("/proc/self/exe", "test_compose", what, dir, NULL); _exit(9); }
    int status = 0;
    waitpid(p, &status, 0);
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}
static void leaves(void); // quits in good order with such a letter open
// ── A letter to be encrypted is never saved in the open ─────────
static const char secret[] = "Quetzalcoatlus at midnight";
static int mails_with(const char *words) { // anywhere in the mailbox, drafts among them
    int n = 0;
    for (int i = 1; i < 5000; i++) {
        const Email *e = email_get(i);
        n += e && ((e->text && strstr(e->text, words)) || (e->html && strstr(e->html, words)) || (e->preview && strstr(e->preview, words)) || (e->subject && strstr(e->subject, words)));
    }
    return n;
}
static bool on_disk(const char *words) {
    char cmd[300];
    snprintf(cmd, sizeof cmd, "grep -rqaF '%s' '%s'", words, dir);
    return system(cmd) == 0;
}
static int kept_files(void) {
    char cmd[300], out[20] = "0";
    snprintf(cmd, sizeof cmd, "ls '%s/letters' 2>/dev/null | grep -vc '[.]'", dir_data());
    FILE *f = popen(cmd, "r");
    if (f) { if (!fgets(out, sizeof out, f)) out[0] = 0; pclose(f); }
    return atoi(out);
}
static void test_never_open(void) {
    app.demo = false; // the mailbox stays the made-up one, but letters are kept on the disk
    Composer *c = fresh();
    field_paste(c, FL_TO, "zaza@example.org");
    buf_str(&c->subject, "Bird");
    editor_insert_text(c->ed, secret, (int)strlen(secret)); compose_touch(c);
    SOON(mails_with(secret) == 1 && c->d.draft_email); // an ordinary draft, saved
    encrypt_set(c, true);
    SOON(!c->d.draft_email && mails_with(secret) == 0); // and gone again
    c->focus_next = 3; compose_redraw(c); settle(.1);
    type("Second words");
    settle(1.4);
    SOON(!c->dirty && keep_works() && keep_state(c->num) == KEEP_DONE); SOON(showing("Saved on this computer"));
    CHECK(mails_with(secret) == 0 && mails_with("Second words") == 0);
    SOON(kept_files() == 1); CHECK(!on_disk(secret)); CHECK(!on_disk("Second words"));
    // Closing puts it aside; there is no draft it could be found in
    key(KEY_ESC, 0, NULL); settle(.2);
    SOON(alive() == 1 && c->place == PLACE_TAB); CHECK(mails_with(secret) == 0);
    // The same with a window of its own
    c->place = PLACE_DOCK; compose_redraw(c); settle(.2);
    click("Open in a new window"); SOON(c->win);
    if (c->win) { headless_event(c->win, &(Event){.type = EV_CLOSE}); settle(.2); }
    SOON(alive() == 1 && !c->win && c->place == PLACE_TAB);
    compose_leave(c, false); settle(.1); keep_flush(2);
    SOON(kept_files() == 0);
    // Leaving the program and coming back
    CHECK(run_child("leaves"));
    CHECK(kept_files() == 1); CHECK(!on_disk(secret));
    keep_restore();
    SOON(alive() == 1);
    settle(.2); keep_flush(2);
    c = only();
    CHECK(c && c->d.encrypt && c->place == PLACE_TAB); CHECK(alive() == 1);
    if (c) CHECK(strstr(letter_of(c), secret) != NULL);
    SOON(kept_files() == 1);
    // Encrypt off: an ordinary draft from here on
    if (c) { encrypt_set(c, false); SOON(mails_with(secret) == 1); encrypt_set(c, true); SOON(mails_with(secret) == 0); }
    if (c) { compose_leave(c, false); settle(.1); keep_flush(2); }
    SOON(kept_files() == 0);
    app.demo = true;
}
// The disk takes nothing, and no server is to have the letter: closing keeps it, quitting asks, and there is a way out
// ── What answers something secret ───────────────────────────────
static int comes(const char *jid, const char *thread, const char *from, const char *id, const char *refs, u32 flags) {
    if (email_find(account_at(0)->id, jid)) return email_find(account_at(0)->id, jid);
    Email *e = model_email(account_at(0)->id, jid, thread);
    addr_add(&e->from, "", from); addr_add(&e->to, "", "levan@post.example");
    e->subject = xstrdup("The plan"), e->preview = xstrdup("See below"), e->text = xstrdup("See below"), e->body = BODY_READY;
    e->message_id = xstrdup(id), e->references = refs ? xstrdup(refs) : NULL, e->flags |= flags;
    e->date = e->sent = time(NULL);
    model_email_ready(e, false);
    return e->id;
}
static About with_file(int mail, const char *name, const char *type, const char *beside) {
    Email *e = email_get(mail);
    e->files.n = 0;
    vec_push(&e->files, ((Attachment){.part = "2", .name = (char *)name, .type = (char *)type, .size = 9}));
    if (beside) vec_push(&e->files, ((Attachment){.part = "3", .name = (char *)beside, .type = "application/pdf", .size = 9}));
    return about_secret(e);
}
static Composer *answers(int mail, bool forward) {
    Draft d = {0};
    if (forward) draft_forward(mail, false, &d); else draft_reply(mail, false, NULL, &d);
    win = app.win;
    Composer *c = compose_open(&d);
    settle(.2);
    return c;
}
static bool says(Composer *c, const char *words) { const char *s = compose_secret_note(c); return s && strstr(s, words); }
static void key_by_mail(const char *who) { // its key comes with a letter: here, but nobody has vouched for it
    char err[CRYPT_ERR], date[64];
    KeyInfo k;
    Buf v = {0}, b = {0};
    time_t now = time(NULL);
    CHECK(pgp_generate("", who, NULL, err) && pgp_autocrypt_header(who, &v) && pgp_find(who, &k) && pgp_delete(k.fingerprint));
    strftime(date, sizeof date, "%d %b %Y %H:%M:%S +0000", gmtime(&now));
    buf_fmt(&b, "From: %s\r\nDate: %s\r\nAutocrypt: %s\r\n", who, date, v.p);
    pgp_autocrypt_seen(b.p);
    buf_free(&b), buf_free(&v);
}
static void test_about(void) {
    char err[CRYPT_ERR];
    KeyInfo k;
    int plain = comes("ab-1", "ab-t1", "vera@example.org", "ab1@x", NULL, 0);
    CHECK(about_secret(NULL) == ABOUT_NOTHING && about_secret(email_get(plain)) == ABOUT_NOTHING);
    CHECK(with_file(plain, "plan.pdf.gpg", "application/octet-stream", NULL) == ABOUT_FILE); CHECK(with_file(plain, "PLAN.PGP", NULL, NULL) == ABOUT_FILE);
    CHECK(with_file(plain, "report.pdf.asc", "application/octet-stream", NULL) == ABOUT_FILE);
    CHECK(with_file(plain, "report.pdf.asc", "application/octet-stream", "Report.pdf") == ABOUT_NOTHING); // its signature
    CHECK(with_file(plain, "report.pdf.asc", "application/pgp-signature", NULL) == ABOUT_NOTHING);
    CHECK(with_file(plain, "message.asc", "text/plain", NULL) == ABOUT_FILE); CHECK(with_file(plain, "signature.asc", "text/plain", NULL) == ABOUT_NOTHING);
    CHECK(with_file(plain, "0x12AB.asc", "application/octet-stream", NULL) == ABOUT_NOTHING); CHECK(with_file(plain, "vera.pub.asc", "application/pgp-keys", NULL) == ABOUT_NOTHING);
    CHECK(with_file(plain, "report.pdf", "application/pdf", NULL) == ABOUT_NOTHING); CHECK(with_file(plain, ".gpg", NULL, NULL) == ABOUT_NOTHING);
    email_get(plain)->files.n = 0;
    // An answer in the clear to an encrypted letter that lies in the same conversation
    int shut = comes("ab-2", "ab-t2", "vera@example.org", "ab2@x", NULL, F_ENCRYPTED);
    int open = comes("ab-3", "ab-t2", "vera@example.org", "ab3@x", "<ab0@x> <ab2@x>", 0), other = comes("ab-4", "ab-t2", "vera@example.org", "ab4@x", "<ab22@x> <xab2@x>", 0);
    CHECK(about_secret(email_get(shut)) == ABOUT_SEALED); CHECK(about_secret(email_get(open)) == ABOUT_REPLY); CHECK(about_secret(email_get(other)) == ABOUT_NOTHING);

    // Nobody has a key: it stays off, and is said
    Composer *c = fresh();
    const Identity *me = letter_identity(c);
    put_away();
    if (!pgp_find(me->email, &k)) {
        c = answers(open, false);
        CHECK(!c->d.encrypt && says(c, "replies to an encrypted one") && says(c, "You have no key yet")); put_away();
        CHECK(pgp_generate(me->name, me->email, "", err));
    }
    c = answers(open, false);
    CHECK(!c->d.encrypt && says(c, "vera@example.org has no key, so this one goes out unencrypted")); CHECK(showing("The original letter replies to an encrypted one"));
    send_check(c); CHECK(!problem_with(c, "unencrypted")); // on a sheet it stands there: that is enough
    click(arena_printf(&app.ui->frame, "%s", "Close")); settle(.1);
    put_away();
    c = answers(plain, false); CHECK(!c->d.encrypt && !compose_secret_note(c)); put_away();
    // In the field under the letter it is asked
    { Draft d = {0}; draft_reply(open, false, NULL, &d); c = compose_under(&d, email_get(open)->thread); }
    editor_insert_text(c->ed, "Yes", 3); send_check(c);
    CHECK(!c->d.encrypt && problem_with(c, "Send it unencrypted?")); for (int i = 0; i < c->problems.n; i++) CHECK(!c->problems.v[i].stops);
    put_away();
    // The key turns up while the letter is open
    c = answers(open, false); CHECK(!c->d.encrypt);
    CHECK(pgp_generate("Vera", "vera@example.org", "", err));
    compose_redraw(c); SOON(c->d.encrypt && !compose_secret_note(c)); put_away();
    // With a key for everyone: on before the first word, and nothing of it reaches the server
    app.demo = false;
    const char *words = "Pterodactyl under the bridge";
    c = answers(open, false);
    CHECK(c->d.encrypt && !compose_secret_note(c) && !c->said_before);
    editor_insert_text(c->ed, words, (int)strlen(words)); compose_touch(c); settle(1.4);
    CHECK(mails_with(words) == 0 && !c->d.draft_email);
    // Somebody without a key joins: it stays on, sending stops
    addr_add(&c->d.cc, "", "nokey2@example.org"); compose_redraw(c); settle(.1);
    CHECK(c->d.encrypt && says(c, "nokey2@example.org has no key: ask for it")); send_check(c); CHECK(problem_with(c, "nokey2@example.org has no key"));
    // Off by hand: it stays off, also when all have a key again, and is said
    encrypt_set(c, false); addrs_free(&c->d.cc); compose_redraw(c); settle(.1);
    CHECK(!c->d.encrypt && says(c, "This one goes out unencrypted"));
    SOON(c->d.draft_email && mails_with(words) >= 1);
    int saved = c->d.draft_email;
    compose_leave(c, true); settle(.2);
    { Draft d = {0}; CHECK(draft_from_email(saved, &d)); c = compose_open(&d); settle(.2); }
    CHECK(!c->d.encrypt && compose_secret_note(c)); CHECK(was_out(c)); // as it was left; but said again
    encrypt_set(c, true); CHECK(c->said_before); put_away(); keep_flush(2);
    app.demo = true;
    // Switched off by its mark: asked first, and nothing leaves before that is answered (379)
    app.demo = false;
    const char *hidden = "Ichthyosaur in the quarry";
    c = answers(open, false); CHECK(c->d.encrypt);
    editor_insert_text(c->ed, hidden, (int)strlen(hidden)); compose_touch(c); settle(1.3);
    for (int way = 0; way < 3; way++) { // Esc, Enter, off
        Rect chip; CHECK(find("Encrypted", &chip));
        motion(chip.x + chip.w - 12, chip.y + chip.h / 2); button(chip.x + chip.w - 12, chip.y + chip.h / 2, BTN_LEFT, true, 1); button(chip.x + chip.w - 12, chip.y + chip.h / 2, BTN_LEFT, false, 1);
        settle(1.3);
        SOON(c->off_ask && c->d.encrypt && showing("Turn Encrypt off?")); CHECK(mails_with(hidden) == 0);
        if (way == 0) key(KEY_ESC, 0, NULL); else if (way == 1) key(KEY_ENTER, 0, NULL); else click("Turn it off");
        settle(1.3);
        SOON(!c->off_ask && c->d.encrypt == (way < 2) && (mails_with(hidden) > 0) == (way == 2) && alive() == 1);
    }
    put_away(); keep_flush(2);
    c = fresh(); field_paste(c, FL_TO, "vera@example.org"); encrypt_set(c, true); encrypt_off(c); CHECK(!c->d.encrypt && !c->off_ask); put_away(); keep_flush(2); // one of our own: no question
    c = answers(plain, false); encrypt_set(c, true); encrypt_off(c); CHECK(!c->d.encrypt && !c->off_ask); put_away(); keep_flush(2); // nor about one that never was a secret
    c = answers(open, false); c->d.reply_to_email = 0; c->about = ABOUT_NOTHING; encrypt_off(c); CHECK(c->d.encrypt && c->off_ask); c->off_ask = false; put_away(); keep_flush(2); // the letter it quotes is gone: nobody knows
    app.demo = true;
    // Not known yet (351): nothing of it goes to the server before it is, and then it is as if it had been known from the start
    app.demo = false;
    for (int way = 0; way < 3; way++) { // in the clear; with an encrypted file; it never comes
        static const char *const typed[] = {"Archaeopteryx at dawn", "Brontosaurus at noon", "Coelacanth at dusk"};
        int slow = comes(arena_printf(&app.ui->frame, "ab-u%d", way), "ab-tu", "nokey3@example.org", "abu@x", NULL, 0);
        email_get(slow)->body = BODY_LOADING;
        CHECK(about_secret(email_get(slow)) == ABOUT_UNKNOWN);
        c = answers(slow, false);
        CHECK(c->d.encrypt && c->guess == GUESS_LOOKS && !compose_secret_note(c)); // and says nothing in the moment that takes
        editor_insert_text(c->ed, typed[way], (int)strlen(typed[way])); compose_touch(c); settle(1.4);
        CHECK(c->d.encrypt && mails_with(typed[way]) == 0 && !c->d.draft_email);
        if (way == 1) with_file(slow, "plan.pdf.gpg", "application/octet-stream", NULL);
        email_get(slow)->body = way < 2 ? BODY_READY : BODY_FAILED;
        compose_redraw(c); settle(1.4);
        SOON(c->d.encrypt == (way > 0) && (mails_with(typed[way]) > 0) == !way && c->guess == (way < 2 ? GUESS_NOT : GUESS_STAYS));
        if (!way) CHECK(!compose_secret_note(c) && !c->said_before);
        else {
            CHECK(says(c, "nokey3@example.org has no key: ask for it") && says(c, way == 1 ? "came with an encrypted file" : "It is not known whether"));
            send_check(c); CHECK(problem_with(c, "nokey3@example.org has no key"));
            encrypt_off(c); CHECK(c->off_ask && c->d.encrypt); c->off_ask = false; // asked, as with every other secret
            encrypt_set(c, false); CHECK(!c->d.encrypt && says(c, "so this one goes out unencrypted")); // by hand it stays off. (A draft in the conversation makes it look once more, and there it comes)
        }
        put_away(); keep_flush(2);
        email_get(slow)->files.n = 0;
    }
    // What the person has said about Encrypt stays, whatever is found out later (471): kept by a click, Enter and Esc; the question still open; their keys
    // taken; put aside, which says that it will be encrypted; sent, and stopped for want of a key; kept, and opened again
    for (int way = 0; way < 8; way++) {
        char typed[40]; snprintf(typed, sizeof typed, "Hadrosaurus the %dth", way); // the arena of a frame would not keep it
        int slow = comes(arena_printf(&app.ui->frame, "ab-k%d", way), arena_printf(&app.ui->frame, "ab-tk%d", way), "nokey3@example.org", arena_printf(&app.ui->frame, "abk%d@x", way), NULL, 0);
        email_get(slow)->body = BODY_LOADING;
        c = answers(slow, false);
        CHECK(c->d.encrypt && c->guess);
        editor_insert_text(c->ed, typed, (int)strlen(typed)); compose_touch(c); settle(.1);
        if (way < 4 || way == 7) { encrypt_off(c); compose_redraw(c); SOON(c->off_ask && showing("Turn Encrypt off?")); }
        if (way == 0 || way == 7) click("Keep it encrypted");
        else if (way == 1) key(KEY_ENTER, 0, NULL);
        else if (way == 2) key(KEY_ESC, 0, NULL);
        else if (way == 4) advice_take(c);
        else if (way == 5) { c->focus_next = 3; compose_redraw(c); settle(.1); key(KEY_ESC, 0, NULL); SOON(c->place == PLACE_TAB); }
        else if (way == 6) { send_check(c); CHECK(problem_with(c, "nokey3@example.org has no key")); }
        if (way != 3) SOON(!c->off_ask);
        CHECK(c->d.encrypt && alive() == 1);
        if (way == 7) {
            Buf j = {0}; Draft again;
            letter_collect(c); draft_to_json(&c->d, &j); CHECK(draft_from_json(j.p, j.n, &again)); buf_free(&j);
            again.reply_to_email = slow;
            put_away(); keep_flush(2);
            c = compose_open(&again); settle(.1);
        }
        email_get(slow)->body = BODY_READY; // it was an ordinary one
        compose_redraw(c); settle(1.6);
        CHECK(about_secret(email_get(slow)) == ABOUT_NOTHING); CHECK(c->d.encrypt && !c->guess); CHECK(c->off_ask == (way == 3)); CHECK(mails_with(typed) == 0 && !c->d.draft_email);
        if (way == 3) { click("Turn it off"); SOON(!c->off_ask && !c->d.encrypt); settle(1.4); CHECK(!c->d.encrypt); } // his hand can
        c->off_ask = false;
        put_away(); keep_flush(2);
    }
    app.demo = true;
    // Passing it on: on from the start; also attached whole, which is a file like others then (435). Redirected it is left alone
    with_file(plain, "plan.pdf.gpg", "application/octet-stream", NULL);
    c = answers(plain, true); CHECK(c->d.encrypt && !c->d.to.n && !compose_secret_note(c)); put_away();
    app.demo = false;
    for (int way = 0; way < 4; way++) { // with an encrypted file; not known: in the clear, with such a file, it never comes
        static const char *const above[] = {"Diplodocus on Monday", "Euoplocephalus on Tuesday", "Fabrosaurus on Friday", "Gallimimus on Sunday"};
        if (way) email_get(plain)->files.n = 0, email_get(plain)->body = BODY_LOADING;
        Draft d = {0}; draft_forward(plain, true, &d); c = compose_open(&d); settle(.1);
        CHECK(c->d.encrypt && c->d.as_attachment == (way > 0)); // before the first word
        editor_insert_text(c->ed, above[way], (int)strlen(above[way])); compose_touch(c); settle(1.4);
        CHECK(c->d.encrypt && !c->d.draft_email && mails_with(above[way]) == 0);
        if (way == 2) with_file(plain, "plan.pdf.gpg", "application/octet-stream", NULL);
        if (way) email_get(plain)->body = way < 3 ? BODY_READY : BODY_FAILED;
        compose_redraw(c);
        if (way == 1) { SOON(!c->d.encrypt && c->d.as_attachment && !c->d.files.n && mails_with(above[way]) > 0); put_away(); keep_flush(2); continue; }
        SOON(!c->d.as_attachment && c->d.files.n == 1 && c->d.files.v[0].data.n);
        if (c->d.files.n) CHECK(str_eq(c->d.files.v[0].type, "message/rfc822") && str_eq(c->d.files.v[0].name, "The plan.eml") && !c->d.files.v[0].blob && strstr(c->d.files.v[0].data.p, "U2VlIGJlbG93")); // its words
        if (way == 3) { CHECK(c->d.encrypt && mails_with(above[way]) == 0); put_away(); keep_flush(2); continue; }
        field_paste(c, FL_TO, "nokey4@example.org"); compose_redraw(c); settle(.1);
        CHECK(c->d.encrypt && says(c, "came with an encrypted file") && mails_with(above[way]) == 0);
        while (c->d.to.n) addr_remove(&c->d.to, 0);
        field_paste(c, FL_TO, "vera@example.org"); send_try(c, 0); // it goes, the letter inside
        SOON(c->d.sealed || c->sent_at > 0 || c->seal_ask); CHECK(!c->seal_ask && c->d.sealed);
        c->sent_at = 0; put_away(); keep_flush(2);
    }
    app.demo = true;
    email_get(plain)->files.n = 0, email_get(plain)->body = BODY_READY;
    // An encrypted letter is answered whose writer's key came along with it: it is offered, not taken unasked
    key_by_mail("zura@example.org");
    { Draft d = {0}; draft_reply(comes("ab-5", "ab-t5", "zura@example.org", "ab5@x", NULL, F_ENCRYPTED), false, NULL, &d); d.encrypt = true; c = compose_open(&d); }
    SOON(c->advice >= AC_DOUBTFUL);
    settle(.1); SOON(c->d.encrypt && !can_encrypt(c, NULL) && !compose_secret_note(c) && showing("Use their keys"));
    editor_insert_text(c->ed, "Yes", 3); send_try(c, 0); settle(.1);
    CHECK(c->checking && c->problems.n == 1 && c->problems.v[0].stops); click("Use their keys"); settle(.2);
    CHECK(!c->checking && c->d.encrypt && can_encrypt(c, NULL) && !showing("Use their keys") && !c->said_before); put_away();
    // Said beside the switch, before it is touched, and then not a second time
    c = fresh(); field_paste(c, FL_TO, "vera@example.org"); editor_insert_text(c->ed, "Hello", 5); compose_touch(c); SOON(was_out(c));
    click("More"); settle(.1); click("Sign and encrypt"); settle(.2); CHECK(showing("What is saved already was not encrypted"));
    Rect sw = {0}, now = {0}; CHECK(find("Encrypt", &sw));
    click("Encrypt"); settle(.2); CHECK(c->d.encrypt && !c->said_before && !showing("What was saved before"));
    CHECK(find("Encrypt", &now) && now.y == sw.y); // still under the pointer: clicked again it goes off again
    click("Encrypt"); settle(.2); CHECK(!c->d.encrypt && find("Encrypt", &now) && now.y == sw.y);
    put_away();
    // Nothing was ever saved: there is nothing to warn of
    c = fresh(); CHECK(!was_out(c)); encrypt_set(c, true); CHECK(!c->said_before); put_away();
}
// ── What reads HTML may be lost on the way: nothing that somebody wrote goes with it ──
static int asked; // how often it was
static bool lost(const char *html, size_t n, Buf *out) { (void)html, (void)n, (void)out; asked++; return false; }
static bool counts(const char *html, size_t n, Buf *out) { asked++; html_words(html, n, out); return true; }
static bool only_words(Editor *e, const char *html, int n) { Buf t = {0}; html_words(html, (size_t)n, &t); editor_set_text(e, t.p, (int)t.n); buf_free(&t); return false; }
static bool all_there(const char *text) { return text && strstr(text, "Fresh words") && strstr(text, "second & last") && strstr(text, "Rustaveli") && strstr(text, "Ana wrote:\n> old words"); }
// ── A quotation that takes its time (458) ───────────────────────
// The box is held by a gate here, so that every deed can fall into the time while it cleans
static volatile bool gate_open, gate_dies;
static volatile int in_window, jobs_run; // a long letter that the window waited for: never
static bool gate_box(bool clean, const char *html, size_t n, double seconds, Buf *out) {
    (void)seconds;
    if (n >= QUOTE_LONG) {
        if (gettid() == getpid()) in_window++;
        else for (double end = now_s() + 60; !gate_open && now_s() < end;) usleep(2000);
        if (gate_dies) return false;
        jobs_run++;
        return box_job(clean ? JOB_HTML_CLEAN : JOB_HTML_TEXT, html, n, NULL, 60, out, NULL); // two threads at once have to have two
    }
    (clean ? box_do_html_clean : box_do_html_text)((const u8 *)html, n, out);
    return true;
}
static const BoxCalls gated = {.job = gate_box};
static int long_letter(const char *jid, u32 flags) {
    int id = comes(jid, arena_printf(&app.ui->frame, "t-%s", jid), "vera@example.org", arena_printf(&app.ui->frame, "%s@x", jid), NULL, flags);
    Email *e = email_get(id);
    if (e->html) return id;
    Buf h = {0}, t = {0};
    buf_str(&h, "<p>FIRSTWORD <b>heavy</b></p><script>bad()</script>");
    for (int i = 0; i < 3000; i++) buf_fmt(&h, "<p>line %d of a long letter</p>", i), buf_fmt(&t, "line %d of a long letter\n", i);
    buf_str(&h, "<p>LASTWORD</p>");
    free(e->text);
    e->html = h.p, e->text = t.p;
    return id;
}
static bool whole(const char *html) { // the quotation, to its end, and clean
    return html && !raw_packed(html) && strstr(html, "FIRSTWORD") && strstr(html, "line 2999 of") && strstr(html, "LASTWORD") && !strstr(html, "script") && strstr(html, "<b>heavy</b>");
}
static bool whole_packed(const char *html) { return html && raw_packed(html) && strstr(html, "FIRSTWORD") && strstr(html, "line 2999 of") && strstr(html, "LASTWORD") && !strstr(html, "<script"); }
static Composer *begins(int mail, bool forward) { // with the gate shut
    gate_open = gate_dies = false, in_window = 0;
    Draft d = {0};
    if (forward) draft_forward(mail, false, &d); else draft_reply(mail, false, NULL, &d);
    CHECK(whole_packed(d.html));
    win = app.win;
    Composer *c = compose_open(&d);
    settle(.1);
    CHECK(c->quote_busy && !in_window);
    return c;
}
static char *went(void) { // what lies in the outbox, taken back from there
    Draft d = {0};
    if (!outbox_count() || !mail_unsend(outbox_at(outbox_count() - 1).id, &d)) return NULL;
    char *html = d.html;
    d.html = NULL;
    draft_free(&d);
    return html;
}
static void test_long_quote(void) {
    const double undo = cfg.undo_send;
    cfg.undo_send = 60;
    doc_box_test(&gated);
    int mail = long_letter("lq-1", 0);
    char *html;
    // There at once, and takes every key; the quotation comes, and nothing typed is lost or moves
    Composer *c = begins(mail, false);
    c->focus_next = 3; compose_redraw(c); settle(.1);
    type("Before it"); settle(.1);
    letter_collect(c); CHECK(whole_packed(c->d.html) && strstr(c->d.html, "Before it"));
    CHECK(strstr(c->d.text, "line 2999 of"));
    gate_open = true; SOON(!c->quote_busy);
    type(" and after"); settle(.1);
    letter_collect(c); CHECK(whole(c->d.html) && strstr(c->d.html, "Before it and after") && strstr(c->d.text, "> line 2999 of") && !strstr(c->d.text, "bad()"));
    CHECK(!in_window); put_away();
    // Closed and opened again as it lies on the disk, or as a draft: packed as it was, and cleaned then
    c = begins(mail, false); editor_insert_text(c->ed, "Kept", 4); letter_collect(c);
    { Buf j = {0}; Draft d; draft_to_json(&c->d, &j); put_away(); gate_open = true; settle(.3); CHECK(draft_from_json(j.p, j.n, &d) && whole_packed(d.html)); buf_free(&j); d.reply_to_email = mail; c = compose_open(&d); }
    SOON(!c->quote_busy); letter_collect(c); CHECK(whole(c->d.html) && strstr(c->d.html, "Kept") && !in_window); put_away();
    // Thrown away and brought back while it is being cleaned
    c = begins(mail, false); editor_insert_text(c->ed, "Binned", 6); compose_touch(c); compose_drop(c); settle(.1); CHECK(!alive());
    click("Undo"); settle(.2); gate_open = true; settle(.3);
    c = only(); CHECK(c); if (c) { SOON(!c->quote_busy); letter_collect(c); CHECK(whole(c->d.html) && strstr(c->d.html, "Binned")); } put_away();
    // Closed by the person: it waits for it a moment, and what is saved is clean
    c = begins(mail, false); c->focus_next = 3; compose_redraw(c); settle(.1); type("Closed"); key(KEY_ESC, 0, NULL); settle(.2); CHECK(alive() == 1);
    gate_open = true; SOON(!alive());
    { int found = 0; for (int i = 1; i < 5000; i++) { Email *e = email_get(i); if (e && e->flags & F_DRAFT && e->html && strstr(e->html, "Closed")) { found++; CHECK(whole(e->html)); } } CHECK(found == 1); }
    // Send pressed at once: not without the quotation, and not cut short
    c = begins(mail, false); c->focus_next = 3; compose_redraw(c); settle(.1); type("Early"); send_try(c, 0); settle(.4);
    CHECK(c->wait_files && c->sent_at <= 0 && alive() == 1);
    gate_open = true; SOON(!alive()); html = went(); CHECK(whole(html) && strstr(html, "Early")); free(html); settle(.2); put_away();
    // The same from the field under the letter
    { gate_open = false; Draft d = {0}; draft_reply(mail, false, NULL, &d); c = compose_under(&d, email_get(mail)->thread); }
    CHECK(compose_under_write(c, "Under it") && c->quote_busy); send_try(c, 0); settle(.4); CHECK(c->wait_files && c->sent_at <= 0 && !c->dead);
    gate_open = true; SOON(!alive()); html = went(); CHECK(whole(html) && strstr(html, "Under it")); free(html); settle(.2); put_away();
    // A box that hangs does not hold it for ever: it goes packed, and whoever sends it cleans it first (400). Taken back it is cleaned here
    c = begins(mail, false); editor_insert_text(c->ed, "Patient", 7); send_try(c, 0); settle(1); CHECK(alive() == 1 && c->sent_at <= 0);
    SOON(!alive());
    { Draft d = {0}; CHECK(outbox_count() && mail_unsend(outbox_at(outbox_count() - 1).id, &d)); CHECK(whole_packed(d.html) && strstr(d.html, "Patient")); gate_open = true; settle(.2); d.reply_to_email = mail; c = compose_open(&d); }
    SOON(!c->quote_busy); letter_collect(c); CHECK(whole(c->d.html) && strstr(c->d.html, "Patient")); put_away();
    // Its box dies: whole all the same, and tried again
    c = begins(mail, false); editor_insert_text(c->ed, "Dies", 4); gate_dies = gate_open = true; SOON(!c->quote_busy);
    letter_collect(c); CHECK(whole_packed(c->d.html) && c->quote_busy); SOON(!c->quote_busy);
    gate_dies = false; letter_collect(c); SOON(!c->quote_busy); letter_collect(c); CHECK(whole(c->d.html) && !in_window); put_away();
    // Made plain, or the quotation taken out, while it is still being cleaned: it does not come back
    c = begins(mail, false); editor_insert_text(c->ed, "Plain", 5); c->quote_gone = true; gate_open = true; SOON(!c->quote_busy);
    letter_collect(c); CHECK(!strstr(c->d.html, "FIRSTWORD") && !strstr(c->d.text, "line 2999")); put_away();
    c = begins(mail, false); editor_insert_text(c->ed, "Plain", 5); letter_plain(c, true); in_window = 0; CHECK(c->d.plain && strstr(c->quote_raw, "> line 2999 of"));
    gate_open = true; settle(.4); letter_collect(c); CHECK(!c->d.html && strstr(c->d.text, "> line 2999 of") && !strstr(c->d.text, "<p>") && !strstr(c->d.text, "&lt;")); put_away();
    // Forward stands unfolded, and changed by hand it is what was changed that goes
    c = begins(mail, true); CHECK(c->quote_open && c->quote);
    gate_open = true; SOON(!c->quote_busy && !editor_late(c->quote)); letter_collect(c); CHECK(whole(c->d.html));
    editor_select(c->quote, 0, 0); editor_insert_text(c->quote, "X-", 2); letter_collect(c); CHECK(strstr(c->d.html, "X-") && strstr(c->d.html, "LASTWORD")); put_away();
    c = begins(mail, true); SOON(!editor_late(c->quote)); editor_select(c->quote, 0, 0); editor_insert_text(c->quote, "Y-", 2); gate_open = true; SOON(!c->quote_busy);
    letter_collect(c); CHECK(strstr(c->d.html, "Y-") && strstr(c->d.html, "LASTWORD")); put_away();
    // It is not known whether the letter was encrypted: Encrypt is on from the first moment to the last, and nothing of it, nor of what it quotes, is in the mailbox
    char err[CRYPT_ERR];
    KeyInfo k;
    const Identity *me = &account_at(0)->identities.v[0];
    if (!pgp_find(me->email, &k)) CHECK(pgp_generate(me->name, me->email, "", err));
    if (!pgp_find("vera@example.org", &k)) CHECK(pgp_generate("Vera", "vera@example.org", "", err));
    app.demo = false;
    for (int way = 0; way < 4; way++) { // not known; sent at once; its box dies, sent; closed
        char typed[40]; snprintf(typed, sizeof typed, "Iguanodon the %dth", way);
        int unseen = long_letter(arena_printf(&app.ui->frame, "lq-d%d", way), 0), had = 0;
        email_get(unseen)->body = BODY_LOADING;
        for (int i = 1; i < 5000; i++) { Email *e = email_get(i); had += e && e->html && strstr(e->html, "FIRSTWORD"); }
        c = begins(unseen, false);
        CHECK(c->d.encrypt && c->guess);
        editor_insert_text(c->ed, typed, (int)strlen(typed)); compose_touch(c);
        if (way == 1 || way == 2) send_try(c, 0);
        bool on = true;
        for (double end = now_s() + 1.5; now_s() < end;) { settle(.02); on &= c->d.encrypt; }
        CHECK(on && !mails_with(typed) && alive() == 1 && c->sent_at <= 0);
        vec_push(&email_get(unseen)->files, ((Attachment){.part = "2", .name = "plan.pdf.gpg", .type = "application/octet-stream", .size = 9}));
        email_get(unseen)->body = BODY_READY, gate_dies = way == 2, gate_open = true; compose_redraw(c);
        if (way == 3) key(KEY_ESC, 0, NULL);
        if (way == 1 || way == 2) {
            for (double end = now_s() + 30; !c->d.sealed && !c->seal_ask && now_s() < end;) loop_step(.001);
            CHECK(way == 1 ? c->d.sealed && !c->seal_ask : c->seal_ask && !c->d.sealed); // without the letter it quotes it does not go
            if (c->d.sealed) {
                Mime *m = mime_parse(c->d.sealed, strlen(c->d.sealed));
                CryptoResult r = {0};
                pgp_open(m, "", &r);
                Mime *in = r.plain.p ? mime_parse(r.plain.p, r.plain.n) : NULL;
                Email *got = xcalloc(1, sizeof *got);
                if (in) mime_to_email(in, got);
                CHECK(got->html && whole(got->html) && strstr(got->html, typed) && !strstr(c->d.sealed, "FIRSTWORD"));
                email_free(got);
                if (in) mime_free(in);
                buf_free(&r.plain); mime_free(m);
                free(c->d.sealed); c->d.sealed = NULL;
            }
            c->sent_at = 0, c->seal_ask = false;
        } else { SOON(!c->quote_busy); settle(1.3); CHECK(c->d.encrypt && alive() == 1); letter_collect(c); CHECK(whole(c->d.html)); }
        int now = 0; for (int i = 1; i < 5000; i++) { Email *e = email_get(i); now += e && e->html && strstr(e->html, "FIRSTWORD"); }
        CHECK(now == had && !mails_with(typed) && !c->d.draft_email && !in_window);
        put_away(); keep_flush(2);
    }
    app.demo = true;
    gate_open = true, gate_dies = false;
    settle(.2);
    doc_box_test(NULL);
    cfg.undo_send = undo;
}
static void test_lost(void) {
    const char *raw = "<div class=\"fosta-quote\"><div>Ana wrote:</div><blockquote type=\"cite\"><table><tr><td>old words</td></tr></table></blockquote></div>";
    bool (*was)(const char *, size_t, Buf *) = letter_words;
    Buf body = {0};
    buf_fmt(&body, "<div>Fresh <b>words</b></div><div>second &amp; last</div><div class=\"fosta-signature\"><div>Rustaveli Avenue</div></div>%s", raw);
    Draft d = {.account = account_at(0)->id, .html = xstrdup(body.p), .subject = xstrdup("Re: x")};
    addr_add(&d.to, "Ana", "ana@example.org");
    win = app.win;
    Composer *c = compose_open(&d);
    settle(.2);
    letter_words = lost; letter_lost = 0; asked = 0;
    // Saving, and what goes out, signed or not: the plain half has the quotation too
    letter_collect(c); CHECK(all_there(c->d.text)); CHECK(strstr(c->d.html, raw)); CHECK(asked == 1); // not once for every piece: each may take seconds
    Buf out = {0}; mime_build(&c->d, letter_identity(c), &out);
    char *half = strstr(out.p, "text/plain"), *html = strstr(out.p, "text/html"), *said = half ? strstr(half, "Fresh words") : NULL;
    CHECK(half && html && said && said < html); buf_free(&out);
    // To plain text and back
    letter_plain(c, true); compose_redraw(c); settle(.1);
    letter_collect(c); CHECK(c->d.plain && all_there(c->d.text)); CHECK(strstr(letter_of(c), "Fresh words") && !editor_empty(c->sig));
    letter_plain(c, false); compose_redraw(c); settle(.1);
    letter_collect(c); CHECK(strstr(c->d.html, raw) && strstr(c->d.html, "<b>words</b>") && strstr(c->d.html, "Rustaveli")); CHECK(all_there(c->d.text));
    // The quotation was changed by hand
    letter_unfold(c); SOON(!editor_late(c->quote)); editor_insert_text(c->quote, "X-", 2); letter_collect(c); CHECK(strstr(c->d.text, "X-") && strstr(c->d.text, "Fresh words"));
    put_away();
    // A signature and a template in a letter of plain text
    c = fresh(); letter_plain(c, true);
    free(c->sig_of); c->sig_of = NULL; editor_set_text(c->sig, "", 0); c->sig_ver = editor_version(c->sig);
    const Identity *me = letter_identity(c);
    letter_signature(c); letter_collect(c); CHECK(!*me->signature_html || !editor_empty(c->sig));
    int id = template_save(0, "Lost thanks", "", "<div>Dear all,</div><div>thank &lt;you&gt;.</div>", "lostthanks");
    field_paste(c, FL_TO, "ana@example.org"); c->focus_next = 3; compose_redraw(c); settle(.1);
    asked = 0;
    type(";lostt"); settle(.1); CHECK(c->completing == CMP_SNIPPET && !asked); // drawn in every frame: never with its help
    CHECK(showing("Lost thanks"));
    key(KEY_ENTER, 0, NULL); settle(.05); CHECK(strstr(letter_of(c), "Dear all,\nthank <you>."));
    put_away(); template_delete(id);
    // Redirected: the words go along as they came, and to plain text
    int some = comes("lost-1", "lost-t1", "ana@example.org", "lost1@x", NULL, 0);
    Draft r = {.account = account_at(0)->id, .html = xstrdup("<p>As <b>written</b></p>"), .subject = xstrdup("News"), .forward_email = some, .redirect = true};
    addr_add(&r.reply_to, "Ana", "ana@example.org");
    c = compose_open(&r); settle(.1); CHECK(c->redirect);
    letter_collect(c); CHECK(strstr(c->d.text, "As written"));
    letter_plain(c, true); letter_collect(c); CHECK(strstr(c->d.text, "As written"));
    put_away();
    // Nothing is read again that has not changed
    letter_words = counts; letter_lost = 0;
    d = (Draft){.account = account_at(0)->id, .html = xstrdup(body.p), .subject = xstrdup("Re: x")};
    c = compose_open(&d); settle(.1);
    letter_collect(c); asked = 0;
    for (int i = 0; i < 5; i++) { editor_insert_text(c->ed, "more ", 5); letter_collect(c); }
    CHECK(!asked && strstr(c->d.text, "> old words"));
    free(c->quote_raw); c->quote_raw = xstrdup("<div class=\"fosta-quote\"><div>Zaza wrote:</div><blockquote type=\"cite\">newer</blockquote></div>");
    letter_collect(c); CHECK(asked && strstr(c->d.text, "Zaza wrote:\n> newer") && !strstr(c->d.text, "old words"));
    put_away();
    letter_words = was;
    // The editor gets only the words of a draft: saved and sent it stays what it was, until somebody changes them
    bool (*looks)(Editor *, const char *, int) = letter_looks;
    letter_looks = only_words;
    d = (Draft){.account = account_at(0)->id, .html = xstrdup(body.p), .subject = xstrdup("Re: x")};
    c = compose_open(&d); settle(.2);
    CHECK(letter_rough(c) && showing("Only the words of this letter can be shown here"));
    letter_collect(c); CHECK(strstr(c->d.html, "<div>Fresh <b>words</b></div>") && strstr(c->d.html, "<div>Rustaveli Avenue</div>") && strstr(c->d.html, raw)); CHECK(all_there(c->d.text));
    CHECK(letter_has_format(c));
    letter_looks = looks; letter_plain(c, true); letter_collect(c); CHECK(all_there(c->d.text) && !letter_rough(c));
    letter_plain(c, false); letter_collect(c); CHECK(strstr(c->d.html, "<b>words</b>")); // read well at the second try: all is there
    letter_looks = only_words; letter_plain(c, true); letter_plain(c, false); CHECK(letter_rough(c));
    editor_insert_text(c->ed, "Mine ", 5); compose_redraw(c); settle(.1); letter_collect(c);
    CHECK(!letter_rough(c) && strstr(c->d.text, "Mine") && strstr(c->d.html, "Mine") && !showing("Only the words of this letter"));
    put_away();
    letter_looks = looks;
    buf_free(&body);
}
static void test_no_room(void) {
    struct rlimit all, none;
    signal(SIGXFSZ, SIG_IGN);
    getrlimit(RLIMIT_FSIZE, &all);
    none = (struct rlimit){0, all.rlim_max};
    app.demo = false;
    Composer *c = fresh();
    encrypt_set(c, true);
    click("Open in a new window"); settle(.4); CHECK(c->win); // needs memory files, which the limit forbids as well
    if (!c->win) { app.demo = true; put_away(); return; }
    win = c->win;
    setrlimit(RLIMIT_FSIZE, &none);
    editor_insert_text(c->ed, secret, (int)strlen(secret)); compose_touch(c);
    for (int i = 0; i < 8; i++) { settle(.2); CHECK(!showing("Saved")); }
    CHECK(showing("Not saved: the disk"));
    win = app.win;
    int before = quits;
    app_quit(); settle(.4);
    CHECK(quits == before && alive() == 1);
    if (c->win) {
        win = c->win;
        CHECK(showing("Quit without saving"));
        click("Cancel"); settle(.3); CHECK(!showing("Quit without saving")); CHECK(alive() == 1 && !c->let_go);
        headless_event(c->win, &(Event){.type = EV_CLOSE}); settle(.3); win = app.win;
    }
    CHECK(alive() == 1 && !c->win && c->place == PLACE_TAB); CHECK(showing("Not saved: the disk")); // the toast tells the truth
    // As a tab: it comes forward to ask
    app_quit(); settle(.4);
    CHECK(quits == before && showing("Quit without saving") && c->place == PLACE_DOCK);
    // Room again while the question stands: it is kept, and the program ends as it was asked to
    setrlimit(RLIMIT_FSIZE, &all);
    keep_write(c); settle(.5);
    SOON(quits == before + 1 && alive() == 0); SOON(kept_files() == 1);
    // Without room, and let go: the last words are lost, but the copy from before stays
    c = fresh();
    encrypt_set(c, true);
    editor_insert_text(c->ed, secret, (int)strlen(secret)); compose_touch(c); settle(1.4);
    SOON(kept_files() == 2);
    setrlimit(RLIMIT_FSIZE, &none);
    editor_insert_text(c->ed, "more", 4); compose_touch(c); settle(.1);
    app_quit(); settle(.4);
    click("Quit without saving"); settle(.3);
    SOON(quits == before + 2 && alive() == 0); SOON(kept_files() == 2);
    setrlimit(RLIMIT_FSIZE, &all);
    char cmd[300]; snprintf(cmd, sizeof cmd, "rm -f '%s'/letters/*", dir_data());
    CHECK(!system(cmd));
    app.demo = true;
}
static void leaves(void) {
    app.demo = false;
    Composer *c = fresh();
    editor_insert_text(c->ed, secret, (int)strlen(secret));
    encrypt_set(c, true);
    for (double end = now_s() + STEADY; !compose_close_all(); settle(.05)) if (now_s() > end) _exit(1); // the first answer is no when the disk or the security chip is busy
    if (mails_with(secret)) _exit(1);
    _exit(0);
}
static void test_locked(void) {
    Composer *c = fresh();
    click("Open in a new window"); settle(.4);
    CHECK(c->win);
    if (c->win) {
        win = c->win;
        CHECK(showing("Send"));
        app.locked = true; compose_redraw(c); settle(.1);
        CHECK(!showing("Send"));
        type("unseen"); CHECK(!c->f[FL_TO].in.n);
        app.locked = false; compose_redraw(c); settle(.1);
        CHECK(showing("Send"));
        win = app.win;
    }
    put_away();
}
// A letter that was open when the program died comes back
static const char mark[] = "Still here";
static void dies(void) { // in a process of its own
    app.demo = false;
    Composer *c = fresh();
    field_paste(c, FL_TO, "x@y.ge");
    buf_str(&c->subject, "Survivor");
    editor_insert_text(c->ed, mark, (int)strlen(mark));
    c->dirty = true;
    compose_save(c);
    for (double end = now_s() + STEADY; keep_state(c->num) != KEEP_DONE && now_s() < end;) settle(.02);
    _exit(0); // without a word
}
static void test_crash(void) {
    CHECK(run_child("dies"));
    app.demo = false;
    keep_restore();
    SOON(alive() == 1);
    Composer *c = only();
    CHECK(c != NULL);
    if (c) { SAME(c->subject.p, "Survivor"); SAME(letter_of(c), mark); CHECK(c->d.to.n == 1); }
    // Closed properly it does not come back
    if (c) compose_leave(c, true);
    settle(.1);
    keep_flush(2);
    keep_restore();
    settle(.3);
    SOON(alive() == 0);
    app.demo = true;
}

static void prepare(void) {
    static const char dic[] = "4\nletter\nwrite\nthe\nslowly\n", aff[] = "SET UTF-8\nTRY abcdefghijklmnopqrstuvwxyz\n";
    char p[120];
    snprintf(p, sizeof p, "%s/en_US.aff", dir); write_file(p, aff, sizeof aff - 1, 0600);
    snprintf(p, sizeof p, "%s/en_US.dic", dir); write_file(p, dic, sizeof dic - 1, 0600);
    snprintf(file_a, sizeof file_a, "%s/Annual report.pdf", dir);
    snprintf(file_png, sizeof file_png, "%s/harbour.png", dir);
    write_file(file_a, "%PDF-1.4 not really", 19, 0600);
    static u32 px[480 * 320];
    for (int y = 0; y < 320; y++) for (int x = 0; x < 480; x++) {
        int sun = (x - 340) * (x - 340) + (y - 90) * (y - 90) < 1400, hill = y > 190 + (x - 120) * (x - 120) / 900, sea = y > 230;
        px[y * 480 + x] = sun ? 0xFFFFCB2E : sea ? 0xFF2C5F93 : hill ? 0xFF23806B : 0xFF000000 | (u32)(200 - y / 4) << 16 | (u32)(214 - y / 6) << 8 | 232;
    }
    png_write(file_png, px, 480, 320, 480);
    // People of our own, besides those of the made-up mailbox
    static const char *const people[][2] = {{"Nino Beridze", "nino.beridze@post.example"}, {"Ana Kapanadze", "ana@kapanadze.example"}, {"Nina Weber", "nina.weber@example.de"},
                                            {"Giorgi Maisuradze", "giorgi@maisuradze.example"}, {"Tamar Lomidze", "tamar@lomidze.example"}};
    int ids[COUNT(people)];
    for (int i = 0; i < COUNT(people); i++) {
        Field f = {"home", (char *)people[i][1]};
        Contact k = {.account = account_at(0)->id, .name = (char *)people[i][0]};
        vec_push(&k.emails, f);
        ids[i] = contact_save(&k);
        vec_free(&k.emails);
    }
    Contact g = {.account = account_at(0)->id, .name = "Ninth floor", .is_group = true};
    for (int i = 1; i < COUNT(ids); i++) vec_push(&g.members, ids[i]);
    contact_save(&g);
    vec_free(&g.members);
    first_name = people[0][0], first_email = people[0][1];
    template_save(0, "Office address", "", "<div>Long Avenue 12, 0108 Tbilisi</div>", "address");
    template_save(0, "Thank you", "Thank you", "<div>Dear {first name},</div><div><br></div><div>thank you for your letter. I will answer by {day}.</div>", "thanks");
    template_save(0, "Meeting notes", "Notes from {date}", "<div><b>Present</b></div><ul><li>Everybody</li></ul>", "notes");
}

#include "app/compose_shots.h"

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    bool child = argc > 2 && (!strcmp(argv[1], "dies") || !strcmp(argv[1], "leaves"));
    if (child) snprintf(dir, sizeof dir, "%s", argv[2]);
    else if (!mkdtemp(dir)) return 2;
    setenv("HOME", dir, 1);
    static const char *const vars[] = {"XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_CACHE_HOME", "XDG_STATE_HOME"};
    for (int i = 0; i < COUNT(vars); i++) setenv(vars[i], dir, 1);
    // Never the desktop's own services: no address, and none to be guessed from the runtime directory
    setenv("DBUS_SESSION_BUS_ADDRESS", "unix:path=/nonexistent/bus", 1);
    setenv("XDG_RUNTIME_DIR", dir, 1);
    unsetenv("WAYLAND_DISPLAY");
    setenv("DICPATH", dir, 1);
    loop_init();
    settings_load();
    if (!plat_init(true)) return 2;
    font_init();
    ui_set_theme(dark);
    app.demo = true;
    mail_init(true);
    if (!account_count()) {
        Account *a = model_account(1, "levan@post.example");
        a->name = xstrdup("Post"), a->demo = true;
        vec_push(&a->identities, ((Identity){.id = xstrdup("i1"), .name = xstrdup("Levan Kapanadze"), .email = xstrdup("levan@post.example"), .signature_html = xstrdup("<div>Levan Kapanadze</div><div>Long Avenue 12, Tbilisi</div>")}));
    }
    app.win = win_open("Test", 1280, 800, 380, 480, on_event, NULL);
    app.ui = ui_new(app.win);
    win = app.win;
    headless_set_size(app.win, 1280, 800, 1);
    settle(.2);
    if (child) argv[1][0] == 'd' ? dies() : leaves();
    prepare();
    if (argc > 2 && !strcmp(argv[1], "shots")) {
        if (getenv("SHOT_LANG")) snprintf(cfg.language, sizeof cfg.language, "%s", getenv("SHOT_LANG")), settings_changed();
        if (getenv("SHOT_SCALE")) app.ui->text_scale = cfg.text_scale = (float)atof(getenv("SHOT_SCALE"));
        shots(argv[2], argc > 3 ? argv[3] : "");
        char gone[100];
        snprintf(gone, sizeof gone, "rm -rf '%s'", dir);
        return system(gone);
    }

#define RUN(t) do { if (argc < 2 || strstr(#t, argv[1])) { double t0 = now_s(); int was = failed; t(); if (getenv("VERBOSE") || failed != was) printf("%s %.1f s\n", #t, now_s() - t0); } } while (0)
    RUN(test_split);
    RUN(test_there_and_back);
    RUN(test_join);
    RUN(test_words);
    RUN(test_emoji);
    RUN(test_json);
    RUN(test_recipients);
    RUN(test_long_paste);
    RUN(test_typed_address);
    RUN(test_writing);
    RUN(test_one_frame);
    RUN(test_order);
    RUN(test_signature);
    RUN(test_spelling);
    RUN(test_quote);
    RUN(test_redirect);
    RUN(test_files);
    RUN(test_files_again);
    RUN(test_files_inside);
    RUN(test_not_ready);
    RUN(test_waits_kept);
    RUN(test_sending);
    RUN(test_places);
    RUN(test_turns);
    RUN(test_templates);
    RUN(test_sealed);
    RUN(test_never_open);
    RUN(test_about);
    RUN(test_long_quote);
    RUN(test_lost);
    RUN(test_no_room);
    RUN(test_locked);
    RUN(test_crash);

    CHECK(compose_close_all());
    ui_free(app.ui);
    win_close(app.win);
    mail_shutdown();
    render_shutdown();
    plat_shutdown();
    char cmd[100];
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", dir);
    if (system(cmd)) return 2;
    printf("%d checks, %d failed\n", checks, failed);
    return failed != 0;
}
