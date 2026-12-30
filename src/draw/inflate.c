// Deflate, both ways: reading with lookup tables, writing with a match finder
// and codes fitted to the data.
#include "draw/image_priv.h"
#include <pthread.h>

// ── Work (see image_priv.h; here because every decoder needs this file) ──
enum { SLICE = 1 << 21 }; // how much is done between two looks at the flag
_Thread_local Work image_work;
bool image_work_more(void) {
    Work *w = &image_work;
    bool go = !work_cancelled();
    if (w->depth) {
        w->left += w->slice; // what the last request asked beyond its slice
        if (w->left <= 0) { w->left = 0; go = false; }
        w->slice = MIN(w->left, SLICE);
        w->left -= w->slice;
    } else w->slice = SLICE;
    if (!go) { w->left += w->slice; w->slice = 0; } // so that the next one asks here again
    return go;
}
void image_work_begin(i64 units) {
    if (image_work.depth++) return;
    image_work.left = units;
    image_work.granted = 0;
    image_work.most = 900000000;
    image_work.slice = 0;
}
void work_for_file(size_t n) {
    i64 bytes = (i64)MIN(n, 100u << 20);
    image_work_begin(200000000 + 60 * bytes);
    // 500 bytes can call themselves 60 million pixels. They get a third of a second, not a whole one: a letter holds hundreds of such files
    if (image_work.depth == 1) image_work.most = MIN(900000000, 100000000 + 12000 * bytes); // a picture of one colour takes a byte for 500 pixels
}
void image_work_fix(i64 units) { image_work.left += units; image_work.granted = INT64_MAX / 2; }
void image_work_end(void) { if (!--image_work.depth) image_work.slice = image_work.left = 0; }
void image_cancel(const bool *flag) { image_work.cancel = flag; }

static const u16 LEN_BASE[29] = {3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258};
static const u8 LEN_EXTRA[29] = {0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0};
static const u16 DIST_BASE[30] = {1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,1025,1537,2049,3073,4097,6145,8193,12289,16385,24577};
static const u8 DIST_EXTRA[30] = {0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13};
static const u8 ORDER[19] = {16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15};

// ── Reading ─────────────────────────────────────────────────────
// A table entry: bits 0-3 how many bits to drop, 4-7 how many extra bits follow
// (or the size of the second table), 8-9 the kind, 16-31 the value. 0 is no code.
enum { K_LIT = 0 << 8, K_BASE = 1 << 8, K_END = 2 << 8, K_MORE = 3 << 8, K_MASK = 3 << 8 };
#define NO_CODE UINT32_MAX
enum { LIT_BITS = 11, DIST_BITS = 9 };
typedef struct { u32 t[4096]; int bits; } Table;
typedef enum { FOR_LIT, FOR_DIST, FOR_LEN } TableUse;

static u32 entry(TableUse use, int s) {
    if (use == FOR_LEN) return K_LIT | (u32)s << 16;
    if (use == FOR_DIST) return s < 30 ? K_BASE | (u32)DIST_EXTRA[s] << 4 | (u32)DIST_BASE[s] << 16 : NO_CODE;
    if (s < 256) return K_LIT | (u32)s << 16;
    if (s == 256) return K_END;
    return s < 286 ? K_BASE | (u32)LEN_EXTRA[s - 257] << 4 | (u32)LEN_BASE[s - 257] << 16 : NO_CODE;
}
static u32 reversed(u32 v, int n) {
    u32 r = 0;
    for (int i = 0; i < n; i++) r |= (v >> i & 1) << (n - 1 - i);
    return r;
}
static bool build(Table *h, TableUse use, const u8 *len, int n, int bits) {
    int count[16] = {0}, left = 1, top = 0;
    for (int i = 0; i < n; i++) count[len[i]]++;
    count[0] = 0;
    for (int i = 1; i < 16; i++) {
        if ((left = left * 2 - count[i]) < 0) return false;
        if (count[i]) top = i;
    }
    u32 next[16] = {0};
    for (int i = 1; i < 16; i++) next[i] = (next[i - 1] + (u32)count[i - 1]) << 1;
    h->bits = bits;
    memset(h->t, 0, sizeof *h->t << bits);
    u32 used = 1u << bits, mask = used - 1;
    // Codes of one length are in order, and longer codes come after shorter ones,
    // so all codes that share a second table arrive one after the other.
    for (int l = 1; l <= top; l++) {
        if (!count[l]) continue;
        for (int s = 0; s < n; s++) {
            if (len[s] != l) continue;
            u32 r = reversed(next[l]++, l), e = entry(use, s), drops = (u32)(l <= bits ? l : l - bits);
            e = e == NO_CODE ? 0 : e | drops;
            if (l <= bits) {
                for (u32 i = r; i <= mask; i += 1u << l) h->t[i] = e;
                continue;
            }
            u32 *root = &h->t[r & mask];
            if (!*root) {
                int sub = top - bits;
                if (used + (1u << sub) > COUNT(h->t)) return false;
                memset(h->t + used, 0, sizeof *h->t << sub);
                *root = (u32)bits | (u32)sub << 4 | K_MORE | used << 16;
                used += 1u << sub;
            }
            int sub = *root >> 4 & 15;
            for (u32 i = r >> bits; i < 1u << sub; i += 1u << (l - bits)) h->t[(*root >> 16) + i] = e;
        }
    }
    return true;
}

typedef struct { const u8 *p; size_t n, at; u64 bits; int nb; } Bits;
static inline void refill(Bits *b) {
    if (b->at + 8 <= b->n) {
        u64 v;
        memcpy(&v, b->p + b->at, 8); // little-endian machines only, like the rest of the program
        b->bits |= v << b->nb;
        b->at += (size_t)(63 - b->nb) >> 3;
        b->nb |= 56;
    } else while (b->nb <= 56 && b->at < b->n) {
        b->bits |= (u64)b->p[b->at++] << b->nb;
        b->nb += 8;
    }
}
static inline void drop(Bits *b, int n) { b->bits >>= n; b->nb -= n; }
static int take(Bits *b, int n) { // -1 at the end of the input
    refill(b);
    if (b->nb < n) return -1;
    int v = (int)(b->bits & ((1u << n) - 1));
    drop(b, n);
    return v;
}
static inline u32 look(Bits *b, const Table *h) {
    u32 e = h->t[b->bits & ((1u << h->bits) - 1)];
    if ((e & K_MASK) == K_MORE) {
        drop(b, e & 15);
        e = h->t[(e >> 16) + (b->bits & ((1u << (e >> 4 & 15)) - 1))];
    }
    drop(b, e & 15);
    return e;
}
static void room(Buf *o, size_t more) {
    if (o->p && o->cap - o->n > more) return;
    o->cap = MAX(o->cap * 2, o->n + more + 1024);
    o->p = xrealloc(o->p, o->cap);
}

static bool read_tables(Bits *b, Table *lit, Table *dist) {
    int nl = take(b, 5), nd = take(b, 5), nc = take(b, 4);
    u8 len[320] = {0};
    if (nc < 0 || (nl += 257) > 286 || (nd += 1) > 30) return false;
    for (int i = 0; i < nc + 4; i++) {
        int v = take(b, 3);
        if (v < 0) return false;
        len[ORDER[i]] = (u8)v;
    }
    if (!build(lit, FOR_LEN, len, 19, 7)) return false;
    memset(len, 0, sizeof len);
    for (int i = 0; i < nl + nd;) {
        refill(b);
        u32 e = look(b, lit);
        if (!(e & 15) || b->nb < 0) return false;
        int s = (int)(e >> 16), prev = 0, rep;
        if (s < 16) { len[i++] = (u8)s; continue; }
        if (s == 16 && !i) return false;
        if (s == 16) prev = len[i - 1];
        rep = take(b, s == 16 ? 2 : s == 17 ? 3 : 7);
        if (rep < 0) return false;
        rep += s == 18 ? 11 : 3;
        if (i + rep > nl + nd) return false;
        memset(len + i, prev, (size_t)rep);
        i += rep;
    }
    return build(lit, FOR_LIT, len, nl, LIT_BITS) && build(dist, FOR_DIST, len + nl, nd, DIST_BITS);
}
static bool read_codes(Bits *b, const Table *lit, const Table *dist, Buf *out, size_t base, size_t limit) {
    for (;;) {
        room(out, 65536);
        // One round writes until 300 bytes are left, so that no copy needs a check
        u8 *o = (u8 *)out->p + out->n, *first = (u8 *)out->p + base, *stop = (u8 *)out->p + out->cap - 300;
        const u8 *from = o;
        bool end = false, bad = false;
        while (o < stop) {
            refill(b); // 56 bits: three codes, or a length and a distance with what belongs to them
            u32 e = look(b, lit);
            for (int k = 0; k < 2 && (e & K_MASK) == K_LIT && (e & 15) && b->nb >= 0; k++) {
                *o++ = (u8)(e >> 16);
                e = look(b, lit);
            }
            if (!(e & 15) || b->nb < 0) { bad = true; break; }
            if ((e & K_MASK) == K_LIT) { *o++ = (u8)(e >> 16); continue; }
            if ((e & K_MASK) == K_END) { end = true; break; }
            refill(b);
            u32 extra = e >> 4 & 15;
            size_t l = (e >> 16) + (b->bits & ((1u << extra) - 1));
            drop(b, (int)extra);
            e = look(b, dist);
            extra = e >> 4 & 15;
            size_t back = (e >> 16) + (b->bits & ((1u << extra) - 1));
            drop(b, (int)extra);
            if (!(e & 15) || b->nb < 0 || back > (size_t)(o - first)) { bad = true; break; }
            const u8 *s = o - back;
            u8 *to = o + l;
            if (back >= 16) for (; o < to; o += 16, s += 16) memcpy(o, s, 16);
            else if (back == 1) memset(o, *s, l);
            else while (o < to) *o++ = *s++;
            o = to;
        }
        out->n = (size_t)(o - (u8 *)out->p);
        if (out->n - base > limit) { out->n = base + limit; bad = true; }
        out->p[out->n] = 0;
        if (bad || !work(2 * (i64)(o - from) + 100)) return false;
        if (end) return true;
    }
}
bool inflate_raw(const u8 *p, size_t n, Buf *out, size_t limit, size_t *used) {
    Bits b = {.p = p, .n = n};
    size_t base = out->n;
    Table *lit = xmalloc(2 * sizeof *lit), *dist = lit + 1;
    bool ok = false;
    for (int last = 0; !last;) {
        last = take(&b, 1);
        int type = take(&b, 2);
        if (last < 0 || type < 0 || type == 3) goto out;
        if (type == 0) {
            drop(&b, b.nb & 7);
            b.at -= (size_t)b.nb / 8;
            b.bits = 0;
            b.nb = 0;
            if (n - b.at < 4) goto out;
            size_t len = (size_t)p[b.at] | (size_t)p[b.at + 1] << 8, inv = (size_t)p[b.at + 2] | (size_t)p[b.at + 3] << 8;
            if ((len ^ 0xFFFF) != inv) goto out;
            b.at += 4;
            size_t some = MIN(MIN(len, n - b.at), limit - (out->n - base));
            buf_add(out, p + b.at, some);
            b.at += some;
            if (some < len || !work((i64)some / 8 + 30)) goto out;
            continue;
        }
        if (!work(4000)) goto out;
        if (type == 1) {
            u8 len[288];
            for (int i = 0; i < 288; i++) len[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8;
            build(lit, FOR_LIT, len, 288, LIT_BITS);
            memset(len, 5, 32);
            build(dist, FOR_DIST, len, 32, DIST_BITS);
        } else if (!read_tables(&b, lit, dist)) goto out;
        if (!read_codes(&b, lit, dist, out, base, limit)) goto out;
    }
    ok = true;
    if (used) *used = b.at - (size_t)b.nb / 8;
out:
    free(lit);
    return ok;
}
bool zlib_inflate(const u8 *p, size_t n, Buf *out, size_t limit) {
    if (n < 6 || (p[0] & 15) != 8 || (p[0] << 8 | p[1]) % 31 || p[1] & 32) return false;
    return inflate_raw(p + 2, n - 2, out, limit, NULL);
}
bool gzip_inflate(const u8 *p, size_t n, Buf *out, size_t limit) {
    if (n < 18 || p[0] != 0x1F || p[1] != 0x8B || p[2] != 8) return false;
    int fl = p[3];
    size_t at = 10;
    if (fl & 4) at += 2u + p[10] + ((size_t)p[11] << 8);
    for (int k = 0; k < 2; k++) if (fl & (k ? 16 : 8)) { while (at < n && p[at]) at++; at++; }
    if (fl & 2) at += 2;
    return at < n && inflate_raw(p + at, n - at, out, limit, NULL);
}
static u32 crc_table[256];
static void crc_init(void) {
    for (u32 i = 0; i < 256; i++) {
        u32 c = i;
        for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ c >> 1 : c >> 1;
        crc_table[i] = c;
    }
}
u32 crc32_of(const void *p, size_t n, u32 crc) {
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, crc_init);
    crc = ~crc;
    for (const u8 *s = p; n--; s++) crc = crc_table[(crc ^ *s) & 255] ^ crc >> 8;
    return ~crc;
}

// ── Writing ─────────────────────────────────────────────────────
typedef struct { Buf *out; u64 bits; int nb; } Put;
static void put(Put *w, u32 v, int n) {
    w->bits |= (u64)v << w->nb;
    w->nb += n;
    if (w->nb < 32) return;
    u32 now = (u32)w->bits;
    buf_add(w->out, &now, 4);
    w->bits >>= 32;
    w->nb -= 32;
}
// Code lengths of at most `max` bits for these frequencies: Huffman's algorithm,
// with the frequencies flattened and tried again when a code comes out too long.
static void code_lengths(const u32 *freq, int n, int max, u8 *len) {
    u32 f[288];
    memcpy(f, freq, (size_t)n * sizeof *f);
    for (;;) {
        int heap[288], hn = 0, parent[576], next = n;
        u64 w[576];
        memset(len, 0, (size_t)n);
        for (int i = 0; i < n; i++) if (f[i]) heap[hn++] = i, w[i] = f[i];
        if (hn < 2) { if (hn) len[heap[0]] = 1; return; }
        #define SIFT(at) for (int i_ = (at), k_; (k_ = 2 * i_ + 1) < hn; i_ = k_) { \
            if (k_ + 1 < hn && w[heap[k_ + 1]] < w[heap[k_]]) k_++; \
            if (w[heap[i_]] <= w[heap[k_]]) break; \
            int t_ = heap[i_]; heap[i_] = heap[k_]; heap[k_] = t_; }
        for (int i = hn / 2; i-- > 0;) SIFT(i)
        while (hn > 1) {
            int a = heap[0];
            heap[0] = heap[--hn];
            SIFT(0)
            int b = heap[0];
            w[next] = w[a] + w[b];
            parent[a] = parent[b] = next;
            heap[0] = next++;
            SIFT(0)
        }
        #undef SIFT
        int depth[576], top = 0;
        depth[next - 1] = 0;
        for (int i = next - 2; i >= 0; i--) {
            if (i < n && !f[i]) continue;
            depth[i] = depth[parent[i]] + 1;
            if (i < n) len[i] = (u8)MIN(depth[i], 255), top = MAX(top, depth[i]);
        }
        if (top <= max) return;
        for (int i = 0; i < n; i++) if (f[i]) f[i] = f[i] / 4 + 1;
    }
}
static void codes_of(const u8 *len, int n, u16 *code) {
    u32 count[16] = {0}, next[16] = {0};
    for (int i = 0; i < n; i++) count[len[i]]++;
    count[0] = 0;
    for (int i = 1; i < 16; i++) next[i] = (next[i - 1] + count[i - 1]) << 1;
    for (int i = 0; i < n; i++) if (len[i]) code[i] = (u16)reversed(next[len[i]]++, len[i]);
}
typedef struct { u16 len, dist; } Token; // dist 0: len is a literal
static int find_base(const u16 *base, int n, size_t v) { while (base[n - 1] > v) n--; return n - 1; }
static void put_block(Put *w, const Token *t, int n, bool last) {
    u32 lf[286] = {[256] = 1}, df[30] = {0}, cf[19] = {0};
    for (int i = 0; i < n; i++) {
        if (!t[i].dist) { lf[t[i].len]++; continue; }
        lf[257 + find_base(LEN_BASE, 29, t[i].len)]++;
        df[find_base(DIST_BASE, 30, t[i].dist)]++;
    }
    u8 len[316], cl[19], *dl = len + 286;
    u16 lc[286] = {0}, dc[30] = {0}, cc[19] = {0};
    code_lengths(lf, 286, 15, len);
    code_lengths(df, 30, 15, dl);
    codes_of(len, 286, lc);
    codes_of(dl, 30, dc);
    u8 sym[316], ext[316];
    int sn = 0;
    for (int i = 0; i < 316;) {
        int run = 1;
        while (i + run < 316 && len[i + run] == len[i]) run++;
        if (!len[i] && run >= 3) { run = MIN(run, 138); sym[sn] = run > 10 ? 18 : 17; ext[sn++] = (u8)(run - (run > 10 ? 11 : 3)); i += run; continue; }
        sym[sn] = len[i]; ext[sn++] = 0; i++;
        if (--run < 3) continue;
        run = MIN(run, 6);
        sym[sn] = 16; ext[sn++] = (u8)(run - 3); i += run;
    }
    for (int i = 0; i < sn; i++) cf[sym[i]]++;
    code_lengths(cf, 19, 7, cl);
    codes_of(cl, 19, cc);
    put(w, last, 1);
    put(w, 2, 2);
    put(w, 286 - 257, 5);
    put(w, 30 - 1, 5);
    put(w, 19 - 4, 4);
    for (int i = 0; i < 19; i++) put(w, cl[ORDER[i]], 3);
    for (int i = 0; i < sn; i++) {
        put(w, cc[sym[i]], cl[sym[i]]);
        if (sym[i] >= 16) put(w, ext[i], sym[i] == 16 ? 2 : sym[i] == 17 ? 3 : 7);
    }
    for (int i = 0; i < n; i++) {
        if (!t[i].dist) { put(w, lc[t[i].len], len[t[i].len]); continue; }
        int s = find_base(LEN_BASE, 29, t[i].len), d = find_base(DIST_BASE, 30, t[i].dist);
        put(w, lc[257 + s], len[257 + s]);
        put(w, (u32)(t[i].len - LEN_BASE[s]), LEN_EXTRA[s]);
        put(w, dc[d], dl[d]);
        put(w, (u32)(t[i].dist - DIST_BASE[d]), DIST_EXTRA[d]);
    }
    put(w, lc[256], len[256]);
}
// The match finder: chains of earlier places where the same four bytes started
enum { WINDOW = 32768, HASH = 1 << 15, TOKENS = 1 << 15, TRIES = 24 };
typedef struct { const u8 *p; size_t n, seen, *head, *prev; } Finder; // positions are stored plus one
static u32 hash4(const u8 *p) {
    u32 v;
    memcpy(&v, p, 4);
    return v * 2654435761u >> 17;
}
static Token find_match(Finder *f, size_t i) {
    for (; f->seen < i; f->seen++) {
        if (f->seen + 4 > f->n) continue;
        size_t *h = &f->head[hash4(f->p + f->seen)];
        f->prev[f->seen % WINDOW] = *h;
        *h = f->seen + 1;
    }
    size_t best = 3, dist = 0, most = MIN(f->n - i, 258);
    if (most < 4) return (Token){0};
    size_t c = f->head[hash4(f->p + i)];
    for (int k = 0; c && i - (c - 1) < WINDOW && k < TRIES; k++, c = f->prev[(c - 1) % WINDOW]) {
        const u8 *q = f->p + c - 1, *s = f->p + i;
        if (q[best] != s[best]) continue;
        size_t l = 0;
        while (l < most && q[l] == s[l]) l++;
        if (l <= best) continue;
        best = l;
        dist = i - (c - 1);
        if (l == most) break;
    }
    return dist ? (Token){(u16)best, (u16)dist} : (Token){0};
}
void zlib_deflate(const u8 *p, size_t n, Buf *out) {
    buf_add(out, "\x78\x9C", 2);
    Put w = {.out = out};
    Finder f = {.p = p, .n = n, .head = xcalloc(HASH, sizeof(size_t)), .prev = xcalloc(WINDOW, sizeof(size_t))};
    Token *t = xmalloc(TOKENS * sizeof *t);
    int tn = 0;
    for (size_t i = 0; i < n;) {
        Token m = find_match(&f, i);
        while (m.dist && m.len < 32) { // one byte later there may be a longer one
            Token later = find_match(&f, i + 1);
            if (later.len <= m.len) break;
            t[tn++] = (Token){p[i++], 0};
            m = later;
        }
        t[tn++] = m.dist ? m : (Token){p[i], 0};
        i += m.dist ? m.len : 1;
        if (tn > TOKENS - 64) { put_block(&w, t, tn, false); tn = 0; }
    }
    put_block(&w, t, tn, true);
    buf_add(out, &w.bits, (size_t)(w.nb + 7) / 8);
    free(f.head);
    free(f.prev);
    free(t);
    u32 a = 1, b = 0;
    for (size_t i = 0; i < n;) {
        size_t end = MIN(n, i + 5552); // as many as fit before b overflows
        for (; i < end; i++) { a += p[i]; b += a; }
        a %= 65521;
        b %= 65521;
    }
    u8 sum[4] = {(u8)(b >> 8), (u8)b, (u8)(a >> 8), (u8)a};
    buf_add(out, sum, 4);
}
static void chunk(Buf *o, const char *tag, const void *p, size_t n) {
    u8 h[8] = {(u8)(n >> 24), (u8)(n >> 16), (u8)(n >> 8), (u8)n};
    memcpy(h + 4, tag, 4);
    buf_add(o, h, 8);
    buf_add(o, p, n);
    u32 c = crc32_of(p, n, crc32_of(tag, 4, 0));
    u8 e[4] = {(u8)(c >> 24), (u8)(c >> 16), (u8)(c >> 8), (u8)c};
    buf_add(o, e, 4);
}
static void png_filter(int type, const u8 *row, const u8 *up, size_t n, size_t ch, u8 *out) {
    for (size_t x = 0; x < n; x++) {
        int a = x < ch ? 0 : row[x - ch], b = up[x], c = x < ch ? 0 : up[x - ch], g = 0;
        if (type == 1) g = a;
        else if (type == 2) g = b;
        else if (type == 4) {
            int pa = abs(b - c), pb = abs(a - c), pc = abs(a + b - 2 * c);
            g = pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
        }
        out[x] = (u8)(row[x] - g);
    }
}
void png_encode(const u32 *px, int w, int h, int stride, Buf *out) {
    u32 all = 0xFF000000u;
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) all &= px[(size_t)y * (size_t)stride + (size_t)x];
    size_t ch = all == 0xFF000000u ? 3 : 4, n = (size_t)w * ch;
    Buf raw = {0}, z = {0};
    u8 *mem = xcalloc(n, 6), *row = mem, *up = mem + n, *best = mem + 2 * n, *next = mem + 3 * n;
    for (int y = 0; y < h; y++) {
        u8 *old = up;
        up = row;
        row = old;
        const u32 *s = px + (size_t)y * (size_t)stride;
        for (int x = 0; x < w; x++) {
            u32 c = s[x], a = c >> 24;
            u8 *d = row + (size_t)x * ch;
            for (int k = 0; k < 3; k++) { // the file wants colours that are not multiplied by alpha
                u32 v = c >> (16 - 8 * k) & 255;
                d[k] = (u8)(a == 255 ? v : a ? MIN((v * 255 + a / 2) / a, 255u) : 0);
            }
            if (ch == 4) d[3] = (u8)a;
        }
        // The filter that leaves the least
        static const int types[4] = {0, 1, 2, 4};
        size_t least = SIZE_MAX;
        int type = 0;
        for (int k = 0; k < 4; k++) {
            png_filter(types[k], row, up, n, ch, next);
            size_t sum = 0;
            for (size_t x = 0; x < n; x++) sum += (size_t)abs((i8)next[x]);
            if (sum >= least) continue;
            least = sum;
            type = types[k];
            u8 *t = best;
            best = next;
            next = t;
        }
        buf_ch(&raw, (char)type);
        buf_add(&raw, best, n);
    }
    free(mem);
    zlib_deflate((u8 *)raw.p, raw.n, &z);
    buf_add(out, "\x89PNG\r\n\x1a\n", 8);
    u8 hd[13] = {(u8)(w >> 24), (u8)(w >> 16), (u8)(w >> 8), (u8)w, (u8)(h >> 24), (u8)(h >> 16), (u8)(h >> 8), (u8)h, 8, ch == 3 ? 2 : 6};
    chunk(out, "IHDR", hd, 13);
    chunk(out, "IDAT", z.p, z.n);
    chunk(out, "IEND", "", 0);
    buf_free(&raw);
    buf_free(&z);
}
bool png_write(const char *path, const u32 *px, int w, int h, int stride) {
    Buf b = {0};
    png_encode(px, w, h, stride, &b);
    bool ok = write_chosen(path, b.p, b.n, 0644);
    buf_free(&b);
    return ok;
}
