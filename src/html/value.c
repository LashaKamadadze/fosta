// CSS values: lengths, colours, gradients, and shorthands taken apart.
#include "html/style.h"
#include <math.h>

typedef struct { const char *p; int n; } Tok;

static bool is(Tok t, const char *s) {
    int i = 0;
    for (; i < t.n && s[i]; i++) if (low(t.p[i]) != s[i]) return false;
    return i == t.n && !s[i];
}
static bool starts(Tok t, const char *s) {
    int i = 0;
    for (; s[i]; i++) if (i >= t.n || low(t.p[i]) != s[i]) return false;
    return true;
}
static int pick(Tok t, const char *list) { // place in "a|b|c", or -1
    for (int k = 0; *list; k++) {
        const char *e = strchrnul(list, '|');
        int n = (int)(e - list), i = 0;
        if (n == t.n) while (i < n && low(t.p[i]) == list[i]) i++;
        if (n == t.n && i == n) return k;
        list = *e ? e + 1 : e;
    }
    return -1;
}
// Cuts at white space (and at sep, when given) outside brackets and quotes
static int split(const char *s, int n, char sep, Tok *out, int max) {
    int k = 0, i = 0;
    while (i < n && k < max) {
        while (i < n && (space(s[i]) || (sep && s[i] == sep))) i++;
        int from = i, depth = 0;
        char q = 0;
        for (; i < n; i++) {
            char c = s[i];
            if (q) { if (c == q) q = 0; else if (c == '\\' && i + 1 < n) i++; continue; }
            if (c == '"' || c == '\'') q = c;
            else if (c == '(') depth++;
            else if (c == ')') depth -= depth > 0;
            else if (!depth && (sep ? c == sep : space(c))) break;
        }
        int end = i;
        while (end > from && space(s[end - 1])) end--;
        if (end > from) out[k++] = (Tok){s + from, end - from};
    }
    return k;
}
static Tok trim(Tok t) {
    while (t.n && space(*t.p)) t.p++, t.n--;
    while (t.n && space(t.p[t.n - 1])) t.n--;
    return t;
}
static Tok inner(Tok t) { // what is between the brackets
    const char *o = memchr(t.p, '(', (size_t)t.n);
    if (!o) return (Tok){t.p, 0};
    int from = (int)(o - t.p) + 1, end = t.n;
    if (end > from && t.p[end - 1] == ')') end--;
    return trim((Tok){t.p + from, end - from});
}

// ── Numbers and lengths ─────────────────────────────────────────
static int number(const char *s, int n, float *v) { // bytes used
    int i = 0;
    double r = 0, f = 0.1;
    bool neg = false, any = false;
    if (i < n && (s[i] == '+' || s[i] == '-')) neg = s[i++] == '-';
    for (; i < n && s[i] >= '0' && s[i] <= '9'; i++) r = MIN(r * 10 + (s[i] - '0'), 1e9), any = true;
    if (i < n && s[i] == '.' && (i + 1 < n ? s[i + 1] >= '0' && s[i + 1] <= '9' : any))
        for (i++; i < n && s[i] >= '0' && s[i] <= '9'; i++) r += (s[i] - '0') * f, f /= 10, any = true;
    else if (i < n && s[i] == '.' && any) i++; // "12.px"
    if (!any) return 0;
    if (i + 1 < n && low(s[i]) == 'e' && ((s[i + 1] >= '0' && s[i + 1] <= '9') || (i + 2 < n && s[i + 1] == '-' && s[i + 2] >= '0' && s[i + 2] <= '9'))) {
        bool en = s[++i] == '-';
        int e = 0;
        for (i += en; i < n && s[i] >= '0' && s[i] <= '9'; i++) e = MIN(e * 10 + s[i] - '0', 30);
        r *= pow(10, en ? -e : e);
    }
    r = MIN(r, 1e7);
    *v = (float)(neg ? -r : r);
    return i;
}
static Len scale(Len a, float k) {
    a.px *= k; a.em *= k; a.rem *= k; a.pct *= k; a.vw *= k; a.vh *= k; a.num *= k;
    return a;
}
static Len plus(Len a, Len b, float k) {
    a.px += b.px * k; a.em += b.em * k; a.rem += b.rem * k; a.pct += b.pct * k; a.vw += b.vw * k; a.vh += b.vh * k; a.num += b.num * k;
    if (a.kind != b.kind) a.kind = a.kind == L_NUM && a.num == 0 ? b.kind : b.kind == L_NUM && b.num == 0 ? a.kind : L_BAD;
    return a;
}
static float rough(Len a) { return a.px + (a.em + a.rem) * 16 + a.pct * 6 + (a.vw + a.vh) * 7 + a.num; } // to compare unlike units
typedef struct { const char *s, *end; int depth; } Calc;
static Len calc_sum(Calc *c);
static void calc_space(Calc *c) { while (c->s < c->end && space(*c->s)) c->s++; }
static Len simple_len(const char *s, int n, int *used) {
    Len r = {.kind = L_BAD};
    float v;
    int i = number(s, n, &v);
    if (!i) return r;
    Tok u = {s + i, 0};
    while (i < n && ((low(s[i]) >= 'a' && low(s[i]) <= 'z') || s[i] == '%')) i++, u.n++;
    *used = i;
    r.kind = L_LEN;
    if (!u.n) r.kind = L_NUM, r.num = v;
    else if (is(u, "px")) r.px = v;
    else if (is(u, "pt")) r.px = v * 4 / 3;
    else if (is(u, "%")) r.pct = v;
    else if (is(u, "em")) r.em = v;
    else if (is(u, "rem")) r.rem = v;
    else if (is(u, "ex") || is(u, "ch")) r.em = v * 0.55f;
    else if (pick(u, "vw|svw|lvw|dvw|vmin|vi") >= 0) r.vw = v;
    else if (pick(u, "vh|svh|lvh|dvh|vmax|vb") >= 0) r.vh = v;
    else if (is(u, "pc")) r.px = v * 16;
    else if (is(u, "in")) r.px = v * 96;
    else if (is(u, "cm")) r.px = v * 96 / 2.54f;
    else if (is(u, "mm")) r.px = v * 96 / 25.4f;
    else if (is(u, "q")) r.px = v * 96 / 101.6f;
    else r.kind = L_BAD;
    return r;
}
static Len calc_list(Calc *c, int fn) { // min, max, clamp
    Len v[3] = {0}, best = {.kind = L_BAD};
    int n = 0;
    while (c->s < c->end) {
        Len a = calc_sum(c);
        if (n < 3) v[n] = a;
        if (a.kind == L_BAD) return a;
        // a share of the container against a fixed length: the fixed one decides, the container bounds it anyway
        if (!n || (fn == 0 ? rough(a) < rough(best) : rough(a) > rough(best))) best = a;
        n++;
        calc_space(c);
        if (c->s < c->end && *c->s == ',') { c->s++; continue; }
        break;
    }
    if (fn == 2 && n == 3) best = rough(v[1]) < rough(v[0]) ? v[0] : rough(v[1]) > rough(v[2]) ? v[2] : v[1];
    return best;
}
static Len calc_atom(Calc *c) {
    Len r = {.kind = L_BAD};
    calc_space(c);
    if (c->s >= c->end || c->depth > 12) return r;
    const char *p = c->s;
    while (p < c->end && ((low(*p) >= 'a' && low(*p) <= 'z') || *p == '-') && p - c->s < 20) p++;
    if (p < c->end && *p == '(') {
        Tok f = {c->s, (int)(p - c->s)};
        int fn = f.n ? pick(f, "min|max|clamp|calc|-webkit-calc") : 3;
        if (fn < 0) return r;
        c->s = p + 1;
        c->depth++;
        r = fn < 3 ? calc_list(c, fn) : calc_sum(c);
        c->depth--;
        calc_space(c);
        if (c->s < c->end && *c->s == ')') c->s++;
        return r;
    }
    int used = 0;
    r = simple_len(c->s, (int)(c->end - c->s), &used);
    c->s += used;
    return r;
}
static Len calc_product(Calc *c) {
    Len a = calc_atom(c);
    for (;;) {
        calc_space(c);
        if (a.kind == L_BAD || c->s >= c->end || (*c->s != '*' && *c->s != '/')) return a;
        bool div = *c->s++ == '/';
        Len b = calc_atom(c);
        if (div) {
            if (b.kind != L_NUM || b.num == 0) return (Len){.kind = L_BAD};
            a = scale(a, 1 / b.num);
        } else if (b.kind == L_NUM) a = scale(a, b.num);
        else if (a.kind == L_NUM && b.kind == L_LEN) a = scale(b, a.num);
        else return (Len){.kind = L_BAD};
    }
}
static Len calc_sum(Calc *c) {
    Len a = calc_product(c);
    for (;;) {
        calc_space(c);
        if (a.kind == L_BAD || c->s >= c->end || (*c->s != '+' && *c->s != '-')) return a;
        bool neg = *c->s++ == '-';
        Len b = calc_product(c);
        if (b.kind == L_BAD) return b;
        a = plus(a, b, neg ? -1 : 1);
    }
}
static Len len_tok(Tok t) {
    if (!t.n) return (Len){.kind = L_BAD};
    char c = low(t.p[0]);
    if (is(t, "auto")) return (Len){.kind = L_AUTO};
    if ((c >= 'a' && c <= 'z') || (c == '-' && t.n > 1 && low(t.p[1]) >= 'a' && low(t.p[1]) <= 'z')) {
        if (!memchr(t.p, '(', (size_t)t.n)) return (Len){.kind = L_BAD};
        Calc k = {t.p, t.p + t.n, 0};
        return calc_atom(&k);
    }
    int used = 0;
    Len r = simple_len(t.p, t.n, &used);
    if (used != t.n) r.kind = L_BAD;
    return r;
}
Len len_parse(const char *s, size_t n) { return len_tok(trim((Tok){s, (int)MIN(n, 4096)})); }
bool uses_viewport(const Decl *d) {
    switch (d->prop) {
    case P_COLOR: case P_BG: case P_BG_IMAGE: case P_SHADOW: case P_BC_T: case P_BC_R: case P_BC_B: case P_BC_L: case P_DECO_COLOR: return false;
    default: return d->u.len.kind == L_LEN && (d->u.len.vw != 0 || d->u.len.vh != 0);
    }
}

// ── Colours ─────────────────────────────────────────────────────
static const char color_names[] =
    "aliceblue f0f8ff antiquewhite faebd7 aqua 00ffff aquamarine 7fffd4 azure f0ffff beige f5f5dc bisque ffe4c4 black 000000 "
    "blanchedalmond ffebcd blue 0000ff blueviolet 8a2be2 brown a52a2a burlywood deb887 cadetblue 5f9ea0 chartreuse 7fff00 "
    "chocolate d2691e coral ff7f50 cornflowerblue 6495ed cornsilk fff8dc crimson dc143c cyan 00ffff darkblue 00008b darkcyan 008b8b "
    "darkgoldenrod b8860b darkgray a9a9a9 darkgreen 006400 darkgrey a9a9a9 darkkhaki bdb76b darkmagenta 8b008b darkolivegreen 556b2f "
    "darkorange ff8c00 darkorchid 9932cc darkred 8b0000 darksalmon e9967a darkseagreen 8fbc8f darkslateblue 483d8b "
    "darkslategray 2f4f4f darkslategrey 2f4f4f darkturquoise 00ced1 darkviolet 9400d3 deeppink ff1493 deepskyblue 00bfff "
    "dimgray 696969 dimgrey 696969 dodgerblue 1e90ff firebrick b22222 floralwhite fffaf0 forestgreen 228b22 fuchsia ff00ff "
    "gainsboro dcdcdc ghostwhite f8f8ff gold ffd700 goldenrod daa520 gray 808080 green 008000 greenyellow adff2f grey 808080 "
    "honeydew f0fff0 hotpink ff69b4 indianred cd5c5c indigo 4b0082 ivory fffff0 khaki f0e68c lavender e6e6fa lavenderblush fff0f5 "
    "lawngreen 7cfc00 lemonchiffon fffacd lightblue add8e6 lightcoral f08080 lightcyan e0ffff lightgoldenrodyellow fafad2 "
    "lightgray d3d3d3 lightgreen 90ee90 lightgrey d3d3d3 lightpink ffb6c1 lightsalmon ffa07a lightseagreen 20b2aa "
    "lightskyblue 87cefa lightslategray 778899 lightslategrey 778899 lightsteelblue b0c4de lightyellow ffffe0 lime 00ff00 "
    "limegreen 32cd32 linen faf0e6 magenta ff00ff maroon 800000 mediumaquamarine 66cdaa mediumblue 0000cd mediumorchid ba55d3 "
    "mediumpurple 9370db mediumseagreen 3cb371 mediumslateblue 7b68ee mediumspringgreen 00fa9a mediumturquoise 48d1cc "
    "mediumvioletred c71585 midnightblue 191970 mintcream f5fffa mistyrose ffe4e1 moccasin ffe4b5 navajowhite ffdead navy 000080 "
    "oldlace fdf5e6 olive 808000 olivedrab 6b8e23 orange ffa500 orangered ff4500 orchid da70d6 palegoldenrod eee8aa palegreen 98fb98 "
    "paleturquoise afeeee palevioletred db7093 papayawhip ffefd5 peachpuff ffdab9 peru cd853f pink ffc0cb plum dda0dd "
    "powderblue b0e0e6 purple 800080 rebeccapurple 663399 red ff0000 rosybrown bc8f8f royalblue 4169e1 saddlebrown 8b4513 "
    "salmon fa8072 sandybrown f4a460 seagreen 2e8b57 seashell fff5ee sienna a0522d silver c0c0c0 skyblue 87ceeb slateblue 6a5acd "
    "slategray 708090 slategrey 708090 snow fffafa springgreen 00ff7f steelblue 4682b4 tan d2b48c teal 008080 thistle d8bfd8 "
    "tomato ff6347 turquoise 40e0d0 violet ee82ee wheat f5deb3 white ffffff whitesmoke f5f5f5 yellow ffff00 yellowgreen 9acd32 "
    "windowtext 000000 window ffffff canvastext 000000 canvas ffffff buttontext 000000 buttonface efefef menutext 000000 "
    "infobackground ffffe1 linktext 0000ee ";

static float channel(Tok t, float full) { // a number, or a share of full
    Len l = len_tok(t);
    return l.kind == L_NUM ? l.num : l.kind == L_LEN ? l.pct / 100 * full : 0;
}
static u8 byte_of(float v) { return (u8)(CLAMP(v, 0, 255) + 0.5f); }
static bool color_tok(Tok t, Color *out) {
    if (!t.n) return false;
    if (t.p[0] == '#') {
        int d[8], n = t.n - 1;
        if (n > 8 || n < 3) return false;
        for (int i = 0; i < n; i++) if ((d[i] = hex_value(t.p[i + 1])) < 0) return false;
        if (n == 5) n = 4;
        if (n == 7) n = 6;
        u32 v = 0;
        if (n <= 4) for (int i = 0; i < n; i++) v = v << 8 | (u32)(d[i] * 17);
        else for (int i = 0; i < n; i++) v = v << 4 | (u32)d[i];
        *out = n == 3 || n == 6 ? 0xFF000000 | v : v >> 8 | v << 24;
        return true;
    }
    if (is(t, "transparent")) { *out = 0; return true; }
    if (memchr(t.p, '(', (size_t)t.n)) {
        static const char *fns = "rgb|rgba|hsl|hsla|oklab|oklch|hwb";
        const char *o = memchr(t.p, '(', (size_t)t.n);
        int fn = pick((Tok){t.p, (int)(o - t.p)}, fns);
        if (fn < 0) return false;
        Tok in = inner(t), part[2], v[8];
        int np = split(in.p, in.n, '/', part, 2);
        if (!np) return false;
        int n = split(part[0].p, part[0].n, memchr(part[0].p, ',', (size_t)part[0].n) ? ',' : 0, v, 8);
        if (n < 3) return false;
        float alpha = np == 2 ? channel(part[1], 1) : n >= 4 ? channel(v[3], 1) : 1;
        u8 a = byte_of(CLAMP(alpha, 0, 1) * 255);
        if (fn < 2) { *out = (u32)a << 24 | (u32)byte_of(channel(v[0], 255)) << 16 | (u32)byte_of(channel(v[1], 255)) << 8 | byte_of(channel(v[2], 255)); return true; }
        if (fn >= 4 && fn < 6) {
            float L = channel(v[0], 1), x = channel(v[1], 0.4f), y = channel(v[2], 0.4f);
            if (fn == 5) {
                float deg = 0;
                number(v[2].p, v[2].n, &deg);
                float r = deg * (float)M_PI / 180;
                y = x * sinf(r), x = x * cosf(r);
            }
            *out = oklab_color((Lab){CLAMP(L, 0, 1), CLAMP(x, -0.5f, 0.5f), CLAMP(y, -0.5f, 0.5f)}, a);
            return true;
        }
        float h = 0;
        number(v[0].p, v[0].n, &h);
        h = fmodf(fmodf(h, 360) + 360, 360) / 60;
        float s = channel(v[1], 1), l = channel(v[2], 1);
        if (s > 1) s /= 100;
        if (l > 1) l /= 100;
        if (fn == 6) { // white and black mixed in
            float w = CLAMP(s, 0, 1), k = CLAMP(l, 0, 1), val = 1 - k;
            s = val > 0 ? 1 - w / val : 0;
            l = val * (1 - CLAMP(s, 0, 1) / 2);
            s = l > 0 && l < 1 ? (val - l) / MIN(l, 1 - l) : 0;
        }
        s = CLAMP(s, 0, 1); l = CLAMP(l, 0, 1);
        float c = (1 - fabsf(2 * l - 1)) * s, x = c * (1 - fabsf(fmodf(h, 2) - 1)), m = l - c / 2, r = 0, g = 0, b = 0;
        switch ((int)h) {
        case 0: r = c; g = x; break;
        case 1: r = x; g = c; break;
        case 2: g = c; b = x; break;
        case 3: g = x; b = c; break;
        case 4: r = x; b = c; break;
        default: r = c; b = x;
        }
        *out = (u32)a << 24 | (u32)byte_of((r + m) * 255) << 16 | (u32)byte_of((g + m) * 255) << 8 | byte_of((b + m) * 255);
        return true;
    }
    if (t.n < 3 || t.n > 24) return false;
    char name[32];
    name[0] = ' ';
    for (int i = 0; i < t.n; i++) name[i + 1] = low(t.p[i]);
    name[t.n + 1] = ' ';
    name[t.n + 2] = 0;
    if (memchr(name + 1, ' ', (size_t)t.n)) return false;
    const char *f = str_starts(color_names, name + 1) ? color_names : strstr(color_names, name);
    if (!f) return false;
    f += t.n + (f == color_names ? 1 : 2); // the first name has no space before it
    u32 v = 0;
    for (int i = 0; i < 6; i++) { if (hex_value(f[i]) < 0) return false; v = v << 4 | (u32)hex_value(f[i]); }
    *out = 0xFF000000 | v;
    return true;
}
bool css_color(const char *s, size_t n, Color *out) { return color_tok(trim((Tok){s, (int)MIN(n, 4096)}), out); }

// ── Pictures and gradients ──────────────────────────────────────
static const char *url_of(Arena *mem, Tok t) {
    Tok u = inner(t);
    if (u.n >= 2 && (u.p[0] == '"' || u.p[0] == '\'')) {
        char q = u.p[0];
        u.p++, u.n--;
        if (u.p[u.n - 1] == q) u.n--;
    }
    return u.n ? arena_strndup(mem, u.p, (size_t)u.n) : NULL;
}
static const Gradient *gradient(Arena *mem, Tok t) {
    bool radial = starts(t, "radial") || starts(t, "repeating-radial") || starts(t, "-webkit-radial"), old = starts(t, "-");
    if (!radial && !starts(t, "linear-gradient(") && !starts(t, "repeating-linear-gradient(") && !starts(t, "-webkit-linear-gradient(") &&
        !starts(t, "-moz-linear-gradient(")) return NULL;
    Tok in = inner(t), part[16];
    int n = split(in.p, in.n, ',', part, 16), i = 0;
    if (n < 2) return NULL;
    Gradient *g = arena_alloc(mem, sizeof *g);
    g->angle = radial ? -1 : 180;
    Color c;
    Tok w[4];
    int nw = split(part[0].p, part[0].n, 0, w, 4);
    if (nw && !color_tok(w[0], &c)) {
        i = 1;
        float v;
        int used = number(w[0].p, w[0].n, &v);
        if (radial) {}
        else if (used) {
            Tok u = {w[0].p + used, w[0].n - used};
            g->angle = is(u, "turn") ? v * 360 : is(u, "rad") ? v * 180 / (float)M_PI : is(u, "grad") ? v * 0.9f : v;
            if (old) g->angle = 90 - g->angle;
        } else {
            bool l = false, r = false, top = false, b = false;
            for (int k = 0; k < nw; k++) l |= is(w[k], "left"), r |= is(w[k], "right"), top |= is(w[k], "top"), b |= is(w[k], "bottom");
            g->angle = r && top ? 45 : r && b ? 135 : l && b ? 225 : l && top ? 315 : r ? 90 : l ? 270 : top ? 0 : 180;
            if (old) g->angle += 180; // the old syntax names where it starts
        }
        if (!radial) g->angle = fmodf(fmodf(g->angle, 360) + 360, 360);
    }
    for (; i < n && g->n < COUNT(g->stop); i++) {
        nw = split(part[i].p, part[i].n, 0, w, 4);
        if (!nw || !color_tok(w[0], &c)) continue;
        Stop s = {.c = c};
        if (nw > 1) {
            Len l = len_tok(w[1]);
            if (l.kind == L_LEN && l.px == 0) s.at = l.pct / 100, s.has_at = true;
        }
        g->stop[g->n++] = s;
    }
    if (g->n < 1) return NULL;
    if (g->n == 1) g->stop[g->n++] = g->stop[0];
    if (!g->stop[0].has_at) g->stop[0].at = 0, g->stop[0].has_at = true;
    if (!g->stop[g->n - 1].has_at) g->stop[g->n - 1].at = 1, g->stop[g->n - 1].has_at = true;
    for (int k = 1; k < g->n; k++) if (!g->stop[k].has_at) { // spread the ones in between
        int e = k;
        while (!g->stop[e].has_at) e++;
        for (int m = k; m < e; m++)
            g->stop[m].at = g->stop[k - 1].at + (g->stop[e].at - g->stop[k - 1].at) * (float)(m - k + 1) / (float)(e - k + 1), g->stop[m].has_at = true;
    }
    return g;
}

// ── Fonts ───────────────────────────────────────────────────────
int family_of(const char *s, size_t n) {
    Tok f[16];
    int k = split(s, (int)MIN(n, 2048), ',', f, 16);
    for (int i = 0; i < k; i++) {
        Tok t = f[i];
        while (t.n && (*t.p == '"' || *t.p == '\'')) t.p++, t.n--;
        while (t.n && (t.p[t.n - 1] == '"' || t.p[t.n - 1] == '\'')) t.n--;
        if (pick(t, "monospace|ui-monospace|courier|courier new|consolas|menlo|monaco|sfmono-regular|lucida console|andale mono") >= 0) return FAM_MONO;
        if (pick(t, "serif|ui-serif|georgia|times|times new roman|garamond|eb garamond|palatino|palatino linotype|book antiqua|cambria|"
                    "baskerville|didot|merriweather|playfair display|lora|bookman old style|constantia|hoefler text") >= 0) return FAM_SERIF;
        if (pick(t, "sans-serif|system-ui|arial|helvetica|helvetica neue|verdana|tahoma|calibri|aptos|segoe ui|roboto|inter|open sans|lato|"
                    "trebuchet ms|geneva|-apple-system|blinkmacsystemfont|ubuntu|cantarell|montserrat|poppins|noto sans|google sans|sylfaen") >= 0) return FAM_UI;
        const char *e = t.p + t.n;
        if (find_ci(t.p, e, "mono") || find_ci(t.p, e, "code")) return FAM_MONO;
        if (find_ci(t.p, e, "serif") && !find_ci(t.p, e, "sans")) return FAM_SERIF;
    }
    return -1;
}

// ── Properties ──────────────────────────────────────────────────
enum { S_MARGIN = P_COUNT, S_PADDING, S_INSET, S_BORDER, S_BORDER_T, S_BORDER_R, S_BORDER_B, S_BORDER_L, S_BWIDTH, S_BSTYLE, S_BCOLOR,
       S_RADIUS, S_BACKGROUND, S_FONT, S_LIST, S_FLEX, S_FLOW, S_GAP, S_PLACE_CONTENT, S_PLACE_ITEMS, P_NONE };
static const struct { const char *name; u8 id; } props[] = {
    {"color", P_COLOR}, {"font-size", P_SIZE}, {"font-family", P_FAMILY}, {"font-weight", P_WEIGHT}, {"font-style", P_ITALIC},
    {"line-height", P_LINE}, {"letter-spacing", P_TRACK}, {"word-spacing", P_WORD}, {"text-indent", P_INDENT}, {"text-align", P_ALIGN},
    {"text-transform", P_TRANSFORM}, {"white-space", P_WS}, {"word-break", P_WBREAK}, {"overflow-wrap", P_WBREAK}, {"word-wrap", P_WBREAK},
    {"direction", P_DIR}, {"list-style-type", P_LIST}, {"list-style-position", P_LIST_POS}, {"visibility", P_VISIBILITY},
    {"border-collapse", P_COLLAPSE}, {"border-spacing", P_SPACING}, {"empty-cells", P_EMPTY}, {"display", P_DISPLAY}, {"float", P_FLOAT},
    {"clear", P_CLEAR}, {"position", P_POSITION}, {"vertical-align", P_VALIGN}, {"overflow", P_OVERFLOW}, {"overflow-x", P_OVERFLOW},
    {"overflow-y", P_OVERFLOW}, {"box-sizing", P_BOX}, {"table-layout", P_TABLE_LAYOUT}, {"text-decoration", P_DECO},
    {"text-decoration-line", P_DECO}, {"text-decoration-color", P_DECO_COLOR}, {"opacity", P_OPACITY}, {"width", P_WIDTH}, {"height", P_HEIGHT},
    {"min-width", P_MIN_W}, {"min-height", P_MIN_H}, {"max-width", P_MAX_W}, {"max-height", P_MAX_H}, {"margin-top", P_MARGIN_T},
    {"margin-right", P_MARGIN_R}, {"margin-bottom", P_MARGIN_B}, {"margin-left", P_MARGIN_L}, {"margin-inline-start", P_MARGIN_L},
    {"margin-inline-end", P_MARGIN_R}, {"margin-block-start", P_MARGIN_T}, {"margin-block-end", P_MARGIN_B}, {"padding-top", P_PAD_T},
    {"padding-right", P_PAD_R}, {"padding-bottom", P_PAD_B}, {"padding-left", P_PAD_L}, {"padding-inline-start", P_PAD_L},
    {"padding-inline-end", P_PAD_R}, {"border-top-width", P_BW_T}, {"border-right-width", P_BW_R}, {"border-bottom-width", P_BW_B},
    {"border-left-width", P_BW_L}, {"border-top-style", P_BS_T}, {"border-right-style", P_BS_R}, {"border-bottom-style", P_BS_B},
    {"border-left-style", P_BS_L}, {"border-top-color", P_BC_T}, {"border-right-color", P_BC_R}, {"border-bottom-color", P_BC_B},
    {"border-left-color", P_BC_L}, {"border-top-left-radius", P_RADIUS_TL}, {"border-top-right-radius", P_RADIUS_TR},
    {"border-bottom-right-radius", P_RADIUS_BR}, {"border-bottom-left-radius", P_RADIUS_BL}, {"top", P_INSET_T}, {"right", P_INSET_R},
    {"bottom", P_INSET_B}, {"left", P_INSET_L}, {"background-color", P_BG}, {"background-image", P_BG_IMAGE},
    {"background-size", P_BG_SIZE}, {"background-repeat", P_BG_REPEAT}, {"background-position", P_BG_POS}, {"box-shadow", P_SHADOW},
    {"flex-direction", P_FDIR}, {"flex-wrap", P_FWRAP}, {"justify-content", P_JUSTIFY}, {"align-items", P_ITEMS}, {"align-self", P_SELF},
    {"flex-grow", P_GROW}, {"flex-shrink", P_SHRINK}, {"flex-basis", P_BASIS}, {"order", P_ORDER}, {"column-gap", P_GAP_X}, {"row-gap", P_GAP_Y},
    {"margin", S_MARGIN}, {"padding", S_PADDING}, {"inset", S_INSET}, {"border", S_BORDER}, {"border-top", S_BORDER_T},
    {"border-right", S_BORDER_R}, {"border-bottom", S_BORDER_B}, {"border-left", S_BORDER_L}, {"border-width", S_BWIDTH},
    {"border-style", S_BSTYLE}, {"border-color", S_BCOLOR}, {"border-radius", S_RADIUS}, {"background", S_BACKGROUND}, {"font", S_FONT},
    {"list-style", S_LIST}, {"flex", S_FLEX}, {"flex-flow", S_FLOW}, {"gap", S_GAP}, {"grid-gap", S_GAP}, {"place-content", S_PLACE_CONTENT},
    {"place-items", S_PLACE_ITEMS}, {"font-variant-numeric", P_TABULAR}, {"grid-template-columns", P_GRID}, {"grid-column", P_SPAN}, {"clip", P_CUT}, {"clip-path", P_CUT},
    {"grid-column-gap", P_GAP_X}, {"grid-row-gap", P_GAP_Y},
};
static int prop_find(const char *s) {
    static u8 slot[512];
    static bool done;
    if (!done) {
        done = true;
        for (int i = 0; i < COUNT(props); i++) {
            u32 h = (u32)(hash_str(props[i].name) >> 24) & 511;
            while (slot[h]) h = (h + 1) & 511;
            slot[h] = (u8)(i + 1);
        }
    }
    for (u32 h = (u32)(hash_str(s) >> 24) & 511; slot[h]; h = (h + 1) & 511)
        if (!strcmp(props[slot[h] - 1].name, s)) return props[slot[h] - 1].id;
    return P_NONE;
}

typedef struct { Arena *mem; Decls *out; bool important; } Sink;
static Decl *add(Sink *k, int prop) {
    vec_push(k->out, ((Decl){.prop = (u8)prop, .important = k->important}));
    return &k->out->v[k->out->n - 1];
}
static bool add_kw(Sink *k, int prop, int kw) { return kw >= 0 && (add(k, prop)->kw = (u8)kw, true); }
static bool add_len(Sink *k, int prop, Tok t) {
    Len l = len_tok(t);
    if (l.kind == L_BAD || (l.kind == L_AUTO && ((prop >= P_PAD_T && prop <= P_PAD_L) || (prop >= P_BW_T && prop <= P_BW_L)))) return false;
    if (l.kind == L_NUM) l.kind = L_LEN, l.px = l.num; // "width: 600" means pixels in half of all letters
    add(k, prop)->u.len = l;
    return true;
}
static bool add_color(Sink *k, int prop, Tok t) {
    Color c = 0;
    bool current = is(t, "currentcolor");
    if (!current && !color_tok(t, &c)) return false;
    Decl *d = add(k, prop);
    d->u.c = c;
    d->kw = current ? COL_CURRENT : 0;
    return true;
}
static const char *border_styles = "none|solid|dashed|dotted|double|hidden|groove|ridge|inset|outset";
static int border_style(Tok t) {
    int b = pick(t, border_styles);
    return b < 5 ? b : b == 5 ? BS_NONE : BS_SOLID;
}
static bool border_width(Sink *k, int prop, Tok t) {
    int w = pick(t, "thin|medium|thick");
    if (w < 0) return add_len(k, prop, t);
    add(k, prop)->u.len = (Len){.kind = L_LEN, .px = (float)(w * 2 + 1)};
    return true;
}
static void border_side(Sink *k, int side, const char *v, int n) {
    Tok t[6];
    int nt = split(v, n, 0, t, 6);
    int w = -1, s = -1, c = -1;
    for (int i = 0; i < nt; i++) {
        Color tmp;
        if (s < 0 && border_style(t[i]) >= 0) s = i;
        else if (c < 0 && (color_tok(t[i], &tmp) || is(t[i], "currentcolor"))) c = i;
        else if (w < 0) w = i;
    }
    if (w < 0 || !border_width(k, P_BW_T + side, t[w])) add(k, P_BW_T + side)->u.len = (Len){.kind = L_LEN, .px = 3};
    add(k, P_BS_T + side)->kw = (u8)(s >= 0 ? border_style(t[s]) : BS_NONE);
    if (c < 0 || !add_color(k, P_BC_T + side, t[c])) add(k, P_BC_T + side)->kw = COL_CURRENT;
}
static void background_position(Sink *k, const Tok *t, int n) {
    Dim v[2] = {{0, 50, D_LEN}, {0, 50, D_LEN}};
    bool seen_x = false;
    for (int i = 0; i < n && i < 2; i++) {
        int w = pick(t[i], "left|center|right|top|bottom");
        if (w == 0 || w == 2) v[0].pct = w ? 100 : 0, seen_x = true;
        else if (w >= 3) v[1].pct = w == 4 ? 100 : 0;
        else if (w == 1) seen_x = true;
        else {
            Len l = len_tok(t[i]);
            if (l.kind == L_BAD) continue;
            v[seen_x || i] = (Dim){l.px + l.num, l.pct, D_LEN};
            seen_x = true;
        }
    }
    Decl *d = add(k, P_BG_POS);
    d->pair = arena_alloc(k->mem, sizeof v);
    memcpy(d->pair, v, sizeof v);
}
static void background_size(Sink *k, const Tok *t, int n) {
    int w = n ? pick(t[0], "auto|cover|contain") : 0;
    Decl *d = add(k, P_BG_SIZE);
    d->kw = (u8)(w > 0 ? w : w == 0 && n < 2 ? BG_AUTO : BG_SIZE);
    if (d->kw != BG_SIZE) return;
    d->pair = arena_alloc(k->mem, 2 * sizeof *d->pair);
    for (int i = 0; i < 2 && i < n; i++) {
        Len l = len_tok(t[i]);
        if (l.kind == L_LEN || l.kind == L_NUM) d->pair[i] = (Dim){l.px, l.pct, D_LEN};
    }
}
static bool bg_picture(Sink *k, Tok t) {
    if (starts(t, "url(")) {
        const char *u = url_of(k->mem, t);
        if (u) { Decl *d = add(k, P_BG_IMAGE); d->kw = 1; d->u.s = u; }
        return true;
    }
    const Gradient *g = memchr(t.p, '(', (size_t)t.n) ? gradient(k->mem, t) : NULL;
    if (!g) return is(t, "none") && add_kw(k, P_BG_IMAGE, 0);
    Decl *d = add(k, P_BG_IMAGE);
    d->kw = 2;
    d->u.g = g;
    return true;
}
static const char *repeats = "repeat|no-repeat|repeat-x|repeat-y|space|round";
static void background(Sink *k, const char *v, int n) {
    Tok layer[8], t[16], pos[4], size[2];
    int nl = split(v, n, ',', layer, 8), npos = 0, nsize = 0;
    add(k, P_BG)->u.c = 0;
    add(k, P_BG_IMAGE)->kw = 0;
    add(k, P_BG_REPEAT)->kw = 0;
    bool picture = false;
    for (int l = 0; l < nl; l++) {
        int nt = split(layer[l].p, layer[l].n, 0, t, 16);
        bool slash = false;
        for (int i = 0; i < nt; i++) {
            Tok x = t[i];
            if (x.p[0] == '/') { slash = true; x.p++, x.n--; if (!x.n) continue; }
            Color c;
            if (color_tok(x, &c)) { add_color(k, P_BG, x); continue; }
            if (memchr(x.p, '(', (size_t)x.n) && !starts(x, "calc")) { if (!picture) picture = bg_picture(k, x); continue; }
            if (picture && l) continue;
            int r = pick(x, repeats);
            if (r >= 0) { add_kw(k, P_BG_REPEAT, r); continue; }
            if (slash) { if (nsize < 2) size[nsize++] = x; continue; }
            const char *sl = memchr(x.p, '/', (size_t)x.n);
            if (sl) {
                Tok a = {x.p, (int)(sl - x.p)}, b = {sl + 1, x.n - (int)(sl - x.p) - 1};
                if (npos < 4 && a.n) pos[npos++] = a;
                if (b.n && nsize < 2) size[nsize++] = b;
                slash = true;
            } else if (npos < 4 && pick(x, "left|center|right|top|bottom") + 1 + (len_tok(x).kind >= L_LEN)) pos[npos++] = x;
        }
    }
    if (npos) background_position(k, pos, npos);
    if (nsize) background_size(k, size, nsize);
}
static bool weight(Sink *k, Tok t) {
    int w = pick(t, "normal|bold|bolder|lighter");
    float v;
    if (w < 0) {
        if (number(t.p, t.n, &v) != t.n || v < 1 || v > 1000) return false;
        w = (int)(v / 10);
    } else w = w == 0 ? 40 : w == 1 ? 70 : w + 100; // 102, 103: relative
    add(k, P_WEIGHT)->kw = (u8)w;
    return true;
}
static bool font_size(Sink *k, Tok t) {
    static const float px[] = {9, 10, 13, 16, 18, 24, 32, 48};
    int w = pick(t, "xx-small|x-small|small|medium|large|x-large|xx-large|xxx-large|smaller|larger");
    if (w >= 8) add(k, P_SIZE)->u.len = (Len){.kind = L_LEN, .em = w == 8 ? 1 / 1.2f : 1.2f};
    else if (w >= 0) { Decl *d = add(k, P_SIZE); d->kw = 1; d->u.len = (Len){.kind = L_LEN, .px = px[w]}; }
    else return add_len(k, P_SIZE, t);
    return true;
}
static bool line_height(Sink *k, Tok t) {
    if (is(t, "normal")) return add_kw(k, P_LINE, LH_NORMAL);
    Len l = len_tok(t);
    if (l.kind != L_LEN && l.kind != L_NUM) return false;
    if (l.num < 0 || l.px < 0) return false;
    Decl *d = add(k, P_LINE);
    d->kw = l.kind == L_NUM ? LH_FACTOR : LH_PX;
    d->u.len = l;
    return true;
}
static void font(Sink *k, const char *v, int n) {
    Tok t[24];
    int nt = split(v, n, 0, t, 24), i = 0;
    add(k, P_WEIGHT)->kw = 40;
    add(k, P_ITALIC)->kw = 0;
    add(k, P_LINE)->kw = LH_NORMAL;
    for (; i < nt; i++) {
        if (is(t[i], "italic") || is(t[i], "oblique")) add(k, P_ITALIC)->kw = 1;
        else if (is(t[i], "normal") || is(t[i], "small-caps")) {}
        else if (!weight(k, t[i])) break;
    }
    if (i >= nt) return;
    const char *sl = memchr(t[i].p, '/', (size_t)t[i].n);
    Tok size = {t[i].p, sl ? (int)(sl - t[i].p) : t[i].n};
    if (!font_size(k, size)) return;
    if (sl) {
        Tok l = {sl + 1, t[i].n - size.n - 1};
        if (!l.n && i + 1 < nt) l = t[++i];
        line_height(k, l);
    } else if (i + 1 < nt && t[i + 1].p[0] == '/') {
        i++;
        Tok l = {t[i].p + 1, t[i].n - 1};
        if (!l.n && i + 1 < nt) l = t[++i];
        line_height(k, l);
    }
    if (i + 1 < nt) {
        const char *f = t[i + 1].p;
        int fam = family_of(f, (size_t)(v + n - f));
        if (fam >= 0) add(k, P_FAMILY)->kw = (u8)fam;
    }
}
static int list_type(Tok t) {
    static const char *names = "none|disc|circle|square|decimal|lower-alpha|upper-alpha|lower-roman|upper-roman|decimal-leading-zero|"
                               "lower-greek|lower-latin|upper-latin";
    int w = pick(t, names);
    return w == 11 ? LS_LOWER_ALPHA : w == 12 ? LS_UPPER_ALPHA : w;
}
static bool shadow(Sink *k, const char *v, int n) {
    Tok layer[4], t[8];
    int nl = split(v, n, ',', layer, 4);
    if (nl == 1 && is(layer[0], "none")) { add(k, P_SHADOW)->kw = 0; return true; }
    for (int l = 0; l < nl; l++) {
        int nt = split(layer[l].p, layer[l].n, 0, t, 8), m = 0;
        Shadow s = {.c = 0x40000000};
        float num[4] = {0};
        bool in = false;
        for (int i = 0; i < nt; i++) {
            Len a = len_tok(t[i]);
            if (a.kind == L_LEN || a.kind == L_NUM) { if (m < 4) num[m++] = a.px + (a.em + a.rem) * 16; }
            else if (is(t[i], "inset")) in = true;
            else color_tok(t[i], &s.c);
        }
        if (in || m < 2 || !(s.c >> 24)) continue;
        s.x = num[0]; s.y = num[1]; s.blur = CLAMP(num[2], 0, 200); s.spread = CLAMP(num[3], -100, 100);
        Decl *d = add(k, P_SHADOW);
        d->kw = 1;
        d->u.sh = s;
        return true;
    }
    return false;
}
static int align_kw(Tok t) {
    static const char *list = "flex-start|start|left|normal|center|flex-end|end|right|space-between|space-around|space-evenly|stretch|baseline|auto|safe";
    static const u8 map[] = {FX_START, FX_START, FX_START, FX_AUTO, FX_CENTER, FX_END, FX_END, FX_END, FX_BETWEEN, FX_AROUND, FX_EVENLY,
                             FX_STRETCH, FX_BASELINE, FX_AUTO, FX_AUTO};
    int w = pick(t, list);
    return w < 0 ? -1 : map[w];
}

bool decl_parse(Arena *mem, const char *name, const char *v, size_t len, bool important, Decls *out) {
    Tok all = trim((Tok){v, (int)MIN(len, 65536)}), t[8];
    int id = prop_find(name), before = out->n;
    if (id == P_NONE || !all.n) return false;
    Sink sink = {mem, out, important}, *k = &sink;
    int mode = pick(all, "inherit|initial|unset|revert|revert-layer");
    if (mode >= 0) {
        u8 m = mode == 0 ? V_INHERIT : mode == 1 ? V_INITIAL : V_UNSET;
        int from = id, to = id;
        if (id == S_MARGIN) from = P_MARGIN_T, to = P_MARGIN_L;
        else if (id == S_PADDING) from = P_PAD_T, to = P_PAD_L;
        else if (id == S_BORDER) from = P_BW_T, to = P_BC_L;
        else if (id == S_BACKGROUND) from = P_BG, to = P_BG_IMAGE;
        else if (id == S_FONT) from = P_SIZE, to = P_LINE;
        else if (id == S_RADIUS) from = P_RADIUS_TL, to = P_RADIUS_BL;
        else if (id >= P_COUNT) return false;
        for (int p = from; p <= to; p++) add(k, p)->mode = m;
        return true;
    }
    switch (id) {
    case P_COLOR: case P_DECO_COLOR: return add_color(k, id, all);
    case P_BG: return add_color(k, id, all);
    case P_BC_T: case P_BC_R: case P_BC_B: case P_BC_L: return add_color(k, id, all);
    case P_SIZE: return font_size(k, all);
    case P_FAMILY: return add_kw(k, id, family_of(all.p, (size_t)all.n));
    case P_WEIGHT: return weight(k, all);
    case P_ITALIC: { int w = pick(all, "normal|italic|oblique"); return add_kw(k, id, w > 0 ? 1 : w); }
    case P_LINE: return line_height(k, all);
    case P_TRACK: case P_WORD: if (is(all, "normal")) { add(k, id)->u.len.kind = L_LEN; return true; } return add_len(k, id, all);
    case P_ALIGN: {
        static const u8 map[] = {AL_START, AL_LEFT, AL_CENTER, AL_RIGHT, AL_JUSTIFY, AL_END, AL_WK_LEFT, AL_WK_CENTER, AL_WK_RIGHT};
        int w = pick(all, "start|left|center|right|justify|end|-webkit-left|-webkit-center|-webkit-right");
        return add_kw(k, id, w < 0 ? w : map[w]);
    }
    case P_TRANSFORM: return add_kw(k, id, pick(all, "none|uppercase|lowercase|capitalize"));
    case P_WS: { int w = pick(all, "normal|nowrap|pre|pre-wrap|pre-line|break-spaces"); return add_kw(k, id, w == 5 ? WS_PRE_WRAP : w); }
    case P_WBREAK: {
        static const u8 map[] = {WB_NORMAL, WB_BREAK_ALL, WB_KEEP_ALL, WB_ANYWHERE, WB_NORMAL};
        int w = pick(all, "normal|break-all|keep-all|anywhere|break-word");
        return add_kw(k, id, w < 0 ? w : map[w]);
    }
    case P_DIR: return add_kw(k, id, pick(all, "ltr|rtl"));
    case P_LIST: return add_kw(k, id, list_type(all));
    case P_LIST_POS: return add_kw(k, id, pick(all, "outside|inside"));
    case P_VISIBILITY: { int w = pick(all, "visible|hidden|collapse"); return add_kw(k, id, w > 0 ? 1 : w); }
    case P_COLLAPSE: return add_kw(k, id, pick(all, "separate|collapse"));
    case P_TABULAR: return add_kw(k, id, find_ci(all.p, all.p + all.n, "tabular-nums") != NULL);
    case P_GRID: { // how many; their widths are taken to be the same
        int n = split(all.p, all.n, 0, t, 8), cols = 0;
        for (int i = 0; i < n; i++) {
            if (!starts(t[i], "repeat(")) { cols += *t[i].p != '['; continue; }
            int times = atoi(t[i].p + 7);
            if (times < 1) return false; // as many as fit: under each other is right too
            const char *in = memchr(t[i].p, ',', (size_t)t[i].n);
            Tok inner[8];
            cols += times * (in ? MAX(split(in + 1, (int)(t[i].p + t[i].n - 1 - in - 1), 0, inner, 8), 1) : 1);
        }
        return cols > 0 && cols <= 12 && add_kw(k, id, cols);
    }
    case P_SPAN: { // "1 / -1", "span 2", "1 / 3"
        const char *slash = memchr(all.p, '/', (size_t)all.n), *span = find_ci(all.p, all.p + all.n, "span ");
        int a = atoi(all.p), b = slash ? atoi(slash + 1) : 0;
        return add_kw(k, id, span ? CLAMP(atoi(span + 5), 1, 12) : b < 0 ? 255 : b > a && a > 0 ? MIN(b - a, 12) : 1);
    }
    case P_CUT: { // clip:rect(top, right, bottom, left) and clip-path:inset(50%), as far as nothing is left
        const char *open = memchr(all.p, '(', (size_t)all.n);
        bool none = false;
        if (open && starts(all, "rect(")) {
            float edge[4] = {0, 1e9f, 1e9f, 0};
            const char *q = open + 1, *end = all.p + all.n;
            for (int i = 0; i < 4 && q < end; i++) {
                while (q < end && (space(*q) || *q == ',')) q++;
                if (q < end && (*q == '-' || *q == '.' || (*q >= '0' && *q <= '9'))) edge[i] = strtof(q, NULL);
                while (q < end && !space(*q) && *q != ',') q++;
            }
            none = edge[2] - edge[0] <= 1 || edge[1] - edge[3] <= 1;
        } else if (open) none = starts(all, "inset(") ? strtof(open + 1, NULL) >= 50 && memchr(all.p, '%', (size_t)all.n) : starts(all, "circle(") && strtof(open + 1, NULL) <= 0;
        return add_kw(k, id, none);
    }
    case P_EMPTY: return add_kw(k, id, pick(all, "show|hide"));
    case P_DISPLAY: {
        static const char *list = "inline|none|block|inline-block|list-item|table|inline-table|table-row|table-row-group|table-header-group|"
                                  "table-footer-group|table-cell|table-caption|table-column|table-column-group|flex|inline-flex|contents|grid|"
                                  "inline-grid|flow-root|-webkit-box|-webkit-flex|-ms-flexbox|-webkit-inline-box";
        static const u8 map[] = {DISP_BLOCK, DISP_INLINE_BLOCK, DISP_BLOCK, DISP_BLOCK, DISP_FLEX, DISP_FLEX, DISP_INLINE_BLOCK};
        int w = pick(all, list);
        if (!add_kw(k, id, w < 18 ? w : map[w - 18])) return false;
        if (w == 18) k->out->v[k->out->n - 1].kw2 = 1;
        return true;
    }
    case P_FLOAT: return add_kw(k, id, pick(all, "none|left|right"));
    case P_CLEAR: return add_kw(k, id, pick(all, "none|left|right|both"));
    case P_POSITION: { int w = pick(all, "static|relative|absolute|fixed|sticky|-webkit-sticky"); return add_kw(k, id, w >= 3 ? POS_STATIC : w); }
    case P_VALIGN: {
        int w = pick(all, "baseline|top|middle|bottom|sub|super|text-top|text-bottom");
        if (w >= 0) return add_kw(k, id, w);
        if (!add_len(k, id, all)) return false;
        out->v[out->n - 1].kw = VA_LEN;
        return true;
    }
    case P_OVERFLOW: {
        if (split(all.p, all.n, 0, t, 2) < 1) return false;
        int w = pick(t[0], "visible|hidden|clip|auto|scroll");
        return add_kw(k, id, w > 0 ? 1 : w);
    }
    case P_BOX: return add_kw(k, id, pick(all, "content-box|border-box"));
    case P_TABLE_LAYOUT: return add_kw(k, id, pick(all, "auto|fixed"));
    case P_DECO: {
        int n = split(all.p, all.n, 0, t, 8), bits = -1;
        for (int i = 0; i < n; i++) {
            int w = pick(t[i], "none|underline|overline|line-through");
            if (w >= 0) bits = (bits < 0 ? 0 : bits) | (w == 1 ? DECO_UNDER : w == 2 ? DECO_OVER : w == 3 ? DECO_STRIKE : 0);
            else add_color(k, P_DECO_COLOR, t[i]);
        }
        return add_kw(k, id, bits);
    }
    case P_OPACITY: case P_GROW: case P_SHRINK: case P_ORDER: {
        Len l = len_tok(all);
        if (l.kind == L_LEN && id == P_OPACITY && l.pct != 0) l.num = l.pct / 100, l.kind = L_NUM;
        if (l.kind != L_NUM) return false;
        add(k, id)->u.len = l;
        return true;
    }
    case P_MAX_W: case P_MAX_H: case P_WIDTH: case P_HEIGHT: case P_MIN_W: case P_MIN_H: case P_BASIS:
        if (pick(all, "none|max-content|min-content|fit-content|content|-webkit-fill-available|-moz-available|stretch|intrinsic") >= 0) {
            add(k, id)->u.len.kind = L_AUTO;
            return true;
        }
        return add_len(k, id, all);
    case P_BW_T: case P_BW_R: case P_BW_B: case P_BW_L: return border_width(k, id, all);
    case P_BS_T: case P_BS_R: case P_BS_B: case P_BS_L: return add_kw(k, id, border_style(all));
    case P_BG_IMAGE: { int n = split(all.p, all.n, ',', t, 1); return n && bg_picture(k, t[0]); }
    case P_BG_SIZE: { int n = split(all.p, all.n, 0, t, 2); background_size(k, t, n); return true; }
    case P_BG_REPEAT: { int n = split(all.p, all.n, 0, t, 2); return n && add_kw(k, id, pick(t[0], repeats)); }
    case P_BG_POS: { int n = split(all.p, all.n, 0, t, 4); background_position(k, t, n); return true; }
    case P_SHADOW: return shadow(k, all.p, all.n);
    case P_SPACING: {
        int n = split(all.p, all.n, 0, t, 2);
        Len a = n ? len_tok(t[0]) : (Len){0}, b = n > 1 ? len_tok(t[1]) : a;
        if (a.kind < L_LEN || b.kind < L_LEN) return false;
        Decl *d = add(k, id);
        d->pair = arena_alloc(mem, 2 * sizeof *d->pair);
        d->pair[0].px = a.px + a.num + a.em * 16;
        d->pair[1].px = b.px + b.num + b.em * 16;
        return true;
    }
    case P_FDIR: return add_kw(k, id, pick(all, "row|row-reverse|column|column-reverse"));
    case P_FWRAP: return add_kw(k, id, pick(all, "nowrap|wrap|wrap-reverse"));
    case P_JUSTIFY: case P_ITEMS: case P_SELF: return add_kw(k, id, align_kw(all));
    case S_MARGIN: case S_PADDING: case S_INSET: case S_BWIDTH: case S_BSTYLE: case S_BCOLOR: {
        int n = split(all.p, all.n, 0, t, 4);
        if (!n) return false;
        int base = id == S_MARGIN ? P_MARGIN_T : id == S_PADDING ? P_PAD_T : id == S_INSET ? P_INSET_T : id == S_BWIDTH ? P_BW_T : id == S_BSTYLE ? P_BS_T : P_BC_T;
        for (int i = 0; i < 4; i++) {
            Tok x = t[i < n ? i : i == 3 && n > 1 ? 1 : 0];
            if (id == S_BSTYLE) add_kw(k, base + i, border_style(x));
            else if (id == S_BCOLOR) add_color(k, base + i, x);
            else if (id == S_BWIDTH) border_width(k, base + i, x);
            else add_len(k, base + i, x);
        }
        return out->n > before;
    }
    case S_BORDER: for (int i = 0; i < 4; i++) border_side(k, i, all.p, all.n); return true;
    case S_BORDER_T: case S_BORDER_R: case S_BORDER_B: case S_BORDER_L: border_side(k, id - S_BORDER_T, all.p, all.n); return true;
    case S_RADIUS: {
        const char *sl = memchr(all.p, '/', (size_t)all.n);
        int n = split(all.p, sl ? (int)(sl - all.p) : all.n, 0, t, 4);
        for (int i = 0; n && i < 4; i++) add_len(k, P_RADIUS_TL + i, t[i < n ? i : i == 3 && n > 1 ? 1 : 0]);
        return n > 0;
    }
    case S_BACKGROUND: background(k, all.p, all.n); return true;
    case S_FONT: font(k, all.p, all.n); return true;
    case S_LIST: {
        int n = split(all.p, all.n, 0, t, 4);
        for (int i = 0; i < n; i++) if (!add_kw(k, P_LIST_POS, pick(t[i], "outside|inside"))) add_kw(k, P_LIST, list_type(t[i]));
        return out->n > before;
    }
    case S_FLEX: {
        int n = split(all.p, all.n, 0, t, 3);
        float grow = 1, shrink = 1;
        Len basis = {.kind = L_LEN};
        if (n == 1 && is(t[0], "none")) grow = shrink = 0, basis.kind = L_AUTO;
        else if (n == 1 && is(t[0], "auto")) basis.kind = L_AUTO;
        else for (int i = 0, m = 0; i < n; i++) {
            Len l = len_tok(t[i]);
            if (l.kind == L_NUM && m < 2) { if (m++) shrink = l.num; else grow = l.num; }
            else if (l.kind != L_BAD) basis = l;
        }
        add(k, P_GROW)->u.len = (Len){.kind = L_NUM, .num = MAX(grow, 0)};
        add(k, P_SHRINK)->u.len = (Len){.kind = L_NUM, .num = MAX(shrink, 0)};
        add(k, P_BASIS)->u.len = basis;
        return true;
    }
    case S_FLOW: {
        int n = split(all.p, all.n, 0, t, 2);
        for (int i = 0; i < n; i++) if (!add_kw(k, P_FDIR, pick(t[i], "row|row-reverse|column|column-reverse"))) add_kw(k, P_FWRAP, pick(t[i], "nowrap|wrap|wrap-reverse"));
        return true;
    }
    case S_GAP: {
        int n = split(all.p, all.n, 0, t, 2);
        return n && add_len(k, P_GAP_Y, t[0]) && add_len(k, P_GAP_X, t[n - 1]);
    }
    case S_PLACE_CONTENT: case S_PLACE_ITEMS: {
        int n = split(all.p, all.n, 0, t, 2);
        return n && add_kw(k, id == S_PLACE_ITEMS ? P_ITEMS : P_JUSTIFY, align_kw(t[id == S_PLACE_ITEMS ? 0 : n - 1]));
    }
    default: return add_len(k, id, all);
    }
}

// ── Declaration blocks ──────────────────────────────────────────
bool decl_next(const char **sp, const char *end, const char **name, size_t *nn, const char **val, size_t *vn, bool *important) {
    const char *s = *sp;
    for (;;) {
        while (s < end && (space(*s) || *s == ';' || *s == '}')) s++;
        if (end - s >= 2 && s[0] == '/' && s[1] == '*') {
            s += 2;
            while (end - s >= 2 && !(s[0] == '*' && s[1] == '/')) s++;
            s = MIN(s + 2, end);
            continue;
        }
        if (s >= end) { *sp = s; return false; }
        const char *n0 = s;
        while (s < end && *s != ':' && *s != ';' && *s != '{') s++;
        const char *n1 = s;
        while (n1 > n0 && space(n1[-1])) n1--;
        bool ok = s < end && *s == ':';
        if (ok) s++;
        const char *v0 = s;
        int depth = 0;
        char q = 0;
        for (; s < end; s++) {
            if (q) { if (*s == q) q = 0; else if (*s == '\\' && s + 1 < end) s++; continue; }
            if (*s == '"' || *s == '\'') q = *s;
            else if (*s == '(' || *s == '{') depth++;
            else if (*s == ')' || *s == '}') depth -= depth > 0;
            else if (*s == ';' && !depth) break;
        }
        if (!ok) continue;
        const char *v1 = s;
        while (v0 < v1 && space(*v0)) v0++;
        while (v1 > v0 && space(v1[-1])) v1--;
        *important = false;
        const char *bang = NULL;
        for (const char *x = v1; x > v0 && v1 - x < 16;) if (*--x == '!') { bang = x; break; }
        if (bang) {
            const char *w = bang + 1;
            while (w < v1 && space(*w)) w++;
            *important = is((Tok){w, (int)(v1 - w)}, "important");
            v1 = bang;
            while (v1 > v0 && space(v1[-1])) v1--;
        }
        *name = n0; *nn = (size_t)(n1 - n0); *val = v0; *vn = (size_t)(v1 - v0);
        *sp = s;
        return true;
    }
}

static void substitute(const Vars *vars, const char *s, size_t n, Buf *out, int depth) { // var(--name, otherwise)
    const char *end = s + n;
    while (s < end && out->n < 4096) {
        const char *v = find_ci(s, end, "var(");
        if (!v || depth > 6) { if (depth <= 6) buf_add(out, s, (size_t)(end - s)); return; }
        buf_add(out, s, (size_t)(v - s));
        const char *a = v + 4, *e = a, *comma = NULL;
        int d = 1;
        for (; e < end; e++) {
            if (*e == '(') d++;
            else if (*e == ')' && !--d) break;
            else if (*e == ',' && d == 1 && !comma) comma = e;
        }
        Tok name = trim((Tok){a, (int)((comma ? comma : e) - a)});
        const char *val = NULL;
        for (int i = vars ? vars->n - 1 : -1; i >= 0 && !val; i--)
            if ((int)strlen(vars->v[i].name) == name.n && !memcmp(vars->v[i].name, name.p, (size_t)name.n)) val = vars->v[i].val;
        if (val) substitute(vars, val, strlen(val), out, depth + 1);
        else if (comma) substitute(vars, comma + 1, (size_t)(e - comma - 1), out, depth + 1);
        s = e < end ? e + 1 : end;
    }
}

void decls_parse(Arena *mem, const Vars *vars, const char *s, size_t n, Decls *out) {
    const char *end = s + n, *name, *val;
    size_t nn, vn;
    bool imp;
    while (decl_next(&s, end, &name, &nn, &val, &vn, &imp)) {
        char lower[40];
        if (nn >= sizeof lower || !nn || out->n > 4000) continue;
        for (size_t i = 0; i < nn; i++) lower[i] = low(name[i]);
        lower[nn] = 0;
        if (lower[0] == '-' && lower[1] == '-') continue;
        const char *plain = str_starts(lower, "-webkit-") ? lower + 8 : lower;
        if (plain != lower && !str_starts(plain, "border-radius") && !str_starts(plain, "box-s") && !str_starts(plain, "flex")) continue;
        if (find_ci(val, val + vn, "var(")) {
            Buf b = {0};
            substitute(vars, val, vn, &b, 0);
            if (b.n) { char *copy = arena_strndup(mem, b.p, b.n); decl_parse(mem, plain, copy, b.n, imp, out); }
            buf_free(&b);
        } else decl_parse(mem, plain, val, vn, imp, out);
    }
}
