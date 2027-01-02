// Cryptography, written from the standards and checked against their vectors.
// Anything that touches a secret runs in constant time.
#pragma once
#include "base/base.h"

//
// Lengths may be 0 and the pointer then NULL. For ciphers, in and out may be the
// same buffer but may not overlap otherwise. An open that fails leaves out as it was.
typedef struct { u64 h[8]; u8 buf[128]; u64 n; int kind; } Hash; // kind: 160, 256, 384, 512
void hash_init(Hash *h, int kind);
void hash_add(Hash *h, const void *p, size_t n);
int hash_end(Hash *h, u8 *out); // returns the length; h may be copied before to go on
void sha256(const void *p, size_t n, u8 out[32]);
void sha512(const void *p, size_t n, u8 out[64]);
void hmac(int kind, const void *key, size_t kn, const void *p, size_t n, u8 *out);
void hkdf_extract(int kind, const void *salt, size_t sn, const void *ikm, size_t in, u8 *prk);
void hkdf_expand(int kind, const u8 *prk, const void *info, size_t in, u8 *out, size_t n);
void pbkdf2_sha256(const char *pass, const u8 *salt, size_t sn, int rounds, u8 *out, size_t n);
bool ct_equal(const void *a, const void *b, size_t n);
void wipe(void *p, size_t n);
// Wipes x when its scope is left, by whichever way: return, goto, break, continue. For what has a secret in it and more than one way out. Stands right after x
typedef struct { void *p; size_t n; } Wiped;
static inline void wipe_wiped(const Wiped *w) { wipe(w->p, w->n); }
#define WIPE_AFTER(x) const Wiped x##_wiped __attribute__((cleanup(wipe_wiped), unused)) = {&x, sizeof x}
// The stack below whoever calls: what the compiler has put there by itself, in the frames of the functions that have just returned
void wipe_below(size_t n);
// A function that leaves nothing behind. Its body runs one frame further down, and that and all under it is wiped when it comes back, by whichever way. Every function
// that takes a key, or gives one, and that others call, begins with this; tests/test_wipe_differ.c looks. below: what it may use, with all that it calls, and more is a fault
enum { BELOW_4K = 4 << 10, BELOW_16K = 16 << 10, BELOW_64K = 64 << 10, BELOW_256K = 256 << 10 };
#define CLEAN(type, name, below, params, args) \
    __attribute__((noinline)) static type name##_within params; \
    type name params { \
        uintptr_t r_ = (uintptr_t)name##_within args; \
        __asm__("" : "+r"(r_)); /* all of the register: a bool comes in its lowest byte, and beside it stands whatever was there */ \
        wipe_below(below); \
        return (type)r_; \
    } \
    __attribute__((noinline)) static type name##_within params
#define CLEAN_VOID(name, below, params, args) \
    __attribute__((noinline)) static void name##_within params; \
    void name params { name##_within args; wipe_below(below); } \
    __attribute__((noinline)) static void name##_within params

void chacha20(const u8 key[32], u32 counter, const u8 nonce[12], const u8 *in, u8 *out, size_t n);
void chapoly_seal(const u8 key[32], const u8 nonce[12], const void *aad, size_t an, const u8 *in, size_t n, u8 *out, u8 tag[16]);
bool chapoly_open(const u8 key[32], const u8 nonce[12], const void *aad, size_t an, const u8 *in, size_t n, const u8 tag[16], u8 *out);
typedef struct { u32 rk[60]; int rounds; } Aes; // bitsliced or AES-NI: no table lookups on secrets
void aes_init(Aes *a, const u8 *key, int bits);
void aes_block(const Aes *a, const u8 in[16], u8 out[16]);
void aes_block_dec(const Aes *a, const u8 in[16], u8 out[16]);
void aes_gcm_seal(const Aes *a, const u8 iv[12], const void *aad, size_t an, const u8 *in, size_t n, u8 *out, u8 tag[16]);
bool aes_gcm_open(const Aes *a, const u8 iv[12], const void *aad, size_t an, const u8 *in, size_t n, const u8 tag[16], u8 *out);

void x25519(u8 out[32], const u8 scalar[32], const u8 point[32]);
// x25519 gives all zeros for a peer's point of small order. TLS must then stop (RFC 8446,
// 7.4.2): call x25519_shared, which returns false in that case.
bool x25519_shared(u8 out[32], const u8 scalar[32], const u8 point[32]);
void x25519_base(u8 out[32], const u8 scalar[32]);
void ed25519_public(u8 pub[32], const u8 seed[32]);
void ed25519_sign(u8 sig[64], const void *msg, size_t n, const u8 seed[32], const u8 pub[32]);
bool ed25519_verify(const u8 sig[64], const void *msg, size_t n, const u8 pub[32]);

// Scalars are big endian, 32 or 48 bytes; a scalar that is 0 or not below the order gives
// false, and so does a point that is not on the curve. ecdh's out: 32 or 48 bytes, X.
// point: 65 or 97 bytes. ecdsa_sign takes its nonces from RFC 6979 and adds to sig_der.
typedef enum { EC_P256, EC_P384 } Curve;
bool ecdh(Curve c, u8 *out, const u8 *scalar, const u8 *point, size_t pn); // point 04 || X || Y
bool ec_public(Curve c, u8 *point, const u8 *scalar);
bool ecdsa_verify(Curve c, const u8 *hash, size_t hn, const u8 *point, size_t pn, const u8 *sig_der, size_t sn);
bool ecdsa_sign(Curve c, const u8 *hash, size_t hn, const u8 *scalar, Buf *sig_der);

// RSA, 1024 to 8192 bits, big-endian numbers; zeros in front of n, e and d are skipped.
// k below is the length of n without them. A signature must have exactly k bytes (fill
// up OpenPGP's shortened ones). out gets k bytes, in may be shorter but must be below n.
// e is odd, 3 to 2^64 - 1. For e = 65537 rsa_private checks its result before giving it out.
bool rsa_verify_pkcs1(const u8 *n, size_t nn, const u8 *e, size_t en, int hash_kind, const u8 *hash, const u8 *sig, size_t sn);
bool rsa_verify_pss(const u8 *n, size_t nn, const u8 *e, size_t en, int hash_kind, const u8 *hash, const u8 *sig, size_t sn);
// rsa_verify_pss wants a salt as long as the hash, as TLS 1.3 does. salt -1: any length
bool rsa_verify_pss_salt(const u8 *n, size_t nn, const u8 *e, size_t en, int hash_kind, const u8 *hash, const u8 *sig, size_t sn, int salt);
bool rsa_private(const u8 *n, size_t nn, const u8 *d, size_t dn, const u8 *in, size_t in_n, u8 *out); // blinded
bool rsa_public(const u8 *n, size_t nn, const u8 *e, size_t en, const u8 *in, size_t in_n, u8 *out);

// url: the alphabet with - and _, and no = at the end. Decoding takes what is there without
// = too; false at a wrong character or length, with what came before it in out.
void base64_encode(const void *p, size_t n, bool url, Buf *out);
void kept_sha(const void *p, size_t n, char out[44]); // the whole SHA-256 of a kept file as 43 characters, for its name: base64url
bool base64_decode(const char *s, size_t n, Buf *out); // either alphabet, ignores white space
size_t data_url_end(const char *s, size_t n, char before); // how long the address is that begins here: "data:image/png;base64,…"
bool data_url(const char *s, size_t n, char type[48], Buf *out); // what it carries. false: it is none, or cannot be read
