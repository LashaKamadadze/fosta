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
// expands a series leaves out the occurrences that have one.
char *event_to_json(const CalEvent *e, const CalEvent *before, const char *calendar_jid);
// Only this occurrence: a patch for the master (OP_PUT with jids[0] = the master's jid). exception NULL: that occurrence is deleted
char *event_exception_json(const CalEvent *master, i64 occurrence, const CalEvent *exception);
// The series ends before `occurrence`; for "this and later ones", with a new event beside it
char *event_until_json(const CalEvent *master, i64 occurrence);
// OP_ANSWER: jids[0] is the event; the engine finds which guest we are and tells the organiser
char *event_answer_json(int status, const char *comment);
char *calendar_to_json(const Calendar *c, const Calendar *before);

// ── Contacts, identities, vacation ──────────────────────────────
// member_uid(id) gives the uid or jid of a contact in a group; NULL when there are no groups
// The photo in what contact_to_json gave (made: of a new one, not a patch); file: a JPEG, PNG, WebP or GIF, NULL: it is taken away.
// In a patch it is called CARD_PHOTO, whatever the server calls the one that is there: jmap_json_patched and the engine know that name
#define CARD_PHOTO "media/*"
char *contact_photo_json(char *json, bool made, const Buf *file); // takes json
const char *picture_type(const void *p, size_t n); // by content; NULL: none of those four
char *contact_to_json(const Contact *c, const Contact *before, const char *(*member_jid)(int id));
char *identity_to_json(const Identity *i, const Identity *before);
char *vacation_to_json(const Vacation *v);
void vacation_from_json(const char *json, Vacation *out);

// An event or contact for another account: what the old server had (NULL: nothing), changed by `patch`, without what only
// that server can say or find
// `shift`: how far an event moves in time with it, and its changed days too; `series`: it still repeats
char *object_moved_json(const char *raw, const char *patch, i64 shift, bool series);
// One changed day of a series, said property by property, so that what is not shown of it (its files) stays: whole, as
// event_exception_json has it, for `on`, the event as JSON; NULL when that knows no such day
char *exception_within_json(const char *whole, const char *on);
char *object_patched_json(const char *on, const char *patch);
char *patches_joined_json(const char *before, const char *then); // one patch that does both, one after the other; NULL: the second reaches into what the first sets
bool jmap_event_from_json(const Json *j, CalEvent *e, bool (*mine)(const char *email, void *user), void *user);
// "2026-12-24", "2026/12/24", "24.12.2026", "2026-12", "2026", "today", "yesterday", "7d", "2w", "3m", "1y": from when until when, in our own time zone
bool part_sealed(const char *type, const char *name); // a part of a letter that holds something encrypted
bool search_day(const char *s, i64 now, i64 *from, i64 *to);

void event_clear(CalEvent *e);     // frees what it holds, not the struct; ids stay
void contact_clear(Contact *c);
void email_clear_body(Email *e);
