// uses: base/base.c base/json.c base/loop.c mail/jmap.c mail/jmap_net.c mail/jmap_auth.c mail/jmap_sync.c mail/jmap_ops.c mail/jmap_send.c mail/jmap_blob.c mail/jmap_search.c mail/jmap_map.c mail/draft_json.c mail/parts.c mail/store.c net/url.c crypto/*.c draw/image*.c sys/box_image.c sys/box.c sys/box_lock.c draw/inflate.c pim/zone.c pim/ics*.c pim/charset.c pim/mime_code.c mail/plain.c
// The engine against a server made of a few lines below: every answer is
// scripted, so that failures a real server rarely shows can be shown. The real
// one is in tests/stalwart.
#include "draw/image.h"
#include "engine_model.h"
#include "mail/draft_json.h"
#include "mail/jmap.h"
#include "mail/parts.h"
#include "crypto/crypto.h"
#include "net/net.h"
#include <math.h>
#include <arpa/inet.h>
#include <stdatomic.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <dirent.h>
#include <errno.h>

enum { NEVER = 86400 }; // between two looks for new mail: whatever comes has not been found by one of those
static atomic_int nights; // seconds the machine has slept, for those who ask
static atomic_bool no_space; // the disk is full
static atomic_bool hangs;    // the disk takes what is written, and never says that it has it
static int hang(void) { while (atomic_load(&hangs)) usleep(5000); return 0; }
int fsync(int fd) { (void)fd; return hang(); }
static atomic_long log_end, log_sure; // local.log: how far it is written, and how far of that is certain when the power goes
static bool is_log(int fd) { char at[40], to[1100]; snprintf(at, sizeof at, "/proc/self/fd/%d", fd); const ssize_t n = readlink(at, to, sizeof to - 1); to[MAX(n, 0)] = 0; return str_ends(to, "/local.log"); }
static bool gone_already(void);
int fdatasync(int fd) { if (is_log(fd) && !gone_already()) atomic_store(&log_sure, atomic_load(&log_end)); return hang(); }
static atomic_int no_room; // so often a new file did not get its words
static bool new_file(int fd) { char at[40], to[1100]; snprintf(at, sizeof at, "/proc/self/fd/%d", fd); const ssize_t n = readlink(at, to, sizeof to - 1); to[MAX(n, 0)] = 0; return strstr(to, "/out/") != NULL; }
static bool refused(int fd) { struct stat st; return atomic_load(&no_space) && !fstat(fd, &st) && S_ISREG(st.st_mode); }
// As when the program is killed: after so many writes nothing more reaches the disk, nor the server. See ended_anywhere
static atomic_int writes_left = -1;
static bool dead(void) { return !atomic_load(&writes_left); }
static bool gone_already(void) { return dead(); }
static bool dies_at(int fd) {
    struct stat st;
    if (atomic_load(&writes_left) < 0 || fstat(fd, &st) || !S_ISREG(st.st_mode)) return false;
    if (dead()) return true;
    atomic_fetch_sub(&writes_left, 1);
    return false;
}
int unlink(const char *path) { return dead() ? 0 : (int)syscall(SYS_unlinkat, AT_FDCWD, path, 0); }
int rename(const char *a, const char *b) { return dead() ? 0 : (int)syscall(SYS_renameat2, AT_FDCWD, a, AT_FDCWD, b, 0); }
int ftruncate(int fd, off_t n) { return dead() ? 0 : (int)syscall(SYS_ftruncate, fd, n); }
ssize_t write(int fd, const void *p, size_t n) { if (dies_at(fd)) return (ssize_t)n; if (refused(fd)) { if (new_file(fd)) atomic_fetch_add(&no_room, 1); errno = ENOSPC; return -1; } return syscall(SYS_write, fd, p, n); }
ssize_t pwrite(int fd, const void *p, size_t n, off_t at) { if (dies_at(fd)) return (ssize_t)n; if (refused(fd)) { errno = ENOSPC; return -1; } if (is_log(fd)) atomic_store(&log_end, at + (off_t)n); return syscall(SYS_pwrite64, fd, p, n, at); }
int clock_gettime(clockid_t which, struct timespec *t) {
    int r = (int)syscall(SYS_clock_gettime, which, t);
    if (which == CLOCK_BOOTTIME) t->tv_sec += atomic_load(&nights);
    return r;
}

// ── What engine_model.h leaves out ─────────────────────────────
int contact_count(void) { return M.contacts.n; }
Contact *contact_at(int i) { return M.contacts.v[i]; }
bool secret_unlocked(void) { return !secrets_shut && !atomic_load(&secrets_wait); }
static UNUSED void (*keyring_changed)(void *user);
void sys_on_keyring(void (*fn)(void *user), void *user) { (void)user; keyring_changed = fn; }

// ── A server ────────────────────────────────────────────────────
enum { MAX_MAIL = 1300 };
typedef struct { int id, made, changed; bool seen, flagged, dead, in_b, trash, draft, answered, forwarded, filed; int part; char mid[80], subject[80];  bool tried, ghost; int like; } SMail; // ghost: has another id by now, and is not listed under this one, but still answered to; like: the id that it had
static struct {
    pthread_mutex_t mu;
    SMail mail[MAX_MAIL * 2];
    int n, state, requests, sets, submissions, sessions, streams, uploads;
    int calls_most, get_most;
    // What goes wrong
    int down;              // so many requests find nobody
    int busy;              // so many get 503
    bool no_rights;
    char asked_for[600];   // the registration of a program
    char *finished; bool lose_import; // see sealed_once
    int open_words;        // so many requests had them in them, readable: see never_open
    int session_ms; bool no_stream; // see comes_in_time
    bool half_done;        // the next one goes out, and the letter is not taken from the drafts
    bool no_record; int down_at_sending; // see send_once
    bool lose_answer;      // the next send is carried out, but its answer is lost
    int lose_at, lose_import_at, no_record_at, sendings, imports; // the same for the one with this number, counted from 1
    bool forgets;          // cannotCalculateChanges
    bool deny;             // 401
    bool looks, home_hidden; int looks_state; // see looks_call
    bool forbid;           // notUpdated: forbidden
    int busy_with;         // as Stalwart says it while it joins conversations: so often it does not let a letter be changed
    char forbid_one[20];   // only this letter
    bool forbid_moves;     // whatever takes a letter to another mailbox
    bool foreign, agreed, leaked; // the password must reach the hosts of x.ge from y.ge only after a yes
    const char *moved;     // the API is suddenly at another host
    bool no_events;        // no push at all
    const char *event;     // push that this account has changed
    // OAuth
    int count_more; // than there are
    bool empties; int boxes_made; // every list is empty, and nothing is said to be gone; so many mailboxes were to be made
    bool no_sender; int null_asked; // the session names no account for sending; so many questions with none
    int gap, short_list; // a bad moment: so many sessions leave out what is shared, so many lists of letters are empty
    const char *denies; // what is refused of account B, which names mail, calendars and contacts: the first letters of the kinds
    bool oauth, shares, rotates, revoked, no_pkce, other_issuer; // rotates: every refresh token works once; one that is used twice ends it all
    int access, refresh, refreshes, reused, registered, polls; // the numbers of the valid ones
    char challenge[64], code[40], client[40];
    int max_calls, max_get, page;
    int slow_down;         // milliseconds for a file from there
    atomic_int slow;       // milliseconds that the making of a draft takes
    atomic_int slow_letter; // and of a letter that is to go out
    atomic_int slow_gone;   // and of one that is to be deleted
    int slow_file;         // and an upload
    bool lose_draft;       // the answer to the next one is lost
    int forget_import;     // so many finished letters are refused, for the upload is not known any more
    int faster, mismatches; // so often somebody else changes a letter between a question and the order that goes by it
    bool lose_letter; char name[80]; // the same for a letter that is made to be sent, or put into Sent; name: the Message-ID of the last one made
    const char *no_draft;  // it takes none, and this is what it says
    bool files_go;         // the file of letter e7 is f7, and is forgotten together with it; a letter with a file it does not know is refused
    int created;           // letters ever made
    int limits;            // so many submissions are put off: "try again later"
    const char *limit_only; // but only for this address
    int quota, has_named, n_named, limit_errors;      // so many are refused as a whole with "rateLimit"
    struct { char email[20]; char status[600]; } sub[2000]; bool sub_gone[2000]; int theirs, most_subs, list_full, tidied, wrongly_gone, sub_pending, fill_after, cut_at; bool cut_answer; // cut_at: the connection goes at that request, before it arrives or before its answer does
    // what became of each submission; its id is s<number>
    char whole[4000];      // the last letter that was put there, as it came
    char given[2000];      // to whom something was delivered: "address subject;"
    struct { char account[4], kind[16], id[12], *json; bool dead; } obj[60]; int n_obj; // events and contacts, of account A and of Q, that of "other"
    struct { char account[4], id[12]; char *p; size_t n; } blob[60]; int n_blob;
    int files;             // 0: blobId is known here; 1: refused; 2: dropped without a word, data: too; 3: only blobId is
    int photos;            // of contacts: 1: refused inside of the card; 2: dropped without a word, there and as a file; 3: refused altogether; 4: every change is refused; 5: dropped inside, taken as a file
    int astray;            // so often a part of a letter went to somebody it was not made for
    int no_mail;
    int cut_when_gone;    // the power goes when this letter is deleted
    bool stumbles, stumble; // after every step that a letter has come on, the next request gets no answer
    int no_files_named;    // so many questions for the files of a letter meet a connection that breaks
    int webmail, no_look; // another program sends this draft just after somebody has looked at it; so many looks at keywords get no answer
    int no_deleting; bool deny_whole; // so many orders to delete letters fail for a moment: for each letter, or as a whole
    bool objects;          // it has calendars and contacts, and a second person
    bool lose_object;      // the answer to the next object made is lost
    bool no_files_there;   // the files of account A cannot be read just now
    char *last;            // the last request
} S = {.mu = PTHREAD_MUTEX_INITIALIZER, .state = 1, .max_calls = 4, .max_get = 100, .page = 1000};

#define LOCKED(x) ({ pthread_mutex_lock(&S.mu); typeof(x) v_ = (x); pthread_mutex_unlock(&S.mu); v_; })
struct HttpClient { atomic_bool stop, streaming; atomic_int nights; };
HttpClient *http_new(void) { return xcalloc(1, sizeof(HttpClient)); }
void http_free(HttpClient *c) { free(c); }
bool http_stopped(HttpClient *c) { return atomic_load(&c->stop); }
void http_abort(HttpClient *c) { atomic_store(&c->stop, true); } // the next one fails when nothing is running, as with the real one
void http_awake(HttpClient *c) { if (atomic_load(&c->streaming) && atomic_load(&c->nights) != atomic_load(&nights)) atomic_store(&c->stop, true); } // only what it fell asleep over
void http_res_free(HttpRes *r) { buf_free(&r->body); buf_free(&r->headers); free(r->final_url); *r = (HttpRes){0}; }
const char *http_header(const HttpRes *r, const char *name) {
    for (const char *p = r->headers.p; p && p < r->headers.p + r->headers.n; p += strlen(p) + 1) if (str_istarts(p, name) && p[strlen(name)] == ':') return p + strlen(name) + 2;
    return NULL;
}
int dns_srv(const char *name, Srv *out, int max) { (void)max; if (!str_eq(name, "_jmap._tcp.x.ge") && !str_eq(name, "_jmap._tcp.y.ge") && !str_eq(name, "_jmap._tcp.z.ge")) return 0; *out = (Srv){.target = "mail.x.ge", .port = 443}; return 1; }

static const char *who_asks = "A"; // under mu
static bool signed_in(const char *auth) {
    who_asks = str_eq(auth, "Basic b3RoZXI6cHc=") ? "Q" : "A"; // other:pw
    if (str_eq(who_asks, "Q")) return true;
    char now[40];
    snprintf(now, sizeof now, "Bearer at%d", S.access);
    return auth && (S.oauth ? str_eq(auth, now) && !S.revoked : str_eq(auth, "Basic bWU6cHc="));
}
static i64 came_at(const SMail *m) { return 1700000000 + (m->like ? m->like : m->id) * 60; }
static bool in_second(const SMail *m, const Json *args) { // Email/query with after and before
    const char *from = json_str(json_get(args, "filter"), "after"), *to = json_str(json_get(args, "filter"), "before");
    return (!from || came_at(m) >= time_parse_iso(from)) && (!to || came_at(m) < time_parse_iso(to));
}
static void write_mail(JW *w, const SMail *m, bool full) {
    char id[20];
    snprintf(id, sizeof id, "e%d", m->id);
    jw_obj(w);
    jw_kstr(w, "id", id);
    jw_key(w, "mailboxIds"); jw_obj(w); jw_kbool(w, m->trash ? "trash" : m->in_b ? "b" : "inbox", true); if (m->trash && m->in_b) jw_kbool(w, "b", true); jw_end_obj(w);
    jw_key(w, "keywords"); jw_obj(w); if (m->seen) jw_kbool(w, "$seen", true); if (m->flagged) jw_kbool(w, "$flagged", true); if (m->draft) jw_kbool(w, "$draft", true); if (m->tried) jw_kbool(w, "$fosta-tried", true); if (m->part) { char k[30]; snprintf(k, sizeof k, "fosta-part-%d", m->part); jw_kbool(w, k, true); } jw_end_obj(w);
    if (S.files_go && m->filed) { char list[120]; snprintf(list, sizeof list, "[{\"blobId\":\"f%d\",\"name\":\"a.txt\",\"type\":\"text/plain\",\"size\":5}]", m->id); jw_key(w, "attachments"); jw_raw(w, list); }
    if (full) {
        char at[24];
        time_iso(at, came_at(m));
        jw_kstr(w, "threadId", id); jw_kstr(w, "receivedAt", at); jw_kint(w, "size", 1000 + (m->like ? m->like : m->id)); jw_kstr(w, "subject", m->subject); jw_kstr(w, "preview", "p");
        jw_key(w, "messageId"); jw_arr(w); jw_str(w, m->mid); jw_end_arr(w);
        jw_key(w, "from"); jw_arr(w); jw_obj(w); jw_kstr(w, "name", "N"); jw_kstr(w, "email", "n@x.ge"); jw_end_obj(w); jw_end_arr(w);
    }
    jw_end_obj(w);
}
static SMail *find_mail(const char *id) { int i = id && *id == 'e' ? atoi(id + 1) : -1; return i > 0 && i <= S.n && !S.mail[i - 1].dead ? &S.mail[i - 1] : NULL; }
static SMail *new_mail(const char *subject, const char *mid) {
    SMail *m = &S.mail[S.n];
    *m = (SMail){.id = ++S.n, .made = S.state + 1, .changed = S.state + 1};
    snprintf(m->subject, sizeof m->subject, "%s", subject); snprintf(m->mid, sizeof m->mid, "%s", mid ? mid : "");
    S.state++;
    return m;
}
static const Json *resolve(const Json *args, const Json *done, const char *key, Arena *a) { // "#ids"
    char ref[20];
    snprintf(ref, sizeof ref, "#%s", key);
    const Json *r = json_get(args, ref);
    if (!r) return json_get(args, key);
    for (const Json *d = done->child; d; d = d->next)
        if (str_eq(json_at(d, 2)->str, json_str(r, "resultOf")) && str_eq(json_at(d, 0)->str, json_str(r, "name"))) return json_path(json_at(d, 1), json_str(r, "path") + 1);
    (void)a;
    return NULL;
}
// Notes of what was sent, by the numbers in their ids: the first `theirs` were made by another program. most_subs: it keeps no more
static int subs_kept(void) { int n = S.theirs; for (int i = 0; i < S.submissions; i++) n += !S.sub_gone[i]; return n; }
static void submission(JW *o, const Json *args) {
    const Json *gone = json_get(args, "destroy");
    for (const Json *x = gone ? gone->child : NULL; x; x = x->next) {
        int i = atoi(x->str + 1);
        if (*x->str != 's' || S.sub_gone[i] || (S.sub_pending && i >= S.sub_pending)) S.wrongly_gone++;
        else S.sub_gone[i] = true, S.tidied++;
    }
    if (gone) { Buf b = {0}; json_write(gone, &b); jw_key(o, "destroyed"); jw_raw(o, b.p); buf_free(&b); return; }
    const Json *s = json_path(args, "create/s"), *to = json_path(s, "envelope/rcptTo");
    SMail *m = find_mail(json_str(s, "emailId"));
    if (S.most_subs && m && subs_kept() >= S.most_subs) { // as Stalwart 1.3.2 says it (366)
        S.list_full++;
        jw_key(o, "notCreated"); jw_raw(o, "{\"s\":{\"type\":\"overQuota\",\"description\":\"There are too many email submissions, please delete some before adding a new one.\"}}");
        return;
    }
    if (S.limit_errors || !m) {
        if (m) S.limit_errors--;
        jw_key(o, "notCreated"); jw_raw(o, m ? "{\"s\":{\"type\":\"rateLimit\"}}" : "{\"s\":{\"type\":\"invalidProperties\",\"description\":\"no such email\"}}");
        return;
    }
    static const char *const FOR[] = {"you@x.ge cc@x.ge nobody@x.ge", "hid@x.ge nobody@g", "den@x.ge"};
    for (const Json *t = to && str_eq(m->mid, "several@x.ge") ? to->child : NULL; t; t = t->next) S.astray += m->part > 2 || !strstr(FOR[m->part], json_str(t, "email"));
    Buf st = {0}, given = {0};
    bool limit = S.limits > 0 && S.limits--;
    for (const Json *t = to ? to->child : NULL; t; t = t->next) { // as Stalwart says it
        const char *who = json_str(t, "email");
        bool off = limit && (!S.limit_only || str_eq(S.limit_only, who)), no = str_starts(who, "nobody");
        buf_fmt(&st, "%s\"%s\":{\"delivered\":\"%s\",\"smtpReply\":\"%s\"}", st.n ? "," : "", who, off || no ? "no" : "queued",
                no ? "550 5.1.2 Mailbox does not exist." : off ? "452 4.4.5 Rate limit exceeded, try again later." : "451 4.7.1 Try later");
        if (!off && !no) buf_fmt(&given, "%s %s;", who, m->subject);
    }
    if (++S.sendings == S.no_record_at) S.no_record = true;
    if (S.no_record) { // it goes out, and nothing is written down
        S.no_record = false;
        snprintf(S.given + strlen(S.given), sizeof S.given - strlen(S.given), "%s", given.p ? given.p : "");
        buf_free(&st); buf_free(&given);
        return;
    }
    snprintf(S.sub[S.submissions].email, sizeof S.sub[0].email, "%s", json_str(s, "emailId"));
    snprintf(S.sub[S.submissions].status, sizeof S.sub[0].status, "%s", st.p);
    snprintf(S.given + strlen(S.given), sizeof S.given - strlen(S.given), "%s", given.p ? given.p : "");
    char made[40];
    snprintf(made, sizeof made, "{\"s\":{\"id\":\"s%d\"}}", S.submissions++);
    if (S.half_done) S.half_done = false; else m->draft = m->tried = false; // cut off between the submission and what is to follow it
    m->changed = ++S.state;
    if (S.fill_after && !--S.fill_after) S.theirs = S.most_subs; // another program fills it up
    jw_key(o, "created"); jw_raw(o, made);
    buf_free(&st); buf_free(&given);
}
static void strip_files(Json *o) { // what this server does not know
    for (Json **x = &o->child; *x;) if (str_eq((*x)->key, "links") || str_eq((*x)->key, "media")) *x = (*x)->next; else x = &(*x)->next;
}
// Calendars and identities made here: they have a name and no uid
static struct { char kind[16], name[40]; } named_[40];
static bool named_call(const char *kind, const char *verb, const Json *args, JW *o) {
    bool cal = str_eq(kind, "Calendar");
    if (str_eq(verb, "set")) {
        const Json *c = json_path(args, "create");
        for (const Json *x = c ? c->child : NULL; x; x = x->next) {
            char made[80];
            snprintf(named_[S.n_named].kind, 16, "%s", kind); snprintf(named_[S.n_named].name, 40, "%s", json_str(x, "name") ? json_str(x, "name") : "");
            snprintf(made, sizeof made, "{\"%s\":{\"id\":\"n%d\"}}", x->key, S.n_named++);
            jw_key(o, "created"); jw_raw(o, made);
        }
        return true;
    }
    char st[12];
    snprintf(st, sizeof st, "n%d", S.n_named);
    jw_kstr(o, "state", st); jw_key(o, "list"); jw_arr(o);
    jw_raw(o, cal ? "{\"id\":\"home\",\"name\":\"Home\",\"isDefault\":true}" : "{\"id\":\"I\",\"name\":\"Me\",\"email\":\"me@x.ge\"}");
    for (int i = 0; i < S.n_named; i++) { char one[160]; snprintf(one, sizeof one, "{\"id\":\"n%d\",\"name\":\"%s\",\"email\":\"me@x.ge\"}", i, named_[i].name); if (str_eq(named_[i].kind, kind)) jw_raw(o, one); }
    jw_end_arr(o);
    return true;
}
static int named_there(const char *kind, const char *name) { int n = 0; for (int i = 0; i < S.n_named; i++) n += str_eq(named_[i].kind, kind) && str_eq(named_[i].name, name); return n; }
// Its own calendar, and one that may only be read. isVisible is said to whoever asks for it by name, and what the second one looks like is not to be changed
static bool looks_call(const char *verb, const Json *args, JW *o) {
    Buf b = {0};
    if (str_eq(verb, "set")) {
        const Json *u = json_get(args, "update");
        for (const Json *x = u ? u->child : NULL; x; x = x->next)
            if (str_eq(x->key, "home")) { if (json_get(x, "isVisible")) S.home_hidden = !json_bool(x, "isVisible", true); S.looks_state++; }
            else { jw_key(o, "notUpdated"); jw_raw(o, "{\"theirs\":{\"type\":\"forbidden\",\"description\":\"You are not allowed to modify this calendar.\"}}"); }
        return true;
    }
    buf_fmt(&b, "\"l%d\"", S.looks_state);
    jw_key(o, "state"); jw_raw(o, b.p);
    b.n = 0;
    if (json_get(args, "properties")) buf_fmt(&b, "[{\"id\":\"home\",\"isVisible\":%s},{\"id\":\"theirs\",\"isVisible\":true}]", S.home_hidden ? "false" : "true");
    else buf_str(&b, "[{\"id\":\"home\",\"name\":\"Home\",\"isDefault\":true},{\"id\":\"theirs\",\"name\":\"Theirs\",\"color\":\"#102030\",\"myRights\":{\"mayReadItems\":true}}]");
    jw_key(o, "list"); jw_raw(o, b.p);
    buf_free(&b);
    return true;
}
static bool photo_kept(Json *card) { // what S.photos makes of a card or a patch. False: it is refused
    bool ok = S.photos != 4;
    for (Json **x = &card->child; *x && S.photos;) {
        bool pictures = str_starts((*x)->key, "media") && (*x)->type == J_OBJ, inside = false;
        Buf b = {0};
        if (pictures) json_write(*x, &b), inside = strstr(b.p, "\"data:") != NULL;
        buf_free(&b);
        if (pictures && ((S.photos == 1 && inside) || S.photos == 3)) ok = false;
        if (pictures && (S.photos == 2 || (S.photos == 5 && inside))) *x = (*x)->next, card->len--; else x = &(*x)->next;
    }
    return ok;
}
static bool objects_call(const char *name, const Json *args, JW *o, Arena *a, const char **answer) {
    const char *slash = strchr(name, '/'), *who = json_str(args, "accountId"), *verb = slash + 1;
    char kind[16];
    snprintf(kind, sizeof kind, "%.*s", (int)(slash - name), name);
    if (S.looks && str_eq(kind, "Calendar")) return looks_call(verb, args, o);
    if (S.has_named || S.n_named) if (str_eq(kind, "Calendar") || str_eq(kind, "Identity")) return named_call(kind, verb, args, o);
    if (!str_eq(kind, "CalendarEvent") && !str_eq(kind, "ContactCard") && !str_eq(kind, "Calendar") && !str_eq(kind, "AddressBook")) return false;
    if (str_eq(kind, "Calendar") || str_eq(kind, "AddressBook")) { jw_kstr(o, "state", "c"); jw_key(o, "list"); jw_raw(o, str_eq(verb, "get") ? "[{\"id\":\"home\",\"name\":\"Home\",\"isDefault\":true}]" : "[]"); return true; }
    if (str_eq(verb, "get")) {
        const Json *ids = json_get(args, "ids");
        char st[12];
        snprintf(st, sizeof st, "o%d", S.n_obj);
        jw_kstr(o, "state", st); jw_key(o, "list"); jw_arr(o);
        for (int i = 0; i < S.n_obj; i++) {
            bool wanted = !S.obj[i].dead && str_eq(S.obj[i].account, who) && str_eq(S.obj[i].kind, kind), in = !ids || ids->type != J_ARR;
            for (const Json *x = in ? NULL : ids->child; x; x = x->next) in |= str_eq(x->str, S.obj[i].id);
            if (wanted && in) { Json *j = json_parse(a, S.obj[i].json, strlen(S.obj[i].json)); Buf b = {0}, all = {0}; json_write(j, &b); buf_fmt(&all, "{\"id\":\"%s\",%s", S.obj[i].id, b.p + 1); jw_raw(o, all.p); buf_free(&b); buf_free(&all); }
        }
        jw_end_arr(o);
        jw_key(o, "notFound"); jw_arr(o);
        for (const Json *x = ids && ids->type == J_ARR ? ids->child : NULL; x; x = x->next) {
            bool there = false;
            for (int i = 0; i < S.n_obj; i++) there |= !S.obj[i].dead && str_eq(S.obj[i].account, who) && str_eq(S.obj[i].kind, kind) && str_eq(S.obj[i].id, x->str);
            if (!there) jw_str(o, x->str);
        }
        jw_end_arr(o);
    } else if (str_eq(verb, "query")) {
        jw_key(o, "ids"); jw_arr(o);
        for (int i = 0; i < S.n_obj; i++) {
            const Json *uid = json_path(args, "filter/uid");
            if (S.obj[i].dead || !str_eq(S.obj[i].account, who) || !str_eq(S.obj[i].kind, kind) || (uid && !strstr(S.obj[i].json, uid->str))) continue;
            jw_str(o, S.obj[i].id);
        }
        jw_end_arr(o); jw_kint(o, "total", 0);
    } else if (str_eq(verb, "set")) {
        const Json *c = json_path(args, "create"), *d = json_get(args, "destroy");
        for (const Json *x = c ? c->child : NULL; x; x = x->next) {
            Json *j = (Json *)x;
            Buf b = {0};
            if (S.files == 2) strip_files(j);
            if (!photo_kept(j)) { jw_key(o, "notCreated"); jw_raw(o, "{\"x\":{\"type\":\"invalidProperties\",\"properties\":[\"media\"],\"description\":\"No pictures here.\"}}"); continue; }
            json_write(j, &b);
            const char *f = strstr(b.p, "\"blobId\":\""); // one of ours?
            bool known = !f;
            for (int i = 0; f && i < S.n_blob; i++) known |= str_eq(S.blob[i].account, who) && !strncmp(f + 10, S.blob[i].id, strlen(S.blob[i].id));
            if (!known || (f && S.files == 1)) { jw_key(o, "notCreated"); jw_raw(o, "{\"x\":{\"type\":\"invalidProperties\",\"properties\":[\"media\"]}}"); buf_free(&b); continue; }
            typeof(S.obj[0]) *n = &S.obj[S.n_obj++];
            snprintf(n->account, 4, "%s", who); snprintf(n->kind, 16, "%s", kind); snprintf(n->id, 12, "o%d", S.n_obj);
            n->json = b.p;
            char made[60];
            snprintf(made, sizeof made, "{\"%s\":{\"id\":\"%s\"}}", x->key, n->id);
            jw_key(o, "created"); jw_raw(o, made);
        }
        const Json *u = json_get(args, "update");
        for (const Json *x = u ? u->child : NULL; x; x = x->next) for (int i = 0; i < S.n_obj; i++) if (str_eq(S.obj[i].account, who) && str_eq(S.obj[i].id, x->key)) {
            Buf b = {0};
            if (!photo_kept((Json *)x)) { buf_fmt(&b, "{\"%s\":{\"type\":\"invalidProperties\",\"properties\":[\"media\"],\"description\":\"No pictures here.\"}}", x->key); jw_key(o, "notUpdated"); jw_raw(o, b.p); buf_free(&b); continue; }
            json_write(jmap_json_patched(a, json_parse(a, S.obj[i].json, strlen(S.obj[i].json)), x), &b);
            free(S.obj[i].json);
            S.obj[i].json = b.p;
        }
        for (const Json *x = d ? d->child : NULL; x; x = x->next) for (int i = 0; i < S.n_obj; i++) if (str_eq(S.obj[i].account, who) && str_eq(S.obj[i].id, x->str)) S.obj[i].dead = true;
    } else { *answer = "error"; jw_kstr(o, "type", "cannotCalculateChanges"); }
    return true;
}
static void run_call(const char *name, const Json *args, const Json *done, const char *cid, JW *w, Arena *arena) {
    char st[20];
    JW o = {0};
    const char *answer = name;
    snprintf(st, sizeof st, "s%d", S.state);
    jw_obj(&o);
    jw_kstr(&o, "accountId", "A");
    S.null_asked += !json_str(args, "accountId");
    const Json *ids = resolve(args, done, "ids", arena);
    if (S.no_rights) { answer = "error"; jw_kstr(&o, "type", "unknownMethod"); jw_kstr(&o, "description", "Method requires a capability which is not present"); }
    else if (S.empties && (str_ends(name, "/get") || str_ends(name, "/query"))) {
        jw_kstr(&o, "state", st); jw_kint(&o, "total", 0);
        for (int i = 0; i < 3; i++) { jw_key(&o, (const char *[]){"list", "ids", "notFound"}[i]); jw_raw(&o, "[]"); }
    }
    else if (S.denies && str_eq(json_str(args, "accountId"), "B") && strchr(S.denies, *name) && !str_starts(name, "Calendar")) { answer = "error"; jw_kstr(&o, "type", S.denies[1] ? "forbidden" : "accountNotSupportedByMethod"); }
    else if (objects_call(name, args, &o, arena, &answer)) {}
    else if (str_eq(json_str(args, "accountId"), "Q") && (str_starts(name, "Email/") || str_starts(name, "Thread/"))) { jw_kstr(&o, "state", "q"); jw_key(&o, "list"); jw_raw(&o, "[]"); jw_key(&o, "ids"); jw_raw(&o, "[]"); jw_kint(&o, "total", 0); jw_kstr(&o, "newState", "q"); jw_key(&o, "created"); jw_raw(&o, "[]"); jw_key(&o, "updated"); jw_raw(&o, "[]"); jw_key(&o, "destroyed"); jw_raw(&o, "[]"); }
    else if (str_eq(name, "Mailbox/get") || str_eq(name, "Mailbox/changes")) {
        if (str_ends(name, "get")) {
            int unread = 0;
            for (int i = 0; i < S.n; i++) unread += !S.mail[i].dead && !S.mail[i].seen;
            jw_kstr(&o, "state", "always the same"); jw_key(&o, "list"); // like Stalwart 0.15 after many changes at once
            char list[600];
            snprintf(list, sizeof list, "[{\"id\":\"inbox\",\"name\":\"Inbox\",\"role\":\"inbox\",\"unreadEmails\":%d},{\"id\":\"b\",\"name\":\"B\",\"role\":null},{\"id\":\"trash\",\"name\":\"T\",\"role\":\"trash\"},{\"id\":\"drafts\",\"name\":\"D\",\"role\":\"drafts\"},{\"id\":\"sent\",\"name\":\"S\",\"role\":\"sent\"}]", unread);
            jw_raw(&o, ids && ids->type == J_ARR && !ids->len ? "[]" : list);
            jw_key(&o, "notFound"); jw_arr(&o);
            for (const Json *x = ids && ids->type == J_ARR ? ids->child : NULL; x; x = x->next) { char named[540]; snprintf(named, sizeof named, "\"id\":\"%s\"", x->str); if (!strstr(list, named)) jw_str(&o, x->str); }
            jw_end_arr(&o);
        } else { jw_kstr(&o, "newState", "always the same"); jw_kbool(&o, "hasMoreChanges", false); jw_key(&o, "created"); jw_raw(&o, "[]"); jw_key(&o, "updated"); jw_raw(&o, "[]"); jw_key(&o, "destroyed"); jw_raw(&o, "[]"); }
    } else if (str_eq(name, "Identity/get")) { jw_kstr(&o, "state", "i"); jw_key(&o, "list"); jw_raw(&o, "[{\"id\":\"I\",\"name\":\"Me\",\"email\":\"me@x.ge\"}]"); }
    else if (str_eq(name, "Email/get") && S.no_look > 0 && json_path(args, "properties/1") && str_eq(json_path(args, "properties/1")->str, "keywords") && S.no_look--) { answer = "error"; jw_kstr(&o, "type", "serverUnavailable"); }
    else if (str_eq(name, "Email/get")) {
        if (ids && ids->len > S.get_most) S.get_most = ids->len;
        const Json *props = json_get(args, "properties");
        bool full = false;
        for (const Json *p = props ? props->child : NULL; p; p = p->next) full |= str_eq(p->str, "threadId") || str_eq(p->str, "messageId");
        jw_kstr(&o, "state", st); jw_key(&o, "list"); jw_arr(&o);
        JW lost = {0};
        jw_arr(&lost);
        for (const Json *i = ids ? ids->child : NULL; i; i = i->next) { SMail *m = find_mail(i->str); if (m) write_mail(&o, m, full); else jw_str(&lost, i->str); }
        jw_end_arr(&o); jw_end_arr(&lost);
        jw_key(&o, "notFound"); jw_raw(&o, lost.b.p);
        buf_free(&lost.b);
        for (const Json *i = ids && S.webmail && json_path(args, "properties/1") && str_eq(json_path(args, "properties/1")->str, "keywords") ? ids->child : NULL; i; i = i->next) { SMail *m = find_mail(i->str); if (m && m->id == S.webmail) m->draft = false, m->changed = ++S.state, S.webmail = 0; }
    } else if (str_eq(name, "Email/query")) {
        int at = (int)json_int(args, "position", 0), most = (int)MIN(json_int(args, "limit", 1000), S.page), total = 0, given = 0;
        bool none = S.short_list > 0 && S.short_list--;
        jw_key(&o, "ids"); jw_arr(&o);
        for (int i = none ? 0 : S.n; i-- > 0;) {
            const char *in = json_str(json_get(args, "filter"), "inMailbox");
            if (S.mail[i].dead || S.mail[i].ghost || !in_second(&S.mail[i], args) || (json_path(args, "filter/hasKeyword") && !S.mail[i].draft) || (str_eq(in, "drafts") && !S.mail[i].draft && !S.mail[i].part) || (str_eq(in, "sent") && S.mail[i].draft)) continue;
            if (total++ >= at && given < most) { char id[20]; snprintf(id, sizeof id, "e%d", S.mail[i].id); jw_str(&o, id); given++; }
        }
        jw_end_arr(&o); jw_kint(&o, "total", total + S.count_more); jw_kint(&o, "position", at);
    } else if (str_eq(name, "Email/changes")) {
        const char *since = json_str(args, "sinceState");
        int from = since ? atoi(since + 1) : 0, most = (int)json_int(args, "maxChanges", 100), upto = MIN(S.state, from + most);
        if (S.forgets || !since) { S.forgets = false; answer = "error"; jw_kstr(&o, "type", "cannotCalculateChanges"); }
        else {
            for (int pass = 0; pass < 3; pass++) {
                jw_key(&o, (const char *[]){"created", "updated", "destroyed"}[pass]); jw_arr(&o);
                for (int i = 0; i < S.n; i++) {
                    const SMail *m = &S.mail[i];
                    if (m->changed <= from || m->changed > upto) continue;
                    int kind = m->dead ? 2 : m->made > from ? 0 : 1;
                    char id[20];
                    snprintf(id, sizeof id, "e%d", m->id);
                    if (kind == pass) jw_str(&o, id);
                }
                jw_end_arr(&o);
            }
            snprintf(st, sizeof st, "s%d", upto);
            jw_kstr(&o, "newState", st); jw_kbool(&o, "hasMoreChanges", upto < S.state);
        }
    } else if (str_eq(name, "Email/import") && S.forget_import && S.forget_import--) { // in the words of Stalwart
        jw_key(&o, "notCreated"); jw_raw(&o, "{\"e\":{\"type\":\"blobNotFound\",\"description\":\"BlobId b1 not found.\"}}");
    } else if (str_eq(name, "Email/import")) { // a finished letter, uploaded just before
        char mid[80] = "none", made[60];
        const char *own = S.finished ? strstr(S.finished, "Message-ID: <") : NULL;
        if (own) snprintf(mid, sizeof mid, "%.*s", (int)strcspn(own + 13, ">"), own + 13);
        SMail *m = new_mail("Sealed", mid);
        const Json *kw = json_path(args, "emails/e/keywords");
        m->draft = json_bool(kw, "$draft", false); m->seen = true;
        for (const Json *k = kw ? kw->child : NULL; k; k = k->next) if (str_starts(k->key, "fosta-part-")) m->part = atoi(k->key + 11);
        snprintf(made, sizeof made, "{\"e\":{\"id\":\"e%d\"}}", m->id);
        jw_key(&o, "created"); jw_raw(&o, made);
    } else if (str_eq(name, "Email/set") && *S.forbid_one == '*') {
        S.sets++;
        answer = "error"; jw_kstr(&o, "type", "accountReadOnly");
    } else if (str_eq(name, "Email/set") && json_str(args, "ifInState") && ((S.faster > 0 && S.faster-- && ++S.state) || !str_eq(json_str(args, "ifInState"), st))) {
        S.mismatches++;
        answer = "error"; jw_kstr(&o, "type", "stateMismatch");
    } else if (str_eq(name, "Email/set") && S.deny_whole && S.no_deleting > 0 && json_path(args, "destroy/0") && !json_get(args, "create")) {
        S.no_deleting--;
        answer = "error"; jw_kstr(&o, "type", "serverUnavailable");
    } else if (str_eq(name, "Email/set")) {
        S.sets++;
        JW bad_ = {0}, made = {0}, no_ = {0};
        jw_obj(&bad_); jw_obj(&made); jw_obj(&no_);
        const Json *u = json_get(args, "update"), *c = json_get(args, "create"), *d = json_get(args, "destroy");
        for (const Json *x = u ? u->child : NULL; x; x = x->next) {
            SMail *m = find_mail(x->key);
            bool moves = false;
            for (const Json *p = x->child; p; p = p->next) moves |= str_starts(p->key, "mailboxIds");
            if (m && S.busy_with > 0) { S.busy_with--; jw_key(&bad_, x->key); jw_raw(&bad_, "{\"type\":\"forbidden\",\"description\":\"Another process modified this message, please try again.\"}"); continue; }
            if (!m || S.forbid || str_eq(S.forbid_one, x->key) || (S.forbid_moves && moves)) { jw_key(&bad_, x->key); jw_obj(&bad_); jw_kstr(&bad_, "type", m ? "forbidden" : "notFound"); jw_end_obj(&bad_); continue; }
            for (const Json *p = x->child; p; p = p->next) {
                bool on = p->type == J_BOOL && p->b;
                if (str_eq(p->key, "keywords/$seen")) m->seen = on;
                if (str_eq(p->key, "keywords/$flagged")) m->flagged = on;
                if (str_eq(p->key, "keywords/$answered")) m->answered = on;
                if (str_eq(p->key, "keywords/$forwarded")) m->forwarded = on;
                if (str_eq(p->key, "keywords/$fosta-tried")) m->tried = on;
                if (str_eq(p->key, "keywords/$draft")) m->draft = on;
                if (str_eq(p->key, "mailboxIds/b")) m->in_b = on;
                if (str_eq(p->key, "mailboxIds")) { m->in_b = json_bool(p, "b", false); m->trash = json_bool(p, "trash", false); }
            }
            m->changed = ++S.state;
        }
        bool fails = d && d->child && S.no_deleting > 0 && S.no_deleting--;
        for (const Json *x = fails && !S.deny_whole ? d->child : NULL; x; x = x->next) { Buf b = {0}; buf_fmt(&b, "{\"%s\":{\"type\":\"serverUnavailable\"}}", x->str); jw_key(&o, "notDestroyed"); jw_raw(&o, b.p); buf_free(&b); if (d->len > 1) break; }
        for (const Json *x = d && !fails ? d->child : NULL; x; x = x->next) { SMail *m = find_mail(x->str); if (m) { m->dead = true; m->changed = ++S.state; if (m->id == S.cut_when_gone) atomic_store(&writes_left, 0), S.cut_when_gone = 0; } }
        for (const Json *x = c ? c->child : NULL; x; x = x->next) {
            Buf all = {0};
            json_write(x, &all);
            const char *file = strstr(all.p, "\"blobId\":\"");
            char from[20] = "", no[200] = "";
            if (file) snprintf(from, sizeof from, "%.*s", (int)strcspn(file + 10, "\""), file + 10);
            const SMail *whose = *from == 'f' ? find_mail((from[0] = 'e', from)) : NULL;
            if (S.files_go && *from == 'e' && (!whose || whose->dead)) snprintf(no, sizeof no, "{\"type\":\"invalidProperties\",\"description\":\"blobId f%s does not exist on this server.\"}", from + 1);
            if (S.no_draft && (str_eq(x->key, "d") || str_eq(x->key, "e"))) snprintf(no, sizeof no, "%s", S.no_draft);
            snprintf(S.whole, sizeof S.whole, "%s", all.p);
            buf_free(&all);
            if (*no) { jw_key(&no_, x->key); jw_raw(&no_, no); continue; }
            SMail *m = new_mail(json_str(x, "subject"), json_at(json_get(x, "messageId"), 0)->str);
            char id[20];
            m->filed = file != NULL;
            snprintf(S.name, sizeof S.name, "%s", m->mid);
            m->seen = true;
            m->draft = json_bool(json_get(x, "keywords"), "$draft", false);
            S.created++;
            snprintf(id, sizeof id, "e%d", m->id);
            jw_key(&made, x->key); jw_obj(&made); jw_kstr(&made, "id", id); jw_end_obj(&made);
        }
        jw_end_obj(&bad_); jw_end_obj(&made); jw_end_obj(&no_);
        jw_key(&o, "notCreated"); jw_raw(&o, no_.b.p);
        buf_free(&no_.b);
        jw_key(&o, "notUpdated"); jw_raw(&o, bad_.b.p); jw_key(&o, "created"); jw_raw(&o, made.b.p);
        buf_free(&bad_.b); buf_free(&made.b);
    } else if (str_eq(name, "EmailSubmission/set")) submission(&o, args);
    else if (str_eq(name, "EmailSubmission/query")) { jw_key(&o, "ids"); jw_arr(&o); const Json *of = json_at(json_path(args, "filter/emailIds"), 0); if (!json_get(args, "filter") && subs_kept()) jw_str(&o, "any"); for (int i = 0; of && i < S.submissions; i++) if (!S.sub_gone[i] && str_eq(S.sub[i].email, of->str)) { char x[16]; snprintf(x, sizeof x, "s%d", i); jw_str(&o, x); } jw_end_arr(&o); }
    else if (str_eq(name, "EmailSubmission/get")) { // on its way, though the next server wants us to wait: that is no refusal
        jw_kstr(&o, "state", "x"); jw_key(&o, "list");
        const Json *one = ids && ids->type == J_ARR ? json_at(ids, 0) : NULL;
        int i = one ? atoi(one->str + 1) : -1;
        Buf b = {0};
        for (const Json *x = json_get(args, "properties") && ids && ids->len && json_get(args, "properties")->len == 2 ? ids->child : NULL; x; x = x->next) { // only what became of them
            int k = atoi(x->str + 1);
            if (k < S.submissions && !S.sub_gone[k]) buf_fmt(&b, "%s{\"id\":\"%s\",\"undoStatus\":\"%s\"}", b.n ? "," : "[", x->str, S.sub_pending && k >= S.sub_pending ? "pending" : "final");
        }
        if (b.n) buf_ch(&b, ']');
        else if (one && i < S.submissions && !S.sub_gone[i]) buf_fmt(&b, "[{\"id\":\"s%d\",\"undoStatus\":\"final\",\"deliveryStatus\":{%s}}]", i, S.sub[i].status);
        jw_raw(&o, b.p ? b.p : "[]");
        buf_free(&b);
    }
    else if (str_eq(name, "Mailbox/set")) { S.boxes_made++; answer = "error"; jw_kstr(&o, "type", "accountReadOnly"); } // known, and refused: "unknown" would mean that we have no right to the mail at all
    else { answer = "error"; jw_kstr(&o, "type", "unknownMethod"); }
    jw_end_obj(&o);
    jw_arr(w); jw_str(w, answer); jw_raw(w, o.b.p); jw_str(w, cid); jw_end_arr(w);
    buf_free(&o.b);
}
static bool give(HttpRes *r, int status, const char *body) { r->status = status; buf_str(&r->body, body); return true; }
static char *form_get(const HttpReq *q, const char *key) { // of a posted form
    static char out[5][300];
    static int turn;
    char *to = out[turn = (turn + 1) % 5];
    *to = 0;
    size_t n = strlen(key);
    for (const char *s = q->body, *end = s + q->body_n; s < end;) {
        size_t k = 0;
        while (s + k < end && s[k] != '&') k++;
        if (k > n && !strncmp(s, key, n) && s[n] == '=') { Buf b = {0}; url_decode(&b, s + n + 1, k - n - 1); snprintf(to, 300, "%s", b.p ? b.p : ""); buf_free(&b); }
        s += k + 1;
    }
    return to;
}
static bool token(HttpRes *r) { // a new pair
    char t[300];
    S.access++;
    if (S.rotates || !S.refresh) S.refresh++;
    snprintf(t, sizeof t, "{\"access_token\":\"at%d\",\"token_type\":\"Bearer\",\"expires_in\":3600,\"refresh_token\":\"rt%d\"}", S.access, S.refresh);
    return give(r, 200, t);
}
static bool oauth_server(const HttpReq *q, HttpRes *r) {
    if (!S.oauth) return false;
    for (const char *const *h = q->headers; h && *h; h++) if (str_starts(*h, "Authorization") && strstr(q->url, "/oauth/")) S.leaked = true;
    if (str_eq(q->url, "https://api.x.ge/.well-known/oauth-authorization-server")) {
        Buf b = {0};
        buf_fmt(&b, "{\"issuer\":\"https://%s\",\"authorization_endpoint\":\"https://api.x.ge/oauth/authorize?tenant=1\",\"token_endpoint\":\"/oauth/token\",\"registration_endpoint\":\"https://api.x.ge/oauth/register\","
                    "\"device_authorization_endpoint\":\"https://api.x.ge/oauth/device\",\"scopes_supported\":[\"openid\",\"offline_access\",\"urn:ietf:params:jmap:mail\"]%s}",
                S.other_issuer ? "evil.test" : "api.x.ge", S.no_pkce ? "" : ",\"code_challenge_methods_supported\":[\"plain\",\"S256\"]");
        give(r, 200, b.p);
        buf_free(&b);
        return true;
    }
    if (strstr(q->url, "/.well-known/o")) return give(r, 404, "no");
    if (str_eq(q->url, "https://api.x.ge/oauth/register")) { S.registered++; snprintf(S.asked_for, sizeof S.asked_for, "%.*s", (int)MIN(q->body_n, sizeof S.asked_for - 1), (const char *)q->body); return give(r, 201, "{\"client_id\":\"client 7&\"}"); }
    if (str_eq(q->url, "https://api.x.ge/oauth/device"))
        return give(r, 200, "{\"device_code\":\"dc\",\"user_code\":\"WDJB-MJHT\",\"verification_uri\":\"https://api.x.ge/device\",\"verification_uri_complete\":\"https://api.x.ge/device?c=WDJB-MJHT\",\"interval\":1,\"expires_in\":60}");
    if (!strstr(q->url, "/oauth/token")) return false;
    const char *type = form_get(q, "grant_type");
    if (!str_eq(form_get(q, "client_id"), "client 7&")) return give(r, 400, "{\"error\":\"invalid_client\"}");
    if (str_eq(type, "authorization_code")) {
        u8 h[32];
        Buf c = {0};
        const char *v = form_get(q, "code_verifier");
        sha256(v, strlen(v), h);
        base64_encode(h, 32, true, &c);
        while (c.n && c.p[c.n - 1] == '=') c.p[--c.n] = 0;
        bool ok = strlen(v) >= 43 && str_eq(c.p, S.challenge) && *S.code && str_eq(form_get(q, "code"), S.code) && str_starts(form_get(q, "redirect_uri"), "http://127.0.0.1:");
        buf_free(&c);
        *S.code = 0; // good for once
        return ok ? token(r) : give(r, 400, "{\"error\":\"invalid_grant\",\"error_description\":\"The code is not right.\"}");
    }
    if (str_eq(type, "refresh_token")) {
        int n = atoi(form_get(q, "refresh_token") + 2);
        S.refreshes++;
        if (n != S.refresh) { S.reused++; S.revoked = true; }
        return S.revoked ? give(r, 400, "{\"error\":\"invalid_grant\"}") : token(r);
    }
    if (S.polls++ == 0) return give(r, 400, "{\"error\":\"authorization_pending\"}");
    return token(r);
}
static atomic_int new_host; // so many requests came to new.x.ge: the same made-up server under another host
bool http_do(HttpClient *c, const HttpReq *q, HttpRes *r) {
    *r = (HttpRes){0};
    HttpReq other = *q;
    char there[600];
    if (strstr(q->url, "new.x.ge")) {
        snprintf(there, sizeof there, "%s", q->url);
        memcpy(strstr(there, "new.x.ge"), "api", 3);
        other.url = there;
        q = &other;
        atomic_fetch_add(&new_host, 1);
    }
    if (atomic_load(&S.slow) && q->body && memmem(q->body, q->body_n, "\"create\":{\"d\"", 13)) usleep((useconds_t)atomic_load(&S.slow) * 1000);
    if (atomic_load(&S.slow_gone) && q->body && memmem(q->body, q->body_n, "\"destroy\":[", 11)) usleep((useconds_t)atomic_load(&S.slow_gone) * 1000);
    if (atomic_load(&S.slow_letter) && q->body && memmem(q->body, q->body_n, "\"create\":{\"e\"", 13)) usleep((useconds_t)atomic_load(&S.slow_letter) * 1000);
    if (strstr(q->url, "/download/")) for (int i = 0; i < S.slow_down; i += 5) usleep(5000);
    if (strstr(q->url, "/upload/")) for (int i = 0; i < S.slow_file; i += 5) { usleep(5000); if (q->progress && !q->progress((size_t)i, 1000, q->user)) { snprintf(r->err, ERR_TEXT, "Cancelled."); return false; } }
    if (atomic_exchange(&c->stop, false)) { snprintf(r->err, 768, "Cancelled."); return false; }
    if (str_ends(q->url, "/session")) { // a line that gets worse and worse
        int ms = LOCKED(S.session_ms ? (S.session_ms += 120) : 0);
        usleep((useconds_t)ms * 1000);
    }
    if (q->on_data && LOCKED(S.no_stream)) { snprintf(r->err, 768, "Nobody there."); return false; }
    if (q->on_data) { // the event stream: silent, until it is aborted or has something to say
        LOCKED(S.streams++);
        atomic_store(&c->nights, atomic_load(&nights));
        atomic_store(&c->streaming, true);
        while (!atomic_exchange(&c->stop, false) && !LOCKED(S.no_stream)) {
            char say[200] = "";
            pthread_mutex_lock(&S.mu);
            if (S.event) { snprintf(say, sizeof say, "event: state\r\ndata: {\"@type\":\"StateChange\",\"changed\":{\"%s\":{\"Email\":\"s%d\"}}}\r\n\r\n", S.event, S.state); S.event = NULL; }
            pthread_mutex_unlock(&S.mu);
            if (*say && (!q->on_data(say, 20, q->user) || !q->on_data(say + 20, strlen(say) - 20, q->user))) return true; // in two pieces
            usleep(2000);
        }
        atomic_store(&c->streaming, false);
        snprintf(r->err, 768, "Cancelled.");
        return false;
    }
    pthread_mutex_lock(&S.mu);
    S.open_words += q->body && memmem(q->body, q->body_n, "SECRET-WORDS", 12) != NULL;
    S.requests++;
    if (oauth_server(q, r)) { pthread_mutex_unlock(&S.mu); return true; }
    bool lost = false, ok = true;
    const char *auth = NULL;
    for (const char *const *h = q->headers; *h; h++) if (str_starts(*h, "Authorization: ")) auth = *h + 15;
    if (auth && S.foreign && !S.agreed) S.leaked = true;
    if (auth && strstr(q->url, "evil")) S.leaked = true;
    if (dead()) { snprintf(r->err, 768, "Nobody there."); r->unsent = true; ok = false; }
    else if (S.down_at_sending && q->body && strstr(q->body, "EmailSubmission/set")) { S.down_at_sending--; snprintf(r->err, 768, "Nobody there."); r->unsent = true; ok = false; }
    else if (S.cut_at && !S.cut_answer && !--S.cut_at) { snprintf(r->err, 768, "Nobody there."); r->unsent = true; ok = false; }
    else if (S.no_files_named && q->body && strstr(q->body, "\"attachments\"") && !strstr(q->body, "Email/set") && !strstr(q->body, "threadId") && !strstr(q->body, "bodyValues")) { S.no_files_named--; snprintf(r->err, 768, "The line is gone."); ok = false; }
    else if (S.stumble) { S.stumble = false; snprintf(r->err, 768, "The line is gone."); r->unsent = true; ok = false; }
    else if (S.down) { S.down--; snprintf(r->err, 768, "Nobody there."); r->unsent = true; ok = false; }
    else if (S.busy) { S.busy--; buf_add(&r->headers, "Retry-After: 0", 15); give(r, 503, "{}"); }
    else if (str_eq(q->url, "https://mail.x.ge:443/.well-known/jmap")) { buf_add(&r->headers, "Location: https://api.x.ge/session", 35); give(r, 302, ""); }
    else if (str_eq(q->url, "https://api.x.ge/session")) {
        S.sessions++;
        if (!auth && S.foreign) give(r, 200, "{\"capabilities\":{\"urn:ietf:params:jmap:core\":{}},\"accounts\":{},\"apiUrl\":\"/api\"}"); // as Stalwart does
        else if (S.deny || !signed_in(auth)) give(r, 401, "{}"); // me:pw, and not me@x.ge:pw
        else if (S.objects) {
            static const char *const URN_[] = {"core", "mail", "submission", "calendars", "contacts"};
            Buf b = {0};
            buf_str(&b, "{\"capabilities\":{");
            for (int i = 0; i < 5; i++) buf_fmt(&b, "%s\"urn:ietf:params:jmap:%s\":{}", i ? "," : "", URN_[i]);
            buf_fmt(&b, "},\"accounts\":{\"%s\":{\"isPersonal\":true,\"accountCapabilities\":{}}},\"primaryAccounts\":{", who_asks);
            for (int i = 0; i < 5; i++) buf_fmt(&b, "%s\"urn:ietf:params:jmap:%s\":\"%s\"", i ? "," : "", URN_[i], who_asks);
            buf_str(&b, "},\"apiUrl\":\"http://localhost:8080/api\",\"uploadUrl\":\"/upload/{accountId}\",\"downloadUrl\":\"/download/{accountId}/{blobId}\",\"state\":\"q\"}");
            give(r, 200, b.p);
            buf_free(&b);
        } else {
            Buf b = {0};
            buf_fmt(&b, "{\"capabilities\":{\"urn:ietf:params:jmap:core\":{\"maxCallsInRequest\":%d,\"maxObjectsInGet\":%d,\"maxObjectsInSet\":%d},\"urn:ietf:params:jmap:mail\":{},"
                        "%s\"urn:ietf:params:jmap:submission\":{}},\"accounts\":{\"A\":{\"isPersonal\":true,\"accountCapabilities\":{}}%s},\"primaryAccounts\":{\"urn:ietf:params:jmap:core\":\"A\","
                        "\"urn:ietf:params:jmap:mail\":\"A\",%s\"urn:ietf:params:jmap:submission\":\"A\"},\"apiUrl\":\"%s/api\",\"eventSourceUrl\":%s,%s\"state\":\"q\"}",
                    S.max_calls, S.max_get, S.max_get, S.has_named || S.looks ? "\"urn:ietf:params:jmap:calendars\":{}," : "", S.denies ? ",\"B\":{\"name\":\"team\",\"isPersonal\":false,\"accountCapabilities\":{\"urn:ietf:params:jmap:mail\":{},\"urn:ietf:params:jmap:calendars\":{},\"urn:ietf:params:jmap:contacts\":{}}}" : S.shares && !(S.gap && S.gap--) ? ",\"B\":{\"name\":\"team\",\"isPersonal\":false,\"isReadOnly\":true,\"accountCapabilities\":{\"urn:ietf:params:jmap:mail\":{}}}" : "", S.has_named || S.looks ? "\"urn:ietf:params:jmap:calendars\":\"A\"," : "", S.moved ? S.moved : "http://localhost:8080", S.no_events ? "null,\"uploadUrl\":\"/upload/{accountId}\"" : "\"/events\",\"uploadUrl\":\"/upload/{accountId}\"", S.slow_down ? "\"downloadUrl\":\"/download/{accountId}/{blobId}\"," : "");
            char *sender = S.no_sender ? strstr(b.p, "submission\":\"A\"") : NULL;
            if (sender) *sender = 'x';
            if (S.no_mail > 0 && S.no_mail--) { char *at = strstr(b.p, "\"urn:ietf:params:jmap:mail\":\"A\","); if (at) memset(at, ' ', strlen("\"urn:ietf:params:jmap:mail\":\"A\",")); } // it names no account for mail just now
            give(r, 200, b.p);
            buf_free(&b);
        }
    } else if (S.oauth && str_eq(q->url, "https://api.x.ge:443/api") && !signed_in(auth)) give(r, 401, "{}");
    else if (str_eq(q->url, "https://api.x.ge:443/api")) { // the wrong host of the session, put right
        Arena a = {0};
        const Json *j = json_parse(&a, q->body, q->body_n), *calls = json_get(j, "methodCalls"), *done = NULL;
        JW w = {0};
        free(S.last);
        S.last = xstrndup(q->body, q->body_n);
        CHECK(calls && calls->len <= S.max_calls);
        S.calls_most = MAX(S.calls_most, calls ? calls->len : 0);
        jw_arr(&w);
        for (const Json *x = calls->child; x; x = x->next) {
            Buf so_far = {0};
            buf_str(&so_far, w.b.p); buf_ch(&so_far, ']');
            done = json_parse(&a, so_far.p, so_far.n);
            buf_free(&so_far);
            run_call(json_at(x, 0)->str, json_at(x, 1), done, json_at(x, 2)->str, &w, &a);
        }
        jw_end_arr(&w);
        if (S.lose_object && strstr(q->body, "\"create\":{\"x\"")) { S.lose_object = false; lost = true; }
        if (strstr(q->body, "Email/import") && ++S.imports == S.lose_import_at) lost = true;
        S.stumble = S.stumbles && (strstr(q->body, "Email/import") || strstr(q->body, "\"envelope\""));
        if (strstr(q->body, "EmailSubmission/set") && S.sendings && (S.sendings == S.lose_at || S.sendings == S.no_record_at)) lost = true;
        if (S.lose_import && strstr(q->body, "Email/import")) { S.lose_import = false; lost = true; }
        if (S.lose_draft && strstr(q->body, "\"create\":{\"d\"")) { S.lose_draft = false; lost = true; }
        if (S.lose_letter && strstr(q->body, "\"create\":{\"e\"")) { S.lose_letter = false; lost = true; }
        if (S.cut_at && S.cut_answer && !--S.cut_at) lost = true;
        if (S.lose_answer && strstr(q->body, "EmailSubmission/set") && strstr(q->body, "envelope")) { S.lose_answer = false; lost = true; }
        else if (!lost) { Buf b = {0}; buf_fmt(&b, "{\"methodResponses\":%s,\"sessionState\":\"q\"}", w.b.p); give(r, 200, b.p); buf_free(&b); }
        buf_free(&w.b);
        arena_free(&a);
    } else if (S.objects && strstr(q->url, "/upload/")) {
        const char *of = strstr(q->url, "/upload/") + 8;
        char answer[60];
        int n = 1;
        signed_in(auth);
        for (int i = 0; i < S.n_blob; i++) n += str_eq(S.blob[i].account, of);
        if (!str_eq(of, who_asks)) give(r, 403, "{}");
        else {
            typeof(S.blob[0]) *b = &S.blob[S.n_blob++];
            snprintf(b->account, 4, "%s", of); snprintf(b->id, 12, "b%d", n);
            b->p = xmalloc(q->body_n + 1); memcpy(b->p, q->body, q->body_n); b->n = q->body_n;
            snprintf(answer, sizeof answer, "{\"blobId\":\"%s\"}", b->id);
            give(r, 201, answer);
        }
    } else if (S.objects && strstr(q->url, "/download/")) {
        const char *of = strstr(q->url, "/download/") + 10;
        bool found = false;
        signed_in(auth);
        if (S.no_files_there && *of == 'A') give(r, 500, "{}"), found = true;
        for (int i = 0; i < S.n_blob && !found; i++) if (!strncmp(of, who_asks, 1) && str_eq(S.blob[i].account, who_asks) && str_eq(S.blob[i].id, of + 2)) { r->status = 200; buf_add(&r->body, S.blob[i].p, S.blob[i].n); found = true; }
        if (!found) give(r, 404, "{}");
    } else if (str_ends(q->url, "/upload/A") && S.quota) { S.quota--; give(r, 403, "{\"type\":\"about:blank\",\"status\":403,\"title\":\"Forbidden\",\"detail\":\"You have exceeded the blob upload quota of 50000000 bytes.\"}"); }
    else if (str_ends(q->url, "/upload/A") && q->body_n > 40) { free(S.finished); S.finished = xstrndup(q->body, q->body_n); give(r, 201, "{\"blobId\":\"up2\"}"); }
    else if (str_ends(q->url, "/upload/A")) { S.uploads += q->body_n == 5 && !memcmp(q->body, "paper", 5); give(r, 201, "{\"blobId\":\"up1\"}"); }
    else give(r, 404, "no");
    pthread_mutex_unlock(&S.mu);
    if (lost) { snprintf(r->err, 768, "The connection was lost."); return false; }
    return ok;
}

// ── The tests ───────────────────────────────────────────────────
static int id;
static void wait_ms(int ms);
static bool settled(void) { const Account *a = account_get(id); return a && a->state == ACC_OK && a->sync >= 1 && engine_pending() == 0; }
static int all_quiet(void) { // the number of requests, once nobody has asked for anything for a moment
    int n = LOCKED(S.requests);
    for (double still = now_s() + 0.4, end = now_s() + STEADY; now_s() < still && now_s() < end; loop_step(0.02)) if (LOCKED(S.requests) != n) { n = LOCKED(S.requests); still = now_s() + 0.4; }
    return n;
}
static Op *on_mail(OpType t, const char *jid) { Op *o = op_new(t, id); op_id(o, &o->jids, &o->n, id, jid); return o; }

static void setting_up(void) {
    static SetupState st;
    engine_probe("me@x.ge", "", "", "pw", false, &st); // by SRV, over a redirect to another host, with the short name
    WAIT(st.done, 5);
    CHECK(st.ok && str_eq(st.url, "https://api.x.ge/session"));
    engine_probe("me@x.ge", "", "", "no", false, &st);
    WAIT(st.done, 5);
    CHECK(!st.ok && st.step == 2);
    S.foreign = true; // SRV leads somewhere else: asked about, and nothing sent there
    int before = LOCKED(S.sessions);
    engine_probe("me@y.ge", "", "", "pw", false, &st);
    WAIT(st.done, 5);
    CHECK(!st.ok && st.needs_ok && str_eq(st.host, "api.x.ge") && !LOCKED(S.leaked));
    account_accept_host("me@y.ge", "api.x.ge");
    LOCKED(S.agreed = true);
    engine_probe("me@y.ge", "", "", "pw", false, &st);
    WAIT(st.done, 5);
    CHECK(st.ok && !st.needs_ok && LOCKED(S.sessions) > before);
    engine_probe("me@other.example", "", "", "pw", false, &st);
    WAIT(st.done, 5);
    CHECK(!st.ok && str_ifind(st.text, "other.example"));
}
static void first_sync(void) {
    pthread_mutex_lock(&S.mu);
    for (int i = 0; i < MAX_MAIL; i++) { char s[40]; snprintf(s, sizeof s, "Mail %d", i + 1); new_mail(s, s); }
    S.page = 70; // a server that gives less than was asked for
    pthread_mutex_unlock(&S.mu);
    S.foreign = false;
    id = engine_add_account("me@x.ge", "Me", "https://api.x.ge/session", "", "pw", false);
    WAIT(settled(), 10);
    CHECK(email_count(id) == MAX_MAIL && LOCKED(S.get_most) <= 100 && LOCKED(S.calls_most) <= 4);
    const Email *e = by_subject(id, "Mail 7");
    CHECK(e && e->size == 1007 && e->date == 1700000000 + 420 && str_eq(e->message_id, "Mail 7") && in_box(e, ROLE_INBOX) && account_get(id)->identities.n == 1);
}
static void changes(void) {
    pthread_mutex_lock(&S.mu);
    for (int i = 0; i < 350; i++) { S.mail[i].seen = true; S.mail[i].changed = ++S.state; } // more than one page of them
    S.mail[400].dead = true; S.mail[400].changed = ++S.state;
    new_mail("Fresh", "fresh")->seen = true;
    pthread_mutex_unlock(&S.mu);
    engine_sync();
    WAIT(by_subject(id, "Fresh") && by_subject(id, "Mail 350")->flags & F_SEEN && !by_subject(id, "Mail 401"), 5);
    WAIT(box_role(id, ROLE_INBOX)->unread == MAX_MAIL - 351, 5); // though the server gives mailboxes no new state
    // The server has forgotten the state: everything is compared, nothing fetched again that is here
    pthread_mutex_lock(&S.mu);
    S.forgets = true;
    S.mail[500].dead = true; S.mail[500].changed = ++S.state;
    S.mail[501].flagged = true; S.mail[501].changed = ++S.state;
    new_mail("Later", "later");
    pthread_mutex_unlock(&S.mu);
    engine_sync();
    WAIT(by_subject(id, "Later") && !by_subject(id, "Mail 501") && by_subject(id, "Mail 502")->flags & F_STAR && settled(), 5);
    CHECK(email_count(id) == MAX_MAIL);
}
static void trouble(void) {
    pthread_mutex_lock(&S.mu);
    S.busy = 2; S.down = 1;
    pthread_mutex_unlock(&S.mu);
    Op *o = on_mail(OP_KEYWORDS, by_subject(id, "Mail 600")->jid);
    op_word(o, &o->add, &o->n_add, "$flagged");
    engine_push(o);
    WAIT(LOCKED(S.mail[599].flagged), 15); // three failures later
    WAIT(settled(), 15);
    // Refused for good: told once, and the letter shows what the server says
    LOCKED(S.forbid = true);
    o = on_mail(OP_KEYWORDS, by_subject(id, "Mail 601")->jid);
    op_word(o, &o->add, &o->n_add, "$flagged");
    by_subject(id, "Mail 601")->flags |= F_STAR; // as the model does, at once
    engine_push(o);
    WAIT(M.failed == 1 && !(by_subject(id, "Mail 601")->flags & F_STAR), 5);
    CHECK(str_ifind(M.why, "does not allow"));
    LOCKED(S.forbid = false);
    // A trouble of the connection takes the place of that, and gives it back when it is over
    LOCKED(S.down = 3);
    engine_sync();
    WAIT(account_get(id)->error && !str_ifind(account_get(id)->error, "does not allow"), 5);
    WAIT(settled() && account_get(id)->error && str_ifind(account_get(id)->error, "does not allow"), 20);
    // An archive that the server does not make: refused as a whole before the letter is asked about, and it is shown where it lies all the same
    Email *e = by_subject(id, "Mail 602");
    o = on_mail(OP_BOXES, e->jid);
    op_id(o, &o->add, &o->n_add, id, "#archive");
    op_id(o, &o->remove, &o->n_remove, id, "inbox");
    e->boxes.n = 0;
    engine_push(o);
    WAIT(M.failed == 2 && by_subject(id, "Mail 602")->boxes.n == 1, 5);
    // Something that no longer exists is no error
    o = on_mail(OP_DESTROY, "e401");
    op_id(o, &o->remove, &o->n_remove, id, "inbox");
    engine_push(o);
    o = on_mail(OP_KEYWORDS, "e501");
    op_word(o, &o->add, &o->n_add, "$seen");
    engine_push(o);
    WAIT(settled(), 5);
    CHECK(M.failed == 2);
}
// ── A quotation that could not be cleaned (400) ─────────────────
static atomic_int late_box, asked_box;
bool html_sanitize(const char *html, size_t n, Buf *out) { // stands for the box
    asked_box++;
    if (late_box > 0) { late_box--; return false; }
    buf_str(out, "<p>CLEAN ");
    for (size_t i = 0; i < n; i++) if (html[i] != '<' && html[i] != '>') buf_ch(out, html[i]); // a sign of what it was given
    buf_str(out, "</p>");
    return true;
}
static void packed_quote(void) {
    extern atomic_int jmap_pause;
    int pause = atomic_exchange(&jmap_pause, 1), temp = 7300;
    for (int way = 0; way < 4; way++) { // the box is there; it comes back; it never does; the program is started again meanwhile
        M.sent_ok = M.sent_bad = 0; asked_box = 0;
        late_box = (const int[]){0, 2, 1000, 1000}[way];
        Draft *d = xcalloc(1, sizeof *d);
        char subject[30];
        snprintf(subject, sizeof subject, "Packed %d", way);
        d->id = temp; d->account = id; d->subject = xstrdup(subject); d->text = xstrdup("mine\n\n> theirs");
        Buf h = {0};
        buf_str(&h, "<div>mine</div><div class=\"fosta-quote\"><p>Ana wrote:</p><blockquote>");
        raw_pack("<b>theirs & \"more\"</b></div></blockquote>", &h);
        buf_str(&h, "</blockquote></div>");
        d->html = h.p;
        vec_push(&d->to, ((Addr){NULL, xstrdup("you@x.ge")}));
        int given = LOCKED((int)strlen(S.given)), made = LOCKED(S.created);
        Op *o = op_new(OP_SEND, id);
        o->draft = d; o->temp = ++temp;
        engine_push(o);
        if (way == 3) {
            WAIT(asked_box > 0, 10);
            engine_stop(); model_clear(); loop_step(0);
            CHECK(LOCKED(S.created) == made);
            late_box = 0;
            engine_start();
        }
        WAIT(M.sent_ok + M.sent_bad == 1 && engine_pending() == 0, 30);
        CHECK(way == 2 ? M.sent_bad == 1 && !in_doubt && strstr(M.why, "could not be read") : M.sent_ok == 1);
        CHECK(way == 2 ? LOCKED(S.created) == made : LOCKED(S.created) == made + 1);
        pthread_mutex_lock(&S.mu);
        const char *g = S.given + given;
        CHECK(!strstr(S.whole, "fosta-raw") && (way == 2 ? !strstr(g, subject) && !strstr(S.whole, subject) : strstr(g, subject) && strstr(S.whole, subject) && strstr(S.whole, "CLEAN btheirs & ") && strstr(S.whole, "/b/div/blockquote")));
        pthread_mutex_unlock(&S.mu);
        in_doubt = 0;
    }
    late_box = 0;
    jmap_pause = pause;
}
static void spam(const char *a, const char *b, const char *where, bool grouped, int which) { // as the model does it: the mailbox, and a keyword. which: 1 the first half, 2 the second, 3 both
    static u32 group = 7000;
    group += which & 1;
    Op *x = on_mail(OP_BOXES, a), *k = on_mail(OP_KEYWORDS, a);
    if (b) op_id(x, &x->jids, &x->n, id, b), op_id(k, &k->jids, &k->n, id, b);
    op_id(x, &x->add, &x->n_add, id, where);
    op_id(x, &x->remove, &x->n_remove, id, "inbox");
    op_word(k, &k->add, &k->n_add, "$flagged");
    if (grouped) x->group = k->group = group;
    if (which & 1) engine_push(x); else op_free(x);
    if (which & 2) engine_push(k); else op_free(k);
}
static void both_or_neither(void) { // a gesture that is a mailbox and a keyword: refused, it leaves nothing of itself on the letter (382)
    WAIT(settled(), 15);
    #define L(n) S.mail[(n) - 1]
    #define IS_AT(n, star, b) ((LOCKED(L(n).flagged) == (star) && LOCKED(L(n).in_b) == (b)) || (printf("    e%d: star %d, in b %d, %d refused\n", n, LOCKED(L(n).flagged), LOCKED(L(n).in_b), M.failed), false))
    pthread_mutex_lock(&S.mu);
    for (int i = 610; i < 620; i++) L(i).flagged = L(i).in_b = L(i).dead = false, L(i).changed = ++S.state;
    pthread_mutex_unlock(&S.mu);
    engine_sync();
    WAIT(settled(), 10);
    wait_ms(200);
    M.failed = 0;
    spam("e610", NULL, "#junk", true, 3); // a mailbox that is not there, and is not made
    WAIT(M.failed, 10); WAIT(settled(), 10); wait_ms(100);
    CHECK(M.failed == 1 && IS_AT(610, false, false));
    LOCKED(S.forbid_moves = true);
    spam("e611", NULL, "b", true, 3); // the server does not let it go there
    WAIT(M.failed == 2, 10); WAIT(settled(), 10); wait_ms(100);
    CHECK(M.failed == 2 && IS_AT(611, false, false));
    spam("e612", NULL, "b", true, 1); // the second half comes when the first has been refused already
    WAIT(M.failed == 3, 10);
    spam("e612", NULL, "b", true, 2);
    WAIT(settled(), 10); wait_ms(100);
    CHECK(M.failed == 3 && IS_AT(612, false, false));
    LOCKED(S.forbid_moves = false);
    LOCKED(snprintf(S.forbid_one, sizeof S.forbid_one, "e614")); // one of two letters
    spam("e614", "e615", "b", true, 3);
    WAIT(M.failed == 4, 10); WAIT(settled(), 10); wait_ms(100);
    CHECK(M.failed == 4 && IS_AT(614, false, false) && IS_AT(615, true, true));
    LOCKED(*S.forbid_one = 0);
    spam("e616", "e617", "b", true, 3);
    WAIT(settled() && LOCKED(L(617).flagged), 10);
    CHECK(M.failed == 4 && IS_AT(616, true, true) && IS_AT(617, true, true));
    Op *o = on_mail(OP_KEYWORDS, "e610"); // what stands alone goes as before, also on a letter that was refused something
    op_word(o, &o->add, &o->n_add, "$flagged");
    engine_push(o);
    WAIT(settled() && LOCKED(L(610).flagged), 10);
    // The numbers of a mailbox go back with the letter, though the server has none to tell that are new (383)
    Mailbox *in = box_by_id(model_box_id(id, "inbox"));
    int total = in->total, unread = in->unread;
    in->total--; in->unread--; // as the model does, at once
    LOCKED(S.forbid_moves = true);
    spam("e618", NULL, "b", false, 1);
    WAIT(M.failed == 5 && in->total == total && in->unread == unread, 10);
    in->total--;
    spam("e618", NULL, "#junk", false, 1);
    WAIT(M.failed == 6 && in->total == total, 10);
    for (int i = 0; i < 40; i++) { // also when the second half comes a moment later, while the numbers are being asked for
        in->total--; in->unread--;
        int failed = M.failed;
        spam("e618", NULL, i % 2 ? "b" : "#junk", true, 1);
        for (double end = now_s() + i % 8 * 0.0004; now_s() < end;) {}
        spam("e618", NULL, i % 2 ? "b" : "#junk", true, 2);
        WAIT(M.failed == failed + 1 && settled(), 10);
        if (!COMES(in->total == total && in->unread == unread)) { bad++; printf("    after %d times the numbers stayed wrong\n", i); break; }
    }
    LOCKED(S.forbid_moves = false);
    WAIT(settled(), 10);
    M.failed = 0;
}
static void send_once(void) { // carried out, but the answer never came: asked, not sent again
    extern atomic_int jmap_settle;
    jmap_settle = 60;
    LOCKED(S.lose_answer = true);
    Draft *d = xcalloc(1, sizeof *d);
    d->id = 1; d->account = id;
    d->subject = xstrdup("Once"); d->text = xstrdup("x"); d->plain = true;
    vec_push(&d->to, ((Addr){NULL, xstrdup("you@x.ge")}));
    Op *o = op_new(OP_SEND, id);
    o->draft = d; o->temp = 9;
    engine_push(o);
    double t = now_s();
    WAIT(M.sent_ok == 1, 40);
    CHECK(now_s() - t < 40); // the server has it, and is asked at once, and not when all has settled
    jmap_settle = 3;
    CHECK(LOCKED(S.submissions) == 1 && M.last_sent == 9 && M.sent_bad == 0);
    // The server delivers it, keeps no record, and calls it a draft still, as Stalwart does when the connection breaks at the
    // wrong moment. In the same run, and after a sudden end: never a second time, and the person is told
    for (int run = 0; run < 2; run++) {
        char subject[20];
        snprintf(subject, sizeof subject, "Unrecorded %d", run);
        M.sent_ok = M.sent_bad = 0;
        LOCKED(S.lose_answer = S.no_record = true);
        d = xcalloc(1, sizeof *d);
        d->id = 2 + run; d->account = id;
        d->subject = xstrdup(subject); d->text = xstrdup("x"); d->plain = true;
        vec_push(&d->to, ((Addr){NULL, xstrdup("you@x.ge")}));
        o = op_new(OP_SEND, id);
        o->draft = d; o->temp = 10 + run;
        engine_push(o);
        WAIT(!LOCKED(S.lose_answer), 5);
        outgoing.n = 0;
        if (run) { engine_stop(); model_clear(); loop_step(0); engine_start(); }
        WAIT(M.sent_bad == 1, 20);
        CHECK(outgoing.n == run && (!run || (outgoing.temp == 11 && str_eq(outgoing.subject, subject)))); // the outbox has it before it is told
        for (double end = now_s() + 4; now_s() < end;) loop_step(0.02);
        pthread_mutex_lock(&S.mu);
        int times = 0, left = 0;
        for (const char *g = S.given; (g = strstr(g, subject)); g++) times++;
        for (int i = 0; i < S.n; i++) left += !S.mail[i].dead && str_eq(S.mail[i].subject, subject);
        pthread_mutex_unlock(&S.mu);
        CHECK(times == 1 && !left && M.sent_ok == 0 && M.last_sent == 10 + run && strstr(M.why, "cannot tell whether it arrived") && in_doubt > 0);
        in_doubt = 0;
        // It has arrived, says the person: it goes into Sent, once, under the name that the recipient has it by, and to nobody. First the server refuses it, then an answer is lost
        char name[80];
        LOCKED((snprintf(name, sizeof name, "%s", S.name), 0));
        int went = LOCKED(S.submissions), given = LOCKED((int)strlen(S.given));
        for (int step = 0; step < 2; step++) {
            LOCKED(S.no_draft = step ? NULL : "{\"type\":\"overQuota\"}");
            LOCKED(S.lose_letter = step);
            M.sent_ok = M.sent_bad = 0;
            d = xcalloc(1, sizeof *d);
            d->id = 20 + run; d->account = id; d->send_at = 1700000000;
            d->subject = xstrdup(subject); d->text = xstrdup("x"); d->plain = true;
            vec_push(&d->to, ((Addr){NULL, xstrdup("you@x.ge")}));
            o = op_new(OP_FILED, id);
            o->draft = d; o->temp = 10 + run;
            engine_push(o);
            WAIT(M.sent_ok + M.sent_bad == 1, 20);
            CHECK(step ? M.sent_ok == 1 && !in_doubt : M.sent_bad == 1 && in_doubt == 1 && strstr(M.why, "full"));
            in_doubt = 0;
        }
        wait_ms(500);
        pthread_mutex_lock(&S.mu);
        int there = 0, draft = 0;
        for (int i = 0; i < S.n; i++) if (!S.mail[i].dead && str_eq(S.mail[i].subject, subject)) there++, draft += S.mail[i].draft || !str_eq(S.mail[i].mid, name);
        pthread_mutex_unlock(&S.mu);
        CHECK(there == 1 && !draft && LOCKED(S.submissions) == went && LOCKED((int)strlen(S.given)) == given && engine_pending() == 0);
    }
    CHECK(temp_most >= 11); // the numbers of earlier runs are told, so that none is given out twice
    // The request did not even leave: nothing to ask anybody, it goes by itself
    M.sent_ok = M.sent_bad = 0;
    LOCKED(S.down_at_sending = 1);
    d = xcalloc(1, sizeof *d);
    d->id = 5; d->account = id;
    d->subject = xstrdup("Never left"); d->text = xstrdup("x"); d->plain = true;
    vec_push(&d->to, ((Addr){NULL, xstrdup("you@x.ge")}));
    o = op_new(OP_SEND, id);
    o->draft = d; o->temp = 12;
    engine_push(o);
    WAIT(M.last_sent == 12 && M.sent_ok == 1, 30);
    CHECK(M.sent_bad == 0 && !LOCKED(S.down_at_sending));
}
static int on_server(const char *subject);
static int given(const char *what);
static void sealed_once(void) { // a finished letter: the answer to its import is lost, and it is found by the name it has itself
    WAIT(settled(), 30);
    M.sent_ok = M.sent_bad = 0;
    LOCKED(S.lose_import = true);
    Draft *d = xcalloc(1, sizeof *d);
    d->id = 6; d->account = id; d->sign = true;
    d->subject = xstrdup("Sealed"); d->text = xstrdup("x"); d->plain = true;
    vec_push(&d->to, ((Addr){NULL, xstrdup("you@x.ge")}));
    Op *o = op_new(OP_SEND, id);
    o->draft = d; o->temp = 13;
    o->json = xstrdup("From: me@x.ge\r\nTo: you@x.ge\r\nSubject: Sealed\r\nMessage-ID: <its-own-name@x.ge>\r\n\r\nMessage-ID: <not-this-one@x.ge>\r\n");
    engine_push(o);
    WAIT(M.last_sent == 13 && M.sent_ok == 1, 40);
    CHECK(!LOCKED(S.lose_import) && M.sent_bad == 0 && given("Sealed;") == 1 && LOCKED(on_server("Sealed")) == 1);
}
// A letter that is to be signed or encrypted goes finished or not at all, on every way there is, also after a restart (321)
static const char *const CLOSED = "From: me@x.ge\r\nTo: you@x.ge\r\nSubject: Sealed\r\nMessage-ID: <closed-one@x.ge>\r\nContent-Type: multipart/encrypted; protocol=\"application/pgp-encrypted\"\r\n\r\nwEwDAAAA\r\n";
static void push_secret(OpType t, int temp, int before, bool encrypt, const char *json) {
    Draft *d = xcalloc(1, sizeof *d);
    d->id = temp + 500; d->account = id; d->sign = true; d->encrypt = encrypt; d->send_at = t == OP_FILED ? 1700000000 : 0;
    d->subject = xstrdup("SECRET-WORDS"); d->text = xstrdup("SECRET-WORDS"); d->plain = true;
    vec_push(&d->to, ((Addr){NULL, xstrdup("you@x.ge")}));
    if (json && strstr(json, "Bcc: hid@x.ge, den@x.ge")) vec_push(&d->bcc, ((Addr){NULL, xstrdup("hid@x.ge")})), vec_push(&d->bcc, ((Addr){NULL, xstrdup("den@x.ge")}));
    OutFile f = {.name = xstrdup("a.txt"), .type = xstrdup("text/plain"), .size = 12};
    buf_str(&f.data, "SECRET-WORDS");
    vec_push(&d->files, f);
    Op *o = op_new(t, id);
    o->draft = d; o->temp = temp;
    if (json) o->json = xstrdup(json);
    if (before) { char n[16]; snprintf(n, sizeof n, "%d", before); o->parent = xstrdup(n); }
    engine_push(o);
}
static void again(void);
static bool out_has(const char *name) { char p[1200]; snprintf(p, sizeof p, "%s/out/%s", dir_data(), name); return !access(p, F_OK); }
static int whole_ones(char name[64]) { // finished files among those that are kept; the last one's name
    int n = 0;
    char p[1100];
    snprintf(p, sizeof p, "%s/out", dir_data());
    DIR *d = opendir(p);
    for (struct dirent *e; d && (e = readdir(d));) if (strlen(e->d_name) == 40) n++, snprintf(name, 64, "%.60s", e->d_name);
    if (d) closedir(d);
    return n;
}
static char left_name[100];
static bool there_then;
static void look_now(void) { there_then = out_has(left_name); }
static void swept(void) { // what a killed run left half-written among the kept files (328)
    char p[1300], whole[64] = "", w[1300];
    pid_t dead = fork();
    if (!dead) _exit(0);
    waitpid(dead, NULL, 0);
    WAIT(settled(), 30);
    snprintf(p, sizeof p, "%s/out", dir_data());
    make_dirs(p);
    for (int locked = 0; locked < 2; locked++) {
        snprintf(left_name, sizeof left_name, "0123456789abcdef0123456789abcdef01234567.new%d-%d", (int)dead, locked);
        snprintf(p, sizeof p, "%s/out/%s", dir_data(), left_name);
        CHECK(write_file(p, "FOSTABLB half", 13, 0600));
        outbox_read = look_now;
        there_then = false;
        if (locked) { // while the keyring is closed nothing is known, and nothing is touched
            engine_stop(); model_clear(); loop_step(0);
            secrets_shut = true;
            void jmap_key_forget(void);
            jmap_key_forget();
            engine_start();
            WAIT(account_get(id) && account_get(id)->state == ACC_AUTH, 5);
            wait_ms(500);
            CHECK(engine_locked() && out_has(left_name) && !there_then);
            secrets_shut = false;
            engine_sync();
        } else again();
        WAIT(!out_has(left_name), 10);
        CHECK(there_then); // it was still there when the ops and the outbox had been read
        outbox_read = NULL;
        WAIT(settled(), 20);
    }
    // An op and what the outbox says of it, and a restart (332)
    LOCKED(S.down = 1000000);
    Op *both = on_mail(OP_KEYWORDS, "e702");
    op_word(both, &both->add, &both->n_add, "$flagged");
    engine_push_with(both, "beside", "[7]");
    CHECK(engine_account_pending(id) == 1 && !engine_account_pending(id + 1)); // it goes with the account (446)
    again();
    WAIT(engine_pending() == 1, 5);
    CHECK(engine_account_pending(id) == 1);
    char *beside = engine_load_blob("beside");
    CHECK(str_eq(beside, "[7]"));
    free(beside);
    engine_save_blob("beside", NULL);
    LOCKED(S.down = 0);
    engine_sync();
    WAIT(settled(), 20);
    // The finished message of a letter in doubt, whole, but killed before it got its name: it is the only one, and stays
    int had = whole_ones(whole);
    in_doubt = 0;
    M.sent_ok = M.sent_bad = 0;
    LOCKED(S.lose_answer = S.no_record = true);
    push_secret(OP_SEND, 890, 0, true, CLOSED);
    CHECK(engine_goes_by(id, 890, "closed-one@x.ge") && engine_goes_by(id, 890, "<closed-one@x.ge>") && !engine_goes_by(id, 891, "closed-one@x.ge") && !engine_goes_by(id, 890, "closed-one@x.g") && !engine_goes_by(id, 890, NULL)); // (529)
    WAIT(in_doubt == 1 && engine_pending() == 0, 30);
    CHECK(engine_goes_by(id, 890, "closed-one@x.ge")); // in doubt it is still known
    CHECK(!had && whole_ones(whole) == 1);
    snprintf(left_name, sizeof left_name, "%s.new%d-7", whole, (int)dead);
    snprintf(p, sizeof p, "%s/out/%s", dir_data(), left_name);
    snprintf(w, sizeof w, "%s/out/%s", dir_data(), whole);
    CHECK(!rename(w, p));
    again();
    WAIT(settled(), 20);
    wait_ms(300);
    CHECK(out_has(left_name));
    CHECK(!rename(p, w)); // and with its name it is good
    again();
    WAIT(settled(), 20);
    M.sent_ok = 0;
    push_secret(OP_FILED, 890, 890, true, NULL);
    WAIT(M.sent_ok == 1 && settled(), 20); // the op has a copy of its own, until it is done
    CHECK(engine_goes_by(id, 890, "closed-one@x.ge")); // after a restart, too
    engine_finished_gone(id, 890);
    CHECK(!engine_goes_by(id, 890, "closed-one@x.ge"));
    CHECK(!whole_ones(whole) && !LOCKED(S.open_words));
}
static void wait_quiet(int ms) { usleep((useconds_t)ms * 1000); } // the workers go on, and nothing they say is heard
// Refused, and the program ends before anybody could be told. The next run tells it, once, and does not try it again: what
// came after it has been done, and the last word counts
static void refused_untold(void) {
    WAIT(settled(), 30);
    for (int part = 0; part < 4; part++) { // 1: only one of two letters is refused; 2: the whole question; 3: and the person signs in anew instead
        int at = LOCKED(S.n) - 5;
        char one[20], two[20];
        snprintf(one, sizeof one, "e%d", LOCKED(S.mail[at].id)); snprintf(two, sizeof two, "e%d", LOCKED(S.mail[at + 1].id));
        pthread_mutex_lock(&S.mu);
        for (int i = 0; i < 2; i++) S.mail[at + i].dead = false, S.mail[at + i].flagged = false, S.mail[at + i].changed = ++S.state;
        snprintf(S.forbid_one, sizeof S.forbid_one, "%s", part >= 2 ? "*" : one);
        pthread_mutex_unlock(&S.mu);
        wait_ms(300); // it has been seen
        M.failed = 0;
        int sets = LOCKED(S.sets);
        Op *o = on_mail(OP_KEYWORDS, one);
        if (part == 1) op_id(o, &o->jids, &o->n, id, two);
        op_word(o, &o->add, &o->n_add, "$flagged");
        engine_push(o);
        HAPPENS(LOCKED(S.sets) > sets);
        wait_quiet(300);
        LOCKED((*S.forbid_one = 0, 0));
        o = on_mail(OP_KEYWORDS, one); // the last word: no star
        op_word(o, &o->remove, &o->n_remove, "$flagged");
        engine_push(o);
        HAPPENS(LOCKED(S.sets) >= sets + 2);
        wait_quiet(300);
        CHECK((!M.failed && LOCKED(S.sets) >= sets + 2 && LOCKED(S.mail[at + 1].flagged) == (part == 1)) || (printf("    part %d: %d sets\n", part, LOCKED(S.sets) - sets), false));
        for (int run = 0; run < 2; run++) {
            if (part < 3 || run) again(); else CHECK(engine_add_account("me@x.ge", "Me", "https://api.x.ge/session", "", "pw", false) == id);
            WAIT(settled() && M.failed >= !run, 15);
            wait_ms(300);
            CHECK((settled() && M.failed == !run && !LOCKED(S.mail[at].flagged) && !!account_get(id)->error == !run) || (printf("    part %d, run %d: told %d times, star %d, says %s, %d wait, state %d, sync %.2f\n", part, run, M.failed, LOCKED(S.mail[at].flagged), account_get(id)->error ? account_get(id)->error : "nothing", engine_pending(), (int)account_get(id)->state, account_get(id)->sync), false));
        }
    }
}
static void busy_letters(void) { // the server is just joining their conversations: that is no refusal, and what was done to them stays done
    WAIT(settled(), 30);
    for (int part = 0; part < 4; part++) { // 0: a star; 1: two of three letters into another mailbox; 2: the same, often; 3: it never ends
        const int at = LOCKED(S.n) - 5;
        char name[3][20];
        pthread_mutex_lock(&S.mu);
        for (int i = 0; i < 3; i++) snprintf(name[i], 20, "e%d", S.mail[at + i].id), S.mail[at + i].dead = S.mail[at + i].flagged = S.mail[at + i].trash = false, S.mail[at + i].in_b = true, S.mail[at + i].changed = ++S.state;
        S.busy_with = (int[]){2, 2, 30, 100000}[part];
        pthread_mutex_unlock(&S.mu);
        wait_ms(300);
        M.failed = 0;
        Op *o = on_mail(part ? OP_BOXES : OP_KEYWORDS, name[0]);
        if (part) {
            op_id(o, &o->jids, &o->n, id, name[1]), op_id(o, &o->jids, &o->n, id, name[2]);
            op_id(o, &o->add, &o->n_add, id, "trash"), op_id(o, &o->remove, &o->n_remove, id, "b");
        } else op_word(o, &o->add, &o->n_add, "$flagged");
        engine_push(o);
        WAIT(settled() && (part < 3 || M.failed), 400);
        int moved = 0;
        for (int i = 0; i < 3; i++) moved += LOCKED(S.mail[at + i].trash && !S.mail[at + i].in_b);
        CHECK((part < 3 ? !M.failed && (part ? moved == 3 : LOCKED(S.mail[at].flagged)) : M.failed && !moved) || (printf("    part %d: refused %d (%s), %d moved\n", part, M.failed, M.refused, moved), false));
        LOCKED(S.busy_with = 0);
    }
    // One that it has under another id by now, and it never said that the old one is gone: who asks for something is told so, and it is not shown any more
    for (int part = 0; part < 3; part++) {
        const int at = LOCKED(S.n) - 5 + part;
        char name[20];
        LOCKED((S.mail[at].dead = false, S.mail[at].changed = ++S.state));
        snprintf(name, sizeof name, "e%d", LOCKED(S.mail[at].id));
        WAIT(model_find(id, name), 20);
        LOCKED(S.mail[at].dead = true);
        wait_ms(300);
        CHECK(model_find(id, name));
        M.failed = 0;
        if (part < 2) {
            Op *o = on_mail(part ? OP_BOXES : OP_KEYWORDS, name);
            if (part) op_id(o, &o->add, &o->n_add, id, "trash"), op_id(o, &o->remove, &o->n_remove, id, "b"); else op_word(o, &o->add, &o->n_add, "$flagged");
            engine_push(o);
        } else engine_unsure(id, name);
        WAIT(settled() && !model_find(id, name), 20);
        CHECK((!model_find(id, name) && !M.failed) || (printf("    part %d: it is still shown\n", part), false));
        LOCKED((S.mail[at].dead = false, S.mail[at].changed = ++S.state));
    }
}
static void never_open(void) {
    WAIT(settled(), 30);
    static const struct { OpType t; bool encrypt; const char *json; } TRIES[] = {
        {OP_SEND, true, NULL}, {OP_FILED, true, NULL}, {OP_DRAFT, true, NULL}, {OP_SEND, false, NULL}, {OP_FILED, false, NULL},
        {OP_SEND, true, "Subject: x\r\nContent-Type: multipart/signed\r\n\r\nSECRET-WORDS"}, {OP_FILED, true, "Subject: x\r\nContent-Type: application/pkcs7-mime; smime-type=signed-data\r\n\r\nSECRET-WORDS"},
        {OP_FILED, true, "Subject: x\r\n\r\nContent-Type: multipart/encrypted SECRET-WORDS"}, {OP_SEND, true, "SECRET-WORDS"}};
    int temp = 600, made = LOCKED(S.created), letters = LOCKED(S.n), given_ = LOCKED((int)strlen(S.given));
    for (int run = 0; run < 2; run++) // at once, and after a restart
        for (int i = 0; i < COUNT(TRIES); i++) {
            M.sent_ok = M.sent_bad = M.failed = 0;
            if (run) LOCKED(S.down = 1000000);
            push_secret(TRIES[i].t, ++temp, 0, TRIES[i].encrypt, TRIES[i].json);
            if (run) { again(); LOCKED(S.down = 0); engine_sync(); }
            WAIT(M.sent_bad + M.failed == 1 && engine_pending() == 0, 20);
            CHECK((!M.sent_ok && !LOCKED(S.open_words) && LOCKED(S.created) == made && LOCKED(S.n) == letters) || (printf("    %d, %d: %d open\n", run, i, LOCKED(S.open_words)), false));
        }
    CHECK(LOCKED((int)strlen(S.given)) == given_);
    for (int i = 0; i < 3; i++) { // refused, and the program ends before anybody could be told: then the next one tells it, once
        WAIT(settled(), 20);
        M.sent_ok = M.sent_bad = M.failed = 0;
        push_secret(OP_DRAFT, ++temp, 0, true, NULL);
        wait_quiet(300);
        CHECK(!M.failed);
        again();
        WAIT(M.failed == 1 && engine_pending() == 0, 20);
        again();
        WAIT(settled(), 20);
        wait_ms(200);
        CHECK(!M.failed);
    }
    // In doubt, and the program is started again: the finished message is still there, for Sent and for one more try
    for (int way = 0; way < 4; way++) {
        in_doubt = 0;
        M.sent_ok = M.sent_bad = 0;
        LOCKED(S.lose_answer = S.no_record = true);
        push_secret(OP_SEND, ++temp, 0, true, CLOSED);
        WAIT(in_doubt == 1, 30);
        int was = temp, went = LOCKED(S.submissions);
        pthread_mutex_lock(&S.mu);
        free(S.finished); S.finished = NULL;
        for (int i = 0; i < S.n; i++) if (strstr(S.mail[i].mid, "closed-one") && !S.mail[i].dead) S.mail[i].dead = true, S.mail[i].changed = ++S.state; // else it would be found, and none made
        int copies = on_server("Sealed");
        pthread_mutex_unlock(&S.mu);
        forgotten = way == 3; // the outbox does not know it any more: then nothing is kept for it
        again();
        WAIT(settled(), 20);
        forgotten = false;
        in_doubt = 0;
        M.sent_ok = M.sent_bad = 0;
        if (way == 2) push_secret(OP_SEND, ++temp, was, true, NULL); else push_secret(OP_FILED, was, was, true, NULL);
        if (way == 1) { again(); WAIT(settled(), 20); } // and once more, with the order on its way
        WAIT(M.sent_ok + M.sent_bad == 1, 30);
        if (way == 3) CHECK((in_doubt == 1 && strstr(M.why, "no longer on this computer") && LOCKED(on_server("Sealed")) == copies) || (printf("    doubt %d, ok %d, %s; %d and %d\n", in_doubt, M.sent_ok, M.why, copies, LOCKED(on_server("Sealed"))), false));
        else CHECK(M.sent_ok == 1 && LOCKED(str_eq(S.finished, CLOSED)) && LOCKED(on_server("Sealed")) == copies + 1 && LOCKED(S.submissions) == went + (way == 2));
        CHECK(!LOCKED(S.open_words));
        engine_finished_gone(id, was);
    }
    WAIT(settled(), 20);
}
// A letter on its way into Sent, and what was done with it before the server had it: it waits behind, under "#temp" (317)
static void push_filed(int temp, const char *subject) {
    Draft *d = xcalloc(1, sizeof *d);
    d->id = temp + 500; d->account = id; d->send_at = 1700000000;
    d->subject = xstrdup(subject); d->text = xstrdup("x"); d->plain = true;
    vec_push(&d->to, ((Addr){NULL, xstrdup("you@x.ge")}));
    Op *o = op_new(OP_FILED, id);
    o->draft = d; o->temp = temp;
    engine_push(o);
}
static void push_on(OpType t, const char *jid, const char *other, const char *add, const char *remove) {
    Op *o = on_mail(t, jid);
    if (other) op_id(o, &o->jids, &o->n, id, other);
    if (t == OP_KEYWORDS) op_word(o, &o->add, &o->n_add, add); else if (add) op_id(o, &o->add, &o->n_add, id, add);
    if (remove) op_id(o, &o->remove, &o->n_remove, id, remove);
    engine_push(o);
}
static SMail *there_as(const char *subject) { SMail *m = NULL; for (int i = 0; i < S.n; i++) if (!S.mail[i].dead && str_eq(S.mail[i].subject, subject)) m = &S.mail[i]; return m; }
static void filed_and_moved(void) {
    WAIT(settled(), 30);
    static const char *const NAME[] = {"Moved on its way", "Deleted on its way", "Starred and moved"};
    char ref[20];
    for (int restart = 0; restart < 2; restart++)
        for (int i = 0; i < 3; i++) { // done while there is no connection; and the program ends before there is one
            int temp = 1200 + restart * 10 + i;
            snprintf(ref, sizeof ref, "#%d", temp);
            LOCKED(S.down = 1000000);
            M.failed = M.sent_ok = M.sent_bad = 0;
            push_filed(temp, NAME[i]);
            if (i == 2) push_on(OP_KEYWORDS, ref, NULL, "$flagged", NULL);
            if (i == 1) push_on(OP_BOXES, ref, NULL, "trash", "inbox"), push_on(OP_DESTROY, ref, NULL, NULL, "trash");
            else push_on(OP_BOXES, ref, NULL, "b", "inbox");
            if (restart) {
                again();
                WAIT(engine_pending() == (i ? 3 : 2) && model_box_id(id, "b"), 10);
                Email e = {.account = id, .jid = xstrdup(ref)}; // as the outbox shows it then
                vec_push(&e.boxes, model_box_id(id, "inbox"));
                bool stays = engine_waiting(&e);
                CHECK(stays == (i != 1) && (i == 1 || (e.boxes.n == 1 && e.boxes.v[0] == model_box_id(id, "b") && !(e.flags & F_STAR) == (i != 2) && e.flags & F_SEEN)));
                vec_free(&e.boxes); free(e.jid);
            }
            LOCKED(S.down = 0);
            engine_sync();
            WAIT(M.sent_ok == 1 && settled(), 30);
            CHECK(!M.failed && M.made_temp == temp && str_eq(M.made_kind, "Email"));
            pthread_mutex_lock(&S.mu);
            const SMail *m = there_as(NAME[i]);
            CHECK(i == 1 ? !m : m && m->in_b && !m->trash && m->flagged == (i == 2) && !m->draft);
            int copies = 0;
            for (int k = 0; k < S.n; k++) copies += str_eq(S.mail[k].subject, NAME[i]);
            CHECK(copies == restart + 1);
            for (int k = 0; k < S.n; k++) if (str_eq(S.mail[k].subject, NAME[i]) && !S.mail[k].dead) S.mail[k].dead = true, S.mail[k].changed = ++S.state;
            pthread_mutex_unlock(&S.mu);
        }
    // Refused: what waits behind it goes without a word, and only for this letter; also what comes from the interface just then
    LOCKED((new_mail("Beside it", "beside@x.ge"), 0));
    engine_sync();
    WAIT(by_subject(id, "Beside it"), 10);
    char beside[20];
    LOCKED((snprintf(beside, sizeof beside, "e%d", there_as("Beside it")->id), 0));
    LOCKED(S.down = 1000000);
    LOCKED(S.no_draft = "{\"type\":\"overQuota\"}");
    M.failed = M.sent_ok = M.sent_bad = in_doubt = 0;
    push_filed(1230, "Refused on its way");
    push_on(OP_KEYWORDS, "#1230", NULL, "$flagged", NULL);
    push_on(OP_BOXES, beside, "#1230", "b", "inbox");
    push_on(OP_DESTROY, "#1230", NULL, NULL, "inbox");
    LOCKED(S.down = 0);
    engine_sync();
    WAIT(M.sent_bad == 1 && settled(), 30);
    push_on(OP_KEYWORDS, "#1230", NULL, "$flagged", NULL);
    WAIT(settled(), 10);
    CHECK(in_doubt == 1 && !M.failed && LOCKED(there_as("Beside it")->in_b) && !LOCKED(there_as("Refused on its way")));
    again();
    WAIT(settled(), 20);
    CHECK(!M.failed); // nor at the next start
    // Tried again, under the same name: now it counts
    LOCKED(S.no_draft = NULL);
    M.sent_ok = 0;
    push_filed(1230, "Refused on its way");
    push_on(OP_BOXES, "#1230", NULL, "b", "inbox");
    WAIT(M.sent_ok == 1 && settled(), 30);
    CHECK(!M.failed && LOCKED(there_as("Refused on its way") && there_as("Refused on its way")->in_b));
    in_doubt = 0;
    pthread_mutex_lock(&S.mu);
    for (int k = 0; k < S.n; k++) if ((str_eq(S.mail[k].subject, "Refused on its way") || str_eq(S.mail[k].subject, "Beside it")) && !S.mail[k].dead) S.mail[k].dead = true, S.mail[k].changed = ++S.state;
    pthread_mutex_unlock(&S.mu);
    engine_sync();
    WAIT(settled(), 20);
}
// Orders that have waited, while others were at work: it counts where a letter lies when they are carried out (314)
static const Email *lies_at(int n, const char *box) { // here too
    char jid[20];
    snprintf(jid, sizeof jid, "e%d", n);
    const Email *e = model_find(id, jid);
    for (int i = 0; e && i < e->boxes.n; i++) if (e->boxes.v[i] == model_box_id(id, box)) return e;
    return NULL;
}
static void again(void);
static int given(const char *what);
static void ended_anywhere(void);
static void in_several(void);
static void taken_out(void) {
    enum { HOUSE, BOTH, RUBBISH, GONE_IN, OLD_IN, OLD_RUBBISH, LAST, AWAY, KEPT_COPY, N };
    WAIT(settled(), 30);
    int e[N], many[250];
    pthread_mutex_lock(&S.mu);
    for (int i = 0; i < N; i++) { char s[20]; snprintf(s, sizeof s, "Out %d", i); new_mail(s, s); e[i] = S.n; }
    for (int i = 0; i < 250; i++) { char s[20]; snprintf(s, sizeof s, "Many %d", i); new_mail(s, s)->trash = true; many[i] = S.n; }
    #define M_(i) S.mail[e[i] - 1]
    M_(HOUSE).trash = M_(BOTH).trash = M_(RUBBISH).trash = M_(GONE_IN).trash = M_(OLD_RUBBISH).trash = true;
    M_(LAST).in_b = M_(AWAY).in_b = true;
    pthread_mutex_unlock(&S.mu);
    engine_sync();
    WAIT(by_subject(id, "Many 249") && by_subject(id, "Out 8"), 20);
    LOCKED(S.down = 1000000);
    char jid[20];
    #define JID(n) (snprintf(jid, sizeof jid, "e%d", n), jid)
    Op *o = op_new(OP_DESTROY, id); // the trash is emptied
    for (int i = HOUSE; i <= GONE_IN; i++) op_id(o, &o->jids, &o->n, id, JID(e[i]));
    op_id(o, &o->remove, &o->n_remove, id, "trash");
    engine_push(o);
    o = op_new(OP_DESTROY, id);
    for (int i = 0; i < 250; i++) op_id(o, &o->jids, &o->n, id, JID(many[i]));
    op_id(o, &o->remove, &o->n_remove, id, "trash");
    engine_push(o);
    for (int i = OLD_IN; i <= OLD_RUBBISH; i++) engine_push(on_mail(OP_DESTROY, JID(e[i]))); // from a build that did not say where
    o = on_mail(OP_BOXES, JID(e[LAST])); // only taken out: it had lain in another one, too
    op_id(o, &o->remove, &o->n_remove, id, "b");
    engine_push(o);
    o = on_mail(OP_BOXES, JID(e[AWAY]));
    op_id(o, &o->add, &o->n_add, id, "trash"); op_id(o, &o->remove, &o->n_remove, id, "inbox");
    engine_push(o);
    o = on_mail(OP_BOXES, JID(e[KEPT_COPY])); // deleted, and starred before that
    op_id(o, &o->add, &o->n_add, id, "trash"); op_id(o, &o->remove, &o->n_remove, id, "inbox");
    engine_push(o);
    o = on_mail(OP_KEYWORDS, JID(e[KEPT_COPY]));
    op_word(o, &o->add, &o->n_add, "$flagged");
    engine_push(o);
    again(); // and the program ends
    pthread_mutex_lock(&S.mu); // the other computer: moved to House, copied there, deleted for good; and out of every tenth of the many
    M_(HOUSE).trash = false; M_(HOUSE).in_b = true;
    M_(BOTH).in_b = true;
    M_(GONE_IN).dead = true;
    for (int i = 0; i < N; i++) M_(i).changed = ++S.state;
    for (int i = 0; i < 250; i += 10) S.mail[many[i] - 1].in_b = true, S.mail[many[i] - 1].trash = i % 20 == 0, S.mail[many[i] - 1].changed = ++S.state;
    S.faster = 5; S.mismatches = 0; // and it goes on meanwhile
    S.down = 0;
    pthread_mutex_unlock(&S.mu);
    M.failed = 0;
    engine_sync();
    WAIT(settled(), 60);
    wait_ms(300);
    #define IS(i, b, t, d) (LOCKED(M_(i).in_b) == (b) && LOCKED(M_(i).trash) == (t) && LOCKED(M_(i).dead) == (d))
    CHECK(IS(HOUSE, true, false, false) && lies_at(e[HOUSE], "b"));
    CHECK(IS(BOTH, true, false, false) && lies_at(e[BOTH], "b") && !lies_at(e[BOTH], "trash"));
    CHECK(LOCKED(M_(RUBBISH).dead) && LOCKED(M_(OLD_RUBBISH).dead) && !model_find(id, JID(e[RUBBISH])));
    CHECK(IS(OLD_IN, false, false, false) && lies_at(e[OLD_IN], "inbox"));
    CHECK(IS(LAST, false, true, false) && lies_at(e[LAST], "trash"));
    CHECK(IS(AWAY, true, false, false) && lies_at(e[AWAY], "b") && !lies_at(e[AWAY], "trash"));
    CHECK(IS(KEPT_COPY, false, true, false) && LOCKED(M_(KEPT_COPY).flagged));
    int wrong = 0;
    for (int i = 0; i < 250; i++) {
        bool dead = LOCKED(S.mail[many[i] - 1].dead), house = LOCKED(S.mail[many[i] - 1].in_b), trash = LOCKED(S.mail[many[i] - 1].trash);
        wrong += i % 10 ? !dead || model_find(id, JID(many[i])) : dead || !house || trash || !lies_at(many[i], "b") || lies_at(many[i], "trash");
    }
    CHECK(!wrong || (printf("    %d of the many\n", wrong), false));
    CHECK(LOCKED(S.mismatches) == 5 && !M.failed);
    pthread_mutex_lock(&S.mu);
    for (int i = 0; i < N; i++) M_(i).dead = true, M_(i).changed = ++S.state;
    for (int i = 0; i < 250; i++) if (!S.mail[many[i] - 1].dead) S.mail[many[i] - 1].dead = true, S.mail[many[i] - 1].changed = ++S.state;
    pthread_mutex_unlock(&S.mu);
    engine_sync();
    WAIT(settled() && !by_subject(id, "Out 0") && !by_subject(id, "Many 0"), 20);
}
static void refused_login(void) {
    engine_stop();
    model_clear();
    loop_step(0);
    LOCKED(S.deny = true);
    engine_start();
    WAIT(account_get(id) && account_get(id)->state == ACC_AUTH, 5);
    all_quiet();
    int n = LOCKED(S.sessions);
    CHECK(email_count(id) >= MAX_MAIL && account_get(id)->error);
    double end = now_s() + 1.5;
    while (now_s() < end) loop_step(0.05);
    CHECK(LOCKED(S.sessions) == n); // it does not go on knocking with a wrong password
    LOCKED(S.deny = false);
    engine_sync();
    WAIT(settled(), 5);
}
static void stolen_server(void) { // an account keeps to its hosts, whatever its own server says
    LOCKED(S.moved = "https://api.evil.test");
    engine_stop();
    model_clear();
    loop_step(0);
    engine_start();
    WAIT(account_get(id) && account_get(id)->state == ACC_ERROR, 5);
    CHECK(str_ifind(account_get(id)->error, "api.evil.test") && !LOCKED(S.leaked));
    LOCKED(S.moved = NULL);
    engine_sync();
    WAIT(settled(), 5);
}
static void locked_keyring(void) { // letters that wait stay where they are, and come back with the key
    LOCKED(S.down = 1000000);
    Op *o = on_mail(OP_KEYWORDS, by_subject(id, "Mail 700")->jid);
    op_word(o, &o->add, &o->n_add, "$flagged");
    engine_push(o);
    engine_save_blob("labels", "[1]");
    engine_stop();
    model_clear();
    loop_step(0);
    LOCKED(S.down = 0);
    secrets_shut = true;
    void jmap_key_forget(void);
    jmap_key_forget(); // as in a new process
    engine_start();
    WAIT(account_get(id) && account_get(id)->state == ACC_AUTH, 5);
    CHECK(engine_locked() && str_ifind(account_get(id)->error, "keyring") && !engine_load_blob("labels") && email_count(id) == 0);
    engine_save_blob("labels", "[2]"); // made without knowing of the old ones
    engine_save_blob("new", "[3]");
    o = on_mail(OP_KEYWORDS, "e701");
    op_word(o, &o->add, &o->n_add, "$flagged");
    engine_push(o);
    CHECK(!LOCKED(S.mail[699].flagged));
    secrets_shut = false;
    engine_sync();
    WAIT(!engine_locked() && LOCKED(S.mail[699].flagged) && LOCKED(S.mail[700].flagged), 10);
    WAIT(settled(), 10);
    char *l = engine_load_blob("labels"), *n = engine_load_blob("new");
    CHECK(str_eq(l, "[1]") && str_eq(n, "[3]"));
    free(l); free(n);
}
static void unlocked_elsewhere(void) { // by another program: nobody has to refresh by hand
    engine_stop();
    model_clear();
    loop_step(0);
    secrets_shut = true;
    void jmap_key_forget(void);
    jmap_key_forget();
    engine_start();
    WAIT(account_get(id) && account_get(id)->state == ACC_AUTH && engine_locked(), 5);
    secrets_shut = false;
    keyring_changed(NULL);
    WAIT(!engine_locked() && settled(), 3); // well before anybody looks again
}
static void hanging_keyring(void) { // the first picture does not wait for it, nor does the end
    engine_stop();
    model_clear();
    loop_step(0);
    void jmap_key_forget(void);
    jmap_key_forget();
    atomic_store(&secrets_wait, true);
    double t = calm_s();
    free(engine_load_blob("labels"));
    engine_start();
    CHECK(calm_s() - t < 0.5 && account_get(id));
    double end = now_s() + 0.7;
    while (now_s() < end) loop_step(0.02);
    CHECK(email_count(id) == 0 && !engine_locked() && account_get(id)->state == ACC_CONNECTING); // not "locked": nobody has answered yet
    engine_save_blob("early", "[4]");
    // Done meanwhile, and then the program ends without an answer: as good as killed
    Op *o = on_mail(OP_KEYWORDS, "e705");
    op_word(o, &o->add, &o->n_add, "$flagged");
    engine_push(o);
    Draft *d = xcalloc(1, sizeof *d);
    d->id = 77; d->account = id;
    d->subject = xstrdup("Before the key"); d->text = xstrdup("x"); d->plain = true;
    vec_push(&d->to, ((Addr){NULL, xstrdup("you@x.ge")}));
    o = op_new(OP_SEND, id);
    o->draft = d; o->temp = 777;
    engine_push(o);
    t = calm_s();
    engine_stop();
    CHECK(calm_s() - t < 2.5); // a second is given to the workers; for a password that is being written it would be eight
    model_clear();
    loop_step(0);
    engine_start(); // once more, and this time the password is typed in
    atomic_store(&secrets_wait, false);
    WAIT(email_count(id) >= MAX_MAIL && M.kept_again, 5);
    WAIT(settled(), 10);
    char *l = engine_load_blob("labels");
    CHECK(str_eq(l, "[1]"));
    free(l);
    WAIT(M.last_sent == 777 && M.sent_ok == 1 && LOCKED(S.mail[704].flagged), 5);
}
static BodyState body_of(const char *subject) { // as when somebody clicks on it
    Email *e = by_subject(id, subject);
    engine_want_body(e);
    e->body = BODY_LOADING;
    WAIT(by_subject(id, subject)->body != BODY_LOADING, 5);
    return by_subject(id, subject)->body;
}
static void slept(void) { // the machine was away for an hour
    WAIT(settled(), 5);
    CHECK(body_of("Mail 610") == BODY_READY);
    int before = LOCKED(S.streams);
    atomic_store(&nights, 3600);
    engine_sync();
    WAIT(LOCKED(S.streams) > before, 5); // its stream hung on a dead line, and begins anew
    CHECK(body_of("Mail 611") == BODY_READY); // though nobody had used that thread's client since
}
static void again(void) { engine_stop(); model_clear(); loop_step(0); engine_start(); }
static void left_over(void) { // what waits is in its place after a start without a network, and goes out in its order
    WAIT(settled(), 5);
    LOCKED(S.down = 1000000);
    Op *o = on_mail(OP_KEYWORDS, "e710"); // several times on and off: the last word counts
    op_word(o, &o->add, &o->n_add, "$flagged");
    engine_push(o);
    o = on_mail(OP_BOX_SET, "b");
    o->json = xstrdup("{\"name\":\"Renamed\",\"parentId\":\"inbox\"}");
    engine_push(o);
    o = on_mail(OP_BOX_DEL, "trash");
    engine_push(o);
    o = on_mail(OP_PUT, "I");
    o->kind = xstrdup("Identity"); o->json = xstrdup("{\"name\":\"Me, later\"}");
    engine_push(o);
    o = op_new(OP_PUT, id);
    o->kind = xstrdup("Identity"); o->temp = 901; o->json = xstrdup("{\"name\":\"Second\",\"email\":\"me2@x.ge\"}");
    engine_push(o);
    o = op_new(OP_PUT, id);
    o->kind = xstrdup("ContactCard"); o->temp = 902; o->json = xstrdup("{\"name\":{\"full\":\"Made offline\"}}");
    engine_push(o);
    o = op_new(OP_PUT, id);
    o->kind = xstrdup("CalendarEvent"); o->temp = 903; o->json = xstrdup("{\"title\":\"Offline\",\"start\":\"2027-01-01T00:00:00\",\"showWithoutTime\":true}");
    engine_push(o);
    again();
    o = on_mail(OP_KEYWORDS, "e710"); // before anything has been read
    op_word(o, &o->remove, &o->n_remove, "$flagged");
    engine_push(o);
    WAIT(email_count(id) >= MAX_MAIL && contact_named("Made offline") && event_at(id, "#903"), 5);
    CHECK(box_named(id, "Renamed") && box_named(id, "Renamed")->parent == model_box_id(id, "inbox") && !box_role(id, ROLE_TRASH));
    const Account *a = account_get(id);
    CHECK(a->identities.n == 2 && str_eq(a->identities.v[0].name, "Me, later") && str_eq(a->identities.v[1].id, "#901") && str_eq(a->identities.v[1].email, "me2@x.ge"));
    CHECK(str_eq(contact_named("Made offline")->jid, "#902") && !(model_find(id, "e710")->flags & F_STAR));
    LOCKED(S.down = 0);
    engine_sync();
    WAIT(engine_pending() == 0, 15);
    CHECK(!LOCKED(S.mail[709].flagged));
    // A letter that goes out while we are leaving: heard of at the next start
    int ok = LOCKED(S.submissions);
    Draft *d = xcalloc(1, sizeof *d);
    d->id = 78; d->account = id; d->send_at = time(NULL) + 9;
    d->subject = xstrdup("Last words"); d->text = xstrdup("x"); d->plain = true;
    vec_push(&d->to, ((Addr){NULL, xstrdup("you@x.ge")}));
    o = op_new(OP_SEND, id);
    o->draft = d; o->temp = 778;
    M.sent_ok = 0;
    engine_push(o);
    engine_stop();
    CHECK(LOCKED(S.submissions) == ok + 1 && M.sent_ok == 0);
    model_clear(); loop_step(0); engine_start();
    WAIT(M.last_sent == 778 && M.sent_ok == 1, 5);
    WAIT(settled(), 10);
    again();
    WAIT(settled(), 10);
    CHECK(M.sent_ok == 0); // once
}
static void nothing_known(void) { // a letter and a move wait, and what we knew of the server cannot be read at the start: they must not wait for the mailboxes, and these for them (534)
    WAIT(settled(), 10);
    LOCKED(S.down = 1000000);
    int went = LOCKED(S.submissions);
    Op *o = on_mail(OP_BOXES, "e711");
    op_id(o, &o->add, &o->n_add, id, "b"), op_id(o, &o->remove, &o->n_remove, id, "inbox");
    engine_push(o);
    Draft *d = xcalloc(1, sizeof *d);
    d->id = 79, d->account = id, d->plain = true;
    d->subject = xstrdup("From nothing"), d->text = xstrdup("x");
    vec_push(&d->to, ((Addr){NULL, xstrdup("you@x.ge")}));
    o = op_new(OP_SEND, id);
    o->draft = d, o->temp = 779;
    engine_push(o);
    engine_stop();
    char path[1200];
    snprintf(path, sizeof path, "%s/mail-%d.log", dir_data(), id);
    int fd = open(path, O_WRONLY);
    CHECK(fd >= 0 && pwrite(fd, "?", 1, 0) == 1);
    close(fd);
    M.sent_ok = 0;
    model_clear(); loop_step(0); engine_start();
    LOCKED(S.down = 0);
    engine_sync();
    WAIT(M.last_sent == 779 && M.sent_ok == 1 && engine_pending() == 0, 40);
    CHECK(LOCKED(S.submissions) == went + 1 && LOCKED(S.mail[710].in_b));
    WAIT(settled() && box_role(id, ROLE_INBOX), 20);
}
static struct { int n; char text[20]; } file;
static void file_came(const void *p, size_t n, const char *err, void *user) { (void)err; (void)user; file.n++; snprintf(file.text, sizeof file.text, "%.*s", (int)n, p ? (const char *)p : ""); }
static void push_named(int temp, const char *mark, const char *blob, const char *text) { // a draft with a file
    Draft *d = xcalloc(1, sizeof *d);
    d->id = temp; d->account = id; d->mark = xstrdup(mark);
    d->subject = xstrdup("Refused"); d->html = xstrdup(text);
    OutFile f = {.name = xstrdup("a.txt"), .type = xstrdup("text/plain"), .size = 5};
    if (blob) f.blob = xstrdup(blob), vec_push(&d->files, f); else free(f.name), free(f.type);
    Op *o = op_new(OP_DRAFT, id);
    o->draft = d; o->temp = temp;
    engine_push(o);
}
static int on_server(const char *subject);
static void wait_ms(int ms);
static void version_there(const char *name, u64 when) { // a version of this draft that came to the server at that moment
    Buf b = {0};
    mark_version(&b, name, when);
    buf_str(&b, "@x.ge");
    pthread_mutex_lock(&S.mu);
    new_mail("Refused", b.p)->draft = true;
    pthread_mutex_unlock(&S.mu);
    buf_free(&b);
}
// The power went when a version had just come to the server, and neither the note of that nor maybe the op itself was on the disk (547): in the end one is there
static void made_unnoted(void) {
    WAIT(settled(), 20);
    for (int way = 0; way < 2; way++) {
        const char *name = way ? "4455667788990011aabbccdd" : "3344556677889900aabbccdd";
        pthread_mutex_lock(&S.mu);
        for (int i = 0; i < S.n; i++) if (str_eq(S.mail[i].subject, "Refused") && !S.mail[i].dead) S.mail[i].dead = true, S.mail[i].changed = ++S.state;
        pthread_mutex_unlock(&S.mu);
        LOCKED(S.down = 1000000);
        push_named(6100 + way, name, NULL, "<p>one</p>");
        wait_ms(50);
        Buf last = {0};
        const u64 op_key = jmap_db_get(jmap_ops_db(), "op-last", &last) ? strtoull(last.p, NULL, 10) : 0; // the moment of that op
        buf_free(&last);
        CHECK(op_key);
        version_there(name, op_key + (way ? 1000 : 0)); // of this very op, or of one after it that is lost
        again();
        LOCKED(S.down = 0);
        engine_sync();
        WAIT(settled(), 20);
        push_named(6110 + way, name, NULL, "<p>one, and more</p>");
        WAIT(settled(), 20);
        CHECK(LOCKED(on_server("Refused")) == 1 || (printf("    way %d: %d there\n", way, LOCKED(on_server("Refused"))), false));
    }
}
static void push_draft(int temp, int before, const char *blob, const char *text) {
    Draft *d = xcalloc(1, sizeof *d);
    d->id = temp; d->account = id; d->draft_email = before;
    d->subject = xstrdup("Kept draft"); d->html = xstrdup(text);
    vec_push(&d->to, ((Addr){NULL, xstrdup("you@x.ge")}));
    OutFile f = {.name = xstrdup("a.txt"), .type = xstrdup("text/plain"), .size = 5};
    if (blob) f.blob = xstrdup(blob); else buf_str(&f.data, "paper");
    vec_push(&d->files, f);
    Op *o = op_new(OP_DRAFT, id);
    o->draft = d; o->temp = temp;
    engine_push(o);
}
static int on_server(const char *subject) { int n = 0; for (int i = 0; i < S.n; i++) n += !S.mail[i].dead && str_eq(S.mail[i].subject, subject); return n; }
static void wait_ms(int ms);
static void refused_drafts(void) { // whatever the server says to a draft, its words stay until it has them (303)
    extern atomic_int jmap_pause;
    static const char *const SAYS[] = {"{\"type\":\"tooLarge\"}", "{\"type\":\"overQuota\"}", "{\"type\":\"forbidden\"}", "{\"type\":\"invalidProperties\",\"properties\":[\"mailboxIds\"],\"description\":\"mailboxId drafts does not exist.\"}", "{\"type\":\"serverFail\"}"};
    static const char *const NAME = "998877665544332211009988";
    WAIT(settled(), 10);
    int pause = atomic_exchange(&jmap_pause, 1), temp = 5000;
    for (int i = 0; i < COUNT(SAYS); i++) {
        LOCKED(S.no_draft = SAYS[i]);
        refusal.n = M.failed = 0;
        push_named(++temp, NAME, NULL, "<p>the work of a day</p>");
        WAIT(refusal.n == 1 && refusal.temp == temp && *refusal.why, 40);
        CHECK(engine_pending() == 1 && !M.failed);
        again(); // it is still there, among the drafts, and says why
        WAIT(refusal.n >= 2 && by_subject(id, "Refused"), 5);
        CHECK(str_eq(by_subject(id, "Refused")->html, "<p>the work of a day</p>") && engine_pending() == 1);
        if (i == 1) push_named(++temp, NAME, NULL, "<p>the work of two days</p>"); // written on meanwhile: one draft in the end
        wait_ms(100);
        LOCKED(S.no_draft = NULL);
        WAIT(settled() && LOCKED(on_server("Refused")) == 1, 20);
    }
    // Thrown away while it is refused: nobody tries it again, before a restart and after
    for (int i = 0; i < 2; i++) {
        LOCKED(S.no_draft = SAYS[2]);
        refusal.n = 0;
        push_named(++temp, NAME, NULL, "<p>not wanted</p>");
        WAIT(refusal.n == 1, 10);
        if (i) { again(); WAIT(by_subject(id, "Refused") && *by_subject(id, "Refused")->jid == '#', 5); }
        const Email *e = by_subject(id, "Refused");
        char jid[20];
        snprintf(jid, sizeof jid, "#%d", temp);
        CHECK(!i || (e && str_eq(e->jid, jid)));
        engine_push(on_mail(OP_DESTROY, jid));
        M.failed = 0;
        WAIT(engine_pending() == 0, 10);
        LOCKED(S.no_draft = NULL);
        wait_ms(2500);
        CHECK((LOCKED(on_server("Refused")) <= 1 && !M.failed && engine_pending() == 0) || (printf("    %d: %d there, %d failed (%s), %d wait, %s\n", i, LOCKED(on_server("Refused")), M.failed, M.why, engine_pending(), jid), false)); // the version before it is another matter
    }
    // The file is called otherwise since another computer has saved the draft: it goes along under its new name
    LOCKED(S.files_go = true);
    char far[80], was[60], is[60];
    snprintf(far, sizeof far, "%s.7.0badcafe@x.ge", NAME);
    LOCKED(({ SMail *m = new_mail("Refused", "gone@x.ge"); m->dead = m->filed = true; snprintf(was, sizeof was, "f%d", m->id); 0; }));
    LOCKED(({ SMail *m = new_mail("Refused", far); m->draft = m->filed = true; snprintf(is, sizeof is, "f%d", m->id); 0; }));
    refusal.n = refusal.lacks = 0;
    M.made_temp = 0;
    push_named(++temp, NAME, was, "<p>and further</p>");
    WAIT(M.made_temp == temp, 10);
    CHECK(!refusal.n && !refusal.lacks && LOCKED(({ bool with = false; for (int i = 0; i < S.n; i++) with |= !S.mail[i].dead && S.mail[i].filed && str_eq(S.mail[i].subject, "Refused") && !str_eq(S.mail[i].mid, far); with; })));
    CHECK(naming.temp == temp && naming.n == 1 && *naming.is == 'f' && !str_eq(naming.is, is)); // the letter hears what it is called from now on
    // One that waited already, with the old name, hears it as well
    LOCKED(S.down = 1000000);
    snprintf(was, sizeof was, "%s", naming.is);
    push_named(++temp, NAME, was, "<p>once more</p>");
    LOCKED(S.down = 0);
    engine_sync();
    WAIT(M.made_temp == temp, 10);
    refusal.n = refusal.lacks = 0;
    CHECK(str_eq(naming.was, was) && !str_eq(naming.is, was));
    // Taken out while the version that has it is being made: that name goes with it, so nobody is told of it (558)
    for (int out = 0; out < 2; out++) {
        snprintf(was, sizeof was, "f%d", LOCKED(({ SMail *m = new_mail("Version with a file", "with@x.ge"); m->filed = true; m->id; })));
        naming.n = 0; M.made_temp = 0;
        atomic_store(&S.slow, 700);
        push_named(++temp, NAME, was, "<p>with it</p>");
        wait_ms(300);
        if (out) push_named(temp, NAME, NULL, "<p>without it</p>");
        WAIT(M.made_temp == temp, 10);
        wait_ms(200);
        CHECK(naming.n == !out);
        atomic_store(&S.slow, 0);
        WAIT(settled(), 20);
    }
    // It is sent, under the old name of its file, and the connection breaks when the new one is asked for: that is no "no longer there" (556)
    for (int k = 1; k <= 3; k++) {
        snprintf(was, sizeof was, "f%d", LOCKED(({ SMail *m = new_mail("Old version", "older@x.ge"); m->dead = m->filed = true; m->id; })));
        M.sent_ok = M.sent_bad = 0;
        LOCKED(S.no_files_named = k);
        Draft *d = xcalloc(1, sizeof *d);
        d->id = ++temp; d->account = id; d->mark = xstrdup(NAME);
        char subject[30], what[50];
        snprintf(subject, sizeof subject, "With a file %d", k); snprintf(what, sizeof what, "you@x.ge %s;", subject);
        d->subject = xstrdup(subject); d->text = xstrdup("x"); d->plain = true;
        vec_push(&d->to, ((Addr){NULL, xstrdup("you@x.ge")}));
        vec_push(&d->files, ((OutFile){.name = xstrdup("a.txt"), .type = xstrdup("text/plain"), .size = 5, .blob = xstrdup(was)}));
        Op *o = op_new(OP_SEND, id);
        o->draft = d; o->temp = temp;
        // the newest version of its draft, which has the file
        LOCKED(({ char at[80]; snprintf(at, sizeof at, "%s.%x.0badcafe@x.ge", NAME, 8 + k); SMail *m = new_mail("Refused", at); m->draft = m->filed = true; 0; }));
        engine_push(o);
        for (int i = 0; i < 300 && !(M.sent_ok + M.sent_bad); i++) engine_sync(), wait_ms(100);
        CHECK((M.sent_ok == 1 && !M.sent_bad && !LOCKED(S.no_files_named) && given(what) == 1) || (printf("    broken %d times: sent %d, refused %d: %s\n", k, M.sent_ok, M.sent_bad, M.why), false));
        WAIT(settled(), 20);
    }
    // No version of the draft has it, and it lies on this disk as it did: it goes up once more. Changed since, or gone there too: then it is said (558)
    for (int k = 0; k < 3; k++) {
        char path[300], subject[30], what[50];
        snprintf(path, sizeof path, "%s/file-%d", getenv("HOME"), k);
        if (k < 2) CHECK(write_file(path, k ? "longer" : "paper", k ? 6 : 5, 0600));
        const int ups = LOCKED(S.uploads);
        snprintf(was, sizeof was, "f%d", LOCKED(({ SMail *m = new_mail("Old version", "older@x.ge"); m->dead = m->filed = true; m->id; })));
        M.sent_ok = M.sent_bad = 0;
        Draft *d = xcalloc(1, sizeof *d);
        d->id = ++temp; d->account = id; d->mark = xstrdup("0123456789abcdef01234599");
        snprintf(subject, sizeof subject, "From the disk %d", k); snprintf(what, sizeof what, "you@x.ge %s;", subject);
        d->subject = xstrdup(subject); d->text = xstrdup("x"); d->plain = true;
        vec_push(&d->to, ((Addr){NULL, xstrdup("you@x.ge")}));
        vec_push(&d->files, ((OutFile){.name = xstrdup("a.txt"), .type = xstrdup("text/plain"), .size = 5, .blob = xstrdup(was), .path = xstrdup(path)}));
        Op *o = op_new(OP_SEND, id);
        o->draft = d; o->temp = temp;
        engine_push(o);
        WAIT(M.sent_ok + M.sent_bad, 20);
        CHECK(k ? !M.sent_ok && strstr(M.why, "no longer there") && !given(what) && LOCKED(S.uploads) == ups : M.sent_ok == 1 && given(what) == 1 && LOCKED(S.uploads) == ups + 1);
        WAIT(settled(), 20);
        unlink(path);
    }
    LOCKED(({ SMail *m = new_mail("Refused", "last@x.ge"); m->draft = true; 0; })); // as it was
    // It is nowhere any more: the words are saved, and the letter says which file is missing
    pthread_mutex_lock(&S.mu);
    for (int i = 0; i < S.n; i++) if (str_eq(S.mail[i].subject, "Refused") && !S.mail[i].dead) S.mail[i].dead = true, S.mail[i].changed = ++S.state;
    pthread_mutex_unlock(&S.mu);
    push_named(++temp, NAME, was, "<p>and further still</p>");
    WAIT(M.made_temp == temp && refusal.lacks == 1, 10);
    CHECK(!refusal.n && strstr(refusal.why, "a.txt") && LOCKED(on_server("Refused")) == 1);
    LOCKED(S.files_go = false);
    atomic_store(&jmap_pause, pause);
    WAIT(settled(), 10);
}
static void drafts_left(void) { // saved without a server: among the drafts at the next start, still without one, and only once in the end
    WAIT(settled(), 5);
    LOCKED(S.down = 1000000);
    push_draft(950, 0, NULL, "<p>First\nwords</p>");
    again();
    WAIT(by_subject(id, "Kept draft"), 5);
    Email *e = by_subject(id, "Kept draft");
    if (!e) return;
    CHECK(str_eq(e->jid, "#950") && in_box(e, ROLE_DRAFTS) && e->flags & F_DRAFT && e->body == BODY_READY && str_eq(e->html, "<p>First\nwords</p>") && str_eq(e->preview, "First words"));
    CHECK(e->to.n == 1 && str_eq(e->from.v[0].email, "me@x.ge") && e->files.n == 1 && str_eq(e->files.v[0].name, "a.txt") && e->flags & F_ATTACH);
    engine_blob(id, e->jid, e->files.v[0].blob, "a.txt", "text/plain", file_came, NULL);
    WAIT(file.n == 1 && str_eq(file.text, "paper"), 5);
    push_draft(951, e->id, e->files.v[0].blob, "<p>More words</p>"); // opened and written on
    again();
    WAIT(model_find(id, "#951"), 5);
    CHECK(!model_find(id, "#950") && str_eq(by_subject(id, "Kept draft")->html, "<p>More words</p>"));
    int before = LOCKED(S.uploads);
    char blob[100];
    snprintf(blob, sizeof blob, "%s", by_subject(id, "Kept draft")->files.v[0].blob);
    LOCKED(S.down = 0);
    engine_sync();
    WAIT(settled(), 15);
    CHECK(LOCKED(on_server("Kept draft")) == 1 && LOCKED(S.uploads) == before + 1);
    // Whoever had it open all the time still knows the file by its old name
    push_draft(952, by_subject(id, "Kept draft")->id, blob, "<p>x</p>");
    WAIT(settled(), 15);
    CHECK(LOCKED(on_server("Kept draft")) == 1 && LOCKED(S.uploads) == before + 1 && M.failed == 0 && str_starts(blob, KEPT_BLOB));
    again();
    WAIT(settled(), 10);
    CHECK(by_subject(id, "Kept draft") && *by_subject(id, "Kept draft")->jid != '#');
}
static void post(int temp, const char *subject, const char *to, const char *cc, bool file_too) {
    Draft *d = xcalloc(1, sizeof *d);
    d->id = temp; d->account = id;
    d->subject = xstrdup(subject); d->text = xstrdup("x"); d->plain = true;
    vec_push(&d->to, ((Addr){NULL, xstrdup(to)}));
    if (cc) vec_push(&d->cc, ((Addr){NULL, xstrdup(cc)}));
    if (file_too) { OutFile f = {.name = xstrdup("a.txt"), .type = xstrdup("text/plain"), .size = 5}; buf_str(&f.data, "paper"); vec_push(&d->files, f); }
    Op *o = op_new(OP_SEND, id);
    o->draft = d; o->temp = temp;
    engine_push(o);
}
static int given(const char *what) { // how often: "address subject;"
    int n = 0;
    pthread_mutex_lock(&S.mu);
    for (const char *s = S.given; (s = strstr(s, what)); s++) n++;
    pthread_mutex_unlock(&S.mu);
    return n;
}
// ── A letter in several parts: for To and Cc, and one for each in Bcc (353) ──
static char *several(bool none_there) {
    static const char *const WHO[][2] = {{"you@x.ge", "cc@x.ge"}, {"hid@x.ge"}, {"den@x.ge"}};
    static const char *const NOBODY[] = {"nobody@x.ge"};
    Buf b = {0};
    for (int i = 0; i < 3; i++) {
        char msg[400];
        snprintf(msg, sizeof msg, "From: me@x.ge\r\nTo: you@x.ge\r\n%sSubject: Sealed\r\nMessage-ID: <several@x.ge>\r\nContent-Type: multipart/encrypted; protocol=\"application/pgp-encrypted\"\r\n\r\nwEwDAAA%d\r\n", i ? "" : "Bcc: hid@x.ge, den@x.ge\r\n", i);
        part_put(&b, none_there && !i ? NOBODY : WHO[i], none_there || i ? 1 : 2, false, msg, strlen(msg));
    }
    return b.p;
}
static int lies(bool draft_or_part) { // letters of this kind on the server
    int n = 0;
    pthread_mutex_lock(&S.mu);
    for (int i = 0; i < S.n; i++) if (!S.mail[i].dead && str_eq(S.mail[i].mid, "several@x.ge")) n += !draft_or_part || S.mail[i].draft || S.mail[i].part;
    pthread_mutex_unlock(&S.mu);
    return n;
}
static void clear_several(void) {
    pthread_mutex_lock(&S.mu);
    for (int i = 0; i < S.n; i++) if (!S.mail[i].dead && str_eq(S.mail[i].mid, "several@x.ge")) S.mail[i].dead = true, S.mail[i].changed = ++S.state;
    S.given[0] = 0;
    S.sendings = S.imports = S.lose_at = S.lose_import_at = S.no_record_at = 0;
    pthread_mutex_unlock(&S.mu);
    M.sent_ok = M.sent_bad = M.failed = in_doubt = 0; *M.why = 0;
    memset(&in_parts, 0, sizeof in_parts);
}
static bool each(int you, int cc, int hid, int den) {
    int g[] = {given("you@x.ge "), given("cc@x.ge "), given("hid@x.ge "), given("den@x.ge ")};
    bool ok = g[0] == you && g[1] == cc && g[2] == hid && g[3] == den;
    if (!ok) printf("    given: you %d, cc %d, hid %d, den %d; ok %d, bad %d, doubt %d: %s\n", g[0], g[1], g[2], g[3], M.sent_ok, M.sent_bad, in_doubt, M.why);
    return ok;
}
static void send_several(int temp, int before, bool none_there) { char *s = several(none_there); push_secret(OP_SEND, temp, before, true, s); free(s); }
static void ended_anywhere(void) {
    extern atomic_int jmap_settle;
    WAIT(settled(), 20);
    jmap_settle = 1;
    int temp = 1200, k = 0, sudden = 0, asked = 0;
    for (bool through = false; !through && k < 200; k++) {
        WAIT(settled(), 20);
        clear_several();
        send_several(++temp, 0, false);
        atomic_store(&writes_left, k + 1);
        for (double end = now_s() + STEADY; now_s() < end && !dead() && M.sent_ok + M.sent_bad == 0;) loop_step(0.001);
        through = !dead();
        bool told = M.sent_ok; // its last words were heard, and the outbox knows
        if (!through) { sudden++; engine_stop(); model_clear(); loop_step(0); }
        atomic_store(&writes_left, -1);
        if (!through) { engine_start(); engine_sync(); }
        WAIT(settled(), 30);
        wait_ms(50);
        int g[] = {given("you@x.ge "), given("cc@x.ge "), given("hid@x.ge "), given("den@x.ge ")}, most = 0, least = 9;
        for (int i = 0; i < 4; i++) most = MAX(most, g[i]), least = MIN(least, g[i]);
        // "Sent" may be said twice, when the end came before the order was deleted: the outbox does not know the letter then
        bool nothing = !most && (M.sent_bad == 1 || !M.sent_ok) && !lies(false) && !in_doubt; // killed before all of it was on the disk
        bool named = in_doubt == 1 && most == 1 && g[0] == g[1] && (g[2] || strstr(M.why, !g[0] || !g[3] ? "" : "hid@x.ge")) && (g[3] || strstr(M.why, "den@x.ge") || !g[0]);
        CHECK((most <= 1 && !lies(true) && (nothing || named || (least == 1 && lies(false) == 1 && !M.sent_bad && (M.sent_ok || told)))) ||
              (each(1, 1, 1, 1), printf("    ended after write %d: %d there, %d of them drafts or copies; ok %d, bad %d, doubt %d, heard before %d: %s\n", k + 1, lies(false), lies(true), M.sent_ok, M.sent_bad, in_doubt, told, M.why), false));
        if (!in_doubt) continue;
        asked++;
        int was = temp;
        M.sent_ok = M.sent_bad = in_doubt = 0;
        send_several(++temp, was, false);
        WAIT(M.sent_ok + M.sent_bad, 30);
        WAIT(settled(), 10);
        CHECK(M.sent_ok == 1 && each(1, 1, 1, 1) && lies(false) == 1 && !lies(true)); // what had never left goes now, and nothing twice
        engine_finished_gone(id, was);
    }
    CHECK(sudden > 8);
    if (getenv("VERBOSE")) printf("    ended after each of %d writes, asked %d times\n", sudden, asked);
}
// The program is killed at every write, and the finished messages are gone after that, as a power cut can take their file: what lies
// on the server goes to nobody it was not made for, no copy stays there, and whoever has not got it is no secret to the person (517)
static void parts_forgotten(void) {
    extern atomic_int jmap_settle;
    WAIT(settled(), 20);
    jmap_settle = 1;
    char out[1100], cmd[1300];
    snprintf(out, sizeof out, "%s/out", dir_data());
    int temp = 2600, k = 0, lost = 0;
    LOCKED(S.astray = 0);
    for (bool through = false; !through && k < 200; k++) {
        WAIT(settled(), 20);
        clear_several();
        send_several(++temp, 0, false);
        atomic_store(&writes_left, k + 1);
        for (double end = now_s() + STEADY; now_s() < end && !dead() && M.sent_ok + M.sent_bad == 0;) loop_step(0.001);
        through = !dead();
        bool told = M.sent_ok;
        engine_stop(); model_clear(); loop_step(0);
        atomic_store(&writes_left, -1);
        snprintf(cmd, sizeof cmd, "rm -f '%s'/*", out);
        CHECK(system(cmd) == 0);
        engine_start(); engine_sync();
        WAIT(settled(), 30);
        wait_ms(50);
        int you = given("you@x.ge "), cc = given("cc@x.ge "), hid = given("hid@x.ge "), den = given("den@x.ge ");
        bool said = told || in_doubt || M.sent_bad || strstr(M.why, "Not everybody in Bcc");
        lost += you && !den;
        CHECK((!LOCKED(S.astray) && you == cc && you <= 1 && hid <= 1 && den <= 1 && !lies(true) && lies(false) <= 1 && ((hid && den) || said || !you)) ||
              (each(1, 1, 1, 1), printf("    forgotten after write %d: astray %d, %d there, %d of them drafts or copies\n", k + 1, S.astray, lies(false), lies(true)), false));
        engine_finished_gone(id, temp);
        LOCKED(S.astray = 0);
    }
    CHECK(lost > 2 || (printf("    only %d times a part was missing\n", lost), false));
}
// A letter that leaves in three parts, and a server that fails once after every step of it: each step is a new beginning, and the pause does not grow (533).
// One that is down is left in peace, ever longer
static void stumbles(void) {
    WAIT(settled(), 20);
    clear_several();
    LOCKED(S.stumbles = true);
    const double t = now_s();
    send_several(2970, 0, false);
    WAIT(M.sent_ok + M.sent_bad, 100);
    LOCKED((S.stumbles = S.stumble = false));
    CHECK((M.sent_ok == 1 && each(1, 1, 1, 1) && now_s() - t < 22) || (printf("    it took %.0f s\n", now_s() - t), false));
    WAIT(settled(), 40);
    LOCKED(S.down = 1000000);
    post(2971, "Waits long", "you@x.ge", NULL, false);
    const int asked = LOCKED(S.requests);
    wait_ms(14000);
    CHECK(LOCKED(S.requests) - asked < 40 || (printf("    asked %d times in 14 s\n", LOCKED(S.requests) - asked), false));
    LOCKED(S.down = 0);
    engine_sync();
    WAIT(settled(), 20);
}
static SMail *letter_there(const char *subject) { for (int i = S.n; i-- > 0;) if (str_eq(S.mail[i].subject, subject)) return &S.mail[i]; return NULL; } // the newest, dead or not. Under S.mu
static void send_marked(int temp, const char *mark, const char *subject) {
    Draft *d = xcalloc(1, sizeof *d);
    d->id = temp; d->account = id; d->mark = xstrdup(mark);
    d->subject = xstrdup(subject); d->text = xstrdup("x"); d->plain = true;
    vec_push(&d->to, ((Addr){NULL, xstrdup("you@x.ge")}));
    Op *o = op_new(OP_SEND, id);
    o->draft = d; o->temp = temp;
    engine_push(o);
}
// In doubt, and then the server has sent it after all. The person says that it has arrived: the letter is there already, and the older version of its draft goes,
// though the op that knew it ended long ago (528)
static void versions_left(void) {
    extern atomic_int jmap_settle;
    static const char *const NAME = "7766554433221100aabbccdd";
    jmap_settle = 1;
    for (int run = 0; run < 2; run++) {
        WAIT(settled(), 20);
        pthread_mutex_lock(&S.mu);
        for (int i = 0; i < S.n; i++) if (str_eq(S.mail[i].subject, "Refused") && !S.mail[i].dead) S.mail[i].dead = true, S.mail[i].changed = ++S.state;
        pthread_mutex_unlock(&S.mu);
        const int temp = 2980 + 10 * run;
        char subject[30];
        snprintf(subject, sizeof subject, "Left over %d", run);
        push_named(temp, NAME, NULL, "<p>an older version</p>");
        WAIT(settled() && LOCKED(on_server("Refused")) == 1, 10);
        M.sent_ok = M.sent_bad = in_doubt = 0;
        LOCKED(S.lose_answer = S.no_record = true);
        send_marked(temp + 1, NAME, subject);
        WAIT(in_doubt == 1, 30);
        WAIT(settled() && LOCKED(on_server(subject)) == 0, 20);
        LOCKED(({ SMail *was = letter_there(subject), *m; char mid[80]; snprintf(mid, sizeof mid, "%s", was->mid); m = new_mail(subject, mid); m->draft = false; 0; }));
        if (run) LOCKED(S.down = 1000000);
        Draft *d = xcalloc(1, sizeof *d);
        d->id = temp + 1; d->account = id; d->mark = xstrdup(NAME); d->send_at = 1700000000;
        d->subject = xstrdup(subject); d->text = xstrdup("x"); d->plain = true;
        vec_push(&d->to, ((Addr){NULL, xstrdup("you@x.ge")}));
        Op *o = op_new(OP_FILED, id);
        o->draft = d; o->temp = temp + 1;
        M.sent_ok = 0;
        engine_push(o);
        if (run) { wait_ms(50); again(); LOCKED(S.down = 0); engine_sync(); }
        WAIT(M.sent_ok == 1 && settled(), 20);
        CHECK((LOCKED(on_server(subject)) == 1 && LOCKED(on_server("Refused")) == 0) || (printf("    run %d: %d in Sent, %d older ones\n", run, LOCKED(on_server(subject)), LOCKED(on_server("Refused"))), false));
        engine_finished_gone(id, temp + 1);
    }
}
// In doubt, its draft is deleted, and in that moment the power goes: what was only written, and not brought to the disk, is gone with it. Then the server has sent
// the letter after all. The next run has to know that it was in doubt, for nothing of it lies in Sent (554)
static void doubt_cut(void) {
    extern atomic_int jmap_settle;
    jmap_settle = 1;
    for (int k = 0; k < 3; k++) {
        WAIT(settled(), 20);
        const int temp = 3000 + k;
        char subject[30], what[60], log[1100];
        snprintf(subject, sizeof subject, "Cut %d", k); snprintf(what, sizeof what, "you@x.ge %s;", subject);
        in_doubt = 0;
        LOCKED(S.lose_answer = S.no_record = true);
        post(temp, subject, "you@x.ge", NULL, false);
        WAIT(!LOCKED(S.lose_answer), 10);
        LOCKED(S.cut_when_gone = letter_there(subject)->id);
        for (double end = now_s() + 15; now_s() < end && !dead();) usleep(1000); // the interface hears nothing in time
        CHECK(dead());
        engine_stop(); model_clear(); loop_step(0);
        snprintf(log, sizeof log, "%s/local.log", dir_data());
        const int fd = open(log, O_RDWR);
        struct stat st;
        CHECK(fd >= 0 && !fstat(fd, &st));
        atomic_store(&writes_left, -1);
        for (off_t at = atomic_load(&log_sure); at < st.st_size;) { static const char none[4096]; const size_t n = MIN(sizeof none, (size_t)(st.st_size - at)); CHECK(syscall(SYS_pwrite64, fd, none, n, at) == (ssize_t)n); at += (off_t)n; }
        close(fd);
        LOCKED(({ snprintf(S.sub[S.submissions].email, sizeof S.sub[0].email, "e%d", letter_there(subject)->id); snprintf(S.sub[S.submissions].status, sizeof S.sub[0].status, "%s", "\"you@x.ge\":{\"delivered\":\"queued\"}"); S.submissions++; }));
        const int note = LOCKED(S.submissions) - 1;
        in_doubt = M.sent_ok = 0;
        engine_start(); engine_sync();
        WAIT(settled(), 30);
        wait_ms(50);
        CHECK((given(what) == 1 && (in_doubt || LOCKED(on_server(subject)) == 1)) || (printf("    given %d, there %d, doubt %d, ok %d\n", given(what), LOCKED(on_server(subject)), in_doubt, M.sent_ok), false));
        engine_finished_gone(id, temp);
        // Where the doubt had been written down nobody asks for that note, which is ours by hand: it would take a place in the list from the tests after this one
        for (int i = 0; i < 40 && !LOCKED(S.sub_gone[note]); i++) engine_sync(), wait_ms(50);
        LOCKED(S.sub_gone[note] = true);
    }
    // Who is told that it is in doubt may send it again at once, while the server is still busy with the old one: that order is over by then, whatever ends the program
    in_doubt = 0;
    LOCKED(S.lose_answer = S.no_record = true);
    atomic_store(&S.slow_gone, 1500);
    post(3010, "Told", "you@x.ge", NULL, false);
    WAIT(in_doubt, 20);
    wait_ms(50);
    atomic_store(&writes_left, 0);
    engine_stop(); model_clear(); loop_step(0);
    atomic_store(&writes_left, -1);
    atomic_store(&S.slow_gone, 0);
    outgoing.n = 0;
    engine_start(); engine_sync();
    WAIT(settled(), 30);
    CHECK(!outgoing.n && given("you@x.ge Told;") == 1);
    WAIT(!LOCKED(on_server("Told")), 10); // and its draft goes all the same
    engine_finished_gone(id, 3010);
}
// Three small ones about the end of a run. The finished message of an encrypted letter is on the disk at once, though the worker waits for the server (561). An order
// to delete what never came to be, and one to take back what is nowhere any more, end in silence (563, 559)
static int only_draft(const char *subject);
static int lies_open(const char *dir, const char *what) { // in how many files below it these words stand in clear
    int n = 0;
    DIR *d = opendir(dir);
    for (struct dirent *e; d && (e = readdir(d));) {
        char p[1400];
        struct stat st;
        Buf b = {0};
        snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
        if (*e->d_name == '.' || lstat(p, &st)) continue;
        if (S_ISDIR(st.st_mode)) n += lies_open(p, what);
        else if (S_ISREG(st.st_mode) && read_file(p, &b) && b.n && memmem(b.p, b.n, what, strlen(what))) n++;
        buf_free(&b);
    }
    if (d) closedir(d);
    return n;
}
// A file that is only in memory, for it was brought back once before, is on the disk soon after Send, though the worker waits for the server: taken back, and with the
// program killed, the letter finds it. Sealed, each once, and who sends does not wait for it, however large it is (572)
static void only_in_memory(void) {
    WAIT(settled(), 20);
    static const char WORDS[] = "ONLY-IN-MEMORY", LETTER[] = "0123456789abc572";
    Buf coded = {0}, there = {0};
    base64_encode(WORDS, 12, false, &coded); // of whole threes: so it would stand in any JSON
    for (int k = 0; k < 2; k++) {
        const size_t large = k ? 30 << 20 : sizeof WORDS - 1;
        char name[64], key[80];
        const int had = whole_ones(name);
        atomic_store(&S.slow, 12000);
        push_draft(3110 + k, 0, NULL, "<p>slow</p>");
        wait_ms(300);
        Draft *d = xcalloc(1, sizeof *d);
        d->id = 3600 + k; d->account = id; d->encrypt = true; d->rev = 7 + k;
        snprintf(d->letter, sizeof d->letter, "%s", LETTER);
        d->subject = xstrdup("Sealed"); d->text = xstrdup("x"); d->plain = true;
        vec_push(&d->to, ((Addr){NULL, xstrdup("you@x.ge")}));
        OutFile f = {.name = xstrdup("a.txt"), .type = xstrdup("text/plain"), .size = large};
        while (f.data.n < large) buf_add(&f.data, WORDS, MIN(sizeof WORDS - 1, large - f.data.n));
        vec_push(&d->files, f);
        Op *o = op_new(OP_SEND, id);
        o->draft = d; o->temp = 3610 + k;
        o->json = xstrdup("From: me@x.ge\r\nTo: you@x.ge\r\nSubject: Sealed\r\nMessage-ID: <memory@x.ge>\r\nContent-Type: multipart/encrypted; protocol=\"application/pgp-encrypted\"\r\n\r\nwEwDAAAx\r\n");
        const double t = now_s();
        engine_push(o);
        const double took = now_s() - t;
        CHECK(took < .5 || (printf("    the order took %.0f ms\n", took * 1000), false));
        for (double end = now_s() + 10; now_s() < end && whole_ones(name) != had + 3;) wait_ms(50); // the worker is held up for longer
        CHECK(whole_ones(name) == had + 3 || (printf("    %d files instead of %d\n", whole_ones(name), had + 3), false)); // the draft's, the finished message, and this one
        kept_back_name(LETTER, 7 + k, 0, key);
        CHECK(jmap_kept_get(key, &there) && there.n == large && !memcmp(there.p, WORDS, sizeof WORDS - 1));
        buf_free(&there);
        CHECK(!lies_open(dir_data(), WORDS) && !lies_open(dir_data(), coded.p) && !lies_open(dir_cache(), WORDS) && !lies_open(dir_cache(), coded.p));
        char plain[1200];
        snprintf(plain, sizeof plain, "%s/plain", dir_data());
        write_file(plain, WORDS, strlen(WORDS), 0600);
        CHECK(lies_open(dir_data(), WORDS) == 1); // it would be seen
        unlink(plain);
        Op *back = op_new(OP_UNSEND, id);
        back->temp = 3610 + k;
        engine_push(back);
        atomic_store(&S.slow, 0);
        WAIT(settled(), 30);
        CHECK(jmap_kept_has(key)); // until the composer has its own
        engine_back_gone(LETTER, 7 + k, 1);
        CHECK(!jmap_kept_has(key) && (whole_ones(name) == had || (printf("    %d files are left, there were %d\n", whole_ones(name), had), false)));
    }
    buf_free(&coded);
}
// The server has forgotten the upload between the two steps of a finished letter: it goes up once more, and the letter goes, once. A server that never knows it does not
// get it for ever: then it is said (571)
static void upload_forgotten(void) {
    for (int k = 1; k < 4; k += 2) {
        WAIT(settled(), 20);
        M.sent_ok = M.sent_bad = 0;
        const int went = LOCKED(S.submissions);
        LOCKED(S.forget_import = k);
        push_secret(OP_SEND, 3120 + k, 0, true, "From: me@x.ge\r\nTo: you@x.ge\r\nSubject: Sealed\r\nMessage-ID: <forgot@x.ge>\r\nContent-Type: multipart/encrypted; protocol=\"application/pgp-encrypted\"\r\n\r\nwEwDAAAx\r\n");
        WAIT(M.sent_ok + M.sent_bad, 20);
        CHECK((k == 1 ? M.sent_ok == 1 && LOCKED(S.submissions) == went + 1 : M.sent_bad == 1 && LOCKED(S.submissions) == went && LOCKED(S.forget_import) == 1) || (printf("    forgotten %d times: ok %d, bad %d: %s\n", k, M.sent_ok, M.sent_bad, M.why), false));
        LOCKED(S.forget_import = 0);
    }
}
static void small_ends(void) {
    only_in_memory();
    upload_forgotten();
    WAIT(settled(), 20);
    char name[64];
    const int had = whole_ones(name);
    atomic_store(&S.slow, 2500);
    push_draft(3100, 0, NULL, "<p>slow</p>");
    wait_ms(300);
    M.sent_ok = 0;
    push_secret(OP_SEND, 3101, 0, true, "From: me@x.ge\r\nTo: you@x.ge\r\nSubject: Sealed\r\nMessage-ID: <soon@x.ge>\r\nContent-Type: multipart/encrypted; protocol=\"application/pgp-encrypted\"\r\n\r\nwEwDAAAx\r\n");
    wait_ms(700);
    CHECK(whole_ones(name) == had + 3 && !M.sent_ok); // the file of the draft, this one, and its own
    atomic_store(&S.slow, 0);
    WAIT(M.sent_ok == 1 && settled(), 30);
    CHECK(whole_ones(name) == had); // and nothing is left of it
    // Again, and the program is killed meanwhile: it goes at the next start
    LOCKED(S.down = 1000000);
    push_secret(OP_SEND, 3102, 0, true, "From: me@x.ge\r\nTo: you@x.ge\r\nSubject: Sealed\r\nMessage-ID: <sooner@x.ge>\r\nContent-Type: multipart/encrypted; protocol=\"application/pgp-encrypted\"\r\n\r\nwEwDAAAx\r\n");
    wait_ms(200);
    atomic_store(&writes_left, 0);
    engine_stop(); model_clear(); loop_step(0);
    atomic_store(&writes_left, -1);
    M.sent_ok = M.sent_bad = 0;
    LOCKED(S.down = 0);
    engine_start();
    WAIT(M.sent_ok + M.sent_bad, 20);
    CHECK(M.sent_ok == 1);
    WAIT(settled(), 20);
    again();
    M.failed = 0;
    const int before = only_draft("Kept draft");
    push_draft(3103, 0, NULL, "<p>there</p>");
    WAIT(settled() && only_draft("Kept draft") != before, 10);
    char jid[20];
    snprintf(jid, sizeof jid, "e%d", only_draft("Kept draft"));
    Op *o = on_mail(OP_DESTROY, "#99887");
    op_id(o, &o->jids, &o->n, id, jid); // one that is there goes with it
    engine_push(o);
    o = op_new(OP_UNSEND, id);
    o->temp = 99886;
    engine_push(o);
    WAIT(settled(), 20);
    wait_ms(100);
    CHECK((!M.failed && LOCKED(S.mail[atoi(jid + 1) - 1].dead)) || (printf("    failed %d: %s\n", M.failed, M.why), false));
    pthread_mutex_lock(&S.mu);
    for (int i = 0; i < S.n; i++) if (str_eq(S.mail[i].subject, "Kept draft") && !S.mail[i].dead) S.mail[i].dead = true, S.mail[i].changed = ++S.state; // the next test has some of the same name
    pthread_mutex_unlock(&S.mu);
}
// Undo and the worker: who comes first has the letter, and the interface knows at once which of the two (522, 527). The worker is busy with
// something slow meanwhile, or right at this letter; the order itself comes later, for the disk is slow
static void undone_in_time(void) {
    WAIT(settled(), 20);
    int temp = 5000, back = 0, late = 0;
    for (int when = 0; when <= 200; when += 4) {
        char subject[40], what[60];
        snprintf(subject, sizeof subject, "Undone %d", when);
        snprintf(what, sizeof what, "you@x.ge %s;", subject);
        atomic_store(&S.slow_letter, 40);
        post(++temp, "The first", "you@x.ge", NULL, false);
        post(++temp, subject, "you@x.ge", NULL, false);
        wait_ms(when);
        M.sent_ok = M.sent_bad = 0;
        const TakenBack how = given(what) ? TAKEN_TOO_LATE : engine_take_back(id, temp);
        if (how == TAKEN) {
            CHECK(!engine_on_the_way(id, temp));
            wait_ms(30);
            Op *o = op_new(OP_UNSEND, id);
            o->temp = temp;
            engine_push(o);
        }
        WAIT(settled(), 20);
        wait_ms(20);
        CHECK((given(what) == (how != TAKEN) && LOCKED(on_server(subject)) == (how != TAKEN)) || (printf("    after %d ms: %d, %d went, %d there\n", when, how, given(what), LOCKED(on_server(subject))), false));
        back += how == TAKEN, late += how != TAKEN;
    }
    atomic_store(&S.slow_letter, 0);
    CHECK((back > 5 && late > 2) || (printf("    %d taken back, %d too late\n", back, late), false));
    // The answer to its way among the drafts was lost, and then it is taken back: what lies there goes, a moment later (528)
    LOCKED(S.lose_import_at = 1);
    clear_several();
    const int imports = LOCKED(S.imports);
    LOCKED(S.lose_import_at = 1);
    send_several(++temp, 0, false);
    WAIT(LOCKED(S.imports) > imports, 20);
    if (engine_take_back(id, temp) == TAKEN) {
        Op *u = op_new(OP_UNSEND, id);
        u->temp = temp;
        engine_push(u);
        WAIT(!lies(false), 30);
        CHECK(each(0, 0, 0, 0));
    } else CHECK(!"it was not to be begun yet");
    WAIT(settled(), 20);
    // The run ended when the outbox had written it down, and the order was not on the disk: the next one waits for the order
    LOCKED(S.down = 1000000);
    post(undone_temp = ++temp, "Undone at last", "you@x.ge", NULL, false);
    wait_ms(50);
    again();
    LOCKED(S.down = 0);
    engine_sync();
    wait_ms(700);
    CHECK(!given("you@x.ge Undone at last;"));
    Op *o = op_new(OP_UNSEND, id);
    o->temp = temp;
    engine_push(o);
    WAIT(settled(), 20);
    CHECK(!given("you@x.ge Undone at last;") && LOCKED(on_server("Undone at last")) == 0);
    undone_temp = 0;
}
// Taken back while the server makes it, the answer comes, and the program ends after any one of the writes that follow: the letter does not go, and nothing of it stays
// among the drafts. Its Message-ID is that of a letter, without the mark, so nobody would find it again (576)
static void undone_and_cut(void) {
    extern atomic_int jmap_settle;
    const int settle = atomic_exchange(&jmap_settle, 1);
    int temp = 5600, made = 0, k = 0;
    for (bool through = false; !through && k < 30; k++) {
        WAIT(settled(), 20);
        char subject[40], what[60];
        snprintf(subject, sizeof subject, "Cut back %d", k);
        snprintf(what, sizeof what, "you@x.ge %s;", subject);
        atomic_store(&S.slow_letter, 200);
        post(++temp, subject, "you@x.ge", NULL, false);
        wait_ms(80);
        CHECK(engine_take_back(id, temp) == TAKEN);
        Op *o = op_new(OP_UNSEND, id);
        o->temp = temp;
        engine_push(o);
        atomic_store(&writes_left, k);
        for (double end = now_s() + 5; now_s() < end && !dead() && !settled();) loop_step(.001);
        through = !dead();
        if (!through) { engine_stop(); model_clear(); loop_step(0); }
        atomic_store(&writes_left, -1);
        atomic_store(&S.slow_letter, 0);
        made += LOCKED(letter_there(subject) != NULL);
        if (!through) { engine_start(); engine_sync(); }
        WAIT(settled(), 30);
        for (double end = now_s() + 12; now_s() < end && LOCKED(on_server(subject));) loop_step(.01);
        CHECK((!given(what) && !LOCKED(on_server(subject))) || (printf("    ended after write %d: %d went, %d there\n", k, given(what), LOCKED(on_server(subject))), false));
    }
    CHECK((k > 3 && k < 30 && made > 2) || (printf("    %d ways, %d made\n", k, made), false));
    jmap_settle = settle;
}
// A letter has come to an end, whichever, and the power goes a moment later. What is not synced yet may be there or not, each record for itself, a later one without an
// earlier one: whatever is left, one that did not go still waits, or the outbox has it as failed or taken back. Without order, news and reason it would count as sent.
// One that went is never called failed, and does not go again (578)
static int cut_after; // so many writes after the news
static void cut_soon(void) { atomic_store(&writes_left, cut_after); }
static void any_record_lost(void) {
    enum { REFUSED, FILED, DOUBT, PART_IN_DOUBT, BACK, GONE, GONE_IN_PARTS, WAYS };
    static const char *const WAY[] = {"refused", "filed", "doubt", "part in doubt", "taken back", "gone", "gone in parts"};
    extern atomic_int jmap_settle;
    const int settle = atomic_exchange(&jmap_settle, 1);
    char log[1100];
    int temp = 5700;
    for (int way = 0; way < WAYS; way++) for (cut_after = 0; cut_after < 4; cut_after++) for (int mask = 0, n = 1; mask < 1 << n; mask++) { // the last: when all is written
        WAIT(settled(), 20);
        LOCKED(S.down = 1000000);
        clear_several();
        LOCKED((S.lose_answer = S.no_record = false, S.no_record_at = 0));
        outbox_kept = ++temp;
        engine_save_blob("outbox", "waits");
        CHECK(mail_to_disk());
        again(); // without a connection nothing is begun
        char subject[40], what[60];
        snprintf(subject, sizeof subject, "Record %d %d", way, mask);
        snprintf(what, sizeof what, "you@x.ge %s;", subject);
        if (way == REFUSED || way == FILED) push_secret(way == FILED ? OP_FILED : OP_SEND, temp, 0, true, NULL); // it cannot go: there is no finished message
        else if (way == PART_IN_DOUBT || way == GONE_IN_PARTS) send_several(temp, 0, false);
        else post(temp, subject, "you@x.ge", NULL, false);
        if (way == PART_IN_DOUBT) LOCKED((S.sendings = 0, S.no_record_at = 2));
        if (way == DOUBT) LOCKED(S.lose_answer = S.no_record = true);
        wait_ms(20);
        CHECK(mail_to_disk());
        snprintf(log, sizeof log, "%s/local.log", dir_data());
        const long from = atomic_load(&log_end);
        M.sent_ok = M.sent_bad = 0;
        at_news = cut_after < 3 ? cut_soon : NULL;
        if (way == BACK) { // as mail_unsend: first the outbox, then the order
            CHECK(engine_take_back(id, temp) == TAKEN);
            if (cut_after < 3) atomic_store(&writes_left, cut_after + 2); // these two are written
            engine_save_blob("outbox", "undone");
            Op *o = op_new(OP_UNSEND, id);
            o->temp = temp;
            engine_push(o);
        } else {
            LOCKED(S.down = 0);
            engine_sync();
            WAIT(M.sent_bad + M.sent_ok, 40);
        }
        wait_ms(20);
        const long sure = MAX(from, atomic_load(&log_sure));
        atomic_store(&writes_left, 0);
        at_news = NULL;
        engine_stop(); model_clear(); loop_step(0);
        Buf f = {0};
        CHECK(read_file(log, &f));
        long at[7];
        n = 0;
        for (long p = sure; p + 28 < (long)f.n && !memcmp(f.p + p, "FRAM", 4) && n < 6;) { u32 len; memcpy(&len, f.p + p + 4, 4); at[n++] = p; at[n] = p += 28 + (long)len + 16; }
        atomic_store(&writes_left, -1);
        const int fd = open(log, O_RDWR);
        for (int i = 0; i < n; i++) if (!(mask >> i & 1)) { const size_t len = (size_t)(at[i + 1] - at[i]) - 28; char *none = xcalloc(1, len); CHECK(syscall(SYS_pwrite64, fd, none, len, at[i] + 28) == (ssize_t)len); free(none); } // its head is there: without that the reading ends, and all after it is lost as well
        close(fd);
        buf_free(&f);
        if (getenv("VERBOSE") && !mask) printf("    %s, %d writes later: %d records\n", WAY[way], cut_after, n);
        LOCKED(S.down = 0);
        M.sent_ok = M.sent_bad = 0;
        engine_start(); engine_sync();
        WAIT(settled(), 40);
        wait_ms(20);
        char *is = engine_load_blob("outbox");
        const bool went = way == GONE || way == GONE_IN_PARTS, back = way == BACK;
        const int times = way == PART_IN_DOUBT || way == GONE_IN_PARTS ? each(1, 1, 1, 1) : given(what);
        const bool pressed = back && (sure > from || mask & 3); // else both are lost, the word and the order: it goes, as if nobody had pressed Undo
        const bool known = went ? !str_eq(is, "failed") : back && !pressed ? times == 1 : str_eq(is, "failed") || (back && str_eq(is, "undone"));
        CHECK((known && times == (way != REFUSED && way != FILED && !pressed)) || (printf("    %s, %d: %d records, of which these stay: %x. The outbox: %s, told %d and %d, went %d\n", WAY[way], cut_after, n, (unsigned)mask, is ? is : "-", M.sent_bad, M.sent_ok, times), false));
        free(is);
    }
    outbox_kept = 0;
    clear_several();
    jmap_settle = settle;
}
// The same letters, and the program is killed between the news and the forgetting of the order. The next run has no line: the news is told, and the order is over. Else it
// would go by itself later while the outbox calls it failed, or stand there twice when it is sent again (585)
static void told_and_ordered(void) {
    int temp = 5900, both = 0;
    for (int way = 0; way < 2; way++) for (int k = 1; k < 12; k++) {
        WAIT(settled(), 20);
        LOCKED(S.down = 1000000);
        outbox_kept = ++temp;
        engine_save_blob("outbox", "waits");
        CHECK(mail_to_disk());
        again();
        if (way) post(temp, "Told in doubt", "you@x.ge", NULL, false); else push_secret(OP_SEND, temp, 0, true, NULL);
        wait_ms(20);
        CHECK(mail_to_disk());
        LOCKED((S.down = 0, S.lose_answer = S.no_record = way));
        M.sent_ok = M.sent_bad = 0;
        atomic_store(&writes_left, way ? k + 4 : k);
        engine_sync();
        for (double end = now_s() + 8; now_s() < end && !dead() && !M.sent_bad;) loop_step(.001);
        wait_ms(20);
        const bool cut = dead();
        atomic_store(&writes_left, 0);
        engine_stop(); model_clear(); loop_step(0);
        atomic_store(&writes_left, -1);
        LOCKED((S.down = 1000000, S.lose_answer = S.no_record = false));
        M.sent_ok = M.sent_bad = outgoing.n = 0;
        engine_start(); engine_sync();
        wait_ms(300);
        char *is = engine_load_blob("outbox");
        CHECK(!(str_eq(is, "failed") && outgoing.n) || (printf("    %s, killed after write %d: failed, and %d wait to go\n", way ? "in doubt" : "refused", k, outgoing.n), false));
        both += cut && str_eq(is, "failed") && M.sent_bad;
        free(is);
        outbox_kept = 0;
        LOCKED(S.down = 0);
        engine_sync();
        WAIT(settled(), 30);
        if (!cut) break;
    }
    CHECK(both > 1 || (printf("    only %d times told by the next run\n", both), false));
}
// "Not now", says the server when an older version or a copy for Bcc is to be deleted: it goes later, also after a restart. The letter does not wait for that (520)
static void deleted_later(void) {
    WAIT(settled(), 20);
    for (int way = 0; way < 4; way++) {
        clear_several();
        LOCKED((S.no_deleting = 1000, S.deny_whole = way & 1));
        send_several(2900 + way, 0, false);
        WAIT(M.sent_ok + M.sent_bad, 20);
        CHECK(M.sent_ok == 1 && each(1, 1, 1, 1) && lies(false) == 3);
        if (way > 1) again();
        LOCKED(S.no_deleting = 0);
        WAIT(lies(false) == 1 && !lies(true), 30);
        WAIT(settled(), 10);
    }
    // In doubt, and its draft could not be deleted. "Let it be" after a new start: the letter lies in Sent, and stays there
    clear_several();
    in_doubt = 0;
    LOCKED((S.no_deleting = 1000, S.deny_whole = false, S.no_record_at = 1));
    send_several(2940, 0, false);
    WAIT(in_doubt == 1, 30);
    WAIT(settled(), 20);
    LOCKED(S.down = 1000000);
    M.sent_ok = M.sent_bad = 0;
    push_secret(OP_FILED, 2940, 2940, true, NULL);
    wait_ms(50);
    again();
    LOCKED((S.no_deleting = 0, S.down = 0));
    engine_sync();
    WAIT(M.sent_ok + M.sent_bad, 40);
    WAIT(settled() && !lies(true), 30);
    wait_ms(5000); // the leftovers go after 3 seconds
    CHECK((M.sent_ok == 1 && each(1, 1, 1, 1) && lies(false) == 1 && !lies(true)) || (printf("    let be: %d lie there, %d of them drafts or copies\n", lies(false), lies(true)), false));
    engine_finished_gone(id, 2940);
    // One that was to be deleted has become the letter in Sent meanwhile, by another computer: it stays there (538)
    clear_several();
    LOCKED((S.no_deleting = 1000, S.deny_whole = false));
    send_several(2941, 0, false);
    WAIT(M.sent_ok + M.sent_bad, 20);
    CHECK(M.sent_ok == 1 && lies(false) == 3);
    pthread_mutex_lock(&S.mu);
    for (int i = 0, one = 0; i < S.n && !one; i++) if (!S.mail[i].dead && S.mail[i].part && str_eq(S.mail[i].mid, "several@x.ge")) one = 1, S.mail[i].part = 0, S.mail[i].draft = false, S.mail[i].changed = ++S.state;
    S.no_deleting = 0;
    pthread_mutex_unlock(&S.mu);
    WAIT(lies(false) == 2 && !lies(true), 30);
    wait_ms(4000);
    CHECK(lies(false) == 2 && !lies(true));
    // It lies in Sent, for it went out in an earlier life of the program that a full disk kept no note of, and once more among the drafts:
    // it does not go again, and the draft goes (516)
    clear_several();
    LOCKED(S.lose_import_at = 1);
    send_several(2950, 0, false);
    WAIT(LOCKED(S.imports) >= 1, 20);
    pthread_mutex_lock(&S.mu);
    for (int i = S.n; i-- > 0;) if (!S.mail[i].dead && str_eq(S.mail[i].mid, "several@x.ge")) S.mail[i].made = S.mail[i].changed = ++S.state;
    new_mail("Sealed", "several@x.ge")->made = -1;
    pthread_mutex_unlock(&S.mu);
    WAIT(M.sent_ok + M.sent_bad, 30);
    WAIT(lies(false) == 1 && !lies(true), 30); // the draft a moment later
    CHECK(M.sent_ok == 1 && each(0, 0, 1, 1));
}
static void in_several(void) {
    extern atomic_int jmap_settle, jmap_pause, jmap_patience;
    WAIT(settled(), 20);
    jmap_settle = 1;
    int temp = 1500;
    for (int at = 0; at <= 3; at++) for (int what = 0; what < (at ? 2 : 1); what++) { // the answer is lost, to the sending of each or to its import
        clear_several();
        if (what) S.lose_import_at = at; else S.lose_at = at;
        send_several(++temp, 0, false);
        WAIT(M.sent_ok + M.sent_bad, 30);
        WAIT(settled(), 10);
        CHECK(M.sent_ok == 1 && !*M.why && each(1, 1, 1, 1) && lies(false) == 1 && !lies(true) && in_parts.begun == temp && !in_parts.partly);
    }
    for (int at = 1; at <= 3; at++) for (int run = 0; run < 2; run++) { // it went, and nobody knows: the others get theirs. Sent again only to whom it is about, also after a restart, and also when the outbox gives an order that knows nothing of it
        clear_several();
        S.no_record_at = at;
        send_several(++temp, 0, false);
        WAIT(M.sent_ok + M.sent_bad, 30);
        WAIT(settled(), 10);
        CHECK(in_doubt == 1 && each(1, 1, 1, 1) && lies(false) == (at > 1) && !lies(true) && strstr(M.why, "cannot tell whether it arrived"));
        CHECK(in_parts.begun == temp && (at == 1 ? !in_parts.partly && strstr(M.why, "hid@x.ge (and 1 more)") : in_parts.partly == temp && *in_parts.jid && strstr(M.why, at == 2 ? "hid@x.ge" : "den@x.ge")));
        int was = temp;
        if (run) { again(); WAIT(settled(), 20); }
        M.sent_ok = M.sent_bad = in_doubt = 0;
        S.no_record_at = 0;
        send_several(++temp, was, false);
        WAIT(M.sent_ok + M.sent_bad, 30);
        WAIT(settled(), 10);
        CHECK(M.sent_ok == 1 && each(1 + (at == 1), 1 + (at == 1), 1 + (at == 2), 1 + (at == 3)) && lies(false) == 1 && !lies(true));
        if (at > 1) { // the copy for Bcc in doubt is to go again, and the run ends before its message is on the disk: it does not go, and is in doubt as before. That the one for To lies in Sent says nothing about it (532)
            char cmd[1300];
            M.sent_ok = M.sent_bad = in_doubt = 0;
            LOCKED(S.down = 1000000);
            send_several(++temp, was, false);
            wait_ms(50);
            engine_stop(); model_clear(); loop_step(0);
            snprintf(cmd, sizeof cmd, "rm -f '%s/out'/*", dir_data());
            CHECK(system(cmd) == 0);
            LOCKED(S.down = 0);
            engine_start(); engine_sync();
            WAIT(M.sent_ok + M.sent_bad, 30);
            CHECK(M.sent_ok == 0 && M.sent_bad == 1 && each(1, 1, 1 + (at == 2), 1 + (at == 3)) && lies(false) == 1); // refused; that it stays in doubt the outbox knows (test_model, refused_after_doubt)
            WAIT(settled(), 10);
        }
        engine_finished_gone(id, was);
        // What is kept for it is gone: then not again, rather than to everybody
        M.sent_ok = M.sent_bad = in_doubt = 0;
        send_several(++temp, was, false);
        WAIT(M.sent_ok + M.sent_bad, 30);
        CHECK(M.sent_ok == 0 && each(1 + (at == 1), 1 + (at == 1), 1 + (at == 2), 1 + (at == 3)));
    }
    // It has arrived, says the person: the letter goes into Sent, and nothing to anybody
    clear_several();
    S.no_record_at = 1;
    send_several(++temp, 0, false);
    WAIT(in_doubt == 1, 30);
    M.sent_ok = M.sent_bad = 0;
    push_secret(OP_FILED, temp, temp, true, NULL);
    WAIT(M.sent_ok + M.sent_bad, 30);
    CHECK(M.sent_ok == 1 && each(1, 1, 1, 1) && lies(false) == 1 && !lies(true));
    engine_finished_gone(id, temp);
    // One is refused: it is said by name. Nobody in To exists: nothing goes to anybody
    clear_several();
    char *s = several(false), *who = strstr(s, "hid@x.ge\nFrom");
    memcpy(who, "nobody@g", 8);
    push_secret(OP_SEND, ++temp, 0, true, s);
    free(s);
    WAIT(M.sent_ok + M.sent_bad, 30);
    WAIT(settled(), 10);
    CHECK(M.sent_ok == 1 && strstr(M.why, "nobody@g") && each(1, 1, 0, 1) && lies(false) == 1 && !lies(true));
    clear_several();
    send_several(++temp, 0, true);
    WAIT(M.sent_ok + M.sent_bad, 30);
    WAIT(settled(), 10);
    CHECK(M.sent_bad == 1 && !in_doubt && each(0, 0, 0, 0) && !lies(false) && !in_parts.begun);
    // The server wants a pause for one of them. Taking it back comes too late, and the rest goes all the same, after a restart too
    for (int run = 0; run < 2; run++) {
        clear_several();
        jmap_pause = 2;
        LOCKED((S.limits = 3, S.limit_only = "den@x.ge"));
        send_several(++temp, 0, false);
        WAIT(!LOCKED(S.limits) && given("hid@x.ge ") == 1, 20);
        wait_ms(300);
        Op *o = op_new(OP_UNSEND, id);
        o->temp = temp;
        engine_push(o);
        if (run) { again(); WAIT(in_parts.begun == temp, 10); }
        WAIT(M.sent_ok + M.sent_bad, 30);
        WAIT(settled(), 10);
        CHECK(M.sent_ok == 1 && M.failed == 1 && each(1, 1, 1, 1) && lies(false) == 1 && !lies(true));
        LOCKED((S.limits = 0, S.limit_only = NULL));
    }
    jmap_pause = 60;
    // One is in doubt, the last one waits for the server, the program ends, and the finished copies cannot be read any more:
    // it is told, and does not wait for ever for something to keep
    char out[1100], cmd[1300];
    snprintf(out, sizeof out, "%s/out", dir_data());
    clear_several();
    jmap_pause = 2;
    S.no_record_at = 2;
    LOCKED((S.limits = 1000, S.limit_only = "den@x.ge"));
    send_several(++temp, 0, false);
    WAIT(given("hid@x.ge ") == 1, 20);
    wait_ms(3000);
    engine_stop(); model_clear(); loop_step(0);
    snprintf(cmd, sizeof cmd, "rm -f '%s'/*", out);
    CHECK(system(cmd) == 0);
    LOCKED((S.limits = 0, S.limit_only = NULL));
    engine_start();
    WAIT(in_doubt == 1, 20);
    WAIT(settled(), 10);
    CHECK(each(1, 1, 1, 0) && in_parts.partly == temp && strstr(M.why, "a Bcc copy") && strstr(M.why, "Not everybody in Bcc") && lies(false) == 1 && !lies(true));
    engine_finished_gone(id, temp);
    // What is to be kept cannot be written: told all the same, half a minute later, and then nothing can be sent again
    clear_several();
    jmap_pause = 60;
    S.no_record_at = 2;
    snprintf(cmd, sizeof cmd, "chmod 500 '%s'", out);
    CHECK(system(cmd) == 0);
    send_several(++temp, 0, false);
    WAIT(in_doubt == 1, 50);
    CHECK(each(1, 1, 1, 1) && in_parts.partly == temp && strstr(M.why, "hid@x.ge"));
    snprintf(cmd, sizeof cmd, "chmod 700 '%s'", out);
    CHECK(system(cmd) == 0);
    int of = temp;
    M.sent_ok = M.sent_bad = in_doubt = 0; S.no_record_at = 0;
    send_several(++temp, of, false);
    WAIT(M.sent_ok + M.sent_bad, 30);
    CHECK(!M.sent_ok && M.sent_bad == 1 && each(1, 1, 1, 1));
    engine_finished_gone(id, of);
    // To and Cc are in doubt, and at the second try refused for certain: it says who has it already
    clear_several();
    S.no_record_at = 1;
    send_several(++temp, 0, true);
    WAIT(in_doubt == 1, 30);
    of = temp;
    M.sent_ok = M.sent_bad = in_doubt = 0; S.no_record_at = 0;
    send_several(++temp, of, true);
    WAIT(M.sent_ok + M.sent_bad, 30);
    CHECK(M.sent_bad == 1 && !in_doubt && strstr(M.why, "nobody@x.ge") && strstr(M.why, "It went out to hid@x.ge (and 1 more) the first time") && each(0, 0, 1, 1));
    engine_finished_gone(id, of);
    // The same, but the server does not even take the submission: said as well
    clear_several();
    S.no_record_at = 1;
    send_several(++temp, 0, false);
    WAIT(in_doubt == 1, 30);
    of = temp;
    M.sent_ok = M.sent_bad = in_doubt = 0; S.no_record_at = 0;
    jmap_patience = 0;
    LOCKED(S.limit_errors = 1000);
    send_several(++temp, of, false);
    WAIT(M.sent_ok + M.sent_bad, 120); // the pauses between the tries alone may be 30 s, and the machine busy
    LOCKED(S.limit_errors = 0);
    CHECK((M.sent_bad == 1 && !in_doubt && strstr(M.why, "It went out to hid@x.ge (and 1 more) the first time") && each(1, 1, 1, 1)) || (printf("    said: %s\n", M.why), false));
    jmap_patience = 2 * 86400;
    engine_finished_gone(id, of);
    WAIT(settled(), 10);
    // It lies on the disk, goes out, and the disk takes no more notes. Then the copies on the server are the only ones who know,
    // and the program ends before there is room again: nobody gets it twice
    for (int room = 1; room >= 0; room--) {
        clear_several();
        jmap_pause = room ? 1 : 60;
        LOCKED(S.down = 1000000);
        send_several(++temp, 0, false);
        WAIT(mail_kept(), 5);
        atomic_store(&no_space, true);
        LOCKED(S.down = 0);
        engine_sync();
        WAIT(given("den@x.ge ") == 1, 20);
        WAIT(M.sent_ok, 45);
        WAIT(!engine_pending(), 5);
        CHECK(M.sent_ok == 1 && !M.sent_bad && !engine_pending() && lies(false) == 3); // told, but the copies stay as witnesses
        if (room) { atomic_store(&no_space, false); WAIT(lies(false) == 1, 10); continue; } // there is room again in the same run: they go by themselves
        engine_stop(); model_clear(); loop_step(0);
        atomic_store(&no_space, false);
        M.sent_ok = 0;
        engine_start();
        WAIT(M.sent_ok, 20);
        WAIT(settled(), 20);
        CHECK(each(1, 1, 1, 1) && !in_doubt && lies(false) == 1 && !lies(true));
    }
    jmap_pause = 60;
    // One copy is open: then nothing of it leaves
    clear_several();
    s = several(false);
    who = strstr(strstr(s, "wEwDAAA0"), "multipart/encrypted");
    memcpy(who, "multipart/unencrypt", 19);
    push_secret(OP_SEND, ++temp, 0, true, s);
    free(s);
    WAIT(M.sent_ok + M.sent_bad, 30);
    CHECK(M.sent_bad == 1 && each(0, 0, 0, 0) && !lies(false));
    clear_several();
    WAIT(settled(), 10);
}
static bool told_pause(void) { return account_get(id)->error && strstr(account_get(id)->error, "no more letters just now"); }
static void put_off(void) { // "Rate limit exceeded, try again later" is a wait, not a failure
    extern atomic_int jmap_pause, jmap_patience, jmap_settle;
    WAIT(settled(), 5);
    jmap_pause = 1; jmap_settle = 1;
    M.sent_ok = M.sent_bad = 0;
    LOCKED(S.limits = 2);
    post(960, "Patience", "you@x.ge", NULL, true);
    WAIT(told_pause(), 5);
    CHECK(M.sent_ok + M.sent_bad == 0 && engine_pending() == 1 && LOCKED(on_server("Patience")) == 0); // nor does it lie among the sent ones
    LOCKED(S.limits = 2);
    again(); // it goes on waiting, and says so again
    WAIT(told_pause(), 5);
    CHECK(engine_pending() == 1); // it is still counted among what waits
    WAIT(M.last_sent == 960 && M.sent_ok == 1, 15);
    WAIT(settled() && !told_pause(), 5);
    CHECK(M.sent_bad == 0 && given("you@x.ge Patience;") == 1 && LOCKED(on_server("Patience")) == 1 && LOCKED(S.limits) == 0);
    // Only one of two: the other must not get it twice, even when an answer is lost, or the program ends
    M.sent_ok = 0;
    LOCKED((S.limits = 2, S.limit_only = "slow@x.ge"));
    post(961, "Half", "you@x.ge", "slow@x.ge", false);
    WAIT(given("you@x.ge Half;") == 1 && told_pause(), 5);
    CHECK(M.sent_ok + M.sent_bad == 0);
    WAIT(LOCKED(S.limits) == 0, 10);
    LOCKED(S.lose_answer = true);
    WAIT(given("slow@x.ge Half;") == 1, 15);
    again();
    WAIT(M.last_sent == 961 && M.sent_ok == 1, 20);
    WAIT(settled(), 5);
    CHECK(M.sent_bad == 0 && !*M.why && given("you@x.ge Half;") == 1 && given("slow@x.ge Half;") == 1 && LOCKED(on_server("Half")) == 1);
    // Refused as a whole, before it is taken; and one who does not exist, beside one who has to wait
    M.sent_ok = 0;
    LOCKED((S.limit_errors = 2, S.limits = 1, S.limit_only = "slow@x.ge"));
    post(962, "Both", "slow@x.ge", "nobody@x.ge", false);
    WAIT(M.last_sent == 962 && M.sent_ok == 1, 20);
    CHECK(M.sent_bad == 0 && strstr(M.why, "nobody@x.ge") && given("slow@x.ge Both;") == 1);
    WAIT(settled(), 5);
    // Not for ever: then it says why
    jmap_patience = 0;
    LOCKED((S.limits = 1, S.limit_only = NULL));
    post(963, "Enough", "you@x.ge", NULL, false);
    WAIT(M.last_sent == 963 && M.sent_bad == 1, 5);
    CHECK(strstr(M.why, "Rate limit exceeded") && given("Enough;") == 0);
    jmap_patience = 86400; jmap_pause = 60;
    WAIT(settled(), 5);
}
static void withdraw(int temp, const char *jid) {
    Op *o = op_new(OP_WITHDRAW, id);
    o->temp = o->draft_id = temp;
    if (jid) op_id(o, &o->jids, &o->n, id, jid);
    engine_push(o);
}
static void wait_ms(int ms) { for (double end = now_s() + ms / 1e3; now_s() < end;) loop_step(0.005); }
// A draft that is open here is sent by another program: then it is the letter in Sent, and nothing here deletes it any more, whatever is done with the open one (541).
// Before anybody looks, or in the moment between the look and the deleting
static int only_draft(const char *subject) { int at = 0; pthread_mutex_lock(&S.mu); for (int i = 0; i < S.n; i++) if (!S.mail[i].dead && S.mail[i].draft && str_eq(S.mail[i].subject, subject)) at = S.mail[i].id; pthread_mutex_unlock(&S.mu); return at; }
static void sent_elsewhere(void) {
    enum { SAVED, SENT, WITHDRAWN, WAYS };
    WAIT(settled(), 20);
    int temp = 7000;
    for (int way = 0; way < WAYS; way++) for (int when = 0; when < 2; when++) {
        pthread_mutex_lock(&S.mu);
        for (int i = 0; i < S.n; i++) if (str_eq(S.mail[i].subject, "Kept draft") && !S.mail[i].dead) S.mail[i].dead = true, S.mail[i].changed = ++S.state;
        pthread_mutex_unlock(&S.mu);
        M.sent_ok = M.sent_bad = 0;
        push_draft(++temp, 0, NULL, "<p>one</p>");
        WAIT(settled() && only_draft("Kept draft"), 10);
        const int sent = only_draft("Kept draft");
        if (when) LOCKED(S.webmail = sent);
        else LOCKED((S.mail[sent - 1].draft = false, S.mail[sent - 1].changed = ++S.state));
        if (way == SAVED) push_draft(temp, 0, NULL, "<p>one, and more</p>");
        else if (way == SENT) { char s[30]; snprintf(s, sizeof s, "Elsewhere %d", when); post(temp, s, "you@x.ge", NULL, false); WAIT(M.sent_ok + M.sent_bad, 20); }
        else withdraw(temp, NULL);
        WAIT(settled(), 20);
        wait_ms(way == WITHDRAWN ? 200 : 50);
        CHECK((!LOCKED(S.mail[sent - 1].dead) && !LOCKED(S.webmail) && LOCKED(on_server("Kept draft")) == 1 + (way == SAVED)) || (printf("    way %d, %s: the sent one is %s, %d there\n", way, when ? "in between" : "before", LOCKED(S.mail[sent - 1].dead) ? "deleted" : "there", LOCKED(on_server("Kept draft"))), false));
        LOCKED(S.webmail = 0);
    }
    // Nobody could look: the old version is not deleted unseen, but a little later
    pthread_mutex_lock(&S.mu);
    for (int i = 0; i < S.n; i++) if (str_eq(S.mail[i].subject, "Kept draft") && !S.mail[i].dead) S.mail[i].dead = true, S.mail[i].changed = ++S.state;
    pthread_mutex_unlock(&S.mu);
    push_draft(++temp, 0, NULL, "<p>one</p>");
    WAIT(settled() && LOCKED(on_server("Kept draft")) == 1, 10);
    LOCKED(S.no_look = 1000);
    push_draft(temp, 0, NULL, "<p>one, and more</p>");
    WAIT(settled(), 20);
    wait_ms(100);
    CHECK(LOCKED(on_server("Kept draft")) == 2);
    LOCKED(S.no_look = 0);
    WAIT(LOCKED(on_server("Kept draft")) == 1, 30);
    pthread_mutex_lock(&S.mu); // the next test has some of the same name
    for (int i = 0; i < S.n; i++) if (str_eq(S.mail[i].subject, "Kept draft") && !S.mail[i].dead) S.mail[i].dead = true, S.mail[i].changed = ++S.state;
    pthread_mutex_unlock(&S.mu);
    engine_sync();
    WAIT(settled() && !by_subject(id, "Kept draft"), 10);
}
// Encrypt is switched on, and the server does not delete the open version, however often it is asked: it is said, in each run, and tried until it is gone (550)
static bool open_said(void) { const Account *a = account_get(id); return a->error && strstr(a->error, "unencrypted copy"); }
static void never_deleted(void) {
    WAIT(settled(), 20);
    // It is gone at once, and is looked for a second time some seconds later. The server errs five times before the first look and once before the second: that is no reason to call (568)
    pthread_mutex_lock(&S.mu);
    for (int i = 0; i < S.n; i++) if (str_eq(S.mail[i].subject, "Kept draft") && !S.mail[i].dead) S.mail[i].dead = true, S.mail[i].changed = ++S.state;
    pthread_mutex_unlock(&S.mu);
    push_draft(7499, 0, NULL, "<p>open</p>");
    WAIT(settled() && only_draft("Kept draft"), 10);
    char jid[20];
    snprintf(jid, sizeof jid, "e%d", only_draft("Kept draft"));
    LOCKED(S.no_look = 5);
    Op *o = op_new(OP_WITHDRAW, id);
    o->temp = 7499; o->name = xstrdup("0123456789abcdef01234568");
    op_id(o, &o->jids, &o->n, id, jid);
    engine_push(o);
    for (int i = 0; i < 400 && LOCKED(on_server("Kept draft")); i++) engine_sync(), wait_ms(100);
    CHECK(!LOCKED(on_server("Kept draft")) && !LOCKED(S.no_look) && !open_said());
    LOCKED(S.no_look = 1);
    WAIT(!LOCKED(S.no_look), 30);
    wait_ms(300);
    CHECK(!open_said());
    pthread_mutex_lock(&S.mu);
    for (int i = 0; i < S.n; i++) if (str_eq(S.mail[i].subject, "Kept draft") && !S.mail[i].dead) S.mail[i].dead = true, S.mail[i].changed = ++S.state;
    pthread_mutex_unlock(&S.mu);
    push_draft(7500, 0, NULL, "<p>open</p>");
    WAIT(settled() && LOCKED(on_server("Kept draft")) == 1, 10);
    LOCKED((S.no_deleting = 1000000, S.deny_whole = false));
    withdraw(7500, NULL);
    for (int i = 0; i < 400 && !open_said(); i++) engine_sync(), wait_ms(100);
    CHECK(open_said() && LOCKED(on_server("Kept draft")) == 1);
    again(); // it is said again
    for (int i = 0; i < 300 && !open_said(); i++) engine_sync(), wait_ms(100);
    CHECK(open_said() && LOCKED(on_server("Kept draft")) == 1);
    LOCKED(S.no_deleting = 0);
    WAIT(LOCKED(on_server("Kept draft")) == 0, 45);
    wait_ms(200);
    CHECK(!open_said()); // and taken back
    WAIT(settled(), 40);
}
static void taken_back(void) { // Encrypt is switched on while the open draft waits, travels, or has arrived
    extern atomic_int jmap_settle;
    pthread_mutex_lock(&S.mu); // those of the tests before
    for (int i = 0; i < S.n; i++) if (str_eq(S.mail[i].subject, "Kept draft") && !S.mail[i].dead) S.mail[i].dead = true, S.mail[i].changed = ++S.state;
    pthread_mutex_unlock(&S.mu);
    engine_sync();
    WAIT(settled() && !by_subject(id, "Kept draft"), 5);
    int temp = 1000;
    // At any moment of the way
    for (int when = 0; when <= 120; when += 10) {
        atomic_store(&S.slow, 60);
        push_draft(++temp, 0, NULL, "<p>open</p>");
        wait_ms(when);
        withdraw(temp, NULL);
        WAIT(settled(), 10);
        wait_ms(30);
        CHECK(LOCKED(on_server("Kept draft")) == 0 || (printf("    after %d ms\n", when), false));
    }
    // One is there, the newer one is on its way; what is saved after it, under the same name, stays
    push_draft(++temp, 0, NULL, "<p>open</p>");
    WAIT(settled() && LOCKED(on_server("Kept draft")) == 1, 10);
    const char *first = NULL;
    char jid[20];
    for (int i = 0; i < S.n; i++) if (!S.mail[i].dead && str_eq(S.mail[i].subject, "Kept draft")) { snprintf(jid, sizeof jid, "e%d", S.mail[i].id); first = jid; }
    push_draft(temp, 0, NULL, "<p>open, and more</p>");
    wait_ms(20);
    withdraw(temp, first);
    WAIT(settled(), 10);
    CHECK(LOCKED(on_server("Kept draft")) == 0);
    push_draft(temp, 0, NULL, "<p>open</p>");
    wait_ms(20);
    withdraw(temp, NULL);
    push_draft(temp, 0, NULL, "<p>open again</p>");
    WAIT(settled(), 10);
    CHECK(LOCKED(on_server("Kept draft")) == 1);
    withdraw(temp, NULL);
    WAIT(settled(), 10);
    CHECK(LOCKED(on_server("Kept draft")) == 0);
    atomic_store(&S.slow, 0);
    // Without a connection: it never goes out, whether the program goes on or starts anew
    for (int restart = 0; restart < 2; restart++) {
        WAIT(!by_subject(id, "Kept draft"), 5); // the news of the ones before
        LOCKED(S.down = 1000000);
        push_draft(++temp, 0, NULL, "<p>open</p>");
        wait_ms(50);
        if (restart) again();
        withdraw(restart ? 0 : temp, restart ? (char[16]){'#', '1', '0', (char)('0' + (temp / 10) % 10), (char)('0' + temp % 10)} : NULL);
        wait_ms(50);
        if (restart) again();
        CHECK(!by_subject(id, "Kept draft"));
        int made = LOCKED(S.created), up = LOCKED(S.uploads);
        LOCKED(S.down = 0);
        engine_sync();
        WAIT(settled(), 15);
        CHECK(LOCKED(S.created) == made && LOCKED(S.uploads) == up && LOCKED(on_server("Kept draft")) == 0);
    }
    // While its file goes up: that ends, too
    S.slow_file = 60000;
    int made = LOCKED(S.created), up = LOCKED(S.uploads);
    push_draft(++temp, 0, NULL, "<p>open</p>");
    wait_ms(200);
    double t = now_s();
    withdraw(temp, NULL);
    WAIT(settled(), 5);
    CHECK(now_s() - t < 40 && LOCKED(S.created) == made && LOCKED(S.uploads) == up);
    S.slow_file = 0;
    // The answer never came: it is looked for, and found
    LOCKED(S.lose_draft = true);
    push_draft(++temp, 0, NULL, "<p>open</p>");
    WAIT(LOCKED(S.created) == made + 1, 5);
    withdraw(temp, NULL);
    WAIT(LOCKED(on_server("Kept draft")) == 0 && settled(), 15);
    // What is a draft no longer stays, whatever is said about it
    int n = 0;
    LOCKED((new_mail("Not a draft", "nd"), n = S.n));
    char other[20];
    snprintf(other, sizeof other, "e%d", n);
    withdraw(0, other);
    WAIT(settled(), 5);
    CHECK(LOCKED(on_server("Not a draft")) == 1);
}
// The program ended at any moment (kill -9 is a stop without a word to anybody), and the letter comes back with nothing but its mark
static const char *const MARK = "00112233445566778899aabb";
static void push_marked(int temp, const char *mark, const char *text) {
    Draft *d = xcalloc(1, sizeof *d);
    d->id = temp; d->account = id; d->mark = xstrdup(mark);
    d->subject = xstrdup("Marked"); d->html = xstrdup(text);
    vec_push(&d->to, ((Addr){NULL, xstrdup("you@x.ge")}));
    Op *o = op_new(OP_DRAFT, id);
    o->draft = d; o->temp = temp;
    engine_push(o);
}
static void withdraw_marked(int temp, const char *mark) {
    Op *o = op_new(OP_WITHDRAW, id);
    o->temp = temp; o->draft_id = 0;
    o->name = xstrdup(mark);
    engine_push(o);
}
// New mail comes within the usual time, also where nobody tells of it. Nothing else may put that look off
// "Usual" is by the clock, and many threads have a part in it: when the machine is busy one in three may come later. What puts the look off puts it off for all
static void in_time(const char *what, int letters, double most) {
    int late = 0;
    for (int i = 0; i < letters + late && late <= letters / 2; i++) {
        char s[40];
        snprintf(s, sizeof s, "%s %d", what, i);
        double t = now_s();
        LOCKED((new_mail(s, s), 0));
        if (!WAIT(by_subject(id, s), 12)) return;
        t = now_s() - t;
        if (t > most) late++, printf("    %s: %.1f s\n", s, t);
    }
    CHECK(late <= letters / 2);
}
static void comes_in_time(void) {
    extern atomic_int jmap_poll;
    WAIT(settled(), 30);
    jmap_poll = 1;
    // The server has no event source, and each look at the session takes longer than the one before
    engine_stop(); model_clear(); loop_step(0);
    LOCKED(S.no_events = true);
    engine_start();
    WAIT(settled(), 10);
    LOCKED(S.session_ms = 1);
    in_time("Asked for, without an event source", 6, 3.5); // a second, and the look at the session before it
    LOCKED(S.session_ms = 0);
    // It has one, which works for a while and then breaks off for good
    engine_stop(); model_clear(); loop_step(0);
    LOCKED(S.no_events = false);
    engine_start();
    WAIT(settled(), 10);
    wait_ms(300);
    LOCKED(S.event = "A"); // from here on it counts as working, and the regular look is put off by a quarter of an hour
    WAIT(!LOCKED(S.event), 5);
    wait_ms(2500);
    LOCKED(S.no_stream = true);
    in_time("After the push broke off", 4, 3);
    LOCKED(S.session_ms = 1);
    in_time("Later still", 4, 3.5);
    LOCKED(S.session_ms = 0);
    LOCKED(S.no_stream = false);
    jmap_poll = NEVER;
    again();
    WAIT(settled(), 30);
}
static void push_comes_back(void) { // with the line, and not after the long pause that it had come to while there was none
    WAIT(settled(), 30);
    LOCKED(S.no_stream = true);
    wait_ms(20000); // it has tried some times, and would wait more than ten seconds now
    LOCKED(S.down = 1000000);
    engine_sync();
    WAIT(account_get(id)->state != ACC_OK, 10);
    int n = LOCKED(S.streams);
    LOCKED((S.no_stream = false, S.down = 0));
    engine_sync();
    double t = now_s();
    WAIT(settled() && LOCKED(S.streams) > n, 30);
    CHECK(now_s() - t < 5 || (printf("    after %.1f s\n", now_s() - t), false));
}
static bool team(void) { for (int i = 0; i < M.accounts.n; i++) if (M.accounts.v[i]->parent == id) return true; return false; }
static void shared_meanwhile(void) { // nothing pushes that somebody shares something with us, or no longer does: it is looked for, also while the push works
    extern atomic_int jmap_poll;
    jmap_poll = 1;
    again();
    WAIT(settled(), 10);
    wait_ms(300);
    LOCKED(S.event = "A"); // the first word on the stream: from here on it counts as working
    WAIT(!LOCKED(S.event), 5);
    wait_ms(1500);
    LOCKED(S.shares = true);
    WAIT(team(), 5);
    LOCKED(S.shares = false);
    WAIT(!team(), 5);
    wait_ms(500);
    int state = LOCKED(S.sessions), asked = LOCKED(S.requests);
    double from = now_s();
    wait_ms(3000);
    WAIT(LOCKED(S.sessions) - state >= 2, 3);
    CHECK(LOCKED(S.sessions) - state <= 1 + now_s() - from);
    CHECK(LOCKED(S.requests) - asked <= LOCKED(S.sessions) - state + 3); // only that, and not the mail as well
    jmap_poll = NEVER;
}
// What others share is looked for more often while it is on the screen, and at once when it is opened: no server tells of it (399)
static void looked_at(void) {
    extern atomic_int jmap_watch, jmap_poll;
    jmap_poll = 1;
    LOCKED(S.shares = true);
    again();
    WAIT(settled() && team(), 10);
    int shared = 0;
    for (int i = 0; i < account_count(); i++) if (account_at(i)->parent) shared = account_at(i)->id;
    jmap_poll = NEVER;
    engine_sync();
    wait_ms(1000);
    int asked = all_quiet();
    wait_ms(1500);
    CHECK(LOCKED(S.requests) == asked && shared);
    jmap_watch = NEVER;
    engine_watch(shared);
    WAIT(LOCKED(S.requests) > asked, 1); // at once
    engine_watch(id);
    wait_ms(300);
    jmap_watch = 1;
    engine_watch(shared);
    WAIT(LOCKED(S.requests) > asked + 1, 1);
    asked = LOCKED(S.requests);
    double from = now_s();
    wait_ms(3300);
    WAIT(LOCKED(S.requests) - asked >= 2, 3);
    int n = LOCKED(S.requests) - asked;
    CHECK(n <= 2 + now_s() - from || (printf("    asked %d times in %.1f s\n", n, now_s() - from), false));
    engine_watch(id); // our own again: there the server tells
    asked = all_quiet();
    wait_ms(2500);
    CHECK(LOCKED(S.requests) == asked);
    jmap_watch = 12;
    LOCKED(S.shares = false);
    jmap_poll = 1;
    engine_sync();
    WAIT(!team(), 5);
    jmap_poll = NEVER;
}
// Somebody shares only a calendar, but the session names mail and contacts too (Stalwart): that they are refused is no trouble of
// the server, and once the mail is shared as well it comes (434)
static void only_a_calendar(void) {
    extern atomic_int jmap_poll;
    jmap_poll = 1;
    LOCKED(S.denies = "METAC");
    again();
    WAIT(settled() && team(), 10);
    int shared = 0;
    for (int i = 0; i < account_count(); i++) if (account_at(i)->parent) shared = account_at(i)->id;
    #define THEIRS(field) (account_get(shared) ? account_get(shared)->field : 0)
    int seen = 0;
    WAIT(THEIRS(state) == ACC_OK && THEIRS(sync) >= 1, 5);
    for (int i = 0; i < cal_count(); i++) seen += cal_at(i)->account == shared;
    CHECK(seen == 1);
    jmap_poll = NEVER;
    engine_sync();
    int asked = -1;
    for (int i = 0; i < 20 && asked != LOCKED(S.requests); i++) { asked = LOCKED(S.requests); wait_ms(1000); }
    for (int i = 0; i < 25; i++) { wait_ms(100); CHECK(THEIRS(state) == ACC_OK); }
    CHECK(LOCKED(S.requests) - asked <= 2 || (printf("    asked %d times\n", LOCKED(S.requests) - asked), false));
    #define LETTERS ({ int n_ = 0; for (int i_ = 0; i_ < M.emails.n; i_++) n_ += M.emails.v[i_] && M.emails.v[i_]->account == shared; n_; })
    CHECK(!LETTERS && !box_role(shared, ROLE_INBOX));
    LOCKED(S.denies = "A"); // the mail is shared now
    engine_sync();
    WAIT(LETTERS > 0 && box_role(shared, ROLE_INBOX), 5);
    CHECK(THEIRS(state) == ACC_OK);
    LOCKED(S.denies = "MET"); // and no longer
    engine_sync();
    WAIT(!LETTERS && !box_role(shared, ROLE_INBOX), 5);
    CHECK(THEIRS(state) == ACC_OK);
    LOCKED(S.denies = NULL);
    jmap_poll = 1;
    engine_sync();
    WAIT(!team(), 5);
    jmap_poll = NEVER;
}
// A server may answer badly for once: nothing goes for that, of our own or of what is shared. What waits in a shared account that
// is taken back for good goes with it, and that is said (438, 439)
static void a_bad_moment(void) {
    extern atomic_int jmap_poll;
    WAIT(settled(), 10);
    int had = email_count(id);
    pthread_mutex_lock(&S.mu);
    S.forgets = true;
    S.short_list = 1;
    new_mail("After the bad list", "x");
    pthread_mutex_unlock(&S.mu);
    engine_sync();
    WAIT(!LOCKED(S.short_list) && settled(), 10);
    wait_ms(1500);
    CHECK(had > 0 && email_count(id) >= had);
    jmap_poll = 1;
    LOCKED(S.shares = true);
    engine_sync();
    WAIT(team(), 5);
    int shared = 0;
    for (int i = 0; i < account_count(); i++) if (account_at(i)->parent) shared = account_at(i)->id;
    WAIT(THEIRS(state) == ACC_OK && LETTERS > 0, 10);
    LOCKED(S.gap = 1);
    engine_sync();
    WAIT(!LOCKED(S.gap), 5);
    wait_ms(4000);
    CHECK(account_get(shared) && LETTERS > 0);
    const char *jid = NULL;
    for (int i = 0; i < M.emails.n && !jid; i++) if (M.emails.v[i] && M.emails.v[i]->account == shared && M.emails.v[i]->boxes.n) jid = M.emails.v[i]->jid;
    LOCKED(S.faster = 1 << 30); // so it does not get through
    Op *o = op_new(OP_BOXES, shared);
    op_id(o, &o->jids, &o->n, shared, jid);
    op_id(o, &o->add, &o->n_add, shared, "trash");
    op_id(o, &o->remove, &o->n_remove, shared, "inbox");
    engine_push(o);
    wait_ms(500);
    *M.why = 0;
    LOCKED(S.shares = false);
    engine_sync();
    WAIT(!team(), 10);
    CHECK(strstr(M.why, "was not done") || (printf("    said: %s\n", M.why), false));
    LOCKED(S.faster = 0);
    jmap_poll = NEVER;
}
// For a moment the session names no account for sending: letters wait, nothing is asked with none, and once it does they go (447)
static void nobody_to_send(void) {
    extern atomic_int jmap_poll;
    WAIT(settled(), 10);
    jmap_poll = 1;
    LOCKED(S.no_sender = true);
    int sessions = LOCKED(S.sessions), sent = LOCKED(S.submissions);
    engine_sync();
    WAIT(LOCKED(S.sessions) > sessions, 5);
    wait_ms(500);
    M.sent_ok = M.sent_bad = 0;
    free(account_get(id)->error); // of the test before
    account_get(id)->error = NULL;
    LOCKED(S.null_asked = 0);
    Draft *d = xcalloc(1, sizeof *d);
    d->id = 77; d->account = id;
    d->subject = xstrdup("Waits for a sender"); d->text = xstrdup("x"); d->plain = true;
    vec_push(&d->to, ((Addr){NULL, xstrdup("you@x.ge")}));
    Op *o = op_new(OP_SEND, id);
    o->draft = d; o->temp = 77;
    engine_push(o);
    int asked = LOCKED(S.requests);
    wait_ms(3000);
    CHECK(!M.sent_ok && !M.sent_bad && engine_pending() == 1 && !LOCKED(S.null_asked));
    CHECK(LOCKED(S.requests) - asked < 20); // and it does not ask all the time
    CHECK(account_get(id)->error && strstr(account_get(id)->error, "takes no more letters"));
    LOCKED(S.no_sender = false);
    WAIT(M.sent_ok == 1, 10);
    CHECK(!M.sent_bad && LOCKED(S.submissions) == sent + 1);
    WAIT(!account_get(id)->error, 5);
    jmap_poll = NEVER;
}
// For some seconds the server has only empty lists, and says of nothing that it is gone (457). Nothing goes here, no mailbox is made
// beside the real ones, what is asked for meanwhile is done afterwards, and what came meanwhile comes
static void empty_lists(void) {
    WAIT(settled(), 10);
    int had = email_count(id), boxes = M.boxes.n, events = M.events.n;
    const char *jid = NULL;
    for (int i = 0; i < M.emails.n; i++) if (M.emails.v[i] && M.emails.v[i]->account == id && !(M.emails.v[i]->flags & F_STAR)) jid = M.emails.v[i]->jid;
    pthread_mutex_lock(&S.mu);
    S.empties = S.forgets = true;
    S.boxes_made = 0;
    new_mail("While it was empty", "x");
    pthread_mutex_unlock(&S.mu);
    engine_sync();
    wait_ms(500);
    M.failed = M.sent_ok = M.sent_bad = 0;
    Op *o = on_mail(OP_KEYWORDS, jid);
    op_word(o, &o->add, &o->n_add, "$flagged");
    engine_push(o);
    Draft *d = xcalloc(1, sizeof *d);
    d->id = 78; d->account = id;
    d->subject = xstrdup("Sent into nothing"); d->text = xstrdup("x"); d->plain = true;
    vec_push(&d->to, ((Addr){NULL, xstrdup("you@x.ge")}));
    o = op_new(OP_SEND, id);
    o->draft = d; o->temp = 78;
    engine_push(o);
    for (int i = 0; i < 4; i++) { wait_ms(1000); engine_sync(); CHECK(email_count(id) >= had && M.boxes.n == boxes && M.events.n == events); }
    CHECK(!LOCKED(S.boxes_made));
    LOCKED(S.empties = false);
    WAIT(by_subject(id, "While it was empty") && by_subject(id, "Sent into nothing") && settled(), 60);
    CHECK(M.sent_ok == 1 && !M.sent_bad && !M.failed && LOCKED(find_mail(jid)->flagged) && email_count(id) >= had + 2 && M.boxes.n == boxes);
}
// Something is wrong in the store, from whatever time: a letter is there that no change will ever tell of, and one is gone.
// Counting finds it; and a server that counts otherwise than we do is not asked for everything again and again
static void counted(void) {
    WAIT(settled(), 10);
    pthread_mutex_lock(&S.mu);
    SMail *m = new_mail("Never told", "x");
    m->made = m->changed = -1;
    pthread_mutex_unlock(&S.mu);
    engine_sync();
    WAIT(by_subject(id, "Never told"), 60);
    pthread_mutex_lock(&S.mu);
    S.mail[S.n - 1].dead = true;
    pthread_mutex_unlock(&S.mu);
    engine_sync();
    WAIT(!by_subject(id, "Never told"), 60);
    LOCKED(S.count_more = 3);
    engine_sync();
    wait_ms(12000);
    engine_sync();
    wait_ms(40000);
    int asked = LOCKED(S.requests);
    for (int i = 0; i < 3; i++) { engine_sync(); wait_ms(1500); }
    CHECK(LOCKED(S.requests) - asked < 30 || (printf("    asked %d times\n", LOCKED(S.requests) - asked), false));
    LOCKED(S.count_more = 0);
}
static int of_subject(const char *s) { int n = 0; for (int i = 0; i < M.emails.n; i++) n += M.emails.v[i] && str_eq(M.emails.v[i]->subject, s); return n; }
static void answers_to_both(void) { // a conversation was joined: the letter has a new id, of the old one nothing is told, and the server still answers to it (525)
    WAIT(settled(), 10);
    pthread_mutex_lock(&S.mu);
    new_mail("Joined", "joined@x");
    const int old = S.n;
    pthread_mutex_unlock(&S.mu);
    engine_sync();
    WAIT(of_subject("Joined") == 1, 20);
    pthread_mutex_lock(&S.mu);
    S.mail[old - 1].ghost = true;
    new_mail("Joined", "joined@x")->like = old;
    pthread_mutex_unlock(&S.mu);
    engine_sync();
    WAIT(of_subject("Joined") == 2, 20);
    char was[20], now[20];
    snprintf(was, sizeof was, "e%d", old), snprintf(now, sizeof now, "e%d", old + 1);
    wait_ms(1500);
    engine_unsure(id, was);
    WAIT(of_subject("Joined") == 1, 20);
    CHECK(model_find(id, now) && !model_find(id, was));
    // The same without a hint: counting finds that there is one too many. And one that only came twice stays twice
    pthread_mutex_lock(&S.mu);
    new_mail("Twice", "twice@x");
    const int first = S.n;
    new_mail("Twice", "twice@x")->like = first;
    pthread_mutex_unlock(&S.mu);
    engine_sync();
    WAIT(of_subject("Twice") == 2, 20);
    snprintf(was, sizeof was, "e%d", first);
    engine_unsure(id, was);
    wait_ms(3000);
    CHECK(of_subject("Twice") == 2);
    LOCKED(S.mail[first - 1].ghost = true);
    engine_sync();
    WAIT(of_subject("Twice") == 1, 60);
}
static struct { int n, bad; } answers;
static void hears(const void *p, size_t n, const char *err, void *user) { (void)p; (void)n; (void)user; answers.n++; answers.bad += err != NULL; }
static void asked_and_gone(void) { // the account goes while files are asked for: whoever waits hears that nothing will come, once (416). When the program ends, what has not begun is dropped
    WAIT(settled(), 10);
    for (int way = 0; way < 2; way++) {
        memset(&answers, 0, sizeof answers);
        S.slow_down = 1500; again(); WAIT(settled(), 20);
        for (int i = 0; i < 12; i++) { char b[20]; snprintf(b, sizeof b, "gone%d", i); engine_blob(id, "e600", b, "x", "text/plain", hears, NULL); }
        wait_ms(30);
        if (way) { engine_stop(); S.slow_down = 0; for (double end = now_s() + 1; now_s() < end;) loop_step(0.05); CHECK(answers.n < 12); model_clear(); engine_start(); }
        else { int was = id; engine_remove_account(id); S.slow_down = 0; WAIT(answers.n == 12, 10); wait_ms(300); CHECK((answers.n == 12 && answers.bad == 12 && was) || (printf("    answers %d, %d without\n", answers.n, answers.bad), false));
               id = engine_add_account("me@x.ge", "Me", "https://api.x.ge/session", "", "pw", false); }
        WAIT(settled(), 40);
    }
}
static void made_once(void) { // the answer to the making of a calendar, or of an address, is lost: it is not made again
    static const char *const KIND[] = {"Calendar", "Identity"};
    LOCKED(S.has_named = 1);
    again();
    WAIT(settled(), 30);
    for (int i = 0; i < 4; i++) {
        LOCKED(S.lose_object = true);
        Op *o = op_new(OP_PUT, id);
        o->kind = xstrdup(KIND[i % 2]); o->temp = 4000 + i;
        o->json = xstrdup(i % 2 ? "{\"name\":\"Twice\",\"email\":\"me@x.ge\"}" : "{\"name\":\"Twice\"}");
        engine_push(o);
        M.failed = 0;
        WAIT(!LOCKED(S.lose_object) || M.failed, 10);
        if (M.failed) printf("    refused: %s\n", M.why);
        again();
        WAIT(settled(), 30);
        CHECK(LOCKED(named_there(KIND[i % 2], "Twice")) == 1 + i / 2); // a second one that is really meant is made
    }
    pthread_mutex_lock(&S.mu);
    S.n_named = S.has_named = 0;
    pthread_mutex_unlock(&S.mu);
    again();
    WAIT(settled(), 30);
}
static void marked(void) {
    WAIT(settled(), 100);
    int temp = 2000;
    LOCKED(new_mail("Marked", "ffeeddccbbaa99887766554433.1.0@x.ge")->draft = true); // looks like one, and is not
    LOCKED(new_mail("Marked", "ffeeddccbbaa998877665544.1.0@x.ge")->draft = true);   // of another letter
    LOCKED(new_mail("Marked", "00112233445566778899aabb.1.0@x.ge"));                 // no draft any more
    int others = LOCKED(on_server("Marked"));
    CHECK(others == 3);
    // Saved, and the program ends after so many ms; the next run knows the mark, and no name
    for (int when = 0; when <= 160; when += 20) {
        atomic_store(&S.slow, 60);
        push_marked(++temp, MARK, "<p>open</p>");
        wait_ms(when);
        again();
        withdraw_marked(++temp, MARK);
        CHECK(engine_withdrawing(temp));
        WAIT(!engine_withdrawing(temp), 40);
        CHECK(LOCKED(on_server("Marked")) == others || (printf("    after %d ms\n", when), false));
    }
    atomic_store(&S.slow, 0);
    // That it was Encrypt is known after a restart
    CHECK(!engine_was_sealed(MARK));
    engine_sealed(MARK);
    again();
    WAIT(engine_was_sealed(MARK), 5);
    CHECK(!engine_was_sealed("aabbccddeeff001122334455"));
    // Without a connection it is not said to be done, also not after one more start
    push_marked(++temp, MARK, "<p>open</p>");
    WAIT(LOCKED(on_server("Marked")) == others + 1, 10);
    again();
    LOCKED(S.down = 1000000);
    withdraw_marked(++temp, MARK);
    wait_ms(300);
    CHECK(engine_withdrawing(temp));
    again();
    withdraw_marked(++temp, "aabbccddeeff001122334455"); // the same letter, which has another mark by now
    wait_ms(300);
    CHECK(engine_withdrawing(temp) && LOCKED(on_server("Marked")) == others + 1);
    LOCKED(S.down = 0);
    engine_sync();
    WAIT(!engine_withdrawing(temp), 40);
    CHECK(LOCKED(on_server("Marked")) == others);
    // What is saved after it, under the same mark, stays
    push_marked(++temp, MARK, "<p>open</p>");
    withdraw_marked(++temp, MARK);
    push_marked(++temp, MARK, "<p>open again</p>");
    WAIT(!engine_withdrawing(temp - 1) && LOCKED(on_server("Marked")) == others + 1, 40);
    // Written on after a crash: one draft, and not two
    again();
    push_marked(++temp, MARK, "<p>and more</p>");
    int made = LOCKED(S.created);
    WAIT(LOCKED(S.created) == made + 1 && LOCKED(on_server("Marked")) == others + 1, 10);
    LOCKED(S.lose_draft = true); // and the answer was lost before the crash
    push_marked(++temp, MARK, "<p>and more still</p>");
    WAIT(LOCKED(S.created) == made + 2, 10);
    again();
    push_marked(++temp, MARK, "<p>and the end</p>");
    WAIT(LOCKED(S.created) >= made + 3 && LOCKED(on_server("Marked")) == others + 1, 20);
    withdraw_marked(++temp, MARK);
    WAIT(!engine_withdrawing(temp), 40);
    CHECK(LOCKED(on_server("Marked")) == others);
    // A newer version from another computer, and an older one: nothing done here takes them away, and after Encrypt the person is told
    char far[2][80];
    snprintf(far[0], 80, "%s.1.0badcafe@x.ge", MARK);
    snprintf(far[1], 80, "%s.%llx.0badcafe@x.ge", MARK, (unsigned long long)jmap_key_now());
    LOCKED((new_mail("Marked", far[0])->draft = true, new_mail("Marked", far[1])->draft = true));
    again(); // so that the first save looks
    push_marked(++temp, MARK, "<p>one word</p>");
    WAIT(LOCKED(on_server("Marked")) == others + 3, 10);
    wait_ms(300);
    CHECK(LOCKED(on_server("Marked")) == others + 3);
    M.failed = 0;
    withdraw_marked(++temp, MARK);
    WAIT(!engine_withdrawing(temp), 40);
    WAIT(M.failed, 10); // it comes with the next turn of the loop
    CHECK(LOCKED(on_server("Marked")) == others + 2); CHECK(M.failed == 1 && strstr(M.why, "another computer"));
    for (int ends = 0; ends < 2; ends++) { // told once, also where the program ends before anybody has heard it, or right after that
        again();
        WAIT(settled(), 20);
        watched.temp = ++temp; watched.n = 0;
        withdraw_marked(temp, MARK);
        if (ends) WAIT(watched.n == 1, 20); else wait_quiet(1500);
        CHECK(watched.n == ends);
        again();
        WAIT(watched.n == 1, 5);
        wait_ms(8000); // the look after it too
        CHECK(watched.n == 1 || (printf("    ends %d: told %d times\n", ends, watched.n), false));
    }
    // But the one that was opened here is meant
    int opened = 0;
    LOCKED(({ for (int i = 0; i < S.n; i++) if (!S.mail[i].dead && str_eq(S.mail[i].mid, far[1])) opened = S.mail[i].id; opened; }));
    char jid[20];
    snprintf(jid, sizeof jid, "e%d", opened);
    Op *w = op_new(OP_WITHDRAW, id);
    w->temp = ++temp; w->name = xstrdup(MARK);
    op_id(w, &w->jids, &w->n, id, jid);
    engine_push(w);
    WAIT(!engine_withdrawing(temp), 40);
    CHECK(LOCKED(on_server("Marked")) == others + 1);
    // Our own version, and one that goes on with what another computer wrote: each save, and the sending, reaches its own line only (284)
    char line[40];
    snprintf(line, sizeof line, "%s-1a2b3c4d", MARK);
    int left = LOCKED(on_server("Marked"));
    push_marked(++temp, MARK, "<p>ours</p>");
    WAIT(LOCKED(on_server("Marked")) == left + 1 && settled(), 10);
    again(); // so that the next save looks
    push_marked(++temp, line, "<p>theirs, and further</p>");
    WAIT(LOCKED(on_server("Marked")) == left + 2 && settled(), 10);
    again();
    push_marked(++temp, line, "<p>theirs, and still further</p>");
    made = LOCKED(S.created);
    WAIT(LOCKED(S.created) == made + 1 && settled(), 10);
    CHECK(LOCKED(on_server("Marked")) == left + 2);
    push_marked(++temp, MARK, "<p>ours again</p>");
    made = LOCKED(S.created);
    WAIT(LOCKED(S.created) == made + 1 && settled(), 10);
    CHECK(LOCKED(on_server("Marked")) == left + 2);
    M.failed = 0;
    withdraw_marked(++temp, line); // Encrypt: all of this line leaves the server; of the version nobody has read the person is told
    WAIT(!engine_withdrawing(temp), 40);
    CHECK(LOCKED(on_server("Marked")) == left + 1 && M.failed == 1 && strstr(M.why, "Another version of this letter"));
    withdraw_marked(++temp, MARK);
    WAIT(!engine_withdrawing(temp), 40);
    CHECK(LOCKED(on_server("Marked")) == left);
    // The letter that is sent has nothing of the mark
    Draft *d = xcalloc(1, sizeof *d);
    d->id = ++temp; d->account = id; d->mark = xstrdup(MARK); d->subject = xstrdup("Sent unmarked"); d->text = xstrdup("x"); d->plain = true;
    vec_push(&d->to, ((Addr){NULL, xstrdup("you@x.ge")}));
    Op *o = op_new(OP_SEND, id);
    o->draft = d; o->temp = temp;
    engine_push(o);
    WAIT(M.last_sent == temp, 10);
    pthread_mutex_lock(&S.mu);
    for (int i = 0; i < S.n; i++) if (str_eq(S.mail[i].subject, "Sent unmarked")) CHECK(!strstr(S.mail[i].mid, MARK));
    for (int i = 0; i < S.n; i++) if (str_eq(S.mail[i].subject, "Marked") && !S.mail[i].dead) S.mail[i].dead = true, S.mail[i].changed = ++S.state;
    pthread_mutex_unlock(&S.mu);
}
// What an op calls "#3001" is known after a restart too, though what made it is long forgotten
static void named(void) {
    WAIT(settled(), 100);
    int n = 0;
    LOCKED((new_mail("Into the new box", "nb"), n = S.n));
    char jid[20];
    snprintf(jid, sizeof jid, "e%d", n);
    engine_sync();
    WAIT(by_subject(id, "Into the new box"), 10);
    Op *o = op_new(OP_BOX_NEW, id);
    o->temp = 3001; o->name = xstrdup("B"); // it is there already, and so it is that one
    engine_push(o);
    WAIT(settled(), 10);
    again(); // twice: the name lasts
    again();
    WAIT(settled(), 10);
    LOCKED(S.down = 1000000);
    o = on_mail(OP_BOXES, jid);
    op_id(o, &o->add, &o->n_add, id, "#3001");
    engine_push(o);
    again();
    M.failed = 0;
    LOCKED(S.down = 0);
    engine_sync();
    WAIT(settled(), 15);
    CHECK((LOCKED(S.mail[n - 1].in_b) && !M.failed) || (printf("    in it: %d, failed: %d, %s\n", LOCKED(S.mail[n - 1].in_b), M.failed, M.why), false));
    // One that nobody knows, whatever is to be done with it: the person is told, each time. Only a letter that is to go, and never was, is no news (563)
    static const OpType T[] = {OP_KEYWORDS, OP_BOXES, OP_PUT, OP_DEL};
    for (int i = 0; i < COUNT(T); i++) {
        M.failed = 0;
        o = on_mail(T[i], i == 2 ? "#3999/2031-03-10T10:00:00" : "#3999");
        if (i == 0) op_word(o, &o->add, &o->n_add, "$flagged");
        if (i == 1) op_id(o, &o->add, &o->n_add, id, "b");
        if (i >= 2) o->kind = xstrdup("CalendarEvent"), o->json = i == 2 ? xstrdup("{\"recurrenceOverrides/2031-03-10T10:00:00\":{\"title\":\"x\"}}") : NULL;
        engine_push(o);
        WAIT(M.failed == 1 && engine_pending() == 0, 10);
        CHECK(strstr(M.why, "did not reach the server") != NULL || (printf("    %d: %s\n", i, M.why), false));
    }
    // One of a draft that was taken back: nothing to say
    M.failed = 0;
    LOCKED(S.down = 1000000);
    push_draft(3002, 0, NULL, "<p>open</p>");
    o = on_mail(OP_KEYWORDS, "#3002");
    op_word(o, &o->add, &o->n_add, "$flagged");
    engine_push(o);
    withdraw(3002, NULL);
    wait_ms(100);
    LOCKED(S.down = 0);
    engine_sync();
    WAIT(settled(), 40);
    CHECK(!M.failed);
    // The same draft, saved by a later run under another number: what was said of the old one is meant for the new one
    LOCKED(S.down = 1000000);
    push_marked(3003, "00112233445566778899aacc", "<p>open</p>");
    again();
    push_marked(3004, "00112233445566778899aacc", "<p>and more</p>");
    wait_ms(100);
    o = on_mail(OP_DESTROY, "#3003");
    engine_push(o);
    again();
    LOCKED(S.down = 0);
    engine_sync();
    int marked_now = LOCKED(on_server("Marked"));
    WAIT(settled(), 40);
    CHECK(!M.failed && LOCKED(on_server("Marked")) == marked_now);
}
static Calendar *cal_named(const char *name) { for (int i = 0; i < cal_count(); i++) if (str_eq(cal_at(i)->name, name)) return cal_at(i); return NULL; }
static void looks_change(const char *name, const char *patch) {
    Op *o = op_new(OP_PUT, id);
    o->kind = xstrdup("Calendar");
    op_id(o, &o->jids, &o->n, id, cal_named(name)->jid);
    o->json = xstrdup(patch);
    engine_push(o);
}
static void hidden_calendars(void) { // what is hidden stays hidden, whatever the server says of it, or refuses (334)
    WAIT(settled(), 20);
    LOCKED((S.looks = true, 0));
    again();
    WAIT(settled() && cal_named("Theirs") && cal_named("Home"), 10);
    CHECK(cal_named("Theirs")->visible && cal_named("Home")->visible);
    M.failed = 0;
    looks_change("Home", "{\"isVisible\":false}");
    looks_change("Theirs", "{\"isVisible\":false,\"color\":\"#AA0000\"}");
    WAIT(settled() && LOCKED(S.home_hidden) && !cal_named("Theirs")->visible, 10);
    for (int i = 0; i < 3; i++) { // asked again; after a restart; and when the server has something new to say of them
        if (i == 1) again(); else { LOCKED(S.looks_state += i); engine_sync(); }
        wait_ms(500);
        WAIT(settled() && cal_named("Theirs"), 10);
        CHECK((!M.failed && !cal_named("Home")->visible && !cal_named("Theirs")->visible && cal_named("Theirs")->color == 0xFFAA0000) ||
              (printf("    %d: %d refused, home %d, theirs %d %x\n", i, M.failed, cal_named("Home")->visible, cal_named("Theirs")->visible, cal_named("Theirs")->color), false));
    }
    looks_change("Theirs", "{\"isVisible\":true}");
    looks_change("Home", "{\"isVisible\":true}");
    again();
    WAIT(settled() && cal_named("Theirs") && cal_named("Home"), 10);
    wait_ms(300);
    CHECK(cal_named("Theirs")->visible && cal_named("Theirs")->color == 0xFFAA0000 && cal_named("Home")->visible && !LOCKED(S.home_hidden));
    looks_change("Theirs", "{\"name\":\"Mine\",\"isVisible\":false}"); // its name is another matter
    WAIT(M.failed == 1 && settled(), 10);
    WAIT(cal_named("Theirs")->visible, 5);
    LOCKED((S.looks = false, 0));
    again();
    WAIT(settled(), 10);
}
static void strangers(void) { // two accounts, and the same ids in both: an op of one does nothing with the id of a letter that lies in the other
    WAIT(settled(), 5);
    int k = id + 1000; // the model's word is all that is needed here
    Email *twin = model_email(k, "e30", "e30");
    twin->message_id = xstrdup("twin"); twin->flags = F_DRAFT; twin->subject = xstrdup("Twin"); twin->preview = xstrdup("");
    model_email_ready(twin, false);
    LOCKED(S.mail[29].draft = true);
    Draft *d = xcalloc(1, sizeof *d);
    d->id = 1100; d->account = id; d->draft_email = twin->id;
    d->subject = xstrdup("Of another sender"); d->html = xstrdup("x");
    vec_push(&d->to, ((Addr){NULL, xstrdup("you@x.ge")}));
    Op *o = op_new(OP_DRAFT, id);
    o->draft = d; o->temp = 1100;
    engine_push(o);
    WAIT(settled(), 5);
    CHECK(LOCKED(on_server("Of another sender")) == 1 && !LOCKED(S.mail[29].dead));
    d = xcalloc(1, sizeof *d);
    d->id = 1101; d->account = id; d->draft_email = d->reply_to_email = d->forward_email = twin->id;
    d->subject = xstrdup("Sent by another"); d->text = xstrdup("x"); d->plain = true;
    vec_push(&d->to, ((Addr){NULL, xstrdup("you@x.ge")}));
    o = op_new(OP_SEND, id);
    o->draft = d; o->temp = 1101;
    int sets = LOCKED(S.sets);
    engine_push(o);
    WAIT(M.last_sent == 1101 && settled(), 10);
    CHECK(!LOCKED(S.mail[29].dead) && LOCKED(S.sets) == sets + 1); // the letter is made, and nothing else is changed: neither answered nor forwarded
    LOCKED(S.mail[29].draft = false);
    model_email_gone(k, "e30");
}
static void full_and_lost(void) { // the disk is full, a letter goes out, its answer is lost, and the program ends: the next run asks, and does not send it again
    WAIT(settled(), 5);
    extern atomic_int jmap_settle;
    jmap_settle = 1;
    LOCKED(S.down = 1000000);
    M.sent_ok = M.sent_bad = in_doubt = 0;
    post(975, "Only once", "you@x.ge", NULL, false);
    WAIT(mail_kept(), 3);
    atomic_store(&no_space, true);
    LOCKED((S.lose_answer = S.no_record = true, S.down = 0));
    engine_sync();
    WAIT(given("Only once;") == 1, 15);
    WAIT(in_doubt == 1, 60); // it asks again after a pause that has grown
    LOCKED(S.no_record = false);
    engine_stop(); model_clear(); loop_step(0);
    atomic_store(&no_space, false);
    in_doubt = 0;
    engine_start();
    WAIT(M.sent_ok || in_doubt, 20);
    WAIT(settled(), 5);
    CHECK((given("Only once;") == 1 && in_doubt == 1 && !M.sent_ok) || (printf("    given %d times, in doubt %d\n", given("Only once;"), in_doubt), false));
    CHECK(!LOCKED(on_server("Only once")));
    // The same, and the disk has room again before the end: then nothing is left of it either
    LOCKED(S.down = 1000000);
    M.sent_ok = M.sent_bad = in_doubt = 0;
    post(977, "In between", "you@x.ge", NULL, false);
    WAIT(mail_kept(), 3);
    atomic_store(&no_space, true);
    LOCKED((S.lose_answer = S.no_record = true, S.down = 0));
    engine_sync();
    WAIT(in_doubt == 1, 25);
    WAIT(engine_pending() == 0, 5); // it is told, and then taken from what waits
    CHECK(LOCKED(on_server("In between")) == 1 && !told_pause());
    atomic_store(&no_space, false);
    WAIT(!LOCKED(on_server("In between")), 40);
    again();
    WAIT(settled(), 10);
    wait_ms(300);
    CHECK(given("In between;") == 1 && in_doubt == 1);
    // An answer that says neither yes nor no is none
    M.sent_ok = M.sent_bad = in_doubt = 0;
    LOCKED(S.no_record = true);
    post(978, "Neither", "you@x.ge", NULL, false);
    WAIT(in_doubt == 1, 60);
    CHECK(!M.sent_ok && given("Neither;") == 1);
    // One that was refused may go later, and nothing of the note stays with it
    LOCKED(S.down = 1000000);
    M.sent_ok = M.sent_bad = in_doubt = 0;
    post(976, "At last", "you@x.ge", NULL, false);
    WAIT(mail_kept(), 3);
    atomic_store(&no_space, true);
    LOCKED((S.limit_errors = 1, S.down = 0));
    extern atomic_int jmap_pause;
    int pause = atomic_exchange(&jmap_pause, 1);
    engine_sync();
    WAIT(M.last_sent == 976 && M.sent_ok == 1, 20);
    atomic_store(&no_space, false);
    int noted = 0;
    LOCKED(({ for (int i = 0; i < S.n; i++) noted += !S.mail[i].dead && S.mail[i].tried; 0; }));
    CHECK(given("At last;") == 1 && !noted && !in_doubt);
    jmap_pause = pause;
    WAIT(settled() && mail_kept(), 10);
}
// The server keeps so many notes of sent letters and then takes no more (366). Ours are deleted, and the letter goes, once
static int next_temp = 9000;
static void some_sent(int n) { // so many of ours that are over
    for (int i = 0; i < n; i++) { M.sent_ok = 0; post(++next_temp, "One before", "you@x.ge", NULL, false); WAIT(M.sent_ok == 1, 10); }
    WAIT(settled(), 10);
}
static void list_full_at(int theirs) { pthread_mutex_lock(&S.mu); S.theirs = theirs; S.most_subs = subs_kept(); S.list_full = S.wrongly_gone = S.tidied = 0; pthread_mutex_unlock(&S.mu); }
static void too_many_notes(void) {
    WAIT(settled(), 10);
    engine_sync(); // of all that the tests before have sent, whatever became of it: refused, put off, in doubt, killed on the way
    WAIT(!LOCKED(subs_kept()), 10);
    CHECK(!LOCKED(S.wrongly_gone));
    // As a matter of course, with the ordinary look, also those of the run before
    some_sent(3);
    again();
    WAIT(settled(), 10);
    engine_sync();
    WAIT(!LOCKED(subs_kept()), 10);
    // Full of ours: they go, and the letter comes through. The one whose time has not come stays
    some_sent(3);
    list_full_at(40);
    M.sent_ok = M.sent_bad = 0;
    post(++next_temp, "The next one", "you@x.ge", "cc@x.ge", true);
    WAIT(M.sent_ok + M.sent_bad, 15);
    CHECK((M.sent_ok == 1 && LOCKED(S.list_full) == 1 && given("you@x.ge The next one;") == 1 && !LOCKED(S.wrongly_gone) && LOCKED(S.theirs) == 40) || (printf("    ok %d, bad %d: %s\n", M.sent_ok, M.sent_bad, M.why), false));
    // Full of ours that are not final yet: it waits for them
    LOCKED(S.most_subs = 0);
    WAIT(settled(), 10);
    engine_sync();
    WAIT(LOCKED(subs_kept() == S.theirs), 10);
    LOCKED(S.sub_pending = S.submissions);
    some_sent(2);
    list_full_at(40);
    LOCKED(S.list_full = 0);
    M.sent_ok = M.sent_bad = 0;
    post(++next_temp, "After these", "you@x.ge", NULL, false);
    WAIT(LOCKED(S.list_full) == 2, 20);
    CHECK(!M.sent_ok && !M.sent_bad && !LOCKED(S.tidied) && engine_pending() == 1);
    LOCKED(S.sub_pending = 0);
    WAIT(M.sent_ok + M.sent_bad, 20);
    CHECK(M.sent_ok == 1 && given("After these;") == 1 && !LOCKED(S.wrongly_gone));
    // Full of what others have made: nothing is deleted, and it says so
    WAIT(settled(), 10);
    LOCKED(S.most_subs = 0);
    engine_sync();
    WAIT(!LOCKED(S.submissions && subs_kept() > S.theirs), 10);
    list_full_at(40);
    M.sent_ok = M.sent_bad = 0;
    post(++next_temp, "No way", "you@x.ge", NULL, false);
    WAIT(M.sent_ok + M.sent_bad, 15);
    CHECK(M.sent_bad == 1 && !given("No way;") && strstr(M.why, "list of sent letters is full") && !LOCKED(S.wrongly_gone) && !LOCKED(on_server("No way")));
    // An encrypted letter in three parts, and room for a single note: each makes room for the next
    LOCKED((S.theirs = 39, 0));
    clear_several();
    send_several(++next_temp, 0, false);
    WAIT(M.sent_ok + M.sent_bad, 30);
    WAIT(settled(), 10);
    CHECK(M.sent_ok == 1 && !*M.why && each(1, 1, 1, 1) && lies(false) == 1 && !lies(true) && !LOCKED(S.wrongly_gone) && LOCKED(S.list_full) == 3);
    // Others fill the list between two parts: it waits, and goes on when there is room
    extern atomic_int jmap_pause;
    int pause = atomic_exchange(&jmap_pause, 1);
    clear_several();
    LOCKED((S.most_subs = 42, S.theirs = 41, S.fill_after = 1));
    send_several(++next_temp, 0, false);
    WAIT(LOCKED(S.list_full) >= 6, 30);
    CHECK(!M.sent_ok && !M.sent_bad && given("you@x.ge ") == 1 && !given("den@x.ge "));
    LOCKED(S.theirs = 10);
    WAIT(M.sent_ok + M.sent_bad, 30);
    WAIT(settled(), 10);
    CHECK(M.sent_ok == 1 && each(1, 1, 1, 1) && lies(false) == 1 && !lies(true) && !LOCKED(S.wrongly_gone));
    jmap_pause = pause;
    LOCKED((S.theirs = S.most_subs = 0));
}
// The list is full, and the connection goes at each of the requests on the way, or the program ends after each write to the disk: the
// letter arrives once, or the person hears that nobody can tell, and only notes of ours that are over are gone
static void full_and_cut(void) {
    extern atomic_int jmap_settle;
    jmap_settle = 1;
    for (int how = 0; how < 3; how++) { // the request is lost; its answer; the program is killed
        int steps = 0;
        for (bool through = false; !through && steps < 60;) {
            WAIT(settled(), 20);
            LOCKED(S.most_subs = 0);
            some_sent(2);
            list_full_at(20);
            char what[30], want[60];
            snprintf(what, sizeof what, "Cut %d-%d", how, ++steps); snprintf(want, sizeof want, "%s;", what);
            M.sent_ok = M.sent_bad = in_doubt = 0;
            if (how < 2) LOCKED((S.cut_at = steps, S.cut_answer = how == 1)); else atomic_store(&writes_left, steps + 1);
            post(++next_temp, what, "you@x.ge", NULL, false);
            for (double end = now_s() + STEADY; now_s() < end && !dead() && !(M.sent_ok + M.sent_bad);) loop_step(0.001);
            if (how == 2) {
                through = !dead();
                bool told = M.sent_ok;
                if (!through) { engine_stop(); model_clear(); loop_step(0); }
                atomic_store(&writes_left, -1);
                if (!through) { engine_start(); engine_sync(); WAIT(settled(), 30); wait_ms(100); }
                CHECK(((told || M.sent_ok == 1 || in_doubt == 1 || !given(want)) && given(want) <= 1 && !LOCKED(S.wrongly_gone)) || (printf("    ended after write %d: given %d, ok %d, bad %d, doubt %d, wrongly gone %d\n", steps + 1, given(want), M.sent_ok, M.sent_bad, in_doubt, LOCKED(S.wrongly_gone)), false));
                continue;
            }
            WAIT(settled(), 10);
            through = LOCKED(S.cut_at) > 0;
            LOCKED(S.cut_at = 0);
            bool unheard = how == 1 && in_doubt == 1 && !M.sent_ok && !given(want); // that it was refused is what got lost: then nobody can tell, and it is said
            CHECK((((M.sent_ok == 1 && given(want) == 1 && LOCKED(on_server(what)) == 1) || unheard) && !LOCKED(S.wrongly_gone)) || (printf("    %s: given %d, ok %d, bad %d, doubt %d, wrongly gone %d: %s\n", what, given(want), M.sent_ok, M.sent_bad, in_doubt, LOCKED(S.wrongly_gone), M.why), false));
        }
        CHECK(steps > 5 && steps < 60);
        if (getenv("VERBOSE")) printf("    cut %d: %d steps\n", how, steps);
    }
    LOCKED((S.theirs = S.most_subs = 0));
    WAIT(settled(), 10);
}
// The same with an encrypted letter in three parts, and one place in the list: nobody gets it twice, and nobody is left out without a word
static void parts_full_and_cut(void) {
    extern atomic_int jmap_pause;
    int pause = atomic_exchange(&jmap_pause, 1);
    for (int how = 0; how < 3; how++) {
        int steps = 0;
        for (bool through = false; !through && steps < 90;) {
            WAIT(settled(), 20);
            LOCKED((S.most_subs = 0, S.wrongly_gone = 0));
            engine_sync();
            WAIT(LOCKED(subs_kept() == S.theirs), 10);
            clear_several();
            LOCKED((S.theirs = 20, S.most_subs = 21));
            steps++;
            if (how < 2) LOCKED((S.cut_at = steps, S.cut_answer = how == 1)); else atomic_store(&writes_left, steps + 1);
            send_several(++next_temp, 0, false);
            for (double end = now_s() + STEADY; now_s() < end && !dead() && !(M.sent_ok + M.sent_bad);) loop_step(0.001);
            bool told = M.sent_ok;
            if (how == 2) {
                through = !dead();
                if (!through) { engine_stop(); model_clear(); loop_step(0); }
                atomic_store(&writes_left, -1);
                if (!through) { engine_start(); engine_sync(); WAIT(settled(), 40); wait_ms(100); }
            } else { WAIT(settled(), 10); through = LOCKED(S.cut_at) > 0; LOCKED(S.cut_at = 0); }
            int g[] = {given("you@x.ge "), given("cc@x.ge "), given("hid@x.ge "), given("den@x.ge ")}, most = 0, least = 9;
            for (int i = 0; i < 4; i++) most = MAX(most, g[i]), least = MIN(least, g[i]);
            bool never = how == 2 && !most && !in_doubt && !M.sent_ok; // killed before all of it was on the disk
            CHECK((most <= 1 && (never || in_doubt || (least == 1 && (told || M.sent_ok))) && !lies(true) && !LOCKED(S.wrongly_gone)) ||
                  (printf("    parts, cut %d at %d: %d %d %d %d, ok %d, bad %d, doubt %d, copies left %d, wrongly gone %d: %s\n", how, steps, g[0], g[1], g[2], g[3], M.sent_ok, M.sent_bad, in_doubt, lies(true), LOCKED(S.wrongly_gone), M.why), false));
        }
        CHECK(steps > 10 && steps < 90);
        if (getenv("VERBOSE")) printf("    parts, cut %d: %d steps\n", how, steps);
    }
    jmap_pause = pause;
    LOCKED((S.theirs = S.most_subs = 0));
    WAIT(settled(), 10);
}
// A finished letter in doubt is sent again, and the program is killed after each write to the disk: it goes once more at most, and
// afterwards it lies in Sent, or is asked about
static void again_anywhere(void) {
    extern atomic_int jmap_settle;
    jmap_settle = 1;
    int steps = 0;
    for (bool through = false; !through && steps < 60;) {
        WAIT(settled(), 20);
        char json[700], mid[40];
        snprintf(mid, sizeof mid, "again-%d", ++steps);
        snprintf(json, sizeof json, "From: me@x.ge\r\nTo: you@x.ge\r\nSubject: Sealed\r\nMessage-ID: <%s@x.ge>\r\nContent-Type: multipart/encrypted; protocol=\"application/pgp-encrypted\"\r\n\r\nwEwDAAAx\r\n", mid);
        M.sent_ok = M.sent_bad = in_doubt = 0;
        LOCKED(S.lose_answer = S.no_record = true);
        push_secret(OP_SEND, ++next_temp, 0, true, json);
        WAIT(in_doubt == 1, 30);
        WAIT(settled(), 10);
        LOCKED(S.given[0] = 0);
        int was = next_temp;
        M.sent_ok = M.sent_bad = in_doubt = 0;
        atomic_store(&writes_left, steps);
        push_secret(OP_SEND, ++next_temp, was, true, NULL);
        for (double end = now_s() + STEADY; now_s() < end && !dead() && !(M.sent_ok + M.sent_bad);) loop_step(0.001);
        through = !dead();
        bool told = M.sent_ok;
        if (!through) { engine_stop(); model_clear(); loop_step(0); }
        atomic_store(&writes_left, -1);
        if (!through) { engine_start(); engine_sync(); }
        WAIT(settled(), 30);
        wait_ms(100);
        int lie = 0, drafts = 0, times = given("you@x.ge ");
        pthread_mutex_lock(&S.mu);
        for (int i = 0; i < S.n; i++) if (!S.mail[i].dead && strstr(S.mail[i].mid, mid)) S.mail[i].draft ? drafts++ : lie++;
        pthread_mutex_unlock(&S.mu);
        bool never = !told && !M.sent_ok && !in_doubt && !times && !lie; // killed before the order was on the disk: it is in doubt as before
        CHECK((times <= 1 && !drafts && (never || in_doubt == 1 || (times == 1 && lie == 1 && (told || M.sent_ok)))) ||
              (printf("    killed after %d: went %d, in Sent %d, drafts %d, ok %d, doubt %d: %s\n", steps, times, lie, drafts, M.sent_ok, in_doubt, M.why), false));
        engine_finished_gone(id, was); engine_finished_gone(id, next_temp);
    }
    CHECK(steps > 4 && steps < 60);
    if (getenv("VERBOSE")) printf("    sent again: %d steps\n", steps);
}
// The server was cut off after it had sent the letter, and before it could take it out of the drafts: we do that
static void left_among_drafts(void) {
    for (int restart = 0; restart < 2; restart++) {
        WAIT(settled(), 20);
        const char *what = restart ? "Half done, later" : "Half done", *want = restart ? "Half done, later;" : "Half done;";
        M.sent_ok = M.sent_bad = in_doubt = 0;
        LOCKED(S.lose_answer = S.half_done = true);
        post(++next_temp, what, "you@x.ge", NULL, false);
        WAIT(given(want) == 1, 10);
        if (restart) again();
        WAIT(M.sent_ok + M.sent_bad, 30);
        WAIT(settled(), 10);
        int draft = 0;
        LOCKED(({ for (int i = 0; i < S.n; i++) draft += !S.mail[i].dead && str_eq(S.mail[i].subject, what) && S.mail[i].draft; 0; }));
        CHECK((M.sent_ok == 1 && !draft && given(want) == 1 && LOCKED(on_server(what)) == 1) || (printf("    ok %d, bad %d, went %d, still a draft %d\n", M.sent_ok, M.sent_bad, given(want), draft), false));
    }
}
static void full_disk(void) { // a letter that is only in memory is known to be
    WAIT(settled() && mail_kept(), 5);
    LOCKED(S.down = 1000000);
    atomic_store(&no_space, true);
    post(970, "No room", "you@x.ge", NULL, true);
    CHECK(!mail_kept());
    atomic_store(&no_room, 0);
    for (double end = now_s() + 2; now_s() < end;) loop_step(0.01), mail_kept(); // the interface asks with every picture
    CHECK(!mail_kept());
    CHECK((atomic_load(&no_room) >= 1 && atomic_load(&no_room) <= 6) || (printf("    tried %d times in 2 s\n", atomic_load(&no_room)), false)); // not a hundred times a second (549)
    atomic_store(&no_space, false);
    WAIT(mail_kept(), 4); // written by itself, with its file
    again();
    WAIT(settled() || account_get(id)->state == ACC_OFFLINE, 5);
    M.sent_ok = 0;
    LOCKED(S.down = 0);
    int up = LOCKED(S.uploads);
    engine_sync();
    WAIT(M.last_sent == 970 && M.sent_ok == 1, 20);
    CHECK(given("No room;") == 1 && LOCKED(S.uploads) == up + 1);
    // It lies on the disk and goes out, but that it did cannot be written down any more: the next run finds it on the server
    WAIT(settled(), 5);
    LOCKED(S.down = 1000000);
    post(971, "Forgotten", "you@x.ge", NULL, false);
    WAIT(mail_kept(), 3); // or a worker is at the file at this moment
    atomic_store(&no_space, true);
    LOCKED(S.down = 0);
    engine_sync();
    WAIT(given("Forgotten;") == 1, 15);
    WAIT(settled(), 5);
    engine_stop(); model_clear(); loop_step(0);
    atomic_store(&no_space, false);
    engine_start();
    WAIT(M.last_sent == 971 && M.sent_ok == 1, 20);
    WAIT(settled(), 5);
    CHECK(given("Forgotten;") == 1 && LOCKED(on_server("Forgotten")) == 1 && mail_kept());
}
static char *up_err;
static void on_up(const char *blob, const char *err, float p, void *user) { (void)blob; (void)p; (void)user; if (err) up_err = xstrdup(err); }
static void too_much_uploaded(void) { // it is that file which the server does not want now, not the account
    extern atomic_int jmap_pause;
    WAIT(settled(), 30);
    LOCKED(S.quota = 1);
    engine_upload(id, "paper", 5, "text/plain", on_up, NULL);
    WAIT(up_err, 5);
    CHECK(str_ifind(up_err, "exceeded the blob upload quota") && account_get(id)->state == ACC_OK);
    free(up_err);
    jmap_pause = 1;
    LOCKED(S.quota = 2);
    M.failed = 0;
    int n = LOCKED(on_server("Kept draft"));
    push_draft(975, 0, NULL, "<p>with a file</p>");
    WAIT(LOCKED(S.quota) == 1, 5);
    wait_ms(300);
    CHECK(account_get(id)->state == ACC_OK && engine_pending() == 1 && !M.failed);
    push_draft(975, 0, NULL, "<p>with a file, and more</p>"); // does not send the file up again with every word
    wait_ms(300);
    CHECK(LOCKED(S.quota) == 1);
    WAIT(settled() && LOCKED(on_server("Kept draft")) == n + 1, 20);
    M.sent_ok = 0;
    LOCKED(S.quota = 1);
    post(976, "With a file", "you@x.ge", NULL, true);
    WAIT(M.last_sent == 976 && M.sent_ok == 1, 20);
    CHECK(LOCKED(S.quota) == 0 && account_get(id)->state == ACC_OK);
    jmap_pause = 60;
}
static void hanging_disk(void) { // whoever leaves does not wait for it, and what was done is not lost
    extern double jmap_end_wait;
    WAIT(settled(), 30);
    LOCKED(S.down = 1000000);
    push_draft(977, 0, NULL, "<p>before it hung</p>");
    wait_ms(200);
    atomic_store(&hangs, true);
    jmap_end_wait = 1;
    double t = calm_s();
    engine_stop();
    CHECK(calm_s() - t < 4);
    CHECK(!engine_load_blob("anything")); // nothing touches the files any more
    model_clear(); loop_step(0);
    atomic_store(&hangs, false);
    jmap_end_wait = 5;
    engine_start(); // waits until the files are free
    WAIT(by_subject(id, "Kept draft"), 5);
    LOCKED(S.down = 0);
    engine_sync();
    WAIT(settled(), 15);
}
static void polling(void) { // a server that cannot push is asked
    extern atomic_int jmap_poll;
    engine_stop();
    model_clear();
    loop_step(0);
    LOCKED(S.no_events = true);
    jmap_poll = 1;
    engine_start();
    WAIT(settled(), 10);
    in_time("Polled", 6, 2.5);
    int before = LOCKED(S.requests); // and not more often than it should be
    double from = now_s();
    while (now_s() < from + 2) loop_step(0.05);
    CHECK(LOCKED(S.requests) - before <= 6 * (1 + now_s() - from)); // the one that was under way counts too
    jmap_poll = NEVER;
    LOCKED(S.no_events = false);
}

// ── OAuth: the browser is played here ───────────────────────────
static char opened[1100], page[400];
static atomic_int visits;
void open_uri(const char *uri, const char *tok) { (void)tok; here(); snprintf(opened, sizeof opened, "%s", uri); atomic_fetch_add(&visits, 1); }
static void visit(const char *query, const char *path) { // "GET path?query" to the port in redirect_uri
    const char *p = strstr(opened, "redirect_uri=http%3A%2F%2F127.0.0.1%3A");
    struct sockaddr_in at = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK), .sin_port = htons((u16)(p ? atoi(p + 38) : 0))};
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    char t[600];
    page[0] = 0;
    if (!connect(fd, (struct sockaddr *)&at, sizeof at)) {
        int n = snprintf(t, sizeof t, "GET %s?%s HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n", path, query);
        CHECK(write(fd, t, (size_t)n) == n);
        size_t got = 0;
        for (ssize_t r; got < sizeof page - 1 && (r = read(fd, page + got, sizeof page - 1 - got)) > 0; got += (size_t)r) {}
        page[got] = 0;
    }
    close(fd);
}
static const char *part(const char *name) { // of the address that was opened
    static char out[3][200];
    static int turn;
    char *to = out[turn = (turn + 1) % 3], key[40];
    snprintf(key, sizeof key, "&%s=", name);
    const char *s = strstr(opened, key);
    snprintf(to, 200, "%.*s", s ? (int)strcspn(s + strlen(key), "&") : 0, s ? s + strlen(key) : "");
    return to;
}
static void by_browser(void) {
    static SetupState st;
    S.foreign = S.agreed = false;
    pthread_mutex_lock(&S.mu);
    S.oauth = true; S.rotates = true; S.leaked = false;
    pthread_mutex_unlock(&S.mu);
    account_ways("me@x.ge", "", &st);
    WAIT(st.done, 5);
    CHECK(st.ok && st.ways == (WAY_PASSWORD | WAY_BROWSER | WAY_CODE) && !visits);
    LOCKED(S.no_pkce = true); // then the code can be caught by others: only the way without a browser
    account_ways("me@x.ge", "", &st);
    WAIT(st.done, 5);
    CHECK(st.ways == (WAY_PASSWORD | WAY_CODE));
    LOCKED((S.no_pkce = false, S.other_issuer = true)); // metadata that speaks for somebody else
    account_ways("me@x.ge", "", &st);
    WAIT(st.done, 5);
    CHECK(st.ways == WAY_PASSWORD);
    LOCKED(S.other_issuer = false);
    // The host rules are those of the password
    account_ways("me@z.ge", "", &st);
    WAIT(st.done, 5);
    CHECK(!st.ok && st.needs_ok && str_eq(st.host, "api.x.ge"));

    account_sign_in("me@x.ge", "", WAY_BROWSER, &st);
    WAIT(*st.visit && visits == 1, 5);
    CHECK(str_starts(opened, "https://api.x.ge/oauth/authorize?tenant=1&response_type=code&client_id=client%207%26&") && str_eq(part("code_challenge_method"), "S256"));
    CHECK(strlen(part("state")) == 43 && strlen(part("code_challenge")) == 43 && str_eq(part("scope"), "offline_access%20urn%3Aietf%3Aparams%3Ajmap%3Amail") && str_eq(part("login_hint"), "me%40x.ge"));
    CHECK(strstr(S.asked_for, "\"scope\":\"offline_access urn:ietf:params:jmap:mail\"")); // Stalwart 1 refuses later what is not named here
    pthread_mutex_lock(&S.mu);
    snprintf(S.challenge, sizeof S.challenge, "%s", part("code_challenge"));
    snprintf(S.code, sizeof S.code, "right/code");
    pthread_mutex_unlock(&S.mu);
    char q[300];
    visit("code=stolen&state=guessed", "/callback"); // some web page tries its luck
    CHECK(strstr(page, " 404 ") && !st.done);
    visit("", "/favicon.ico");
    CHECK(strstr(page, " 404 "));
    snprintf(q, sizeof q, "code=right%%2Fcode&state=%s", part("state"));
    visit(q, "/callback");
    CHECK(strstr(page, " 200 ") && strstr(page, "no-store"));
    WAIT(st.done, 5);
    CHECK(st.ok && !st.needs_ok && str_eq(st.url, "https://api.x.ge/session") && LOCKED(S.registered) == 1);
    if (!st.ok) printf("  %s\n", st.text);
    visit(q, "/callback"); // the port is closed again
    CHECK(!*page);
    CHECK(engine_add_account("me@x.ge", "Me", st.url, NULL, NULL, true) == id && account_get(id)->oauth);
    WAIT(settled(), 10);
    CHECK(email_count(id) >= MAX_MAIL);

    // Said no, and changed one's mind
    account_sign_in("me@x.ge", "", WAY_BROWSER, &st);
    WAIT(visits == 2 && *st.visit, 5);
    snprintf(q, sizeof q, "error=access_denied&state=%s", part("state"));
    visit(q, "/callback");
    WAIT(st.done, 5);
    CHECK(!st.ok && strstr(st.text, "did not allow"));
    account_sign_in("me@x.ge", "", WAY_BROWSER, &st);
    WAIT(visits == 3 && *st.visit, 5);
    double t = now_s();
    account_sign_in_stop(&st);
    WAIT(st.done, 5);
    CHECK(!st.ok && now_s() - t < 40); // the browser would have minutes
}
static int kid(void) { for (int i = 0; i < account_count(); i++) if (account_at(i)->parent == id) return account_at(i)->id; return 0; }
static void token_runs_out(void) { // two accounts, many threads, one refresh token that works once
    LOCKED(S.shares = true);
    engine_sync();
    WAIT(kid(), 5);
    int k = kid();
    WAIT(account_get(k)->state == ACC_OK && account_get(k)->sync >= 1 && email_count(k) >= MAX_MAIL, 10);
    CHECK(str_eq(account_get(k)->email, "team") && account_get(k)->readonly && account_get(k)->oauth && !account_get(k)->can_send_later);
    for (int round = 0; round < 5; round++) {
        LOCKED(S.access += 100); // all that is out there is void
        extern atomic_int jmap_renew_pause;
        jmap_renew_pause = 0;
        int before = LOCKED(S.refreshes);
        engine_sync();
        WAIT(LOCKED(S.refreshes) > before, 5);
        WAIT(settled() && account_get(k)->state == ACC_OK, 10);
        char s[30];
        snprintf(s, sizeof s, "After renewal %d", round);
        pthread_mutex_lock(&S.mu);
        new_mail(s, s);
        pthread_mutex_unlock(&S.mu);
        engine_sync();
        WAIT(by_subject(id, s) && by_subject(k, s), 10);
    }
    CHECK(LOCKED(S.reused) == 0 && !LOCKED(S.leaked));
    // One stream speaks for both
    LOCKED(S.event = "A"); // the first word on a stream makes the account look for itself what it has missed: not what is meant here
    WAIT(!LOCKED(S.event), 5);
    all_quiet(); // so that only the push can bring it
    pthread_mutex_lock(&S.mu);
    new_mail("Pushed to the other", "p");
    S.event = "B";
    pthread_mutex_unlock(&S.mu);
    WAIT(by_subject(k, "Pushed to the other"), 5);
    CHECK(!by_subject(id, "Pushed to the other"));
    LOCKED(S.event = "A");
    WAIT(by_subject(id, "Pushed to the other"), 5);
    // The keyring is closed just when a token is renewed: said so, and saved at the next refresh
    LOCKED(S.access += 100);
    secrets_shut = true;
    int n_ = LOCKED(S.refreshes);
    engine_sync();
    WAIT(LOCKED(S.refreshes) > n_ && account_get(id)->unsaved, 10);
    WAIT(settled() && account_get(k)->state == ACC_OK, 10);
    for (double on = now_s() + 0.3; now_s() < on;) loop_step(0.02);
    CHECK(account_get(id)->unsaved); // still, when the other account has the new token as well
    secrets_shut = false;
    keyring_changed(NULL);
    WAIT(!account_get(id)->unsaved, 5);
    WAIT(settled(), 5);
    // After a restart the newest refresh token is there
    engine_stop();
    model_clear();
    loop_step(0);
    LOCKED(S.access += 100);
    engine_start();
    WAIT(settled() && account_get(k) && account_get(k)->parent == id && account_get(k)->state == ACC_OK, 10);
    CHECK(LOCKED(S.reused) == 0 && email_count(k) >= MAX_MAIL);
    // Not shared any more
    LOCKED(S.shares = false);
    engine_sync();
    WAIT(!account_get(k) && email_count(k) == 0, 5);
    // Ended by the server: said so, once, and no hammering
    LOCKED((S.revoked = true, S.access += 100));
    engine_sync();
    WAIT(account_get(id)->state == ACC_AUTH, 10);
    CHECK(strstr(account_get(id)->error, "Sign in again"));
    int n = all_quiet(); // others may have been under way when it was said
    double end = now_s() + 1;
    while (now_s() < end) loop_step(0.05);
    CHECK(LOCKED(S.requests) == n);
}
static void rights_gone(void) { // the server knows us, and no method for mail any more: nothing that waits is given up, and the person signs in again
    WAIT(settled(), 30);
    M.failed = 0;
    LOCKED(S.no_rights = true);
    push_draft(4100, 0, NULL, "<p>while the rights were gone</p>");
    WAIT(account_get(id)->state == ACC_AUTH, 15);
    CHECK(!M.failed && engine_pending() == 1 && account_get(id)->error && strstr(account_get(id)->error, "no right to read your mail"));
    LOCKED(S.no_rights = false);
    int n = LOCKED(on_server("Kept draft"));
    engine_sync();
    WAIT(settled(), 15);
    CHECK(!M.failed && LOCKED(on_server("Kept draft")) == n + 1);
}
static void by_code(void) {
    static SetupState st;
    LOCKED(S.revoked = false);
    int before = visits;
    account_sign_in("me@x.ge", "", WAY_CODE, &st);
    WAIT(*st.code, 5);
    CHECK(str_eq(st.code, "WDJB-MJHT") && str_eq(st.url, "https://api.x.ge/device") && str_eq(st.visit, "https://api.x.ge/device?c=WDJB-MJHT") && !st.done);
    WAIT(st.done, 10);
    CHECK(st.ok && LOCKED(S.polls) == 2 && visits == before);
    CHECK(engine_add_account("me@x.ge", "Me", st.url, NULL, NULL, true) == id);
    WAIT(settled(), 10);
    LOCKED(S.oauth = false);
    CHECK(engine_add_account("me@x.ge", "Me", "https://api.x.ge/session", NULL, "pw", false) == id && !account_get(id)->oauth); // back to a password
    WAIT(settled(), 10);
}
static void filters(void) {
    static const struct { const char *q, *f; } Q[] = {
        {"hello", "{\"text\":\"hello\"}"}, {"", NULL}, {"in:anywhere", NULL}, {"from:ana subject:\"two words\"", "{\"operator\":\"AND\",\"conditions\":[{\"from\":\"ana\"},{\"subject\":\"two words\"}]}"},
        {"a OR -is:unread", "{\"operator\":\"OR\",\"conditions\":[{\"text\":\"a\"},{\"operator\":\"NOT\",\"conditions\":[{\"notKeyword\":\"$seen\"}]}]}"},
        {"on:2026-12-24", NULL}, {"larger:2M", "{\"minSize\":2097152}"}, {"in:b", "{\"inMailbox\":\"b\"}"}, {"to:me", "{\"operator\":\"OR\",\"conditions\":[{\"to\":\"me@x.ge\"},{\"cc\":\"me@x.ge\"}]}"},
        {"x) y", "{\"operator\":\"AND\",\"conditions\":[{\"text\":\"x\"},{\"text\":\"y\"}]}"}, {"\"", NULL}, {"((((", NULL}, {"-", "{\"text\":\"-\"}"}};
    char *jmap_search_filter(int account, const char *query);
    for (int i = 0; i < COUNT(Q); i++) {
        char *f = jmap_search_filter(id, Q[i].q), want[400];
        snprintf(want, sizeof want, "{\"operator\":\"AND\",\"conditions\":[%s,{\"inMailboxOtherThan\":[\"trash\"]}]}", Q[i].f ? Q[i].f : "");
        if (str_starts(Q[i].q, "on:")) CHECK(f && str_ifind(f, "\"after\":\"2026-12-2"));
        else if (Q[i].f ? !str_eq(f, want) : f != NULL) { bad++; printf("  %s → %s\n", Q[i].q, f ? f : "nothing"); }
        free(f);
    }
    srand(3);
    for (int i = 0; i < 20000; i++) { // whatever is typed: valid JSON, or nothing
        static const char *const BITS[] = {"from:", "-", "(", ")", "\"", " OR ", " ", "x", "in:", "b", "is:unread", "NOT ", "on:", "2026", "\xE1\x83\x90", "larger:", "9", "k", "\\"};
        char q[200] = "";
        for (int k = rand() % 14; k > 0; k--) strcat(q, BITS[rand() % COUNT(BITS)]);
        char *f = jmap_search_filter(id, q);
        Arena a = {0};
        if (f && !json_parse(&a, f, strlen(f))) { bad++; printf("  bad filter for %s: %s\n", q, f); }
        arena_free(&a);
        free(f);
    }
}
static CalEvent parse_event(const char *json) {
    bool jmap_event_from_json(const Json *j, CalEvent *e, bool (*mine)(const char *email, void *user), void *user);
    Arena a = {0};
    CalEvent e = {0};
    CHECK(jmap_event_from_json(json_parse(&a, json, strlen(json)), &e, NULL, NULL));
    arena_free(&a);
    return e;
}
static void maps(void) {
    // The examples of RFC 8984, 6.1 to 6.9, and both editions of the rules
    CalEvent e = parse_event("{\"@type\":\"Event\",\"uid\":\"a8df\",\"title\":\"Some event\",\"start\":\"2020-01-15T13:00:00\",\"timeZone\":\"America/New_York\",\"duration\":\"PT1H\"}");
    CHECK(e.start == time_parse_iso("2020-01-15T18:00:00Z") && e.end - e.start == 3600 && e.busy);
    event_clear(&e);
    e = parse_event("{\"title\":\"April Fool's Day\",\"showWithoutTime\":true,\"start\":\"1900-04-01T00:00:00\",\"duration\":\"P1D\",\"recurrenceRules\":[{\"@type\":\"RecurrenceRule\",\"frequency\":\"yearly\"}]}");
    CHECK(e.all_day && e.start == time_parse_iso("1900-04-01T00:00:00Z") && e.end - e.start == 86400 && str_eq(e.rrule, "FREQ=YEARLY"));
    event_clear(&e);
    e = parse_event("{\"title\":\"Yoga\",\"start\":\"2020-01-07T17:15:00\",\"timeZone\":\"Europe/Berlin\",\"duration\":\"P1DT2H\",\"freeBusyStatus\":\"free\",\"status\":\"cancelled\","
                    "\"recurrenceRule\":{\"frequency\":\"monthly\",\"interval\":2,\"until\":\"2020-10-24T04:00:00\",\"byDay\":[{\"day\":\"mo\",\"nthOfPeriod\":-1},{\"day\":\"fr\"}],\"byMonth\":[\"3\",\"11\"],\"bySetPosition\":[-1],\"firstDayOfWeek\":\"su\"},"
                    "\"recurrenceOverrides\":{\"2020-02-04T17:15:00\":{\"excluded\":true},\"2020-03-03T17:15:00\":{\"title\":\"x\"}},"
                    "\"alerts\":{\"a\":{\"trigger\":{\"offset\":\"-P1DT1H\"}},\"b\":{\"trigger\":{\"offset\":\"PT5M\",\"relativeTo\":\"end\"}}}}");
    CHECK(!e.busy && e.cancelled && e.end - e.start == 26 * 3600 && e.exdates.n == 1 && e.exdates.v[0] == time_parse_iso("2020-02-04T16:15:00Z"));
    CHECK(str_eq(e.rrule, "FREQ=MONTHLY;INTERVAL=2;UNTIL=20201024T020000Z;BYDAY=-1MO,FR;BYMONTH=3,11;BYSETPOS=-1;WKST=SU"));
    CHECK(e.alarms.n == 2 && e.alarms.v[0] == 1500 && e.alarms.v[1] == -1565);
    // Out and in again
    char *json = event_to_json(&e, NULL, "c1");
    CalEvent f = parse_event(json);
    CHECK(f.start == e.start && f.end == e.end && str_eq(f.rrule, e.rrule) && f.exdates.n == 1 && f.exdates.v[0] == e.exdates.v[0] && !f.busy && f.cancelled && str_eq(f.zone, e.zone));
    free(json);
    json = event_to_json(&f, &e, NULL);
    CHECK(str_eq(json, "{}")); // nothing got lost or invented on the way
    free(json);
    json = event_until_json(&e, time_parse_iso("2020-05-04T15:15:00Z"));
    CHECK(str_ifind(json, "\"until\":\"2020-05-04T17:14:59\"") && !str_ifind(json, "count"));
    free(json);
    json = patches_joined_json("{\"a\":1,\"d/x\":null,\"d/y/s\":2}", "{\"d/y\":{\"e\":true},\"a\":3}"); CHECK(str_eq(json, "{\"d/x\":null,\"d/y\":{\"e\":true},\"a\":3}")); free(json);
    CHECK(!patches_joined_json("{\"d/x\":{\"s\":1}}", "{\"d/x/s\":2}") && !patches_joined_json("{\"d\":{}}", "{\"d/x\":null}")); // it would reach into what the first sets
    json = event_exception_json(&e, time_parse_iso("2020-07-07T15:15:00Z"), NULL);
    CHECK(str_eq(json, "{\"recurrenceOverrides/2020-07-07T17:15:00\":{\"excluded\":true}}"));
    free(json);
    event_clear(&e); event_clear(&f);
    // Rubbish must not hurt
    static const char *const BAD[] = {"{\"start\":\"2020-13-41T99:00:00\"}", "{\"start\":5}", "{}", "[]"};
    for (int i = 0; i < COUNT(BAD); i++) {
        bool jmap_event_from_json(const Json *j, CalEvent *e, bool (*mine)(const char *email, void *user), void *user);
        Arena a = {0};
        CalEvent x = {0};
        CHECK(!jmap_event_from_json(json_parse(&a, BAD[i], strlen(BAD[i])), &x, NULL, NULL));
        arena_free(&a);
    }
    CHECK(kw_snooze_time("fosta-snooze-1893456000") == 1893456000 && !kw_snooze_time("$seen") && flag_of_kw("$FLAGGED") == F_STAR && str_eq(kw_of_flag(F_SEEN), "$seen") && !kw_of_flag(F_ATTACH));
}
static void objects(Acc *a, void (*run)(Acc *, Post *), const char *json, const char *gone) {
    Post p = {.kind = T_CONTACT, .ids = (char *[]){(char *)gone}, .n = 1};
    if (json) p.json = json_parse(&p.arena, json, strlen(json));
    CHECK(!json || p.json);
    run(a, &p);
    arena_free(&p.arena);
}
static void groups(void) { // one goes on listing somebody who was deleted
#define GROUP "{\"id\":\"g\",\"uid\":\"ug\",\"kind\":\"group\",\"name\":{\"full\":\"All\"},\"members\":{\"u1\":true,\"u2\":true,\"stranger\":true}}"
    Acc a = {.id = 77};
    objects(&a, jmap_run_objects, "[" GROUP ",{\"id\":\"c1\",\"uid\":\"u1\",\"name\":{\"full\":\"Ana\"}},{\"id\":\"c2\",\"uid\":\"u2\",\"name\":{\"full\":\"Beka\"}}]", NULL);
    CHECK(M.contacts.n == 3 && contact_named("All")->members.n == 2 && contact_named("All")->members.v[1] == contact_named("Beka")->id);
    objects(&a, jmap_run_gone, NULL, "c1");
    objects(&a, jmap_run_objects, "[" GROUP "]", NULL);
    CHECK(M.contacts.n == 2 && contact_named("All")->members.n == 1 && contact_named("All")->members.v[0] == contact_named("Beka")->id);
    Post late = {.a = "c1", .images = (void *[]){image_new(1, 1)}, .n = 1}; // its picture was still on the way
    jmap_run_photo(&a, &late);
    CHECK(M.contacts.n == 2);
    objects(&a, jmap_run_objects, "[{\"id\":\"c9\",\"uid\":\"u1\",\"name\":{\"full\":\"Ana again\"}}," GROUP "]", NULL);
    CHECK(M.contacts.n == 3 && contact_named("All")->members.n == 2);
    jmap_set_free(&a.uid_of);
    model_clear();
}
static void words(void) { // within a sentence, never half a letter
    CHECK(str_eq(CLIP("abc", 3), "abc") && str_eq(CLIP("abcd", 3), "abc") && !CLIP(NULL, 3) && str_eq(CLIP("a\u10D0\u10D1", 6), "a\u10D0") && str_eq(CLIP("\u10D0", 2), "") && str_eq(CLIP("a\u10D0", 4), "a\u10D0"));
    i64 now = 1782000000, from, to; // in June 2026
    CHECK(search_day("2026-12-24", now, &from, &to) && to - from == 86400 && search_day("24.12.2026", now, &from, &to) && search_day("2026", now, &from, &to) && to - from == 365 * 86400);
    CHECK(search_day("3m", now, &from, &to) && from < now - 85 * 86400 && search_day("400d", now, &from, &to));
    CHECK(!search_day("2026-13-45", now, &from, &to) && !search_day("2026-00-10", now, &from, &to) && !search_day("2026-13", now, &from, &to) && !search_day("soon", now, &from, &to));
}
static void results(void) { // whose Authentication-Results may be believed
    void jmap_auth_from_headers(const Json *headers, Email *e);
    static const struct { const char *h; int spf, dkim, dmarc; } H[] = {
        {"[{\"name\":\"Received\",\"value\":\" from a by mx1.x.ge (P) with ESMTP; now\"},{\"name\":\"Authentication-Results\",\"value\":\" mail.x.ge 1;\\r\\n spf=none smtp.helo=a;\\r\\n spf=softfail (x; dkim=pass) smtp.mailfrom=b@c;\\r\\n dkim=fail header.d=q; dkim=pass header.d=c; dmarc=pass\"}]", 2, 1, 1},
        {"[{\"name\":\"Authentication-Results\",\"value\":\"mx.x.ge; spf=pass\"}]", 0, 0, 0}, // no server vouches for it
        {"[{\"name\":\"Received\",\"value\":\"from a by mx.x.ge; now\"},{\"name\":\"Received\",\"value\":\"from b by evil; now\"},{\"name\":\"Authentication-Results\",\"value\":\"mx.x.ge; dmarc=pass\"}]", 0, 0, 0},
        {"[{\"name\":\"Received\",\"value\":\"from a by mx.x.ge; now\"},{\"name\":\"Authentication-Results\",\"value\":\"evil.com; dmarc=pass\"}]", 0, 0, 0},
        {"[{\"name\":\"Authentication-Results\",\"value\":\"mx.x.ge; none\"},{\"name\":\"Received\",\"value\":\"from a by mx.x.ge; now\"},{\"name\":\"Authentication-Results\",\"value\":\"mx.x.ge; dmarc=pass\"}]", 0, 0, 0}};
    for (int i = 0; i < COUNT(H); i++) {
        Arena a = {0};
        Email e = {0};
        vec_push(&e.from, ((Addr){NULL, (char *)"b@c"}));
        const Json *j = json_parse(&a, H[i].h, strlen(H[i].h));
        CHECK(j);
        jmap_auth_from_headers(j, &e);
        if (e.spf != H[i].spf || e.dkim != H[i].dkim || e.dmarc != H[i].dmarc) { bad++; printf("  results %d: %d %d %d\n", i, e.spf, e.dkim, e.dmarc); }
        vec_free(&e.from);
        arena_free(&a);
    }
}
static void demo(void) { // nothing may be written, nobody asked
    char dir[100], cmd[200];
    snprintf(dir, sizeof dir, "/tmp/fosta-demo-%d", (int)getpid());
    int before = LOCKED(S.requests);
    M.demo = true;
    engine_start();
    engine_save_blob("x", "{}");
    CHECK(!engine_load_blob("x") && engine_add_account("a@b.c", "", "", "", "", false) == 0);
    engine_stop();
    CHECK(LOCKED(S.requests) == before);
    M.demo = false;
    (void)cmd;
}
// tests/stores: what an early build left on the disk, closed without a connection: a draft that replaces e5, a
// letter that answers and forwards e6, replaces e5 and has a file, a star for e9, an event given to another calendar. In "two" a
// second account waits with them, and the ids are those of the first one: letters of somebody else here
static int old_store(const char *kind) {
    bool two = str_eq(kind, "two");
    extern atomic_int jmap_settle;
    jmap_settle = 0;
    pthread_mutex_lock(&S.mu);
    for (int i = 0; i < 20; i++) { char s[40]; snprintf(s, sizeof s, two ? "Another %d" : "Mail %d", i + 1); new_mail(s, s); }
    S.mail[4].draft = true;
    S.forgets = true;
    S.no_events = true;
    pthread_mutex_unlock(&S.mu);
    engine_start();
    id = two ? 2 : 1;
    WAIT(M.last_sent == 7 && M.sent_ok == 1, 15); // letters above all
    WAIT(settled() && LOCKED(on_server("Old draft")) == 1, 10);
    CHECK(M.sent_bad == 0 && given("you@x.ge Old letter;") == 1 && LOCKED(on_server("Old letter")) == 1 && LOCKED(S.uploads) == 1);
    CHECK(LOCKED(S.mail[4].dead) == !two); // the older version: deleted only where it surely is ours
    CHECK(LOCKED(S.mail[5].answered) == !two && LOCKED(S.mail[5].forwarded) == !two);
    CHECK(LOCKED(S.mail[8].flagged));
    CHECK(M.failed == 1 && strstr(M.refused, two ? "from before the last update" : "cannot do this")); // said, not swallowed
    int subs = LOCKED(S.submissions);
    again();
    id = two ? 2 : 1;
    WAIT(settled(), 10);
    CHECK(LOCKED(S.submissions) == subs && M.sent_ok == 0 && M.failed == 0);
    engine_stop(); model_clear(); loop_step(0);
    free(S.last);
    printf(bad ? "  store of an early build, %s: %d wrong\n" : "", kind, bad);
    return bad != 0;
}
static void gate(void) { // whoever puts an id into an op says whose it is
    int sets = LOCKED(S.sets), failed = M.failed;
    static const OpType T[] = {OP_KEYWORDS, OP_BOXES, OP_DESTROY, OP_BOX_SET, OP_BOX_DEL, OP_PUT, OP_DEL, OP_ANSWER, OP_WITHDRAW};
    for (int i = 0; i < COUNT(T); i++)
        for (int how = 0; how < 3; how++) {
            Op *o = op_new(T[i], id);
            o->kind = xstrdup("CalendarEvent"); o->json = xstrdup("{}");
            if (how == 0) op_id(o, &o->jids, &o->n, id + 1, "e30"); // of another account
            else if (how == 1) op_word(o, &o->jids, &o->n, "e30");  // nobody has said
            else { op_id(o, &o->jids, &o->n, id, "e30"); op_id(o, &o->jids, &o->n, id + 1, "e31"); } // one of two
            if (T[i] == OP_KEYWORDS) op_word(o, &o->add, &o->n_add, "$flagged");
            engine_push(o);
        }
    Op *o = on_mail(OP_BOXES, "e30");
    op_id(o, &o->add, &o->n_add, id + 1, "b"); // a mailbox of the other one
    engine_push(o);
    CHECK(M.failed == failed + COUNT(T) * 3 + 1 && strstr(M.why, "another account"));
    CHECK(engine_pending() == 0);
    wait_ms(100);
    CHECK(LOCKED(S.sets) == sets && !LOCKED(S.mail[29].dead) && !LOCKED(S.mail[29].flagged) && !LOCKED(S.mail[29].in_b));
    M.failed = failed;
}
// ── Files that lie on the server ────────────────────────────────
static void blob_put(const char *account, const char *bytes, size_t n) {
    int k = 1;
    for (int i = 0; i < S.n_blob; i++) k += str_eq(S.blob[i].account, account);
    typeof(S.blob[0]) *b = &S.blob[S.n_blob++];
    snprintf(b->account, 4, "%s", account); snprintf(b->id, 12, "b%d", k);
    b->p = xmalloc(n + 1); memcpy(b->p, bytes, n); b->n = n;
}
static int there(const char *account, const char *uid, const char **json) { // objects with this uid
    int n = 0;
    pthread_mutex_lock(&S.mu);
    for (int i = 0; i < S.n_obj; i++) if (!S.obj[i].dead && str_eq(S.obj[i].account, account) && strstr(S.obj[i].json, uid)) { n++; if (json) *json = S.obj[i].json; }
    pthread_mutex_unlock(&S.mu);
    return n;
}
static bool holds(const char *json, const char *path, const char *want, size_t n) { // that file of an object of Q, byte by byte
    Arena a = {0};
    const Json *f = json_path(json_parse(&a, json, strlen(json)), path);
    const char *blob = json_str(f, "blobId"), *uri = json_str(f, "href") ? json_str(f, "href") : json_str(f, "uri"), *b64 = uri ? strstr(uri, ";base64,") : NULL;
    Buf b = {0};
    pthread_mutex_lock(&S.mu);
    for (int i = 0; blob && i < S.n_blob; i++) if (str_eq(S.blob[i].account, "Q") && str_eq(S.blob[i].id, blob)) buf_add(&b, S.blob[i].p, S.blob[i].n);
    pthread_mutex_unlock(&S.mu);
    if (b64) base64_decode(b64 + 8, strlen(b64 + 8), &b);
    bool same = b.n == n && !memcmp(b.p, want, n);
    buf_free(&b);
    arena_free(&a);
    return same;
}
static int files_move(void) {
    static char agenda[70000], day[900], photo[5000];
    for (size_t i = 0; i < sizeof agenda; i++) agenda[i] = (char)(i * 7 + i / 251);
    for (size_t i = 0; i < sizeof day; i++) day[i] = (char)(i * 13);
    for (size_t i = 0; i < sizeof photo; i++) photo[i] = (char)(i * 31);
    extern atomic_int jmap_poll;
    jmap_poll = 1;
    S.objects = S.no_events = true;
    S.max_calls = 16;
    blob_put("A", photo, sizeof photo); blob_put("A", agenda, sizeof agenda); blob_put("A", day, sizeof day);
    blob_put("A", photo, sizeof photo); blob_put("A", agenda, sizeof agenda); // read only once it cannot be: what was read before is in the cache
    blob_put("Q", "strange", 7); blob_put("Q", "stranger", 8); blob_put("Q", "strangest", 9); // the same names for other files
    enum { CASES = 6 }; // 0: known; 1: refused; 2: dropped; 3: cannot be read; 4: closed meanwhile; 5: the answer is lost
    for (int i = 0; i < CASES; i++) {
        Buf e = {0}, c = {0};
        buf_fmt(&e, "{\"uid\":\"ev%d\",\"@type\":\"Event\",\"title\":\"T%d\",\"calendarIds\":{\"home\":true},\"start\":\"2031-01-01T10:00:00\",\"timeZone\":\"Etc/UTC\",\"links\":{\"1\":{\"blobId\":\"%s\",\"title\":\"agenda.pdf\"},\"2\":{\"href\":\"https://x.ge/\"}},\"recurrenceOverrides\":{\"2031-01-08T10:00:00\":{\"links\":{\"1\":{\"blobId\":\"b3\"}}}}}", i, i, i == 3 ? "b5" : "b2");
        buf_fmt(&c, "{\"uid\":\"pic%d\",\"@type\":\"Card\",\"name\":{\"full\":\"P%d\"},\"addressBookIds\":{\"home\":true},\"media\":{\"1\":{\"kind\":\"photo\",\"mediaType\":\"image/png\",\"blobId\":\"%s\"}}}", i, i, i == 3 ? "b4" : "b1");
        for (int k = 0; k < 2; k++) { typeof(S.obj[0]) *o = &S.obj[S.n_obj++]; snprintf(o->account, 4, "A"); snprintf(o->kind, 16, "%s", k ? "ContactCard" : "CalendarEvent"); snprintf(o->id, 12, "%s%d", k ? "c" : "v", i); o->json = k ? c.p : e.p; }
    }
    id = engine_add_account("me@x.ge", "Me", "https://api.x.ge/session", "me", "pw", false);
    int other = engine_add_account("other@x.ge", "Other", "https://api.x.ge/session", "other", "pw", false);
#define BOTH (account_get(id)->state == ACC_OK && account_get(other)->state == ACC_OK && account_get(id)->sync >= 1 && account_get(other)->sync >= 1 && engine_pending() == 0)
    WAIT(BOTH && contact_named("P5"), 10);
    for (int i = 0; i < CASES; i++) {
        char uid[2][10], jid[2][10];
        M.failed = 0;
        *M.refused = 0;
        LOCKED(S.files = i < 3 ? i : 0);
        if (i == 3) LOCKED(S.no_files_there = true);
        if (i == 4) LOCKED(S.down = 1000000);
        if (i == 5) LOCKED(S.lose_object = true);
        for (int k = 0; k < 2; k++) {
            const char *kind = k ? "ContactCard" : "CalendarEvent";
            snprintf(uid[k], 10, "\"%s%d\"", k ? "pic" : "ev", i); snprintf(jid[k], 10, "%s%d", k ? "c" : "v", i);
            char *raw = engine_object(id, kind, jid[k]);
            CHECK(raw && strstr(raw, "blobId"));
            Op *o = op_new(OP_PUT, other);
            o->kind = xstrdup(kind); o->temp = 2000 + i * 2 + k;
            o->json = object_moved_json(raw, k ? "{}" : "{\"calendarIds\":{\"home\":true}}", 0, true);
            op_moves(o, id, jid[k]);
            engine_push(o);
            free(raw);
            char ref[12]; // and a change to it right after: that has to wait for the files, not to get lost
            snprintf(ref, sizeof ref, "#%d", 2000 + i * 2 + k);
            o = op_new(OP_PUT, other);
            o->kind = xstrdup(kind); o->json = xstrdup("{\"later\":true}");
            op_id(o, &o->jids, &o->n, other, ref);
            engine_push(o);
        }
        if (i == 4) { again(); LOCKED(S.down = 0); engine_sync(); }
        WAIT(BOTH, 40);
        const char *ev = "{}", *pic = "{}";
        bool stays = i == 2 || i == 3, pic_stays = i == 2; // the picture has been shown, so it is here already
        CHECK(there("A", uid[0], NULL) == stays && there("A", uid[1], NULL) == pic_stays);
        CHECK(there("Q", uid[0], &ev) == !stays && there("Q", uid[1], &pic) == !pic_stays); // once, and no half ones left behind
        if (stays) { CHECK(M.failed == 1 + pic_stays && strstr(M.refused, "stays where it was")); printf("  %s\n", M.refused); }
        else {
            CHECK(M.failed == 0 && holds(ev, "links/1", agenda, sizeof agenda) && strstr(ev, "https://x.ge/") && strstr(ev, "agenda.pdf") && strstr(ev, "\"later\":true"));
            CHECK(holds(ev, "recurrenceOverrides/2031-01-08T10:00:00/links/1", day, sizeof day) && holds(pic, "media/1", photo, sizeof photo) && strstr(pic, "\"later\":true"));
            CHECK(!strstr(ev, "blobId") == (i == 1)); // inside of it only where the server takes it no other way
        }
        LOCKED(S.no_files_there = false);
    }
    engine_stop(); model_clear(); loop_step(0);
    for (int i = 0; i < S.n_obj; i++) free(S.obj[i].json);
    for (int i = 0; i < S.n_blob; i++) free(S.blob[i].p);
    free(S.last);
    printf(bad ? "  files that move: %d wrong\n" : "", bad);
    return bad != 0;
}
// Whose are the ids of an op? (542, 553) Two accounts, and not one letter to go by. Whatever is made for one of them, by whom ever, bears its mark, and only what
// bears a mark that this account has had before is not done
static void card_made(const char *id_, const char *uid) {
    pthread_mutex_lock(&S.mu);
    typeof(S.obj[0]) *o = &S.obj[S.n_obj++];
    snprintf(o->account, 4, "A"); snprintf(o->kind, 16, "ContactCard"); snprintf(o->id, 12, "%s", id_);
    Buf b = {0};
    buf_fmt(&b, "{\"id\":\"%s\",\"uid\":\"%s\",\"@type\":\"Card\",\"name\":{\"full\":\"%s\"},\"addressBookIds\":{\"home\":true}}", id_, uid, uid);
    o->json = b.p;
    pthread_mutex_unlock(&S.mu);
}
static Op *card_moves(int temp, int from, int to, const char *jid) {
    char *raw = engine_object(from, "ContactCard", jid);
    CHECK(raw);
    Op *o = op_new(OP_PUT, to);
    o->kind = xstrdup("ContactCard"); o->temp = temp;
    o->json = object_moved_json(raw ? raw : "{}", "{}", 0, true);
    op_moves(o, from, jid);
    free(raw);
    return o;
}
static Op *card_changes(int account, const char *jid, const char *json) { Op *o = op_new(OP_PUT, account); o->kind = xstrdup("ContactCard"); o->json = xstrdup(json); op_id(o, &o->jids, &o->n, account, jid); return o; }
static bool card_says(const char *account, const char *uid, const char *what) { const char *j = "{}"; char q[40]; snprintf(q, sizeof q, "\"%s\"", uid); return there(account, q, &j) && strstr(j, what); }
static bool card_is(const char *account, const char *uid) { char q[40]; snprintf(q, sizeof q, "\"%s\"", uid); return there(account, q, NULL); }
static int number_of(const char *subject);
static void make_other(int n, const char *subject);
static int marks(void) {
    extern atomic_int jmap_poll;
    jmap_poll = 1;
    S.objects = S.no_events = true;
    S.max_calls = 16;
    for (int i = 0; i < 9; i++) { char a[12], u[12]; snprintf(a, sizeof a, "c%d", i); snprintf(u, sizeof u, "card%d", i); card_made(a, u); }
    static const char *const URLS[] = {"https://api.x.ge/session", "https://new.x.ge/session"};
    id = engine_add_account("me@x.ge", "Me", URLS[0], "me", "pw", false);
    int other = engine_add_account("other@x.ge", "Other", URLS[0], "other", "pw", false);
    WAIT(BOTH && contact_named("card8"), 10);
    // Another host and back, in one run: it is the same mailbox, though there is no letter in it. And one that has nothing at all is judged by its account
    for (int i = 1; i >= 0; i--) {
        LOCKED(S.down = 1000000);
        engine_push(card_changes(id, "c0", i ? "{\"first\":true}" : "{\"second\":true}"));
        wait_ms(50);
        CHECK(engine_add_account("me@x.ge", "Me", URLS[i], "me", "pw", false) == id && engine_add_account("other@x.ge", "Other", URLS[i], "other", "pw", false) == other);
        LOCKED(S.down = 0);
        engine_sync();
        WAIT(BOTH, 20);
        CHECK(!M.failed && card_says("A", "card0", i ? "first" : "second"));
    }
    engine_push(card_moves(3000, id, other, "c1"));
    WAIT(BOTH, 20);
    CHECK(!M.failed && card_is("Q", "card1") && !card_is("A", "card1"));
    // Now it is another one indeed: the only letter is another one there, and so is c2. What waited is not done, though all of it was made without a connection, after a start
    LOCKED(new_mail("Only letter", "only1"));
    engine_sync();
    WAIT(BOTH && by_subject(id, "Only letter"), 20);
    LOCKED(S.down = 1000000);
    again();
    WAIT(contact_named("card2"), 5);
    engine_push(card_changes(id, "c2", "{\"wrong\":true}"));
    wait_ms(50);
    make_other(number_of("Only letter"), "Other letter");
    pthread_mutex_lock(&S.mu);
    for (int i = 0; i < S.n_obj; i++) if (str_eq(S.obj[i].id, "c2")) free(S.obj[i].json), S.obj[i].json = xstrdup("{\"id\":\"c2\",\"uid\":\"stranger\",\"@type\":\"Card\",\"name\":{\"full\":\"stranger\"},\"addressBookIds\":{\"home\":true}}");
    pthread_mutex_unlock(&S.mu);
    CHECK(engine_add_account("me@x.ge", "Me", URLS[1], "me", "pw", false) == id);
    LOCKED(S.down = 0);
    engine_sync();
    WAIT(BOTH && contact_named("stranger"), 20);
    CHECK(M.failed == 1 && strstr(M.refused, "another mail server") && !card_says("A", "stranger", "wrong"));
    // And from then on everything is done: a move out of it (whose second half the other account's worker writes), a change, a move that is called off, one into it
    M.failed = 0;
    engine_push(card_moves(3001, id, other, "c3"));
    engine_push(card_changes(id, "c4", "{\"later\":true}"));
    WAIT(BOTH, 20);
    CHECK(!M.failed && card_is("Q", "card3") && !card_is("A", "card3") && card_says("A", "card4", "later"));
    LOCKED(S.down = 1000000);
    engine_push(card_moves(3002, id, other, "c5"));
    wait_ms(50);
    char *back = engine_move_back(other, "ContactCard", "#3002", id);
    CHECK(str_eq(back, "c5"));
    free(back);
    LOCKED(S.down = 0);
    engine_sync();
    WAIT(BOTH, 20);
    CHECK(!M.failed && !card_is("Q", "card5") && card_is("A", "card5"));
    // The same over a restart, with the second half of a move still to come
    LOCKED(S.down = 1000000);
    engine_push(card_moves(3003, id, other, "c6"));
    wait_ms(50);
    again();
    LOCKED(S.down = 0);
    engine_sync();
    WAIT(BOTH, 20);
    CHECK(!M.failed && card_is("Q", "card6") && !card_is("A", "card6"));
    // From the disk: one with a mark that this account has had, one with a mark that nobody knows, and one without any
    char key[40], were[17] = "";
    Buf b = {0};
    snprintf(key, sizeof key, "op-were/%d", id);
    CHECK(jmap_db_get(jmap_ops_db(), key, &b) && b.n >= 16);
    snprintf(were, sizeof were, "%s", b.p ? b.p : "");
    buf_free(&b);
    const char *const bears[] = {were, "00000000deadbeef", ""};
    for (int i = 0; i < 3; i++) {
        M.failed = 0;
        LOCKED(S.down = 1000000);
        char say[40];
        snprintf(say, sizeof say, "{\"mark%d\":true}", i);
        engine_push(card_changes(id, "c7", say));
        wait_ms(50);
        u64 at = 0;
        if (jmap_db_get(jmap_ops_db(), "op-last", &b)) at = strtoull(b.p, NULL, 10);
        buf_free(&b);
        snprintf(key, sizeof key, "op/%d/%llu", id, (unsigned long long)at);
        CHECK(jmap_db_get(jmap_ops_db(), key, &b));
        char *mark = b.p ? strstr(b.p, "\"whose\":\"") : NULL;
        CHECK(mark && mark[9 + 16] == '"');
        if (mark) { Buf n = {0}; buf_fmt(&n, "%.*s\"whose\":\"%s%s", (int)(mark - b.p), b.p, bears[i], mark + 9 + 16); jmap_db_put(jmap_ops_db(), key, n.p, n.n); jmap_db_commit(jmap_ops_db(), true); buf_free(&n); }
        buf_free(&b);
        writes_left = 0; // the run that ends now writes nothing more over it
        engine_stop(); model_clear(); loop_step(0);
        writes_left = -1;
        engine_start();
        LOCKED(S.down = 0);
        engine_sync();
        WAIT(BOTH, 20);
        snprintf(say, sizeof say, "mark%d", i);
        CHECK((card_says("A", "card7", say) == (i > 0) && M.failed == !i) || (printf("    mark %d: done %d, failed %d\n", i, card_says("A", "card7", say), M.failed), false));
    }
    // The same address and host, and another account: that alone says it
    M.failed = 0;
    LOCKED(S.down = 1000000);
    engine_push(card_changes(id, "c8", "{\"theirs\":true}"));
    wait_ms(50);
    CHECK(engine_add_account("me@x.ge", "Me", URLS[1], "other", "pw", false) == id);
    LOCKED(S.down = 0);
    engine_sync();
    WAIT(BOTH, 20);
    CHECK(M.failed == 1 && !card_says("A", "card8", "theirs"));
    engine_stop(); model_clear(); loop_step(0);
    for (int i = 0; i < S.n_obj; i++) free(S.obj[i].json);
    free(S.last);
    printf(bad ? "  marks: %d wrong\n" : "marks: good\n", bad);
    return bad != 0;
}
// The photo of a contact (502): inside of the card, else as a file, else the rest without it, and then the person is told. And what
// becomes of it here: seen at once, after a restart without the server too, and given back as the server has it when it is refused
static void picture(u32 tone, Buf *out) { // as the model would give it
    Image *im = image_new(320, 384);
    for (int i = 0; i < im->w * im->h; i++) im->px[i] = 0xFF000000 | tone;
    im->opaque = true;
    out->n = 0;
    jpeg_encode(im->px, im->w, im->h, im->w, 92, out);
    image_free(im);
}
static bool toned(const char *name, u32 tone) { // tone 0: it has none
    const Contact *c = contact_named(name);
    const Image *im = c ? c->photo : NULL;
    if (!tone || !im) return c && !tone && !im;
    u32 p = im->px[im->h / 2 * im->w + im->w / 2];
    for (int i = 0; i < 24; i += 8) if (abs((int)(p >> i & 255) - (int)(tone >> i & 255)) > 6) return false;
    return true;
}
static void contact_put(const char *jid, int temp, const char *json, u32 tone, bool pictured) {
    Buf pic = {0};
    if (tone) picture(tone, &pic);
    Op *o = op_new(OP_PUT, id);
    o->kind = xstrdup("ContactCard");
    if (jid) op_id(o, &o->jids, &o->n, id, jid); else o->temp = temp;
    o->json = xstrdup(json);
    if (pictured) o->json = contact_photo_json(o->json, !jid, tone ? &pic : NULL);
    Contact *here = jid ? model_contact(id, jid) : NULL;
    if (here && pictured) { // as the model does, at once
        Image *im = tone ? image_new(320, 384) : NULL;
        for (int i = 0; im && i < im->w * im->h; i++) im->px[i] = 0xFF000000 | tone;
        if (here->photo) image_free(here->photo);
        here->photo = im;
    }
    engine_push(o);
    buf_free(&pic);
}
static bool on_card(const char *uid, const char *key, u32 tone, char *how) { // the server's card of this uid has that picture under this key, and no other photo; how: 'f' a file, 'i' inside
    const char *json;
    if (there("A", uid, &json) != 1) return false;
    Arena a = {0};
    Buf want = {0}, has = {0};
    pthread_mutex_lock(&S.mu);
    const Json *m = json_get(json_parse(&a, json, strlen(json)), "media"), *f = json_get(m, key);
    int photos = 0;
    for (const Json *x = m && m->type == J_OBJ ? m->child : NULL; x; x = x->next) photos += str_eq(json_str(x, "kind"), "photo");
    const char *blob = json_str(f, "blobId"), *uri = json_str(f, "uri");
    for (int i = 0; blob && i < S.n_blob; i++) if (str_eq(S.blob[i].account, "A") && str_eq(S.blob[i].id, blob)) buf_add(&has, S.blob[i].p, S.blob[i].n);
    if (uri && strstr(uri, ";base64,")) base64_decode(strstr(uri, ";base64,") + 8, strlen(strstr(uri, ";base64,") + 8), &has);
    pthread_mutex_unlock(&S.mu);
    if (tone) picture(tone, &want);
    if (how) *how = blob ? 'f' : uri ? 'i' : '-';
    bool ok = tone ? photos == 1 && has.n == want.n && !memcmp(has.p, want.p, want.n) : photos == 0;
    buf_free(&want); buf_free(&has);
    arena_free(&a);
    return ok;
}
static void card_there(const char *cid, const char *more) {
    Buf b = {0};
    buf_fmt(&b, "{\"uid\":\"u-%s\",\"@type\":\"Card\",\"name\":{\"full\":\"%s\"},\"addressBookIds\":{\"home\":true}%s}", cid, cid, more);
    pthread_mutex_lock(&S.mu);
    typeof(S.obj[0]) *o = &S.obj[S.n_obj++];
    snprintf(o->account, 4, "A"); snprintf(o->kind, 16, "ContactCard"); snprintf(o->id, 12, "%s", cid);
    o->json = b.p;
    pthread_mutex_unlock(&S.mu);
}
static int contact_photos(void) {
    extern atomic_int jmap_poll;
    enum { RED = 0xC02030, GREEN = 0x209040, BLUE = 0x2040C0, GOLD = 0xD0A020 };
    jmap_poll = 1;
    S.objects = S.no_events = true;
    S.max_calls = 16;
    Buf old = {0};
    picture(GOLD, &old);
    blob_put("A", old.p, old.n);
    #define MEDIA ",\"media\":{\"a/b\":{\"kind\":\"photo\",\"mediaType\":\"image/jpeg\",\"blobId\":\"b1\"},\"l\":{\"kind\":\"logo\",\"uri\":\"data:image/png;base64,AAAA\"}}"
    for (int i = 0; i < 6; i++) { char cid[8]; snprintf(cid, sizeof cid, "old%d", i); card_there(cid, MEDIA); }
    card_there("bare", "");
    id = engine_add_account("me@x.ge", "Me", "https://api.x.ge/session", "me", "pw", false);
    WAIT(settled() && toned("old5", GOLD), 15);
    for (int mode = 0; mode < 6; mode++) {
        char cid[8], fresh[20], json[200], how = 0;
        snprintf(cid, sizeof cid, "old%d", mode); snprintf(fresh, sizeof fresh, "u-new%d", mode);
        LOCKED(S.photos = mode);
        M.failed = 0;
        *M.why = 0;
        const bool taken = mode == 0 || mode == 1 || mode == 5;
        // One that is there: its photo, and a number beside it
        contact_put(cid, 0, "{\"phones\":{\"1\":{\"number\":\"77\"}}}", RED, true);
        wait_ms(300);
        WAIT(settled(), 40);
        char uid[20];
        const char *now = "";
        snprintf(uid, sizeof uid, "u-%s", cid);
        bool right = on_card(uid, "a/b", taken ? RED : GOLD, &how) && (there("A", uid, &now) == 1 && !strstr(now, "\"77\"") == (mode == 4)) && strstr(now, "\"l\":{");
        CHECK((right && how == (mode == 0 ? 'i' : 'f')) || (printf("    way %d: %c %.300s\n", mode, how, now), false));
        CHECK((taken ? !M.failed : M.failed == 1 && *M.why && (mode == 4 || strstr(M.why, "photo of old"))) || (printf("    way %d: %d %s\n", mode, M.failed, M.why), false));
        WAIT(toned(cid, taken ? RED : GOLD), 10); // what the server has stands here again
        // The photo alone, and a new contact
        M.failed = 0;
        contact_put(cid, 0, "{}", GREEN, true);
        snprintf(json, sizeof json, "{\"@type\":\"Card\",\"uid\":\"%s\",\"name\":{\"full\":\"new%d\"}}", fresh, mode);
        contact_put(NULL, 5000 + mode, json, BLUE, true);
        wait_ms(300);
        WAIT(settled(), 40);
        CHECK(on_card(uid, "a/b", taken ? GREEN : GOLD, NULL));
        CHECK((mode == 4 ? there("A", fresh, NULL) == 0 : on_card(fresh, "photo", taken ? BLUE : 0, NULL)) || (printf("    way %d: %d of the new one\n", mode, there("A", fresh, NULL)), false));
        CHECK(M.failed == (taken ? 0 : 2) || (printf("    way %d: %d %s\n", mode, M.failed, M.why), false));
        if (mode != 4) { char name[12]; snprintf(name, sizeof name, "new%d", mode); WAIT(toned(name, taken ? BLUE : 0), 10); }
        // Taken away
        if (!taken) continue;
        contact_put(cid, 0, "{}", 0, true);
        WAIT(on_card(uid, "a/b", 0, NULL) && settled(), 20);
        CHECK(there("A", uid, &now) == 1 && strstr(now, "\"l\":{") && !M.failed);
    }
    // Without a server, over a restart; and another program has been at work on the same card meanwhile
    LOCKED(S.photos = 0);
    LOCKED(S.down = 1000000);
    M.failed = 0;
    contact_put("old2", 0, "{}", BLUE, true);
    contact_put("bare", 0, "{}", RED, true);
    contact_put(NULL, 6000, "{\"@type\":\"Card\",\"uid\":\"u-late\",\"name\":{\"full\":\"late\"}}", GREEN, true);
    contact_put("old3", 0, "{}", 0, true);
    again();
    WAIT(toned("old2", BLUE) && toned("bare", RED) && toned("late", GREEN) && toned("old3", 0), 10); // the server cannot be reached yet
    pthread_mutex_lock(&S.mu);
    for (int i = 0; i < S.n_obj; i++) if (str_eq(S.obj[i].id, "old2") || str_eq(S.obj[i].id, "bare")) {
        Buf b = {0};
        buf_fmt(&b, "{\"uid\":\"u-%s\",\"@type\":\"Card\",\"name\":{\"full\":\"%s\"},\"titles\":{\"1\":{\"name\":\"Captain\"}},\"media\":{\"x\":{\"kind\":\"photo\",\"blobId\":\"b1\"},\"y\":{\"kind\":\"photo\",\"blobId\":\"b1\"},\"s\":{\"kind\":\"sound\",\"uri\":\"https://x.ge/s\"}}}", S.obj[i].id, S.obj[i].id);
        free(S.obj[i].json);
        S.obj[i].json = b.p;
    }
    pthread_mutex_unlock(&S.mu);
    LOCKED(S.down = 0);
    engine_sync();
    wait_ms(300);
    WAIT(settled(), 40);
    const char *now = "";
    CHECK(on_card("u-old2", "x", BLUE, NULL) && there("A", "u-old2", &now) == 1 && strstr(now, "Captain") && strstr(now, "sound"));
    CHECK(on_card("u-bare", "x", RED, NULL) && there("A", "u-bare", &now) == 1 && strstr(now, "Captain") && strstr(now, "sound"));
    CHECK(on_card("u-late", "photo", GREEN, NULL) && on_card("u-old3", "a/b", 0, NULL) && !M.failed);
    WAIT(toned("old2", BLUE) && toned("bare", RED) && toned("late", GREEN) && toned("old3", 0), 10);
    // The answer to a new one is lost: there is one, and it has its photo
    LOCKED(S.lose_object = true);
    contact_put(NULL, 6001, "{\"@type\":\"Card\",\"uid\":\"u-lost\",\"name\":{\"full\":\"lost\"}}", RED, true);
    wait_ms(300);
    WAIT(settled(), 40);
    CHECK(on_card("u-lost", "photo", RED, NULL) && !M.failed);
    // The model gives back a picture that came from there: then the file itself goes, not what we would make of it
    Contact *c = contact_named("old4");
    Buf pic = {0};
    CHECK(c && c->photo && engine_photo(((Image *)c->photo)->id, &pic) && pic.n == old.n && !memcmp(pic.p, old.p, old.n));
    buf_free(&pic); buf_free(&old);
    engine_stop(); model_clear(); loop_step(0);
    for (int i = 0; i < S.n_obj; i++) free(S.obj[i].json);
    for (int i = 0; i < S.n_blob; i++) free(S.blob[i].p);
    free(S.last);
    printf(bad ? "  photos of contacts: %d wrong\n" : "photos: good\n", bad);
    return bad != 0;
}
// Take back is pressed when the letter has gone, and the interface has not heard of it yet: it is too late then, too (544)
static void gone_and_not_told(void) {
    WAIT(settled(), 20);
    const int was = LOCKED(S.sendings);
    M.sent_ok = 0;
    post(9101, "Window", "you@x.ge", NULL, false);
    for (int i = 0; i < 100 && LOCKED(S.sendings) == was; i++) usleep(50000);
    usleep(700000);
    CHECK(LOCKED(S.sendings) == was + 1 && !M.sent_ok && engine_on_the_way(id, 9101) && engine_take_back(id, 9101) == TAKEN_TOO_LATE);
    WAIT(M.sent_ok == 1, 5);
    wait_ms(100);
    CHECK(!engine_on_the_way(id, 9101)); // then the outbox knows, and nothing is kept for it
    WAIT(settled(), 5);
}
static int number_of(const char *subject) { const Email *e = by_subject(id, subject); return e ? atoi(e->jid + 1) : 0; }
static void make_other(int n, const char *subject) { // by this id the new server has another letter
    pthread_mutex_lock(&S.mu);
    SMail *m = &S.mail[n - 1];
    snprintf((char *)m->subject, sizeof m->subject, "%s", subject);
    snprintf((char *)m->mid, sizeof m->mid, "other%d", n);
    pthread_mutex_unlock(&S.mu);
}
// The address is added again with another server. What waited has ids that mean something else there: nothing is done to those letters. What was written goes on (542)
static void another_server(void) {
    static const char *const URLS[] = {"https://new.x.ge/session", "https://api.x.ge/session"};
    WAIT(settled(), 20);
    pthread_mutex_lock(&S.mu);
    for (int i = 0; i < S.n; i++) if (str_eq(S.mail[i].subject, "Kept draft") && !S.mail[i].dead) S.mail[i].dead = true, S.mail[i].changed = ++S.state; // of the tests before
    for (int i = 0; i < 4; i++) { char s[20], m[20]; snprintf(s, sizeof s, "Moves %d", i); snprintf(m, sizeof m, "moves%d", i); new_mail(s, m); }
    pthread_mutex_unlock(&S.mu);
    engine_sync();
    WAIT(by_subject(id, "Moves 3"), 10);
    // Only the name of the server is new: what waited is done
    int n = number_of("Moves 0"), asked = LOCKED(S.n);
    char jid[20];
    snprintf(jid, sizeof jid, "e%d", n);
    LOCKED(S.down = 1000000);
    Op *o = on_mail(OP_KEYWORDS, jid);
    op_word(o, &o->add, &o->n_add, "$flagged");
    engine_push(o);
    wait_ms(100);
    M.failed = 0;
    CHECK(engine_add_account("me@x.ge", "Me", URLS[0], "", "pw", false) == id);
    LOCKED(S.down = 0);
    engine_sync();
    WAIT(settled() && LOCKED(S.mail[n - 1].flagged), 20);
    CHECK(atomic_load(&new_host) > 0 && !M.failed && by_subject(id, "Moves 1") && LOCKED(S.n) == asked);
    // The session leaves out the account for mail, for a moment: that is no other server
    LOCKED(S.no_mail = 1);
    again();
    wait_ms(300);
    engine_sync();
    WAIT(!LOCKED(S.no_mail) && settled(), 10);
    o = on_mail(OP_KEYWORDS, jid);
    op_word(o, &o->remove, &o->n_remove, "$flagged");
    engine_push(o);
    engine_sync();
    for (int i = 0; i < 100 && LOCKED(S.mail[n - 1].flagged); i++) engine_sync(), wait_ms(100);
    CHECK(!LOCKED(S.mail[n - 1].flagged) && !M.failed && by_subject(id, "Moves 1"));
    // Another one. A letter to be destroyed, one for the trash, one to be starred, a draft to be replaced; a new letter; and one whose answer never came
    clear_several();
    in_doubt = M.sent_ok = M.sent_bad = 0;
    LOCKED(S.no_record_at = 1);
    push_draft(9200, 0, NULL, "<p>one</p>");
    WAIT(settled() && LOCKED(on_server("Kept draft")) == 1, 10);
    const int old = only_draft("Kept draft"), a = number_of("Moves 1"), b = number_of("Moves 2"), c = number_of("Moves 3");
    post(9201, "In doubt", "you@x.ge", NULL, false);
    WAIT(given("you@x.ge In doubt;") == 1, 10);
    LOCKED(S.down = 1000000);
    snprintf(jid, sizeof jid, "e%d", a);
    o = on_mail(OP_DESTROY, jid); op_id(o, &o->remove, &o->n_remove, id, "inbox"); engine_push(o);
    snprintf(jid, sizeof jid, "e%d", b);
    o = on_mail(OP_BOXES, jid); op_id(o, &o->add, &o->n_add, id, "trash"); op_id(o, &o->remove, &o->n_remove, id, "inbox"); engine_push(o);
    snprintf(jid, sizeof jid, "e%d", c);
    o = on_mail(OP_KEYWORDS, jid); op_word(o, &o->add, &o->n_add, "$flagged"); engine_push(o);
    push_draft(9200, 0, NULL, "<p>one, and more</p>");
    post(9202, "Goes on", "you@x.ge", NULL, true);
    wait_ms(200);
    make_other(a, "Other 1"); make_other(b, "Other 2"); make_other(c, "Other 3"); make_other(old, "Other draft");
    M.failed = 0;
    CHECK(engine_add_account("me@x.ge", "Me", URLS[1], "", "pw", false) == id);
    o = on_mail(OP_KEYWORDS, jid); op_word(o, &o->add, &o->n_add, "$flagged"); engine_push(o); // the interface has not heard of it yet
    LOCKED((S.down = 0, S.no_record_at = 0));
    engine_sync();
    WAIT(settled() && by_subject(id, "Other 3") && M.sent_ok == 1 && in_doubt, 40);
    wait_ms(500);
    CHECK(!LOCKED(S.mail[a - 1].dead) && !LOCKED(S.mail[b - 1].trash) && !LOCKED(S.mail[c - 1].flagged) && !LOCKED(S.mail[old - 1].dead));
    CHECK((M.sent_ok == 1 && in_doubt == 1 && given("you@x.ge Goes on;") == 1 && given("you@x.ge In doubt;") == 1) || (printf("    sent %d, doubt %d, given %d and %d\n", M.sent_ok, in_doubt, given("you@x.ge Goes on;"), given("you@x.ge In doubt;")), false));
    CHECK(LOCKED(on_server("Kept draft")) == 1 && M.failed >= 3 && strstr((account_get(id)->error ? account_get(id)->error : ""), "another mail server"));
    CHECK(by_subject(id, "Other 1") && !by_subject(id, "Moves 1") && !by_subject(id, "Moves 3"));
    // And over a restart: nothing of it comes back
    again();
    WAIT(settled() && by_subject(id, "Other 3"), 10);
    CHECK(!LOCKED(S.mail[c - 1].flagged) && by_subject(id, "Other 2"));
}
int main(int argc, char **argv) {
    if (argc > 1 && str_eq(argv[1], "photos")) { M.thread = pthread_self(); loop_init(); return contact_photos(); }
    if (argc > 1 && str_eq(argv[1], "marks")) { M.thread = pthread_self(); loop_init(); return marks(); }
    if (argc > 1 && str_eq(argv[1], "files")) { M.thread = pthread_self(); loop_init(); return files_move(); }
    if (argc > 2) { M.thread = pthread_self(); loop_init(); return old_store(argv[2]); }
    char dir[] = "/tmp/fosta-jmap-XXXXXX", env[100];
    if (!mkdtemp(dir)) return 1;
    snprintf(env, sizeof env, "%s/data", dir); setenv("XDG_DATA_HOME", env, 1);
    snprintf(env, sizeof env, "%s/cache", dir); setenv("XDG_CACHE_HOME", env, 1);
    M.thread = pthread_self();
    loop_init();
    extern atomic_int jmap_poll;
    jmap_poll = NEVER;
    if (argc > 1 && str_eq(argv[1], "nothing")) { setting_up(); first_sync(); nothing_known(); engine_stop(); model_clear(); printf(bad ? "%d wrong\n" : "nothing known: good\n", bad); return bad != 0; }
    if (argc > 1 && str_eq(argv[1], "ended")) { setting_up(); first_sync(); for (int i = 0; i < 6; i++) ended_anywhere(); engine_stop(); model_clear(); printf(bad ? "%d wrong\n" : "ended: good\n", bad); return bad != 0; }
    if (argc > 1 && str_eq(argv[1], "packed")) { setting_up(); first_sync(); packed_quote(); engine_stop(); model_clear(); printf(bad ? "%d wrong\n" : "packed: good\n", bad); return bad != 0; }
    if (argc > 1 && str_eq(argv[1], "another")) { setting_up(); first_sync(); gone_and_not_told(); another_server(); engine_stop(); model_clear(); printf(bad ? "%d wrong\n" : "another: good\n", bad); return bad != 0; }
    if (argc > 1 && str_eq(argv[1], "never")) { setting_up(); first_sync(); never_deleted(); engine_stop(); model_clear(); printf(bad ? "%d wrong\n" : "never: good\n", bad); return bad != 0; }
    if (argc > 1 && str_eq(argv[1], "full")) { setting_up(); first_sync(); full_disk(); engine_stop(); model_clear(); printf(bad ? "%d wrong\n" : "full: good\n", bad); return bad != 0; }
    if (argc > 1 && str_eq(argv[1], "later")) { setting_up(); first_sync(); made_unnoted(); deleted_later(); sent_elsewhere(); engine_stop(); model_clear(); printf(bad ? "%d wrong\n" : "later: good\n", bad); return bad != 0; }
    if (argc > 1 && str_eq(argv[1], "parts")) { setting_up(); first_sync(); parts_full_and_cut(); engine_stop(); model_clear(); printf(bad ? "%d wrong\n" : "parts: good\n", bad); return bad != 0; }
    if (argc > 1 && str_eq(argv[1], "cutback")) { setting_up(); first_sync(); undone_and_cut(); engine_stop(); model_clear(); printf(bad ? "%d wrong\n" : "cutback: good\n", bad); return bad != 0; }
    if (argc > 1 && str_eq(argv[1], "told")) { setting_up(); first_sync(); told_and_ordered(); engine_stop(); model_clear(); printf(bad ? "%d wrong\n" : "told: good\n", bad); return bad != 0; }
    if (argc > 1 && str_eq(argv[1], "records")) { setting_up(); first_sync(); any_record_lost(); engine_stop(); model_clear(); printf(bad ? "%d wrong\n" : "records: good\n", bad); return bad != 0; }
    if (argc > 1 && str_eq(argv[1], "ends")) { setting_up(); first_sync(); small_ends(); engine_stop(); model_clear(); printf(bad ? "%d wrong\n" : "ends: good\n", bad); return bad != 0; }
    if (argc > 1 && str_eq(argv[1], "last")) { setting_up(); first_sync(); stumbles(); versions_left(); doubt_cut(); engine_stop(); model_clear(); printf(bad ? "%d wrong\n" : "last: good\n", bad); return bad != 0; }
    if (argc > 1 && str_eq(argv[1], "doubt")) { setting_up(); first_sync(); again_anywhere(); full_and_cut(); full_and_lost(); engine_stop(); model_clear(); printf(bad ? "%d wrong\n" : "doubt: good\n", bad); return bad != 0; }
    if (argc > 1 && str_eq(argv[1], "undone")) { setting_up(); first_sync(); undone_in_time(); undone_and_cut(); refused_drafts(); engine_stop(); model_clear(); printf(bad ? "%d wrong\n" : "undone: good\n", bad); return bad != 0; }
    if (argc > 1 && str_eq(argv[1], "joined")) { setting_up(); first_sync(); answers_to_both(); engine_stop(); model_clear(); printf(bad ? "%d wrong\n" : "joined: good\n", bad); return bad != 0; }
    if (argc > 1 && str_eq(argv[1], "several")) { setting_up(); first_sync(); ended_anywhere(); in_several(); engine_stop(); model_clear(); printf(bad ? "%d wrong\n" : "several: good\n", bad); return bad != 0; }
    demo(); maps(); groups(); words(); results(); setting_up(); first_sync(); changes(); trouble(); both_or_neither(); filters(); send_once(); packed_quote(); sealed_once(); refused_untold(); busy_letters(); never_open(); swept(); filed_and_moved(); taken_out(); refused_login(); stolen_server(); locked_keyring(); unlocked_elsewhere(); hanging_keyring(); slept(); left_over(); nothing_known(); ended_anywhere(); in_several(); parts_forgotten(); deleted_later(); stumbles(); versions_left(); doubt_cut(); small_ends(); undone_in_time(); undone_and_cut(); any_record_lost(); told_and_ordered(); refused_drafts(); made_unnoted(); sent_elsewhere(); never_deleted(); drafts_left(); put_off(); taken_back(); hidden_calendars(); strangers(); gate(); full_disk(); again_anywhere(); left_among_drafts(); too_many_notes(); full_and_cut(); parts_full_and_cut(); full_and_lost(); too_much_uploaded(); rights_gone(); hanging_disk(); polling(); comes_in_time(); push_comes_back(); shared_meanwhile(); looked_at(); only_a_calendar(); a_bad_moment(); nobody_to_send(); empty_lists(); counted(); answers_to_both(); made_once(); marked(); named(); by_browser(); token_runs_out(); by_code(); asked_and_gone(); gone_and_not_told(); another_server();
    engine_remove_account(id);
    engine_stop();
    loop_step(0);
    model_clear();
    {
        char cmd[400];
        snprintf(cmd, sizeof cmd, "XDG_DATA_HOME=%s/files XDG_CACHE_HOME=%s/files/cache %s files", dir, dir, argv[0]);
        CHECK(system(cmd) == 0);
        snprintf(cmd, sizeof cmd, "XDG_DATA_HOME=%s/marks XDG_CACHE_HOME=%s/marks/cache %s marks", dir, dir, argv[0]);
        CHECK(system(cmd) == 0);
        snprintf(cmd, sizeof cmd, "XDG_DATA_HOME=%s/photos XDG_CACHE_HOME=%s/photos/cache %s photos", dir, dir, argv[0]);
        CHECK(system(cmd) == 0);
    }
    for (int i = 0; i < 2; i++) { // in a program of its own each: where the files lie is asked once
        char cmd[600];
        const char *kind = i ? "two" : "one";
        snprintf(cmd, sizeof cmd, "mkdir -p %s/old-%s && cp -r tests/stores/24dec-%s %s/old-%s/fosta && XDG_DATA_HOME=%s/old-%s XDG_CACHE_HOME=%s/old-%s/cache %s old %s", dir, kind, kind, dir, kind, dir, kind, dir, kind, argv[0], kind);
        CHECK(system(cmd) == 0);
    }
    free(S.last);
    snprintf(env, sizeof env, "rm -rf %s", dir);
    if (system(env)) bad++;
    printf(bad ? "%d wrong\n" : "jmap: good\n", bad);
    return bad != 0;
}
