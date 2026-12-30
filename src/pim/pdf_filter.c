// PDF: the filters of streams.
#include "pim/pdf_priv.h"

enum { MOST = 288 << 20 }; // what one stream may unpack to

static void predict(Buf *b, int kind, int colors, int bits, int columns) {
    if (!work((kind == 2 ? 6 : 3) * (i64)b->n)) return;
    size_t bpp = (size_t)MAX(1, colors * bits / 8), row = ((size_t)colors * (size_t)bits * (size_t)columns + 7) / 8;
    u8 *p = (u8 *)b->p;
    if (kind == 2) { // TIFF: each sample from the one to its left
        for (size_t y = 0; y + row <= b->n; y += row) {
            if (bits == 8) for (size_t x = bpp; x < row; x++) p[y + x] = (u8)(p[y + x] + p[y + x - bpp]);
            else if (bits == 16) for (size_t x = bpp; x + 1 < row; x += 2) {
                u32 v = be16(p + y + x) + be16(p + y + x - bpp);
                p[y + x] = (u8)(v >> 8);
                p[y + x + 1] = (u8)v;
            } else {
                int left[32] = {0}, mask = (1 << bits) - 1;
                for (int i = 0; i < columns * colors; i++) {
                    size_t at = y + (size_t)i * (size_t)bits / 8;
                    int sh = 8 - bits - i * bits % 8, *l = &left[i % colors];
                    *l = (*l + (p[at] >> sh)) & mask;
                    p[at] = (u8)((p[at] & ~(mask << sh)) | *l << sh);
                }
            }
        }
        return;
    }
    // PNG: each row names its own filter
    size_t rows = (b->n + row) / (row + 1);
    u8 *zero = xcalloc(row, 1), *out = p;
    const u8 *up = zero;
    size_t last = 0;
    for (size_t y = 0; y < rows; y++) {
        const u8 *s = p + y * (row + 1);
        size_t n = MIN(row, b->n - y * (row + 1) - 1);
        int type = *s++;
        for (size_t x = 0; x < n; x++) {
            int a = x >= bpp ? out[x - bpp] : 0, u = up[x], c = x >= bpp ? up[x - bpp] : 0, g = 0;
            if (type == 1) g = a;
            else if (type == 2) g = u;
            else if (type == 3) g = (a + u) / 2;
            else if (type == 4) {
                int pa = abs(u - c), pb = abs(a - c), pc = abs(a + u - 2 * c);
                g = pa <= pb && pa <= pc ? a : pb <= pc ? u : c;
            }
            out[x] = (u8)(s[x] + g); // one byte behind what is read, so in place is fine
        }
        up = out;
        out += n;
        last += n;
    }
    free(zero);
    b->n = last;
    p[last] = 0;
}
static void lzw(const u8 *p, size_t n, bool early, Buf *out) {
    u16 prefix[4096], len[4096];
    u8 suffix[4096], first[4096], run[4096];
    for (int i = 0; i < 256; i++) prefix[i] = 0, len[i] = 1, suffix[i] = first[i] = (u8)i;
    int next = 258, size = 9, old = -1, nb = 0;
    u32 bits = 0;
    for (size_t at = 0; at < n && out->n < MOST;) {
        bits = bits << 8 | p[at++];
        nb += 8;
        if (nb < size) continue;
        int code = (int)(bits >> (nb - size) & ((1u << size) - 1));
        nb -= size;
        if (code == 256) { next = 258; size = 9; old = -1; continue; }
        if (code == 257) break;
        if (code > next || (code == next && old < 0) || (code >= 256 && code < 258)) break;
        if (old >= 0 && next < 4096) {
            prefix[next] = (u16)old;
            len[next] = (u16)(len[old] + 1);
            first[next] = first[old];
            suffix[next] = first[code == next ? old : code];
            next++;
        } else if (code >= next) break;
        int l = len[code], c = code;
        if (!work(15 + 2 * l)) break;
        for (int k = l; k-- > 0; c = prefix[c]) run[k] = suffix[c];
        buf_add(out, run, (size_t)l);
        old = code;
        int full = next + early;
        size = full >= 2048 ? 12 : full >= 1024 ? 11 : full >= 512 ? 10 : 9;
    }
}
static void ascii85(const u8 *p, size_t n, Buf *out) {
    if (!work(4 * (i64)n)) return;
    u32 v = 0;
    int k = 0;
    for (size_t i = 0; i < n && p[i] != '~'; i++) {
        if (p[i] == 'z' && !k) { buf_add(out, "\0\0\0\0", 4); continue; }
        if (p[i] < '!' || p[i] > 'u') continue;
        v = v * 85 + (u32)(p[i] - '!');
        if (++k < 5) continue;
        buf_add(out, (u8[]){(u8)(v >> 24), (u8)(v >> 16), (u8)(v >> 8), (u8)v}, 4);
        v = 0;
        k = 0;
    }
    if (k < 2) return;
    for (int i = k; i < 5; i++) v = v * 85 + 84;
    buf_add(out, (u8[]){(u8)(v >> 24), (u8)(v >> 16), (u8)(v >> 8)}, (size_t)k - 1);
}
static void ascii_hex(const u8 *p, size_t n, Buf *out) {
    if (!work(6 * (i64)n)) return;
    int hi = -1;
    for (size_t i = 0; i < n && p[i] != '>'; i++) {
        int c = p[i], d = c >= '0' && c <= '9' ? c - '0' : (c | 32) >= 'a' && (c | 32) <= 'f' ? (c | 32) - 'a' + 10 : -1;
        if (d < 0) continue;
        if (hi < 0) hi = d;
        else { buf_ch(out, (char)(hi << 4 | d)); hi = -1; }
    }
    if (hi >= 0) buf_ch(out, (char)(hi << 4));
}
static void run_length(const u8 *p, size_t n, Buf *out) {
    for (size_t i = 0; i < n && p[i] != 128 && out->n < MOST;) {
        size_t c = p[i++];
        if (!work(10 + (c < 128 ? (i64)c / 8 : 2 * (i64)(257 - c)))) return;
        if (c < 128) { c = MIN(c + 1, n - i); buf_add(out, p + i, c); i += c; }
        else if (i < n) { for (c = 257 - c; c--;) buf_ch(out, (char)p[i]); i++; }
    }
}

// ── Fax: CCITT groups 3 and 4 ───────────────────────────────────
// Run lengths as code << 4 | length, white then black: 0 to 63, then 64, 128, ... 1728
static const u16 RUNS[2][91] = {
    {0x358,0x076,0x074,0x084,0x0B4,0x0C4,0x0E4,0x0F4,0x135,0x145,0x075,0x085,0x086,0x036,0x346,0x356,0x2A6,0x2B6,0x277,0x0C7,0x087,0x177,0x037,0x047,
     0x287,0x2B7,0x137,0x247,0x187,0x028,0x038,0x1A8,0x1B8,0x128,0x138,0x148,0x158,0x168,0x178,0x288,0x298,0x2A8,0x2B8,0x2C8,0x2D8,0x048,0x058,0x0A8,
     0x0B8,0x528,0x538,0x548,0x558,0x248,0x258,0x588,0x598,0x5A8,0x5B8,0x4A8,0x4B8,0x328,0x338,0x348,
     0x1B5,0x125,0x176,0x377,0x368,0x378,0x648,0x658,0x688,0x678,0xCC9,0xCD9,0xD29,0xD39,0xD49,0xD59,0xD69,0xD79,0xD89,0xD99,0xDA9,0xDB9,0x989,0x999,0x9A9,0x186,0x9B9},
    {0x37A,0x023,0x032,0x022,0x033,0x034,0x024,0x035,0x056,0x046,0x047,0x057,0x077,0x048,0x078,0x189,0x17A,0x18A,0x08A,0x67B,0x68B,0x6CB,0x37B,0x28B,
     0x17B,0x18B,0xCAC,0xCBC,0xCCC,0xCDC,0x68C,0x69C,0x6AC,0x6BC,0xD2C,0xD3C,0xD4C,0xD5C,0xD6C,0xD7C,0x6CC,0x6DC,0xDAC,0xDBC,0x54C,0x55C,0x56C,0x57C,
     0x64C,0x65C,0x52C,0x53C,0x24C,0x37C,0x38C,0x27C,0x28C,0x58C,0x59C,0x2BC,0x2CC,0x5AC,0x66C,0x67C,
     0x0FA,0xC8C,0xC9C,0x5BC,0x33C,0x34C,0x35C,0x6CD,0x6DD,0x4AD,0x4BD,0x4CD,0x4DD,0x72D,0x73D,0x74D,0x75D,0x76D,0x77D,0x52D,0x53D,0x54D,0x55D,0x5AD,0x5BD,0x64D,0x65D}};
static const u16 LONG_RUNS[13] = {0x08B,0x0CB,0x0DB,0x12C,0x13C,0x14C,0x15C,0x16C,0x17C,0x1CC,0x1DC,0x1EC,0x1FC}; // 1792 to 2560, both colours
typedef struct { const u8 *p; size_t n, at; } BitIn; // at: in bits
static u32 peek(const BitIn *b, int n) { // ones never follow the end, so nothing matches there
    u32 v = 0;
    for (size_t i = b->at / 8, k = 0; k < 4; k++, i++) v = v << 8 | (i < b->n ? b->p[i] : 0);
    return v << (b->at & 7) >> (32 - n);
}
static int read_run(BitIn *b, int black) { // -1 when nothing fits
    int total = 0;
    while (work(150)) {
        int found = -1, len = 0;
        for (int i = 0; i < 91 + 13 && found < 0; i++) {
            u32 c = i < 91 ? RUNS[black][i] : LONG_RUNS[i - 91];
            len = (int)(c & 15);
            if (peek(b, len) == c >> 4) found = i;
        }
        if (found < 0) return -1;
        b->at += (size_t)len;
        if (found < 64) return total + found;
        total += (found - 63) * 64;
        if (total > 1 << 20) return -1;
    }
    return -1;
}
size_t ccitt_decode(const u8 *p, size_t n, int k, int columns, int rows, bool align, bool black_is_1, Buf *out) {
    if (columns < 1 || columns > 1 << 16) return 0;
    BitIn b = {p, n, 0};
    size_t stride = (size_t)(columns + 7) / 8;
    // Where the colour changes, on this row and on the one before; both start white and end with `columns`
    int *cur = xmalloc(((size_t)columns + 4) * sizeof *cur), *ref = xmalloc(((size_t)columns + 4) * sizeof *ref);
    ref[0] = ref[1] = columns;
    u8 *row = xmalloc(stride);
    for (int y = 0; (rows <= 0 || y < rows) && b.at < 8 * n && y < 1 << 16 && work((i64)columns / 2 + 50); y++) {
        if (align) b.at = (b.at + 7) & ~(size_t)7;
        bool two = k < 0;
        if (k >= 0) { // an end-of-line may stand in front, after any number of zeros
            size_t back = b.at;
            int zeros = 0;
            while (b.at < 8 * n && !peek(&b, 1)) b.at++, zeros++;
            if (zeros >= 11 && b.at < 8 * n) b.at++;
            else b.at = back;
            if (k > 0) two = !peek(&b, 1), b.at++;
        } else if (peek(&b, 24) == 0x1001) break;
        int a0 = 0, m = 0, color = 0, r = 0;
        bool bad = false;
        while (a0 < columns) {
            if (!two) {
                int run = read_run(&b, color);
                if (run < 0 || m > columns) { bad = true; break; }
                a0 = MIN(columns, a0 + run);
                cur[m++] = a0;
                color ^= 1;
                continue;
            }
            if (!work(15)) { bad = true; break; }
            // b1: the first change on the row above, right of a0 and to the other colour
            while (r > 0 && ref[r - 1] > a0) r--;
            while (ref[r] < columns && (ref[r] <= a0 - (a0 == 0 && m == 0) || (r & 1) != color)) r++;
            int b1 = ref[r], b2 = b1 < columns ? ref[r + 1] : columns, move = 99;
            if (peek(&b, 1)) b.at += 1, move = 0;
            else if (peek(&b, 3) == 3) b.at += 3, move = 1;
            else if (peek(&b, 3) == 2) b.at += 3, move = -1;
            else if (peek(&b, 3) == 1) { // two runs, spelled out
                b.at += 3;
                int one = read_run(&b, color), other = one < 0 ? -1 : read_run(&b, color ^ 1);
                if (other < 0) { bad = true; break; }
                cur[m++] = MIN(columns, a0 + one);
                a0 = MIN(columns, a0 + one + other);
                cur[m++] = a0;
                if (m > columns) { bad = true; break; }
                continue;
            }
            else if (peek(&b, 4) == 1) { b.at += 4; a0 = b2; continue; } // passes over both changes above
            else if (peek(&b, 6) == 3) b.at += 6, move = 2;
            else if (peek(&b, 6) == 2) b.at += 6, move = -2;
            else if (peek(&b, 7) == 3) b.at += 7, move = 3;
            else if (peek(&b, 7) == 2) b.at += 7, move = -3;
            if (move == 99 || m > columns) { bad = true; break; }
            a0 = CLAMP(b1 + move, m ? cur[m - 1] : 0, columns);
            cur[m++] = a0;
            color ^= 1;
        }
        if (bad && !m) {
            if (k < 0) break;
            while (b.at < 8 * n && peek(&b, 12) != 1) b.at++; // go on at the next line
            if (b.at >= 8 * n) break;
        }
        cur[m] = cur[m + 1] = columns;
        memset(row, black_is_1 ? 0 : 255, stride);
        for (int i = 0; i < m; i += 2) for (int x = cur[i], e = i + 1 < m ? cur[i + 1] : columns; x < e; x++) row[x / 8] ^= (u8)(128 >> x % 8);
        buf_add(out, row, stride);
        int *t = ref;
        ref = cur;
        cur = t;
        if (bad && k < 0) break;
        if (out->n > MOST) break;
    }
    if (rows > 0) { // white for what is missing
        memset(row, black_is_1 ? 0 : 255, stride);
        while (out->n < stride * (size_t)rows && out->n < MOST && work((i64)stride / 8 + 10)) buf_add(out, row, stride);
    }
    free(cur);
    free(ref);
    free(row);
    if (k < 0 && peek(&b, 24) == 0x1001) b.at += 24;
    return MIN(n, (b.at + 7) / 8);
}

// ── All together ────────────────────────────────────────────────
bool pdf_filter(Pdf *p, const char *f, const Obj *parms, Buf *b) {
    Buf o = {0};
    const u8 *s = (const u8 *)b->p;
    bool flate = !strcmp(f, "FlateDecode") || !strcmp(f, "Fl"), is_lzw = !strcmp(f, "LZWDecode") || !strcmp(f, "LZW");
    if (flate) {
        if (!zlib_inflate(s, b->n, &o, MOST) && !o.n && b->n > 2) { // a wrong header, or none; or a stray line break in front
            for (size_t skip = 0; skip < 4 && !o.n; skip++) if (b->n > skip) inflate_raw(s + skip, b->n - skip, &o, MOST, NULL);
        }
    }
    else if (is_lzw) lzw(s, b->n, pdf_int(pdf_get(p, parms, "EarlyChange"), 1) != 0, &o);
    else if (!strcmp(f, "ASCII85Decode") || !strcmp(f, "A85")) ascii85(s, b->n, &o);
    else if (!strcmp(f, "ASCIIHexDecode") || !strcmp(f, "AHx")) ascii_hex(s, b->n, &o);
    else if (!strcmp(f, "RunLengthDecode") || !strcmp(f, "RL")) run_length(s, b->n, &o);
    else if (!strcmp(f, "CCITTFaxDecode") || !strcmp(f, "CCF")) {
        const Obj *align = pdf_get(p, parms, "EncodedByteAlign"), *one = pdf_get(p, parms, "BlackIs1");
        ccitt_decode(s, b->n, pdf_int(pdf_get(p, parms, "K"), 0), pdf_int(pdf_get(p, parms, "Columns"), 1728), pdf_int(pdf_get(p, parms, "Rows"), 0),
                     align->kind == O_BOOL && align->i, one->kind == O_BOOL && one->i, &o);
    }
    else if (!strcmp(f, "Crypt")) return true;
    else return false;
    if (flate || is_lzw) {
        int kind = pdf_int(pdf_get(p, parms, "Predictor"), 1), colors = pdf_int(pdf_get(p, parms, "Colors"), 1);
        int bits = pdf_int(pdf_get(p, parms, "BitsPerComponent"), 8), columns = pdf_int(pdf_get(p, parms, "Columns"), 1);
        if (kind > 1 && o.n && colors >= 1 && colors <= 32 && columns >= 1 && columns < 1 << 24 && (bits == 1 || bits == 2 || bits == 4 || bits == 8 || bits == 16))
            predict(&o, kind, colors, bits, columns);
    }
    buf_free(b);
    *b = o;
    if (!b->p) buf_str(b, "");
    return true;
}
bool pdf_stream(Pdf *p, const Obj *s, Buf *out, LastFilter *last, const Obj **parms) {
    if (last) *last = F_NONE;
    if (s->kind != O_STREAM || s->at > p->n || s->len > p->n - s->at) return false;
    Buf b = {0};
    if (!work((i64)s->len / 8 + 200)) return false;
    buf_add(&b, p->p + s->at, s->len);
    const Obj *f = pdf_get(p, s, "Filter"), *d = pdf_get(p, s, "DecodeParms");
    if (f->kind == O_NULL) f = pdf_get(p, s, "F");
    if (d->kind == O_NULL) d = pdf_get(p, s, "DP");
    int n = f->kind == O_ARRAY ? f->n : f->kind == O_NAME;
    if (p->crypt.on && !pdf_is(pdf_get(p, s, "Type"), "XRef")) pdf_decrypt(&p->crypt, s->num, s->gen, &b, false);
    bool ok = true;
    for (int i = 0; i < MIN(n, 8) && ok; i++) {
        const Obj *name = f->kind == O_ARRAY ? pdf_item(p, f, i) : f, *parm = d->kind == O_ARRAY ? pdf_item(p, d, i) : d;
        if (name->kind != O_NAME) { ok = false; break; }
        LastFilter l = !strcmp(name->s, "DCTDecode") || !strcmp(name->s, "DCT") ? F_DCT : !strcmp(name->s, "JPXDecode") ? F_JPX : !strcmp(name->s, "JBIG2Decode") ? F_JBIG2 : F_NONE;
        if (l) {
            if (last) *last = l;
            if (parms) *parms = parm;
            ok = last != NULL;
            break;
        }
        ok = pdf_filter(p, name->s, parm, &b);
    }
    if (out->p) { if (b.n) buf_add(out, b.p, b.n); buf_free(&b); }
    else *out = b;
    return ok;
}
