// uses: base/base.c crypto/hash.c crypto/base64.c crypto/aead.c crypto/rsa.c
// Published vectors for what only OpenPGP and S/MIME use, and those of NIST for everything. With file
// names: runs those files instead (tests/crypto/make_public.py writes them).
#define ct_is_zero prim_is_zero // both files have one, and both have Bytes
#define Bytes PrimBytes
#include "../src/pim/pgp_prim.c"
#undef Bytes
#undef ct_is_zero
#define MORE_FIELDS prim_fields
#include "crypto/run_vectors.h"

static const char kept[] = {
#embed "crypto/published.txt"
};

static bool cbc(const Aes *a, const u8 *iv, Bytes msg, Bytes ct, bool good) {
    Buf b = {0};
    buf_str(&b, "before"); // what is there already stays
    bool ok = pgp_cbc_decrypt(a, iv, ct.p, ct.n, &b) == good && b.n == 6 + (good ? msg.n : 0) && !memcmp(b.p, "before", 6) && (!good || !msg.n || !memcmp(b.p + 6, msg.p, msg.n));
    b.n = 0;
    if (good) { pgp_cbc_encrypt(a, iv, msg.p, msg.n, &b); ok = ok && same(&ct, b.p, b.n); }
    buf_free(&b);
    return ok;
}
// The right length opens it and no other does; a bad one opens at no length
static bool unpad_all(int kind, int mgf, const u8 *em, size_t k, Bytes msg, bool good) {
    u8 out[1024];
    for (size_t n = 0; n <= k; n++) {
        u32 got = kind ? pgp_rsa_unpad_oaep(kind, mgf, em, k, out, n) : pgp_rsa_unpad_pkcs1(em, k, out, n);
        if (got != (good && n == msg.n ? ~0u : 0u)) return false;
        if (got && n && memcmp(out, msg.p, n)) return false;
        for (size_t i = 0; !got && i < n; i++) if (out[i]) return false; // nothing of it is given out
    }
    return true;
}
static bool prim_fields(const char *op, Fields *f) {
    Bytes *b = f->b;
    long *num = f->num;
    u8 out[1100], tag[16];
    Aes a;
    if (IS("hmacis")) { // key, message, code (may be cut), right?
        hmac((int)num[0], b[1].p, b[1].n, b[2].p, b[2].n, out);
        return ct_equal(out, b[3].p, b[3].n) == num[4];
    }
    if (IS("monte")) { // SHAVS, 6.4: seed, how many, the first and the last
        size_t n = (size_t)num[0] / 8;
        u8 m[3][64];
        bool ok = b[1].n == n;
        for (int j = 0; ok && j < num[2]; j++) {
            for (int i = 0; i < 3; i++) memcpy(m[i], j ? m[2] : b[1].p, n);
            for (int i = 3; i < 1003; i++) {
                Hash h;
                hash_init(&h, (int)num[0]);
                for (int k = 0; k < 3; k++) hash_add(&h, m[k], n);
                memcpy(m[0], m[1], n);
                memcpy(m[1], m[2], n);
                hash_end(&h, m[2]);
            }
            if (!j) ok = same(&b[3], m[2], n);
        }
        return ok && same(&b[4], m[2], n);
    }
    if (IS("pbkdf2k")) {
        pgp_pbkdf2((int)num[0], b[1].p, b[1].n, b[2].p, b[2].n, (u32)num[3], out, b[4].n);
        return same(&b[4], out, b[4].n);
    }
    if (IS("pbes2")) { // hash, bits, passphrase, salt, rounds, iv, message, ciphertext, right?
        pgp_pbkdf2((int)num[0], b[2].p, b[2].n, b[3].p, b[3].n, (u32)num[4], out, (size_t)num[1] / 8);
        aes_init(&a, out, (int)num[1]);
        return cbc(&a, b[5].p, b[6], b[7], num[8]);
    }
    if (IS("rsasign")) { // n, d, hash, digest, signature
        PrimBytes n = {b[0].p, b[0].n};
        while (n.n && !*n.p) n.p++, n.n--;
        return pgp_rsa_sign_pkcs1(n, (PrimBytes){b[1].p, b[1].n}, (int)num[2], b[3].p, out) == (num[2] != 160) && (num[2] == 160 || same(&b[4], out, n.n));
    }
    if (IS("rsaes") || IS("oaep")) { // n, d, hashes for oaep, ciphertext, message, right?
        int at = IS("oaep") ? 4 : 2;
        size_t k = b[0].n;
        for (const u8 *p = b[0].p; k && !*p; p++) k--;
        if (b[at].n != k || !rsa_private(b[0].p, b[0].n, b[1].p, b[1].n, b[at].p, b[at].n, out)) return !num[at + 2];
        return unpad_all(at == 4 ? (int)num[2] : 0, at == 4 ? (int)num[3] : 0, out, k, b[at + 1], num[at + 2]);
    }
    if (IS("des3")) { // key, iv (none: ECB), message, ciphertext; no padding
        u64 ks[3][16], prev = b[1].n ? load64(b[1].p) : 0;
        for (int i = 0; i < 3; i++) des_keys(b[0].p + 8 * i, ks[i]);
        for (size_t i = 0; i < b[3].n; i += 8) {
            store64(out + i, prev ^ des(ks[0], des(ks[1], des(ks[2], load64(b[3].p + i), true), false), true));
            if (b[1].n) prev = load64(b[3].p + i);
        }
        return same(&b[2], out, b[3].n);
    }
    aes_init(&a, b[0].p, (int)b[0].n * 8); // from here on all begin with the key of AES
    if (IS("cbc")) return cbc(&a, b[1].p, b[2], b[3], num[4]);
    if (IS("eax")) { // iv, aad, message, ciphertext, code, right?
        memset(out, 0xA5, sizeof out);
        bool ok = pgp_aead_open(AEAD_EAX, &a, b[1].p, b[2].p, b[2].n, b[4].p, b[4].n, b[5].p, out) == num[6];
        if (!num[6]) return ok && untouched(out, sizeof out);
        ok = ok && same(&b[3], out, b[4].n);
        pgp_aead_seal(AEAD_EAX, &a, b[1].p, b[2].p, b[2].n, b[3].p, b[3].n, out, tag);
        return ok && same(&b[4], out, b[3].n) && same(&b[5], tag, 16);
    }
    if (IS("wrap")) { // message, wrapped, right?
        bool ok = pgp_key_unwrap(&a, b[2].p, b[2].n, out) == num[3];
        if (!num[3]) return ok;
        ok = ok && same(&b[1], out, b[1].n);
        pgp_key_wrap(&a, b[1].p, b[1].n, out);
        return ok && same(&b[2], out, b[2].n);
    }
    if (IS("ecb")) { // iv (none), message, ciphertext
        for (size_t i = 0; i < b[2].n; i += 16) {
            aes_block(&a, b[2].p + i, out);
            aes_block_dec(&a, b[3].p + i, tag);
            if (memcmp(out, b[3].p + i, 16) || memcmp(tag, b[2].p + i, 16)) return false;
        }
        return true;
    }
    if (IS("cfb")) {
        pgp_cfb_encrypt(&a, b[1].p, b[2].p, out, b[2].n);
        if (!same(&b[3], out, b[2].n)) return false;
        pgp_cfb_decrypt(&a, b[1].p, b[3].p, out, b[3].n);
        return same(&b[2], out, b[3].n);
    }
    if (IS("cbcraw")) { // without padding: the blocks before it, and with the padding cut off again
        Buf t = {0};
        pgp_cbc_encrypt(&a, b[1].p, b[2].p, b[2].n, &t);
        bool ok = t.n == b[3].n + 16 && !memcmp(t.p, b[3].p, b[3].n), back;
        Buf d = {0};
        back = pgp_cbc_decrypt(&a, b[1].p, (u8 *)t.p, t.n, &d) && same(&b[2], d.p, d.n);
        buf_free(&t);
        buf_free(&d);
        return ok && back;
    }
    return false;
}

int main(int argc, char **argv) {
    int bad = 0, count = 0;
    if (argc < 2) bad = run_vectors(kept, sizeof kept, "published.txt", &count);
    for (int i = 1; i < argc; i++) {
        Buf b = {0};
        if (!read_file(argv[i], &b)) die("cannot read %s", argv[i]);
        bad += run_vectors(b.p, b.n, argv[i], &count);
        buf_free(&b);
    }
    printf("%d vectors, %d wrong\n", count, bad);
    return bad || !count;
}
