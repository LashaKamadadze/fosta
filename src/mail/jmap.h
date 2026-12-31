// Inside the engine only (jmap*.c). How the threads share the work:
//
//   interface   engine_* calls; owns the model; the only one to call model_*
//   worker      one per account: session, sync, sending what was done. Owns the
//               store and everything under "worker" in Acc
//   push        one per account: listens to the EventSource
//   pool        up to three per account, and three without one: bodies,
//               downloads, uploads, remote pictures, setting up accounts
//
// What crosses between them lies under Acc.mu, or travels in a Post through
// loop_post and belongs to whoever holds it. A Post names its account by
// Acc.gen, never by pointer: the account may be gone when it arrives.
#pragma once
#include "base/json.h"
#include "base/loop.h"
#include "mail/engine.h"
#include "mail/jmap_map.h"
#include "mail/store.h"
#include "net/net.h"
#include <pthread.h>
#include <stdatomic.h>
#include <time.h>

typedef struct Acc Acc;
typedef Vec(char *) Strs;
void jmap_strs_free(Strs *s);
void jmap_strs_add(Strs *s, const char *x);
bool jmap_strs_has(const Strs *s, const char *x);

// ── jmap_map.c ──────────────────────────────────────────────────
typedef struct {
    char *jid, *thread;        // these and the lists: in the arena of the Post
    bool full, is_new;         // full: everything; otherwise only boxes and keywords
    char **boxes, **kw;
    int n_boxes, n_kw;
    i64 send_at;
    Email e;                   // its strings are malloc'd, for the model to take over
} Mail;
extern const char JMAP_EMAIL_META[], JMAP_EMAIL_BODY[], JMAP_BODY_PART[];
bool jmap_mail_from_json(Arena *a, const Json *j, Mail *out);
void jmap_mail_free(Mail *m);
void jmap_mail_pack(const Mail *m, Buf *b);
bool jmap_mail_unpack(Arena *a, const char *p, size_t n, Mail *m);
i64 jmap_mail_packed_date(const char *p, size_t n);
void jmap_mail_pack_state(const Mail *m, Buf *b);
bool jmap_mail_unpack_state(Arena *a, const char *p, size_t n, Mail *m);
void jmap_body_from_json(const Json *j, Email *e);
bool jmap_body_cut(const Json *email);     // the server has given only the beginning of what is shown
void jmap_auth_from_headers(const Json *headers, Email *e);
void jmap_addrs_from_json(const Json *list, Addrs *out);
void jmap_addrs_write(JW *w, const char *key, const Addrs *a);
char **jmap_arena_keys(Arena *a, const Json *set, int *n);
void jmap_signature_text(const char *s, Buf *out);
Role jmap_role_from_name(const char *role);
void jmap_box_from_json(const Json *j, Mailbox *b);
void jmap_identity_from_json(const Json *j, Identity *i);
void jmap_calendar_from_json(const Json *j, Calendar *c);
void jmap_book_from_json(const Json *j, AddressBook *b);
int jmap_event_exceptions(Arena *a, const Json *j, Json ***out, const char ***ids); // the changed occurrences, each as a whole event
i64 jmap_event_occurrence(const Json *j, const char *id);
void jmap_event_old_style(Arena *a, const Json *j, JW *w); // as RFC 8984 had it
Json *jmap_json_patched(Arena *a, const Json *o, const Json *patch);
enum { JMAP_SRC = 200 };
bool jmap_card_news(const Json *was, const Json *now); // does it say something that it did not say then?
Json *jmap_event_fitted(Arena *a, const Json *was, const Json *now, const Json *patch); // the same for an event: its guests, links and calls, and its changed days
Json *jmap_days_stay(Arena *a, const Json *now, const Json *patch); // the patch, with a word for each changed day that would lose its last one: where guests are written to
Json *jmap_days_whole(Arena *a, const Json *now, const Json *patch, bool told); // the patch, with changed days that say all of themselves. now NULL: the patch is a new event. told: guests are written to
Json *jmap_card_fitted(Arena *a, const Json *was, const Json *now, const Json *patch); // made for the card `was`, NULL: not known; for the one that is there now: its paths lead to the same entries, and are cut where nothing is left for them to lead into
Json *jmap_photo_patch(Arena *a, const Json *card, const Json *photo); // CARD_PHOTO as an ordinary patch of this card; photo NULL or null: it is taken away
const Json *jmap_card_photo(const Json *card); // the entry of "media" that is shown: a photo, or where there is none the logo
bool jmap_photo_src(const Json *card, char out[JMAP_SRC]); // which picture that is, as a short word; false: none

// ── jmap_net.c: sessions and requests ───────────────────────────
typedef enum { CAP_CORE, CAP_MAIL, CAP_SUBMIT, CAP_VACATION, CAP_SIEVE, CAP_QUOTA, CAP_CALENDAR, CAP_CONTACTS, CAP_PRINCIPALS, CAP_AVAILABLE, CAP_COUNT } Cap;
typedef struct { char *jid, *name; u32 caps; bool readonly, ours; } Shared; // an account of the session; ours: one of the person's own
typedef struct {
    atomic_int refs;
    u64 cred;                  // which edition of the credentials `auth` was made from
    Vec(Shared) all;
    char *url, *api, *download, *upload, *events, *state;
    char *auth;                // the header that goes with it; never changes, so that every thread can use it
    char *account[CAP_COUNT];  // NULL: not offered
    char *me;                  // the person who has signed in, as the server names them where rights are given; NULL: not known
    int max_calls, max_get, max_set, max_requests, max_uploads;
    i64 max_files;             // of one letter together; 0: it does not say
    bool sieve_ids;            // see Account
    i64 max_upload, max_request, max_delay; // max_delay: of a send, seconds; 0: cannot
} Session;
Session *jmap_session_ref(Session *s);
Session *jmap_session_again(const Session *s, const char *auth); // a copy with another header
bool jmap_session_for(Session *s, const char *jid); // speak for this account from now on; false: it is not there. Only on a fresh one
char *jmap_own_url(const char *base, const char *given);
bool jmap_loopback(const char *host);
void jmap_session_drop(Session *s);

// What became of a request. OFFLINE: nobody answered. LATER: the server is busy
// or broken for now. AUTH: it does not know us. REFUSED: asking again is no use
typedef enum { NET_OK, NET_OFFLINE, NET_LATER, NET_AUTH, NET_REFUSED } Net;
typedef struct { const char *domain; const Strs *hosts; } Trust; // who may be given the password; domain NULL: only the hosts
bool jmap_host_ok(const Trust *t, const char *host);
bool jmap_url_trusted(const Trust *t, const char *url, char ask[256]); // else ask is the host to ask the person about
void jmap_url_host(const char *url, Strs *out);        // adds its host if it is not there
// hosts: accepted by the person. ask: 256 bytes or NULL; the host that would need a yes, or ""
typedef struct { const char *email, *server, *user, *secret; bool token; const Strs *hosts; char *ask; } Login;
char *jmap_auth_header(const char *user, const char *secret, bool token); // "Authorization: Basic ..."
// Looks everywhere a server may be announced. On success url, user are what worked (malloc'd)
Net jmap_discover(HttpClient *h, const Login *l, void (*step)(int step, const char *text, void *user), void *user, Session **out, char **url, char **login, char err[ERR_TEXT]);
Net jmap_session_fetch(HttpClient *h, const char *url, const char *auth, const Trust *t, Session **out, char **final, char ask[256], char err[ERR_TEXT]);
Net jmap_connect(HttpClient *h, const char *url, const Login *l, Session **out, char **final, char **login, char err[ERR_TEXT]); // an account that is set up
void jmap_session_hosts(const Session *s, Strs *out);

// ── jmap_auth.c: how an account signs in ────────────────────────
// Shared by the account and those that hang on it (Acc.parent): a token that is renewed is renewed for all of them
typedef struct { char *access, *refresh, *endpoint, *client; i64 expires; } Grant; // access: the token, or the password. expires: when to renew it, 0 never
void jmap_grant_free(Grant *g);
typedef struct {
    atomic_int refs;
    char *name;                // among the secrets
    bool token, oauth;         // fixed
    pthread_mutex_t mu;
    pthread_cond_t cv;
    Grant g;                   // from here on under mu
    bool save, busy, asked;    // save: it is not in the keyring yet; asked: that has been tried
    u64 gen;                   // counts the editions of the token
} Cred;
Cred *jmap_cred_new(const char *name, const char *secret, bool token, const Grant *g); // copies; both NULL: read from the keyring
Cred *jmap_cred_ref(Cred *c);
void jmap_cred_drop(Cred *c);
bool jmap_cred_load(Cred *c, char why[ERR_TEXT], bool *unsaved, const atomic_bool *stop);
char *jmap_cred_secret(Cred *c, u64 *gen, i64 *expires);
Net jmap_cred_renew(Cred *c, HttpClient *h, u64 gen, const Trust *t, bool *ours, bool *unsaved, char err[ERR_TEXT], const atomic_bool *stop); // ours: false when another account that shares it was quicker; then unsaved says nothing
bool jmap_cred_unsaved(Cred *c);
bool jmap_cred_fresh(Cred *c); // its saving has not even begun
bool jmap_cred_forget(Cred *c, const atomic_bool *stop); // true: it is gone for certain, and not only the keyring closed
typedef struct Flow Flow;
void jmap_flow_start(const char *email, const char *server, int way, const Strs *hosts, SetupState *st); // way 0: only find out which there are
void jmap_flow_stop(const SetupState *st);
void jmap_flows_end(void);
// What a try at signing in says to the interface
typedef struct { SetupState *st; int step, ways; bool done, ok, open; char text[ERR_TEXT], url[256], ask[256], code[64], visit[1024]; char *email; Strs hosts; Grant grant; } Told;
Told *jmap_told_new(SetupState *st, int step, const char *text);
void jmap_told_send(Told *t);
void jmap_told_free(Told *t);
bool jmap_url_allowed(const char *url);         // https, or http on this machine

typedef struct {
    const Session *ses;
    JW w;
    int n;
    u32 caps;
    Arena arena;               // holds the answer
    const Json *responses;
    double wait;               // seconds the server asks for, with NET_LATER
    char err[ERR_TEXT];
    const char *session_state;
    bool not_done;             // it failed, and for certain nothing of it was carried out
    bool (*goes)(size_t done, size_t total, void *user); // may it leave? NULL: as long as the account runs
    void *user;
} Req;
void jmap_req_start(Req *q, const Session *s);
int jmap_req_open(Req *q, Cap cap, const char *method); // then the arguments into q->w, then jmap_req_close
void jmap_req_close(Req *q);
int jmap_req_get(Req *q, Cap cap, const char *type, const char *const *ids, int n, const char *properties); // ids NULL: all; properties: JSON or NULL
void jmap_req_ref(Req *q, const char *key, int call, const char *method, const char *path);
Net jmap_req_send(Req *q, Acc *a, HttpClient *h, const char *auth);
const Json *jmap_req_result(const Req *q, int call, const char *method); // NULL if it failed
const char *jmap_req_error(const Req *q, int call);                      // the type of the error, or NULL
const char *jmap_req_error_text(const Req *q, int call);
void jmap_req_free(Req *q);
const char *jmap_clip(char *out, size_t size, const char *s); // copies what fits, never half a letter; NULL stays NULL
#define CLIP(s, n) jmap_clip((char[(n) + 1]){0}, (n) + 1, s) // for %s within a sentence
const char *jmap_clip_said(char *out, size_t size, const char *s); // the same of what somebody says: it ends with a whole sentence, or after a word and with "…"
#define CLIP_SAID(s, n) jmap_clip_said((char[(n) + 1]){0}, (n) + 1, s) // 600: longer than every sentence of ours, so only what a server says is cut
Net jmap_http_result(const HttpRes *r, bool answered, double *wait, char err[ERR_TEXT]); // what a status means

// ── The account ─────────────────────────────────────────────────
typedef enum { T_BOX, T_EMAIL, T_THREAD, T_IDENTITY, T_QUOTA, T_VACATION, T_SIEVE, T_SUBMISSION, T_CALENDAR, T_EVENT, T_BOOK, T_CONTACT, T_COUNT } Type;
typedef struct { const char *name; Cap cap; char prefix; bool changes, paged; } TypeInfo;
extern const TypeInfo JMAP_TYPES[T_COUNT];
const char *tr(const char *english); // app/settings.h: the language of the interface; from any thread
#define ALL_TYPES ((1u << T_COUNT) - 1)

typedef struct { char **v; u32 cap, used; int n; } Set; // of strings
bool jmap_set_has(const Set *s, const char *x);
bool jmap_set_add(Set *s, const char *x);
bool jmap_set_del(Set *s, const char *x);
bool jmap_set_at_any(const Set *s);  // is there anything in it?
const char *jmap_set_at(const Set *s, u32 i); // for going through all of cap; NULL where nothing is
void jmap_set_free(Set *s);
const char *jmap_map_get(const Set *m, const char *key); // a Set where each string has a second one behind it, which goes with it; NULL: not there
void jmap_map_put(Set *m, const char *key, const char *value);

typedef struct { char *blob, *name, *type; Buf data; bool here; } Along; // a file of something that moves to this account; blob: its name in the old one
typedef struct { u64 uid; char *blob, *err; Buf data; int how; char *jid, *account, *json; } Arrived; // what the old account has said about one. how: of a letter, a Brought; jid, account: where it lies now, and that account in the session; json: its keywords and receivedAt
// Of a letter that comes from another account (jmap_bring.c). BRING_GO: it is the same session, and the server copies it. WAIT: something is still to be done to it there. LATER: no line there, or no good answer.
// GONE: there is none any more. NOT: it cannot come. LIVE: the line there is back, or it is done with what was waited for
typedef enum { BRING_LETTER = 1, BRING_GO, BRING_WAIT, BRING_LATER, BRING_GONE, BRING_NOT, BRING_LIVE } Brought;
typedef struct Bring Bring;
// An op on its way, with what the interface knew when it was made
typedef struct {
    u64 uid;                   // names it between interface and worker, this run only
    u64 key;                   // its place on disk: when it was made, in microseconds
    Op *op;
    char whose[17];            // which store its ids belong to, see Acc.whose_is: always that of the account in whose queue it is. "-": there was none yet
    char from_whose[17];       // the same for op->from_jid, in the account it comes from
    char *by;                  // the address of the account it was made in. Its number may be given to another one, when the list of accounts was lost (673). NULL: by an earlier version, or in a shared one
    bool own;                  // its ids went through the gate; not so with those of early builds
    bool due;                  // its files are not on the disk yet: counted in jmap_files_due
    double due_at; int due_tries; // this run only: they did not get there, as on a full disk, and are tried again then
    int tries, done;           // done: how many of its ids are dealt with
    bool drafted, tried, late; // drafted, tried: the letter, or its sending, may have reached the server; late: it waited long
    char *since;               // the server's state before the first try: what it has made after that may be ours
    i64 look;                  // this run only: when the server is asked next whether it went out, see jmap_settling
    i64 made, send_at, tried_at;
    int draft_id;
    char *message_id, *in_reply_to, *references, *answers, *forwards; // the last two: emails to mark
    char *email_jid, *submission;  // made on the server so far
    Strs replaces;             // older copies of the draft
    bool tidied;               // they are gone from the server, or are litter
    // The server wanted a pause ("Rate limit exceeded, try again later"):
    i64 again;                 // not before this
    bool held;                 // it waited for that the last time (letter_gap)
    u64 about;                 // which event it changes (letter_about); 0: none, or not known yet
    int pauses;                // so many so far
    bool lost;                 // it waits (again) because the server had lost what was uploaded for it
    int forgot;                // this run only: so often the server had lost what was uploaded for this letter, twice in a row, and we have it all
    bool some;                 // it has reached somebody: from then on only those in `left` are asked for again
    Strs left, before;         // before: the submissions so far
    // A letter that leaves in several parts (mail/parts.h): everything above that says how far it is speaks of one of them
    int part;                  // that one. All that went before is on the disk before the next one goes
    char *outcome;             // one letter for each: '?' still to go, 's' sent, 'x' refused for good, 'd' in doubt. NULL: it goes as one, or has not begun
    bool said;                 // it is through, and told, while the disk was full. What is left is to delete the copies once the disk has our notes. The next run does not begin it again
    char *main_jid;            // the one for To and Cc, which lies in Sent
    char *bad;                 // who refused it for good, a sentence for the end
    char *refusal;             // it is refused for good, or this part of it is: not tried again, only told, by the next run if need be
    Vec(Along) along;          // this run only: the old account has them until the end
    int asked, refused;        // so often
    bool packed;               // in this run: it waits because the letter that it quotes could not be cleaned
    Strs told;                 // this run only: letters that lie elsewhere than the interface believes; it hears of them at the end
    bool full;                 // a file did not go up because of the quota
    Bring *come;               // this run only: how far a letter from another account is
} Rec;
void jmap_rec_free(Rec *r);
void jmap_rec_write(const Rec *r, Buf *out);
Rec *jmap_rec_read(const char *json, size_t n);

typedef struct { char *email, *id; int temp; i64 at; double check; char *mid; int tries; } Held; // a submission the server holds back. mid: the Message-ID of the letter, for the server may give the two names out again (611)
typedef struct { char *id; i64 date; } Aged;
typedef struct { int temp; i64 at; } Wired; // a letter by its number in the outbox. at: the server holds it back, and sends it then; 0: it goes now
typedef struct { char *jid, *name, *role, *parent; } Box;
typedef struct { char *ref, *jid; } Ref;                     // "#17" or "#archive" → id
typedef struct {               // an op as the interface remembers it
    u64 uid, key;
    OpType type;
    int temp;
    char *kind, *json, *mark, *name; // name: of a letter that is to be sent, its Message-ID; of an answer to one day of a series, that day
    Set ids;
    Strs add, remove;
    int from; char *from_jid;  // it is being moved here from another account, where it is not shown any more
    bool looked;               // a withdrawal: the server was looked at in an earlier run, what is left are the later looks
    bool counts, late;         // late: from an earlier run, so the model does not know what it made
    bool copy, off;            // of an OP_BRING. off: it was called off, and only what may have come of it is looked for
    i64 size, date; char *mid, *subject; // and by what the letter is known
    char *hid;                 // it lies here already, under this id, and the order does not know that yet: only one of the two is shown
} Shadow;
typedef struct Job Job;
typedef struct { int temp, to; u64 key; char *json; u64 brought; } Moved; // made in the new account: this op deletes it in the old one. brought: the key of the order that brought a letter

typedef struct { u8 sum[32]; size_t n; char *blob; double at; bool going; } Up;
struct Acc {
    int id;
    u64 gen;
    char *email, *name, *url, *user; // from the settings; user may be found out later
    Cred *cred;
    int parent;                // of a shared account: the one whose sign-in it uses. Its email is what the server calls it
    char *login;               // the address to sign in with: that of the parent
    char *jid;                 // of a shared account: its id in the session
    Strs without;              // shared accounts the person does not want to see
    Strs hosts;                // the only ones that get the password; fixed once the threads run
    u32 color;
    Acc *prev;                 // the same account with an older password, to be ended first
    Vec(u64) gens;             // of those: what became of their ops is ours to hear (interface only)
    atomic_bool stop;

    pthread_mutex_t mu;
    pthread_cond_t wake;       // of the worker
    // ── under mu
    Session *ses;              // NULL: not connected
    bool leaving;              // send what can be sent, then end
    double leave_by;           // from then on nothing waits any more for the letter before it (jmap_ops_last)
    bool worker_done, push_done, push_up, waiting;
    char *why;                 // why there is no connection; NULL: still trying
    Vec(Rec *) incoming;
    char *pushed[T_COUNT];     // states the server told of
    bool sync_now;
    bool try_now; double tried_now; // under mu: the person has asked for something that needs a connection, and when the last one did. The pause between two attempts is over then (531)
    bool push_soon;            // the line is back: the push begins anew, and does not sit out the pause it had come to
    bool submitting;           // a letter is on the wire: whoever leaves waits for the answer
    bool unkept;               // something is not on the disk: try again now
    bool keyring;              // something in the keyring was locked or unlocked
    bool told;                 // of a shared account: the server does push its changes. Not all do, Stalwart 0.15 for one
    Strs older;                // mailboxes to fetch further back; "" for all
    // Which letters the ids here mean: the server and the account in it, as "https://mail.example.org b"; kept beside the ops (op-whose/). With another server
    // behind the same address, or another account, the same few characters name something else (542). whose_is: the mark of that store, which each op bears; it stays when the server has only another name.
    // whose_also: as good as whose_is, for it was given out while the keyring was closed, and nobody could read which one is on the disk
    // whose_were: the marks of all stores before this one, the newest first, also on the disk (op-were/). Only what bears one of these is of another store: any
    // other mark is a mistake of ours, and no reason to throw away what the person has done
    char *whose, whose_is[17], whose_also[17], whose_were[8 * 17 + 1];
    bool whose_again;          // read again: the keyring is open now
    int off_deaf;              // so often in a row an error was the answer when a letter for later was to be called off
    int deaf;                  // so often in a row the next question got an answer that says nothing: an error, or a refusal
    bool look;                 // a new connection: are the names that we know still those of the same letters? Asked before anything is done (jmap_whose)
    Vec(Aged) ages;            // the letters here and when they came, the newest first where `aged`: the newest are those that an older copy of the server's data does not have
    bool aged;
    bool set_back;             // the other mailbox is an older state of the same one: for what the person is told
    bool emptied;              // the store was that of another mailbox, and its file does not say yet that it is not any more
    bool whose_sure;           // looked at since the last connection. Before that nothing is done to anything
    char whose_seen[17];       // what the interface goes by: what it still pushes under the old one is known by it (main thread)
    Set broken; int mute;      // letters that the server cannot read itself: each is asked for alone. mute: so often in a row an answer was an error altogether (worker only)
    Set buried;                // ids of letters that the server told to be gone, see jmap_sync_fetch_known (worker only)
    Strs unsure;               // letters that the server may not have any more under this id, though it did not say so: asked after the next changes (under mu)
    char *query; int query_token; // the newest search, as a filter
    // Letters by their number in the outbox, under mu. Whoever comes first decides: the interface puts one among the `taken`, or the worker
    // among the `wired`, before the first byte of its sending. There it stays as long as it may have gone (522)
    Vec(int) taken;
    Vec(Wired) wired;
    Strs litter, litter_late;  // letters that this computer has made and that have to go from the server (op-gone/); late: of the run before, for the worker (under mu)
    double litter_at;          // when that is tried again
    int litter_tries;
    Strs mine;                 // submissions that this computer has made and that are over: their notes on the server are deleted now and then, see jmap_subs_tidy (under mu)
    bool look_now;             // a shared account whose mailbox has just been opened (under mu)
    bool tidy;                 // the next round may do so
    Set made;                  // "C/id": contacts, events and calendars made here, of which the server has not spoken yet (1036). Its first letter: JMAP_TYPES.prefix
    Strs reread;               // letters whose change was refused as a whole: shown as the server has them
    Set nothing;               // names of what never came to be: taken back, or refused, and the person knows
    Vec(Ref) refs;
    Vec(HttpClient *) clients; // all that may be in a call
    int api_calls, uploads;    // running now, against the server's limits
    Vec(Up) ups;               // under mu, with slot: files that go up or have just gone, see jmap_upload_file
    pthread_cond_t slot;
    Vec(Job *) jobs;
    Vec(Arrived) arrived;
    Vec(Moved) moved;          // for the interface to hand on
    Strs again;                // "V<id>": objects to be shown again as they are in the store
    Vec(void *) uploading, unwanted; // users of the uploads that run; of those that are to end
    int threads, busy_slow, idle;
    double imports_at; int import_fails; // no letter of an import goes up before that: the line broke, or the server was busy, so many times in a row (733)
    atomic_bool upload_own; // of a shared one: files go up into the account of whoever is signed in, and are taken from there. Stalwart wants it so: 1.x refuses them here, 0.15 does not find them again
    bool once_more;         // worker: jmap_ops_run has left something that can be done now
    bool no_copy;           // worker: this server does not copy a letter into this account by itself (Email/copy), though the session has both
    atomic_bool bring_slow; // letters of another account wait since the server takes only so many in an hour
    double import_told; // when it was said that the server takes only so many in an hour
    pthread_cond_t job;
    pthread_t pool[3];
    // ── worker
    const Json *cals_named;    // while they are taken in: id and isVisible of all calendars
    u32 unshares;              // the types of which it is no use to ask by name whom they are shared with: it says so anyway, or not at all
    pthread_t worker, push;
    bool has_worker, has_push;
    HttpClient *http;
    Db *store;
    char *my_url, *my_user;    // url and user as the worker knows them
    char *state[T_COUNT];
    Set known[T_COUNT];
    Vec(Box) boxes;
    Vec(Rec *) ops;            // on disk in jmap_ops_db since engine_push
    Vec(Rec *) refused;        // for good, and not told yet (under mu)
    Vec(Held) held;
    Vec(Held) held_late;       // under mu: those that the file of the ops names, for the worker (jmap_held_known)
    bool held_read;            // all with a number of ours stand in that file, too
    Set looked;                // marks of drafts whose versions of earlier runs have been looked for
    Set uids;                  // of contacts: id → uid
    struct { bool listed, complete, check, begun; int at, next, limit, total, before; Strs todo, recheck; int rechecked; Set seen; double shown; } fill;
    Strs prefetch;
    u32 want;                  // types to ask for
    bool recount;              // a mailbox has come back, or something else does not fit: every letter is compared with the server's list
    // An answer may be bad for a moment (empty lists, half of what was asked for). It is not believed, and asked for again:
    u32 doubt;                 // these types, at doubt_at
    double doubt_at;
    u32 empty_once;            // a list that had something was empty, once
    int doubts, holes;         // how often in a row; answers in a row that left out something without a word
    bool tally;                // compare the number of letters here with the server's
    enum { TALLY_FITS, TALLY_ASKED, TALLY_COMPARED } tallied; // it did not fit; nor after all of them were compared
    int off;                   // the difference then,
    u64 off_state;             // and the state of the server's letters
    int behind, odd;           // so often in a row there were changes first; the difference that stayed after everything was compared
    Strs gone_boxes;           // mailboxes that went in this run
    bool look_soon;            // something was missing in the session: look at it again in a moment (under mu)
    char *refusal_said;        // what stood there as refused when a trouble of the connection took its place (main thread)
    int missed;                // how often in a row the session has not named this shared account (on the main thread)
    u32 denied;                // of an account shared with us: the capabilities that the server names but does not let us use. Asked for again with every look at everything
    double poll_at, retry_at;
    int failures;
    bool onward;               // since the last failure something that waits has come a step further on the server: a letter in its several steps, or an op to its end
    bool carried;              // an order has ended in this round, and that is not on the disk for certain (jmap_ops_run)
    struct { u64 what; double at; int number; } told_of[64]; // meetings whose guests the server has written to in this run (letter_told). number: of the letter that called it off
    int told_at;
    bool has_secret;
    double renewed;            // when the token was last renewed because the server did not take it
    char no_secret[ERR_TEXT];       // why the password is not to be had; "" if there simply is none
    char err[ERR_TEXT];             // why the last request failed, and how long the server wants to be left alone
    double wait;
    u64 boxes_hash;            // of the mailboxes as last told
    Vec(Ref) principals;       // address → id; under mu
    char *ignored_state;       // of a session: asked again, came back the same
    bool old_calendar;         // it wants RFC 8984 as first written
    // ── interface
    Vec(Shadow) shadows;
    bool loaded;               // what the disk knew has been shown
    Strs exceptions;           // ids of changed occurrences the model has
    Set photos, shown;         // id of a contact → which picture it has (jmap_photo_src), and which one the model has got
    Set uid_of;                // uid → id of contacts, also of some that are gone
    Strs lacking;              // ids of groups with somebody in them who has not come yet
};
void jmap_acc_client(Acc *a, HttpClient *h, bool add);
Session *jmap_acc_session(Acc *a);  // a reference, or NULL
// What "#17" became is on the disk before the op that made it is forgotten, so that every op, draft or open letter that
// says "#17" is understood by later runs too
char *jmap_ref_find(Acc *a, const char *ref); // malloc'd id, or NULL; ids that are no reference come back as they are
void jmap_ref_set(Acc *a, const char *ref, const char *jid);
void jmap_ref_theirs(Acc *a, int temp, const char *jid); // the letter was here before, and is not to be deleted as "#17"
void jmap_ref_lost(Acc *a, const char *jid); // that thing is gone: "#archive" does not lead to it any more

void jmap_granted(const char *email, Grant *g);        // the same for what a sign-in has brought; takes it
void jmap_accept(const char *email, const char *host); // on the interface thread: remembered until the account is added

// ── Posts to the interface ──────────────────────────────────────
#define PART_KEYWORD "fosta-part-" // on the server, the copies of an encrypted letter for those in Bcc, while it is on its way
typedef struct Post Post;
struct Post {
    u64 gen;
    void (*run)(Acc *a, Post *p); // a NULL: the account is gone, only free what is held
    bool heir;                 // what became of an op: where the person has signed in anew meanwhile, the new Acc hears it
    Arena arena;
    Vec(Mail) mails;
    const Json *json, *json2;
    const char *a, *b;         // in the arena
    char **ids;
    int n, kind, num;
    bool flag;
    u64 uid;
    double x;
    Buf buf;
    union { BlobFn blob; BusyFn busy; ShareFn share; void (*upload)(const char *, const char *, float, void *); void (*done)(bool, const char *, void *); ImportFn import; } fn;
    void *user;
    void **images;             // Image *, one for each contact in json, or NULL
};
Post *jmap_post_new(const Acc *a, void (*run)(Acc *a, Post *p));
void jmap_post_send(Post *p);
void jmap_post_state(Acc *a, AccState st, const char *why);
void jmap_run_mails(Acc *a, Post *p);       // mails; flag: from the disk
void jmap_run_begun(Acc *a, Post *p);       // num: an outbox letter of which somebody has a part
void jmap_run_gone(Acc *a, Post *p);        // kind: Type; ids
void jmap_run_objects(Acc *a, Post *p);     // kind: Type; json: a list
void jmap_run_op_done(Acc *a, Post *p);     // uid
void jmap_run_op_failed(Acc *a, Post *p);   // op, a: why
void jmap_run_sent(Acc *a, Post *p);        // num: outbox id, flag, a: why
void jmap_sent_key(int account, int temp, char out[60]); // under which the news lies on the disk until the model has heard it
void jmap_doubt_key(int account, int temp, char out[60]);    // under it lies the Message-ID of a letter in doubt
void jmap_finished_name(int account, int temp, char out[80]); // and under this one, among the kept files, its finished message, when it is signed or encrypted. Until engine_finished_gone
void jmap_own_name(Rec *r);                                  // a finished letter has its Message-ID already: by that one it is looked for
void jmap_run_draft_files(Acc *a, Post *p); // num: temp, ids: old and new name in turn
void jmap_run_draft_news(Acc *a, Post *p);  // num: temp, x: a DraftNews, a: why
void jmap_run_made(Acc *a, Post *p);        // a: kind ("" for a mailbox), num: temp, b: id
void jmap_run_progress(Acc *a, Post *p);    // x
void jmap_run_session(Acc *a, Post *p);     // kind: capabilities, num: can send later
void jmap_run_fetch(Acc *a, Post *p);        // uid: the op; num: the other account; ids: blob, name, type of each file wanted from there; n: how many strings
void jmap_run_moved(Acc *a, Post *p);
void jmap_run_bring(Acc *a, Post *p);        // uid: the order; num, a, b: the other account, the letter there and the mark of that store; ids[0]: the order's json; flag: with its bytes
void jmap_run_brought(Acc *a, Post *p);      // uid, kind: a Brought; a: why not, b: the letter's id there; ids[0]: its keywords and receivedAt; buf
void jmap_run_twice(Acc *a, Post *p);        // a letter that has gone to another account stays here as well; a: why
void jmap_run_open(Acc *none, Post *p);     // the keyring is open
void jmap_run_removed(Acc *none, Post *p);  // uid: its number, flag: nothing of it is left
void jmap_key_floor(u64 k);                 // no key of this run is older than those of the last one, whatever the clock says
u64 jmap_key_now(void);                     // names ops: grows, also from one run to the next
void jmap_run_search(Acc *a, Post *p);      // num: token, ids, kind: SearchEnd
void jmap_search_over(Acc *a, int token, SearchEnd how);
void jmap_run_local(Acc *a, Post *p);       // a: key, b: json; kept as a local blob
void jmap_run_body(Acc *a, Post *p);        // json: the email, or a: why there is none; ids[0]: which
void jmap_run_blob(Acc *a, Post *p);        // fn.blob with buf, or a: why not
void jmap_run_photo(Acc *a, Post *p);       // a: contact, b: jmap_photo_src, images[0]

void jmap_run_found(Acc *a, Post *p);
void jmap_run_whose(Acc *a, Post *p);
void jmap_run_unsaid(Acc *a, Post *p);
void jmap_run_unshared(Acc *a, Post *p);       // a, b: the address of the session and the name to sign in with
bool jmap_acc_secret(Acc *a);               // false: there is none
void jmap_run_unsaved(Acc *a, Post *p);     // a: why the password or token could not be saved, or NULL
void jmap_run_pushed(Acc *a, Post *p);      // a: the account in the session that has changed, json: type → state
void jmap_run_loaded(Acc *a, Post *p);      // everything from the disk is there
void jmap_run_shared(Acc *a, Post *p);      // ids: jid, name, flags of every shared account in the session, n: how many strings
bool jmap_key_answered(void);               // the keyring has said yes or no: what is on the disk can be read now, or not at all
bool jmap_unlock_local(bool may_ask, const atomic_bool *stop); // the key of our files, if it was not to be had at the start. may_ask: the person did something, a question is in order
void jmap_acc_quiet(Acc *a);
void jmap_acc_end_prev(Acc *a);
void model_calendar_gone(int account, const char *jid); // calmodel.c; belongs beside model_event_gone

// ── jmap_sync.c, jmap_ops.c ─────────────────────────────────────
void *jmap_worker_main(void *acc);
Net jmap_sync_fetch_known(Acc *a, const char *const *ids, int n);
Net jmap_sync_fetch_full(Acc *a, const char *const *ids, int n, bool is_new); // emails, by id: store and tell
bool jmap_whole(Acc *a, const char *const *ids, int n, const Json *res); // each of them is in the list or in notFound; if not it is to be asked for again
bool jmap_said_gone(const Json *res, const char *id); // in notFound
bool jmap_no_access(const Acc *a, const char *error); // the type of an error of a method
bool jmap_for_domain(const char *identity, const char *address); // "*@x.ge" and an address there
Net jmap_sync_refresh(Acc *a, const char *const *ids, int n);     // what can change of them
Net jmap_call(Acc *a, Req *q);                                    // send from the worker
void jmap_state_forget(Acc *a, Type t);
void jmap_local_post(Acc *a, const char *what, const char *text); // to the model, as "sieve-3"
void jmap_email_drop(Acc *a, const char *jid);
void jmap_object_take(Acc *a, Type t, const Json *o);             // store it; the caller tells the interface
void jmap_calendar_look(Acc *a, const char *id, const char *patch, bool here); // its colour, and whether it is shown. here: the server does not take them, so they are kept on this computer
void jmap_object_tell(Acc *a, Type t, const Json *o);             // both
void jmap_object_drop(Acc *a, Type t, const char *jid);
const Box *jmap_box_by_role(const Acc *a, Role r);
typedef enum { PUT_ON, PUT_PAUSE, PUT_LOST } PutOff; // no letter waits; the server wanted a pause; it has lost what was uploaded for one, and that goes up again later (588)
PutOff jmap_ops_put_off(const Acc *a);
Net jmap_ops_run(Acc *a, bool leaving);           // leaving: the last chance, nothing more is held back
void jmap_called_off(Acc *a, const char *id);     // a meeting has gone from the server by somebody else: before it is forgotten here
void jmap_ops_last(Acc *a);                       // that, and letters about one meeting one after the other
void jmap_post_draft(Acc *a, int temp, DraftNews what, const char *why);
bool jmap_thrown_away(Acc *a, Rec *draft);                         // a later op deletes this draft, which is not on the server yet: then it is let go here
bool jmap_ops_incoming(Acc *a);                                   // takes over what the interface has pushed; true: something
void jmap_refusal_tell(Acc *a, Rec *r, const Rec *of);           // of: what it was a part of, and both go on the disk at once. NULL: it is there already
void jmap_ops_take(Acc *a, Rec *r);                               // new from the interface: queue it, or see that it is not needed
extern atomic_int jmap_files_due;                                 // so many letters wait whose files are only in memory
void jmap_rec_due(Rec *r, bool due);
bool jmap_ops_settled(Acc *a);                                    // tries again to write what the disk did not take; false: it still does not
void jmap_ops_keep(Acc *a);                                       // the files of letters that wait, now that they can be written
void jmap_ops_sort(Acc *a);                                       // after loading: in the order they were made
void jmap_rec_save(const Acc *a, const Rec *r);
void jmap_rec_behind(Rec *r, const Acc *a, const Rec *first); // of a merge: see behind_first. Once for each. NULL: that one never came to be
bool jmap_op_behind(const Op *o, const char *first);
void jmap_rec_forget(const Acc *a, const Rec *r);
bool jmap_rec_files(const Rec *r); // a letter with files that may have to be copied
void jmap_kept_name(const Acc *a, const Rec *r, int file, char out[80]); // of the copy of a letter's file; file -1: the finished letter
#define KEPT_BLOB "#kept/" // and then that name: the blob id of a file the server does not have yet
Db *jmap_ops_db(void);                                            // for all accounts; opened before any thread
double jmap_ops_next(Acc *a);                                     // when the next one is due, monotonic; INFINITY: never
void jmap_held_load(Acc *a, const char *email, const char *json, size_t n);
i64 jmap_held_at(const Acc *a, const char *email);
Net jmap_subs_tidy(Acc *a, bool pressed, int *gone);             // deletes our notes of letters that are over on the server. gone: so many were deleted
Net jmap_litter_tidy(Acc *a);                                    // what is left over of letters that have gone is deleted on the server
Net jmap_held_check(Acc *a);
Net jmap_held_sure(Acc *a, bool news, bool *ours); // are they those that were meant? news: what the server does not have any more goes back to the outbox
void jmap_held_adopt(Acc *a, const Json *submission);
void jmap_held_only(Acc *a, const Set *orders);                  // these are all that wait there: of another computer's none else goes
Net jmap_held_look(Acc *a, int *waiting); // -1: nobody knows
void jmap_held_known(Acc *a);                  // the letters that the server holds for us, and under which number of the outbox, from the file of the ops: that outlasts the store

// ── jmap_search.c ───────────────────────────────────────────────
char *jmap_search_filter(int account, const char *query); // the query as a FilterCondition; on the interface thread. NULL: matches everything

// ── jmap_blob.c ─────────────────────────────────────────────────
void jmap_jobs_go(Acc *a);                  // connected: those that waited may start
void jmap_jobs_fail(Acc *a, const char *why); // no connection: those that need one
void jmap_jobs_free(Acc *a, bool tell);  // tell: who waits for an answer hears that none will come
extern atomic_int jmap_watched;          // see engine_watch
void jmap_job_body(Acc *a, const char *jid);
void jmap_job_blob(Acc *a, const char *blob, const char *name, const char *type, BlobFn fn, void *user);
void jmap_job_draft_blob(Acc *a, const char *jid, const char *blob, const Draft *d, int i, BlobFn fn, void *user);
void jmap_job_source(Acc *a, const char *jid, BlobFn fn, void *user);
void jmap_job_share(Acc *a, ShareKind kind, const char *id, const char *who, int may, ShareFn fn, void *user); // who NULL: only looks
void jmap_job_busy(Acc *a, const char *email, i64 from, i64 to, BusyFn fn, void *user);
void jmap_busy_here(int account, const char *email, i64 from, i64 to, BusyFn fn, void *user); // from the calendars that are here; on the interface thread
void jmap_job_photo(Acc *a, const char *contact, const char *blob, const char *type);
void jmap_photo_keep(const Acc *a, const char *blob, const Buf *file); // so that nobody has to fetch what was just sent
bool jmap_photo_kept(const Acc *a, const char *blob, Buf *out); // the file, if it has been fetched before
Image *jmap_photo_read(const Acc *a, const char *src, const char *b64); // blocks; as large as a stamp needs it
void jmap_job_photo_here(Acc *a, const char *contact, const char *src, const char *b64); // one that is not on the server yet
void jmap_job_upload_stop(Acc *a, void *user);
void jmap_job_upload(Acc *a, const void *p, size_t n, const char *type, void (*fn)(const char *, const char *, float, void *), void *user);
void jmap_job_import(Acc *a, const void *p, size_t n, const char *box, const ImportAs *as, ImportFn fn, void *user);
void jmap_job_bring(Acc *a, u64 gen, u64 uid, const char *jid, const char *json); // for the account `gen`: a letter of this one, whole
void jmap_jobs_import_stop(Acc *a, bool (*unwanted)(void *user));
void jmap_web_remote(const char *url, BlobFn fn, void *user);
typedef bool (*ListFn)(const void *p, size_t n, const void *about, size_t about_n);
void jmap_web_list(const char *urls, const void *about, size_t n, ListFn fn); // see ListStore in pim/pim.h
void jmap_web_post(const char *url, const char *body, void (*fn)(bool, const char *, void *), void *user);
void jmap_web_probe(const char *email, const char *server, const char *user, const char *secret, bool token, const Strs *hosts, SetupState *st);
extern const char JMAP_FILE_PROPS[];      // jmap_send.c: of an Email, for this
const char *jmap_file_in(const Json *e, const char *name, u64 size, int before); // the blob that the file has in it; before: so many of the same name and size stand before it. NULL: it is not in it, or nobody can tell which it is
extern _Thread_local bool jmap_over_quota; // the last upload of this thread was refused because there were too many of late: later it goes
Net jmap_upload_bytes(Acc *a, HttpClient *h, const void *p, size_t n, const char *type, bool (*progress)(size_t, size_t, void *), void *user, char **blob, char err[ERR_TEXT]);
// The same for a file of a letter. The letter that lies open sends it, and so does each save of its draft: while the one is at it the
// other waits for its blob, and does not send it once more. Servers count what goes up (Stalwart: 50 MB)
Net jmap_upload_file(Acc *a, HttpClient *h, const void *p, size_t n, const char *type, bool (*progress)(size_t, size_t, void *), void *user, char **blob, char err[ERR_TEXT]);
void jmap_uploads_forget(Acc *a); // the server has forgotten a blob: nothing that went up before counts any more
void jmap_body_key(const Acc *a, const char *jid, char out[300]);
void jmap_begins_add(int account, const char *p, size_t n); // main thread: how the pictures of a letter begin, as answer_body packs them
bool jmap_bodies_fetch(Acc *a, HttpClient *h, const char *const *ids, int n, bool tell); // into the cache, and to the model
void jmap_unsure(Acc *a, const char *jid);
double jmap_backoff(int failures, double most);
bool jmap_download(Acc *a, HttpClient *h, const char *blob, const char *name, const char *type, Buf *out, char err[ERR_TEXT]);
void *jmap_push_main(void *acc);
void jmap_web_trim(void);              // the cache is over its limit, perhaps
void jmap_web_stop(void);
