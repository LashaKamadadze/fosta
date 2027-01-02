#include "ui/edit_int.h"
#include <math.h>
#include <strings.h>

// HTML in: text → tree → paragraphs. Tolerant, and bounded everywhere: it reads
// what others wrote. It only ever runs in the box, see edit_wire.c. HTML out is at the end.

// ── Tags ────────────────────────────────────────────────────────
typedef enum {
    X_NONE, X_A, X_B, X_BLOCK, X_BLOCKQUOTE, X_BODY, X_BR, X_CENTER, X_CODE, X_DD, X_FONT, X_H1, X_H2, X_H3, X_HR, X_I, X_IMG, X_LI, X_OL, X_P,
    X_PRE, X_S, X_SKIP, X_SPAN, X_TABLE, X_TD, X_TH, X_TR, X_TBODY, X_U, X_UL, X_VOID, X_RAW, X_MARK, X_SUP, X_SUB
} Tag;
static Tag tag_of(const char *s, int n) {
    static const struct { char name[11]; u8 tag; } t[] = {
        {"a", X_A}, {"b", X_B}, {"strong", X_B}, {"i", X_I}, {"em", X_I}, {"cite", X_I}, {"var", X_I}, {"dfn", X_I}, {"u", X_U}, {"ins", X_U},
        {"s", X_S}, {"strike", X_S}, {"del", X_S}, {"code", X_CODE}, {"tt", X_CODE}, {"kbd", X_CODE}, {"samp", X_CODE}, {"font", X_FONT},
        {"span", X_SPAN}, {"mark", X_MARK}, {"sup", X_SUP}, {"sub", X_SUB}, {"p", X_P}, {"div", X_BLOCK}, {"section", X_BLOCK}, {"article", X_BLOCK}, {"header", X_BLOCK},
        {"footer", X_BLOCK}, {"main", X_BLOCK}, {"nav", X_BLOCK}, {"aside", X_BLOCK}, {"address", X_BLOCK}, {"figure", X_BLOCK},
        {"figcaption", X_BLOCK}, {"dl", X_BLOCK}, {"dt", X_BLOCK}, {"dd", X_DD}, {"fieldset", X_BLOCK}, {"form", X_BLOCK}, {"details", X_BLOCK},
        {"summary", X_BLOCK}, {"caption", X_BLOCK}, {"center", X_CENTER}, {"blockquote", X_BLOCKQUOTE}, {"pre", X_PRE}, {"h1", X_H1}, {"h2", X_H2},
        {"h3", X_H3}, {"h4", X_H3}, {"h5", X_H3}, {"h6", X_H3}, {"ul", X_UL}, {"menu", X_UL}, {"dir", X_UL}, {"ol", X_OL}, {"li", X_LI},
        {"table", X_TABLE}, {"tr", X_TR}, {"td", X_TD}, {"th", X_TH}, {"tbody", X_TBODY}, {"thead", X_TBODY}, {"tfoot", X_TBODY},
        {"br", X_BR}, {"hr", X_HR}, {"img", X_IMG}, {"body", X_BODY}, {"html", X_BODY},
        {"meta", X_VOID}, {"link", X_VOID}, {"base", X_VOID}, {"col", X_VOID}, {"input", X_VOID}, {"wbr", X_VOID}, {"area", X_VOID},
        {"embed", X_VOID}, {"source", X_VOID}, {"track", X_VOID}, {"param", X_VOID}, {"frame", X_VOID},
        {"script", X_RAW}, {"style", X_RAW}, {"title", X_RAW}, {"textarea", X_RAW}, {"xmp", X_RAW}, {"noembed", X_RAW}, {"noframes", X_RAW},
        {"head", X_SPAN}, {"svg", X_SKIP}, {"math", X_SKIP}, {"object", X_SKIP}, {"template", X_SKIP}, {"iframe", X_SKIP}, {"select", X_SKIP},
        {"audio", X_SKIP}, {"video", X_SKIP}, {"canvas", X_SKIP}, {"noscript", X_SKIP},
    };
    for (int i = 0; i < COUNT(t); i++) if (!strncasecmp(t[i].name, s, (size_t)n) && (n >= 11 || !t[i].name[n])) return t[i].tag;
    return X_NONE;
}
static bool is_block(Tag t) {
    return t == X_BLOCK || t == X_BLOCKQUOTE || t == X_BODY || t == X_CENTER || t == X_DD || (t >= X_H1 && t <= X_HR) || t == X_LI || t == X_OL ||
           t == X_P || t == X_PRE || (t >= X_TABLE && t <= X_TBODY) || t == X_UL;
}

// ── The tree ────────────────────────────────────────────────────
typedef struct { Tag tag; int parent, first, last, next; const char *s; int n; } Node; // s: attributes, or the text
typedef struct { Vec(Node) v; } Tree;
enum { DEPTH = 120, NODES = 400000, PARAS = 200000 };

static int node_add(Tree *t, int parent, Tag tag, const char *s, int n) {
    int i = t->v.n;
    vec_push(&t->v, ((Node){.tag = tag, .parent = parent, .first = -1, .last = -1, .next = -1, .s = s, .n = n}));
    if (parent < 0) return i;
    Node *p = &t->v.v[parent];
    if (p->last >= 0) t->v.v[p->last].next = i; else p->first = i;
    p->last = i;
    return i;
}
// Which open element a new one of this kind ends, going up from `at`; -1: none
static int closes(const Tree *t, int at, Tag tag) {
    for (int i = at; i > 0; i = t->v.v[i].parent) {
        Tag o = t->v.v[i].tag;
        if (tag == X_LI && o == X_LI) return i;
        if (tag == X_LI && (o == X_UL || o == X_OL || o == X_TD)) return -1;
        if ((tag == X_TD || tag == X_TR || tag == X_TBODY) && (o == X_TD || o == X_TR)) {
            if (o == X_TD && tag != X_TD && t->v.v[t->v.v[i].parent].tag == X_TR) return closes(t, t->v.v[i].parent, tag);
            if (o == X_TR && tag == X_TD) return -1;
            return i;
        }
        if (o == X_TABLE || ((tag == X_TD || tag == X_TR || tag == X_TBODY) && o == X_TBODY)) return tag == X_TBODY && o == X_TBODY ? i : -1;
        if (is_block(tag) && o == X_P) return i;
        if (tag != X_LI && tag != X_TD && tag != X_TR && tag != X_TBODY && is_block(o)) return -1;
    }
    return -1;
}
static bool part_of_table(Tag t) { return t == X_TABLE || t == X_TBODY || t == X_TR; }
static bool holds_nothing(Tag t) { return t == X_BR || t == X_HR || t == X_IMG || t == X_VOID; }
static bool tree_parse(Tree *t, const char *s, const char *end) { // false: there is more than it takes
    int cur = node_add(t, -1, X_BODY, "", 0), depth = 1;
    bool quotes = true;
    while (s < end && t->v.n < NODES) {
        if (*s != '<' || s + 1 >= end || !strchr("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ/!?", s[1]) || !s[1]) {
            const char *q = memchr(s + 1, '<', (size_t)(end - s - 1));
            if (!q) q = end;
            node_add(t, cur, X_NONE, s, (int)(q - s));
            s = q;
            continue;
        }
        if (end - s >= 4 && !memcmp(s, "<!--", 4)) {
            const char *q = memmem(s + 4, (size_t)(end - s - 4), "-->", 3);
            s = q ? q + 3 : end;
            continue;
        }
        const char *name = s + 1 + (s[1] == '/'), *q = name;
        while (q < end && *q != '>' && *q != '/' && (u8)*q > ' ') q++;
        int nn = (int)(q - name);
        const char *attr = q;
        for (char quote = 0; q < end && (quote || *q != '>'); q++) {
            if (quote) { if (*q == quote) quote = 0; }
            else if (quotes && (*q == '"' || *q == '\'') && q > attr && q[-1] == '=') quote = *q;
        }
        if (q >= end) { // a quote that never ends: take the first >, and look for no more quotes
            quotes = false;
            q = memchr(attr, '>', (size_t)(end - attr));
            if (!q) break;
        }
        bool closing = s[1] == '/';
        s = q + 1;
        if (!closing && (*name == '!' || *name == '?')) continue;
        Tag tag = tag_of(name, nn);
        if (closing) {
            if (tag == X_NONE || tag == X_BODY) continue;
            if (tag == X_TH) tag = X_TD;
            for (int i = cur, d = depth; i > 0; i = t->v.v[i].parent, d--) {
                Tag o = t->v.v[i].tag == X_TH ? X_TD : t->v.v[i].tag;
                if (o == tag) { cur = t->v.v[i].parent; depth = d - 1; break; }
                if (o == X_TD && tag != X_TABLE && tag != X_TR && tag != X_TBODY) break; // nothing in a cell ends what is around it
                if (o == X_TABLE) break; // nor in a table
            }
            continue;
        }
        if (tag == X_BODY || tag == X_NONE) continue; // nobody knows it: only what is in it counts
        if (part_of_table(t->v.v[cur].tag) && !part_of_table(tag) && tag != X_TD && tag != X_TH && tag != X_SKIP && tag != X_RAW && !holds_nothing(tag) &&
            !(nn == 7 && !strncasecmp(name, "caption", 7))) continue; // <table><form><tr>: the rows are the table's (850)
        for (int i; (i = is_block(tag) ? closes(t, cur, tag == X_TH ? X_TD : tag) : -1) > 0;) {
            for (int k = cur; k != i; k = t->v.v[k].parent) depth--;
            cur = t->v.v[i].parent;
            depth--;
        }
        if (tag == X_RAW) {
            const char *e = s;
            while (e < end && !(end - e > nn + 1 && e[0] == '<' && e[1] == '/' && !strncasecmp(e + 2, name, (size_t)nn))) e++;
            if (e < end) e = memchr(e, '>', (size_t)(end - e));
            s = e && e < end ? e + 1 : end;
            continue;
        }
        int i = node_add(t, cur, tag, attr, (int)(q - attr));
        if (holds_nothing(tag) || depth >= DEPTH) continue;
        cur = i;
        depth++;
    }
    return s >= end || t->v.n < NODES;
}

// ── Attributes, entities, CSS values ────────────────────────────
static void entity(Buf *out, const char **sp, const char *end) { // *sp behind the &
    static const char latin[] =
        "nbsp iexcl cent pound curren yen brvbar sect uml copy ordf laquo not shy reg macr deg plusmn sup2 sup3 acute micro para middot cedil "
        "sup1 ordm raquo frac14 frac12 frac34 iquest Agrave Aacute Acirc Atilde Auml Aring AElig Ccedil Egrave Eacute Ecirc Euml Igrave Iacute "
        "Icirc Iuml ETH Ntilde Ograve Oacute Ocirc Otilde Ouml times Oslash Ugrave Uacute Ucirc Uuml Yacute THORN szlig agrave aacute acirc "
        "atilde auml aring aelig ccedil egrave eacute ecirc euml igrave iacute icirc iuml eth ntilde ograve oacute ocirc otilde ouml divide "
        "oslash ugrave uacute ucirc uuml yacute thorn yuml ";
    static const struct { char name[8]; u16 cp; } more[] = {
        {"amp", '&'}, {"lt", '<'}, {"gt", '>'}, {"quot", '"'}, {"apos", '\''}, {"hellip", 0x2026}, {"mdash", 0x2014}, {"ndash", 0x2013},
        {"lsquo", 0x2018}, {"rsquo", 0x2019}, {"sbquo", 0x201A}, {"ldquo", 0x201C}, {"rdquo", 0x201D}, {"bdquo", 0x201E}, {"bull", 0x2022},
        {"euro", 0x20AC}, {"trade", 0x2122}, {"larr", 0x2190}, {"uarr", 0x2191}, {"rarr", 0x2192}, {"darr", 0x2193}, {"ensp", 0x2002},
        {"emsp", 0x2003}, {"thinsp", 0x2009}, {"zwnj", 0x200C}, {"zwj", 0x200D}, {"lrm", 0x200E}, {"rlm", 0x200F}, {"lsaquo", 0x2039},
        {"rsaquo", 0x203A}, {"minus", 0x2212}, {"ne", 0x2260}, {"le", 0x2264}, {"ge", 0x2265}, {"infin", 0x221E}, {"dagger", 0x2020},
        {"permil", 0x2030}, {"check", 0x2713}, {"hearts", 0x2665}, {"tab", '\t'}, {"newline", '\n'},
    };
    static const u16 cp1252[32] = {0x20AC, 0x81, 0x201A, 0x192, 0x201E, 0x2026, 0x2020, 0x2021, 0x2C6, 0x2030, 0x160, 0x2039, 0x152, 0x8D, 0x17D, 0x8F,
        0x90, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014, 0x2DC, 0x2122, 0x161, 0x203A, 0x153, 0x9D, 0x17E, 0x178};
    const char *s = *sp;
    if (s < end && *s == '#') {
        u32 v = 0;
        bool hex = ++s < end && (*s | 32) == 'x', any = false;
        for (s += hex; s < end; s++, any = true) {
            u32 d = *s >= '0' && *s <= '9' ? (u32)(*s - '0') : hex && (u32)((*s | 32) - 'a') < 6 ? (u32)((*s | 32) - 'a' + 10) : 99;
            if (d == 99) break;
            v = MIN(v * (hex ? 16 : 10) + d, 0x110000u);
        }
        if (!any) { buf_ch(out, '&'); return; }
        if (s < end && *s == ';') s++;
        if (v >= 0x80 && v < 0xA0) v = cp1252[v - 0x80];
        buf_utf8(out, v ? v : 0xFFFD);
        *sp = s;
        return;
    }
    while (s < end && s - *sp < 9 && (((*s | 32) >= 'a' && (*s | 32) <= 'z') || (*s >= '0' && *s <= '9'))) s++;
    int n = (int)(s - *sp);
    u32 cp = 0;
    for (int i = 0; i < COUNT(more) && n && !cp; i++) if (n < 8 && !strncasecmp(more[i].name, *sp, (size_t)n) && !more[i].name[n]) cp = more[i].cp;
    const char *l = latin;
    for (u32 i = 160; *l && n && !cp; i++) {
        const char *sep = strchr(l, ' ');
        if (sep - l == n && !memcmp(l, *sp, (size_t)n)) cp = i;
        l = sep + 1;
    }
    if (!cp) { buf_ch(out, '&'); return; }
    buf_utf8(out, cp);
    *sp = s + (s < end && *s == ';');
}
static void unescape(Buf *out, const char *s, int n) {
    for (const char *end = s + n; s < end;) {
        if (*s == '&') { s++; entity(out, &s, end); }
        else buf_ch(out, *s++);
    }
}
static bool attr_get(const Node *n, const char *name, Buf *out) {
    const char *s = n->s, *end = s + n->n;
    size_t want = strlen(name);
    out->n = 0;
    if (out->p) *out->p = 0;
    while (s < end) {
        while (s < end && ((u8)*s <= ' ' || *s == '/')) s++;
        const char *k = s;
        while (s < end && *s != '=' && (u8)*s > ' ' && *s != '/') s++;
        size_t kn = (size_t)(s - k);
        const char *v = s, *ve = s;
        while (s < end && (u8)*s <= ' ') s++;
        if (s < end && *s == '=') {
            s++;
            while (s < end && (u8)*s <= ' ') s++;
            if (s < end && (*s == '"' || *s == '\'')) {
                char q = *s++;
                v = s;
                while (s < end && *s != q) s++;
                ve = s;
                if (s < end) s++;
            } else {
                v = s;
                while (s < end && (u8)*s > ' ') s++;
                ve = s;
            }
        } else if (s == k) s++;
        if (kn == want && !strncasecmp(k, name, want)) { unescape(out, v, (int)(ve - v)); buf_add(out, "", 0); return true; }
    }
    return false;
}
// The value of a property in a style attribute; NULL if it is not there. Points into a buffer of its own
static const char *css_get(const char *style, const char *name, char out[96]) {
    size_t n = strlen(name);
    const char *found = NULL;
    for (const char *s = style; *s;) {
        while (*s == ' ' || *s == ';' || *s == '\n' || *s == '\t' || *s == '\r') s++;
        const char *k = s;
        while (*s && *s != ':' && *s != ';') s++;
        const char *ke = s;
        while (ke > k && (u8)ke[-1] <= ' ') ke--;
        if (*s != ':') continue;
        const char *v = ++s;
        for (char q = 0; *s && (q || *s != ';'); s++) if (q) { if (*s == q) q = 0; } else if (*s == '"' || *s == '\'') q = *s;
        if ((size_t)(ke - k) != n || strncasecmp(k, name, n)) continue;
        while ((u8)*v <= ' ' && v < s) v++;
        int len = (int)MIN(s - v, 95);
        while (len && (u8)v[len - 1] <= ' ') len--;
        for (int i = 0; i < len; i++) out[i] = v[i] >= 'A' && v[i] <= 'Z' ? (char)(v[i] + 32) : v[i];
        out[len] = 0;
        found = out;
    }
    return found;
}
static Color css_color(const char *s) { // 0: none, or one we cannot read
    static const struct { char name[12]; u32 c; } names[] = {
        {"black", 0}, {"white", 0xFFFFFF}, {"red", 0xFF0000}, {"green", 0x008000}, {"blue", 0x0000FF}, {"yellow", 0xFFFF00}, {"orange", 0xFFA500},
        {"gray", 0x808080}, {"grey", 0x808080}, {"silver", 0xC0C0C0}, {"maroon", 0x800000}, {"purple", 0x800080}, {"fuchsia", 0xFF00FF},
        {"magenta", 0xFF00FF}, {"lime", 0x00FF00}, {"olive", 0x808000}, {"navy", 0x000080}, {"teal", 0x008080}, {"aqua", 0x00FFFF}, {"cyan", 0x00FFFF},
        {"brown", 0xA52A2A}, {"pink", 0xFFC0CB}, {"gold", 0xFFD700}, {"darkred", 0x8B0000}, {"darkgreen", 0x006400}, {"darkblue", 0x00008B},
        {"dimgray", 0x696969}, {"darkgray", 0xA9A9A9}, {"lightgray", 0xD3D3D3}, {"tomato", 0xFF6347}, {"crimson", 0xDC143C}, {"indigo", 0x4B0082},
    };
    if (*s == '#') {
        int n = (int)strspn(s + 1, "0123456789abcdefABCDEF");
        u32 v = (u32)strtoul(s + 1, NULL, 16);
        if (n == 3) return 0xFF000000 | (v >> 8 & 15) * 0x110000 | (v >> 4 & 15) * 0x1100 | (v & 15) * 0x11;
        if (n == 6) return 0xFF000000 | v;
        return n == 8 && (v & 255) > 25 ? 0xFF000000 | v >> 8 : 0;
    }
    if (str_istarts(s, "rgb")) {
        const char *p = strchr(s, '(');
        float v[4] = {0, 0, 0, 1};
        for (int i = 0; p && i < 4; i++) {
            char *q;
            p++;
            while (*p == ' ' || *p == ',' || *p == '/') p++;
            v[i] = strtof(p, &q);
            if (q == p) { if (i < 3) return 0; v[3] = 1; break; }
            if (*q == '%') v[i] *= i < 3 ? 2.55f : 0.01f, q++;
            p = q - (*q && *q != ')' ? 0 : 1);
            if (*q == ')') { if (i < 2) return 0; break; }
        }
        for (int i = 0; i < 4; i++) if (!isfinite(v[i])) return 0;
        if (v[3] < 0.1f) return 0;
        return 0xFF000000 | (u32)CLAMP(v[0], 0, 255) << 16 | (u32)CLAMP(v[1], 0, 255) << 8 | (u32)CLAMP(v[2], 0, 255);
    }
    for (int i = 0; i < COUNT(names); i++) if (!strcasecmp(names[i].name, s)) return 0xFF000000 | names[i].c;
    return 0;
}
static float css_px(const char *s, float em) { // -1: not a length
    char *end;
    float v = strtof(s, &end);
    if (end == s || !isfinite(v)) return -1;
    if (!strncmp(end, "pt", 2)) v *= 4.0f / 3;
    else if (!strncmp(end, "em", 2) || !strncmp(end, "rem", 3)) v *= em;
    else if (*end == '%') v *= em / 100;
    return CLAMP(v, -10000, 10000);
}
static float css_size(const char *s) { // 0: the size of the text around it
    static const struct { char name[9]; float px; } names[] = {{"xx-small", 10}, {"x-small", 11}, {"small", 13}, {"medium", 0}, {"large", 18},
                                                               {"x-large", 24}, {"xx-large", 32}, {"smaller", 13}, {"larger", 18}};
    for (int i = 0; i < COUNT(names); i++) if (!strcmp(s, names[i].name)) return names[i].px;
    float v = css_px(s, 16);
    if (v <= 0 || (strstr(s, "em") && v == 16) || !strcmp(s, "100%")) return 0;
    return CLAMP(roundf(v * 10) / 10, 6, 96);
}

// ── Tree → paragraphs ───────────────────────────────────────────
typedef enum { SP_FOLD, SP_LINES, SP_KEEP } Spaces; // white-space: as ever; only line ends are kept; everything is
// ground: of the block, 0: the page. dark: a dark grey one that was not pasted along, which the colours on it were made for
typedef struct { Sty s; Color ground; int quote, lists, level, align; bool pre, ordered, rtl, dark; char count; Spaces spaces; ParaKind head; } Ctx; // count: Para.count of the list
typedef struct {
    Editor *e;
    Tree t;
    Paras out;
    Para *cur;
    int space, tab, row, col, item_start; // space: the style of a space that waits for the next word, -1: none
    bool wide;           // a cell of this table reaches over more columns than most tables have
    bool gap, paste, item, cut; // cut: it was too much. gap: a margin before the next paragraph. item: the next one carries the marker
    ParaKind item_kind;
    Buf a, b;
} In;

static bool nbsp_at(const char *s, int i, int n) { return i >= 0 && i + 1 < n && (u8)s[i] == 0xC2 && (u8)s[i + 1] == 0xA0; }
// Fixed spaces next to other spaces or at an edge only stand for spaces that HTML would swallow
static bool is_padding(const char *s, int n, int i) {
    bool before = !i || s[i - 1] == ' ' || s[i - 1] == '\n' || nbsp_at(s, i - 2, n);
    bool after = i + 2 >= n || s[i + 2] == ' ' || s[i + 2] == '\n' || nbsp_at(s, i + 2, n);
    return before || after;
}
static Para *spaces_plain(Para *p) {
    if (!memmem(p->s, (size_t)p->n, "\xC2\xA0", 2)) return p;
    Para *q = para_like(p);
    q->start = p->start;
    for (int k = 0, f = 0; k < p->nspan; f = p->span[k++].end)
        for (int i = f, t = p->span[k].end; i < t;) {
            bool pad = nbsp_at(p->s, i, p->n) && is_padding(p->s, p->n, i);
            int n = utf8_after(p->s, t, i) - i;
            para_add(q, pad ? " " : p->s + i, pad ? 1 : n, p->span[k].sty);
            i += n;
        }
    if (q->n == 1 && *q->s == ' ') { Para *z = para_like(q); z->start = q->start; para_unref(q); q = z; } // a line with only &nbsp; is an empty line
    para_unref(p);
    return q;
}
static void flush(In *in) {
    Para *p = in->cur;
    in->space = -1;
    if (!p) return;
    in->cur = NULL;
    if (p->n && p->s[p->n - 1] == '\n' && p->kind != P_CODE) { // the last <br> of a block only ends its line
        Para *q = para_cut(p, 0, p->n - 1);
        q->start = p->start;
        para_unref(p);
        p = q;
    }
    vec_push(&in->out, p->kind == P_CODE ? p : spaces_plain(p));
}
static Para *open_para(In *in, const Ctx *c, bool text) {
    if (in->cur) return in->cur;
    ParaKind kind = c->pre ? P_CODE : c->head;
    Para *last = in->out.n ? in->out.v[in->out.n - 1] : NULL;
    Para *p = para_new(kind);
    if (in->item) {
        if (kind == P_BODY) p->kind = (u8)in->item_kind, p->level = (u8)(c->lists - 1), p->start = in->item_start, p->count = in->item_kind == P_NUMBER ? c->count : 0;
        in->item = false;
        in->item_start = 0;
    } else if (kind == P_BODY) p->level = (u8)MIN(c->lists + c->level, 8);
    p->quote = (u8)c->quote;
    p->align = kind == P_CODE ? -1 : (i8)c->align;
    p->ground = kind == P_CODE ? 0 : c->ground;
    p->tab = in->tab; p->row = in->row; p->col = in->col;
    if (in->gap && text && last && p->kind == P_BODY && last->kind == P_BODY && !p->level && !last->level && last->quote == p->quote && same_cell(last, p) && last->n) {
        Para *blank = para_new(P_BODY);
        blank->quote = p->quote;
        blank->tab = p->tab; blank->row = p->row; blank->col = p->col;
        blank->ground = last->ground == p->ground ? p->ground : 0;
        vec_push(&in->out, blank);
    }
    in->gap = false;
    return in->cur = p;
}
static void in_break(In *in, const Ctx *c) {
    open_para(in, c, false);
    in->space = -1;
    if (!in->cur->n) in->cur->sty = sty_of(in->e, c->s);
    para_add(in->cur, "\n", 1, sty_of(in->e, c->s));
}
static void in_text(In *in, const Ctx *c, const char *s, int n) {
    in->a.n = 0;
    unescape(&in->a, s, n);
    int sty = sty_of(in->e, c->s);
    const char *p = in->a.p, *end = p + in->a.n;
    if (!in->a.n) return;
    if (c->pre) {
        while (p < end) {
            const char *q = p;
            while (q < end && *q != '\n' && *q != '\r') q++;
            Paras v = text_paras(in->e, p, (int)(q - p), open_para(in, c, true), sty);
            para_append(in->cur, v.v[0], 0, v.v[0]->n);
            paras_free(&v);
            if (q >= end) break;
            p = q + 1 + (*q == '\r' && q + 1 < end && q[1] == '\n');
            flush(in);
            open_para(in, c, true);
        }
        return;
    }
    if (c->spaces != SP_FOLD && !in->cur && memchr(p, '\n', in->a.n) && strspn(p, " \t\r\n\f") == in->a.n) return; // it only sets the source in lines
    while (p < end) {
        if (c->spaces != SP_FOLD && (*p == '\n' || *p == '\r')) {
            p += 1 + (*p == '\r' && p + 1 < end && p[1] == '\n');
            in_break(in, c);
            continue;
        }
        if (c->spaces == SP_KEEP && *p) {
            const char *q = p;
            while (q < end && *q && *q != '\n' && *q != '\r') q++;
            Para *to = open_para(in, c, true);
            Paras v = text_paras(in->e, p, (int)(q - p), to, sty);
            if (in->space >= 0) para_add(to, " ", 1, in->space);
            in->space = -1;
            for (int k = 0; k < v.n; k++) para_append(to, v.v[k], 0, v.v[k]->n);
            paras_free(&v);
            p = q;
            continue;
        }
        if (strchr(" \n\t\r\f", *p)) { // a NUL too
            if (in->cur && in->cur->n && in->cur->s[in->cur->n - 1] != '\n' && in->space < 0) in->space = sty;
            p++;
            continue;
        }
        const char *q = p;
        while (q < end && *q && !strchr(" \n\t\r\f", *q)) q++;
        Para *to = open_para(in, c, true);
        Paras v = text_paras(in->e, p, (int)(q - p), to, sty);
        for (int k = 0; k < v.n; k++) {
            if (!v.v[k]->n) continue;
            if (in->space >= 0 || k) para_add(to, " ", 1, k ? sty : in->space);
            in->space = -1;
            para_append(to, v.v[k], 0, v.v[k]->n);
        }
        paras_free(&v);
        p = q;
    }
}
static bool grey(Color c) { // black, white and the greys between: the colours of an ordinary page
    int r = c >> 16 & 255, g = c >> 8 & 255, b = c & 255;
    return MAX(r, MAX(g, b)) - MIN(r, MIN(g, b)) < 40;
}
float color_light(Color c) {
    float v[3];
    for (int i = 0; i < 3; i++) {
        float x = (float)(c >> (16 - 8 * i) & 255) / 255;
        v[i] = x <= .04045f ? x / 12.92f : powf((x + .055f) / 1.055f, 2.4f);
    }
    return .2126f * v[0] + .7152f * v[1] + .0722f * v[2];
}
static float contrast(Color a, Color b) {
    float x = color_light(a), y = color_light(b);
    return (MAX(x, y) + .05f) / (MIN(x, y) + .05f);
}
Color ink_readable(Color c, Color ground, float most) {
    const Color to = color_light(ground) < .3f ? 0xFFFFFFFF : 0xFF000000;
    for (int i = 0; i < 10 && contrast(c, ground) < most; i++) c = mix(c, to, .15f);
    return c;
}
#define CODE_GROUND 0xFFEEF1F4
enum { SEEN = 2, READS = 4 }; // contrast: below the first one words are as good as gone; what is mended gets the second
Color ink_out(const Para *p, const Sty *s) {
    if (s->pic) return s->color;
    Color ground = p->kind == P_CODE || s->flags & ST_CODE ? CODE_GROUND : s->back ? s->back : p->ground ? p->ground : 0xFFFFFFFF;
    Color ink = s->color ? s->color : s->link ? 0xFF0000EE : 0xFF000000; // what is not said is that in every program
    return contrast(ink, ground) < SEEN ? ink_readable(ink, ground, READS) : s->color;
}
static Color in_ink(const In *in, const Ctx *c, Color k) {
    if (!in->paste || !k || c->ground || c->s.back) return k; // on its own ground every colour is meant
    return grey(k) ? 0 : c->dark ? ink_readable(k, 0xFFFFFFFF, READS) : k;
}
static void in_ground(const In *in, Ctx *c, Color k) {
    if (!k) return; // nothing, or a picture: what lies behind it is seen
    const bool white = (k >> 16 & 255) >= 0xF8 && (k >> 8 & 255) >= 0xF8 && (k & 255) >= 0xF8, left = in->paste && grey(k);
    c->ground = white || left ? 0 : k;
    c->dark = !white && left && color_light(k) < .3f;
}
static void in_attr_ground(In *in, const Node *q, Ctx *c) { // bgcolor, also as "003366"
    if (!attr_get(q, "bgcolor", &in->b)) return;
    Color k = css_color(in->b.p);
    if (!k && in->b.n == 6) {
        char hex[8];
        snprintf(hex, sizeof hex, "#%s", in->b.p);
        k = css_color(hex);
    }
    in_ground(in, c, k);
}
static char count_of(const char *list, char was) { // list-style-type, or the attribute type, where big and small letters differ
    if (!strcmp(list, "a") || strstr(list, "lower-alpha") || strstr(list, "lower-latin")) return 'a';
    if (!strcmp(list, "A") || strstr(list, "upper-alpha") || strstr(list, "upper-latin")) return 'A';
    if (!strcmp(list, "i") || strstr(list, "lower-roman")) return 'i';
    if (!strcmp(list, "I") || strstr(list, "upper-roman")) return 'I';
    return !strcmp(list, "1") || strstr(list, "decimal") ? 0 : was;
}
static void in_style(In *in, Ctx *c, const char *style, bool block, bool heading) {
    char v[96];
    const char *s;
    if ((s = css_get(style, "background-color", v)) || (s = css_get(style, "background", v))) {
        Color k = css_color(s);
        if (block) in_ground(in, c, k);
        else {
            c->s.back = in->paste && k && grey(k) ? 0 : k;
            if (in->paste && k && grey(k) && !c->ground) c->dark = color_light(k) < .3f;
        }
    }
    if ((s = css_get(style, "list-style-type", v)) || (s = css_get(style, "list-style", v))) c->count = count_of(s, c->count);
    if ((s = css_get(style, "white-space", v))) c->spaces = str_starts(s, "pre-line") ? SP_LINES : str_starts(s, "pre") || str_starts(s, "break-spaces") ? SP_KEEP : SP_FOLD;
    if ((s = css_get(style, "text-align", v))) c->align = !strcmp(s, "center") ? 0 : (!strcmp(s, "right") && !c->rtl) || !strcmp(s, "end") ? 1 : -1;
    if ((s = css_get(style, "color", v))) {
        c->s.color = in_ink(in, c, css_color(s));
    }
    if (heading) return;
    if ((s = css_get(style, "font-weight", v))) {
        if (!strncmp(s, "bold", 4) || atoi(s) >= 600) c->s.flags |= ST_BOLD;
        else if (!strcmp(s, "normal") || (atoi(s) > 0 && atoi(s) < 600)) c->s.flags &= ~(u32)ST_BOLD;
    }
    if ((s = css_get(style, "font-style", v))) {
        if (!strcmp(s, "italic") || !strcmp(s, "oblique")) c->s.flags |= ST_ITALIC;
        else if (!strcmp(s, "normal")) c->s.flags &= ~(u32)ST_ITALIC;
    }
    if ((s = css_get(style, "text-decoration", v)) || (s = css_get(style, "text-decoration-line", v))) {
        if (strstr(s, "underline")) c->s.flags |= ST_UNDERLINE;
        if (strstr(s, "line-through")) c->s.flags |= ST_STRIKE;
        if (!strncmp(s, "none", 4)) c->s.flags &= ~(u32)(ST_UNDERLINE | ST_STRIKE);
    }
    if (!block && (s = css_get(style, "vertical-align", v))) {
        if (!strcmp(s, "super") || !strcmp(s, "sub") || !strcmp(s, "baseline")) c->s.flags &= ~(u32)(ST_SUP | ST_SUB);
        if (!strcmp(s, "super") || !strcmp(s, "sub")) { c->s.flags |= s[2] == 'p' ? ST_SUP : ST_SUB; return; } // small it is already
    }
    if (!in->paste && (s = css_get(style, "font-size", v))) c->s.size = css_size(s);
}
static bool looks_bordered(In *in, int i) { // a table with lines is data; one without may only be there for the layout
    if (attr_get(&in->t.v.v[i], "border", &in->b) && atoi(in->b.p ? in->b.p : "") > 0) return true;
    if (attr_get(&in->t.v.v[i], "style", &in->b) && strstr(in->b.p ? in->b.p : "", "border:")) return true;
    for (int k = in->t.v.v[i].first, n = 0; k >= 0 && n < 4; k = in->t.v.v[k].next, n++) {
        const Node *q = &in->t.v.v[k];
        if (q->tag == X_TBODY || q->tag == X_TR) { if (looks_bordered(in, k)) return true; }
        else if (q->tag == X_TD || q->tag == X_TH) return attr_get(q, "style", &in->b) && in->b.p && (strstr(in->b.p, "border:") || strstr(in->b.p, "border-"));
    }
    return false;
}
static void table_size(const Tree *t, int i, int depth, int *cols, bool *nested) {
    if (depth > DEPTH) return;
    int n = 0;
    for (int k = t->v.v[i].first; k >= 0; k = t->v.v[k].next) {
        Tag g = t->v.v[k].tag;
        if (g == X_TABLE) { *nested = true; continue; }
        if (g == X_TD || g == X_TH) { n++; *cols = MAX(*cols, n); }
        table_size(t, k, depth + 1, cols, nested);
    }
}
static void in_node(In *in, int i, Ctx c, int depth);
static void in_children(In *in, int i, const Ctx *c, int depth) {
    for (int k = in->t.v.v[i].first; k >= 0; k = in->t.v.v[k].next) in_node(in, k, *c, depth + 1);
}
// What a cell over several rows and columns covers: how many rows it still goes on, from here down; and its ground
typedef struct { int left; bool wide; Color ground; } Held;
enum { ROW_MOST = 1000, COL_MOST = 32 };
static void in_covered(In *in, int row, int col, int over, const Ctx *c, Color ground) {
    Para *p = para_new(P_BODY);
    p->tab = in->tab, p->row = row, p->col = col, p->over = (u8)over, p->quote = (u8)c->quote, p->ground = ground;
    vec_push(&in->out, p);
}
static int in_held(In *in, int row, int col, const Ctx *c, Held *held) { // the next column that is free
    for (; col < COL_MOST && held[col].left; col++) held[col].left--, in_covered(in, row, col, held[col].wide ? 3 : 1, c, held[col].ground);
    return col;
}
static void in_loose(In *in, int i, const Ctx *c, int depth) { // what stands in a table, but in no cell: every program shows it above
    for (int k = in->t.v.v[i].first; k >= 0; k = in->t.v.v[k].next) {
        const Node *q = &in->t.v.v[k];
        if (q->tag == X_TBODY || q->tag == X_TR) { if (depth < DEPTH + 8) in_loose(in, k, c, depth + 1); }
        else if (q->tag == X_NONE ? strspn(q->s, " \t\r\n\f") < (size_t)q->n : q->tag != X_TD && q->tag != X_TH) {
            in_node(in, k, *c, depth + 1);
            if (in->cur && in->cur->n && in->space < 0) in->space = sty_of(in->e, c->s); // it does not grow together with what stood elsewhere
        }
    }
}
static void in_rows(In *in, int i, const Ctx *around, int depth, int *row, float *weight) {
    Held held[COL_MOST + 1] = {0}; // nothing goes on from one part of a table into the next
    for (int r = in->t.v.v[i].first; r >= 0 && depth < DEPTH + 8; r = in->t.v.v[r].next) {
        Tag g = in->t.v.v[r].tag;
        Ctx own = *around;
        const Ctx *c = &own;
        if (g == X_TBODY || g == X_TR) {
            in_attr_ground(in, &in->t.v.v[r], &own);
            Buf style = {0};
            if (attr_get(&in->t.v.v[r], "style", &style)) in_style(in, &own, style.p, true, false);
            buf_free(&style);
        }
        if (g == X_TBODY) { in_rows(in, r, c, depth + 1, row, weight); continue; }
        if (g != X_TR && g != X_TD && g != X_TH) continue;
        int col = 0, last = r;
        if (*row == ROW_MOST) in->tab = ++in->e->next_tab, *row = 0, memset(held, 0, sizeof held); // it goes on in another one
        for (int d = g == X_TR ? in->t.v.v[r].first : r; d >= 0; d = in->t.v.v[d].next) {
            const Node *q = &in->t.v.v[d];
            char v[96];
            if (g != X_TR && part_of_table(q->tag)) break; // cells without a row are one, until the next begins
            last = d;
            if (q->tag != X_TD && q->tag != X_TH) continue;
            col = in_held(in, *row, col, c, held);
            const bool full = col >= COL_MOST; // then it stands in the last one with the others
            const bool taken = full && in->out.v[in->out.n - 1]->over;
            if (taken) para_unref(in->out.v[--in->out.n]); // which only another cell reached into
            in->row = *row;
            in->col = full ? COL_MOST - 1 : col;
            Ctx k = *c;
            if (q->tag == X_TH) k.s.flags |= ST_BOLD;
            const int asks = attr_get(q, "colspan", &in->b) && !full ? atoi(in->b.p) : 1, span = CLAMP(asks, 1, COL_MOST - col);
            in->wide |= asks > 8;
            int down = 1;
            if (attr_get(q, "rowspan", &in->b) && in->b.n) down = atoi(in->b.p) == 0 ? ROW_MOST : CLAMP(atoi(in->b.p), 1, ROW_MOST); // 0: to the end
            if (attr_get(q, "dir", &in->b)) k.rtl = str_ieq(in->b.p, "rtl"); // before align, which it turns
            if (attr_get(q, "align", &in->b)) k.align = str_ieq(in->b.p, "center") ? 0 : str_ieq(in->b.p, "right") && !k.rtl ? 1 : -1;
            const char *w = attr_get(q, "style", &in->b) ? css_get(in->b.p, "width", v) : NULL;
            if (taken && !*row) weight[COL_MOST - 2] += weight[COL_MOST - 1], weight[COL_MOST - 1] = 0; // of the one that reached into it
            for (int j = 0; !*row && (!full || taken) && w && strchr(w, '%') && j < span; j++) weight[in->col + j] = CLAMP(strtof(w, NULL), 0, 100) / (float)span;
            Buf style = {0};
            buf_str(&style, w || in->b.n ? in->b.p : "");
            in_attr_ground(in, q, &k);
            in_style(in, &k, style.p, true, false);
            buf_free(&style);
            int had = in->out.n;
            in_children(in, d, &k, depth + 1);
            flush(in);
            in->gap = false;
            in->item = false;
            if (in->out.n == had && (!full || taken)) { open_para(in, &k, false); flush(in); }
            if (full) continue;
            for (int j = 0; j < span && (!j || !held[col].left); j++, col++) {
                if (j) in_covered(in, *row, col, 2, c, k.ground);
                held[col] = (Held){down - 1, j > 0, k.ground};
            }
        }
        bool goes_on = col > 0;
        for (int k = 0; k < COL_MOST && !goes_on; k++) goes_on = held[k].left > 0;
        if (!goes_on) continue;
        while (col < COL_MOST) col = in_held(in, *row, col, c, held) + 1;
        ++*row;
        if (g != X_TR) r = last;
    }
}
// A column in which no cell begins is there only because one reaches over it: in a browser it has no width, here it would take as much room as the others, and
// with colspan=1000, which means "all of them", there would be no room for words (856)
static int columns_real(In *in, int first, float weight[COL_MOST]) {
    int to[COL_MOST] = {0}, n = 0;
    bool begins[COL_MOST] = {0};
    for (int k = first; k < in->out.n; k++) if (!(in->out.v[k]->over & 2)) begins[in->out.v[k]->col] = true;
    for (int k = 0; k < COL_MOST; k++) {
        to[k] = begins[k] ? n++ : -1;
        if (n && n - 1 < k) { if (begins[k]) weight[n - 1] = weight[k]; else weight[n - 1] += weight[k]; weight[k] = 0; }
    }
    int kept = first;
    for (int k = first; k < in->out.n; k++) {
        Para *p = in->out.v[k];
        if (to[p->col] < 0) { para_unref(p); continue; }
        p->col = to[p->col];
        in->out.v[kept++] = p;
    }
    in->out.n = kept;
    return n;
}
static void in_table(In *in, int i, Ctx *c, int depth) {
    int cols = 0, row = 0, was_row = in->row, was_col = in->col;
    bool nested = false;
    float weight[32] = {0};
    table_size(&in->t, i, 0, &cols, &nested);
    flush(in);
    c->align = -1;
    if (in->tab || nested || !cols || (cols == 1 && !looks_bordered(in, i))) { // only there for the layout, or in a cell: its text
        in_children(in, i, c, depth);
        flush(in);
        return;
    }
    in_loose(in, i, c, depth);
    flush(in);
    in->tab = ++in->e->next_tab;
    in->item = false;
    c->lists = c->level = 0;
    int first = in->out.n;
    in->wide = false;
    in_rows(in, i, c, depth, &row, weight);
    if (in->wide) cols = MAX(cols, columns_real(in, first, weight)); // a few, as in a table of ours, are left as they are
    float sum = 0;
    int none = 0;
    for (int k = 0; k < cols && k < 32; k++) { sum += weight[k]; none += weight[k] <= 0; }
    for (int k = 0; k < cols && k < 32; k++) if (weight[k] <= 0 && sum > 0 && sum < 100) weight[k] = (100 - sum) / (float)none; // the others share what is left
    for (int k = first; k < in->out.n; k++) in->out.v[k]->mirror = c->rtl;
    for (int k = first; k < in->out.n && !in->out.v[k]->row; k++) in->out.v[k]->weight = weight[in->out.v[k]->col];
    in->tab = 0;
    in->row = was_row;
    in->col = was_col;
}
static void in_picture(In *in, const Node *q, const Ctx *c) {
    char v[96];
    float w = -1, h = -1;
    if (!in->e->rich || !attr_get(q, "src", &in->a) || !in->a.n) return;
    if (attr_get(q, "width", &in->b)) w = css_px(in->b.p, 0);
    if (attr_get(q, "height", &in->b)) h = css_px(in->b.p, 0);
    if (attr_get(q, "style", &in->b)) {
        const char *s = css_get(in->b.p, "width", v);
        if (s && !strchr(s, '%') && css_px(s, 16) > 0) w = css_px(s, 16);
        s = css_get(in->b.p, "height", v);
        if (s && !strchr(s, '%') && css_px(s, 16) > 0) h = css_px(s, 16);
    }
    if ((w >= 0 && w <= 2) || (h >= 0 && h <= 2)) return; // counts readers, shows nothing
    if (!str_istarts(in->a.p, "cid:") && !str_istarts(in->a.p, "data:image/") && !str_istarts(in->a.p, "https://") && !str_istarts(in->a.p, "http://")) return;
    attr_get(q, "alt", &in->b);
    Sty s = sty_plain();
    s.link = c->s.link;
    s.pic = pic_of(in->e, in->a.p, in->b.p ? in->b.p : "", w > 0 && h > 0 ? w : 0, w > 0 && h > 0 ? h : 0);
    s.pic_w = w > 0 ? CLAMP(roundf(w), 8, 4000) : 0;
    Para *p = open_para(in, c, true);
    if (in->space >= 0) para_add(p, " ", 1, in->space);
    in->space = -1;
    para_add(p, OBJ, 3, sty_of(in->e, s));
}
// The marker that Word has written out: "3.", "b)", "iv." or a dot. False: it is no number
static bool words_marker(In *in, int at, int depth, char *count, int *number_) {
    const Node *q = &in->t.v.v[at];
    if (depth > DEPTH) return false;
    if (q->tag != X_NONE && attr_get(q, "style", &in->b) && in->b.p && strstr(in->b.p, "mso-list:Ignore")) {
        for (int k = q->first; k >= 0; k = in->t.v.v[k].next) {
            const Node *t = &in->t.v.v[k];
            if (t->tag != X_NONE) continue;
            const char *s = t->s, *end = s + t->n;
            while (s < end && ((u8)*s <= ' ' || *s == '(')) s++;
            for (const char *d; (d = memchr(s, '.', (size_t)(end - s))) && d + 1 < end && d[1] >= '0' && d[1] <= '9';) s = d + 1; // 2.1.3: the last one counts here
            const char *w = s;
            while (s < end && ((*s >= '0' && *s <= '9') || ((*s | 32) >= 'a' && (*s | 32) <= 'z'))) s++;
            if (s == w || s - w > 8 || s >= end || !strchr(".)", *s)) return false;
            *count = 0, *number_ = 0;
            if (*w <= '9') { for (; w < s && *number_ < START_MOST / 10; w++) if (*w <= '9') *number_ = *number_ * 10 + *w - '0'; return *number_ > 0; }
            static const char kinds[] = "iIaA"; // i, v, x: first as a roman one
            for (int c = 0; c < 4; c++) for (int n = 1; n < 100; n++) {
                char t2[32];
                text_count(kinds[c], n, t2);
                if (strlen(t2) == (size_t)(s - w) && !memcmp(t2, w, (size_t)(s - w))) { *count = kinds[c], *number_ = n; return true; }
            }
            return false;
        }
        return false;
    }
    for (int k = q->first; k >= 0; k = in->t.v.v[k].next) if (words_marker(in, k, depth + 1, count, number_)) return true;
    return false;
}
static bool no_margin(const char *style) { // above and below
    char v[96];
    const char *s = css_get(style, "margin", v);
    if (s) { // top, right, bottom, left; what is missing is as opposite
        float m[3] = {0, 0, -1};
        int n = 0;
        for (; *s && n < 3; n++) {
            m[n] = css_px(s, 16);
            while (*s && *s != ' ') s++;
            while (*s == ' ') s++;
        }
        return m[0] == 0 && (n < 3 || m[2] == 0);
    }
    s = css_get(style, "margin-bottom", v);
    if (!s) s = css_get(style, "margin-top", v);
    return s && css_px(s, 16) == 0;
}
static void in_node(In *in, int i, Ctx c, int depth) {
    const Node *q = &in->t.v.v[i];
    char v[96];
    if (depth > DEPTH + 8 || (in->cut |= in->out.n > PARAS)) return;
    if (q->tag == X_NONE) { in_text(in, &c, q->s, q->n); return; }
    if (q->tag == X_SKIP || q->tag == X_VOID) return;
    Buf style = {0};
    attr_get(q, "style", &style);
    if (!style.p) buf_str(&style, "");
    const char *s = css_get(style.p, "display", v);
    if ((s && !strcmp(s, "none")) || strstr(style.p, "mso-list:Ignore") || strstr(style.p, "mso-hide:all")) { buf_free(&style); return; }
    bool heading = q->tag >= X_H1 && q->tag <= X_H3, block = is_block(q->tag);
    if (q->tag == X_MARK) c.s.back = 0xFFFFF176;
    const Sty around = c.s;
    const char *dir = css_get(style.p, "direction", v);
    if (dir || attr_get(q, "dir", &in->b)) c.rtl = str_ieq(dir ? dir : in->b.p, "rtl");
    if (block) in_attr_ground(in, q, &c);
    in_style(in, &c, style.p, block, heading);
    if (block && attr_get(q, "align", &in->b)) c.align = str_ieq(in->b.p, "center") ? 0 : str_ieq(in->b.p, "right") && !c.rtl ? 1 : -1;
    switch (q->tag) {
    case X_B: if (!css_get(style.p, "font-weight", v)) c.s.flags |= ST_BOLD; break;
    case X_I: if (!css_get(style.p, "font-style", v)) c.s.flags |= ST_ITALIC; break;
    case X_U: c.s.flags |= ST_UNDERLINE; break;
    case X_S: c.s.flags |= ST_STRIKE; break;
    case X_SUP: case X_SUB: c.s.flags = (c.s.flags & ~(u32)(ST_SUP | ST_SUB)) | (q->tag == X_SUP ? ST_SUP : ST_SUB), c.s.size = around.size; break;
    case X_CODE: 
        c.s = around; // its own look is ours to give
        if (!c.pre) c.s.flags |= ST_CODE;
        break;
    case X_A:
        if (attr_get(q, "href", &in->b) && link_safe(in->b.p) && in->b.p[0] != '#') {
            c.s.link = link_of(in->e, in->b.p);
            if (c.s.back == around.back) c.s.color = around.color; // but a button is read on its own ground
            c.s.flags = (c.s.flags & ~(u32)ST_UNDERLINE) | (around.flags & ST_UNDERLINE);
        }
        break;
    case X_FONT:
        if (attr_get(q, "color", &in->b)) { Color k = in_ink(in, &c, css_color(in->b.p)); if (k) c.s.color = k; }
        if (attr_get(q, "size", &in->b) && !in->paste) c.s.size = ((float[]){0, 11, 13, 0, 18, 24, 32, 48})[CLAMP(atoi(in->b.p), 0, 7)];
        break;
    case X_IMG: in_picture(in, q, &c); break;
    case X_BR:
        if (c.pre) { open_para(in, &c, true); flush(in); open_para(in, &c, true); break; }
        in_break(in, &c);
        break;
    case X_HR:
        flush(in);
        open_para(in, &c, false)->kind = P_RULE;
        in->cur->level = 0;
        in->cur->align = -1;
        flush(in);
        break;
    case X_TABLE: in_table(in, i, &c, depth); break;
    default: break;
    }
    if (q->tag == X_IMG || q->tag == X_BR || q->tag == X_HR || q->tag == X_TABLE) { buf_free(&style); return; }
    if (!block) { buf_free(&style); in_children(in, i, &c, depth); return; }

    flush(in);
    bool gap = q->tag == X_P && !no_margin(style.p) && !c.lists;
    if (gap && attr_get(q, "class", &in->b) && str_starts(in->b.p, "Mso")) gap = false;
    if (gap) in->gap = true;
    s = css_get(style.p, "margin-left", v);
    if (c.rtl && (!s || css_px(s, 16) == 0)) s = css_get(style.p, "margin-right", v);
    if (s && (q->tag == X_BLOCK || q->tag == X_P)) c.level = CLAMP(c.level + (int)roundf(css_px(s, 16) / 24), 0, 8);
    const char *mso = strstr(style.p, "mso-list:");
    int had = in->out.n;
    switch (q->tag) {
    case X_H1: case X_H2: case X_H3: c.head = q->tag == X_H1 ? P_H1 : q->tag == X_H2 ? P_H2 : P_H3; c.level = 0; break;
    case X_CENTER: c.align = 0; break;
    case X_DD: c.level = MIN(c.level + 1, 8); break;
    case X_PRE: c.pre = true; c.s = sty_plain(); break;
    case X_BLOCKQUOTE:
        s = css_get(style.p, "border", v);
        if (s && (!strcmp(s, "none") || !strcmp(s, "0"))) c.level = MIN(c.level + 1, 8); // some programs indent with it
        else c.quote = MIN(c.quote + 1, 8), c.lists = c.level = 0, in->item = false;
        break;
    case X_UL: case X_OL:
        c.lists = MIN(c.lists + 1, 8);
        c.ordered = q->tag == X_OL;
        in->item = false;
        in->item_start = c.ordered && attr_get(q, "start", &in->b) ? CLAMP(atoi(in->b.p), 0, START_MOST) : 0;
        if (in->item_start == 1) in->item_start = 0;
        if (!css_get(style.p, "list-style-type", v)) c.count = c.ordered && attr_get(q, "type", &in->b) ? count_of(in->b.p, 0) : 0;
        break;
    case X_LI:
        if (!c.lists) c.lists = 1;
        in->item = true;
        in->item_kind = c.ordered ? P_NUMBER : P_BULLET;
        c.level = 0;
        if (c.ordered && attr_get(q, "type", &in->b)) c.count = count_of(in->b.p, c.count);
        if (c.ordered && attr_get(q, "value", &in->b) && atoi(in->b.p) > 0) in->item_start = JUMP | CLAMP(atoi(in->b.p), 1, START_MOST);
        break;
    default: break;
    }
    if (mso && !c.lists) { // a list as Word writes it: paragraphs that only look like items
        const char *l = strstr(mso, "level");
        c.lists = l ? CLAMP(atoi(l + 5), 1, 8) : 1;
        c.level = 0;
        in->item = true;
        in->item_kind = P_BULLET;
        int no = 0;
        if (words_marker(in, i, 0, &c.count, &no)) {
            const Para *was = NULL; // "i." behind an "h." is no roman one
            for (int k = in->out.n; k-- > 0 && is_list(in->out.v[k]) && !was;) if (in->out.v[k]->level == c.lists - 1) was = in->out.v[k];
            if ((c.count | 32) == 'i' && was && (was->count | 32) == 'a') {
                char t[32];
                text_count(c.count, no, t);
                if (!t[1]) no = (t[0] | 32) - 'a' + 1, c.count = was->count;
            }
            in->item_kind = P_NUMBER;
            in->item_start = JUMP | no;
        }
    }
    buf_free(&style);
    if (q->tag == X_PRE && in->t.v.v[i].first >= 0) { // the line end right behind <pre> and the last one do not count
        Node *f = &in->t.v.v[in->t.v.v[i].first];
        if (f->tag == X_NONE && f->n && *f->s == '\n') f->s++, f->n--;
        in_children(in, i, &c, depth);
        if (in->cur && !in->cur->n && in->out.n > had) { para_unref(in->cur); in->cur = NULL; }
        else open_para(in, &c, false);
    } else in_children(in, i, &c, depth);
    if (q->tag == X_LI && in->item) open_para(in, &c, false); // an empty item
    if (q->tag == X_LI || mso) in->item = false;
    flush(in);
    if (gap) in->gap = true;
}
Paras html_parse(Editor *e, const char *s, int n, bool paste, bool *whole) {
    Buf wide = {0};
    if (n < 0) n = s ? (int)strlen(s) : 0;
    if (n >= 4 && ((u8)s[0] == 0xFF || !s[1])) { // some programs hand over UTF-16
        for (int i = (u8)s[0] == 0xFF ? 2 : 0; i + 1 < n; i += 2) {
            u32 c = (u8)s[i] | (u32)(u8)s[i + 1] << 8;
            if (c >= 0xD800 && c < 0xDC00 && i + 3 < n) {
                u32 d = (u8)s[i + 2] | (u32)(u8)s[i + 3] << 8;
                if (d >= 0xDC00 && d < 0xE000) c = 0x10000 + ((c - 0xD800) << 10) + (d - 0xDC00), i += 2;
            }
            if (c) buf_utf8(&wide, c);
        }
        s = wide.p ? wide.p : "";
        n = (int)wide.n;
    }
    In in = {.e = e, .space = -1, .paste = paste};
    Ctx c = {.s = sty_plain(), .align = -1, .head = P_BODY};
    in.cut = !tree_parse(&in.t, s, s + n);
    in_children(&in, 0, &c, 0);
    flush(&in);
    vec_free(&in.t.v);
    buf_free(&in.a);
    buf_free(&in.b);
    buf_free(&wide);
    table_fill(&in.out);
    if (whole) *whole = !in.cut;
    return in.out;
}

// ── Paragraphs → HTML ───────────────────────────────────────────
#define CELL "border:1px solid #c5ccd6;padding:6px 10px;vertical-align:top"
static void esc(Buf *out, const char *s, int n) {
    for (int i = 0; i < n; i++) switch (s[i]) {
        case '&': buf_str(out, "&amp;"); break;
        case '<': buf_str(out, "&lt;"); break;
        case '>': buf_str(out, "&gt;"); break;
        case '"': buf_str(out, "&quot;"); break;
        default: buf_ch(out, s[i]);
    }
}
static void num(Buf *out, float v) { // 14 or 14.5, whatever the locale
    int t = (int)roundf(v * 10);
    buf_fmt(out, "%d", t / 10);
    if (t % 10) buf_fmt(out, ".%d", abs(t % 10));
}
enum { K_A, K_SPAN, K_B, K_I, K_U, K_S, K_CODE, K_SUP, K_SUB, K_N };
static void picture_out(Editor *e, const Sty *s, Buf *out) {
    const Picture *p = &e->pics.v[s->pic];
    buf_str(out, "<img src=\"");
    esc(out, p->src, (int)strlen(p->src));
    buf_str(out, "\" alt=\"");
    esc(out, p->alt, (int)strlen(p->alt));
    buf_str(out, "\"");
    if (s->pic_w > 0) buf_fmt(out, " width=\"%d\"", (int)s->pic_w);
    if (!p->im && s->pic_w > 0 && p->w > 0) buf_fmt(out, " height=\"%d\"", (int)roundf(s->pic_w * p->h / p->w));
    buf_str(out, p->im || p->w <= 0 ? " style=\"max-width:100%;height:auto\">" : " style=\"max-width:100%\">");
}
static const char *const tag_name[K_N] = {"a", "span", "b", "i", "u", "s", "code", "sup", "sub"};
typedef struct { int open[K_N], n; Sty is; } Tags; // which are open, outermost first, and for what
static void tags_down(Buf *out, Tags *t, int n) { while (t->n > n) buf_fmt(out, "</%s>", tag_name[t->open[--t->n]]); }
static void tags_to(Editor *e, Buf *out, Tags *t, const Sty *s, bool code) {
    static const u32 flag[K_N] = {0, 0, ST_BOLD, ST_ITALIC, ST_UNDERLINE, ST_STRIKE, ST_CODE, ST_SUP, ST_SUB};
    const Sty *o = &t->is;
    bool want[K_N];
    for (int i = 0; i < K_N; i++) want[i] = i == K_A ? s->link : i == K_SPAN ? s->color || s->back || s->size > 0 : (s->flags & flag[i]) && !(code && i == K_CODE);
    int keep = 0;
    while (keep < t->n && want[t->open[keep]] && (t->open[keep] != K_A || s->link == o->link) &&
           (t->open[keep] != K_SPAN || (s->color == o->color && s->back == o->back && s->size == o->size))) want[t->open[keep++]] = false;
    tags_down(out, t, keep);
    for (int i = 0; i < K_N; i++) {
        if (!want[i]) continue;
        t->open[t->n++] = i;
        if (i == K_A) {
            const char *url = e->links.v[s->link];
            buf_str(out, "<a href=\"");
            esc(out, url, (int)strlen(url));
            buf_str(out, "\">");
        } else if (i == K_SPAN) {
            buf_str(out, "<span style=\"");
            if (s->color) buf_fmt(out, "color:#%06x%s", s->color & 0xFFFFFF, s->back || s->size > 0 ? ";" : "");
            if (s->back) buf_fmt(out, "background-color:#%06x%s", s->back & 0xFFFFFF, s->size > 0 ? ";" : "");
            if (s->size > 0) { buf_str(out, "font-size:"); num(out, s->size); buf_str(out, "px"); }
            buf_str(out, "\">");
        } else if (i == K_CODE) buf_str(out, "<code style=\"font-family:monospace;background-color:#eef1f4;border-radius:3px;padding:1px 4px\">");
        else buf_fmt(out, "<%s>", tag_name[i]);
    }
    t->is = *s;
}
static void inline_out(Editor *e, const Para *p, Buf *out) {
    Tags t = {.is = sty_plain()};
    bool code = p->kind == P_CODE, was_space = true;
    if (!code && (str_eq(p->s, " ") || str_eq(p->s, "\xC2\xA0"))) { buf_str(out, "<br>"); return; }
    for (int k = 0, f = 0; k < p->nspan; f = p->span[k++].end) {
        Sty told = STY(e, p->span[k].sty);
        const Sty *s = &told;
        told.color = ink_out(p, s);
        for (int i = f, n, end = p->span[k].end; i < end; i += n) {
            n = utf8_after(p->s, end, i) - i;
            if (code && p->s[i] == '\n') { tags_down(out, &t, 0); buf_ch(out, '\n'); continue; } // as if it were two paragraphs
            if (i == f || !t.n) tags_to(e, out, &t, s, code);
            if (s->pic) { picture_out(e, s, out); was_space = false; }
            else if (code) esc(out, p->s + i, n);
            else if (p->s[i] == '\n') { buf_str(out, "<br>"); was_space = true; }
            else if (p->s[i] == ' ' || (nbsp_at(p->s, i, p->n) && is_padding(p->s, p->n, i))) { // every space is meant
                bool fixed = was_space || i + n >= p->n || p->s[i + n] == '\n';
                buf_str(out, fixed ? "&nbsp;" : " ");
                was_space = !fixed;
            } else if (nbsp_at(p->s, i, p->n)) { buf_str(out, "&nbsp;"); was_space = false; }
            else { esc(out, p->s + i, n); was_space = false; }
        }
    }
    tags_down(out, &t, 0);
    if (!code && (!p->n || p->s[p->n - 1] == '\n')) buf_str(out, "<br>");
}
static void css_add(Buf *css, const char *what) { buf_fmt(css, "%s%s", css->n ? ";" : "", what); }
static void css_align(Buf *css, int align, bool rtl, int around) { // around: what it would have without
    if (align != around) css_add(css, align < 0 ? rtl ? "text-align:right" : "text-align:left" : align ? "text-align:right" : "text-align:center");
}
static void css_ground(Buf *css, Color ground, Color around) {
    char s[40];
    snprintf(s, sizeof s, "background-color:#%06x", ground ? ground & 0xFFFFFF : 0xFFFFFF);
    if (ground != around) css_add(css, s);
}
static void style_out(Buf *out, Buf *css) {
    if (css->n) buf_fmt(out, " style=\"%s\"", css->p);
    css->n = 0;
}
void list_numbers(const Paras *v, int from, int to, int *out) {
    int count[9] = {0}; // the last number in every open list, 0: none open
    for (int i = from; i < to; i++) {
        const Para *p = v->v[i], *q = i > from ? v->v[i - 1] : NULL;
        out[i - from] = 0;
        int keep = p->kind == P_NUMBER ? p->level + 1 : is_list(p) || p->kind == P_BODY ? p->level : 0;
        if (!q || !same_cell(p, q) || q->quote != p->quote) keep = 0;
        for (int k = keep; k < 9; k++) count[k] = 0;
        if (p->kind != P_NUMBER) continue;
        const int say = p->start & ~JUMP;
        out[i - from] = count[p->level] = count[p->level] && !(p->start & JUMP && say) ? count[p->level] + 1 : say > 0 ? say : 1;
    }
}
// align, ground, rtl: of the open item of a list; under, turned: of the cell that all of it stands in; lists: which way a list as a whole runs
typedef struct { int quote, depth; bool number[9], item[9]; char count[9]; int align[9], last[9]; Color under, ground[9]; bool turned, rtl[9], lists[9]; } OutState;
static bool turned_around(const OutState *o, int depth) {
    while (depth > 0 && !o->item[depth - 1]) depth--;
    return depth ? o->rtl[depth - 1] : o->turned;
}
// Which way a paragraph runs, as the editor sets it by its first letter. What has none (a number, a date) runs as what is around it
bool turns(const Para *p, bool around) {
    if (text_base_dir(p->s, p->n) > 0) return true;
    if (!around || p->kind == P_CODE) return false;
    for (const char *s = p->s, *end = s + p->n; s < end;) if (cp_is_word(utf8_next(&s, end)) && (u8)s[-1] > '9') return false;
    return true;
}
static void turn_out(Buf *out, bool rtl, bool around) { if (rtl != around) buf_str(out, rtl ? " dir=\"rtl\"" : " dir=\"ltr\""); } // said outright: not every program knows "auto"
static int align_of(const Para *p, bool rtl) { return rtl && p->align == 1 ? -1 : p->align; } // where it stands anyway
static Color ground_around(const OutState *o, int depth) {
    while (depth > 0 && !o->item[depth - 1]) depth--;
    return depth ? o->ground[depth - 1] : o->under;
}

static int align_around(const OutState *o, int depth) { // what the nearest open item hands on
    while (depth > 0 && !o->item[depth - 1]) depth--;
    return depth ? o->align[depth - 1] : -1;
}
static void lists_down(Buf *out, OutState *o, int depth) { // closes lists until `depth` are open
    while (o->depth > depth) {
        o->depth--;
        if (o->item[o->depth]) buf_str(out, "</li>");
        buf_str(out, o->number[o->depth] ? "</ol>" : "</ul>");
    }
}
static void quotes_to(Buf *out, OutState *o, int quote) {
    if (o->quote != quote) lists_down(out, o, 0);
    for (; o->quote > quote; o->quote--) buf_str(out, "</blockquote>\n");
    for (; o->quote < quote; o->quote++) // not type="cite": that says the words of somebody else, and letter_join would take the formatting of the whole letter away
        buf_str(out, "<blockquote style=\"margin:0;padding-left:14px;border-left:2px solid #c5ccd6\">\n");
}
static void cell_out(Editor *e, const Paras *v, int from, int to, int around, Color under, bool turned, Buf *out);
static Color cell_ground(const Paras *v, int from, int to) { // 0: its paragraphs do not have the same
    for (int i = from; i < to; i++) if (v->v[i]->ground != v->v[from]->ground) return 0;
    return v->v[from]->ground;
}
// How far a cell goes, over those that are there only to be covered by it. One that has got words of its own stands for itself
// at: the first paragraph of each, -1 when it has been written with another. hollow: no cell begins in that row: it would be gone when it is read again
typedef struct { int *at, rows, cols; bool *hollow; } Cells;
static bool covered(const Paras *v, const Cells *c, int row, int col, int over) {
    if (row >= c->rows || col >= c->cols || c->at[row * c->cols + col] < 0 || c->hollow[row]) return false;
    const int i = c->at[row * c->cols + col];
    const Para *p = v->v[i];
    return p->over == over && !p->n && p->kind == P_BODY && !(i + 1 < v->n && same_cell(p, v->v[i + 1])); // words may stand in its second line (855)
}
static void cell_reach(const Paras *v, Cells *c, int row, int col, int *down, int *right) {
    *down = *right = 1;
    if (v->v[c->at[row * c->cols + col]]->over) return;
    while (covered(v, c, row, col + *right, 2)) ++*right;
    for (bool all = true; all;) {
        all = covered(v, c, row + *down, col, 1);
        for (int k = 1; k < *right && all; k++) all = covered(v, c, row + *down, col + k, 3);
        if (all) ++*down;
    }
    for (int r = 0; r < *down; r++) for (int k = 0; k < *right; k++) if (r || k) c->at[(row + r) * c->cols + col + k] = -1;
}
static Cells cells_of(const Paras *v, int from, int end, int rows, int cols) {
    Cells cells = {.rows = rows, .cols = cols};
    cells.at = xcalloc((size_t)(rows * cols), sizeof *cells.at);
    cells.hollow = xmalloc((size_t)rows);
    memset(cells.hollow, 1, (size_t)rows);
    for (int i = end; i-- > from;) cells.at[v->v[i]->row * cols + v->v[i]->col] = i, cells.hollow[v->v[i]->row] &= v->v[i]->over && !v->v[i]->n;
    return cells;
}
int *table_cells(const Paras *v, int from, int end, int rows, int cols) {
    Cells cells = cells_of(v, from, end, rows, cols);
    int *of = xmalloc((size_t)(rows * cols) * sizeof *of);
    for (int i = 0; i < rows * cols; i++) of[i] = i;
    for (int i = 0; i < rows * cols; i++) {
        int down, right;
        if (cells.at[i] < 0 || v->v[cells.at[i]]->over) continue;
        cell_reach(v, &cells, i / cols, i % cols, &down, &right);
        for (int r = 0; r < down; r++) for (int k = 0; k < right; k++) of[i + r * cols + k] = i;
    }
    free(cells.at), free(cells.hollow);
    return of;
}
static void table_out(Editor *e, const Paras *v, int from, int end, int quote, Buf *out) {
    int cols = 1;
    float sum = 0, part[32] = {0};
    bool given = true;
    for (int i = from; i < end; i++) {
        const Para *p = v->v[i];
        cols = MAX(cols, p->col + 1);
        if (!p->row && p->col < 32 && (i == from || !same_cell(p, v->v[i - 1]))) part[p->col] = p->weight, sum += p->weight, given = given && p->weight > 0;
    }
    buf_fmt(out, "<table%s style=\"border-collapse:collapse;width:100%%;margin:8px 0\">\n", v->v[from]->mirror ? " dir=\"rtl\"" : "");
    Cells cells = cells_of(v, from, end, v->v[end - 1]->row + 1, cols);
    for (int i = from; i < end;) {
        const Para *p = v->v[i];
        int j = i;
        while (j < end && same_cell(v->v[j], p)) j++;
        if (!p->col) buf_str(out, "<tr>");
        if (cells.at[p->row * cols + p->col] >= 0) {
            int down, right;
            Color ground = cell_ground(v, i, j);
            cell_reach(v, &cells, p->row, p->col, &down, &right);
            buf_str(out, "<td");
            if (right > 1) buf_fmt(out, " colspan=\"%d\"", right);
            if (down > 1) buf_fmt(out, " rowspan=\"%d\"", down);
            const bool mirror = v->v[from]->mirror, rtl = turns(p, mirror);
            turn_out(out, rtl, mirror);
            buf_str(out, " style=\"" CELL);
            if (ground) buf_fmt(out, ";background-color:#%06x", ground & 0xFFFFFF);
            if (!p->row) {
                float w = 0;
                for (int k = 0; k < right; k++) w += !given || p->col + k >= 32 ? 100.0f / (float)cols : fabsf(sum - 100) < 1 ? part[p->col + k] : part[p->col + k] * 100 / sum;
                buf_str(out, ";width:"), num(out, w), buf_str(out, "%");
            }
            buf_str(out, "\">");
            cell_out(e, v, i, j, quote, ground, rtl, out);
            buf_str(out, "</td>");
        }
        if (j >= end || v->v[j]->row != p->row) buf_str(out, "</tr>\n");
        i = j;
    }
    free(cells.at), free(cells.hollow);
    buf_str(out, "</table>\n");
}
static void blocks_out(Editor *e, const Paras *v, int from, int to, bool cells, Color under, bool turned, Buf *out) {
    OutState o = {.under = under, .turned = turned};
    Buf css = {0};
    int *no = xcalloc((size_t)(to - from), sizeof *no);
    list_numbers(v, from, to, no);
    for (int i = from; i < to; i++) {
        const Para *p = v->v[i];
        if (p->tab && !cells) {
            int end = i;
            while (end < to && v->v[end]->tab == p->tab) end++;
            int quote = table_quote(v->v + i, end - i);
            quotes_to(out, &o, quote);
            lists_down(out, &o, 0);
            table_out(e, v, i, end, quote, out);
            i = end - 1;
            continue;
        }
        quotes_to(out, &o, p->quote);
        if (is_list(p)) {
            int d = p->level + 1;
            lists_down(out, &o, d);
            if (o.depth == d && (o.number[d - 1] != (p->kind == P_NUMBER) || o.count[d - 1] != p->count)) lists_down(out, &o, d - 1);
            bool fresh = o.depth < d;
            while (o.depth < d) {
                const bool above = turned_around(&o, o.depth), way = turns(p, above);
                o.number[o.depth] = p->kind == P_NUMBER;
                o.count[o.depth] = p->count;
                o.lists[o.depth] = way;
                o.item[o.depth++] = false;
                buf_str(out, p->kind == P_NUMBER ? "<ol" : "<ul");
                if (p->count) buf_fmt(out, " type=\"%c\"", p->count);
                if (o.depth == d && no[i - from] > 1) buf_fmt(out, " start=\"%d\"", no[i - from]);
                turn_out(out, way, above);
                buf_str(out, way ? " style=\"margin:0;padding-left:0;padding-right:24px\">" : " style=\"margin:0;padding-left:24px\">");
            }
            if (!fresh && o.item[d - 1]) buf_str(out, "</li>\n");
            buf_str(out, "<li");
            if (!fresh && p->kind == P_NUMBER && no[i - from] != o.last[d - 1] + 1) buf_fmt(out, " value=\"%d\"", no[i - from]);
            const bool rtl = turns(p, o.lists[d - 1]);
            const int align = align_of(p, rtl);
            turn_out(out, rtl, o.lists[d - 1]);
            if (rtl != o.lists[d - 1]) css_add(&css, rtl ? "margin-right:24px" : "margin-left:24px"); // room for its marker: that of the list is on the other side
            css_align(&css, align, rtl, align_around(&o, d - 1));
            css_ground(&css, p->ground, ground_around(&o, d - 1));
            style_out(out, &css);
            buf_str(out, ">");
            o.item[d - 1] = true;
            o.align[d - 1] = align;
            o.ground[d - 1] = p->ground;
            o.rtl[d - 1] = rtl;
            o.last[d - 1] = no[i - from];
            inline_out(e, p, out);
            continue;
        }
        bool within = p->kind == P_BODY && p->level && p->level <= o.depth && o.item[p->level - 1]; // goes on inside a list item
        lists_down(out, &o, within ? p->level : 0);
        if (p->kind == P_RULE) buf_str(out, "<hr style=\"border:0;border-top:1px solid #c5ccd6;margin:12px 0\">\n");
        else if (p->kind == P_CODE) {
            buf_str(out, "<pre style=\"margin:8px 0;padding:10px 12px;background-color:#eef1f4;border-radius:6px;font-family:monospace;font-size:13px;white-space:pre-wrap\">");
            if (!p->n || *p->s == '\n') buf_ch(out, '\n');
            for (;; i++) {
                inline_out(e, v->v[i], out);
                if (i + 1 >= to || v->v[i + 1]->kind != P_CODE || v->v[i + 1]->quote != p->quote || !same_cell(v->v[i + 1], p)) break;
                buf_ch(out, '\n');
            }
            const Para *z = v->v[i];
            if (z->n ? z->s[z->n - 1] == '\n' : z != p) buf_ch(out, '\n');
            buf_str(out, "</pre>\n");
        } else if (p->kind >= P_H1 && p->kind <= P_H3) {
            const int h = p->kind - P_H1;
            const bool rtl = turns(p, o.turned);
            buf_fmt(&css, "margin:%dpx 0 %dpx;font-size:%dpx;line-height:1.3", (int[]){20, 16, 12}[h], (int[]){8, 6, 4}[h], (int[]){28, 20, 16}[h]);
            css_align(&css, align_of(p, rtl), rtl, -1);
            css_ground(&css, p->ground, o.under);
            buf_fmt(out, "<h%d", h + 1);
            turn_out(out, rtl, o.turned);
            style_out(out, &css);
            buf_str(out, ">");
            inline_out(e, p, out);
            buf_fmt(out, "</h%d>\n", h + 1);
        } else {
            const int level = within ? 0 : p->level;
            const bool above = within ? o.rtl[p->level - 1] : o.turned, rtl = turns(p, above);
            if (level) buf_fmt(&css, "margin-%s:%dpx", rtl ? "right" : "left", level * 24);
            css_align(&css, align_of(p, rtl), rtl, within ? o.align[p->level - 1] : -1);
            css_ground(&css, p->ground, within ? o.ground[p->level - 1] : o.under);
            buf_str(out, "<div");
            turn_out(out, rtl, above);
            style_out(out, &css);
            buf_str(out, ">");
            inline_out(e, p, out);
            buf_str(out, "</div>");
            if (!within) buf_ch(out, '\n');
        }
    }
    lists_down(out, &o, 0);
    quotes_to(out, &o, 0);
    buf_free(&css);
    free(no);
}
static void cell_out(Editor *e, const Paras *v, int from, int to, int around, Color under, bool turned, Buf *out) { // around: quotes that the table stands in
    const Para *p = v->v[from];
    if (to - from == 1 && p->kind == P_BODY && !p->level && align_of(p, turned) < 0 && p->quote == around) {
        inline_out(e, p, out);
        return;
    }
    Paras in = {0};
    for (int i = from; i < to; i++) {
        Para *q = para_cut(v->v[i], 0, v->v[i]->n);
        q->start = v->v[i]->start;
        q->quote -= (u8)around;
        vec_push(&in, q);
    }
    blocks_out(e, &in, 0, in.n, true, under, turned, out);
    paras_free(&in);
}
void paras_html(Editor *e, const Paras *v, int from, int to, Buf *out) {
    if (to > from) blocks_out(e, v, from, to, false, 0, false, out);
    if (out->n && out->p[out->n - 1] == '\n') out->p[--out->n] = 0;
}

// ── Paragraphs → text for people ────────────────────────────────
void paras_plain(Editor *e, const Paras *v, int from, int to, Buf *out) {
    int *no = xcalloc((size_t)MAX(0, to - from), sizeof *no);
    list_numbers(v, from, to, no);
    for (int i = from; i < to; i++) {
        const Para *p = v->v[i], *q = i + 1 < to ? v->v[i + 1] : NULL;
        bool in_row = i > from && p->tab && v->v[i - 1]->tab == p->tab && v->v[i - 1]->row == p->row;
        char lead[64] = "";
        int n = 0;
        if (!in_row) for (int k = 0; k < p->quote; k++) n += snprintf(lead + n, sizeof lead - (size_t)n, "> ");
        buf_str(out, lead);
        int in = p->level * 2 + (p->kind == P_NUMBER ? 3 : p->kind == P_BULLET ? 2 : 0);
        for (int k = 0; k < p->level * 2; k++) buf_ch(out, ' ');
        if (p->kind == P_NUMBER) { char t[32]; text_count(p->count, no[i - from], t); buf_fmt(out, "%s. ", t); }
        if (p->kind == P_BULLET) buf_str(out, "• ");
        if (p->kind == P_RULE) buf_str(out, "----------");
        for (int k = 0, f = 0; k < p->nspan; f = p->span[k++].end) {
            const Sty *s = &STY(e, p->span[k].sty);
            int end = p->span[k].end;
            const bool struck = s->flags & ST_STRIKE && !s->pic;
            if (struck && !(k && STY(e, p->span[k - 1].sty).flags & ST_STRIKE)) buf_ch(out, '~'); // it no longer counts, and here nothing else would say so
            if (s->pic) {
                for (int m = f; m < end; m += 3) buf_fmt(out, "[%s]", e->pics.v[s->pic].alt[0] ? e->pics.v[s->pic].alt : "image");
            } else if (s->flags & (ST_SUP | ST_SUB) && p->kind != P_CODE) {
                const u32 which = s->flags & (ST_SUP | ST_SUB);
                if (k && STY(e, p->span[k - 1].sty).flags & which) goto link; // said with the one before
                for (int m = k + 1; m < p->nspan && STY(e, p->span[m].sty).flags & which && !STY(e, p->span[m].sty).pic; m++) end = p->span[m].end;
                text_script(p->s + f, end - f, which & ST_SUP, out);
            } else for (int m = f; m < end; m++) {
                buf_ch(out, p->s[m]);
                if (p->s[m] != '\n') continue;
                buf_str(out, lead);
                for (int z = 0; z < in; z++) buf_ch(out, ' ');
            }
        link:
            if (struck && !(k + 1 < p->nspan && STY(e, p->span[k + 1].sty).flags & ST_STRIKE && !STY(e, p->span[k + 1].sty).pic)) buf_ch(out, '~');
            if (!s->link || (k + 1 < p->nspan && STY(e, p->span[k + 1].sty).link == s->link)) continue;
            const char *url = e->links.v[s->link], *bare = str_starts(url, "mailto:") ? url + 7 : str_starts(url, "https://") ? url + 8 : url;
            if (!strstr(p->s, bare)) buf_fmt(out, " <%s>", str_starts(url, "mailto:") ? url + 7 : url);
        }
        if (q) buf_str(out, p->tab && q->tab == p->tab && q->row == p->row ? (q->col != p->col ? "\t" : " ") : "\n");
    }
    free(no);
}
