// The headless windows as they are, with a second look at what they draw: every
// so many frames the same list is painted once more onto an empty buffer, and the
// partly redrawn one must be equal to it; what changed must lie in the damage that
// a compositor would be told. Linked by monkey.sh in the place of src/wl/headless.c.
#include "draw/draw.h"
static int monkey_render(DrawList *d, Target *t, u32 *px, int w, int h, int stride, IRect *dmg, int max);
#define dl_render monkey_render
#include "wl/headless.c"
#undef dl_render
#include "draw/cmd.h"
#include <math.h>

long monkey_frames, monkey_compared;
int monkey_compare_every = 6;
_Noreturn void monkey_fail(const char *kind, const char *fmt, ...) PRINTF(2, 3);
extern char monkey_dir[]; // for the two pictures

static bool wild(float v) { return !isfinite(v) || fabsf(v) > 1e8f; }
static void look_for_nan(const DrawList *d) {
    for (int i = 0; i < d->cmds.n; i++) {
        const Cmd *c = &d->cmds.v[i];
        bool bad = false;
        switch ((Op)c->op) {
        case OP_LINE: bad = wild(c->line.x0) || wild(c->line.y0) || wild(c->line.x1) || wild(c->line.y1) || wild(c->line.hw); break;
        case OP_ARC: bad = wild(c->arc.cx) || wild(c->arc.cy) || wild(c->arc.r) || wild(c->arc.from) || wild(c->arc.to); break;
        case OP_TEXT:
            bad = wild(c->text.size) || wild(c->text.y);
            for (int k = 0; k < c->text.n && !bad; k++) bad = wild(d->glyphs.v[c->text.first + k].x);
            break;
        case OP_ICON: bad = wild(c->icon.x) || wild(c->icon.y) || wild(c->icon.size); break;
        case OP_IMAGE: bad = !isfinite(c->image.alpha); break;
        case OP_RECT: case OP_BORDER: case OP_GRADIENT: case OP_SHADOW: bad = !isfinite(c->rr.x0) || !isfinite(c->rr.y0) || !isfinite(c->rr.x1) || !isfinite(c->rr.y1); break;
        case OP_STAMP: break;
        }
        if (bad) monkey_fail("nan", "drawing command %d of %d (op %d) has a coordinate that is no number", i, d->cmds.n, c->op);
    }
}
static bool covered(const IRect *r, int n, int x, int y) {
    for (int i = 0; i < n; i++) if (x >= r[i].x && y >= r[i].y && x < r[i].x + r[i].w && y < r[i].y + r[i].h) return true;
    return false;
}
static int monkey_render(DrawList *d, Target *t, u32 *px, int w, int h, int stride, IRect *dmg, int max) {
    monkey_frames++;
    look_for_nan(d);
    size_t n = (size_t)w * (size_t)h;
    bool compare = monkey_compare_every && monkey_frames % monkey_compare_every == 0 && n && n < 6000000 && stride == w;
    if (!compare) return dl_render(d, t, px, w, h, stride, dmg, max);
    monkey_compared++;
    static u32 *before, *whole;
    static size_t room;
    if (n > room) {
        room = n;
        before = xrealloc(before, n * 4);
        whole = xrealloc(whole, n * 4);
    }
    bool had = d->shown && d->shown_w == w && d->shown_h == h;
    memcpy(before, px, n * 4);
    int k = dl_render(d, t, px, w, h, stride, dmg, max);
    Target *fresh = target_new();
    IRect none[32];
    memset(whole, 0, n * 4);
    dl_render(d, fresh, whole, w, h, w, none, COUNT(none));
    target_free(fresh);
    char a[600], b[600];
    snprintf(a, sizeof a, "%s/partial.png", monkey_dir);
    snprintf(b, sizeof b, "%s/whole.png", monkey_dir);
    if (memcmp(px, whole, n * 4)) {
        size_t i = 0, bad = 0;
        while (px[i] == whole[i]) i++;
        for (size_t j = i; j < n; j++) bad += px[j] != whole[j];
        png_write(a, px, w, h, w);
        png_write(b, whole, w, h, w);
        monkey_fail("redraw", "frame %ld: a partial redraw differs from a full one in %zu pixels, first at %d %d of %d x %d (%08x, should be %08x)",
                    monkey_frames, bad, (int)(i % (size_t)w), (int)(i / (size_t)w), w, h, px[i], whole[i]);
    }
    for (size_t i = 0; had && i < n; i++) {
        if (px[i] == before[i] || covered(dmg, k, (int)(i % (size_t)w), (int)(i / (size_t)w))) continue;
        png_write(a, before, w, h, w);
        png_write(b, px, w, h, w);
        monkey_fail("damage", "frame %ld: pixel %d %d changed outside of the %d damaged rectangles", monkey_frames, (int)(i % (size_t)w), (int)(i / (size_t)w), k);
    }
    return k;
}
