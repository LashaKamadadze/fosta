// Pictures and documents for the demo, drawn and written by code: flat shapes
// in a few inks, a small PDF, a spreadsheet, a zip.
#include "mail/model.h"
#include "draw/image.h"
#include <math.h>

// ── A small painter ─────────────────────────────────────────────
typedef struct { int w, h; float *c; } Canvas; // rgb, 0..255
static Canvas canvas(int w, int h) { return (Canvas){w, h, xcalloc((size_t)w * (size_t)h * 3, sizeof(float))}; }
static inline void lay(Canvas *k, int x, int y, u32 ink, float a) {
    if (x < 0 || y < 0 || x >= k->w || y >= k->h || a <= 0) return;
    float *p = k->c + ((size_t)y * (size_t)k->w + (size_t)x) * 3;
    a = MIN(a, 1);
    for (int i = 0; i < 3; i++) p[i] += ((float)(ink >> (16 - 8 * i) & 255) - p[i]) * a;
}
static void wash(Canvas *k, float y0, float y1, u32 top, u32 bottom) {
    for (int y = MAX((int)y0, 0); y < MIN((int)y1, k->h); y++) {
        float t = ((float)y - y0) / (y1 - y0);
        for (int x = 0; x < k->w; x++) { lay(k, x, y, top, 1); lay(k, x, y, bottom, t); }
    }
}
static void disc(Canvas *k, float cx, float cy, float r, u32 ink, float a) {
    for (int y = (int)(cy - r) - 1; y <= (int)(cy + r) + 1; y++)
        for (int x = (int)(cx - r) - 1; x <= (int)(cx + r) + 1; x++)
            lay(k, x, y, ink, a * CLAMP(r - hypotf((float)x + .5f - cx, (float)y + .5f - cy) + .5f, 0.f, 1.f));
}
static void ring(Canvas *k, float cx, float cy, float r, float width, float from, float span, u32 ink) { // angles in turns, 0 on the right, clockwise
    for (int y = (int)(cy - r - width); y <= (int)(cy + r + width); y++)
        for (int x = (int)(cx - r - width); x <= (int)(cx + r + width); x++) {
            float dx = (float)x + .5f - cx, dy = (float)y + .5f - cy, t = atan2f(dy, dx) / 6.2831853f;
            t -= from;
            if (t - floorf(t) > span) continue;
            lay(k, x, y, ink, CLAMP(width / 2 - fabsf(hypotf(dx, dy) - r) + .5f, 0.f, 1.f));
        }
}
static void poly(Canvas *k, const float *xy, int n, u32 ink, float a) {
    float top = xy[1], bottom = xy[1];
    for (int i = 1; i < n; i++) { top = MIN(top, xy[2 * i + 1]); bottom = MAX(bottom, xy[2 * i + 1]); }
    float *cov = xmalloc((size_t)k->w * sizeof *cov);
    for (int y = MAX((int)top, 0); y <= MIN((int)bottom, k->h - 1); y++) {
        memset(cov, 0, (size_t)k->w * sizeof *cov);
        for (int s = 0; s < 4; s++) {
            float sy = (float)y + ((float)s + .5f) / 4, cross[32];
            int c = 0;
            for (int i = 0; i < n && c < 32; i++) {
                const float *p = xy + 2 * i, *q = xy + 2 * ((i + 1) % n);
                if ((p[1] <= sy) == (q[1] <= sy)) continue;
                float x = p[0] + (sy - p[1]) / (q[1] - p[1]) * (q[0] - p[0]);
                int j = c++;
                while (j > 0 && cross[j - 1] > x) { cross[j] = cross[j - 1]; j--; }
                cross[j] = x;
            }
            for (int i = 0; i + 1 < c; i += 2) {
                float l = CLAMP(cross[i], 0.f, (float)k->w), r = CLAMP(cross[i + 1], 0.f, (float)k->w);
                for (int x = (int)l; x < k->w && (float)x < r; x++) cov[x] += (MIN(r, (float)x + 1) - MAX(l, (float)x)) / 4;
            }
        }
        for (int x = 0; x < k->w; x++) if (cov[x] > 0) lay(k, x, y, ink, cov[x] * a);
    }
    free(cov);
}
#define SHAPE(k, ink, ...) poly(k, (const float[]){__VA_ARGS__}, (int)(sizeof((const float[]){__VA_ARGS__}) / sizeof(float) / 2), ink, 1)
static void box(Canvas *k, float x, float y, float w, float h, u32 ink) { SHAPE(k, ink, x, y, x + w, y, x + w, y + h, x, y + h); }
static void stroke(Canvas *k, float x0, float y0, float x1, float y1, float w, u32 ink) {
    float d = hypotf(x1 - x0, y1 - y0);
    if (d < 1e-3f) return;
    float nx = -(y1 - y0) / d * w / 2, ny = (x1 - x0) / d * w / 2;
    SHAPE(k, ink, x0 + nx, y0 + ny, x1 + nx, y1 + ny, x1 - nx, y1 - ny, x0 - nx, y0 - ny);
}
// Hills: everything below a line made of a few waves
static float hill(float x, float seed) { return sinf(x * 1.3f + seed) * .5f + sinf(x * 2.9f + seed * 2.1f) * .28f + sinf(x * 7.1f + seed * .7f) * .09f; }
static void ridge(Canvas *k, float base, float height, float stretch, float seed, u32 ink) {
    for (int x = 0; x < k->w; x++) {
        float y = base - height * hill((float)x / (float)k->w * stretch, seed);
        for (int i = MAX((int)y - 1, 0); i < k->h; i++) lay(k, x, i, ink, (float)i + 1 - y);
    }
}
static u32 *pixels(Canvas *k) {
    u32 *px = xmalloc((size_t)k->w * (size_t)k->h * sizeof *px);
    for (size_t i = 0; i < (size_t)k->w * (size_t)k->h; i++) {
        const float *p = k->c + i * 3;
        px[i] = 0xFF000000u | (u32)(p[0] + .5f) << 16 | (u32)(p[1] + .5f) << 8 | (u32)(p[2] + .5f);
    }
    free(k->c);
    return px;
}
static void finish(Canvas *k, Buf *png) {
    u32 *px = pixels(k);
    png_encode(px, k->w, k->h, k->w, png);
    free(px);
}
static float rnd(u32 *s) { *s = *s * 1664525u + 1013904223u; return (float)(*s >> 8) / 16777216.f; }

// ── Scenes ──────────────────────────────────────────────────────
static void kazbegi(Canvas *k) {
    u32 s = 7;
    wash(k, 0, 420, 0x1B2B4B, 0xF2B48C);
    wash(k, 420, 600, 0xF2B48C, 0xF2B48C);
    for (int i = 0; i < 60; i++) { float x = rnd(&s) * 900, y = rnd(&s) * 190; disc(k, x, y, .7f + rnd(&s) * .9f, 0xFFF4DC, .85f - y / 300); }
    disc(k, 700, 128, 34, 0xFFF1D6, 1);
    disc(k, 686, 120, 30, 0x3A4766, 1);
    SHAPE(k, 0x6D6A8E, 180, 470, 330, 250, 395, 175, 430, 120, 470, 165, 520, 215, 600, 320, 760, 470);
    SHAPE(k, 0xFBEFE6, 347, 230, 395, 175, 430, 120, 470, 165, 520, 215, 545, 247, 505, 236, 482, 262, 455, 232, 430, 268, 402, 226, 372, 252);
    SHAPE(k, 0xD9C3CB, 430, 120, 470, 165, 520, 215, 545, 247, 505, 236, 482, 262, 455, 232, 447, 190);
    ridge(k, 420, 60, 5, 1.2f, 0x5A5880);
    ridge(k, 470, 50, 4, 3.4f, 0x434468);
    // The church on its hill
    SHAPE(k, 0x2B2F4E, 470, 600, 560, 470, 640, 432, 700, 428, 780, 470, 900, 520, 900, 600);
    box(k, 640, 384, 58, 48, 0x20233C);
    SHAPE(k, 0x20233C, 634, 386, 669, 362, 704, 386);
    box(k, 657, 338, 24, 34, 0x20233C);
    SHAPE(k, 0x20233C, 652, 340, 669, 306, 686, 340);
    box(k, 716, 398, 18, 34, 0x20233C);
    SHAPE(k, 0x20233C, 712, 400, 725, 380, 738, 400);
    box(k, 666, 404, 6, 12, 0xFFCB2E);
    ridge(k, 560, 34, 3, 5.1f, 0x161A30);
}
static void balconies(Canvas *k) {
    static const u32 WALL[] = {0xE8B796, 0xC8D3C0, 0xF0D9A8, 0xB9CAD8, 0xE3A08E};
    wash(k, 0, 600, 0xF7E6CF, 0xF3CFA9);
    ridge(k, 170, 50, 3, .6f, 0xE2B798);
    float x = -20;
    for (int i = 0; i < 5; i++) {
        float w = 170 + (float)(i * 37 % 50), top = 150 + (float)(i * 53 % 70);
        box(k, x, top, w, 600, WALL[i]);
        SHAPE(k, 0x9C4A34, x - 8, top + 4, x + w / 2, top - 34, x + w + 8, top + 4);
        for (int f = 0; f < 3; f++) {
            float y = top + 34 + (float)f * 138;
            for (int c = 0; c < 2; c++) {
                float wx = x + 22 + (float)c * (w - 44) / 2;
                box(k, wx, y, 40, 66, 0x4A5A6A);
                box(k, wx + 3, y + 3, 15, 60, (i + f + c) % 4 ? 0x6F8395 : 0xFFDE82);
                box(k, wx + 22, y + 3, 15, 60, (i + f + c) % 4 ? 0x6F8395 : 0xFFDE82);
            }
            if ((i + f) % 3 == 2) continue;
            // A balcony: posts, arches, a rail like lace
            box(k, x + 6, y + 78, w - 12, 7, 0x6B3E26);
            box(k, x + 6, y + 44, w - 12, 4, 0x7E4B2E);
            for (float px = x + 8; px < x + w - 8; px += 9) box(k, px, y + 48, 3, 30, 0x7E4B2E);
            for (float px = x + 6; px <= x + w - 10; px += (w - 16) / 3) box(k, px, y - 26, 5, 106, 0x6B3E26);
            box(k, x + 2, y - 30, w - 4, 7, 0x6B3E26);
            for (float px = x + 6; px < x + w - 20; px += (w - 16) / 3) ring(k, px + (w - 16) / 6 + 2, y - 4, (w - 16) / 6 - 2, 3, .5f, .5f, 0x7E4B2E);
        }
        x += w + 2;
    }
    // The line with the washing
    static const u32 WASH[] = {0xFFFFFF, 0x2C5F93, 0xFFFFFF, 0xC8385A, 0xFFCB2E, 0xFFFFFF};
    stroke(k, 130, 352, 640, 372, 2, 0x4A3A30);
    for (int i = 0; i < 6; i++) { float wx = 190 + (float)i * 70, wy = 356 + (float)i * 2.7f; SHAPE(k, WASH[i], wx, wy, wx + 38, wy + 1, wx + 35, wy + 48 + (float)(i % 3) * 9, wx + 4, wy + 46 + (float)(i % 3) * 9); }
}
static void coast(Canvas *k) {
    wash(k, 0, 300, 0xF9D9A7, 0xF6A97E);
    disc(k, 610, 250, 74, 0xFFF0C8, 1);
    wash(k, 300, 600, 0x2F7D8C, 0x123B55);
    u32 s = 21;
    for (int i = 0; i < 90; i++) {
        float y = 306 + rnd(&s) * 280, w = 14 + (y - 300) * .35f * rnd(&s), x = 610 + (rnd(&s) - .5f) * (150 + (y - 300) * 1.6f);
        SHAPE(k, 0xFFE3B0, x - w, y, x, y - 1.6f, x + w, y, x, y + 1.6f);
    }
    SHAPE(k, 0x54413F, 0, 600, 0, 250, 90, 236, 170, 268, 240, 330, 300, 420, 330, 600);
    SHAPE(k, 0x6D5550, 0, 250, 90, 236, 170, 268, 150, 340, 60, 420, 0, 430);
    SHAPE(k, 0xFFFFFF, 74, 238, 80, 120, 108, 120, 114, 238);
    box(k, 78, 156, 32, 20, 0xC8385A);
    box(k, 76, 200, 36, 18, 0xC8385A);
    box(k, 82, 100, 24, 22, 0xFFCB2E);
    SHAPE(k, 0x20304A, 76, 102, 94, 82, 112, 102);
    SHAPE(k, 0x1A2B40, 730, 372, 850, 372, 828, 394, 750, 394);
    SHAPE(k, 0xFFF7E8, 786, 366, 786, 270, 842, 360);
    SHAPE(k, 0xF6D9B0, 780, 366, 780, 292, 744, 362);
}
static void woodtype(Canvas *k) { // a forme with big letters, inked in red
    wash(k, 0, 600, 0x4A3B30, 0x3A2D25);
    for (int y = 0; y < 600; y += 24) box(k, 0, (float)y, 900, 1.5f, 0x34281F);
    static const u32 BLOCK[] = {0xD9A66C, 0xCB9256, 0xE0B27C, 0xC58A50};
    for (int i = 0; i < 6; i++) {
        float x = 70 + (float)(i % 3) * 262, y = 50 + (float)(i / 3) * 262, c = x + 122, d = y + 122;
        u32 ink = i == 4 ? 0x2C5F93 : 0xC8385A;
        box(k, x + 6, y + 8, 244, 244, 0x231A14);
        box(k, x, y, 244, 244, BLOCK[i % 4]);
        for (int g = 0; g < 6; g++) stroke(k, x, y + 24 + (float)g * 38, x + 244, y + 34 + (float)g * 36, 1.4f, 0xB57F48);
        switch (i) {
        case 0: ring(k, c, d + 14, 58, 26, 0, 1, ink); break;                                                        // ო
        case 1: ring(k, c, d + 14, 58, 26, .5f, .5f, ink); box(k, c - 71, d + 12, 26, 60, ink); box(k, c + 45, d + 12, 26, 60, ink); break; // ი
        case 2: ring(k, c - 4, d - 28, 46, 25, .5f, .72f, ink); ring(k, c - 4, d + 46, 46, 25, .75f, .75f, ink); break; // კ-like
        case 3: ring(k, c - 30, d + 24, 34, 23, .5f, .5f, ink); ring(k, c + 38, d + 24, 34, 23, .5f, .5f, ink); box(k, c - 76, d + 22, 23, 50, ink); box(k, c - 7, d + 22, 23, 50, ink); box(k, c + 61, d + 22, 23, 50, ink); break;
        case 4: ring(k, c - 14, d + 26, 50, 25, 0, 1, ink); box(k, c + 23, d - 92, 25, 120, ink); break;                // ძ
        default: ring(k, c, d - 18, 58, 26, 0, .5f, ink); box(k, c - 71, d - 80, 26, 64, ink); box(k, c + 45, d - 80, 26, 64, ink); break;
        }
    }
    disc(k, 868, 560, 9, 0x8A8F96, 1);
}
static void poster(Canvas *k) { // threads over and under
    wash(k, 0, 900, 0xF4EBDD, 0xF4EBDD);
    static const u32 INK[] = {0xC8385A, 0x2C5F93, 0xB9791F, 0x23806B};
    for (int i = 0; i < 9; i++) box(k, 60 + (float)i * 56, 60, 34, 560, INK[i % 4]);
    for (int j = 0; j < 9; j++) {
        float y = 82 + (float)j * 60;
        for (int i = 0; i < 9; i++) if ((i + j) % 2) { box(k, 60 + (float)i * 56 - 11, y - 3, 56, 40, 0xF4EBDD); box(k, 60 + (float)i * 56 - 11, y, 56, 34, 0x20304A); }
    }
    box(k, 60, 680, 482, 10, 0x20304A);
    box(k, 60, 720, 300, 34, 0x20304A);
    box(k, 60, 770, 210, 16, 0xC8385A);
    box(k, 60, 800, 380, 10, 0x8B8F96);
    box(k, 60, 822, 340, 10, 0x8B8F96);
    stroke(k, 480, 700, 480, 860, 3, 0xC8385A);
    disc(k, 480, 860, 9, 0xC8385A, 1);
}
static void shelf(Canvas *k) { // Giorgi's drawing, pencil on squared paper
    wash(k, 0, 600, 0xFBF8EF, 0xFBF8EF);
    for (int i = 0; i < 900; i += 25) box(k, (float)i, 0, 1, 600, 0xDCE6EA);
    for (int i = 0; i < 600; i += 25) box(k, 0, (float)i, 900, 1, 0xDCE6EA);
    const u32 lead = 0x4B5158;
    float X[] = {150, 330, 520, 700};
    for (int i = 0; i < 4; i++) { stroke(k, X[i], 100, X[i] + 1, 480, 3, lead); stroke(k, X[i] + 10, 101, X[i] + 9, 480, 2, lead); }
    for (int j = 0; j < 5; j++) { float y = 100 + (float)j * 95; stroke(k, 146, y, 714, y + 1, 3, lead); stroke(k, 150, y + 9, 711, y + 9, 2, lead); }
    u32 s = 5;
    static const u32 BOOK[] = {0xC8385A, 0x2C5F93, 0xB9791F, 0x23806B, 0x7B4A8E, 0x50677F};
    for (int j = 0; j < 4; j++)
        for (int c = 0; c < 3; c++) {
            if ((j + c) % 3 == 2) continue;
            float x = X[c] + 16;
            while (x < X[c + 1] - 40) { float w = 8 + rnd(&s) * 12, h = 44 + rnd(&s) * 30; box(k, x, 194 + (float)j * 95 - h, w, h, BOOK[(int)(rnd(&s) * 6) % 6]); x += w + 2; }
        }
    stroke(k, 150, 530, 710, 530, 2, 0xC8385A);
    stroke(k, 150, 520, 150, 540, 2, 0xC8385A);
    stroke(k, 710, 520, 710, 540, 2, 0xC8385A);
    stroke(k, 760, 100, 760, 489, 2, 0xC8385A);
    stroke(k, 750, 100, 770, 100, 2, 0xC8385A);
    stroke(k, 750, 489, 770, 489, 2, 0xC8385A);
}
void art_photo(int which, Buf *png) {
    Canvas k = which == 4 ? canvas(600, 900) : canvas(900, 600);
    static void (*const PAINT[])(Canvas *) = {kazbegi, balconies, coast, woodtype, poster, shelf};
    PAINT[CLAMP(which, 0, COUNT(PAINT) - 1)](&k);
    finish(&k, png);
}

// ── Ceramics ────────────────────────────────────────────────────
static void pot(Canvas *k, float x, float ground, float w, float h, int kind, u32 glaze, u32 clay) {
    // Half the width from the rim down to the foot
    static const float SHAPE_OF[3][9] = {{1, .985f, .95f, .895f, .815f, .7f, .56f, .42f, .36f}, {.5f, .44f, .43f, .58f, .82f, .98f, .97f, .8f, .56f}, {1, .99f, .98f, .965f, .94f, .9f, .84f, .74f, .58f}};
    float top = ground - h;
    if (kind == 1) ring(k, x + w * .36f, top + h * .34f, h * .19f, w * .1f, .66f, .62f, glaze);
    if (kind == 2) ring(k, x + w * .47f, top + h * .42f, h * .22f, w * .09f, .7f, .6f, glaze);
    for (int y = (int)top; y < (int)ground; y++) {
        float t = ((float)y + .5f - top) / h * 8, f = t - floorf(t);
        int i = CLAMP((int)t, 0, 7);
        f = f * f * (3 - 2 * f) * .35f + f * .65f;
        float half = w / 2 * (SHAPE_OF[kind][i] + (SHAPE_OF[kind][i + 1] - SHAPE_OF[kind][i]) * f);
        for (int px = (int)(x - half) - 1; px <= (int)(x + half) + 1; px++) {
            float u = ((float)px + .5f - x) / half, a = CLAMP(half - fabsf((float)px + .5f - x) + .5f, 0.f, 1.f);
            float edge = top + h * (.52f + .035f * sinf(u * 5 + w) + .02f * sinf(u * 13)); // where the glaze ran to
            lay(k, px, y, clay, a);
            lay(k, px, y, glaze, a * CLAMP(edge - (float)y, 0.f, 1.f));
            lay(k, px, y, 0x20202A, a * CLAMP((u - .35f) * .4f, 0.f, .24f));
            if (u > -.8f && u < -.66f && t > .5f && t < 6) lay(k, px, y, 0xFFFFFF, a * .28f);
        }
    }
    float rim = w / 2 * SHAPE_OF[kind][0]; // looking a little into it
    for (int y = -(int)(rim * .16f) - 1; y <= (int)(rim * .16f) + 1; y++)
        for (int px = (int)-rim - 1; px <= (int)rim + 1; px++) {
            float d = hypotf(((float)px + .5f) / rim, ((float)y + .5f) / (rim * .16f)), a = CLAMP((1 - d) * rim * .3f + .5f, 0.f, 1.f);
            lay(k, (int)x + px, (int)top + y, glaze, a);
            lay(k, (int)x + px, (int)top + y, 0x20202A, d < .9f ? a * .3f : 0);
        }
}
void art_shop(int which, Buf *png) {
    static const u32 GROUND[] = {0xE9DFD0, 0xDCE3DC, 0xEAD8CC, 0xD9DEE6};
    Canvas k = which ? canvas(480, 480) : canvas(1200, 480);
    wash(&k, 0, 480, GROUND[which & 3], GROUND[which & 3]);
    if (which) {
        disc(&k, 240, 214, 158, 0xFBF7F0, .75f);
        box(&k, 0, 372, 480, 108, 0xC9B79F);
        pot(&k, which == 3 ? 226 : 240, 384, which == 1 ? 260 : which == 2 ? 170 : 150, which == 1 ? 130 : which == 2 ? 240 : 160, which - 1, which == 1 ? 0x23806B : which == 2 ? 0x2C5F93 : 0xC8385A, 0xC98E63);
    } else {
        disc(&k, 930, 190, 130, 0xFFCB2E, 1);
        box(&k, 0, 372, 1200, 14, 0x7E5A3C);
        box(&k, 0, 386, 1200, 94, 0xD9CBB6);
        static const struct { float x, w, h; int kind; u32 glaze; } P[] = {{120, 150, 80, 0, 0x2C5F93}, {290, 110, 170, 1, 0xF7F2E8}, {430, 80, 88, 2, 0x23806B}, {590, 210, 110, 0, 0xC8385A},
            {770, 130, 215, 1, 0x23806B}, {900, 84, 92, 2, 0xF7F2E8}, {1060, 170, 92, 0, 0x7B4A8E}};
        for (int i = 0; i < COUNT(P); i++) pot(&k, P[i].x, 372, P[i].w, P[i].h, P[i].kind, P[i].glaze, 0xC98E63);
    }
    finish(&k, png);
}

// ── Portraits ───────────────────────────────────────────────────
void *art_portrait(int seed) {
    static const u32 BACK[] = {0xF0C9A4, 0xB8D0C8, 0xF3D98B, 0xC4CDE0, 0xE7B7B0, 0xCFC4E0}, SKIN[] = {0xE8B08A, 0xD99A72, 0xF1C6A5, 0xB97850},
                     HAIR[] = {0x2B211E, 0x5A3825, 0x1E1B22, 0x8B5A2B, 0xB9B4AE, 0xA5452F}, SHIRT[] = {0xC8385A, 0x2C5F93, 0x23806B, 0xB9791F, 0x20304A, 0x7B4A8E};
    int s = seed * 7;
    Canvas k = canvas(160, 160);
    u32 skin = SKIN[seed % 4], hair = seed == 2 ? HAIR[4] : HAIR[seed == 4 ? 1 : s % 6], shade = 0x7A3F28;
    bool longer = seed == 1 || seed == 2 || seed == 5 || seed == 7 || seed == 9;
    wash(&k, 0, 160, BACK[seed % 6], BACK[seed % 6]);
    if (longer) { disc(&k, 80, 70, 43, hair, 1); SHAPE(&k, hair, 37, 70, 123, 70, 126, 128, 34, 128); }
    disc(&k, 80, 176, 58, SHIRT[s % 6 == 0 ? 1 : (seed * 5) % 6], 1);
    SHAPE(&k, skin, 68, 96, 92, 96, 95, 126, 80, 136, 65, 126);
    SHAPE(&k, shade, 68, 104, 92, 104, 91, 112, 80, 117, 69, 112);
    // The face, a rounded oval
    for (int i = 0; i < 24; i += 4) disc(&k, 80, 62 + (float)i, 31 - fabsf((float)i - 8) * .22f, skin, 1);
    if (longer) SHAPE(&k, hair, 47, 74, 49, 44, 80, 30, 111, 44, 113, 74, 102, 54, 82 + (float)(seed % 3) * 6, 46, 58, 58);
    else SHAPE(&k, hair, 48, 66, 47, 46, 62, 30, 88, 26, 108, 36, 113, 50, 111, 66, 106, 52, 84, 46, 60, 52);
    for (int i = -1; i <= 1; i += 2) {
        disc(&k, 80 + (float)i * 12, 73, 2.6f, 0x2B211E, 1);
        stroke(&k, 80 + (float)i * 8, 65, 80 + (float)i * 17, 65 + (float)(seed % 2), 2.2f, hair);
    }
    stroke(&k, 80, 74, 78, 83, 1.6f, shade);
    ring(&k, 80, 86, 8, 2, .08f, .34f, 0x9C3B3B);
    if (seed == 3 || seed == 6) for (int i = 0; i < 9; i++) disc(&k, 62 + (float)i * 4.5f, 97 + sinf((float)i / 8 * 3.14f) * 8, 5.5f, hair, 1);   // beards
    if (seed == 4 || seed == 7) { ring(&k, 68, 73, 8, 2, 0, 1, 0x20304A); ring(&k, 92, 73, 8, 2, 0, 1, 0x20304A); stroke(&k, 76, 72, 84, 72, 2, 0x20304A); } // glasses
    if (seed == 1) { disc(&k, 49, 88, 3.5f, 0xFFCB2E, 1); disc(&k, 111, 88, 3.5f, 0xFFCB2E, 1); }
    Image *im = image_new(160, 160);
    u32 *px = pixels(&k);
    memcpy(im->px, px, 160 * 160 * sizeof *px);
    free(px);
    im->opaque = true;
    return im;
}

// ── PDF ─────────────────────────────────────────────────────────
static void pdf_string(Buf *b, const char *s, size_t n) {
    buf_ch(b, '(');
    for (const char *end = s + n; s < end;) {
        u32 c = utf8_next(&s, end);
        if (c == '(' || c == ')' || c == '\\') buf_ch(b, '\\');
        if (c < 0x80) buf_ch(b, (char)c); else buf_fmt(b, "\\%03o", c < 0x100 ? c : c == 0x2013 ? 0226u : c == 0x20AC ? 0200u : '?'); // WinAnsi
    }
    buf_ch(b, ')');
}
static float pdf_width(const char *s, float size, bool bold) { // Helvetica, near enough to align a column of figures
    float w = 0;
    for (; *s; s++) w += strchr("il.,:;'|I", *s) ? .26f : strchr("mwMW", *s) ? .85f : *s == ' ' || *s == '/' || *s == '-' ? .29f : *s >= 'A' && *s <= 'Z' ? .68f : .556f;
    return w * size * (bold ? 1.05f : 1);
}
void art_pdf(const char *title, const char *const *lines, int n, Buf *out) {
    Buf c = {0};
    float y = 770;
    buf_str(&c, "0.784 0.220 0.353 rg 0 826 595 16 re f\n0.09 0.125 0.173 rg\nBT /B 22 Tf 1 0 0 1 56 770 Tm ");
    pdf_string(&c, title, strlen(title));
    buf_str(&c, " Tj ET\n");
    y -= 34;
    for (int i = 0; i < n && y > 40; i++) {
        const char *s = lines[i];
        if (!strcmp(s, "---")) { buf_fmt(&c, "0.8 0.82 0.85 RG 0.7 w 56 %.1f m 539 %.1f l S\n", y + 6, y + 6); y -= 12; continue; }
        bool head = s[0] == '#';
        float size = head ? 13 : 10.5f;
        s += head ? 2 : 0;
        const char *tab = strchr(s, '\t');
        size_t len = tab ? (size_t)(tab - s) : strlen(s);
        if (head) y -= 8;
        buf_fmt(&c, "BT /%s %.1f Tf 1 0 0 1 56 %.1f Tm ", head ? "B" : "R", size, y);
        pdf_string(&c, s, len);
        buf_str(&c, " Tj ET\n");
        if (tab) {
            buf_fmt(&c, "BT /%s %.1f Tf 1 0 0 1 %.1f %.1f Tm ", head ? "B" : "R", size, 539 - pdf_width(tab + 1, size, head), y);
            pdf_string(&c, tab + 1, strlen(tab + 1));
            buf_str(&c, " Tj ET\n");
        }
        y -= head ? 20 : 16;
    }
    size_t at[7], base = out->n;
    buf_str(out, "%PDF-1.4\n%\xE2\xE3\xCF\xD3\n");
    static const char *const OBJ[] = {"<< /Type /Catalog /Pages 2 0 R >>", "<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
        "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 595 842] /Resources << /Font << /R 4 0 R /B 5 0 R >> >> /Contents 6 0 R >>",
        "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica /Encoding /WinAnsiEncoding >>", "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica-Bold /Encoding /WinAnsiEncoding >>"};
    for (int i = 0; i < 5; i++) { at[i + 1] = out->n - base; buf_fmt(out, "%d 0 obj\n%s\nendobj\n", i + 1, OBJ[i]); }
    at[6] = out->n - base;
    buf_fmt(out, "6 0 obj\n<< /Length %zu >>\nstream\n", c.n);
    buf_add(out, c.p, c.n);
    buf_str(out, "\nendstream\nendobj\n");
    size_t xref = out->n - base;
    buf_str(out, "xref\n0 7\n0000000000 65535 f \n");
    for (int i = 1; i < 7; i++) buf_fmt(out, "%010zu 00000 n \n", at[i]);
    buf_fmt(out, "trailer\n<< /Size 7 /Root 1 0 R >>\nstartxref\n%zu\n%%%%EOF\n", xref);
    buf_free(&c);
}

// ── Zip and spreadsheet: stored, not deflated ───────────────────
static void le(Buf *b, u32 v, int n) { for (; n--; v >>= 8) buf_ch(b, (char)(v & 255)); }
void art_zip(const char *const *names, const Buf *files, int n, Buf *out) {
    Buf dir = {0};
    size_t base = out->n;
    for (int i = 0; i < n; i++) {
        u32 crc = crc32_of(files[i].p, files[i].n, 0), size = (u32)files[i].n, len = (u32)strlen(names[i]), at = (u32)(out->n - base);
        const u16 date = 46 << 9 | 1 << 5 | 1; // 1 January 2026
        le(out, 0x04034B50, 4); le(out, 20, 2); le(out, 0x800, 2); le(out, 0, 2); le(out, 0, 2); le(out, date, 2);
        le(out, crc, 4); le(out, size, 4); le(out, size, 4); le(out, len, 2); le(out, 0, 2);
        buf_str(out, names[i]);
        buf_add(out, files[i].p, files[i].n);
        le(&dir, 0x02014B50, 4); le(&dir, 20, 2); le(&dir, 20, 2); le(&dir, 0x800, 2); le(&dir, 0, 2); le(&dir, 0, 2); le(&dir, date, 2);
        le(&dir, crc, 4); le(&dir, size, 4); le(&dir, size, 4); le(&dir, len, 2); le(&dir, 0, 2); le(&dir, 0, 2); le(&dir, 0, 2); le(&dir, 0, 2); le(&dir, 0, 4); le(&dir, at, 4);
        buf_str(&dir, names[i]);
    }
    u32 at = (u32)(out->n - base);
    buf_add(out, dir.p, dir.n);
    le(out, 0x06054B50, 4); le(out, 0, 4); le(out, (u32)n, 2); le(out, (u32)n, 2); le(out, (u32)dir.n, 4); le(out, at, 4); le(out, 0, 2);
    buf_free(&dir);
}
void art_sheet(const char *const *rows, int n, Buf *xlsx) {
    static const char *const NAME[] = {"[Content_Types].xml", "_rels/.rels", "xl/workbook.xml", "xl/_rels/workbook.xml.rels", "xl/worksheets/sheet1.xml"};
#define XML "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
    static const char *const FIXED[] = {
        XML "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\"><Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/>"
            "<Default Extension=\"xml\" ContentType=\"application/xml\"/><Override PartName=\"/xl/workbook.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.spreadsheetml.sheet.main+xml\"/>"
            "<Override PartName=\"/xl/worksheets/sheet1.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.spreadsheetml.worksheet+xml\"/></Types>",
        XML "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\"><Relationship Id=\"rId1\" "
            "Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument\" Target=\"xl/workbook.xml\"/></Relationships>",
        XML "<workbook xmlns=\"http://schemas.openxmlformats.org/spreadsheetml/2006/main\" xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\">"
            "<sheets><sheet name=\"Budget\" sheetId=\"1\" r:id=\"rId1\"/></sheets></workbook>",
        XML "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\"><Relationship Id=\"rId1\" "
            "Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/worksheet\" Target=\"worksheets/sheet1.xml\"/></Relationships>"};
    Buf f[5] = {0};
    for (int i = 0; i < 4; i++) buf_str(&f[i], FIXED[i]);
    buf_str(&f[4], XML "<worksheet xmlns=\"http://schemas.openxmlformats.org/spreadsheetml/2006/main\"><sheetData>");
    for (int r = 0; r < n; r++) {
        buf_fmt(&f[4], "<row r=\"%d\">", r + 1);
        int col = 0;
        for (const char *s = rows[r]; s; col++) {
            size_t len = strcspn(s, "\t");
            char *end;
            strtod(s, &end);
            if (len && end == s + len) buf_fmt(&f[4], "<c r=\"%c%d\"><v>%.*s</v></c>", 'A' + col, r + 1, (int)len, s);
            else if (len) {
                buf_fmt(&f[4], "<c r=\"%c%d\" t=\"inlineStr\"><is><t>", 'A' + col, r + 1);
                for (size_t i = 0; i < len; i++) { if (s[i] == '&') buf_str(&f[4], "&amp;"); else if (s[i] == '<') buf_str(&f[4], "&lt;"); else buf_ch(&f[4], s[i]); }
                buf_str(&f[4], "</t></is></c>");
            }
            s = s[len] ? s + len + 1 : NULL;
        }
        buf_str(&f[4], "</row>");
    }
    buf_str(&f[4], "</sheetData></worksheet>");
    art_zip(NAME, f, 5, xlsx);
    for (int i = 0; i < 5; i++) buf_free(&f[i]);
}
