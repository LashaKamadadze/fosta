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
typedef struct {
    int id;             // ours, stable across restarts
    char *name, *email;
    u32 color;
    bool demo;
    AccState state;
    char *error;        // what is wrong and what to do
    bool told, news;    // told: it is not about the connection, but one thing that did not go through; news: and no window has shown it yet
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
    bool can_share;     // the server knows other people, to share with: cal_may_share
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
} Mailbox;
typedef struct { char *part, *blob, *name, *type, *cid; u64 size; bool inline_; } Attachment;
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
    char *message_id, *in_reply_to, *references;
    i64 snooze_until, send_at;
    // The body, after mail_want_body
    BodyState body;
    char *html, *text;  // either may be NULL
    bool flowed;
    Vec(Attachment) files;
    char *headers;      // the raw header block
    char *list_unsub, *list_unsub_post, *list_id;
    int spf, dkim, dmarc; // 0 unknown, 1 pass, 2 fail
} Email;
typedef struct {
    int id, account;
    Vec(int) emails;    // oldest first
    u32 flags;          // union; F_SEEN only when all are read
    i64 date;           // of the newest one in the list that was asked for
} Thread;
typedef struct { int id; char *name, *keyword; u32 color; } Label;

// ── What changed; the interface redraws and drops what it derived ─
enum { CH_ACCOUNTS = 1, CH_BOXES = 2, CH_EMAILS = 4, CH_BODY = 8, CH_CALENDAR = 16, CH_CONTACTS = 32, CH_SETTINGS = 64, CH_OUTBOX = 128, CH_SEARCH = 256 };
typedef void (*ChangeFn)(u32 what, void *user);
void mail_on_change(ChangeFn fn, void *user);
typedef void (*NewMailFn)(const Email *e, void *user); // for notifications
void mail_on_new(NewMailFn fn, void *user);
u64 mail_version(void);

void mail_init(bool demo); // loads accounts and the cache; demo: a made-up mailbox, no network, nothing written
void mail_shutdown(void);
bool mail_locked(void);      // the keyring does not give the key of our files: nothing is saved; mail_sync_now asks again
bool mail_key_full(void);    // it is not the keyring: the disk is full, and there is no key yet
bool mail_key_lost(void);    // and it will not come back: offer mail_start_afresh, behind a question
void mail_start_afresh(void); // new files; the old ones are set aside, not deleted

// ── Accounts ────────────────────────────────────────────────────
int account_count(void);
Account *account_at(int i);
Account *account_get(int id);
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
int account_waiting(int id); // everything else that the server does not have yet and that goes with it: changes, answers to invitations, letters being imported; also in what others share with it
void account_set(int id, const char *name, u32 color);
void account_save_identity(int id, const Identity *i); // id NULL: new
void account_delete_identity(int account, const char *identity);
void mail_sync_now(void);
bool mail_online(void);
int mail_pending(void); // actions not sent yet
bool mail_kept(void);   // everything that waits is on the disk; never blocks
// A letter lies in one place that outlives the program: in its open copy (app/compose_keep.c) or in the outbox. So the copy goes only when what took its
// place is on the disk, and a start that finds both asks here which of them counts
bool mail_to_disk(void); // everything that mail_kept speaks of is there for certain, also when the power goes. Any thread but that of the interface: it waits for the disk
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
typedef struct { int *v; int n; bool searching; bool more; } List; // thread ids, or email ids when !threads; valid until the next change
List mail_list(const Query *q);        // cached; cheap to call for every frame
// Date and pin of row i of the list asked for last, without making its Thread: the view goes over all of them whenever one changes
bool mail_list_row(int i, i64 *date, bool *pinned);
void mail_list_more(const Query *q);   // scrolled near the end: fetch older mail
Email *email_get(int id);
int email_find(int account, const char *jid); // by its name on the server, for what was kept over a restart; 0: not here, or not loaded yet
Thread *thread_get(int id);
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
void mail_blob(int email, const char *blob, BlobFn fn, void *user); // attachment data, cached
bool mail_blob_begin(int email, const char *blob, const void **p, size_t *n); // the first bytes of a picture in a letter, if they are at hand already. Never waits; what p points to lives until the next call into the loop
void mail_source(int email, BlobFn fn, void *user); // the raw message
void mail_remote(const char *url, BlobFn fn, void *user); // a remote picture, when allowed; no cookies, no referrer

// Search terms: from: to: cc: subject: has:attachment is:unread in:box label: before: after: on: larger: smaller: filename: "phrase" -not OR
typedef struct { const char *text; const char *detail; int kind; int id; } Suggestion; // kind: 0 term, 1 person, 2 mailbox, 3 label, 4 recent, 5 saved
int mail_suggest(const char *input, int cursor, Suggestion *out, int max);
void search_remember(const char *q);
int search_save(const char *name, const char *q); // returns its smart mailbox id
void search_unsave(int smart);
int saved_count(void);
const char *saved_at(int i, const char **query, int *smart);

// ── Acting: on emails, all at once, undoable ────────────────────
void act_flag(const int *emails, int n, u32 flag, bool on);
void act_seen(const int *emails, int n);           // read by being opened: sent, but no entry in the undo history
void act_move(const int *emails, int n, int box);
void act_copy(const int *emails, int n, int box);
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
void act_forget(void);       // that last action can no longer be undone; the one before it can
void act_delete(const int *emails, int n, int from);    // into the trash
void act_destroy(const int *emails, int n, int from);   // for good; an undo has some seconds
void act_move_from(const int *emails, int n, int box, int from);
void act_archive_from(const int *emails, int n, int from);
int box_doomed(int id);                         // how many letters emptying the trash or the spam destroys
void act_junk(const int *emails, int n, bool junk);
void act_label(const int *emails, int n, int label, bool on);
void act_snooze(const int *emails, int n, i64 until); // 0 wakes it
void act_mute(const int *emails, int n, bool on);
void act_block(const char *address, bool on);
bool is_blocked(const char *address);
int blocked_count(void);
const char *blocked_at(int i);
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
typedef struct { char *name, *type, *cid; char *path; Buf data; char *blob; u64 size; float progress; char *error; int blob_in; char *kept; } OutFile; // blob_in: the account its blob lies in, worthless in another one; 0: nobody has said.
    // kept: the sealed copy it was fetched from; if the next one never reaches a full disk, this one is still there (580)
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
    char *mark;             // names this letter for good, also over a crash: each version of its draft carries it to the server (draft_name)
    char letter[17];        // the same letter on this computer: it stays when Encrypt gives it another mark. rev: how often it was written down here
    int rev;
} Draft;
void draft_free(Draft *d);
void mail_blob_in(int account, int email, const OutFile *f, BlobFn fn, void *user); // what the server has of a file, also where no letter of that account is at hand: of a draft in somebody else's mailbox
void draft_save(Draft *d);                      // to the drafts mailbox, soon
bool draft_safe(const Draft *d);                // the server has what draft_save was given last
const char *draft_trouble(const Draft *d);      // why the server did not take what was saved last, or which file it has not got; NULL: nothing is wrong. Until a save has succeeded, over a restart too
void draft_discard(Draft *d);
void draft_name(Draft *d);                      // gives it a mark, if it has none: before anything of it is kept
int draft_find(int account, const char *mark);  // the newest version of that draft, as an email; 0: not here, or not loaded yet
// No open version of it may stay on the server, nor go there: what waits is not sent, what is there is looked for by the
// mark, and goes. d is a new letter afterwards: without email and id, with another mark. Returns a number for draft_taken
int draft_take_back(Draft *d);
int draft_take_back_mark(int account, const char *mark); // the same for a mark that the letter had before
bool draft_was_sealed(const char *mark);         // it was taken back because Encrypt was on. Known for 60 days, over a crash and a power cut; false while the keyring is locked after a start
int draft_taken(int number);                    // 1: the server has been looked at, and nothing of it is left there; 0: not yet; -1: it could not be removed, and the person was told
void draft_attach(Draft *d, int file);          // starts the upload of files.v[file]
int mail_send(const Draft *d, double undo_seconds); // returns an outbox id; copies d
const char *mail_unsend_why(void);              // why it said no just now, a sentence
bool mail_unsend(int outbox, Draft *out);       // within the time, before send_at, and as long as it failed or its account has no connection
bool mail_posted(const Draft *copy);        // the letter of this copy was sent: it lies in the outbox, or has gone. May take it back from there, when the copy has more than that
void mail_posted_whole(const char *letter); // the outbox has its pasted files as well
bool mail_outbox_has(const char *letter);
void mail_files_back(Draft *copy);          // it is open again: files that are gone where they were have been copied when it was sent
void mail_back_gone(const char *letter);    // it had been taken back, and nobody wants it any more: nor its files that were copied for that
int mail_taken_back(void);                     // the number of the last taking back. One letter may be sent and taken back more than once: neither its mark nor its number says which time
void mail_have_again(int taken_back);          // what came back then is on the disk in the composer's own copy: the outbox need not keep it as well. Until then it does, also over a restart
// state 0: it can still be taken back for some seconds; 1: on its way, or it waits for the connection (offline); 2: failed, see error; 3: scheduled.
// email: the letter itself. It is in sight from the first moment, in Sent (or Scheduled) and in its conversation, and is not sent before
// outbox_for says id 0. While it waits mail_unsend gives it back as a draft, to be changed or thrown away
typedef struct { int id; const char *subject; const char *to; i64 when; int state; const char *error; int email; bool offline, doubt, begun; } OutItem; // doubt: state 2, but it may have arrived: nobody can tell. begun: somebody has it already, so it cannot be taken back, only sent to the rest
OutItem outbox_for(int email);                  // id 0: this letter does not wait
OutItem outbox_copies(int email);               // this letter lies in Sent like any other, and may be moved and deleted; but copies of it for Bcc are in doubt (state 2), or on their way once more. id 0: none
int outbox_count(void);
OutItem outbox_at(int i);
void outbox_retry(int id);
void outbox_let_be(int id);                     // state 2 with doubt, and it has arrived: it leaves the outbox and lies in Sent like any other, on the server too, as soon as there is one. Nothing is sent
bool draft_from_email(int email, Draft *out);   // continue a draft. False while its words are not here: mail_when_here, or they would be replaced by an empty letter
void draft_reply(int email, bool all, const char *quote_html, Draft *out); // quote_html NULL: the whole letter
void draft_reply_whole(int email, Draft *out); // the same for a letter that goes without having been opened: it waits for the box, and has both forms
void draft_forward(int email, bool as_attachment, Draft *out);
void draft_mailto(const char *url, Draft *out);
bool mail_import(const char *path, int box, char err[256]); // .eml, mbox
int mail_imported(void); // how many letters the last mail_import brings; -1: very many, not counted yet
bool mail_export(const int *emails, int n, const char *path, bool mbox, char err[256]); // goes on after it returns: the file gets its name when it is whole
int exports_bad(void);                  // so many since the start were not written, or not with every letter; the account says why
int exports_from(int account);          // so many of them want letters of this account, or of one that hangs on it: they end with it, and nothing is left of what they wrote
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
typedef struct { RuleDo action; int box, label; char *value; } RuleThen;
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
typedef struct { int id, account; char *jid, *name; u32 color; bool visible, readonly, is_default, may_share; } Calendar; // may_share: see cal_may_share
typedef struct { char *name, *email; int status; bool organizer, optional; } Guest; // 0 waiting, 1 yes, 2 no, 3 maybe
typedef struct {
    int id, calendar;
    char *jid, *uid, *title, *place, *notes, *url, *zone;
    i64 start, end;
    bool all_day, busy, cancelled;
    char *rrule;            // RFC 5545, NULL if it happens once
    Vec(i64) exdates;
    Vec(Guest) guests;
    Vec(int) alarms;        // minutes before
    int my_status;
    i64 recurrence;         // this is the exception for that occurrence
    int sequence;           // RFC 5545: grows with every change by the organiser
    i64 stamp;              // RFC 5545, DTSTAMP: when this version of it was written; 0: not known. Orders two of the same sequence
    int letter;             // the email that brought it (event_from_email), 0: none
} CalEvent;
typedef struct { int event; i64 start, end; } Occurrence;
int cal_count(void);
Calendar *cal_at(int i);
Calendar *cal_get(int id);
int cal_save(const Calendar *c); // id 0: new
void cal_delete(int id);
int cal_range(i64 from, i64 to, Occurrence *out, int max); // sorted, hidden calendars left out
CalEvent *event_get(int id);
int event_save(const CalEvent *e, int scope, i64 occurrence); // scope 0: all, 1: only this one, 2: this and later ones
void event_delete(int id, int scope, i64 occurrence);
// Answers go to the organiser as a letter, from the address that was invited. true: one goes out
bool event_answer(int id, int status, const char *comment);
bool event_answer_to(const CalEvent *asked, int status, const char *comment); // as it stands in a letter or a file: goes into the calendar of the account that was invited, or changes what is there
OutItem event_reply(const CalEvent *e);         // the letter with our last answer, while it waits in the outbox; id 0: it is out, or was given in an earlier run
void event_called_off(const CalEvent *asked);   // the organiser has cancelled it: out of that calendar, and nobody is told
int event_known(const CalEvent *e);             // that event in the calendar of the account that was invited; 0: not there
// This one beside that. 0: it says the same (or is that one), 1: newer, -1: older, 2: from another organiser, who has no say
// over that one, 3: it says something else, and nothing tells which of the two is newer: only the person can. event_answer_to
// takes 1 and 3 over, event_answer(event_known(e)) answers what is in the calendar
int event_version(const CalEvent *e);
const Guest *event_me(const CalEvent *e);       // which guest we are, in the account of its calendar (without a calendar: in any); NULL: somebody else was invited
bool event_foreign(const CalEvent *e);          // somebody else is the organiser
// Guests are invited by the server, and only for an event that has an organiser: whoever asks others to come
int event_others(const CalEvent *e);            // how many guests there are beside us
typedef enum { TELLS, TELLS_SHARED, TELLS_OVER, TELLS_THEIRS } Tells; // whether the server writes to its guests, else why not: the calendar is one that somebody shares with us; it is over; somebody else is the organiser
Tells event_tells(const CalEvent *e);
void event_organise(CalEvent *e);               // makes us the organiser, before event_save: the guests are invited then. Nothing where event_tells says no, or without guests
typedef enum { HEARS_NOBODY, HEARS_GUESTS, HEARS_ORGANISER } Hears; // whom the server writes to
Hears event_hears(int id, const CalEvent *now); // when the event becomes this; id 0: a new one, now NULL: it is deleted. The organiser: that we are not coming after all
Hears act_hears(bool back, const char **name);  // when the last action is undone, or else done again; name: what it is called
void event_take_in(const CalEvent *e);          // event_save for one that came in a file: nobody is told of it
int event_from_email(int email, CalEvent *out, char method[16]); // the invitation in a letter; 1 if there is one
int event_unread(int email);                    // why there is no event from its file: 0: there is one, or nobody has looked yet; 1: it could not be read, and event_again may help; 2: not now, or not at all
void event_again(int email);
int event_find_uid(const char *uid);
int event_find(int account, const char *uid, i64 day); // for what was kept over a restart. day: of a series, and that one only if it differs from it; 0: not here
char *event_new_uid(void);                       // malloc'd: event_save keeps it, so an event can be known before it is saved
int event_conflicts(i64 from, i64 to, int except);
// When somebody is busy. Answers later, or at once from what is here. known false: nobody could say; a server that finds
// nothing counts as that too, as it answers the same when it may not tell. known and n 0: their calendar is here, and it is empty then
typedef struct { i64 from, to; int status; } Busy; // status: 0 busy, 1 perhaps, 2 away
typedef void (*BusyFn)(const char *email, const Busy *b, int n, bool known, void *user);
void mail_busy(int account, const char *email, i64 from, i64 to, BusyFn fn, void *user); // account 0: any that can
// Who else sees a calendar, as the server has it now. fn is called once, later or at once, with everybody it is shared with
// after what was asked for, or with the reason why not (s NULL). Nothing of it is kept here, and nothing of it waits for a connection
enum { SHARE_NONE = -1, SHARE_BUSY, SHARE_READ, SHARE_WRITE }; // SHARE_BUSY: only when one is busy. SHARE_WRITE: to add, change and delete events, but not the calendar, and not to share it on
typedef struct { const char *id, *name, *email; int may; } Share; // name and email may be NULL: the server does not say who that is
typedef void (*ShareFn)(const Share *s, int n, const char *err, void *user);
bool cal_may_share(int calendar);                                   // else do not offer it
void cal_shares(int calendar, ShareFn fn, void *user);
void cal_share(int calendar, const char *who, int may, ShareFn fn, void *user); // who: an address, or Share.id. SHARE_NONE takes it back
bool cal_import(const char *path, int calendar, char err[256]);
int cal_imported(const int **ids); // the events that the last cal_import brought
// cal_import reads the file in a box, which may take seconds. Read beforehand on a worker, and put at hand before cal_import asks for this path, it waits for nothing
void *cal_read(const char *path);
void cal_at_hand(const char *path, void *read); // takes it. NULL, NULL: what nobody asked for goes
bool cal_export(int calendar, const char *path, char err[256]);
CalEvent *event_copy(const CalEvent *e);
void event_free(CalEvent *e);

// ── Contacts ────────────────────────────────────────────────────
typedef struct { char *label, *value; } Field;
typedef struct {
    int id, account;
    char *jid, *name, *company, *title, *nickname, *notes;
    Vec(Field) emails, phones, addresses, links;
    int birthday;           // yyyymmdd or mmdd, 0 unknown
    void *photo;            // Image *
    bool photo_there;       // the server has one: while `photo` is NULL it is still on its way, or cannot be read
    bool favorite, is_group;
    Vec(int) members;
} Contact;
int contact_count(void);
Contact *contact_at(int i);          // by name
Contact *contact_get(int id);
Contact *contact_by_email(const char *email);
int contact_save(const Contact *c);  // id 0: new
void contact_delete(int id);
bool name_spelt(const char *name, const char *word); // word begins a word of this name, in the Georgian or the Latin alphabet, whichever way round: "ნინ" finds Nino
int contact_complete(const char *prefix, Addr *out, int max); // contacts and people written to, best first
bool contacts_import(const char *path, char err[256]);
bool contacts_import_text(const char *vcards, size_t n, char err[256]);
typedef struct { Contact **v; int n; char err[256]; } ContactFile; // n -1: it could not be read, err says why
void contacts_read(const char *path, ContactFile *out);           // on any thread
void contacts_read_text(const char *vcards, size_t n, ContactFile *out);
bool contacts_import_read(ContactFile *f, char err[256]);         // brings them in, and empties f
void contacts_read_free(ContactFile *f);
void contacts_imported(int *fresh, int *known); // people of the last contacts_import or contacts_import_text that said true: who was added, and who was here already, changed or not. Groups in neither
bool contacts_export(const char *path, char err[256]);
const char *person_name(const char *email, const char *given); // the contact's name, the given one, or the address
void addr_letters(const Addr *a, char out[12]);   // one or two letters for a stamp
int addrs_parse(const char *s, Addrs *out);       // "Ana <a@x.ge>, b@y.ge"
void addrs_format(const Addrs *a, bool short_, Buf *out);
void addrs_copy(Addrs *to, const Addrs *from);
void addrs_free(Addrs *a);
bool addr_valid(const char *email);
static inline const char *domain_of(const char *email) { const char *at = email ? strrchr(email, '@') : NULL; return at ? at + 1 : ""; }
