// Windows in memory, for tests and screenshots
#include "wl/plat.h"
#include "base/loop.h"
#include "draw/image.h"

typedef struct {
    Window base;
    Target *target;
    u32 *px;
    int pw, ph;
    int old_w, old_h; // before it was maximised
    char *accept;     // the type that the window takes from the drag over it
    double last_frame;
    int timer;
} HWindow;

static Window *focus;
static double const FRAME = 1.0 / 60;

static void set_focus(Window *w) {
    if (focus == w) return;
    Window *old = focus;
    focus = w;
    if (old && !old->closed) { old->focused = false; win_emit(old, &(Event){.type = EV_FOCUS}); }
    if (focus == w && w && !w->closed) { w->focused = true; win_emit(w, &(Event){.type = EV_FOCUS, .focused = true}); }
}
static void frame(Window *w) {
    ((HWindow *)w)->last_frame = now_s();
    win_draw(w);
}
static void wake(void *user) { ((HWindow *)user)->timer = 0; }
static void before_sleep(void *user UNUSED) {
    if (!plat_headless()) return;
    if (!focus && windows) set_focus(windows);
    for (Window *w = windows, *next; w; w = next) {
        next = w->next;
        HWindow *h = (HWindow *)w;
        if (!w->redraw || (h->timer && !w->again) || w->in_frame) continue;
        double left = h->last_frame + FRAME - now_s();
        if (left > 0 && !w->again) h->timer = loop_timer(left, wake, h);
        else { frame(w); return loop_post(nothing_more, NULL); } // the list may have changed: start again
    }
}
void headless_start(void) {
    static bool hooked;
    if (!hooked) loop_before_sleep(before_sleep, NULL);
    hooked = true;
}

static void h_open(Window *w) { w->decorated = true; }
static void h_close(Window *w) {
    HWindow *h = (HWindow *)w;
    if (focus == w) focus = NULL;
    if (h->timer) loop_cancel(h->timer);
    if (h->target) target_free(h->target);
    free(h->px);
    free(h->accept);
}
static void h_present(Window *w, DrawList *d) {
    HWindow *h = (HWindow *)w;
    int pw = to_device(w->w, w->scale120), ph = to_device(w->h, w->scale120);
    if (!h->px || h->pw != pw || h->ph != ph) {
        free(h->px);
        if (h->target) target_free(h->target);
        h->px = xcalloc((size_t)pw * (size_t)ph, 4);
        h->target = target_new();
        h->pw = pw;
        h->ph = ph;
    }
    IRect dmg[32];
    dl_render(d, h->target, h->px, pw, ph, pw, dmg, COUNT(dmg));
}
static void nothing(Window *w UNUSED) {}
static void h_menu(Window *w UNUSED, float x UNUSED, float y UNUSED) {}
static void h_resize(Window *w UNUSED, Cursor edge UNUSED) {}
static void toggle(Window *w, bool *state) {
    HWindow *h = (HWindow *)w;
    bool was = w->maximized || w->fullscreen;
    *state = !*state;
    bool is = w->maximized || w->fullscreen;
    if (!was) { h->old_w = w->w; h->old_h = w->h; }
    if (was != is) win_set_metrics(w, is ? 1920 : h->old_w, is ? 1080 : h->old_h, w->scale120);
}
static void h_maximize(Window *w) { toggle(w, &w->maximized); }
static void h_fullscreen(Window *w) { toggle(w, &w->fullscreen); }
static void h_activate(Window *w, const char *token UNUSED) { set_focus(w); }
static void h_token(Window *w UNUSED, void (*fn)(const char *token, void *user), void *user) { fn(NULL, user); }
static void h_publish(bool primary UNUSED) {}
static const char *h_offered(bool primary UNUSED, const char *want UNUSED) { return NULL; }
static bool h_fetch(bool primary UNUSED, const char *mime UNUSED, ClipFn fn UNUSED, void *user UNUSED) { return false; }
static bool h_dragging(void) { return own_drag.active; }
static void h_drag(Window *w UNUSED, const Image *icon UNUSED) {}
static void h_drag_accept(Window *w, const char *mime, bool move UNUSED) {
    HWindow *h = (HWindow *)w;
    char *copy = mime ? xstrdup(mime) : NULL;
    free(h->accept);
    h->accept = copy;
}
static void h_shutdown(void) { focus = NULL; }

// ── The script's side ───────────────────────────────────────────
void headless_set_size(Window *w, int width, int height, float scale) {
    win_set_metrics(w, width, height, (int)(scale * 120 + 0.5f));
}
void headless_set_decorated(Window *w, bool decorated) {
    w->decorated = decorated;
    w->redraw = true;
}
static void drop(Window *w, const Event *at) {
    HWindow *h = (HWindow *)w;
    Blob *b = h->accept ? clip_store_get(&own_drag, h->accept) : NULL;
    if (b) win_emit(w, &(Event){.type = EV_DROP, .x = at->x, .y = at->y, .mime = h->accept, .data = b->data, .size = b->n, .own = true, .mods = at->mods, .unsure = at->unsure});
    else win_emit(w, &(Event){.type = EV_DRAG_LEAVE});
    blob_unref(b);
    clip_store_clear(&own_drag);
}
const char *headless_offered(const char *begins) {
    for (int i = 0; own_drag.active && i < own_drag.items.n; i++) if (!strncmp(own_drag.items.v[i].mime, begins, strlen(begins))) return own_drag.items.v[i].mime;
    return NULL;
}
void headless_event(Window *w, const Event *e) {
    if (w->closed) return;
    if (e->type == EV_FOCUS && e->focused) return set_focus(w);
    // While a drag that began in one of our windows is under way, the pointer moves that
    if (own_drag.active && e->type == EV_MOTION) {
        const char *mimes[33] = {0};
        for (int i = 0; i < own_drag.items.n && i < 32; i++) mimes[i] = own_drag.items.v[i].mime;
        return win_emit(w, &(Event){.type = EV_DRAG_OVER, .x = e->x, .y = e->y, .mods = e->mods, .mimes = mimes, .own = true});
    }
    if (own_drag.active && e->type == EV_BUTTON && !e->down) return drop(w, e);
    win_emit(w, e);
}
bool headless_shot(Window *w, const char *path) {
    HWindow *h = (HWindow *)w;
    if (w->closed) return false;
    if ((w->redraw || !h->px) && !w->in_frame) do frame(w); while (w->again && !w->closed);
    return !w->closed && h->px && png_write(path, h->px, h->pw, h->ph, h->pw);
}

const Backend headless_backend = {
    .window_size = sizeof(HWindow), .open = h_open, .close = h_close, .title = nothing, .present = h_present, .move = nothing,
    .resize = h_resize, .maximize = h_maximize, .fullscreen = h_fullscreen, .minimize = nothing, .menu = h_menu, .activate = h_activate, .token = h_token,
    .cursor = nothing, .text_input = nothing, .clip_publish = h_publish, .clip_offered = h_offered, .clip_fetch = h_fetch,
    .dragging = h_dragging, .drag = h_drag, .drag_accept = h_drag_accept, .shutdown = h_shutdown,
};
