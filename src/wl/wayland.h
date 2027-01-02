// What the parts of the Wayland back end share. Private to src/wl.
#pragma once
#include "wl/plat.h"
#include "wl/wire.h"

// Interfaces that the compositor offers, by object number (0: missing) and version
typedef struct { u32 id, version; } Global;
typedef struct {
    u32 registry;
    Global compositor, shm, wm_base, viewporter, fractional, decoration, cursor_shape, text_input, data, primary, activation;
} Globals;
extern Globals wlg;
extern double wl_long_rest; // tests do not want to wait for it

enum { DAMAGE_MAX = 32, HISTORY = 4 };
typedef struct WlWindow WlWindow;
typedef struct {
    WlWindow *win;
    u32 id, pool; // wl_buffer, wl_shm_pool
    u32 *px;
    size_t cap;   // bytes in the pool
    int w, h;
    bool busy;    // the compositor reads it
    bool orphan;  // of an earlier size: goes when it is released
    Target *target;
    u64 shown;    // the number of the frame that it held last, 0: none
} Buffer;
typedef struct { IRect r[DAMAGE_MAX]; int n; } Damage; // n -1: everything

struct WlWindow {
    Window base;
    u32 surface, xdg, toplevel, deco, viewport, fractional, frame;
    Vec(Buffer *) buffers;
    bool configured, mapped, suspended, resizing;
    bool force;       // draw now, without waiting for the display
    bool must_ack;    // a configure waits for its answer, which goes out with a buffer of that size
    u32 ack_serial;
    struct { int w, h, bounds_w, bounds_h; bool maximized, fullscreen, tiled, suspended, resizing, server_deco; } next; // until xdg_surface.configure
    bool tiled, scale_known;
    int float_w, float_h; // the size when nobody else decides
    u64 frames, pass;
    Damage history[HISTORY];
    double presented;
    int trim_timer; bool trim_late; // it waits for the long rest
    struct { int w, h, scale; bool opaque; } sent; // what the surface state says
    u32 outputs[16];  // that it is on
    int noutputs;
};

Window *window_of(u32 surface); // NULL when it is none of our windows
// A small picture, for cursors and drag icons. It gets its role first, then it is shown
typedef struct { u32 surface, buffer, view; } ShmSurface;
ShmSurface shm_surface(const u32 *px, int w, int h, int stride, int scale120);
void shm_surface_show(const ShmSurface *s);
void shm_surface_free(ShmSurface *s);

// input.c. Several seats: each has its own pointer, keyboard, fingers and clipboard
typedef struct Seat Seat;
typedef struct Data Data;
void input_seat_found(u32 name, u32 version, bool bind);
bool input_seat_gone(u32 name);     // false: it was no seat
void input_bind(void);              // the seats found so far, once all the managers are known
void input_unbind(void);
void input_window_closed(Window *w);
void input_cursor(Window *w);
void input_text_state(Window *w);
void input_taken(void);             // the compositor has the finger now
// Of the seat that was used last
u32 input_seat(void);
u32 input_serial(void);             // of the last press: what the compositor wants as proof of a user's wish
u32 input_press_serial(void);       // of a button or a finger, for moves and drags
int input_mods(void);
Data *input_data(void);

// data.c
Data *data_new(u32 seat);
void data_free(Data *d);
void data_window_closed(Data *d, Window *w);
void data_publish(bool primary);
const char *data_offered(bool primary, const char *want);
bool data_fetch(bool primary, const char *mime, ClipFn fn, void *user);
bool data_dragging(void);
void data_drag_mods(bool changed); // the compositor has told which keys are down
void data_drag(Window *w, const Image *icon);
void data_drag_accept(Window *w, const char *mime, bool move);
void data_shutdown(void);

// cursor.c: pictures from the cursor theme, for compositors without cursor-shape
bool theme_cursor(Cursor c, int scale120, ShmSurface **surface, int *hot_x, int *hot_y); // hot spot in logical pixels
void theme_forget(void);
