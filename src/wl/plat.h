// What the two window back ends share. Private to src/wl.
#pragma once
#include "base/base.h"
#include "wl/wl.h"

struct Window {
    EventFn fn;
    void *user;
    char *title;
    int w, h, min_w, min_h; // logical
    int scale120;           // the scale in 120ths, as fractional-scale-v1 counts
    Cursor cursor;
    bool redraw, in_frame, closed;
    bool again;             // the frame that was just drawn is not shown, another follows at once
    bool rush;              // none is shown at all: see win_rush
    double hurry;           // since when frames have been left out, 0: none
    bool maximized, fullscreen, decorated, focused;
    // What the input method should know
    bool ti_enabled;
    Rect ti_caret;
    char *ti_text;          // around the cursor
    bool ti_secret;         // it is a password: the input method is told so, and learns nothing from it
    int ti_cursor, ti_anchor;
    Window *next;
};

// ── Clipboard contents ──────────────────────────────────────────
// Shared by the store and by transfers under way, so either may go first
typedef struct { int refs; size_t n; char data[]; } Blob;
Blob *blob_new(const void *p, size_t n); // a NUL follows the data
Blob *blob_ref(Blob *b);
void blob_unref(Blob *b);

typedef struct { char *mime; Blob *blob; } Entry;
typedef struct {
    Vec(Entry) items;
    DragDataFn fn; // makes the data of items that have none yet
    void *user;
    bool active;
} Store;
extern Store own_clip, own_primary, own_drag; // what we offer, while the others may take it
void clip_store_set(Store *s, const ClipItem *items, int n);
void clip_store_clear(Store *s);
Blob *clip_store_get(Store *s, const char *mime); // a new reference, or NULL

// Picks what to ask for: the offered type that serves `want`, or NULL
const char *mime_match(const char *const *offered, int n, const char *want);
const char *mime_public(const char *offered);  // the name the application sees
bool mime_is_text(const char *mime);
extern const char *const text_aliases[];       // NULL-terminated, best first
#define GNOME_FILES "x-special/gnome-copied-files" // "copy" or "cut", then a URI per line
void clip_received(const char *mime, Buf *b);  // from another program: UTF-16 to UTF-8, GNOME's files to a URI list

// ── Back ends ───────────────────────────────────────────────────
typedef struct {
    size_t window_size; // of its struct, which starts with Window
    void (*open)(Window *w);
    void (*close)(Window *w);
    void (*title)(Window *w);
    void (*present)(Window *w, DrawList *d);
    void (*move)(Window *w);
    void (*resize)(Window *w, Cursor edge);
    void (*maximize)(Window *w);
    void (*fullscreen)(Window *w);
    void (*minimize)(Window *w);
    void (*menu)(Window *w, float x, float y);
    void (*activate)(Window *w, const char *token);
    void (*token)(Window *w, void (*fn)(const char *token, void *user), void *user);
    void (*cursor)(Window *w);
    void (*text_input)(Window *w);
    void (*clip_publish)(bool primary); // own_clip or own_primary changed
    const char *(*clip_offered)(bool primary, const char *want);
    bool (*clip_fetch)(bool primary, const char *mime, ClipFn fn, void *user); // false: nothing there
    bool (*dragging)(void); // since the last press
    void (*drag)(Window *w, const Image *icon);
    void (*drag_accept)(Window *w, const char *mime, bool move);
    void (*shutdown)(void);
} Backend;
extern const Backend headless_backend, wayland_backend;
bool wayland_connect(void);
void headless_start(void);

extern Window *windows; // newest first
void win_emit(Window *w, const Event *e);
void nothing_more(void *user); // for loop_post: the loop shall not sleep
void win_draw(Window *w); // sends EV_FRAME; the window may be closed afterwards
bool win_set_metrics(Window *w, int width, int height, int scale120); // sends EV_RESIZE when something changed
static inline int to_device(int v, int scale120) { return (int)(((i64)v * scale120 + 60) / 120); }
void lost_connection(const char *fmt, ...) PRINTF(1, 2) __attribute__((noreturn)); // lets the application save, then exits
