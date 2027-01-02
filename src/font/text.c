// Runs of text: cut by font, script and direction, shaped, cached, measured.
#include "font/font_i.h"
#include <math.h>

typedef struct { u32 cp; int byte; u8 script; u8 first; Face *face; } Ch; // first: starts a cluster
typedef Vec(Glyph) Glyphs;
static bool rough;
bool text_rough(bool on) { bool was = rough; rough = on; return was; }
enum { MAX_ITEM = 1000 }; // characters shaped at once; keeps hostile text from taking for ever

// ── Which font shows a cluster ──────────────────────────────────
static bool has_char(Face *f, u32 cp) {
    if (face_glyph(f, cp)) return true;
    if (cp < 32 || uni(cp)->flags & UF_IGNORE) return true;
    if ((cp >= 0x2000 && cp <= 0x200A) || cp == 0x202F || cp == 0x205F || cp == 0xA0 || cp == 0x2010 || cp == 0x2011) return true;
    u32 a, b;
    return uni_decompose(cp, &a, &b) && (!b || face_glyph(f, b)) && has_char(f, a);
}
static bool has_all(Face *f, const Ch *c, int n) {
    if (n == 1) return has_char(f, c->cp);
    u32 whole = c[0].cp;
    bool ok = has_char(f, whole);
    for (int i = 1; i < n; i++) {
        u32 w = whole ? uni_compose(whole, c[i].cp) : 0;
        if (!has_char(f, c[i].cp)) { if (!w || !has_char(f, w)) return false; ok = true; }
        whole = w;
    }
    return ok;
}
static bool wants_emoji(const Ch *c, int n) {
    int fl = uni(c[0].cp)->flags;
    if (c[0].cp >= 0x1F1E6 && c[0].cp <= 0x1F1FF) return true;
    if (!(fl & UF_EMOJI)) return false;
    bool yes = fl & UF_EPRES;
    for (int i = 1; i < n; i++) {
        if (c[i].cp == 0xFE0E) return false;
        if (c[i].cp == 0xFE0F || c[i].cp == 0x20E3 || (c[i].cp >= 0x1F3FB && c[i].cp <= 0x1F3FF) || (c[i].cp == 0x200D && i + 1 < n)) yes = true;
    }
    return yes;
}
static int han_kind(const char *s, int n) { // whose characters these are
    static int home = -1;
    if (home < 0) {
        const char *l = getenv("LC_ALL");
        if (!l || !*l) l = getenv("LC_CTYPE");
        if (!l || !*l) l = getenv("LANG");
        home = !l ? SC_HAN : str_starts(l, "ja") ? SC_HIRAGANA : str_starts(l, "ko") ? SC_HANGUL : str_starts(l, "zh_TW") || str_starts(l, "zh_HK") ? SC_BOPOMOFO : SC_HAN;
    }
    int kind = home;
    for (const char *p = s, *end = s + MIN(n, 4096); p < end;) {
        int sc = uni(utf8_next(&p, end))->script;
        if (sc == SC_HIRAGANA || sc == SC_KATAKANA) return SC_HIRAGANA;
        if (sc == SC_HANGUL) kind = SC_HANGUL;
        if (sc == SC_BOPOMOFO) kind = SC_BOPOMOFO;
    }
    return kind;
}
static Face *pick_face(const Ch *c, int n, TextStyle st, Face *main, Face *last, const char *all, int nall, int *han) {
    if (wants_emoji(c, n)) { Face *e = emoji_face(); if (e && face_glyph(e, c[0].cp)) return e; }
    // Full-width signs and brackets belong to the characters around them; many a Latin font has them too, narrow and thin
    bool wide = ((c[0].cp >= 0x3000 && c[0].cp < 0x3040) || (c[0].cp >= 0xFF00 && c[0].cp < 0xFFF0)) && main && !face_glyph(main, 0x4E00);
    if (main && !wide && has_all(main, c, n)) return main;
    int sc = uni(c[0].cp)->script, kind = 0;
    if (sc == SC_HIRAGANA || sc == SC_KATAKANA) kind = SC_HIRAGANA;
    else if (sc == SC_HANGUL) kind = SC_HANGUL;
    else if (sc == SC_HAN || (c[0].cp >= 0x2E80 && c[0].cp < 0x3100) || (c[0].cp >= 0xFF00 && c[0].cp < 0xFFF0)) kind = *han ? *han : (*han = han_kind(all, nall));
    if (wide) { Face *f = fallback_face(0x4E00, st, kind); if (f && has_all(f, c, n)) return f; }
    if (last && last != main && !last->cbdt.n && !kind && has_all(last, c, n)) return last;
    Face *f = fallback_face(c[0].cp, st, kind);
    if (!f) {
        Face *e = emoji_face();
        if (e && face_glyph(e, c[0].cp)) return e;
    }
    return f ? f : main;
}

// ── From characters to glyphs ───────────────────────────────────
static int neighbour_join(const char *s, int n, int at, int dir) { // whether the letter next to `at` can join with ours
    for (int k = 0; k < 32; k++) {
        const char *p;
        if (dir < 0) { if (at <= 0) return 0; at = utf8_prev(s, at); p = s + at; }
        else { if (at >= n) return 0; p = s + at; }
        int t = uni(utf8_next(&p, s + n))->join;
        if (dir > 0) at = (int)(p - s);
        if (t != JT_T) return t == JT_D || t == JT_C || t == (dir < 0 ? JT_L : JT_R);
    }
    return 0;
}
static void emit(Glyphs *out, const Shape *sh, Face *f, TextStyle st, float *pen) {
    float k = st.size / (float)f->units;
    for (int i = 0; i < sh->it.n; i++) {
        const Item *it = &sh->it.v[i];
        Glyph g = {.face = f, .glyph = it->glyph, .x = *pen + it->dx * k, .advance = it->adv * k, .byte = it->byte, .y = -it->dy * k, .rtl = sh->rtl};
        if (st.track != 0 && (i + 1 == sh->it.n || sh->it.v[i + 1].byte != it->byte)) g.advance += st.track;
        *pen += g.advance;
        vec_push(out, g);
    }
}
static Vec(Ch) chars; // what shape_piece works with, kept from one time to the next
static Vec(u32) cps;
static Vec(int) at;
static Shape sh;
static Glyphs made;
// One stretch of one direction. The characters around it decide how its ends join.
static void shape_piece(TextStyle st, const char *s, int n, int from, int to, int origin, bool rtl, Glyphs *out, float *pen) {
    if (rough) {
        for (int i = from, next; i < to; i = next) {
            next = text_next_cluster(s, to, i);
            float w = (u8)s[i] < ' ' && s[i] != '\t' ? 0 : st.size * ((u8)s[i] >= 0xE3 ? 1 : 0.52f) + st.track;
            vec_push(out, ((Glyph){.x = *pen, .advance = w, .byte = i - origin, .rtl = rtl}));
            *pen += w;
        }
        return;
    }
    chars.n = 0;
    int cluster = from, han = 0;
    for (const char *p = s + from, *end = s + to; p < end;) {
        int byte = (int)(p - s);
        u32 cp = utf8_next(&p, end);
        bool first = byte >= cluster;
        if (first) cluster = text_next_cluster(s, to, byte);
        if ((cp < 32 && cp != '\t') || (cp >= 0x7F && cp < 0xA0) || cp == 0x2028 || cp == 0x2029) cp = 0x2060; // has a place, but no width
        vec_push(&chars, ((Ch){.cp = cp, .byte = byte, .first = first, .script = uni(cp)->script}));
    }
    Face *main = style_face(st), *last = NULL;
    for (int i = 0, j; i < chars.n; i = j) {
        for (j = i + 1; j < chars.n && !chars.v[j].first; j++) {}
        Face *f = pick_face(chars.v + i, j - i, st, main, last, s, n, &han);
        for (int k = i; k < j; k++) { chars.v[k].face = f; if (k > i) chars.v[k].byte = chars.v[i].byte; }
        last = f;
    }
    int script = SC_COMMON; // what has no script of its own goes with what is before it, or else after it
    for (int i = chars.n - 1; i >= 0; i--) if (chars.v[i].script > SC_INHERITED) script = chars.v[i].script;
    for (int i = 0; i < chars.n; i++) { if (chars.v[i].script > SC_INHERITED) script = chars.v[i].script; else chars.v[i].script = (u8)script; }
    int k = rtl ? chars.n : 0;
    while (rtl ? k > 0 : k < chars.n) {
        int a = k, b = k; // the next item, from the left
#define SAME(x, y) (chars.v[x].face == chars.v[y].face && (chars.v[x].script == chars.v[y].script || (chars.v[x].face && chars.v[x].face->cbdt.n))) // no face: no font at all was found
        if (rtl) { a--; while (a > 0 && (!chars.v[a].first || (SAME(a - 1, b - 1) && b - a < MAX_ITEM)) && b - a < 2 * MAX_ITEM) a--; k = a; }
        else { b++; while (b < chars.n && (!chars.v[b].first || (SAME(b, a) && b - a < MAX_ITEM)) && b - a < 2 * MAX_ITEM) b++; k = b; }
#undef SAME
        Face *f = chars.v[a].face;
        if (!f) continue;
        cps.n = at.n = 0;
        for (int i = a; i < b; i++) { vec_push(&cps, chars.v[i].cp); vec_push(&at, chars.v[i].byte - origin); }
        int end = b < chars.n ? chars.v[b].byte : to;
        shape_run(f, st, f->cbdt.n ? SC_COMMON : chars.v[a].script, rtl, cps.v, at.v, b - a, neighbour_join(s, n, chars.v[a].byte, -1), neighbour_join(s, n, end, 1), &sh);
        emit(out, &sh, f, st, pen);
    }
    if (sh.it.cap > 8192) { vec_free(&sh.it); vec_free(&chars); vec_free(&cps); vec_free(&at); }
}

// ── The cache of runs ───────────────────────────────────────────
typedef struct { Run run; u64 key; u32 used; Glyph g[]; } RunSlot;
static RunSlot **slots;
static int cap, count;
static size_t bytes;
static u32 frame;

static void slot_drop(RunSlot *r) {
    explicit_bzero(r, sizeof *r + (size_t)r->run.n * sizeof(Glyph));
    free(r);
}
static void slots_resize(int size, u32 oldest) {
    RunSlot **t = xcalloc((size_t)size, sizeof *t);
    count = 0;
    bytes = 0;
    for (int i = 0; i < cap; i++) {
        RunSlot *r = slots[i];
        if (!r) continue;
        if (r->used < oldest) { slot_drop(r); continue; }
        u32 h = (u32)(r->key >> 9) & (u32)(size - 1);
        while (t[h]) h = (h + 1) & (u32)(size - 1);
        t[h] = r;
        count++;
        bytes += sizeof *r + (size_t)r->run.n * sizeof(Glyph);
    }
    free(slots);
    slots = t;
    cap = size;
}
static const Run *run_of(TextStyle st, const char *s, int n, int from, int to, int dir) { // dir -1: a paragraph of its own
    struct { float size, track; u32 bits, ctx; } k = {st.size, st.track, (u32)st.weight | (u32)st.family << 16 | (u32)st.italic << 24 | (u32)st.tabular << 25 | (u32)rough << 26, 3};
    if (dir >= 0) {
        k.ctx = 4 | (u32)dir;
        if (to > from && ((u8)s[from] >= 0xD8 || (u8)s[to - 1] >= 0x80))
            k.ctx |= (u32)neighbour_join(s, n, from, -1) << 3 | (u32)neighbour_join(s, n, to, 1) << 4;
    }
    u64 key = hash_bytes(s + from, (size_t)(to - from), hash_bytes(&k, sizeof k, 3));
    if (count * 2 >= cap) slots_resize(cap ? cap * 2 : 1024, 0);
    u32 h = (u32)(key >> 9) & (u32)(cap - 1);
    for (; slots[h]; h = (h + 1) & (u32)(cap - 1)) if (slots[h]->key == key) { slots[h]->used = frame; return &slots[h]->run; }
    float pen = 0;
    made.n = 0;
    if (st.size > 0 && st.size < 4096 && to > from) {
        if (dir >= 0) shape_piece(st, s, n, from, to, from, dir, &made, &pen);
        else if (!text_may_be_rtl(s, n)) shape_piece(st, s, n, 0, n, 0, false, &made, &pen);
        else {
            u8 *lv = xmalloc((size_t)n);
            int base = text_base_dir(s, n), max = 1;
            text_levels(s, n, base, lv);
            for (int i = 1; i < n; i++) max += lv[i] != lv[i - 1];
            TextPiece *pc = xmalloc((size_t)(max + 1) * sizeof *pc);
            int np = text_visual(s, lv, 0, n, base, pc, max + 1);
            for (int i = 0; i < np; i++) shape_piece(st, s, n, pc[i].from, pc[i].to, 0, pc[i].rtl, &made, &pen);
            free(pc);
            free(lv);
        }
    }
    RunSlot *r = xmalloc(sizeof *r + (size_t)made.n * sizeof(Glyph));
    if (made.n) memcpy(r->g, made.v, (size_t)made.n * sizeof(Glyph));
    r->run = (Run){r->g, made.n, pen, to - from};
    r->key = key;
    r->used = frame;
    slots[h] = r;
    count++;
    bytes += sizeof *r + (size_t)made.n * sizeof(Glyph);
    if (made.cap > 16384) vec_free(&made);
    return &r->run;
}
static int len_of(const char *s, int n) { return n >= 0 ? s ? n : 0 : s ? (int)strlen(s) : 0; }
const Run *text_run(TextStyle st, const char *s, int n) {
    n = len_of(s, n);
    return run_of(st, s ? s : "", n, 0, n, -1);
}
const Run *text_run_in(TextStyle st, const char *s, int n, int from, int to, bool rtl) {
    n = len_of(s, n);
    to = CLAMP(to, 0, n);
    from = CLAMP(from, 0, to);
    return run_of(st, s ? s : "", n, from, to, rtl);
}
void text_gc(void) {
    frame++;
    glyphs_gc();
    if (frame % 128 && bytes < 6u << 20) return;
    u32 keep = bytes < 6u << 20 ? 256 : bytes < 24u << 20 ? 16 : 1;
    slots_resize(MAX(cap, 1024), frame > keep ? frame - keep : 0);
    int want = 1024;
    while (want < count * 3) want *= 2;
    if (want < cap) slots_resize(want, 0);
}

void text_wipe(void) {
    for (int i = 0; i < cap; i++) if (slots[i]) slot_drop(slots[i]), slots[i] = NULL;
    count = 0, bytes = 0;
#define WIPE(v_) do { if ((v_).v) explicit_bzero((v_).v, (size_t)(v_).cap * sizeof *(v_).v); vec_free(&(v_)); } while (0)
    WIPE(chars); WIPE(cps); WIPE(at); WIPE(sh.it); WIPE(made);
#undef WIPE
}

// ── Carets ──────────────────────────────────────────────────────
typedef struct { int from, to; float x0, x1; bool rtl; } Cell; // one character as the reader sees it
typedef Vec(Cell) Cells;
static int by_byte(const void *a, const void *b) { return ((const Cell *)a)->from - ((const Cell *)b)->from; }
static const Cells *cells_of(const Run *r, const char *s) { // in the order of the text
    static Cells raw, out;
    raw.n = out.n = 0;
    float pen = 0;
    bool sorted = true;
    for (int i = 0; i < r->n;) {
        Cell c = {.from = r->g[i].byte, .x0 = pen, .rtl = r->g[i].rtl};
        for (; i < r->n && r->g[i].byte == c.from; i++) pen += r->g[i].advance;
        c.x1 = pen;
        if (raw.n && raw.v[raw.n - 1].from > c.from) sorted = false;
        vec_push(&raw, c);
    }
    if (!sorted) qsort(raw.v, (size_t)raw.n, sizeof *raw.v, by_byte);
    for (int i = 0; i < raw.n; i++) {
        Cell c = raw.v[i];
        c.to = i + 1 < raw.n ? raw.v[i + 1].from : r->bytes;
        int parts = 0;
        for (int b = c.from; b < c.to; parts++) b = text_next_cluster(s, r->bytes, b);
        if (parts <= 1) { vec_push(&out, c); continue; }
        float w = (c.x1 - c.x0) / (float)parts; // a ligature: its letters share it evenly
        for (int b = c.from, k = 0; b < c.to; k++) {
            int e = MIN(text_next_cluster(s, r->bytes, b), c.to);
            float a = c.rtl ? c.x1 - w * (float)(k + 1) : c.x0 + w * (float)k;
            vec_push(&out, ((Cell){b, e, a, a + w, c.rtl}));
            b = e;
        }
    }
    return &out;
}
float run_pos(const Run *r, const char *s, int byte) {
    const Cells *c = cells_of(r, s);
    if (!c->n) return 0;
    for (int i = 0; i < c->n; i++) if (byte < c->v[i].to || (byte <= c->v[i].from)) return c->v[i].rtl ? c->v[i].x1 : c->v[i].x0;
    const Cell *z = &c->v[c->n - 1];
    return z->rtl ? z->x0 : z->x1;
}
int run_hit(const Run *r, const char *s, float x) {
    const Cells *c = cells_of(r, s);
    const Cell *best = NULL;
    float near = 1e30f;
    for (int i = 0; i < c->n; i++) {
        const Cell *q = &c->v[i];
        if (q->x1 <= q->x0 && c->n > 1) continue; // nothing to point at
        float d = x < q->x0 ? q->x0 - x : x > q->x1 ? x - q->x1 : 0;
        if (d < near) near = d, best = q;
    }
    if (!best) return 0;
    return (x < (best->x0 + best->x1) / 2) != best->rtl ? best->from : best->to;
}
int run_spans(const Run *r, const char *s, int from, int to, float (*out)[2], int max) {
    const Cells *c = cells_of(r, s);
    int n = 0;
    for (int i = 0; i < c->n; i++) {
        const Cell *q = &c->v[i];
        if (q->from < from || q->from >= to || q->x1 <= q->x0) continue;
        float a = q->x0, b = q->x1;
        for (int k = 0; k < n;) { // grow what it touches
            if (a <= out[k][1] + 0.01f && b >= out[k][0] - 0.01f) {
                a = MIN(a, out[k][0]); b = MAX(b, out[k][1]);
                memmove(out + k, out + k + 1, (size_t)(--n - k) * sizeof *out);
            } else k++;
        }
        if (n == max) { if (max) out[n - 1][1] = MAX(out[n - 1][1], b); continue; }
        int k = n++;
        for (; k > 0 && out[k - 1][0] > a; k--) out[k][0] = out[k - 1][0], out[k][1] = out[k - 1][1];
        out[k][0] = a; out[k][1] = b;
    }
    return n;
}

// ── Measuring ───────────────────────────────────────────────────
float text_width(TextStyle st, const char *s, int n) { return text_run(st, s, n)->width; }
float text_ascent(TextStyle st) { Face *f = rough ? NULL : style_face(st); return f ? f->ascent * st.size : st.size; }
float text_descent(TextStyle st) { Face *f = rough ? NULL : style_face(st); return f ? f->descent * st.size : st.size * 0.25f; }
int text_hit(TextStyle st, const char *s, int n, float x) { return run_hit(text_run(st, s, n), s, x); }
float text_pos(TextStyle st, const char *s, int n, int byte) { return run_pos(text_run(st, s, n), s, byte); }
int text_fit(TextStyle st, const char *s, int n, float width) {
    const Run *r = text_run(st, s, n);
    if (r->width <= width) return r->bytes;
    const Cells *c = cells_of(r, s);
    float sum = 0;
    for (int i = 0; i < c->n; i++) if ((sum += c->v[i].x1 - c->v[i].x0) > width) return c->v[i].from;
    return r->bytes;
}
