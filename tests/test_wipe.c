// uses: base/base.c crypto/*.c sys/tpm.c
// Nothing of a key, a passphrase or a shared secret stays on the stack or in memory that was given back (tests/crypto/left.h)
#include "crypto/crypto.h"
#include "crypto/left.h"
#include "sys/tpm.h"
#include <pthread.h>
#include <sys/socket.h>
#include <sys/un.h>

static u8 key[32], key16[16], nonce[16], msg[3000], tag[16], point[97], scalar[48], pub[32], big[256];
static Buf out;
static u8 res[4096], nonce32[32];
static Aes aes;
static bool ok;

// The security chip, played by a thread: one question for a key, one for its answer, one to forget it
static u8 chip_says[32];
static bool chip_short; // its answer is not one we can use
static void *chip(void *listener) {
    for (int c; (c = accept((int)(intptr_t)listener, NULL, NULL)) >= 0; close(c)) {
        u8 q[1000], a[48] = {0x80, 1};
        while (read(c, q, sizeof q) >= 10) {
            const int n = q[8] == 1 && q[9] == 0x31 ? 14 : q[8] == 1 && q[9] == 0x55 ? 48 : 10;
            memset(a + 2, 0, sizeof a - 2);
            a[5] = (u8)n;
            if (n == 48) a[15] = chip_short ? 31 : 32, memcpy(a + 16, chip_says, 32);
            if (write(c, a, (size_t)n) != n) break;
        }
        explicit_bzero(a, sizeof a);
    }
    return NULL;
}
static void c_tpm(void) { ok = tpm_derive(nonce32, res) == TPM_OK; }

static void prove_empty(void) { }
static void leaky(void) { u8 k[600]; memcpy(k, key, 32); __asm__("" : : "r"(k) : "memory"); } // deep enough that the way back does not write over it
static void leaky_heap(void) { u8 *k = malloc(32); memcpy(k, key, 32); __asm__("" : : "r"(k) : "memory"); free(k); }

static void c_chacha(void) { chacha20(key, 1, nonce, msg, res, 700); }
static void c_chapoly(void) { chapoly_seal(key, nonce, "aad", 3, msg, 700, res, tag); ok = chapoly_open(key, nonce, "aad", 3, res, 700, tag, res); }
static void c_aes_init(void) { aes_init(&aes, key, 256); }
static void c_aes_block(void) { aes_block(&aes, msg, res); aes_block_dec(&aes, res, res); }
static void c_gcm(void) { aes_gcm_seal(&aes, nonce, "aad", 3, msg, 700, res, tag); ok = aes_gcm_open(&aes, nonce, "aad", 3, res, 700, tag, res); }
static void c_hmac(void) { hmac(256, key, 32, msg, 100, res); hmac(512, key, 32, msg, 300, res); }
static void c_hash(void) { sha256(key, 32, res); sha512(key, 32, res); Hash h; hash_init(&h, 160); hash_add(&h, key, 32); hash_end(&h, res); }
static void c_hkdf(void) { hkdf_extract(256, msg, 32, key, 32, res); hkdf_expand(256, key, "info", 4, res, 80); hkdf_expand(384, big, "info", 4, res, 80); }
static void c_pbkdf2(void) { pbkdf2_sha256("correct horse battery", nonce, 16, 3, res, 40); }
static void c_x25519(void) { x25519_base(res, key); ok = x25519_shared(res + 64, key, pub); }
static void c_ed25519(void) { ed25519_public(res, key); ed25519_sign(res + 32, msg, 100, key, res); }
static void c_p256(void) { ok = ec_public(EC_P256, res, scalar) && ecdh(EC_P256, res + 100, scalar, point, 65); }
static void c_p384(void) { ok = ec_public(EC_P384, res, scalar) && ecdh(EC_P384, res + 100, scalar, res, 97); }
static void c_ecdsa(void) { out.n = 0; ok = ecdsa_sign(EC_P256, msg, 32, scalar, &out) && ecdsa_sign(EC_P384, msg, 48, scalar, &out); }
static void c_base64(void) { Buf b = {.secret = true}, d = {.secret = true}; base64_encode(big, 100, false, &b); base64_decode(b.p, b.n, &d); buf_free(&b); buf_free(&d); }
static void c_rsa(void) { ok = rsa_private(big, 256, scalar, 48, msg + 1, 200, res); }

int main(void) {
    random_bytes(key, 32); random_bytes(key16, 16); random_bytes(nonce, 16); random_bytes(msg, sizeof msg); random_bytes(scalar, 48); random_bytes(big, 256); random_bytes(pub, 32);
    scalar[0] = 0x7F;
    big[0] |= 128; big[255] |= 1;
    ec_public(EC_P256, point, scalar);
    left_secret("key", key, 32);
    left_case("(nothing)", prove_empty, NULL);
    if (left_bad) die("sees what is not there");
    left_case("(on purpose)", leaky, NULL);
    left_case("(on purpose)", leaky_heap, NULL);
#ifndef __SANITIZE_ADDRESS__
    if (left_bad != 2) die("does not see what was left on purpose");
#endif
    left_bad = 0;

    left_case("chacha20", c_chacha, NULL);
    left_case("chapoly", c_chapoly, NULL);
    u8 stream[768] = {0}, zero[768] = {0};
    chacha20(key, 0, nonce, zero, stream, 768);
    left_secret("poly key, stream", stream, 764);
    left_case("chapoly, its stream", c_chapoly, NULL);
    left_forget();
    aes_init(&aes, key, 256);
    left_secret("key", key, 32); left_secret("round keys", aes.rk, 240);
    left_case("aes_init", c_aes_init, NULL);
    left_case("aes_block", c_aes_block, NULL);
    u8 h[16] = {0}; aes_block(&aes, h, h);
    left_secret("hash key of gcm", h, 16);
    left_case("gcm", c_gcm, NULL);
    left_case("hash", c_hash, NULL); left_case("hmac", c_hmac, NULL);
    left_secret("other key", big, 48);
    left_case("hkdf", c_hkdf, NULL);
    left_secret("passphrase", "correct horse battery", 21);
    left_case("pbkdf2", c_pbkdf2, NULL);
    x25519_shared(res, key, pub); left_secret("shared", res, 32);
    left_case("x25519", c_x25519, NULL);
    sha512(key, 32, res); left_secret("ed25519 halves", res, 64);
    left_case("ed25519", c_ed25519, NULL);
    left_secret("scalar", scalar, 32); left_secret("scalar 384", scalar, 48);
    ecdh(EC_P256, res, scalar, point, 65); left_secret("shared", res, 32);
    left_case("p-256", c_p256, NULL);
    left_case("p-384", c_p384, NULL);
    left_case("ecdsa", c_ecdsa, NULL);
    left_forget();
    rsa_private(big, 256, scalar, 48, msg + 1, 200, res); left_secret("exponent", scalar, 48); left_secret("opened", res, 256);
    left_case("rsa", c_rsa, NULL);
    left_forget();
    left_secret("base64 bytes", big, 100);
    out.n = 0; base64_encode(big, 100, false, &out); left_secret("base64 text", out.p, out.n);
    left_case("base64", c_base64, NULL);
    left_forget();
    char dir[] = "/tmp/fosta-wipe-XXXXXX";
    struct sockaddr_un at = {.sun_family = AF_UNIX};
    if (!mkdtemp(dir)) return 1;
    snprintf(at.sun_path, sizeof at.sun_path, "%s/chip", dir);
    const int listener = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    pthread_t t;
    if (bind(listener, (struct sockaddr *)&at, sizeof at) || listen(listener, 5) || pthread_create(&t, NULL, chip, (void *)(intptr_t)listener)) die("no chip");
    secret_tpm_path = at.sun_path;
    random_bytes(chip_says, 32); random_bytes(nonce32, 32);
    left_secret("answer of the chip", chip_says, 32);
    left_case("tpm", c_tpm, NULL);
    if (!ok || memcmp(res, chip_says, 32)) die("the chip was not asked");
    chip_short = true;
    left_case("tpm, a useless answer", c_tpm, NULL);
    if (ok) die("a useless answer was taken");
    shutdown(listener, SHUT_RDWR);
    pthread_join(t, NULL);
    close(listener), unlink(at.sun_path), rmdir(dir);
    printf("%d cases, %d leave something\n", left_cases, left_bad);
    return left_bad != 0;
}
