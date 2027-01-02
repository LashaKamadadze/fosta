// Certificates: reading and checking them.
#pragma once
#include "crypto/crypto.h"

const char *tr(const char *english); // app/settings.h: errors are worded in the language of the interface
typedef struct { const u8 *p; size_t n; } Der;
typedef struct { int tag; Der body, whole; } DerItem;
bool der_next(Der *d, DerItem *out); // reads one element and moves on
typedef struct {
    Der whole, tbs, serial, issuer, subject, spki, sig;
    int sig_alg, sig_hash;         // PK_*, 256/384/512
    int key_type;                  // PK_*
    Der key_n, key_e, key_point;
    i64 not_before, not_after;
    bool is_ca, has_basic, eku_ok_server, eku_ok_email, critical_unknown;
    int path_len, key_usage;       // -1: not given
    Der san, ski, aki;
    char name[256];                // common name or organisation, to show
    Der constraints;               // the body of NameConstraints
    int version, pss_hash;         // pss_hash: the only hash a PK_RSA_PSS key may be used with, or 0
    int pss_salt;                  // of the signature, if sig_alg is PK_RSA_PSS
    Der places, fresh;             // the body of CRLDistributionPoints, where its issuer says which certificates it has withdrawn; of FreshestCRL, where what has changed since is
    bool eku_ocsp, must_staple;    // eku_ocsp: may speak for its issuer about what is revoked; must_staple: good only with a stapled answer (RFC 7633)
} Cert;
// issuer, subject, tbs and spki are whole elements, tag included; serial is the
// number alone; san is the list of GeneralNames; ski and aki are the bare key
// identifiers. All of them point into the bytes given to cert_parse.
// sig_alg PK_P256 stands for ECDSA on whichever curve the issuer's key has.
enum { PK_NONE, PK_RSA, PK_RSA_PSS, PK_P256, PK_P384, PK_ED25519, PK_X25519 };
enum { KU_SIGN = 1, KU_COMMIT = 2, KU_ENCIPHER = 4, KU_DATA = 8, KU_AGREE = 16, KU_CERTS = 32, KU_CRL = 64 };
bool cert_parse(const u8 *der, size_t n, Cert *out);
void cert_show_name(Der name, char out[256]); // the common name of an issuer or a subject, else its organisation; cleaned for showing
bool cert_key_strong(const Cert *c); // long enough to be of use, and of a kind that is known
bool cert_verify_sig(const Cert *c, const Cert *issuer);
bool cert_matches_host(const Cert *c, const char *host); // names and addresses, wildcards by RFC 6125
bool pem_next(const char **p, const char *end, const char *label, Buf *der); // label NULL: any
// The whole check: chain to a system root, dates, names, usages. NULL when good, else why not, in plain words.
// chain[0] is the certificate in question, the rest may come in any order. The text is good until the
// thread's next check. host NULL: a mail certificate; the name is not looked at, the usage must allow e-mail.
const char *cert_check(const Der *chain, int n, const char *host, i64 now);
// The same; *why gets the TLS alert that fits: 42 bad, 43 unsupported, 45 expired, 46 other, 48 unknown issuer
const char *cert_check_why(const Der *chain, int n, const char *host, i64 now, int *why);
// The same for a mail certificate, and the way that was found: path[0] is chain[0], each is signed by the next, the last is a root.
// They point into what was given, those of roots stay for ever. *steps: how many, 0 when it is not good
enum { CERT_PATH = 11 };
const char *cert_check_path(const Der *chain, int n, i64 now, int *why, Der path[CERT_PATH], int *steps);
// A revocation list (CRL, RFC 5280, 5): in two parts, so that nothing of it is looked at in earnest before it is certain who wrote it.
// The first is small, and says whether this issuer signed the list and may; *tbs is what the signature covers
bool crl_signed(Der list, const Cert *issuer, Der *tbs);
// The second reads that, and belongs into a box. `want` is what it is read for; names are GeneralNames, those relative to an issuer written out (crl_names).
// False: damaged, by another than want->by, or with a rule that is not known here; then nothing that fn was told counts. fn gets the entries
// about certificates of want->of. reason: 0 when none is given; 8, removeFromCRL, means something only in a delta
enum { CRL_ALL = 0x1FE }; // every reason there is (ReasonFlags, 1 to 8)
typedef struct { Der by, of, names; } CrlWant; // whose list; whose certificates; the place it was found at
typedef struct {
    i64 from, to;
    bool people, authorities;       // only about certificates of people, or of authorities
    bool here;                      // for this place, or for all of them. Else it says nothing: on the way somebody could give us another list of the same issuer
    bool delta, indirect;           // only what has changed since the list with the number `base`; about certificates of others, too
    int reasons;                    // which it knows of, CRL_ALL: every one
    Der number, base, scope, fresh; // number: n 0: none. scope: IssuingDistributionPoint as it stands. fresh: the body of FreshestCRL, where its deltas are
} CrlHead;
bool crl_read(Der tbs, const CrlWant *want, CrlHead *h, void (*fn)(Der serial, i64 when, int reason, void *user), void *user);
bool crl_issuer(Der list, Der *name); // whose it says that it is, before anything is certain
// One DistributionPoint of a certificate or a FreshestCRL, read off *places: false at the end. issuer: of the certificate (or the list) it stands in
typedef struct { Buf names; Der by; int reasons; } CrlPlace; // by: who keeps the list, when that is somebody else (cRLIssuer), else empty
bool crl_place(Der *places, Der issuer, CrlPlace *out);
bool cert_same_name(Der a, Der b); // case and spaces do not count
void cert_show_day(char out[60], i64 t); // "3 December 2026"
// The same for a server, with the answer about revocation that it brought along (an OCSPResponse; n 0: none). A signed
// "revoked" refuses the certificate, alert 44; one that must come with an answer is refused without a good one, alert 113.
// Any other answer that is of no use is passed over: who holds a stolen key would not send one at all.
// *good_until: how long a good answer holds, or 0
const char *cert_check_stapled(const Der *chain, int n, Der staple, const char *host, i64 now, int *why, i64 *good_until);
typedef enum { STAPLE_NONE, STAPLE_GOOD, STAPLE_REVOKED } Staple; // NONE: it says nothing that can be used
Staple staple_read(Der response, const Cert *leaf, const Cert *issuer, i64 now, i64 *good_until);
bool verify_signature(const Cert *c, int scheme, const u8 *msg, size_t mn, const u8 *sig, size_t sn); // TLS SignatureScheme
int cert_roots(void); // how many system roots there are
// A host name as the network wants it: lower case, punycode, no dot at the end. Addresses pass as they are.
bool host_ascii(const char *host, char out[256]);
int host_address(const char *host, u8 out[16]); // 4 or 16 if the name is an address ("[::1]" too), else 0
