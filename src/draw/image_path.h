// Vector drawing into a picture, for SVG and PDF: paths, strokes, clips, gradients.
#pragma once
#include "draw/image.h"

typedef struct { double a, b, c, d, e, f; } Mat; // x' = a x + c y + e, y' = b x + d y + f
static const Mat MAT_ONE = {1, 0, 0, 1, 0, 0};
Mat mat_mul(Mat first, Mat then);
bool mat_inv(Mat m, Mat *out); // false when it flattens everything
static inline void mat_apply(const Mat *m, double *x, double *y) {
    double t = m->a * *x + m->c * *y + m->e;
    *y = m->b * *x + m->d * *y + m->f;
    *x = t;
}
double mat_scale(Mat m); // the mean factor by which it enlarges

typedef struct { u8 *op; float *pt; int n, cap, pn, pcap; float x, y, sx, sy; bool open; } Path; // ops: M L C Z
void path_free(Path *p);
void path_clear(Path *p); // keeps the memory
void path_move(Path *p, double x, double y);
void path_line(Path *p, double x, double y);
void path_curve(Path *p, double x1, double y1, double x2, double y2, double x, double y);
void path_quad(Path *p, double x1, double y1, double x, double y);
void path_arc(Path *p, double rx, double ry, double turn, bool large, bool sweep, double x, double y); // as SVG's A; turn in degrees
void path_close(Path *p);
void path_rect(Path *p, double x, double y, double w, double h);
void path_ellipse(Path *p, double cx, double cy, double rx, double ry);
void path_add(Path *p, const Path *q, Mat m);
bool path_bounds(const Path *p, Mat m, double box[4]); // x0 y0 x1 y1 of all points; false when empty
bool path_is_rect(const Path *p, Mat m, double box[4]); // one upright rectangle on the device

typedef enum { CAP_BUTT, CAP_ROUND, CAP_SQUARE } Cap;
typedef enum { JOIN_MITER, JOIN_ROUND, JOIN_BEVEL } Join;
typedef struct { double width, miter; Cap cap; Join join; const double *dash; int dashes; double phase; } Stroke;
void path_stroke(const Path *p, const Stroke *s, Mat m, Path *out); // the outline, already through m; fill it non-zero

typedef struct { int x0, y0, x1, y1; } Area;
static inline bool area_empty(Area b) { return b.x1 <= b.x0 || b.y1 <= b.y0; }
Area area_and(Area a, Area b);
Area area_of(const double b[4]); // the pixels touched
typedef void CoverRow(void *ctx, int y, int x, int n, const u8 *cover);
void path_cover(const Path *p, Mat m, bool evenodd, Area box, CoverRow *row, void *ctx); // rows from top to bottom, only what is touched

typedef struct { Area box; u8 *cover; } Clip; // cover NULL: all of the box
Clip clip_path(const Clip *old, const Path *p, Mat m, bool evenodd); // a new one, inside the old
Clip clip_copy(const Clip *c);
void clip_free(Clip *c);

typedef struct { int x, y, w, h; u32 *px; } Canvas; // premultiplied; x, y is where its corner lies on the device
Canvas canvas_new(Area b); // when the work is used up, or on lack of size, an empty one
void canvas_free(Canvas *c);
static inline Area canvas_area(const Canvas *c) { return (Area){c->x, c->y, c->x + c->w, c->y + c->h}; }

typedef enum {
    BL_NORMAL, BL_MULTIPLY, BL_SCREEN, BL_OVERLAY, BL_DARKEN, BL_LIGHTEN, BL_DODGE, BL_BURN, BL_HARD, BL_SOFT, BL_DIFFERENCE, BL_EXCLUSION,
    BL_HUE, BL_SATURATION, BL_COLOR, BL_LUMINOSITY
} Blend;
typedef void Shader(const void *ctx, int x, int y, int n, u32 *out); // n premultiplied pixels from x, y on
typedef struct {
    u32 color;            // 0xAARRGGBB, not premultiplied; used when there is no shader
    Shader *shade;
    const void *ctx;
    float alpha;          // for the shader
    Blend blend;
    const Clip *clip;     // or NULL
    const Canvas *mask;   // or NULL: its alpha channel multiplies everything
} Paint;
void canvas_fill(Canvas *c, const Path *p, Mat m, bool evenodd, const Paint *paint);
void canvas_area_fill(Canvas *c, Area b, const Paint *paint);
void canvas_layer(Canvas *c, const Canvas *layer, const Paint *how); // colour and shader unused
// The picture, through a matrix from its pixels to the device. crisp: enlarge without blurring;
// snap: an upright one is set on whole pixels, so that strips of one join without a seam
void canvas_image(Canvas *c, const Image *im, Mat m, bool crisp, bool snap, const Paint *how);

typedef enum { SPREAD_PAD, SPREAD_REFLECT, SPREAD_REPEAT } Spread;
typedef struct {
    bool radial;
    double x0, y0, r0, x1, y1, r1;
    Mat inv;              // from the device to the gradient's own space
    Spread spread;
    bool stop0, stop1;    // nothing before the start, after the end
    u32 colors[256];      // premultiplied, evenly spaced
} Gradient;
void gradient_shade(const void *gradient, int x, int y, int n, u32 *out);
