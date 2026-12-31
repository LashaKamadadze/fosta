// Fonts: finds them on the system, reads outlines, shapes and caches text.
#pragma once
#include "base/base.h"

enum { FAM_UI, FAM_DISPLAY, FAM_MONO, FAM_SERIF, FAM_COUNT };

typedef struct {
    float size;    // in pixels, after scaling
    float track;   // extra space per glyph, in pixels
    u16 weight;    // 100..900
    u8 family;     // FAM_*
    bool italic;
    bool tabular;  // figures of one width, for columns
    float grown;   // by the size of text in the settings, which is in `size` already; 0: not said. See dl_paragraph
} TextStyle;

typedef struct Face Face;

typedef struct {
    Face *face;
    u16 glyph;
    float x;      // pen position from the start of the run
    float advance;
    int byte;     // offset of its character in the string
    float y;      // moved up (negative) or down from the baseline: marks
    bool rtl;     // its character reads from right to left
} Glyph;

typedef struct {
    Glyph *g;
    int n;
    float width;
    int bytes;    // of the text it was made of
} Run;

// A coverage mask (or a colour picture for emoji), positioned from the pen.
typedef struct {
    int x, y, w, h;
    u8 *mask;     // w*h bytes, or
    u32 *color;   // w*h premultiplied ARGB
} GlyphImage;

void font_init(void);
const Run *text_run(TextStyle st, const char *s, int n); // valid until the next text_gc
float text_width(TextStyle st, const char *s, int n);
float text_ascent(TextStyle st);  // baseline from the top of the line
float text_descent(TextStyle st);
int text_hit(TextStyle st, const char *s, int n, float x); // byte offset nearest to x
float text_pos(TextStyle st, const char *s, int n, int byte);
int text_fit(TextStyle st, const char *s, int n, float width); // bytes that fit
const GlyphImage *glyph_image(Face *f, u16 glyph, float size, float frac, u16 weight, bool italic);
// The coverage to draw text of this colour with, for each coverage in a mask:
// keeps light text on dark from looking bold and dark text on light from looking thin.
const u8 *text_coverage(u32 rgb); // 256 entries
bool text_rough(bool on); // measures by size alone, without a font: for a box that has none and only wants to know where things are, roughly. Returns what it was. Such runs are never drawn
void text_gc(void); // once per frame: drops runs not used lately
void text_wipe(void); // drops all of them, and nothing stays of what they were made of: a password was shown. No Run is valid any more
const char *font_describe(int family); // the family that was found

// ── Characters as people see them ───────────────────────────────
// Offsets are in bytes; n may be -1 for a NUL-terminated string.
int text_next_cluster(const char *s, int n, int i); // the caret's next place after i (UAX 29)
int text_prev_cluster(const char *s, int n, int i);
// Where a line may end next, after i (UAX 14); n at the end. After a line feed it must.
int text_next_break(const char *s, int n, int i);

// ── Paragraphs in two directions (UAX 9) ────────────────────────
// text_run and its companions take a whole paragraph and find its direction
// themselves. Text that is wrapped, or changes its style on the way, goes so:
//   text_levels(paragraph)            once, after an edit
//   text_visual(line)                 its pieces, from left to right
//   text_run_in(piece, style)         one run; cut a piece where the style
//                                     changes, last part first if it is rtl
int text_base_dir(const char *s, int n); // 1 right to left, 0 left to right or nothing to tell by
void text_count(char kind, int n, char out[32]);  // the number of an item in a list: kind '1', 'a', 'A', 'i' or 'I'. Without its dot
void text_script(const char *s, int n, bool sup, Buf *out); // an exponent or an index in plain text: ²³ where there are such signs, else ^(ab) or _(ab)
// One level per byte; odd ones run right to left. dir: 0, 1, or -1 to find out.
// Returns false when all are 0: nothing to reorder.
bool text_levels(const char *s, int n, int dir, u8 *level);
typedef struct { int from, to; bool rtl; } TextPiece;
int text_visual(const char *s, const u8 *level, int from, int to, int dir, TextPiece *out, int max);
// Shapes s[from..to) as it stands in s[0..n): letters join across the cut.
// Offsets in the run count from `from`.
const Run *text_run_in(TextStyle st, const char *s, int n, int from, int to, bool rtl);
// Carets in a run; s is the text it was made of (s + from for text_run_in)
float run_pos(const Run *r, const char *s, int byte);
int run_hit(const Run *r, const char *s, float x);
// The stretches of x (from, to) that a selection covers; returns their number
int run_spans(const Run *r, const char *s, int from, int to, float (*out)[2], int max);
