// The mail model as the interface sees it. Everything here is called on the
// interface thread and answers at once from memory; the engine behind it (demo
// or JMAP) sends changes to the server afterwards and reports back through
// mail_on_change.
#pragma once
#include "base/base.h"

// How long a pointer lasts. Every *_save, *_update and *_delete, act_undo and act_redo put a new object in the place of the
// old one: a Contact, CalEvent, Calendar, Label, Rule, Template or Identity taken before the call is gone after it, and so are
// the strings in it. What the server sends does the same between two turns of the loop. Keep the id and ask again with *_get;
// copy a name that is needed afterwards. A Mailbox and an Email keep their place as long as they exist, their strings do not.

typedef struct { char *name, *email; } Addr;
typedef Vec(Addr) Addrs;

typedef enum { ROLE_NONE, ROLE_INBOX, ROLE_ARCHIVE, ROLE_DRAFTS, ROLE_SENT, ROLE_TRASH, ROLE_JUNK, ROLE_SNOOZED, ROLE_SCHEDULED, ROLE_TEMPLATES } Role;
// Mailboxes that are really searches; ids below zero
typedef enum { SMART_ALL_INBOXES = -1, SMART_UNREAD = -2, SMART_STARRED = -3, SMART_ATTACHMENTS = -4, SMART_TODAY = -5, SMART_ALL_MAIL = -6, SMART_SAVED = -100 } Smart;

typedef struct { char *id, *name, *email, *signature_html; Addrs reply_to, bcc; } Identity;
typedef enum { ACC_OK, ACC_CONNECTING, ACC_OFFLINE, ACC_AUTH, ACC_ERROR } AccState;
typedef struct { char *text; bool letter; u64 refusal; } Heard; // letter: it names one, so the account need not be named as well. refusal: engine_telling
typedef struct {
    int id;             // ours, stable across restarts
    char *name, *email;
    u32 color;
    bool demo;
    AccState state;
    char *error;        // what is wrong and what to do
    bool proxy;         // ACC_OFFLINE, and it is by way of a proxy: then error may be about that, and "offline" would not be the whole truth
    bool told, news;    // told: it is not about the connection, but one thing that did not go through; news: and there is something in says that a window may show
    Vec(Heard) says;     // what no window has shown yet, the oldest first (681)
    Vec(u64) unsaid;     // of too many, the refusals that this run does not show any more: the next one does
    char *unsaved;      // why the password could not be saved: this account works only until the program ends. NULL: it was
    double sync;        // progress of the first sync, 0..1; 1 when done
    Vec(Identity) identities;
    u64 quota_used, quota_total;
    bool can_send_later, can_sieve, can_vacation, can_calendar, can_contacts;
    bool oauth;         // signs in through the server's own page: with ACC_AUTH offer that again (account_sign_in), not a password field
    int parent;         // not 0: somebody else's mail or calendar, shared with this account of ours. No identities; what may be done stands in the mailboxes
    bool readonly;      // nothing in it can be changed
    bool loaded;        // what this computer kept of it has been read, with what still waits for the server
    i64 max_files, max_file; // bytes the server takes: all files of one letter together, and one of them; 0: not known
    bool can_share;     // the server knows other people, to share with: may_share
    bool sieve_ids;     // its rules can name a mailbox by its id (RFC 9042)
    bool can_busy;      // the server tells when others are free: mail_busy
} Account;
typedef struct {
    int id;             // ours, > 0
    int account;
    char *jid, *name;
    int parent;         // 0: top level
    Role role;
    int unread, total, sort;
    bool favorite, collapsed, may_rename, may_delete, may_add, subscribed;
    u32 color;
    // More rights, for shared ones: all true in a mailbox of one's own. Not may_remove: letters cannot be moved out or deleted, only copied
    bool may_remove, may_seen, may_keywords, may_child;
    bool may_share, shared; // may_share: ask the function of that name. shared: others see this one of ours
    i64 read_to; // all of it was marked as read then, and some is still to be fetched: what is older comes as read. 0: no
    i64 read_down; // with it: they come from the newest to the oldest, and it has got as far as this date
    int odd;       // so many more than it gives the server counts in it, or than are shown: nobody asks for them again (model_nothing_older)
} Mailbox;
typedef struct { char *part, *blob, *name, *type, *cid; u64 size; bool inline_; char *mark, method[16]; } Attachment; // mark: OutFile.mark, of a draft that Fosta has saved. method: of a calendar, what its head says that it is for (REQUEST, CANCEL …), or ""
enum { F_SEEN = 1, F_STAR = 2, F_ANSWERED = 4, F_FORWARDED = 8, F_DRAFT = 16, F_JUNK = 32, F_MUTED = 64, F_PINNED = 128, F_ATTACH = 256,
       F_INVITE = 512, F_IMPORTANT = 1024, F_SIGNED = 2048, F_ENCRYPTED = 4096, F_MDN_ASKED = 8192, F_BULK = 16384, F_NOTICE = 32768,
       F_OPAQUE = 65536, F_INSIDE = 131072 }; // signed as one piece, which only the reader can look into; something encrypted lies inside: ask email_seal
typedef enum { BODY_NONE, BODY_LOADING, BODY_READY, BODY_FAILED } BodyState;
typedef struct {
    int id;             // ours, > 0, stable while running
    int account, thread;
    char *jid;
    Vec(int) boxes;     // mailbox ids
    u32 flags;
    Vec(int) labels;    // label ids
    Addrs from, to, cc, bcc, reply_to;
    char *subject, *preview;
    i64 date, sent;     // received, sent (unix time)
    u64 size;
    char *written;      // it shows a draft as it was written here last: then date and size are our own guess, and message_id is that of an earlier version, or missing. The mark that the server's copy bears in its name (Draft.mark), or "". NULL: all as the server gave it
    char *message_id, *in_reply_to, *references;
    i64 snooze_until, send_at;
    // The body, after mail_want_body
    BodyState body;
    char *html, *text;  // either may be NULL
    bool flowed;
    bool cut;           // the server did not give all of it: never to be saved, passed on or called the letter
    Vec(Attachment) files;
    char *headers;      // the raw header block
    char *list_unsub, *list_unsub_post, *list_id;
    int spf, dkim, dmarc; // 0 unknown, 1 pass, 2 fail
    bool judged;        // the server that took it in has written down what one of these said, be it that nothing speaks for the sender
} Email;
typedef struct {
    int id, account;
    Vec(int) emails;    // oldest first
    u32 flags;          // union; F_SEEN only when all are read
    i64 date;           // of the newest one in the list that was asked for
} Thread;
typedef struct { int id; char *name, *keyword; u32 color; } Label;

// ── What changed; the interface redraws and drops what it derived ─
enum { CH_ACCOUNTS = 1, CH_BOXES = 2, CH_EMAILS = 4, CH_BODY = 8, CH_CALENDAR = 16, CH_CONTACTS = 32, CH_SETTINGS = 64, CH_OUTBOX = 128, CH_SEARCH = 256, CH_CERTS = 512 }; // CERTS: whether certificates were withdrawn
typedef void (*ChangeFn)(u32 what, void *user);
void mail_on_change(ChangeFn fn, void *user);
typedef void (*NewMailFn)(const Email *e, void *user); // for notifications
void mail_on_new(NewMailFn fn, void *user);
u64 mail_version(void);

void mail_init(bool demo); // loads accounts and the cache; demo: a made-up mailbox, no network, nothing written
void mail_shutdown(void);
bool mail_locked(void);      // the keyring does not give the key of our files: nothing is saved; mail_sync_now asks again
bool mail_key_full(void);    // it is not the keyring: the disk is full, and there is no key yet
bool mail_key_file(void);    // it is the file with the passwords: the settings say what can be done
bool mail_key_lost(void);    // and it will not come back: offer mail_start_afresh, behind a question
void mail_start_afresh(void); // new files; the old ones are set aside, not deleted

// ── Accounts ────────────────────────────────────────────────────
int account_count(void);
Account *account_at(int i);
Account *account_get(int id);
const Heard *account_next(Account *a); // the next thing that nobody has shown yet; NULL: there is none
void account_shown(Account *a, const char *text); // and now the person can read it: only after that it may be forgotten
char *account_heard(Account *a, bool *letter); // both, for a window: the next one, to be freed; NULL: there is none
typedef struct { bool done, ok; char text[768]; char url[256]; int step;
    bool needs_ok; char host[256];
    int ways;           // after account_ways: WAY_*, how people can sign in there
    char code[64];      // while signing in WAY_CODE: the person types this in at the page `visit` (st->url is its short form)
    char visit[1024];   // the page. WAY_BROWSER: it has been opened already; keep a button for opening it again
} SetupState; // needs_ok (with done, not ok): `host` would get the password; show it, and after a yes call account_accept_host and account_probe again. step: 0 looking up, 1 connecting, 2 signing in, 3 first sync
void account_probe(const char *email, const char *server, const char *user, const char *secret, bool token, SetupState *st); // asynchronous; fills st
enum { WAY_PASSWORD = 1, WAY_BROWSER = 2, WAY_CODE = 4 }; // password or token; the server's own page in the browser; a code typed in on any device
void account_ways(const char *email, const char *server, SetupState *st); // which the server offers, without any secret: st->ways when done and ok; needs_ok as in account_probe
void account_sign_in(const char *email, const char *server, int way, SetupState *st); // WAY_BROWSER or WAY_CODE. When ok: account_add(email, name, st->url, NULL, NULL, true); the engine keeps the tokens
void account_sign_in_stop(SetupState *st);     // the person has changed their mind; st still gets its done
void account_accept_host(const char *email, const char *host); // the person said yes to st->host
int account_add(const char *email, const char *name, const char *url, const char *user, const char *secret, bool token);
void account_remove(int id);
int account_unsent(int id, const int *open, int n); // its letters that wait to be sent, and its drafts that are only here: they go with it. open: drafts that stay, since they lie open
int account_held(int id); // letters for later that its server has: they do not go with it, they go out at their time (1041)
int account_waiting(int id); // everything else that the server does not have yet and that goes with it: changes, answers to invitations, letters being imported; also in what others share with it
void account_set(int id, const char *name, u32 color);
void account_save_identity(int id, const Identity *i); // id NULL: new
void account_delete_identity(int account, const char *identity);
void mail_sync_now(void);
bool mail_online(void);
int mail_pending(void); // actions not sent yet
// The window's small files (file_later in base.h) go the same way as its orders. begin: before anybody reads one: what the last run could not get rid of is written now. end: the last of all, waits so
// long at most, and leaves the rest to the next start. drop: nothing of it is wanted any more
void mail_files_begin(void);
void mail_files_end(double seconds);
void mail_files_drop(void);
int mail_sent_as(int outbox);    // the number that the engine has the letter by; 0: it is over
bool mail_sent_kept(int as); // of this letter all is on the disk, or soon certain (mail_certain): the worker may be busy for a minute until it can say mail_kept
bool mail_kept(void);   // everything that waits is on the disk; never blocks
// A letter lies in one place that outlives the program: in its open copy (app/compose_keep.c) or in the outbox. So the copy goes only when what took its
// place is on the disk, and a start that finds both asks here which of them counts
bool mail_to_disk(void); // everything that mail_kept speaks of is there for certain, also when the power goes. Any thread but that of the interface: it waits for the disk
int mail_removing(void);       // so many accounts that were removed are just being deleted, with their mail and password
bool mail_removed_left(void);  // of one that was removed something is still there, as a password in a closed keyring. It is known, and gone on with later
bool mail_read(void);    // what the last run left has been read, or cannot be
void mail_cache_limit(u64 bytes); // of bodies and attachments kept on this disk; 1 GB until said otherwise. The least recently used go first
u64 mail_cache_size(void);        // about how much it is now

// ── Mailboxes ───────────────────────────────────────────────────
int box_count(void);
Mailbox *box_at(int i);    // in display order: roles first, then the tree
Mailbox *box_get(int id);
Mailbox *box_role(int account, Role r);
int box_create(int account, const char *name, int parent);
void box_rename(int id, const char *name);
void box_move(int id, int parent, int sort);
void box_place(int id, int parent, int before); // among the mailboxes of parent, just above `before`; 0: as the last one. One undo step. Those with a role have a place of their own: not they, nor above them
void box_delete(int id);
void box_set(int id, bool favorite, bool collapsed, u32 color);
void box_empty(int id);    // trash and spam
void box_mark_read(int id);
int smart_unread(int smart);

// ── Reading lists ───────────────────────────────────────────────
typedef enum { SORT_DATE, SORT_SENDER, SORT_SUBJECT, SORT_SIZE, SORT_UNREAD } Sort;
enum { FILT_UNREAD = 1, FILT_STAR = 2, FILT_ATTACH = 4, FILT_TO_ME = 8, FILT_PEOPLE = 16, FILT_NOTICES = 32, FILT_NEWS = 64 };
typedef struct { int box; int account; Sort sort; bool ascending, threads; u32 filter; int label; const char *search; } Query; // account 0: all
typedef enum { PART_NONE, PART_HERE, PART_FAILED, PART_SOME, PART_MOST, PART_LOOKED, PART_UNSEEN } SearchPart; // not everything was searched: no connection; the server did not answer; either, but not of all accounts; it
// has more than a thousand; than the thousand that it was looked into; and letters that could not be looked into are left out
typedef struct { int *v; int n; bool searching; bool more; SearchPart part; } List; // thread ids, or email ids when !threads; valid until the next change
List mail_list(const Query *q);        // cached; cheap to call for every frame
// Date and pin of row i of the list asked for last, without making its Thread: the view goes over all of them whenever one changes
bool mail_list_row(int i, i64 *date, bool *pinned);
int mail_missing(int box);             // so many letters of this mailbox are on the server and not here yet
bool mail_list_more(const Query *q);   // scrolled near the end: fetch older mail. false: none is coming, for nobody can be asked just now or has more
bool mail_unread(const Query *q);      // is there anything for mail_mark_read
void mail_mark_read(const Query *q);   // the letters that this list shows, and no others; of a whole mailbox also those still to be fetched
Email *email_get(int id);
int email_find(int account, const char *jid); // by its name on the server, for what was kept over a restart; 0: not here, or not loaded yet
// Behind the address may be another server by then, and there that name is another letter's. So a file that outlives this run has it with the mark of the server that it is of
char *mail_name(const Email *e);                  // malloc'd, for such a file
char *mail_name_read(int account, const char *name);   // malloc'd, out of one, also of an earlier version; NULL: of a server that is not behind this address any more
Email *mail_named(int account, const char *name); // as model_find
Thread *thread_get(int id);
void rows_ahead(const int *rows, int i, int n, bool threads); // the i-th of these threads, or letters, is about to be looked at: what follows is fetched meanwhile
void email_free(Email *e);             // one that was made outside the model, out of a file or a sealed letter; those of email_get stay
// Did it come encrypted, also when that is wrapped in a signature or in what a list has added. SEALED_UNKNOWN: it is signed in one
// piece that has not been opened yet. What answers a letter goes out in the clear only after SEALED_NO
typedef enum { SEALED_NO, SEALED_YES, SEALED_UNKNOWN } Sealed;
Sealed email_seal(const Email *e);
void email_seal_found(int email, bool sealed); // the reader has opened it: kept with the letter, also for the next start
// The HTML of this letter itself (not of one inside it) has been laid out, and there is nothing to see: its styles hide every word. If
// its text part has words, `html` is NULL from now on, as after html_hollow, also for the next start; the old string goes after the frame
void email_hollow_found(int email);
// The HTML part has neither words nor pictures and the text part has words: some scripts and gateways send such letters. In the
// letters of email_get this is settled already: `html` is NULL then, and so is a `text` that is blank beside an HTML part
bool html_hollow(const char *html, const char *text);
// Where the parts of a draft stand in its HTML, by the same scan: places, never a reading. `ours`: the element in which this program wraps a
// quotation. Of other programs' marks, and wherever its end is in doubt, everything up to </body> is quotation: a stranger's words never
// become the person's own. A signature whose end is in doubt is none. Not there: at == end
typedef struct { size_t at, in, in_end, end; bool ours; } HtmlPart; // the element from at to end; what is inside of it from in to in_end
void html_parts(const char *html, size_t n, HtmlPart *signature, HtmlPart *quote);
bool html_element(const char *html, size_t n, const char *name, HtmlPart *out); // the first one of this name; in doubt up to the end
// Whether it may stand beside or inside of other HTML: simple tags only, each one ended in turn, nothing left open that could swallow what
// follows, nor an end too many that would end what is around it. In doubt false. marks false: nor may it look like a quotation or a signature
bool html_closed(const char *html, size_t n, bool marks);
bool html_is_blank(const char *html, size_t n);   // no words, pictures, lines, lists or tables
bool html_has_format(const char *html, size_t n); // more than lines of plain text
// A letter that is quoted while the box hangs cannot be cleaned: then it is kept packed in the quotation, as text that nothing can get out of
void raw_pack(const char *html, Buf *out);
bool raw_packed(const char *html);
char *raw_open(const char *html);   // with the original in its place, malloc'd: only for whoever reads it in the box, or for its words. Never saved, never sent
bool raw_clean(char **html);        // cleaned now, before anybody gets it. May take seconds; on the interface thread it gives up after a quarter of one. False: the box was lost, nothing has changed
// A quotation from here on is packed by draft_reply and draft_forward at once, for the box needs a moment that nobody at the window has (458).
// quote_clean is raw_clean for it, on any thread; text: the letter's own, which is quoted when nothing of its HTML could be seen
enum { QUOTE_LONG = 1 << 16 };
bool quote_clean(char **html, const char *text);
void html_words(const char *html, size_t n, Buf *out); // adds the words of any HTML, without a parser and in one pass: for previews and lines. What a style hides is among them; from any thread. plain.c
void mail_want_body(int email);        // loads it; CH_BODY when there
// fn is called once, when the body is here: before this returns if it is here already. ok false: it could not be loaded within some
// seconds, or the letter is gone. Whatever takes the words of a letter along (an answer, a forward, a draft that goes on) waits for this
void mail_when_here(int email, void (*fn)(int email, bool ok, void *user), void *user);
typedef void (*BlobFn)(const void *data, size_t n, const char *err, void *user);
void mail_blob(int email, const char *blob, BlobFn fn, void *user); // attachment data, cached: to be seen
void mail_blob_sent(int email, const char *blob, BlobFn fn, void *user); // the same, for a letter that goes out with it
bool mail_blob_begin(int email, const char *blob, const void **p, size_t *n); // the first bytes of a picture in a letter, if they are at hand already. Never waits; what p points to lives until the next call into the loop
void mail_source(int email, BlobFn fn, void *user); // the raw message
void mail_remote(const char *url, BlobFn fn, void *user); // a remote picture, when allowed; no cookies, no referrer

// Search terms: from: to: cc: subject: has:attachment is:unread in:box label: before: after: on: larger: smaller: filename: "phrase" -not OR
typedef struct { const char *text; const char *detail; int kind; int id; } Suggestion; // kind: 0 term, 1 person, 2 mailbox, 3 label, 4 recent, 5 saved
int mail_suggest(const char *input, int cursor, Suggestion *out, int max);
void search_remember(const char *q);
int search_save(const char *name, const char *q); // returns its smart mailbox id
void search_unsave(int smart);
void search_rename(int smart, const char *name);
int saved_count(void);
const char *saved_at(int i, const char **query, int *smart);

// ── Acting: on emails, all at once, undoable ────────────────────
void act_flag(const int *emails, int n, u32 flag, bool on);
void act_seen(const int *emails, int n);           // read by being opened: sent, but no entry in the undo history
void act_move(const int *emails, int n, int box);
void act_copy(const int *emails, int n, int box);
bool act_crosses(int email, int box);           // that mailbox belongs to another account, and the letter may go there: not one that waits to be sent, nor a draft
int mail_crossing(int *account, int *all, bool *slow); // so many letters are still on their way into another account; which one (0: several), and how many there were. slow: a server takes only so many in an hour
void act_archive(const int *emails, int n);
void act_trash(const int *emails, int n);       // the whole letters, wherever they lie; from the trash, and only there: for good
// A letter may lie in several mailboxes. `from` is the one that is looked at: a mailbox, SMART_ALL_INBOXES for the inbox of
// each account, 0 where none is meant (a search, All mail). What also lies in another one only leaves that one
int email_elsewhere(const Email *e, int from);  // another mailbox where it lies and stays, 0: none. Trash, spam, drafts and scheduled do not count
// Mailboxes that somebody else shares may allow less. One question for every way in, a button as well as a key: what would the deed
// change on each letter, and do the mailboxes it lies in and those it goes to allow that? The act_* functions ask it too and leave
// alone what they may not touch. In accounts of one's own everything is allowed
typedef enum { DEED_ARCHIVE, DEED_DELETE, DEED_DESTROY, DEED_JUNK, DEED_NOT_JUNK, DEED_MOVE, DEED_COPY, DEED_SNOOZE, DEED_WAKE, DEED_SEEN, DEED_FLAG, DEED_MUTE, DEED_UNMUTE } Deed; // FLAG: star, pin, label
typedef enum { MAY, MAY_NOT_LEAVE, MAY_NOT_ENTER, MAY_NOWHERE, MAY_NOT_MARK } May; // NOWHERE: the owner does not share the mailbox it would go to
typedef struct { int n; May why; int box, account; Role role; } MayNot; // how many letters may not, and why the first of them; role: of the mailbox that is missing
int act_kinds(const int *emails, int n, int *out); // for looking alone: letters that stand for all of them. Of these some may exactly when of all some may. 0: they are all our own, so all may
int act_allowed(Deed d, int *emails, int n, int to, int from, MayNot *why); // puts those that may first, in their order, and says how many; to: for DEED_MOVE and DEED_COPY, 0: anywhere. why may be NULL. Changes nothing
int act_changed(int *emails, int n); // keeps those that the last action has changed, and says how many
MayNot act_left_alone(void); // by the act_* since the last call; n 0: nothing
bool act_stuck(MayNot *why); // the way back from the last action is not allowed: do not offer Undo
void act_forget(bool back);  // that last action can no longer be undone (done again); the one before it can
typedef struct { int gone, stay, moved, things, events, people, groups; bool all; } NotBack; // letters that are no longer there, letters that would lie in no mailbox and so stay, letters that somebody else has moved since, events, contacts and groups of contacts that are gone, a mailbox, label, rule or search that is gone. all: nothing would come back
NotBack act_lost(bool back);    // what act_undo (act_redo) cannot bring back of the last action, because of what others have done since
u64 email_place(int id);     // where a letter lies, to compare it later; 0: gone
int act_still(int *emails, const u64 *place, int n); // keeps those that still lie there; how many
void act_delete(const int *emails, int n, int from);    // into the trash
void act_destroy(const int *emails, int n, int from);   // for good; an undo has some seconds
void act_move_from(const int *emails, int n, int box, int from);
void act_archive_from(const int *emails, int n, int from);
int box_doomed(int id);                         // how many of the letters that are here emptying the trash or the spam destroys
int box_lost(int id);                           // how many letters box_delete destroys, since nobody knows a trash for them: only where somebody else's is not shared. -1: they go there
bool box_unfetched(int id);                          // some of its letters are still to be fetched
void act_junk(const int *emails, int n, bool junk);
void act_label(const int *emails, int n, int label, bool on);
void act_snooze(const int *emails, int n, i64 until); // 0 wakes it
void act_mute(const int *emails, int n, bool on);
void act_block(const char *address, bool on);
bool is_blocked(const char *address);
int blocked_count(void);
const char *blocked_at(int i);
// What takes long goes on a little at a time (act.c): how far it is, and Stop, after which it goes back and nothing of it stays
enum { LONG_IMPORT = 1, LONG_DELETE, LONG_UNDO, LONG_REDO };
bool act_long_goes(float *part, int *kind, bool *stopping); // false: there is none
void act_long_stop(void);
extern double act_long_piece;
void act_long_end(void);                        // now, all of it
typedef void (*FlipFn)(bool back, bool stopped, const char *name);
bool act_flip_long(bool back, FlipFn then);     // the last action is very large: it is taken back (done again) so, and then `then` is called. True also while one is at it. False: act_undo and act_redo do it
bool act_undo(char *what, int max);             // undoes the last action and names it: "Archived 3 conversations"
bool act_redo(char *what, int max);
void act_group_begin(void);                     // what is done until the end is undone in one go; nests
void act_group_end(const char *what);           // names it: "Merged two contacts"
const char *act_last(void);                     // what undo would undo, or NULL
void act_unsubscribe(int email, void (*done)(bool ok, const char *text, void *user), void *user);
void act_read_receipt(int email, bool send);

int label_count(void);
Label *label_at(int i);
Label *label_get(int id);
int label_create(const char *name, u32 color);
void label_update(int id, const char *name, u32 color);
void label_delete(int id);

// ── Writing ─────────────────────────────────────────────────────
typedef struct { char *name, *type, *cid; char *path; Buf data; char *blob; u64 size; float progress; char *error; int blob_in; char *kept; u64 sum; int no; char *was; int spot; u64 stamp; char *mark; char store[17]; char *sha; } OutFile; // path: where it lies until the composer has read it; then data has its bytes, as they go, and was says where they came from. sum (draft_sum): the hash of those bytes, 0: nobody has read it yet, or nobody knows. stamp (draft_stamp): the file at path as it was when it was attached, or the one at was when it was read; the second is only in memory. sha: of the same bytes as sum, when they have been read for the copy; store: which one blob is a name of (engine_store); no: the upload or the download that runs for it: another file may have its name and its size (655)
    // mark: which file it is, for as long as the letter is written (draft_marks). It goes with the file into each saved draft, and comes back from there: names, sizes and places can be alike. A picture in the text has its cid for that
    // blob_in: the account its blob lies in, worthless in another one; 0: nobody has said.
    // kept: the sealed copy that has these bytes; if the next one never reaches a full disk, this one is still there (580).
    // was, spot: the file that data was read from, and what was done with it then (compose_photos.c). Those bytes are not written down: they are made of that again
    // sum: of data, or of bytes that are not written down with it, so that another copy which has them can be told from one of an exchanged file (589)
enum { SPOT_NOT_LOOKED, SPOT_LOOK, SPOT_NONE, SPOT_TAKEN, SPOT_STAYS, SPOT_WANTED, SPOT_UNSURE, SPOT_OUT, SPOT_AS_IT_IS, SPOT_DETAILS, SPOT_BUSY }; // OutFile.spot. DETAILS: as TAKEN, and no place was found among what was left out. TAKEN: written anew without the place and the rest. STAYS: it says where, and goes so. UNSURE: a kind that is not known. OUT: as TAKEN, because the person said so, which holds whatever is attached later. AS_IT_IS: it is to be read in, and not changed. From BUSY on it is being looked at
typedef struct {
    int id;                 // of this draft while running
    int account; char *identity;
    Addrs to, cc, bcc, reply_to;
    char *subject, *html, *text;
    bool plain;
    Vec(OutFile) files;
    int reply_to_email, forward_email; bool as_attachment;
    bool redirect;          // somebody's letter passed on as it is: none of it is the writer's own
    int draft_email;        // the saved draft it came from
    i64 send_at;            // 0: now
    bool ask_receipt, sign, encrypt; int priority; // -1, 0, 1
    i64 remind_at;          // if nobody has answered by then
    char *sealed;           // signed or encrypted: the finished message (RFC 5322), sent as it is
    char *from;             // the address it is written as. By it the sender is found again when the identity has another id by now, or none; not found it is said, and nothing goes out as somebody else (653)
    char *mark;             // names this letter for good, also over a crash: each version of its draft carries it to the server (draft_name)
    char letter[17];        // the same letter on this computer: it stays when Encrypt gives it another mark. rev: how often it was written down here
    int rev;
    bool unsent;            // Send was pressed, and it has not gone: for draft_save, which notes it with the version that it gives to the server (draft_saved_unsent)
} Draft;
void draft_free(Draft *d);
void draft_file_out(Draft *d, int i);
void draft_copy(Draft *to, const Draft *from);
// The letters of this account that these two lists of Message-IDs name; drafts are none. missing: one that they name is not here.
int emails_named(int account, const char *list, const char *more, int **out, bool *missing); // out: malloc'd
int email_last(void);                     // the highest number a letter has: another one says that letters have come
bool mail_kept_comes(const char *kept); // or it is not yet, and is still on its way from an open draft: that one stays until then
bool mail_kept_there(const char *kept); // the sealed copy that an OutFile.kept names is on this disk
void mail_draft_blob(const Draft *d, int i, BlobFn fn, void *user); // what the server has of a file, also where no letter of that account is at hand: of a draft in somebody else's mailbox
void draft_save(Draft *d);                      // to the drafts mailbox, soon
void draft_save_now(const Draft *d);           // what draft_save was given last is ordered at once, and not together with what comes in the next second
bool draft_safe(const Draft *d);                // the server has what draft_save was given last
const char *draft_trouble(const Draft *d);      // why the server did not take what was saved last, or which file it has not got; NULL: nothing is wrong. Until a save has succeeded, over a restart too
void draft_discard(Draft *d);
void draft_name(Draft *d);                      // gives it a mark, if it has none: before anything of it is kept
char *draft_saved_mark(const char *letter);   // and its mark, malloc'd; NULL: not known
void draft_waits_over(void);                   // nobody asks for these any more: they leave the memory
bool draft_waits_here(int account, const char *mark, Draft *out); // the newest version of it has not left yet: this is the draft in its order. out is empty before
bool draft_saved_unsent(const char *letter);   // and was Send pressed then, and the letter had not gone (Draft.unsent)?
int draft_saved_rev(const char *letter);       // the version of it (Draft.rev) that was given last to be saved among the drafts on the server, in this run or an earlier one; 0: none, or it was taken from there
int draft_find(int account, const char *mark);  // the newest version of that draft, as an email; 0: not here, or not loaded yet
// No open version of it may stay on the server, nor go there: what waits is not sent, what is there is looked for by the
// mark, and goes. d is a new letter afterwards: without email and id, with another mark. Returns a number for draft_taken
int draft_take_back(Draft *d);
void mail_letter_kept(const char *letter, int rev); // the copy of an open letter is on the disk, as it was at that rev; INT_MAX: there is none any more, and nobody wants it
int draft_take_back_mark(Draft *d, int account, const char *mark); // the same for a mark that the letter had before
bool draft_was_sealed(const char *mark);         // it was taken back because Encrypt was on. Known for 60 days, over a crash and a power cut; false while the keyring is locked after a start
int draft_taken(int number);                    // 1: the server has been looked at, and nothing of it is left there; 0: not yet; -1: it could not be removed, and the person was told
void draft_attach(Draft *d, int file);          // starts the upload of files.v[file]
int mail_send(const Draft *d, double undo_seconds); // returns an outbox id; copies d
const char *mail_unsend_why(void);              // why it said no just now, a sentence
u64 mail_certain_when(void);                   // has all of it brought to the disk: what was done until now is there for certain from this on (never 0),
int mail_certain(u64 when);                    // is it now? -1: the disk took nothing, and it is tried again. Nothing is called sent or not sent before a power cut could no more turn it round. Never waits
void mail_unsend_unsure(const Draft *d, bool full); // it was taken back, and the disk took nothing: that is said (1125). Not full: called off at the start, and the disk has not answered yet
bool mail_unsend(int outbox, Draft *out);       // within the time, before send_at, and as long as it failed or its account has no connection
int mail_posted_join(Draft *copy);        // the outbox has a later version of it, which lacks the bytes of a file that this copy has: it becomes that version, with them, and is taken back. The number of that (mail_have_again), or 0
bool mail_posted(const Draft *copy);        // the letter of this copy was sent: it lies in the outbox, or has gone. May take it back from there, when the copy has more than that
void mail_posted_whole(const char *letter); // the outbox has its pasted files as well
bool mail_outbox_has(const char *letter);
int mail_unsent(const Draft *copy);         // before mail_posted and mail_posted_join: if it opens now, was it to go, as far as the person knows? 0: taken back, or in doubt, and that is said; -1: nobody knows anything of this version
void mail_files_back(Draft *copy);          // it is open again: files that are gone where they were have been copied when it was sent
void mail_back_gone(const char *letter);    // it was closed or thrown away: nobody wants the sealed copies of its files any more. Nothing happens while the outbox has it
bool draft_has_copies(const Draft *d, const char *letter); // is it that letter, or does one of its files lie in a sealed copy that was made for it?
bool mail_file_sealed(Draft *d, int file);      // the file is gone or is another one by now, and the letter was about to go when the program ended: a copy may lie there that no order names yet. True: kept names it; its hash says later whether it is the right one
const char *mail_file_aside(Draft *d, int file); // a file that is only in memory, and too large for the composer's own copy, or that lies only where it was taken from, gets a sealed one beside it: under this name it has to be written now (mail_aside_put). NULL: it needs none, or it is there
bool mail_file_back(Draft *d, int file);         // the original is gone, and that copy of it takes its place, as a blob of ours. False: it is there, or there is no copy
bool mail_too_long(const Draft *d);             // no store takes an order with so many words
bool mail_file_bare(const OutFile *f);           // it lies only where it was taken from: no sealed copy is there, or can be
bool mail_aside_put(const char *name, const void *p, size_t n); // false: it is not on the disk. Any thread but that of the interface
int mail_taken_back(void);                     // the number of the last taking back. One letter may be sent and taken back more than once: neither its mark nor its number says which time
void mail_have_again(int taken_back);          // what came back then is on the disk in the composer's own copy: the outbox need not keep it as well. Until then it does, also over a restart
// state 0: it can still be taken back for some seconds; 1: on its way, or it waits for the connection (offline); 2: failed, see error; 3: scheduled.
// email: the letter itself. It is in sight from the first moment, in Sent (or Scheduled) and in its conversation, and is not sent before
// outbox_for says id 0. While it waits mail_unsend gives it back as a draft, to be changed or thrown away
typedef struct { int id; const char *subject; const char *to; i64 when; int state; const char *error; int email; bool offline, doubt, begun, again, partly, rests; } OutItem; // rests: see outbox_copies_wait: nothing can be done with it yet. // partly: it lies in Sent, and this is about some of those it was for: a copy in doubt (again), or somebody who was refused. again: state 2, and it can go as it is (outbox_retry). Not a signed or encrypted one whose finished message is gone: that has to be made anew, so it can only be taken back. doubt: state 2, but it may have arrived: nobody can tell. begun: somebody has it already, so it cannot be taken back, only sent to the rest
OutItem outbox_for(int email);                  // id 0: this letter does not wait
OutItem outbox_copies(int email);               // this letter lies in Sent like any other, and may be moved and deleted; but copies of it for Bcc are in doubt (state 2), or on their way once more. id 0: none
const char *outbox_message(int id);             // the finished message of one that is neither signed nor encrypted: an answer to an invitation, a receipt. NULL: it is a letter like others. Gone with the next change
// A letter of which only the last version counts (an answer to an invitation): its name is made of what it is about, so that it is found again after a new start
enum { ANSWER_NAME = 'i' };                     // no other letter's name begins so
OutItem outbox_last(const char *letter, int before); // the last version of it that waits or has failed; before: the one before that. id 0: none
int mail_send_instead(const Draft *d, bool *after); // the only way to send such a letter: those before it are called off first. after: one of them may be on its way or has perhaps arrived, and this one goes behind it
int mail_next_rev(const char *letter);          // for a new version of it: after all that were ever sent
int outbox_count(void);
OutItem outbox_at(int i);
void outbox_retry(int id);
void outbox_copies_wait(const char *why);       // why: what he is told, in English; NULL: they are read. After a start: the composer has not read its copies yet. What was taken back may open from there in a moment, with later words: until then it is neither sent nor taken back from here, else it goes and lies open as well
void outbox_let_be(int id);                     // state 2 with doubt, and it has arrived: it leaves the outbox and lies in Sent like any other, on the server too, as soon as there is one. Nothing is sent
Identity *draft_sender(const Draft *d);         // NULL: nobody was chosen, or he is not there any more (Draft.from)
bool draft_from_email(int email, Draft *out);   // continue a draft. False while its words are not here: mail_when_here, or they would be replaced by an empty letter
void draft_reply(int email, bool all, const char *quote_html, Draft *out); // quote_html NULL: the whole letter
void draft_answers(int email, bool all, Addrs *to, Addrs *cc); // whom it goes to: adds them to empty lists
const char *subject_base(const char *s);         // without Re: and the like
void draft_writes_as(const Email *e, Draft *d);  // as the address that this letter was sent to
void draft_reply_whole(int email, Draft *out); // the same for a letter that goes without having been opened: it waits for the box, and has both forms
void draft_forward(int email, bool as_attachment, Draft *out);
void draft_mailto(const char *url, Draft *out);
bool mail_import(const char *path, int box, char err[256]); // .eml, mbox; .msg only by files_read
void *mail_import_read(const char *path); // of a .msg, on a thread; and then, for mail_import. NULL: over
void mail_import_at_hand(const char *path, void *read);
int mail_imported(void); // how many letters the last mail_import brings; -1: very many, not counted yet; 0: nothing new
int mail_import_there(void); // after mail_import: a letter of it that was there already; 0: none that is known here
const char *mail_imports_over(void); // a sentence about one that is over, where not every letter came anew; NULL: nothing more to say. What the server refused stands with the account. Good until the next call
bool mbox_begins(const void *p, size_t n); // is this file an mbox?
typedef void (*ExportDone)(void *user, bool ok, const char *err); // in the loop, when a thread has written it: where the person chose the disk may hang
void export_save(const char *path, Buf *data, const char *missing, ExportDone done, void *user);
bool mail_export(const int *emails, int n, const char *path, bool mbox, char err[256]); // goes on after it returns: the file gets its name when it is whole
int exports_bad(void);                  // so many since the start were not written, or not with every letter; the account says why
int exports_from(int account);          // so many of them want letters of this account, or of one that hangs on it: they end with it, and nothing is left of what they wrote
void exports_gather(bool on);           // the letters for one are still being fetched: it counts as busy already
int imports_busy(void);                 // so many letters of imports are not on the server yet, at least: when the program ends now they are missing there
int exports_busy(void);                 // so many are still being written; when the program ends now they are thrown away
void file_unread(const char *path, char err[256]); // says why a file could not be read
void file_unwritten(char err[256]);                // and, from errno, why it could not be written
double import_seconds(size_t n); // how long a chosen file of this size is waited for

typedef struct { char *name, *subject, *html, *shortcut; int id; } Template;
int template_count(void);
Template *template_at(int i);
int template_save(int id, const char *name, const char *subject, const char *html, const char *shortcut); // id 0: new
void template_delete(int id);

// ── Rules and vacation ──────────────────────────────────────────
typedef enum { RF_FROM, RF_TO, RF_SUBJECT, RF_BODY, RF_LIST, RF_SIZE, RF_ATTACH, RF_HEADER } RuleField;
typedef enum { RO_CONTAINS, RO_IS, RO_NOT_CONTAINS, RO_STARTS, RO_ENDS, RO_OVER, RO_UNDER, RO_EXISTS } RuleOp;
typedef enum { RA_MOVE, RA_COPY, RA_LABEL, RA_READ, RA_STAR, RA_TRASH, RA_JUNK, RA_FORWARD, RA_STOP, RA_REJECT } RuleDo;
typedef struct { RuleField field; RuleOp op; char *value, *header; } RuleIf;
typedef struct {
    RuleDo action; int box, label; char *value;
    char *there, *there_id; int there_in; i64 there_at; // another computer has named a mailbox that is not known here yet: its path, its server id and account, and since when. NULL: no such thing
} RuleThen;
typedef struct { int id, account; char *name; bool on, any; Vec(RuleIf) ifs; Vec(RuleThen) thens; } Rule;
int rule_count(void);
Rule *rule_at(int i);
int rule_save(const Rule *r); // id 0: new; writes Sieve to the server
void rule_delete(int id);
void rule_move(int id, int to);
int rule_run(int id);         // now, on the inbox; how many matched
void rule_sieve(int account, Buf *out);
typedef struct { bool on; i64 from, to; char *subject, *text; } Vacation;
Vacation *vacation_get(int account);
void vacation_set(int account, const Vacation *v);

// ── Calendar ────────────────────────────────────────────────────
typedef struct { int id, account; char *jid, *name; u32 color; bool visible, readonly, is_default, may_share, shared; } Calendar; // may_share, shared: as in Mailbox
typedef struct { char *name, *email; int status; bool organizer, optional; u8 said; } Guest; // 0 waiting, 1 yes, 2 no, 3 maybe. said: of a day that has just got a time of its own, 1 + what he had said to all of them, for Undo
typedef struct {
    int id, calendar;
    char *jid, *uid, *title, *place, *notes, *url, *zone, *zone_odd; // zone_odd: what a file calls its zone, where nobody here knows that
    i64 start, end;
    bool all_day, busy, cancelled;
    char *rrule;            // RFC 5545, NULL if it happens once
    Vec(i64) exdates;
    Vec(Guest) guests;
    Vec(int) alarms;        // minutes before
    int my_status;
    i64 recurrence;         // this is the exception for that occurrence; without its series here: we were asked for that day only
    int sequence;           // RFC 5545: grows with every change by the organiser
    i64 stamp;              // RFC 5545, DTSTAMP: when this version of it was written; 0: not known. Orders two of the same sequence
    int letter;             // the email that brought it (event_from_email), 0: none
    char *raw;              // JSON; only of one that has been deleted here: all that the server had of it, for Undo
} CalEvent;
typedef struct { int event; i64 start, end; int says; } Occurrence; // says: see event_says
static inline int event_says(const CalEvent *e, int says) { return says ? says - 1 : e->my_status; } // our answer to this one of them. says: 1 and what was said of it alone where the calendar cannot say it; 0: nothing was
int cal_count(void);
Calendar *cal_at(int i);
Calendar *cal_get(int id);
int cal_save(const Calendar *c); // id 0: new
void cal_delete(int id, bool tell); // tell: guests and organisers of what is still to come get their letters, as if each had been deleted
void cal_delete_hears(int id, int *guests, int *organisers); // how many of its meetings they are, a series is one
int cal_range_all(i64 from, i64 to, const Occurrence **out); // the same, whole; until the next call
int cal_range(i64 from, i64 to, Occurrence *out, int max); // sorted, hidden calendars left out
typedef struct { int event; i64 start, at; int says; } Due; // a reminder: of which occurrence, and when
int cal_due(i64 after, i64 until, Due *out, int max); // those between the two, the first ones first, however long before its event one is
// What was said of it, and what was put off to `at`: kept over a restart, so by names that stay. day: CalEvent.recurrence
typedef struct { int account; char *uid; i64 day, start, at; bool snoozed; } DueNote;
void due_note(const CalEvent *e, i64 start, i64 at, bool snoozed);
int due_notes(const DueNote **out);
void due_forget(int i);
CalEvent *event_get(int id);
// scope 0: all, 1: only this one, 2: this and later ones. With an occurrence of a series e has the new times of that one, whichever scope: all the others move by as
// many days and clock minutes, with what has been changed or deleted among them. Without one e is the whole event. The rule is moved along when it is the old one
int event_save(const CalEvent *e, int scope, i64 occurrence);
void event_delete(int id, int scope, i64 occurrence);
// What was to become of an event that has the id of `is`, laid over what it is by now: another computer may have changed it since it was `was`, as while a question stands open.
// Malloc'd; NULL: it is no longer there, or that day of it. occurrence: as for event_save; it becomes the one that it is now
CalEvent *event_meanwhile(const CalEvent *was, const CalEvent *is, i64 *occurrence);
// Answers go to the organiser as a letter, from the address that was invited. true: one goes out
bool event_answer(int id, int status, const char *comment); // of a series: the days that were answered by themselves keep their answers
bool event_answer_all(int id, int status, const char *comment); // those days as well
bool event_answer_day(int id, i64 day, int status, const char *comment); // of a series this one alone
int event_day_said(const CalEvent *e, i64 day); // what was answered for it alone where the calendar cannot be written to, and so does not say it. 0: not known any more; -1: it is as the series
// What became of the last one of these two beside that. after: an earlier answer may be on its way already, so this one goes after it. missed: of days that were answered with it, those for which nothing goes out
typedef struct { i64 start, end; bool all_day; } AnswerDay;
typedef struct { bool after, offline; int n, n_told, n_said; AnswerDay missed[61], told[61], said[61]; } AnswerWent; // told: for these one goes out now; said: for these it had been said before
const AnswerWent *event_answered(void);
int event_answer_back(int outbox); // the letter of the outbox that is such an answer (outbox_message) is dropped, and the event has none any more. 0: too late (mail_unsend_why), 1: done, 2: dropped, and no event is known by it
bool event_answer_to(const CalEvent *asked, int status, const char *comment); // as it stands in a letter or a file: goes into the calendar of the account that was invited, or changes what is there
// The same for what the calendar has of it (`asked`), while `shown` stands on the card: whoever of us that is for answers, also where the calendar has another one of us
bool event_answer_as(const CalEvent *asked, const CalEvent *shown, int status, const char *comment);
OutItem event_reply(const CalEvent *e);         // the letter with our last answer, while it waits in the outbox; id 0: it is out
bool event_answer_name(const char *letter, char out[17]); // the name of such a letter, by its finished message; false: it is no answer
void event_called_off(const CalEvent *asked);   // the organiser has cancelled it: out of that calendar, and nobody is told
bool event_proposed(const CalEvent *e);         // its letter only proposes this (method COUNTER): what holds is in the calendar
bool event_keep(const CalEvent *asked);         // somebody else is asked to it, or a list that we are on: into the calendar, or the newer version of it, and nobody is told. false: there is no calendar for it
int event_known(const CalEvent *e);             // that event in the calendar of the account that was invited; 0: not there
// This one beside that. 0: it says the same (or is that one), 1: newer, -1: older, 2: from another organiser, who has no say
// over that one, 3: it says something else, and nothing tells which of the two is newer: only the person can. event_answer_to
// takes 1 and 3 over, event_answer(event_known(e)) answers what is in the calendar
int event_version(const CalEvent *e);
int event_my_answer(const CalEvent *saved, const CalEvent *shown); // what the calendar has of the address of ours that `shown` is for. Another one of us may have said something else
const Guest *event_me(const CalEvent *e);       // which guest we are, in the account of its calendar (without a calendar: in any); NULL: somebody else was invited
const Guest *event_organiser(const CalEvent *e); // whom an answer goes to; NULL: nobody
bool event_foreign(const CalEvent *e);          // somebody else is the organiser
// Guests are invited by the server, and only for an event that has an organiser: whoever asks others to come
int event_others(const CalEvent *e);            // how many guests there are beside us
typedef enum { TELLS, TELLS_SHARED, TELLS_OVER, TELLS_THEIRS } Tells; // whether the server writes to its guests, else why not: the calendar is one that somebody shares with us; it is over; somebody else is the organiser
Tells event_tells(const CalEvent *e);
void event_organise_as(CalEvent *e, const char *email); // the same, from this address of its account; NULL, or not one of its own: the first one
void event_organise(CalEvent *e);               // makes us the organiser, before event_save: the guests are invited then. Nothing where event_tells says no, or without guests
typedef enum { HEARS_NOBODY, HEARS_GUESTS, HEARS_ORGANISER } Hears; // whom the server writes to
Hears event_hears(int id, const CalEvent *now); // when the event becomes this; id 0: a new one, now NULL: it is deleted. The organiser: that we are not coming after all
Hears event_save_hears(const CalEvent *e, int scope, i64 occurrence); // what event_save would tell: the orders are made by the same list
Hears event_delete_hears(int id, int scope, i64 occurrence);
bool event_series(const CalEvent *e);           // one of several days: it repeats, or is a changed day of what does
Hears act_hears(bool back, const char **name);  // when the last action is undone, or else done again; name: what it is called
int event_from_email(int email, CalEvent *out, char method[16]); // the invitation in a letter; 1 if there is one
// A letter with the answer of a guest (method REPLY) to an event that we ask to. The server enters it by itself only when it is sure of the sender, and then also when it was said to an earlier
// time, so what is in the calendar may be another one: the person enters it, or takes it out, and nobody hears of that. false: there is nothing in the letter that could be entered
typedef struct { int event; const Guest *who; int said, has, more; bool old; } GuestSaid; // event: 0: it is not here. who: in e. has: what the calendar has of him, -1: he is no guest. old: said to another time. more: on so many other days of the same letter the calendar has something else
bool event_said(const CalEvent *e, GuestSaid *out);
bool event_late(const CalEvent *e, const Guest *g); // what the calendar has of this guest he said to another time than it is now, by his own letter. Looks for that letter and reads it: true may come later (CH_BODY)
bool event_day_new(const CalEvent *e);       // of a letter: one more single day of a series of which some are here already. The calendar of a guest holds one of them (Stalwart), the answer adds it
void event_said_enter(const CalEvent *e, bool in); // false: he has not answered yet
void event_letter_brings(int email, int at, const void *p, size_t n); // an invitation that stands in none of its files as the server knows them, but within one
int event_letter_days(const CalEvent *e);       // how many other days of its series the same letter names, each with something of its own; they are answered with it
CalEvent *event_letter_day(const CalEvent *e, int i); // the i-th of them, to be freed; NULL: there are no more
bool event_same_guest(const CalEvent *e, const CalEvent *day); // the same address of ours is asked to both. Else the day is not answered with e, but by itself (event_answer_to), or we are not asked to it
enum { LETTER_DAYS = 60 };                      // as many can be shown with it. Nobody answers for a day that he does not see
int event_letter_others(const CalEvent *e);     // and how many other events, or days of another organiser: they are neither shown nor answered with it
// The card of the letter says all that is in this file, as far as is known by now. false: there is more in it, or it is another one. at: which one of those that may hold dates (event_dates_in), for names
// may be the same; within: those that were in winmail.dat are counted by themselves
bool event_letter_file(int email, int at, bool within);
bool event_dates_in(const Attachment *f);
int event_unread(int email);                    // why there is no event from its file: 0: there is one, or nobody has looked yet; 1: it could not be read, and event_again may help; 2: not now, or not at all
void event_again(int email);
int event_find_uid(const char *uid);
bool event_begins(const CalEvent *e, i64 start);          // does it, or a day of it that is like the others, begin then?
int event_find(int account, const char *uid, i64 day); // for what was kept over a restart. day: of a series, and that one only if it differs from it; 0: not here
char *event_new_uid(void);                       // malloc'd: event_save keeps it, so an event can be known before it is saved
int event_conflicts(i64 from, i64 to, int except);
// When somebody is busy. Answers later, or at once from what is here. known false: nobody could say; a server that finds
// nothing counts as that too, as it answers the same when it may not tell. known and n 0: their calendar is here, and it is empty then
typedef struct { i64 from, to; int status; } Busy; // status: 0 busy, 1 perhaps, 2 away
typedef void (*BusyFn)(const char *email, const Busy *b, int n, bool known, void *user);
void mail_busy(int account, const char *email, i64 from, i64 to, BusyFn fn, void *user); // account 0: any that can
bool cal_import(const char *path, int calendar, char err[256]);
bool cal_take(CalEvent *const *v, int n, int calendar); // the same with events that have been read already; they stay the caller's, but for what says where they belong. False: there is none
int cal_imported(const int **ids); // the events of the last cal_import, those too that were here before
void cal_brought(int *fresh, int *newer, int *known); // adds how many of them are new, how many were here in an older version, and how many just as they are or newer
// cal_import reads the file in a box, which may take seconds. Read beforehand on a worker, and put at hand before cal_import asks for this path, it waits for nothing
void *cal_read(const char *path);
void *cal_read_text(const char *p, size_t n); // the same of what is no file here
void cal_at_hand(const char *path, void *read); // takes it. NULL, NULL: what nobody asked for goes
void cal_export(int calendar, const char *path, ExportDone done, void *user);
CalEvent *event_copy(const CalEvent *e);
void event_free(CalEvent *e);

// ── Letting others see it ───────────────────────────────────────
// Who else sees a mailbox, a calendar or an address book of ours, or one that somebody lets us share on, as the server has it now. fn is called once, later or at once, with
// everybody it is shared with after what was asked for, or with the reason why not. Nothing of it waits for a connection
typedef enum { SHARE_BOX, SHARE_CALENDAR, SHARE_BOOK } ShareKind;
// What somebody may do; which rights each of them stands for: RIGHTS in jmap_blob.c. SHARE_BUSY is there for calendars only: when one is busy,
// and not with what. SHARE_OTHER: rights that another program has given and that are none of these. It is only ever told, never asked for
enum { SHARE_NONE = -1, SHARE_BUSY, SHARE_READ, SHARE_WRITE, SHARE_ALL, SHARE_OTHER, SHARE_RENAMES = 16, SHARE_THERE = 32 }; // SHARE_THERE: beside any, for somebody who stands on the list: they get nothing if they do not any more. // SHARE_RENAMES: beside SHARE_ALL, where that was promised: see Shares.renames
typedef struct Principal Principal; // somebody the server names (principal.c). Never changes, and only the server's answer makes one: what was shown to the person is what is sent
Principal *principal_hold(const Principal *p); // it stays until principal_drop
void principal_drop(Principal *p);
const char *principal_address(const Principal *p), *principal_name(const Principal *p); // NULL: the server does not say
const char *principal_called(const Principal *p); // what the server calls them: only to be shown, to tell two of one name apart
bool principal_same(const Principal *a, const Principal *b);
bool principal_now(const Principal *p);      // the server names them so itself, at this moment. Else it was theirs when they shared something with us, and who has the address now it does not say
typedef struct { const Principal *who; int may; bool me; } Share; // me: it is somebody else's, and one of those who see it are we
typedef struct {
    const Share *v; int n;
    int most;               // the most that we can give, SHARE_READ to SHARE_ALL: of what somebody else shares with us not more than we have
    bool renames;           // SHARE_ALL of a calendar or an address book means that it can be renamed, too
    bool stuck;             // we may not share it any more: it only shows who sees it
    bool unsure;            // something was sent, and it could not be read what there is now: v says nothing, and what was known before is no longer certain
    bool found;             // the answer to share_find: v are those who may be meant, and nothing was done
} Shares;
typedef void (*ShareFn)(const Shares *s, const char *err, void *user); // err: it did not work, and this is why; s, if not NULL, is what the server has all the same
bool may_share(ShareKind kind, int id);                             // else do not offer it
void share_list(ShareKind kind, int id, ShareFn fn, void *user);
void share_find(ShareKind kind, int id, const char *address, ShareFn fn, void *user); // who that may be. Nothing is given: the person has to see every one of them, and to say which
void share_give(ShareKind kind, int id, const Principal *who, int may, ShareFn fn, void *user); // to nobody else. SHARE_NONE takes it back
// Somebody shares something with us, or no longer does, and nobody has been told yet, in this run or an earlier one
typedef struct {
    int account;            // our own, with which it is shared
    ShareKind kind; bool gone;
    char *who, *who_email;  // both "": nobody knows any more
    char *name; Role role;  // name: may be NULL where it is gone
    int no;                 // of this notice, as long as it waits
    bool unclear;           // the server has told of something, and it cannot be read what: kind, gone and name say nothing
    int box;                // a mailbox that has gone: the number it had here; 0: not known any more
    const char *owner;      // whose it is, as the server names their account: two people may have one name
} ShareNews;
int share_news(const ShareNews **out, int max);      // the oldest first; out NULL: only how many; valid until the next turn of the loop
void share_news_shown(const ShareNews *const *v, int n); // these stand on the screen now: what becomes of the thing from here on has to be told as well
void share_news_told(const ShareNews *const *v, int n); // these have been shown. Until then they come again, also after a restart

// ── Contacts ────────────────────────────────────────────────────
typedef struct { int id, account; char *jid, *name; bool readonly, is_default, may_share, shared; } AddressBook; // an address book. All contacts stand in one list: it matters for who may see and change them
int book_count(void);
AddressBook *book_at(int i);
AddressBook *book_get(int id);
typedef struct { char *label, *value; } Field;
typedef struct {
    int id, account;
    char *jid, *name, *company, *title, *nickname, *notes;
    Vec(Field) emails, phones, addresses, links;
    int birthday;           // yyyymmdd or mmdd, 0 unknown
    void *photo;            // Image *
    bool photo_there;       // the server has one: while `photo` is NULL it is still on its way, or cannot be read
    bool favorite, is_group;
    int book;               // 0: not known, or none yet
    Vec(int) members;
    char *card;             // the model's own: the whole card as JSON, of one that was changed here, so that Undo brings back also what is not shown. NULL: ask the engine. Of one that vcard.c has read: what his file says, where that is more than is shown; NULL: it is not
    char *went; // only of one that an action keeps: the card as it was when it was deleted first, and so what went into the one it was merged with
    char *left; // of the same: how the server called the one who was deleted last. Who has that name still has stayed; who has his uid alone may be another one
} Contact;
int contact_count(void);
Contact *contact_at(int i);          // by name
int contact_id_at(int i);            // the same one's id, 0: nobody
Contact *contact_get(int id);
Contact *contact_by_email(const char *email);
int contact_save(const Contact *c);  // id 0: new
bool contact_readonly(const Contact *c); // it lies in a book that somebody lets us only read
void contacts_import_into(int account);   // of the next imports: this account, and no other if it has gone; -1: there was none; 0: as contacts_account says
int contacts_account(void);          // in which one somebody new goes
u64 contact_since(int id);           // the contacts_stamp of the last time that this one was different
bool contacts_kept(void);            // false: no server here keeps any, and what is written would be lost (1119)
bool calendars_kept(void);
u64 contacts_stamp(void);            // another number whenever something about somebody is different
// ── persons.c ──
bool contacts_agree(const Contact *a, const Contact *b); // nothing speaks against their being one: their names (in either alphabet, a part, an initial) and birthdays. It alone says little
bool names_agree(const char *a, const char *b);
bool fields_match(const char *a, const char *b, bool phone); // the same address or number, however it is written
bool fields_share(const void *a, const void *b, bool phone); // any two of these Vec(Field)
char *text_folded(const char *s);
bool text_same(const char *a, const char *b); // but for capitals and spaces
bool text_within(const char *a, const char *b); // b stands in a, to the letter, and not as a piece of a word
void contact_join(Contact *c, const Contact *more); // everything more says comes into c: where there is no room, into the notes. Not its photo
int contact_merge(const Contact *c, const int *others, int n); // c, what they become together, takes the place of the contact with its id; the others are deleted, and what their cards have that is not shown goes along
void contact_delete(int id);
void contacts_gone(const int *ids, int n); // the same for many, in one go
typedef struct Action Action;
void act_adopt(Action *a); // between act_group_begin and act_group_end: what was done apart belongs to it
void contacts_gone_long(const int *ids, int n, void (*then)(Action *a, int n, bool stopped)); // for very many: goes on after it returns. a: to be adopted; stopped: NULL
bool name_spelt(const char *name, const char *word); // word begins a word of this name, in the Georgian or the Latin alphabet, whichever way round: "ნინ" finds Nino
void words_folded(const char *text, Buf *out);          // the words of it as they are compared, each with a blank before it: for who asks many, again and again
int words_begin(const char *words, const char *w);      // does one of these begin with w, folded too? 1: as it is written, 2: in the other alphabet, 0: no
int contact_complete(const char *prefix, Addr *out, int max); // contacts and people written to, best first
int contact_complete_to(const char *prefix, Addr *out, int max); // and behind them whoever has written: only to choose from. Nothing that tells friends from strangers may ask this
bool contacts_import(const char *path, char err[256]);
bool contacts_import_text(const char *vcards, size_t n, char err[256]);
typedef struct { Contact *is, *after; char *json, *uid, *more, *was; i64 as_of; u64 *keys; } ContactMade;   // was, as_of: the uid that the file gives him, and when the card was as it stands there. Else one of the file as somebody new, all but his number: how he is kept, the same for Undo, and what the server gets. more: his card in the file, where it has what is not shown; NULL: it has not
typedef struct { Contact **v; ContactMade *made; struct Import *in; int n; char err[256], set[16]; bool unsure; } ContactFile; // n -1: it could not be read, err says why. made: beside v; is NULL: a group. unsure: it does not say its character set, and set may be the wrong one (vcard_set)
bool contacts_many(int n, int photos);                            // so many that a deed with them has to go a little at a time
void contacts_read(const char *path, ContactFile *out);           // on any thread
void contacts_read_text(const char *vcards, size_t n, ContactFile *out);
void contacts_import_long(ContactFile *f, void (*then)(void *user, bool stopped), void *user); // brings them in so; then contacts_import_read(f) has only to say so, and takes no time
bool contacts_import_files(ContactFile *const *f, const char *const *paths, int n, void (*then)(void *user, bool stopped), void *user); // the same for all files that are chosen at once, in their order. False: they are few, and contacts_import_read does it all
// The program was killed while many were brought in. Who of them is here, once that is certain
typedef enum { BOOK_UNREAD, BOOK_COUNTING, BOOK_COUNTED, BOOK_GONE } BookState; // the files have to be read before it can be said; and GONE: they are not there any more, or not as they were
typedef struct { BookState state; int account, came, all, fresh, before, n; char *const *paths; bool there; } BookLeft; // account: where they were going, and where the rest goes; came: entries of the files that are here with all that stands there, of `all`, when COUNTED; fresh: who is new, and can be deleted; before: who was here already; paths: n files; there: they can be read still
bool contacts_left(BookLeft *out);             // true: the person has to say what becomes of them. Asked in each frame
const char *contacts_left_set(int i);          // the character set that was chosen for the i-th file, or ""
u32 contacts_left_look(void);                  // UNREAD: they are being read now, and go to
void contacts_left_read(u32 turn, ContactFile *const *f, int n, void (*then)(void *user), void *user); // which counts a little at a time, and needs them until `then`
void contacts_left_on(void);                   // it is said: the rest is brought in, by contacts_import_files of the same files
int *contacts_left_over(int *n);               // it is said. Those that are new here, for free()
void contacts_file_of(Contact **v, int n, ContactFile *out); // of people who were read already; takes them. On any thread
bool contacts_import_read(ContactFile *f, char err[256]);         // brings them in, and empties f
void contacts_read_free(ContactFile *f);
void contacts_imported(int *fresh, int *known); // people of the last contacts_import or contacts_import_text that said true: who was added, and who was here already, changed or not. Groups in neither
typedef void (*ExportFn)(bool ok, const char *err, void *user); // ok and an err: it is written, and this is missing
bool contacts_export_then(const char *path, ExportFn fn, void *user); // goes on after it returns, and counts in exports_busy until fn has been called, once, in the loop. False: the one before is not done yet
bool contacts_export(const char *path, char err[256]); // now, for a test, which can wait. True and an err: it is written, and this is missing
const char *person_name(const char *email, const char *given); // the contact's name, the given one, or the address
void addr_letters(const Addr *a, char out[12]);   // one or two letters for a stamp
int addrs_parse(const char *s, Addrs *out);       // "Ana <a@x.ge>, b@y.ge", as in a header
int addrs_read(const char *s, Addrs *out);        // the same from what a person has typed or pasted: one to a line, or with blanks between, too. What is no address comes out as it is
void addrs_format(const Addrs *a, bool short_, Buf *out);
void addrs_copy(Addrs *to, const Addrs *from);
void addrs_free(Addrs *a);
bool addr_valid(const char *email);
static inline const char *domain_of(const char *email) { const char *at = email ? strrchr(email, '@') : NULL; return at ? at + 1 : ""; }
