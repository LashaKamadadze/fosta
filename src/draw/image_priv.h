// Shared by the picture readers; not for anyone else.
#pragma once
#include "draw/image.h"

#define MAX_PIXELS (64 << 20) // a picture bigger than this is refused, whatever its header says

static inline u32 premul(u32 r, u32 g, u32 b, u32 a) {
    if (a == 255) return 0xFF000000u | r << 16 | g << 8 | b;
    return a << 24 | (r * a + 127) / 255 << 16 | (g * a + 127) / 255 << 8 | (b * a + 127) / 255;
}
static inline u32 be32(const u8 *p) { return (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3]; }
static inline u32 be16(const u8 *p) { return (u32)p[0] << 8 | p[1]; }
static inline u32 le16(const u8 *p) { return (u32)p[0] | (u32)p[1] << 8; }
static inline u32 le24(const u8 *p) { return le16(p) | (u32)p[2] << 16; }
static inline u32 le32(const u8 *p) { return le16(p) | le16(p + 2) << 16; }
// ── Work ────────────────────────────────────────────────────────
// One unit is about a nanosecond. work(n) before or after doing n units: false when
// the budget is used up or the thread has been told to stop; then finish quickly with
// what there is. Loops whose length a file decides all ask. Calls inside of calls
// (a PNG in an ICO, a picture in a PDF) use the budget of the outermost.
typedef struct { i64 slice, left, granted, most; const bool *cancel; int depth; } Work; // most: what work_for_pixels may add in all
extern _Thread_local Work image_work;
bool image_work_more(void);
static inline bool work(i64 units) { return __builtin_expect((image_work.slice -= units) >= 0, 1) || image_work_more(); }
static inline bool work_cancelled(void) { return image_work.cancel && __atomic_load_n(image_work.cancel, __ATOMIC_RELAXED); }
void image_work_begin(i64 units);
void image_work_fix(i64 units);     // this much more, and then no more for anything inside: a page of pictures has one budget
void image_work_end(void);
void work_for_file(size_t n);
void work_for_pixels(i64 pixels);   // once the size is known, for each frame; all together keep small files under two seconds, tiny ones under half of one
Image *image_work_done(Image *im);  // ends the work; NULL instead of half a picture nobody wants any more

bool jpeg_size(const u8 *p, size_t n, int *w, int *h); // for image_size_of
bool svg_size(const char *s, size_t n, int *w, int *h);
void image_check_opaque(Image *im); // sets opaque from the pixels

// The samples of a JPEG as they are stored, components interleaved, for PDF.
// YCbCr and YCCK are turned into RGB and CMYK: transform 1 yes, 0 no, -1 as the file says.
u8 *jpeg_samples(const u8 *p, size_t n, int transform, int *w, int *h, int *comps);
