// Windows and input. Two back ends behind one interface: Wayland, spoken
// directly over its socket, and a headless one that a script drives.
#pragma once
#include "base/base.h"
#include "draw/draw.h"

typedef struct Window Window;

// Good to know
// - Events come from the loop, never from inside win_open; win_size is right at any time.
// - A new window gets EV_FRAME by itself. EV_RESIZE brings an EV_FRAME too.
// - EV_KEY is sent for presses only (down is true), and before the EV_TEXT that the same key produces.
//   EV_TEXT comes whether or not a text field has the focus, but never with ctrl, alt or super held.
// - A window may be closed inside its own event function.
// - Every input event carries mods. A button is always released again, at (-10000, -10000) when the
//   compositor took the pointer away (moving a window, dragging).
// - Touch. A finger that comes down sends EV_SCROLL with dx = dy = 0 (what glides should stop). A tap is motion,
//   press, release, leave. A moving finger is smooth scrolling, x and y staying where it came down. A finger that
//   rests for half a second sends motion, so that what it holds lights up; if it then moves, it drags: press where
//   it came down, motion, release, leave. Lifted without moving it is a tap of the right button, and so is a tap
//   of two fingers. Two fingers that move scroll; a pinch is Ctrl and the wheel, dy = -35 (closer) or 35 for each 8 %.
// - Headless: while drag_start's drag is under way, EV_MOTION arrives as EV_DRAG_OVER and the release as EV_DROP.

enum { MOD_SHIFT = 1, MOD_CTRL = 2, MOD_ALT = 4, MOD_SUPER = 8 };
enum { BTN_LEFT, BTN_RIGHT, BTN_MIDDLE, BTN_BACK, BTN_FORWARD };

// Keys are Unicode code points (lower case, by the active layout's first level;
// Latin letters stay reachable for shortcuts under any layout) or one of these
enum {
    KEY_NONE = 0, KEY_BACKSPACE = 8, KEY_TAB = 9, KEY_ENTER = 13, KEY_ESC = 27, KEY_SPACE = 32, KEY_DELETE = 127,
    KEY_LEFT = 0x110000, KEY_RIGHT, KEY_UP, KEY_DOWN, KEY_HOME, KEY_END, KEY_PGUP, KEY_PGDN, KEY_INSERT, KEY_MENU,
    KEY_F1, KEY_F2, KEY_F3, KEY_F4, KEY_F5, KEY_F6, KEY_F7, KEY_F8, KEY_F9, KEY_F10, KEY_F11, KEY_F12
};

typedef enum {
    EV_KEY,        // key, mods, repeat
    EV_TEXT,       // text: typed or committed by an input method
    EV_PREEDIT,    // text (may be ""), cursor: being composed
    EV_DELETE_AROUND, // before, after: bytes, asked for by the input method
    EV_MOTION, EV_LEAVE,
    EV_BUTTON,     // button, down, clicks (1, 2, 3), mods
    EV_SCROLL,     // dx, dy logical pixels; smooth when from a touchpad; stop on the final event of a swipe
    EV_CANCEL,     // the fingers' gesture was taken away, by the compositor or by another finger: what it did so far goes back, and nothing is carried out
    EV_FOCUS,      // focused
    EV_RESIZE,     // w, h, scale changed
    EV_CLOSE,
    EV_DRAG_OVER,  // x, y, mimes: something is dragged over the window; answer with win_drag_accept
    EV_DRAG_LEAVE,
    EV_DROP,       // x, y, mime, data
    EV_FRAME,      // time to draw (only after win_redraw)
} EventType;

typedef struct {
    EventType type;
    float x, y;
    int key, mods, button, clicks, cursor, before, after;
    bool down, repeat, focused, stop, smooth;
    float dx, dy;
    const char *text;          // EV_TEXT, EV_PREEDIT
    const char *mime;          // EV_DROP
    const char *const *mimes;  // EV_DRAG_OVER, NULL-terminated
    const void *data; size_t size; // EV_DROP
    bool touch;                // from a finger: motion, button, leave, scroll
    int landed;                // a number, for what takes its time. EV_DRAG_OVER: the button went up here, and what lies under it now is meant, whatever lies there later.
                               // EV_DROP: its data has come. EV_DRAG_LEAVE: it will not come
    bool unsure;               // EV_DROP: whether Ctrl was down when the button was let go nobody can tell, so mods say nothing of it
    bool own;                  // EV_DRAG_OVER, EV_DROP: it is the drag that drag_start began, whatever an offer calls itself
} Event;
typedef void (*EventFn)(Window *w, const Event *e, void *user);

typedef enum { CUR_DEFAULT, CUR_POINTER, CUR_TEXT, CUR_GRAB, CUR_GRABBING, CUR_COL_RESIZE, CUR_ROW_RESIZE, CUR_NOT_ALLOWED, CUR_COPY,
               CUR_N, CUR_S, CUR_E, CUR_W, CUR_NE, CUR_NW, CUR_SE, CUR_SW, CUR_HIDDEN } Cursor;

bool plat_init(bool headless); // false when there is no compositor
void plat_flush(void);                // what was asked of the compositor goes to it now; by itself it goes when the loop comes round
void plat_shutdown(void);
bool plat_headless(void);
void plat_on_lost(void (*fn)(void)); // the compositor is gone: save what must be saved; the program ends afterwards

Window *win_open(const char *title, int w, int h, int min_w, int min_h, EventFn fn, void *user);
void win_close(Window *w);
void win_set_title(Window *w, const char *title);
const char *win_title(Window *w);           // what was set last
void win_size(Window *w, float *width, float *height, float *scale);
void win_redraw(Window *w);                 // ask for one EV_FRAME
// Before win_present, inside EV_FRAME: whether input waits that the next frame acts on. Then the next one comes at once and
// this one is not shown, unless the display has waited for some milliseconds already
void win_again(Window *w, bool more);
void win_rush(Window *w, bool on); // it is about to go and only works off what came before: nothing is shown any more
void win_step(Window *w);          // one EV_FRAME now, whether or not the display wants one; not from inside of one
void win_present(Window *w, DrawList *d);   // inside EV_FRAME: renders and commits the changes
bool win_decorated(Window *w);              // the compositor draws a title bar or needs none (tiling)
bool win_maximized(Window *w);
void win_start_move(Window *w);
void win_start_resize(Window *w, Cursor edge);
void win_toggle_maximize(Window *w);
void win_toggle_fullscreen(Window *w);
void win_minimize(Window *w);
void win_show_menu(Window *w, float x, float y); // the compositor's window menu, for a right click on our title bar
void win_activate(Window *w, const char *token); // raise; token may be NULL
// A token that lets another program raise its window (for open_uri); token NULL when the compositor has none
void win_token(Window *w, void (*fn)(const char *token, void *user), void *user);
void win_set_cursor(Window *w, Cursor c);
// Where the text cursor is, for the input method; enabled false when no text field has the focus
void win_text_input(Window *w, bool enabled, Rect caret, const char *around, int cursor, int anchor); // around NULL: a password, of which nothing is told

// Clipboard. Several representations of one thing, richest first.
typedef struct { const char *mime; const void *data; size_t size; } ClipItem;
void clip_set(const ClipItem *items, int n);      // copies the data
#define CLIP_SECRET ((ClipItem){"x-kde-passwordManagerHint", "secret", 6}) // beside a password: programs that keep all that was ever copied leave it out
void clip_set_primary(const char *text);
bool clip_has(const char *mime);                  // prefix match with a trailing '*': "image/*"
typedef void (*ClipFn)(const char *mime, const void *data, size_t size, void *user); // data NULL: nothing there
void clip_get(const char *const *mimes, ClipFn fn, void *user); // first offered type wins; asynchronous
void clip_get_primary(ClipFn fn, void *user);
// Files are "text/uri-list" (file:///..., each line ending in \r\n), also where another program only has GNOME's own type for
// copied files; that type is offered along with ours, so that file managers can paste them.
// Plain text in all its spellings is "text/plain", in and out. Data handed to ClipFn and EV_DROP is followed by a NUL.
// Drags out of the window; items may be lazy: data NULL and fn called when wanted
typedef void (*DragDataFn)(const char *mime, Buf *out, void *user);
void drag_start(Window *w, const ClipItem *items, int n, const Image *icon, DragDataFn fn, void *user);
bool drag_own(void);                       // it is still under way
void win_drag_accept(Window *w, const char *mime, bool move); // mime NULL: refuse

// Headless: feeds events, takes pictures
void headless_set_size(Window *w, int width, int height, float scale);
void headless_set_decorated(Window *w, bool decorated); // true at first; false: the app draws its title bar
const char *headless_offered(const char *begins); // the name in our drag that is under way that begins so, as other programs learn it; NULL: none
void headless_event(Window *w, const Event *e);
bool headless_shot(Window *w, const char *png_path);
