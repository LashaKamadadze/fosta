// The controls. Quiet by rule: surfaces instead of borders, neutral colours for
// everything that is merely on or chosen; yellow stays with the one action that
// matters. Heights are 28 (small) and 32, the corner radius is 6.
#include "ui/ui_impl.h"

#define RADIUS 6.f

const char *tr(const char *english); // the application's
const char *ui_tr(const char *s) { return tr(s); }

// ── Text ────────────────────────────────────────────────────────
void ui_text(UI *ui, Rect r, Type t, Color c, int align, const char *s) {
    if (s && *s && r.w > 0) dl_label(ui->d, ui_type(ui, t), r, align, c, s, -1);
}
void ui_textf(UI *ui, Rect r, Type t, Color c, int align, const char *fmt, ...) {
    char s[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s, sizeof s, fmt, ap);
    va_end(ap);
    ui_text(ui, r, t, c, align, s);
}
void ui_separator(UI *ui, Rect r) {
    bool down = r.h > r.w;
    dl_rect(ui->d, down ? rect(r.x + (r.w - 1) / 2, r.y, 1, r.h) : rect(r.x, r.y + (r.h - 1) / 2, r.w, 1), ui->t->line, 0);
}

// ── Keys as people read them ────────────────────────────────────
static const struct { const char *name, *show; } key_shows[] = {
    {"ctrl", "Ctrl"}, {"shift", "Shift"}, {"alt", "Alt"}, {"super", "Super"}, {"enter", "Enter"}, {"return", "Enter"}, {"esc", "Esc"}, {"escape", "Esc"},
    {"tab", "Tab"}, {"space", "Space"}, {"backspace", "Backspace"}, {"delete", "Del"}, {"del", "Del"}, {"insert", "Insert"}, {"up", "↑"}, {"down", "↓"},
    {"left", "←"}, {"right", "→"}, {"home", "Home"}, {"end", "End"}, {"pgup", "PgUp"}, {"pageup", "PgUp"}, {"pgdn", "PgDn"}, {"pagedown", "PgDn"}, {"plus", "+"},
};
// The next key of a combination; *gap when a new step of a sequence begins
static const char *next_cap(const char *p, char *out, size_t max, bool *gap) {
    *gap = *p == ' ';
    while (*p == ' ') p++;
    if (!*p) return NULL;
    size_t n = strcspn(p, "+ ");
    if (!n) n = 1; // the plus key itself
    snprintf(out, max, "%.*s", (int)MIN(n, max - 1), p);
    p += n;
    if (*p == '+' && p[1] && p[1] != ' ') p++;
    for (int i = 0; i < COUNT(key_shows); i++) if (str_ieq(out, key_shows[i].name)) { snprintf(out, max, "%s", key_shows[i].show); return p; }
    if (!out[1] && out[0] >= 'a' && out[0] <= 'z') out[0] = (char)(out[0] - 32);
    else if (out[0] == 'f' && out[1] >= '1' && out[1] <= '9') out[0] = 'F';
    return p;
}
const char *ui_key_text(UI *ui, const char *combo) {
    Buf b = {0};
    char cap[32];
    bool gap;
    for (const char *p = combo; (p = next_cap(p, cap, sizeof cap, &gap));) {
        if (b.n) buf_ch(&b, ' ');
        buf_str(&b, cap);
    }
    char *s = arena_strndup(&ui->frame, b.p ? b.p : "", b.n);
    buf_free(&b);
    return s;
}
float ui_keycaps(UI *ui, float x, float y, float h, int align, const char *combo) {
    TextStyle st = ui_type_w(ui, T_TINY, 500);
    char cap[32];
    bool gap, first = true;
    float w = 0;
    for (const char *p = combo; (p = next_cap(p, cap, sizeof cap, &gap)); first = false)
        w += (first ? 0 : gap ? 5 : 2) + MAX(h, ceilf(text_width_l(ui->d, st, cap, -1)) + 10);
    if (align == 1) x -= w;
    first = true;
    float at = x;
    for (const char *p = combo; (p = next_cap(p, cap, sizeof cap, &gap)); first = false) {
        float cw = MAX(h, ceilf(text_width_l(ui->d, st, cap, -1)) + 10);
        at += first ? 0 : gap ? 5 : 2;
        dl_rect(ui->d, rect(at, y, cw, h), with_alpha(ui->t->text, ui->t->dark ? .1f : .08f), 4);
        dl_label(ui->d, st, rect(at, y, cw, h), 0, ui->t->text2, cap, -1);
        at += cw;
    }
    return w;
}

// ── Buttons ─────────────────────────────────────────────────────
// What most controls have in common: click, focus, tab order, how far the
// pointer's presence and pressure have come (0..1)
typedef struct { Hit h; float over, down; bool ring; } Feel;
static Feel feel_ex(UI *ui, Id id, Rect r, bool tab) {
    Feel f = {.h = ui_hit_ex(ui, id, r, true)};
    if (tab) ui_focusable(ui, id, r);
    f.over = ui_anim(ui, ui_sub(id, 'o'), f.h.hover, f.h.hover ? .08f : .16f);
    f.down = ui_anim(ui, ui_sub(id, 'd'), f.h.held && f.h.hover, f.h.held ? .05f : .18f);
    f.ring = ui_ring(ui, id);
    return f;
}
static Feel feel(UI *ui, Id id, Rect r) { return feel_ex(ui, id, r, true); }
static float wash_over(float base, float over, float down, Feel f) { return base + (over - base) * f.over + (down - over) * f.down; }

static void button_metrics(int flags, float *pad, float *icon, float *gap) {
    bool small = flags & BTN_SMALL;
    *pad = small ? 10 : 14;
    *icon = 16;
    *gap = small ? 6 : 8;
}
static TextStyle button_type(UI *ui, int flags) { return ui_type_w(ui, flags & BTN_SMALL ? T_SMALL : T_BODY, 500); }
float ui_button_width(UI *ui, Icon icon, const char *label, int flags) {
    float pad, ic, gap;
    button_metrics(flags, &pad, &ic, &gap);
    if (!label || !*label) return flags & BTN_SMALL ? 28 : 32;
    return ceilf(text_width_l(ui->d, button_type(ui, flags), label, -1)) + 2 * pad + (icon ? ic + gap - 2 : 0);
}
static void button_ground(UI *ui, Rect r, int flags, Feel f) {
    const Theme *t = ui->t;
    if (flags & BTN_PRIMARY) {
        Color c = flags & BTN_DANGER ? 0xFFC8385A : t->accent, shade = flags & BTN_DANGER ? 0xFF7A1430 : mix(t->accent, 0xFF000000, .5f);
        bool white = !(flags & BTN_DANGER) && t->on_accent == 0xFFFFFFFF; // under white words it may not grow lighter
        c = mix(c, white ? 0xFF000000 : 0xFFFFFFFF, .14f * f.over * (1 - f.down));
        c = mix(c, shade, .16f * f.down);
        // Stands a hair above the ground, and gives way when pressed
        if (!(flags & BTN_DISABLED)) dl_shadow(ui->d, r, RADIUS, 3, 1, with_alpha(t->shadow, (t->dark ? .7f : .9f) * (1 - f.down)));
        dl_gradient(ui->d, r, mix(c, 0xFFFFFFFF, .1f * (1 - f.down)), c, RADIUS);
        return;
    }
    float a;
    if (flags & BTN_QUIET) a = wash_over(flags & BTN_ON ? .1f : 0, flags & BTN_ON ? .13f : .075f, .15f, f);
    else a = wash_over(flags & BTN_ON ? .16f : .08f, flags & BTN_ON ? .18f : .12f, .18f, f);
    if (!t->dark) a *= .85f;
    Color c = flags & BTN_DANGER ? with_alpha(t->danger, a * 1.4f) : with_alpha(t->text, a);
    if (a > .001f) dl_rect(ui->d, r, c, RADIUS);
}
static Color button_ink(UI *ui, int flags, Feel f, bool icon_only) {
    const Theme *t = ui->t;
    if (flags & BTN_PRIMARY) return flags & BTN_DANGER ? 0xFFFFFFFF : t->on_accent;
    if (flags & BTN_DANGER) return t->danger;
    if (icon_only && !(flags & BTN_ON)) return mix(with_alpha(t->text, .74f), t->text, MAX(f.over, f.down));
    return t->text;
}
bool ui_button(UI *ui, Id id, Rect r, Icon icon, const char *label, int flags) {
    bool off = flags & BTN_DISABLED, bare = !label || !*label;
    Feel f = {0};
    if (!off) f = feel(ui, id, r);
    else ui_hover_ex(ui, id, r, true, true); // a press here is not one on what lies beneath
    ui_node(ui, id, r, "button", label, off ? "disabled" : flags & BTN_ON ? "on" : "");
    if (off) { dl_push_alpha(ui->d, .42f); flags &= ~(BTN_PRIMARY | BTN_DANGER); } // no colour for what cannot be done
    button_ground(ui, r, flags, f);
    Color ink = button_ink(ui, flags, f, bare);
    float pad, ic, gap;
    button_metrics(flags, &pad, &ic, &gap);
    if (bare) dl_icon(ui->d, icon, r.x + (r.w - ic) / 2, r.y + (r.h - ic) / 2, ic, ink);
    else {
        TextStyle st = button_type(ui, flags);
        float tw = ceilf(text_width_l(ui->d, st, label, -1)), lead = icon ? ic + gap : 0, room = r.w - 2 * (flags & BTN_LEFT_ALIGN ? 8 : 6);
        float w = MIN(tw + lead, room), x = flags & BTN_LEFT_ALIGN ? r.x + (icon ? 8 : 10) : r.x + (r.w - w) / 2 - (icon ? 1 : 0);
        x = ui_snap(ui, x);
        if (icon) dl_icon(ui->d, icon, x, r.y + (r.h - ic) / 2, ic, flags & (BTN_PRIMARY | BTN_DANGER) ? ink : with_alpha(ink, .85f));
        dl_label(ui->d, st, rect(x + lead, r.y, w - lead + 1, r.h), -1, ink, label, -1);
    }
    if (off) dl_pop_alpha(ui->d);
    if (f.ring) ui_focus_ring(ui, r, RADIUS);
    return f.h.clicked;
}
bool ui_icon_button_ex(UI *ui, Id id, Rect r, Icon icon, const char *tooltip, int flags, bool tab) {
    bool off = flags & BTN_DISABLED;
    Feel f = {0};
    if (!off) f = feel_ex(ui, id, r, tab);
    else ui_hover_ex(ui, id, r, true, true);
    char name[128];
    snprintf(name, sizeof name, "%.*s", (int)strcspn(tooltip ? tooltip : "", "|\n"), tooltip ? tooltip : "");
    ui_node(ui, id, r, "button", name, off ? "disabled" : flags & BTN_ON ? "on" : "");
    AccessNode *node = flags & BTN_PASSING ? ui_node_last(ui, id) : NULL;
    if (node) node->passing = true;
    if (!(flags & (BTN_PRIMARY | BTN_DANGER))) flags |= BTN_QUIET; // a ground of its own only when it is the action
    if (off) { dl_push_alpha(ui->d, .42f); flags &= ~(BTN_PRIMARY | BTN_DANGER); }
    if (!off || (flags & BTN_PRIMARY)) button_ground(ui, r, flags & BTN_PRIMARY ? flags : flags | BTN_QUIET, f);
    float ic = flags & BTN_SMALL || MIN(r.w, r.h) < 28 ? 16 : 18;
    if (MIN(r.w, r.h) < 22) ic = 14;
    dl_icon(ui->d, icon, r.x + (r.w - ic) / 2, r.y + (r.h - ic) / 2, ic, button_ink(ui, flags, f, true));
    if (off) dl_pop_alpha(ui->d);
    if (f.ring) ui_focus_ring(ui, r, RADIUS);
    ui_tooltip(ui, id, r, tooltip);
    return f.h.clicked;
}
bool ui_icon_button(UI *ui, Id id, Rect r, Icon icon, const char *tooltip, int flags) { return ui_icon_button_ex(ui, id, r, icon, tooltip, flags, true); }
bool ui_link(UI *ui, Id id, float x, float baseline, Type t, const char *text) {
    TextStyle st = ui_type(ui, t);
    float w = text_width_l(ui->d, st, text, -1);
    Rect r = rect(x, baseline - roundf(st.size * 1.05f), w, roundf(st.size * 1.4f));
    Feel f = feel(ui, id, r);
    ui_node(ui, id, r, "link", text, "");
    if (f.h.hover || f.h.held) ui_cursor(ui, CUR_POINTER);
    Color c = mix(ui->t->link, ui->t->text, .35f * f.down);
    dl_text(ui->d, st, x, baseline, c, text, -1);
    if (f.over > 0) dl_rect(ui->d, rect(x, ui_snap(ui, baseline + MAX(2, st.size * .14f)), w, 1), with_alpha(c, f.over * .8f), 0);
    if (f.ring) ui_focus_ring(ui, inset(r, -3, 0), 3);
    return f.h.clicked;
}

// ── On and off ──────────────────────────────────────────────────
// What is on is drawn in the colour of the text, with the ground showing through
static Color on_color(UI *ui) { return ui->t->text; }
static Color on_ink(UI *ui) { return ui->t->dark ? ui->t->ink : 0xFFFFFFFF; }
static Color control_color(UI *ui, Feel f) { return with_alpha(ui->t->text, wash_over(.2f, .28f, .36f, f)); }

bool ui_toggle(UI *ui, Id id, Rect r, bool *on) {
    const float w = 36, h = 22;
    Rect c = rect(r.x, ui_snap(ui, r.y + (r.h - h) / 2), w, h);
    Feel f = feel(ui, id, rect(c.x - 4, c.y - 5, w + 8, h + 10));
    if (f.h.clicked) { *on = !*on; ui_moving(ui); }
    ui_node(ui, id, c, "switch", "", *on ? "on" : "off");
    float t = ui_anim(ui, ui_sub(id, 't'), *on, .16f), fat = 3 * f.down; // the knob leans into its way
    dl_rect(ui->d, c, mix(control_color(ui, f), on_color(ui), t), h / 2);
    float k = h - 6, x = c.x + 3 + (w - 6 - k - fat) * t;
    Rect knob = rect(x, c.y + 3, k + fat, k);
    dl_shadow(ui->d, knob, k / 2, 3, 1, with_alpha(0xFF000000, .22f * (1 - t)));
    dl_rect(ui->d, knob, mix(0xFFFFFFFF, on_ink(ui), t), k / 2);
    if (f.ring) ui_focus_ring(ui, c, h / 2);
    return f.h.clicked;
}
static void mark_label(UI *ui, Rect r, float x, const char *label) {
    if (label && *label) ui_text(ui, rect(x, r.y, r.x + r.w - x, r.h), T_BODY, ui->t->text, -1, label);
}
bool ui_checkbox(UI *ui, Id id, Rect r, int *state, const char *label) {
    Feel f = feel(ui, id, r);
    if (f.h.clicked) { *state = *state == 1 ? 0 : 1; ui_moving(ui); }
    ui_node(ui, id, r, "checkbox", label, *state == 1 ? "on" : *state == 2 ? "mixed" : "off");
    const float z = 16;
    Rect b = rect(label && *label ? r.x : r.x + ui_snap(ui, (r.w - z) / 2), ui_snap(ui, r.y + (r.h - z) / 2), z, z);
    float t = ui_anim(ui, ui_sub(id, 't'), *state != 0, .12f);
    dl_border(ui->d, b, with_alpha(ui->t->text, wash_over(.42f, .58f, .7f, f) * (1 - t)), 4, 1.5f);
    if (t > 0) {
        dl_push_alpha(ui->d, t);
        dl_rect(ui->d, b, with_alpha(on_color(ui), 1 - .12f * f.over), 4);
        if (*state == 2) dl_rect(ui->d, rect(b.x + 4, b.y + 7, 8, 2), on_ink(ui), 1);
        else {
            Color c = on_ink(ui);
            dl_line(ui->d, b.x + 4.2f, b.y + 8.4f, b.x + 6.9f, b.y + 11.1f, 1.8f, c);
            dl_line(ui->d, b.x + 6.9f, b.y + 11.1f, b.x + 11.9f, b.y + 5.2f, 1.8f, c);
        }
        dl_pop_alpha(ui->d);
    }
    mark_label(ui, r, b.x + z + 8, label);
    if (f.ring) ui_focus_ring(ui, b, 4);
    return f.h.clicked;
}
bool ui_radio(UI *ui, Id id, Rect r, bool on, const char *label) {
    Feel f = feel(ui, id, r);
    ui_node(ui, id, r, "radio", label, on ? "on" : "off");
    const float z = 16;
    Rect b = rect(r.x, ui_snap(ui, r.y + (r.h - z) / 2), z, z);
    float t = ui_anim(ui, ui_sub(id, 't'), on, .14f);
    dl_border(ui->d, b, with_alpha(ui->t->text, wash_over(.42f, .58f, .7f, f) * (1 - t)), z / 2, 1.5f);
    if (t > 0) {
        dl_rect(ui->d, b, with_alpha(on_color(ui), t), z / 2);
        dl_circle(ui->d, b.x + z / 2, b.y + z / 2, 3 * t, on_ink(ui));
    }
    mark_label(ui, r, b.x + z + 8, label);
    if (f.ring) ui_focus_ring(ui, b, z / 2);
    return f.h.clicked && !on;
}

// ── Choosing one of several ─────────────────────────────────────
// Arrow keys on a focused control: -1, 0, 1; both axes
static int arrow_step(UI *ui, Id id) {
    if (!ui_has_focus(ui, id)) return 0;
    if (ui->s->focus_vis) ui_claim(ui, id, 2);
    int d = 0;
    if (ui_key_raw(ui, KEY_LEFT, 0) || ui_key_raw(ui, KEY_UP, 0)) d--;
    if (ui_key_raw(ui, KEY_RIGHT, 0) || ui_key_raw(ui, KEY_DOWN, 0)) d++;
    return d;
}
bool ui_segmented(UI *ui, Id id, Rect r, const char *const *items, int n, int *sel) {
    const Theme *t = ui->t;
    if (n <= 0) return false;
    int before = *sel;
    ui_focusable(ui, id, r);
    ui_node(ui, id, r, "tablist", "", *sel >= 0 && *sel < n ? items[*sel] : "");
    int d = arrow_step(ui, id);
    if (d) *sel = CLAMP(*sel + d, 0, n - 1);
    dl_rect(ui->d, r, with_alpha(t->text, t->dark ? .07f : .075f), RADIUS + 1);
    float w = (r.w - 4) / (float)n;
    for (int i = 0; i < n; i++) {
        Rect c = rect(r.x + 2 + w * (float)i, r.y, w, r.h);
        Hit h = ui_hit_ex(ui, ui_sub(id, (u32)i + 1000), c, true);
        if (h.pressed || h.clicked) { *sel = i; ui->s->tab_from = id; } // answers at once, like a key on an instrument
        ui_node(ui, ui_sub(id, (u32)i + 1000), c, "tab", items[i], *sel == i ? "on" : "");
        float over = ui_anim(ui, ui_sub(id, (u32)i + 2000), h.hover && *sel != i, .1f);
        if (over > 0) dl_rect(ui->d, inset(c, 1, 3), with_alpha(t->text, .05f * over), RADIUS - 1);
    }
    if (*sel >= 0 && *sel < n) {
        // Its place among the segments moves, not a place in the window, which may move for other reasons
        float at = ui_anim(ui, ui_sub(id, 'k'), (float)*sel, .18f);
        Rect k = rect(r.x + 2 + w * at, r.y + 2, w, r.h - 4);
        if (!t->dark) dl_shadow(ui->d, k, RADIUS - 1, 4, 1, 0x2417202C);
        dl_rect(ui->d, k, t->dark ? 0x29EDF1F5 : 0xFFFFFFFF, RADIUS - 1);
    }
    TextStyle st = button_type(ui, r.h < 30 ? BTN_SMALL : 0);
    for (int i = 0; i < n; i++) {
        float a = ui_anim(ui, ui_sub(id, (u32)i + 3000), *sel == i, .14f);
        dl_label(ui->d, st, rect(r.x + 2 + w * (float)i + 6, r.y, w - 12, r.h), 0, mix(t->text2, t->text, a), items[i], -1);
    }
    if (ui_ring(ui, id)) ui_focus_ring(ui, r, RADIUS + 1);
    if (*sel != before) ui_moving(ui);
    return *sel != before;
}
bool ui_select(UI *ui, Id id, Rect r, const char *const *items, int n, int *sel) {
    const Theme *t = ui->t;
    Id menu = ui_sub(id, 'm');
    bool open = ui_menu_is_open(ui, menu);
    Feel f = feel(ui, id, r);
    const char *now = *sel >= 0 && *sel < n ? items[*sel] : "";
    ui_node(ui, id, r, "combobox", now, now);
    bool want = f.h.clicked;
    if (f.ring) {
        ui_claim(ui, id, 2);
        if (!open && (ui_key_raw(ui, KEY_DOWN, 0) || ui_key_raw(ui, KEY_UP, 0))) want = true;
    }
    if (want && n > 0) { ui_menu_open_rect(ui, menu, r); ui->s->menu.one_of = true; }
    if (open) f.over = 1;
    button_ground(ui, r, 0, f);
    float ic = 14;
    ui_text(ui, rect(r.x + 10, r.y, r.w - 10 - ic - 14, r.h), r.h < 30 ? T_SMALL : T_BODY, t->text, -1, now);
    dl_icon(ui->d, IC_CHEVRON_DOWN, r.x + r.w - ic - 8, r.y + (r.h - ic) / 2, ic, t->text2);
    if (f.ring) ui_focus_ring(ui, r, RADIUS);
    if (!want && !open) return false;
    MenuItem *m = arena_alloc(&ui->frame, (size_t)MAX(n, 1) * sizeof *m);
    for (int i = 0; i < n; i++) m[i] = (MenuItem){.label = items[i], .id = i + 1, .checked = i == *sel};
    int got = ui_menu(ui, menu, m, n, n > 12);
    if (!got || got - 1 == *sel) return false;
    *sel = got - 1;
    ui_moving(ui);
    return true;
}
bool ui_slider(UI *ui, Id id, Rect r, float *v, float lo, float hi) {
    const Theme *t = ui->t;
    const float k = 16;
    if (hi <= lo) return false;
    float before = *v;
    Feel f = feel(ui, id, r);
    vec_push(&ui->s->grabs_new, ((Grab){ui->s->layer, r, true, ui->s->covers_new.n}));
    int d = arrow_step(ui, id);
    if (d) *v += (hi - lo) / 20 * (float)d;
    if (ui_asked(ui, id, ASK_VALUE)) *v = (float)ui->s->ask.number;
    float x0 = r.x + k / 2, w = r.w - k;
    float *from = ui_state_ex(ui, ui_sub(id, 'x'), sizeof *from, 60, NULL);
    if (f.h.pressed) *from = before;
    if (f.h.held && w > 0) *v = lo + (hi - lo) * CLAMP((ui->mx - x0) / w, 0, 1);
    if (ui->s->cancelled == id) *v = *from;
    *v = CLAMP(*v, lo, hi);
    char val[32];
    snprintf(val, sizeof val, "%g", (double)*v);
    ui_node(ui, id, r, "slider", "", val);
    AccessNode *a = ui_node_last(ui, id);
    if (a) { a->number = *v; a->lo = lo; a->hi = hi; }
    float at = x0 + w * (*v - lo) / (hi - lo), cy = r.y + r.h / 2;
    dl_rect(ui->d, rect(r.x, cy - 2, r.w, 4), control_color(ui, (Feel){0}), 2);
    dl_rect(ui->d, rect(r.x, cy - 2, at - r.x, 4), t->text, 2);
    float z = k + 2 * f.down;
    Rect knob = rect(at - z / 2, cy - z / 2, z, z);
    dl_shadow(ui->d, knob, z / 2, 5, 1, with_alpha(0xFF000000, .3f));
    dl_rect(ui->d, knob, 0xFFFFFFFF, z / 2);
    if (!t->dark) dl_border(ui->d, knob, 0x2417202C, z / 2, 1);
    if (f.ring) ui_focus_ring(ui, inset(knob, 1, 1), z / 2);
    if (*v != before) ui_moving(ui);
    return *v != before;
}

// ── Showing ─────────────────────────────────────────────────────
void ui_progress(UI *ui, Rect r, float v) {
    float h = MIN(r.h, 4), y = r.y + (r.h - h) / 2;
    Rect b = rect(r.x, y, r.w, h);
    dl_rect(ui->d, b, with_alpha(ui->t->text, .14f), h / 2);
    if (v >= 0) {
        float w = r.w * MIN(v, 1);
        if (w > 0) dl_rect(ui->d, rect(b.x, b.y, MAX(w, h), h), ui->t->text, h / 2);
        return;
    }
    float t = ui->reduce_motion ? .5f : (float)fmod(ui->now, 1.5) / 1.5f, w = r.w * .32f;
    t = t < .5f ? 4 * t * t * t : 1 - powf(2 - 2 * t, 3) / 2;
    if (!ui->reduce_motion) ui_moving(ui);
    dl_push_clip(ui->d, b, h / 2);
    dl_rect(ui->d, rect(b.x - w + (r.w + w) * t, b.y, w, h), ui->t->text, h / 2);
    dl_pop_clip(ui->d);
}
void ui_spinner(UI *ui, float cx, float cy, float radius, Color c) {
    float w = MAX(1.5f, radius * .22f), at = 0;
    if (!ui->reduce_motion) {
        at = (float)fmod(ui->now, .9) / .9f;
        ui_moving(ui);
    }
    dl_arc(ui->d, cx, cy, radius, w, 0, 1, with_alpha(c, .18f));
    dl_arc(ui->d, cx, cy, radius, w, at, at + .28f, c);
}
void ui_star(UI *ui, float x, float y, float size) {
    dl_icon(ui->d, IC_STAR_FILL, x, y, size, ui->t->star);
    if (ui->t->star_line != ui->t->star) dl_icon(ui->d, IC_STAR, x, y, size, ui->t->star_line);
}
void ui_dot(UI *ui, float cx, float cy, float radius) {
    dl_circle(ui->d, cx, cy, radius, ui->t->accent_line);
    if (ui->t->accent_line != ui->t->accent) dl_circle(ui->d, cx, cy, radius - 1, ui->t->accent);
}
void ui_badge(UI *ui, Rect r, const char *s, bool strong) {
    if (!s || !*s) return;
    TextStyle st = ui_type_w(ui, T_TINY, 600);
    float h = MIN(r.h, 18), w = MIN(r.w, MAX(h, ceilf(text_width_l(ui->d, st, s, -1)) + 11));
    Rect b = rect(r.x + (r.w - w) / 2, ui_snap(ui, r.y + (r.h - h) / 2), w, h);
    dl_rect(ui->d, b, strong ? ui->t->accent : with_alpha(ui->t->text, .1f), h / 2);
    dl_label(ui->d, st, b, 0, strong ? ui->t->on_accent : ui->t->text2, s, -1);
}
float ui_chip(UI *ui, Id id, float x, float y, Icon icon, const char *s, Color c, bool closable, Hit *hit, bool *close) {
    const Theme *t = ui->t;
    const float h = 24;
    TextStyle st = ui_type_w(ui, T_SMALL, 500);
    float tw = ceilf(text_width_l(ui->d, st, s, -1)), lead = icon ? 24 : 9, w = MIN(lead + tw + (closable ? 24 : 9), 280);
    Rect r = rect(x, y, w, h);
    Hit hh = {0};
    float over = 0;
    if (hit) {
        hh = ui_hit_ex(ui, id, r, false);
        ui_focusable(ui, id, r);
        over = ui_anim(ui, ui_sub(id, 'o'), hh.hover || hh.held, .12f);
        *hit = hh;
    }
    ui_node(ui, id, r, "chip", s, "");
    dl_rect(ui->d, r, c ? with_alpha(c | 0xFF000000, (t->dark ? .3f : .16f) + .08f * over) : with_alpha(t->text, .08f + .05f * over), RADIUS);
    if (icon) dl_icon(ui->d, icon, x + 6, y + 5, 14, c ? mix(c | 0xFF000000, t->text, t->dark ? .55f : .35f) : t->text2);
    dl_label(ui->d, st, rect(x + lead, y, w - lead - (closable ? 22 : 7), h), -1, t->text, s, -1);
    if (closable) {
        Rect b = rect(x + w - 21, y + 3, 18, 18);
        Id cid = ui_sub(id, 'x');
        Hit ch = ui_hit_ex(ui, cid, b, true);
        float o = ui_anim(ui, cid, ch.hover, .1f);
        if (o > 0) dl_rect(ui->d, b, with_alpha(t->text, .12f * o), 4);
        dl_icon(ui->d, IC_CLOSE, b.x + 3, b.y + 3, 12, mix(t->text2, t->text, o));
        ui_node(ui, cid, b, "button", ui_tr("Remove"), s);
        bool gone = ch.clicked;
        if (hit && ui_has_focus(ui, id) && (ui_key(ui, KEY_DELETE, 0) || ui_key(ui, KEY_BACKSPACE, 0))) gone = true;
        if (close) *close = gone;
    } else if (close) *close = false;
    if (hit && ui_ring(ui, id)) ui_focus_ring(ui, r, RADIUS);
    return w;
}
void ui_empty(UI *ui, Rect r, Icon icon, const char *title, const char *hint) {
    // One block, left aligned in itself, resting a little above the middle
    float lh = roundf(19 * ui->text_scale), most = MIN(280, r.w - 32);
    float tw = MIN(most, ceilf(text_width_l(ui->d, ui_type(ui, T_HEAD), title, -1)) + 1);
    float hw = hint ? MIN(most, ceilf(text_width_l(ui->d, ui_type(ui, T_BODY), hint, -1)) + 1) : 0, w = MAX(tw, hw);
    float hh = hint ? dl_paragraph(NULL, ui_type(ui, T_BODY), rect(0, 0, w, 0), lh, 0, 0, hint, -1) : 0;
    float h = 32 + 14 + 22 + (hh > 0 ? 6 + hh : 0), x = ui_snap(ui, r.x + (r.w - w) / 2), y = ui_snap(ui, r.y + (r.h - h) * .44f);
    if (w <= 0) return;
    if (icon) dl_icon(ui->d, icon, x - 3, y, 32, with_alpha(ui->t->text, .38f));
    ui_text(ui, rect(x, y + 46, w, 22), T_HEAD, ui->t->text, -1, title);
    if (hh > 0) dl_paragraph(ui->d, ui_type(ui, T_BODY), rect(x, y + 74, w, hh), lh, 0, ui->t->text2, hint, -1);
    ui_node(ui, ui_sub(hash_str(title), 'e'), rect(x, y, w, h), "label", title, hint);
}
