// Drawing: views record commands, the renderer redraws only what changed.
// All coordinates are logical pixels; the list knows the scale.
#pragma once
#include "base/base.h"
#include "draw/image.h"
#include "font/font.h"

typedef struct { float x, y, w, h; } Rect;
typedef u32 Color; // 0xAARRGGBB, not premultiplied

static inline Rect rect(float x, float y, float w, float h) { return (Rect){x, y, w, h}; }
static inline Rect inset(Rect r, float dx, float dy) { return (Rect){r.x + dx, r.y + dy, r.w - 2 * dx, r.h - 2 * dy}; }
static inline bool inside(Rect r, float x, float y) { return x >= r.x && y >= r.y && x < r.x + r.w && y < r.y + r.h; }
Rect rect_and(Rect a, Rect b); // empty (w or h 0) when apart
// Cut a strip off a rectangle and return it
Rect cut_left(Rect *r, float w);
Rect cut_right(Rect *r, float w);
Rect cut_top(Rect *r, float h);
Rect cut_bottom(Rect *r, float h);

Color with_alpha(Color c, float a);       // multiplies the alpha it has
Color mix(Color a, Color b, float t);

typedef struct DrawList DrawList;
DrawList *dl_new(void);
void dl_free(DrawList *d);
void dl_begin(DrawList *d, float w, float h, float scale);
float dl_scale(DrawList *d);
void dl_append(DrawList *to, DrawList *from); // the commands of from after those of to; same size and scale
void dl_append_alpha(DrawList *to, DrawList *from, float alpha); // the same, faded
// Copies the pictures that d points at, so that it can be shown after they are gone; freed with
// the next dl_begin or dl_free. False, and nothing copied, when they have more than max_pixels together
bool dl_own_images(DrawList *d, size_t max_pixels);

void dl_rect(DrawList *d, Rect r, Color c, float radius);
void dl_rect4(DrawList *d, Rect r, Color c, const float radius[4]); // tl tr br bl
void dl_border(DrawList *d, Rect r, Color c, float radius, float width); // drawn inside r
void dl_gradient(DrawList *d, Rect r, Color top, Color bottom, float radius);
void dl_shadow(DrawList *d, Rect r, float radius, float blur, float dy, Color c); // outside r only
void dl_line(DrawList *d, float x0, float y0, float x1, float y1, float width, Color c); // slanted ones have round ends
void dl_circle(DrawList *d, float cx, float cy, float radius, Color c);
void dl_arc(DrawList *d, float cx, float cy, float radius, float width, float from, float to, Color c); // turns, 0 at the top
void dl_image(DrawList *d, const Image *im, int frame, Rect r, float radius, float alpha); // im must outlive the frame
void dl_push_clip(DrawList *d, Rect r, float radius);
void dl_pop_clip(DrawList *d);
void dl_push_alpha(DrawList *d, float alpha); // everything until the pop, multiplied
void dl_pop_alpha(DrawList *d);
void dl_push_offset(DrawList *d, float dx, float dy);
void dl_pop_offset(DrawList *d);
// Zoom about a point (animations); applies to everything until the pop
void dl_push_zoom(DrawList *d, float cx, float cy, float zoom);
void dl_pop_zoom(DrawList *d);

// Text. Style sizes are logical. y is the baseline.
float dl_text(DrawList *d, TextStyle st, float x, float y, Color c, const char *s, int n); // returns the width
// r: from text_run_in, shaped with st at size times dl_scale. For text that is wrapped and mixed in direction
float dl_run(DrawList *d, TextStyle st, const Run *r, float x, float y, Color c);
// One line inside r: align -1 left, 0 centre, 1 right; centred vertically; cut with "…"
float dl_label(DrawList *d, TextStyle st, Rect r, int align, Color c, const char *s, int n);
// Wrapped text; returns its height. Draws nothing when d is NULL. max_lines 0: no limit
float dl_paragraph(DrawList *d, TextStyle st, Rect r, float line_height, int max_lines, Color c, const char *s, int n);
float text_width_l(DrawList *d, TextStyle st, const char *s, int n); // logical width at this scale

// Icons: our own set, on a 24 unit grid, one stroke width
typedef enum {
    IC_NONE, IC_INBOX, IC_STAR, IC_STAR_FILL, IC_SEND, IC_DRAFT, IC_ARCHIVE, IC_TRASH, IC_SPAM, IC_FOLDER, IC_FOLDER_OPEN, IC_LABEL,
    IC_CLOCK, IC_SNOOZE, IC_BELL, IC_BELL_OFF, IC_SEARCH, IC_COMPOSE, IC_REPLY, IC_REPLY_ALL, IC_FORWARD, IC_ATTACH, IC_DOWNLOAD,
    IC_UPLOAD, IC_CLOSE, IC_CHECK, IC_PLUS, IC_MINUS, IC_MORE, IC_CHEVRON_DOWN, IC_CHEVRON_RIGHT, IC_CHEVRON_LEFT, IC_CHEVRON_UP,
    IC_ARROW_LEFT, IC_ARROW_RIGHT, IC_ARROW_UP, IC_ARROW_DOWN, IC_SETTINGS, IC_CALENDAR, IC_CONTACTS, IC_PERSON, IC_PEOPLE, IC_FILTER,
    IC_SORT, IC_REFRESH, IC_UNDO, IC_REDO, IC_BOLD, IC_ITALIC, IC_UNDERLINE, IC_STRIKE, IC_LINK, IC_IMAGE, IC_LIST_BULLET,
    IC_LIST_NUMBER, IC_QUOTE, IC_CODE, IC_ALIGN_LEFT, IC_ALIGN_CENTER, IC_ALIGN_RIGHT, IC_TEXT_COLOR, IC_TEXT_SIZE, IC_TABLE,
    IC_EMOJI, IC_LOCK, IC_UNLOCK, IC_SHIELD, IC_SHIELD_CHECK, IC_WARNING, IC_INFO, IC_EYE, IC_EYE_OFF, IC_PRINT, IC_COPY, IC_CUT,
    IC_PASTE, IC_EXTERNAL, IC_EXPAND, IC_COLLAPSE, IC_PIN, IC_PIN_FILL, IC_MUTE, IC_BLOCK, IC_UNSUBSCRIBE, IC_READ, IC_UNREAD,
    IC_SUN, IC_MOON, IC_KEYBOARD, IC_GLOBE, IC_LOCATION, IC_VIDEO, IC_REPEAT, IC_FILE, IC_FILE_TEXT, IC_FILE_IMAGE, IC_FILE_PDF,
    IC_FILE_ZIP, IC_FILE_AUDIO, IC_FILE_VIDEO, IC_FILE_SHEET, IC_FILE_CODE, IC_CLOUD, IC_CLOUD_OFF, IC_KEY, IC_SIGNATURE, IC_TEMPLATE,
    IC_RULES, IC_SPLIT, IC_WINDOW, IC_DRAG, IC_PALETTE, IC_TRANSLATE, IC_SPARK, IC_COMMAND, IC_LOGOUT, IC_COUNT
} Icon;
void dl_icon(DrawList *d, Icon ic, float x, float y, float size, Color c); // x, y: top left

// ── The stamp: Fosta's one bold idea ────────────────────────────
// A perforated postage stamp in one ink, engraved with a pattern that belongs
// to `seed` (an address), with its letters. cancel 0..1 is how far the postmark
// has landed; date is unix time, drawn in the postmark when size >= 44.
// photo, if given, replaces the engraving. The stamp fills r (square or a little
// upright); from 44 px on, its postmark reaches out of it by a quarter of its width to the
// left and below, an eighth to the right (a little more while it lands).
void dl_stamp(DrawList *d, Rect r, const char *seed, const char *letters, float cancel, i64 date, const Image *photo, bool dark);
Color stamp_ink(const char *seed, bool dark);

// ── Rendering ───────────────────────────────────────────────────
typedef struct { int x, y, w, h; } IRect; // device pixels
typedef struct Target Target; // remembers what one buffer shows
Target *target_new(void);
void target_free(Target *t);
void target_forget(Target *t); // contents lost: draw everything
// Brings buffer px (premultiplied ARGB) up to date with d. Writes the damaged
// rectangles to dmg (at most max, merged if need be) and returns their number:
// what differs from the last frame rendered from d, whichever Target that went
// to. So: one DrawList per window, one Target per buffer.
int dl_render(DrawList *d, Target *t, u32 *px, int w, int h, int stride_px, IRect *dmg, int max);
void render_shutdown(void); // stops the worker threads
