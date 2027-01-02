// ChaCha20-Poly1305 (RFC 8439), AES (FIPS 197) and AES-GCM (SP 800-38D).
// AES and GHASH use the processor's instructions where it has them. The code for
// all other machines is bitsliced and has no tables either.
#include "crypto/crypto_int.h"

#if defined __x86_64__ && !defined CRYPTO_PORTABLE // the tests define it
#define X86 1
#include <immintrin.h>
#endif

// ── ChaCha20: eight blocks side by side ─────────────────────────
typedef u32 Lanes __attribute__((vector_size(32)));

#define ROL(x, n) ((x) << (n) | (x) >> (32 - (n)))
#define QUARTER(a, b, c, d) \
    a += b; d = ROL(d ^ a, 16); c += d; b = ROL(b ^ c, 12); \
    a += b; d = ROL(d ^ a, 8); c += d; b = ROL(b ^ c, 7);

static void chacha_state(u32 s[16], const u8 *key, u32 counter, const u8 *nonce) {
    memcpy(s, (const u32[]){0x61707865, 0x3320646e, 0x79622d32, 0x6b206574}, 16); // "expand 32-byte k"
    for (int i = 0; i < 8; i++) s[4 + i] = load32le(key + 4 * i);
    s[12] = counter;
    for (int i = 0; i < 3; i++) s[13 + i] = load32le(nonce + 4 * i);
}
static inline __attribute__((always_inline)) void chacha_lanes(const u32 s[16], u8 out[512]) {
    Lanes x[16], first[16];
    for (int i = 0; i < 16; i++) first[i] = (Lanes){} + s[i];
    first[12] += (Lanes){0, 1, 2, 3, 4, 5, 6, 7};
    memcpy(x, first, sizeof x);
    for (int i = 0; i < 10; i++) {
        QUARTER(x[0], x[4], x[8], x[12]) QUARTER(x[1], x[5], x[9], x[13])
        QUARTER(x[2], x[6], x[10], x[14]) QUARTER(x[3], x[7], x[11], x[15])
        QUARTER(x[0], x[5], x[10], x[15]) QUARTER(x[1], x[6], x[11], x[12])
        QUARTER(x[2], x[7], x[8], x[13]) QUARTER(x[3], x[4], x[9], x[14])
    }
    for (int i = 0; i < 16; i++) x[i] += first[i];
    // Turn "word i of every block" into "block after block", eight words at a time
    for (int half = 0; half < 2; half++) {
        Lanes *r = x + 8 * half, t[8];
        for (int i = 0; i < 4; i++) {
            t[2 * i] = __builtin_shufflevector(r[2 * i], r[2 * i + 1], 0, 8, 1, 9, 4, 12, 5, 13);
            t[2 * i + 1] = __builtin_shufflevector(r[2 * i], r[2 * i + 1], 2, 10, 3, 11, 6, 14, 7, 15);
        }
        for (int i = 0; i < 8; i++) {
            int from = (i & 4) | (i >> 1 & 1);
            r[i] = i & 1 ? __builtin_shufflevector(t[from], t[from + 2], 2, 3, 10, 11, 6, 7, 14, 15)
                         : __builtin_shufflevector(t[from], t[from + 2], 0, 1, 8, 9, 4, 5, 12, 13);
        }
        for (int i = 0; i < 4; i++) {
            Lanes low = __builtin_shufflevector(r[i], r[i + 4], 0, 1, 2, 3, 8, 9, 10, 11);
            Lanes high = __builtin_shufflevector(r[i], r[i + 4], 4, 5, 6, 7, 12, 13, 14, 15);
            memcpy(out + 64 * i + 32 * half, &low, 32);
            memcpy(out + 64 * (i + 4) + 32 * half, &high, 32);
        }
    }
#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
    for (int i = 0; i < 512; i += 4) store32le(out + i, *(u32 *)(void *)(out + i));
#endif
}
static inline __attribute__((always_inline)) void chacha_any(u32 s[16], const u8 *in, u8 *out, size_t n) {
    _Alignas(32) u8 stream[512];
    while (n) {
        chacha_lanes(s, stream);
        size_t take = MIN(n, sizeof stream);
        if (take == sizeof stream) {
            for (int i = 0; i < 16; i++) {
                Lanes a, b;
                memcpy(&a, in + 32 * i, 32);
                memcpy(&b, stream + 32 * i, 32);
                a ^= b;
                memcpy(out + 32 * i, &a, 32);
            }
        } else for (size_t i = 0; i < take; i++) out[i] = in[i] ^ stream[i];
        s[12] += 8;
        in += take; out += take; n -= take;
    }
    wipe(stream, sizeof stream);
}
#ifdef X86
__attribute__((target("avx2"))) static void chacha_avx2(u32 s[16], const u8 *in, u8 *out, size_t n) { chacha_any(s, in, out, n); }
#endif
static void chacha_plain(u32 s[16], const u8 *in, u8 *out, size_t n) { chacha_any(s, in, out, n); }

CLEAN_VOID(chacha20, BELOW_4K, (const u8 key[32], u32 counter, const u8 nonce[12], const u8 *in, u8 *out, size_t n), (key, counter, nonce, in, out, n)) {
    if (n > (((u64)1 << 32) - counter) * 64) die("too much data for one ChaCha20 nonce");
    u32 s[16];
    chacha_state(s, key, counter, nonce);
#ifdef X86
    if (__builtin_cpu_supports("avx2")) chacha_avx2(s, in, out, n);
    else
#endif
        chacha_plain(s, in, out, n);
    wipe(s, sizeof s);
}

// ── Poly1305: numbers of 44, 44 and 42 bits ─────────────────────
typedef struct { u64 h[3], r[3], pad[2]; } Poly;
#define M44 0xfffffffffff
#define M42 0x3ffffffffff

static void poly_init(Poly *p, const u8 key[32]) {
    u64 a = load64le(key) & 0x0ffffffc0fffffff, b = load64le(key + 8) & 0x0ffffffc0ffffffc;
    *p = (Poly){.r = {a & M44, (a >> 44 | b << 20) & M44, b >> 24}, .pad = {load64le(key + 16), load64le(key + 24)}};
}
// Whole blocks; the last one is filled up with zeros, as the AEAD wants
static void poly_add(Poly *p, const u8 *in, size_t n) {
    u64 h0 = p->h[0], h1 = p->h[1], h2 = p->h[2];
    const u64 r0 = p->r[0], r1 = p->r[1], r2 = p->r[2], s1 = r1 * 20, s2 = r2 * 20; // 2^132 = 20 mod 2^130 - 5
    u8 last[16];
    while (n) {
        if (n < 16) {
            memset(last, 0, 16);
            memcpy(last, in, n);
            in = last; n = 16;
        }
        u64 a = load64le(in), b = load64le(in + 8);
        h0 += a & M44;
        h1 += (a >> 44 | b << 20) & M44;
        h2 += b >> 24 | (u64)1 << 40;
        u128 d0 = (u128)h0 * r0 + (u128)h1 * s2 + (u128)h2 * s1;
        u128 d1 = (u128)h0 * r1 + (u128)h1 * r0 + (u128)h2 * s2;
        u128 d2 = (u128)h0 * r2 + (u128)h1 * r1 + (u128)h2 * r0;
        d1 += (u64)(d0 >> 44);
        d2 += (u64)(d1 >> 44);
        h0 = ((u64)d0 & M44) + (u64)(d2 >> 42) * 5;
        h1 = ((u64)d1 & M44) + (h0 >> 44);
        h2 = (u64)d2 & M42;
        h0 &= M44;
        in += 16; n -= 16;
    }
    p->h[0] = h0; p->h[1] = h1; p->h[2] = h2;
    wipe(last, sizeof last);
}
static void poly_end(Poly *p, u8 tag[16]) {
    u64 h0 = p->h[0], h1 = p->h[1], h2 = p->h[2];
    for (int i = 0; i < 2; i++) {
        h1 += h0 >> 44; h0 &= M44;
        h2 += h1 >> 44; h1 &= M44;
        h0 += (h2 >> 42) * 5; h2 &= M42;
    }
    h1 += h0 >> 44; h0 &= M44;
    // h + 5 reaches 2^130 exactly when h is not below 2^130 - 5
    u64 g0 = h0 + 5, g1 = h1 + (g0 >> 44), g2 = h2 + (g1 >> 44), over = ct_mask(g2 >> 42 & 1);
    h0 ^= (h0 ^ (g0 & M44)) & over;
    h1 ^= (h1 ^ (g1 & M44)) & over;
    h2 ^= (h2 ^ (g2 & M42)) & over;
    u128 t = (u128)(h0 | h1 << 44) + p->pad[0];
    store64le(tag, (u64)t);
    store64le(tag + 8, (h1 >> 20 | h2 << 24) + p->pad[1] + (u64)(t >> 64));
    wipe(p, sizeof *p);
}

static void chapoly_tag(const u8 key[32], const u8 nonce[12], const void *aad, size_t an, const u8 *ct, size_t n, u8 tag[16]) {
    u8 first[64] = {0}, sizes[16];
    Poly p;
    chacha20(key, 0, nonce, first, first, sizeof first);
    poly_init(&p, first);
    poly_add(&p, aad, an);
    poly_add(&p, ct, n);
    store64le(sizes, an);
    store64le(sizes + 8, n);
    poly_add(&p, sizes, 16);
    poly_end(&p, tag);
    wipe(first, sizeof first);
}
CLEAN_VOID(chapoly_seal, BELOW_4K, (const u8 key[32], const u8 nonce[12], const void *aad, size_t an, const u8 *in, size_t n, u8 *out, u8 tag[16]), (key, nonce, aad, an, in, n, out, tag)) {
    chacha20(key, 1, nonce, in, out, n);
    chapoly_tag(key, nonce, aad, an, out, n, tag);
}
CLEAN(bool, chapoly_open, BELOW_4K, (const u8 key[32], const u8 nonce[12], const void *aad, size_t an, const u8 *in, size_t n, const u8 tag[16], u8 *out), (key, nonce, aad, an, in, n, tag, out)) {
    u8 want[16];
    if (n > ((u64)1 << 32) * 64 - 64) return false;
    chapoly_tag(key, nonce, aad, an, in, n, want);
    bool ok = ct_equal(want, tag, 16);
    wipe(want, sizeof want);
    if (ok) chacha20(key, 1, nonce, in, out, n);
    return ok;
}

// ── AES, bitsliced: eight blocks at once ────────────────────────
// Bit i of byte j of plane p is bit p of byte j of block i. So ShiftRows and
// MixColumns move whole bytes of a plane, and SubBytes is logic between planes.
typedef u8 Plane __attribute__((vector_size(16)));
typedef u64 Plane64 __attribute__((vector_size(16)));

static inline void swap_bits(Plane *a, Plane *b, int shift, u64 mask) {
    Plane64 x = (Plane64)*a, y = (Plane64)*b, t = ((x >> shift) ^ y) & mask;
    *a = (Plane)(x ^ t << shift);
    *b = (Plane)(y ^ t);
}
static void transpose(Plane s[8]) { // its own inverse
    for (int i = 0; i < 8; i += 2) swap_bits(&s[i], &s[i + 1], 1, 0x5555555555555555);
    for (int i = 0; i < 8; i++) if (!(i & 2)) swap_bits(&s[i], &s[i + 2], 2, 0x3333333333333333);
    for (int i = 0; i < 4; i++) swap_bits(&s[i], &s[i + 4], 4, 0x0f0f0f0f0f0f0f0f);
}

// The inverse in GF(2^8) is worked out in a tower of fields, where it takes few
// steps: GF(4) = {1, w}, w² = w + 1; GF(16) = {1, x} over it, x² = x + w;
// GF(256) = {1, y} over that, y² = y + N, N = w x. Planes hold the coordinates.
typedef struct { Plane a, b; } F4;   // a + b w
typedef struct { F4 a, b; } F16;     // a + b x
static inline F4 f4_add(F4 p, F4 q) { return (F4){p.a ^ q.a, p.b ^ q.b}; }
static inline F4 f4_mul(F4 p, F4 q) {
    Plane l = p.a & q.a, h = p.b & q.b, m = (p.a ^ p.b) & (q.a ^ q.b);
    return (F4){l ^ h, m ^ l};
}
static inline F4 f4_square(F4 p) { return (F4){p.a ^ p.b, p.b}; } // the inverse too
static inline F4 f4_times_w(F4 p) { return (F4){p.b, p.a ^ p.b}; }
static inline F16 f16_add(F16 p, F16 q) { return (F16){f4_add(p.a, q.a), f4_add(p.b, q.b)}; }
static inline F16 f16_mul(F16 p, F16 q) {
    F4 l = f4_mul(p.a, q.a), h = f4_mul(p.b, q.b), m = f4_mul(f4_add(p.a, p.b), f4_add(q.a, q.b));
    return (F16){f4_add(l, f4_times_w(h)), f4_add(m, l)};
}
static inline F16 f16_square_times_n(F16 p) { // p² = (a² + w b²) + b² x, then times w x
    F4 h = f4_square(p.b), l = f4_add(f4_square(p.a), f4_times_w(h));
    F4 lw = f4_times_w(l), hw = f4_times_w(h);
    return (F16){f4_times_w(hw), f4_add(lw, hw)};
}
static inline F16 f16_invert(F16 p) {
    F4 norm = f4_add(f4_mul(p.a, f4_add(p.a, p.b)), f4_times_w(f4_square(p.b))), d = f4_square(norm);
    return (F16){f4_mul(f4_add(p.a, p.b), d), f4_mul(p.b, d)};
}
static inline void invert_bytes(Plane t[8]) {
    F16 a = {{t[0], t[1]}, {t[2], t[3]}}, b = {{t[4], t[5]}, {t[6], t[7]}}, sum = f16_add(a, b);
    F16 d = f16_invert(f16_add(f16_mul(a, sum), f16_square_times_n(b)));
    a = f16_mul(sum, d);
    b = f16_mul(b, d);
    memcpy(t, (Plane[]){a.a.a, a.a.b, a.b.a, a.b.b, b.a.a, b.a.b, b.b.a, b.b.b}, 8 * sizeof *t);
}
// Row i of a matrix says which input planes add up to output plane i
static inline __attribute__((always_inline)) void linear(Plane s[8], const u8 rows[8], u8 flip) {
    Plane t[8];
#pragma GCC unroll 8
    for (int i = 0; i < 8; i++) {
        Plane x = {};
#pragma GCC unroll 8
        for (int j = 0; j < 8; j++) if (rows[i] >> j & 1) x ^= s[j];
        t[i] = flip >> i & 1 ? ~x : x;
    }
    memcpy(s, t, sizeof t);
}
// Between AES's own field and the tower (the roots with the fewest additions), with
// the affine step of the S-box already multiplied in
static const u8 INTO_TOWER[8] = {0x05, 0xc2, 0x24, 0xca, 0xa2, 0x72, 0x7e, 0xa0};
static const u8 OUT_AFFINE[8] = {0x35, 0x07, 0x03, 0x75, 0x39, 0x3c, 0xd0, 0x54};
static const u8 UNAFFINE_INTO[8] = {0x36, 0x32, 0x06, 0x17, 0x8f, 0xbe, 0x09, 0xc6};
static const u8 OUT_OF_TOWER[8] = {0x6b, 0x90, 0x6a, 0x0a, 0xa2, 0x6e, 0x7c, 0xee};
#define UNAFFINE_FLIP 0x44
static void sub_bytes(Plane s[8]) {
    linear(s, INTO_TOWER, 0);
    invert_bytes(s);
    linear(s, OUT_AFFINE, 0x63);
}
static void sub_bytes_back(Plane s[8]) {
    linear(s, UNAFFINE_INTO, UNAFFINE_FLIP);
    invert_bytes(s);
    linear(s, OUT_OF_TOWER, 0);
}

#define MOVE(v, ...) __builtin_shufflevector(v, v, __VA_ARGS__)
static void shift_rows(Plane s[8]) {
    for (int i = 0; i < 8; i++) s[i] = MOVE(s[i], 0, 5, 10, 15, 4, 9, 14, 3, 8, 13, 2, 7, 12, 1, 6, 11);
}
static void shift_rows_back(Plane s[8]) {
    for (int i = 0; i < 8; i++) s[i] = MOVE(s[i], 0, 13, 10, 7, 4, 1, 14, 11, 8, 5, 2, 15, 12, 9, 6, 3);
}
static void times_two(Plane s[8]) { // x^8 = x^4 + x^3 + x + 1
    Plane top = s[7];
    for (int i = 7; i > 0; i--) s[i] = s[i - 1];
    s[0] = top; s[1] ^= top; s[3] ^= top; s[4] ^= top;
}
static void mix_columns(Plane s[8]) { // 2a + 3b + c + d = 2(a + b) + b + (c + d)
    Plane twice[8], rest[8];
    for (int i = 0; i < 8; i++) {
        Plane next = MOVE(s[i], 1, 2, 3, 0, 5, 6, 7, 4, 9, 10, 11, 8, 13, 14, 15, 12), pair = s[i] ^ next;
        twice[i] = pair;
        rest[i] = next ^ MOVE(pair, 2, 3, 0, 1, 6, 7, 4, 5, 10, 11, 8, 9, 14, 15, 12, 13);
    }
    times_two(twice);
    for (int i = 0; i < 8; i++) s[i] = twice[i] ^ rest[i];
}
static void mix_columns_back(Plane s[8]) { // the matrix is mix_columns after adding 4 (a + c) to a and c, 4 (b + d) to b and d
    Plane t[8];
    for (int i = 0; i < 8; i++) t[i] = s[i] ^ MOVE(s[i], 2, 3, 0, 1, 6, 7, 4, 5, 10, 11, 8, 9, 14, 15, 12, 13);
    times_two(t);
    times_two(t);
    for (int i = 0; i < 8; i++) s[i] ^= t[i];
    mix_columns(s);
}

static void slice_keys(const Aes *a, Plane keys[15][8]) { // the same key byte for all eight blocks
    for (int r = 0; r <= a->rounds; r++) {
        Plane k;
        memcpy(&k, a->rk + 4 * r, 16);
        for (int p = 0; p < 8; p++) keys[r][p] = -((k >> p) & 1);
    }
}
static inline void add_key(Plane s[8], const Plane k[8]) { for (int i = 0; i < 8; i++) s[i] ^= k[i]; }
static void sliced_encrypt(const Aes *a, const Plane keys[15][8], Plane s[8]) {
    transpose(s);
    add_key(s, keys[0]);
    for (int r = 1; r <= a->rounds; r++) {
        sub_bytes(s);
        shift_rows(s);
        if (r < a->rounds) mix_columns(s);
        add_key(s, keys[r]);
    }
    transpose(s);
}
static void sliced_decrypt(const Aes *a, const Plane keys[15][8], Plane s[8]) {
    transpose(s);
    for (int r = a->rounds; r; r--) {
        add_key(s, keys[r]);
        if (r < a->rounds) mix_columns_back(s);
        shift_rows_back(s);
        sub_bytes_back(s);
    }
    add_key(s, keys[0]);
    transpose(s);
}
static void sliced_ctr(const Aes *a, u8 block[16], const u8 *in, u8 *out, size_t n) {
    Plane keys[15][8], s[8];
    u32 counter = load32be(block + 12);
    slice_keys(a, keys);
    while (n) {
        for (int i = 0; i < 8; i++) {
            store32be(block + 12, counter++);
            memcpy(&s[i], block, 16);
        }
        sliced_encrypt(a, keys, s);
        size_t take = MIN(n, sizeof s);
        const u8 *stream = (const u8 *)s;
        for (size_t i = 0; i < take; i++) out[i] = in[i] ^ stream[i];
        in += take; out += take; n -= take;
    }
    wipe(keys, sizeof keys);
    wipe(s, sizeof s);
}

// ── AES with the processor's instructions ───────────────────────
#ifdef X86
#define AESNI __attribute__((target("aes,pclmul,ssse3")))
static bool has_aesni(void) {
    return __builtin_cpu_supports("aes") && __builtin_cpu_supports("pclmul") && __builtin_cpu_supports("ssse3");
}
static inline __m128i round_key(const Aes *a, int r) { return _mm_loadu_si128((const __m128i *)(const void *)(a->rk + 4 * r)); }
AESNI static void ni_block(const Aes *a, const u8 *in, u8 *out) {
    __m128i x = _mm_xor_si128(_mm_loadu_si128((const __m128i *)(const void *)in), round_key(a, 0));
    for (int r = 1; r < a->rounds; r++) x = _mm_aesenc_si128(x, round_key(a, r));
    _mm_storeu_si128((__m128i *)(void *)out, _mm_aesenclast_si128(x, round_key(a, a->rounds)));
}
AESNI static void ni_block_dec(const Aes *a, const u8 *in, u8 *out) {
    __m128i x = _mm_xor_si128(_mm_loadu_si128((const __m128i *)(const void *)in), round_key(a, a->rounds));
    for (int r = a->rounds - 1; r; r--) x = _mm_aesdec_si128(x, _mm_aesimc_si128(round_key(a, r)));
    _mm_storeu_si128((__m128i *)(void *)out, _mm_aesdeclast_si128(x, round_key(a, 0)));
}
AESNI static void ni_ctr(const Aes *a, u8 block[16], const u8 *in, u8 *out, size_t n) {
    __m128i base = _mm_loadu_si128((const __m128i *)(const void *)block), x[8];
    u32 counter = load32be(block + 12);
    while (n) {
        for (int i = 0; i < 8; i++) {
            __m128i low = _mm_slli_si128(_mm_cvtsi32_si128((int)__builtin_bswap32(counter++)), 12);
            x[i] = _mm_xor_si128(_mm_or_si128(_mm_srli_si128(_mm_slli_si128(base, 4), 4), low), round_key(a, 0));
        }
        for (int r = 1; r < a->rounds; r++) {
            __m128i k = round_key(a, r);
#pragma GCC unroll 8
            for (int i = 0; i < 8; i++) x[i] = _mm_aesenc_si128(x[i], k);
        }
        __m128i k = round_key(a, a->rounds);
        for (int i = 0; i < 8; i++) x[i] = _mm_aesenclast_si128(x[i], k);
        size_t take = MIN(n, sizeof x);
        if (take == sizeof x) {
            for (int i = 0; i < 8; i++)
                _mm_storeu_si128((__m128i *)(void *)(out + 16 * i),
                                 _mm_xor_si128(_mm_loadu_si128((const __m128i *)(const void *)(in + 16 * i)), x[i]));
        } else {
            const u8 *stream = (const u8 *)x;
            for (size_t i = 0; i < take; i++) out[i] = in[i] ^ stream[i];
        }
        in += take; out += take; n -= take;
    }
    wipe(x, sizeof x);
}
#endif

// ── AES: keys and single blocks ─────────────────────────────────
static u32 sub_word(u32 w) {
    Plane s[8] = {};
    memcpy(&s[0], &w, 4);
    transpose(s);
    sub_bytes(s);
    transpose(s);
    memcpy(&w, &s[0], 4);
    return w;
}
CLEAN_VOID(aes_init, BELOW_4K, (Aes *a, const u8 *key, int bits), (a, key, bits)) {
    if (bits != 128 && bits != 192 && bits != 256) die("no AES with %d bits", bits);
    int nk = bits / 32;
    a->rounds = nk + 6;
    memcpy(a->rk, key, (size_t)nk * 4); // rk holds the bytes of the round keys in order
    u8 rcon = 1;
    for (int i = nk; i < 4 * (a->rounds + 1); i++) {
        u32 t = a->rk[i - 1];
        if (i % nk == 0) {
            u8 b[4];
            memcpy(b, &t, 4);
            memcpy(&t, (u8[]){b[1], b[2], b[3], b[0]}, 4);
            t = sub_word(t);
            memcpy(b, &t, 4);
            b[0] ^= rcon;
            memcpy(&t, b, 4);
            rcon = (u8)(rcon << 1 ^ (rcon >> 7) * 0x1b);
        } else if (nk == 8 && i % 8 == 4) t = sub_word(t);
        a->rk[i] = a->rk[i - nk] ^ t;
    }
}
__attribute__((noinline)) static void sliced_aes_block(const Aes *a, const u8 in[16], u8 out[16]) {
    Plane keys[15][8], s[8] = {};
    slice_keys(a, keys);
    memcpy(&s[0], in, 16);
    sliced_encrypt(a, keys, s);
    memcpy(out, &s[0], 16);
    wipe(keys, sizeof keys);
    wipe(s, sizeof s);
}
void aes_block(const Aes *a, const u8 in[16], u8 out[16]) {
#ifdef X86
    if (has_aesni()) { ni_block(a, in, out); regs_wipe(); return; } // nothing of it is on the stack
#endif
    sliced_aes_block(a, in, out);
    wipe_below(BELOW_4K);
}
__attribute__((noinline)) static void sliced_aes_block_dec(const Aes *a, const u8 in[16], u8 out[16]) {
    Plane keys[15][8], s[8] = {};
    slice_keys(a, keys);
    memcpy(&s[0], in, 16);
    sliced_decrypt(a, keys, s);
    memcpy(out, &s[0], 16);
    wipe(keys, sizeof keys);
    wipe(s, sizeof s);
}
void aes_block_dec(const Aes *a, const u8 in[16], u8 out[16]) {
#ifdef X86
    if (has_aesni()) { ni_block_dec(a, in, out); regs_wipe(); return; } // nothing of it is on the stack
#endif
    sliced_aes_block_dec(a, in, out);
    wipe_below(BELOW_4K);
}

// ── GHASH ───────────────────────────────────────────────────────
// GCM numbers the bits of a block backwards. Read as a big-endian number, the
// product of two blocks comes out one bit too low; the key is doubled once to make
// up for it. What is then left is to fold the lower half away, 64 bits at a time.
typedef struct { u64 hi, lo; } G;
typedef struct { G key[8], sum; } Ghash; // key[i] is the (i+1)th power, doubled
#define FOLD 0xc200000000000000

static u64 mul_low(u64 a, u64 b) { // the lower half of a product without carries
    // Integer products of numbers with three zeros after each bit: carries stay in the gaps
    const u64 m = 0x1111111111111111;
    u64 x[4], y[4], r = 0;
    for (int i = 0; i < 4; i++) x[i] = a & m << i, y[i] = b & m << i;
    for (int i = 0; i < 4; i++)
        r |= ((x[0] * y[i]) ^ (x[1] * y[(i + 3) & 3]) ^ (x[2] * y[(i + 2) & 3]) ^ (x[3] * y[(i + 1) & 3])) & m << i;
    return r;
}
static u64 reverse(u64 x) {
    x = (x >> 1 & 0x5555555555555555) | (x & 0x5555555555555555) << 1;
    x = (x >> 2 & 0x3333333333333333) | (x & 0x3333333333333333) << 2;
    x = (x >> 4 & 0x0f0f0f0f0f0f0f0f) | (x & 0x0f0f0f0f0f0f0f0f) << 4;
    return __builtin_bswap64(x);
}
static G clmul(u64 a, u64 b) { return (G){reverse(mul_low(reverse(a), reverse(b))) >> 1, mul_low(a, b)}; }
static G g_mul(G a, G b) {
    G h = clmul(a.hi, b.hi), l = clmul(a.lo, b.lo), m = clmul(a.hi ^ a.lo, b.hi ^ b.lo);
    m.hi ^= h.hi ^ l.hi;
    m.lo ^= h.lo ^ l.lo;
    u64 r3 = h.hi, r2 = h.lo ^ m.hi, r1 = l.hi ^ m.lo, r0 = l.lo;
    r1 ^= r0 << 63 ^ r0 << 62 ^ r0 << 57;
    r2 ^= r0 ^ r0 >> 1 ^ r0 >> 2 ^ r0 >> 7;
    r2 ^= r1 << 63 ^ r1 << 62 ^ r1 << 57;
    r3 ^= r1 ^ r1 >> 1 ^ r1 >> 2 ^ r1 >> 7;
    return (G){r3, r2};
}
static void ghash_init(Ghash *g, const Aes *a) {
    u8 h[16] = {0};
    aes_block(a, h, h);
    G k = {load64be(h), load64be(h + 8)};
    u64 over = ct_mask(k.hi >> 63);
    k = (G){(k.hi << 1 | k.lo >> 63) ^ (over & FOLD), k.lo << 1 ^ (over & 1)};
    g->key[0] = k;
    g->sum = (G){0, 0};
    for (int i = 1; i < 8; i++) g->key[i] = g_mul(g->key[i - 1], k);
    wipe(h, sizeof h);
}
#ifdef X86
AESNI static void ni_ghash(Ghash *g, const u8 *in, size_t blocks) {
    const __m128i flip = _mm_set_epi8(0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15), fold = _mm_set_epi64x(0, (i64)FOLD);
    __m128i sum = _mm_set_epi64x((i64)g->sum.hi, (i64)g->sum.lo), key[8];
    for (int i = 0; i < 8; i++) key[i] = _mm_set_epi64x((i64)g->key[i].hi, (i64)g->key[i].lo);
    while (blocks) {
        int batch = (int)MIN(blocks, (size_t)8);
        __m128i h = _mm_setzero_si128(), l = h, m = h;
        for (int i = 0; i < batch; i++) {
            __m128i x = _mm_shuffle_epi8(_mm_loadu_si128((const __m128i *)(const void *)(in + 16 * i)), flip), k = key[batch - 1 - i];
            if (!i) x = _mm_xor_si128(x, sum);
            h = _mm_xor_si128(h, _mm_clmulepi64_si128(x, k, 0x11));
            l = _mm_xor_si128(l, _mm_clmulepi64_si128(x, k, 0x00));
            m = _mm_xor_si128(m, _mm_xor_si128(_mm_clmulepi64_si128(x, k, 0x01), _mm_clmulepi64_si128(x, k, 0x10)));
        }
        l = _mm_xor_si128(l, _mm_slli_si128(m, 8));
        h = _mm_xor_si128(h, _mm_srli_si128(m, 8));
        for (int i = 0; i < 2; i++) l = _mm_xor_si128(_mm_shuffle_epi32(l, 0x4e), _mm_clmulepi64_si128(l, fold, 0x00));
        sum = _mm_xor_si128(h, l);
        in += 16 * batch; blocks -= (size_t)batch;
    }
    g->sum = (G){(u64)_mm_cvtsi128_si64(_mm_srli_si128(sum, 8)), (u64)_mm_cvtsi128_si64(sum)};
}
#endif
static void ghash_blocks(Ghash *g, const u8 *in, size_t blocks) {
#ifdef X86
    if (has_aesni()) { ni_ghash(g, in, blocks); return; }
#endif
    for (; blocks; blocks--, in += 16)
        g->sum = g_mul((G){g->sum.hi ^ load64be(in), g->sum.lo ^ load64be(in + 8)}, g->key[0]);
}
static void ghash_add(Ghash *g, const u8 *in, size_t n) { // filled up with zeros to whole blocks
    ghash_blocks(g, in, n / 16);
    if (n % 16) {
        u8 last[16] = {0};
        memcpy(last, in + n / 16 * 16, n % 16);
        ghash_blocks(g, last, 1);
        wipe(last, sizeof last);
    }
}

// ── AES-GCM ─────────────────────────────────────────────────────
#define GCM_MAX (((u64)1 << 36) - 32)

static void gcm_ctr(const Aes *a, const u8 iv[12], u32 counter, const u8 *in, u8 *out, size_t n) {
    u8 block[16];
    memcpy(block, iv, 12);
    store32be(block + 12, counter);
#ifdef X86
    if (has_aesni()) { ni_ctr(a, block, in, out, n); return; }
#endif
    sliced_ctr(a, block, in, out, n);
}
static void gcm_tag(const Aes *a, const u8 iv[12], const void *aad, size_t an, const u8 *ct, size_t n, u8 tag[16]) {
    Ghash g;
    u8 end[16];
    ghash_init(&g, a);
    ghash_add(&g, aad, an);
    ghash_add(&g, ct, n);
    store64be(end, (u64)an * 8);
    store64be(end + 8, (u64)n * 8);
    ghash_blocks(&g, end, 1);
    store64be(end, g.sum.hi);
    store64be(end + 8, g.sum.lo);
    gcm_ctr(a, iv, 1, end, tag, 16);
    wipe(&g, sizeof g);
    wipe(end, sizeof end);
}
CLEAN_VOID(aes_gcm_seal, BELOW_4K, (const Aes *a, const u8 iv[12], const void *aad, size_t an, const u8 *in, size_t n, u8 *out, u8 tag[16]), (a, iv, aad, an, in, n, out, tag)) {
    if (n > GCM_MAX) die("too much data for one AES-GCM nonce");
    gcm_ctr(a, iv, 2, in, out, n);
    gcm_tag(a, iv, aad, an, out, n, tag);
}
CLEAN(bool, aes_gcm_open, BELOW_4K, (const Aes *a, const u8 iv[12], const void *aad, size_t an, const u8 *in, size_t n, const u8 tag[16], u8 *out), (a, iv, aad, an, in, n, tag, out)) {
    u8 want[16];
    if (n > GCM_MAX) return false;
    gcm_tag(a, iv, aad, an, in, n, want);
    bool ok = ct_equal(want, tag, 16);
    wipe(want, sizeof want);
    if (ok) gcm_ctr(a, iv, 2, in, out, n);
    return ok;
}
