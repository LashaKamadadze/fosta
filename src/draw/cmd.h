// What draw.c records and render.c paints. Private to src/draw.
#pragma once
#include "draw/draw.h"

enum { MAX_CLIPS = 8 }; // rounded clips inside each other
typedef struct { float x0, y0, x1, y1, r[4]; } RRect; // device pixels; radii tl tr br bl

typedef enum { OP_RECT, OP_BORDER, OP_GRADIENT, OP_SHADOW, OP_LINE, OP_ARC, OP_IMAGE, OP_TEXT, OP_ICON, OP_STAMP } Op;

typedef struct {
    u8 op;
    int clip;     // index into clips
    IRect box;    // nothing is painted outside
    IRect hole;   // nothing is painted inside (borders, shadows)
    IRect solid;  // fully covered with an opaque colour
    Color c, c2;
    u64 hash;
    RRect rr;
    union {
        float width;                                                // border
        struct { float blur; int sx, sy, sw, sh; } shadow;           // the rectangle that casts it
        struct { float x0, y0, x1, y1, hw; } line;
        struct { float cx, cy, r, hw, from, to; } arc;
        struct { const Image *im; int frame; float alpha, base_w, base_h; const u32 *px; int w, h; } image; // base: the size without zoom; px: what is sampled
        struct { int first, n; float size, y; u16 weight; bool italic; } text;
        struct { float x, y, size; Icon ic; } icon;
        struct { int index; } stamp;
    };
    const void *res; // the picture, mask or coverage table, found just before painting
} Cmd;

typedef struct { Face *face; float x, y; int px, py; u16 glyph; GlyphImage g; } TextGlyph; // y: from the baseline

typedef struct {
    IRect box;
    RRect rr;
    bool round;
    int parent; // -1: none
    int depth;  // rounded clips from here up
    u64 hash;
} Clip;

typedef struct {
    u64 seed;
    char letters[16], place[32]; // place: what stands behind the @, for the postmark
    float x, y, zoom; // where its corner is, and how much larger than w × h it is shown
    int w, h;         // in device pixels, without zoom
    float cancel;
    i64 date;
    const Image *photo;
    bool dark, big;   // big: with a date in the postmark
} StampSpec;

typedef struct { float z, tx, ty; bool crisp; } Xform;

struct DrawList {
    float w, h, scale;
    Vec(Cmd) cmds;
    Vec(TextGlyph) glyphs;
    Vec(Clip) clips;
    Vec(StampSpec) stamps;
    Vec(int) clip_stack;
    Vec(float) alpha_stack;
    Vec(Xform) xf_stack;
    Xform xf;
    float alpha;
    int clip;
    Vec(Image *) own; // copies made by dl_own_images
    // The frame that was rendered last: what the damage is measured against
    u64 *shown, *cells;
    int shown_w, shown_h;
};

static inline IRect ir_and(IRect a, IRect b) {
    int x0 = MAX(a.x, b.x), y0 = MAX(a.y, b.y), x1 = MIN(a.x + a.w, b.x + b.w), y1 = MIN(a.y + a.h, b.y + b.h);
    return x1 > x0 && y1 > y0 ? (IRect){x0, y0, x1 - x0, y1 - y0} : (IRect){0};
}
static inline bool ir_has(IRect a, IRect b) { // b lies in a
    return b.x >= a.x && b.y >= a.y && b.x + b.w <= a.x + a.w && b.y + b.h <= a.y + a.h;
}
static inline u32 div255(u32 v) { v += 128; return (v + (v >> 8)) >> 8; }
static inline u32 premul(Color c) {
    u32 a = c >> 24;
    return a << 24 | div255((c >> 16 & 255) * a) << 16 | div255((c >> 8 & 255) * a) << 8 | div255((c & 255) * a);
}

// For the innermost loops: compiled for any x86-64 and once more for AVX2, and the processor chooses when the program
// starts. Put it on small functions only, whose helpers are INSIDE them. No fused multiply-add, so both give the same
// picture to the bit
#if defined(__x86_64__) && defined(__OPTIMIZE__) && !defined(__SANITIZE_ADDRESS__) && !defined(__SANITIZE_THREAD__)
#define WIDE __attribute__((target_clones("avx2", "default")))
#else
#define WIDE
#endif
#define INSIDE static inline __attribute__((always_inline))

// Runs fn(ctx, 0..n-1), on several threads if share. Only from the interface thread
void pool_run(void (*fn)(void *ctx, int i), void *ctx, int n, bool share);

// Coverage masks of icons. Valid until the next icon_gc; what is in them is there after icons_paint
typedef struct { int w, h; u8 *a; } Mask;
const Mask *icon_mask(Icon ic, float size, int phase_x, int phase_y); // phases in quarter pixels
void icons_paint(void);
void icon_gc(void);
void icon_free_all(void);

// A stamp as a picture of its own size, at (x, y) from the stamp's corner. Valid until the next stamp_gc
typedef struct { int x, y, w, h; u32 *px; } StampPic;
const StampPic *stamp_want(const StampSpec *s); // its pixels are there after stamps_paint
void stamps_paint(void);
IRect stamp_reach(int w, int h, bool big, float cancel); // everything it may touch, from its corner
void stamp_gc(void);
void stamp_free_all(void);
