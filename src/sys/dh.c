// Diffie-Hellman in the 1024-bit group of RFC 2409 (Oakley 2), which the
// Secret Service uses to keep secrets off the bus in the clear. It guards
// against those who listen to the bus, not against a bus that lies.
// Every step takes the same time whatever the exponent.
#include "crypto/crypto.h"
#include "sys/dh.h"

enum { L = 16 };
typedef struct { u64 v[L]; } Num; // least significant word first
typedef unsigned __int128 u128;

static const Num prime = {{
    0xFFFFFFFFFFFFFFFF, 0x49286651ECE65381, 0xAE9F24117C4B1FE6, 0xEE386BFB5A899FA5, 0x0BFF5CB6F406B7ED, 0xF44C42E9A637ED6B,
    0xE485B576625E7EC6, 0x4FE1356D6D51C245, 0x302B0A6DF25F1437, 0xEF9519B3CD3A431B, 0x514A08798E3404DD, 0x020BBEA63B139B22,
    0x29024E088A67CC74, 0xC4C6628B80DC1CD1, 0xC90FDAA22168C234, 0xFFFFFFFFFFFFFFFF}};

// a - prime where that is not negative (or where a carry stands above it), else a
static void reduce(Num *a, u64 carry) {
    Num d;
    u64 borrow = 0;
    for (int i = 0; i < L; i++) {
        u128 t = (u128)a->v[i] - prime.v[i] - borrow;
        d.v[i] = (u64)t;
        borrow = (u64)(t >> 64) & 1;
    }
    u64 keep = (u64)0 - (borrow & (carry ^ 1)); // all ones: a was smaller
    for (int i = 0; i < L; i++) a->v[i] = (a->v[i] & keep) | (d.v[i] & ~keep);
}
// a * b / 2^1024 mod prime (Montgomery). -1/prime mod 2^64 is 1, as its lowest word is 2^64 - 1
static void mul(Num *out, const Num *a, const Num *b) {
    u64 t[L + 2] = {0};
    for (int i = 0; i < L; i++) {
        u128 c = 0;
        for (int j = 0; j < L; j++) { c += (u128)a->v[j] * b->v[i] + t[j]; t[j] = (u64)c; c >>= 64; }
        c += t[L]; t[L] = (u64)c; t[L + 1] = (u64)(c >> 64);
        u64 m = t[0];
        c = ((u128)m * prime.v[0] + t[0]) >> 64;
        for (int j = 1; j < L; j++) { c += (u128)m * prime.v[j] + t[j]; t[j - 1] = (u64)c; c >>= 64; }
        c += t[L]; t[L - 1] = (u64)c; t[L] = t[L + 1] + (u64)(c >> 64);
    }
    memcpy(out->v, t, sizeof out->v);
    reduce(out, t[L]);
    wipe(t, sizeof t);
}
static void from_bytes(Num *n, const u8 b[128]) {
    for (int i = 0; i < L; i++) {
        u64 v = 0;
        for (int k = 0; k < 8; k++) v = v << 8 | b[(L - 1 - i) * 8 + k];
        n->v[i] = v;
    }
}
static void to_bytes(const Num *n, u8 b[128]) {
    for (int i = 0; i < 128; i++) b[i] = (u8)(n->v[L - 1 - i / 8] >> (56 - 8 * (i % 8)));
}

CLEAN_VOID(dh_power, BELOW_16K, (u8 out[128], const u8 base[128], const u8 exponent[128]), (out, base, exponent)) {
    Num one = {{1}}, unit, square, table[16], r, pick;
    for (int i = 0; i < L; i++) unit.v[i] = ~prime.v[i];
    unit.v[0]++; // 2^1024 mod prime: 1 in Montgomery form
    square = unit;
    for (int k = 0; k < 1024; k++) { // doubled up to 2^2048
        u64 top = square.v[L - 1] >> 63;
        for (int i = L - 1; i > 0; i--) square.v[i] = square.v[i] << 1 | square.v[i - 1] >> 63;
        square.v[0] <<= 1;
        reduce(&square, top);
    }
    from_bytes(&r, base);
    table[0] = unit;
    mul(&table[1], &r, &square);
    for (int i = 2; i < 16; i++) mul(&table[i], &table[i - 1], &table[1]);
    r = unit;
    for (int i = 0; i < 256; i++) {
        for (int k = 0; k < 4; k++) mul(&r, &r, &r);
        u64 digit = i % 2 ? exponent[i / 2] & 15 : exponent[i / 2] >> 4;
        memset(&pick, 0, sizeof pick);
        for (u64 t = 0; t < 16; t++) { // reads them all, so the cache tells nothing
            u64 mask = (u64)0 - (((t ^ digit) - 1) >> 63);
            for (int w = 0; w < L; w++) pick.v[w] |= table[t].v[w] & mask;
        }
        mul(&r, &r, &pick);
    }
    mul(&r, &r, &one);
    to_bytes(&r, out);
    wipe(table, sizeof table);
    wipe(&r, sizeof r);
    wipe(&pick, sizeof pick);
}
void dh_start(u8 secret[128], u8 public[128]) {
    static const u8 two[128] = {[127] = 2};
    random_bytes(secret, 128);
    dh_power(public, two, secret);
}
CLEAN(bool, dh_finish, BELOW_16K, (u8 key[16], const u8 secret[128], const u8 *peer, size_t n), (key, secret, peer, n)) {
    u8 y[128] = {0}, low[128], high[128], shared[128], prk[32];
    while (n && !*peer) peer++, n--;
    if (!n || n > 128) return false;
    memcpy(y + 128 - n, peer, n);
    // 0, 1 and p - 1 (and anything from p up) would make the result known to all
    memset(low, 0, 128);
    low[127] = 1;
    to_bytes(&prime, high);
    high[127]--;
    if (memcmp(y, low, 128) <= 0 || memcmp(y, high, 128) >= 0) return false;
    dh_power(shared, y, secret);
    static const u8 no_salt[32];
    hkdf_extract(256, no_salt, 32, shared, 128, prk);
    hkdf_expand(256, prk, "", 0, key, 16);
    wipe(shared, sizeof shared);
    wipe(prk, sizeof prk);
    return true;
}

// ── AES-128-CBC with PKCS#7 padding ─────────────────────────────
CLEAN_VOID(cbc_seal, BELOW_4K, (const u8 key[16], const u8 iv[16], const void *text, size_t n, Buf *out), (key, iv, text, n, out)) {
    Aes a;
    u8 x[16], fill = (u8)(16 - n % 16);
    const u8 *p = text;
    aes_init(&a, key, 128);
    memcpy(x, iv, 16);
    for (size_t at = 0; at < n + fill; at += 16) {
        for (size_t i = 0; i < 16; i++) x[i] ^= at + i < n ? p[at + i] : fill;
        aes_block(&a, x, x);
        buf_add(out, x, 16);
    }
    wipe(&a, sizeof a);
}
CLEAN(bool, cbc_open, BELOW_4K, (const u8 key[16], const u8 iv[16], const u8 *p, size_t n, Buf *out), (key, iv, p, n, out)) {
    if (!n || n % 16) return false;
    Aes a;
    u8 x[16], *o = xmalloc(n);
    const u8 *before = iv;
    aes_init(&a, key, 128);
    for (size_t at = 0; at < n; before = p + at, at += 16) {
        aes_block_dec(&a, p + at, x);
        for (int i = 0; i < 16; i++) o[at + (size_t)i] = x[i] ^ before[i];
    }
    u8 fill = o[n - 1], wrong = fill < 1 || fill > 16;
    for (size_t i = 1; i <= 16; i++) wrong |= (u8)(i <= fill && o[n - i] != fill);
    if (!wrong) buf_add(out, o, n - fill);
    wipe(o, n);
    wipe(x, sizeof x);
    wipe(&a, sizeof a);
    free(o);
    return !wrong;
}
