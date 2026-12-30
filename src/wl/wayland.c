// The connection to the compositor, windows and their buffers
#include "wl/wayland.h"
#include "base/loop.h"
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>

enum { BUFFERS_MAX = 3, ORPHANS_MAX = 6, OUTPUTS_MAX = 16 };
enum { SURFACE_ATTACH = 1, SURFACE_DAMAGE, SURFACE_FRAME, SURFACE_OPAQUE, SURFACE_COMMIT = 6, SURFACE_SCALE = 8, SURFACE_DAMAGE_BUFFER = 9 };
enum { TOP_TITLE = 2, TOP_APP_ID, TOP_MENU, TOP_MOVE, TOP_RESIZE, TOP_MIN_SIZE = 8, TOP_MAXIMIZE, TOP_UNMAXIMIZE, TOP_FULLSCREEN, TOP_UNFULLSCREEN, TOP_MINIMIZE };
static const double IDLE = 5; // seconds without a frame before spare buffers go
double wl_long_rest = 60;     // before the last spare one goes, where the compositor holds the one that is shown

Globals wlg;
typedef struct { u32 id, name, version; int scale; } Output;
static Output outputs[OUTPUTS_MAX];
static int noutputs;
static int last_scale; // of any window: the best guess for the next one
static bool inited;

static WlWindow *wl(Window *w) { return (WlWindow *)w; }

// ── Globals ─────────────────────────────────────────────────────
static void on_nothing(u32 id UNUSED, int op UNUSED, Msg *m UNUSED, void *user UNUSED) {}
static void on_wm_base(u32 id, int op, Msg *m, void *user UNUSED) {
    if (op == 0) wire_send(id, 3, "u", msg_u32(m)); // ping
}
static void update_scale(WlWindow *w);
static void on_output(u32 id, int op, Msg *m, void *user UNUSED) {
    if (op != 3) return;
    int scale = msg_range(m, 1, 10);
    for (int i = 0; i < noutputs; i++) if (outputs[i].id == id) outputs[i].scale = scale;
    for (Window *w = windows, *next; w; w = next) { next = w->next; update_scale(wl(w)); }
}
static u32 bind(u32 name, const char *iface, u32 version, ObjFn fn, void *user) {
    u32 id = wire_new(fn, user, -1);
    wire_send(wlg.registry, 0, "usun", name, iface, version, id);
    return id;
}
static void add_output(u32 name, u32 version) {
    if (noutputs == OUTPUTS_MAX) return;
    version = MIN(version, 4);
    outputs[noutputs++] = (Output){bind(name, "wl_output", version, on_output, NULL), name, version, 1};
}
static void global(u32 name, const char *iface, u32 version) {
    static const struct { const char *name; Global *g; u32 version; ObjFn fn; } known[] = {
        {"wl_compositor", &wlg.compositor, 6, on_nothing},
        {"wl_shm", &wlg.shm, 1, on_nothing},
        {"xdg_wm_base", &wlg.wm_base, 6, on_wm_base},
        {"wp_viewporter", &wlg.viewporter, 1, on_nothing},
        {"wp_fractional_scale_manager_v1", &wlg.fractional, 1, on_nothing},
        {"zxdg_decoration_manager_v1", &wlg.decoration, 1, on_nothing},
        {"wp_cursor_shape_manager_v1", &wlg.cursor_shape, 1, on_nothing},
        {"zwp_text_input_manager_v3", &wlg.text_input, 1, on_nothing},
        {"wl_data_device_manager", &wlg.data, 3, on_nothing},
        {"zwp_primary_selection_device_manager_v1", &wlg.primary, 1, on_nothing},
        {"xdg_activation_v1", &wlg.activation, 1, on_nothing},
    };
    if (!version) return;
    if (!strcmp(iface, "wl_output")) return add_output(name, version);
    if (!strcmp(iface, "wl_seat")) return input_seat_found(name, version, inited);
    for (int i = 0; i < COUNT(known); i++) {
        if (known[i].g->id || strcmp(iface, known[i].name)) continue;
        known[i].g->version = MIN(version, known[i].version);
        known[i].g->id = bind(name, iface, known[i].g->version, known[i].fn, NULL);
    }
}
static void global_gone(u32 name) {
    if (input_seat_gone(name)) return;
    for (int i = 0; i < noutputs; i++) {
        if (outputs[i].name != name) continue;
        u32 id = outputs[i].id;
        wire_destroy(&id, outputs[i].version >= 3 ? 0 : -1);
        for (Window *w = windows; w; w = w->next)
            for (int k = 0; k < wl(w)->noutputs; k++) if (wl(w)->outputs[k] == outputs[i].id) wl(w)->outputs[k--] = wl(w)->outputs[--wl(w)->noutputs];
        outputs[i] = outputs[--noutputs];
        return;
    }
}
static void on_registry(u32 id UNUSED, int op, Msg *m, void *user UNUSED) {
    u32 name = msg_u32(m);
    if (op == 1) return global_gone(name);
    if (op != 0) return;
    const char *iface = msg_str(m);
    u32 version = msg_u32(m);
    if (!m->bad) global(name, iface, version);
}
static void on_sync(u32 id, int op UNUSED, Msg *m UNUSED, void *user) {
    *(bool *)user = true;
    wire_dead(id);
}
static bool roundtrip(void) {
    static bool done; // outlives us, should the answer come late
    done = false;
    wire_send(1, 0, "n", wire_new(on_sync, &done, -1));
    for (double end = now_s() + 10; !done; ) if (now_s() > end || !wire_wait(MAX(end - now_s(), 0))) return false;
    return true;
}

// ── Memory shared with the compositor ───────────────────────────
static u32 *shm_map(size_t size, int *fd) {
    *fd = memfd_create("fosta", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    if (*fd < 0) return NULL;
    void *p = ftruncate(*fd, (off_t)size) == 0 ? mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, *fd, 0) : MAP_FAILED;
    if (p == MAP_FAILED) { close(*fd); return NULL; }
    fcntl(*fd, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_SEAL);
    return p;
}
static void buffer_free(Buffer *b) {
    wire_destroy(&b->id, 0);
    wire_destroy(&b->pool, 1);
    if (b->px) munmap(b->px, b->cap);
    if (b->target) target_free(b->target);
    free(b);
}
static void buffer_drop(WlWindow *w, int i) {
    buffer_free(w->buffers.v[i]);
    vec_del(&w->buffers, i);
}
static void on_buffer(u32 id UNUSED, int op, Msg *m UNUSED, void *user) {
    Buffer *b = user;
    if (op != 0) return;
    b->busy = false;
    WlWindow *w = b->win;
    for (int i = 0; b->orphan && i < w->buffers.n; i++) if (w->buffers.v[i] == b) { buffer_drop(w, i); break; }
}
static void buffer_shape(Buffer *b, int w, int h) {
    wire_destroy(&b->id, 0);
    b->id = wire_new(on_buffer, b, -1);
    b->w = w;
    b->h = h;
    b->shown = 0;
    wire_send(b->pool, 0, "niiiiu", b->id, 0, w, h, w * 4, 0u); // ARGB8888
    if (b->target) target_forget(b->target);
    else b->target = target_new();
}
static Buffer *buffer_new(WlWindow *w, int pw, int ph) {
    size_t need = (size_t)pw * (size_t)ph * 4;
    if (w->resizing) need += need / 4; // the next sizes may fit as well
    need = (need + 65535) & ~(size_t)65535;
    if (need > INT32_MAX) lost_connection("The window is too large to draw.");
    int fd;
    u32 *px = shm_map(need, &fd);
    if (!px) lost_connection("There is not enough memory for the window.");
    Buffer *b = xcalloc(1, sizeof *b);
    b->win = w;
    b->px = px;
    b->cap = need;
    b->pool = wire_new(on_nothing, NULL, -1);
    wire_send(wlg.shm.id, 0, "nhi", b->pool, fd, (i32)need);
    buffer_shape(b, pw, ph);
    vec_push(&w->buffers, b);
    return b;
}
static void device_size(const WlWindow *w, int *pw, int *ph) {
    *pw = MAX(to_device(w->base.w, w->base.scale120), 1);
    *ph = MAX(to_device(w->base.h, w->base.scale120), 1);
}
// A buffer that can be drawn into, if there may be one: the one shown last, because it needs the least work
static Buffer *buffer_get(WlWindow *w, bool create) {
    int pw, ph, orphans = 0, live = 0;
    device_size(w, &pw, &ph);
    size_t need = (size_t)pw * (size_t)ph * 4;
    Buffer *best = NULL;
    for (int i = 0; i < w->buffers.n; i++) {
        Buffer *b = w->buffers.v[i];
        if (b->busy && (b->w != pw || b->h != ph)) b->orphan = true;
        if (b->orphan) { orphans++; continue; }
        live++;
        if (b->busy) continue;
        bool fits = b->w == pw && b->h == ph, best_fits = best && best->w == pw && best->h == ph;
        if (!best || (fits && !best_fits) || (fits == best_fits && b->shown > best->shown)) best = b;
    }
    if (!create) return best;
    if (best && best->w == pw && best->h == ph) return best;
    if (best && need <= best->cap && best->cap / 3 <= need) { buffer_shape(best, pw, ph); return best; }
    for (int i = w->buffers.n - 1; i >= 0; i--) {
        Buffer *b = w->buffers.v[i];
        bool useless = !b->busy && !b->orphan && (b->w != pw || b->h != ph);
        if (!useless && !(b->orphan && orphans > ORPHANS_MAX)) continue; // a compositor that never releases gets no more memory
        if (b->orphan) orphans--;
        else live--;
        buffer_drop(w, i);
    }
    return live < BUFFERS_MAX ? buffer_new(w, pw, ph) : NULL;
}
static bool buffer_available(WlWindow *w) {
    if (buffer_get(w, false)) return true;
    int live = 0;
    for (int i = 0; i < w->buffers.n; i++) live += !w->buffers.v[i]->orphan;
    return live < BUFFERS_MAX;
}
// After a while without drawing: a visible window keeps one spare buffer, a hidden one none. The spare one makes the next
// frame a matter of what has changed (under 1 ms at 3072 x 1920); without it everything is drawn, into new memory (9 to
// 27 ms). Who reads a letter and presses a key should not wait for that, but after a minute nobody will notice
static void trim(void *user) {
    WlWindow *w = user;
    w->trim_timer = 0;
    w->trim_late = false;
    double rest = now_s() - w->presented;
    if (rest < IDLE - 0.01) { w->trim_timer = loop_timer(IDLE - rest, trim, w); return; }
    bool none = w->suspended || w->frame, held = false; // no answer to the last frame for that long: nobody sees us
    Buffer *keep = NULL;
    int pw, ph;
    device_size(w, &pw, &ph);
    for (int i = 0; i < w->buffers.n; i++) {
        Buffer *b = w->buffers.v[i];
        if (b->busy) held |= !b->orphan && b->w == pw && b->h == ph;
        else if (!keep || b->shown > keep->shown) keep = b;
    }
    if (none || (held && rest > wl_long_rest - 0.01)) keep = NULL;
    for (int i = w->buffers.n - 1; i >= 0; i--) if (!w->buffers.v[i]->busy && w->buffers.v[i] != keep) buffer_drop(w, i);
    if (keep && held) w->trim_late = true, w->trim_timer = loop_timer(wl_long_rest - rest, trim, w);
}

ShmSurface shm_surface(const u32 *px, int w, int h, int stride, int scale120) {
    ShmSurface s = {0};
    if (w < 1 || h < 1 || w > 4096 || h > 4096) return s;
    size_t size = (size_t)w * (size_t)h * 4;
    int fd;
    u32 *map = shm_map(size, &fd);
    if (!map) return s;
    for (int y = 0; y < h; y++) memcpy(map + (size_t)y * (size_t)w, px + (size_t)y * (size_t)stride, (size_t)w * 4);
    munmap(map, size);
    u32 pool = wire_new(on_nothing, NULL, -1);
    s.buffer = wire_new(on_nothing, NULL, -1);
    s.surface = wire_new(on_nothing, NULL, -1);
    wire_send(wlg.shm.id, 0, "nhi", pool, fd, (i32)size);
    wire_send(pool, 0, "niiiiu", s.buffer, 0, w, h, w * 4, 0u);
    wire_destroy(&pool, 1);
    wire_send(wlg.compositor.id, 0, "n", s.surface);
    if (scale120 != 120 && wlg.viewporter.id) {
        s.view = wire_new(on_nothing, NULL, -1);
        wire_send(wlg.viewporter.id, 1, "no", s.view, s.surface);
        wire_send(s.view, 2, "ii", MAX(w * 120 / scale120, 1), MAX(h * 120 / scale120, 1));
    }
    return s;
}
void shm_surface_show(const ShmSurface *s) {
    wire_send(s->surface, SURFACE_ATTACH, "oii", s->buffer, 0, 0);
    wire_send(s->surface, SURFACE_DAMAGE, "iiii", 0, 0, INT32_MAX, INT32_MAX);
    wire_send(s->surface, SURFACE_COMMIT, "");
}
void shm_surface_free(ShmSurface *s) {
    wire_destroy(&s->view, 0);
    wire_destroy(&s->surface, 0);
    wire_destroy(&s->buffer, 0);
}

// ── Drawing ─────────────────────────────────────────────────────
static void on_frame(u32 id, int op UNUSED, Msg *m UNUSED, void *user) {
    WlWindow *w = user;
    wire_dead(id);
    if (w->frame == id) w->frame = 0;
}
static bool add_damage(Damage *d, const Damage *more) {
    if (d->n < 0 || more->n < 0 || d->n + more->n > DAMAGE_MAX) { d->n = -1; return false; }
    memcpy(d->r + d->n, more->r, (size_t)more->n * sizeof(IRect));
    d->n += more->n;
    return true;
}
static void surface_state(WlWindow *w) { // size, scale and what is opaque
    Window *b = &w->base;
    bool opaque = win_decorated(b);
    if (w->viewport) {
        if (w->sent.w != b->w || w->sent.h != b->h) wire_send(w->viewport, 2, "ii", b->w, b->h);
    } else if (w->sent.scale != b->scale120 && wlg.compositor.version >= 3) wire_send(w->surface, SURFACE_SCALE, "i", b->scale120 / 120);
    if (w->sent.opaque != opaque || (opaque && (w->sent.w != b->w || w->sent.h != b->h))) {
        u32 region = 0;
        if (opaque) {
            region = wire_new(on_nothing, NULL, -1);
            wire_send(wlg.compositor.id, 1, "n", region);
            wire_send(region, 1, "iiii", 0, 0, b->w, b->h);
        }
        wire_send(w->surface, SURFACE_OPAQUE, "o", region);
        wire_destroy(&region, 0);
    }
    w->sent.w = b->w;
    w->sent.h = b->h;
    w->sent.scale = b->scale120;
    w->sent.opaque = opaque;
}
// Whether the picture that the compositor has is of the present size
static bool picture_fits(const WlWindow *w) {
    return w->mapped && w->sent.w == w->base.w && w->sent.h == w->base.h && w->sent.scale == w->base.scale120;
}
static void acknowledge(WlWindow *w) {
    if (w->must_ack) wire_send(w->xdg, 4, "u", w->ack_serial);
    w->must_ack = false;
}
static void wl_present(Window *base, DrawList *d) {
    WlWindow *w = wl(base);
    if (!w->configured) return;
    Buffer *b = buffer_get(w, true);
    if (!b) { base->redraw = true; return; }
    Damage own = {0}, all;
    own.n = dl_render(d, b->target, b->px, b->w, b->h, b->w, own.r, DAMAGE_MAX);
    if (own.n > DAMAGE_MAX || !b->shown) own.n = -1;

    // What changed on the screen: since this buffer was shown, others were
    u64 now = w->frames + 1;
    all = own;
    if (b->shown && now - b->shown > HISTORY) all.n = -1;
    else for (u64 f = b->shown + 1; b->shown && f < now; f++) add_damage(&all, &w->history[f % HISTORY]);
    if (!picture_fits(w)) all.n = -1;
    b->shown = now;
    w->frames = now;
    w->history[now % HISTORY] = all;
    w->presented = now_s();
    w->force = false;
    acknowledge(w); // in the same commit as the buffer, so that no size is ever acknowledged with a picture of another

    // The callback also paces an animation whose frame happens to look the same
    wire_dead(w->frame); // when we did not wait for it
    w->frame = wire_new(on_frame, w, -1);
    wire_send(w->surface, SURFACE_FRAME, "n", w->frame);
    surface_state(w);
    if (all.n) {
        wire_send(w->surface, SURFACE_ATTACH, "oii", b->id, 0, 0);
        if (all.n < 0 || wlg.compositor.version < 4) wire_send(w->surface, SURFACE_DAMAGE, "iiii", 0, 0, INT32_MAX, INT32_MAX);
        else for (int i = 0; i < all.n; i++) wire_send(w->surface, SURFACE_DAMAGE_BUFFER, "iiii", all.r[i].x, all.r[i].y, all.r[i].w, all.r[i].h);
        b->busy = true;
        w->mapped = true;
    }
    wire_send(w->surface, SURFACE_COMMIT, "");
    if (w->trim_late) loop_cancel(w->trim_timer), w->trim_timer = 0, w->trim_late = false;
    if (!w->trim_timer) w->trim_timer = loop_timer(IDLE, trim, w);
}
static bool wants_frame(WlWindow *w) {
    Window *b = &w->base;
    if (!w->configured || b->in_frame || !(b->redraw || (w->force && !w->mapped))) return false;
    if (w->suspended && w->mapped) return false;
    return (w->force || b->again || !w->frame) && buffer_available(w);
}
static void before_sleep(void *user UNUSED) {
    if (!wire_connected() || !inited) return;
    static u64 pass;
    pass++;
    for (;;) { // the application may open and close windows while it draws: after each frame, look from the start
        Window *w = windows;
        while (w && (wl(w)->pass == pass || !wants_frame(wl(w)))) w = w->next;
        if (!w) break;
        wl(w)->pass = pass;
        win_draw(w);
        wl(w)->force = false;
    }
    for (Window *w = windows; w; w = w->next) {
        WlWindow *x = wl(w);
        // Nothing to draw for it. When the size changed while we are suspended, the answer waits until we are shown
        if (!x->must_ack || !picture_fits(x)) continue;
        acknowledge(x);
        wire_send(x->surface, SURFACE_COMMIT, "");
    }
    wire_flush();
}

// ── Scale ───────────────────────────────────────────────────────
static void set_scale(WlWindow *w, int scale120) {
    w->scale_known = true;
    last_scale = scale120;
    if (win_set_metrics(&w->base, w->base.w, w->base.h, scale120)) w->force = true;
}
static void update_scale(WlWindow *w) { // for compositors that leave it to us: the largest of its outputs
    if (w->fractional || wlg.compositor.version >= 6 || wlg.compositor.version < 3) return;
    int scale = 0;
    for (int i = 0; i < w->noutputs; i++)
        for (int k = 0; k < noutputs; k++) if (outputs[k].id == w->outputs[i]) scale = MAX(scale, outputs[k].scale);
    if (scale) set_scale(w, scale * 120);
}
static void on_fractional(u32 id UNUSED, int op, Msg *m, void *user) {
    if (op == 0) set_scale(user, msg_range(m, 30, 1200));
}
static void on_surface(u32 id UNUSED, int op, Msg *m, void *user) {
    WlWindow *w = user;
    if (op == 0 || op == 1) {
        u32 output = msg_u32(m);
        for (int i = 0; i < w->noutputs; i++) if (w->outputs[i] == output) w->outputs[i--] = w->outputs[--w->noutputs];
        if (op == 0 && w->noutputs < COUNT(w->outputs)) w->outputs[w->noutputs++] = output;
        update_scale(w);
    } else if (op == 2 && !w->fractional) set_scale(w, msg_range(m, 1, 10) * 120);
}
static int guess_scale(const WlWindow *w) {
    int scale = last_scale;
    for (int i = 0; !last_scale && i < noutputs; i++) scale = MAX(scale, outputs[i].scale * 120);
    if (!w->viewport) scale = (scale + 119) / 120 * 120;
    return MAX(scale, 120);
}

// ── Windows ─────────────────────────────────────────────────────
Window *window_of(u32 surface) {
    for (Window *w = windows; w; w = w->next) if (surface && wl(w)->surface == surface) return w;
    return NULL;
}
static void on_toplevel(u32 id UNUSED, int op, Msg *m, void *user) {
    WlWindow *w = user;
    if (op == 0) {
        w->next.w = msg_i32(m);
        w->next.h = msg_i32(m);
        w->next.maximized = w->next.fullscreen = w->next.tiled = w->next.suspended = w->next.resizing = false;
        int n;
        const u32 *states = msg_array(m, &n);
        for (int i = 0; i < n; i++) {
            if (states[i] == 1) w->next.maximized = true;
            if (states[i] == 2) w->next.fullscreen = true;
            if (states[i] == 3) w->next.resizing = true;
            if (states[i] >= 5 && states[i] <= 8) w->next.tiled = true;
            if (states[i] == 9) w->next.suspended = true;
        }
    } else if (op == 1) {
        win_emit(&w->base, &(Event){.type = EV_CLOSE});
    } else if (op == 2) {
        w->next.bounds_w = msg_i32(m);
        w->next.bounds_h = msg_i32(m);
    }
}
static void on_deco(u32 id UNUSED, int op, Msg *m, void *user) {
    if (op == 0) ((WlWindow *)user)->next.server_deco = msg_u32(m) == 2;
}
static void on_xdg_surface(u32 id UNUSED, int op, Msg *m, void *user) {
    WlWindow *w = user;
    Window *b = &w->base;
    if (op != 0) return;
    w->ack_serial = msg_u32(m);
    w->must_ack = true;

    bool first = !w->configured, was_suspended = w->suspended;
    bool look = b->maximized != w->next.maximized || b->fullscreen != w->next.fullscreen || b->decorated != w->next.server_deco;
    b->maximized = w->next.maximized;
    b->fullscreen = w->next.fullscreen;
    b->decorated = w->next.server_deco;
    w->tiled = w->next.tiled;
    w->suspended = w->next.suspended;
    w->resizing = w->next.resizing;
    w->configured = true;

    int width = w->next.w, height = w->next.h;
    bool free_size = !b->maximized && !b->fullscreen && !w->tiled;
    if (width <= 0) width = w->next.bounds_w > 0 ? MAX(MIN(w->float_w, w->next.bounds_w), 1) : w->float_w;
    if (height <= 0) height = w->next.bounds_h > 0 ? MAX(MIN(w->float_h, w->next.bounds_h), 1) : w->float_h;
    if (free_size) { w->float_w = width; w->float_h = height; }
    if (first || look) b->redraw = true;
    if (first || look || (was_suspended && !w->suspended)) w->force = true;
    win_set_metrics(b, width, height, b->scale120);
    // At once, without waiting for the display: a hidden window may never hear from it
    if (!picture_fits(w)) b->redraw = w->force = true;
}
static void wl_title(Window *w) { wire_send(wl(w)->toplevel, TOP_TITLE, "s", w->title); }
static void wl_open(Window *base) {
    WlWindow *w = wl(base);
    w->float_w = base->w;
    w->float_h = base->h;
    w->surface = wire_new(on_surface, w, -1);
    wire_send(wlg.compositor.id, 0, "n", w->surface);
    if (wlg.viewporter.id && wlg.fractional.id) {
        w->viewport = wire_new(on_nothing, NULL, -1);
        wire_send(wlg.viewporter.id, 1, "no", w->viewport, w->surface);
        w->fractional = wire_new(on_fractional, w, -1);
        wire_send(wlg.fractional.id, 1, "no", w->fractional, w->surface);
    }
    base->scale120 = guess_scale(w);
    w->xdg = wire_new(on_xdg_surface, w, -1);
    wire_send(wlg.wm_base.id, 2, "no", w->xdg, w->surface);
    w->toplevel = wire_new(on_toplevel, w, -1);
    wire_send(w->xdg, 1, "n", w->toplevel);
    wl_title(base);
    wire_send(w->toplevel, TOP_APP_ID, "s", APP_ID);
    wire_send(w->toplevel, TOP_MIN_SIZE, "ii", base->min_w, base->min_h);
    if (wlg.decoration.id) {
        w->deco = wire_new(on_deco, w, -1);
        wire_send(wlg.decoration.id, 1, "no", w->deco, w->toplevel);
        wire_send(w->deco, 1, "u", 2u); // server side, please
    }
    wire_send(w->surface, SURFACE_COMMIT, "");
    // Started by a click in another program, which says so with this token
    const char *token = getenv("XDG_ACTIVATION_TOKEN");
    if (token && *token) wire_send(wlg.activation.id, 2, "so", token, w->surface);
    unsetenv("XDG_ACTIVATION_TOKEN");
}
static void wl_close(Window *base) {
    WlWindow *w = wl(base);
    if (w->trim_timer) loop_cancel(w->trim_timer);
    input_window_closed(base);
    wire_dead(w->frame);
    wire_destroy(&w->deco, 0);
    wire_destroy(&w->toplevel, 0);
    wire_destroy(&w->xdg, 0);
    wire_destroy(&w->fractional, 0);
    wire_destroy(&w->viewport, 0);
    wire_destroy(&w->surface, 0);
    while (w->buffers.n) buffer_drop(w, 0);
    vec_free(&w->buffers);
}
static void wl_move(Window *w) {
    if (!input_press_serial()) return;
    wire_send(wl(w)->toplevel, TOP_MOVE, "ou", input_seat(), input_press_serial());
    input_taken();
}
static void wl_resize(Window *w, Cursor edge) {
    static const u8 edges[] = {[CUR_N] = 1, [CUR_S] = 2, [CUR_W] = 4, [CUR_NW] = 5, [CUR_SW] = 6, [CUR_E] = 8, [CUR_NE] = 9, [CUR_SE] = 10, [CUR_HIDDEN] = 0};
    u32 e = (unsigned)edge < COUNT(edges) ? edges[edge] : 0;
    if (!e || !input_press_serial()) return;
    wire_send(wl(w)->toplevel, TOP_RESIZE, "ouu", input_seat(), input_press_serial(), e);
    input_taken();
}
static void wl_maximize(Window *w) { wire_send(wl(w)->toplevel, w->maximized ? TOP_UNMAXIMIZE : TOP_MAXIMIZE, ""); }
static void wl_fullscreen(Window *w) {
    if (w->fullscreen) wire_send(wl(w)->toplevel, TOP_UNFULLSCREEN, "");
    else wire_send(wl(w)->toplevel, TOP_FULLSCREEN, "o", 0u);
}
static void wl_menu(Window *w, float x, float y) {
    if (input_press_serial()) wire_send(wl(w)->toplevel, TOP_MENU, "ouii", input_seat(), input_press_serial(), (i32)x, (i32)y);
}
static void wl_minimize(Window *w) { wire_send(wl(w)->toplevel, TOP_MINIMIZE, ""); }

// ── Activation: raising windows across programs ─────────────────
typedef struct { void (*fn)(const char *token, void *user); void *user; } TokenWish;

static void on_token(u32 id, int op, Msg *m, void *user) {
    TokenWish *t = user;
    if (op != 0) return;
    const char *token = msg_str(m);
    wire_destroy(&id, 4);
    t->fn(*token ? token : NULL, t->user);
    free(t);
}
static void wl_token(Window *w, void (*fn)(const char *token, void *user), void *user) {
    if (!wlg.activation.id) return fn(NULL, user);
    TokenWish *t = xmalloc(sizeof *t);
    *t = (TokenWish){fn, user};
    u32 id = wire_new(on_token, t, -1);
    wire_send(wlg.activation.id, 1, "n", id);
    if (input_serial()) wire_send(id, 0, "uo", input_serial(), input_seat());
    wire_send(id, 1, "s", APP_ID);
    if (w && !w->closed) wire_send(id, 2, "o", wl(w)->surface);
    wire_send(id, 3, "");
}
static void raise_with(const char *token, void *user) {
    for (Window *w = windows; w; w = w->next) // it may have been closed since
        if ((uintptr_t)w == (uintptr_t)user && token) wire_send(wlg.activation.id, 2, "so", token, wl(w)->surface);
}
static void wl_activate(Window *w, const char *token) {
    if (!wlg.activation.id) return;
    if (token && *token) return raise_with(token, w);
    Window *from = windows; // the window that the user is in has the right to raise another
    while (from && !from->focused) from = from->next;
    wl_token(from ? from : w, raise_with, w);
}

// ── Starting and stopping ───────────────────────────────────────
static void wl_shutdown(void) {
    input_unbind();
    data_shutdown();
    theme_forget();
    wire_close();
    wlg = (Globals){0};
    noutputs = 0;
    last_scale = 0;
    inited = false;
}
bool wayland_connect(void) {
    static bool hooked;
    if (!wire_connect()) return false;
    wlg.registry = wire_new(on_registry, NULL, -1);
    wire_send(1, 1, "n", wlg.registry);
    if (!roundtrip()) { wl_shutdown(); return false; }
    if (!wlg.compositor.id || !wlg.shm.id || !wlg.wm_base.id) {
        fputs("fosta: the compositor lacks xdg-shell or shared memory\n", stderr);
        wl_shutdown();
        return false;
    }
    input_bind();
    if (!roundtrip()) { wl_shutdown(); return false; } // scales of the outputs, devices of the seat
    inited = true;
    if (!hooked) loop_before_sleep(before_sleep, NULL);
    hooked = true;
    return true;
}
const Backend wayland_backend = {
    .window_size = sizeof(WlWindow), .open = wl_open, .close = wl_close, .title = wl_title, .present = wl_present, .move = wl_move,
    .resize = wl_resize, .maximize = wl_maximize, .fullscreen = wl_fullscreen, .minimize = wl_minimize, .menu = wl_menu, .activate = wl_activate,
    .token = wl_token, .cursor = input_cursor, .text_input = input_text_state, .clip_publish = data_publish, .clip_offered = data_offered,
    .clip_fetch = data_fetch, .dragging = data_dragging, .drag = data_drag, .drag_accept = data_drag_accept, .shutdown = wl_shutdown,
};
