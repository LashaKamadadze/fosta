// A finished letter made into a signed or encrypted one (RFC 3156, RFC 8551).
#pragma once
#include "pim/pim.h"

// A Bcc field stays too: the server removes it. With OpenPGP whoever is only in Bcc is hidden from the others, who
// can still see that there is one more key. S/MIME cannot hide anybody, so it refuses. So a letter with somebody in Bcc
// goes through pgp_crypt_letters, which makes them messages of their own.
typedef enum { CRYPT_PGP, CRYPT_SMIME } CryptKind;
// msg is what mime_build wrote. Its Content-* fields and body move inside; the other fields stay outside,
// the subject among them. from is the address to sign as; the letter is also encrypted for from, so that it
// can be read again. to is everybody who gets the letter, ends with NULL. The passphrase is for OpenPGP only
bool pgp_crypt_mail(CryptKind kind, const char *msg, size_t n, const char *from, const char *const *to, bool sign, bool encrypt,
                const char *passphrase, Buf *out, char err[CRYPT_ERR]);
// The same for a letter as a whole; to: everybody in To and Cc, bcc: the others, both end with NULL. Who is hidden is what the letter
// says, not what its header looks like by then (652). When it is encrypted and somebody is only in Bcc, out holds several messages (mail/parts.h):
// one for To, Cc and the writer, with the Bcc field, for Sent; and for each of the others one that is encrypted for
// them and the writer alone, without that field. With nobody in To or Cc, the first in Bcc takes their place
bool pgp_crypt_letters(CryptKind kind, const char *msg, size_t n, const char *from, const char *const *to, const char *const *bcc,
                bool sign, bool encrypt, const char *passphrase, Buf *out, char err[CRYPT_ERR]);
// Can we encrypt for all of them? The first one we cannot is written to missing
bool pgp_crypt_ready(CryptKind kind, const char *const *to, char missing[256]);
