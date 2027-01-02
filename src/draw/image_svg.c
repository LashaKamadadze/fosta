// SVG for logos and mail: shapes, paths, text, gradients, patterns, clips, masks,
// opacity, style sheets. Nothing in it can run or load anything.
#include "draw/image_font.h"
#include "draw/image_priv.h"
#include <math.h>

// ── XML, as far as pictures need it ─────────────────────────────
typedef struct Attr Attr;
struct Attr { const char *name, *value; Attr *next; };
typedef struct Node Node;
struct Node { const char *tag, *text; Attr *attrs; Node *parent, *child, *last, *next; }; // tag NULL: text
typedef struct { const char *sel, *body; int weight, sel_n, body_n; } Rule;
typedef struct {
    Arena mem;
    Node *root;
    Vec(Node *) ids; // every element that has one
    int *named, named_n; u32 named_cap; // where in ids a name stands, plus 1: see by_id. For so many of them, in so many places
    Vec(Rule) rules;
    double vw, vh;   // for percentages
    int budget;      // elements still allowed to be drawn: <use> can multiply them
    i64 pixels;      // and pixels of layers
    bool first_only; // the outermost element is all that is wanted
} Svg;
static bool spent(Svg *g) { return g->budget-- < 0 || !work(200); } // a few kilobytes can ask for hours of painting

static bool space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f'; }
static const char *attr(const Node *n, const char *name) {
    for (const Attr *a = n ? n->attrs : NULL; a; a = a->next) if (!strcmp(a->name, name)) return a->value;
    return NULL;
}
static char *unescaped(Arena *mem, const char *s, size_t n) {
    static const struct { const char *name; char c; } known[] = {{"amp;", '&'}, {"lt;", '<'}, {"gt;", '>'}, {"quot;", '"'}, {"apos;", '\''}};
    char *o = arena_alloc(mem, n + 1), *w = o;
    for (size_t i = 0; i < n;) {
        if (s[i] != '&') { *w++ = s[i++]; continue; }
        i++;
        if (i + 1 < n && s[i] == '#') {
            u32 cp = 0;
            bool hex = s[i + 1] == 'x';
            size_t k = i + 1 + hex;
            for (; k < n && s[k] != ';' && k < i + 10; k++) cp = cp * (hex ? 16 : 10) + (u32)(s[k] <= '9' ? s[k] - '0' : (s[k] | 32) - 'a' + 10);
            if (k < n && s[k] == ';' && cp > 127) { w += utf8_put(w, cp); i = k + 1; continue; } // shorter than its escape
            if (k < n && s[k] == ';') { *w++ = (char)cp; i = k + 1; continue; }
        }
        bool found = false;
        for (int k = 0; k < COUNT(known) && !found; k++) {
            size_t l = strlen(known[k].name);
            if (n - i >= l && !memcmp(s + i, known[k].name, l)) { *w++ = known[k].c; i += l; found = true; }
        }
        if (!found) *w++ = '&';
    }
    *w = 0;
    return o;
}
static const char *local_name(Arena *mem, const char *s, size_t n) { // without its prefix
    for (size_t i = 0; i < n; i++) if (s[i] == ':') { s += i + 1; n -= i + 1; break; }
    return arena_strndup(mem, s, n);
}
static void add_child(Node *up, Node *n) {
    n->parent = up;
    if (up->last) up->last->next = n;
    else up->child = n;
    up->last = n;
}
static void parse_xml(Svg *g, const char *s, size_t n) {
    const char *end = s + n;
    Node *top = arena_alloc(&g->mem, sizeof *top), *at = top;
    int depth = 0, count = 0;
    while (s < end && count < 200000) {
        const char *lt = memchr(s, '<', (size_t)(end - s));
        if (!lt) lt = end;
        if (lt > s && at != top) {
            Node *t = arena_alloc(&g->mem, sizeof *t);
            t->text = unescaped(&g->mem, s, (size_t)(lt - s));
            add_child(at, t);
            count++;
        }
        if (lt >= end) break;
        s = lt + 1;
        size_t left = (size_t)(end - s);
        if (left > 3 && !memcmp(s, "!--", 3)) { const char *e = memmem(s, left, "-->", 3); if (!e) break; s = e + 3; continue; }
        if (left > 8 && !memcmp(s, "![CDATA[", 8)) {
            const char *e = memmem(s, left, "]]>", 3);
            if (!e) e = end;
            Node *t = arena_alloc(&g->mem, sizeof *t);
            t->text = arena_strndup(&g->mem, s + 8, (size_t)(e - s - 8));
            add_child(at, t);
            s = MIN(e + 3, end);
            continue;
        }
        if (left && (*s == '!' || *s == '?')) { // a document type may hold declarations in brackets
            int nest = 0;
            for (; s < end && (*s != '>' || nest); s++) nest += (*s == '[') - (*s == ']');
            s += s < end;
            continue;
        }
        if (left && *s == '/') {
            const char *e = memchr(s, '>', left);
            if (at != top) at = at->parent, depth--;
            if (!e) break;
            s = e + 1;
            continue;
        }
        const char *w = s;
        while (s < end && !space(*s) && *s != '>' && *s != '/') s++;
        Node *e = arena_alloc(&g->mem, sizeof *e);
        e->tag = local_name(&g->mem, w, (size_t)(s - w));
        count++;
        for (int attrs = 0; s < end && attrs < 500; attrs++) {
            while (s < end && (space(*s) || *s == '/')) s++;
            if (s >= end || *s == '>') break;
            w = s;
            while (s < end && *s != '=' && *s != '>' && !space(*s) && *s != '/') s++;
            size_t wn = (size_t)(s - w);
            while (s < end && space(*s)) s++;
            if (s >= end || *s != '=') continue;
            s++;
            while (s < end && space(*s)) s++;
            if (s >= end || (*s != '"' && *s != '\'')) break;
            const char *v = s + 1, *q = memchr(v, *s, (size_t)(end - v));
            if (!q) { s = end; break; }
            Attr *a = arena_alloc(&g->mem, sizeof *a);
            a->name = local_name(&g->mem, w, wn);
            a->value = unescaped(&g->mem, v, (size_t)(q - v));
            if (!(wn == 9 && !memcmp(w, "xml:space", 9)) || !attr(e, a->name)) { a->next = e->attrs; e->attrs = a; }
            if (!strcmp(a->name, "id")) vec_push(&g->ids, e);
            s = q + 1;
        }
        while (s < end && *s != '>') s++;
        if (g->first_only && !strcmp(e->tag, "svg")) { g->root = s < end ? e : NULL; return; } // cut off in the middle it may miss what matters
        bool closed = s > lt && s[-1] == '/';
        s += s < end;
        add_child(at, e);
        if (!g->root && !strcmp(e->tag, "svg")) g->root = e;
        if (!closed && depth < 200) at = e, depth++;
    }
}
static u32 id_place(const Svg *g, const char *s, size_t n) { return (u32)hash_bytes(s, n, (u64)(uintptr_t)g) & (g->named_cap - 1); } // where g lies is different each time: nobody can write names that all fall together
static bool is_named(const Svg *g, u32 at, const char *s, size_t n) { const char *id = attr(g->ids.v[g->named[at] - 1], "id"); return strlen(id) == n && !memcmp(id, s, n); }
static Node *by_id(Svg *g, const char *s, size_t n) {
    if (!work(40)) return NULL;
    if (g->named_n != g->ids.n) { // by a table: 20,000 elements that each ask for one of 20,000 names took seconds
        for (g->named_cap = 16; g->named_cap < (u32)g->ids.n * 2; g->named_cap *= 2) {}
        g->named = arena_alloc(&g->mem, g->named_cap * sizeof *g->named);
        g->named_n = g->ids.n;
        for (int i = 0; i < g->ids.n; i++) {
            const char *id = attr(g->ids.v[i], "id");
            const size_t len = strlen(id);
            u32 at = id_place(g, id, len);
            while (g->named[at] && !is_named(g, at, id, len)) { if (!work(20)) return NULL; at = (at + 1) & (g->named_cap - 1); }
            if (!g->named[at]) g->named[at] = i + 1; // of several with one name the first counts
        }
    }
    for (u32 at = id_place(g, s, n); g->named && g->named[at]; at = (at + 1) & (g->named_cap - 1)) {
        if (is_named(g, at, s, n)) return g->ids.v[g->named[at] - 1];
        if (!work(20)) return NULL;
    }
    return NULL;
}
static Node *by_ref(Svg *g, const char *s) { // "#id" or "url(#id)"
    if (!s) return NULL;
    while (space(*s)) s++;
    if (str_istarts(s, "url(")) s += 4;
    while (space(*s) || *s == '"' || *s == '\'') s++;
    return *s == '#' ? by_id(g, s + 1, strcspn(s + 1, ")\"' ")) : NULL;
}
static Node *by_href(Svg *g, const Node *n) { return by_ref(g, attr(n, "href")); }

// ── Values ──────────────────────────────────────────────────────
static bool number(const char **s, double *v) {
    const char *p = *s;
    while (space(*p) || *p == ',') p++;
    const char *b = p;
    if (*p == '+' || *p == '-') p++;
    double m = 0, k = 1;
    int digits = 0, ex = 0;
    for (; *p >= '0' && *p <= '9'; p++, digits++) m = m * 10 + (*p - '0');
    if (*p == '.') for (p++; *p >= '0' && *p <= '9'; p++, digits++) m = m * 10 + (*p - '0'), k *= 10;
    if (!digits) return false;
    if ((*p | 32) == 'e' && ((p[1] >= '0' && p[1] <= '9') || ((p[1] == '-' || p[1] == '+') && p[2] >= '0' && p[2] <= '9'))) {
        bool neg = *++p == '-';
        if (*p == '-' || *p == '+') p++;
        for (; *p >= '0' && *p <= '9'; p++) ex = MIN(ex * 10 + (*p - '0'), 400);
        if (neg) ex = -ex;
    }
    m = m / k * (ex ? pow(10, ex) : 1);
    *v = *b == '-' ? -m : m;
    if (!isfinite(*v)) *v = 0;
    *s = p;
    return true;
}
static double length(const char *s, double whole, double em, double other) { // `other` when it is not a length
    double v;
    if (!s || !number(&s, &v)) return other;
    static const struct { const char *unit; double k; } units[] = {{"px", 1}, {"pt", 4.0 / 3}, {"pc", 16}, {"mm", 96 / 25.4}, {"cm", 96 / 2.54}, {"in", 96}};
    for (int i = 0; i < COUNT(units); i++) if (str_istarts(s, units[i].unit)) return v * units[i].k;
    if (str_istarts(s, "rem")) return v * 16;
    if (str_istarts(s, "em")) return v * em;
    if (str_istarts(s, "ex")) return v * em / 2;
    if (*s == '%') return v * whole / 100;
    return v;
}
static double share(const char *s, double other) { // 0.5 or 50%
    double v;
    if (!s || !number(&s, &v)) return other;
    return CLAMP(*s == '%' ? v / 100 : v, 0, 1);
}
static const char COLORS[] =
    "aliceblue F0F8FF antiquewhite FAEBD7 aqua 00FFFF aquamarine 7FFFD4 azure F0FFFF beige F5F5DC bisque FFE4C4 black 000000 "
    "blanchedalmond FFEBCD blue 0000FF blueviolet 8A2BE2 brown A52A2A burlywood DEB887 cadetblue 5F9EA0 chartreuse 7FFF00 chocolate D2691E "
    "coral FF7F50 cornflowerblue 6495ED cornsilk FFF8DC crimson DC143C cyan 00FFFF darkblue 00008B darkcyan 008B8B darkgoldenrod B8860B "
    "darkgray A9A9A9 darkgreen 006400 darkgrey A9A9A9 darkkhaki BDB76B darkmagenta 8B008B darkolivegreen 556B2F darkorange FF8C00 "
    "darkorchid 9932CC darkred 8B0000 darksalmon E9967A darkseagreen 8FBC8F darkslateblue 483D8B darkslategray 2F4F4F darkslategrey 2F4F4F "
    "darkturquoise 00CED1 darkviolet 9400D3 deeppink FF1493 deepskyblue 00BFFF dimgray 696969 dimgrey 696969 dodgerblue 1E90FF "
    "firebrick B22222 floralwhite FFFAF0 forestgreen 228B22 fuchsia FF00FF gainsboro DCDCDC ghostwhite F8F8FF gold FFD700 goldenrod DAA520 "
    "gray 808080 green 008000 greenyellow ADFF2F grey 808080 honeydew F0FFF0 hotpink FF69B4 indianred CD5C5C indigo 4B0082 ivory FFFFF0 "
    "khaki F0E68C lavender E6E6FA lavenderblush FFF0F5 lawngreen 7CFC00 lemonchiffon FFFACD lightblue ADD8E6 lightcoral F08080 "
    "lightcyan E0FFFF lightgoldenrodyellow FAFAD2 lightgray D3D3D3 lightgreen 90EE90 lightgrey D3D3D3 lightpink FFB6C1 lightsalmon FFA07A "
    "lightseagreen 20B2AA lightskyblue 87CEFA lightslategray 778899 lightslategrey 778899 lightsteelblue B0C4DE lightyellow FFFFE0 "
    "lime 00FF00 limegreen 32CD32 linen FAF0E6 magenta FF00FF maroon 800000 mediumaquamarine 66CDAA mediumblue 0000CD mediumorchid BA55D3 "
    "mediumpurple 9370DB mediumseagreen 3CB371 mediumslateblue 7B68EE mediumspringgreen 00FA9A mediumturquoise 48D1CC "
    "mediumvioletred C71585 midnightblue 191970 mintcream F5FFFA mistyrose FFE4E1 moccasin FFE4B5 navajowhite FFDEAD navy 000080 "
    "oldlace FDF5E6 olive 808000 olivedrab 6B8E23 orange FFA500 orangered FF4500 orchid DA70D6 palegoldenrod EEE8AA palegreen 98FB98 "
    "paleturquoise AFEEEE palevioletred DB7093 papayawhip FFEFD5 peachpuff FFDAB9 peru CD853F pink FFC0CB plum DDA0DD powderblue B0E0E6 "
    "purple 800080 rebeccapurple 663399 red FF0000 rosybrown BC8F8F royalblue 4169E1 saddlebrown 8B4513 salmon FA8072 sandybrown F4A460 "
    "seagreen 2E8B57 seashell FFF5EE sienna A0522D silver C0C0C0 skyblue 87CEEB slateblue 6A5ACD slategray 708090 slategrey 708090 "
    "snow FFFAFA springgreen 00FF7F steelblue 4682B4 tan D2B48C teal 008080 thistle D8BFD8 tomato FF6347 turquoise 40E0D0 violet EE82EE "
    "wheat F5DEB3 white FFFFFF whitesmoke F5F5F5 yellow FFFF00 yellowgreen 9ACD32";
static bool color(const char *s, u32 *out) {
    while (space(*s)) s++;
    if (*s == '#') {
        u32 v = 0;
        int n = 0;
        for (s++; n < 9; s++, n++) {
            int c = *s >= '0' && *s <= '9' ? *s - '0' : (*s | 32) >= 'a' && (*s | 32) <= 'f' ? (*s | 32) - 'a' + 10 : -1;
            if (c < 0) break;
            v = v << 4 | (u32)c;
        }
        if (n == 3) v = v << 4 | 15, n = 4;
        if (n == 4) { v = (v & 15) * 17 | (v >> 4 & 15) * 17 << 8 | (v >> 8 & 15) * 17 << 16 | (v >> 12) * 17 << 24; n = 8; }
        if (n == 6) v = v << 8 | 255, n = 8;
        if (n != 8) return false;
        *out = v >> 8 | v << 24;
        return true;
    }
    bool hsl = str_istarts(s, "hsl");
    if (hsl || str_istarts(s, "rgb")) {
        double v[4] = {0, 0, 0, 1};
        if (!(s = strchr(s, '('))) return false;
        s++;
        for (int i = 0; i < 4; i++) {
            while (space(*s) || *s == '/') s++;
            if (!number(&s, &v[i])) break;
            bool pc = *s == '%';
            if (pc) s++;
            if (hsl) { if (i == 0) v[i] /= 360; else if (pc) v[i] /= 100; }
            else if (i < 3) v[i] /= pc ? 100 : 255;
            else if (pc) v[i] /= 100;
            while (*s && *s != ',' && !space(*s) && *s != ')' && *s != '/') s++;
        }
        if (hsl) {
            double h = v[0] - floor(v[0]), c = CLAMP(v[1], 0, 1), l = CLAMP(v[2], 0, 1), a = c * MIN(l, 1 - l);
            for (int i = 0; i < 3; i++) { double k = fmod((i == 0 ? 0 : i == 1 ? 8 : 4) + h * 12, 12); v[i] = l - a * CLAMP(MIN(k - 3, 9 - k), -1, 1); }
        }
        *out = (u32)(CLAMP(v[3], 0, 1) * 255 + .5) << 24;
        for (int i = 0; i < 3; i++) *out |= (u32)(CLAMP(v[i], 0, 1) * 255 + .5) << (16 - 8 * i);
        return true;
    }
    size_t n = strcspn(s, " \t\r\n;!");
    for (const char *c = COLORS; *c;) {
        const char *e = strchr(c, ' ');
        if ((size_t)(e - c) == n && !strncasecmp(c, s, n)) { *out = 0xFF000000u | (u32)strtoul(e + 1, NULL, 16); return true; }
        c = e + 7;
        if (*c) c++;
    }
    if (n == 11 && !strncasecmp(s, "transparent", n)) { *out = 0; return true; }
    return false;
}
static Mat transform(const char *s) {
    Mat m = MAT_ONE;
    while (s && *s) {
        while (space(*s) || *s == ',') s++;
        const char *name = s, *open = strchr(s, '(');
        if (!open) break;
        double v[6] = {0};
        int n = 0;
        s = open + 1;
        while (n < 6 && number(&s, &v[n])) { n++; while (*s && *s != ',' && *s != ')' && !space(*s) && !strchr("+-.0123456789", *s)) s++; }
        s = strchr(s, ')');
        s = s ? s + 1 : "";
        Mat t = MAT_ONE;
        double a = v[0] * M_PI / 180;
        if (!strncmp(name, "matrix", 6) && n == 6) t = (Mat){v[0], v[1], v[2], v[3], v[4], v[5]};
        else if (!strncmp(name, "translate", 9)) t.e = v[0], t.f = v[1];
        else if (!strncmp(name, "scale", 5)) t.a = v[0], t.d = n > 1 ? v[1] : v[0];
        else if (!strncmp(name, "rotate", 6)) {
            t = (Mat){cos(a), sin(a), -sin(a), cos(a), 0, 0};
            t = mat_mul(mat_mul((Mat){1, 0, 0, 1, -v[1], -v[2]}, t), (Mat){1, 0, 0, 1, v[1], v[2]});
        }
        else if (!strncmp(name, "skewX", 5)) t.c = tan(a);
        else if (!strncmp(name, "skewY", 5)) t.b = tan(a);
        m = mat_mul(t, m);
    }
    return m;
}

// ── Style ───────────────────────────────────────────────────────
typedef struct { enum { P_NONE, P_COLOR, P_CURRENT, P_REF } kind; u32 color; const char *ref; } Ink;
typedef struct {
    // Inherited
    Ink fill, stroke;
    u32 color;
    double fill_alpha, stroke_alpha, width, miter, dash[16], phase, font_size, spacing;
    int dashes, cap, join, weight, anchor;
    bool fill_even, clip_even, hidden, italic;
    const char *family;
    // The element's own
    double alpha;
    bool gone;
    Blend blend;
    const char *clip, *mask;
    u32 stop;
    double stop_alpha;
} Style;

static void set_ink(Ink *k, const char *v) {
    if (str_istarts(v, "url(")) {
        *k = (Ink){.kind = P_REF, .ref = v};
        const char *e = strchr(v, ')');
        while (e && space(*++e)) {}
        if (e && *e && color(e, &k->color)) k->color |= 1; // what to use when the reference is broken
    } else if (str_istarts(v, "none")) k->kind = P_NONE;
    else if (str_istarts(v, "currentcolor")) k->kind = P_CURRENT;
    else if (color(v, &k->color)) k->kind = P_COLOR;
}
static void set(Svg *g, Style *s, const char *k, const char *v) {
    double diag = sqrt((g->vw * g->vw + g->vh * g->vh) / 2);
    while (space(*v)) v++;
    if (str_istarts(v, "inherit")) return;
#define IS(x) !strcmp(k, x)
    if (IS("fill")) set_ink(&s->fill, v);
    else if (IS("stroke")) set_ink(&s->stroke, v);
    else if (IS("color")) color(v, &s->color);
    else if (IS("fill-opacity")) s->fill_alpha = share(v, s->fill_alpha);
    else if (IS("stroke-opacity")) s->stroke_alpha = share(v, s->stroke_alpha);
    else if (IS("opacity")) s->alpha = share(v, 1);
    else if (IS("fill-rule")) s->fill_even = str_istarts(v, "evenodd");
    else if (IS("clip-rule")) s->clip_even = str_istarts(v, "evenodd");
    else if (IS("stroke-width")) s->width = MAX(0, length(v, diag, s->font_size, s->width));
    else if (IS("stroke-miterlimit")) s->miter = length(v, 0, 0, 4);
    else if (IS("stroke-linecap")) s->cap = *v == 'r' ? CAP_ROUND : *v == 's' ? CAP_SQUARE : CAP_BUTT;
    else if (IS("stroke-linejoin")) s->join = *v == 'r' ? JOIN_ROUND : *v == 'b' ? JOIN_BEVEL : JOIN_MITER;
    else if (IS("stroke-dashoffset")) s->phase = length(v, diag, s->font_size, 0);
    else if (IS("stroke-dasharray")) {
        s->dashes = 0;
        for (double d; s->dashes < 8 && *v != 'n' && number(&v, &d); s->dash[s->dashes++] = MAX(0, d)) while (*v && *v != ',' && !space(*v)) v++;
        if (s->dashes & 1) { memcpy(s->dash + s->dashes, s->dash, (size_t)s->dashes * sizeof *s->dash); s->dashes *= 2; }
    }
    else if (IS("display")) s->gone = str_istarts(v, "none");
    else if (IS("visibility")) s->hidden = !str_istarts(v, "visible");
    else if (IS("clip-path")) s->clip = str_istarts(v, "none") ? NULL : v;
    else if (IS("mask")) s->mask = str_istarts(v, "none") ? NULL : v;
    else if (IS("stop-color")) { if (str_istarts(v, "currentcolor")) s->stop = s->color; else color(v, &s->stop); }
    else if (IS("stop-opacity")) s->stop_alpha = share(v, 1);
    else if (IS("font-family")) s->family = v;
    else if (IS("font-size")) s->font_size = CLAMP(length(v, s->font_size, s->font_size, s->font_size), 0, 1e5);
    else if (IS("font-style")) s->italic = *v == 'i' || *v == 'o';
    else if (IS("font-weight")) s->weight = str_istarts(v, "bold") ? 700 : str_istarts(v, "normal") ? 400 : (int)CLAMP(length(v, 0, 0, s->weight), 1, 1000);
    else if (IS("letter-spacing")) s->spacing = length(v, 0, s->font_size, 0);
    else if (IS("text-anchor")) s->anchor = *v == 'm' ? 1 : *v == 'e' ? 2 : 0;
    else if (IS("mix-blend-mode")) {
        static const char *const names[] = {"normal", "multiply", "screen", "overlay", "darken", "lighten", "color-dodge", "color-burn", "hard-light",
            "soft-light", "difference", "exclusion", "hue", "saturation", "color", "luminosity"};
        for (int i = 0; i < COUNT(names); i++) if (str_ieq(v, names[i])) s->blend = (Blend)i;
    }
#undef IS
}
static void declarations(Svg *g, Style *s, const char *p) {
    char k[40], v[1024];
    while (*p) {
        while (space(*p) || *p == ';') p++;
        size_t kn = strcspn(p, ":;}");
        if (p[kn] != ':') { p += kn; if (*p) p++; continue; }
        size_t vn = strcspn(p + kn + 1, ";}"), t = kn;
        const char *from = p + kn + 1;
        while (t && space(p[t - 1])) t--;
        if (t < sizeof k && vn < sizeof v) {
            snprintf(k, sizeof k, "%.*s", (int)t, p);
            snprintf(v, sizeof v, "%.*s", (int)vn, from);
            char *bang = strchr(v, '!');
            if (bang) *bang = 0;
            bool keep = strstr(v, "url(") || !strcmp(k, "font-family"); // these are looked at later
            set(g, s, k, keep ? arena_strndup(&g->mem, v, strlen(v)) : v);
        }
        p = from + vn;
        if (*p == '}') break;
    }
}
// ── Style sheets: names, classes, ids, and what they stand in ───
static bool has_class(const Node *n, const char *s, size_t len) {
    const char *c = attr(n, "class");
    if (c && !work((i64)strlen(c))) return false;
    while (c && *c) {
        while (space(*c)) c++;
        size_t k = strcspn(c, " \t\r\n");
        if (k == len && !memcmp(c, s, k)) return true;
        c += k;
    }
    return false;
}
static bool matches_one(const Node *n, const char *s, size_t len) {
    if (!work(20 + 2 * (i64)len)) return false;
    for (size_t i = 0; i < len;) {
        char kind = s[i];
        if (kind == '*') { i++; continue; }
        if (kind == '.' || kind == '#') i++;
        size_t k = i;
        while (k < len && s[k] != '.' && s[k] != '#') { if (s[k] == ':' || s[k] == '[') return false; k++; }
        if (k == i) return false;
        const char *id = kind == '#' ? attr(n, "id") : NULL;
        if (kind == '.' ? !has_class(n, s + i, k - i) : kind == '#' ? !id || strlen(id) != k - i || memcmp(id, s + i, k - i) : strlen(n->tag) != k - i || strncasecmp(n->tag, s + i, k - i)) return false;
        i = k;
    }
    return len > 0;
}
static bool matches(const Node *n, const char *s, size_t len) { // the last part is about n, those before it about what is around it
    while (len && space(s[len - 1])) len--;
    size_t from = len;
    while (from && !space(s[from - 1]) && s[from - 1] != '>') from--;
    if (!matches_one(n, s + from, len - from)) return false;
    size_t rest = from;
    bool direct = false;
    while (rest && (space(s[rest - 1]) || s[rest - 1] == '>')) direct |= s[--rest] == '>';
    if (!rest) return true;
    for (const Node *up = n->parent; up && up->tag && work(5); up = up->parent) {
        if (matches(up, s, rest)) return true;
        if (direct) return false;
    }
    return false;
}
static void read_rules(Svg *g, const Node *n) {
    for (const Node *c = n->child; c; c = c->next) {
        if (!c->tag) continue;
        if (strcmp(c->tag, "style")) { read_rules(g, c); continue; }
        for (const Node *t = c->child; t; t = t->next) for (const char *s = t->text; s && *s && g->rules.n < 5000;) {
            while (space(*s)) s++;
            if (!strncmp(s, "/*", 2)) { s = strstr(s, "*/"); if (s) s += 2; continue; }
            const char *open = strchr(s, '{'), *close = open ? strchr(open, '}') : NULL;
            if (!close) break;
            if (*s == '@') { s = str_starts(s, "@media") ? open + 1 : close + 1; continue; }
            for (const char *p = s; p < open;) { // one rule for each selector of a list
                size_t k = strcspn(p, ",{");
                int weight = 0;
                for (size_t i = 0; i < k; i++) weight += p[i] == '#' ? 100 : p[i] == '.' ? 10 : 0;
                Rule r = {arena_strndup(&g->mem, p, k), open + 1, weight, (int)k, (int)(close - open)};
                int at = g->rules.n;
                vec_push(&g->rules, r);
                for (; at > 0 && g->rules.v[at - 1].weight > weight; at--) g->rules.v[at] = g->rules.v[at - 1];
                g->rules.v[at] = r;
                p += k + 1;
            }
            s = close + 1;
        }
    }
}
static Style style_of(Svg *g, const Node *n, const Style *up) {
    Style s = *up;
    s.alpha = s.stop_alpha = 1;
    s.stop = 0xFF000000u;
    s.gone = false;
    s.blend = BL_NORMAL;
    s.clip = s.mask = NULL;
    const char *size = attr(n, "font-size"), *col = attr(n, "color");
    if (size) set(g, &s, "font-size", size);
    if (col) set(g, &s, "color", col);
    for (const Attr *a = n->attrs; a; a = a->next) if (strcmp(a->name, "font-size")) set(g, &s, a->name, a->value);
    for (int i = 0; i < g->rules.n; i++) {
        const Rule *r = &g->rules.v[i];
        if (matches(n, r->sel, (size_t)r->sel_n) && work(5 * (i64)r->body_n)) declarations(g, &s, r->body);
    }
    const char *own = attr(n, "style");
    if (own && work(5 * (i64)strlen(own))) declarations(g, &s, own);
    return s;
}

// ── Shapes ──────────────────────────────────────────────────────
static void path_data(const char *s, Path *p) {
    char op = 0, last = 0;
    double x = 0, y = 0, sx = 0, sy = 0, hx = 0, hy = 0, v[7]; // hx, hy: the handle a smooth curve goes on from
    while (work(60)) {
        while (space(*s) || *s == ',') s++;
        if (!*s) break;
        if ((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z')) op = *s++;
        else if (!op || (op | 32) == 'z') break;
        bool rel = op >= 'a';
        char k = (char)(op | 32);
        int need = k == 'z' ? 0 : k == 'h' || k == 'v' ? 1 : k == 'm' || k == 'l' || k == 't' ? 2 : k == 's' || k == 'q' ? 4 : k == 'c' ? 6 : k == 'a' ? 7 : -1;
        if (need < 0) break;
        for (int i = 0; i < need; i++) {
            if (k == 'a' && (i == 3 || i == 4)) { // flags may be written without anything between them
                while (space(*s) || *s == ',') s++;
                if (*s != '0' && *s != '1') return;
                v[i] = *s++ - '0';
            } else if (!number(&s, &v[i])) return;
        }
        double ox = rel ? x : 0, oy = rel ? y : 0;
        if (k == 'm') { path_move(p, x = sx = v[0] + ox, y = sy = v[1] + oy); op = rel ? 'l' : 'L'; }
        else if (k == 'l') path_line(p, x = v[0] + ox, y = v[1] + oy);
        else if (k == 'h') path_line(p, x = v[0] + ox, y);
        else if (k == 'v') path_line(p, x, y = v[0] + oy);
        else if (k == 'z') { path_close(p); x = sx; y = sy; }
        else if (k == 'a') { path_arc(p, v[0], v[1], v[2], v[3] != 0, v[4] != 0, v[5] + ox, v[6] + oy); x = v[5] + ox; y = v[6] + oy; }
        else if (k == 'c' || k == 's') {
            int o = k == 's' ? 0 : 2;
            double x1 = k == 'c' ? v[0] + ox : last == 'c' || last == 's' ? 2 * x - hx : x, y1 = k == 'c' ? v[1] + oy : last == 'c' || last == 's' ? 2 * y - hy : y;
            hx = v[o] + ox; hy = v[o + 1] + oy;
            x = v[o + 2] + ox; y = v[o + 3] + oy;
            path_curve(p, x1, y1, hx, hy, x, y);
        } else {
            int o = k == 't' ? 0 : 2;
            if (k == 'q') hx = v[0] + ox, hy = v[1] + oy;
            else { bool on = last == 'q' || last == 't'; hx = on ? 2 * x - hx : x; hy = on ? 2 * y - hy : y; }
            x = v[o] + ox; y = v[o + 1] + oy;
            path_quad(p, hx, hy, x, y);
        }
        last = k;
    }
}
static bool shape(Svg *g, const Node *n, const Style *s, Path *p) {
    double em = s->font_size, diag = sqrt((g->vw * g->vw + g->vh * g->vh) / 2);
#define X(name) length(attr(n, name), g->vw, em, 0)
#define Y(name) length(attr(n, name), g->vh, em, 0)
#define R(name, other) length(attr(n, name), diag, em, other)
    if (!strcmp(n->tag, "path")) { const char *d = attr(n, "d"); if (d) path_data(d, p); }
    else if (!strcmp(n->tag, "rect")) {
        double x = X("x"), y = Y("y"), w = X("width"), h = Y("height"), rx = length(attr(n, "rx"), g->vw, em, -1), ry = length(attr(n, "ry"), g->vh, em, -1);
        if (rx < 0) rx = ry;
        if (ry < 0) ry = rx;
        if (!(w > 0) || !(h > 0)) return true;
        rx = CLAMP(rx, 0, w / 2);
        ry = CLAMP(ry, 0, h / 2);
        if (!(rx > 0) || !(ry > 0)) { path_rect(p, x, y, w, h); return true; }
        path_move(p, x + rx, y);
        path_line(p, x + w - rx, y); path_arc(p, rx, ry, 0, false, true, x + w, y + ry);
        path_line(p, x + w, y + h - ry); path_arc(p, rx, ry, 0, false, true, x + w - rx, y + h);
        path_line(p, x + rx, y + h); path_arc(p, rx, ry, 0, false, true, x, y + h - ry);
        path_line(p, x, y + ry); path_arc(p, rx, ry, 0, false, true, x + rx, y);
        path_close(p);
    }
    else if (!strcmp(n->tag, "circle")) { double r = R("r", 0); if (r > 0) path_ellipse(p, X("cx"), Y("cy"), r, r); }
    else if (!strcmp(n->tag, "ellipse")) {
        double rx = length(attr(n, "rx"), g->vw, em, -1), ry = length(attr(n, "ry"), g->vh, em, -1);
        if (rx < 0) rx = ry;
        if (ry < 0) ry = rx;
        if (rx > 0 && ry > 0) path_ellipse(p, X("cx"), Y("cy"), rx, ry);
    }
    else if (!strcmp(n->tag, "line")) { path_move(p, X("x1"), Y("y1")); path_line(p, X("x2"), Y("y2")); }
    else if (!strcmp(n->tag, "polyline") || !strcmp(n->tag, "polygon")) {
        const char *q = attr(n, "points");
        double x, y;
        for (bool first = true; q && work(40) && number(&q, &x) && number(&q, &y); first = false) { if (first) path_move(p, x, y); else path_line(p, x, y); }
        if (n->tag[4] == 'g') path_close(p);
    }
    else return false;
    return true;
#undef X
#undef Y
#undef R
}

// ── Text ────────────────────────────────────────────────────────
typedef struct { Path path; Style style; } Span;
typedef struct { Svg *g; Vec(Span) spans; double x, y, chunk; int first, anchor; bool any, gap; } TextRun; // chunk: where it began; first: its first span
static const OFont *text_font(const Style *s) {
    Generic generic = GENERIC_SANS;
    const char *f = s->family ? s->family : "";
    char name[128];
    if (str_ifind(f, "mono") || str_ifind(f, "courier")) generic = GENERIC_MONO;
    else if ((str_ifind(f, "serif") && !str_ifind(f, "sans")) || str_ifind(f, "times") || str_ifind(f, "georgia")) generic = GENERIC_SERIF;
    while (space(*f) || *f == '"' || *f == '\'') f++;
    snprintf(name, sizeof name, "%.*s", (int)MIN(strcspn(f, ",\"'"), 127), f);
    if (str_starts(name, "sans") || str_starts(name, "serif") || str_starts(name, "mono") || str_starts(name, "system")) name[0] = 0;
    return ofont_system(name, generic, s->weight, s->italic);
}
static void end_chunk(TextRun *t) {
    double shift = t->anchor == 1 ? (t->chunk - t->x) / 2 : t->anchor == 2 ? t->chunk - t->x : 0;
    for (int i = t->first; i < t->spans.n; i++) for (int k = 0; k < t->spans.v[i].path.pn; k += 2) t->spans.v[i].path.pt[k] += (float)shift;
    t->x += shift;
    t->first = t->spans.n;
}
static void add_text(TextRun *t, const Style *s, const char *p, bool keep) {
    const OFont *f = text_font(s);
    const char *end = p + strlen(p);
    if (!f || t->spans.n > 2000) return;
    vec_push(&t->spans, ((Span){.style = *s}));
    Path *out = &t->spans.v[t->spans.n - 1].path;
    while (p < end && work(100)) {
        u32 cp = utf8_next(&p, end);
        if (cp == '\n' || cp == '\t' || cp == '\r') cp = ' ';
        if (cp == ' ' && !keep) { if (t->any) t->gap = true; continue; }
        for (int k = t->gap ? 0 : 1; k < 2; k++) {
            u32 c = k ? cp : ' ';
            const OFont *use = f;
            int glyph = ofont_by_cp(f, c);
            if (!glyph && c > 32) { const OFont *other = ofont_with(c, false, s->weight); if (other) use = other, glyph = ofont_by_cp(other, c); }
            Path outline = {0};
            if (!work(1000)) return;
            if (out->pn < 2000000) ofont_outline(use, glyph, &outline);
            path_add(out, &outline, (Mat){s->font_size, 0, 0, -s->font_size, t->x, t->y});
            path_free(&outline);
            t->x += MAX(0, ofont_advance(use, glyph)) * s->font_size + s->spacing;
        }
        t->gap = false;
        t->any = true;
    }
}
static void read_text(TextRun *t, const Node *n, const Style *up, int depth) {
    Svg *g = t->g;
    Style s = style_of(g, n, up);
    if (s.gone || depth > 20 || spent(g)) return;
    const char *x = attr(n, "x"), *y = attr(n, "y"), *keep = attr(n, "space");
    if (x || y) {
        end_chunk(t);
        if (x) t->x = length(x, g->vw, s.font_size, 0);
        if (y) t->y = length(y, g->vh, s.font_size, 0);
        t->chunk = t->x;
        t->gap = t->any = false;
    }
    if (x || y || !depth) t->anchor = s.anchor;
    t->x += length(attr(n, "dx"), g->vw, s.font_size, 0);
    t->y += length(attr(n, "dy"), g->vh, s.font_size, 0);
    for (const Node *c = n->child; c; c = c->next) {
        if (!c->tag) add_text(t, &s, c->text, keep && !strcmp(keep, "preserve"));
        else if (!strcmp(c->tag, "tspan") || !strcmp(c->tag, "a") || !strcmp(c->tag, "textPath")) read_text(t, c, &s, depth + 1);
    }
}
static TextRun text_paths(Svg *g, const Node *n, const Style *up) {
    TextRun t = {.g = g};
    read_text(&t, n, up, 0);
    end_chunk(&t);
    return t;
}
static void text_free(TextRun *t) { for (int i = 0; i < t->spans.n; i++) path_free(&t->spans.v[i].path); vec_free(&t->spans); }

// ── Drawing ─────────────────────────────────────────────────────
typedef struct { Svg *g; Canvas *to; Mat m; const Clip *clip; int depth; } Ctx;
static void draw(Ctx c, const Node *n, const Style *up);

static bool bounds(const Path *p, double b[4]) { // of the curve itself, not of its handles
    Path flat = {0};
    const float *q = p->pt;
    double x = 0, y = 0;
    for (int i = 0; i < p->n; i++) {
        if (p->op[i] == 'Z') continue;
        int k = p->op[i] == 'C' ? 6 : 2;
        if (k == 6) for (int j = 1; j < 16; j++) {
            double t = j / 16.0, u = 1 - t, a = u * u * u, e = 3 * u * u * t, d = 3 * u * t * t, f = t * t * t;
            path_line(&flat, a * x + e * q[0] + d * q[2] + f * q[4], a * y + e * q[1] + d * q[3] + f * q[5]);
        }
        else if (!flat.n) path_move(&flat, q[0], q[1]);
        x = q[k - 2];
        y = q[k - 1];
        path_line(&flat, x, y);
        q += k;
    }
    bool ok = path_bounds(&flat, MAT_ONE, b);
    path_free(&flat);
    return ok;
}
static const char *inherited(Svg *g, const Node *n, const char *name) { // gradients and patterns take what they lack from the one they refer to
    for (int i = 0; n && i < 10; i++, n = by_href(g, n)) { const char *v = attr(n, name); if (v) return v; }
    return NULL;
}
static bool fill_gradient(Svg *g, const Node *n, const double b[4], Mat m, const Style *up, double alpha, Gradient *o) {
    if (!work(5000)) return false;
    *o = (Gradient){.radial = !strcmp(n->tag, "radialGradient")};
    const char *units = inherited(g, n, "gradientUnits"), *spread = inherited(g, n, "spreadMethod");
    bool box = !units || strcmp(units, "userSpaceOnUse");
    double w = box ? 1 : g->vw, h = box ? 1 : g->vh, d = box ? 1 : sqrt((w * w + h * h) / 2);
#define V(name, whole, other) length(inherited(g, n, name), whole, up->font_size, other)
    if (o->radial) {
        o->x1 = V("cx", w, w / 2); o->y1 = V("cy", h, h / 2); o->r1 = V("r", d, d / 2);
        o->x0 = V("fx", w, o->x1); o->y0 = V("fy", h, o->y1); o->r0 = V("fr", d, 0);
        double far = hypot(o->x0 - o->x1, o->y0 - o->y1);
        if (far > o->r1 * .999 && far > 0) { double k = o->r1 * .999 / far; o->x0 = o->x1 + (o->x0 - o->x1) * k; o->y0 = o->y1 + (o->y0 - o->y1) * k; }
    } else o->x0 = V("x1", w, 0), o->y0 = V("y1", h, 0), o->x1 = V("x2", w, w), o->y1 = V("y2", h, 0);
#undef V
    o->spread = !spread ? SPREAD_PAD : !strcmp(spread, "reflect") ? SPREAD_REFLECT : !strcmp(spread, "repeat") ? SPREAD_REPEAT : SPREAD_PAD;
    Mat t = transform(inherited(g, n, "gradientTransform"));
    if (box) t = mat_mul(t, (Mat){b[2] - b[0], 0, 0, b[3] - b[1], b[0], b[1]});
    if (!mat_inv(mat_mul(t, m), &o->inv)) return false;
    // The stops, from the first gradient of the chain that has any
    const Node *from = n;
    for (int i = 0; from && i < 10; i++, from = by_href(g, from)) {
        bool has = false;
        for (const Node *c = from->child; c; c = c->next) has |= c->tag && !strcmp(c->tag, "stop");
        if (has) break;
    }
    double at[64];
    u32 col[64];
    int count = 0;
    for (const Node *c = from ? from->child : NULL; c && count < 64; c = c->next) {
        if (!c->tag || strcmp(c->tag, "stop")) continue;
        Style s = style_of(g, c, up);
        at[count] = MAX(share(attr(c, "offset"), 0), count ? at[count - 1] : 0);
        col[count++] = (s.stop & 0xFFFFFF) | (u32)((s.stop >> 24) * s.stop_alpha * alpha + .5) << 24;
    }
    if (!count) return false;
    for (int i = 0, k = 0; i < 256; i++) {
        double x = i / 255.0;
        while (k < count && at[k] <= x) k++;
        u32 a = col[MAX(k - 1, 0)], e = col[MIN(k, count - 1)];
        double f = k > 0 && k < count && at[k] > at[k - 1] ? (x - at[k - 1]) / (at[k] - at[k - 1]) : 0, v[4];
        for (int j = 0; j < 4; j++) v[j] = (a >> (8 * j) & 255) * (1 - f) + (e >> (8 * j) & 255) * f;
        o->colors[i] = (u32)(v[3] + .5) << 24 | (u32)(v[2] * v[3] / 255 + .5) << 16 | (u32)(v[1] * v[3] / 255 + .5) << 8 | (u32)(v[0] * v[3] / 255 + .5);
    }
    return true;
}
typedef struct { Canvas tile; Mat inv; } Tiles;
static void tile_shade(const void *ctx, int x, int y, int n, u32 *out) {
    const Tiles *t = ctx;
    for (int i = 0; i < n; i++) {
        double u = x + i + .5, v = y + .5;
        mat_apply(&t->inv, &u, &v); // to where the tile is 1 by 1
        int px = (int)((u - floor(u)) * t->tile.w), py = (int)((v - floor(v)) * t->tile.h);
        out[i] = t->tile.px[(size_t)MIN(py, t->tile.h - 1) * (size_t)t->tile.w + (size_t)MIN(px, t->tile.w - 1)];
    }
}
static Mat view_box(const char *vb, const char *keep, double x, double y, double w, double h, double *vw, double *vh) {
    double v[4];
    for (int i = 0; i < 4; i++) if (!vb || !number(&vb, &v[i])) { *vw = w; *vh = h; return (Mat){1, 0, 0, 1, x, y}; }
    if (!(v[2] > 0) || !(v[3] > 0)) return (Mat){0};
    *vw = v[2];
    *vh = v[3];
    double sx = w / v[2], sy = h / v[3], ax = .5, ay = .5;
    while (keep && space(*keep)) keep++;
    if (keep && str_starts(keep, "none")) return (Mat){sx, 0, 0, sy, x - v[0] * sx, y - v[1] * sy};
    if (keep && strstr(keep, "xMin")) ax = 0;
    if (keep && strstr(keep, "xMax")) ax = 1;
    if (keep && strstr(keep, "YMin")) ay = 0;
    if (keep && strstr(keep, "YMax")) ay = 1;
    double k = keep && strstr(keep, "slice") ? MAX(sx, sy) : MIN(sx, sy);
    return (Mat){k, 0, 0, k, x + (w - v[2] * k) * ax - v[0] * k, y + (h - v[3] * k) * ay - v[1] * k};
}
static bool make_tiles(Ctx c, const Node *n, const double b[4], const Style *up, Tiles *o) {
    Svg *g = c.g;
    const char *units = inherited(g, n, "patternUnits"), *inner = inherited(g, n, "patternContentUnits"), *vb = inherited(g, n, "viewBox");
    bool box = !units || strcmp(units, "userSpaceOnUse");
    double bw = b[2] - b[0], bh = b[3] - b[1], whole = box ? 1 : g->vw, tall = box ? 1 : g->vh, em = up->font_size;
    double x = length(inherited(g, n, "x"), whole, em, 0), y = length(inherited(g, n, "y"), tall, em, 0);
    double w = length(inherited(g, n, "width"), whole, em, 0), h = length(inherited(g, n, "height"), tall, em, 0);
    if (box) x = b[0] + x * bw, y = b[1] + y * bh, w *= bw, h *= bh;
    Mat t = mat_mul(transform(inherited(g, n, "patternTransform")), c.m);
    double sx = hypot(t.a, t.b), sy = hypot(t.c, t.d);
    if (!(w > 0) || !(h > 0) || c.depth > 20 || !(w * sx < 4096) || !(h * sy < 4096)) return false;
    int pw = MAX(1, (int)lrint(w * sx)), ph = MAX(1, (int)lrint(h * sy));
    if ((g->pixels -= (i64)pw * ph) < 0 || !mat_inv(mat_mul((Mat){w, 0, 0, h, x, y}, t), &o->inv)) return false;
    o->tile = canvas_new((Area){0, 0, pw, ph});
    if (!o->tile.w) return false;
    double vw = g->vw, vh = g->vh, kx = pw / w, ky = ph / h;
    Mat to = {kx, 0, 0, ky, -x * kx, -y * ky};
    if (vb) to = view_box(vb, inherited(g, n, "preserveAspectRatio"), 0, 0, pw, ph, &vw, &vh);
    else if (inner && !strcmp(inner, "objectBoundingBox")) to = mat_mul((Mat){bw, 0, 0, bh, b[0], b[1]}, to);
    const Node *from = n;
    for (int i = 0; from && !from->child && i < 10; i++) from = by_href(g, from);
    Clip clip = {canvas_area(&o->tile), NULL};
    for (const Node *k = from ? from->child : NULL; k; k = k->next) draw((Ctx){g, &o->tile, to, &clip, c.depth + 5}, k, up);
    return true;
}
static void ink_path(Ctx c, const Path *device_or_user, bool device, const Path *user, bool even, const Ink *k, double alpha, const Style *s, Blend blend) {
    Paint p = {.alpha = 1, .clip = c.clip, .blend = blend};
    Mat m = device ? MAT_ONE : c.m;
    u32 col = k->kind == P_CURRENT ? s->color : k->color;
    Node *ref = k->kind == P_REF ? by_ref(c.g, k->ref) : NULL;
    if (ref && ref->tag) {
        double b[4];
        if (!bounds(user, b)) return;
        static const Style plain = {.font_size = 16};
        if (strstr(ref->tag, "Gradient")) {
            Gradient *g = xmalloc(sizeof *g);
            bool flat = !(b[2] > b[0]) || !(b[3] > b[1]);
            const char *units = inherited(c.g, ref, "gradientUnits");
            if (!(flat && (!units || strcmp(units, "userSpaceOnUse"))) && fill_gradient(c.g, ref, b, c.m, s, alpha, g)) {
                p.shade = gradient_shade;
                p.ctx = g;
                canvas_fill(c.to, device_or_user, m, even, &p);
            }
            free(g);
            return;
        }
        if (!strcmp(ref->tag, "pattern")) {
            Tiles t = {0};
            Style ps = plain;
            ps.fill = (Ink){P_COLOR, 0xFF000000u, NULL};
            ps.color = 0xFF000000u;
            ps.fill_alpha = ps.stroke_alpha = ps.width = 1;
            ps.miter = 4;
            ps.weight = 400;
            if (make_tiles(c, ref, b, &ps, &t)) {
                p.shade = tile_shade;
                p.ctx = &t;
                p.alpha = (float)alpha;
                canvas_fill(c.to, device_or_user, m, even, &p);
            }
            canvas_free(&t.tile);
            return;
        }
    }
    if (k->kind == P_REF && !(k->color & 1)) return;
    p.color = (col & 0xFFFFFF) | (u32)((col >> 24) * alpha + .5) << 24;
    canvas_fill(c.to, device_or_user, m, even, &p);
}
static void draw_path(Ctx c, const Path *p, const Style *s, double alpha, Blend blend) {
    if (s->hidden || !p->n) return;
    if (s->fill.kind != P_NONE) ink_path(c, p, false, p, s->fill_even, &s->fill, s->fill_alpha * alpha, s, blend);
    if (s->stroke.kind != P_NONE && s->width > 0) {
        Path o = {0};
        path_stroke(p, &(Stroke){s->width, s->miter, (Cap)s->cap, (Join)s->join, s->dash, s->dashes, s->phase}, c.m, &o);
        ink_path(c, &o, true, p, false, &s->stroke, s->stroke_alpha * alpha, s, blend);
        path_free(&o);
    }
}
static void draw_image(Ctx c, const Node *n, const Style *s, double alpha) {
    const char *h = attr(n, "href"), *comma = h ? strchr(h, ',') : NULL;
    if (!comma || !str_istarts(h, "data:") || s->hidden) return; // pictures inside the file only
    if (!work(3 * (i64)strlen(comma))) return;
    // Base 64, by hand: nothing else here needs it
    Buf b = {0};
    u32 v = 0;
    int bits = 0;
    for (const char *p = comma + 1; *p && b.n < 32 << 20; p++) {
        int d = *p >= 'A' && *p <= 'Z' ? *p - 'A' : *p >= 'a' && *p <= 'z' ? *p - 'a' + 26 : *p >= '0' && *p <= '9' ? *p - '0' + 52 : *p == '+' || *p == '-' ? 62 : *p == '/' || *p == '_' ? 63 : -1;
        if (d < 0) continue;
        v = v << 6 | (u32)d;
        if ((bits += 6) >= 8) { bits -= 8; buf_ch(&b, (char)(v >> bits)); }
    }
    bool svg = b.n > 5 && (b.p[0] == '<' || (u8)b.p[0] == 0x1F); // an SVG inside an SVG could go on for ever
    Image *im = b.n && !svg ? image_decode(b.p, b.n) : NULL;
    buf_free(&b);
    if (!im) return;
    Svg *g = c.g;
    double x = length(attr(n, "x"), g->vw, s->font_size, 0), y = length(attr(n, "y"), g->vh, s->font_size, 0), vw, vh;
    double w = length(attr(n, "width"), g->vw, s->font_size, -1), ih = length(attr(n, "height"), g->vh, s->font_size, -1);
    if (w < 0) w = ih < 0 ? im->w : ih * im->w / im->h;
    if (ih < 0) ih = w * im->h / im->w;
    char vb[64];
    snprintf(vb, sizeof vb, "0 0 %d %d", im->w, im->h);
    Mat m = mat_mul(view_box(vb, attr(n, "preserveAspectRatio"), x, y, w, ih, &vw, &vh), c.m);
    Path r = {0};
    path_rect(&r, x, y, w, ih);
    Clip clip = clip_path(c.clip, &r, c.m, false);
    canvas_image(c.to, im, m, false, false, &(Paint){.alpha = (float)alpha, .clip = &clip, .blend = s->blend});
    clip_free(&clip);
    path_free(&r);
    image_free(im);
}
static void collect(Ctx c, const Node *n, const Style *up, Path *out, bool *even) { // the outline of everything, for a clip
    if (!n->tag || c.depth > 40 || spent(c.g)) return;
    Style s = style_of(c.g, n, up);
    if (s.gone || s.hidden) return;
    c.m = mat_mul(transform(attr(n, "transform")), c.m);
    c.depth++;
    Path p = {0};
    if (shape(c.g, n, &s, &p)) { path_add(out, &p, c.m); *even = s.clip_even; }
    else if (!strcmp(n->tag, "text")) {
        TextRun t = text_paths(c.g, n, up);
        for (int i = 0; i < t.spans.n; i++) path_add(out, &t.spans.v[i].path, c.m);
        text_free(&t);
    } else if (!strcmp(n->tag, "use")) {
        const Node *r = by_href(c.g, n);
        c.m = mat_mul((Mat){1, 0, 0, 1, length(attr(n, "x"), c.g->vw, s.font_size, 0), length(attr(n, "y"), c.g->vh, s.font_size, 0)}, c.m);
        if (r) collect(c, r, &s, out, even);
    }
    path_free(&p);
}
static bool own_bounds(Ctx c, const Node *n, const Style *up, double b[4]) { // the box of an element, in its own coordinates
    Path all = {0};
    bool even;
    c.m = MAT_ONE;
    Mat back;
    if (!strcmp(n->tag, "g") || !strcmp(n->tag, "svg")) for (const Node *k = n->child; k; k = k->next) collect(c, k, up, &all, &even);
    else { if (mat_inv(transform(attr(n, "transform")), &back)) c.m = back; collect(c, n, up, &all, &even); }
    bool ok = bounds(&all, b);
    path_free(&all);
    return ok;
}
static Clip clip_by(Ctx c, const Node *n, const Node *of, const Style *up) {
    Path all = {0};
    bool even = false;
    int shapes = 0;
    const char *units = attr(n, "clipPathUnits");
    double b[4];
    if (units && !strcmp(units, "objectBoundingBox")) {
        if (own_bounds(c, of, up, b)) c.m = mat_mul((Mat){b[2] - b[0], 0, 0, b[3] - b[1], b[0], b[1]}, c.m);
    }
    Style s = style_of(c.g, n, up);
    s.hidden = s.gone = false;
    c.m = mat_mul(transform(attr(n, "transform")), c.m);
    for (const Node *k = n->child; k; k = k->next) if (k->tag) { collect(c, k, &s, &all, &even); shapes++; }
    Clip o = clip_path(c.clip, &all, MAT_ONE, even && shapes == 1);
    path_free(&all);
    Node *more = s.clip && c.depth < 40 ? by_ref(c.g, s.clip) : NULL;
    if (more && more != n) {
        c.clip = &o;
        c.depth += 10;
        Clip both = clip_by(c, more, of, up);
        clip_free(&o);
        o = both;
    }
    return o;
}
static void draw(Ctx c, const Node *n, const Style *up) {
    static const char *const silent[] = {"defs", "symbol", "clipPath", "mask", "pattern", "linearGradient", "radialGradient", "marker", "filter", "style", "script", "title", "desc", "metadata", "foreignObject"};
    Svg *g = c.g;
    if (!n->tag || c.depth > 60 || spent(g)) return;
    for (int i = 0; i < COUNT(silent); i++) if (!strcmp(n->tag, silent[i])) return;
    Style s = style_of(g, n, up);
    if (s.gone) return;
    c.m = mat_mul(transform(attr(n, "transform")), c.m);
    c.depth++;
    Clip clip = {0};
    const Node *cut = by_ref(g, s.clip), *mask = by_ref(g, s.mask);
    if (cut && !strcmp(cut->tag, "clipPath")) { clip = clip_by(c, cut, n, &s); c.clip = &clip; }
    if (mask && strcmp(mask->tag, "mask")) mask = NULL;

    Path p = {0};
    bool leaf = shape(g, n, &s, &p), single = leaf && (s.fill.kind == P_NONE || s.stroke.kind == P_NONE || !(s.width > 0));
    double alpha = s.alpha;
    Blend blend = s.blend;
    Canvas layer = {0}, *under = c.to;
    if (mask || (!single && strcmp(n->tag, "image") && (alpha < 1 || blend != BL_NORMAL))) { // drawn on its own, then laid over the rest
        double b[4];
        Area box = area_and(canvas_area(c.to), c.clip->box);
        if (leaf && path_bounds(&p, c.m, b)) {
            double r = s.stroke.kind == P_NONE ? 1 : s.width * MAX(s.miter, 1.5) * MAX(hypot(c.m.a, c.m.b), hypot(c.m.c, c.m.d)) + 1;
            box = area_and(box, area_of((double[]){b[0] - r, b[1] - r, b[2] + r, b[3] + r}));
        }
        if (area_empty(box) || (g->pixels -= (i64)(box.x1 - box.x0) * (box.y1 - box.y0)) < 0) goto out;
        layer = canvas_new(box);
        c.to = &layer;
    }
    double own = layer.px ? 1 : alpha;
    if (leaf) draw_path(c, &p, &s, own, layer.px ? BL_NORMAL : blend);
    else if (!strcmp(n->tag, "text")) {
        TextRun t = text_paths(g, n, up);
        for (int i = 0; i < t.spans.n; i++) draw_path(c, &t.spans.v[i].path, &t.spans.v[i].style, 1, BL_NORMAL);
        text_free(&t);
    }
    else if (!strcmp(n->tag, "image")) draw_image(c, n, &s, own);
    else if (!strcmp(n->tag, "use")) {
        const Node *r = by_href(g, n);
        double w = length(attr(n, "width"), g->vw, s.font_size, -1), h = length(attr(n, "height"), g->vh, s.font_size, -1), vw = g->vw, vh = g->vh;
        c.m = mat_mul((Mat){1, 0, 0, 1, length(attr(n, "x"), g->vw, s.font_size, 0), length(attr(n, "y"), g->vh, s.font_size, 0)}, c.m);
        if (r && r->tag && (!strcmp(r->tag, "symbol") || !strcmp(r->tag, "svg"))) {
            if (w < 0) w = length(attr(r, "width"), g->vw, s.font_size, g->vw);
            if (h < 0) h = length(attr(r, "height"), g->vh, s.font_size, g->vh);
            Mat in = view_box(attr(r, "viewBox"), attr(r, "preserveAspectRatio"), 0, 0, w, h, &g->vw, &g->vh);
            Style rs = style_of(g, r, &s);
            c.m = mat_mul(in, c.m);
            for (const Node *k = r->child; k; k = k->next) draw(c, k, &rs);
            g->vw = vw;
            g->vh = vh;
        } else if (r) draw(c, r, &s);
    }
    else if (!strcmp(n->tag, "svg") && n != g->root) {
        double vw = g->vw, vh = g->vh, x = length(attr(n, "x"), vw, s.font_size, 0), y = length(attr(n, "y"), vh, s.font_size, 0);
        Mat in = view_box(attr(n, "viewBox"), attr(n, "preserveAspectRatio"), x, y, length(attr(n, "width"), vw, s.font_size, vw), length(attr(n, "height"), vh, s.font_size, vh), &g->vw, &g->vh);
        c.m = mat_mul(in, c.m);
        for (const Node *k = n->child; k; k = k->next) draw(c, k, &s);
        g->vw = vw;
        g->vh = vh;
    }
    else if (!strcmp(n->tag, "switch")) {
        for (const Node *k = n->child; k; k = k->next) if (k->tag && strcmp(k->tag, "foreignObject") && !attr(k, "requiredExtensions")) { draw(c, k, &s); break; }
    }
    else for (const Node *k = n->child; k; k = k->next) draw(c, k, &s);

    if (layer.px) {
        Canvas light = {0};
        Paint how = {.alpha = (float)alpha, .blend = blend};
        if (mask && (g->pixels -= (i64)layer.w * layer.h) >= 0) {
            light = canvas_new(canvas_area(&layer));
            Clip all = {canvas_area(&light), NULL};
            Ctx mc = {g, &light, c.m, &all, c.depth + 10};
            const char *units = attr(mask, "maskContentUnits"), *kind = attr(mask, "mask-type");
            double b[4];
            if (units && !strcmp(units, "objectBoundingBox") && own_bounds(c, n, up, b)) mc.m = mat_mul((Mat){b[2] - b[0], 0, 0, b[3] - b[1], b[0], b[1]}, c.m);
            for (const Node *k = mask->child; k; k = k->next) draw(mc, k, &s);
            if (!kind || strcmp(kind, "alpha")) for (size_t i = 0; i < (size_t)light.w * (size_t)light.h; i++) {
                u32 v = light.px[i]; // premultiplied, so the brightness holds the alpha already
                light.px[i] = ((v >> 16 & 255) * 54 + (v >> 8 & 255) * 183 + (v & 255) * 19 + 128) >> 8 << 24;
            }
            how.mask = &light;
        }
        canvas_layer(under, &layer, &how);
        canvas_free(&light);
    }
out:
    canvas_free(&layer);
    path_free(&p);
    clip_free(&clip);
}

// Its own size: from its attributes, else from the view box, else what browsers take. True: it has a view box
static bool own_size(const Svg *g, double *dw, double *dh) {
    const char *aw = attr(g->root, "width"), *ah = attr(g->root, "height"), *p = attr(g->root, "viewBox");
    double v[4] = {0};
    *dw = aw && !strchr(aw, '%') ? length(aw, 0, 16, 0) : 0, *dh = ah && !strchr(ah, '%') ? length(ah, 0, 16, 0) : 0;
    bool boxed = p && number(&p, &v[0]) && number(&p, &v[1]) && number(&p, &v[2]) && number(&p, &v[3]) && v[2] > 0 && v[3] > 0;
    if (boxed) {
        if (!(*dw > 0) && !(*dh > 0)) *dw = v[2], *dh = v[3];
        else if (!(*dw > 0)) *dw = *dh * v[2] / v[3];
        else if (!(*dh > 0)) *dh = *dw * v[3] / v[2];
    }
    if (!(*dw > 0)) *dw = 300;
    if (!(*dh > 0)) *dh = 150;
    return boxed;
}
static void whole_size(double iw, double ih, bool any, int *w, int *h) { // any: nobody asked for a certain one
    double big = MAX(iw, ih);
    if (big > 4096 && any) iw *= 4096 / big, ih *= 4096 / big;
    *w = (int)CLAMP(lrint(iw), 1, 1 << 20), *h = (int)CLAMP(lrint(ih), 1, 1 << 20);
}
bool svg_size(const char *s, size_t n, int *w, int *h) { // reads no further than its first element
    Svg *g = xcalloc(1, sizeof *g);
    double dw, dh;
    g->first_only = true;
    work_for_file(n);
    parse_xml(g, s, n);
    bool ok = g->root;
    if (ok) own_size(g, &dw, &dh), whole_size(dw, dh, true, w, h);
    image_work_end();
    arena_free(&g->mem);
    vec_free(&g->ids);
    free(g);
    return ok;
}
static Image *svg_read(const char *s, size_t n, int w, int h) {
    Svg *g = xcalloc(1, sizeof *g);
    Image *im = NULL;
    g->budget = 100000;
    g->pixels = (i64)1 << 30;
    parse_xml(g, s, n);
    if (!g->root) goto out;
    double dw, dh;
    bool boxed = own_size(g, &dw, &dh);
    int iw, ih;
    whole_size(w > 0 ? w : h > 0 ? h * dw / dh : dw, h > 0 ? h : w > 0 ? w * dh / dw : dh, w <= 0 && h <= 0, &iw, &ih);
    im = image_new(iw, ih);
    if (!im) goto out;
    work_for_pixels(4 * (i64)im->w * im->h);
    image_work_fix(0);
    Mat m = boxed ? view_box(attr(g->root, "viewBox"), attr(g->root, "preserveAspectRatio"), 0, 0, im->w, im->h, &g->vw, &g->vh) : (Mat){im->w / dw, 0, 0, im->h / dh, 0, 0};
    if (!boxed) g->vw = dw, g->vh = dh;
    read_rules(g, g->root);
    Style start = {.fill = {P_COLOR, 0xFF000000u, NULL}, .color = 0xFF000000u, .fill_alpha = 1, .stroke_alpha = 1, .width = 1, .miter = 4, .font_size = 16, .weight = 400};
    Canvas c = {0, 0, im->w, im->h, im->px};
    Clip clip = {canvas_area(&c), NULL};
    draw((Ctx){g, &c, m, &clip, 0}, g->root, &start);
    u32 all = 0xFF000000u;
    for (size_t i = 0; i < (size_t)im->w * (size_t)im->h; i++) all &= im->px[i];
    im->opaque = all == 0xFF000000u;
out:
    arena_free(&g->mem);
    vec_free(&g->ids);
    vec_free(&g->rules);
    free(g);
    return im;
}
Image *svg_decode(const char *s, size_t n, int w, int h) {
    work_for_file(n);
    return image_work_done(svg_read(s, n, w, h));
}
