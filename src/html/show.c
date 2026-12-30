// Painting what came back from the box (wire.h) on the screen: here things get to the pixel grid, words to their glyphs and
// numbers to pictures. All of it was checked before; still nothing here goes on for longer than the picture is worth.
#include "html/wire.h"
#include <math.h>

typedef struct { Easel *e; const DocOptions *o; DrawList *dl; float x, y, zoom, scale; Rect see; int pieces; double area; } Brush;
// In one frame: of repeated pictures and broken lines; and how often the visible part may be covered, all things together. Real
// letters stay below ten; a hundred thousand grounds on top of each other would take minutes
enum { PIECES = 60000, LAYERS = 200 };
static bool affords(Brush *p, const WItem *it) {
    Rect r;
    switch (it->kind) {
    case W_BOX: r = it->box.r; break;
    case W_PIC: r = it->pic.r; break;
    case W_LIT: r = rect(it->lit.x, it->lit.top - it->lit.up, it->lit.w, it->lit.line ? it->lit.bottom - it->lit.top : it->lit.up + it->lit.down); break;
    case W_RECT: case W_SHEET: r = it->rect.r; break;
    case W_TEXT: { float z = it->text.ts.size; p->area += (double)z * (double)z * (double)MIN((float)it->text.n, p->see.w / MAX(z, 1) * 8 + 2); return p->area <= 0; } // by letter, seen or not
    default: return true;
    }
    r = rect_and(rect(r.x + p->x, r.y + p->y, r.w, r.h), p->see);
    p->area += (double)r.w * (double)r.h;
    return p->area <= 0;
}

static float snap(const Brush *p, float v) { return roundf(v * p->scale) / p->scale; }
static Rect snapped(const Brush *p, Rect r) {
    float x = snap(p, r.x), y = snap(p, r.y);
    return rect(x, y, snap(p, r.x + r.w) - x, snap(p, r.y + r.h) - y);
}
static Rect moved(const Brush *p, Rect r) { return rect(r.x + p->x, r.y + p->y, r.w, r.h); }

// ── Pictures made here ──────────────────────────────────────────
void easel_turn(Easel *e) {
    e->pics.n = 0;
    if (!e->made.n) return; // else the ones before are still what the last frame shows
    for (int i = 0; i < e->old.n; i++) image_free(e->old.v[i]);
    e->old.n = 0;
    for (int i = 0; i < e->made.n; i++) vec_push(&e->old, e->made.v[i]);
    e->made.n = e->made_for.n = 0;
}
void easel_free(Easel *e) {
    for (int i = 0; i < e->old.n; i++) image_free(e->old.v[i]);
    for (int i = 0; i < e->made.n; i++) image_free(e->made.v[i]);
    vec_free(&e->pics); vec_free(&e->old); vec_free(&e->made); vec_free(&e->made_for); vec_free(&e->logos);
}
static u32 premultiply(Color c) {
    u32 a = c >> 24;
    return a << 24 | ((c >> 16 & 255) * a / 255) << 16 | ((c >> 8 & 255) * a / 255) << 8 | (c & 255) * a / 255;
}
static Color blend(Color a, Color b, float t) { // like mix, but a clear end takes the other's colour
    if (!(a >> 24)) a = b & 0xFFFFFF;
    if (!(b >> 24)) b = a & 0xFFFFFF;
    return mix(a, b, t);
}
static const Image *gradient_image(Easel *e, const Gradient *g, Rect like, float w, float h) {
    struct { float angle, w, h; int n; u32 c[8]; float at[8]; } what = {g->angle, like.w, like.h, g->n, {0}, {0}};
    for (int i = 0; i < g->n; i++) what.c[i] = g->stop[i].c, what.at[i] = g->stop[i].at;
    u64 key = hash_bytes(&what, sizeof what, 41);
    for (int i = 0; i < e->made.n; i++) if (e->made_for.v[i] == key) return e->made.v[i];
    if (e->made.n >= 2000) return NULL;
    int n = 128, m = 128;
    if (g->angle == 90 || g->angle == 270) m = 1, n = 256;
    if (g->angle == 0 || g->angle == 180) n = 1, m = 256;
    Image *im = image_new(n, m);
    im->opaque = true;
    float rad = g->angle * (float)M_PI / 180, sx = sinf(rad), sy = -cosf(rad), len = fabsf(w * sx) + fabsf(h * sy);
    for (int y = 0; y < m; y++) for (int x = 0; x < n; x++) {
        float px = ((float)x + 0.5f) / (float)n - 0.5f, py = ((float)y + 0.5f) / (float)m - 0.5f, t;
        t = g->angle < 0 ? hypotf(px, py) * 1.4142f : len > 0 ? (px * w * sx + py * h * sy) / len + 0.5f : 0;
        int k = 0;
        while (k < g->n - 2 && t > g->stop[k + 1].at) k++;
        float a = g->stop[k].at, b = g->stop[k + 1].at;
        Color c = blend(g->stop[k].c, g->stop[k + 1].c, b > a ? CLAMP((t - a) / (b - a), 0, 1) : t >= b);
        if (c >> 24 != 255) im->opaque = false;
        im->px[y * n + x] = premultiply(c);
    }
    vec_push(&e->made, im);
    vec_push(&e->made_for, key);
    return im;
}
bool image_covers(const Image *im) {
    if (!im->px) return im->opaque; // in the box, which gets the answer and no pixels
    int all = im->w * im->h, step = MAX(1, all / 2000), full = 0, seen = 0;
    for (int i = 0; i < all && !im->opaque; i += step) seen++, full += im->px[i] >> 24 > 100;
    return im->opaque || full * 2 >= seen;
}
// A dark or middling logo on a clear ground is lost once the letter is dark: it gets a light plate, the ground it was made for
static const Color PLATE = 0xFFE6EBF0;
static bool vanishes(Easel *e, const Image *im, Color ground) {
    for (int i = 0; i < e->logos.n; i++) if (e->logos.v[i].id == im->id && e->logos.v[i].ground == ground) return e->logos.v[i].lost;
    int seen_ = 0, faint = 0, clear = 0, all = im->w * im->h, step = MAX(1, all / 4000);
    if (!im->opaque) for (int i = 0; i < all; i += step) {
        u32 c = im->px[i], a = c >> 24;
        if (a < 100) { clear++; continue; }
        c = 0xFF000000 | MIN((c >> 16 & 255) * 255 / a, 255) << 16 | MIN((c >> 8 & 255) * 255 / a, 255) << 8 | MIN((c & 255) * 255 / a, 255);
        seen_++;
        faint += color_contrast(c, ground) < 3;
    }
    // Lines and letters need the contrast. A disc with a face or a letter on it stands by itself, as long as something on it is seen
    bool lines_ = clear > seen_, r = seen_ > 0 && clear * 5 > seen_ && (lines_ ? faint * 4 > seen_ : faint * 50 > seen_ * 49);
    vec_room(&e->logos, 1);
    e->logos.v[e->logos.n].id = im->id;
    e->logos.v[e->logos.n].ground = ground;
    e->logos.v[e->logos.n++].lost = r;
    return r;
}

// ── Boxes ───────────────────────────────────────────────────────
static const Image *pic_of(const Brush *p, int i) { return i >= 0 && i < p->e->pics.n ? p->e->pics.v[i] : NULL; }
static int frame_of(const Brush *p, const Image *im, Rect r) { // asked only for what is in view: whoever is asked wakes up for the next one
    r = rect_and(inset(r, -2, -2), p->see);
    return im->frames > 1 && p->o->frame && r.w > 0 && r.h > 0 ? p->o->frame(im, p->o->user) : 0;
}
static float radius_of(const WBox *b, Rect r, float out[4]) { // the largest
    float max = 0, half = MIN(r.w, r.h) / 2;
    for (int i = 0; i < 4; i++) {
        out[i] = b->rounded && b->radius[i].kind ? CLAMP(b->radius[i].px + b->radius[i].pct / 100 * MIN(r.w, r.h), 0, half) : 0;
        max = MAX(max, out[i]);
    }
    return max;
}
static void ground(Brush *p, const WBox *b, Rect r, const float rad[4], float max) {
    bool same = rad[0] == rad[1] && rad[1] == rad[2] && rad[2] == rad[3];
    if (b->bg >> 24) {
        if (same) dl_rect(p->dl, r, b->bg, max); else dl_rect4(p->dl, r, b->bg, rad);
    }
    if (b->fades && r.w > 0 && r.h > 0) {
        const Gradient *g = &b->grad;
        if (g->angle == 180 && g->n == 2 && same && g->stop[0].at == 0 && g->stop[1].at == 1 && g->stop[0].c >> 24 && g->stop[1].c >> 24)
            dl_gradient(p->dl, r, g->stop[0].c, g->stop[1].c, max);
        else if (b->own) {
            const Image *im = gradient_image(p->e, g, b->r, r.w, r.h);
            if (im) dl_image(p->dl, im, 0, r, max, 1);
        }
        return;
    }
    const Image *im = pic_of(p, b->pic);
    if (!im || im->w <= 0 || im->h <= 0 || r.w <= 0 || r.h <= 0) return;
    float w = (float)im->w * p->zoom, h = (float)im->h * p->zoom, k;
    if (b->size == BG_COVER) k = MAX(r.w / w, r.h / h), w *= k, h *= k;
    else if (b->size == BG_CONTAIN) k = MIN(r.w / w, r.h / h), w *= k, h *= k;
    else if (b->size == BG_SIZE) {
        float ratio = h / w, nw = b->w.px + b->w.pct / 100 * r.w, nh = b->h.px + b->h.pct / 100 * r.h;
        if (b->w.kind) h = b->h.kind ? nh : nw * ratio, w = nw;
        else if (b->h.kind) w = nh / ratio, h = nh;
    }
    if (!(w >= 0.5f && h >= 0.5f)) return;
    float x = r.x + b->x.px + b->x.pct / 100 * (r.w - w), y = r.y + b->y.px + b->y.pct / 100 * (r.h - h);
    int nx = 1, ny = 1;
    if (b->repeat_x) { x -= ceilf((x - r.x) / w) * w; nx = (int)MIN(ceilf((r.x + r.w - x) / w), 400); }
    if (b->repeat_y) { y -= ceilf((y - r.y) / h) * h; ny = (int)MIN(ceilf((r.y + r.h - y) / h), 4000); }
    dl_push_clip(p->dl, r, max);
    int drawn = 0, frame = frame_of(p, im, r);
    for (int j = 0; j < ny; j++) {
        if (y + h * (float)(j + 1) < p->see.y || y + h * (float)j > p->see.y + p->see.h) continue;
        for (int i = 0; i < nx && drawn < 4000 && p->pieces < PIECES; i++, drawn++, p->pieces++) dl_image(p->dl, im, frame, rect(x + w * (float)i, y + h * (float)j, w, h), 0, 1);
    }
    dl_pop_clip(p->dl);
}
static void side(Brush *p, Rect r, int style, Color c, bool across) { // one border, r is all of it
    if (r.w <= 0 || r.h <= 0 || !(c >> 24)) return;
    float t = across ? r.h : r.w, len = across ? r.w : r.h, px = 1 / p->scale;
    if (style == BS_DOUBLE && t >= 3 * px) {
        float k = MAX(px, floorf(t * p->scale / 3) / p->scale);
        if (across) dl_rect(p->dl, rect(r.x, r.y, r.w, k), c, 0), dl_rect(p->dl, rect(r.x, r.y + r.h - k, r.w, k), c, 0);
        else dl_rect(p->dl, rect(r.x, r.y, k, r.h), c, 0), dl_rect(p->dl, rect(r.x + r.w - k, r.y, k, r.h), c, 0);
        return;
    }
    if (style == BS_DASHED || style == BS_DOTTED) {
        float on = style == BS_DASHED ? MAX(t * 2, 3) : t, from = across ? r.x : r.y;
        int n = (int)CLAMP(roundf((len / on + 1) / 2), 1, 2000);
        float step = n > 1 ? (len - on) / (float)(n - 1) : 0, lo = across ? p->see.x : p->see.y, hi = lo + (across ? p->see.w : p->see.h);
        for (int i = 0; i < n && p->pieces < PIECES; i++) {
            float a = from + step * (float)i;
            if (a + on < lo || a > hi) continue;
            p->pieces++;
            dl_rect(p->dl, across ? rect(a, r.y, on, t) : rect(r.x, a, t, on), c, style == BS_DOTTED && t > 2 ? t / 2 : 0);
        }
        return;
    }
    dl_rect(p->dl, r, c, 0);
}
static void borders(Brush *p, const WBox *b, Rect r, const float rad[4], float max, bool left, bool right) {
    float w[4], one = 0;
    Color c = 0;
    bool same = left && right && rad[0] == rad[1] && rad[1] == rad[2] && rad[2] == rad[3], alike = true;
    for (int i = 0; i < 4; i++) {
        w[i] = b->bw[i] > 0 && b->bs[i] ? MAX(roundf(b->bw[i] * p->scale), 1) / p->scale : 0;
        same = same && w[i] == w[0] && b->bc[i] == b->bc[0] && b->bs[i] == BS_SOLID;
    }
    if (!left) w[LEFT] = 0;
    if (!right) w[RIGHT] = 0;
    if (w[0] + w[1] + w[2] + w[3] <= 0) return;
    if (same) { if (b->bc[0] >> 24) dl_border(p->dl, r, b->bc[0], max, w[0]); return; }
    if (left && right && b->bs[0] == BS_DOUBLE && b->bs[1] == BS_DOUBLE && w[0] == w[1] && w[1] == w[2] && w[2] == w[3] && b->bc[0] == b->bc[1] && w[0] * p->scale >= 3) {
        float k = roundf(w[0] * p->scale / 3) / p->scale;
        dl_border(p->dl, r, b->bc[0], max, k);
        dl_border(p->dl, inset(r, w[0] - k, w[0] - k), b->bc[0], MAX(max - w[0] + k, 0), k);
        return;
    }
    for (int i = 0; i < 4; i++) if (w[i] > 0) {
        if (!one) one = w[i], c = b->bc[i];
        alike = alike && w[i] == one && b->bc[i] == c && b->bs[i] == BS_SOLID;
    }
    if (max > 0 && alike) { // round corners, some sides missing: a frame that sticks out there, cut off, one corner at a time
        float far = max + one + 2, mx = snap(p, r.x + r.w / 2), my = snap(p, r.y + r.h / 2);
        Rect f = r;
        if (!w[TOP]) f.y -= far, f.h += far;
        if (!w[BOTTOM]) f.h += far;
        if (!w[LEFT]) f.x -= far, f.w += far;
        if (!w[RIGHT]) f.w += far;
        for (int i = 0; i < 4; i++) {
            bool east = i == 1 || i == 2, south = i >= 2;
            dl_push_clip(p->dl, rect(east ? mx : r.x, south ? my : r.y, east ? r.x + r.w - mx : mx - r.x, south ? r.y + r.h - my : my - r.y), 0);
            dl_border(p->dl, f, c, rad[i], one);
            dl_pop_clip(p->dl);
        }
        return;
    }
    if (max > 0) dl_push_clip(p->dl, r, max);
    side(p, rect(r.x, r.y, r.w, w[TOP]), b->bs[TOP], b->bc[TOP], true);
    side(p, rect(r.x, r.y + r.h - w[BOTTOM], r.w, w[BOTTOM]), b->bs[BOTTOM], b->bc[BOTTOM], true);
    float y = r.y + (w[TOP] > 0 && b->bc[TOP] >> 24 ? w[TOP] : 0), y1 = r.y + r.h - (w[BOTTOM] > 0 && b->bc[BOTTOM] >> 24 ? w[BOTTOM] : 0);
    side(p, rect(r.x, y, w[LEFT], y1 - y), b->bs[LEFT], b->bc[LEFT], false);
    side(p, rect(r.x + r.w - w[RIGHT], y, w[RIGHT], y1 - y), b->bs[RIGHT], b->bc[RIGHT], false);
    if (max > 0) dl_pop_clip(p->dl);
}
static void a_box(Brush *p, const WBox *b) {
    Rect r = snapped(p, moved(p, b->r));
    float rad[4], max = radius_of(b, r, rad);
    if (!b->open) rad[0] = rad[3] = 0;
    if (!b->close) rad[1] = rad[2] = 0;
    if (b->shaded) {
        const Shadow *h = &b->shadow;
        dl_shadow(p->dl, rect(r.x + h->x - h->spread, r.y - h->spread, r.w + 2 * h->spread, r.h + 2 * h->spread), max, h->blur, h->y, h->c);
    }
    if (b->plate) dl_rect(p->dl, inset(r, -8 * p->zoom, -8 * p->zoom), 0xFFFFFFFF, 4 * p->zoom); // scanners want room around it
    ground(p, b, r, rad, max);
    if (b->framed) borders(p, b, r, rad, max, b->open, b->close);
}

// ── Pictures ────────────────────────────────────────────────────
static void a_picture(Brush *p, const WPic *b) {
    Rect r = snapped(p, moved(p, b->r));
    const Image *im = pic_of(p, b->pic);
    if (!im || r.w <= 0 || r.h <= 0) return;
    float z = p->zoom, max = b->radius;
    if (b->plate && im->w > 2 && im->h > 2 && r.w >= 8 * z && r.h >= 8 * z && vanishes(p->e, im, b->ground)) dl_rect(p->dl, inset(r, -3 * z, -3 * z), PLATE, max > 0 ? max + 3 * z : 4 * z);
    dl_image(p->dl, im, frame_of(p, im, r), r, max, b->alpha);
}
static void a_gap(Brush *p, const WGap *b) {
    Rect r = snapped(p, moved(p, b->r));
    float z = p->zoom, max = b->radius;
    if (r.w < 6 || r.h < 6) return;
    dl_rect(p->dl, r, with_alpha(b->c, 0.05f), MAX(max, MIN(4 * z, r.h / 4)));
    dl_border(p->dl, r, with_alpha(b->c, 0.14f), MAX(max, MIN(4 * z, r.h / 4)), 1);
    float icon = 16 * z, pad = 8 * z;
    TextStyle ts = {.size = CLAMP(b->size, 11 * z, 14 * z), .weight = 400, .family = FAM_UI};
    Rect in = inset(r, pad, 0);
    bool has_alt = *b->alt && r.h >= ts.size * 1.1f && r.w > 40 * z;
    if (r.h >= icon + 4 * z && r.w >= icon + 6 * z && (!has_alt || r.w > 90 * z)) {
        bool alone = !has_alt || r.h > 90 * z;
        float ix = alone ? r.x + (r.w - icon) / 2 : in.x, iy = r.y + (r.h - icon) / 2 - (alone && has_alt ? ts.size * 0.9f : 0);
        dl_icon(p->dl, IC_IMAGE, ix, iy, icon, with_alpha(b->c, 0.4f));
        if (has_alt && alone) { dl_label(p->dl, ts, rect(in.x, iy + icon + 4 * z, in.w, ts.size * 1.5f), 0, with_alpha(b->c, 0.7f), b->alt, -1); return; }
        if (!alone) in.x += icon + 6 * z, in.w -= icon + 6 * z;
    }
    if (has_alt) dl_label(p->dl, ts, in, -1, with_alpha(b->c, 0.7f), b->alt, -1);
}

// ── Text ────────────────────────────────────────────────────────
static void letters(Brush *p, const WText *f, float x, float y, Color c) {
    const char *t = f->s;
    TextStyle ts = f->ts;
    if (*t == '\t' || !(c >> 24)) return;
    if (f->mixed) {
        TextStyle big = ts;
        big.size *= p->scale;
        big.track *= p->scale;
        dl_run(p->dl, ts, text_run_in(big, f->s - f->at, f->para_n, f->at, f->at + f->n, f->rtl), x, y, c);
    } else if (!f->spaced) dl_text(p->dl, ts, x, y, c, t, f->n);
    else {
        float at = 0, space = text_width(ts, " ", 1) + f->space;
        for (int i = 0; i < f->n;) {
            if (t[i] == ' ') { at += space; i++; continue; }
            int j = i;
            while (j < f->n && t[j] != ' ') j++;
            dl_text(p->dl, ts, x + at, y, c, t + i, j - i);
            at += text_width(ts, t + i, j - i);
            i = j;
        }
    }
    if (f->hyphen) dl_text(p->dl, ts, x + f->w, y, c, "-", 1);
}
static void a_text(Brush *p, const WText *f) {
    float x = p->x + f->x, y = snap(p, p->y + f->y);
    if (!f->n) return;
    letters(p, f, x, y, f->c);
    if (f->now) {
        float a = text_ascent(f->ts), d = text_descent(f->ts);
        dl_push_clip(p->dl, rect(x + f->a, y - a, f->b - f->a, a + d), 0);
        letters(p, f, x, y, f->now_c);
        dl_pop_clip(p->dl);
    }
    if (f->deco && f->w > 0) {
        float size = f->ts.size, w = MAX(roundf(size * p->scale / 15), 1) / p->scale;
        Color k = f->deco_c;
        if (f->deco & DECO_UNDER) dl_rect(p->dl, rect(x, snap(p, y + MAX(size * 0.12f, 1.5f)), f->w, w), with_alpha(k, 0.75f), 0);
        if (f->deco & DECO_STRIKE) dl_rect(p->dl, rect(x, snap(p, y - size * 0.28f), f->w, w), k, 0);
        if (f->deco & DECO_OVER) dl_rect(p->dl, rect(x, snap(p, y - text_ascent(f->ts)), f->w, w), k, 0);
    }
}
static void a_light(Brush *p, const WLit *k) {
    float top, h;
    if (k->line) top = snap(p, p->y + k->top), h = snap(p, p->y + k->bottom) - top;
    else top = snap(p, p->y + k->top) - k->up, h = k->up + k->down;
    dl_rect(p->dl, rect(p->x + k->x, top, k->w, h), k->c, k->radius);
}
static void a_mark(Brush *p, const WMark *m) {
    float x = p->x + m->x, y = snap(p, p->y + m->y), z = m->size, r = z * 0.17f, cy = y - z * 0.34f;
    if (m->kind == 0) dl_circle(p->dl, x, cy, r, m->c);
    else if (m->kind == 1) dl_arc(p->dl, x, cy, r, MAX(1, z / 14), 0, 1, m->c);
    else dl_rect(p->dl, snapped(p, rect(x - r, cy - r, 2 * r, 2 * r)), m->c, 0);
}
static void a_toggle(Brush *p, const WMark *m) {
    float z = p->zoom;
    Rect r = snapped(p, rect(p->x + m->x, p->y + m->y + 7 * z, 34 * z, 16 * z));
    dl_rect(p->dl, r, with_alpha(m->c, 0.12f), r.h / 2);
    for (int i = -1; i <= 1; i++) dl_circle(p->dl, r.x + r.w / 2 + (float)i * 6 * z, r.y + r.h / 2, 1.6f * z, with_alpha(m->c, 0.75f));
}

// ── All of it ───────────────────────────────────────────────────
void show_draw(const Show *s, Easel *e, const DocOptions *o, float zoom, DrawList *dl, float x, float y, Rect visible) {
    if (visible.w <= 0 || visible.h <= 0) return;
    Brush p = {.e = e, .o = o, .dl = dl, .x = x, .y = y, .zoom = zoom, .scale = dl_scale(dl), .see = visible};
    if (p.scale <= 0) p.scale = 1;
    p.area = -LAYERS * (double)visible.w * (double)visible.h - 1e7;
    float top = visible.y - y, bottom = top + visible.h;
    for (int i = 0; i < s->items.n; i++) {
        const WItem *it = &s->items.v[i];
        if (it->y1 < top || it->y0 > bottom || !affords(&p, it)) continue;
        switch (it->kind) {
        case W_BOX: a_box(&p, &it->box); break;
        case W_PIC: a_picture(&p, &it->pic); break;
        case W_GAP: a_gap(&p, &it->gap); break;
        case W_TEXT: a_text(&p, &it->text); break;
        case W_LIT: a_light(&p, &it->lit); break;
        case W_RECT: dl_rect(dl, moved(&p, it->rect.r), it->rect.c, 0); break;
        case W_SHEET: { Rect r = snapped(&p, moved(&p, it->rect.r)); dl_rect(dl, inset(r, -it->rect.edge, -it->rect.edge), it->rect.c, it->rect.edge * 2 / 3); break; }
        case W_MARK: a_mark(&p, &it->mark); break;
        case W_TOGGLE: a_toggle(&p, &it->mark); break;
        case W_CLIP: dl_push_clip(dl, snapped(&p, moved(&p, it->clip.r)), it->clip.radius); break;
        case W_UNCLIP: dl_pop_clip(dl); break;
        case W_ALPHA: dl_push_alpha(dl, it->clip.alpha); break;
        case W_UNALPHA: dl_pop_alpha(dl); break;
        default: break;
        }
    }
}

// ── Copies for other programs ───────────────────────────────────
static void base64(const Buf *in, Buf *out) {
    static const char set[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    for (size_t i = 0; i < in->n; i += 3) {
        u32 left = (u32)MIN(in->n - i, 3), v = (u32)(u8)in->p[i] << 16 | (left > 1 ? (u32)(u8)in->p[i + 1] << 8 : 0) | (left > 2 ? (u8)in->p[i + 2] : 0);
        char q[4] = {set[v >> 18], set[v >> 12 & 63], left > 1 ? set[v >> 6 & 63] : '=', left > 2 ? set[v & 63] : '='};
        buf_add(out, q, 4);
    }
}
void clip_pictures(Easel *e, Buf *html) {
    static const char mark[] = "src=\"fosta:";
    Buf out = {0};
    i64 room = 6 << 20; // pixels of pictures
    const char *p = html->p, *end = p + html->n, *at;
    if (!html->n || !memmem(p, html->n, mark, sizeof mark - 1)) return;
    while ((at = memmem(p, (size_t)(end - p), mark, sizeof mark - 1))) {
        const char *n = at + sizeof mark - 1, *q = memchr(n, '"', (size_t)(end - n));
        if (!q) break;
        int i = 0;
        for (const char *c = n; c < q; c++) i = *c >= '0' && *c <= '9' && i < WIRE_PICS ? i * 10 + *c - '0' : WIRE_PICS;
        const Image *im = i < e->pics.n ? e->pics.v[i] : NULL;
        buf_add(&out, p, (size_t)(at - p));
        buf_str(&out, "src=\"");
        if (im && (room -= (i64)im->w * im->h) >= 0) { // the name it has in the letter means nothing outside of it
            Buf file = {0};
            if (im->opaque) jpeg_encode(im->px, im->w, im->h, im->w, 90, &file); else png_encode(im->px, im->w, im->h, im->w, &file);
            buf_str(&out, im->opaque ? "data:image/jpeg;base64," : "data:image/png;base64,");
            base64(&file, &out);
            buf_free(&file);
        }
        p = q;
    }
    buf_add(&out, p, (size_t)(end - p));
    buf_free(html);
    *html = out;
}
