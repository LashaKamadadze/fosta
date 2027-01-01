// The core of the toolkit: frames, input, hit testing, focus, shortcuts, state
// and motion. A frame sees one step of input at a time (a press, a release or a
// key ends the step), so a view never misses what happened in between.
#include "base/loop.h"
#include "ui/edit.h"
#include "ui/ui_impl.h"

double (*ui_clock)(void) = now_s;

// ── Themes ──────────────────────────────────────────────────────
// Grounds and text are those of the design; the lower text levels are as faint
// as 4.5 to 1 allows (tests/test_ui.c computes it). Whatever is yellow follows
// from one colour, see ui_theme_with.
static const Theme dark_plain = {
    .dark = true,
    .ink = 0xFF17202C, .desk = 0xFF1D2836, .sheet = 0xFF263445, .raised = 0xFF263445,
    .text = 0xFFEDF1F5, .text2 = 0x9EEDF1F5, .text3 = 0x92EDF1F5,
    .line = 0x14FFFFFF,
    .hover = 0x0DFFFFFF, .press = 0x1AFFFFFF, .select = 0x12FFFFFF,
    .link = 0xFF7FB2EE, .danger = 0xFFFF8FA3, .ok = 0xFF6FCDB3, .warn = 0xFFF0B45A,
    .shadow = 0x73000000,
};
static const Theme light_plain = {
    .ink = 0xFFE9EDF1, .desk = 0xFFF5F7F9, .sheet = 0xFFFFFFFF, .raised = 0xFFFFFFFF,
    .text = 0xFF17202C, .text2 = 0xAD17202C, .text3 = 0xA417202C,
    .line = 0x1A17202C,
    .hover = 0x0D17202C, .press = 0x1A17202C, .select = 0x1217202C,
    .link = 0xFF1C5C9E, .danger = 0xFFB82C4C, .ok = 0xFF1B6B59, .warn = 0xFF8A5A12,
    .shadow = 0x2E17202C,
};
#define INK 0xFF17202C
#define WHITE 0xFFFFFFFF

static float luminance(Color c) { // as WCAG has it
    float v[3];
    for (int i = 0; i < 3; i++) {
        float x = (float)(c >> (16 - 8 * i) & 255) / 255;
        v[i] = x <= .04045f ? x / 12.92f : powf((x + .055f) / 1.055f, 2.4f);
    }
    return .2126f * v[0] + .7152f * v[1] + .0722f * v[2];
}
static float contrast(Color a, Color b) {
    float x = luminance(a), y = luminance(b);
    return (MAX(x, y) + .05f) / (MIN(x, y) + .05f);
}
static Color laid(Color ground, Color c) { return mix(ground, c | 0xFF000000, (float)(c >> 24) / 255); }
// The least contrast that c has against the grounds of a theme, plain and under each of its washes
static float worst(const Theme *t, Color c) {
    const Color grounds[] = {t->ink, t->desk, t->sheet}, washes[] = {0, t->hover, t->select, t->press};
    float least = 99;
    for (int g = 0; g < COUNT(grounds); g++)
        for (int w = 0; w < COUNT(washes); w++) least = MIN(least, contrast(c, laid(grounds[g], washes[w])));
    return least;
}
// The wash of a colour that lets text stay readable on it, as strong as `most` at the best
static Color wash_of(const Theme *t, Color c, float most) {
    const Color grounds[] = {t->ink, t->desk, t->sheet};
    for (float a = most;; a -= .01f) {
        float least = 99;
        for (int g = 0; g < COUNT(grounds); g++) least = MIN(least, contrast(t->text, laid(grounds[g], with_alpha(c, a))));
        if (least >= 4.5f || a < .05f) return with_alpha(c, a);
    }
}
#define EDGE 3.05f  // a little more than is asked for: colours are rounded
#define WORDS 4.55f
#define YELLOW_EDGE 0xFF8A5A12 // the pigment of the shadows on a yellow stamp
static bool colourful(Color c) {
    int r = (int)(c >> 16 & 255), g = (int)(c >> 8 & 255), b = (int)(c & 255);
    return MAX(r, MAX(g, b)) - MIN(r, MIN(g, b)) >= 64;
}
Theme ui_theme_with(bool dark, Color accent) {
    Theme t = dark ? dark_plain : light_plain;
    Color c = accent ? accent | 0xFF000000 : POST_YELLOW;
    // Dark: lighter until its line is seen and ink can be read on it. Light: only where neither ink nor white could be read, to
    // the nearer side; what is too bright for a line there gets a darker one beside it. A button grows lighter and darker
    // under the hand, its words stay readable all the while
    for (int i = 0; i <= 80; i++) {
        t.accent = mix(c, dark || i & 1 ? WHITE : INK, (float)(dark ? i : (i + 1) / 2) / (dark ? 80 : 40));
        bool ink = contrast(INK, mix(t.accent, 0xFF000000, .08f)) >= WORDS, white = contrast(WHITE, mix(t.accent, WHITE, .1f)) >= WORDS;
        t.on_accent = ink ? INK : WHITE;
        // A grey one has to be so bright in the dark that a button does not look switched off
        bool lively = !dark || colourful(c) || contrast(t.accent, t.sheet) >= 7;
        if (dark ? ink && lively && worst(&t, t.accent) >= EDGE : ink || white) break;
    }
    t.star = POST_YELLOW, t.star_line = dark ? POST_YELLOW : YELLOW_EDGE;
    t.accent_line = t.accent;
    if (worst(&t, t.accent) < EDGE) {
        // Others go towards ink
        for (int i = 0; i <= 40; i++) {
            t.accent_line = c == POST_YELLOW ? YELLOW_EDGE : mix(t.accent, INK, (float)i / 40);
            if (worst(&t, t.accent_line) >= EDGE && contrast(t.accent_line, t.accent) >= EDGE) break;
        }
    }
    t.accent_soft = wash_of(&t, t.accent, dark ? .16f : .34f);
    t.find = wash_of(&t, t.accent, .45f);
    return t;
}
static Theme themes[2]; // light, dark
static bool dark_now = true;
static void themes_make(Color accent) { for (int i = 0; i < 2; i++) themes[i] = ui_theme_with(i, accent); }
const Theme *ui_theme(bool dark) {
    if (!themes[0].accent) themes_make(0);
    return &themes[dark];
}
void ui_set_theme(bool dark) { dark_now = dark; }
void ui_set_accent(Color c) { themes_make(c); }

// ── Type ────────────────────────────────────────────────────────
static const struct { float size, track; u16 weight; u8 family; } types[T_COUNT] = {
    [T_TINY] = {11, .06f, 400, FAM_UI},        [T_SMALL] = {12, .02f, 400, FAM_UI},
    [T_BODY] = {13, -.01f, 400, FAM_UI},       [T_BODY_MED] = {13, -.01f, 500, FAM_UI},
    [T_BODY_BOLD] = {13, -.01f, 600, FAM_UI},  [T_READ] = {15, -.06f, 400, FAM_UI},
    [T_READ_BOLD] = {15, -.06f, 600, FAM_UI},  [T_HEAD] = {16, -.14f, 600, FAM_UI},
    [T_TITLE] = {20, -.1f, 600, FAM_DISPLAY},  [T_HERO] = {28, -.28f, 600, FAM_DISPLAY},
    [T_MONO] = {12, 0, 400, FAM_MONO},
};
TextStyle ui_type(UI *ui, Type t) {
    if (t < 0 || t >= T_COUNT) t = T_BODY;
    float k = ui->text_scale > 0 ? ui->text_scale : 1;
    return (TextStyle){.size = types[t].size * k, .track = types[t].track * k, .weight = types[t].weight, .family = types[t].family, .grown = k};
}
TextStyle ui_type_w(UI *ui, Type t, int weight) {
    TextStyle st = ui_type(ui, t);
    st.weight = (u16)weight;
    return st;
}
float ui_line(UI *ui, float px) { return roundf(px * MAX(1, ui->text_scale)); }
float ui_snap(UI *ui, float v) {
    float s = dl_scale(ui->d);
    return s > 0 ? roundf(v * s) / s : roundf(v);
}
bool ui_near(float a, float b) { return fabsf(a - b) < .01f; }

// ── State by id ─────────────────────────────────────────────────
struct Kept {
    Id key;
    size_t size;
    double ttl, last;
    void (*drop)(void *);
    _Alignas(16) char data[];
};
static Kept **slot_of(UIState *s, Id key) {
    u64 i = key * 0x9E3779B97F4A7C15u >> 20;
    for (;; i++) {
        Kept **e = &s->tab[i & (u64)(s->tab_cap - 1)];
        if (!*e || (*e)->key == key) return e;
    }
}
static void entry_free(Kept *e) {
    if (e->drop) e->drop(e->data);
    free(e);
}
static void table_resize(UIState *s, int cap, double now) { // now 0: keeps everything
    Kept **old = s->tab;
    int n = s->tab_cap;
    s->tab = xcalloc((size_t)cap, sizeof *s->tab);
    s->tab_cap = cap;
    s->ntab = 0;
    for (int i = 0; i < n; i++) {
        if (!old[i]) continue;
        if (now > 0 && now - old[i]->last > old[i]->ttl) { entry_free(old[i]); continue; }
        *slot_of(s, old[i]->key) = old[i];
        s->ntab++;
    }
    free(old);
}
void *ui_state_find(UI *ui, Id key) {
    Kept *e = *slot_of(ui->s, key);
    return e ? e->data : NULL;
}
void *ui_state_ex(UI *ui, Id key, size_t size, double ttl, void (*drop)(void *)) {
    UIState *s = ui->s;
    if ((s->ntab + 1) * 2 > s->tab_cap) table_resize(s, s->tab_cap * 2, 0);
    Kept **e = slot_of(s, key);
    if (*e && (*e)->size < size) { // the same id for something else
        Kept *bad = *e;
        *e = xcalloc(1, sizeof **e + size);
        entry_free(bad);
        s->ntab--;
    } else if (!*e) *e = xcalloc(1, sizeof **e + size);
    if (!(*e)->size) {
        s->ntab++;
        (*e)->key = key;
        (*e)->size = size ? size : 1;
        (*e)->drop = drop;
    }
    (*e)->ttl = ttl;
    (*e)->last = ui->now;
    return (*e)->data;
}
void *ui_state(UI *ui, Id id, size_t size) { return ui_state_ex(ui, ui_sub(id, 'u'), size, 600, NULL); }

// ── Motion ──────────────────────────────────────────────────────
void ui_moving(UI *ui) { ui->s->moving = true; }
float ui_ease(float t) {
    t = 1 - CLAMP(t, 0.f, 1.f);
    return 1 - t * t * t;
}
float ui_anim(UI *ui, Id id, float target, float seconds) {
    struct { float from, to, now; double start; u64 frame; } *a = ui_state_ex(ui, ui_sub(id, 'a'), sizeof *a, 5, NULL);
    // What was away for a frame starts afresh instead of finishing an old movement
    bool fresh = !a->frame || a->frame + 1 < ui->s->frame;
    a->frame = ui->s->frame;
    if (fresh || ui->reduce_motion || seconds <= 0) {
        a->from = a->to = a->now = target;
        return target;
    }
    if (a->to != target) {
        a->from = a->now;
        a->to = target;
        a->start = ui->now;
    }
    if (a->now != a->to) {
        float t = (float)((ui->now - a->start) / seconds);
        a->now = t >= 1 ? a->to : a->from + (a->to - a->from) * ui_ease(t);
        if (a->now != a->to) ui_moving(ui);
    }
    return a->now;
}
// One step of a critically damped spring, exact for any dt
float ui_dt_spring(double *x, double *v, double target, double w, double dt) {
    double d = *x - target, c = *v + w * d, k = exp(-w * dt);
    *x = target + (d + c * dt) * k;
    *v = (*v - w * c * dt) * k;
    return (float)*x;
}
float ui_spring(UI *ui, Id id, float target) {
    struct { double x, v; u64 frame; } *a = ui_state_ex(ui, ui_sub(id, 's'), sizeof *a, 5, NULL);
    bool fresh = !a->frame || a->frame + 1 < ui->s->frame;
    a->frame = ui->s->frame;
    if (fresh || ui->reduce_motion) { a->x = target; a->v = 0; }
    else if (a->x != target || a->v != 0) {
        ui_dt_spring(&a->x, &a->v, target, 24, ui->dt);
        double unit = MAX(fabs(target), 1) * .002;
        if (fabs(a->x - target) < unit && fabs(a->v) < unit * 20) { a->x = target; a->v = 0; }
        else ui_moving(ui);
    }
    return (float)a->x;
}

// ── Asking for frames ───────────────────────────────────────────
void ui_repaint(UI *ui) {
    if (!ui) return;
    if (ui->s->in_frame) ui->s->moving = true; // asked for at the end of the frame
    else win_redraw(ui->win);
}
static void on_timer(void *user) {
    UI *ui = user;
    ui->s->timer = 0;
    win_redraw(ui->win);
}
void ui_repaint_in(UI *ui, double seconds) {
    UIState *s = ui->s;
    if (seconds <= 0) { ui_repaint(ui); return; }
    double due = ui_clock() + seconds;
    if (s->timer && s->timer_due <= due + .001 && s->timer_due > ui_clock()) return;
    if (s->timer) loop_cancel(s->timer);
    s->timer_due = due;
    s->timer = loop_timer(seconds, on_timer, ui);
}
void ui_track(UI *ui) { ui->s->track = true; }

UI *ui_new(Window *w) {
    UI *ui = xcalloc(1, sizeof *ui);
    UIState *s = ui->s = xcalloc(1, sizeof *s);
    ui->win = w;
    ui->d = s->base = dl_new();
    ui->t = ui_theme(dark_now);
    ui->text_scale = 1;
    ui->mx = ui->my = -1e4f;
    ui->now = s->last_time = ui_clock();
    table_resize(s, 256, 0);
    win_size(w, &ui->w, &ui->h, &(float){0});
    s->win_active = true;
    static u64 serials;
    s->serial = ++serials;
    ui_a11y_open(ui);
    return ui;
}
static void queued_free(Queued *q) {
    if (q->e.text) explicit_bzero((char *)q->e.text, strlen(q->e.text)); // typed or put together by an input method, and perhaps into a password
    free((char *)q->e.text);
    free((char *)q->e.mime);
    free((void *)q->e.data);
    if (q->e.mimes) {
        for (int i = 0; q->e.mimes[i]; i++) free((char *)q->e.mimes[i]);
        free((void *)q->e.mimes);
    }
}
static void drag_clear(UIState *s) {
    for (int i = 0; i < s->drag.offers.n; i++) { free(s->drag.offers.v[i].mime); buf_free(&s->drag.offers.v[i].data); }
    s->drag.offers.n = 0;
    s->drag.fn = NULL;
    s->drag.user = NULL;
    for (int i = 0; i < s->drag.mimes.n; i++) free(s->drag.mimes.v[i]);
    s->drag.mimes.n = 0;
    s->drag.data.n = 0;
    s->drag.active = s->drag.drop = s->drag.outside = s->drag.own = s->drag.waits = false;
    s->drag.meant = 0, s->drag.landing = 0;
    s->drag.accept = NULL;
}
static void all_look(void);
static void drag_forget(UIState *s);
static bool landing_take(UIState *s, int no, u64 *what);
void ui_free(UI *ui) {
    if (!ui) return;
    UIState *s = ui->s;
    editors_leave(ui);
    s->rush = false;
    vec_free(&s->then);
    ui_a11y_close(ui);
    all_look();
    if (s->timer) loop_cancel(s->timer);
    ui_overlay_free(ui);
    for (int i = 0; i < s->tab_cap; i++) if (s->tab[i]) entry_free(s->tab[i]);
    free(s->tab);
    for (int i = 0; i < s->q.n; i++) queued_free(&s->q.v[i]);
    drag_clear(s);
    vec_free(&s->drag.mimes);
    vec_free(&s->drag.offers);
    buf_free(&s->drag.data);
    buf_free(&s->drag_back.data);
    vec_free(&s->landings);
    vec_free(&s->q); vec_free(&s->ev); vec_free(&s->ids); vec_free(&s->clips); vec_free(&s->ctx); vec_free(&s->scrolls);
    vec_free(&s->zones); vec_free(&s->zones_new); vec_free(&s->stops); vec_free(&s->stops_new);
    vec_free(&s->grabs); vec_free(&s->grabs_new); vec_free(&s->covers); vec_free(&s->covers_new); vec_free(&s->texts);
    vec_free(&s->wheels); vec_free(&s->wheels_new); vec_free(&s->nodes);
    dl_free(s->base);
    arena_free(&ui->frame);
    free(s);
    free(ui);
}

// ── What is under the pointer ───────────────────────────────────
static Id layer_at(UI *ui, float x, float y) {
    UIState *s = ui->s;
    const Overlay *menu = ui_ov_top(ui) && ui_ov_top(ui)->kind == OV_MENU && ui_ov_contains(ui_ov_top(ui), x, y) ? ui_ov_top(ui) : NULL; // it lies over the messages
    for (int i = 0; !menu && i < s->toast_zones.n; i++) if (inside(s->toast_zones.v[i].r, x, y)) return LAYER_TOAST;
    for (int i = s->ov.n - 1; i >= 0; i--) {
        Overlay *o = s->ov.v[i];
        if (o->dead) continue;
        if (ui_ov_contains(o, x, y)) return o->id;
        if (o->kind != OV_POPUP) return LAYER_NONE;
        // A list of completions leaves the window usable; other popups shut it off, their own button excepted
        if (!o->over_field && !inside(o->anchor, x, y)) return LAYER_NONE;
    }
    return LAYER_BASE;
}
static u64 look(UI *ui, float x, float y, Id *layer, Zone *top, bool *has) {
    UIState *s = ui->s;
    *layer = layer_at(ui, x, y);
    *has = false;
    u64 sig = *layer ^ 0x51;
    for (int i = 0; i < s->zones.n; i++) {
        Zone *z = &s->zones.v[i];
        if (z->layer != *layer || !inside(z->r, x, y)) continue;
        sig = hash_bytes(&z->id, sizeof z->id, sig);
        if (z->solid) { *top = *z; *has = true; }
    }
    return sig;
}
static bool rect_holds(Rect out, Rect in) {
    return in.x >= out.x - .5f && in.y >= out.y - .5f && in.x + in.w <= out.x + out.w + .5f && in.y + in.h <= out.y + out.h + .5f;
}
Rect ui_clip(UI *ui) {
    UIState *s = ui->s;
    int base = s->ctx.n ? s->ctx.v[s->ctx.n - 1].clips : 0;
    return s->clips.n > base ? s->clips.v[s->clips.n - 1] : rect(0, 0, ui->w, ui->h);
}
void ui_push_clip(UI *ui, Rect r, float radius) {
    Rect c = rect_and(r, ui_clip(ui));
    vec_push(&ui->s->clips, c);
    dl_push_clip(ui->d, r, radius);
}
void ui_pop_clip(UI *ui) {
    if (!ui->s->clips.n) return;
    ui->s->clips.n--;
    dl_pop_clip(ui->d);
}
bool ui_hover_ex(UI *ui, Id id, Rect r, bool solid, bool control) {
    UIState *s = ui->s;
    Rect c = rect_and(r, ui_clip(ui));
    if (c.w <= 0 || c.h <= 0) return false;
    vec_push(&s->zones_new, ((Zone){id, s->layer, c, solid, control}));
    if (s->layer != s->hot_layer || !inside(c, ui->mx, ui->my) || s->drag.active || (s->finger && !s->active)) return false;
    if (s->active && s->active != id) return rect_holds(c, s->active_r);
    if (!s->has_top || s->top.id == id || rect_holds(c, s->top.r)) return true;
    // Something else is the topmost: above us, unless we came later than it did
    for (int i = 0; i < s->zones.n; i++) {
        if (s->zones.v[i].id == id && s->zones.v[i].layer == s->layer) return false;
        if (s->zones.v[i].id == s->top.id && s->zones.v[i].solid) break;
    }
    return true;
}
bool ui_hover(UI *ui, Id id, Rect r) { return ui_hover_ex(ui, id, r, false, false); }

static void keyed_at(UIState *s, Rect r) { s->here = s->menu_key_r = r, s->menu_key_at = s->frame; }
Rect ui_here(UI *ui) { return ui->s->here; }
Hit ui_hit_ex(UI *ui, Id id, Rect r, bool control) {
    UIState *s = ui->s;
    Hit h = {.hover = ui_hover_ex(ui, id, r, true, control), .focused = s->focus == id};
    if (s->active == id) {
        h.held = s->active_btn == BTN_LEFT;
        h.clicks = s->clicks;
        h.dragging = h.held && s->moved && !s->drag.outside;
        if (h.dragging) { h.drag_dx = ui->mx - s->press_x; h.drag_dy = ui->my - s->press_y; }
    }
    if (s->pressed == id) {
        h.pressed = s->pressed_btn == BTN_LEFT;
        h.right_clicked = s->pressed_btn == BTN_RIGHT;
        h.clicks = s->clicks;
    }
    if (s->released == id) {
        bool dragged = s->released_moved && !control, over = s->released_over && !dragged;
        h.clicks = s->clicks;
        if (s->released_btn == BTN_LEFT) {
            h.clicked = over;
            h.double_clicked = over && s->clicks == 2;
            h.dropped = s->released_moved;
            if (h.dropped) { h.drag_dx = ui->mx - s->press_x; h.drag_dy = ui->my - s->press_y; }
        } else if (s->released_btn == BTN_MIDDLE) h.middle_clicked = over;
    }
    if (h.focused && s->focus_vis && s->text_id != id && !ui_covered(ui)) {
        ui_claim(ui, id, 1);
        for (int i = 0; i < s->ev.n; i++) {
            Event *e = &s->ev.v[i];
            if (e->type != EV_KEY || !e->down || e->repeat || e->mods || (e->key != KEY_ENTER && e->key != KEY_SPACE)) continue;
            if (ui_key_raw(ui, e->key, 0)) h.clicked = h.keyed = true;
        }
    }
    if (ui_asked(ui, id, ASK_CLICK)) h.clicked = h.keyed = true;
    bool given = s->menu_for == id && id;
    if (given || (h.focused && !control && s->text_id != id && (ui_key_raw(ui, KEY_MENU, 0) || ui_key_raw(ui, KEY_F10, MOD_SHIFT)))) {
        h.right_clicked = true;
        keyed_at(s, given ? s->menu_for_r : r);
        s->menu_for = 0;
    }
    if (h.keyed) keyed_at(s, r); // a menu that this opens stands here, too
    return h;
}
// The covers of the last whole frame that came after the first `from` of their layer
static bool under_cover(const UIState *s, Id layer, int from, float x, float y) {
    for (int i = from; i < s->covers.n; i++) if (s->covers.v[i].layer == layer && inside(s->covers.v[i].r, x, y)) return true;
    return false;
}
bool ui_zone_open(const UIState *s, const WheelZone *z, float x, float y) { return inside(z->r, x, y) && !under_cover(s, z->layer, z->covers, x, y); }
bool ui_hidden(const UIState *s, Id layer, int from, Rect r) {
    for (int i = from; i < s->covers.n; i++) if (s->covers.v[i].layer == layer && rect_holds(s->covers.v[i].r, r)) return true;
    return false;
}
// For what is being built now: its cover is of the last frame, and comes later in this one too
bool ui_under(UI *ui) {
    const UIState *s = ui->s;
    for (int i = s->covers.n - 1; i >= 0; i--) {
        const Cover *c = &s->covers.v[i];
        if (c->layer != s->layer || !inside(c->r, ui->mx, ui->my)) continue;
        for (int k = 0; k < s->covers_new.n; k++) if (s->covers_new.v[k].id == c->id) return false;
        return true;
    }
    return false;
}
Hit ui_cover(UI *ui, Id id, Rect r) {
    UIState *s = ui->s;
    vec_push(&s->covers_new, ((Cover){id, s->layer, rect_and(r, ui_clip(ui))}));
    return ui_hit(ui, id, r);
}
void ui_ground(UI *ui, Id id, Rect r) {
    UIState *s = ui->s;
    vec_push(&s->wheels_new, ((WheelZone){id, s->layer, rect_and(r, ui_clip(ui)), WZ_VIEW, s->covers_new.n}));
}
bool ui_reaches(UI *ui, Id id, float x, float y) {
    const UIState *s = ui->s;
    for (int i = 0; i < s->wheels.n; i++) if (s->wheels.v[i].id == id && s->wheels.v[i].kind == WZ_VIEW) return layer_at(ui, x, y) == s->wheels.v[i].layer && ui_zone_open(s, &s->wheels.v[i], x, y);
    return false;
}
Hit ui_hit(UI *ui, Id id, Rect r) { return ui_hit_ex(ui, id, r, false); }
void ui_cursor(UI *ui, Cursor c) { ui->s->cursor = c; }

// ── Ids ─────────────────────────────────────────────────────────
Id ui_sub(Id id, u32 salt) {
    id = (id ^ salt) * 0xff51afd7ed558ccdu;
    id ^= id >> 33;
    return id ? id : 1;
}
Id ui_id(UI *ui, const char *fmt, ...) {
    char t[256];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(t, sizeof t, fmt, ap);
    va_end(ap);
    UIState *s = ui->s;
    u64 h = hash_bytes(t, (size_t)CLAMP(n, 0, (int)sizeof t - 1), s->ids.n ? s->ids.v[s->ids.n - 1] : 0x6f73);
    return h && h < LAYER_TOAST ? h : 1;
}
void ui_push_id(UI *ui, Id id) { vec_push(&ui->s->ids, ui_sub(id, 'p')); }
void ui_pop_id(UI *ui) { if (ui->s->ids.n) ui->s->ids.n--; }

// ── Focus ───────────────────────────────────────────────────────
void ui_set_focus(UI *ui, Id id, bool visible) {
    UIState *s = ui->s;
    if (s->focus == id && s->focus_vis == visible) return;
    s->focus = id;
    s->focus_vis = id && visible;
    s->focus_layer = s->layer;
    if (id) s->tab_from = id, s->tab_past = false;
    ui_repaint(ui);
}
void ui_focus(UI *ui, Id id) { if (ui->s->focus != id) ui_set_focus(ui, id, ui->s->kbd); }
bool ui_has_focus(UI *ui, Id id) { return id && ui->s->focus == id; }
bool ui_ring(UI *ui, Id id) { return id && ui->s->focus == id && ui->s->focus_vis; }
bool ui_focus_visible(UI *ui, Id id) {
    UIState *s = ui->s;
    // Who can be clicked and draws a ring can be reached with Tab
    for (int i = s->zones_new.n - 1; i >= 0; i--) {
        const Zone *z = &s->zones_new.v[i];
        if (z->id != id || !z->solid || z->layer != s->layer) continue;
        ui_focusable(ui, id, z->r);
        break;
    }
    return ui_ring(ui, id);
}
bool ui_is_text(UI *ui, Id id) {
    UIState *s = ui->s;
    for (int i = 0; i < s->texts.n; i++) if (s->texts.v[i] == id) return true;
    return false;
}
void ui_focusable(UI *ui, Id id, Rect r) {
    UIState *s = ui->s;
    if (s->focus == id) s->focus_layer = s->layer;
    for (int i = s->stops_new.n - 1; i >= 0; i--)
        if (s->stops_new.v[i].id == id) return;
    vec_push(&s->stops_new, ((Stop){id, s->layer, s->scrolls.n ? s->scrolls.v[s->scrolls.n - 1] : 0, r, false, s->covers_new.n})); // which of them are text is known at the end
}
void ui_text_target(UI *ui, Id id) {
    if (!ui_is_text(ui, id)) vec_push(&ui->s->texts, id);
    if (ui->s->focus != id) return;
    ui->s->text_id = id;
    ui->s->text_seen = ui->s->frame;
    ui->s->focus_layer = ui->s->layer;
}
bool ui_typing(UI *ui) {
    UIState *s = ui->s;
    if (!s->focus) return false;
    if (s->focus == s->text_id && s->text_seen + 1 >= s->frame) return true;
    for (int i = 0; i < s->stops.n; i++) if (s->stops.v[i].id == s->focus) return s->stops.v[i].text; // focused a moment ago
    return false;
}
bool ui_focus_within(UI *ui, Rect r) {
    UIState *s = ui->s;
    if (!s->focus || !s->focus_vis || s->focus_layer != s->layer) return false;
    for (int i = 0; i < s->stops.n; i++) if (s->stops.v[i].id == s->focus) return rect_holds(r, s->stops.v[i].r);
    return false;
}
void ui_focus_ring(UI *ui, Rect r, float radius) {
    // Yellow alone is too faint on a light ground: there the ink of the text carries it, with yellow around
    if (ui->t->accent_line == ui->t->accent) dl_border(ui->d, inset(r, -3, -3), ui->t->accent, radius + 3, 2);
    else {
        dl_border(ui->d, inset(r, -4, -4), ui->t->accent, radius + 4, 2.5f);
        dl_border(ui->d, inset(r, -2, -2), ui->t->text, radius + 2, 1.5f);
    }
}
void ui_frame(UI *ui, Rect r, float radius, float width) {
    const Theme *t = ui->t;
    bool alone = t->accent_line == t->accent;
    if (!alone) dl_border(ui->d, inset(r, -1, -1), t->accent, radius + 1, 3);
    dl_border(ui->d, r, t->accent_line, radius, alone ? width : 1);
}
void ui_reveal(UI *ui, Id scroll, Rect r) {
    ScrollState *c = scroll ? ui_state_find(ui, ui_sub(scroll, 'S')) : NULL;
    if (!c) return;
    // At once, and with some of the neighbours: views leave out what is not visible, and the next Tab has to find it
    float more = CLAMP(r.h * 1.5f + 8, 8, MAX(8, (c->view - r.h) / 2));
    ui_scroll_show(ui, scroll, r.y - c->top + c->offset - more, r.h + 2 * more);
}
// The focused thing is not drawn any more (deleted, or shown only for a while):
// Tab goes on from the one before it, not from the beginning
// A dialog has the keyboard. What takes it behind one (a letter that begins while the settings stand open) gets it when that goes
static void focus_behind(UI *ui) {
    UIState *s = ui->s;
    Overlay *top = ui_ov_top(ui);
    if (!s->focus || !top || top->kind != OV_MODAL) return;
    for (int i = 0; i < s->stops.n; i++) {
        if (s->stops.v[i].id != s->focus) continue;
        if (ui_layer_rank(ui, s->stops.v[i].layer) >= ui_layer_rank(ui, top->id)) return;
        top->focus = s->focus, top->focus_vis = s->focus_vis;
        s->focus = 0, s->focus_vis = false;
        ui_repaint(ui);
        return;
    }
}
static void focus_lost(UI *ui) { // stops: the new ones, stops_new: those of the last frame
    UIState *s = ui->s;
    int was = -1;
    for (int i = 0; i < s->stops_new.n; i++) if (s->stops_new.v[i].id == s->focus) was = i;
    if (!s->focus || was < 0 || s->focus != s->focus_at_begin) return;
    for (int i = 0; i < s->stops.n; i++) if (s->stops.v[i].id == s->focus) return;
    for (int i = 0; i < s->nodes.n; i++) if (s->nodes.v[i].id == s->focus) return; // still there, only not a stop
    Id layer = s->stops_new.v[was].layer;
    for (int i = was - 1; i >= 0; i--) {
        if (s->stops_new.v[i].layer != layer) continue;
        for (int k = 0; k < s->stops.n; k++) {
            if (s->stops.v[k].id != s->stops_new.v[i].id) continue;
            s->focus = 0;
            s->tab_from = s->stops.v[k].id;
            s->tab_past = true;
            return;
        }
    }
}
static void focus_step(UI *ui, int dir) {
    UIState *s = ui->s;
    Id scope = LAYER_BASE;
    for (int i = s->ov.n - 1; i >= 0; i--) {
        Overlay *o = s->ov.v[i];
        if (o->dead || o->kind == OV_MENU) continue;
        int n = 0;
        for (int k = 0; k < s->stops.n; k++) n += s->stops.v[k].layer == o->id;
        if (n || o->kind == OV_MODAL || !o->over_field) { scope = o->id; break; } // Tab does not wander out from under an open popup
    }
    int at = -1, first = -1, last = -1, next = -1, prev = -1;
    Id from = s->focus ? s->focus : s->tab_from;
    for (int i = 0; i < s->stops.n; i++) {
        Stop *t = &s->stops.v[i];
        if ((t->layer != scope && !(t->layer == LAYER_TOAST && scope == LAYER_BASE)) || ui_hidden(s, t->layer, t->covers, t->r)) continue;
        if (first < 0) first = i;
        if (at >= 0 && next < 0) next = i;
        if (t->id == from) at = i;
        else if (at < 0) prev = i;
        last = i;
    }
    if (first < 0) return;
    // Once with nothing focused, Tab goes to where the last click was
    int to = at < 0 ? (dir > 0 ? first : last) : !s->focus && !s->tab_past && s->stops.v[at].id == s->tab_from && !s->stops.v[at].text ? at
           : dir > 0 ? (next < 0 ? first : next) : (prev < 0 ? last : prev);
    if (s->tab_past && dir < 0 && at >= 0) to = at; // backwards the one before it is the next
    s->tab_past = false;
    Stop t = s->stops.v[to];
    s->tip_blocked = false;
    ui_set_focus(ui, t.id, true);
    s->focus_layer = t.layer;
    ui_reveal(ui, t.scroll, t.r);
}

// ── Keys ────────────────────────────────────────────────────────
bool ui_covered(UI *ui) {
    UIState *s = ui->s;
    int me = ui_layer_rank(ui, s->layer);
    for (int i = s->ov.n - 1; i >= 0 && i + 1 > me; i--) if (!s->ov.v[i]->dead && s->ov.v[i]->kind != OV_POPUP) return true;
    return false;
}
bool ui_lies_over(UI *ui) { return ui_ov_top(ui) != NULL; }
static bool under_popup(UI *ui, bool lists) { // lists: those of completions count too
    UIState *s = ui->s;
    int me = ui_layer_rank(ui, s->layer);
    for (int i = s->ov.n - 1; i >= 0 && i + 1 > me; i--) if (!s->ov.v[i]->dead && (lists || !s->ov.v[i]->over_field)) return true;
    return false;
}
static bool makes_text(const Event *e) { return e->key >= 32 && e->key < KEY_LEFT && e->key != KEY_DELETE && !(e->mods & (MOD_CTRL | MOD_ALT | MOD_SUPER)); } // a key that makes text
static void use_key(UIState *s, int i) {
    int key = s->ev.v[i].key, at = i;
    s->ev.v[i].key = KEY_NONE;
    for (i++; i < s->ev.n && s->ev.v[i].type != EV_KEY; i++)
        if (s->ev.v[i].type == EV_TEXT) { s->ev.v[i].text = ""; return; }
    s->eat_text = makes_text(&(Event){.key = key, .mods = s->ev.v[at].mods}); // it may only arrive with the next frame
}
static bool take_key(UI *ui, int key, int mods) {
    UIState *s = ui->s;
    for (int i = 0; i < s->ev.n; i++) {
        Event *e = &s->ev.v[i];
        if (e->type == EV_KEY && e->down && e->key == key && key && e->mods == mods) { use_key(s, i); return true; }
    }
    return false;
}
bool ui_key_raw(UI *ui, int key, int mods) { return !ui_covered(ui) && take_key(ui, key, mods); }
static bool is_arrow(int key) { return key >= KEY_LEFT && key <= KEY_END; }
bool ui_key(UI *ui, int key, int mods) {
    UIState *s = ui->s;
    if (under_popup(ui, key == KEY_ESC)) return false;
    bool plain = !(mods & (MOD_CTRL | MOD_ALT | MOD_SUPER));
    if (plain && key >= 32 && key < 0x110000 && key != KEY_DELETE && ui_typing(ui)) return false;
    if (!mods && s->claim_id == s->focus && s->focus && s->focus_vis && s->claim_seen + 1 >= s->frame) {
        if ((s->claim & 1) && (key == KEY_ENTER || key == KEY_SPACE)) return false;
        if ((s->claim & 2) && is_arrow(key)) return false;
    }
    return take_key(ui, key, mods);
}
void ui_claim(UI *ui, Id id, int keys) {
    UIState *s = ui->s;
    if (s->focus != id) return;
    if (s->claim_seen != s->frame || s->claim_id != id) s->claim = 0;
    s->claim_id = id;
    s->claim |= keys;
    s->claim_seen = s->frame;
}
void ui_capture_escape(UI *ui) {
    UIState *s = ui->s;
    if (s->ctx.n && s->ctx.v[s->ctx.n - 1].ov) s->ctx.v[s->ctx.n - 1].ov->esc_taken = true;
}
Event *ui_events(UI *ui, int *n) {
    *n = ui_covered(ui) ? 0 : ui->s->ev.n;
    return ui->s->ev.v;
}

typedef struct { int key, mods; } Combo;
static const struct { const char *name; int key; } key_names[] = {
    {"enter", KEY_ENTER}, {"return", KEY_ENTER}, {"esc", KEY_ESC}, {"escape", KEY_ESC}, {"tab", KEY_TAB}, {"space", KEY_SPACE},
    {"backspace", KEY_BACKSPACE}, {"delete", KEY_DELETE}, {"del", KEY_DELETE}, {"insert", KEY_INSERT}, {"up", KEY_UP}, {"down", KEY_DOWN},
    {"left", KEY_LEFT}, {"right", KEY_RIGHT}, {"home", KEY_HOME}, {"end", KEY_END}, {"pgup", KEY_PGUP}, {"pageup", KEY_PGUP},
    {"pgdn", KEY_PGDN}, {"pagedown", KEY_PGDN}, {"menu", KEY_MENU}, {"plus", '+'},
};
static const char *next_combo(const char *p, char *out, size_t max) { // the next of several steps; NULL at the end
    while (*p == ' ') p++;
    if (!*p) return NULL;
    size_t n = strcspn(p, " ");
    snprintf(out, max, "%.*s", (int)MIN(n, max - 1), p);
    return p + n;
}
static Combo parse_combo(const char *p) {
    static const struct { const char *name; int mod; } mods[] = {
        {"ctrl+", MOD_CTRL}, {"shift+", MOD_SHIFT}, {"alt+", MOD_ALT}, {"super+", MOD_SUPER}, {"cmd+", MOD_SUPER}, {"meta+", MOD_SUPER}, {"control+", MOD_CTRL}};
    Combo c = {0};
    for (bool again = true; again;) {
        again = false;
        for (int i = 0; i < COUNT(mods); i++)
            if (str_istarts(p, mods[i].name) && p[strlen(mods[i].name)]) { c.mods |= mods[i].mod; p += strlen(mods[i].name); again = true; }
    }
    for (int i = 0; i < COUNT(key_names); i++) if (str_ieq(p, key_names[i].name)) { c.key = key_names[i].key; return c; }
    if ((*p == 'f' || *p == 'F') && p[1] >= '1' && p[1] <= '9') { c.key = KEY_F1 + CLAMP(atoi(p + 1), 1, 12) - 1; return c; }
    const char *q = p;
    u32 cp = utf8_next(&q, p + strlen(p));
    if (cp_lower(cp) != cp) c.mods |= MOD_SHIFT;
    c.key = (int)cp_lower(cp);
    return c;
}
static int us_shift(int k) {
    static const char from[] = "`1234567890-=[]\\;',./", to[] = "~!@#$%^&*()_+{}|:\"<>?";
    const char *p = k > 0 && k < 127 ? strchr(from, k) : NULL;
    return p ? to[p - from] : 0;
}
static bool is_sign(int k) { return k > 32 && k < 127 && !(k >= 'a' && k <= 'z') && !(k >= '0' && k <= '9'); }
// Index of the event that is this combination, or -1. Signs are found by the
// text they type, because which key makes "?" depends on the layout.
static int find_combo(UI *ui, Combo c) {
    UIState *s = ui->s;
    int hard = c.mods & (MOD_CTRL | MOD_ALT | MOD_SUPER);
    for (int i = 0; i < s->ev.n; i++) {
        Event *e = &s->ev.v[i];
        if (e->type != EV_KEY || !e->down || !e->key) continue;
        if (e->key == c.key && e->mods == c.mods) return i;
        if (!is_sign(c.key) || (e->mods & ~MOD_SHIFT) != hard) continue;
        if ((e->mods & MOD_SHIFT) && us_shift(e->key) == c.key) return i;
        if (!hard)
            for (int k = i + 1; k < s->ev.n && s->ev.v[k].type != EV_KEY; k++)
                if (s->ev.v[k].type == EV_TEXT && s->ev.v[k].text[0] == (char)c.key && !s->ev.v[k].text[1]) return i;
    }
    return -1;
}
bool ui_shortcut(UI *ui, const char *combo) {
    UIState *s = ui->s;
    if (!combo || !*combo || !s->ev.n || under_popup(ui, false)) return false;
    char step[32], before[64] = "";
    const char *p = combo, *rest;
    while ((rest = next_combo(p, step, sizeof step))) {
        char more[32];
        bool last = !next_combo(rest, more, sizeof more);
        Combo c = parse_combo(step);
        bool plain = !(c.mods & (MOD_CTRL | MOD_ALT | MOD_SUPER)) && !(c.key >= KEY_F1 && c.key <= KEY_F12);
        if (plain && ui_typing(ui)) return false;
        if (plain && !c.mods && s->focus_vis && s->claim_id == s->focus && s->claim_seen + 1 >= s->frame &&
            (((s->claim & 1) && (c.key == KEY_ENTER || c.key == KEY_SPACE)) || ((s->claim & 2) && is_arrow(c.key)))) return false;
        if (!strcmp(before, s->seq)) { // the steps so far have been typed
            int i = find_combo(ui, c);
            if (i < 0) return false;
            if (last) {
                use_key(s, i);
                s->seq[0] = 0;
                s->seq_next[0] = 0;
                return true;
            }
            size_t n = strlen(before);
            if (n + strlen(step) + 2 < sizeof before) {
                memcpy(s->seq_next, before, n);
                snprintf(s->seq_next + n, sizeof s->seq_next - n, "%s ", step);
            }
            return false;
        }
        size_t n = strlen(before);
        if (last || n + strlen(step) + 2 >= sizeof before) return false;
        snprintf(before + n, sizeof before - n, "%s ", step);
        p = rest;
    }
    return false;
}
static void sequence_end(UI *ui) {
    UIState *s = ui->s;
    int key = -1;
    for (int i = 0; i < s->ev.n; i++) if (s->ev.v[i].type == EV_KEY && s->ev.v[i].key) { key = i; break; }
    bool any = false;
    for (int i = 0; i < s->ev.n; i++) any |= s->ev.v[i].type == EV_KEY || s->ev.v[i].type == EV_BUTTON;
    if (key >= 0 && s->seq_next[0]) {
        snprintf(s->seq, sizeof s->seq, "%s", s->seq_next);
        s->seq_until = ui->now + 1.2;
        use_key(s, key);
    } else if (any) {
        if (s->seq[0] && key >= 0 && !ui_typing(ui)) use_key(s, key); // "g" and then something that means nothing
        s->seq[0] = 0;
    }
    s->seq_next[0] = 0;
}

// ── Fingers ─────────────────────────────────────────────────────
// The window tells a finger as a tap (motion, press, release, leave) or as
// smooth scrolling. What is dragged by its nature gets a press and motion
// instead of the scrolling; what is small is found from a little way off.
static void enqueue(UI *ui, Event e) {
    vec_push(&ui->s->q, ((Queued){e, ui_clock()}));
    ui_repaint(ui);
}
static float gap_to(Rect r, float x, float y) { return hypotf(MAX(MAX(r.x - x, x - r.x - r.w), 0), MAX(MAX(r.y - y, y - r.y - r.h), 0)); }
static void clamp_into(Rect r, float *x, float *y) {
    *x = CLAMP(*x, r.x + 1, MAX(r.x + 1, r.x + r.w - 1));
    *y = CLAMP(*y, r.y + 1, MAX(r.y + 1, r.y + r.h - 1));
}
static bool finger_drags(UI *ui, const Event *e) { // true: taken
    UIState *s = ui->s;
    bool moves = e->dx != 0 || e->dy != 0;
    if (!s->finger_drag) {
        if (!moves || s->finger_x != 0 || s->finger_y != 0) { // only its first movement decides
            if (e->stop || !moves) s->finger_x = s->finger_y = 0;
            return false;
        }
        Id layer = layer_at(ui, e->x, e->y);
        const Grab *best = NULL;
        for (int i = 0; i < s->grabs.n; i++) {
            const Grab *g = &s->grabs.v[i];
            if (g->layer == layer && !under_cover(s, layer, g->covers, e->x, e->y) && gap_to(g->r, e->x, e->y) <= 10 && (!g->sideways || fabsf(e->dx) > fabsf(e->dy))) best = g;
        }
        s->finger_x = e->x;
        s->finger_y = e->y;
        if (!best) return false;
        clamp_into(best->r, &s->finger_x, &s->finger_y);
        s->finger_drag = true;
        enqueue(ui, (Event){.type = EV_MOTION, .x = s->finger_x, .y = s->finger_y, .touch = true});
        enqueue(ui, (Event){.type = EV_BUTTON, .button = BTN_LEFT, .down = true, .clicks = 1, .touch = true});
    }
    if (moves) {
        s->finger_x -= e->dx; // the finger moves the content the other way
        s->finger_y -= e->dy;
        enqueue(ui, (Event){.type = EV_MOTION, .x = s->finger_x, .y = s->finger_y, .touch = true});
    }
    if (e->stop) {
        enqueue(ui, (Event){.type = EV_BUTTON, .button = BTN_LEFT, .clicks = 1, .touch = true});
        enqueue(ui, (Event){.type = EV_MOTION, .x = -1e4f, .y = -1e4f});
        s->finger_drag = false;
        s->finger_x = s->finger_y = 0;
    }
    return true;
}
#define FINGER 44.f // what a fingertip can be trusted to hit
static void finger_aim(UI *ui, float *x, float *y) {
    UIState *s = ui->s;
    Id layer; Zone top; bool has;
    look(ui, *x, *y, &layer, &top, &has);
    if (has && top.control) return;
    const Zone *best = NULL;
    float near = 1e9f;
    for (int i = 0; i < s->zones.n; i++) {
        const Zone *z = &s->zones.v[i];
        float side = MIN(z->r.w, z->r.h), d = gap_to(z->r, *x, *y);
        // Inside a row only its buttons may pull the finger away from it
        if (!z->solid || z->layer != layer || (has && !z->control) || side >= FINGER || d > MIN((FINGER - side) / 2, 12) || d >= near) continue;
        best = z;
        near = d;
    }
    if (best) clamp_into(best->r, x, y);
}

// ── Out of the window ───────────────────────────────────────────
// What is dragged goes on as a drag of the desktop: true when it did
static bool drag_leaves(UI *ui, const Event *e) {
    UIState *s = ui->s;
    bool out = e->type == EV_LEAVE || e->x < 0 || e->y < 0 || e->x >= ui->w || e->y >= ui->h;
    if (!out || !s->drag.active || s->drag.outside || !s->drag.offers.n) return false;
    ClipItem *items = xcalloc((size_t)s->drag.offers.n + 1, sizeof *items);
    int n = 0;
    if (strchr(s->drag.kind, '/')) items[n++] = (ClipItem){s->drag.kind, s->drag.data.p, s->drag.data.n};
    for (int i = 0; i < s->drag.offers.n; i++) {
        const Offer *o = &s->drag.offers.v[i];
        items[n++] = (ClipItem){o->mime, o->lazy ? NULL : o->data.p, o->data.n};
    }
    Image *icon = ui_drag_picture(ui);
    drag_start(ui->win, items, n, icon, s->drag.fn, s->drag.user);
    image_free(icon);
    free(items);
    drag_clear(s);
    s->active = 0; // from here on the button is the compositor's
    s->moved = false;
    ui_repaint(ui);
    return true;
}

// ── Events ──────────────────────────────────────────────────────
void ui_event(UI *ui, const Event *e) {
    UIState *s = ui->s;
    bool redraw = true;
    switch (e->type) {
    case EV_FRAME: case EV_CLOSE: return;
    case EV_KEY:
        if (!e->down) return;
        // Modifiers alone change nothing on the screen
        if (e->key == KEY_NONE) return;
        break;
    case EV_LEAVE: case EV_MOTION: {
        bool leave = e->type == EV_LEAVE;
        float x = leave ? -1e4f : e->x, y = leave ? -1e4f : e->y;
        if (drag_leaves(ui, e)) return;
        if (leave && s->active) return; // held: movement outside still counts
        if (!leave && (x != ui->mx || y != ui->my)) s->pointed = ui_clock();
        if (!s->q.n && !s->active && !s->drag.active && !s->tracking && !e->touch && !s->finger && !s->pan_open) {
            Id layer; Zone top; bool has;
            if (look(ui, x, y, &layer, &top, &has) == s->sig && !(s->menu.owner && layer == s->menu.owner)) {
                ui->mx = x;
                ui->my = y;
                if (!leave) ui->mods = e->mods;
                redraw = false;
            }
        }
        if (!redraw) return;
        Event m = {.type = EV_MOTION, .x = x, .y = y, .mods = e->mods, .touch = e->touch && !leave};
        if (!leave && s->q.n && s->q.v[s->q.n - 1].e.type == EV_MOTION) s->q.v[s->q.n - 1].e = m;
        else vec_push(&s->q, ((Queued){m, ui_clock()}));
        ui_repaint(ui);
        return;
    }
    case EV_SCROLL:
        if (e->touch && e->smooth && finger_drags(ui, e)) return;
        break;
    case EV_CANCEL:
        s->finger_x = s->finger_y = 0;
        if (!s->finger_drag) break;
        s->finger_drag = false; // what it held goes back to where it was
        enqueue(ui, (Event){.type = EV_CANCEL, .touch = true});
        enqueue(ui, (Event){.type = EV_BUTTON, .button = BTN_LEFT, .clicks = 1, .touch = true});
        enqueue(ui, (Event){.type = EV_MOTION, .x = -1e4f, .y = -1e4f});
        return;
    default: break;
    }
    Queued q = {*e, ui_clock()};
    q.e.text = e->text ? xstrdup(e->text) : NULL;
    q.e.mime = e->mime ? xstrdup(e->mime) : NULL;
    q.e.data = e->data && e->size ? memcpy(xmalloc(e->size + 1), e->data, e->size) : NULL;
    q.e.mimes = NULL;
    if (e->mimes) {
        int n = 0;
        while (e->mimes[n] && n < 64) n++;
        char **m = xcalloc((size_t)n + 1, sizeof *m);
        for (int i = 0; i < n; i++) m[i] = xstrdup(e->mimes[i]);
        q.e.mimes = (const char *const *)m;
    }
    vec_push(&s->q, q);
    ui_repaint(ui);
}

static void move_to(UI *ui, float x, float y) {
    UIState *s = ui->s;
    ui->mx = x;
    ui->my = y;
    if (s->active && !s->moved && hypotf(x - s->press_x, y - s->press_y) > 4) s->moved = true;
}
static void on_press(UI *ui, const Event *e) {
    UIState *s = ui->s;
    s->here = rect(ui->mx, ui->my, 1, 1);
    s->kbd = false;
    s->focus_vis = false;
    s->tip_blocked = true;
    if (s->active) return; // a second button while the first is down
    if (e->touch && s->caught) { s->caught = false; return; }
    s->clicks = MAX(e->clicks, 1);
    // A press outside closes what is open
    bool swallow = false, closed = false;
    for (int i = s->ov.n - 1; i >= 0 && s->hot_layer != LAYER_TOAST; i--) {
        Overlay *o = s->ov.v[i];
        if (o->dead) continue;
        if (ui_ov_contains(o, ui->mx, ui->my)) break;
        if (o->kind == OV_MODAL) {
            if (!closed) o->close = true;
            swallow = true;
            break;
        }
        if (o->kind == OV_POPUP && o->over_field && inside(o->anchor, ui->mx, ui->my)) break;
        if (o->kind == OV_POPUP && e->clicks > 1 && ui_clock() - o->since < .5) return; // the second half of the double click that opened it
        o->close = closed = true;
        if (o->kind == OV_MENU || !o->over_field) swallow = true;
    }
    if (swallow) return;
    look(ui, ui->mx, ui->my, &s->hot_layer, &s->top, &s->has_top);
    s->pressed_btn = e->button;
    s->pressed = s->has_top ? s->top.id : 0;
    // Pressing a button leaves the text field its focus; pressing anything else in the same layer takes it
    if (s->focus != s->pressed && s->hot_layer == s->focus_layer && !(s->has_top && s->top.control && ui_typing(ui))) s->focus = 0;
    if (s->has_top) {
        s->active = s->pressed;
        s->active_r = s->top.r;
        s->active_control = s->top.control;
        s->active_btn = e->button;
        s->tab_from = s->pressed;
        s->tab_past = false;
        s->moved = false;
        s->press_x = ui->mx;
        s->press_y = ui->my;
    }
}
static void on_release(UI *ui, const Event *e) {
    UIState *s = ui->s;
    if (s->drag.active && !s->drag.outside) s->drag.drop = true;
    if (!s->active || e->button != s->active_btn) return;
    s->released = s->active;
    s->released_btn = e->button;
    s->released_moved = s->moved;
    s->released_over = s->has_top && s->top.id == s->active && s->hot_layer == s->top.layer && !s->drag.active;
    s->active = 0;
}
static void let_go(UIState *s) {
    s->active = 0;
    s->moved = false;
    if (s->drag.active && !s->drag.outside) drag_clear(s);
}
void ui_hold(UI *ui, bool on) {
    ui->s->held = on ? ui_clock() + .5 : 0;
    ui_repaint(ui);
}
// Whether the next event may act in the same frame as the one before it. Everything else has a frame of its own: a view
// takes the keys it knows before its fields take theirs, and a press moves the focus at once, so words that came earlier
// would be late
static bool together(const Event *was, const Event *e) {
    bool ime = was->type == EV_PREEDIT || was->type == EV_DELETE_AROUND || was->type == EV_TEXT;
    switch (e->type) {
    case EV_MOTION: return was->type == EV_MOTION && was->x > -9000 && e->x > -9000;
    case EV_SCROLL: return was->type == EV_SCROLL && !was->stop && was->smooth == e->smooth;
    case EV_DRAG_OVER: return was->type == EV_DRAG_OVER;
    case EV_TEXT: return (was->type == EV_KEY && makes_text(was)) || was->type == EV_DELETE_AROUND || (was->type == EV_PREEDIT && !(was->text && *was->text));
    case EV_DELETE_AROUND: return was->type == EV_PREEDIT && !(was->text && *was->text);
    case EV_PREEDIT: return ime && was->type != EV_PREEDIT && e->text && *e->text;
    default: return false;
    }
}
// A letter, a digit or a space with its key: whoever gets many of them at once ends as if they had come one by one. Signs
// do not count, views look at them: a comma ends an address, a colon begins an emoji
static bool plain_letter(const UIState *s, int i) {
    if (i + 1 >= s->q.n) return false;
    const Event *k = &s->q.v[i].e, *t = &s->q.v[i + 1].e;
    if (k->type != EV_KEY || !makes_text(k) || t->type != EV_TEXT || !t->text) return false;
    u8 c = (u8)t->text[0];
    return c >= 0x80 || (!t->text[1] && (c == ' ' || (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')));
}
// Takes the next step of input off the queue
static void take_events(UI *ui) {
    UIState *s = ui->s;
    int used = 0;
    s->ev.n = 0;
    if (!s->was_moving && ui->now - s->acted > .03) s->owed = 0; // it has rested since, there is nothing to come
    s->blank = (s->q.n && (s->owed > 0 || s->held > ui->now)) || (s->rush && s->owed > 0);
    if (s->blank) { vec_push(&s->ev, ((Event){.type = EV_FRAME})); return; }
    enum { LONG = 200, MOST = 256 };
    bool pour = (s->pour || s->q.n > LONG || (s->rush && ui->now - s->rush_since > 1)) && ui_typing(ui) && !(ui_ov_top(ui) && ui_ov_top(ui)->kind == OV_MENU);
    int letters = 0; // events at the front that go in together
    while (pour && letters < MOST && plain_letter(s, letters)) letters += 2;
    for (; used < s->q.n; used++) {
        Queued *q = &s->q.v[used];
        Event e = q->e;
        if (used && used >= letters && !(together(&s->q.v[used - 1].e, &e) && (e.type != EV_TEXT || used == 1 || s->q.v[0].e.type != EV_KEY))) break;
        if (e.text) e.text = arena_strndup(&ui->frame, e.text, strlen(e.text));
        if (e.mime) e.mime = arena_strndup(&ui->frame, e.mime, strlen(e.mime));
        if (e.type == EV_TEXT && !e.text) e.text = "";
        e.mimes = NULL;
        switch (e.type) {
        case EV_MOTION:
            ui->mods = e.mods;
            s->finger = false; // held long enough to light up, or about to press
            if (e.x > -9000) s->touch = e.touch;
            if (e.touch && !s->active) finger_aim(ui, &e.x, &e.y);
            if (s->pan_until <= 0 && (e.x != ui->mx || e.y != ui->my)) ui_pan_lost(ui); // the fingers do something else
            if (e.x > -9000 || !s->active) move_to(ui, e.x, e.y); // held: it may leave the window
            look(ui, ui->mx, ui->my, &s->hot_layer, &s->top, &s->has_top);
            break;
        case EV_BUTTON:
            ui->mods = e.mods;
            s->touch = e.touch;
            if (e.x < -9000) move_to(ui, e.x, e.y); // taken away by the compositor
            else if (e.touch) { e.x = ui->mx; e.y = ui->my; } // where it was taken to aim
            const float at_x = ui->mx, at_y = ui->my;
            const bool aimed = at_x > -9000 && e.button == BTN_LEFT && ui_toast_aimed(ui, &ui->mx, &ui->my, e.down); // for both, a button that has just moved away
            look(ui, ui->mx, ui->my, &s->hot_layer, &s->top, &s->has_top);
            if (e.down) { ui_pan_lost(ui); on_press(ui, &e); }
            else on_release(ui, &e);
            if (aimed) ui->mx = at_x, ui->my = at_y;
            if (aimed && e.down) s->press_x = at_x, s->press_y = at_y;
            break;
        case EV_SCROLL:
            ui->mods = e.mods;
            if (e.x != 0 || e.y != 0) move_to(ui, e.x, e.y);
            s->touch = s->finger = e.touch;
            look(ui, ui->mx, ui->my, &s->hot_layer, &s->top, &s->has_top);
            ui_wheel_event(ui, &e, q->t);
            if (e.touch && e.stop) { // lifted
                s->finger = false;
                move_to(ui, -1e4f, -1e4f);
                look(ui, ui->mx, ui->my, &s->hot_layer, &s->top, &s->has_top);
            }
            break;
        case EV_KEY:
            ui->mods = e.mods;
            s->kbd = true;
            s->eat_text = false;
            s->tip_blocked = true;
            if (e.key == KEY_ESC && s->drag.active) { drag_clear(s); s->active = 0; e.key = KEY_NONE; }
            if (e.key == KEY_ESC && s->active && s->active_control) { s->cancelled = s->active; let_go(s); e.key = KEY_NONE; } // views with drags of their own look for Esc
            break;
        case EV_TEXT:
            if (s->eat_text) { e.text = ""; s->eat_text = false; }
            break;
        case EV_FOCUS:
            s->win_active = e.focused;
            if (!e.focused) { let_go(s); ui->mods = 0; s->seq[0] = 0; }
            break;
        case EV_DRAG_OVER:
            if (!s->drag.active) {
                drag_clear(s);
                s->drag.active = s->drag.outside = true;
                s->drag.unsure = false;
                s->drag.kind[0] = 0;
            }
            ui->mods = e.mods;
            if (s->drag.outside) s->drag.own = e.own, s->drag.landing = e.landed;
            if (s->drag.outside && q->e.mimes) {
                for (int i = 0; i < s->drag.mimes.n; i++) free(s->drag.mimes.v[i]);
                s->drag.mimes.n = 0;
                for (int i = 0; q->e.mimes[i]; i++) vec_push(&s->drag.mimes, xstrdup(q->e.mimes[i]));
            }
            move_to(ui, e.x, e.y);
            look(ui, ui->mx, ui->my, &s->hot_layer, &s->top, &s->has_top);
            break;
        case EV_CANCEL: // as Esc for what is held, and a movement takes itself back
            ui_pan_lost(ui);
            s->wheel_last = 0;
            s->finger = false;
            if (!s->active && e.touch) { // no finger is over anything any more
                move_to(ui, -1e4f, -1e4f);
                look(ui, ui->mx, ui->my, &s->hot_layer, &s->top, &s->has_top);
            }
            if (s->drag.active && !s->drag.outside) { drag_clear(s); s->active = 0; }
            else if (s->active && s->active_control) { s->cancelled = s->active; let_go(s); }
            else if (s->active && s->moved) e = (Event){.type = EV_KEY, .key = KEY_ESC, .down = true}; // the views have drags of their own
            break;
        case EV_DRAG_LEAVE:
            if (e.landed) { s->drop_failed |= landing_take(s, e.landed, NULL); break; } // what is over the window by now is another one
            if (s->drag.outside) drag_clear(s);
            break;
        case EV_DROP:
            if (e.landed) { // each goes to what was under it, in whatever order they come
                u64 what = 0;
                landing_take(s, e.landed, &what);
                if (!what) { s->drop_lost = true; break; }
                drag_clear(s);
                s->drag.active = s->drag.outside = s->drag.waits = true, s->drag.meant = what;
            }
            if (!s->drag.outside) { // our own drag that came back in, or no notice before
                drag_clear(s);
                s->drag.active = s->drag.outside = true;
            }
            s->drag.own = e.own, s->drag.unsure = e.unsure;
            ui->mods = e.mods; // as they are in this moment: Ctrl may have come since the last movement
            move_to(ui, e.x, e.y);
            look(ui, ui->mx, ui->my, &s->hot_layer, &s->top, &s->has_top);
            s->drag.drop = true;
            snprintf(s->drag.kind, sizeof s->drag.kind, "%s", e.mime ? e.mime : "");
            s->drag.data.n = 0;
            buf_add(&s->drag.data, q->e.data, q->e.data ? e.size : 0);
            e.data = s->drag.data.p;
            break;
        default: break;
        }
        vec_push(&s->ev, e);
    }
    for (int i = 0; i < used; i++) queued_free(&s->q.v[i]);
    if (used) {
        memmove(s->q.v, s->q.v + used, (size_t)(s->q.n - used) * sizeof *s->q.v);
        s->q.n -= used;
    }
}

// The Menu key on a button that has no menu of its own is meant for the row it stands in
static void menu_key_end(UI *ui) {
    UIState *s = ui->s;
    s->menu_for = 0;
    for (int i = 0; i < s->ev.n; i++) {
        Event *e = &s->ev.v[i];
        if (e->type != EV_KEY || !e->down || !((e->key == KEY_MENU && !e->mods) || (e->key == KEY_F10 && e->mods == MOD_SHIFT))) continue;
        const Stop *at = NULL;
        for (int k = 0; k < s->stops.n; k++) if (s->focus && s->stops.v[k].id == s->focus) at = &s->stops.v[k];
        if (!at || at->text) return;
        float least = 1e12f;
        for (int k = 0; k < s->zones.n; k++) {
            const Zone *z = &s->zones.v[k];
            if (!z->solid || z->control || z->layer != at->layer || !rect_holds(z->r, at->r) || z->r.w * z->r.h >= least) continue;
            least = z->r.w * z->r.h;
            s->menu_for = z->id;
            s->menu_for_r = at->r;
        }
        if (s->menu_for) { e->key = KEY_NONE; ui_moving(ui); }
        return;
    }
}

// ── The frame ───────────────────────────────────────────────────
void ui_layer_enter(UI *ui, Id layer, DrawList *d, Overlay *ov) {
    UIState *s = ui->s;
    vec_push(&s->ctx, ((Ctx){s->layer, ui->d, s->clips.n, ov}));
    s->layer = layer;
    ui->d = d;
}
void ui_layer_leave(UI *ui) {
    UIState *s = ui->s;
    if (!s->ctx.n) return;
    Ctx c = s->ctx.v[--s->ctx.n];
    while (s->clips.n > c.clips) ui_pop_clip(ui);
    s->layer = c.layer;
    ui->d = c.d;
}
// How many frames the next step has to wait: views show a dialog, or give a field the focus, one or two frames after the
// key that asked for it. A letter that was typed and changed nothing around it costs none
static void step_end(UI *ui) {
    UIState *s = ui->s;
    bool typed = false, acted = false;
    for (int i = 0; i < s->ev.n && !s->blank; i++) {
        EventType t = s->ev.v[i].type;
        typed |= t == EV_TEXT || t == EV_PREEDIT || t == EV_DELETE_AROUND;
        acted |= t == EV_KEY || t == EV_BUTTON || t == EV_DROP || t == EV_FOCUS;
    }
    const Overlay *top = ui_ov_top(ui);
    Id over = top ? top->id : 0;
    bool same = s->focus == s->focus_at_begin && over == s->over_before;
    s->over_before = over;
    if (s->blank && s->owed) s->owed = s->owed > 1 && s->moving ? 1 : 0;
    else if (typed || acted) s->owed = typed && same && ui_typing(ui) ? 0 : s->moving ? 2 : 1, s->acted = ui->now;
    if (!s->blank && acted && s->owed) ui_moving(ui); // the view may have changed something it draws no sooner than in its next frame
    bool waits = s->held > ui->now;
    if (waits && s->q.n) ui_repaint_in(ui, s->held - ui->now + .001);
    else if (s->q.n) ui_moving(ui);
    win_again(ui->win, s->q.n && !waits);
}

// ── Before a window goes ────────────────────────────────────────
static struct { Thens then; } everybody; // of ui_finish_all
static bool waits(const UI *ui) {
    const UIState *s = ui->s;
    return s->q.n || (s->owed > 0 && (s->was_moving || ui_clock() - s->acted <= .03));
}
static void call_posted(void *user) {
    Then *t = user;
    t->fn(t->user);
    free(t);
}
static void call_soon(Then t) {
    Then *copy = xmalloc(sizeof *copy);
    *copy = t;
    loop_post(call_posted, copy);
}
static void all_look(void) { // has the last window become quiet?
    if (!everybody.then.n) return;
    for (int i = 0; i < ui_all.n; i++) if (ui_all.v[i]->s->rush) return;
    for (int i = 0; i < everybody.then.n; i++) call_soon(everybody.then.v[i]);
    vec_free(&everybody.then);
}
static UI *by_serial(void *serial) {
    for (int i = 0; i < ui_all.n; i++) if (ui_all.v[i]->s->serial == (u64)(uintptr_t)serial) return ui_all.v[i];
    return NULL;
}
static void rush_step(void *serial) {
    UI *ui = by_serial(serial);
    if (!ui || !ui->s->rush) return;
    UIState *s = ui->s;
    if (!s->in_frame && !waits(ui)) {
        s->rush = false;
        win_rush(ui->win, false); // it may stay after all: a question, a letter that could not be kept
        for (int i = 0; i < s->then.n; i++) call_soon(s->then.v[i]);
        s->then.n = 0;
        all_look();
        return;
    }
    if (s->in_frame || (s->q.n && s->held > ui_clock())) { loop_timer(.005, rush_step, serial); return; } // a paste is on its way
    win_step(ui->win); // it may go in here: the letter in it was sent
    loop_post(rush_step, serial);
}
static void rush(UI *ui) {
    UIState *s = ui->s;
    if (s->rush) return;
    s->rush = true;
    s->rush_since = ui_clock();
    win_rush(ui->win, true);
    loop_post(rush_step, (void *)(uintptr_t)s->serial);
}
static void once(Thens *v, Then t) { // the same wish twice is one
    for (int i = 0; i < v->n; i++) if (v->v[i].fn == t.fn && v->v[i].user == t.user) return;
    vec_push(v, t);
}
bool ui_finish(UI *ui, void (*fn)(void *), void *user) {
    if (!ui || (!waits(ui) && !ui->s->rush)) return true;
    once(&ui->s->then, (Then){fn, user});
    rush(ui);
    return false;
}
bool ui_finish_all(void (*fn)(void *), void *user) {
    bool any = false;
    for (int i = 0; i < ui_all.n; i++) {
        UI *ui = ui_all.v[i];
        if (ui->s->in_frame || (!waits(ui) && !ui->s->rush)) continue;
        rush(ui);
        any = true;
    }
    if (any) once(&everybody.then, (Then){fn, user});
    return !any;
}
void ui_finish_now(void) {
    double end = now_s() + 20; // letters go in together: nobody types as much as that
    for (bool any = true; any && now_s() < end;) {
        any = false;
        for (int i = 0; i < ui_all.n; i++) {
            UI *ui = ui_all.v[i];
            if (ui->s->in_frame || !waits(ui)) continue;
            any = ui->s->pour = true;
            if (!ui->s->rush) rush(ui);
        }
        if (any) loop_step(.001);
    }
}
void ui_take_over(UI *ui, UI *from) {
    if (!ui || !from || ui == from) return;
    UIState *a = from->s, *b = ui->s;
    int kept = 0;
    for (int i = 0; i < a->q.n; i++) {
        EventType t = a->q.v[i].e.type;
        if (t == EV_KEY || t == EV_TEXT || t == EV_PREEDIT || t == EV_DELETE_AROUND) vec_push(&b->q, a->q.v[i]);
        else a->q.v[kept++] = a->q.v[i]; // where the pointer was means nothing in another window
    }
    if (b->q.n && a->q.n > kept) b->owed = 2; // first the view stands there and has the keyboard
    a->q.n = kept;
    ui_repaint(ui);
}
void ui_begin(UI *ui) {
    UIState *s = ui->s;
    float scale = 1;
    win_size(ui->win, &ui->w, &ui->h, &scale);
    ui->now = ui_clock();
    // After a rest the time since the last frame says nothing about movement
    ui->dt = s->was_moving ? CLAMP(ui->now - s->last_time, 0, .1) : 1 / 120.0;
    s->last_time = ui->now;
    s->frame++;
    s->in_frame = true;
    s->moving = s->track = false;
    ui->t = ui_theme(dark_now);
    ui->d = s->base;
    s->layer = LAYER_BASE;
    s->ids.n = s->clips.n = s->ctx.n = s->scrolls.n = 0;
    s->zones_new.n = s->stops_new.n = s->wheels_new.n = s->grabs_new.n = s->covers_new.n = s->texts.n = s->nodes.n = 0;
    s->pressed = s->released = s->cancelled = 0;
    s->pan_dx = s->free_dx = s->free_dy = s->zoom_by = 0;
    s->pan_end = false;
    s->pan_lost = 0;
    s->cursor = CUR_DEFAULT;
    s->tip_new = 0;
    s->about_owner = s->about_node = s->about_rest = 0;
    s->drag.accept = NULL;
    s->toast_area_set = false;
    s->focus_at_begin = s->focus;
    if (s->seq[0] && ui->now > s->seq_until) s->seq[0] = 0;
    arena_reset(&ui->frame);
    dl_begin(ui->d, ui->w, ui->h, scale);
    s->sig = look(ui, ui->mx, ui->my, &s->hot_layer, &s->top, &s->has_top);
    if (*s->drag_back.kind && !drag_own() && !s->drag.active && !s->q.n && !s->landings.n) drag_forget(s); // it was dropped somewhere, or called off
    take_events(ui);
    if (s->pan_open && s->pan_until > 0) {
        if (ui->now >= s->pan_until) { s->pan_end = true; s->pan_open = 0; }
        else ui_repaint_in(ui, s->pan_until - ui->now + .002);
    }
}
#define SWAP(a, b) do { __typeof__(a) t_ = (a); (a) = (b); (b) = t_; } while (0)
void ui_end(UI *ui) {
    UIState *s = ui->s;
    while (s->ctx.n) ui_layer_leave(ui); // a view that forgot its _end
    while (s->clips.n) ui_pop_clip(ui);
    s->ids.n = 0;
    ui_ov_sweep(ui, false);
    ui_ov_compose(ui);
    for (int i = 0; i < s->stops_new.n; i++) s->stops_new.v[i].text = ui_is_text(ui, s->stops_new.v[i].id);
    SWAP(s->zones, s->zones_new);
    SWAP(s->stops, s->stops_new);
    SWAP(s->wheels, s->wheels_new);
    SWAP(s->grabs, s->grabs_new);
    SWAP(s->covers, s->covers_new);

    if (s->focus != s->text_id) s->text_id = 0;
    sequence_end(ui);
    focus_lost(ui);
    focus_behind(ui);
    for (int i = 0; i < s->ev.n; i++) { // Tab, when nobody wanted it
        Event *e = &s->ev.v[i];
        if (e->type != EV_KEY || e->key != KEY_TAB || !e->down || (e->mods & ~MOD_SHIFT)) continue;
        int dir = e->mods & MOD_SHIFT ? -1 : 1;
        e->key = KEY_NONE;
        Overlay *top = ui_ov_top(ui);
        if (!top || top->kind != OV_MENU) focus_step(ui, dir);
    }
    menu_key_end(ui);
    ui_scroll_keys(ui);

    if (s->drag.active) {
        if (s->drag.outside) win_drag_accept(ui->win, s->drag.accept, false);
        else s->cursor = CUR_GRABBING;
        if (s->drag.drop) { s->drop_lost |= s->drag.waits; drag_clear(s); ui_moving(ui); }
        if (s->drag.landing) { // the drag is over, and its data on the way
            vec_push(&s->landings, ((typeof(*s->landings.v)){s->drag.landing, s->drag.meant}));
            drag_clear(s);
            ui_moving(ui);
        }
    }
    if (s->drop_lost) ui_toast(ui, ui_tr("It is no longer there."), NULL, NULL, NULL);
    if (s->drop_failed) ui_toast(ui, ui_tr("This file could not be read."), NULL, NULL, NULL);
    s->drop_lost = s->drop_failed = false;
    if (s->cursor != s->cursor_set) win_set_cursor(ui->win, s->cursor_set = s->cursor);
    bool typing = ui_typing(ui);
    if (s->ime_on && !typing) win_text_input(ui->win, false, (Rect){0}, "", 0, 0);
    s->ime_on = typing;

    // The frame may have moved things under a resting pointer
    u64 sig = look(ui, ui->mx, ui->my, &s->hot_layer, &s->top, &s->has_top);
    if (sig != s->sig && s->settle++ < 4) ui_moving(ui);
    else s->settle = 0;
    s->sig = sig;
    s->tracking = s->track;
    if (s->focus != s->focus_at_begin || s->released) ui_moving(ui);
    step_end(ui);

    if (s->ask.id && s->frame > s->ask.until) s->ask.id = 0; // it is not there any more
    if (ui_access_wanted(ui)) ui_a11y_frame(ui);

    if (ui->now - s->swept > 5 || (s->secrets && s->secrets != s->frame)) { // what was typed as a password does not wait for its turn
        s->secrets = 0;
        s->swept = ui->now;
        table_resize(s, s->tab_cap, ui->now);
        if (s->tab_cap > 1024 && s->ntab * 8 < s->tab_cap) table_resize(s, s->tab_cap / 2, 0);
    }
    s->was_moving = s->moving;
    s->in_frame = false;
    if (s->moving) win_redraw(ui->win);
}

// ── Drag and drop ───────────────────────────────────────────────
void ui_drag_begin(UI *ui, const char *kind, const void *data, size_t n, const char *label, int count) {
    UIState *s = ui->s;
    if (s->drag.active || !s->active) return;
    drag_clear(s);
    s->drag.active = true;
    s->drag.unsure = false;
    snprintf(s->drag.kind, sizeof s->drag.kind, "%s", kind);
    snprintf(s->drag.label, sizeof s->drag.label, "%s", label ? label : "");
    int len = (int)strlen(s->drag.label);
    if (len == (int)sizeof s->drag.label - 1) s->drag.label[utf8_prev(s->drag.label, len)] = 0; // not half a character
    s->drag.count = count;
    buf_add(&s->drag.data, data, n);
    ui_repaint(ui);
}
void ui_drag_offer(UI *ui, const char *mime, const void *data, size_t n) {
    UIState *s = ui->s;
    if (!s->drag.active || s->drag.outside || s->drag.offers.n >= 16) return;
    Offer o = {.mime = xstrdup(mime), .lazy = !data};
    buf_add(&o.data, data ? data : "", data ? n : 0);
    vec_push(&s->drag.offers, o);
}
void ui_drag_lazy(UI *ui, DragDataFn fn, void *user) {
    ui->s->drag.fn = fn;
    ui->s->drag.user = user;
}
static bool kind_fits(const char *have, const char *want) {
    size_t n = strlen(want);
    return n && want[n - 1] == '*' ? !strncmp(have, want, n - 1) : str_eq(have, want);
}
void ui_drag_drawn(UI *ui) { ui->s->drag.drawn = true; }
static bool landing_take(UIState *s, int no, u64 *what) {
    for (int i = 0; i < s->landings.n; i++) if (s->landings.v[i].no == no) {
        if (what) *what = s->landings.v[i].what;
        vec_del(&s->landings, i);
        return true;
    }
    return false;
}
void ui_drag_back(UI *ui, const char *kind, const char *mime, const void *data, size_t n) {
    UIState *s = ui->s;
    snprintf(s->drag_back.kind, sizeof s->drag_back.kind, "%s", kind);
    snprintf(s->drag_back.mime, sizeof s->drag_back.mime, "%s", mime);
    s->drag_back.data.n = 0;
    buf_add(&s->drag_back.data, data, n);
}
static void drag_forget(UIState *s) { s->drag_back.kind[0] = s->drag_back.mime[0] = 0, s->drag_back.data.n = 0; }
static const char *drag_called(const UIState *s, const char *kind) { // as a drag from outside calls it, NULL: none can be of this kind
    return !s->drag.outside || strchr(kind, '/') ? kind : s->drag.own && *s->drag_back.kind && str_eq(kind, s->drag_back.kind) ? s->drag_back.mime : NULL;
}
static const char *drag_fits(UIState *s, const char *kind) {
    if (!s->drag.active || !(kind = drag_called(s, kind))) return NULL;
    if (s->drag.kind[0] && kind_fits(s->drag.kind, kind)) return s->drag.kind;
    if (s->drag.outside) for (int i = 0; i < s->drag.mimes.n; i++) if (kind_fits(s->drag.mimes.v[i], kind)) return s->drag.mimes.v[i];
    return NULL;
}
static bool drag_at(UI *ui, Rect r) {
    UIState *s = ui->s;
    return s->layer == s->hot_layer && inside(rect_and(r, ui_clip(ui)), ui->mx, ui->my) && !ui_under(ui);
}
bool ui_drag_over(UI *ui, Rect r, const char *kind) {
    UIState *s = ui->s;
    const char *m = drag_fits(s, kind);
    if (!m) return false;
    const u64 what = s->drop_for ? hash_bytes(&s->drop_for, sizeof s->drop_for, 77) | 1 : hash_bytes(&r, sizeof r, s->layer + 1) | 1;
    if (s->drag.waits) return s->drag.drop && s->drag.meant == what;
    if (!drag_at(ui, r)) return false;
    if (s->drag.landing && !s->drag.meant) s->drag.meant = what;
    if (s->drag.outside) s->drag.accept = m;
    return true;
}
const void *ui_drop(UI *ui, Rect r, const char *kind, size_t *n) {
    UIState *s = ui->s;
    if (n) *n = 0;
    if (!ui_drag_over(ui, r, kind) || !s->drag.drop || (s->drag.outside && !kind_fits(s->drag.kind, drag_called(s, kind)))) return NULL;
    const Buf *from = s->drag.outside && !strchr(kind, '/') ? &s->drag_back.data : &s->drag.data; // our own that came back: what we remember of it
    void *p = arena_alloc(&ui->frame, from->n + 1);
    if (from->n) memcpy(p, from->p, from->n);
    if (n) *n = from->n;
    s->drag.drop = false;
    drag_clear(s);
    ui_moving(ui);
    return p;
}
u64 ui_drop_for(UI *ui, u64 what) { const u64 was = ui->s->drop_for; ui->s->drop_for = what; return was; }
bool ui_drop_unsure(UI *ui) { return ui->s->drag.unsure; }
bool ui_dragging(UI *ui, const char *kind) { return drag_fits(ui->s, kind) != NULL; }

// ── Screen readers and scripts ──────────────────────────────────
void ui_node(UI *ui, Id id, Rect r, const char *role, const char *name, const char *value) {
    UIState *s = ui->s;
    Rect c = rect_and(r, ui_clip(ui));
    if (c.w <= 0 || c.h <= 0) return;
    Arena *a = &ui->frame;
    name = name ? name : "";
    value = value ? value : "";
    vec_push(&s->nodes, ((AccessNode){.id = id, .r = c, .role = role, .name = arena_strndup(a, name, strlen(name)), .value = arena_strndup(a, value, strlen(value)),
                                      .layer = s->layer, .covers = s->covers_new.n, .scroll = s->scrolls.n ? s->scrolls.v[s->scrolls.n - 1] : 0,
                                      .parent = s->ctx.n && s->ctx.v[s->ctx.n - 1].ov ? s->ctx.v[s->ctx.n - 1].ov->node : 0}));
}
AccessNode *ui_node_last(UI *ui, Id id) {
    UIState *s = ui->s;
    for (int i = s->nodes.n - 1; i >= 0 && id; i--) if (s->nodes.v[i].id == id && s->nodes.v[i].layer == s->layer) return &s->nodes.v[i];
    return NULL;
}
void ui_access(UI *ui, Id id, Rect r, const char *role, const char *name, const char *value) {
    AccessNode *a = ui_node_last(ui, id);
    if (a) { // the widget has said what it is, the view knows what it is for
        if (name && *name) a->name = arena_strndup(&ui->frame, name, strlen(name));
        if (value && *value) a->value = arena_strndup(&ui->frame, value, strlen(value));
        return;
    }
    ui_node(ui, id, r, role, name, value);
}
const AccessNode *ui_access_nodes(UI *ui, int *n) {
    *n = ui->s->nodes.n;
    return ui->s->nodes.v;
}
bool ui_access_find(UI *ui, const char *name, const char *role, Rect *out) {
    UIState *s = ui->s;
    int best = -1;
    i64 score = -1;
    for (int i = 0; i < s->nodes.n; i++) {
        AccessNode *a = &s->nodes.v[i];
        if (role && !str_eq(a->role, role)) continue;
        int fit = str_eq(a->name, name) ? 2 : str_istarts(a->name, name) ? 1 : 0;
        if (!fit) continue;
        i64 v = (i64)fit << 40 | (i64)ui_layer_rank(ui, a->layer) << 24 | i;
        if (v > score) { score = v; best = i; }
    }
    if (best >= 0 && out) *out = s->nodes.v[best].r;
    return best >= 0;
}
