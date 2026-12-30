// uses: base/base.c base/loop.c wl/*.c draw/*.c font/*.c
#include "steady.h"
#include "wl/wl.h"
#include <assert.h>
#include <unistd.h>

static DrawList *list;
static Buf events;
static bool animate, close_on_key;
static int frames, other_frames;

static void on_event(Window *w, const Event *e, void *user) {
    if (user) { other_frames += e->type == EV_FRAME; return; }
    float ww, h, s;
    win_size(w, &ww, &h, &s);
    switch (e->type) {
    case EV_FRAME:
        frames++;
        dl_begin(list, ww, h, s);
        dl_rect(list, rect(0, 0, ww, h), 0xFF102030, 0);
        dl_rect(list, rect(ww - 10, h - 10, 10, 10), 0xFFFF0000, 0);
        win_present(w, list);
        if (animate) win_redraw(w);
        break;
    case EV_RESIZE: buf_fmt(&events, "size %.0fx%.0f*%.1f ", ww, h, s); break;
    case EV_FOCUS: buf_fmt(&events, "focus%d ", e->focused); break;
    case EV_KEY: buf_fmt(&events, "key %c ", e->key); if (close_on_key) win_close(w); break;
    case EV_TEXT: buf_fmt(&events, "text %s ", e->text); break;
    case EV_DRAG_OVER: buf_fmt(&events, "over %s ", e->mimes[0]); win_drag_accept(w, e->x < 100 ? "x/message" : NULL, true); break;
    case EV_DROP: buf_fmt(&events, "drop %s %s ", e->mime, (const char *)e->data); break;
    case EV_DRAG_LEAVE: buf_str(&events, "dragleave "); break;
    default: break;
    }
}
static void expect_at(int line, const char *want) {
    if (strcmp(events.p ? events.p : "", want)) die("line %d: got \"%s\", not \"%s\"", line, events.p ? events.p : "", want);
    buf_free(&events);
}
#define expect(want) expect_at(__LINE__, want)
static void pasted(const char *mime, const void *data, size_t n, void *user UNUSED) { buf_fmt(&events, "paste %s %s %zu ", mime, data ? (const char *)data : "-", n); }
static void lazy(const char *mime UNUSED, Buf *out, void *user) { buf_str(out, user); }

int main(void) {
    assert(plat_init(true) && plat_headless());
    list = dl_new();
    Window *w = win_open("Test", 200, 100, 0, 0, on_event, NULL);
    assert(!frames && !events.n); // nothing from inside win_open
    loop_step(0);
    loop_step(0);
    assert(frames == 1);
    expect("focus1 ");
    loop_step(0.03);
    assert(frames == 1); // at rest

    headless_set_size(w, 300, 150, 1.5f);
    expect("size 300x150*1.5 ");
    char path[] = "/tmp/fosta-shot-XXXXXX";
    close(mkstemp(path));
    assert(headless_shot(w, path)); // draws what is still to be drawn
    Buf png = {0};
    assert(read_file(path, &png));
    unlink(path);
    Image *im = png_decode((const u8 *)png.p, png.n);
    assert(im && im->w == 450 && im->h == 225 && im->px[0] == 0xFF102030 && im->px[450 * 225 - 1] == 0xFFFF0000);
    image_free(im);
    buf_free(&png);

    // Animations run at the pace of a display
    animate = true;
    win_redraw(w);
    frames = 0;
    double from = now_s();
    assert(COMES(frames >= 15) && frames <= 2 + (now_s() - from) * 72); // at 60 a second, 15 take a quarter of one
    animate = false;

    headless_event(w, &(Event){.type = EV_KEY, .key = 'k', .down = true});
    headless_event(w, &(Event){.type = EV_TEXT, .text = "k"});
    expect("key k text k ");

    clip_set((ClipItem[]){{"text/html", "<b>x</b>", 8}, {"text/plain", "x", 1}}, 2);
    assert(clip_has("text/*") && !clip_has("image/*"));
    clip_get((const char *const[]){"image/png", "text/html", NULL}, pasted, NULL);
    clip_get((const char *const[]){"image/png", NULL}, pasted, NULL);
    clip_get_primary(pasted, NULL);
    expect("");
    loop_step(0);
    expect("paste text/html <b>x</b> 8 paste  - 0 paste  - 0 ");

    // A drag that starts and ends in the window; its data is made when it is dropped
    drag_start(w, &(ClipItem){"x/message", NULL, 0}, 1, NULL, lazy, "42");
    headless_event(w, &(Event){.type = EV_MOTION, .x = 50, .y = 5});
    headless_event(w, &(Event){.type = EV_BUTTON, .x = 50, .y = 5});
    expect("over x/message drop x/message 42 ");
    drag_start(w, &(ClipItem){"x/first", NULL, 0}, 1, NULL, lazy, "1"); // asked twice for one press: the first one counts
    drag_start(w, &(ClipItem){"x/again", NULL, 0}, 1, NULL, lazy, "2");
    headless_event(w, &(Event){.type = EV_MOTION, .x = 150, .y = 5});
    headless_event(w, &(Event){.type = EV_BUTTON, .x = 150, .y = 5});
    expect("over x/first dragleave ");
    drag_start(w, &(ClipItem){"x/message", NULL, 0}, 1, NULL, lazy, "42");
    headless_event(w, &(Event){.type = EV_MOTION, .x = 150, .y = 5});
    headless_event(w, &(Event){.type = EV_BUTTON, .x = 150, .y = 5});
    expect("over x/message dragleave ");

    Window *second = win_open("Second", 100, 100, 0, 0, on_event, &other_frames);
    win_activate(second, NULL);
    loop_step(0);
    assert(other_frames == 1);
    expect("focus0 ");
    assert(!strcmp(win_title(second), "Second"));
    win_set_title(second, "New");
    assert(!strcmp(win_title(second), "New"));
    win_close(second);
    win_toggle_maximize(w);
    assert(win_maximized(w));
    win_toggle_maximize(w);
    expect("size 1920x1080*1.5 size 300x150*1.5 ");
    close_on_key = true;
    headless_event(w, &(Event){.type = EV_KEY, .key = 'q', .down = true}); // closes itself in its own handler
    loop_step(0);
    plat_shutdown();
    dl_free(list);
    render_shutdown();
    buf_free(&events);
    puts("headless: ok");
    return 0;
}
