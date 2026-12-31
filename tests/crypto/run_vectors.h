// Reads test vectors, one to a line: a name, then fields in hex ("-" is empty) or decimal.
// tests/crypto/make_vectors.py writes them; its comments describe the fields.
#pragma once
#include "../src/crypto/curve.c" // whole, to reach the arithmetic inside

typedef struct { u8 *p; size_t n; } Bytes;
typedef struct { Bytes b[12]; long num[12]; int n; } Fields;

static int hex_digit(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; }
static bool same(const Bytes *want, const void *got, size_t n) { return want->n == n && (!n || !memcmp(want->p, got, n)); }
static bool untouched(const u8 *p, size_t n) {
    for (size_t i = 0; i < n; i++) if (p[i] != 0xA5) return false;
    return true;
}

static bool test_hash(int kind, Bytes msg, Bytes want) {
    u8 out[64];
    Hash h;
    hash_init(&h, kind);
    hash_add(&h, msg.p, msg.n);
    Hash copy = h;
    if (!same(&want, out, (size_t)hash_end(&h, out)) || !same(&want, out, (size_t)hash_end(&copy, out))) return false;
    size_t step = msg.n > 2000 ? 97 : 1;
    for (size_t cut = 0; cut <= msg.n; cut += step) { // in two pieces, cut everywhere
        hash_init(&h, kind);
        hash_add(&h, msg.p, cut);
        hash_add(&h, msg.p + cut, msg.n - cut);
        if (!same(&want, out, (size_t)hash_end(&h, out))) return false;
    }
    if (kind == 256) { sha256(msg.p, msg.n, out); return same(&want, out, 32); }
    if (kind == 512) { sha512(msg.p, msg.n, out); return same(&want, out, 64); }
    return true;
}

typedef struct { bool gcm; const u8 *key, *nonce; Aes aes; } Cipher;
static void seal(const Cipher *c, Bytes aad, const u8 *in, size_t n, u8 *out, u8 *tag) {
    if (c->gcm) aes_gcm_seal(&c->aes, c->nonce, aad.p, aad.n, in, n, out, tag);
    else chapoly_seal(c->key, c->nonce, aad.p, aad.n, in, n, out, tag);
}
static bool unseal(const Cipher *c, Bytes aad, const u8 *in, size_t n, const u8 *tag, u8 *out) {
    if (c->gcm) return aes_gcm_open(&c->aes, c->nonce, aad.p, aad.n, in, n, tag, out);
    return chapoly_open(c->key, c->nonce, aad.p, aad.n, in, n, tag, out);
}
static bool test_aead(bool gcm, Bytes key, Bytes nonce, Bytes aad, Bytes pt, Bytes ct, Bytes tag, bool good) {
    Cipher c = {.gcm = gcm, .key = key.p, .nonce = nonce.p};
    if (gcm) aes_init(&c.aes, key.p, (int)key.n * 8);
    size_t n = ct.n;
    u8 *out = xmalloc(n), t[16];
    memset(out, 0xA5, n);
    bool ok = unseal(&c, aad, ct.p, n, tag.p, out) == good;
    if (!good) ok = ok && untouched(out, n);
    else {
        ok = ok && same(&pt, out, n);
        seal(&c, aad, pt.p, n, out, t);
        ok = ok && same(&ct, out, n) && same(&tag, t, 16);
        if (n) { // in place, both ways, and with something changed
            memcpy(out, pt.p, n);
            seal(&c, aad, out, n, out, t);
            ok = ok && same(&ct, out, n) && same(&tag, t, 16) && unseal(&c, aad, out, n, t, out) && same(&pt, out, n);
            ct.p[n / 2] ^= 1;
            ok = ok && !unseal(&c, aad, ct.p, n, tag.p, out) && same(&pt, out, n);
            ct.p[n / 2] ^= 1;
        }
        for (int i = 0; i < 128; i++) {
            memcpy(t, tag.p, 16);
            t[i / 8] ^= (u8)(1 << i % 8);
            ok = ok && !unseal(&c, aad, ct.p, n, t, out);
        }
        if (aad.n) {
            aad.p[aad.n - 1] ^= 128;
            ok = ok && !unseal(&c, aad, ct.p, n, tag.p, out);
            aad.p[aad.n - 1] ^= 128;
        }
    }
    free(out);
    return ok;
}

#ifdef MORE_FIELDS
static bool MORE_FIELDS(const char *op, Fields *f); // what this file does not know
#endif
static bool run_fields(const char *op, Fields *f) {
#define IS(s) !strcmp(op, s)
    Bytes *b = f->b;
    long *num = f->num;
    u8 out[1100];
    memset(out, 0xA5, sizeof out);
    if (IS("hash")) return test_hash((int)num[0], b[1], b[2]);
    if (IS("hmac")) { // a truncated MAC in the vector is fine
        hmac((int)num[0], b[1].p, b[1].n, b[2].p, b[2].n, out);
        return same(&b[3], out, b[3].n) && b[3].n;
    }
    if (IS("hkdf")) {
        u8 prk[64], *okm = xmalloc(b[4].n);
        hkdf_extract((int)num[0], b[1].p, b[1].n, b[2].p, b[2].n, prk);
        hkdf_expand((int)num[0], prk, b[3].p, b[3].n, okm, b[4].n);
        bool ok = same(&b[4], okm, b[4].n);
        free(okm);
        return ok;
    }
    if (IS("pbkdf2")) {
        pbkdf2_sha256((const char *)b[0].p, b[1].p, b[1].n, (int)num[2], out, b[3].n);
        return same(&b[3], out, b[3].n);
    }
    if (IS("chacha20")) {
        u8 *o = xmalloc(b[3].n);
        chacha20(b[0].p, (u32)num[1], b[2].p, b[3].p, o, b[3].n);
        bool ok = same(&b[4], o, b[3].n);
        free(o);
        return ok;
    }
    if (IS("chapoly") || IS("gcm")) return test_aead(IS("gcm"), b[0], b[1], b[2], b[3], b[4], b[5], num[6]);
    if (IS("aes")) {
        Aes a;
        aes_init(&a, b[0].p, (int)b[0].n * 8);
        aes_block(&a, b[1].p, out);
        aes_block_dec(&a, b[2].p, out + 16);
        return same(&b[2], out, 16) && same(&b[1], out + 16, 16);
    }
    if (IS("x25519")) {
        x25519(out, b[0].p, b[1].p);
        bool zero = true;
        for (int i = 0; i < 32; i++) zero = zero && !out[i];
        return same(&b[2], out, 32) && x25519_shared(out, b[0].p, b[1].p) == !zero;
    }
    if (IS("x25519pub")) { x25519_base(out, b[0].p); return same(&b[1], out, 32); }
    if (IS("ed25519")) {
        u8 pub[32], wrong[32] = {1};
        ed25519_public(pub, b[0].p);
        ed25519_sign(out, b[2].p, b[2].n, b[0].p, wrong); // does not trust the public key it is given
        if (!same(&b[1], pub, 32) || !same(&b[3], out, 64) || !ed25519_verify(out, b[2].p, b[2].n, pub)) return false;
        for (int i = 0; i < 64; i += 7) {
            out[i] ^= 4;
            if (ed25519_verify(out, b[2].p, b[2].n, pub)) return false;
            out[i] ^= 4;
        }
        return true;
    }
    if (IS("ed25519verify")) return b[2].n == 64 ? ed25519_verify(b[2].p, b[1].p, b[1].n, b[0].p) == num[3] : !num[3];
    Curve curve = num[0] == 384 ? EC_P384 : EC_P256;
    size_t size = num[0] == 384 ? 48 : 32;
    if (IS("ecdh")) {
        bool ok = ecdh(curve, out, b[1].p, b[2].p, b[2].n);
        return ok == num[4] && (ok ? same(&b[3], out, size) : untouched(out, size));
    }
    if (IS("ecpub")) return ec_public(curve, out, b[1].p) == num[3] && (!num[3] || same(&b[2], out, 1 + 2 * size));
    if (IS("ecsign")) { // the signature that RFC 6979 gives, or none
        Buf s = {0};
        bool ok = ecdsa_sign(curve, b[1].p, b[1].n, b[2].p, &s);
        ok = b[3].n ? ok && same(&b[3], s.p, s.n) && ec_public(curve, out, b[2].p) &&
                          ecdsa_verify(curve, b[1].p, b[1].n, out, 1 + 2 * size, (u8 *)s.p, s.n) : !ok && !s.n;
        buf_free(&s);
        return ok;
    }
    if (IS("ecverify")) return ecdsa_verify(curve, b[1].p, b[1].n, b[2].p, b[2].n, b[3].p, b[3].n) == num[4];
    if (IS("pkcs1")) return rsa_verify_pkcs1(b[0].p, b[0].n, b[1].p, b[1].n, (int)num[2], b[3].p, b[4].p, b[4].n) == num[5];
    if (IS("pss")) {
        bool ok = rsa_verify_pss_salt(b[0].p, b[0].n, b[1].p, b[1].n, (int)num[2], b[3].p, b[4].p, b[4].n, (int)num[5]) == num[6];
        if (!num[6]) return ok;
        return ok && rsa_verify_pss_salt(b[0].p, b[0].n, b[1].p, b[1].n, (int)num[2], b[3].p, b[4].p, b[4].n, -1) &&
               !rsa_verify_pss_salt(b[0].p, b[0].n, b[1].p, b[1].n, (int)num[2], b[3].p, b[4].p, b[4].n, (int)num[5] + 1) &&
               rsa_verify_pss(b[0].p, b[0].n, b[1].p, b[1].n, (int)num[2], b[3].p, b[4].p, b[4].n) == (num[5] == num[2] / 8);
    }
    if (IS("rsapublic")) return rsa_public(b[0].p, b[0].n, b[1].p, b[1].n, b[2].p, b[2].n, out) == num[4] &&
                                (num[4] ? same(&b[3], out, b[3].n) : untouched(out, sizeof out));
    if (IS("rsaprivate")) return rsa_private(b[0].p, b[0].n, b[1].p, b[1].n, b[2].p, b[2].n, out) == num[4] &&
                                 (num[4] ? same(&b[3], out, b[3].n) : untouched(out, sizeof out));
    if (IS("mod")) { // m, a < R, b < m, a b, a + b, a - b (the last two only where a < m)
        int n = (int)(b[0].n / 8);
        u64 m[BIG_MAX], x[BIG_MAX], y[BIG_MAX], z[BIG_MAX];
        Mod d;
        big_from_bytes(m, n, b[0].p, b[0].n);
        big_from_bytes(x, n, b[1].p, b[1].n);
        big_from_bytes(y, n, b[2].p, b[2].n);
        mod_init(&d, m, n);
        mont_mul(z, x, d.rr, d.m, d.inv, n);
        mont_mul(z, z, y, d.m, d.inv, n);
        big_to_bytes(out, b[0].n, z);
        if (!same(&b[3], out, b[0].n)) return false;
        if (!big_less(x, m, n)) return true;
        mod_add(z, x, y, d.m, n);
        big_to_bytes(out, b[0].n, z);
        if (!same(&b[4], out, b[0].n)) return false;
        mod_sub(z, x, y, d.m, n);
        big_to_bytes(out, b[0].n, z);
        return same(&b[5], out, b[0].n);
    }
    if (IS("fe")) { // the limbs of a and b as they are, then a b, a a, a - b, a + b, 1 / a modulo 2^255 - 19
        Fe x, y;
        words_le(x.v, b[0].p, 5);
        words_le(y.v, b[1].p, 5);
        Fe r[5] = {fe_mul(x, y), fe_square(x), fe_sub(x, y), fe_add(x, y), fe_invert(x)};
        for (int i = 0; i < 5; i++) {
            fe_store(out, r[i]);
            if (!same(&b[2 + i], out, 32)) return false;
        }
        return true;
    }
    if (IS("base64")) { // url?, bytes, text
        Buf t = {0}, back = {0};
        base64_encode(b[1].p, b[1].n, num[0], &t);
        bool ok = same(&b[2], t.p, t.n) && base64_decode(t.p, t.n, &back) && same(&b[1], back.p, back.n);
        buf_free(&t);
        buf_free(&back);
        return ok;
    }
    if (IS("unbase64")) { // text, bytes, right?
        Buf t = {0};
        bool ok = base64_decode((const char *)b[0].p, b[0].n, &t) == num[2] && same(&b[1], t.p, t.n);
        buf_free(&t);
        return ok;
    }
#ifdef MORE_FIELDS
    return MORE_FIELDS(op, f);
#else
    return false;
#endif
}

// Returns the number of lines that went wrong and adds to *count
static int run_vectors(const char *text, size_t size, const char *what, int *count) {
    int bad = 0, line = 0;
    for (const char *p = text, *end = text + size; p < end;) {
        const char *nl = memchr(p, '\n', (size_t)(end - p));
        if (!nl) nl = end;
        line++;
        if (p == nl || *p == '#') { p = nl + 1; continue; }
        char op[16] = "";
        Fields f = {0};
        for (int i = 0; p < nl; i++) {
            const char *stop = memchr(p, ' ', (size_t)(nl - p));
            if (!stop) stop = nl;
            if (!i) snprintf(op, sizeof op, "%.*s", (int)(stop - p), p);
            else if (f.n < COUNT(f.b)) {
                // Exactly as long as needed (and a NUL for passwords), so that the sanitizer sees every overrun
                Bytes *b = &f.b[f.n];
                size_t len = (size_t)(stop - p);
                b->n = *p == '-' && len == 1 ? 0 : len / 2;
                b->p = xmalloc(b->n + (!strcmp(op, "pbkdf2") || !b->n));
                if (!strcmp(op, "pbkdf2") || !b->n) b->p[b->n] = 0;
                for (size_t k = 0; k < b->n; k++) b->p[k] = (u8)(hex_digit(p[2 * k]) << 4 | hex_digit(p[2 * k + 1]));
                f.num[f.n++] = len < 12 ? strtol(p, NULL, 10) : 0;
            }
            p = stop + 1;
        }
        p = nl + 1;
        ++*count;
        if (!run_fields(op, &f)) bad++, printf("%s:%d: %s is wrong\n", what, line, op);
        for (int i = 0; i < f.n; i++) free(f.b[i].p);
    }
    return bad;
}
