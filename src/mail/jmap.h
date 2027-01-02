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
const Json *jmap_event_new_style(Arena *a, const Json *j); // and as it is now, of one that says it so
Json *jmap_json_patched(Arena *a, const Json *o, const Json *patch);
enum { JMAP_SRC = 200 };
bool jmap_card_news(const Json *was, const Json *now); // does it say something that it did not say then?
Json *jmap_event_fitted(Arena *a, const Json *was, const Json *now, const Json *patch); // the same for an event: its guests, links and calls, and its changed days
Json *jmap_days_stay(Arena *a, const Json *now, const Json *patch); // the patch, with a word for each changed day that would lose its last one: where guests are written to
Json *jmap_days_stand(Arena *a, const Json *now, const Json *patch); // before such a patch, without a word: NULL: nothing
Json *jmap_unasked_kept(Arena *a, const Json *now, const Json *patch, bool told); // the patch, for an event whose guests nobody has asked: that stays known, or ends now
Json *jmap_link_told(Arena *a, const Json *now, const Json *patch); // the patch, so that guests are written to about a link or a zone as well
const Json *jmap_day_healed(Arena *a, const Json *was, const Json *event, const Json *day); // one changed day with all its guests, NULL: it has them
Json *jmap_days_single(Arena *a, const Json *now, const Json *patch, Json **before, Json **after); // the patch without who is asked to one day only, and what goes before it and after it. NULL: it goes as it is
Json *jmap_guest_again(Arena *a, const Json *was, const Json *patch); // both of several changes joined in one
Json *jmap_answers_kept(Arena *a, const Json *now, const Json *patch);
Json *jmap_day_left(Arena *a, const Json *now, const Json *patch); // what has to be told first, aloud: who is asked to one day only, and would not hear that it moves. NULL: nobody
bool jmap_nothing_new(Arena *a, const Json *now, const Json *patch); // the same, and nobody is asked anew
const Json *jmap_day_asked(Arena *a, const Json *now, const Json *order, const Json *fits); // who is asked to one day only by the order stays asked, whatever was joined into it
bool jmap_answer_meant(Arena *a, const Json *event, const char *day, const i64 seen[4]); // does it still lie where it lay when it was answered (Op.seen). day: of a series, NULL: all of it
bool jmap_order_there(Arena *a, const Json *now, const Json *patch); // is it already as the order wants it, but for the answers
const Json *jmap_days_mine(Arena *a, const Json *event, bool (*mine)(const char *email, void *user), void *user); // somebody else's series without the days that we were taken off
const Json *jmap_event_sound(Arena *a, const Json *event); // as it came from the server, without what is of another type than it has to be
Json *jmap_guests_off(Arena *a, const Json *now, const Json *before); // who goes with that, as something that jmap_back_patch understands. NULL: nobody
Json *jmap_back_patch(Arena *a, const Json *now, const Json *back); // adds them to what is there. NULL: nothing is missing
const Json *jmap_back_joined(Arena *a, const Json *one, const Json *other);
Json *jmap_off_again(Arena *a, const Json *now, const Json *back); // takes those off their days who stand there still. NULL: nobody does
Json *jmap_guests_last(Arena *a, const Json *was, const Json *patch, const Json *end); // the order (was NULL: a new event) without those whom it would ask and who are in no day of it in the end. NULL: nobody is
Json *jmap_days_first(Arena *a, const Json *now, const Json *patch, Json **back); // who goes from the series without a word while the first guest is asked to one day of it, and how he comes back. NULL: nobody
Json *jmap_days_healed(Arena *a, const Json *was, const Json *event); // the patch that puts them back, and lets a day follow an answer to all (was: before it came, or NULL). NULL: nothing is missing
Json *jmap_days_whole(Arena *a, const Json *now, const Json *patch, bool told); // the patch, with changed days that say all of themselves. now NULL: the patch is a new event. told: guests are written to
Json *jmap_card_fitted(Arena *a, const Json *was, const Json *now, const Json *patch); // made for the card `was`, NULL: not known; for the one that is there now: its paths lead to the same entries, and are cut where nothing is left for them to lead into
Json *jmap_photo_patch(Arena *a, const Json *card, const Json *photo); // CARD_PHOTO as an ordinary patch of this card; photo NULL or null: it is taken away
bool jmap_photo_src(const Json *card, char out[JMAP_SRC]); // which picture that is, as a short word; false: none

// ── jmap_net.c: sessions and requests ───────────────────────────
typedef enum { CAP_CORE, CAP_MAIL, CAP_SUBMIT, CAP_VACATION, CAP_SIEVE, CAP_QUOTA, CAP_CALENDAR, CAP_CONTACTS, CAP_PRINCIPALS, CAP_AVAILABLE, CAP_COUNT } Cap;
// principal.c: who somebody is. Where it stood: an answer to Principal/get; changedBy in a note about sharing; an account of the session, which says whose it is, or whose name is its
// owner's; or only a name in a list of those who see something
typedef enum { LEARNED_NOW, LEARNED_NOTE, LEARNED_OWNER, LEARNED_ACCOUNT, LEARNED_LISTED } Learned;
Principal *principal_read(const Json *x, Learned from); // the only one that makes them, out of this one object. NULL: what stands there does not fit together
bool principal_is(const Principal *p, const char *id);
bool principal_digits(const Principal *p);              // see jmap_digits
void principal_ask(const Principal *p, JW *w);          // into a list of ids
void principal_patch(const Principal *p, JW *w, const char *rights); // into the update of one object: what they may do, JSON. null: nothing
const Json *principal_entry(const Principal *p, const Json *with, int *times); // what they have in a shareWith; times: how often they stand there
typedef struct { char *jid, *name; Principal *person; u32 caps; bool readonly, ours; } Shared; // an account of the session; person: whose it is; ours: one of the person's own
typedef struct {
    atomic_int refs;
    u64 cred;                  // which edition of the credentials `auth` was made from
    Vec(Shared) all;
    char *url, *api, *download, *upload, *events, *state;
    char *auth;                // the header that goes with it; never changes, so that every thread can use it
    char *account[CAP_COUNT];  // NULL: not offered
    bool apart;                // letters would be sent from another account than the one that has the mail. There a letter of ours has no name, or one that is somebody else's: nothing is sent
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

// ── What is asked, and what changes something or gives something away ──
// Behind an address may be another server tomorrow, or an older copy of the same one, where every name means something else. So there are two kinds of requests. A Req asks. An Order changes
// something there, and nothing but jmap_order_send sends one: over a connection over which the server has shown that it is the one that is meant, or not at all. Files go the same way
// (jmap_upload_bytes), and words that somebody looks for (jmap_ask_there)
typedef enum { ST_EMAIL, ST_BOX, ST_SUBMISSION, ST_IDENTITY, ST_EVENT, ST_CALENDAR, ST_CARD, ST_BOOK, ST_SIEVE, ST_VACATION, ST_COUNT } StateOf; // what has a state of its own there
typedef struct { size_t at; int call; StateOf of; bool tied; } Change; // at: in the text, behind its accountId; tied: it needs what the one before it has made, and without that it is refused by itself
#define REQ_FIELDS \
    const Session *ses; \
    bool closes;               /* with this answer the server closes the connection, and says so */ \
    JW w; \
    int n; \
    u32 caps; \
    Arena arena;               /* holds the answer */ \
    const Json *responses, *calls; /* calls: what was asked, once the answer is there */ \
    u64 bad[2];                /* these answers are none, by their place (jmap_answer_whole) */ \
    double wait;               /* seconds the server asks for, with NET_LATER */ \
    char err[ERR_TEXT]; \
    const char *session_state; \
    bool unheard;              /* the server has it, and did not answer in the whole time */ \
    bool not_done;             /* it failed, and for certain nothing of it was carried out */ \
    bool stranger;             /* nothing was sent: it has not been looked who answers there. It is looked, and then it goes again */ \
    u64 over;                  /* the connection over which the answer came */ \
    Change set[16]; int n_set; bool never, recalls; /* never: it changes something, and was not begun as an Order; recalls: see jmap_order_recalls */ \
    bool (*goes)(size_t done, size_t total, void *user); /* may it leave? NULL: as long as the account runs */ \
    void *user;
typedef struct Req { REQ_FIELDS } Req;
typedef struct Order { REQ_FIELDS } Order;
#define ASKS(q) _Generic((q), Order *: (Req *)(q), default: (q)) // what both can be asked for
typedef enum { BAR_NONE, BAR_FILES, BAR_STATE, BAR_BUSY } Bar; // why something cannot go to a server that closes every connection: files; it takes no condition; it changes all the time
typedef struct Line { // a connection, and what is known of who is at its other end
    HttpClient *http;          // of one thread. That one may lend it to the worker, and waits until it has it back (Acc.lend)
    u64 who, over;             // who: Acc.mark, when all of the last look was answered by that one. over: every piece of that look came over this connection; nothing goes over any other
    char *session;             // the state of the session that the last piece of the look came with
    bool closes;               // with the last answer of the look the server has said that it closes the connection
    bool closed;               // it does that each time. Then there is only what follows
    char *state[ST_COUNT];     // out of the very answers that have shown who it is: "do this if nothing has changed since then" (ifInState, RFC 8620 5.3). Another server has another one
    u32 need;                  // of which kinds the next look has to bring that
    int quick, clash;          // so often in a row it was closed before what was to follow; so often something had changed meanwhile
    double looked_at, quick_at;
    // while it is being looked
    Bar bar;                   // why the last thing could not go over it at all
    bool strange;              // the last thing that was to go over it did not: it is looked first
    bool tried;                // the thread that has lent it has it back (jmap_blob.c)
    bool begun, torn;          // torn: the pieces do not come from one server for certain
    u64 piece; char *seen[ST_COUNT];
} Line;
void jmap_line_free(Line *l); // all but the client
const char *jmap_bar_text(Bar b);

void jmap_req_start(Req *q, const Session *s);
int jmap_req_open(Req *q, Cap cap, const char *method); // then the arguments into q->w, then jmap_req_close. Only what asks: an order that is begun so is never sent
int jmap_order_open(Order *q, Cap cap, const char *method); // the same for what changes something
void jmap_order_recalls(Order *q); // it takes back what we have sent, and waits for nothing that this server never gives: where it closes every connection and heeds no condition it goes all the same. Whoever orders it has asked just before whose it is, and looks at the answer whether it was that one
void jmap_order_tied(Order *q);                         // the last one is refused by itself where the one before it was not done, for it names what that one makes
void jmap_req_close(Req *q);
int jmap_req_get(Req *q, Cap cap, const char *type, const char *const *ids, int n, const char *properties); // ids NULL: all; properties: JSON or NULL
void jmap_req_ref(Req *q, const char *key, int call, const char *method, const char *path);
Net jmap_req_send(Req *q, Acc *a, HttpClient *h, const char *auth);
Net jmap_order_send(Order *q, Acc *a, Line *l, const char *auth); // NET_OFFLINE with q->stranger: nothing was sent, and it has to be looked first (l->need says for what)
bool jmap_heeds(Acc *a, StateOf of, const char *state); // see there
Net jmap_ask_there(Req *q, Acc *a, Line *l, const char *auth);    // a question that says something about the person: only to the one that is meant
Net jmap_look_send(Req *q, Acc *a, Line *l, const char *auth);    // a piece of the look itself. Refused (q->stranger) where it does not belong to the pieces before it
bool jmap_line_there(Acc *a, Line *l);                            // something may go over it now. Under no lock
bool jmap_line_file(Acc *a, Line *l, u64 *over, char err[ERR_TEXT]); // the same for a file, and over which connection
const Json *jmap_req_result(const Req *q, int call, const char *method); // NULL if it failed
const char *jmap_req_error(const Req *q, int call);                      // the type of the error, or NULL
bool jmap_is_passing(const char *type);
const char *jmap_req_error_text(const Req *q, int call);
void jmap_req_free(Req *q);
#define jmap_req_start(q, s) jmap_req_start(ASKS(q), s)
// The compiler refuses a change that is written down as a question. Where the method is put together while it runs, it is refused then (Req.never)
extern void jmap_that_is_an_order(void) __attribute__((error("this changes something: an Order, jmap_order_open and jmap_order")));
#define JMAP_ENDS(m, e) (__builtin_strlen(m) > sizeof(e) - 1 && !__builtin_strcmp((m) + __builtin_strlen(m) - (sizeof(e) - 1), e))
#define jmap_req_open(q, cap, method) ({ \
    if (__builtin_constant_p(JMAP_ENDS(method, "/set") || JMAP_ENDS(method, "/import") || JMAP_ENDS(method, "/copy")) && (JMAP_ENDS(method, "/set") || JMAP_ENDS(method, "/import") || JMAP_ENDS(method, "/copy"))) jmap_that_is_an_order(); \
    jmap_req_open(ASKS(q), cap, method); })
#define jmap_req_close(q) jmap_req_close(ASKS(q))
#define jmap_req_get(q, ...) jmap_req_get(ASKS(q), __VA_ARGS__)
#define jmap_req_ref(q, ...) jmap_req_ref(ASKS(q), __VA_ARGS__)
#define jmap_req_result(q, call, method) jmap_req_result(ASKS(q), call, method)
#define jmap_req_error(q, call) jmap_req_error(ASKS(q), call)
#define jmap_req_error_text(q, call) jmap_req_error_text(ASKS(q), call)
#define jmap_req_free(q) jmap_req_free(ASKS(q))
const char *jmap_clip(char *out, size_t size, const char *s); // copies what fits, never half a letter; NULL stays NULL
#define CLIP(s, n) jmap_clip((char[(n) + 1]){0}, (n) + 1, s) // for %s within a sentence
const char *jmap_clip_said(char *out, size_t size, const char *s); // the same of what somebody says: it ends with a whole sentence, or after a word and with "…"
#define CLIP_SAID(s, n) jmap_clip_said((char[(n) + 1]){0}, (n) + 1, s) // 600: longer than every sentence of ours, so only what a server says is cut
Net jmap_http_result(const HttpRes *r, bool answered, double *wait, char err[ERR_TEXT]); // what a status means

// ── The account ─────────────────────────────────────────────────
typedef enum { T_BOX, T_EMAIL, T_THREAD, T_IDENTITY, T_QUOTA, T_VACATION, T_SIEVE, T_SUBMISSION, T_CALENDAR, T_EVENT, T_BOOK, T_CONTACT, T_SHARE, T_COUNT } Type; // T_SHARE: what others have shared with us, or taken back
typedef struct { const char *name; Cap cap; char prefix; bool changes, paged; } TypeInfo;
extern const TypeInfo JMAP_TYPES[T_COUNT];
const char *tr(const char *english); // app/settings.h: the language of the interface; from any thread
#define SHARED_MARK "fosta:shared" // our own word in a stored mailbox, calendar or address book: others see it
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
typedef enum { BRING_LETTER = 1, BRING_GO, BRING_WAIT, BRING_LATER, BRING_GONE, BRING_NOT, BRING_LIVE, BRING_KEEP } Brought; // the last: it had been there before the order that says it brought it. So it stays there, and only a copy goes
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
    bool unnoted;              // it waits for the disk, and for no server: see disk_knows
    bool due;                  // its files are not on the disk yet: counted in jmap_files_due
    double due_at; int due_tries; // this run only: they did not get there, as on a full disk, and are tried again then
    int tries, done;           // done: how many of its ids are dealt with
    int broken;                // this run only: so many of its letters, the last ones, the server cannot do anything with just now (run_looked)
    bool behind;               // this run only: an order that waits comes first, for it is about the same thing (queue_weigh)
    bool over;                 // this run only: the server has done it, and it is forgotten as soon as our own copy is on the disk for certain (letters_done)
    bool over_said;            // and the interface has heard so, though the disk has not taken it
    bool unsaid;               // this run only: it stands aside because the server is in trouble with what it names, or nobody knows whose server it is (things_aside)
    double busy, aside;        // this run only: since when the server says that it is busy, and until when this order lets the others go first (jmap_once_more)
    bool drafted, tried, late; // drafted, tried: the letter, or its sending, may have reached the server; late: it waited long
    char *since;               // the server's state before the first try: what it has made after that may be ours
    char *ours;                // of one that moves here with its files: what the server has made of it, by its own word. It is looked at before the order is over, and may not be given back yet
    i64 look;                  // this run only: when the server is asked next whether it went out, see jmap_settling
    bool heard;                // this run only: the server has answered the last try (put_object)
    i64 made, send_at, tried_at;
    int draft_id;
    char *message_id, *in_reply_to, *references, *answers, *forwards; // the last two: emails to mark
    char *email_jid, *submission;  // made on the server so far
    Strs replaces;             // older copies of the draft
    bool tidied;               // they are gone from the server, or are litter
    // The server wanted a pause ("Rate limit exceeded, try again later"):
    i64 again;                 // not before this
    int blind;                 // so often the answer to where the older versions are could not be read, in this run
    i64 waits;                 // since when it waits for the copy of its letter, in this run (words_here)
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
    char *back;                // who was taken out of the event for a moment, and has to come back (jmap_back_patch): written down before he goes
    u64 with;                  // it went along with the order of this key, in one request (put_together), and that says whether it was sent. 0: by itself
    char *was;                 // the event as it stood here when it was changed: the order says what is different from that (jmap_event_fitted), whatever has come since. NULL: not known
    char *then;                // when it is done this goes as well, as an order of its own in the same place (days_split)
    char *refusal;             // it is refused for good, or this part of it is: not tried again, only told, by the next run if need be
    Vec(Along) along;          // this run only: the old account has them until the end
    int asked, refused;        // so often
    bool packed;               // in this run: it waits because the letter that it quotes could not be cleaned
    Strs told;                 // this run only: letters that lie elsewhere than the interface believes; it hears of them at the end
    bool full;                 // a file did not go up because of the quota
    char *known;               // of the letters it names: which they are, as it is under "op-known/", put down with the order itself (letters_known)
    double deaf_at;            // this run only: since when the server has nothing but an error for that question
    int odd;                   // this run only: so often the answer to the question whether it went was none that fits
    bool weighed;              // the server has all of it, as it was given (jmap_weigh)
    char *seen;                // this run only: its answer to that, for whoever wants to know the names of the files there (made_known)
    bool maybe;                // this run only: the server may have made it, and the answer was lost (jmap_twin_add)
    int unheard, unread;       // this run only: so often the server never answered it (1130); so often it did not say whether it has all of the letter
    Bar bar; double bar_until; // this run only: why it cannot go to this server, and when it is tried again
    Bring *come;               // this run only: how far a letter from another account is
} Rec;
void jmap_rec_free(Rec *r);
void jmap_rec_write(const Rec *r, Buf *out);
Rec *jmap_rec_read(const char *json, size_t n);

typedef struct { char *email, *id; int temp; i64 at; double check; char *mid; int tries; char *to; double deaf_at; bool doubt; } Held; // a submission the server holds back. mid: the Message-ID of the letter, for the server may give the two names out again (611). to: whom it goes to, one in a line. deaf_at: this run only, since when the server has nothing but an error for it. doubt: its time has passed, and nobody knows what became of it: told as soon as that is on the disk
typedef struct { char *id; i64 date; } Aged;
typedef struct { int temp; i64 at; } Wired; // a letter by its number in the outbox. at: the server holds it back, and sends it then; 0: it goes now
typedef struct { char *jid, *name, *role, *parent; } Box;
typedef struct { u64 key; int no; bool over; } AskedShare;   // over: the sync has heard something of it since
typedef struct { char *ref, *jid; } Ref;                     // "#17" or "#archive" → id
typedef struct {               // an op as the interface remembers it
    u64 uid, key;
    int type;                  // OpType; SHADOW_OVER (jmap.c): it is over
    int temp;
    char *was;                 // of one that moves: see engine_moved_from
    char *kind, *json, *mark, *name; // name: of a letter that is to be sent, its Message-ID; of an answer to one day of a series, that day
    Set ids;
    Strs add, remove;
    int from; char *from_jid;  // it is being moved here from another account, where it is not shown any more
    bool looked;               // a withdrawal: the server was looked at in an earlier run, what is left are the later looks
    bool counts, late;         // late: from an earlier run, so the model does not know what it made
    bool shown;                // of a copy: the interface has it. One that an earlier run has ordered is shown as soon as it is known what it is a copy of (copies_shown)
    bool copy, off;            // of an OP_BRING. off: it was called off, and only what may have come of it is looked for
    int way;                   // so many steps away is the account whose word it is shown by. 0: not from the disk
    bool came;                 // the letter that it makes is there: one bears its mark (CAME_KEYWORD)
    i64 size, date; char *mid, *subject; // and by what the letter is known
    Strs words;                // marks that it gets on the way (remove: those that it loses)
    bool tried; Strs before;   // of an order of an earlier run: it may have got through; and those that look like it and were there already are not it
    char *hid;                 // it lies here already, under this id, and the order does not know that yet: only one of the two is shown
    char *uid_made; bool fresh; // the uid of the contact or event that it makes; fresh: as in Op
    Strs brings;               // OP_WITHDRAW: the names that the copies of these files are to have here (KEPT_BACK), before the draft goes
} Shadow;
typedef struct Job Job;
typedef struct { int temp, to; u64 key; char *json; u64 brought; } Moved; // made in the new account: this op deletes it in the old one. brought: the key of the order that brought a letter

typedef struct { char *mid, *kept; double at; int turn; i64 since; bool over; } Twin; // a letter that may lie on the server twice, by its Message-ID: the answer to the first try was lost, and it could not be found. kept: the one that counts
typedef struct { u8 sum[32]; size_t n; char *blob; double at; bool going; } Up;
typedef struct { char *jid, *word; bool on, over; Strs lies; double until; } Late; // a change whose request broke: this keyword, or (word NULL) into these mailboxes. over: a later one has said otherwise, and is done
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
    bool sent, there;          // the order at hand was sent before, and what became of it is not known; and it is seen now that it got through
    bool soft;                 // why it was refused passes by itself
    bool overtaken;            // that has just happened
    char *seen_state;          // see seen_at
    bool like_it;              // a move was taken back, and there is one that says the same and does not bear its mark (put_object)
    bool state_too;            // object_now: and it is changed only while all of its kind is as it was then
    char *event_state, *only_in; // of the events, as they were last looked at; and a change that is taken only while they are still so (prepare)
    bool asks;                 // the order at hand asks somebody to one day only (Op.apart)
    bool joined;               // the order at hand is several that have waited (put_together)
    bool splits;               // the calendar is one that tells who is asked to one day of all of them: Stalwart 0.15, whose events have no "version"
    const char *base;          // Rec.was of the order at hand
    Rec **with;                // what goes along with it
    int n_with;
    bool only_look;            // prepare: is it there already, and nothing else
    bool overruled;            // something about events has come from the interface meanwhile: nothing was sent, and the queue is looked at anew
    bool found;                // what was to be made was there already, from an earlier try
    bool names_all;            // who had to go for that moment could not be taken off, so the letter would tell too much
    Rec *doing;                // the order at hand, for what prepare has to write down
    int ends;                  // 1: what the order makes is deleted by a later one. 2: and it is not at the server
    int alone;                 // 1: an order for all days stops where somebody is asked to one of them only. 2: it has
    bool letter_first;         // before this order another letter had to go: it waits as any other does
    Strs healed, healed_was;   // events of which the server has lost guests on some day (jmap_days_healed), and each as it was before, "": not known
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
    // other mark is a mistake of ours, and no reason to throw away what the person has done. Changed under mu, for the jobs read it
    char *whose, whose_is[17], whose_also[17], whose_were[8 * 17 + 1];
    bool whose_again;          // read again: the keyring is open now
    int off_deaf;              // so often in a row an error was the answer when a letter for later was to be called off
    int deaf;                  // so often in a row the next question got an answer that says nothing: an error, or a refusal
    double trouble_at;         // the same where it says that it is in trouble, and the order names a mailbox or an event
    double trouble_last;       // and when it was last seen so
    // Nothing can say just now whether this is still the same server, and the mail comes all the same. What came meanwhile does not say it either. Nothing is done there that was ordered for the one before
    // (jmap_blind_holds). blind_from: since then the mailboxes and the senders that are shown are those of the one that answers; 0: not yet. blind_over: that was over this connection
    bool blind; u64 blind_from, blind_over;
    double silent_at;          // since then it answers, and of the letters that an order names it says nothing; 0: it does not
    bool unproved;               // of something that was to be changed the server does not say whether it is the same: asked again before every other change
    bool look;                 // a new connection: are the names that we know still those of the same letters? Asked before anything is done (jmap_whose)
    Vec(Aged) ages;            // the letters here and when they came, the newest first where `aged`: the newest are those that an older copy of the server's data does not have
    bool aged;
    bool set_back;             // the other mailbox is an older state of the same one: for what the person is told
    bool unknown;              // or nothing was known here any more by which it could be told: the file is lost
    Strs whose_unmade;         // what was to be made in the store of before, and will not be: its names (jmap_ops_elsewhere)
    bool vouched;              // some letters stand beside the orders (jmap_vouch)
    bool emptied;              // the store was that of another mailbox, and its file does not say yet that it is not any more
    struct { u64 over; char store[17]; } proved[16]; int n_proved; // the last connections over which it was found out who answers, by their number, and whose that one is (under mu)
    u64 mark;                  // whose_is as a number, of the mailbox that was looked at last (under mu). Line.who is one of these
    Line own;
    _Atomic(Line *) line;      // a thread of the pool asks whether it is its own. own: of the worker; line: over which it works now: its own, or one that is lent to it
    Line *lend;                // under mu: a thread of the pool has to know who answers over its connection, and stands still until the worker takes this away (jmap_lent)
    bool looking, stranger;    // looking: what jmap_call sends now is a piece of the look; stranger: something was not sent, for nobody had looked over that connection (worker only)
    Bar bar;                   // the last order cannot go for this reason (worker only)
    u8 knows[ST_COUNT][3];     // does it heed ifInState, for a /set, an /import, a /copy? 1: yes, 2: no. Under mu
    bool whose_sure;           // looked at since the last connection. Before that nothing is done to anything
    bool here;                 // the same for the jobs, which run beside the worker (under mu): the server has the address that it had, or was looked at. That is enough to read
    char whose_seen[17];       // what the interface goes by: what it still pushes under the old one is known by it (main thread)
    Set broken; int mute;      // letters that the server cannot read itself: each is asked for alone. mute: so often in a row an answer was an error altogether (worker only)
    Set buried;                // ids of letters that the server told to be gone, see jmap_sync_fetch_known (worker only)
    Strs unsure;               // letters that the server may not have any more under this id, though it did not say so: asked after the next changes (under mu)
    char *query; int query_token; // the newest search, as a filter
    // Letters by their number in the outbox, under mu. Whoever comes first decides: the interface puts one among the `taken`, or the worker
    // among the `wired`, before the first byte of its sending. There it stays as long as it may have gone (522)
    Vec(int) taken;
    Vec(Wired) wired;
    Vec(Twin) twins, twins_late; // op-twin/; late: of the run before, for the worker (under mu)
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
    int *ref_at; u32 ref_cap; int ref_known; // where they stand, by their names: see ref_place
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
    Set came_in;               // by id, the letters that an import has just made there, each as letters_known writes it: an order for one may come before it is fetched
    double imports_at; int import_fails; // no letter of an import goes up before that: the line broke, or the server was busy, so many times in a row (733)
    atomic_bool upload_own; // of a shared one: files go up into the account of whoever is signed in, and are taken from there. Stalwart wants it so: 1.x refuses them here, 0.15 does not find them again
    bool no_room;              // the disk does not take what has to be on it before a letter goes: see disk_knows
    bool unheard, singly;   // worker: the last question got no answer in the whole time; so letters are done one at a time, until nothing waits for them any more
    bool no_method;         // worker: the last object could not be saved since the server does not know how
    bool own_order;         // worker: this server puts the mailboxes in an order of its own, and takes none (1120)
    bool once_more;         // worker: jmap_ops_run has left something that can be done now
    Strs over_ids, over_marks; // worker: letters whose order is over, and the mark that still has to be taken off each (jmap_bring_unmark)
    Strs over_late;            // under mu: "mark jid", from the notes of the run before (op-over/)
    double over_at;            // not asked again before this
    Vec(Late) late;         // worker: see jmap_late_seen
    bool no_copy;           // worker: this server does not copy a letter into this account by itself (Email/copy), though the session has both
    bool no_marks, keeps_marks; // worker: of CAME_KEYWORD: this server takes none; it has been seen to keep one
    bool box_busy;           // a mailbox was to be made on the way, and the server was too busy for that (make_box)
    double served;           // when the server did what an order wanted, last (jmap_once_more)
    atomic_bool bring_slow; // letters of another account wait since the server takes only so many in an hour
    bool import_barred;     // the letters of an import could not go to this server the last time (under mu)
    double import_told; // when it was said that the server takes only so many in an hour
    pthread_cond_t job;
    pthread_t pool[3];
    // ── worker
    const Json *cals_named;    // while they are taken in: id and isVisible of all calendars
    Set shared;                // "B/id": those of ours that others see. Kept with each object, as SHARED_MARK, where the server does not say it by itself
    Vec(AskedShare) share_asked; // what the window is asking just now about who sees something (under mu)
    int share_no;
    Set unsaid;                // the same names: of these it is not certain who sees them. The sign stays as it was, and they are asked for (shares_ask)
    u32 opened;                // the types of which all have been asked for in this run
    Set note_at;               // of each thing when the newest notice about it was made, while older ones may still come (main thread)
    Set notes_odd;             // notes that could not be read when they came first
    Set notes_had;             // notes about sharing that came with an answer that left out another one: these are not told again when it is asked anew
    pthread_t worker, push;
    bool has_worker, has_push;
    HttpClient *http;
    Db *store;
    char *my_url, *my_user;    // url and user as the worker knows them
    char *state[T_COUNT];
    char *bound[T_COUNT];      // the worker's: contacts and events as they stood after the last order, for the next one to hold only then (set_one). NULL: to be asked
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
    u32 doubt;                 // these types, each at its doubt_at
    double doubt_at[T_COUNT];
    u32 empty_once;            // a list that had something was empty, once
    int doubts[T_COUNT];       // how often in a row
    bool tally;                // compare the number of letters here with the server's
    enum { TALLY_FITS, TALLY_ASKED, TALLY_COMPARED } tallied; // it did not fit; nor after all of them were compared
    int off;                   // the difference then,
    u64 off_state;             // and the state of the server's letters
    int behind, odd;           // so often in a row there were changes first; the difference that stayed after everything was compared
    Strs gone_boxes;           // mailboxes that went in this run
    char *notes_at;            // the same, not yet certain on the disk (main thread)
    char *share_said;          // the state of the notes about sharing up to which all is kept for whoever has to be told: only then may it stand on the disk (under mu)
    bool look_session;         // somebody shares something, or no longer does: look at it at once (under mu)
    bool look_soon;            // something was missing in the session: look at it again in a moment (under mu)
    Vec(Rec *) untold;         // refused, and no window has said so yet: these stay on the disk until one has (main thread)
    char *refusal_said;        // what stood there as refused when a trouble of the connection took its place (main thread)
    int beyond;                // so many accounts of others are left out, as was said (main thread)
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
    u64 few_hash[T_COUNT];     // of the identities and the automatic reply as last told: James has one state for them, whatever they are (1244)
    Vec(Principal *) principals; // whose own address was asked for; under mu
    char *ignored_state;       // of a session: asked again, came back the same
    bool old_calendar;         // it wants RFC 8984 as first written
    // ── interface
    Set named; u64 named_at;   // which ids they are about, made anew when somebody asks and they are others (is_named)
    u64 no_del;                // the worker's: no order up to this key deletes somebody whom the server does not know yet (taken_off)
    int showing;               // a timer: what an earlier run made here is not all shown yet (show_waiting)
    int over;                  // so many of them are done with, and only not taken out yet (shadow_over)
    Vec(Shadow) shadows;
    bool loaded;               // what the disk knew has been shown
    Strs exceptions;           // ids of changed occurrences the model has
    Set photos, shown;         // id of a contact → which picture it has (jmap_photo_src), and which one the model has got
    Set uid_of;                // uid → id of contacts, also of some that are gone; of events behind a "\1"
    Set uid_more;              // uid → other ids under which that uid has been seen, "c3 c9": two cards may have one, and then they are two
    Strs lacking;              // ids of groups with somebody in them who has not come yet
};
void jmap_acc_client(Acc *a, HttpClient *h, bool add);
Session *jmap_acc_session(Acc *a);  // a reference, or NULL
// What "#17" became is on the disk before the op that made it is forgotten, so that every op, draft or open letter that
// says "#17" is understood by later runs too
char *jmap_ref_find(Acc *a, const char *ref); // malloc'd id, or NULL; ids that are no reference come back as they are
void jmap_ref_set(Acc *a, const char *ref, const char *jid);
// "there": the letter was here before; "ended": it came and has gone again
void jmap_ref_mark(Acc *a, const char *what, int temp, const char *jid);
bool jmap_ref_marked(Acc *a, const char *what, const char *ref);
void jmap_ref_lost(Acc *a, const char *jid); // that thing is gone: "#archive" does not lead to it any more

void jmap_granted(const char *email, Grant *g);        // the same for what a sign-in has brought; takes it
void jmap_accept(const char *email, const char *host); // on the interface thread: remembered until the account is added

// ── Posts to the interface ──────────────────────────────────────
#define PART_KEYWORD "fosta-part-" // on the server, the copies of an encrypted letter for those in Bcc, while it is on its way
#define CAME_KEYWORD "$fosta-came-" // and a letter that an order of ours has brought from another account, until that order is over (jmap_bring.c)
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
    Vec(Share) shares;         // each holds its person
};
Post *jmap_post_new(const Acc *a, void (*run)(Acc *a, Post *p));
void jmap_post_send(Post *p);
void jmap_post_drop(Post *p); // instead
char *jmap_open_copy(Rec *withdraw); // what is said when it stays on the server
int jmap_letter_kept(const char *letter); // engine_letter_kept
bool jmap_calls_off(const Rec *r, const Rec *made); // a move that was taken back, and what it was to make
char *jmap_uid_in(const char *json); // of a contact or an event that is to be made, malloc'd; NULL: it has none
void jmap_post_state(Acc *a, AccState st, const char *why);
void jmap_run_mails(Acc *a, Post *p);       // mails; flag: from the disk
void jmap_run_begun(Acc *a, Post *p);       // num: an outbox letter of which somebody has a part
void jmap_run_gone(Acc *a, Post *p);        // kind: Type; ids
void jmap_run_objects(Acc *a, Post *p);     // kind: Type; json: a list
int jmap_share_asks(Acc *a, ShareKind kind, const char *id); // the window is about to ask who sees it: the number of that question
bool jmap_share_newest(Acc *a, int no);     // it is answered: has the sync heard nothing of that thing since?
bool jmap_note_reads(const Json *note);     // does it say what of whose, and who could do what before and after?
int jmap_fetching(void);                    // so many files for orders of other accounts are on their way
void jmap_run_share_notes(Acc *a, Post *p); // json: a list of what others have shared or taken back; a: the state behind them
void jmap_run_op_done(Acc *a, Post *p);     // uid
void jmap_run_op_failed(Acc *a, Post *p);   // op, a: why
void jmap_run_sent(Acc *a, Post *p);        // num: outbox id, flag, a: why
void jmap_sent_key(int account, int temp, char out[60]); // under which the news lies on the disk until the model has heard it
void jmap_left_key(int account, int temp, char out[60]);     // it lies with a server that is not behind this address any more, and goes from there at its time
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
void jmap_run_no_older(Acc *a, Post *p);     // a: the mailbox, NULL: none has more
void jmap_run_late(Acc *a, Post *p);
void jmap_run_twice(Acc *a, Post *p), jmap_run_said(Acc *a, Post *p);        // a letter that has gone to another account stays here as well; a: why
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
bool jmap_whole(const char *const *ids, int n, const Json *res); // each of them is in the list or in notFound; if not it is to be asked for again
enum { JMAP_PAGES = 4000 }; // so many of one list are asked for: a server that gives others without end, whatever place is asked for, does not keep the worker for ever. What comes of it then is unsure
bool jmap_said_gone(const Json *res, const char *id); // in notFound
bool jmap_no_access(const Acc *a, const char *error);
bool jmap_shares_read(const Json *with);    // jmap_sync.c: is this what shareWith can be? // the type of an error of a method
bool jmap_for_domain(const char *identity, const char *address); // "*@x.ge" and an address there
Net jmap_sync_refresh(Acc *a, const char *const *ids, int n);     // what can change of them
Net jmap_call(Acc *a, Req *q);                                    // send from the worker
Net jmap_order(Acc *a, Order *q);                                 // the same for what changes something
void jmap_state_forget(Acc *a, Type t);
void jmap_local_post(Acc *a, const char *what, const char *text); // to the model, as "sieve-3"
void jmap_email_drop(Acc *a, const char *jid);
void jmap_object_take(Acc *a, Type t, const Json *o);             // store it; the caller tells the interface
void jmap_calendar_look(Acc *a, const char *id, const char *patch, bool here); // its colour, and whether it is shown. here: the server does not take them, so they are kept on this computer
void jmap_object_tell(Acc *a, Type t, const Json *o);             // both
void jmap_object_drop(Acc *a, Type t, const char *jid);
const Box *jmap_box_by_role(const Acc *a, Role r);
typedef enum { PUT_ON, PUT_PAUSE, PUT_LOST, PUT_FILES, PUT_STATE, PUT_BUSY } PutOff; // the last three: Bar; no letter waits; the server wanted a pause; it has lost what was uploaded for one, and that goes up again later (588)
PutOff jmap_ops_put_off(const Acc *a);
Net jmap_ops_run(Acc *a, bool leaving);           // leaving: the last chance, nothing more is held back
void jmap_called_off(Acc *a, const char *id);     // a meeting has gone from the server by somebody else: before it is forgotten here
Net jmap_days_heal(Acc *a);
const Json *jmap_asked_soon(Acc *a, Arena *arena, const Json *list); // events, with those who are about to be asked to one day again
void jmap_ops_last(Acc *a);                       // that, and letters about one meeting one after the other
void jmap_post_draft(Acc *a, int temp, DraftNews what, const char *why);
bool jmap_thrown_away(Acc *a, Rec *draft);                         // a later op deletes this draft, which is not on the server yet: then it is let go here
void jmap_ops_arrivals(Acc *a);                                   // what the old account has said about something that comes from there
void jmap_vouch_for(Acc *a, const char *jid, const char *mid, i64 size, i64 date); // the same of one that has just been made there, before it is fetched
void jmap_vouch(Acc *a);                                          // beside the orders it is kept what some letters are, should the file with all the others be lost
bool jmap_ops_incoming(Acc *a);                                   // takes over what the interface has pushed; true: something
void jmap_refusal_tell(Acc *a, Rec *r, const Rec *of);           // of: what it was a part of, and both go on the disk at once. NULL: it is there already
void jmap_ops_take(Acc *a, Rec *r);                               // new from the interface: queue it, or see that it is not needed
extern atomic_int jmap_files_due;                                 // so many letters wait whose files are only in memory
void jmap_rec_due(Rec *r, bool due);
bool jmap_ops_settled(Acc *a);                                    // tries again to write what the disk did not take; false: it still does not
void jmap_ops_keep(Acc *a);                                       // the files of letters that wait, now that they can be written
void jmap_ops_sort(Acc *a);                                       // after loading: in the order they were made
bool jmap_rec_save(const Acc *a, const Rec *r); // false: too large for the disk, and nothing of it is kept
bool jmap_too_large(const Rec *r);               // then it is not carried out, and that is said (jmap_ops_run)
void jmap_rec_behind(Rec *r, const Acc *a, const Rec *first); // of a merge: see behind_first. Once for each. NULL: that one never came to be
bool jmap_op_behind(const Op *o, const char *first);
void jmap_rec_forget(const Acc *a, const Rec *r);
bool jmap_file_only_there(const Acc *a, const OutFile *f); // uploaded, and not in the cache either
bool jmap_rec_files(const Acc *a, const Rec *r); // a letter with files that may have to be copied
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
enum { LINE_ENDS = 64 };      // so many bytes a letter may be longer after a server has taken it in, and still be the same
static inline bool jmap_as_long(i64 there, i64 was) { return there >= was && there <= was + LINE_ENDS; }
static inline bool jmap_page_full(const Json *answer, int asked) { // more may follow behind it. limit: the server gives fewer at once than it was asked for (RFC 8620, 5.5)
    const Json *ids = json_get(answer, "ids");
    return ids && ids->type == J_ARR && ids->len && (ids->len >= asked || json_get(answer, "limit"));
}
bool jmap_same_words(const Buf *a, const Buf *b); // but for the ends of their lines
void jmap_twin_add(Acc *a, const char *mid, const char *kept);
void jmap_twin_gone(Acc *a, int i);
void jmap_twins_adopt(Acc *a);
Net jmap_twins_look(Acc *a);
void jmap_no_list(Acc *a, bool none); // the server cannot say what was sent, and what waits
bool jmap_identity_here(Acc *a, const char *id, const char *json); // the sender's name, signature and the like, where the server keeps none of it; false: there is something else in it, too
bool jmap_ops_unheard(const Acc *a);
bool jmap_blind_holds(const Acc *a, const Rec *r);
void jmap_came_mark(const Rec *r, char out[48]);
void jmap_maybe_twice(Acc *a, const char *called);
extern atomic_int jmap_answer_in, jmap_trouble;
Net jmap_held_look(Acc *a, int *waiting); // -1: nobody knows
void jmap_held_known(Acc *a);                  // the letters that the server holds for us, and under which number of the outbox, from the file of the ops: that outlasts the store

// ── jmap_search.c ───────────────────────────────────────────────
char *jmap_search_filter(int account, const char *query); // the query as a FilterCondition; on the interface thread. NULL: matches everything

// ── jmap_blob.c ─────────────────────────────────────────────────
void jmap_jobs_fail(Acc *a, const char *why); // no connection: those that need one
void jmap_jobs_free(Acc *a, bool tell);  // tell: who waits for an answer hears that none will come
extern atomic_int jmap_watched;          // see engine_watch
void jmap_job_body(Acc *a, const char *jid);
void jmap_job_blob(Acc *a, const char *blob, const char *name, const char *type, bool shown, BlobFn fn, void *user);
void jmap_job_file(Acc *a, const Draft *d, int file, BlobFn fn, void *user);
void jmap_job_source(Acc *a, const char *jid, BlobFn fn, void *user);
void jmap_job_share(Acc *a, ShareKind kind, const char *id, const char *address, const Principal *who, int may, ShareFn fn, void *user); // address: only finds them; who: gives; neither: looks
void jmap_job_busy(Acc *a, const char *email, i64 from, i64 to, BusyFn fn, void *user);
bool jmap_busy_list(const Json *list, Busy **out, int *n); // what Principal/getAvailability says; false: some of it cannot be read, so nobody knows whether there is time
void jmap_busy_here(int account, const char *email, i64 from, i64 to, BusyFn fn, void *user); // from the calendars that are here; on the interface thread
void jmap_job_photo(Acc *a, const char *contact, const char *blob, const char *type);
void jmap_photo_keep(const Acc *a, const char *blob, const Buf *file); // so that nobody has to fetch what was just sent
char *jmap_photo_name(const Acc *a, const char *blob); // under which the file is kept; malloc'd
bool jmap_photo_kept(const Acc *a, const char *blob, Buf *out); // the file, if it has been fetched before
Image *jmap_photo_read(const Acc *a, const char *src, const char *uri); // "data:…". blocks; as large as a stamp needs it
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
void jmap_file_is(Acc *a, const char *mark, const char *is); // jmap.c: the file is called so now, for a new version of the draft was saved
char *jmap_file_now(Acc *a, const char *mark);
#define FILE_CID "@file.fosta"
const char *jmap_cid(const char *s, size_t *n); // without the "<" and ">" around it
bool jmap_cid_same(const char *a, const char *b);
const char *jmap_part_mark(const char *cid); // the mark of a file of ours, FILE_MARK characters; NULL: that is none
extern _Thread_local bool jmap_over_quota; // the last upload of this thread was refused because there were too many of late: later it goes
Net jmap_upload_bytes(Acc *a, Line *l, const void *p, size_t n, const char *type, bool (*progress)(size_t, size_t, void *), void *user, char **blob, char err[ERR_TEXT]);
// The same for a file of a letter. The letter that lies open sends it, and so does each save of its draft: while the one is at it the
// other waits for its blob, and does not send it once more. Servers count what goes up (Stalwart: 50 MB)
Net jmap_upload_file(Acc *a, Line *l, const void *p, size_t n, const char *type, bool (*progress)(size_t, size_t, void *), void *user, char **blob, char err[ERR_TEXT]);
void jmap_uploads_forget(Acc *a); // the server has forgotten a blob: nothing that went up before counts any more
void jmap_store_now(const Acc *a, char out[17]);     // the mark of the store that is behind the address, from any thread, not under mu. "": there was none yet
void jmap_blob_key(const Acc *a, const char *store, const char *blob, char out[300]); // store: whose name it is, NULL: of now
void jmap_body_key(const Acc *a, const char *jid, char out[300]);
void jmap_begins_add(int account, const char *p, size_t n); // main thread: how the pictures of a letter begin, as answer_body packs them
bool jmap_bodies_fetch(Acc *a, HttpClient *h, const char *const *ids, int n, bool tell); // into the cache, and to the model
void jmap_unsure(Acc *a, const char *jid);
double jmap_backoff(int failures, double most);
bool jmap_download(Acc *a, HttpClient *h, const char *blob, const char *name, const char *type, Buf *out, char err[ERR_TEXT]);
bool jmap_download_or(Acc *a, HttpClient *h, const char *blob, const char *name, const char *type, Buf *out, bool *gone, char err[ERR_TEXT]); // gone: the server has no such file, which is no trouble that passes
void *jmap_push_main(void *acc);
void jmap_web_trim(void);              // the cache is over its limit, perhaps
void jmap_web_stop(void);
