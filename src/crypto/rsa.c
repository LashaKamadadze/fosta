// RSA (RFC 8017): signature checks, and the private operation, blinded
#include "crypto/crypto_int.h"

typedef struct { Mod m; size_t len; } Key; // len: bytes of n without zeros in front

static void skip_zeros(const u8 **p, size_t *n) { while (*n && !**p) ++*p, --*n; }
static bool key_load(Key *k, const u8 *n, size_t nn) {
    u64 m[BIG_MAX];
    skip_zeros(&n, &nn);
    if (nn < 128 || nn > 8 * BIG_MAX || !(n[nn - 1] & 1)) return false;
    int words = (int)((nn + 7) / 8);
    big_from_bytes(m, words, n, nn);
    k->len = nn;
    mod_init(&k->m, m, words);
    return true;
}
static void mul(u64 *r, const u64 *a, const u64 *b, const Mod *m) { mont_mul(r, a, b, m->m, m->inv, m->n); }
static void set_one(u64 *r, int n) { for (int i = 0; i < n; i++) r[i] = i == 0; }
static void leave_mont(u64 *r, const u64 *a, const Mod *m) {
    u64 one[BIG_MAX];
    set_one(one, m->n);
    mul(r, a, one, m);
}
// Reads a number below the modulus
static bool number_load(const Key *k, u64 *r, const u8 *in, size_t n) {
    skip_zeros(&in, &n);
    if (n > k->len) return false;
    big_from_bytes(r, k->m.n, in, n);
    return big_less(r, k->m.m, k->m.n) != 0;
}

// ── The public operation ────────────────────────────────────────
static void power_public(u64 *r, const u64 *a, u64 e, const Mod *m) { // a and r in Montgomery form, e > 0
    u64 x[BIG_MAX];
    memcpy(x, a, (size_t)m->n * 8);
    for (int i = 62 - __builtin_clzll(e); i >= 0; i--) {
        mul(x, x, x, m);
        if (e >> i & 1) mul(x, x, a, m);
    }
    memcpy(r, x, (size_t)m->n * 8);
}
static bool public_op(const Key *k, const u8 *e, size_t en, const u8 *in, size_t in_n, u8 *out) {
    u64 a[BIG_MAX], exponent = 0;
    skip_zeros(&e, &en);
    if (!en || en > 8 || !(e[en - 1] & 1)) return false; // a longer one would only cost time
    for (size_t i = 0; i < en; i++) exponent = exponent << 8 | e[i];
    if (exponent < 3 || !number_load(k, a, in, in_n)) return false;
    mul(a, a, k->m.rr, &k->m);
    power_public(a, a, exponent, &k->m);
    leave_mont(a, a, &k->m);
    big_to_bytes(out, k->len, a);
    return true;
}
bool rsa_public(const u8 *n, size_t nn, const u8 *e, size_t en, const u8 *in, size_t in_n, u8 *out) {
    Key k;
    return key_load(&k, n, nn) && public_op(&k, e, en, in, in_n, out);
}

// ── Signature checks ────────────────────────────────────────────
// The whole block is built and compared, never taken apart: nothing in it is then left unread
bool rsa_verify_pkcs1(const u8 *n, size_t nn, const u8 *e, size_t en, int kind, const u8 *hash, const u8 *sig, size_t sn) {
    static const u8 sha1[] = {0x30, 0x21, 0x30, 0x09, 0x06, 0x05, 0x2b, 0x0e, 0x03, 0x02, 0x1a, 0x05, 0x00, 0x04, 0x14};
    u8 sha2[] = {0x30, 0, 0x30, 0x0d, 0x06, 0x09, 0x60, 0x86, 0x48, 0x01, 0x65, 0x03, 0x04, 0x02, 0, 0x05, 0x00, 0x04, 0};
    if (kind != 160 && kind != 256 && kind != 384 && kind != 512) return false;
    size_t len = (size_t)kind / 8, pn = kind == 160 ? sizeof sha1 : sizeof sha2;
    sha2[1] = (u8)(17 + len);
    sha2[14] = (u8)(kind / 128 - 1); // 2.16.840.1.101.3.4.2.1, .2 and .3
    sha2[18] = (u8)len;
    Key k;
    u8 want[8 * BIG_MAX], got[8 * BIG_MAX];
    if (!key_load(&k, n, nn) || sn != k.len || !public_op(&k, e, en, sig, sn, got)) return false;
    size_t fill = k.len - 3 - pn - len; // at least 42, n being that long
    want[0] = 0; want[1] = 1;
    memset(want + 2, 0xff, fill);
    want[2 + fill] = 0;
    memcpy(want + 3 + fill, kind == 160 ? sha1 : sha2, pn);
    memcpy(want + 3 + fill + pn, hash, len);
    return !memcmp(want, got, k.len);
}
bool rsa_verify_pss_salt(const u8 *n, size_t nn, const u8 *e, size_t en, int kind, const u8 *hash, const u8 *sig, size_t sn, int salt) {
    if (kind != 160 && kind != 256 && kind != 384 && kind != 512) return false;
    Key k;
    u8 block[8 * BIG_MAX], mask[64];
    if (!key_load(&k, n, nn) || sn != k.len || !public_op(&k, e, en, sig, sn, block)) return false;
    // The encoded message has one bit less than n: masked data, hash h, 0xbc
    int spare = __builtin_clz(k.m.m[(k.len - 1) / 8] >> 8 * ((k.len - 1) % 8) & 255) - 24 + 1; // 1 to 8 bits
    size_t len = (size_t)kind / 8, dn = k.len - len - 1;
    u8 *data = block, *h = block + dn;
    if (block[0] >> (8 - spare) || block[k.len - 1] != 0xbc) return false;
    if (spare == 8) data++, dn--;
    for (u32 i = 0; i * len < dn; i++) { // MGF1 with the same hash
        u8 number[4];
        Hash g;
        store32be(number, i);
        hash_init(&g, kind);
        hash_add(&g, h, len);
        hash_add(&g, number, 4);
        hash_end(&g, mask);
        for (size_t j = 0; j < len && i * len + j < dn; j++) data[i * len + j] ^= mask[j];
    }
    if (spare < 8) data[0] &= 0xff >> spare;
    size_t at = 0; // zeros, a 1, then the salt
    while (at < dn && !data[at]) at++;
    if (at == dn || data[at] != 1) return false;
    size_t sl = dn - at - 1;
    if (salt >= 0 && sl != (size_t)salt) return false;
    Hash g;
    hash_init(&g, kind);
    hash_add(&g, (const u8[8]){0}, 8);
    hash_add(&g, hash, len);
    hash_add(&g, data + at + 1, sl);
    hash_end(&g, mask);
    return !memcmp(mask, h, len);
}
bool rsa_verify_pss(const u8 *n, size_t nn, const u8 *e, size_t en, int kind, const u8 *hash, const u8 *sig, size_t sn) {
    return rsa_verify_pss_salt(n, nn, e, en, kind, hash, sig, sn, kind / 8);
}

// ── The private operation ───────────────────────────────────────
// Four bits of the exponent at a time, always over the full length of n
__attribute__((noinline)) static void power_secret(u64 *r, const u64 *a, const u64 *d, const Mod *m) {
    u64 table[16][BIG_MAX], x[BIG_MAX], pick[BIG_MAX];
    int n = m->n;
    leave_mont(table[0], m->rr, m); // 1
    for (int i = 1; i < 16; i++) mul(table[i], table[i - 1], a, m);
    memcpy(x, table[0], (size_t)n * 8);
    for (int i = 16 * n - 1; i >= 0; i--) {
        for (int j = 0; j < 4; j++) mul(x, x, x, m);
        memset(pick, 0, (size_t)n * 8);
        for (u64 j = 0; j < 16; j++) {
            u64 mask = ct_same(j, d[i / 16] >> 4 * (i % 16) & 15);
            for (int l = 0; l < n; l++) pick[l] |= table[j][l] & mask;
        }
        mul(x, x, pick, m);
    }
    memcpy(r, x, (size_t)n * 8);
    wipe(table, sizeof table);
    wipe(x, sizeof x);
    wipe(pick, sizeof pick);
}
static void halve(u64 *a, int n, u64 top) {
    for (int i = 0; i < n; i++) a[i] = a[i] >> 1 | (i + 1 < n ? a[i + 1] : top) << 63;
}
// 1/a mod m by the binary Euclid. Its time tells about a, so only for numbers that may be known.
static bool invert_public(u64 *r, const u64 *a, const Mod *m) {
    u64 u[BIG_MAX], v[BIG_MAX], x[BIG_MAX], y[BIG_MAX] = {0}; // x a = u and y a = v (mod m)
    int n = m->n;
    memcpy(u, a, (size_t)n * 8);
    memcpy(v, m->m, (size_t)n * 8);
    set_one(x, n);
    while (!big_is_zero(u, n)) {
        while (!(u[0] & 1)) {
            u64 carry = 0;
            if (x[0] & 1) for (int i = 0; i < n; i++) {
                u128 s = (u128)x[i] + m->m[i] + carry;
                x[i] = (u64)s;
                carry = (u64)(s >> 64);
            }
            halve(x, n, carry);
            halve(u, n, 0);
        }
        if (big_less(u, v, n)) {
            u64 t[BIG_MAX];
            size_t bytes = (size_t)n * 8;
            memcpy(t, u, bytes); memcpy(u, v, bytes); memcpy(v, t, bytes);
            memcpy(t, x, bytes); memcpy(x, y, bytes); memcpy(y, t, bytes);
        }
        big_sub(u, u, v, n);
        mod_sub(x, x, y, m->m, n);
    }
    set_one(u, n);
    if (memcmp(u, v, (size_t)n * 8)) return false; // a common factor
    memcpy(r, y, (size_t)n * 8);
    return true;
}
// A random factor f and its inverse, both in Montgomery form. What is inverted is f g with
// a second random g, which says nothing about f.
static bool blinding(const Key *k, u64 *f, u64 *f_inv) {
    const Mod *m = &k->m;
    u64 g[BIG_MAX], product[BIG_MAX];
    bool ok = false;
    for (int tries = 0; tries < 8 && !ok; tries++) {
        for (int which = 0; which < 2; which++) {
            u64 *r = which ? g : f, below;
            do {
                random_bytes(r, (size_t)m->n * 8);
                r[m->n - 1] &= ~0ull >> __builtin_clzll(m->m[m->n - 1]);
                below = big_less(r, m->m, m->n);
                CT_PUBLIC(&below, sizeof below);
            } while (!below);
        }
        mul(product, f, g, m);
        leave_mont(product, product, m); // f g
        CT_PUBLIC(product, sizeof product);
        ok = invert_public(product, product, m);
        mul(product, product, m->rr, m);
        mul(f_inv, product, g, m); // 1/(f g) g
    }
    wipe(g, sizeof g);
    return ok;
}
CLEAN(bool, rsa_private, BELOW_64K, (const u8 *n, size_t nn, const u8 *d, size_t dn, const u8 *in, size_t in_n, u8 *out), (n, nn, d, dn, in, in_n, out)) {
    Key k;
    if (!key_load(&k, n, nn)) return false;
    const Mod *m = &k.m;
    size_t bytes = (size_t)m->n * 8;
    u64 c[BIG_MAX], exponent[BIG_MAX], f[BIG_MAX], f_inv[BIG_MAX], x[BIG_MAX], y[BIG_MAX];
    if (!number_load(&k, c, in, in_n)) return false;
    u8 extra = 0; // d may come with zeros in front; how many is not looked at
    for (; dn > bytes; dn--) extra |= *d++;
    CT_PUBLIC(&extra, 1);
    if (extra) return false;
    big_from_bytes(exponent, m->n, d, dn);
    bool ok = blinding(&k, f, f_inv);
    if (ok) {
        mul(c, c, m->rr, m);
        // (c f^e)^d = c^d f, if e is 65537, as it nearly always is
        power_public(x, f, 65537, m);
        mul(x, x, c, m);
        power_secret(x, x, exponent, m);
        mul(x, x, f_inv, m);
        power_public(y, x, 65537, m);
        if (!ct_equal(y, c, bytes)) { // another e: (c f)^d (1/f)^d, twice the work
            mul(x, c, f, m);
            power_secret(x, x, exponent, m);
            power_secret(y, f_inv, exponent, m);
            mul(x, x, y, m);
        }
        leave_mont(x, x, m);
        big_to_bytes(out, k.len, x);
    }
    wipe(exponent, sizeof exponent);
    wipe(f, sizeof f);
    wipe(f_inv, sizeof f_inv);
    wipe(x, sizeof x);
    wipe(y, sizeof y);
    return ok;
}
