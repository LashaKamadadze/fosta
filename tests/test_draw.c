// uses: base/base.c draw/*.c font/*.c
// Pictures go to $B/shots with SHOTS=dir (the default is next to the program).
//   test_draw          checks and showcase
//   test_draw bench    timings
#include "draw/draw.h"
#include "draw/cmd.h"
#include <math.h>
#include <sys/stat.h>
#include <time.h>

static int failed;
#define CHECK(c, ...) do { if (!(c)) { failed++; printf("FAILED %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); puts(""); } } while (0)
static char shots[512];

typedef struct { u32 *px; int w, h; } Pic;
static Pic pic(int w, int h) { return (Pic){xcalloc((size_t)(w * h), 4), w, h}; }
static void save(Pic p, const char *name) {
    char path[700];
    snprintf(path, sizeof path, "%s/%s.png", shots, name);
    CHECK(png_write(path, p.px, p.w, p.h, p.w), "cannot write %s", path);
}
static int draw(DrawList *d, Target *t, Pic p, IRect *dmg, int max) { return dl_render(d, t, p.px, p.w, p.h, p.w, dmg, max); }
static void draw_new(DrawList *d, Pic p) {
    Target *t = target_new();
    IRect r[8];
    draw(d, t, p, r, 8);
    target_free(t);
}
static TextStyle ty(float size, int weight) { return (TextStyle){.size = size, .weight = (u16)weight, .family = size >= 20 ? FAM_DISPLAY : FAM_UI}; }

typedef struct { Color ink, desk, sheet, text, text2, line, link; } Look;
static const Look looks[2] = {
    {0xFFE9EDF1, 0xFFF5F7F9, 0xFFFFFFFF, 0xFF17202C, 0xFF56606C, 0x1A17202C, 0xFF1C5C9E},
    {0xFF17202C, 0xFF1D2836, 0xFF263445, 0xFFEDF1F5, 0xFFA9B2BC, 0x1FEDF1F5, 0xFF7FB2EE},
};
static const struct { const char *name, *mail, *letters; } people[] = {
    {"Nino Beridze", "nino@example.ge", "NB"}, {"Ana Kapanadze", "ana.k@example.org", "AK"}, {"Giorgi Lomidze", "giorgi@example.com", "GL"},
    {"Mariam", "mariam@example.net", "M"}, {"ლუკა", "levan@example.ge", "ლ"}, {"Tom Fischer", "tom@fischer.example", "TF"},
    {"Weekly digest", "news@digest.example", "WD"}, {"Post office", "info@post.example", "PO"}, {"Ingrid Quist", "iq@example.se", "IQ"},
    {"Ömer Ünal", "omer@example.tr", "ÖÜ"}, {"Wim Wolters", "ww@example.nl", "WW"}, {"Jill Ito", "jill@example.jp", "JI"},
};
static Image *picture;
static i64 when = 1798106520; // 24 December 2026, 11:22 in UTC

// Something like the real window, so that every command is used the way views use it
static void window(DrawList *d, float w, float h, float scale, const Look *k, int hover, float scroll, float cancel) {
    bool dark = k == &looks[1];
    dl_begin(d, w, h, scale);
    Rect all = rect(0, 0, w, h);
    dl_rect(d, all, k->ink, 0);
    Rect side = cut_left(&all, 200), list = cut_left(&all, 360);
    dl_rect(d, list, k->desk, 0);
    dl_rect(d, rect(list.x, 0, 1, h), k->line, 0);
    dl_rect(d, rect(list.x + list.w, 0, 1, h), k->line, 0);
    side = inset(side, 12, 12);
    Rect compose = cut_top(&side, 40);
    dl_rect(d, compose, 0xFFFFCB2E, 6);
    dl_icon(d, IC_COMPOSE, compose.x + 12, compose.y + 11, 18, 0xFF17202C);
    dl_label(d, ty(14, 600), rect(compose.x + 40, compose.y, 120, 40), -1, 0xFF17202C, "Compose", -1);
    static const struct { Icon ic; const char *s, *n; } boxes[] = {{IC_INBOX, "Inbox", "12"}, {IC_STAR, "Starred", ""}, {IC_SNOOZE, "Snoozed", "3"},
        {IC_SEND, "Sent", ""}, {IC_DRAFT, "Drafts", "2"}, {IC_ARCHIVE, "Archive", ""}, {IC_SPAM, "Spam", ""}, {IC_TRASH, "Trash", ""}, {IC_CALENDAR, "Calendar", ""}, {IC_CONTACTS, "Contacts", ""}};
    cut_top(&side, 12);
    for (int i = 0; i < COUNT(boxes); i++) {
        Rect r = cut_top(&side, 32);
        if (i == 0 || i == hover - 100) dl_rect(d, r, with_alpha(k->text, i ? 0.05f : 0.09f), 6);
        dl_icon(d, boxes[i].ic, r.x + 10, r.y + 7, 18, i ? k->text2 : k->text);
        dl_label(d, ty(14, i ? 400 : 600), rect(r.x + 38, r.y, 100, 32), -1, k->text, boxes[i].s, -1);
        dl_label(d, ty(12, 500), rect(r.x + 100, r.y, r.w - 110, 32), 1, k->text2, boxes[i].n, -1);
    }
    dl_label(d, ty(20, 600), rect(list.x + 16, 0, 200, 56), -1, k->text, "Inbox", -1);
    dl_push_clip(d, rect(list.x + 1, 56, list.w - 1, h - 56), 0);
    dl_push_offset(d, 0, -scroll);
    for (int i = 0; i < 40; i++) {
        Rect r = rect(list.x + 8, 56 + (float)i * 76, list.w - 16, 76);
        if (i == hover) dl_rect(d, r, with_alpha(k->text, 0.05f), 8);
        if (i == 1) dl_rect(d, r, with_alpha(k->text, 0.09f), 8);
        int p = i % COUNT(people);
        dl_stamp(d, rect(r.x + 10, r.y + 12, 36, 36), people[p].mail, people[p].letters, i % 3 ? 1 : 0, when - i * 5000, NULL, dark);
        dl_label(d, ty(14, i % 3 ? 400 : 600), rect(r.x + 58, r.y + 8, 180, 20), -1, k->text, people[p].name, -1);
        dl_label(d, ty(12, 400), rect(r.x + 200, r.y + 8, r.w - 212, 20), 1, k->text2, "14:02", -1);
        dl_label(d, ty(14, i % 3 ? 400 : 500), rect(r.x + 58, r.y + 28, r.w - 70, 20), -1, k->text, "Tickets for the night train to Zugdidi, and the hotel", -1);
        dl_label(d, ty(13, 400), rect(r.x + 58, r.y + 48, r.w - 70, 18), -1, k->text2, "I booked the two lower berths; the conductor said we should be there by nine at the latest", -1);
        dl_rect(d, rect(r.x + 58, r.y + 75, r.w - 70, 1), k->line, 0);
    }
    dl_pop_offset(d);
    dl_pop_clip(d);
    Rect page = inset(all, 24, 0);
    cut_top(&page, 56);
    cut_bottom(&page, 24);
    dl_shadow(d, page, 10, 24, 6, dark ? 0x60000000 : 0x2617202C);
    dl_rect(d, page, k->sheet, 10);
    Rect in = inset(page, 32, 28);
    dl_paragraph(d, ty(28, 600), rect(in.x, in.y, in.w - 140, 80), 36, 2, k->text, "Tickets for the night train to Zugdidi", -1);
    dl_stamp(d, rect(in.x + in.w - 96, in.y, 96, 96), people[0].mail, people[0].letters, cancel, when, NULL, dark);
    dl_label(d, ty(14, 500), rect(in.x, in.y + 84, 300, 20), -1, k->text, "Nino Beridze to me", -1);
    dl_paragraph(d, (TextStyle){.size = 16, .weight = 400}, rect(in.x, in.y + 132, MIN(in.w, 600), 600), 26, 0, k->text,
        "Hello,\n\nI booked the two lower berths; the conductor said we should be there by nine at the latest, because the "
        "platform changes at the last minute more often than not. გამარჯობა, ხვალ გნახავ სადგურზე! Привет, увидимся завтра. "
        "Bring something to eat, https://example.org/a/rather/long/address/that/does/not/break/anywhere/nicely?at=all and a book.\n\nNino", -1);
    if (picture) dl_image(d, picture, 0, rect(in.x, in.y + 400, 240, 160), 10, 1);
}

static void shapes(DrawList *d, float scale, const Look *k) {
    dl_begin(d, 640, 480, scale);
    dl_rect(d, rect(0, 0, 640, 480), k->ink, 0);
    for (int i = 0; i < 6; i++) {
        Rect r = rect(20 + (float)i * 100, 20, 80, 50);
        dl_rect(d, r, 0xFFFFCB2E, (float)i * 5);
        dl_border(d, rect(r.x, 90, 80, 50), k->text, (float)i * 5, i < 3 ? 1 : 2);
    }
    for (int i = 0; i < 6; i++) {
        Rect r = rect(20 + (float)i * 100, 170, 80, 50);
        dl_shadow(d, r, 10, 4 + (float)i * 8, 2 + (float)i, k == looks ? 0x4017202C : 0x80000000);
        dl_rect(d, r, k->sheet, 10);
    }
    dl_gradient(d, rect(20, 260, 180, 80), 0xFF2C5F93, 0xFF17202C, 10);
    dl_gradient(d, rect(220, 260, 180, 80), 0x00FFCB2E, 0xFFFFCB2E, 10);
    dl_gradient(d, rect(420, 260, 200, 80), 0xFF1D2836, 0xFF202B3A, 0);
    for (int i = 0; i < 8; i++) {
        dl_circle(d, 40 + (float)i * 30, 380, 2 + (float)i * 1.5f, k->link);
        dl_arc(d, 290 + (float)i * 40, 380, 14, 1 + (float)i * 0.5f, 0, (float)(i + 1) / 8, k->text);
        float a = (float)i / 8 * (float)M_PI;
        dl_line(d, 60 - 30 * cosf(a), 440 - 30 * sinf(a), 60 + 30 * cosf(a), 440 + 30 * sinf(a), 1.5f, k->text);
    }
    dl_push_clip(d, rect(120, 410, 120, 60), 30);
    dl_gradient(d, rect(120, 410, 120, 60), 0xFFC8385A, 0xFF7B4A8E, 0);
    dl_label(d, ty(20, 600), rect(100, 410, 160, 60), 0, 0xFFFFFFFF, "Clipped text", -1);
    dl_pop_clip(d);
    dl_push_zoom(d, 330, 440, 0.8f);
    dl_push_alpha(d, 0.7f);
    dl_rect(d, rect(270, 410, 120, 60), k->sheet, 10);
    dl_border(d, rect(270, 410, 120, 60), k->text, 10, 1);
    dl_label(d, ty(14, 500), rect(270, 410, 120, 60), 0, k->text, "Zoomed", -1);
    dl_pop_alpha(d);
    dl_pop_zoom(d);
    if (picture) {
        dl_image(d, picture, 0, rect(420, 410, 90, 60), 8, 1);
        dl_image(d, picture, 0, rect(530, 410, 90, 60), 30, 0.5f);
    }
}

static void icons(DrawList *d, Pic *out, float size, float scale, const Look *k) {
    int cols = 12, rows = (IC_COUNT - 1 + cols - 1) / cols;
    float cell = size + 20, w = cell * (float)cols, h = cell * (float)rows;
    *out = pic((int)ceilf(w * scale), (int)ceilf(h * scale));
    dl_begin(d, w, h, scale);
    dl_rect(d, rect(0, 0, w, h), k->sheet, 0);
    for (int i = 1; i < IC_COUNT; i++) dl_icon(d, i, (float)((i - 1) % cols) * cell + 10, (float)((i - 1) / cols) * cell + 10, size, k->text);
    draw_new(d, *out);
}
static void stamps(DrawList *d, Pic *out, float size, float scale, const Look *k, float cancel) {
    int cols = MIN(12, (int)(1100 / (size * 1.6f)));
    int rows = size < 80 ? 2 : 1;
    float cell = floorf(size * 1.6f), w = cell * (float)cols, h = cell * (float)rows;
    *out = pic((int)ceilf(w * scale), (int)ceilf(h * scale));
    dl_begin(d, w, h, scale);
    dl_rect(d, rect(0, 0, w, h), k->sheet, 0);
    for (int i = 0; i < cols * rows; i++) {
        int p = i % COUNT(people);
        char seed[64];
        snprintf(seed, sizeof seed, "%s%d", people[p].mail, i / COUNT(people));
        dl_stamp(d, rect((float)(i % cols) * cell + floorf(cell - size) / 2, (float)(i / cols) * cell + floorf(cell - size) / 2, i % 4 == 3 ? size : roundf(size * .83f), size), seed, people[p].letters,
                 cancel, when - i * 40000, NULL, k == &looks[1]);
    }
    draw_new(d, *out);
}

static void small_text(DrawList *d, Pic *out, float scale, const Look *k) {
    *out = pic((int)(760 * scale), (int)(250 * scale));
    dl_begin(d, 760, 250, scale);
    dl_rect(d, rect(0, 0, 760, 250), k->desk, 0);
    dl_rect(d, rect(380, 0, 380, 250), k->sheet, 0);
    static const float sizes[] = {11, 12, 13, 14, 16};
    for (int side = 0; side < 2; side++) {
        float x = 12 + (float)side * 380, y = 20;
        for (int i = 0; i < COUNT(sizes); i++) {
            dl_text(d, ty(sizes[i], 400), x, y, k->text, "Me again, before dinner. Bring the key 0123", -1);
            dl_text(d, ty(sizes[i], side ? 600 : 400), x, y + 18, side ? k->text : k->text2, "Backup of kvali-files finished; მოწერე ხვალ", -1);
            y += 38;
        }
        dl_text(d, ty(14, 400), x, y + 6, k->text, "x\u030c a\u0323\u0304 e\u0302\u0301 o\u0308\u0304 \u05e9\u05b8\u05dc\u05d5\u05b9\u05dd \u0628\u0650\u0633\u0652\u0645\u0650 \u0915\u094d\u0937\u093f \u0e17\u0e35\u0e48", -1);
        dl_text(d, ty(14, 500), x + 200, y + 6, k->link, "A link in the text", -1);
    }
    draw_new(d, *out);
}
static void landing(DrawList *d, Pic *out, float scale, const Look *k) { // the postmark coming down; stamps with a photo
    *out = pic((int)(1200 * scale), (int)(280 * scale));
    dl_begin(d, 1200, 280, scale);
    dl_rect(d, rect(0, 0, 1200, 280), k->sheet, 0);
    for (int i = 0; i < 9; i++) {
        float c = (float)i / 8;
        dl_stamp(d, rect(20 + (float)i * 130, 20, 88, 106), "nino@example.ge", "NB", c, when, NULL, k == &looks[1]);
        dl_stamp(d, rect(30 + (float)i * 60, 150, 36, 43), "nino@example.ge", "NB", c, when, NULL, k == &looks[1]);
        dl_push_zoom(d, 600 + (float)i * 60, 170, 0.6f + c * 0.5f);
        dl_stamp(d, rect(582 + (float)i * 60, 150, 36, 43), "ana.k@example.org", "AK", 1, when, NULL, k == &looks[1]);
        dl_pop_zoom(d);
        if (i < 4) dl_stamp(d, rect(20 + (float)i * 130, 210, i & 1 ? 36 : 56, i & 1 ? 43 : 67), "x@example.ge", "", i < 2 ? 0 : 1, 0, picture, k == &looks[1]);
        dl_stamp(d, rect(560 + (float)i * 50, 220, 18 + (float)(i / 3) * 2, 22 + (float)(i / 3) * 2), people[i].mail, people[i].letters, i % 3 ? 1 : 0, 0, NULL, k == &looks[1]);
    }
    draw_new(d, *out);
}

// ── Checks ──────────────────────────────────────────────────────
static u32 rng = 12345;
static u32 rnd(void) { rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return rng; }
static float rf(float lo, float hi) { return lo + (hi - lo) * (float)(rnd() % 10000) / 10000; }

typedef struct { int kind; Rect r; Color c, c2; float a, b; } Thing;
static Thing thing(float w, float h) {
    return (Thing){(int)(rnd() % 14), rect(rf(-40, w), rf(-40, h), rf(0, rnd() % 4 ? 90 : w), rf(0, rnd() % 4 ? 60 : h)),
                   rnd() | (rnd() % 2 ? 0xFF000000 : 0), rnd(), rf(0, 30), rf(0, 1)};
}
static void things(DrawList *d, const Thing *t, int n, float w, float h, float scale) {
    dl_begin(d, w, h, scale);
    dl_rect(d, rect(0, 0, w, h), 0xFF1D2836, 0);
    int clips = 0;
    for (int i = 0; i < n; i++, t++) {
        Rect r = t->r;
        switch (t->kind) {
        case 0: case 1: dl_rect(d, r, t->c, t->a); break;
        case 2: dl_border(d, r, t->c, t->a, 1 + t->b * 4); break;
        case 3: dl_gradient(d, r, t->c, t->c2, t->a); break;
        case 4: dl_shadow(d, r, t->a, t->a * t->b * 2, t->b * 6, t->c); break;
        case 5: dl_line(d, r.x, r.y, r.x + r.w, r.y + r.h, t->b * 5 + 0.2f, t->c); break;
        case 6: dl_circle(d, r.x, r.y, t->a, t->c); break;
        case 7: dl_arc(d, r.x, r.y, t->a + 2, t->b * 6 + 0.5f, t->b, t->b + t->a / 25, t->c); break;
        case 8: dl_image(d, picture, 0, r, t->a, t->b); break;
        case 9: dl_push_clip(d, r, t->b > 0.5f ? t->a : 0); clips++; break;
        case 10: dl_text(d, ty(10 + t->a, 500), r.x, r.y, t->c, "Postmark, ფოსტა", -1); break;
        case 11: dl_icon(d, 1 + (int)(t->c2 % (IC_COUNT - 1)), r.x, r.y, 12 + t->a, t->c); break;
        case 12: dl_stamp(d, rect(r.x, r.y, 24 + t->a * 2, 24 + t->a * 2), "someone", "S", t->b, when, NULL, true); break;
        case 13:
            dl_push_zoom(d, r.x, r.y, 0.5f + t->b);
            dl_rect(d, r, t->c, t->a);
            dl_label(d, ty(13, 400), r, 0, t->c2, "Zoomed text", -1);
            dl_pop_zoom(d);
            break;
        }
        if (clips && t->b < 0.2f) dl_pop_clip(d), clips--;
    }
}
#ifdef __SANITIZE_ADDRESS__
enum { ROUNDS = 4, FRAMES = 14 };
#else
enum { ROUNDS = 12, FRAMES = 40 };
#endif
static void check_partial(void) {
    static const float scales[] = {1, 1.25f, 1.5f, 2};
    DrawList *d = dl_new(), *fresh = dl_new();
    for (int round = 0; round < ROUNDS; round++) {
        float scale = scales[round % 4], w = 420, h = 330;
        Pic buf[3], whole = pic((int)roundf(w * scale), (int)roundf(h * scale)), shown = pic(whole.w, whole.h);
        Target *t[3];
        for (int i = 0; i < 3; i++) buf[i] = pic(whole.w, whole.h), t[i] = target_new();
        Thing list[60];
        int n = 60, bad = 0, uncovered = 0, wild = 0;
        for (int i = 0; i < n; i++) list[i] = thing(w, h);
        for (int f = 0; f < FRAMES; f++) {
            for (int c = (int)(rnd() % 3); c-- > 0;) list[rnd() % (u32)n] = thing(w, h);
            if (f % 11 == 10) target_forget(t[f % 3]), memset(buf[f % 3].px, 0x55, (size_t)(whole.w * whole.h) * 4);
            int b = (int)(rnd() % 3); // buffers come back in any order
            IRect dmg[6];
            things(d, list, n, w, h, scale);
            int nd = draw(d, t[b], buf[b], dmg, 6);
            things(fresh, list, n, w, h, scale);
            draw_new(fresh, whole);
            bad += memcmp(whole.px, buf[b].px, (size_t)(whole.w * whole.h) * 4) != 0;
            CHECK(nd <= 6, "%d damage rectangles", nd);
            for (int i = 0; i < nd; i++) wild += dmg[i].x < 0 || dmg[i].y < 0 || dmg[i].w <= 0 || dmg[i].h <= 0 || dmg[i].x + dmg[i].w > whole.w || dmg[i].y + dmg[i].h > whole.h;
            for (int y = 0; y < whole.h; y++)
                for (int x = 0; x < whole.w; x++) {
                    if (shown.px[y * whole.w + x] == whole.px[y * whole.w + x]) continue;
                    bool in = false;
                    for (int i = 0; i < nd; i++) in |= x >= dmg[i].x && y >= dmg[i].y && x < dmg[i].x + dmg[i].w && y < dmg[i].y + dmg[i].h;
                    uncovered += !in;
                }
            memcpy(shown.px, whole.px, (size_t)(whole.w * whole.h) * 4);
        }
        CHECK(!bad, "round %d: %d partial frames differ from full ones", round, bad);
        CHECK(!uncovered, "round %d: %d changed pixels outside the damage", round, uncovered);
        CHECK(!wild, "round %d: %d damage rectangles outside the window", round, wild);
        IRect one;
        things(d, list, n, w, h, scale);
        CHECK(draw(d, t[0], buf[0], &one, 1) == 0, "an unchanged frame has damage");
        for (int i = 0; i < 3; i++) free(buf[i].px), target_free(t[i]);
        free(whole.px); free(shown.px);
    }
    dl_free(d); dl_free(fresh);
}
static void check_exact(void) {
    DrawList *d = dl_new();
    Pic p = pic(200, 200);
    // The sum of the coverage of a disc is its area
    for (float r = 1; r < 90; r = r * 1.37f + 0.21f) {
        dl_begin(d, 200, 200, 1);
        dl_circle(d, 100.3f, 99.6f, r, 0xFFFFFFFF);
        draw_new(d, p);
        double sum = 0;
        for (int i = 0; i < 200 * 200; i++) sum += (p.px[i] >> 24) / 255.0;
        double want = M_PI * r * r;
        CHECK(fabs(sum - want) < 0.02 * r + 0.05, "disc of radius %.2f covers %.3f, not %.3f", r, sum, want);
        dl_begin(d, 200, 200, 1);
        dl_border(d, rect(10, 10, 180, 180), 0xFFFFFFFF, r, 3);
        draw_new(d, p);
        sum = 0;
        for (int i = 0; i < 200 * 200; i++) sum += (p.px[i] >> 24) / 255.0;
        double in = MAX(r - 3, 0);
        want = 180 * 180 - 174 * 174 - (4 - M_PI) * (r * r - in * in);
        CHECK(fabs(sum - want) < 0.2 + 0.02 * r, "border of radius %.2f covers %.3f, not %.3f", r, sum, want);
    }
    // Hairlines are one full pixel at every scale below two
    for (float s = 1; s < 2; s += 0.25f) {
        dl_begin(d, 100, 100, s);
        dl_rect(d, rect(3.3f, 5.7f, 40, 1), 0xFFFFFFFF, 0);
        draw_new(d, p);
        int full = 0, part = 0;
        for (int y = 0; y < 200; y++) { u32 a = p.px[y * 200 + 20] >> 24; full += a == 255; part += a && a < 255; }
        CHECK(full == 1 && !part, "a hairline at scale %.2f is %d+%d pixels", s, full, part);
    }
    // Blending white over white, or anything over itself, changes nothing
    for (int a = 0; a < 256; a += 5) {
        dl_begin(d, 200, 200, 1);
        dl_rect(d, rect(0, 0, 200, 200), 0xFFFFFFFF, 0);
        dl_rect(d, rect(3, 3, 101, 50), (u32)a << 24 | 0xFFFFFF, 7);
        dl_shadow(d, rect(30, 90, 100, 50), 10, 20, 3, (u32)a << 24 | 0xFFFFFF);
        dl_gradient(d, rect(3, 150, 150, 40), (u32)a << 24 | 0xFFFFFF, 0xFFFFFF, 9);
        draw_new(d, p);
        int off = 0;
        for (int i = 0; i < 200 * 200; i++) off += p.px[i] != 0xFFFFFFFF;
        CHECK(!off, "white over white at alpha %d: %d pixels differ", a, off);
    }
    free(p.px);
    dl_free(d);
}
static void check_layout(void) {
    DrawList *d = dl_new();
    dl_begin(d, 500, 500, 1.5f);
    Rect r = rect(10, 10, 100, 50), l = cut_left(&r, 30), b = cut_bottom(&r, 80);
    CHECK(l.w == 30 && r.x == 40 && b.h == 50 && r.h == 0, "cutting");
    CHECK(rect_and(rect(0, 0, 10, 10), rect(20, 0, 5, 5)).w == 0, "rectangles apart");
    CHECK(mix(0xFF000000, 0xFFFFFFFF, 0.5f) == 0xFF808080, "mix gives %08x", mix(0xFF000000, 0xFFFFFFFF, 0.5f));
    CHECK(with_alpha(0x80112233, 0.5f) == 0x40112233, "with_alpha gives %08x", with_alpha(0x80112233, 0.5f));
    TextStyle st = ty(14, 400);
    float one = dl_paragraph(NULL, st, rect(0, 0, 1000, 0), 20, 0, 0, "one line", -1);
    CHECK(one == 20, "one line is %.1f high", one);
    CHECK(dl_paragraph(NULL, st, rect(0, 0, 1000, 0), 20, 0, 0, "a\nb\n\nc", -1) == 80, "forced breaks");
    CHECK(dl_paragraph(NULL, st, rect(0, 0, 60, 0), 20, 2, 0, "many words that need many lines", -1) == 40, "max_lines");
    CHECK(dl_paragraph(NULL, st, rect(0, 0, 60, 0), 20, 0, 0, "Donaudampfschifffahrtsgesellschaftskapitän", -1) > 40, "long words are broken");
    CHECK(dl_paragraph(NULL, st, rect(0, 0, 0, 0), 20, 0, 0, "narrow", -1) == 120, "no width still ends");
    CHECK(dl_paragraph(NULL, st, rect(0, 0, 100, 0), 20, 0, 0, "", -1) == 0, "nothing is nothing high");
    float w = text_width_l(d, st, "A label that is far too long for this", -1), got = dl_label(d, st, rect(0, 0, 100, 20), 0, ~0u, "A label that is far too long for this", -1);
    CHECK(w > 200 && got <= 100 && got > 70, "a label of %.1f was cut to %.1f", w, got);
    dl_free(d);
}

static void check_append(void) { // two lists joined look like one list
    float w = 400, h = 300;
    Thing a[40], b[40];
    for (int i = 0; i < 40; i++) a[i] = thing(w, h), b[i] = thing(w, h);
    DrawList *one = dl_new(), *two = dl_new(), *sum = dl_new();
    Pic p = pic(600, 450), q = pic(600, 450);
    things(one, a, 40, w, h, 1.5f);
    things(two, b, 40, w, h, 1.5f);
    dl_begin(sum, w, h, 1.5f);
    dl_append(sum, one);
    dl_append(sum, two);
    draw_new(sum, p);
    IRect r[8];
    Target *t = target_new();
    draw(one, t, q, r, 8);
    // The second list opens with an opaque ground, so it alone must give the same picture
    draw(two, t, q, r, 8);
    CHECK(!memcmp(p.px, q.px, 600 * 450 * 4), "joined lists differ");
    // Fully faded it leaves nothing; its own copies of the pictures look the same and outlive them
    dl_begin(sum, w, h, 1.5f);
    dl_append(sum, one);
    dl_append_alpha(sum, two, 0);
    draw(sum, t, q, r, 8);
    draw_new(one, p);
    CHECK(!memcmp(p.px, q.px, 600 * 450 * 4), "a list at alpha 0 leaves something");
    Image *gone = image_new(40, 30);
    for (int i = 0; i < 1200; i++) gone->px[i] = 0xFF000000 | (u32)i * 7919;
    gone->kept = xstrdup("1/photo"), gone->file = (u8 *)xstrdup("as a file"), gone->file_n = 9; // as the photo of a contact: that stays its own, and the copies have none of it
    dl_begin(one, w, h, 1.5f);
    dl_image(one, gone, 0, rect(10, 10, 100, 80), 5, 1);
    dl_stamp(one, rect(150, 10, 60, 72), "a", "A", 0, 0, gone, true);
    draw_new(one, p);
    CHECK(!dl_own_images(one, 1199) && dl_own_images(one, 1200) && dl_own_images(one, 0), "owning pictures");
    memset(gone->px, 0x77, 4800);
    image_free(gone);
    render_shutdown(); // no cache may help
    draw_new(one, q);
    CHECK(!memcmp(p.px, q.px, 600 * 450 * 4), "owned pictures look different");
    // One that somebody else holds as well: a copy of it is nobody's but the list's, and goes with it
    Image *held = image_hold(image_new(4, 4));
    for (int i = 0; i < 3; i++) {
        dl_begin(one, w, h, 1);
        dl_image(one, held, 0, rect(0, 0, 4, 4), 0, 1);
        CHECK(dl_own_images(one, 16) && one->own.n == 1 && one->own.v[0] != held && !one->own.v[0]->held, "the copy of a picture that is held is held, too");
    }
    image_free(held); image_free(held);
    target_free(t);
    free(p.px); free(q.px);
    dl_free(one); dl_free(two); dl_free(sum);
}

// ── Timings ─────────────────────────────────────────────────────
static int cmp(const void *a, const void *b) { double x = *(const double *)a, y = *(const double *)b; return (x > y) - (x < y); }
static double ms(void) { return now_s() * 1000; }
static void some_stamps(DrawList *d, float cancel) { // what a first frame has: ten in the list, one on the letter
    dl_begin(d, 700, 800, 2);
    for (int i = 0; i < 10; i++) dl_stamp(d, rect(20, 10 + (float)i * 76, 36, 43), people[i].mail, people[i].letters, i % 3 ? 1 : 0, 0, NULL, true);
    dl_stamp(d, rect(400, 40, 100, 120), people[1].mail, people[1].letters, cancel, when, NULL, true);
}
static void bench_stamps(void) {
    Pic p = pic(1400, 1600);
    double cold[20], land[20];
    for (int i = 0; i < 20; i++) {
        render_shutdown(); // forgets every stamp and stops the threads
        DrawList *d = dl_new();
        Target *t = target_new();
        IRect r[16];
        some_stamps(d, 1);
        double t0 = now_s();
        draw(d, t, p, r, 16);
        cold[i] = (now_s() - t0) * 1000;
        some_stamps(d, 0.3f + (float)i / 40);
        t0 = now_s();
        draw(d, t, p, r, 16);
        land[i] = (now_s() - t0) * 1000;
        target_free(t);
        dl_free(d);
    }
    printf("eleven stamps, never drawn   first %.2f ms, ", cold[0]);
    qsort(cold, 20, sizeof *cold, cmp);
    qsort(land, 20, sizeof *land, cmp);
    printf("then median %.2f ms, best %.2f ms\n", cold[10], cold[0]);
    printf("a frame of a postmark landing median %.2f ms, best %.2f ms\n", land[10], land[0]);
    free(p.px);
}
static void bench(void) {
    bench_stamps();
    DrawList *d = dl_new();
    Pic p = pic(3072, 1920);
    Target *t = target_new();
    IRect r[16];
    double full[60], hover[60], scroll[60], same[60], rec[60];
    double t0 = ms();
    window(d, 1536, 960, 2, &looks[1], 3, 0, 1);
    double t1 = ms();
    draw(d, t, p, r, 16);
    printf("first frame: %.2f ms to record (fonts), %.2f ms to paint\n", t1 - t0, ms() - t1);
    for (int i = 0; i < 60; i++) {
        target_forget(t);
        t0 = ms(); window(d, 1536, 960, 2, &looks[1], 3, 0, 1); rec[i] = ms() - t0;
        t0 = ms(); draw(d, t, p, r, 16); full[i] = ms() - t0;
        window(d, 1536, 960, 2, &looks[1], i % 7, 0, 1);
        struct timespec nap = {0, 3000000};
        nanosleep(&nap, NULL); // as after a pause
        t0 = ms(); draw(d, t, p, r, 16); hover[i] = ms() - t0;
        t0 = ms(); draw(d, t, p, r, 16); same[i] = ms() - t0;
        window(d, 1536, 960, 2, &looks[1], 3, (float)i * 7, 1);
        t0 = ms(); draw(d, t, p, r, 16); scroll[i] = ms() - t0;
    }
#define SHOW(name, a) (qsort(a, 60, sizeof *a, cmp), printf("%-28s median %.2f ms, worst %.2f ms\n", name, a[30], a[59]))
    SHOW("recording a frame", rec);
    SHOW("full redraw 3072x1920", full);
    SHOW("hover change", hover);
    SHOW("list scrolled", scroll);
    SHOW("nothing changed", same);
    target_free(t);
    dl_free(d);
    free(p.px);
}

int main(int argc, char **argv) {
    const char *dir = getenv("SHOTS");
    snprintf(shots, sizeof shots, "%.*s../shots", (int)(strrchr(argv[0], '/') ? strrchr(argv[0], '/') - argv[0] + 1 : 0), argv[0]);
    if (dir) snprintf(shots, sizeof shots, "%s", dir);
    make_dirs(shots);
    setenv("TZ", "UTC", 1);
    tzset();
    font_init();
    picture = image_new(300, 200);
    picture->opaque = true;
    for (int y = 0; y < 200; y++)
        for (int x = 0; x < 300; x++) {
            float hill = 120 + 30 * sinf((float)x / 40) + 10 * sinf((float)x / 11);
            Color c = (float)y > hill ? mix(0xFF23806B, 0xFF17202C, ((float)y - hill) / 90) : mix(0xFFFFCB2E, 0xFFC8385A, (float)y / 150);
            if (hypotf((float)x - 210, (float)y - 60) < 22) c = 0xFFFFF4D0;
            picture->px[y * 300 + x] = c;
        }
    if (argc > 1 && !strcmp(argv[1], "bench")) {
        bench();
        render_shutdown();
        image_free(picture);
        return 0;
    }
    DrawList *d = dl_new();
    static const char *const names[2] = {"light", "dark"};
    char name[64];
    for (int k = 0; k < 2; k++) {
        for (int s = 1; s <= 2; s++) {
            Pic p = pic(1280 * s, 800 * s);
            window(d, 1280, 800, (float)s, &looks[k], 3, 0, 1);
            draw_new(d, p);
            snprintf(name, sizeof name, "window-%s-%d", names[k], s);
            save(p, name);
            free(p.px);
            p = pic(640 * s, 480 * s);
            shapes(d, (float)s, &looks[k]);
            draw_new(d, p);
            snprintf(name, sizeof name, "shapes-%s-%d", names[k], s);
            save(p, name);
            free(p.px);
            small_text(d, &p, (float)s, &looks[k]);
            snprintf(name, sizeof name, "text-%s-%d", names[k], s);
            save(p, name);
            free(p.px);
            landing(d, &p, (float)s, &looks[k]);
            snprintf(name, sizeof name, "landing-%s-%d", names[k], s);
            save(p, name);
            free(p.px);
            static const int sizes[] = {32, 36, 40, 64, 96};
            for (int i = 0; i < COUNT(sizes); i++)
                for (int c = 0; c < 2; c++) {
                    stamps(d, &p, (float)sizes[i], (float)s, &looks[k], (float)c);
                    snprintf(name, sizeof name, "stamps-%d-%s-%s-%d", sizes[i], c ? "cancelled" : "new", names[k], s);
                    save(p, name);
                    free(p.px);
                }
        }
        static const int sizes[] = {16, 18, 20, 24, 48};
        for (int i = 0; i < COUNT(sizes); i++) {
            Pic p;
            icons(d, &p, (float)sizes[i], 1, &looks[k]);
            snprintf(name, sizeof name, "icons-%d-%s", sizes[i], names[k]);
            save(p, name);
            free(p.px);
        }
    }
    dl_free(d);
    check_exact();
    check_layout();
    check_append();
    check_partial();
    render_shutdown();
    image_free(picture);
    printf("%s\n", failed ? "test_draw: failed" : "test_draw: good");
    return failed != 0;
}
