// Colours: OKLab, contrast, and turning a light letter into a dark one.
#include "html/internal.h"
#include <math.h>

static float to_linear(float v) { return v <= 0.04045f ? v / 12.92f : powf((v + 0.055f) / 1.055f, 2.4f); }
static float linear_of(u8 v) {
    static float table[256];
    if (!table[255]) for (int i = 0; i < 256; i++) table[i] = to_linear((float)i / 255);
    return table[v];
}
static u8 to_byte(float v) {
    v = v <= 0.0031308f ? v * 12.92f : 1.055f * powf(v, 1 / 2.4f) - 0.055f;
    return (u8)CLAMP(v * 255 + 0.5f, 0, 255);
}
Lab oklab(Color c) {
    float r = linear_of((u8)(c >> 16)), g = linear_of((u8)(c >> 8)), b = linear_of((u8)c);
    float l = cbrtf(0.4122214708f * r + 0.5363325363f * g + 0.0514459929f * b);
    float m = cbrtf(0.2119034982f * r + 0.6806995451f * g + 0.1073969566f * b);
    float s = cbrtf(0.0883024619f * r + 0.2817188376f * g + 0.6299787005f * b);
    return (Lab){0.2104542553f * l + 0.7936177850f * m - 0.0040720468f * s, 1.9779984951f * l - 2.4285922050f * m + 0.4505937099f * s,
                 0.0259040371f * l + 0.7827717662f * m - 0.8086757660f * s};
}
static bool lab_rgb(Lab c, float out[3]) {
    float l = c.L + 0.3963377774f * c.a + 0.2158037573f * c.b, m = c.L - 0.1055613458f * c.a - 0.0638541728f * c.b;
    float s = c.L - 0.0894841775f * c.a - 1.2914855480f * c.b;
    l = l * l * l; m = m * m * m; s = s * s * s;
    out[0] = 4.0767416621f * l - 3.3077115913f * m + 0.2309699292f * s;
    out[1] = -1.2684380046f * l + 2.6097574011f * m - 0.3413193965f * s;
    out[2] = -0.0041960863f * l - 0.7034186147f * m + 1.7076147010f * s;
    for (int i = 0; i < 3; i++) if (!(out[i] > -0.002f && out[i] < 1.002f)) return false;
    return true;
}
Color oklab_color(Lab c, u8 alpha) {
    float v[3];
    for (int i = 0; i < 8 && !lab_rgb(c, v); i++) c.a *= 0.85f, c.b *= 0.85f; // out of gamut: less colour, same lightness
    for (int i = 0; i < 3; i++) v[i] = v[i] > 0 ? MIN(v[i], 1) : 0;
    return (u32)alpha << 24 | (u32)to_byte(v[0]) << 16 | (u32)to_byte(v[1]) << 8 | to_byte(v[2]);
}
static float luminance(Color c) {
    return 0.2126f * linear_of((u8)(c >> 16)) + 0.7152f * linear_of((u8)(c >> 8)) + 0.0722f * linear_of((u8)c);
}
float color_contrast(Color a, Color b) {
    float x = luminance(a) + 0.05f, y = luminance(b) + 0.05f;
    return x > y ? x / y : y / x;
}
Color color_over(Color top, Color under) {
    u32 a = top >> 24;
    if (a == 255) return top;
    u32 r = 0;
    for (int s = 0; s < 24; s += 8) r |= ((top >> s & 255) * a + (under >> s & 255) * (255 - a) + 127) / 255 << s;
    return 0xFF000000 | r;
}

// ── A light design on a dark sheet ──────────────────────────────
// White becomes the sheet, black becomes the reader's text colour, and what lies
// between keeps its order and its hue. Dark or vivid grounds (headers, buttons)
// are part of the design and stay, and so does everything that sits on them.
static float chroma(Lab c) { return hypotf(c.a, c.b); }

static Color invert(Color c, const StyleEnv *e) {
    static struct { Color from, sheet, text, to; } memo[256];
    u32 h = (c * 2654435761u) >> 24;
    if (memo[h].from == c && memo[h].sheet == e->sheet && memo[h].text == e->text && memo[h].to) return memo[h].to;
    Lab in = oklab(c), s = oklab(e->sheet), t = oklab(e->text);
    float k = powf(CLAMP((1 - in.L) / 0.78f, 0, 1), 0.85f), keep = 0.9f; // nearly black is black to a reader
    Lab out = {s.L + (t.L - s.L) * k, s.a + (t.a - s.a) * k + in.a * keep, s.b + (t.b - s.b) * k + in.b * keep};
    if (chroma(in) > 0.09f && out.L < 0.62f) out.L = out.L * 0.5f + 0.31f; // a pure colour as ink has to glow a little
    Color r = oklab_color(out, (u8)(c >> 24));
    memo[h].from = c; memo[h].sheet = e->sheet; memo[h].text = e->text; memo[h].to = r;
    return r;
}
static bool ground_stays(Color c) {
    Lab l = oklab(c);
    return l.L < 0.55f || chroma(l) > 0.105f || (l.L < 0.72f && chroma(l) > 0.05f);
}
static Color readable(Color ink, Color ground, float want) { // moves the lightness until the text can be read
    if (color_contrast(ink, ground) >= want) return ink;
    Lab l = oklab(ink);
    float step = oklab(ground).L < 0.6f ? 0.04f : -0.04f;
    Color r = ink;
    for (int i = 0; i < 25 && color_contrast(r, ground) < want; i++) {
        l.L = CLAMP(l.L + step, 0, 1);
        r = oklab_color(l, (u8)(ink >> 24));
    }
    return r;
}

static Color half(Color a, Color b) { return ((a >> 1) & 0x7F7F7F7F) + ((b >> 1) & 0x7F7F7F7F) + (a & b & 0x01010101); }

static Color frame(Color c, Color ground, const StyleEnv *e) { // a line: seen, but not the brightest thing around
    c = invert(c, e);
    for (int i = 0; i < 8 && c >> 24 > 200 && color_contrast(c, ground) > 4; i++) c = half(c, half(c, half(c, ground | 0xFF000000)));
    return c;
}

void recolor(Style *st, const Style *parent, const StyleEnv *e) {
    st->ink_src = st->color;
    if (!e->recolor) { // only what copying wants to know
        st->bg_src = parent ? parent->bg_src : 0xFFFFFFFF;
        if (st->bg >> 24 > 8) st->bg_src = color_over(st->bg, st->bg_src);
        return;
    }
    const Color under = parent ? parent->bg_src : 0xFFFFFFFF;
    const bool in_kept = parent && parent->kept, pic = st->bg_url && !st->bg_gone; // a picture that is not there has no ground either
    st->bg_src = under;
    st->bg_new = parent ? parent->bg_new : e->sheet;
    st->kept = in_kept;
    Color own = st->bg;
    if (st->grad && !(own >> 24)) own = half(st->grad->stop[0].c, st->grad->stop[st->grad->n - 1].c); // judged by its middle
    st->lit = (parent && parent->lit) || st->plate;
    if (own >> 24 > 8 || pic) {
        const Color src = color_over(own, under);
        st->bg_src = src;
        st->kept = pic || st->lit || ground_stays(src);
        if (st->kept) {
            st->bg_new = src;
            if (pic || st->bg >> 24 > 8) st->bg = src; // the picture may have holes: its text needs this ground
        } else {
            st->bg_new = invert(src, e);
            if (st->bg >> 24 > 8) st->bg = st->bg_new;
            if (st->grad) {
                Gradient *g = (Gradient *)st->grad; // css.c made this copy for us
                for (int i = 0; i < g->n; i++) g->stop[i].c = invert(g->stop[i].c, e);
            }
        }
    }
    Color c = st->ink_src;
    if (st->kept) c = st->ink_auto ? readable(c, st->bg_new, 4.5f) : c;
    else if (st->ink_auto) c = st->ink_auto == 1 ? e->text : e->link;
    else {
        const float had = color_contrast(color_over(c, st->bg_src), st->bg_src);
        c = invert(c, e);
        if (had > 1.6f) c = readable(c, st->bg_new, MIN(had, 4.6f)); // what was hidden on purpose stays hidden
    }
    st->color = c;
    for (int i = 0; i < 4; i++) {
        Color b = st->bcolor[i];
        if (b == st->ink_src) st->bcolor[i] = c;
        else if (!st->kept || (!in_kept && b != st->bg_src && !ground_stays(color_over(b, under)))) st->bcolor[i] = frame(b, parent ? parent->bg_new : e->sheet, e);
    }
    if (!st->kept && st->deco_color && !(parent && parent->deco_color == st->deco_color)) st->deco_color = invert(st->deco_color, e);
    if (st->has_shadow && !st->kept) st->shadow.c = 0x40000000;
}
