// Primitives only OpenPGP and S/MIME need, and the reader both parse with.
#pragma once
#include "crypto/crypto.h"
#include "mail/mail.h"

typedef struct { const u8 *p; size_t n; } Bytes;

// ── Reading: running over the end sets bad and yields zeros ─────
typedef struct { const u8 *p, *end; bool bad, exact; } Rd; // exact: numbers must be written the one right way, as version 6 wants it
static inline Rd pgp_rd_of(const void *p, size_t n) { return (Rd){.p = p, .end = (const u8 *)p + n}; }
static inline size_t pgp_rd_left(const Rd *r) { return (size_t)(r->end - r->p); }
Bytes pgp_rd_bytes(Rd *r, size_t n);
u32 pgp_rd_be(Rd *r, int n); // 1 to 4 bytes
Bytes pgp_rd_mpi(Rd *r);     // without leading zeros; with r->exact, and any or a wrong length, that is bad

// ── Modes of AES ────────────────────────────────────────────────
void pgp_cfb_encrypt(const Aes *a, const u8 iv[16], const u8 *in, u8 *out, size_t n);
void pgp_cfb_decrypt(const Aes *a, const u8 iv[16], const u8 *in, u8 *out, size_t n); // in place is fine
void pgp_cbc_encrypt(const Aes *a, const u8 iv[16], const u8 *in, size_t n, Buf *out);
bool pgp_cbc_decrypt(const Aes *a, const u8 iv[16], const u8 *in, size_t n, Buf *out);
bool pgp_des3_cbc_decrypt(const u8 key[24], const u8 iv[8], const u8 *in, size_t n, Buf *out);
void pgp_key_wrap(const Aes *kek, const u8 *in, size_t n, u8 *out); // RFC 3394; out is 8 longer
bool pgp_key_unwrap(const Aes *kek, const u8 *in, size_t n, u8 *out);

enum { AEAD_EAX = 1, AEAD_OCB, AEAD_GCM }; // as OpenPGP numbers them
int pgp_aead_nonce(int alg); // its length, 0 when unknown
void pgp_aead_seal(int alg, const Aes *a, const u8 *nonce, const void *aad, size_t an, const u8 *in, size_t n, u8 *out, u8 tag[16]);
bool pgp_aead_open(int alg, const Aes *a, const u8 *nonce, const void *aad, size_t an, const u8 *in, size_t n, const u8 tag[16], u8 *out);

// ── Keys from passwords ─────────────────────────────────────────
void pgp_blake2b(const void *key, size_t kn, const void *p, size_t n, u8 *out, size_t on);
bool pgp_argon2id(const void *pass, size_t pn, const u8 *salt, size_t sn, const void *key, size_t kn, const void *ad, size_t an,
              u32 passes, u32 lanes, u32 mem_kib, u8 *out, size_t n);
void pgp_pbkdf2(int kind, const void *pass, size_t pn, const u8 *salt, size_t sn, u32 rounds, u8 *out, size_t n);
void pgp_pkcs12_kdf(int kind, int id, const u8 *pass, size_t pn, const u8 *salt, size_t sn, u32 rounds, u8 *out, size_t n);

// ── RSA padding. The numbers have no leading zeros ──────────────
int pgp_hash_len(int kind);
bool pgp_rsa_seal_pkcs1(Bytes n, Bytes e, const u8 *msg, size_t mn, u8 *out);
bool pgp_rsa_seal_oaep(Bytes n, Bytes e, int kind, const u8 *msg, size_t mn, u8 *out);
bool pgp_rsa_sign_pkcs1(Bytes n, Bytes d, int kind, const u8 *hash, u8 *sig);
// The message must have the length mn. All ones when it was well formed, else 0; in constant time
u32 pgp_rsa_unpad_pkcs1(const u8 *em, size_t k, u8 *msg, size_t mn);
u32 pgp_rsa_unpad_oaep(int kind, int mgf_kind, const u8 *em, size_t k, u8 *msg, size_t mn);

void pgp_ecdsa_to_der(Bytes r, Bytes s, Buf *der);
bool pgp_ecdsa_from_der(const u8 *der, size_t n, Bytes *r, Bytes *s);

bool pgp_bzip2_decode(const u8 *p, size_t n, Buf *out, size_t limit);
void pgp_hex_of(const u8 *p, size_t n, char *out, size_t max); // capital letters; cut to fit
bool pgp_field_next(const char **headers, const char *name, Buf *value); // the next field of this name, in one line; moves on
void pgp_field_addresses(const char *headers, const char *field, Addrs *out); // every address in all fields of this name; names stay NULL
// The one address in a From header; false when there is none or more than one
bool pgp_from_address(const char *headers, char *out, size_t max);
