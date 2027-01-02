// Widgets. Immediate mode: a view is a function that is called for every frame,
// draws itself into rectangles and returns what the user did. State that must
// outlive the frame is kept by id.
#pragma once
#include "base/base.h"
#include "draw/draw.h"
#include "wl/wl.h"

typedef u64 Id;
#define ID(...) ui_id(ui, __VA_ARGS__) // printf-style; unique within the pushed scope

typedef struct {
    bool dark;
    Color ink, desk, sheet, raised;     // window, list, letter, menus and dialogs
    Color text, text2, text3;           // full, second, third level (all readable)
    Color line;                         // hairlines
    Color hover, press, select;         // washes over a surface
    Color accent, on_accent, accent_soft; // post yellow or what was chosen in its place, text on it, a wash of it
    Color accent_line;                  // the same where a thin line, a dot or a cursor has to be seen by itself: 3 to 1 on every ground
    Color star, star_line;              // of a star and its edge: yellow, whatever the accent is
    Color find;                         // laid under a word that was looked for
    Color link, danger, ok, warn;
    Color shadow;
} Theme;

typedef enum { T_TINY, T_SMALL, T_BODY, T_BODY_MED, T_BODY_BOLD, T_READ, T_READ_BOLD, T_HEAD, T_TITLE, T_HERO, T_MONO, T_COUNT } Type;

typedef struct UI UI;
struct UI {
    Window *win;
    DrawList *d;      // changes between ui_popup_begin and _end (and modals): always write ui->d, do not keep a copy
    const Theme *t;
    Arena frame;      // strings that live for this frame
    float w, h;
    double now, dt;
    // Input of this frame. Read them through the calls below where possible.
    float mx, my;
    int mods;
    bool reduce_motion;
    float text_scale; // from the settings, 1 = normal
    struct UIState *s; // private
};

UI *ui_new(Window *w);
void ui_free(UI *ui);
void ui_event(UI *ui, const Event *e);   // feed every window event
void ui_begin(UI *ui);
void ui_end(UI *ui);                     // draws overlays; asks for another frame while something moves
void ui_set_theme(bool dark);
const Theme *ui_theme(bool dark);
// The colour of the one action that matters, of focus and of what is new, in both themes at once; 0: post yellow. Any colour
// will do: it is made lighter or darker for each theme until lines and marks have 3 to 1 against every ground, text 4.5
#define POST_YELLOW 0xFFFFCB2E
void ui_set_accent(Color c);
Theme ui_theme_with(bool dark, Color accent); // how a theme would look with it
float ui_line(UI *ui, float px);  // of a line of text that takes so many at the normal size: more where text is larger
TextStyle ui_type(UI *ui, Type t);
void ui_repaint(UI *ui);                 // something changed outside of input
void ui_repaint_in(UI *ui, double seconds);
void ui_track(UI *ui);                   // this frame depends on where exactly the pointer is: draw again whenever it moves

// ── Ids, focus, raw input ───────────────────────────────────────
Id ui_id(UI *ui, const char *fmt, ...) PRINTF(2, 3);
Id ui_sub(Id id, u32 salt);              // another id that belongs to id
void ui_push_id(UI *ui, Id id);
void ui_pop_id(UI *ui);
bool ui_hover(UI *ui, Id id, Rect r);    // the topmost thing under the pointer, honouring clips and overlays
typedef struct { bool hover, held, clicked, right_clicked, middle_clicked, double_clicked, dragging, focused; float drag_dx, drag_dy;
    bool pressed;     // went down in this frame
    bool dropped;     // a drag ended in this frame, drag_dx and drag_dy say where; `clicked` stays false then
    int clicks;       // 1, 2, 3: of the press that is held or was just released
    bool keyed;       // `clicked` came from the keyboard or a screen reader: the pointer is somewhere else and says nothing
} Hit;                // hover stays true over smaller things inside r (buttons in a row); presses go to the topmost only
// Makes r clickable. When it has the focus Enter and Space click it, and the Menu key or Shift+F10 is a right click: a
// menu opened in that frame with ui_menu_open comes up at r, whatever the point says
Hit ui_hit(UI *ui, Id id, Rect r);
Rect ui_here(UI *ui);                    // where the last thing was done: the point of a press, or what the keyboard pressed. For what opens there
void ui_focusable(UI *ui, Id id, Rect r); // joins the Tab order
void ui_focus(UI *ui, Id id);            // 0: nothing
bool ui_has_focus(UI *ui, Id id);
bool ui_focus_visible(UI *ui, Id id);    // focused through the keyboard: draw the ring. An id with a ui_hit joins the Tab order by asking
bool ui_focus_within(UI *ui, Rect r);    // the keyboard is on something in r: keep showing buttons that only show while a row is in use
void ui_focus_ring(UI *ui, Rect r, float radius);
void ui_frame(UI *ui, Rect r, float radius, float width); // the accent around a field in use, or a place that takes what is held over it
void ui_star(UI *ui, float x, float y, float size);       // of a starred letter
void ui_dot(UI *ui, float cx, float cy, float radius);    // "new"
void ui_cursor(UI *ui, Cursor c);
bool ui_key(UI *ui, int key, int mods);  // pressed in this frame and not used yet; uses it up
bool ui_shortcut(UI *ui, const char *combo); // "ctrl+shift+k", "g i" (a sequence), "?"; never while typing unless it has ctrl or alt
bool ui_typing(UI *ui);                  // a text field has the focus
bool ui_covered(UI *ui);                 // a menu or dialog lies over what is being built
bool ui_lies_over(UI *ui);               // anything is open over the window: a dialog, a drawer, a menu, a popup
void ui_capture_escape(UI *ui);          // in this frame Esc is the caller's: the overlay around it stays open
void ui_push_clip(UI *ui, Rect r, float radius); // clips drawing and the pointer (dl_push_clip clips drawing only)
void ui_pop_clip(UI *ui);
// r lies over what this layer has drawn so far: there the wheel, a finger, what is dragged and a screen reader find only
// what comes after it. Dialogs, menus and popups are layers of their own and need no such word
Hit ui_cover(UI *ui, Id id, Rect r);
// For a view that looks at events before the toolkit does: whether x, y is on its ground and nothing lies over it there
void ui_ground(UI *ui, Id id, Rect r);   // in every frame
bool ui_reaches(UI *ui, Id id, float x, float y);
// Sideways touchpad or wheel movement over r in this frame; *end, PAN_LIFTED: fingers lifted, or the wheel at rest.
// PAN_LOST: it was cut short (the pointer goes elsewhere, a menu opens, the compositor takes it): what it moved goes back to where it began
typedef enum { PAN_GOES, PAN_LIFTED, PAN_LOST } PanEnd;
float ui_pan_x(UI *ui, Id id, Rect r, PanEnd *end);

// The wheel or touchpad moved over r in this frame and nothing else took it; uses the movement up
bool ui_wheel(UI *ui, Rect r, float *dx, float *dy);
// Ctrl and the wheel, or two fingers that pinch, over r in this frame: how many times larger, 1 if nothing came. Called in
// every frame it has the first claim there, whatever scrolls in r
float ui_zoom(UI *ui, Id id, Rect r);
float ui_zoom_of(const Event *e); // the same of one event, for who sees it before the widgets

// For the text editor and anything else that takes typing.
// This frame's events in their order (keys, text, preedit, buttons, motion, drags), strings in the frame arena.
// A key with `key` KEY_NONE and a text "" have been used up: ui_key and ui_shortcut do that, and so must you when you
// take a key. What is left over goes to Tab, Esc and scrolling. *n is 0 while a menu or dialog covers the caller.
// Input acts strictly in the order in which it came: a frame gets one key with its text, one press, one release, one
// commit of an input method, or a run of movements. While more is waiting frames follow at once, without being shown.
// A frame that gets nothing although something waits has an EV_FRAME in this list: n is 0 only when nothing is left
Event *ui_events(UI *ui, int *n);
// Before a window goes, is locked, or the program ends: what waits acts first, in its order, one frame after the other as
// fast as they can be drawn and without being shown. False: something waits, and fn is called from the loop when all has
// acted. True: nothing waits, and nothing is called: go on. After a second of this, or behind a very long queue, letters
// go in together instead of one by one; nothing is ever left out. When the window goes on its way fn is not called
bool ui_finish(UI *ui, void (*fn)(void *), void *user);
bool ui_finish_all(void (*fn)(void *), void *user); // of all windows, except for one whose frame is being drawn right now
void ui_finish_now(void);  // the same at once, for when the loop will not run again
void ui_take_over(UI *ui, UI *from); // what was typed into `from` and waits there belongs to ui: before ui_free(from), when a view moves
void ui_hold(UI *ui, bool on); // what is asked for comes from outside in a moment (a paste): input waits for it, half a second at the most
void ui_text_target(UI *ui, Id id); // every frame: id is a text field, so plain keys are typing while it has the focus

// ── State and motion ────────────────────────────────────────────
void *ui_state(UI *ui, Id id, size_t size); // zeroed at first; dropped when unused for a while
float ui_anim(UI *ui, Id id, float target, float seconds); // eases to target, starts there
float ui_spring(UI *ui, Id id, float target);
float ui_ease(float t);                  // 0..1, ease out

// ── Layout helpers ──────────────────────────────────────────────
typedef struct { Rect view; float content; float *offset; Id id; Rect clip; } Scroll;
Scroll ui_scroll_begin(UI *ui, Id id, Rect view, float content_height); // clips, offsets; draw at view.y - *offset
void ui_scroll_end(UI *ui, Scroll *s);   // the scroll bar
// Brings a span into view, smoothly. y counts from the top of the content; with id 0 it is the scroll area that is open
// right now (nothing happens outside of one) and y is where the span stands in the window
void ui_scroll_to(UI *ui, Id id, float y, float h);
// What lies above the view in the open scroll area became taller by `by`: from the next frame on it is scrolled so much
// further, so that nothing moves on the screen
void ui_scroll_shift(UI *ui, float by);
float *ui_scroll_offset(UI *ui, Id id);
// Drag to resize, or Tab to it and use the arrows (with Shift in larger steps), Home and End; returns the value.
// Name it with ui_access(ui, id, handle, "splitter", tr("..."), NULL)
bool ui_let_go(UI *ui, Id id);           // the button that held it went up in this frame: what was set by hand is settled now
float ui_splitter(UI *ui, Id id, Rect handle, float value, float lo, float hi);
float ui_splitter_to(UI *ui, Id id, Rect handle, float value, float lo, float hi, float standard); // a double click gives `standard`
float ui_splitter_right(UI *ui, Id id, Rect handle, float value, float lo, float hi, float standard); // the same for what lies at the right of the line

// ── Widgets ─────────────────────────────────────────────────────
enum { BTN_PLAIN = 0, BTN_PRIMARY = 1, BTN_QUIET = 2, BTN_DANGER = 4, BTN_ON = 8, BTN_DISABLED = 16, BTN_LEFT_ALIGN = 32, BTN_SMALL = 64,
    BTN_PASSING = 128 }; // comes and goes with the pointer, as those on a row: messages need not keep off it
bool ui_button(UI *ui, Id id, Rect r, Icon icon, const char *label, int flags);
float ui_button_width(UI *ui, Icon icon, const char *label, int flags);
bool ui_icon_button(UI *ui, Id id, Rect r, Icon icon, const char *tooltip, int flags); // tooltip also names it: "Archive|e" shows the shortcut
bool ui_link(UI *ui, Id id, float x, float baseline, Type t, const char *text);
void ui_text(UI *ui, Rect r, Type t, Color c, int align, const char *s);
void ui_textf(UI *ui, Rect r, Type t, Color c, int align, const char *fmt, ...) PRINTF(6, 7);
bool ui_toggle(UI *ui, Id id, Rect r, bool *on);      // true when changed
bool ui_checkbox(UI *ui, Id id, Rect r, int *state, const char *label); // 0, 1, 2 = mixed
bool ui_radio(UI *ui, Id id, Rect r, bool on, const char *label);
bool ui_segmented(UI *ui, Id id, Rect r, const char *const *items, int n, int *sel);
bool ui_select(UI *ui, Id id, Rect r, const char *const *items, int n, int *sel);
bool ui_slider(UI *ui, Id id, Rect r, float *v, float lo, float hi);
void ui_progress(UI *ui, Rect r, float v);             // v < 0: working, length unknown
void ui_spinner(UI *ui, float cx, float cy, float radius, Color c);
void ui_badge(UI *ui, Rect r, const char *s, bool strong);
// A closable chip that is also a Hit goes with Delete or Backspace when it has the focus
float ui_chip(UI *ui, Id id, float x, float y, Icon icon, const char *s, Color c, bool closable, Hit *hit, bool *close); // returns the width
void ui_separator(UI *ui, Rect r);
void ui_tooltip(UI *ui, Id id, Rect r, const char *text); // appears after a moment over r
void ui_empty(UI *ui, Rect r, Icon icon, const char *title, const char *hint);

// Text fields: src/ui/edit.h has the engine
typedef struct { const char *placeholder; Icon icon; bool password, multiline, borderless, clearable, select_all_on_focus; Type type; } FieldOpt;
enum { FIELD_CHANGED = 1, FIELD_ENTER = 2, FIELD_ESC = 4, FIELD_BLUR = 8 };
// Edits text in place; returns FIELD_*. Esc in a field also closes the popup it stands in: a view that takes a step back
// with FIELD_ESC instead calls ui_capture_escape in that frame
int ui_field(UI *ui, Id id, Rect r, Buf *text, FieldOpt opt);

// ── Overlays: over everything, closed by Esc or a click outside ─
typedef struct {
    const char *label, *shortcut;
    Icon icon;
    int id;           // returned; 0 with label NULL: a separator
    bool disabled, checked, danger;
    const char *hint; // right-hand text, or a second line when long or next to a shortcut
    Color dot;        // a coloured dot instead of an icon
    int submenu;      // index of the first item of a submenu in `items`, with its count
    int submenu_n;
} MenuItem;             // a label with id 0 and no submenu is a heading; submenu items may lie inside or behind the n of ui_menu
void ui_menu_open(UI *ui, Id owner, float x, float y);   // at a point
void ui_menu_open_rect(UI *ui, Id owner, Rect anchor);   // under a button
// Call every frame; returns the chosen id once, or 0. searchable: type to filter
int ui_menu(UI *ui, Id owner, const MenuItem *items, int n, bool searchable);
bool ui_menu_is_open(UI *ui, Id owner);

// The surface is exactly *body, w x h (smaller when the window is): leave your own margins, 12 in a popup, 24 in a dialog.
void ui_popup_open(UI *ui, Id id, Rect anchor);
bool ui_popup_begin(UI *ui, Id id, float w, float h, Rect *body); // true while open: draw into body, then ui_popup_end
void ui_popup_end(UI *ui);
void ui_popup_close(UI *ui, Id id);
bool ui_popup_is_open(UI *ui, Id id);

// A dialog sheet with a dimmed ground. *open goes false on Esc or a click outside
// one that asks for the size of the window or more covers it all, without margin, corners or edge
bool ui_modal_begin(UI *ui, Id id, bool *open, float w, float h, Rect *body);
void ui_modal_end(UI *ui);
// The same as a sheet that comes out of the left or the right edge of over. Ends with ui_modal_end
bool ui_drawer_begin(UI *ui, Id id, bool *open, Rect over, float w, bool right, Rect *body);
// Asks a question; returns 0 while open, 1 for yes, 2 for no
int ui_confirm(UI *ui, Id id, bool *open, const char *title, const char *text, const char *yes, bool danger);
// The answers of a question, the safe one first: beside each other at the right, or one under the other where they do not fit
typedef struct { Id id; const char *label; int flags; } Choice; // flags: BTN_*
float ui_answers_width(UI *ui, const Choice *v, int n);                    // that they need beside each other
float ui_answers_height(UI *ui, const Choice *v, int n, float w, float h); // in this width, each h high
int ui_answers(UI *ui, const Choice *v, int n, Rect r, float h);           // which was pressed, or -1. Enter is the yellow one, if that is no danger
bool ui_enter_is(UI *ui, Id id); // in a dialog, before the button: it has the focus where the keyboard is in use. True: Enter was pressed, and the focus is on no other button
int ui_confirm_ex(UI *ui, Id id, bool *open, const char *title, const char *text, const char *yes, const char *no, bool danger); // no: what the safe answer does, "Keep editing"; NULL: "Cancel"

typedef enum { TOAST_LOST, TOAST_WAITS, TOAST_STOOD } ToastFate;
u64 ui_toast_kept(UI *ui, const char *text); // the same without a button, and its number, to ask what became of it:
ToastFate ui_toast_fate(UI *ui, u64 no);     // STOOD: for as long as it takes to read it, or somebody has clicked it away; LOST: others have pushed it out before
void ui_toast(UI *ui, const char *text, const char *action, void (*fn)(void *), void *user); // bottom centre, 6 s, or as long as it takes to read; action may be NULL
float ui_reading(const char *text); // so many seconds it takes to read, 6 at least
bool ui_toast_fits(UI *ui, const char *text, const char *action); // whole, in the lines a toast has
// Stays for `seconds` whether or not the pointer rests on it, with a small ring that shows them running out
void ui_toast_for(UI *ui, const char *text, const char *action, double seconds, void (*fn)(void *), void *user);
// The same message in other words: the one that stands there with this fn and user. It keeps its button, also for who is just pressing it. seconds <= 0: for as long as it takes to read. false: there is none
bool ui_toast_reword(UI *ui, const char *text, double seconds, void (*fn)(void *), const void *user);
void ui_toast_drop(UI *ui, void (*fn)(void *)); // toasts that were given this fn go away now, also those without a button
void ui_toasts_clear(UI *ui); // all of them, at once and without a farewell
void ui_toast_drop_one(UI *ui, void (*fn)(void *), const void *user); // only the one that would call fn(user)
void ui_toast_area(UI *ui, Rect r);    // in every frame that wants it: toasts stand in the middle of r at its lower edge, not of the window
void ui_toast_progress_stop(UI *ui, Id key, const char *text, float v, const char *action, void (*fn)(void *)); // with a button. action NULL: without it from now on
void ui_toast_progress(UI *ui, Id key, const char *text, float v); // v >= 1 finishes it, v >= 2 takes it away without a word: it failed, or something else says how it ended

// ── Drag and drop inside the app ────────────────────────────────
void ui_drag_begin(UI *ui, const char *kind, const void *data, size_t n, const char *label, int count);
// More forms of what is dragged, by MIME type, right after ui_drag_begin. When there are any, a drag that leaves the
// window goes on as one of the desktop, for other programs, with the kind itself first if that is a MIME type.
// data NULL: fn of ui_drag_lazy is asked once somebody wants it, maybe when the view is long gone
void ui_drag_offer(UI *ui, const char *mime, const void *data, size_t n);
void ui_drag_lazy(UI *ui, DragDataFn fn, void *user);
bool ui_drag_over(UI *ui, Rect r, const char *kind); // a drag of this kind is over r: highlight it
const void *ui_drop(UI *ui, Rect r, const char *kind, size_t *n); // dropped here in this frame
// Before ui_drag_over and ui_drop: what it would be dropped on, by a number that stays the same when that stands somewhere
// else, or something else stands here (a mailbox, an account); 0: whatever stands in this rectangle. The data of another
// program comes a while after the button has gone up, and goes to what was under it then, or to nobody, and that is said
u64 ui_drop_for(UI *ui, u64 what);        // returns what was set before
bool ui_dragging(UI *ui, const char *kind);
bool ui_drop_unsure(UI *ui);              // what ui_drop has just given: whether Ctrl was down with it cannot be told (Event.unsure)
void ui_drag_drawn(UI *ui);              // what is dragged is drawn already, where it would fall: no label beside the pointer in this frame
// What was dragged leaves the window as a drag of the desktop, one of whose names is `mime`, made up for this one time. Should
// it come back it is of this kind again, and brings the data that is remembered here, never what somebody offers under that
// name. Forgotten when that drag ends, wherever. Without this no drag from outside is of a kind without a slash
void ui_drag_back(UI *ui, const char *kind, const char *mime, const void *data, size_t n);
// A kind with a slash is a MIME type ("text/uri-list", "image/*"): drags from
// other programs show up under it in the same calls.

const char *ui_tr(const char *english); // the application's tr(), where there is one

// Screen readers: what a rectangle is. For an id that a widget has already noted in this frame it replaces the name and value
// ("text" is a field one types in; what only stands there is a "label" or a "paragraph")
void ui_access(UI *ui, Id id, Rect r, const char *role, const char *name, const char *value);
typedef struct {
    Id id;
    Rect r;
    const char *role, *name, *value;
    const char *hint;      // the shortcut or the tooltip, may be NULL
    double number, lo, hi; // of a slider or a progress bar, when lo < hi
    int caret, from, to;   // bytes in value, with has_caret
    bool has_caret;
    int text_flags;        // TEXT_*
    Id layer, scroll, parent;
    bool passing;          // comes and goes with the pointer
    bool quiet;            // ui_access_quiet
    int covers;            // how many ui_cover there were when it came
} AccessNode;
// For editors, after ui_access: where the cursor and the selection are, in bytes of the value; and whether a screen
// reader has asked for another place (true once)
enum { TEXT_MULTILINE = 1, TEXT_READONLY = 2 };
void ui_access_caret(UI *ui, Id id, int caret, int from, int to, int flags); // TEXT_*
bool ui_access_select(UI *ui, Id id, int *from, int *to);
// While owner has the keyboard, it is about node: the row the arrows went to, the suggestion Enter would take. In every frame
void ui_access_active(UI *ui, Id owner, Id node); // owner 0: while nothing has the keyboard, for a view whose arrows work without it
void ui_access_title(UI *ui, const char *title);             // what a screen reader calls the window, when that is not its title: a number in there would be told whenever it changes
bool ui_access_wanted(UI *ui);                               // somebody listens: only then is it worth much work
void ui_access_quiet(UI *ui, Id id);                         // a "status" is read out when it comes and when it changes. This one is not: it goes to and fro while one works
void ui_access_name(UI *ui, Id id, const char *name);        // another one than it has on the screen: several buttons that are called the same
void ui_access_hint(UI *ui, Id id, const char *hint);        // said once after the name, when the focus comes to it
const AccessNode *ui_access_nodes(UI *ui, int *n); // everything of the last frame, until the next ui_begin
bool ui_access_find(UI *ui, const char *name, const char *role, Rect *out); // role NULL: any; exact name, then prefix; topmost

// A key combination as people read it: "ctrl+shift+k" draws as keycaps, right-aligned when align is 1. Returns the width
float ui_keycaps(UI *ui, float x, float y, float h, int align, const char *combo);

extern double (*ui_clock)(void); // now_s; tests put their own here
