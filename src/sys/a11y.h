// Screen readers: the widgets of the last frame, offered on the accessibility
// bus (AT-SPI), so that Orca can read and operate the app. Costs nothing while
// no screen reader runs. For the toolkit; everything on the interface thread.
//
//   a11y_start(wake, act, user);                   once, after bus_start
//   at the end of a frame, if a11y_active():       a11y_frame(win, title, w, h, active, nodes, n, focus);
//   when a window closes:                          a11y_gone(win);
//   when a toast appears, or anything unasked for: a11y_say("Archived", false);
#pragma once
#include "draw/draw.h"

// role: button toggle switch checkbox radio link text password label paragraph heading list listitem listbox option menu
// menuitem tab tablist toolbar tree treeitem grid cell image progress slider scrollbar splitter separator dialog alert status
// tooltip article document event file token stamp group combobox calendar (spaces and dashes do not count)
// value: for checkbox, switch, radio, tab, option and other items their state: "1", "on", "selected" or "0", "off", NULL; "2", "mixed".
// For text the contents, for password anything of the right length (only its length is told). Otherwise read out after the name
enum {
    A11Y_DISABLED = 1, A11Y_ON = 2, A11Y_READONLY = 4, A11Y_MULTILINE = 8, A11Y_EXPANDABLE = 16, A11Y_EXPANDED = 32,
    A11Y_CARET = 64,    // caret, from and to are set
};
typedef struct {
    u64 id;             // unique in the window and the same in every frame
    Rect r;             // in the window
    const char *role, *name, *value;
    // The rest may stay zero
    const char *hint;   // a longer explanation, the tooltip
    u64 parent;         // a node before this one; 0: the window itself
    int flags, level;   // level: of a heading
    double number, lo, hi; // sliders and progress, when lo < hi
    int caret, from, to; // byte offsets in value; from == to: nothing selected
} A11yNode;

typedef enum {
    A11Y_CLICK,         // as if clicked with the pointer
    A11Y_FOCUS,
    A11Y_SHOW,          // scroll it into view
    A11Y_SET,           // a slider: number
    A11Y_SELECT,        // in a text: from and to in bytes; equal: only move the caret
} A11yDo;
typedef void (*A11yAct)(void *win, u64 id, A11yDo what, double number, int from, int to, void *user);

void a11y_start(void (*wake)(void *user), A11yAct act, void *user); // wake: somebody listens now, please draw a frame
bool a11y_active(void);
void a11y_frame(void *win, const char *title, float w, float h, bool active, const A11yNode *nodes, int n, u64 focus); // copies all it needs
void a11y_gone(void *win);
void a11y_say(const char *text, bool urgent); // urgent interrupts what is being read
