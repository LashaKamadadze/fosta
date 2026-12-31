// OpenPGP (RFC 9580, and 4880 where they differ), shared between the pgp*.c files.
#pragma once
#include "pim/pgp_prim.h"
#include "pim/pgp_say.h"
#include "pim/pim.h"

enum { PKT_PKESK = 1, PKT_SIG, PKT_SKESK, PKT_OPS, PKT_SECKEY, PKT_PUBKEY, PKT_SECSUB, PKT_COMPRESSED, PKT_SED, PKT_MARKER, PKT_LITERAL,
       PKT_TRUST, PKT_UID, PKT_PUBSUB, PKT_UATTR = 17, PKT_SEIPD, PKT_MDC, PKT_AED, PKT_PADDING };
enum { ALG_RSA = 1, ALG_RSA_E = 2, ALG_RSA_S = 3, ALG_ECDH = 18, ALG_ECDSA = 19, ALG_EDDSA = 22, ALG_X25519 = 25, ALG_ED25519 = 27 };
enum { CAN_CERTIFY = 1, CAN_SIGN = 2, CAN_ENCRYPT = 12 }; // key flags
#define PGP_LIMIT ((size_t)256 << 20) // of what a message may unpack to

// ── Packets ─────────────────────────────────────────────────────
typedef struct { int tag; Bytes body; Buf own; } Pkt; // own: the body when it came in pieces
bool pgp_pkt_next(Rd *r, Pkt *k); // false at the end, and with r->bad on nonsense
void pgp_pkt_free(Pkt *k);
void pgp_pkt_put(Buf *out, int tag, const void *p, size_t n);
void pgp_put_be(Buf *b, u64 v, int n);
void pgp_put_mpi(Buf *b, const u8 *p, size_t n);

// The first armored block from *p on; kind gets its name ("MESSAGE"). Moves *p behind it
bool pgp_armor_next(const char **p, const char *end, char kind[40], Buf *out);
void pgp_armor_put(const char *kind, const void *p, size_t n, Buf *out);

int pgp_hash(int id);     // 160, 256, 384, 512, or 0
int pgp_cipher_bits(int id);  // of the AES ciphers, or 0
bool pgp_s2k_read(Rd *r, Bytes *spec); // steps over a specifier
bool pgp_s2k_key(Bytes spec, const char *pass, u8 *key, size_t n);

typedef struct { int sym; u8 key[32]; size_t n; } Session;
// The plaintext, only once all of it proved to be unchanged
bool pgp_seipd_open(int tag, Bytes body, const Session *s, Buf *plain);
void pgp_seipd1_put(const Session *s, const Buf *plain, Buf *out);
void pgp_seipd2_put(const Session *s, int aead, const Buf *plain, Buf *out);

// ── Keys ────────────────────────────────────────────────────────
typedef enum { CV_NONE, CV_P256, CV_P384, CV_ED25519, CV_X25519 } PgpCurve;
typedef struct {
    int ver, algo;
    u32 created;
    Bytes pub, secret;       // the fields as they are hashed; what follows them in a secret key
    Bytes n, e, point, oid;  // point: 04 X Y, or the 32 bytes of Curve25519
    PgpCurve curve;
    int kdf_hash, kdf_sym;
    u8 fpr[32], id[8];
    size_t fpr_n;
    // From its newest valid signature
    bool bound;
    int flags;
    i64 expires;             // 0: never
    int revoked;             // 1: retired at revoked_at, 2: not to be trusted at all
    i64 revoked_at;
} PgpKey;
typedef struct { u8 d[1024]; size_t n; } Secret; // RSA: d. Curves: the scalar or seed as crypto.h wants it
typedef enum { UNLOCK_OK, UNLOCK_NEEDS_PASS, UNLOCK_WRONG_PASS, UNLOCK_NONE } Unlock;
bool pgp_key_parse(Bytes body, bool secret, PgpKey *k);
Unlock pgp_key_unlock(const PgpKey *k, bool sub, const char *pass, Secret *out);
Unlock pgp_key_plain(const PgpKey *k, bool sub, const char *pass, Buf *out); // the packet's own fields, in the clear
void pgp_key_secret_put(Bytes pub, bool sub, const Buf *plain, const char *pass, Buf *out); // no passphrase: not locked
void pgp_unlock_error(Unlock u, const char *whose, char err[CRYPT_ERR]);
bool pgp_key_has_secret(const PgpKey *k);
void pgp_key_hash(Hash *h, const PgpKey *k);
bool pgp_key_strong(const PgpKey *k);

typedef struct {
    int ver, type, algo, hash;
    Bytes head, salt, mpis;   // head: version to the end of the hashed subpackets
    Bytes hashed, loose;      // the two areas of subpackets
    u8 left[2];
    i64 created;
    u32 expires_in, key_expires_in;
    u8 issuer[8];
    bool has_issuer, primary_uid, critical_unknown, seipd2;
    Bytes issuer_fpr, embedded, pref_sym, pref_aead, recipients[16];
    int n_recipients, flags, reason; // -1: not given
} Sig;
bool pgp_sig_parse(Bytes body, Sig *s);
bool pgp_sig_begin(const Sig *s, Hash *h);                // the hash, salted; false when we do not know it
bool pgp_sig_check(const Sig *s, Hash h, const PgpKey *k); // h: with the content already added
bool pgp_sig_by(const Sig *s, const PgpKey *k);           // says it was made by this key

typedef struct { Hash h; int type, hash; const PgpKey *key; u8 salt[24]; size_t salt_n; } SigMaker; // hash: the number OpenPGP has for it
void pgp_sigmake_begin(SigMaker *m, const PgpKey *k, int type);
bool pgp_sigmake_end(SigMaker *m, const Secret *s, i64 now, const Buf *subpackets, Buf *packet_body);
void pgp_subpacket(Buf *b, int type, const void *p, size_t n);

// A certificate: the primary key, then user ids and subkeys, each with the signatures on it
typedef struct { int tag; Bytes body; Vec(Bytes) sigs; PgpKey key; bool valid, primary; i64 since; Bytes bind; } Comp; // bind: the signature that counts
typedef struct { Buf raw; Vec(Comp) c; bool seipd2, aes256, ocb256; char name[256]; } PgpCert;
PgpCert *pgp_cert_read(Rd *r, bool *more); // the next one in a stream of packets
void pgp_cert_free(PgpCert *c);
void pgp_comp_write(const Comp *x, bool secret, Buf *out);
void pgp_cert_write(const PgpCert *c, bool secret, Buf *out);
PgpCert *pgp_cert_merge(const PgpCert *a, const PgpCert *b);
void pgp_cert_judge(PgpCert *c, i64 now);  // checks the signatures and fills in what they say
bool pgp_key_good(const PgpCert *c, const PgpKey *k, i64 at);
const PgpKey *pgp_cert_key(const PgpCert *c, int flags, bool secret, i64 now); // the best one for this use
void pgp_show_name(Bytes uid, char *out, size_t max);
bool pgp_cert_is_secret(const PgpCert *c);
bool pgp_cert_has_email(const PgpCert *c, const char *email);

// ── The key ring: never changes; a new one takes its place ──────
typedef struct { int refs; const void *dirs; Vec(PgpCert *) certs; } Ring; // dirs: whose folder it was read from, see dirs_here
Ring *pgp_ring_get(void);
void pgp_ring_put(Ring *r);
const PgpCert *pgp_ring_find(const Ring *r, const char *who, int flags, bool secret); // fingerprint or address
const PgpKey *pgp_ring_issuer(const Ring *r, const Sig *s, const PgpCert **cert);
bool pgp_ring_add(const u8 *p, size_t n, int *added, char err[CRYPT_ERR]);
// Changes one certificate: fn writes its packets anew. primary is unlocked with pass, unless fn can do without (need_key false)
typedef bool (*PgpEdit)(const PgpCert *c, const Secret *s, i64 now, void *arg, Buf *out, char err[CRYPT_ERR]);
bool pgp_ring_edit(const char *fingerprint, bool need_key, const char *pass, PgpEdit fn, void *arg, char err[CRYPT_ERR]);
void pgp_rev_make(const PgpCert *c, const Secret *s, i64 now, Buf *text); // a revocation certificate to put aside
bool pgp_rev_path(const PgpCert *c, char *out, size_t max);

// ── Keys that came by Autocrypt (pgp_auto.c) ────────────────────
PgpCert *pgp_peer_cert(const char *email, bool accepted); // judged; the caller frees it. accepted: only if the user agreed to it
void pgp_gossip_seen(const char *outer, const char *inner); // header blocks of an encrypted letter
void pgp_gossip_put(const char *outer, Buf *inner);
// Like pgp_encrypt. hidden: addresses nobody may learn of, ends with NULL
bool pgp_encrypt_to(const char *p, size_t n, const char *const *emails, const char *const *hidden, const char *sign_as, const char *pass, Buf *armored, char err[CRYPT_ERR]);
