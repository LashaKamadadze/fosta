// Formats around mail: MIME, iCalendar, vCard, Sieve, spelling, PGP, S/MIME, PDF.
#pragma once
#include "base/base.h"
#include "draw/image.h"
#include "mail/mail.h"

// ── MIME (for .eml, mbox, encrypted parts) ──────────────────────
typedef struct Mime Mime;
struct Mime { char *type, *name, *cid, *charset, *disposition, *encoding, *protocol, *boundary; bool flowed; Buf body; Mime *child, *next; const char *raw; size_t raw_n; char *headers; };
Mime *mime_parse(const char *p, size_t n);
void mime_free(Mime *m);
// The same for letters from outside: read in a box (sys/box.h), never here, and *mail as mime_to_email fills it; mail may be
// NULL. NULL: no word on it, the box died or took too long. Blocks: call it on a thread
Mime *mime_foreign(const char *p, size_t n, Email **mail);
void mime_drop_bcc(Buf *msg); // of a letter that goes to others whole: who had it in secret stays one's own affair
char *mime_header(const char *headers, const char *name, bool decode); // malloc'd; RFC 2047 and 2231 decoded
void mime_to_email(const Mime *m, Email *out);          // fills everything but ids; files.blob is "part:N"
const Mime *mime_part(const Mime *m, int index);
int mime_build(const Draft *d, const Identity *from, Buf *out); // a complete message. -1; else the place of a file that could not be read, or is longer or shorter than when it was attached: then it is good for nothing (705)
bool charset_to_utf8(const char *charset, const void *p, size_t n, Buf *out);
const char *charset_likely(const void *p, size_t n); // of a file that does not say it: "utf-8", "cp1251" or "cp1252"
const char *charset_guess_cyrillic(const void *p, size_t n); // for bytes that are no UTF-8 and say nothing: "cp1251" or "koi8r", NULL: hardly any of the two
// Of names and addresses, one to a line, that are no UTF-8: any set that somebody may have used. others: elsewhere in the file there is UTF-8, so these are
// perhaps only damaged. Not sure: whoever knows these people has to look
const char *charset_guess(const void *p, size_t n, bool others, bool *sure);
i64 mime_date(const char *s);

// ── iCalendar and time zones ────────────────────────────────────
int ics_parse(const char *p, size_t n, CalEvent ***out, char method[16]); // returns how many
int ics_foreign(const char *p, size_t n, CalEvent ***out, char method[16], double seconds); // for files from outside: read in a box; -1: it died or took longer
void ics_event_free(CalEvent *e);
void ics_write(const CalEvent *const *e, int n, const char *method, Buf *out);
int rrule_expand(const CalEvent *e, i64 from, i64 to, i64 *out, int max); // starts of occurrences
// All shifts of a series go by days and by the clock where it takes place, never by seconds: `was`, a time in `from`, has become `is` in `to`,
// which may be all day, or in another zone; what becomes of t, another time in `from`, and of its rule with all that is in it
i64 event_shifted(const CalEvent *from, i64 was, const CalEvent *to, i64 is, i64 t);
char *rrule_moved(const CalEvent *from, i64 was, const CalEvent *to, i64 is); // malloc'd; NULL: it has none
bool rrule_follows(const CalEvent *from, i64 was, const CalEvent *to, i64 is); // false: a rule like "the last workday of the month" names nothing that could be moved, and all others would stay where they are
bool rrule_same(const CalEvent *a, const CalEvent *b); // however the rules are written; what they leave open comes from the start
i64 event_wall(const CalEvent *e, i64 t); // what the clock shows there, in seconds as if UTC
i64 event_unwall(const CalEvent *e, i64 wall);
i64 zone_to_utc(const char *zone, int y, int mo, int d, int h, int mi, int s); // reads /etc/zoneinfo; NULL: the local one
void zone_from_utc(const char *zone, i64 t, int out[6]);
int zone_list(const char ***out);
void rrule_text(const char *rrule, char *out, int n); // "Every week on Tuesday"

// ── vCard ───────────────────────────────────────────────────────
int vcard_parse(const char *p, size_t n, Contact ***out);
int vcard_foreign(const char *p, size_t n, Contact ***out, double seconds); // for files from outside: read in a box; -1: it died or took longer
// The character set that lines without one were read in, by the last of these two on this thread. Not sure: the person should see what came of it and choose.
// Then the file is read once more, with a line VCARD_AS ":" and the name of the set before it
typedef struct { char set[16]; bool sure; } VcardSet;
VcardSet *vcard_set(void);
#define VCARD_AS "X-FOSTA-CHARSET"
void vcard_contact_free(Contact *c);
void vcard_write(const Contact *const *c, int n, Buf *out);
extern bool (*vcard_photo)(const void *im, Buf *file); // the file that a photo came as, where it is at hand: written as it is, not packed anew. May be NULL
void vcard_write_version(const Contact *const *c, int n, int version, Buf *out); // 21, 30 (what vcard_write does) or 40
// vcard_parse: members of a group are -1 - the position of the contact in *out, to be mapped to real ids after saving

// ── Photos ──────────────────────────────────────────────────────
// Where it was taken, as cameras and telephones write it into a JPEG, HEIC, PNG or WebP. Taken out in place: the picture and all else in the file stay as
// they are. THERE: it is still in it, because only looked for, or not to be had out
typedef enum { PHOTO_NOWHERE, PHOTO_PLACE_GONE, PHOTO_PLACE_THERE } PhotoPlace;
PhotoPlace photo_place_out(Buf *b, bool only_look);
bool photo_signed(const void *p, size_t n); // by the camera, over the whole file: whoever changes it breaks the signature

// ── Sieve ───────────────────────────────────────────────────────
// box_id: what the server calls it; NULL, also as an answer: only the path is known. With it a mailbox that is called otherwise by now still gets its letters (1034)
void sieve_write(const Rule *const *r, int n, const char *(*box_path)(int box), const char *(*box_id)(int box), const char *(*keyword)(int label), Buf *out);
bool rule_matches(const Rule *r, const Email *e);

// ── Spelling: the system's hunspell dictionaries ────────────────
bool spell_load(const char *langs); // "en_US,ka_GE"
bool spell_ok(const char *word, int n);
int spell_suggest(const char *word, int n, char out[][64], int max);
void spell_learn(const char *word);
void spell_words_anew(void); // the user's own words lie in another place now: see dirs_apart
int spell_available(char out[][16], int max);

// ── OpenPGP and S/MIME ──────────────────────────────────────────
typedef enum { SIG_NONE, SIG_GOOD, SIG_BAD, SIG_UNKNOWN_KEY, SIG_EXPIRED, SIG_UNTRUSTED } SigState;
// Why it is not simply good, for whoever has to choose what to say or ask: never look for words in error, it is translated.
// OTHER_ADDRESS: signed, but not by whom the letter says it is from. UNCONFIRMED: with a key that came with the letters.
// WITHDRAWN: with a certificate that its issuer has withdrawn
typedef enum { WHY_OTHER, WHY_PASS_NEEDED, WHY_PASS_WRONG, WHY_OTHER_ADDRESS, WHY_UNCONFIRMED, WHY_WITHDRAWN } CryptoWhy;
// What the issuer of an S/MIME certificate says of it, in the list of those that he has withdrawn. NONE: nobody has looked, or there is nothing to
// look for (OpenPGP, an issuer that this computer does not trust); NOWHERE: he publishes no list; OFF: the person does not want them loaded;
// COMING: it is being loaded; UNSURE: it did not come, or is of no use, see smime_list_why; OVER: the certificate has expired, and lists name
// only those that would still be good; GOOD: it is not on the list; WITHDRAWN: it is. Only GOOD and WITHDRAWN are news of any kind
typedef enum { LIST_NONE, LIST_NOWHERE, LIST_OFF, LIST_COMING, LIST_UNSURE, LIST_OVER, LIST_GOOD, LIST_WITHDRAWN } ListSays;
typedef struct { ListSays is; bool coming; int reason, why; i64 when, of; char authority[200]; } Withdrawn; // when: withdrawn; of: the day of the list; coming: a newer list is on its way, whatever is known already; authority: it is not the certificate itself, but that of this authority above it
typedef struct { bool encrypted, decrypted; SigState sig; char signer[256], fingerprint[72], error[768]; Buf plain; CryptoWhy why; i64 signed_at; Withdrawn list; } CryptoResult; // signed_at: as the signer says, 0: he does not
#define CRYPT_ERR 768 // what an err below has to hold: Georgian takes three bytes to a letter
bool crypt_asks_pass(const char *err); // of the calls below that give an err: does it ask for a passphrase, or for another one?
typedef struct { char name[256], fingerprint[72]; bool secret, encrypts, expired; i64 created, expires; bool locked, revoked, unconfirmed; } KeyInfo;
// expired: no longer good, revoked or not. unconfirmed: it came by Autocrypt, and you agreed to use it
void pgp_init(void); // keys in dir_data()/keys
int pgp_keys(KeyInfo *out, int max);
bool pgp_import(const char *armored, size_t n, char err[CRYPT_ERR]);
bool pgp_generate(const char *name, const char *email, const char *passphrase, char err[CRYPT_ERR]); // Ed25519 and X25519. True, and err says something: the key is there, and what withdraws it is not
bool pgp_export(const char *fingerprint, bool secret, Buf *out);
bool pgp_delete(const char *fingerprint);
bool pgp_find(const char *email, KeyInfo *out);
int pgp_addresses(const char *fingerprint, char (*out)[256], int max); // "Name <address>", every one that counts
// Changing a key of one's own. All take the fingerprint and may last a second: not on the interface thread. The passphrase
// is NULL where KeyInfo.locked is false; without one, crypt_asks_pass(err). Others hear of a change
// (except of the passphrase) only when they get the public key again.
bool pgp_set_passphrase(const char *fingerprint, const char *old, const char *now, char err[CRYPT_ERR]); // now NULL: none from now on
bool pgp_set_expiry(const char *fingerprint, i64 expires, const char *passphrase, char err[CRYPT_ERR]);  // 0: never
bool pgp_add_address(const char *fingerprint, const char *name, const char *email, const char *passphrase, char err[CRYPT_ERR]);
// For good. Old letters can still be opened. Works without the passphrase too, by the certificate made with the key;
// others then see no reason. PGP_REPLACED and PGP_RETIRED leave the old signatures good
typedef enum { PGP_REPLACED = 1, PGP_STOLEN = 2, PGP_RETIRED = 3 } PgpWhy;
bool pgp_revoke(const char *fingerprint, PgpWhy why, const char *passphrase, char err[CRYPT_ERR]);
bool pgp_revocation(const char *fingerprint, Buf *text); // that certificate, to keep on paper or a stick; pgp_import takes it
void pgp_open(const Mime *m, const char *passphrase, CryptoResult *out); // PGP/MIME and inline
bool pgp_encrypt(const char *p, size_t n, const char *const *emails, const char *sign_as, const char *passphrase, Buf *armored, char err[CRYPT_ERR]);
bool pgp_sign(const char *p, size_t n, const char *sign_as, const char *passphrase, Buf *armored, char err[CRYPT_ERR]);
// Autocrypt (level 1): letters bring the key of their sender along. Nobody vouches for such a key, so it is kept apart,
// nothing is encrypted with it before the user agrees, and signatures made with it stay SIG_UNTRUSTED.
// Tell it about every letter that comes in (not for spam, nor when dmarc is 2): the raw header block
void pgp_autocrypt_seen(const char *headers);
// The value of our own Autocrypt field, folded, without the name; false: we have no key for this address, or it is off
bool pgp_autocrypt_header(const char *from, Buf *value);
void pgp_autocrypt_get(bool *send, bool *prefer); // send: put our key into letters (on). prefer: ask others to encrypt (off)
bool pgp_autocrypt_set(bool send, bool prefer); // false: it could not be written, and holds only as long as the program runs
// Before a letter goes in the clear: AC_NONE somebody has no key; AC_DOUBTFUL possible, but a key is old or second-hand;
// AC_POSSIBLE; AC_SUGGEST all want it, or it answers an encrypted letter. Only show it; when the user says yes,
// pgp_autocrypt_accept, after which pgp_find, pgp_crypt_ready and pgp_encrypt know these keys
typedef enum { AC_NONE, AC_DOUBTFUL, AC_POSSIBLE, AC_SUGGEST } AutocryptAdvice;
AutocryptAdvice pgp_autocrypt_advice(const char *from, const char *const *to, bool answers_encrypted);
bool pgp_autocrypt_accept(const char *const *to);
typedef struct { char fingerprint[72]; bool prefers, accepted, changed, second_hand; i64 seen, last; } AutocryptPeer; // changed: another key than the one agreed to
bool pgp_autocrypt_peer(const char *email, AutocryptPeer *out);
void pgp_autocrypt_forget(const char *email); // NULL: everybody
// Where it is kept, sealed: the engine lends its store. Called from any thread, one at a time. Before that, and while the keyring is closed,
// what is learnt joins it when it opens, be that at the next start
typedef struct {
    bool (*open)(void);
    bool (*get)(const char *addr, Buf *out);
    bool (*put)(const char *addr, const void *p, size_t n); // p NULL: he is forgotten
    bool (*clear)(void);
    bool (*sure)(void); // all of that is on the disk, and stays there after a power cut
    bool (*late)(const char *addr, const void *p, size_t n); // while it is closed: written down so that only the keyring opens it. p NULL, at any time: it is not wanted any more
    bool (*waits)(int i, Buf *out); // open: the i-th of those that late has written down, in this run or an earlier one
} PeerStore;
void pgp_autocrypt_anew(void); // what is known lies in another place now: see dirs_apart
void pgp_autocrypt_store(const PeerStore *s); // reads and writes the disk: not on the interface thread. NULL: none any more
// The letter by which another program hands over a secret key. begin: the first digits of its code, to show, or ""
bool pgp_autocrypt_is_setup(const Mime *m, char begin[8]);
bool pgp_autocrypt_setup(const Mime *m, const char *code, char err[CRYPT_ERR]);
void smime_open(const Mime *m, const char *passphrase, CryptoResult *out);
bool smime_import(const u8 *p12, size_t n, const char *passphrase, char err[CRYPT_ERR]);
bool smime_sign(const char *p, size_t n, const char *email, Buf *out, char err[CRYPT_ERR]);
bool smime_encrypt(const char *p, size_t n, const char *const *emails, Buf *out, char err[CRYPT_ERR]);
bool smime_has(const char *email, bool secret); // quick. Whether somebody's certificate was withdrawn is looked up behind it, and told by ListStore.news
bool smime_withdrawn(const char *email, char name[256], i64 *when); // there would be a certificate for him, but it was withdrawn
// The lists of withdrawn certificates (smime_crl.c). The engine lends its sealed cache and its way to the web. All of it is called from any thread
typedef struct {
    bool (*get)(const char *key, Buf *out);
    bool (*put)(const char *key, const void *p, size_t n);
    // urls: one on each line, asked in turn until fn says that it can use what came; at last fn with p NULL if none did. fn runs on a thread of the web, with a copy of `about`
    void (*fetch)(const char *urls, const void *about, size_t n, bool (*fn)(const void *p, size_t n, const void *about, size_t about_n));
    void (*news)(void); // something more is known
} ListStore;
void smime_lists_store(const ListStore *s); // NULL: from now on none
void smime_lists_allow(bool on); // the setting: may lists be loaded? What is here already is used all the same
void cert_show_day(char out[60], i64 t); // "3 December 2026" (crypto/x509.c)
const char *smime_list_why(const Withdrawn *w); // of UNSURE: a sentence
void smime_look_again(CryptoResult *r); // after news: what is known by now of a signature that was good. Quick
// The certificates of people, one's own first, then by name; those that only stand between them and a root are left out.
// Returns how many there are, which may be more than max. It reads the folder of the keys each time: keep the answer,
// and ask again after an import or a deletion. secret: the private key is here too. expired: over, or not begun yet
typedef struct { char name[256], email[256], issuer[256], fingerprint[72]; bool secret, expired; i64 from, until, withdrawn; } CertInfo; // withdrawn: when, or 0
int smime_certs(CertInfo *out, int max);
// For good. Where CertInfo.secret is set the private key goes too, and nobody can bring it back: every letter that was
// encrypted for this certificate can then never be read again on this computer, the old ones in the mailbox included,
// also when the certificate has expired or another one has taken its place, unless the .p12 file is still somewhere.
// So the caller must ask first, in these words, with the name and the address, and offer to cancel; key_too says that
// the person has agreed. Without it a certificate with a private key stays, and the answer is false.
// Somebody else's needs no question: letters to them can no longer be encrypted, and it comes back with their next
// signed letter. false: nothing was there, or it could not be deleted (then it is still in the list)
bool smime_delete(const char *fingerprint, bool key_too);

// ── PDF: reading for previews, writing for printing ─────────────
typedef struct Pdf Pdf;
Pdf *pdf_open(const void *p, size_t n);
int pdf_pages(Pdf *p);
Image *pdf_render(Pdf *p, int page, int width);
void pdf_text(Pdf *p, int page, Buf *out);
void pdf_close(Pdf *p);
// The same for documents that somebody else made: read in a box (sys/box.h), never here. For our own there is pdf_open.
// p has to stay until pdf_foreign_close. The flag of image_cancel counts. Any thread, one at a time for each document
typedef struct PdfForeign PdfForeign;
PdfForeign *pdf_foreign_open(const void *p, size_t n); // NULL: it cannot be read, or see pdf_foreign_lost
int pdf_foreign_pages(const PdfForeign *f);
Image *pdf_foreign_render(PdfForeign *f, int page, int width);
void pdf_foreign_text(PdfForeign *f, int page, Buf *out);
void pdf_foreign_close(PdfForeign *f);
bool pdf_foreign_lost(void); // about this thread's last call: no word on the file, its box died or took too long. Asking again gets a new box
bool pdf_write_pages(Image *const *pages, int n, Buf *out);
