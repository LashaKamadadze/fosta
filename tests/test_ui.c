// uses: base/base.c sys/box_image.c base/loop.c draw/*.c font/*.c wl/*.c ui/*.c crypto/base64.c crypto/hash.c
// The toolkit: contrast of the themes, every way of clicking, typing, scrolling
// and dragging with a clock of our own, and pictures of every widget.
// SHOTS=dir keeps the pictures.
#include "base/loop.h"
#include "ui/ui_impl.h"
#include "wl/plat.h"
#include "sys/a11y.h"
#include "ui/edit.h"
#include "toolkit_alone.h"
#include <unistd.h>

static int bad, checks;
const char *tr(const char *english) { return english; }
static bool sw;
#define CHECK(c, ...) do { checks++; if (!(c)) { bad++; printf("%s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); puts(""); } } while (0)

// ── A window driven by hand ─────────────────────────────────────
static Window *win;
static UI *ui;
static double fake = 1000;
static void (*view)(void);
static double clock_fake(void) { return fake; }
static void draw(void) {
    ui_begin(ui);
    dl_rect(ui->d, rect(0, 0, ui->w, ui->h), ui->t->ink, 0);
    if (view) view();
    ui_end(ui);
}
static void on_event(Window *w, const Event *e, void *user) {
    (void)user;
    if (e->type == EV_FRAME) { draw(); win_present(w, ui->d); return; }
    ui_event(ui, e);
}
// A frame as the screen shows it: those before it, one for each event that waits, are not seen
static void shown(void) { draw(); for (int i = 0; i < 1000 && ui->s->q.n && ui->s->held <= fake; i++) draw(); }
static void step(double dt) { fake += dt; shown(); }
// Frames as a screen would show them, until nothing moves
static int settle(double most) {
    int n = 0;
    for (double t = 0; t < most; t += 1 / 60.0) { step(1 / 60.0); n++; if (!ui->s->was_moving && !ui->s->q.n) break; }
    return n;
}
static void open_view(void (*fn)(void), int w, int h, float scale) {
    if (ui) ui_free(ui);
    if (win) win_close(win);
    win = win_open("test", w, h, 100, 100, on_event, NULL);
    ui = ui_new(win);
    view = fn;
    headless_set_size(win, w, h, scale);
    settle(1);
}
static void ev(Event e) { headless_event(win, &e); }
static void move(float x, float y) { ev((Event){.type = EV_MOTION, .x = x, .y = y}); settle(.05); }
static void press(int b, int clicks) { ev((Event){.type = EV_BUTTON, .button = b, .down = true, .clicks = clicks}); step(1 / 60.0); }
static void release(int b, int clicks) { ev((Event){.type = EV_BUTTON, .button = b, .clicks = clicks}); step(1 / 60.0); }
static void click(float x, float y) { move(x, y); press(BTN_LEFT, 1); release(BTN_LEFT, 1); step(1 / 60.0); }
static void key(int k, int mods) {
    ev((Event){.type = EV_KEY, .key = k, .mods = mods, .down = true});
    ev((Event){.type = EV_KEY, .key = k, .mods = mods});
    step(1 / 60.0);
    step(1 / 60.0);
}
static void type(const char *s) {
    for (const char *p = s, *end = s + strlen(s); p < end;) {
        const char *q = p;
        u32 cp = utf8_next(&p, end);
        char t[5] = "";
        memcpy(t, q, (size_t)(p - q));
        ev((Event){.type = EV_KEY, .key = (int)cp_lower(cp), .down = true});
        ev((Event){.type = EV_TEXT, .text = t});
    }
    for (int i = 0; i < 40 && (ui->s->q.n || !i); i++) step(1 / 60.0);
    step(1 / 60.0);
}
static void wheel(float dy, bool smooth, bool stop) { ev((Event){.type = EV_SCROLL, .dy = dy, .smooth = smooth, .stop = stop}); step(1 / 60.0); }
static void click_name(const char *name) {
    Rect r;
    CHECK(ui_access_find(ui, name, NULL, &r), "nothing is called %s", name);
    click(r.x + r.w / 2, r.y + r.h / 2);
}
static bool there(const char *name) { return ui_access_find(ui, name, NULL, NULL); }
static const char *shots;
static void shot(const char *name) {
    char p[512];
    snprintf(p, sizeof p, "%s/%s.png", shots, name);
    win_redraw(win);
    CHECK(headless_shot(win, p), "no picture %s", p);
}

// ── Contrast ────────────────────────────────────────────────────
static double lum(Color c) {
    double v[3];
    for (int i = 0; i < 3; i++) {
        double x = (double)(c >> (16 - 8 * i) & 255) / 255;
        v[i] = x <= .04045 ? x / 12.92 : pow((x + .055) / 1.055, 2.4);
    }
    return .2126 * v[0] + .7152 * v[1] + .0722 * v[2];
}
static Color over(Color ground, Color c) {
    float a = (float)(c >> 24) / 255;
    return mix(ground, c | 0xFF000000, a);
}
static double contrast(Color a, Color b) {
    double x = lum(a), y = lum(b);
    return (MAX(x, y) + .05) / (MIN(x, y) + .05);
}
static void test_contrast(void) {
    for (int k = 0; k < 2; k++) {
        const Theme *t = ui_theme(k);
        const Color grounds[] = {t->ink, t->desk, t->sheet, t->raised};
        const Color inks[] = {t->text, t->text2, t->text3, t->link, t->danger, t->ok, t->warn};
        const char *names[] = {"text", "text2", "text3", "link", "danger", "ok", "warn"};
        for (int g = 0; g < COUNT(grounds); g++) {
            for (int i = 0; i < COUNT(inks); i++) {
                double c = contrast(over(grounds[g], inks[i]), grounds[g]);
                CHECK(c >= 4.5, "%s: %s on ground %d has only %.2f", k ? "dark" : "light", names[i], g, c);
            }
            Color sel = over(grounds[g], t->select);
            CHECK(contrast(over(sel, t->text2), sel) >= 4.5, "%s: text2 on a chosen row of ground %d: %.2f", k ? "dark" : "light", g, contrast(over(sel, t->text2), sel));
        }
        CHECK(contrast(0xFFFFFFFF, 0xFFC8385A) >= 4.5, "white on carmine");
    }
}

// The colour one chooses, whatever it is: its lines have 3 to 1 against what lies beside them (WCAG 1.4.11), words on it and
// on its washes 4.5. Yellow stays what the design says it is
static void test_accent(void) {
    static const Color inks[] = {POST_YELLOW, 0xFFC8385A, 0xFF2C5F93, 0xFF23806B, 0xFFB9791F, 0xFF7B4A8E, 0xFF50677F, 0xFFA94F35, 0xFF5E7A32,
                                 0xFF000000, 0xFFFFFFFF, 0xFF17202C, 0xFF263445, 0xFFFF0000, 0xFF00FF00, 0xFF0000FF, 0xFF00FFFF, 0xFFFF00FF, 0xFF808080, 0xFFEDF1F5};
    for (int i = 0; i < COUNT(inks) + 200; i++) {
        Color chosen = i < COUNT(inks) ? inks[i] : 0xFF000000 | (Color)(hash_bytes(&i, sizeof i, 1) & 0xFFFFFF);
        for (int k = 0; k < 2; k++) {
            const Theme t = ui_theme_with(k, chosen);
            const char *in = k ? "dark" : "light";
            CHECK(contrast(t.on_accent, t.accent) >= 4.5, "%06X, %s: words on it have %.2f", chosen & 0xFFFFFF, in, contrast(t.on_accent, t.accent));
            bool alone = t.accent_line == t.accent;
            if (k) CHECK(alone, "%06X: in the dark one line is enough", chosen & 0xFFFFFF);
            if (!alone) {
                CHECK(contrast(t.accent_line, t.accent) >= 3, "%06X, %s: the line in it has %.2f", chosen & 0xFFFFFF, in, contrast(t.accent_line, t.accent));
                CHECK(contrast(t.text, t.accent) >= 3, "%06X, %s: the ink of the ring in it has %.2f", chosen & 0xFFFFFF, in, contrast(t.text, t.accent));
            }
            const Color grounds[] = {t.ink, t.desk, t.sheet, t.raised}, washes[] = {0, t.hover, t.select, t.press};
            for (int g = 0; g < COUNT(grounds); g++) {
                for (int w = 0; w < COUNT(washes); w++) {
                    double c = contrast(t.accent_line, over(grounds[g], washes[w]));
                    CHECK(c >= 3, "%06X, %s: its line on ground %d, wash %d has %.2f", chosen & 0xFFFFFF, in, g, w, c);
                }
                Color soft = over(grounds[g], t.accent_soft), find = over(grounds[g], t.find);
                CHECK(contrast(t.text, soft) >= 4.5, "%06X, %s: words on its wash, ground %d: %.2f", chosen & 0xFFFFFF, in, g, contrast(t.text, soft));
                CHECK(contrast(t.text, find) >= 4.5, "%06X, %s: a word that was found, ground %d: %.2f", chosen & 0xFFFFFF, in, g, contrast(t.text, find));
            }
        }
    }
    for (int k = 0; k < 2; k++) {
        const Theme *t = ui_theme(k);
        CHECK(t->accent == 0xFFFFCB2E && t->on_accent == 0xFF17202C && t->accent_line == (k ? 0xFFFFCB2E : 0xFF8A5A12), "yellow: %08X %08X", t->accent, t->accent_line);
        printf("yellow, %s: wash %08X, found %08X\n", k ? "dark" : "light", t->accent_soft, t->find);
    }
    // A star is yellow whatever the accent; slate is bright enough in the dark not to look switched off (422)
    Theme slate = ui_theme_with(true, 0xFF50677F), paper = ui_theme_with(false, 0xFF50677F);
    CHECK(slate.star == 0xFFFFCB2E && paper.star == 0xFFFFCB2E && paper.star_line == 0xFF8A5A12, "the star: %08X %08X", slate.star, paper.star);
    CHECK(contrast(slate.accent, slate.sheet) >= 7 && paper.accent == 0xFF50677F, "slate: %08X %08X", slate.accent, paper.accent);
    // Lines grow with the text (418): a height for the normal size does, one that has grown stays, and at 100 % nothing changes
    TextStyle st = {.size = 13, .weight = 400, .family = FAM_UI, .grown = 1}, big = {.size = 19.5f, .weight = 400, .family = FAM_UI, .grown = 1.5f};
    Rect wide = {0, 0, 1000, 0};
    CHECK(dl_paragraph(NULL, st, wide, 19, 0, 0, "a\nb", -1) == 38 && dl_paragraph(NULL, big, wide, 19, 0, 0, "a\nb", -1) == 54 && dl_paragraph(NULL, big, wide, 29, 0, 0, "a\nb", -1) == 58,
          "%.0f %.0f %.0f", dl_paragraph(NULL, st, wide, 19, 0, 0, "a\nb", -1), dl_paragraph(NULL, big, wide, 19, 0, 0, "a\nb", -1), dl_paragraph(NULL, big, wide, 29, 0, 0, "a\nb", -1));
    ui_set_accent(0xFF2C5F93);
    CHECK(ui_theme(false)->accent == 0xFF2C5F93 && ui_theme(true)->accent != 0xFFFFCB2E, "chosen for both");
    ui_set_accent(0);
    CHECK(ui_theme(true)->accent == 0xFFFFCB2E, "and yellow again");
}

// ── Pressing ────────────────────────────────────────────────────
static struct { int row, inner, dbl, right, middle, drops; float dx; bool row_hover, inner_hover, held; } p;
static void press_view(void) {
    Hit h = ui_hit(ui, ID("row"), rect(20, 20, 300, 40));
    p.row += h.clicked; p.dbl += h.double_clicked; p.right += h.right_clicked; p.middle += h.middle_clicked; p.drops += h.dropped;
    if (h.dragging || h.dropped) p.dx = h.drag_dx;
    p.row_hover = h.hover;
    p.held = h.held;
    p.inner_hover = ui_hover(ui, ID("inner"), rect(280, 25, 30, 30));
    if (ui_button(ui, ID("inner"), rect(280, 25, 30, 30), IC_CLOSE, NULL, BTN_QUIET)) p.inner++;
}
static void test_press(void) {
    open_view(press_view, 400, 200, 1);
    click(100, 40);
    CHECK(p.row == 1 && !p.inner, "row %d inner %d", p.row, p.inner);
    move(295, 40);
    CHECK(p.row_hover && p.inner_hover, "a button in a row: both are hovered");
    click(295, 40);
    CHECK(p.row == 1 && p.inner == 1, "only the topmost is clicked: row %d inner %d", p.row, p.inner);
    move(100, 40); press(BTN_LEFT, 1);
    CHECK(p.held && p.row == 1, "nothing happens on the press");
    move(100, 150); release(BTN_LEFT, 1);
    CHECK(p.row == 1, "let go elsewhere is no click");
    move(100, 40); press(BTN_LEFT, 1); move(102, 41); release(BTN_LEFT, 1);
    CHECK(p.row == 2, "a small slip is a click");
    p.drops = 0;
    press(BTN_LEFT, 1); move(140, 41);
    CHECK(p.dx > 37 && p.dx < 39, "dragged by %.1f", p.dx);
    release(BTN_LEFT, 1);
    CHECK(p.row == 2 && p.drops == 1, "a drag is no click");
    press(BTN_LEFT, 1); release(BTN_LEFT, 1); press(BTN_LEFT, 2); release(BTN_LEFT, 2);
    CHECK(p.dbl == 1 && p.row == 4, "double click: %d, clicks %d", p.dbl, p.row);
    press(BTN_RIGHT, 1); release(BTN_RIGHT, 1); press(BTN_MIDDLE, 1); release(BTN_MIDDLE, 1);
    CHECK(p.right == 1 && p.middle == 1 && p.row == 4, "right %d middle %d", p.right, p.middle);
    move(100, 40); press(BTN_LEFT, 1);
    ev((Event){.type = EV_BUTTON, .button = BTN_LEFT, .x = -10000, .y = -10000, .clicks = 1}); step(1 / 60.0);
    CHECK(p.row == 4 && !ui->s->active, "a press the compositor took away is no click: %d", p.row);
    move(100, 40);
    // A whole click between two frames is not lost
    ev((Event){.type = EV_BUTTON, .button = BTN_LEFT, .down = true, .clicks = 1});
    ev((Event){.type = EV_BUTTON, .button = BTN_LEFT, .clicks = 1});
    settle(1);
    CHECK(p.row == 5, "a click faster than a frame: %d", p.row);
}

// ── Focus and keys ──────────────────────────────────────────────
static int hits[3], go, slash, help, undo, plain_i;
static Buf words;
static void focus_view(void) {
    if (ui_shortcut(ui, "g i")) go++;
    if (ui_shortcut(ui, "i")) plain_i++;
    if (ui_shortcut(ui, "/")) { slash++; ui_focus(ui, ID("field")); }
    if (ui_shortcut(ui, "?")) help++;
    if (ui_shortcut(ui, "ctrl+z")) undo++;
    for (int i = 0; i < 3; i++) if (ui_button(ui, ID("b%d", i), rect(20 + 100 * (float)i, 20, 90, 32), 0, "Button", 0)) hits[i]++;
    ui_field(ui, ID("field"), rect(20, 70, 200, 32), &words, (FieldOpt){.placeholder = "Search"});
}
static void test_focus(void) {
    open_view(focus_view, 400, 200, 1);
    key(KEY_TAB, 0);
    CHECK(ui_focus_visible(ui, ID("b0")), "Tab goes to the first");
    key(KEY_TAB, 0);
    key(KEY_SPACE, 0);
    key(KEY_ENTER, 0);
    CHECK(hits[1] == 2, "Space and Enter press it: %d", hits[1]);
    key(KEY_TAB, MOD_SHIFT);
    CHECK(ui_has_focus(ui, ID("b0")), "Shift+Tab goes back");
    click(265, 35);
    CHECK(hits[2] == 1 && !ui->s->focus_vis, "no ring after the mouse");
    key(KEY_SPACE, 0);
    CHECK(hits[0] == 0 && hits[2] == 1, "and Space does not press what has no ring");
    key(KEY_TAB, 0);
    CHECK(ui_focus_visible(ui, ID("b2")), "Tab begins where the mouse was");
    key(KEY_TAB, 0);
    CHECK(ui_has_focus(ui, ID("field")) && ui_typing(ui), "the field");
    type("gi?z");
    CHECK(str_eq(words.p, "gi?z") && !go && !help, "typed %s", words.p);
    key('z', MOD_CTRL);
    CHECK(undo == 1, "Ctrl still works while typing");
    key(KEY_BACKSPACE, 0);
    CHECK(str_eq(words.p, "gi?"), "backspace: %s", words.p);
    key(KEY_TAB, 0);
    CHECK(ui_has_focus(ui, ID("b0")), "and round again");
    click(350, 180);
    CHECK(!ui->s->focus, "a press on nothing takes the focus away");

    type("g");
    step(.3);
    type("i");
    CHECK(go == 1 && !plain_i, "g i: %d, i alone %d", go, plain_i);
    type("g");
    step(1.5);
    type("i");
    CHECK(go == 1 && plain_i == 1, "too slow: %d %d", go, plain_i);
    type("gxi");
    CHECK(go == 1 && plain_i == 2, "broken off: %d %d", go, plain_i);
    type("gi");
    CHECK(go == 2, "fast: %d", go);
    ev((Event){.type = EV_KEY, .key = '/', .mods = MOD_SHIFT, .down = true});
    ev((Event){.type = EV_TEXT, .text = "?"});
    step(.02); step(.02);
    CHECK(help == 1 && !slash, "? by its key: %d %d", help, slash);
    ev((Event){.type = EV_KEY, .key = 0xDF, .mods = MOD_SHIFT, .down = true}); // where a German keyboard has it
    ev((Event){.type = EV_TEXT, .text = "?"});
    step(.02); step(.02);
    CHECK(help == 2, "? by its text: %d", help);
    words.n = 0;
    type("/");
    CHECK(slash == 1 && ui_has_focus(ui, ID("field")) && !words.n, "the slash itself is not typed: %s", words.p);
    type("a");
    CHECK(words.n == 1, "but what follows is");
    // A button leaves the text field its focus
    click(65, 35);
    CHECK(hits[0] == 1 && ui_has_focus(ui, ID("field")), "a button does not take the focus from the text");
}

// ── Menus ───────────────────────────────────────────────────────
static int got, under;
static bool filter;
static const MenuItem items[] = {
    {.label = "Reply", .icon = IC_REPLY, .id = 1, .shortcut = "r"}, {.label = "Forward", .icon = IC_FORWARD, .id = 2, .shortcut = "f"}, {0},
    {.label = "Move to", .icon = IC_FOLDER, .submenu = 7, .submenu_n = 3},
    {.label = "Print", .icon = IC_PRINT, .id = 4, .disabled = true}, {.label = "Mute", .icon = IC_MUTE, .id = 5, .checked = true},
    {.label = "Delete", .icon = IC_TRASH, .id = 6, .danger = true, .shortcut = "shift+delete"},
    {.label = "Projects", .id = 11}, {.label = "Receipts", .id = 12}, {.label = "ფოსტა", .id = 13},
};
static void menu_view(void) {
    if (ui_hit(ui, ID("under"), rect(0, 0, ui->w, ui->h)).clicked) under++;
    if (ui_button(ui, ID("open"), rect(20, 20, 90, 32), 0, "Open", 0)) ui_menu_open_rect(ui, ID("menu"), rect(20, 20, 90, 32));
    if (ui_shortcut(ui, "m")) ui_menu_open(ui, ID("menu"), 390, 290);
    int g = ui_menu(ui, ID("menu"), items, 7, filter);
    if (g) got = g;
}
static bool menu_open(void) { return ui_menu_is_open(ui, ID("menu")); }
static void test_menu(void) {
    open_view(menu_view, 400, 300, 1);
    click(60, 36);
    CHECK(menu_open(), "a click opens it");
    settle(1);
    Rect r = ui->s->ov.v[0]->r;
    CHECK(ui_near(r.y, 56) && ui_near(r.x, 20), "under its button: %.0f %.0f", r.x, r.y);
    key(KEY_DOWN, 0); key(KEY_DOWN, 0); key(KEY_ENTER, 0);
    CHECK(got == 2 && !menu_open(), "by keyboard: %d", got);
    click(60, 36);
    key(KEY_DOWN, 0); key(KEY_UP, 0); // wraps to the end
    key(KEY_UP, 0); key(KEY_UP, 0); // Mute, past Print, to Move to
    key(KEY_RIGHT, 0);
    CHECK(ui->s->menu.depth == 1, "right opens the submenu");
    key(KEY_DOWN, 0); key(KEY_ENTER, 0);
    CHECK(got == 12, "in the submenu: %d", got);
    click(60, 36);
    type("mu");
    key(KEY_ENTER, 0);
    CHECK(got == 5, "typing jumps to an item: %d", got);
    // Esc goes back one level at a time
    click(60, 36);
    type("mo"); key(KEY_RIGHT, 0); key(KEY_ESC, 0);
    CHECK(menu_open() && ui->s->menu.depth == 0, "Esc closes the submenu first");
    key(KEY_ESC, 0);
    CHECK(!menu_open(), "then the menu");
    // Nothing beneath reacts, and the click outside is spent on closing
    click(60, 36);
    int before = under;
    click(350, 280);
    CHECK(!menu_open() && under == before, "closing must not click through: %d", under - before);
    click(350, 280);
    CHECK(under == before + 1, "the next one does");
    click(60, 36);
    click(60, 36);
    CHECK(!menu_open(), "its button closes it again");
    // The mouse: on to the submenu by the diagonal, over its neighbours
    click(60, 36);
    settle(1);
    Rect a, b;
    CHECK(ui_access_find(ui, "Move to", "menuitem", &a), "item");
    move(a.x + 60, a.y + 10);
    step(.2); step(.02);
    CHECK(ui->s->menu.depth == 1 && ui_access_find(ui, "ფოსტა", "menuitem", &b), "it opens after a moment");
    for (int i = 1; i <= 10; i++) {
        float f = (float)i / 10;
        ev((Event){.type = EV_MOTION, .x = a.x + 60 + (b.x + 20 - a.x - 60) * f, .y = a.y + 10 + (b.y + 14 - a.y - 10) * f});
        step(.02);
        CHECK(ui->s->menu.depth == 1, "the submenu stays while the pointer is on its way (%d)", i);
    }
    press(BTN_LEFT, 1); release(BTN_LEFT, 1);
    CHECK(got == 13, "chosen there: %d", got);
    click(60, 36);
    settle(1);
    move(a.x + 60, a.y + 10); step(.2); step(.02);
    CHECK(ui_access_find(ui, "Mute", "menuitem", &b), "item");
    move(b.x + 40, b.y + 10); step(.02);
    CHECK(ui->s->menu.depth == 0, "straight down closes the submenu");
    CHECK(ui_access_find(ui, "Print", "menuitem", &b), "item");
    got = 0;
    click(b.x + 40, b.y + 10);
    CHECK(menu_open() && !got, "what is disabled cannot be chosen");
    key(KEY_ESC, 0);
    // In the corner it opens to the other side
    type("m");
    settle(1);
    CHECK(menu_open(), "by shortcut");
    r = ui->s->ov.v[0]->r;
    CHECK(r.x + r.w <= 392 && r.y + r.h <= 292 && r.x > 0 && r.y > 0, "flipped at the edge: %.0f %.0f %.0f %.0f", r.x, r.y, r.w, r.h);
    key(KEY_ESC, 0);
    // Filter
    filter = true;
    click(60, 36);
    type("rec");
    CHECK(there("Receipts") && !there("Reply"), "the filter also finds what is in a submenu");
    key(KEY_ENTER, 0);
    CHECK(got == 12, "filtered: %d", got);
    click(60, 36);
    type("zzz"); key(KEY_ENTER, 0);
    CHECK(menu_open(), "nothing to choose");
    key(KEY_ESC, 0);
    CHECK(menu_open() && there("Reply"), "Esc empties the filter first");
    key(KEY_ESC, 0);
    CHECK(!menu_open(), "and then closes");
    filter = false;
}
static MenuItem many[200];
static char many_names[200][16];
static void tall_view(void) {
    if (ui_shortcut(ui, "m")) ui_menu_open(ui, ID("tall"), 50, 50);
    int g = ui_menu(ui, ID("tall"), many, 200, false);
    if (g) got = g;
}
static void test_tall_menu(void) {
    for (int i = 0; i < 200; i++) {
        snprintf(many_names[i], sizeof many_names[i], "Item %d", i + 1);
        many[i] = (MenuItem){.label = many_names[i], .id = i + 1};
    }
    open_view(tall_view, 300, 300, 1);
    type("m");
    settle(1);
    Rect r = ui->s->ov.v[0]->r;
    CHECK(r.y >= 7.9f && r.y + r.h <= 292.1f, "stays in the window: %.0f + %.0f", r.y, r.h);
    key(KEY_END, 0);
    CHECK(there("Item 200"), "scrolled to the last");
    key(KEY_ENTER, 0);
    CHECK(got == 200, "last: %d", got);
    type("m");
    move(r.x + 40, r.y + r.h / 2);
    wheel(900, false, false);
    step(.02);
    CHECK(!there("Item 1") || ui->s->menu.lv[0].scroll > 800, "the wheel scrolls it: %.0f", ui->s->menu.lv[0].scroll);
    key(KEY_ESC, 0);
}

// ── Dialogs ─────────────────────────────────────────────────────
static bool dialog, asking;
static int answer, behind, esc_view;
static Buf name;
static void modal_view(void) {
    if (ui_button(ui, ID("behind"), rect(20, 20, 90, 32), 0, "Behind", 0)) { behind++; dialog = true; }
    if (ui_key(ui, KEY_ESC, 0)) esc_view++;
    if (ui_shortcut(ui, "q")) asking = true;
    Rect b;
    if (ui_modal_begin(ui, ID("dialog"), &dialog, 300, 200, &b)) {
        ui_field(ui, ID("name"), rect(b.x + 24, b.y + 24, 200, 32), &name, (FieldOpt){.placeholder = "Name"});
        if (ui_button(ui, ID("close"), rect(b.x + 24, b.y + 100, 90, 32), 0, "Close", 0)) dialog = false;
        if (ui_button(ui, ID("ask"), rect(b.x + 124, b.y + 100, 90, 32), 0, "Ask", 0)) asking = true;
        ui_modal_end(ui);
    }
    int a = ui_confirm(ui, ID("sure"), &asking, "Delete for good?", "These 3 messages cannot be brought back.", "Delete", true);
    if (a) answer = a;
}
static void test_modal(void) {
    open_view(modal_view, 600, 400, 1);
    key(KEY_TAB, 0); key(KEY_ENTER, 0);
    settle(1);
    CHECK(dialog && ui_has_focus(ui, ID("name")), "the first field has the focus");
    type("Nino");
    CHECK(str_eq(name.p, "Nino"), "typed %s", name.p);
    for (int i = 0; i < 7; i++) {
        key(KEY_TAB, 0);
        CHECK(!ui_has_focus(ui, ID("behind")), "Tab stays inside");
    }
    int n = behind;
    move(60, 36);
    CHECK(!ui->s->has_top && ui->s->hot_layer == LAYER_NONE, "nothing behind it is hovered");
    ui_focus(ui, ID("ask"));
    ui->s->focus_vis = true;
    key(KEY_ENTER, 0);
    CHECK(asking, "a dialog over the dialog");
    settle(1);
    key(KEY_ESC, 0);
    CHECK(!asking && dialog && answer == 2, "Esc closes the upper one only: %d", answer);
    CHECK(ui_has_focus(ui, ID("ask")), "the focus goes back in the first");
    key(KEY_ESC, 0);
    CHECK(!dialog && !esc_view, "then the other; the view never saw Esc");
    CHECK(ui_focus_visible(ui, ID("behind")), "and back to where it was");
    key(KEY_ESC, 0);
    CHECK(esc_view == 1, "now it does");
    dialog = true;
    settle(1);
    click(60, 36);
    CHECK(!dialog && behind == n, "a click outside closes it and does nothing else");
    answer = 0;
    type("q");
    settle(1);
    key(KEY_ENTER, 0);
    CHECK(answer == 2, "Enter does not delete for good: %d", answer);
    type("q");
    settle(1);
    click_name("Delete");
    CHECK(answer == 1, "a click does: %d", answer);
}

// A dialog that asks before it closes
static bool wary, sure, unsaved;
static void wary_view(void) {
    Rect b;
    if (!wary) return;
    if (ui_modal_begin(ui, ID("wary"), &wary, 300, 200, &b)) {
        ui_button(ui, ID("w"), rect(b.x + 20, b.y + 20, 80, 32), 0, "Words", 0);
        ui_modal_end(ui);
    }
    if (!wary && unsaved) wary = sure = true;
    if (ui_confirm(ui, ID("sure"), &sure, "Leave without saving?", "", "Leave", false) == 1) wary = false;
}
static void test_wary(void) {
    open_view(wary_view, 500, 400, 1);
    for (int way = 0; way < 2; way++) {
        wary = unsaved = true;
        ui_repaint(ui); settle(1);
        double since = ui_ov_find(ui, ID("wary"))->since;
        if (way) { move(5, 5); press(BTN_LEFT, 1); }
        else { ev((Event){.type = EV_KEY, .key = KEY_ESC, .down = true}); step(1 / 60.0); }
        for (int i = 0; i < 4; i++) {
            const Overlay *o = ui_ov_find(ui, ID("wary")), *q = ui_ov_find(ui, ID("sure"));
            CHECK(o && o->since == since && q && ui_ov_top(ui) == q, "it stays as it is, the question over it");
            step(1 / 60.0);
        }
        if (way) release(BTN_LEFT, 1);
        settle(1);
        click_name("Cancel"); settle(1);
        CHECK(wary && ui_ov_top(ui) == ui_ov_find(ui, ID("wary")), "back to the dialog");
        unsaved = false;
        key(KEY_ESC, 0); settle(1);
        CHECK(!wary && !ui->s->ov.n, "nothing to ask: gone");
    }
}
// A dialog opened while a popup with a field is there: the popup goes, the keyboard is the dialog's, and in the end it is back
static bool above, above_esc;
static Buf pick_text;
static void above_view(void) {
    Rect b;
    ui_field(ui, ID("below"), rect(10, 10, 200, 32), &name, (FieldOpt){.placeholder = "Below"});
    if (ui_popup_begin(ui, ID("picker"), 200, 60, &b)) {
        ui_field(ui, ID("pick"), rect(b.x + 10, b.y + 10, 180, 32), &pick_text, (FieldOpt){.placeholder = "Pick"});
        ui_popup_end(ui);
    }
    if (ui_modal_begin(ui, ID("above"), &above, 300, 200, &b)) {
        ui_button(ui, ID("a"), rect(b.x + 20, b.y + 20, 80, 32), 0, "Above", 0);
        if (!ui_typing(ui) && ui_shortcut(ui, "x")) above_esc = true;
        ui_modal_end(ui);
    }
}
static void test_above(void) {
    open_view(above_view, 500, 400, 1);
    ui_focus(ui, ID("below")); step(.02);
    ui_popup_open(ui, ID("picker"), rect(300, 200, 80, 30)); step(.02);
    ui_focus(ui, ID("pick")); step(.02);
    CHECK(ui_has_focus(ui, ID("pick")), "in the picker");
    above = true, above_esc = false; ui_repaint(ui); settle(1);
    CHECK(!ui_popup_is_open(ui, ID("picker")) && !ui_typing(ui), "the dialog has the keyboard");
    key('x', 0);
    CHECK(above_esc, "and hears its keys");
    key(KEY_ESC, 0); settle(1);
    CHECK(!above && ui_has_focus(ui, ID("below")), "back where it all began");
}
// Esc in a field that stands in a popup: that closes, unless the view has its own use for it
static bool steps_back;
static int escs;
static void in_popup_view(void) {
    Rect b;
    if (!ui_popup_begin(ui, ID("small"), 220, 56, &b)) return;
    if (ui_field(ui, ID("in small"), rect(b.x + 12, b.y + 12, 196, 32), &pick_text, (FieldOpt){.placeholder = "In it"}) & FIELD_ESC) {
        escs++;
        if (steps_back) ui_capture_escape(ui), steps_back = false;
    }
    ui_popup_end(ui);
}
static void test_in_popup(void) {
    open_view(in_popup_view, 500, 400, 1);
    ui_popup_open(ui, ID("small"), rect(100, 100, 80, 30)); step(.02);
    ui_focus(ui, ID("in small")); step(.02);
    steps_back = true;
    key(KEY_ESC, 0);
    CHECK(escs == 1 && ui_popup_is_open(ui, ID("small")), "a step back, and it stays");
    key(KEY_ESC, 0);
    CHECK(escs == 2 && !ui_popup_is_open(ui, ID("small")), "and then it closes by itself");
}
// A message keeps away from what is open at the bottom: above it, or beside it where it is too high
static Rect low;
static void low_view(void) {
    Rect b;
    if (!ui_popup_begin(ui, ID("low"), low.w, low.h, &b)) return;
    ui_button(ui, ID("low button"), rect(b.x + 12, b.y + b.h - 44, 80, 32), 0, "Low", 0);
    ui_popup_end(ui);
}
static void test_toast_place(void) {
    static const struct { float w, h; const char *where; } at[] = {{260, 120, "above"}, {200, 370, "beside"}};
    for (int i = 0; i < COUNT(at); i++) {
        Rect t, home, pop;
        low = rect(0, 0, at[i].w, at[i].h);
        open_view(low_view, 700, 400, 1);
        ui_toast(ui, "A message", "Undo", NULL, NULL);
        settle(1);
        CHECK(ui_access_find(ui, "A message", NULL, &home) && home.y > 330, "at the foot: %.0f", home.y);
        ui_popup_open(ui, ID("low"), rect(300, 380, 60, 10));
        step(.02); settle(1);
        ui_access_find(ui, "A message", NULL, &t);
        pop = ui_ov_find(ui, ID("low"))->r;
        CHECK(t.x + t.w <= pop.x || t.x >= pop.x + pop.w || t.y + t.h <= pop.y, "%s it: %.0f,%.0f %.0fx%.0f and %.0f,%.0f %.0fx%.0f", at[i].where, t.x, t.y, t.w, t.h, pop.x, pop.y, pop.w, pop.h);
        CHECK(i ? t.y == home.y && t.x != home.x : t.y < home.y && t.x == home.x, "%s, and no further than needed: %.0f,%.0f", at[i].where, t.x, t.y);
        CHECK(t.x >= 0 && t.y >= 0 && t.x + t.w <= 700, "in the window");
        ui_popup_close(ui, ID("low"));
        step(.02); settle(1);
        ui_access_find(ui, "A message", NULL, &t);
        CHECK(t.x == home.x && t.y == home.y, "and back");
    }
}
// What became of one whose number was kept: others push it out before it was seen, or it stands for its time (sixth look at sharing, 7)
static void test_toast_fate(void) {
    low = rect(0, 0, 10, 10);
    open_view(low_view, 700, 400, 1);
    ui_toasts_clear(ui);
    const u64 lost = ui_toast_kept(ui, "Somebody shares something");
    for (int i = 0; i < 3; i++) { char t[20]; snprintf(t, sizeof t, "Report %d", i); ui_toast(ui, t, NULL, NULL, NULL); }
    step(.02);
    CHECK(ui_toast_fate(ui, lost) == TOAST_LOST, "pushed out: %d", ui_toast_fate(ui, lost));
    ui_toasts_clear(ui);
    const u64 no = ui_toast_kept(ui, "Somebody shares something else");
    for (int i = 0; i < 20; i++) step(.1);
    CHECK(ui_toast_fate(ui, no) == TOAST_WAITS, "after two seconds it still stands: %d", ui_toast_fate(ui, no));
    for (int i = 0; i < 80; i++) step(.1);
    CHECK(ui_toast_fate(ui, no) == TOAST_STOOD, "and after ten it has stood: %d", ui_toast_fate(ui, no));
    ui_toasts_clear(ui);
}
// A menu lies over it, and it keeps its place (462)
static bool menu_shown;
static int chosen_item;
static void menu_under_view(void) {
    static const MenuItem five[] = {{.label = "One", .id = 1}, {.label = "Two", .id = 2}, {.label = "Three", .id = 3}, {.label = "Four", .id = 4}, {.label = "Five", .id = 5}};
    if (menu_shown && !ui_menu_is_open(ui, ID("over"))) ui_menu_open(ui, ID("over"), 330, 230);
    menu_shown = false;
    chosen_item = ui_menu(ui, ID("over"), five, COUNT(five), false) ? 1 : chosen_item;
}
static void test_toast_menu(void) {
    Rect home, t;
    chosen_item = 0;
    open_view(menu_under_view, 700, 400, 1);
    ui_toast(ui, "A message", "Undo", NULL, NULL);
    settle(1);
    ui_access_find(ui, "A message", NULL, &home);
    menu_shown = true; step(.02);
    for (int i = 0; i < 30; i++) { step(1 / 60.0); ui_access_find(ui, "A message", NULL, &t); CHECK(t.x == home.x && t.y == home.y, "it stays: %.0f, %.0f", home.y, t.y); }
    const Rect m = ui_ov_find(ui, ID("over"))->r;
    CHECK(m.x < home.x + home.w && m.x + m.w > home.x && m.y + m.h > home.y, "they meet: %.0f,%.0f %.0fx%.0f and %.0f,%.0f", m.x, m.y, m.w, m.h, home.x, home.y);
    Rect item;
    CHECK(ui_access_find(ui, "Five", NULL, &item) && item.y + item.h / 2 > home.y, "an item over the message: %.0f", item.y);
    move(item.x + item.w / 2, item.y + item.h / 2); step(.02);
    click(item.x + item.w / 2, item.y + item.h / 2); settle(.5);
    CHECK(chosen_item == 1, "the menu has the hand, not what lies under it");
}
// Nor does it ever lie on a button that acts (420), but it does not run after the pointer or away from one that only changes
static struct { float w, h; bool send, dialog, many, row, off, under, scroll; } foot;
static void foot_view(void) {
    const float y = foot.h - 48;
    if (foot.send) ui_button(ui, ID("send"), rect(20, y, 90, 32), 0, "Send", BTN_PRIMARY | (foot.off ? BTN_DISABLED : 0)), ui_icon_button(ui, ID("clip"), rect(120, y, 32, 32), IC_ATTACH, "Attach", 0);
    for (int i = 0; foot.many && i < 60; i++) ui_button(ui, ID("m%d", i), rect((float)(i % 6) * foot.w / 6, (float)(i / 6) * 44, foot.w / 6 - 8, 40), 0, "Many", 0);
    if (foot.under) ui_access(ui, ID("under"), rect(0, y - 20, foot.w, 60), "listitem", "A list beneath", NULL);
    if (foot.scroll) {
        Scroll sc = ui_scroll_begin(ui, ID("pane"), rect(0, 0, foot.w, foot.h), 3000);
        for (int i = 0; i < 60; i++) ui_button(ui, ID("s%d", i), rect(20, (float)i * 90 - *sc.offset, foot.w - 40, 32), 0, "Row button", 0);
        ui_scroll_end(ui, &sc);
    }
    if (foot.row) { // the buttons of a row under the pointer
        ui_access(ui, ID("row"), rect(0, y - 20, foot.w, 60), "listitem", "Row", NULL);
        ui_icon_button(ui, ID("quick"), rect(foot.w / 2 - 14, y, 28, 28), IC_ATTACH, "Quick", BTN_QUIET | BTN_SMALL | BTN_PASSING);
    }
    static bool open = true;
    Rect b;
    if (foot.dialog && ui_modal_begin(ui, ID("dialog"), &open, foot.w - 32, foot.h - 32, &b)) {
        ui_button(ui, ID("yes"), rect(b.x + b.w - 110, b.y + b.h - 52, 90, 32), 0, "Delete", BTN_PRIMARY);
        ui_button(ui, ID("no"), rect(b.x + b.w - 210, b.y + b.h - 52, 90, 32), 0, "Cancel", 0);
        ui_modal_end(ui);
    }
}
static Rect message(void) {
    Rect t = {0};
    step(.02); settle(1);
    CHECK(ui_access_find(ui, "Threw the letter away", NULL, &t), "it shows");
    return t;
}
static bool clear_of(Rect t, const char *which) {
    Rect b;
    return ui_access_find(ui, which, "button", &b) && (t.x + t.w <= b.x || t.x >= b.x + b.w || t.y + t.h <= b.y || t.y >= b.y + b.h);
}
static void test_toast_buttons(void) {
    static const struct { float w, h, text; } at[] = {{420, 800, 1}, {380, 480, 1.4f}, {1280, 800, 1}, {700, 500, 1.6f}};
    for (int i = 0; i < COUNT(at); i++) {
        foot = (typeof(foot)){at[i].w, at[i].h, .send = true, .under = true}; // Send lies over a list that is still drawn
        open_view(foot_view, (int)at[i].w, (int)at[i].h, 1);
        ui->text_scale = at[i].text;
        ui_toast(ui, "Threw the letter away", "Undo", NULL, NULL);
        Rect t = message(), send;
        CHECK(clear_of(t, "Send") && clear_of(t, "Attach"), "%gx%g: Send can be pressed: %.0f,%.0f %.0fx%.0f", (double)at[i].w, (double)at[i].h, t.x, t.y, t.w, t.h);
        ui_access_find(ui, "Send", "button", &send);
        CHECK(t.y + t.h > send.y - 30 && t.y >= 0 && t.x >= 0 && t.x + t.w <= at[i].w, "and it stands close above, in the window: %.0f", t.y);
        const float y = t.y;
        foot.off = true; t = message();
        CHECK(t.y == y, "a button that changes does not make it jump: %.0f, %.0f", y, t.y);
        foot.dialog = true, foot.off = false; t = message();
        CHECK(clear_of(t, "Delete") && clear_of(t, "Cancel"), "nor on the buttons of a dialog: %.0f,%.0f %.0fx%.0f", t.x, t.y, t.w, t.h);
        foot.dialog = foot.send = false; t = message();
        CHECK(t.y + t.h > at[i].h - 30, "home again when nothing is there: %.0f", t.y);
        const float home = t.y;
        foot.row = true; t = message();
        CHECK(t.y == home, "the buttons of a row under it do not move it: %.0f", t.y);
        foot.row = false, foot.scroll = true; // between two rows of what scrolls; it does not hop along
        step(.02); step(.4); settle(1); // it has come to rest
        t = message();
        int n, met = 0;
        const AccessNode *all = ui_access_nodes(ui, &n);
        for (int k = 0; k < n; k++) met += str_eq(all[k].name, "Row button") && t.y < all[k].r.y + all[k].r.h && t.y + t.h > all[k].r.y;
        CHECK(!met, "in a gap of what scrolls: %d", met);
        *ui_scroll_offset(ui, ID("pane")) += 45;
        step(.02);
        Rect now;
        ui_access_find(ui, "Threw the letter away", NULL, &now);
        CHECK(now.y == t.y, "while it scrolls it stays: %.0f, %.0f", t.y, now.y);
        foot.scroll = false, foot.row = true;
        foot.many = true; t = message();
        CHECK(t.w > 0 && t.y >= 0 && t.y + t.h <= at[i].h, "buttons everywhere: it still shows");
        ui->text_scale = 1;
    }
    // The pointer is on Undo, and a button comes up under it: it stays where the hand is
    foot = (typeof(foot)){420, 800};
    open_view(foot_view, 420, 800, 1);
    ui_toast(ui, "Threw the letter away", "Undo", NULL, NULL);
    const Rect t = message();
    move(t.x + t.w - 30, t.y + 20);
    step(.02);
    foot.send = true;
    CHECK(message().y == t.y, "it stays under the hand");
}
static int pressed_undo[4];
static void on_pressed(void *user) { ++*(int *)user; }
static void stand(const char *of, Rect *r) { // the button Undo of this message
    Rect t = {0};
    int n;
    const AccessNode *v = ui_access_nodes(ui, &n);
    ui_access_find(ui, of, "alert", &t);
    *r = (Rect){0};
    for (int i = 0; i < n; i++) if (str_eq(v[i].name, "Undo") && v[i].r.y >= t.y && v[i].r.y < t.y + t.h && t.w > 0) *r = v[i].r;
}
static void press_at(Rect r) { move(r.x + r.w / 2, r.y + r.h / 2); press(BTN_LEFT, 1); step(.03); release(BTN_LEFT, 1); step(.02); }
// A message goes to another place while the pointer is on its way to its button (1212): the press means that button, and nothing else
static void test_toast_aimed(void) {
    Rect was, is;
    for (int late = 0; late < 2; late++) {
        foot = (typeof(foot)){420, 800, .scroll = true};
        open_view(foot_view, 420, 800, 1);
        memset(pressed_undo, 0, sizeof pressed_undo);
        move(5, 5);
        ui_toast(ui, "Not sent yet", "Undo", on_pressed, &pressed_undo[0]);
        step(.02); step(.4); settle(1);
        stand("Not sent yet", &was);
        *ui_scroll_offset(ui, ID("pane")) += 23; // it stands over the buttons of rows now, and goes as soon as they have come to rest
        for (int i = 0; i < 60; i++) { step(.02); stand("Not sent yet", &is); if (!ui_near(is.y, was.y)) break; }
        CHECK(was.w > 0 && !ui_near(is.y, was.y), "it has gone to another place: %.0f, %.0f", was.y, is.y);
        if (late) step(.6);
        press_at(was);
        CHECK(pressed_undo[0] == !late, late ? "long after it a press there means what stands there" : "pressed where it stood a moment ago: %d", pressed_undo[0]);
        settle(8);
    }
    // Nothing that stands there moves because another one comes or goes: what is pressed is what stands there
    foot = (typeof(foot)){420, 800};
    open_view(foot_view, 420, 800, 1);
    memset(pressed_undo, 0, sizeof pressed_undo);
    move(5, 5);
    ui_toast_for(ui, "First", "Undo", 4, on_pressed, &pressed_undo[0]); settle(1);
    stand("First", &was);
    ui_toast_for(ui, "Second", "Undo", 30, on_pressed, &pressed_undo[1]); step(.02);
    Rect second;
    stand("First", &is), stand("Second", &second);
    CHECK(ui_near(is.y, was.y) && second.y < was.y, "the first one stays, the second stands above it");
    press_at(second);
    CHECK(pressed_undo[1] == 1 && !pressed_undo[0], "and is pressed at once where it stands: %d %d", pressed_undo[0], pressed_undo[1]);
    settle(.5);
    ui_toast_for(ui, "Third", "Undo", 30, on_pressed, &pressed_undo[2]); settle(.5);
    stand("Third", &second);
    for (int i = 0; i < 40; i++) move(5 + (float)(i & 1), 5), step(.1); // the pointer is on its way somewhere
    stand("Third", &is);
    CHECK(!there("First") && ui_near(is.y, second.y), "the lower one goes, and the upper one stays: %.0f, %.0f", second.y, is.y);
    ui_toast(ui, "Fourth", "Undo", on_pressed, &pressed_undo[3]); settle(.5);
    stand("Fourth", &is);
    CHECK(ui_near(is.y, was.y), "the next one takes its place: %.0f, %.0f", was.y, is.y);
    move(5, 6); step(.02);
    press_at(second); settle(1); stand("Fourth", &is); press_at(is);
    CHECK(pressed_undo[2] == 1 && pressed_undo[3] == 1, "each has its own button: %d %d", pressed_undo[2], pressed_undo[3]);
    settle(8);
    move(5, 5);
    ui_toast_for(ui, "First", "Undo", 2, on_pressed, &pressed_undo[0]); settle(.3); stand("First", &was);
    ui_toast_for(ui, "Second", "Undo", 30, on_pressed, &pressed_undo[1]);
    for (int i = 0; i < 40; i++) step(.1);
    stand("Second", &is);
    CHECK(ui_near(is.y, was.y), "when the pointer rests they close up: %.0f, %.0f", was.y, is.y);
    ui_toast_drop(ui, on_pressed); settle(1);
    for (int i = 0; i < 12; i++) { ui_toast_drop(ui, on_pressed); ui_toast(ui, "Archived", "Undo", on_pressed, &pressed_undo[3]); for (int k = 0; k < 15; k++) step(.02); } // one letter after the other, quickly
    stand("Archived", &is);
    CHECK(is.w > 0 && is.y > 800 - 5 * 48, "the stack does not climb up the window: %.0f", is.y);
    ui_toast_drop(ui, on_pressed), settle(8);
    memset(pressed_undo, 0, sizeof pressed_undo);
    // It says something else by now, as "Sent to" when the disk has the letter: it is the same one, and a press on its button counts, also where that has just moved
    for (int way = 0; way < 3; way++) {
        memset(pressed_undo, 0, sizeof pressed_undo);
        move(5, 5);
        ui_toast_for(ui, "On its way", "Undo", 30, on_pressed, &pressed_undo[0]); settle(.5);
        stand("On its way", &was);
        if (way == 1) move(was.x + was.w / 2, was.y + was.h / 2), press(BTN_LEFT, 1), step(.02); // he is pressing it
        CHECK(!ui_toast_reword(ui, "Of another one", 20, on_pressed, &pressed_undo[1]) && ui_toast_reword(ui, "Sent to somebody with a long name, whom everybody knows", 20, on_pressed, &pressed_undo[0]), "only the one that is meant");
        step(.02);
        stand("Sent to somebody with a long name, whom everybody knows", &is);
        CHECK(!there("On its way") && is.w > 0 && !ui_near(is.x, was.x), "it is there in its new words: %.0f, %.0f", was.x, is.x);
        if (way == 1) release(BTN_LEFT, 1), step(.02); else press_at(way ? is : was);
        CHECK(pressed_undo[0] == 1, "way %d: and its button was pressed: %d", way, pressed_undo[0]);
        settle(1);
        CHECK(!ui_toast_reword(ui, "Again", 20, on_pressed, &pressed_undo[0]), "once it is over there is none to change");
        ui_toast_drop(ui, on_pressed), settle(1);
    }
    memset(pressed_undo, 0, sizeof pressed_undo);
    // Under the pointer it stays, whatever comes or goes
    memset(pressed_undo, 0, sizeof pressed_undo);
    move(5, 5);
    ui_toast_for(ui, "Below it soon", "Undo", 30, on_pressed, &pressed_undo[0]); settle(1);
    ui_toast_for(ui, "Goes first", "Undo", 3, on_pressed, &pressed_undo[1]); settle(.5);
    stand("Below it soon", &was);
    move(was.x + was.w / 2, was.y + was.h / 2); step(.02);
    ui_toast(ui, "Comes now", "Undo", on_pressed, &pressed_undo[2]); step(.02); settle(.5);
    stand("Below it soon", &is);
    CHECK(ui_near(is.y, was.y), "one comes: %.0f, %.0f", was.y, is.y);
    for (int i = 0; i < 40; i++) step(.1);
    stand("Below it soon", &is);
    CHECK(!there("Goes first") && ui_near(is.y, was.y), "one goes: %.0f, %.0f", was.y, is.y);
    press(BTN_LEFT, 1); step(.03); release(BTN_LEFT, 1); step(.02);
    CHECK(pressed_undo[0] == 1 && !pressed_undo[1] && !pressed_undo[2], "and it is the one that is pressed: %d %d %d", pressed_undo[0], pressed_undo[1], pressed_undo[2]);
    move(5, 5); settle(8);
}
static bool whole = true;
static Rect whole_r;
static Buf pw1, pw2;
static char primary_is[40];
static void primary_got(const char *mime, const void *data, size_t n, void *user) { (void)mime, (void)user; snprintf(primary_is, sizeof primary_is, "%.*s", (int)n, data ? (const char *)data : ""); }
static void whole_view(void) {
    if (!ui_modal_begin(ui, ID("w"), &whole, 5000, 5000, &whole_r)) return;
    ui_field(ui, ID("p1"), rect(20, 20, 200, 32), &pw1, (FieldOpt){.password = true});
    ui_field(ui, ID("p2"), rect(20, 60, 200, 32), &pw2, (FieldOpt){.password = true});
    ui_modal_end(ui);
}
static void test_whole(void) {
    open_view(whole_view, 400, 300, 1);
    CHECK(whole_r.x == 0 && whole_r.y == 0 && whole_r.w == 400 && whole_r.h == 300, "a dialog as large as the window covers it");
    CHECK(ui_has_focus(ui, ID("p1")), "first field");
    key(KEY_TAB, 0);
    CHECK(ui_has_focus(ui, ID("p2")), "Tab goes from password to password, not to the eye");
    // The eye shows it to the person and to nobody else: neither the input method nor the marked text gets it (672)
    clip_set_primary("before");
    for (int open = 0; open < 2; open++) {
        Rect eye;
        CHECK(ui_access_find(ui, "Show password", NULL, &eye), "the eye"); // that of the second field
        if (open) click(eye.x + eye.w / 2, eye.y + eye.h / 2);
        click(40, 76);
        type("tea");
        CHECK(ui_access_find(ui, "Hide password", NULL, &eye) == !!open, "the eye was pressed");
        CHECK(win->ti_enabled && win->ti_secret && win->ti_text && !*win->ti_text, "the input method hears \"%s\"", win->ti_text);
        key('a', MOD_CTRL);
        key(KEY_LEFT, MOD_SHIFT);
        move(30, 76); press(BTN_LEFT, 2); release(BTN_LEFT, 2);
        clip_get_primary(primary_got, NULL);
        loop_step(0);
        CHECK(str_eq(primary_is, "before"), "marked: %s", primary_is);
        // Copied on purpose while it shows, it says of itself that it is a password, so no history of the clipboard keeps it
        clip_set(&(ClipItem){"text/plain", "before", 6}, 1);
        key('a', MOD_CTRL), key('c', MOD_CTRL);
        CHECK(clip_has("x-kde-passwordManagerHint") == !!open, "copied while it %s", open ? "shows" : "does not show");
    }
}

// ── Popups ──────────────────────────────────────────────────────
static Buf to;
static int picked, below_clicks;
static void popup_view(void) {
    if (ui_button(ui, ID("b"), rect(300, 20, 80, 32), 0, "Popup", 0)) ui_popup_open(ui, ID("pop"), rect(300, 20, 80, 32));
    if (ui_button(ui, ID("other"), rect(300, 200, 80, 32), 0, "Other", 0)) below_clicks++;
    Rect f = rect(20, 20, 200, 32), b;
    bool was = to.n;
    ui_field(ui, ID("to"), f, &to, (FieldOpt){0});
    if (to.n && !was) ui_popup_open(ui, ID("list"), rect(f.x + 10, f.y + 6, 1, 20));
    if (ui_popup_begin(ui, ID("list"), 180, 64, &b)) {
        for (int i = 0; i < 2; i++) if (ui_hit(ui, ID("n%d", i), rect(b.x, b.y + 32 * (float)i, b.w, 32)).clicked) picked = i + 1;
        ui_popup_end(ui);
    }
    if (ui_popup_begin(ui, ID("pop"), 180, 100, &b)) {
        if (ui_button(ui, ID("in"), rect(b.x + 12, b.y + 12, 80, 32), 0, "Inside", 0)) ui_popup_close(ui, ID("pop"));
        ui_popup_end(ui);
    }
}
static void test_popup(void) {
    open_view(popup_view, 420, 300, 1);
    click(340, 36);
    settle(1);
    CHECK(ui_popup_is_open(ui, ID("pop")), "open");
    click(340, 216);
    CHECK(!ui_popup_is_open(ui, ID("pop")) && !below_clicks, "a click outside only closes it");
    click(340, 36);
    settle(1);
    click(340, 36);
    settle(1);
    CHECK(!ui_popup_is_open(ui, ID("pop")), "its button closes it");
    click(340, 36);
    settle(1);
    click_name("Inside");
    CHECK(!ui_popup_is_open(ui, ID("pop")), "closed from inside");
    // Completions leave the field alone
    click(60, 36);
    type("ni");
    CHECK(ui_popup_is_open(ui, ID("list")) && ui_has_focus(ui, ID("to")) && str_eq(to.p, "ni"), "typing goes on under the list: %s", to.p);
    settle(1);
    Rect r = ui_ov_find(ui, ID("list"))->r;
    click(r.x + 30, r.y + 40);
    CHECK(picked == 2 && ui_has_focus(ui, ID("to")), "picked %d", picked);
    key(KEY_ESC, 0);
    CHECK(!ui_popup_is_open(ui, ID("list")) && ui_has_focus(ui, ID("to")), "Esc closes the list, not the field");
}

// A window that changes under an open popup: a field on the left, a button at the right edge, a menu under it
static void hold_view(void) {
    Rect f = rect(20, ui->h > 350 ? 20 : 60, ui->w - 140, 32), b = rect(ui->w - 100, f.y, 80, 32), body;
    bool was = to.n;
    ui_field(ui, ID("to"), f, &to, (FieldOpt){0});
    if (to.n && !was) ui_popup_open(ui, ID("list"), rect(f.x + 30, f.y + 6, 4, 20));
    if (ui_popup_begin(ui, ID("list"), 180, 64, &body)) ui_popup_end(ui);
    if (ui_button(ui, ID("b"), b, 0, "Popup", 0)) ui_popup_open(ui, ID("pop"), b);
    if (ui_popup_begin(ui, ID("pop"), 180, 60, &body)) ui_popup_end(ui);
    Rect m = rect(20, f.y + 60, 100, 32);
    if (ui_button(ui, ID("m"), m, 0, "Menu", 0)) ui_menu_open_rect(ui, ID("menu"), m);
    ui_menu(ui, ID("menu"), items, 3, false);
}
static void resize(int w, int h) { headless_set_size(win, w, h, 1); step(1 / 60.0); settle(1); }
static void test_hold(void) {
    to.n = 0;
    open_view(hold_view, 500, 400, 1);
    click(60, 36);
    type("n");
    settle(1);
    Overlay *o = ui_ov_find(ui, ID("list"));
    CHECK(o && o->over_field && ui_near(o->r.x, 50) && ui_near(o->r.y, 52), "under the word: %.0f %.0f", o ? o->r.x : 0, o ? o->r.y : 0);
    resize(420, 300);
    o = ui_ov_find(ui, ID("list"));
    CHECK(o && ui_near(o->r.x, 50) && ui_near(o->r.y, 92), "goes with the field: %.0f %.0f", o ? o->r.x : 0, o ? o->r.y : 0);
    key(KEY_ESC, 0);
    resize(500, 400);
    click(440, 36);
    settle(1);
    o = ui_ov_find(ui, ID("pop"));
    CHECK(o && ui_near(o->r.x + o->r.w, 480), "under its button: %.0f", o ? o->r.x : 0);
    resize(420, 300);
    o = ui_ov_find(ui, ID("pop"));
    CHECK(o && ui_near(o->r.x + o->r.w, 400) && ui_near(o->r.y, 98), "goes with the button: %.0f %.0f", o ? o->r.x : 0, o ? o->r.y : 0);
    key(KEY_ESC, 0);
    click(60, 136);
    settle(1);
    resize(500, 400);
    o = ui_ov_find(ui, ID("menu"));
    CHECK(o && ui_near(o->r.y, 116), "a menu too: %.0f", o ? o->r.y : 0);
}

// ── Scrolling ───────────────────────────────────────────────────
static float offset;
static int row_clicked;
static Rect inner_r = {20, 100, 200, 100};
static void scroll_view(void) {
    Scroll s = ui_scroll_begin(ui, ID("list"), rect(0, 0, 300, 200), 2000);
    offset = *s.offset;
    for (int i = (int)(offset / 40); i < 50 && (float)i * 40 < offset + 200; i++)
        if (ui_hit(ui, ID("r%d", i), rect(0, (float)i * 40 - offset, 300, 40)).clicked) row_clicked = i;
    ui_scroll_end(ui, &s);
}
static void test_scroll(void) {
    open_view(scroll_view, 300, 300, 1);
    move(100, 100);
    wheel(120, false, false);
    CHECK(offset < 60, "a wheel step is eased: %.1f", offset);
    float last = offset;
    for (int i = 0; i < 60 && ui->s->was_moving; i++) { step(1 / 60.0); CHECK(offset >= last && offset <= 210, "steadily: %.1f", offset); last = offset; }
    CHECK(ui_near(offset, 210), "and exact: %.2f", offset); // 1.75 times what the wheel says
    // The same way at another frame rate
    float slow, fast;
    *ui_scroll_offset(ui, ID("list")) = 0; step(1 / 60.0); step(1 / 60.0);
    CHECK(offset == 0, "the view can set it");
    wheel(300, false, false);
    for (int i = 0; i < 5; i++) step(1 / 60.0);
    slow = offset;
    *ui_scroll_offset(ui, ID("list")) = 0; step(1 / 60.0); step(1 / 60.0);
    wheel(300, false, false);
    for (int i = 0; i < 10; i++) step(1 / 120.0);
    fast = offset;
    CHECK(fabsf(slow - fast) < 4, "time decides, not frames: %.1f and %.1f", slow, fast);
    settle(2);
    // Hit testing where the rows are now, and not outside of the view
    *ui_scroll_offset(ui, ID("list")) = 410; settle(1);
    click(100, 15);
    CHECK(row_clicked == 10, "row %d", row_clicked);
    row_clicked = -1;
    click(100, 215);
    CHECK(row_clicked == -1, "clipped rows are not there: %d", row_clicked);
    // Fingers on a touchpad: twice their way, then momentum. On the screen it is one to one (touched)
    move(100, 100);
    float a = offset;
    for (int i = 0; i < 6; i++) wheel(12, true, false);
    CHECK(ui_near(offset - a, 144) || ui_near(offset - a, 120), "with the fingers: %.1f", offset - a);
    settle(.05);
    a = offset;
    for (int i = 0; i < 6; i++) wheel(12, true, false);
    wheel(0, true, true);
    float at_stop = offset;
    int n = settle(5);
    CHECK(offset > at_stop + 60, "momentum: %.1f", offset - at_stop);
    CHECK(n > 20 && n < 200, "and it ends: %d frames", n);
    wheel(12, true, false); fake += .5; wheel(0, true, true);
    a = offset; settle(1);
    CHECK(ui_near(offset, a), "fingers that rested before lifting leave it where it is");
    // At the very end, and the fingers turn round: it goes with them, and does not glide back against them
    for (int way = 0; way < 2; way++) {
        *ui_scroll_offset(ui, ID("list")) = way ? 0 : 1e6f; settle(1);
        const float end = offset, back = way ? 1 : -1;
        for (int i = 0; i < 4; i++) wheel(-4 * back, true, false);
        for (int i = 0; i < 1; i++) wheel(back, true, false);
        wheel(0, true, true); settle(3);
        CHECK((offset - end) * back >= 2, "turned round at the %s: %.1f from there", way ? "beginning" : "end", (offset - end) * back);
    }
    // Keys
    move(200, 280);
    key(KEY_HOME, 0); settle(3);
    CHECK(offset == 0, "Home: %.1f", offset);
    key(KEY_PGDN, 0); settle(3);
    CHECK(offset > 100 && offset < 200, "a page keeps a little: %.1f", offset);
    key(KEY_END, 0); settle(3);
    CHECK(ui_near(offset, 1800), "End: %.1f", offset);
    ui_scroll_to(ui, ID("list"), 400, 40); settle(3);
    CHECK(ui_near(offset, 400), "to a row above: %.1f", offset);
    ui_scroll_to(ui, ID("list"), 700, 40); settle(3);
    CHECK(ui_near(offset, 540), "to a row below: %.1f", offset);
    // The bar
    *ui_scroll_offset(ui, ID("list")) = 0; settle(1);
    move(295, 10); settle(1);
    press(BTN_LEFT, 1); move(295, 60); move(295, 95); settle(.1);
    CHECK(offset > 850 && offset < 1150, "half way down with the bar: %.1f", offset);
    move(295, 500); settle(.1);
    CHECK(ui_near(offset, 1800), "and to the end: %.1f", offset);
    release(BTN_LEFT, 1);
    // At rest
    move(100, 280);
    step(2); settle(2); step(1);
    CHECK(!ui->s->was_moving, "at rest nothing is drawn");
    win->redraw = false;
    ev((Event){.type = EV_MOTION, .x = 101, .y = 281});
    CHECK(!win->redraw, "moving over nothing draws nothing");
    ev((Event){.type = EV_MOTION, .x = 101, .y = 100});
    CHECK(win->redraw, "moving onto a row does");
    step(.02);
    ui->reduce_motion = true;
    *ui_scroll_offset(ui, ID("list")) = 0; step(.02);
    wheel(120, false, false); step(.02);
    CHECK(ui_near(offset, 210), "with reduced motion at once: %.1f", offset);
}
// Nothing is drawn while the pointer rests on the bar, and it goes some time after the pointer has left
static void test_bar_rests(void) {
    open_view(scroll_view, 300, 300, 1);
    move(150, 100); wheel(40, true, false); wheel(0, true, true); settle(2);
    Rect v = ui->s->wheels.v[0].r;
    move(v.x + v.w - 4, v.y + v.h / 2);
    settle(2);
    int frames = 0;
    if (ui->s->timer) loop_cancel(ui->s->timer), ui->s->timer = 0;
    step(1);
    frames += ui->s->timer != 0 || ui->s->was_moving;
    CHECK(!frames, "at rest on the bar");
    move(v.x + 40, v.y + 20);
    CHECK(ui->s->timer, "the bar goes in a moment");
}

static float outer_off, inner_off;
static void nested_view(void) {
    Scroll o = ui_scroll_begin(ui, ID("outer"), rect(0, 0, 300, 300), 900);
    outer_off = *o.offset;
    Rect r = inner_r;
    r.y -= outer_off;
    Scroll i = ui_scroll_begin(ui, ID("inner"), r, 200);
    inner_off = *i.offset;
    ui_scroll_end(ui, &i);
    ui_scroll_end(ui, &o);
}
static void test_nested(void) {
    open_view(nested_view, 300, 300, 1);
    move(100, 150);
    wheel(36, false, false); settle(2);
    CHECK(inner_off == 63 && outer_off == 0, "the inner one first: %.0f %.0f", inner_off, outer_off);
    wheel(36, false, false); settle(2);
    wheel(36, false, false); settle(2);
    CHECK(inner_off == 100 && outer_off > 0, "then the outer one: %.0f %.0f", inner_off, outer_off);
}

// Tab reaches every row of a list that draws only what is visible
static void cull_view(void) {
    Scroll s = ui_scroll_begin(ui, ID("cl"), rect(0, 0, 300, 200), 40 * 40);
    for (int i = MAX(0, (int)(*s.offset / 40)); i < 40 && (float)i * 40 < *s.offset + 200; i++)
        ui_button(ui, ID("c%d", i), rect(0, (float)i * 40 - *s.offset, 280, 36), 0, "Row", 0);
    ui_scroll_end(ui, &s);
}
static void test_cull(void) {
    open_view(cull_view, 300, 300, 1);
    for (int i = 0; i < 40; i++) {
        key(KEY_TAB, 0);
        CHECK(ui_has_focus(ui, ID("c%d", i)), "Tab to row %d", i);
    }
    for (int i = 38; i >= 0; i--) {
        key(KEY_TAB, MOD_SHIFT);
        CHECK(ui_has_focus(ui, ID("c%d", i)), "and back to row %d", i);
    }
}

// A button that shows only while its row has the focus, and one that goes away
static bool tools_kept;
static void tools_view(void) {
    for (int i = 0; i < 3; i++) {
        Rect r = rect(10, 10 + 40 * (float)i, 280, 36);
        ui_hit(ui, ID("row%d", i), r);
        if (ui_focus_visible(ui, ID("row%d", i)) || (tools_kept && ui_focus_within(ui, r)))
            ui_button(ui, ID("tool%d", i), rect(240, r.y + 4, 40, 28), 0, "Copy", BTN_SMALL);
    }
}
static void test_tools(void) {
    tools_kept = true;
    open_view(tools_view, 300, 200, 1);
    key(KEY_TAB, 0); key(KEY_TAB, 0);
    CHECK(ui_focus_visible(ui, ID("tool0")) && there("Copy"), "the tool stays while it has the focus");
    key(KEY_TAB, 0);
    CHECK(ui_has_focus(ui, ID("row1")), "then the next row");
    tools_kept = false;
    open_view(tools_view, 300, 200, 1);
    key(KEY_TAB, 0); key(KEY_TAB, 0);
    step(.02);
    CHECK(!ui->s->focus, "it went away");
    key(KEY_TAB, 0);
    CHECK(ui_has_focus(ui, ID("row1")), "and Tab goes on, not back to the start");
    key(KEY_TAB, MOD_CTRL);
    CHECK(ui_has_focus(ui, ID("row1")), "Ctrl+Tab belongs to the views");
}

// Id 0 is the scroll area that is open, in window coordinates
static bool bring;
static void zero_view(void) {
    ui_scroll_to(ui, 0, 5000, 10); // outside of one: nothing
    Scroll o = ui_scroll_begin(ui, ID("z"), rect(0, 50, 300, 200), 1000);
    offset = *o.offset;
    if (bring) ui_scroll_to(ui, 0, 50 + 600 - offset, 20);
    bring = false;
    ui_scroll_end(ui, &o);
}
static void test_scroll_zero(void) {
    open_view(zero_view, 300, 300, 1);
    bring = true;
    step(.02); settle(3);
    CHECK(ui_near(offset, 420), "the span at 600 stands at the bottom: %.1f", offset);
    bring = true;
    step(.02); settle(3);
    CHECK(ui_near(offset, 420), "and stays: %.1f", offset);
}

// Sideways swipes go to the row, the page under them stays; and a view that turns pages by the wheel
static float swiped, turned;
static bool lifted;
static void pan_view(void) {
    Scroll o = ui_scroll_begin(ui, ID("l"), rect(0, 0, 300, 200), 1000);
    offset = *o.offset;
    PanEnd end;
    swiped += ui_pan_x(ui, ID("row"), rect(0, 40 - offset, 300, 60), &end);
    ui_zoom(ui, ID("taller"), rect(0, 40 - offset, 300, 60)); // over it, as in the planner: only Ctrl is its business
    if (end == PAN_LOST) swiped = 0;
    lifted |= end != PAN_GOES;
    ui_scroll_end(ui, &o);
    float dy;
    if (ui_wheel(ui, rect(0, 200, 300, 100), NULL, &dy)) turned += dy;
}
// Ctrl and the wheel over something that scrolls: it grows, and does not scroll. Ctrl may come with the very step of the wheel
static float grown = 1;
static void zoom_view(void) {
    grown *= ui_zoom(ui, ID("z"), rect(0, 0, 300, 200));
    Scroll o = ui_scroll_begin(ui, ID("l"), rect(0, 0, 300, 200), 1000);
    offset = *o.offset;
    ui_scroll_end(ui, &o);
}
static void test_zoom(void) {
    open_view(zoom_view, 300, 300, 1);
    grown = 1;
    move(100, 70);
    ev((Event){.type = EV_SCROLL, .x = 100, .y = 70, .dy = -80, .mods = MOD_CTRL}); step(.02); settle(1);
    CHECK(offset == 0 && fabsf(grown - 1.08f) < .001f, "a notch with Ctrl: %.3f, scrolled %.1f", grown, offset);
    ev((Event){.type = EV_SCROLL, .x = 100, .y = 70, .dy = 80}); step(.02); settle(1);
    CHECK(offset == 140 && fabsf(grown - 1.08f) < .001f, "and without it: %.3f, scrolled %.1f", grown, offset);
    ev((Event){.type = EV_SCROLL, .x = 100, .y = 70, .dy = 80, .mods = MOD_CTRL}); ev((Event){.type = EV_SCROLL, .x = 100, .y = 70, .dy = 80, .mods = MOD_CTRL}); step(.02); step(.02); settle(1);
    CHECK(offset == 140 && fabsf(grown - 1 / 1.08f) < .001f, "two notches in one frame: %.3f, scrolled %.1f", grown, offset);
    grown = 1;
    ev((Event){.type = EV_SCROLL, .x = 100, .y = 70, .dy = -35, .mods = MOD_CTRL, .touch = true}); step(.02); settle(.3);
    CHECK(offset == 140 && fabsf(grown - 1.08f) < .001f, "a pinch: %.3f, scrolled %.1f", grown, offset);
    ev((Event){.type = EV_SCROLL, .x = 100, .y = 250, .dy = -80, .mods = MOD_CTRL}); step(.02); settle(.3);
    CHECK(fabsf(grown - 1.08f) < .001f, "beside it nothing grows: %.3f", grown);
    // Let go of Ctrl while the pointer rests: what it does next is without it
    ev((Event){.type = EV_MOTION, .x = 100, .y = 70, .mods = MOD_CTRL}); step(.02);
    CHECK(ui->mods == MOD_CTRL, "held");
    ev((Event){.type = EV_MOTION, .x = 101, .y = 70}); step(.02);
    CHECK(!ui->mods, "let go of: %d", ui->mods);
}
static void swipe(float dx, float dy, bool stop) { ev((Event){.type = EV_SCROLL, .dx = dx, .dy = dy, .smooth = true, .stop = stop}); step(1 / 60.0); }
static void test_pan(void) {
    open_view(pan_view, 300, 300, 1);
    move(100, 70);
    for (int i = 0; i < 10; i++) swipe(5, 1, false);
    CHECK(swiped > 49 && swiped < 51 && offset == 0 && !lifted, "a crooked swipe is a straight one: %.1f %.1f", swiped, offset);
    swipe(0, 0, true);
    CHECK(lifted, "the end is told");
    for (int i = 0; i < 10; i++) swipe(1, 5, false);
    swipe(0, 0, true);
    settle(3);
    CHECK(swiped < 51 && offset >= 50, "downwards it scrolls: %.1f %.1f", swiped, offset);
    move(100, 250);
    wheel(40, false, false);
    CHECK(turned == 40, "turned by %.1f", turned);
    // Fingers that rest before they are lifted
    swiped = 0; lifted = false;
    *ui_scroll_offset(ui, ID("l")) = 0;
    move(100, 70);
    for (int i = 0; i < 10; i++) swipe(5, 0, false);
    step(.4);
    CHECK(!lifted, "resting is not lifting");
    swipe(0, 0, true);
    CHECK(lifted && swiped > 49, "lifted after a rest: %d %.1f", lifted, swiped);
    // ... or go on after it
    swiped = 0; lifted = false;
    for (int i = 0; i < 10; i++) swipe(5, 0, false);
    step(.4);
    for (int i = 0; i < 10; i++) swipe(5, 0, false);
    CHECK(!lifted && swiped > 95, "goes on after a rest: %d %.1f", lifted, swiped);
    step(.4);
    float was = offset;
    for (int i = 0; i < 10; i++) swipe(0, 5, false);
    CHECK(lifted && ui_near(swiped, 0) && offset > was, "down after a rest: scrolls, and what was swiped goes back: %d %.1f", lifted, swiped);
    swipe(0, 0, true);
    settle(3);
    // The end got lost: the pointer moves on
    *ui_scroll_offset(ui, ID("l")) = 0;
    settle(.1);
    swiped = 0; lifted = false;
    for (int i = 0; i < 10; i++) swipe(5, 0, false);
    move(101, 70);
    CHECK(lifted && ui_near(swiped, 0), "taken back when the pointer moves: %d %.1f", lifted, swiped);
    // Steps of a wheel have no end of their own
    swiped = 0; lifted = false;
    ev((Event){.type = EV_SCROLL, .dx = 40}); step(1 / 60.0);
    ev((Event){.type = EV_SCROLL, .dx = 40}); step(1 / 60.0);
    CHECK(!lifted && swiped == 80, "two steps to the side: %.1f", swiped);
    step(.2); step(.2);
    CHECK(lifted && swiped == 80, "at rest: the end");
}

// ── Tooltips ────────────────────────────────────────────────────
static void tip_view(void) {
    ui_icon_button(ui, ID("a"), rect(20, 20, 32, 32), IC_ARCHIVE, "Archive|e", 0);
    ui_icon_button(ui, ID("b"), rect(56, 20, 32, 32), IC_TRASH, "Delete|shift+3", 0);
}
static bool tip(const char *s) { return ui_access_find(ui, s, "tooltip", NULL); }
static void test_tooltip(void) {
    open_view(tip_view, 300, 200, 1);
    move(36, 36);
    step(.3);
    CHECK(!tip("Archive"), "not at once");
    step(.25);
    CHECK(tip("Archive"), "after a moment");
    move(72, 36);
    CHECK(tip("Delete") && !tip("Archive"), "the neighbour's comes without waiting");
    press(BTN_LEFT, 1);
    CHECK(!tip("Delete"), "gone with the press");
    release(BTN_LEFT, 1); step(1);
    CHECK(!tip("Delete"), "and stays away");
    move(200, 150); step(1); move(36, 36);
    CHECK(!tip("Archive"), "later there is a wait again");
    settle(.1);
    step(.6);
    CHECK(tip("Archive"), "and then it comes");
}

// ── Toasts ──────────────────────────────────────────────────────
static int undone;
static void on_undo(void *user) { undone += *(int *)user; }
static void on_other(void *user) { (void)user; }
static char said[100]; // to a screen reader, last
static void test_toast(void) {
    open_view(NULL, 600, 300, 1);
    static int one = 1;
    ui_toast(ui, "Archived", "Undo", on_undo, &one);
    settle(1);
    CHECK(there("Archived"), "there");
    click_name("Undo");
    settle(1);
    CHECK(undone == 1 && !there("Archived"), "undone %d", undone);
    move(10, 10);
    ui_toast(ui, "Archived", NULL, NULL, NULL);
    ui_toast(ui, "Deleted", NULL, NULL, NULL);
    settle(1);
    Rect a, b;
    CHECK(ui_access_find(ui, "Archived", NULL, &a) && ui_access_find(ui, "Deleted", NULL, &b) && b.y + b.h < a.y, "stacked, the newest above: what stands there stays there");
    step(4);
    move(b.x + 20, b.y + 10);
    for (int i = 0; i < 20; i++) step(1);
    CHECK(there("Archived"), "they wait while the pointer is on one");
    move(10, 10);
    step(1);
    CHECK(there("Archived"), "and go on where they were");
    step(3); settle(1);
    CHECK(!there("Archived") && !there("Deleted"), "until they are done");
    for (int i = 0; i < 6; i++) { char more[8]; snprintf(more, sizeof more, "More %d", i); ui_toast(ui, more, NULL, NULL, NULL); }
    settle(1);
    CHECK(ui->s->toasts.n == 3, "never more than three: %d", ui->s->toasts.n);
    step(10); settle(1);
    ui_toast(ui, "Imported", NULL, NULL, NULL);
    settle(1); step(4);
    for (int i = 0; i < 4; i++) ui_toast(ui, "Imported", NULL, NULL, NULL);
    settle(1);
    CHECK(ui->s->toasts.n == 1, "the same said again stands there once: %d", ui->s->toasts.n);
    step(4); settle(1);
    CHECK(there("Imported"), "and from then on its time counts anew");
    step(3); settle(1);
    CHECK(!there("Imported"), "until that is over");
    ui_toast_progress(ui, 5, "Uploading", .3f);
    settle(1); step(30);
    CHECK(there("Uploading"), "work stays until it is finished");
    ui_toast_progress(ui, 5, "Uploaded", 1);
    settle(1);
    CHECK(there("Uploaded"), "says so");
    step(3); settle(1);
    CHECK(!there("Uploaded"), "and goes");
    ui_toast_progress(ui, 6, "Loading", -1);
    settle(1);
    said[0] = 0;
    ui_toast_progress(ui, 6, NULL, 2);
    ui_toast(ui, "Could not be saved", NULL, NULL, NULL);
    settle(1);
    CHECK(!there("Loading") && there("Could not be saved") && str_eq(said, "Could not be saved"), "taken away without a word: %s", said);
    ui_toast_progress(ui, 6, NULL, 2);
    settle(1);
    CHECK(!there("Loading") && ui->s->toasts.n == 1, "gone already: nothing happens");
    step(7); settle(1);
    ui_toast_for(ui, "Sent", "Undo", 10, on_undo, &one);
    settle(.5);
    step(8);
    CHECK(there("Sent"), "ten seconds are ten seconds");
    step(2); settle(.5);
    CHECK(!there("Sent"), "and no more");
    // Pressed while it still glides into its place, and let go when it is there
    undone = 0;
    ui_toast(ui, "Gliding", "Undo", on_undo, &one);
    step(1 / 60.0);
    CHECK(ui_access_find(ui, "Undo", NULL, &a), "its button");
    ev((Event){.type = EV_MOTION, .x = a.x + a.w / 2, .y = a.y + a.h / 2}); step(.1);
    press(BTN_LEFT, 1); step(.2); release(BTN_LEFT, 1); step(.02);
    CHECK(undone == 1, "a press does not slip off");
    move(10, 10); settle(1);
    ui_toast(ui, "Something that takes a good deal more room than the next one", NULL, on_other, NULL);
    settle(1);
    ui_toast_drop(ui, on_other);
    ui_toast(ui, "Short", "Undo", on_undo, &one);
    step(1 / 60.0);
    ui_access_find(ui, "Undo", NULL, &a);
    settle(1);
    CHECK(ui_access_find(ui, "Undo", NULL, &b) && ui_near(a.x, b.x) && ui_near(a.y, b.y), "the button stays while another one leaves: %.0f, %.0f", a.x, b.x);
    ui_toast_drop(ui, on_undo); settle(1);
    char long_[600];
    memset(long_, 'w', sizeof long_);
    for (int i = 9; i < COUNT(long_); i += 10) long_[i] = ' ';
    long_[599] = 0;
    CHECK(ui_toast_fits(ui, "Short", "Undo") && !ui_toast_fits(ui, long_, "Undo"), "what fits and what does not");
    int most = 599;
    while (most > 0 && !ui_toast_fits(ui, long_, "Undo")) long_[--most] = 0;
    CHECK(most > 60 && ui_toast_fits(ui, long_, "A much wider button than that one"), "%d letters; a wide button stands below them", most);
    // Large text in a narrow window: a message of three sentences is read to its end (425)
    static const char brought[] = "გადმოტანილია 10 კონტაქტი, 3 უკვე იყო. 2 სტრიქონში არ იყო სახელი, მისამართი ან ნომერი.";
    ui->text_scale = 1.5f;
    ui_toast_area(ui, rect(0, 0, 420, ui->h));
    CHECK(ui_toast_fits(ui, brought, "მოქმედების გაუქმება"), "in 420 px");
    ui_toast_area(ui, rect(0, 0, ui->w, ui->h));
    CHECK(ui_toast_fits(ui, brought, "მოქმედების გაუქმება"), "in the whole window");
    ui->text_scale = 1;
    // What a toast speaks of has been undone in another way
    undone = 0;
    int two = 0;
    ui_toast(ui, "First", "Undo", on_undo, &one);
    ui_toast(ui, "Beside it", "Undo", on_undo, &two);
    settle(1);
    ui_toast_drop_one(ui, on_undo, &two);
    settle(1);
    CHECK(!there("Beside it") && there("First") && there("Undo") && !undone, "only the one that speaks of this (540)");
    ui_toast(ui, "Second", NULL, on_undo, NULL);
    ui_toast(ui, "Other", "Show", on_other, NULL);
    settle(1);
    ui_toast_drop(ui, NULL);
    settle(1);
    CHECK(there("First") && there("Second") && there("Other"), "NULL names none");
    ui_toast_drop(ui, on_undo);
    step(1 / 60.0);
    CHECK(!there("Undo"), "its button goes at once");
    settle(1);
    CHECK(!there("First") && !there("Second") && there("Other") && !undone, "dropped by its fn, with and without a button");
}

static Image *photo;
static void photo_view(void) {
    Rect b;
    if (!ui_popup_begin(ui, ID("ph"), 100, 100, &b)) return;
    dl_image(ui->d, photo, 0, inset(b, 10, 10), 4, 1);
    dl_stamp(ui->d, rect(b.x, b.y, 40, 48), "nino@post.example", "NB", 0, 0, photo, true);
    ui_popup_end(ui);
}

// ── Fingers ─────────────────────────────────────────────────────
// What src/wl sends for them: a tap is motion, press, release, leave; a moving finger is smooth scrolling from where it came down
static void finger_down(float x, float y) { ev((Event){.type = EV_SCROLL, .x = x, .y = y, .smooth = true, .touch = true}); step(1 / 60.0); }
static void finger_move(float x, float y, float dx, float dy) { ev((Event){.type = EV_SCROLL, .x = x, .y = y, .dx = -dx, .dy = -dy, .smooth = true, .touch = true}); step(1 / 60.0); }
static void finger_up(float x, float y) { ev((Event){.type = EV_SCROLL, .x = x, .y = y, .smooth = true, .stop = true, .touch = true}); step(1 / 60.0); }
static void tap(float x, float y, int b) {
    finger_down(x, y);
    ev((Event){.type = EV_MOTION, .x = x, .y = y, .touch = true});
    ev((Event){.type = EV_BUTTON, .x = x, .y = y, .button = b, .down = true, .clicks = 1, .touch = true});
    ev((Event){.type = EV_BUTTON, .x = x, .y = y, .button = b, .clicks = 1, .touch = true});
    ev((Event){.type = EV_LEAVE, .touch = true});
    for (int i = 0; i < 6; i++) step(1 / 60.0);
}
static int t_row, t_star, t_menu, t_got;
static float t_vol, t_side;
static bool t_hover;
static void touch_view(void) {
    Scroll s = ui_scroll_begin(ui, ID("list"), rect(0, 0, 300, 300), 3000);
    offset = *s.offset;
    for (int i = (int)(offset / 60); i < 50 && (float)i * 60 < offset + 300; i++) {
        Rect r = rect(0, (float)i * 60 - offset, 300, 60);
        Hit h = ui_hit(ui, ID("r%d", i), r);
        if (h.hover) t_hover = true;
        if (h.clicked) t_row = i;
        if (h.right_clicked) { t_menu = i; ui_menu_open(ui, ID("m"), ui->mx, ui->my); }
        if (ui_icon_button(ui, ID("s%d", i), rect(250, r.y + 20, 20, 20), IC_STAR, "Star", 0)) t_star = i;
    }
    ui_scroll_end(ui, &s);
    ui_slider(ui, ID("v"), rect(20, 320, 216, 24), &t_vol, 0, 1);
    t_side = ui_splitter(ui, ID("sp"), rect(300, 0, 1, 400), t_side, 0, 1000);
    int g = ui_menu(ui, ID("m"), items, 7, false);
    if (g) t_got = g;
}
static void test_touch(void) {
    open_view(touch_view, 420, 400, 1);
    t_row = t_star = t_menu = -1;
    tap(100, 90, BTN_LEFT);
    CHECK(t_row == 1 && t_star < 0, "a tap: row %d", t_row);
    t_hover = false;
    settle(1); step(1);
    CHECK(!t_hover, "a finger leaves nothing hovered");
    t_row = -1;
    tap(242, 98, BTN_LEFT);
    CHECK(t_star == 1 && t_row < 0, "a small target is hit from close by: star %d row %d", t_star, t_row);
    tap(225, 98, BTN_LEFT);
    CHECK(t_row == 1, "but not from far: row %d", t_row);
    // Scrolling with one finger
    finger_down(100, 200);
    for (int i = 0; i < 8; i++) finger_move(100, 200, 0, -10);
    CHECK(offset > 60 && offset < 90, "one to one: %.0f", offset);
    finger_up(100, 200);
    float at = offset;
    step(.05); step(.05);
    CHECK(offset > at + 10, "it glides on: %.0f to %.0f", at, offset);
    t_row = -1;
    tap(100, 150, BTN_LEFT);
    at = offset;
    CHECK(t_row < 0, "a tap on what glides only stops it: row %d", t_row);
    settle(2);
    CHECK(ui_near(at, offset), "stopped");
    tap(100, 150, BTN_LEFT);
    CHECK(t_row >= 0, "the next tap counts again");
    // Holding for the menu, a tap to choose
    *ui_scroll_offset(ui, ID("list")) = 0; settle(1);
    tap(60, 30, BTN_RIGHT);
    settle(1);
    CHECK(t_menu == 0 && ui_menu_is_open(ui, ID("m")), "held: menu for %d", t_menu);
    Rect r;
    CHECK(ui_access_find(ui, "Forward", "menuitem", &r) && r.h >= 40, "entries for fingers: %.0f", r.h);
    tap(r.x + 20, r.y + 10, BTN_LEFT);
    CHECK(t_got == 2 && !ui_menu_is_open(ui, ID("m")), "chosen %d", t_got);
    // Held and then moved: the row is taken along; the compositor may take it away
    ev((Event){.type = EV_MOTION, .x = 100, .y = 90, .touch = true});
    step(.02);
    CHECK(t_hover, "lights up while it is held");
    ev((Event){.type = EV_BUTTON, .x = 100, .y = 90, .down = true, .clicks = 1, .touch = true});
    ev((Event){.type = EV_MOTION, .x = 101, .y = 92, .touch = true});
    step(.02); step(.02);
    t_row = -1;
    ev((Event){.type = EV_BUTTON, .x = -10000, .y = -10000, .clicks = 1, .touch = true});
    ev((Event){.type = EV_LEAVE, .x = -10000, .y = -10000, .touch = true});
    step(.02); step(.02);
    CHECK(t_row < 0 && !ui->s->active, "taken away is not let go: %d", t_row);
    ev((Event){.type = EV_SCROLL, .x = 100, .y = 90, .dy = 35, .mods = MOD_CTRL, .touch = true});
    step(.02); settle(.3);
    CHECK(offset == 0, "a pinch does not scroll");
    // What is dragged by its nature
    finger_down(50, 330);
    for (int i = 0; i < 5; i++) finger_move(50, 330, 20, 1);
    step(.02); step(.02);
    CHECK(t_vol > .55f && t_vol < .65f, "a slider follows the finger: %.2f", t_vol);
    finger_up(50, 330); step(.02); step(.02); step(.02);
    CHECK(!ui->s->active && offset == 0, "and lets go");
    t_side = 100;
    step(.02);
    finger_down(303, 200);
    for (int i = 0; i < 4; i++) finger_move(303, 200, 10, 0);
    finger_up(303, 200); settle(1);
    CHECK(ui_near(t_side, 140), "a splitter: %.0f", t_side);
    move(100, 90);
    CHECK(!ui->s->touch && ui_near(ui->mx, 100), "the mouse is back");
}

// ── The Menu key ────────────────────────────────────────────────
static int mk_row = -1, mk_got;
static void menukey_view(void) {
    for (int i = 0; i < 3; i++) {
        Rect r = rect(20, 20 + 50 * (float)i, 300, 50);
        ui_focusable(ui, ID("row%d", i), r);
        Hit h = ui_hit(ui, ID("row%d", i), r);
        if (h.right_clicked) { mk_row = i; ui_menu_open(ui, ID("m"), ui->mx, ui->my); }
        ui_button(ui, ID("b%d", i), rect(260, r.y + 10, 50, 28), 0, "B", BTN_SMALL);
    }
    int g = ui_menu(ui, ID("m"), items, 7, false);
    if (g) mk_got = g;
}
static void test_menu_key(void) {
    open_view(menukey_view, 500, 500, 1);
    ui_set_focus(ui, ID("row1"), true);
    step(.02);
    key(KEY_MENU, 0);
    settle(1);
    CHECK(mk_row == 1 && ui_menu_is_open(ui, ID("m")), "Menu key: row %d", mk_row);
    Rect r = ui->s->ov.v[0]->r;
    CHECK(r.x >= 20 && r.x < 60 && r.y > 70 && r.y <= 125, "at the row, not at the pointer: %.0f %.0f", r.x, r.y);
    key(KEY_ENTER, 0);
    CHECK(mk_got == 1 && ui_focus_visible(ui, ID("row1")), "the first is chosen, the focus is back: %d", mk_got);
    key(KEY_TAB, 0);
    CHECK(ui_has_focus(ui, ID("b1")), "its button");
    mk_row = -1;
    key(KEY_F10, MOD_SHIFT);
    settle(1);
    CHECK(mk_row == 1 && ui_menu_is_open(ui, ID("m")), "Shift+F10 on a button in the row: %d", mk_row);
    key(KEY_ESC, 0);
}

// ── Leaving ─────────────────────────────────────────────────────
static void test_leaving(void) {
    open_view(popup_view, 420, 300, 1);
    to.n = 0;
    click(340, 36); settle(1);
    ui_popup_close(ui, ID("pop"));
    step(.02);
    CHECK(!ui_popup_is_open(ui, ID("pop")) && ui->s->ghosts.n == 1, "closed at once, seen a little longer: %d", ui->s->ghosts.n);
    below_clicks = 0;
    CHECK(!there("Inside"), "but not there any more");
    int n = settle(1);
    CHECK(!ui->s->ghosts.n && n >= 4 && n <= 8, "gone after 90 ms: %d frames", n);
    ui->reduce_motion = true;
    click(340, 36); step(.02);
    key(KEY_ESC, 0);
    CHECK(!ui->s->ghosts.n && !ui_popup_is_open(ui, ID("pop")), "at once with reduced motion");
    // What it showed may be freed as soon as it is closed
    open_view(photo_view, 300, 300, 1);
    photo = image_new(32, 32);
    ui_popup_open(ui, ID("ph"), rect(20, 20, 10, 10));
    settle(1);
    shot("photo");
    ui_popup_close(ui, ID("ph"));
    image_free(photo);
    photo = NULL;
    for (int i = 0; i < 4; i++) { step(.02); shot("photo"); }
    settle(1);
    CHECK(!ui->s->ghosts.n, "gone");
}

// ── Labels and places ───────────────────────────────────────────
static bool chip_gone;
static void label_view(void) {
    Hit h;
    bool c;
    ui_chip(ui, ID("chip"), 20, 200, 0, "Family", 0, true, &h, &c);
    chip_gone |= c;
    ui_focusable(ui, ID("plain"), rect(20, 240, 100, 20));
    ui_hit(ui, ID("ringed"), rect(20, 270, 100, 20));
    ui_focus_visible(ui, ID("ringed"));
    ui_hit(ui, ID("bare"), rect(20, 300, 100, 20));
    ui_access(ui, ID("plain"), rect(20, 240, 100, 20), "text", "3 November", NULL);
    ui_toggle(ui, ID("t"), rect(20, 20, 40, 32), &sw);
    ui_access(ui, ID("t"), rect(0, 20, 300, 32), "switch", "Threads", NULL);
    ui_toast_area(ui, rect(0, 0, 300, 400));
}
static void test_label(void) {
    open_view(label_view, 600, 500, 1);
    int n;
    const AccessNode *a = ui_access_nodes(ui, &n);
    a += 3; // after the chip, its button and the text
    CHECK(n == 4 && str_eq(a[0].name, "Threads") && str_eq(a[0].role, "switch") && a[0].value[0], "one node with a name: %d %s", n, n ? a[0].name : "");
    ui_set_focus(ui, ID("plain"), true);
    step(.02); step(.02);
    CHECK(!ui_typing(ui), "text that only stands there does not take keys");
    key(KEY_TAB, 0);
    CHECK(ui_has_focus(ui, ID("ringed")), "what is clickable and draws a ring is a stop");
    key(KEY_TAB, 0);
    CHECK(!ui_has_focus(ui, ID("bare")), "what draws none is not");
    ui_set_focus(ui, ID("chip"), true);
    key(KEY_DELETE, 0);
    CHECK(chip_gone, "Delete takes a chip away");
    ui_toast(ui, "Hello", NULL, NULL, NULL);
    settle(1);
    Rect r;
    CHECK(ui_access_find(ui, "Hello", "alert", &r) && fabsf(r.x + r.w / 2 - 150) < 1 && ui_near(r.y + r.h, 380), "a toast in its area: %.0f %.0f", r.x + r.w / 2, r.y + r.h);
}

// ── Screen readers: a bus of our own ────────────────────────────
static bool reads;
static A11yAct a11y_do;
static A11yNode told[300];
static int ntold;
static u64 told_focus;
void a11y_start(void (*w)(void *), A11yAct act, void *user) { (void)w; (void)user; a11y_do = act; }
bool a11y_active(void) { return reads; }
void a11y_gone(void *w) { (void)w; }
void a11y_say(const char *text, bool urgent) { (void)urgent; snprintf(said, sizeof said, "%s", text); }
void a11y_frame(void *w, const char *title, float ww, float h, bool active, const A11yNode *nodes, int n, u64 focus) {
    (void)w; (void)title; (void)ww; (void)h; (void)active;
    ntold = MIN(n, COUNT(told));
    memcpy(told, nodes, (size_t)ntold * sizeof *told);
    told_focus = focus;
}
static const A11yNode *tell(const char *what) {
    for (int i = 0; i < ntold; i++) if (str_eq(told[i].name, what)) return &told[i];
    static const A11yNode none = {.role = "nothing", .value = "?"};
    return &none;
}
static Buf r_name, r_pass;
static int r_clicks;
static float r_vol = .5f;
static bool r_open, r_about;
static void reader_view(void) {
    if (ui_button(ui, ID("b"), rect(10, 10, 80, 32), 0, "Press", 0)) r_clicks++;
    ui_icon_button(ui, ID("off"), rect(100, 10, 32, 32), IC_TRASH, "Delete|ctrl+d", BTN_DISABLED);
    ui_field(ui, ID("n"), rect(10, 50, 200, 32), &r_name, (FieldOpt){.placeholder = "Name"});
    ui_field(ui, ID("p"), rect(10, 90, 200, 32), &r_pass, (FieldOpt){.placeholder = "Password", .password = true});
    ui_slider(ui, ID("v"), rect(10, 130, 116, 24), &r_vol, 0, 1);
    ui_access(ui, ID("v"), rect(10, 130, 116, 24), "slider", "Volume", NULL);
    ui_access(ui, ID("t"), rect(10, 160, 100, 20), "text", "Only words", NULL);
    if (r_about) ui_access_active(ui, ID("n"), ID("t"));
    Scroll s = ui_scroll_begin(ui, ID("s"), rect(10, 200, 200, 60), 600);
    for (int i = 0; i < 2; i++) ui_button(ui, ID("far%d", i), rect(10, 200 + 500 * (float)i + 20 - *s.offset, 80, 28), 0, i ? "Far" : "Near", 0);
    ui_scroll_end(ui, &s);
    if (ui_button(ui, ID("m"), rect(220, 10, 80, 32), 0, "Menu", 0)) ui_menu_open_rect(ui, ID("menu"), rect(220, 10, 80, 32));
    int g = ui_menu(ui, ID("menu"), items, 7, false);
    if (g) got = g;
    if (ui_confirm(ui, ID("q"), &r_open, "Sure?", "Really.", "Yes", false) == 1) r_clicks += 100;
}
static void test_reader(void) {
    reads = true;
    r_name.n = 0;
    buf_str(&r_name, "Nino Beridze");
    buf_str(&r_pass, "sécret");
    open_view(reader_view, 400, 400, 1);
    CHECK(tell("Delete")->flags & A11Y_DISABLED && !tell("Delete")->value && str_eq(tell("Delete")->hint, "Ctrl D"), "a button that is off, with its key");
    CHECK(str_eq(tell("Password")->role, "password") && str_eq(tell("Password")->value, "******"), "of a password only the length: %s", tell("Password")->value);
    CHECK(str_eq(tell("Only words")->role, "paragraph"), "text to read is no field");
    CHECK(tell("Volume")->hi == 1 && ui_near((float)tell("Volume")->number, .5f), "a slider with its range");
    CHECK(tell("Name")->flags & A11Y_CARET, "a cursor");
    a11y_do(win, tell("Press")->id, A11Y_CLICK, 0, 0, 0, NULL);
    step(.02); step(.02); step(.02); step(.02);
    CHECK(r_clicks == 1, "clicked once: %d", r_clicks);
    a11y_do(win, tell("Volume")->id, A11Y_SET, .8, 0, 0, NULL);
    step(.02); step(.02);
    CHECK(ui_near(r_vol, .8f), "set to %.2f", r_vol);
    a11y_do(win, tell("Name")->id, A11Y_FOCUS, 0, 0, 0, NULL);
    step(.02);
    CHECK(told_focus == tell("Name")->id && ui_has_focus(ui, ID("n")), "focused");
    r_about = true; ui_repaint(ui); step(.02);
    CHECK(told_focus == tell("Only words")->id && ui_has_focus(ui, ID("n")), "about the row the arrows are on");
    r_about = false; step(.02);
    CHECK(told_focus == tell("Name")->id, "and itself again");
    a11y_do(win, tell("Name")->id, A11Y_SELECT, 0, 0, 4, NULL);
    step(.02); step(.02);
    CHECK(tell("Name")->from == 0 && tell("Name")->to == 4, "selected %d to %d", tell("Name")->from, tell("Name")->to);
    type("Ana");
    CHECK(str_eq(r_name.p, "Ana Beridze"), "typed over it: %s", r_name.p);
    // Menus: the chosen entry has the focus, entries can be clicked, what lies behind is not told
    a11y_do(win, tell("Menu")->id, A11Y_CLICK, 0, 0, 0, NULL);
    settle(1);
    CHECK(str_eq(tell("Press")->role, "nothing") && str_eq(tell("Forward")->role, "menuitem") && tell("Forward")->parent, "only the menu is told");
    key(KEY_DOWN, 0);
    CHECK(told_focus == tell("Forward")->id, "the entry the keys are on");
    got = 0;
    a11y_do(win, tell("Reply")->id, A11Y_CLICK, 0, 0, 0, NULL);
    settle(1);
    CHECK(got == 1, "an entry clicked: %d", got);
    r_open = true;
    settle(1);
    CHECK(str_eq(tell("Sure?")->role, "dialog") && tell("Yes")->parent == tell("Sure?")->id, "a dialog with its buttons");
    a11y_do(win, tell("Yes")->id, A11Y_CLICK, 0, 0, 0, NULL);
    settle(1);
    CHECK(r_clicks == 101, "answered: %d", r_clicks);
    ui_toast(ui, "Archived", NULL, NULL, NULL);
    CHECK(str_eq(said, "Archived"), "a toast is spoken");
    reads = false;
}

// ── Splitters by keyboard ───────────────────────────────────────
static float side_w = 240, side_vol = .5f, side_off;
static int side_esc;
static void splitter_view(void) {
    ui_button(ui, ID("a"), rect(10, 10, 80, 32), 0, "A", 0);
    Rect r = rect(side_w - 1, 0, 2, ui->h);
    side_w = ui_splitter_to(ui, ID("side"), r, side_w, 200, 320, 240);
    ui_slider(ui, ID("vol"), rect(400, 20, 116, 24), &side_vol, 0, 1);
    if (ui_key(ui, KEY_ESC, 0)) side_esc++;
    Scroll o = ui_scroll_begin(ui, ID("bar"), rect(400, 100, 180, 180), 1000);
    side_off = *o.offset;
    ui_scroll_end(ui, &o);
    ui_access(ui, ID("side"), r, "splitter", "Width of the sidebar", NULL);
}
static void test_splitter(void) {
    reads = true;
    open_view(splitter_view, 600, 300, 1);
    key(KEY_TAB, 0); key(KEY_TAB, 0);
    CHECK(ui_has_focus(ui, ID("side")) && ui->s->focus_vis, "Tab comes to it");
    key(KEY_RIGHT, 0);
    CHECK(ui_near(side_w, 256), "to the right: %.0f", side_w);
    key(KEY_LEFT, MOD_SHIFT);
    CHECK(ui_near(side_w, 200), "a large step ends at the edge: %.0f", side_w);
    key(KEY_END, 0);
    CHECK(ui_near(side_w, 320), "the end: %.0f", side_w);
    key(KEY_HOME, 0);
    CHECK(ui_near(side_w, 200), "and the other: %.0f", side_w);
    const A11yNode *a = tell("Width of the sidebar");
    CHECK(str_eq(a->role, "splitter") && a->lo == 200 && a->hi == 320 && a->number == 200, "told with its range");
    a11y_do(win, a->id, A11Y_SET, 260, 0, 0, NULL);
    step(.02); step(.02);
    CHECK(ui_near(side_w, 260), "and set by a reader: %.0f", side_w);
    reads = false;
    // Esc while something is held puts it back, and is for nothing else
    move(260, 200); press(BTN_LEFT, 1); move(300, 200);
    CHECK(ui_near(side_w, 300), "dragged: %.0f", side_w);
    key(KEY_ESC, 0);
    CHECK(ui_near(side_w, 260) && !side_esc, "back where it was: %.0f, esc %d", side_w, side_esc);
    move(310, 200);
    release(BTN_LEFT, 1);
    CHECK(ui_near(side_w, 260), "and stays there: %.0f", side_w);
    move(458, 32); press(BTN_LEFT, 1); move(500, 32);
    CHECK(side_vol > .8f, "a slider: %.2f", side_vol);
    key(KEY_ESC, 0);
    release(BTN_LEFT, 1);
    CHECK(ui_near(side_vol, .5f) && !side_esc, "a slider goes back too: %.2f", side_vol);
    move(575, 120); press(BTN_LEFT, 1); move(575, 200);
    CHECK(side_off > 100, "a scroll bar: %.0f", side_off);
    key(KEY_ESC, 0); step(.02);
    release(BTN_LEFT, 1);
    CHECK(side_off == 0 && !side_esc, "a scroll bar goes back too: %.0f", side_off);
    key(KEY_ESC, 0);
    CHECK(side_esc == 1, "with nothing held Esc is the view's");
    move(260, 200); press(BTN_LEFT, 1); release(BTN_LEFT, 1); press(BTN_LEFT, 2); release(BTN_LEFT, 2); step(.02);
    CHECK(ui_near(side_w, 240), "a double click: the standard width: %.0f", side_w);
}

// ── A letter for screen readers ─────────────────────────────────
static Editor *letter;
static void letter_view(void) { editor_view(ui, ID("letter"), letter, rect(10, 10, 300, 200), (EditOpt){.placeholder = "Letter"}, NULL); }
static void test_letter_reader(void) {
    reads = true;
    letter = editor_new(true);
    editor_set_html(letter, "<div>First line</div><ul><li>გამარჯობა</li></ul>", -1);
    open_view(letter_view, 400, 300, 1);
    const A11yNode *a = tell("Letter");
    CHECK(str_eq(a->role, "text") && str_eq(a->value, "First line\nგამარჯობა"), "all of its text: %s", a->value);
    CHECK((a->flags & (A11Y_CARET | A11Y_MULTILINE)) == (A11Y_CARET | A11Y_MULTILINE) && !(a->flags & A11Y_READONLY), "how it is: %d", a->flags);
    CHECK(a->hint && str_starts(a->hint, "Escape, then Tab"), "the way out is told");
    ui_focus(ui, ID("letter"));
    key(KEY_END, MOD_CTRL);
    a = tell("Letter");
    CHECK(a->caret == 11 + 27 && a->from == a->to, "the cursor: %d", a->caret);
    key(KEY_LEFT, MOD_SHIFT);
    a = tell("Letter");
    CHECK(a->caret == 35 && a->from == 35 && a->to == 38, "a selection made backwards: %d, %d to %d", a->caret, a->from, a->to);
    a11y_do(win, a->id, A11Y_SELECT, 0, 6, 10, NULL);
    step(.02); step(.02);
    type("page");
    a = tell("Letter");
    CHECK(str_starts(a->value, "First page\n") && a->caret == 10, "typed where the reader put the cursor: %s, %d", a->value, a->caret);
    editor_free(letter);
    reads = false;
}

// ── Drag and drop ───────────────────────────────────────────────
static int dropped, over_target, files;
static bool shown_there;
static void drag_view(void) {
    Hit h = ui_hit(ui, ID("src"), rect(20, 20, 100, 40));
    if (h.dragging) ui_drag_begin(ui, "mail", &(int){42}, sizeof(int), "Hello", 3);
    if (h.clicked) dropped = -1;
    over_target = ui_drag_over(ui, rect(200, 20, 100, 100), "mail");
    if (shown_there) ui_drag_drawn(ui);
    size_t n;
    const int *v = ui_drop(ui, rect(200, 20, 100, 100), "mail", &n);
    if (v && n == sizeof *v) dropped = *v;
    const char *f = ui_drop(ui, rect(0, 100, 100, 100), "text/uri-list", &n);
    if (f) files = (int)n;
}
static void test_drag(void) {
    open_view(drag_view, 400, 300, 1);
    move(40, 40); press(BTN_LEFT, 1); move(80, 40); move(240, 60);
    CHECK(ui_dragging(ui, "mail") && over_target, "over the target");
    // Its label is beside the pointer, wherever that is, and never beyond the edge; or not there, when the target shows it
    static const float at[][2] = {{240, 60}, {390, 60}, {240, 290}, {398, 298}, {2, 2}};
    for (int i = 0; i < COUNT(at); i++) {
        move(at[i][0], at[i][1]);
        const Rect l = ui->s->drag.label_at;
        CHECK(l.w > 20 && l.x >= 0 && l.y >= 0 && l.x + l.w <= 400 && l.y + l.h <= 300 && !inside(l, at[i][0], at[i][1]), "the label at %.0f %.0f: %.0f %.0f %.0f %.0f", at[i][0], at[i][1], l.x, l.y, l.w, l.h);
    }
    shown_there = true;
    move(240, 61);
    CHECK(!ui->s->drag.label_at.w, "it is drawn where it would fall");
    shown_there = false;
    move(240, 60);
    release(BTN_LEFT, 1);
    CHECK(dropped == 42 && !ui_dragging(ui, "mail"), "dropped %d", dropped);
    dropped = 0;
    move(40, 40); press(BTN_LEFT, 1); move(240, 60); step(.02);
    key(KEY_ESC, 0);
    CHECK(!ui_dragging(ui, "mail"), "Esc calls it off");
    release(BTN_LEFT, 1);
    CHECK(!dropped, "nothing dropped");
    ev((Event){.type = EV_DRAG_OVER, .x = 50, .y = 150, .mimes = (const char *[]){"text/html", "text/uri-list", NULL}});
    step(.02);
    CHECK(ui_dragging(ui, "text/uri-list") && ui_dragging(ui, "text/*") && !ui_dragging(ui, "mail"), "a drag from outside");
    ev((Event){.type = EV_DROP, .x = 50, .y = 150, .mime = "text/uri-list", .data = "file:///a", .size = 9});
    step(.02);
    CHECK(files == 9 && !ui->s->drag.active, "files: %d", files);
}

// Our own drag, out of the window and in again; and others that say they are it
static int mine, on_target;
static void back_view(void) {
    size_t n;
    on_target = ui_drag_over(ui, rect(200, 20, 100, 100), "mail");
    const int *v = ui_drop(ui, rect(200, 20, 100, 100), "mail", &n);
    if (v) mine = n == sizeof *v ? *v : -1;
}
static void comes(const char *mime, bool own, bool drops, int says) {
    ev((Event){.type = EV_DRAG_OVER, .x = 250, .y = 60, .mimes = (const char *[]){mime, NULL}, .own = own});
    step(.02);
    if (drops) ev((Event){.type = EV_DROP, .x = 250, .y = 60, .mime = mime, .data = &says, .size = sizeof says, .own = own});
    else ev((Event){.type = EV_DRAG_LEAVE});
    step(.02); step(.02);
}
static void test_drag_back(void) {
    open_view(back_view, 400, 300, 1);
    const ClipItem item = {"application/x-ours-1", "", 0};
    drag_start(win, &item, 1, NULL, NULL, NULL);
    ui_drag_back(ui, "mail", "application/x-ours-1", &(int){42}, sizeof(int));
    mine = 0; comes("application/x-ours-1", false, true, 7);
    CHECK(!mine, "somebody else offers it under our name: %d", mine);
    comes("application/x-ours-2", true, true, 7);
    CHECK(!mine, "another name: %d", mine);
    comes("application/x-ours-1", true, false, 7);
    comes("application/x-ours-1", true, true, 7);
    CHECK(mine == 42, "ours, with what we remember and not what it brings: %d", mine);
    ev((Event){.type = EV_BUTTON, .button = BTN_LEFT, .x = -50, .y = 60}); // the drag is over
    step(.02); step(.02);
    mine = 0; comes("application/x-ours-1", true, true, 7);
    CHECK(!mine && !*ui->s->drag_back.kind, "forgotten: %d", mine);
}
// Something lies over a list in the same layer, and a drawer over both
static float under_x, under_y, under_z, over_y;
static bool covered, reached, slid, on_top;
static Rect slab;
static void cover_view(void) {
    float x, y;
    if (ui_wheel(ui, rect(0, 0, 400, 300), &x, &y)) under_x += x, under_y += y;
    under_x += ui_pan_x(ui, ID("side"), rect(0, 0, 400, 300), NULL);
    under_z *= ui_zoom(ui, ID("larger"), rect(0, 0, 400, 300));
    ui_ground(ui, ID("ground"), rect(0, 0, 400, 300));
    if (ui_drop(ui, rect(0, 0, 400, 300), "text/uri-list", NULL)) reached = true;
    ui_focusable(ui, ID("low"), rect(20, 20, 40, 20));
    if (covered) {
        ui_cover(ui, ID("slab"), rect(0, 0, 200, 300));
        if (ui_wheel(ui, rect(0, 100, 200, 100), NULL, &y)) over_y += fabsf(y);
        ui_focusable(ui, ID("high"), rect(20, 120, 40, 20));
        on_top = ui_drag_over(ui, rect(0, 100, 200, 100), "text/uri-list");
    }
    if (ui_drawer_begin(ui, ID("drawer"), &slid, rect(0, 0, 400, 300), 150, true, &slab)) ui_modal_end(ui);
}
static void hands_at(float x, float y) { // a wheel each way, with Ctrl, a pinch, and a file from outside
    move(x, y);
    ev((Event){.type = EV_SCROLL, .x = x, .y = y, .dy = 80}); step(.02); settle(.5);
    ev((Event){.type = EV_SCROLL, .x = x, .y = y, .dx = 80}); step(.02); step(.4); step(.02); // a wheel that rests has come to its end
    ev((Event){.type = EV_SCROLL, .x = x, .y = y, .dy = -80, .mods = MOD_CTRL}); step(.02); settle(.5);
    ev((Event){.type = EV_SCROLL, .x = x, .y = y, .dy = -35, .mods = MOD_CTRL, .touch = true}); step(.02); settle(.5);
    ev((Event){.type = EV_DRAG_OVER, .x = x, .y = y, .mimes = (const char *[]){"text/uri-list", NULL}}); step(.02); step(.02);
    ev((Event){.type = EV_DROP, .x = x, .y = y, .mime = "text/uri-list", .data = "file:///a", .size = 9}); step(.02); step(.02);
}
static void test_cover(void) {
    open_view(cover_view, 400, 300, 1);
    under_z = 1;
    hands_at(100, 50);
    CHECK(under_x != 0 && under_y != 0 && under_z > 1.1f && reached && ui_reaches(ui, ID("ground"), 100, 50), "free: %.0f %.0f %.2f %d", under_x, under_y, under_z, reached);
    covered = true;
    settle(.1);
    under_x = under_y = 0, under_z = 1, reached = false;
    hands_at(100, 50);
    CHECK(!under_x && !under_y && under_z == 1 && !reached && !ui_reaches(ui, ID("ground"), 100, 50), "covered: %.0f %.0f %.2f %d", under_x, under_y, under_z, reached);
    hands_at(100, 150);
    CHECK(!under_y && over_y != 0 && !reached, "what lies on it gets it: %.0f %.0f", under_y, over_y);
    hands_at(300, 50);
    CHECK(under_x != 0 && under_y != 0 && under_z > 1.1f && reached, "beside it: %.0f %.0f %.2f %d", under_x, under_y, under_z, reached);
    key(KEY_TAB, 0); key(KEY_TAB, 0);
    CHECK(ui_has_focus(ui, ID("high")), "Tab passes over what is hidden");
    slid = true;
    settle(.5);
    under_x = under_y = 0, under_z = 1, reached = false;
    hands_at(300, 50); // on the drawer
    CHECK(slid && ui_near(slab.x, 250) && !under_x && !under_y && under_z == 1 && !reached && !ui_reaches(ui, ID("ground"), 300, 50), "under the drawer: %.0f %.0f %.2f %d", under_x, under_y, under_z, reached);
    hands_at(220, 50); // on the dimmed rest
    CHECK(slid && !under_x && !under_y && under_z == 1 && !reached, "and beside it: %.0f %.0f %.2f %d", under_x, under_y, under_z, reached);
    click(220, 50);
    settle(.5);
    CHECK(!slid && ui_reaches(ui, ID("ground"), 220, 50), "a press there shuts it");
}
// What the keyboard presses knows nothing of the pointer
static Rect here;
static bool by_key;
static void keyed_view(void) {
    Hit h = ui_hit(ui, ID("pressed"), rect(20, 20, 100, 30));
    ui_focusable(ui, ID("pressed"), rect(20, 20, 100, 30));
    if (h.clicked) here = ui_here(ui), by_key = h.keyed;
}
static void test_keyed(void) {
    open_view(keyed_view, 400, 300, 1);
    click(60, 30);
    CHECK(!by_key && here.x == 60 && here.y == 30, "by hand: %d %.0f %.0f", by_key, here.x, here.y);
    move(350, 250);
    key(KEY_TAB, 0); key(KEY_SPACE, 0);
    CHECK(by_key && here.x == 20 && here.w == 100, "by key: %d %.0f %.0f", by_key, here.x, here.y);
}

// ── Values ──────────────────────────────────────────────────────
static Buf given;
static bool given_on = true, given_all;
static void given_view(void) { if (given_on) ui_field(ui, ID("given"), rect(10, 10, 200, 32), &given, (FieldOpt){.select_all_on_focus = given_all}); }
static void test_given(void) { // text that the view puts into a field: one goes on behind it, unless a press says where
    buf_str(&given, "nino");
    open_view(given_view, 300, 100, 1);
    ui_focus(ui, ID("given"));
    step(.02); step(.02);
    type("@a");
    CHECK(str_eq(given.p, "nino@a"), "behind it: %s", given.p);
    given.n = 0;
    buf_str(&given, "beka");
    step(.02);
    type("!");
    CHECK(str_eq(given.p, "beka!"), "also while it has the keyboard: %s", given.p);
    ui_focus(ui, 0);
    given.n = 0;
    buf_str(&given, "lia");
    step(.02);
    click(20, 26);
    type("x");
    CHECK(str_eq(given.p, "xlia"), "where the press was: %s", given.p);
    // Gone while it had the keyboard, and back for something else: a name to be typed over
    given_on = false; step(.02); step(.02);
    given.n = 0;
    buf_str(&given, "Receipts");
    given_on = given_all = true;
    ui_focus(ui, ID("given"));
    step(.02);
    type("Bills");
    CHECK(str_eq(given.p, "Bills"), "all of it is chosen: %s", given.p);
    buf_free(&given);
}
static int check_state = 2, seg, sel;
static float vol = .5f;
static const char *const three[] = {"Light", "Dark", "System"};
static void value_view(void) {
    ui_toggle(ui, ID("t"), rect(20, 20, 40, 32), &sw);
    ui_checkbox(ui, ID("c"), rect(100, 20, 120, 28), &check_state, "Check");
    ui_segmented(ui, ID("s"), rect(20, 70, 240, 32), three, 3, &seg);
    ui_select(ui, ID("p"), rect(20, 120, 160, 32), three, 3, &sel);
    ui_slider(ui, ID("v"), rect(20, 170, 116, 24), &vol, 0, 1);
}
static void test_values(void) {
    open_view(value_view, 400, 400, 1);
    click(40, 36); CHECK(sw, "switched on");
    click(110, 34); CHECK(check_state == 1, "mixed becomes on: %d", check_state);
    click(110, 34); CHECK(check_state == 0, "and off: %d", check_state);
    click(140, 86); CHECK(seg == 1, "segment %d", seg);
    key(KEY_TAB, 0);
    CHECK(ui_has_focus(ui, ID("s")) || ui_has_focus(ui, ID("p")), "tab from there");
    ui_set_focus(ui, ID("s"), true);
    key(KEY_RIGHT, 0); CHECK(seg == 2, "by arrow: %d", seg);
    key(KEY_RIGHT, 0); CHECK(seg == 2, "it ends there: %d", seg);
    click(100, 136); settle(1);
    click_name("System");
    CHECK(sel == 2, "selected %d", sel);
    ui_set_focus(ui, ID("p"), true);
    key(KEY_DOWN, 0); settle(1);
    key(KEY_UP, 0); key(KEY_ENTER, 0);
    CHECK(sel == 1, "by keyboard %d", sel);
    move(78, 182); press(BTN_LEFT, 1); move(103, 182); release(BTN_LEFT, 1);
    CHECK(vol > .74f && vol < .76f, "slider %.2f", vol);
}

// ── State ───────────────────────────────────────────────────────
static int gone_n;
static void on_gone(void *p_) { (void)p_; gone_n++; }
static void test_state(void) {
    open_view(NULL, 100, 100, 1);
    int *a = ui_state(ui, 7, sizeof *a);
    CHECK(*a == 0, "zeroed");
    *a = 5;
    for (Id i = 100; i < 5000; i++) *(Id *)ui_state(ui, i, 8) = i;
    CHECK(ui_state(ui, 7, sizeof *a) == (void *)a && *a == 5, "stays where it is while the table grows");
    bool ok = true;
    for (Id i = 100; i < 5000; i++) ok = ok && *(Id *)ui_state(ui, i, 8) == i;
    CHECK(ok, "all of them");
    ui_state_ex(ui, 9, 4, 10, on_gone);
    int n = ui->s->ntab;
    step(700);
    step(6);
    CHECK(gone_n == 1 && ui->s->ntab < n / 10, "what nobody uses is dropped: %d of %d left", ui->s->ntab, n);
}

// ── Pictures ────────────────────────────────────────────────────
static Buf g_empty, g_text, g_pass, g_multi;
static bool g_dialog;
static void label(float x, float y, const char *s) { ui_text(ui, rect(x, y, 300, 18), T_SMALL, ui->t->text2, -1, s); }
static void gallery(void) {
    const Theme *t = ui->t;
    dl_rect(ui->d, rect(0, 0, ui->w, ui->h), t->desk, 0);
    dl_rect(ui->d, rect(0, 0, 220, ui->h), t->ink, 0);
    // The side: how lists look on the window ground
    ui_button(ui, ID("compose"), rect(16, 16, 188, 32), IC_COMPOSE, "Compose", BTN_PRIMARY);
    const char *boxes[] = {"Inbox", "Starred", "Snoozed", "Sent", "Drafts", "Archive"};
    const Icon icons[] = {IC_INBOX, IC_STAR, IC_SNOOZE, IC_SEND, IC_DRAFT, IC_ARCHIVE};
    for (int i = 0; i < 6; i++) {
        Rect r = rect(8, 64 + 34 * (float)i, 204, 32);
        ui_button(ui, ID("box%d", i), r, icons[i], boxes[i], BTN_QUIET | BTN_LEFT_ALIGN | (i == 0 ? BTN_ON : 0));
        if (i == 0) ui_badge(ui, rect(r.x + r.w - 36, r.y, 28, 32), "12", true);
        if (i == 4) ui_badge(ui, rect(r.x + r.w - 36, r.y, 28, 32), "3", false);
    }
    float x = 24;
    ui_link(ui, ID("side link"), x, 300, T_BODY, "Add an account");
    ui_text(ui, rect(x, 316, 180, 18), T_TINY, t->text3, -1, "Synchronised 2 minutes ago");
    ui_progress(ui, rect(x, 344, 172, 4), .4f);
    ui_empty(ui, rect(0, 400, 220, 220), IC_INBOX, "All done", "New mail appears here by itself.");
    static int side_check = 1, side_mixed = 2, side_no;
    ui_checkbox(ui, ID("k1"), rect(x, 640, 180, 28), &side_no, "Unread only");
    ui_checkbox(ui, ID("k2"), rect(x, 668, 180, 28), &side_check, "Show previews");
    ui_checkbox(ui, ID("k3"), rect(x, 696, 180, 28), &side_mixed, "All accounts");

    x = 252;
    ui_text(ui, rect(x, 20, 500, 36), T_HERO, t->text, -1, "Letters from Tbilisi");
    ui_text(ui, rect(x, 60, 500, 26), T_TITLE, t->text, -1, "Thursday’s delivery, 24 December");
    ui_text(ui, rect(x, 90, 500, 22), T_HEAD, t->text, -1, "Nino Beridze and two others");
    ui_text(ui, rect(x, 114, 500, 22), T_READ, t->text, -1, "The parcel came this morning; thank you for everything.");
    ui_text(ui, rect(x, 138, 500, 18), T_BODY, t->text2, -1, "Second level: from Nino to me, with 3 attachments");
    ui_text(ui, rect(x, 158, 500, 16), T_SMALL, t->text3, -1, "Third level: 14:02, 48 KB");
    ui_text(ui, rect(x, 176, 500, 16), T_MONO, t->text2, -1, "Message-ID: <a81f@post.example>");

    float y = 208;
    float at = x;
    static const struct { const char *s; Icon ic; int f; } bs[] = {
        {"Send", IC_SEND, BTN_PRIMARY}, {"Reply", IC_REPLY, 0}, {"Archive", 0, 0}, {"Quiet", 0, BTN_QUIET}, {"On", IC_PIN, BTN_ON}, {"Delete", 0, BTN_DANGER}, {"Delete for good", 0, BTN_DANGER | BTN_PRIMARY}};
    for (int small = 0; small < 2; small++, y += 44 - 4 * (float)small, at = x)
        for (int i = 0; i < COUNT(bs); i++) {
            int f = bs[i].f | (small ? BTN_SMALL : 0);
            float w = ui_button_width(ui, bs[i].ic, bs[i].s, f);
            ui_button(ui, ID("b%d %d", small, i), rect(at, y, w, small ? 28 : 32), bs[i].ic, bs[i].s, f);
            at += w + 8;
        }
    ui_button(ui, ID("dis"), rect(at, y, 90, 32), IC_REPLY, "Reply", BTN_DISABLED);
    ui_button(ui, ID("dis2"), rect(at + 98, y, 90, 32), 0, "Send", BTN_DISABLED | BTN_PRIMARY);
    const Icon bar[] = {IC_ARCHIVE, IC_TRASH, IC_SNOOZE, IC_LABEL, IC_STAR_FILL, IC_MORE};
    const char *tips[] = {"Archive|e", "Delete|#", "Snooze|h", "Label|l", "Star|s", "More"};
    at += 204;
    for (int i = 0; i < 6; i++) ui_icon_button(ui, ID("i%d", i), rect(at + 34 * (float)i, y, 32, 32), bar[i], tips[i], i == 4 ? BTN_ON : i == 5 ? BTN_DISABLED : 0);

    y = 344;
    static int s1 = 1, s2;
    ui_segmented(ui, ID("seg"), rect(x, y, 260, 32), three, 3, &s1);
    ui_segmented(ui, ID("seg2"), rect(x + 276, y + 2, 200, 28), three, 2, &s2);
    ui_select(ui, ID("select"), rect(x + 492, y, 170, 32), three, 3, &sel);
    y += 48;
    static bool on = true, off;
    ui_toggle(ui, ID("on"), rect(x, y, 40, 32), &on);
    ui_toggle(ui, ID("off"), rect(x + 52, y, 40, 32), &off);
    ui_radio(ui, ID("r1"), rect(x + 116, y, 90, 32), true, "Reply");
    ui_radio(ui, ID("r2"), rect(x + 206, y, 100, 32), false, "Reply all");
    ui_slider(ui, ID("slider"), rect(x + 320, y, 160, 32), &vol, 0, 1);
    ui_spinner(ui, x + 516, y + 16, 8, t->text);
    ui_spinner(ui, x + 548, y + 16, 12, t->accent);
    ui_progress(ui, rect(x + 580, y + 14, 80, 4), -1);
    y += 48;
    ui_field(ui, ID("f1"), rect(x, y, 200, 32), &g_empty, (FieldOpt){.placeholder = "Search mail", .icon = IC_SEARCH});
    ui_field(ui, ID("f2"), rect(x + 212, y, 200, 32), &g_text, (FieldOpt){.placeholder = "Name", .clearable = true});
    ui_field(ui, ID("f3"), rect(x + 424, y, 200, 32), &g_pass, (FieldOpt){.placeholder = "Password", .password = true, .icon = IC_LOCK});
    y += 44;
    ui_field(ui, ID("f4"), rect(x, y, 412, 76), &g_multi, (FieldOpt){.placeholder = "Signature", .multiline = true});
    at = x + 424;
    Hit h;
    bool c;
    at += 8 + ui_chip(ui, ID("c1"), at, y, 0, "Family", 0xFFC8385A, false, &h, NULL);
    at += 8 + ui_chip(ui, ID("c2"), at, y, IC_LABEL, "Travel", 0xFF23806B, false, &h, NULL);
    ui_chip(ui, ID("c3"), at, y, IC_PERSON, "Nino Beridze", 0, true, &h, &c);
    at = x + 424;
    at += 8 + ui_chip(ui, ID("c4"), at, y + 32, IC_FILE_PDF, "itinerary.pdf", 0, true, &h, &c);
    ui_chip(ui, ID("c5"), at, y + 32, 0, "Work", 0xFF2C5F93, true, &h, &c);
    ui_keycaps(ui, x + 424, y + 62, 18, -1, "ctrl+shift+k");
    ui_keycaps(ui, x + 540, y + 62, 18, -1, "g i");
    ui_keycaps(ui, x + 600, y + 62, 18, -1, "enter");
    y += 92;
    // The sheet, with a list on it
    Rect sheet = rect(x, y, 412, ui->h - y - 24);
    dl_rect(ui->d, sheet, t->sheet, 10);
    Scroll s = ui_scroll_begin(ui, ID("rows"), sheet, 14 * 44 + 8);
    for (int i = 0; i < 14; i++) {
        Rect r = rect(sheet.x + 4, sheet.y + 4 + 44 * (float)i - *s.offset, sheet.w - 8, 44);
        Hit hh = ui_hit(ui, ID("row%d", i), r);
        if (hh.hover || i == 1) dl_rect(ui->d, r, i == 1 ? t->select : t->hover, 6);
        ui_text(ui, rect(r.x + 12, r.y + 5, 260, 18), i % 3 ? T_BODY : T_BODY_BOLD, t->text, -1, i % 2 ? "Ana Kapanadze" : "Giorgi Maisuradze");
        ui_text(ui, rect(r.x + 12, r.y + 22, 300, 16), T_SMALL, t->text2, -1, "About the tickets for Batumi in January, and the…");
        ui_text(ui, rect(r.x + r.w - 72, r.y + 5, 60, 18), T_SMALL, t->text2, 1, "14:02");
    }
    ui_scroll_end(ui, &s);
    label(x + 424, y, "Links and lines");
    ui_link(ui, ID("l"), x + 424, y + 36, T_BODY, "Show the original message");
    ui_separator(ui, rect(x + 424, y + 48, 220, 1));
    if (ui_button(ui, ID("menu b"), rect(x + 424, y + 60, 120, 28), IC_MORE, "More", BTN_SMALL)) ui_menu_open_rect(ui, ID("gm"), rect(x + 424, y + 60, 120, 28));
    ui_menu(ui, ID("gm"), items, 7, filter);
    Rect b;
    if (ui_popup_begin(ui, ID("gp"), 220, 120, &b)) {
        ui_text(ui, rect(b.x + 16, b.y + 12, 180, 22), T_BODY_BOLD, t->text, -1, "Remind me");
        ui_text(ui, rect(b.x + 16, b.y + 34, 180, 18), T_BODY, t->text2, -1, "If nobody answers by then");
        ui_button(ui, ID("pb"), rect(b.x + 16, b.y + 76, 90, 28), 0, "Tomorrow", BTN_SMALL);
        ui_button(ui, ID("pb2"), rect(b.x + 114, b.y + 76, 90, 28), 0, "Next week", BTN_SMALL);
        ui_popup_end(ui);
    }
    ui_confirm(ui, ID("gc"), &g_dialog, "Delete 3 messages for good?", "They are in the trash already. After this nobody can bring them back, not even from another device.", "Delete for good", true);
}
static void pictures(void) {
    buf_str(&g_text, "Nino Beridze");
    buf_str(&g_pass, "correct horse");
    buf_str(&g_multi, "With kind regards,\nGiorgi Maisuradze\nTbilisi");
    for (int dark = 0; dark < 2; dark++)
        for (int scale = 1; scale <= 2; scale++) {
            char n[64];
#define SHOT(what) (snprintf(n, sizeof n, "%s-%s-%d", what, dark ? "dark" : "light", scale), shot(n))
            ui_set_theme(dark);
            filter = false;
            g_dialog = false;
            open_view(gallery, 1000, 760, (float)scale);
            step(.3);
            SHOT("rest");
            // Hover, press, focus, a tooltip
            move(550, 224); press(BTN_LEFT, 1); step(.3);
            SHOT("pressed");
            release(BTN_LEFT, 1);
            click(560, 456); // a field
            Rect r;
            ui_scroll_to(ui, ID("rows"), 300, 40);
            step(.02); step(.3); step(.1);
            ev((Event){.type = EV_MOTION, .x = 659, .y = 640}); step(.02); step(.2);
            SHOT("typing");
            for (int i = 0; i < 9; i++) key(KEY_TAB, 0);
            ui_access_find(ui, "Snooze", "button", &r);
            move(r.x + 5, r.y + 5); step(.3); step(.6); step(.3);
            SHOT("focus");
            ui_toast(ui, "3 conversations archived", "Undo", on_undo, NULL);
            ui_toast_progress(ui, 3, "Uploading itinerary.pdf", .6f);
            ui_toast_for(ui, "Sent to Nino", "Undo", 10, on_undo, NULL);
            click_name("More");
            settle(.4);
            ui_access_find(ui, "Move to", "menuitem", &r);
            move(r.x + 40, r.y + 12); step(.2); step(.2); step(.2);
            SHOT("menu");
            key(KEY_ESC, 0); key(KEY_ESC, 0);
            filter = true;
            ui_menu_open(ui, ID("gm"), 300, 230);
            step(.02); type("re"); step(.3);
            SHOT("filter");
            key(KEY_ESC, 0); key(KEY_ESC, 0);
            ui_popup_open(ui, ID("gp"), rect(560, 250, 80, 28));
            step(.02); step(.3); step(.3);
            SHOT("popup");
            ui_popup_close(ui, ID("gp"));
            g_dialog = true;
            step(.02); step(.3); step(.3);
            SHOT("dialog");
        }
}

// ── The order of input ──────────────────────────────────────────
// Whatever comes in one frame ends as if there had been a frame, and a rest, after each event: random sessions of typing,
// clicks, Tab, Enter, shortcuts, menus, drags, pastes and an input method, once one event at a time and once all together
static struct { Buf to, name, ask, log; Editor *body; bool open, late, list, shut; int row, seq, focus_in; float vol, side, off; } o;
#define DID(...) (buf_fmt(&o.log, __VA_ARGS__), buf_str(&o.log, " "))
static void later(void *user) { (void)user; o.late = true; DID("late"); ui_repaint(ui); }
static void order_view(void) {
    if (ui_shortcut(ui, "ctrl+k")) o.open = true, DID("dialog"), ui_repaint(ui);
    if (ui_shortcut(ui, "ctrl+j")) loop_post(later, NULL);
    if (ui_shortcut(ui, "e")) DID("e:%s", o.to.n ? o.to.p : ""), o.row++;
    if (ui_shortcut(ui, "g i")) DID("gi");
    if (ui_shortcut(ui, "ctrl+enter")) DID("sent:%s|%s|%s", o.to.n ? o.to.p : "", o.name.n ? o.name.p : "", o.late ? "late" : "");
    if (ui_shortcut(ui, "c")) o.focus_in = 2, ui_repaint(ui); // the field gets the focus two frames later, as when a letter opens
    if (o.focus_in && !--o.focus_in) ui_focus(ui, ID("body"));
    else if (o.focus_in) ui_repaint(ui);
    // Someone to write to: a comma takes the name, a list offers completions and wants the arrows and Enter first
    Rect f = rect(10, 10, 200, 32), b;
    bool offers = o.list && ui_popup_is_open(ui, ID("offers"));
    if (offers && ui_key(ui, KEY_DOWN, 0)) o.row++;
    if (offers && ui_key(ui, KEY_ENTER, 0)) { DID("took%d:%s", o.row, o.to.p); o.to.n = 0; o.to.p[0] = 0; o.list = false; ui_popup_close(ui, ID("offers")); }
    if (!o.to.n && ui_has_focus(ui, ID("to")) && ui_key(ui, KEY_BACKSPACE, 0)) DID("chip-gone");
    int did = ui_field(ui, ID("to"), f, &o.to, (FieldOpt){.placeholder = "To"});
    if (did & FIELD_ENTER) DID("enter:%s", o.to.n ? o.to.p : "");
    if (did & FIELD_BLUR && o.to.n) { DID("left:%s", o.to.p); o.to.n = 0; o.to.p[0] = 0; }
    if (did & FIELD_ESC) DID("esc");
    if (did & FIELD_CHANGED) {
        char *comma = o.to.n ? strchr(o.to.p, ',') : NULL;
        if (comma) { DID("name:%.*s", (int)(comma - o.to.p), o.to.p); o.to.n = 0; o.to.p[0] = 0; }
        o.list = o.to.n > 1, o.row = 0;
        if (o.list) ui_popup_open(ui, ID("offers"), rect(20, 14, 4, 20));
        else ui_popup_close(ui, ID("offers"));
    }
    if (ui_popup_begin(ui, ID("offers"), 120, 60, &b)) {
        if (ui_hit(ui, ID("offer"), rect(b.x, b.y, 120, 30)).clicked) DID("offered:%s", o.to.p ? o.to.p : "");
        ui_popup_end(ui);
    } else o.list = false;
    ui_field(ui, ID("name"), rect(220, 10, 150, 32), &o.name, (FieldOpt){.placeholder = "Name", .select_all_on_focus = true});
    if (!o.shut) editor_view(ui, ID("body"), o.body, rect(10, 60, 200, 90), (EditOpt){.placeholder = "Body", .menu = true}, NULL);
    if (ui_button(ui, ID("send"), rect(10, 160, 80, 28), 0, "Send", 0)) {
        Buf t = {0};
        editor_text(o.body, &t);
        DID("send:%s|%s|%s", o.to.n ? o.to.p : "", o.name.n ? o.name.p : "", t.p ? t.p : "");
        buf_free(&t);
    }
    if (ui_button(ui, ID("fold"), rect(100, 160, 80, 28), 0, o.shut ? "Show" : "Fold", 0)) o.shut = !o.shut, DID("fold");
    ui_slider(ui, ID("vol"), rect(220, 60, 150, 24), &o.vol, 0, 1);
    o.side = ui_splitter_to(ui, ID("side"), rect(o.side - 1, 200, 2, 100), o.side, 200, 380, 250);
    // Rows: chosen, dragged onto Send, with a menu
    Scroll sc = ui_scroll_begin(ui, ID("rows"), rect(10, 200, 150, 100), 600);
    for (int i = 0; i < 20; i++) {
        Rect r = rect(10, 200 + (float)i * 30 - *sc.offset, 150, 30);
        if (r.y > 300 || r.y < 170) continue;
        Hit h = ui_hit(ui, ID("row%d", i), r);
        if (h.clicked) DID("row%d%s", i, h.clicks > 1 ? "!" : "");
        if (h.dragging && !ui_dragging(ui, "row")) ui_drag_begin(ui, "row", &i, sizeof i, "Row", 1);
        if (h.right_clicked) o.row = i, ui_menu_open(ui, ID("menu"), ui->mx, ui->my);
        if (ui_focus_visible(ui, ID("row%d", i))) ui_focus_ring(ui, r, 4);
    }
    o.off = *sc.offset;
    ui_scroll_end(ui, &sc);
    size_t n;
    const int *dropped_row = ui_drop(ui, rect(220, 100, 150, 80), "row", &n);
    if (dropped_row) DID("drop%d", *dropped_row);
    int id = ui_menu(ui, ID("menu"), items, 3, false);
    if (id) DID("menu%d-%d", id, o.row);
    if (ui_modal_begin(ui, ID("dialog"), &o.open, 200, 120, &b)) {
        if (ui_field(ui, ID("ask"), rect(b.x + 20, b.y + 20, 160, 32), &o.ask, (FieldOpt){.placeholder = "Ask"}) & FIELD_ENTER) DID("asked:%s", o.ask.n ? o.ask.p : ""), o.open = false;
        if (ui_button(ui, ID("ok"), rect(b.x + 20, b.y + 70, 80, 28), 0, "OK", 0)) DID("ok:%s", o.ask.n ? o.ask.p : ""), o.open = false;
        ui_modal_end(ui);
    }
    if (ui_key(ui, KEY_ESC, 0)) DID("view-esc");
}
enum { MOST_EVENTS = 400 };
static struct { Event e[MOST_EVENTS]; char text[MOST_EVENTS][8]; int n; } se;
static u32 dice;
static int roll(int n) { dice = dice * 1664525 + 1013904223; return (int)((dice >> 8) % (u32)n); }
static void add(Event e) { if (se.n < MOST_EVENTS) se.e[se.n++] = e; }
static void add_text(EventType t, const char *text) {
    if (se.n >= MOST_EVENTS) return;
    snprintf(se.text[se.n], sizeof se.text[0], "%s", text);
    add((Event){.type = t, .text = se.text[se.n], .cursor = (int)strlen(text)});
}
static void add_char(char c) {
    add((Event){.type = EV_KEY, .key = c, .down = true});
    add_text(EV_TEXT, (char[]){c, 0});
}
static void add_key(int k, int mods) { add((Event){.type = EV_KEY, .key = k, .mods = mods, .down = true}); }
static void place_of_interest(float *x, float *y) {
    static const float at[][2] = {{60, 26}, {290, 26}, {60, 80}, {150, 130}, {50, 174}, {140, 174}, {280, 72}, {250, 250}, {60, 215}, {60, 245}, {60, 280}, {290, 140}, {190, 150}, {210, 190}, {30, 60}};
    int i = roll(COUNT(at) + 2);
    if (i >= COUNT(at)) { *x = (float)roll(400); *y = (float)roll(320); }
    else { *x = at[i][0] + (float)roll(9); *y = at[i][1] + (float)roll(5); }
}
static void make_session(int parts, bool still) {
    static const char letters_[] = "abcegij,.-e* ";
    se.n = 0;
    for (int i = 0; i < parts; i++) {
        float x, y;
        place_of_interest(&x, &y);
        switch (roll(16)) {
        case 0: case 1: case 2: case 3: for (int k = roll(6); k >= 0; k--) add_char(letters_[roll((int)sizeof letters_ - (still ? 1 : 2))]); break;
        case 4: case 5: case 6: case 7: // a click, at times double, right, or with words right behind it
            add((Event){.type = EV_MOTION, .x = x, .y = y});
            for (int c = 1, most = roll(5) ? 1 : 2, b = roll(6) ? BTN_LEFT : BTN_RIGHT; c <= most; c++)
                for (int down = 1; down >= 0; down--) add((Event){.type = EV_BUTTON, .x = x, .y = y, .button = b, .down = down, .clicks = c});
            break;
        case 8: add_key(KEY_TAB, roll(3) ? 0 : MOD_SHIFT); break;
        case 9: add_key(KEY_ENTER, roll(3) ? 0 : MOD_CTRL); break;
        case 10: add_key((int[]){KEY_BACKSPACE, KEY_LEFT, KEY_ESC, KEY_DOWN, KEY_HOME, KEY_UP}[roll(still ? 6 : 3)], 0); break; // the last ones scroll, too
        case 11: add_key((int[]){'k', 'j', 'a', 'z', 'v', 'x'}[roll(6)], MOD_CTRL); break;
        case 12: { // pressed, moved, let go
            float tx, ty;
            place_of_interest(&tx, &ty);
            if (tx < 165 && ty > 195 && ty < 305) tx = 290, ty = 140; // what is carried to the edge of the rows scrolls them, for as long as it is there
            add((Event){.type = EV_MOTION, .x = x, .y = y});
            add((Event){.type = EV_BUTTON, .x = x, .y = y, .down = true, .clicks = 1});
            add((Event){.type = EV_MOTION, .x = tx, .y = ty});
            if (!roll(4)) add_key(KEY_ESC, 0);
            if (!roll(6)) { add((Event){.type = EV_LEAVE}); add((Event){.type = EV_BUTTON, .x = -10000, .y = -10000, .clicks = 1}); }
            else add((Event){.type = EV_BUTTON, .x = tx, .y = ty, .clicks = 1});
            break;
        }
        case 13: // two fingers over the rows; with momentum the end is a matter of time
            if (!still) { add_char('a'); break; }
            add((Event){.type = EV_MOTION, .x = 60, .y = 250});
            for (int k = roll(4); k >= 0; k--) add((Event){.type = EV_SCROLL, .x = 60, .y = 250, .dy = (float)(4 + roll(40)), .smooth = true});
            add((Event){.type = EV_SCROLL, .x = 60, .y = 250, .smooth = true, .stop = true});
            break;
        case 14: // what an input method sends at once
            if (!roll(2)) add_text(EV_PREEDIT, "");
            if (!roll(2)) add((Event){.type = EV_DELETE_AROUND, .before = 1});
            add_text(EV_TEXT, "ka");
            if (!roll(3)) { add_text(EV_PREEDIT, "ni"); add_text(EV_PREEDIT, ""); add_text(EV_TEXT, "n"); }
            break;
        case 15: add_char('g'); add_char(roll(3) ? 'i' : 'e'); break;
        }
    }
}
static void run_dry(void) { // until nothing waits and nothing moves
    for (int i = 0, calm = 0; i < 3000 && calm < 3; i++) {
        if (!win->again) fake += 1 / 60.0;
        if (win->redraw && !win->again) win_draw(win); // the loop draws the unseen ones
        loop_step(0);
        calm = win->redraw || ui->s->q.n ? 0 : calm + 1;
    }
}
static char *session(bool together, bool still, bool pour) {
    open_view(NULL, 400, 320, 1);
    buf_free(&o.to); buf_free(&o.name); buf_free(&o.ask); buf_free(&o.log);
    editor_free(o.body);
    memset(&o, 0, sizeof o);
    o.body = editor_new(true);
    o.vol = .5f, o.side = 250;
    ui->reduce_motion = still;
    ui->s->pour = pour;
    view = order_view;
    clip_set(&(ClipItem){"text/plain", "P,Q", 3}, 1);
    ui_repaint(ui);
    run_dry();
    for (int i = 0; i < se.n; i++) {
        ev(se.e[i]);
        if (!together) run_dry();
    }
    run_dry();
    Buf t = {0};
    editor_html(o.body, &t);
    int from, to_;
    editor_selection(o.body, &from, &to_);
    DID("\n   to %s, name %s, ask %s, body %s, %d..%d, focus %lx %d, vol %.3f, side %.0f, off %.0f, open %d, row %d, menu %d, waiting %d", o.to.n ? o.to.p : "", o.name.n ? o.name.p : "", o.ask.n ? o.ask.p : "", t.n ? t.p : "",
        from, to_, ui->s->focus, ui->s->focus_vis, (double)o.vol, (double)o.side, (double)o.off, o.open, o.row, ui_menu_is_open(ui, ID("menu")), ui->s->q.n);
    buf_free(&t);
    return xstrdup(o.log.p);
}
static void test_order(void) {
    const char *more = getenv("ROUNDS"), *seed = getenv("SEED");
    int first = seed ? atoi(seed) : 1, rounds = more ? atoi(more) : 150, wrong = 0;
    for (int i = first; i < first + rounds; i++) {
        dice = (u32)i * 7919;
        make_session(3 + roll(14), i % 2);
        char *one = session(false, i % 2, false), *all = session(true, i % 2, i % 3 == 0); // some with letters that go in together
        checks++;
        if (!str_eq(one, all) && wrong++ < 3) {
            bad++;
            printf("SEED=%d: %d events\n", i, se.n);
            for (int k = 0; k < se.n; k++) {
                const Event *e = &se.e[k];
                printf("%s", (const char *[]){"key", "text", "preedit", "delete", "move", "leave", "button", "scroll"}[e->type]);
                if (e->type == EV_KEY) printf(" %d+%d", e->key, e->mods);
                if (e->text) printf(" '%s'", e->text);
                if (e->type == EV_BUTTON) printf(" %d %s", e->button, e->down ? "down" : "up");
                if (e->type >= EV_MOTION) printf(" %.0f,%.0f", (double)e->x, (double)e->y);
                printf("; ");
            }
            printf("\n one by one: %s\n together:   %s\n", one, all);
        }
        free(one);
        free(all);
    }
    CHECK(!wrong, "%d of %d sessions depend on the frames", wrong, rounds);
    buf_free(&o.to); buf_free(&o.name); buf_free(&o.ask); buf_free(&o.log);
    editor_free(o.body);
    o.body = NULL;
}

// What waits when a window goes: all of it acts first, in its order
static int gone_at, asked_n;
static Buf at_end;
static void gone(void *user) { (void)user; gone_at++; editor_text(o.body, &at_end); }
static void asked_(void *user) { (void)user; asked_n++; }
static void quick_letters(int n) {
    for (int i = 0; i < n; i++) {
        char c[2] = {"abcdefghij klmnop,"[i % 18], 0};
        ev((Event){.type = EV_KEY, .key = c[0], .down = true});
        ev((Event){.type = EV_TEXT, .text = c});
    }
}
static void finish_view(void) {
    editor_view(ui, ID("body"), o.body, rect(10, 60, 300, 90), (EditOpt){0}, NULL);
    if (ui_shortcut(ui, "ctrl+enter")) editor_text(o.body, &o.log);
}
static void finish_begin(void) {
    open_view(NULL, 400, 320, 1);
    editor_free(o.body);
    o.body = editor_new(true);
    view = finish_view;
    ui_focus(ui, ID("body"));
    for (int i = 0; i < 5; i++) step(.02);
    gone_at = asked_n = 0;
    o.log.n = at_end.n = 0;
}
static bool right_letters(const Buf *b, int n) {
    for (int i = 0; i < n; i++) if ((size_t)i >= b->n || b->p[i] != "abcdefghij klmnop,"[i % 18]) return false;
    return b->n == (size_t)n;
}
static void test_finish(void) {
    finish_begin();
    CHECK(ui_finish(ui, gone, NULL) && ui_finish_all(gone, NULL), "nothing waits: go on");
    for (int n = 20; n <= 1260; n += 1240) {
        finish_begin();
        quick_letters(n);
        ev((Event){.type = EV_KEY, .key = KEY_ENTER, .mods = MOD_CTRL, .down = true});
        ev((Event){.type = EV_KEY, .key = KEY_BACKSPACE, .down = true});
        CHECK(!ui_finish(ui, gone, NULL) && !ui_finish(ui, gone, NULL) && !ui_finish_all(asked_, NULL), "%d letters wait", n);
        CHECK(!gone_at, "called from the loop, not at once");
        double t = now_s();
        for (int i = 0; i < 20000 && !gone_at; i++) { fake += .001; loop_step(0); }
        t = now_s() - t;
        loop_step(0); loop_step(0);
        CHECK(gone_at == 1 && asked_n == 1, "each once: %d, %d", gone_at, asked_n);
        CHECK(right_letters(&o.log, n) && at_end.n == (size_t)n - 1, "%d letters, the shortcut and what came after it, in %.0f ms: %zu, %zu", n, t * 1000, o.log.n, at_end.n);
        CHECK(!win->rush && ui->s->q.n == 0, "and the window could stay");
    }
    // At once, when the loop will not run again
    finish_begin();
    quick_letters(500);
    ui_finish_now();
    editor_text(o.body, &at_end);
    CHECK(right_letters(&at_end, 500), "%zu of 500", at_end.n);
    // The window goes on its way: nobody is called for it, and who waits for all does not wait for ever
    finish_begin();
    quick_letters(20);
    CHECK(!ui_finish(ui, gone, NULL) && !ui_finish_all(asked_, NULL), "waits");
    open_view(NULL, 400, 320, 1);
    for (int i = 0; i < 20; i++) loop_step(0);
    CHECK(!gone_at && asked_n == 1, "gone: %d, all quiet: %d", gone_at, asked_n);
    // Into another window
    finish_begin();
    Window *w2 = win_open("other", 300, 200, 100, 100, on_event, NULL);
    UI *old = ui_new(w2);
    ui_event(old, &(Event){.type = EV_MOTION, .x = 5, .y = 5});
    for (int i = 0; i < 3; i++) {
        ui_event(old, &(Event){.type = EV_KEY, .key = 'x', .down = true});
        ui_event(old, &(Event){.type = EV_TEXT, .text = "x"});
    }
    ui_take_over(ui, old);
    ui_free(old);
    win_close(w2);
    settle(1);
    editor_text(o.body, &at_end);
    CHECK(str_eq(at_end.p, "xxx"), "taken over: %s", at_end.p);
    editor_free(o.body);
    o.body = NULL;
    buf_free(&o.log);
    buf_free(&at_end);
}

int main(void) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    char dir[] = "/tmp/fosta-ui-XXXXXX";
    shots = getenv("SHOTS");
    if (!mkdtemp(dir)) return 1;
    if (!shots) shots = dir;
    setenv("HOME", dir, 1);
    setenv("XDG_CONFIG_HOME", dir, 1);
    setenv("XDG_CACHE_HOME", dir, 1);
    if (!plat_init(true)) return 1;
    font_init();
    ui_clock = clock_fake;
    test_contrast();
    test_accent();
    test_press();
    test_focus();
    test_menu();
    test_tall_menu();
    test_modal();
    test_wary();
    test_above();
    test_in_popup();
    test_toast_place(); test_toast_fate(); test_toast_menu(); test_toast_buttons(); test_toast_aimed();
    test_popup();
    test_hold();
    test_scroll();
    test_bar_rests();
    test_nested();
    test_scroll_zero();
    test_cull();
    test_tools();
    test_pan();
    test_zoom();
    test_whole();
    test_tooltip();
    test_toast();
    test_drag();
    test_drag_back();
    test_cover();
    test_keyed();
    test_values();
    test_touch();
    test_menu_key();
    test_leaving();
    test_label();
    test_reader();
    test_splitter();
    test_letter_reader();
    test_state();
    test_given();
    test_order();
    test_finish();
    pictures();
    ui_free(ui);
    win_close(win);
    plat_shutdown();
    render_shutdown();
    Buf *all[] = {&words, &name, &to, &g_empty, &g_text, &g_pass, &g_multi, &pw1, &pw2, &r_name, &r_pass, &pick_text};
    for (int i = 0; i < COUNT(all); i++) buf_free(all[i]);
    char cmd[64];
    snprintf(cmd, sizeof cmd, "rm -rf %s", dir);
    if (system(cmd)) bad++;
    printf("%d checks, %d bad\n", checks, bad);
    return bad != 0;
}
