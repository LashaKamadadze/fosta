// Shared inside src/crypto only: bytes and words, constant-time choices, and
// arithmetic modulo an odd number in Montgomery form.
#pragma once
#include "crypto/crypto.h"

typedef unsigned __int128 u128; // so 64-bit machines only

// Says that a value may be known from here on, though it was computed from a
// secret. Only tests/test_crypto_ct.c gives it a meaning.
#ifndef CT_PUBLIC
#define CT_PUBLIC(p, n) ((void)0)
#endif

// ── Bytes and words ─────────────────────────────────────────────
static inline UNUSED u32 load32le(const u8 *p) { return p[0] | (u32)p[1] << 8 | (u32)p[2] << 16 | (u32)p[3] << 24; }
static inline UNUSED u64 load64le(const u8 *p) { return load32le(p) | (u64)load32le(p + 4) << 32; }
static inline UNUSED u32 load32be(const u8 *p) { return (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3]; }
static inline UNUSED u64 load64be(const u8 *p) { return (u64)load32be(p) << 32 | load32be(p + 4); }
static inline UNUSED void store32le(u8 *p, u32 v) { for (int i = 0; i < 4; i++) p[i] = (u8)(v >> 8 * i); }
static inline UNUSED void store64le(u8 *p, u64 v) { for (int i = 0; i < 8; i++) p[i] = (u8)(v >> 8 * i); }
static inline UNUSED void store32be(u8 *p, u32 v) { for (int i = 0; i < 4; i++) p[i] = (u8)(v >> (24 - 8 * i)); }
static inline UNUSED void store64be(u8 *p, u64 v) { for (int i = 0; i < 8; i++) p[i] = (u8)(v >> (56 - 8 * i)); }

// ── Constant-time choices: a mask is all ones or all zeros ──────
// The empty asm keeps the compiler from seeing that a mask has two values and
// turning the arithmetic back into a branch.
static inline UNUSED u64 ct_hide(u64 x) { __asm__("" : "+r"(x)); return x; }
static inline UNUSED u64 ct_mask(u64 bit) { return ct_hide(0 - bit); }
static inline UNUSED u64 ct_is_zero(u64 x) { return ct_mask(1 ^ ((x | (0 - x)) >> 63)); }
static inline UNUSED u64 ct_same(u64 a, u64 b) { return ct_is_zero(a ^ b); }

// Overwrites the stack that the functions just called have used
static UNUSED __attribute__((noinline)) void wipe_stack(void) {
    u8 below[12288];
    wipe(below, sizeof below);
}

// ── Numbers of n words, least significant first ─────────────────
#define BIG_MAX 128 // 8192 bits
typedef struct { int n; u64 inv, m[BIG_MAX], rr[BIG_MAX]; } Mod; // inv = -1/m mod 2^64, rr = R² mod m, R = 2^(64 n)

static inline UNUSED void big_from_bytes(u64 *r, int n, const u8 *p, size_t len) { // big endian, len <= 8 n
    for (int i = 0; i < n; i++) r[i] = 0;
    for (size_t i = 0; i < len; i++) r[i / 8] |= (u64)p[len - 1 - i] << 8 * (i % 8);
}
static inline UNUSED void big_to_bytes(u8 *p, size_t len, const u64 *a) {
    for (size_t i = 0; i < len; i++) p[len - 1 - i] = (u8)(a[i / 8] >> 8 * (i % 8));
}
static inline UNUSED u64 big_is_zero(const u64 *a, int n) { // mask
    u64 x = 0;
    for (int i = 0; i < n; i++) x |= a[i];
    return ct_is_zero(x);
}
static inline UNUSED u64 big_sub(u64 *r, const u64 *a, const u64 *b, int n) { // returns the borrow
    u64 borrow = 0;
    for (int i = 0; i < n; i++) {
        u128 d = (u128)a[i] - b[i] - borrow;
        r[i] = (u64)d;
        borrow = (u64)(d >> 64) & 1;
    }
    return borrow;
}
static inline UNUSED u64 big_less(const u64 *a, const u64 *b, int n) { // mask
    u64 borrow = 0;
    for (int i = 0; i < n; i++) borrow = (u64)(((u128)a[i] - b[i] - borrow) >> 64) & 1;
    return ct_mask(borrow);
}
static inline UNUSED void big_choose(u64 *r, const u64 *a, const u64 *b, u64 mask, int n) { // mask ? a : b
    for (int i = 0; i < n; i++) r[i] = b[i] ^ ((a[i] ^ b[i]) & mask);
}

// ── Modulo m; r may be a or b everywhere ────────────────────────
// Takes m away once if high:a is not below it
static inline __attribute__((always_inline)) void mod_once(u64 *r, const u64 *a, u64 high, const u64 *m, int n) {
    u64 t[BIG_MAX];
    u64 borrow = big_sub(t, a, m, n);
    big_choose(r, a, t, ct_mask(borrow & (high ^ 1)), n);
}
static inline __attribute__((always_inline)) void mod_add(u64 *r, const u64 *a, const u64 *b, const u64 *m, int n) {
    u64 carry = 0;
    for (int i = 0; i < n; i++) {
        u128 s = (u128)a[i] + b[i] + carry;
        r[i] = (u64)s;
        carry = (u64)(s >> 64);
    }
    mod_once(r, r, carry, m, n);
}
static inline __attribute__((always_inline)) void mod_sub(u64 *r, const u64 *a, const u64 *b, const u64 *m, int n) {
    u64 back = ct_mask(big_sub(r, a, b, n)), carry = 0;
    for (int i = 0; i < n; i++) {
        u128 s = (u128)r[i] + (m[i] & back) + carry;
        r[i] = (u64)s;
        carry = (u64)(s >> 64);
    }
}
// a b / R mod m. One factor must be below m, the other only below R.
static inline __attribute__((always_inline)) void mont_mul(u64 *r, const u64 *a, const u64 *b, const u64 *m, u64 inv, int n) {
    u64 t[BIG_MAX + 1];
    for (int i = 0; i <= n; i++) t[i] = 0;
    for (int i = 0; i < n; i++) {
        u128 x = (u128)a[0] * b[i] + t[0];
        u64 q = (u64)x * inv;
        u128 y = (u128)q * m[0] + (u64)x;
#pragma GCC unroll 8
        for (int j = 1; j < n; j++) {
            x = (u128)a[j] * b[i] + t[j] + (u64)(x >> 64);
            y = (u128)q * m[j] + (u64)x + (u64)(y >> 64);
            t[j - 1] = (u64)y;
        }
        u128 s = (u128)t[n] + (u64)(x >> 64) + (u64)(y >> 64);
        t[n - 1] = (u64)s;
        t[n] = (u64)(s >> 64);
    }
    mod_once(r, t, t[n], m, n);
}
// m is public, odd and has a top word that is not zero
static inline UNUSED void mod_init(Mod *d, const u64 *m, int n) {
    d->n = n;
    for (int i = 0; i < n; i++) d->m[i] = m[i], d->rr[i] = 0;
    u64 v = m[0]; // right to 3 bits; every round doubles that
    for (int i = 0; i < 5; i++) v *= 2 - m[0] * v;
    d->inv = 0 - v;
    // From the highest power of two below m up to R 2^k, k being the odd part of 64 n,
    // then squaring in Montgomery form up to R 2^(64 n)
    int bits = 64 * n - __builtin_clzll(m[n - 1]), k = 64 * n, squares = 0;
    while (k % 2 == 0) k /= 2, squares++;
    d->rr[(bits - 1) / 64] = 1ull << (bits - 1) % 64;
    for (int i = bits - 1; i < 64 * n + k; i++) mod_add(d->rr, d->rr, d->rr, d->m, n);
    while (squares--) mont_mul(d->rr, d->rr, d->rr, d->m, d->inv, n);
}
