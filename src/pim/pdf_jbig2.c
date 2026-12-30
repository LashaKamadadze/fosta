// JBIG2 (ITU-T T.88), the format scanners put into PDFs: pages of black and white put
// together from regions. Letters are kept once and stamped where they occur.
#include "pim/pdf_mq.h"
#include "pim/pdf_priv.h"

// ── Bitmaps: a byte for each pixel, with eight zeros after every row ──
typedef struct { int w, h; size_t stride; u8 *px; } Bm;
typedef Vec(Bm *) Bms;
// ── Huffman tables ──────────────────────────────────────────────
typedef struct { i32 low; u8 len, extra, kind; } HLine; // kind: a range going up, one going down, or "nothing" (OOB)
enum { H_UP, H_DOWN, H_NONE };
typedef struct { HLine *line; u16 *order; int n; u32 first[34]; int count[34], start[34]; } HTable; // canonical codes
typedef struct Seg { u32 num; int type; Bms symbols; bool dict; Bm *region; HTable *table; u8 *gb, *gr; int pattern_w, pattern_h; } Seg;
typedef struct { const u8 *p; size_t n, at; } HBits; // at: in bits
typedef struct {
    Bms all;            // every bitmap there is, to free them
    i64 room;           // bytes of bitmaps still allowed
    Vec(Seg *) segs;
    Vec(HTable *) tables;
    HTable *standard[15];
    Bm *page;
    int op;             // how regions meet the page unless they say otherwise
    int want_h;
} Jb2;

static Bm *bm_new(Jb2 *j, i64 w, i64 h) {
    if (w < 0 || h < 0 || w > 1 << 20 || h > 1 << 20 || w * h > MAX_PIXELS || (j->room -= (w + 8) * h + 64) < 0 || !work((w + 8) * h / 8 + 100)) return NULL;
    Bm *b = xmalloc(sizeof *b);
    *b = (Bm){(int)w, (int)h, (size_t)w + 8, xcalloc((size_t)(w + 8), (size_t)h)};
    vec_push(&j->all, b);
    return b;
}
static inline int bm_at(const Bm *b, int x, int y) { return x >= 0 && y >= 0 && x < b->w && y < b->h ? b->px[(size_t)y * b->stride + (size_t)x] : 0; }
enum { OP_OR, OP_AND, OP_XOR, OP_XNOR, OP_REPLACE };
static void bm_draw(Bm *to, const Bm *b, i64 x, i64 y, int op) {
    i64 x0 = MAX(0, -x), x1 = MIN(b->w, to->w - x), y0 = MAX(0, -y), y1 = MIN(b->h, to->h - y);
    if (x0 >= x1 || y0 >= y1 || !work((x1 - x0) * (y1 - y0) / 4 + 30)) return;
    for (i64 r = y0; r < y1; r++) {
        const u8 *s = b->px + (size_t)r * b->stride + x0;
        u8 *d = to->px + (size_t)(y + r) * to->stride + x + x0;
        size_t n = (size_t)(x1 - x0);
        switch (op) {
        case OP_OR: for (size_t i = 0; i < n; i++) d[i] |= s[i]; break;
        case OP_AND: for (size_t i = 0; i < n; i++) d[i] &= s[i]; break;
        case OP_XOR: for (size_t i = 0; i < n; i++) d[i] ^= s[i]; break;
        case OP_XNOR: for (size_t i = 0; i < n; i++) d[i] = d[i] == s[i]; break;
        default: memcpy(d, s, n);
        }
    }
}
static Bm *bm_cut(Jb2 *j, const Bm *b, int x, int w) { // a column of a strip
    Bm *o = bm_new(j, w, b->h);
    if (o) bm_draw(o, b, -(i64)x, 0, OP_REPLACE);
    return o;
}

// ── Generic regions ─────────────────────────────────────────────
// The pixels a template looks at: na on the row two above, nb on the one above, nc on this
// one; the first two reach ra and rb to the right. Read row by row they make the context.
static const struct { u8 na, ra, sa, nb, rb, sb, nc; u16 same; } GENERIC[4] = {
    {5, 2, 11, 7, 3, 4, 4, 0x9B25}, {4, 2, 9, 6, 3, 3, 3, 0x0795}, {3, 1, 7, 5, 2, 2, 2, 0x00E5}, {0, 0, 0, 6, 2, 4, 4, 0x0195}};
static const struct { u8 bit; i8 x, y; } MOVABLE[4][4] = { // pixels that may be told to look elsewhere
    {{4, 3, -1}, {10, -3, -1}, {11, 2, -2}, {15, -2, -2}}, {{3, 3, -1}}, {{2, 2, -1}}, {{4, 2, -1}}};
static bool generic_region(Bm *b, Mq *m, u8 *cx, int t, bool typical, const i8 *at, const Bm *skip) {
    int na = GENERIC[t].na, nb = GENERIC[t].nb, nc = GENERIC[t].nc, ra = GENERIC[t].ra, rb = GENERIC[t].rb, sa = GENERIC[t].sa, sb = GENERIC[t].sb, moved = 0, same = 0;
    struct { int bit, x, y; } move[4];
    u32 keep = ~0u, ma = (1u << na) - 1, mb = (1u << nb) - 1, mc = (1u << nc) - 1;
    for (int i = 0; i < (t ? 1 : 4); i++) {
        if (at[2 * i] == MOVABLE[t][i].x && at[2 * i + 1] == MOVABLE[t][i].y) continue;
        move[moved].bit = MOVABLE[t][i].bit;
        move[moved].x = at[2 * i];
        move[moved++].y = at[2 * i + 1];
        keep &= ~(1u << MOVABLE[t][i].bit);
    }
    u8 *zero = xcalloc(b->stride, 1);
    bool ok = true;
    for (int y = 0; y < b->h && ok; y++) {
        u8 *row = b->px + (size_t)y * b->stride;
        const u8 *r1 = y > 0 ? row - b->stride : zero, *r2 = y > 1 ? r1 - b->stride : zero;
        ok = work((i64)b->w * (9 + 4 * moved) + 20);
        if (typical && (same ^= mq_bit(m, &cx[GENERIC[t].same]))) { memcpy(row, r1, (size_t)b->w); continue; }
        u32 a = 0, v = 0, c = 0;
        for (int i = 0; i < ra; i++) a = a << 1 | r2[i];
        for (int i = 0; i < rb; i++) v = v << 1 | r1[i];
        for (int x = 0; x < b->w; x++) {
            a = (a << 1 | r2[x + ra]) & ma;
            v = (v << 1 | r1[x + rb]) & mb;
            if (skip && skip->px[(size_t)y * skip->stride + (size_t)x]) { c = c << 1 & mc; continue; }
            u32 k = a << sa | v << sb | c;
            if (moved) {
                k &= keep;
                for (int i = 0; i < moved; i++) k |= (u32)bm_at(b, x + move[i].x, y + move[i].y) << move[i].bit;
            }
            int bit = mq_bit(m, &cx[k]);
            row[x] = (u8)bit;
            c = (c << 1 | (u32)bit) & mc;
        }
    }
    free(zero);
    return ok;
}
static size_t mmr_region(Bm *b, const u8 *p, size_t n) { // fax, group 4; returns the bytes it took
    Buf rows = {0};
    size_t used = b->w && b->h ? ccitt_decode(p, n, -1, b->w, b->h, false, true, &rows) : 0, stride = ((size_t)b->w + 7) / 8;
    for (int y = 0; y < b->h && ((size_t)y + 1) * stride <= rows.n; y++)
        for (int x = 0; x < b->w; x++) b->px[(size_t)y * b->stride + (size_t)x] = (u8)rows.p[(size_t)y * stride + (size_t)x / 8] >> (7 - x % 8) & 1;
    buf_free(&rows);
    return used;
}

// ── Refinement: a bitmap that is nearly another one ─────────────
static bool refine_region(Bm *b, Mq *m, u8 *cx, int t, bool typical, const Bm *ref, i64 dx, i64 dy, const i8 *at) {
    if (llabs(dx) > 1 << 20 || llabs(dy) > 1 << 20) return false;
    int ox = (int)dx, oy = (int)dy, same = 0;
    for (int y = 0; y < b->h; y++) {
        if (!work((i64)b->w * 45 + 20)) return false;
        if (typical) same ^= mq_bit(m, &cx[t ? 0x80 : 0x100]);
        for (int x = 0; x < b->w; x++) {
            int rx = x - ox, ry = y - oy, near[9], sum = 0;
            for (int i = 0; i < 9; i++) sum += near[i] = bm_at(ref, rx - 1 + i % 3, ry - 1 + i / 3);
            u8 *to = &b->px[(size_t)y * b->stride + (size_t)x];
            if (same && (sum == 0 || sum == 9)) { *to = (u8)near[4]; continue; }
            int k = bm_at(b, x - 1, y) | bm_at(b, x + 1, y - 1) << 1 | bm_at(b, x, y - 1) << 2;
            if (t) k |= bm_at(b, x - 1, y - 1) << 3 | near[8] << 4 | near[7] << 5 | near[5] << 6 | near[4] << 7 | near[3] << 8 | near[1] << 9;
            else k |= bm_at(b, x + at[0], y + at[1]) << 3 | near[8] << 4 | near[7] << 5 | near[6] << 6 | near[5] << 7 | near[4] << 8 | near[3] << 9 | near[2] << 10 |
                      near[1] << 11 | bm_at(ref, rx + at[2], ry + at[3]) << 12;
            *to = (u8)mq_bit(m, &cx[k]);
        }
    }
    return true;
}

// ── Huffman tables: the standard ones (annex B), and from the file ──
#define UP(l, n, x) {l, n, x, H_UP}
#define DOWN(l, n) {l, n, 32, H_DOWN}
#define NONE(n) {0, n, 0, H_NONE}
static const HLine STANDARD[] = {
    UP(0,1,4), UP(16,2,8), UP(272,3,16), UP(65808,3,32), {0},
    UP(0,1,0), UP(1,2,0), UP(2,3,0), UP(3,4,3), UP(11,5,6), UP(75,6,32), NONE(6), {0},
    UP(-256,8,8), UP(0,1,0), UP(1,2,0), UP(2,3,0), UP(3,4,3), UP(11,5,6), DOWN(-257,8), UP(75,7,32), NONE(6), {0},
    UP(1,1,0), UP(2,2,0), UP(3,3,0), UP(4,4,3), UP(12,5,6), UP(76,5,32), {0},
    UP(-255,7,8), UP(1,1,0), UP(2,2,0), UP(3,3,0), UP(4,4,3), UP(12,5,6), DOWN(-256,7), UP(76,6,32), {0},
    UP(-2048,5,10), UP(-1024,4,9), UP(-512,4,8), UP(-256,4,7), UP(-128,5,6), UP(-64,5,5), UP(-32,4,5), UP(0,2,7), UP(128,3,7), UP(256,3,8), UP(512,4,9),
        UP(1024,4,10), DOWN(-2049,6), UP(2048,6,32), {0},
    UP(-1024,4,9), UP(-512,3,8), UP(-256,4,7), UP(-128,5,6), UP(-64,5,5), UP(-32,4,5), UP(0,4,5), UP(32,5,5), UP(64,5,6), UP(128,4,7), UP(256,3,8), UP(512,3,9),
        UP(1024,3,10), DOWN(-1025,5), UP(2048,5,32), {0},
    UP(-15,8,3), UP(-7,9,1), UP(-5,8,1), UP(-3,9,0), UP(-2,7,0), UP(-1,4,0), UP(0,2,1), UP(2,5,0), UP(3,6,0), UP(4,3,4), UP(20,6,1), UP(22,4,4), UP(38,4,5),
        UP(70,5,6), UP(134,5,7), UP(262,6,7), UP(390,7,8), UP(646,6,10), DOWN(-16,9), UP(1670,9,32), NONE(2), {0},
    UP(-31,8,4), UP(-15,9,2), UP(-11,8,2), UP(-7,9,1), UP(-5,7,1), UP(-3,4,1), UP(-1,3,1), UP(1,3,1), UP(3,5,1), UP(5,6,1), UP(7,3,5), UP(39,6,2), UP(43,4,5),
        UP(75,4,6), UP(139,5,7), UP(267,5,8), UP(523,6,8), UP(779,7,9), UP(1291,6,11), DOWN(-32,9), UP(3339,9,32), NONE(2), {0},
    UP(-21,7,4), UP(-5,8,0), UP(-4,7,0), UP(-3,5,0), UP(-2,2,2), UP(2,5,0), UP(3,6,0), UP(4,7,0), UP(5,8,0), UP(6,2,6), UP(70,5,5), UP(102,6,5), UP(134,6,6),
        UP(198,6,7), UP(326,6,8), UP(582,6,9), UP(1094,6,10), UP(2118,7,11), DOWN(-22,8), UP(4166,8,32), NONE(2), {0},
    UP(1,1,0), UP(2,2,1), UP(4,4,0), UP(5,4,1), UP(7,5,1), UP(9,5,2), UP(13,6,2), UP(17,7,2), UP(21,7,3), UP(29,7,4), UP(45,7,5), UP(77,7,6), UP(141,7,32), {0},
    UP(1,1,0), UP(2,2,0), UP(3,3,1), UP(5,5,0), UP(6,5,1), UP(8,6,1), UP(10,7,0), UP(11,7,1), UP(13,7,2), UP(17,7,3), UP(25,7,4), UP(41,8,5), UP(73,8,32), {0},
    UP(1,1,0), UP(2,3,0), UP(3,4,0), UP(4,5,0), UP(5,4,1), UP(7,3,3), UP(15,6,1), UP(17,6,2), UP(21,6,3), UP(29,6,4), UP(45,6,5), UP(77,7,6), UP(141,7,32), {0},
    UP(-2,3,0), UP(-1,3,0), UP(0,1,0), UP(1,3,0), UP(2,3,0), {0},
    UP(-24,7,4), UP(-8,6,2), UP(-4,5,1), UP(-2,4,0), UP(-1,3,0), UP(0,1,0), UP(1,3,0), UP(2,4,0), UP(3,5,1), UP(5,6,2), UP(9,7,4), DOWN(-25,7), UP(25,7,32), {0}};
static HTable *table_new(Jb2 *j, const HLine *line, int n) { // codes are given out by length, then in the order of the lines
    HTable *t = xcalloc(1, sizeof *t);
    vec_push(&j->tables, t);
    t->n = n;
    t->line = xmalloc((size_t)n * sizeof *line + 1);
    t->order = xmalloc((size_t)n * sizeof *t->order + 1);
    if (n) memcpy(t->line, line, (size_t)n * sizeof *line);
    int k = 0;
    u32 code = 0;
    for (int l = 1; l < 33; l++) {
        t->start[l] = k;
        for (int i = 0; i < n; i++) if (line[i].len == l) t->order[k++] = (u16)i;
        t->count[l] = k - t->start[l];
        t->first[l] = code = (code + (u32)t->count[l - 1]) << 1;
    }
    return t;
}
static const HTable *standard(Jb2 *j, int b) { // B.1 is 1
    if (!j->standard[b - 1]) {
        const HLine *l = STANDARD;
        for (int i = 1; i < b; i++, l++) while (l->len) l++;
        int n = 0;
        while (l[n].len) n++;
        j->standard[b - 1] = table_new(j, l, n);
    }
    return j->standard[b - 1];
}
static u32 h_bits(HBits *b, int n) {
    u32 v = 0;
    for (; n--; b->at++) v = v << 1 | (b->at / 8 < b->n ? b->p[b->at / 8] >> (7 - b->at % 8) & 1u : 0);
    return v;
}
static void h_align(HBits *b) { b->at = (b->at + 7) & ~(size_t)7; }
static const HLine *h_code(HBits *b, const HTable *t) {
    u32 code = 0;
    for (int l = 1; l < 33; l++) {
        code = code << 1 | h_bits(b, 1);
        if (code - t->first[l] < (u32)t->count[l]) return &t->line[t->order[t->start[l] + (int)(code - t->first[l])]];
    }
    return NULL;
}
static HTable *table_segment(Jb2 *j, const u8 *p, size_t n) { // the lines written out
    if (n < 9) return NULL;
    HBits b = {p, n, 72};
    int ps = (p[0] >> 1 & 7) + 1, rs = (p[0] >> 4 & 7) + 1;
    i64 at = (i32)be32(p + 1), high = (i32)be32(p + 5), low = at;
    Vec(HLine) v = {0};
    while (at < high && v.n < 60000 && b.at < 8 * n) {
        int len = (int)h_bits(&b, ps), extra = (int)h_bits(&b, rs);
        if (extra > 32) break;
        vec_push(&v, ((HLine){(i32)at, (u8)len, (u8)extra, H_UP}));
        at += (i64)1 << extra;
    }
    vec_push(&v, ((HLine)DOWN((i32)(low - 1), (u8)h_bits(&b, ps))));
    vec_push(&v, ((HLine)UP((i32)at, (u8)h_bits(&b, ps), 32)));
    if (p[0] & 1) vec_push(&v, ((HLine)NONE((u8)h_bits(&b, ps))));
    HTable *t = table_new(j, v.v, v.n);
    vec_free(&v);
    return t;
}
#undef UP
#undef DOWN
#undef NONE

// ── Numbers, in either coding ───────────────────────────────────
typedef enum { I_DT, I_FS, I_DS, I_IT, I_RI, I_RDW, I_RDH, I_RDX, I_RDY, I_DH, I_DW, I_AI, I_EX, I_COUNT } Kind;
typedef struct {
    bool huff, bad;
    Mq mq;
    HBits hb;
    u8 ints[I_COUNT][512];
    u8 *ids;          // contexts of symbol numbers
    int id_len;       // their length in bits
    u8 *gb, *gr;      // contexts of generic and refinement regions
} Dec;
static bool number(Dec *d, Kind k, const HTable *t, i32 *v) { // false: nothing (OOB), or broken
    *v = 0;
    if (!work(100)) { d->bad = true; return false; }
    if (d->huff) {
        const HLine *l = t ? h_code(&d->hb, t) : NULL;
        if (!l || d->hb.at > 8 * d->hb.n + 64) { d->bad = true; return false; }
        if (l->kind == H_NONE) return false;
        u32 more = h_bits(&d->hb, l->extra);
        *v = (i32)(l->kind == H_DOWN ? (u32)l->low - more : (u32)l->low + more);
        return true;
    }
    static const struct { u8 bits; u16 base; } STEP[6] = {{2, 0}, {4, 4}, {6, 20}, {8, 84}, {12, 340}, {32, 4436}};
    u8 *cx = d->ints[k];
    u32 prev = 1, val = 0;
    #define BIT() ({ int b_ = mq_bit(&d->mq, &cx[prev]); prev = prev < 256 ? prev << 1 | (u32)b_ : ((prev << 1 | (u32)b_) & 511) | 256; b_; })
    int minus = BIT(), s = 0;
    while (s < 5 && BIT()) s++;
    for (int i = 0; i < STEP[s].bits; i++) val = val << 1 | (u32)BIT();
    #undef BIT
    val += STEP[s].base;
    if (minus && !val) return false;
    *v = (i32)(minus ? 0 - val : val);
    return true;
}
static u32 symbol_id(Dec *d, const HTable *codes) {
    if (d->huff) {
        const HLine *l = codes ? h_code(&d->hb, codes) : NULL;
        if (!l) d->bad = true;
        return l ? (u32)l->low : 0;
    }
    u32 prev = 1;
    for (int i = 0; i < d->id_len; i++) prev = prev << 1 | (u32)mq_bit(&d->mq, &d->ids[prev]);
    return prev - (1u << d->id_len);
}
static int bits_for(u32 n) { return n > 1 ? 32 - __builtin_clz(n - 1) : 0; }

// ── Text regions: symbols set in strips ─────────────────────────
typedef struct {
    bool refine, turned;
    int strip_bits, corner, op, gap, rt; // gap: added between two symbols; rt: refinement template
    u32 count;
    i8 at[4];
    const HTable *fs, *ds, *dt, *rdw, *rdh, *rdx, *rdy, *size, *codes;
} TextOpt;
enum { C_BOTTOM_LEFT, C_TOP_LEFT, C_BOTTOM_RIGHT, C_TOP_RIGHT };
static Bm *refined(Jb2 *j, Dec *d, const Bm *from, const TextOpt *o) { // a symbol with corrections
    i32 w, h, x, y, size = 0;
    if (!number(d, I_RDW, o->rdw, &w) || !number(d, I_RDH, o->rdh, &h) || !number(d, I_RDX, o->rdx, &x) || !number(d, I_RDY, o->rdy, &y)) return NULL;
    if (d->huff) {
        if (!number(d, I_COUNT, o->size, &size)) return NULL;
        h_align(&d->hb);
        size_t at = MIN(d->hb.at / 8, d->hb.n);
        d->mq = mq_new(d->hb.p + at, d->hb.n - at);
    }
    Bm *b = bm_new(j, (i64)from->w + w, (i64)from->h + h);
    if (!b || !refine_region(b, &d->mq, d->gr, o->rt, false, from, (w >> 1) + (i64)x, (h >> 1) + (i64)y, o->at)) return NULL;
    if (d->huff) d->hb.at += 8 * (size_t)MAX(size, 0);
    return b;
}
static bool text_region(Jb2 *j, Dec *d, Bm *to, const TextOpt *o, Bm *const *sym, u32 nsym) {
    i32 v;
    if (!number(d, I_DT, o->dt, &v)) return false;
    i64 strip = -((i64)v << o->strip_bits), first = 0;
    for (u32 done = 0; done < o->count;) {
        if (!number(d, I_DT, o->dt, &v)) return false;
        strip += (i64)v << o->strip_bits;
        if (!number(d, I_FS, o->fs, &v)) return false;
        i64 s = first += v;
        for (bool start = true;; start = false) {
            if (!start) {
                if (!number(d, I_DS, o->ds, &v)) { if (d->bad) return false; break; }
                s += v + o->gap;
            }
            if (done++ >= o->count) return true;
            i32 t = 0, again = 0;
            if (o->strip_bits) { if (d->huff) t = (i32)h_bits(&d->hb, o->strip_bits); else number(d, I_IT, NULL, &t); }
            u32 id = symbol_id(d, o->codes);
            if (o->refine) { if (d->huff) again = (i32)h_bits(&d->hb, 1); else number(d, I_RI, NULL, &again); }
            if (d->bad || id >= nsym || !sym[id] || llabs(s) > 1 << 28 || llabs(strip) > 1 << 28) return false;
            const Bm *b = sym[id];
            if (again && !(b = refined(j, d, b, o))) return false;
            int along = (o->turned ? b->h : b->w) - 1;
            bool far = o->turned ? o->corner == C_BOTTOM_LEFT || o->corner == C_BOTTOM_RIGHT : o->corner >= C_BOTTOM_RIGHT;
            if (far) s += along;
            i64 x = o->turned ? strip + t : s, y = o->turned ? s : strip + t;
            if (o->corner >= C_BOTTOM_RIGHT) x -= b->w - 1;
            if (o->corner == C_BOTTOM_LEFT || o->corner == C_BOTTOM_RIGHT) y -= b->h - 1;
            bm_draw(to, b, x, y, o->op);
            if (!far) s += along;
        }
    }
    return true;
}

// ── Segments ────────────────────────────────────────────────────
typedef struct { const u8 *p; size_t n; Seg *const *ref; int refs; Seg *seg; } In; // the data of a segment, and those it refers to
static u32 get(In *in, int bytes) { // zeros when there is no more
    u32 v = 0;
    for (; bytes--; ) { v = v << 8 | (in->n ? *in->p : 0u); if (in->n) in->p++, in->n--; }
    return v;
}
static const HTable *user_table(const In *in, int *used) { // tables are taken in the order they are referred to
    for (int i = 0, k = 0; i < in->refs; i++) if (in->ref[i]->table && k++ == *used) { ++*used; return in->ref[i]->table; }
    return NULL;
}
static void dec_free(Dec *d, bool contexts) { free(d->ids); if (contexts) free(d->gb), free(d->gr); }

static bool symbol_dict(Jb2 *j, In *in) {
    u32 fl = get(in, 2);
    bool huff = fl & 1, agg = fl >> 1 & 1;
    int t = fl >> 10 & 3, rt = fl >> 12 & 1, used = 0;
    i8 at[8] = {0};
    TextOpt o = {.refine = true, .corner = C_TOP_LEFT, .rt = rt};
    if (!huff) for (int i = 0; i < (t ? 2 : 8); i++) at[i] = (i8)get(in, 1);
    if (agg && !rt) for (int i = 0; i < 4; i++) o.at[i] = (i8)get(in, 1);
    u32 out = get(in, 4), fresh = get(in, 4), old = 0;
    const HTable *dh = NULL, *dw = NULL, *size = NULL, *count = NULL;
    if (huff) {
        dh = (fl >> 2 & 3) == 3 ? user_table(in, &used) : standard(j, 4 + (fl >> 2 & 1));
        dw = (fl >> 4 & 3) == 3 ? user_table(in, &used) : standard(j, 2 + (fl >> 4 & 1));
        size = fl >> 6 & 1 ? user_table(in, &used) : standard(j, 1);
        count = fl >> 7 & 1 ? user_table(in, &used) : standard(j, 1);
        o.fs = standard(j, 6); o.ds = standard(j, 8); o.dt = standard(j, 11);
        o.rdw = o.rdh = o.rdx = o.rdy = standard(j, 15);
        o.size = standard(j, 1);
    }
    Bms sym = {0};
    const Seg *last = NULL;
    for (int i = 0; i < in->refs; i++) if (in->ref[i]->dict) {
        last = in->ref[i];
        for (int k = 0; k < last->symbols.n && work(3); k++) vec_push(&sym, last->symbols.v[k]);
    }
    old = (u32)sym.n;
    if (fresh > 1 << 22 || out > old + fresh) { vec_free(&sym); return false; }
    Dec d = {.huff = huff, .id_len = bits_for(old + fresh), .hb = {in->p, in->n, 0}};
    d.gb = xcalloc(1 << 16, 1);
    d.gr = xcalloc(1 << 13, 1);
    if (fl >> 8 & 1 && last && last->gb) { memcpy(d.gb, last->gb, 1 << 16); memcpy(d.gr, last->gr, 1 << 13); }
    if (huff) d.id_len = MAX(d.id_len, 1);
    else d.mq = mq_new(in->p, in->n);
    if (agg && !huff) d.ids = xcalloc((size_t)2 << d.id_len, 1);
    if (agg && huff && old + fresh < 60000) { // the numbers of symbols, all of one length
        HLine *l = xcalloc(old + fresh, sizeof *l);
        for (u32 i = 0; i < old + fresh; i++) l[i] = (HLine){(i32)i, (u8)d.id_len, 0, H_UP};
        o.codes = table_new(j, l, (int)(old + fresh));
        free(l);
    }
    bool ok = true;
    Vec(int) widths = {0};
    i64 h = 0;
    while (ok && (u32)sym.n + (u32)widths.n < old + fresh) { // classes of one height
        i32 v;
        if (!(ok = number(&d, I_DH, dh, &v))) break;
        h += v;
        i64 w = 0, total = 0;
        widths.n = 0;
        while (ok) {
            if (!number(&d, I_DW, dw, &v)) { ok = !d.bad; break; }
            if ((u32)sym.n + (u32)widths.n >= old + fresh) { ok = false; break; }
            w += v;
            total += w;
            if (w < 0 || h < 0 || w > 65535 || h > 65535 || total > 1 << 24) { ok = false; break; }
            if (huff && !agg) { vec_push(&widths, (int)w); continue; }
            Bm *b = NULL;
            if (!agg) {
                b = bm_new(j, w, h);
                ok = b && generic_region(b, &d.mq, d.gb, t, false, at, NULL);
            } else {
                if (!(ok = number(&d, I_AI, count, &v))) break;
                if (v == 1) { // one symbol, corrected; the text region around it is left out
                    u32 id = symbol_id(&d, o.codes);
                    i32 x, y, n = 0;
                    ok = !d.bad && id < (u32)sym.n && number(&d, I_RDX, o.rdx, &x) && number(&d, I_RDY, o.rdy, &y) && (!huff || number(&d, I_COUNT, o.size, &n));
                    if (!ok) break;
                    if (huff) { h_align(&d.hb); size_t from = MIN(d.hb.at / 8, d.hb.n); d.mq = mq_new(d.hb.p + from, d.hb.n - from); }
                    b = bm_new(j, w, h);
                    ok = b && refine_region(b, &d.mq, d.gr, rt, false, sym.v[id], x, y, o.at);
                    if (huff) d.hb.at += 8 * (size_t)MAX(n, 0);
                } else {
                    o.count = (u32)MAX(v, 0);
                    b = bm_new(j, w, h);
                    ok = b && text_region(j, &d, b, &o, sym.v, (u32)sym.n);
                }
            }
            if (ok) vec_push(&sym, b);
        }
        if (!ok || !huff || agg || !widths.n) { widths.n = 0; continue; }
        // All of a height in one strip
        i32 bytes;
        Bm *strip = bm_new(j, total, h);
        if (!(ok = number(&d, I_COUNT, size, &bytes) && strip)) break;
        h_align(&d.hb);
        size_t from = MIN(d.hb.at / 8, d.hb.n), left = d.hb.n - from, row = ((size_t)total + 7) / 8;
        if (bytes > 0) mmr_region(strip, d.hb.p + from, MIN(left, (size_t)bytes));
        else {
            for (i64 y = 0; y < h && ((size_t)y + 1) * row <= left; y++) for (i64 x = 0; x < total; x++)
                strip->px[(size_t)y * strip->stride + (size_t)x] = d.hb.p[from + (size_t)y * row + (size_t)x / 8] >> (7 - x % 8) & 1;
            bytes = (i32)MIN(row * (size_t)h, left);
        }
        d.hb.at += 8 * (size_t)bytes;
        for (int i = 0, x = 0; i < widths.n && ok; x += widths.v[i++]) { Bm *b = bm_cut(j, strip, x, widths.v[i]); ok = b; if (ok) vec_push(&sym, b); }
        widths.n = 0;
    }
    vec_free(&widths);
    // Which of all these go out: runs, in turn left and taken. A dictionary cut off gives what it has.
    Seg *s = in->seg;
    s->dict = true;
    bool take = false;
    for (u32 i = 0; ok && i < (u32)sym.n; take = !take) {
        i32 run;
        if (!number(&d, I_EX, standard(j, 1), &run) || run < 0) break;
        for (; run-- && i < (u32)sym.n; i++) if (take) vec_push(&s->symbols, sym.v[i]);
    }
    if (!ok) for (int i = (int)old; i < sym.n; i++) vec_push(&s->symbols, sym.v[i]);
    if (fl >> 9 & 1) { s->gb = d.gb; s->gr = d.gr; }
    dec_free(&d, !(fl >> 9 & 1));
    vec_free(&sym);
    return ok;
}

typedef struct { i64 w, h, x, y; int op; } Place;
static Place read_place(In *in) {
    Place p = {.w = get(in, 4), .h = get(in, 4), .x = (i32)get(in, 4), .y = (i32)get(in, 4)};
    p.op = (int)get(in, 1) & 7;
    return p;
}
static void put_region(Jb2 *j, In *in, Bm *b, Place at) { // onto the page, or kept for a later segment
    int kind = in->seg->type & 3;
    if (!b) return;
    if (kind == 0) { in->seg->region = b; return; }
    if (j->page) bm_draw(j->page, b, at.x, at.y, at.op > OP_REPLACE ? OP_OR : at.op);
}
static void text_segment(Jb2 *j, In *in) {
    Place at = read_place(in);
    u32 fl = get(in, 2);
    bool huff = fl & 1;
    TextOpt o = {.refine = fl >> 1 & 1, .strip_bits = fl >> 2 & 3, .corner = fl >> 4 & 3, .turned = fl >> 6 & 1, .op = fl >> 7 & 3, .gap = fl >> 10 & 31, .rt = fl >> 15 & 1};
    if (o.gap > 15) o.gap -= 32;
    int used = 0;
    if (huff) {
        u32 hf = get(in, 2);
        #define PICK(shift, a, b, c) ({ u32 k_ = hf >> (shift) & 3; k_ == 3 ? user_table(in, &used) : standard(j, k_ == 0 ? (a) : k_ == 1 ? (b) : (c)); })
        o.fs = PICK(0, 6, 7, 7); o.ds = PICK(2, 8, 9, 10); o.dt = PICK(4, 11, 12, 13);
        o.rdw = PICK(6, 14, 15, 15); o.rdh = PICK(8, 14, 15, 15); o.rdx = PICK(10, 14, 15, 15); o.rdy = PICK(12, 14, 15, 15);
        #undef PICK
        o.size = hf >> 14 & 1 ? user_table(in, &used) : standard(j, 1);
    }
    if (o.refine && !o.rt) for (int i = 0; i < 4; i++) o.at[i] = (i8)get(in, 1);
    o.count = get(in, 4);
    Bms sym = {0};
    for (int i = 0; i < in->refs; i++) for (int k = 0; in->ref[i]->dict && k < in->ref[i]->symbols.n && work(3); k++) vec_push(&sym, in->ref[i]->symbols.v[k]);
    Dec d = {.huff = huff, .id_len = bits_for((u32)sym.n), .hb = {in->p, in->n, 0}, .gr = xcalloc(1 << 13, 1)};
    if (huff) { // the codes of the symbols come first, their lengths packed like in a zip file
        HLine run[35], *l = xcalloc((size_t)sym.n + 1, sizeof *l);
        for (int i = 0; i < 35; i++) run[i] = (HLine){i, (u8)h_bits(&d.hb, 4), 0, H_UP};
        const HTable *rt = table_new(j, run, 35);
        for (int i = 0; i < sym.n && !d.bad && work(60);) {
            const HLine *c = h_code(&d.hb, rt);
            if (!c) { d.bad = true; break; }
            int len = c->low, n = 1;
            if (len == 32) { n = 3 + (int)h_bits(&d.hb, 2); len = i ? l[i - 1].len : 0; }
            else if (len > 32) { n = len == 33 ? 3 + (int)h_bits(&d.hb, 3) : 11 + (int)h_bits(&d.hb, 7); len = 0; }
            for (; n-- && i < sym.n; i++) l[i] = (HLine){i, (u8)len, 0, H_UP};
        }
        h_align(&d.hb);
        if (sym.n < 65536) o.codes = table_new(j, l, sym.n);
        free(l);
    } else {
        d.mq = mq_new(in->p, in->n);
        d.ids = xcalloc((size_t)2 << d.id_len, 1);
    }
    Bm *b = bm_new(j, at.w, at.h);
    if (b && fl >> 9 & 1) for (int y = 0; y < b->h; y++) memset(b->px + (size_t)y * b->stride, 1, (size_t)b->w);
    if (b && !d.bad) text_region(j, &d, b, &o, sym.v, (u32)sym.n);
    dec_free(&d, true);
    vec_free(&sym);
    put_region(j, in, b, at);
}
static void generic_segment(Jb2 *j, In *in) {
    Place at = read_place(in);
    int fl = (int)get(in, 1), t = fl >> 1 & 3;
    i8 a[8] = {0};
    if (!(fl & 1)) for (int i = 0; i < (t ? 2 : 8); i++) a[i] = (i8)get(in, 1);
    Bm *b = bm_new(j, at.w, at.h);
    if (!b) return;
    if (fl & 1) mmr_region(b, in->p, in->n);
    else {
        u8 *cx = xcalloc(1 << 16, 1);
        Mq m = mq_new(in->p, in->n);
        generic_region(b, &m, cx, t, fl >> 3 & 1, a, NULL);
        free(cx);
    }
    put_region(j, in, b, at);
}
static void refine_segment(Jb2 *j, In *in) {
    Place at = read_place(in);
    int fl = (int)get(in, 1);
    i8 a[4] = {0};
    if (!(fl & 1)) for (int i = 0; i < 4; i++) a[i] = (i8)get(in, 1);
    const Bm *from = NULL;
    for (int i = 0; i < in->refs; i++) if (in->ref[i]->region) from = in->ref[i]->region;
    Bm *b = bm_new(j, at.w, at.h), *copy = NULL;
    if (!from && b && j->page && (copy = bm_new(j, at.w, at.h))) { bm_draw(copy, j->page, -at.x, -at.y, OP_REPLACE); from = copy; }
    if (!b || !from) return;
    u8 *cx = xcalloc(1 << 13, 1);
    Mq m = mq_new(in->p, in->n);
    refine_region(b, &m, cx, fl & 1, fl >> 1 & 1, from, 0, 0, a);
    free(cx);
    if (copy) at.op = OP_REPLACE;
    put_region(j, in, b, at);
}
static void pattern_dict(Jb2 *j, In *in) {
    int fl = (int)get(in, 1), t = fl >> 1 & 3, w = (int)get(in, 1), h = (int)get(in, 1);
    i64 count = (i64)get(in, 4) + 1;
    Bm *all = w && h && count <= 1 << 20 ? bm_new(j, count * w, h) : NULL;
    if (!all) return;
    if (fl & 1) mmr_region(all, in->p, in->n);
    else {
        u8 *cx = xcalloc(1 << 16, 1);
        Mq m = mq_new(in->p, in->n);
        generic_region(all, &m, cx, t, false, (i8[8]){(i8)-w, 0, -3, -1, 2, -2, -2, -2}, NULL);
        free(cx);
    }
    for (int i = 0; i < count; i++) { Bm *b = bm_cut(j, all, i * w, w); if (!b) return; vec_push(&in->seg->symbols, b); }
    in->seg->pattern_w = w;
    in->seg->pattern_h = h;
}
static void halftone_segment(Jb2 *j, In *in) { // a grid of patterns, chosen by a picture in shades of grey
    Place at = read_place(in);
    int fl = (int)get(in, 1), t = fl >> 1 & 3;
    i64 gw = get(in, 4), gh = get(in, 4), gx = (i32)get(in, 4), gy = (i32)get(in, 4), rx = get(in, 2), ry = get(in, 2);
    const Seg *pat = NULL;
    for (int i = 0; i < in->refs; i++) if (in->ref[i]->pattern_w) pat = in->ref[i];
    Bm *b = bm_new(j, at.w, at.h);
    if (!b || !pat) return;
    if (fl >> 7) for (int y = 0; y < b->h; y++) memset(b->px + (size_t)y * b->stride, 1, (size_t)b->w);
    #define GRID_X(m, n) ((gx + (m) * ry + (n) * rx) >> 8)
    #define GRID_Y(m, n) ((gy + (m) * rx - (n) * ry) >> 8)
    Bm *skip = NULL, *plane = NULL, *value = bm_new(j, gw, gh);
    if (!value) return;
    if (fl >> 3 & 1) {
        if (!(skip = bm_new(j, gw, gh)) || !work(10 * gw * gh)) return;
        for (i64 m = 0; m < gh; m++) for (i64 n = 0; n < gw; n++) {
            i64 x = GRID_X(m, n), y = GRID_Y(m, n);
            skip->px[(size_t)m * skip->stride + (size_t)n] = x + pat->pattern_w <= 0 || x >= b->w || y + pat->pattern_h <= 0 || y >= b->h;
        }
    }
    u8 *cx = xcalloc(1 << 16, 1);
    u32 *gray = xcalloc((size_t)(gw * gh) + 1, sizeof *gray);
    Mq m = mq_new(in->p, in->n);
    for (int k = bits_for((u32)pat->symbols.n) - 1; k >= 0; k--) { // one plane for each bit, as a Gray code
        if (!(plane = bm_new(j, gw, gh)) || !work(3 * gw * gh)) break;
        if (fl & 1) { size_t took = mmr_region(plane, in->p, in->n); in->p += took; in->n -= took; }
        else generic_region(plane, &m, cx, t, false, (i8[8]){t <= 1 ? 3 : 2, -1, -3, -1, 2, -2, -2, -2}, skip);
        for (size_t i = 0; i < (size_t)gh * value->stride; i++) value->px[i] ^= plane->px[i];
        for (i64 y = 0; y < gh; y++) for (i64 x = 0; x < gw; x++) gray[y * gw + x] = gray[y * gw + x] << 1 | value->px[(size_t)y * value->stride + (size_t)x];
    }
    for (i64 y = 0; y < gh && work(1); y++) for (i64 x = 0; x < gw; x++)
        bm_draw(b, pat->symbols.v[MIN(gray[y * gw + x], (u32)pat->symbols.n - 1)], GRID_X(y, x), GRID_Y(y, x), fl >> 4 & 7);
    free(cx);
    free(gray);
    put_region(j, in, b, at);
    #undef GRID_X
    #undef GRID_Y
}
static void page_info(Jb2 *j, In *in, int w, int h) {
    i64 pw = get(in, 4), ph = get(in, 4);
    get(in, 8);
    int fl = (int)get(in, 1);
    if (ph == UINT32_MAX) ph = h; // to be told by the stripes: the picture's dictionary knows
    j->page = bm_new(j, pw, ph);
    if (!j->page) j->page = bm_new(j, w, h);
    if (j->page && fl >> 2 & 1) for (int y = 0; y < j->page->h; y++) memset(j->page->px + (size_t)y * j->page->stride, 1, (size_t)j->page->w);
}

static void read_segments(Jb2 *j, const u8 *p, size_t n, int w, int h) {
    while (n >= 11 && work(500)) {
        In in = {p, n, NULL, 0, NULL};
        u32 num = get(&in, 4), fl = get(&in, 1), refs = get(&in, 1);
        if (refs >> 5 == 7) {
            refs = (refs & 31) << 24 | get(&in, 3);
            if (refs > in.n) return;
            get(&in, (int)(refs + 8) / 8);
        } else refs >>= 5;
        int size = num <= 256 ? 1 : num <= 65536 ? 2 : 4;
        if ((u64)refs * (u64)size > in.n) return;
        Vec(Seg *) to = {0};
        for (u32 i = 0; i < refs; i++) {
            u32 r = get(&in, size);
            work(2 * j->segs.n);
            for (int k = 0; k < j->segs.n; k++) if (j->segs.v[k]->num == r) { vec_push(&to, j->segs.v[k]); break; }
        }
        get(&in, fl >> 6 & 1 ? 4 : 1); // the page: in a PDF there is only one
        size_t len = get(&in, 4), have = in.n;
        const u8 *body = in.p;
        int type = fl & 63;
        if (len == UINT32_MAX && type == 38 && have > 18) { // of unknown length: ends with 00 00 or FF AC, and the number of rows
            const char *end = body[17] & 1 ? "\0\0" : "\xFF\xAC";
            const u8 *e = memmem(body + 18, have - 18, end, 2);
            len = e ? (size_t)(e - body) + 6 : have;
        }
        len = MIN(len, have);
        in.n = len;
        in.ref = to.v;
        in.refs = to.n;
        Seg *s = in.seg = xcalloc(1, sizeof *s);
        s->num = num;
        s->type = type;
        vec_push(&j->segs, s);
        switch (type) {
        case 0: symbol_dict(j, &in); break;
        case 4: case 6: case 7: text_segment(j, &in); break;
        case 16: pattern_dict(j, &in); break;
        case 20: case 22: case 23: halftone_segment(j, &in); break;
        case 36: case 38: case 39: generic_segment(j, &in); break;
        case 40: case 42: case 43: refine_segment(j, &in); break;
        case 48: page_info(j, &in, w, h); break;
        case 53: s->table = table_segment(j, in.p, in.n); break;
        default: break; // ends of stripes and pages, comments
        }
        vec_free(&to);
        p = body + len;
        n = have - len;
    }
}
bool jbig2_decode(const u8 *globals, size_t gn, const u8 *p, size_t n, int w, int h, Buf *out) {
    Jb2 *j = xcalloc(1, sizeof *j);
    j->room = 400 << 20;
    if (gn) read_segments(j, globals, gn, w, h);
    read_segments(j, p, n, w, h);
    bool ok = j->page != NULL;
    size_t stride = ((size_t)w + 7) / 8;
    u8 *row = xmalloc(stride);
    for (int y = 0; y < h && ok; y++) { // in PDF ink is 0
        memset(row, 255, stride);
        if (y < j->page->h) for (int x = 0; x < MIN(w, j->page->w); x++) row[x / 8] ^= (u8)(j->page->px[(size_t)y * j->page->stride + (size_t)x] << (7 - x % 8));
        buf_add(out, row, stride);
    }
    free(row);
    for (int i = 0; i < j->all.n; i++) { free(j->all.v[i]->px); free(j->all.v[i]); }
    for (int i = 0; i < j->segs.n; i++) { Seg *s = j->segs.v[i]; vec_free(&s->symbols); free(s->gb); free(s->gr); free(s); }
    for (int i = 0; i < j->tables.n; i++) { free(j->tables.v[i]->line); free(j->tables.v[i]->order); free(j->tables.v[i]); }
    vec_free(&j->all);
    vec_free(&j->segs);
    vec_free(&j->tables);
    free(j);
    return ok;
}
