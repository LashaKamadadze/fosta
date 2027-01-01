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
typedef Vec(Der) Ders;
void smime_store_load(StoredCerts *out);
void smime_store_free(StoredCerts *s);
const StoredCert *smime_store_by_id(const StoredCerts *s, Der cert);
bool smime_store_unlock(const StoredCert *s, PrivKey *out);
bool smime_store_add(Der cert, const Buf *pkcs8, int marks, char err[CRYPT_ERR]);
bool smime_cert_has_address(const Cert *c, const char *email);
void smime_cert_id(Der cert, char out[65]); // SHA-256 in hex
const StoredCert *smime_store_find(const StoredCerts *s, const char *email, bool secret, bool encrypt);
// What is known to be withdrawn, kept beside the certificate, or without it. All of it in one step, whoever else is at it: what was for good stays so
typedef struct { // one record for each certificate. It only grows
    char id[65], asked[33];                // asked: for this chain she was asked and said yes, although nobody offers a way to check it
    unsigned turn;
    bool lost;                             // only in memory: what lies on the disk cannot be read, and this is what was said since
    i64 when, of; int reason;              // withdrawn for good, when, and the day of the list that said so; 0: not
    struct { i64 of, held; u64 number; u32 scope; } on[8]; // for each reason (ReasonFlags 1 to 8) the day of the newest list that knows of it, and since when it is on hold there; 0: it is not.
                                           // number: of that list, or of the delta that was the last word about it; 0: none, or too long. Comparable only within one scope
} Memo;
void memo_gone(Memo *m, i64 when, int reason, i64 of);
void memo_word(Memo *m, i64 of, u64 number, u32 scope, int reasons, i64 held);
i64 memo_held(const Memo *m, i64 *of);
Withdrawn smime_store_settle(const char *id, const Memo *said, Withdrawn w); // said: what the lists have said now; w: how far they can say that it was not. Gives back what holds
bool smime_store_asked(const char *id, const char *chain, bool now);
void smime_store_hold(void);               // nobody else writes a record until smime_store_let
void smime_store_let(void);
i64 smime_store_withdrawn_when(const char *id, int *reason, i64 *of); // or 0; of: the day of the list that said so
void smime_store_notes(void); // tries once more to write what a full disk did not take
int smime_gravity(int reason); // 0 removeFromCRL, 1 the key is in the right hands, 2 on hold, 3 anything else
bool smime_worse(int reason, i64 when, int than, i64 then);

// ── What issuers have withdrawn (smime_crl.c) ───────────────────
void smime_chain(Der leaf, const Der *certs, int n, const StoredCerts *store, Ders *out); // it, and whoever may stand above it: for cert_check_path
enum { LISTS_NO_NOTE = 9 }; // why, see smime_list_why
enum { HOLD = 6 }; // the one reason (certificateHold) that may be lifted again
// path: as cert_check_path gives it. Reads the disk, never waits for the web: a list that is not here is LIST_COMING, or why not
// certs, lists: what came along with a letter, or lies here, and may be needed: certificates of whoever has signed a list, and lists
Withdrawn smime_list_look(const Der *path, int steps, const Der *certs, int n_certs, const Der *lists, int n_lists);
// Only what these lists say, into the records: of a certificate that came along and that nobody asks about now. Nothing is fetched
void smime_list_hear(const Der *path, int steps, const Der *certs, int n_certs, const Der *lists, int n_lists);
typedef struct { Der path[CERT_PATH]; int steps; } Looked; // the way up that was checked. It points into the store
Withdrawn smime_list_look_stored(const StoredCerts *all, const StoredCert *s, Looked *at); // at may be NULL
// The same question once more, with all that the answer hangs on: every certificate, whoever has signed the lists, and every end. Nothing is fetched. Between smime_store_hold and _let
Withdrawn smime_list_again(const StoredCert *s, const Looked *at);
void smime_list_stale(const char *id);     // what is withdrawn has changed for this one: whatever was answered by it is asked anew
bool smime_list_judge(CryptoResult *r);  // a signature that is good but for what r->list says: does it still count? Says why
bool smime_may_seal(const StoredCert *x, const Withdrawn *w); // may be encrypted for it, by what is known
Withdrawn smime_list_without(const Cert *c); // there is no way up to a root: what can be said all the same
Withdrawn smime_list_wonder(const char *id); // quick: what is known of it. A thread looks after it, unless one has a short while ago; meanwhile LIST_COMING
void smime_list_words(const Withdrawn *w, char *out, size_t max); // "The certificate was withdrawn by its issuer on 3 December 2026."
