// What lies over the window: popups, dialogs, toasts, tooltips and the thing
// being dragged. Popups and dialogs are recorded into lists of their own while
// the views run, and are laid over the window at the end of the frame.
#include "ui/ui_impl.h"

#define OUT .09f // seconds that something takes to leave

// ── The stack ───────────────────────────────────────────────────
Overlay *ui_ov_find(UI *ui, Id id) {
    UIState *s = ui->s;
    for (int i = s->ov.n - 1; i >= 0; i--) if (s->ov.v[i]->id == id && !s->ov.v[i]->dead) return s->ov.v[i];
    return NULL;
}
Overlay *ui_ov_top(UI *ui) {
    UIState *s = ui->s;
    for (int i = s->ov.n - 1; i >= 0; i--) if (!s->ov.v[i]->dead) return s->ov.v[i];
    return NULL;
}
int ui_layer_rank(UI *ui, Id layer) {
    UIState *s = ui->s;
    if (layer == LAYER_TOAST) return s->ov.n + 1;
    for (int i = 0; i < s->ov.n; i++) if (s->ov.v[i]->id == layer) return i + 1;
    return 0;
}
bool ui_ov_contains(const Overlay *o, float x, float y) {
    if (inside(o->r, x, y)) return true;
    for (int i = 0; i < o->nmore; i++) if (inside(o->more[i], x, y)) return true;
    return false;
}
// Is the anchor in the text field that has the focus? Then the popup is a list of completions
static bool anchored_in_field(UI *ui, Rect a) {
    UIState *s = ui->s;
    if (!ui_typing(ui)) return false;
    a = inset(a, -2, -2);
    for (int i = 0; i < s->stops_new.n; i++) if (s->stops_new.v[i].id == s->focus) return rect_and(s->stops_new.v[i].r, a).w > 0 && rect_and(s->stops_new.v[i].r, a).h > 0;
    for (int i = 0; i < s->stops.n; i++) if (s->stops.v[i].id == s->focus) return rect_and(s->stops.v[i].r, a).w > 0 && rect_and(s->stops.v[i].r, a).h > 0;
    return false;
}
// Where something of the window stands, in this frame if it has been drawn already, else in the last
static bool place_of(UI *ui, Id id, Id layer, Rect *r) {
    UIState *s = ui->s;
    for (int i = 0; i < s->stops_new.n; i++) if (s->stops_new.v[i].id == id && s->stops_new.v[i].layer == layer) { *r = s->stops_new.v[i].r; return true; }
    for (int i = 0; i < s->stops.n; i++) if (s->stops.v[i].id == id && s->stops.v[i].layer == layer) { *r = s->stops.v[i].r; return true; }
    for (int i = 0; i < s->zones_new.n; i++) if (s->zones_new.v[i].id == id && s->zones_new.v[i].layer == layer) { *r = s->zones_new.v[i].r; return true; }
    for (int i = 0; i < s->zones.n; i++) if (s->zones.v[i].id == id && s->zones.v[i].layer == layer) { *r = s->zones.v[i].r; return true; }
    return false;
}
// The smallest thing around the anchor
static void hold_on(UI *ui, Overlay *o) {
    UIState *s = ui->s;
    Rect a = o->anchor, r;
    o->hold = 0;
    if (a.w <= 0 || a.h <= 0) return; // a point, a line: a place of the window
    if (o->over_field) o->hold = s->focus;
    else {
        float least = 1e12f;
        for (int i = 0; i < s->zones_new.n + s->zones.n; i++) {
            const Zone *z = i < s->zones_new.n ? &s->zones_new.v[i] : &s->zones.v[i - s->zones_new.n];
            if (!z->solid || z->layer != o->layer_below || !z->id || z->r.w * z->r.h >= least) continue;
            if (a.x < z->r.x - 1 || a.y < z->r.y - 1 || a.x + a.w > z->r.x + z->r.w + 1 || a.y + a.h > z->r.y + z->r.h + 1) continue;
            least = z->r.w * z->r.h;
            o->hold = z->id;
        }
    }
    if (!place_of(ui, o->hold, o->layer_below, &r)) { o->hold = 0; return; }
    o->hold_r = r;
    o->hold_right = !o->over_field && r.x + r.w - a.x - a.w < a.x - r.x;
}
void ui_ov_follow(UI *ui, Overlay *o) {
    Rect r, was = o->hold_r;
    if (!o->hold || !place_of(ui, o->hold, o->layer_below, &r)) return;
    if (ui_near(o->anchor.w, was.w) && ui_near(o->anchor.h, was.h)) o->anchor.w = r.w, o->anchor.h = r.h; // the anchor is all of it
    o->anchor.x += o->hold_right ? r.x + r.w - was.x - was.w : r.x - was.x;
    o->anchor.y += r.y - was.y;
    o->hold_r = r;
}
Overlay *ui_ov_push(UI *ui, OvKind kind, Id id, Rect anchor) {
    UIState *s = ui->s;
    Overlay *old = ui_ov_find(ui, id);
    if (old) old->dead = true;
    int me = ui_layer_rank(ui, s->layer);
    for (int i = me; i < s->ov.n; i++) if (s->ov.v[i]->kind != OV_MODAL) s->ov.v[i]->dead = true; // one at a time
    Overlay *o = xcalloc(1, sizeof *o);
    *o = (Overlay){.kind = kind, .id = id, .layer_below = s->layer, .anchor = anchor, .born = s->frame, .seen = s->frame,
                   .since = ui_clock(), .focus = s->focus, .focus_vis = s->focus_vis, .d = dl_new()};
    o->over_field = kind == OV_POPUP && anchored_in_field(ui, anchor);
    hold_on(ui, o);
    vec_push(&s->ov, o);
    s->tip_blocked = true;
    ui_repaint(ui);
    return o;
}
void ui_ov_sweep(UI *ui, bool all) {
    UIState *s = ui->s;
    bool gone = false;
    for (int i = 0; i < s->ov.n && !all; i++) { // what it hangs from was drawn after it, and elsewhere: once more
        Rect r, *was = &s->ov.v[i]->hold_r;
        if (s->ov.v[i]->hold && place_of(ui, s->ov.v[i]->hold, s->ov.v[i]->layer_below, &r) && (!ui_near(r.x, was->x) || !ui_near(r.y, was->y) || !ui_near(r.w, was->w))) ui_moving(ui);
    }
    for (int i = 0; i < s->ov.n; i++) {
        Overlay *o = s->ov.v[i];
        // The view that would draw it is no longer there
        if (o->seen < s->frame && o->born < s->frame) o->dead = true;
        if (o->layer_below) {
            Overlay *below = ui_ov_find(ui, o->layer_below);
            if (!below) o->dead = true;
        }
    }
    for (int i = s->ov.n - 1; i >= 0; i--) {
        Overlay *o = s->ov.v[i];
        if (!o->dead && !all) continue;
        if (!all && o->keepable && !ui->reduce_motion) { // leaves as quietly as it came
            vec_push(&s->ghosts, ((Ghost){o->d, ui->now, i}));
            o->d = NULL;
        }
        // What has been opened over it meanwhile has the keyboard, and gives it back where this one would have
        Overlay *over = NULL;
        for (int k = i + 1; k < s->ov.n && !all && !over; k++) if (!s->ov.v[k]->dead && !s->ov.v[k]->over_field) over = s->ov.v[k];
        if (over) {
            over->focus = o->focus;
            over->focus_vis = o->focus_vis;
            if (s->focus && s->focus_layer == o->id) s->focus = 0;
        }
        // The focus goes back, unless it has moved to somewhere else since
        else if (!all && o->focus && (!s->focus || (s->focus_layer == o->id && s->focus != o->focus))) {
            s->focus = o->focus;
            s->focus_vis = o->focus_vis && s->kbd;
        } else if (!all && s->focus && s->focus_layer == o->id && s->focus != o->focus) s->focus = 0;
        if (o->d) dl_free(o->d);
        free(o);
        vec_del(&s->ov, i);
        gone = true;
    }
    if (gone && !all) ui_moving(ui);
}
void ui_overlay_free(UI *ui) {
    UIState *s = ui->s;
    ui_ov_sweep(ui, true);
    vec_free(&s->ov);
    for (int i = 0; i < s->ghosts.n; i++) dl_free(s->ghosts.v[i].d);
    vec_free(&s->ghosts);
    for (int i = 0; i < s->toasts.n; i++) { free(s->toasts.v[i].text); free(s->toasts.v[i].action); }
    vec_free(&s->toasts);
    vec_free(&s->toast_zones);
    vec_free(&s->aims);
    buf_free(&s->menu.query);
}

void ui_floating(UI *ui, Rect r, float radius) {
    const Theme *t = ui->t;
    dl_shadow(ui->d, r, radius, 28, 10, t->shadow);
    dl_shadow(ui->d, r, radius, 5, 1, with_alpha(t->shadow, .6f));
    dl_rect(ui->d, r, t->raised, radius);
    // An edge that catches a little light in the dark, a little shade in the light
    dl_border(ui->d, r, t->dark ? 0x17FFFFFF : 0x1217202C, radius, 1);
}
// How far something that opened at `since` has come: 0..1
static float arrival(UI *ui, double since, float seconds) {
    if (ui->reduce_motion) return 1;
    float t = (float)((ui->now - since) / seconds);
    if (t < 1) ui_moving(ui);
    return ui_ease(t);
}

// ── Popups ──────────────────────────────────────────────────────
void ui_popup_open(UI *ui, Id id, Rect anchor) {
    Overlay *o = ui_ov_find(ui, id);
    if (o && !o->close) { o->anchor = anchor; hold_on(ui, o); return; }
    ui_ov_push(ui, OV_POPUP, id, anchor);
}
void ui_popup_close(UI *ui, Id id) {
    Overlay *o = ui_ov_find(ui, id);
    if (o) { o->dead = true; ui_repaint(ui); }
}
bool ui_popup_is_open(UI *ui, Id id) {
    Overlay *o = ui_ov_find(ui, id);
    return o && !o->close;
}
// For the popups and dialogs of one frame
static void overlay_enter(UI *ui, Overlay *o, float in, float zx, float zy, float radius) {
    o->seen = ui->s->frame;
    o->esc_taken = o->esc_field = false;
    dl_begin(o->d, ui->w, ui->h, dl_scale(ui->s->base));
    ui_layer_enter(ui, o->id, o->d, o);
    dl_push_alpha(ui->d, in);
    if (in < 1) dl_push_zoom(ui->d, zx, zy, .965f + .035f * in);
    if (radius > 0) ui_floating(ui, o->r, radius);
    else dl_rect(ui->d, o->r, ui->t->raised, 0); // covers the window
    ui_push_clip(ui, o->r, radius);
}
static void overlay_leave(UI *ui) {
    UIState *s = ui->s;
    Overlay *o = s->ctx.n ? s->ctx.v[s->ctx.n - 1].ov : NULL;
    if (!o) return;
    // Esc, unless something inside wanted it or something lies above
    if (!o->esc_taken && !o->dead && ui_ov_top(ui) == o)
        for (int i = 0; i < s->ev.n; i++) {
            Event *e = &s->ev.v[i];
            if (e->type != EV_KEY || e->key != KEY_ESC || e->mods) continue;
            e->key = KEY_NONE;
            o->close = true;
        }
    if (o->kind == OV_POPUP && o->esc_field && !o->esc_taken) o->close = true;
    // The view of a dialog may change its mind and ask first: then this stays and the question comes over it. Otherwise
    // nobody draws it in the next frame, or with *open false
    if (o->close) {
        if (o->open) *o->open = o->close = false;
        else o->dead = true;
        ui_repaint(ui);
    }
    o->open = NULL;
    while (s->clips.n > s->ctx.v[s->ctx.n - 1].clips) ui_pop_clip(ui); // what a view left open, too
    ui_layer_leave(ui);
    // It may be shown for a moment after the view has freed what is on it: pictures that are not too large are copied
    o->keepable = dl_own_images(o->d, 1 << 19);
}
bool ui_popup_begin(UI *ui, Id id, float w, float h, Rect *body) {
    Overlay *o = ui_ov_find(ui, id);
    if (!o || o->kind != OV_POPUP) return false;
    if (o->close) { o->dead = true; ui_repaint(ui); return false; }
    ui_ov_follow(ui, o);
    Rect a = o->anchor;
    w = MIN(w, ui->w - 16);
    h = MIN(h, ui->h - 16);
    float gap = 6, below = ui->h - 8 - (a.y + a.h + gap), over = a.y - gap - 8;
    // Once open it stays on its side, unless it no longer fits there
    bool fits = o->above ? h <= over : h <= below;
    if (!o->r.w || !fits) o->above = h > below && over > below;
    float x = a.x + w > ui->w - 8 ? a.x + a.w - w : a.x, y = o->above ? a.y - gap - h : a.y + a.h + gap;
    o->r = rect(ui_snap(ui, CLAMP(x, 8, MAX(8, ui->w - 8 - w))), ui_snap(ui, CLAMP(y, 8, MAX(8, ui->h - 8 - h))), w, h);
    overlay_enter(ui, o, arrival(ui, o->since, .13f), CLAMP(a.x + a.w / 2, o->r.x, o->r.x + w), o->above ? o->r.y + h : o->r.y, 10);
    *body = o->r;
    return true;
}
void ui_popup_end(UI *ui) { overlay_leave(ui); }

// ── Dialogs ─────────────────────────────────────────────────────
static Overlay *modal_open(UI *ui, Id id, bool *open) { // NULL: it is shut
    UIState *s = ui->s;
    Overlay *o = ui_ov_find(ui, id);
    if (!*open) {
        if (o) { o->dead = true; ui_repaint(ui); }
        return NULL;
    }
    if (o) return o;
    o = ui_ov_push(ui, OV_MODAL, id, (Rect){0});
    // A field focused in the frame that opens the dialog is meant to be one inside it
    if (s->focus != s->focus_at_begin) { o->focus = s->focus_at_begin; o->focus_set = true; s->focus_layer = id; }
    else { s->focus = 0; s->focus_vis = false; }
    return o;
}
static void modal_enter(UI *ui, Overlay *o, bool *open, Rect *body) {
    o->open = open;
    ui_node(ui, o->id, o->r, "dialog", "", "");
    o->node = o->id;
    *body = o->r;
}
bool ui_drawer_begin(UI *ui, Id id, bool *open, Rect over, float w, bool right, Rect *body) {
    Overlay *o = modal_open(ui, id, open);
    if (!o) return false;
    o->focus_set = true; // no field is where one begins here
    const float in = .1f + .9f * arrival(ui, o->since, .18f); // never quite out of the window: what has the focus there is told at once
    o->r = rect(ui_snap(ui, right ? over.x + over.w - w * in : over.x - w * (1 - in)), over.y, w, over.h);
    overlay_enter(ui, o, 1, 0, 0, 0);
    ui_pop_clip(ui); // the shadow lies beside it
    dl_shadow(ui->d, o->r, 0, 28, 0, ui->t->shadow);
    dl_rect(ui->d, o->r, ui->t->raised, 0);
    ui_push_clip(ui, o->r, 0);
    modal_enter(ui, o, open, body);
    return true;
}
bool ui_modal_begin(UI *ui, Id id, bool *open, float w, float h, Rect *body) {
    Overlay *o = modal_open(ui, id, open);
    if (!o) return false;
    bool whole = w >= ui->w && h >= ui->h;
    w = whole ? ui->w : MIN(w, ui->w - 32);
    h = whole ? ui->h : MIN(h, ui->h - 32);
    o->r = rect(ui_snap(ui, (ui->w - w) / 2), ui_snap(ui, (ui->h - h) * .44f), ui_snap(ui, w), ui_snap(ui, h));
    overlay_enter(ui, o, arrival(ui, o->since, .16f), ui->w / 2, o->r.y + h / 2, whole ? 0 : 14);
    modal_enter(ui, o, open, body);
    return true;
}
void ui_modal_end(UI *ui) {
    UIState *s = ui->s;
    Overlay *o = s->ctx.n ? s->ctx.v[s->ctx.n - 1].ov : NULL;
    if (o && !o->focus_set && !s->focus) { // the first text field is where one begins
        for (int i = 0; i < s->stops_new.n; i++)
            if (s->stops_new.v[i].layer == o->id && ui_is_text(ui, s->stops_new.v[i].id)) { ui_set_focus(ui, s->stops_new.v[i].id, false); break; }
    }
    if (o) o->focus_set = true;
    overlay_leave(ui);
}
enum { ANSWER_GAP = 10 };
static float answer_w(UI *ui, const Choice *a) { return MAX(80, ui_button_width(ui, IC_NONE, a->label, a->flags)); }
float ui_answers_width(UI *ui, const Choice *v, int n) {
    float w = (float)(n - 1) * ANSWER_GAP;
    for (int i = 0; i < n; i++) w += answer_w(ui, &v[i]);
    return w;
}
float ui_answers_height(UI *ui, const Choice *v, int n, float w, float h) { return ui_answers_width(ui, v, n) > w + .5f ? (float)n * h + (float)(n - 1) * 8 : h; }
bool ui_enter_is(UI *ui, Id id) {
    const UIState *s = ui->s;
    const Overlay *o = s->ctx.n ? s->ctx.v[s->ctx.n - 1].ov : NULL;
    if (!o || ui_typing(ui)) return false;
    if (o->born == s->frame) { if (s->kbd && !s->focus) ui_set_focus(ui, id, true); return false; } // the key that opened it is not its answer
    return !s->focus_vis && ui_key_raw(ui, KEY_ENTER, 0);
}
int ui_answers(UI *ui, const Choice *v, int n, Rect r, float h) {
    float all = ui_answers_width(ui, v, n), x = r.x + r.w - all, y = r.y;
    bool under = all > r.w + .5f;
    int got = -1;
    for (int i = 0; i < n; i++) if ((v[i].flags & (BTN_PRIMARY | BTN_DANGER | BTN_DISABLED)) == BTN_PRIMARY) { if (ui_enter_is(ui, v[i].id)) got = i; break; }
    for (int i = 0; i < n; i++) {
        float w = under ? r.w : answer_w(ui, &v[i]);
        if (ui_button(ui, v[i].id, rect(under ? r.x : x, y, w, h), IC_NONE, v[i].label, v[i].flags)) got = i;
        if (under) y += h + 8; else x += w + ANSWER_GAP;
    }
    return got;
}
int ui_confirm(UI *ui, Id id, bool *open, const char *title, const char *text, const char *yes, bool danger) { return ui_confirm_ex(ui, id, open, title, text, yes, NULL, danger); }
int ui_confirm_ex(UI *ui, Id id, bool *open, const char *title, const char *text, const char *yes, const char *no, bool danger) {
    if (!*open) return 0;
    const float pad = 24;
    if (!no) no = ui_tr("Cancel");
    ui_push_id(ui, id);
    const Choice v[] = {{ID("no"), no, 0}, {ID("yes"), yes, danger ? BTN_PRIMARY | BTN_DANGER : BTN_PRIMARY}};
    ui_pop_id(ui);
    float w = MIN(MAX(400, 40 + ui_answers_width(ui, v, 2)), ui->w - 32), ah = ui_answers_height(ui, v, 2, w - 40, 32), tw = w - 2 * pad, lh = roundf(19 * ui->text_scale), title_lh = roundf(22 * ui->text_scale);
    float hh = dl_paragraph(NULL, ui_type(ui, T_HEAD), rect(0, 0, tw, 0), title_lh, 0, 0, title, -1);
    float th = text && *text ? 8 + dl_paragraph(NULL, ui_type(ui, T_BODY), rect(0, 0, tw, 0), lh, 0, 0, text, -1) : 0;
    Rect b;
    bool was = ui_ov_find(ui, id) != NULL;
    if (!ui_modal_begin(ui, id, open, w, ceilf(pad + hh + th + 24 + ah + 20), &b)) return *open ? 0 : 2;
    ui_push_id(ui, id);
    int res = 0;
    dl_paragraph(ui->d, ui_type(ui, T_HEAD), rect(b.x + pad, b.y + pad, tw, hh), title_lh, 0, ui->t->text, title, -1);
    if (th > 0) dl_paragraph(ui->d, ui_type(ui, T_BODY), rect(b.x + pad, b.y + pad + hh + 8, tw, th), lh, 0, ui->t->text2, text, -1);
    ui_access(ui, id, b, "dialog", title, text);
    // Return does what was asked for, except when that cannot be taken back: then it takes a deliberate Tab
    if (!was && ui->s->kbd) ui_set_focus(ui, v[!danger].id, true);
    int said = ui_answers(ui, v, 2, rect(b.x + 20, b.y + b.h - 20 - ah, b.w - 40, ah), 32);
    if (said >= 0) res = said ? 1 : 2;
    if (!res && was && !ui->s->focus_vis && ui_key_raw(ui, KEY_ENTER, 0)) res = danger ? 2 : 1;
    ui_pop_id(ui);
    ui_modal_end(ui);
    if (!*open) return 2;
    if (res) {
        *open = false;
        ui_popup_close(ui, id);
    }
    return res;
}

// ── Toasts ──────────────────────────────────────────────────────
#define TOAST_S 6.f
#define TOAST_MAX 3
#define TOAST_LINES 6

float ui_reading(const char *text) {
    int letters = 0;
    for (const char *c = text; *c; c++) letters += (*c & 0xC0) != 0x80;
    return MAX(TOAST_S, .07f * (float)letters);
}
static float toast_high(UI *ui, const Toast *o);
static Toast *toast_add(UI *ui, Id key, const char *text, const char *action, void (*fn)(void *), void *user) {
    UIState *s = ui->s;
    for (int i = 0; i < s->toasts.n && !key && !action && !fn; i++) { // the same once more says nothing new: "Imported" for each of five files would only cover the list
        Toast *t = &s->toasts.v[i];
        if (t->leaving || t->key || t->action || t->fn || t->progress >= 0 || strcmp(t->text, text)) continue;
        t->left = t->total = ui_reading(text);
        ui_repaint(ui);
        return t;
    }
    for (int i = 0; i < s->toasts.n; i++) {
        Toast *t = &s->toasts.v[i];
        int live = 1;
        for (int k = 0; k < s->toasts.n; k++) live += !s->toasts.v[k].leaving && s->toasts.v[k].serial > t->serial;
        if (!t->leaving && live >= TOAST_MAX && t->progress < 0 && !t->key) { t->leaving = true; t->leave_at = ui_clock(); }
    }
    // What stands stays where it is, for somebody may be about to press it: a new one comes above the others, or into a gap that one has left
    int at = 0, gaps = 0;
    float room = 0;
    bool free_ = true; // nothing there that anybody could mean
    for (int i = 0; i < s->toasts.n; i++) gaps += s->toasts.v[i].gap, free_ &= s->toasts.v[i].leaving && !s->toasts.v[i].action;
    for (int i = s->toasts.n - 1; i > 0 && !at; i--) {
        const Toast *t = &s->toasts.v[i];
        if (!t->gap || (gaps < 2 && ui_clock() - t->leave_at < .5) || toast_high(ui, &(Toast){.text = (char *)text, .action = (char *)action, .key = key, .progress = -1}) > t->room) continue; // not at once, for who means the one that has just gone is not to hit this one; but the stack does not climb up the window either
        at = i, room = t->room;
        vec_del(&s->toasts, i);
    }
    if (free_) at = s->toasts.n;
    vec_push(&s->toasts, ((Toast){0}));
    memmove(s->toasts.v + at + 1, s->toasts.v + at, (size_t)(s->toasts.n - 1 - at) * sizeof *s->toasts.v);
    s->toasts.v[at] = ((Toast){.key = key, .text = xstrdup(text), .action = action ? xstrdup(action) : NULL, .fn = fn, .user = user,
                                  .left = ui_reading(text), .progress = -1, .serial = ++s->toast_serial, .leave_at = ui_clock(), .room = room});
    ui_a11y_say(text);
    ui_repaint(ui);
    return &s->toasts.v[at];
}
void ui_toast(UI *ui, const char *text, const char *action, void (*fn)(void *), void *user) {
    if (ui && text) toast_add(ui, 0, text, action, fn, user);
}
static void toast_stood(UI *ui, const Toast *t) { ui->s->toasts_stood[ui->s->n_stood++ % COUNT(ui->s->toasts_stood)] = t->serial; }
u64 ui_toast_kept(UI *ui, const char *text) { return ui && text ? toast_add(ui, 0, text, NULL, NULL, NULL)->serial : 0; }
ToastFate ui_toast_fate(UI *ui, u64 no) {
    for (int i = 0; i < COUNT(ui->s->toasts_stood); i++) if (ui->s->toasts_stood[i] == no) return TOAST_STOOD;
    for (int i = 0; i < ui->s->toasts.n; i++) if (ui->s->toasts.v[i].serial == no && !ui->s->toasts.v[i].leaving) return TOAST_WAITS;
    return TOAST_LOST;
}
void ui_toast_for(UI *ui, const char *text, const char *action, double seconds, void (*fn)(void *), void *user) {
    if (!ui || !text) return;
    Toast *t = toast_add(ui, 0, text, action, fn, user);
    t->left = t->total = (float)CLAMP(seconds, .5, 3600);
}
bool ui_toast_reword(UI *ui, const char *text, double seconds, void (*fn)(void *), const void *user) {
    for (int i = 0; ui && text && fn && i < ui->s->toasts.n; i++) {
        Toast *t = &ui->s->toasts.v[i];
        if (t->fn != fn || t->user != user || t->leaving || !t->action) continue;
        if (strcmp(t->text, text)) free(t->text), t->text = xstrdup(text), ui_a11y_say(text);
        t->left = seconds > 0 ? (float)CLAMP(seconds, .5, 3600) : ui_reading(text), t->total = seconds > 0 ? t->left : 0;
        ui_repaint(ui);
        return true;
    }
    return false;
}
static void toasts_drop(UI *ui, void (*fn)(void *), bool all, const void *user) {
    if (!ui || !fn) return;
    for (int i = 0; i < ui->s->toasts.n; i++) {
        Toast *t = &ui->s->toasts.v[i];
        if (t->fn != fn || t->leaving || (!all && t->user != user)) continue;
        t->leaving = true;
        t->leave_at = ui_clock();
        ui_repaint(ui);
    }
}
void ui_toasts_clear(UI *ui) {
    if (!ui) return;
    UIState *s = ui->s;
    for (int i = s->toasts.n; i-- > 0;) { free(s->toasts.v[i].text); free(s->toasts.v[i].action); vec_del(&s->toasts, i); }
    ui_repaint(ui);
}
void ui_toast_drop(UI *ui, void (*fn)(void *)) { toasts_drop(ui, fn, true, NULL); }
void ui_toast_drop_one(UI *ui, void (*fn)(void *), const void *user) { toasts_drop(ui, fn, false, user); }
void ui_toast_progress(UI *ui, Id key, const char *text, float v) {
    if (!ui) return;
    UIState *s = ui->s;
    Toast *t = NULL;
    for (int i = 0; i < s->toasts.n; i++) if (s->toasts.v[i].key == key && key && !s->toasts.v[i].leaving) t = &s->toasts.v[i];
    if (!t) {
        if (v >= 1) return;
        t = toast_add(ui, key, text ? text : "", NULL, NULL, NULL);
        t->progress = 0;
    }
    if (v >= 2) {
        t->key = 0;
        t->leaving = true;
        t->leave_at = ui_clock();
        ui_repaint(ui);
        return;
    }
    if (text && !str_eq(text, t->text)) { free(t->text); t->text = xstrdup(text); }
    if (v >= 1) { ui_a11y_say(t->text); t->progress = 1; t->key = 0; t->left = 2; }
    else t->progress = v < 0 ? -2 : v; // -2: working, length unknown
    ui_repaint(ui);
}
void ui_toast_progress_stop(UI *ui, Id key, const char *text, float v, const char *action, void (*fn)(void *)) {
    if (!ui) return;
    ui_toast_progress(ui, key, text, v);
    for (int i = 0; i < ui->s->toasts.n; i++) {
        Toast *t = &ui->s->toasts.v[i];
        if (t->key != key || t->leaving || str_eq(t->action, action)) continue;
        free(t->action);
        t->action = action ? xstrdup(action) : NULL, t->fn = fn;
    }
}
typedef struct { bool lead; float bw, tw, th, w, h, lh, foot; } ToastSize; // foot: the button stands below the words
void ui_toast_area(UI *ui, Rect r) {
    if (r.w < 240 || r.h < 80) return; // no room there
    ui->s->toast_area = r;
    ui->s->toast_area_set = true;
}
static Rect toast_area(UI *ui) { return ui->s->toast_area_set ? ui->s->toast_area : rect(0, 0, ui->w, ui->h); }
static ToastSize toast_size(UI *ui, const Toast *o) {
    TextStyle st = ui_type(ui, T_BODY);
    ToastSize z = {.lead = o->key || o->progress >= 0 || o->total > 0, .lh = roundf(18 * ui->text_scale)};
    z.bw = o->action ? ui_button_width(ui, IC_NONE, o->action, BTN_SMALL | BTN_QUIET) : 0;
    float most = MIN(420 * MAX(1, ui->text_scale), toast_area(ui).w - 32 - 28 - (z.lead ? 26 : 0) - (o->action ? z.bw + 8 : 0));
    z.tw = ceilf(text_width_l(ui->d, st, o->text, -1)) + 1;
    if (z.tw > most) { z.tw = most; z.th = dl_paragraph(NULL, st, rect(0, 0, z.tw, 0), z.lh, TOAST_LINES, 0, o->text, -1); }
    if (o->action && z.th > 3 * z.lh) { // large text in a narrow window: beside the button there would be room for a word or two in a line
        z.tw = most + z.bw + 8, z.foot = 32;
        z.th = dl_paragraph(NULL, st, rect(0, 0, z.tw, 0), z.lh, TOAST_LINES, 0, o->text, -1);
    }
    z.h = MAX(40, z.th + 22) + z.foot;
    z.w = 14 + (z.lead ? 26 : 0) + z.tw + (o->action && z.foot <= 0 ? 12 + z.bw + 6 : 14);
    return z;
}
bool ui_toast_fits(UI *ui, const char *text, const char *action) { // nothing of it would be cut
    const Toast o = {.text = (char *)text, .action = (char *)action, .progress = -1};
    const ToastSize z = toast_size(ui, &o);
    return z.th <= 0 || dl_paragraph(NULL, ui_type(ui, T_BODY), rect(0, 0, z.tw, 0), z.lh, 0, 0, text, -1) <= z.th;
}
// Where the stack stands: at the foot of its area, unless a popup or a menu is open there. What one has just opened is what
// one wants to use, so the stack goes above it, or beside it where there is no room. Nor does it lie on a button that acts (420):
// then it stands at the nearest height where it covers none
static bool meets(Rect a, Rect b) { return a.x < b.x + b.w && b.x < a.x + a.w && a.y < b.y + b.h && b.y < a.y + a.h; }
typedef Vec(Rect) Rects;
static bool is_control(const char *role) {
    static const char *const roles[] = {"button", "switch", "checkbox", "combobox", "radio", "slider"};
    for (int i = 0; i < COUNT(roles); i++) if (str_eq(role, roles[i])) return true;
    return false;
}
static bool acts(UI *ui, Rects *out) { // what can be pressed in this frame; true: something scrolls just now, and only what stands is there
    UIState *s = ui->s;
    int top = -1; // what lies under a dialog cannot
    for (int i = 0; i < s->ov.n; i++) if (s->ov.v[i]->kind == OV_MODAL && !s->ov.v[i]->dead && s->ov.v[i]->seen == s->frame) top = i;
    u64 where = 1;
    int stand = 0;
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < s->nodes.n; i++) {
            const AccessNode *a = &s->nodes.v[i];
            if ((a->scroll != 0) != pass || a->passing || a->r.h > 64 * ui->text_scale || !is_control(a->role)) continue; // a whole day or a letter is no button in this sense
            bool seen = top < 0, menu = false;
            for (int k = 0; k < s->ov.n; k++) menu |= s->ov.v[k]->kind == OV_MENU && s->ov.v[k]->id == a->layer;
            if (menu) continue;
            for (int k = MAX(top, 0); k < s->ov.n && !seen; k++) seen = s->ov.v[k]->id == a->layer;
            if (!seen) continue;
            if (pass) where = where * 31 + a->id + (u64)(i64)(a->r.y * 4) * 7;
            vec_push(out, inset(a->r, -4, -4));
        }
        if (!pass) stand = out->n;
    }
    if (where != s->toast_scrolled) s->toast_scrolled = where, s->toast_since = ui->now;
    const double rest = s->toast_since + .3 - ui->now;
    if (rest <= 0 || s->toast_at.w <= 0) return false;
    ui_repaint_in(ui, rest + .01); // the stack would hop from gap to gap: it goes when that is over
    out->n = stand;
    return true;
}
static float covered(Rect at, const Rects *v) {
    float sum = 0;
    for (int i = 0; i < v->n; i++) if (meets(at, v->v[i])) { const Rect c = rect_and(at, v->v[i]); sum += c.w * c.h; }
    return sum;
}
static Rect off_buttons(UI *ui, Rect home) {
    UIState *s = ui->s;
    Rects v = {0};
    const bool scrolls = acts(ui, &v);
    for (int i = 0; i < s->ov.n; i++) { // nor onto the popup that it has just gone away from
        const Overlay *o = s->ov.v[i];
        if (o->dead || o->kind != OV_POPUP || o->seen != s->frame) continue; // a menu lies over it, and is gone in a moment
        for (int k = -1; k < o->nmore; k++) if ((k < 0 ? o->r : o->more[k]).w > 0) vec_push(&v, k < 0 ? o->r : o->more[k]);
    }
    Rect best = home;
    float least = covered(home, &v);
    // One move is enough: it stays where it has gone, as long as that is free. And while the pointer is on it, in any case:
    // Undo does not slip away from under it
    const Rect was = {s->toast_at.x + (s->toast_at.w - home.w) / 2, s->toast_at.y + s->toast_at.h - home.h, home.w, home.h};
    const bool can = s->toast_at.w > 0 && was.x >= 0 && was.x + was.w <= ui->w && was.y >= 8 && was.y + was.h <= ui->h;
    if (can && (s->hot_layer == LAYER_TOAST || s->toast_pressed || ((least > 0 || scrolls) && covered(was, &v) <= 0))) best = was;
    else for (int i = 0; i < 2 * v.n && covered(home, &v) > 0; i++) {
        Rect at = home;
        at.y = i % 2 ? v.v[i / 2].y + v.v[i / 2].h : v.v[i / 2].y - home.h;
        if (at.y < 8 || at.y + at.h > ui->h - 8) continue;
        const float c = covered(at, &v);
        if (c < least || (c == least && fabsf(at.y - home.y) < fabsf(best.y - home.y))) best = at, least = c;
    }
    vec_free(&v);
    return best;
}
static Rect toast_place(UI *ui, float w, float h) {
    const UIState *s = ui->s;
    const Rect room = toast_area(ui);
    const float gap = 8;
    Rect at = {room.x + (room.w - w) / 2, room.y + room.h - 20 - h, w, h};
    for (int i = 0; i < s->ov.n; i++) {
        const Overlay *o = s->ov.v[i];
        if (o->dead || o->kind != OV_POPUP || o->seen != s->frame) continue; // a menu lies over it, and is gone in a moment
        for (int k = -1; k < o->nmore; k++) {
            const Rect it = inset(k < 0 ? o->r : o->more[k], -gap, -gap);
            if (it.w <= 2 * gap || !meets(at, it)) continue;
            if (it.y - h >= gap) at.y = it.y - h;
            else if (it.x - w >= gap) at.x = it.x - w;
            else if (it.x + it.w + w <= ui->w - gap) at.x = it.x + it.w;
        }
    }
    return off_buttons(ui, at);
}
// The stack goes to another place when what lies under it can be pressed again. Nobody sees that coming, and a finger that is on its way to a button comes down where that
// stood: for a moment such a press still means that button, unless another one stands there by then
bool ui_toast_aimed(UI *ui, float *x, float *y, bool down) {
    enum { MOMENT = 400 }; // milliseconds: longer than it takes to see it and to stop
    UIState *s = ui->s;
    u64 serial = down ? 0 : s->toast_pressed;
    const double now = ui_clock();
    for (int i = s->aims.n; i-- > 0 && down && !serial;) if (now - s->aims.v[i].since < MOMENT / 1000. && inside(s->aims.v[i].from, *x, *y)) {
        bool other = false;
        for (int k = 0; k < s->toasts.n; k++) other |= !s->toasts.v[k].leaving && inside(s->toasts.v[k].button, *x, *y);
        if (!other) serial = s->aims.v[i].serial;
    }
    for (int k = 0; k < s->toasts.n && down && !serial; k++) if (!s->toasts.v[k].leaving && inside(s->toasts.v[k].button, *x, *y)) { s->toast_pressed = s->toasts.v[k].serial; return false; } // right on it: it may move before he lets go, for it says something else by then
    s->toast_pressed = down ? serial : 0;
    for (int k = 0; serial && k < s->toasts.n; k++) if (s->toasts.v[k].serial == serial && !s->toasts.v[k].leaving && s->toasts.v[k].button.w > 0) {
        if (!down && s->moved) return false; // drawn away from it: not meant after all
        *x = s->toasts.v[k].button.x + s->toasts.v[k].button.w / 2, *y = s->toasts.v[k].button.y + s->toasts.v[k].button.h / 2;
        return true;
    }
    s->toast_pressed = 0;
    return false;
}
static float toast_high(UI *ui, const Toast *o) { return toast_size(ui, o).h; }
static float tall(UI *ui, const Toast *o) { return o->gap ? o->room : MAX(toast_size(ui, o).h, o->room); } // with the room that it took over
static bool has_gone(const UI *ui, const Toast *o) { return o->leaving && (ui->reduce_motion || (ui->now - o->leave_at) / .15 >= 1); }
static Then draw_toasts(UI *ui) { // what was pressed on one: to be called when the frame is composed
    UIState *s = ui->s;
    const Theme *t = ui->t;
    bool over = s->hot_layer == LAYER_TOAST;
    void (*call)(void *) = NULL;
    void *call_with = NULL;
    s->toast_zones.n = 0;
    s->layer = LAYER_TOAST;
    // A stack shares one width; one that leaves has no say, else the buttons would jump once it is gone
    float wide = 0, high = 0;
    for (int i = s->toasts.n; i-- > 0;) { // one that has gone leaves a gap while others stand above it: they would have to move else
        Toast *o = &s->toasts.v[i];
        if (!o->gap && has_gone(ui, o)) o->room = tall(ui, o), o->gap = true, o->button = (Rect){0}, free(o->text), free(o->action), o->text = o->action = NULL, ui_moving(ui);
    }
    bool buttons = false, gaps = false; // without any they may close up, and when nobody is on the way to one: the pointer has come to rest somewhere else
    for (int i = 0; i < s->toasts.n; i++) buttons |= !s->toasts.v[i].leaving && s->toasts.v[i].action, gaps |= s->toasts.v[i].gap;
    const double rest = s->pointed + .5 - ui_clock();
    if (!over && !s->toast_pressed && rest <= 0) buttons = false; else if (gaps && rest > 0) ui_repaint_in(ui, rest + .01);
    for (int i = 0; i < s->toasts.n;) if (s->toasts.v[i].gap && (!i || !buttons)) vec_del(&s->toasts, i); else i++;
    for (int i = 0; i < s->toasts.n; i++) {
        if (!s->toasts.v[i].leaving) wide = MAX(wide, toast_size(ui, &s->toasts.v[i]).w);
        if (!s->toasts.v[i].leaving || s->toasts.v[i].gap) high += tall(ui, &s->toasts.v[i]) + (high > 0 ? 8 : 0);
    }
    Rect stand = high > 0 ? toast_place(ui, wide, high) : s->toast_at;
    float y = stand.y + stand.h;
    y = stand.y + stand.h;
    s->toast_at = high > 0 ? stand : (Rect){0};
    while (s->aims.n && ui->now - s->aims.v[0].since > 1) vec_del(&s->aims, 0);
    for (int i = s->toasts.n - 1; i >= 0; i--) {
        Toast *o = &s->toasts.v[i];
        if (o->gap) { y -= o->room + 8; continue; }
        bool working = o->key != 0;
        if (!o->placed) { o->placed = true; o->leave_at = ui->now; } // leave_at: when it arrived, until it leaves
        else if (!o->leaving && !working && (!over || o->total > 0)) o->left -= (float)(ui->now - s->swept_toasts);
        if (!o->leaving && !working && o->left <= 0) { o->leaving = true; o->leave_at = ui->now; toast_stood(ui, o); }
        float out = o->leaving ? (float)((ui->now - o->leave_at) / .15) : 0;
        Id id = ui_sub(o->serial, 'T');
        TextStyle st = ui_type(ui, T_BODY);
        ToastSize z = toast_size(ui, o);
        float tw = z.tw, th = z.th, lh = z.lh, h = z.h, bw = z.bw, w = o->leaving ? MAX(wide, z.w) : wide;
        y -= tall(ui, o);
        float in = arrival(ui, o->leaving ? 0 : o->leave_at, .18f), at = stand.y + stand.h + ui_spring(ui, id, y - stand.y - stand.h); // they glide past each other; a new place they do not fly to
        // Only the picture glides: for the pointer it is where it will come to rest, so that no press slips off its button
        Rect r = rect(ui_snap(ui, stand.x + (stand.w - w) / 2), ui_snap(ui, y), w, h);
        dl_push_offset(ui->d, 0, ui_snap(ui, at - y + (1 - in) * 14));
        y -= 8;
        if (o->leaving) ui_moving(ui);
        dl_push_alpha(ui->d, in * (1 - ui_ease(out)));
        ui_floating(ui, r, 10);
        float x = r.x + 14;
        if (z.lead) {
            if (o->total > 0) {
                float cy = r.y + h / 2, left = MAX(o->left, 0);
                char num[8];
                snprintf(num, sizeof num, "%d", (int)MIN(ceilf(left), 99));
                dl_arc(ui->d, x + 8, cy, 10, 1.5f, 0, 1, with_alpha(t->text, .16f));
                if (left > 0) dl_arc(ui->d, x + 8, cy, 10, 1.5f, ui->reduce_motion ? 1 - ceilf(left) / o->total : 1 - left / o->total, 1, t->text);
                dl_label(ui->d, ui_type_w(ui, T_TINY, 500), rect(x - 2, r.y, 20, h), 0, t->text2, num, -1);
                if (!o->leaving) ui_repaint_in(ui, ui->reduce_motion ? left - floorf(left) + .01 : 1 / 30.0); // a slow ring needs no more
            } else if (!working) dl_icon(ui->d, IC_CHECK, x - 1, r.y + h / 2 - 8, 16, t->ok);
            else if (o->progress < 0) ui_spinner(ui, x + 7, r.y + h / 2, 7, t->text);
            else {
                dl_arc(ui->d, x + 7, r.y + h / 2, 7, 2, 0, 1, with_alpha(t->text, .16f));
                if (o->progress > 0) dl_arc(ui->d, x + 7, r.y + h / 2, 7, 2, 0, ui_anim(ui, ui_sub(id, 'v'), CLAMP(o->progress, 0, 1), .2f), t->text);
            }
            x += 26;
        }
        if (th > 0) dl_paragraph(ui->d, st, rect(x, r.y + (h - z.foot - th) / 2, tw, th), lh, TOAST_LINES, t->text, o->text, -1);
        else ui_text(ui, rect(x, r.y, tw + 2, h), T_BODY, t->text, -1, o->text);
        if (!o->leaving) {
            vec_push(&s->toast_zones, ((Zone){id, LAYER_TOAST, r, false, false}));
            Hit hit = ui_hit_ex(ui, id, r, true);
            const Rect button = o->action ? rect(r.x + w - bw - 6, z.foot > 0 ? r.y + h - 34 : r.y + (h - 28) / 2, bw, 28) : (Rect){0};
            if (o->at.w > 0 && (fabsf(button.x - o->button.x) > 1 || fabsf(button.y - o->button.y) > 1)) {
                if (o->button.w > 0) vec_push(&s->aims, ((Aim){o->button, o->serial, ui_clock()}));
            }
            o->at = r, o->button = button;
            bool go = o->action && ui_button(ui, ui_sub(id, 'b'), button, IC_NONE, o->action, BTN_SMALL | BTN_QUIET);
            if (go) { call = o->fn; call_with = o->user; }
            if (go || (hit.clicked && !working)) { o->leaving = true; o->leave_at = ui->now; toast_stood(ui, o); ui_moving(ui); }
            else if (!working && (!over || o->total > 0)) ui_repaint_in(ui, MAX(o->left, .01));
        }
        ui_node(ui, id, r, "alert", o->text, "");
        dl_pop_alpha(ui->d);
        dl_pop_offset(ui->d);
    }
    s->swept_toasts = ui->now;
    s->layer = LAYER_BASE;
    return (Then){call, call_with};
}

// ── Tooltips ────────────────────────────────────────────────────
#define TIP_DELAY .5
#define TIP_WARM .35 // so soon after another one there is no wait

void ui_tooltip(UI *ui, Id id, Rect r, const char *text) {
    UIState *s = ui->s;
    if (!text || !*text) return;
    AccessNode *a = ui_access_wanted(ui) ? ui_node_last(ui, id) : NULL;
    if (a) {
        const char *bar = strchr(text, '|'), *line = strchr(text, '\n'); // "Snooze", and why it cannot be done
        if (line) a->hint = arena_strndup(&ui->frame, line + 1, strlen(line + 1));
        else if (bar && bar[1]) a->hint = ui_key_text(ui, bar + 1);
        else if (!str_eq(text, a->name)) a->hint = arena_strndup(&ui->frame, text, strlen(text));
    }
    bool over = ui_hover_ex(ui, id, r, false, false) && (!s->active || s->active == id);
    if (!over && !(ui_ring(ui, id) && !s->tip_new)) return;
    s->tip_new = id;
    s->tip_r = r;
    snprintf(s->tip_text, sizeof s->tip_text, "%s", text);
}
static void tip_box(UI *ui, const char *all, Rect a, float alpha, Id node) { // node 0: it is on its way out
    const char *bar = strchr(all, '|'), *combo = bar && bar[1] ? bar + 1 : NULL;
    int n = bar ? (int)(bar - all) : (int)strlen(all);
    char *text = arena_strndup(&ui->frame, all, (size_t)n);
    TextStyle st = ui_type(ui, T_SMALL);
    float kw = combo ? ui_keycaps(ui, -1e4f, -1e4f, 18, -1, combo) : 0;
    const char *line = strchr(text, '\n');
    const float grown = MAX(1, ui->text_scale), lh = roundf(17 * grown);
    float tw = ceilf(line ? MAX(text_width_l(ui->d, st, text, (int)(line - text)), text_width_l(ui->d, st, line + 1, -1)) : text_width_l(ui->d, st, text, n)) + 1, most = MIN(320 * grown, ui->w - 36 - kw), th = 0;
    if (tw > most || line) { tw = MIN(tw, most); th = dl_paragraph(NULL, st, rect(0, 0, tw, 0), lh, 6, 0, text, n); }
    float h = MAX(28, th + 12), w = 10 + tw + (combo ? 8 + kw + 5 : 10);
    Rect r = rect(a.x + a.w / 2 - w / 2, a.y + a.h + 6, w, h);
    if (r.y + h > ui->h - 6) r.y = a.y - h - 6;
    r.x = ui_snap(ui, CLAMP(r.x, 6, MAX(6, ui->w - 6 - w)));
    r.y = ui_snap(ui, MAX(6, r.y));
    dl_push_alpha(ui->d, alpha);
    ui_floating(ui, r, 6);
    if (th > 0) dl_paragraph(ui->d, st, rect(r.x + 10, r.y + 6, tw, th), lh, 6, ui->t->text, text, n);
    else ui_text(ui, rect(r.x + 10, r.y, tw + 1, h), T_SMALL, ui->t->text, -1, text);
    if (combo) ui_keycaps(ui, r.x + w - 5, r.y + h / 2 - 9, 18, 1, combo);
    if (node) ui_node(ui, ui_sub(node, 'i'), r, "tooltip", text, combo);
    dl_pop_alpha(ui->d);
}
static void draw_tip(UI *ui) {
    UIState *s = ui->s;
    bool was = s->tip_shown;
    if (s->tip_new != s->tip_id) {
        if (was) s->tip_seen = ui->now;
        bool warm = was || ui->now - s->tip_seen < TIP_WARM;
        s->tip_id = s->tip_new;
        s->tip_shown = s->tip_blocked = false;
        s->tip_since = warm ? ui->now - TIP_DELAY : ui->now;
    }
    double left = TIP_DELAY - (ui->now - s->tip_since);
    if (s->tip_id && !s->tip_blocked && left <= 1e-4) {
        if (!s->tip_shown) s->tip_begin = ui->now - s->tip_seen < TIP_WARM ? 0 : ui->now;
        s->tip_shown = true;
        s->tip_seen = ui->now;
        s->tip_out_since = 0;
        memcpy(s->tip_out, s->tip_text, sizeof s->tip_out);
        s->tip_out_r = s->tip_r;
        tip_box(ui, s->tip_text, s->tip_r, arrival(ui, s->tip_begin, .1f), s->tip_id);
        return;
    }
    s->tip_shown = false;
    if (s->tip_id && !s->tip_blocked) ui_repaint_in(ui, left + .002);
    if (was) s->tip_out_since = ui->now;
    float out = (float)((ui->now - s->tip_out_since) / OUT);
    if (s->tip_out_since <= 0 || ui->reduce_motion || out >= 1) { s->tip_out_since = 0; return; }
    tip_box(ui, s->tip_out, s->tip_out_r, 1 - ui_ease(out), 0);
    ui_moving(ui);
}

// ── What is being dragged ───────────────────────────────────────
static Rect drag_tile(UI *ui, float x, float y, bool draw) { // from its top left corner
    UIState *s = ui->s;
    const Theme *t = ui->t;
    char num[16];
    snprintf(num, sizeof num, "%d", s->drag.count);
    float tw = MIN(220, ceilf(text_width_l(ui->d, ui_type(ui, T_BODY_MED), s->drag.label, -1)) + 1);
    float bw = s->drag.count > 1 ? MAX(20, ceilf(text_width_l(ui->d, ui_type(ui, T_TINY), num, -1)) + 12) : 0;
    Rect r = rect(x, y, 12 + tw + (bw > 0 ? 10 + bw + 8 : 12), 34);
    if (!draw) return r;
    dl_push_alpha(ui->d, .96f);
    ui_floating(ui, r, 8);
    ui_text(ui, rect(r.x + 12, r.y, tw + 1, r.h), T_BODY_MED, t->text, -1, s->drag.label);
    if (bw > 0) ui_badge(ui, rect(r.x + r.w - 8 - bw, r.y + 7, bw, 20), num, true);
    dl_pop_alpha(ui->d);
    return r;
}
static bool drag_shows(const UIState *s) { return s->drag.active && !s->drag.outside && (s->drag.label[0] || s->drag.count > 1); }
static void draw_drag(UI *ui) {
    const bool drawn = ui->s->drag.drawn;
    ui->s->drag.drawn = false;
    ui->s->drag.label_at = (Rect){0};
    if (drawn || !drag_shows(ui->s)) return;
    const Rect r = drag_tile(ui, 0, 0, false); // at the right of the pointer and below it, or else on the other side
    const float x = ui->mx + 12 + r.w <= ui->w ? ui->mx + 12 : MAX(0, ui->mx - 8 - r.w), y = ui->my + 8 + r.h <= ui->h ? ui->my + 8 : MAX(0, ui->my - 8 - r.h);
    ui->s->drag.label_at = drag_tile(ui, x, y, true);
}
Image *ui_drag_picture(UI *ui) {
    if (!drag_shows(ui->s)) return NULL;
    enum { EDGE = 16 }; // for the shadow
    float scale = dl_scale(ui->s->base);
    DrawList *d = dl_new(), *was = ui->d;
    ui->d = d;
    dl_begin(d, 400, 100, scale);
    Rect r = drag_tile(ui, 0, 0, false);
    int w = (int)ceilf((r.w + 2 * EDGE) * scale), h = (int)ceilf((r.h + 2 * EDGE) * scale);
    dl_begin(d, r.w + 2 * EDGE, r.h + 2 * EDGE, scale);
    drag_tile(ui, EDGE, EDGE, true);
    ui->d = was;
    Image *im = image_new(w, h);
    memset(im->px, 0, (size_t)w * (size_t)h * 4);
    im->opaque = false;
    Target *t = target_new();
    IRect dmg[4];
    dl_render(d, t, im->px, w, h, w, dmg, COUNT(dmg));
    target_free(t);
    dl_free(d);
    return im;
}

// Overlays that have closed, those that lay over from..to others
static void draw_ghosts(UI *ui, int from, int to) {
    UIState *s = ui->s;
    for (int i = 0; i < s->ghosts.n; i++) {
        Ghost *g = &s->ghosts.v[i];
        if (g->rank < from || g->rank > to) continue;
        float t = (float)((ui->now - g->since) / OUT);
        if (t >= 1 || ui->reduce_motion || dl_scale(g->d) != dl_scale(ui->d)) {
            dl_free(g->d);
            vec_del(&s->ghosts, i);
            i--;
            continue;
        }
        dl_append_alpha(ui->d, g->d, 1 - ui_ease(t));
        ui_moving(ui);
    }
}
void ui_ov_compose(UI *ui) {
    UIState *s = ui->s;
    ui->d = s->base;
    int modal = -1;
    for (int i = 0; i < s->ov.n; i++) if (s->ov.v[i]->kind == OV_MODAL && !s->ov.v[i]->dead && s->ov.v[i]->seen == s->frame) modal = i;
    float dim = ui_anim(ui, 0xD1A, modal >= 0, modal >= 0 ? .18f : OUT);
    Color ground = ui->t->dark ? 0x8C0A0F16 : 0x5217202C;
    if (modal < 0 && dim > 0) dl_rect(ui->d, rect(0, 0, ui->w, ui->h), with_alpha(ground, dim), 0);
    Then then = {0};
    bool told = false;
    for (int i = 0; i < s->ov.n; i++) {
        Overlay *o = s->ov.v[i];
        if (o->kind == OV_MENU && !o->dead && !told) then = draw_toasts(ui), told = true; // under it
        draw_ghosts(ui, i, i);
        if (i == modal && dim > 0) dl_rect(ui->d, rect(0, 0, ui->w, ui->h), with_alpha(ground, dim), 0);
        if (!o->dead && o->seen == s->frame && o->r.w > 0) dl_append(ui->d, o->d);
    }
    draw_ghosts(ui, s->ov.n, INT32_MAX);
    draw_tip(ui);
    if (!told) then = draw_toasts(ui);
    draw_drag(ui);
    if (then.fn) then.fn(then.user); // may bring up the next message
}
