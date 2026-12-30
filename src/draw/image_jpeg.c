// JPEG: baseline and progressive reading, baseline writing.
#include "draw/image_priv.h"
#include <math.h>

static const u8 ZIG[64 + 16] = {
    0,1,8,16,9,2,3,10,17,24,32,25,18,11,4,5,12,19,26,33,40,48,41,34,27,20,13,6,7,14,21,28,
    35,42,49,56,57,50,43,36,29,22,15,23,30,37,44,51,58,59,52,45,38,31,39,46,53,60,61,54,47,55,62,63,
    63,63,63,63,63,63,63,63,63,63,63,63,63,63,63,63}; // a run may overshoot by 15
// How the fast transform scales row and column k
static const float AAN[8] = {1, 1.387039845f, 1.306562965f, 1.175875602f, 1, 0.785694958f, 0.541196100f, 0.275899379f};

enum { FAST = 9 };
typedef struct { u16 fast[1 << FAST]; u8 val[256]; int maxcode[18], delta[17]; } JHuff; // fast: length << 8 | symbol
typedef struct { int id, h, v, tq, td, ta, pred, bw, bh, sw, sh; i16 *coef; u8 *plane; } JComp;
typedef struct {
    const u8 *p; size_t n, at;
    u64 bits; int nb, spent; // spent: bits made up after the data ended
    u16 qt[4][64];
    JHuff dc[4], ac[4];
    JComp c[4];
    size_t charged; // input up to here has been paid for
    int nc, w, h, hmax, vmax, restart, eobrun, ss, se, ah, al, turn, adobe;
    bool prog, scanned, jfif;
} Jpg;

// ── Bits and codes ──────────────────────────────────────────────
static void refill_slow(Jpg *j) {
    while (j->nb <= 56) {
        u64 b = 0;
        if (j->at < j->n && (j->p[j->at] != 0xFF || (j->at + 1 < j->n && !j->p[j->at + 1]))) {
            b = j->p[j->at];
            j->at += b == 0xFF ? 2 : 1;
        } else j->spent += 8;
        j->bits |= b << (56 - j->nb);
        j->nb += 8;
    }
}
static inline void need32(Jpg *j) {
    if (j->nb >= 32) return;
    if (j->at + 4 <= j->n) {
        u32 v = be32(j->p + j->at);
        if (!((~v - 0x01010101u) & v & 0x80808080u)) { // no FF among the four
            j->bits |= (u64)v << (32 - j->nb);
            j->nb += 32;
            j->at += 4;
            return;
        }
    }
    refill_slow(j);
}
static inline u32 bits(Jpg *j, int n) { // n 0..16, after need32
    u32 v = (u32)(j->bits >> 32 >> (32 - n));
    j->bits <<= n;
    j->nb -= n;
    return v;
}
static inline int bit(Jpg *j) { if (j->nb < 1) need32(j); return (int)bits(j, 1); }
static inline int extended(Jpg *j, int n) { // the signed number of n bits
    if (!n) return 0;
    int v = (int)bits(j, n);
    return v < 1 << (n - 1) ? v - (1 << n) + 1 : v;
}
static inline int symbol(Jpg *j, const JHuff *h) {
    need32(j);
    u32 e = h->fast[j->bits >> (64 - FAST)];
    if (e) { j->bits <<= e >> 8; j->nb -= (int)(e >> 8); return (int)(e & 255); }
    int code = (int)(j->bits >> 48);
    for (int l = FAST + 1; l <= 16; l++)
        if (code < h->maxcode[l]) {
            int i = (code >> (16 - l)) + h->delta[l];
            j->bits <<= l;
            j->nb -= l;
            return h->val[i & 255];
        }
    j->bits <<= 16;
    j->nb -= 16;
    return 0;
}
static void read_huff(Jpg *j, const u8 *d, size_t n) {
    while (n >= 17) {
        JHuff *h = (d[0] >> 4 ? j->ac : j->dc) + (d[0] & 3);
        int total = 0, code = 0, k = 0;
        for (int i = 1; i <= 16; i++) total += d[i];
        if (total > 256 || n < 17 + (size_t)total) return;
        *h = (JHuff){0};
        memcpy(h->val, d + 17, (size_t)total);
        for (int l = 1; l <= 16; l++, code <<= 1) {
            h->delta[l] = k - code;
            for (int i = 0; i < d[l]; i++, code++, k++)
                if (l <= FAST && code < 1 << l) for (int f = code << (FAST - l), e = f + (1 << (FAST - l)); f < e; f++) h->fast[f] = (u16)(l << 8 | h->val[k]);
            h->maxcode[l] = d[l] ? code << (16 - l) : 0;
        }
        d += 17 + total;
        n -= 17 + (size_t)total;
    }
}

// ── Inverse transform: Arai, Agui and Nakajima, eight at a time ──
typedef float f8 __attribute__((vector_size(32)));
typedef int i8v __attribute__((vector_size(32)));
typedef i16 i8s __attribute__((vector_size(16)));
typedef u8 u8v __attribute__((vector_size(8)));
#define IDCT_1D(v) do { \
    f8 a0 = v[0] + v[4], a1 = v[0] - v[4], a3 = v[2] + v[6], a2 = (v[2] - v[6]) * 1.414213562f - a3; \
    f8 e0 = a0 + a3, e3 = a0 - a3, e1 = a1 + a2, e2 = a1 - a2; \
    f8 z13 = v[5] + v[3], z10 = v[5] - v[3], z11 = v[1] + v[7], z12 = v[1] - v[7]; \
    f8 o7 = z11 + z13, z5 = (z10 + z12) * 1.847759065f; \
    f8 o6 = z5 - z10 * 2.613125930f - o7, o5 = (z11 - z13) * 1.414213562f - o6, o4 = z5 - z12 * 1.082392200f - o5; \
    v[0] = e0 + o7; v[7] = e0 - o7; v[1] = e1 + o6; v[6] = e1 - o6; \
    v[2] = e2 + o5; v[5] = e2 - o5; v[3] = e3 + o4; v[4] = e3 - o4; } while (0)
#define SHUF(a, b, ...) __builtin_shufflevector(a, b, __VA_ARGS__)
static inline void transpose(f8 v[8]) {
    f8 a[8], b[8];
    for (int i = 0; i < 4; i++) {
        a[2 * i] = SHUF(v[i], v[i + 4], 0, 8, 1, 9, 2, 10, 3, 11);
        a[2 * i + 1] = SHUF(v[i], v[i + 4], 4, 12, 5, 13, 6, 14, 7, 15);
    }
    for (int i = 0; i < 4; i++) {
        b[2 * i] = SHUF(a[i], a[i + 4], 0, 8, 1, 9, 2, 10, 3, 11);
        b[2 * i + 1] = SHUF(a[i], a[i + 4], 4, 12, 5, 13, 6, 14, 7, 15);
    }
    for (int i = 0; i < 4; i++) {
        v[2 * i] = SHUF(b[i], b[i + 4], 0, 8, 1, 9, 2, 10, 3, 11);
        v[2 * i + 1] = SHUF(b[i], b[i + 4], 4, 12, 5, 13, 6, 14, 7, 15);
    }
}
static void idct(const i16 *in, const float *q, bool flat, u8 *out, size_t stride) {
    if (flat) {
        int d = CLAMP((int)floorf((float)in[0] * q[0] + 128.5f), 0, 255);
        for (int y = 0; y < 8; y++) memset(out + (size_t)y * stride, d, 8);
        return;
    }
    f8 v[8];
    for (int i = 0; i < 8; i++) {
        i8s s;
        f8 k;
        memcpy(&s, in + 8 * i, 16);
        memcpy(&k, q + 8 * i, 32);
        v[i] = __builtin_convertvector(s, f8) * k;
    }
    IDCT_1D(v);
    transpose(v);
    IDCT_1D(v);
    transpose(v);
    for (int i = 0; i < 8; i++) {
        i8v t = __builtin_convertvector(v[i] + 128.5f, i8v);
        t &= t > 0;
        t |= t > 255;
        u8v b = __builtin_convertvector(t, u8v);
        memcpy(out + (size_t)i * stride, &b, 8);
    }
}

// ── Blocks ──────────────────────────────────────────────────────
static bool block_baseline(Jpg *j, JComp *c, i16 *b) { // returns whether only the mean is set
    c->pred = (int)((u32)c->pred + (u32)extended(j, symbol(j, &j->dc[c->td]) & 15));
    b[0] = (i16)c->pred;
    const JHuff *h = &j->ac[c->ta];
    bool flat = true;
    for (int k = 1; k < 64; k++) {
        int rs = symbol(j, h), r = rs >> 4, s = rs & 15;
        if (!s) { if (r != 15) break; k += 15; continue; }
        k += r;
        b[ZIG[k]] = (i16)extended(j, s);
        flat = false;
    }
    return flat;
}
static inline void refine(Jpg *j, i16 *q) {
    int p1 = 1 << j->al;
    if (bit(j) && !(abs(*q) & p1)) *q = (i16)(*q + (*q > 0 ? p1 : -p1));
}
static void block_progressive(Jpg *j, JComp *c, i16 *b) {
    if (!j->ss) {
        if (!j->ah) {
            c->pred = (int)((u32)c->pred + (u32)extended(j, symbol(j, &j->dc[c->td]) & 15));
            b[0] = (i16)((u32)c->pred << j->al);
        } else if (bit(j)) b[0] = (i16)(b[0] | 1 << j->al);
        return;
    }
    const JHuff *h = &j->ac[c->ta];
    if (!j->ah) {
        if (j->eobrun) { j->eobrun--; return; }
        for (int k = j->ss; k <= j->se; k++) {
            int rs = symbol(j, h), r = rs >> 4, s = rs & 15;
            if (!s) {
                if (r < 15) { j->eobrun = (1 << r) - 1 + (r ? (int)bits(j, r) : 0); break; }
                k += 15;
                continue;
            }
            k += r;
            b[ZIG[k]] = (i16)((u32)extended(j, s) << j->al);
        }
        return;
    }
    int k = j->ss;
    if (!j->eobrun) {
        for (; k <= j->se; k++) {
            int rs = symbol(j, h), r = rs >> 4, s = rs & 15, v = 0;
            if (s) v = bits(j, 1) ? 1 << j->al : -(1 << j->al);
            else if (r < 15) { j->eobrun = (1 << r) + (r ? (int)bits(j, r) : 0); break; }
            for (; k <= j->se; k++) {
                i16 *q = &b[ZIG[k]];
                if (*q) refine(j, q);
                else if (!r--) { if (v) *q = (i16)v; break; }
            }
        }
    }
    if (j->eobrun) {
        for (; k <= j->se; k++) if (b[ZIG[k]]) refine(j, &b[ZIG[k]]);
        j->eobrun--;
    }
}
static void one_block(Jpg *j, JComp *c, const float *q, int x, int y) {
    if (j->prog) { block_progressive(j, c, c->coef + ((size_t)y * (size_t)c->bw + (size_t)x) * 64); return; }
    i16 b[64] = {0};
    bool flat = block_baseline(j, c, b);
    idct(b, q, flat, c->plane + (size_t)y * 8 * (size_t)c->bw * 8 + (size_t)x * 8, (size_t)c->bw * 8);
}
static void scale_quant(const Jpg *j, const JComp *c, float q[64]) {
    for (int i = 0; i < 64; i++) q[i] = (float)j->qt[c->tq][i] * AAN[i / 8] * AAN[i % 8] / 8;
}
static bool scan(Jpg *j, JComp **sc, int ns) { // false when there has been enough work
    float q[4][64];
    int mw = (j->w + 8 * j->hmax - 1) / (8 * j->hmax), mh = (j->h + 8 * j->vmax - 1) / (8 * j->vmax);
    if (ns == 1) mw = (sc[0]->sw + 7) / 8, mh = (sc[0]->sh + 7) / 8;
    for (int i = 0; i < ns; i++) scale_quant(j, sc[i], q[i]);
    // What a block costs even when it takes no bits: its transform, or a walk over what is there already
    i64 cost = 0;
    for (int i = 0; i < ns; i++) cost += (ns == 1 ? 1 : sc[i]->h * sc[i]->v) * (!j->prog ? 100 : j->ss && j->ah ? 15 + 2 * (j->se - j->ss) : 15);
    j->charged = j->at;
    int total = mw * mh, every = j->restart ? j->restart : total;
    for (int m = 0; m < total;) {
        j->nb = j->eobrun = j->spent = 0;
        j->bits = 0;
        for (int i = 0; i < j->nc; i++) j->c[i].pred = 0;
        // Once the data has run out, the rest of this stretch stays as it was
        for (int end = MIN(total, m + every); m < end; m++) {
            int mx = m % mw, my = m / mw;
            if (ns == 1) one_block(j, sc[0], q[0], mx, my);
            else for (int i = 0; i < ns; i++)
                for (int v = 0; v < sc[i]->v; v++) for (int h = 0; h < sc[i]->h; h++)
                    one_block(j, sc[i], q[i], mx * sc[i]->h + h, my * sc[i]->v + v);
            if (j->spent > j->nb + 32) { m = end; break; }
            i64 bytes = (i64)(j->at - j->charged);
            j->charged = j->at;
            if (!work(cost + 25 * bytes)) return false;
        }
        while (j->at + 1 < j->n && (j->p[j->at] != 0xFF || !j->p[j->at + 1] || j->p[j->at + 1] == 0xFF)) j->at++; // to the next marker
        if (m >= total || j->at + 1 >= j->n || j->p[j->at + 1] < 0xD0 || j->p[j->at + 1] > 0xD7) return true;
        j->at += 2;
        if (!work(100)) return false;
    }
    return true;
}

// ── Markers ─────────────────────────────────────────────────────
static int exif_turn(const u8 *p, size_t n) {
    if (n < 14 || memcmp(p, "Exif\0\0", 6)) return 1;
    p += 6;
    n -= 6;
    bool le = p[0] == 'I';
#define E16(o) (le ? le16(p + (o)) : be16(p + (o)))
    size_t ifd = le ? le32(p + 4) : be32(p + 4);
    if (ifd + 2 > n) return 1;
    size_t count = E16(ifd);
    for (size_t i = 0; i < count && ifd + 2 + 12 * (i + 1) <= n; i++) {
        size_t e = ifd + 2 + 12 * i;
        if (E16(e) == 0x112) return (int)E16(e + 8);
    }
#undef E16
    return 1;
}
static bool start_frame(Jpg *j, const u8 *d, size_t n) {
    if (n < 6 || j->nc || d[0] != 8) return false;
    int nc = d[5];
    j->h = (int)be16(d + 1);
    j->w = (int)be16(d + 3);
    if (!j->w || !j->h || (nc != 1 && nc != 3 && nc != 4) || n < 6 + 3 * (size_t)nc || (i64)j->w * j->h > MAX_PIXELS) return false;
    for (int i = 0; i < nc; i++) {
        JComp *c = &j->c[i];
        c->id = d[6 + 3 * i]; c->h = d[7 + 3 * i] >> 4; c->v = d[7 + 3 * i] & 15; c->tq = d[8 + 3 * i] & 3;
        if (c->h < 1 || c->h > 4 || c->v < 1 || c->v > 4) return false;
        if (nc == 1) c->h = c->v = 1; // the factors mean nothing when there is only one
        j->hmax = MAX(j->hmax, c->h);
        j->vmax = MAX(j->vmax, c->v);
    }
    j->nc = nc;
    for (int i = 0; i < nc; i++) {
        JComp *c = &j->c[i];
        c->bw = (j->w + 8 * j->hmax - 1) / (8 * j->hmax) * c->h;
        c->bh = (j->h + 8 * j->vmax - 1) / (8 * j->vmax) * c->v;
        c->sw = (j->w * c->h + j->hmax - 1) / j->hmax;
        c->sh = (j->h * c->v + j->vmax - 1) / j->vmax;
        size_t size = (size_t)c->bw * (size_t)c->bh * 64;
        c->plane = xmalloc(size);
        memset(c->plane, 128, size);
        if (j->prog) c->coef = xcalloc(size, sizeof *c->coef);
    }
    return true;
}
static void jpg_free(Jpg *j) {
    if (!j) return;
    for (int i = 0; i < 4; i++) free(j->c[i].coef), free(j->c[i].plane);
    free(j);
}
static Jpg *jpg_read(const u8 *p, size_t n) {
    if (n < 4 || p[0] != 0xFF || p[1] != 0xD8) return NULL;
    Jpg *j = xcalloc(1, sizeof *j);
    j->p = p; j->n = n; j->at = 2; j->turn = 1; j->adobe = -1;
    for (int scans = 0; j->at + 4 <= n;) {
        if (p[j->at] != 0xFF) { j->at++; continue; }
        int m = p[j->at + 1];
        if (m == 0xFF || m == 0 || (m >= 0xD0 && m <= 0xD8)) { j->at += m == 0xFF ? 1 : 2; continue; }
        if (m == 0xD9) break;
        size_t len = be16(p + j->at + 2);
        const u8 *d = p + j->at + 4;
        if (len < 2 || j->at + 2 + len > n) break;
        size_t dn = len - 2;
        j->at += 2 + len;
        if (m == 0xDB) {
            for (size_t size; dn >= 65; d += size, dn -= size) {
                bool wide = d[0] >> 4;
                size = wide ? 129 : 65;
                if (dn < size) break;
                for (int i = 0; i < 64; i++) j->qt[d[0] & 3][ZIG[i]] = wide ? (u16)be16(d + 1 + i * 2) : d[1 + i];
            }
        } else if (m == 0xC4) read_huff(j, d, dn);
        else if (m == 0xC0 || m == 0xC1 || m == 0xC2) {
            if (j->nc) break; // only one picture to a file
            j->prog = m == 0xC2;
            if (!start_frame(j, d, dn)) break;
            work_for_pixels((i64)j->w * j->h);
        } else if (m == 0xDD && dn >= 2) j->restart = (int)be16(d);
        else if (m == 0xE0 && dn >= 5 && !memcmp(d, "JFIF", 5)) j->jfif = true;
        else if (m == 0xE1 && j->turn == 1) j->turn = exif_turn(d, dn);
        else if (m == 0xEE && dn >= 12 && !memcmp(d, "Adobe", 5)) j->adobe = d[11];
        else if (m == 0xDA) {
            int ns = dn ? d[0] : 0, blocks = 0;
            JComp *sc[4] = {0};
            if (!j->nc || ns < 1 || ns > 4 || dn < 4 + 2 * (size_t)ns || ++scans > 200) break;
            for (int i = 0; i < ns; i++) {
                for (int k = 0; k < j->nc; k++) if (j->c[k].id == d[1 + 2 * i] && !sc[i]) sc[i] = &j->c[k];
                if (!sc[i]) goto done;
                sc[i]->td = d[2 + 2 * i] >> 4 & 3;
                sc[i]->ta = d[2 + 2 * i] & 3;
                blocks += sc[i]->h * sc[i]->v;
            }
            if (blocks > 40) break;
            j->ss = d[1 + 2 * ns]; j->se = MIN(d[2 + 2 * ns], 63); j->ah = d[3 + 2 * ns] >> 4; j->al = MIN(d[3 + 2 * ns] & 15, 13);
            if (j->prog && (j->ss > j->se || (j->ss && ns > 1))) continue;
            j->scanned = true;
            if (!scan(j, sc, ns)) break;
        }
    }
done:
    if (!j->scanned) { jpg_free(j); return NULL; }
    if (j->prog) for (int i = 0; i < j->nc; i++) {
        JComp *c = &j->c[i];
        float q[64];
        scale_quant(j, c, q);
        for (int y = 0; y < c->bh && !work_cancelled(); y++) for (int x = 0; x < c->bw; x++) {
            const i16 *b = c->coef + ((size_t)y * (size_t)c->bw + (size_t)x) * 64;
            u64 any = 0, part;
            for (int k = 0; k < 16; k++) { memcpy(&part, b + 4 * k, 8); if (!k) part &= ~(u64)0xFFFF; any |= part; }
            idct(b, q, !any, c->plane + (size_t)y * 8 * (size_t)c->bw * 8 + (size_t)x * 8, (size_t)c->bw * 8);
        }
        free(c->coef);
        c->coef = NULL;
    }
    return j;
}

// ── From planes to pixels ───────────────────────────────────────
// One row of a component at full size. Halved components are drawn out with the
// usual triangle filter, others repeated.
static const u8 *full_row(const Jpg *j, const JComp *c, int y, u8 *out) {
    int hr = j->hmax / c->h, vr = j->vmax / c->v, n = c->sw;
    bool whole = j->hmax % c->h == 0 && j->vmax % c->v == 0;
    size_t stride = (size_t)c->bw * 8;
    int row = MIN(y * c->v / j->vmax, c->sh - 1), other = y & 1 ? MIN(row + 1, c->sh - 1) : MAX(row - 1, 0);
    const u8 *a = c->plane + (size_t)row * stride, *b = c->plane + (size_t)other * stride;
    if (whole && hr == 1 && vr == 1) return a;
    if (whole && hr == 1 && vr == 2) {
        for (int x = 0, r = y & 1 ? 2 : 1; x < n; x++) out[x] = (u8)((a[x] * 3 + b[x] + r) >> 2);
    } else if (whole && hr == 2 && vr == 1 && n > 2) {
        out[0] = a[0];
        for (int x = 0; x < n - 1; x++) {
            out[2 * x + 1] = (u8)((a[x] * 3 + a[x + 1] + 2) >> 2);
            out[2 * x + 2] = (u8)((a[x + 1] * 3 + a[x] + 1) >> 2);
        }
        out[2 * n - 1] = a[n - 1];
    } else if (whole && hr == 2 && vr == 2 && n > 2) {
        int s = a[0] * 3 + b[0];
        out[0] = (u8)((s * 4 + 8) >> 4);
        for (int x = 0; x < n - 1; x++) {
            int t = a[x + 1] * 3 + b[x + 1];
            out[2 * x + 1] = (u8)((s * 3 + t + 7) >> 4);
            out[2 * x + 2] = (u8)((t * 3 + s + 8) >> 4);
            s = t;
        }
        out[2 * n - 1] = (u8)((s * 4 + 7) >> 4);
    } else if (whole && hr == 2) for (int x = 0; x < n; x++) out[2 * x] = out[2 * x + 1] = a[x];
    else for (int x = 0; x < j->w; x++) out[x] = a[x * c->h / j->hmax];
    return out;
}
typedef struct { int r[256], b[256], gr[256], gb[256]; } Ycc;
static void ycc_init(Ycc *t) {
    for (int i = 0; i < 256; i++) {
        double d = i - 128;
        t->r[i] = (int)lround(1.402 * d);
        t->b[i] = (int)lround(1.772 * d);
        t->gr[i] = (int)lround(-0.714136286 * d * 65536);
        t->gb[i] = (int)lround(-0.344136286 * d * 65536) + 32768;
    }
}
static inline u32 clamp8(int v) { return (u32)v <= 255 ? (u32)v : v < 0 ? 0 : 255; }
static bool is_ycc(const Jpg *j, int transform) {
    if (j->nc == 1) return false;
    if (j->adobe >= 0) return j->adobe != 0;
    if (transform >= 0) return transform;
    if (j->nc == 4) return false;
    return j->jfif || !(j->c[0].id == 'R' && j->c[1].id == 'G' && j->c[2].id == 'B');
}
static Image *turned(Image *im, int turn) {
    if (turn < 2 || turn > 8) return im;
    int w = im->w, h = im->h;
    Image *o = turn >= 5 ? image_new(h, w) : image_new(w, h);
    o->opaque = im->opaque;
    // Where the pixel at 0,0 goes, and how far a step right and a step down lead
    bool flip_x = turn == 2 || turn == 3 || turn == 6 || turn == 7, flip_y = turn == 3 || turn == 4 || turn == 7 || turn == 8;
    i64 ow = o->w, start = (flip_x ? ow - 1 : 0) + (flip_y ? (i64)(o->h - 1) * ow : 0), sx = flip_x ? -1 : 1, sy = flip_y ? -ow : ow;
    i64 right = turn >= 5 ? sy : sx, below = turn >= 5 ? sx : sy;
    enum { TILE = 32 };
    for (int ty = 0; ty < h; ty += TILE) for (int tx = 0; tx < w; tx += TILE)
        for (int y = ty; y < MIN(h, ty + TILE); y++) {
            const u32 *s = im->px + (size_t)y * (size_t)w;
            u32 *d = o->px + start + y * below;
            for (int x = tx; x < MIN(w, tx + TILE); x++) d[x * right] = s[x];
        }
    image_free(im);
    return o;
}
static Image *jpeg_picture(Jpg *j) {
    Image *im = image_new(j->w, j->h);
    im->opaque = true;
    Ycc t;
    ycc_init(&t);
    bool ycc = is_ycc(j, -1);
    u8 *tmp = xmalloc(4 * ((size_t)j->w + 8));
    for (int y = 0; y < j->h && !work_cancelled(); y++) {
        const u8 *s[4] = {0};
        for (int i = 0; i < j->nc; i++) s[i] = full_row(j, &j->c[i], y, tmp + (size_t)i * ((size_t)j->w + 8));
        u32 *d = im->px + (size_t)y * (size_t)j->w;
        if (j->nc == 1) for (int x = 0; x < j->w; x++) d[x] = 0xFF000000u | s[0][x] * 0x010101u;
        else for (int x = 0; x < j->w; x++) {
            u32 r = s[0][x], g = s[1][x], b = s[2][x];
            if (ycc) {
                int l = (int)r, cb = (int)g, cr = (int)b;
                r = clamp8(l + t.r[cr]);
                g = clamp8(l + ((t.gb[cb] + t.gr[cr]) >> 16));
                b = clamp8(l + t.b[cb]);
            }
            if (j->nc == 4) { // inks are stored as what they leave over; with YCCK it is the colours that are
                u32 k = s[3][x];
                if (ycc) r = 255 - r, g = 255 - g, b = 255 - b;
                r = (r * k + 127) / 255; g = (g * k + 127) / 255; b = (b * k + 127) / 255;
            }
            d[x] = 0xFF000000u | r << 16 | g << 8 | b;
        }
    }
    free(tmp);
    return turned(im, j->turn);
}
bool jpeg_size(const u8 *p, size_t n, int *w, int *h) { // the same steps as jpg_read, up to the frame
    int turn = 1;
    if (p[1] != 0xD8) return false;
    for (size_t at = 2; at + 4 <= n;) {
        int m = p[at + 1];
        if (p[at] != 0xFF || m == 0xFF) { at++; continue; }
        if (m == 0 || (m >= 0xD0 && m <= 0xD8)) { at += 2; continue; }
        size_t len = be16(p + at + 2);
        const u8 *d = p + at + 4;
        if (m == 0xD9 || m == 0xDA || len < 2 || at + 2 + len > n) return false;
        if (m == 0xE1 && turn == 1) turn = exif_turn(d, len - 2);
        if (m >= 0xC0 && m <= 0xC2) {
            if (len < 8) return false;
            bool lies = turn >= 5 && turn <= 8;
            *w = (int)be16(d + (lies ? 1 : 3)), *h = (int)be16(d + (lies ? 3 : 1));
            return true;
        }
        at += 2 + len;
    }
    return false;
}
Image *jpeg_decode(const u8 *p, size_t n) {
    work_for_file(n);
    Jpg *j = jpg_read(p, n);
    Image *im = j && !work_cancelled() ? jpeg_picture(j) : NULL;
    jpg_free(j);
    return image_work_done(im);
}
u8 *jpeg_samples(const u8 *p, size_t n, int transform, int *w, int *h, int *comps) {
    Jpg *j = jpg_read(p, n);
    if (!j) return NULL;
    Ycc t;
    ycc_init(&t);
    int nc = *comps = j->nc;
    bool ycc = is_ycc(j, transform);
    *w = j->w;
    *h = j->h;
    u8 *out = xmalloc((size_t)j->w * (size_t)j->h * (size_t)nc), *d = out, *tmp = xmalloc(4 * ((size_t)j->w + 8));
    for (int y = 0; y < j->h && !work_cancelled(); y++) {
        const u8 *s[4] = {0};
        for (int i = 0; i < nc; i++) s[i] = full_row(j, &j->c[i], y, tmp + (size_t)i * ((size_t)j->w + 8));
        for (int x = 0; x < j->w; x++, d += nc) {
            for (int i = 0; i < nc; i++) d[i] = s[i][x];
            if (!ycc) continue;
            int l = d[0], cb = d[1], cr = d[2];
            u32 r = clamp8(l + t.r[cr]), g = clamp8(l + ((t.gb[cb] + t.gr[cr]) >> 16)), b = clamp8(l + t.b[cb]);
            d[0] = (u8)(nc == 4 ? 255 - r : r);
            d[1] = (u8)(nc == 4 ? 255 - g : g);
            d[2] = (u8)(nc == 4 ? 255 - b : b);
        }
    }
    free(tmp);
    jpg_free(j);
    return out;
}

// ── Writing ─────────────────────────────────────────────────────
// The tables every encoder starts from (Annex K)
static const u8 Q_LUMA[64] = {16,11,10,16,24,40,51,61,12,12,14,19,26,58,60,55,14,13,16,24,40,57,69,56,14,17,22,29,51,87,80,62,
    18,22,37,56,68,109,103,77,24,35,55,64,81,104,113,92,49,64,78,87,103,121,120,101,72,92,95,98,112,100,103,99};
static const u8 Q_CHROMA[64] = {17,18,24,47,99,99,99,99,18,21,26,66,99,99,99,99,24,26,56,99,99,99,99,99,47,66,99,99,99,99,99,99,
    99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99};
static const u8 DC_BITS[2][16] = {{0,1,5,1,1,1,1,1,1}, {0,3,1,1,1,1,1,1,1,1,1}};
static const u8 AC_BITS[2][16] = {{0,2,1,3,3,2,4,3,5,5,4,4,0,0,1,0x7d}, {0,2,1,2,4,4,3,4,7,5,4,4,0,1,2,0x77}};
static const u8 AC_VAL[2][162] = {
    {1,2,3,0,4,17,5,18,33,49,65,6,19,81,97,7,34,113,20,50,129,145,161,8,35,66,177,193,21,82,209,240,36,51,98,114,130,9,10,22,23,24,25,26,
     37,38,39,40,41,42,52,53,54,55,56,57,58,67,68,69,70,71,72,73,74,83,84,85,86,87,88,89,90,99,100,101,102,103,104,105,106,115,116,117,
     118,119,120,121,122,131,132,133,134,135,136,137,138,146,147,148,149,150,151,152,153,154,162,163,164,165,166,167,168,169,170,178,179,
     180,181,182,183,184,185,186,194,195,196,197,198,199,200,201,202,210,211,212,213,214,215,216,217,218,225,226,227,228,229,230,231,232,
     233,234,241,242,243,244,245,246,247,248,249,250},
    {0,1,2,3,17,4,5,33,49,6,18,65,81,7,97,113,19,34,50,129,8,20,66,145,161,177,193,9,35,51,82,240,21,98,114,209,10,22,36,52,225,37,241,23,
     24,25,26,38,39,40,41,42,53,54,55,56,57,58,67,68,69,70,71,72,73,74,83,84,85,86,87,88,89,90,99,100,101,102,103,104,105,106,115,116,117,
     118,119,120,121,122,130,131,132,133,134,135,136,137,138,146,147,148,149,150,151,152,153,154,162,163,164,165,166,167,168,169,170,178,
     179,180,181,182,183,184,185,186,194,195,196,197,198,199,200,201,202,210,211,212,213,214,215,216,217,218,226,227,228,229,230,231,232,
     233,234,242,243,244,245,246,247,248,249,250}};
typedef struct { u16 code[256]; u8 len[256]; } EHuff;
typedef struct { Buf *out; u32 bits; int nb; EHuff dc[2], ac[2]; float q[2][64]; } JPut;

static void put(JPut *w, u32 v, int n) {
    w->bits = w->bits << n | v;
    w->nb += n;
    while (w->nb >= 8) {
        u8 b = (u8)(w->bits >> (w->nb - 8));
        buf_ch(w->out, (char)b);
        if (b == 0xFF) buf_ch(w->out, 0);
        w->nb -= 8;
    }
}
static void put_huff(EHuff *h, const u8 *count, const u8 *val) {
    u32 code = 0;
    for (int l = 1, k = 0; l <= 16; l++, code <<= 1)
        for (int i = 0; i < count[l - 1]; i++, k++, code++) h->code[val[k]] = (u16)code, h->len[val[k]] = (u8)l;
}
static void put_number(JPut *w, const EHuff *h, int run, int v) {
    int size = v ? 32 - __builtin_clz((u32)abs(v)) : 0, sym = run << 4 | size;
    put(w, h->code[sym], h->len[sym]);
    if (size) put(w, (u32)(v < 0 ? v + (1 << size) - 1 : v), size);
}
static void fdct_1d(float *d, int s) {
    float a0 = d[0] + d[7 * s], a7 = d[0] - d[7 * s], a1 = d[s] + d[6 * s], a6 = d[s] - d[6 * s];
    float a2 = d[2 * s] + d[5 * s], a5 = d[2 * s] - d[5 * s], a3 = d[3 * s] + d[4 * s], a4 = d[3 * s] - d[4 * s];
    float b0 = a0 + a3, b3 = a0 - a3, b1 = a1 + a2, b2 = a1 - a2, z1 = (b2 + b3) * 0.707106781f;
    d[0] = b0 + b1; d[4 * s] = b0 - b1; d[2 * s] = b3 + z1; d[6 * s] = b3 - z1;
    b0 = a4 + a5; b1 = a5 + a6; b2 = a6 + a7;
    float z5 = (b0 - b2) * 0.382683433f, z2 = 0.541196100f * b0 + z5, z4 = 1.306562965f * b2 + z5, z3 = b1 * 0.707106781f;
    float z11 = a7 + z3, z13 = a7 - z3;
    d[5 * s] = z13 + z2; d[3 * s] = z13 - z2; d[s] = z11 + z4; d[7 * s] = z11 - z4;
}
static void put_block(JPut *w, float *b, int table, int *pred) {
    for (int i = 0; i < 8; i++) fdct_1d(b + 8 * i, 1);
    for (int i = 0; i < 8; i++) fdct_1d(b + i, 8);
    int v[64], run = 0, last = 0;
    for (int i = 0; i < 64; i++) {
        v[i] = CLAMP((int)lrintf(b[ZIG[i]] * w->q[table][ZIG[i]]), i ? -1023 : -2047, i ? 1023 : 2047);
        if (v[i]) last = i;
    }
    put_number(w, &w->dc[table], 0, v[0] - *pred);
    *pred = v[0];
    for (int i = 1; i <= last; i++) {
        if (!v[i]) { run++; continue; }
        for (; run > 15; run -= 16) put(w, w->ac[table].code[0xF0], w->ac[table].len[0xF0]);
        put_number(w, &w->ac[table], run, v[i]);
        run = 0;
    }
    if (last < 63) put(w, w->ac[table].code[0], w->ac[table].len[0]);
}
void jpeg_encode(const u32 *px, int w, int h, int stride, int quality, Buf *out) {
    if (w <= 0 || h <= 0 || w > 65535 || h > 65535) return;
    static const u8 dc_val[12] = {0,1,2,3,4,5,6,7,8,9,10,11};
    quality = CLAMP(quality, 1, 100);
    int scale = quality < 50 ? 5000 / quality : 200 - quality * 2, sub = quality < 90 ? 2 : 1; // colour at half size below 90
    JPut *e = xcalloc(1, sizeof *e);
    e->out = out;
    u8 qt[2][64];
    for (int t = 0; t < 2; t++) for (int i = 0; i < 64; i++) {
        qt[t][i] = (u8)CLAMP(((t ? Q_CHROMA : Q_LUMA)[i] * scale + 50) / 100, 1, 255);
        e->q[t][i] = 1 / ((float)qt[t][i] * AAN[i / 8] * AAN[i % 8] * 8);
    }
    buf_add(out, "\xFF\xD8\xFF\xE0\0\x10JFIF\0\1\1\0\0\1\0\1\0\0", 20);
    for (int t = 0; t < 2; t++) {
        buf_add(out, (u8[]){0xFF, 0xDB, 0, 67, (u8)t}, 5);
        for (int i = 0; i < 64; i++) buf_ch(out, (char)qt[t][ZIG[i]]);
    }
    buf_add(out, (u8[]){0xFF, 0xC0, 0, 17, 8, (u8)(h >> 8), (u8)h, (u8)(w >> 8), (u8)w, 3, 1, (u8)(sub * 17), 0, 2, 0x11, 1, 3, 0x11, 1}, 19);
    for (int t = 0; t < 2; t++) {
        put_huff(&e->dc[t], DC_BITS[t], dc_val);
        put_huff(&e->ac[t], AC_BITS[t], AC_VAL[t]);
        buf_add(out, (u8[]){0xFF, 0xC4, 0, 31, (u8)t}, 5);
        buf_add(out, DC_BITS[t], 16);
        buf_add(out, dc_val, 12);
        buf_add(out, (u8[]){0xFF, 0xC4, 0, 181, (u8)(16 + t)}, 5);
        buf_add(out, AC_BITS[t], 16);
        buf_add(out, AC_VAL[t], 162);
    }
    buf_add(out, (u8[]){0xFF, 0xDA, 0, 12, 3, 1, 0, 2, 0x11, 3, 0x11, 0, 63, 0}, 14);
    int size = 8 * sub, pred[3] = {0};
    for (int my = 0; my < h; my += size) for (int mx = 0; mx < w; mx += size) {
        float yy[4][64], cb[64] = {0}, cr[64] = {0}, share = 1.f / (float)(sub * sub);
        for (int y = 0; y < size; y++) for (int x = 0; x < size; x++) {
            u32 c = px[(size_t)MIN(my + y, h - 1) * (size_t)stride + (size_t)MIN(mx + x, w - 1)], white = 255 - (c >> 24);
            float r = (float)((c >> 16 & 255) + white), g = (float)((c >> 8 & 255) + white), b = (float)((c & 255) + white);
            int at = y / sub * 8 + x / sub;
            yy[y / 8 * 2 + x / 8][y % 8 * 8 + x % 8] = 0.299f * r + 0.587f * g + 0.114f * b - 128;
            cb[at] += (-0.168735892f * r - 0.331264108f * g + 0.5f * b) * share;
            cr[at] += (0.5f * r - 0.418687589f * g - 0.081312411f * b) * share;
        }
        for (int i = 0; i < sub * sub; i++) put_block(e, yy[i], 0, &pred[0]);
        put_block(e, cb, 1, &pred[1]);
        put_block(e, cr, 1, &pred[2]);
    }
    if (e->nb) put(e, (1u << (8 - e->nb)) - 1, 8 - e->nb);
    buf_add(out, "\xFF\xD9", 2);
    free(e);
}
