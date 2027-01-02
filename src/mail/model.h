// Shared by the files of the model only: model, lists, search, act, draft,
// rules, calmodel, people, demo. Views see mail.h, the engine sees engine.h.
#pragma once
#include "base/base.h"
#include "base/json.h"
#include "base/loop.h"
#include "mail/engine.h"

// ── Words ───────────────────────────────────────────────────────
// Everything a person may read goes through tr(), whole sentences with their formats, so
// that it can be put into another language; the application's, or in tests the text itself
const char *tr(const char *english) __attribute__((format_arg(1)));

// ── What a frame may still point at ────────────────────────────
// A view that has drawn a name or a picture and then changes the thing holds on to the old one
// until its frame has been painted. So nothing a view can reach is freed on the spot: it goes
// here, and is freed when the loop has its turn again. Without a loop it waits, and is found
void after_frame(void (*fn)(void *), void *o);    // NULL: nothing

// ── Hash → id ───────────────────────────────────────────────────
typedef struct { u64 *h; int *v; int cap, used; } Dict;
static inline u64 dict_of(int id) { return (u64)id * 0x9E3779B97F4A7C15u; } // a key for an id: small numbers in a row would all lie together
int dict_get(const Dict *d, u64 h);        // 0: not there
void dict_set(Dict *d, u64 h, int v);      // v 0 removes
void dict_room(Dict *d, int more);         // for so many that are about to come: else all move each time it has to grow
void dict_free(Dict *d);
u64 jid_hash(int account, const char *s);  // seeded per run
u64 key_nocase(const char *s);             // addresses

// ── The parts of an email that lists and searches look at ───────
enum { H_LIVE = 1, H_TO_ME = 2, H_MINE = 4 };
typedef struct { u32 date, flags, size; int thread, box[2]; u16 account, roles; u16 nbox; u8 bits; } Hot;
#define ROLE_BIT(r) (1u << (r))
#define HIDDEN_ROLES (ROLE_BIT(ROLE_TRASH) | ROLE_BIT(ROLE_JUNK))
// Where a letter lies to stay. One that lies there as well as in the trash was taken out of it, and is hidden nowhere
#define KEPT_ROLES (ROLE_BIT(ROLE_NONE) | ROLE_BIT(ROLE_INBOX) | ROLE_BIT(ROLE_ARCHIVE) | ROLE_BIT(ROLE_SENT) | ROLE_BIT(ROLE_SNOOZED) | ROLE_BIT(ROLE_TEMPLATES))
static inline bool hidden_away(u32 roles) { return roles & HIDDEN_ROLES && !(roles & KEPT_ROLES); }
typedef struct { int account, n, cap; union { int one, *v; } e; u32 flags; u64 hash, stamp; Thread *pub; } TNode;
static inline const int *thread_ids(const TNode *t) { return t->cap ? t->e.v : &t->e.one; }

typedef Vec(int) Ints;
bool ints_has(const int *v, int n, int x);
bool ints_eq(const int *a, int na, const int *b, int nb);

typedef struct {
    bool ready, demo;
    Vec(Account *) accounts;
    Mailbox **box; int n_box, cap_box;       // by id
    Ints box_order; bool order_dirty;
    Email **em; Hot *hot; int n_em, cap_em;  // by id
    TNode *th; int n_th, cap_th;             // by id
    Vec(Label *) labels;
    int next_label;
    Dict by_jid, by_thread, by_box, box_lost; // box_lost: mailboxes that the server has no longer (1021)
    // Emails that changed (or -thread), for the lists to catch up; epoch counts the times it was cut
    Ints journal; u64 epoch;
    u64 version;
    u32 pending; bool posted;
    ChangeFn on_change; void *change_user;
    NewMailFn on_new; void *new_user;
} Model;
extern Model m;
// Letters lie all over the memory, and to wait for each of 100,000 is most of what a deed on them takes: asked for ahead, they are there when their turn comes
static inline void letter_ahead(int id, bool inside) {
    const Email *e = id > 0 && id < m.n_em ? m.em[id] : NULL;
    if (inside && e) __builtin_prefetch(e->boxes.v), __builtin_prefetch(e->jid), __builtin_prefetch(&m.th[e->thread]);
    else if (e) __builtin_prefetch(e), __builtin_prefetch((const char *)e + 64), __builtin_prefetch(&m.hot[id]);
}
static inline void letters_ahead(const int *v, int i, int n) { // the i-th of them is about to be looked at
    if (i + 24 < n && v[i + 24] > 0 && v[i + 24] < m.n_em) __builtin_prefetch(&m.em[v[i + 24]]);
    if (i + 16 < n) letter_ahead(v[i + 16], false);
    if (i + 8 < n) letter_ahead(v[i + 8], true);
}

// ── Emails ──────────────────────────────────────────────────────
// Any change to an email's boxes, flags, labels or dates sits between these
// two; `local` when the mailbox counts must follow (the server sends its own).
void email_begin(Email *e, bool local);
void email_end(Email *e, bool local);
Email *email_new(int account, const char *jid, const char *thread_jid);
void email_clear(Email *e);                  // frees what it points to
void email_hide(Email *e, bool hide);
void email_purge(int id);                    // a hidden one, for good
void email_jid(Email *e, const char *jid);
u64 thread_there(u64 thread, int account);    // what a conversation is called in another account, until the server there says it
void email_rehome(Email *e, int account, const char *jid, u64 thread); // a hidden one: it belongs to another account from now on, under that id and in that conversation (TNode.hash). Its mailboxes are the caller's
Email *email_twin(const Email *e, int account, const char *jid, int box); // a second one there, with all that is known of it, and shown
bool email_live(int id);
bool email_in(const Email *e, int box);
bool email_in_role(const Email *e, Role r);
bool email_local(const Email *e);            // not on the server yet. One that comes from another account is on that one's
bool me_in_account(int account, const char *address);
bool is_mine(const char *address);           // of any account
void email_classify(Email *e);               // F_BULK, F_NOTICE
void journal_all(void);                      // too much changed: lists start over
i64 clock_now(void);                         // unix time; tests move it
extern i64 clock_shift;
void touch(u32 what);                        // version, and tell the interface
void rehot_all(void);
Mailbox *box_new(int id, int account, const char *jid);
bool box_lost_there(const Mailbox *b);        // the server has it no longer
void box_drop(int id);
bool box_ready(const Mailbox *b);
int box_for_role(int account, Role r);       // shows one where the server has none yet
void set_str(char **p, const char *s);       // a copy in place of the old one, which goes after the frame; NULL stays NULL
Account *account_of(int id);

// ── Small things kept on disk ───────────────────────────────────
typedef enum { KEEP_LABELS, KEEP_BOXES, KEEP_TEMPLATES, KEEP_RULES, KEEP_RECENT, KEEP_SAVED, KEEP_PEOPLE, KEEP_BLOCKED, KEEP_TIMES,
               KEEP_OUTBOX, KEEP_SEALS, KEEP_IMPORTS, KEEP_BOOK, KEEP_DAYS_OUT, KEEP_COUNT } Keep;
void keep(Keep k);                           // write it soon
void keep_with(Keep k, Op *op);              // gives the op to the engine, and k is on the disk in the same moment
void keep_now(void);
void keep_load_all(void);
typedef struct { const char *key; void (*save)(JW *w); void (*load)(const Json *j); } Keeper;
void labels_save(JW *w); void labels_load(const Json *j);
void seals_save(JW *w); void seals_load(const Json *j);
void boxes_save(JW *w); void boxes_load(const Json *j);
void templates_save(JW *w); void templates_load(const Json *j);
void rules_save(JW *w); void rules_load(const Json *j);
void recent_save(JW *w); void recent_load(const Json *j);
void saved_save(JW *w); void saved_load(const Json *j);
void people_save(JW *w); void people_load(const Json *j);
void blocked_save(JW *w); void blocked_load(const Json *j);
void times_save(JW *w); void times_load(const Json *j);
void outbox_save(JW *w); void outbox_load(const Json *j);
void imports_save(JW *w); void imports_load(const Json *j);
void book_save(JW *w); void book_load(const Json *j);
void days_out_save(JW *w); void days_out_load(const Json *j);
void days_out_account_gone(const char *email);
void days_out_again(void); // calmodel.c: events have come from the server

// ── Lists and search ────────────────────────────────────────────
typedef struct SNode SNode;
SNode *search_parse(const char *q);          // NULL: matches everything
void search_free(SNode *s);
bool search_hidden_too(const SNode *s);      // asks for the trash or spam
bool search_run(const SNode *s, u64 *bits);  // one bit per email id, m.n_em of them. False: some letters wait still to be read, and are not named (search_behind)
bool search_one(const SNode *s, int email);  // the same answer for one, without the index
// The same, but where what is here does not say it. ASK: the words may stand in the text or the files, which are not here, and the server has seen them. LOOK: what the server
// was asked is wider than the question (it knows no pictures, and phrases as it likes): the text has to be fetched first. blind: the text was not here when the server answered
typedef enum { IS_NOT, IS_SO, IS_ASK, IS_LOOK } SearchIs;
SearchIs search_is(const SNode *s, int email, bool blind);
bool text_here(const Email *e);
bool text_whole(const Email *e);             // and nothing of it is missing
enum { SEARCH_NEGATES = 1, SEARCH_WIDE = 2, SEARCH_TEXT = 4 };
int search_kinds(const SNode *s);            // has a "not" in it; the server was asked for more; looks into texts and files, which may not be here
void search_index(Email *e);                 // its text is new or changed
bool search_behind(void);                    // letters wait to be read; CH_SEARCH says when that is over, if a search has asked
void search_finish(void);                    // index what still waits
void search_reset(void);
void searches_reset(void);                   // saved and recent ones
int fold_word(const char **s, const char *end, char out[64]); // the next word, folded; its length, 0 at the end
const char *saved_query(int smart);
int list_count(const Query *q);              // without making it the list in view
int list_ids(const Query *q, const int **ids);
void list_unread(const Query *q, Ints *out); // the unread letters of what it shows
bool list_shows(int email);                  // is it one of those the list in view asked for
u64 list_stamp(void);
bool list_threads(void);
bool list_hidden_too(void);
void smart_track(int id, int by);             // before (-1) and after (1) the hot copy changes
void smart_forget(void);
void lists_text(int id, bool changed);       // sorting by subject and name prepares itself
void lists_names(void);
void lists_reset(void);
void lists_drop_search(void);                // saved searches or labels changed their meaning

// ── Actions ─────────────────────────────────────────────────────
typedef struct { Ints boxes, labels; u32 flags; i64 snooze; bool gone; u64 thread; } EState; // thread: its conversation, see email_rehome
typedef enum { K_EMAIL, K_BOX, K_LABEL, K_TEMPLATE, K_RULE, K_CONTACT, K_EVENT, K_CALENDAR, K_BLOCK, K_SAVED, K_IMPORT, K_TWIN, K_KINDS } Kind; // K_TWIN: a copy in another account
typedef struct {
    void *(*get)(int id);                    // the live object, NULL: gone
    void *(*copy)(const void *o);
    void (*free)(void *o);
    void (*put)(int id, const void *from, const void *to); // makes it so, here and on the server; NULL: gone
} KindInfo;
extern const KindInfo kind_box, kind_label, kind_template, kind_rule, kind_contact, kind_event, kind_calendar, kind_block, kind_saved, kind_import;
void act_begin(void);
void act_end(const char *fmt, ...) PRINTF(1, 2); // names the whole; NULL: nothing to undo
void email_put(Email *e, const EState *to);   // of a kind's put: makes the letter so, as part of what is being taken back or done again
void boxes_send(int account, const char *jid, int to, int from); // the same for a letter that is only on the server so far
void act_joins(Email *e, const EState *to, int box); // it has only come now, and box was marked as read before that
void act_read_all(const int *emails, int n, const Ints *boxes); // boxes: with what is still to be fetched of these
// A deed that takes long. some: goes on until then; true: over. stop: from now on it goes back. end: the last call. back: when the program ends in the middle of it nothing of it is to stay. stopping: it goes back from the beginning
typedef struct { bool (*some)(void *user, double until); void (*stop)(void *user); float (*part)(void *user); void (*end)(void *user, bool stopped); void *user; int kind; bool back, stopping; } LongDeed;
void act_long(const LongDeed *d);
Action *act_apart(void);                     // an action in no history: what is done between act_enter and act_leave belongs to it, and has gone to the engine then
void act_enter(Action *a);
void act_leave(void);
bool act_revert(Action *a, double until);
int act_size(const Action *a);
void act_hold(void);                         // cannot be taken back once sent: send it after a while
void change(Kind k, int id, const void *to);
void change_made(Kind k, int id, void *after); // it is new, and here already, with its op; takes after, a copy of it
void change_email(Email *e, const EState *to);
EState state_of(const Email *e);
void state_free(EState *s);
void state_box(EState *s, int box, bool on);
extern bool act_quiet;                       // what is changed now is nobody else's news: the server writes no letters about it. The change remembers it, for Undo and Redo
// Undo and Redo of events: calmodel.c weighs what others have changed since, and who hears of it, all of it before the first is changed
void events_begin(bool back);
void events_calendar(int id);                // this one comes back with the same action
void events_turn(int id, const CalEvent *from, const CalEvent *to, bool quiet); // each change of the action, in the order in which it was done
int events_ready(void);                      // how many of them are still there to be changed
int events_lost(void);                       // and how many are not
Hears events_weigh(void);                    // who hears of it
void events_do(void);
void label_joins(int from, int into);        // letters and rules that have the one get the other
void act_rename_label(int from, int to);
bool box_fits(int id, int parent);           // a mailbox can lie in that one, 0: at the top
int contact_as_now(int id);                  // people.c: the number that somebody in a step of Undo has by now
extern bool act_restoring;                   // taking back what was never sent: old server ids still hold
bool box_held(int id);
int act_box_gone(int account, const char *jid); // its number, or 0
void act_rename_box(int from, int to);       // two mailboxes turned out to be one
void act_reset(void);
bool act_gone(int email);                    // deleted for good, and still in the time for second thoughts
void act_held_over(Email *e);                // what waits for second thoughts, laid over what the server has just said of it
int act_held(int account);
void act_letter_here(int temp, const char *jid, bool theirs); // one that was on its way into another account has its id there. theirs: it had been there before, and that one is shown already
bool act_staying(int account);
void act_letter_back(const Op *o, const char *why); // it does not come: it is shown where it lies
void act_commit(void);                       // before leaving: send what is held
void event_moved_back(int account, const char *ref, int from, const char *jid);
void contact_moved_back(int account, const char *ref, int from, const char *jid);
bool batch_day(Op *o);
void batch_forget(int account, const char *jid);
void send_op(Op *o);                         // to the engine, or held with the action
const char *count_text(const int *emails, int n); // "3 conversations"; a static buffer
const char *box_said(const Mailbox *b);      // its name in a sentence: those with a role are called as the interface calls them
extern int temp_last;
int temp_next(void);
int label_renumbered(int id);
char *temp_ref(int temp);                    // "#17", the jid until there is one

// ── Time: snoozed mail, reminders ───────────────────────────────
void times_check(void);
void times_plan(void);                       // set the timer for the next one
void times_note(i64 at);                     // something is due then
void times_reset(void);
void times_email(Email *e);                  // a mail came in: does something wait for it?
void remind_add(int account, const char *subject, const char *to, i64 after, i64 at);
void remind_forget(int account, const char *subject, i64 after);

// ── Drafts, rules, people, calendar ─────────────────────────────
void draft_to_email(const Draft *d, Email *e); // its fields, flags and body
void drafts_reset(void);
void outbox_flush(void);
void outbox_over_end(void);
void outbox_written(void); // what it names no more can go
void outbox_check(void);
void imports_arrived(const Email *e);        // a letter that was not here before
void imports_gone(const Email *e);           // the server does not have it any more, under this id
bool import_cut(int id);                     // some of it was called off before it went up: it cannot be done again
bool import_stuck(int id, MayNot *why);
bool import_counted(int id);                // its name says how many letters it is
void act_imported(int id, int less);        // act.c: so many fewer came than that
bool outbox_hides(const Email *e);   // the draft of a letter that waits in the outbox, or is in doubt there: the server tells it once more, and it stays out of sight
void outbox_arrived(const Email *e);         // one of ours is on the server: the one shown in its place goes
bool outbox_blob(const char *blob, BlobFn fn, void *user); // a file of a letter that waits
void exports_account_gone(int id);
void exports_other(int by);                  // so many more, or fewer, that are no letters
void exports_stop(void);                    // before the engine ends
void receipt_send(const Email *e);           // says that it was displayed, RFC 8098
void letter_say(Account *a, const char *subject, const char *what); // as account_say, about one letter, where that is not to be seen: with its subject
const char *taken_subject(int temp);         // of a letter that was taken back in this run, by the number of its order; NULL: not known
bool drafts_adopt(Email *e);                 // a draft arrived that we already show
bool drafts_keep(Email *e);                  // it is being written: stays, though the server replaced it
void drafts_made(int temp, const char *jid);
const char *draft_file(int email, const char *blob); // what a file of this draft is called by now: each version that is saved has names of its own
void draft_not_taken(int number); // the server refused, for good
void email_thread(Email *e, int thread);     // before it is shown
void email_drop(Email *e);
void email_told(int email, bool ok);          // for mail_when_here
bool words_in(const char *text);              // anything that can be seen
bool html_has_words(const char *html, size_t n); // or a line, a list, a picture
bool email_hollow(const Email *e);            // its HTML was laid out once, and nothing was to be seen: email_hollow_found
bool email_settle(Email *e);                  // its body has come: which of its two forms counts, see html_hollow; true: the preview is another one now
void email_old(void *e);                      // email_free, for after_frame
void templates_reset(void);
void rules_reset(void);
void rules_changed(void);
void rules_box(int box);                     // it is called otherwise now, lies elsewhere, has got its id, or goes: the script names it
void rules_box_here(void);                    // a mailbox may have come for which a rule waits
void rules_label_is(int from, int into);      // the rules that name the one name the other
void rules_label(int label);                 // it goes
void rules_flush(void);
void vacations_forget(void);
void rules_account_gone(int id);             // its own rules, and what we knew of its script
void times_account_gone(int id);             // reminders of its letters and events
void rules_news(void);                       // the engine has the script or the vacation answer of the server
void blocked_replace(const Json *j);
int label_for_keyword(const char *kw, const char *name, u32 color); // finds or makes
void people_reset(void);
void people_settled(void);                   // an action is over: who is known now does not write newsletters
void people_wrote(const Addrs *a);
void people_got(const Email *e);             // one from somebody else is in the cache
void people_sent(const Email *e);            // one of ours is in the cache
bool people_known(const char *address);      // a contact, or written to
bool word_spelt(const char *word, const char *typed, bool whole); // folded words: is typed (the beginning of) this one in the other alphabet
int people_match(const char *prefix, Addr *out, int max);
void block_reset(void);
void calendar_reset(void);
void calendar_made(const char *ref, const char *jid); // the server's id for "#17"
void contact_made(const char *ref, const char *jid);
const char *box_path(int box);
void addr_push(Addrs *a, const char *name, const char *email);

// ── The engine, or the demo in its place ────────────────────────
void demo_push(Op *o);
int demo_pending(void);
const Buf *demo_data(const char *blob);
void demo_blob(const char *blob, BlobFn fn, void *user);
void demo_source(const Email *e, BlobFn fn, void *user);
void demo_source_write(const Email *e, Buf *out);
void demo_remote(const char *url, BlobFn fn, void *user);
void demo_upload(const void *p, size_t n, void (*fn)(const char *blob, const char *err, float progress, void *user), void *user);
void demo_reset(void);
struct Mime;
void demo_import(Email *e, const struct Mime *mime); // keeps the attachments
Email *demo_deliver(const Draft *d, const char *sealed); // puts a sent draft into Sent
void demo_keep_source(const Email *e, const char *p, size_t n); // as it came, for signatures

// ── Pictures and files made for the demo (demoart.c) ────────────
typedef void (*MakeFn)(int arg, Buf *out);
void art_photo(int which, Buf *png);                   // painted scenes, 0..5
void *art_portrait(int seed);                          // Image *, 160 by 160
void art_shop(int which, Buf *png);                    // for the ceramics letter: 0 the wide one, 1..3 pieces
void art_pdf(const char *title, const char *const *lines, int n, Buf *out); // "# heading", "a\tb" right aligned, "---" a rule
void art_sheet(const char *const *rows, int n, Buf *xlsx);  // cells split by tabs
void art_zip(const char *const *names, const Buf *files, int n, Buf *out);

// ── The demo's letters (demoletters.c) and what they are made with ─
i64 demo_day(int days, int hour, int minute);          // days from today, in local time
void demo_blob_add(const char *id, MakeFn fn, int arg);
void demo_blob_paint(const char *id, MakeFn fn, int arg); // a picture: made on a thread, so nothing of the model's in there
void demo_blob_sized(const char *id, int w, int h);    // a PNG that is not painted yet begins as one of this size does
bool demo_blob_begin(const char *id, const void **p, size_t *n);
void demo_blob_put(const char *id, const void *p, size_t n);
void demo_letters(void);
void demo_head(Email *e, const char *extra);           // writes e->headers
