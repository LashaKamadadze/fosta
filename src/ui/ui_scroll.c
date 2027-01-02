// Scrolling: finger-true on touchpads with momentum afterwards, eased steps
// for wheels, a thin bar that floats over the content.
#include "ui/ui_impl.h"

#define FLING_TAU .325     // momentum dies away with this time constant
#define WHEEL_SPEED 1.75   // a notch is 80 pixels for what zooms or turns pages, and too little in a long letter
#define PAD_SPEED 2.0      // two fingers on a touchpad move more than their own way: a letter is longer than the pad. A finger on the screen has under it what it holds
#define EASE_W 26.0        // stiffness of the spring behind wheel steps and jumps
#define BAR_REST .9        // seconds until the bar fades

static ScrollState *state_of(UI *ui, Id id) { return ui_state_ex(ui, ui_sub(id, 'S'), sizeof(ScrollState), 3600, NULL); }
static double scroll_max(const ScrollState *c) { return MAX(0, c->content - c->view); }

static void ease_to(UI *ui, ScrollState *c, double target) {
    if (c->mode == SC_FLING) c->vel = 0;
    c->target = CLAMP(target, 0, MAX(scroll_max(c), 0));
    c->mode = SC_EASE;
    if (ui->reduce_motion) { c->pos = c->target; c->vel = 0; c->mode = SC_REST; }
    c->active = ui->now;
    ui_repaint(ui);
}
static void advance(UI *ui, ScrollState *c) {
    double max = scroll_max(c);
    if (c->mode == SC_EASE) {
        c->target = CLAMP(c->target, 0, max);
        ui_dt_spring(&c->pos, &c->vel, c->target, EASE_W, ui->dt);
        if (fabs(c->pos - c->target) < .25 && fabs(c->vel) < 8) { c->pos = c->target; c->vel = 0; c->mode = SC_REST; }
    } else if (c->mode == SC_FLING) {
        double k = exp(-(ui->now - c->fling_at) / FLING_TAU);
        c->pos = c->fling_from + c->fling_v * FLING_TAU * (1 - k);
        if (fabs(c->fling_v * k) < 10 || c->pos <= 0 || c->pos >= max) { c->mode = SC_REST; c->vel = 0; }
    }
    if (c->mode != SC_REST) { c->active = ui->now; ui_moving(ui); }
    c->pos = CLAMP(c->pos, 0, max);
}

Scroll ui_scroll_begin(UI *ui, Id id, Rect view, float content) {
    UIState *s = ui->s;
    ScrollState *c = state_of(ui, id);
    c->view = view.h;
    c->top = view.y;
    c->content = content;
    if (c->offset != c->shown) { c->pos = c->offset; c->vel = 0; c->mode = SC_REST; }
    if (c->shift != 0) {
        c->pos += c->shift;
        c->target += c->shift;
        c->fling_from += c->shift;
        c->shift = 0;
    }
    if (c->wanted) {
        c->wanted = false;
        if (c->want_y < c->pos || c->want_h > view.h) c->pos = c->want_y;
        else if (c->want_y + c->want_h > c->pos + view.h) c->pos = c->want_y + c->want_h - view.h;
    }
    advance(ui, c);
    c->offset = c->shown = ui_snap(ui, (float)c->pos);
    vec_push(&s->wheels_new, ((WheelZone){id, s->layer, rect_and(view, ui_clip(ui)), WZ_SCROLL, s->covers_new.n}));
    ui_push_clip(ui, view, 0);
    vec_push(&s->scrolls, id);
    return (Scroll){view, content, &c->offset, id, ui_clip(ui)};
}

void ui_scroll_end(UI *ui, Scroll *sc) {
    UIState *s = ui->s;
    ScrollState *c = state_of(ui, sc->id);
    ui_pop_clip(ui);
    if (s->scrolls.n) s->scrolls.n--;
    double max = scroll_max(c);
    Rect v = sc->view;

    // Something carried to the edge moves the content along
    if (s->drag.active && s->hot_layer == s->layer && inside(v, ui->mx, ui->my) && !ui_under(ui) && max > 0) {
        float up = v.y + 36 - ui->my, down = ui->my - (v.y + v.h - 36), pull = up > 0 ? -up : down > 0 ? down : 0;
        if (pull != 0) {
            c->mode = SC_REST;
            c->pos = CLAMP(c->pos + pull * 16 * ui->dt, 0, max);
            c->active = ui->now;
            ui_moving(ui);
        }
    }
    if (max <= .5 || v.h < 48) return;

    Rect zone = {v.x + v.w - 11, v.y, 11, v.h};
    float track = v.h - 6, len = MAX(32, track * v.h / sc->content);
    Hit h = ui_hit_ex(ui, ui_sub(sc->id, 'B'), zone, true);
    float top = v.y + 3 + (track - len) * (float)(c->pos / max);
    if (h.pressed) {
        c->before = c->pos;
        if (ui->my < top || ui->my > top + len) { // on the track: the thumb comes to the pointer
            c->mode = SC_REST;
            c->pos = CLAMP((ui->my - v.y - 3 - len / 2) / (track - len), 0, 1) * max;
            ui_moving(ui);
        }
        c->grab = c->pos;
    }
    if (h.held && track > len) {
        double to = CLAMP(c->grab + (ui->my - s->press_y) / (track - len) * max, 0, max);
        if (to != c->pos) { c->pos = to; c->mode = SC_REST; ui_moving(ui); }
        c->active = ui->now;
    }
    if (s->cancelled == ui_sub(sc->id, 'B')) { c->pos = c->before; c->mode = SC_REST; ui_moving(ui); }
    if (h.hover || h.held || c->over) c->active = ui->now; // the time runs from when it leaves
    c->over = h.hover || h.held;
    double rest = ui->now - c->active;
    bool show = c->active > 0 && rest < BAR_REST;
    if (show && !c->over) ui_repaint_in(ui, BAR_REST - rest + .01);
    float a = ui_anim(ui, ui_sub(sc->id, 'v'), show, show ? .1f : .25f), wide = ui_anim(ui, ui_sub(sc->id, 'w'), h.hover || h.held, .14f);
    if (a <= 0) return;
    top = v.y + 3 + (track - len) * (float)(c->pos / max);
    if (a > .5f) vec_push(&s->grabs_new, ((Grab){s->layer, rect(v.x + v.w - 14, top, 14, len), false, s->covers_new.n}));
    float w = 4 + 3 * wide;
    if (wide > 0) dl_rect(ui->d, rect(v.x + v.w - w - 3 + wide - 1, v.y + 2, w + 2, v.h - 4), with_alpha(ui->t->text, .07f * wide * a), w / 2 + 1);
    dl_rect(ui->d, rect(v.x + v.w - w - 3 + wide, top, w, len), with_alpha(ui->t->text, a * (h.held ? .55f : h.hover ? .45f : .32f)), w / 2);
}

void ui_scroll_to(UI *ui, Id id, float y, float h) {
    if (!id) {
        UIState *s = ui->s;
        if (!s->scrolls.n) return;
        id = s->scrolls.v[s->scrolls.n - 1];
        y += state_of(ui, id)->offset - state_of(ui, id)->top;
        if (state_of(ui, id)->shift != 0) { // the span stands where it will be once everything has moved along
            ScrollState *c = state_of(ui, id);
            c->pos += c->shift;
            c->target += c->shift;
            c->fling_from += c->shift;
            c->offset = c->shown = ui_snap(ui, (float)c->pos);
            y += c->shift;
            c->shift = 0;
        }
    }
    ScrollState *c = state_of(ui, id);
    if (c->view <= 0) { c->wanted = true; c->want_y = y; c->want_h = h; ui_repaint(ui); return; }
    double at = c->mode == SC_EASE ? c->target : c->pos, to = at;
    if (y < at || h > c->view) to = y;
    else if (y + h > at + c->view) to = y + h - c->view;
    if (fabs(to - at) > .5) {
        c->content = MAX(c->content, y + h); // rows that were added in this frame; the next begin knows better
        ease_to(ui, c, to);
    }
}
void ui_scroll_show(UI *ui, Id id, float y, float h) {
    ui_scroll_to(ui, id, y, h);
    ScrollState *c = state_of(ui, id);
    if (c->mode != SC_EASE) return;
    c->pos = c->target;
    c->vel = 0;
    c->mode = SC_REST;
}
void ui_scroll_shift(UI *ui, float by) {
    UIState *s = ui->s;
    if (s->scrolls.n) state_of(ui, s->scrolls.v[s->scrolls.n - 1])->shift += by;
}
float *ui_scroll_offset(UI *ui, Id id) { return &state_of(ui, id)->offset; }

// ── Where the wheel goes ────────────────────────────────────────
static bool can_move(UI *ui, const WheelZone *z, float dy) {
    if (z->kind == WZ_BOTH) return true;
    ScrollState *c = z->kind == WZ_SCROLL ? ui_state_find(ui, ui_sub(z->id, 'S')) : NULL;
    if (!c) return false;
    double at = c->mode == SC_EASE ? c->target : c->pos;
    return dy < 0 ? at > .5 : at < scroll_max(c) - .5;
}
static WheelZone *zone_for(UI *ui, bool side, float dy) { // the innermost that has a use for it
    UIState *s = ui->s;
    WheelZone *any = NULL;
    for (int i = s->wheels.n - 1; i >= 0; i--) {
        WheelZone *z = &s->wheels.v[i];
        if (z->layer != s->hot_layer || !ui_zone_open(s, z, ui->mx, ui->my)) continue;
        if (side ? z->kind == WZ_BOTH || z->kind == WZ_SIDE : can_move(ui, z, dy)) return z;
        if (!side && z->kind == WZ_SCROLL && !any) any = z;
    }
    return any;
}
static double speed_of(const Event *e) { return e->touch ? 1 : e->smooth ? PAD_SPEED : WHEEL_SPEED; }
static void scroll_by(UI *ui, Id id, const Event *e, double t) {
    UIState *s = ui->s;
    ScrollState *c = ui_state_find(ui, ui_sub(id, 'S'));
    if (!c) return;
    s->key_scroll = id;
    const double by = e->dy * speed_of(e);
    if (!e->smooth) {
        if (by != 0) ease_to(ui, c, (c->mode == SC_EASE ? c->target : c->pos) + by);
        return;
    }
    if (by != 0) {
        double dt = t - c->last_event;
        if (c->mode != SC_REST || dt > .1) c->vel = 0;
        c->mode = SC_REST;
        // The speed of the fingers, evened out over the last few events
        const double to = CLAMP(c->pos + by, 0, scroll_max(c)), way = to - c->pos; // at the end of the list what does not move has no speed either: else it would glide back against the fingers that turn round there
        if (dt > .001 && dt < .1) c->vel += (way / dt - c->vel) * MIN(1, dt / .04);
        c->pos = to;
        c->last_event = t;
        c->active = ui->now;
    }
    if (e->stop) {
        if (!ui->reduce_motion && fabs(c->vel) > 80 && t - c->last_event < .06) {
            c->mode = SC_FLING;
            c->fling_from = c->pos;
            c->fling_v = CLAMP(c->vel, -9000 * PAD_SPEED, 9000 * PAD_SPEED);
            c->fling_at = ui->now;
        }
        c->vel = 0;
        ui_moving(ui);
    }
}
void ui_pan_lost(UI *ui) {
    UIState *s = ui->s;
    if (!s->pan_open) return;
    s->pan_lost = s->pan_open;
    s->pan_open = 0;
    s->pan_dx = 0;
    ui_moving(ui);
}
void ui_wheel_event(UI *ui, const Event *ev, double t) {
    UIState *s = ui->s;
    Event e = *ev;
    for (int i = s->wheels.n - 1; i >= 0 && e.mods & MOD_CTRL; i--) {
        const WheelZone *z = &s->wheels.v[i];
        if (z->kind != WZ_ZOOM || z->layer != s->hot_layer || !ui_zone_open(s, z, ui->mx, ui->my)) continue;
        s->zoom_by = (s->zoom_target == z->id && s->zoom_by > 0 ? s->zoom_by : 1) * ui_zoom_of(&e);
        s->zoom_target = z->id;
        return;
    }
    if (e.touch && (e.mods & MOD_CTRL)) return; // a pinch that no view wanted
    if (e.touch && !e.stop && e.dx == 0 && e.dy == 0) { // a finger comes down: what glides under it stops
        s->wheel_last = 0;
        s->caught = false;
        ui_pan_lost(ui);
        for (int i = 0; i < s->wheels.n; i++) {
            const WheelZone *z = &s->wheels.v[i];
            ScrollState *c = z->kind == WZ_SCROLL && z->layer == s->hot_layer && ui_zone_open(s, z, ui->mx, ui->my) ? ui_state_find(ui, ui_sub(z->id, 'S')) : NULL;
            if (!c || c->mode != SC_FLING) continue;
            c->mode = SC_REST;
            c->vel = 0;
            s->caught = true;
        }
        return;
    }
    if (!e.smooth && (e.mods & MOD_SHIFT) && e.dx == 0) { e.dx = e.dy; e.dy = 0; }
    bool fresh = t - s->wheel_last > .25 && !e.stop; // lifting the fingers after a rest belongs to what they moved
    s->wheel_last = t;
    if (fresh) { s->axis = 0; s->acc_x = s->acc_y = 0; }
    if (e.smooth) { // a swipe keeps the direction it began with
        s->acc_x += e.dx;
        s->acc_y += e.dy;
        if (!s->axis && fabsf(s->acc_x) + fabsf(s->acc_y) >= 3) {
            s->axis = fabsf(s->acc_x) > fabsf(s->acc_y) ? 2 : 1;
            e.dx = s->acc_x;
            e.dy = s->acc_y;
            fresh = true;
        } else if (!s->axis && !e.stop) return;
        if (s->axis == 1) e.dx = 0;
        if (s->axis == 2) e.dy = 0;
    }
    if (fresh || !e.smooth) {
        WheelZone *down = e.dy != 0 ? zone_for(ui, false, e.dy) : NULL, *side = e.dx != 0 ? zone_for(ui, true, 0) : NULL;
        s->wheel_target = down ? down->id : 0;
        s->pan_target = side ? side->id : 0;
        if (s->pan_open != s->pan_target || (s->pan_until > 0) == e.smooth) ui_pan_lost(ui);
    }
    WheelZone *w = NULL, *p = NULL;
    for (int i = 0; i < s->wheels.n; i++) {
        if (s->wheels.v[i].id == s->wheel_target && s->wheels.v[i].kind != WZ_SIDE) w = &s->wheels.v[i];
        if (s->wheels.v[i].id == s->pan_target && s->wheels.v[i].kind != WZ_SCROLL) p = &s->wheels.v[i];
    }
    if (w && w->kind == WZ_SCROLL) scroll_by(ui, w->id, &e, t);
    else if (w) s->free_dy += e.dy, s->free_speed = (float)speed_of(&e);
    if (p && p->kind == WZ_SIDE) {
        s->pan_dx += e.dx;
        s->pan_open = p->id;
        s->pan_until = e.smooth ? 0 : t + .3;
        if (e.stop) { s->pan_end = true; s->pan_open = 0; }
    }
    else if (p) s->free_dx += e.dx;
    if (e.stop) s->wheel_last = 0;
}
float ui_zoom_of(const Event *e) { return e->dy == 0 ? 1 : e->smooth || e->touch ? powf(1.0022f, -e->dy) : e->dy < 0 ? 1.08f : 1 / 1.08f; }
float ui_zoom(UI *ui, Id id, Rect r) {
    UIState *s = ui->s;
    vec_push(&s->wheels_new, ((WheelZone){id, s->layer, rect_and(r, ui_clip(ui)), WZ_ZOOM, s->covers_new.n}));
    const float by = s->zoom_target == id && s->zoom_by > 0 && !ui_covered(ui) ? s->zoom_by : 1;
    if (s->zoom_target == id) s->zoom_by = 0;
    return by;
}
float ui_pan_x(UI *ui, Id id, Rect r, PanEnd *end) {
    UIState *s = ui->s;
    vec_push(&s->wheels_new, ((WheelZone){id, s->layer, rect_and(r, ui_clip(ui)), WZ_SIDE, s->covers_new.n}));
    if (s->pan_open == id && ui_covered(ui)) ui_pan_lost(ui);
    bool mine = s->pan_target == id && !ui_covered(ui), lost = s->pan_lost == id;
    if (end) *end = lost ? PAN_LOST : mine && s->pan_end ? PAN_LIFTED : PAN_GOES;
    return mine ? s->pan_dx : 0;
}
bool ui_wheel(UI *ui, Rect r, float *dx, float *dy) {
    UIState *s = ui->s;
    Id id = ui_sub(hash_bytes(&r, sizeof r, s->layer), 'W');
    vec_push(&s->wheels_new, ((WheelZone){id, s->layer, rect_and(r, ui_clip(ui)), WZ_BOTH, s->covers_new.n}));
    float x = s->pan_target == id ? s->free_dx : 0, y = s->wheel_target == id ? s->free_dy : 0;
    if (dx) *dx = x;
    if (dy) *dy = y;
    if (x != 0) s->free_dx = 0;
    if (y != 0) s->free_dy = 0;
    return x != 0 || y != 0;
}

// ── Keys ────────────────────────────────────────────────────────
static WheelZone *key_zone(UI *ui) {
    UIState *s = ui->s;
    Id scope = LAYER_BASE, near = 0;
    for (int i = s->ov.n - 1; i >= 0; i--) {
        Overlay *o = s->ov.v[i];
        if (o->dead) continue;
        if (o->kind == OV_MENU) return NULL;
        if (o->kind == OV_POPUP && o->over_field) continue;
        scope = o->id;
        break;
    }
    int on = 0; // what has the focus lies on a cover, like a letter that is being written: nothing under that is meant
    for (int i = 0; i < s->stops.n; i++) {
        const Stop *t = &s->stops.v[i];
        if (!s->focus || t->id != s->focus) continue;
        near = t->scroll;
        for (int k = 0; k < t->covers && k < s->covers.n; k++) if (s->covers.v[k].layer == t->layer && inside(s->covers.v[k].r, t->r.x + t->r.w / 2, t->r.y + t->r.h / 2)) on = k + 1;
    }
    WheelZone *best = NULL;
    float score = 0;
    for (int i = 0; i < s->wheels.n; i++) {
        WheelZone *z = &s->wheels.v[i];
        ScrollState *c = z->kind == WZ_SCROLL && z->layer == scope ? ui_state_find(ui, ui_sub(z->id, 'S')) : NULL;
        if (!c || scroll_max(c) <= 0 || z->covers < on || ui_hidden(s, z->layer, z->covers, z->r)) continue;
        float v = z->r.w * z->r.h + (z->id == near ? 4e8f : 0) + (z->id == s->key_scroll ? 2e8f : 0) + (ui_zone_open(s, z, ui->mx, ui->my) ? 1e8f : 0);
        if (v > score) { score = v; best = z; }
    }
    return best;
}
void ui_scroll_keys(UI *ui) {
    UIState *s = ui->s;
    bool typing = ui_typing(ui);
    for (int i = 0; i < s->ev.n; i++) {
        Event *e = &s->ev.v[i];
        if (e->type == EV_BUTTON && e->down)
            for (int k = 0; k < s->wheels.n; k++)
                if (s->wheels.v[k].kind == WZ_SCROLL && s->wheels.v[k].layer == s->hot_layer && ui_zone_open(s, &s->wheels.v[k], ui->mx, ui->my)) s->key_scroll = s->wheels.v[k].id;
        if (e->type != EV_KEY || !e->down || (e->mods & ~MOD_SHIFT)) continue;
        bool back = e->mods & MOD_SHIFT;
        if (back && e->key != KEY_SPACE) continue;
        if (typing && e->key != KEY_PGUP && e->key != KEY_PGDN) continue;
        double by = 0, page = 0;
        switch (e->key) {
        case KEY_UP: by = -48; break;
        case KEY_DOWN: by = 48; break;
        case KEY_PGUP: page = -1; break;
        case KEY_PGDN: page = 1; break;
        case KEY_SPACE: page = back ? -1 : 1; break;
        case KEY_HOME: by = -1e9; break;
        case KEY_END: by = 1e9; break;
        default: continue;
        }
        WheelZone *z = key_zone(ui);
        ScrollState *c = z ? ui_state_find(ui, ui_sub(z->id, 'S')) : NULL;
        if (!c) continue;
        e->key = KEY_NONE;
        // A page keeps a little of what was there, so the eye finds its place
        ease_to(ui, c, (c->mode == SC_EASE ? c->target : c->pos) + by + page * MAX(c->view - 48, c->view * .5));
        ui_moving(ui);
    }
}

// ── Splitter ────────────────────────────────────────────────────
bool ui_let_go(UI *ui, Id id) { return id && ui->s->released == id; }
float ui_splitter(UI *ui, Id id, Rect r, float value, float lo, float hi) { return ui_splitter_to(ui, id, r, value, lo, hi, value); }
static float splitter(UI *ui, Id id, Rect r, float value, float lo, float hi, float standard, float way) { // way -1: what it makes larger lies at the right
    struct { float from; } *st = ui_state_ex(ui, ui_sub(id, 'x'), sizeof *st, 60, NULL);
    bool upright = r.h >= r.w; // moves sideways
    float mid = upright ? r.x + r.w / 2 : r.y + r.h / 2, grip = MAX(upright ? r.w : r.h, 9);
    Rect zone = upright ? rect(mid - grip / 2, r.y, grip, r.h) : rect(r.x, mid - grip / 2, r.w, grip);
    hi = MAX(lo, hi);
    Hit h = ui_hit_ex(ui, id, zone, true);
    vec_push(&ui->s->grabs_new, ((Grab){ui->s->layer, zone, false, ui->s->covers_new.n}));
    ui_focusable(ui, id, zone);
    ui_node(ui, id, zone, "splitter", "", "");
    AccessNode *a = ui_node_last(ui, id);
    if (a) { a->number = value; a->lo = lo; a->hi = hi; }
    if (h.pressed) st->from = value;
    if (h.held) {
        value = st->from + way * (upright ? ui->mx - ui->s->press_x : ui->my - ui->s->press_y);
        ui_track(ui);
    }
    if (h.double_clicked && !ui->s->released_moved) value = standard;
    if (ui->s->cancelled == id) value = st->from;
    bool keys = ui_ring(ui, id);
    if (keys) {
        ui_claim(ui, id, 2);
        for (int big = 0; big < 2; big++) {
            float step = big ? 64 : 16;
            int mods = big ? MOD_SHIFT : 0;
            if (ui_key_raw(ui, upright ? KEY_LEFT : KEY_UP, mods)) value -= way * step;
            if (ui_key_raw(ui, upright ? KEY_RIGHT : KEY_DOWN, mods)) value += way * step;
        }
        if (ui_key_raw(ui, KEY_HOME, 0)) value = lo;
        if (ui_key_raw(ui, KEY_END, 0)) value = hi;
    }
    if (ui_asked(ui, id, ASK_VALUE)) value = (float)ui->s->ask.number;
    if (h.hover || h.held) ui_cursor(ui, upright ? CUR_COL_RESIZE : CUR_ROW_RESIZE);
    float on = ui_anim(ui, id, h.held ? 1 : h.hover ? .6f : 0, .18f), w = keys ? 4 : 2;
    Rect line = upright ? rect(mid - w / 2, r.y, w, r.h) : rect(r.x, mid - w / 2, r.w, w);
    if (keys) dl_rect(ui->d, line, ui->t->accent_line == ui->t->accent ? ui->t->accent : ui->t->text, 1);
    else if (on > 0) dl_rect(ui->d, line, with_alpha(ui->t->text, .3f * on), 1);
    return CLAMP(value, lo, hi);
}
float ui_splitter_to(UI *ui, Id id, Rect r, float value, float lo, float hi, float standard) { return splitter(ui, id, r, value, lo, hi, standard, 1); }
float ui_splitter_right(UI *ui, Id id, Rect r, float value, float lo, float hi, float standard) { return splitter(ui, id, r, value, lo, hi, standard, -1); }
