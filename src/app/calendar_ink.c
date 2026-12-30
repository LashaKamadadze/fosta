// Colours of the planner: from one ink per calendar to what can be read on it.
#include "app/calendar.h"
#include <math.h>

static Color blend(Color a, Color b, float t) {
    u32 out = 0xff000000u;
    for (int s = 0; s < 24; s += 8) {
        float x = (float)(a >> s & 255), y = (float)(b >> s & 255);
        out |= (u32)lroundf(x + (y - x) * CLAMP(t, 0, 1)) << s;
    }
    return out;
}
static float luminance(Color c) {
    float v[3];
    for (int i = 0; i < 3; i++) {
        float x = (float)(c >> (16 - 8 * i) & 255) / 255;
        v[i] = x <= .04045f ? x / 12.92f : powf((x + .055f) / 1.055f, 2.4f);
    }
    return .2126f * v[0] + .7152f * v[1] + .0722f * v[2];
}
static float contrast(Color a, Color b) {
    float x = luminance(a), y = luminance(b);
    return (MAX(x, y) + .05f) / (MIN(x, y) + .05f);
}
static Color ink_of(u32 color) { return color & 0xffffff ? color | 0xff000000u : 0xff2C5F93u; }

Color ink_tint(u32 color, bool dark) {
    Color c = ink_of(color);
    if (!dark) return c;
    // On dark paper: the same hue with more light, rather than with white in it
    u32 r = c >> 16 & 255, g = c >> 8 & 255, b = c & 255, top = MAX(MAX(r, g), MAX(b, 1u));
    if (top < 220) r = r * 220 / top, g = g * 220 / top, b = b * 220 / top;
    return blend(0xff000000u | r << 16 | g << 8 | b, 0xffffffff, .12f);
}
Color ink_wash(u32 color, Color sheet, bool dark, float strength) {
    Color c = ink_of(color);
    if (!dark) return blend(sheet, c, .13f * strength);
    // On dark paper ink needs more body, but never so much that light words drown in it
    Color out = sheet;
    float t = .3f * strength;
    do out = blend(sheet, blend(c, 0xffffffff, .05f), t);
    while (luminance(out) > .125f && (t -= .02f) > 0);
    return out;
}
Color ink_on(u32 color, Color ground, Color text, bool dark) {
    Color ink = ink_tint(color, dark), c = ink;
    for (int i = 1; i <= 20 && contrast(c, ground) < 4.7f; i++) c = blend(ink, text, (float)i / 20);
    return c;
}
