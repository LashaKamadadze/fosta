// A photo for a stamp: chosen from a file, moved and zoomed inside the frame.
#include "draw/image_box.h"
#include "app/compose.h" // uri_list_paths
#include "app/calendar.h"
#include "app/contacts.h"
#include "app/reader.h" // work_post
#include "app/shell.h"
#include "base/loop.h"
#include "sys/sys.h"
#include <math.h>

enum { OUT_W = 320, OUT_H = 384 };
static struct {
    bool open;
    Image *im;
    float cx, cy, zoom;         // what is in the middle, 0..1 of the picture; 1 fills the frame
    float grab_x, grab_y;
    void (*done)(Image *im, void *user);
    void *user;
    int asked;                  // counts the questions, so that a late answer does not reach the next one
    int reading;                // the question whose file is being read
    double since;
    u32 pressed;                // window_presses() then
    bool shown;
} p;

bool photo_open(void) { return p.open; }
bool photo_reading(UI *ui) {
    const double quiet = .5; // most are there sooner, and nothing flickers
    if (!p.reading || p.reading != p.asked) return false;
    double t = now_s() - p.since;
    if (t < quiet) ui_repaint_in(ui, quiet - t + .01);
    return t >= quiet;
}

bool photo_pending(void) { return p.open || (p.reading && p.reading == p.asked); }

// Width and height of the part that fills a w:h frame at this zoom, in picture pixels
static void part_size(const Image *im, float zoom, int w, int h, float *pw, float *ph) {
    float scale = MAX((float)w / (float)im->w, (float)h / (float)im->h) * MAX(zoom, 1);
    *pw = (float)w / scale;
    *ph = (float)h / scale;
}
static void keep_inside(void) {
    float pw, ph;
    part_size(p.im, p.zoom, OUT_W, OUT_H, &pw, &ph);
    float hw = pw / (float)p.im->w / 2, hh = ph / (float)p.im->h / 2;
    p.cx = CLAMP(p.cx, MIN(hw, .5f), MAX(1 - hw, .5f));
    p.cy = CLAMP(p.cy, MIN(hh, .5f), MAX(1 - hh, .5f));
}
Image *photo_cut(const Image *im, float cx, float cy, float zoom, int w, int h) {
    float pw, ph;
    part_size(im, zoom, w, h, &pw, &ph);
    int iw = CLAMP((int)lroundf(pw), 1, im->w), ih = CLAMP((int)lroundf(ph), 1, im->h);
    int x = CLAMP((int)lroundf(cx * (float)im->w - pw / 2), 0, im->w - iw), y = CLAMP((int)lroundf(cy * (float)im->h - ph / 2), 0, im->h - ih);
    Image *part = image_new(iw, ih);
    for (int row = 0; row < ih; row++) memcpy(part->px + (size_t)row * (size_t)iw, im->px + (size_t)(y + row) * (size_t)im->w + x, (size_t)iw * 4);
    part->opaque = im->opaque;
    Image *out = image_scale(part, w, h);
    image_free(part);
    return out;
}
static void free_now(void *im) { image_free(im); }
void photo_free(Image *im) { if (im) loop_post(free_now, im); }
static void close_it(void) {
    photo_free(p.im);
    p.im = NULL;
    p.open = false;
}
void photo_close(void) {
    if (p.open) close_it();
    p.asked++;
}
// Reading is done by a worker: a box may take some seconds for a file that means harm, and the window goes on meanwhile
typedef struct { char *path; int asked; Image *im; } Reading;
static void read_run(void *user) {
    Reading *j = user;
    Map m = map_file(j->path);
    if (!m.p) return;
    j->im = image_foreign(m.p, m.n, &(ImageAsk){.most_area = 12 << 20, .first = true}, NULL); // sharp in the stamp at the largest zoom
    unmap(m);
}
static void show(Image *im);
static void read_done(void *user) {
    Reading *j = user;
    if (j->asked == p.reading) p.reading = 0;
    if (j->asked != p.asked) image_free(j->im); // the editor was closed, or another one was chosen meanwhile
    else if (j->im) show(j->im);
    else if (app.ui) ui_toast(app.ui, tr("This picture could not be read. Choose a JPEG, PNG or WebP file."), NULL, NULL, NULL);
    free(j->path);
    free(j);
}
static void picked(char **paths, int n, void *user) {
    if ((int)(intptr_t)user != p.asked || !files_given(n)) return;
    Reading *j = xcalloc(1, sizeof *j);
    j->path = xstrdup(paths[0]);
    j->asked = p.reading = p.asked;
    p.since = now_s(), p.pressed = window_presses();
    if (app.ui) ui_repaint(app.ui);
    work_post(read_run, read_done, j);
}
static void show(Image *im) {
    close_it();
    p.im = im;
    p.cx = p.cy = .5f;
    // Portraits have the face in the upper part
    if (im->h > im->w * 5 / 4) p.cy = .4f;
    p.zoom = 1;
    p.open = true, p.shown = false;
    keep_inside();
    if (app.ui) ui_repaint(app.ui);
}
void photo_drop(const char *uris, size_t n, void (*done)(Image *im, void *user), void *user) {
    char **paths;
    int k = uri_list_paths(uris, n, &paths);
    p.done = done;
    p.user = user;
    if (k) picked(paths, 1, (void *)(intptr_t)++p.asked);
    for (int i = 0; i < k; i++) free(paths[i]);
    free(paths);
}
void photo_choose(void (*done)(Image *im, void *user), void *user) {
    p.done = done;
    p.user = user;
    portal_open_files(false, picked, (void *)(intptr_t)++p.asked);
}
void photo_view(void) {
    UI *ui = app.ui;
    if (!p.open) return;
    if (!p.shown && window_presses() != p.pressed && window_still() < 1 && ui_typing(ui)) { ui_repaint_in(ui, .1); return; } // reading it took a while, and the notes are being written: not in the middle of a word
    p.shown = true;
    const Theme *t = ui->t;
    Rect body;
    bool keep = true, use = false;
    if (ui_modal_begin(ui, ID("photo-crop"), &keep, 400, 520, &body)) {
        Rect in = inset(body, 24, 20);
        heading_text(ui, cut_top(&in, 28), tr("Fit the photo into the stamp"));
        cut_top(&in, 12);
        Rect area = cut_top(&in, 332);
        Rect frame = rect(area.x + (area.w - 256) / 2, area.y + 12, 256, 307);
        dl_rect(ui->d, area, t->ink, 10);
        // The whole picture lies under the frame, dimmed outside of it
        float pw, ph;
        part_size(p.im, p.zoom, OUT_W, OUT_H, &pw, &ph);
        float k = frame.w / pw;
        Rect whole = rect(frame.x + frame.w / 2 - p.cx * (float)p.im->w * k, frame.y + frame.h / 2 - p.cy * (float)p.im->h * k, (float)p.im->w * k, (float)p.im->h * k);
        ui_push_clip(ui, area, 10);
        dl_image(ui->d, p.im, 0, whole, 0, .28f);
        dl_push_clip(ui->d, frame, 3);
        dl_image(ui->d, p.im, 0, whole, 0, 1);
        dl_pop_clip(ui->d);
        dl_border(ui->d, inset(frame, -1, -1), t->sheet, 4, 2);
        Hit h = ui_hit(ui, ID("photo-area"), area);
        if (h.hover) ui_cursor(ui, h.held ? CUR_GRABBING : CUR_GRAB);
        if (h.pressed) p.grab_x = p.cx, p.grab_y = p.cy;
        if (h.dragging) {
            p.cx = p.grab_x - h.drag_dx / whole.w;
            p.cy = p.grab_y - h.drag_dy / whole.h;
        }
        float wx, wy;
        if (ui_wheel(ui, area, &wx, &wy)) p.zoom = CLAMP(p.zoom * expf(-wy * .003f), 1, 6);
        if (ui_key(ui, KEY_LEFT, 0)) p.cx -= .02f;
        if (ui_key(ui, KEY_RIGHT, 0)) p.cx += .02f;
        if (ui_key(ui, KEY_UP, 0)) p.cy -= .02f;
        if (ui_key(ui, KEY_DOWN, 0)) p.cy += .02f;
        ui_pop_clip(ui);
        cut_top(&in, 8);
        Rect z = cut_top(&in, 32);
        dl_icon(ui->d, IC_MINUS, z.x, z.y + 8, 16, t->text2);
        dl_icon(ui->d, IC_PLUS, z.x + z.w - 16, z.y + 8, 16, t->text2);
        ui_slider(ui, ID("photo-zoom"), rect(z.x + 28, z.y, z.w - 56, 32), &p.zoom, 1, 6);
        ui_access(ui, ID("photo-zoom"), z, "slider", tr("Size"), NULL);
        keep_inside();
        cut_top(&in, 16);
        Rect f = cut_top(&in, 36);
        if (ui_button(ui, ID("photo-use"), cut_left(&f, ui_button_width(ui, IC_NONE, tr("Use this photo"), BTN_PRIMARY)), IC_NONE, tr("Use this photo"), BTN_PRIMARY)) use = true;
        cut_left(&f, 8);
        if (ui_button(ui, ID("photo-cancel"), cut_left(&f, ui_button_width(ui, IC_NONE, tr("Cancel"), BTN_PLAIN)), IC_NONE, tr("Cancel"), BTN_PLAIN)) keep = false;
        if (ui_key(ui, KEY_ENTER, 0)) use = true;
        ui_modal_end(ui);
    }
    if (use) p.done(photo_cut(p.im, p.cx, p.cy, p.zoom, OUT_W, OUT_H), p.user);
    if (use || !keep) close_it();
}
