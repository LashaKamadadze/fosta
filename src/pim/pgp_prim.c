#include "pim/pgp_prim.h"
#include "pim/pim.h"

// ── Reading ─────────────────────────────────────────────────────
Bytes pgp_rd_bytes(Rd *r, size_t n) {
    if (n > pgp_rd_left(r)) { r->bad = true; r->p = r->end; return (Bytes){r->end, 0}; }
    r->p += n;
    return (Bytes){r->p - n, n};
}
u32 pgp_rd_be(Rd *r, int n) {
    Bytes b = pgp_rd_bytes(r, (size_t)n);
    u32 v = 0;
    for (size_t i = 0; i < b.n; i++) v = v << 8 | b.p[i];
    return v;
}
Bytes pgp_rd_mpi(Rd *r) {
    const u32 bits = pgp_rd_be(r, 2);
    Bytes b = pgp_rd_bytes(r, (bits + 7) / 8);
    if (r->exact && !r->bad && (b.n ? *b.p >> ((bits - 1) & 7) != 1 : bits != 0)) r->bad = true; // RFC 9580, 3.2
    while (b.n && !*b.p) b.p++, b.n--;
    return b;
}
void pgp_hex_of(const u8 *p, size_t n, char *out, size_t max) {
    size_t at = 0;
    for (; at < 2 * n && at + 1 < max; at++) out[at] = "0123456789ABCDEF"[at & 1 ? p[at / 2] & 15 : p[at / 2] >> 4];
    out[at] = 0;
}
int pgp_hash_len(int kind) { return kind / 8; }

// ── CFB and CBC ─────────────────────────────────────────────────
CLEAN_VOID(pgp_cfb_encrypt, BELOW_4K, (const Aes *a, const u8 iv[16], const u8 *in, u8 *out, size_t n), (a, iv, in, out, n)) {
    u8 reg[16], ks[16];
    memcpy(reg, iv, 16);
    for (size_t at = 0; at < n; at += 16) {
        size_t m = MIN(n - at, 16);
        aes_block(a, reg, ks);
        for (size_t i = 0; i < m; i++) out[at + i] = reg[i] = in[at + i] ^ ks[i];
    }
    wipe(ks, sizeof ks);
}
CLEAN_VOID(pgp_cfb_decrypt, BELOW_4K, (const Aes *a, const u8 iv[16], const u8 *in, u8 *out, size_t n), (a, iv, in, out, n)) {
    u8 reg[16], ks[16];
    memcpy(reg, iv, 16);
    for (size_t at = 0; at < n; at += 16) {
        size_t m = MIN(n - at, 16);
        aes_block(a, reg, ks);
        for (size_t i = 0; i < m; i++) { reg[i] = in[at + i]; out[at + i] = reg[i] ^ ks[i]; }
    }
    wipe(ks, sizeof ks);
}
CLEAN_VOID(pgp_cbc_encrypt, BELOW_4K, (const Aes *a, const u8 iv[16], const u8 *in, size_t n, Buf *out), (a, iv, in, n, out)) {
    u8 reg[16], b[16];
    memcpy(reg, iv, 16);
    for (size_t at = 0; at <= n; at += 16) {
        size_t m = MIN(n - at, 16);
        for (size_t i = 0; i < 16; i++) b[i] = reg[i] ^ (i < m ? in[at + i] : (u8)(16 - m));
        aes_block(a, b, reg);
        buf_add(out, reg, 16);
    }
    wipe(b, sizeof b);
}
// Removes the padding; looks at all of the last block, whatever it holds
static bool unpad(Buf *out, size_t start, size_t block) {
    const u8 *last = (u8 *)out->p + out->n - block;
    u32 pad = last[block - 1], bad = (pad - 1) >> 31 | ((u32)block - pad) >> 31;
    for (size_t i = 0; i < block; i++) {
        u32 in_pad = ((u32)(block - 1 - i) - pad) >> 31; // 1 inside the padding
        bad |= in_pad & (u32)((last[i] ^ pad) != 0);
    }
    if (bad) { wipe(out->p + start, out->n - start); out->n = start; return false; }
    out->n -= pad;
    out->p[out->n] = 0;
    return true;
}
CLEAN(bool, pgp_cbc_decrypt, BELOW_4K, (const Aes *a, const u8 iv[16], const u8 *in, size_t n, Buf *out), (a, iv, in, n, out)) {
    if (!n || n % 16) return false;
    size_t start = out->n;
    const u8 *prev = iv;
    for (size_t at = 0; at < n; at += 16) {
        u8 b[16];
        aes_block_dec(a, in + at, b);
        for (int i = 0; i < 16; i++) b[i] ^= prev[i];
        prev = in + at;
        buf_add(out, b, 16);
    }
    return unpad(out, start, 16);
}

// ── Triple DES, only to read old files. Slow and plain ──────────
static const u8 DES_IP[64] = {58,50,42,34,26,18,10,2,60,52,44,36,28,20,12,4,62,54,46,38,30,22,14,6,64,56,48,40,32,24,16,8,
                              57,49,41,33,25,17,9,1,59,51,43,35,27,19,11,3,61,53,45,37,29,21,13,5,63,55,47,39,31,23,15,7};
static const u8 DES_FP[64] = {40,8,48,16,56,24,64,32,39,7,47,15,55,23,63,31,38,6,46,14,54,22,62,30,37,5,45,13,53,21,61,29,
                              36,4,44,12,52,20,60,28,35,3,43,11,51,19,59,27,34,2,42,10,50,18,58,26,33,1,41,9,49,17,57,25};
static const u8 DES_P[32] = {16,7,20,21,29,12,28,17,1,15,23,26,5,18,31,10,2,8,24,14,32,27,3,9,19,13,30,6,22,11,4,25};
static const u8 DES_PC1[56] = {57,49,41,33,25,17,9,1,58,50,42,34,26,18,10,2,59,51,43,35,27,19,11,3,60,52,44,36,
                               63,55,47,39,31,23,15,7,62,54,46,38,30,22,14,6,61,53,45,37,29,21,13,5,28,20,12,4};
static const u8 DES_PC2[48] = {14,17,11,24,1,5,3,28,15,6,21,10,23,19,12,4,26,8,16,7,27,20,13,2,
                               41,52,31,37,47,55,30,40,51,45,33,48,44,49,39,56,34,53,46,42,50,36,29,32};
static const u8 DES_S[8][64] = {
    {14,4,13,1,2,15,11,8,3,10,6,12,5,9,0,7,0,15,7,4,14,2,13,1,10,6,12,11,9,5,3,8,4,1,14,8,13,6,2,11,15,12,9,7,3,10,5,0,15,12,8,2,4,9,1,7,5,11,3,14,10,0,6,13},
    {15,1,8,14,6,11,3,4,9,7,2,13,12,0,5,10,3,13,4,7,15,2,8,14,12,0,1,10,6,9,11,5,0,14,7,11,10,4,13,1,5,8,12,6,9,3,2,15,13,8,10,1,3,15,4,2,11,6,7,12,0,5,14,9},
    {10,0,9,14,6,3,15,5,1,13,12,7,11,4,2,8,13,7,0,9,3,4,6,10,2,8,5,14,12,11,15,1,13,6,4,9,8,15,3,0,11,1,2,12,5,10,14,7,1,10,13,0,6,9,8,7,4,15,14,3,11,5,2,12},
    {7,13,14,3,0,6,9,10,1,2,8,5,11,12,4,15,13,8,11,5,6,15,0,3,4,7,2,12,1,10,14,9,10,6,9,0,12,11,7,13,15,1,3,14,5,2,8,4,3,15,0,6,10,1,13,8,9,4,5,11,12,7,2,14},
    {2,12,4,1,7,10,11,6,8,5,3,15,13,0,14,9,14,11,2,12,4,7,13,1,5,0,15,10,3,9,8,6,4,2,1,11,10,13,7,8,15,9,12,5,6,3,0,14,11,8,12,7,1,14,2,13,6,15,0,9,10,4,5,3},
    {12,1,10,15,9,2,6,8,0,13,3,4,14,7,5,11,10,15,4,2,7,12,9,5,6,1,13,14,0,11,3,8,9,14,15,5,2,8,12,3,7,0,4,10,1,13,11,6,4,3,2,12,9,5,15,10,11,14,1,7,6,0,8,13},
    {4,11,2,14,15,0,8,13,3,12,9,7,5,10,6,1,13,0,11,7,4,9,1,10,14,3,5,12,2,15,8,6,1,4,11,13,12,3,7,14,10,15,6,8,0,5,9,2,6,11,13,8,1,4,10,7,9,5,0,15,14,2,3,12},
    {13,2,8,4,6,15,11,1,10,9,3,14,5,0,12,7,1,15,13,8,10,3,7,4,12,5,6,11,0,14,9,2,7,11,4,1,9,12,14,2,0,6,10,13,15,3,5,8,2,1,14,7,4,10,8,13,15,12,9,0,3,5,6,11}};

static u64 permute(u64 v, int width, const u8 *table, int n) {
    u64 r = 0;
    for (int i = 0; i < n; i++) r = r << 1 | (v >> (width - table[i]) & 1);
    return r;
}
static u64 load64(const u8 *p) { u64 v = 0; for (int i = 0; i < 8; i++) v = v << 8 | p[i]; return v; }
static void store64(u8 *p, u64 v) { for (int i = 0; i < 8; i++) p[i] = (u8)(v >> (56 - 8 * i)); }
static void des_keys(const u8 key[8], u64 ks[16]) {
    u64 cd = permute(load64(key), 64, DES_PC1, 56);
    for (int i = 0; i < 16; i++) {
        for (int k = i == 0 || i == 1 || i == 8 || i == 15 ? 1 : 2; k--;)
            cd = (cd << 1 & 0xFFFFFFEFFFFFFEu) | (cd >> 27 & 0x10000001u);
        ks[i] = permute(cd, 56, DES_PC2, 48);
    }
}
static u64 des(const u64 ks[16], u64 v, bool decrypt) {
    v = permute(v, 64, DES_IP, 64);
    u32 l = (u32)(v >> 32), r = (u32)v;
    for (int i = 0; i < 16; i++) {
        u64 k = ks[decrypt ? 15 - i : i];
        u32 f = 0;
        for (int s = 0; s < 8; s++) {
            // Six bits around nibble s, wrapping at both ends
            u32 six = (u32)(((u64)r << 33 | (u64)r << 1 | r >> 31) >> (28 - 4 * s) & 63) ^ (u32)(k >> (42 - 6 * s) & 63);
            f = f << 4 | DES_S[s][(six & 32) | (six & 1) << 4 | (six >> 1 & 15)];
        }
        u32 t = l ^ (u32)permute(f, 32, DES_P, 32);
        l = r;
        r = t;
    }
    return permute((u64)r << 32 | l, 64, DES_FP, 64);
}
CLEAN(bool, pgp_des3_cbc_decrypt, BELOW_4K, (const u8 key[24], const u8 iv[8], const u8 *in, size_t n, Buf *out), (key, iv, in, n, out)) {
    if (!n || n % 8) return false;
    u64 ks[3][16], prev = load64(iv);
    u8 b[8];
    WIPE_AFTER(ks); WIPE_AFTER(b);
    for (int i = 0; i < 3; i++) des_keys(key + 8 * i, ks[i]);
    size_t start = out->n;
    for (size_t at = 0; at < n; at += 8) {
        u64 c = load64(in + at);
        store64(b, prev ^ des(ks[0], des(ks[1], des(ks[2], c, true), false), true));
        prev = c;
        buf_add(out, b, 8);
    }
    return unpad(out, start, 8);
}

// ── AES key wrap, RFC 3394 ──────────────────────────────────────
CLEAN_VOID(pgp_key_wrap, BELOW_4K, (const Aes *kek, const u8 *in, size_t n, u8 *out), (kek, in, n, out)) {
    u8 b[16];
    memset(b, 0xA6, 8);
    memmove(out + 8, in, n);
    u32 t = 0;
    for (int j = 0; j < 6; j++)
        for (size_t i = 8; i <= n; i += 8) {
            memcpy(b + 8, out + i, 8);
            aes_block(kek, b, b);
            t++;
            for (int k = 0; k < 4; k++) b[7 - k] ^= (u8)(t >> (8 * k));
            memcpy(out + i, b + 8, 8);
        }
    memcpy(out, b, 8);
    wipe(b, sizeof b);
}
CLEAN(bool, pgp_key_unwrap, BELOW_4K, (const Aes *kek, const u8 *in, size_t n, u8 *out), (kek, in, n, out)) {
    if (n < 24 || n % 8 || n > 4096) return false;
    u8 b[16], want[8];
    memcpy(b, in, 8);
    memmove(out, in + 8, n - 8);
    u32 t = (u32)(6 * (n / 8 - 1));
    for (int j = 0; j < 6; j++)
        for (size_t i = n - 8; i >= 8; i -= 8) {
            for (int k = 0; k < 4; k++) b[7 - k] ^= (u8)(t >> (8 * k));
            t--;
            memcpy(b + 8, out + i - 8, 8);
            aes_block_dec(kek, b, b);
            memcpy(out + i - 8, b + 8, 8);
        }
    memset(want, 0xA6, 8);
    bool ok = ct_equal(b, want, 8);
    if (!ok) wipe(out, n - 8);
    wipe(b, sizeof b);
    return ok;
}

// ── OCB (RFC 7253) and EAX ──────────────────────────────────────
static void xor16(u8 *d, const u8 *a, const u8 *b) { for (int i = 0; i < 16; i++) d[i] = a[i] ^ b[i]; }
static void dbl(u8 d[16], const u8 s[16]) {
    u8 carry = (u8)(-(s[0] >> 7) & 0x87);
    for (int i = 0; i < 15; i++) d[i] = (u8)(s[i] << 1 | s[i + 1] >> 7);
    d[15] = (u8)(s[15] << 1) ^ carry;
}
typedef struct { const Aes *a; u8 star[16], dollar[16], l[48][16]; int made; } Ocb;
static const u8 *ocb_l(Ocb *o, u64 i) {
    int z = __builtin_ctzll(i);
    while (o->made <= z) { dbl(o->l[o->made], o->made ? o->l[o->made - 1] : o->dollar); o->made++; }
    return o->l[z];
}
static void ocb_hash(Ocb *o, const u8 *p, size_t n, u8 sum[16]) {
    u8 off[16] = {0}, b[16];
    memset(sum, 0, 16);
    u64 i = 1;
    for (; n >= 16; p += 16, n -= 16, i++) {
        xor16(off, off, ocb_l(o, i));
        xor16(b, p, off);
        aes_block(o->a, b, b);
        xor16(sum, sum, b);
    }
    if (!n) return;
    u8 last[16] = {0};
    memcpy(last, p, n);
    last[n] = 0x80;
    xor16(off, off, o->star);
    xor16(b, last, off);
    aes_block(o->a, b, b);
    xor16(sum, sum, b);
}
static void ocb(const Aes *a, const u8 nonce[15], const void *aad, size_t an, const u8 *in, size_t n, u8 *out, u8 tag[16], bool open) {
    Ocb o = {.a = a};
    u8 zero[16] = {0}, top[16], stretch[24], off[16], sum[16] = {0}, b[16], h[16], last[16] = {0};
    WIPE_AFTER(o); WIPE_AFTER(stretch); WIPE_AFTER(off); WIPE_AFTER(sum); WIPE_AFTER(b); WIPE_AFTER(last);
    aes_block(a, zero, o.star);
    dbl(o.dollar, o.star);
    top[0] = 1;
    memcpy(top + 1, nonce, 15);
    int bottom = top[15] & 63;
    top[15] &= 0xC0;
    aes_block(a, top, stretch);
    for (int i = 0; i < 8; i++) stretch[16 + i] = stretch[i] ^ stretch[i + 1];
    int by = bottom / 8, bi = bottom % 8;
    for (int i = 0; i < 16; i++) off[i] = (u8)(stretch[by + i] << bi | (bi ? stretch[by + i + 1] >> (8 - bi) : 0));
    u64 k = 1;
    for (; n >= 16; in += 16, out += 16, n -= 16, k++) {
        xor16(off, off, ocb_l(&o, k));
        if (!open) xor16(sum, sum, in);
        xor16(b, in, off);
        if (open) aes_block_dec(a, b, b); else aes_block(a, b, b);
        xor16(out, b, off);
        if (open) xor16(sum, sum, out);
    }
    if (n) {
        xor16(off, off, o.star);
        aes_block(a, off, b);
        for (size_t i = 0; i < n; i++) {
            u8 c = in[i];
            out[i] = c ^ b[i];
            last[i] = open ? out[i] : c;
        }
        last[n] = 0x80;
        xor16(sum, sum, last);
    }
    xor16(b, sum, off);
    xor16(b, b, o.dollar);
    aes_block(a, b, b);
    ocb_hash(&o, aad, an, h);
    xor16(tag, b, h);
}
static void omac(const Aes *a, u8 kind, const u8 *p, size_t n, u8 out[16]) {
    u8 l[16] = {0}, x[16] = {0}, b[16];
    WIPE_AFTER(l); WIPE_AFTER(x); WIPE_AFTER(b);
    aes_block(a, l, l);
    dbl(l, l); // for a whole last block; once more for a padded one
    x[15] = kind;
    if (!n) { xor16(x, x, l); aes_block(a, x, out); return; }
    aes_block(a, x, x);
    for (; n > 16; p += 16, n -= 16) { xor16(x, x, p); aes_block(a, x, x); }
    memset(b, 0, 16);
    memcpy(b, p, n);
    if (n < 16) { b[n] = 0x80; dbl(l, l); }
    xor16(x, x, b);
    xor16(x, x, l);
    aes_block(a, x, out);
}
static void ctr(const Aes *a, const u8 start[16], const u8 *in, size_t n, u8 *out) {
    u8 c[16], ks[16];
    memcpy(c, start, 16);
    for (size_t at = 0; at < n; at += 16) {
        aes_block(a, c, ks);
        for (size_t i = 0; i < 16 && at + i < n; i++) out[at + i] = in[at + i] ^ ks[i];
        for (u32 i = 16, carry = 1; i--; carry >>= 8) { carry += c[i]; c[i] = (u8)carry; }
    }
    wipe(ks, sizeof ks);
}
int pgp_aead_nonce(int alg) { return alg == AEAD_EAX ? 16 : alg == AEAD_OCB ? 15 : alg == AEAD_GCM ? 12 : 0; }
CLEAN_VOID(pgp_aead_seal, BELOW_4K, (int alg, const Aes *a, const u8 *nonce, const void *aad, size_t an, const u8 *in, size_t n, u8 *out, u8 tag[16]), (alg, a, nonce, aad, an, in, n, out, tag)) {
    if (alg == AEAD_GCM) { aes_gcm_seal(a, nonce, aad, an, in, n, out, tag); return; }
    if (alg == AEAD_OCB) { ocb(a, nonce, aad, an, in, n, out, tag, false); return; }
    u8 nm[16], h[16], c[16];
    omac(a, 0, nonce, 16, nm);
    omac(a, 1, aad, an, h);
    ctr(a, nm, in, n, out);
    omac(a, 2, out, n, c);
    xor16(tag, nm, h);
    xor16(tag, tag, c);
}
CLEAN(bool, pgp_aead_open, BELOW_4K, (int alg, const Aes *a, const u8 *nonce, const void *aad, size_t an, const u8 *in, size_t n, const u8 tag[16], u8 *out), (alg, a, nonce, aad, an, in, n, tag, out)) {
    if (alg == AEAD_GCM) return aes_gcm_open(a, nonce, aad, an, in, n, tag, out);
    u8 t[16];
    if (alg == AEAD_OCB) {
        ocb(a, nonce, aad, an, in, n, out, t, true);
        if (ct_equal(t, tag, 16)) return true;
        wipe(out, n);
        return false;
    }
    u8 nm[16], h[16], c[16];
    omac(a, 0, nonce, 16, nm);
    omac(a, 1, aad, an, h);
    omac(a, 2, in, n, c);
    xor16(t, nm, h);
    xor16(t, t, c);
    if (!ct_equal(t, tag, 16)) return false;
    ctr(a, nm, in, n, out);
    return true;
}

// ── BLAKE2b and Argon2id (RFC 7693, RFC 9106) ───────────────────
static const u64 B2_IV[8] = {0x6a09e667f3bcc908u, 0xbb67ae8584caa73bu, 0x3c6ef372fe94f82bu, 0xa54ff53a5f1d36f1u,
                             0x510e527fade682d1u, 0x9b05688c2b3e6c1fu, 0x1f83d9abfb41bd6bu, 0x5be0cd19137e2179u};
static const u8 B2_S[10][16] = {{0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15}, {14,10,4,8,9,15,13,6,1,12,0,2,11,7,5,3},
    {11,8,12,0,5,2,15,13,10,14,3,6,7,1,9,4}, {7,9,3,1,13,12,11,14,2,6,5,10,4,0,15,8}, {9,0,5,7,2,4,10,15,14,1,11,12,6,8,3,13},
    {2,12,6,10,0,11,8,3,4,13,7,5,15,14,1,9}, {12,5,1,15,14,13,4,10,0,7,6,3,9,2,8,11}, {13,11,7,14,12,1,3,9,5,0,15,4,8,6,2,10},
    {6,15,14,9,11,3,0,8,12,2,13,7,1,4,10,5}, {10,2,8,4,7,6,1,5,15,11,9,14,3,12,13,0}};
static u64 ror(u64 v, int n) { return v >> n | v << (64 - n); }
static u64 le64(const u8 *p) { u64 v = 0; for (int i = 7; i >= 0; i--) v = v << 8 | p[i]; return v; }
static void put_le(u8 *p, u64 v, int n) { for (int i = 0; i < n; i++) p[i] = (u8)(v >> (8 * i)); }

typedef struct { u64 h[8], n; u8 buf[128]; size_t used, out; } Blake;
static void blake_block(Blake *b, bool last) {
    u64 m[16], v[16];
    for (int i = 0; i < 16; i++) m[i] = le64(b->buf + 8 * i);
    for (int i = 0; i < 8; i++) { v[i] = b->h[i]; v[i + 8] = B2_IV[i]; }
    v[12] ^= b->n;
    if (last) v[14] = ~v[14];
    for (int r = 0; r < 12; r++)
        for (int k = 0; k < 8; k++) {
            const u8 *s = B2_S[r % 10] + 2 * k;
            int i0 = k & 3, d = k >> 2; // columns first, then diagonals
            u64 *a = v + i0, *bb = v + 4 + ((i0 + d) & 3), *c = v + 8 + ((i0 + 2 * d) & 3), *e = v + 12 + ((i0 + 3 * d) & 3);
            *a += *bb + m[s[0]]; *e = ror(*e ^ *a, 32); *c += *e; *bb = ror(*bb ^ *c, 24);
            *a += *bb + m[s[1]]; *e = ror(*e ^ *a, 16); *c += *e; *bb = ror(*bb ^ *c, 63);
        }
    for (int i = 0; i < 8; i++) b->h[i] ^= v[i] ^ v[i + 8];
}
static void blake_add(Blake *b, const void *p, size_t n) {
    const u8 *s = p;
    while (n) {
        if (b->used == 128) { b->n += 128; blake_block(b, false); b->used = 0; }
        size_t m = MIN(n, 128 - b->used);
        memcpy(b->buf + b->used, s, m);
        b->used += m; s += m; n -= m;
    }
}
static void blake_init(Blake *b, size_t out, const void *key, size_t kn) {
    *b = (Blake){.out = out};
    memcpy(b->h, B2_IV, 64);
    b->h[0] ^= 0x01010000u ^ kn << 8 ^ out;
    if (kn) { memcpy(b->buf, key, kn); b->used = 128; }
}
static void blake_end(Blake *b, u8 *out) {
    b->n += b->used;
    memset(b->buf + b->used, 0, 128 - b->used);
    blake_block(b, true);
    for (size_t i = 0; i < b->out; i++) out[i] = (u8)(b->h[i / 8] >> (8 * (i % 8)));
    wipe(b, sizeof *b);
}
CLEAN_VOID(pgp_blake2b, BELOW_4K, (const void *key, size_t kn, const void *p, size_t n, u8 *out, size_t on), (key, kn, p, n, out, on)) {
    Blake b;
    blake_init(&b, on, key, kn);
    blake_add(&b, p, n);
    blake_end(&b, out);
}
static void blake_long(const u8 *p, size_t n, u8 *out, size_t on) { // H' of RFC 9106
    u8 len[4], v[64];
    put_le(len, on, 4);
    Blake b;
    blake_init(&b, MIN(on, 64), NULL, 0);
    blake_add(&b, len, 4);
    blake_add(&b, p, n);
    blake_end(&b, v);
    while (on > 64) {
        memcpy(out, v, 32);
        out += 32; on -= 32;
        pgp_blake2b(NULL, 0, v, 64, v, MIN(on, 64));
    }
    memcpy(out, v, on);
    wipe(v, sizeof v);
}

typedef struct { u64 v[128]; } Block;
static void argon_round(u64 *v[16]) {
    for (int k = 0; k < 8; k++) {
        int i = k & 3, d = k >> 2;
        u64 *a = v[i], *b = v[4 + ((i + d) & 3)], *c = v[8 + ((i + 2 * d) & 3)], *e = v[12 + ((i + 3 * d) & 3)];
#define MUL(x, y) ((x) + (y) + 2 * (u64)(u32)(x) * (u32)(y))
        *a = MUL(*a, *b); *e = ror(*e ^ *a, 32); *c = MUL(*c, *e); *b = ror(*b ^ *c, 24);
        *a = MUL(*a, *b); *e = ror(*e ^ *a, 16); *c = MUL(*c, *e); *b = ror(*b ^ *c, 63);
#undef MUL
    }
}
static void argon_mix(Block *out, const Block *x, const Block *y, bool add) {
    Block r, z;
    for (int i = 0; i < 128; i++) z.v[i] = r.v[i] = x->v[i] ^ y->v[i];
    u64 *p[16];
    for (int i = 0; i < 8; i++) {
        for (int k = 0; k < 16; k++) p[k] = z.v + 16 * i + k;
        argon_round(p);
    }
    for (int i = 0; i < 8; i++) {
        for (int k = 0; k < 16; k++) p[k] = z.v + 16 * (k / 2) + 2 * i + (k & 1);
        argon_round(p);
    }
    for (int i = 0; i < 128; i++) out->v[i] = (add ? out->v[i] : 0) ^ r.v[i] ^ z.v[i];
}
CLEAN(bool, pgp_argon2id, BELOW_16K, (const void *pass, size_t pn, const u8 *salt, size_t sn, const void *key, size_t kn, const void *ad, size_t an,
              u32 passes, u32 lanes, u32 mem_kib, u8 *out, size_t n), (pass, pn, salt, sn, key, kn, ad, an, passes, lanes, mem_kib, out, n)) {
    if (!passes || !lanes || lanes > 255 || mem_kib < 8 * lanes || mem_kib > 1u << 21) return false;
    u32 seg = mem_kib / (4 * lanes), len = seg * 4;
    Block *m = malloc((size_t)len * lanes * sizeof *m); // may well be refused: the message chose the size
    if (!m) return false;
    u8 h[72], raw[1024], w[4];
    Blake b;
    blake_init(&b, 64, NULL, 0);
    const u32 head[6] = {lanes, (u32)n, mem_kib, passes, 0x13, 2};
    for (int i = 0; i < 6; i++) { put_le(w, head[i], 4); blake_add(&b, w, 4); }
    const Bytes in[4] = {{pass, pn}, {salt, sn}, {key, kn}, {ad, an}};
    for (int i = 0; i < 4; i++) { put_le(w, in[i].n, 4); blake_add(&b, w, 4); blake_add(&b, in[i].p, in[i].n); }
    blake_end(&b, h);
    for (u32 l = 0; l < lanes; l++)
        for (u32 i = 0; i < 2; i++) {
            put_le(h + 64, i, 4);
            put_le(h + 68, l, 4);
            blake_long(h, 72, raw, 1024);
            for (int k = 0; k < 128; k++) m[l * (size_t)len + i].v[k] = le64(raw + 8 * k);
        }
    static const Block zero;
    for (u32 t = 0; t < passes; t++)
        for (u32 s = 0; s < 4; s++)
            for (u32 l = 0; l < lanes; l++) {
                Block *lane = m + (size_t)l * len, addr = {0}, ctl = {0};
                bool indep = !t && s < 2;
                ctl.v[0] = t; ctl.v[1] = l; ctl.v[2] = s; ctl.v[3] = (u64)len * lanes; ctl.v[4] = passes; ctl.v[5] = 2;
                for (u32 i = 0; i < seg; i++) {
                    if (indep && !(i & 127)) {
                        ctl.v[6]++;
                        argon_mix(&addr, &zero, &ctl, false);
                        argon_mix(&addr, &zero, &addr, false);
                    }
                    if (!t && !s && i < 2) continue;
                    u32 at = s * seg + i, prev = at ? at - 1 : len - 1;
                    u64 j = indep ? addr.v[i & 127] : lane[prev].v[0];
                    u32 ref = !t && !s ? l : (u32)(j >> 32) % lanes;
                    // How many blocks may be looked at, and where they start
                    u32 area = (t ? len - seg : s * seg) + (ref == l ? i - 1 : i ? 0 : (u32)-1);
                    u64 x = (j & 0xFFFFFFFF) * (j & 0xFFFFFFFF) >> 32;
                    u32 z = area - 1 - (u32)(area * x >> 32);
                    u32 start = t && s < 3 ? (s + 1) * seg : 0;
                    argon_mix(lane + at, lane + prev, m + (size_t)ref * len + (start + z) % len, t > 0);
                }
            }
    Block last = m[len - 1];
    for (u32 l = 1; l < lanes; l++)
        for (int k = 0; k < 128; k++) last.v[k] ^= m[l * (size_t)len + len - 1].v[k];
    for (int k = 0; k < 128; k++) put_le(raw + 8 * k, last.v[k], 8);
    blake_long(raw, 1024, out, n);
    wipe(raw, sizeof raw);
    wipe(h, sizeof h);
    wipe(&last, sizeof last);
    wipe(m, (size_t)len * lanes * sizeof *m);
    free(m);
    return true;
}

// ── PBKDF2, and the older way of PKCS #12 (RFC 7292, B.2) ───────
CLEAN_VOID(pgp_pbkdf2, BELOW_4K, (int kind, const void *pass, size_t pn, const u8 *salt, size_t sn, u32 rounds, u8 *out, size_t n), (kind, pass, pn, salt, sn, rounds, out, n)) {
    size_t hn = (size_t)pgp_hash_len(kind), bn = kind <= 256 ? 64 : 128;
    u8 pad[128] = {0}, u[64], t[64];
    if (pn > bn) { Hash h; hash_init(&h, kind); hash_add(&h, pass, pn); hash_end(&h, pad); }
    else if (pn) memcpy(pad, pass, pn);
    Hash in, ot; // both states after the key block, so that a round costs two blocks
    for (size_t i = 0; i < bn; i++) pad[i] ^= 0x36;
    hash_init(&in, kind); hash_add(&in, pad, bn);
    for (size_t i = 0; i < bn; i++) pad[i] ^= 0x36 ^ 0x5C;
    hash_init(&ot, kind); hash_add(&ot, pad, bn);
    for (u32 block = 1; n; block++) {
        u8 be[4] = {(u8)(block >> 24), (u8)(block >> 16), (u8)(block >> 8), (u8)block};
        memset(t, 0, sizeof t);
        for (u32 r = 0; r < rounds; r++) {
            Hash h = in;
            if (!r) { hash_add(&h, salt, sn); hash_add(&h, be, 4); } else hash_add(&h, u, hn);
            hash_end(&h, u);
            h = ot;
            hash_add(&h, u, hn);
            hash_end(&h, u);
            for (size_t i = 0; i < hn; i++) t[i] ^= u[i];
        }
        size_t m = MIN(n, hn);
        memcpy(out, t, m);
        out += m; n -= m;
    }
    wipe(pad, sizeof pad); wipe(u, sizeof u); wipe(t, sizeof t); wipe(&in, sizeof in); wipe(&ot, sizeof ot);
}
CLEAN_VOID(pgp_pkcs12_kdf, BELOW_4K, (int kind, int id, const u8 *pass, size_t pn, const u8 *salt, size_t sn, u32 rounds, u8 *out, size_t n), (kind, id, pass, pn, salt, sn, rounds, out, n)) {
    size_t hn = (size_t)pgp_hash_len(kind), v = kind <= 256 ? 64 : 128;
    size_t sl = (sn + v - 1) / v * v, pl = (pn + v - 1) / v * v, il = sl + pl;
    u8 d[128], a[64], *in = xmalloc(il);
    memset(d, id, v);
    for (size_t i = 0; i < sl; i++) in[i] = salt[i % sn];
    for (size_t i = 0; i < pl; i++) in[sl + i] = pass[i % pn];
    while (n) {
        for (u32 r = 0; r < MAX(rounds, 1); r++) {
            Hash h;
            hash_init(&h, kind);
            if (!r) { hash_add(&h, d, v); hash_add(&h, in, il); } else hash_add(&h, a, hn);
            hash_end(&h, a);
        }
        size_t m = MIN(n, hn);
        memcpy(out, a, m);
        out += m; n -= m;
        for (size_t at = 0; at < il; at += v) { // each block plus the repeated hash, plus one
            u32 c = 1;
            for (size_t i = v; i--;) { c += in[at + i] + a[i % hn]; in[at + i] = (u8)c; c >>= 8; }
        }
    }
    wipe(in, il); wipe(a, sizeof a);
    free(in);
}

// ── RSA padding ─────────────────────────────────────────────────
static u32 ct_is_zero(u32 v) { return ((v | -v) >> 31) - 1; } // all ones for 0
static void mgf_xor(int kind, const u8 *seed, size_t sn, u8 *p, size_t n) {
    u8 t[64];
    WIPE_AFTER(t);
    for (u32 c = 0; n; c++) {
        u8 be[4] = {(u8)(c >> 24), (u8)(c >> 16), (u8)(c >> 8), (u8)c};
        Hash h;
        hash_init(&h, kind);
        hash_add(&h, seed, sn);
        hash_add(&h, be, 4);
        size_t m = (size_t)hash_end(&h, t);
        m = MIN(m, n);
        for (size_t i = 0; i < m; i++) p[i] ^= t[i];
        p += m; n -= m;
    }
}
CLEAN(bool, pgp_rsa_seal_pkcs1, BELOW_16K, (Bytes n, Bytes e, const u8 *msg, size_t mn, u8 *out), (n, e, msg, mn, out)) {
    if (n.n < mn + 11 || n.n > 1024) return false;
    u8 em[1024] = {0, 2};
    size_t ps = n.n - mn - 3;
    random_bytes(em + 2, ps);
    for (size_t i = 0; i < ps; i++) while (!em[2 + i]) random_bytes(em + 2 + i, 1);
    em[2 + ps] = 0;
    memcpy(em + 3 + ps, msg, mn);
    bool ok = rsa_public(n.p, n.n, e.p, e.n, em, n.n, out);
    wipe(em, sizeof em);
    return ok;
}
CLEAN(bool, pgp_rsa_seal_oaep, BELOW_16K, (Bytes n, Bytes e, int kind, const u8 *msg, size_t mn, u8 *out), (n, e, kind, msg, mn, out)) {
    size_t h = (size_t)pgp_hash_len(kind), k = n.n;
    if (k > 1024 || k < 2 * h + 2 + mn) return false;
    u8 em[1024] = {0}, *seed = em + 1, *db = em + 1 + h;
    size_t dn = k - h - 1;
    Hash s;
    hash_init(&s, kind);
    hash_end(&s, db);
    db[dn - mn - 1] = 1;
    memcpy(db + dn - mn, msg, mn);
    random_bytes(seed, h);
    mgf_xor(kind, seed, h, db, dn);
    mgf_xor(kind, db, dn, seed, h);
    bool ok = rsa_public(n.p, n.n, e.p, e.n, em, k, out);
    wipe(em, sizeof em);
    return ok;
}
CLEAN(bool, pgp_rsa_sign_pkcs1, BELOW_64K, (Bytes n, Bytes d, int kind, const u8 *hash, u8 *sig), (n, d, kind, hash, sig)) {
    static const u8 head[19] = {0x30, 0, 0x30, 13, 6, 9, 0x60, 0x86, 0x48, 1, 0x65, 3, 4, 2, 0, 5, 0, 4, 0};
    u8 em[1024] = {0, 1}, t[19];
    size_t h = (size_t)pgp_hash_len(kind);
    if (kind == 160 || n.n > 1024 || n.n < h + 19 + 11) return false;
    memcpy(t, head, 19);
    t[1] = (u8)(17 + h);
    t[14] = kind == 256 ? 1 : kind == 384 ? 2 : 3;
    t[18] = (u8)h;
    size_t ps = n.n - 3 - 19 - h;
    memset(em + 2, 0xFF, ps);
    memcpy(em + 3 + ps, t, 19);
    memcpy(em + 22 + ps, hash, h);
    return rsa_private(n.p, n.n, d.p, d.n, em, n.n, sig);
}
CLEAN(u32, pgp_rsa_unpad_pkcs1, BELOW_4K, (const u8 *em, size_t k, u8 *msg, size_t mn), (em, k, msg, mn)) {
    memset(msg, 0, mn);
    if (k < mn + 11) return 0;
    u32 ok = ct_is_zero(em[0]) & ct_is_zero(em[1] ^ 2u) & ct_is_zero(em[k - mn - 1]);
    for (size_t i = 2; i < k - mn - 1; i++) ok &= ~ct_is_zero(em[i]);
    for (size_t i = 0; i < mn; i++) msg[i] = em[k - mn + i] & (u8)ok;
    return ok;
}
CLEAN(u32, pgp_rsa_unpad_oaep, BELOW_4K, (int kind, int mgf_kind, const u8 *em, size_t k, u8 *msg, size_t mn), (kind, mgf_kind, em, k, msg, mn)) {
    size_t h = (size_t)pgp_hash_len(kind);
    memset(msg, 0, mn);
    if (k > 1024 || k < 2 * h + 2 + mn) return 0;
    u8 t[1024], lh[64];
    memcpy(t, em, k);
    u8 *seed = t + 1, *db = t + 1 + h;
    size_t dn = k - h - 1;
    mgf_xor(mgf_kind, db, dn, seed, h);
    mgf_xor(mgf_kind, seed, h, db, dn);
    Hash s;
    hash_init(&s, kind);
    hash_end(&s, lh);
    u32 ok = ct_is_zero(t[0]);
    for (size_t i = 0; i < h; i++) ok &= ct_is_zero((u32)db[i] ^ lh[i]);
    for (size_t i = h; i < dn - mn - 1; i++) ok &= ct_is_zero(db[i]);
    ok &= ct_is_zero(db[dn - mn - 1] ^ 1u);
    for (size_t i = 0; i < mn; i++) msg[i] = db[dn - mn + i] & (u8)ok;
    wipe(t, sizeof t);
    return ok;
}

// ── ECDSA signatures as DER ─────────────────────────────────────
static void der_uint(Buf *b, Bytes v) {
    while (v.n > 1 && !*v.p) v.p++, v.n--;
    bool pad = !v.n || *v.p >> 7;
    buf_ch(b, 2);
    buf_ch(b, (char)(v.n + pad));
    if (pad) buf_ch(b, 0);
    buf_add(b, v.p, v.n);
}
void pgp_ecdsa_to_der(Bytes r, Bytes s, Buf *der) {
    Buf b = {0};
    if (r.n <= 66 && s.n <= 66) { der_uint(&b, r); der_uint(&b, s); }
    buf_ch(der, 0x30);
    if (b.n > 127) buf_ch(der, (char)0x81);
    buf_ch(der, (char)b.n);
    buf_add(der, b.p, b.n);
    buf_free(&b);
}
bool pgp_ecdsa_from_der(const u8 *der, size_t n, Bytes *r, Bytes *s) {
    Rd d = pgp_rd_of(der, n);
    if (pgp_rd_be(&d, 1) != 0x30) return false;
    u32 len = pgp_rd_be(&d, 1);
    if (len == 0x81) len = pgp_rd_be(&d, 1);
    if (len != pgp_rd_left(&d)) return false;
    for (int i = 0; i < 2; i++) {
        if (pgp_rd_be(&d, 1) != 2) return false;
        Bytes v = pgp_rd_bytes(&d, pgp_rd_be(&d, 1));
        while (v.n && !*v.p) v.p++, v.n--;
        *(i ? s : r) = v;
    }
    return !d.bad && !pgp_rd_left(&d);
}

// ── bzip2, reading ──────────────────────────────────────────────
typedef struct { const u8 *p; size_t n, at; u64 bits; int nb; bool bad; } BitsBe;
static u32 bz_take(BitsBe *b, int n) {
    while (b->nb < n) {
        if (b->at >= b->n) { b->bad = true; return 0; }
        b->bits = b->bits << 8 | b->p[b->at++];
        b->nb += 8;
    }
    b->nb -= n;
    return (u32)(b->bits >> b->nb & ((1ull << n) - 1));
}
typedef struct { int count[21]; u16 sym[258]; } BzCode;
static bool bz_code(BitsBe *b, BzCode *c, int n) {
    u8 len[258];
    int l = (int)bz_take(b, 5);
    memset(c, 0, sizeof *c);
    for (int i = 0; i < n; i++) {
        while (!b->bad && l >= 1 && l <= 20 && bz_take(b, 1)) l += bz_take(b, 1) ? -1 : 1;
        if (b->bad || l < 1 || l > 20) return false;
        len[i] = (u8)l;
        c->count[l]++;
    }
    int k = 0;
    for (int j = 1; j <= 20; j++) for (int i = 0; i < n; i++) if (len[i] == j) c->sym[k++] = (u16)i;
    return true;
}
static int bz_sym(BitsBe *b, const BzCode *c) {
    int code = 0, first = 0, index = 0;
    for (int l = 1; l <= 20; l++) {
        code |= (int)bz_take(b, 1);
        if (b->bad) return -1;
        if (code - first < c->count[l]) return code < first ? -1 : c->sym[index + code - first];
        index += c->count[l];
        first = (first + c->count[l]) << 1;
        code <<= 1;
    }
    return -1;
}
static u32 bz_crc(u32 crc, u8 v) {
    static u32 t[256];
    static bool made;
    if (!__atomic_load_n(&made, __ATOMIC_ACQUIRE)) {
        for (u32 i = 0; i < 256; i++) {
            u32 c = i << 24;
            for (int k = 0; k < 8; k++) c = c << 1 ^ (c >> 31 ? 0x04C11DB7u : 0);
            __atomic_store_n(&t[i], c, __ATOMIC_RELAXED);
        }
        __atomic_store_n(&made, true, __ATOMIC_RELEASE);
    }
    return crc << 8 ^ t[crc >> 24 ^ v];
}
static bool bz_block(BitsBe *b, u32 *tt, u32 max, Buf *out, size_t base, size_t limit) {
    u32 want = bz_take(b, 32);
    if (bz_take(b, 1)) return false; // randomised: not written since 1996
    u32 orig = bz_take(b, 24), groups = bz_take(b, 16);
    u8 mtf[256];
    int used = 0;
    for (int i = 0; i < 16; i++) {
        if (!(groups >> (15 - i) & 1)) continue;
        u32 bits = bz_take(b, 16);
        for (int k = 0; k < 16; k++) if (bits >> (15 - k) & 1) mtf[used++] = (u8)(16 * i + k);
    }
    int tables = (int)bz_take(b, 3), nsel = (int)bz_take(b, 15);
    if (b->bad || !used || tables < 2 || tables > 6 || nsel < 1) return false;
    u8 *sel = xcalloc((size_t)nsel, 1), order[6] = {0, 1, 2, 3, 4, 5};
    BzCode *codes = xmalloc(sizeof *codes * 6);
    bool ok = false;
    for (int i = 0; i < nsel; i++) {
        int j = 0;
        while (bz_take(b, 1)) if (++j >= tables) goto done;
        if (b->bad) goto done;
        u8 v = order[j];
        memmove(order + 1, order, (size_t)j);
        sel[i] = order[0] = v;
    }
    for (int i = 0; i < tables; i++) if (!bz_code(b, codes + i, used + 2)) goto done;
    u32 n = 0, count[256] = {0}, run = 0, bit = 1;
    for (int i = 0;; i++) {
        if (i / 50 >= nsel) goto done;
        int s = bz_sym(b, codes + sel[i / 50]);
        if (s < 0) goto done;
        if (s < 2) { // runs of the first symbol, in bijective base 2
            if (bit > max) goto done;
            run += bit << s;
            bit <<= 1;
            continue;
        }
        if (run > max - n) goto done;
        count[mtf[0]] += run;
        while (run) tt[n++] = mtf[0], run--;
        bit = 1;
        if (s == used + 1) break;
        if (n >= max) goto done;
        u8 v = mtf[s - 1];
        memmove(mtf + 1, mtf, (size_t)(s - 1));
        mtf[0] = v;
        tt[n++] = v;
        count[v]++;
    }
    if (orig >= n) goto done;
    u32 sum = 0;
    for (int i = 0; i < 256; i++) { u32 c = count[i]; count[i] = sum; sum += c; }
    for (u32 i = 0; i < n; i++) tt[count[tt[i] & 255]++] |= i << 8;
    u32 at = tt[orig] >> 8, crc = ~0u;
    int same = 0, last = -1;
    for (u32 i = 0; i < n; i++) {
        at = tt[at];
        u8 v = (u8)at;
        at >>= 8;
        u32 times = 1;
        if (same == 4) { times = v; v = (u8)last; same = 0; last = -1; }
        else { same = v == last ? same + 1 : 1; last = v; }
        if (times > limit - (out->n - base)) goto done;
        while (times--) { buf_ch(out, (char)v); crc = bz_crc(crc, v); }
    }
    ok = ~crc == want;
done:
    free(sel);
    free(codes);
    return ok;
}
bool pgp_bzip2_decode(const u8 *p, size_t n, Buf *out, size_t limit) {
    BitsBe b = {.p = p, .n = n};
    if (n < 14 || memcmp(p, "BZh", 3) || p[3] < '1' || p[3] > '9') return false;
    b.at = 4;
    u32 max = (u32)(p[3] - '0') * 100000, *tt = xmalloc(max * sizeof *tt);
    size_t base = out->n;
    bool ok = false;
    for (;;) {
        u32 hi = bz_take(&b, 24), lo = bz_take(&b, 24);
        if (b.bad) break;
        if (hi == 0x177245 && lo == 0x385090) { ok = true; break; }
        if (hi != 0x314159 || lo != 0x265359 || !bz_block(&b, tt, max, out, base, limit)) break;
    }
    free(tt);
    return ok;
}

// ── Addresses of a letter ───────────────────────────────────────
static void addresses(const char *v, Addrs *out) {
    // Quoted names and comments can hold anything, addresses included; what is in angle brackets is what counts
    int depth = 0;
    bool quoted = false, angle = false;
    Buf word = {0}, one = {0};
    for (const char *s = v;; s++) {
        if (*s && quoted) { if (*s == '\\' && s[1]) s++; else if (*s == '"') quoted = false; continue; }
        if (*s == '(') { depth++; continue; }
        if (*s && depth) { if (*s == '\\' && s[1]) s++; else if (*s == ')') depth--; continue; }
        if (*s == '"') { quoted = true; continue; }
        if (*s == '<') { angle = true; word.n = one.n = 0; continue; }
        bool end = !*s || *s == ',' || *s == ';';
        if (!end && *s != '>' && *s != ':' && (u8)*s > ' ') { buf_ch(&word, *s); continue; }
        if (angle && !end && *s != '>') continue;
        if (word.n && memchr(word.p, '@', word.n)) { one.n = 0; buf_add(&one, word.p, word.n); }
        word.n = 0;
        angle = false;
        if (!end) continue;
        if (one.n && out->n < 1000) vec_push(out, ((Addr){NULL, xstrndup(one.p, one.n)}));
        one.n = 0;
        if (!*s) break;
    }
    buf_free(&word);
    buf_free(&one);
}
bool pgp_field_next(const char **p, const char *name, Buf *value) {
    size_t n = strlen(name);
    for (const char *s = *p; s && *s;) {
        const char *end = s; // with the lines that go on
        do end = strchr(end, '\n'), end = end ? end + 1 : s + strlen(s); while (*end == ' ' || *end == '\t');
        const char *c = s + n;
        bool is = str_istarts(s, name);
        while (is && (*c == ' ' || *c == '\t')) c++;
        *p = end;
        if (is && *c == ':') {
            value->n = 0;
            buf_add(value, "", 0);
            for (c++; c < end; c++) if (*c != '\r' && *c != '\n') buf_ch(value, *c);
            return true;
        }
        s = end;
    }
    return false;
}
void pgp_field_addresses(const char *headers, const char *field, Addrs *out) {
    Buf v = {0};
    while (pgp_field_next(&headers, field, &v)) addresses(v.p, out);
    buf_free(&v);
}
bool pgp_from_address(const char *headers, char *out, size_t max) {
    // With two From fields one program shows the first and another the last
    int fields = 0;
    const char *at = headers;
    Buf v = {0};
    Addrs a = {0};
    while (pgp_field_next(&at, "From", &v)) if (!fields++) addresses(v.p, &a);
    bool ok = fields == 1 && a.n == 1;
    snprintf(out, max, "%s", ok ? a.v[0].email : "");
    for (int i = 0; i < a.n; i++) free(a.v[i].email);
    vec_free(&a);
    buf_free(&v);
    return ok;
}
