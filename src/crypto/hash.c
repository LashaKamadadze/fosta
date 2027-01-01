// SHA-1, SHA-2 (FIPS 180-4), HMAC (RFC 2104), HKDF (RFC 5869), PBKDF2 (RFC 8018)
#include "crypto/crypto_int.h"

// ── Small tools ─────────────────────────────────────────────────
bool ct_equal(const void *a, const void *b, size_t n) {
    const u8 *x = a, *y = b;
    u64 diff = 0;
    for (size_t i = 0; i < n; i++) diff |= x[i] ^ y[i];
    diff = ct_is_zero(diff);
    CT_PUBLIC(&diff, sizeof diff);
    return diff != 0;
}
void wipe(void *p, size_t n) {
    if (n) memset(p, 0, n);
    __asm__("" : : "r"(p) : "memory"); // the memset may not be dropped
    regs_wipe();
}
__attribute__((noinline)) void wipe_below(size_t n) {
    u8 below[n];
    wipe(below, n);
}

// ── The compression functions ───────────────────────────────────
// The first 64 bits of the fractions of the cube roots of the first 80 primes;
// SHA-256 uses the upper half of the first 64.
static const u64 K[80] = {
    0x428a2f98d728ae22, 0x7137449123ef65cd, 0xb5c0fbcfec4d3b2f, 0xe9b5dba58189dbbc,
    0x3956c25bf348b538, 0x59f111f1b605d019, 0x923f82a4af194f9b, 0xab1c5ed5da6d8118,
    0xd807aa98a3030242, 0x12835b0145706fbe, 0x243185be4ee4b28c, 0x550c7dc3d5ffb4e2,
    0x72be5d74f27b896f, 0x80deb1fe3b1696b1, 0x9bdc06a725c71235, 0xc19bf174cf692694,
    0xe49b69c19ef14ad2, 0xefbe4786384f25e3, 0x0fc19dc68b8cd5b5, 0x240ca1cc77ac9c65,
    0x2de92c6f592b0275, 0x4a7484aa6ea6e483, 0x5cb0a9dcbd41fbd4, 0x76f988da831153b5,
    0x983e5152ee66dfab, 0xa831c66d2db43210, 0xb00327c898fb213f, 0xbf597fc7beef0ee4,
    0xc6e00bf33da88fc2, 0xd5a79147930aa725, 0x06ca6351e003826f, 0x142929670a0e6e70,
    0x27b70a8546d22ffc, 0x2e1b21385c26c926, 0x4d2c6dfc5ac42aed, 0x53380d139d95b3df,
    0x650a73548baf63de, 0x766a0abb3c77b2a8, 0x81c2c92e47edaee6, 0x92722c851482353b,
    0xa2bfe8a14cf10364, 0xa81a664bbc423001, 0xc24b8b70d0f89791, 0xc76c51a30654be30,
    0xd192e819d6ef5218, 0xd69906245565a910, 0xf40e35855771202a, 0x106aa07032bbd1b8,
    0x19a4c116b8d2d0c8, 0x1e376c085141ab53, 0x2748774cdf8eeb99, 0x34b0bcb5e19b48a8,
    0x391c0cb3c5c95a63, 0x4ed8aa4ae3418acb, 0x5b9cca4f7763e373, 0x682e6ff3d6b2b8a3,
    0x748f82ee5defb2fc, 0x78a5636f43172f60, 0x84c87814a1f0ab72, 0x8cc702081a6439ec,
    0x90befffa23631e28, 0xa4506cebde82bde9, 0xbef9a3f7b2c67915, 0xc67178f2e372532b,
    0xca273eceea26619c, 0xd186b8c721c0c207, 0xeada7dd6cde0eb1e, 0xf57d4f7fee6ed178,
    0x06f067aa72176fba, 0x0a637dc5a2c898a6, 0x113f9804bef90dae, 0x1b710b35131c471b,
    0x28db77f523047d84, 0x32caab7b40c72493, 0x3c9ebe0a15c9bebc, 0x431d67c49c100d4c,
    0x4cc5d4becb3e42b6, 0x597f299cfc657e2a, 0x5fcb6fab3ad6faec, 0x6c44198c4a475817,
};

#define ROR32(x, n) ((x) >> (n) | (x) << (32 - (n)))
#define ROR64(x, n) ((x) >> (n) | (x) << (64 - (n)))
#define CHOOSE(e, f, g) ((g) ^ ((e) & ((f) ^ (g))))
#define MAJORITY(a, b, c) (((a) & (b)) | ((c) & ((a) | (b))))

static void sha1_blocks(u64 *h, const u8 *p, size_t blocks) {
    u32 w[80];
    for (; blocks; blocks--, p += 64) {
        for (int i = 0; i < 16; i++) w[i] = load32be(p + 4 * i);
        for (int i = 16; i < 80; i++) w[i] = ROR32(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 31);
        u32 a = (u32)h[0], b = (u32)h[1], c = (u32)h[2], d = (u32)h[3], e = (u32)h[4];
        for (int i = 0; i < 80; i++) {
            u32 f = i < 20 ? CHOOSE(b, c, d) + 0x5a827999 : i < 40 ? (b ^ c ^ d) + 0x6ed9eba1 :
                    i < 60 ? MAJORITY(b, c, d) + 0x8f1bbcdc : (b ^ c ^ d) + 0xca62c1d6;
            u32 t = ROR32(a, 27) + f + e + w[i];
            e = d; d = c; c = ROR32(b, 2); b = a; a = t;
        }
        h[0] = (u32)h[0] + a; h[1] = (u32)h[1] + b; h[2] = (u32)h[2] + c; h[3] = (u32)h[3] + d; h[4] = (u32)h[4] + e;
        for (int i = 0; i < 5; i++) h[i] = (u32)h[i];
    }
    wipe(w, sizeof w);
}

// SHA-256 and SHA-512 differ in word size, rounds and rotations. The message
// schedule is a ring of 16 words; eight rounds go by before the names line up again.
#define SHA2(NAME, W, ROR, LOAD, SIZE, ROUNDS, KEY, A1, A2, A3, E1, E2, E3, S1, S2, S3, T1, T2, T3) \
static void NAME(u64 *h, const u8 *p, size_t blocks) { \
    W w[16]; \
    for (; blocks; blocks--, p += 16 * (SIZE)) { \
        W a = (W)h[0], b = (W)h[1], c = (W)h[2], d = (W)h[3], e = (W)h[4], f = (W)h[5], g = (W)h[6], k = (W)h[7]; \
        for (int i = 0; i < 16; i++) w[i] = LOAD(p + (SIZE) * i); \
        for (int i = 0; i < (ROUNDS); i += 8) { \
            if (i >= 16) for (int j = 0; j < 8; j++) { \
                W x = w[(i + j + 1) & 15], y = w[(i + j + 14) & 15]; \
                w[(i + j) & 15] += (ROR(x, S1) ^ ROR(x, S2) ^ x >> (S3)) + w[(i + j + 9) & 15] + \
                                   (ROR(y, T1) ^ ROR(y, T2) ^ y >> (T3)); \
            } \
            ROUND(a, b, c, d, e, f, g, k, 0, ROR, KEY, A1, A2, A3, E1, E2, E3) \
            ROUND(k, a, b, c, d, e, f, g, 1, ROR, KEY, A1, A2, A3, E1, E2, E3) \
            ROUND(g, k, a, b, c, d, e, f, 2, ROR, KEY, A1, A2, A3, E1, E2, E3) \
            ROUND(f, g, k, a, b, c, d, e, 3, ROR, KEY, A1, A2, A3, E1, E2, E3) \
            ROUND(e, f, g, k, a, b, c, d, 4, ROR, KEY, A1, A2, A3, E1, E2, E3) \
            ROUND(d, e, f, g, k, a, b, c, 5, ROR, KEY, A1, A2, A3, E1, E2, E3) \
            ROUND(c, d, e, f, g, k, a, b, 6, ROR, KEY, A1, A2, A3, E1, E2, E3) \
            ROUND(b, c, d, e, f, g, k, a, 7, ROR, KEY, A1, A2, A3, E1, E2, E3) \
        } \
        h[0] = (W)(h[0] + a); h[1] = (W)(h[1] + b); h[2] = (W)(h[2] + c); h[3] = (W)(h[3] + d); \
        h[4] = (W)(h[4] + e); h[5] = (W)(h[5] + f); h[6] = (W)(h[6] + g); h[7] = (W)(h[7] + k); \
    } \
    wipe(w, sizeof w); \
}
#define ROUND(a, b, c, d, e, f, g, h, j, ROR, KEY, A1, A2, A3, E1, E2, E3) \
    h += (ROR(e, E1) ^ ROR(e, E2) ^ ROR(e, E3)) + CHOOSE(e, f, g) + KEY(i + j) + w[(i + j) & 15]; \
    d += h; \
    h += (ROR(a, A1) ^ ROR(a, A2) ^ ROR(a, A3)) + MAJORITY(a, b, c);
#define K32(i) ((u32)(K[i] >> 32))
#define K64(i) K[i]
SHA2(sha256_blocks, u32, ROR32, load32be, 4, 64, K32, 2, 13, 22, 6, 11, 25, 7, 18, 3, 17, 19, 10)
SHA2(sha512_blocks, u64, ROR64, load64be, 8, 80, K64, 28, 34, 39, 14, 18, 41, 1, 8, 7, 19, 61, 6)

// ── Hashing piece by piece ──────────────────────────────────────
static size_t block_size(int kind) { return kind > 256 ? 128 : 64; }
static void blocks(Hash *h, const u8 *p, size_t n) {
    if (h->kind == 160) sha1_blocks(h->h, p, n);
    else if (h->kind == 256) sha256_blocks(h->h, p, n);
    else sha512_blocks(h->h, p, n);
}
void hash_init(Hash *h, int kind) {
    static const u64 sha1[8] = {0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476, 0xc3d2e1f0};
    // Fractions of the square roots of the first eight primes, and of the next eight
    static const u64 first[8] = {0x6a09e667f3bcc908, 0xbb67ae8584caa73b, 0x3c6ef372fe94f82b, 0xa54ff53a5f1d36f1,
                                 0x510e527fade682d1, 0x9b05688c2b3e6c1f, 0x1f83d9abfb41bd6b, 0x5be0cd19137e2179};
    static const u64 next[8] = {0xcbbb9d5dc1059ed8, 0x629a292a367cd507, 0x9159015a3070dd17, 0x152fecd8f70e5939,
                                0x67332667ffc00b31, 0x8eb44a8768581511, 0xdb0c2e0d64f98fa7, 0x47b5481dbefa4fa4};
    if (kind != 160 && kind != 256 && kind != 384 && kind != 512) die("no hash of kind %d", kind);
    *h = (Hash){.kind = kind};
    memcpy(h->h, kind == 160 ? sha1 : kind == 384 ? next : first, sizeof h->h);
    if (kind == 256) for (int i = 0; i < 8; i++) h->h[i] >>= 32;
}
void hash_add(Hash *h, const void *data, size_t n) {
    const u8 *p = data;
    size_t size = block_size(h->kind), have = h->n % size;
    if (!n) return;
    h->n += n;
    if (have) {
        size_t take = MIN(size - have, n);
        memcpy(h->buf + have, p, take);
        if (have + take < size) return;
        blocks(h, h->buf, 1);
        p += take; n -= take;
    }
    blocks(h, p, n / size);
    p += n - n % size;
    if (n % size) memcpy(h->buf, p, n % size);
}
int hash_end(Hash *h, u8 *out) {
    size_t size = block_size(h->kind), have = h->n % size, len_at = size - size / 8;
    int len = h->kind / 8;
    h->buf[have++] = 0x80;
    if (have > len_at) {
        memset(h->buf + have, 0, size - have);
        blocks(h, h->buf, 1);
        have = 0;
    }
    memset(h->buf + have, 0, size - have);
    store64be(h->buf + size - 8, h->n << 3);
    if (size == 128) store64be(h->buf + 112, h->n >> 61);
    blocks(h, h->buf, 1);
    for (int i = 0; i < len; i += size / 16) {
        if (size == 64) store32be(out + i, (u32)h->h[i / 4]);
        else store64be(out + i, h->h[i / 8]);
    }
    wipe(h, sizeof *h);
    return len;
}
static void hash_once(int kind, const void *p, size_t n, u8 *out) {
    Hash h;
    hash_init(&h, kind);
    hash_add(&h, p, n);
    hash_end(&h, out);
}
CLEAN_VOID(sha256, BELOW_4K, (const void *p, size_t n, u8 out[32]), (p, n, out)) { hash_once(256, p, n, out); }
CLEAN_VOID(sha512, BELOW_4K, (const void *p, size_t n, u8 out[64]), (p, n, out)) { hash_once(512, p, n, out); }

// ── HMAC and what is built on it ────────────────────────────────
typedef struct { Hash in, out; } Hmac; // both have taken the padded key

static void hmac_init(Hmac *m, int kind, const void *key, size_t kn) {
    u8 pad[128] = {0};
    size_t size = block_size(kind);
    if (kn > size) hash_once(kind, key, kn, pad);
    else if (kn) memcpy(pad, key, kn);
    for (size_t i = 0; i < size; i++) pad[i] ^= 0x36;
    hash_init(&m->in, kind);
    hash_add(&m->in, pad, size);
    for (size_t i = 0; i < size; i++) pad[i] ^= 0x36 ^ 0x5c;
    hash_init(&m->out, kind);
    hash_add(&m->out, pad, size);
    wipe(pad, sizeof pad);
}
static void hmac_end(Hmac *m, u8 *out) {
    u8 inner[64];
    hash_add(&m->out, inner, (size_t)hash_end(&m->in, inner));
    hash_end(&m->out, out);
    wipe(inner, sizeof inner);
}
CLEAN_VOID(hmac, BELOW_4K, (int kind, const void *key, size_t kn, const void *p, size_t n, u8 *out), (kind, key, kn, p, n, out)) {
    Hmac m;
    hmac_init(&m, kind, key, kn);
    hash_add(&m.in, p, n);
    hmac_end(&m, out);
}
CLEAN_VOID(hkdf_extract, BELOW_4K, (int kind, const void *salt, size_t sn, const void *ikm, size_t in, u8 *prk), (kind, salt, sn, ikm, in, prk)) {
    hmac(kind, salt, sn, ikm, in, prk);
}
CLEAN_VOID(hkdf_expand, BELOW_4K, (int kind, const u8 *prk, const void *info, size_t in, u8 *out, size_t n), (kind, prk, info, in, out, n)) {
    size_t len = (size_t)kind / 8;
    if (n > 255 * len) die("too much asked of HKDF");
    Hmac key, m;
    u8 t[64], i = 0;
    hmac_init(&key, kind, prk, len);
    while (n) {
        m = key;
        if (i++) hash_add(&m.in, t, len);
        hash_add(&m.in, info, in);
        hash_add(&m.in, &i, 1);
        hmac_end(&m, t);
        size_t take = MIN(n, len);
        memcpy(out, t, take);
        out += take; n -= take;
    }
    wipe(&key, sizeof key);
    wipe(t, sizeof t);
}
CLEAN_VOID(pbkdf2_sha256, BELOW_4K, (const char *pass, const u8 *salt, size_t sn, int rounds, u8 *out, size_t n), (pass, salt, sn, rounds, out, n)) {
    Hmac key, m;
    u8 u[32], t[32], number[4];
    hmac_init(&key, 256, pass, strlen(pass));
    for (u32 block = 1; n; block++) {
        store32be(number, block);
        m = key;
        hash_add(&m.in, salt, sn);
        hash_add(&m.in, number, 4);
        hmac_end(&m, u);
        memcpy(t, u, 32);
        for (int r = 1; r < rounds; r++) {
            m = key;
            hash_add(&m.in, u, 32);
            hmac_end(&m, u);
            for (int i = 0; i < 32; i++) t[i] ^= u[i];
        }
        size_t take = MIN(n, (size_t)32);
        memcpy(out, t, take);
        out += take; n -= take;
    }
    wipe(&key, sizeof key);
    wipe(u, sizeof u);
    wipe(t, sizeof t);
}
