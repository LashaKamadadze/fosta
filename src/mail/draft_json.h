// A draft as JSON: the same for the engine's queue, the outbox and the copies of open letters.
#pragma once
#include "base/json.h"
#include "mail/mail.h"

enum { DRAFT_DATA = 12 << 20 }; // a larger file is not in it, also with data: see mail_file_aside
void draft_put(JW *w, const Draft *d, bool data); // its members, into the object that is open; data: pasted files as well, up to 12 MB each
// The one door through which the bytes of a file go anywhere: as they were when it was attached and the composer had looked at them. False: they are not to be had, or the file was
// written to since. Nobody else reads OutFile.path or OutFile.was to send it. A thread of its own gets a copy with path (draft_from), sum and stamp, which is all that it needs
bool draft_bytes(const OutFile *f, Buf *out);
bool draft_bytes_of(const OutFile *f, Buf *out, u64 *stamp, size_t *size); // and from what they came. errno ESTALE: another file lies there by now
const char *draft_from(const OutFile *f); // where they are read when they are not in memory; NULL: nowhere on this computer
bool draft_is(const OutFile *f, const void *p, size_t n); // are these the bytes of that file? true as well when nobody knows
void draft_photo_again(OutFile *f);              // for the composer: one whose bytes are not here is made of the file it came from (OutFile.was), before anybody else reads that
struct stat;
u64 draft_stamp_of(const struct stat *st);       // OutFile.stamp of a file that is attached at this moment
u64 draft_stamp(const char *path);               // the file there as it is now; 0: none
bool draft_read(const char *path, Buf *out, u64 *stamp); // the bytes and the stamp of the same file, whatever happens at the path
bool draft_at_hand(const OutFile *f);            // it still lies where it came from, and nobody has written to it since it was read (OutFile.stamp). Else its bytes are written down with the draft, or beside it: nobody else has them
enum { FILE_MARK = 38 };                          // the length of an OutFile.mark, in small hex
void draft_marks(Draft *d);                       // each file gets one that has none yet, before anybody hears of it: no two of a letter have the same
const char *sealed_name(const char *finished, size_t *n); // parts.c: the Message-ID of a finished letter, without < >; of one in several parts that of the first. NULL: it has none
bool draft_mark_good(const char *s, size_t n);
u64 draft_sum(const OutFile *f);                  // of its bytes: OutFile.sum
void draft_take(const Json *o, Draft *d);         // d is empty before
void draft_to_json(const Draft *d, Buf *out);     // a whole object, with data
bool draft_from_json(const char *s, size_t n, Draft *d); // a file of which only the name was kept has neither path, blob nor data

// The Message-ID of a draft: "<mark>.<when, in hex>.<which computer>@host", so its versions are found without any other
// memory. Who goes on with a version that was written on another computer begins a line of their own: the mark is then
// "<mark>-<line>", and the Message-ID "<mark>.<when>.<which computer>.<line>@host". Only what is of the same line has been
// read here and may be replaced or deleted; any other version holds words that are not here
const char *mark_here(void);                                       // this computer, for this person and these files: 8 characters
void draft_wishes(const Draft *d, Buf *out); // what no field of a letter says: "sign; remind=1798761600". A draft carries it in X-Fosta-Draft, or it would be forgotten with this run (662)
void mark_version(Buf *out, const char *mark, u64 when);           // appends the Message-ID of a version written here now, up to the @
bool mark_of(const char *message_id, const char *mark, u64 *when); // is it an earlier version of this very line?
bool mark_other(const char *message_id, const char *mark, bool *here_too); // or of the same letter, but another line? here_too: written on this computer all the same
void letter_beside(char letter[17], int rev); // and the number of that letter: what is known of the other one, as how new it is here, says nothing about this one
char *mark_beside(const char *mark, int rev); // for an older copy that opens beside the letter of this mark (bring_back): the same one each time, and no other copy has it
char *mark_in(const char *message_id);                             // the mark to go on with, malloc'd; NULL: not one of ours
