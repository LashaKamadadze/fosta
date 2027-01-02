// X25519 (RFC 7748), Ed25519 (RFC 8032), and ECDH and ECDSA on P-256 and P-384
// (FIPS 186-5, SP 800-186, nonces from RFC 6979)
#include "crypto/crypto_int.h"

// ── Numbers modulo 2^255 - 19, in five limbs of 51 bits ─────────
// What fe_mul, fe_square and fe_sub return has limbs below 2^51 + 2^13. They take
// limbs up to 2^54 (what fe_sub takes away: up to 8 p, 2^54 - 152), so results may be added up to three times without a carry.
typedef struct { u64 v[5]; } Fe;
#define M51 0x7ffffffffffff

static Fe fe_carry(Fe a) {
    u64 c = 0;
    for (int i = 0; i < 5; i++) {
        a.v[i] += c;
        c = a.v[i] >> 51;
        a.v[i] &= M51;
    }
    a.v[0] += 19 * c;
    return a;
}
static inline Fe fe_wide(u128 r0, u128 r1, u128 r2, u128 r3, u128 r4) {
    Fe r;
    r1 += (u64)(r0 >> 51); r2 += (u64)(r1 >> 51); r3 += (u64)(r2 >> 51); r4 += (u64)(r3 >> 51);
    u64 v0 = ((u64)r0 & M51) + 19 * (u64)(r4 >> 51);
    r.v[0] = v0 & M51;
    r.v[1] = ((u64)r1 & M51) + (v0 >> 51);
    r.v[2] = (u64)r2 & M51;
    r.v[3] = (u64)r3 & M51;
    r.v[4] = (u64)r4 & M51;
    return r;
}
static Fe fe_mul(Fe x, Fe y) {
    const u64 *a = x.v, *b = y.v, b1 = 19 * b[1], b2 = 19 * b[2], b3 = 19 * b[3], b4 = 19 * b[4];
    return fe_wide((u128)a[0] * b[0] + (u128)a[1] * b4 + (u128)a[2] * b3 + (u128)a[3] * b2 + (u128)a[4] * b1,
                   (u128)a[0] * b[1] + (u128)a[1] * b[0] + (u128)a[2] * b4 + (u128)a[3] * b3 + (u128)a[4] * b2,
                   (u128)a[0] * b[2] + (u128)a[1] * b[1] + (u128)a[2] * b[0] + (u128)a[3] * b4 + (u128)a[4] * b3,
                   (u128)a[0] * b[3] + (u128)a[1] * b[2] + (u128)a[2] * b[1] + (u128)a[3] * b[0] + (u128)a[4] * b4,
                   (u128)a[0] * b[4] + (u128)a[1] * b[3] + (u128)a[2] * b[2] + (u128)a[3] * b[1] + (u128)a[4] * b[0]);
}
static Fe fe_square(Fe x) {
    const u64 *a = x.v, d0 = 2 * a[0], d1 = 2 * a[1], d2 = 2 * a[2], a3 = 19 * a[3], a4 = 19 * a[4];
    return fe_wide((u128)a[0] * a[0] + (u128)d1 * a4 + (u128)d2 * a3,
                   (u128)d0 * a[1] + (u128)d2 * a4 + (u128)a[3] * a3,
                   (u128)d0 * a[2] + (u128)a[1] * a[1] + (u128)(2 * a[3]) * a4,
                   (u128)d0 * a[3] + (u128)d1 * a[2] + (u128)a[4] * a4,
                   (u128)d0 * a[4] + (u128)d1 * a[3] + (u128)a[2] * a[2]);
}
static inline Fe fe_add(Fe a, Fe b) {
    for (int i = 0; i < 5; i++) a.v[i] += b.v[i];
    return a;
}
static inline Fe fe_sub(Fe a, Fe b) { // 8 p on top keeps every limb positive
    for (int i = 0; i < 5; i++) a.v[i] += 8 * (i ? M51 : M51 - 18) - b.v[i];
    return fe_carry(a);
}
static inline void fe_swap(Fe *a, Fe *b, u64 mask) {
    for (int i = 0; i < 5; i++) {
        u64 t = (a->v[i] ^ b->v[i]) & mask;
        a->v[i] ^= t; b->v[i] ^= t;
    }
}
static Fe fe_load(const u8 p[32]) { // the top bit is not looked at
    u64 a = load64le(p), b = load64le(p + 8), c = load64le(p + 16), d = load64le(p + 24);
    return (Fe){{a & M51, (a >> 51 | b << 13) & M51, (b >> 38 | c << 26) & M51, (c >> 25 | d << 39) & M51, d >> 12 & M51}};
}
static void fe_store(u8 p[32], Fe a) { // the one form below 2^255 - 19
    a = fe_carry(fe_carry(a));
    u64 q = (a.v[0] + 19) >> 51; // 1 if a + 19 reaches 2^255
    for (int i = 1; i < 5; i++) q = (a.v[i] + q) >> 51;
    a.v[0] += 19 * q;
    a = fe_carry(a); // carries 19 q back in; it is taken out by the subtraction
    a.v[0] -= 19 * q;
    store64le(p, a.v[0] | a.v[1] << 51);
    store64le(p + 8, a.v[1] >> 13 | a.v[2] << 38);
    store64le(p + 16, a.v[2] >> 26 | a.v[3] << 25);
    store64le(p + 24, a.v[3] >> 39 | a.v[4] << 12);
}
static Fe fe_squares(Fe a, int n) {
    while (n--) a = fe_square(a);
    return a;
}
// a^(2^250 - 1), and a^11 on the side: the start of both powers below
static Fe fe_power(Fe a, Fe *a11) {
    Fe a2 = fe_square(a), a9 = fe_mul(fe_squares(a2, 2), a);
    *a11 = fe_mul(a9, a2);
    Fe e5 = fe_mul(fe_square(*a11), a9), e10 = fe_mul(fe_squares(e5, 5), e5), e20 = fe_mul(fe_squares(e10, 10), e10);
    Fe e40 = fe_mul(fe_squares(e20, 20), e20), e50 = fe_mul(fe_squares(e40, 10), e10);
    Fe e100 = fe_mul(fe_squares(e50, 50), e50), e200 = fe_mul(fe_squares(e100, 100), e100);
    return fe_mul(fe_squares(e200, 50), e50);
}
static Fe fe_invert(Fe a) { // a^(p - 2), so 0 gives 0
    Fe a11, e = fe_power(a, &a11);
    return fe_mul(fe_squares(e, 5), a11);
}

// ── X25519 ──────────────────────────────────────────────────────
CLEAN_VOID(x25519, BELOW_16K, (u8 out[32], const u8 scalar[32], const u8 point[32]), (out, scalar, point)) {
    u8 k[32];
    memcpy(k, scalar, 32);
    k[0] &= 248;
    k[31] = (k[31] & 127) | 64;
    Fe x1 = fe_load(point), x2 = {{1}}, z2 = {}, x3 = x1, z3 = {{1}};
    u64 swapped = 0;
    for (int i = 254; i >= 0; i--) {
        u64 bit = k[i / 8] >> i % 8 & 1, mask = ct_mask(bit ^ swapped);
        swapped = bit;
        fe_swap(&x2, &x3, mask);
        fe_swap(&z2, &z3, mask);
        Fe a = fe_add(x2, z2), b = fe_sub(x2, z2), aa = fe_square(a), bb = fe_square(b), e = fe_sub(aa, bb);
        Fe da = fe_mul(fe_sub(x3, z3), a), cb = fe_mul(fe_add(x3, z3), b);
        x3 = fe_square(fe_add(da, cb));
        z3 = fe_mul(x1, fe_square(fe_sub(da, cb)));
        x2 = fe_mul(aa, bb);
        z2 = fe_mul(e, fe_add(aa, fe_mul(e, (Fe){{121665}})));
    }
    fe_swap(&x2, &x3, ct_mask(swapped));
    fe_swap(&z2, &z3, ct_mask(swapped));
    fe_store(out, fe_mul(x2, fe_invert(z2)));
    wipe(k, sizeof k);
}
void x25519_base(u8 out[32], const u8 scalar[32]) { x25519(out, scalar, (const u8[32]){9}); }
CLEAN(bool, x25519_shared, BELOW_16K, (u8 out[32], const u8 scalar[32], const u8 point[32]), (out, scalar, point)) {
    x25519(out, scalar, point);
    return !ct_equal(out, (const u8[32]){0}, 32);
}

// ── Ed25519: points as X/Z, Y/Z, T = XY/Z ───────────────────────
// -x² + y² = 1 + d x² y². The addition holds for all points, equal, opposite
// and neutral ones too, because -1 is a square and d is not.
typedef struct { Fe x, y, z, t; } Ed;
static const Fe ED_D = {{0x34dca135978a3, 0x1a8283b156ebd, 0x5e7a26001c029, 0x739c663a03cbb, 0x52036cee2b6ff}};
static const Fe ED_2D = {{0x69b9426b2f159, 0x35050762add7a, 0x3cf44c0038052, 0x6738cc7407977, 0x2406d9dc56dff}};
static const Fe ROOT_OF_MINUS_1 = {{0x61b274a0ea0b0, 0x0d5a5fc8f189d, 0x7ef5e9cbd0c60, 0x78595a6804c9e, 0x2b8324804fc1d}};
static const Ed ED_BASE = {{{0x62d608f25d51a, 0x412a4b4f6592a, 0x75b7171a4b31d, 0x1ff60527118fe, 0x216936d3cd6e5}},
                           {{0x6666666666658, 0x4cccccccccccc, 0x1999999999999, 0x3333333333333, 0x6666666666666}},
                           {{1}},
                           {{0x68ab3a5b7dda3, 0x00eea2a5eadbb, 0x2af8df483c27e, 0x332b375274732, 0x67875f0fd78b7}}};
static const u8 ED_ORDER[32] = {0x10, [16] = 0x14, 0xde, 0xf9, 0xde, 0xa2, 0xf7, 0x9c, 0xd6, 0x58, 0x12, 0x63, 0x1a, 0x5c, 0xf5, 0xd3, 0xed};

static Ed ed_finish(Fe e, Fe f, Fe g, Fe h) { return (Ed){fe_mul(e, f), fe_mul(g, h), fe_mul(f, g), fe_mul(e, h)}; }
static Ed ed_add(const Ed *p, const Ed *q) {
    Fe a = fe_mul(fe_sub(p->y, p->x), fe_sub(q->y, q->x)), b = fe_mul(fe_add(p->y, p->x), fe_add(q->y, q->x));
    Fe c = fe_mul(fe_mul(p->t, q->t), ED_2D), zz = fe_mul(p->z, q->z), d = fe_add(zz, zz);
    return ed_finish(fe_sub(b, a), fe_sub(d, c), fe_add(d, c), fe_add(b, a));
}
static Ed ed_double(const Ed *p) {
    Fe a = fe_square(p->x), b = fe_square(p->y), zz = fe_square(p->z), sum = fe_add(a, b);
    Fe e = fe_sub(fe_square(fe_add(p->x, p->y)), sum), g = fe_sub(b, a), f = fe_sub(g, fe_add(zz, zz));
    return ed_finish(e, f, g, fe_sub((Fe){}, sum));
}
// Not inlined, so that its tables lie below whoever wipes (CLEAN)
__attribute__((noinline)) static Ed ed_mul(const u64 k[4], const Ed *p) {
    Ed table[16] = {{{}, {{1}}, {{1}}, {}}}, r = table[0];
    for (int i = 1; i < 16; i++) table[i] = ed_add(&table[i - 1], p);
    for (int i = 63; i >= 0; i--) {
        if (i < 63) for (int j = 0; j < 4; j++) r = ed_double(&r);
        Ed pick = {};
        for (u64 j = 0; j < 16; j++) {
            u64 mask = ct_same(j, k[i / 16] >> 4 * (i % 16) & 15);
            for (int l = 0; l < 20; l++) ((u64 *)&pick)[l] |= ((const u64 *)&table[j])[l] & mask;
        }
        r = ed_add(&r, &pick);
    }
    return r;
}
static void ed_store(u8 out[32], const Ed *p) {
    Fe i = fe_invert(p->z);
    u8 x[32];
    fe_store(x, fe_mul(p->x, i));
    fe_store(out, fe_mul(p->y, i));
    out[31] |= (u8)(x[0] << 7);
}
static bool fe_same(Fe a, Fe b) {
    u8 x[32], y[32];
    fe_store(x, a);
    fe_store(y, b);
    return ct_equal(x, y, 32);
}
static bool ed_load(Ed *p, const u8 in[32]) { // public points only
    u8 again[32];
    Fe y = fe_load(in), yy = fe_square(y), u = fe_sub(yy, (Fe){{1}}), v = fe_add(fe_mul(yy, ED_D), (Fe){{1}});
    fe_store(again, y);
    again[31] |= in[31] & 128;
    if (memcmp(again, in, 32)) return false; // y is not below p
    // x = sqrt(u/v) = u v^3 (u v^7)^((p-5)/8), perhaps times sqrt(-1)
    Fe v3 = fe_mul(fe_square(v), v), uv7 = fe_mul(fe_mul(fe_square(v3), v), u), unused;
    Fe power = fe_mul(fe_squares(fe_power(uv7, &unused), 2), uv7), x = fe_mul(fe_mul(u, v3), power);
    Fe check = fe_mul(v, fe_square(x));
    if (!fe_same(check, u)) {
        if (!fe_same(check, fe_sub((Fe){}, u))) return false;
        x = fe_mul(x, ROOT_OF_MINUS_1);
    }
    u8 b[32];
    fe_store(b, x);
    if ((b[0] & 1) != in[31] >> 7) {
        if (fe_same(x, (Fe){})) return false; // there is no -0
        x = fe_sub((Fe){}, x);
    }
    *p = (Ed){x, y, {{1}}, fe_mul(x, y)};
    return true;
}

static void ed_order(Mod *q) {
    u64 m[4];
    big_from_bytes(m, 4, ED_ORDER, 32);
    mod_init(q, m, 4);
}
static void words_le(u64 *r, const u8 *p, int n) { for (int i = 0; i < n; i++) r[i] = load64le(p + 8 * i); }
// The hash of up to three parts, modulo the order, times R (Montgomery form)
static void ed_hash(u64 r[4], const Mod *q, const u8 *a, const u8 *b, const void *msg, size_t n) {
    Hash h;
    u8 out[64];
    u64 w[8], high[4];
    hash_init(&h, 512);
    hash_add(&h, a, 32);
    if (b) hash_add(&h, b, 32);
    hash_add(&h, msg, n);
    hash_end(&h, out);
    words_le(w, out, 8);
    mont_mul(high, w + 4, q->rr, q->m, q->inv, 4); // high R + low, all of it times R
    mont_mul(high, high, q->rr, q->m, q->inv, 4);
    mont_mul(r, w, q->rr, q->m, q->inv, 4);
    mod_add(r, r, high, q->m, 4);
    wipe(out, sizeof out);
    wipe(w, sizeof w);
}
static void ed_secret(const u8 seed[32], u8 h[64], u64 s[4], u8 pub[32]) {
    sha512(seed, 32, h);
    h[0] &= 248;
    h[31] = (h[31] & 127) | 64;
    words_le(s, h, 4);
    Ed a = ed_mul(s, &ED_BASE);
    ed_store(pub, &a);
}
CLEAN_VOID(ed25519_public, BELOW_16K, (u8 pub[32], const u8 seed[32]), (pub, seed)) {
    u8 h[64];
    u64 s[4];
    ed_secret(seed, h, s, pub);
    wipe(h, sizeof h);
    wipe(s, sizeof s);
}
__attribute__((noinline)) static void ed_sign(u8 sig[64], const void *msg, size_t n, const u8 seed[32]) {
    static const u64 one[4] = {1};
    u8 h[64], a[32], nonce_point[32];
    u64 s[4], nonce[4], plain[4], k[4];
    Mod q;
    ed_order(&q);
    ed_secret(seed, h, s, a);
    ed_hash(nonce, &q, h + 32, NULL, msg, n);
    mont_mul(plain, nonce, one, q.m, q.inv, 4);
    Ed r = ed_mul(plain, &ED_BASE);
    ed_store(nonce_point, &r);
    ed_hash(k, &q, nonce_point, a, msg, n);
    mont_mul(k, s, k, q.m, q.inv, 4);
    mod_add(k, k, plain, q.m, 4);
    memcpy(sig, nonce_point, 32);
    for (int i = 0; i < 4; i++) store64le(sig + 32 + 8 * i, k[i]);
    wipe(h, sizeof h);
    wipe(s, sizeof s);
    wipe(nonce, sizeof nonce);
    wipe(plain, sizeof plain);
    wipe(&r, sizeof r);
}
// The public key is worked out again: signing with a wrong one would give the secret away
CLEAN_VOID(ed25519_sign, BELOW_16K, (u8 sig[64], const void *msg, size_t n, const u8 seed[32], const u8 pub[32]), (sig, msg, n, seed, pub)) {
    (void)pub;
    ed_sign(sig, msg, n, seed);
}
bool ed25519_verify(const u8 sig[64], const void *msg, size_t n, const u8 pub[32]) {
    static const u64 one[4] = {1};
    u64 s[4], k[4];
    u8 r[32];
    Mod q;
    Ed a;
    ed_order(&q);
    words_le(s, sig + 32, 4);
    if (!big_less(s, q.m, 4) || !ed_load(&a, pub)) return false;
    ed_hash(k, &q, sig, pub, msg, n);
    mont_mul(k, k, one, q.m, q.inv, 4);
    a.x = fe_sub((Fe){}, a.x);
    a.t = fe_sub((Fe){}, a.t);
    Ed sb = ed_mul(s, &ED_BASE), ka = ed_mul(k, &a), sum = ed_add(&sb, &ka);
    ed_store(r, &sum);
    return !memcmp(r, sig, 32);
}

// ── P-256 and P-384: y² = x³ - 3x + b, points as X/Z, Y/Z ───────
typedef struct { u64 x[6], y[6], z[6]; } Pt; // in Montgomery form; Z = 0 only at infinity
typedef struct { Mod p, q; u64 b[6]; Pt g; int n, size; } Group;

static void group_init(Group *c, Curve id) {
    static const char *const text[2][5] = { // p, order, b, Gx, Gy
        {"ffffffff00000001000000000000000000000000ffffffffffffffffffffffff",
         "ffffffff00000000ffffffffffffffffbce6faada7179e84f3b9cac2fc632551",
         "5ac635d8aa3a93e7b3ebbd55769886bc651d06b0cc53b0f63bce3c3e27d2604b",
         "6b17d1f2e12c4247f8bce6e563a440f277037d812deb33a0f4a13945d898c296",
         "4fe342e2fe1a7f9b8ee7eb4a7c0f9e162bce33576b315ececbb6406837bf51f5"},
        {"fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffeffffffff0000000000000000ffffffff",
         "ffffffffffffffffffffffffffffffffffffffffffffffffc7634d81f4372ddf581a0db248b0a77aecec196accc52973",
         "b3312fa7e23ee7e4988e056be3f82d19181d9c6efe8141120314088f5013875ac656398d8a2ed19d2a85c8edd3ec2aef",
         "aa87ca22be8b05378eb1c71ef320ad746e1d3b628ba79b9859f741e082542a385502f25dbf55296c3a545e3872760ab7",
         "3617de4a96262c6f5d9e98bf9292dc29f8f41dbd289a147ce9da3113b5f0b8c00a60b1ce1d7e819d7a431d7c90ea0e5f"},
    };
    u64 v[5][6] = {};
    c->n = id == EC_P256 ? 4 : 6;
    c->size = 8 * c->n;
    for (int i = 0; i < 5; i++)
        for (int j = 0; j < 2 * c->size; j++) {
            int ch = text[id == EC_P384][i][j], at = 2 * c->size - 1 - j;
            v[i][at / 16] |= (u64)(ch <= '9' ? ch - '0' : ch - 'a' + 10) << 4 * (at % 16);
        }
    mod_init(&c->p, v[0], c->n);
    mod_init(&c->q, v[1], c->n);
    c->g = (Pt){};
    memcpy(c->b, v[2], sizeof c->b);
    memcpy(c->g.x, v[3], sizeof c->g.x);
    memcpy(c->g.y, v[4], sizeof c->g.y);
}
// The common cases of a fixed size are what the compiler can unroll
static void mul_n(u64 *r, const u64 *a, const u64 *b, const Mod *m) {
    if (m->n == 4) mont_mul(r, a, b, m->m, m->inv, 4);
    else mont_mul(r, a, b, m->m, m->inv, 6);
}
static void add_n(u64 *r, const u64 *a, const u64 *b, const Mod *m) {
    if (m->n == 4) mod_add(r, a, b, m->m, 4);
    else mod_add(r, a, b, m->m, 6);
}
static void sub_n(u64 *r, const u64 *a, const u64 *b, const Mod *m) {
    if (m->n == 4) mod_sub(r, a, b, m->m, 4);
    else mod_sub(r, a, b, m->m, 6);
}
static void to_mont(u64 *r, const u64 *a, const Mod *m) { mul_n(r, a, m->rr, m); }
static void from_mont(u64 *r, const u64 *a, const Mod *m) { mul_n(r, a, (const u64[6]){1}, m); }
static void invert_n(u64 *r, const u64 *a, const Mod *m) { // a^(m - 2); m is public and prime
    u64 e[6], x[6];
    big_sub(e, m->m, (const u64[6]){2}, m->n);
    memcpy(x, a, sizeof x);
    for (int i = 64 * m->n - 2; i >= 0; i--) { // the top bit is set for all four moduli
        mul_n(x, x, x, m);
        if (e[i / 64] >> i % 64 & 1) mul_n(x, x, a, m);
    }
    memcpy(r, x, sizeof x);
}
static void group_start(Group *c, Curve id) {
    group_init(c, id);
    to_mont(c->b, c->b, &c->p);
    to_mont(c->g.x, c->g.x, &c->p);
    to_mont(c->g.y, c->g.y, &c->p);
    to_mont(c->g.z, (const u64[6]){1}, &c->p);
}

// The complete formulas of Renes, Costello and Batina (2015): right for every
// pair of points, infinity included, since both groups have prime order.
// From uu = X1X2, vv = Y1Y2, ww = Z1Z2, xy = X1Y2 + X2Y1, xz and yz likewise:
//   low = vv - 3(b ww - xz)   high = vv + 3(b ww - xz)
//   q = 3(b xz - uu - 3 ww)   r = 3(uu - ww)
//   X = xy low - yz q   Y = r q + high low   Z = yz high + xy r
static void pt_finish(const Group *c, Pt *o, const u64 *uu, const u64 *vv, const u64 *ww, const u64 *xy, const u64 *xz, const u64 *yz) {
    const Mod *p = &c->p;
    u64 low[6], high[6], q[6], r[6], t[6], w3[6];
    mul_n(t, c->b, ww, p);
    sub_n(t, t, xz, p);
    add_n(q, t, t, p);
    add_n(t, q, t, p);
    sub_n(low, vv, t, p);
    add_n(high, vv, t, p);
    add_n(w3, ww, ww, p);
    add_n(w3, w3, ww, p);
    mul_n(t, c->b, xz, p);
    sub_n(t, t, uu, p);
    sub_n(t, t, w3, p);
    add_n(q, t, t, p);
    add_n(q, q, t, p);
    add_n(r, uu, uu, p);
    add_n(r, r, uu, p);
    sub_n(r, r, w3, p);
    u64 a[6], b[6];
    mul_n(a, xy, low, p);
    mul_n(b, yz, q, p);
    sub_n(o->x, a, b, p);
    mul_n(a, r, q, p);
    mul_n(b, high, low, p);
    add_n(o->y, a, b, p);
    mul_n(a, yz, high, p);
    mul_n(b, xy, r, p);
    add_n(o->z, a, b, p);
}
// (a1 + b1)(a2 + b2) - aa - bb = a1 b2 + a2 b1
static void cross(u64 *r, const u64 *a1, const u64 *b1, const u64 *a2, const u64 *b2, const u64 *aa, const u64 *bb, const Mod *p) {
    u64 s[6], t[6];
    add_n(s, a1, b1, p);
    add_n(t, a2, b2, p);
    mul_n(s, s, t, p);
    sub_n(s, s, aa, p);
    sub_n(r, s, bb, p);
}
static void pt_add(const Group *c, Pt *o, const Pt *a, const Pt *b) { // o may be a or b
    const Mod *p = &c->p;
    u64 uu[6], vv[6], ww[6], xy[6], xz[6], yz[6];
    mul_n(uu, a->x, b->x, p);
    mul_n(vv, a->y, b->y, p);
    mul_n(ww, a->z, b->z, p);
    cross(xy, a->x, a->y, b->x, b->y, uu, vv, p);
    cross(xz, a->x, a->z, b->x, b->z, uu, ww, p);
    cross(yz, a->y, a->z, b->y, b->z, vv, ww, p);
    pt_finish(c, o, uu, vv, ww, xy, xz, yz);
}
__attribute__((noinline)) static void pt_mul(const Group *c, Pt *o, const u64 *k, const Pt *a) {
    Pt table[16] = {}, r;
    memcpy(table[0].y, c->g.z, sizeof table[0].y); // infinity is 0 : 1 : 0
    table[1] = *a;
    for (int i = 2; i < 16; i++) pt_add(c, &table[i], &table[i - 1], a);
    r = table[0];
    for (int i = 16 * c->n - 1; i >= 0; i--) {
        for (int j = 0; j < 4; j++) pt_add(c, &r, &r, &r);
        Pt pick = {};
        for (u64 j = 0; j < 16; j++) {
            u64 mask = ct_same(j, k[i / 16] >> 4 * (i % 16) & 15);
            for (int l = 0; l < 18; l++) ((u64 *)&pick)[l] |= ((const u64 *)&table[j])[l] & mask;
        }
        pt_add(c, &r, &r, &pick);
    }
    *o = r;
    wipe(table, sizeof table);
}
static bool pt_load(const Group *c, Pt *o, const u8 *in, size_t n) { // only points on the curve, never infinity
    const Mod *p = &c->p;
    u64 x[6] = {}, y[6] = {}, l[6], r[6], t[6];
    if (n != 1 + 2 * (size_t)c->size || in[0] != 4) return false;
    big_from_bytes(x, c->n, in + 1, (size_t)c->size);
    big_from_bytes(y, c->n, in + 1 + c->size, (size_t)c->size);
    if (!big_less(x, p->m, c->n) || !big_less(y, p->m, c->n)) return false;
    to_mont(o->x, x, p);
    to_mont(o->y, y, p);
    memcpy(o->z, c->g.z, sizeof o->z);
    mul_n(l, o->y, o->y, p);
    mul_n(r, o->x, o->x, p); // x (x² - 3) + b
    for (int i = 0; i < 3; i++) sub_n(r, r, o->z, p);
    mul_n(r, r, o->x, p);
    add_n(r, r, c->b, p);
    sub_n(t, l, r, p);
    return big_is_zero(t, c->n) != 0;
}
static void pt_affine(const Group *c, const Pt *a, u64 *x, u64 *y) { // y may be NULL
    u64 i[6];
    invert_n(i, a->z, &c->p);
    mul_n(x, a->x, i, &c->p);
    from_mont(x, x, &c->p);
    if (!y) return;
    mul_n(y, a->y, i, &c->p);
    from_mont(y, y, &c->p);
}
// A secret number from 1 to the order - 1. That it is one may be known.
static bool scalar_load(const Group *c, u64 k[6], const u8 *in) {
    big_from_bytes(k, c->n, in, (size_t)c->size);
    u64 good = big_less(k, c->q.m, c->n) & ~big_is_zero(k, c->n);
    CT_PUBLIC(&good, sizeof good);
    return good != 0;
}

CLEAN(bool, ec_public, BELOW_16K, (Curve id, u8 *point, const u8 *scalar), (id, point, scalar)) {
    Group c;
    u64 k[6] = {}, x[6], y[6];
    Pt r;
    group_start(&c, id);
    bool ok = scalar_load(&c, k, scalar);
    if (ok) {
        pt_mul(&c, &r, k, &c.g);
        pt_affine(&c, &r, x, y);
        point[0] = 4;
        big_to_bytes(point + 1, (size_t)c.size, x);
        big_to_bytes(point + 1 + c.size, (size_t)c.size, y);
        wipe(&r, sizeof r);
    }
    wipe(k, sizeof k);
    return ok;
}
CLEAN(bool, ecdh, BELOW_16K, (Curve id, u8 *out, const u8 *scalar, const u8 *point, size_t pn), (id, out, scalar, point, pn)) {
    Group c;
    u64 k[6] = {}, x[6];
    Pt r;
    group_start(&c, id);
    bool ok = pt_load(&c, &r, point, pn) && scalar_load(&c, k, scalar);
    if (ok) {
        pt_mul(&c, &r, k, &r);
        pt_affine(&c, &r, x, NULL);
        big_to_bytes(out, (size_t)c.size, x);
        wipe(x, sizeof x);
        wipe(&r, sizeof r);
    }
    wipe(k, sizeof k);
    return ok;
}

// ── ECDSA ───────────────────────────────────────────────────────
// The leftmost bits of the hash as a number modulo the order
static void hash_number(const Group *c, u64 z[6], const u8 *hash, size_t hn) {
    memset(z, 0, 6 * sizeof *z);
    big_from_bytes(z, c->n, hash, MIN(hn, (size_t)c->size));
    if (c->n == 4) mod_once(z, z, 0, c->q.m, 4);
    else mod_once(z, z, 0, c->q.m, 6);
}
// INTEGER in the only form DER allows, positive, at most n words
static bool der_number(const u8 **p, const u8 *end, u64 *r, int n) {
    const u8 *s = *p;
    if (end - s < 3 || s[0] != 2 || s[1] > 127 || s[1] == 0 || s[1] > end - s - 2) return false;
    size_t len = s[1];
    s += 2;
    *p = s + len;
    if (s[0] & 128 || (len > 1 && !s[0] && !(s[1] & 128))) return false;
    if (!s[0]) s++, len--;
    if (len > 8 * (size_t)n) return false;
    big_from_bytes(r, n, s, len);
    return true;
}
static void der_add_number(u8 *out, size_t *n, const u64 *a, int size) {
    u8 b[49] = {0};
    int skip = 0;
    big_to_bytes(b + 1, (size_t)size, a);
    while (skip < size && !b[skip] && !(b[skip + 1] & 128)) skip++;
    out[(*n)++] = 2;
    out[(*n)++] = (u8)(size + 1 - skip);
    memcpy(out + *n, b + skip, (size_t)(size + 1 - skip));
    *n += (size_t)(size + 1 - skip);
}

bool ecdsa_verify(Curve id, const u8 *hash, size_t hn, const u8 *point, size_t pn, const u8 *sig, size_t sn) {
    Group c;
    Pt key, a, b;
    u64 r[6] = {}, s[6] = {}, z[6], w[6], x[6];
    if (sn < 2 || sig[0] != 0x30 || sig[1] > 127 || sig[1] != sn - 2) return false;
    const u8 *p = sig + 2, *end = sig + sn;
    group_start(&c, id);
    if (!der_number(&p, end, r, c.n) || !der_number(&p, end, s, c.n) || p != end) return false;
    if (big_is_zero(r, c.n) || big_is_zero(s, c.n) || !big_less(r, c.q.m, c.n) || !big_less(s, c.q.m, c.n)) return false;
    if (!pt_load(&c, &key, point, pn)) return false;
    hash_number(&c, z, hash, hn);
    to_mont(w, s, &c.q);
    invert_n(w, w, &c.q);
    mul_n(z, z, w, &c.q); // plain times Montgomery: plain
    mul_n(w, r, w, &c.q);
    pt_mul(&c, &a, z, &c.g);
    pt_mul(&c, &b, w, &key);
    pt_add(&c, &a, &a, &b);
    if (big_is_zero(a.z, c.n)) return false;
    pt_affine(&c, &a, x, NULL);
    if (c.n == 4) mod_once(x, x, 0, c.q.m, 4); // p is less than twice the order
    else mod_once(x, x, 0, c.q.m, 6);
    return !memcmp(x, r, (size_t)c.size);
}

// Nonces after RFC 6979, 3.2. The HMAC is the one of the hash that is signed, told by its length.
typedef struct { int kind; size_t len; u8 key[64], v[64]; } Nonces;
static void nonces_mix(Nonces *d, u8 tag, const u8 *data, size_t n) {
    u8 t[64 + 1 + 96];
    memcpy(t, d->v, d->len);
    t[d->len] = tag;
    if (n) memcpy(t + d->len + 1, data, n);
    hmac(d->kind, d->key, d->len, t, d->len + 1 + n, d->key);
    hmac(d->kind, d->key, d->len, d->v, d->len, d->v);
    wipe(t, sizeof t);
}
CLEAN(bool, ecdsa_sign, BELOW_16K, (Curve id, const u8 *hash, size_t hn, const u8 *scalar, Buf *sig_der), (id, hash, hn, scalar, sig_der)) {
    Group c;
    Pt point;
    u64 d[6] = {}, z[6], k[6] = {}, r[6], s[6], t[6];
    WIPE_AFTER(point); WIPE_AFTER(d); WIPE_AFTER(k); WIPE_AFTER(t);
    group_start(&c, id);
    if (!scalar_load(&c, d, scalar)) return false;
    size_t size = (size_t)c.size;
    hash_number(&c, z, hash, hn);

    Nonces g = {.kind = hn == 20 ? 160 : hn == 32 ? 256 : hn == 48 ? 384 : hn == 64 ? 512 : c.size * 8};
    u8 seed[96], out[128];
    WIPE_AFTER(g); WIPE_AFTER(seed); WIPE_AFTER(out);
    g.len = (size_t)g.kind / 8;
    memset(g.v, 1, sizeof g.v);
    big_to_bytes(seed, size, d);
    big_to_bytes(seed + size, size, z);
    nonces_mix(&g, 0, seed, 2 * size);
    nonces_mix(&g, 1, seed, 2 * size);
    for (;;) {
        for (size_t have = 0; have < size; have += g.len) {
            hmac(g.kind, g.key, g.len, g.v, g.len, g.v);
            memcpy(out + have, g.v, g.len);
        }
        if (scalar_load(&c, k, out)) {
            pt_mul(&c, &point, k, &c.g);
            pt_affine(&c, &point, r, NULL);
            if (c.n == 4) mod_once(r, r, 0, c.q.m, 4);
            else mod_once(r, r, 0, c.q.m, 6);
            to_mont(t, d, &c.q); // s = (z + r d) / k
            mul_n(s, r, t, &c.q);
            add_n(s, s, z, &c.q);
            to_mont(t, k, &c.q);
            invert_n(t, t, &c.q);
            mul_n(s, s, t, &c.q);
            CT_PUBLIC(r, sizeof r);
            CT_PUBLIC(s, sizeof s);
            if (!big_is_zero(r, c.n) && !big_is_zero(s, c.n)) break;
        }
        nonces_mix(&g, 0, NULL, 0);
    }
    u8 der[2 + 2 * 51] = {0x30};
    size_t n = 2;
    der_add_number(der, &n, r, c.size);
    der_add_number(der, &n, s, c.size);
    der[1] = (u8)(n - 2);
    buf_add(sig_der, der, n);
    return true;
}
