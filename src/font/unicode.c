// Clusters (UAX 29), line breaks (UAX 14), writing direction (UAX 9).
#include "font/font.h"
#define UNI_TABLES
#include "font/uni.h"

// ── Properties ──────────────────────────────────────────────────
static const UniRec *uni_find(u32 cp) {
    if (cp > 0x10FFFF) cp = 0xFFFD;
    u32 page = cp >> 8;
    int lo = uni_page[MIN(page, 0x1FFu)], hi = page < 0x1FF ? uni_page[page + 1] + 1 : COUNT(uni_runs);
    while (hi - lo > 1) {
        int mid = (lo + hi) / 2;
        if (uni_runs[mid] >> 11 <= cp) lo = mid; else hi = mid;
    }
    return &uni_recs[uni_runs[lo] & 0x7FF];
}
const UniRec *uni(u32 cp) {
    static const UniRec *low[0x600]; // most text is here
    if (cp >= COUNT(low)) return uni_find(cp);
    if (!low[cp]) low[cp] = uni_find(cp);
    return low[cp];
}
u32 uni_mirrored(u32 cp) {
    for (int lo = 0, hi = COUNT(uni_mirror); lo < hi;) {
        int mid = (lo + hi) / 2;
        if (uni_mirror[mid][0] == cp) return uni_mirror[mid][1];
        if (uni_mirror[mid][0] < cp) lo = mid + 1; else hi = mid;
    }
    return cp;
}
const char *uni_script(int sc) { return uni_script_tag[sc]; }
u32 uni_compose(u32 a, u32 b) {
    if (a >= 0x1100 && a < 0x1113 && b >= 0x1161 && b < 0x1176) return 0xAC00 + ((a - 0x1100) * 21 + b - 0x1161) * 28;
    if (a >= 0xAC00 && a < 0xD7A4 && (a - 0xAC00) % 28 == 0 && b > 0x11A7 && b < 0x11C3) return a + b - 0x11A7;
    if (b < 0x300) return 0;
    static u16 order[COUNT(uni_pairs)]; // by first character, made on first use
    static int count;
    if (!count) {
        static u32 start[257];
        for (int i = 0; i < COUNT(uni_pairs); i++) start[(uni_pairs[i][1] * 0x9E3779B1u >> 24) + 1]++;
        for (int i = 0; i < 256; i++) start[i + 1] += start[i];
        for (int i = 0; i < COUNT(uni_pairs); i++) order[start[uni_pairs[i][1] * 0x9E3779B1u >> 24]++] = (u16)i;
        count = COUNT(uni_pairs);
    }
    u32 h = a * 0x9E3779B1u >> 24;
    int lo = 0, hi = count;
    while (lo < hi) {
        int mid = (lo + hi) / 2;
        if (uni_pairs[order[mid]][1] * 0x9E3779B1u >> 24 < h) lo = mid + 1; else hi = mid;
    }
    for (; lo < count && uni_pairs[order[lo]][1] * 0x9E3779B1u >> 24 == h; lo++) {
        const u32 *p = uni_pairs[order[lo]];
        if (p[1] == a && p[2] == b) return p[0];
    }
    return 0;
}
bool uni_decompose(u32 cp, u32 *a, u32 *b) {
    if (cp >= 0xAC00 && cp < 0xD7A4) {
        u32 k = cp - 0xAC00;
        if (k % 28) *a = cp - k % 28, *b = 0x11A7 + k % 28;
        else *a = 0x1100 + k / 588, *b = 0x1161 + k % 588 / 28;
        return true;
    }
    int lo = 0, hi = COUNT(uni_pairs);
    while (lo < hi) {
        int mid = (lo + hi) / 2;
        if (uni_pairs[mid][0] < cp) lo = mid + 1; else hi = mid;
    }
    if (lo < COUNT(uni_pairs) && uni_pairs[lo][0] == cp) { *a = uni_pairs[lo][1]; *b = uni_pairs[lo][2] & 0x1FFFFF; return true; }
    for (int i = 0; i < COUNT(uni_single); i++) if (uni_single[i][0] == cp) { *a = uni_single[i][1]; *b = 0; return true; }
    return false;
}

// ── Grapheme clusters ───────────────────────────────────────────
typedef struct { int prev, ri; bool conj, pict, picz; } Gr; // conj: a linker waits for its consonant

// Whether a cluster ends before r, given what came before; takes r in.
static bool gr_step(Gr *g, const UniRec *r) {
    int a = g->prev, b = r->gb;
    bool cut = true;
    if (a < 0) cut = true;
    else if (a == GB_CR && b == GB_LF) cut = false;
    else if ((a >= GB_CR && a <= GB_CONTROL) || (b >= GB_CR && b <= GB_CONTROL)) cut = true;
    else if (a == GB_L && (b == GB_L || b == GB_V || b == GB_LV || b == GB_LVT)) cut = false;
    else if ((a == GB_LV || a == GB_V) && (b == GB_V || b == GB_T)) cut = false;
    else if ((a == GB_LVT || a == GB_T) && b == GB_T) cut = false;
    else if (b == GB_EXTEND || b == GB_ZWJ || b == GB_SPACING || a == GB_PREPEND) cut = false;
    else if (g->conj && (r->flags & UF_CONS)) cut = false;
    else if (g->picz && (r->flags & UF_PICT)) cut = false;
    else if (a == GB_RI && b == GB_RI && (g->ri & 1)) cut = false;
    g->picz = g->pict && b == GB_ZWJ;
    g->pict = (r->flags & UF_PICT) || (g->pict && b == GB_EXTEND);
    g->ri = b == GB_RI ? g->ri + 1 : 0;
    g->conj = (r->flags & UF_LINK) || (g->conj && (r->flags & UF_CEXT));
    g->prev = b;
    return cut;
}
enum { LOOK_BACK = 4096 }; // how far hostile text can make us look
// A place at or before i where a cluster surely starts
static int cluster_anchor(const char *s, int i) {
    for (int stop = MAX(0, i - LOOK_BACK); i > stop;) {
        int k = utf8_prev(s, i);
        const char *p = s + k;
        const UniRec *r = uni(utf8_next(&p, s + i));
        i = k;
        if (r->gb >= GB_CR && r->gb <= GB_CONTROL && r->gb != GB_LF) return i;
        if (r->gb == GB_OTHER && !(r->flags & (UF_PICT | UF_CONS))) {
            if (!i) return 0;
            const char *q = s + utf8_prev(s, i);
            if (uni(utf8_next(&q, s + i))->gb != GB_PREPEND) return i;
        }
    }
    return i;
}
static bool plain_ascii(char c) { return c >= 32 && c < 127; }
int text_next_cluster(const char *s, int n, int i) {
    if (n < 0) n = (int)strlen(s);
    if (i >= n) return n;
    if (i < 0) i = 0;
    if (plain_ascii(s[i]) && (i + 1 == n || plain_ascii(s[i + 1]))) return i + 1;
    Gr g = {.prev = -1};
    for (int k = cluster_anchor(s, i); k < n;) {
        const char *p = s + k;
        if (gr_step(&g, uni(utf8_next(&p, s + n))) && k > i) return k;
        k = (int)(p - s);
    }
    return n;
}
int text_prev_cluster(const char *s, int n, int i) {
    if (n < 0) n = (int)strlen(s);
    if (i > n) i = n;
    if (i <= 0) return 0;
    if (plain_ascii(s[i - 1]) && (i < 2 || plain_ascii(s[i - 2]))) return i - 1;
    Gr g = {.prev = -1};
    int k = cluster_anchor(s, i), last = k;
    while (k < i) {
        const char *p = s + k;
        if (gr_step(&g, uni(utf8_next(&p, s + n)))) last = k;
        k = (int)(p - s);
    }
    return last;
}

// ── Line breaks ─────────────────────────────────────────────────
typedef struct { u8 c; bool ea, pi, pf, picn, dot, thai, lead; } Lb; // class after LB1, and what some rules ask besides
static Lb lb_of(u32 cp) {
    const UniRec *r = uni(cp);
    u8 c = r->lb;
    if (c == LB_AI || c == LB_SG || c == LB_XX) c = LB_AL;
    bool thai = c == LB_SA && cp >= 0xE00 && cp < 0xF00;
    if (c == LB_SA) c = r->flags & UF_MARK ? LB_CM : LB_AL;
    if (c == LB_CJ) c = LB_NS;
    return (Lb){c, r->flags & UF_WIDE, r->flags & UF_PI, r->flags & UF_PF, (r->flags & UF_PICT) && (r->flags & UF_CN), cp == 0x25CC,
                thai, thai && (cp & 0x7F) >= 0x40 && (cp & 0x7F) <= 0x44};
}
static bool in(u8 c, u64 set) { return set >> c & 1; }
#define S(x) ((u64)1 << LB_##x)
#define AKLIKE(q) ((q).c == LB_AK || (q).c == LB_AS || (q).dot)

typedef struct {
    Lb a, a1, a2;      // the last characters, combining marks taken in; a1 is before a
    bool any, had1;    // there is an a; there is an a1
    bool sp;           // spaces since a
    u8 raw;            // class of the very last character
    int ri;
    int num;           // 0 none, 1 in a number, 2 its closing bracket
    bool open_quote;   // a is an opening quote where one may stand (LB15a)
} LbState;

// The character that comes next, past marks, for the rules that look ahead; class 255 at the end
static Lb peek_base(const char *p, const char *end) {
    for (int k = 0; p < end && k < LOOK_BACK; k++) {
        Lb b = lb_of(utf8_next(&p, end));
        if (b.c != LB_CM && b.c != LB_ZWJ) return b;
    }
    return (Lb){.c = 255};
}
static bool lb_rules(const LbState *q, Lb b, const char *after, const char *end) { // is there a break before b?
    Lb a = q->a;
    u8 x = a.c, y = b.c;
    if (y == LB_SP || y == LB_ZW) return false;
    if (x == LB_ZW) return true;
    if (q->raw == LB_ZWJ) return false; // LB8a
    bool sp = q->sp;
    if (y == LB_WJ || (x == LB_WJ && !sp)) return false;
    if (x == LB_GL && !sp) return false;
    if (y == LB_GL && !sp && !in(x, S(HY) | S(HH))) return false;
    if (in(y, S(CL) | S(CP) | S(EX) | S(SY))) return false;
    if (x == LB_OP) return false;
    if (q->open_quote) return false;
    if (y == LB_QU && b.pf) { // LB15b
        Lb c = peek_base(after, end);
        if (c.c == 255 || in(c.c, S(SP) | S(GL) | S(WJ) | S(CL) | S(QU) | S(CP) | S(EX) | S(IS) | S(SY) | S(BK) | S(CR) | S(LF) | S(NL) | S(ZW))) return false;
    }
    if (sp && y == LB_IS && peek_base(after, end).c == LB_NU) return true; // LB15c
    if (y == LB_IS) return false;
    if ((x == LB_CL || x == LB_CP) && y == LB_NS) return false;
    if (x == LB_B2 && y == LB_B2) return false;
    if (sp) return true;
    if (y == LB_QU && !b.pi) return false;
    if (x == LB_QU && !a.pf) return false;
    if (y == LB_QU) {
        if (!a.ea) return false;
        Lb c = peek_base(after, end);
        if (c.c == 255 || !c.ea) return false;
    }
    if (x == LB_QU && (!b.ea || !q->had1 || !q->a1.ea)) return false;
    if (x == LB_CB || y == LB_CB) return true;
    if ((x == LB_HY || x == LB_HH) && (y == LB_AL || y == LB_HL) &&
        (!q->had1 || in(q->a1.c, S(BK) | S(CR) | S(LF) | S(NL) | S(SP) | S(ZW) | S(CB) | S(GL)))) return false; // LB20a
    if (in(y, S(BA) | S(HH) | S(HY) | S(NS)) || x == LB_BB) return false;
    if (q->had1 && q->a1.c == LB_HL && (x == LB_HY || x == LB_HH) && y != LB_HL) return false; // LB21a
    if (x == LB_SY && y == LB_HL) return false;
    if (y == LB_IN) return false;
    if ((in(x, S(AL) | S(HL)) && y == LB_NU) || (x == LB_NU && in(y, S(AL) | S(HL)))) return false;
    if ((x == LB_PR && in(y, S(ID) | S(EB) | S(EM))) || (in(x, S(ID) | S(EB) | S(EM)) && y == LB_PO)) return false;
    if ((in(x, S(PR) | S(PO)) && in(y, S(AL) | S(HL))) || (in(x, S(AL) | S(HL)) && in(y, S(PR) | S(PO)))) return false;
    // LB25, numbers
    if (q->num && in(y, S(PO) | S(PR))) return false;
    if (q->num == 1 && y == LB_NU) return false;
    if (in(x, S(PO) | S(PR))) {
        if (y == LB_NU) return false;
        if (y == LB_OP) {
            Lb c = peek_base(after, end);
            if (c.c == LB_NU) return false;
            if (c.c == LB_IS) { // $(.5
                const char *p = after;
                while (p < end && lb_of(utf8_next(&p, end)).c != LB_IS) {}
                if (peek_base(p, end).c == LB_NU) return false;
            }
        }
    }
    if (in(x, S(HY) | S(IS)) && y == LB_NU) return false;
    // Hangul
    if (x == LB_JL && in(y, S(JL) | S(JV) | S(H2) | S(H3))) return false;
    if (in(x, S(JV) | S(H2)) && in(y, S(JV) | S(JT))) return false;
    if (in(x, S(JT) | S(H3)) && y == LB_JT) return false;
    if (in(x, S(JL) | S(JV) | S(JT) | S(H2) | S(H3)) && y == LB_PO) return false;
    if (x == LB_PR && in(y, S(JL) | S(JV) | S(JT) | S(H2) | S(H3))) return false;
    // Thai and Lao write no spaces between words, and telling words apart takes a
    // dictionary. A vowel written before its consonant always starts a syllable.
    if (a.thai && b.lead) return true;
    if (in(x, S(AL) | S(HL)) && in(y, S(AL) | S(HL))) return false;
    // LB28a, Brahmic
    if (x == LB_AP && AKLIKE(b)) return false;
    if (AKLIKE(a) && (y == LB_VF || y == LB_VI)) return false;
    if (q->had1 && AKLIKE(q->a1) && x == LB_VI && (y == LB_AK || b.dot)) return false;
    if (AKLIKE(a) && AKLIKE(b) && peek_base(after, end).c == LB_VF) return false;
    if (x == LB_IS && in(y, S(AL) | S(HL))) return false;
    if (in(x, S(AL) | S(HL) | S(NU)) && y == LB_OP && !b.ea) return false;
    if (x == LB_CP && !a.ea && in(y, S(AL) | S(HL) | S(NU))) return false;
    if (x == LB_RI && y == LB_RI) return !(q->ri & 1);
    if (y == LB_EM && (x == LB_EB || a.picn)) return false;
    return true;
}
static bool lb_hard(u8 c) { return in(c, S(BK) | S(CR) | S(LF) | S(NL)); }
static bool lb_step(LbState *q, Lb b, const char *after, const char *end) {
    bool cut, first = !q->any;
    if (first) cut = false;
    else if (q->raw == LB_CR && b.c == LB_LF) cut = false;
    else if (lb_hard(q->raw)) cut = true;
    else if (lb_hard(b.c)) cut = false;
    else if ((b.c == LB_CM || b.c == LB_ZWJ) && !in(q->raw, S(SP) | S(ZW))) { // LB9: belongs to what it follows
        q->raw = b.c;
        return false;
    } else cut = lb_rules(q, b.c == LB_CM || b.c == LB_ZWJ ? (Lb){.c = LB_AL} : b, after, end);
    u8 raw = b.c;
    if (b.c == LB_CM || b.c == LB_ZWJ) b = (Lb){.c = LB_AL}; // LB10
    if (b.c == LB_SP) {
        if (first) q->a = b, q->any = true;
        q->sp = true;
        q->raw = LB_SP;
        return cut;
    }
    bool after_sp = q->sp;
    q->open_quote = (b.c == LB_QU && b.pi && (first || after_sp || in(q->a.c, S(BK) | S(CR) | S(LF) | S(NL) | S(OP) | S(QU) | S(GL) | S(SP) | S(ZW))));
    if (b.c == LB_NU) q->num = 1;
    else if (in(b.c, S(SY) | S(IS)) && q->num == 1 && !after_sp) q->num = 1;
    else if (in(b.c, S(CL) | S(CP)) && q->num == 1 && !after_sp) q->num = 2;
    else q->num = 0;
    q->ri = b.c == LB_RI ? (after_sp ? 1 : q->ri + 1) : 0;
    q->had1 = !first;
    q->a1 = after_sp ? (Lb){.c = LB_SP} : q->a;
    q->a = b;
    q->any = true;
    q->sp = false;
    q->raw = raw;
    return cut;
}
int text_next_break(const char *s, int n, int i) {
    if (n < 0) n = (int)strlen(s);
    if (i < 0) i = 0;
    if (i >= n) return n;
    // Back to a character whose own past does not matter
    int at = i;
    for (int stop = MAX(0, i - LOOK_BACK); at > stop;) {
        int k = utf8_prev(s, at);
        const char *p = s + k;
        Lb b = lb_of(utf8_next(&p, s + at));
        at = k;
        if (!b.dot && !b.pi && in(b.c, S(AL) | S(ID) | S(H2) | S(H3) | S(LF))) break;
    }
    LbState q = {0};
    while (at < n) {
        const char *p = s + at;
        Lb b = lb_of(utf8_next(&p, s + n));
        if (lb_step(&q, b, p, s + n) && at > i) return at;
        at = (int)(p - s);
    }
    return n;
}
#undef S

// ── Direction ───────────────────────────────────────────────────
bool text_may_be_rtl(const char *s, int n) {
    for (int i = 0; i < n; i++) {
        u8 c = (u8)s[i];
        if (c < 0xD6) continue;
        u8 d = i + 1 < n ? (u8)s[i + 1] : 0;
        if (c <= 0xDF) { if (c > 0xD6 || d >= 0x90) return true; }
        else if (c == 0xE0) { if (d <= 0xA3) return true; }
        else if (c == 0xE2) { if (d == 0x80 || d == 0x81) { u8 e = i + 2 < n ? (u8)s[i + 2] : 0; if (d == 0x81 ? e >= 0xA6 : e == 0x8F || (e >= 0xAA && e <= 0xAE)) return true; } }
        else if (c == 0xEF) { if (d >= 0xAC) return true; }
        else if (c == 0xF0) { if (d == 0x90 || d == 0x9E) return true; }
    }
    return false;
}
static int first_strong(const u8 *t, int i, int n) { // -1 when there is none; what isolates hold does not count
    for (int depth = 0; i < n; i++) {
        if (t[i] >= BC_LRI && t[i] <= BC_FSI) depth++;
        else if (t[i] == BC_PDI) depth -= depth > 0;
        else if (!depth && t[i] == BC_L) return 0;
        else if (!depth && (t[i] == BC_R || t[i] == BC_AL)) return 1;
    }
    return -1;
}
int text_base_dir(const char *s, int n) {
    if (n < 0) n = (int)strlen(s);
    if (!text_may_be_rtl(s, n)) return 0;
    int depth = 0;
    for (const char *p = s, *end = s + n; p < end;) {
        u8 c = uni(utf8_next(&p, end))->bidi;
        if (c >= BC_LRI && c <= BC_FSI) depth++;
        else if (c == BC_PDI) depth -= depth > 0;
        else if (c == BC_B && !depth) { if (p < end) continue; }
        else if (!depth && (c == BC_L || c == BC_R || c == BC_AL)) return c != BC_L;
    }
    return 0;
}
void text_count(char kind, int n, char out[32]) {
    static const struct { int v; const char *s; } r[] = {{1000, "m"}, {900, "cm"}, {500, "d"}, {400, "cd"}, {100, "c"}, {90, "xc"}, {50, "l"}, {40, "xl"}, {10, "x"}, {9, "ix"}, {5, "v"}, {4, "iv"}, {1, "i"}};
    const bool alpha = (kind | 32) == 'a', roman = (kind | 32) == 'i';
    char t[32];
    int k = 0, o = 0;
    if (n < 1 || (!alpha && !roman) || (roman && n > 3999)) { snprintf(out, 32, "%d", n); return; }
    if (alpha) {
        for (int x = n; x > 0; x = (x - 1) / 26) t[k++] = (char)(kind + (x - 1) % 26);
        while (k) out[o++] = t[--k];
    } else for (int i = 0; i < COUNT(r); i++) for (; n >= r[i].v; n -= r[i].v) for (const char *c = r[i].s; *c; c++) out[o++] = (char)(kind == 'I' ? *c - 32 : *c);
    out[o] = 0;
}
void text_script(const char *s, int n, bool sup, Buf *out) {
    static const char from[] = "0123456789+-=()ni", *const up[] = {"⁰", "¹", "²", "³", "⁴", "⁵", "⁶", "⁷", "⁸", "⁹", "⁺", "⁻", "⁼", "⁽", "⁾", "ⁿ", "ⁱ"},
                      *const down[] = {"₀", "₁", "₂", "₃", "₄", "₅", "₆", "₇", "₈", "₉", "₊", "₋", "₌", "₍", "₎"};
    Buf t = {0};
    bool all = n > 0;
    for (int i = 0; i < n && all; i++) {
        const bool minus = i + 2 < n && !memcmp(s + i, "\xE2\x88\x92", 3); // as it is set in print
        const char *at = minus ? strchr(from, '-') : s[i] ? strchr(from, s[i]) : NULL;
        all = at && at - from < (sup ? COUNT(up) : COUNT(down));
        if (all) buf_str(&t, sup ? up[at - from] : down[at - from]), i += minus ? 2 : 0;
    }
    static const char *const ending[] = {"st", "nd", "rd", "th", "e", "er", "re", "ère", "ème", "o", "a", "TM", "SM", "R"}; // 1st, 2e, Nº: they say the same on the line
    const char *end = s + n;
    for (int i = 0; i < COUNT(ending) && sup; i++) if (strlen(ending[i]) == (size_t)n && !strncmp(ending[i], s, (size_t)n)) { buf_add(out, s, (size_t)n); goto done; }
    if (all) buf_add(out, t.p, t.n);
    else if (n > 0 && cp_is_word(utf8_next(&(const char *){s}, end))) buf_fmt(out, "%s(%.*s)", sup ? "^" : "_", n, s);
    else buf_add(out, s, (size_t)MAX(n, 0)); // [1] does not grow together with the word before it
done:
    buf_free(&t);
}
static bool bc_removed(u8 c) { return (c >= BC_LRE && c <= BC_PDF) || c == BC_BN; }
static bool bc_neutral(u8 c) { return (c >= BC_B && c <= BC_ON) || (c >= BC_LRI && c <= BC_PDI); }

typedef struct { u8 *t; const u8 *orig; const u32 *cp; int *seq; int n; u8 e, sos, eos; } Seq; // one isolating run sequence

static u32 bracket(u32 cp, bool *open) { // one name for both of a pair, or 0
    if (cp == 0x2329 || cp == 0x232A) cp += 0x3008 - 0x2329;
    for (int lo = 0, hi = COUNT(uni_brackets); lo < hi;) {
        int mid = (lo + hi) / 2;
        if (uni_brackets[mid][0] == cp) { *open = true; return cp; }
        if (uni_brackets[mid][0] < cp) lo = mid + 1; else hi = mid;
    }
    u32 m = uni_mirrored(cp); // closing ones all mirror their opening ones
    *open = false;
    if (m != cp) for (int lo = 0, hi = COUNT(uni_brackets); lo < hi;) {
        int mid = (lo + hi) / 2;
        if (uni_brackets[mid][0] == m) return uni_brackets[mid][1] == cp ? m : 0;
        if (uni_brackets[mid][0] < m) lo = mid + 1; else hi = mid;
    }
    return 0;
}
static int strong_of(u8 c) { return c == BC_L ? 0 : c == BC_R || c == BC_EN || c == BC_AN ? 1 : -1; }
static int pair_cmp(const void *a, const void *b) { return *(const int *)a - *(const int *)b; }
static void seq_brackets(Seq *q) { // N0
    struct { u32 id; int at; } st[63];
    Vec(int) pairs = {0}; // opening, closing, opening, ...
    int d = 0;
    for (int i = 0; i < q->n; i++) {
        int k = q->seq[i];
        bool open;
        u32 id = q->t[k] == BC_ON ? bracket(q->cp[k], &open) : 0;
        if (!id) continue;
        if (open) {
            if (d == 63) break;
            st[d].id = id; st[d++].at = i;
        } else for (int j = d - 1; j >= 0; j--) if (st[j].id == id) {
            vec_push(&pairs, st[j].at);
            vec_push(&pairs, i);
            d = j;
            break;
        }
    }
    if (pairs.n) qsort(pairs.v, (size_t)pairs.n / 2, 2 * sizeof(int), pair_cmp);
    int e = q->e & 1, before = q->sos == BC_L ? 0 : 1, seen = 0;
    for (int p = 0; p < pairs.n; p += 2) {
        int a = pairs.v[p], b = pairs.v[p + 1], found = -1;
        for (int i = a + 1; i < b && found != e; i++) {
            int s = strong_of(q->t[q->seq[i]]);
            if (s >= 0) found = s;
        }
        if (found < 0) continue;
        if (found != e) {
            for (; seen < a; seen++) { int s = strong_of(q->t[q->seq[seen]]); if (s >= 0) before = s; }
            if (before != found) found = e;
        }
        u8 to = found ? BC_R : BC_L;
        q->t[q->seq[a]] = q->t[q->seq[b]] = to;
        int ends[2] = {a, b};
        for (int z = 0; z < 2; z++)
            for (int i = ends[z] + 1; i < q->n && q->orig[q->seq[i]] == BC_NSM; i++) q->t[q->seq[i]] = to;
    }
    vec_free(&pairs);
}
static void seq_resolve(Seq *q, u8 *lv) {
    int n = q->n;
#define T(i) q->t[q->seq[i]]
    u8 prev = q->sos;
    for (int i = 0; i < n; i++) { // W1
        if (T(i) == BC_NSM) T(i) = prev >= BC_LRI && prev <= BC_PDI ? BC_ON : prev;
        prev = T(i);
    }
    u8 strong = q->sos;
    for (int i = 0; i < n; i++) { // W2, W3
        u8 c = T(i);
        if (c == BC_L || c == BC_R) strong = c;
        else if (c == BC_AL) strong = c, T(i) = BC_R;
        else if (c == BC_EN && strong == BC_AL) T(i) = BC_AN;
    }
    for (int i = 1; i + 1 < n; i++) { // W4
        u8 c = T(i), a = T(i - 1), b = T(i + 1);
        if (c == BC_ES && a == BC_EN && b == BC_EN) T(i) = BC_EN;
        else if (c == BC_CS && a == b && (a == BC_EN || a == BC_AN)) T(i) = a;
    }
    for (int i = 0; i < n;) { // W5
        if (T(i) != BC_ET) { i++; continue; }
        int j = i;
        while (j < n && T(j) == BC_ET) j++;
        bool num = (i && T(i - 1) == BC_EN) || (j < n && T(j) == BC_EN);
        for (; i < j; i++) if (num) T(i) = BC_EN;
    }
    strong = q->sos;
    for (int i = 0; i < n; i++) { // W6, W7
        u8 c = T(i);
        if (c == BC_ES || c == BC_ET || c == BC_CS) T(i) = BC_ON;
        else if (c == BC_L || c == BC_R) strong = c;
        else if (c == BC_EN && strong == BC_L) T(i) = BC_L;
    }
    if (q->cp) seq_brackets(q);
    for (int i = 0; i < n;) { // N1, N2
        if (!bc_neutral(T(i))) { i++; continue; }
        int j = i;
        while (j < n && bc_neutral(T(j))) j++;
        u8 a = i ? T(i - 1) : q->sos, b = j < n ? T(j) : q->eos;
        if (a == BC_EN || a == BC_AN) a = BC_R;
        if (b == BC_EN || b == BC_AN) b = BC_R;
        u8 to = a == b ? a : q->e & 1 ? BC_R : BC_L;
        for (; i < j; i++) T(i) = to;
    }
    for (int i = 0; i < n; i++) { // I1, I2
        u8 c = T(i);
        lv[q->seq[i]] = (u8)(q->e + (q->e & 1 ? c != BC_R : c == BC_R ? 1 : c == BC_AN || c == BC_EN ? 2 : 0));
    }
#undef T
}
void bidi_levels(const u8 *cls, const u32 *cp, int n, int *base, u8 *lv) {
    if (n <= 0) return;
    if (*base < 0) *base = first_strong(cls, 0, n) == 1;
    u8 *t = xmalloc((size_t)n);
    memcpy(t, cls, (size_t)n);
    // Which PDI ends which isolate, both ways; -1 when it has no partner
    int *match = xmalloc((size_t)n * 3 * sizeof *match), *stack = match + n, *seq = match + 2 * n, d = 0;
    for (int i = 0; i < n; i++) {
        match[i] = -1;
        if (t[i] >= BC_LRI && t[i] <= BC_FSI) stack[d++] = i;
        else if (t[i] == BC_PDI && d) { match[i] = stack[--d]; match[match[i]] = i; }
    }
    // X1 to X8
    struct { u8 level, over; bool iso; } st[127];
    int sp = 0, over_iso = 0, over_emb = 0, valid_iso = 0;
    st[0].level = (u8)*base; st[0].over = BC_ON; st[0].iso = false;
    for (int i = 0; i < n; i++) {
        u8 c = t[i];
        bool iso = c >= BC_LRI && c <= BC_FSI;
        if ((c >= BC_LRE && c <= BC_RLO) || iso) {
            bool rtl = c == BC_RLE || c == BC_RLO || c == BC_RLI;
            if (c == BC_FSI) rtl = first_strong(cls, i + 1, match[i] < 0 ? n : match[i]) == 1;
            lv[i] = st[sp].level;
            if (iso && st[sp].over != BC_ON) t[i] = st[sp].over;
            int next = rtl ? (st[sp].level + 1) | 1 : (st[sp].level + 2) & ~1;
            if (next <= 125 && !over_iso && !over_emb) {
                valid_iso += iso;
                sp++;
                st[sp].level = (u8)next; st[sp].over = c == BC_RLO ? BC_R : c == BC_LRO ? BC_L : BC_ON; st[sp].iso = iso;
            } else if (iso) over_iso++;
            else if (!over_iso) over_emb++;
        } else if (c == BC_PDI) {
            if (over_iso) over_iso--;
            else if (valid_iso) {
                over_emb = 0;
                while (!st[sp].iso) sp--;
                sp--;
                valid_iso--;
            }
            lv[i] = st[sp].level;
            if (st[sp].over != BC_ON) t[i] = st[sp].over;
        } else if (c == BC_PDF) {
            lv[i] = st[sp].level;
            if (over_iso) {}
            else if (over_emb) over_emb--;
            else if (!st[sp].iso && sp) sp--;
        } else if (c == BC_B) lv[i] = (u8)*base;
        else {
            lv[i] = st[sp].level;
            if (c != BC_BN && st[sp].over != BC_ON) t[i] = st[sp].over;
        }
    }
    // X10: level runs, joined across isolates, resolved one sequence at a time
    bool *done = xcalloc((size_t)n, 1);
    u8 *emb = xmalloc((size_t)n);
    memcpy(emb, lv, (size_t)n);
    int before = -1; // the character before this one that counts
    for (int i = 0; i < n; i++) {
        if (bc_removed(cls[i])) continue;
        int last = before;
        before = i;
        if (done[i] || (cls[i] == BC_PDI && match[i] >= 0)) continue; // those with a partner continue its sequence
        if (last >= 0 && emb[last] == emb[i] && done[last] && !(cls[last] >= BC_LRI && cls[last] <= BC_FSI && match[last] >= 0)) continue;
        Seq q = {.t = t, .orig = cls, .cp = cp, .seq = seq, .e = emb[i]};
        int k = i, tail = i;
        for (;;) {
            for (; k < n && (bc_removed(cls[k]) || (emb[k] == q.e && !done[k])); k++)
                if (!bc_removed(cls[k])) {
                    seq[q.n++] = tail = k;
                    done[k] = true;
                    if (cls[k] >= BC_LRI && cls[k] <= BC_FSI && match[k] >= 0) break;
                }
            if (!(cls[tail] >= BC_LRI && cls[tail] <= BC_FSI) || match[tail] < 0) break;
            k = match[tail];
        }
        int next = tail + 1;
        while (next < n && bc_removed(cls[next])) next++;
        int l0 = last >= 0 ? emb[last] : *base, l1 = next < n && !(cls[tail] >= BC_LRI && cls[tail] <= BC_FSI) ? emb[next] : *base;
        q.sos = MAX(l0, q.e) & 1 ? BC_R : BC_L;
        q.eos = MAX(l1, q.e) & 1 ? BC_R : BC_L;
        seq_resolve(&q, lv);
    }
    // L1, but for the ends of lines, which only the caller knows; X9 characters go with what they follow
    for (int i = 0, from = 0; i <= n; i++) {
        u8 c = i < n ? cls[i] : BC_B;
        if (c == BC_B || c == BC_S) { for (int k = from; k < i; k++) lv[k] = (u8)*base; if (i < n) lv[i] = (u8)*base; from = i + 1; }
        else if (bc_removed(c)) lv[i] = i ? lv[i - 1] : (u8)*base;
        else if (c != BC_WS && !(c >= BC_LRI && c <= BC_PDI)) from = i + 1;
    }
    free(match); free(done); free(emb); free(t);
}
bool text_levels(const char *s, int n, int dir, u8 *level) {
    if (n < 0) n = (int)strlen(s);
    memset(level, dir > 0, (size_t)n);
    if (dir <= 0 && !text_may_be_rtl(s, n)) return false;
    u32 *cp = xmalloc((size_t)n * sizeof *cp + 1);
    u8 *cls = xmalloc((size_t)n * 2 + 1), *lv = cls + n;
    bool any = false;
    for (int from = 0; from < n;) { // each paragraph on its own
        int k = 0, base = dir;
        const char *p = s + from, *end = s + n;
        while (p < end) {
            cp[k] = utf8_next(&p, end);
            cls[k] = uni(cp[k])->bidi;
            if (cls[k++] == BC_B) break;
        }
        bidi_levels(cls, cp, k, &base, lv);
        p = s + from;
        for (int i = 0; i < k; i++) {
            const char *a = p;
            utf8_next(&p, end);
            for (; a < p; a++) level[a - s] = lv[i];
            any |= lv[i] != 0;
        }
        from = (int)(p - s);
    }
    free(cp);
    free(cls);
    return any;
}
int text_visual(const char *s, const u8 *level, int from, int to, int dir, TextPiece *out, int max) {
    if (from >= to || max <= 0) return 0;
    // White space at the end of a line has the paragraph's direction
    int tail = to;
    while (tail > from) {
        int k = utf8_prev(s, tail);
        const char *p = s + k;
        u8 c = uni(utf8_next(&p, s + tail))->bidi;
        if (c != BC_WS && c != BC_S && c != BC_B && !bc_removed(c) && !(c >= BC_LRI && c <= BC_PDI)) break;
        tail = k;
    }
    int n = 0, lo = 255, hi = 0; // the lowest odd level, the highest
    u8 base = dir > 0, small[64], *lv = max > 64 ? xmalloc((size_t)max) : small;
    for (int i = from; i < to;) {
        u8 l = i >= tail ? base : level[i];
        int j = i;
        while (j < to && (j >= tail ? base : level[j]) == l) j++;
        if (n == max) { out[n - 1].to = to; break; }
        out[n] = (TextPiece){i, j, l & 1};
        lv[n++] = l;
        if ((l & 1) && l < lo) lo = l;
        if (l > hi) hi = l;
        i = j;
    }
    for (int l = hi; l >= lo; l--)
        for (int i = 0; i < n; i++) {
            if (lv[i] < l) continue;
            int j = i;
            while (j + 1 < n && lv[j + 1] >= l) j++;
            for (int a = i, b = j; a < b; a++, b--) {
                TextPiece t = out[a]; out[a] = out[b]; out[b] = t;
                u8 v = lv[a]; lv[a] = lv[b]; lv[b] = v;
            }
            i = j;
        }
    if (lv != small) free(lv);
    return n;
}
