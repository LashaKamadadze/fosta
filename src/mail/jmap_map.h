// The model's things as JMAP objects and back: for Op.json (OP_PUT, OP_ANSWER,
// OP_VACATION). All results are malloc'd JSON. Works without a connection, and
// in the demo.
//
// References. An object made here has no server id until the server answers, so
// wherever a jid is expected ("jids", "add", "parent", calendarIds in json) the
// id "#<temp>" names the thing made by the op with that `temp`. The engine puts
// the real one in when it knows it, also after a restart.
#pragma once
#include "base/json.h"
#include "mail/mail.h"

// Snoozed until: a keyword on the email, so that every device knows. The engine
// fills Email.snooze_until from it. Snoozing: OP_KEYWORDS adding kw_snooze(t),
// and OP_BOXES into the mailbox with ROLE_SNOOZED (made by the engine if the
// server has none: use the id "#snoozed"). "#archive", "#junk", "#trash",
// "#sent", "#drafts", "#templates", "#scheduled" work the same way.
// For a preview, in place: every run of spaces is one, hard ones and what has no width beside them included. Newsletters pad with those, and
// servers make a space of each line end (406). Returns s
char *few_spaces(char *s);
#define KW_SNOOZE "fosta-snooze-"
void kw_snooze(char out[40], i64 until); // "fosta-snooze-1767225600"
i64 kw_snooze_time(const char *keyword); // 0 if it is another keyword
// Keywords behind the flags of mail.h; F_SEEN: "$seen" and so on. NULL if a flag is not a keyword
const char *kw_of_flag(u32 flag);
u32 flag_of_kw(const char *keyword);

// ── Calendar ────────────────────────────────────────────────────
// before NULL: a whole new object. Otherwise a patch with what differs, which
// leaves alone everything on the server that we do not show.
// An exception (recurrence != 0) is its own CalEvent with the jid
// "<master jid>/<recurrence id>" and the master's uid. The master's exdates hold
// only occurrences that were deleted, never those with an exception: whoever
// expands a series leaves out the occurrences that have one. Single dates stand in rrule, "RDATE:" (pim/ics_rule.c).
char *event_to_json(const CalEvent *e, const CalEvent *before, const char *calendar_jid);
// The same for an event of which `raw` is all that the server has: guests and links go by their names there, so that what others have written beside is not touched. raw NULL: not known
char *event_patch_json(const char *raw, const CalEvent *e, const CalEvent *before, const char *calendar_jid, const char *calendar_before);
// A changed day that is deleted: all that the server had of it, malloc'd, NULL: nothing; and with that the order by which Undo brings it back. Takes json
char *event_day_there_json(const char *raw, const char *rid);
char *event_day_again_json(char *json, const char *there);
bool event_extra(const CalEvent *e, i64 t); // is this one of the single dates that a series has beside its rule (RDATE)? The server knows it as recurrenceOverrides/<time>: {}
// Only this occurrence: a patch for the master (OP_PUT with jids[0] = the master's jid). exception NULL: that occurrence is deleted
char *event_exception_json(const CalEvent *master, i64 occurrence, const CalEvent *exception);
// The same for guests who are to hear of it. Stalwart 0.15 writes about one day only to those who are named on it, and to whoever is named no longer that it is cancelled; Stalwart 1
// writes the same to all of them where nothing is left by which the day differs. So they are always named, and a day that is like the others again says when it is
char *event_told_json(const CalEvent *master, i64 occurrence, const CalEvent *exception);
// The series ends before `occurrence`; for "this and later ones", with a new event beside it
char *event_until_json(const CalEvent *master, i64 occurrence);
// OP_ANSWER: jids[0] is the event; the engine finds which guest we are and tells the organiser
char *event_answer_json(int status, const char *comment);
char *calendar_to_json(const Calendar *c, const Calendar *before);

// ── Contacts, identities, vacation ──────────────────────────────
// member(id) gives the uid of a contact in a group, or its jid; NULL when there are no groups
// The photo in what contact_to_json gave (made: of a new one, not a patch); file: a JPEG, PNG, WebP or GIF, NULL: it is taken away.
// In a patch it is called CARD_PHOTO, whatever the server calls the one that is there: jmap_json_patched and the engine know that name
#define CARD_PHOTO "media/*"
char *contact_photo_json(char *json, bool made, const Buf *file); // takes json
const char *picture_type(const void *p, size_t n); // by content; NULL: none of those four
char *contact_to_json(const Contact *c, const char *(*member)(int id)); // a new one
// Patches for a card that is there, as JSON. They name each thing by its path, "phones/p1/number", so that whatever we do not show or
// do not know stays as it is, to the byte:
char *contact_patch_json(const char *card, const Contact *from, const Contact *to, const char *(*member)(int id)); // what the person has made of `from`
typedef struct { const char *data, *blob; } ContactPhoto; // "data:…", or on the server
void jmap_contact_from_json(const Json *j, Contact *c, ContactPhoto *photo);
const Json *jmap_card_photo(const Json *card); // the entry of "media" that is shown: a photo, or where there is none the logo
char *card_step_json(const char *now, const char *from, const char *to);  // undo and redo: from one state of the card to another, without what somebody else has changed since
char *card_joined_json(const char *card, const char *other, bool (*same)(const char *a, const char *b, bool phone)); // everything that only the other one has
char *card_again_json(const char *card); // of one that was deleted: whole, to be made once more
char *identity_to_json(const Identity *i, const Identity *before);
char *vacation_to_json(const Vacation *v);
void vacation_from_json(const char *json, Vacation *out);

// An event or contact for another account: what the old server had (NULL: nothing), changed by `patch`, without what only
// that server can say or find
// `shift`: how far an event moves in time with it, and its changed days too; `series`: it still repeats
char *object_reaching_json(const char *now, const char *patch); // the same patch, where a way in it leads through what is not there it brings all from there on
bool object_has_all(const char *is, const char *patch); // does all stand in it that the patch would bring?
char *object_small_json(const char *raw); // of a card or an event what it is to be held against later: with a mark in the place of each file that lies in it
char *object_moved_json(const char *raw, const char *patch, const CalEvent *was, const CalEvent *is); // was, is: of an event, its days move as it does
// One changed day of a series, said property by property, so that what is not shown of it (its files) stays: whole, as
// event_exception_json has it, for `on`, the event as JSON; NULL when that knows no such day
char *exception_within_json(const char *whole, const char *on);
char *object_patched_json(const char *on, const char *patch);
bool said_over(const char *list, i64 now); // of answers that a calendar cannot say (calmodel.c, said_write): nothing in it is still to come
char *answer_patch_json(const Json *event, const char *day, const Json *say, bool (*me)(const char *email, void *user), void *user); // say: from event_answer_json; day: of a series, by its name there, NULL: all of it. NULL: we are not among the guests
char *patches_joined_json(const char *before, const char *then); // one patch that does both, one after the other; NULL: the second reaches into what the first sets
bool jmap_event_from_json(const Json *j, CalEvent *e, bool (*mine)(const char *email, void *user), void *user);
// "2026-12-24", "2026/12/24", "24.12.2026", "2026-12", "2026", "today", "yesterday", "7d", "2w", "3m", "1y": from when until when, in our own time zone
bool part_sealed(const char *type, const char *name); // a part of a letter that holds something encrypted
bool search_day(const char *s, i64 now, i64 *from, i64 *to);

void event_clear(CalEvent *e);     // frees what it holds, not the struct; ids stay
void contact_clear(Contact *c);
void email_clear_body(Email *e);
