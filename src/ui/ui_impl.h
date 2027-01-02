// What the parts of the toolkit share with each other; views include ui/ui.h.
#pragma once
#include "ui/ui.h"
#include <math.h>

// ── Layers: the window, then overlays in the order they opened ──
#define LAYER_BASE ((Id)0)
#define LAYER_NONE (~(Id)0)      // the pointer is over ground that is shut off
#define LAYER_TOAST (~(Id)1)

typedef struct { Id id, layer; Rect r; bool solid, control; } Zone; // r is clipped already; solid ones take presses
typedef struct { Id id, layer, scroll; Rect r; bool text; int covers; } Stop;   // of the Tab key
typedef struct { Id id, layer; Rect r; } Cover;                      // ui_cover: what came before it in its layer is out of reach there. Others note how many there were when they came (covers)
typedef struct { Id layer; Rect r; bool sideways; int covers; } Grab;            // a finger that moves here drags instead of scrolling
typedef struct { Id id; u64 text, told; double since; } Live;
typedef enum { WZ_SCROLL, WZ_BOTH, WZ_SIDE, WZ_ZOOM, WZ_VIEW } WheelKind; // WZ_VIEW: ui_ground, the view looks at the events itself
typedef struct { Id id, layer; Rect r; WheelKind kind; int covers; } WheelZone;

typedef enum { OV_POPUP, OV_MODAL, OV_MENU } OvKind;
typedef struct {
    OvKind kind;
    Id id, layer_below;
    Rect r, anchor;
    Rect more[4];         // submenus
    int nmore;
    Id hold;              // what the anchor belongs to: a button, a field; the popup goes where that goes
    Rect hold_r;
    bool hold_right;      // it stands nearer to the right edge of that
    bool at_point, above, over_field, dead, close, focus_set, esc_taken, esc_field; // esc_field: a field in it had Esc
    Id node;              // for screen readers: what everything in it belongs to
    bool told; u64 shown; // what it says has been read out; the frame that came first
    bool keepable;        // its list points at nothing the views may free
    bool *open;           // modal: the caller's flag, between begin and end
    u64 seen, born;       // frames
    double since;
    Id focus;             // to give back
    bool focus_vis;
    DrawList *d;
} Overlay;

// An overlay that has closed: its last picture, on its way out
typedef struct { DrawList *d; double since; int rank; } Ghost; // rank: how many overlays lie below it

typedef struct { Id layer; DrawList *d; int clips; Overlay *ov; } Ctx;
typedef struct { Event e; double t; } Queued;
typedef struct { char *mime; Buf data; bool lazy; } Offer;

typedef struct { int parent, first, n, sel; float scroll, w; Rect r; } MenuLevel; // parent: the item it hangs from
typedef struct {
    Id owner;
    double since;
    Buf query;            // the filter, or what was typed to jump to an item
    double typed;
    MenuLevel lv[4];
    int depth, keys;      // the deepest open level, and the one the arrow keys move in
    bool one_of;          // a select: begins at the entry that is chosen now
    bool by_key, armed;   // armed: letting go of the button chooses (not the release that belongs to the opening press)
    float px, py;         // the pointer in the last frame
    float ax, ay;         // where it was on the item whose submenu is open: apex of the triangle it may cross
    double held_back;     // since when a neighbour of that item has been waiting
    double rested;        // since when the pointer has been on the item
    float open_x, open_y;
    Id sel_node;          // what a screen reader should speak of
} MenuState;

typedef struct {
    Id key;
    char *text, *action;
    void (*fn)(void *);
    void *user;
    float left, total;    // seconds; total > 0: a countdown that is shown
    float progress;       // < 0: none
    bool leaving;
    double leave_at;
    float y;
    bool placed;
    u64 serial;
    Rect at, button;     // where it stood in the frame before, and its button
    bool gap;            // it has gone, and its room stays, for others stand above it
    float room;          // that it takes up, more than it needs when it came into a gap
} Toast;
typedef struct { Rect from; u64 serial; double since; } Aim; // a button of a message stood there a moment ago

typedef struct {
    double pos, vel, target;
    double fling_from, fling_v, fling_at;
    int mode;
    float offset, shown;  // the caller's copy, and what we last put there: a difference means the caller moved it
    float view, content, top;
    double last_event, active;
    bool over;            // the pointer is on the bar
    bool wanted;          // ui_scroll_to came before the first frame
    float want_y, want_h;
    float shift;          // for the next frame
    double grab, before;  // position when the bar was taken, and before that press
} ScrollState;
enum { SC_REST, SC_EASE, SC_FLING };

typedef struct Kept Kept;

// What a screen reader wants of a widget, for the next frames
enum { ASK_CLICK = 1, ASK_VALUE, ASK_SELECT };
typedef struct { Id id; int what, from, to; double number; u64 until; } Ask;

typedef struct { void (*fn)(void *); void *user; } Then;
typedef Vec(Then) Thens;
typedef struct UIState UIState;
struct UIState {
    DrawList *base;
    u64 frame;
    double last_time;
    bool in_frame, was_moving, moving;
    int settle;
    int timer;
    double timer_due, wake;
    Vec(Id) ids;
    Vec(Rect) clips;
    Vec(Ctx) ctx;
    Id layer;             // the one being built
    Vec(Id) scrolls;      // open scroll areas

    // The last whole frame, and the one being built
    Vec(Zone) zones, zones_new;
    Vec(Stop) stops, stops_new;
    Vec(WheelZone) wheels, wheels_new;
    Vec(Grab) grabs, grabs_new;
    Vec(Cover) covers, covers_new;
    Vec(Id) texts;        // the text fields of this frame
    Vec(AccessNode) nodes;
    Id about_owner, about_node; // ui_access_active in this frame
    Id about_rest;              // and with nobody as its owner
    Live live[32]; int live_n;  // what is read out when it changes
    Ask ask;
    bool win_active;      // the window has the keyboard
    u64 sig;              // which zones were under the pointer

    Vec(Queued) q;
    Vec(Event) ev;
    bool eat_text;
    int owed;             // frames without input before the next step: what the last one did shows only then
    bool blank;           // this frame is one of them
    double acted;         // when that step was
    u64 serial;           // names it in calls that come later
    bool rush;            // its window is about to go: see ui_finish
    double rush_since;
    bool pour;            // letters that wait go in together
    Thens then;       // to be called when nothing waits any more
    Id over_before;       // the topmost overlay after the last frame
    double held;          // no input until then: a paste is on its way
    bool track, tracking;

    // Pointer
    Id hot_layer;
    Zone top;             // the topmost solid zone under the pointer
    bool has_top;
    Id active, pressed, released;
    Rect active_r;
    bool active_control;
    Id cancelled;         // Esc while it was held: back to where it was
    int active_btn, pressed_btn, released_btn, clicks;
    bool released_over, moved, released_moved;
    float press_x, press_y;
    Cursor cursor, cursor_set;

    // A finger
    bool finger;          // it is on the glass: nothing is hovered
    bool touch;           // the last input came from one: larger targets
    bool finger_drag;     // it holds a slider, a splitter or a scroll bar
    bool caught;          // it came down on something that was gliding: its tap only stops that
    float finger_x, finger_y;

    // Focus
    Id focus, focus_layer, tab_from, text_id;
    u64 text_seen;
    bool tab_past;        // the focused thing is gone; Tab goes on after tab_from
    bool focus_vis, kbd;
    Id claim_id;          // a focused control that wants Enter and Space (1), arrows (2)
    int claim;
    u64 claim_seen;
    Id focus_at_begin;

    Rect here;            // ui_here
    Rect menu_key_r;      // of the thing whose menu was asked for by keyboard, in frame menu_key_at
    u64 menu_key_at;
    Id menu_for;          // the row around a focused button: gets the Menu key that the button had no use for
    Rect menu_for_r;

    // "g i"
    char seq[64], seq_next[64];
    double seq_until;
    bool seq_hit;

    // Overlays
    Vec(Overlay *) ov;
    Vec(Ghost) ghosts;
    MenuState menu;
    Vec(Toast) toasts;
    u64 toasts_stood[32]; // the last ones
    int n_stood;
    Vec(Zone) toast_zones;
    u64 toast_serial;
    Vec(Aim) aims;
    double pointed;       // when the pointer moved last
    u64 toast_pressed;    // the one whose button is held, though it has moved away from under the pointer
    Rect toast_area;
    bool toast_area_set;
    Rect toast_at;        // where the stack stands since the frame before; w 0: there was none
    u64 toast_scrolled;   // where the buttons were that scroll, and since when
    double toast_since;
    double swept_toasts;  // when their time was last counted down
    Id tip_id, tip_new;
    double tip_since, tip_seen;
    char tip_text[256];
    Rect tip_r;
    double tip_begin;     // when it came up
    bool tip_shown, tip_blocked;
    char tip_out[256];    // the one that is fading
    Rect tip_out_r;
    double tip_out_since;

    // Wheel
    Id wheel_target, pan_target, key_scroll;
    double wheel_last;
    int axis;             // of the swipe: 0 undecided, 1 down, 2 sideways
    float acc_x, acc_y;
    float pan_dx, free_dx, free_dy, free_speed; // free_speed: by which a list that scrolls by itself takes free_dy (speed_of)
    Id zoom_target; float zoom_by; // Ctrl and the wheel, or a pinch: 1.08 is 8 % larger; 0: nothing came
    bool pan_end;
    Id pan_open;          // moves sideways and has not been told the end yet
    double pan_until;     // steps of a wheel have no end of their own: they end after a rest; 0: fingers
    Id pan_lost;          // its movement ended without the fingers being lifted
    bool ime_on;            // a text field told the input method where it is

    // Dragging inside the app, or from outside
    struct { bool active, outside, own, unsure, drop, accepted; char kind[64], label[128]; Buf data; int count; Vec(char *) mimes; const char *accept; Vec(Offer) offers; int landing; bool waits; u64 meant; bool drawn; Rect label_at; DragDataFn fn; void *user; } drag;
    u64 drop_for;         // ui_drop_for
    Vec(struct { int no; u64 what; }) landings; // what was let go of, and on what, until its data comes
    bool drop_lost, drop_failed; // since the last frame: it came for something that is gone, or did not come
    char a11y_title[200]; // see ui_access_title
    struct { char kind[16], mime[96]; Buf data; } drag_back; // see ui_drag_back; kind "": nothing is out there

    // State by id
    Kept **tab;
    int ntab, tab_cap;
    u64 secrets;         // the last frame with a field for a password
    double swept;
};

// ── ui.c ────────────────────────────────────────────────────────
void *ui_state_ex(UI *ui, Id key, size_t size, double ttl, void (*drop)(void *));
void *ui_state_find(UI *ui, Id key);
bool ui_hover_ex(UI *ui, Id id, Rect r, bool solid, bool control);
bool ui_icon_button_ex(UI *ui, Id id, Rect r, Icon icon, const char *tooltip, int flags, bool tab); // tab: in the Tab order
Hit ui_hit_ex(UI *ui, Id id, Rect r, bool control);  // control: small slips still click, and a press keeps the text field focused
void ui_claim(UI *ui, Id id, int keys);              // focused control: 1 Enter and Space, 2 arrows
bool ui_key_raw(UI *ui, int key, int mods);          // regardless of claims and typing
void ui_layer_enter(UI *ui, Id layer, DrawList *d, Overlay *ov);
void ui_layer_leave(UI *ui);
void ui_moving(UI *ui);                              // another frame, please
float ui_dt_spring(double *x, double *v, double target, double w, double dt);
Rect ui_clip(UI *ui);
void ui_node(UI *ui, Id id, Rect r, const char *role, const char *name, const char *value);
AccessNode *ui_node_last(UI *ui, Id id); // of this frame, or NULL
void ui_reveal(UI *ui, Id scroll, Rect r); // what stands at r in the window, with some of its neighbours
bool ui_ring(UI *ui, Id id);     // ui_focus_visible without joining the Tab order
void ui_set_focus(UI *ui, Id id, bool visible);
bool ui_is_text(UI *ui, Id id);  // a text field of this frame
bool ui_near(float a, float b);
float ui_snap(UI *ui, float v);  // to whole device pixels
TextStyle ui_type_w(UI *ui, Type t, int weight);
void ui_floating(UI *ui, Rect r, float radius); // the surface of something that floats

// ── ui_a11y.c ───────────────────────────────────────────────────
typedef Vec(UI *) UIs;
extern UIs ui_all;
void ui_a11y_open(UI *ui);
void ui_a11y_close(UI *ui);
void ui_a11y_frame(UI *ui);
void ui_a11y_say(const char *text);
bool ui_asked(UI *ui, Id id, int what); // ASK_*, true once

// ── ui_widgets.c ────────────────────────────────────────────────
const char *ui_key_text(UI *ui, const char *combo); // "ctrl+shift+k": "Ctrl Shift K"; frame arena

// ── ui_scroll.c ─────────────────────────────────────────────────
void ui_wheel_event(UI *ui, const Event *e, double t);
bool ui_zone_open(const UIState *s, const WheelZone *z, float x, float y); // it is there, and no later cover of its layer
bool ui_hidden(const UIState *s, Id layer, int from, Rect r); // all of r lies under a cover that came after the first `from`: no keys go there, and nothing of it is told
bool ui_under(UI *ui);            // the pointer is on something that will lie over what is being built
void ui_pan_lost(UI *ui);         // something else goes on while fingers swipe: what they moved goes back
void ui_scroll_show(UI *ui, Id id, float y, float h); // ui_scroll_to without the movement
void ui_scroll_keys(UI *ui);     // what is left over of PgUp and friends

// ── ui_overlay.c ────────────────────────────────────────────────
Overlay *ui_ov_find(UI *ui, Id id);
Overlay *ui_ov_top(UI *ui);
Overlay *ui_ov_push(UI *ui, OvKind kind, Id id, Rect anchor);
void ui_ov_follow(UI *ui, Overlay *o); // the anchor moves along with what it belongs to
int ui_layer_rank(UI *ui, Id layer);
bool ui_ov_contains(const Overlay *o, float x, float y);
bool ui_toast_aimed(UI *ui, float *x, float *y, bool down); // the left button goes down or up there: where the button of a message stands now that stood there a moment ago
void ui_ov_sweep(UI *ui, bool all);
void ui_ov_compose(UI *ui);      // dim, overlays, toasts, tooltip, what is being dragged
void ui_overlay_free(UI *ui);
Image *ui_drag_picture(UI *ui);  // what hangs from the pointer, for a drag that leaves the window
