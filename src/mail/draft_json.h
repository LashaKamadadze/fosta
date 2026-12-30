// A draft as JSON: the same for the engine's queue, the outbox and the copies of open letters.
#pragma once
#include "base/json.h"
#include "mail/mail.h"

enum { DRAFT_DATA = 12 << 20 }; // a larger file is not in it, also with data
void draft_put(JW *w, const Draft *d, bool data); // its members, into the object that is open; data: pasted files as well, up to 12 MB each
void draft_take(const Json *o, Draft *d);         // d is empty before
void draft_to_json(const Draft *d, Buf *out);     // a whole object, with data
bool draft_from_json(const char *s, size_t n, Draft *d); // without files of which only the name was kept

// The Message-ID of a draft: "<mark>.<when, in hex>.<which computer>@host", so its versions are found without any other
// memory. Who goes on with a version that was written on another computer begins a line of their own: the mark is then
// "<mark>-<line>", and the Message-ID "<mark>.<when>.<which computer>.<line>@host". Only what is of the same line has been
// read here and may be replaced or deleted; any other version holds words that are not here
const char *mark_here(void);                                       // this computer, for this person and these files: 8 characters
void mark_version(Buf *out, const char *mark, u64 when);           // appends the Message-ID of a version written here now, up to the @
bool mark_of(const char *message_id, const char *mark, u64 *when); // is it an earlier version of this very line?
bool mark_other(const char *message_id, const char *mark, bool *here_too); // or of the same letter, but another line? here_too: written on this computer all the same
char *mark_in(const char *message_id);                             // the mark to go on with, malloc'd; NULL: not one of ours
