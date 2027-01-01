// The seat: pointer, keyboard, touch and the input method
#include "wl/wayland.h"
#include "base/loop.h"
#include "wl/keymap.h"
#include <math.h>
#include <sys/stat.h>
#include <unistd.h>

static const float WHEEL_STEP = 80;      // logical pixels for one notch
static const double DOUBLE_CLICK = 0.4, LONG_PRESS = 0.5;
static const float SLOP = 8, AWAY = -10000;

enum { SEATS_MAX = 4 };

typedef struct { float value, notches; bool stop; } Axis;
typedef struct { i32 id; float x0, y0, x, y; } Finger; // where it came down, where it is

struct Seat {
    u32 id, name, version;
    u32 pointer, keyboard, touch, shape, text; // objects
    u32 serial, press_serial;
    Data *data;

    Window *over;        // the pointer is in it
    u32 enter_serial;
    float x, y;
    u32 held;            // buttons, by bit
    int clicks, click_button;
    double click_time;
    float click_x, click_y;
    Axis axis[2];
    int axis_source;

    Window *focus;       // has the keyboard
    Keymap *map;
    u32 mods, group;     // as the compositor counts them
    Compose compose;
    int rate, delay;     // of repeat: per second, milliseconds
    u32 repeat_code;
    int repeat_timer;

    Window *touched;
    Finger fingers[2];
    int nfingers, down;  // that we follow; that are on the screen
    enum { TOUCH_NEW, TOUCH_SCROLL, TOUCH_HELD, TOUCH_DRAG, TOUCH_TWO, TOUCH_PAN, TOUCH_PINCH, TOUCH_DONE } touching;
    bool swiped; // one finger had moved already when the second came: lifted, that is no tap for the menu
    float spread, cx, cy; // between two fingers: their distance and middle, as told last
    int press_timer;

    Window *typing;      // the input method's focus
    bool ti_on;
    struct { char *preedit, *commit; int cursor; u32 before, after; } ti; // until done
    bool composing;
};
static Seat *seats[SEATS_MAX];
static Seat *active; // the one that was used last: moves, drags and the clipboard are its doing

static int mods_of(const Seat *s) { return keymap_mods(s->map, s->mods); }
u32 input_seat(void) { return active ? active->id : 0; }
u32 input_serial(void) { return active ? active->serial : 0; }
u32 input_press_serial(void) { return active ? active->press_serial : 0; }
int input_mods(void) { return active ? mods_of(active) : 0; }
Data *input_data(void) { return active ? active->data : NULL; }
static bool focused_by_other(const Seat *s, const Window *w) {
    for (int i = 0; i < SEATS_MAX; i++) if (seats[i] && seats[i] != s && seats[i]->focus == w) return true;
    return false;
}

// ── Pointer ─────────────────────────────────────────────────────
static void show_cursor(Seat *s, const Window *w) {
    if (!w || w != s->over || !s->pointer) return;
    static const u8 shapes[] = {
        [CUR_DEFAULT] = 1, [CUR_POINTER] = 4, [CUR_TEXT] = 9, [CUR_GRAB] = 16, [CUR_GRABBING] = 17, [CUR_COL_RESIZE] = 30, [CUR_ROW_RESIZE] = 31,
        [CUR_NOT_ALLOWED] = 15, [CUR_COPY] = 12, [CUR_N] = 19, [CUR_S] = 22, [CUR_E] = 18, [CUR_W] = 25, [CUR_NE] = 20, [CUR_NW] = 21,
        [CUR_SE] = 23, [CUR_SW] = 24,
    };
    ShmSurface *pic;
    int hx, hy;
    if (w->cursor == CUR_HIDDEN) wire_send(s->pointer, 0, "uoii", s->enter_serial, 0u, 0, 0);
    else if (s->shape) wire_send(s->shape, 1, "uu", s->enter_serial, (u32)((unsigned)w->cursor < COUNT(shapes) ? shapes[w->cursor] : 1));
    else if (theme_cursor(w->cursor, w->scale120, &pic, &hx, &hy)) wire_send(s->pointer, 0, "uoii", s->enter_serial, pic->surface, hx, hy);
}
void input_cursor(Window *w) { for (int i = 0; i < SEATS_MAX; i++) if (seats[i]) show_cursor(seats[i], w); }
static void count_click(Seat *s, float x, float y, int b) {
    double now = now_s();
    float near = s->touched ? 20 : 5;
    bool again = b == s->click_button && now - s->click_time < DOUBLE_CLICK && fabsf(x - s->click_x) < near && fabsf(y - s->click_y) < near;
    s->clicks = again && s->clicks < 3 ? s->clicks + 1 : 1;
    s->click_button = b;
    s->click_time = now;
    s->click_x = x;
    s->click_y = y;
}
static void button(Seat *s, Window *w, float x, float y, int b, bool down) {
    if (down) {
        count_click(s, x, y, b);
        s->held |= 1u << b;
    } else {
        if (!(s->held >> b & 1)) return;
        s->held &= ~(1u << b);
    }
    win_emit(w, &(Event){.type = EV_BUTTON, .x = x, .y = y, .button = b, .down = down, .clicks = s->clicks, .mods = mods_of(s)});
}
static void pointer_left(Seat *s) {
    Window *w = s->over;
    if (!w) return;
    s->over = NULL;
    // The compositor took the pointer with a button down, to move the window or for a drag: we will not hear of its release
    for (int b = 0; b < 32 && s->held; b++) button(s, w, AWAY, AWAY, b, false);
    s->held = 0;
    memset(s->axis, 0, sizeof s->axis);
    win_emit(w, &(Event){.type = EV_LEAVE, .x = AWAY, .y = AWAY});
}
static void motion(Seat *s) {
    if (s->over) win_emit(s->over, &(Event){.type = EV_MOTION, .x = s->x, .y = s->y, .mods = mods_of(s)});
}
static void scroll_done(Seat *s) {
    Axis v = s->axis[0], h = s->axis[1];
    int source = s->axis_source;
    memset(s->axis, 0, sizeof s->axis);
    s->axis_source = -1;
    if (!s->over || (v.value == 0 && h.value == 0 && v.notches == 0 && h.notches == 0 && !v.stop && !h.stop)) return;
    Event e = {.type = EV_SCROLL, .x = s->x, .y = s->y, .mods = mods_of(s)};
    // A wheel counts notches; old compositors say 10 or 15 units for each instead
    bool wheel = source == 0 || source == 3 || v.notches != 0 || h.notches != 0 || source < 0;
    if (wheel) {
        e.dy = (v.notches != 0 ? v.notches : v.value / 15) * WHEEL_STEP;
        e.dx = (h.notches != 0 ? h.notches : h.value / 15) * WHEEL_STEP;
        if (e.mods & MOD_SHIFT && e.dx == 0) { e.dx = e.dy; e.dy = 0; }
    } else {
        e.dx = h.value;
        e.dy = v.value;
        e.smooth = true;
        e.stop = v.stop || h.stop;
    }
    if (e.dx != 0 || e.dy != 0 || e.stop) win_emit(s->over, &e);
}
static void on_pointer(u32 id UNUSED, int op, Msg *m, void *user) {
    Seat *s = active = user;
    u32 a;
    switch (op) {
    case 0: { // enter
        s->enter_serial = msg_u32(m);
        Window *w = window_of(msg_u32(m));
        s->x = msg_fixed(m);
        s->y = msg_fixed(m);
        if (s->over && s->over != w) pointer_left(s);
        s->over = w;
        s->axis_source = -1;
        show_cursor(s, w);
        motion(s);
        break;
    }
    case 1: pointer_left(s); break;
    case 2:
        msg_u32(m);
        s->x = msg_fixed(m);
        s->y = msg_fixed(m);
        motion(s);
        break;
    case 3: { // button
        u32 serial = msg_u32(m);
        msg_u32(m);
        u32 code = msg_u32(m), state = msg_u32(m);
        static const i8 buttons[] = {BTN_LEFT, BTN_RIGHT, BTN_MIDDLE, BTN_BACK, BTN_FORWARD, BTN_FORWARD, BTN_BACK};
        if (state) s->serial = s->press_serial = serial;
        if (s->over && code >= 0x110 && code - 0x110 < COUNT(buttons)) button(s, s->over, s->x, s->y, buttons[code - 0x110], state != 0);
        break;
    }
    case 4: // axis
        msg_u32(m);
        a = msg_u32(m);
        if (a < 2) s->axis[a].value += msg_fixed(m);
        if (s->version < 5) scroll_done(s);
        break;
    case 5: scroll_done(s); break; // frame
    case 6: s->axis_source = msg_range(m, 0, 3); break;
    case 7:
        msg_u32(m);
        a = msg_u32(m);
        if (a < 2) s->axis[a].stop = true;
        break;
    case 8: // axis_discrete, replaced by value120 in version 8
        a = msg_u32(m);
        if (a < 2 && s->version < 8) s->axis[a].notches += (float)msg_range(m, -100, 100);
        break;
    case 9:
        a = msg_u32(m);
        if (a < 2) s->axis[a].notches += (float)msg_range(m, -12000, 12000) / 120;
        break;
    }
}

// ── Keyboard ────────────────────────────────────────────────────
static void stop_repeat(Seat *s) {
    if (s->repeat_timer) loop_cancel(s->repeat_timer);
    s->repeat_timer = 0;
}
static void press(Seat *s, u32 code, bool repeat) {
    Window *w = s->focus;
    if (!w) return;
    u32 used;
    Sym syms[8];
    int n = keymap_syms(s->map, code, s->mods, s->group, syms, COUNT(syms), &used);
    int mods = mods_of(s), chord = keymap_mods(s->map, s->mods & ~used) & (MOD_CTRL | MOD_ALT | MOD_SUPER);
    Sym sym = n ? syms[0] : 0;
    if (sym & SYM_OTHER) return; // Shift and the like; media keys

    // Dead keys and Compose use up what belongs to them
    char composed[32] = "";
    int c = chord ? COMPOSE_NONE : compose_feed(&s->compose, sym, composed);
    if (c == COMPOSE_WAIT || sym & (SYM_DEAD | SYM_COMPOSE)) {
        if (*composed) win_emit(w, &(Event){.type = EV_TEXT, .text = composed, .mods = mods});
        return;
    }
    u32 v = SYM_VALUE(sym);
    bool command = v >= 0x110000 || v < 0x20 || v == KEY_DELETE; // no character: Enter, arrows
    int key = 0;
    if (sym && command) key = (int)v;
    else if (sym & SYM_KEYPAD) key = (int)cp_lower(v);
    else {
        bool latin = !w->ti_enabled || mods & (MOD_CTRL | MOD_ALT | MOD_SUPER);
        key = (int)(latin ? keymap_latin(s->map, code, s->group) : keymap_base(s->map, code, s->group));
        if (!key && sym) key = (int)cp_lower(v);
    }
    Buf text = {.secret = true};
    if (c == COMPOSE_TEXT) buf_str(&text, composed);
    else if (!chord) for (int i = 0; i < n; i++) {
        u32 ch = syms[i] & (SYM_OTHER | SYM_DEAD | SYM_COMPOSE) ? 0 : SYM_VALUE(syms[i]);
        if (ch >= 0x20 && ch != KEY_DELETE && ch < 0x110000) buf_utf8(&text, ch);
    }
    if (key && c != COMPOSE_TEXT) win_emit(w, &(Event){.type = EV_KEY, .key = key, .mods = mods, .down = true, .repeat = repeat});
    // Closed by its own shortcut? win_emit knows, and says nothing more
    if (text.n) win_emit(w, &(Event){.type = EV_TEXT, .text = text.p, .mods = mods, .repeat = repeat});
    buf_free(&text);
}
static void repeat(void *user) {
    Seat *s = user;
    s->repeat_timer = loop_timer(1.0 / s->rate, repeat, s);
    press(s, s->repeat_code, true);
}
static void set_focus(Seat *s, Window *w) {
    if (s->focus == w) return;
    Window *old = s->focus;
    s->focus = w;
    s->compose = (Compose){0};
    stop_repeat(s);
    if (old && !focused_by_other(s, old)) { old->focused = false; win_emit(old, &(Event){.type = EV_FOCUS}); }
    if (w && !w->focused) { w->focused = true; win_emit(w, &(Event){.type = EV_FOCUS, .focused = true}); }
}
static void read_keymap(Seat *s, Msg *m) {
    u32 format = msg_u32(m), size = msg_u32(m);
    struct stat st;
    // Read, not mapped: a file that shrinks under a mapping would kill us
    if (format != 1 || m->fd < 0 || size > 8 << 20 || fstat(m->fd, &st) || !S_ISREG(st.st_mode)) return;
    char *text = xmalloc((size_t)size + 1);
    size_t n = 0;
    for (ssize_t r; n < size && (r = pread(m->fd, text + n, size - n, (off_t)n)) > 0;) n += (size_t)r;
    text[n] = 0;
    Keymap *map = keymap_parse(text, n);
    free(text);
    if (!map) { log_msg("the compositor's keymap cannot be read"); return; }
    keymap_free(s->map);
    s->map = map;
    s->mods = s->group = 0;
    s->compose = (Compose){0};
    stop_repeat(s);
}
static void on_keyboard(u32 id UNUSED, int op, Msg *m, void *user) {
    Seat *s = active = user;
    switch (op) {
    case 0: read_keymap(s, m); break;
    case 1: s->serial = msg_u32(m); set_focus(s, window_of(msg_u32(m))); break;
    case 2: set_focus(s, NULL); break;
    case 3: { // key
        u32 serial = msg_u32(m);
        msg_u32(m);
        u32 code = msg_u32(m), state = msg_u32(m);
        if (code > 0xFFFF) break;
        code += 8;
        if (state == 0) {
            if (code == s->repeat_code) stop_repeat(s);
            break;
        }
        s->serial = serial;
        if (state == 1 && s->rate > 0 && s->focus && keymap_repeats(s->map, code)) {
            stop_repeat(s);
            s->repeat_code = code;
            s->repeat_timer = loop_timer(s->delay / 1000.0, repeat, s);
        }
        press(s, code, state == 2);
        break;
    }
    case 4: { // modifiers
        msg_u32(m);
        u32 depressed = msg_u32(m), latched = msg_u32(m), locked = msg_u32(m);
        const int had = mods_of(s);
        s->mods = depressed | latched | locked;
        s->group = msg_u32(m);
        if (mods_of(s) != had) motion(s);
        data_drag_mods(mods_of(s) != had); // Ctrl alone: what is held over a mailbox would be copied now, and the pointer has not moved
        break;
    }
    case 5:
        s->rate = msg_range(m, 0, 1000);
        s->delay = msg_range(m, 1, 60000);
        if (!s->rate) stop_repeat(s);
        break;
    }
}

// ── Touch ───────────────────────────────────────────────────────
// One finger taps, scrolls, or holds: after a hold it drags, and lifted without
// moving it asks for the menu. Two fingers scroll, pinch, or tap for the menu.
static void stop_press_timer(Seat *s) {
    if (s->press_timer) loop_cancel(s->press_timer);
    s->press_timer = 0;
}
static void touch_emit(const Seat *s, Event e) {
    e.mods |= mods_of(s);
    e.touch = true;
    if (s->touched) win_emit(s->touched, &e); // an event before may have closed it
}
static void finger_motion(Seat *s, float x, float y) { touch_emit(s, (Event){.type = EV_MOTION, .x = x, .y = y}); }
static void finger_button(Seat *s, float x, float y, int b, bool down) {
    touch_emit(s, (Event){.type = EV_BUTTON, .x = x, .y = y, .button = b, .down = down, .clicks = s->clicks});
}
static void finger_gone(Seat *s) { touch_emit(s, (Event){.type = EV_LEAVE, .x = AWAY, .y = AWAY}); } // a finger does not hover
static void tap(Seat *s, float x, float y, int b) {
    count_click(s, x, y, b);
    finger_motion(s, x, y);
    finger_button(s, x, y, b, true);
    finger_button(s, x, y, b, false);
    finger_gone(s);
}
static void touch_scroll(Seat *s, float x, float y, float dx, float dy, bool stop) {
    touch_emit(s, (Event){.type = EV_SCROLL, .x = x, .y = y, .dx = dx, .dy = dy, .smooth = true, .stop = stop});
}
static void long_press(void *user) {
    Seat *s = user;
    s->press_timer = 0;
    if (!s->touched || s->touching != TOUCH_NEW) return;
    s->touching = TOUCH_HELD;
    finger_motion(s, s->fingers[0].x0, s->fingers[0].y0); // lights up what is held
}
static void two_fingers(const Seat *s, float *spread, float *cx, float *cy) {
    const Finger *a = &s->fingers[0], *b = &s->fingers[1];
    *spread = MAX(hypotf(a->x - b->x, a->y - b->y), 1);
    *cx = (a->x + b->x) / 2;
    *cy = (a->y + b->y) / 2;
}
// Ends what the fingers were doing. at: where a button that is held is let go. taken: nobody has lifted them, so nothing is carried out
static void touch_end(Seat *s, float x, float y, bool taken) {
    stop_press_timer(s);
    if (!s->touched) return;
    int was = s->touching;
    s->touching = TOUCH_DONE;
    if (taken && was != TOUCH_NEW && was != TOUCH_DONE) touch_emit(s, (Event){.type = EV_CANCEL, .x = s->fingers[0].x0, .y = s->fingers[0].y0});
    else if (was == TOUCH_SCROLL || was == TOUCH_PAN) touch_scroll(s, s->fingers[0].x0, s->fingers[0].y0, 0, 0, true);
    if (was == TOUCH_DRAG) finger_button(s, x, y, BTN_LEFT, false);
    if (was == TOUCH_DRAG || was == TOUCH_HELD) finger_gone(s);
}
static void finger_down(Seat *s, Window *w, i32 id, float x, float y) {
    s->down++;
    if (!s->touched && s->down == 1 && w) {
        s->touched = w;
        s->nfingers = 0;
        s->touching = TOUCH_NEW;
        stop_press_timer(s);
        s->press_timer = loop_timer(LONG_PRESS, long_press, s);
        touch_scroll(s, x, y, 0, 0, false); // stops what still glides
    } else if (s->touched && s->touching == TOUCH_DRAG) { // what one finger carries goes back, wherever the second one comes down
        touch_end(s, AWAY, AWAY, true);
        return;
    } else if (!s->touched || w != s->touched || s->nfingers != 1 || s->touching == TOUCH_HELD || s->touching == TOUCH_DONE) return;
    else {
        s->swiped = s->touching != TOUCH_NEW;
        touch_end(s, 0, 0, true);
        s->touching = TOUCH_TWO;
    }
    s->fingers[s->nfingers++] = (Finger){id, x, y, x, y};
    if (s->nfingers == 2) two_fingers(s, &s->spread, &s->cx, &s->cy);
}
static void one_moved(Seat *s, Finger *f, float x, float y) {
    if ((s->touching == TOUCH_NEW || s->touching == TOUCH_HELD) && hypotf(x - f->x0, y - f->y0) < SLOP) return;
    float dx = f->x - x, dy = f->y - y;
    f->x = x;
    f->y = y;
    if (s->touching == TOUCH_NEW) {
        stop_press_timer(s);
        s->touching = TOUCH_SCROLL;
    } else if (s->touching == TOUCH_HELD) {
        s->touching = TOUCH_DRAG;
        s->clicks = 1;
        finger_button(s, f->x0, f->y0, BTN_LEFT, true);
    }
    if (s->touching == TOUCH_SCROLL) touch_scroll(s, f->x0, f->y0, dx, dy, false);
    if (s->touching == TOUCH_DRAG) finger_motion(s, x, y);
}
static void two_moved(Seat *s) {
    float spread, cx, cy;
    two_fingers(s, &spread, &cx, &cy);
    if (s->touching == TOUCH_TWO) { // whichever shows first
        if (fabsf(spread - s->spread) > 2 * SLOP) s->touching = TOUCH_PINCH;
        else if (hypotf(cx - s->cx, cy - s->cy) > SLOP) s->touching = TOUCH_PAN;
        else return;
    }
    if (s->touching == TOUCH_PAN) {
        float dx = s->cx - cx, dy = s->cy - cy;
        s->cx = cx;
        s->cy = cy;
        touch_scroll(s, s->fingers[0].x0, s->fingers[0].y0, dx, dy, false);
    }
    // As Ctrl with the wheel: a step for every 8 %
    static const float STEP = 1.08f, STEP_DY = 35;
    while (s->touching == TOUCH_PINCH && (spread >= s->spread * STEP || spread * STEP <= s->spread)) {
        bool closer = spread > s->spread;
        s->spread = closer ? s->spread * STEP : s->spread / STEP;
        touch_emit(s, (Event){.type = EV_SCROLL, .x = cx, .y = cy, .dy = closer ? -STEP_DY : STEP_DY, .mods = MOD_CTRL});
    }
}
static void finger_up(Seat *s, i32 id) {
    s->down = MAX(s->down - 1, 0);
    if (s->touched) for (int i = 0; i < s->nfingers; i++) {
        const Finger f = s->fingers[i];
        if (f.id != id) continue;
        int was = s->touching;
        if (was == TOUCH_HELD) stop_press_timer(s), s->touching = TOUCH_DONE; // the tap below ends the hovering
        else touch_end(s, f.x, f.y, false);
        if (was == TOUCH_NEW) tap(s, f.x0, f.y0, BTN_LEFT);
        if (was == TOUCH_HELD) tap(s, f.x0, f.y0, BTN_RIGHT);
        if (was == TOUCH_TWO && !s->swiped) tap(s, s->fingers[0].x0, s->fingers[0].y0, BTN_RIGHT);
        break;
    }
    if (!s->down) s->touched = NULL;
}
static void on_touch(u32 id UNUSED, int op, Msg *m, void *user) {
    Seat *s = active = user;
    if (op == 0) { // down
        s->serial = s->press_serial = msg_u32(m);
        msg_u32(m);
        Window *w = window_of(msg_u32(m));
        i32 finger = msg_i32(m);
        float x = msg_fixed(m), y = msg_fixed(m);
        finger_down(s, w, finger, x, y);
    } else if (op == 1) { // up
        msg_u32(m);
        msg_u32(m);
        finger_up(s, msg_i32(m));
    } else if (op == 2) { // motion
        msg_u32(m);
        i32 finger = msg_i32(m);
        float x = msg_fixed(m), y = msg_fixed(m);
        for (int i = 0; s->touched && i < s->nfingers; i++) {
            if (s->fingers[i].id != finger) continue;
            if (s->nfingers == 1) one_moved(s, &s->fingers[0], x, y);
            else {
                s->fingers[i].x = x;
                s->fingers[i].y = y;
                two_moved(s);
            }
            break;
        }
    } else if (op == 4) { // cancel: the compositor made a gesture of it
        touch_end(s, AWAY, AWAY, true);
        s->touched = NULL;
        s->down = 0;
    }
}
// A move, a resize or a drag has begun: from here on the finger is the compositor's
static void finger_taken(void *user) {
    for (int i = 0; i < SEATS_MAX; i++) if (seats[i] && seats[i] == user) {
        touch_end(seats[i], AWAY, AWAY, false); // it was meant
        seats[i]->touched = NULL;
        seats[i]->down = 0; // we may never hear of its lifting
    }
}
void input_taken(void) { if (active && active->touched) loop_post(finger_taken, active); }

// ── Input method ────────────────────────────────────────────────
static void ti_drop(char *s) { // it may be of a password
    if (s) explicit_bzero(s, strlen(s));
    free(s);
}
static void ti_clear(Seat *s) {
    ti_drop(s->ti.preedit);
    ti_drop(s->ti.commit);
    memset(&s->ti, 0, sizeof s->ti);
}
static void text_state(Seat *s, const Window *w) {
    if (!s->text || !w || w != s->typing) return;
    if (!w->ti_enabled) {
        if (!s->ti_on) return;
        s->ti_on = false;
        wire_send(s->text, 2, "");
        wire_send(s->text, 7, "");
        return;
    }
    if (!s->ti_on) wire_send(s->text, 1, "");
    s->ti_on = true;
    wire_send(s->text, 3, "sii", w->ti_text ? w->ti_text : "", w->ti_cursor, w->ti_anchor);
    wire_send(s->text, 5, "uu", w->ti_secret ? 0xC0u : 0u, w->ti_secret ? 8u : 0u); // hidden, sensitive; a password
    Rect r = w->ti_caret;
    wire_send(s->text, 6, "iiii", (i32)CLAMP(r.x, -1e6f, 1e6f), (i32)CLAMP(r.y, -1e6f, 1e6f), (i32)CLAMP(r.w, 1, 1e6f), (i32)CLAMP(r.h, 1, 1e6f));
    wire_send(s->text, 7, "");
}
void input_text_state(Window *w) { for (int i = 0; i < SEATS_MAX; i++) if (seats[i]) text_state(seats[i], w); }
static void ti_leave(Seat *s) {
    Window *w = s->typing;
    s->typing = NULL;
    s->ti_on = false;
    ti_clear(s);
    if (w && s->composing) win_emit(w, &(Event){.type = EV_PREEDIT, .text = ""});
    s->composing = false;
}
static void ti_done(Seat *s) {
    Window *w = s->typing;
    typeof(s->ti) t = s->ti;
    memset(&s->ti, 0, sizeof s->ti);
    if (w && w->ti_enabled) {
        bool composing = t.preedit && *t.preedit;
        // The protocol's order: the old preedit goes, then deletion, then the text, then the new preedit
        if (s->composing && !composing) win_emit(w, &(Event){.type = EV_PREEDIT, .text = ""});
        s->composing = composing;
        if (t.before || t.after) win_emit(w, &(Event){.type = EV_DELETE_AROUND, .before = (int)MIN(t.before, 1u << 20), .after = (int)MIN(t.after, 1u << 20)});
        if (t.commit && *t.commit) win_emit(w, &(Event){.type = EV_TEXT, .text = t.commit});
        if (composing) win_emit(w, &(Event){.type = EV_PREEDIT, .text = t.preedit, .cursor = t.cursor});
    }
    ti_drop(t.preedit);
    ti_drop(t.commit);
}
static void on_text(u32 id UNUSED, int op, Msg *m, void *user) {
    Seat *s = user;
    switch (op) {
    case 0:
        if (s->typing) ti_leave(s);
        s->typing = window_of(msg_u32(m));
        s->ti_on = false;
        text_state(s, s->typing);
        break;
    case 1: ti_leave(s); break;
    case 2:
        ti_drop(s->ti.preedit);
        s->ti.preedit = xstrdup(msg_str(m));
        s->ti.cursor = msg_range(m, -1, (i32)strlen(s->ti.preedit)); // -1: hidden
        break;
    case 3:
        ti_drop(s->ti.commit);
        s->ti.commit = xstrdup(msg_str(m));
        break;
    case 4:
        s->ti.before = msg_u32(m);
        s->ti.after = msg_u32(m);
        break;
    case 5: ti_done(s); break;
    }
}

// ── The seat ────────────────────────────────────────────────────
static void lose_pointer(Seat *s) {
    pointer_left(s);
    wire_destroy(&s->shape, 0);
    wire_destroy(&s->pointer, s->version >= 3 ? 1 : -1);
}
static void lose_keyboard(Seat *s) {
    set_focus(s, NULL);
    wire_destroy(&s->keyboard, s->version >= 3 ? 0 : -1);
}
static void lose_touch(Seat *s) {
    touch_end(s, AWAY, AWAY, true);
    s->touched = NULL;
    s->down = 0;
    wire_destroy(&s->touch, s->version >= 3 ? 0 : -1);
}
static void no_events(u32 id UNUSED, int op UNUSED, Msg *m UNUSED, void *user UNUSED) {}
static void on_seat(u32 id, int op, Msg *m, void *user) {
    Seat *s = user;
    if (op != 0) return;
    u32 caps = msg_u32(m);
    if (caps & 1 && !s->pointer) {
        s->pointer = wire_new(on_pointer, s, -1);
        wire_send(id, 0, "n", s->pointer);
        if (wlg.cursor_shape.id) {
            s->shape = wire_new(no_events, NULL, -1);
            wire_send(wlg.cursor_shape.id, 1, "no", s->shape, s->pointer);
        }
    } else if (!(caps & 1) && s->pointer) lose_pointer(s);
    if (caps & 2 && !s->keyboard) {
        s->keyboard = wire_new(on_keyboard, s, 0);
        wire_send(id, 1, "n", s->keyboard);
    } else if (!(caps & 2) && s->keyboard) lose_keyboard(s);
    if (caps & 4 && !s->touch) {
        s->touch = wire_new(on_touch, s, -1);
        wire_send(id, 2, "n", s->touch);
    } else if (!(caps & 4) && s->touch) lose_touch(s);
}
static void bind_seat(Seat *s) {
    s->id = wire_new(on_seat, s, -1);
    wire_send(wlg.registry, 0, "usun", s->name, "wl_seat", s->version, s->id);
    if (wlg.text_input.id) {
        s->text = wire_new(on_text, s, -1);
        wire_send(wlg.text_input.id, 1, "no", s->text, s->id);
    }
    s->data = data_new(s->id);
    if (!active) active = s;
}
void input_seat_found(u32 name, u32 version, bool bind) {
    for (int i = 0; i < SEATS_MAX; i++) {
        if (seats[i]) continue;
        Seat *s = seats[i] = xcalloc(1, sizeof *s);
        s->name = name;
        s->version = MIN(version, 9);
        s->rate = 25;
        s->delay = 600;
        if (bind) bind_seat(s);
        return;
    }
}
void input_bind(void) { for (int i = 0; i < SEATS_MAX; i++) if (seats[i] && !seats[i]->id) bind_seat(seats[i]); }
static void seat_gone(int i) {
    Seat *s = seats[i];
    data_free(s->data);
    s->data = NULL;
    if (s->pointer) lose_pointer(s);
    if (s->keyboard) lose_keyboard(s);
    if (s->touch) lose_touch(s);
    ti_leave(s);
    wire_destroy(&s->text, 0);
    wire_destroy(&s->id, s->version >= 5 ? 3 : -1);
    keymap_free(s->map);
    seats[i] = NULL;
    if (active == s) active = NULL;
    for (int k = 0; k < SEATS_MAX && !active; k++) active = seats[k];
    free(s);
}
bool input_seat_gone(u32 name) {
    for (int i = 0; i < SEATS_MAX; i++) if (seats[i] && seats[i]->name == name) { seat_gone(i); return true; }
    return false;
}
void input_unbind(void) {
    for (int i = 0; i < SEATS_MAX; i++) if (seats[i]) seat_gone(i);
    compose_forget();
}
void input_window_closed(Window *w) {
    for (int i = 0; i < SEATS_MAX; i++) {
        Seat *s = seats[i];
        if (!s) continue;
        if (s->over == w) { s->over = NULL; s->held = 0; }
        if (s->focus == w) { s->focus = NULL; stop_repeat(s); }
        if (s->touched == w) { s->touched = NULL; stop_press_timer(s); }
        if (s->typing == w) { s->typing = NULL; s->ti_on = s->composing = false; ti_clear(s); }
        if (s->data) data_window_closed(s->data, w);
    }
}
