// Between the model (model.c and friends: owns all data, interface thread) and
// the engine (jmap.c, store.c: network and disk threads). The interface never
// sees this file.
#pragma once
#include "mail/mail.h"
#include <stdio.h>

// ── Model → engine: one change to carry out on the server ───────
// The model has already applied it locally. The engine keeps ops in order per
// account, writes them to disk, sends them when it can, and retries. If the
// server refuses, it calls model_op_failed and refetches the objects.
typedef enum {
    OP_KEYWORDS,      // jids: emails; add, remove: JMAP keywords
    // Whatever takes a letter out of a mailbox is decided by where it lies on the server at that moment: it leaves the mailboxes
    // in `remove`, stays in any other, and is left alone when it lies in none of them any more
    OP_BOXES,         // jids: emails; add, remove: mailbox jids
    OP_DESTROY,       // jids: emails; remove: the mailboxes in which the person saw them. Destroyed is only what lies nowhere else
    OP_BOX_NEW,       // name, parent; temp: our id until the server gives one
    OP_BOX_SET,       // jids[0]: mailbox; json: the properties to patch
    OP_BOX_DEL,       // kind FOR_GOOD: the person was told that its letters are deleted with it. Else they go into the trash
    OP_DRAFT,         // draft: save to the drafts mailbox, replacing draft->draft_email
    OP_SEND,          // draft; temp: outbox id; json: the finished message (RFC 5322) of a letter that is signed or encrypted; parent: the number under which it came into doubt before, whose finished message the engine has kept
    OP_UNSEND,        // temp: outbox id; name "later": it was for a certain time, so the server may hold it
    OP_PUT,           // kind, temp or jids[0], json: create or patch a CalendarEvent, Calendar, ContactCard, Identity
    OP_DEL,           // kind, jids; json: of a contact that was merged into another one: its card, as far as the other one has it
    OP_SIEVE,         // json: the script text; name: its name; parent: a fingerprint of the one it was built from
    OP_VACATION,      // json: VacationResponse properties
    OP_ANSWER,        // jids[0]: event; json: participation patch, sent to the organiser
    OP_WITHDRAW,      // remove: files that the letter goes on with and that lie only there, "back/... size blob name" with tabs between: the draft goes when they are here (kept_back_name). draft_id: Draft.id; name: its mark; jids: its email, if it has one. No version of this draft may stay on the server or still go there. temp: for engine_withdrawing
    OP_FILED,         // draft (send_at: when it went), json as for OP_SEND, temp: outbox id; jids: the draft it was written from. Into Sent it goes, and never to anybody: a letter in doubt that has arrived
    OP_BRING,         // a letter of another account comes here (op_moves says which), into add[0]. temp: its name until it has an id. json: by what it is known ("mid", "subject", "size", "date"), the mailboxes it leaves there ("boxes"), and keywords that it gets or loses on the way ("on", "off"). copy: it stays there as well
} OpType;
// Behind an address may be another server tomorrow, and there the same few characters name something else. So what is kept for longer goes with the mark of the one that it is of
const char *engine_store(int account);                   // that of now; "": there is none yet
bool engine_store_was(int account, const char *mark);    // it is of one before. "": was there any?
typedef struct Op {
    OpType type;
    int account, temp;
    char **jids; int n;
    char **add; int n_add;
    char **remove; int n_remove;
    char *kind, *name, *parent, *json;
    Draft *draft;     // owned
    int whose;        // how many of the ids somebody has vouched for (op_id); foreign: one was of another account
    bool foreign, quiet, back, copy; // copy: see OP_BRING. back, of an OP_DESTROY: a letter that was to come here is not to come, or to go again; temp: that of the OP_BRING, for by then the letter may have an id.
                      // quiet: guests hear nothing of it; of an OP_KEYWORDS: read by being opened, so a refusal is no news to anybody. back: an OP_DEL that calls off the move of what it names
    int draft_id;
    u32 group;        // of an OP_KEYWORDS or OP_BOXES: one gesture, as "spam" is a mailbox and a keyword. They go together, and where one of them is refused for a letter, so is the other. 0: it stands alone. Of a ContactCard: one was merged with others. The first of them has to be done before the rest, and if it is refused, so are they
    int from; char *from_jid;  // an OP_PUT that makes something which lies in another account now (op_moves)
    bool fresh;       // an OP_PUT that makes an event whose uid was invented here for it: nobody else can have one. Not so in a file or an invitation, which have their own (674)
    char store[17], from_store[17]; // engine_store when its ids were put in: an order may be made, and given only seconds later
    i64 seen[4];      // of an OP_ANSWER: start and end of what was answered, in the calendar and in the letter. 0: not known
    char own[33];     // of an OP_SEND: what its Message-ID begins with, up to the @; "": the engine makes one up. The outbox knows the letter in Sent by it
    bool apart;       // goes by itself, and not joined with what the same gesture orders for the same event
} Op;
Op *op_new(OpType t, int account);
// An id is a few characters, and the same ones name other things in other accounts. So whoever puts one into an op
// says whose it is: an op with an id of another account, or with one nobody has vouched for, does not get past
// engine_push. For jids, and for the mailboxes in add and remove of OP_BOXES and OP_DESTROY
void op_id(Op *o, char ***list, int *n, int account, const char *jid); // appends a copy
void op_word(Op *o, char ***list, int *n, const char *word);           // what belongs to nobody: keywords
// This OP_PUT makes anew what lies in another account under `jid`. Only when the server has it, the old one is deleted there;
// until then the old one is not shown, and if it fails, it is there again
void op_moves(Op *o, int account, const char *jid);
bool engine_photo(const void *image, Buf *out); // the file behind a picture that came with a contact, as somebody else made it; false: there is none, or it is no longer here
char *engine_by_uid(int account, const char *uid, bool by_now); // the contact's id, as he was shown last; by_now: as the server calls him since, which the model may not have heard yet; NULL: nobody has it
bool engine_all_shown(int account);              // all that lies on the disk is here, and what an earlier run has made
char *engine_named(int account, const char *ref); // "#17": the id that the server has given it; NULL: none yet
char *engine_object(int account, const char *kind, const char *jid); // as the server last told it, JSON; NULL: not known
char *engine_moved_from(int account, const char *kind, const char *jid, int to); // one that waits here to be made, and lies in that other account still: how it was there when it set out (object_small_json); NULL: it does not, or nobody knows
char *engine_object_goes(int account, const char *kind, const char *jid); // also of one that is only on its way there, by our name for it ("#17"): as its order has it
// What is on its way from `to` into `account` under the name `jid` ("#17") is called off; the jid it still has in `to`, or NULL: too late, or never
char *engine_move_back(int account, const char *kind, const char *jid, int to); // kind "Email": a letter (OP_BRING)
bool engine_comes(int account, const char *jid); // is this a letter on its way from another account?
void engine_told(int account, const u64 *but, int n); // a window has said all that was refused, but for these: only now it is forgotten, or the next start says it again
u64 engine_telling(void); // the refusal that the model hears of right now (model_op_failed). 0: none
int engine_bringing(int *to, int *all, bool *slow); // slow: they wait, since a server takes only so many in an hour. so many letters are still on their way from one account into another; to: into which, 0: several. all: so many were on their way together
void op_free(Op *o);

void engine_start(void);                    // reads accounts and the cache, calls model_* for what it finds, connects
void engine_stop(void);                     // sends what it can within a second, saves
void engine_push(Op *o);                    // takes ownership
void engine_push_all(Op *const *ops, int n); // those of one gesture, in one record: after a crash all of them are there, or none. A series that is cut in two loses all days that follow if only the first half of that is
void engine_sync(void);                     // also tries a locked keyring again
void engine_start_afresh(void);             // the key of our files is lost for good, says the person: new files; the old ones are kept aside
bool engine_key_file(void);                 // engine_locked, and it is the file with the passwords that does not open
bool engine_key_lost(void);                 // engine_locked, and waiting does not help: offer engine_start_afresh
bool engine_key_full(void);                 // engine_locked, and it is not the keyring: there is no room on the disk for a key
bool engine_locked(void);                   // the keyring does not give the key: nothing is read or saved, waiting letters stay where they are
bool mail_kept(void);                       // everything that waits is on the disk, too: ops, and the files of letters. Never waits for the disk; when something is missing the engine tries again at once
int engine_pending(void);
int engine_account_pending(int account);      // of it and of what is shared with it, without letters and drafts: those the model knows better
bool engine_online(void);
void engine_probe(const char *email, const char *server, const char *user, const char *secret, bool token, SetupState *st);
int engine_add_account(const char *email, const char *name, const char *url, const char *user, const char *secret, bool token);
void engine_remove_account(int id);
void engine_save_account(const Account *a); // name, colour
void engine_want_body(const Email *e);
void engine_blob(int account, const char *email_jid, const char *blob, const char *name, const char *type, BlobFn fn, void *user);
void engine_blob_shown(int account, const char *email_jid, const char *blob, const char *name, const char *type, BlobFn fn, void *user); // only to be seen: no letter goes out with it. So it is here without a connection too, also when nobody had looked who was behind the one over which it came
void engine_file_blob(int account, const char *email_jid, const Draft *d, int file, BlobFn fn, void *user); // the same for a file of a letter that is being written: also when its blob has another name by now
bool engine_blob_begin(int account, const char *blob, const void **p, size_t *n); // of a picture that lay on the disk when its letter was read from there. Never waits
void engine_source(int account, const char *email_jid, BlobFn fn, void *user);
void engine_upload(int account, const void *p, size_t n, const char *type, void (*fn)(const char *blob, const char *err, float progress, void *user), void *user);
// The files of a letter that is sent are copied, sealed, for as long as it can be taken back: the person may delete them, or pull out the stick they are on.
// Their name is a blob id like that of a file that waits to be uploaded. letter, rev: those of its Draft
#define KEPT_BACK "back/"
static inline void kept_back_name(const char *letter, int rev, int file, char out[80]) { snprintf(out, 80, KEPT_BACK "%.16s/%d/%d", letter, rev, file); }
// One that is brought from the server before its draft goes has no version: "back/LETTER/0/x" and its mark (OutFile.mark)
void engine_back_name(const char *letter, const char *mark, char out[80]);
void engine_letter_kept(const char *letter, int rev); // a copy of this open letter is on the disk; INT_MAX: it was sent, or nobody wants it any more. Until then the server's draft of it stays, when the letter goes on without it
void engine_letter_open(const char *letter);          // it was over, and lies open again
bool engine_draft_waits(int account, const char *mark, Draft *out); // see draft_waits_here
void engine_draft_waits_over(void);         // and draft_waits_over
bool engine_back_comes(const char *kept);   // an order still waits that brings the files of its letter here, as from an open draft while the disk is full
bool engine_back_there(const char *kept);   // "#kept/back/...", of either kind
bool engine_back_has(const char *letter, int rev, int file);  // is that sealed copy on the disk?
void engine_back_gone(const char *letter, int rev, int files); // it has arrived, or nobody wants it back: those of this version go, and all others that there are of the letter
void engine_back_list(const Draft *d, bool sent);            // before a copy is made: which ones there are. sent: those of this version are to come, and earlier ones go that no file of d names any more
bool engine_back_put(const char *blob, const void *p, size_t n); // writes one, "#kept/back/..."; false: it is not on the disk. Waits for the disk: not on the interface thread
bool engine_goes_by(int account, int temp, const char *message_id); // is this the name of the letter that waits, or came into doubt, under this number?
void engine_finished_gone(int account, int temp); // a letter that was in doubt has left the outbox: its finished message is not needed any more
#define SEALED_KEY "op-sealed/" // and a mark: see engine_sealed. With an OP_WITHDRAW it goes in one record (engine_push_with)
void engine_sealed(const char *mark);        // the same where there is no order to be given
bool engine_was_sealed(const char *mark);
// The person wants a letter of the outbox back, whatever the account says of itself. TAKEN: it will not go, and OP_UNSEND has to follow.
// Else nobody can stop it any more: it is on the wire, or the server has it for its time, and we have no line to it. That is decided here, for good
typedef enum { TAKEN, TAKEN_TOO_LATE, TAKEN_NO_LINE } TakenBack;
TakenBack engine_take_back(int account, int temp);
bool engine_on_the_way(int account, int temp); // that would say no now
bool engine_withdrawing(int temp);           // that OP_WITHDRAW, or one of an earlier run, has not looked at the server yet
void engine_upload_stop(int account, void *user); // that upload is not wanted any more: fn is told so, soon
void engine_watch(int account); // its mailbox is on the screen. No server tells of news in what others share: it is looked for more often then
void engine_unsure(int account, const char *jid); // another letter looks like this one: does the server still have it under this id?
void engine_older(int account, const char *box_jid); // fetch further back; NULL: everywhere. Letters come, or model_nothing_older
void engine_search(int account, const char *query, int token); // on the server; answers with model_search_result
typedef void (*ImportFn)(const char *jid, const char *err, void *user); // jid: its id on the server now, "" when it was there already; NULL: it is not there
typedef struct { u32 flags; i64 date; const char *mid; bool look, sure; } ImportAs; // flags: F_SEEN, F_STAR, F_ANSWERED, F_FORWARDED. date: where its header has none, 0: nothing known. mid: its Message-ID, NULL: none. look: it may lie there already, and only the server can tell. sure: date counts, whatever the header says
void engine_import(int account, const void *rfc822, size_t n, const char *box_jid, const ImportAs *as, ImportFn fn, void *user); // waits for a connection as long as it takes, and tries again
void engine_imports_stop(bool (*unwanted)(void *user)); // those that have not set out yet: their fn is not called any more
void engine_remote(const char *url, BlobFn fn, void *user);
void engine_post(const char *url, const char *body, void (*fn)(bool ok, const char *err, void *user), void *user); // one-click unsubscribe
#define FOR_GOOD "for-good"
// Small things kept locally, per key: labels, rules, templates, recent searches, people written to, blocked, snoozed
bool engine_waiting(Email *e);              // lays over a letter that the server does not have yet what is still to be done with it (an earlier run). False: it is to be destroyed
void engine_save_blob(const char *key, const char *json);
void engine_push_with(Op *o, const char *key, const char *json); // engine_push and engine_save_blob in one: after a crash both are on the disk, or neither, and the op begins only then
char *engine_load_blob(const char *key);    // malloc'd or NULL

// ── Engine → model: always on the interface thread ──────────────
Account *model_account(int id, const char *email); // finds or creates
Mailbox *model_box(int account, const char *jid);  // finds or creates; fill it in, then model_changed(CH_BOXES)
void model_box_gone(int account, const char *jid);
void model_nothing_older(int account, const char *box_jid); // to engine_older: there is nothing that is not here; NULL: in no mailbox
void model_box_called(int id);                      // its name or its place is another one now, and not by us: rules name it
Email *email_known(int id); // as email_get, but also one that is hidden: the draft of a letter in the outbox
int model_box_id(int account, const char *jid);
Mailbox *act_box_held(int account, const char *jid); // one that was deleted here while the server has not heard of it, as Undo would bring it back; NULL: it is none
Email *model_email(int account, const char *jid, const char *thread_jid); // finds or creates
void model_email_ready(Email *e, bool is_new);     // after filling it in: rebuilds its thread, indexes it; is_new: arrived now, notify
void model_email_gone(int account, const char *jid);
Email *model_find(int account, const char *jid);
const Email *model_draft_was(const Draft *d);      // the draft that this letter was, NULL: there was none
void model_body(Email *e, BodyState state);        // html, text, files, headers have been set
void model_keywords(Email *e, const char *const *kw, int n); // sets flags and labels, minding ops still waiting
Calendar *model_calendar(int account, const char *jid);
CalEvent *model_event(int account, const char *jid);
void model_event_gone(int account, const char *jid);
void model_calendar_gone(int account, const char *jid);
AddressBook *model_book(int account, const char *jid);
void model_book_gone(int account, const char *jid);
Contact *model_contact(int account, const char *jid);
void model_contact_gone(int account, const char *jid);
typedef enum { SENT_NO, SENT_YES, SENT_DOUBT } Sent; // the last: the connection broke, and nobody can tell whether it went out
void model_sent(int outbox, Sent how, const char *error);
// A letter that leaves in several parts, before model_sent: somebody has it, so it cannot be taken back any more; To and Cc have
// it, and only copies for Bcc are in doubt: jid is the letter that lies in Sent, NULL if that was said before
void model_begun(int outbox);
void model_partly(int outbox, const char *jid);
void model_temp_used(int temp); // this number names something of an earlier run that is still on the disk: none of this run may be the same
// A letter of an earlier run that still waits. The outbox may not know it: it is written a moment later than the op, and the
// program can end in between. Before anything is said about it with model_sent. answers, forwards: ids, or NULL
void model_answer_name(Draft *d, const char *message); // an order of an earlier run: if it is an answer to an invitation that an earlier version gave any name, it gets the one that it has now
bool model_undone(int temp); // an earlier run has written down that this letter was taken back
void model_account_gone(int id); // it was removed, and an earlier run could not clear everything away: what stands of it beside its letters
void outbox_account_gone(int id); // the letters that wait in it go with it; said again for one that an earlier run could not clear away
void model_no_account(int temp); // the account that this letter was written in is not here any more: it goes out through no other one by itself
void model_called_off(int temp); // an earlier run has ordered that: when the outbox does not know it, it is written down there now
void model_outgoing(int account, int temp, const Draft *d, i64 made, i64 when, const char *answers, const char *forwards);
bool outbox_knows(int temp);                       // a letter with this number waits, or is in doubt
void model_op_failed(const Op *o, const char *why); // shows why, in plain words
void model_letters_twice(int account, int n, const char *why); // they have come into the other account, and could not go from this one
// Not failed: a draft that the server refuses stays among the ops and is tried again until it is saved or thrown away
typedef enum { DRAFT_DROPPED, DRAFT_REFUSED, DRAFT_LACKS } DraftNews; // a newer version goes in its place; refused, and why; saved, but not with all its files
void model_draft_files(int account, int temp, const char *const *names, int n); // saved, or on the server for later: its files are called otherwise there. Old and new in turn; before model_put_made
void model_draft_news(int account, int temp, DraftNews what, const char *why);
void model_box_made(int temp, const char *jid);
char **model_words(const Email *e, Arena *arena, int *n); // its keywords, as the server calls them
void model_letter_copied(int email, int account, const char *jid, char *const *boxes, int n, char *const *kw, int n_kw); // a copy that an earlier run has ordered: it is shown there from now on
void model_put_made(const char *kind, int temp, const char *jid); // kind "Letter": one of another account is here now; "LetterThere": it had been here before
typedef enum { SEARCH_GOES_ON, SEARCH_DONE, SEARCH_CUT, SEARCH_OFFLINE, SEARCH_FAILED, SEARCH_MOST } SearchEnd; // whole; another one came in between: ask again when it is wanted; no connection; the server did not answer; it has more than SEARCH_FULL
enum { SEARCH_FULL = 1000 };
void model_search_result(int token, int account, const char *const *jids, int n, SearchEnd end); // every search that was asked for hears its end, once
void account_say(Account *a, const char *what); // something did not go through: said in the settings and, once, in the window. a: may be NULL
static inline void account_unsay(Account *a, const char *text) { // it need not be shown any more; NULL: nothing need
    for (int i = a->says.n; i-- > 0;) if (!text || str_eq(a->says.v[i].text, text)) { free(a->says.v[i].text); vec_del(&a->says, i); }
}
void model_says(int account, const char *what);     // to the person
void model_heard(int account);                     // is there anything left that no window has said? Else engine_told
void model_changed(u32 what);                      // tells the interface, once per loop turn
void model_kept_again(void);                       // the locked files have opened: what they hold joins in

// ── Demo ────────────────────────────────────────────────────────
void demo_fill(void);                       // builds the made-up mailbox through the model_* calls
bool engine_is_demo(void);                  // then ops succeed after a moment, nothing touches disk or network
