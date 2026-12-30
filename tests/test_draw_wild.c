// uses: base/base.c draw/*.c font/*.c
// Every call of draw.h with any number that is a number, any text, any nesting: nothing breaks, nothing takes long, nothing
// is painted outside, and painting only what changed gives the same picture as painting it all. What a letter paints comes
// through here from a box (docs/sandbox.md).
//   ROUNDS=n more of it, SEED=n begins there
#include "draw/draw.h"
#include "steady.h"
#include <math.h>
#include <float.h>
#include <time.h>

static u32 dice;
static u32 roll(u32 n) { dice = dice * 1664525 + 1013904223; return (dice >> 8) % n; }
static float number(void) { // mostly ordinary
    static const float odd[] = {0, -0.f, 1, -1, .5f, 1e-30f, -1e-30f, FLT_MIN, 1e3f, -1e3f, 32768, 65536, 1e6f, -1e6f, 1e7f, -1e7f, 16777216, 2147483648.f, -2147483648.f, 1e12f, -1e12f, 1e30f, -1e30f, FLT_MAX, -FLT_MAX};
    if (!roll(4)) return odd[roll(COUNT(odd))];
    return ((float)roll(100000) / 100 - 300) * (roll(3) ? .5f : 1);
}
static float length_(void) { float v = number(); return roll(8) ? fabsf(v) : v; }
static Rect any_rect(void) { return rect(number(), number(), length_(), length_()); }
static Color any_color(void) { static const u32 a[] = {0, 1, 0x40, 0x80, 0xFE, 0xFF, 0xFF}; return a[roll(COUNT(a))] << 24 | roll(0xFFFFFF); }
static char text[400];
static const char *any_text(int *n) { // valid UTF-8, of all sorts
    static const u32 sorts[] = {'a', 'M', ' ', '\n', '\t', 1, 0x10D0, 0x5D0, 0x627, 0x644, 0x300, 0x4E00, 0x1F600, 0x1F468, 0x200D, 0xFE0F, 0x1F1EC, 0x202E, 0x2066, 0xFFFC, 0xFEFF, 0x10FFFF, 0xE000, 0x915, 0x94D, 0xAD};
    int k = 0;
    for (int i = (int)roll(roll(6) ? 12 : 90); i > 0; i--) {
        u32 c = sorts[roll(COUNT(sorts))];
        if (c > ' ' && !roll(2)) c += roll(20);
        if (c > 0x10FFFF || (c >= 0xD800 && c < 0xE000)) c = 'x';
        k += utf8_put(text + k, c);
    }
    text[k] = 0;
    *n = roll(2) ? k : -1;
    return text;
}
static TextStyle any_style(void) {
    static const u16 weights[] = {0, 100, 400, 500, 600, 700, 900, 65535};
    return (TextStyle){.size = roll(3) ? 8 + (float)roll(30) : length_(), .track = roll(3) ? 0 : number(), .weight = weights[roll(COUNT(weights))], .family = (u8)roll(5), .italic = roll(2), .tabular = roll(2)};
}
static const Image *pictures[4];
static DrawList *inner;
static void one_call(DrawList *d) {
    int n;
    switch (roll(24)) {
    case 0: dl_rect(d, any_rect(), any_color(), number()); break;
    case 1: dl_rect4(d, any_rect(), any_color(), (float[4]){number(), number(), number(), number()}); break;
    case 2: dl_border(d, any_rect(), any_color(), number(), number()); break;
    case 3: dl_gradient(d, any_rect(), any_color(), any_color(), number()); break;
    case 4: dl_shadow(d, any_rect(), number(), number(), number(), any_color()); break;
    case 5: dl_line(d, number(), number(), number(), number(), number(), any_color()); break;
    case 6: dl_circle(d, number(), number(), number(), any_color()); break;
    case 7: dl_arc(d, number(), number(), number(), number(), number(), number(), any_color()); break;
    case 8: dl_image(d, pictures[roll(COUNT(pictures))], (int)roll(9) - 4, any_rect(), number(), number()); break;
    case 9: case 10: dl_push_clip(d, any_rect(), number()); break;
    case 11: case 12: dl_pop_clip(d); break;
    case 13: dl_push_alpha(d, number()); break;
    case 14: dl_pop_alpha(d); break;
    case 15: dl_push_offset(d, number(), number()); break;
    case 16: dl_push_zoom(d, number(), number(), number()); break;
    case 17: case 18: dl_pop_offset(d); break;
    case 19: { const char *s = any_text(&n); dl_text(d, any_style(), number(), number(), any_color(), s, n); break; }
    case 20: { const char *s = any_text(&n); dl_label(d, any_style(), any_rect(), (int)roll(5) - 2, any_color(), s, n); break; }
    case 21: { const char *s = any_text(&n); dl_paragraph(d, any_style(), any_rect(), number(), (int)roll(9) - 2, any_color(), s, n); break; }
    case 22: dl_icon(d, (Icon)((int)roll(IC_COUNT + 6) - 3), number(), number(), number(), any_color()); break;
    case 23: { // only views have stamps, no letter can ask for one: any place, but of a size that somebody might draw
        Rect r = any_rect();
        r.w = MIN(r.w, 200), r.h = MIN(r.h, 200);
        const char *s = any_text(&n);
        dl_stamp(d, r, "a@b.example", s, number(), (i64)roll(0xFFFFFF) * (roll(2) ? 1000000 : -1000000), roll(2) ? pictures[roll(COUNT(pictures))] : NULL, roll(2));
        break;
    }
    }
    if (d != inner && !roll(30)) {
        dl_begin(inner, number(), number(), roll(2) ? 1 : number());
        for (int i = (int)roll(8); i > 0; i--) one_call(inner);
        dl_append_alpha(d, inner, number());
    }
}
static double worked(void) { struct timespec t; clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &t); return (double)t.tv_sec + (double)t.tv_nsec / 1e9; } // all threads that paint, and not the time that others take
int main(void) {
    enum { W = 317, H = 211, EDGE = 8, STRIDE = W + EDGE };
    int bad = 0, rounds = getenv("ROUNDS") ? atoi(getenv("ROUNDS")) : 1500, first = getenv("SEED") ? atoi(getenv("SEED")) : 1;
    font_init();
    static const int size[][3] = {{1, 1, 1}, {30, 20, 1}, {16, 16, 3}, {900, 2, 1}};
    for (int i = 0; i < COUNT(pictures); i++) {
        Image *im = image_new(size[i][0], size[i][1]);
        im->frames = size[i][2];
        im->px = xrealloc(im->px, (size_t)(im->w * im->h * im->frames) * 4);
        im->delay_ms = xcalloc((size_t)im->frames, sizeof *im->delay_ms);
        for (int k = 0; k < im->w * im->h * im->frames; k++) im->px[k] = i == 1 ? 0xFF336699 : 0x80402010;
        im->opaque = i == 1;
        pictures[i] = im;
    }
    inner = dl_new();
    DrawList *d = dl_new();
    Target *t = target_new();
    u32 *px = xmalloc((size_t)STRIDE * (H + 1) * 4), *all = xmalloc((size_t)STRIDE * (H + 1) * 4);
    double worst = 0;
    int worst_at = 0;
    memset(px, 0x5A, (size_t)STRIDE * (H + 1) * 4);
    for (int i = first; i < first + rounds && bad < 10; i++) {
        dice = (u32)i * 7919;
        double t0 = worked();
        static const float scales[] = {1, 1, 1.25f, 1.5f, 2};
        float scale = scales[roll(COUNT(scales))];
        dl_begin(d, W / scale, H / scale, scale);
        for (int k = 5 + (int)roll(60); k > 0; k--) one_call(d);
        if (!roll(200)) for (int k = 0; k < 3000; k++) { dl_push_clip(d, rect(0, 0, 300, 200), 9); dl_push_alpha(d, 1); }
        IRect dirty[8];
        int n = dl_render(d, t, px, W, H, STRIDE, dirty, COUNT(dirty));
        double took = worked() - t0;
        if (took > 1) took /= tired();
        if (took > worst) worst = took, worst_at = i;
        if (n > COUNT(dirty)) n = COUNT(dirty);
        for (int k = 0; k < n; k++) if (dirty[k].x < 0 || dirty[k].y < 0 || dirty[k].x + dirty[k].w > W || dirty[k].y + dirty[k].h > H) bad++, printf("SEED=%d: a change outside of the picture\n", i);
        for (int y = 0; y <= H; y++) for (int x = y < H ? W : 0; x < STRIDE; x++) if (px[y * STRIDE + x] != 0x5A5A5A5A) { bad++; printf("SEED=%d: painted outside at %d,%d\n", i, x, y); y = H; break; }
        // The same list painted anew, by somebody who has seen nothing before
        Target *t2 = target_new();
        IRect one[1];
        memset(all, 0, (size_t)STRIDE * (H + 1) * 4);
        dl_render(d, t2, all, W, H, STRIDE, one, 1);
        target_free(t2);
        for (int y = 0; y < H; y++) if (memcmp(px + y * STRIDE, all + y * STRIDE, W * 4)) { bad++; printf("SEED=%d: line %d is not what a whole painting gives\n", i, y); break; }
    }
    printf("%d rounds, %d bad; the slowest %.0f ms, SEED=%d\n", rounds, bad, worst * 1e3, worst_at);
#ifndef __SANITIZE_ADDRESS__
    if (worst > 1) bad++, puts("too slow");
#endif
    free(px), free(all);
    target_free(t);
    dl_free(d), dl_free(inner);
    for (int i = 0; i < COUNT(pictures); i++) image_free((Image *)pictures[i]);
    render_shutdown();
    return bad != 0;
}
