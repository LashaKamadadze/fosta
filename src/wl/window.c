#include "wl/plat.h"
#include "base/loop.h"
#include "wl/wire.h"
#include <signal.h>

Window *windows;
static Window *closed; // freed before the loop sleeps, when no caller holds them any more
static const Backend *be;
static void (*exit_fn)(void);

// ── Starting and stopping ───────────────────────────────────────
static void free_closed(void *user UNUSED) {
    while (closed) {
        Window *w = closed;
        if (w->in_frame) return; // inside its own frame, through a nested loop_step
        closed = w->next;
        free(w->title);
        free(w->ti_text);
        free(w);
    }
}
bool plat_init(bool headless) {
    static bool hooked;
    signal(SIGPIPE, SIG_IGN); // a receiver that closes its pipe early is no reason to end
    loop_init();
    if (!hooked) loop_before_sleep(free_closed, NULL);
    hooked = true;
    if (headless) headless_start();
    else if (!wayland_connect()) return false;
    be = headless ? &headless_backend : &wayland_backend;
    return true;
}
void plat_flush(void) { if (be && be != &headless_backend) wire_flush(); }
void plat_shutdown(void) {
    if (!be) return;
    while (windows) win_close(windows);
    be->shutdown();
    clip_store_clear(&own_clip);
    clip_store_clear(&own_primary);
    clip_store_clear(&own_drag);
    free_closed(NULL);
    be = NULL;
}
bool plat_headless(void) { return be == &headless_backend; }
void plat_on_lost(void (*fn)(void)) { exit_fn = fn; }
void lost_connection(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    fputs("fosta: ", stderr);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
    void (*fn)(void) = exit_fn;
    exit_fn = NULL; // should saving fail in the same way, it does not come back here
    if (fn) fn();
    exit(1);
}

// ── Windows ─────────────────────────────────────────────────────
void win_emit(Window *w, const Event *e) {
    if (!w->closed && w->fn) w->fn(w, e, w->user);
}
void win_draw(Window *w) {
    w->redraw = false;
    w->in_frame = true;
    win_emit(w, &(Event){.type = EV_FRAME});
    w->in_frame = false;
    if (w->again) loop_post(nothing_more, NULL);
}
bool win_set_metrics(Window *w, int width, int height, int scale120) {
    width = CLAMP(width, 1, 16384);
    height = CLAMP(height, 1, 16384);
    scale120 = CLAMP(scale120, 30, 1200);
    if (w->w == width && w->h == height && w->scale120 == scale120) return false;
    w->w = width;
    w->h = height;
    w->scale120 = scale120;
    w->redraw = true;
    win_emit(w, &(Event){.type = EV_RESIZE});
    return true;
}
Window *win_open(const char *title, int w, int h, int min_w, int min_h, EventFn fn, void *user) {
    if (!be) die("win_open before plat_init");
    Window *win = xcalloc(1, be->window_size);
    win->fn = fn;
    win->user = user;
    win->title = xstrdup(title);
    win->min_w = CLAMP(min_w, 0, 16384);
    win->min_h = CLAMP(min_h, 0, 16384);
    win->w = CLAMP(w, MAX(win->min_w, 1), 16384);
    win->h = CLAMP(h, MAX(win->min_h, 1), 16384);
    win->scale120 = 120;
    win->redraw = true;
    win->next = windows;
    windows = win;
    be->open(win);
    return win;
}
void win_close(Window *w) {
    if (!w || w->closed) return;
    w->closed = true;
    be->close(w);
    for (Window **p = &windows; *p; p = &(*p)->next) if (*p == w) { *p = w->next; break; }
    w->next = closed;
    closed = w;
}
void win_set_title(Window *w, const char *title) {
    if (w->closed || str_eq(w->title, title)) return;
    free(w->title);
    w->title = xstrdup(title);
    be->title(w);
}
const char *win_title(Window *w) { return w->title; }
void win_size(Window *w, float *width, float *height, float *scale) {
    if (width) *width = (float)w->w;
    if (height) *height = (float)w->h;
    if (scale) *scale = (float)w->scale120 / 120;
}
void win_redraw(Window *w) { w->redraw = true; }
void nothing_more(void *user UNUSED) {}
void win_again(Window *w, bool more) {
    static const double MOST = .006; // seconds
    if (!w->hurry && more) w->hurry = now_s();
    w->again = more && (w->rush || now_s() - w->hurry < MOST);
    if (more) w->redraw = true;
}
void win_rush(Window *w, bool on) {
    w->rush = on;
    w->redraw = true;
}
void win_step(Window *w) { if (!w->closed && !w->in_frame) win_draw(w); }
void win_present(Window *w, DrawList *d) {
    if (w->closed || w->again || w->rush) return;
    w->hurry = 0;
    be->present(w, d);
}
bool win_decorated(Window *w) { return w->decorated || w->fullscreen; }
bool win_maximized(Window *w) { return w->maximized; }
void win_start_move(Window *w) { if (!w->closed) be->move(w); }
void win_start_resize(Window *w, Cursor edge) { if (!w->closed) be->resize(w, edge); }
void win_toggle_maximize(Window *w) { if (!w->closed) be->maximize(w); }
void win_toggle_fullscreen(Window *w) { if (!w->closed) be->fullscreen(w); }
void win_minimize(Window *w) { if (!w->closed) be->minimize(w); }
void win_show_menu(Window *w, float x, float y) { if (!w->closed) be->menu(w, x, y); }
void win_activate(Window *w, const char *token) { if (!w->closed) be->activate(w, token); }
void win_token(Window *w, void (*fn)(const char *token, void *user), void *user) { be->token(w, fn, user); }
void win_set_cursor(Window *w, Cursor c) {
    if (w->closed || w->cursor == c) return;
    w->cursor = c;
    be->cursor(w);
}

// text-input-v3 takes at most 4000 bytes: keep whole characters around the cursor
enum { AROUND_MAX = 3800 };
static int char_start(const char *s, int i) {
    while (i > 0 && ((u8)s[i] & 0xC0) == 0x80) i--;
    return i;
}
void win_text_input(Window *w, bool enabled, Rect caret, const char *around, int cursor, int anchor) {
    if (w->closed) return;
    const char *s = enabled && around ? around : "";
    int n = (int)strnlen(s, INT32_MAX), from = 0, to = n;
    cursor = char_start(s, CLAMP(cursor, 0, n));
    anchor = char_start(s, CLAMP(anchor, 0, n));
    if (n > AROUND_MAX) {
        from = char_start(s, CLAMP(cursor - AROUND_MAX / 2, 0, n - AROUND_MAX));
        to = char_start(s, MIN(from + AROUND_MAX, n));
    }
    cursor -= from;
    anchor = CLAMP(anchor, from, to) - from;
    size_t len = (size_t)(to - from);
    const bool secret = enabled && !around;
    bool same_text = w->ti_secret == secret && w->ti_text && strlen(w->ti_text) == len && !memcmp(w->ti_text, s + from, len);
    if (w->ti_enabled == enabled && same_text && w->ti_cursor == cursor && w->ti_anchor == anchor &&
        !memcmp(&w->ti_caret, &caret, sizeof caret)) return;
    if (!same_text) {
        free(w->ti_text);
        w->ti_text = xstrndup(s + from, len);
    }
    w->ti_enabled = enabled;
    w->ti_secret = secret;
    w->ti_caret = caret;
    w->ti_cursor = cursor;
    w->ti_anchor = anchor;
    be->text_input(w);
}

// ── Clipboard ───────────────────────────────────────────────────
typedef struct { char *mime; Blob *blob; ClipFn fn; void *user; } Delivery;

static void deliver(void *p) {
    Delivery *d = p;
    d->fn(d->mime, d->blob ? d->blob->data : NULL, d->blob ? d->blob->n : 0, d->user);
    blob_unref(d->blob);
    free(d->mime);
    free(d);
}
static void deliver_later(const char *mime, Blob *blob, ClipFn fn, void *user) {
    Delivery *d = xmalloc(sizeof *d);
    *d = (Delivery){xstrdup(mime), blob, fn, user};
    loop_post(deliver, d);
}
// Our own contents come straight from memory: asking the compositor would send us a request to ourselves
static const char *offered(bool primary, const char *want) {
    const Store *s = primary ? &own_primary : &own_clip;
    if (!s->active) return be->clip_offered(primary, want);
    for (int i = 0; i < s->items.n; i++) {
        const char *m = mime_match((const char *const[]){s->items.v[i].mime}, 1, want);
        if (m) return m;
    }
    return NULL;
}
static void get(bool primary, const char *const *mimes, ClipFn fn, void *user) {
    for (; *mimes; mimes++) {
        const char *m = offered(primary, *mimes);
        if (!m) continue;
        Store *s = primary ? &own_primary : &own_clip;
        if (s->active) deliver_later(mime_public(m), clip_store_get(s, m), fn, user);
        else if (!be->clip_fetch(primary, m, fn, user)) break;
        return;
    }
    deliver_later("", NULL, fn, user);
}
void clip_set(const ClipItem *items, int n) {
    if (!be) return;
    clip_store_set(&own_clip, items, n);
    own_clip.active = true;
    be->clip_publish(false);
}
void clip_set_primary(const char *text) {
    if (!be) return;
    clip_store_set(&own_primary, &(ClipItem){"text/plain", text, strlen(text)}, 1);
    own_primary.active = true;
    be->clip_publish(true);
}
bool clip_has(const char *mime) { return be && offered(false, mime); }
void clip_get(const char *const *mimes, ClipFn fn, void *user) { get(false, mimes, fn, user); }
void clip_get_primary(ClipFn fn, void *user) { get(true, (const char *const[]){"text/plain", NULL}, fn, user); }

void drag_start(Window *w, const ClipItem *items, int n, const Image *icon, DragDataFn fn, void *user) {
    // Several motion events may ask before the view hears that its drag has begun: the first one counts
    if (w->closed || n <= 0 || be->dragging()) return;
    clip_store_set(&own_drag, items, n);
    own_drag.fn = fn;
    own_drag.user = user;
    own_drag.active = true;
    be->drag(w, icon);
}
bool drag_own(void) { return own_drag.active; }
void win_drag_accept(Window *w, const char *mime, bool move) { if (!w->closed) be->drag_accept(w, mime, move); }
