// Clipboard, primary selection, and drag and drop. Data moves through pipes,
// watched by the loop, so that a slow program at the other end never holds us up.
#include "wl/wayland.h"
#include "base/loop.h"
#include "draw/image.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <unistd.h>

enum { TYPES_MAX = 256, RECEIVE_MAX = 512 << 20 };
enum { COPY = 1, MOVE = 2 };
static const double PATIENCE = 10; // seconds without a byte before a transfer is given up

typedef struct {
    u32 id;
    bool primary;
    Vec(const char *) types;
    u32 action; // what the compositor settled on
} Offer;

struct Data {
    u32 device, primary_device;
    u32 source, primary_source, drag_source; // ours, while the compositor has them
    Offer *fresh, *fresh_primary;            // announced, not yet said what for
    Offer *clip, *primary;
    // A drag over one of our windows
    Offer *drag;
    Window *over;
    u32 enter_serial;
    float x, y;
    char *accepted; // the offered type that the window wants
    bool moving;
    ShmSurface icon;
    u32 drag_serial; // of the press that our drag began with
    Data *next;
};
static Data *all;

// ── Transfers ───────────────────────────────────────────────────
typedef struct Transfer Transfer;
struct Transfer {
    int fd, timer;
    char *mime;
    Buf in; // receiving
    ClipFn fn;
    void *user;
    Window *win; // receiving a drop
    Offer *offer;
    float x, y; int mods, landed; // where the button went up, which keys were down then, and Event.landed
    Blob *out; // sending
    size_t sent;
    Transfer *next;
};
static Transfer *transfers;

static void offer_free(Offer *o) {
    if (!o) return;
    wire_destroy(&o->id, o->primary ? 1 : 2);
    for (int i = 0; i < o->types.n; i++) free((char *)o->types.v[i]);
    vec_free(&o->types);
    free(o);
}
static void drop_offer(Offer *o) { // a drop is done
    if (o->action && wlg.data.version >= 3) wire_send(o->id, 3, ""); // finish
    offer_free(o);
}
static void transfer_free(Transfer *t) {
    for (Transfer **p = &transfers; *p; p = &(*p)->next) if (*p == t) { *p = t->next; break; }
    loop_unwatch(t->fd);
    close(t->fd);
    if (t->timer) loop_cancel(t->timer);
    if (t->offer) drop_offer(t->offer);
    blob_unref(t->out);
    buf_free(&t->in);
    free(t->mime);
    free(t);
}
static void received(Transfer *t, bool ok) {
    if (ok) {
        clip_received(t->mime, &t->in);
        if (!t->in.p) buf_add(&t->in, "", 0);
    }
    const char *mime = mime_public(t->mime);
    loop_unwatch(t->fd); // the callback may run the loop
    if (!ok && t->offer) t->offer->action = 0; // then it did not finish either
    if (t->fn) t->fn(mime, ok ? t->in.p : NULL, ok ? t->in.n : 0, t->user);
    else if (t->win) win_emit(t->win, &(Event){.type = ok ? EV_DROP : EV_DRAG_LEAVE, .x = t->x, .y = t->y, .mime = mime, .data = t->in.p, .size = t->in.n, .mods = t->mods, .landed = t->landed});
    transfer_free(t);
}
static void too_slow(void *user) {
    Transfer *t = user;
    t->timer = 0;
    if (t->out) transfer_free(t);
    else received(t, false);
}
static void be_patient(Transfer *t) {
    if (t->timer) loop_cancel(t->timer);
    t->timer = loop_timer(PATIENCE, too_slow, t);
}
static void on_readable(int fd, int revents UNUSED, void *user) {
    Transfer *t = user;
    static char chunk[65536];
    for (int round = 0; round < 16; round++) {
        ssize_t r = read(fd, chunk, sizeof chunk);
        if (r < 0 && errno == EINTR) continue;
        if (r < 0 && errno == EAGAIN) break;
        if (r <= 0) return received(t, r == 0);
        buf_add(&t->in, chunk, (size_t)r);
        if (t->in.n > RECEIVE_MAX) return received(t, false);
    }
    be_patient(t);
}
static void on_writable(int fd, int revents, void *user) {
    Transfer *t = user;
    while (t->sent < t->out->n) {
        ssize_t r = revents & POLLOUT ? write(fd, t->out->data + t->sent, t->out->n - t->sent) : -1;
        if (r < 0 && errno == EINTR && revents & POLLOUT) continue;
        if (r < 0 && errno == EAGAIN && revents & POLLOUT) return be_patient(t);
        if (r <= 0) break; // the reader has gone
        t->sent += (size_t)r;
    }
    transfer_free(t);
}
static void send_blob(int fd, Blob *b) { // takes over both
    if (!b) { close(fd); return; }
    Transfer *t = xcalloc(1, sizeof *t);
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
    t->fd = fd;
    t->out = b;
    t->next = transfers;
    transfers = t;
    loop_watch(fd, POLLOUT, on_writable, t);
    be_patient(t);
}
static Transfer *receive(const Offer *o, const char *type) {
    int fds[2];
    if (pipe2(fds, O_CLOEXEC)) return NULL;
    // Only our end: the flag of the other one would surprise the program that writes to it
    fcntl(fds[0], F_SETFL, O_NONBLOCK);
    fcntl(fds[0], F_SETPIPE_SZ, 1 << 20);
    wire_send(o->id, o->primary ? 0 : 1, "sh", type, fds[1]);
    Transfer *t = xcalloc(1, sizeof *t);
    t->fd = fds[0];
    t->mime = xstrdup(type);
    t->next = transfers;
    transfers = t;
    loop_watch(fds[0], POLLIN, on_readable, t);
    be_patient(t);
    return t;
}

// ── What others offer ───────────────────────────────────────────
static void on_offer(u32 id UNUSED, int op, Msg *m, void *user) {
    Offer *o = user;
    if (op == 0) {
        const char *type = msg_str(m);
        if (*type && !m->bad && o->types.n < TYPES_MAX) vec_push(&o->types, xstrdup(type));
    } else if (op == 2 && !o->primary) o->action = msg_u32(m);
}
static Offer *offer_new(u32 id, bool primary) {
    Offer *o = xcalloc(1, sizeof *o);
    o->id = id;
    o->primary = primary;
    wire_adopt(id, on_offer, o);
    return o;
}
static Offer *claim(Offer **fresh, u32 id) { // the announced offer with this number
    Offer *o = *fresh;
    if (!o || !id || o->id != id) return NULL;
    *fresh = NULL;
    return o;
}
static const Offer *current(bool primary) {
    const Data *d = input_data();
    return !d ? NULL : primary ? d->primary : d->clip;
}
const char *data_offered(bool primary, const char *want) {
    const Offer *o = current(primary);
    return o ? mime_match(o->types.v, o->types.n, want) : NULL;
}
bool data_fetch(bool primary, const char *mime, ClipFn fn, void *user) {
    const Offer *o = current(primary);
    Transfer *t = o ? receive(o, mime) : NULL;
    if (!t) return false;
    t->fn = fn;
    t->user = user;
    return true;
}

// ── What we offer ───────────────────────────────────────────────
static Data *owner(u32 source) { // whose it is: a seat may have gone, and its source with it
    for (Data *d = all; d; d = d->next) if (source && (d->source == source || d->primary_source == source || d->drag_source == source)) return d;
    return NULL;
}
static void on_source(u32 id, int op, Msg *m, void *user) {
    Store *s = user;
    Data *d = owner(id);
    if (op == 1) { // send
        const char *type = msg_str(m);
        if (m->fd < 0 || m->bad) return;
        int fd = m->fd;
        m->fd = -1;
        send_blob(fd, clip_store_get(s, type));
    } else if ((op == 2 || op == 4) && d) { // cancelled, or a drop that is finished
        bool drag = d->drag_source == id;
        wire_destroy(drag ? &d->drag_source : &d->source, 1);
        if (drag) shm_surface_free(&d->icon);
        clip_store_clear(s);
    }
}
static void on_primary_source(u32 id, int op, Msg *m, void *user) {
    Data *d = owner(id);
    if (op == 0) on_source(id, 1, m, user);
    else if (op == 1 && d) {
        wire_destroy(&d->primary_source, 1);
        clip_store_clear(user);
    }
}
static void offer_types(u32 source, const Store *s) {
    bool text = false;
    for (int i = 0; i < s->items.n; i++) {
        const char *type = s->items.v[i].mime;
        if (!mime_is_text(type)) {
            wire_send(source, 0, "s", type);
            if (s == &own_clip && str_ieq(type, "text/uri-list")) wire_send(source, 0, "s", GNOME_FILES);
            continue;
        }
        // Older programs ask for plain text by other names
        for (int a = 0; !text && text_aliases[a]; a++) if (strcmp(text_aliases[a], "text/plain;charset=UTF-8")) wire_send(source, 0, "s", text_aliases[a]);
        text = true;
    }
}
void data_publish(bool primary) {
    if (!input_serial() || !input_data()) return; // nobody has touched us: the compositor would refuse
    // There is one clipboard here: what another seat still offers of ours goes
    for (Data *o = all; o; o = o->next) wire_destroy(primary ? &o->primary_source : &o->source, 1);
    Data *d = input_data();
    if (primary) {
        if (!d->primary_device) return;
        d->primary_source = wire_new(on_primary_source, &own_primary, 0);
        wire_send(wlg.primary.id, 0, "n", d->primary_source);
        offer_types(d->primary_source, &own_primary);
        wire_send(d->primary_device, 0, "ou", d->primary_source, input_serial());
        return;
    }
    if (!d->device) return;
    d->source = wire_new(on_source, &own_clip, 1);
    wire_send(wlg.data.id, 0, "n", d->source);
    offer_types(d->source, &own_clip);
    wire_send(d->device, 1, "ou", d->source, input_serial());
}
static void drag_over_with(Data *d) { // the drag from our window has ended, one way or the other
    wire_destroy(&d->drag_source, 1);
    shm_surface_free(&d->icon);
}
bool data_dragging(void) {
    for (const Data *d = all; d; d = d->next) if (d->drag_source && d->drag_serial == input_press_serial()) return true;
    return false;
}
static bool keys_told; // the compositor has said during this drag which keys are down
void data_drag(Window *w, const Image *icon) {
    Data *d = input_data();
    if (!d || !d->device || !input_press_serial()) { clip_store_clear(&own_drag); return; }
    for (Data *o = all; o; o = o->next) drag_over_with(o);
    d->drag_serial = input_press_serial();
    keys_told = false;
    d->drag_source = wire_new(on_source, &own_drag, 1);
    wire_send(wlg.data.id, 0, "n", d->drag_source);
    offer_types(d->drag_source, &own_drag);
    if (wlg.data.version >= 3) wire_send(d->drag_source, 2, "u", (u32)(COPY | MOVE));
    if (icon && icon->px) d->icon = shm_surface(icon->px, icon->w, icon->h, icon->w, w->scale120);
    wire_send(d->device, 0, "ooou", d->drag_source, ((WlWindow *)w)->surface, d->icon.surface, input_press_serial());
    if (d->icon.surface) shm_surface_show(&d->icon);
    input_taken();
}

// ── Drags over our windows ──────────────────────────────────────
static void accept_drag(Data *d, const Window *w, const char *mime, bool move) {
    if (!d->drag || w != d->over) return;
    const char *type = mime ? mime_match(d->drag->types.v, d->drag->types.n, mime) : NULL;
    if (str_eq(type, d->accepted) && move == d->moving) return; // asked again at every motion
    free(d->accepted);
    d->accepted = type ? xstrdup(type) : NULL;
    d->moving = move;
    wire_send(d->drag->id, 0, "us", d->enter_serial, d->accepted);
    if (wlg.data.version >= 3) wire_send(d->drag->id, 4, "uu", (u32)(!type ? 0 : move ? COPY | MOVE : COPY), (u32)(!type ? 0 : move ? MOVE : COPY));
}
void data_drag_accept(Window *w, const char *mime, bool move) { for (Data *d = all; d; d = d->next) accept_drag(d, w, mime, move); }
static void drag_over(Data *d) {
    if (!d->over || !d->drag) return;
    const char *types[TYPES_MAX + 1];
    int n = 0;
    bool text = false, files = false;
    for (int i = 0; i < d->drag->types.n; i++) files |= str_ieq(d->drag->types.v[i], "text/uri-list");
    for (int i = 0; i < d->drag->types.n; i++) {
        const char *t = d->drag->types.v[i];
        if (files && !strcmp(t, GNOME_FILES)) continue; // the same once more
        if (mime_is_text(t)) { if (text) continue; text = true; }
        types[n++] = mime_public(t);
    }
    types[n] = NULL;
    win_emit(d->over, &(Event){.type = EV_DRAG_OVER, .x = d->x, .y = d->y, .mods = input_mods(), .mimes = types, .own = own_drag.active && d->drag_source});
}
static int drag_lands(Data *d) { // where, and with which keys, is settled now; the number that its data comes under
    static int drops;
    if (++drops <= 0) drops = 1;
    const char *types[] = {mime_public(d->accepted), NULL};
    win_emit(d->over, &(Event){.type = EV_DRAG_OVER, .x = d->x, .y = d->y, .mods = input_mods(), .mimes = types, .own = own_drag.active && d->drag_source, .landed = drops});
    return drops;
}
static void drag_end(Data *d) {
    offer_free(d->drag);
    free(d->accepted);
    d->drag = NULL;
    d->accepted = NULL;
    d->over = NULL;
    d->moving = false;
}
// The keys count as they were when the button went up. But while something is dragged wlroots keeps the keyboard to itself and
// says only after the drop what is down; another compositor says it at once, and what comes after the drop came later. Our own
// drop waits until all has come that was said with it. If that differs, and nothing told of the keys during the drag, it may be
// one or the other: then it is unsure, and somebody is asked
typedef struct { Window *w; Blob *blob; char *mime; float x, y; int mods; bool differs; int landed; } Landed;
static Vec(Landed *) landed;
void data_drag_mods(bool changed) {
    for (int i = 0; i < landed.n; i++) landed.v[i]->differs |= ((landed.v[i]->mods ^ input_mods()) & MOD_CTRL) != 0;
    if (!changed) return;
    for (Data *d = all; d; d = d->next) keys_told |= d->drag_source && !landed.n, drag_over(d); // Ctrl alone, over the same place
}
static void on_landed(u32 id, int op UNUSED, Msg *m UNUSED, void *user) {
    Landed *l = user;
    wire_dead(id);
    for (int i = 0; i < landed.n; i++) if (landed.v[i] == l) { vec_del(&landed, i); break; }
    if (l->w) win_emit(l->w, &(Event){.type = EV_DROP, .x = l->x, .y = l->y, .mime = mime_public(l->mime), .data = l->blob->data, .size = l->blob->n, .own = true, .mods = l->mods, .landed = l->landed, .unsure = l->differs && !keys_told});
    blob_unref(l->blob);
    free(l->mime);
    free(l);
}
static void dropped(Data *d) {
    Window *w = d->over;
    Offer *o = d->drag;
    char *type = d->accepted;
    if (!w || !o) return;
    const int landing = type ? drag_lands(d) : 0;
    d->drag = NULL;
    d->accepted = NULL;
    if (!type) {
        offer_free(o);
        win_emit(w, &(Event){.type = EV_DRAG_LEAVE});
    } else if (own_drag.active && d->drag_source) { // from ourselves: no pipe between us and us
        Blob *b = clip_store_get(&own_drag, type);
        if (b) {
            Landed *l = xcalloc(1, sizeof *l);
            *l = (Landed){w, b, xstrdup(type), d->x, d->y, input_mods(), false, landing};
            vec_push(&landed, l);
            wire_send(1, 0, "n", wire_new(on_landed, l, -1));
        }
        drop_offer(o);
        if (wlg.data.version < 3 && d->drag_source) { // no dnd_finished will come
            drag_over_with(d);
            clip_store_clear(&own_drag);
        }
    } else {
        Transfer *t = receive(o, type);
        if (t) { t->win = w; t->offer = o; t->x = d->x; t->y = d->y; t->mods = input_mods(); t->landed = landing; }
        else { offer_free(o); win_emit(w, &(Event){.type = EV_DRAG_LEAVE, .landed = landing}); }
    }
    free(type);
    drag_end(d);
}

// ── The devices ─────────────────────────────────────────────────
static bool any_source(bool primary) {
    for (const Data *d = all; d; d = d->next) if (primary ? d->primary_source : d->source) return true;
    return false;
}
static void on_device(u32 id UNUSED, int op, Msg *m, void *user) {
    Data *d = user;
    if (op == 0) { // an offer is announced
        u32 offer = msg_u32(m);
        if (m->bad) return;
        offer_free(d->fresh);
        d->fresh = offer_new(offer, false);
    } else if (op == 1) { // enter
        drag_end(d);
        d->enter_serial = msg_u32(m);
        Window *w = window_of(msg_u32(m));
        d->x = msg_fixed(m);
        d->y = msg_fixed(m);
        d->drag = claim(&d->fresh, msg_u32(m));
        d->over = w;
        drag_over(d);
    } else if (op == 2) { // leave
        Window *w = d->over;
        bool open = d->drag;
        drag_end(d);
        if (w && open) win_emit(w, &(Event){.type = EV_DRAG_LEAVE});
    } else if (op == 3) { // motion
        msg_u32(m);
        d->x = msg_fixed(m);
        d->y = msg_fixed(m);
        drag_over(d);
    } else if (op == 4) dropped(d);
    else if (op == 5) { // the clipboard has a new owner
        u32 offer = msg_u32(m);
        offer_free(d->clip);
        d->clip = claim(&d->fresh, offer);
        if (!any_source(false)) clip_store_clear(&own_clip);
    }
}
static void on_primary_device(u32 id UNUSED, int op, Msg *m, void *user) {
    Data *d = user;
    u32 offer = msg_u32(m);
    if (m->bad) return;
    if (op == 0) {
        offer_free(d->fresh_primary);
        d->fresh_primary = offer_new(offer, true);
    } else if (op == 1) {
        offer_free(d->primary);
        d->primary = claim(&d->fresh_primary, offer);
        if (!any_source(true)) clip_store_clear(&own_primary);
    }
}
Data *data_new(u32 seat) {
    Data *d = xcalloc(1, sizeof *d);
    d->next = all;
    all = d;
    if (wlg.data.id) {
        d->device = wire_new(on_device, d, -1);
        wire_send(wlg.data.id, 1, "no", d->device, seat);
    }
    if (wlg.primary.id) {
        d->primary_device = wire_new(on_primary_device, d, -1);
        wire_send(wlg.primary.id, 1, "no", d->primary_device, seat);
    }
    return d;
}
void data_free(Data *d) {
    if (!d) return;
    for (Data **p = &all; *p; p = &(*p)->next) if (*p == d) { *p = d->next; break; }
    drag_end(d);
    offer_free(d->fresh);
    offer_free(d->fresh_primary);
    offer_free(d->clip);
    offer_free(d->primary);
    if (d->drag_source) clip_store_clear(&own_drag);
    drag_over_with(d);
    wire_destroy(&d->source, 1);
    wire_destroy(&d->primary_source, 1);
    wire_destroy(&d->device, wlg.data.version >= 2 ? 2 : -1);
    wire_destroy(&d->primary_device, 1);
    free(d);
}
void data_shutdown(void) { while (transfers) transfer_free(transfers); }
void data_window_closed(Data *d, Window *w) {
    if (d->over == w) drag_end(d);
    for (Transfer *t = transfers; t; t = t->next) if (t->win == w) t->win = NULL;
    for (int i = 0; i < landed.n; i++) if (landed.v[i]->w == w) landed.v[i]->w = NULL;
}
