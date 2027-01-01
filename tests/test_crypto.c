// uses: base/base.c crypto/hash.c crypto/base64.c crypto/aead.c crypto/rsa.c
// Published and generated vectors. With file names: runs those files instead (tests/crypto/check.sh).
#include "crypto/run_vectors.h"

static const char kept[] = {
#embed "crypto/vectors.txt"
};
static bool is(const u8 *got, size_t n, const char *hex) {
    for (size_t i = 0; i < n; i++) if ((hex_digit(hex[2 * i]) << 4 | hex_digit(hex[2 * i + 1])) != got[i]) return false;
    return true;
}
static int check(bool ok, const char *what) {
    if (!ok) printf("%s is wrong\n", what);
    return !ok;
}

// What does not fit on a line of vectors.txt
static int long_runs(void) {
    int bad = 0;
    u8 out[64], *a = xmalloc(1000000);
    memset(a, 'a', 1000000);
    Hash h; // FIPS 180: a million times "a", in uneven pieces
    for (int kind = 160; kind <= 512; kind += kind == 160 ? 96 : 128) {
        hash_init(&h, kind);
        for (size_t at = 0, step = 1; at < 1000000; at += step, step = step * 3 % 1009) {
            step = MIN(step, 1000000 - at);
            hash_add(&h, a + at, step);
        }
        size_t n = (size_t)hash_end(&h, out);
        bad += check(is(out, n, kind == 160 ? "34aa973cd4c4daa4f61eeb2bdbad27316534016f" :
                                kind == 256 ? "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0" :
                                kind == 384 ? "9d0e1809716474cb086e834e310a4a1ced149e9c00f248527972cec5704c2a5b07b8b3dc38ecc4ebae97ddd87f3d8985" :
                                "e718483d0ce769644e2e42c7bc15b4638e1f98b13b2044285632a803afa973eb"
                                "de0ff244877ea60a4cb0432ce577c31beb009c5c2c49aa2e4eadb217ad8cc09b"), "a million times a");
    }
    free(a);
    u8 k[32] = {9}, u[32] = {9}, r[32]; // RFC 7748, 5.2: the result is the next scalar
    for (int i = 0; i < 1000; i++) {
        x25519(r, k, u);
        memcpy(u, k, 32);
        memcpy(k, r, 32);
        if (!i) bad += check(is(k, 32, "422c8e7a6227d7bca1350b3e2bb7279f7897b87bb6854b783c60e80311ae3079"), "x25519 once");
    }
    return bad + check(is(k, 32, "684cf59ba83309552800ef566f2f4d3c1c3887c49360e3875f2eb94d99532c51"), "x25519 a thousand times");
}
static int small_things(void) {
    int bad = 0;
    u8 a[40] = {0}, b[40] = {0};
    bad += check(ct_equal(a, b, 40) && ct_equal(a, b, 0), "ct_equal");
    for (int i = 0; i < 320; i++) {
        b[i / 8] ^= (u8)(1 << i % 8);
        if (ct_equal(a, b, 40)) bad += check(false, "ct_equal of different things");
        b[i / 8] = 0;
    }
    // Nothing at all, given as NULL
    u8 out[64], tag[16];
    Aes aes;
    aes_init(&aes, a, 128);
    chapoly_seal(a, a, NULL, 0, NULL, 0, NULL, tag);
    bad += check(chapoly_open(a, a, NULL, 0, NULL, 0, tag, NULL), "chapoly of nothing");
    aes_gcm_seal(&aes, a, NULL, 0, NULL, 0, NULL, tag);
    bad += check(is(tag, 16, "58e2fccefa7e3061367f1d57a4e7455a") && aes_gcm_open(&aes, a, NULL, 0, NULL, 0, tag, NULL), "gcm of nothing");
    sha256(NULL, 0, out);
    bad += check(is(out, 32, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"), "sha256 of nothing");
    hmac(256, NULL, 0, NULL, 0, out);
    bad += check(is(out, 32, "b613679a0814d9ec772f95d778c35fc5ff1697c493715653c6c712144292c5ad"), "hmac of nothing");
    ed25519_public(a, b);
    ed25519_sign(out, NULL, 0, b, a);
    bad += check(ed25519_verify(out, NULL, 0, a), "ed25519 of nothing");
    bad += check(!ecdsa_verify(EC_P256, NULL, 0, NULL, 0, NULL, 0) && !rsa_verify_pkcs1(NULL, 0, NULL, 0, 256, out, NULL, 0), "no key at all");
    for (int c = 0; c < 256; c++) { // every character on its own
        char t[4] = {'A', 'A', 'A', (char)c};
        const char *all = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/", *at = c ? strchr(all, c) : NULL;
        int want = at ? (int)(at - all) : c == '-' ? 62 : c == '_' ? 63 : -1;
        Buf o = {0};
        bool ok = base64_decode(t, 4, &o);
        if (want >= 0 ? !ok || o.n != 3 || (u8)o.p[2] != want : ok && !strchr("=\t\n\v\f\r ", c)) bad += check(false, "a base64 character");
        buf_free(&o);
    }
    return bad;
}
// Random signatures and points must never be taken, and nothing may be read past the end
static int noise(void) {
    int bad = 0;
    u8 scalar[48] = {1, 2, 3}, point[97], hash[32] = {5};
    for (int c = 0; c < 2; c++) {
        size_t pn = c ? 97 : 65;
        Buf sig = {0};
        ec_public((Curve)c, point, scalar);
        ecdsa_sign((Curve)c, hash, 32, scalar, &sig);
        for (size_t cut = 0; cut < sig.n; cut++) {
            u8 *exact = xmalloc(cut), *p = xmalloc(pn);
            memcpy(exact, sig.p, cut);
            memcpy(p, point, pn);
            if (ecdsa_verify((Curve)c, hash, 32, p, pn, exact, cut)) bad += check(false, "a signature cut short");
            free(exact);
            free(p);
        }
        for (size_t i = 0; i < sig.n; i++) {
            sig.p[i] ^= (char)(1 << i % 8);
            if (ecdsa_verify((Curve)c, hash, 32, point, pn, (u8 *)sig.p, sig.n)) bad += check(false, "a changed signature");
            sig.p[i] ^= (char)(1 << i % 8);
        }
        buf_free(&sig);
    }
    return bad;
}

static int base64_long(void) { // written in rows of 64 letters: as one letter after the other gives it, for every length
    static const char AB[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789";
    u8 in[1000];
    u32 r = 9;
    int bad = 0;
    for (size_t i = 0; i < sizeof in; i++) r = r * 1103515245u + 12345u, in[i] = (u8)(r >> 16);
    for (int url = 0; url < 2; url++) for (size_t n = 0; n <= sizeof in; n++) {
        Buf is = {0}, want = {0};
        base64_encode(in, n, url, &is);
        for (size_t i = 0; i < n; i += 3) {
            const size_t have = n - i < 3 ? n - i : 3;
            const u32 v = (u32)in[i] << 16 | (have > 1 ? (u32)in[i + 1] << 8 : 0) | (have > 2 ? in[i + 2] : 0);
            for (size_t j = 0; j < 4; j++) { const u32 x = v >> (18 - 6 * j) & 63; if (j <= have) buf_ch(&want, x < 62 ? AB[x] : url ? "-_"[x - 62] : "+/"[x - 62]); else if (!url) buf_ch(&want, '='); }
        }
        if (is.n != want.n || (is.n && memcmp(is.p, want.p, is.n))) bad++;
        buf_free(&is), buf_free(&want);
    }
    return check(!bad, "base64 of every length");
}
int main(int argc, char **argv) {
    int bad = 0, count = 0;
    if (argc < 2) bad = run_vectors(kept, sizeof kept, "vectors.txt", &count) + long_runs() + small_things() + base64_long() + noise();
    for (int i = 1; i < argc; i++) {
        Buf b = {0};
        if (!read_file(argv[i], &b)) die("cannot read %s", argv[i]);
        bad += run_vectors(b.p, b.n, argv[i], &count);
        buf_free(&b);
    }
    printf("%d vectors, %d wrong\n", count, bad);
    return bad || !count;
}
