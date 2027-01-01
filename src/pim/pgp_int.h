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
bool pgp_s2k_weak(Bytes spec); // with MD5, SHA-1 or RIPEMD-160, which version 6 forbids (9.5), or without a salt, which nothing of version 6 ever was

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
    struct { i64 from, to; } gaps[4]; // it was withdrawn only for these times, which are over
    int n_gaps;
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
    Bytes hashed, loose;      // the two areas of subpackets. In the second anybody can write
    u8 left[2];
    i64 created;
    u32 expires_in, key_expires_in;
    u8 issuer[8];             // for showing: one that it names. Whether it may be somebody's, pgp_sig_by says
    bool has_issuer, primary_uid, critical_unknown, seipd2, key_expiry; // key_expiry: key_expires_in was there, 0 or not
    Bytes issuer_fpr, pref_sym, pref_aead, recipients[16];
    int n_recipients, flags, reason; // flags, reason: -1: not given
} Sig;
bool pgp_sig_parse(Bytes body, Sig *s);
bool pgp_sig_begin(const Sig *s, Hash *h);                // the hash, salted; false when we do not know it
bool pgp_sig_check(const Sig *s, Hash h, const PgpKey *k); // h: with the content already added
bool pgp_sig_by(const Sig *s, const PgpKey *k);           // says it was made by this key, or one of the things it says does: outside the hashed area there can be more than one

typedef struct { Hash h; int type, hash; const PgpKey *key; u8 salt[24]; size_t salt_n; } SigMaker; // hash: the number OpenPGP has for it
void pgp_sigmake_begin(SigMaker *m, const PgpKey *k, int type);
bool pgp_sigmake_end(SigMaker *m, const Secret *s, i64 now, const Buf *subpackets, Buf *packet_body);
void pgp_subpacket(Buf *b, int type, const void *p, size_t n);

// A certificate: the primary key, then user ids and subkeys, each with the signatures on it
typedef struct { int tag; Bytes body; Vec(Bytes) sigs; PgpKey key; bool valid, primary; i64 since; Bytes bind; } Comp; // bind: the signature that counts
// known: what was heard of its withdrawal; in_doubt: that could not be read just now, so it is good for nothing. until: then a signature on it begins or ends, and
// it has to be judged anew; 0: never
typedef struct { Buf raw, known; Vec(Comp) c; bool in_doubt, seipd2, aes256, ocb256; char name[256]; i64 until; } PgpCert;
typedef enum { CERT_TAKEN, CERT_NONE, CERT_TOO_LARGE, CERT_STRANGE } CertFate; // STRANGE: with something that nobody knows and that is marked as one that has to be
// What became of it. withdraws: something of it is withdrawn, as it says itself; unwritten: and that could not be written down
typedef struct { CertFate fate; char name[128]; bool withdraws, unwritten; } CertNews;
// The next one in a stream of packets. This is the one way from bytes to a key that can be used, wherever they come from: every withdrawal in them that is
// signed rightly is written down, also when the rest is refused, and what was ever written down of this key counts. After that it is judged as of now.
// NULL: refused, or there was none. n: what became of it, or NULL
PgpCert *pgp_cert_read(Rd *r, bool *more, CertNews *n);
void pgp_cert_free(PgpCert *c);
void pgp_comp_write(const Comp *x, bool secret, Buf *out);
void pgp_cert_write(const PgpCert *c, bool secret, Buf *out);
PgpCert *pgp_cert_merge(const PgpCert *a, const PgpCert *b);
// Whether a key of it may be believed for what it did at this time. Nobody else decides that, and no key is encrypted to that pgp_cert_key does not give
bool pgp_key_good(const PgpCert *c, const PgpKey *k, i64 at);
const PgpKey *pgp_cert_key(const PgpCert *c, int flags, bool secret, i64 now); // the best one for this use

void pgp_show_name(Bytes uid, char *out, size_t max);
bool pgp_cert_is_secret(const PgpCert *c);
bool pgp_cert_has_email(const PgpCert *c, const char *email);

// ── What was ever heard of withdrawn keys (pgp_withdrawn.c) ─────
// Packets: PKT_MARKER for the key itself, or a part of it, and behind each its withdrawals. Those that came alone nobody has checked yet
bool pgp_withdrawn_get(const u8 id[8], Buf *out); // false: there is something that cannot be read
bool pgp_withdrawn_add(const u8 id[8], const Buf *packets); // false: not written yet, until then it holds as long as the program runs
bool pgp_withdrawn_sure(const u8 id[8]); // all that was heard of this key is on the disk: only then may anybody be told that it is settled
// Between the two nothing new can be heard: what was judged at this number still holds. false: it does not, judge anew
bool pgp_withdrawn_wait(unsigned since);
void pgp_withdrawn_go_on(void);
unsigned pgp_withdrawn_news(void); // another number after each that is new. Asked whenever keys are used: what could not be written is tried again then

// ── The key ring: never changes; a new one takes its place ──────
typedef struct { int refs; const void *dirs; Vec(PgpCert *) certs; i64 until; unsigned news; } Ring; // dirs: whose folder it was read from, see dirs_here
Ring *pgp_ring_get(void);
void pgp_ring_put(Ring *r);
const PgpCert *pgp_ring_find(const Ring *r, const char *who, int flags, bool secret); // fingerprint or address
// Every key that may have made this signature, one after the other from *at = 0 on: more than one can fit what it says, and only checking it tells which it was
const PgpKey *pgp_ring_issuer(const Ring *r, const Sig *s, int *at, const PgpCert **cert);
typedef struct { int added, refused; Buf good, bad; int more_good, more_bad; } Imported; // good: the names of those that were taken; bad: a sentence for each of the others
typedef enum { HEARD_NOT, HEARD_KEPT, HEARD_TOO_MANY, HEARD_HERE } LoneNews; // it could not be written down; it is; it names more keys than are kept, and none is; all that it names have been tried
LoneNews pgp_cert_heard(const Sig *s, Bytes body, const Ring *tried); // a withdrawal alone, of a key that is not here: written down for when it comes. tried: the keys in there are not meant, it is not theirs
bool pgp_ring_add(const u8 *p, size_t n, Imported *im);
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
