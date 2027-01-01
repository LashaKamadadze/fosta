// A window that prints every event and does what lines on its standard input say.
// The integration tests in wl_sway.sh drive it.
#include "base/loop.h"
#include "wl/wayland.h"
#include "wl/wl.h"
#include <math.h>
#include <poll.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct { Window *w; DrawList *d; bool animate; int frames; float mx, my; bool accept, bar, armed, in_zone; float px, py; char want[32], file[256]; } Demo;
static Demo demos[4];
static int current;
#define say(...) (printf(__VA_ARGS__), putchar('\n'), fflush(stdout))

enum { BAR = 36 };
static bool own_bar(const Demo *m) { return m->bar || !win_decorated(m->w); }
static void draw(Demo *m) {
    float w, h, s;
    win_size(m->w, &w, &h, &s);
    dl_begin(m->d, w, h, s);
    dl_rect(m->d, rect(0, 0, w, h), 0xFF17202C, 0);
    if (own_bar(m)) dl_rect(m->d, rect(0, 0, w, BAR), 0xFF2C5F93, 0);
    dl_rect(m->d, rect(0, 0, w, 1 / s), 0xFFFF0000, 0); // one device pixel at each edge: crisp or not
    dl_rect(m->d, rect(0, h - 1 / s, w, 1 / s), 0xFF00FF00, 0);
    dl_rect(m->d, rect(0, 0, 1 / s, h), 0xFF0000FF, 0);
    dl_rect(m->d, rect(w - 1 / s, 0, 1 / s, h), 0xFFFFFFFF, 0);
    for (int i = 0; i < 40; i++) dl_rect(m->d, rect(20 + (float)i * 2 / s, 20, 1 / s, 40), 0xFFFFFFFF, 0);
    if (inside(rect(12, 12, w - 24, h - 24), m->mx, m->my)) dl_rect(m->d, rect(m->mx - 5, m->my - 5, 10, 10), 0xFFFFCB2E, 5);
    dl_rect(m->d, rect(20 + (float)(m->frames % 100), 100, 30, 30), 0xFFC8385A, 0);
    win_present(m->w, m->d);
}
// ── A title bar and edges of our own, where the compositor has none ─
static int edge_at(const Demo *m, float x, float y) { // a Cursor, or -1
    float w, h;
    win_size(m->w, &w, &h, NULL);
    if (!own_bar(m) || win_maximized(m->w)) return -1;
    int dx = x < 10 ? -1 : x >= w - 10 ? 1 : 0, dy = y < 10 ? -1 : y >= h - 10 ? 1 : 0;
    if (dx && dy) return dy < 0 ? (dx < 0 ? CUR_NW : CUR_NE) : dx < 0 ? CUR_SW : CUR_SE;
    dx = x < 5 ? -1 : x >= w - 5 ? 1 : 0, dy = y < 5 ? -1 : y >= h - 5 ? 1 : 0;
    return dx ? (dx < 0 ? CUR_W : CUR_E) : dy ? (dy < 0 ? CUR_N : CUR_S) : -1;
}
static void bar_event(Demo *m, const Event *e) {
    int edge = edge_at(m, e->x, e->y);
    if (e->type == EV_MOTION) {
        if (edge >= 0 || m->in_zone) win_set_cursor(m->w, edge >= 0 ? (Cursor)edge : CUR_DEFAULT);
        m->in_zone = edge >= 0;
        if (m->armed && fabsf(e->x - m->px) + fabsf(e->y - m->py) > 4) { m->armed = false; win_start_move(m->w); }
        return;
    }
    m->armed = false;
    if (!e->down) return;
    if (edge >= 0 && e->button == BTN_LEFT) win_start_resize(m->w, (Cursor)edge);
    else if (e->y < BAR && own_bar(m)) {
        if (e->button == BTN_RIGHT) win_show_menu(m->w, e->x, e->y);
        else if (e->button == BTN_LEFT && e->clicks == 2) win_toggle_maximize(m->w);
        else if (e->button == BTN_LEFT) { m->armed = true; m->px = e->x; m->py = e->y; }
    }
}

static void got(const char *mime, const void *data, size_t n, void *user) {
    if (n > 200) say("%s %s %zu bytes, hash %llx", (char *)user, mime, n, (unsigned long long)hash_bytes(data, n, 0));
    else say("%s %s %zu [%s]", (char *)user, mime, n, data ? (const char *)data : "(nothing)");
}
static void on_event(Window *w, const Event *e, void *user) {
    Demo *m = user;
    int id = (int)(m - demos);
    switch (e->type) {
    case EV_KEY: say("%d key %x mods %d%s", id, e->key, e->mods, e->repeat ? " repeat" : ""); break;
    case EV_TEXT: say("%d text [%s]%s", id, e->text, e->repeat ? " repeat" : ""); break;
    case EV_PREEDIT: say("%d preedit [%s] %d", id, e->text, e->cursor); break;
    case EV_DELETE_AROUND: say("%d delete %d %d", id, e->before, e->after); break;
    case EV_MOTION: m->mx = e->x; m->my = e->y; say("%d motion %.2f %.2f%s%s", id, e->x, e->y, e->touch ? " touch" : "", e->mods & MOD_CTRL ? " ctrl" : ""); bar_event(m, e); win_redraw(w); break;
    case EV_LEAVE: say("%d leave", id); break;
    case EV_CANCEL: say("%d cancel", id); break;
    case EV_BUTTON: say("%d button %d %s clicks %d mods %d at %.0f %.0f%s", id, e->button, e->down ? "down" : "up", e->clicks, e->mods, e->x, e->y, e->touch ? " touch" : ""); bar_event(m, e); break;
    case EV_SCROLL: say("%d scroll %.2f %.2f%s%s%s%s", id, e->dx, e->dy, e->smooth ? " smooth" : "", e->stop ? " stop" : "", e->touch ? " touch" : "", e->mods & MOD_CTRL ? " ctrl" : ""); break;
    case EV_FOCUS: say("%d focus %d", id, e->focused); break;
    case EV_RESIZE: { float ww, h, s; win_size(w, &ww, &h, &s); say("%d resize %.0f %.0f %.4f", id, ww, h, s); break; }
    case EV_CLOSE: say("%d close", id); win_close(w); m->w = NULL; break;
    case EV_DRAG_OVER: {
        Buf b = {0};
        for (int i = 0; e->mimes[i]; i++) buf_fmt(&b, " %s", e->mimes[i]);
        say("%d over %.0f %.0f:%s", id, e->x, e->y, b.n ? b.p : "");
        buf_free(&b);
        win_drag_accept(w, m->accept ? m->want : NULL, false);
        break;
    }
    case EV_DRAG_LEAVE: say("%d drag leave", id); break;
    case EV_DROP: say("%d drop %s %zu [%.300s]", id, e->mime, e->size, (const char *)e->data); break;
    case EV_FRAME:
        m->frames++;
        draw(m);
        if (m->animate) win_redraw(w);
        break;
    }
}
static void open_one(int i) {
    demos[i] = (Demo){.d = demos[i].d ? demos[i].d : dl_new(), .accept = true, .want = "text/plain"};
    demos[i].w = win_open(i ? "Second window" : "Demo", 400, 300, 200, 150, on_event, &demos[i]);
    win_text_input(demos[i].w, true, rect(10, 10, 1, 20), "some text", 9, 9);
}
static void lazy(const char *mime, Buf *out, void *user) { say("lazy %s", mime); buf_str(out, user); }
// ── What a mail program drags and copies ────────────────────────
static const char letter[] = "From: nino@example.org\r\nSubject: =?UTF-8?B?4YOh4YOQ4YOa4YOQ4YOb4YOY?=\r\n\r\nHello\r\n";
static void to_uri(Demo *m, const char *name, const void *data, size_t n, Buf *out) {
    const char *dir = getenv("XDG_RUNTIME_DIR");
    snprintf(m->file, sizeof m->file, "%s/private", dir);
    mkdir(m->file, 0700);
    snprintf(m->file, sizeof m->file, "%s/private/%s", dir, name);
    write_file(m->file, data, n, 0600);
    buf_str(out, "file://");
    for (const char *s = m->file; *s; s++) if (*s == ' ' || (u8)*s >= 128) buf_fmt(out, "%%%02X", (u8)*s); else buf_ch(out, *s);
    buf_str(out, "\r\n");
}
static Image *test_picture(void) {
    Image *im = image_new(64, 32);
    for (int i = 0; i < 64 * 32; i++) im->px[i] = 0xFF2C5F93;
    return im;
}
static void make(const char *mime, Buf *out, void *user) { // only when somebody wants it
    Demo *m = user;
    say("made %s", mime);
    if (!strcmp(mime, "text/uri-list")) to_uri(m, "წერილი nino.eml", letter, sizeof letter - 1, out);
    else if (!strcmp(mime, "message/rfc822")) buf_str(out, letter);
    else if (!strcmp(mime, "text/html")) buf_str(out, "<b>from fosta ფ</b>");
    else if (!strcmp(mime, "image/png")) { Image *im = test_picture(); png_encode(im->px, im->w, im->h, im->w, out); image_free(im); }
    else buf_str(out, "from fosta ფოსტა");
}
static void drag_as(Demo *m, const char *kind) {
    static const ClipItem files[] = {{"text/uri-list"}, {"message/rfc822"}}, html[] = {{"text/html"}, {"text/plain"}}, text[] = {{"text/plain"}}, picture[] = {{"image/png"}};
    Image *icon = test_picture();
    bool two = !strcmp(kind, "files") || !strcmp(kind, "html");
    drag_start(m->w, !strcmp(kind, "files") ? files : !strcmp(kind, "html") ? html : !strcmp(kind, "image") ? picture : text, two ? 2 : 1, icon, make, m);
    image_free(icon);
}
static void copy_as(Demo *m, const char *kind) {
    Buf b = {0};
    make(!strcmp(kind, "files") ? "text/uri-list" : "image/png", &b, m);
    clip_set(&(ClipItem){!strcmp(kind, "files") ? "text/uri-list" : "image/png", b.p, b.n}, 1);
    buf_free(&b);
}
static void got_picture(const char *mime, const void *data, size_t n, void *user UNUSED) {
    Image *im = data ? image_decode(data, n) : NULL;
    if (im) say("picture %s %dx%d first %08x", mime, im->w, im->h, im->px[0]);
    else say("picture none");
    image_free(im);
}
static void token(const char *t, void *user UNUSED) { say("token %s", t ? "yes" : "none"); }
static void command(const char *c) {
    Demo *m = &demos[current];
    const char *arg = strchr(c, ' ') ? strchr(c, ' ') + 1 : "";
    if (str_starts(c, "copy ")) clip_set((ClipItem[]){{"text/html", "<b>rich</b>", 11}, {"text/plain", arg, strlen(arg)}}, 2);
    else if (str_starts(c, "copybig ")) {
        size_t n = (size_t)atol(arg);
        char *p = xmalloc(n);
        for (size_t i = 0; i < n; i++) p[i] = (char)('a' + i * 7 % 26);
        clip_set(&(ClipItem){"text/plain", p, n}, 1);
        say("copied hash %llx", (unsigned long long)hash_bytes(p, n, 0));
        free(p);
    } else if (!strcmp(c, "paste")) clip_get((const char *const[]){"text/plain", NULL}, got, "pasted");
    else if (!strcmp(c, "pastehtml")) clip_get((const char *const[]){"text/html", "text/plain", NULL}, got, "pasted");
    else if (!strcmp(c, "has")) say("has text %d image %d", clip_has("text/plain"), clip_has("image/*"));
    else if (str_starts(c, "select ")) clip_set_primary(arg);
    else if (!strcmp(c, "pasteprimary")) clip_get_primary(got, "primary");
    else if (str_starts(c, "title ")) win_set_title(m->w, arg);
    else if (!strcmp(c, "maximize")) win_toggle_maximize(m->w);
    else if (!strcmp(c, "fullscreen")) win_toggle_fullscreen(m->w);
    else if (!strcmp(c, "minimize")) win_minimize(m->w);
    else if (!strcmp(c, "move")) win_start_move(m->w);
    else if (!strcmp(c, "drag")) drag_start(m->w, &(ClipItem){"text/plain", NULL, 0}, 1, NULL, lazy, "dragged text");
    else if (!strcmp(c, "dragicon")) {
        static Image *im;
        if (!im) { im = image_new(64, 32); for (int i = 0; i < 64 * 32; i++) im->px[i] = 0xFFFFCB2E; }
        drag_start(m->w, &(ClipItem){"text/plain", NULL, 0}, 1, im, lazy, "dragged text");
    } else if (str_starts(c, "dragas ")) drag_as(m, arg);
    else if (str_starts(c, "copyas ")) copy_as(m, arg);
    else if (!strcmp(c, "pasteimage")) clip_get((const char *const[]){"image/png", "image/*", NULL}, got_picture, NULL);
    else if (!strcmp(c, "pastefiles")) clip_get((const char *const[]){"text/uri-list", NULL}, got, "pasted");
    else if (str_starts(c, "want ")) snprintf(m->want, sizeof m->want, "%s", arg);
    else if (!strcmp(c, "bar")) { m->bar = !m->bar; win_redraw(m->w); }
    else if (!strcmp(c, "refuse")) m->accept = false;
    else if (!strcmp(c, "accept")) m->accept = true;
    else if (!strcmp(c, "animate")) { m->animate = !m->animate; win_redraw(m->w); }
    else if (!strcmp(c, "redraw")) win_redraw(m->w);
    else if (str_starts(c, "rest ")) wl_long_rest = atof(arg);
    else if (!strcmp(c, "frames")) say("frames %d", m->frames);
    else if (str_starts(c, "cursor ")) win_set_cursor(m->w, (Cursor)atoi(arg));
    else if (!strcmp(c, "notyping")) win_text_input(m->w, false, rect(0, 0, 0, 0), NULL, 0, 0);
    else if (!strcmp(c, "open")) { current = 1; open_one(1); }
    else if (str_starts(c, "use ")) current = atoi(arg) & 3;
    else if (!strcmp(c, "close")) { win_close(m->w); m->w = NULL; }
    else if (!strcmp(c, "activate")) win_activate(m->w, NULL);
    else if (!strcmp(c, "token")) win_token(m->w, token, NULL);
    else if (!strcmp(c, "state")) say("state decorated %d maximized %d", win_decorated(m->w), win_maximized(m->w));
    else if (!strcmp(c, "quit")) loop_quit();
    else say("unknown command %s", c);
}
static void on_stdin(int fd, int ev UNUSED, void *user UNUSED) {
    static Buf in;
    char t[1024];
    ssize_t n = read(fd, t, sizeof t);
    if (n <= 0) { loop_unwatch(fd); loop_quit(); buf_free(&in); return; }
    buf_add(&in, t, (size_t)n);
    for (char *nl; in.n && (nl = memchr(in.p, '\n', in.n));) {
        *nl = 0;
        char *line = xstrdup(in.p);
        buf_drop(&in, (size_t)(nl - in.p) + 1);
        if (demos[current].w || !strcmp(line, "open") || !strcmp(line, "quit") || str_starts(line, "use ")) command(line);
        free(line);
    }
    if (!in.n) buf_free(&in);
}
static void lost(void) { say("lost"); }

int main(void) {
    if (!plat_init(false)) { say("no compositor"); return 2; }
    plat_on_lost(lost);
    loop_watch(0, POLLIN, on_stdin, NULL);
    open_one(0);
    say("ready");
    loop_run();
    plat_shutdown();
    for (int i = 0; i < 4; i++) if (demos[i].d) dl_free(demos[i].d);
    render_shutdown();
    say("bye");
    return 0;
}
