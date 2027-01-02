// uses: base/base.c
// What constant time needs first, checked with valgrind: secrets are marked as not initialised, and memcheck
// then complains about every branch and every address that depends on one. It does not see
// instructions that are slow for some values; the code has no division by or of a secret.
#include "base/base.h"
#include <sys/wait.h>
#include <unistd.h>

#if (defined __x86_64__ || defined __aarch64__) && !defined __SANITIZE_ADDRESS__
// Valgrind's own way in: rotations that do nothing, then an exchange that does nothing
static u64 ask(u64 what, const void *p, u64 n) {
    volatile u64 args[6] = {what, (u64)p, n, 0, 0, 0};
#ifdef __aarch64__
    register u64 r __asm__("x3") = 0;
    register volatile u64 *a __asm__("x4") = args;
    __asm__ volatile("ror x12, x12, #3\n ror x12, x12, #13\n ror x12, x12, #51\n ror x12, x12, #61\n orr x10, x10, x10" : "+r"(r) : "r"(a) : "cc", "memory");
#else
    u64 r = 0;
    __asm__ volatile("rolq $3, %%rdi; rolq $13, %%rdi; rolq $61, %%rdi; rolq $51, %%rdi; xchgq %%rbx, %%rbx"
                     : "=d"(r) : "a"(args), "0"(r) : "cc", "memory");
#endif
    return r;
}
static void secret(void *p, size_t n) { ask(0x4d430001, p, n); }
static void public(const void *p, size_t n) { ask(0x4d430002, p, n); }
#define CT_PUBLIC(p, n) public(p, n)

static void secret_random(void *p, size_t n) {
    random_bytes(p, n);
    secret(p, n);
}
#define random_bytes secret_random // for the blinding
#include "../src/crypto/hash.c"
#include "../src/crypto/base64.c"
#include "../src/crypto/curve.c"
#include "../src/crypto/rsa.c"
#undef random_bytes
// Both versions of AES and ChaCha20
#include "../src/crypto/aead.c"
// What OpenPGP and S/MIME add. Not asked: Triple DES (tables, only for old files), Argon2id (looks where the passphrase
// tells it, by design), and the padding of CBC, whose length comes out in any case
#define ct_is_zero prim_is_zero
#include "../src/pim/pgp_prim.c"
#undef ct_is_zero

// Made for this test
static const u8 N[128] = {
    0xdf, 0xf9, 0x50, 0x1e, 0x50, 0xf9, 0x19, 0xd2, 0xcf, 0xea, 0x3c, 0x08, 0x6f, 0x7d, 0xcc, 0x20, 0x4c, 0xfc, 0xe0, 0xfe,
    0x32, 0x10, 0x4f, 0x37, 0xbd, 0x9b, 0x7a, 0x1d, 0xdf, 0xbf, 0x82, 0x34, 0xa6, 0x7d, 0xcf, 0x4d, 0x5a, 0x99, 0x2c, 0xd5,
    0xc2, 0x47, 0x36, 0xbe, 0x8e, 0x54, 0x7a, 0xcb, 0x4d, 0xbc, 0xa6, 0xda, 0xc5, 0x40, 0x7f, 0x65, 0x58, 0xb4, 0xfe, 0x5c,
    0x7a, 0x07, 0xdf, 0x24, 0x73, 0x79, 0xbf, 0xaa, 0xc2, 0xc0, 0x5d, 0x7b, 0x89, 0x42, 0xbb, 0x20, 0xfb, 0x0c, 0x03, 0x14,
    0x6b, 0x08, 0xa8, 0xbe, 0xe4, 0xc1, 0x5a, 0x38, 0xb4, 0x53, 0x6d, 0xa0, 0xa3, 0x29, 0xa9, 0x70, 0x30, 0x3a, 0x9c, 0xae,
    0x18, 0x89, 0x73, 0x78, 0xbe, 0x3f, 0xf2, 0xc9, 0xaa, 0x09, 0x10, 0xf0, 0x17, 0xd2, 0x6f, 0x4f, 0x89, 0x01, 0x5f, 0x26,
    0xbe, 0xba, 0x1a, 0xe5, 0xfe, 0x2b, 0x36, 0xcd,
};
static const u8 D[128] = {
    0x14, 0x70, 0xaf, 0x54, 0x24, 0xf5, 0xa6, 0xda, 0xab, 0x68, 0xe8, 0x13, 0xa9, 0x01, 0x25, 0x08, 0xe9, 0x9d, 0xc6, 0x76,
    0xcc, 0x60, 0xda, 0xa9, 0xee, 0x9e, 0xea, 0xd5, 0x21, 0x1f, 0x5c, 0x25, 0xab, 0xf0, 0x1d, 0x64, 0x24, 0xd9, 0x87, 0xd2,
    0xf6, 0x49, 0x03, 0x80, 0xfe, 0x82, 0x4d, 0x36, 0x92, 0xa0, 0x9d, 0xe5, 0xa7, 0x4c, 0xcc, 0x93, 0x96, 0x35, 0xe6, 0x64,
    0xd0, 0x2a, 0x39, 0xbd, 0xf1, 0x23, 0x6c, 0x13, 0x2a, 0x38, 0x55, 0x03, 0xec, 0xf5, 0x28, 0xb3, 0x14, 0x02, 0x51, 0x58,
    0x39, 0xce, 0x29, 0xdf, 0x4f, 0xce, 0xbd, 0xf7, 0x0d, 0x1a, 0xbf, 0xdd, 0xee, 0x87, 0x02, 0xf8, 0x1e, 0x22, 0xe0, 0xf1,
    0x40, 0x83, 0x8f, 0x1c, 0xaa, 0xb9, 0x4c, 0x5c, 0x97, 0xf4, 0xcd, 0xa9, 0xe0, 0x2b, 0x20, 0x1a, 0x2c, 0xc7, 0x60, 0xc9,
    0xba, 0x47, 0xba, 0x85, 0xbd, 0x54, 0x05, 0x8d,
};
static const char *const names[] = {"hash", "hmac, hkdf, pbkdf2", "base64", "chacha20-poly1305", "aes-gcm", "aes-gcm, bitsliced",
                                    "x25519", "ed25519", "p-256", "p-384", "rsa", "rsa, another exponent", "rsa padding", "eax, ocb, cfb", "key wrap", "pbkdf2, pkcs #12"};

static void with_cipher(bool sliced) {
    u8 key[32] = {1}, msg[700] = {2}, ct[700], tag[16], back[700];
    for (int bits = 128; bits <= 256; bits += 64) {
        Aes a;
        secret(key, sizeof key);
        secret(msg, sizeof msg);
        aes_init(&a, key, bits);
        public(&a.rounds, sizeof a.rounds);
        if (sliced) {
            Plane keys[15][8], s[8] = {};
            u8 block[16] = {3};
            slice_keys(&a, keys);
            memcpy(s, msg, sizeof s);
            sliced_encrypt(&a, keys, s);
            sliced_decrypt(&a, keys, s);
            sliced_ctr(&a, block, msg, ct, sizeof msg);
            G g = {load64be(key), load64be(key + 8)};
            g = g_mul(g, g);
            continue;
        }
        aes_block(&a, msg, ct);
        aes_block_dec(&a, ct, back);
        aes_gcm_seal(&a, (const u8[12]){7}, "aad", 3, msg, sizeof msg, ct, tag);
        public(ct, sizeof ct);
        public(tag, sizeof tag);
        if (!aes_gcm_open(&a, (const u8[12]){7}, "aad", 3, ct, sizeof ct, tag, back)) die("gcm");
    }
}
static void with_curve(Curve c) {
    u8 d[48] = {1, 2, 3}, point[97], out[48], hash[32] = {4};
    size_t pn = c == EC_P256 ? 65 : 97;
    Buf sig = {0};
    secret(d, sizeof d);
    if (!ec_public(c, point, d)) die("ec_public");
    public(point, sizeof point);
    if (!ecdh(c, out, d, point, pn) || !ecdsa_sign(c, hash, 32, d, &sig)) die("curve");
    public(sig.p, sig.n);
    if (!ecdsa_verify(c, hash, 32, point, pn, (u8 *)sig.p, sig.n)) die("ecdsa_verify");
    buf_free(&sig);
}
static void with_rsa(bool other) {
    u8 d[128], in[128] = {0, 1, 2}, out[128], back[128];
    memcpy(d, D, 128);
    if (other) d[100] ^= 16; // no longer the exponent that belongs to 65537
    secret(d, sizeof d);
    if (!rsa_private(N, 128, d, 128, in, 128, out)) die("rsa_private");
    public(out, sizeof out);
    if (!rsa_public(N, 128, (const u8[]){1, 0, 1}, 3, out, 128, back) || !memcmp(in, back, 128) == other) die("rsa");
}
static void run(int which) {
    u8 key[32] = {9}, msg[300] = {8}, out[512], tag[16], pub[32], sig[64];
    secret(key, sizeof key);
    secret(msg, sizeof msg);
    Buf b = {0}, raw = {0};
    switch (which) {
    case 0:
        for (int kind = 160; kind <= 512; kind += kind == 160 ? 96 : 128) {
            Hash h;
            hash_init(&h, kind);
            hash_add(&h, msg, 77);
            hash_add(&h, msg, sizeof msg);
            hash_end(&h, out);
        }
        break;
    case 1:
        hmac(384, msg, 200, msg, sizeof msg, out);
        hkdf_extract(256, key, 32, msg, 32, out);
        hkdf_expand(256, out, "info", 4, out + 64, 100);
        memcpy(out + 200, "a password", 11); // strlen has to look at it, so it is not marked
        pbkdf2_sha256((const char *)out + 200, key, 16, 3, out, 40);
        break;
    case 2: // the letters are secret, the length is not
        base64_encode(msg, 100, false, &b);
        base64_encode(msg, 100, true, &b);
        base64_decode(b.p, 136, &raw);
        break;
    case 3:
        u32 state[16];
        chacha_state(state, key, 0, (const u8[12]){1});
        chacha_plain(state, msg, out, sizeof msg);
        chapoly_seal(key, (const u8[12]){1}, "aad", 3, msg, sizeof msg, out, tag);
        public(out, sizeof msg);
        public(tag, sizeof tag);
        if (!chapoly_open(key, (const u8[12]){1}, "aad", 3, out, sizeof msg, tag, msg)) die("chapoly");
        break;
    case 4:
#ifdef X86
        if (!has_aesni())
#endif
            puts("(no AES instructions here: the next line is the bitsliced code again)");
        [[fallthrough]];
    case 5: with_cipher(which == 5); break;
    case 6:
        x25519_base(pub, key);
        x25519_shared(out, key, pub);
        break;
    case 7:
        ed25519_public(pub, key);
        ed25519_sign(sig, "message", 7, key, pub);
        public(pub, 32);
        public(sig, 64);
        if (!ed25519_verify(sig, "message", 7, pub)) die("ed25519");
        break;
    case 8: with_curve(EC_P256); break;
    case 9: with_curve(EC_P384); break;
    case 10: case 11: with_rsa(which == 11); break;
    case 12: // whether it was right may only be known from what is given back, which nobody looks at here
        for (int k = 0; k < 3; k++) {
            u8 em[256] = {0, 2, 9, 9, 9, 9, 9, 9, 9, 9, 9};
            em[k == 1 ? 1 : 255] ^= 1;
            memset(em + 11, 7, 200);
            secret(em, sizeof em);
            pgp_rsa_unpad_pkcs1(em, sizeof em, out, 32);
            pgp_rsa_unpad_oaep(256, 160, em, sizeof em, out, 32);
        }
        break;
    case 13:
        for (int alg = AEAD_EAX; alg <= AEAD_OCB; alg++) {
            Aes a;
            aes_init(&a, key, 256);
            public(&a.rounds, sizeof a.rounds);
            pgp_aead_seal(alg, &a, (const u8[16]){1}, "aad", 3, msg, sizeof msg, out, tag);
            public(out, sizeof msg);
            public(tag, sizeof tag);
            if (!pgp_aead_open(alg, &a, (const u8[16]){1}, "aad", 3, out, sizeof msg, tag, msg)) die("aead");
            pgp_cfb_encrypt(&a, (const u8[16]){1}, msg, out, sizeof msg);
            pgp_cfb_decrypt(&a, (const u8[16]){1}, out, msg, sizeof msg);
        }
        break;
    case 14:
        Aes kek;
        aes_init(&kek, key, 256);
        public(&kek.rounds, sizeof kek.rounds);
        pgp_key_wrap(&kek, msg, 32, out);
        public(out, 40);
        if (!pgp_key_unwrap(&kek, out, 40, out)) die("unwrap");
        out[3] ^= 1;
        pgp_key_unwrap(&kek, out, 40, out);
        break;
    case 15:
        pgp_pbkdf2(384, msg, 20, (const u8 *)"salt", 4, 3, out, 60);
        pgp_pkcs12_kdf(160, 1, msg, 20, (const u8 *)"salt", 4, 3, out, 60);
        break;
    default: // a leak on purpose, to know that the method sees one
        volatile char seen = 0;
        if (which == 101) seen = "ab"[key[0] & 1];
        else if (key[0] & 1) seen = 1;
        (void)seen;
    }
    buf_free(&b);
    buf_free(&raw);
}
static int under_valgrind(char *self, int which, bool quiet) {
    char number[16];
    snprintf(number, sizeof number, "%d", which);
    pid_t child = fork();
    if (!child) {
        execlp("valgrind", "valgrind", "-q", "--error-exitcode=9", quiet ? "--log-file=/dev/null" : "--log-fd=1", self, number, NULL);
        _exit(77);
    }
    int status = 0;
    if (child < 0 || waitpid(child, &status, 0) != child) return 1; // nobody has looked
    return WIFEXITED(status) ? WEXITSTATUS(status) : 1;
}
int main(int argc, char **argv) {
    if (argc > 1) { run(atoi(argv[1])); return 0; }
    int bad = 0, leak = under_valgrind(argv[0], 100, true);
    if (leak == 77) { puts("valgrind is not there, and without it nothing is checked"); return 1; }
    if (leak != 9 || under_valgrind(argv[0], 101, true) != 9) { puts("valgrind does not see a leak made on purpose"); return 1; }
    for (int i = 0; i < COUNT(names); i++) {
        int r = under_valgrind(argv[0], i, false);
        if (r) bad++;
        printf("%s: %s\n", names[i], r ? "a branch or an address depends on a secret, or it failed" : "no branch and no address depends on a secret");
    }
    return bad != 0;
}
#else
int main(void) { puts("skipped: needs x86-64 or aarch64, without sanitizers"); return 0; }
#endif
