// S/MIME (RFC 8551) over CMS (RFC 5652), shared between the smime*.c files.
#pragma once
#include "crypto/x509.h"
#include "pim/pgp_prim.h"
#include "pim/pgp_say.h"
#include "pim/pim.h"

#define OID_IS(d, s) ((d).n == sizeof(s) - 1 && !memcmp((d).p, s, sizeof(s) - 1))
#define OID_DATA "\x2a\x86\x48\x86\xf7\x0d\x01\x07\x01"
#define OID_SIGNED "\x2a\x86\x48\x86\xf7\x0d\x01\x07\x02"
#define OID_ENVELOPED "\x2a\x86\x48\x86\xf7\x0d\x01\x07\x03"
#define OID_ENCRYPTED "\x2a\x86\x48\x86\xf7\x0d\x01\x07\x06"
#define OID_AUTH_ENVELOPED "\x2a\x86\x48\x86\xf7\x0d\x01\x09\x10\x01\x17"
#define OID_RSA "\x2a\x86\x48\x86\xf7\x0d\x01\x01\x01"
#define OID_OAEP "\x2a\x86\x48\x86\xf7\x0d\x01\x01\x07"
#define OID_MGF1 "\x2a\x86\x48\x86\xf7\x0d\x01\x01\x08"
#define OID_PSS "\x2a\x86\x48\x86\xf7\x0d\x01\x01\x0a"
#define OID_3DES "\x2a\x86\x48\x86\xf7\x0d\x03\x07"
#define OID_AES "\x60\x86\x48\x01\x65\x03\x04\x01" // and one more byte
#define OID_SHA2 "\x60\x86\x48\x01\x65\x03\x04\x02"
#define OID_SHA1 "\x2b\x0e\x03\x02\x1a"
#define OID_ED25519 "\x2b\x65\x70"
#define OID_X25519 "\x2b\x65\x6e"
#define OID_EC "\x2a\x86\x48\xce\x3d\x02\x01"
#define OID_P256 "\x2a\x86\x48\xce\x3d\x03\x01\x07"
#define OID_P384 "\x2b\x81\x04\x00\x22"

// ── DER ─────────────────────────────────────────────────────────
bool smime_der_take(Der *d, int tag, DerItem *out);          // moves on only when the tag is this one
bool smime_der_small(Der *d, u32 *v);                        // an INTEGER that fits
bool smime_der_alg(Der alg, Der *oid, Der *params);          // the body of an AlgorithmIdentifier; params whole, may be empty
bool smime_der_implicit(const DerItem *it, Buf *out);
bool smime_ber_to_der(const u8 *p, size_t n, Buf *out);      // definite lengths, strings in one piece
size_t smime_der_open(Buf *b, int tag);                      // writing: everything until der_close is inside
void smime_der_close(Buf *b, size_t at);
void smime_der_put(Buf *b, int tag, const void *p, size_t n);
void smime_der_uint(Buf *b, u32 v);
void smime_der_alg_put(Buf *b, const char *oid, size_t on, bool null); // AlgorithmIdentifier without parameters, or with NULL
int smime_digest_kind(Der oid); // 160, 256, 384, 512, or 0

// ── Contents locked with a key ──────────────────────────────────
typedef enum { ENC_NONE, ENC_AES_CBC, ENC_AES_GCM, ENC_3DES } EncKind;
typedef struct { EncKind kind; int key_n; u8 iv[16]; } Enc;
bool smime_enc_read(Der alg, Enc *e); // body of the AlgorithmIdentifier
bool smime_enc_cbc(const Enc *e, const u8 *key, const u8 *in, size_t n, Buf *out); // the two without a code

// ── Private keys and certificates on disk ───────────────────────
typedef struct { int type; u8 n[1024], d[1024], pub[97]; size_t nn, dn; } PrivKey; // type PK_*; curves: d is the scalar or seed
bool smime_priv_parse(Der pkcs8, PrivKey *k); // PrivateKeyInfo
bool smime_priv_fits(const PrivKey *k, const Cert *c);
// What the owner said in signed mail that his program can read; and that the user brought the certificate in himself
enum { CAP_GCM = 1, CAP_OAEP = 2, CAP_TRUSTED = 4 };
typedef struct { Buf der; Cert c; Buf key; char id[65]; int marks, reason; i64 withdrawn; } StoredCert; // key: sealed, empty when it is somebody else's; withdrawn: when, and why, as its issuer has said
typedef Vec(StoredCert) StoredCerts;
void smime_store_load(StoredCerts *out);
void smime_store_free(StoredCerts *s);
const StoredCert *smime_store_by_id(const StoredCerts *s, Der cert);
bool smime_store_unlock(const StoredCert *s, PrivKey *out);
bool smime_store_add(Der cert, const Buf *pkcs8, int marks, char err[CRYPT_ERR]);
bool smime_cert_has_address(const Cert *c, const char *email);
void smime_cert_id(Der cert, char out[65]); // SHA-256 in hex
const StoredCert *smime_store_find(const StoredCerts *s, const char *email, bool secret, bool encrypt);
i64 smime_store_withdrawn_when(const char *id, int *reason); // or 0
void smime_store_withdrawn(const char *id, i64 when, int reason); // kept beside the certificate, if that is here; when 0: it is not, or not any more

// ── What issuers have withdrawn (smime_crl.c) ───────────────────
// path: as cert_check_path gives it. Reads the disk, never waits for the web: a list that is not here is LIST_COMING, or why not
Withdrawn smime_list_look(const Der *path, int steps);
Withdrawn smime_list_look_stored(const StoredCerts *all, const StoredCert *s);
bool smime_list_judge(CryptoResult *r);  // a signature that is good but for what r->list says: does it still count? Says why
void smime_list_wonder(const char *id);  // quick: a thread looks after this one, unless one has a short while ago
void smime_list_words(const Withdrawn *w, char *out, size_t max); // "The certificate was withdrawn by its issuer on 3 December 2026."
