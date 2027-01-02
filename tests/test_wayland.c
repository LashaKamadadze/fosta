// uses: base/base.c base/loop.c wl/window.c wl/clip.c wl/headless.c wl/wayland.c wl/wire.c wl/input.c wl/data.c wl/cursor.c wl/keymap.c wl/keysym.c wl/compose.c
// A small compositor inside the test: it sees the bytes that we send, and
// sends what no real one would. Real compositors: tests/tools/wl_session.py.
#include "steady.h"
#include "wl/wl.h"
#include <assert.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

// ── Stand-ins for the renderer ──────────────────────────────────
struct Target { int uses; };
static int targets, renders, last_w, last_h;
Target *target_new(void) { targets++; return xcalloc(1, sizeof(Target)); }
void target_free(Target *t) { targets--; free(t); }
void target_forget(Target *t) { t->uses = 0; }
int dl_render(DrawList *d UNUSED, Target *t, u32 *px, int w, int h, int stride, IRect *dmg, int max UNUSED) {
    renders++;
    last_w = w;
    last_h = h;
    for (int y = 0; y < h; y++) px[(size_t)y * (size_t)stride + (size_t)w - 1] = 0xFFFFFFFF;
    dmg[0] = t->uses++ ? (IRect){1, 2, 3, 4} : (IRect){0, 0, w, h};
    return 1;
}
bool png_write(const char *path UNUSED, const u32 *px UNUSED, int w UNUSED, int h UNUSED, int stride UNUSED) { return true; }

// ── The compositor ──────────────────────────────────────────────
static const char *const offered[] = {
    "", "wl_compositor", "wl_shm", "xdg_wm_base", "wp_viewporter", "wp_fractional_scale_manager_v1", "zxdg_decoration_manager_v1",
    "wp_cursor_shape_manager_v1", "zwp_text_input_manager_v3", "wl_data_device_manager", "zwp_primary_selection_device_manager_v1", "xdg_activation_v1",
    "wl_seat", "wl_output",
};
static const u32 versions[] = {0, 6, 1, 6, 1, 1, 1, 1, 1, 3, 1, 1, 9, 4};
enum { OBJS = 4096 };
static struct { char kind[48]; } objs[OBJS]; // by the client's numbers
static int server = -1;
static int seats = 1;
static bool old; // a compositor with version 1 of the basics only
static Buf in;
static int fds_got[64], nfds;
static struct { u32 hint, purpose; char around[40]; int commits, attaches, damages, acks, dest_w, dest_h; int cursors, hot_x, drags; u32 move_seat, dragged; char last_token[64]; } seen;
static u32 last_frame, last_buffer, attached;
// What each configure asked for, by serial, and what the buffers hold: checked at every commit
enum { SIZES = 256 };
static bool strict;
static float scale_now = 1.5f;
static u32 acked, next_serial;
static struct { int w, h; } asked[SIZES], buffers[OBJS];

static void raw(u32 id, int op, const void *body, size_t n, int fd) {
    Buf b = {0};
    u32 head[2] = {id, (u32)(n + 8) << 16 | (u32)op};
    buf_add(&b, head, 8);
    buf_add(&b, body, n);
    struct iovec io = {b.p, b.n};
    union { struct cmsghdr h; char room[CMSG_SPACE(sizeof(int))]; } c = {0};
    struct msghdr m = {.msg_iov = &io, .msg_iovlen = 1};
    if (fd >= 0) {
        m.msg_control = c.room;
        m.msg_controllen = sizeof c.room;
        c.h.cmsg_level = SOL_SOCKET;
        c.h.cmsg_type = SCM_RIGHTS;
        c.h.cmsg_len = CMSG_LEN(sizeof(int));
        memcpy(CMSG_DATA(&c.h), &fd, sizeof fd);
    }
    if (sendmsg(server, &m, MSG_NOSIGNAL) < 0) {}
    buf_free(&b);
}
static void event(u32 id, int op, const char *sig, ...) { // u i f s a (count, then u32s) h
    Buf b = {0};
    int fd = -1;
    va_list ap;
    va_start(ap, sig);
    for (; *sig; sig++) {
        u32 v = 0;
        if (*sig == 'h') { fd = va_arg(ap, int); continue; }
        if (*sig == 's') {
            const char *s = va_arg(ap, const char *);
            v = (u32)strlen(s) + 1;
            buf_add(&b, &v, 4);
            buf_add(&b, s, v);
            buf_add(&b, "\0\0\0", -v & 3);
            continue;
        }
        if (*sig == 'a') {
            u32 n = va_arg(ap, u32), bytes = n * 4;
            buf_add(&b, &bytes, 4);
            for (; n; n--) { v = va_arg(ap, u32); buf_add(&b, &v, 4); }
            continue;
        }
        v = *sig == 'f' ? (u32)(i32)(va_arg(ap, double) * 256) : va_arg(ap, u32);
        buf_add(&b, &v, 4);
    }
    va_end(ap);
    raw(id, op, b.p, b.n, fd);
    buf_free(&b);
}
static u32 find(const char *kind) { // the newest of its kind
    for (int i = OBJS - 1; i > 0; i--) if (!strcmp(objs[i].kind, kind)) return (u32)i;
    return 0;
}
static void made(u32 id, const char *kind) { if (id < OBJS) snprintf(objs[id].kind, sizeof objs[id].kind, "%s", kind); }
static void gone(u32 id) { objs[id].kind[0] = 0; event(1, 1, "u", id); }
static void request(u32 id, int op, const u32 *a, size_t words) {
    if (id >= OBJS) return;
    const char *k = objs[id].kind;
    #define IS(name, number) (!strcmp(k, name) && op == number)
    if (id == 1 && op == 0) { event(a[0], 0, "u", 1u); event(1, 1, "u", a[0]); }
    else if (id == 1) { made(a[0], "registry"); for (int i = 1; i < COUNT(offered); i++) if (!old || i <= 3 || i >= 12) event(a[0], 0, "usu", (u32)i, offered[i], old ? 1 : versions[i]);
        if (seats > 1) event(a[0], 0, "usu", (u32)COUNT(offered), "wl_seat", 5u); }
    else if (IS("registry", 0)) {
        u32 n = a[0] == COUNT(offered) ? 12 : a[0];
        assert(n < COUNT(offered));
        u32 new = a[words - 1];
        made(new, offered[n]);
        assert(a[words - 2] <= versions[n]);
        if (!strcmp(objs[new].kind, "wl_seat")) event(new, 0, "u", 7u);
        if (!strcmp(objs[new].kind, "wl_output")) event(new, 3, "i", 1);
    } else if (IS("wl_compositor", 0)) made(a[0], "surface");
    else if (IS("wl_compositor", 1)) made(a[0], "region");
    else if (IS("region", 0)) gone(id);
    else if (IS("xdg_wm_base", 2)) made(a[0], "xdg");
    else if (IS("xdg", 1)) made(a[0], "toplevel");
    else if (IS("device", 0)) { seen.drags++; seen.dragged = a[0]; }
    else if (IS("toplevel", 5)) seen.move_seat = a[0];
    else if (IS("xdg", 4)) { seen.acks++; acked = a[0]; }
    else if (IS("wp_viewporter", 1)) made(a[0], "viewport");
    else if (IS("viewport", 2)) { seen.dest_w = (int)a[0]; seen.dest_h = (int)a[1]; }
    else if (IS("wp_fractional_scale_manager_v1", 1)) made(a[0], "fractional");
    else if (IS("zxdg_decoration_manager_v1", 1)) made(a[0], "deco");
    else if (IS("wl_seat", 0)) made(a[0], "pointer");
    else if (IS("wl_seat", 1)) made(a[0], "keyboard");
    else if (IS("wl_seat", 2)) made(a[0], "touch");
    else if (IS("pointer", 0)) { seen.cursors++; seen.hot_x = (int)a[2]; }
    else if (IS("wl_shm", 0)) made(a[0], "pool");
    else if (IS("pool", 0)) { made(a[0], "buffer"); last_buffer = a[0]; if (a[0] < OBJS) { buffers[a[0]].w = (int)a[2]; buffers[a[0]].h = (int)a[3]; } }
    else if (IS("pool", 1) || IS("buffer", 0) || IS("offer", 2) || IS("source", 1)) gone(id);
    else if (IS("surface", 3)) { last_frame = a[0]; made(a[0], "frame"); }
    else if (IS("surface", 1)) { seen.attaches++; attached = a[0]; }
    else if (IS("surface", 9) || IS("surface", 2)) seen.damages++;
    else if (IS("surface", 6)) {
        seen.commits++;
        if (strict && attached && acked < SIZES && asked[acked].w) { // the picture covers the size that was acknowledged
            assert(seen.dest_w == asked[acked].w && seen.dest_h == asked[acked].h);
            assert(buffers[attached].w == (int)((float)seen.dest_w * scale_now + 0.5f) && buffers[attached].h == (int)((float)seen.dest_h * scale_now + 0.5f));
        }
    }
    else if (IS("surface", 0) || IS("xdg", 0) || IS("toplevel", 0) || IS("deco", 0) || IS("viewport", 0) || IS("fractional", 0)) gone(id);
    else if (IS("wl_data_device_manager", 0)) made(a[0], "source");
    else if (IS("wl_data_device_manager", 1)) made(a[0], "device");
    else if (IS("zwp_primary_selection_device_manager_v1", 1)) made(a[0], "primary");
    else if (IS("zwp_text_input_manager_v3", 1)) made(a[0], "text");
    else if (IS("text", 3)) snprintf(seen.around, sizeof seen.around, "%.*s", (int)a[0], (const char *)(a + 1));
    else if (IS("text", 5)) seen.hint = a[0], seen.purpose = a[1];
    else if (IS("xdg_activation_v1", 1)) made(a[0], "token");
    else if (IS("xdg_activation_v1", 2)) snprintf(seen.last_token, sizeof seen.last_token, "%.*s", (int)MIN(a[0], 60u), (const char *)(a + 1));
}
static void serve(void) { // everything that has arrived
    static char data[65536];
    for (;;) {
        union { struct cmsghdr h; char room[CMSG_SPACE(32 * sizeof(int))]; } c;
        struct iovec io = {data, sizeof data};
        struct msghdr m = {.msg_iov = &io, .msg_iovlen = 1, .msg_control = c.room, .msg_controllen = sizeof c.room};
        ssize_t r = recvmsg(server, &m, MSG_DONTWAIT | MSG_CMSG_CLOEXEC);
        if (r <= 0) break;
        for (struct cmsghdr *h = CMSG_FIRSTHDR(&m); h; h = CMSG_NXTHDR(&m, h))
            for (size_t i = 0; i < (h->cmsg_len - CMSG_LEN(0)) / sizeof(int); i++) {
                int fd;
                memcpy(&fd, CMSG_DATA(h) + i * sizeof fd, sizeof fd);
                if (nfds < COUNT(fds_got)) fds_got[nfds++] = fd;
                else close(fd);
            }
        buf_add(&in, data, (size_t)r);
    }
    while (in.n >= 8) {
        u32 head[2], body[1100] = {0};
        memcpy(head, in.p, 8);
        size_t size = head[1] >> 16;
        assert(size >= 8 && size <= 4096 && size % 4 == 0);
        if (in.n < size) break;
        memcpy(body, in.p + 8, size - 8);
        buf_drop(&in, size);
        request(head[0], (int)(head[1] & 0xFFFF), body, (size - 8) / 4);
    }
}
static void forget_fds(void) { while (nfds) close(fds_got[--nfds]); }
static void *serve_start(void *stop) {
    while (!*(volatile bool *)stop) { struct pollfd p = {server, POLLIN, 0}; poll(&p, 1, 5); serve(); }
    return NULL;
}
static void turn(void) { for (int i = 0; i < 4; i++) { loop_step(0); serve(); } }

static bool start(void) {
    int s[2];
    static bool stop;
    stop = false;
    memset(objs, 0, sizeof objs);
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, s)) return false;
    server = s[0];
    char num[12];
    snprintf(num, sizeof num, "%d", s[1]);
    setenv("WAYLAND_SOCKET", num, 1);
    pthread_t th;
    pthread_create(&th, NULL, serve_start, &stop);
    bool ok = plat_init(false);
    stop = true;
    pthread_join(th, NULL);
    return ok;
}

// ── The application ─────────────────────────────────────────────
static Buf events;
static Window *windows_first;
static bool again;
static void on_event(Window *w, const Event *e, void *user UNUSED) {
    float ww, h, s;
    switch (e->type) {
    case EV_FRAME: if (again) win_redraw(w); win_present(w, NULL); break;
    case EV_KEY: buf_fmt(&events, "key %x/%d%s ", e->key, e->mods, e->repeat ? "r" : ""); break;
    case EV_TEXT: buf_fmt(&events, "text %s ", e->text); break;
    case EV_PREEDIT: buf_fmt(&events, "preedit %s ", e->text); break;
    case EV_BUTTON: buf_fmt(&events, "%s%d@%.0f,%.0f*%d ", e->down ? "down" : "up", e->button, e->x, e->y, e->clicks); break;
    case EV_MOTION: if (e->touch) buf_fmt(&events, "at%.0f,%.0f ", e->x, e->y); break;
    case EV_SCROLL: buf_fmt(&events, "%sscroll %.0f,%.0f%s%s ", e->mods & MOD_CTRL ? "ctrl+" : "", e->dx, e->dy, e->smooth ? "~" : "", e->stop ? "." : ""); break;
    case EV_LEAVE: buf_str(&events, "leave "); break;
    case EV_CANCEL: buf_str(&events, "cancel "); break;
    case EV_FOCUS: buf_fmt(&events, "focus%d ", e->focused); break;
    case EV_RESIZE: win_size(w, &ww, &h, &s); buf_fmt(&events, "size %.0fx%.0f*%.2f ", ww, h, s); break;
    case EV_CLOSE: buf_str(&events, "close "); break;
    case EV_DRAG_OVER: if (e->landed) buf_fmt(&events, "lands%d ", e->landed); else buf_fmt(&events, "over %s ", e->mimes[0] ? e->mimes[0] : "-"); win_drag_accept(w, "text/uri-list", false); break;
    case EV_DRAG_LEAVE: if (e->landed) buf_fmt(&events, "lost%d ", e->landed); else buf_str(&events, "dragleave "); break;
    case EV_DROP: buf_fmt(&events, "drop%d %s %s ", e->landed, e->mime, (const char *)e->data); break;
    default: break;
    }
}
static void expect_at(int line, const char *want) {
    turn();
    if (strcmp(events.p ? events.p : "", want)) die("line %d: got \"%s\", not \"%s\"", line, events.p ? events.p : "", want);
    buf_free(&events);
}
#define expect(want) expect_at(__LINE__, want)
static void configure(int w, int h, u32 state) {
    event(find("toplevel"), 0, "iia", w, h, state ? 1u : 0u, state);
    u32 serial = ++next_serial;
    if (serial < SIZES) { asked[serial].w = w; asked[serial].h = h; }
    event(find("xdg"), 0, "u", serial);
}
static void frame_done(void) { u32 f = last_frame; event(f, 0, "u", 0u); gone(f); }
static void pasted(const char *mime, const void *data, size_t n, void *user UNUSED) { buf_fmt(&events, "paste %s %s %zu ", mime, data ? (const char *)data : "-", n); }

static void windows_and_drawing(Window *w) {
    turn();
    assert(!renders); // nothing before the first configure
    event(find("deco"), 0, "u", 2u);
    event(find("fractional"), 0, "u", 180u);
    configure(0, 0, 0);
    expect("size 400x300*1.50 ");
    assert(renders == 1 && last_w == 600 && last_h == 450 && seen.dest_w == 400 && seen.dest_h == 300 && seen.acks == 1 && win_decorated(w));
    // One frame at a time, however often it asks
    win_redraw(w);
    turn();
    assert(renders == 1);
    event(attached, 0, ""); // released
    frame_done();
    int commits = seen.commits;
    turn();
    assert(renders == 2 && seen.commits == commits + 1);
    frame_done();
    turn();
    assert(renders == 2); // at rest
    // The compositor keeps every buffer: at most three, then we wait
    for (int i = 0; i < 6; i++) { win_redraw(w); turn(); frame_done(); turn(); }
    assert(renders == 4 && targets == 3);
    event(attached, 0, "");
    turn();
    assert(renders == 5);
    // Suspended: draws nothing, and does not acknowledge a size that its picture does not have
    strict = true;
    commits = seen.commits;
    int acks = seen.acks;
    configure(400, 300, 9);
    turn();
    assert(renders == 5 && seen.acks == acks + 1 && seen.commits == commits + 1); // the same size: at once
    configure(500, 320, 9);
    configure(520, 330, 9);
    expect("size 500x320*1.50 size 520x330*1.50 ");
    assert(renders == 5 && seen.acks == acks + 1 && seen.commits == commits + 1);
    configure(520, 330, 0); // shown again
    turn();
    assert(renders == 6 && last_w == 780 && last_h == 495 && seen.acks == acks + 2 && acked == next_serial);
    // On an invisible workspace no frame is ever done, and no buffer released: a new size is drawn all the same
    configure(501, 321, 0);
    expect("size 501x321*1.50 ");
    assert(renders == 7 && last_w == 752 && last_h == 482 && acked == next_serial);
    win_redraw(w);
    turn();
    assert(renders == 7); // but nothing else is
    // Dragged by an edge, with the compositor slow to give buffers back
    for (int i = 0; i < 40; i++) {
        configure(500 + i * 7, 400 - i * 3, 3);
        if (i % 3 == 0) configure(501 + i * 7, 400 - i * 3, 3); // two at once: the later one counts
        u32 old_buffer = attached;
        turn();
        assert(acked == next_serial && last_w == (int)((float)(500 + (i % 3 == 0) + i * 7) * 1.5f + 0.5f));
        if (i % 4 == 0) event(old_buffer, 0, "");
    }
    buf_free(&events);
    strict = false;
    configure(-5, INT32_MAX, 0);
    turn();
    assert(last_h <= 16384 * 3 / 2);
    configure(400, 300, 1);
    turn();
    buf_free(&events);
    assert(win_maximized(w) && last_w == 600);
    event(find("toplevel"), 1, "");
    expect("close ");
}
static void finger(int op, i32 id, double x, double y) {
    u32 t = find("touch"), surface = find("surface");
    if (op == 0) event(t, 0, "uuuiff", 50u, 0u, surface, id, x, y);
    else if (op == 1) event(t, 1, "uui", 51u, 0u, id);
    else if (op == 2) event(t, 2, "uiff", 0u, id, x, y);
    else event(t, 4, "");
}
static void hold(void) { turn(); live(0.55); }
static void touch(void) {
    double first = now_s();
    finger(0, 3, 10, 20);
    finger(1, 3, 0, 0);
    expect("scroll 0,0~ at10,20 down0@10,20*1 up0@10,20*1 leave ");
    finger(0, 3, 18, 28); // fingers are not as exact as a mouse
    finger(1, 3, 0, 0);
    turn();
    if (now_s() - first > .3 && events.p && strstr(events.p, "down0@18,28*1")) { buf_free(&events); hold(); touch(); return; } // the machine stood still between the two taps: they were two and not one
    expect("scroll 0,0~ at18,28 down0@18,28*2 up0@18,28*2 leave ");
    finger(0, 4, 10, 100);
    finger(2, 4, 10, 97); // not far enough to mean anything
    finger(2, 9, 0, 0);   // nobody's
    finger(2, 4, 10, 80);
    finger(2, 4, 12, 70);
    finger(1, 4, 0, 0);
    expect("scroll 0,0~ scroll 0,20~ scroll -2,10~ scroll 0,0~. ");
    // Held and lifted: the menu. Held and moved: a drag
    finger(0, 5, 30, 30);
    hold();
    expect("scroll 0,0~ at30,30 ");
    finger(1, 5, 0, 0);
    expect("at30,30 down1@30,30*1 up1@30,30*1 leave ");
    finger(0, 5, 30, 30);
    hold();
    finger(2, 5, 60, 40);
    finger(0, 6, 90, 90); // a second finger gives it up: what was carried goes back and is not let go of where it happens to be, for nobody lifts two fingers on purpose over the trash
    finger(2, 5, 70, 50);
    finger(1, 5, 0, 0);
    finger(1, 6, 0, 0);
    expect("scroll 0,0~ at30,30 down0@30,30*1 at60,40 cancel up0@-10000,-10000*1 leave ");
    // one that only holds, and has moved nothing yet: the second one does not disturb it, and lifted it asks for the menu
    finger(0, 5, 30, 30);
    hold();
    finger(0, 6, 90, 90);
    finger(1, 5, 0, 0);
    finger(1, 6, 0, 0);
    expect("scroll 0,0~ at30,30 at30,30 down1@30,30*1 up1@30,30*1 leave ");
    // Two fingers: tap, scroll, pinch
    finger(0, 1, 100, 100);
    finger(0, 2, 150, 100);
    finger(1, 1, 0, 0);
    finger(1, 2, 0, 0);
    expect("scroll 0,0~ at100,100 down1@100,100*1 up1@100,100*1 leave ");
    finger(0, 1, 100, 100);
    finger(0, 2, 150, 100);
    finger(2, 1, 100, 80);
    finger(2, 2, 150, 80);
    finger(1, 2, 0, 0);
    finger(2, 1, 100, 10); // the one that stays means nothing any more
    finger(1, 1, 0, 0);
    expect("scroll 0,0~ scroll 0,10~ scroll 0,10~ scroll 0,0~. ");
    finger(0, 1, 100, 100);
    finger(0, 2, 200, 100);
    finger(2, 2, 217, 100); // 17 %: two steps
    finger(2, 2, 200, 100);
    finger(1, 1, 0, 0);
    finger(1, 2, 0, 0);
    expect("scroll 0,0~ ctrl+scroll 0,-35 ctrl+scroll 0,-35 ctrl+scroll 0,35 ctrl+scroll 0,35 ");
    // The compositor takes it over, or we give it to the compositor
    finger(0, 1, 100, 100);
    hold();
    finger(2, 1, 100, 150);
    finger(3, 0, 0, 0);
    expect("scroll 0,0~ at100,100 down0@100,100*1 at100,150 cancel up0@-10000,-10000*1 leave ");
    finger(0, 1, 100, 100);
    finger(2, 1, 100, 120);
    turn();
    win_start_move(windows_first);
    finger(0, 2, 5, 5); // and this is a new touch
    finger(1, 2, 0, 0);
    turn();
    buf_free(&events);
    finger(0, 7, 250, 250);
    finger(1, 7, 0, 0);
    turn();
    assert(events.p && strstr(events.p, "down0@250,250*"));
    buf_free(&events);
}
static int keymap_fd(void) {
    Buf b = {0};
    if (!read_file("tests/data/keymap/us_ge.xkb", &b)) die("no keymap");
    int fd = memfd_create("keymap", MFD_CLOEXEC);
    if (write(fd, b.p, b.n + 1) < 0) die("memfd");
    buf_free(&b);
    return fd;
}
static void key(u32 code, bool down) { event(find("keyboard"), 3, "uuuu", 64u, 0u, code, down ? 1u : 0u); }
#define hold_key(code, seen) do { key(code, true); assert(COMES((serve(), events.p && strstr(events.p, seen)))); } while (0) // until it repeats
#define quiet() do { turn(); buf_free(&events); live(.2); expect(""); } while (0) // at 100 a second
static void repeats(int fd) { // only while it is held, here, and with the keymap that it was pressed with
    u32 k = find("keyboard"), s = find("surface");
    event(k, 1, "uua", 60u, s, 0u);
    hold_key(30, "key 61/0r ");
    key(30, false);
    quiet();
    hold_key(30, "key 61/0r "); // another one takes over: no more of the first, and nothing goes on when that is let go
    hold_key(48, "key 62/0r ");
    key(30, false);
    turn();
    buf_free(&events);
    assert(COMES((serve(), events.p && strstr(events.p, "key 62/0r "))) && !strstr(events.p, "key 61"));
    key(42, true); // Shift does not repeat, and takes nothing over
    turn();
    buf_free(&events);
    assert(COMES((serve(), events.p && strstr(events.p, "key 62/0r "))));
    key(42, false);
    key(48, false);
    quiet();
    hold_key(48, "key 62/0r "); // gone to another window and back
    event(k, 2, "uu", 63u, s);
    event(k, 1, "uua", 60u, s, 0u);
    quiet();
    hold_key(48, "key 62/0r ");
    event(k, 0, "uhu", 1u, fd, 3u << 20);
    quiet();
    hold_key(48, "key 62/0r ");
    event(k, 5, "ii", 0, 50); // the person has switched it off
    quiet();
    event(k, 5, "ii", 100, 50);
    event(k, 2, "uu", 63u, s);
    expect("focus0 ");
}
static void closed_with_a_key_held(Window *w) {
    event(find("keyboard"), 1, "uua", 60u, find("surface"), 0u);
    hold_key(30, "key 61/0r ");
    win_close(w);
    turn();
    buf_free(&events);
    double since = now_s();
    loop_step(.3);
    assert(now_s() - since > .25); // nothing is left that wakes the program
}
static void keyboard(Window *w) {
    u32 k = find("keyboard"), s = find("surface");
    int fd = keymap_fd();
    event(k, 0, "uhu", 1u, fd, 3u << 20); // says more than there is
    event(k, 5, "ii", 100, 50);
    event(k, 1, "uua", 60u, s, 0u);
    event(k, 3, "uuuu", 61u, 0u, 30u, 1u);
    event(k, 3, "uuuu", 62u, 0u, 30u, 0u);
    expect("focus1 key 61/0 text a ");
    event(k, 4, "uuuuu", 0u, 0u, 0u, 0u, 1u); // Georgian
    event(k, 3, "uuuu", 61u, 0u, 30u, 1u);
    event(k, 3, "uuuu", 62u, 0u, 30u, 0u);
    expect("key 61/0 text ა "); // no text field: the Latin letter as the key
    win_text_input(w, true, rect(1, 2, 3, 4), "", 0, 0);
    event(k, 3, "uuuu", 61u, 0u, 30u, 1u);
    event(k, 3, "uuuu", 62u, 0u, 30u, 0u);
    expect("key 10d0/0 text ა ");
    event(k, 4, "uuuuu", 0u, 4u, 0u, 0u, 1u);
    event(k, 3, "uuuu", 61u, 0u, 46u, 1u);
    event(k, 3, "uuuu", 62u, 0u, 46u, 0u);
    expect("key 63/2 ");
    event(k, 4, "uuuuu", 0u, 0u, 0u, 0u, 0u);
    event(k, 3, "uuuu", 61u, 0u, 48u, 1u);
    assert(COMES((serve(), events.p && strstr(events.p, "key 62/0r text b "))));
    event(k, 2, "uu", 63u, s);
    turn();
    assert(strstr(events.p, "focus0 "));
    buf_free(&events);
    live(0.05);
    expect(""); // the repeat ended with the focus
    repeats(fd);
    close(fd);
    // An input method
    u32 t = find("text");
    event(t, 0, "u", s);
    event(t, 2, "sii", "かん", 0, 6);
    event(t, 5, "u", 1u);
    event(t, 3, "s", "漢");
    event(t, 5, "u", 2u);
    expect("preedit かん preedit  text 漢 ");
    // A password: it is told what it is, and nothing of it (672)
    win_text_input(w, true, rect(1, 2, 3, 4), "dear", 4, 4);
    expect("");
    assert(!strcmp(seen.around, "dear") && !seen.hint && !seen.purpose);
    win_text_input(w, true, rect(1, 2, 3, 4), NULL, 0, 0);
    expect("");
    assert(!*seen.around && seen.hint == 0xC0 && seen.purpose == 8);
    win_text_input(w, true, rect(1, 2, 3, 4), "", 0, 0);
    expect("");
    assert(!seen.hint && !seen.purpose);
}
static void pointer(void) {
    u32 p = find("pointer"), s = find("surface");
    event(p, 0, "uuff", 70u, s, 5.0, 6.0);
    event(p, 5, "");
    event(p, 6, "u", 0u);
    event(p, 9, "ui", 0u, 30); // a quarter of a notch
    event(p, 4, "uuf", 0u, 0u, 3.75);
    event(p, 5, "");
    event(p, 3, "uuuu", 71u, 0u, 0x110u, 1u);
    event(p, 1, "uu", 72u, s); // taken away with the button down
    expect("scroll 0,20 down0@5,6*1 up0@-10000,-10000*1 leave ");
}
static void clipboard_and_drops(void) {
    u32 d = find("device"), s = find("surface"), offer = 0xFF000000;
    int p[2];
    event(d, 0, "u", offer);
    event(offer, 0, "s", "UTF8_STRING");
    event(offer, 0, "s", "image/png");
    event(d, 5, "u", offer);
    turn();
    assert(clip_has("text/plain") && clip_has("image/*") && !clip_has("text/html"));
    forget_fds();
    clip_get((const char *const[]){"text/html", "text/plain", NULL}, pasted, NULL);
    turn();
    assert(nfds == 1 && write(fds_got[0], "\xFF\xFE" "a\0\xD0\x10", 6) == 6); // UTF-16, as some do
    forget_fds();
    expect("paste text/plain aა 4 ");
    // Our own contents, from memory, and for others through a pipe
    clip_set((ClipItem[]){{"text/plain", "mine", 4}}, 1);
    clip_get((const char *const[]){"text/plain", NULL}, pasted, NULL);
    expect("paste text/plain mine 4 ");
    assert(!pipe(p));
    event(find("source"), 1, "sh", "TEXT", p[1]);
    turn();
    close(p[1]);
    char got[8] = "";
    assert(read(p[0], got, 8) == 4 && !strcmp(got, "mine"));
    close(p[0]);
    event(find("source"), 2, "");
    turn();
    assert(!clip_has("text/plain") || clip_has("image/png")); // somebody else's now
    // Copied files, from a file manager that has only GNOME's type for them, and for such a one
    offer++;
    event(d, 0, "u", offer);
    event(offer, 0, "s", "x-special/gnome-copied-files");
    event(d, 5, "u", offer);
    turn();
    assert(clip_has("text/uri-list"));
    forget_fds();
    clip_get((const char *const[]){"text/uri-list", NULL}, pasted, NULL);
    turn();
    assert(nfds == 1 && write(fds_got[0], "cut\nfile:///a%20b\nfile:///c", 27) == 27);
    forget_fds();
    expect("paste text/uri-list file:///a%20b\r\nfile:///c\r\n 26 ");
    clip_set((ClipItem[]){{"text/uri-list", "file:///x\r\nfile:///y\r\n", 22}}, 1);
    turn();
    assert(!pipe(p));
    event(find("source"), 1, "sh", "x-special/gnome-copied-files", p[1]);
    turn();
    close(p[1]);
    char gnome[64] = "";
    assert(read(p[0], gnome, 63) == 24 && !strcmp(gnome, "copy\nfile:///x\nfile:///y"));
    close(p[0]);
    // A file dropped from another program
    offer++;
    event(d, 0, "u", offer);
    made(offer & 0xFFF, "");
    event(offer, 0, "s", "text/uri-list");
    event(d, 1, "uuffu", 80u, s, 1.0, 2.0, offer);
    event(d, 3, "uff", 0u, 3.0, 4.0);
    expect("over text/uri-list over text/uri-list ");
    forget_fds();
    event(d, 4, "");
    turn();
    assert(nfds == 1 && write(fds_got[0], "file:///x", 9) == 9);
    forget_fds();
    expect("lands1 drop1 text/uri-list file:///x ");
    // Two on their way: what belongs to which is told by a number, in whatever order they come
    int mine[3];
    for (int i = 0; i < 3; i++) {
        offer++;
        event(d, 0, "u", offer);
        made(offer & 0xFFF, "");
        event(offer, 0, "s", "text/uri-list");
        event(d, 1, "uuffu", 81u, s, 1.0, 2.0, offer);
        event(d, 4, "");
        turn();
        assert(nfds == 1 && (mine[i] = dup(fds_got[0])) >= 0);
        forget_fds();
    }
    expect("over text/uri-list lands2 over text/uri-list lands3 over text/uri-list lands4 ");
    assert(write(mine[1], "file:///b", 9) == 9);
    close(mine[1]);
    turn();
    assert(write(mine[0], "file:///a", 9) == 9);
    close(mine[0]);
    turn();
    expect("drop3 text/uri-list file:///b drop2 text/uri-list file:///a ");
    close(mine[2]); // nothing in it: an empty list
    turn();
    expect("drop4 text/uri-list  ");
}

static u32 second(const char *kind, u32 first) { for (u32 i = first + 1; i < OBJS; i++) if (!strcmp(objs[i].kind, kind)) return i; return 0; }
static void two_seats(void) {
    memset(&seen, 0, sizeof seen);
    seats = 2;
    assert(start());
    Window *w = win_open("Seats", 300, 200, 0, 0, on_event, NULL);
    turn();
    configure(0, 0, 0);
    turn();
    buf_free(&events);
    u32 s = find("surface"), pb = find("pointer"), pa = 0, kb = find("keyboard"), ka = 0, db = find("device"), da = 0;
    for (u32 i = 1; i < OBJS; i++) {
        if (!pa && !strcmp(objs[i].kind, "pointer")) pa = i;
        if (!ka && !strcmp(objs[i].kind, "keyboard")) ka = i;
        if (!da && !strcmp(objs[i].kind, "device")) da = i;
    }
    assert(pa != pb && ka != kb && da != db && second("text", 0) != find("text"));
    event(ka, 1, "uua", 1u, s, 0u);
    event(kb, 1, "uua", 2u, s, 0u);
    event(ka, 2, "uu", 3u, s);
    expect("focus1 "); // the other one still has it
    event(kb, 2, "uu", 3u, s);
    expect("focus0 ");
    event(pa, 0, "uuff", 70u, s, 5.0, 6.0);
    event(pb, 0, "uuff", 71u, s, 50.0, 60.0);
    event(pa, 3, "uuuu", 72u, 0u, 0x110u, 1u);
    event(pb, 3, "uuuu", 73u, 0u, 0x111u, 1u);
    event(pa, 3, "uuuu", 74u, 0u, 0x110u, 0u);
    event(pb, 3, "uuuu", 75u, 0u, 0x111u, 0u);
    expect("down0@5,6*1 down1@50,60*1 up0@5,6*1 up1@50,60*1 ");
    // Each has its own clipboard; the one used last counts
    event(da, 0, "u", 0xFF000000);
    event(0xFF000000, 0, "s", "image/png");
    event(da, 5, "u", 0xFF000000);
    event(db, 0, "u", 0xFF000001);
    event(0xFF000001, 0, "s", "text/html");
    event(db, 5, "u", 0xFF000001);
    turn();
    assert(clip_has("text/html") && !clip_has("image/png"));
    event(pa, 2, "uff", 0u, 1.0, 1.0);
    turn();
    assert(clip_has("image/png") && !clip_has("text/html"));
    win_start_move(w);
    turn();
    assert(seen.move_seat && seen.move_seat != find("wl_seat"));
    event(find("registry"), 1, "u", (u32)COUNT(offered)); // the second one is unplugged
    turn();
    event(pa, 3, "uuuu", 76u, 0u, 0x110u, 1u);
    expect("leave down0@1,1*1 ");
    plat_shutdown();
    serve();
    close(server);
    seats = 1;
}
static void old_compositor(void) { // no scaling, no named cursors, no frames of pointer events, no clipboard
    char dir[] = "/tmp/fosta-test-XXXXXX", path[256];
    if (!mkdtemp(dir)) die("no temporary directory");
    snprintf(path, sizeof path, "%s/default/cursors", dir);
    make_dirs(path);
    u32 file[16 + 9 + 24 * 24] = {0x72756358, 16, 0x10000, 1, 0xFFFD0002, 24, 28, 36, 0xFFFD0002, 24, 1, 24, 24, 3, 4, 0};
    strcat(path, "/default");
    write_file(path, file, sizeof file, 0600);
    setenv("XCURSOR_PATH", dir, 1);
    unsetenv("XDG_DATA_DIRS");
    old = true;
    renders = 0;
    assert(start());
    Window *w = win_open("Old", 300, 200, 0, 0, on_event, NULL);
    turn();
    configure(0, 0, 0);
    turn();
    assert(renders == 1 && last_w == 300 && !win_decorated(w));
    u32 p = find("pointer");
    event(p, 0, "uuff", 70u, find("surface"), 5.0, 6.0);
    event(p, 4, "uuf", 0u, 0u, 15.0);
    expect("scroll 0,80 ");
    assert(seen.cursors == 1 && seen.hot_x == 3);
    win_set_cursor(w, CUR_HIDDEN);
    clip_set((ClipItem[]){{"text/plain", "x", 1}}, 1); // works inside the program still
    clip_get((const char *const[]){"text/plain", NULL}, pasted, NULL);
    expect("paste text/plain x 1 ");
    plat_shutdown();
    serve();
    close(server);
    unlink(path);
    *strrchr(path, '/') = 0; rmdir(path);
    *strrchr(path, '/') = 0; rmdir(path);
    rmdir(dir);
}

static void drag_once(Window *w) { // asked twice before the view noticed: the first drag goes on
    event(find("pointer"), 0, "uuff", 90u, find("surface"), 5.0, 6.0);
    event(find("pointer"), 3, "uuuu", 91u, 0u, 0x110u, 1u);
    turn();
    int before = seen.drags;
    drag_start(w, (ClipItem[]){{"text/plain", "one", 3}}, 1, NULL, NULL, NULL);
    drag_start(w, (ClipItem[]){{"text/plain", "two", 3}}, 1, NULL, NULL, NULL);
    turn();
    assert(seen.drags == before + 1);
    int p[2];
    char got[8] = "";
    assert(!pipe(p));
    event(seen.dragged, 1, "sh", "text/plain", p[1]);
    turn();
    close(p[1]);
    assert(read(p[0], got, 8) == 3 && !strcmp(got, "one"));
    close(p[0]);
    event(seen.dragged, 2, ""); // over: the next press may drag again
    event(find("pointer"), 3, "uuuu", 92u, 0u, 0x110u, 0u);
    event(find("pointer"), 3, "uuuu", 93u, 0u, 0x110u, 1u);
    turn();
    drag_start(w, (ClipItem[]){{"text/plain", "three", 5}}, 1, NULL, NULL, NULL);
    turn();
    assert(seen.drags == before + 2);
    event(seen.dragged, 2, "");
    turn();
    buf_free(&events);
}

// ── Nonsense ────────────────────────────────────────────────────
static u32 seed;
static u32 rnd(u32 n) { seed = seed * 1664525 + 1013904223; return (seed >> 8) % n; }
static void quit_quietly(void) { _exit(1); }
static int nonsense(u32 with) { // in a process of its own
    seed = with;
    if (!getenv("SHOW") && !freopen("/dev/null", "w", stderr)) return 3;
    if (!start()) return 2;
    plat_on_lost(quit_quietly);
    Window *w = win_open("x", 300, 200, 0, 0, on_event, NULL);
    win_text_input(w, true, rect(0, 0, 1, 1), "abc", 1, 1);
    configure(0, 0, 0);
    turn();
    for (int i = 0; i < 400; i++) {
        u32 id = rnd(8) ? 1 + rnd(60) : rnd(2) ? 0xFF000000 + rnd(4) : rnd(UINT32_MAX);
        u32 body[24];
        int words = with % 2 ? (int)rnd(8) : 24, op = (int)rnd(12), fd = rnd(10) ? -1 : open("/dev/null", O_RDWR | O_CLOEXEC);
        if (id == 1 && op == 0) continue; // an error, which would end it
        // Mostly numbers that mean something: objects, small counts, now and then anything at all
        for (int k = 0; k < words; k++) body[k] = rnd(4) == 0 ? 0xFF000000 + rnd(4) : rnd(3) ? rnd(64) : rnd(2) ? rnd(UINT32_MAX) : (u32)-(i32)rnd(9);
        const char *kind = id < OBJS ? objs[id].kind : "";
        if (with % 2 == 0) { // well-formed at least: long enough, with short strings and possible new objects
            for (int k = 0; k < words; k++) if (body[k] < 0xFF000000) body[k] %= 60;
            if (!strcmp(kind, "registry") && op == 0) body[1] = rnd(30);
            if ((!strcmp(kind, "device") || !strcmp(kind, "primary")) && op == 0) body[0] = 0xFF000000 + rnd(4);
            if (!strcmp(kind, "text") && (op == 2 || op == 3)) body[0] = rnd(30);
            if (id >= 0xFF000000 || !strcmp(kind, "source")) body[0] = rnd(30);
        }
        if (!strcmp(kind, "toplevel") && op == 0) { body[0] = rnd(900); body[1] = rnd(900); body[2] = 4 * rnd(3); words = 5; }
        raw(id, op, body, (size_t)words * 4, fd);
        if (fd >= 0) close(fd);
        if (rnd(4) == 0) turn();
        if (rnd(40) == 0) configure((int)rnd(700), (int)rnd(700), rnd(10));
        if (rnd(30) == 0) clip_get((const char *const[]){"text/plain", NULL}, pasted, NULL);
        if (rnd(30) == 0) clip_set((ClipItem[]){{"text/plain", "y", 1}}, 1);
        if (rnd(30) == 0) drag_start(w, (ClipItem[]){{"text/plain", "y", 1}}, 1, NULL, NULL, NULL);
        if (rnd(60) == 0) { win_close(w); w = win_open("y", 300, 200, 0, 0, on_event, NULL); }
        buf_free(&events);
        forget_fds();
    }
    // Broken framing at the end
    u32 head[2] = {rnd(20), rnd(UINT32_MAX)};
    if (write(server, head, 8) < 0) {}
    turn();
    plat_shutdown();
    return 0;
}
static int in_child(int (*fn)(u32), u32 arg) {
    fflush(stdout);
    pid_t pid = fork();
    if (!pid) _exit(fn(arg));
    int status;
    waitpid(pid, &status, 0);
    return WIFEXITED(status) ? WEXITSTATUS(status) : 1000 + WTERMSIG(status);
}
static int says_why(u32 how) {
    int p[2];
    assert(!pipe(p));
    dup2(p[1], 2);
    close(p[1]);
    if (!fork()) {
        close(p[0]);
        if (!start()) _exit(9);
        if (how) event(1, 0, "uus", 5u, 2u, "too many windows");
        else { shutdown(server, SHUT_RDWR); }
        loop_step(1);
        loop_step(1);
        _exit(8);
    }
    close(2);
    char text[300] = "";
    size_t n = 0;
    for (ssize_t r; n < sizeof text - 1 && (r = read(p[0], text + n, sizeof text - 1 - n)) > 0;) n += (size_t)r;
    int status;
    wait(&status);
    return WIFEXITED(status) && WEXITSTATUS(status) == 1 && strstr(text, how ? "too many windows" : "The compositor is gone") ? 0 : 4;
}

int main(void) {
    unsetenv("XDG_ACTIVATION_TOKEN");
    alarm(100);
    int ended = 0, survived = 0;
    for (u32 i = 1; i <= 40; i++) {
        int r = in_child(nonsense, i * 7919);
        if (r > 1) die("nonsense %u: ended with %d", i, r);
        *(r ? &ended : &survived) += 1;
    }
    printf("nonsense: %d gave up cleanly, %d went on\n", ended, survived);
    fflush(stdout);
    assert(survived > 0 && !in_child(says_why, 0) && !in_child(says_why, 1));

    setenv("XDG_ACTIVATION_TOKEN", "from-a-click", 1);
    assert(start());
    Window *w = win_open("Test", 400, 300, 100, 100, on_event, NULL);
    turn();
    assert(!strcmp(seen.last_token, "from-a-click") && !getenv("XDG_ACTIVATION_TOKEN"));
    windows_and_drawing(w);
    windows_first = w;
    touch();
    keyboard(w);
    pointer();
    clipboard_and_drops();
    drag_once(w);
    closed_with_a_key_held(w);
    assert(!targets);
    plat_shutdown();
    serve();
    close(server);
    two_seats();
    old_compositor();
    forget_fds();
    buf_free(&in);
    buf_free(&events);
    puts("wayland: ok");
    return 0;
}
