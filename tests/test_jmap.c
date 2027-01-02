// uses: base/base.c base/json.c base/loop.c mail/jmap.c mail/jmap_net.c mail/principal.c mail/jmap_auth.c mail/jmap_sync.c mail/jmap_ops.c mail/jmap_bring.c mail/jmap_send.c pim/mime.c pim/mime_head.c pim/mime_write.c mail/jmap_blob.c mail/jmap_search.c mail/jmap_map.c mail/draft_json.c mail/parts.c mail/store.c net/url.c crypto/*.c draw/image*.c sys/box_image.c sys/box.c sys/box_lock.c draw/inflate.c pim/zone.c pim/ics*.c pim/charset.c pim/mime_code.c mail/plain.c
// The engine against a server made of a few lines below: every answer is
// scripted, so that failures a real server rarely shows can be shown. The real
// one is in tests/stalwart.
#include "draw/image.h"
#include "engine_model.h"
#include "some_events.h"
#include "lock_order.h"
#include "mail/draft_json.h"
#include <linux/perf_event.h>
#include <sys/syscall.h>
#include "mail/jmap.h"
#include "mail/jmap_map.h"
#include "mail/parts.h"
#include "pim/pim.h"
#include "crypto/crypto.h"
#include "net/net.h"
#include <math.h>
#include <arpa/inet.h>
#include <stdatomic.h>
#include <sys/socket.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <dirent.h>
#include <errno.h>
#ifdef __SANITIZE_ADDRESS__
#include <sanitizer/lsan_interface.h>
#endif

enum { NEVER = 86400 }; // between two looks for new mail: whatever comes has not been found by one of those
static atomic_int nights; // seconds the machine has slept, for those who ask
// Seen by a program of its own as well, see apart
static struct Both { atomic_bool no_space, ready, wrong; atomic_int full_after, log_written; } before_main, *all_see = &before_main;
__attribute__((constructor)) static void all_see_new(void) { all_see = mmap(NULL, sizeof *all_see, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0); }
#define no_space (all_see->no_space) // the disk is full
#define log_written (all_see->log_written) // so many writes into local.log that went well
#define full_after (all_see->full_after) // so many writes into local.log go well, and then the disk is full
static atomic_bool no_files; // it takes a few words more, and no whole file
static atomic_bool hangs;    // the disk takes what is written, and never says that it has it
static int hang(void) { while (atomic_load(&hangs)) usleep(5000); return 0; }
static atomic_bool store_unsure; // the disk takes what is written into mail-N.log, and cannot say that it is there for certain
static bool is_log(int fd);
static atomic_int log_syncs; // by its name, as mail_to_disk does it
static atomic_long log_end, log_synced;
static atomic_int no_names; // a folder cannot be written down; 2: only the one above that of the copies
static const char *dir_data_of(void);
int fsync(int fd) { struct stat st_, is_; if (atomic_load(&no_names) && !fstat(fd, &st_) && S_ISDIR(st_.st_mode) && (atomic_load(&no_names) == 1 || (!stat(dir_data_of(), &is_) && is_.st_ino == st_.st_ino))) { errno = EIO; return -1; } if (is_log(fd)) atomic_fetch_add(&log_syncs, 1), atomic_store(&log_synced, atomic_load(&log_end)); return hang(); }
static atomic_long log_sure; // local.log: how far it is written, and how far of that is certain when the power goes
static bool is_log(int fd) { char at[40], to[1100]; snprintf(at, sizeof at, "/proc/self/fd/%d", fd); const ssize_t n = readlink(at, to, sizeof to - 1); to[MAX(n, 0)] = 0; return str_ends(to, "/local.log"); }
static bool gone_already(void);
static atomic_long mail_sure; // the same of mail-N.log, the store of an account
static bool is_mail(int fd) { char at[40], to[1100]; snprintf(at, sizeof at, "/proc/self/fd/%d", fd); const ssize_t n = readlink(at, to, sizeof to - 1); to[MAX(n, 0)] = 0; return strstr(to, "/mail-") != NULL; }
static void mail_synced(int fd) { char at[40], to[1100]; struct stat st; snprintf(at, sizeof at, "/proc/self/fd/%d", fd); const ssize_t n = readlink(at, to, sizeof to - 1); to[MAX(n, 0)] = 0; if (strstr(to, "/mail-") && !fstat(fd, &st)) atomic_store(&mail_sure, st.st_size); }
static char swap_link[300], swap_to[300]; // while the next file is being read, this link leads back to that one
static ssize_t read_it(int fd, void *p, size_t n) { if (*swap_link) { char t[310]; snprintf(t, sizeof t, "%s.x", swap_link); syscall(SYS_symlinkat, swap_to, AT_FDCWD, t); syscall(SYS_renameat2, AT_FDCWD, t, AT_FDCWD, swap_link, 0); *swap_link = 0; } return syscall(SYS_read, fd, p, n); }
ssize_t read(int fd, void *p, size_t n) { return read_it(fd, p, n); }
ssize_t __read_chk(int fd, void *p, size_t n, size_t room) { (void)room; return read_it(fd, p, n); } // clang calls this one wherever the size of the buffer is known. Not through read(): it takes that for a call of itself that never comes back
// What was written into local.log and is not certain yet, in its order. A power cut may take the one and leave what came after it
static struct { off_t at; size_t n; } loose_[64]; static int n_loose; static pthread_mutex_t loose_mu = PTHREAD_MUTEX_INITIALIZER;
static atomic_int log_slow; // so many milliseconds until it is certain
static void loose_add(off_t at, size_t n) { pthread_mutex_lock(&loose_mu); if (n_loose == COUNT(loose_)) memmove(loose_, loose_ + 1, sizeof *loose_ * (size_t)--n_loose); loose_[n_loose].at = at, loose_[n_loose++].n = n; pthread_mutex_unlock(&loose_mu); }
static int loose_now(void) { pthread_mutex_lock(&loose_mu); const int n = n_loose; pthread_mutex_unlock(&loose_mu); return n; }
static void loose_sure(int n) { pthread_mutex_lock(&loose_mu); n = MIN(n, n_loose); memmove(loose_, loose_ + n, sizeof *loose_ * (size_t)(n_loose - n)); n_loose -= n; pthread_mutex_unlock(&loose_mu); }
static atomic_int mail_slow; // the same of mail-N.log
static atomic_bool local_unsure; // local.log cannot be made certain just now, everything else can
int fdatasync(int fd) { if ((atomic_load(&store_unsure) && is_mail(fd)) || (atomic_load(&local_unsure) && is_log(fd))) { errno = EIO; return -1; } if (atomic_load(&mail_slow) && is_mail(fd)) usleep((unsigned)atomic_load(&mail_slow) * 1000); if (!gone_already()) mail_synced(fd); if (is_log(fd) && !gone_already()) { const int n = loose_now(); usleep((unsigned)atomic_load(&log_slow) * 1000); if (!gone_already()) atomic_store(&log_sure, atomic_load(&log_end)), loose_sure(n); } return hang(); }
static atomic_int no_room; // so often a new file did not get its words
static bool new_file(int fd) { char at[40], to[1100]; snprintf(at, sizeof at, "/proc/self/fd/%d", fd); const ssize_t n = readlink(at, to, sizeof to - 1); to[MAX(n, 0)] = 0; return strstr(to, "/out/") != NULL; }
static bool refused(int fd) { struct stat st; return (atomic_load(&no_space) || (atomic_load(&no_files) && new_file(fd))) && !fstat(fd, &st) && S_ISREG(st.st_mode); }
// As when the program is killed: after so many writes nothing more reaches the disk, nor the server. See ended_anywhere
static atomic_int writes_left = -1;
static atomic_bool end_seen;
static bool dead(void) { const bool is = !atomic_load(&writes_left); if (is && pthread_equal(pthread_self(), M.thread)) atomic_store(&end_seen, true); return is; }
// Whoever did the last write says nothing after it either: that thread stands still until the interface has seen the end. Else what it had to tell was heard or not, as the machine was quick or slow (1222)
static _Thread_local bool last_write;
static pthread_mutex_t one_write = PTHREAD_MUTEX_INITIALIZER; static _Thread_local bool my_write; // to count a write and to do it is one step: after the last one none is still on its way
static void wrote(void) {
    if (!my_write) return;
    my_write = false;
    pthread_mutex_unlock(&one_write);
    if (!last_write) return;
    last_write = false;
    const double end = now_s() + STEADY; // only for a hang
    while (!atomic_load(&end_seen) && !pthread_equal(pthread_self(), M.thread) && now_s() < end) usleep(1000);
    CHECK(now_s() < end);
}
static void interface_locks(void) { if (!atomic_load(&writes_left) && pthread_equal(pthread_self(), M.thread)) dead(); } // it comes to a lock, which that thread may hold: it has to see the end there
static bool gone_already(void) { return dead(); }
static bool dies_at(int fd) {
    struct stat st;
    if (atomic_load(&writes_left) < 0 || fstat(fd, &st) || !S_ISREG(st.st_mode)) return false;
    pthread_mutex_lock(&one_write);
    const int left = atomic_load(&writes_left);
    if (left > 0) {
        if ((last_write = left == 1)) atomic_store(&end_seen, false);
        atomic_store(&writes_left, left - 1);
        my_write = true;
        return false; // the lock stays until it is done: wrote()
    }
    pthread_mutex_unlock(&one_write);
    return !left;
}
static void writes_are(int n) { pthread_mutex_lock(&one_write); atomic_store(&writes_left, n); if (n < 0) atomic_store(&end_seen, true); pthread_mutex_unlock(&one_write); } // never while one is counted: a worker in the middle of that would set it back. end_seen: who did the last write just after the interface had found that all went through would stand still for an end that nobody sees any more
int unlink(const char *path) { return dead() ? 0 : (int)syscall(SYS_unlinkat, AT_FDCWD, path, 0); }
int rename(const char *a, const char *b) { return dead() ? 0 : (int)syscall(SYS_renameat2, AT_FDCWD, a, AT_FDCWD, b, 0); }
int ftruncate(int fd, off_t n) { return dead() ? 0 : (int)syscall(SYS_ftruncate, fd, n); }
ssize_t write(int fd, const void *p, size_t n) { if (dies_at(fd)) return (ssize_t)n; const bool full = refused(fd); ssize_t did = -1; if (!full) did = syscall(SYS_write, fd, p, n); else if (new_file(fd)) atomic_fetch_add(&no_room, 1); const int e = full ? ENOSPC : errno; wrote(); errno = e; return did; }
ssize_t pwrite(int fd, const void *p, size_t n, off_t at) { if (dies_at(fd)) return (ssize_t)n; const bool full = refused(fd); ssize_t did = -1; if (!full) { if (is_log(fd)) { atomic_fetch_add(&log_written, 1); atomic_store(&log_end, at + (off_t)n); if (atomic_load(&full_after) > 0 && atomic_fetch_sub(&full_after, 1) == 1) atomic_store(&no_space, true); } did = syscall(SYS_pwrite64, fd, p, n, at); if (did > 0 && is_log(fd)) loose_add(at, n); } const int e = full ? ENOSPC : errno; wrote(); errno = e; return did; }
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
#define MARK_A "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
#define MARK_B "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"
#define MARK_C "cccccccccccccccccccccccccccccccccccccc"
typedef struct { int id, made, changed; bool seen, flagged, dead, in_b, trash, draft, answered, forwarded, filed; int part; char mid[80], subject[80];  bool tried, ghost, in_sent; int like, other, mark; bool twins, bare; char cid[80]; } SMail; // twins: with files_go it has a second file of the same name and size, g7, and that is "straw". Its files say which they are, MARK_A and MARK_B, or cid; bare: they do not
// in_sent: it was moved there, after its time had come; ghost: has another id by now, and is not listed under this one, but still answered to; like: the id that it had
static int letter_mark(const char *text) { const char *at = text ? strstr(text, "letter-mark-") : NULL; return at ? atoi(at + 12) : 0; }
typedef struct { char mid[40], who[80]; bool again, refused, filed, got; int mark, part, temp, open; } Meant; // see mean()
static struct Server {
    pthread_mutex_t mu;
    SMail mail[MAX_MAIL * 3];
    int n, state, requests, sets, submissions, sessions, streams, uploads;
    int calls_most, get_most;
    // What goes wrong
    int down;              // so many requests find nobody
    bool by_proxy;         // and it was by way of a proxy
    int busy;              // so many get 503
    bool no_rights;
    bool box_trouble;      // it says that it is in trouble to whoever asks for a mailbox by its name
    bool no_words;         // the server takes no keyword that it does not know
    char asked_for[600];   // the registration of a program
    char *finished; bool lose_import; // see sealed_once
    int import_is; // the letter that the next import makes is this one, or for "many7" the seventh behind it; 0: one that is nowhere else
    bool takes; Buf blobs[4000]; int n_blobs, n_took, marked, dated, late; struct { char mid[40]; size_t size; } took[4000]; // see imports_wait; marked: with a star
    int open_words;        // so many requests had them in them, readable: see never_open
    int session_ms; bool no_stream; // see comes_in_time
    bool half_done;        // the next one goes out, and the letter is not taken from the drafts
    bool no_record; int down_at_sending; // see send_once
    int none_from, none_given[2]; // none_from: only of those from this one on, and all that was known before is there. so often one of those was looked at by itself, an event or a card
    bool none_once;    // gives_none, as soon as one more has been made there
    bool gives_none;   // what is made in the second account is never given back, though it can be found (914)
    bool no_uid_asked; // nobody can look for an event by its uid
    bool exact;        // a patch whose path leads through what is not there is refused, as RFC 8620 has it
    const char *full_at; // in the moment when the server takes a letter for this one, the disk becomes full
    bool no_asking;    // it does not say for good which letters were handed in
    int sorts;         // of the submissions: 0 as they came, whatever is asked, 1 as it is asked, 2 that is refused
    const char *unmade; // a card with this uid cannot be made
    int no_card;       // so often no card is given, and nobody says why
    bool uid_fails;    // or the server fails each time when it is asked for one
    bool says_otherwise; // a new version of the server: it reads the Message-ID of the old letters in another way
    const char *unclear, *unclear_of; // this method, asked with that word in it, is answered with something that is no answer, once
    int lists;         // so often it was asked for all that lies there, and not only how much it is
    int twice_named;   // orders to delete that name the same letter twice
    int no_moving;     // so many orders to put a letter into another mailbox fail for a moment
    int no_forward;    // so many questions for a letter that is to go along whole
    int slips;         // this object is deleted as soon as the first page of them has been given, from 1
    int files_busy;    // so many files of the first account it has no time for
    int no_status;     // and so many questions what became of a letter that was sent
    int no_place;      // the question where this letter lies gets an error, always; -1: of any letter
    bool subs_fail;    // the part of the server that sends letters is down: every question for them fails, and all else goes on
    bool names_strange; // the names that we know are not even names there: whoever asks for them is refused as a whole
    int sub_late; bool holds_on, own_names; // own_names: it gives a letter that is made a Message-ID of its own; so many questions for the submission of a letter come before the server has written it down; no letter for later is called off
    int no_looking;        // so often the look whether these are the same letters gets no answer
    int left_out;          // this letter is left out of every answer, without a word
    int broken;            // this letter cannot be read there: every answer that it would be in is an error. -1: any letter
    bool events_fail;      // so is every question for events
    int no_look_at;        // always, where this letter is among them
    int look_refused;      // and so often the whole request is refused
    const char *box_named; // the mailbox b has another name now, and is asked for by its letters. "": its name is left out where single properties are asked for
    bool card_bare; // the same with cards: only their id
    bool card_deaf; // the question whether these are the same cards gets an error, always
    bool lose_gone;        // the connection breaks before the next order to delete a letter
    bool lose_off;         // a letter for later is called off, and the answer to that is lost
    bool lose_answer;      // the next send is carried out, but its answer is lost
    bool import_twice; // the one whose answer is lost is carried out twice: the first try came late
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
    int others_write;      // so often somebody else changes something in the moment before a contact or an event is written
    const char *changes_say; int changes_asked, read_whole; // what the question for new events ends with, "": with no answer; so often it was asked, and so often for all of them
    int ids_false, no_state, unbound; // so many questions for a uid are answered with "ids": false; so many answers to get name no state, or a number (negative); a contact or an event was made or changed for no state at all
    bool unmoved; Set asked_since; // who asks a second time what has changed since then hears that there is more, and nothing else
    bool get_error;        // or has for that question an error that does not pass
    int same_page, pages_asked; // whoever goes through all of them, page by page, gets so many of the first ones each time (1), or others without end (2), whatever place he asks for; and so often he has asked
    int get_empty;         // so many times it names who is there, and then does not give them
    bool by_page;          // tells what has changed among contacts and events, one on each page; else it cannot say
    const char *event;     // push that this account has changed
    // OAuth
    int count_more, deny_count; // than there are; deny_count: at this count nothing but a calendar is shared any more
    bool empties; int boxes_made; // every list is empty, and nothing is said to be gone; so many mailboxes were to be made
    bool no_sender; int null_asked; // the session names no account for sending; so many questions with none
    int gap, short_list; // a bad moment: so many sessions leave out what is shared, so many lists of letters are empty
    const char *denies; // what is refused of account B, which names mail, calendars and contacts: the first letters of the kinds
    bool oauth, shares, rotates, revoked, no_pkce, other_issuer; // rotates: every refresh token works once; one that is used twice ends it all
    int access, refresh, refreshes, reused, registered, polls; // the numbers of the valid ones
    char challenge[64], code[40], client[40];
    int max_calls, max_get, page, too_many;
    int lower_to, told, over; // lower_to: from the next request on that has more calls it allows only so many, and the session that the engine has says otherwise until it asks for a new one: told. over: so many requests had too many calls for that reason
    bool strict;           // more objects than max_get in one call are refused, as RFC 8620 has it
    int slow_down;         // milliseconds for a file from there
    atomic_int slow;       // milliseconds that the making of a draft takes
    atomic_int slow_letter; // and of a letter that is to go out
    atomic_int slow_gone;   // and of one that is to be deleted
    atomic_int slow_made;   // and of a contact or an event that is to be made
    int slow_file;         // and an upload
    bool lose_draft;       // the answer to the next one is lost
    bool later, held_off; int held; // it takes letters for later; the number of the one that it holds, from 1, and whether that was called off
    i64 held_until;
    bool no_sending;       // no letter is sent, and that is for good, as it says
    int not_now, not_now_at; // so many letters are not sent, for the server has a problem just now. at: as much was written into local.log then
    int forget_import;     // so many finished letters are refused, for the upload is not known any more
    int faster, mismatches; // so often somebody else changes a letter between a question and the order that goes by it
    bool lose_letter; char name[80]; // the same for a letter that is made to be sent, or put into Sent; name: the Message-ID of the last one made
    const char *no_draft;  // it takes none, and this is what it says
    int leaves_out, out_times; // so many times Email/get says nothing at all of this letter
    int file_fails, file_short, file_gone, no_list; // so many downloads of such a file fail, come too short, or are not there; so many questions for the files are answered with "list": false
    bool files_go;         // the file of letter e7 is f7, and is forgotten together with it; a letter with a file it does not know is refused
    int created;           // letters ever made
    int limits;            // so many submissions are put off: "try again later"
    const char *limit_only; // but only for this address
    int quota, has_named, n_named, limit_errors;      // so many are refused as a whole with "rateLimit"
    struct { char email[20]; char status[1600]; } sub[2000]; bool sub_gone[2000]; int theirs, most_subs, list_full, tidied, wrongly_gone, sub_pending, fill_after, cut_at; bool cut_answer; // cut_at: the connection goes at that request, before it arrives or before its answer does
    // what became of each submission; its id is s<number>
    char whole[4000];      // the last letter that was put there, as it came
    char given[20000];     // to whom something was delivered: "address subject;"
    struct { char account[4], kind[16], id[12], *json; bool dead; } obj[4000]; int n_obj, obj_moves; // events and contacts, of account A and of Q, that of "other"
    struct { char account[4], id[12]; char *p; size_t n; } blob[60]; int n_blob;
    int loses;             // so many times it has forgotten what was uploaded when a letter names it
    bool whole_files; struct { char blob[240], name[24], type[24], cid[80], bytes[16]; int in; } file[4000]; int n_file; // whole_files: a letter keeps every file that it was made with, each under a name of its own, which dies with
                           // the letter; in: the letter, or 0: an upload, which is forgotten when the letter that it went into is deleted
    bool all_sure; long sure_then; int unsure; // all_sure: when a version goes that has just been replaced, the disk has to have said that it knows what the files are called now
    int odd_names, odd_total, leaves; // so many lists of drafts have a Message-ID that is a number, a total that is a word, or leave the draft out without a word
    int odd_refusal, long_names; // so many orders to delete are refused with a type that is a number; the names of blobs are so long, and begin alike
    int odd_part, odd_words; // so many lists of files have a part whose blobId is a number; so many letters say "keywords": []
    int steps, step_at, step_how, other_one, stranger, walks, lost_file; // see walk: the request with this number meets something. lost_file: a version was deleted, and one of its files was nowhere else
    bool (*certain)(const char *bytes); // is that file on the disk here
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
    struct { int how, nth, after, times; bool destroy, one_uid; char *late; } card; // what becomes of the nth order that makes a card, or deletes one: see cards_late
    bool no_files_there;   // the files of account A cannot be read just now
    bool no_order; // the state of a query stands only on its first page
    bool people; // it knows who else there is, and says whom a calendar is shared with only when asked for that by name: see P
    bool sieve; struct { char *text; } script[60]; int n_script, on, race, script_sets, no_script; bool lose_script; // it runs scripts: all that were ever uploaded, and the one that is in force. race: so often
                           // another program writes one between our look and our order; no_script: so many downloads fail; lose_script: the order is carried out, and the answer is lost
    int no_query;          // so many searches fail
    int boxes_from, boxes_most; // the last page of mailboxes
    int obj_page, obj_from; // so many events or contacts at once, and it says so; 0: all. obj_from: where the last page began
    bool b_can_go, b_gone, no_trash; int b_asked; const char *b_name, *b_under; // the mailbox b can be deleted; nobody knows a trash; b_asked: 1: its letters were to go with it, 2: they were not
    bool old_lives; int old_did; // at the other host the old server still stands, and carries out an order that was for it
    const char *at;        // the only host that leads to it since the address has moved; at the other one there is nobody. NULL: both
    const char *stand_at;  // with which order; NULL: Email/set
    int no_subs;           // so many questions for what was sent are refused as a whole
    bool bare;             // it gives back every letter that it is asked about, and nothing of it but its id
    bool mute;             // every question for single letters gets an error, in whatever words
    int blind;             // so many orders over a connection over which nobody had asked for the letters since it was opened
    bool stand, stands;    // a worker stands still with an order for letters, after it has looked whether it is to stop and before it is on the wire; and one does
    int swap_down;         // another server has come when a file is fetched, and this letter is another one there
    bool b_empty;          // and here there is no letter
    bool b_mail_gone;      // of the account B only the calendars and the contacts are shared
    int compared;          // so often it was asked whether these are the letters that they were
    char took_into[20]; int early; // the mailbox that the last import named; so many texts were asked for before the look at the letters was answered
    int gave;              // so many uploads, searches for words, and questions with the address of somebody
    int strays, unpinned;  // so many orders found another server at the other end, and did not leave; so many went to whoever is there, of whatever says or changes something
    int knocks;            // so often the session was asked for, also in vain
    int lines;             // so often all connections to it were closed without a word
    char *last;            // the last request
    Meant meant[8000]; int n_meant, last_mark, several_mark; // what the person has given, in this program or in one of its own; the last marks of letters, and of one in parts: a second try of it is the same one
} s_first = {.mu = PTHREAD_MUTEX_INITIALIZER, .several_mark = 1000000, .state = 1, .max_calls = 4, .max_get = 100, .page = 1000};
// The server is in this process, and what it has is seen by a program of its own as well (apart)
static struct Server *s_all;
#define S (*s_all)
__attribute__((constructor)) static void server_new(void) {
    pthread_mutexattr_t both;
    s_all = mmap(NULL, sizeof *s_all, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    memcpy(s_all, &s_first, sizeof s_first);
    pthread_mutexattr_init(&both), pthread_mutexattr_setpshared(&both, PTHREAD_PROCESS_SHARED);
    pthread_mutex_init(&s_all->mu, &both);
#ifdef __SANITIZE_ADDRESS__
    __lsan_register_root_region(s_all, sizeof *s_all); // it is no memory of malloc and no variable: what only the server holds would be called lost
#endif
}

#define LOCKED(x) ({ pthread_mutex_lock(&S.mu); typeof(x) v_ = (x); pthread_mutex_unlock(&S.mu); v_; })
struct HttpClient { atomic_bool stop, streaming; atomic_int nights, line; u64 number, asked; atomic_bool over; };
HttpClient *http_new(void) { return xcalloc(1, sizeof(HttpClient)); }
static struct { HttpClient *v[4000]; atomic_int n; atomic_int used; } ended_; // one that is used after its end is seen
void http_free(HttpClient *c) { atomic_store(&c->over, true); const int i = atomic_fetch_add(&ended_.n, 1); if (i < COUNT(ended_.v)) ended_.v[i] = c; }
bool http_stopped(HttpClient *c) { return atomic_load(&c->stop); }
// As the real one: a connection that the server has closed is opened again without a word, by whatever is asked next, and nobody knows who is there then. Each has a number of its own
static bool line_open(const HttpClient *c) { return c->number && c->line == S.lines; } // under S.mu
static atomic_int shuts_at; // at so many more looks whether a connection is still open the server has just closed them all
bool http_open(HttpClient *c, u64 over) { if (atomic_load(&shuts_at) && atomic_fetch_sub(&shuts_at, 1) == 1) LOCKED(S.lines++); return over && LOCKED(line_open(c) && c->number == over); }
void http_abort(HttpClient *c) { atomic_store(&c->stop, true); } // the next one fails when nothing is running, as with the real one
bool http_proxied(const HttpClient *c) { (void)c; return LOCKED(S.by_proxy); }
void http_awake(HttpClient *c) { if (atomic_load(&c->streaming) && atomic_load(&c->nights) != atomic_load(&nights)) atomic_store(&c->stop, true); } // only what it fell asleep over
void http_res_free(HttpRes *r) { buf_free(&r->body); buf_free(&r->headers); free(r->final_url); *r = (HttpRes){0}; }
const char *http_header(const HttpRes *r, const char *name) {
    for (const char *p = r->headers.p; p && p < r->headers.p + r->headers.n; p += strlen(p) + 1) if (str_istarts(p, name) && p[strlen(name)] == ':') return p + strlen(name) + 2;
    return NULL;
}
int dns_srv(HttpClient *c, const char *name, Srv *out, int max) { (void)c, (void)max; if (!str_eq(name, "_jmap._tcp.x.ge") && !str_eq(name, "_jmap._tcp.y.ge") && !str_eq(name, "_jmap._tcp.z.ge")) return 0; *out = (Srv){.target = "mail.x.ge", .port = 443}; return 1; }

// Servers of other makes: Cyrus and James as they were seen (tests of 31 December). under mu
static struct {
    bool no_list;          // nobody can ask what was sent (James)
    bool own_order;        // the order of the mailboxes is not to be changed, and says so in its way (James)
    bool draft_text; // "$draft":"true"
    int bad_words;  // the keywords of a letter: 1: not said; 2: a string; 3: $draft is no yes or no; 4: no draft, but in no mailbox of those that were sent
    int poor;       // of a letter that is read back: 1: one sign of it, and no length; 2: a file without a length; 3: without bytes to fetch; 4: an empty file has 7 bytes
    bool box_string, edited; // the mailboxes of a letter are a string; the other one of two was written on elsewhere
    int late_gone; double late_at; // 1: the next order to delete a letter meets with a line that breaks, and is carried out some seconds later; then the number of that letter
    bool two;       // two identities, and nothing is kept of them
    bool elsewhere; // another program has changed the signature, and the state is the same as before (James)
    bool no_names, small;  // an identity without an address, and no Identity/set; its extensions are written small (Cyrus)
    int line_ends;         // so many bytes longer is a letter that was imported (James)
    bool deaf_together; int deaf_to; // no answer, ever, where two letters are changed at once; or where this one is
    bool lag; int lag_from; double lag_until; // what came after this one is not found until then, though it is told by the changes (TMail)
    const char *event;     // what has changed, as it calls it; NULL: Email
    int slow_move; // ms for an order that moves e618
    int letters; // a file that is called a letter: 1: refused, as Cyrus does where its lines end otherwise, and the new one lies there all the same; 2: it is written anew, and longer (James)
    bool downloads; int twin_files; bool two_made; // the files of the second one of two have other ids, and 1: other bytes; every letter is made twice
    bool no_structure; int no_file, read_back, lose_read, mute_read; // mute_read: so many times it has only an error for that. it passes over bodyStructure, and says created (James); this file of a letter it drops, from 1; so many letters read back; so many of those answers are lost
    int gate; // the next letter to be sent is given to others, and a gateway before the server answers with this status; below 0: with this refusal of its own, and nothing is done
    const char *lies_in;   // the mailbox of a letter that is no draft, where it is asked for together with its keywords; NULL: Sent
    bool full_at_look;     // the disk is full as soon as it is asked what became of a letter for later
    bool cards_down;       // whoever asks for a card, in whatever way, hears that the server is in trouble
    bool cut_at_move;      // the power goes when a letter is put back among the drafts
    int apart;             // letters are sent from another account than the one that has the mail; 2: from that one, too
    int name_asked, deaf, boxes, list_asked; char box[200], parameters[80];
} X;
static const char *who_asks = "A"; // under mu
static bool signed_in(const char *auth) {
    who_asks = str_eq(auth, "Basic b3RoZXI6cHc=") ? "Q" : "A"; // other:pw
    if (str_eq(who_asks, "Q")) return true;
    char now[40];
    snprintf(now, sizeof now, "Bearer at%d", S.access);
    return auth && (S.oauth ? str_eq(auth, now) && !S.revoked : str_eq(auth, "Basic bWU6cHc="));
}
static i64 came_at(const SMail *m) { return 1700000000 + m->other * 1000000ll + (m->like ? m->like : m->id) * 60; }
static void script_there(const char *text) { S.n_script = MAX(S.n_script, 1); S.on = S.n_script++; S.script[S.on].text = xstrdup(text); } // another program has written it
static bool in_second(const SMail *m, const Json *args) { // Email/query with after and before
    const char *from = json_str(json_get(args, "filter"), "after"), *to = json_str(json_get(args, "filter"), "before");
    return (!from || came_at(m) >= time_parse_iso(from)) && (!to || came_at(m) < time_parse_iso(to));
}
// Who may write here: the server takes no other address, or has no time just now, or forgets one (653). And what it was given last. under mu
static struct { bool on; int busy, deaf, n, refuse; struct { char id[8], email[40]; } who[8]; char *made, *sent; int own, breaks; char *own_source; } W; // deaf: so often nobody is told who may write, below 0 always. breaks: so often the line does, while that one comes
static int long_one;           // a letter longer than one asks for
static i64 long_most;          // so many bytes of a part were asked for last; 0: all
static bool long_cut_always;   // the server gives no more, whatever is asked
static void files_write(JW *w, int in);
static void write_mail(JW *w, const SMail *m, bool full) {
    char id[20];
    snprintf(id, sizeof id, "e%d", m->id);
    jw_obj(w);
    jw_kstr(w, "id", id);
    jw_key(w, "mailboxIds"); jw_obj(w); jw_kbool(w, m->trash ? "trash" : m->in_b ? "b" : "inbox", true); if (m->trash && m->in_b) jw_kbool(w, "b", true); jw_end_obj(w);
    if (S.odd_words && !full && m->draft && S.last && strstr(S.last, "[\"id\",\"keywords\"]")) { S.odd_words--; jw_key(w, "keywords"); jw_raw(w, "[]"); jw_end_obj(w); return; }
    jw_key(w, "keywords"); jw_obj(w); if (m->seen) jw_kbool(w, "$seen", true); if (m->flagged) jw_kbool(w, "$flagged", true); if (m->draft && X.draft_text) jw_kstr(w, "$draft", "true"); else if (m->draft) jw_kbool(w, "$draft", true); if (m->tried) jw_kbool(w, "$fosta-tried", true); if (m->part) { char k[30]; snprintf(k, sizeof k, "fosta-part-%d", m->part); jw_kbool(w, k, true); } jw_end_obj(w);
    if (W.own == m->id && m->id) jw_kstr(w, "blobId", "own"), jw_kstr(w, "header:Bcc", " lawyer@x.ge");
    if (S.whole_files && !full && S.last && strstr(S.last, "\"type\",\"cid\"]")) S.sure_then = atomic_load(&log_sure);
    if (S.whole_files && !full) files_write(w, m->id);
    else if (S.last && !full && !m->filed && strstr(S.last, "\"type\",\"cid\"]")) jw_key(w, "attachments"), jw_raw(w, "[]"), jw_key(w, "htmlBody"), jw_raw(w, "[]");
    else if (m->filed && (S.files_go || (S.last && !full && strstr(S.last, "\"type\",\"cid\"]")))) { // who asks for the files of a letter is told
        Buf list = {0};
        for (int k = 0; k <= m->twins; k++) {
            buf_fmt(&list, "%s{\"blobId\":\"%c%d\",\"name\":\"a.txt\",\"type\":\"text/plain\",\"size\":5", k ? "," : "[", "fg"[k], m->id);
            if (!m->bare) buf_fmt(&list, ",\"cid\":\"%s\"", *m->cid && !k ? m->cid : k ? MARK_B "@file.fosta" : MARK_A "@file.fosta");
            buf_str(&list, "}");
        }
        buf_str(&list, "]");
        jw_key(w, "attachments"); jw_raw(w, list.p);
        if (!full && long_one != m->id) jw_key(w, "htmlBody"), jw_raw(w, "[]");
        buf_free(&list);
        if (!full) jw_kstr(w, "subject", m->subject);
    }
    if (full) {
        char at[24];
        time_iso(at, came_at(m));
        jw_kstr(w, "threadId", id); jw_kstr(w, "receivedAt", at); jw_kint(w, "size", 1000 + (m->like ? m->like : m->id)); jw_kstr(w, "subject", m->subject); jw_kstr(w, "preview", "p");
        char mid[sizeof m->mid + 4];
        snprintf(mid, sizeof mid, "%s%s", S.says_otherwise ? "<" : "", m->mid);
        jw_key(w, "messageId"); jw_arr(w); jw_str(w, mid); jw_end_arr(w);
        jw_key(w, "from"); jw_arr(w); jw_obj(w); jw_kstr(w, "name", "N"); jw_kstr(w, "email", "n@x.ge"); jw_end_obj(w); jw_end_arr(w);
    }
    if (!full && long_one == m->id) {
        jw_key(w, "htmlBody"); jw_raw(w, "[{\"partId\":\"1\",\"type\":\"text/html\"}]");
        jw_key(w, "bodyValues"); jw_raw(w, long_most || long_cut_always ? "{\"1\":{\"value\":\"<p>The beginning\",\"isTruncated\":true}}" : "{\"1\":{\"value\":\"<p>The beginning and the end</p>\",\"isTruncated\":false}}");
    }
    jw_end_obj(w);
}
static SMail *find_mail(const char *id);
static typeof(&S.file[0]) file_there(const char *blob) { for (int i = 0; i < S.n_file; i++) if (str_eq(S.file[i].blob, blob) && (!S.file[i].in || !S.mail[S.file[i].in - 1].dead)) return &S.file[i]; return NULL; }
static void files_write(JW *w, int in) {
    jw_key(w, "attachments"); jw_arr(w);
    for (int i = 0; i < S.n_file; i++) if (S.file[i].in == in) { jw_obj(w); jw_kstr(w, "partId", S.file[i].blob); jw_kstr(w, "blobId", S.file[i].blob); jw_kstr(w, "name", S.file[i].name); jw_kstr(w, "type", S.file[i].type); jw_kint(w, "size", (i64)strlen(S.file[i].bytes)); if (*S.file[i].cid) jw_kstr(w, "cid", S.file[i].cid); jw_end_obj(w); }
    if (S.odd_part) S.odd_part--, jw_raw(w, "{\"partId\":\"9\",\"blobId\":42,\"name\":\"image.png\",\"type\":\"image/png\",\"size\":5}");
    jw_end_arr(w);
    jw_key(w, "htmlBody"); jw_raw(w, "[]");
}
static bool files_take(const Json *part, int in, char no[200]) { // in the order in which they stand in the letter (RFC 8621, 4.1.4)
    for (const Json *x = json_get(part, "subParts") ? json_get(part, "subParts")->child : NULL; x; x = x->next) if (!files_take(x, in, no)) return false;
    const char *blob = json_str(part, "blobId");
    if (!blob) return true;
    const typeof(S.file[0]) *of = file_there(blob);
    if (!of) { snprintf(no, 200, "{\"type\":\"blobNotFound\",\"notFound\":[\"%s\"]}", blob); return false; }
    if (!in) return true;
    typeof(S.file[0]) *f = &S.file[S.n_file++];
    memcpy(f->bytes, of->bytes, sizeof f->bytes);
    f->in = in;
    snprintf(f->blob, sizeof f->blob, "w%d", S.n_file); snprintf(f->name, sizeof f->name, "%s", json_str(part, "name") ? json_str(part, "name") : ""); snprintf(f->type, sizeof f->type, "%s", json_str(part, "type")); snprintf(f->cid, sizeof f->cid, "%s", json_str(part, "cid") ? json_str(part, "cid") : "");
    return true;
}
static void files_die(const SMail *m) {
    if (S.all_sure && m->draft && str_eq(m->subject, "Walked") && atomic_load(&log_sure) == S.sure_then) S.unsure++; // is each of them in another draft that lives, or on the disk here?
    if (!S.whole_files || !m->draft) return;
    for (int i = 0; i < S.n_file; i++) {
        if (S.file[i].in != m->id) continue;
        bool there = false;
        for (int k = 0; k < S.n_file; k++) there |= S.file[k].in && S.file[k].in != m->id && !S.mail[S.file[k].in - 1].dead && str_eq(S.file[k].bytes, S.file[i].bytes);
        if (!there && !S.certain(S.file[i].bytes)) S.lost_file++;
    }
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
// What the person gave, and to whom: every letter that the server takes is compared with it, whichever test it belongs to. Each letter has a mark of its own in its words, so it is known
// which one went, and not only one that is called the same. Nobody else gets it, nobody twice for one order; and when the person hears "sent", everybody whom they named has it. A finished
// message without a mark is known by its Message-ID. open: so many orders for this address have not come yet. again: a second try of one in doubt, which goes only to some
static bool any_letter; // from the store of an earlier version
static void mean(int mark, const char *mid, int part, const Op *o, const char *who) {
    Meant *e = NULL;
    for (int i = 0; i < S.n_meant && !e; i++) if (S.meant[i].mark == mark && (mark || str_eq(S.meant[i].mid, mid)) && S.meant[i].part == part && str_ieq(S.meant[i].who, who)) e = &S.meant[i];
    if (!e) { if (S.n_meant == COUNT(S.meant)) die("more letters than the made-up server has room for"); e = &S.meant[S.n_meant++], *e = (Meant){.mark = mark, .part = part}; snprintf(e->mid, sizeof e->mid, "%s", mid); snprintf(e->who, sizeof e->who, "%s", who); }
    else if (e->temp == o->temp) return; // named twice in one letter
    e->open++, e->temp = o->temp, e->refused = false, e->again |= o->parent != NULL;
}
static void mid_of(const char *letter, char mid[40]);
static void person_gives(Op *o) { // before the engine has it
    if (!o || (o->type != OP_SEND && o->type != OP_FILED) || !o->draft) return;
    Draft *d = o->draft;
    const Addrs *all[] = {&d->to, &d->cc, &d->bcc};
    const char *json = o->json ? o->json : d->sealed;
    char mid[40] = "";
    Piece p;
    int mark = 0;
    pthread_mutex_lock(&S.mu);
    for (int i = 0; i < S.n_meant; i++) { // those that the engine has kept finished go once more, or are said to have arrived
        Meant *e = &S.meant[i];
        if (o->type == OP_FILED) e->filed |= e->temp == o->temp || (o->parent && e->temp == atoi(o->parent));
        else if (!json && o->parent && (d->sign || d->encrypt) && e->temp == atoi(o->parent)) e->open++, e->again = true, e->temp = o->temp;
    }
    if (o->type == OP_SEND && json && parts_many(json)) for (int i = 0; part_at(json, i, &p); i++) {
        char *who;
        mid_of(p.msg, mid), mark = letter_mark(p.msg);
        for (int k = 0; (who = part_to(&p, k)); k++) mean(mark, mid, i, o, who), free(who);
    } else if (o->type == OP_SEND && (json || !(o->parent && (d->sign || d->encrypt)))) {
        if (json) mid_of(json, mid), mark = letter_mark(json);
        else {
            Buf b = {0};
            buf_fmt(&b, "%s%sletter-mark-%d.", d->text ? d->text : "", d->text && *d->text ? "\n" : "", mark = ++S.last_mark);
            free(d->text), d->text = b.p;
        }
        for (int i = 0; i < COUNT(all); i++) for (int k = 0; k < all[i]->n; k++) mean(mark, mid, 0, o, all[i]->v[k].email);
    }
    pthread_mutex_unlock(&S.mu);
}
static int without(int temp) { // so many of those whom the person named have not got this letter, and were not refused
    int n = 0;
    pthread_mutex_lock(&S.mu);
    for (int i = 0; i < S.n_meant; i++) { const Meant *e = &S.meant[i]; n += e->temp == temp && (e->again ? !e->got : e->open > 0) && !e->refused && !e->filed; }
    pthread_mutex_unlock(&S.mu);
    return n;
}
static void said_sent(int temp, Sent how) { const int n = how == SENT_YES && !any_letter ? without(temp) : 0; CHECK(!n || (printf("    letter %d is called sent, and %d have not got it\n", temp, n), false)); }
// Was this order on the disk before the end came? Its own record is asked for, by the name that the engine gives it. Right after it was given: it stands in what has been written, and the end
// has not come. Or after the run, in the file itself, before a new start reads it
static char order_key[60];
static bool order_there;
static void order_noted(int account) {
    Buf last = {0};
    *order_key = 0;
    if (jmap_db_get(jmap_ops_db(), "op-last", &last)) snprintf(order_key, sizeof order_key, "op/%d/%.20s", account, last.p);
    buf_free(&last);
    order_there = atomic_load(&writes_left) > 0 && *order_key && jmap_db_commit(jmap_ops_db(), false) && atomic_load(&writes_left) > 0;
}
static void run_is_over(void) { // killed
    engine_stop(); model_clear(); loop_step(0);
    if (!*order_key || order_there) return;
    Db *file = jmap_db_open("local");
    order_there = jmap_db_has(file, order_key);
    jmap_db_close(file);
}
#define engine_push(o) ({ Op *op__ = (o); const int letter__ = op__ && op__->type == OP_SEND ? op__->account : 0; person_gives(op__); (engine_push)(op__); if (letter__ && atomic_load(&writes_left) >= 0) order_noted(letter__); })
typedef enum { HAS_IT, NOT_NOW, NEVER_ } Comes;
static void goes_to(const SMail *m, const char *who, Comes how) {
    Meant *e = NULL;
    for (int i = 0; i < S.n_meant && !e; i++) if (S.meant[i].part == m->part && S.meant[i].mark == m->mark && (m->mark || str_eq(S.meant[i].mid, m->mid)) && str_ieq(S.meant[i].who, who)) e = &S.meant[i];
    if (e && how == HAS_IT) e->open--, e->got = true;
    if (e && how == NEVER_) e->refused = true;
    CHECK((e && e->open >= 0) || any_letter || (printf("    %s: part %d of \"%s\" <%s>, mark %d, goes to %s\n", e ? "twice" : "not meant for them", m->part, m->subject, m->mid, m->mark, who), false));
}
// Notes of what was sent, by the numbers in their ids: the first `theirs` were made by another program. most_subs: it keeps no more
static int subs_kept(void) { int n = S.theirs; for (int i = 0; i < S.submissions; i++) n += !S.sub_gone[i]; return n; }
// What a server says about the way of a letter, by chance: somebody is left out, or stands there twice, in other letters, with two fates or with something that is none; and somebody whom nobody knows
static struct {
    bool on; u32 r; int astray;
    struct { int meant, got[10], tries, asks, mends; char right[1600]; } of[400]; // by the number in the subject. mends: after so many questions it is put right
} Rep;
static int chance_(int n) { Rep.r = Rep.r * 1103515245u + 12345u; return (int)(Rep.r >> 16) % n; }
static void a_report(const SMail *m, const Json *to, Buf *st, Buf *given) {
    typeof(Rep.of[0]) *k = str_starts(m->subject, "Report ") ? &Rep.of[atoi(m->subject + 7)] : NULL;
    Buf right = {0};
    const bool last = k ? ++k->tries > 2 : chance_(2), whole = !chance_(14), others = !chance_(6);
    const int shape = chance_(4);
    for (const Json *t = to ? to->child : NULL; t; t = t->next) {
        const char *who = json_str(t, "email"), *at = strchr(who, '@');
        const int j = k ? atoi(who + 1) : 0;
        if (k && ((*who != 'p' && *who != 'P') || !(k->meant >> j & 1))) { Rep.astray++; continue; }
        const int way = whole ? 0 : chance_(13);
        bool no = str_starts(who, "nobody"), later = !no && !last && !chance_(5);
        no |= !no && !later && !chance_(5);
        if (way < 2 || (way >= 5 && way <= 8)) later = false, no |= chance_(2); // nobody is told for certain
        const char *const has[] = {"\"delivered\":\"yes\",\"smtpReply\":\"250 2.1.5 OK\"", "\"delivered\":\"queued\",\"smtpReply\":\"451 4.7.1 Try later\"", "\"delivered\":\"queued\",\"smtpReply\":null", "\"delivered\":\"unknown\",\"smtpReply\":\"250 2.1.5 Queued\""};
        const char *const is = no ? "\"delivered\":\"no\",\"smtpReply\":\"550 5.1.2 Mailbox does not exist.\"" : later ? "\"delivered\":\"no\",\"smtpReply\":\"452 4.4.5 Rate limit exceeded, try again later.\"" : has[chance_(4)];
        static const char *const none[] = {"7", "\"no\"", "[]", "null", "true"}, *const odd[] = {"{\"delivered\":\"maybe\"}", "{\"smtpReply\":\"450 later\"}", "{\"delivered\":4}", "{}"};
        char name[120];
        snprintf(name, sizeof name, way == 3 ? "<%s>" : " %s", who);
        if (way == 2) { snprintf(name, sizeof name, " %s", who); for (char *c = name; *c; c++) if (*c >= 'a' && *c <= 'z') *c -= 32; if (strstr(who, "ნინო")) snprintf(name, sizeof name, " %.*s@XN--TODHBE.GE", (int)(at - who), who); }
        buf_fmt(&right, "%s\"%s\":{%s}", right.n ? "," : "", who, is);
        const char *const comma = st->n ? "," : "", *const as = way == 2 || way == 3 ? name + (*name == ' ') : who;
        if (way < 2 && !whole) {}
        else if (way == 4) buf_fmt(st, "%s\"%s\":{%s},\"%s\":{%s}", comma, as, is, as, is);
        else if (way == 5) buf_fmt(st, "%s\"%s\":{\"delivered\":\"yes\"},\"%s\":{\"delivered\":\"no\",\"smtpReply\":\"450 later\"}", comma, as, as);
        else if (way == 6) buf_fmt(st, "%s\"%s\":%s", comma, as, none[chance_(5)]);
        else if (way == 7) buf_fmt(st, "%s\"%s\":%s", comma, as, odd[chance_(4)]);
        else if (way == 8) buf_fmt(st, "%s\"%s\":{\"delivered\":\"no\",\"smtpReply\":\"250 2.0.0 OK\"}", comma, as);
        else buf_fmt(st, "%s\"%s\":{%s}", comma, as, is);
        goes_to(m, who, no ? NEVER_ : later ? NOT_NOW : HAS_IT);
        if (!no && !later) { if (k) k->got[j]++; else buf_fmt(given, "%s %s;", who, m->subject); }
    }
    if (others) buf_fmt(st, "%s\"carol@x.example\":{\"delivered\":\"no\",\"smtpReply\":\"450 4.2.0 Try again later\"}", st->n ? "," : "");
    if (!st->n && !whole && right.n) buf_add(st, right.p, right.n); // {} is no report at all, as many servers give none: that it was taken has to do
    if (whole) st->n = 0, buf_str(st, (const char *const[]){"!7", "![]", "!\"no\"", "!true"}[shape]);
    if (k) k->mends = chance_(9), snprintf(k->right, sizeof k->right, "%s", right.p ? right.p : ""), k->asks = 0;
    buf_free(&right);
}
static void submission(JW *o, const Json *args) {
    const Json *gone = json_get(args, "destroy");
    for (const Json *x = gone ? gone->child : NULL; x; x = x->next) {
        int i = atoi(x->str + 1);
        if (*x->str != 's' || S.sub_gone[i] || (S.sub_pending && i >= S.sub_pending)) S.wrongly_gone++;
        else S.sub_gone[i] = true, S.tidied++;
    }
    if (gone) { Buf b = {0}; json_write(gone, &b); jw_key(o, "destroyed"); jw_raw(o, b.p); buf_free(&b); return; }
    const Json *off_ = json_get(args, "update");
    if (off_ && off_->child) { // a letter for later is called off
        const bool there = !S.sub_gone[atoi(off_->child->key + 1)], is = there && S.held && atoi(off_->child->key + 1) == S.held - 1 && !S.held_off && !S.holds_on;
        char say[90];
        if (is) S.held_off = true;
        snprintf(say, sizeof say, is ? "{\"%s\":null}" : there ? "{\"%s\":{\"type\":\"cannotUnsend\"}}" : "{\"%s\":{\"type\":\"notFound\"}}", off_->child->key);
        jw_key(o, is ? "updated" : "notUpdated"); jw_raw(o, say);
        return;
    }
    const Json *s = json_path(args, "create/s"), *to = json_path(s, "envelope/rcptTo");
    const char *hold = json_str(json_path(s, "envelope/mailFrom/parameters"), "HOLDFOR");
    if (json_path(s, "envelope/mailFrom/parameters")) { Buf b = {0}; json_write(json_path(s, "envelope/mailFrom/parameters"), &b); snprintf(X.parameters, sizeof X.parameters, "%s", b.p); buf_free(&b); }
    SMail *m = find_mail(json_str(s, "emailId"));
    if (S.most_subs && m && subs_kept() >= S.most_subs) { // as Stalwart 1.3.2 says it (366)
        S.list_full++;
        jw_key(o, "notCreated"); jw_raw(o, "{\"s\":{\"type\":\"overQuota\",\"description\":\"There are too many email submissions, please delete some before adding a new one.\"}}");
        return;
    }
    if (S.no_sending && m) { jw_key(o, "notCreated"); jw_raw(o, "{\"s\":{\"type\":\"forbiddenToSend\",\"description\":\"This account may not send\"}}"); return; }
    if (S.not_now && m) { S.not_now--; S.not_now_at = atomic_load(&log_written); jw_key(o, "notCreated"); jw_raw(o, "{\"s\":{\"type\":\"serverUnavailable\"}}"); return; }
    if (S.limit_errors || !m) {
        if (m) S.limit_errors--;
        jw_key(o, "notCreated"); jw_raw(o, m ? "{\"s\":{\"type\":\"rateLimit\"}}" : "{\"s\":{\"type\":\"invalidProperties\",\"description\":\"no such email\"}}");
        return;
    }
    static const char *const FOR[] = {"you@x.ge cc@x.ge nobody@x.ge", "hid@x.ge nobody@g", "den@x.ge"};
    for (const Json *t = to && str_eq(m->mid, "several@x.ge") ? to->child : NULL; t; t = t->next) S.astray += m->part > 2 || !strstr(FOR[m->part], json_str(t, "email"));
    Buf st = {0}, given = {0};
    bool limit = S.limits > 0 && S.limits--;
    if (Rep.on) a_report(m, to, &st, &given);
    for (const Json *t = to && !Rep.on ? to->child : NULL; t; t = t->next) { // as Stalwart says it
        const char *who = json_str(t, "email");
        bool off = limit && (!S.limit_only || str_eq(S.limit_only, who)), no = str_starts(who, "nobody");
        buf_fmt(&st, "%s\"%s\":{\"delivered\":\"%s\",\"smtpReply\":\"%s\"}", st.n ? "," : "", who, off || no ? "no" : "queued",
                no ? "550 5.1.2 Mailbox does not exist." : off ? "452 4.4.5 Rate limit exceeded, try again later." : "451 4.7.1 Try later");
        goes_to(m, who, no ? NEVER_ : off ? NOT_NOW : HAS_IT);
        if (!off && !no) buf_fmt(&given, "%s %s;", who, m->subject);
    }
    if (++S.sendings == S.no_record_at) S.no_record = true;
    if (S.full_at && given.p && strstr(given.p, S.full_at)) S.full_at = NULL, atomic_store(&no_space, true);
    if (S.no_record) { // it goes out, and nothing is written down
        S.no_record = false;
        snprintf(S.given + strlen(S.given), sizeof S.given - strlen(S.given), "%s", given.p ? given.p : "");
        buf_free(&st); buf_free(&given);
        return;
    }
    if (hold) S.held = S.submissions + 1, S.held_off = false, S.held_until = time(NULL) + atoi(hold), given.n = 0; // nobody has it yet
    if (hold && given.p) *given.p = 0;
    snprintf(S.sub[S.submissions].email, sizeof S.sub[0].email, "%s", json_str(s, "emailId"));
    snprintf(S.sub[S.submissions].status, sizeof S.sub[0].status, "%s", st.p ? st.p : "");
    snprintf(S.given + strlen(S.given), sizeof S.given - strlen(S.given), "%s", given.p ? given.p : "");
    char made[40];
    snprintf(made, sizeof made, "{\"s\":{\"id\":\"s%d\"}}", S.submissions++);
    if (S.half_done) S.half_done = false; else m->draft = false, m->tried &= !json_get(json_get(json_get(args, "onSuccessUpdateEmail"), "#s"), "keywords/$fosta-tried"); // cut off between the submission and what is to follow it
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
static bool who_call(const char *verb, const Json *args, JW *o) {
    if (str_eq(verb, "set")) {
        const Json *c = json_path(args, "create");
        for (const Json *x = c ? c->child : NULL; x; x = x->next) {
            char say[200];
            const bool busy = W.busy > 0 && W.busy--;
            if (busy || W.refuse) snprintf(say, sizeof say, "{\"%s\":{\"type\":\"%s\",\"description\":\"E-mail address not configured for this account.\"}}", x->key, busy ? "serverUnavailable" : "invalidProperties");
            else {
                snprintf(W.who[W.n].id, 8, "w%d", W.n), snprintf(W.who[W.n].email, 40, "%s", json_str(x, "email"));
                snprintf(say, sizeof say, "{\"%s\":{\"id\":\"w%d\"}}", x->key, W.n++);
            }
            jw_key(o, busy || W.refuse ? "notCreated" : "created"); jw_raw(o, say);
        }
        return true;
    }
    char st[60];
    snprintf(st, sizeof st, "w%d %s", W.n, W.who[0].email); // another one when the first is called otherwise
    jw_kstr(o, "state", st); jw_key(o, "list"); jw_arr(o);
    for (int i = 0; i < W.n; i++) { jw_obj(o); jw_kstr(o, "id", W.who[i].id); jw_kstr(o, "name", "Me"); jw_kstr(o, "email", W.who[i].email); jw_end_obj(o); }
    jw_end_arr(o);
    jw_key(o, "notFound"); jw_arr(o); // without this word nobody believes that one is gone
    const Json *ids = json_get(args, "ids");
    for (const Json *x = ids && ids->type == J_ARR ? ids->child : NULL; x; x = x->next) {
        bool there = false;
        for (int i = 0; i < W.n; i++) there |= str_eq(W.who[i].id, x->str);
        if (!there) jw_str(o, x->str);
    }
    jw_end_arr(o);
    return true;
}
static void who_hears(char **into, const Json *args) { Buf b = {0}; json_write(args, &b); free(*into); *into = b.p; }
static bool named_call(const char *kind, const char *verb, const Json *args, JW *o) {
    bool cal = str_eq(kind, "Calendar");
    if (str_eq(verb, "set")) {
        const Json *c = json_path(args, "create");
        for (const Json *x = c ? c->child : NULL; x; x = x->next) {
            char made[80];
            snprintf(named_[S.n_named].kind, 16, "%.15s", kind); snprintf(named_[S.n_named].name, 40, "%s", json_str(x, "name") ? json_str(x, "name") : "");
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
// With whom Home is shared, who there is, and what the server says of that. Under S.mu
static struct {
    char with[24][40]; u32 may[24]; int n; // who sees Home, and with which of THEIR_RIGHTS
    const char *out, *in;           // another program takes this one out, or puts that one in, right after the next look
    int form_after;                 // the same, from the next change on
    int form;                       // of the answer about sharing: 1 a list, 2 with something else in it, 3 left out, 4 no list of calendars at all
    int fails, cuts, looks, sets;   // so many of these answers are an error for now, or leave Home out; looks, sets: so often asked, and changed
    bool no_digits, numbers;        // as Stalwart 0.15: "shareWith/7" is refused, and "a7" is another way to write "7"
    int answer;                     // 5 everybody, to whoever it does not find (Stalwart 0.15). Who there is: 1 "ids" is no list, 2 "list" is none, 3 an error at an address that nobody has, 4 the one person it has, to whoever it does not find
    bool hidden;                    // nobody may be looked up
    const char *note[1300]; int notes; bool notes_fail; int notes_form; // what others have shared or taken back; a list of another form
    int from, to;                   // those that the last changes named
    int step;                       // so many of them at once, and that there are more
    const char *stranger;           // the name that Principal/get gives instead of the one it was asked for
    bool twice;                     // two people have dato's address
    bool keeps;                     // it says yes, and leaves everybody all rights
    int who_fails;                  // Principal/get: 1 an error that passes, 2 it leaves out whom it was asked for
    bool mixed;                     // of all calendars: the first with a list as shareWith, the other without a word
    const char *alias_id;           // what stands as "id" of the one with second@x.ge
    int rights_form;                // 1 our own rights are {}, 2 those of the others are, 3 they leave out one that was not given, 4 they leave out one that was, 5 one stands there twice
    int note_cuts;                  // so many answers about new notes leave out the last one
    bool page;                      // of two with one address only the first is named
    bool lags;                      // the next question who those are is answered late
    int crowd;                      // so many other accounts stand in the session before those that count
    int invalid;                    // so many questions who sees it are called wrong
    bool note_first;                // the next answer about new notes leaves out the first one
    bool crowd_mail;                // and these have mail
    int notes_limit;                // so often: there are too many questions just now
    bool stops;                     // right after the next change we may not share it any more
    bool loses;                     // with the next change we lose our own rights, and they get only reading
    bool notes_large, hidden_get;   // all notes at once are too many; nobody may be looked up, but who shares with us is named
    int noted_from, noted_to;       // the page of notes asked for last
    int boxes, box_news;            // so many mailboxes; 1: one has come, shared, of which that is not said, and of another one, which has changed, it is
    u64 chance; bool honest;        // answers by chance, see by_chance; honest: what fits together is also true
    char list_false[40];            // of whom the last list of who sees Home did not say what it is
} PP;
#define ALL_RIGHTS "{\"mayReadFreeBusy\":true,\"mayReadItems\":true,\"mayWriteAll\":true,\"mayWriteOwn\":true,\"mayUpdatePrivate\":true,\"mayRSVP\":true,\"mayShare\":true,\"mayDelete\":true}"
static const char *const THEIR_RIGHTS[] = {"mayReadFreeBusy", "mayReadItems", "mayWriteAll", "mayWriteOwn", "mayUpdatePrivate", "mayRSVP", "mayShare", "mayDelete"};
static int home_at(const char *who) { for (int i = 0; i < PP.n; i++) if (str_eq(PP.with[i], who)) return i; return -1; }
static bool sees_home(const char *who) { return home_at(who) >= 0; }
static void home_out(const char *who) { const int i = home_at(who); if (i < 0) return; PP.n--; memmove(PP.with[i], PP.with[i + 1], sizeof PP.with[0] * (size_t)(PP.n - i)); memmove(&PP.may[i], &PP.may[i + 1], sizeof PP.may[0] * (size_t)(PP.n - i)); }
static void home_gets(const char *who, u32 may) { int i = home_at(who); if (i < 0 && PP.n < COUNT(PP.with)) snprintf(PP.with[i = PP.n++], 40, "%.39s", who); if (i >= 0) PP.may[i] = may; }
static void home_in(const char *who) { if (!sees_home(who)) home_gets(who, 3); }
static u32 rights_in(const Json *x) { u32 may = 0; for (int i = 0; i < COUNT(THEIR_RIGHTS); i++) may |= (u32)json_bool(x, THEIR_RIGHTS[i], false) << i; return may; }
static void rights_out(Buf *b, u32 may, int form) {
    if (form == 2) { buf_str(b, "{}"); return; }
    buf_ch(b, '{');
    for (int i = 0; i < COUNT(THEIR_RIGHTS); i++) if (!(form == 3 && i == 7) && !(form == 4 && i == 1)) buf_fmt(b, "%s\"%s\":%s", b->p[b->n - 1] == '{' ? "" : ",", THEIR_RIGHTS[i], may >> i & 1 ? "true" : "false");
    if (form == 5) buf_str(b, ",\"mayDelete\":true");
    buf_ch(b, '}');
}
static const char *plain_mix(void) { return PP.mixed ? ",\"shareWith\":[]" : ""; }
// Answers by chance. Six people; of each object that the server gives of one of them something may be wrong. What fits together is noted: who got something has to have been shown with
// the very address that stood beside his name there
static const struct { const char *id, *email; } REAL[] = {{"d", "dato@x.ge"}, {"b", "beka@x.ge"}, {"7", "seven@x.ge"}, {"a7", "team@x.ge"}, {"B", "crew@x.ge"}, {"c-1", "carl@x.ge"}};
static struct { char id[40], email[40]; } said_[4000];
static int n_said;
static u32 chance(u32 of) { PP.chance ^= PP.chance << 13, PP.chance ^= PP.chance >> 7, PP.chance ^= PP.chance << 17; return (u32)(PP.chance >> 11) % of; }
static void somebody(Buf *b, int i, bool note) { // one of them, or what the server makes of him
    const char *id_ = REAL[i].id, *email = REAL[i].email;
    const int other = (int)chance(COUNT(REAL)), wrong = (int)chance(50);
    char both[100] = "", name[60], mail[80];
    bool fits = true;
    const char *key = note ? "principalId" : "id", *too = note ? "id" : "principalId";
    if (wrong == 0) id_ = REAL[other].email, fits = false;                                                // an address as his name
    if (wrong == 1) snprintf(both, sizeof both, ",\"%s\":\"%s\"", too, REAL[other].id), fits = other == i;   // two names
    if (wrong == 2 && !PP.honest) id_ = REAL[other].id;                                                     // somebody else's name
    if (wrong == 3 && !PP.honest) email = REAL[other].email;                                                // somebody else's address
    if (wrong == 6) snprintf(both, sizeof both, ",\"%s\":\"%s\"", key, REAL[other].id), fits = false;       // the same name twice
    if (wrong == 7) snprintf(both, sizeof both, ",\"email\":\"%s\"", REAL[other].email), fits = false;
    if (wrong == 8) id_ = "../x", fits = false;
    if (wrong == 9) snprintf(both, sizeof both, ",\"%s\":\"%s\"", too, REAL[other].email), fits = false;    // an address as the second name
    snprintf(name, sizeof name, wrong == 4 ? "" : wrong == 5 ? "\"%s\":[\"%s\"]," : "\"%s\":\"%s\",", key, id_); // NOLINT: none, or a list
    snprintf(mail, sizeof mail, wrong == 10 ? "" : wrong == 11 ? "\"email\":{\"a\":\"%s\"}," : "\"email\":\"%s\",", email); // NOLINT
    if (wrong == 4 || wrong == 5 || wrong == 10 || wrong == 11) fits = false;
    buf_fmt(b, "{%s%s\"name\":\"%s\"%s}", name, mail, REAL[i].id, both);
    if (fits && n_said < COUNT(said_)) snprintf(said_[n_said].id, 40, "%s", id_), snprintf(said_[n_said++].email, 40, "%s", email);
}
static bool chance_call(const char *kind, const char *verb, const Json *args, JW *o, const char **answer) {
    static int some = -1; // of the notes that the query before has named
    static char asked[80];
    const Json *ids = json_get(args, "ids"), *home = json_path(args, "update/home");
    Buf b = {0};
    if (!chance(25)) { *answer = "error"; jw_kstr(o, "type", chance(2) ? "serverFail" : "serverUnavailable"); return true; }
    if (str_eq(kind, "Principal")) {
        if (PP.hidden) { *answer = "error"; jw_kstr(o, "type", "forbidden"); return true; }
        if (str_eq(verb, "query")) snprintf(asked, sizeof asked, "%s", json_str(json_get(args, "filter"), "email") ? json_str(json_get(args, "filter"), "email") : "");
        const bool query = str_eq(verb, "query");
        if (query && json_int(args, "position", 0) && chance(20)) { jw_key(o, "ids"); jw_raw(o, "[]"); return true; }
        int order[COUNT(REAL)], n = 0;
        for (int i = 0; i < COUNT(REAL); i++) {
            bool in = !ids && (str_eq(REAL[i].email, asked) || (i == 1 && str_eq(asked, "second@x.ge")) || (!chance(20) && !ids));
            for (const Json *x = ids ? ids->child : NULL; x; x = x->next) in |= x->type == J_STR && str_eq(x->str, REAL[i].id);
            if (in && chance(30)) order[n++] = i;
        }
        for (int i = n - 1; i > 0; i--) { const int k = (int)chance((u32)i + 1), t = order[i]; order[i] = order[k], order[k] = t; }
        buf_ch(&b, '[');
        for (int i = 0; i < n; i++) for (int k = chance(30) ? 1 : 2; k > 0; k--) { if (b.n > 1) buf_ch(&b, ','); if (query) buf_fmt(&b, "\"%s\"", REAL[order[i]].id); else somebody(&b, order[i], false); }
        buf_ch(&b, ']');
        if (query && chance(3)) jw_kint(o, "total", chance(20) ? n : n + 1); // and sometimes it says so wrongly
        if (chance(40)) jw_key(o, query ? "ids" : "list"), jw_raw(o, b.p);
        if (!query) { jw_key(o, "notFound"); jw_arr(o); for (const Json *x = ids ? ids->child : NULL; x; x = x->next) { bool in = false; for (int i = 0; i < n; i++) in |= str_eq(REAL[order[i]].id, x->str); if (!in && chance(10)) jw_str(o, x->str); } jw_end_arr(o); }
    } else if (str_eq(kind, "ShareNotification") && str_eq(verb, "query") && json_get(args, "position")) {
        some = json_int(args, "position", 0) ? 0 : (int)chance(4);
        jw_key(o, "ids"); jw_raw(o, some == 0 ? "[]" : some == 1 ? "[\"x1\"]" : some == 2 ? "[\"x2\",\"x1\"]" : "[\"x3\",\"x2\",\"x1\"]");
    } else if (str_eq(kind, "ShareNotification") && str_eq(verb, "get") && (!json_get(args, "#ids") || some >= 0)) {
        jw_key(o, "state"); jw_str(o, "n0"); jw_key(o, "list"); jw_arr(o);
        for (int i = some >= 0 ? some : (int)chance(4), last_ = some = -1; i > 0 && last_; i--) { b.n = 0; buf_fmt(&b, "{\"id\":\"x%d\",\"created\":\"2026-12-31T10:00:%02dZ\",\"changedBy\":", i, (int)chance(60)); somebody(&b, chance(3) ? 4 : (int)chance(COUNT(REAL)), true); buf_ch(&b, '}'); jw_raw(o, b.p); }
        jw_end_arr(o);
    } else if (str_eq(kind, "Calendar") && str_eq(verb, "get") && ids && ids->len == 1) {
        const int wrong = (int)chance(25), who = PP.n ? (int)chance((u32)PP.n) : -1;
        *PP.list_false = 0;
        buf_str(&b, "[{\"id\":\"home\",\"myRights\":"); buf_str(&b, !chance(15) ? "{}" : ALL_RIGHTS); buf_str(&b, ",\"shareWith\":{");
        for (int i = 0; i < PP.n; i++) {
            const int form = i == who && wrong < 4 ? wrong + 2 : 0;
            buf_fmt(&b, "%s\"%s\":", i ? "," : "", PP.with[i]); rights_out(&b, PP.may[i], form);
            if (i == who && wrong == 4) buf_fmt(&b, ",\"%s\":{\"mayReadItems\":true}", PP.with[i]); // twice
            if (i == who && wrong == 5) buf_str(&b, ",\"dato@x.ge\":{\"mayReadItems\":true}"); // an address among the names
            if (i == who && wrong < 6) snprintf(PP.list_false, sizeof PP.list_false, "%s", PP.with[i]);
        }
        buf_str(&b, "}}]");
        jw_key(o, "list"); jw_raw(o, chance(30) ? b.p : "[]"); jw_key(o, "notFound"); jw_raw(o, "[]");
    } else if (str_eq(kind, "Calendar") && str_eq(verb, "set") && home && home->child && str_starts(home->child->key, "shareWith/")) {
        const char *at = home->child->key + strlen("shareWith/");
        PP.sets++;
        if (chance(12)) { if (home->child->type == J_NULL) home_out(at); else home_gets(at, rights_in(home->child)); } // and sometimes it only says so
        if (chance(15)) jw_key(o, "updated"), jw_raw(o, "{\"home\":null}");
    } else { buf_free(&b); return false; }
    buf_free(&b);
    return true;
}
static bool boxes_call(const char *verb, const Json *args, JW *o) { // many of them, more than half of what fits into one answer
    const Json *ids = json_get(args, "ids") && json_get(args, "ids")->type == J_ARR ? json_get(args, "ids") : NULL;
    const char *of = json_str(json_get(args, "#ids"), "path");
    const bool about = json_get(args, "properties"), fresh = PP.box_news;
    jw_kstr(o, str_eq(verb, "changes") ? "newState" : "state", fresh ? "m2" : "m1");
    if (str_eq(verb, "changes")) {
        const bool news = fresh && !str_eq(json_str(args, "sinceState"), "m2");
        jw_kbool(o, "hasMoreChanges", false);
        jw_key(o, "created"); jw_raw(o, news ? "[\"fresh\"]" : "[]"); jw_key(o, "updated"); jw_raw(o, news ? "[\"m5\"]" : "[]"); jw_key(o, "destroyed"); jw_raw(o, "[]");
        return true;
    }
    if (!str_eq(verb, "get")) return false;
    jw_key(o, "list"); jw_arr(o);
    for (int i = -2; i < PP.boxes; i++) {
        char name[20];
        Buf b = {0};
        snprintf(name, sizeof name, i == -2 ? "inbox" : i == -1 ? "fresh" : "m%d", i); // NOLINT
        if (i == -1 && !fresh) continue;
        bool in = !ids && !of;
        for (const Json *x = ids ? ids->child : NULL; x; x = x->next) in |= str_eq(x->str, name);
        if (of) in = str_eq(name, str_eq(of, "/created") ? "fresh" : "m5");
        if (!in) continue;
        buf_fmt(&b, "{\"id\":\"%s\",\"name\":\"%s\",\"role\":%s,\"myRights\":{\"mayReadItems\":true,\"mayShare\":true}", name, i == -2 ? "Inbox" : name, i == -2 ? "\"inbox\"" : "null");
        if (about) buf_str(&b, i == -1 ? ",\"shareWith\":{\"b\":{\"mayReadItems\":true}}" : ",\"shareWith\":{}");
        else if (of && i == 5) buf_str(&b, ",\"shareWith\":{}"); // of this one it says it by itself
        buf_ch(&b, '}');
        jw_raw(o, b.p);
        buf_free(&b);
    }
    jw_end_arr(o); jw_key(o, "notFound"); jw_arr(o);
    for (const Json *x = ids ? ids->child : NULL; x; x = x->next) if (!str_eq(x->str, "inbox") && !str_eq(x->str, "fresh") && !(x->str[0] == 'm' && x->str[1])) jw_str(o, x->str);
    jw_end_arr(o);
    return true;
}
static bool people_call(const char *kind, const char *verb, const Json *args, JW *o, const char **answer) {
    static const struct { const char *id, *email; } WHO[] = {{"A", "me@x.ge"}, {"d", "dato@x.ge"}, {"b", "beka@x.ge"}, {"7", "seven@x.ge"}};
    Buf b = {0};
    if (PP.chance && chance_call(kind, verb, args, o, answer)) return true;
    if (PP.boxes && str_eq(kind, "Mailbox")) return boxes_call(verb, args, o);
    if (str_eq(kind, "Principal")) {
        const Json *ids = json_get(args, "ids");
        static char asked[80];
        if (PP.hidden && str_eq(verb, "get") && ids && PP.who_fails) { if (PP.who_fails == 1) *answer = "error", jw_kstr(o, "type", "serverFail"); else jw_key(o, "list"), jw_raw(o, "[]"), jw_key(o, "notFound"), jw_raw(o, "[]"); return true; }
        if (PP.hidden_get && str_eq(verb, "get")) { bool in = false; for (const Json *x = ids ? ids->child : NULL; x; x = x->next) in |= str_eq(x->str, "B"); jw_key(o, "list"); jw_raw(o, in ? "[{\"id\":\"B\",\"name\":\"Crew\",\"email\":\"crew@x.ge\"}]" : "[]"); jw_key(o, "notFound"); jw_raw(o, "[]"); return true; }
        if (PP.hidden) { *answer = "error"; jw_kstr(o, "type", "forbidden"); return true; }
        if (PP.lags && str_eq(verb, "get") && ids) { PP.lags = false; pthread_mutex_unlock(&S.mu); usleep(1500000); pthread_mutex_lock(&S.mu); }
        static bool known;
        if (str_eq(verb, "query")) {
            snprintf(asked, sizeof asked, "%s", json_str(json_get(args, "filter"), "email") ? json_str(json_get(args, "filter"), "email") : "");
            known = str_eq(asked, "second@x.ge");
            for (int i = 0; i < COUNT(WHO); i++) known |= str_eq(WHO[i].email, asked);
            const bool strange = strlen(asked) > 24;
            if (PP.answer == 3 && strange) { *answer = "error"; jw_kstr(o, "type", "serverFail"); return true; }
            if (PP.answer == 1) { jw_key(o, "ids"); jw_raw(o, "{}"); return true; }
            const int pos = (int)json_int(args, "position", 0);
            if (PP.twice && PP.page && str_eq(asked, "dato@x.ge")) { jw_key(o, "ids"); jw_raw(o, "[\"d\"]"); return true; }
            if (pos) { jw_key(o, "ids"); jw_raw(o, "[]"); return true; }
            if (PP.twice && str_eq(asked, "dato@x.ge")) { jw_key(o, "ids"); jw_raw(o, "[\"d\",\"e\"]"); return true; }
            if (PP.alias_id && str_eq(asked, "second@x.ge")) { jw_key(o, "ids"); jw_arr(o); jw_str(o, PP.alias_id); jw_end_arr(o); return true; }
            jw_key(o, "ids"); jw_arr(o);
            for (int i = 0; i < COUNT(WHO); i++) if (str_eq(WHO[i].email, asked) || (PP.answer == 5 && !known) || (PP.answer == 6 && i == 1 && str_eq(asked, "second@x.ge")) || (i == 2 && (str_eq(asked, "second@x.ge") || (PP.answer == 4 && !str_eq(asked, "dato@x.ge"))))) jw_str(o, WHO[i].id);
            jw_end_arr(o);
            return true;
        }
        if (PP.alias_id && !ids && str_eq(asked, "second@x.ge")) { buf_fmt(&b, "[{\"id\":\"%s\",\"name\":\"Beka\",\"email\":\"beka@x.ge\"}]", PP.alias_id); jw_key(o, "list"); jw_raw(o, b.p); buf_free(&b); return true; }
        if (PP.answer == 2) { jw_key(o, "list"); jw_raw(o, "{}"); return true; }
        if (!PP.hidden && PP.stranger) { buf_fmt(&b, "[{\"id\":\"%s\",\"name\":\"X\",\"email\":\"%s\"}]", PP.stranger, asked); jw_key(o, "list"); jw_raw(o, b.p); buf_free(&b); return true; }
        if (PP.twice && !ids) { jw_key(o, "list"); jw_raw(o, "[{\"id\":\"d\",\"email\":\"dato@x.ge\"},{\"id\":\"e\",\"email\":\"dato@x.ge\"}]"); return true; }
        jw_key(o, "list"); jw_arr(o);
        for (const Json *x = PP.twice && ids ? ids->child : NULL; x; x = x->next) if (str_eq(x->str, "e")) jw_raw(o, "{\"id\":\"e\",\"email\":\"dato@x.ge\"}");
        for (int i = 0; i < COUNT(WHO); i++) {
            bool in = !ids && (str_eq(WHO[i].email, asked) || (PP.answer == 5 && !known) || (PP.answer == 6 && i == 1 && str_eq(asked, "second@x.ge")) || (i == 2 && (str_eq(asked, "second@x.ge") || (PP.answer == 4 && !str_eq(asked, "dato@x.ge")))));
            for (const Json *x = ids ? ids->child : NULL; x; x = x->next) in |= str_eq(x->str, WHO[i].id);
            b.n = 0;
            buf_fmt(&b, "{\"id\":\"%s\",\"name\":\"%s\",\"email\":\"%s\"}", WHO[i].id, WHO[i].id, WHO[i].email);
            if (in) jw_raw(o, b.p);
        }
        jw_end_arr(o);
        buf_free(&b);
        return true;
    }
    if (str_eq(kind, "ShareNotification")) {
        if (PP.notes_fail) { *answer = "error"; jw_kstr(o, "type", "serverFail"); return true; }
        const int since = json_str(args, "sinceState") ? atoi(json_str(args, "sinceState") + 1) : 0;
        if (str_eq(verb, "query")) {
            const int pos = (int)json_int(args, "position", 0), to = MIN(PP.notes, pos + (int)json_int(args, "limit", 1000));
            PP.noted_from = pos, PP.noted_to = to;
            jw_kint(o, "position", pos); jw_key(o, "ids"); jw_arr(o);
            for (int i = pos; i < to; i++) { char it[16]; snprintf(it, sizeof it, "n%d", i); jw_str(o, it); }
            jw_end_arr(o);
            return true;
        }
        if (PP.notes_limit && str_eq(verb, "changes")) { PP.notes_limit--; *answer = "error"; jw_kstr(o, "type", "rateLimit"); return true; }
        if (PP.notes_large && str_eq(verb, "get") && !json_get(args, "#ids")) { *answer = "error"; jw_kstr(o, "type", "requestTooLarge"); return true; }
        const int upto = str_eq(verb, "changes") && PP.step ? MIN(PP.notes, since + PP.step) : PP.notes;
        if (PP.notes_form && str_eq(verb, "get")) { jw_key(o, "list"); jw_raw(o, "{}"); return true; }
        buf_fmt(&b, "n%d", upto);
        jw_kstr(o, str_eq(verb, "changes") ? "newState" : "state", b.p);
        buf_free(&b);
        if (str_eq(verb, "changes")) jw_kbool(o, "hasMoreChanges", upto < PP.notes), PP.from = since, PP.to = upto;
        if (str_eq(verb, "changes")) {
            char id[16];
            jw_key(o, "created"); jw_arr(o);
            for (int i = since; i < upto; i++) snprintf(id, sizeof id, "n%d", i), jw_str(o, id);
            jw_end_arr(o); jw_key(o, "updated"); jw_raw(o, "[]"); jw_key(o, "destroyed"); jw_raw(o, "[]");
            return true;
        }
        const char *of = json_str(json_get(args, "#ids"), "path"); // those of the answer before this one. Asked for none, all: so does Stalwart 0.15
        const bool cut_first = PP.note_first && str_eq(of, "/created") && PP.to > PP.from + 1;
        if (cut_first) PP.note_first = false;
        const int from = str_eq(of, "/created") ? PP.from + cut_first : str_eq(of, "/ids") ? PP.noted_from : 0, to = str_eq(of, "/created") ? PP.to - (PP.note_cuts > 0 && PP.to > PP.from && PP.note_cuts--) : str_eq(of, "/ids") ? PP.noted_to : PP.notes;
        jw_key(o, "list"); jw_arr(o);
        for (int i = from < to || (str_eq(of, "/created") && PP.to > PP.from) ? from : 0; i < (from < to || (PP.to > PP.from && str_eq(of, "/created")) ? to : PP.notes); i++) // NOLINT: below
            jw_raw(o, PP.note[i]);
        jw_end_arr(o);
        return true;
    }
    if (!str_eq(kind, "Calendar")) return false;
    bool about = false;
    for (const Json *x = json_get(args, "properties") ? json_get(args, "properties")->child : NULL; x; x = x->next) about |= str_eq(x->str, "shareWith");
    const Json *ids = json_get(args, "ids"), *home = json_path(args, "update/home");
    if (str_eq(verb, "get") && ids && ids->child && str_eq(ids->child->str, "ahome")) { jw_key(o, "list"); jw_raw(o, PP.numbers ? "[{\"id\":\"home\"}]" : "[]"); return true; }
    if (str_eq(verb, "get") && about) {
        PP.looks++;
        if (PP.invalid) { PP.invalid--; *answer = "error"; jw_kstr(o, "type", "invalidArguments"); return true; }
        if (PP.fails) { PP.fails--; *answer = "error"; jw_kstr(o, "type", "serverFail"); return true; }
        if (PP.form == 4) return true;
        jw_key(o, "list"); jw_arr(o);
        if (PP.cuts) PP.cuts--;
        else {
            buf_str(&b, "{\"id\":\"home\",\"myRights\":"); buf_str(&b, PP.stops && PP.sets ? "{\"mayReadFreeBusy\":true,\"mayReadItems\":true,\"mayShare\":false}" : PP.rights_form == 1 ? "{}" : PP.rights_form == 7 ? "{\"mayReadFreeBusy\":true,\"mayReadItems\":true,\"mayWriteAll\":true,\"mayWriteOwn\":true,\"mayUpdatePrivate\":true,\"mayRSVP\":true,\"mayShare\":false,\"mayDelete\":true}" : PP.rights_form == 6 ? "{\"mayReadItems\":true,\"mayShare\":true}" : PP.loses && PP.sets ? "{\"mayReadFreeBusy\":true,\"mayReadItems\":true,\"mayWriteAll\":false,\"mayWriteOwn\":false,\"mayUpdatePrivate\":false,\"mayRSVP\":false,\"mayShare\":true,\"mayDelete\":false}" : ALL_RIGHTS);
            if (PP.form == 1) buf_str(&b, ",\"shareWith\":[]");
            else if (PP.form != 3) {
                buf_str(&b, ",\"shareWith\":{");
                for (int i = 0; i < PP.n; i++) { buf_fmt(&b, "%s\"%s\":", i ? "," : "", PP.with[i]); if (PP.form == 2) buf_ch(&b, '7'); else rights_out(&b, PP.keeps ? 255 : PP.may[i], PP.rights_form > 1 && PP.rights_form < 6 ? PP.rights_form : 0); }
                buf_ch(&b, '}');
            }
            buf_ch(&b, '}');
            jw_raw(o, b.p);
        }
        if (!ids || ids->type != J_ARR || ids->len > 1) jw_raw(o, "{\"id\":\"theirs\",\"myRights\":{\"mayReadItems\":true},\"shareWith\":{}}");
        jw_end_arr(o);
        buf_free(&b);
        if (PP.out) home_out(PP.out), PP.out = NULL, S.looks_state++;
        if (PP.in) home_in(PP.in), PP.in = NULL, S.looks_state++;
        return true;
    }
    if (!str_eq(verb, "set") || !home || !home->child || !str_starts(home->child->key, "shareWith")) return false;
    PP.sets++;
    if (PP.form_after) PP.form = PP.form_after;
    S.looks_state++;
    const char *at = strchr(home->child->key, '/');
    if (!at) { PP.n = 0; for (const Json *x = home->child->child; x; x = x->next) home_gets(x->key, rights_in(x)); }
    else {
        at++;
        if (PP.no_digits && strspn(at, "0123456789") == strlen(at)) { jw_key(o, "notUpdated"); jw_raw(o, "{\"home\":{\"type\":\"invalidProperties\",\"description\":\"Invalid account id.\"}}"); return true; }
        if (PP.numbers && *at == 'a' && at[1]) at++;
        if (home->child->type == J_NULL) home_out(at); else home_gets(at, PP.loses ? 3 : rights_in(home->child));
    }
    jw_key(o, "updated"); jw_raw(o, "{\"home\":null}");
    return true;
}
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
    const Json *asked = json_get(args, "properties");
    if (asked) buf_fmt(&b, "[{\"id\":\"home\",\"isVisible\":%s},{\"id\":\"theirs\",\"isVisible\":true}]", S.home_hidden ? "false" : "true");
    else buf_fmt(&b, "[{\"id\":\"home\",\"name\":\"Home\",\"isDefault\":true%s%s},", S.people ? ",\"myRights\":" ALL_RIGHTS : "", plain_mix()), buf_str(&b, "{\"id\":\"theirs\",\"name\":\"Theirs\",\"color\":\"#102030\",\"myRights\":{\"mayReadItems\":true}}]");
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
    char kind[24];
    snprintf(kind, sizeof kind, "%.*s", (int)(slash - name), name);
    if (S.people && str_eq(who, "A") && people_call(kind, verb, args, o, answer)) return true;
    if (S.looks && str_eq(kind, "Calendar")) return looks_call(verb, args, o);
    if (W.on && W.deaf > 0 && str_eq(kind, "Identity")) { W.deaf--; *answer = "error"; jw_kstr(o, "type", str_eq(verb, "set") ? "unknownMethod" : "serverUnavailable"); return true; }
    if (W.on && W.deaf && str_eq(name, "Identity/get")) { *answer = "error"; jw_kstr(o, "type", "serverUnavailable"); return true; }
    if (S.events_fail && str_starts(name, "CalendarEvent/")) { *answer = "error"; jw_kstr(o, "type", "serverFail"); return true; }
    if (X.cards_down && str_eq(name, "ContactCard/get")) { *answer = "error"; jw_kstr(o, "type", "serverUnavailable"); return true; }
    if (S.card_deaf && str_eq(name, "ContactCard/get") && (json_get(args, "properties") ? json_get(args, "properties")->len == 2 : json_get(args, "ids") && json_get(args, "ids")->len == 1)) { *answer = "error"; jw_kstr(o, "type", "serverFail"); return true; }
    if (W.on && str_eq(kind, "Identity")) return who_call(verb, args, o);
    if (S.has_named || S.n_named) if (str_eq(kind, "Calendar") || str_eq(kind, "Identity")) return named_call(kind, verb, args, o);
    if (!str_eq(kind, "CalendarEvent") && !str_eq(kind, "ContactCard") && !str_eq(kind, "Calendar") && !str_eq(kind, "AddressBook")) return false;
    if (str_eq(kind, "Calendar") || str_eq(kind, "AddressBook")) { jw_kstr(o, "state", "c"); jw_key(o, "list"); jw_raw(o, str_eq(verb, "get") ? "[{\"id\":\"home\",\"name\":\"Home\",\"isDefault\":true}]" : "[]"); return true; }
    if (S.no_card && str_eq(kind, "ContactCard") && str_eq(verb, "get")) { S.no_card--; *answer = "error"; jw_kstr(o, "type", "serverFail"); return true; }
    if (str_eq(verb, "get")) {
        const Json *ids = json_get(args, "ids");
        char st[12];
        snprintf(st, sizeof st, "o%d", S.n_obj + S.obj_moves);
        if (S.get_error && json_get(args, "#ids") && json_get(args, "properties")) { *answer = "error"; jw_kstr(o, "type", "invalidArguments"); return true; }
        if (!S.no_state) jw_kstr(o, "state", st); else if (S.no_state > 0) S.no_state--; else S.no_state++, jw_kint(o, "state", 7);
        jw_key(o, "list"); jw_arr(o);
        int nth = 0;
        if (S.same_page && json_get(args, "#ids")) {
            jw_end_arr(o); jw_key(o, "notFound"); jw_arr(o);
            for (int i = 0; i < 3; i++) { char gone_[40]; snprintf(gone_, sizeof gone_, "none%d", i + (S.same_page == 2 ? 3 * S.pages_asked : 0)); jw_str(o, gone_); }
            jw_end_arr(o);
            return true;
        }
        const bool empty_ = S.get_empty && json_get(args, "#ids") && json_get(args, "properties"); // only who looks for a uid asks for so little
        if (empty_) S.get_empty--;
        for (int i = 0; i < S.n_obj && !empty_; i++) {
            bool wanted = !S.obj[i].dead && str_eq(S.obj[i].account, who) && str_eq(S.obj[i].kind, kind), in = !ids || ids->type != J_ARR;
            for (const Json *x = in ? NULL : ids->child; x; x = x->next) in |= str_eq(x->str, S.obj[i].id);
            if (S.gives_none && *S.obj[i].id == 'o' && i >= S.none_from && str_eq(who, "Q")) { S.none_given[str_eq(kind, "ContactCard")] += wanted && in && ids && ids->type == J_ARR && ids->len == 1 && !json_get(args, "properties"); continue; }
            if (wanted && in && S.card_bare && json_get(args, "properties")) { char b[40]; snprintf(b, sizeof b, "{\"id\":\"%s\"}", S.obj[i].id); jw_raw(o, b); continue; }
            if (S.obj_page && json_get(args, "#ids")) in = wanted && nth >= S.obj_from && nth < S.obj_from + S.obj_page; // of the page that was asked for just before
            nth += wanted;
            if (wanted && in) { Json *j = json_parse(a, S.obj[i].json, strlen(S.obj[i].json)); Buf b = {0}, all = {0}; json_write(j, &b); buf_fmt(&all, "{\"id\":\"%s\",%s", S.obj[i].id, b.p + 1); jw_raw(o, all.p); buf_free(&b); buf_free(&all); }
        }
        jw_end_arr(o);
        if (S.slips && S.obj_page && str_eq(kind, "ContactCard") && json_get(args, "#ids")) for (; S.slips; S.slips--) S.obj[S.slips - 1].dead = true;
        jw_key(o, "notFound"); jw_arr(o);
        for (const Json *x = ids && ids->type == J_ARR ? ids->child : NULL; x; x = x->next) {
            bool there = false;
            for (int i = 0; i < S.n_obj; i++) there |= !S.obj[i].dead && str_eq(S.obj[i].account, who) && str_eq(S.obj[i].kind, kind) && str_eq(S.obj[i].id, x->str);
            if (!there) jw_str(o, x->str);
        }
        jw_end_arr(o);
    } else if (S.no_uid_asked && str_eq(verb, "query") && json_path(args, "filter/uid")) { *answer = "error"; jw_kstr(o, "type", "unsupportedFilter");
    } else if (S.uid_fails && str_eq(verb, "query") && json_path(args, "filter/uid")) { *answer = "error"; jw_kstr(o, "type", "serverFail");
    } else if (S.ids_false && str_eq(verb, "query") && json_path(args, "filter/uid")) { S.ids_false--; jw_kbool(o, "ids", false);
    } else if (S.same_page && str_eq(verb, "query") && !json_path(args, "filter/uid") && json_int(args, "position", 0) >= 0) { // those ids are of nobody, and called gone
        S.pages_asked++;
        jw_key(o, "ids"); jw_arr(o);
        for (int i = 0; i < 3; i++) { char gone_[40]; snprintf(gone_, sizeof gone_, "none%d", i + (S.same_page == 2 ? 3 * S.pages_asked : 0)); jw_str(o, gone_); }
        jw_end_arr(o); jw_kint(o, "limit", 3);
    } else if (str_eq(verb, "query")) {
        const int from = S.obj_from = (int)json_int(args, "position", 0);
        S.read_whole += str_eq(kind, "CalendarEvent") && !json_path(args, "filter/uid") && !from;
        int at = 0;
        jw_key(o, "ids"); jw_arr(o);
        for (int i = 0; i < S.n_obj; i++) {
            const Json *uid = json_path(args, "filter/uid");
            if (S.obj[i].dead || !str_eq(S.obj[i].account, who) || !str_eq(S.obj[i].kind, kind) || (uid && !strstr(S.obj[i].json, uid->str) && !str_eq(json_str(json_parse(a, S.obj[i].json, strlen(S.obj[i].json)), "uid"), uid->str))) continue; // the second: one with a quote in it
            if (at++ >= from && (!S.obj_page || at <= from + S.obj_page)) jw_str(o, S.obj[i].id);
        }
        jw_end_arr(o); jw_kint(o, "total", 0);
        int dead_ = 0;
        for (int i = 0; i < S.n_obj; i++) dead_ += S.obj[i].dead;
        char qs[24];
        snprintf(qs, sizeof qs, "q%d-%d", S.n_obj, dead_);
        if (!S.no_order || !from) jw_kstr(o, "queryState", qs);
        if (S.obj_page) jw_kint(o, "limit", S.obj_page);
    } else if (str_eq(verb, "set")) {
        const Json *c = json_path(args, "create"), *d = json_get(args, "destroy");
        char st[16];
        snprintf(st, sizeof st, "o%d", S.n_obj + S.obj_moves);
        S.unbound += !json_str(args, "ifInState") && (c || json_get(args, "update"));
        if (S.others_write > 0) { S.others_write--, S.obj_moves++; snprintf(st, sizeof st, "o%d", S.n_obj + S.obj_moves); }
        if (json_str(args, "ifInState") && !str_eq(json_str(args, "ifInState"), st)) { *answer = "error"; jw_kstr(o, "type", "stateMismatch"); return true; }
        for (const Json *x = c ? c->child : NULL; x; x = x->next) {
            Json *j = (Json *)x;
            Buf b = {0};
            if (S.files == 2) strip_files(j);
            if (!photo_kept(j) || (S.unmade && str_eq(json_str(j, "uid"), S.unmade))) { jw_key(o, "notCreated"); jw_raw(o, "{\"x\":{\"type\":\"invalidProperties\",\"properties\":[\"media\"],\"description\":\"No pictures here.\"}}"); continue; }
            json_write(j, &b);
            const char *f = strstr(b.p, "\"blobId\":\""); // one of ours?
            bool known = !f;
            for (int i = 0; f && i < S.n_blob; i++) known |= str_eq(S.blob[i].account, who) && !strncmp(f + 10, S.blob[i].id, strlen(S.blob[i].id));
            if (!known || (f && S.files == 1)) { jw_key(o, "notCreated"); jw_raw(o, "{\"x\":{\"type\":\"invalidProperties\",\"properties\":[\"media\"]}}"); buf_free(&b); continue; }
            bool twice = false;
            for (int i = 0; i < S.n_obj; i++) twice |= S.card.one_uid && !S.obj[i].dead && str_eq(S.obj[i].account, who) && str_eq(S.obj[i].kind, kind) && str_eq(json_str(json_parse(a, S.obj[i].json, strlen(S.obj[i].json)), "uid"), json_str(j, "uid"));
            if (twice) { jw_key(o, "notCreated"); jw_raw(o, "{\"x\":{\"type\":\"invalidProperties\",\"properties\":[\"uid\"],\"description\":\"It is there.\"}}"); buf_free(&b); continue; }
            typeof(S.obj[0]) *n = &S.obj[S.n_obj++];
            if (S.none_once && str_eq(who, "Q")) S.none_once = false, S.gives_none = true;
            snprintf(n->account, 4, "%s", who); snprintf(n->kind, 16, "%.15s", kind); snprintf(n->id, 12, "o%d", S.n_obj);
            n->json = b.p;
            char made[60];
            snprintf(made, sizeof made, "{\"%s\":{\"id\":\"%s\"}}", x->key, n->id);
            jw_key(o, "created"); jw_raw(o, made);
        }
        Set refused_ = {0};
        const Json *u = json_get(args, "update");
        for (const Json *x = u ? u->child : NULL; x; x = x->next) for (int i = 0; i < S.n_obj; i++) if (str_eq(S.obj[i].account, who) && str_eq(S.obj[i].id, x->key)) {
            Buf b = {0};
            if (S.obj[i].dead) { buf_fmt(&b, "{\"%s\":{\"type\":\"notFound\"}}", x->key); jw_key(o, "notUpdated"); jw_raw(o, b.p); jmap_set_add(&refused_, x->key); buf_free(&b); continue; }
            if (!photo_kept((Json *)x)) { buf_fmt(&b, "{\"%s\":{\"type\":\"invalidProperties\",\"properties\":[\"media\"],\"description\":\"No pictures here.\"}}", x->key); jw_key(o, "notUpdated"); jw_raw(o, b.p); jmap_set_add(&refused_, x->key); buf_free(&b); continue; }
            const Json *is = json_parse(a, S.obj[i].json, strlen(S.obj[i].json));
            bool leads = true;
            for (const Json *p = x->child; p && S.exact; p = p->next) { // as far as the last part
                const Json *at = is;
                char part[80];
                for (const char *s = p->key; strchr(s, '/'); s = strchr(s, '/') + 1) snprintf(part, sizeof part, "%.*s", (int)strcspn(s, "/"), s), at = json_get(at, part), leads &= at && at->type == J_OBJ;
            }
            if (!leads) { buf_fmt(&b, "{\"%s\":{\"type\":\"invalidPatch\"}}", x->key); jw_key(o, "notUpdated"); jw_raw(o, b.p); jmap_set_add(&refused_, x->key); buf_free(&b); continue; }
            json_write(jmap_json_patched(a, is, x), &b);
            free(S.obj[i].json);
            S.obj[i].json = b.p, S.obj_moves++;
        }
        jw_key(o, "updated"); jw_obj(o); for (const Json *x = u ? u->child : NULL; x; x = x->next) if (!jmap_set_has(&refused_, x->key)) jw_key(o, x->key), jw_null(o); jw_end_obj(o); jmap_set_free(&refused_); 
        jw_key(o, "destroyed"); jw_arr(o); for (const Json *x = d ? d->child : NULL; x; x = x->next) jw_str(o, x->str); jw_end_arr(o);
        for (const Json *x = d ? d->child : NULL; x; x = x->next) for (int i = 0; i < S.n_obj; i++) if (str_eq(S.obj[i].account, who) && str_eq(S.obj[i].id, x->str)) S.obj_moves += !S.obj[i].dead, S.obj[i].dead = true;
        snprintf(st, sizeof st, "o%d", S.n_obj + S.obj_moves);
        jw_kstr(o, "newState", st);
    } else if (str_eq(verb, "changes") && S.changes_say && str_eq(kind, "CalendarEvent")) {
        S.changes_asked++;
        if (!*S.changes_say) { jw_kstr(o, "newState", "o1"); return true; }
        *answer = "error"; jw_kstr(o, "type", S.changes_say);
    } else if (str_eq(verb, "changes") && S.by_page) { // one at a time
        const char *from_ = json_str(args, "sinceState") ? json_str(args, "sinceState") : "o0";
        char key_[60];
        snprintf(key_, sizeof key_, "%s %s", kind, from_);
        if (S.unmoved && jmap_set_has(&S.asked_since, key_)) { jw_kstr(o, "newState", from_); jw_kbool(o, "hasMoreChanges", true); jw_key(o, "created"); jw_raw(o, "[]"); jw_key(o, "updated"); jw_raw(o, "[]"); jw_key(o, "destroyed"); jw_raw(o, "[]"); return true; }
        if (S.unmoved && atoi(from_ + 1) - S.obj_moves < S.n_obj) jmap_set_add(&S.asked_since, key_);
        const int since = atoi((json_str(args, "sinceState") ? json_str(args, "sinceState") : "o0") + 1) - S.obj_moves, now = MIN(since + 1, S.n_obj);
        char st[16];
        snprintf(st, sizeof st, "o%d", now + S.obj_moves);
        jw_kstr(o, "newState", st); jw_kbool(o, "hasMoreChanges", now < S.n_obj);
        jw_key(o, "created"); jw_arr(o); for (int i = MAX(since, 0); i < now; i++) if (str_eq(S.obj[i].account, who) && str_eq(S.obj[i].kind, kind)) jw_str(o, S.obj[i].id); jw_end_arr(o);
        jw_key(o, "updated"); jw_raw(o, "[]");
        jw_key(o, "destroyed"); jw_arr(o); for (int i = 0; i < S.n_obj; i++) if (S.obj[i].dead && str_eq(S.obj[i].account, who) && str_eq(S.obj[i].kind, kind)) jw_str(o, S.obj[i].id); jw_end_arr(o); // each time
    } else { *answer = "error"; jw_kstr(o, "type", "cannotCalculateChanges"); }
    return true;
}
static bool has_letter(const Json *ids, int n) {
    char it[20];
    snprintf(it, sizeof it, "e%d", n);
    for (const Json *x = ids ? ids->child : NULL; x; x = x->next) if (str_eq(x->str, it)) return true;
    return false;
}
static bool broken_in(const Json *ids) { return ids && ids->child && (S.broken < 0 || (S.broken && has_letter(ids, S.broken))); }
static bool no_place(const Json *ids) { return S.no_place < 0 || (S.no_place && has_letter(ids, S.no_place)); }
static char *X_made, *X_sent;
// What was asked for when a letter was made, by its number: whoever reads it back gets the words and files that this server has understood (1192)
static char *given_[MAX_MAIL * 3];
static size_t up_size[2]; // of what went up last as "up1" and as "up2"
static void parts_of(const Json *p, const Json *values, Buf out[3], int *n) { // text, html, files
    for (const Json *x = json_get(p, "subParts") ? json_get(p, "subParts")->child : NULL; x; x = x->next) parts_of(x, values, out, n);
    const char *id = json_str(p, "partId"), *blob = json_str(p, "blobId");
    if (id) {
        const int k = str_eq(json_str(p, "type"), "text/html");
        const char *v = json_str(json_get(values, id), "value");
        buf_fmt(&out[k], "%s{\"partId\":\"%s\",\"blobId\":\"h\",\"type\":\"%s\",\"size\":%zu}", out[k].n ? "," : "", id, json_str(p, "type"), v ? strlen(v) : 0);
    } else if (blob && !(X.no_file && ++*n == X.no_file)) {
        JW w = {0};
        jw_obj(&w); jw_kstr(&w, "partId", "x"); jw_kstr(&w, "blobId", blob); jw_kstr(&w, "type", "text/plain"); jw_kstr(&w, "name", json_str(p, "name")); if (json_str(p, "cid")) jw_kstr(&w, "cid", json_str(p, "cid")); if (X.letters == 2 && str_eq(json_str(p, "type"), "message/rfc822")) jw_kint(&w, "size", 9); else jw_kint(&w, "size", str_eq(blob, "up1") ? (i64)up_size[0] : str_eq(blob, "up2") ? (i64)up_size[1] : 5); jw_end_obj(&w);
        static int no;
        char other[12];
        snprintf(other, sizeof other, "x%d", no = (no + 1) % 100000);
        buf_fmt(&out[2], "%s{\"partId\":\"%s\"%s", out[2].n ? "," : "", other, strstr(w.b.p, ",\"blobId\""));
        buf_free(&w.b);
    }
}
static void poor_answer(JW *o, const Json *ids) { // to the same question, by a server that does not say all
    static const char *const SAYS[] = {NULL, "\"textBody\":[{\"partId\":\"1\",\"type\":\"text/plain\"}],\"htmlBody\":[],\"attachments\":[{\"partId\":\"2\",\"blobId\":\"b\",\"name\":\"empty.txt\",\"size\":0}],\"bodyValues\":{\"1\":{\"value\":\"W\",\"isTruncated\":true}}",
        "\"textBody\":[{\"partId\":\"1\",\"type\":\"text/plain\",\"size\":11}],\"htmlBody\":[],\"attachments\":[{\"partId\":\"2\",\"blobId\":\"b\",\"name\":\"empty.txt\"}],\"bodyValues\":{\"1\":{\"value\":\"Words of it\"}}",
        "\"textBody\":[{\"partId\":\"1\",\"type\":\"text/plain\",\"size\":11}],\"htmlBody\":[],\"attachments\":[{\"partId\":\"2\",\"name\":\"empty.txt\",\"size\":0}],\"bodyValues\":{\"1\":{\"value\":\"Words of it\"}}",
        "\"textBody\":[{\"partId\":\"1\",\"type\":\"text/plain\",\"size\":11}],\"htmlBody\":[],\"attachments\":[{\"partId\":\"2\",\"blobId\":\"b\",\"name\":\"empty.txt\",\"size\":7}],\"bodyValues\":{\"1\":{\"value\":\"Words of it\"}}",
        "\"textBody\":[{\"partId\":\"1\",\"type\":\"text/plain\"}],\"htmlBody\":[],\"attachments\":[],\"bodyValues\":{\"1\":{\"value\":\"x\"}}",
        "\"textBody\":[{\"partId\":\"1\",\"type\":\"text/plain\",\"size\":8}],\"htmlBody\":[],\"attachments\":[],\"bodyValues\":{\"1\":{\"value\":\"nowhere\"}}",
        "\"textBody\":[{\"partId\":\"1\",\"type\":\"text/plain\",\"size\":7}],\"htmlBody\":[],\"attachments\":[],\"bodyValues\":{\"1\":{\"value\":\"a\\r\\nb\\r\\n\"}}"}; // the last: as it is, but for the ends of its lines
    Buf b = {0};
    for (const Json *x = ids->child; x; x = x->next) { // with the mark that each letter has at the end of its words (person_gives)
        const SMail *m = find_mail(x->str);
        const char *says = SAYS[X.poor], *end = strstr(says, "\"}}"), *size = strstr(says, "\"size\":");
        char mark[40];
        const int n = snprintf(mark, sizeof mark, "%sletter-mark-%d.", X.poor == 7 ? "" : "\\r\\n", m ? m->mark : 0) - (X.poor == 7 ? 0 : 2);
        buf_fmt(&b, "%s{\"id\":\"%s\",", b.n ? "," : "[", x->str);
        if (!end) buf_str(&b, says);
        else if (size && size < strstr(says, "\"htmlBody\"")) buf_fmt(&b, "%.*s\"size\":%d%.*s%s%s", (int)(size - says), says, atoi(size + 7) + n, (int)(end - (size + 7 + strspn(size + 7, "0123456789"))), size + 7 + strspn(size + 7, "0123456789"), mark, end);
        else buf_fmt(&b, "%.*s%s%s", (int)(end - says), says, mark, end);
        buf_ch(&b, '}');
    }
    buf_str(&b, "]");
    jw_kstr(o, "state", "s"); jw_key(o, "list"); jw_raw(o, b.p); jw_key(o, "notFound"); jw_raw(o, "[]");
    buf_free(&b);
}
static void read_back(JW *o, const Json *ids, Arena *a) {
    jw_kstr(o, "state", "s"); jw_key(o, "list"); jw_arr(o);
    for (const Json *x = ids ? ids->child : NULL; x; x = x->next) {
        const SMail *m = find_mail(x->str);
        if (!m) continue;
        if (S.no_list > 0 && m->filed) { S.no_list--; continue; } // it says nothing of it
        const char *t = given_[m->id] ? given_[m->id] : "{\"bodyValues\":{\"t\":{\"value\":\"?\"}},\"textBody\":[{\"partId\":\"t\",\"type\":\"text/plain\"}]}";
        const Json *g = json_parse(a, t, strlen(t)), *values = json_get(g, "bodyValues");
        Buf out[3] = {0};
        int n = 0;
        if (!X.no_structure) parts_of(json_get(g, "bodyStructure"), values, out, &n);
        for (int k = 0; k < 3; k++) { const Json *l = json_get(g, (const char *[]){"textBody", "htmlBody", "attachments"}[k]); for (const Json *y = l ? l->child : NULL; y; y = y->next) parts_of(y, values, out, &n); }
        if (!X.no_structure && !X.no_file && !X.letters) { // the files by the names under which they lie there now, as whoever asks only for the files is told them
            JW w = {0};
            char *last = S.last;
            S.last = (char *)"\"type\",\"cid\"]";
            write_mail(&w, m, false);
            S.last = last;
            const Json *theirs = json_get(json_parse(a, w.b.p, w.b.n), "attachments");
            Buf mine = {0}, l = {0};
            buf_fmt(&mine, "[%s]", out[2].p ? out[2].p : "");
            const Json *ours = json_parse(a, mine.p, mine.n);
            if (S.whole_files || (theirs && ours && theirs->len && theirs->len == ours->len && str_eq(json_str(theirs->child, "name"), json_str(ours->child, "name")))) {
                for (const Json *p = theirs ? theirs->child : NULL; p; p = p->next) { if (l.n) buf_ch(&l, ','); json_write(p, &l); }
                buf_free(&out[2]), out[2] = l;
            }
            buf_free(&mine); buf_free(&w.b);
        }
        char *blob = X.twin_files && x != ids->child && out[2].p ? strstr(out[2].p, "\"blobId\":\"") : NULL;
        if (blob) { Buf l = {0}; buf_fmt(&l, "%.*st%s", (int)(blob + 10 - out[2].p), out[2].p, blob + 10); buf_free(&out[2]), out[2] = l; }
        jw_obj(o);
        jw_kstr(o, "id", x->str);
        for (int k = 0; k < 3; k++) { Buf l = {0}; buf_fmt(&l, "[%s]", out[k].p ? out[k].p : ""); jw_key(o, (const char *[]){"textBody", "htmlBody", "attachments"}[k]); jw_raw(o, l.p); buf_free(&l); buf_free(&out[k]); }
        Buf v = {0};
        if (values) json_write(values, &v); else buf_str(&v, "{}");
        jw_key(o, "bodyValues"); jw_raw(o, X.edited && x != ids->child ? "{\"t\":{\"value\":\"written on elsewhere\",\"isTruncated\":false}}" : v.p);
        buf_free(&v);
        for (int k = 0; k < 8; k++) {
            const char *const key = (const char *[]){"subject", "from", "to", "cc", "bcc", "replyTo", "inReplyTo", "references"}[k];
            Buf w = {0};
            if (json_get(g, key)) json_write(json_get(g, key), &w); else buf_str(&w, "null");
            jw_key(o, key); jw_raw(o, w.p); buf_free(&w);
        }
        jw_end_obj(o);
    }
    jw_end_arr(o);
    jw_key(o, "notFound"); jw_arr(o); for (const Json *x = ids ? ids->child : NULL; x; x = x->next) if (!find_mail(x->str)) jw_str(o, x->str); jw_end_arr(o);
}
// The methods below say only what is worth a word to them. A real server answers for the account that was asked, and names each thing that it has changed, deleted or refused (RFC 8620, 5.3)
static void said_whole(JW *o, const char *name, const Json *args, const Json *ids, Arena *a) { // ids: it gives those, and no others
    static const char *const EACH[] = {"created", "notCreated", "updated", "notUpdated", "destroyed", "notDestroyed"};
    const Json *was = json_parse(a, o->b.p, o->b.n);
    const bool sets = str_ends(name, "/set");
    JW w = {0};
    jw_obj(&w);
    jw_kstr(&w, "accountId", json_str(args, "accountId"));
    for (const Json *x = was->child; x; x = x->next) {
        bool each = str_eq(x->key, "accountId");
        for (int i = 0; sets && i < COUNT(EACH); i++) each |= str_eq(x->key, EACH[i]);
        if (each) continue;
        Buf b = {0};
        if (str_ends(name, "/get") && str_eq(x->key, "list") && x->type == J_ARR && ids && ids->type == J_ARR) {
            buf_ch(&b, '[');
            for (const Json *y = x->child; y; y = y->next) {
                bool wanted = false;
                for (const Json *z = ids->child; z; z = z->next) wanted |= str_eq(z->str, json_str(y, "id"));
                if (wanted) { if (b.n > 1) buf_ch(&b, ','); json_write(y, &b); }
            }
            buf_ch(&b, ']');
        } else json_write(x, &b);
        jw_key(&w, x->key); jw_raw(&w, b.p);
        buf_free(&b);
    }
    for (int i = 0; sets && i < COUNT(EACH); i++) {
        const bool list = i == 4;
        jw_key(&w, EACH[i]);
        if (list) jw_arr(&w); else jw_obj(&w);
        for (const Json *x = was->child; x; x = x->next) if (str_eq(x->key, EACH[i])) for (const Json *y = x->child; y; y = y->next) { Buf b = {0}; json_write(y, &b); if (!list) jw_key(&w, y->key); jw_raw(&w, b.p); buf_free(&b); }
        const Json *asked = i == 2 ? json_get(args, "update") : i == 4 ? json_get(args, "destroy") : NULL;
        for (const Json *x = asked ? asked->child : NULL; x; x = x->next) {
            const char *id_ = list ? x->str : x->key;
            bool named = false;
            for (const Json *y = was->child; y; y = y->next) if (str_eq(y->key, EACH[i]) || str_eq(y->key, EACH[i + 1])) { if (y->type == J_OBJ) named |= json_get(y, id_) != NULL; else for (const Json *z = y->child; z; z = z->next) named |= str_eq(z->str, id_); }
            if (named) continue;
            if (list) jw_str(&w, id_); else jw_key(&w, id_), jw_null(&w);
        }
        if (list) jw_end_arr(&w); else jw_end_obj(&w);
    }
    jw_end_obj(&w);
    buf_free(&o->b);
    *o = w;
}
static void run_call(const char *name, const Json *args, const Json *done, const char *cid, JW *w, Arena *arena) {
    char st[20];
    bool foreign_ = false;
    JW o = {0};
    const char *answer = name;
    snprintf(st, sizeof st, "s%d", S.state);
    jw_obj(&o);
    jw_kstr(&o, "accountId", "A");
    S.null_asked += !json_str(args, "accountId");
    S.lists += str_eq(name, "Email/query") && json_get(args, "sort") && json_int(args, "limit", 0) > 1;
    bool unclear = false;
    if (str_eq(name, S.unclear)) {
        Buf all = {0};
        json_write(args, &all);
        unclear = strstr(all.p, S.unclear_of) != NULL;
        buf_free(&all);
    }
    if (unclear) S.unclear = NULL;
    if (unclear && str_eq(S.unclear_of, "$draft\":null")) { // and it was not done
        jw_arr(w); jw_str(w, name); jw_raw(w, "false"); jw_str(w, cid); jw_end_arr(w);
        buf_free(&o.b);
        return;
    }
    const Json *ids = resolve(args, done, "ids", arena);
    if (X.no_names && str_eq(name, "Email/set") && json_get(args, "create")) who_hears(&X_made, args);
    if (X.no_names && str_eq(name, "EmailSubmission/set") && json_get(args, "create")) who_hears(&X_sent, args);
    if (W.on && str_eq(name, "Email/set") && json_get(args, "create")) who_hears(&W.made, args);
    if (W.on && str_eq(name, "EmailSubmission/set") && json_get(args, "create")) who_hears(&W.sent, args);
    if (S.strict && str_ends(name, "/get") && (ids && ids->type == J_ARR ? ids->len > S.max_get : str_eq(name, "Mailbox/get") && (S.later ? 6 : 5) > S.max_get)) {
        S.too_many++;
        jw_kstr(&o, "type", "requestTooLarge"); jw_end_obj(&o);
        jw_arr(w); jw_str(w, "error"); jw_raw(w, o.b.p); jw_str(w, cid); jw_end_arr(w);
        buf_free(&o.b);
        return;
    }
    if (X.no_list && str_starts(name, "EmailSubmission/") && !str_ends(name, "/set")) {
        X.list_asked += str_ends(name, "/get") && ids && ids->type == J_ARR && ids->len;
        answer = "error"; jw_kstr(&o, "type", "unknownMethod"); }
    else if (X.no_names && str_eq(name, "Identity/set")) { X.name_asked++; answer = "error"; jw_kstr(&o, "type", "unknownMethod"); }
    else if (X.two && str_eq(name, "Identity/set")) { answer = "error"; jw_kstr(&o, "type", "unknownMethod"); }
    else if (X.two && str_eq(name, "Identity/get")) { jw_kstr(&o, "state", "0"); jw_key(&o, "list"); jw_raw(&o, "[{\"id\":\"I\",\"name\":\"\",\"email\":\"me@x.ge\",\"mayDelete\":false},{\"id\":\"K\",\"name\":\"\",\"email\":\"other@x.ge\",\"mayDelete\":false}]"); jw_key(&o, "notFound"); jw_raw(&o, "[]"); }
    else if (X.no_names && str_eq(name, "Identity/get")) { jw_kstr(&o, "state", "0"); jw_key(&o, "list"); jw_raw(&o, X.elsewhere ? "[{\"id\":\"I\",\"name\":\"\",\"email\":\"\",\"mayDelete\":false,\"htmlSignature\":\"<p>From elsewhere</p>\"}]" : "[{\"id\":\"I\",\"name\":\"\",\"email\":\"\",\"mayDelete\":false}]"); jw_key(&o, "notFound"); jw_raw(&o, "[]"); }
    else if (X.own_order && str_eq(name, "Mailbox/set")) {
        const Json *u = json_path(args, "update/b");
        Buf b = {0};
        json_write(u, &b);
        X.boxes++;
        if (json_get(u, "sortOrder")) { jw_key(&o, "notUpdated"); jw_raw(&o, "{\"b\":{\"type\":\"invalidArguments\",\"description\":\"Can not modify server-set properties\",\"properties\":[\"sortOrder\"]}}"); }
        else { snprintf(X.box, sizeof X.box, "%s", b.p); jw_key(&o, "updated"); jw_raw(&o, "{\"b\":{}}"); }
        buf_free(&b);
    }
    else if (S.no_rights) { answer = "error"; jw_kstr(&o, "type", "unknownMethod"); jw_kstr(&o, "description", "Method requires a capability which is not present"); }
    else if (S.empties && (str_ends(name, "/get") || str_ends(name, "/query"))) {
        jw_kstr(&o, "state", st); jw_kint(&o, "total", 0);
        for (int i = 0; i < 3; i++) { jw_key(&o, (const char *[]){"list", "ids", "notFound"}[i]); jw_raw(&o, "[]"); }
    }
    else if (S.b_empty && str_eq(json_str(args, "accountId"), "B") && (str_eq(name, "Email/get") || str_eq(name, "Email/query") || str_eq(name, "Email/changes"))) { // all of its letters are deleted, and as Stalwart 0.15 it does not say so in the changes
        const char *since = json_str(args, "sinceState");
        if (str_eq(name, "Email/query")) { jw_kstr(&o, "queryState", "q"); jw_key(&o, "ids"); jw_raw(&o, "[]"); jw_kint(&o, "total", 0); }
        else if (since) { jw_kstr(&o, "oldState", since); jw_kstr(&o, "newState", since); static const char *const NONE[] = {"created", "updated", "destroyed"}; for (int i = 0; i < 3; i++) jw_key(&o, NONE[i]), jw_raw(&o, "[]"); jw_kbool(&o, "hasMoreChanges", false); }
        else {
            jw_kstr(&o, "state", "s1"); jw_key(&o, "list"); jw_arr(&o); jw_end_arr(&o);
            jw_key(&o, "notFound"); jw_arr(&o); for (const Json *x = ids && ids->type == J_ARR ? ids->child : NULL; x; x = x->next) if (x->type == J_STR) jw_str(&o, x->str); jw_end_arr(&o);
        }
    }
    else if (S.denies && str_eq(json_str(args, "accountId"), "B") && strchr(S.denies, *name) && !str_starts(name, "Calendar")) { answer = "error"; jw_kstr(&o, "type", S.denies[1] ? "forbidden" : "accountNotSupportedByMethod"); }
    else if (objects_call(name, args, &o, arena, &answer)) {}
    else if (str_eq(json_str(args, "accountId"), "Q") && (str_starts(name, "Email/") || str_starts(name, "Thread/"))) { jw_kstr(&o, "state", "q"); jw_kbool(&o, "hasMoreChanges", false); jw_key(&o, "list"); jw_raw(&o, "[]"); jw_key(&o, "ids"); jw_raw(&o, "[]"); jw_kint(&o, "total", 0); jw_kstr(&o, "newState", "q"); jw_key(&o, "created"); jw_raw(&o, "[]"); jw_key(&o, "updated"); jw_raw(&o, "[]"); jw_key(&o, "destroyed"); jw_raw(&o, "[]"); }
    else if (S.box_trouble && str_eq(name, "Mailbox/get") && ids && ids->type == J_ARR && ids->len) { answer = "error"; jw_kstr(&o, "type", "serverUnavailable"); } // what an order names, asked for by name
    else if (str_eq(name, "Mailbox/get") || str_eq(name, "Mailbox/changes")) {
        if (str_ends(name, "get")) {
            int unread = 0;
            for (int i = 0; i < S.n; i++) unread += !S.mail[i].dead && !S.mail[i].seen;
            jw_kstr(&o, "state", "always the same"); jw_key(&o, "list"); // like Stalwart 0.15 after many changes at once
            char list[700], b_is[120] = "";
            const bool bare = S.box_named && !*S.box_named && json_get(args, "properties");
            if (bare && !S.b_gone) snprintf(b_is, sizeof b_is, "{\"id\":\"b\"},");
            else if (!S.b_gone) snprintf(b_is, sizeof b_is, "{\"id\":\"b\",\"name\":\"%s\",\"parentId\":%s,\"role\":null},", S.box_named && *S.box_named ? S.box_named : S.b_name ? S.b_name : "B", S.b_under ? S.b_under : "null");
            snprintf(list, sizeof list, "[{\"id\":\"inbox\",\"name\":\"Inbox\",\"role\":\"inbox\",\"unreadEmails\":%d},%s{\"id\":\"trash\",\"name\":\"T\",\"role\":%s},{\"id\":\"drafts\",\"name\":\"D\",\"role\":\"drafts\"},{\"id\":\"sent\",\"name\":\"S\",\"role\":\"sent\"}]", unread, b_is, S.no_trash ? "null" : "\"trash\"");
            if (S.later) snprintf(list + strlen(list) - 1, sizeof list - strlen(list), ",{\"id\":\"later\",\"name\":\"L\",\"role\":\"scheduled\"}]");
            if (json_get(args, "#ids")) { // of the page that was asked for just before
                const Json *all_ = json_parse(arena, list, strlen(list));
                int k = 0;
                jw_arr(&o);
                for (const Json *x = all_->child; x; x = x->next, k++) if (k >= S.boxes_from && k < S.boxes_from + S.boxes_most) { Buf one = {0}; json_write(x, &one); jw_raw(&o, one.p); buf_free(&one); }
                jw_end_arr(&o);
            } else jw_raw(&o, ids && ids->type == J_ARR && !ids->len ? "[]" : list);
            jw_key(&o, "notFound"); jw_arr(&o);
            for (const Json *x = ids && ids->type == J_ARR ? ids->child : NULL; x; x = x->next) { char named[540]; snprintf(named, sizeof named, "\"id\":\"%s\"", x->str); if (!strstr(list, named)) jw_str(&o, x->str); }
            jw_end_arr(&o);
        } else { jw_kstr(&o, "newState", "always the same"); jw_kbool(&o, "hasMoreChanges", false); jw_key(&o, "created"); jw_raw(&o, "[]"); jw_key(&o, "updated"); jw_raw(&o, "[]"); jw_key(&o, "destroyed"); jw_raw(&o, "[]"); }
    } else if (str_eq(name, "Identity/get")) { jw_kstr(&o, "state", "i"); jw_key(&o, "list"); jw_raw(&o, "[{\"id\":\"I\",\"name\":\"Me\",\"email\":\"me@x.ge\"}]"); }
    else if (str_eq(name, "Email/get") && S.no_look > 0 && json_path(args, "properties/1") && str_eq(json_path(args, "properties/1")->str, "keywords") && S.no_look--) { answer = "error"; jw_kstr(&o, "type", "serverUnavailable"); }
    else if (str_eq(name, "Email/get") && S.no_list > 0 && json_get(args, "properties") && json_get(args, "properties")->len == 3 && str_eq(json_at(json_get(args, "properties"), 1)->str, "attachments") && S.no_list--) jw_kbool(&o, "list", false);
    else if (str_eq(name, "Email/get") && broken_in(ids)) { answer = "error"; jw_kstr(&o, "type", "serverFail"); }
    else if (str_eq(name, "Email/get") && S.bare && json_get(args, "properties") && json_get(args, "properties")->len <= 4 && ids && ids->type == J_ARR && ids->len && !str_eq(json_path(args, "properties/1") ? json_path(args, "properties/1")->str : "", "mailboxIds")) {
        jw_kstr(&o, "state", st); jw_key(&o, "list"); jw_arr(&o);
        for (const Json *i = ids->child; i; i = i->next) { jw_obj(&o); jw_kstr(&o, "id", i->str); jw_end_obj(&o); }
        jw_end_arr(&o); jw_key(&o, "notFound"); jw_raw(&o, "[]");
    }
    else if (str_eq(name, "Email/get") && S.mute && json_get(args, "properties") && json_get(args, "properties")->len <= 4 && ids && ids->type == J_ARR && ids->len) { answer = "error"; jw_kstr(&o, "type", "serverFail"); }
    else if (str_eq(name, "Email/get") && S.no_look_at && json_get(args, "properties") && json_get(args, "properties")->len <= 4 && has_letter(ids, S.no_look_at)) { answer = "error"; jw_kstr(&o, "type", "serverFail"); }
    else if (str_eq(name, "Email/get") && S.no_looking > 0 && json_get(args, "properties") && json_get(args, "properties")->len == 4 && str_eq(json_at(json_get(args, "properties"), 2)->str, "size")) { S.no_looking--; answer = "error"; jw_kstr(&o, "type", "serverFail"); }
    else if (str_eq(name, "Email/get") && S.no_forward > 0 && strstr(S.last, "header:Resent-Bcc")) { S.no_forward--; answer = "error"; jw_kstr(&o, "type", "serverUnavailable"); }
    else if (str_eq(name, "Email/get") && no_place(ids) && json_get(args, "properties") && json_get(args, "properties")->len == 3 && str_eq(json_at(json_get(args, "properties"), 1)->str, "mailboxIds") && !json_get(args, "bodyProperties")) { answer = "error"; jw_kstr(&o, "type", "serverFail"); }
    else if (str_eq(name, "Email/get") && json_path(args, "properties/4") && str_eq(json_path(args, "properties/4")->str, "bodyValues") && json_int(args, "maxBodyValueBytes", 0) == 2000 && X.poor) poor_answer(&o, ids);
    else if (str_eq(name, "Email/get") && json_path(args, "properties/12") && str_eq(json_path(args, "properties/12")->str, "bodyValues")) read_back(&o, ids, arena);
    else if (str_eq(name, "Email/get") && json_path(args, "properties/4") && str_eq(json_path(args, "properties/4")->str, "bodyValues") && json_int(args, "maxBodyValueBytes", 0) == 2000) { X.read_back++; if (X.mute_read > 0) { X.mute_read--; answer = "error"; jw_kstr(&o, "type", "serverFail"); jw_kstr(&o, "description", "an implementation is missing"); } else read_back(&o, ids, arena); }
    else if (str_eq(name, "Email/get") && S.other_one && json_get(args, "properties")) { // an answer, but not to this
        char id_[20];
        snprintf(id_, sizeof id_, "e%d", S.other_one);
        jw_kstr(&o, "state", st); jw_key(&o, "list"); jw_arr(&o); write_mail(&o, find_mail(id_), false); jw_end_arr(&o); jw_key(&o, "notFound"); jw_raw(&o, "[]");
        foreign_ = true;
    }
    else if (str_eq(name, "Email/get")) {
        S.early += S.no_looking > 0 && json_get(args, "fetchHTMLBodyValues");
        S.compared += json_get(args, "properties") && json_get(args, "properties")->len == 4 && str_eq(json_at(json_get(args, "properties"), 2)->str, "size");
        if (ids && ids->len > S.get_most) S.get_most = ids->len;
        long_most = json_int(args, "maxBodyValueBytes", 0);
        const Json *props = json_get(args, "properties");
        bool full = false;
        for (const Json *p = props ? props->child : NULL; p; p = p->next) full |= str_eq(p->str, "threadId") || str_eq(p->str, "messageId") || str_eq(p->str, "receivedAt");
        jw_kstr(&o, "state", st); jw_key(&o, "list"); jw_arr(&o);
        JW lost = {0};
        jw_arr(&lost);
        const bool drafts_ = S.last && strstr(S.last, "[\"id\",\"messageId\"]}") && ids && ids->len && (S.odd_names > 0 || S.leaves > 0), odd_ = drafts_ && S.odd_names > 0 && S.odd_names--, leaves_ = drafts_ && !odd_ && S.leaves > 0 && S.leaves--;
        for (const Json *i = ids ? ids->child : NULL; i; i = i->next) {
            if (odd_ || leaves_) { SMail *m = find_mail(i->str); if (m && !str_eq(m->subject, "Walked")) write_mail(&o, m, full); else if (odd_) jw_obj(&o), jw_kstr(&o, "id", i->str), jw_kint(&o, "messageId", 17), jw_end_obj(&o); continue; }
            SMail *m = find_mail(i->str);
            if (m && m->id == S.left_out) continue;
            if (m && m->id == S.leaves_out && S.out_times > 0) { S.out_times--; continue; }
            if (m && X.bad_words && json_path(args, "properties/1") && str_eq(json_path(args, "properties/1")->str, "keywords")) {
                Buf b = {0};
                buf_fmt(&b, "{\"id\":\"%s\",\"mailboxIds\":{\"%s\":true}%s}", i->str, X.bad_words == 4 ? "b" : "sent", (const char *[]){"", ",\"keywords\":\"none\"", ",\"keywords\":{\"$draft\":\"yes\"}", ",\"keywords\":{}"}[X.bad_words - 1]);
                jw_raw(&o, b.p); buf_free(&b);
            } else if (m && json_path(args, "properties/1") && str_eq(json_path(args, "properties/1")->str, "keywords") && json_path(args, "properties/2")) { // has it gone? What is no draft lies among those that were sent, by onSuccessUpdateEmail
                Buf b = {0};
                buf_fmt(&b, "{\"id\":\"%s\",\"mailboxIds\":{\"%s\":true},\"keywords\":{\"$seen\":true%s%s}}", i->str, m->draft ? "drafts" : X.lies_in ? X.lies_in : "sent", m->draft ? X.draft_text ? ",\"$draft\":\"true\"" : ",\"$draft\":true" : "", m->tried ? ",\"$fosta-tried\":true" : "");
                jw_raw(&o, b.p); buf_free(&b);
            } else if (m && X.box_string && json_path(args, "properties/2") && str_eq(json_path(args, "properties/2")->str, "mailboxIds")) {
                Buf b = {0};
                buf_fmt(&b, "{\"id\":\"%s\",\"messageId\":[\"%s\"],\"mailboxIds\":\"x\",\"keywords\":{}}", i->str, m->mid);
                jw_raw(&o, b.p); buf_free(&b);
            } else if (m) write_mail(&o, m, full); else jw_str(&lost, i->str);
        }
        jw_end_arr(&o); jw_end_arr(&lost);
        jw_key(&o, "notFound"); jw_raw(&o, lost.b.p);
        buf_free(&lost.b);
        for (const Json *i = ids && S.webmail && json_path(args, "properties/1") && str_eq(json_path(args, "properties/1")->str, "keywords") ? ids->child : NULL; i; i = i->next) { SMail *m = find_mail(i->str); if (m && m->id == S.webmail) m->draft = false, m->changed = ++S.state, S.webmail = 0; }
    } else if (str_eq(name, "Mailbox/query")) {
        static const char *const ALL[] = {"inbox", "b", "trash", "drafts", "sent", "later"};
        const int at = S.boxes_from = (int)json_int(args, "position", 0), most = S.boxes_most = (int)json_int(args, "limit", 1000);
        jw_key(&o, "ids"); jw_arr(&o);
        for (int i = at; i < (S.later ? 6 : 5) && i < at + most; i++) jw_str(&o, ALL[i]);
        jw_end_arr(&o);
    } else if (S.sieve && str_eq(name, "SieveScript/get")) {
        Buf b = {0};
        buf_fmt(&b, "%d", S.on); jw_kstr(&o, "state", b.p); jw_key(&o, "list"); buf_free(&b);
        b = (Buf){0};
        if (S.on) buf_fmt(&b, "[{\"id\":\"F\",\"name\":\"fosta\",\"blobId\":\"sv%d\",\"isActive\":true},{\"id\":\"W\",\"name\":\"webmail\",\"blobId\":\"sv0\",\"isActive\":false}]", S.on);
        jw_raw(&o, b.p ? b.p : "[]");
        buf_free(&b);
        if (S.race && S.race--) script_there("# webmail\nkeep;\n");
    } else if (S.sieve && str_eq(name, "SieveScript/set")) {
        const char *in = json_str(args, "ifInState"), *blob = json_path(args, "update/F/blobId") ? json_path(args, "update/F/blobId")->str : json_path(args, "create/s/blobId") ? json_path(args, "create/s/blobId")->str : NULL;
        if (in && atoi(in) != S.on) { answer = "error"; jw_kstr(&o, "type", "stateMismatch"); }
        else {
            S.script_sets++;
            if (blob) S.on = atoi(blob + 2);
            jw_key(&o, "updated"); jw_raw(&o, "{\"F\":null}");
        }
    } else if (str_eq(name, "Email/query") && S.no_query && S.no_query--) { answer = "error"; jw_kstr(&o, "type", "serverFail");
    } else if (str_eq(name, "Email/query")) {
        int at = (int)json_int(args, "position", 0), most = (int)MIN(json_int(args, "limit", 1000), S.page), total = 0, given = 0;
        bool none = S.short_list > 0 && S.short_list--;
        jw_key(&o, "ids"); jw_arr(&o);
        for (int i = none ? 0 : S.n; i-- > 0;) {
            const char *in = json_str(json_get(args, "filter"), "inMailbox");
            if (S.box_named && str_eq(in, "b") && !S.mail[i].in_b) continue;
            if (X.lag && S.mail[i].id > X.lag_from && now_s() < X.lag_until) continue;
            if (S.mail[i].dead || S.mail[i].ghost || !in_second(&S.mail[i], args) || (json_path(args, "filter/hasKeyword") && !S.mail[i].draft) || (str_eq(in, "drafts") && !S.mail[i].draft && !S.mail[i].part) || (str_eq(in, "sent") && S.mail[i].draft) || (S.b_can_go && str_eq(in, "b") && !S.mail[i].in_b)) continue;
            if (total++ >= at && given < most) { char id[20]; snprintf(id, sizeof id, "e%d", S.mail[i].id); jw_str(&o, id); given++; }
        }
        if (S.count_more && S.deny_count && json_int(args, "limit", 0) == 1 && str_eq(json_str(args, "accountId"), "B") && !--S.deny_count) S.denies = "MET"; // just when all of them are to be compared
        jw_end_arr(&o); if (most < json_int(args, "limit", 1000)) jw_kint(&o, "limit", most); // RFC 8620, 5.5
        if (S.odd_total > 0 && json_path(args, "filter/hasKeyword")) S.odd_total--, jw_kstr(&o, "total", "many"); else jw_kint(&o, "total", total + S.count_more); jw_kint(&o, "position", at);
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
        m->mark = letter_mark(S.finished);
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
    } else if (str_eq(name, "Email/set") && S.no_moving > 0 && json_path(args, "update") && json_path(args, "update")->child && json_get(json_path(args, "update")->child, "keywords/$draft")) {
        S.no_moving--;
        answer = "error"; jw_kstr(&o, "type", "serverUnavailable");
    } else if (str_eq(name, "Email/set") && S.deny_whole && S.no_deleting > 0 && json_path(args, "destroy/0") && !json_get(args, "create")) {
        S.no_deleting--;
        answer = "error"; jw_kstr(&o, "type", "serverUnavailable");
    } else if (str_eq(name, "Email/set")) {
        S.sets++;
        JW bad_ = {0}, made = {0}, no_ = {0};
        jw_obj(&bad_); jw_obj(&made); jw_obj(&no_);
        const Json *u = json_get(args, "update"), *c = json_get(args, "create"), *d = json_get(args, "destroy");
        for (const Json *x = d && d->type == J_ARR ? d->child : NULL; x; x = x->next) for (const Json *y = x->next; y; y = y->next) S.twice_named += x->type == J_STR && y->type == J_STR && str_eq(x->str, y->str);
        for (const Json *x = u ? u->child : NULL; x; x = x->next) {
            SMail *m = find_mail(x->key);
            bool moves = false;
            for (const Json *p = x->child; p; p = p->next) moves |= str_starts(p->key, "mailboxIds");
            if (S.no_words && x->child && strstr(x->child->key, "$fosta-tried")) { jw_key(&bad_, x->key); jw_raw(&bad_, "{\"type\":\"invalidProperties\",\"properties\":[\"keywords\"]}"); continue; }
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
                if (str_eq(p->key, "keywords/$draft") && on && X.cut_at_move) X.cut_at_move = false, writes_are(0);
                if (str_eq(p->key, "mailboxIds/b")) m->in_b = on;
                if (S.b_can_go && str_eq(p->key, "mailboxIds/trash")) m->trash = on;
                if (str_eq(p->key, "mailboxIds/sent")) m->in_sent = on;
                if (str_eq(p->key, "mailboxIds")) { m->in_b = json_bool(p, "b", false); m->trash = json_bool(p, "trash", false); }
            }
            m->changed = ++S.state;
        }
        bool fails = d && d->child && S.no_deleting > 0 && S.no_deleting--;
        for (const Json *x = fails && !S.deny_whole ? d->child : NULL; x; x = x->next) { Buf b = {0}; buf_fmt(&b, "{\"%s\":{\"type\":\"serverUnavailable\"}}", x->str); jw_key(&o, "notDestroyed"); jw_raw(&o, b.p); buf_free(&b); if (d->len > 1) break; }
        const bool odd = d && d->child && S.odd_refusal > 0 && S.odd_refusal--;
        for (const Json *x = odd ? d->child : NULL; x; x = x->next) { Buf b = {0}; buf_fmt(&b, "{\"%s\":{\"type\":17}}", x->str); jw_key(&o, "notDestroyed"); jw_raw(&o, b.p); buf_free(&b); break; }
        for (const Json *x = d && !fails && !odd ? d->child : NULL; x; x = x->next) { SMail *m = find_mail(x->str); if (m) { files_die(m); m->dead = true; m->changed = ++S.state; if (m->id == S.cut_when_gone) writes_are(0), S.cut_when_gone = 0; } }
        for (const Json *x = c ? c->child : NULL; x; x = x->next) {
            Buf all = {0};
            json_write(x, &all);
            const char *file = strstr(all.p, "\"blobId\":\"");
            char from[20] = "", no[200] = "";
            if (file) snprintf(from, sizeof from, "%.*s", (int)strcspn(file + 10, "\""), file + 10);
            const SMail *whose = *from == 'f' ? find_mail((from[0] = 'e', from)) : NULL;
            if (S.files_go && *from == 'e' && (!whose || whose->dead)) snprintf(no, sizeof no, "{\"type\":\"invalidProperties\",\"description\":\"blobId f%s does not exist on this server.\"}", from + 1);
            if (S.loses > 0 && str_eq(from, "up1") && S.loses--) snprintf(no, sizeof no, "{\"type\":\"blobNotFound\",\"notFound\":[\"up1\"]}");
            if (S.no_draft && (str_eq(x->key, "d") || str_eq(x->key, "e"))) snprintf(no, sizeof no, "%s", S.no_draft);
            if (X.letters == 1 && strstr(all.p, "message/rfc822")) new_mail(json_str(x, "subject"), json_at(json_get(x, "messageId"), 0)->str)->draft = true, snprintf(no, sizeof no, "{\"type\":\"invalidProperties\",\"properties\":[\"bodyStructure/subParts[1]/type\"]}");
            if (S.whole_files) *no = 0, files_take(json_get(x, "bodyStructure"), 0, no);
            snprintf(S.whole, sizeof S.whole, "%s", all.p);
            if (*no) { jw_key(&no_, x->key); jw_raw(&no_, no); buf_free(&all); continue; }
            SMail *m = new_mail(json_str(x, "subject"), json_at(json_get(x, "messageId"), 0)->str);
            if (S.own_names) snprintf(m->mid, sizeof m->mid, "own%d@server", m->id);
            free(given_[m->id]);
            given_[m->id] = all.p;
            char id[20];
            if (S.whole_files) files_take(json_get(x, "bodyStructure"), m->id, no);
            m->filed = file != NULL;
            const char *cid_ = file ? strstr(S.whole, "\"cid\":\"") : NULL;
            if (cid_) snprintf(m->cid, sizeof m->cid, "%.*s", (int)strcspn(cid_ + 7, "\""), cid_ + 7);
            { Buf b = {0}; json_write(x, &b); m->mark = letter_mark(b.p); buf_free(&b); }
            snprintf(S.name, sizeof S.name, "%s", m->mid);
            m->seen = true;
            m->draft = json_bool(json_get(x, "keywords"), "$draft", false);
            S.created++;
            snprintf(id, sizeof id, "e%d", m->id);
            if (X.two_made && str_eq(x->key, "e")) { SMail *two = new_mail(m->subject, m->mid); const SMail fresh = *two; *two = *m, two->id = fresh.id, two->made = fresh.made, two->changed = fresh.changed; free(given_[two->id]); given_[two->id] = xstrdup(given_[m->id]); }
            jw_key(&made, x->key); jw_obj(&made); jw_kstr(&made, "id", id); jw_end_obj(&made);
        }
        jw_end_obj(&bad_); jw_end_obj(&made); jw_end_obj(&no_);
        if (X.letters == 1 && no_.b.n > 2) { char at[20]; snprintf(at, sizeof at, "s%d", S.state - 1); jw_kstr(&o, "oldState", at); snprintf(at, sizeof at, "s%d", S.state); jw_kstr(&o, "newState", at); }
        jw_key(&o, "notCreated"); jw_raw(&o, no_.b.p);
        buf_free(&no_.b);
        jw_key(&o, "notUpdated"); jw_raw(&o, bad_.b.p); jw_key(&o, "created"); jw_raw(&o, made.b.p);
        buf_free(&bad_.b); buf_free(&made.b);
    } else if (S.no_asking && str_eq(name, "EmailSubmission/query")) { answer = "error"; jw_kstr(&o, "type", "unsupportedFilter");
    } else if (S.subs_fail && str_starts(name, "EmailSubmission/")) { answer = "error"; jw_kstr(&o, "type", "serverFail");
    } else if (S.no_status > 0 && str_eq(name, "EmailSubmission/get") && strstr(S.last, "deliveryStatus")) { S.no_status--; answer = "error"; jw_kstr(&o, "type", "serverUnavailable");
    } else if (str_eq(name, "EmailSubmission/set")) submission(&o, args);
    else if (S.sorts == 2 && str_eq(name, "EmailSubmission/query") && json_get(args, "sort")) { answer = "error"; jw_kstr(&o, "type", "unsupportedSort"); }
    else if (str_eq(name, "EmailSubmission/query")) { jw_key(&o, "ids"); jw_arr(&o); const Json *of = json_at(json_path(args, "filter/emailIds"), 0); 
        // Those that are pending: none, as Stalwart 0.15 says, also when one waits. Without a filter: all, those of others first
        const int from = (int)json_int(args, "position", 0), to = from + (int)json_int(args, "limit", 1000000);
        const bool latest = S.sorts == 1 && json_get(args, "sort");
        for (int n_ = 0, k = 0; !json_get(args, "filter") && n_ < S.theirs + S.submissions; n_++) {
            char x[16];
            const int i = latest ? S.theirs + S.submissions - 1 - n_ : n_;
            if (i >= S.theirs && S.sub_gone[i - S.theirs]) continue;
            snprintf(x, sizeof x, i < S.theirs ? "t%d" : "s%d", i < S.theirs ? i : i - S.theirs);
            if (k >= from && k < to) jw_str(&o, x);
            k++;
        }
        if (of && S.sub_late && S.submissions) S.sub_late--, of = NULL;
        for (int i = 0; of && i < S.submissions; i++) if (!S.sub_gone[i] && str_eq(S.sub[i].email, of->str)) { char x[16]; snprintf(x, sizeof x, "s%d", i); jw_str(&o, x); }
        jw_end_arr(&o);
    }
    else if (str_eq(name, "EmailSubmission/get")) { // on its way, though the next server wants us to wait: that is no refusal
        if (X.full_at_look && S.last && strstr(S.last, "deliveryStatus")) X.full_at_look = false, atomic_store(&no_space, true);
        jw_kstr(&o, "state", "x"); jw_key(&o, "list");
        const Json *one = ids && ids->type == J_ARR ? json_at(ids, 0) : NULL;
        int i = one ? atoi(one->str + 1) : -1;
        Buf b = {0};
        for (const Json *x = json_get(args, "properties") && ids && ids->len && json_get(args, "properties")->len != 3 && !str_eq(json_at(json_get(args, "properties"), 3) ? json_at(json_get(args, "properties"), 3)->str : "", "deliveryStatus") ? ids->child : NULL; x; x = x->next) { // only what became of them
            int k = atoi(x->str + 1);
            if (*x->str == 't') { buf_fmt(&b, "%s{\"id\":\"%s\",\"sendAt\":\"%04d-01-01T00:00:00Z\",\"undoStatus\":\"final\"}", b.n ? "," : "[", x->str, 1990 + k / 100); continue; }
            if (S.held == k + 1 && json_get(args, "properties")->len > 2 && !S.sub_gone[k]) {
                char at[40];
                time_iso(at, S.held_until);
                buf_fmt(&b, "%s{\"id\":\"%s\",\"emailId\":\"%s\",\"sendAt\":\"%s\",\"undoStatus\":\"%s\"}", b.n ? "," : "[", x->str, S.sub[k].email, at, S.held_off ? "canceled" : "pending");
                continue;
            }
            const bool on = (S.sub_pending && k >= S.sub_pending) || (S.held == k + 1 && !S.held_off);
            if (k < S.submissions && !S.sub_gone[k]) buf_fmt(&b, "%s{\"id\":\"%s\",\"emailId\":\"%s\",%s\"undoStatus\":\"%s\"}", b.n ? "," : "[", x->str, S.sub[k].email, on ? "" : "\"sendAt\":\"2020-01-01T00:00:00Z\",", on ? "pending" : S.held == k + 1 ? "canceled" : "final");
        }
        if (b.n) buf_ch(&b, ']');
        else if (one && S.held == i + 1 && !S.sub_gone[i]) {
            char at[40];
            const time_t t = (time_t)S.held_until;
            struct tm tm;
            strftime(at, sizeof at, "%Y-%m-%dT%H:%M:%SZ", gmtime_r(&t, &tm));
            buf_fmt(&b, "[{\"id\":\"s%d\",\"emailId\":\"%s\",\"sendAt\":\"%s\",\"undoStatus\":\"%s\",\"deliveryStatus\":{}}]", i, S.sub[i].email, at, S.held_off ? "canceled" : "pending");
        } else if (one && i < S.submissions && !S.sub_gone[i]) {
            const SMail *of = Rep.on ? find_mail(S.sub[i].email) : NULL;
            const char *is = S.sub[i].status;
            if (of && str_starts(of->subject, "Report ") && ++Rep.of[atoi(of->subject + 7)].asks > Rep.of[atoi(of->subject + 7)].mends) is = Rep.of[atoi(of->subject + 7)].right;
            const bool raw = *is == '!';
            buf_fmt(&b, "[{\"id\":\"s%d\",\"undoStatus\":\"final\",\"deliveryStatus\":%s%s%s}]", i, raw ? "" : "{", is + raw, raw ? "" : "}");
        }
        jw_raw(&o, b.p ? b.p : "[]");
        jw_key(&o, "notFound"); jw_arr(&o);
        for (const Json *x = ids && ids->type == J_ARR ? ids->child : NULL; x; x = x->next) if (*x->str == 's' && (atoi(x->str + 1) >= S.submissions || S.sub_gone[atoi(x->str + 1)])) jw_str(&o, x->str);
        jw_end_arr(&o);
        buf_free(&b);
    }
    else if (str_eq(name, "Mailbox/set") && S.b_can_go && json_get(args, "destroy")) {
        const bool with = json_bool(args, "onDestroyRemoveEmails", false);
        int in = 0;
        S.b_asked = with ? 1 : 2;
        for (int i = 0; i < S.n; i++) in += !S.mail[i].dead && S.mail[i].in_b;
        if (in && !with) { jw_key(&o, "notDestroyed"); jw_raw(&o, "{\"b\":{\"type\":\"mailboxHasEmail\"}}"); }
        else {
            for (int i = 0; i < S.n; i++) if (S.mail[i].in_b && !S.mail[i].dead) S.mail[i].dead = !S.mail[i].trash, S.mail[i].in_b = false, S.mail[i].changed = ++S.state;
            S.b_gone = true;
            jw_key(&o, "destroyed"); jw_raw(&o, "[\"b\"]");
        }
    }
    else if (str_eq(name, "Mailbox/set")) { S.boxes_made++; answer = "error"; jw_kstr(&o, "type", "accountReadOnly"); } // known, and refused: "unknown" would mean that we have no right to the mail at all
    else { answer = "error"; jw_kstr(&o, "type", "unknownMethod"); }
    jw_end_obj(&o);
    if (answer == name && !PP.stranger && !PP.numbers && !PP.chance && !str_eq(name, "ShareNotification/get")) said_whole(&o, name, args, foreign_ ? NULL : ids, arena);
    jw_arr(w); jw_str(w, answer); jw_raw(w, unclear ? "false" : o.b.p); jw_str(w, cid); jw_end_arr(w);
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
static atomic_bool creating; // a letter is with the server, which takes its time
static atomic_bool no_answer; // and it takes as long as this is so
// What a letter asks for from the web
static char picture_url[300];
static atomic_int picture_asked, picture_fails, met;
#define HAPPENS_(x) ({ for (double end_ = now_s() + 20; !(x) && now_s() < end_;) usleep(1000); (x); }) // on a thread of the engine
static atomic_int new_host; // so many requests came to new.x.ge: the same made-up server under another host
static void mid_of(const char *letter, char mid[40]) { const char *at = strstr(letter, "Message-ID: <"); snprintf(mid, 40, "%.*s", at ? (int)strcspn(at + 13, ">") : 0, at ? at + 13 : ""); }
static void take_import(const Json *calls, JW *w) { // what an import asks: S.takes
    size_t asked = 0, under = 0;
    int at = 0, most = 0;
    for (const Json *x = calls->child; x; x = x->next) {
        const char *name = json_at(x, 0)->str;
        const Json *args = json_at(x, 1), *one = json_path(args, "emails/m");
        jw_arr(w); jw_str(w, name); jw_obj(w);
        if (one) {
            const Buf *b = &S.blobs[atoi(json_str(one, "blobId")) - 1];
            char mid[40];
            mid_of(b->p, mid);
            if (str_ifind(mid, "never")) { jw_key(w, "notCreated"); jw_raw(w, "{\"m\":{\"type\":\"invalidEmail\",\"description\":\"It is no letter.\"}}"); }
            else if (str_ifind(mid, "slow") && S.late-- > 0) { jw_key(w, "notCreated"); jw_raw(w, "{\"m\":{\"type\":\"forbidden\",\"description\":\"Another process modified this mailbox, please try again.\"}}"); }
            else {
                char made[60];
                memcpy(S.took[S.n_took].mid, mid, sizeof mid), S.took[S.n_took++].size = b->n + (size_t)X.line_ends;
                const Json *into = json_get(one, "mailboxIds");
                snprintf(S.took_into, sizeof S.took_into, "%s", into && into->child ? into->child->key : "");
                S.marked += json_bool(json_get(one, "keywords"), "$flagged", false) && !json_get(json_get(one, "keywords"), "$seen");
                S.dated += str_eq(json_str(one, "receivedAt"), "2015-01-01T00:00:00Z");
                snprintf(made, sizeof made, "{\"m\":{\"id\":\"%c%d\"}}", S.import_is ? 'e' : 'i', S.import_is ? S.import_is + (str_starts(mid, "many") ? atoi(mid + 4) : 0) : S.n_took);
                jw_key(w, "created"); jw_raw(w, made);
            }
        } else if (json_path(args, "filter/minSize")) { asked = (size_t)json_int(json_get(args, "filter"), "minSize", 0); under = (size_t)json_int(json_get(args, "filter"), "maxSize", 1 << 30); at = (int)json_int(args, "position", 0); most = (int)json_int(args, "limit", 1000); jw_key(w, "ids"); jw_arr(w); for (int i = 0, k = 0; i < S.n_took; i++) if (S.took[i].size >= asked && S.took[i].size < under && k++ >= at && k <= at + most) { char id_[20]; snprintf(id_, sizeof id_, "i%d", i + 1); jw_str(w, id_); } jw_end_arr(w); }
        else {
            jw_key(w, "list"); jw_arr(w);
            for (int i = 0, k = 0; i < S.n_took; i++) if (S.took[i].size >= asked && S.took[i].size < under && k++ >= at && k <= at + most) {
                char id_[20];
                snprintf(id_, sizeof id_, "i%d", i + 1);
                jw_obj(w); jw_kstr(w, "id", id_); jw_kint(w, "size", (i64)S.took[i].size); jw_kstr(w, "blobId", "b"); jw_key(w, "messageId"); jw_arr(w); jw_str(w, S.took[i].mid); jw_end_arr(w); jw_end_obj(w);
            }
            jw_end_arr(w);
        }
        jw_end_obj(w); jw_str(w, json_at(x, 2)->str); jw_end_arr(w);
    }
}
#include "pair_server.h"
// How an order about a card can go wrong: done and the answer lost; lost on its way; done only so many requests later, when its sender has long given up waiting; the server is busy so many
// times; an answer without a word about it
enum { CARD_WELL, CARD_DONE_LOST, CARD_LOST, CARD_LATE, CARD_BUSY, CARD_NO_WORD, CARD_HOWS };
static void calls_done(const char *body, size_t n) { // nobody hears what came of them
    Arena a = {0};
    JW w = {0};
    jw_arr(&w);
    for (const Json *x = json_get(json_parse(&a, body, n), "methodCalls")->child; x; x = x->next) run_call(json_at(x, 0)->str, json_at(x, 1), NULL, json_at(x, 2)->str, &w, &a);
    buf_free(&w.b);
    arena_free(&a);
}
static bool card_caught(const HttpReq *q, HttpRes *r, bool *lost) { // true: it is not carried out now
    if (S.card.late && --S.card.after <= 0) calls_done(S.card.late, strlen(S.card.late)), free(S.card.late), S.card.late = NULL;
    const char *set = S.card.how && q->body ? strstr(q->body, "\"ContactCard/set\"") : NULL;
    char now[40];
    snprintf(now, sizeof now, "\"ifInState\":\"o%d\"", S.n_obj + S.obj_moves);
    if (set && strstr(set, "\"ifInState\"") && !strstr(set, now)) return false; // it is refused for another reason, and nothing would be made that could be lost
    if (!set || !strstr(set, S.card.destroy ? "\"destroy\":[" : "\"create\":{") || --S.card.nth > 0) return false;
    const int how = S.card.how;
    if (how != CARD_BUSY || --S.card.times <= 0) S.card.how = CARD_WELL; else S.card.nth = 1;
    *lost = how <= CARD_LATE;
    if (how == CARD_LATE) S.card.late = xstrndup(q->body, q->body_n);
    if (how == CARD_DONE_LOST || how == CARD_LOST || how == CARD_LATE) return how != CARD_DONE_LOST;
    Arena a = {0};
    const Json *call = json_path(json_parse(&a, q->body, q->body_n), "methodCalls/0"), *id = json_path(json_at(call, 1), "destroy/0");
    Buf b = {0};
    buf_fmt(&b, "{\"methodResponses\":[[\"ContactCard/set\",{\"accountId\":\"A\"");
    if (how == CARD_BUSY) buf_fmt(&b, ",\"%s\":{\"%s\":{\"type\":\"serverUnavailable\"}}", S.card.destroy ? "notDestroyed" : "notCreated", id ? id->str : "x");
    buf_fmt(&b, "},\"%s\"]],\"sessionState\":\"q\"}", json_at(call, 2)->str);
    give(r, 200, b.p);
    buf_free(&b);
    arena_free(&a);
    return true;
}
enum { NOTHING, LOST_WAY, LOST_ANSWER, FOREIGN, CUT_BEFORE, CUT_AFTER, SECOND_COMPUTER, WRITES, HOWS }; // see files_walk
static void second_computer(void);
static bool about_drafts(const char *body) { // and not what is asked to find out what is new
    static const char *const HAS[] = {"Email/set", "\"type\",\"cid\"]", "[\"id\",\"keywords\"]", "[\"id\",\"messageId\"]", "[\"id\",\"messageId\",\"keywords\"]"};
    for (int i = 0; i < COUNT(HAS); i++) if (strstr(body, HAS[i])) return true;
    return false;
}
#include "closing_server.h"
bool http_do(HttpClient *c, const HttpReq *q, HttpRes *r) {
    if (atomic_load(&c->over)) atomic_fetch_add(&ended_.used, 1);
    if (C.on) return closing_do(c, q, r);
    *r = (HttpRes){0};
    if (strstr(q->url, "pair.x.ge")) return pair_do(c, q, r);
    if (q->body_n && q->progress && !q->progress(0, q->body_n, q->user)) { snprintf(r->err, ERR_TEXT, "Cancelled."); r->unsent = true; return false; } // as the real one: asked before the first byte
    if (strstr(q->url, "//meet.")) { // answers only when somebody else is here at the same time
        atomic_fetch_add(&met, 1);
        const bool both = HAPPENS_(atomic_load(&met) >= 2);
        if (!both) { snprintf(r->err, 768, "Alone."); return false; }
        r->status = 200;
        buf_add(&r->body, "abc", 3);
        return true;
    }
    if (strstr(q->url, "pics.test")) {
        snprintf(picture_url, sizeof picture_url, "%s", q->url);
        if (!q->public_only || atomic_load(&picture_fails)) { atomic_fetch_add(&picture_asked, 1); snprintf(r->err, 768, "Nobody there."); return false; }
        r->status = 200;
        buf_add(&r->body, "PNG", 3);
        atomic_fetch_add(&picture_asked, 1);
        return true;
    }
    HttpReq other = *q;
    char there[600];
    const bool at_new = strstr(q->url, "new.x.ge"), at_old = strstr(q->url, "api.x.ge");
    if (strstr(q->url, "new.x.ge")) {
        snprintf(there, sizeof there, "%s", q->url);
        memcpy(strstr(there, "new.x.ge"), "api", 3);
        other.url = there;
        q = &other;
        atomic_fetch_add(&new_host, 1);
    }
    const bool slow_one = q->body && (memmem(q->body, q->body_n, "\"create\":{\"d\"", 13) || memmem(q->body, q->body_n, "\"create\":{\"e\"", 13));
    if (slow_one) atomic_store(&creating, true);
    if (atomic_load(&S.slow) && q->body && memmem(q->body, q->body_n, "\"create\":{\"d\"", 13)) usleep((useconds_t)atomic_load(&S.slow) * 1000);
    if (q->body && memmem(q->body, q->body_n, "\"update\":{\"e618\"", 16)) { const int ms = LOCKED(X.slow_move); usleep((useconds_t)ms * 1000); }
    const char *gone_ = q->body ? strstr(q->body, "\"destroy\":[\"e") : NULL;
    if (gone_ && LOCKED((X.late_gone == 1 && !X.late_at && (X.late_gone = atoi(gone_ + 13), X.late_at = now_s() + 3, true)))) { snprintf(r->err, ERR_TEXT, "The connection broke."); return false; } // nothing of it is done yet
    if (atomic_load(&S.slow_gone) && q->body && memmem(q->body, q->body_n, "\"destroy\":[", 11)) usleep((useconds_t)atomic_load(&S.slow_gone) * 1000);
    if (atomic_load(&S.slow_made) && q->body && memmem(q->body, q->body_n, "\"create\":{\"x\"", 13)) usleep((useconds_t)atomic_load(&S.slow_made) * 1000);
    if (atomic_load(&S.slow_letter) && q->body && memmem(q->body, q->body_n, "\"create\":{\"e\"", 13)) usleep((useconds_t)atomic_load(&S.slow_letter) * 1000);
    while (slow_one && atomic_load(&no_answer) && !http_stopped(c)) usleep(1000);
    if (slow_one) atomic_store(&creating, false);
    if (strstr(q->url, "/download/") && LOCKED(S.swap_down)) { void make_other(int n, const char *subject); const int n_ = LOCKED(S.swap_down); LOCKED(S.swap_down = 0); make_other(n_, "Theirs now"); }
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
            if (S.event) { snprintf(say, sizeof say, "event: state\r\ndata: {\"@type\":\"StateChange\",\"changed\":{\"%s\":{\"%s\":\"s%d\"}}}\r\n\r\n", S.event, X.event ? X.event : "Email", S.state); S.event = NULL; }
            pthread_mutex_unlock(&S.mu);
            if (*say && (!q->on_data(say, 20, q->user) || !q->on_data(say + 20, strlen(say) - 20, q->user))) return true; // in two pieces
            usleep(2000);
        }
        atomic_store(&c->streaming, false);
        snprintf(r->err, 768, "Cancelled.");
        return false;
    }
    if (q->body && LOCKED(S.stand) && strstr(q->body, LOCKED(S.stand_at ? S.stand_at : "\"Email/set\""))) { LOCKED(S.stands = true); while (LOCKED(S.stand)) usleep(2000); if (atomic_load(&c->over)) atomic_fetch_add(&ended_.used, 1); }
    pthread_mutex_lock(&S.mu);
    S.open_words += q->body && memmem(q->body, q->body_n, "SECRET-WORDS", 12) != NULL;
    S.requests++;
    S.knocks += str_ends(q->url, "/session");
    if (S.old_lives && S.at && (at_new || at_old) && at_new != str_eq(S.at, "new.x.ge")) { // its connections are its own, and were not closed
        const char *of = q->body ? strstr(q->body, "\"Email/set\"") : NULL, *key = of ? strstr(of, "\"update\":{\"") : NULL;
        if (key) {
            char e_[20], said[200];
            snprintf(e_, sizeof e_, "%.*s", (int)strcspn(key + 11, "\""), key + 11);
            S.old_did++;
            snprintf(said, sizeof said, "{\"methodResponses\":[[\"Email/set\",{\"accountId\":\"A\",\"newState\":\"old\",\"updated\":{\"%s\":null}},\"0\"]],\"sessionState\":\"q\"}", e_);
            give(r, 200, said);
        } else { snprintf(r->err, 768, "Nobody there."); r->unsent = true; }
        pthread_mutex_unlock(&S.mu);
        return key;
    }
    if (q->over && !(line_open(c) && c->number == q->over)) { S.strays++; snprintf(r->err, 768, "Stranger."); r->unsent = r->stranger = true; pthread_mutex_unlock(&S.mu); return false; } // the real one sends nothing then
    if (!line_open(c)) { static u64 last; c->number = ++last; atomic_store(&c->line, S.lines); }
    r->over = c->number;
    // Everything that changes something or gives something away: over a connection over which the letters were asked for since it was opened, or on a condition
    if (q->body && strstr(q->body, "\"size\",\"receivedAt\"]")) c->asked = c->number;
    const bool order = q->body && (strstr(q->body, "/set\"") || strstr(q->body, "/import\"") || strstr(q->body, "/copy\"")) && !strstr(q->body, "z9z9z9z9z9z9"), gives = strstr(q->url, "/upload/") || (q->body && (strstr(q->body, "\"text\":") || strstr(q->body, "Principal/query")) && !order);
    const bool on_terms = order && strstr(q->body, "\"ifInState\"");
    S.gave += gives;
    S.blind += (order || gives) && c->asked != c->number && !on_terms;
    S.unpinned += (order || gives) && !q->over && !on_terms;
    if (oauth_server(q, r)) { pthread_mutex_unlock(&S.mu); return true; }
    bool lost = false, ok = true;
    const char *auth = NULL;
    for (const char *const *h = q->headers; *h; h++) if (str_starts(*h, "Authorization: ")) auth = *h + 15;
    if (auth && S.foreign && !S.agreed) S.leaked = true;
    if (auth && strstr(q->url, "evil")) S.leaked = true;
    const int step = S.step_at && (strstr(q->url, "/download/") || strstr(q->url, "/upload/") || (q->body && about_drafts(q->body))) && ++S.steps == S.step_at ? S.step_how : 0;
    if (step == CUT_BEFORE) writes_are(0);
    if (step == SECOND_COMPUTER) second_computer();
    if (dead()) { snprintf(r->err, 768, "Nobody there."); r->unsent = true; ok = false; }
    else if (step == LOST_WAY) { snprintf(r->err, 768, "Nobody there."); r->unsent = true; ok = false; }
    else if (S.down_at_sending && q->body && strstr(q->body, "EmailSubmission/set")) { S.down_at_sending--; snprintf(r->err, 768, "Nobody there."); r->unsent = true; ok = false; }
    else if (S.cut_at && !S.cut_answer && !--S.cut_at) { snprintf(r->err, 768, "Nobody there."); r->unsent = true; ok = false; }
    else if (S.no_files_named && q->body && strstr(q->body, "\"attachments\"") && !strstr(q->body, "Email/set") && !strstr(q->body, "threadId") && !strstr(q->body, "bodyValues")) { S.no_files_named--; snprintf(r->err, 768, "The line is gone."); ok = false; }
    else if (S.lose_gone && q->body && strstr(q->body, "\"destroy\":[\"e")) { S.lose_gone = false; snprintf(r->err, 768, "The line is gone."); r->unsent = true; ok = false; }
    else if (S.stumble) { S.stumble = false; snprintf(r->err, 768, "The line is gone."); r->unsent = true; ok = false; }
    else if (S.at && (at_new || at_old) && at_new != str_eq(S.at, "new.x.ge")) { snprintf(r->err, 768, "Nobody there."); r->unsent = true; ok = false; } // also what a worker that is on its way out still sends
    else if (S.down) { S.down--; snprintf(r->err, 768, "Nobody there."); r->unsent = true; ok = false; }
    else if (S.busy) { S.busy--; buf_add(&r->headers, "Retry-After: 0", 15); give(r, 503, "{}"); }
    else if (str_eq(q->url, "https://mail.x.ge:443/.well-known/jmap")) { buf_add(&r->headers, "Location: https://api.x.ge/session", 35); give(r, 302, ""); }
    else if (str_eq(q->url, "https://api.x.ge/session")) {
        S.sessions++;
        S.told = 0;
        if (!auth && S.foreign) give(r, 200, "{\"capabilities\":{\"urn:ietf:params:jmap:core\":{}},\"accounts\":{},\"apiUrl\":\"/api\"}"); // as Stalwart does
        else if (S.deny || !signed_in(auth)) give(r, 401, "{}"); // me:pw, and not me@x.ge:pw
        else if (S.objects) {
            static const char *const URN_[] = {"core", "mail", "submission", "calendars", "contacts"};
            Buf b = {0};
            buf_str(&b, "{\"capabilities\":{");
            for (int i = 0; i < 5; i++) buf_fmt(&b, "%s\"urn:ietf:params:jmap:%s\":{}", i ? "," : "", URN_[i]);
            buf_fmt(&b, "},\"accounts\":{\"%s\":{\"isPersonal\":true,\"accountCapabilities\":{}}},\"primaryAccounts\":{", who_asks);
            for (int i = 0; i < 5; i++) buf_fmt(&b, "%s\"urn:ietf:params:jmap:%s\":\"%s\"", i ? "," : "", URN_[i], who_asks);
            buf_str(&b, "}");
            if (X.event) buf_str(&b, ",\"eventSourceUrl\":\"/events\"");
            buf_str(&b, ",\"apiUrl\":\"http://localhost:8080/api\",\"uploadUrl\":\"/upload/{accountId}\",\"downloadUrl\":\"/download/{accountId}/{blobId}\",\"state\":\"q\"}");
            give(r, 200, b.p);
            buf_free(&b);
        } else {
            Buf b = {0};
            buf_fmt(&b, "{\"capabilities\":{\"urn:ietf:params:jmap:core\":{\"maxCallsInRequest\":%d,\"maxObjectsInGet\":%d,\"maxObjectsInSet\":%d},\"urn:ietf:params:jmap:mail\":{},"
                        "%s\"urn:ietf:params:jmap:submission\":{}},\"accounts\":{\"A\":{\"isPersonal\":true,\"accountCapabilities\":{}}%s},\"primaryAccounts\":{\"urn:ietf:params:jmap:core\":\"A\","
                        "\"urn:ietf:params:jmap:mail\":\"A\",%s\"urn:ietf:params:jmap:submission\":\"A\"},\"apiUrl\":\"%s/api\",\"eventSourceUrl\":%s,%s\"state\":\"q\"}",
                    S.max_calls, S.max_get, S.max_get, S.has_named || S.looks ? "\"urn:ietf:params:jmap:calendars\":{}," : "", S.denies ? ",\"B\":{\"name\":\"team\",\"isPersonal\":false,\"accountCapabilities\":{\"urn:ietf:params:jmap:mail\":{},\"urn:ietf:params:jmap:calendars\":{},\"urn:ietf:params:jmap:contacts\":{}}}" : S.shares && !(S.gap && S.gap--) ? ",\"B\":{\"name\":\"team\",\"isPersonal\":false,\"isReadOnly\":true,\"accountCapabilities\":{\"urn:ietf:params:jmap:mail\":{}}}" : "", S.has_named || S.looks ? "\"urn:ietf:params:jmap:calendars\":\"A\"," : "", S.moved ? S.moved : "http://localhost:8080", S.no_events ? "null,\"uploadUrl\":\"/upload/{accountId}\"" : "\"/events\",\"uploadUrl\":\"/upload/{accountId}\"", S.slow_down || S.sieve || X.line_ends || X.downloads ? "\"downloadUrl\":\"/download/{accountId}/{blobId}\"," : "");
            for (int i = 0; i < 2 && X.apart; i++) {
                static const char *const AT[] = {"\"accounts\":{\"A\":{\"isPersonal\":true,\"accountCapabilities\":{", "\"urn:ietf:params:jmap:submission\":\"A"};
                char *at = strstr(b.p, AT[i]);
                Buf with = {0};
                buf_add(&with, b.p, (size_t)(at - b.p));
                if (i) buf_str(&with, "\"urn:ietf:params:jmap:submission\":\"Z");
                else buf_fmt(&with, "\"accounts\":{\"Z\":{\"name\":\"sender\",\"isPersonal\":true,\"accountCapabilities\":{\"urn:ietf:params:jmap:submission\":{}}},%s%s", AT[i] + strlen("\"accounts\":{"), X.apart == 2 ? "\"urn:ietf:params:jmap:submission\":{}" : "");
                buf_str(&with, at + strlen(AT[i]));
                buf_free(&b);
                b = with;
            }
            for (int i = 0; i < 2 && S.sieve; i++) {
                static const char *const AT[] = {"{\"capabilities\":{", "\"primaryAccounts\":{"}, *const PUT[] = {"\"urn:ietf:params:jmap:sieve\":{},", "\"urn:ietf:params:jmap:sieve\":\"A\","};
                Buf with = {0};
                const size_t at = (size_t)(strstr(b.p, AT[i]) - b.p) + strlen(AT[i]);
                buf_add(&with, b.p, at); buf_str(&with, PUT[i]); buf_str(&with, b.p + at);
                buf_free(&b);
                b = with;
            }
            for (int i = 0; i < 2 && S.people; i++) {
                static const char *const AT[] = {"{\"capabilities\":{", "\"primaryAccounts\":{"}, *const PUT[] = {"\"urn:ietf:params:jmap:principals\":{},", "\"urn:ietf:params:jmap:principals\":\"A\","};
                Buf with = {0};
                const size_t at = (size_t)(strstr(b.p, AT[i]) - b.p) + strlen(AT[i]);
                buf_add(&with, b.p, at); buf_str(&with, PUT[i]); buf_str(&with, b.p + at);
                buf_free(&b);
                b = with;
            }
            char *others = S.people && PP.crowd ? strstr(b.p, "\"B\":{\"name\"") : NULL;
            if (others) {
                Buf with = {0};
                buf_add(&with, b.p, (size_t)(others - b.p));
                for (int i = 0; i < PP.crowd; i++) buf_fmt(&with, "\"x%d\":{\"name\":\"x%d\",\"isPersonal\":false,\"accountCapabilities\":{%s}},", i, i, PP.crowd_mail ? "\"urn:ietf:params:jmap:calendars\":{}" : "");
                buf_str(&with, others);
                buf_free(&b);
                b = with;
            }
            char *mine = S.people ? strstr(b.p, "\"A\":{\"isPersonal\":true,\"accountCapabilities\":{}") : NULL;
            if (mine) {
                static const char *const ME = "\"A\":{\"isPersonal\":true,\"accountCapabilities\":{\"urn:ietf:params:jmap:principals\":{\"currentUserPrincipalId\":\"A\"}";
                Buf with = {0};
                buf_add(&with, b.p, (size_t)(mine - b.p)); buf_str(&with, ME); buf_str(&with, mine + strlen("\"A\":{\"isPersonal\":true,\"accountCapabilities\":{"));
                buf_free(&b);
                b = with;
            }
            const char *can = S.later ? strstr(b.p, "\"accountCapabilities\":{}") : NULL;
            if (can) {
                Buf cut_ = {0};
                const size_t at = (size_t)(can - b.p) + strlen("\"accountCapabilities\":{");
                buf_add(&cut_, b.p, at);
                buf_fmt(&cut_, "\"urn:ietf:params:jmap:submission\":{\"maxDelayedSend\":2592000,\"submissionExtensions\":{\"%s\":[]}}", X.small ? "futurerelease" : "FUTURERELEASE");
                buf_str(&cut_, b.p + at);
                buf_free(&b);
                b = cut_;
            }
            char *team = S.b_mail_gone ? strstr(b.p, "\"name\":\"team\"") : NULL;
            if (team && (team = strstr(team, "\"urn:ietf:params:jmap:mail\":{},"))) memset(team, ' ', strlen("\"urn:ietf:params:jmap:mail\":{},"));
            char *sender = S.no_sender ? strstr(b.p, "submission\":\"A\"") : NULL;
            if (sender) *sender = 'x';
            if (S.no_mail > 0 && S.no_mail--) { char *at = strstr(b.p, "\"urn:ietf:params:jmap:mail\":\"A\","); if (at) memset(at, ' ', strlen("\"urn:ietf:params:jmap:mail\":\"A\",")); } // it names no account for mail just now
            give(r, 200, b.p);
            buf_free(&b);
        }
    } else if (S.oauth && str_eq(q->url, "https://api.x.ge:443/api") && !signed_in(auth)) give(r, 401, "{}");
    else if (str_eq(q->url, "https://api.x.ge:443/api") && card_caught(q, r, &lost)) {}
    else if (str_eq(q->url, "https://api.x.ge:443/api")) { // the wrong host of the session, put right
        Arena a = {0};
        const Json *j = json_parse(&a, q->body, q->body_n), *calls = json_get(j, "methodCalls"), *done = NULL;
        JW w = {0};
        free(S.last);
        S.last = xstrndup(q->body, q->body_n);
        if (X.deaf_together || X.deaf_to) {
            char one[20];
            int letters = 0;
            const Json *u = str_eq(json_at(calls->child, 0)->str, "Email/set") ? json_get(json_at(calls->child, 1), "update") : NULL;
            snprintf(one, sizeof one, "e%d", X.deaf_to);
            bool that = false;
            for (const Json *x = u ? u->child : NULL; x; x = x->next) letters++, that |= str_eq(x->key, one);
            if (that || (X.deaf_together && letters > 1)) {
                X.deaf++;
                arena_free(&a);
                pthread_mutex_unlock(&S.mu);
                usleep(1100000);
                snprintf(r->err, 768, "It stopped answering.");
                return false;
            }
        }
        if (S.lower_to && calls && calls->len > S.lower_to) S.told = S.max_calls, S.max_calls = S.lower_to, S.lower_to = 0;
        S.over += calls && calls->len > S.max_calls && calls->len <= S.told;
        CHECK((calls && calls->len <= MAX(S.max_calls, S.told)) || (printf("    %d calls in one request: %.700s\n", calls ? calls->len : 0, (const char *)q->body), false));
        if (calls && calls->len > S.max_calls) { give(r, 400, "{\"type\":\"urn:ietf:params:jmap:error:limit\",\"limit\":\"maxCallsInRequest\",\"status\":400}"); arena_free(&a); pthread_mutex_unlock(&S.mu); return ok; }
        if ((S.look_refused > 0 || S.names_strange) && strstr(q->body, "\"messageId\",\"size\"")) { S.look_refused -= S.look_refused > 0; give(r, 400, "{\"type\":\"urn:ietf:params:jmap:error:notRequest\",\"status\":400}"); arena_free(&a); pthread_mutex_unlock(&S.mu); return ok; }
        if (X.gate < 0 && strstr(q->body, "\"envelope\"")) { give(r, -X.gate, "{\"type\":\"urn:ietf:params:jmap:error:limit\",\"limit\":\"maxConcurrentRequests\"}"); X.gate = 0; arena_free(&a); pthread_mutex_unlock(&S.mu); return ok; }
        if (S.no_subs > 0 && strstr(q->body, "\"EmailSubmission/get\"")) { S.no_subs--; give(r, 400, "{\"type\":\"urn:ietf:params:jmap:error:notRequest\",\"status\":400}"); arena_free(&a); pthread_mutex_unlock(&S.mu); return ok; }
        S.calls_most = MAX(S.calls_most, calls ? calls->len : 0);
        jw_arr(&w);
        if (S.takes && (strstr(q->body, "\"emails\":{\"m\"") || strstr(q->body, "minSize"))) take_import(calls, &w);
        else for (const Json *x = calls->child; x; x = x->next) {
            Buf so_far = {0};
            buf_str(&so_far, w.b.p); buf_ch(&so_far, ']');
            done = json_parse(&a, so_far.p, so_far.n);
            buf_free(&so_far);
            S.other_one = step == FOREIGN ? S.stranger : 0;
            run_call(json_at(x, 0)->str, json_at(x, 1), done, json_at(x, 2)->str, &w, &a);
            S.other_one = 0;
        }
        jw_end_arr(&w);
        if (S.lose_object && strstr(q->body, "\"create\":{\"x\"")) { S.lose_object = false; lost = true; }
        if (strstr(q->body, "Email/import") && ++S.imports == S.lose_import_at) {
            lost = true;
            if (S.import_twice) { const SMail was = S.mail[S.n - 1]; SMail *m = new_mail(was.subject, was.mid); m->draft = was.draft, m->seen = was.seen, m->part = was.part, m->mark = was.mark, S.import_twice = false; }
        }
        S.stumble = S.stumbles && (strstr(q->body, "Email/import") || strstr(q->body, "\"envelope\""));
        if (strstr(q->body, "EmailSubmission/set") && S.sendings && (S.sendings == S.lose_at || S.sendings == S.no_record_at)) lost = true;
        if (S.lose_import && strstr(q->body, "Email/import")) { S.lose_import = false; lost = true; }
        if (X.late_at && now_s() > X.late_at) { SMail *m = &S.mail[X.late_gone - 1]; m->dead = true, m->changed = ++S.state, X.late_at = 0, X.late_gone = 0; }
        if (X.lose_read > 0 && strstr(q->body, "\"maxBodyValueBytes\":2000}")) { X.lose_read--; lost = true; }
        if (S.lose_draft && strstr(q->body, "\"create\":{\"d\"")) { S.lose_draft = false; lost = true; }
        if (S.lose_letter && strstr(q->body, "\"create\":{\"e\"")) { S.lose_letter = false; lost = true; }
        if (S.cut_at && S.cut_answer && !--S.cut_at) lost = true;
        lost |= step == LOST_ANSWER || step == CUT_AFTER;
        if (S.lose_off && strstr(q->body, "\"canceled\"")) { S.lose_off = false; lost = true; }
        if (S.lose_script && strstr(q->body, "SieveScript/set")) { S.lose_script = false; lost = true; }
        if (S.lose_answer && strstr(q->body, "EmailSubmission/set") && strstr(q->body, "envelope")) { S.lose_answer = false; lost = true; }
        else if (X.gate > 0 && strstr(q->body, "\"envelope\"")) { give(r, X.gate, "<html><body><h1>The service is not available</h1></body></html>"); X.gate = 0; }
        else if (!lost) { Buf b = {0}; buf_fmt(&b, "{\"methodResponses\":%s,\"sessionState\":\"q\"}", w.b.p); give(r, 200, b.p); buf_free(&b); }
        buf_free(&w.b);
        arena_free(&a);
    } else if (S.whole_files && strstr(q->url, "/upload/") && q->body_n < sizeof S.file[0].bytes) {
        char answer[60];
        typeof(S.file[0]) *f = &S.file[S.n_file++];
        snprintf(f->bytes, sizeof f->bytes, "%.*s", (int)q->body_n, (const char *)q->body);
        snprintf(f->blob, sizeof f->blob, "u%d", S.n_file);
        snprintf(answer, sizeof answer, "{\"blobId\":\"%s\"}", f->blob);
        give(r, 201, answer);
    } else if (S.sieve && strstr(q->url, "/upload/")) {
        char answer[40], *text = xstrndup(q->body, q->body_n);
        int n = 1;
        while (n < S.n_script && !str_eq(S.script[n].text, text)) n++;
        if (n < S.n_script) free(text); else S.n_script = n + 1, S.script[n].text = text;
        snprintf(answer, sizeof answer, "{\"blobId\":\"sv%d\"}", n);
        give(r, 201, answer);
    } else if (S.sieve && strstr(q->url, "/sv")) {
        if (S.no_script && S.no_script--) give(r, 500, "{}"); else give(r, 200, S.script[atoi(strstr(q->url, "/sv") + 3)].text);
    } else if (S.takes && !S.quota && strstr(q->url, "/upload/")) {
        char answer[60];
        buf_add(&S.blobs[S.n_blobs++], q->body, q->body_n);
        snprintf(answer, sizeof answer, "{\"blobId\":\"%d\"}", S.n_blobs);
        give(r, 201, answer);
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
    } else if (X.twin_files && strstr(q->url, "/download/A/")) { r->status = 200; buf_str(&r->body, X.twin_files == 1 && strstr(q->url, "/download/A/t") ? "straw" : "paper");
    } else if (S.takes && X.line_ends && strstr(q->url, "/download/A/b")) { r->status = 200; const Buf *b = &S.blobs[S.n_blobs - 1]; for (size_t i = 0; i < b->n; i++) { if (X.line_ends > 2 && b->p[i] == '\n' && (!i || b->p[i - 1] != '\r')) buf_ch(&r->body, '\r'); buf_ch(&r->body, b->p[i]); } if (X.line_ends <= 2) buf_add(&r->body, "\r\n", (size_t)X.line_ends);
    } else if (S.whole_files && (strstr(q->url, "/download/A/w") || strstr(q->url, "/download/A/u"))) {
        char blob[240];
        snprintf(blob, sizeof blob, "%.*s", (int)strcspn(strstr(q->url, "/download/A/") + 12, "/?"), strstr(q->url, "/download/A/") + 12);
        const typeof(S.file[0]) *f = file_there(blob);
        if (f) r->status = 200, buf_str(&r->body, f->bytes); else give(r, 404, "{}");
    } else if (S.files_go && (strstr(q->url, "/download/A/f") || strstr(q->url, "/download/A/g"))) { // it goes with its letter
        char of[20];
        const char *name = strstr(q->url, "/download/A/") + 12;
        snprintf(of, sizeof of, "e%d", atoi(name + 1));
        const SMail *m = find_mail(of);
        if (S.file_fails > 0) S.file_fails--, give(r, 500, "{}");
        else if (S.file_gone > 0) S.file_gone--, give(r, 404, "{}");
        else if (S.file_short > 0) S.file_short--, r->status = 200, buf_str(&r->body, "pap");
        else if (m && (*name == 'f' || m->twins)) r->status = 200, buf_str(&r->body, *name == 'f' ? "paper" : "straw"); else give(r, 404, "{}");
    } else if (S.objects && strstr(q->url, "/download/")) {
        const char *of = strstr(q->url, "/download/") + 10;
        bool found = false;
        signed_in(auth);
        if ((S.no_files_there || (S.files_busy > 0 && S.files_busy--)) && *of == 'A') give(r, 500, "{}"), found = true;
        for (int i = 0; i < S.n_blob && !found; i++) if (!strncmp(of, who_asks, 1) && str_eq(S.blob[i].account, who_asks) && str_eq(S.blob[i].id, of + 2)) { r->status = 200; buf_add(&r->body, S.blob[i].p, S.blob[i].n); found = true; }
        if (!found) give(r, 404, "{}");
    } else if (W.on && W.breaks > 0 && strstr(q->url, "/download/A/own")) { W.breaks--; snprintf(r->err, 768, "Broken off."); ok = false;
    } else if (W.on && strstr(q->url, "/download/A/own")) { r->status = 200; buf_str(&r->body, W.own_source); }
    else if (str_ends(q->url, "/upload/A") && S.quota) { S.quota--; give(r, 403, "{\"type\":\"about:blank\",\"status\":403,\"title\":\"Forbidden\",\"detail\":\"You have exceeded the blob upload quota of 50000000 bytes.\"}"); }
    else if (str_ends(q->url, "/upload/A") && q->body_n > 40) { free(S.finished); S.finished = xstrndup(q->body, q->body_n); up_size[1] = q->body_n; give(r, 201, "{\"blobId\":\"up2\"}"); }
    else if (str_ends(q->url, "/upload/A")) { up_size[0] = q->body_n; S.uploads += q->body_n == 5 && !memcmp(q->body, "paper", 5); give(r, 201, "{\"blobId\":\"up1\"}"); }
    else give(r, 404, "no");
    if (step == CUT_AFTER) writes_are(0), lost = true;
    pthread_mutex_unlock(&S.mu);
    if (lost) { snprintf(r->err, 768, "The connection was lost."); return false; }
    return ok;
}

// ── The tests ───────────────────────────────────────────────────
static int id;
static void wait_ms(int ms);
#define TILL(c) do { for (const double end_ = now_s() + STEADY; !(c) && now_s() < end_;) loop_step(.001); CHECK(c); } while (0) // one of these comes. The time only ends a hang, and that is red
#define IN_TIME(c, secs) ({ for (double end_ = now_s() + (secs); !(c) && now_s() < end_;) engine_sync(), wait_ms(50); (c); }) // the person presses "Check for mail": no pause is waited for
#define ALL_READ (M.changed & CH_OUTBOX) // since the start: the orders and the outbox of the last run are here, and what it left to be told is told. The last word of jmap_run_unlocked. Not with a closed keyring
static bool settled(void) { const Account *a = account_get(id); return a && a->state == ACC_OK && a->sync >= 1 && engine_pending() == 0; }
static int all_quiet(void) { // the number of requests, once nobody has asked for anything for a moment
    int n = LOCKED(S.requests);
    for (double still = now_s() + 0.4, end = now_s() + STEADY; now_s() < still && now_s() < end; loop_step(0.02)) if (LOCKED(S.requests) != n) { n = LOCKED(S.requests); still = now_s() + 0.4; }
    return n;
}
// The server holds a letter for later, and the note which one it is lies with the orders. settled() does not say so: such an order is not among what waits (Shadow.counts), and the server's
// answer comes before the note. Who deleted the note too early deleted nothing, and it was written after that (1262)
static bool held_noted(void) {
    char key[60] = "";
    pthread_mutex_lock(&S.mu);
    if (S.held) snprintf(key, sizeof key, "op-held/%d/%s", id, S.sub[S.held - 1].email);
    pthread_mutex_unlock(&S.mu);
    char *is = *key ? engine_load_blob(key) : NULL;
    const bool yes = is != NULL;
    free(is);
    return yes;
}
static Op *on_mail(OpType t, const char *jid) { Op *o = op_new(t, id); op_id(o, &o->jids, &o->n, id, jid); return o; }

static void setting_up(void) {
    on_word = said_sent;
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
    // This server knows nobody else: nothing is offered to be shared, whatever the rights say; and where one does, only what is ours to share
    Mailbox *b = box_role(id, ROLE_INBOX);
    CHECK(b && !account_get(id)->can_share && !b->may_share);
    b->may_share = true;
    CHECK(!may_share(SHARE_BOX, b->id));
    account_get(id)->can_share = true;
    CHECK(may_share(SHARE_BOX, b->id) && !may_share(SHARE_CALENDAR, b->id) && !may_share(SHARE_BOOK, b->id));
    b->may_share = false;
    CHECK(!may_share(SHARE_BOX, b->id));
    account_get(id)->can_share = false;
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
static Op *written(int temp, const char *identity, const char *from, OpType t) {
    Draft *d = xcalloc(1, sizeof *d);
    d->id = temp + 500; d->account = id; d->subject = xstrdup("As whom"); d->text = xstrdup("x"); d->plain = true;
    if (identity) d->identity = xstrdup(identity);
    if (from) d->from = xstrdup(from);
    vec_push(&d->to, ((Addr){NULL, xstrdup("you@x.ge")}));
    Op *o = op_new(t, id);
    o->draft = d; o->temp = temp;
    return o;
}
static bool heard(char **what, const char *words) { const bool yes = LOCKED(*what && strstr(*what, words)); return yes; }
static void again(void);
static void right_sender(void) {
    static const char *const REFUSED = "You can no longer send as me+shop@x.ge";
    WAIT(settled(), 30);
    pthread_mutex_lock(&S.mu);
    W.on = true, W.n = 1, W.refuse = 0, W.busy = 0;
    snprintf(W.who[0].id, 8, "I"), snprintf(W.who[0].email, 40, "me@x.ge");
    pthread_mutex_unlock(&S.mu);
    engine_sync();
    WAIT(settled() && account_get(id)->identities.n == 1, 30); // others may have the same address from the tests before
    int temp = 9100;
    // Made for this one letter, and the server does not take him: nothing goes out as somebody else (653)
    #define GOES(op) do { M.sent_ok = M.sent_bad = 0; pthread_mutex_lock(&S.mu); free(W.sent), free(W.made), W.sent = W.made = NULL; pthread_mutex_unlock(&S.mu); engine_push(op); WAIT(M.sent_ok + M.sent_bad == 1, 20); } while (0)
    LOCKED(W.refuse = 1);
    Op *o = op_new(OP_PUT, id);
    o->kind = xstrdup("Identity"); o->temp = temp; o->json = xstrdup("{\"name\":\"Me\",\"email\":\"me+shop@x.ge\"}");
    engine_push(o);
    char ref[12];
    snprintf(ref, sizeof ref, "#%d", temp);
    GOES(written(temp + 1, ref, "me+shop@x.ge", OP_SEND));
    CHECK(M.sent_bad == 1 && strstr(M.why, REFUSED) && !LOCKED(W.sent != NULL) && !LOCKED(W.made != NULL));
    // Deleted on another computer; of a letter that waited in an outbox from before nobody knows the address
    GOES(written(temp + 2, "gone", "me+shop@x.ge", OP_SEND)); CHECK(M.sent_bad == 1 && strstr(M.why, REFUSED) && !LOCKED(W.sent != NULL));
    GOES(written(temp + 3, "gone", NULL, OP_SEND)); CHECK(M.sent_bad == 1 && strstr(M.why, "The sender you chose is no longer there") && !LOCKED(W.sent != NULL));
    // The same person under another id (which one: named() may have left a second one with that address), one whose id stands there, and nobody chosen at all
    GOES(written(temp + 4, "gone", "Me@x.ge", OP_SEND)); CHECK((M.sent_ok == 1 && heard(&W.sent, "\"email\":\"me@x.ge\"")) || (printf("    sent %d, not %d, %s; %.300s\n", M.sent_ok, M.sent_bad, M.why, LOCKED(W.sent ? W.sent : "nothing went")), false));
    GOES(written(temp + 5, "I", NULL, OP_SEND)); CHECK(M.sent_ok == 1);
    GOES(written(temp + 6, NULL, NULL, OP_SEND)); CHECK(M.sent_ok == 1 && heard(&W.sent, "\"email\":\"me@x.ge\""));
    // He is known there, but not here yet: asked before it is said
    pthread_mutex_lock(&S.mu); snprintf(W.who[1].id, 8, "far"), snprintf(W.who[1].email, 40, "me+far@x.ge"), W.n = 2; pthread_mutex_unlock(&S.mu);
    GOES(written(temp + 7, "far", "me+far@x.ge", OP_SEND)); CHECK(M.sent_ok == 1 && heard(&W.sent, "\"identityId\":\"far\"") && heard(&W.made, "\"email\":\"me+far@x.ge\""));
    // Made a moment ago, and the server has no time for him yet: the letter waits, and goes as he
    LOCKED(W.refuse = 0); LOCKED(W.busy = 2);
    o = op_new(OP_PUT, id);
    o->kind = xstrdup("Identity"); o->temp = temp + 8; o->json = xstrdup("{\"name\":\"Me\",\"email\":\"me+new@x.ge\"}");
    engine_push(o);
    snprintf(ref, sizeof ref, "#%d", temp + 8);
    GOES(written(temp + 9, ref, NULL, OP_SEND)); CHECK(M.sent_ok == 1 && heard(&W.sent, "\"identityId\":\"w2\"") && heard(&W.sent, "\"email\":\"me+new@x.ge\""));
    // A server that has no time to say who may write has refused nothing: also right after a start, when nobody is known yet, and it does not let programs make one (892)
    WAIT(settled(), 30);
    {
        char mine[1200];
        snprintf(mine, sizeof mine, "%s/mail-%d.log", dir_data(), id);
        engine_stop(); model_clear(); loop_step(0);
        CHECK(!unlink(mine)); // what is known of the account has gone with its file
        pthread_mutex_lock(&S.mu); snprintf(W.who[0].id, 8, "I"), snprintf(W.who[0].email, 40, "me@x.ge"), W.n = 1, W.deaf = 3; pthread_mutex_unlock(&S.mu);
        engine_start();
        GOES(written(temp + 16, NULL, NULL, OP_SEND));
        CHECK((M.sent_ok == 1 && heard(&W.sent, "\"identityId\":\"I\"") && !LOCKED(W.deaf)) || (printf("    %s, still deaf %d times\n", M.why, LOCKED(W.deaf)), false));
        LOCKED(W.deaf = 0);
        WAIT(settled(), 30);
        // A draft as well: the person would read that his words could not be saved, and the server had only had no time
        engine_stop(); model_clear(); loop_step(0);
        CHECK(!unlink(mine));
        LOCKED(W.deaf = 3);
        engine_start();
        refusal.n = 0;
        engine_push(written(temp + 18, NULL, NULL, OP_DRAFT));
        WAIT(engine_pending() == 0, 60);
        CHECK((!refusal.n && !LOCKED(W.deaf)) || (printf("    refused %d times: %s, still deaf %d times\n", refusal.n, refusal.why, LOCKED(W.deaf)), false));
        LOCKED(W.deaf = 0);
        WAIT(settled(), 30);
    }
    // Fastmail and others name a whole domain: "*@x.ge" (RFC 8621, 6). That is nobody's address: the letter goes as who was chosen, or as the account
    pthread_mutex_lock(&S.mu); snprintf(W.who[0].email, 40, "*@x.ge"), W.n = 1; pthread_mutex_unlock(&S.mu);
    again(); WAIT(settled() && account_get(id)->identities.n == 1, 30);
    CHECK((account_get(id)->identities.n == 1 && str_eq(account_get(id)->identities.v[0].email, "me@x.ge")) || (printf("    shown as %s\n", account_get(id)->identities.n ? account_get(id)->identities.v[0].email : "nobody"), false));
    GOES(written(temp + 12, "I", "me@x.ge", OP_SEND)); CHECK((M.sent_ok == 1 && heard(&W.made, "\"email\":\"me@x.ge\"") && !heard(&W.made, "*@") && !heard(&W.sent, "*@") && heard(&W.sent, "\"identityId\":\"I\"")) || (printf("    %s\n    %s\n", M.why, W.made ? W.made : ""), false));
    GOES(written(temp + 13, NULL, NULL, OP_SEND)); CHECK(M.sent_ok == 1 && !heard(&W.made, "*@"));
    GOES(written(temp + 14, "gone", "shop@x.ge", OP_SEND)); CHECK(M.sent_ok == 1 && heard(&W.made, "\"email\":\"shop@x.ge\""));
    GOES(written(temp + 15, "gone", "me@y.ge", OP_SEND)); CHECK(M.sent_bad == 1);
    pthread_mutex_lock(&S.mu); snprintf(W.who[0].email, 40, "me@x.ge"); pthread_mutex_unlock(&S.mu);
    again(); WAIT(settled(), 30);
    // In a draft he stays, though nobody of that name is there: the words are kept, and whoever opens it is told
    LOCKED((free(W.made), W.made = NULL, 0));
    o = written(temp + 10, "gone", "me+shop@x.ge", OP_DRAFT);
    o->draft->sign = true;
    engine_push(o);
    WAIT(LOCKED(W.made != NULL) && engine_pending() == 0, 20);
    CHECK(heard(&W.made, "\"header:X-Fosta-Draft:asText\":\"sign\"")); // (662)
    CHECK(heard(&W.made, "\"from\":[{\"name\":null,\"email\":\"me+shop@x.ge\"}]"));
    // An own letter that goes along whole does not say who had it in secret (654)
    pthread_mutex_lock(&S.mu);
    W.own = 700, S.slow_down = 1; // which names the way for downloads
    W.breaks = 2; // the letter waits and goes later; it does not come back as refused (825)
    W.own_source = "From: me@x.ge\r\nBcc: Lawyer\r\n <lawyer@x.ge>\r\nTo: you@x.ge\r\nresent-bcc: x@y.ge\r\nSubject: Offer\r\n\r\nBcc: this is in its words\r\n";
    pthread_mutex_unlock(&S.mu);
    again(); WAIT(settled(), 30);
    o = written(temp + 11, "I", "me@x.ge", OP_SEND);
    o->draft->as_attachment = true; o->draft->forward_email = model_find(id, "e700")->id;
    GOES(o);
    CHECK(M.sent_ok == 1 && heard(&W.made, "\"blobId\":\"up2\"") && !heard(&W.made, "\"own\""));
    LOCKED((W.breaks = 0, S.no_forward = 2)); // the server cannot say just now where it is: that is not "no longer there" (907)
    o = written(temp + 16, "I", "me@x.ge", OP_SEND);
    o->draft->as_attachment = true; o->draft->forward_email = model_find(id, "e700")->id;
    GOES(o);
    CHECK((M.sent_ok == 1 && !LOCKED(S.no_forward)) || (printf("    goes along whole: %s\n", M.why), false));
    // With another letter among the files: both go (1227)
    o = written(temp + 18, "I", "me@x.ge", OP_SEND);
    o->draft->as_attachment = true; o->draft->forward_email = model_find(id, "e700")->id;
    OutFile eml = {.name = xstrdup("another one.eml"), .type = xstrdup("message/rfc822"), .size = 5};
    buf_str(&eml.data, "a: b\n");
    vec_push(&o->draft->files, eml);
    GOES(o);
    CHECK((M.sent_ok == 1 && heard(&W.made, "\"name\":\"another one.eml\"") && heard(&W.made, "\"name\":\"message.eml\"")) || (printf("    two letters go along: %d %s; %.900s\n", M.sent_ok, M.why, LOCKED(W.made)), false));
    // Nobody can say who may write here, for the part of the server that sends is down. That letter waits, and what comes in is shown (905)
    {
        extern atomic_int jmap_pause;
        const int pause = atomic_exchange(&jmap_pause, 2);
        LOCKED(W.deaf = -1);
        M.sent_ok = M.sent_bad = 0;
        engine_push(written(temp + 17, "far away", "me+away@x.ge", OP_SEND));
        wait_ms(1500);
        LOCKED(new_mail("Comes meanwhile", "meanwhile@x.ge"));
        CHECK((IN_TIME(by_subject(id, "Comes meanwhile"), 15) && !M.sent_bad && !M.sent_ok) || (printf("    who may write: state %d, back %d\n", account_get(id)->state, M.sent_bad), false));
        pthread_mutex_lock(&S.mu); W.deaf = false, W.n = 2; snprintf(W.who[1].id, 8, "away"), snprintf(W.who[1].email, 40, "me+away@x.ge"); pthread_mutex_unlock(&S.mu);
        CHECK(IN_TIME(M.sent_ok, 30));
        atomic_store(&jmap_pause, pause);
    }
    CHECK(LOCKED(S.finished && str_eq(S.finished, "From: me@x.ge\r\nTo: you@x.ge\r\nSubject: Offer\r\n\r\nBcc: this is in its words\r\n")));
    pthread_mutex_lock(&S.mu);
    W.on = false, W.own = 0, S.slow_down = 0;
    pthread_mutex_unlock(&S.mu);
    again(); WAIT(settled(), 30);
    // The domain of the address one writes as, and not of the first one of the account (661)
    Account *a = account_get(id);
    vec_push(&a->identities, ((Identity){.id = xstrdup("else"), .name = xstrdup("Else"), .email = xstrdup("me@other.example"), .signature_html = xstrdup("")}));
    engine_push(written(temp + 12, "else", "me@other.example", OP_DRAFT));
    WAIT(engine_pending() == 0, 20);
    CHECK(LOCKED(str_ends(S.name, "@other.example")) || (printf("  named %s\n", S.name), false));
    #undef GOES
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
    // Away and back, and in between it was asked for news without the numbers, for the second order waited. The server's numbers are as they were the last time: they are told all the same (1232)
    #define MOVES(to, from) do { Op *x_ = on_mail(OP_BOXES, "e618"); op_id(x_, &x_->add, &x_->n_add, id, to); op_id(x_, &x_->remove, &x_->n_remove, id, from); engine_push(x_); } while (0)
    MOVES("b", "inbox"); WAIT(LOCKED(L(618).in_b) && settled(), 10);
    MOVES("inbox", "b"); WAIT(!LOCKED(L(618).in_b) && settled(), 10);
    WAIT(in->total == total && in->unread == unread, 10);
    LOCKED(X.slow_move = 400);
    MOVES("b", "inbox"); wait_ms(200);
    MOVES("inbox", "b"); // while the first is on its way
    in->total = total + 2, in->unread = unread + 2; // as it was counted on here meanwhile
    WAIT(!LOCKED(L(618).in_b) && settled(), 30);
    LOCKED(X.slow_move = 0);
    CHECK(COMES(in->total == total && in->unread == unread) || (printf("    away and back: %d of %d, unread %d of %d\n", in->total, total, in->unread, unread), false));
    #undef MOVES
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
// Letters of an import wait for the line and for a server that is busy, and each arrives once (733, 734)
static struct { int came, known, refused; char why[200]; } imp;
static void import_told(const char *jid, const char *err, void *user) { (void)user; if (!jid) imp.refused++, snprintf(imp.why, sizeof imp.why, "%s", err ? err : ""); else if (*jid) imp.came++; else imp.known++; }
static bool none_wanted(void *user) { return !user; }
static void import_push(const char *mid, bool look, const char *more) {
    char t[300], name[60];
    snprintf(name, sizeof name, "%s@x.example", mid);
    const int n = snprintf(t, sizeof t, "From: a@x.example\r\nMessage-ID: <%s>\r\nSubject: Old\r\n%s\r\nDate: Fri, 2 Jan 2015 00:00:00 +0000\r\n", name, more);
    engine_import(id, t, (size_t)n, "a", &(ImportAs){F_STAR, 1420070400, name, look}, import_told, str_starts(mid, "kept") ? (void *)&imp : NULL);
}
static void imports_wait(void) {
    enum { N = 60 };
    char mid[20];
    WAIT(settled(), 30);
    all_quiet();
    LOCKED(S.takes = true);
    LOCKED((S.down = 3, S.busy = 1, S.lose_import = true, S.late = 2));
    for (int i = 0; i < N; i++) snprintf(mid, sizeof mid, i == 7 ? "never" : i == 9 ? "slow" : "i%d", i), import_push(mid, false, "");
    WAIT(imp.came + imp.known + imp.refused == N, 150);
    CHECK((imp.came == N - 1 && !imp.known && imp.refused == 1 && strstr(imp.why, "It is no letter.")) || (printf("    came %d, known %d, refused %d: %s\n", imp.came, imp.known, imp.refused, imp.why), false));
    int twice = 0;
    for (int i = 0; i < S.n_took; i++) for (int k = 0; k < i; k++) twice += str_eq(S.took[i].mid, S.took[k].mid);
    CHECK((LOCKED(S.n_took) == N - 1 && !twice && !LOCKED(S.lose_import)) || (printf("    %d on the server, %d twice\n", S.n_took, twice), false));
    CHECK(LOCKED(S.marked) == N - 1 && LOCKED(S.dated) == N - 1); // the date in the text is not that of the letter
    // The same once more, where only the server knows what lies there; and one that differs in size
    memset(&imp, 0, sizeof imp);
    import_push("i1", true, ""), import_push("i2", true, "X-More: 1\r\n");
    WAIT(imp.came + imp.known + imp.refused == 2, 30);
    CHECK(imp.known == 1 && imp.came == 1 && LOCKED(S.n_took) == N);
    // Too many of late, as Stalwart counts them by the hour: they wait, and that is said
    memset(&imp, 0, sizeof imp);
    extern atomic_int jmap_pause;
    const int pause = jmap_pause;
    jmap_pause = 1;
    LOCKED(S.quota = 3);
    for (int i = 0; i < 6; i++) snprintf(mid, sizeof mid, "q%d", i), import_push(mid, false, "");
    WAIT(imp.came + imp.known + imp.refused == 6, 60);
    CHECK((imp.came == 6 && !LOCKED(S.quota) && account_get(id)->error && strstr(account_get(id)->error, "so many letters in an hour")) || (printf("    came %d, refused %d: %s\n", imp.came, imp.refused, imp.why), false));
    jmap_pause = pause;
    // Without a line for longer than any single try: nothing is given up, and nothing is told. What is called off meanwhile never goes
    memset(&imp, 0, sizeof imp);
    LOCKED(S.down = 1 << 20);
    for (int i = 0; i < 5; i++) snprintf(mid, sizeof mid, "d%d", i), import_push(mid, false, "");
    wait_ms(6000);
    CHECK(imp.came + imp.known + imp.refused == 0);
    LOCKED(S.down = 0);
    engine_sync();
    WAIT(imp.came == 5, 60);
    LOCKED(S.down = 1 << 20);
    // Only that import is called off: the letters of another one come when there is a line again (840)
    import_push("off", false, ""); import_push("kept1", false, ""); import_push("off2", false, ""); import_push("kept2", false, "");
    wait_ms(1500);
    engine_imports_stop(none_wanted);
    LOCKED(S.down = 0);
    engine_sync();
    WAIT(imp.came == 7, 20);
    wait_ms(1500);
    CHECK((imp.came == 7 && !imp.refused && LOCKED(S.n_took) == N + 13) || (printf("    came %d, refused %d, %d on the server\n", imp.came, imp.refused, S.n_took), false));
    LOCKED(S.takes = false);
    for (int i = 0; i < S.n_blobs; i++) buf_free(&S.blobs[i]);
    engine_sync();
    WAIT(settled(), 30);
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
    // The finished message of a letter in doubt, whole, but killed before it got its name: it is the only one, and gets it at the next start (588)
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
    CHECK(!out_has(left_name) && !access(w, R_OK));
    M.sent_ok = 0;
    push_secret(OP_FILED, 890, 890, true, NULL);
    WAIT(M.sent_ok == 1 && settled(), 20); // the op has a copy of its own, until it is done
    CHECK(engine_goes_by(id, 890, "closed-one@x.ge")); // after a restart, too
    engine_finished_gone(id, 890);
    CHECK(!engine_goes_by(id, 890, "closed-one@x.ge"));
    jmap_late_through(); // a thread deletes it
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
    int temp = 600, made = LOCKED(S.created), letters = LOCKED(S.n), said = LOCKED((int)strlen(S.given));
    for (int run = 0; run < 2; run++) // at once, and after a restart
        for (int i = 0; i < COUNT(TRIES); i++) {
            M.sent_ok = M.sent_bad = M.failed = 0;
            if (run) LOCKED(S.down = 1000000);
            push_secret(TRIES[i].t, ++temp, 0, TRIES[i].encrypt, TRIES[i].json);
            if (run) { again(); LOCKED(S.down = 0); engine_sync(); }
            WAIT(M.sent_bad + M.failed == 1 && engine_pending() == 0, 20);
            wait_ms(60); // a window shows it, and only then it is told
            CHECK((!M.sent_ok && !LOCKED(S.open_words) && LOCKED(S.created) == made && LOCKED(S.n) == letters) || (printf("    %d, %d: %d open\n", run, i, LOCKED(S.open_words)), false));
        }
    CHECK(LOCKED((int)strlen(S.given)) == said);
    for (int i = 0; i < 3; i++) { // refused, and the program ends before anybody could be told: then the next one tells it, once
        WAIT(settled(), 20);
        M.sent_ok = M.sent_bad = M.failed = 0;
        push_secret(OP_DRAFT, ++temp, 0, true, NULL);
        wait_quiet(300);
        CHECK(!M.failed);
        again();
        WAIT(M.failed == 1 && engine_pending() == 0, 20);
        wait_ms(60);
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
static void very_long(void) { // 765: cut by the server, it is asked for whole; what cannot be had whole is known to be cut, and asked for again the next time
    WAIT(settled(), 5);
    const Email *e = by_subject(id, "Mail 612");
    char key[300];
    snprintf(key, sizeof key, "%d/me@x.ge/body/%.140s", id, e->jid);
    LOCKED(long_one = atoi(e->jid + 1));
    for (int i = 0; i < 3; i++) {
        LOCKED(long_cut_always = i < 2);
        if (i != 1) jmap_cache_del(key); // the second time it is only not kept
        CHECK(body_of("Mail 612") == BODY_READY);
        e = by_subject(id, "Mail 612");
        CHECK(str_eq(e->html, i < 2 ? "<p>The beginning" : "<p>The beginning and the end</p>") && e->cut == (i < 2));
    }
    LOCKED(long_one = 0);
    CHECK(body_of("Mail 612") == BODY_READY && !by_subject(id, "Mail 612")->cut && strstr(by_subject(id, "Mail 612")->html, "the end")); // that one is kept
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
static void again(void) { window_read(); engine_stop(); model_clear(); loop_step(0); engine_start(); }
// The server changes what it allows while nobody is connected: a request that is on its way just then, or that the old run sends at its end, would go by what the old session says (1222)
#define AGAIN_WITH(...) do { window_read(); engine_stop(); model_clear(); loop_step(0); LOCKED((__VA_ARGS__)); engine_start(); } while (0)
static void one_gesture(void) { // the orders of one gesture are all on the disk or none of them, wherever the end comes: half of it may cut a series in two and lose what follows
    WAIT(settled(), 10);
    for (int k = 0; k < 8; k++) {
        const bool shut = k > 3; // then they go into the box
        LOCKED(S.down = 1000000);
        secrets_shut = shut;
        again();
        WAIT(shut ? jmap_key_answered() : ALL_READ, 10);
        wait_ms(300);
        CHECK(!engine_pending());
        Op *all[3];
        for (int i = 0; i < 3; i++) { all[i] = on_mail(OP_KEYWORDS, (const char *[]){"e710", "e711", "e712"}[i]); char word[20]; snprintf(word, sizeof word, "one%d", k); op_word(all[i], &all[i]->add, &all[i]->n_add, word); }
        writes_are(k % 4);
        engine_push_all(all, 3);
        CHECK(engine_pending() == 3);
        writes_are(0);
        engine_stop(); model_clear(); loop_step(0);
        writes_are(-1);
        secrets_shut = false;
        engine_start();
        WAIT(ALL_READ, 10);
        CHECK(engine_pending() == (k % 4 ? 3 : 0) || (printf("    after %d writes: %d of 3\n", k, engine_pending()), false));
        LOCKED(S.down = 0);
        engine_sync();
        WAIT(settled(), 20);
    }
}
static void certain_after_a_round(void) { // that orders were carried out is on the disk for certain after each round, by one sync and not one for each
    enum { MANY = 100 };
    WAIT(settled(), 10);
    LOCKED(S.down = 1000000);
    again();
    WAIT(ALL_READ, 10);
    wait_ms(300);
    for (int i = 0; i < MANY; i++) { char word[20]; snprintf(word, sizeof word, "round%d", i); Op *o = on_mail(OP_KEYWORDS, "e710"); op_word(o, &o->add, &o->n_add, word); engine_push(o); }
    atomic_store(&log_syncs, 0);
    LOCKED(S.down = 0);
    engine_sync();
    WAIT(settled(), 40);
    const int asked = LOCKED(S.requests); // the worker asks for something else only when it is through with the orders, and has seen to it that they are certain
    engine_sync();
    WAIT(LOCKED(S.requests) > asked, 20);
    const long sure = MAX(atomic_load(&log_synced), atomic_load(&log_sure));
    const int n = atomic_load(&log_syncs);
    CHECK((n >= 1 && n <= 5) || (printf("    %d orders, %d syncs\n", MANY, n), false));
    printf("  %d orders, %d syncs of the log\n", MANY, n);
    { // the power goes: what is not certain is lost, whoever has written it. None of the orders comes back
        char log[1100];
        struct stat st;
        snprintf(log, sizeof log, "%s/local.log", dir_data());
        writes_are(0);
        engine_stop(); model_clear(); loop_step(0);
        CHECK(!stat(log, &st) && sure > 0 && !truncate(log, MIN(sure, st.st_size)));
        writes_are(-1);
        LOCKED(S.down = 1000000);
        engine_start();
        WAIT(ALL_READ, 10);
        CHECK(!engine_pending() || (printf("    the power went after the round: %d of %d orders are back\n", engine_pending(), MANY), false));
        LOCKED(S.down = 0);
    }
    // A calendar has no uid: that it was tried is certain before it is made
    atomic_store(&log_syncs, 0);
    LOCKED(S.has_named = 1);
    again();
    WAIT(settled(), 30);
    Op *o = op_new(OP_PUT, id);
    o->kind = xstrdup("Calendar"); o->temp = 4900; o->json = xstrdup("{\"name\":\"Certain\"}");
    const int before = atomic_load(&log_syncs);
    engine_push(o);
    WAIT(settled() && LOCKED(named_there("Calendar", "Certain")) == 1, 20);
    WAIT(atomic_load(&log_syncs) >= before + 2, 2);
    pthread_mutex_lock(&S.mu);
    S.n_named = S.has_named = 0;
    pthread_mutex_unlock(&S.mu);
    again();
    WAIT(settled(), 30);
}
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
static const char *dir_data_of(void) { return dir_data(); }
static char walk_letter[17];
static const char *fetch_marked(const char *blob, const char *mark) { // as a letter asks that is being written
    Draft d = {.account = id};
    strcpy(d.letter, walk_letter);
    vec_push(&d.files, ((OutFile){.name = "a.txt", .type = "text/plain", .size = 5, .blob = (char *)blob, .mark = (char *)mark}));
    file.n = 0;
    engine_file_blob(id, NULL, &d, 0, file_came, NULL);
    WAIT(file.n == 1, 20);
    vec_free(&d.files);
    return file.text;
}
static void push_named(int temp, const char *mark, const char *blob, const char *text) { // a draft with a file
    Draft *d = xcalloc(1, sizeof *d);
    d->id = temp; d->account = id; d->mark = xstrdup(mark);
    d->subject = xstrdup("Refused"); d->html = xstrdup(text);
    OutFile f = {.name = xstrdup("a.txt"), .type = xstrdup("text/plain"), .size = 5, .mark = xstrdup(MARK_A)};
    if (blob) f.blob = xstrdup(blob), vec_push(&d->files, f); else free(f.name), free(f.type), free(f.mark);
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
// The last run is more than 60 days ago: what is noted of a letter is still there when the copies of open letters are read, and goes later, unless it was sent again
static void lost_and_exchanged(void) { // the file with what we know of the letters is gone, and meanwhile another server has come: the order that waits is not for that one, and the reason that is given is true
    WAIT(settled(), 20);
    LOCKED(S.down = 1000000);
    Op *o = on_mail(OP_KEYWORDS, "e5");
    op_word(o, &o->add, &o->n_add, "$flagged");
    const bool was = LOCKED(S.mail[4].flagged);
    engine_push(o);
    wait_ms(300);
    engine_stop();
    char path[1200];
    snprintf(path, sizeof path, "%s/mail-%d.log", dir_data(), id);
    int fd = open(path, O_WRONLY);
    CHECK(fd >= 0 && pwrite(fd, "?", 1, 0) == 1);
    close(fd);
    LOCKED(({ for (int i = 0; i < S.n; i++) snprintf(S.mail[i].mid, sizeof S.mail[i].mid, "another%d", i), S.mail[i].other++, S.mail[i].like = i + 5000; S.mail[4].flagged = false; 0; }));
    M.failed = 0;
    model_clear(); loop_step(0); engine_start();
    LOCKED(S.down = 0);
    engine_sync();
    WAIT(M.failed || LOCKED(S.mail[4].flagged), 40);
    CHECK((!was && M.failed == 1 && !LOCKED(S.mail[4].flagged) && strstr(M.why, "could not make sure")) || (printf("    lost and exchanged: told %d %s, the star of the other one %d\n", M.failed, M.why, LOCKED(S.mail[4].flagged)), false));
}
// The file with what we know is gone. Of seventeen letters that are to get a star the last one is another letter now, and all others are as they were
static void lost_and_one_other(void) {
    enum { N = 17, AT = 300, STEP = 31 };
    WAIT(settled(), 20);
    LOCKED(S.down = 1000000);
    for (int i = 0; i < N; i++) {
        char jid[12];
        snprintf(jid, sizeof jid, "e%d", AT + i * STEP + 1);
        LOCKED(S.mail[AT + i * STEP].flagged = false);
        Op *o = on_mail(OP_KEYWORDS, jid);
        op_word(o, &o->add, &o->n_add, "$flagged");
        engine_push(o);
    }
    wait_ms(500);
    engine_stop();
    char path[1200];
    snprintf(path, sizeof path, "%s/mail-%d.log", dir_data(), id);
    int fd = open(path, O_WRONLY);
    CHECK(fd >= 0 && pwrite(fd, "?", 1, 0) == 1);
    close(fd);
    const int last = AT + (N - 1) * STEP;
    LOCKED((snprintf(S.mail[last].mid, sizeof S.mail[last].mid, "theirs@x.ge"), S.mail[last].other++, S.mail[last].like = 9000, 0));
    M.failed = 0;
    model_clear(); loop_step(0); engine_start();
    LOCKED(S.down = 0);
    engine_sync();
    WAIT((M.failed || LOCKED(S.mail[last].flagged)) && engine_pending() == 0, 40);
    CHECK((M.failed && !LOCKED(S.mail[last].flagged)) || (printf("    one of seventeen is another one: told %d, its star %d\n", M.failed, LOCKED(S.mail[last].flagged)), false));
    // Our own file is lost, and nothing stands beside the orders either, as when the program is killed right after the order was given: the order itself says which letter the person saw
    WAIT(settled(), 20);
    char jid_[12];
    Op *o_;
    const int seen_ = LOCKED(new_mail("Seen and killed", "seen@x.ge")->id);
    engine_sync();
    WAIT(settled() && by_subject(id, "Seen and killed"), 20);
    LOCKED(S.down = 1000000);
    M.failed = 0;
    snprintf(jid_, sizeof jid_, "e%d", seen_);
    o_ = on_mail(OP_KEYWORDS, jid_);
    op_word(o_, &o_->add, &o_->n_add, "$flagged");
    engine_push(o_);
    wait_ms(300);
    char beside[40];
    snprintf(beside, sizeof beside, "op-known/%d", id);
    CHECK(jmap_db_has(jmap_ops_db(), beside));
    jmap_db_del(jmap_ops_db(), beside);
    jmap_db_commit(jmap_ops_db(), true);
    atomic_store(&writes_left, 0); // the run ends here, and writes nothing more
    engine_stop();
    atomic_store(&writes_left, -1);
    fd = open(path, O_WRONLY);
    CHECK(fd >= 0 && pwrite(fd, "?", 1, 0) == 1);
    close(fd);
    model_clear(); loop_step(0); engine_start();
    LOCKED(S.down = 0);
    engine_sync();
    WAIT(M.failed || LOCKED(S.mail[seen_ - 1].flagged), 40);
    CHECK((!M.failed && LOCKED(S.mail[seen_ - 1].flagged)) || (printf("    seen, and killed right after: told %d %s, its star %d\n", M.failed, M.why, LOCKED(S.mail[seen_ - 1].flagged)), false));
    // And one of which nothing was ever kept here: nobody can say whether it is the one that was meant
    WAIT(settled(), 20);
    const int fresh = LOCKED((S.down = 1000000, new_mail("Never seen here", "never@x.ge"), S.n));
    char jid[12];
    snprintf(jid, sizeof jid, "e%d", fresh);
    Op *o = on_mail(OP_KEYWORDS, jid);
    op_word(o, &o->add, &o->n_add, "$flagged");
    M.failed = 0;
    engine_push(o);
    wait_ms(300);
    LOCKED((S.down = 0, S.lines++));
    engine_sync();
    WAIT(engine_pending() == 0, 40);
    CHECK((M.failed == 1 && !LOCKED(S.mail[fresh - 1].flagged) && strstr(M.why, "cannot tell")) || (printf("    one that was never seen here: told %d %s, its star %d\n", M.failed, M.why, LOCKED(S.mail[fresh - 1].flagged)), false));
}
static void notes_of_old(void) {
    extern double jmap_notes_wait;
    const double was = jmap_notes_wait;
    char now[40];
    WAIT(settled(), 20);
    engine_save_blob("op-posted/00000000000000aa", "1000 3 0 3 0"); engine_save_blob("op-posted/00000000000000ab", "1000 3 0 3 0"); engine_save_blob("op-sealed/0ld0ld0ld", "1000");
    jmap_notes_wait = 3;
    again();
    WAIT(settled(), 20);
    char *posted = engine_load_blob("op-posted/00000000000000aa");
    CHECK(posted && str_eq(posted, "1000 3 0 3 0") && engine_was_sealed("0ld0ld0ld"));
    free(posted);
    snprintf(now, sizeof now, "%lld 5 0 5 0", (long long)time(NULL));
    engine_save_blob("op-posted/00000000000000ab", now);
    WAIT(!engine_was_sealed("0ld0ld0ld"), 10);
    CHECK(!(posted = engine_load_blob("op-posted/00000000000000aa")));
    CHECK((posted = engine_load_blob("op-posted/00000000000000ab")) && str_eq(posted, now));
    free(posted);
    jmap_notes_wait = was;
}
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
// ── Every step at which something can happen to the files of a draft ──
// The letter has three: a picture in the text, one that is attached and has the same name, type and size, and an empty one. The draft is on the server (V0); it is saved once more
// (V1), and then Encrypt is switched on, or it is saved again. The copy of the letter on this computer says the names of V0 all the time: it is one version behind. At each request,
// one after the other, the way breaks, the answer is lost, an answer comes that is about another letter, the power goes, or another computer puts a third picture that is like the two
// in the place of the attached one. After each write that reaches the disk the power goes as well. In the end each file is itself, or it is said that it is not there; no version goes
// before its files are elsewhere, and none stays when the letter is encrypted
static const struct { const char *mark, *name, *cid, *bytes; } OF_THREE[] = {
    {"1111111111111111111111111111111111111a", "image.png", NULL, "straw"}, {"1111111111111111111111111111111111111b", "image.png", "pic@fosta", "paper"}, {"1111111111111111111111111111111111111c", "empty.txt", NULL, ""}};
static char walk_letter[17] = "0123456789abcdef", walk_mark[30];
static char walk_path[300]; static unsigned long long walk_sum; // where the attached one lay when it was attached, and the hash of it
static bool walk_certain(const char *bytes) {
    char name[80];
    for (int i = 0; i < COUNT(OF_THREE); i++) if (str_eq(OF_THREE[i].bytes, bytes)) { engine_back_name(walk_letter, OF_THREE[i].mark, name); return jmap_kept_has(name); }
    return true; // not one of this letter
}
static int walk_version(const char *mid, const char *attached, const char *its_mark) { // under S.mu
    SMail *m = new_mail("Walked", mid);
    m->draft = m->filed = true;
    static const int ORDER[] = {1, 0, 2};
    for (int k = 0; k < 3; k++) {
        const int i = ORDER[k];
        typeof(S.file[0]) *f = &S.file[S.n_file++];
        f->in = m->id;
        snprintf(f->blob, sizeof f->blob, "w%d", S.n_file); snprintf(f->name, sizeof f->name, "%s", OF_THREE[i].name); snprintf(f->type, sizeof f->type, "image/png"); snprintf(f->bytes, sizeof f->bytes, "%s", i ? OF_THREE[i].bytes : attached);
        if (OF_THREE[i].cid) snprintf(f->cid, sizeof f->cid, "%s", OF_THREE[i].cid); else snprintf(f->cid, sizeof f->cid, "%s@file.fosta", i ? OF_THREE[i].mark : its_mark);
    }
    return m->id;
}
static void second_computer(void) { // it has read the newest version, exchanged the picture, and saved: what it had read goes
    char mid[90];
    snprintf(mid, sizeof mid, "%s.ffffffffffffff.0badcafe.beef@x.ge", walk_mark);
    const int its = walk_version(mid, "other", MARK_C);
    for (int i = 0; i < S.n; i++) if (str_eq(S.mail[i].subject, "Walked") && !S.mail[i].dead && S.mail[i].id != its) S.mail[i].dead = true, S.mail[i].changed = ++S.state;
}
static void walk_push(int temp, char blobs[3][16], bool draft) {
    Buf w = {0};
    char name[80];
    if (!draft) {
        Op *o = op_new(OP_WITHDRAW, id);
        o->temp = temp; o->name = xstrdup(walk_mark);
        buf_fmt(&w, "+%s 1", walk_letter); op_word(o, &o->remove, &o->n_remove, w.p);
        for (int i = 0; i < COUNT(OF_THREE); i++) {
            engine_back_name(walk_letter, OF_THREE[i].mark, name);
            w.n = 0; buf_fmt(&w, "%s\t%zu\t%s\t%s\t%llu\t%s\t%s", name, strlen(OF_THREE[i].bytes), blobs[i], OF_THREE[i].cid ? OF_THREE[i].cid : "", i ? 0 : walk_sum, i ? "" : walk_path, OF_THREE[i].name);
            op_word(o, &o->remove, &o->n_remove, w.p);
        }
        engine_push(o);
    } else {
        Draft *d = xcalloc(1, sizeof *d);
        d->id = temp; d->account = id; d->mark = xstrdup(walk_mark); d->subject = xstrdup("Walked"); d->rev = 1;
        strcpy(d->letter, walk_letter);
        buf_fmt(&w, "<p>%d <img src=\"cid:pic@fosta\"></p>", temp); d->html = xstrdup(w.p);
        for (int i = 0; i < COUNT(OF_THREE); i++) vec_push(&d->files, ((OutFile){.name = xstrdup(OF_THREE[i].name), .type = xstrdup("image/png"), .cid = OF_THREE[i].cid ? xstrdup(OF_THREE[i].cid) : NULL, .size = strlen(OF_THREE[i].bytes), .blob = xstrdup(blobs[i]), .mark = xstrdup(OF_THREE[i].mark)}));
        Op *o = op_new(OP_DRAFT, id);
        o->draft = d; o->temp = temp;
        engine_push(o);
    }
    buf_free(&w);
}
static int walked_open(void) { return LOCKED(({ int n_ = 0; for (int i = 0; i < S.n; i++) n_ += !S.mail[i].dead && S.mail[i].draft && str_eq(S.mail[i].subject, "Walked") && !strstr(S.mail[i].mid, ".beef@"); n_; })); }
static bool walk(int how, int at, bool encrypt, bool apart, int temp) { // false: there is no such step any more. apart: the second order comes when the first is done
    char blobs[3][16];
    const int run = LOCKED(++S.walks);
    snprintf(walk_letter, sizeof walk_letter, "%016x", run);
    snprintf(walk_mark, sizeof walk_mark, "0123456789abcdef32%06x", run);
    pthread_mutex_lock(&S.mu);
    Buf mid = {0};
    mark_version(&mid, walk_mark, 7), buf_str(&mid, "@x.ge");
    const int v0 = walk_version(mid.p, OF_THREE[0].bytes, OF_THREE[0].mark);
    buf_free(&mid);
    for (int k = 0; k < 3; k++) snprintf(blobs[(int[]){1, 0, 2}[k]], sizeof blobs[0], "w%d", S.n_file - 2 + k);
    S.steps = 0, S.step_at = how == WRITES ? 0 : at, S.step_how = how, S.lost_file = 0, S.unsure = 0, S.all_sure = how == NOTHING && !encrypt;
    pthread_mutex_unlock(&S.mu);
    engine_sync();
    if (how == WRITES) writes_are(at);
    walk_push(temp, blobs, true);
    if (apart) IN_TIME(dead() || settled(), 15);
    walk_push(temp + 1, blobs, !encrypt);
    wait_ms(30); // the order is given first, and the letter is written after it. Nothing of it may have gone before that
    CHECK(!encrypt || dead() || how == SECOND_COMPUTER || walked_open()); // that one deletes them itself
    engine_letter_kept(walk_letter, 1);
    IN_TIME(dead() || (settled() && (encrypt ? !walked_open() : walked_open() == 1)), 15);
    LOCKED(S.step_at = 0);
    pthread_mutex_lock(&one_write);
    if (atomic_load(&writes_left) > 0) atomic_store(&writes_left, -1);
    pthread_mutex_unlock(&one_write);
    const bool reached = how == WRITES ? dead() : LOCKED(S.steps) >= at;
    if (dead()) {
        engine_stop(); model_clear(); loop_step(0);
        writes_are(-1);
        engine_start();
        WAIT(settled() || engine_pending(), 20);
        walk_push(temp + 2, blobs, !encrypt); // the letter is opened again, and written down after that
        engine_letter_kept(walk_letter, 1);
    } else if (!encrypt && how != NOTHING) walk_push(temp + 2, blobs, true); // it goes on being written, and the copy on this computer still says the names of V0
    const bool over = IN_TIME(settled() && (encrypt ? !walked_open() : walked_open() == 1), 25);
    char got[3][20];
    bool each = true;
    for (int i = 0; i < 3; i++) {
        snprintf(got[i], sizeof got[i], "%s", fetch_marked(blobs[i], OF_THREE[i].mark));
        each &= str_eq(got[i], OF_THREE[i].bytes) || (how == SECOND_COMPUTER && !*got[i]); // it has deleted what it took it from
    }
    if (!encrypt) { // what the letter would be sent with
        int right = 0;
        pthread_mutex_lock(&S.mu);
        for (int i = 0; i < S.n_file; i++) if (S.file[i].in > v0 && !S.mail[S.file[i].in - 1].dead && S.mail[S.file[i].in - 1].draft && str_eq(S.mail[S.file[i].in - 1].subject, "Walked") && !strstr(S.mail[S.file[i].in - 1].mid, ".beef@"))
            for (int k = 0; k < 3; k++) right += str_starts(S.file[i].cid, OF_THREE[k].cid ? OF_THREE[k].cid : OF_THREE[k].mark) && str_eq(S.file[i].bytes, OF_THREE[k].bytes);
        pthread_mutex_unlock(&S.mu);
        each &= right == 3 || how == SECOND_COMPUTER;
    }
    CHECK((over && each && !LOCKED(S.lost_file) && !LOCKED(S.unsure)) || (printf("    how %d, step %d, encrypt %d, apart %d: over %d, open %d, \"%s\" \"%s\" \"%s\", deleted too early %d\n", how, at, encrypt, apart, over, walked_open(), got[0], got[1], got[2], LOCKED(S.lost_file)), false));
    LOCKED(({ for (int i = 0; i < S.n; i++) if (str_eq(S.mail[i].subject, "Walked") && !S.mail[i].dead) S.mail[i].dead = true, S.mail[i].changed = ++S.state; 0; }));
    engine_back_gone(walk_letter, 0, 0);
    return reached;
}
static void walk_begin(int temp, char blobs[3][16]) { // V0 is there, and the server knows its files
    const int run = LOCKED(++S.walks);
    snprintf(walk_letter, sizeof walk_letter, "%016x", run);
    snprintf(walk_mark, sizeof walk_mark, "0123456789abcdef32%06x", run);
    Buf mid = {0};
    mark_version(&mid, walk_mark, 7), buf_str(&mid, "@x.ge");
    LOCKED((walk_version(mid.p, OF_THREE[0].bytes, OF_THREE[0].mark), S.lost_file = 0));
    for (int k = 0; k < 3; k++) snprintf(blobs[(int[]){1, 0, 2}[k]], sizeof blobs[0], "w%d", LOCKED(S.n_file) - 2 + k);
    (void)temp;
    buf_free(&mid);
}
static bool walk_whole(char blobs[3][16]) { bool is = true; for (int i = 0; i < 3; i++) is &= str_eq(fetch_marked(blobs[i], OF_THREE[i].mark), OF_THREE[i].bytes); return is; }
// Neither here nor in walk is this a process that is killed: nothing more reaches the disk or the server from that moment on, the engine is stopped, and begins anew with what the disk has.
// A real kill -9 is what tests/app/live/killed.py and withdraw.py do
static void walk_restart(void) { engine_stop(); model_clear(); loop_step(0); engine_start(); WAIT(settled() || engine_pending(), 20); }
// The order to take the draft away is on the disk, and the letter is not yet: the power may go, and then the draft is all that there is of it. So it stays until the letter is there
static void letter_first(void) {
    extern atomic_int jmap_letter_wait;
    char blobs[3][16];
    enum { COMES, LOST, OVER, COMES_AGAIN, WAYS };
    for (int way = 0; way < WAYS; way++) {
        const int temp = 9900 + way * 5;
        walk_begin(temp, blobs);
        walk_push(temp, blobs, false);
        CHECK(!IN_TIME(!walked_open(), 2.5));
        if (way == OVER) engine_letter_kept(walk_letter, 0x7fffffff); // thrown away, or sent; and the program ends before the order is carried out
        if (way == OVER || way == LOST || way == COMES_AGAIN) { if (way == OVER) LOCKED(S.down = 1000000); walk_restart(); LOCKED(S.down = 0); }
        if (way == LOST || way == COMES_AGAIN) CHECK(!IN_TIME(!walked_open(), 2.5));
        if (way == COMES || way == COMES_AGAIN) engine_letter_kept(walk_letter, 1);
        if (way == LOST) { // nobody has it: that is said, the draft can be seen, and it is asked about again. The letter turns up after all: then it goes, and nothing is said any more
            const int was = atomic_load(&jmap_letter_wait);
            atomic_store(&jmap_letter_wait, 0), M.failed = 0;
            CHECK(IN_TIME(M.failed == 1 && !engine_pending(), 20) && strstr(M.why, "may be all that there is") && walked_open() == 1);
            atomic_store(&jmap_letter_wait, was);
            walk_restart(); // also in the next run
            CHECK(!IN_TIME(!walked_open(), 1.5) && walk_whole(blobs));
            engine_letter_kept(walk_letter, 1);
            CHECK(IN_TIME(!walked_open(), 40) && walk_whole(blobs) && !LOCKED(S.lost_file));
        } else CHECK((IN_TIME(!walked_open(), 20) && walk_whole(blobs) && !LOCKED(S.lost_file)) || (printf("    way %d\n", way), false));
        engine_back_gone(walk_letter, 0, 0);
    }
    #define WALK_OVER LOCKED(({ for (int i = 0; i < S.n; i++) if (str_eq(S.mail[i].subject, "Walked") && !S.mail[i].dead) S.mail[i].dead = true, S.mail[i].changed = ++S.state; 0; }))
    // The list of its files is wrong in one part, and the id that the letter knows is gone: that is no "it is not in there". The same with keywords that are no list of words: no "it is no draft"
    for (int way = 0; way < 2; way++) {
        walk_begin(9930 + way, blobs);
        engine_letter_kept(walk_letter, 1);
        LOCKED((way ? (S.odd_words = 1000000) : (S.odd_part = 1000000)));
        if (!way) { LOCKED(({ for (int i = 0; i < S.n_file; i++) if (S.file[i].in && str_eq(S.file[i].blob, blobs[0])) { S.file[i] = S.file[S.n_file - 1]; S.n_file--; break; } 0; })); } // as one that the part with the number was
        M.failed = 0;
        walk_push(9930 + way, blobs, false);
        CHECK(IN_TIME(M.failed, 60) && walked_open() == 1 && strstr(M.why, "unencrypted copy"));
        LOCKED((S.odd_words = S.odd_part = 0));
        if (way) CHECK(IN_TIME(!walked_open(), 60) && walk_whole(blobs)); else WALK_OVER;
    }
    // Another file lies at the path by now, as long as the one that was attached: what was attached is brought from the draft. Unchanged, it is taken from there
    for (int other = 0; other < 2; other++) {
        walk_begin(9935 + other, blobs);
        engine_letter_kept(walk_letter, 1);
        snprintf(walk_path, sizeof walk_path, "%s/attached", getenv("XDG_DATA_HOME"));
        walk_sum = draft_sum(&(OutFile){.data = {.p = (char *)OF_THREE[0].bytes, .n = 5}});
        CHECK(write_file(walk_path, other ? "other" : OF_THREE[0].bytes, 5, 0600));
        walk_push(9935 + other, blobs, false);
        CHECK(IN_TIME(!walked_open(), 20) && walk_whole(blobs) && !LOCKED(S.lost_file));
        unlink(walk_path); *walk_path = 0, walk_sum = 0;
    }
    // Two ids that differ only at their end, after 200 characters, and the first file lies in the cache: the second one is not taken from there
    {
        jmap_cache_limit(1u << 20);
        walk_begin(9940, blobs);
        engine_letter_kept(walk_letter, 1);
        char long_[3][240], word[1000], name[80];
        LOCKED(({ for (int k = 0; k < 3; k++) for (int i = 0; i < S.n_file; i++) if (S.file[i].in && str_eq(S.file[i].blob, blobs[k])) { snprintf(long_[k], sizeof long_[k], "w%0200d%d", 7, k); strcpy(S.file[i].blob, long_[k]); } 0; }));
        CHECK(str_eq(fetch_marked(long_[1], OF_THREE[1].mark), OF_THREE[1].bytes));
        Op *o = op_new(OP_WITHDRAW, id);
        o->temp = 9940; o->name = xstrdup(walk_mark);
        snprintf(word, sizeof word, "+%s 1", walk_letter); op_word(o, &o->remove, &o->n_remove, word);
        for (int i = 0; i < 3; i++) { engine_back_name(walk_letter, OF_THREE[i].mark, name); snprintf(word, sizeof word, "%s\t%zu\t%s\t%s\t0\t\t%s", name, strlen(OF_THREE[i].bytes), long_[i], OF_THREE[i].cid ? OF_THREE[i].cid : "", OF_THREE[i].name); op_word(o, &o->remove, &o->n_remove, word); }
        engine_push(o);
        CHECK(IN_TIME(!walked_open(), 20));
        for (int i = 0; i < 3; i++) { engine_back_name(walk_letter, OF_THREE[i].mark, name); snprintf(word, sizeof word, "#kept/%s", name); CHECK(str_eq(fetch_marked(word, OF_THREE[i].mark), OF_THREE[i].bytes)); }
        jmap_cache_limit(16);
    }
    // It is not deleted, and the refusal is none that one can read: that is no "it is gone". Then the folder of the copies cannot be written down: the draft stays as long
    for (int way = 0; way < 3; way++) { // 2: only the folder above it cannot, also when the copies are there already
        walk_begin(9945 + way, blobs);
        engine_letter_kept(walk_letter, 1);
        LOCKED((S.odd_refusal = way ? 0 : 1000000));
        atomic_store(&no_names, way);
        M.failed = 0;
        walk_push(9945 + way, blobs, false);
        if (way) CHECK(!IN_TIME(!walked_open(), 8)); else CHECK(IN_TIME(M.failed, 60) && walked_open() == 1 && strstr(M.why, "unencrypted copy"));
        LOCKED((S.odd_refusal = 0)), atomic_store(&no_names, false);
        CHECK(IN_TIME(!walked_open(), 60) && walk_whole(blobs));
    }
    // Nobody knows the draft but by its mark, and the list of drafts is wrong where it stands, or how many there are is no number, or it is left out, more than five times: none of that is "there is none"
    for (int way = 0; way < 3; way++) {
        walk_begin(9952 + way, blobs);
        engine_letter_kept(walk_letter, 1);
        LOCKED((S.odd_names = way == 0 ? 9 : 0, S.odd_total = way == 1 ? 9 : 0, S.leaves = way == 2 ? 9 : 0));
        M.failed = 0;
        walk_push(9952 + way, blobs, false);
        CHECK(IN_TIME(!walked_open(), 90) && !LOCKED(S.odd_names + S.odd_total + S.leaves) && walk_whole(blobs) && M.failed);
    }
    // The Content-ID of another picture begins with a mark of ours, and goes on
    // The same for a picture in the text: another one whose Content-ID goes on behind ours is another one. Its draft stays, and its bytes are not taken for ours
    CHECK(jmap_cid_same("<pic@x>", "pic@x") && !jmap_cid_same("pic@x>extra", "pic@x") && !jmap_cid_same("<pic@x>extra>", "<pic@x>") && !jmap_cid_same("", "") && !jmap_cid_same(NULL, NULL));
    {
        walk_begin(9970, blobs);
        engine_letter_kept(walk_letter, 1);
        LOCKED(({ for (int i = 0; i < S.n_file; i++) if (S.file[i].in && str_eq(S.file[i].blob, blobs[1])) strcpy(S.file[i].cid, "pic@fosta>extra"), strcpy(S.file[i].bytes, "other"), strcpy(S.file[i].blob, "w77777"); 0; }));
        M.failed = 0;
        walk_push(9970, blobs, false);
        CHECK(IN_TIME(M.failed, 60) && walked_open() == 1 && str_eq(fetch_marked(blobs[1], OF_THREE[1].mark), ""));
        WALK_OVER;
    }
    { const char *c_ = jmap_part_mark(MARK_A "@file.fosta"); CHECK(c_ && jmap_part_mark("<" MARK_A "@file.fosta>") && !jmap_part_mark(MARK_A "@file.fosta.example") && !jmap_part_mark("<" MARK_A "@file.fosta.example>") && !jmap_part_mark("<" MARK_A "@file.fosta")); }
    // A draft was made, its answer was lost, and many newer ones lie before it: it is looked for among all of them
    {
        walk_begin(9948, blobs);
        engine_letter_kept(walk_letter, 1);
        const int first = LOCKED(S.n) + 1, got = LOCKED(S.max_get);
        LOCKED(({ strcpy(S.mail[S.n - 1].mid, "its-answer-was-lost@x.ge"); for (int i = 0; i < 620; i++) { char mid_[30]; snprintf(mid_, sizeof mid_, "newer%d@x.ge", i); new_mail("Newer", mid_)->draft = true; } S.max_get = 10; 0; }));
        walk_restart();
        WAIT(settled(), 60);
        Op *o = op_new(OP_WITHDRAW, id);
        o->temp = 9948; o->name = xstrdup(walk_mark);
        op_word(o, &o->remove, &o->n_remove, "-");
        op_word(o, &o->add, &o->n_add, "its-answer-was-lost@x.ge");
        engine_push(o);
        CHECK(IN_TIME(!walked_open(), 60));
        LOCKED(({ for (int i = first - 1; i < S.n; i++) if (!S.mail[i].dead && str_eq(S.mail[i].subject, "Newer")) S.mail[i].dead = true, S.mail[i].changed = ++S.state; S.max_get = got; 0; }));
        walk_restart();
        CHECK(IN_TIME(settled(), 60));
    }
    // The order is on the disk, the letter is not, and the server cannot say which drafts there are: nobody is told to delete the draft, for it is all that there is. Once the letter is here it is said so
    for (int here = 0; here < 2; here++) {
        walk_begin(9980 + here, blobs);
        Op *o = op_new(OP_WITHDRAW, id);
        o->temp = 9980 + here; o->name = xstrdup(walk_mark);
        char word[60];
        snprintf(word, sizeof word, "+%s 1", walk_letter); op_word(o, &o->remove, &o->n_remove, word);
        if (here) engine_letter_kept(walk_letter, 1);
        M.failed = 0;
        LOCKED(S.odd_names = 1000000);
        engine_push(o);
        CHECK(IN_TIME(M.failed, 60) && !!strstr(M.why, "Delete it in Drafts") == here && !!strstr(M.why, "before you delete it") == !here && walked_open() == 1);
        LOCKED(S.odd_names = 0);
        engine_letter_kept(walk_letter, 1);
        CHECK(IN_TIME(!walked_open(), 60));
    }
    // Two orders with nobody's letter behind them, the second one long after the first: each has its own minute
    {
        const int was = atomic_load(&jmap_letter_wait);
        atomic_store(&jmap_letter_wait, 4);
        for (int k = 0; k < 2; k++) {
            walk_begin(9960 + k, blobs);
            walk_push(9960 + k, blobs, false);
            wait_ms(200);
            walk_restart();
            CHECK(!IN_TIME(!engine_pending(), 2)); // not at once
            CHECK(IN_TIME(!engine_pending(), 20) && walked_open() == 1);
            WALK_OVER;
        }
        atomic_store(&jmap_letter_wait, was);
    }
    // The server has forgotten the picture of a letter, and another letter's leftover has one of the same name in the text: it is not taken. In one of this very letter it is found (891)
    for (int own = 0; own < 2; own++) {
        walk_begin(9970 + own, blobs);
        const int its = LOCKED(S.n);
        char jid[20];
        snprintf(jid, sizeof jid, "e%d", its);
        LOCKED(({ strcpy(S.mail[its - 1].mid, own ? "mine-tried@x.ge" : "another-tried@x.ge"); if (!own) for (int i = 0; i < S.n_file; i++) if (S.file[i].in == its && str_eq(S.file[i].blob, blobs[1])) strcpy(S.file[i].bytes, "other"); S.no_deleting = 1000; 0; }));
        Op *o = op_new(OP_UNSEND, id);
        o->temp = 9975 + own;
        op_word(o, &o->add, &o->n_add, S.mail[its - 1].mid);
        char word[40];
        snprintf(word, sizeof word, "+%s 1", own ? walk_letter : "fedcba9876543210");
        op_word(o, &o->remove, &o->n_remove, word);
        engine_push(o);
        CHECK(IN_TIME(LOCKED(S.no_deleting) < 1000, 20));
        snprintf(blobs[1], sizeof blobs[1], "w99998");
        refusal.lacks = 0;
        snprintf(walk_mark, sizeof walk_mark, "0123456789abcdef32fff%03d", own);
        walk_push(9980 + own, blobs, true);
        CHECK(IN_TIME(settled() || refusal.lacks, 20) && (refusal.lacks == 0) == (own == 1));
        LOCKED((S.no_deleting = 0));
        WALK_OVER;
        CHECK(IN_TIME(settled(), 30));
    }
    // Another program has written the version that is there: its attached picture says no mark, and the letter knows it by an id that is gone. Nobody can tell whether it is that one. So
    // the words are saved without it, that is said, and the version that may have it stays
    walk_begin(9940, blobs);
    engine_letter_kept(walk_letter, 1);
    LOCKED(({ for (int i = 0; i < S.n_file; i++) if (S.file[i].in && str_eq(S.file[i].blob, blobs[0])) S.file[i].cid[0] = 0; 0; }));
    snprintf(blobs[0], sizeof blobs[0], "w99999");
    refusal.lacks = 0;
    walk_push(9940, blobs, true);
    CHECK(IN_TIME(refusal.lacks && settled(), 20) && walked_open() == 2 && !LOCKED(S.lost_file) && strstr(refusal.why, "image.png"));
    LOCKED(({ for (int i = 0; i < S.n; i++) if (str_eq(S.mail[i].subject, "Walked") && !S.mail[i].dead) S.mail[i].dead = true, S.mail[i].changed = ++S.state; 0; }));
    // A new version was made, the server never said what its files are called there, and then Encrypt is switched on. Nobody is told to delete the draft, for it is the only one that has them
    walk_begin(9950, blobs);
    engine_letter_kept(walk_letter, 1);
    LOCKED(S.no_list = 1000000);
    walk_push(9950, blobs, true);
    CHECK(IN_TIME(walked_open() == 2 && LOCKED(S.no_list) <= 1000000 - 1 && engine_pending() == 1, 40) && !LOCKED(S.lost_file)); // so the version before it stays; and the order waits, for the same answer says whether the words are there (jmap_weigh)
    LOCKED(({ for (int i = 0, n_ = 0; i < S.n && !n_; i++) if (str_eq(S.mail[i].subject, "Walked") && !S.mail[i].dead) S.mail[i].dead = true, S.mail[i].changed = ++S.state, n_ = 1; 0; })); // but another program deletes that one
    M.failed = 0;
    walk_push(9951, blobs, false);
    CHECK(IN_TIME(M.failed, 60) && !strstr(M.why, "Delete it in Drafts") && strstr(M.why, "may be nowhere else"));
    CHECK(walked_open() && !LOCKED(S.lost_file));
    LOCKED(S.no_list = 0);
    CHECK(IN_TIME(!walked_open(), 60) && walk_whole(blobs) && !LOCKED(S.lost_file));
    engine_back_gone(walk_letter, 0, 0);
}
static void files_walk(void) {
    extern atomic_int jmap_pause;
    const int pause = atomic_exchange(&jmap_pause, 1);
    WAIT(settled(), 20);
    LOCKED(S.slow_down = 1); // which names the way for downloads
    again();
    WAIT(settled(), 20);
    jmap_cache_limit(16); // nothing is found there by luck: a larger file, or one of long ago, would not be either
    LOCKED((S.whole_files = true, S.certain = walk_certain, S.stranger = new_mail("A stranger", "stranger@x.ge")->id));
    int temp = 10000, runs = 0, w_, h_, a_;
    if (!getenv("WALK") || str_eq(getenv("WALK"), "first")) letter_first();
    if (getenv("WALK") && str_eq(getenv("WALK"), "first")) { walk(NOTHING, 1, false, true, temp); return; }
    if (getenv("WALK") && sscanf(getenv("WALK"), "%d %d %d", &w_, &h_, &a_) == 3) { walk(h_, a_, w_ & 1, w_ & 2, temp); return; } // one of them alone, by hand
    for (int way = 0; way < 4; way++)
        for (int how = NOTHING; how < HOWS; how++) {
            int at = 1;
            for (; at < 60 && walk(how, at, way & 1, way & 2, temp); at++, temp += 3, runs++) if (how == NOTHING) break;
            printf("    encrypt %d, apart %d, how %d: %d steps\n", way & 1, way >> 1, how, at - 1);
        }
    printf("    %d ways walked\n", runs);
    LOCKED((S.whole_files = false, S.slow_down = 0));
    jmap_cache_limit(1u << 30);
    snprintf(walk_letter, sizeof walk_letter, "0123456789abcdef");
    atomic_store(&jmap_pause, pause);
    CHECK(IN_TIME(settled(), 20));
}
static void push_draft(int temp, int before, const char *blob, const char *text) {
    Draft *d = xcalloc(1, sizeof *d);
    d->id = temp; d->account = id; d->draft_email = before;
    d->subject = xstrdup("Kept draft"); d->html = xstrdup(text);
    vec_push(&d->to, ((Addr){NULL, xstrdup("you@x.ge")}));
    OutFile f = {.name = xstrdup("a.txt"), .type = xstrdup("text/plain"), .size = 5, .mark = xstrdup(MARK_A)};
    if (blob) f.blob = xstrdup(blob); else buf_str(&f.data, "paper");
    vec_push(&d->files, f);
    Op *o = op_new(OP_DRAFT, id);
    o->draft = d; o->temp = temp;
    engine_push(o);
}
static int on_server(const char *subject) { int n = 0; for (int i = 0; i < S.n; i++) n += !S.mail[i].dead && str_eq(S.mail[i].subject, subject); return n; }
static void wait_ms(int ms);
// Another file lies at the path when it is opened, and the one that was attached lies there again before anybody looks what it is. What is read is what is looked at, so it is not taken
static void one_look(void) {
    char a_[280], b_[280], link_[280];
    snprintf(a_, sizeof a_, "%s/look-a", getenv("HOME")); snprintf(b_, sizeof b_, "%s/look-b", getenv("HOME")); snprintf(link_, sizeof link_, "%s/look", getenv("HOME"));
    CHECK(write_file(a_, "paper", 5, 0600) && write_file(b_, "straw", 5, 0600) && !symlink(a_, link_));
    OutFile f = {.path = link_, .size = 5, .stamp = draft_stamp(link_)};
    Buf got = {0};
    CHECK(draft_bytes(&f, &got) && got.n == 5 && !memcmp(got.p, "paper", 5));
    buf_free(&got);
    unlink(link_); CHECK(!symlink(b_, link_));
    snprintf(swap_to, sizeof swap_to, "%s", a_); snprintf(swap_link, sizeof swap_link, "%s", link_);
    CHECK(!draft_bytes(&f, &got) && !got.n && !*swap_link && draft_stamp(link_) == f.stamp);
    unlink(link_), unlink(a_), unlink(b_);
}
static void refused_drafts(void) { // whatever the server says to a draft, its words stay until it has them (303)
    extern atomic_int jmap_pause;
    static const char *const SAYS[] = {"{\"type\":\"tooLarge\"}", "{\"type\":\"overQuota\"}", "{\"type\":\"forbidden\"}", "{\"type\":\"invalidProperties\",\"properties\":[\"mailboxIds\"],\"description\":\"mailboxId drafts does not exist.\"}", "{\"type\":\"serverFail\"}"};
    static const char *const NAME = "998877665544332211009988";
    WAIT(settled(), 10);
    int pause = atomic_exchange(&jmap_pause, 1), temp = 5400; // not those of undone_in_time: what becomes of a letter is noted by its number (without), and one of those that are taken back there would be taken for one that is sent here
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
        vec_push(&d->files, ((OutFile){.name = xstrdup("a.txt"), .type = xstrdup("text/plain"), .size = 5, .blob = xstrdup(was), .mark = xstrdup(MARK_A)}));
        Op *o = op_new(OP_SEND, id);
        o->draft = d; o->temp = temp;
        // the newest version of its draft, which has the file
        LOCKED(({ char at[80]; snprintf(at, sizeof at, "%s.%x.0badcafe@x.ge", NAME, 8 + k); SMail *m = new_mail("Refused", at); m->draft = m->filed = true; 0; }));
        engine_push(o);
        for (int i = 0; i < 300 && !(M.sent_ok + M.sent_bad); i++) engine_sync(), wait_ms(100);
        CHECK((M.sent_ok == 1 && !M.sent_bad && !LOCKED(S.no_files_named) && given(what) == 1) || (printf("    broken %d times: sent %d, refused %d: %s\n", k, M.sent_ok, M.sent_bad, M.why), false));
        WAIT(settled(), 20);
    }
    // A version of its draft has a file of that name and size: 0: it says that it is another one, 1: it says nothing. Then nobody takes it for this one (another computer may have
    // put it in the place of ours), it is said, and no wrong one goes. From 2 on it says that it is this one. 3: first the
    // answer is no list, 4: it says nothing of that version: neither is a "no longer there"
    for (int way = 0; way < 5; way++) {
        char subject[40], what[60], mark[30];
        snprintf(was, sizeof was, "f%d", LOCKED(({ SMail *m = new_mail("Old version", "older@x.ge"); m->dead = m->filed = true; m->id; })));
        snprintf(mark, sizeof mark, "0123456789abcdef0110%04x", way); snprintf(subject, sizeof subject, "One like it %d", way); snprintf(what, sizeof what, "you@x.ge %s;", subject);
        LOCKED(({ char at[80]; snprintf(at, sizeof at, "%s.9.0badcafe@x.ge", mark); SMail *m = new_mail(subject, at); m->draft = m->filed = true; m->bare = way == 1; S.leaves_out = m->id; S.out_times = way == 4 ? 2 : 0; S.no_list = way == 3 ? 2 : 0; 0; }));
        M.sent_ok = M.sent_bad = 0;
        Draft *d = xcalloc(1, sizeof *d);
        d->id = ++temp; d->account = id; d->mark = xstrdup(mark); d->subject = xstrdup(subject); d->text = xstrdup("x"); d->plain = true;
        vec_push(&d->to, ((Addr){NULL, xstrdup("you@x.ge")}));
        vec_push(&d->files, ((OutFile){.name = xstrdup("a.txt"), .type = xstrdup("text/plain"), .size = 5, .blob = xstrdup(was), .mark = xstrdup(way ? MARK_A : MARK_B)}));
        Op *o = op_new(OP_SEND, id);
        o->draft = d; o->temp = temp;
        engine_push(o);
        for (int i = 0; i < 300 && !(M.sent_ok + M.sent_bad); i++) engine_sync(), wait_ms(100);
        CHECK(!LOCKED(S.no_list + S.out_times));
        CHECK((way >= 2 ? M.sent_ok == 1 && given(what) == 1 : M.sent_bad == 1 && strstr(M.why, "no longer there") && !given(what)) || (printf("    way %d: sent %d, refused %d: %s\n", way, M.sent_ok, M.sent_bad, M.why), false));
        WAIT(settled(), 20);
    }
    // No version of its draft has it, but an earlier try of the same letter: taken back, its answer lost, and not deleted yet. Of another letter that is no help (891)
    for (int other = 0; other < 2; other++) {
        char subject[30], what[50], name[40], jid[20];
        snprintf(subject, sizeof subject, "Tried before %d", other); snprintf(what, sizeof what, "you@x.ge %s;", subject); snprintf(name, sizeof name, "tried%d@x.ge", other);
        const int lies = LOCKED(({ SMail *m = new_mail(other ? "Something else" : subject, name); m->draft = m->filed = true; if (other) strcpy(m->cid, MARK_B "@file.fosta"); m->id; }));
        snprintf(jid, sizeof jid, "e%d", lies);
        LOCKED(S.no_deleting = 1000);
        Op *o = op_new(OP_UNSEND, id);
        o->temp = ++temp;
        op_word(o, &o->add, &o->n_add, name);
        op_word(o, &o->remove, &o->n_remove, other ? "+fedcba9876543210 1" : "+0123456789abcdef 1"); // whose try it was
        engine_push(o);
        for (int i = 0; i < 100 && LOCKED(S.no_deleting) == 1000; i++) engine_sync(), wait_ms(100);
        CHECK(LOCKED(S.no_deleting) < 1000); // it is found, and is to go
        snprintf(was, sizeof was, "f%d", LOCKED(({ SMail *m = new_mail("Old version", "older@x.ge"); m->dead = m->filed = true; m->id; })));
        M.sent_ok = M.sent_bad = 0;
        Draft *d = xcalloc(1, sizeof *d);
        d->id = ++temp; d->account = id; strcpy(d->letter, "0123456789abcdef"); d->mark = xstrdup("0123456789abcdef01234891");
        d->subject = xstrdup(subject); d->text = xstrdup("x"); d->plain = true;
        vec_push(&d->to, ((Addr){NULL, xstrdup("you@x.ge")}));
        vec_push(&d->files, ((OutFile){.name = xstrdup("a.txt"), .type = xstrdup("text/plain"), .size = 5, .blob = xstrdup(was), .mark = xstrdup(MARK_A)}));
        o = op_new(OP_SEND, id);
        o->draft = d; o->temp = temp;
        engine_push(o);
        for (int i = 0; i < 300 && !(M.sent_ok + M.sent_bad); i++) engine_sync(), wait_ms(100);
        CHECK((other ? M.sent_bad == 1 && strstr(M.why, "no longer there") && !given(what) : M.sent_ok == 1 && given(what) == 1) || (printf("    other %d: sent %d, refused %d: %s\n", other, M.sent_ok, M.sent_bad, M.why), false));
        LOCKED(S.no_deleting = 0);
        for (int i = 0; i < 300 && !LOCKED(S.mail[lies - 1].dead); i++) engine_sync(), wait_ms(100);
        CHECK(LOCKED(S.mail[lies - 1].dead)); // and it goes all the same
        WAIT(settled(), 20);
    }
    // No version of the draft has it, and it lies on this disk as it did: it goes up once more. Changed since, or gone there too: then it is said (558)
    for (int k = 0; k < 4; k++) { // 3: an order of an earlier version of the program, which wrote no hash down: nobody knows whether it is still that one
        char path[300], subject[30], what[50];
        snprintf(path, sizeof path, "%s/file-%d", getenv("HOME"), k);
        if (k != 2) CHECK(write_file(path, k == 1 ? "longer" : "paper", k == 1 ? 6 : 5, 0600));
        const int ups = LOCKED(S.uploads);
        snprintf(was, sizeof was, "f%d", LOCKED(({ SMail *m = new_mail("Old version", "older@x.ge"); m->dead = m->filed = true; m->id; })));
        M.sent_ok = M.sent_bad = 0;
        Draft *d = xcalloc(1, sizeof *d);
        d->id = ++temp; d->account = id; d->mark = xstrdup("0123456789abcdef01234599");
        snprintf(subject, sizeof subject, "From the disk %d", k); snprintf(what, sizeof what, "you@x.ge %s;", subject);
        d->subject = xstrdup(subject); d->text = xstrdup("x"); d->plain = true;
        vec_push(&d->to, ((Addr){NULL, xstrdup("you@x.ge")}));
        vec_push(&d->files, ((OutFile){.name = xstrdup("a.txt"), .type = xstrdup("text/plain"), .size = 5, .blob = xstrdup(was), .mark = xstrdup(MARK_A), .path = xstrdup(path), .sum = k == 3 ? 0 : draft_sum(&(OutFile){.data = {.p = (char *)"paper", .n = 5}})}));
        Op *o = op_new(OP_SEND, id);
        o->draft = d; o->temp = temp;
        engine_push(o);
        WAIT(M.sent_ok + M.sent_bad, 20);
        CHECK(k ? !M.sent_ok && strstr(M.why, "no longer there") && !given(what) && LOCKED(S.uploads) == ups : M.sent_ok == 1 && given(what) == 1 && LOCKED(S.uploads) == ups + 1);
        WAIT(settled(), 20);
        unlink(path);
    }
    // It went up, and the cache took no copy: the letter is not called kept before there is one, and then the person may delete his. The server forgets it, and it goes up from ours (1131)
    {
        char path[300];
        snprintf(path, sizeof path, "%s/file-only", getenv("HOME"));
        CHECK(write_file(path, "paper", 5, 0600));
        const int ups = LOCKED(S.uploads);
        snprintf(was, sizeof was, "f%d", LOCKED(({ SMail *m = new_mail("Old version", "older@x.ge"); m->dead = m->filed = true; m->id; })));
        M.sent_ok = M.sent_bad = 0;
        LOCKED(S.down = 1000000);
        atomic_store(&no_space, true);
        Draft *d = xcalloc(1, sizeof *d);
        d->id = ++temp; d->account = id; d->mark = xstrdup("0123456789abcdef01234598");
        d->subject = xstrdup("Only there"); d->text = xstrdup("x"); d->plain = true;
        vec_push(&d->to, ((Addr){NULL, xstrdup("you@x.ge")}));
        vec_push(&d->files, ((OutFile){.name = xstrdup("a.txt"), .type = xstrdup("text/plain"), .size = 5, .blob = xstrdup(was), .path = xstrdup(path), .stamp = draft_stamp(path)}));
        Op *o = op_new(OP_SEND, id);
        o->draft = d; o->temp = temp;
        engine_push(o);
        bool kept = false;
        for (double end = now_s() + 2; now_s() < end;) kept |= mail_kept() || mail_sent_kept(temp), wait_ms(20);
        CHECK(!kept);
        extern bool jmap_finished_there(bool all, int temp);
        CHECK(jmap_finished_there(false, temp + 1000)); // another letter does not wait for what the worker still has to do for this one
        atomic_store(&no_space, false);
        WAIT(mail_kept() && mail_sent_kept(temp), 20);
        unlink(path);
        LOCKED(S.down = 0);
        for (int i = 0; i < 300 && !(M.sent_ok + M.sent_bad); i++) engine_sync(), wait_ms(100);
        CHECK((M.sent_ok == 1 && given("you@x.ge Only there;") == 1 && LOCKED(S.uploads) == ups + 1) || (printf("    sent %d, refused %d: %s\n", M.sent_ok, M.sent_bad, M.why), false));
        WAIT(settled(), 20);
    }
    // The copy on this computer says the name that a file had in the version before, and that one is gone: it is found under the new one (1005)
    LOCKED(S.slow_down = 1); // which names the way for downloads
    again();
    WAIT(settled(), 20);
    // The copy on this computer says the name that a file had in a version before, and that one is gone: it is found under the new one, also after a new start, for
    // our own versions were written down (1005). By nothing else: not by its name, its size or its place, for another file may be like it
    #define FETCH(blob) fetch_marked(blob, MARK_A)
    #define NEWEST(subject_) LOCKED(({ int last_ = 0; for (int i = 0; i < S.n; i++) if (!S.mail[i].dead && S.mail[i].draft && str_eq(S.mail[i].subject, subject_)) last_ = S.mail[i].id; last_; }))
    pthread_mutex_lock(&S.mu);
    for (int i = 0; i < S.n; i++) if (str_eq(S.mail[i].subject, "Refused") && !S.mail[i].dead) S.mail[i].dead = true, S.mail[i].changed = ++S.state;
    pthread_mutex_unlock(&S.mu);
    static const char CHAIN[] = "0123456789abcdef32c4a100";
    char first[20];
    const int lies0 = LOCKED(({ char at[80]; snprintf(at, sizeof at, "%s.7.0badcafe@x.ge", CHAIN); SMail *m = new_mail("Refused", at); m->draft = m->filed = true; m->id; }));
    snprintf(first, sizeof first, "f%d", lies0);
    int chain = ++temp;
    snprintf(was, sizeof was, "%s", first);
    for (int k = 0; k < 3; k++) { // three versions, each of which the one before goes with
        if (k == 1) LOCKED((S.no_list = 2)); // what the new version calls its files is asked until it is said
        push_named(chain, CHAIN, was, k ? k == 1 ? "<p>two</p>" : "<p>three</p>" : "<p>one</p>");
        WAIT(settled() && NEWEST("Refused") > (k ? atoi(was + 1) : lies0), 20);
        snprintf(was, sizeof was, "f%d", NEWEST("Refused"));
        if (!k) snprintf(first, sizeof first, "%.18s", was); // that of the first version that we have made
    }
    CHECK(strcmp(first, was) && LOCKED(S.mail[atoi(first + 1) - 1].dead));
    CHECK(str_eq(FETCH(first), "paper"));
    again(); WAIT(settled(), 20);
    CHECK(str_eq(FETCH(first), "paper")); // that was written down
    { char other[20]; snprintf(other, sizeof other, "f%d", LOCKED(({ SMail *m = new_mail("Old version", "older@x.ge"); m->dead = m->filed = true; m->id; }))); CHECK(str_eq(fetch_marked(other, MARK_C), "")); } // one that none of ours was: it is not guessed
    // The same where no mark is: a version that an earlier program saved, and the letter that says a name from before it. There it is one of the same name and size, and still nobody
    // knows; and where that version is gone as well there is nothing
    for (int there = 1; there >= 0; there--) {
        snprintf(was, sizeof was, "f%d", LOCKED(({ SMail *m = new_mail("Old version", "older@x.ge"); m->dead = m->filed = m->bare = true; m->id; })));
        const int lies = LOCKED(({ SMail *m = new_mail("New version", "newer@x.ge"); m->draft = m->filed = m->bare = true; m->dead = !there; m->id; }));
        CHECK(str_eq(fetch_marked(was, MARK_C), ""));
        snprintf(was, sizeof was, "f%d", lies);
        CHECK(str_eq(fetch_marked(was, MARK_C), there ? "paper" : "")); // by the very id of that version it is had
        LOCKED((S.mail[lies - 1].dead = true, S.mail[lies - 1].changed = ++S.state));
    }
    // Encrypt is switched on: the open draft goes, but not before the bytes of all its files are here, whole, and each is itself
    enum { PLAIN, FAILS, SHORT, GONE_NOW, SECOND, CHAINED, LEFT_OUT, NOT_KNOWN, NO_LIST, NOWHERE, WAYS };
    for (int way = 0; way < WAYS; way++) {
        char now[20], word[300], mark[30], blob[30], kept[100], name[80];
        const char *of = way == SECOND ? MARK_B : way == NO_LIST || way == NOWHERE ? MARK_C : MARK_A;
        snprintf(mark, sizeof mark, "0123456789abcdef3200%04x", way);
        const int lies = way == CHAINED ? NEWEST("Refused") : LOCKED(({ char mid[80]; snprintf(mid, sizeof mid, "%s.8.0badcafe@x.ge", mark); SMail *m = new_mail("Open words", mid); m->draft = m->filed = true; m->twins = way == SECOND || way == NOT_KNOWN; m->bare = way == NOT_KNOWN; m->id; }));
        snprintf(now, sizeof now, "e%d", lies);
        if (way == CHAINED) snprintf(blob, sizeof blob, "%s", first); else if (way == NOT_KNOWN || way == NO_LIST || way == NOWHERE) snprintf(blob, sizeof blob, "f999%d", way); else snprintf(blob, sizeof blob, "%c%d", way == SECOND ? 'g' : 'f', lies);
        LOCKED((S.file_fails = way == FAILS ? 3 : 0, S.file_short = way == SHORT ? 2 : 0, S.file_gone = way == GONE_NOW ? 2 : 0, S.no_list = way == NO_LIST ? 3 : 0));
        LOCKED((S.leaves_out = lies, S.out_times = way == LEFT_OUT ? 3 : 0)); // the server says neither that the draft is there nor that it is not: then it is not "gone"
        engine_back_name("0123456789abcdef", of, name);
        Op *o = op_new(OP_WITHDRAW, id);
        o->temp = ++temp; o->name = xstrdup(way == CHAINED ? CHAIN : mark);
        op_word(o, &o->jids, &o->n, now); o->whose = o->n;
        snprintf(word, sizeof word, "%s\t5\t%s\t\t0\t\ta.txt", name, blob);
        op_word(o, &o->remove, &o->n_remove, "+0123456789abcdef 3");
        op_word(o, &o->remove, &o->n_remove, word);
        engine_letter_kept("0123456789abcdef", 3);
        snprintf(kept, sizeof kept, "#kept/%s", name);
        CHECK(!engine_back_comes(kept));
        engine_push(o);
        CHECK(engine_back_comes(kept) && !engine_back_comes("#kept/back/0123456789abcdee/x")); // whoever wants the file meanwhile is not told that it is gone
        const bool comes = way < NOT_KNOWN;
        bool early = false, dead = false;
        for (int i = 0; i < (way == NOT_KNOWN ? 150 : 900) && !dead; i++) { engine_sync(); wait_ms(20); dead = LOCKED(S.mail[lies - 1].dead); early |= dead && comes && !jmap_kept_has(name); early |= dead && LOCKED(S.no_list + S.out_times) > 0; }
        CHECK((dead == (way != NOT_KNOWN) && !early && !LOCKED(S.file_fails + S.file_short + S.file_gone + S.no_list) && jmap_kept_has(name) == comes) || (printf("    way %d: gone %d, too early %d, here %d, still to fail %d %d %d %d\n", way, dead, early, jmap_kept_has(name), LOCKED(S.file_fails), LOCKED(S.file_short), LOCKED(S.file_gone), LOCKED(S.no_list)), false));
        snprintf(kept, sizeof kept, "#kept/%s", name);
        CHECK(engine_back_there(kept) == comes && str_eq(fetch_marked(kept, of), !comes ? "" : way == SECOND ? "straw" : "paper"));
        if (comes) CHECK(str_eq(fetch_marked(blob, of), way == SECOND ? "straw" : "paper")); // a copy of the letter that is older than the order says only that name
        jmap_kept_del(name);
        if (way == NOT_KNOWN) LOCKED((S.mail[lies - 1].dead = true, S.mail[lies - 1].changed = ++S.state)); // the person has done it
        WAIT(settled(), 60);
        CHECK(!engine_back_comes(kept));
    }
    snprintf(was, sizeof was, "f%d", LOCKED(({ SMail *m = new_mail("Old version", "older@x.ge"); m->dead = m->filed = true; m->id; }))); // for what follows: one that is gone, and never was here
    #undef FETCH
    #undef NEWEST
    LOCKED(S.slow_down = 0);
    again();
    WAIT(settled(), 20);
    file.n = 0; // for whoever counts after this
    LOCKED(({ SMail *m = new_mail("Refused", "last@x.ge"); m->draft = true; 0; })); // as it was
    // It is nowhere any more: the words are saved, and the letter says which file is missing
    pthread_mutex_lock(&S.mu);
    for (int i = 0; i < S.n; i++) if (str_eq(S.mail[i].subject, "Refused") && !S.mail[i].dead) S.mail[i].dead = true, S.mail[i].changed = ++S.state;
    pthread_mutex_unlock(&S.mu);
    refusal.n = refusal.lacks = 0; // one that the server said nothing of was told as refused
    push_named(++temp, NAME, was, "<p>and further still</p>");
    WAIT(M.made_temp == temp && refusal.lacks == 1, 10);
    CHECK((!refusal.n && strstr(refusal.why, "a.txt") && LOCKED(on_server("Refused")) == 1) || (printf("    nowhere any more: refused %d, %d there: %s\n", refusal.n, LOCKED(on_server("Refused")), refusal.why), false));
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
static const char *post_as; static int post_rev; // the name of the next letter: an answer to an invitation has one that two of them share
static void post(int temp, const char *subject, const char *to, const char *cc, bool file_too) {
    Draft *d = xcalloc(1, sizeof *d);
    d->id = temp; d->account = id;
    d->subject = xstrdup(subject); d->text = xstrdup("x"); d->plain = true;
    if (post_as) snprintf(d->letter, sizeof d->letter, "%s", post_as), d->rev = ++post_rev;
    vec_push(&d->to, ((Addr){NULL, xstrdup(to)}));
    if (cc) vec_push(&d->cc, ((Addr){NULL, xstrdup(cc)}));
    if (file_too) { OutFile f = {.name = xstrdup("a.txt"), .type = xstrdup("text/plain"), .size = 5, .mark = xstrdup(MARK_A)}; buf_str(&f.data, "paper"); vec_push(&d->files, f); }
    Op *o = op_new(OP_SEND, id);
    o->draft = d; o->temp = temp;
    engine_push(o);
}
// A program of its own with the same files, before the same server: SIGKILL ends it, and it has no moment to put anything in order
static pid_t apart_is;
static bool apart(void) { // true: in that one
    engine_stop(); model_clear(); loop_step(0); fflush(stdout);
    atomic_store(&all_see->ready, false);
    pthread_mutex_lock(&S.mu);
    free(S.last), S.last = NULL; // that one puts its own there
    s_first = S;
    apart_is = fork();
    if (apart_is) pthread_mutex_unlock(&S.mu); // that one has it still, and would let it go as well
    if (!apart_is) prctl(PR_SET_PDEATHSIG, SIGKILL), engine_start(); // it does not outlive the test
    return !apart_is;
}
static void lives_there(void) { for (;;) loop_step(.01); }
static void killed_there(void) {
    pthread_mutex_lock(&S.mu); // not while it has it
    kill(apart_is, SIGKILL);
    waitpid(apart_is, NULL, 0);
    S.last = NULL, S.finished = s_first.finished; // what it has put there lay in its own memory. The server has forgotten what was uploaded
    for (int i = s_first.n_blob; i < S.n_blob; i++) S.blob[i].p = NULL, S.blob[i].n = 0;
    S.n_blob = s_first.n_blob;
    pthread_mutex_unlock(&S.mu);
    atomic_store(&full_after, 0), atomic_store(&no_space, false);
    M.sent_ok = M.sent_bad = in_doubt = M.failed = 0, *M.why = 0;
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
        snprintf(msg, sizeof msg, "From: me@x.ge\r\nTo: you@x.ge\r\n%sSubject: Sealed\r\nMessage-ID: <several@x.ge>\r\nContent-Type: multipart/encrypted; protocol=\"application/pgp-encrypted\"\r\n\r\nwEwDAAA%d\r\nletter-mark-%d.\r\n", i ? "" : "Bcc: hid@x.ge, den@x.ge\r\n", i, S.several_mark);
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
// Yes, and then no, and the server puts the first one off: the second does not overtake it, and a letter to somebody else does not wait for either (1208)
static void answers_in_order(void) {
    extern atomic_int jmap_pause;
    WAIT(settled(), 20);
    const int was = atomic_exchange(&jmap_pause, 6);
    LOCKED(S.subs_fail = true);
    M.sent_ok = M.sent_bad = in_doubt = 0;
    post_as = "i00000000000001";
    post(9601, "Yes-in-order", "order@x.ge", NULL, false);
    wait_ms(2500); // the server does not say what became of it, and so it waits, while all else goes on
    LOCKED(S.subs_fail = false);
    const bool waits = !M.sent_ok && !given("order@x.ge ");
    post(9602, "No-in-order", "order@x.ge", NULL, false);
    post_as = NULL;
    WAIT(given("order@x.ge No-in-order"), 60);
    wait_ms(50);
    const bool first = in_doubt || given("order@x.ge Yes-in-order"); // it has come, or nobody will ever know, and that is said: then the other
    CHECK(first || (printf("    the no has gone out before the yes\n"), false));
    CHECK(waits); // else it was no test
    WAIT(M.sent_ok + M.sent_bad + in_doubt >= 2, 60);
    WAIT(settled(), 20);
    atomic_store(&jmap_pause, was);
}
static void send_several(int temp, int before, bool none_there) { LOCKED(S.several_mark += !before); char *s = several(none_there); push_secret(OP_SEND, temp, before, true, s); free(s); }
static void ended_anywhere(void) {
    extern atomic_int jmap_settle;
    WAIT(settled(), 20);
    jmap_settle = 1;
    int temp = 1200, k = 0, sudden = 0, asked = 0;
    for (bool through = false; !through && k < 200; k++) {
        WAIT(settled(), 20);
        clear_several();
        writes_are(k + 1); // first: set while the letter is on its way, all of it could have been written before that, and the end never comes (1222)
        send_several(++temp, 0, false);
        TILL(dead() || M.sent_ok + M.sent_bad);
        through = !dead();
        bool told = M.sent_ok; // its last words were heard, and the outbox knows
        if (!through) { sudden++; run_is_over(); }
        writes_are(-1);
        if (!through) { engine_start(); engine_sync(); }
        WAIT(settled(), 30);
        wait_ms(50);
        int g[] = {given("you@x.ge "), given("cc@x.ge "), given("hid@x.ge "), given("den@x.ge ")}, most = 0, least = 9;
        for (int i = 0; i < 4; i++) most = MAX(most, g[i]), least = MIN(least, g[i]);
        // "Sent" may be said twice, when the end came before the order was deleted: the outbox does not know the letter then
        bool nothing = !most && (M.sent_bad == 1 || (!order_there && !M.sent_ok)) && !lies(false) && !in_doubt; // killed before all of it was on the disk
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
    CHECK(sudden > 5 || (printf("    ended after only %d writes\n", sudden), false)); // on a quick or a busy machine several go in one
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
        writes_are(k + 1); // first: set while the letter is on its way, all of it could have been written before that, and the end never comes (1222)
        send_several(++temp, 0, false);
        TILL(dead() || M.sent_ok + M.sent_bad);
        through = !dead();
        bool told = M.sent_ok;
        run_is_over();
        writes_are(-1);
        snprintf(cmd, sizeof cmd, "rm -f '%s'/*", out);
        CHECK(system(cmd) == 0);
        engine_start(); engine_sync();
        WAIT(settled(), 30);
        wait_ms(50);
        int you = given("you@x.ge "), cc = given("cc@x.ge "), hid = given("hid@x.ge "), den = given("den@x.ge ");
        bool said = told || in_doubt || M.sent_bad || strstr(M.why, "Not everybody in Bcc");
        lost += you && !den;
        CHECK((!LOCKED(S.astray) && you == cc && you <= 1 && hid <= 1 && den <= 1 && !lies(true) && lies(false) <= 1 && (!without(temp) || said || (!order_there && !you && !cc && !hid && !den))) ||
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
        writes_are(-1);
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
    writes_are(0);
    engine_stop(); model_clear(); loop_step(0);
    writes_are(-1);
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
        const double t = calm_s();
        engine_push(o);
        const double took = calm_s() - t;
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
        CHECK(!jmap_kept_has(key));
        jmap_late_through(); // a thread deletes it: through with what was given to it
        CHECK(!jmap_kept_has(key) && (whole_ones(name) == had || (printf("    %d files are left, there were %d\n", whole_ones(name), had), false)));
    }
    buf_free(&coded);
}
// The sealed copies of one letter: an older one stays while a file names it, and one that nobody names goes with the next sending; all of them go when the letter is over,
// and what an end has left goes after 60 days, unless somebody has asked for it since (573)
static void copies_of_a_letter(void) {
    static const char LETTER[] = "0123456789abc573";
    extern double jmap_notes_wait;
    const double was = jmap_notes_wait;
    WAIT(settled() && mail_kept(), 20);
    Draft d = {.account = id};
    snprintf(d.letter, sizeof d.letter, "%s", LETTER);
    OutFile f = {.name = xstrdup("a.txt"), .kept = NULL};
    vec_push(&d.files, f);
    char name[90], key[80];
    #define PUT(rev, file) (kept_back_name(LETTER, rev, file, key), snprintf(name, sizeof name, "#kept/%s", key), CHECK(engine_back_put(name, "paper", 5) && engine_back_has(LETTER, rev, file)))
    #define NAME(rev, file) (kept_back_name(LETTER, rev, file, key), snprintf(name, sizeof name, "#kept/%s", key), free(d.files.v[0].kept), d.files.v[0].kept = xstrdup(name))
    d.rev = 2; engine_back_list(&d, true); PUT(2, 0);
    for (int rev = 4; rev < 40; rev += 2) { // on a full disk none of these is written, and each time the file names the first one
        NAME(2, 0); d.rev = rev; engine_back_list(&d, true);
        CHECK(engine_back_has(LETTER, 2, 0));
    }
    char *all = engine_load_blob("op-back/0123456789abc573");
    CHECK(all && strlen(all) < 40 && strstr(all, " 2/0") && strstr(all, " 38/0")); // they do not pile up
    free(all);
    PUT(38, 0); NAME(38, 0); d.rev = 40; engine_back_list(&d, true); PUT(40, 0);
    CHECK(!engine_back_has(LETTER, 2, 0) && engine_back_has(LETTER, 38, 0)); // the newer one is there, and named
    // A name that says the bytes is given to no others, and what is read is compared with it
    const char *pair[] = {"069059", "133406"};
    char by[2][90], sha[44];
    for (int i = 0; i < 2; i++) kept_sha(pair[i], 6, sha), snprintf(by[i], sizeof *by, "#kept/back/%s/0/s%s", LETTER, sha);
    CHECK(!engine_back_put(by[0], pair[1], 6) && !engine_back_there(by[0]));
    for (int i = 0; i < 2; i++) {
        Buf got = {0};
        CHECK(engine_back_put(by[i], pair[i], 6) && engine_back_there(by[i]) && jmap_kept_get(by[i] + 6, &got) && got.n == 6 && !memcmp(got.p, pair[i], 6));
        buf_free(&got);
    }
    NAME(38, 0); free(d.files.v[0].blob), d.files.v[0].blob = xstrdup(by[0]); engine_back_list(&d, false); // the list knows it: it goes with the letter
    { Buf got = {0}; CHECK(jmap_kept_put(by[1] + 6, pair[0], 6) && !jmap_kept_get(by[1] + 6, &got) && !got.n); buf_free(&got); jmap_kept_del(by[1] + 6); }
    all = engine_load_blob("op-back/0123456789abc573");
    CHECK(all && strstr(all, by[0] + 28));
    free(all), free(d.files.v[0].blob), d.files.v[0].blob = NULL;
    free(d.files.v[0].kept), d.files.v[0].kept = NULL;
    NAME(0, 77); engine_back_list(&d, false); PUT(0, 77); // a large one that was laid aside: nothing goes for that
    CHECK(engine_back_has(LETTER, 38, 0) && engine_back_has(LETTER, 40, 0));
    again(); WAIT(settled(), 20);
    CHECK(engine_back_has(LETTER, 0, 77) && engine_back_has(LETTER, 38, 0) && engine_back_has(LETTER, 40, 0)); // no start clears them up
    engine_back_gone(LETTER, 40, 1);
    CHECK(!engine_back_has(LETTER, 0, 77) && !engine_back_has(LETTER, 38, 0) && !engine_back_has(LETTER, 40, 0));
    for (int open = 0; open < 2; open++) { // left behind long ago; the letter comes back at this start, or not
        PUT(38, 0);
        engine_save_blob("op-back/0123456789abc573", "1000 38/0 40/0");
        jmap_notes_wait = 2;
        again(); WAIT(settled(), 20);
        NAME(38, 0);
        if (open) engine_back_list(&d, false);
        wait_ms(3000);
        all = engine_load_blob("op-back/0123456789abc573");
        CHECK(engine_back_has(LETTER, 38, 0) == open && !all == !open);
        free(all);
    }
    engine_back_gone(LETTER, 0, 0);
    CHECK(!engine_back_has(LETTER, 38, 0));
    #undef PUT
    #undef NAME
    jmap_notes_wait = was;
    engine_save_blob("op-back/0123456789abc573", NULL);
    draft_free(&d);
}
// Taken back and sent again while the disk was full, and then the program ended: of this sending there is no copy of the file, but the one from the time before has the same bytes and
// is still there. The letter goes with it, and nobody is told that the file is no longer there (792)
static void older_copy(void) {
    static const char LETTER[] = "0123456789abc792";
    for (int there = 0; there < 3; there++) {
        WAIT(settled(), 20);
        char key[80], subject[40], what[60];
        snprintf(subject, sizeof subject, "Older copy %d", there), snprintf(what, sizeof what, "you@x.ge %s;", subject);
        kept_back_name(LETTER, 1, 0, key);
        if (there == 2) snprintf(key, sizeof key, "back/%s/0/1164077663", LETTER); // a number, as names were once: another file has the same
        CHECK(jmap_kept_put(key, there == 2 ? "other" : "paper", 5) && jmap_kept_has(key));
        if (!there) jmap_kept_del(key);
        Draft *d = xcalloc(1, sizeof *d);
        const int temp = 7920 + there;
        d->id = temp, d->account = id, d->rev = 2, d->plain = true, d->subject = xstrdup(subject), d->text = xstrdup("x");
        snprintf(d->letter, sizeof d->letter, "%s", LETTER);
        vec_push(&d->to, ((Addr){NULL, xstrdup("you@x.ge")}));
        Buf kept = {0};
        buf_fmt(&kept, "#kept/%s", key);
        vec_push(&d->files, ((OutFile){.name = xstrdup("a.txt"), .type = xstrdup("text/plain"), .size = 5, .kept = kept.p, .sum = draft_sum(&(OutFile){.data = {.p = (char *)"paper", .n = 5}})}));
        Op *o = op_new(OP_SEND, id);
        o->draft = d, o->temp = temp;
        M.last_sent = 0;
        const int ups = LOCKED(S.uploads);
        engine_push(o);
        WAIT(M.last_sent == temp && settled(), 20);
        if (there == 1) CHECK((given(what) == 1 && LOCKED(S.uploads) == ups + 1) || (printf("    %s\n", M.why), false));
        else CHECK(!given(what) && strstr(M.why, "no longer there")); // that is so
        jmap_kept_del(key);
    }
}
// A file is emptied before the thread that copies it has read it: that is no copy, and the letter does not count as kept. One that was empty from the beginning needs none
static void emptied(void) {
    char path[300];
    snprintf(path, sizeof path, "%s/emptied", getenv("HOME"));
    for (int empty = 0; empty < 2; empty++) {
        WAIT(settled(), 20);
        S.slow_file = 4000; // the worker is busy with the letter before this one
        Draft *first = xcalloc(1, sizeof *first);
        first->id = 7942 + empty, first->account = id, first->plain = true, first->subject = xstrdup("Before it"), first->text = xstrdup("x");
        vec_push(&first->to, ((Addr){NULL, xstrdup("you@x.ge")}));
        OutFile large = {.name = xstrdup("b.txt"), .type = xstrdup("text/plain"), .size = 5};
        buf_str(&large.data, "paper");
        vec_push(&first->files, large);
        Op *ahead = op_new(OP_SEND, id);
        ahead->draft = first, ahead->temp = first->id;
        engine_push(ahead);
        wait_ms(300);
        CHECK(write_file(path, "paper", empty ? 0 : 5, 0600));
        const int temp = 7940 + empty;
        Draft *d = xcalloc(1, sizeof *d);
        d->id = temp, d->account = id, d->plain = true, d->subject = xstrdup("Emptied"), d->text = xstrdup("x");
        vec_push(&d->to, ((Addr){NULL, xstrdup("you@x.ge")}));
        vec_push(&d->files, ((OutFile){.name = xstrdup("a.txt"), .type = xstrdup("text/plain"), .size = empty ? 0 : 5, .path = xstrdup(path), .stamp = draft_stamp(path)}));
        CHECK(!truncate(path, 0));
        Op *o = op_new(OP_SEND, id);
        o->draft = d, o->temp = temp;
        M.sent_ok = M.sent_bad = 0;
        engine_push(o);
        bool kept = false;
        for (double end = now_s() + 2; now_s() < end; wait_ms(20)) kept |= mail_sent_kept(temp) && !M.sent_bad; // once it is refused he has read why
        CHECK(kept == empty || (printf("    emptied %d: kept %d\n", empty, kept), false));
        S.slow_file = 0;
        WAIT(M.sent_ok + M.sent_bad == 2, 30);
        CHECK(empty || (M.sent_bad == 1 && strstr(M.why, "no longer there")));
        unlink(path);
    }
}
// A photo that was made of a file, and the person has deleted that since: the server has the photo, and nothing here could make it once more. It is not waited for, as if it could, before the letter is called kept
static void photo_gone(void) {
    extern atomic_int jmap_pause;
    const int pause = atomic_exchange(&jmap_pause, 0);
    for (int was = 0; was < 2; was++) {
        WAIT(settled(), 20);
        char blob[20];
        snprintf(blob, sizeof blob, "f%d", LOCKED(({ SMail *m = new_mail("Old version", "older@x.ge"); m->filed = true; m->id; })));
        LOCKED(S.down = 1000000);
        Draft *d = xcalloc(1, sizeof *d);
        d->id = 5990 + was; d->account = id;
        d->subject = xstrdup("Gone here"); d->text = xstrdup("x"); d->plain = true;
        vec_push(&d->to, ((Addr){NULL, xstrdup("you@x.ge")}));
        OutFile f = {.name = xstrdup("sea.jpg"), .type = xstrdup("image/jpeg"), .size = 5, .blob = xstrdup(blob), .blob_in = id, .sum = 77, .spot = was ? SPOT_TAKEN : SPOT_NONE};
        *(was ? &f.was : &f.path) = xstrdup("/nowhere/sea.jpg");
        vec_push(&d->files, f);
        Op *o = op_new(OP_SEND, id);
        o->draft = d; o->temp = 5990 + was;
        engine_push(o);
        bool kept = false;
        for (double end = now_s() + 20; now_s() < end && !(kept = mail_sent_kept(5990 + was));) wait_ms(10);
        CHECK(kept || (printf("    was %d\n", was), false));
        o = op_new(OP_UNSEND, id); o->temp = 5990 + was; engine_push(o);
        LOCKED(S.down = 0);
        WAIT(settled(), 40);
    }
    atomic_store(&jmap_pause, pause);
}
// A worker has put a record there, and is busy with the server before he writes it: the letter that was sent meanwhile counts as saved all the same
static void record_of_another(void) {
    WAIT(settled(), 20);
    S.slow_file = 5000;
    for (int i = 0; i < 2; i++) {
        Draft *d = xcalloc(1, sizeof *d);
        d->id = 7950 + i, d->account = id, d->plain = true, d->subject = xstrdup("Beside it"), d->text = xstrdup("x");
        vec_push(&d->to, ((Addr){NULL, xstrdup("you@x.ge")}));
        if (!i) { OutFile f = {.name = xstrdup("b.txt"), .type = xstrdup("text/plain"), .size = 5}; buf_str(&f.data, "paper"); vec_push(&d->files, f); }
        Op *o = op_new(OP_SEND, id);
        o->draft = d, o->temp = d->id;
        engine_push(o);
        wait_ms(300);
    }
    jmap_db_put(jmap_ops_db(), "test-record", "x", 1);
    bool kept = false;
    for (double end = now_s() + 2; now_s() < end && !kept; wait_ms(5)) kept = mail_sent_kept(7951);
    CHECK(kept);
    S.slow_file = 0;
    jmap_db_del(jmap_ops_db(), "test-record");
    WAIT(settled(), 30);
}
// The server has forgotten the upload between the two steps of a finished letter: it goes up once more, and the letter goes, once (571). When that does not help it waits
// and tries again. A server that never knows it does not get it for ever: seven tries of two each, then it is said (588)
static void upload_forgotten(void) {
    extern atomic_int jmap_pause;
    const int pause = atomic_exchange(&jmap_pause, 0);
    for (int way = 0; way < 3; way++) {
        const int k = (int[]){1, 3, 1000}[way];
        WAIT(settled(), 20);
        M.sent_ok = M.sent_bad = 0;
        const int went = LOCKED(S.submissions);
        LOCKED(S.forget_import = k);
        char msg[300];
        snprintf(msg, sizeof msg, "From: me@x.ge\r\nTo: you@x.ge\r\nSubject: Sealed\r\nMessage-ID: <forgot%d@x.ge>\r\nContent-Type: multipart/encrypted; protocol=\"application/pgp-encrypted\"\r\n\r\nwEwDAAAx\r\n", way);
        push_secret(OP_SEND, 3120 + way, 0, true, msg);
        WAIT(M.sent_ok + M.sent_bad, 20);
        CHECK((k < 1000 ? M.sent_ok == 1 && LOCKED(S.submissions) == went + 1 : M.sent_bad == 1 && LOCKED(S.submissions) == went && LOCKED(S.forget_import) == 1000 - 14 && strstr(M.why, "lost what was uploaded")) || (printf("    forgotten %d times: ok %d, bad %d: %s\n", k, M.sent_ok, M.sent_bad, M.why), false));
        LOCKED(S.forget_import = 0);
    }
    jmap_pause = pause;
}
// What an earlier version of the program left to be sent: a file of which it wrote down the place, the size and its name on the server, and no hash. Where the server has that it goes. Where
// the server has forgotten it, the copy of ours goes. Is there none, nobody knows whether what lies there now is what was attached, and nobody has looked at it: then nothing goes, no
// matter how long nobody opens the letter, and it comes back and says so
static void left_by_earlier(void) {
    extern atomic_int jmap_pause;
    const int pause = atomic_exchange(&jmap_pause, 0);
    enum { THERE, OURS, NOWHERE, WAYS };
    char path[300];
    for (int k = 0; k < WAYS * 4; k++) {
        const int way = k / 4, temp = 5960 + k;
        const bool photo = k & 1, later = k & 2;
        char subject[30], what[60], was[20], json[1200], letter[20];
        WAIT(settled(), 20);
        snprintf(path, sizeof path, "%s/%s", dir_data(), photo ? "sea.jpg" : "paper.pdf");
        Buf b = {0};
        if (photo) CHECK(read_file("tests/data/photo/little.jpg", &b)); else buf_str(&b, "%PDF-1.4 paper");
        CHECK(write_file(path, b.p, b.n, 0600));
        snprintf(subject, sizeof subject, "From before %d", k); snprintf(what, sizeof what, "you@x.ge %s;", subject); snprintf(letter, sizeof letter, "0123456789ab%04d", k);
        snprintf(was, sizeof was, "f%d", LOCKED(({ SMail *m = new_mail("Old version", "older@x.ge"); m->dead = m->filed = true; m->id; })));
        if (way == THERE) strcpy(was, photo ? "up2" : "up1");
        LOCKED(up_size[photo] = way == THERE ? b.n : 0);
        char kept[80] = "", at[120] = "";
        if (way == OURS) snprintf(kept, sizeof kept, "back/%s/1/0", letter), snprintf(at, sizeof at, ",\"kept\":\"#kept/%s\"", kept), CHECK(jmap_kept_put(kept, b.p, b.n));
        snprintf(json, sizeof json, "{\"account\":%d,\"mark\":\"0123456789abcdef0123%04d\",\"letter\":\"%s\",\"rev\":1,\"to\":[{\"email\":\"you@x.ge\"}],\"cc\":[],\"bcc\":[],\"replyTo\":[],\"subject\":\"%s\",\"text\":\"x\","
            "\"plain\":true,\"receipt\":false,\"sign\":false,\"encrypt\":false,\"asAttachment\":false,\"priority\":0,\"sendAt\":%lld,\"remindAt\":0,\"files\":[{\"name\":\"%s\",\"type\":\"%s\",\"path\":\"%s\",\"blob\":\"%s\"%s,\"blobIn\":%d,\"size\":%zu}]}",
            id, k, letter, subject, later ? (long long)time(NULL) + 3 : 0, photo ? "sea.jpg" : "paper.pdf", photo ? "image/jpeg" : "application/pdf", path, was, at, id, b.n);
        Arena arena = {0};
        Draft *d = xcalloc(1, sizeof *d);
        draft_take(json_parse(&arena, json, strlen(json)), d);
        arena_free(&arena);
        CHECK(d->files.n == 1 && str_eq(d->files.v[0].path, path) && !d->files.v[0].sum && !d->files.v[0].stamp);
        d->id = temp;
        M.sent_ok = M.sent_bad = 0, *M.why = 0;
        LOCKED(S.files_go = true);
        Op *o = op_new(OP_SEND, id);
        o->draft = d; o->temp = temp;
        engine_push(o);
        WAIT(M.sent_ok + M.sent_bad, 40);
        const size_t up = LOCKED(up_size[photo]);
        CHECK((way == NOWHERE ? M.sent_bad == 1 && !M.sent_ok && !given(what) && !up && strstr(M.why, "Attach it again") : M.sent_ok == 1 && !M.sent_bad && given(what) == 1 && up == b.n) ||
              (printf("    way %d, photo %d, later %d: ok %d, bad %d, %zu bytes up: %s\n", way, photo, later, M.sent_ok, M.sent_bad, up, M.why), false));
        buf_free(&b); unlink(path);
    }
    LOCKED(S.files_go = false);
    atomic_store(&jmap_pause, pause);
}
// The same for the files of a letter in the clear, and of a draft: as long as this computer has the bytes, in memory or where the file was taken from, nobody is told that
// the file is gone, and nothing goes without it (588)
static void files_forgotten(void) {
    extern atomic_int jmap_pause;
    const int pause = atomic_exchange(&jmap_pause, 0);
    char path[300];
    snprintf(path, sizeof path, "%s/file-588", dir_data()); // never the person's home
    CHECK(write_file(path, "paper", 5, 0600));
    LOCKED(S.files_go = true);
    for (int k = 0; k < 6; k++) { // in memory, on the disk; lost twice, three times, always
        const int times = (int[]){2, 3, 1000}[k / 2], temp = 5880 + k;
        char subject[30], what[60], was[20];
        WAIT(settled(), 20);
        snprintf(subject, sizeof subject, "Lost there %d", k); snprintf(what, sizeof what, "you@x.ge %s;", subject);
        snprintf(was, sizeof was, "f%d", LOCKED(({ SMail *m = new_mail("Old version", "older@x.ge"); m->dead = m->filed = true; m->id; })));
        M.sent_ok = M.sent_bad = 0;
        const int ups = LOCKED(S.uploads);
        LOCKED(S.loses = times);
        if (k % 2) {
            Draft *d = xcalloc(1, sizeof *d);
            d->id = temp; d->account = id;
            d->subject = xstrdup(subject); d->text = xstrdup("x"); d->plain = true;
            vec_push(&d->to, ((Addr){NULL, xstrdup("you@x.ge")}));
            vec_push(&d->files, ((OutFile){.name = xstrdup("a.txt"), .type = xstrdup("text/plain"), .size = 5, .blob = xstrdup(was), .mark = xstrdup(MARK_A), .path = xstrdup(path), .sum = draft_sum(&(OutFile){.data = {.p = (char *)"paper", .n = 5}})}));
            Op *o = op_new(OP_SEND, id);
            o->draft = d; o->temp = temp;
            engine_push(o);
        } else post(temp, subject, "you@x.ge", NULL, true);
        WAIT(M.sent_ok + M.sent_bad, 30);
        const int up = LOCKED(S.uploads) - ups;
        CHECK((times < 1000 ? M.sent_ok == 1 && !M.sent_bad && given(what) == 1 && up <= times + 1 : M.sent_bad == 1 && !given(what) && up >= 7 && up <= 9 && strstr(M.why, "lost what was uploaded")) || (printf("    file %d: ok %d, bad %d, %d times up: %s\n", k, M.sent_ok, M.sent_bad, up, M.why), false));
        LOCKED(S.loses = 0);
    }
    unlink(path);
    // While it waits the account says why, in words of its own: this server never asked for a pause. Over a new start too
    WAIT(settled(), 20);
    jmap_pause = 3;
    M.sent_ok = M.sent_bad = 0;
    LOCKED(S.loses = 2);
    post(5888, "Waits for its file", "you@x.ge", NULL, true);
    #define SAID(x) (account_get(id)->error && strstr(account_get(id)->error, x))
    WAIT(SAID("lost a letter before sending it"), 10);
    again();
    WAIT(SAID("lost a letter before sending it"), 5);
    CHECK(!M.sent_ok && !M.sent_bad && !SAID("takes no more letters"));
    WAIT(M.sent_ok == 1 && settled() && !account_get(id)->error, 20);
    CHECK(given("you@x.ge Waits for its file;") == 1);
    jmap_pause = 0;
    // A draft: it is saved with its file in the end. Told is only that it waits, never that the file is gone
    for (int times = 2; times < 6; times += 3) {
        WAIT(settled(), 20);
        refusal.n = refusal.lacks = 0;
        LOCKED(S.loses = times);
        push_draft(5890 + times, 0, NULL, "<p>with paper</p>");
        for (int i = 0; i < 300 && !settled(); i++) engine_sync(), wait_ms(100);
        CHECK((!refusal.lacks && !LOCKED(S.loses) && LOCKED(({ bool with = false; for (int i = 0; i < S.n; i++) with |= !S.mail[i].dead && S.mail[i].filed && str_eq(S.mail[i].subject, "Kept draft"); with; }))) || (printf("    draft, lost %d times: lacks %d, refused %d: %s\n", times, refusal.lacks, refusal.n, refusal.why), false));
        pthread_mutex_lock(&S.mu);
        for (int i = 0; i < S.n; i++) if (str_eq(S.mail[i].subject, "Kept draft") && !S.mail[i].dead) S.mail[i].dead = true, S.mail[i].changed = ++S.state;
        pthread_mutex_unlock(&S.mu);
    }
    LOCKED(S.files_go = false);
    jmap_pause = pause;
}
static void small_ends(void) {
    only_in_memory();
    copies_of_a_letter(); older_copy(); emptied(); record_of_another();
    photo_gone();
    upload_forgotten(); files_forgotten(); left_by_earlier();
    WAIT(settled(), 20);
    char name[64];
    const int had = whole_ones(name);
    atomic_store(&no_answer, true);
    push_draft(3100, 0, NULL, "<p>slow</p>");
    WAIT(atomic_load(&creating), 20);
    M.sent_ok = 0;
    push_secret(OP_SEND, 3101, 0, true, "From: me@x.ge\r\nTo: you@x.ge\r\nSubject: Sealed\r\nMessage-ID: <soon@x.ge>\r\nContent-Type: multipart/encrypted; protocol=\"application/pgp-encrypted\"\r\n\r\nwEwDAAAx\r\n");
    WAIT(whole_ones(name) == had + 3, 10); // the file of the draft, this one, and its own
    CHECK(whole_ones(name) == had + 3 && !M.sent_ok);
    atomic_store(&no_answer, false);
    WAIT(M.sent_ok == 1 && settled(), 30);
    CHECK(whole_ones(name) == had); // and nothing is left of it
    // Again, and the program is killed meanwhile: it goes at the next start
    LOCKED(S.down = 1000000);
    push_secret(OP_SEND, 3102, 0, true, "From: me@x.ge\r\nTo: you@x.ge\r\nSubject: Sealed\r\nMessage-ID: <sooner@x.ge>\r\nContent-Type: multipart/encrypted; protocol=\"application/pgp-encrypted\"\r\n\r\nwEwDAAAx\r\n");
    wait_ms(200);
    writes_are(0);
    engine_stop(); model_clear(); loop_step(0);
    writes_are(-1);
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
    WAIT(ALL_READ, 10);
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
        atomic_store(&no_answer, true);
        post(++temp, subject, "you@x.ge", NULL, false);
        WAIT(atomic_load(&creating), 20);
        CHECK(engine_take_back(id, temp) == TAKEN);
        Op *o = op_new(OP_UNSEND, id);
        o->temp = temp;
        engine_push(o);
        writes_are(k);
        atomic_store(&no_answer, false);
        TILL(dead() || settled());
        through = !dead();
        if (!through) { engine_stop(); model_clear(); loop_step(0); }
        writes_are(-1);
        made += LOCKED(letter_there(subject) != NULL);
        if (!through) { engine_start(); engine_sync(); }
        WAIT(settled(), 30);
        for (double end = now_s() + 12; now_s() < end && LOCKED(on_server(subject));) loop_step(.01);
        CHECK((!given(what) && !LOCKED(on_server(subject))) || (printf("    ended after write %d: %d went, %d there\n", k, given(what), LOCKED(on_server(subject))), false));
    }
    CHECK((k > 2 && k < 30 && made > 1) || (printf("    %d ways, %d made\n", k, made), false));
    jmap_settle = settle;
}
// A letter has come to an end, whichever, and the power goes a moment later. What is not synced yet may be there or not, each record for itself, a later one without an
// earlier one: whatever is left, one that did not go still waits, or the outbox has it as failed or taken back. Without order, news and reason it would count as sent.
// One that went is never called failed, and does not go again (578)
static int cut_after; // so many writes after the news
static void cut_soon(void) { writes_are(cut_after); }
static void any_record_lost(void) {
    enum { REFUSED, FILED, DOUBT, PART_IN_DOUBT, BACK, GONE, GONE_IN_PARTS, NO_ROOM, NO_SENDING, WAYS }; // the last two: at the next start the server would take it
    static const char *const WAY[] = {"refused", "filed", "doubt", "part in doubt", "taken back", "gone", "gone in parts", "no room", "no sending"};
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
        WAIT(({ char *there = engine_load_blob("outbox"); const bool open = there != NULL; free(there); open; }), 10); // before the file is open there is no outbox in which Undo could be pressed, and what is saved gives way to what the file has
        char subject[40], what[60];
        snprintf(subject, sizeof subject, "Record %d %d", way, mask);
        snprintf(what, sizeof what, "you@x.ge %s;", subject);
        if (way == REFUSED || way == FILED) push_secret(way == FILED ? OP_FILED : OP_SEND, temp, 0, true, NULL); // it cannot go: there is no finished message
        else if (way == PART_IN_DOUBT || way == GONE_IN_PARTS) send_several(temp, 0, false);
        else post(temp, subject, "you@x.ge", NULL, false);
        if (way == PART_IN_DOUBT) LOCKED((S.sendings = 0, S.no_record_at = 2));
        if (way == DOUBT) LOCKED(S.lose_answer = S.no_record = true);
        LOCKED((S.no_sending = way == NO_SENDING, S.no_draft = way == NO_ROOM ? "{\"type\":\"overQuota\",\"description\":\"Your mailbox is full.\"}" : NULL));
        wait_ms(20);
        CHECK(mail_to_disk());
        snprintf(log, sizeof log, "%s/local.log", dir_data());
        const long from = atomic_load(&log_end);
        M.sent_ok = M.sent_bad = 0;
        at_news = cut_after < 3 ? cut_soon : NULL;
        if (way == BACK) { // as mail_unsend: first the outbox, then the order
            CHECK(engine_take_back(id, temp) == TAKEN);
            if (cut_after < 3) writes_are(cut_after + 2); // these two are written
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
        if (way == BACK && cut_after == 3) { CHECK(mail_to_disk()); engine_save_blob("outbox", "gone"); } // the order is on the disk before that word (compose_keep.c, do_job): the composer has it for certain, and nobody but the order knows that it was taken back
        const long sure = MAX(MAX(from, atomic_load(&log_sure)), way == BACK && cut_after == 3 ? atomic_load(&log_synced) : 0); // mail_to_disk() has a sync of its own
        writes_are(0);
        at_news = NULL;
        engine_stop(); model_clear(); loop_step(0);
        Buf f = {0};
        CHECK(read_file(log, &f));
        long at[7];
        n = 0;
        for (long p = sure; p + 28 < (long)f.n && !memcmp(f.p + p, "FRAM", 4) && n < 6;) { u32 len; memcpy(&len, f.p + p + 4, 4); at[n++] = p; at[n] = p += 28 + (long)len + 16; }
        writes_are(-1);
        const int fd = open(log, O_RDWR);
        for (int i = 0; i < n; i++) if (!(mask >> i & 1)) { const size_t len = (size_t)(at[i + 1] - at[i]) - 28; char *none = xcalloc(1, len); CHECK(syscall(SYS_pwrite64, fd, none, len, at[i] + 28) == (ssize_t)len); free(none); } // its head is there: without that the reading ends, and all after it is lost as well
        close(fd);
        buf_free(&f);
        if (getenv("VERBOSE") && !mask) printf("    %s, %d writes later: %d records\n", WAY[way], cut_after, n);
        LOCKED((S.down = 0, S.no_sending = false, S.no_draft = NULL));
        M.sent_ok = M.sent_bad = 0;
        engine_start(); engine_sync();
        WAIT(settled(), 40);
        wait_ms(20);
        char *is = engine_load_blob("outbox");
        const bool went = way == GONE || way == GONE_IN_PARTS, back = way == BACK;
        const int times = way == PART_IN_DOUBT || way == GONE_IN_PARTS ? each(1, 1, 1, 1) : given(what);
        const bool pressed = back && (sure > from || mask & 3); // else both are lost, the word and the order: it goes, as if nobody had pressed Undo
        const bool known = went ? !str_eq(is, "failed") : back && !pressed ? times == 1 : str_eq(is, "failed") || (back && (str_eq(is, "undone") || (cut_after == 3 && str_eq(is, "gone"))));
        CHECK((known && times == (way != REFUSED && way != FILED && way != NO_ROOM && way != NO_SENDING && !pressed)) || (printf("    %s, %d: %d records, of which these stay: %x. The outbox: %s, told %d and %d, went %d\n", WAY[way], cut_after, n, (unsigned)mask, is ? is : "-", M.sent_bad, M.sent_ok, times), false));
        free(is);
    }
    outbox_kept = 0;
    clear_several();
    jmap_settle = settle;
}
// Taken back while the server makes it, and that server does not delete anything for a while: the draft goes all the same, however often it is asked, and the person, who
// has never seen it, is told nothing (586)
static void undone_and_refused(void) {
    WAIT(settled(), 20);
    M.failed = 0;
    atomic_store(&no_answer, true);
    post(5890, "Undone, refused", "you@x.ge", NULL, false);
    WAIT(atomic_load(&creating), 20);
    CHECK(engine_take_back(id, 5890) == TAKEN);
    LOCKED((S.no_deleting = 1000000, S.deny_whole = false));
    Op *o = op_new(OP_UNSEND, id);
    o->temp = 5890;
    engine_push(o);
    atomic_store(&no_answer, false);
    WAIT(LOCKED(letter_there("Undone, refused") != NULL), 20);
    for (int i = 0; i < 250 && !M.failed; i++) engine_sync(), wait_ms(100); // an order would have given up by now
    LOCKED(S.no_deleting = 0);
    const int told = M.failed;
    again(); // the list asks again by itself as well, but ever more seldom
    for (int i = 0; i < 150 && LOCKED(on_server("Undone, refused")); i++) engine_sync(), wait_ms(100);
    CHECK((!LOCKED(on_server("Undone, refused")) && !given("you@x.ge Undone, refused;") && !told) || (printf("    %d there, %d went, %d times told: %s\n", LOCKED(on_server("Undone, refused")), given("you@x.ge Undone, refused;"), told, M.why), false));
    LOCKED(S.deny_whole = false);
    WAIT(settled(), 30);
    // It is made, and six times the server does not send it, for a passing reason: then it comes back, and what was made for it does not stay among the drafts
    M.sent_ok = M.sent_bad = 0;
    LOCKED(S.not_now = 6);
    post(5891, "Not now", "you@x.ge", NULL, false);
    for (int i = 0; i < 900 && !(M.sent_bad + M.sent_ok); i++) engine_sync(), wait_ms(100);
    for (int i = 0; i < 150 && LOCKED(on_server("Not now")); i++) engine_sync(), wait_ms(100);
    CHECK((M.sent_bad == 1 && !M.sent_ok && !given("you@x.ge Not now;") && !LOCKED(on_server("Not now")) && !LOCKED(S.not_now)) || (printf("    not now: ok %d, bad %d, %d there: %s\n", M.sent_ok, M.sent_bad, LOCKED(on_server("Not now")), M.why), false));
    LOCKED(S.not_now = 0);
    WAIT(settled(), 30);
    // The server has refused it for now, and the program is killed while it waits to try again. The next run knows that it has not gone: it goes, once, and is not called doubtful. Taken
    // back first, it does not go, and nobody is told that it may have (1110)
    for (int way = 0; way < 2; way++) {
        const int temp = 5892 + way;
        const char *subject = way ? "Refused, back" : "Refused, again";
        char what[60];
        snprintf(what, sizeof what, "you@x.ge %s;", subject);
        M.sent_ok = M.sent_bad = M.failed = in_doubt = 0;
        LOCKED(S.not_now = 1000);
        post(temp, subject, "you@x.ge", NULL, false);
        WAIT(LOCKED(S.not_now) < 1000, 20);
        wait_ms(200);
        CHECK(!M.sent_bad);
        writes_are(0);
        engine_stop(); model_clear(); loop_step(0);
        writes_are(-1);
        engine_start();
        WAIT(ALL_READ, 10); // before that there is no outbox in which Undo could be pressed
        if (way) {
            CHECK(engine_take_back(id, temp) == TAKEN);
            o = op_new(OP_UNSEND, id);
            o->temp = temp;
            engine_push(o);
            WAIT(settled(), 40);
        }
        LOCKED(S.not_now = 0);
        for (int i = 0; i < (way ? 20 : 400) && !(M.sent_ok + M.sent_bad); i++) engine_sync(), wait_ms(100);
        CHECK((given(what) == !way && M.sent_ok == !way && !M.sent_bad && !in_doubt && !M.failed) || (printf("    way %d: went %d times, ok %d, bad %d, %d in doubt, %d refused: %s\n", way, given(what), M.sent_ok, M.sent_bad, in_doubt, M.failed, M.why), false));
        WAIT(settled(), 30);
        CHECK(!LOCKED(on_server(subject)) || !way);
    }
}
// A letter for later: the server holds it, and the outbox knows it by a number of ours. That the two belong together has to outlast the store of the account, which is only a
// memory of the server: the power goes and its last records are lost, or all of it is. Taken back afterwards, the letter is called off on the server: else it would go at its
// time, though the composer has it. And where nobody knows any more which one it is, that is said (591)
static void held_and_cut(void) {
    enum { CUT, NO_STORE, NO_NOTE, NO_LINE, SENT_NOW, ANSWER_LOST, FORGOTTEN, PASSED, DELETED, WAYS }; // passed: nor does it know this one, and its time has passed when there is a line again. The last: the server does not know it any more, long before its time
    WAIT(settled(), 20);
    const int calls = LOCKED(S.max_calls);
    LOCKED((S.later = true, S.max_calls = 16)); // with a mailbox for them there are three to look for a letter in, and at once: it may be on its way from one to the other. RFC 8620 wants no server below 16
    for (int way = 0; way < WAYS; way++) {
        const int temp = 5895 + way;
        char subject[30], what[60], path[1200], note[60];
        snprintf(subject, sizeof subject, "For later %d", way); snprintf(what, sizeof what, "you@x.ge %s;", subject);
        LOCKED((S.held = 0, S.held_off = false));
        again(); // the store is on the disk by that, and the session is a new one
        WAIT(settled(), 20);
        Draft *d = xcalloc(1, sizeof *d);
        d->id = temp; d->account = id; d->plain = true; d->send_at = time(NULL) + 7200;
        d->subject = xstrdup(subject); d->text = xstrdup("x");
        vec_push(&d->to, ((Addr){NULL, xstrdup("you@x.ge")}));
        Op *o = op_new(OP_SEND, id);
        o->draft = d; o->temp = temp; o->name = xstrdup("later");
        engine_push(o);
        WAIT(held_noted() && settled(), 20);
        wait_ms(100);
        snprintf(note, sizeof note, "op-held/%d/e%d", id, LOCKED(letter_there(subject)->id));
        if (way == NO_NOTE || way == DELETED) engine_save_blob(note, NULL); // as of an earlier version of the program
        if (way == PASSED) {
            char *is = engine_load_blob(note), *at = is ? strstr(is, "\"at\":") : NULL, then[20];
            CHECK(at);
            snprintf(then, sizeof then, "%lld", (long long)time(NULL) - 60);
            if (at) memcpy(at + 5, then, strlen(then)), engine_save_blob(note, is);
            free(is);
        }
        CHECK(mail_to_disk());
        const long sure = atomic_load(&mail_sure);
        writes_are(0);
        engine_stop(); model_clear(); loop_step(0);
        writes_are(-1);
        snprintf(path, sizeof path, "%s/mail-%d.log", dir_data(), id);
        CHECK(way == CUT ? sure > 0 && !truncate(path, sure) : !unlink(path));
        if (way == NO_LINE) LOCKED(S.down = 1000000);
        if (way == FORGOTTEN || way == PASSED) LOCKED(S.sub_gone[S.held - 1] = true);
        if (way == PASSED) LOCKED(S.down = 1000000);
        if (way == NO_NOTE) LOCKED(S.theirs = 250); // it is not among the first ones
        if (way == SENT_NOW) LOCKED(S.held = 0); // its time has come meanwhile
        engine_start(); engine_sync();
        if (way == NO_LINE) { // it cannot be called off now, and nobody says that it was
            WAIT(ALL_READ, 10);
            CHECK(engine_take_back(id, temp) == TAKEN_NO_LINE);
            LOCKED(S.down = 0);
            engine_sync();
        }
        if (way == PASSED) {
            WAIT(ALL_READ, 10);
            CHECK(engine_take_back(id, temp) == TAKEN_TOO_LATE); // by now. But the order to do so may have waited for the line since before that
            o = op_new(OP_UNSEND, id);
            o->temp = temp; o->name = xstrdup("later");
            M.failed = 0, *M.why = 0;
            engine_push(o);
            LOCKED(S.down = 0);
            engine_sync();
            WAIT(M.failed, 20);
            CHECK((M.failed && strstr(M.why, "Fosta cannot tell whether it was sent") && !given(what)) || (printf("    its time has passed, and the server does not know it: told %d: %s\n", M.failed, M.why), false));
            WAIT(settled(), 30);
            continue;
        }
        WAIT(settled(), 30);
        wait_ms(300);
        if (way == DELETED) { // to this run it is one that another program has scheduled. It is deleted among the scheduled ones: then it does not go either
            o = on_mail(OP_DESTROY, strrchr(note, '/') + 1);
            engine_push(o);
            WAIT(settled(), 20);
            CHECK(LOCKED(S.held_off) || (printf("    deleted, and the server still sends it\n"), false));
            continue;
        }
        CHECK(engine_take_back(id, temp) == TAKEN);
        o = op_new(OP_UNSEND, id);
        o->temp = temp; o->name = xstrdup("later"); // as mail_unsend
        M.failed = 0;
        LOCKED(S.lose_off = way == ANSWER_LOST);
        engine_push(o);
        WAIT(settled() && !LOCKED(S.lose_off), 20);
        wait_ms(200);
        const bool open_ = way == NO_NOTE || way == FORGOTTEN; // nobody can say what comes of it
        CHECK((LOCKED(S.held_off) == (!open_ && way != SENT_NOW) && !!M.failed == (open_ || way == SENT_NOW) && !given(what) && (!open_ || strstr(M.why, "may still send")) && (way != SENT_NOW || strstr(M.why, "already been sent"))) || (printf("    way %d: held %d, called off %d, told %d: %s\n", way, LOCKED(S.held), LOCKED(S.held_off), M.failed, M.failed ? M.why : ""), false));
        LOCKED(S.theirs = 0);
        char *left = engine_load_blob(note);
        CHECK(!left == (way != SENT_NOW && way != FORGOTTEN)); // that one is looked at again when its time has come
        free(left);
    }
    pthread_mutex_lock(&S.mu);
    for (int i = 0; i < S.submissions; i++) S.sub_gone[i] = true; // those that nobody could call off: whoever counts what is left there comes later
    pthread_mutex_unlock(&S.mu);
    AGAIN_WITH(S.later = false, S.held = 0, S.max_calls = calls);
    WAIT(settled(), 20);
}
// A server that allows four calls in one request, and four objects in one get. What asks for more is refused as a whole, and asked again for ever, and all that waits behind
// it waits as long. A letter whose answer was lost is looked for in three mailboxes; a draft with many versions is taken back; and there are more mailboxes than it gives at
// once, and nobody knows them yet (608)
// 1116, 1117, 1118, 1120, 1121, 1122, 1128, 1130. Every one was seen at Cyrus 3.12.5 or James 3.9.1
static void star(int n);
#define DOUBT_ "The connection broke while this letter was being sent, and Fosta cannot tell whether it arrived. Ask the recipient before you send it again."
static void strange_servers(void) {
    extern atomic_int jmap_answer_in, jmap_pause;
    WAIT(settled(), 30);
    const int pause = atomic_exchange(&jmap_pause, 1);
    M.failed = 0;
    // The mailbox goes to another place, though the server wants to know nothing of its order; and the order alone is refused in words
    LOCKED((X.own_order = true, 0));
    for (int k = 0; k < 3; k++) {
        Op *o = op_new(OP_BOX_SET, id);
        op_id(o, &o->jids, &o->n, id, "b");
        o->json = xstrdup(k == 1 ? "{\"sortOrder\":7}" : k ? "{\"name\":\"Other\",\"sortOrder\":8}" : "{\"parentId\":\"sent\",\"sortOrder\":1}");
        *M.why = 0;
        engine_push(o);
        WAIT(settled() && (k != 1 || M.failed), 10);
        CHECK((M.failed == (k > 0) && LOCKED(str_eq(X.box, k == 2 ? "{\"name\":\"Other\"}" : "{\"parentId\":\"sent\"}")) && (k != 1 || strstr(M.why, "order of its own"))) || (printf("    its order: %d: %s, told %d %s\n", k, X.box, M.failed, M.why), false));
    }
    LOCKED((X.own_order = false, 0));
    // Two letters at once are never answered, one is: both are done, and what comes after them
    atomic_store(&jmap_answer_in, 1);
    const int a_ = LOCKED(new_mail("Together 1", "t1@x.ge")->id), b_ = LOCKED(new_mail("Together 2", "t2@x.ge")->id);
    engine_sync();
    WAIT(by_subject(id, "Together 1") && by_subject(id, "Together 2"), 10);
    M.failed = M.sent_ok = 0;
    LOCKED((X.deaf_together = true, X.deaf = 0));
    LOCKED(S.down = 1);
    star(a_); star(b_);
    post(9701, "After them", "you@x.ge", NULL, false);
    CHECK((IN_TIME(LOCKED(S.mail[a_ - 1].flagged && S.mail[b_ - 1].flagged) && M.sent_ok, 25) && !M.failed) || (printf("    together: %d %d, sent %d, told %d, deaf %d\n", LOCKED(S.mail[a_ - 1].flagged), LOCKED(S.mail[b_ - 1].flagged), M.sent_ok, M.failed, LOCKED(X.deaf)), false));
    // One letter to which it is always deaf: the others go on, but not what is done to the same letter afterwards; that comes when it hears again, and in its order
    WAIT(settled(), 20);
    LOCKED((X.deaf_together = false, X.deaf_to = a_, X.deaf = 0, S.mail[b_ - 1].flagged = false));
    M.sent_ok = 0;
    Op *o = op_new(OP_KEYWORDS, id);
    char jid[20];
    snprintf(jid, sizeof jid, "e%d", a_);
    op_id(o, &o->jids, &o->n, id, jid); op_word(o, &o->remove, &o->n_remove, "$flagged");
    engine_push(o);
    WAIT(LOCKED(X.deaf) > 1, 20);
    star(a_); star(b_);
    post(9702, "Past it", "you@x.ge", NULL, false);
    CHECK((IN_TIME(LOCKED(S.mail[b_ - 1].flagged) && M.sent_ok, 25) && !M.failed && engine_pending()) || (printf("    one: %d, sent %d, told %d, deaf %d\n", LOCKED(S.mail[b_ - 1].flagged), M.sent_ok, M.failed, LOCKED(X.deaf)), false));
    CHECK(IN_TIME(account_get(id)->error && strstr(account_get(id)->error, "does not answer one"), 10) || (printf("    said: %s\n", account_get(id)->error), false));
    LOCKED(X.deaf_to = 0);
    CHECK((IN_TIME(settled(), 40) && LOCKED(S.mail[a_ - 1].flagged)) || (printf("    afterwards: %d, %d wait\n", LOCKED(S.mail[a_ - 1].flagged), engine_pending()), false));
    CHECK(IN_TIME(!account_get(id)->error || !strstr(account_get(id)->error, "does not answer one"), 10) || (printf("    still said: %s\n", account_get(id)->error), false)); // what was refused before comes back, for nobody has read it yet
    atomic_store(&jmap_answer_in, 60);
    // Nobody can ask what was sent. The answer to a letter is lost: it is no draft any more, and another program may have done that, so nobody can tell, and it is said
    LOCKED((X.no_list = true, S.lose_answer = true));
    M.sent_ok = M.sent_bad = in_doubt = 0;
    post(9703, "Unlisted", "you@x.ge", NULL, false);
    CHECK((IN_TIME(M.sent_ok + M.sent_bad, 40) && !M.sent_ok && in_doubt == 1 && str_eq(M.why, DOUBT_) && given("you@x.ge Unlisted;") == 1) || (printf("    no list: ok %d, bad %d, in doubt %d, went %d\n", M.sent_ok, M.sent_bad, in_doubt, given("you@x.ge Unlisted;")), false));
    // The same of one that was saved as a draft before: that version does not stay among the drafts
    LOCKED((X.no_list = false, 0));
    {
        static const char *const MARK = "abcdef0123456789abcdef90";
        WAIT(settled(), 30);
        Draft *v = xcalloc(1, sizeof *v);
        v->id = 9707; v->account = id; v->plain = true; v->mark = xstrdup(MARK); v->subject = xstrdup("Saved, unlisted"); v->text = xstrdup("x");
        o = op_new(OP_DRAFT, id);
        o->draft = v; o->temp = o->draft_id = 9707;
        engine_push(o);
        WAIT(settled() && LOCKED(on_server("Saved, unlisted")) == 1, 20);
        LOCKED((X.no_list = true, S.lose_answer = true));
        M.sent_ok = M.sent_bad = in_doubt = 0;
        send_marked(9708, MARK, "Saved, unlisted");
        CHECK(IN_TIME(M.sent_ok + M.sent_bad, 40) && in_doubt == 1 && given("you@x.ge Saved, unlisted;") == 1);
        const bool gone_ = IN_TIME(LOCKED(({ int k = 0; for (int i = 0; i < S.n; i++) k += !S.mail[i].dead && S.mail[i].draft && str_eq(S.mail[i].subject, "Saved, unlisted"); k; })) == 0, 20);
        CHECK(gone_ || (printf("    a version of it lies among the drafts\n"), false));
    }
    // And it offers to hold letters, which nobody could call off then: they wait here
    LOCKED((S.later = true, S.held = 0, *X.parameters = 0));
    again();
    WAIT(settled() && account_get(id)->state == ACC_OK, 30);
    CHECK(IN_TIME(!account_get(id)->can_send_later, 10));
    WAIT(settled(), 30);
    LOCKED(X.list_asked = 0);
    again(); // not even before it was asked for the first time
    WAIT(settled(), 30);
    CHECK(!LOCKED(X.list_asked) || (printf("    asked again for what it cannot say: %d\n", LOCKED(X.list_asked)), false));
    LOCKED(S.down = 1);
    Draft *d = xcalloc(1, sizeof *d);
    d->id = 9704; d->account = id; d->plain = true; d->send_at = time(NULL) + 7200;
    d->subject = xstrdup("Waits here"); d->text = xstrdup("x");
    vec_push(&d->to, ((Addr){NULL, xstrdup("you@x.ge")}));
    o = op_new(OP_SEND, id);
    o->draft = d; o->temp = 9704; o->name = xstrdup("later");
    engine_push(o);
    WAIT(account_get(id)->state == ACC_OK, 20);
    wait_ms(1500);
    CHECK((!LOCKED(S.held) && !LOCKED(*X.parameters) && !account_get(id)->can_send_later) || (printf("    held there: %d\n", LOCKED(S.held)), false));
    CHECK(engine_take_back(id, 9704) == TAKEN);
    o = op_new(OP_UNSEND, id);
    o->temp = 9704; o->name = xstrdup("later");
    engine_push(o);
    WAIT(settled(), 20);
    LOCKED((X.no_list = false, S.later = true));
    again();
    WAIT(settled(), 30);
    again(); // a server that had no list, and has one now, holds letters again
    // "futurerelease", as Cyrus writes it: that one keeps no note of what has gone, so letters wait here (1121)
    for (int k = 0; k < 2; k++) {
        LOCKED((S.later = true, X.small = k));
        again();
        CHECK(IN_TIME(settled() && account_get(id)->can_send_later == !k, 20) || (printf("    written %s: %d\n", k ? "small" : "large", account_get(id)->can_send_later), false));
    }
    LOCKED((S.later = X.small = false, 0));
    // An identity without an address and without a name, and no way to give it one
    LOCKED((X.no_names = true, X.name_asked = 0));
    again();
    CHECK(IN_TIME(settled() && account_get(id)->identities.n == 1 && str_eq(account_get(id)->identities.v[0].email, "me@x.ge"), 20) || (printf("    who: %s\n", account_get(id)->identities.n ? account_get(id)->identities.v[0].email : "nobody"), false));
    M.failed = 0;
    o = op_new(OP_PUT, id);
    o->kind = xstrdup("Identity"); o->json = xstrdup("{\"name\":\"Me Myself\"}");
    op_id(o, &o->jids, &o->n, id, "I");
    engine_push(o);
    CHECK((IN_TIME(settled() && LOCKED(X.name_asked) && str_eq(account_get(id)->identities.v[0].name, "Me Myself"), 20) && !M.failed) || (printf("    her name: %s, told %d %s\n", account_get(id)->identities.v[0].name, M.failed, M.why), false));
    // Another program gives her a signature: it comes, though the state says that nothing has changed (1244)
    LOCKED((X.elsewhere = true, 0));
    engine_sync();
    CHECK(IN_TIME(str_eq(account_get(id)->identities.v[0].signature_html, "<p>From elsewhere</p>"), 20) || (printf("    from elsewhere: %s\n", account_get(id)->identities.v[0].signature_html), false));
    LOCKED((X.elsewhere = false, 0));
    engine_sync();
    CHECK(IN_TIME(!account_get(id)->identities.v[0].signature_html || !*account_get(id)->identities.v[0].signature_html, 20));
    // The same with her signature, and the name stays; after a start as well
    o = op_new(OP_PUT, id);
    o->kind = xstrdup("Identity"); o->json = xstrdup("{\"htmlSignature\":\"<p>By the window</p>\",\"textSignature\":\"By the window\"}");
    op_id(o, &o->jids, &o->n, id, "I");
    engine_push(o);
    for (int k = 0; k < 2; k++) {
        CHECK((IN_TIME(settled() && str_eq(account_get(id)->identities.v[0].signature_html, "<p>By the window</p>") && str_eq(account_get(id)->identities.v[0].name, "Me Myself"), 20) && !M.failed) || (printf("    her signature: %s, of %s, told %d %s\n", account_get(id)->identities.v[0].signature_html, account_get(id)->identities.v[0].name, M.failed, M.why), false));
        if (!k) again();
    }
    LOCKED((W.on = false, 0));
    M.sent_ok = 0;
    post(9705, "From me", "you@x.ge", NULL, false);
    char *made = NULL;
    CHECK(IN_TIME(M.sent_ok, 20));
    pthread_mutex_lock(&S.mu); made = xstrdup(X_made ? X_made : ""); pthread_mutex_unlock(&S.mu);
    CHECK((strstr(made, "\"from\":[{\"name\":\"Me Myself\",\"email\":\"me@x.ge\"}]") && strstr(X_sent, "\"mailFrom\":{\"email\":\"me@x.ge\"")) || (printf("    it goes as %.300s\n    and %.300s\n", made, X_sent), false));
    free(made);
    // And who signed in with a name that is no address: nothing goes out with nobody in From, and it is said why
    const int nameless = engine_add_account("me", "Me", "https://api.x.ge/session", "me", "pw", false);
    WAIT(nameless && account_get(nameless) && account_get(nameless)->state == ACC_OK, 20);
    const int gone_out = LOCKED(S.submissions);
    M.sent_ok = M.sent_bad = 0; *M.why = 0;
    d = xcalloc(1, sizeof *d);
    d->id = 9706; d->account = nameless; d->plain = true;
    d->subject = xstrdup("From nobody"); d->text = xstrdup("x");
    vec_push(&d->to, ((Addr){NULL, xstrdup("you@x.ge")}));
    o = op_new(OP_SEND, nameless);
    o->draft = d; o->temp = 9706;
    engine_push(o);
    CHECK((IN_TIME(M.sent_bad, 20) && !M.sent_ok && strstr(M.why, "names no address") && LOCKED(S.submissions) == gone_out && !given("you@x.ge From nobody;")) || (printf("    from nobody: ok %d, bad %d: %s\n", M.sent_ok, M.sent_bad, M.why), false));
    engine_remove_account(nameless);
    LOCKED((X.no_names = false, X.line_ends = 2));
    again();
    WAIT(settled(), 30);
    // What came a moment ago is not found: the answer to a new draft, or to a letter on its way, is lost, and it is made again. The first one does not stay among the drafts (1143)
    for (int k = 0; k < 3; k++) { // 2: and the program ends meanwhile
        char subject[30];
        snprintf(subject, sizeof subject, "Twin %d", k);
        LOCKED((X.lag = true, X.lag_from = S.n, X.lag_until = now_s() + (k == 2 ? 4 : 2.5), S.lose_draft = k != 1, S.lose_letter = k == 1));
        M.sent_ok = 0;
        if (k == 1) post(9710, subject, "you@x.ge", NULL, false);
        else {
            Draft *d2 = xcalloc(1, sizeof *d2);
            d2->id = 9711 + k; d2->account = id; d2->plain = true; d2->mark = xstrdup(k ? "abcdef0123456789abcdef02" : "abcdef0123456789abcdef01");
            d2->subject = xstrdup(subject); d2->text = xstrdup("x");
            o = op_new(OP_DRAFT, id);
            o->draft = d2; o->temp = o->draft_id = 9711 + k;
            engine_push(o);
        }
        WAIT(LOCKED(on_server(subject)) == 2 || (k == 1 && M.sent_ok), 20);
        if (k == 2) again();
        const bool one_left = IN_TIME(LOCKED(on_server(subject)) == 1 && settled() && now_s() > LOCKED(X.lag_until), 45);
        int drafts = 0;
        pthread_mutex_lock(&S.mu);
        for (int i = 0; i < S.n; i++) drafts += !S.mail[i].dead && S.mail[i].draft && str_eq(S.mail[i].subject, subject);
        pthread_mutex_unlock(&S.mu);
        CHECK((one_left && drafts == (k != 1)) || (printf("    twins %d: %d there, %d drafts\n", k, LOCKED(on_server(subject)), drafts), false));
    }
    LOCKED((X.lag = false, 0));
    // It says that it has made the letter, and has passed over bodyStructure: the words are read back, and it is made in the other way, before anybody gets it (1192)
    LOCKED((X.no_structure = true, 0));
    again();
    WAIT(settled(), 30);
    for (int k = 0; k < 4; k++) { // 1: by now it is known. 2: it drops the file, in whatever way. 3: the answer to the look is lost, twice
        char subject[30], what[60];
        snprintf(subject, sizeof subject, "Whole %d", k); snprintf(what, sizeof what, "you@x.ge %s;", subject);
        LOCKED((X.no_file = k == 2, X.lose_read = k == 3 ? 2 : 0));
        M.sent_ok = M.sent_bad = 0; *M.why = 0;
        d = xcalloc(1, sizeof *d);
        d->id = 9720 + k; d->account = id;
        d->subject = xstrdup(subject); d->text = xstrdup("Words of it,  \nin two lines "); d->html = xstrdup("<p>Words of it,</p><p>in two lines</p>");
        vec_push(&d->to, ((Addr){NULL, xstrdup("you@x.ge")}));
        OutFile f = {.name = xstrdup("a.txt"), .type = xstrdup("text/plain"), .size = 5};
        buf_str(&f.data, "paper");
        vec_push(&d->files, f);
        o = op_new(OP_SEND, id);
        o->draft = d; o->temp = 9720 + k;
        engine_push(o);
        CHECK((IN_TIME(M.sent_ok + M.sent_bad, 40) && M.sent_ok == (k != 2) && given(what) == (k != 2) && (k != 2 || strstr(M.why, "attachment a.txt"))) || (printf("    whole %d: ok %d, bad %d, went %d: %s\n", k, M.sent_ok, M.sent_bad, given(what), M.why), false));
        WAIT(settled(), 20);
        const char *last = LOCKED(given_[S.n]);
        CHECK(k == 2 || (last && strstr(last, "\"textBody\":[{") && strstr(last, "\"attachments\":[{") && !strstr(last, "bodyStructure")) || (printf("    whole %d: made as %.300s\n", k, last), false));
        const bool one_there = IN_TIME(LOCKED(on_server(subject)) == (k != 2), 20);
        CHECK(one_there || (printf("    whole %d: %d there\n", k, LOCKED(on_server(subject))), false));
    }
    // A draft of which it drops the file: the version before stays until all of the new one is there, and it is said
    static const char *const WHOLE = "0011223344556677889900ff";
    LOCKED((X.no_file = 0, 0));
    push_named(9730, WHOLE, NULL, "<p>the first day</p>");
    WAIT(settled() && LOCKED(on_server("Refused")) >= 1, 20);
    const int before = LOCKED(on_server("Refused")), first = LOCKED(S.n);
    LOCKED((X.no_file = 1, 0));
    refusal.n = 0;
    push_named(9731, WHOLE, "up1", "<p>the second day</p>");
    CHECK((IN_TIME(refusal.n == 1 && strstr(refusal.why, "attachment a.txt"), 40) && LOCKED(({ char old[20]; snprintf(old, sizeof old, "e%d", first); find_mail(old) != NULL; }))) || (printf("    draft: refused %d, %s\n", refusal.n, refusal.why), false));
    LOCKED((X.no_file = 0, 0));
    CHECK((IN_TIME(settled() && LOCKED(on_server("Refused")) == before && strstr(LOCKED(given_[S.n]), "second day"), 40)) || (printf("    draft: %d there, %d before\n", LOCKED(on_server("Refused")), before), false));
    LOCKED((X.no_structure = false, X.no_file = X.lose_read = 0));
    again();
    WAIT(settled(), 30);
    // It does not say whether all of it is there. 0: a few times; 1: ever; 2: the line breaks each time, and the program is started again meanwhile. It does not go, it is not lost, nothing else waits, and it is said
    for (int k = 0; k < 3; k++) {
        char subject[30], what[60];
        snprintf(subject, sizeof subject, "Unread %d", k); snprintf(what, sizeof what, "you@x.ge %s;", subject);
        LOCKED((X.mute_read = (const int[]){2, 1000, 0}[k], X.lose_read = k == 2 ? 1000 : 0, S.requests = 0));
        M.sent_ok = M.sent_bad = 0; *M.why = 0;
        post(9750 + k, subject, "you@x.ge", NULL, false);
        if (k == 1) {
            engine_push(on_mail(OP_KEYWORDS, "e1"));
            const double t = now_s();
            CHECK(IN_TIME(engine_pending() == 1, 10) || (printf("    the star waits for it, %.0f s\n", now_s() - t), false));
        }
        if (k == 2) {
            wait_ms(6000);
            CHECK(!M.sent_ok && !M.sent_bad && !given(what) && engine_pending() == 1);
            again();
            wait_ms(4000);
            CHECK((!M.sent_ok && !M.sent_bad && !given(what) && engine_pending() == 1) || (printf("    unread %d: %d ok, %d bad, went %d, %d wait\n", k, M.sent_ok, M.sent_bad, given(what), engine_pending()), false));
            LOCKED(X.lose_read = 0);
            engine_sync();
        }
        CHECK((IN_TIME(M.sent_ok + M.sent_bad, 120) && M.sent_ok == (k != 1) && given(what) == (k != 1) && (k != 1 || strstr(M.why, "does not say whether it has all"))) || (printf("    unread %d: ok %d, bad %d, went %d: %s\n", k, M.sent_ok, M.sent_bad, given(what), M.why), false));
        LOCKED(X.mute_read = 0);
        CHECK((IN_TIME(settled() && LOCKED(on_server(subject)) == (k != 1), 30)) || (printf("    unread %d: %d there\n", k, LOCKED(on_server(subject))), false));
    }
    // A letter as a file, which it does not take as a letter
    for (int k = 1; k <= 2; k++) {
        LOCKED((X.letters = k, 0));
        M.sent_ok = M.sent_bad = 0; *M.why = 0;
        d = xcalloc(1, sizeof *d);
        d->id = 9740 + k; d->account = id;
        d->subject = xstrdup(k == 1 ? "Letter in it" : "Letter anew"); d->text = xstrdup("See there"); d->plain = true;
        vec_push(&d->to, ((Addr){NULL, xstrdup("you@x.ge")}));
        OutFile eml = {.name = xstrdup("old.eml"), .type = xstrdup("message/rfc822"), .size = 5};
        buf_str(&eml.data, "a: b\n");
        vec_push(&d->files, eml);
        o = op_new(OP_SEND, id);
        o->draft = d; o->temp = 9740 + k;
        engine_push(o);
        CHECK((IN_TIME(M.sent_ok + M.sent_bad, 40) && M.sent_ok == 1 && strstr(LOCKED(given_[S.n]), "\"application/octet-stream\",\"name\":\"old.eml\"")) || (printf("    letter in it: ok %d, %s; %.300s\n", M.sent_ok, M.why, LOCKED(given_[S.n])), false));
        const char *const name = k == 1 ? "Letter in it" : "Letter anew";
        CHECK((IN_TIME(LOCKED(on_server(name)) == 1 && settled(), 40) && given(k == 1 ? "you@x.ge Letter in it;" : "you@x.ge Letter anew;") == 1) || (printf("    %s: %d there, went %d\n", name, LOCKED(on_server(name)), given("Letter ")), false));
    }
    LOCKED((X.letters = 0, 0));
    WAIT(settled(), 30);
    // A letter that is two bytes longer once the server has taken it in, and the answer to that is lost: it is there once
    memset(&imp, 0, sizeof imp);
    LOCKED((S.takes = true, S.lose_import = true, X.line_ends = 2, S.n_took = 0));
    import_push("longer", false, "");
    CHECK((IN_TIME(imp.came + imp.known + imp.refused, 40) && imp.came == 1 && LOCKED(S.n_took) == 1) || (printf("    longer: came %d, %d there: %s\n", imp.came, S.n_took, imp.why), false));
    LOCKED((S.takes = false, X.line_ends = 0));
    atomic_store(&jmap_pause, pause);
    engine_sync();
    WAIT(settled(), 30);
}
static void small_server(void) {
    WAIT(settled(), 20);
    const int calls = LOCKED(S.max_calls), gets = LOCKED(S.max_get);
    AGAIN_WITH(S.max_calls = 4, S.max_get = 4, S.later = S.strict = true);
    WAIT(settled(), 40);
    int temp = 5970;
    for (int way = 0; way < 2; way++) {
        char subject[30], what[60];
        snprintf(subject, sizeof subject, "Small %d", way); snprintf(what, sizeof what, "you@x.ge %s;", subject);
        M.sent_ok = M.sent_bad = 0;
        if (way) { // nothing is known of the server
            char path[1200];
            engine_stop(); model_clear(); loop_step(0);
            snprintf(path, sizeof path, "%s/mail-%d.log", dir_data(), id);
            CHECK(!unlink(path));
            boxes_called = 0;
            LOCKED((S.b_under = "\"sent\"", 0));
            engine_start();
        } else LOCKED(S.lose_letter = true);
        post(++temp, subject, "you@x.ge", NULL, false);
        engine_sync();
        WAIT(M.sent_ok + M.sent_bad, 40);
        CHECK((M.sent_ok == 1 && !M.sent_bad && given(what) == 1 && LOCKED(on_server(subject)) == 1) || (printf("    %s: ok %d, bad %d, went %d, there %d\n", way ? "nothing known" : "looked for", M.sent_ok, M.sent_bad, given(what), LOCKED(on_server(subject))), false));
    }
    // Its mailboxes come four at a time, and one of the first lies in one of the last. Nobody has moved it (871)
    WAIT(settled() && box_named(id, "B") && box_named(id, "S"), 20);
    CHECK((box_named(id, "B")->parent == box_named(id, "S")->id && !boxes_called) || (printf("    B lies in %d, not in %d; %d are called otherwise\n", box_named(id, "B")->parent, box_named(id, "S")->id, boxes_called), false));
    LOCKED((S.b_under = NULL, 0));
    Op *o = op_new(OP_WITHDRAW, id); op_word(o, &o->remove, &o->n_remove, "-"); // nobody goes on with it
    o->temp = o->draft_id = ++temp;
    for (int i = 0; i < 9; i++) {
        char mid[40], jid[20];
        snprintf(mid, sizeof mid, "version%d@x.ge", i);
        snprintf(jid, sizeof jid, "e%d", LOCKED(({ SMail *m = new_mail("Many versions", mid); m->draft = true; m->id; })));
        op_id(o, &o->jids, &o->n, id, jid);
    }
    M.failed = 0;
    engine_push(o);
    engine_sync();
    WAIT(!LOCKED(on_server("Many versions")), 30);
    CHECK(!M.failed && !LOCKED(on_server("Many versions")));
    AGAIN_WITH(S.max_calls = calls, S.max_get = gets, S.later = S.strict = false);
    WAIT(settled(), 40);
}
// The server lowers its limit in the very moment in which a request comes that goes by the old one: refused as a whole, "limit", with nothing done of it. Of a letter that is looked for
// that is no "not there", and of an order no "refused": it is asked again, in smaller requests once the new limit is known. The letter goes once, and nobody is told anything (1222)
static void withdraw(int temp, const char *jid);
static void limit_lowered(void) {
    enum { LETTER, DRAFT, TAKEN_AGAIN, ENCRYPTED, STARS, WAYS };
    static const char *const WAY[] = {"a letter", "a draft", "taken back", "encrypted", "stars"};
    WAIT(settled(), 20);
    pthread_mutex_lock(&S.mu);
    for (int i = 0; i < S.n; i++) if (str_eq(S.mail[i].subject, "Kept draft") && !S.mail[i].dead) S.mail[i].dead = true, S.mail[i].changed = ++S.state;
    pthread_mutex_unlock(&S.mu);
    const int calls = LOCKED(S.max_calls);
    for (int way = 0; way < WAYS; way++) {
        const int temp = 5990 + way;
        AGAIN_WITH(S.later = true, S.max_calls = 16);
        WAIT(settled() && model_box_id(id, "later"), 20); // three mailboxes to look in: six calls
        M.failed = M.sent_ok = M.sent_bad = in_doubt = 0;
        LOCKED((S.lower_to = 4, S.over = 0, S.lose_letter = way == LETTER || way == TAKEN_AGAIN, S.lose_draft = way == DRAFT || way == ENCRYPTED));
        const char *subject = way == LETTER ? "Limit, sent" : way == TAKEN_AGAIN ? "Limit, back" : "Kept draft";
        atomic_store(&no_answer, way != STARS);
        if (way == LETTER || way == TAKEN_AGAIN) post(temp, subject, "you@x.ge", NULL, false);
        else if (way != STARS) push_draft(temp, 0, NULL, "<p>x</p>");
        if (way != STARS) WAIT(atomic_load(&creating), 20);
        if (way == TAKEN_AGAIN) { CHECK(engine_take_back(id, temp) == TAKEN); Op *o = op_new(OP_UNSEND, id); o->temp = temp; engine_push(o); }
        if (way == ENCRYPTED) withdraw(temp, NULL);
        atomic_store(&no_answer, false);
        Op *all[8];
        for (int i = 0; way == STARS && i < COUNT(all); i++) { char jid[20]; snprintf(jid, sizeof jid, "e%d", 730 + i); all[i] = on_mail(OP_KEYWORDS, jid); op_word(all[i], &all[i]->add, &all[i]->n_add, "$flagged"); }
        if (way == STARS) engine_push_all(all, COUNT(all));
        WAIT(LOCKED(S.over), 20);
        WAIT(settled(), 40);
        const int there = way == LETTER || way == DRAFT;
        WAIT(LOCKED(on_server(subject)) == there || way == STARS, 40);
        int stars = 0;
        for (int i = 0; i < COUNT(all); i++) stars += LOCKED(S.mail[729 + i].flagged);
        char what[60];
        snprintf(what, sizeof what, "you@x.ge %s;", subject);
        CHECK((way == STARS ? stars == COUNT(all) : LOCKED(on_server(subject)) == there && given(what) == (way == LETTER) && M.sent_ok == (way == LETTER)) && !M.sent_bad && !in_doubt && !M.failed && !LOCKED(S.lower_to) ? true :
              (printf("    a lower limit, %s: %d refused for that, %d there, went %d, ok %d, bad %d, in doubt %d, told %d %s, %d stars\n", WAY[way], LOCKED(S.over), LOCKED(on_server(subject)), given(what), M.sent_ok, M.sent_bad, in_doubt, M.failed, M.why, stars), false));
        if (getenv("VERBOSE")) printf("    a lower limit, %s: %d refused for that\n", WAY[way], LOCKED(S.over));
        if (way == DRAFT) { pthread_mutex_lock(&S.mu); for (int i = 0; i < S.n; i++) if (str_eq(S.mail[i].subject, "Kept draft") && !S.mail[i].dead) S.mail[i].dead = true, S.mail[i].changed = ++S.state; pthread_mutex_unlock(&S.mu); }
    }
    AGAIN_WITH(S.later = false, S.max_calls = calls, S.lower_to = 0, S.lose_letter = S.lose_draft = false);
    WAIT(settled(), 20);
}
// The same letters, and the program is killed between the news and the forgetting of the order. The next run has no line: the news is told, and the order is over. Else it
// would go by itself later while the outbox calls it failed, or stand there twice when it is sent again (585)
static void told_and_ordered(void) {
    extern atomic_int jmap_settle;
    const int settle = atomic_exchange(&jmap_settle, 1); // else the word that it is in doubt comes too late for this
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
        writes_are(way ? k + 4 : k);
        engine_sync();
        TILL(dead() || M.sent_bad);
        wait_ms(20);
        const bool cut = dead();
        writes_are(0);
        engine_stop(); model_clear(); loop_step(0);
        writes_are(-1);
        LOCKED((S.down = 1000000, S.lose_answer = S.no_record = false));
        M.sent_ok = M.sent_bad = outgoing.n = 0;
        engine_start(); engine_sync();
        WAIT(ALL_READ, 10);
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
    CHECK(both || (printf("    never told by the next run\n"), false)); // news and order are one record (609): one moment for each way, and the interface may be quicker
    jmap_settle = settle;
}
// The order says that it was tried long ago, for the disk was slow before it went and a power cut took the rest. The server carries it out after the next start: until then nobody says that it is
// in doubt, or the person sends again what is just going
static void sent_late(void) {
    extern atomic_int jmap_settle;
    const int settle = atomic_exchange(&jmap_settle, 20), temp = 5700;
    WAIT(settled(), 20);
    M.sent_ok = M.sent_bad = in_doubt = 0;
    const int before = LOCKED(S.sendings);
    LOCKED((S.lose_answer = S.half_done = true, S.sub_late = 1000000)); // a draft still, and not a word of its sending: as if it had not been done yet
    post(temp, "Carried out late", "you@x.ge", NULL, false);
    WAIT(!LOCKED(S.lose_answer), 20);
    LOCKED(S.down = 1000000);
    wait_ms(300);
    Buf last = {0}, was = {0}, now = {0};
    char key[60] = "";
    if (jmap_db_get(jmap_ops_db(), "op-last", &last)) snprintf(key, sizeof key, "op/%d/%.20s", id, last.p);
    CHECK(jmap_db_get(jmap_ops_db(), key, &was));
    const char *at = was.p && strstr(was.p, "\"tried\":true") ? strstr(was.p, "\"triedAt\":") : NULL;
    CHECK(at && atoll(at + 10) > time(NULL) - 60);
    if (at) buf_fmt(&now, "%.*s%lld%s", (int)(at + 10 - was.p), was.p, (long long)time(NULL) - 60, at + 10 + strspn(at + 10, "0123456789")), jmap_db_put(jmap_ops_db(), key, now.p, now.n), jmap_db_commit(jmap_ops_db(), true);
    buf_free(&last); buf_free(&was); buf_free(&now);
    writes_are(0); // the run that ends now writes nothing more over it
    engine_stop(); model_clear(); loop_step(0);
    writes_are(-1);
    LOCKED(S.down = 0);
    engine_start();
    WAIT(account_get(id) && account_get(id)->state == ACC_OK, 20);
    wait_ms(2500);
    CHECK((!M.sent_ok && !M.sent_bad && !in_doubt) || (printf("    before it was done: sent %d, not sent %d, in doubt %d: %s\n", M.sent_ok, M.sent_bad, in_doubt, M.why), false));
    pthread_mutex_lock(&S.mu);
    S.sub_late = 0;
    for (int i = 0; i < S.n; i++) if (str_eq(S.mail[i].subject, "Carried out late")) S.mail[i].draft = false, S.mail[i].changed = ++S.state;
    pthread_mutex_unlock(&S.mu);
    WAIT(M.sent_ok == 1 && settled(), 30);
    CHECK((M.sent_ok == 1 && !M.sent_bad && !in_doubt && LOCKED(S.sendings) == before + 1 && given("you@x.ge Carried out late;") == 1) || (printf("    sent %d, not sent %d, in doubt %d, handed in %d times\n", M.sent_ok, M.sent_bad, in_doubt, LOCKED(S.sendings) - before), false));
    M.sent_ok = M.sent_bad = in_doubt = 0;
    jmap_settle = settle;
}
// The same for certain, and for every way in which the outbox keeps a letter: the worker stands still after the news, the interface has taken it off the disk, and then the
// program is killed. No order may be left, or the letter is there twice, and one of them goes by itself (609)
static void told_and_killed(void) {
    extern atomic_int jmap_settle, jmap_linger, jmap_pause;
    enum { REFUSED, DOUBT, FIRST_IN_DOUBT, PART_IN_DOUBT, PART_REFUSED, SOME_REFUSED, REST_REFUSED, FILED, WAYS };
    static const char *const NAMES[] = {"refused", "in doubt", "in parts, the first in doubt", "in parts, one in doubt", "in parts, one refused", "one of them refused", "the rest refused", "not to be filed"};
    const int settle = atomic_exchange(&jmap_settle, 1), pause = atomic_exchange(&jmap_pause, 1);
    for (int way = 0; way < WAYS; way++) {
        const int temp = 6100 + way;
        WAIT(settled(), 20);
        clear_several();
        LOCKED(S.down = 1000000);
        outbox_kept = temp;
        engine_save_blob("outbox", "waits");
        if (way == REFUSED || way == FILED) push_secret(way == FILED ? OP_FILED : OP_SEND, temp, 0, true, NULL);
        else if (way == PART_REFUSED) { char *s = several(false); memcpy(strstr(s, "hid@x.ge\nFrom"), "nobody@g", 8); push_secret(OP_SEND, temp, 0, true, s); free(s); }
        else if (way == FIRST_IN_DOUBT || way == PART_IN_DOUBT) send_several(temp, 0, false);
        else post(temp, "Told and killed", "you@x.ge", way == SOME_REFUSED ? "nobody@x.ge" : way == REST_REFUSED ? "slow@x.ge" : NULL, false);
        if (way == FIRST_IN_DOUBT || way == PART_IN_DOUBT) LOCKED((S.sendings = 0, S.no_record_at = way == FIRST_IN_DOUBT ? 1 : 2));
        if (way == DOUBT) LOCKED(S.lose_answer = S.no_record = true);
        if (way == REST_REFUSED) LOCKED((S.limits = 1, S.limit_only = "slow@x.ge"));
        LOCKED(S.down = 0);
        engine_sync();
        if (way == REST_REFUSED) { WAIT(!LOCKED(S.limits), 20); LOCKED(S.no_sending = true); }
        jmap_linger = 1500;
        WAIT(M.sent_bad, 40);
        wait_ms(50);
        writes_are(0);
        jmap_linger = 0;
        engine_stop(); model_clear(); loop_step(0);
        writes_are(-1);
        LOCKED((S.down = 1000000, S.lose_answer = S.no_record = S.no_sending = false, S.no_record_at = 0, S.limit_only = NULL));
        const int went = LOCKED((int)strlen(S.given));
        M.sent_ok = M.sent_bad = outgoing.n = 0;
        engine_start(); engine_sync();
        WAIT(ALL_READ, 10);
        wait_ms(300);
        char *is = engine_load_blob("outbox");
        CHECK((str_eq(is, "failed") && !outgoing.n && !engine_pending() && !M.sent_bad) || (printf("    %s: the outbox says %s, %d stand there again, %d wait, told %d times\n", NAMES[way], is ? is : "nothing", outgoing.n, engine_pending(), M.sent_bad), false));
        free(is);
        outbox_kept = 0;
        LOCKED(S.down = 0);
        engine_sync();
        WAIT(settled(), 30);
        CHECK(LOCKED((int)strlen(S.given)) == went); // and nobody gets anything
        for (double end = now_s() + 12; now_s() < end && LOCKED(({ bool any = false; for (int i = 0; i < S.n; i++) any |= !S.mail[i].dead && (S.mail[i].draft || S.mail[i].part) && (str_eq(S.mail[i].subject, "Told and killed") || str_eq(S.mail[i].mid, "several@x.ge")); any; }));) loop_step(.01);
        CHECK(!LOCKED(({ bool any = false; for (int i = 0; i < S.n; i++) any |= !S.mail[i].dead && (S.mail[i].draft || S.mail[i].part) && (str_eq(S.mail[i].subject, "Told and killed") || str_eq(S.mail[i].mid, "several@x.ge")); any; })) || (printf("    %s: a draft or a copy is left\n", NAMES[way]), false));
        engine_finished_gone(id, temp);
        LOCKED(({ for (int i = 0; i < S.n; i++) if (str_eq(S.mail[i].subject, "Told and killed") && !S.mail[i].dead) S.mail[i].dead = true, S.mail[i].changed = ++S.state; 0; }));
    }
    jmap_settle = settle; jmap_pause = pause;
}
static void out_names(Strs *all) {
    char p[1100];
    snprintf(p, sizeof p, "%s/out", dir_data());
    DIR *d = opendir(p);
    for (struct dirent *e; d && (e = readdir(d));) if (strlen(e->d_name) == 40) jmap_strs_add(all, e->d_name);
    if (d) closedir(d);
}
// An answer to an invitation has a finished message, and is neither signed nor encrypted. A kill right after the order, before the file with that message is written: the next run
// sends the answer all the same, and not its words alone, by which no calendar would know it. The outbox gets the message as well, and also from an order as an earlier version
// wrote it, with the message only in the file (635)
static void answer_whole(void) {
    static const char TEXT[] = "From: me@x.ge\r\nTo: ana@x.ge\r\nMessage-ID: <answer%d@x.ge>\r\nSubject: Accepted: Kiln\r\nMIME-Version: 1.0\r\nContent-Type: text/calendar; method=REPLY; charset=utf-8\r\n\r\nBEGIN:VCALENDAR\r\nEND:VCALENDAR\r\n";
    for (int way = 0; way < 2; way++) {
        const int temp = 6350 + way;
        char answer[400];
        snprintf(answer, sizeof answer, TEXT, temp);
        WAIT(settled(), 20);
        LOCKED((S.down = 1000000, free(S.finished), S.finished = NULL));
        Strs had = {0};
        out_names(&had);
        Draft *d = xcalloc(1, sizeof *d);
        d->id = temp; d->account = id; d->plain = true;
        d->subject = xstrdup("Accepted: Kiln"); d->text = xstrdup("Me has accepted: Kiln\n");
        vec_push(&d->to, ((Addr){NULL, xstrdup("ana@x.ge")}));
        Op *o = op_new(OP_SEND, id);
        o->draft = d; o->temp = temp; o->json = xstrdup(answer);
        engine_push(o);
        CHECK(mail_to_disk());
        const char *name = NULL; // of the file that has come
        WAIT(({ Strs now = {0}; out_names(&now); for (int i = 0; i < now.n && !name; i++) if (!jmap_strs_has(&had, now.v[i])) name = xstrdup(now.v[i]); jmap_strs_free(&now); name; }), 10);
        engine_stop(); model_clear(); loop_step(0);
        if (!way && name) { char p[1200]; snprintf(p, sizeof p, "%s/out/%s", dir_data(), name); CHECK(!unlink(p)); }
        engine_start(); // without a connection
        WAIT(outgoing.temp == temp, 10);
        CHECK(str_eq(outgoing.whole, answer));
        if (way) { // as it was written before
            char key[60];
            Buf last = {0}, b = {0}, n = {0};
            CHECK(jmap_db_get(jmap_ops_db(), "op-last", &last));
            snprintf(key, sizeof key, "op/%d/%.30s", id, last.p);
            CHECK(jmap_db_get(jmap_ops_db(), key, &b));
            char *at = b.p ? strstr(b.p, "\"json\":\"") : NULL, *end = at ? strstr(at, "\\r\\n\",") : NULL;
            CHECK(at && end);
            if (at && end) buf_add(&n, b.p, (size_t)(at - b.p)), buf_str(&n, end + 6), jmap_db_put(jmap_ops_db(), key, n.p, n.n), jmap_db_commit(jmap_ops_db(), true);
            buf_free(&last), buf_free(&b), buf_free(&n);
            outgoing.temp = 0;
            writes_are(0); // and killed, so that nobody writes the order anew
            engine_stop(); model_clear(); loop_step(0);
            writes_are(-1);
            engine_start();
            WAIT(outgoing.temp == temp, 10);
            CHECK(str_eq(outgoing.whole, answer));
        }
        M.sent_ok = M.sent_bad = 0;
        LOCKED(S.down = 0);
        engine_sync();
        WAIT(M.sent_ok, 30);
        CHECK(LOCKED(S.finished && strstr(S.finished, "method=REPLY") != NULL) || (printf("    way %d: %.300s; ok %d bad %d %s\n", way, S.finished ? S.finished : "none", M.sent_ok, M.sent_bad, M.why), false)); // the message went up as it is
        WAIT(settled(), 20);
        jmap_strs_free(&had); free((char *)name);
    }
}
// For later, and the answer is lost before the server has written it down. It is found first by the look at all that waits there, as that of another program, and then by its order:
// it is ours, and can be taken back (675). And one that the server does not let go stays where it is when it is deleted: else nobody could see that it may still be sent (677)
static void held_and_found(void) {
    WAIT(settled(), 20);
    const int calls = LOCKED(S.max_calls);
    for (int way = 0; way < 2; way++) {
        const int temp = 6160 + way;
        const char *subject = way ? "Not let go" : "Found there";
        LOCKED((S.later = true, S.max_calls = 16, S.held = 0, S.held_off = false));
        again();
        WAIT(settled(), 20);
        if (!way) LOCKED((S.lose_answer = S.half_done = true, S.sub_late = 1));
        Draft *d = xcalloc(1, sizeof *d);
        d->id = temp; d->account = id; d->plain = true; d->send_at = time(NULL) + 7200;
        d->subject = xstrdup(subject); d->text = xstrdup("x");
        vec_push(&d->to, ((Addr){NULL, xstrdup("you@x.ge")}));
        Op *o = op_new(OP_SEND, id);
        o->draft = d; o->temp = temp; o->name = xstrdup("later");
        engine_push(o);
        WAIT(LOCKED(S.held), 20);
        char jid[20], note[60], *is = NULL;
        snprintf(jid, sizeof jid, "e%d", LOCKED(letter_there(subject)->id)); snprintf(note, sizeof note, "op-held/%d/%s", id, jid);
        for (int i = 0; i < 150 && !is; i++) { if (i % 10 == 0) engine_sync(); wait_ms(100); is = engine_load_blob(note); }
        char number[30];
        snprintf(number, sizeof number, "\"temp\":%d", temp);
        CHECK((is && strstr(is, number)) || (printf("    %s: the note says %s\n", subject, is ? is : "nothing"), false));
        free(is);
        WAIT(settled(), 20);
        M.failed = M.sent_ok = M.sent_bad = 0, *M.why = 0;
        if (way) {
            LOCKED(S.holds_on = true);
            WAIT(model_find(id, jid), 20);
            o = on_mail(OP_DESTROY, jid);
            op_word(o, &o->remove, &o->n_remove, "inbox");
            o->whose++;
            engine_push(o);
            WAIT(M.failed, 20);
            WAIT(settled(), 20);
            is = engine_load_blob(note);
            CHECK((is && !M.sent_ok && !M.sent_bad && strstr(M.why, "does not let") && LOCKED(find_mail(jid) != NULL) && model_find(id, jid)) || (printf("    told %d and %d: %s; %s, %s there\n", M.failed, M.sent_bad, M.why, is ? "noted" : "not noted", LOCKED(find_mail(jid) != NULL) ? "still" : "not"), false));
            free(is);
            LOCKED(S.holds_on = false);
        }
        CHECK(engine_take_back(id, temp) == TAKEN);
        o = op_new(OP_UNSEND, id);
        o->temp = temp; o->name = xstrdup("later");
        M.failed = 0;
        engine_push(o);
        WAIT(LOCKED(S.held_off), 10);
        WAIT(settled(), 20);
        CHECK(!M.failed && LOCKED(S.held_off));
    }
    // Another program has scheduled one, and the server knows of more letters than are looked at, those that wait last of all: asked for the latest first it is found, and with none there
    // that is certain, too. A server that does not sort says neither (827)
    for (int way = 0; way < 6; way++) {
        const int sorts = way % 3, temp = 6170 + way;
        const bool one = way < 3;
        LOCKED((S.sorts = sorts, S.theirs = 2600, S.held = 0, S.held_off = false));
        char jid[20] = "", path[1200];
        if (one) {
            Draft *d = xcalloc(1, sizeof *d);
            d->id = temp; d->account = id; d->plain = true; d->send_at = time(NULL) + 7200;
            d->subject = xstrdup((const char *[]){"Beyond 0", "Beyond 1", "Beyond 2"}[way]); d->text = xstrdup("x");
            vec_push(&d->to, ((Addr){NULL, xstrdup("you@x.ge")}));
            Op *o = op_new(OP_SEND, id);
            o->draft = d; o->temp = temp; o->name = xstrdup("later");
            char *subject = xstrdup(d->subject), note[60];
            engine_push(o);
            WAIT(held_noted() && settled(), 20);
            snprintf(jid, sizeof jid, "e%d", LOCKED(letter_there(subject)->id)); snprintf(note, sizeof note, "op-held/%d/%s", id, jid);
            free(subject);
            engine_save_blob(note, NULL);
            wait_ms(50);
            char *still = engine_load_blob(note);
            CHECK(!still || (printf("    written once more: %s\n", still), false));
            free(still);
        }
        engine_stop(); model_clear(); loop_step(0);
        snprintf(path, sizeof path, "%s/mail-%d.log", dir_data(), id);
        CHECK(!unlink(path)); // nothing is known here of either
        engine_start(); engine_sync();
        WAIT(settled(), 30);
        wait_ms(300);
        if (one) { const Email *e = model_find(id, jid); CHECK((e && !!e->send_at == (sorts == 1)) || (printf("    sorts %d: %s\n", sorts, e ? "not known to be for later" : "not there"), false)); }
        else {
            CHECK(engine_take_back(id, temp) == TAKEN);
            Op *o = op_new(OP_UNSEND, id);
            o->temp = temp; o->name = xstrdup("later");
            M.failed = 0;
            engine_push(o);
            WAIT(settled(), 20);
            wait_ms(200);
            CHECK(!!M.failed == (sorts != 1) || (printf("    sorts %d: %s\n", sorts, M.why), false));
        }
        if (one) LOCKED(S.sub_gone[S.held - 1] = true);
    }
    AGAIN_WITH(S.sorts = S.theirs = 0, S.later = false, S.held = 0, S.max_calls = calls);
    WAIT(settled(), 20);
}
// A letter for later to two, and one of them is refused when its time comes: that stays with the letter, which lies in Sent (593)
static void held_not_to_all(void) {
    WAIT(settled(), 20);
    const int calls = LOCKED(S.max_calls), temp = 6150;
    LOCKED((S.later = true, S.max_calls = 16, S.held = 0, S.held_off = false));
    again();
    WAIT(settled(), 20);
    Draft *d = xcalloc(1, sizeof *d);
    d->id = temp; d->account = id; d->plain = true; d->send_at = time(NULL) + 7200;
    d->subject = xstrdup("Later to two"); d->text = xstrdup("x");
    vec_push(&d->to, ((Addr){NULL, xstrdup("you@x.ge")})); vec_push(&d->to, ((Addr){NULL, xstrdup("nobody@x.ge")}));
    Op *o = op_new(OP_SEND, id);
    o->draft = d; o->temp = temp; o->name = xstrdup("later");
    M.sent_ok = M.sent_bad = in_doubt = 0; *M.why = 0;
    memset(&in_parts, 0, sizeof in_parts);
    engine_push(o);
    WAIT(held_noted() && settled(), 20);
    CHECK(!M.sent_ok && !M.sent_bad);
    // Its time has come, says the note, and the store that says otherwise is gone
    char jid[20], note[60], is[200], path[1200];
    snprintf(jid, sizeof jid, "e%d", LOCKED(letter_there("Later to two")->id));
    snprintf(note, sizeof note, "op-held/%d/%s", id, jid);
    snprintf(is, sizeof is, "{\"id\":\"s%d\",\"temp\":%d,\"at\":%lld,\"mid\":\"%s\"}", LOCKED(S.held) - 1, temp, (long long)time(NULL), LOCKED(letter_there("Later to two"))->mid); // with the name of the letter: a time that differs would say that it is another one (611)
    engine_save_blob(note, is);
    CHECK(mail_to_disk());
    engine_stop(); model_clear(); loop_step(0);
    snprintf(path, sizeof path, "%s/mail-%d.log", dir_data(), id);
    CHECK(!unlink(path));
    LOCKED(S.held = 0);
    engine_start(); engine_sync();
    WAIT(M.sent_bad + M.sent_ok, 30);
    CHECK((!M.sent_ok && M.sent_bad == 1 && M.last_sent == temp && !in_doubt && in_parts.partly == temp && str_eq(in_parts.jid, jid) && strstr(M.why, "nobody@x.ge")) || (printf("    ok %d, bad %d, partly %d as %s: %s\n", M.sent_ok, M.sent_bad, in_parts.partly, in_parts.jid, M.why), false));
    CHECK(LOCKED(S.mail[atoi(jid + 1) - 1].in_sent && !S.mail[atoi(jid + 1) - 1].dead && !S.mail[atoi(jid + 1) - 1].draft));
    WAIT(settled() && model_find(id, jid), 20);
    AGAIN_WITH(S.later = false, S.max_calls = calls);
    WAIT(settled(), 20);
}
// An event that moves here is called back by the interface, and the worker says that a letter did not go to everybody: each takes the lock of the account and that of the orders. In one
// order both, or they could stand still for ever. lock_order.h sees that without the two meeting (676)
static void in_one_order(void) {
    WAIT(settled(), 20);
    M.sent_ok = M.sent_bad = 0;
    post(6170, "To two of them", "you@x.ge", "nobody@x.ge", false);
    WAIT(M.sent_bad, 20);
    WAIT(settled(), 20);
    LOCKED(S.down = 1000000);
    Op *o = op_new(OP_PUT, id);
    o->kind = xstrdup("CalendarEvent"); o->temp = 6171; o->json = xstrdup("{\"title\":\"Comes here\"}"); o->from = 77; o->from_jid = xstrdup("there");
    engine_push(o);
    char *was = engine_move_back(id, "CalendarEvent", "#6171", 77);
    CHECK(str_eq(was, "there"));
    free(was);
    LOCKED(S.down = 0);
    engine_sync();
    WAIT(settled(), 20);
}
// Encrypt is switched on while the file of the open draft goes up once more, for the server had forgotten it: that ends the upload, and nobody is told that the line is gone.
// And where it really breaks in the making of the draft, what lies there in the clear is found and goes (587)
static void withdraw(int temp, const char *jid);
static void withdrawn_on_the_way(void) {
    WAIT(settled(), 20);
    pthread_mutex_lock(&S.mu);
    for (int i = 0; i < S.n; i++) if (str_eq(S.mail[i].subject, "Kept draft") && !S.mail[i].dead) S.mail[i].dead = true, S.mail[i].changed = ++S.state;
    pthread_mutex_unlock(&S.mu);
    int temp = 5950, cut = 0;
    for (int when = 100; when <= 700; when += 50) {
        LOCKED((S.no_draft = "{\"type\":\"blobNotFound\",\"description\":\"BlobId not found.\"}", S.slow_file = 300));
        const int asked = LOCKED(S.requests);
        push_draft(++temp, 0, NULL, "<p>open</p>");
        wait_ms(when);
        cut += LOCKED(S.requests) - asked > 1;
        withdraw(temp, NULL);
        const char *told = NULL;
        for (double end = now_s() + .5; now_s() < end && !told;) { loop_step(.005); const Account *a = account_get(id); if (a->state != ACC_OK) told = a->error ? a->error : "?"; }
        CHECK(!told || (printf("    after %d ms: %s\n", when, told), false));
        LOCKED((S.no_draft = NULL, S.slow_file = 0));
        engine_sync();
        WAIT(settled(), 20);
        CHECK(LOCKED(on_server("Kept draft")) == 0);
    }
    CHECK(cut > 3);
    for (int when = 0; when <= 60; when += 20) {
        atomic_store(&S.slow, 60);
        LOCKED(S.lose_draft = true);
        push_draft(++temp, 0, NULL, "<p>open</p>");
        wait_ms(when);
        withdraw(temp, NULL);
        for (double end = now_s() + 1; now_s() < end;) loop_step(.01);
        engine_sync();
        WAIT(settled(), 20);
        for (int i = 0; i < 300 && LOCKED(on_server("Kept draft")); i++) engine_sync(), wait_ms(100);
        CHECK(!LOCKED(on_server("Kept draft")) || (printf("    in the clear, after %d ms\n", when), false));
        atomic_store(&S.slow, 0);
        LOCKED(S.lose_draft = false);
    }
}
// It was on the wire, and nobody has an answer: taking it back is too late, but nobody knows either that it has been sent (587)
static void unsent_in_doubt(void) {
    extern atomic_int jmap_settle;
    const int settle = atomic_exchange(&jmap_settle, 4);
    WAIT(settled(), 20);
    LOCKED((S.lose_answer = S.no_record = true));
    M.failed = 0;
    post(5980, "On the wire", "you@x.ge", NULL, false);
    WAIT(!LOCKED(S.lose_answer), 10);
    Op *o = op_new(OP_UNSEND, id);
    o->temp = 5980;
    engine_push(o);
    engine_sync();
    WAIT(M.failed, 20);
    CHECK((strstr(M.why, "cannot tell whether it arrived") && !strstr(M.why, "already been sent")) || (printf("    %s\n", M.why), false));
    WAIT(settled(), 30);
    // And a moment later: the order has ended with that, and who takes it back has not heard it yet (623)
    M.failed = 0, *M.why = 0;
    o = op_new(OP_UNSEND, id);
    o->temp = 5980;
    engine_push(o);
    engine_sync();
    WAIT(M.failed, 20);
    CHECK(strstr(M.why, "cannot tell whether it arrived") || (printf("    %s\n", M.why), false));
    WAIT(settled(), 30);
    jmap_settle = settle;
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
    // it does not go again, and the draft goes (516). Another program may have put it there as well: so to whom it went nobody can tell, and that is said
    clear_several();
    LOCKED(S.lose_import_at = 1);
    send_several(2950, 0, false);
    WAIT(LOCKED(S.imports) >= 1, 20);
    pthread_mutex_lock(&S.mu);
    for (int i = S.n; i-- > 0;) if (!S.mail[i].dead && str_eq(S.mail[i].mid, "several@x.ge")) S.mail[i].made = S.mail[i].changed = ++S.state;
    new_mail("Sealed", "several@x.ge")->made = -1;
    for (int i = 0; i < S.n_meant; i++) if (S.meant[i].temp == 2950 && !S.meant[i].part) S.meant[i].open = 0, S.meant[i].got = true; // in that life they got it
    pthread_mutex_unlock(&S.mu);
    WAIT(M.sent_ok + M.sent_bad, 30);
    WAIT(lies(false) == 1 && !lies(true), 30); // the draft a moment later
    CHECK((!M.sent_ok && in_doubt == 1 && each(0, 0, 1, 1)) || (printf("    in Sent already: ok %d, bad %d, in doubt %d, each %d: %s\n", M.sent_ok, M.sent_bad, in_doubt, each(0, 0, 1, 1), M.why), false));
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
    for (int at = 2; at <= 3; at++) { // a copy for Bcc got there twice: each has it once, and neither copy stays with their names in it
        clear_several();
        S.lose_import_at = at, S.import_twice = true;
        send_several(++temp, 0, false);
        WAIT(M.sent_ok + M.sent_bad, 30);
        WAIT(!lies(true), 20);
        CHECK(!S.import_twice && M.sent_ok == 1 && each(1, 1, 1, 1) && lies(false) == 1 && !lies(true));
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
    CHECK(!M.sent_ok && M.sent_bad == 1 && !in_doubt && in_parts.partly == temp && *in_parts.jid && strstr(M.why, "nobody@g") && each(1, 1, 0, 1) && lies(false) == 1 && !lies(true)); // it stays with the letter in Sent (593)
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
    // The finished parts cannot be written: then none of them goes (1293). With room they go; and when those files are lost after that, it is told all the same, and nothing can be sent again
    clear_several();
    jmap_pause = 60;
    S.no_record_at = 2;
    snprintf(cmd, sizeof cmd, "chmod 500 '%s'", out);
    CHECK(system(cmd) == 0);
    send_several(++temp, 0, false);
    wait_ms(4000);
    CHECK(each(0, 0, 0, 0) && !in_doubt && !M.sent_ok);
    snprintf(cmd, sizeof cmd, "chmod 700 '%s'", out);
    CHECK(system(cmd) == 0);
    WAIT(in_doubt == 1, 50);
    CHECK(each(1, 1, 1, 1) && in_parts.partly == temp && strstr(M.why, "hid@x.ge"));
    snprintf(cmd, sizeof cmd, "rm -f '%s'/*", out);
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
    // It lies on the disk, goes out, and with the last part the disk takes no more notes. Then its copy on the server is the only one who knows,
    // and the program ends before there is room again: nobody gets it twice
    for (int room = 1; room >= 0; room--) {
        clear_several();
        jmap_pause = room ? 1 : 60;
        LOCKED(S.down = 1000000);
        send_several(++temp, 0, false);
        WAIT(mail_kept(), 5);
        LOCKED((S.full_at = "den@x.ge", S.down = 0));
        engine_sync();
        WAIT(given("den@x.ge ") == 1, 20);
        WAIT(M.sent_ok, 45);
        WAIT(!engine_pending(), 5);
        CHECK((M.sent_ok == 1 && !M.sent_bad && !engine_pending() && lies(false) == 2) || (printf("    room %d: ok %d bad %d, %d wait, %d lie there\n", room, M.sent_ok, M.sent_bad, engine_pending(), lies(false)), false)); // told, but the last copy stays as a witness; of the one before the disk knows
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
    // The answer about the last one is lost, and the server has no note of it: that is not "it did not go", and what is said is not cut in its middle (681)
    M.sent_ok = 0;
    LOCKED((S.limits = 1, S.limit_only = "slow@x.ge"));
    post(964, "Half known", "you@x.ge", "slow@x.ge", false);
    WAIT(given("you@x.ge Half known;") == 1 && LOCKED(S.limits) == 0, 10);
    LOCKED(S.lose_answer = S.no_record = true);
    WAIT(M.last_sent == 964 && M.sent_bad == 1, 30);
    CHECK((!M.sent_ok && in_parts.partly == 964 && strstr(M.why, "the letter for slow@x.ge was being sent, and Fosta cannot tell whether it arrived") && strstr(M.why, "before you send it again.") && !strstr(M.why, "did not go")) || (printf("    said: %s\n", M.why), false));
    WAIT(settled(), 5);
    LOCKED(S.lose_answer = S.no_record = false);
    M.sent_bad = 0;
    // Refused as a whole, before it is taken; and one who does not exist, beside one who has to wait
    M.sent_ok = 0;
    LOCKED((S.limit_errors = 2, S.limits = 1, S.limit_only = "slow@x.ge"));
    post(962, "Both", "slow@x.ge", "nobody@x.ge", false);
    WAIT(M.last_sent == 962 && M.sent_bad == 1, 20);
    CHECK(!M.sent_ok && in_parts.partly == 962 && *in_parts.jid && strstr(M.why, "nobody@x.ge") && given("slow@x.ge Both;") == 1); // it has gone, and who has not got it stays with it (593)
    WAIT(settled(), 5);
    M.sent_bad = 0;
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
    Op *o = op_new(OP_WITHDRAW, id); op_word(o, &o->remove, &o->n_remove, "-"); // nobody goes on with it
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
// Over 256 orders of one letter each: those that are done leave the list only when half of it is done. All the while each letter is shown as the person wants it, whatever the server says of
// it meanwhile, and what somebody else changes comes all the same; at the end nothing waits
static void very_many_orders(void) {
    enum { N = 600 };
    WAIT(settled(), 40);
    Email *of[N];
    for (int i = 0; i < N; i++) { char s[40]; snprintf(s, sizeof s, "Mail %d", i + 1); of[i] = by_subject(id, s); }
    for (int round = 0; round < 3; round++) {
        const bool on = round != 1;
        for (int i = 0; i < N; i++) {
            if (!of[i]) continue;
            Op *o = on_mail(OP_KEYWORDS, of[i]->jid);
            if (on) op_word(o, &o->add, &o->n_add, "$flagged"); else op_word(o, &o->remove, &o->n_remove, "$flagged");
            of[i]->flags = on ? of[i]->flags | F_STAR : of[i]->flags & ~(u32)F_STAR;
            engine_push(o);
        }
        CHECK(engine_pending() > 256);
        int wrong = 0, most = 0, last = engine_pending();
        const double end = now_s() + 120;
        for (int turn = 0; now_s() < end && !settled(); turn++) {
            pthread_mutex_lock(&S.mu);
            for (int k = 0; k < 5; k++) { typeof(S.mail[0]) *x = &S.mail[(turn * 37 + k * 11) % N]; if (!x->dead) x->seen = !x->seen, x->changed = ++S.state; }
            pthread_mutex_unlock(&S.mu);
            if (turn % 4 == 0) engine_sync();
            loop_step(.01);
            for (int i = 0; i < N; i++) wrong += of[i] && !(of[i]->flags & F_STAR) == on;
            most = MAX(most, last - engine_pending()), last = engine_pending();
        }
        CHECK(settled() && !engine_pending());
        CHECK(!wrong || (printf("    round %d: %d times one was shown otherwise\n", round, wrong), false));
        engine_sync();
        #define ALL_AS_THERE ({ int n_ = 0; for (int i = 0; i < N; i++) n_ += of[i] && (LOCKED(S.mail[i].flagged) != on || !(of[i]->flags & F_SEEN) == LOCKED(S.mail[i].seen)); !n_; })
        WAIT(ALL_AS_THERE, 20);
    }
}
static bool unmeasured; // then nobody says "good"
static double instructions(void) { // of this thread; -1: they cannot be counted here
    static int fd = -2;
    struct perf_event_attr a = {.type = PERF_TYPE_HARDWARE, .size = sizeof a, .config = PERF_COUNT_HW_INSTRUCTIONS, .exclude_kernel = 1, .exclude_hv = 1};
    u64 v = 0;
    if (fd == -2) fd = (int)syscall(SYS_perf_event_open, &a, 0, -1, -1, 0);
    return fd >= 0 && read(fd, &v, sizeof v) == sizeof v ? (double)v : -1;
}
static double step_most; // the processor time of the longest turn of the loop
static void step_timed(void) {
    struct timespec a, b;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &a);
    loop_step(.002);
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &b);
    step_most = MAX(step_most, (double)(b.tv_sec - a.tv_sec) + (double)(b.tv_nsec - a.tv_nsec) * 1e-9);
}
// An address book is brought in, taken back before the server has heard of it, brought in again, and the program is started again: the window goes on all the while, and everybody is shown
static void book_on_its_way(void) {
#ifdef __SANITIZE_ADDRESS__
    enum { N = 2000, EACH = 60000 }; // the made-up model goes through all of them for each, and that ten times as slowly. EACH: what the sanitizers look at counts as well, nine times as much as the work itself
#else
    enum { N = 20000, EACH = 20000 };
#endif
    S.objects = S.no_events = S.exact = true;
    S.max_calls = 16;
    id = engine_add_account("me@x.ge", "Me", "https://api.x.ge/session", "me", "pw", false);
    WAIT(settled(), 40);
    Op **all = xmalloc(N * sizeof *all);
    for (int round = 0; round < 3; round++) { // 1: and all of them go again
        LOCKED(S.down = 1000000);
        for (int i = 0; i < N; i++) {
            Op *o = all[i] = op_new(round == 1 ? OP_DEL : OP_PUT, id);
            o->kind = xstrdup("ContactCard");
            if (round == 1) { char ref[16]; snprintf(ref, sizeof ref, "#%d", 20000 + N - 1 - i); op_id(o, &o->jids, &o->n, id, ref); continue; }
            o->temp = 20000 + round * N + i;
            Buf b = {0};
            buf_fmt(&b, "{\"@type\":\"Card\",\"uid\":\"u-way%d-%d\",\"name\":{\"full\":\"Way %d\"},\"emails\":{\"e1\":{\"address\":\"w%d@x.ge\"}}}", round, i, i, i);
            o->json = b.p;
        }
        engine_push_all(all, N);
        if (round != 1) continue;
        LOCKED(S.down = 0);
        engine_sync();
        step_most = 0;
        const double from = instructions();
        for (const double end = now_s() + 150; now_s() < end && !settled();) step_timed();
        const double each = (instructions() - from) / (2 * N); // what the end of one costs the window, however many stand beside it
        if (from >= 0) printf("  the end of each: %.0f instructions\n", each); else unmeasured = true, puts("  NOT MEASURED: the instructions cannot be counted here");
        CHECK(from < 0 || each < EACH); // 3,000 as it is; with all the others moved up each time it is a hundred times that
        printf("  the longest step while %d orders that have been taken back are thrown away: %.0f ms\n", 2 * N, step_most * 1e3);
        CHECK(settled() && LOCKED(S.n_obj) <= 1);
        CHECK(step_most < 1);
    }
    free(all);
    for (int i = 0; i < N; i++) { // and what became of as many in the weeks before: that is kept for 60 days
        char key[60], is[60];
        snprintf(key, sizeof key, "op-ref/%d/#%d", id, 100000 + i), snprintf(is, sizeof is, "%lld c-was%d", (long long)time(NULL), i);
        jmap_db_put(jmap_ops_db(), key, is, strlen(is));
    }
    engine_stop(); model_clear(); loop_step(0); engine_start();
    step_most = 0;
    for (const double end = now_s() + 150; now_s() < end && !(contact_count() >= N && account_get(id) && engine_pending() >= N);) step_timed();
    printf("  the longest step of a start with %d orders: %.0f ms\n", N, step_most * 1e3);
    CHECK((contact_count() >= N && engine_pending() >= N) || (printf("    %d here, %d on their way, %d failed: %s\n", contact_count(), engine_pending(), M.failed, M.why), false));
    CHECK(step_most < 1); // it was five seconds, and nothing here may take the square of their number
}
// An address book is brought in, and taken back while the server loses one of the orders, or does it when nobody waits for the answer any more; and another one may come behind it. At the end
// there is nobody of the first at the server or here, and of the second everybody once
static int cards_named(const char *of) { char q[40]; snprintf(q, sizeof q, "\"%s ", of); int n = 0; pthread_mutex_lock(&S.mu); for (int i = 0; i < S.n_obj; i++) n += !S.obj[i].dead && strstr(S.obj[i].json, q); pthread_mutex_unlock(&S.mu); return n; }
static int here_named(const char *of) { int n = 0; for (int i = 0; i < M.contacts.n; i++) n += M.contacts.v[i]->name && strstr(M.contacts.v[i]->name, of) != NULL; return n; }
enum { LATE_N = 4 };
static int late_temp = 30000;
static int cards_go(const char *of, const char *uid) { // the number of the first
    Op *all[LATE_N];
    const int first = late_temp + 1;
    for (int i = 0; i < LATE_N; i++) {
        all[i] = op_new(OP_PUT, id), all[i]->kind = xstrdup("ContactCard"), all[i]->temp = ++late_temp;
        Buf b = {0};
        buf_fmt(&b, "{\"@type\":\"Card\",\"uid\":\"u-%s%d\",\"name\":{\"full\":\"%s %d\"}}", uid, i, of, i);
        all[i]->json = b.p;
    }
    engine_push_all(all, LATE_N);
    return first;
}
static void cards_back(int first, const char *of) { // as Undo does it: the last one first, by the name that each has by now
    Op *all[LATE_N];
    for (int i = LATE_N; i-- > 0;) {
        char ref[24], name[40];
        snprintf(ref, sizeof ref, "#%d", first + i), snprintf(name, sizeof name, "%s %d", of, i);
        const Contact *c = contact_named(name);
        Op *o = all[LATE_N - 1 - i] = op_new(OP_DEL, id);
        o->kind = xstrdup("ContactCard");
        op_id(o, &o->jids, &o->n, id, c ? c->jid : ref);
    }
    engine_push_all(all, LATE_N);
}
static bool late_one(int how, bool destroy, int nth, int after, bool one_uid, int when, int second) { // when: taken back 0: at once, 1: as soon as the order is lost, 2: when all is quiet. second: 1: another file, 2: the same once more
    char of[2][30], uid[2][30];
    static int round;
    round++;
    for (int i = 0; i < 2; i++) snprintf(of[i], sizeof of[i], "Late%d%c", round, 'a' + i), snprintf(uid[i], sizeof uid[i], "late%d%c-", round, second == 2 ? 'a' : 'a' + i);
    M.failed = 0;
    LOCKED((S.card.how = how, S.card.destroy = destroy, S.card.nth = nth, S.card.after = after, S.card.times = after, S.card.one_uid = one_uid, 0));
    const int first = cards_go(of[0], uid[0]);
    if (when == 1 && !destroy) for (double end = now_s() + 5; now_s() < end && LOCKED(S.card.how);) loop_step(.002);
    if (when == 2) WAIT(settled(), 60);
    cards_back(first, of[0]);
    if (second) { if (when == 1) for (double end = now_s() + 1; now_s() < end && LOCKED(S.card.how);) loop_step(.002); cards_go(of[1], uid[1]); }
    for (double end = now_s() + 90; now_s() < end && !settled();) engine_sync(), wait_ms(20);
    for (int i = 0; i < 12 && (i < 3 || LOCKED(S.card.late != NULL)); i++) engine_sync(), wait_ms(60);
    WAIT(settled(), 60);
    // They come here with the next sync, and on a busy machine that is later than three short waits: it is waited for them, and not for a time
    for (double end = now_s() + 20; now_s() < end && (here_named(of[0]) || here_named(of[1]) != (second ? LATE_N : 0));) engine_sync(), wait_ms(20);
    const int there[2] = {cards_named(of[0]), cards_named(of[1])}, here[2] = {here_named(of[0]), here_named(of[1])}, want = second ? LATE_N : 0;
    const bool good = !there[0] && there[1] == want && !here[0] && here[1] == want && !M.failed;
    if (!good) printf("    how %d, %s %d, after %d, one uid %d, taken back %d, second %d: of the first %d there, %d here; of the second %d there, %d here; %d failed\n", how, destroy ? "deleting" : "making", nth, after, one_uid, when, second, there[0], here[0], there[1], here[1], M.failed);
    LOCKED((S.card.how = 0, free(S.card.late), S.card.late = NULL, 0));
    for (int i = 0; !good && i < S.n_obj; i++) LOCKED(S.obj[i].dead = true); // and on with the next one
    if (!good) engine_sync(), wait_ms(100);
    return good;
}
// The program is killed after each write while the server makes four contacts or events. At the next start, before the server can be asked, each stands here once: those that lie in our store
// already do not stand beside the order that made them. And in the end each is there once, here and at the server
static int titled(const char *of) { int n = 0; for (int i = 0; i < M.events.n; i++) n += M.events.v[i]->title && strstr(M.events.v[i]->title, of) != NULL; return n; }
static bool known_by(const char *uid) { // as by_uid in people.c asks
    bool is = false;
    for (int now = 0; now < 2; now++) {
        char *jid = engine_by_uid(id, uid, now);
        for (int i = 0; jid && i < M.contacts.n; i++) is |= str_eq(M.contacts.v[i]->jid, jid);
        free(jid);
    }
    return is;
}
static void once_after_a_kill(int by_page) { // 2: and who asks again hears no more
    enum { N = 4 };
    LOCKED((S.by_page = by_page, S.unmoved = by_page == 2, jmap_set_free(&S.asked_since), 0));
    int twice = 0, lost = 0, kills = 0, missed = 0;
    for (int events = 0; events < 3; events++) for (int again = 0; again < (by_page ? 1 : 2); again++) for (int k = 1, whole = 0; k < (again ? 14 : 400) && !whole; k++) {
        char of[30], q[40];
        snprintf(of, sizeof of, "Killed%d%d%d%c", by_page, again, k, "cef"[events]), snprintf(q, sizeof q, "\"%s ", of);
        WAIT(settled(), 60);
        Op *all[N];
        char *text[N];
        for (int i = 0; i < N; i++) {
            all[i] = op_new(OP_PUT, id), all[i]->kind = xstrdup(events ? "CalendarEvent" : "ContactCard"), all[i]->temp = ++late_temp, all[i]->fresh = events == 1; // 2: from a file, with a uid of its own
            Buf b = {0};
            if (events) buf_fmt(&b, "{\"@type\":\"Event\",\"uid\":\"%s%d\",\"title\":\"%s %d\",\"start\":\"2027-01-01T10:00:00\",\"duration\":\"PT1H\"%s}", of, i, of, i, events == 2 ? ",\"calendarIds\":{\"home\":true}" : "");
            else buf_fmt(&b, "{\"@type\":\"Card\",\"uid\":\"%s%d\",\"name\":{\"full\":\"%s %d\"}}", of, i, of, i);
            all[i]->json = b.p, text[i] = xstrdup(b.p);
        }
        if (events == 2) LOCKED(({ // their originals lie in another calendar, and are other events
            for (int i = 0; i < N; i++) {
                typeof(S.obj[0]) *n = &S.obj[S.n_obj++];
                Buf b = {0};
                snprintf(n->account, 4, "A"), snprintf(n->kind, 16, "CalendarEvent"), snprintf(n->id, 12, "o%d", S.n_obj);
                buf_fmt(&b, "{\"uid\":\"%s%d\",\"title\":\"Original\",\"start\":\"2027-01-01T10:00:00\",\"duration\":\"PT1H\",\"calendarIds\":{\"second\":true}}", of, i), n->json = b.p;
            }
            0; }));
        engine_push_all(all, N);
        mail_to_disk(); // the orders are safe; from here on
        writes_are(k);
        for (double end = now_s() + 20; now_s() < end && !dead() && !settled();) engine_sync(), loop_step(.002);
        whole = !dead();
        writes_are(0);
        LOCKED(S.down = 1000000);
        engine_stop(); model_clear(); loop_step(0);
        writes_are(-1);
        engine_start();
        WAIT((events ? titled(of) : here_named(of)) >= N, 20); // they are shown, however busy this machine is
        if (!again) wait_ms(150);
        if (again) { // Undo, and Redo under the same uid, while the first orders still wait
            Op *back[N], *more[N];
            for (int i = 0; i < N; i++) {
                char title[40], temp[24], *jid = NULL;
                snprintf(title, sizeof title, "%s %d", of, i), snprintf(temp, sizeof temp, "#%d", late_temp + 1);
                for (int e = 0; events && e < M.events.n && !jid; e++) if (str_eq(M.events.v[e]->title, title)) jid = xstrdup(M.events.v[e]->jid);
                if (!events && contact_named(title)) jid = xstrdup(contact_named(title)->jid);
                CHECK(jid);
                if (events) model_event_gone(id, jid); else model_contact_gone(id, jid);
                back[i] = op_new(OP_DEL, id), back[i]->kind = xstrdup(events ? "CalendarEvent" : "ContactCard"), op_id(back[i], &back[i]->jids, &back[i]->n, id, jid);
                more[i] = op_new(OP_PUT, id), more[i]->kind = xstrdup(back[i]->kind), more[i]->temp = ++late_temp, more[i]->fresh = events == 1, more[i]->json = text[i], text[i] = NULL;
                if (events) model_event(id, temp)->title = xstrdup(title); else model_contact(id, temp)->name = xstrdup(title);
                free(jid);
            }
            engine_push_all(back, N), engine_push_all(more, N);
            mail_to_disk();
            engine_stop(); model_clear(); loop_step(0); engine_start(); // and the store shows one that two orders are to make
            WAIT((events ? titled(of) : here_named(of)) >= N, 20);
            wait_ms(150);
        }
        const int here = events ? titled(of) : here_named(of);
        LOCKED(S.down = 0);
        for (double end = now_s() + 60; now_s() < end && !settled();) { // and by his uid everybody is found at each moment: the question after an import that was cut off counts them so, and Undo asks who is still there
            static int turn;
            if (turn++ % 2) engine_sync(), loop_step(.002); else usleep(1000); // also while the engine has done something that the window has not heard of
            int found = 0;
            for (int i = 0; i < N && !events && !again; i++) {
                char uid[40];
                snprintf(uid, sizeof uid, "%s%d", of, i);
                found += known_by(uid);
            }
            if (!events && !again && found < N && !missed++) printf("    killed after write %d: by their uid %d of %d are found\n", k, found, N);
        }
        engine_sync(), wait_ms(40);
        WAIT(settled(), 60);
        const int after = events ? titled(of) : here_named(of), there = cards_named(of);
        if (here != N || after != N || there != N) printf("    %s%s, killed after write %d: %d stand there, then %d, at the server %d\n", events == 2 ? "events of a file" : events ? "events" : "contacts", again ? ", taken back and made again" : "", k, here, after, there);
        for (int i = 0; i < N; i++) free(text[i]);
        twice += here > N, lost += here < N || after != N || there != N, kills++;
    }
    printf("  killed %d times while they were made: %d times somebody stood there twice, %d times not well at the end\n", kills, twice, lost);
    CHECK(!twice && !lost && !missed);
    LOCKED((S.by_page = S.unmoved = false, 0));
}
// Somebody else writes in the very moment in which something is made or changed here, again and again. What is made is made, for nobody else has it, and once; a change is looked at anew, is never
// written over theirs, and waits in the end without being given up
static int writes(const char *of) { int n = 0; pthread_mutex_lock(&S.mu); for (int i = 0; i < S.n_obj; i++) n += !S.obj[i].dead && strstr(S.obj[i].json, of); pthread_mutex_unlock(&S.mu); return n; }
static void others_at_it(void) {
    for (int events = 0; events < 2; events++) for (int change = 0; change < 2; change++) for (int often = 0; often < 2; often++) {
        char of[30], after[40];
        snprintf(of, sizeof of, "Busy%d%d%d", events, change, often), snprintf(after, sizeof after, "%s anew", of);
        WAIT(settled(), 60);
        Op *o = op_new(OP_PUT, id);
        o->kind = xstrdup(events ? "CalendarEvent" : "ContactCard"), o->temp = ++late_temp, o->fresh = events;
        Buf b = {0};
        buf_fmt(&b, events ? "{\"@type\":\"Event\",\"uid\":\"%s\",\"title\":\"%s x\",\"start\":\"2027-01-01T10:00:00\",\"duration\":\"PT1H\"}" : "{\"@type\":\"Card\",\"uid\":\"%s\",\"name\":{\"full\":\"%s x\"}}", of, of);
        o->json = b.p;
        M.failed = 0;
        if (!change) LOCKED(S.others_write = often ? 15 : 3);
        engine_push(o);
        WAIT(settled() && writes(of) == 1, 60);
        if (change) {
            char jid[12] = "";
            pthread_mutex_lock(&S.mu);
            for (int i = 0; i < S.n_obj; i++) if (!S.obj[i].dead && strstr(S.obj[i].json, of)) snprintf(jid, sizeof jid, "%s", S.obj[i].id);
            S.others_write = often ? 1 << 30 : 5;
            pthread_mutex_unlock(&S.mu);
            Op *c = op_new(OP_PUT, id);
            c->kind = xstrdup(events ? "CalendarEvent" : "ContactCard"), op_id(c, &c->jids, &c->n, id, jid);
            b = (Buf){0};
            buf_fmt(&b, events ? "{\"title\":\"%s\"}" : "{\"name/full\":\"%s\"}", after);
            c->json = b.p;
            engine_push(c);
            if (often) {
                wait_ms(1500);
                CHECK((!writes(after) && engine_pending() == 1 && !M.failed) || (printf("    %s: written %d, waiting %d, given up %d\n", of, writes(after), engine_pending(), M.failed), false));
                LOCKED(S.others_write = 0);
            }
            for (double end = now_s() + 60; now_s() < end && !settled();) engine_sync(), wait_ms(50);
        }
        CHECK((writes(change ? after : of) == 1 && !M.failed && !LOCKED(S.others_write)) || (printf("    %s: %d there, %d said (%s), %d to come\n", of, writes(change ? after : of), M.failed, M.why, LOCKED(S.others_write)), false));
        LOCKED(S.others_write = 0);
    }
}
// The question for what is new gets no answer, or one of the words for "later": it is asked again, and nothing is read from the start for that
static void news_later(void) {
    static const char *const SAYS[] = {"", "serverFail", "serverUnavailable", "serverPartialFail", "rateLimit"};
    for (int i = 0; i < COUNT(SAYS); i++) {
        WAIT(settled(), 60);
        all_quiet(); // what is still being read from the start for the one before does not count
        LOCKED((S.changes_say = SAYS[i], S.changes_asked = S.read_whole = 0));
        for (double end = now_s() + 20; now_s() < end && LOCKED(S.changes_asked) < 2;) engine_sync(), wait_ms(50);
        wait_ms(100);
        const int asked = LOCKED(S.changes_asked), whole = LOCKED(S.read_whole);
        CHECK((asked >= 2 && !whole) || (printf("    \"%s\": asked %d times, read from the start %d times\n", SAYS[i], asked, whole), false));
        LOCKED((S.changes_say = NULL, 0)); // and this server cannot say it at all: then it is
        for (double end = now_s() + 20; now_s() < end && !LOCKED(S.read_whole);) engine_sync(), wait_ms(50);
        CHECK(LOCKED(S.read_whole));
    }
}
// The answer to a creation is lost, and then the server answers as no server should: no list where it is asked who has that uid, and no state, or a number for one. Nobody takes that for "nobody",
// nor makes or changes anything that holds for no state
static void odd_answers(void) {
    for (int way = 0; way < 5; way++) for (int events = 0; events < 2; events++) { // 3: it cannot look for a uid at all, 4: and names all that it has, and does not give them
        char of[30];
        snprintf(of, sizeof of, "Odd%d%d", way, events);
        WAIT(settled(), 60);
        LOCKED((S.unbound = 0, S.card.how = CARD_DONE_LOST, S.card.destroy = false, S.card.nth = 1, S.card.after = 0, S.card.times = 0, S.card.one_uid = false, S.ids_false = way ? 0 : 2, S.no_uid_asked = way >= 3, S.get_empty = way == 4 ? 2 : 0, 0));
        Op *o = op_new(OP_PUT, id);
        o->kind = xstrdup(events ? "CalendarEvent" : "ContactCard"), o->temp = ++late_temp, o->fresh = events;
        Buf b = {0};
        buf_fmt(&b, events ? "{\"@type\":\"Event\",\"uid\":\"%s\",\"title\":\"%s x\",\"start\":\"2027-01-01T10:00:00\",\"duration\":\"PT1H\"}" : "{\"@type\":\"Card\",\"uid\":\"%s\",\"name\":{\"full\":\"%s x\"}}", of, of);
        o->json = b.p;
        if (way == 1 || way == 2) LOCKED(S.no_state = way == 1 ? 3 : -3);
        engine_push(o);
        for (double end = now_s() + 60; now_s() < end && !settled();) engine_sync(), wait_ms(10);
        WAIT(settled(), 30);
        engine_sync(), wait_ms(50);
        const int there = cards_named(of), here = events ? titled(of) : here_named(of), unbound = LOCKED(S.unbound);
        CHECK((there == 1 && here == 1 && !unbound) || (printf("    way %d, %s: %d at the server, %d here; %d changed for no state; %d failed\n", way, events ? "event" : "contact", there, here, unbound, M.failed), false));
        LOCKED((S.ids_false = S.no_state = 0, S.no_uid_asked = false, S.get_empty = 0, S.card.how = 0, 0));
    }
}
// Two cards at the server with one uid. One is deleted, and comes back under it while the answer is lost: the other one is not taken for him, whatever the server can say about the time in between
static void one_uid_twice(void) {
    for (int way = 0; way < 4; way++) { // 1: pages of changes, 2: it cannot look for a uid, 3: the run ends before the answer
        char of[30];
        snprintf(of, sizeof of, "Twins%d", way);
        WAIT(settled(), 60);
        LOCKED((S.by_page = way == 1, S.no_uid_asked = way == 2, 0));
        for (int k = 0; k < 2; k++) LOCKED(({ typeof(S.obj[0]) *n = &S.obj[S.n_obj++]; snprintf(n->account, 4, "A"), snprintf(n->kind, 16, "ContactCard"), snprintf(n->id, 12, "o%d", S.n_obj); Buf b = {0}; buf_fmt(&b, "{\"uid\":\"%s\",\"name\":{\"full\":\"%s %d\"}}", of, of, k); n->json = b.p; 0; }));
        for (double end = now_s() + 30; now_s() < end && here_named(of) < 2;) engine_sync(), wait_ms(20);
        CHECK(here_named(of) == 2);
        char name[40];
        snprintf(name, sizeof name, "%s 0", of);
        Op *o = op_new(OP_DEL, id);
        o->kind = xstrdup("ContactCard"), op_id(o, &o->jids, &o->n, id, contact_named(name) ? contact_named(name)->jid : "none");
        engine_push(o);
        for (double end = now_s() + 30; now_s() < end && (!settled() || here_named(of) != 1);) engine_sync(), wait_ms(20);
        LOCKED((S.card.how = CARD_DONE_LOST, S.card.destroy = false, S.card.nth = 1, S.card.times = 0, S.card.one_uid = false, 0));
        o = op_new(OP_PUT, id);
        Buf b = {0};
        buf_fmt(&b, "{\"@type\":\"Card\",\"uid\":\"%s\",\"name\":{\"full\":\"%s\"}}", of, name);
        o->kind = xstrdup("ContactCard"), o->temp = ++late_temp, o->json = b.p;
        engine_push(o);
        if (way == 3) {
            mail_to_disk();
            for (double end = now_s() + 10; now_s() < end && LOCKED(S.card.how);) usleep(200);
            engine_stop(); model_clear(); loop_step(0); engine_start();
        }
        for (double end = now_s() + 60; now_s() < end && !settled();) engine_sync(), wait_ms(20);
        for (double end = now_s() + 20; now_s() < end && here_named(of) != 2;) engine_sync(), wait_ms(20);
        const int there = cards_named(of), here = here_named(of);
        CHECK(contact_named(name) && str_eq(M.made_jid, contact_named(name)->jid)); // and the order says that it is he, not the other one: the next Undo is about that one
        CHECK((there == 2 && here == 2 && contact_named(name)) || (printf("    way %d: %d at the server, %d here, he is %s\n", way, there, here, contact_named(name) ? "here" : "gone"), false));
        LOCKED((S.by_page = S.no_uid_asked = false, S.card.how = 0, 0));
    }
}
// The answer to a creation is lost, and the card comes with the sync before its order can ask. Then the server cannot look for a uid, and who asks what was made since the first try hears that
// there is more, under the state that he has already: that is not "nothing", and the card is not made once more
static void more_without_end(void) {
    extern atomic_int jmap_busy;
    const int patience = jmap_busy;
    jmap_busy = 8;
    WAIT(settled(), 60);
    LOCKED((S.by_page = S.unmoved = true, jmap_set_free(&S.asked_since), 0));
    engine_sync(), wait_ms(200);
    LOCKED((S.uid_fails = true, S.card.how = CARD_DONE_LOST, S.card.destroy = false, S.card.nth = 1, S.card.times = 0, S.card.one_uid = false, 0));
    Op *o = op_new(OP_PUT, id);
    o->kind = xstrdup("ContactCard"), o->temp = ++late_temp, o->json = xstrdup("{\"@type\":\"Card\",\"uid\":\"endless\",\"name\":{\"full\":\"Endless x\"}}");
    engine_push(o);
    WAIT(!LOCKED(S.card.how), 20);
    char asked[40];
    LOCKED(snprintf(asked, sizeof asked, "ContactCard o%d", S.n_obj + S.obj_moves - 1));
    for (double end = now_s() + 20; now_s() < end && !LOCKED(jmap_set_has(&S.asked_since, asked));) engine_sync(), wait_ms(20);
    CHECK(LOCKED(jmap_set_has(&S.asked_since, asked)) || (printf("    %s: %d asked, n %d moves %d, how %d\n", asked, S.asked_since.n, S.n_obj, S.obj_moves, S.card.how), false)); // the sync has asked, and so it is known here
    wait_ms(200);
    LOCKED((S.uid_fails = false, S.no_uid_asked = true, 0));
    for (double end = now_s() + 60; now_s() < end && !settled();) engine_sync(), wait_ms(20);
    WAIT(settled(), 60);
    const int there = cards_named("Endless");
    CHECK(there == 1 || (printf("    %d at the server\n", there), false));
    LOCKED((S.by_page = S.unmoved = S.no_uid_asked = false, 0));
    jmap_busy = patience;
}
static void cards_late(void) {
    extern atomic_int jmap_poll;
    jmap_poll = 1;
    S.objects = S.no_events = S.exact = true;
    S.max_calls = 16;
    id = engine_add_account("me@x.ge", "Me", "https://api.x.ge/session", "me", "pw", false);
    WAIT(settled(), 40);
    more_without_end(); others_at_it(); news_later(); odd_answers(); one_uid_twice();
    once_after_a_kill(0); once_after_a_kill(1); once_after_a_kill(2);
    if (getenv("KILLED_ONLY")) return;
    extern atomic_int jmap_busy;
    const int busy = getenv("LATE_BUSY") ? atoi(getenv("LATE_BUSY")) : 5, patience = jmap_busy;
    if (busy > 5) jmap_busy = 40; // after six times the order steps aside, for a quarter of this at most, and is not given up meanwhile (1179)
    int wrong = 0, all = 0;
    for (int one_uid = 0; one_uid < 2; one_uid++) for (int how = 1; how < CARD_HOWS; how++) for (int destroy = 0; destroy < 2; destroy++) for (int nth = 1; nth <= LATE_N; nth += 2)
        for (int after = 1; after <= (how == CARD_LATE ? 7 : how == CARD_BUSY ? busy : 1); after += how == CARD_LATE ? 2 : busy - 1) for (int when = 0; when < 3; when++) for (int second = 0; second < 3; second++) {
            static int way;
            if (getenv("LATE_SECOND") && atoi(getenv("LATE_SECOND")) != second) continue;
            if (getenv("LATE_HOW") ? atoi(getenv("LATE_HOW")) != how : ++way % 7 != 3 && !getenv("LATE_ALL")) continue; // LATE_ALL=1: all 648, twelve minutes
            all++, wrong += !late_one(how, destroy, nth, after, one_uid, when, second);
        }
    // Busy for longer, and the same people once more: those of the second time may not go past the order that deletes the first ones, or they are deleted with them
    jmap_busy = 40;
    for (int destroy = 0; destroy < 2 && !getenv("LATE_HOW"); destroy++) all++, wrong += !late_one(CARD_BUSY, destroy, 1, 8, true, 0, 2);
    printf("  %d ways, %d wrong\n", all, wrong);
    jmap_busy = patience;
    CHECK(!wrong);
}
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
    Op *o = op_new(OP_WITHDRAW, id); op_word(o, &o->remove, &o->n_remove, "-"); // nobody goes on with it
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
    // The same draft is named twice in the order: it goes, and nobody hears that it does not
    {
        M.failed = 0;
        LOCKED(({ SMail *m = new_mail("Kept draft", "twice@x.ge"); m->draft = m->filed = true; m; }));
        char twice_[20];
        snprintf(twice_, sizeof twice_, "e%d", LOCKED(S.n));
        Op *o = op_new(OP_WITHDRAW, id); op_word(o, &o->remove, &o->n_remove, "-");
        for (int i = 0; i < 2; i++) op_id(o, &o->jids, &o->n, id, twice_);
        LOCKED(S.twice_named = 0);
        engine_push(o);
        WAIT(LOCKED(on_server("Kept draft")) == 0 && settled(), 15);
        CHECK(!M.failed && !LOCKED(S.twice_named));
    }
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
    Op *o = op_new(OP_WITHDRAW, id); op_word(o, &o->remove, &o->n_remove, "-"); // nobody goes on with it
    o->temp = temp; o->draft_id = 0;
    o->name = xstrdup(mark);
    engine_push(o);
}
// Encrypt is switched on, or Undo pressed, while a letter is on its way, and the server answers that it has forgotten its file. Neither the file nor the words go a
// second time (583). Each once without that as well: then they do go again
static void never_again(void) {
    enum { FROM_DISK, FROM_VERSION, SENT, WAYS };
    WAIT(settled(), 20);
    LOCKED(S.files_go = true);
    char path[300], mark[30];
    snprintf(path, sizeof path, "%s/again", getenv("HOME"));
    CHECK(write_file(path, "paper", 5, 0600));
    int temp = 58300;
    for (int way = 0; way < WAYS; way++) for (int off = 0; off < 2; off++) {
        snprintf(mark, sizeof mark, "0123456789abcdef0583%04x", way * 2 + off);
        char was[20], subject[30];
        snprintf(was, sizeof was, "f%d", LOCKED(({ SMail *m = new_mail("Old version", "older@x.ge"); m->dead = m->filed = true; m->id; })));
        snprintf(subject, sizeof subject, "Once %d %d", way, off);
        if (way == FROM_VERSION) LOCKED(({ char at[80]; snprintf(at, sizeof at, "%s.%x.0badcafe@x.ge", mark, 8); SMail *m = new_mail(subject, at); m->draft = m->filed = true; 0; }));
        atomic_store(&no_answer, true);
        const int ups = LOCKED(S.uploads), made = LOCKED(S.created);
        Draft *d = xcalloc(1, sizeof *d);
        d->id = ++temp; d->account = id; d->mark = xstrdup(mark); d->subject = xstrdup(subject); d->text = xstrdup("in the open"); d->plain = true;
        vec_push(&d->to, ((Addr){NULL, xstrdup("you@x.ge")}));
        vec_push(&d->files, ((OutFile){.name = xstrdup("a.txt"), .type = xstrdup("text/plain"), .size = 5, .blob = xstrdup(was), .mark = xstrdup(MARK_A), .path = way == FROM_VERSION ? NULL : xstrdup(path), .stamp = way == FROM_VERSION ? 0 : draft_stamp(path)}));
        Op *o = op_new(way == SENT ? OP_SEND : OP_DRAFT, id);
        o->draft = d; o->temp = temp;
        engine_push(o);
        WAIT(atomic_load(&creating), 10); // it is with the server, which has not answered yet
        if (off && way == SENT) {
            CHECK(engine_take_back(id, temp) == TAKEN);
            o = op_new(OP_UNSEND, id);
            o->temp = temp;
            engine_push(o);
        } else if (off) engine_sealed(mark), withdraw_marked(temp, mark);
        atomic_store(&no_answer, false);
        WAIT(settled(), 20);
        wait_ms(100);
        const int up = LOCKED(S.uploads) - ups, more = LOCKED(S.created) - made;
        CHECK((up == (!off && way != FROM_VERSION) && more == !off) || (printf("    way %d, %s: %d files went up again, %d letters were made\n", way, off ? "taken back" : "left", up, more), false));
        if (!off) withdraw_marked(++temp, mark);
        WAIT(settled(), 20);
    }
    // The program ended between the word that it is encrypted and the order to take the open draft back. At the next start that order is given, also when no copy of
    // the letter is left whose composer could do it: the draft does not go out, what lies on the server of it goes, and nothing waits for good (583)
    for (int gone = 0; gone < 2; gone++) {
        const int others = LOCKED(on_server("Refused"));
        snprintf(mark, sizeof mark, "0123456789abcdef0583ff%02x", gone);
        version_there(mark, jmap_key_now());
        CHECK(LOCKED(on_server("Refused")) == others + 1);
        LOCKED(S.down = 1000000);
        push_named(++temp, mark, NULL, "<p>in the open</p>");
        wait_ms(50);
        engine_sealed(mark);
        again();
        const int made = LOCKED(S.created);
        if (!gone) withdraw_marked(++temp, mark); // its composer
        LOCKED(S.down = 0);
        engine_sync();
        WAIT(settled(), 20);
        CHECK(LOCKED(S.created) == made && LOCKED(on_server("Refused")) == others);
        again();
        WAIT(settled(), 20);
        CHECK(LOCKED(S.created) == made && LOCKED(on_server("Refused")) == others);
    }
    LOCKED(S.files_go = false);
    unlink(path);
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
    jmap_poll = NEVER;
    again(); // a look that was set for in a second would still come, whenever the machine has time for it
    WAIT(settled() && team(), 10);
    int shared = 0;
    for (int i = 0; i < account_count(); i++) if (account_at(i)->parent) shared = account_at(i)->id;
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
    // Somebody has deleted all the letters there. That is no other mailbox, and what is asked of it is done
    WAIT(settled(), 20);
    LOCKED((S.b_empty = true, S.lines++));
    const int asked_ = LOCKED(S.boxes_made);
    Op *o = op_new(OP_BOX_NEW, shared);
    o->name = xstrdup("In the empty one"); o->temp = 7777;
    engine_push(o);
    WAIT(engine_pending() == 0, 20);
    CHECK((LOCKED(S.boxes_made) == asked_ + 1 && box_role(shared, ROLE_INBOX)) || (printf("    the letters of a shared account are deleted: %d came there, told: %s\n", LOCKED(S.boxes_made) - asked_, M.why), false)); // this server makes none for anybody
    LOCKED(S.b_empty = false);
    LOCKED(S.denies = "MET"); // and no longer
    engine_sync();
    WAIT(!LETTERS && !box_role(shared, ROLE_INBOX), 5);
    CHECK(THEIRS(state) == ACC_OK);
    // The same while their letters are being counted: nothing is left to count, and nobody runs in a circle for that (909)
    LOCKED((S.denies = "A", S.count_more = 3, S.deny_count = 2));
    engine_sync();
    WAIT(LETTERS > 0, 5);
    for (double end = now_s() + 30; LOCKED(S.deny_count) && now_s() < end;) engine_sync(), wait_ms(500);
    WAIT(!LOCKED(S.deny_count) && !LETTERS && THEIRS(state) == ACC_OK, 30);
    engine_sync(); // as each look for new mail does
    wait_ms(1000);
    struct timespec from, to;
    clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &from);
    wait_ms(2000);
    clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &to);
    const double busy = (double)(to.tv_sec - from.tv_sec) + (double)(to.tv_nsec - from.tv_nsec) * 1e-9;
    CHECK(busy < 1 || (printf("    %.1f of 2 s of the processor, for nothing\n", busy), false));
    LOCKED((S.denies = NULL, S.count_more = 0));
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
    for (int i = 0; i < 40; i++) { wait_ms(100); engine_sync(); CHECK(email_count(id) >= had && M.boxes.n == boxes && M.events.n == events); }
    CHECK(!LOCKED(S.boxes_made));
    LOCKED(S.empties = false);
    WAIT(by_subject(id, "While it was empty") && by_subject(id, "Sent into nothing") && settled(), 60);
    CHECK((M.sent_ok == 1 && !M.sent_bad && !M.failed && LOCKED(find_mail(jid)->flagged) && email_count(id) >= had + 2 && M.boxes.n == boxes) || (printf("    sent %d, refused %d, told %d: %s\n", M.sent_ok, M.sent_bad, M.failed, M.refused), false));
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
    static const char *const SEALED = "5ea1ed445566778899aabbcc"; // one of its own: the letter has a new mark from then on, and nothing open is saved under the old one
    CHECK(!engine_was_sealed(SEALED));
    engine_sealed(SEALED);
    again();
    WAIT(engine_was_sealed(SEALED), 5);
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
    watched.temp = ++temp; watched.n = 0; *watched.why = 0; // of this order: those before it look once more, 5 and 20 seconds later, and may find them too (1222)
    withdraw_marked(temp, MARK);
    WAIT(!engine_withdrawing(temp), 40);
    WAIT(watched.n, 10); // it comes with the next turn of the loop
    CHECK(LOCKED(on_server("Marked")) == others + 2); CHECK(watched.n == 1 && strstr(watched.why, "another computer"));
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
    Op *w = op_new(OP_WITHDRAW, id); op_word(w, &w->remove, &w->n_remove, "-"); // nobody goes on with it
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
    watched.temp = ++temp; watched.n = 0; *watched.why = 0;
    withdraw_marked(temp, line); // Encrypt: all of this line leaves the server; of the version nobody has read the person is told
    WAIT(!engine_withdrawing(temp), 40);
    WAIT(watched.n, 10);
    CHECK(LOCKED(on_server("Marked")) == left + 1 && watched.n == 1 && strstr(watched.why, "Another version of this letter"));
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
    // Shared before this program knew of that, or by another one: the sign comes although nothing is new there, and stands there at once after the next start
    CHECK(!cal_named("Home")->shared);
    LOCKED((S.people = true, home_in("b"), 0));
    again();
    WAIT(settled() && cal_named("Home") && cal_named("Home")->shared, 10);
    CHECK(!cal_named("Theirs")->shared);
    LOCKED(S.down = 1000000);
    again();
    WAIT(cal_named("Home"), 10);
    CHECK(cal_named("Home")->shared && !cal_named("Theirs")->shared);
    LOCKED((S.down = 0, PP.n = 0, S.looks_state++, 0));
    engine_sync();
    WAIT(settled() && !cal_named("Home")->shared, 20);
    LOCKED((S.people = false, 0));
    LOCKED((S.looks = false, 0));
    again();
    WAIT(settled(), 10);
}
// ── Sharing ─────────────────────────────────────────────────────
#ifndef SHARE_SEEDS
#define SHARE_SEEDS 300
#endif
static struct { int calls, n; bool unsure, list, meant; char id[40], email[80], why[600]; Principal *found, *v[24]; int may[24], fit, most; bool renames; } heard_; // fit: so many may be meant // meant: who that is has to be confirmed first
static void on_share(const Shares *s, const char *err, void *user) {
    (void)user;
    heard_.calls++;
    heard_.unsure = s && s->unsure;
    heard_.list = s && !s->found && !s->unsure, heard_.meant = false, heard_.n = s && !s->found ? s->n : -1;
    principal_drop(heard_.found);
    heard_.found = s && s->found && s->n ? principal_hold(s->v[0].who) : NULL;
    heard_.fit = s && s->found ? s->n : 0, heard_.most = s ? s->most : 0, heard_.renames = s && s->renames;
    for (int i = 0; i < COUNT(heard_.v); i++) principal_drop(heard_.v[i]), heard_.v[i] = s && i < s->n ? principal_hold(s->v[i].who) : NULL, heard_.may[i] = heard_.v[i] ? s->v[i].may : -9;
    snprintf(heard_.why, sizeof heard_.why, "%s", err ? err : "");
}
static Calendar *mine_home(void) { for (int i = 0; i < cal_count(); i++) if (cal_at(i)->account == id && str_eq(cal_at(i)->name, "Home")) return cal_at(i); return NULL; } // the other account has one of this name, too
static bool gives_to(const Principal *who, int may) { if ((may & 15) == SHARE_ALL && may >= 0 && heard_.list && heard_.renames) may |= SHARE_RENAMES; const int was = heard_.calls; Principal *p = principal_hold(who); share_give(SHARE_CALENDAR, mine_home()->id, p, may, on_share, NULL); WAIT(heard_.calls == was + 1, 10); principal_drop(p); return !*heard_.why; }
static bool confirms(int may) { Principal *p = principal_hold(heard_.found); const bool yes = p && gives_to(p, may); principal_drop(p); return yes; } // the person says: that one
static bool shares_home(const char *who, int may) { // as the dialog does it; who: what is written, or the name on the server of one who is on the list. True: without an error
    int was = heard_.calls;
    if (!who || !strchr(who, '@')) {
        share_list(SHARE_CALENDAR, mine_home()->id, on_share, NULL);
        WAIT(heard_.calls == was + 1, 10);
        for (int i = 0; who && i < heard_.n; i++) if (principal_is(heard_.v[i], who)) return gives_to(heard_.v[i], may < 0 ? may : may | SHARE_THERE);
        return !who && !*heard_.why;
    }
    share_find(SHARE_CALENDAR, mine_home()->id, who, on_share, NULL);
    WAIT(heard_.calls == was + 1, 10);
    if (!heard_.found) return false;
    snprintf(heard_.email, sizeof heard_.email, "%s", principal_address(heard_.found) ? principal_address(heard_.found) : "");
    if (heard_.fit == 1 && principal_now(heard_.found) && str_ieq(heard_.email, who)) return confirms(may); // the person sees who it is, and says yes
    heard_.meant = true;
    for (int i = 0; i < 6; i++) if (principal_is(heard_.found, (const char *[]){"d", "b", "7", "B", "Z", "A"}[i])) snprintf(heard_.id, sizeof heard_.id, "%s", (const char *[]){"d", "b", "7", "B", "Z", "A"}[i]);
    return true;
}
static bool only(const char *a, const char *b) { return LOCKED(PP.n == (a != NULL) + (b != NULL) && (!a || sees_home(a)) && (!b || sees_home(b))); }
#define HOME(...) LOCKED(({ PP.n = 0; const char *who_[] = {__VA_ARGS__, NULL}; for (int i_ = 0; who_[i_]; i_++) home_in(who_[i_]); 0; }))
static int unclear_; // so many of them say only that there was something
static void told_all(int *gone, int *come, char name[40]) {
    *gone = *come = unclear_ = 0;
    const ShareNews *v[700];
    for (int n; (n = share_news(v, COUNT(v))) > 0; share_news_told(v, n)) for (int i = 0; i < n; i++) ++*(v[i]->unclear ? &unclear_ : v[i]->gone ? gone : come), snprintf(name, 40, "%s", v[i]->name ? v[i]->name : "-");
}
static Arena notes_;
static const char *note_text(int i, const char *type, const char *thing, bool come, const char *who, const char *email) { // the i-th
    Buf b = {0};
    buf_fmt(&b, "{\"id\":\"n%d\",\"created\":\"2026-12-31T10:%02d:%02dZ\",\"objectAccountId\":\"%s\",\"objectId\":\"%s\",\"objectType\":\"%s\",\"name\":\"%s\",\"changedBy\":{\"principalId\":\"%s\",\"name\":\"Team\",\"email\":\"%s\"},"
                "\"oldRights\":{\"mayReadItems\":%s,\"mayRead\":%s},\"newRights\":{\"mayReadItems\":%s,\"mayRead\":%s}}", i, i / 60 % 60, i % 60, str_eq(who, "Z") ? "B" : who, thing, type, thing, who, email, come ? "false" : "true", come ? "false" : "true", come ? "true" : "false", come ? "true" : "false");
    const char *text = arena_strndup(&notes_, b.p, b.n);
    buf_free(&b);
    return text;
}
static Mailbox *mbox_named(const char *name) { for (int i = 0; i < box_count(); i++) if (box_at(i)->account == id && str_eq(box_at(i)->name, name)) return box_at(i); return NULL; }
static void who_it_is(void) { // what makes a person, and what does not
    static const struct { const char *json; Learned from; const char *is; } SAID[] = {
        {"{\"id\":\"b\",\"email\":\"beka@x.ge\",\"name\":\"Beka\"}", LEARNED_NOW, "b"}, {"{\"id\":\"b\",\"principalId\":\"b\"}", LEARNED_NOW, "b"}, {"{\"id\":\"b\",\"email\":null,\"description\":null}", LEARNED_NOW, "b"},
        {"{\"principalId\":\"b\"}", LEARNED_NOW, NULL}, {"{\"id\":\"b\"}", LEARNED_NOTE, NULL}, {"{\"id\":\"b\",\"principalId\":\"d\"}", LEARNED_NOW, NULL}, {"{\"id\":\"b\",\"principalId\":\"d\"}", LEARNED_NOTE, NULL},
        {"{\"id\":\"b\",\"principalId\":null}", LEARNED_NOW, NULL}, {"{\"id\":\"beka@x.ge\"}", LEARNED_NOW, NULL}, {"{\"id\":\"b/d\"}", LEARNED_NOW, NULL}, {"{\"id\":\"b~1d\"}", LEARNED_NOW, NULL}, {"{\"id\":\"\"}", LEARNED_NOW, NULL},
        {"{\"id\":7}", LEARNED_NOW, NULL}, {"{\"id\":\"b\\u0000d\"}", LEARNED_NOW, NULL}, {"{\"id\":\"b\",\"id\":\"d\"}", LEARNED_NOW, NULL}, {"{\"id\":\"b\",\"email\":\"a@x.ge\",\"email\":\"b@x.ge\"}", LEARNED_NOW, NULL},
        {"{\"id\":\"b\",\"email\":[\"b@x.ge\"]}", LEARNED_NOW, NULL}, {"{\"id\":\"b\",\"email\":\"b@x.ge, d@x.ge\"}", LEARNED_NOW, NULL}, {"{\"id\":\"b\",\"email\":\"nobody\"}", LEARNED_NOW, NULL}, {"[\"b\"]", LEARNED_NOW, NULL}};
    Arena arena = {0};
    for (int i = 0; i < COUNT(SAID); i++) {
        Principal *p = principal_read(json_parse(&arena, SAID[i].json, strlen(SAID[i].json)), SAID[i].from);
        CHECK((SAID[i].is ? principal_is(p, SAID[i].is) : !p) || (printf("    %s\n", SAID[i].json), false));
        principal_drop(p);
    }
    arena_free(&arena);
}
// Whatever the server answers: nobody has more than the person gave, and nobody but the one who was shown. 300 servers, each asked some times (third round, 1, 2 and 8 at the root)
static bool was_said(const char *id_, const char *email) { for (int i = 0; i < n_said; i++) if (str_eq(said_[i].id, id_) && str_ieq(said_[i].email, email)) return true; return false; }
static void by_chance(int seeds) {
    static const char *const WRITTEN[] = {"dato@x.ge", "beka@x.ge", "second@x.ge", "seven@x.ge", "team@x.ge", "crew@x.ge", "carl@x.ge", "none@x.ge"};
    static const u32 MOST[] = {[SHARE_BUSY] = 1, [SHARE_READ] = 3, [SHARE_WRITE] = 63, [SHARE_ALL] = 255};
    int given = 0, refused = 0, asked = 0, wrong = 0;
    for (int seed = 1; seed <= seeds; seed++) {
        LOCKED(({ PP.chance = (u64)seed * 0x9E3779B97F4A7C15ull | 1; PP.honest = seed % 3; PP.hidden = seed % 4 == 3; PP.n = 0; n_said = 0; 0; }));
        for (int turn = 0; turn < 6; turn++) {
            typeof(PP) *const was = xmalloc(sizeof PP);
            LOCKED((*was = PP, 0));
            const u32 r = (u32)(seed * 31 + turn * 7);
            const int may = (int)(r / 3 % 4), calls = heard_.calls;
            Principal *to = NULL;
            bool take = false, yes = false;
            char shown[80] = "";
            if (turn % 3 < 2) { // from the field
                const char *who = WRITTEN[r % COUNT(WRITTEN)];
                share_find(SHARE_CALENDAR, mine_home()->id, who, on_share, NULL);
                WAIT(heard_.calls == calls + 1, 10);
                CHECK(LOCKED(PP.n) == was->n); // nothing has happened yet
                to = heard_.fit ? principal_hold(heard_.v[r % (u32)MIN(heard_.fit, COUNT(heard_.v))]) : NULL;
                if (to) asked += heard_.fit > 1 || !principal_now(to) || !principal_address(to) || !str_ieq(principal_address(to), who);
            } else { // of the list
                share_list(SHARE_CALENDAR, mine_home()->id, on_share, NULL);
                WAIT(heard_.calls == calls + 1, 10);
                if (heard_.list && heard_.n) to = principal_hold(heard_.v[r % (u32)heard_.n]);
                take = r / 5 % 2;
            }
            if (to) {
                snprintf(shown, sizeof shown, "%s", principal_address(to) ? principal_address(to) : "");
                yes = gives_to(to, take ? SHARE_NONE : may);
                yes ? given++ : refused++;
            }
            pthread_mutex_lock(&S.mu);
            bool good = true;
            for (int i = 0; i < PP.n; i++) {
                int before = -1;
                for (int k = 0; k < was->n; k++) if (str_eq(was->with[k], PP.with[i])) before = k;
                if (before >= 0 && was->may[before] == PP.may[i]) continue;
                good = to && !take && principal_is(to, PP.with[i]) && !(PP.may[i] & ~MOST[may]); // to the one who was shown, and no more than that
                if (*shown) good &= was_said(PP.with[i], shown); // the server said itself that these two are one
                for (int k = 0; k < COUNT(REAL) && PP.honest && *shown; k++) if (str_eq(REAL[k].id, PP.with[i])) good &= str_eq(REAL[k].email, shown);
                if (!good) printf("    seed %d, turn %d: \"%s\" has got %x, shown was \"%s\"\n", seed, turn, PP.with[i], PP.may[i], shown);
            }
            for (int k = 0; k < was->n; k++) if (!sees_home(was->with[k]) && !(take && principal_is(to, was->with[k]))) good = false, printf("    seed %d, turn %d: \"%s\" was taken out\n", seed, turn, was->with[k]);
            if (yes) { // said to be done: so it is, and the server has said so right by right
                int at = -1;
                for (int i = 0; i < PP.n; i++) if (principal_is(to, PP.with[i])) at = i;
                const bool so = !principal_is(to, PP.list_false) && (take ? at < 0 : at >= 0 && PP.may[at] == MOST[may]);
                if (!so) good = false, printf("    seed %d, turn %d: said to be done, and it is not\n", seed, turn);
            }
            wrong += !good;
            pthread_mutex_unlock(&S.mu);
            principal_drop(to);
            free(was);
        }
    }
    printf("  by chance: %d servers, %d changes done, %d not done or in doubt, %d times somebody to be confirmed, %d wrong\n", seeds, given, refused, asked, wrong);
    CHECK(!wrong && given > seeds / 2 && refused > seeds / 4 && asked > seeds / 20);
    LOCKED((PP.chance = 0, PP.hidden = false, PP.n = 0, 0));
}
static void sharing(void) {
    extern atomic_int jmap_poll, jmap_doubt;
    printf("sharing\n");
    who_it_is();
    WAIT(settled(), 20);
    LOCKED((S.looks = S.people = true, S.denies = "METAC", S.looks_state++, 0));
    again();
    WAIT(settled() && mine_home() && may_share(SHARE_CALENDAR, mine_home()->id) && account_get(id)->state == ACC_OK, 15);
    if (!mine_home()) return;
    // Another program takes somebody out, or puts somebody in, while we change another one: that stays as it is (validation 1)
    HOME("d"); LOCKED((PP.out = "d", 0));
    CHECK((shares_home("beka@x.ge", SHARE_READ) && only("b", NULL)) || (printf("    %s\n", heard_.why), false));
    HOME("b", "d"); LOCKED((PP.out = "d", 0));
    CHECK(shares_home("b", SHARE_NONE) && only(NULL, NULL));
    HOME("b"); LOCKED((PP.in = "d", 0));
    CHECK(shares_home("b", SHARE_NONE) && only("d", NULL));
    // Where the server does not take a name of digits only in a path nothing is given, and nobody else gets it: that another way to write the calendar's
    // name leads to it says nothing about people (validation 2, second round)
    LOCKED((PP.no_digits = PP.numbers = true, 0));
    HOME("d");
    CHECK((!shares_home("seven@x.ge", SHARE_READ) && only("d", NULL) && strstr(heard_.why, "one person")) || (printf("    %s\n", heard_.why), false));
    HOME("7", "d");
    CHECK(!shares_home("7", SHARE_NONE) && only("7", "d"));
    LOCKED((PP.numbers = false, 0));
    LOCKED((PP.no_digits = false, 0));
    // An answer of another form says neither that nobody sees it nor that there is nobody (validation 4)
    for (int f = 1; f <= 4; f++) {
        HOME("d");
        LOCKED((PP.form = f, PP.sets = 0, 0));
        CHECK((!shares_home("beka@x.ge", SHARE_READ) && !heard_.list && !LOCKED(PP.sets) && only("d", NULL)) || (printf("    form %d: %d changes, list %d, %s\n", f, LOCKED(PP.sets), heard_.list, heard_.why), false));
        CHECK(!shares_home(NULL, 0) && !heard_.list);
    }
    LOCKED((PP.form = 0, 0));
    for (int f = 1; f <= 2; f++) {
        LOCKED((PP.answer = f, 0));
        CHECK((!shares_home("beka@x.ge", SHARE_READ) && !strstr(heard_.why, "names nobody") && only("d", NULL)) || (printf("    answer %d: %s\n", f, heard_.why), false));
    }
    LOCKED((PP.answer = 4, 0));
    CHECK(!shares_home("none@x.ge", SHARE_READ) && strstr(heard_.why, "names nobody") && !heard_.meant && only("d", NULL)); // that it names the only one it has says nothing
    LOCKED((PP.answer = 5, 0));
    CHECK(!shares_home("none@x.ge", SHARE_READ) && strstr(heard_.why, "names nobody") && !heard_.meant && only("d", NULL));
    CHECK(shares_home("second@x.ge", SHARE_READ) && heard_.meant && str_eq(heard_.id, "b") && only("d", NULL)); // of several people it named one
    // The line was sure when it began, and the server closes it at any moment after that: it is looked who is there, and asked again. There is a connection, and nobody is told that there is none
    for (int at = 1; at < 8; at++) {
        atomic_store(&shuts_at, at);
        CHECK((shares_home(at % 2 ? "second@x.ge" : "beka@x.ge", SHARE_READ) && (at % 2 ? heard_.meant && str_eq(heard_.id, "b") && only("d", NULL) : only("d", "b"))) || (printf("    closed at look %d: %s\n", at, heard_.why), false));
        HOME("d");
    }
    atomic_store(&shuts_at, 0);
    LOCKED((PP.answer = 6, 0)); // two with that second address, and each has another one of his own (sixth look, 3)
    CHECK((shares_home("second@x.ge", SHARE_READ) && heard_.meant && heard_.fit == 2 && only("d", NULL)) || (printf("    two with one second address: %d, %s\n", heard_.fit, heard_.why), false));
    LOCKED((PP.answer = 0, 0));
    // Somebody else than the one that was found, and two with one address (second round, 1)
    HOME(NULL);
    LOCKED((PP.stranger = "Z", 0));
    CHECK(!shares_home("dato@x.ge", SHARE_READ) && !heard_.meant && only(NULL, NULL));
    LOCKED((PP.stranger = NULL, PP.twice = true, 0));
    CHECK(shares_home("dato@x.ge", SHARE_READ) && heard_.meant && heard_.fit == 2 && only(NULL, NULL)); // both are shown, and nobody has got anything
    CHECK(principal_is(heard_.v[1], "e") && gives_to(heard_.v[1], SHARE_READ) && only("e", NULL)); // the one who was chosen
    HOME(NULL); LOCKED((PP.page = true, 0)); // it names one of them, whatever else it says: that one is shown, and nobody else can get it (fifth round, 1 and 2)
    share_find(SHARE_CALENDAR, mine_home()->id, "dato@x.ge", on_share, NULL);
    { const int was = heard_.calls; WAIT(heard_.calls == was + 1, 10); }
    CHECK(heard_.fit == 1 && principal_is(heard_.found, "d") && only(NULL, NULL));
    LOCKED((PP.page = false, 0));
    LOCKED((PP.twice = false, 0));
    // What the server gives as the name of the one with the second address is the address of somebody else: whoever confirms Beka lets nobody else in (third round, 1)
    LOCKED((PP.alias_id = "dato@x.ge", 0));
    (void)(shares_home("second@x.ge", SHARE_READ) && heard_.meant && confirms(SHARE_READ));
    CHECK(only(NULL, NULL) || (printf("    Beka was shown, and %s has got it\n", LOCKED(PP.with[0][0]) ? PP.with[0] : "?"), false));
    LOCKED((PP.alias_id = NULL, 0));
    // It says yes, and they keep more than was wanted (3)
    HOME("d"); LOCKED((PP.keeps = true, 0));
    CHECK(!shares_home("d", SHARE_READ) && heard_.list && heard_.n == 1);
    LOCKED((PP.keeps = false, 0));
    // An object of rights in which nothing stands, or not all of them, proves nothing: not that they can read it, and not that it was done (third round, 8)
    HOME("d");
    CHECK(shares_home("d", SHARE_WRITE) && heard_.n == 1 && heard_.may[0] == SHARE_WRITE);
    for (int f = 1; f <= 5; f++) {
        HOME("d"); LOCKED((PP.rights_form = f, PP.sets = 0, 0));
        CHECK((f == 1 ? !shares_home(NULL, 0) && !heard_.list : shares_home(NULL, 0) && heard_.may[0] == SHARE_OTHER) || (printf("    rights %d: %d, %s\n", f, heard_.may[0], heard_.why), false));
        CHECK(!shares_home("beka@x.ge", SHARE_READ) || (printf("    rights %d: taken for done\n", f), false));
        CHECK(f > 1 || !LOCKED(PP.sets));
    }
    // We may only read it and share it: no more is offered, and asked for all the same it is not done (fifth round, 3)
    HOME("d"); LOCKED((PP.rights_form = 6, PP.sets = 0, 0));
    CHECK(shares_home(NULL, 0) && heard_.most == SHARE_READ);
    CHECK((!shares_home("beka@x.ge", SHARE_ALL) && !LOCKED(PP.sets)) || (printf("    everything was promised, and passed for given\n"), false));
    LOCKED((PP.rights_form = 0, 0));
    // He stands on the list, and is taken out before what he may do is changed: nobody lets him in again with that (sixth look, 1)
    HOME("b"); LOCKED((PP.out = "b", PP.sets = 0, 0));
    CHECK((!shares_home("b", SHARE_WRITE) && heard_.list && only(NULL, NULL) && !LOCKED(PP.sets)) || (printf("    let in again by a change\n"), false));
    // We may not share it any more: that is said, and nothing is sent (4)
    HOME("d"); LOCKED((PP.rights_form = 7, PP.sets = 0, 0));
    CHECK((!shares_home("beka@x.ge", SHARE_READ) && !LOCKED(PP.sets) && strstr(heard_.why, "any more")) || (printf("    without mayShare: %d sent, %s\n", LOCKED(PP.sets), heard_.why), false));
    (void)shares_home(NULL, 0);
    CHECK(heard_.list && heard_.n == 1 && strstr(heard_.why, "any more"));
    LOCKED((PP.rights_form = 0, 0));
    // Writing was asked for, we lose it ourselves meanwhile, and they have got only reading: that is not what was sent (fourth round, 2)
    // It is done, and then we may not share it any more: nobody is told that nothing was changed
    HOME("d"); LOCKED((PP.stops = true, PP.sets = 0, 0));
    (void)shares_home("beka@x.ge", SHARE_READ);
    CHECK((only("d", "b") && heard_.list && heard_.n == 2 && !strstr(heard_.why, "nothing was changed") && strstr(heard_.why, "any more")) || (printf("    done, and then no right any more: %s\n", heard_.why), false));
    LOCKED((PP.sets = 0, 0));
    HOME("d", "b");
    (void)shares_home("b", SHARE_NONE);
    CHECK((only("d", NULL) && !strstr(heard_.why, "nothing was changed")) || (printf("    taken back, and then no right any more: %s\n", heard_.why), false));
    LOCKED((PP.stops = false, 0));
    HOME("d"); LOCKED((PP.loses = true, PP.sets = 0, 0));
    CHECK((!shares_home("beka@x.ge", SHARE_WRITE) && heard_.list) || (printf("    reading instead of writing, and it passed for done\n"), false));
    LOCKED((PP.loses = false, 0));
    // It is done, and then no answer that is one: that nothing was changed would be untrue
    HOME("d"); LOCKED((PP.form_after = 1, 0));
    CHECK((!shares_home("beka@x.ge", SHARE_READ) && only("d", "b") && !strstr(heard_.why, "nothing was changed")) || (printf("    %s\n", heard_.why), false));
    CHECK(heard_.unsure || (printf("    the list from before goes on as if it were true\n"), false));
    LOCKED((PP.form = PP.form_after = 0, 0));
    HOME("d");
    CHECK(shares_home("d", SHARE_READ) && heard_.list);
    CHECK(!shares_home("none@x.ge", SHARE_READ) && strstr(heard_.why, "names nobody") && only("d", NULL));
    CHECK(shares_home("second@x.ge", SHARE_READ) && heard_.meant && str_eq(heard_.id, "b") && only("d", NULL));
    // Nobody may be looked up. An address from a note about sharing: of the newest one only, of who still shares something, and never without a question (validation 2)
    LOCKED((PP.hidden = true, PP.note[0] = note_text(0, "Calendar", "old", true, "B", "team@x.ge"), PP.note[1] = note_text(1, "Calendar", "new", true, "B", "crew@x.ge"), PP.note[2] = note_text(2, "Calendar", "x", true, "Z", "zaza@x.ge"), PP.notes = 3, 0));
    CHECK(!shares_home("team@x.ge", SHARE_READ) && only("d", NULL)); // that was theirs once: by now it may be anybody's
    CHECK((shares_home("crew@x.ge", SHARE_READ) && heard_.meant && str_eq(heard_.id, "B") && only("d", NULL)) || (printf("    %s\n", heard_.why), false));
    CHECK(!shares_home("zaza@x.ge", SHARE_READ) && !heard_.meant && only("d", NULL)); // shares nothing with us any more
    // Two names in one note: crew's, and another one's. Whoever confirms crew lets nobody else in (third round, 2)
    LOCKED((PP.note[1] = "{\"id\":\"n1\",\"created\":\"2026-12-31T10:00:09Z\",\"objectAccountId\":\"B\",\"objectId\":\"new\",\"objectType\":\"Calendar\",\"changedBy\":{\"principalId\":\"B\",\"id\":\"b\",\"name\":\"Crew\",\"email\":\"crew@x.ge\"}}", 0));
    if (shares_home("crew@x.ge", SHARE_READ) && heard_.meant) confirms(SHARE_READ);
    CHECK(LOCKED(!sees_home("b")) || (printf("    crew was shown, and b has got it\n"), false));
    HOME("d");
    LOCKED((PP.note[1] = note_text(1, "Calendar", "new", true, "B", "crew@x.ge"), 0));
    // Who that is, asked while the sync asks as well: two threads, and each of them reads its own answer (third round, 3; for the thread sanitizer)
    for (int i = 0; i < 40; i++) {
        LOCKED((S.looks_state++, 0));
        engine_sync();
        shares_home("crew@x.ge", SHARE_READ);
        CHECK(heard_.meant && str_eq(heard_.id, "B"));
    }
    // All notes at once are too many: a page at a time. And whom the server names itself is found, whatever becomes of the notes (fourth round, 7)
    LOCKED((PP.notes_large = true, 0));
    CHECK((shares_home("crew@x.ge", SHARE_READ) && heard_.meant && str_eq(heard_.id, "B")) || (printf("    too many notes: %s\n", heard_.why), false));
    LOCKED((PP.notes_large = false, PP.hidden_get = PP.notes_fail = true, 0));
    CHECK((shares_home("crew@x.ge", SHARE_READ) && !heard_.meant && LOCKED(sees_home("B"))) || (printf("    named by Principal/get: %s\n", heard_.why), false));
    HOME("d");
    LOCKED((PP.hidden_get = PP.notes_fail = false, PP.crowd = 250, 0)); // behind many other accounts (fifth round, 7)
    again();
    WAIT(settled() && mine_home() && account_get(id)->state == ACC_OK, 15);
    CHECK((shares_home("crew@x.ge", SHARE_READ) && heard_.meant && str_eq(heard_.id, "B")) || (printf("    behind 250 accounts: %s\n", heard_.why), false));
    // More than are shown, and ours stands behind them all: it is there, so it has not gone, whatever number it has (sixth look, 8)
    {
        extern atomic_int jmap_people;
        int theirs = 0;
        for (int i = 0; i < account_count(); i++) if (account_at(i)->parent == id) theirs = account_at(i)->id;
        jmap_people = 1;
        M.failed = 0;
        LOCKED((PP.crowd = 3, PP.crowd_mail = true, 0));
        again();
        WAIT(settled() && mine_home(), 15);
        for (double end = now_s() + 20; now_s() < end && account_get(theirs);) { engine_sync(); wait_ms(200); if (now_s() > end - 10 && strstr(M.refused, "left out")) break; } // it has looked at the session more than twice by then
        CHECK((theirs && account_get(theirs)) || (printf("    account %d has gone: %s\n", theirs, M.refused), false));
        CHECK(strstr(M.refused, "left out"));
        jmap_people = 200;
        LOCKED((PP.crowd_mail = false, 0));
    }
    LOCKED((PP.crowd = 0, 0));
    again();
    WAIT(settled() && mine_home() && account_get(id)->state == ACC_OK, 15);
    LOCKED((PP.notes_fail = true, 0));
    CHECK(!shares_home("crew@x.ge", SHARE_READ) && !strstr(heard_.why, "names nobody") && !strstr(heard_.why, "not one of them"));
    LOCKED((PP.notes_fail = false, 0));
    for (int way = 1; way <= 3; way++) { // nobody is said not to be there because of an answer that is none (9)
        LOCKED((PP.who_fails = way == 3 ? 0 : way, PP.notes_form = way == 3, 0));
        CHECK((!shares_home("other@x.ge", SHARE_READ) && !strstr(heard_.why, "names nobody") && !strstr(heard_.why, "not one of them")) || (printf("    way %d: %s\n", way, heard_.why), false));
    }
    LOCKED((PP.who_fails = PP.notes_form = 0, PP.hidden = false, 0));
    // An error that passes, and an answer that leaves something out: the sign comes all the same (validation 7)
    for (int way = 0; way < 4; way++) {
        HOME("b");
        LOCKED(({ if (way & 1) PP.cuts = 1; else PP.fails = 1; if (way < 2) PP.n = 0; S.looks_state++; 0; }));
        engine_sync();
        WAIT(settled() && mine_home()->shared == (way > 1), 25);
    }
    // Of all calendars at once: one with another form, and one of which nothing is said. That is no word about either (7)
    HOME("b");
    LOCKED((S.looks_state++, 0));
    engine_sync();
    WAIT(settled() && mine_home()->shared, 15);
    LOCKED((PP.mixed = true, S.looks_state++, 0));
    engine_sync();
    wait_ms(1500);
    WAIT(settled(), 10);
    CHECK(mine_home()->shared && !cal_named("Theirs")->shared);
    LOCKED((PP.n = 0, S.looks_state++, 0));
    engine_sync();
    WAIT(settled() && !mine_home()->shared, 25);
    LOCKED((PP.mixed = false, 0));
    // The window asks who sees it, and is answered late; meanwhile he is taken out, and the sync has said so: that stays (fifth round, 6)
    HOME("b");
    LOCKED((S.looks_state++, 0));
    engine_sync();
    WAIT(settled() && mine_home()->shared, 15);
    {
        const int was = heard_.calls;
        LOCKED((PP.lags = true, 0));
        share_list(SHARE_CALENDAR, mine_home()->id, on_share, NULL);
        WAIT(!LOCKED(PP.lags), 5);
        LOCKED((PP.n = 0, S.looks_state++, 0));
        engine_sync();
        for (double end = now_s() + 1.2; now_s() < end && mine_home()->shared;) loop_step(.02);
        CHECK(!mine_home()->shared && heard_.calls == was);
        WAIT(heard_.calls == was + 1, 10);
        CHECK(!mine_home()->shared || (printf("    an old answer has set the sign again\n"), false));
    }
    by_chance(SHARE_SEEDS);
    const int most_ = LOCKED(S.max_get);
    // Many mailboxes, and changes that say of one that nobody sees it, and of a new one nothing: it is asked for (4)
    LOCKED((PP.boxes = 270, S.max_get = 500, 0));
    again();
    WAIT(settled() && mbox_named("m269"), 15);
    wait_ms(300);
    LOCKED((PP.box_news = 1, 0));
    engine_sync();
    WAIT(mbox_named("fresh"), 15);
    CHECK(mbox_named("fresh") && IN_TIME(mbox_named("fresh")->shared, 10) && !mbox_named("m5")->shared);
    // Left out of every answer, more often than five times in a row, and nothing else is asked for meanwhile: it is not taken for known then, and is asked for again although nothing
    // is new there. Until then the sign stays (5)
    jmap_doubt = 20;
    // One question is called wrong: that is no word about the kind, and the next one is answered (sixth look, 5)
    again();
    WAIT(settled() && mine_home(), 15);
    LOCKED(({ PP.invalid = 1; home_in("b"); S.looks_state++; 0; }));
    engine_sync();
    CHECK(IN_TIME(mine_home()->shared, 10) || (printf("    one wrong page, and no sign any more\n"), false));
    LOCKED(({ PP.n = 0; S.looks_state++; 0; }));
    CHECK(IN_TIME(!mine_home()->shared, 10));
    for (int shared = 1; shared >= 0; shared--) {
        LOCKED((PP.cuts = 1000, 0));
        again();
        WAIT(settled() && mine_home(), 15);
        LOCKED(({ if (shared) home_in("b"); else PP.n = 0; S.looks_state++; 0; }));
        engine_sync();
        WAIT(LOCKED(PP.cuts) < 1000 - 6, 20);
        CHECK(mine_home()->shared == !shared);
        LOCKED((PP.cuts = 0, 0));
        wait_ms(300);
        CHECK(IN_TIME(mine_home()->shared == shared, 10));
    }
    jmap_doubt = 5000;
    LOCKED((PP.boxes = 0, S.max_get = most_, 0));
    HOME(NULL);
    // News of what others share. They stay until they were told, over a restart; and are told once (validation 5)
    int gone, come;
    char name[40];
    LOCKED((PP.notes = 0, 0));
    char state[300];
    (void)state;
    engine_stop(); model_clear(); loop_step(0);
    char path[1200];
    snprintf(path, sizeof path, "%s/mail-%d.log", dir_data(), id);
    unlink(path); // as after the first sign-in: what was shared before is no news
    engine_start();
    WAIT(settled() && mine_home(), 15);
    wait_ms(500);
    told_all(&gone, &come, name);
    CHECK(!gone && !come);
    LOCKED((PP.note[0] = note_text(0, "Calendar", "Choir", false, "B", "team@x.ge"), PP.notes = 1, 0));
    engine_sync();
    wait_ms(1500);
    WAIT(settled(), 10);
    again(); // nobody has looked at the window
    WAIT(settled() && mine_home(), 15);
    wait_ms(800);
    told_all(&gone, &come, name);
    CHECK((gone == 1 && !come && str_eq(name, "Choir")) || (printf("    gone %d, come %d, %s\n", gone, come, name), false));
    wait_ms(1300);
    again();
    WAIT(settled() && mine_home(), 15);
    wait_ms(800);
    told_all(&gone, &come, name);
    CHECK(!gone && !come);
    // The store in which they stand cannot be made certain, the one of the account can; then the power goes (4)
    atomic_store(&local_unsure, true);
    LOCKED((PP.note[1] = note_text(1, "Calendar", "Flute", false, "B", "team@x.ge"), PP.notes = 2, 0));
    engine_sync();
    wait_ms(1500);
    WAIT(settled(), 10);
    const long sure = atomic_load(&log_sure);
    engine_stop(); model_clear(); loop_step(0);
    char local_[1200];
    snprintf(local_, sizeof local_, "%s/local.log", dir_data());
    CHECK(!truncate(local_, sure));
    atomic_store(&local_unsure, false);
    engine_start();
    WAIT(settled() && mine_home(), 15);
    wait_ms(1500);
    told_all(&gone, &come, name);
    CHECK((gone == 1 && !come && str_eq(name, "Flute")) || (printf("    after the power went: gone %d, come %d, %s\n", gone, come, name), false));
    // Page by page: the later ones come too, and at once (5)
    LOCKED(({ for (int i = 2; i < 32; i++) { char t[12]; snprintf(t, sizeof t, "p%d", i); PP.note[i] = note_text(i, "Calendar", t, false, "B", "team@x.ge"); } PP.notes = 32; PP.step = 10; 0; }));
    engine_sync();
    wait_ms(1500);
    WAIT(settled(), 10);
    told_all(&gone, &come, name);
    CHECK((gone == 30 && !come) || (printf("    page by page: gone %d\n", gone), false));
    LOCKED((PP.step = 0, 0));
    // An answer leaves one out again and again: it comes when the server gives it, the others at once, and each of them once (third round, 3)
    LOCKED((PP.note[32] = note_text(32, "Calendar", "q0", false, "B", "team@x.ge"), PP.note[33] = note_text(33, "Calendar", "q1", false, "B", "team@x.ge"), PP.notes = 34, PP.note_cuts = 1000, 0));
    for (int i = 0; i < 9; i++) { engine_sync(); wait_ms(150); WAIT(settled(), 10); }
    told_all(&gone, &come, name);
    CHECK((gone == 1 && str_eq(name, "q0")) || (printf("    with one left out: gone %d, %s\n", gone, name), false));
    LOCKED((PP.note_cuts = 0, 0));
    gone = 0;
    for (double end = now_s() + 10; now_s() < end && !gone;) { engine_sync(); wait_ms(200); told_all(&gone, &come, name); }
    CHECK((gone == 1 && !come && str_eq(name, "q1")) || (printf("    the one left out: gone %d, %s\n", gone, name), false));
    // One that waits for its calendar, which does not come for a long time: it is told when it is here, however long that took (6)
    wait_ms(1300); // what was told is written down
    engine_save_blob("share-news/0000099999", "{\"account\":1,\"owner\":\"B\",\"id\":\"late\",\"kind\":1,\"gone\":false,\"ready\":false,\"who\":\"Team\",\"email\":\"team@x.ge\",\"name\":null,\"role\":0,\"at\":1000}");
    again();
    WAIT(settled() && mine_home(), 15);
    for (int i = 0; i < 3; i++) { LOCKED((S.looks_state++, 0)); engine_sync(); wait_ms(300); }
    char *waits = engine_load_blob("share-news/0000099999");
    CHECK((waits && strstr(waits, "\"late\"")) || (printf("    forgotten: %s\n", waits ? waits : "nothing waits"), false));
    free(waits);
    // More than are kept one by one: they are counted (validation 6)
    LOCKED(({ for (int i = 34; i < 654; i++) { char t[12]; snprintf(t, sizeof t, "t%d", i); PP.note[i] = note_text(i, "Calendar", t, false, i == 640 ? "C" : "B", i == 640 ? "carl@x.ge" : "team@x.ge"); } PP.notes = 654; 0; }));
    engine_sync();
    wait_ms(1500);
    WAIT(settled(), 10);
    const ShareNews *all_[700];
    int hers = 0;
    for (int i = 0, n = share_news(all_, COUNT(all_)); i < n; i++) hers += str_eq(all_[i]->who, "Team") && str_eq(all_[i]->name, "t640") && str_eq(all_[i]->owner, "C"); // of another person: a word of its own (second round, 6)
    CHECK(hers == 1 || (printf("    of the other one: %d\n", hers), false));
    told_all(&gone, &come, name);
    CHECK((gone == 620 && !come) || (printf("    gone %d\n", gone), false));
    // One that cannot be read: asked for again, and then it is said that there was something, once; and rights of another form are no removal (fourth round, 3)
    jmap_doubt = 20;
    LOCKED((PP.note[654] = "{\"id\":\"n654\",\"created\":\"2026-12-31T12:00:00Z\",\"objectAccountId\":\"B\",\"objectId\":7,\"objectType\":\"Calendar\",\"changedBy\":{\"principalId\":\"B\",\"name\":\"Team\",\"email\":\"team@x.ge\"},\"oldRights\":{\"mayReadItems\":false},\"newRights\":{\"mayReadItems\":true}}",
            PP.note[655] = "{\"id\":\"n655\",\"created\":\"2026-12-31T12:00:01Z\",\"objectAccountId\":\"B\",\"objectId\":\"odd\",\"objectType\":\"Calendar\",\"changedBy\":{\"principalId\":\"B\",\"name\":\"Team\",\"email\":\"team@x.ge\"},\"oldRights\":{\"mayReadItems\":true},\"newRights\":{\"mayReadItems\":\"yes\"}}",
            PP.note[656] = note_text(656, "Calendar", "plain", false, "B", "team@x.ge"), PP.notes = 657, 0));
    engine_sync();
    wait_ms(2500);
    told_all(&gone, &come, name);
    CHECK((unclear_ == 2 && gone == 1 && !come) || (printf("    two that cannot be read: %d said, gone %d, come %d\n", unclear_, gone, come), false));
    wait_ms(1300);
    again();
    WAIT(settled() && mine_home(), 15);
    wait_ms(800);
    told_all(&gone, &come, name);
    CHECK(!unclear_ && !gone && !come);
    // The server has too much to do when it is asked what came since: that does not mean that it has forgotten (fifth round, 4)
    LOCKED((PP.notes_limit = 2, PP.note[657] = note_text(657, "Calendar", "limited", false, "B", "team@x.ge"), PP.notes = 658, 0));
    wait_ms(1300);
    again();
    WAIT(settled() && mine_home(), 15);
    for (double end = now_s() + 10; now_s() < end && !share_news(NULL, 0);) { engine_sync(); wait_ms(200); }
    told_all(&gone, &come, name);
    CHECK((gone == 1 && str_eq(name, "limited")) || (printf("    after a rateLimit: gone %d\n", gone), false));
    // Together they are larger than one record of the store may be, and the power goes (5)
    {
        char *big = xcalloc(1, 1100001);
        memset(big, 'n', 1100000);
        LOCKED(({ for (int i = 658; i < 678; i++) { char t[12]; snprintf(t, sizeof t, "L%d", i); Buf b_ = {0}; buf_fmt(&b_, "{\"id\":\"n%d\",\"created\":\"2026-12-31T13:00:%02dZ\",\"objectAccountId\":\"B\",\"objectId\":\"%s\",\"objectType\":\"Calendar\",\"name\":\"%s\",\"oldRights\":{\"mayReadItems\":true},\"newRights\":{\"mayReadItems\":false}}", i, i - 658, t, big); PP.note[i] = arena_strndup(&notes_, b_.p, b_.n); buf_free(&b_); } PP.notes = 678; 0; }));
        free(big);
    }
    engine_sync();
    wait_ms(3000);
    WAIT(settled() && share_news(NULL, 0) >= 20, 15);
    again();
    WAIT(settled() && mine_home(), 15);
    wait_ms(800);
    told_all(&gone, &come, name);
    CHECK(gone == 20 || (printf("    twenty large ones: gone %d after the restart\n", gone), false));
    // It stands on the screen that it came, and then it goes: whoever has seen the one hears the other; also where the program ended in between
    for (int ends = 0; ends < 2; ends++) {
        WAIT(settled(), 10);
        LOCKED(({ PP.note[PP.notes] = note_text(PP.notes, "Calendar", "theirs", true, "B", "team@x.ge"); PP.notes++; 0; }));
        engine_sync();
        for (double end = now_s() + 5; now_s() < end && !share_news(NULL, 0);) wait_ms(50);
        const ShareNews *up[1];
        const int is = share_news(up, 1);
        CHECK(is == 1 && !up[0]->gone);
        if (is) share_news_shown(up, 1);
        if (ends) { again(); WAIT(settled() && mine_home(), 15); wait_ms(500); }
        LOCKED(({ PP.note[PP.notes] = note_text(PP.notes, "Calendar", "theirs", false, "B", "team@x.ge"); PP.notes++; 0; }));
        engine_sync();
        wait_ms(1500);
        told_all(&gone, &come, name);
        CHECK((gone == 1 && !come) || (printf("    it came, was shown, and went: gone %d, come %d\n", gone, come), false));
    }
    // It was shared, and taken back. The first answer has only the second of these; told that, the first one comes behind it: it is no news any more (sixth look, 6)
    WAIT(settled(), 10);
    LOCKED((PP.note[682] = note_text(682, "Calendar", "theirs", true, "B", "team@x.ge"), PP.note[683] = note_text(683, "Calendar", "theirs", false, "B", "team@x.ge"), PP.note_first = true, PP.notes = 684, 0));
    engine_sync();
    for (double end = now_s() + 5; now_s() < end && !share_news(NULL, 0);) wait_ms(50);
    told_all(&gone, &come, name);
    CHECK(gone == 1 && !come);
    wait_ms(2500);
    WAIT(settled(), 10);
    told_all(&gone, &come, name);
    CHECK((!gone && !come) || (printf("    the older one behind the newer: gone %d, come %d\n", gone, come), false));
    jmap_doubt = 5000;
    // One letter of the store is damaged, and something was taken back while the program was closed: that is told all the same (4)
    wait_ms(1300);
    engine_stop(); model_clear(); loop_step(0);
    LOCKED((PP.note[684] = note_text(684, "Calendar", "behind", false, "B", "team@x.ge"), PP.notes = 685, 0));
    { struct stat st; const int fd = open(path, O_RDWR); char was; CHECK(fd >= 0 && !fstat(fd, &st) && pread(fd, &was, 1, st.st_size / 2) == 1 && (was ^= 0x55, pwrite(fd, &was, 1, st.st_size / 2)) == 1); close(fd); }
    engine_start();
    WAIT(settled() && mine_home(), 40);
    wait_ms(1500);
    told_all(&gone, &come, name);
    CHECK((gone == 1 && str_eq(name, "behind")) || (printf("    with a damaged letter: gone %d, %s\n", gone, name), false));
    // 501 have come and nobody has seen it; the last one goes again: of that one there is nothing to say (6)
    LOCKED(({ for (int i = 685; i < 1186; i++) { char t[12]; snprintf(t, sizeof t, "w%d", i); PP.note[i] = note_text(i, "Calendar", t, true, "B", "team@x.ge"); } PP.notes = 1186; 0; }));
    engine_sync();
    wait_ms(1500);
    WAIT(settled(), 10);
    LOCKED((PP.note[1186] = note_text(1186, "Calendar", "w1185", false, "B", "team@x.ge"), PP.notes = 1187, 0));
    engine_sync();
    wait_ms(1500);
    WAIT(settled(), 10);
    told_all(&gone, &come, name);
    CHECK(!gone || (printf("    the 501st came and went: gone %d, %s\n", gone, name), false));
    LOCKED((S.looks = S.people = false, S.denies = NULL, 0));
    LOCKED((memset(&PP, 0, sizeof PP), 0));
    arena_free(&notes_);
    for (int i = 0; i < COUNT(heard_.v); i++) principal_drop(heard_.v[i]), heard_.v[i] = NULL;
    principal_drop(heard_.found), heard_.found = NULL;
    (void)jmap_poll;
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
// The server has said "not now" to it, and that is written down. Else nobody could tell afterwards whether the letter went, and that would be said, rightly
static void not_now_noted(void) { for (double end = now_s() + 20; now_s() < end && (LOCKED(S.not_now) || atomic_load(&log_written) == LOCKED(S.not_now_at));) loop_step(.001); }
static void full_and_lost(void) { // the disk is full, a letter goes out, its answer is lost, and the program ends: the next run asks, and does not send it again
    WAIT(settled(), 5);
    extern atomic_int jmap_settle;
    jmap_settle = 1;
    LOCKED(S.down = 1000000);
    M.sent_ok = M.sent_bad = in_doubt = 0;
    post(975, "Only once", "you@x.ge", NULL, false);
    WAIT(mail_kept(), 3);
    LOCKED((S.full_at = "you@x.ge", S.lose_answer = S.no_record = true, S.down = 0));
    engine_sync();
    WAIT(given("Only once;") == 1, 15);
    WAIT(in_doubt == 1, 60); // it asks again after a pause that has grown
    LOCKED(S.no_record = false);
    engine_stop(); model_clear(); loop_step(0);
    mail_files_drop(); // the person signs out: else the next run had from memory what the disk did not take, also that this was told, and there would be nothing to ask (as with "Remembered", full_disk)
    atomic_store(&no_space, false);
    in_doubt = 0;
    engine_start();
    WAIT(M.sent_ok || in_doubt, 20);
    WAIT(settled(), 5);
    CHECK((given("Only once;") == 1 && in_doubt == 1 && !M.sent_ok) || (printf("    given %d times, in doubt %d\n", given("Only once;"), in_doubt), false));
    WAIT(!LOCKED(on_server("Only once")), 20); // what was made for it goes, a moment after that is told
    // It was refused at first, and that was written down. The disk is full in the moment when the server takes it at the second try, and that answer is lost
    M.sent_ok = M.sent_bad = in_doubt = 0;
    LOCKED(S.not_now = 1);
    if (apart()) { post(979, "Once in all", "you@x.ge", NULL, false); lives_there(); }
    not_now_noted();
    CHECK(!given("Once in all;"));
    LOCKED((S.full_at = "you@x.ge", S.lose_answer = S.no_record = true));
    WAIT(given("Once in all;") == 1, 60);
    killed_there();
    LOCKED(S.no_record = false);
    engine_start();
    WAIT(M.sent_ok || in_doubt, 40);
    WAIT(settled(), 10);
    CHECK((given("Once in all;") == 1 && in_doubt == 1 && !M.sent_ok) || (printf("    given %d times, in doubt %d\n", given("Once in all;"), in_doubt), false));
    // Full before the second try: it does not go at all while it is, and once when there is room, also when the program is killed in between
    M.sent_ok = M.sent_bad = in_doubt = 0;
    LOCKED(S.not_now = 1);
    if (apart()) { post(980, "Not while full", "you@x.ge", NULL, false); lives_there(); }
    not_now_noted();
    atomic_store(&no_space, true);
    wait_ms(5000);
    CHECK(!given("Not while full;"));
    killed_there();
    engine_start();
    WAIT(M.sent_ok || in_doubt, 40);
    WAIT(settled(), 10);
    CHECK((given("Not while full;") == 1 && M.sent_ok == 1 && !in_doubt) || (printf("    given %d times, in doubt %d\n", given("Not while full;"), in_doubt), false));
    // The same, and the disk has room again before the end: then nothing is left of it either
    LOCKED(S.down = 1000000);
    M.sent_ok = M.sent_bad = in_doubt = 0;
    post(977, "In between", "you@x.ge", NULL, false);
    WAIT(mail_kept(), 3);
    LOCKED((S.full_at = "you@x.ge", S.lose_answer = S.no_record = true, S.down = 0));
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
    extern atomic_int jmap_pause;
    int pause = atomic_exchange(&jmap_pause, 1); // before the line is back: a try that comes at once would be put off for minutes
    LOCKED((S.full_at = "you@x.ge", S.limit_errors = 1, S.down = 0));
    engine_sync();
    WAIT(M.last_sent == 976 && M.sent_ok == 1, 20);
    atomic_store(&no_space, false);
    WAIT(given("At last;") == 1, 20); // where the disk was full before the second try, it has waited for room
    int noted = 0;
    LOCKED(({ for (int i = 0; i < S.n; i++) noted += !S.mail[i].dead && S.mail[i].tried; 0; }));
    CHECK((given("At last;") == 1 && !noted && !in_doubt) || (printf("    at last: given %d, noted %d, in doubt %d, ok %d, bad %d, waits %d\n", given("At last;"), noted, in_doubt, M.sent_ok, M.sent_bad, engine_pending()), false));
    // The server takes no mark of ours: with nowhere to note it, it waits for room on the disk, and then goes, once
    M.sent_ok = M.sent_bad = in_doubt = 0;
    LOCKED((S.down = 1000000, S.no_words = true));
    post(975, "No mark", "you@x.ge", NULL, false);
    WAIT(mail_kept(), 5);
    atomic_store(&no_space, true);
    LOCKED(S.down = 0);
    for (int i = 0; i < 30; i++) engine_sync(), wait_ms(100);
    CHECK(!given("No mark;") && !(M.sent_ok + M.sent_bad));
    atomic_store(&no_space, false);
    for (int i = 0; i < 600 && !(M.sent_ok + M.sent_bad); i++) engine_sync(), wait_ms(100);
    CHECK((given("No mark;") == 1 && M.sent_ok == 1 && !in_doubt) || (printf("    given %d, ok %d, bad %d: %s\n", given("No mark;"), M.sent_ok, M.sent_bad, M.why), false));
    LOCKED(S.no_words = false);
    jmap_pause = pause;
    WAIT(settled() && mail_kept(), 10);
}
// The server keeps so many notes of sent letters and then takes no more (366). Ours are deleted, and the letter goes, once
static int next_temp = 9000; // of test letters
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
// The disk becomes full at any of the notes that are written on the way, the letter goes out, its answer is lost, and the program ends without another word on the disk. With room on it
// again the next run knows of the letter only what was written before: that it was not tried may be older than the try. It is asked on the server, and nothing goes twice
static void full_anywhere(void) {
    extern atomic_int jmap_settle, jmap_pause;
    const int pause = atomic_exchange(&jmap_pause, 1);
    jmap_settle = 1;
    enum { PLAIN, REFUSED, TURNED_AWAY, PARTS, SECOND_PART, LATER, KINDS };
    const int calls = LOCKED(S.max_calls);
    for (int kind = 0; kind < KINDS; kind++) {
        if (kind == LATER) { WAIT(settled(), 20); LOCKED((S.later = true, S.max_calls = 16, S.held = 0, S.held_off = false)); again(); }
        int twice = 0, unsure = 0, k = 0;
        for (bool through = false; !through && k < 40;) {
            WAIT(settled(), 40);
            clear_several();
            char subject[40];
            snprintf(subject, sizeof subject, "Full %d-%d", kind, ++k);
            LOCKED((S.no_record_at = kind == SECOND_PART ? 2 : 1, S.not_now = kind == REFUSED, S.down_at_sending = kind == TURNED_AWAY)); // the last: as when nobody answers there
            atomic_store(&full_after, k);
            const int temp = ++next_temp;
            if (kind == PARTS || kind == SECOND_PART) send_several(temp, 0, false);
            else if (kind == LATER) {
                Draft *d = xcalloc(1, sizeof *d);
                d->id = temp; d->account = id; d->plain = true; d->send_at = time(NULL) + 7200;
                d->subject = xstrdup(subject); d->text = xstrdup("x");
                vec_push(&d->to, ((Addr){NULL, xstrdup("you@x.ge")}));
                Op *o = op_new(OP_SEND, id);
                o->draft = d; o->temp = temp; o->name = xstrdup("later");
                engine_push(o);
            } else post(temp, subject, "you@x.ge", NULL, false);
            double full = 0;
            for (double end = now_s() + 30; now_s() < end && LOCKED(S.sendings < S.no_record_at) && !(M.sent_ok + M.sent_bad) && !(full && now_s() > full + 1.5);) { loop_step(.001); if (!full && atomic_load(&no_space)) full = now_s(); } // full: then it waits
            const int went = LOCKED(S.sendings);
            wait_ms(30);
            through = !atomic_load(&no_space);
            atomic_store(&full_after, 0), atomic_store(&no_space, true); // whatever it says at its end does not get there
            engine_stop(); model_clear(); loop_step(0);
            atomic_store(&no_space, false);
            LOCKED(S.no_record_at = 0);
            M.sent_ok = M.sent_bad = in_doubt = 0;
            engine_start(); engine_sync();
            for (double end = now_s() + 40; now_s() < end && !(M.sent_ok + M.sent_bad) && !(kind == LATER && !went && LOCKED(S.sendings));) engine_sync(), wait_ms(50);
            WAIT(settled(), 40);
            static const char *const WHO[] = {"you@x.ge ", "cc@x.ge ", "hid@x.ge ", "den@x.ge "};
            int most = 0;
            for (int i = 0; i < COUNT(WHO); i++) most = MAX(most, given(WHO[i]));
            if (kind != PARTS && kind != SECOND_PART) most = MAX(most, LOCKED(S.sendings));
            twice += most > 1, unsure += in_doubt || M.sent_bad;
            const bool scheduled = kind == LATER && !went && !(M.sent_ok + M.sent_bad); // it waits there
            const bool unready = most == 0 && !went && !in_doubt && M.sent_bad == 1 && str_eq(M.why, "Fosta closed before this letter was ready to go, and it was not sent. Take it back, and send it again."); // the finished message had no room either, and the person reads just that
            const bool untold = !most && !went && in_doubt && M.sent_bad == 1 && (kind == REFUSED || kind == TURNED_AWAY) && k == 3 && str_eq(M.why, DOUBT_); // he reads that nobody knows, for that it was tried is the last word on the disk: that it was refused had no room
            CHECK((most == 1 && (scheduled || M.sent_ok + M.sent_bad == 1) && (went || !in_doubt)) || unready || untold || (printf("    kind %d, full after %d: somebody has it %d times, ok %d, bad %d, in doubt %d, %d had gone before: %s\n", kind, k, most, M.sent_ok, M.sent_bad, in_doubt, went, M.why), false));
        }
        CHECK(k > 2 && k < 40 && unsure);
        if (getenv("VERBOSE")) printf("    kind %d: %d steps, %d twice, %d in doubt\n", kind, k, twice, unsure);
    }
    AGAIN_WITH(S.later = false, S.held = 0, S.max_calls = calls, S.not_now = 0);
    WAIT(settled(), 30);
    // The draft is deleted there while the program is not running: then nobody can tell. Nothing goes, and it is said
    M.sent_ok = M.sent_bad = in_doubt = 0;
    LOCKED(S.not_now = 1000);
    post(++next_temp, "Lost there", "you@x.ge", NULL, false);
    WAIT(LOCKED(S.not_now) < 1000, 20);
    wait_ms(100);
    engine_stop(); model_clear(); loop_step(0);
    LOCKED((letter_there("Lost there")->dead = true, S.not_now = 0));
    engine_start(); engine_sync();
    WAIT(M.sent_bad == 1, 30);
    CHECK(!given("Lost there;") && in_doubt == 1 && !M.sent_ok);
    WAIT(settled(), 20);
    jmap_pause = pause;
    WAIT(settled(), 30);
}
// What the disk did not take the next run does not know. So nothing of it has gone either, and nobody has a letter twice, whatever is deleted on the server meanwhile, and none goes that
// was taken back
static void unnoted(void) {
    extern atomic_int jmap_settle, jmap_pause;
    const int pause = atomic_exchange(&jmap_pause, 1), calls = LOCKED(S.max_calls);
    jmap_settle = 1;
    // It has gone, the answer is lost, and the disk is full from then on. Killed; the copy in Sent is deleted by somebody, or so many have been sent since that it does not stand among the latest
    // any more: doubtful in both cases, for the server has no order of it, and another program may have put it into Sent; that is said, and it does not go once more (1123). With the disk full before its draft is made, or before it is tried, nothing has gone, and it goes then
    for (int way = 0; way < 4; way++) {
        const char *subject = (const char *[]){"Gone, deleted", "Long ago", "Not a draft", "Not tried"}[way];
        char what[60];
        snprintf(what, sizeof what, "%s;", subject);
        WAIT(settled(), 20);
        clear_several();
        if (way < 2) LOCKED((S.no_record_at = 1, S.full_at = "you@x.ge"));
        next_temp++;
        if (apart()) {
            if (way > 1) { WAIT(settled() && mail_kept(), 20); atomic_store(&full_after, way - 1); } // what the program writes down at its start is no part of it: the order is the first
            post(next_temp, subject, "you@x.ge", NULL, false);
            lives_there();
        }
        if (way < 2) WAIT(LOCKED(S.sendings) == 1, 20); else WAIT(atomic_load(&no_space), 20), wait_ms(1500);
        CHECK(LOCKED(S.sendings) == (way < 2));
        wait_ms(50);
        LOCKED(({ SMail *m = letter_there(subject); if (way < 2) m->draft = m->tried = false, m->in_sent = true, m->dead = !way; for (int i = 0; i < 60 && way; i++) { char s[20]; snprintf(s, sizeof s, "Since %d", i); SMail *x = new_mail(s, s); x->in_sent = true, x->other = 120; } 0; }));
        killed_there();
        LOCKED(S.no_record_at = 0);
        engine_start(); engine_sync();
        WAIT(M.sent_ok + M.sent_bad, 30);
        CHECK((given(what) == 1 && in_doubt == (way < 2) && M.sent_ok == (way > 1) && (way > 1 || str_eq(M.why, DOUBT_))) || (printf("    %s: given %d, ok %d, bad %d, in doubt %d: %s\n", subject, given(what), M.sent_ok, M.sent_bad, in_doubt, M.why), false));
        LOCKED(({ for (int i = 0; i < S.n; i++) if (str_starts(S.mail[i].subject, "Since ")) S.mail[i].dead = true, S.mail[i].changed = ++S.state; 0; }));
        WAIT(settled(), 30);
    }
    // One of two was put off, and that is noted. The disk is full when his turn comes, and he does not get it before there is room: else the server would have to keep the only note (1124)
    clear_several();
    LOCKED((S.limits = 1, S.limit_only = "cc@x.ge"));
    next_temp++;
    if (apart()) { post(next_temp, "The rest", "you@x.ge", "cc@x.ge", false); lives_there(); }
    WAIT(LOCKED(S.sendings) == 1, 20);
    wait_ms(100);
    atomic_store(&no_space, true);
    wait_ms(4000);
    CHECK(LOCKED(S.sendings) == 1);
    killed_there();
    LOCKED((S.limits = 0, S.limit_only = NULL));
    engine_start(); engine_sync();
    WAIT(M.sent_ok + M.sent_bad, 30);
    CHECK((given("you@x.ge The rest;") == 1 && given("cc@x.ge The rest;") == 1 && M.sent_ok == 1) || (printf("    the rest: you %d, cc %d, ok %d, bad %d: %s\n", given("you@x.ge The rest;"), given("cc@x.ge The rest;"), M.sent_ok, M.sent_bad, M.why), false));
    WAIT(settled(), 30);
    // Taken back, and the disk cannot take that: it holds as long as the program runs, and nobody is told that it is noted (1125)
    LOCKED(S.down = 1000000);
    M.failed = 0;
    int temp = ++next_temp;
    post(temp, "Back, unnoted", "you@x.ge", NULL, false);
    WAIT(mail_kept(), 5);
    atomic_store(&no_space, true);
    CHECK(engine_take_back(id, temp) == TAKEN);
    Op *o = op_new(OP_UNSEND, id);
    o->temp = temp;
    engine_push(o);
    wait_ms(200);
    CHECK(!mail_to_disk()); // by that mail_certain knows, and whoever took it back is told
    atomic_store(&no_space, false);
    LOCKED(S.down = 0);
    WAIT(settled() && mail_kept(), 40);
    CHECK(!given("Back, unnoted;"));
    // Refused for now, for this moment or for a later time; the disk is full when it is tried again; killed. The next run has no line at first, and there it is taken back: it never was
    // handed in, and is gone for good, also when the server did not hear of it before that run ended (1126)
    for (int way = 0; way < 4; way++) {
        const char *subject = (const char *[]){"Later, back", "Now, back", "Later, twice", "Now, twice"}[way];
        LOCKED((S.later = true, S.max_calls = 16, S.held = 0, S.held_off = false, S.not_now = 1));
        again(); WAIT(settled(), 20);
        clear_several();
        Draft *d = xcalloc(1, sizeof *d);
        temp = ++next_temp;
        d->id = temp; d->account = id; d->plain = true; d->send_at = way % 2 ? 0 : time(NULL) + 7200;
        d->subject = xstrdup(subject); d->text = xstrdup("x");
        vec_push(&d->to, ((Addr){NULL, xstrdup("you@x.ge")}));
        o = op_new(OP_SEND, id);
        o->draft = d; o->temp = temp; if (way % 2 == 0) o->name = xstrdup("later");
        if (apart()) { engine_push(o); lives_there(); }
        not_now_noted();
        atomic_store(&no_space, true);
        wait_ms(3000);
        CHECK(!LOCKED(S.sendings));
        killed_there();
        op_free(o);
        LOCKED(S.down = 1000000);
        const bool twice = way > 1, there = twice && apart(); // that run is killed as well, as soon as it is called kept
        if (!twice) engine_start();
        if (!twice || there) {
        wait_ms(300);
        if (engine_take_back(id, temp) != TAKEN) atomic_store(&all_see->wrong, true);
        o = op_new(OP_UNSEND, id);
        o->temp = temp;
        if (way % 2 == 0) o->name = xstrdup("later");
        engine_push(o);
        wait_ms(300);
        }
        if (there) { while (!mail_kept()) loop_step(.01); atomic_store(&all_see->ready, true); lives_there(); }
        if (twice) { WAIT(atomic_load(&all_see->ready), 20); killed_there(); engine_start(); wait_ms(100); }
        CHECK(!atomic_load(&all_see->wrong));
        LOCKED(S.down = 0);
        engine_sync();
        WAIT(settled(), 40);
        wait_ms(300);
        CHECK((!LOCKED(S.sendings) && !M.failed && !(M.sent_ok + M.sent_bad) && !LOCKED(on_server(subject))) || (printf("    %s: went %d times, %d told, ok %d, bad %d: %s\n", subject, LOCKED(S.sendings), M.failed, M.sent_ok, M.sent_bad, M.why), false));
    }
    LOCKED((S.later = false, S.held = 0, S.max_calls = calls));
    again(); WAIT(settled(), 20);
    // The file of a letter is gone in the moment between Send and its copy: that is no copy, so the letter is never called kept, and it says so when it is its turn
    {
        M.sent_ok = M.sent_bad = in_doubt = 0;
        Draft *d2 = xcalloc(1, sizeof *d2);
        d2->send_at = time(NULL) + 6; // its turn comes only then
        d2->id = temp = ++next_temp; d2->account = id; d2->plain = true; d2->subject = xstrdup("Gone file"); d2->text = xstrdup("x");
        vec_push(&d2->to, ((Addr){NULL, xstrdup("you@x.ge")}));
        vec_push(&d2->files, ((OutFile){.name = xstrdup("gone.txt"), .type = xstrdup("text/plain"), .path = xstrdup("/tmp/fosta-never-there.txt"), .size = 5}));
        o = op_new(OP_SEND, id);
        o->draft = d2; o->temp = temp;
        engine_push(o);
        bool called_kept = false; // at any moment before it is said
        for (double end = now_s() + STEADY; !M.sent_bad && now_s() < end;) called_kept |= mail_kept() && !M.sent_bad, loop_step(.001);
        CHECK(!called_kept && M.sent_bad == 1);
        CHECK(strstr(M.why, "gone.txt is no longer there. Attach it again.") && !given("Gone file;"));
        WAIT(settled() && mail_kept(), 20);
    }
    // An encrypted letter with somebody in Bcc goes in several parts, and the disk has room for the order and none for the finished parts. Then the first one does not go either: killed after that,
    // nobody would know any more for whom the others are, and it would be called sent (1293). With room again all go, each once
    for (int dies = 0; dies < 2; dies++) {
        WAIT(settled(), 20);
        clear_several();
        M.sent_ok = M.sent_bad = in_doubt = 0;
        atomic_store(&no_files, true);
        next_temp++;
        if (dies) { if (apart()) { send_several(next_temp, 0, false); lives_there(); } } else send_several(next_temp, 0, false);
        wait_ms(5000);
        CHECK(!LOCKED(S.sendings) && !M.sent_ok);
        if (dies) killed_there();
        atomic_store(&no_files, false);
        if (dies) engine_start();
        engine_sync();
        WAIT(M.sent_ok + M.sent_bad, 40);
        const int has[] = {given("you@x.ge "), given("cc@x.ge "), given("hid@x.ge "), given("den@x.ge ")}, got = has[0] + has[1] + has[2] + has[3];
        CHECK((dies ? !got && M.sent_bad == 1 && !in_doubt && strstr(M.why, "Take it back, and send it again") : has[0] == 1 && has[1] == 1 && has[2] == 1 && has[3] == 1 && M.sent_ok == 1) || (printf("    killed %d: %d have it, ok %d, bad %d: %s\n", dies, got, M.sent_ok, M.sent_bad, M.why), false));
        WAIT(settled(), 30);
    }
    // More words than a record takes: no later run would know that it has been tried. Nothing of it goes, and that is said
    for (int in_subject = 0; in_subject < 2; in_subject++) { // in the letter, or in its subject
        M.sent_ok = M.sent_bad = in_doubt = 0;
        const int made = LOCKED(S.created);
        Draft *d2 = xcalloc(1, sizeof *d2);
        d2->id = temp = ++next_temp; d2->account = id; d2->plain = true; 
        char *words_ = xcalloc(1, (17 << 20) + 1); memset(words_, 'x', 17 << 20);
        d2->subject = in_subject ? words_ : xstrdup("Too long"), d2->text = in_subject ? xstrdup("x") : words_;
        vec_push(&d2->to, ((Addr){NULL, xstrdup("you@x.ge")}));
        o = op_new(OP_SEND, id);
        o->draft = d2; o->temp = temp;
        engine_push(o);
        WAIT(M.sent_bad + M.sent_ok, 30);
        CHECK(M.sent_bad == 1 && str_starts(M.why, "This letter is too long to be kept on this computer") && !in_doubt && LOCKED(S.created) == made && !given("Too long;"));
        WAIT(settled() && mail_kept(), 20);
    }
    // A server that never says which letters were handed in: one whose answer was lost is doubtful, and does not wait for ever (1127)
    M.sent_ok = M.sent_bad = in_doubt = 0;
    LOCKED((S.no_asking = true, S.lose_answer = S.no_record = true));
    post(++next_temp, "Never told", "you@x.ge", NULL, false);
    WAIT(M.sent_bad + M.sent_ok, 20);
    CHECK(in_doubt == 1 && given("Never told;") == 1);
    LOCKED(S.no_asking = false);
    jmap_pause = pause;
    WAIT(settled(), 30);
    // Our own store is behind the orders after a sudden end, and knows nothing of a letter that one of them names; nor does what stands beside them. The order says itself which letter it is, and is done
    LOCKED(S.down = 1000000);
    const int in_order = LOCKED(new_mail("Named in the order", "named@x.ge")->id);
    LOCKED(S.down = 0);
    engine_sync();
    WAIT(by_subject(id, "Named in the order") && settled(), 20);
    LOCKED(S.down = 1000000);
    star(in_order);
    WAIT(mail_kept(), 10);
    M.failed = 0;
    {
        char path[1200], known[40];
        snprintf(known, sizeof known, "op-known/%d", id);
        snprintf(path, sizeof path, "%s/mail-%d.log", dir_data(), id);
        engine_stop(); model_clear(); loop_step(0);
        unlink(path);
        engine_start();
        WAIT(engine_pending() == 1, 10);
        wait_ms(300);
        jmap_db_del(jmap_ops_db(), known); // the worker has no line, and puts nothing down anew
        WAIT(mail_kept(), 10);
    }
    LOCKED(S.down = 0);
    engine_sync();
    CHECK((IN_TIME(LOCKED(S.mail[in_order - 1].flagged), 30) && !M.failed) || (printf("    an order for a letter that our store does not know: star %d, told %d %s\n", LOCKED(S.mail[in_order - 1].flagged), M.failed, M.why), false));
    // The last run has noted that a letter went, and it is told at the start. A new letter gets the same number, for the numbers were behind after a power cut: of this one it is said as well
    WAIT(settled(), 30);
    char note[60];
    snprintf(note, sizeof note, "op-sent/%d/%d", id, ++next_temp);
    jmap_db_put(jmap_ops_db(), note, "{\"ok\":true}", 11);
    WAIT(mail_kept(), 10);
    M.sent_ok = 0;
    again();
    WAIT(settled(), 30);
    CHECK(M.sent_ok == 1 && M.last_sent == next_temp);
    post(next_temp, "The same number", "you@x.ge", NULL, false);
    CHECK(IN_TIME(M.sent_ok == 2, 20) && given("The same number;") == 1);
}
// What the disk did not take the next run does not know. So nothing of it has gone either, and nobody has a letter twice, whatever is deleted on the server meanwhile, and none goes that
// was taken back
// What was accepted without proof (the second look at the work for other servers)
static bool same_letter(const char *a, const char *b) { bool jmap_same_words(const Buf *, const Buf *); return jmap_same_words(&(Buf){.p = (char *)a, .n = strlen(a)}, &(Buf){.p = (char *)b, .n = strlen(b)}); }
static void proved(void) {
    extern atomic_int jmap_pause, jmap_settle;
    const int pause = atomic_exchange(&jmap_pause, 1);
    jmap_settle = 1;
    // 1. Line ends say nothing in headers, in text and outside the parts, and something in all else
    #define HEAD "Subject: x\r\nMIME-Version: 1.0\r\nContent-Type: multipart/mixed; boundary=\"p q\"\r\n\r\n"
    #define TEXT "--p q\r\nContent-Type: text/plain\r\n\r\nWords\r\nof it\r\n"
    #define FILE_(way, what) "--p q\r\nContent-Type: application/octet-stream\r\nContent-Transfer-Encoding: " way "\r\n\r\n" what "\r\n"
    #define END "--p q--\r\n"
    static const struct { const char *a, *b; bool same; } PAIRS[] = {
        {HEAD TEXT FILE_("base64", "QUIN\r\n") END, HEAD "\r\n" TEXT FILE_("base64", "QUIN\r\n") END "\r\n", true}, // James
        {HEAD TEXT FILE_("base64", "QUIN") END, HEAD TEXT FILE_("base64", "QU\r\nIN") END, true},
        {HEAD TEXT FILE_("base64", "QUIN") END, HEAD TEXT FILE_("base64", "QUIM") END, false},
        {HEAD TEXT FILE_("binary", "AB") END, HEAD TEXT FILE_("binary", "A\r\nB") END, false},
        {HEAD TEXT FILE_("binary", "A\nB") END, HEAD TEXT FILE_("binary", "A\r\nB") END, false},
        {HEAD TEXT FILE_("8bit", "AB") END, HEAD TEXT FILE_("8bit", "AB\r\n") END, false},
        {HEAD TEXT END, HEAD "--p q\nContent-Type: text/plain\n\nWords\nof it\n" END, true},
        {HEAD TEXT END, HEAD "--p q\r\nContent-Type: text/plain\r\n\r\nWords of it\r\n" END, false},
        {HEAD TEXT END, HEAD "--p q\r\nContent-Type: text/plain\r\n\r\nWords\r\n\r\nof it\r\n" END, false}, // a paragraph is no line end
        {HEAD TEXT TEXT END, HEAD TEXT END, false}, {HEAD TEXT END, HEAD TEXT, false}, {HEAD TEXT "more", HEAD TEXT "mo\r\nre", false},
        {"Subject: x\r\n\r\nwords\r\n", "Subject: x\n\nwords\n\n", true}, {"Subject: x\r\n\r\nAB", "Subject: x\r\n\r\nA\r\nB", false}, {"Subject: x\r\n\r\nAB", "Subject: xy\r\n\r\nAB", false},
        {"Content-Type: application/x\r\n\r\nAB", "Content-Type: application/x\r\n\r\nAB\r\n", false}, {"", "x", false}, {"", "", true}};
    for (int i = 0; i < COUNT(PAIRS); i++) CHECK((same_letter(PAIRS[i].a, PAIRS[i].b) == PAIRS[i].same && same_letter(PAIRS[i].b, PAIRS[i].a) == PAIRS[i].same) || (printf("    pair %d\n", i), false));
    // 2. An answer that does not say whether it is a draft, or that it lies among those that were sent, is no proof that it went
    WAIT(settled(), 30);
    for (int k = 0; k <= 4; k++) {
        char subject[30];
        snprintf(subject, sizeof subject, "Proof %d", k);
        LOCKED((X.no_list = true, S.lose_answer = true, X.bad_words = k));
        M.sent_ok = M.sent_bad = in_doubt = 0;
        post(9800 + k, subject, "you@x.ge", NULL, false);
        CHECK((IN_TIME(M.sent_ok + M.sent_bad, 40) && !M.sent_ok && in_doubt == 1) || (printf("    proof %d: ok %d, bad %d, in doubt %d: %s\n", k, M.sent_ok, M.sent_bad, in_doubt, M.why), false));
        LOCKED(X.bad_words = 0);
        WAIT(settled(), 30);
    }
    LOCKED(X.no_list = false);
    // Sent, and still a draft there, which the server says in a string: that is no "no", and the letter does not stay among the drafts
    LOCKED((S.half_done = true, X.draft_text = true));
    M.sent_ok = M.sent_bad = in_doubt = 0;
    const int n_was = LOCKED(S.n);
    post(9809, "Proof in quotes", "you@x.ge", NULL, false);
    bool out = false;
    for (double end = now_s() + 20; !out && now_s() < end; loop_step(.02)) out = LOCKED(S.n) > n_was && M.sent_ok && LOCKED(!S.mail[S.n - 1].draft);
    CHECK(out || (printf("    in quotes: ok %d, bad %d, in doubt %d: %s\n", M.sent_ok, M.sent_bad, in_doubt, M.why), false));
    LOCKED((S.half_done = false, X.draft_text = false));
    WAIT(settled(), 30);
    // 3. A server that reads back poorly has not proved that it has the letter
    for (int k = 1; k <= 4; k++) {
        char subject[30], what[60];
        snprintf(subject, sizeof subject, "Poor %d", k); snprintf(what, sizeof what, "you@x.ge %s;", subject);
        LOCKED(X.poor = k);
        M.sent_ok = M.sent_bad = 0; *M.why = 0;
        Draft *d = xcalloc(1, sizeof *d);
        d->id = 9810 + k; d->account = id; d->plain = true;
        d->subject = xstrdup(subject); d->text = xstrdup("Words of it");
        vec_push(&d->to, ((Addr){NULL, xstrdup("you@x.ge")}));
        vec_push(&d->files, ((OutFile){.name = xstrdup("empty.txt"), .type = xstrdup("text/plain")}));
        Op *o = op_new(OP_SEND, id);
        o->draft = d; o->temp = 9810 + k;
        engine_push(o);
        CHECK((IN_TIME(M.sent_ok + M.sent_bad, 40) && M.sent_bad && !given(what) && strstr(M.why, "did not take")) || (printf("    poor %d: ok %d, bad %d, went %d: %s\n", k, M.sent_ok, M.sent_bad, given(what), M.why), false));
        LOCKED(X.poor = 0);
        WAIT(settled(), 30);
    }
    for (int k = 5; k <= 7; k++) { // no length of them; other words of the same length; the same words
        char subject[30], what[60];
        snprintf(subject, sizeof subject, "Poor %d", k); snprintf(what, sizeof what, "you@x.ge %s;", subject);
        LOCKED(X.poor = k);
        M.sent_ok = M.sent_bad = 0; *M.why = 0;
        Draft *d = xcalloc(1, sizeof *d);
        d->id = 9810 + k; d->account = id; d->plain = true;
        d->subject = xstrdup(subject); d->text = xstrdup(k == 5 ? "x" : k == 6 ? "now here" : "a  \nb");
        vec_push(&d->to, ((Addr){NULL, xstrdup("you@x.ge")}));
        Op *o = op_new(OP_SEND, id);
        o->draft = d; o->temp = 9810 + k;
        engine_push(o);
        CHECK((IN_TIME(M.sent_ok + M.sent_bad, 40) && M.sent_ok == (k == 7) && given(what) == (k == 7) && (k == 7 || strstr(M.why, "did not take the words"))) || (printf("    poor %d: ok %d, bad %d, went %d: %s\n", k, M.sent_ok, M.sent_bad, given(what), M.why), false));
        LOCKED(X.poor = 0);
        WAIT(settled(), 30);
    }
    // It was tried, and did not reach the server. Another program has put it into Sent meanwhile: nobody has it, and that it went is not said
    LOCKED(S.down_at_sending = 1000000);
    M.sent_ok = M.sent_bad = in_doubt = 0;
    post(9818, "Moved by hand", "you@x.ge", NULL, false);
    WAIT(LOCKED(S.down_at_sending) < 1000000, 20);
    WAIT(mail_kept(), 20);
    LOCKED((S.down = 1000000, S.down_at_sending = 0));
    LOCKED(({ SMail *m = letter_there("Moved by hand"); m->draft = false, m->in_sent = true, m->changed = ++S.state; 0; }));
    again();
    LOCKED(S.down = 0);
    engine_sync();
    CHECK((IN_TIME(M.sent_ok + M.sent_bad, 40) && !M.sent_ok && in_doubt == 1 && str_eq(M.why, DOUBT_) && !given("you@x.ge Moved by hand;")) || (printf("    by hand: ok %d, bad %d, in doubt %d, went %d: %s\n", M.sent_ok, M.sent_bad, in_doubt, given("you@x.ge Moved by hand;"), M.why), false));
    WAIT(settled(), 30);
    // 4. The other one of two was written on elsewhere: it stays. And mailboxes that are no list
    for (int k = 0; k < 2; k++) {
        const char *subject = k ? "Box as a string" : "Edited elsewhere";
        LOCKED((X.lag = true, X.lag_from = S.n, X.lag_until = now_s() + 2.5, S.lose_letter = k, S.lose_draft = !k, X.edited = !k, X.box_string = k));
        M.sent_ok = 0;
        if (k) post(9821, subject, "you@x.ge", NULL, false);
        else {
            Draft *d = xcalloc(1, sizeof *d);
            d->id = 9820; d->account = id; d->plain = true; d->mark = xstrdup("abcdef0123456789abcdef77");
            d->subject = xstrdup(subject); d->text = xstrdup("x");
            Op *o = op_new(OP_DRAFT, id);
            o->draft = d; o->temp = o->draft_id = 9820;
            engine_push(o);
        }
        WAIT(LOCKED(on_server(subject)) == 2 || (k && M.sent_ok), 20);
        wait_ms(9000);
        CHECK((k || LOCKED(on_server(subject)) == 2) || (printf("    %s: %d there\n", subject, LOCKED(on_server(subject))), false));
        LOCKED((X.lag = X.edited = X.box_string = false, 0));
        WAIT(settled(), 30);
    }
    // The same with a file: in the other one there is another of the same name and as long, or the same under another id. And the two are there at the first look (the note of it: after a second)
    extern atomic_int jmap_twin_in;
    const int twin_in = atomic_exchange(&jmap_twin_in, 200);
    LOCKED(X.downloads = true);
    again();
    WAIT(settled(), 30);
    for (int k = 0; k < 4; k++) { // 0, 1: a draft, k 2, 3: a letter on its way
        char subject[30];
        snprintf(subject, sizeof subject, "File elsewhere %d", k);
        LOCKED((X.twin_files = 1 + k % 2, S.lose_letter = k > 1, S.lose_draft = k < 2, X.lag = k < 2, X.lag_from = S.n, X.lag_until = now_s() + 2.5));
        M.sent_ok = 0;
        Draft *d = xcalloc(1, sizeof *d);
        d->id = 9827 + k; d->account = id; d->plain = true; if (k < 2) d->mark = xstrdup(k ? "abcdef0123456789abcdef79" : "abcdef0123456789abcdef78"); else vec_push(&d->to, ((Addr){NULL, xstrdup("you@x.ge")}));
        d->subject = xstrdup(subject); d->text = xstrdup("x");
        OutFile f = {.name = xstrdup("a.txt"), .type = xstrdup("text/plain"), .size = 5};
        buf_str(&f.data, "paper");
        vec_push(&d->files, f);
        if (k > 1) LOCKED(X.two_made = true);
        Op *o = op_new(k > 1 ? OP_SEND : OP_DRAFT, id);
        o->draft = d; o->temp = 9827 + k; if (k < 2) o->draft_id = o->temp;
        engine_push(o);
        WAIT(k > 1 ? M.sent_ok : LOCKED(on_server(subject)) == 2, 30);
        WAIT(settled(), 30);
        const bool one = IN_TIME(LOCKED(on_server(subject)) == 1, k % 2 ? 20 : 6);
        CHECK(one == k % 2 || (printf("    %s: %d there\n", subject, LOCKED(on_server(subject))), false));
        LOCKED((X.lag = X.two_made = false, X.twin_files = 0));
    }
    // It is found only when the looks for it have long come seldom, and a hundred drafts are newer
    LOCKED((X.lag = true, X.lag_from = S.n, X.lag_until = now_s() + 6, S.lose_draft = true));
    {
        Draft *d = xcalloc(1, sizeof *d);
        d->id = 9831; d->account = id; d->plain = true; d->mark = xstrdup("abcdef0123456789abcdef80");
        d->subject = xstrdup("Found late"); d->text = xstrdup("x");
        Op *o = op_new(OP_DRAFT, id);
        o->draft = d; o->temp = o->draft_id = 9831;
        engine_push(o);
        WAIT(LOCKED(on_server("Found late")) == 2, 20);
        const int first = LOCKED(S.n);
        LOCKED(({ for (int i = 0; i < 120; i++) { char s[20]; snprintf(s, sizeof s, "newer%d@x.ge", i); new_mail("Newer", s)->draft = true; } S.state++; }));
        CHECK(IN_TIME(LOCKED(on_server("Found late")) == 1, 40) || (printf("    found late: %d there\n", LOCKED(on_server("Found late"))), false));
        LOCKED(({ for (int i = first; i < S.n; i++) if (str_eq(S.mail[i].subject, "Newer")) S.mail[i].dead = true, S.mail[i].changed = S.state + 1; S.state++; X.lag = false; }));
        engine_sync();
        WAIT(settled(), 30);
    }
    atomic_store(&jmap_twin_in, twin_in);
    // A letter with the line ends of Unix is imported, and the answer is lost. The server has written each of them with one byte more, and has sixty others that are about as long: it is there once
    memset(&imp, 0, sizeof imp);
    {
        Buf t = {0};
        buf_str(&t, "From: a@x.example\nMessage-ID: <unix@x.example>\nSubject: Old\n\n");
        for (int i = 0; i < 100; i++) buf_str(&t, "a line\n");
        LOCKED((S.takes = true, S.lose_import = true, X.line_ends = 104, S.n_took = 60));
        LOCKED(({ for (int i = 0; i < 60; i++) snprintf(S.took[i].mid, sizeof S.took[i].mid, "other%d@x.example", i), S.took[i].size = t.n + 1; 0; }));
        engine_import(id, t.p, t.n, "a", &(ImportAs){F_SEEN, 1420070400, "unix@x.example", false}, import_told, NULL);
        buf_free(&t);
        CHECK((IN_TIME(imp.came + imp.known + imp.refused, 40) && imp.came == 1 && LOCKED(S.n_took) == 61) || (printf("    of Unix: came %d, refused %d, %d there: %s\n", imp.came, imp.refused, S.n_took - 60, imp.why), false));
        LOCKED((S.takes = false, X.line_ends = 0, S.n_took = 0, X.downloads = false));
        again();
        WAIT(settled(), 30);
    }
    // The server does not say whether it has all of a letter. Was it to be deleted for that, and the order is lost on the way, and carried out later all the same, then that one may never be sent: it would vanish out of Sent
    LOCKED((X.late_gone = 1, X.mute_read = 1));
    M.sent_ok = M.sent_bad = 0;
    post(9825, "Deleted late", "you@x.ge", NULL, false);
    CHECK((IN_TIME(M.sent_ok == 1, 40) && given("you@x.ge Deleted late;") == 1) || (printf("    deleted late: ok %d, bad %d: %s\n", M.sent_ok, M.sent_bad, M.why), false));
    for (int i = 0; i < 5; i++) engine_sync(), wait_ms(1000);
    CHECK(LOCKED(on_server("Deleted late")) == 1 || (printf("    deleted late: %d there\n", LOCKED(on_server("Deleted late"))), false));
    LOCKED((X.late_gone = 0, X.late_at = 0, X.mute_read = 0));
    // The server does not say whether it has all of a letter: it is asked again of this very one, and no second one is made
    LOCKED(X.mute_read = 2);
    M.sent_ok = 0;
    post(9826, "Asked again", "you@x.ge", NULL, false);
    CHECK(IN_TIME(M.sent_ok == 1, 40));
    CHECK(LOCKED(({ int n = 0; for (int i = 0; i < S.n; i++) n += str_eq(S.mail[i].subject, "Asked again"); n; })) == 1);
    LOCKED(X.mute_read = 0);
    WAIT(settled(), 30);
    // 5. What is kept here of one identity is of that one alone
    LOCKED(X.two = true);
    again();
    WAIT(settled() && account_get(id)->identities.n == 2, 30);
    Op *o = op_new(OP_PUT, id);
    o->kind = xstrdup("Identity"); o->json = xstrdup("{\"name\":\"Me alone\",\"htmlSignature\":\"<p>mine</p>\",\"bcc\":[{\"name\":null,\"email\":\"secret@x.ge\"}]}");
    op_id(o, &o->jids, &o->n, id, "I");
    engine_push(o);
    const Account *ac = account_get(id);
    CHECK(IN_TIME(settled() && ac->identities.n == 2 && str_eq(ac->identities.v[0].name, "Me alone"), 20) && ac->identities.v[0].bcc.n == 1 && (!ac->identities.v[1].name || !*ac->identities.v[1].name) && !ac->identities.v[1].bcc.n && (!ac->identities.v[1].signature_html || !*ac->identities.v[1].signature_html));
    LOCKED(X.two = false);
    again();
    WAIT(settled(), 30);
    // 6. For a certain time, at a server that holds nothing: closing the program does not send it, and it goes when its time has come. What waited only for an Undo goes at closing
    for (int k = 0; k < 2; k++) {
        const char *subject = k ? "Only an Undo" : "In half a minute";
        char what[60];
        snprintf(what, sizeof what, "you@x.ge %s;", subject);
        Draft *d = xcalloc(1, sizeof *d);
        const i64 at = time(NULL) + 25;
        d->id = 9830 + k; d->account = id; d->plain = true; d->send_at = at;
        d->subject = xstrdup(subject); d->text = xstrdup("x");
        vec_push(&d->to, ((Addr){NULL, xstrdup("you@x.ge")}));
        M.sent_ok = M.sent_bad = 0;
        o = op_new(OP_SEND, id);
        o->draft = d; o->temp = 9830 + k; if (!k) o->name = xstrdup("later");
        engine_push(o);
        wait_ms(1000);
        engine_stop(); model_clear(); loop_step(0);
        CHECK(given(what) == k || (printf("    %s: went %d times at closing\n", subject, given(what)), false));
        engine_start(); engine_sync();
        if (k) { WAIT(settled(), 30); continue; }
        WAIT(given(what), 60);
        CHECK(time(NULL) >= at && IN_TIME(M.sent_ok == 1, 20) && given(what) == 1);
    }
    atomic_store(&jmap_pause, pause);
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
            if (how == 2) { outbox_kept = next_temp + 1; said_else = 0; engine_save_blob("outbox", "waits"); CHECK(mail_to_disk()); }
            M.sent_ok = M.sent_bad = in_doubt = 0;
            if (how < 2) LOCKED((S.cut_at = steps, S.cut_answer = how == 1)); else writes_are(steps + 1);
            memset(&every, 0, sizeof every);
            every.from = next_temp - 1, every.n = 3; // the two before it, and this one. That a letter went may be told once more after a sudden end, when nobody had noted yet that it was heard: of each it counts by itself
            post(++next_temp, what, "you@x.ge", NULL, false);
            TILL(dead() || M.sent_ok + M.sent_bad);
            if (how == 2) {
                through = !dead();
                if (!through) { run_is_over(); }
                every.of[2].times = 0; // it may have heard it while it was ending
                writes_are(-1);
                if (!through) { engine_start(); engine_sync(); WAIT(settled(), 30); wait_ms(100); }
                // What counts is the outbox on the disk, whichever run heard it. In one run each letter is told of once at most, also where the end came between the
                // news and the forgetting of the order (1305); nothing else comes after "sent", and no word of another letter
                char *is = engine_load_blob("outbox");
                outbox_kept = 0;
                const int went = given(want);
                const bool doubt = str_eq(is, "failed") && in_doubt == 1 && !M.sent_ok, sent = str_eq(is, "gone") && !in_doubt && !M.sent_bad && M.sent_ok <= 1, never = !through && !order_there && str_eq(is, "waits") && !M.sent_ok && !M.sent_bad; // never: the end came before the order was on the disk. What lies in the outbox is then read by a new start, which finds no order, and the person is told (no_order, test_model doubt_without_order)
                CHECK(((went == 1 && (sent || doubt)) || (!went && (never || doubt))) && every.of[0].times <= 1 && every.of[1].times <= 1 && every.of[2].times <= 1 && !said_else && !LOCKED(S.wrongly_gone) ? true : (printf("    ended after write %d: given %d, the outbox says %s, ok %d, bad %d, doubt %d, %d times of another letter, told of it %d, of those before %d and %d, wrongly gone %d\n", steps + 1, went, is ? is : "nothing", M.sent_ok, M.sent_bad, in_doubt, said_else, every.of[2].times, every.of[0].times, every.of[1].times, LOCKED(S.wrongly_gone)), false));
                free(is);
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
    every.n = 0;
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
            if (how < 2) LOCKED((S.cut_at = steps, S.cut_answer = how == 1)); else writes_are(steps + 1);
            send_several(++next_temp, 0, false);
            TILL(dead() || M.sent_ok + M.sent_bad);
            bool told = M.sent_ok;
            if (how == 2) {
                through = !dead();
                if (!through) { run_is_over(); }
                writes_are(-1);
                if (!through) { engine_start(); engine_sync(); WAIT(settled(), 40); wait_ms(100); }
            } else { WAIT(settled(), 10); through = LOCKED(S.cut_at) > 0; LOCKED(S.cut_at = 0); }
            int g[] = {given("you@x.ge "), given("cc@x.ge "), given("hid@x.ge "), given("den@x.ge ")}, most = 0, least = 9;
            for (int i = 0; i < 4; i++) most = MAX(most, g[i]), least = MIN(least, g[i]);
            bool never = how == 2 && !order_there && !most && !in_doubt && !M.sent_ok; // killed before all of it was on the disk
            CHECK((most <= 1 && (never || in_doubt || (!most && M.sent_bad == 1 && *M.why) || (least == 1 && (told || M.sent_ok))) && !lies(true) && !LOCKED(S.wrongly_gone)) ||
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
        writes_are(steps);
        push_secret(OP_SEND, ++next_temp, was, true, NULL);
        TILL(dead() || M.sent_ok + M.sent_bad);
        through = !dead();
        bool told = M.sent_ok;
        if (!through) { run_is_over(); }
        writes_are(-1);
        if (!through) { engine_start(); engine_sync(); }
        WAIT(settled(), 30);
        wait_ms(100);
        int lie = 0, drafts = 0, times = given("you@x.ge ");
        pthread_mutex_lock(&S.mu);
        for (int i = 0; i < S.n; i++) if (!S.mail[i].dead && strstr(S.mail[i].mid, mid)) S.mail[i].draft ? drafts++ : lie++;
        pthread_mutex_unlock(&S.mu);
        bool never = !order_there && !told && !M.sent_ok && !in_doubt && !times && !lie; // killed before the order was on the disk: it is in doubt as before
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
// The disk had no room for the copy of a file, and then the letter failed for another reason: its order is over, and the copy is still missing. Until it is written nothing is
// called kept, for the person deletes his file on that word (784)
static void failed_and_unsealed(void) {
    enum { FROM_DISK, PASTED, GONE, OVER, WAYS };
    char path[300], letter[17], key[80];
    snprintf(path, sizeof path, "%s/file-784", dir_data());
    for (int way = 0; way < WAYS; way++) {
        WAIT(settled() && mail_kept(), 20);
        snprintf(letter, sizeof letter, "%016x", 0x784000 + way);
        CHECK(write_file(path, "paper", 5, 0600));
        M.sent_bad = 0;
        atomic_store(&no_files, true);
        Draft *d = xcalloc(1, sizeof *d);
        d->id = 7840 + way; d->account = id; d->encrypt = true; d->rev = 3; // and it is not finished: that is refused
        snprintf(d->letter, sizeof d->letter, "%s", letter);
        d->subject = xstrdup("Unsealed"); d->text = xstrdup("x"); d->plain = true;
        vec_push(&d->to, ((Addr){NULL, xstrdup("you@x.ge")}));
        OutFile f = {.name = xstrdup("a.txt"), .type = xstrdup("text/plain"), .size = 5, .mark = xstrdup(MARK_A)};
        if (way == PASTED) buf_str(&f.data, "paper"); else f.path = xstrdup(path), f.stamp = draft_stamp(path);
        vec_push(&d->files, f);
        Op *o = op_new(OP_SEND, id);
        o->draft = d; o->temp = 7840 + way;
        engine_push(o);
        engine_sync();
        WAIT(M.sent_bad == 1 && M.last_sent == 7840 + way, 20);
        for (double end = now_s() + 1.5; now_s() < end;) { loop_step(.01); if (mail_kept()) break; }
        CHECK(!mail_kept() && !engine_back_has(letter, 3, 0));
        if (way == GONE) unlink(path); // its bytes were read while it was there: as soon as there is room they are written
        else if (way == OVER) { engine_back_gone(letter, 3, 1); WAIT(mail_kept(), 5); } // nobody wants it any more
        atomic_store(&no_files, false);
        WAIT(mail_kept(), 15);
        const bool there = way != OVER;
        CHECK(engine_back_has(letter, 3, 0) == there);
        Buf b = {0};
        kept_back_name(letter, 3, 0, key);
        CHECK(!there || (jmap_kept_get(key, &b) && b.n == 5 && !memcmp(b.p, "paper", 5)));
        buf_free(&b);
        if (way == OVER) { wait_ms(300); CHECK(!engine_back_has(letter, 3, 0)); }
        engine_back_gone(letter, 3, 1);
        CHECK(!engine_back_has(letter, 3, 0) && mail_kept());
    }
    // The program ends while one of them still waits: nothing hangs, and nothing is counted in the next run
    atomic_store(&no_files, true);
    CHECK(write_file(path, "paper", 5, 0600));
    M.sent_bad = 0;
    Draft *d = xcalloc(1, sizeof *d);
    d->id = 7850; d->account = id; d->encrypt = true; d->rev = 3;
    snprintf(d->letter, sizeof d->letter, "%016x", 0x784050);
    d->subject = xstrdup("Unsealed"); d->text = xstrdup("x"); d->plain = true;
    vec_push(&d->to, ((Addr){NULL, xstrdup("you@x.ge")}));
    vec_push(&d->files, ((OutFile){.name = xstrdup("a.txt"), .type = xstrdup("text/plain"), .size = 5, .path = xstrdup(path), .stamp = draft_stamp(path)}));
    Op *o = op_new(OP_SEND, id);
    o->draft = d; o->temp = 7850;
    engine_push(o);
    engine_sync();
    WAIT(M.sent_bad == 1, 20);
    CHECK(!mail_kept());
    again();
    atomic_store(&no_files, false);
    WAIT(settled() && mail_kept(), 20);
    unlink(path);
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
    LOCKED(S.by_proxy = true);
    again();
    WAIT(settled() || account_get(id)->state == ACC_OFFLINE, 5);
    CHECK(account_get(id)->state != ACC_OFFLINE || account_get(id)->proxy); // then the bar says what the proxy says
    M.sent_ok = 0;
    LOCKED(S.down = 0);
    int up = LOCKED(S.uploads);
    engine_sync();
    WAIT(M.last_sent == 970 && M.sent_ok == 1, 20);
    CHECK(given("No room;") == 1 && LOCKED(S.uploads) == up + 1);
    WAIT(account_get(id)->state == ACC_OK, 5);
    CHECK(!account_get(id)->proxy);
    LOCKED(S.by_proxy = false);
    // It lies on the disk and goes out, but that it did cannot be written down any more: the next run finds it on the server. That is so when the person signs out as well;
    // else what the disk did not take is there from memory, the outbox with it, and nobody has to be told once more
    WAIT(settled(), 5);
    LOCKED(S.down = 1000000);
    post(971, "Forgotten", "you@x.ge", NULL, false);
    WAIT(mail_kept(), 3); // or a worker is at the file at this moment
    LOCKED((S.full_at = "you@x.ge", S.down = 0));
    engine_sync();
    WAIT(given("Forgotten;") == 1, 15);
    WAIT(settled(), 5);
    engine_stop(); model_clear(); loop_step(0);
    mail_files_drop();
    atomic_store(&no_space, false);
    engine_start();
    WAIT(M.last_sent == 971 && M.sent_ok == 1, 20);
    WAIT(settled(), 5);
    CHECK(given("Forgotten;") == 1 && LOCKED(on_server("Forgotten")) == 1 && mail_kept());
    WAIT(settled(), 5);
    LOCKED(S.down = 1000000);
    post(979, "Remembered", "you@x.ge", NULL, false);
    WAIT(mail_kept(), 3);
    LOCKED((S.full_at = "you@x.ge", S.down = 0));
    engine_sync();
    WAIT(M.last_sent == 979 && M.sent_ok == 2 && settled(), 15);
    engine_stop(); model_clear(); loop_step(0);
    atomic_store(&no_space, false);
    engine_start();
    WAIT(account_get(id) && account_get(id)->state == ACC_OK && settled(), 20);
    CHECK(given("Remembered;") == 1 && LOCKED(on_server("Remembered")) == 1 && !(M.sent_ok + M.sent_bad) && !engine_pending());
    WAIT(mail_kept(), 5);
    // The disk takes nothing at all, not even that it is tried: then it does not go, that is said, and with room on the disk it goes by itself, once. Or in the next run
    for (int way = 0; way < 2; way++) {
        const char *subject = way ? "Waits over the end" : "Waits for room";
        char what[60];
        snprintf(what, sizeof what, "%s;", subject);
        M.sent_ok = M.sent_bad = in_doubt = 0;
        LOCKED(S.down = 1000000);
        post(972 + way, subject, "you@x.ge", NULL, false);
        WAIT(mail_kept(), 3);
        atomic_store(&no_space, true);
        LOCKED(S.down = 0);
        engine_sync();
        WAIT(account_get(id)->error && strstr(account_get(id)->error, "Letters wait here"), 10);
        wait_ms(500);
        CHECK(!given(what) && !LOCKED(on_server(subject)) && !(M.sent_ok + M.sent_bad));
        if (way) { engine_stop(); model_clear(); loop_step(0); }
        atomic_store(&no_space, false);
        if (way) engine_start();
        WAIT(M.sent_ok == 1, 30);
        WAIT(settled() && mail_kept(), 10);
        CHECK(given(what) == 1 && !M.sent_bad && !in_doubt);
        if (!way) WAIT(!account_get(id)->error, 40);
    }
}
static char *up_err;
static void on_up(const char *blob, const char *err, float p, void *user) { (void)p; if (err) up_err = xstrdup(err); if (blob && user) *(char **)user = xstrdup(blob); }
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
    const double wait = jmap_end_wait;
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
    jmap_end_wait = wait;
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
    bool often = true;
    for (int i = 0; i < 4 && often; i++) { // and not more often than it should be. What came before may still be under way, on a busy machine for some seconds
        const int before = LOCKED(S.requests);
        const double from = now_s();
        while (now_s() < from + 2) loop_step(0.05);
        const int asked = LOCKED(S.requests) - before;
        often = asked > 6 * (1 + now_s() - from); // the one that was under way counts too
        if (often) printf("    asked %d times in %.1f s\n", asked, now_s() - from);
    }
    CHECK(!often);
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
        extern atomic_int jmap_renew_pause;
        jmap_renew_pause = 0;
        const int before = LOCKED((S.access += 100, S.refreshes)); // all that is out there is void. In one: a worker that is just asking renews at once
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
// The script of the rules (714)
static bool script_is(const char *text) { return LOCKED(str_eq(S.script[S.on].text, text)); }
static bool told_of(const char *text) { char *is = engine_load_blob(({ static char k[30]; snprintf(k, sizeof k, "sieve-%d", id); k; })); const bool yes = str_eq(is, text); free(is); return yes; }
static void script_push(const char *text, const char *from) {
    Op *o = op_new(OP_SIEVE, id);
    o->name = xstrdup("fosta"); o->json = xstrdup(text); o->parent = xmalloc(20);
    snprintf(o->parent, 20, "%016llx", (unsigned long long)hash_str(from));
    engine_push(o);
}
static void scripts(void) {
    static const char ONE[] = "# one\nkeep;\n", TWO[] = "# two\nkeep;\n", THREE[] = "# three\nstop;\n", RACE[] = "# webmail\nkeep;\n";
    WAIT(settled(), 20);
    LOCKED((S.sieve = true, script_there("# left over\n"), script_there(ONE), 0));
    again();
    WAIT(settled() && told_of(ONE), 20);
    M.failed = 0;
    script_push(TWO, ONE);
    WAIT(settled() && script_is(TWO) && told_of(TWO), 20);
    // Built from another one than is there: nothing is written, and the model gets what is there
    LOCKED((script_there(RACE), 0));
    int sets = LOCKED(S.script_sets);
    script_push(THREE, TWO);
    WAIT(settled() && told_of(RACE), 20);
    CHECK(script_is(RACE) && LOCKED(S.script_sets) == sets && !M.failed);
    // Somebody writes between our look and our order: the server refuses it (ifInState), and the next look sees it
    script_push(TWO, RACE);
    WAIT(settled() && script_is(TWO) && told_of(TWO), 20);
    wait_ms(200);
    LOCKED(S.race = 1);
    sets = LOCKED(S.script_sets);
    script_push(THREE, TWO);
    WAIT(settled() && told_of(RACE), 20);
    CHECK(script_is(RACE) && LOCKED(S.script_sets) == sets && !M.failed && !LOCKED(S.race));
    // The answer is lost: it is there already, and nobody writes it twice, or thinks that it is another one's
    LOCKED(S.lose_script = true);
    script_push(ONE, RACE);
    WAIT(settled() && script_is(ONE) && told_of(ONE), 40);
    CHECK(!M.failed && LOCKED(S.script_sets) == sets + 1);
    // What is there cannot be read just now: it is not written over unseen. An order from before there was a mark (no parent) is not carried out either
    LOCKED((script_there("# not to be read\nkeep;\n"), S.no_script = 2));
    sets = LOCKED(S.script_sets);
    script_push(TWO, ONE);
    for (int i = 0; i < 200 && !(settled() && told_of("# not to be read\nkeep;\n")); i++) engine_sync(), wait_ms(50);
    CHECK(script_is("# not to be read\nkeep;\n") && told_of("# not to be read\nkeep;\n") && LOCKED(S.script_sets) == sets && !M.failed);
    Op *o = op_new(OP_SIEVE, id);
    o->name = xstrdup("fosta"); o->json = xstrdup(TWO);
    engine_push(o);
    WAIT(settled(), 20);
    CHECK(script_is("# not to be read\nkeep;\n") && !M.failed);
    LOCKED(S.sieve = false);
    again();
    WAIT(settled(), 20);
}
// Every search hears its end, once, and how it ended (719, 720)
static int ends_of(int token, SearchEnd *how) { int n = 0; for (int i = 0; i < search_ends.n; i++) if (search_ends.v[i].token == token) n++, *how = search_ends.v[i].end; return n; }
static bool ended(int token, SearchEnd want) { SearchEnd is = SEARCH_GOES_ON; const int n = ends_of(token, &is); if (n == 1 && is == want) return true; printf("    search %d: ended %d times, %d, not %d\n", token, n, is, want); return false; }
static void searches(void) {
    WAIT(settled(), 20);
    static int token = 5000;
    SearchEnd how = SEARCH_GOES_ON;
    #define ENDED(t, want, wait) for (double end_ = now_s() + (wait); now_s() < end_ && !ends_of(t, &how);) loop_step(.01); wait_ms(30); CHECK(ended(t, want))
    const int all = LOCKED(({ int n = 0; for (int i = 0; i < S.n; i++) n += !S.mail[i].dead && !S.mail[i].ghost; n; }));
    CHECK(all > SEARCH_FULL);
    M.found = 0; M.search_token = ++token;
    engine_search(id, "one", token);
    ENDED(token, SEARCH_MOST, 20);
    CHECK(M.found == 1050); // S.page: a server that gives fewer at once than it is asked for is asked on
    // Typed on: each that was overtaken says so, wherever it was
    for (int i = 0; i < 24; i++) {
        engine_search(id, "hello", ++token);
        for (double end = now_s() + i * .002; now_s() < end;) loop_step(.001);
        engine_search(id, "helloo", ++token);
        ENDED(token, SEARCH_MOST, 20);
        ends_of(token - 1, &how);
        CHECK((how == SEARCH_CUT || (i && how == SEARCH_MOST)) && ended(token - 1, how));
    }
    LOCKED((S.no_query = 1, 0));
    engine_search(id, "one", ++token);
    ENDED(token, SEARCH_FAILED, 20);
    LOCKED((S.no_query = 0, S.down = 1000000));
    engine_search(id, "one", ++token);
    ENDED(token, SEARCH_OFFLINE, 20);
    engine_search(id, "one", ++token); // and now it is known that there is no connection
    ENDED(token, SEARCH_OFFLINE, 20);
    LOCKED(S.down = 0);
    engine_sync();
    WAIT(settled(), 30);
    engine_search(id + 1000, "one", ++token);
    CHECK(ended(token, SEARCH_OFFLINE));
    engine_search(id, "in:anywhere", ++token); // that asks for nothing
    CHECK(ended(token, SEARCH_DONE));
    #undef ENDED
}
// A mailbox goes, and the server has letters in it that we have not seen: what the question said about them is done, and nothing else (781)
static void box_with_letters(void) {
    WAIT(settled(), 20);
    const int first = LOCKED(S.n), made = LOCKED(S.boxes_made);
    LOCKED((new_mail("Only there", "onlythere"), new_mail("Only there too", "onlythere2"), new_mail("In both", "inboth"), 0));
    #define PUT_THERE() LOCKED(({ for (int i = 0; i < 3; i++) { SMail *m = &S.mail[first + i]; m->dead = false; m->in_b = true; m->trash = i == 2; m->changed = ++S.state; } S.b_gone = false; S.b_asked = 0; 0; }))
    #define LIES(i, field) LOCKED(S.mail[first + (i)].field)
    #define DELETES(account_, kind_) ({ Op *o_ = op_new(OP_BOX_DEL, account_); op_id(o_, &o_->jids, &o_->n, account_, "b"); if (kind_) o_->kind = xstrdup(kind_); M.failed = 0; engine_push(o_); wait_ms(100); })
    LOCKED(S.b_can_go = true);
    PUT_THERE();
    DELETES(id, FOR_GOOD);
    WAIT(settled() && LOCKED(S.b_gone), 20);
    CHECK(LOCKED(S.b_asked) == 1 && LIES(0, dead) && LIES(1, dead) && !LIES(2, dead) && LIES(2, trash) && !M.failed);
    PUT_THERE();
    DELETES(id, NULL);
    WAIT(settled() && LOCKED(S.b_gone), 20);
    CHECK((!LIES(0, dead) && !LIES(1, dead) && !LIES(2, dead) && LIES(0, trash) && LIES(1, trash) && !M.failed) || (({ for (int i = 0; i < 3; i++) printf("    %d: dead %d, trash %d, b %d\n", i, LIES(i, dead), LIES(i, trash), LIES(i, in_b)); }), printf("    failed %d: %s\n", M.failed, M.why), false));
    // Somebody else's, and nobody knows his trash: none is made for him. It stays, with its letters
    LOCKED((S.denies = "", S.no_trash = true));
    PUT_THERE();
    again();
    WAIT(settled() && ({ int k = 0; for (int i = 0; i < account_count(); i++) if (account_at(i)->parent == id) k = account_at(i)->id; k && account_get(k)->state == ACC_OK && account_get(k)->sync >= 1; }), 40);
    int k = 0;
    for (int i = 0; i < account_count(); i++) if (account_at(i)->parent == id) k = account_at(i)->id;
    DELETES(k, NULL);
    WAIT(M.failed, 20);
    CHECK((strstr(M.why, "no trash") && LOCKED(S.boxes_made) == made && !LOCKED(S.b_gone)) || (printf("    %s; %d made\n", M.why, LOCKED(S.boxes_made) - made), false));
    for (int i = 0; i < 3; i++) CHECK(!LIES(i, dead) && LIES(i, in_b) && LIES(i, trash) == (i == 2));
    DELETES(k, FOR_GOOD);
    WAIT(LOCKED(S.b_gone), 20);
    CHECK(LIES(0, dead) && LIES(1, dead) && !LIES(2, dead) && LOCKED(S.boxes_made) == made);
    LOCKED((S.b_can_go = S.b_gone = S.no_trash = false, S.denies = NULL));
    again();
    WAIT(settled() && model_box_id(id, "b") && account_count() == 1, 40);
    // Called otherwise by another program, or put somewhere else: that is said, once, and not when we first hear of it (782)
    wait_ms(300);
    boxes_called = 0;
    LOCKED(S.b_name = "Job");
    engine_sync();
    WAIT(boxes_called && settled(), 20);
    CHECK(boxes_called == 1 && box_called == model_box_id(id, "b"));
    LOCKED(S.b_under = "\"trash\"");
    engine_sync();
    WAIT(boxes_called == 2 && settled(), 20);
    LOCKED(new_mail("Only a number", "onlyanumber"));
    engine_sync();
    WAIT(settled() && by_subject(id, "Only a number"), 20);
    again();
    WAIT(settled() && model_box_id(id, "b"), 20);
    wait_ms(300);
    CHECK(boxes_called == 2);
    LOCKED((S.b_name = S.b_under = NULL, 0));
    engine_sync();
    WAIT(boxes_called == 3, 20);
    #undef PUT_THERE
    #undef LIES
    #undef DELETES
}
// A mailbox that was deleted here a moment ago, and the server does not know it yet (723)
static void box_stays_away(void) {
    WAIT(settled(), 20);
    const int away = model_box_id(id, "b"), n = box_count();
    CHECK(away);
    box_away = away;
    LOCKED(new_mail("A new number", "newnumber"));
    engine_sync();
    WAIT(settled() && by_subject(id, "A new number"), 20);
    wait_ms(300);
    int is = 0;
    for (int i = 0; i < box_count(); i++) is += str_eq(box_at(i)->jid, "b");
    CHECK((is == 1 && box_count() == n) || (printf("    it is there %d times\n", is), false)); // the one of the stub, that box_get does not know
    box_away = 0;
    again();
    WAIT(settled() && model_box_id(id, "b"), 20);
}
static void filters(void) {
    static const struct { const char *q, *f; } Q[] = {
        {"hello", "{\"text\":\"hello\"}"}, {"", NULL}, {"in:anywhere", NULL}, {"from:ana subject:\"two words\"", "{\"operator\":\"AND\",\"conditions\":[{\"from\":\"ana\"},{\"subject\":\"two words\"}]}"},
        {"a OR -is:unread", "{\"operator\":\"OR\",\"conditions\":[{\"text\":\"a\"},{\"operator\":\"NOT\",\"conditions\":[{\"notKeyword\":\"$seen\"}]}]}"},
        {"on:2026-12-24", NULL}, {"larger:2M", "{\"minSize\":2097152}"}, {"in:b", "{\"inMailbox\":\"b\"}"}, {"to:me", "{\"operator\":\"OR\",\"conditions\":[{\"to\":\"me@x.ge\"},{\"cc\":\"me@x.ge\"}]}"},
        {"x) y", "{\"operator\":\"AND\",\"conditions\":[{\"text\":\"x\"},{\"text\":\"y\"}]}"}, {"\"", NULL}, {"((((", NULL}, {"-", "{\"text\":\"-\"}"},
        // Where the server cannot be asked just that: more, and never less (721)
        {"has:image", "{\"hasAttachment\":true}"}, {"-has:image", NULL}, {"a -has:image", "{\"text\":\"a\"}"}, {"a OR -has:image", NULL}, {"-(a has:image)", NULL}, {"-(a OR has:image)", "{\"operator\":\"NOT\",\"conditions\":[{\"text\":\"a\"}]}"}, {"-(b (c -has:pdf))", "{\"operator\":\"NOT\",\"conditions\":[{\"operator\":\"AND\",\"conditions\":[{\"text\":\"b\"},{\"operator\":\"AND\",\"conditions\":[{\"text\":\"c\"},{\"operator\":\"NOT\",\"conditions\":[{\"operator\":\"AND\",\"conditions\":[{\"hasAttachment\":true},{\"text\":\"pdf\"}]}]}]}]}]}"},
        {"-\"to be\"", NULL}, {"-tobe", "{\"operator\":\"NOT\",\"conditions\":[{\"text\":\"tobe\"}]}"}, {"--\"to be\"", "{\"operator\":\"NOT\",\"conditions\":[{\"operator\":\"NOT\",\"conditions\":[{\"text\":\"to be\"}]}]}"},
        {"has:nonsense", NULL}, {"in:nowhere", "{\"hasKeyword\":\"$nothing\"}"}, {"is:snoozed", "{\"hasKeyword\":\"$nothing\"}"}, {"-filename:a", NULL}};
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
static void answers_weighed(void) { // what is no answer: done and not done at once, marks that are none, pages that nobody knows the end of
    extern bool jmap_answer_good(const char *call, const char *answer);
    static const struct { bool good; const char *call, *answer; } T[] = {
        {true, "[\"EmailSubmission/set\",{\"create\":{\"s\":{}}},\"0\"]", "{\"created\":{\"s\":{\"id\":\"x\"}}}"},
        {true, "[\"EmailSubmission/set\",{\"create\":{\"s\":{}}},\"0\"]", "{\"created\":null,\"notCreated\":{\"s\":{\"type\":\"rateLimit\"}}}"},
        {false, "[\"EmailSubmission/set\",{\"create\":{\"s\":{}}},\"0\"]", "{\"created\":{\"s\":{\"id\":false}},\"notCreated\":{\"s\":{\"type\":\"rateLimit\"}}}"},
        {false, "[\"EmailSubmission/set\",{\"create\":{\"s\":{}}},\"0\"]", "{\"created\":{\"s\":{\"id\":\"x\"}},\"notCreated\":{\"s\":{\"type\":\"rateLimit\"}}}"},
        {false, "[\"Email/set\",{\"update\":{\"m\":{}}},\"0\"]", "{\"updated\":{\"m\":null},\"notUpdated\":{\"m\":{\"type\":\"forbidden\"}}}"},
        {false, "[\"Email/set\",{\"destroy\":[\"m\"]},\"0\"]", "{\"destroyed\":[\"m\"],\"notDestroyed\":{\"m\":{\"type\":\"forbidden\"}}}"},
        {true, "[\"Email/get\",{\"ids\":[\"m\"],\"properties\":[\"id\",\"keywords\"]},\"0\"]", "{\"list\":[{\"id\":\"m\",\"keywords\":{\"$draft\":true}}]}"},
        {true, "[\"Email/get\",{\"ids\":[\"m\"],\"properties\":[\"id\"]},\"0\"]", "{\"list\":[{\"id\":\"m\"}]}"},
        {false, "[\"Email/get\",{\"ids\":[\"m\"],\"properties\":[\"id\",\"keywords\"]},\"0\"]", "{\"list\":[{\"id\":\"m\",\"keywords\":false}]}"},
        {false, "[\"Email/get\",{\"ids\":[\"m\"],\"properties\":[\"id\",\"keywords\"]},\"0\"]", "{\"list\":[{\"id\":\"m\"}]}"},
        {false, "[\"Email/get\",{\"ids\":[\"m\"],\"properties\":[\"id\",\"keywords\"]},\"0\"]", "{\"list\":[{\"id\":\"m\",\"keywords\":{\"$draft\":false}}]}"},
        {false, "[\"Email/get\",{\"ids\":[\"m\"],\"properties\":[\"id\",\"mailboxIds\"]},\"0\"]", "{\"list\":[{\"id\":\"m\",\"mailboxIds\":[\"a\"]}]}"},
        {true, "[\"ContactCard/changes\",{\"sinceState\":\"1\"},\"0\"]", "{\"newState\":\"2\",\"hasMoreChanges\":false,\"created\":[],\"updated\":[],\"destroyed\":[]}"},
        {false, "[\"ContactCard/changes\",{\"sinceState\":\"1\"},\"0\"]", "{\"newState\":\"2\",\"hasMoreChanges\":\"true\",\"created\":[],\"updated\":[],\"destroyed\":[]}"},
        {false, "[\"ContactCard/changes\",{\"sinceState\":\"1\"},\"0\"]", "{\"newState\":\"2\",\"created\":[],\"updated\":[],\"destroyed\":[]}"}};
    extern u64 jmap_answers_bad(const char *calls, int n, const char *responses);
    static const char SENT[] = "[\"EmailSubmission/set\",{\"create\":{\"s\":{}},\"onSuccessUpdateEmail\":{}},\"0\"]", NOT[] = "[\"EmailSubmission/set\",{\"notCreated\":{\"s\":{\"type\":\"rateLimit\"}}},\"0\"]",
                      YES[] = "[\"EmailSubmission/set\",{\"created\":{\"s\":{\"id\":\"x\"}}},\"0\"]", MOVED[] = "[\"Email/set\",{\"updated\":{\"m\":null}},\"0\"]";
    static const struct { const char *r[2]; u64 bad; } TWO[] = {{{YES, MOVED}, 0}, {{YES, YES}, 0}, {{NOT, YES}, 3}, {{YES, NOT}, 3}}; // one call answered twice, and differently: nobody knows which
    for (int i = 0; i < COUNT(TWO); i++) { char all[600]; snprintf(all, sizeof all, "[%s,%s]", TWO[i].r[0], TWO[i].r[1]); CHECK(jmap_answers_bad(SENT, 1, all) == TWO[i].bad || (printf("    %s\n", all), false)); }
    for (int i = 0; i < COUNT(T); i++) CHECK(jmap_answer_good(T[i].call, T[i].answer) == T[i].good || (printf("    %s\n    %s\n", T[i].call, T[i].answer), false));
}
static void maps(void) {
    answers_weighed();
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
    CHECK(str_eq(e.rrule, "FREQ=MONTHLY;INTERVAL=2;UNTIL=20201024T020000Z;BYDAY=-1MO,FR;BYMONTH=3,11;BYSETPOS=-1;WKST=SU\nRDATE:20200303T161500Z")); // the day that is called x is none of the rule's
    CHECK(e.alarms.n == 2 && e.alarms.v[0] == 1500 && e.alarms.v[1] == -1565);
    // Out and in again
    char *json = event_to_json(&e, NULL, "c1");
    CalEvent f = parse_event(json);
    CHECK(f.start == e.start && f.end == e.end && str_eq(f.rrule, e.rrule) && f.exdates.n == 1 && f.exdates.v[0] == e.exdates.v[0] && !f.busy && f.cancelled && str_eq(f.zone, e.zone));
    free(json);
    json = event_to_json(&f, &e, NULL);
    CHECK(str_eq(json, "{}")); // nothing got lost or invented on the way
    free(json);
    // Another zone, and the same moment deleted: it goes by another name there. All day: by the date
    CalEvent other = f;
    other.zone = "America/New_York";
    json = event_to_json(&other, &f, NULL);
    CHECK(str_ifind(json, "\"recurrenceOverrides/2020-02-04T11:15:00\":{\"excluded\":true}") && str_ifind(json, "\"recurrenceOverrides/2020-02-04T17:15:00\":null"));
    free(json);
    // One day of a series that is not here, there and back; and it becomes the series itself, which cannot have both
    {
        CalEvent day = parse_event("{\"title\":\"One day\",\"uid\":\"d\",\"start\":\"2031-03-04T15:00:00\",\"timeZone\":\"Asia/Tbilisi\",\"duration\":\"PT1H\",\"recurrenceId\":\"2031-03-04T09:00:00\",\"recurrenceIdTimeZone\":\"Europe/Berlin\"}");
        CHECK(day.recurrence == time_parse_iso("2031-03-04T08:00:00Z") && day.start == time_parse_iso("2031-03-04T11:00:00Z"));
        json = event_to_json(&day, NULL, "c1");
        CalEvent back = parse_event(json);
        CHECK(back.recurrence == day.recurrence && back.start == day.start);
        free(json);
        json = event_to_json(&back, &day, NULL); CHECK(str_eq(json, "{}")); free(json);
        back.recurrence = 0;
        json = event_to_json(&back, &day, NULL); CHECK(str_eq(json, "{\"recurrenceId\":null,\"recurrenceIdTimeZone\":null}")); free(json);
        event_clear(&back); event_clear(&day);
    }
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
    { // one who asks and is no guest: he is named all the same, or the day would be nobody's (1286)
        bool jmap_event_from_json(const Json *j, CalEvent *e, bool (*mine)(const char *email, void *user), void *user);
        static const char DAY[] = "{\"id\":\"d\",\"uid\":\"u\",\"title\":\"Kiln\",\"start\":\"2031-03-03T10:00:00\",\"duration\":\"PT1H\",\"timeZone\":\"Asia/Tbilisi\",\"organizerCalendarAddress\":\"mailto:ana@x.ge\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:me@x.ge\",\"participationStatus\":\"accepted\"}}}";
        Arena own = {0};
        CalEvent x = {0};
        CHECK(jmap_event_from_json(json_parse(&own, DAY, strlen(DAY)), &x, NULL, NULL) && x.guests.n == 2 && !x.guests.v[0].organizer && x.guests.v[1].organizer && str_eq(x.guests.v[1].email, "ana@x.ge"));
        event_clear(&x);
        arena_free(&own);
    }
    CHECK(kw_snooze_time("fosta-snooze-1893456000") == 1893456000 && !kw_snooze_time("$seen") && flag_of_kw("$FLAGGED") == F_STAR && str_eq(kw_of_flag(F_SEEN), "$seen") && !kw_of_flag(F_ATTACH));
}
// What the server has of a series: the object, with each changed day laid over it
static char *as_stored(const CalEvent *e, const CalEvent *const *v, int n) {
    char *json = event_to_json(e, NULL, "c1");
    for (int i = 0; i < n; i++) {
        if (!v[i]->recurrence || !str_eq(v[i]->uid, e->uid)) continue;
        char *day = event_exception_json(e, v[i]->recurrence, v[i]), *with = object_patched_json(json, day);
        free(day); free(json);
        json = with;
    }
    return json;
}
static void as_read(const char *json, SomeEvents *out) {
    int jmap_event_exceptions(Arena *a, const Json *j, Json ***days, const char ***ids);
    i64 jmap_event_occurrence(const Json *j, const char *id);
    Arena a = {0};
    const Json *j = json_parse(&a, json, strlen(json));
    Json **days;
    const char **ids;
    CalEvent *e = xcalloc(1, sizeof *e);
    CHECK(jmap_event_from_json(j, e, NULL, NULL));
    vec_push(out, e);
    for (int i = 0, n = jmap_event_exceptions(&a, j, &days, &ids); i < n; i++) {
        e = xcalloc(1, sizeof *e);
        CHECK(jmap_event_from_json(days[i], e, NULL, NULL));
        e->recurrence = jmap_event_occurrence(j, ids[i]);
        vec_push(out, e);
    }
    arena_free(&a);
}
static void single_dates(void) { // RDATE: the server has them among the days that are not like the others (687)
    static const struct { const char *rrule, *rule; } CASES[] = {{"RDATE:20260304T090000Z,20260407T080000Z", NULL}, {"FREQ=WEEKLY;COUNT=3;BYDAY=TU\nRDATE:20260304T090000Z,20260407T080000Z", "weekly"}, {"RDATE:20260304T090000Z,20260407T080000Z\nFREQ=WEEKLY;COUNT=3;BYDAY=TU", "weekly"}};
    for (int i = 0; i < COUNT(CASES); i++) {
        CalEvent e = {.uid = "s", .title = "Single", .zone = "Europe/Berlin", .start = time_parse_iso("2026-03-03T09:00:00Z"), .end = time_parse_iso("2026-03-03T10:00:00Z"), .busy = true, .rrule = (char *)CASES[i].rrule};
        char *json = event_to_json(&e, NULL, "c1");
        Arena a = {0};
        const Json *j = json_parse(&a, json, strlen(json)), *more = json_get(j, "recurrenceOverrides");
        CHECK(str_eq(json_str(json_get(j, "recurrenceRule"), "frequency"), CASES[i].rule) && !strstr(json, "RDATE"));
        CHECK(more && more->len == 2 && json_get(more, "2026-03-04T10:00:00") && !json_get(more, "2026-03-04T10:00:00")->len && json_get(more, "2026-04-07T10:00:00")); // by the clocks there
        arena_free(&a);
        CalEvent f = parse_event(json);
        i64 x[9], y[9];
        int n = rrule_expand(&e, 0, 1ll << 40, x, 9);
        CHECK(n == (CASES[i].rule ? 5 : 3) && rrule_expand(&f, 0, 1ll << 40, y, 9) == n && !memcmp(x, y, (size_t)n * sizeof *x));
        free(json);
        json = event_to_json(&f, &e, NULL); CHECK(str_eq(json, "{}")); free(json);
        // One is deleted, one taken out, another put in; and all come back
        CalEvent g = f;
        g.rrule = CASES[i].rule ? "FREQ=WEEKLY;COUNT=3;BYDAY=TU\nRDATE:20260304T090000Z,20260501T080000Z" : "RDATE:20260304T090000Z,20260501T080000Z";
        g.exdates = (typeof(g.exdates)){0};
        vec_push(&g.exdates, x[1]); // 4 March
        json = event_to_json(&g, &f, NULL);
        CHECK(str_eq(json, "{\"recurrenceOverrides/2026-03-04T10:00:00\":{\"excluded\":true},\"recurrenceOverrides/2026-04-07T10:00:00\":null,\"recurrenceOverrides/2026-05-01T10:00:00\":{}}")); free(json);
        json = event_to_json(&f, &g, NULL);
        CHECK(str_eq(json, "{\"recurrenceOverrides/2026-03-04T10:00:00\":{},\"recurrenceOverrides/2026-04-07T10:00:00\":{},\"recurrenceOverrides/2026-05-01T10:00:00\":null}")); free(json);
        vec_free(&g.exdates);
        // In another zone they keep their moments, under other names; without a rule there are none
        g = f; g.zone = "Asia/Tbilisi";
        json = event_to_json(&g, &f, NULL);
        CHECK(strstr(json, "\"recurrenceOverrides/2026-03-04T10:00:00\":null") && strstr(json, "\"recurrenceOverrides/2026-03-04T13:00:00\":{}") && !strstr(json, "recurrenceRule\"")); free(json);
        g = f; g.rrule = NULL;
        json = event_to_json(&g, &f, NULL);
        CHECK(!strstr(json, "recurrenceRule\":null") == !CASES[i].rule && strstr(json, "\"recurrenceOverrides/2026-03-04T10:00:00\":null")); free(json);
        CHECK(event_extra(&f, x[1]) && !event_extra(&f, x[0]) && !event_extra(&g, x[1]));
        event_clear(&f);
    }
    // One that the rule does not know is one more. A day like all others is a changed one too, for it has to go when the rule ends before it
    SomeEvents v = {0};
    as_read("{\"uid\":\"s\",\"start\":\"2026-03-03T00:00:00\",\"showWithoutTime\":true,\"duration\":\"P1D\",\"recurrenceRule\":{\"frequency\":\"daily\",\"count\":3},"
            "\"recurrenceOverrides\":{\"2026-03-04T00:00:00\":{},\"2026-03-05T00:00:00\":{\"title\":\"x\"},\"2026-04-01T00:00:00\":{},\"2026-04-02T00:00:00\":{\"title\":\"y\"},\"2026-03-03T00:00:00\":{\"excluded\":true}}}", &v);
    CHECK(v.n == 4 && str_eq(v.v[0]->rrule, "FREQ=DAILY;COUNT=3\nRDATE:20260401T000000Z,20260402T000000Z") && v.v[0]->exdates.n == 1 && v.v[1]->recurrence == time_parse_iso("2026-03-04T00:00:00Z") && str_eq(v.v[2]->title, "x") && str_eq(v.v[3]->title, "y"));
    for (int i = 0; i < v.n; i++) ics_event_free(v.v[i]);
    vec_free(&v);
    // A long list beside a rule that has to be counted from its beginning: no wait for it
    static const char *const RULES[] = {"\"frequency\":\"minutely\",\"count\":99999999", "\"frequency\":\"daily\",\"count\":99999", "\"frequency\":\"secondly\",\"byMonth\":[\"2\"],\"byMonthDay\":[30]", "\"frequency\":\"daily\""};
    for (int k = 0; k < COUNT(RULES); k++) {
        Buf b = {0};
        buf_fmt(&b, "{\"start\":\"2000-01-01T09:00:00\",\"timeZone\":\"Europe/Berlin\",\"recurrenceRule\":{%s},\"recurrenceOverrides\":{", RULES[k]);
        for (int i = 0; i < 20000; i++) { char t[24]; time_iso(t, time_parse_iso("2000-01-02T09:00:00Z") + i * 86400ll + i % 2 * 3600); t[19] = 0; buf_fmt(&b, "%s\"%s\":{}", i ? "," : "", t); }
        buf_str(&b, "}}");
        const double t = calm_s(); // standing still counts, waiting for a processor does not
        CalEvent e = parse_event(b.p);
        const double took = calm_s() - t;
        CHECK(took < 2 || (printf("rule %d: %.1f s\n", k, took), false));
        CHECK(!event_extra(&e, time_parse_iso("2000-01-02T08:00:00Z")) == (k != 2) && (k == 0 || event_extra(&e, time_parse_iso("2000-01-03T09:00:00Z"))));
        event_clear(&e);
        buf_free(&b);
    }
}
static void day_elsewhere(void) { // one day of a series in Berlin is held in New York: Stalwart 0.15 would forget that zone, and the hour would be another
    CalEvent e = {.uid = "d", .zone = "Europe/Berlin", .start = time_parse_iso("2026-03-03T09:00:00Z"), .end = time_parse_iso("2026-03-03T10:00:00Z"), .busy = true, .rrule = "FREQ=DAILY"}, x = e;
    x.zone = "America/New_York"; x.start = time_parse_iso("2026-03-05T15:00:00Z"); x.end = x.start + 3600;
    char *json = event_exception_json(&e, time_parse_iso("2026-03-05T09:00:00Z"), &x);
    CHECK(str_eq(json, "{\"recurrenceOverrides/2026-03-05T10:00:00\":{\"start\":\"2026-03-05T16:00:00\"}}"));
    free(json);
    e.all_day = true; e.zone = NULL; e.start = time_parse_iso("2026-03-03T00:00:00Z"); e.end = e.start + 86400; // whole days, and one of them only an hour
    json = event_exception_json(&e, time_parse_iso("2026-03-05T00:00:00Z"), &x);
    CHECK(strstr(json, "{\"recurrenceOverrides/2026-03-05T00:00:00\":{\"start\":\"2026-03-05T") && strstr(json, "\"timeZone\":null,\"showWithoutTime\":false,\"duration\":\"PT1H\""));
    free(json);
}
static void there_and_back(void) { // out of a file, to the server, to us, and into a file again
    for (int c = 1; c <= 400; c++) {
        SomeEvents v = some_calendar((u32)c + 1000), w = {0};
        Buf b = {0};
        for (int i = 0; i < v.n; i++) {
            if (v.v[i]->recurrence) continue;
            char *json = as_stored(v.v[i], (const CalEvent *const *)v.v, v.n);
            as_read(json, &w);
            free(json);
        }
        CHECK(w.n == v.n || (printf("calendar %d: %d events, not %d\n", c, w.n, v.n), false));
        ics_write((const CalEvent *const *)w.v, w.n, NULL, &b);
        CalEvent **f;
        char method[16];
        CHECK(ics_parse(b.p, b.n, &f, method) == w.n);
        for (int i = 0; i < v.n; i++)
            for (int k = 0, found = 0; k <= w.n && !found; k++) {
                if (k == w.n) { CHECK(!"it is still there"); same_event(v.v[i], v.v[i], false, c, __LINE__); break; }
                if (!str_eq(v.v[i]->uid, w.v[k]->uid) || v.v[i]->recurrence != w.v[k]->recurrence) continue;
                CHECK(same_event(v.v[i], w.v[k], !v.v[i]->recurrence, c, __LINE__) && same_event(v.v[i], f[k], !v.v[i]->recurrence, c, __LINE__));
                found = 1;
            }
        for (int i = 0; i < w.n; i++) ics_event_free(w.v[i]), ics_event_free(f[i]);
        for (int i = 0; i < v.n; i++) ics_event_free(v.v[i]);
        free(f); vec_free(&v); vec_free(&w); buf_free(&b);
    }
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
    jmap_set_free(&a.uid_of); jmap_set_free(&a.uid_more); jmap_strs_free(&a.lacking);
    model_clear();
}
static void words(void) { // within a sentence, never half a letter
    CHECK(str_eq(CLIP("abc", 3), "abc") && str_eq(CLIP("abcd", 3), "abc") && !CLIP(NULL, 3) && str_eq(CLIP("a\u10D0\u10D1", 6), "a\u10D0") && str_eq(CLIP("\u10D0", 2), "") && str_eq(CLIP("a\u10D0", 4), "a\u10D0"));
    CHECK(str_eq(CLIP_SAID("One. Two three", 20), "One. Two three") && str_eq(CLIP_SAID("One two. Three four five", 20), "One two.") && str_eq(CLIP_SAID("One two three four five", 20), "One two three…") && !CLIP_SAID(NULL, 9));
    CHECK(str_eq(CLIP_SAID("One. Then a very long sentence without an end", 30), "One. Then a very long…")); // a third of it at least
    i64 now = 1782000000, from, to; // in June 2026
    CHECK(search_day("2026-12-24", now, &from, &to) && to - from == 86400 && search_day("24.12.2026", now, &from, &to) && search_day("2026", now, &from, &to) && to - from == 365 * 86400);
    CHECK(search_day("3m", now, &from, &to) && from < now - 85 * 86400 && search_day("400d", now, &from, &to));
    CHECK(!search_day("2026-13-45", now, &from, &to) && !search_day("2026-00-10", now, &from, &to) && !search_day("2026-13", now, &from, &to) && !search_day("soon", now, &from, &to));
}
static void results(void) { // whose Authentication-Results may be believed
    void jmap_auth_from_headers(const Json *headers, Email *e);
    static const struct { const char *h; int spf, dkim, dmarc; } H[] = {
        {"[{\"name\":\"Received\",\"value\":\" from a by mx1.x.ge (PP) with ESMTP; now\"},{\"name\":\"Authentication-Results\",\"value\":\" mail.x.ge 1;\\r\\n spf=none smtp.helo=a;\\r\\n spf=softfail (x; dkim=pass) smtp.mailfrom=b@c;\\r\\n dkim=fail header.d=q; dkim=pass header.d=c; dmarc=pass\"}]", 2, 1, 1},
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
    any_letter = true;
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
    blob_put("A", agenda, sizeof agenda); blob_put("A", day, sizeof day); blob_put("A", photo, sizeof photo); // and only while the server is busy
    blob_put("Q", "strange", 7); blob_put("Q", "stranger", 8); blob_put("Q", "strangest", 9); // the same names for other files
    enum { ASKS = 7, CASES = 9 }; // ASKS: five times it is only looked at once more, with the sixth look it goes, and is made in the other way, which has one look
    // 0: known; 1: refused; 2: dropped; 3: cannot be read; 4: closed meanwhile; 5: the answer is lost; 6: what is made is never given back; 7: the old server has no time for the files, more often than three times: that costs nobody the move; 8: as 6, but only what is made now: whose mailbox it is stands beyond doubt
    for (int i = 0; i < CASES; i++) {
        Buf e = {0}, c = {0};
        buf_fmt(&e, "{\"uid\":\"ev%d\",\"@type\":\"Event\",\"title\":\"T%d\",\"calendarIds\":{\"home\":true},\"start\":\"2031-01-01T10:00:00\",\"timeZone\":\"Etc/UTC\",\"links\":{\"1\":{\"blobId\":\"%s\",\"title\":\"agenda.pdf\"},\"2\":{\"href\":\"https://x.ge/\"}},\"recurrenceOverrides\":{\"2031-01-08T10:00:00\":{\"links\":{\"1\":{\"blobId\":\"%s\"}}}}}", i, i, i == 3 ? "b5" : i == 7 ? "b6" : "b2", i == 7 ? "b7" : "b3");
        buf_fmt(&c, "{\"uid\":\"pic%d\",\"@type\":\"Card\",\"name\":{\"full\":\"P%d\"},\"addressBookIds\":{\"home\":true},\"media\":{\"1\":{\"kind\":\"photo\",\"mediaType\":\"image/png\",\"blobId\":\"%s\"}}}", i, i, i == 3 ? "b4" : i == 7 ? "b8" : "b1");
        for (int k = 0; k < 2; k++) { typeof(S.obj[0]) *o = &S.obj[S.n_obj++]; snprintf(o->account, 4, "A"); snprintf(o->kind, 16, "%s", k ? "ContactCard" : "CalendarEvent"); snprintf(o->id, 12, "%s%d", k ? "c" : "v", i); o->json = k ? c.p : e.p; }
    }
    id = engine_add_account("me@x.ge", "Me", "https://api.x.ge/session", "me", "pw", false);
    int other = engine_add_account("other@x.ge", "Other", "https://api.x.ge/session", "other", "pw", false);
#define BOTH (account_get(id)->state == ACC_OK && account_get(other)->state == ACC_OK && account_get(id)->sync >= 1 && account_get(other)->sync >= 1 && engine_pending() == 0)
    WAIT(BOTH && contact_named("P6"), 10);
    jmap_poll = NEVER; // all that is there came anew each second, for both of them, and on a busy machine the interface did not get through with it: every file that it was to ask for waited behind that
    for (int i = 0; i < CASES; i++) {
        char uid[2][10], jid[2][10];
        M.failed = 0;
        *M.refused = 0;
        LOCKED(S.files = i < 3 ? i : 0);
        if (i == 3) LOCKED(S.no_files_there = true);
        extern atomic_int jmap_busy;
        jmap_busy = i == 7 ? 900 : 0;
        if (i == 4 || i == 7) LOCKED(S.down = 1000000);
        if (i == 7) LOCKED(S.files_busy = 5);
        if (i == 5) LOCKED(S.lose_object = true);
        if (i == 6 || i == 8) LOCKED((S.none_from = i == 8 ? S.n_obj : 0, S.none_given[0] = S.none_given[1] = 0, S.gives_none = true));
        for (int k = 0; k < 2; k++) {
            const char *kind = k ? "ContactCard" : "CalendarEvent";
            snprintf(uid[k], 10, "\"%s%d\"", k ? "pic" : "ev", i); snprintf(jid[k], 10, "%s%d", k ? "c" : "v", i);
            char *raw = engine_object(id, kind, jid[k]);
            CHECK(raw && strstr(raw, "blobId"));
            Op *o = op_new(OP_PUT, other);
            o->kind = xstrdup(kind); o->temp = 2000 + i * 2 + k;
            o->json = object_moved_json(raw, k ? "{}" : "{\"calendarIds\":{\"home\":true}}", NULL, NULL);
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
        if (i == 4 || i == 7) { again(); LOCKED(S.down = 0); engine_sync(); }
        if (i == 8) WAIT(LOCKED(S.none_given[0]) >= 3, 20); // the next tries come by themselves
        if (i == 8) CHECK(IN_TIME(BOTH, STEADY)); else WAIT(BOTH, i == 7 ? 90 : 40); // 8: given up after so many questions, and the pauses between them are not waited for. 7: its pauses alone (2, 4, 8, 16 and 30 s, jmap_ops.c) are longer than what is enough for the others
        CHECK(!LOCKED(S.files_busy));
        if (i == 8) CHECK((LOCKED(S.none_given[0]) == ASKS && LOCKED(S.none_given[1]) == ASKS) || (printf("    asked %d and %d times\n", LOCKED(S.none_given[0]), LOCKED(S.none_given[1])), false));
        const char *ev = "{}", *pic = "{}";
        bool stays = i == 2 || i == 3 || i == 6 || i == 8, pic_stays = i == 2 || i == 6 || i == 8; // the picture has been shown, so it is here already
        CHECK(there("A", uid[0], NULL) == stays && there("A", uid[1], NULL) == pic_stays);
        CHECK(there("Q", uid[0], &ev) == !stays && there("Q", uid[1], &pic) == !pic_stays); // once, and no half ones left behind
        // 6: this server says of everything that is known there that it is gone, and not since when. Whose mailbox that is nobody can say any more: nothing goes there, and that is told
        if (stays) { CHECK(M.failed == 1 + pic_stays && strstr(M.refused, i == 6 ? "could not make sure" : "stays where it was")); printf("  %s\n", M.refused); }
        else {
            CHECK(M.failed == 0 && holds(ev, "links/1", agenda, sizeof agenda) && strstr(ev, "https://x.ge/") && strstr(ev, "agenda.pdf") && strstr(ev, "\"later\":true"));
            CHECK(holds(ev, "recurrenceOverrides/2031-01-08T10:00:00/links/1", day, sizeof day) && holds(pic, "media/1", photo, sizeof photo) && strstr(pic, "\"later\":true"));
            CHECK(!strstr(ev, "blobId") == (i == 1)); // inside of it only where the server takes it no other way
        }
        LOCKED((S.no_files_there = false, S.gives_none = false));
    }
    { // It has gone, and was made there; only then nobody can say any more whose mailbox that is. Whether it was done is not known, and that is said: whoever is told that it was not would do it twice
        char *raw = engine_object(id, "CalendarEvent", "v2");
        CHECK(raw);
        M.failed = 0;
        *M.refused = 0;
        LOCKED((S.files = 0, S.none_from = 0, S.none_once = true)); // of everything there
        Op *o = op_new(OP_PUT, other);
        o->kind = xstrdup("CalendarEvent"); o->temp = 2101;
        o->json = object_moved_json(raw ? raw : "{}", "{\"calendarIds\":{\"home\":true}}", NULL, NULL);
        op_moves(o, id, "v2");
        engine_push(o);
        free(raw);
        double press = 0; // the person looks for mail, and no pause is waited for. Not so often that the window has no time for anything else
        for (double end = now_s() + 40; now_s() < end && !(LOCKED(S.gives_none) && !engine_pending());) { if (now_s() > press) engine_sync(), press = now_s() + .5; loop_step(.02); }
        CHECK(there("Q", "\"ev2\"", NULL) && there("A", "\"ev2\"", NULL));
        CHECK((M.failed == 1 && strstr(M.refused, "not known")) || (printf("    told %d: %s\n", M.failed, M.refused), false));
        LOCKED(S.gives_none = false);
    }
    again(); // and it is known again whose mailbox that is
    WAIT(BOTH, 40);
    { // All of it ends while a file for an order is on its way to the window: the answer finds nobody, and frees nothing a second time. And the next run does the order
        char at[1200], path_[1500], *raw = engine_object(id, "CalendarEvent", "v6");
        CHECK(raw);
        snprintf(at, sizeof at, "%s/blobs", dir_cache()); // not out of the cache: an answer from there comes in the very step in which it is asked for
        DIR *all = opendir(at);
        for (const struct dirent *f; all && (f = readdir(all));) if (*f->d_name != '.') snprintf(path_, sizeof path_, "%s/%s", at, f->d_name), unlink(path_);
        if (all) closedir(all);
        LOCKED((S.files = 0, S.slow_down = 50));
        Op *o = op_new(OP_PUT, other);
        o->kind = xstrdup("CalendarEvent"); o->temp = 2100;
        o->json = object_moved_json(raw ? raw : "{}", "{\"calendarIds\":{\"home\":true}}", NULL, NULL);
        op_moves(o, id, "v6");
        engine_push(o);
        free(raw);
        for (double end = now_s() + 20; now_s() < end && !jmap_fetching();) loop_step(.001);
        CHECK(jmap_fetching());
        usleep(300000); // it is here, and the window does nothing meanwhile
        again();
        LOCKED(S.slow_down = 0);
        CHECK(IN_TIME(BOTH && there("Q", "\"ev6\"", NULL) && !there("A", "\"ev6\"", NULL), 40));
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
static int by_pages(void) { // the server gives fewer contacts at once than it is asked for, and says so (774)
    enum { CARDS = 130 };
    S.objects = S.no_events = true;
    S.max_calls = 16;
    for (int most = 30; most; most = most == 30 ? 100 : 0) {
        LOCKED(S.obj_page = most);
        for (int i = S.n_obj; i < CARDS; i++) { char c[16]; snprintf(c, sizeof c, "c%d", i); card_made(c, c); }
        if (most == 30) id = engine_add_account("me@x.ge", "Me", "https://api.x.ge/session", "me", "pw", false);
        else { char path[1200]; engine_stop(); model_clear(); loop_step(0); snprintf(path, sizeof path, "%s/mail-%d.log", dir_data(), id); CHECK(!unlink(path)); engine_start(); }
        for (double end = now_s() + 15; now_s() < end && !(settled() && contact_count() == CARDS);) loop_step(.02);
        CHECK(contact_count() == CARDS || (printf("    %d at once: %d of %d are here\n", most, contact_count(), CARDS), false));
    }
    { // one of the first page is deleted before the second one is asked for: the rest moves up, and nobody slips through (908)
        char path[1200];
        LOCKED((S.obj_page = 30, S.slips = 1));
        engine_stop(); model_clear(); loop_step(0); snprintf(path, sizeof path, "%s/mail-%d.log", dir_data(), id); CHECK(!unlink(path)); engine_start();
        for (double end = now_s() + 15; now_s() < end && !(settled() && contact_count() >= CARDS - 1);) loop_step(.02);
        int there_ = 0;
        for (int i = 1; i < CARDS; i++) { char c[16]; snprintf(c, sizeof c, "c%d", i); bool is = false; for (int k = 0; k < contact_count(); k++) is |= str_eq(contact_at(k)->jid, c); there_ += is; if (!is) printf("    %s has slipped through\n", c); }
        CHECK(there_ == CARDS - 1);
        // And so many that the page looked at again does not reach them (validation 8)
        LOCKED((S.obj_page = 30, S.slips = 28));
        engine_stop(); model_clear(); loop_step(0); CHECK(!unlink(path)); engine_start();
        for (double end = now_s() + 15; now_s() < end && !(settled() && contact_count() >= CARDS - 28);) loop_step(.02);
        there_ = 0;
        for (int i = 28; i < CARDS; i++) { char c[16]; snprintf(c, sizeof c, "c%d", i); bool is = false; for (int k = 0; k < contact_count(); k++) is |= str_eq(contact_at(k)->jid, c); there_ += is; if (!is) printf("    %s has slipped through\n", c); }
        CHECK(there_ == CARDS - 28);
        // The same, and only the first page says in which state the list is (second round, 8)
        LOCKED((S.no_order = true, S.slips = 56, 0));
        engine_stop(); model_clear(); loop_step(0); CHECK(!unlink(path)); engine_start();
        for (double end = now_s() + 15; now_s() < end && !(settled() && contact_count() >= CARDS - 56);) loop_step(.02);
        there_ = 0;
        for (int i = 56; i < CARDS; i++) { char c[16]; snprintf(c, sizeof c, "c%d", i); bool is = false; for (int k = 0; k < contact_count(); k++) is |= str_eq(contact_at(k)->jid, c); there_ += is; if (!is) printf("    %s has slipped through\n", c); }
        CHECK(there_ == CARDS - 56);
        S.no_order = false;
    }
    engine_stop(); model_clear();
    printf(bad ? "  page by page: %d wrong\n" : "pages: good\n", bad);
    return bad != 0;
}
static Op *card_moves(int temp, int from, int to, const char *jid) {
    char *raw = engine_object(from, "ContactCard", jid);
    CHECK(raw);
    Op *o = op_new(OP_PUT, to);
    o->kind = xstrdup("ContactCard"); o->temp = temp;
    o->json = object_moved_json(raw ? raw : "{}", "{}", NULL, NULL);
    op_moves(o, from, jid);
    free(raw);
    return o;
}
static Op *card_changes(int account, const char *jid, const char *json) { Op *o = op_new(OP_PUT, account); o->kind = xstrdup("ContactCard"); o->json = xstrdup(json); op_id(o, &o->jids, &o->n, account, jid); return o; }
static bool card_says(const char *account, const char *uid, const char *what) { const char *j = "{}"; char q[40]; snprintf(q, sizeof q, "\"%s\"", uid); return there(account, q, &j) && strstr(j, what); }
static bool card_is(const char *account, const char *uid) { char q[40]; snprintf(q, sizeof q, "\"%s\"", uid); return there(account, q, NULL); }
static int number_of(const char *subject);
void make_other(int n, const char *subject);
static bool list_says(const char *what) { char path[1200]; Buf b = {0}; snprintf(path, sizeof path, "%s/accounts.json", dir_data()); const bool yes = read_file(path, &b) && strstr(b.p, what); buf_free(&b); return yes; }
static bool mail_kept_of(int account) { char path[1200]; snprintf(path, sizeof path, "%s/mail-%d.log", dir_data(), account); return !access(path, F_OK); }
static bool password_of(int account) { char slot[60]; snprintf(slot, sizeof slot, "me@x.ge/%d", account); return !access(secret_path(slot, "password"), F_OK); }
// An account is removed, and the program ends before its mail, its orders and its password are gone: the next one goes on, until nothing is left. What is there of the same
// address, added again, is not touched
static void cache_put(void) { char path[1300]; snprintf(path, sizeof path, "%s/blobs", dir_cache()); make_dirs(path); snprintf(path, sizeof path, "%s/blobs/0123456789abcdef0123456789abcdef01234567", dir_cache()); CHECK(write_file(path, "sealed words", 12, 0600)); }
static bool cache_has(void) { char path[1300]; snprintf(path, sizeof path, "%s/blobs/0123456789abcdef0123456789abcdef01234567", dir_cache()); return !access(path, F_OK); }
static int only_letter(void) { // the only one there is, and no answer about it says a word: after some times what was to be done to it is given up, and that is said; and nothing waits behind it for ever (fourth round, 8)
    extern atomic_int jmap_poll, jmap_silence;
    jmap_poll = 1; jmap_silence = 5;
    const int one = LOCKED(new_mail("All alone", "alone@x.ge")->id);
    char jid[20];
    snprintf(jid, sizeof jid, "e%d", one);
    id = engine_add_account("me@x.ge", "Me", "https://api.x.ge/session", "me", "pw", false);
    WAIT(settled() && by_subject(id, "All alone"), 20);
    LOCKED(S.left_out = one);
    Op *o = on_mail(OP_BOXES, jid); // one that is looked at first; a star is set without that
    op_id(o, &o->add, &o->n_add, id, "b"), op_id(o, &o->remove, &o->n_remove, id, "inbox");
    engine_push(o);
    CHECK(IN_TIME(!engine_pending(), 40) || (printf("    it still waits, told %d: %s\n", M.failed, M.refused), false));
    CHECK((M.failed && strstr(M.refused, "gave no answer to this") && !LOCKED(S.mail[one - 1].in_b)) || (printf("    told %d: %s\n", M.failed, M.refused), false));
    LOCKED(S.left_out = 0);
    engine_stop(); model_clear();
    printf(bad ? "  the only letter: %d wrong\n" : "single: good\n", bad);
    return bad != 0;
}
static int removed_wholly(void) {
    extern atomic_int jmap_poll;
    jmap_poll = 1;
    char path[1200], jid[20];
    snprintf(jid, sizeof jid, "e%d", LOCKED(new_mail("Stays", "stays@x.ge")->id));
    for (int shut = 0; shut < 2; shut++) { // the second time the keyring is closed at first, and only the password is left
        const int one = id = engine_add_account("me@x.ge", "Me", "https://api.x.ge/session", "me", "pw", false);
        WAIT(settled(), 20);
        WAIT(mail_kept_of(one) && password_of(one), 10);
        LOCKED(S.down = 1000000);
        Op *o = on_mail(OP_KEYWORDS, jid); op_word(o, &o->add, &o->n_add, "$flagged"); engine_push(o);
        CHECK(engine_pending() == 1);
        if (!shut) { // killed right after the list was written
            engine_stop(); model_clear(); loop_step(0);
            Buf b = {0};
            buf_fmt(&b, "{\"next\":%d,\"accounts\":[],\"removed\":[{\"id\":%d,\"slot\":\"me@x.ge/%d\"}]}", one + 1, one, one);
            snprintf(path, sizeof path, "%s/accounts.json", dir_data());
            CHECK(write_file(path, b.p, b.n, 0600));
            buf_free(&b);
            letters_gone = 0;
            cache_put(); // and what was read of its mail (666)
            engine_start();
        } else {
            secrets_shut = true;
            cache_put();
            engine_remove_account(one);
            model_clear();
            wait_ms(500);
            CHECK(password_of(one) && list_says("\"removed\"")); // it is known that something is left
            secrets_shut = false;
        }
        LOCKED(S.down = 0);
        const int two = id = engine_add_account("me@x.ge", "Me", "https://api.x.ge/session", "me", "pw", false);
        CHECK(two == one + 1);
        WAIT(settled() && mail_kept_of(two) && password_of(two), 20);
        if (shut) keyring_changed(NULL); // it says that it is open
        WAIT(!mail_kept_of(one) && !password_of(one) && !list_says("\"removed\""), 10);
        CHECK((shut || letters_gone == 1) && !cache_has());
        CHECK(mail_kept_of(two) && password_of(two) && list_says("me@x.ge") && !LOCKED(find_mail(jid)->flagged));
        engine_stop(); model_clear(); loop_step(0);
        engine_start(); // and it is over
        WAIT(settled(), 20);
        CHECK(!mail_kept_of(one) && mail_kept_of(two) && password_of(two) && !list_says("\"removed\"") && !LOCKED(find_mail(jid)->flagged));
        engine_remove_account(two);
        model_clear();
        WAIT(!mail_kept_of(two) && !password_of(two) && !list_says("\"removed\""), 10);
    }
    // The keyring says that something has changed, and it is closed: then nothing is deleted, for that would ask for its password. Whether one is gone is not found out by reading it (648)
    int three = id = engine_add_account("me@x.ge", "Me", "https://api.x.ge/session", "me", "pw", false);
    WAIT(settled() && password_of(three), 20);
    secrets_shut = true;
    atomic_store(&secret_reads, 0);
    engine_remove_account(three);
    model_clear();
    WAIT(!mail_removing(), 10);
    CHECK(mail_removed_left() && password_of(three));
    int dels = atomic_load(&secret_dels);
    keyring_changed(NULL);
    wait_ms(300);
    CHECK(atomic_load(&secret_dels) == dels && mail_removed_left() && !atomic_load(&secret_reads));
    secrets_shut = false;
    keyring_changed(NULL);
    WAIT(!mail_removed_left() && !password_of(three), 10);
    CHECK(!atomic_load(&secret_reads));
    // "Delete everything" (prefs.c) waits as long as an account is being removed, and then nothing of it is left, though the keyring is slow (639)
    three = id = engine_add_account("me@x.ge", "Me", "https://api.x.ge/session", "me", "pw", false);
    WAIT(settled() && password_of(three), 20);
    atomic_store(&secret_slow, 150);
    engine_remove_account(three);
    model_clear();
    CHECK(mail_removing() == 1);
    WAIT(!mail_removing(), 10);
    CHECK(!mail_removed_left() && !password_of(three));
    atomic_store(&secret_slow, 0);
    // The list has its name, and that is not on the disk for certain: after a power cut the one from before is there again. Nothing of the account goes until it is
    three = id = engine_add_account("me@x.ge", "Me", "https://api.x.ge/session", "me", "pw", false);
    WAIT(settled() && mail_kept_of(three) && password_of(three), 20);
    atomic_store(&no_names, 1);
    engine_remove_account(three);
    model_clear();
    WAIT(list_says("\"removed\""), 10);
    wait_ms(700);
    CHECK(mail_removing() == 1 && mail_kept_of(three) && password_of(three));
    atomic_store(&no_names, 0);
    WAIT(!mail_removing() && !mail_removed_left(), 20);
    CHECK(!mail_kept_of(three) && !password_of(three));
    // The keyring was closed then: of the folder only the list is left, and the next start goes on with that alone
    three = id = engine_add_account("me@x.ge", "Me", "https://api.x.ge/session", "me", "pw", false);
    WAIT(settled() && password_of(three), 20);
    secrets_shut = true;
    engine_remove_account(three);
    model_clear();
    WAIT(!mail_removing(), 10);
    CHECK(mail_removed_left());
    engine_stop(); loop_step(0);
    static const char *const FILES[] = {"local.log", "early.box", "key.check", "key.public"};
    for (int i = 0; i < COUNT(FILES); i++) { snprintf(path, sizeof path, "%s/%s", dir_data(), FILES[i]); unlink(path); }
    snprintf(path, sizeof path, "%s/out", dir_data());
    { char files[1500]; DIR *d = opendir(path); for (struct dirent *e; d && (e = readdir(d));) if (*e->d_name != '.') snprintf(files, sizeof files, "%s/%s", path, e->d_name), unlink(files); if (d) closedir(d); }
    CHECK(!jmap_anything_kept());
    engine_start();
    wait_ms(300);
    CHECK(password_of(three) && mail_removed_left()); // still closed: nobody is asked
    secrets_shut = false;
    keyring_changed(NULL);
    WAIT(!mail_removed_left() && !password_of(three) && !list_says("\"removed\""), 10);
    engine_stop(); model_clear(); loop_step(0);
    // What was shared through a removed account goes with it, and its letters: that stands in the list, for in the next run nobody knows whose it was. Not so where the server has
    // ended the sharing (642)
    snprintf(path, sizeof path, "%s/accounts.json", dir_data());
    static const char SHARED[] = "{\"next\":24,\"accounts\":[{\"id\":21,\"email\":\"me@x.ge\",\"url\":\"https://api.x.ge/session\",\"user\":\"me\"},{\"id\":22,\"email\":\"team\",\"parent\":21,\"account\":\"B\"},{\"id\":23,\"email\":\"other\",\"parent\":21,\"account\":\"C\"}]}";
    CHECK(write_file(path, SHARED, sizeof SHARED - 1, 0600));
    LOCKED(S.down = 1000000);
    secrets_shut = true; // so that the list keeps it
    engine_start();
    wait_ms(200);
    account_remove(23);
    CHECK(list_says("{\"id\":23,\"slot\":\"\"}"));
    account_remove(21);
    CHECK(list_says("{\"id\":22,\"slot\":\"\",\"parent\":21}"));
    engine_stop(); model_clear(); loop_step(0);
    static const char LEFT[] = "{\"next\":24,\"accounts\":[],\"removed\":[{\"id\":21,\"slot\":\"me@x.ge/21\"},{\"id\":22,\"slot\":\"\",\"parent\":21},{\"id\":23,\"slot\":\"\"}]}";
    CHECK(write_file(path, LEFT, sizeof LEFT - 1, 0600));
    secrets_shut = false, letters_of = traces_of = 0;
    engine_start();
    WAIT(!list_says("\"removed\""), 10);
    CHECK(letters_of == (1u << 21 | 1u << 22));
    CHECK(traces_of == (1u << 21 | 1u << 22 | 1u << 23)); // the rest of what the model keeps, of all of them (872)
    LOCKED(S.down = 0);
    engine_stop(); model_clear(); loop_step(0);
    printf(bad ? "  an account that is removed: %d wrong\n" : "removed: good\n", bad);
    return bad != 0;
}
static void first_of(const char *key, const char *v, size_t n, void *user) { (void)v; (void)n; Buf *b = user; if (!b->n) buf_str(b, key); }
// The list of accounts is lost, and a letter waits. Whoever signs in with another address gets another number, and does not send what somebody else has written: it stays, and says why. The
// same person goes on where he was. And should the number be the same all the same, the order says for whom it was made (673)
static int lost_list(void) {
    extern atomic_int jmap_poll;
    enum { SAME_NUMBER, OTHER, TRIED, SAME_PERSON, WAYS }; // the number of the first can only come again as long as there was no other
    char path[1200], log_[1200];
    jmap_poll = 1;
    snprintf(path, sizeof path, "%s/accounts.json", dir_data());
    S.objects = S.no_events = true;
    S.max_calls = 16;
    for (int way = 0; way < WAYS; way++) {
        const int first = id = way == SAME_PERSON ? engine_add_account("me@x.ge", "Me", "https://api.x.ge/session", "me", "pw", false) : engine_add_account("other@x.ge", "Other", "https://api.x.ge/session", "other", "pw", false), temp = 6200 + way;
        WAIT(settled(), 20);
        LOCKED(S.down = 1000000);
        char subject[30], went[60];
        snprintf(subject, sizeof subject, "As other %d", way); snprintf(went, sizeof went, "boss@x.ge %s;", subject);
        post(temp, subject, "boss@x.ge", NULL, false);
        wait_ms(200);
        engine_stop(); model_clear(); loop_step(0);
        if (way == TRIED) { // its answer never came
            Db *s = jmap_db_open("local");
            Buf v = {0}, key = {0}, now = {0};
            jmap_db_each(s, "op/", first_of, &key);
            CHECK(key.n && jmap_db_get(s, key.p, &v));
            char *at = v.p ? strstr(v.p, "\"tried\":false") : NULL;
            CHECK(at);
            if (at) buf_add(&now, v.p, (size_t)(at - v.p)), buf_str(&now, "\"tried\":true"), buf_str(&now, at + 13), jmap_db_put(s, key.p, now.p, now.n);
            jmap_db_loaded(s);
            jmap_db_close(s);
            buf_free(&v); buf_free(&key); buf_free(&now);
        }
        Buf b = {0};
        CHECK(read_file(path, &b) && write_file(path, b.p, b.n / 2, 0600)); // it breaks off
        buf_free(&b);
        snprintf(log_, sizeof log_, "%s/mail-%d.log", dir_data(), first);
        if (way == SAME_NUMBER) CHECK(!unlink(log_));
        M.sent_ok = M.sent_bad = no_account = outgoing.n = in_doubt = 0; *M.why = 0;
        LOCKED(S.down = 0);
        engine_start();
        if (way == SAME_PERSON) WAIT(jmap_key_answered(), 10);
        id = engine_add_account("me@x.ge", "Me", "https://api.x.ge/session", "me", "pw", false);
        CHECK((id == first) == (way == SAME_NUMBER || way == SAME_PERSON) || (printf("    way %d: first %d, then %d\n", way, first, id), false));
        WAIT(settled() && M.sent_bad + M.sent_ok, 20);
        for (int i = 0; i < 20; i++) engine_sync(), wait_ms(50);
        pthread_mutex_lock(&S.mu);
        const bool gave = strstr(S.given, went) != NULL;
        pthread_mutex_unlock(&S.mu);
        if (way == SAME_PERSON) CHECK((gave && M.sent_ok == 1 && !M.sent_bad && !no_account) || (printf("    the same person: told %s\n", M.why), false));
        else CHECK((!gave && M.sent_bad == 1 && M.last_sent == temp && no_account == temp && outgoing.n && in_doubt == (way == TRIED) && strstr(M.why, way == TRIED ? "cannot tell" : "no longer here")) || (printf("    way %d: %s, told %d: %s\n", way, gave ? "sent as somebody else" : "not sent", M.sent_bad, M.why), false));
        M.sent_bad = 0;
        again(); // and it is over, or goes on
        WAIT(settled(), 20);
        wait_ms(300);
        CHECK(!M.sent_bad);
        engine_remove_account(id);
        model_clear();
        WAIT(!list_says("\"removed\""), 10);
        engine_stop(); loop_step(0);
        remove(path);
    }
    printf(bad ? "  the list is lost: %d wrong\n" : "lost: good\n", bad);
    return bad != 0;
}
// An event from a file has a uid of its own, and somebody else's may lie in another calendar. The run ended before it was tried: the original is not taken for it, or whoever deletes
// the copy deletes that one. In the same calendar it is the same event, and one whose uid was invented here for it is ours wherever it lies (674)
static int own_uids(void) {
    enum { ELSEWHERE, SAME_CALENDAR, INVENTED, NOT_ASKED, ALWAYS_FAILS, WAYS };
    extern atomic_int jmap_poll;
    jmap_poll = 1;
    S.objects = S.no_events = true;
    S.max_calls = 16;
    id = engine_add_account("me@x.ge", "Me", "https://api.x.ge/session", "me", "pw", false);
    WAIT(settled(), 20);
    for (int way = 0; way < WAYS; way++) {
        const int temp = 6300 + 2 * way, had = LOCKED(S.n_obj);
        char json[200], ref[12];
        snprintf(json, sizeof json, "{\"uid\":\"own-%d@x\",\"title\":\"Original\",\"start\":\"2027-01-01T10:00:00\",\"calendarIds\":{\"home\":true}}", way);
        for (int k = 0; k < 2; k++) {
            Op *o = op_new(OP_PUT, id);
            o->quiet = true; o->kind = xstrdup("CalendarEvent"); o->temp = temp + k; o->fresh = k && way == INVENTED;
            if (k) snprintf(json, sizeof json, "{\"uid\":\"own-%d@x\",\"title\":\"Copy\",\"start\":\"2027-01-01T10:00:00\",\"calendarIds\":{\"%s\":true}}", way, way == SAME_CALENDAR ? "home" : "second");
            if (k) { LOCKED(S.down = 1000000); engine_sync(); WAIT(account_get(id)->state != ACC_OK, 10); } // not tried in this run
            o->json = xstrdup(json);
            engine_push(o);
            if (!k) { // and the original stands here before its copy is made: then it is known by its uid
                WAIT(settled(), 20);
                char at[12];
                snprintf(at, sizeof at, "o%d", LOCKED(S.n_obj));
                for (double end = now_s() + 20; !event_at(id, at) && now_s() < end;) engine_sync(), wait_ms(20);
                CHECK(event_at(id, at));
            } else wait_ms(100), again();
        }
        LOCKED((S.no_uid_asked = way == NOT_ASKED, S.uid_fails = way == ALWAYS_FAILS, S.down = 0));
        engine_sync();
        if (way == ALWAYS_FAILS) { // it is said that this one was not made, and a letter goes out meanwhile
            M.failed = M.sent_ok = 0;
            post(6390, "Not held up", "you@x.ge", NULL, false);
            for (double end = now_s() + 20; !(M.failed && M.sent_ok) && now_s() < end;) engine_sync(), wait_ms(50);
            CHECK((M.failed == 1 && M.sent_ok == 1) || (printf("    the calendar always fails: told %d, letters sent %d\n", M.failed, M.sent_ok), false));
            LOCKED(S.uid_fails = false);
            continue;
        }
        WAIT(settled(), 20);
        snprintf(ref, sizeof ref, "#%d", temp + 1);
        CHECK(LOCKED(S.n_obj) == had + (way == ELSEWHERE || way == NOT_ASKED ? 2 : 1) || (printf("    way %d: %d made\n", way, LOCKED(S.n_obj) - had), false));
        if (way != ELSEWHERE) continue;
        Op *o = on_mail(OP_DEL, ref);
        o->kind = xstrdup("CalendarEvent");
        engine_push(o);
        WAIT(settled(), 20);
        CHECK((!LOCKED(S.obj[had].dead) && LOCKED(S.obj[had + 1].dead)) || (printf("    the copy is deleted: the original is %s\n", LOCKED(S.obj[had].dead) ? "gone" : "there"), false));
    }
    { // the answer to a new one is lost, and just after that the server cannot say whether it has it: it is not made a second time (904)
        const int had = LOCKED(S.n_obj);
        LOCKED((S.uid_fails = S.lose_object = true));
        Op *o = op_new(OP_PUT, id);
        o->quiet = true; o->kind = xstrdup("CalendarEvent"); o->temp = 6395; o->fresh = true;
        o->json = xstrdup("{\"uid\":\"own-lost@x\",\"title\":\"Lunch\",\"start\":\"2027-01-01T10:00:00\",\"calendarIds\":{\"home\":true}}");
        M.failed = 0;
        engine_push(o);
        WAIT(!LOCKED(S.lose_object), 20);
        for (int i = 0; i < 20 && LOCKED(S.n_obj) < had + 2; i++) { if (i % 10 == 0) engine_sync(); wait_ms(50); }
        LOCKED(S.uid_fails = false);
        engine_sync();
        WAIT(settled(), 30);
        CHECK((LOCKED(S.n_obj) == had + 1 && !M.failed) || (printf("    an answer was lost: made %d times, told %d\n", LOCKED(S.n_obj) - had, M.failed), false));
    }
    for (int ever = 0; ever < 2; ever++) { // the answer is lost, and then the server names it when it is asked for the uid, and does not give it back: twice, or for ever. It is not made once more, and for ever has an end, which is told
        extern atomic_int jmap_busy;
        const int had = LOCKED(S.n_obj), patience = jmap_busy;
        jmap_busy = 0;
        LOCKED((S.lose_object = true, S.get_empty = ever ? 1000 : 2));
        Op *o = op_new(OP_PUT, id);
        o->quiet = true; o->kind = xstrdup("CalendarEvent"); o->temp = 6396 + ever;
        o->json = xstrdup(ever ? "{\"uid\":\"own-never@x\",\"title\":\"Never given\",\"start\":\"2027-01-01T10:00:00\",\"calendarIds\":{\"home\":true}}"
                               : "{\"uid\":\"own-later@x\",\"title\":\"Given later\",\"start\":\"2027-01-01T10:00:00\",\"calendarIds\":{\"home\":true}}");
        M.failed = 0;
        engine_push(o);
        for (double end = now_s() + 90; !(settled() && !LOCKED(S.lose_object)) && now_s() < end;) engine_sync(), wait_ms(50);
        CHECK(settled());
        CHECK((LOCKED(S.n_obj) == had + 1 && M.failed == ever) || (printf("    %s: made %d times, told %d\n", ever ? "never given back" : "given back later", LOCKED(S.n_obj) - had, M.failed), false));
        LOCKED(S.get_empty = 0);
        jmap_busy = patience;
    }
    for (int way = 0; way < 3; way++) { // the answer is lost, and nothing comes of looking for it: 0: the uid is found, and the look at it is refused for good; 1, 2: it cannot look for a uid, and its pages have no end. Then it is unsure, it is not made once more, and the worker does not ask for ever
        extern atomic_int jmap_busy;
        const int had = LOCKED(S.n_obj), patience = jmap_busy;
        jmap_busy = 0;
        LOCKED((S.lose_object = true, S.get_error = !way, S.no_uid_asked = way, S.pages_asked = 0, S.same_page = way));
        char json[200];
        snprintf(json, sizeof json, "{\"uid\":\"own-unsure%d@x\",\"title\":\"Unsure\",\"start\":\"2027-01-01T10:00:00\",\"calendarIds\":{\"home\":true}}", way);
        Op *o = op_new(OP_PUT, id);
        o->quiet = true; o->kind = xstrdup("CalendarEvent"); o->temp = 6400 + way; o->json = xstrdup(json);
        M.failed = 0;
        engine_push(o);
        for (double end = now_s() + 120; !(settled() && !LOCKED(S.lose_object)) && now_s() < end;) engine_sync(), wait_ms(50);
        CHECK((settled() && LOCKED(S.n_obj) == had + 1 && M.failed == 1) || (printf("    unsure %d: made %d times, told %d, %d pages%s\n", way, LOCKED(S.n_obj) - had, M.failed, LOCKED(S.pages_asked), settled() ? "" : ", and it goes on"), false));
        LOCKED((S.get_error = S.no_uid_asked = false, S.same_page = 0));
        WAIT(settled(), 30);
        jmap_busy = patience;
    }
    { // the calendar has nothing but an error, for good: the mail goes on, and the account is not called out of order for it (913)
        again();
        WAIT(settled(), 20);
        LOCKED(S.events_fail = true);
        engine_sync();
        wait_ms(40000); // the pauses have grown by then
        const int n = LOCKED(new_mail("Mail without a calendar", "without@x.ge")->id);
        const double from = now_s();
        while (!by_subject(id, "Mail without a calendar") && now_s() < from + 20) loop_step(.05); // nobody presses anything
        CHECK((by_subject(id, "Mail without a calendar") && now_s() < from + 5 && account_get(id)->state == ACC_OK) || (printf("    the calendar fails: letter e%d after %.0f s, state %d\n", n, now_s() - from, account_get(id)->state), false));
        LOCKED(S.events_fail = false);
    }
    engine_stop(); model_clear(); loop_step(0);
    printf(bad ? "  events with a uid of their own: %d wrong\n" : "uids: good\n", bad);
    return bad != 0;
}
// The people whose keys came with letters (pim/pgp_auto.c) lie in the same sealed store as the rest (669)
static const PeerStore *peers;
void pgp_autocrypt_store(const PeerStore *s) { __atomic_store_n(&peers, s, __ATOMIC_SEQ_CST); }
static bool peer_says(const char *addr, const char *what) { Buf b = {0}; const bool yes = peers->get(addr, &b) && b.n && str_eq(b.p, what); buf_free(&b); return yes; }
static bool in_the_clear(const char *what) { // anywhere on the disk
    char cmd[1300];
    snprintf(cmd, sizeof cmd, "grep -rqai '%s' '%s'", what, dir_data());
    return system(cmd) == 0;
}
static int sealed_peers(void) {
    extern atomic_int jmap_poll;
    jmap_poll = 1;
    engine_start();
    CHECK(peers && !peers->open() && !peers->put("nino@far.test", "x", 1)); // no key yet, and it is said that nothing is kept
    id = engine_add_account("me@x.ge", "Me", "https://api.x.ge/session", "me", "pw", false);
    WAIT(settled() && peers->open(), 20);
    CHECK(peers->put("nino@far.test", "key of Nino", 11) && peers->put("gia@far.test", "key of Gia", 10) && peers->sure());
    CHECK(peer_says("nino@far.test", "key of Nino") && !in_the_clear("far.test") && !in_the_clear("key of") && in_the_clear("me@x.ge")); // that one is in the list of accounts
    for (int shut = 0; shut < 2; shut++) {
        secrets_shut = shut;
        engine_stop(); model_clear(); loop_step(0);
        CHECK(!peers->open() && !peers->sure());
        jmap_key_forget();
        engine_start();
        if (shut) { // what is learnt now is written down sealed, and is there after another start
            wait_ms(300);
            CHECK(!peers->open() && !peer_says("gia@far.test", "key of Gia") && peers->late("zura@far.test", "key of Zura", 11));
            CHECK(!in_the_clear("far.test") && !in_the_clear("key of"));
            engine_stop(); model_clear(); loop_step(0);
            jmap_key_forget();
            engine_start();
            wait_ms(300);
            CHECK(!peers->open());
            secrets_shut = false;
            keyring_changed(NULL);
        }
        WAIT(peers->open(), 20);
        Buf late = {0};
        CHECK(peers->waits(0, &late) == !!shut && (!shut || str_eq(late.p, "key of Zura")));
        buf_free(&late);
        CHECK(peers->late("zura@far.test", NULL, 0));
        CHECK(peer_says("nino@far.test", "key of Nino") && peer_says("gia@far.test", "key of Gia"));
    }
    CHECK(peers->put("gia@far.test", NULL, 0) && peers->sure() && !peer_says("gia@far.test", "key of Gia"));
    CHECK(peers->put("eka@far.test", "key of Eka", 10) && peers->clear() && !peer_says("eka@far.test", "key of Eka") && !peer_says("nino@far.test", "key of Nino")); // of this run and of an earlier one
    // The last account went while the keyring was closed: at the next start there is nobody whom they could be of
    engine_remove_account(id);
    model_clear();
    WAIT(!list_says("\"removed\""), 10);
    engine_stop(); model_clear(); loop_step(0);
    engine_start();
    WAIT(peers->open(), 20);
    Buf note = {0};
    CHECK(list_says("\"forget\"") && peers->waits(0, &note) && strstr(note.p, "\naddr *\n") && !peers->waits(1, &note)); // written with the removal; what is done with it: tests/test_peers.c
    CHECK(peers->late("*", NULL, 0));
    WAIT(!list_says("\"forget\""), 10);
    note.n = 0;
    CHECK(!peers->waits(0, &note));
    buf_free(&note);
    engine_stop(); model_clear(); loop_step(0);
    printf(bad ? "  keys that travel in letters: %d wrong\n" : "peers: good\n", bad);
    return bad != 0;
}
static void picture_told(const void *p, size_t n, const char *err, void *user) { *(int *)user = p && n == 3 && !err ? 1 : 2; }
static void web_pictures(void) { // by http the way there would tell everybody what is read here: https, or not at all (671)
    static const char *const T[][2] = {{"http://pics.test/a.png?x=1", "https://pics.test/a.png?x=1"}, {"http://pics.test:8080/a.png", "https://pics.test/a.png"}, {"https://pics.test:8443/b.png", "https://pics.test:8443/b.png"}};
    for (int i = 0; i < COUNT(T) * 2; i++) {
        int got = 0;
        atomic_store(&picture_fails, i >= COUNT(T));
        atomic_store(&picture_asked, 0);
        engine_remote(T[i % COUNT(T)][0], picture_told, &got);
        WAIT(got, 10);
        CHECK(got == 1 + (i >= COUNT(T)) && str_eq(picture_url, T[i % COUNT(T)][1]) && atomic_load(&picture_asked) == 1);
    }
}
static void at_once(void) { // two that are asked for in the same moment do not stand behind each other, also when threads wait for work
    for (int i = 0; i < 3; i++) {
        int a = 0, b = 0;
        atomic_store(&met, 0);
        engine_remote("https://meet.pics.test/1", picture_told, &a);
        engine_remote("https://meet.pics.test/2", picture_told, &b);
        WAIT(a && b, 45);
        CHECK(a == 1 && b == 1);
        usleep(20000); // so that they wait again
    }
}
static int unread_list(void) { // the list of accounts is there and cannot be read: a new account does not write over it
    char path[1400], dir_[1100];
    snprintf(dir_, sizeof dir_, "%s", dir_data());
    make_dirs(dir_);
    snprintf(path, sizeof path, "%s/accounts.json", dir_);
    CHECK(write_file(path, "{\"next\":3,\"accounts\":[{\"id\":1,\"email\":\"dear@x", 48, 0600)); // it breaks off
    engine_start();
    wait_ms(200);
    engine_add_account("me@x.ge", "Me", "https://api.x.ge/session", "me", "pw", false);
    bool kept = false, now = false;
    DIR *d = opendir(dir_);
    for (struct dirent *e; d && (e = readdir(d));) {
        Buf b = {0};
        if (!str_starts(e->d_name, "accounts.json")) continue;
        snprintf(path, sizeof path, "%s/%s", dir_, e->d_name);
        CHECK(read_file(path, &b));
        kept |= strstr(b.p, "dear@x") != NULL, now |= strstr(b.p, "me@x.ge") != NULL;
        buf_free(&b);
    }
    closedir(d);
    CHECK(kept && now);
    // The disk is full, and another one is added: that it is only in memory is said, and it is written when there is room
    extern double jmap_accounts_wait;
    jmap_accounts_wait = .2;
    atomic_store(&no_space, true);
    const int late = engine_add_account("late@x.ge", "Late", "https://api.x.ge/session", "late", "pw", false);
    CHECK(late && account_get(late)->error && strstr(account_get(late)->error, "disk is full") && !list_says("late@x.ge"));
    wait_ms(500);
    CHECK(!list_says("late@x.ge"));
    atomic_store(&no_space, false);
    WAIT(list_says("late@x.ge") && list_says("me@x.ge"), 5);
    engine_stop(); model_clear(); loop_step(0);
    printf(bad ? "  the list of accounts: %d wrong\n" : "", bad);
    return bad != 0;
}
// No letters, one contact that is known, and a new one that waits. Whoever asks for the known one hears of trouble, in whatever way. That does not make another mailbox of it: what waits is done when
// the trouble is over
static int one_contact(void) {
    extern atomic_int jmap_poll;
    jmap_poll = 1;
    S.objects = S.no_events = true;
    S.max_calls = 16;
    card_made("c0", "card0");
    id = engine_add_account("me@x.ge", "Me", "https://api.x.ge/session", "me", "pw", false);
    WAIT(settled() && contact_named("card0"), 20);
    LOCKED(S.down = 1000000);
    wait_ms(50);
    Op *o = op_new(OP_PUT, id);
    o->kind = xstrdup("ContactCard"); o->temp = 3900;
    o->json = xstrdup("{\"@type\":\"Card\",\"version\":\"1.0\",\"uid\":\"newcard\",\"name\":{\"full\":\"newcard\"}}");
    engine_push(o);
    wait_ms(50);
    LOCKED((X.cards_down = true, S.down = 0));
    for (double end = now_s() + 8; now_s() < end;) engine_sync(), wait_ms(50);
    CHECK(engine_pending() == 1 && !M.failed);
    LOCKED(X.cards_down = false);
    engine_sync();
    WAIT(settled(), 30);
    wait_ms(300);
    CHECK((!M.failed && card_is("A", "newcard")) || (printf("    a new card, and trouble with the other one: told %d %s, it is %s\n", M.failed, M.refused, card_is("A", "newcard") ? "there" : "not there"), false));
    engine_stop(); model_clear(); loop_step(0);
    for (int i = 0; i < S.n_obj; i++) free(S.obj[i].json);
    free(S.last);
    printf(bad ? "  one contact: %d wrong\n" : "onecard: good\n", bad);
    return bad != 0;
}
// What the runs before have left of a move that was taken back, also those of the version before, and whatever else can part two orders that only mean something together: nothing goes that was not
// made by this very move, and it is never gone from both
static void card_at(const char *account, const char *id_, const char *uid) { card_made(id_, uid); LOCKED(snprintf(S.obj[S.n_obj - 1].account, 4, "%s", account)); }
static void taken_home_again(int other) {
    extern atomic_int jmap_linger;
    enum { TWO_RECORDS, BY_ITS_NAME, BY_THE_LIST, THERE_BEFORE, ANSWER_LOST, WAYS };
    static const char *const SAYS[] = {"the deletion and the move were two records", "no number, and what the order has made", "no number, and the list of names", "one of this uid was there before", "the answer was lost, and nothing was made"};
    for (int way = 0; way < WAYS; way++) {
        char uid[16], ref[12], mine[12], theirs[12], key[60], note[80];
        const int temp = 3070 + way;
        snprintf(uid, sizeof uid, "home%d", way); snprintf(ref, sizeof ref, "#%d", temp); snprintf(mine, sizeof mine, "h%d", way); snprintf(theirs, sizeof theirs, "t%d", way);
        card_at("A", mine, uid);
        if (way == THERE_BEFORE) card_at("Q", theirs, uid), (void)LOCKED(S.card.one_uid = true);
        for (double end = now_s() + 20; now_s() < end;) { char *a = engine_object(id, "ContactCard", mine), *b = way == THERE_BEFORE ? engine_object(other, "ContactCard", theirs) : xstrdup(""); const bool both = a && b; free(a), free(b); if (both) break; engine_sync(); wait_ms(100); }
        WAIT(BOTH, 20);
        M.failed = 0;
        LOCKED(S.down = 1000000);
        wait_ms(50);
        engine_push(card_moves(temp, id, other, mine));
        wait_ms(50);
        if (way < THERE_BEFORE) card_at("Q", theirs, uid); // it got there, and the run ends
        Buf b = {0}, n = {0};
        CHECK(jmap_db_get(jmap_ops_db(), "op-last", &b));
        const unsigned long long at = b.p ? strtoull(b.p, NULL, 10) : 0;
        b.n = 0;
        snprintf(key, sizeof key, "op/%d/%llu", other, at);
        CHECK(jmap_db_get(jmap_ops_db(), key, &b));
        Arena arena = {0};
        const Json *was = json_parse(&arena, b.p ? b.p : "{}", b.n);
        char *tried = b.p ? strstr(b.p, "\"tried\":false") : NULL;
        CHECK(tried && json_str(was, "whose") && json_str(was, "fromWhose"));
        if (!tried) { arena_free(&arena), buf_free(&b); continue; }
        buf_fmt(&n, "%.*s\"tried\":true%s", (int)(tried - b.p), b.p, tried + 13);
        if (way == TWO_RECORDS || way == BY_ITS_NAME) { n.n--; buf_fmt(&n, ",\"ours\":\"%s\"}", theirs); }
        jmap_db_put(jmap_ops_db(), key, n.p, n.n);
        n.n = 0;
        if (way == BY_THE_LIST) { snprintf(note, sizeof note, "op-ref/%d/%s", other, ref); buf_fmt(&n, "%lld %s", (long long)time(NULL), theirs); jmap_db_put(jmap_ops_db(), note, n.p, n.n); n.n = 0; }
        if (way == TWO_RECORDS) buf_fmt(&n, "{\"op\":\"del\",\"temp\":0,\"jids\":[\"%s\"],\"own\":true,\"whose\":\"%s\",\"quiet\":true,\"kind\":\"ContactCard\"}", mine, json_str(was, "fromWhose"));
        else buf_fmt(&n, "{\"op\":\"del\",\"temp\":%d,\"jids\":[\"%s\"],\"own\":true,\"whose\":\"%s\",\"quiet\":true,\"back\":true,\"kind\":\"ContactCard\"}", way < THERE_BEFORE ? 0 : temp, way < THERE_BEFORE ? theirs : ref, json_str(was, "whose"));
        snprintf(key, sizeof key, "op/%d/%llu", way == TWO_RECORDS ? id : other, at + 1);
        jmap_db_put(jmap_ops_db(), key, n.p, n.n);
        jmap_db_commit(jmap_ops_db(), true);
        arena_free(&arena), buf_free(&b), buf_free(&n);
        writes_are(0);
        engine_stop(); model_clear(); loop_step(0);
        writes_are(-1);
        engine_start();
        WAIT(contact_named(uid), 5);
        if (way == TWO_RECORDS) { char *is = engine_move_back(other, "ContactCard", ref, id); CHECK(str_eq(is, mine)); free(is); } // now he takes it back
        LOCKED(S.down = 0);
        engine_sync();
        WAIT(BOTH, 20);
        wait_ms(300);
        const bool here = card_is("A", uid), there_ = card_is("Q", uid);
        CHECK((here && there_ == (way == THERE_BEFORE) && !M.failed) || (printf("    taken back, and %s: %s where it was, %s in the other, %d told %s\n", SAYS[way], here ? "there" : "gone", there_ ? "there" : "not", M.failed, M.refused), false));
        LOCKED(S.card.one_uid = false);
    }
    // Without a line, and the run ends after any write of that: it has not moved. Before the first one nobody knows that it was taken back
    for (int k = 1; k < 5; k++) {
        char uid[16], ref[12], mine[12];
        snprintf(uid, sizeof uid, "stays%d", k); snprintf(ref, sizeof ref, "#%d", 3080 + k); snprintf(mine, sizeof mine, "y%d", k);
        card_at("A", mine, uid);
        engine_sync();
        WAIT(contact_named(uid), 20);
        WAIT(BOTH, 20);
        LOCKED(S.down = 1000000);
        wait_ms(50);
        engine_push(card_moves(3080 + k, id, other, mine));
        wait_ms(300);
        writes_are(k);
        free(engine_move_back(other, "ContactCard", ref, id));
        for (double end = now_s() + 3; now_s() < end && atomic_load(&writes_left) > 0;) engine_sync(), wait_ms(50);
        writes_are(0);
        engine_stop(); model_clear(); loop_step(0);
        writes_are(-1);
        LOCKED(S.down = 0);
        engine_start(); engine_sync();
        WAIT(contact_named(uid), 20);
        WAIT(BOTH, 20);
        wait_ms(300);
        CHECK((card_is("A", uid) && !card_is("Q", uid)) || (printf("    taken back without a line, and ended after write %d: %s where it was, %s in the other\n", k, card_is("A", uid) ? "there" : "gone", card_is("Q", uid) ? "there" : "not"), false));
    }
    // No run ends at all. The old one has its order to delete it already, and that the move is over is not heard yet
    card_at("A", "w1", "slowly");
    engine_sync();
    WAIT(contact_named("slowly"), 20);
    WAIT(BOTH, 20);
    atomic_store(&jmap_linger, 1500);
    engine_push(card_moves(3090, id, other, "w1"));
    for (double end = now_s() + 10; now_s() < end && !card_is("Q", "slowly");) loop_step(.01);
    wait_ms(500);
    char *is = engine_move_back(other, "ContactCard", "#3090", id);
    CHECK(!is);
    free(is);
    atomic_store(&jmap_linger, 0);
    WAIT(BOTH, 20);
    wait_ms(300);
    CHECK(card_is("A", "slowly") || card_is("Q", "slowly") || (printf("    taken back in the moment when it was just through: it is in neither\n"), false));
}
// Moves that are taken back, and what is on the disk beside them
static Op *moves_beside(int temp, int from, int to, const char *kind, const char *jid) {
    char *raw = engine_object(from, kind, jid);
    CHECK(raw);
    Op *o = op_new(OP_PUT, to);
    o->kind = xstrdup(kind); o->temp = temp; o->quiet = true;
    o->json = object_moved_json(raw ? raw : "{}", "{}", NULL, NULL);
    op_moves(o, from, jid);
    free(raw);
    return o;
}
static void event_beside(const char *account, const char *id_, const char *uid) {
    LOCKED(({ typeof(S.obj[0]) *n = &S.obj[S.n_obj++]; snprintf(n->account, 4, "%s", account); snprintf(n->kind, 16, "CalendarEvent"); snprintf(n->id, 12, "%s", id_);
              Buf b = {0}; buf_fmt(&b, "{\"id\":\"%s\",\"uid\":\"%s\",\"@type\":\"Event\",\"title\":\"%s\",\"calendarIds\":{\"home\":true},\"start\":\"2031-01-01T10:00:00\",\"timeZone\":\"Etc/UTC\"}", id_, uid, uid); n->json = b.p; 0; }));
}
static void here_beside(int account, const char *kind, const char *jid) { for (double end = now_s() + 20; now_s() < end;) { char *is = engine_object(account, kind, jid); free(is); if (is) return; engine_sync(); wait_ms(100); } CHECK(!"here"); }
static int count_beside(const char *account, const char *uid) { int n = 0; char q[40]; snprintf(q, sizeof q, "\"uid\":\"%s\"", uid); pthread_mutex_lock(&S.mu); for (int i = 0; i < S.n_obj; i++) n += !S.obj[i].dead && str_eq(S.obj[i].account, account) && strstr(S.obj[i].json, q); pthread_mutex_unlock(&S.mu); return n; }
static void more_beside(const char *more) { LOCKED(({ char *j = S.obj[S.n_obj - 1].json; Buf b = {0}; buf_fmt(&b, "%.*s,%s}", (int)strlen(j) - 1, j, more); free(j); S.obj[S.n_obj - 1].json = b.p; 0; })); } // the last one that was made says this as well
static int moves_back_beside(void) {
    extern atomic_int jmap_poll, jmap_settle;
    jmap_poll = 1; jmap_settle = 2;
    S.objects = S.no_events = true;
    S.max_calls = 16;
    for (int i = 0; i < 3; i++) { char a[12], u[12]; snprintf(a, sizeof a, "c%d", i); snprintf(u, sizeof u, "card%d", i); card_made(a, u); }
    id = engine_add_account("me@x.ge", "Me", "https://api.x.ge/session", "me", "pw", false);
    int other = engine_add_account("other@x.ge", "Other", "https://api.x.ge/session", "other", "pw", false);
    WAIT(BOTH && contact_named("card2"), 10);
    { // moved, taken back while the new server is still at it, and then deleted by the person; the program is killed
        event_beside("A", "v1", "meeting1");
        here_beside(id, "CalendarEvent", "v1");
        WAIT(BOTH, 20);
        atomic_store(&S.slow_made, 1500); atomic_store(&S.slow_gone, 1500);
        engine_push(moves_beside(4001, id, other, "CalendarEvent", "v1"));
        usleep(300000);
        char *was = engine_move_back(other, "CalendarEvent", "#4001", id);
        CHECK(str_eq(was, "v1"));
        free(was);
        LOCKED(S.down = 1000000); // nor does the old one get through
        Op *o = op_new(OP_DEL, id); o->kind = xstrdup("CalendarEvent"); o->quiet = true; op_id(o, &o->jids, &o->n, id, "v1"); engine_push(o); // as kev_put has it where nobody is invited
        usleep(200000);
        writes_are(0);
        engine_stop(); model_clear(); loop_step(0);
        writes_are(-1);
        atomic_store(&S.slow_made, 0); atomic_store(&S.slow_gone, 0);
        LOCKED(S.down = 0);
        engine_start(); engine_sync();
        WAIT(BOTH, 20);
        wait_ms(500);
        CHECK((!count_beside("A", "meeting1") && !count_beside("Q", "meeting1")) || (printf("    taken back and deleted: %d where it was, %d in the other, told %d\n", count_beside("A", "meeting1"), count_beside("Q", "meeting1"), M.failed), false));
    }
    { // the first try was lost, and a later one is still being done by the server when it is taken back
        card_at("A", "w2", "twotries");
        here_beside(id, "ContactCard", "w2");
        WAIT(BOTH, 20);
        LOCKED((S.card.how = CARD_LOST, S.card.destroy = false, S.card.nth = 1, S.card.times = 0, S.card.after = 0, S.card.one_uid = false, 0));
        engine_push(moves_beside(4002, id, other, "ContactCard", "w2"));
        for (double end = now_s() + 5; now_s() < end && LOCKED(S.card.how);) usleep(500);
        LOCKED(S.down = 1000000);
        wait_ms(3000); // no line for a while
        LOCKED((S.card.how = CARD_LATE, S.card.nth = 1, S.card.after = 25, 0));
        LOCKED(S.down = 0);
        for (double end = now_s() + 30; now_s() < end && LOCKED(S.card.how);) engine_sync(), wait_ms(2);
        CHECK(!LOCKED(S.card.how));
        char *was = engine_move_back(other, "ContactCard", "#4002", id);
        CHECK(str_eq(was, "w2"));
        free(was);
        for (double end = now_s() + 30; now_s() < end && !(BOTH && !LOCKED(S.card.late != NULL));) engine_sync(), wait_ms(20);
        WAIT(BOTH, 20);
        wait_ms(500);
        CHECK((count_beside("A", "twotries") == 1 && !count_beside("Q", "twotries")) || (printf("    a later try was done late: %d where it was, %d in the other, told %d\n", count_beside("A", "twotries"), count_beside("Q", "twotries"), M.failed), false));
        LOCKED((S.card.how = 0, free(S.card.late), S.card.late = NULL, 0));
    }
    { // the clock was ahead when it was tried
        const char *const uid = "clock", *const mine = "k1";
        char key[60];
        card_at("A", mine, uid);
        here_beside(id, "ContactCard", mine);
        WAIT(BOTH, 20);
        M.failed = 0;
        LOCKED(S.down = 1000000);
        wait_ms(50);
        engine_push(moves_beside(4010, id, other, "ContactCard", mine));
        wait_ms(100);
        Buf b = {0}, n = {0};
        CHECK(jmap_db_get(jmap_ops_db(), "op-last", &b));
        const unsigned long long at = b.p ? strtoull(b.p, NULL, 10) : 0;
        b.n = 0;
        snprintf(key, sizeof key, "op/%d/%llu", other, at);
        CHECK(jmap_db_get(jmap_ops_db(), key, &b));
        char *tried = b.p ? strstr(b.p, "\"tried\":false") : NULL;
        CHECK(tried);
        if (!tried) return 1;
        buf_fmt(&n, "{\"triedAt\":%lld,%.*s\"tried\":true%s", (long long)time(NULL) + 86400 * 365, (int)(tried - b.p - 1), b.p + 1, tried + 13);
        jmap_db_put(jmap_ops_db(), key, n.p, n.n);
        Arena arena = {0};
        Buf d = {0};
        buf_fmt(&d, "{\"op\":\"del\",\"temp\":%d,\"jids\":[\"#4010\"],\"own\":true,\"whose\":\"%s\",\"quiet\":true,\"back\":true,\"kind\":\"ContactCard\"}", 4010, json_str(json_parse(&arena, b.p, b.n), "whose"));
        snprintf(key, sizeof key, "op/%d/%llu", other, at + 1);
        jmap_db_put(jmap_ops_db(), key, d.p, d.n);
        jmap_db_commit(jmap_ops_db(), true);
        arena_free(&arena), buf_free(&b), buf_free(&n), buf_free(&d);
        writes_are(0);
        engine_stop(); model_clear(); loop_step(0);
        writes_are(-1);
        engine_start();
        LOCKED(S.down = 0);
        engine_sync();
        for (double end = now_s() + 15; now_s() < end && !BOTH;) wait_ms(50);
        CHECK(!engine_pending() || (printf("    after 15 seconds it is still waiting: %d\n", engine_pending()), false));
        CHECK(count_beside("A", uid) == 1 && !count_beside("Q", uid));
    }
    { // both have been invited to the same meeting. It is moved over the other one, and the server takes no second one; then it is taken back
        event_beside("A", "v5", "meeting5"); event_beside("Q", "q5", "meeting5");
        here_beside(id, "CalendarEvent", "v5"); here_beside(other, "CalendarEvent", "q5");
        WAIT(BOTH, 20);
        M.failed = 0;
        LOCKED(S.card.one_uid = true); // nor does it say what has changed since
        atomic_store(&S.slow_made, 1000);
        engine_push(moves_beside(4020, id, other, "CalendarEvent", "v5"));
        usleep(300000);
        char *was = engine_move_back(other, "CalendarEvent", "#4020", id);
        CHECK(str_eq(was, "v5"));
        free(was);
        writes_are(0);
        engine_stop(); model_clear(); loop_step(0);
        writes_are(-1);
        atomic_store(&S.slow_made, 0);
        engine_start(); engine_sync();
        WAIT(BOTH, 20);
        wait_ms(500);
        CHECK((count_beside("A", "meeting5") == 1 && count_beside("Q", "meeting5") == 1) || (printf("    one of the same meeting was there before: %d where it was, %d in the other, told %d %s\n", count_beside("A", "meeting5"), count_beside("Q", "meeting5"), M.failed, M.refused), false));
        LOCKED(S.card.one_uid = false);
    }
    for (int way = 0; way < 5; way++) { // the power went before the note that it was tried was on the disk: the server has made it all the same. Or it has not, and there is one of this uid that is another one: known here
        // before the move was ordered, or put there by another computer since. Each time it has gone over whole, once, and nobody is taken for it
        enum { MADE, BEFORE, BEFORE_AND_MADE, SINCE, SINCE_GROUP };
        char uid[16], mine[8], theirs[8], ref[8];
        snprintf(uid, sizeof uid, "power%d", way); snprintf(mine, sizeof mine, "p%d", way); snprintf(theirs, sizeof theirs, "pq%d", way); snprintf(ref, sizeof ref, "pn%d", way);
        const char *const more = way == SINCE_GROUP ? "\"kind\":\"group\",\"members\":{\"one\":true,\"mine\":true}" : "\"mine\":true";
        card_at("A", mine, uid);
        more_beside(more);
        if (way == BEFORE || way == BEFORE_AND_MADE) card_at("Q", theirs, uid), here_beside(other, "ContactCard", theirs);
        for (double end = now_s() + 20; now_s() < end;) { char *is = engine_object(id, "ContactCard", mine); const bool whole = is && strstr(is, "\"mine\""); free(is); if (whole) break; engine_sync(); wait_ms(100); }
        WAIT(BOTH, 20);
        M.failed = 0;
        LOCKED(S.down = 1000000);
        wait_ms(50);
        engine_push(moves_beside(4040 + way, id, other, "ContactCard", mine));
        wait_ms(100);
        if (way >= SINCE) card_at("Q", theirs, uid);
        if (way == SINCE_GROUP) more_beside("\"kind\":\"group\",\"members\":{\"one\":true}");
        if (way == MADE || way == BEFORE_AND_MADE) { card_at("Q", ref, uid); more_beside(more); }
        writes_are(0);
        engine_stop(); model_clear(); loop_step(0);
        writes_are(-1);
        engine_start();
        LOCKED(S.down = 0);
        engine_sync();
        WAIT(BOTH, 20);
        wait_ms(500);
        int whole = 0;
        pthread_mutex_lock(&S.mu);
        for (int i = 0; i < S.n_obj; i++) whole += !S.obj[i].dead && str_eq(S.obj[i].account, "Q") && strstr(S.obj[i].json, uid) && strstr(S.obj[i].json, "\"mine\"");
        pthread_mutex_unlock(&S.mu);
        const int there_ = count_beside("Q", uid);
        CHECK((!count_beside("A", uid) && whole == 1 && there_ == 1 + (way != MADE) && !M.failed) || (printf("    the power went, %d: %d where it was, %d in the other, %d of them it, told %d %s\n", way, count_beside("A", uid), there_, whole, M.failed, M.refused), false));
    }
    { // it has moved without a line, and the program was started again: from there on only its order has all of it. It can go on into a third account as it is, and with what was changed since
        card_at("A", "g1", "goeson");
        more_beside("\"mine\":true");
        for (double end = now_s() + 20; now_s() < end;) { char *is = engine_object(id, "ContactCard", "g1"); const bool whole = is && strstr(is, "\"mine\""); free(is); if (whole) break; engine_sync(); wait_ms(100); }
        WAIT(BOTH, 20);
        LOCKED(S.down = 1000000);
        wait_ms(50);
        engine_push(moves_beside(4050, id, other, "ContactCard", "g1"));
        engine_push(card_changes(other, "#4050", "{\"since\":true}"));
        wait_ms(200);
        again();
        WAIT(contact_named("goeson"), 5);
        char *is = engine_object_goes(other, "ContactCard", "#4050"), *event = engine_object_goes(other, "CalendarEvent", "#4050");
        CHECK((is && strstr(is, "\"uid\":\"goeson\"") && strstr(is, "\"mine\":true") && strstr(is, "\"since\":true") && !event) || (printf("    goes on: %s\n", is ? is : "nobody has it"), false));
        free(is), free(event);
        LOCKED(S.down = 0);
        engine_sync();
        WAIT(BOTH, 20);
        wait_ms(300);
        CHECK(count_beside("Q", "goeson") == 1 && !count_beside("A", "goeson"));
    }
    for (int way = 0; way < 2; way++) { // the version before this one wrote the end of a move in two records, and was killed between them; at the next start it was taken back, and killed again. That deletion is older than
        // the undo, and is not what the person wants. 0: the undo has no number yet
        char uid[16], mine[8], theirs[8], key[60];
        const int temp = 4060 + way;
        snprintf(uid, sizeof uid, "older%d", way); snprintf(mine, sizeof mine, "o%d_", way); snprintf(theirs, sizeof theirs, "oq%d", way);
        card_at("A", mine, uid);
        here_beside(id, "ContactCard", mine);
        WAIT(BOTH, 20);
        M.failed = 0;
        LOCKED(S.down = 1000000);
        wait_ms(50);
        engine_push(moves_beside(temp, id, other, "ContactCard", mine));
        wait_ms(100);
        card_at("Q", theirs, uid);
        Buf b = {0}, n = {0};
        CHECK(jmap_db_get(jmap_ops_db(), "op-last", &b));
        const unsigned long long at = b.p ? strtoull(b.p, NULL, 10) : 0;
        b.n = 0;
        snprintf(key, sizeof key, "op/%d/%llu", other, at);
        CHECK(jmap_db_get(jmap_ops_db(), key, &b));
        char *tried = b.p ? strstr(b.p, "\"tried\":false") : NULL;
        CHECK(tried);
        if (!tried) return 1;
        Arena arena = {0};
        const Json *was = json_parse(&arena, b.p, b.n);
        buf_fmt(&n, "{\"ours\":\"%s\",%.*s\"tried\":true%s", theirs, (int)(tried - b.p - 1), b.p + 1, tried + 13);
        jmap_db_put(jmap_ops_db(), key, n.p, n.n);
        n.n = 0;
        buf_fmt(&n, "{\"op\":\"del\",\"temp\":0,\"jids\":[\"%s\"],\"own\":true,\"whose\":\"%s\",\"quiet\":true,\"kind\":\"ContactCard\"}", mine, json_str(was, "fromWhose"));
        snprintf(key, sizeof key, "op/%d/%llu", id, at + 1);
        jmap_db_put(jmap_ops_db(), key, n.p, n.n);
        n.n = 0;
        buf_fmt(&n, "{\"op\":\"del\",\"temp\":%d,\"jids\":[\"%s\"],\"own\":true,\"whose\":\"%s\",\"quiet\":true,\"back\":true,\"kind\":\"ContactCard\"}", way ? temp : 0, theirs, json_str(was, "whose"));
        snprintf(key, sizeof key, "op/%d/%llu", other, at + 2);
        jmap_db_put(jmap_ops_db(), key, n.p, n.n);
        jmap_db_commit(jmap_ops_db(), true);
        arena_free(&arena), buf_free(&b), buf_free(&n);
        writes_are(0);
        engine_stop(); model_clear(); loop_step(0);
        writes_are(-1);
        engine_start();
        LOCKED(S.down = 0);
        engine_sync();
        WAIT(BOTH, 20);
        wait_ms(500);
        CHECK((count_beside("A", uid) == 1 && !count_beside("Q", uid)) || (printf("    of the version before, two records, and then taken back, %d: %d where it was, %d in the other, told %d %s\n", way, count_beside("A", uid), count_beside("Q", uid), M.failed, M.refused), false));
    }
    writes_are(0);
    engine_stop(); model_clear(); loop_step(0);
    writes_are(-1);
    printf(bad ? "  beside: %d wrong\n" : "beside: good\n", bad);
    return bad != 0;
}
static int marks(void) {
    extern atomic_int jmap_poll, jmap_settle;
    jmap_poll = 1; jmap_settle = 2;
    S.objects = S.no_events = true;
    S.max_calls = 16;
    for (int i = 0; i < 16; i++) { char a[12], u[12]; snprintf(a, sizeof a, "c%d", i); snprintf(u, sizeof u, "card%d", i); card_made(a, u); }
    static const char *const URLS[] = {"https://api.x.ge/session", "https://new.x.ge/session"};
    id = engine_add_account("me@x.ge", "Me", URLS[0], "me", "pw", false);
    int other = engine_add_account("other@x.ge", "Other", URLS[0], "other", "pw", false);
    WAIT(BOTH && contact_named("card8"), 10);
    // Another host and back, in one run: it is the same mailbox, though there is no letter in it. And one that has nothing at all is judged by its account
    for (int i = 1; i >= 0; i--) {
        LOCKED(S.down = 1000000);
        engine_push(card_changes(id, "c0", i ? "{\"first\":true}" : "{\"second\":true}"));
        wait_ms(50);
        LOCKED(S.at = i ? "new.x.ge" : "api.x.ge");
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
    LOCKED(S.at = "new.x.ge");
    CHECK(engine_add_account("me@x.ge", "Me", URLS[1], "me", "pw", false) == id);
    LOCKED((S.down = 0, S.at = NULL)); // the other account is still at the old host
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
    // Called off when the other one has it already, and the interface has not heard: it is a move like any other then, the other way. The run ends after any one of the writes of
    // that moment: it still lies in one of the two
    for (int k = 0; k < 4; k++) {
        char jid[8], uid[12], ref[12];
        snprintf(jid, sizeof jid, "c%d", 9 + k); snprintf(uid, sizeof uid, "card%d", 9 + k); snprintf(ref, sizeof ref, "#%d", 3010 + k);
        WAIT(BOTH && contact_named(uid), 20);
        engine_push(card_moves(3010 + k, id, other, jid));
        for (int i = 0; i < 400 && !card_is("Q", uid); i++) usleep(10000); // nothing is told meanwhile
        usleep(200000);
        writes_are(k);
        CHECK(!engine_move_back(other, "ContactCard", ref, id));
        usleep(200000);
        writes_are(0);
        engine_stop(); model_clear(); loop_step(0);
        writes_are(-1);
        engine_start(); engine_sync();
        WAIT(BOTH, 20);
        wait_ms(300);
        CHECK(card_is("A", uid) || card_is("Q", uid) || (printf("    ended after write %d: it is in neither\n", k), false));
    }
    // Called off while the other one is just making it. Again the run ends after any write: then it lies where it was, only there, and is shown there from the first moment of the next run on
    for (int k_ = 0; k_ < 18; k_++) { // from 9 on with a quote in its uid, which is a name like any other (the name itself stays plain, and is looked for)
        const int k = k_ % 9;
        char uid[12], ref[12];
        snprintf(uid, sizeof uid, "moved%d", k_); snprintf(ref, sizeof ref, "#%d", 3020 + k_);
        Op *o = op_new(OP_PUT, id);
        o->kind = xstrdup("ContactCard"); o->temp = 3040 + k_;
        Buf json = {0};
        buf_fmt(&json, "{\"@type\":\"Card\",\"version\":\"1.0\",\"uid\":\"%s%s\",\"name\":{\"full\":\"%s\"}}", k_ < 9 ? "" : "a\\\"", uid, uid);
        o->json = json.p;
        engine_push(o);
        WAIT(BOTH && contact_named(uid) && *contact_named(uid)->jid != '#', 20);
        char *jid = xstrdup(contact_named(uid)->jid);
        atomic_store(&S.slow_made, 300);
        engine_push(card_moves(3020 + k_, id, other, jid));
        usleep(150000);
        char *was = engine_move_back(other, "ContactCard", ref, id);
        CHECK(str_eq(was, jid));
        writes_are(k);
        usleep(600000);
        writes_are(0);
        engine_stop(); model_clear(); loop_step(0);
        writes_are(-1);
        atomic_store(&S.slow_made, 0);
        LOCKED(S.down = 1000000);
        engine_start();
        for (int way = 0; way < 2; way++) { // without a line, and when all is done
            WAIT(contact_named(uid), 5);
            int here = 0, there_ = 0;
            for (int i = 0; i < M.contacts.n; i++) if (M.contacts.v[i] && str_eq(M.contacts.v[i]->name, uid)) *(M.contacts.v[i]->account == id ? &here : &there_) += 1;
            CHECK((here == 1 && !there_) || (printf("    called off, and ended after write %d, %s: shown %d times where it was, %d times in the other\n", k, way ? "afterwards" : "without a line", here, there_), false));
            LOCKED(S.down = 0);
            engine_sync();
            WAIT(BOTH, 20);
            wait_ms(300);
        }
        CHECK((card_is("A", uid) && !card_is("Q", uid)) || (printf("    called off, and ended after write %d: %s where it was, %s in the other\n", k, card_is("A", uid) ? "there" : "gone", card_is("Q", uid) ? "there" : "not"), false));
        free(was), free(jid);
    }
    taken_home_again(other);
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
        writes_are(0); // the run that ends now writes nothing more over it
        engine_stop(); model_clear(); loop_step(0);
        writes_are(-1);
        engine_start();
        LOCKED(S.down = 0);
        engine_sync();
        WAIT(BOTH, 20);
        snprintf(say, sizeof say, "mark%d", i);
        CHECK((card_says("A", "card7", say) == (i > 0) && M.failed == !i) || (printf("    mark %d: done %d, failed %d\n", i, card_says("A", "card7", say), M.failed), false));
    }
    // The same host, and not a letter is another one; but the cards and the event have been given to others (663). What waited, a change, a deletion and a change of the event, hits none
    LOCKED(({ typeof(S.obj[0]) *n = &S.obj[S.n_obj++]; snprintf(n->account, 4, "A"); snprintf(n->kind, 16, "CalendarEvent"); snprintf(n->id, 12, "v77");
              n->json = xstrdup("{\"id\":\"v77\",\"uid\":\"ours77\",\"@type\":\"Event\",\"title\":\"Ours\",\"calendarIds\":{\"home\":true},\"start\":\"2031-01-01T10:00:00\",\"timeZone\":\"Etc/UTC\"}"); }));
    again();
    WAIT(BOTH && contact_named("card15"), 20);
    for (double end = now_s() + 20; now_s() < end;) { char *is = engine_object(id, "CalendarEvent", "v77"); free(is); if (is) break; engine_sync(); wait_ms(200); }
    for (int way = 0; way < 2; way++) { // first nothing has changed there, and all of it is done
        M.failed = 0;
        *M.refused = 0;
        LOCKED(S.down = 1000000);
        wait_ms(50);
        engine_push(card_changes(id, "c13", way ? "{\"wrong\":true}" : "{\"right\":true}"));
        Op *o = op_new(OP_DEL, id); o->kind = xstrdup("ContactCard"); op_id(o, &o->jids, &o->n, id, way ? "c15" : "c14"); engine_push(o);
        o = op_new(OP_PUT, id); o->kind = xstrdup("CalendarEvent"); o->json = xstrdup(way ? "{\"title\":\"Wrong\"}" : "{\"title\":\"Right\"}"); op_id(o, &o->jids, &o->n, id, "v77"); engine_push(o);
        wait_ms(50);
        pthread_mutex_lock(&S.mu);
        for (int i = 0; way && i < S.n_obj; i++) {
            if (!str_eq(S.obj[i].account, "A") || (!str_eq(S.obj[i].id, "c13") && !str_eq(S.obj[i].id, "c15") && !str_eq(S.obj[i].id, "v77"))) continue;
            const bool ev = *S.obj[i].id == 'v';
            Buf now = {0};
            if (ev) buf_str(&now, "{\"id\":\"v77\",\"uid\":\"theirs77\",\"@type\":\"Event\",\"title\":\"Theirs\",\"calendarIds\":{\"home\":true},\"start\":\"2031-02-02T10:00:00\",\"timeZone\":\"Etc/UTC\"}");
            else buf_fmt(&now, "{\"id\":\"%s\",\"uid\":\"theirs%s\",\"@type\":\"Card\",\"name\":{\"full\":\"theirs%s\"},\"addressBookIds\":{\"home\":true}}", S.obj[i].id, S.obj[i].id, S.obj[i].id);
            free(S.obj[i].json);
            S.obj[i].json = now.p;
        }
        S.down = 0;
        pthread_mutex_unlock(&S.mu);
        engine_sync();
        WAIT(BOTH, 20);
        wait_ms(300);
        const char *ev = "";
        there("A", way ? "\"theirs77\"" : "\"ours77\"", &ev);
        if (!way) CHECK(!M.failed && card_says("A", "card13", "right") && !card_is("A", "card14") && strstr(ev, "Right"));
        else CHECK((M.failed == 3 && strstr(M.refused, "older state") && !card_says("A", "theirsc13", "wrong") && card_is("A", "theirsc15") && !strstr(ev, "Wrong") && contact_named("theirsc13") && !contact_named("card13")) ||
                   (printf("    cards and events: told %d (%s), the card %s, the one to be deleted %s, the event %.60s\n", M.failed, M.refused, card_says("A", "theirsc13", "wrong") ? "changed" : "whole", card_is("A", "theirsc15") ? "is there" : "is gone", ev), false));
    }
    // A server that says nothing of a card but its id has not said that it is another one: what waits is done
    M.failed = 0;
    LOCKED(S.down = 1000000);
    wait_ms(50);
    engine_push(card_changes(id, "c13", "{\"unsaid\":true}"));
    wait_ms(50);
    LOCKED(({ S.card_bare = true; S.down = 0; }));
    engine_sync();
    WAIT(BOTH, 20);
    wait_ms(300);
    LOCKED(S.card_bare = false);
    CHECK(!M.failed && card_says("A", "theirsc13", "unsaid"));
    // It has a trouble with its cards, and the question whether they are the same always fails: some tries, and what waits is done (821)
    M.failed = 0;
    LOCKED(S.down = 1000000);
    wait_ms(50);
    engine_push(card_changes(id, "c13", "{\"silent\":true}"));
    wait_ms(50);
    LOCKED(({ S.card_deaf = true; S.down = 0; }));
    for (double end = now_s() + 30; now_s() < end && !card_says("A", "theirsc13", "silent");) engine_sync(), wait_ms(50);
    CHECK((!M.failed && card_says("A", "theirsc13", "silent")) || (printf("    the cards are never answered: told %d, state %d\n", M.failed, account_get(id)->state), false));
    LOCKED(S.card_deaf = false);
    // The same address and host, and another account: that alone says it
    M.failed = 0;
    LOCKED(S.down = 1000000);
    engine_push(card_changes(id, "c8", "{\"theirs\":true}"));
    wait_ms(50);
    const int knocks = LOCKED(S.knocks);
    CHECK(engine_add_account("me@x.ge", "Me", URLS[1], "other", "pw", false) == id);
    WAIT(LOCKED(S.knocks) > knocks, 20); // the worker of before is over: what it still sent, as the one that it was, would have been done, and rightly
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
static void card_there(const char *cid, const char *more);
static void card_rewritten(const char *cid, const char *more) { // by another computer
    pthread_mutex_lock(&S.mu);
    for (int i = S.n_obj; i-- > 0;) if (str_eq(S.obj[i].id, cid)) { free(S.obj[i].json); S.obj[i] = S.obj[--S.n_obj]; }
    pthread_mutex_unlock(&S.mu);
    card_there(cid, more);
}
// Changed here without a line, and meanwhile on another computer: nothing of either is lost, and what the server does not say is not guessed (864, 865). People that come after their group
// are in it (867)
static int cards_apart(void) {
    extern atomic_int jmap_poll;
    jmap_poll = 1;
    S.objects = S.no_events = S.exact = true;
    S.max_calls = 16, S.obj_page = 2;
    card_there("g", ",\"kind\":\"group\",\"members\":{\"u-late\":true,\"urn:uuid:u-c1\":true,\"u-nobody\":true}"); // one of them by another name than his card says (962)
    #define PHONES ",\"phones\":{\"k1\":{\"number\":\"111\"},\"k2\":{\"number\":\"222\"},\"k3\":{\"number\":\"333\"}}"
    card_there("c1", PHONES); card_there("c2", PHONES); card_there("c3", PHONES); card_there("late", "");
    id = engine_add_account("me@x.ge", "Me", "https://api.x.ge/session", "me", "pw", false);
    WAIT(contact_named("late"), 15); // at once: this server tells everything again and again
    const Contact *g = contact_named("g");
    CHECK(g && g->members.n == 2 && contact_named("late") && (g->members.v[0] == contact_named("late")->id || g->members.v[1] == contact_named("late")->id));
    WAIT(settled(), 15);
    LOCKED(S.down = 1000000);
    M.failed = 0;
    // c1: the number that is changed here has been deleted there. c2: a telephone has written the card anew, without its first number. c3: the server gives no answer at first
    engine_push(card_changes(id, "c1", "{\"phones/k1/number\":\"119\",\"notes\":{\"n\":{\"note\":\"written here\"}}}")); engine_push(card_changes(id, "c1", "{\"phones/k1/label\":\"Boat\"}"));
    engine_push(card_changes(id, "c2", "{\"phones/k2\":null}")); engine_push(card_changes(id, "c2", "{\"phones/k3/number\":\"339\"}"));
    wait_ms(300); // they are in its queue
    card_rewritten("c1", ",\"phones\":{\"k2\":{\"number\":\"222\"}}"); card_rewritten("c2", ",\"phones\":{\"k1\":{\"number\":\"222\"},\"k2\":{\"number\":\"333\"},\"k3\":{\"number\":\"444\"}}");
    LOCKED(S.down = 0);
    engine_sync();
    WAIT(settled(), 20);
    CHECK(!M.failed);
    CHECK(card_says("A", "u-c1", "\"119\"") && card_says("A", "u-c1", "written here") && card_says("A", "u-c1", "\"222\"") && !card_says("A", "u-c1", "\"111\""));
    CHECK(card_says("A", "u-c2", "\"444\"") && card_says("A", "u-c2", "\"339\"") && !card_says("A", "u-c2", "\"222\"") && !card_says("A", "u-c2", "\"333\""));
    // Two become one, and of the one that stays the server knows nothing any more, or it refuses it: then the other one stays, too (960). Nor does he go where somebody has written into his card
    // since (961); and in the queue of another account the order for him waits until the first one is done
    const int other = engine_add_account("other@x.ge", "Other", "https://api.x.ge/session", "other", "pw", false);
    WAIT(settled(), 20);
    static const char *const HOW[] = {"good", "gone", "refused", "news", "both"};
    for (int way = 0; way < 5; way++) for (int two = 0; two < 2; two++) { // two: he is in another account
        char one[12], his[12], uid[2][16], json[60];
        snprintf(one, sizeof one, "s%d%d", way, two); snprintf(his, sizeof his, "h%d%d", way, two); snprintf(uid[0], 16, "u-%s", one); snprintf(uid[1], 16, "u-%s", his);
        #define HIS() LOCKED(({ for (int i = 0; two && i < S.n_obj; i++) if (str_eq(S.obj[i].id, his)) memcpy(S.obj[i].account, "Q", 2); 0; }))
        card_there(one, PHONES); card_there(his, PHONES); HIS();
        LOCKED((S.state++, 0));
        engine_sync();
        WAIT(contact_named(his) && settled(), 20);
        LOCKED(S.down = 1000000);
        M.failed = 0;
        snprintf(json, sizeof json, "{\"phones/new\":{\"number\":\"7%d%d\"}}", way, two);
        Op *del = op_new(OP_DEL, two ? other : id), *all[] = {card_changes(id, one, json), del};
        del->kind = xstrdup("ContactCard"), del->json = ({ Buf b = {0}; buf_fmt(&b, "{\"name\":{\"full\":\"%s\"}" PHONES "}", his); b.p; });
        op_id(del, &del->jids, &del->n, del->account, his);
        all[0]->group = all[1]->group = (u32)(50 + way * 2 + two);
        engine_push_all(all, 2);
        wait_ms(200);
        if (way == 4) again(); // over a restart
        if (way == 1) { pthread_mutex_lock(&S.mu); for (int i = 0; i < S.n_obj; i++) if (str_eq(S.obj[i].id, one)) S.obj[i].dead = true; pthread_mutex_unlock(&S.mu); }
        if (way == 3) { card_rewritten(his, ",\"phones\":{\"k1\":{\"number\":\"111\"},\"k9\":{\"number\":\"999\"}}"); HIS(); }
        LOCKED((S.photos = way == 2 ? 4 : 0, S.down = 0));
        engine_sync();
        wait_ms(300);
        WAIT(settled(), 40);
        const bool goes = way == 0 || way == 4;
        CHECK(card_is(two ? "Q" : "A", uid[1]) != goes || (printf("    %s, %d\n", HOW[way], two), false));
        CHECK(M.failed == !goes || (printf("    %s, %d: %d said, %s\n", HOW[way], two, M.failed, M.why), false));
        CHECK(way == 1 || way == 2 || card_says("A", uid[0], json + 23));
        LOCKED(S.photos = 0);
    }
    // That is taken back: two of them are made anew, and what was theirs goes out of the one that stays only when both are there (970). refused: which of the two the server does not make.
    // far: he is in another account
    for (int way = 0, temp = 9000; way < 8; way++) {
        const int refused = way < 6 ? way % 3 : 1 + way % 2;
        const bool far = way / 3 == 1, over = way >= 6;
        char one[12], uid[3][16], json[90];
        snprintf(one, sizeof one, "t%d", way); snprintf(uid[0], 16, "u-%s", one);
        card_there(one, PHONES);
        LOCKED((S.state++, 0));
        engine_sync();
        WAIT(contact_named(one) && settled(), 20);
        LOCKED(S.down = 1000000);
        M.failed = 0;
        Op *all[3];
        for (int i = 0; i < 2; i++) {
            snprintf(uid[1 + i], 16, "u-t%d%c", way, 'a' + i);
            all[i] = op_new(OP_PUT, i && far ? other : id), all[i]->kind = xstrdup("ContactCard"), all[i]->temp = ++temp;
            Buf b = {0};
            buf_fmt(&b, "{\"@type\":\"Card\",\"uid\":\"%s\",\"name\":{\"full\":\"Back %d%d\"},\"phones\":{\"k%d\":{\"number\":\"%d%d%d\"}}}", uid[1 + i], way, i, i + 1, i + 1, i + 1, i + 1);
            all[i]->json = b.p;
        }
        snprintf(json, sizeof json, "{\"phones/k1\":null,\"phones/k2\":null}");
        all[2] = card_changes(id, one, json);
        for (int i = 0; i < 3; i++) all[i]->group = (u32)(80 + way);
        engine_push_all(all, 3);
        wait_ms(200);
        if (over) again(); // over a restart
        LOCKED((S.unmade = refused ? uid[refused] : NULL, S.down = 0, 0));
        engine_sync();
        wait_ms(300);
        WAIT(settled(), 40);
        CHECK((card_is("A", uid[1]) == (refused != 1) && card_is(far ? "Q" : "A", uid[2]) == (refused != 2)) || (printf("    way %d\n", way), false));
        CHECK((M.failed == !!refused && card_says("A", uid[0], "\"111\"") == !!refused && card_says("A", uid[0], "\"222\"") == !!refused && card_says("A", uid[0], "\"333\"")) || (printf("    way %d: %d said, %s\n", way, M.failed, M.why), false));
        LOCKED((S.unmade = NULL, 0)), M.failed = 0;
    }
    // Many are brought in and taken back before they have had their turn: the server hears of none but the one that it was asked for already. After a restart they may go there and come back,
    // but none stays, and nobody is told that something failed
    for (int over = 0, temp = 9100; over < 2; over++) {
        enum { MANY = 40 };
        LOCKED(S.down = 1000000);
        M.failed = 0;
        const int had = LOCKED(S.n_obj), first = temp + 1;
        for (int i = 0; i < MANY; i++) {
            Op *o = op_new(OP_PUT, id);
            o->kind = xstrdup("ContactCard"), o->temp = ++temp;
            Buf b = {0};
            buf_fmt(&b, "{\"@type\":\"Card\",\"uid\":\"u-off%d-%d\",\"name\":{\"full\":\"Off %d\"}}", over, i, i);
            o->json = b.p;
            engine_push(o);
        }
        for (int i = MANY; i-- > 1;) { // all but the first of them
            Op *o = op_new(OP_DEL, id);
            char ref[16];
            snprintf(ref, sizeof ref, "#%d", first + i);
            o->kind = xstrdup("ContactCard");
            op_id(o, &o->jids, &o->n, id, ref);
            engine_push(o);
        }
        wait_ms(200);
        if (over) again();
        LOCKED(S.down = 0);
        engine_sync();
        wait_ms(300);
        WAIT(settled(), 60);
        int there = 0;
        for (int i = 0; i < MANY; i++) { char uid_[24]; snprintf(uid_, sizeof uid_, "u-off%d-%d", over, i); there += card_is("A", uid_); }
        CHECK(there == 1 && !M.failed);
        const int made = LOCKED(S.n_obj) - had;
        CHECK((over ? made <= MANY : made <= 2) || (printf("    %d were made there\n", made), false));
    }
    // One of which nothing is known here, and the server does not say: nothing is written over it
    LOCKED(S.down = 1000000);
    card_there("c9", PHONES);
    engine_push(card_changes(id, "c9", "{\"phones/new\":{\"number\":\"999\"}}"));
    LOCKED((S.no_card = 2, S.down = 0));
    engine_sync();
    WAIT(settled(), 40);
    CHECK(!M.failed && card_says("A", "u-c9", "\"999\"") && card_says("A", "u-c9", "\"111\"") && card_says("A", "u-c9", "\"333\""));
    engine_stop(); model_clear(); loop_step(0);
    for (int i = 0; i < S.n_obj; i++) free(S.obj[i].json);
    free(S.last);
    printf(bad ? "  cards: %d wrong\n" : "", bad);
    return bad != 0;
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
// What another program does to a contact is told by the server, under either name: ContactCard, and Contact as Cyrus has it (1150)
static bool card_here(const char *name) { for (int i = 0; i < M.contacts.n; i++) if (str_eq(M.contacts.v[i]->name, name)) return true; return false; }
static int contact_news(void) {
    LOCKED((S.objects = true, S.max_calls = 16, X.event = "ContactCard"));
    card_there("c0", "");
    id = engine_add_account("me@x.ge", "Me", "https://api.x.ge/session", "me", "pw", false);
    WAIT(settled() && card_here("c0"), 15);
    LOCKED(S.event = "A");
    WAIT(!LOCKED(S.event), 5);
    for (int k = 0; k < 2; k++) {
        all_quiet();
        card_there(k ? "c2" : "c1", "");
        LOCKED((X.event = k ? "Contact" : "ContactCard", S.event = "A"));
        for (double end = now_s() + 6; now_s() < end && !card_here(k ? "c2" : "c1");) wait_ms(20);
        CHECK(card_here(k ? "c2" : "c1") || (printf("    told as %s: not seen\n", X.event), false));
    }
    engine_stop();
    printf(bad ? "%d wrong\n" : "news: good\n", bad);
    return bad != 0;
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
    // It got through, and the power took everything that said so, also that it was tried: the order looks as if nobody had begun with it. It is not made again,
    // for the guests of an event would be invited twice
    LOCKED(S.down = 1000000);
    again();
    Op *cut = op_new(OP_PUT, id);
    cut->kind = xstrdup("CalendarEvent"); cut->temp = 6002; cut->fresh = true;
    cut->json = xstrdup("{\"@type\":\"Event\",\"uid\":\"u-cut\",\"title\":\"Once\",\"start\":\"2031-01-01T10:00:00\"}");
    engine_push(cut);
    LOCKED(({ typeof(S.obj[0]) *n = &S.obj[S.n_obj++]; snprintf(n->account, 4, "A"); snprintf(n->kind, 16, "CalendarEvent"); snprintf(n->id, 12, "o%d", S.n_obj); n->json = xstrdup("{\"@type\":\"Event\",\"uid\":\"u-cut\",\"title\":\"Once\"}"); 0; }));
    again();
    LOCKED(S.down = 0);
    engine_sync();
    wait_ms(300);
    WAIT(settled(), 40);
    CHECK(there("A", "u-cut", NULL) == 1 && !M.failed);
    // The model gives back a picture that came from there: then the file itself goes, not what we would make of it
    Contact *c = contact_named("old4");
    Buf pic = {0};
    CHECK(c && c->photo && engine_photo(c->photo, &pic) && pic.n == old.n && !memcmp(pic.p, old.p, old.n));
    buf_free(&pic); buf_free(&old);
    // The server never says what the media of a card are. That is given up and said, and what comes in is shown (906)
    LOCKED((S.photos = 0, S.card_deaf = true));
    M.failed = 0;
    contact_put("old0", 0, "{}", RED, true);
    wait_ms(1000);
    LOCKED(new_mail("Comes all the same", "all@x.ge"));
    CHECK((IN_TIME(M.failed && by_subject(id, "Comes all the same"), 90)) || (printf("    a card that is never said: told %d, letter %s\n", M.failed, by_subject(id, "Comes all the same") ? "there" : "not there"), false));
    LOCKED(S.card_deaf = false);
    WAIT(settled(), 40);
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
// The address leads to another host. The worker of before may be anywhere just then, also with an order between its last look at `stop` and the wire: that goes to the old host, and not to
// the server that is at the new one. Here both are the same made-up one
static int address(const char *url) {
    LOCKED(S.at = strstr(url, "new.x.ge") ? "new.x.ge" : "api.x.ge");
    return engine_add_account("me@x.ge", "Me", url, "", "pw", false);
}
static int number_of(const char *subject) { const Email *e = by_subject(id, subject); return e ? atoi(e->jid + 1) : 0; }
void make_other(int n, const char *subject) { // by this id the new server has another letter
    pthread_mutex_lock(&S.mu);
    SMail *m = &S.mail[n - 1];
    snprintf((char *)m->subject, sizeof m->subject, "%s", subject);
    snprintf((char *)m->mid, sizeof m->mid, "other%d", n);
    m->other++; // it came at another time
    S.lines++; // no connection to the one before leads to this one
    pthread_mutex_unlock(&S.mu);
}
static void only_these(const int *keep, int n) { // and nothing else is there: the other server never had what we know of the old one
    pthread_mutex_lock(&S.mu);
    for (int i = 0; i < S.n; i++) {
        bool in = false;
        for (int k = 0; k < n; k++) in |= keep[k] == i + 1;
        if (!in && !S.mail[i].dead) S.mail[i].dead = true, S.mail[i].changed = ++S.state;
    }
    pthread_mutex_unlock(&S.mu);
}
// The address is added again with another server. What waited has ids that mean something else there: nothing is done to those letters. What was written goes on (542)
static void another_server(void) {
    static const char *const URLS[] = {"https://new.x.ge/session", "https://api.x.ge/session"};
    WAIT(settled(), 20);
    pthread_mutex_lock(&S.mu);
    for (int i = 0; i < S.n; i++) if (str_eq(S.mail[i].subject, "Kept draft") && !S.mail[i].dead) S.mail[i].dead = true, S.mail[i].changed = ++S.state; // of the tests before
    for (int i = 0; i < 400 && S.n < MAX_MAIL * 2 - 200; i++) { char s[20], m[20]; snprintf(s, sizeof s, "Crowd %d", i); snprintf(m, sizeof m, "crowd%d", i); new_mail(s, m); } // more than are looked at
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
    CHECK(address(URLS[0]) == id);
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
    only_these((const int[]){a, b, c, old}, 4);
    for (int i = 0; i < 300 && S.n < MAX_MAIL * 2 - 200; i++) { char s[20], m[20]; snprintf(s, sizeof s, "Theirs %d", i); snprintf(m, sizeof m, "theirs%d", i); LOCKED(new_mail(s, m)); }
    M.failed = 0;
    CHECK(address(URLS[1]) == id);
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
    // Yet another one, and the power goes a moment after it is written down whose this is now: the letters of the old one are not there again under the new name. What is done
    // to them would be done to those that have their ids there
    char path[1200];
    LOCKED(S.down = 1000000);
    wait_ms(50);
    for (int i = 1; i <= 3; i++) {
        const int n_ = i == 1 ? a : i == 2 ? b : c;
        char s[20];
        snprintf(s, sizeof s, "Third %d", i);
        make_other(n_, s);
        LOCKED(snprintf(S.mail[n_ - 1].mid, sizeof S.mail[n_ - 1].mid, "third%d", i));
    }
    only_these((const int[]){a, b, c}, 3); // a small one: of the hundreds that were known it has these three names, for others
    CHECK(address(URLS[0]) == id);
    LOCKED(S.down = 0);
    engine_sync();
    WAIT(settled() && by_subject(id, "Third 3") && !by_subject(id, "Other 3"), 40);
    wait_ms(200);
    CHECK(mail_to_disk());
    const long sure = atomic_load(&mail_sure);
    writes_are(0);
    engine_stop(); model_clear(); loop_step(0);
    writes_are(-1);
    snprintf(path, sizeof path, "%s/mail-%d.log", dir_data(), id);
    CHECK(sure > 0 && !truncate(path, sure));
    engine_start(); engine_sync();
    WAIT(settled() && (by_subject(id, "Third 3") || by_subject(id, "Other 3")), 20);
    wait_ms(300);
    const bool old_one = by_subject(id, "Other 3");
    snprintf(jid, sizeof jid, "e%d", c);
    o = on_mail(OP_DESTROY, jid); op_id(o, &o->remove, &o->n_remove, id, "inbox"); engine_push(o);
    WAIT(settled(), 20);
    CHECK(!old_one || (printf("    the letter that was shown is that of the old server, and of the new one another is %s\n", LOCKED(S.mail[c - 1].dead) ? "deleted" : "meant"), false));
}
// Whether it is another mailbox, where little speaks for it or against it (610)
static void same_or_other(void) {
    static const char *const URLS[] = {"https://api.x.ge/session", "https://new.x.ge/session"};
    int to = 0;
#define MOVES_TO(...) do { LOCKED(S.down = 1000000); wait_ms(50); __VA_ARGS__; CHECK(address(URLS[to ^= 1]) == id); LOCKED(S.down = 0); engine_sync(); } while (0)
    WAIT(settled(), 30);
    CHECK(address(URLS[0]) == id);
    engine_sync();
    WAIT(settled(), 30);
    // The same server under another name, and everything on it has been deleted by another program. It holds a letter for its time: by that it is known, and it can be taken back
    const int calls = LOCKED(S.max_calls);
    LOCKED((S.later = true, S.max_calls = 16, S.held = 0, S.held_off = false));
    for (int i = 0; i < 5; i++) { char s[20], m[20]; snprintf(s, sizeof s, "Emptied %d", i); snprintf(m, sizeof m, "emptied%d", i); LOCKED(new_mail(s, m)); }
    again();
    WAIT(settled() && by_subject(id, "Emptied 4"), 30);
    Draft *d = xcalloc(1, sizeof *d);
    d->id = 9301; d->account = id; d->plain = true; d->send_at = time(NULL) + 7200;
    d->subject = xstrdup("Held there"); d->text = xstrdup("x");
    vec_push(&d->to, ((Addr){NULL, xstrdup("you@x.ge")}));
    Op *o = op_new(OP_SEND, id);
    o->draft = d; o->temp = 9301; o->name = xstrdup("later");
    engine_push(o);
    WAIT(held_noted() && settled(), 30);
    M.failed = M.sent_ok = M.sent_bad = 0;
    MOVES_TO(post(9302, "Goes to the emptied", "you@x.ge", NULL, false); wait_ms(50); only_these(NULL, 0));
    WAIT(settled() && M.sent_ok == 1, 40);
    wait_ms(300);
    CHECK((!M.failed && given("you@x.ge Goes to the emptied;") == 1 && !by_subject(id, "Emptied 1") && !by_subject(id, "Emptied 4")) || (printf("    emptied: failed %d %s, went %d\n", M.failed, M.why, given("you@x.ge Goes to the emptied;")), false));
    CHECK(engine_take_back(id, 9301) == TAKEN);
    o = op_new(OP_UNSEND, id);
    o->temp = 9301; o->name = xstrdup("later");
    engine_push(o);
    WAIT(settled(), 20);
    wait_ms(200);
    CHECK((LOCKED(S.held_off) && !M.failed && !given("you@x.ge Held there;")) || (printf("    the letter for later: called off %d, told %s\n", LOCKED(S.held_off), M.why), false));
    pthread_mutex_lock(&S.mu);
    for (int i = 0; i < S.submissions; i++) S.sub_gone[i] = true;
    pthread_mutex_unlock(&S.mu);
    AGAIN_WITH(S.later = false, S.held = 0, S.max_calls = calls);
    WAIT(settled(), 30);
    // Emptied, and nothing is held: nobody can say that it is the same. All of it is fetched anew, which is nothing, and a letter that waited goes, once
    for (int i = 0; i < 5; i++) { char s[20], m[20]; snprintf(s, sizeof s, "Emptied %d", i); snprintf(m, sizeof m, "again%d", i); LOCKED(new_mail(s, m)); }
    engine_sync();
    WAIT(settled() && by_subject(id, "Emptied 4"), 30);
    M.failed = M.sent_ok = M.sent_bad = 0;
    MOVES_TO(post(9303, "Goes to nobody we know", "you@x.ge", NULL, false); wait_ms(50); only_these(NULL, 0));
    WAIT(settled() && M.sent_ok == 1, 40);
    wait_ms(300);
    CHECK(!M.failed && !M.sent_bad && given("you@x.ge Goes to nobody we know;") == 1 && !by_subject(id, "Emptied 4"));
    // The letters have been moved to a new server: the same ones, under other names. First the names are given to other letters of the same lot, then none of the old names is there
    int e[4];
    for (int way = 0; way < 2; way++) {
        only_these(NULL, 0);
        for (int i = 0; i < 4; i++) { char s[20], m[20]; snprintf(s, sizeof s, "Lot %d", i); snprintf(m, sizeof m, "lot%d-%d", way, i); e[i] = LOCKED(new_mail(s, m)->id); }
        engine_sync();
        WAIT(settled() && by_subject(id, "Lot 3"), 30);
        M.failed = 0;
        char jid[20];
        snprintf(jid, sizeof jid, "e%d", e[1]);
        MOVES_TO(o = on_mail(OP_KEYWORDS, jid); op_word(o, &o->add, &o->n_add, "$flagged"); engine_push(o); wait_ms(50);
            if (way) only_these(NULL, 0);
            for (int i = 0; i < 4; i++) {
                const int to_ = way ? LOCKED(new_mail("", "")->id) : e[(i + 1) % 4];
                char s[20];
                snprintf(s, sizeof s, "Lot %d", i);
                make_other(to_, s);
                LOCKED(snprintf(S.mail[to_ - 1].mid, sizeof S.mail[to_ - 1].mid, "lot%d-%d", way, i));
            });
        WAIT(settled() && by_subject(id, "Lot 0") && by_subject(id, "Lot 3"), 40);
        wait_ms(300);
        int flagged = 0, wrong = 0;
        pthread_mutex_lock(&S.mu);
        for (int i = 0; i < S.n; i++) flagged += !S.mail[i].dead && S.mail[i].flagged;
        pthread_mutex_unlock(&S.mu);
        for (int i = 0; i < 4; i++) { char s[20], j[20]; snprintf(s, sizeof s, "Lot %d", i); snprintf(j, sizeof j, "e%d", number_of(s)); const Email *x = by_subject(id, s); wrong += !x || !str_eq(x->jid, j); }
        CHECK((!flagged && !wrong && M.failed == 1) || (printf("    moved, %s: %d flagged there, %d under a wrong name, %d told\n", way ? "new names" : "names changed", flagged, wrong, M.failed), false));
    }
    // The server does not answer to the look, or refuses it: nobody knows, and nothing is done to any letter until it does. Then it is another one
    for (int way = 0; way < 2; way++) {
        only_these(NULL, 0);
        LOCKED(new_mail("Looked at", way ? "looked1" : "looked0"));
        engine_sync();
        WAIT(settled() && by_subject(id, "Looked at"), 30);
        char jid[20];
        const int one = number_of("Looked at");
        snprintf(jid, sizeof jid, "e%d", one);
        M.failed = 0;
        MOVES_TO(o = on_mail(OP_DESTROY, jid); op_id(o, &o->remove, &o->n_remove, id, "inbox"); engine_push(o); wait_ms(50); only_these(&one, 1); make_other(one, "Another lot"); if (way) S.look_refused = 3; else S.no_looking = 3);
        for (int i = 0; i < 400 && LOCKED(S.no_looking + S.look_refused) && !LOCKED(S.mail[one - 1].dead); i++) engine_sync(), wait_ms(50);
        WAIT(settled() && by_subject(id, "Another lot"), 40);
        CHECK((!LOCKED(S.mail[one - 1].dead) && M.failed == 1 && !LOCKED(S.no_looking + S.look_refused)) || (printf("    %s: the letter there is %s, told %d, %d left\n", way ? "refused" : "no answer", LOCKED(S.mail[one - 1].dead) ? "deleted" : "whole", M.failed, LOCKED(S.no_looking + S.look_refused)), false));
        LOCKED((S.no_looking = S.look_refused = 0));
    }
#undef MOVES_TO
}
// A server that answers otherwise than Stalwart, or has a trouble of its own that lasts: the mail goes on (820 to 824)
static void star(int n) { char jid[20]; snprintf(jid, sizeof jid, "e%d", n); Op *o = on_mail(OP_KEYWORDS, jid); op_word(o, &o->add, &o->n_add, "$flagged"); engine_push(o); }
static void other_servers(void) {
    extern atomic_int jmap_pause;
    WAIT(settled(), 30);
    CHECK(address("https://api.x.ge/session") == id);
    LOCKED(S.max_calls = 16);
    engine_sync();
    WAIT(settled(), 30);
    int one = LOCKED(new_mail("One", "one@x.ge")->id);
    engine_sync();
    WAIT(settled() && by_subject(id, "One"), 30);
    // Another version reads an odd Message-ID in another way. The letter is as large as it was, and came when it came: it is the same
    M.failed = 0;
    LOCKED(S.down = 1000000); wait_ms(50);
    star(one);
    LOCKED((S.says_otherwise = true, S.down = 0));
    CHECK((IN_TIME(LOCKED(S.mail[one - 1].flagged) || M.failed, 20) && !M.failed) || (printf("    read in another way: told %d %s\n", M.failed, M.why), false));
    LOCKED(S.says_otherwise = false);
    WAIT(settled(), 30);
    // One letter in the store of the server is broken, and every look at it fails, today and tomorrow
    LOCKED(S.mail[one - 1].flagged = false);
    M.failed = 0;
    LOCKED(S.down = 1000000); wait_ms(50);
    star(one);
    LOCKED((S.no_looking = 1 << 30, S.down = 0));
    CHECK((IN_TIME(LOCKED(S.mail[one - 1].flagged), 20) && !M.failed) || (printf("    the look always fails: %s, state %d\n", LOCKED(S.mail[one - 1].flagged) ? "done" : "not done", account_get(id)->state), false));
    LOCKED(S.no_looking = 0);
    WAIT(settled(), 30);
    // Sending is down there. What comes in is shown, also while a letter for later lies there
    LOCKED((S.later = true, S.held = 0, S.held_off = false));
    again();
    WAIT(settled(), 30);
    Draft *d = xcalloc(1, sizeof *d);
    d->id = 9501; d->account = id; d->plain = true; d->send_at = time(NULL) + 7200;
    d->subject = xstrdup("For later"); d->text = xstrdup("x");
    vec_push(&d->to, ((Addr){NULL, xstrdup("you@x.ge")}));
    Op *o = op_new(OP_SEND, id);
    o->draft = d; o->temp = 9501; o->name = xstrdup("later");
    engine_push(o);
    WAIT(held_noted() && settled(), 30);
    LOCKED(S.subs_fail = true);
    again();
    int two = LOCKED(new_mail("Comes all the same", "two@x.ge")->id);
    CHECK((IN_TIME(by_subject(id, "Comes all the same") && account_get(id)->state == ACC_OK, 20)) || (printf("    sending is down: state %d\n", account_get(id)->state), false));
    // Taken back meanwhile: it is tried some times, then it is said, and all else goes on
    M.failed = 0; *M.why = 0;
    CHECK(engine_take_back(id, 9501) == TAKEN);
    o = op_new(OP_UNSEND, id);
    o->temp = 9501; o->name = xstrdup("later");
    engine_push(o);
    star(two);
    CHECK((IN_TIME(M.failed && LOCKED(S.mail[two - 1].flagged), 20) && strstr(M.why, "may still")) || (printf("    taken back: told %d %s, the star %d\n", M.failed, M.why, LOCKED(S.mail[two - 1].flagged)), false));
    // A letter is sent just then, and nobody can say what became of it: it waits for that alone, and nothing else waits with it (826)
    M.sent_ok = M.sent_bad = in_doubt = 0;
    const int was = atomic_exchange(&jmap_pause, 2);
    post(9503, "While it is down", "you@x.ge", NULL, false);
    wait_ms(1500);
    LOCKED(new_mail("And this one too", "three@x.ge"));
    CHECK((IN_TIME(by_subject(id, "And this one too") && account_get(id)->state == ACC_OK, 20) && !M.sent_ok && !M.sent_bad) || (printf("    a letter on its way: state %d, sent %d, back %d %s\n", account_get(id)->state, M.sent_ok, M.sent_bad, M.why), false));
    LOCKED((S.subs_fail = false, S.later = false, S.held = 0));
    CHECK(IN_TIME(M.sent_ok || in_doubt, 40)); // and once it answers again it is found out
    atomic_store(&jmap_pause, was);
    pthread_mutex_lock(&S.mu);
    for (int i = 0; i < S.submissions; i++) S.sub_gone[i] = true;
    pthread_mutex_unlock(&S.mu);
    again();
    WAIT(settled(), 30);
    // The server moves to another name and is still starting there: it answers, and for some time has nothing but an error for whoever asks for a letter. It is the same mailbox, and
    // what waits is done (911). The same where only one letter is broken there
    for (int broken = 0; broken < 2; broken++) {
        LOCKED(S.mail[one - 1].flagged = false);
        M.failed = 0;
        LOCKED(S.down = 1000000); wait_ms(50);
        star(one);
        CHECK(address(broken ? "https://api.x.ge/session" : "https://new.x.ge/session") == id);
        LOCKED((S.no_looking = broken ? 0 : 9, S.no_look_at = broken ? two : 0, S.down = 0));
        CHECK((IN_TIME(LOCKED(S.mail[one - 1].flagged) || M.failed, 40) && !M.failed) || (printf("    it has moved, and %s: told %d %s\n", broken ? "one letter is broken" : "is still starting", M.failed, M.why), false));
        LOCKED((S.no_looking = 0, S.no_look_at = 0));
        WAIT(settled(), 30);
    }
    // The address goes to a server of another make, which refuses the names of the old one: that server is another one, and the mail there is shown
    M.failed = 0;
    LOCKED((S.stand = true, S.stands = false));
    star(one);
    WAIT(LOCKED(S.stands), 20); // as far as it can be, and it goes on when the new one is there: it is with the old one still
    LOCKED(S.down = 1000000);
    only_these(&one, 1);
    make_other(one, "On the new server");
    LOCKED((S.names_strange = true, S.mail[one - 1].flagged = false));
    CHECK(address("https://new.x.ge/session") == id);
    LOCKED((S.down = 0, S.stand = false));
    CHECK((IN_TIME(by_subject(id, "On the new server") && !by_subject(id, "One") && M.failed, 20) && !LOCKED(S.mail[one - 1].flagged)) || (printf("    strange names: told %d, state %d, the star %d\n", M.failed, account_get(id)->state, LOCKED(S.mail[one - 1].flagged)), false));
    LOCKED(S.names_strange = false);
    WAIT(settled(), 30);
    // The same order of events where the old server still stands: the order that was with it goes to it, to the letter that was meant, and nobody has to hear of it
    M.failed = 0;
    LOCKED((S.stand = true, S.stands = false, S.old_did = 0));
    star(one);
    WAIT(LOCKED(S.stands), 20);
    LOCKED((S.down = 1000000, S.old_lives = true));
    make_other(one, "On a third server");
    LOCKED((snprintf(S.mail[one - 1].mid, sizeof S.mail[one - 1].mid, "third-one@x.ge"), S.mail[one - 1].flagged = false));
    CHECK(address("https://api.x.ge/session") == id);
    LOCKED((S.down = 0, S.stand = false));
    CHECK(IN_TIME(by_subject(id, "On a third server"), 20));
    wait_ms(300);
    CHECK((LOCKED(S.old_did) == 1 && !LOCKED(S.mail[one - 1].flagged) && !M.failed) || (printf("    the old one still answers: it did %d, here the star %d, told %d %s\n", LOCKED(S.old_did), LOCKED(S.mail[one - 1].flagged), M.failed, M.why), false));
    LOCKED(S.old_lives = false);
    WAIT(settled(), 30);
}
// Whose the ids are is known before anything goes by them: also for what does not wait in the queue, over a connection that is new though nobody said so, and in an account of
// somebody else whose mail is not shared any more
static void source_told(const void *p, size_t n, const char *err, void *user) { (void)n; snprintf(user, 200, "%s", p ? "it came" : err ? err : "?"); }
static void first_looked(void) {
    WAIT(settled(), 30);
    CHECK(address("https://api.x.ge/session") == id);
    LOCKED((S.max_calls = 16, S.at = NULL));
    engine_sync();
    WAIT(settled(), 30);
    // The other server lets one wait for the look at its letters. A letter of the old one is opened, and one is imported into a mailbox that we know from there
    const int one = LOCKED(new_mail("Read before", "before@x.ge")->id), took = LOCKED(S.n_took);
    engine_sync();
    WAIT(settled() && by_subject(id, "Read before"), 30);
    LOCKED(S.down = 1000000); wait_ms(50);
    only_these(&one, 1);
    make_other(one, "Theirs");
    memset(&imp, 0, sizeof imp);
    LOCKED((S.takes = true, S.n_blobs = 0, S.no_looking = 3, S.early = 0));
    CHECK(address("https://new.x.ge/session") == id);
    engine_want_body(by_subject(id, "Read before"));
    char source[200] = "";
    engine_source(id, by_subject(id, "Read before")->jid, source_told, source);
    import_push("tooearly", false, "");
    LOCKED(S.down = 0);
    CHECK((IN_TIME(settled() && by_subject(id, "Theirs") && imp.came + imp.refused && *source, 40) && !LOCKED(S.early) && LOCKED(S.n_took) == took && imp.refused == 1 && strstr(imp.why, "another mail server") && strstr(source, "another mail server"))
        || (printf("    before the look: %d texts, %d letters into \"%s\", %d refused %s; the source: %s\n", LOCKED(S.early), LOCKED(S.n_took) - took, S.took_into, imp.refused, imp.why, source), false));
    // and from then on both go
    CHECK(body_of("Theirs") == BODY_READY);
    import_push("intime", false, "");
    CHECK(IN_TIME(imp.came == 1, 20));
    LOCKED(S.takes = false);
    // The server was set back while nobody asked it for anything, and all connections to it were closed. Nothing tells of it, and the very first that comes is an order
    engine_sync();
    WAIT(settled(), 30);
    all_quiet();
    M.failed = 0;
    make_other(one, "After it was set back");
    LOCKED((snprintf(S.mail[one - 1].mid, sizeof S.mail[one - 1].mid, "setback@x.ge"), S.mail[one - 1].flagged = false));
    star(one);
    WAIT(M.failed || LOCKED(S.mail[one - 1].flagged), 20);
    CHECK((!LOCKED(S.mail[one - 1].flagged) && M.failed == 1) || (printf("    a new connection: told %d, the star %d\n", M.failed, LOCKED(S.mail[one - 1].flagged)), false));
    WAIT(settled() && by_subject(id, "After it was set back"), 20);
    all_quiet();
    memset(&imp, 0, sizeof imp);
    make_other(one, "Set back once more");
    LOCKED((snprintf(S.mail[one - 1].mid, sizeof S.mail[one - 1].mid, "setback2@x.ge"), S.takes = true));
    import_push("afterit", false, "");
    WAIT(imp.came + imp.refused, 20);
    CHECK((imp.refused == 1 && strstr(imp.why, "another mail server")) || (printf("    a new connection: %d letters came into \"%s\"\n", imp.came, S.took_into), false));
    LOCKED(S.takes = false);
    WAIT(settled() && by_subject(id, "Set back once more"), 20);
    // The first over the new connection was a question for what is new: that says nothing about the letters, and the order asks as well
    LOCKED(S.event = "A"); // the first word on the stream makes it look at everything, and that is not meant here
    WAIT(!LOCKED(S.event), 5);
    all_quiet();
    M.failed = 0;
    make_other(one, "Set back again");
    LOCKED((snprintf(S.mail[one - 1].mid, sizeof S.mail[one - 1].mid, "setback3@x.ge"), S.mail[one - 1].flagged = false, new_mail("It rings", "rings@x.ge"), S.event = "A", 0));
    WAIT(by_subject(id, "It rings"), 20);
    star(one);
    WAIT(M.failed || LOCKED(S.mail[one - 1].flagged), 20);
    CHECK((!LOCKED(S.mail[one - 1].flagged) && M.failed == 1) || (printf("    after a question: told %d, the star %d\n", M.failed, LOCKED(S.mail[one - 1].flagged)), false));
    WAIT(settled() && by_subject(id, "Set back again"), 20);
    // Where it is the one that it was the order goes, after one question
    all_quiet();
    LOCKED((S.lines++, S.compared = 0, S.mail[one - 1].flagged = false));
    star(one);
    WAIT(LOCKED(S.mail[one - 1].flagged), 20);
    CHECK((LOCKED(S.compared) == 1 && LOCKED(S.mail[one - 1].flagged)) || (printf("    asked %d times\n", LOCKED(S.compared)), false));
    all_quiet();
    LOCKED((S.compared = 0, S.mail[one - 1].flagged = false));
    star(one); // over the same connection
    WAIT(LOCKED(S.mail[one - 1].flagged), 20);
    CHECK((!LOCKED(S.compared) && LOCKED(S.mail[one - 1].flagged)) || (printf("    asked %d times for nothing\n", LOCKED(S.compared)), false));
    // The account of somebody else, at another server where only the calendars are shared: its event of that name is another one
    extern atomic_int jmap_poll;
    const int poll = atomic_exchange(&jmap_poll, 1);
    for (int way = 0; way < 2; way++) { // 1: the server says a uid that is none, which proves nothing
        LOCKED(({ typeof(S.obj[0]) *n = &S.obj[S.n_obj++]; snprintf(n->account, 4, "B"); snprintf(n->kind, 16, "CalendarEvent"); snprintf(n->id, 12, "v900");
                  n->json = xstrdup("{\"@type\":\"Event\",\"uid\":\"u-ours\",\"title\":\"Ours\",\"start\":\"2031-01-01T10:00:00\",\"calendarIds\":{\"home\":true}}"); S.denies = "x"; 0; }));
        engine_sync();
        int shared = 0;
        for (double end = now_s() + 20; now_s() < end;) {
            for (int i = 0; i < account_count(); i++) if (account_at(i)->parent) shared = account_at(i)->id;
            char *is = shared ? engine_object(shared, "CalendarEvent", "v900") : NULL;
            free(is);
            if (is && account_get(shared)->state == ACC_OK) break;
            wait_ms(100);
        }
        M.failed = 0;
        LOCKED(S.down = 1000000); wait_ms(50);
        Op *o = op_new(OP_PUT, shared);
        o->kind = xstrdup("CalendarEvent"); o->json = xstrdup("{\"title\":\"Wrong\"}"); op_id(o, &o->jids, &o->n, shared, "v900");
        engine_push(o);
        wait_ms(50);
        LOCKED(({ typeof(S.obj[0]) *n = &S.obj[S.n_obj - 1]; free(n->json);
                  Buf j_ = {0}; buf_fmt(&j_, "{\"@type\":\"Event\",%s,\"title\":\"Theirs\",\"start\":\"2031-01-01T10:00:00\",\"calendarIds\":{\"home\":true}}", way ? "\"uid\":17" : "\"uid\":\"u-theirs\""); n->json = j_.p; S.b_mail_gone = true; 0; }));
        CHECK(address(way ? "https://new.x.ge/session" : "https://api.x.ge/session") == id);
        LOCKED(S.down = 0);
        IN_TIME(M.failed || !LOCKED(strstr(S.obj[S.n_obj - 1].json, "Theirs")), 20);
        CHECK((shared && M.failed == 1 && LOCKED(strstr(S.obj[S.n_obj - 1].json, "Theirs"))) || (printf("    of a shared account, %s: told %d %s, the event there: %s\n", way ? "a uid that is none" : "another uid", M.failed, M.why, S.obj[S.n_obj - 1].json), false));
        LOCKED((S.denies = NULL, S.b_mail_gone = false));
        for (double end = now_s() + 20; now_s() < end && shared && account_get(shared);) engine_sync(), wait_ms(200);
        pthread_mutex_lock(&S.mu);
        free(S.obj[--S.n_obj].json); S.obj[S.n_obj] = (typeof(S.obj[0])){0};
        pthread_mutex_unlock(&S.mu);
    }
    atomic_store(&jmap_poll, poll);
    engine_sync();
    WAIT(settled(), 30);
}
static void after(i64 secs, int temp, const char *subject) { // a letter for later
    Draft *d = xcalloc(1, sizeof *d);
    d->id = temp; d->account = id; d->plain = true; d->send_at = time(NULL) + secs;
    d->subject = xstrdup(subject); d->text = xstrdup("x");
    vec_push(&d->to, ((Addr){NULL, xstrdup("you@x.ge")}));
    Op *o = op_new(OP_SEND, id);
    o->draft = d; o->temp = temp; o->name = xstrdup("later");
    engine_push(o);
}
// An import is taken back before its letters are fetched, and over another connection: the order says itself which letter it is, or it would be given up and the letter would stay. Where the server has
// another letter under that name nothing is done to it, and it is told; but it does not make another mailbox of it: the name was only read by us
static void back_at_once(const char *jid, const char *err, void *user) {
    (void)err; (void)user;
    LOCKED((S.lines++, S.down = 1000000)); // no look comes between: the order is there when the new connection is looked at
    Op *o = on_mail(OP_BOXES, jid ? jid : "?");
    op_id(o, &o->add, &o->n_add, id, "trash"); op_id(o, &o->remove, &o->n_remove, id, "inbox");
    engine_push(o);
}
static void imported_and_back(void) {
    static const char T[] = "From: a@x.example\r\nMessage-ID: <justin@x.example>\r\nSubject: Just in\r\n\r\nx\r\n";
    LOCKED(new_mail("Stays as it is", "staysasitis@x.ge"));
    engine_sync();
    WAIT(settled() && by_subject(id, "Stays as it is"), 30);
    for (int way = 0; way < 2; way++) {
        all_quiet();
        M.failed = 0;
        char store[17];
        snprintf(store, sizeof store, "%s", engine_store(id));
        pthread_mutex_lock(&S.mu);
        SMail *m = new_mail("Just in", way ? "anotherone@x.example" : "justin@x.example");
        m->made = m->changed = 0, m->ghost = true; // the server has not told of it yet, and lists it nowhere: nothing but the order can say what it is
        const int n = S.import_is = m->id;
        S.takes = true;
        pthread_mutex_unlock(&S.mu);
        engine_import(id, T, sizeof T - 1, "inbox", &(ImportAs){0, 1420070400, "justin@x.example", false}, back_at_once, NULL);
        WAIT(LOCKED(S.down) > 1000, 30);
        wait_ms(100);
        LOCKED(S.down = 0);
        engine_sync();
        WAIT(M.failed || LOCKED(S.mail[n - 1].trash), 30);
        CHECK((LOCKED(S.mail[n - 1].trash) == !way && M.failed == way) || (printf("    taken back before it was fetched, %s: in the trash %d, told %d %s\n", way ? "another letter" : "the same", LOCKED(S.mail[n - 1].trash), M.failed, M.why), false));
        CHECK(str_eq(engine_store(id), store) && by_subject(id, "Stays as it is"));
        LOCKED((S.takes = false, S.import_is = 0));
    }
    WAIT(settled(), 20);
}
// Many of them, in one order, as Undo makes it. Where one is another letter, only that one is left alone
static Op *many_back;
static void many_came(const char *jid, const char *err, void *user) { (void)err; (void)user; op_id(many_back, &many_back->jids, &many_back->n, id, jid ? jid : "?"); }
static void many_and_back(int n, bool other, bool restart) {
    WAIT(settled(), 30);
    all_quiet();
    M.failed = 0;
    pthread_mutex_lock(&S.mu);
    const int first = S.n + 1, odd = other ? n / 2 : -1;
    if (S.n + n >= COUNT(S.mail)) abort(); // there is no room for them here
    for (int i = 0; i < n; i++) {
        char name[40];
        snprintf(name, sizeof name, i == odd ? "elsewhere%d@x.example" : "many%d@x.example", i);
        SMail *m = new_mail("One of many", name);
        m->made = m->changed = 0, m->ghost = true;
    }
    S.import_is = first, S.takes = true;
    pthread_mutex_unlock(&S.mu);
    many_back = op_new(OP_BOXES, id);
    op_id(many_back, &many_back->add, &many_back->n_add, id, "trash"); op_id(many_back, &many_back->remove, &many_back->n_remove, id, "inbox");
    for (int i = 0; i < n; i++) {
        char t[200], name[40];
        snprintf(name, sizeof name, "many%d@x.example", i);
        const int len = snprintf(t, sizeof t, "From: a@x.example\r\nMessage-ID: <%s>\r\nSubject: One of many\r\n\r\nx\r\n", name);
        engine_import(id, t, (size_t)len, "inbox", &(ImportAs){0, 1420070400, name, false}, many_came, NULL);
    }
    WAIT(many_back->n == n, 60);
    LOCKED((S.lines++, S.down = 1000000));
    engine_push(many_back);
    many_back = NULL;
    wait_ms(100);
    if (restart) again();
    LOCKED(S.down = 0);
    engine_sync();
    int there = 0;
    #define THERE LOCKED(({ there = 0; for (int i = 0; i < n; i++) there += S.mail[first - 1 + i].trash; there; }))
    WAIT(THERE == n - other && M.failed == other, 30);
    CHECK((THERE == n - other && M.failed == other && (!other || !LOCKED(S.mail[first - 1 + odd].trash))) || (printf("    %d in one order%s%s: %d in the trash, told %d %s\n", n, other ? ", one is another letter" : "", restart ? ", after a start" : "", there, M.failed, M.why), false));
    #undef THERE
    LOCKED((S.takes = false, S.import_is = 0));
    WAIT(settled(), 20);
}
static void unsend(int temp) { Op *o = op_new(OP_UNSEND, id); o->temp = temp; o->name = xstrdup("later"); engine_push(o); }
static char blob_why[200];
static void blob_came(const void *p, size_t n, const char *err, void *user) { (void)user; snprintf(blob_why, sizeof blob_why, "%.*s", p ? (int)n : 150, p ? (const char *)p : err ? err : "?"); }
// Whatever changes something goes to the mailbox that was looked at, or not at all; and what the server of before still holds is told
static void right_server(void) {
    static const char *const URLS[] = {"https://api.x.ge/session", "https://new.x.ge/session"};
    char mid[40], jid[20];
    int to = 0, turn = 0;
#define ANOTHER(n_, subject_) (make_other(n_, subject_), snprintf(mid, sizeof mid, "right%d@x.ge", ++turn), LOCKED((snprintf(S.mail[(n_) - 1].mid, sizeof S.mail[(n_) - 1].mid, "%s", mid), S.mail[(n_) - 1].flagged = false)))
    WAIT(settled(), 30);
    LOCKED((S.max_calls = 16, S.at = NULL));
    CHECK(address(URLS[0]) == id);
    engine_sync();
    WAIT(settled(), 30);
    const int one = LOCKED(new_mail("Right", "right@x.ge")->id), two = LOCKED(new_mail("Beside it", "besideit@x.ge")->id), took = LOCKED(S.n_took);
    snprintf(jid, sizeof jid, "e%d", one);
    engine_sync();
    WAIT(settled() && by_subject(id, "Right"), 30);
    // An order stands still between the look and the wire, and just then that server goes, and all its connections: 0 a star, 1 a letter that is imported, on a connection of its own
    // 2: the letter itself, which goes up before it is imported: not one word of it reaches the other one
    for (int way = 0; way < 3; way++) {
        static const char *const NOW[] = {"First", "Second", "And a half"};
        const int ups = LOCKED(S.n_blobs);
        all_quiet();
        M.failed = 0;
        memset(&imp, 0, sizeof imp);
        LOCKED((S.stand = true, S.stands = false, S.stand_at = way == 2 ? "Subject: Old" : way ? "\"Email/import\"" : NULL, S.takes = way, S.blind = S.unpinned = S.strays = 0));
        if (way) import_push("stands", false, ""); else star(one);
        WAIT(LOCKED(S.stands), 20);
        ANOTHER(one, NOW[way]);
        LOCKED((S.stand = false, S.stand_at = NULL));
        WAIT(way ? imp.came + imp.refused : M.failed || LOCKED(S.mail[one - 1].flagged), 20);
        CHECK((way ? imp.refused == 1 && LOCKED(S.n_took) == took : M.failed == 1 && !LOCKED(S.mail[one - 1].flagged)) || (printf("    exchanged behind the look, %s: told %d, imported %d into %s\n", way == 2 ? "upload" : way ? "import" : "star", M.failed + imp.refused, LOCKED(S.n_took) - took, S.took_into), false));
        WAIT(settled() && by_subject(id, NOW[way]), 20);
        CHECK(LOCKED(S.n_blobs) - ups == (way == 1) || (printf("    exchanged before a file goes up: %d went to the other one\n", LOCKED(S.n_blobs) - ups), false));
        CHECK((LOCKED(S.strays) >= 1 && !LOCKED(S.blind) && !LOCKED(S.unpinned)) || (printf("    %d were kept back, %d went without a look, %d to whoever is there\n", LOCKED(S.strays), LOCKED(S.blind), LOCKED(S.unpinned)), false));
        LOCKED(S.takes = false);
    }
    // Where it is still the one that it was, both go at once over the new connection
    LOCKED((S.takes = true, S.blind = S.unpinned = 0, S.lines++));
    memset(&imp, 0, sizeof imp);
    star(one); import_push("goes", false, "");
    WAIT(LOCKED(S.mail[one - 1].flagged) && imp.came == 1, 20);
    CHECK((!LOCKED(S.blind) && !LOCKED(S.unpinned) && !M.failed) || (printf("    %d without a look, %d to whoever is there\n", LOCKED(S.blind), LOCKED(S.unpinned)), false));
    LOCKED((S.takes = false, S.mail[one - 1].flagged = false));
    engine_sync();
    WAIT(settled(), 20);
    // What that costs: all that is to be changed and the 64 newest, in as many questions as the server wants them. Here 20 at once: 40 and 64 are six, and none for what follows
    const int gets = LOCKED(S.max_get);
    LOCKED(S.max_get = 20);
    int first = 0;
    for (int i = 0; i < 100; i++) { char s[20], m[20]; snprintf(s, sizeof s, "Costs %d", i); snprintf(m, sizeof m, "costs%d", i); const int n = LOCKED(new_mail(s, m)->id); if (!i) first = n; }
    again();
    WAIT(settled() && by_subject(id, "Costs 0") && by_subject(id, "Costs 99"), 30);
    all_quiet();
    for (int i = 0; i < 2; i++) {
        LOCKED((S.compared = 0, S.lines += !i));
        Op *all = op_new(OP_KEYWORDS, id);
        for (int k = 0; k < 40; k++) { char j[20]; snprintf(j, sizeof j, "e%d", first + k); op_id(all, &all->jids, &all->n, id, j); }
        op_word(all, &all->add, &all->n_add, i ? "$seen" : "$flagged");
        engine_push(all);
        WAIT(i ? LOCKED(S.mail[first + 38].seen) : LOCKED(S.mail[first + 38].flagged), 20);
        CHECK(LOCKED(S.compared) == (i ? 0 : 6) || (printf("    asked in %d pieces\n", LOCKED(S.compared)), false));
        all_quiet();
    }
    LOCKED(S.max_get = gets);
    again();
    WAIT(settled(), 20);
    // An order that was made before, and is given only now, as a deletion that could still be undone
    M.failed = 0;
    Op *o = on_mail(OP_KEYWORDS, jid);
    op_word(o, &o->add, &o->n_add, "$flagged");
    ANOTHER(one, "Third");
    engine_sync();
    WAIT(settled() && by_subject(id, "Third"), 20);
    engine_push(o);
    WAIT(M.failed || LOCKED(S.mail[one - 1].flagged), 20);
    CHECK((M.failed == 1 && !LOCKED(S.mail[one - 1].flagged)) || (printf("    given late: told %d, the star %d\n", M.failed, LOCKED(S.mail[one - 1].flagged)), false));
    // The file of a letter that is open since then: that name is the file of somebody else now
    LOCKED((S.files_go = true, S.slow_down = 1, S.mail[two - 1].filed = true));
    again();
    WAIT(settled(), 20);
    char was[20];
    snprintf(was, sizeof was, "f%d", two);
    Draft d = {.account = id};
    vec_push(&d.files, ((OutFile){.name = xstrdup("a.txt"), .type = xstrdup("text/plain"), .size = 5, .blob = xstrdup(was)}));
    snprintf(d.files.v[0].store, sizeof d.files.v[0].store, "%s", engine_store(id));
    ANOTHER(one, "Fourth"); ANOTHER(two, "Theirs with a file");
    engine_sync();
    WAIT(settled() && by_subject(id, "Fourth"), 20);
    *blob_why = 0;
    engine_blob(id, by_subject(id, "Theirs with a file")->jid, was, "a.txt", "text/plain", blob_came, NULL); // that of the new one is opened, and kept here
    WAIT(*blob_why, 20);
    CHECK(str_eq(blob_why, "paper") || (printf("    their own file: %s\n", blob_why), false));
    *blob_why = 0;
    engine_file_blob(id, NULL, &d, 0, blob_came, NULL);
    WAIT(*blob_why, 20);
    CHECK(strstr(blob_why, "another mail server") || (printf("    a file of the old server: %s\n", blob_why), false));
    // and it does not go out with the letter either
    M.sent_ok = M.sent_bad = 0; *M.why = 0;
    Draft *out = xcalloc(1, sizeof *out);
    vec_push(&out->files, ((OutFile){.name = xstrdup("a.txt"), .type = xstrdup("text/plain"), .size = 5, .progress = 1, .blob = xstrdup(was)}));
    memcpy(out->files.v[0].store, d.files.v[0].store, sizeof d.files.v[0].store);
    out->account = id; out->id = 9601; out->plain = true; out->subject = xstrdup("With a file of theirs"); out->text = xstrdup("x");
    vec_push(&out->to, ((Addr){NULL, xstrdup("you@x.ge")}));
    o = op_new(OP_SEND, id);
    o->draft = out; o->temp = 9601;
    engine_push(o);
    WAIT(M.sent_ok + M.sent_bad, 20);
    CHECK((M.sent_bad == 1 && strstr(M.why, "no longer there") && !given("you@x.ge With a file of theirs;")) || (printf("    sent %d, back %d %s\n", M.sent_ok, M.sent_bad, M.why), false));
    draft_free(&d);
    // The server is another one just when the file is fetched: what comes is theirs, and may not lie here as that of the old one, to go out with a letter later
    LOCKED((S.swap_down = one, S.slow_down = 0, S.mail[one - 1].filed = true));
    snprintf(was, sizeof was, "f%d", one); // one that has not been fetched yet
    char mark[17];
    snprintf(mark, sizeof mark, "%s", engine_store(id));
    *blob_why = 0;
    engine_blob(id, by_subject(id, "Fourth")->jid, was, "b.txt", "text/plain", blob_came, NULL);
    WAIT(*blob_why, 20);
    M.sent_ok = M.sent_bad = 0; *M.why = 0;
    out = xcalloc(1, sizeof *out);
    vec_push(&out->files, ((OutFile){.name = xstrdup("b.txt"), .type = xstrdup("text/plain"), .size = 5, .progress = 1, .blob = xstrdup(was)}));
    memcpy(out->files.v[0].store, mark, sizeof mark);
    out->account = id; out->id = 9602; out->plain = true; out->subject = xstrdup("With what came instead"); out->text = xstrdup("x");
    vec_push(&out->to, ((Addr){NULL, xstrdup("you@x.ge")}));
    o = op_new(OP_SEND, id);
    o->draft = out; o->temp = 9602;
    engine_push(o);
    WAIT(M.sent_ok + M.sent_bad, 20);
    CHECK((!LOCKED(S.swap_down) && M.sent_bad == 1 && !given("you@x.ge With what came instead;")) || (printf("    fetched from another server: sent %d, back %d %s\n", M.sent_ok, M.sent_bad, M.why), false));
    LOCKED((S.files_go = false, S.slow_down = 0));
    again();
    WAIT(settled(), 20);
    // The server says to every question for the letters that it has a trouble, in whatever words: nobody knows, and nothing is done, however long that lasts. Then it answers again
    M.failed = 0;
    LOCKED((S.mute = true, S.lines++));
    star(one);
    for (double end = now_s() + 6; now_s() < end;) engine_sync(), wait_ms(50);
    CHECK((!LOCKED(S.mail[one - 1].flagged) && !M.failed) || (printf("    it never said whether they are the same: the star %d, told %d\n", LOCKED(S.mail[one - 1].flagged), M.failed), false));
    LOCKED(S.mute = false);
    CHECK((IN_TIME(LOCKED(S.mail[one - 1].flagged), 20) && !M.failed) || (printf("    it answers again: told %d %s\n", M.failed, M.why), false));
    // The same of the mailbox that an order names: it is in trouble, and has not said that anything was changed. So the order waits, and is done when it is well again
    M.failed = 0;
    LOCKED((S.box_trouble = true, S.lines++));
    {
        char moved_[20];
        snprintf(moved_, sizeof moved_, "e%d", one);
        Op *into = on_mail(OP_BOXES, moved_);
        op_id(into, &into->add, &into->n_add, id, "b"), op_id(into, &into->remove, &into->n_remove, id, "inbox");
        engine_push(into);
    }
    for (double end = now_s() + 6; now_s() < end;) engine_sync(), wait_ms(50);
    CHECK((engine_pending() == 1 && !M.failed) || (printf("    the mailbox of an order: %d wait, told %d %s\n", engine_pending(), M.failed, M.refused), false));
    LOCKED(S.box_trouble = false);
    CHECK((IN_TIME(LOCKED(S.mail[one - 1].in_b), 20) && !M.failed) || (printf("    it is well again: moved %d, told %d\n", LOCKED(S.mail[one - 1].in_b), M.failed), false));
    WAIT(settled(), 20);
    // It gives back what it is asked for, and does not say what it is: that proves nothing
    LOCKED((S.mail[one - 1].flagged = false, S.bare = true, S.lines++));
    star(one);
    for (double end = now_s() + 6; now_s() < end;) engine_sync(), wait_ms(50);
    CHECK((!LOCKED(S.mail[one - 1].flagged) && !M.failed) || (printf("    it gives only their names: the star %d, told %d\n", LOCKED(S.mail[one - 1].flagged), M.failed), false));
    LOCKED(S.bare = false);
    CHECK(IN_TIME(LOCKED(S.mail[one - 1].flagged), 20) && !M.failed);
    M.failed = 0;
    // Only of the letter that is to be changed it never says it: that is said, and not done, also when it is wanted once more
    LOCKED((S.mail[one - 1].flagged = false, S.no_look_at = one, S.lines++));
    engine_sync();
    for (int i = 1; i <= 2; i++) {
        star(one);
        CHECK((IN_TIME(M.failed == i, 20) && !LOCKED(S.mail[one - 1].flagged) && strstr(M.why, "still the same")) || (printf("    nobody says it of this one: told %d %s, the star %d\n", M.failed, M.why, LOCKED(S.mail[one - 1].flagged)), false));
    }
    LOCKED(S.no_look_at = 0);
    M.failed = 0;
    star(one);
    CHECK((IN_TIME(LOCKED(S.mail[one - 1].flagged), 20) && !M.failed) || (printf("    it can be read again: told %d %s\n", M.failed, M.why), false));
    // A letter for later lies with the old server when the address goes to another one, and goes out there. 0: that is said at the change, and meanwhile it cannot be taken back; 1: it had just been
    // taken back, and the old one never heard of it; 2: it is on the wire when the address changes;
    // 3: the new one has none of the letters that are known, and refuses the question for those that wait to be sent
    for (int way = 0; way < 4; way++) {
        LOCKED((S.later = true, S.held = 0, S.held_off = false));
        again();
        WAIT(settled(), 20);
        M.failed = M.sent_ok = M.sent_bad = in_doubt = 0; *M.why = 0;
        const int temp = 9610 + way;
        if (way == 2) LOCKED((S.stand = true, S.stands = false, S.stand_at = "\"envelope\""));
        char called[20];
        snprintf(called, sizeof called, "Lies there %d", way);
        after(7200, temp, called);
        if (way == 2) WAIT(LOCKED(S.stands), 20); else WAIT(LOCKED(S.held) && settled() && !engine_on_the_way(id, temp), 30); // the answer has come here, too
        if (way == 1) {
            LOCKED((S.stand = true, S.stands = false, S.stand_at = "\"canceled\""));
            CHECK(engine_take_back(id, temp) == TAKEN);
            unsend(temp);
            WAIT(LOCKED(S.stands), 20);
        }
        LOCKED(S.down = 1000000);
        if (way < 3) { ANOTHER(one, way ? "Sixth" : "Fifth"); ANOTHER(two, way ? "Sixth beside" : "Fifth beside"); } else LOCKED((S.no_subs = 1, S.lines++, 0)), only_these(NULL, 0);
        CHECK(address(URLS[to ^= 1]) == id);
        const TakenBack now = way == 1 ? TAKEN : engine_take_back(id, temp);
        CHECK((way == 1 || now == (way == 2 ? TAKEN_TOO_LATE : TAKEN_NO_LINE)) || (printf("    way %d: taken back says %d\n", way, now), false));
        LOCKED((S.stand = false, S.stand_at = NULL, S.held = 0, S.down = 0));
        engine_sync();
        WAIT(settled() && (way == 2 || M.failed + M.sent_bad), 30);
        wait_ms(300);
        CHECK((way == 2 ? M.sent_ok + M.sent_bad <= 1 : (way == 1 ? M.failed == 1 && !M.sent_ok : M.sent_bad == 1 && in_doubt == 1 && !M.failed) && strstr(M.why, "had before") && engine_take_back(id, temp) == TAKEN && !LOCKED(S.held_off)) ||
              (printf("    way %d: told %d, sent %d, back %d, in doubt %d: %s\n", way, M.failed, M.sent_ok, M.sent_bad, in_doubt, M.why), false));
        LOCKED((S.later = false, S.held = 0));
        pthread_mutex_lock(&S.mu);
        for (int i = 0; i < S.submissions; i++) S.sub_gone[i] = true;
        for (int i = 0; i < S.n; i++) if (str_eq(S.mail[i].subject, called)) S.mail[i].dead = true; // 2: it went on to the new one, and waits there
        pthread_mutex_unlock(&S.mu);
        again();
        WAIT(settled(), 20);
    }
#undef ANOTHER
    // One lies with the server, and the program is started without a line: it cannot be taken back, and that is said at once. With a line it can
    LOCKED((S.later = true, S.held = 0, S.held_off = false));
    again();
    WAIT(settled(), 20);
    after(7200, 9620, "Over a start");
    WAIT(LOCKED(S.held) && settled() && !engine_on_the_way(id, 9620), 30);
    engine_stop(); model_clear(); loop_step(0);
    LOCKED(S.down = 1000000);
    engine_start();
    WAIT(ALL_READ, 10); // before that there is no outbox in which it could be pressed
    TakenBack first_ = engine_take_back(id, 9620), then_;
    wait_ms(1500);
    then_ = engine_take_back(id, 9620);
    CHECK((first_ == TAKEN_NO_LINE && then_ == TAKEN_NO_LINE) || (printf("    after a start without a line: taken back says %d, then %d\n", first_, then_), false));
    LOCKED(S.down = 0);
    engine_sync();
    WAIT(settled() && !engine_on_the_way(id, 9620), 20);
    M.failed = 0;
    CHECK(engine_take_back(id, 9620) == TAKEN);
    unsend(9620);
    WAIT(LOCKED(S.held_off), 20);
    CHECK(LOCKED(S.held_off) && !M.failed);
    LOCKED((S.later = false, S.held = 0, S.at = NULL));
    again();
    WAIT(settled(), 20);
    // The program ends while the worker asks over the connection of another thread: that one waits until it has it back
    LOCKED((new_mail("At the end", "attheend@x.ge"), 0));
    engine_sync();
    WAIT(settled() && by_subject(id, "At the end"), 20);
    all_quiet();
    memset(&imp, 0, sizeof imp);
    LOCKED((S.takes = true, S.lines++, S.stand = true, S.stands = false, S.stand_at = "\"size\",\"receivedAt\"]"));
    import_push("atend", false, "");
    WAIT(LOCKED(S.stands), 20);
    extern double jmap_end_wait;
    const int used = atomic_load(&ended_.used);
    const double waits_ = jmap_end_wait;
    jmap_end_wait = 1;
    engine_stop();
    wait_ms(1500);
    LOCKED((S.stand = false, S.stand_at = NULL, S.takes = false));
    jmap_end_wait = waits_;
    model_clear(); loop_step(0);
    engine_start(); engine_sync();
    CHECK(atomic_load(&ended_.used) == used || (printf("    a connection was used after its end\n"), false));
    WAIT(settled(), 30);
}
// What the server cannot do just now with a letter that is no draft any more, and what it never says
static int post_later(int temp, const char *subject) { // the letter there
    LOCKED((S.later = true, S.held = 0, S.held_off = false));
    again();
    WAIT(settled(), 20);
    Draft *d = xcalloc(1, sizeof *d);
    d->id = temp; d->account = id; d->plain = true; d->send_at = time(NULL) + 7200;
    d->subject = xstrdup(subject); d->text = xstrdup("x");
    vec_push(&d->to, ((Addr){NULL, xstrdup("you@x.ge")}));
    Op *o = op_new(OP_SEND, id);
    o->draft = d; o->temp = temp; o->name = xstrdup("later");
    engine_push(o);
    WAIT(held_noted() && settled(), 20);
    return LOCKED(letter_there(subject)->id);
}
static void its_time(int temp, bool unclear) { // it has come, and the letter cannot be put into Sent just then; or that was not done, and what is said to it is no answer
    const int n = post_later(temp, "Gone at its time");
    char note[60], is[200], path[1200];
    snprintf(note, sizeof note, "op-held/%d/e%d", id, n);
    snprintf(is, sizeof is, "{\"id\":\"s%d\",\"temp\":%d,\"at\":%lld,\"mid\":\"%s\"}", LOCKED(S.held) - 1, temp, (long long)time(NULL), LOCKED(&S.mail[n - 1])->mid);
    engine_save_blob(note, is);
    CHECK(mail_to_disk());
    engine_stop(); model_clear(); loop_step(0);
    snprintf(path, sizeof path, "%s/mail-%d.log", dir_data(), id);
    CHECK(!unlink(path));
    M.sent_ok = 0;
    LOCKED((S.held = 0, S.no_moving = !unclear, S.unclear = unclear ? "Email/set" : NULL, S.unclear_of = "$draft\":null"));
    engine_start(); engine_sync();
    WAIT(engine_on_the_way(id, temp), 10); // whoever asks for the outbox hears that it is not lost (910)
    CHECK((IN_TIME(M.sent_ok && LOCKED(S.mail[n - 1].in_sent), 30)) || (printf("    its time has come: told %d, in Sent %d\n", M.sent_ok, LOCKED(S.mail[n - 1].in_sent)), false));
    CHECK(!LOCKED(S.unclear));
    LOCKED((S.no_moving = 0, S.unclear = NULL));
    WAIT(settled(), 20);
}
// The letter has gone out, and a gateway in between says 502, 503, 504 or 408: that proves nothing. The server is asked first, and nobody gets it twice. Only a refusal in the words of JMAP says
// that nothing was done, and then it goes
static void behind_a_gateway(void) {
    static const int SAYS[] = {503, 502, 504, 408, -503};
    WAIT(settled(), 20);
    for (int k = 0; k < COUNT(SAYS); k++) {
        char subject[40], what[60];
        snprintf(subject, sizeof subject, "Through a gateway %d", k); snprintf(what, sizeof what, "you@x.ge %s;", subject);
        M.sent_ok = M.sent_bad = in_doubt = 0; *M.why = 0;
        LOCKED(X.gate = SAYS[k]);
        post(9610 + k, subject, "you@x.ge", NULL, false);
        WAIT(M.sent_ok + M.sent_bad, 40);
        wait_ms(500);
        CHECK((given(what) == 1 && M.sent_ok == 1 && !M.sent_bad && !LOCKED(X.gate)) || (printf("    a gateway says %d: it went %d times, ok %d, back %d %s\n", SAYS[k], given(what), M.sent_ok, M.sent_bad, M.why), false));
    }
    WAIT(settled(), 30);
}
// The part of the server that sends is down and stays down, and all else goes on: after some time it is said that nobody can tell, and the letter does not wait for ever
static void never_says(void) {
    extern atomic_int jmap_trouble, jmap_pause;
    WAIT(settled(), 20);
    const int was = atomic_exchange(&jmap_trouble, 4), pause = atomic_exchange(&jmap_pause, 1);
    M.sent_ok = M.sent_bad = in_doubt = 0; *M.why = 0;
    LOCKED((S.lose_answer = true, S.subs_fail = false));
    post(9620, "Nobody ever says", "you@x.ge", NULL, false);
    WAIT(!LOCKED(S.lose_answer), 10);
    LOCKED(S.subs_fail = true);
    WAIT(given("you@x.ge Nobody ever says;") == 1, 10);
    CHECK((IN_TIME(M.sent_ok + M.sent_bad, 40) && !M.sent_ok && in_doubt == 1 && str_eq(M.why, DOUBT_)) || (printf("    nobody ever says: ok %d, bad %d, in doubt %d: %s\n", M.sent_ok, M.sent_bad, in_doubt, M.why), false));
    LOCKED(S.subs_fail = false);
    WAIT(settled(), 30);
    CHECK(given("you@x.ge Nobody ever says;") == 1);
    atomic_store(&jmap_trouble, was); atomic_store(&jmap_pause, pause);
}
// A letter for later, and when its time has come the server knows nothing any more of the order. Another program may have called it off, so that alone does not say that it went: where the letter
// lies does. Called a draft again: it did not go. In Sent: it did. Put among the drafts by whoever, and no draft; put there by ourselves, before the end of the program; still among those that wait, or the server has only errors for that: nobody can tell, and that is said
static void order_forgotten(void) {
    extern atomic_int jmap_trouble;
    enum { DRAFT_, SENT_, WAITS_, FAILS_, MOVED_, KILLED_, NAMELESS_, FULL_, ENDS_ }; // the first: somebody has called it a draft, and nobody knows whether before it went or after. The last two: nobody knows the name of the letter; the disk does not take down that it is in doubt. It may not stay among those that wait, for there it is said that it will not go
    WAIT(settled(), 20);
    const int calls = LOCKED(S.max_calls), was = atomic_load(&jmap_trouble);
    LOCKED(S.max_calls = 16);
    for (int way = 0; way < ENDS_; way++) {
        const int temp = 9630 + way;
        char subject[40], note[60], is[200], path[1200];
        snprintf(subject, sizeof subject, "An order forgotten %d", way);
        const int n = post_later(temp, subject);
        snprintf(note, sizeof note, "op-held/%d/e%d", id, n);
        snprintf(is, sizeof is, "{\"id\":\"s%d\",\"temp\":%d,\"at\":%lld,\"mid\":\"%s\"}", LOCKED(S.held) - 1, temp, (long long)time(NULL), LOCKED(&S.mail[n - 1])->mid);
        if (way == NAMELESS_) snprintf(strstr(is, ",\"mid\""), 2, "}");
        engine_save_blob(note, is);
        CHECK(mail_to_disk());
        engine_stop(); model_clear(); loop_step(0);
        snprintf(path, sizeof path, "%s/mail-%d.log", dir_data(), id);
        CHECK(!unlink(path));
        M.sent_ok = M.sent_bad = in_doubt = 0; *M.why = 0;
        LOCKED(X.full_at_look = way == FULL_);
        LOCKED((S.sub_gone[S.held - 1] = way != FAILS_, S.subs_fail = way == FAILS_, S.mail[n - 1].draft = way == DRAFT_, S.mail[n - 1].changed = ++S.state, X.lies_in = way == SENT_ ? NULL : way == MOVED_ ? "drafts" : "later", X.cut_at_move = way == KILLED_));
        if (way == FAILS_) atomic_store(&jmap_trouble, 5);
        engine_start(); engine_sync();
        if (way == KILLED_) {
            WAIT(!LOCKED(X.cut_at_move), 60);
            wait_ms(300);
            engine_stop(); model_clear(); loop_step(0);
            writes_are(-1);
            M.sent_ok = M.sent_bad = in_doubt = 0; *M.why = 0;
            CHECK(LOCKED(S.mail[n - 1].draft));
            engine_start(); engine_sync();
        }
        if (way == FULL_) { WAIT(!LOCKED(X.full_at_look), 30); wait_ms(1500); atomic_store(&no_space, false); }
        WAIT(M.sent_ok + M.sent_bad, 60);
        if (way != SENT_) WAIT(LOCKED(S.mail[n - 1].draft), 15); // it lies among the drafts, and nowhere else
        wait_ms(300);
        CHECK(((way == SENT_ ? M.sent_ok == 1 && !M.sent_bad && !in_doubt : !M.sent_ok && M.sent_bad == 1 && in_doubt == 1) && M.last_sent == temp && (way == SENT_ || strstr(M.why, "no longer says what became"))) ||
              (printf("    the order is forgotten, way %d: ok %d, back %d, in doubt %d: %s\n", way, M.sent_ok, M.sent_bad, in_doubt, M.why), false));
        CHECK(LOCKED(S.mail[n - 1].in_sent == (way == SENT_) && !S.mail[n - 1].dead));
        char *left = engine_load_blob(note);
        CHECK(!left);
        free(left);
        atomic_store(&jmap_trouble, was);
        LOCKED((S.subs_fail = false, X.lies_in = NULL, S.sub_gone[S.held - 1] = true, S.held = 0));
        WAIT(settled(), 30);
    }
    AGAIN_WITH(S.later = false, S.max_calls = calls);
    WAIT(settled(), 20);
}
// The mail is in one account, and letters are sent from another, which has letters of its own under the same names: nothing is handed in there, and it is said. Where the account with the mail
// can send as well, it goes from there
static void two_accounts(void) {
    WAIT(settled(), 20);
    for (int way = 1; way < 3; way++) {
        AGAIN_WITH(X.apart = way);
        WAIT(settled(), 30);
        char subject[40], what[60];
        snprintf(subject, sizeof subject, "From two accounts %d", way); snprintf(what, sizeof what, "you@x.ge %s;", subject);
        M.sent_ok = M.sent_bad = in_doubt = 0; *M.why = 0;
        post(9640 + way, subject, "you@x.ge", NULL, false);
        WAIT(M.sent_ok + M.sent_bad, 40);
        CHECK((given(what) == (way == 2) && M.sent_ok == (way == 2) && !in_doubt && (way == 2 || strstr(M.why, "another account"))) || (printf("    sent from another account, way %d: it went %d times, ok %d, back %d %s\n", way, given(what), M.sent_ok, M.sent_bad, M.why), false));
    }
    AGAIN_WITH(X.apart = 0);
    WAIT(settled(), 30);
}
// A draft as it was written here last is shown with a length and a time of our own guess. It is deleted without a line, the program ends, and our store has lost what the server has of it: the
// order knows it by its mark. By the guess it would be another letter, the server another mailbox, and all that waits would be dropped
static void draft_by_its_mark(void) {
    static const char *const MARK_ = "0a1b2c3d4e5f60718293a4b5";
    WAIT(settled(), 30);
    Draft *v = xcalloc(1, sizeof *v);
    v->id = 9651; v->account = id; v->plain = true; v->mark = xstrdup(MARK_); v->subject = xstrdup("Known by its mark"); v->text = xstrdup("x");
    Op *o = op_new(OP_DRAFT, id);
    o->draft = v; o->temp = o->draft_id = 9651;
    engine_push(o);
    WAIT(settled() && LOCKED(on_server("Known by its mark")) == 1 && by_subject(id, "Known by its mark"), 20);
    const int n = LOCKED(letter_there("Known by its mark")->id);
    CHECK(LOCKED(str_starts(S.mail[n - 1].mid, MARK_)));
    Email *e = (Email *)by_subject(id, "Known by its mark"); // as draft_to_email leaves it
    e->size = 453, e->date = e->sent = time(NULL) - 1;
    free(e->message_id), e->message_id = NULL;
    free(e->written), e->written = xstrdup(MARK_);
    M.failed = 0; *M.refused = 0;
    LOCKED(S.down = 1000000);
    wait_ms(50);
    char jid[20], path[1200];
    snprintf(jid, sizeof jid, "e%d", n);
    engine_push(on_mail(OP_DESTROY, jid));
    wait_ms(50);
    snprintf(path, sizeof path, "op-known/%d", id);
    engine_save_blob(path, NULL); // what stands beside the orders: on a full disk it was not written for this one
    CHECK(mail_to_disk());
    engine_stop(); model_clear(); loop_step(0);
    char *beside = engine_load_blob(path);
    CHECK(!beside); // else it was no test
    free(beside);
    snprintf(path, sizeof path, "%s/mail-%d.log", dir_data(), id);
    CHECK(!unlink(path));
    LOCKED(S.down = 0);
    engine_start(); engine_sync();
    WAIT(settled(), 60);
    wait_ms(300);
    CHECK((!M.failed && LOCKED(S.mail[n - 1].dead)) || (printf("    a draft known by its mark: told %d %s, %s\n", M.failed, M.refused, LOCKED(S.mail[n - 1].dead) ? "deleted" : "still there"), false));
}
static void left_behind(void) {
    WAIT(settled(), 20);
    const int calls = LOCKED(S.max_calls);
    LOCKED(S.max_calls = 16);
    for (int way = 0; way < 3; way++) { // called off, and it cannot be deleted just then: said of the letter, said of the whole order, the line breaks. It does not stay among the scheduled ones as if it would go
        const int temp = 9000 + way;
        char subject[30];
        snprintf(subject, sizeof subject, "Called off %d", way);
        const int n = post_later(temp, subject);
        WAIT(engine_take_back(id, temp) == TAKEN, 5);
        Op *o = op_new(OP_UNSEND, id);
        o->temp = temp; o->name = xstrdup("later");
        M.failed = 0;
        LOCKED((S.no_deleting = way < 2 ? 1 : 0, S.deny_whole = way == 1, S.lose_gone = way == 2));
        engine_push(o);
        CHECK((IN_TIME(LOCKED(S.mail[n - 1].dead), 20) && LOCKED(S.held_off) && !M.failed) || (printf("    called off, %d: %s\n", way, LOCKED(S.held_off) ? "it still lies there" : "it still goes"), false));
        WAIT(settled(), 20);
        LOCKED((S.no_deleting = 0, S.deny_whole = S.lose_gone = false));
    }
    // It went to nobody, and what the server has made of it cannot be deleted just then. It does not stay in Sent
    M.sent_bad = 0;
    LOCKED(S.no_deleting = 1);
    post(9010, "To nobody at all", "nobody@x.ge", NULL, false);
    WAIT(M.sent_bad, 20);
    CHECK(IN_TIME(LOCKED(letter_there("To nobody at all") == NULL || letter_there("To nobody at all")->dead), 20) || (printf("    to nobody: it lies in Sent\n"), false));
    LOCKED(S.no_deleting = 0);
    its_time(9020, false);
    // What became of a letter is not said just then: that is no "it has arrived"
    M.sent_ok = M.sent_bad = 0;
    extern atomic_int jmap_busy, jmap_pause;
    const int pause = atomic_exchange(&jmap_pause, 1);
    for (int k = 0; k < 2; k++) { // once, or for longer than five questions
        jmap_busy = k ? 900 : 0;
        M.sent_bad = M.sent_ok = 0;
        LOCKED(S.no_status = k ? 9 : 1);
        post(9030 + 5 * k, "Nobody says", "nobody@x.ge", NULL, false);
        CHECK((IN_TIME(M.sent_bad || M.sent_ok, 40) && M.sent_bad && !M.sent_ok) || (printf("    not said: sent %d, back %d\n", M.sent_ok, M.sent_bad), false));
    }
    jmap_busy = 0;
    jmap_pause = pause;
    LOCKED((S.no_status = 0, S.later = false, S.held = 0));
    // One letter is broken there, and where it lies the server never says. What is done to it is given up, and said, and all else goes on
    const int one = LOCKED(new_mail("Broken there", "broken@x.ge")->id), two = LOCKED(new_mail("A good one", "good@x.ge")->id);
    const int three = LOCKED(new_mail("Beside the broken one", "beside@x.ge")->id), four = LOCKED(new_mail("Another beside it", "beside2@x.ge")->id);
    engine_sync();
    WAIT(settled() && by_subject(id, "Broken there") && by_subject(id, "A good one") && by_subject(id, "Another beside it"), 20);
    M.failed = 0;
    LOCKED(S.no_place = one);
    char jid[3][20];
    snprintf(jid[0], 20, "e%d", three), snprintf(jid[1], 20, "e%d", one), snprintf(jid[2], 20, "e%d", four);
    Op *o = op_new(OP_DESTROY, id);
    for (int i = 0; i < 3; i++) op_id(o, &o->jids, &o->n, id, jid[i]);
    op_word(o, &o->remove, &o->n_remove, "inbox");
    o->whose++;
    engine_push(o);
    star(two);
    CHECK((IN_TIME(M.failed && LOCKED(S.mail[two - 1].flagged), 90) && M.failed == 1 && LOCKED(S.mail[three - 1].dead && S.mail[four - 1].dead && !S.mail[one - 1].dead)) || (printf("    never said: told %d, the other one %s, beside it %d and %d gone\n", M.failed, LOCKED(S.mail[two - 1].flagged) ? "done" : "not done", LOCKED(S.mail[three - 1].dead), LOCKED(S.mail[four - 1].dead)), false));
    // It says so of every letter, for as long as it is in trouble: then nothing is given up
    M.failed = 0;
    LOCKED(S.no_place = -1);
    o = op_new(OP_DESTROY, id);
    snprintf(jid[0], 20, "e%d", two);
    op_id(o, &o->jids, &o->n, id, jid[0]);
    op_word(o, &o->remove, &o->n_remove, "inbox");
    o->whose++;
    engine_push(o);
    wait_ms(45000);
    CHECK(!M.failed && LOCKED(!S.mail[two - 1].dead));
    LOCKED(S.no_place = 0);
    CHECK(IN_TIME(LOCKED(S.mail[two - 1].dead), 60));
    pthread_mutex_lock(&S.mu);
    for (int i = 0; i < S.submissions; i++) S.sub_gone[i] = true;
    pthread_mutex_unlock(&S.mu);
    AGAIN_WITH(S.no_place = 0, S.max_calls = calls);
    WAIT(settled(), 30);
}
// The report about the way of a letter, by chance (a_report). Nobody gets it twice, nobody gets it who was not meant, and everybody else has it or is named
static void reports(void) {
    extern atomic_int jmap_pause;
    enum { MANY = 240, ONCE = 40 };
    WAIT(settled(), 20);
    const int pause = atomic_exchange(&jmap_pause, 1), first = next_temp + 1;
    const u32 by = getenv("REPORTS") ? (u32)strtoul(getenv("REPORTS"), NULL, 10) : 20270101; // the same ones every time; others by hand
    memset(&Rep, 0, sizeof Rep);
    memset(&every, 0, sizeof every);
    LOCKED((Rep.r = by, Rep.on = true));
    every.from = first, every.n = MANY, next_temp += MANY;
    for (int at = 0; at < MANY; at += ONCE) {
        for (int k = at; k < at + ONCE; k++) {
            Draft *d = xcalloc(1, sizeof *d);
            char subject[30];
            snprintf(subject, sizeof subject, "Report %d", k);
            d->id = first + k, d->account = id, d->plain = true, d->subject = xstrdup(subject), d->text = xstrdup("x");
            pthread_mutex_lock(&S.mu);
            for (int j = 0, n = 1 + chance_(8); j < n; j++) {
                char who[60];
                snprintf(who, sizeof who, (const char *const[]){"p%d@x.ge", "P%d@X.Ge", "p%d@ნინო.ge", "p%d.Long@Sub.x.ge"}[chance_(4)], j);
                Addrs *const in = j ? chance_(3) ? chance_(2) ? &d->cc : &d->bcc : &d->to : &d->to;
                vec_push(in, ((Addr){NULL, xstrdup(who)}));
                if (!chance_(6)) vec_push(&d->cc, ((Addr){NULL, xstrdup(who)})); // named twice
                Rep.of[k].meant |= 1 << j;
            }
            pthread_mutex_unlock(&S.mu);
            Op *o = op_new(OP_SEND, id);
            o->draft = d, o->temp = d->id;
            engine_push(o);
        }
        for (double end = now_s() + 120; now_s() < end;) { int n = 0; for (int k = at; k < at + ONCE; k++) n += every.of[k].times > 0; if (n == ONCE) break; loop_step(.02); }
        WAIT(settled(), 60);
    }
    int twice = 0, silent = 0, untrue = 0, back = 0, more = 0;
    for (int k = 0; k < MANY; k++) {
        const typeof(every.of[0]) *e = &every.of[k];
        const bool went = e->how == SENT_YES || e->went; // the second: it went, and why says who has not got it
        int got = 0;
        bool unsaid = false;
        for (int j = 0; j < 10; j++) {
            if (!(Rep.of[k].meant >> j & 1)) continue;
            char a[10], b[10];
            snprintf(a, sizeof a, "p%d@", j), snprintf(b, sizeof b, "p%d.long@", j);
            got += Rep.of[k].got[j];
            twice += Rep.of[k].got[j] > 1;
            unsaid |= !Rep.of[k].got[j] && !str_ifind(e->why, a) && !str_ifind(e->why, b);
        }
        silent += unsaid, back += !went, untrue += !went && got, more += Rep.of[k].tries > 1;
        if (unsaid || (!went && got) || e->times != 1) printf("    letter %d: said %d times, as %d: %s\n      %s\n", k, e->times, e->how, e->why, Rep.of[k].right);
        CHECK(e->times == 1);
    }
    printf("  reports by chance, REPORTS=%u: %d letters, %d of them went more than once; %d got it twice, %d were not named, %d strangers\n", by, MANY, more, twice, silent, Rep.astray);
    CHECK((!twice && !silent && !untrue && !Rep.astray && back > 5 && more > 20) || (printf("    reports: %d twice, %d not named, %d called not sent and were, %d to strangers; %d came back, %d went more than once\n", twice, silent, untrue, Rep.astray, back, more), false));
    memset(&every, 0, sizeof every);
    every.from = next_temp + 1, every.n = 24;
    // The same of an encrypted one, whose Bcc copies are letters of their own
    for (int k = 0; k < 24; k++) {
        clear_several();
        const int astray = LOCKED(S.astray);
        send_several(++next_temp, 0, false);
        WAIT(M.sent_ok + M.sent_bad, 90);
        WAIT(settled(), 30);
        for (int j = 0; j < 4; j++) {
            const char *const who = (const char *const[]){"you@x.ge", "cc@x.ge", "hid@x.ge", "den@x.ge"}[j];
            char is[20];
            snprintf(is, sizeof is, "%s ", who);
            const int n = given(is);
            CHECK((n <= 1 && (n || strstr(every.of[k].why, who) || !(M.sent_ok || in_parts.partly)) && LOCKED(S.astray) == astray && (n == 0 || M.sent_ok || in_parts.partly)) /* To and Cc were refused: then nothing has gone out at all, and it says so */ || (printf("    in parts %d: %s has it %d times, said: %s\n", k, who, n, every.of[k].why), false));
        }
    }
    every.n = 0;
    LOCKED(Rep.on = false);
    clear_several();
    jmap_pause = pause;
}
// An answer that is none says neither "done" nor "refused": it is asked again. Each of the places that took it for one of them
static void unclear_answers(void) {
    WAIT(settled(), 20);
    LOCKED(S.unclear_of = "");
    // It has the letter, and does not say so: nobody reads that it was not sent
    M.sent_ok = M.sent_bad = in_doubt = 0;
    LOCKED((S.unclear = "EmailSubmission/set", S.unclear_of = "\"create\""));
    post(++next_temp, "Taken without a word", "you@x.ge", NULL, false);
    WAIT(M.sent_ok + M.sent_bad + in_doubt, 40);
    CHECK((M.sent_ok == 1 && !M.sent_bad && !in_doubt && !LOCKED(S.unclear) && given("Taken without a word;") == 1) || (printf("    sending: ok %d, bad %d, doubt %d, given %d: %s\n", M.sent_ok, M.sent_bad, in_doubt, given("Taken without a word;"), M.why), false));
    WAIT(settled(), 20);
    // The same about the letter that it is to be: that is no reason to give it back
    M.sent_ok = M.sent_bad = in_doubt = 0;
    LOCKED((S.unclear = "Email/set", S.unclear_of = "\"create\""));
    post(++next_temp, "Put without a word", "you@x.ge", NULL, false);
    WAIT(M.sent_ok + M.sent_bad + in_doubt, 40);
    CHECK((M.sent_ok == 1 && !M.sent_bad && !in_doubt && !LOCKED(S.unclear) && given("Put without a word;") == 1) || (printf("    before it is sent: ok %d, bad %d, doubt %d, given %d: %s\n", M.sent_ok, M.sent_bad, in_doubt, given("Put without a word;"), M.why), false));
    WAIT(settled(), 20);
    // What has changed: it is asked for again, and not everything from the start
    LOCKED((S.lists = 0, S.unclear = "Email/changes", S.unclear_of = "sinceState", new_mail("Said the second time", "again@x.ge")));
    engine_sync();
    WAIT(by_subject(id, "Said the second time") && settled(), 40);
    wait_ms(500);
    CHECK((!LOCKED(S.unclear) && !LOCKED(S.lists)) || (printf("    changes: asked %d times for all that lies there\n", LOCKED(S.lists)), false));
    // It was not put into Sent, and does not say so: it does not go on lying among those that wait
    const int calls = LOCKED(S.max_calls);
    LOCKED(S.max_calls = 16);
    its_time(9021, true);
    LOCKED((S.later = false, S.held = 0, S.max_calls = calls));
    pthread_mutex_lock(&S.mu);
    for (int i = 0; i < S.submissions; i++) S.sub_gone[i] = true;
    pthread_mutex_unlock(&S.mu);
    again();
    WAIT(settled(), 30);
}
// One letter cannot be read there, and spoils every answer that it is in, for good: when it comes in, when it is changed, and when all are fetched anew. The others come, and that is said (912)
static void broken_there(void) {
    WAIT(settled(), 20);
    M.failed = 0;
    pthread_mutex_lock(&S.mu);
    const int one = new_mail("Cannot be read", "unread@x.ge")->id;
    new_mail("Comes with it", "with@x.ge");
    S.broken = one;
    pthread_mutex_unlock(&S.mu);
    engine_sync();
    CHECK((IN_TIME(by_subject(id, "Comes with it") && account_get(id)->state == ACC_OK, 40) && M.failed == 1) || (printf("    a broken letter comes in: state %d, told %d\n", account_get(id)->state, M.failed), false));
    LOCKED(new_mail("And after it", "after@x.ge"));
    CHECK(IN_TIME(by_subject(id, "And after it"), 20) || (printf("    a broken letter: nothing comes after it\n"), false));
    pthread_mutex_lock(&S.mu); S.mail[one - 1].flagged = true, S.mail[one - 1].changed = ++S.state; pthread_mutex_unlock(&S.mu);
    engine_sync(); wait_ms(1500);
    CHECK(IN_TIME(account_get(id)->state == ACC_OK, 20) && M.failed == 1);
    // All of them anew
    char path[1200];
    engine_stop(); model_clear(); loop_step(0);
    snprintf(path, sizeof path, "%s/mail-%d.log", dir_data(), id);
    CHECK(!unlink(path));
    engine_start();
    const int all = LOCKED(({ int n = 0; for (int i = 0; i < S.n; i++) n += !S.mail[i].dead && !S.mail[i].ghost; n; }));
    int here_ = 0;
    #define HERE ({ here_ = 0; for (int i = 0; i < M.emails.n; i++) here_ += M.emails.v[i] != NULL; here_; })
    CHECK((IN_TIME(HERE >= all - 1, 60)) || (printf("    all anew, one is broken: %d of %d are here\n", here_, all), false));
    // It is put right there, and comes with the next look
    LOCKED(S.broken = 0);
    CHECK(IN_TIME(by_subject(id, "Cannot be read"), 60) || (printf("    put right, and it does not come\n"), false));
    // The server is in trouble with all of them for a while: none is taken for broken
    M.failed = 0;
    LOCKED((S.broken = -1, new_mail("Late, but there", "late@x.ge")));
    engine_sync();
    wait_ms(12000);
    LOCKED(S.broken = 0);
    CHECK(IN_TIME(by_subject(id, "Late, but there") && settled(), 60) && !M.failed);
    WAIT(settled(), 30);
}
// The server is set back to an older copy of its data, and what comes then gets the names of what was lost (611). It says nothing of it: the state may be past the one that is known
static void other_there(int n, const char *subject, const char *mid) { make_other(n, subject); LOCKED(snprintf(S.mail[n - 1].mid, sizeof S.mail[n - 1].mid, "%s", mid)); }
static void set_back(void) {
    const int calls = LOCKED(S.max_calls);
    LOCKED(S.max_calls = 16); // a mailbox for scheduled letters may still be known: see held_and_cut
    again();
    WAIT(settled(), 30);
    int e[4];
    char s[40], m[40], jid[20];
    // Orders that waited, and a letter that waited. The first is a star, the second a deletion, the third a move
    for (int i = 0; i < 4; i++) { snprintf(s, sizeof s, "Before %d", i); snprintf(m, sizeof m, "before%d", i); e[i] = LOCKED(new_mail(s, m)->id); }
    engine_sync();
    WAIT(settled() && by_subject(id, "Before 3"), 30);
    M.failed = M.sent_ok = M.sent_bad = 0;
    LOCKED((S.stand = true, S.stands = false));
    snprintf(jid, sizeof jid, "e%d", e[0]); Op *o = on_mail(OP_KEYWORDS, jid); op_word(o, &o->add, &o->n_add, "$flagged"); engine_push(o);
    WAIT(LOCKED(S.stands), 20); // the first is as far as it can be without being on the wire
    LOCKED(S.down = 1000000);
    snprintf(jid, sizeof jid, "e%d", e[1]); engine_push(on_mail(OP_DESTROY, jid));
    snprintf(jid, sizeof jid, "e%d", e[2]); o = on_mail(OP_BOXES, jid); op_id(o, &o->add, &o->n_add, id, "trash"); op_id(o, &o->remove, &o->n_remove, id, "inbox"); engine_push(o);
    post(9401, "Waited", "you@x.ge", NULL, false);
    wait_ms(100);
    for (int i = 0; i < 4; i++) { snprintf(s, sizeof s, "After %d", i); snprintf(m, sizeof m, "after%d", i); other_there(e[i], s, m); }
    LOCKED((S.down = 0, S.stand = false));
    engine_sync();
    WAIT(settled() && by_subject(id, "After 3") && M.sent_ok == 1, 40);
    wait_ms(300);
    pthread_mutex_lock(&S.mu);
    const bool hit = S.mail[e[0] - 1].flagged || S.mail[e[1] - 1].dead || S.mail[e[2] - 1].trash;
    pthread_mutex_unlock(&S.mu);
    CHECK((!hit && M.failed == 3 && strstr(M.refused, "older state") && !by_subject(id, "Before 0") && !by_subject(id, "Before 3") && given("you@x.ge Waited;") == 1) || (printf("    orders: %s, told %d, the old one is %s, the letter went %d times\n", hit ? "another letter was hit" : "nothing was hit", M.failed, by_subject(id, "Before 3") ? "still shown" : "gone", given("you@x.ge Waited;")), false));
    // It is the same, and one letter has a name that is kept here without what does not belong into a line
    LOCKED((new_mail("Odd name", "odd\tname\xE2\x80\xAE@x.ge"), 0));
    engine_sync();
    WAIT(settled() && by_subject(id, "Odd name"), 30);
    M.failed = 0;
    LOCKED(S.down = 1000000);
    wait_ms(50);
    snprintf(jid, sizeof jid, "e%d", e[3]); o = on_mail(OP_KEYWORDS, jid); op_word(o, &o->add, &o->n_add, "$flagged"); engine_push(o);
    wait_ms(50);
    LOCKED(S.down = 0);
    engine_sync();
    WAIT(settled(), 30);
    wait_ms(200);
    CHECK((LOCKED(S.mail[e[3] - 1].flagged) && !M.failed) || (printf("    an odd name: %s\n", M.why), false));
    // The copy is an old one: 200 were lost, and three have come since. Those have the names of the oldest three, which are not among the newest that are known
    int first = 0;
    for (int i = 0; i < 200; i++) { snprintf(s, sizeof s, "Lot %d", i); snprintf(m, sizeof m, "far%d", i); const int n_ = LOCKED(new_mail(s, m)->id); if (!i) first = n_; }
    engine_sync();
    WAIT(settled() && by_subject(id, "Lot 199"), 30);
    LOCKED(S.down = 1000000);
    wait_ms(50);
    pthread_mutex_lock(&S.mu);
    for (int i = 3; i < 200; i++) S.mail[first - 1 + i].dead = true; // and it says nothing of that
    pthread_mutex_unlock(&S.mu);
    for (int i = 0; i < 3; i++) { snprintf(s, sizeof s, "Since %d", i); snprintf(m, sizeof m, "since%d", i); other_there(first + i, s, m); }
    LOCKED(S.down = 0);
    engine_sync();
    for (double end = now_s() + 30; now_s() < end && !(settled() && by_subject(id, "Since 2"));) loop_step(.02);
    wait_ms(300);
    CHECK((by_subject(id, "Since 0") && by_subject(id, "Since 2") && !by_subject(id, "Lot 0") && !by_subject(id, "Lot 2") && !by_subject(id, "Lot 150")) || (printf("    an old copy: the oldest of the lost ones is %s, the new one %s\n", by_subject(id, "Lot 0") ? "still shown" : "gone", by_subject(id, "Since 0") ? "is here" : "is not here"), false));
    // One or two deleted somewhere else are no setting back: nothing is given up
    LOCKED(S.down = 1000000);
    wait_ms(50);
    M.failed = 0;
    snprintf(jid, sizeof jid, "e%d", first); o = on_mail(OP_KEYWORDS, jid); op_word(o, &o->add, &o->n_add, "$flagged"); engine_push(o);
    LOCKED((S.mail[first + 1].dead = true, S.mail[first + 1].changed = ++S.state));
    LOCKED(S.down = 0);
    engine_sync();
    WAIT(settled() && !by_subject(id, "Since 2"), 30);
    CHECK(LOCKED(S.mail[first - 1].flagged) && !M.failed);
    // A mailbox that has another name at the next connection: renamed by somebody else, or another one after a setting back. b holds three letters, and what waits is to delete it, to
    // rename it, and to put a letter into it; beside that a star, which has nothing to do with it (663)
    enum { RENAMED, ANOTHER, ONE_LEFT, EMPTY, OURS, NAMELESS, BOX_WAYS };
    for (int way = 0; way < BOX_WAYS; way++) {
        int in[3];
        for (int i = 0; i < 4; i++) { snprintf(s, sizeof s, "Box %d %d", way, i); snprintf(m, sizeof m, "box%d-%d", way, i); e[i] = LOCKED(new_mail(s, m)->id); }
        for (int i = 0; i < 3; i++) { snprintf(s, sizeof s, "Lies %d %d", way, i); snprintf(m, sizeof m, "lies%d-%d", way, i); in[i] = LOCKED(({ SMail *l = new_mail(s, m); l->in_b = way < EMPTY; l->id; })); }
        engine_sync();
        snprintf(s, sizeof s, "Lies %d 2", way);
        WAIT(settled() && by_subject(id, s), 30);
        LOCKED(S.down = 1000000);
        wait_ms(50);
        M.failed = 0;
        *M.refused = 0;
        const int tries = LOCKED(S.boxes_made);
        if (way != OURS) { o = op_new(OP_BOX_DEL, id); op_id(o, &o->jids, &o->n, id, "b"); engine_push(o); }
        o = op_new(OP_BOX_SET, id); op_id(o, &o->jids, &o->n, id, "b"); o->json = xstrdup("{\"name\":\"Mine\"}"); engine_push(o);
        snprintf(jid, sizeof jid, "e%d", e[0]); o = on_mail(OP_BOXES, jid); op_id(o, &o->add, &o->n_add, id, "b"); op_id(o, &o->remove, &o->n_remove, id, "inbox"); engine_push(o);
        snprintf(jid, sizeof jid, "e%d", e[1]); o = on_mail(OP_KEYWORDS, jid); op_word(o, &o->add, &o->n_add, "$flagged"); engine_push(o);
        wait_ms(100);
        pthread_mutex_lock(&S.mu);
        S.box_named = way == OURS ? "Mine" : way == NAMELESS ? "" : "Of somebody else"; // OURS: our own order was carried out, and its answer lost. NAMELESS: that says nothing, so it is done
        if (way == ANOTHER || way == ONE_LEFT) { // and it says nothing of it
            for (int i = way == ONE_LEFT; i < 3; i++) S.mail[in[i] - 1].in_b = false;
            for (int i = 0; i < 2; i++) { snprintf(s, sizeof s, "New in %d %d", way, i); snprintf(m, sizeof m, "newin%d-%d", way, i); new_mail(s, m)->in_b = true; }
        }
        S.down = 0;
        pthread_mutex_unlock(&S.mu);
        engine_sync();
        WAIT(settled(), 40);
        wait_ms(300);
        const bool put = LOCKED(S.mail[e[0] - 1].in_b), star = LOCKED(S.mail[e[1] - 1].flagged), said = strstr(M.refused, "still the same") != NULL;
        const int done = LOCKED(S.boxes_made) - tries, should = way == RENAMED || way == NAMELESS ? 2 : way == ONE_LEFT || way == OURS; // of the two that go to the mailbox itself. This server refuses them all
        CHECK((star && done == should && put == (way != ANOTHER && way != EMPTY) && (way == ONE_LEFT || said == (way == ANOTHER || way == EMPTY))) ||
              (printf("    mailbox, way %d: %d of the orders for it were tried, not %d, the letter %s, the star %s, told %d: %s\n", way, done, should, put ? "is in it" : "is not", star ? "is there" : "is not", M.failed, M.refused), false));
        pthread_mutex_lock(&S.mu);
        S.box_named = NULL;
        for (int i = 0; i < S.n; i++) if (S.mail[i].in_b && !S.mail[i].dead) S.mail[i].in_b = false, S.mail[i].changed = ++S.state;
        pthread_mutex_unlock(&S.mu);
        engine_sync();
        WAIT(settled(), 30);
    }
    // A letter for later. The number, and the name of the letter, are those of another one now. 0: taken back at once, over the same line; 1: a new connection; 2: neither is there;
    // 3: neither is there, and its time has passed; 4: an old note, without the Message-ID, and another time
    // 5: taken back over a new connection; 6: taken back without one: the server is looked at before that, and what it has lost is not told as well, nor that it may still go
    enum { TAKEN_BACK, NOTICED, NOTHING_THERE, TOO_LATE, OLD_NOTE, TAKEN_ANEW, TAKEN_DOWN, WAYS };
    LOCKED(S.later = true);
    for (int way = 0; way < WAYS; way++) {
        const int temp = 9410 + way;
        const bool back = way == TAKEN_BACK || way >= TAKEN_ANEW;
        char subject[30], what[60], note[60], path[1200];
        snprintf(subject, sizeof subject, "Its time %d", way); snprintf(what, sizeof what, "you@x.ge %s;", subject);
        LOCKED((S.held = 0, S.held_off = false));
        again();
        WAIT(settled(), 20);
        Draft *d = xcalloc(1, sizeof *d);
        d->id = temp; d->account = id; d->plain = true; d->send_at = time(NULL) + 7200;
        d->subject = xstrdup(subject); d->text = xstrdup("x");
        vec_push(&d->to, ((Addr){NULL, xstrdup("you@x.ge")}));
        o = op_new(OP_SEND, id);
        o->draft = d; o->temp = temp; o->name = xstrdup("later");
        engine_push(o);
        WAIT(held_noted() && settled(), 20);
        wait_ms(100);
        const int n = LOCKED(letter_there(subject)->id), k = LOCKED(S.held) - 1;
        snprintf(note, sizeof note, "op-held/%d/e%d", id, n);
        char *was = engine_load_blob(note);
        CHECK(was && strstr(was, "\"mid\""));
        free(was);
        M.failed = M.sent_ok = M.sent_bad = in_doubt = 0;
        *M.why = 0;
        if (way == TAKEN_DOWN) LOCKED(S.down = 1000000), wait_ms(50);
        if (back || way == NOTICED || way == OLD_NOTE) other_there(n, "For another", "foranother");
        if (way == TAKEN_BACK) LOCKED(S.lines--);
        if (way == NOTHING_THERE || way == TOO_LATE) LOCKED((S.mail[n - 1].dead = true, S.sub_gone[k] = true));
        if (way == TOO_LATE || way == OLD_NOTE) { // written by hand, and nothing of it in the store
            char json[200];
            snprintf(path, sizeof path, "%s/mail-%d.log", dir_data(), id);
            if (way == TOO_LATE) snprintf(json, sizeof json, "{\"id\":\"s%d\",\"temp\":%d,\"at\":%lld,\"mid\":\"gone@x.ge\"}", k, temp, (long long)time(NULL) - 100);
            else snprintf(json, sizeof json, "{\"id\":\"s%d\",\"temp\":%d,\"at\":%lld}", k, temp, (long long)time(NULL) + 3600);
            engine_save_blob(note, json);
            engine_stop(); model_clear(); loop_step(0);
            CHECK(!unlink(path));
            engine_start();
        } else if (!back) LOCKED(S.down = 1), engine_sync(); // the line breaks once
        if (back) {
            CHECK(engine_take_back(id, temp) == TAKEN);
            o = op_new(OP_UNSEND, id);
            o->temp = temp; o->name = xstrdup("later");
            engine_push(o);
            if (way == TAKEN_DOWN) { wait_ms(100); LOCKED(S.down = 0); engine_sync(); }
        } else WAIT(M.sent_bad, 20);
        WAIT(settled(), 20);
        wait_ms(200);
        char *left = engine_load_blob(note);
        const bool stays = LOCKED(S.mail[n - 1].dead) == (way == NOTHING_THERE || way == TOO_LATE);
        CHECK((!LOCKED(S.held_off) && !left && stays && !M.failed && !M.sent_ok && !given(what) && M.sent_bad == !back && in_doubt == (way == TOO_LATE) && (back || strstr(M.why, "no longer has this letter"))) ||
              (printf("    way %d: called off %d, the note %s, the other letter %s, told %d, sent %d, back %d, in doubt %d: %s\n", way, LOCKED(S.held_off), left ? "stays" : "is gone", stays ? "is whole" : "is gone", M.failed, M.sent_ok, M.sent_bad, in_doubt, M.why), false));
        free(left);
    }
    // And it is still there: under a name that the server has given it, though we had another one; as the letter that has got a new number; and by an old note, with clocks five minutes apart
    enum { OWN_NAME, NEW_NUMBER, CLOCKS, KINDS };
    for (int way = 0; way < KINDS; way++) {
        const int temp = 9420 + way;
        char subject[30], note[60];
        snprintf(subject, sizeof subject, "Still there %d", way);
        LOCKED((S.held = 0, S.held_off = false, S.own_names = way == OWN_NAME));
        again();
        WAIT(settled(), 20);
        Draft *d = xcalloc(1, sizeof *d);
        d->id = temp; d->account = id; d->plain = true; d->send_at = time(NULL) + 7200;
        d->subject = xstrdup(subject); d->text = xstrdup("x");
        vec_push(&d->to, ((Addr){NULL, xstrdup("you@x.ge")}));
        o = op_new(OP_SEND, id);
        o->draft = d; o->temp = temp; o->name = xstrdup("later");
        engine_push(o);
        WAIT(held_noted() && settled(), 20);
        wait_ms(200);
        const int n = LOCKED(letter_there(subject)->id), k = LOCKED(S.held) - 1;
        M.failed = M.sent_ok = M.sent_bad = 0;
        *M.why = 0;
        if (way == NEW_NUMBER) { // both are answered to
            pthread_mutex_lock(&S.mu);
            snprintf(S.sub[k].email, sizeof S.sub[0].email, "e%d", new_mail(subject, S.mail[n - 1].mid)->id);
            pthread_mutex_unlock(&S.mu);
        }
        if (way == CLOCKS) {
            char json[200];
            snprintf(note, sizeof note, "op-held/%d/e%d", id, n);
            snprintf(json, sizeof json, "{\"id\":\"s%d\",\"temp\":%d,\"at\":%lld}", k, temp, (long long)time(NULL) + 7200 - 300);
            engine_save_blob(note, json);
            LOCKED(S.held_until = time(NULL) + 7200);
            char path[1200];
            snprintf(path, sizeof path, "%s/mail-%d.log", dir_data(), id);
            engine_stop(); model_clear(); loop_step(0);
            CHECK(!unlink(path)); // it knows the time as well
            engine_start();
        } else LOCKED(S.down = 1), engine_sync();
        for (int i = 0; i < 20; i++) { if (i % 5 == 0) engine_sync(); wait_ms(50); }
        WAIT(settled(), 20);
        CHECK(!M.sent_bad || (printf("    still there, %d: %s\n", way, M.why), false));
        CHECK(engine_take_back(id, temp) == TAKEN);
        o = op_new(OP_UNSEND, id);
        o->temp = temp; o->name = xstrdup("later");
        engine_push(o);
        WAIT(settled(), 20);
        wait_ms(200);
        CHECK((LOCKED(S.held_off) && !M.failed) || (printf("    still there, %d: called off %d, told %s\n", way, LOCKED(S.held_off), M.why), false));
    }
    pthread_mutex_lock(&S.mu);
    for (int i = 0; i < S.submissions; i++) S.sub_gone[i] = true;
    pthread_mutex_unlock(&S.mu);
    AGAIN_WITH(S.own_names = S.later = false, S.held = 0, S.max_calls = calls);
    WAIT(settled(), 20);
}
// ── From one account into another ───────────────────────────────
static int me_, other_;
static bool pair_quiet(void) { const Account *a = account_get(me_), *b = account_get(other_); return a && b && a->state == ACC_OK && b->state == ACC_OK && a->sync >= 1 && b->sync >= 1 && !engine_pending(); }
static Email *pair_mail_of(int account, int n) { char s[20]; snprintf(s, sizeof s, "Letter %d", n); return by_subject(account, s); }
static bool pair_shown(int account, int n, const char *box) { const Email *e = pair_mail_of(account, n); const Mailbox *b = e && e->boxes.n == 1 ? box_get(e->boxes.v[0]) : NULL; return b && str_eq(b->jid, box); }
static Op *pair_brings(int from, int to, const char *jid, int n, int temp, const char *in, const char *was, bool copy) { // as act.c orders it
    Op *o = op_new(OP_BRING, to);
    char text[300], json[400];
    pair_text(n, text);
    snprintf(json, sizeof json, "{\"mid\":\"n%d@x.ge\",\"subject\":\"Letter %d\",\"size\":%zu,\"date\":1709618828,\"boxes\":[%s%s%s],\"on\":[],\"off\":[]}", n, n, strlen(text), copy ? "" : "\"", copy ? "" : was, copy ? "" : "\"");
    op_id(o, &o->add, &o->n_add, to, in);
    op_moves(o, from, jid);
    o->temp = temp, o->copy = copy, o->json = xstrdup(json);
    engine_push(o);
    return o;
}
static Op *pair_op(OpType t, int account, const char *jid) { Op *o = op_new(t, account); op_id(o, &o->jids, &o->n, account, jid); return o; }
static void pair_id(int who, int n, char out[20]) { pthread_mutex_lock(&P.mu); for (int i = 0; i < P.of[who].n; i++) if (!P.of[who].v[i].gone && P.of[who].v[i].n == n) snprintf(out, 20, "p%d", P.of[who].v[i].id); pthread_mutex_unlock(&P.mu); }
static void pair_starts(int letters) { // both are in, and the first has so many letters
    extern atomic_int jmap_poll;
    jmap_poll = 1;
    pthread_mutex_lock(&P.mu);
    for (int i = 1; i <= letters; i++) pair_put(0, i, 'i');
    pthread_mutex_unlock(&P.mu);
    engine_start();
    me_ = engine_add_account("me@x.ge", "Me", "https://pair.x.ge/session", "me", "pw", false);
    other_ = engine_add_account("other@x.ge", "Other", "https://pair.x.ge/session", "other", "pw", false);
    WAIT(pair_quiet() && pair_mail_of(me_, letters), 20);
}
static void called_off(int temp) { // Undo, before anybody knows whether it has got through
    char ref[16];
    snprintf(ref, sizeof ref, "#%d", temp);
    char *was = engine_move_back(other_, "Email", ref, me_);
    CHECK(was != NULL);
    free(was);
}
static int listed(int account, int n) { char s[20]; int k = 0; snprintf(s, sizeof s, "Letter %d", n); for (int i = 0; i < M.emails.n; i++) k += M.emails.v[i] && M.emails.v[i]->account == account && str_eq(M.emails.v[i]->subject, s); return k; }
static int pair_marks(int who, int n, char out[48]) { int k = 0; pthread_mutex_lock(&P.mu); for (int i = 0; i < P.of[who].n; i++) { const PairMail *m = &P.of[who].v[i]; if (m->gone || m->n != n || !*m->mark) continue; k++; if (out) snprintf(out, 48, "%s", m->mark); } pthread_mutex_unlock(&P.mu); return k; }
static void line_goes(void) { P.down = true; }
static void disk_fills(void) { atomic_store(&no_space, true); }
static void disk_back(void) { atomic_store(&store_unsure, false); }
static int across_worse(void) { // what goes wrong between two accounts when the server, the disk and the person all do it at once
    extern atomic_int jmap_settle;
    char is[20] = "", two[20] = "";
    Op *o;
    jmap_settle = 1;
    pair_starts(9);
    printf("  the only letter there had been moved back and deleted by us, and a power cut took the word of it: it is no other mailbox for that\n");
    PAIR((pair_put(1, 600, 'e'), pair_put(0, 601, 'i'), true));
    engine_sync();
    WAIT(pair_quiet() && pair_mail_of(other_, 600) && pair_mail_of(me_, 601), 20);
    PAIR(P.down = true);
    pair_id(1, 600, is);
    M.failed = 0;
    pair_brings(other_, me_, is, 600, 590, "i", "e", false);
    Buf last = {0}, was = {0}, now = {0};
    char order[60] = "";
    if (jmap_db_get(jmap_ops_db(), "op-last", &last)) snprintf(order, sizeof order, "op/%d/%.20s", me_, last.p);
    pair_id(0, 601, two);
    pair_brings(me_, other_, two, 601, 591, "e", "i", false); // and this one waits
    wait_ms(300);
    CHECK(jmap_db_get(jmap_ops_db(), order, &was));
    const char *yet = was.p ? strstr(was.p, "\"tried\":false") : NULL;
    CHECK(yet);
    if (yet) buf_fmt(&now, "%.*s\"tried\":true%s", (int)(yet - was.p), was.p, yet + 13), jmap_db_put(jmap_ops_db(), order, now.p, now.n), jmap_db_commit(jmap_ops_db(), true);
    pthread_mutex_lock(&P.mu);
    snprintf(pair_put(0, 600, 'i')->mark, 48, "$fosta-came-%llx", strtoull(last.p ? last.p : "0", NULL, 10));
    for (int i = 0; i < P.of[1].n; i++) if (P.of[1].v[i].n == 600) P.of[1].v[i].gone = true, P.of[1].v[i].changed = 0; // it came and went after the state that we have: the server need not speak of it
    pthread_mutex_unlock(&P.mu);
    buf_free(&last); buf_free(&was); buf_free(&now);
    writes_are(0);
    engine_stop(); model_clear(); loop_step(0);
    writes_are(-1);
    PAIR(P.down = false);
    engine_start();
    WAIT(account_get(other_) && account_get(other_)->state == ACC_OK && pair_quiet() && pair_has(1, 601, 'e') == 1 && !pair_has(0, 601, 0), 40);
    CHECK((!M.failed && pair_has(0, 600, 'i') == 1 && !pair_has(1, 600, 0) && pair_has(1, 601, 'e') == 1 && !pair_has(0, 601, 0)) || (printf("    told %d times: %s; 600: here %d, there %d; 601: here %d, there %d\n", M.failed, M.refused, pair_has(0, 600, 0), pair_has(1, 600, 0), pair_has(0, 601, 0), pair_has(1, 601, 0)), false));
    again(); // what the servers do with a mark is not known any more
    WAIT(pair_quiet(), 20);
    M.failed = 0;
    // Undo of a move whose answer was lost, and that never got through. The very same letter lay there before, in another mailbox, and somebody puts it into the one that was meant
    // before we look again: on its own; or behind more of its size than a page has, until some of those go; or the server has forgotten what is new. It stays
    enum { MOVED, BEHIND, BROUGHT, UNMARKED, CASES }; // the third: another program brings the very same letter there meanwhile. The last: of a server that keeps no mark of ours nobody can tell, and that is said
    static const char *const HOW[] = {"put there from another mailbox", "and behind fifty others", "another program brings the same one", "and the server keeps no mark"};
    for (int k = 0; k < CASES; k++) {
        const int n = 200 + 60 * k;
        printf("  Undo deletes nothing that is not ours: %s\n", HOW[k]);
        pthread_mutex_lock(&P.mu);
        pair_put(0, n, 'i');
        if (k == BEHIND) for (int i = 1; i <= 55; i++) pair_put(1, n + i, 't');
        if (k != BROUGHT) pair_put(1, n, 't');
        P.lie = "Email/import", P.how = 5, P.lies = 1;
        P.drops = k == UNMARKED;
        pthread_mutex_unlock(&P.mu);
        engine_sync();
        WAIT(pair_mail_of(me_, n) && (k == BROUGHT || pair_mail_of(other_, n)), 20);
        pair_id(0, n, is);
        M.failed = 0;
        pair_brings(me_, other_, is, n, 600 + k, "e", "i", false);
        WAIT(!PAIR(P.lies), 20);
        pthread_mutex_lock(&P.mu);
        if (k == BROUGHT) pair_put(1, n, 'e');
        for (int i = 0; i < P.of[1].n; i++) {
            PairMail *m = &P.of[1].v[i];
            if (m->n == n && !m->gone) m->box = 'e', m->changed = ++P.of[1].state;
            else if (k == BEHIND && m->n > n && m->n <= n + 10) m->gone = true, m->changed = ++P.of[1].state;
        }
        pthread_mutex_unlock(&P.mu);
        called_off(600 + k);
        WAIT(!engine_pending(), 60);
        PAIR(P.drops = false);
        wait_ms(3000);
        CHECK((pair_has(1, n, 'e') == 1 && pair_has(0, n, 'i') == 1) || (printf("    there %d, here %d\n", pair_has(1, n, 'e'), pair_has(0, n, 'i')), false));
        CHECK(k < UNMARKED || strstr(account_get(other_)->error ? account_get(other_)->error : "", "cannot say whether a copy"));
    }
    printf("  but what came of our own order goes, were another one the same\n");
    pthread_mutex_lock(&P.mu);
    pair_put(0, 500, 'i'), pair_put(1, 500, 't');
    P.mute = "Email/import", P.mutes = 1;
    pthread_mutex_unlock(&P.mu);
    engine_sync();
    WAIT(pair_mail_of(me_, 500) && pair_mail_of(other_, 500), 20);
    pair_id(0, 500, is);
    pair_brings(me_, other_, is, 500, 604, "e", "i", false);
    WAIT(pair_has(1, 500, 'e') == 1, 20);
    called_off(604);
    WAIT(!engine_pending(), 60);
    WAIT(!pair_has(1, 500, 'e'), 20);
    CHECK(pair_has(1, 500, 't') == 1 && pair_has(0, 500, 'i') == 1);
    printf("  one that is deleted there as soon as it has come: the old one stays\n");
    PAIR((pair_put(0, 501, 'i'), P.vanish = 501));
    engine_sync();
    WAIT(pair_mail_of(me_, 501), 20);
    pair_id(0, 501, is);
    M.failed = 0;
    pair_brings(me_, other_, is, 501, 605, "e", "i", false);
    WAIT(M.failed == 1 && !engine_pending(), 40);
    wait_ms(1500);
    CHECK((pair_has(0, 501, 'i') == 1 && strstr(M.refused, "cannot be found there") && pair_shown(me_, 501, "i")) || (printf("    here %d: %s\n", pair_has(0, 501, 'i'), M.refused), false));
    PAIR(P.vanish = 0);
    printf("  the server wants no second one, and is too busy to put the one that it has there\n");
    pthread_mutex_lock(&P.mu);
    pair_put(0, 502, 'i'), pair_put(1, 502, 't');
    P.one_only = true, P.busy = "Email/set", P.who = 1, P.busy_n = 502, P.busy_said = 0;
    pthread_mutex_unlock(&P.mu);
    engine_sync();
    WAIT(pair_mail_of(me_, 502), 20);
    pair_id(0, 502, is);
    M.failed = 0;
    pair_brings(me_, other_, is, 502, 606, "e", "i", false);
    WAIT(PAIR(P.busy_said) >= 2, 60);
    CHECK(!M.failed && pair_has(0, 502, 'i') == 1);
    PAIR((P.busy = NULL, P.busy_n = 0));
    WAIT(pair_has(1, 502, 'e') == 1 && !pair_has(0, 502, 0) && pair_quiet(), 60);
    CHECK(!M.failed);
    PAIR(P.one_only = false);
    printf("  the letter is gone, and another one is as long and came in the same second: that one stays where it is\n");
    PAIR(pair_put(0, 5005, 'i'));
    engine_sync();
    WAIT(pair_mail_of(me_, 5005), 20);
    M.failed = 0;
    pair_brings(me_, other_, "p999", 5004, 608, "e", "i", false); // as a power cut brings such an order back
    WAIT(M.failed == 1 && !engine_pending(), 40);
    CHECK(pair_has(0, 5005, 'i') == 1 && !pair_has(1, 5005, 0));
    printf("  a star for one that has come and is not in our own store yet: it is there after a start, too\n");
    PAIR((pair_put(0, 506, 'i'), P.hold = true, P.held = false));
    engine_sync();
    WAIT(pair_mail_of(me_, 506), 20);
    pair_id(0, 506, is);
    pair_brings(me_, other_, is, 506, 609, "e", "i", false);
    o = pair_op(OP_KEYWORDS, other_, "#609"); op_word(o, &o->add, &o->n_add, "$flagged"); engine_push(o);
    WAIT(PAIR(P.held), 20);
    PAIR((P.at_set = line_goes, P.at_who = 1, P.hold = false)); // the answer with the letter is lost, the star is done, and then there is no line any more
    WAIT(pair_star(1, 506), 20);
    wait_ms(300);
    again();
    WAIT(pair_mail_of(other_, 506), 10);
    CHECK(pair_mail_of(other_, 506) && pair_mail_of(other_, 506)->flags & F_STAR);
    PAIR(P.down = false);
    engine_sync();
    WAIT(pair_quiet() && pair_has(1, 506, 'e') == 1 && pair_star(1, 506), 60);
    printf("  it got through, nobody knows that, and it lies elsewhere by now: the order is over all the same\n");
    PAIR((pair_put(0, 507, 'i'), P.mute = "Email/import", P.mutes = 1));
    engine_sync();
    WAIT(pair_mail_of(me_, 507), 20);
    pair_id(0, 507, is);
    M.failed = 0;
    pair_brings(me_, other_, is, 507, 620, "e", "i", false);
    WAIT(pair_has(1, 507, 'e') == 1, 20);
    pthread_mutex_lock(&P.mu);
    for (int i = 0; i < P.of[1].n; i++) if (P.of[1].v[i].n == 507) P.of[1].v[i].box = 'i', P.of[1].v[i].changed = ++P.of[1].state;
    pthread_mutex_unlock(&P.mu);
    WAIT(pair_quiet() && !pair_has(0, 507, 0), 40);
    CHECK(!M.failed && pair_has(1, 507, 'i') == 1 && pair_has(1, 507, 0) == 1);
    printf("  an order that the disk has kept for too long goes in the middle of a round: the next one is not left out\n");
    PAIR(pair_put(0, 508, 'i'));
    engine_sync();
    WAIT(pair_mail_of(me_, 508), 20);
    pair_id(0, 508, is);
    atomic_store(&store_unsure, true);
    o = pair_op(OP_KEYWORDS, me_, is); op_word(o, &o->add, &o->n_add, "$flagged"); engine_push(o);
    WAIT(pair_star(0, 508) && !engine_pending(), 20);
    PAIR(P.down = true);
    for (int i = 0; i < 3; i++) { o = pair_op(OP_KEYWORDS, me_, is); if (i == 1) op_word(o, &o->add, &o->n_add, "$flagged"); else op_word(o, &o->remove, &o->n_remove, "$flagged"); engine_push(o); }
    wait_ms(300);
    PAIR((P.at_set = disk_back, P.at_who = 0, P.down = false));
    engine_sync();
    WAIT(pair_quiet(), 40);
    wait_ms(1200);
    CHECK(!pair_star(0, 508) && !atomic_load(&store_unsure)); // the last word was: none
    printf("  refused, and the run ends before it is told: the next one says so before there is a password, and where the letter lies\n");
    nobody_reads = true;
    pthread_mutex_lock(&P.mu);
    pair_put(0, 509, 'i');
    P.hold = true, P.held = false, P.full[0] = true;
    pthread_mutex_unlock(&P.mu);
    engine_sync();
    WAIT(pair_mail_of(me_, 509), 20);
    pair_id(0, 509, is);
    M.failed = 0;
    pair_brings(me_, other_, is, 509, 621, "e", "i", false);
    WAIT(PAIR(P.held), 20); // it is there, and not in our own store
    pair_brings(other_, me_, "#621", 509, 622, "i", "e", false);
    WAIT(M.failed == 1, 40);
    PAIR((P.down = true, P.hold = false));
    atomic_store(&password_wait, true);
    again();
    WAIT(M.failed == 1, 3);
    CHECK((*refused_from && !str_eq(refused_from, "#")) || (printf("    it is said to lie at \"%s\"\n", refused_from), false));
    atomic_store(&password_wait, false);
    nobody_reads = false;
    engine_told(me_, NULL, 0);
    PAIR((P.full[0] = false, P.down = false));
    engine_sync();
    WAIT(pair_quiet() && pair_has(1, 509, 0) == 1, 60);
    M.failed = 0;
    printf("  by way of another account: after a start it has the star that it got there\n");
    pthread_mutex_lock(&P.mu);
    pair_put(0, 520, 'i');
    P.busy = "Email/import", P.who = 1, P.busy_n = 0, P.busy_said = 0;
    pthread_mutex_unlock(&P.mu);
    engine_sync();
    WAIT(pair_mail_of(me_, 520), 20);
    pair_id(0, 520, is);
    pair_brings(me_, other_, is, 520, 623, "t", "i", true); // a copy that waits keeps the old one there
    WAIT(PAIR(P.busy_said) >= 3, 40);
    PAIR(P.busy = NULL);
    pair_brings(me_, other_, is, 520, 624, "e", "i", false);
    o = pair_op(OP_KEYWORDS, other_, "#624"); op_word(o, &o->add, &o->n_add, "$flagged"); engine_push(o);
    WAIT(pair_star(1, 520), 20);
    wait_ms(300);
    PAIR(P.down = true);
    pair_brings(other_, me_, "#624", 520, 625, "e", "e", false);
    wait_ms(200);
    again();
    WAIT(pair_mail_of(me_, 520) && pair_mail_of(me_, 520)->flags & F_STAR, 5); // there is no line: what it shows, it has from the disk
    PAIR(P.down = false);
    engine_sync();
    WAIT(pair_quiet() && pair_has(0, 520, 'e') == 1 && pair_star(0, 520), 90);
    printf("  carried out between the question by its mark and the one by its bytes, and taken back: it goes\n");
    again(); // nothing is known yet of whether the server keeps marks
    PAIR((pair_put(0, 530, 'i'), P.between = true));
    engine_sync();
    WAIT(pair_mail_of(me_, 530) && pair_quiet(), 20);
    pair_id(0, 530, is);
    pair_brings(me_, other_, is, 530, 630, "e", "i", false);
    WAIT(!PAIR(P.between), 20);
    called_off(630);
    WAIT(pair_quiet() && !PAIR(P.import), 60);
    wait_ms(2500);
    CHECK((!pair_has(1, 530, 0) && pair_has(0, 530, 'i') == 1) || (printf("    there %d, here %d\n", pair_has(1, 530, 0), pair_has(0, 530, 'i')), false));
    for (int k = 0; k < 2; k++) {
        printf("  the order is back after a power cut, and its letter %s\n", k ? "has no mark any more: taken back, it stays there, in the list as well" : "was deleted by us since: no second one is made");
        const int n = 531 + k;
        char ref[16];
        PAIR(pair_put(0, n, 'i'));
        engine_sync();
        WAIT(pair_mail_of(me_, n), 20);
        pair_id(0, n, is);
        atomic_store(&store_unsure, true); // so the order does not end
        pair_brings(me_, other_, is, n, 631 + k, "e", "i", false);
        WAIT(pair_has(1, n, 'e') == 1, 20);
        wait_ms(1500);
        if (k) { // the mark is off, and our own store knows it
            pthread_mutex_lock(&P.mu);
            for (int i = 0; i < P.of[1].n; i++) if (P.of[1].v[i].n == n) *P.of[1].v[i].mark = 0, P.of[1].v[i].changed = ++P.of[1].state;
            pthread_mutex_unlock(&P.mu);
            engine_sync();
            wait_ms(2500);
        }
        snprintf(ref, sizeof ref, "#%d", 631 + k);
        if (!k) { o = pair_op(OP_DESTROY, other_, ref); op_id(o, &o->remove, &o->n_remove, other_, "e"); engine_push(o); WAIT(!pair_has(1, n, 0), 20); }
        if (k) PAIR(P.down = true), called_off(632);
        if (k) { char key[60]; snprintf(key, sizeof key, "op-ref/%d/#632", other_); wait_ms(200); jmap_db_del(jmap_ops_db(), key); } // and which one it was, the power cut took as well
        wait_ms(300);
        again();
        atomic_store(&store_unsure, false);
        PAIR(P.down = false);
        engine_sync();
        WAIT(pair_quiet(), 60);
        wait_ms(2000);
        if (!k) CHECK((!pair_has(1, n, 0) && !pair_has(0, n, 0)) || (printf("    there %d, here %d\n", pair_has(1, n, 0), pair_has(0, n, 0)), false));
        else CHECK((pair_has(1, n, 'e') == 1 && pair_has(0, n, 'i') == 1 && pair_mail_of(other_, n)) || (printf("    there %d, here %d, in the list %d\n", pair_has(1, n, 'e'), pair_has(0, n, 'i'), pair_mail_of(other_, n) != NULL), false));
    }
    printf("  put into the trash there, which is done by now, and taken back: it goes from the trash as well\n");
    PAIR(pair_put(0, 544, 'i'));
    engine_sync();
    WAIT(pair_mail_of(me_, 544), 20);
    pair_id(0, 544, is);
    atomic_store(&store_unsure, true); // the order that brings it does not end
    pair_brings(me_, other_, is, 544, 644, "e", "i", false);
    WAIT(pair_has(1, 544, 'e') == 1, 20);
    o = pair_op(OP_BOXES, other_, "#644"); op_id(o, &o->add, &o->n_add, other_, "t"); op_id(o, &o->remove, &o->n_remove, other_, "e"); engine_push(o);
    WAIT(pair_has(1, 544, 't') == 1, 20);
    wait_ms(500);
    Email *shown_ = model_email(other_, "#644", "shown"); // as the person sees it
    shown_->boxes.n = 0;
    vec_push(&shown_->boxes, model_box_id(other_, "t"));
    called_off(644);
    atomic_store(&store_unsure, false);
    WAIT(pair_quiet(), 40);
    wait_ms(1500);
    CHECK((!pair_has(1, 544, 0) && pair_has(0, 544, 'i') == 1) || (printf("    there %d, here %d\n", pair_has(1, 544, 0), pair_has(0, 544, 'i')), false));
    printf("  ours, and it lies elsewhere by now: it stands there once\n");
    PAIR(pair_put(0, 545, 'i'));
    engine_sync();
    WAIT(pair_mail_of(me_, 545), 20);
    pair_id(0, 545, is);
    atomic_store(&store_unsure, true);
    pair_brings(me_, other_, is, 545, 645, "e", "i", false);
    shown_ = model_email(other_, "#645", "shown"); // it stands there from the first moment on
    shown_->subject = xstrdup("Letter 545");
    WAIT(pair_has(1, 545, 'e') == 1, 20);
    o = pair_op(OP_BOXES, other_, "#645"); op_id(o, &o->add, &o->n_add, other_, "t"); op_id(o, &o->remove, &o->n_remove, other_, "e"); engine_push(o);
    WAIT(pair_has(1, 545, 't') == 1, 20);
    for (int i = 0; i < 4; i++) engine_sync(), wait_ms(700); // and with the changes it is heard of from there
    CHECK(listed(other_, 545) == 1 || (printf("    %d times in the list\n", listed(other_, 545)), false));
    atomic_store(&store_unsure, false);
    WAIT(pair_quiet(), 40);
    for (int k = 0; k < 2; k++) {
        const int n = 551 + k, t = 651 + 10 * k;
        char ref[3][16];
        for (int i = 0; i < 3; i++) snprintf(ref[i], sizeof ref[i], "#%d", t + i);
        printf(k ? "  brought, trashed there and brought back: after a start it does not stand there any more, though it is not deleted yet\n" : "  by way of three: after a start it has the star that it got at the first\n");
        pthread_mutex_lock(&P.mu);
        pair_put(0, n, 'i');
        P.busy = "Email/import", P.who = 1, P.busy_n = 0, P.busy_said = 0;
        pthread_mutex_unlock(&P.mu);
        engine_sync();
        WAIT(pair_mail_of(me_, n), 20);
        pair_id(0, n, is);
        pair_brings(me_, other_, is, n, t + 5, "t", "i", true); // a copy that waits keeps the old one there, and the order that brings it
        WAIT(PAIR(P.busy_said) >= 3, 40);
        PAIR(P.busy = NULL);
        pair_brings(me_, other_, is, n, t, "e", "i", false);
        WAIT(pair_has(1, n, 'e') == 1, 20);
        if (k) { o = pair_op(OP_BOXES, other_, ref[0]); op_id(o, &o->add, &o->n_add, other_, "t"); op_id(o, &o->remove, &o->n_remove, other_, "e"); engine_push(o); WAIT(pair_has(1, n, 't') >= 1 && !pair_has(1, n, 'e'), 20); }
        else { o = pair_op(OP_KEYWORDS, other_, ref[0]); op_word(o, &o->add, &o->n_add, "$flagged"); engine_push(o); WAIT(pair_star(1, n), 20); }
        wait_ms(300);
        if (k) {
            PAIR(P.mute_set = 2); // the one that is deleted there stays on the way
            pair_brings(other_, me_, ref[0], n, t + 1, "e", "t", false);
            WAIT(pair_has(0, n, 'e') == 1, 20);
            wait_ms(1500);
            PAIR(P.down = true);
        } else {
            PAIR(P.down = true);
            pair_brings(other_, me_, ref[0], n, t + 1, "e", "e", false);
            pair_brings(me_, other_, ref[1], n, t + 2, "e", "e", false);
            wait_ms(200);
        }
        memset(&copied, 0, sizeof copied);
        again();
        WAIT(pair_mail_of(k ? me_ : other_, n), 10);
        wait_ms(1000);
        const int copies = copied.n; // that of the copy that waits
        if (k) CHECK((listed(other_, n) == copies && listed(me_, n) == 1) || (printf("    there %d times, of them copies %d, here %d\n", listed(other_, n), copies, listed(me_, n)), false));
        else {
            bool star_ = false;
            for (int i = 0; i < M.emails.n; i++) star_ |= M.emails.v[i] && M.emails.v[i]->account == other_ && str_eq(M.emails.v[i]->jid, ref[2]) && M.emails.v[i]->flags & F_STAR;
            CHECK(star_);
        }
        PAIR((P.down = false, P.mute_set = 0));
        engine_sync();
        WAIT(pair_quiet(), 120);
    }
    printf("  of an order about two letters nobody knows one: the other one is moved all the same\n");
    PAIR(pair_put(0, 555, 'i'));
    engine_sync();
    WAIT(pair_mail_of(me_, 555), 20);
    pair_id(0, 555, is);
    M.failed = 0;
    o = pair_op(OP_BOXES, me_, "#99999"); op_id(o, &o->jids, &o->n, me_, is); op_id(o, &o->add, &o->n_add, me_, "e"); op_id(o, &o->remove, &o->n_remove, me_, "i"); engine_push(o);
    WAIT(M.failed && pair_quiet(), 30);
    CHECK((M.failed == 1 && pair_has(0, 555, 'e') == 1) || (printf("    told %d times, moved %d\n", M.failed, pair_has(0, 555, 'e')), false));
    M.failed = 0;
    printf("  the run ends after the order and before its mark is off: the next one takes it off\n");
    PAIR((pair_put(0, 560, 'i'), P.mute_set = 2));
    engine_sync();
    WAIT(pair_mail_of(me_, 560), 20);
    pair_id(0, 560, is);
    pair_brings(me_, other_, is, 560, 670, "e", "i", false);
    WAIT(pair_has(1, 560, 'e') == 1 && !pair_has(0, 560, 0) && !engine_pending(), 40);
    wait_ms(1000);
    CHECK(pair_marks(1, 560, NULL) == 1);
    again();
    PAIR(P.mute_set = 0);
    engine_sync();
    WAIT(pair_quiet() && !pair_marks(1, 560, NULL), 20);
    CHECK(pair_has(1, 560, 'e') == 1);
    printf("  a power cut has brought the order back, and the note is there as well: the mark stays until it is over\n");
    PAIR(pair_put(0, 561, 'i'));
    engine_sync();
    WAIT(pair_mail_of(me_, 561), 20);
    pair_id(0, 561, is);
    atomic_store(&store_unsure, true); // so the order does not end
    pair_brings(me_, other_, is, 561, 671, "e", "i", false);
    WAIT(pair_has(1, 561, 'e') == 1, 20);
    char note_[80], bears[48] = "";
    CHECK(pair_marks(1, 561, bears) == 1);
    pair_id(1, 561, is);
    snprintf(note_, sizeof note_, "op-over/%d/%s", other_, is);
    jmap_db_put(jmap_ops_db(), note_, bears, strlen(bears));
    again();
    for (int i = 0; i < 6; i++) engine_sync(), wait_ms(600);
    CHECK(pair_marks(1, 561, NULL) == 1 && pair_has(0, 561, 'i') == 1);
    atomic_store(&store_unsure, false);
    WAIT(pair_quiet() && !pair_marks(1, 561, NULL) && !pair_has(0, 561, 0) && !jmap_db_has(jmap_ops_db(), note_), 60); // the note goes when the answer has come, a moment after the mark
    CHECK(pair_has(1, 561, 'e') == 1);
    for (int k = 0; k < 2; k++) {
        const int n = 570 + k;
        printf(k ? "  taken back, and our own store is lost: the order says what letter that was, and it goes\n" : "  taken back, and the server does not delete it: then the mark comes off at least\n");
        PAIR(pair_put(0, n, 'i'));
        engine_sync();
        WAIT(pair_mail_of(me_, n), 20);
        pair_id(0, n, is);
        atomic_store(&store_unsure, true); // so the order does not end
        pair_brings(me_, other_, is, n, 680 + k, "e", "i", false);
        WAIT(pair_has(1, n, 'e') == 1, 20);
        wait_ms(1500);
        PAIR((P.keeps = !k, P.down = true));
        called_off(680 + k);
        wait_ms(300);
        M.failed = 0;
        if (k) {
            char lost_[1200];
            snprintf(lost_, sizeof lost_, "op-known/%d", other_);
            jmap_db_del(jmap_ops_db(), lost_); // and what had vouched for it
            snprintf(lost_, sizeof lost_, "%s/mail-%d.log", dir_data(), other_);
            engine_stop(); model_clear(); loop_step(0);
            CHECK(!unlink(lost_));
            engine_start();
        } else again();
        atomic_store(&store_unsure, false);
        PAIR(P.down = false);
        engine_sync();
        WAIT(!pair_marks(1, n, NULL) && pair_quiet(), 60);
        wait_ms(1000);
        CHECK((pair_has(1, n, 0) == !k && pair_has(0, n, 'i') == 1) || (printf("    there %d, here %d, %s\n", pair_has(1, n, 0), pair_has(0, n, 0), M.refused), false));
        PAIR(P.keeps = false);
    }
    M.failed = 0;
    printf("  another letter has its name, and is as long: what was meant for the one that never came is not done to it\n");
    PAIR(pair_put(1, 5008, 'e')->named = 5007);
    engine_sync();
    WAIT(pair_mail_of(other_, 5008) && pair_quiet(), 20);
    M.failed = 0;
    PAIR(P.down = true);
    pair_brings(me_, other_, "p998", 5007, 640, "e", "i", false);
    o = pair_op(OP_KEYWORDS, other_, "#640"); op_word(o, &o->add, &o->n_add, "$flagged"); engine_push(o);
    PAIR(P.down = false);
    engine_sync();
    WAIT(M.failed && pair_quiet(), 40);
    CHECK(!pair_star(1, 5008));
    printf("  a copy that is there, and nobody has heard of it: after a start it stands there once\n");
    PAIR(pair_put(1, 541, 'e'));
    engine_sync();
    WAIT(pair_mail_of(other_, 541) && pair_quiet(), 20);
    pair_id(1, 541, is);
    atomic_store(&store_unsure, true); // the order does not end
    pair_brings(other_, me_, is, 541, 641, "i", "e", true);
    WAIT(pair_has(0, 541, 'i') == 1, 20);
    wait_ms(1500);
    PAIR(P.down = true);
    char key_[60];
    snprintf(key_, sizeof key_, "op-ref/%d/#641", me_);
    wait_ms(200);
    jmap_db_del(jmap_ops_db(), key_); // and a power cut has taken which one it is
    memset(&copied, 0, sizeof copied);
    again();
    atomic_store(&store_unsure, false);
    WAIT(pair_mail_of(other_, 541), 10);
    wait_ms(1000);
    int there_ = 0;
    for (int i = 0; i < M.emails.n; i++) there_ += M.emails.v[i] && M.emails.v[i]->account == me_ && str_eq(M.emails.v[i]->subject, "Letter 541");
    CHECK(there_ == 1 || (printf("    %d times in the list\n", there_), false));
    PAIR(P.down = false);
    engine_sync();
    WAIT(pair_quiet() && pair_has(0, 541, 'i') == 1, 60);
    printf("  it lies elsewhere than the person saw it, and the line goes just then: it is shown where it lies all the same\n");
    pthread_mutex_lock(&P.mu);
    pair_put(0, 542, 'e'), pair_put(0, 543, 'e');
    P.busy = "Email/set", P.who = 0, P.busy_n = 543, P.busy_said = 0;
    pthread_mutex_unlock(&P.mu);
    engine_sync();
    WAIT(pair_mail_of(me_, 542) && pair_mail_of(me_, 543), 20);
    pair_id(0, 543, is), pair_id(0, 542, two);
    o = pair_op(OP_KEYWORDS, me_, is); op_word(o, &o->add, &o->n_add, "$flagged"); engine_push(o);
    WAIT(PAIR(P.busy_said) >= 1, 20);
    o = pair_op(OP_BOXES, me_, is); op_id(o, &o->jids, &o->n, me_, two); op_id(o, &o->add, &o->n_add, me_, "t"); op_id(o, &o->remove, &o->n_remove, me_, "e"); engine_push(o); // both into the trash: not where somebody else has put it elsewhere meanwhile
    pthread_mutex_lock(&P.mu);
    for (int i = 0; i < P.of[0].n; i++) if (P.of[0].v[i].n == 542) P.of[0].v[i].box = 'i', P.of[0].v[i].changed = ++P.of[0].state;
    pthread_mutex_unlock(&P.mu);
    for (int i = 0; i < 4; i++) engine_sync(), wait_ms(500);
    PAIR((P.busy = NULL, P.busy_n = 0, P.at_set = line_goes, P.at_who = 0, P.at_move = true)); // with the answer about the other one, and before this one is read again
    WAIT(PAIR(P.down), 60);
    wait_ms(500);
    PAIR((P.watch = two, P.reads = 0, P.down = false));
    engine_sync();
    WAIT(pair_quiet(), 40);
    wait_ms(2500);
    CHECK(PAIR(P.reads) > 0);
    PAIR(P.watch = NULL);
    CHECK((pair_has(0, 542, 'i') == 1 && pair_shown(me_, 542, "i")) || (printf("    in the Inbox there %d, here %d; here in the Trash %d\n", pair_has(0, 542, 'i'), pair_shown(me_, 542, "i"), pair_shown(me_, 542, "t")), false));
    printf("  a server that refuses a keyword it does not know gets the letter without\n");
    PAIR((pair_put(0, 503, 'i'), P.strict = true));
    engine_sync();
    WAIT(pair_mail_of(me_, 503), 20);
    pair_id(0, 503, is);
    pair_brings(me_, other_, is, 503, 607, "e", "i", false);
    WAIT(pair_has(1, 503, 'e') == 1 && !pair_has(0, 503, 0) && pair_quiet(), 60);
    CHECK(!M.failed);
    PAIR(P.strict = false);
    M.failed = 0;
    printf("  a refusal that is not worth a word, and the order it is about\n"); // under the address sanitizer: it was let go of while it was still read
    no_word = true;
    PAIR(P.full[1] = true);
    pair_brings(me_, other_, "p1", 1, 610, "e", "i", false);
    WAIT(M.failed == 1 && !engine_pending(), 20);
    no_word = false;
    PAIR(P.full[1] = false);
    printf("  marks that it gets on the way are there after a start, too\n");
    PAIR(P.down = true);
    o = op_new(OP_BRING, other_);
    op_id(o, &o->add, &o->n_add, other_, "e"); op_moves(o, me_, "p2");
    char text[300], json[300];
    pair_text(2, text);
    snprintf(json, sizeof json, "{\"mid\":\"n2@x.ge\",\"subject\":\"Letter 2\",\"size\":%zu,\"date\":1709618828,\"boxes\":[],\"on\":[\"$flagged\"],\"off\":[]}", strlen(text));
    o->temp = 611, o->copy = true, o->json = xstrdup(json);
    engine_push(o);
    snprintf(json, sizeof json, "{\"mid\":\"n3@x.ge\",\"subject\":\"Letter 3\",\"size\":%zu,\"date\":1709618828,\"boxes\":[\"i\"],\"on\":[\"$flagged\"],\"off\":[]}", strlen(text));
    o = op_new(OP_BRING, other_);
    op_id(o, &o->add, &o->n_add, other_, "e"); op_moves(o, me_, "p3");
    o->temp = 612, o->json = xstrdup(json);
    engine_push(o);
    wait_ms(300);
    memset(&copied, 0, sizeof copied);
    again();
    WAIT(copied.n && pair_mail_of(other_, 3), 10);
    CHECK(copied.star && str_eq(copied.jid, "#611") && pair_mail_of(other_, 3)->flags & F_STAR);
    PAIR(P.down = false);
    engine_sync();
    WAIT(pair_quiet() && pair_star(1, 2) && pair_star(1, 3), 60);
    printf("  what is about two letters waits for the one, and then nothing goes past it for the other\n");
    pthread_mutex_lock(&P.mu);
    P.busy = "Email/set", P.who = 0, P.busy_n = 4;
    pthread_mutex_unlock(&P.mu);
    pair_id(0, 4, is), pair_id(0, 5, two);
    o = pair_op(OP_BOXES, me_, is); op_id(o, &o->add, &o->n_add, me_, "e"); op_id(o, &o->remove, &o->n_remove, me_, "i"); engine_push(o);
    WAIT(PAIR(P.busy_said) >= 7, 120); // it has stepped aside
    o = pair_op(OP_KEYWORDS, me_, is); op_id(o, &o->jids, &o->n, me_, two); op_word(o, &o->add, &o->n_add, "$flagged"); engine_push(o);
    o = pair_op(OP_KEYWORDS, me_, two); op_word(o, &o->remove, &o->n_remove, "$flagged"); engine_push(o);
    pair_id(0, 6, is);
    o = pair_op(OP_KEYWORDS, me_, is); op_word(o, &o->add, &o->n_add, "$flagged"); engine_push(o); // about another one
    WAIT(pair_star(0, 6) && engine_pending() == 3, 20);
    PAIR(P.busy = NULL);
    WAIT(pair_quiet(), 300);
    CHECK((pair_star(0, 4) && !pair_star(0, 5) && pair_has(0, 4, 'e') == 1) || (printf("    star of the first %d, of the second %d\n", pair_star(0, 4), pair_star(0, 5)), false));
    for (int k = 0; k < 2; k++) {
        printf("  a star whose line broke is set after it was taken away: %s\n", k ? "the server does not look at ifInState, and it is said" : "the server looks at ifInState");
        const int n = 510 + k;
        PAIR((pair_put(0, n, 'i'), P.ignores = k));
        engine_sync();
        WAIT(pair_mail_of(me_, n), 20);
        pair_id(0, n, is);
        M.said = 0;
        PAIR(P.tardy = true);
        o = pair_op(OP_KEYWORDS, me_, is); op_word(o, &o->add, &o->n_add, "$flagged"); engine_push(o);
        WAIT(pair_star(0, n) && pair_quiet(), 40);
        o = pair_op(OP_KEYWORDS, me_, is); op_word(o, &o->remove, &o->n_remove, "$flagged"); engine_push(o);
        WAIT(!pair_star(0, n) && pair_quiet(), 20);
        wait_ms(1500);
        PAIR(P.go = true);
        for (int i = 0; i < 4; i++) engine_sync(), wait_ms(700);
        CHECK((pair_star(0, n) == k && M.said == k && (!k || strstr(account_get(me_)->error, "has changed back"))) || (printf("    star %d, said %d times\n", pair_star(0, n), M.said), false));
    }
    PAIR(P.ignores = false);
    printf("  our own copy is not on the disk for certain: no order is forgotten, and no old letter deleted\n");
    atomic_store(&store_unsure, true);
    pair_id(0, 7, is);
    o = pair_op(OP_KEYWORDS, me_, is); op_word(o, &o->add, &o->n_add, "$flagged"); engine_push(o);
    WAIT(pair_star(0, 7) && !engine_pending(), 20); // for the person it is done
    pair_id(0, 8, is);
    pair_brings(me_, other_, is, 8, 613, "e", "i", false);
    WAIT(pair_has(1, 8, 'e') == 1, 20);
    wait_ms(4000);
    CHECK(pair_has(0, 8, 'i') == 1);
    PAIR(P.down = true);
    again();
    WAIT(pair_mail_of(other_, 8), 10);
    CHECK(engine_pending() == 2 || (printf("    %d orders are left on the disk\n", engine_pending()), false));
    atomic_store(&store_unsure, false);
    PAIR(P.down = false);
    engine_sync();
    WAIT(pair_quiet() && !pair_has(0, 8, 0) && pair_has(1, 8, 'e') == 1 && pair_star(0, 7), 60);
    engine_stop(); model_clear();
    printf(bad ? "%d wrong\n" : "worse: good\n", bad);
    return bad != 0;
}
static void power_cut(void) { // of what was written into local.log and is not certain it leaves the last, and takes all before it
    PAIR(P.down = true); // nor does anything more reach the server
    writes_are(0);
    engine_stop(); model_clear(); loop_step(0);
    writes_are(-1);
    PAIR(P.down = false);
    atomic_store(&log_slow, 0);
    atomic_store(&mail_slow, 0);
    char path[1100];
    snprintf(path, sizeof path, "%s/local.log", dir_data());
    const int fd = open(path, O_WRONLY);
    static const char none[8192];
    enum { HEAD_ = 28 }; // as where a sector ends behind it: with the head gone as well, nothing after it would be read either, and the order would still stand
    for (int i = 0; i + 1 < n_loose; i++) CHECK(loose_[i].n > HEAD_ && loose_[i].n <= sizeof none && syscall(SYS_pwrite64, fd, none, loose_[i].n - HEAD_, loose_[i].at + HEAD_) == (long)loose_[i].n - HEAD_);
    close(fd);
    n_loose = 0;
}
static bool order_kept(int account, u64 k) { char key[60]; snprintf(key, sizeof key, "op/%d/%llu", account, (unsigned long long)k); return jmap_db_has(jmap_ops_db(), key); }
static u64 order_last(void) { Buf b = {0}; const u64 k = jmap_db_get(jmap_ops_db(), "op-last", &b) ? strtoull(b.p, NULL, 10) : 0; buf_free(&b); return k; }
static void orders_over(int account, u64 k, int most) { for (const double end = now_s() + most; now_s() < end && (order_kept(account, k) || !jmap_db_kept(jmap_ops_db()));) usleep(500); CHECK(!order_kept(account, k)); } // the window stands still, so that nothing else is written
static int across(void) {
    extern atomic_int jmap_poll, jmap_busy, jmap_linger;
    char is[20] = "";
    Op *o;
    jmap_poll = 1;
    pthread_mutex_lock(&P.mu);
    for (int i = 1; i <= 9; i++) pair_put(0, i, 'i');
    pair_put(1, 6, 'e'); // the very same one lies there already
    pthread_mutex_unlock(&P.mu);
    engine_start();
    me_ = engine_add_account("me@x.ge", "Me", "https://pair.x.ge/session", "me", "pw", false);
    other_ = engine_add_account("other@x.ge", "Other", "https://pair.x.ge/session", "other", "pw", false);
    WAIT(pair_quiet() && pair_mail_of(me_, 9), 20);
    printf("  a star that waits under the letter's first name, and its Undo that knows the real one (5027510)\n");
    PAIR(P.hold = true);
    pair_brings(me_, other_, "p1", 1, 700, "e", "i", false);
    WAIT(PAIR(P.held) && M.made_temp == 700, 20); // it is there, and our own store has it not yet
    snprintf(is, sizeof is, "%.19s", M.made_jid);
    o = pair_op(OP_KEYWORDS, other_, "#700"); op_word(o, &o->add, &o->n_add, "$flagged"); engine_push(o);
    o = pair_op(OP_KEYWORDS, other_, is); op_word(o, &o->remove, &o->n_remove, "$flagged"); engine_push(o);
    PAIR(P.hold = false);
    WAIT(pair_quiet() && pair_has(1, 1, 'e') == 1 && !pair_has(0, 1, 0), 40);
    CHECK(!pair_star(1, 1));
    printf("  the old one stays, for it lies elsewhere than the person saw it: it is shown again (5102806)\n");
    PAIR(P.refuses = 1);
    M.failed = 0;
    o = pair_op(OP_BOXES, me_, "p2"); op_id(o, &o->add, &o->n_add, me_, "e"); op_id(o, &o->remove, &o->n_remove, me_, "i"); engine_push(o);
    jmap_linger = 400; // the old account is through with it before the new one has said that its order is over
    pair_brings(me_, other_, "p2", 2, 701, "e", "e", false);
    model_email_gone(me_, "p2"); // the interface has let go of it
    WAIT(pair_quiet() && pair_has(1, 2, 'e') == 1, 40);
    WAIT(pair_shown(me_, 2, "i"), 10);
    jmap_linger = 0;
    CHECK(M.failed == 1 && pair_has(0, 2, 'i') == 1);
    printf("  a copy that was ordered before a restart is shown there, and only once\n");
    PAIR(P.down = true);
    pair_brings(me_, other_, "p3", 3, 702, "e", "", true);
    o = pair_op(OP_KEYWORDS, other_, "#702"); op_word(o, &o->add, &o->n_add, "$flagged"); engine_push(o);
    wait_ms(300);
    memset(&copied, 0, sizeof copied);
    again();
    WAIT(copied.n && pair_mail_of(me_, 3), 10);
    wait_ms(500);
    CHECK(copied.n == 1 && copied.account == other_ && str_eq(copied.jid, "#702") && copied.star);
    PAIR(P.down = false);
    engine_sync();
    WAIT(pair_quiet() && pair_has(1, 3, 'e') == 1 && pair_has(0, 3, 'i') == 1 && pair_star(1, 3), 60);
    printf("  what was refused is told until a window has said it, over a restart as well\n");
    PAIR(P.full[1] = true);
    nobody_reads = true;
    M.failed = 0;
    pair_brings(me_, other_, "p4", 4, 703, "e", "i", false);
    WAIT(M.failed == 1 && !engine_pending(), 20);
    wait_ms(300);
    again();
    WAIT(M.failed == 1 && pair_quiet(), 20); // counted anew
    CHECK(strstr(M.refused, "mailbox is full"));
    again();
    WAIT(M.failed == 1 && pair_quiet(), 20);
    engine_told(other_, &refused_as, 1); // all but this one: there were too many to be shown
    again();
    WAIT(M.failed == 1 && pair_quiet(), 20);
    nobody_reads = false;
    engine_told(other_, NULL, 0);
    again();
    WAIT(pair_quiet(), 20);
    wait_ms(500);
    CHECK(!M.failed && pair_has(0, 4, 'i') == 1 && !pair_has(1, 4, 0) && pair_shown(me_, 4, "i"));
    PAIR(P.full[1] = false);
    printf("  the same letter lay there: it stays, whoever takes the moved one back\n");
    pair_brings(me_, other_, "p6", 6, 704, "e", "i", false);
    pair_brings(other_, me_, "#704", 6, 705, "i", "e", false); // before anybody could know
    WAIT(pair_quiet() && pair_has(0, 6, 0) == 1, 60);
    wait_ms(1500);
    WAIT(pair_quiet(), 20);
    CHECK((pair_has(1, 6, 'e') == 1 && pair_has(0, 6, 'i') == 1) || (printf("    %d there, %d here\n", pair_has(1, 6, 'e'), pair_has(0, 6, 'i')), false));
    printf("  the order says that it was tried long ago, for the disk was slow before it went and a power cut took the rest: the server may still be at it, and no second one is made\n");
    extern atomic_int jmap_settle;
    const int settle = atomic_exchange(&jmap_settle, 4); // twice that for a letter that moves
    PAIR(P.down = true);
    pair_id(0, 5, is);
    pair_brings(me_, other_, is, 5, 706, "e", "i", false);
    wait_ms(300);
    Buf last = {0}, was = {0}, now = {0};
    char key[60] = "";
    if (jmap_db_get(jmap_ops_db(), "op-last", &last)) snprintf(key, sizeof key, "op/%d/%.20s", other_, last.p);
    CHECK(jmap_db_get(jmap_ops_db(), key, &was));
    const char *tried = was.p ? strstr(was.p, "\"tried\":false") : NULL, *at = was.p ? strstr(was.p, "\"triedAt\":0") : NULL;
    CHECK(tried && at && tried < at);
    if (tried && at) buf_fmt(&now, "%.*s\"tried\":true%.*s\"triedAt\":%lld%s", (int)(tried - was.p), was.p, (int)(at - tried - 13), tried + 13, (long long)time(NULL) - 60, at + 11), jmap_db_put(jmap_ops_db(), key, now.p, now.n), jmap_db_commit(jmap_ops_db(), true);
    writes_are(0); // the run that ends now writes nothing more over it
    engine_stop(); model_clear(); loop_step(0);
    writes_are(-1);
    PAIR(P.down = false);
    engine_start();
    WAIT(account_get(other_) && account_get(other_)->state == ACC_OK && pair_mail_of(other_, 5), 20);
    wait_ms(3000);
    CHECK(!pair_has(1, 5, 0));
    pthread_mutex_lock(&P.mu); // and now it is carried out
    snprintf(pair_put(1, 5, 'e')->mark, 48, "$fosta-came-%llx", strtoull(last.p ? last.p : "0", NULL, 10));
    pthread_mutex_unlock(&P.mu);
    WAIT(pair_quiet() && !pair_has(0, 5, 0) && !pair_marks(1, 5, NULL), 40);
    CHECK(pair_has(1, 5, 'e') == 1 || (printf("    it lies there %d times\n", pair_has(1, 5, 'e')), false));
    buf_free(&last); buf_free(&was); buf_free(&now);
    jmap_settle = settle;
    for (int k = 0; k < 2; k++) {
        printf("  a power cut leaves that the order is over, and takes what was written just before it: %s\n", k ? "a copy" : "a letter that moves");
        const int n = 14 + k, temp = 710 + k;
        char order[60] = "", ref[16];
        Buf at_end = {0};
        PAIR((pair_put(0, n, 'i'), true));
        engine_sync();
        WAIT(pair_quiet() && pair_mail_of(me_, n), 20);
        pair_id(0, n, is);
        M.failed = 0;
        pair_brings(me_, other_, is, n, temp, "e", k ? "" : "i", k);
        if (jmap_db_get(jmap_ops_db(), "op-last", &at_end)) snprintf(order, sizeof order, "op/%d/%.20s", other_, at_end.p);
        buf_free(&at_end);
        CHECK(jmap_db_has(jmap_ops_db(), order));
        snprintf(ref, sizeof ref, "#%d", temp);
        o = pair_op(OP_KEYWORDS, other_, ref); op_word(o, &o->add, &o->n_add, "$flagged"); engine_push(o);
        WAIT(pair_has(1, n, 'e') == 1, 20);
        atomic_store(&log_slow, 500);
        for (double end = now_s() + 20; now_s() < end && (jmap_db_has(jmap_ops_db(), order) || !jmap_db_kept(jmap_ops_db()));) usleep(500); // the window stands still, so that nothing else is written
        CHECK(!jmap_db_has(jmap_ops_db(), order));
        power_cut();
        engine_start();
        WAIT(account_get(other_) && account_get(other_)->state == ACC_OK && pair_quiet() && !pair_marks(1, n, NULL) && pair_star(1, n), 30);
        CHECK((!pair_marks(1, n, NULL) && pair_star(1, n) && !M.failed && pair_has(1, n, 'e') == 1 && pair_has(0, n, 'i') == k) || (printf("    marks %d, star %d, told %d: %s\n", pair_marks(1, n, NULL), pair_star(1, n), M.failed, M.refused), false));
    }
    jmap_settle = 1;
    printf("  a letter is deleted there before the order that brought it is over, and a power cut leaves only that the deletion is: it does not come once more\n");
    PAIR((pair_put(0, 18, 'i'), true));
    engine_sync();
    WAIT(pair_quiet() && pair_mail_of(me_, 18), 20);
    pair_id(0, 18, is);
    atomic_store(&store_unsure, true); // so the order does not end
    pair_brings(me_, other_, is, 18, 718, "e", "i", false);
    WAIT(pair_has(1, 18, 'e') == 1, 20);
    wait_ms(1000);
    const u64 brings = order_last();
    PAIR(P.mute_set = 1);
    atomic_store(&store_unsure, false);
    atomic_store(&mail_slow, 800);
    o = pair_op(OP_DESTROY, other_, "#718"); op_id(o, &o->remove, &o->n_remove, other_, "e"); engine_push(o);
    const u64 deletes = order_last();
    WAIT(!pair_has(1, 18, 0), 20);
    atomic_store(&log_slow, 2000);
    usleep(100000);
    char is9[20] = "";
    pair_id(0, 9, is9);
    o = pair_op(OP_KEYWORDS, me_, is9); op_word(o, &o->add, &o->n_add, "$flagged"); engine_push(o); // something else is written down in between
    orders_over(other_, deletes, 20);
    CHECK(order_kept(other_, brings));
    power_cut();
    PAIR(P.mute_set = 0);
    engine_start();
    WAIT(account_get(other_) && account_get(other_)->state == ACC_OK && pair_quiet(), 30);
    wait_ms(4000);
    WAIT(pair_quiet(), 30);
    CHECK((!pair_has(1, 18, 0) && !pair_has(0, 18, 0)) || (printf("    here %d, there %d\n", pair_has(0, 18, 0), pair_has(1, 18, 0)), false));
    printf("  only the order knows the letter, and that server has made it four bytes longer: it is no other mailbox for that\n");
    PAIR((pair_put(0, 16, 'i'), P.odd = 16, true));
    engine_sync();
    WAIT(pair_quiet() && pair_mail_of(me_, 16), 20);
    pair_id(0, 16, is);
    M.failed = 0;
    PAIR(P.down = true);
    {
        char text[300], json[300], ref[16] = "#716", name[60];
        pair_text(16, text);
        o = op_new(OP_BRING, other_);
        op_id(o, &o->add, &o->n_add, other_, "e");
        op_moves(o, me_, is);
        snprintf(json, sizeof json, "{\"subject\":\"Letter 16\",\"size\":%zu,\"date\":1709618828,\"boxes\":[\"i\"],\"on\":[],\"off\":[]}", strlen(text));
        o->temp = 716, o->json = xstrdup(json);
        engine_push(o);
        Buf last_ = {0}, was_ = {0}, now_ = {0};
        if (jmap_db_get(jmap_ops_db(), "op-last", &last_)) snprintf(name, sizeof name, "op/%d/%.20s", other_, last_.p);
        o = pair_op(OP_KEYWORDS, other_, ref); op_word(o, &o->add, &o->n_add, "$flagged"); engine_push(o);
        wait_ms(300);
        CHECK(jmap_db_get(jmap_ops_db(), name, &was_));
        const char *yet = was_.p ? strstr(was_.p, "\"tried\":false") : NULL;
        CHECK(yet);
        if (yet) buf_fmt(&now_, "%.*s\"tried\":true%s", (int)(yet - was_.p), was_.p, yet + 13), jmap_db_put(jmap_ops_db(), name, now_.p, now_.n);
        pthread_mutex_lock(&P.mu); // it has got there
        PairMail *there = pair_put(1, 16, 'e');
        snprintf(there->mark, 48, "$fosta-came-%llx", strtoull(last_.p ? last_.p : "0", NULL, 10));
        snprintf(is, sizeof is, "p%d", there->id);
        pthread_mutex_unlock(&P.mu);
        snprintf(name, sizeof name, "op-ref/%d/%s", other_, ref), snprintf(json, sizeof json, "%lld %s", (long long)time(NULL), is);
        jmap_db_put(jmap_ops_db(), name, json, strlen(json)); // and that is all that is known of it
        jmap_db_commit(jmap_ops_db(), true);
        buf_free(&last_); buf_free(&was_); buf_free(&now_);
    }
    writes_are(0);
    engine_stop(); model_clear(); loop_step(0);
    writes_are(-1);
    PAIR(P.down = false);
    engine_start();
    WAIT(account_get(other_) && account_get(other_)->state == ACC_OK && pair_quiet() && pair_star(1, 16) && !pair_marks(1, 16, NULL), 40);
    CHECK((!M.failed && pair_has(1, 16, 'e') == 1 && !pair_has(0, 16, 0) && pair_star(1, 16)) || (printf("    told %d times: %s; there %d, here %d, star %d\n", M.failed, M.refused, pair_has(1, 16, 'e'), pair_has(0, 16, 0), pair_star(1, 16)), false));
    jmap_settle = settle;
    printf("  a star that was set before our own store had the letter does not come back when it is taken away, though the disk is full\n");
    PAIR((pair_put(0, 12, 'i'), true));
    engine_sync();
    WAIT(pair_quiet() && pair_mail_of(me_, 12), 20);
    pair_id(0, 12, is);
    M.made_temp = 0;
    PAIR((P.hold = true, P.held = false));
    pair_brings(me_, other_, is, 12, 707, "e", "i", false);
    WAIT(PAIR(P.held) && M.made_temp == 707, 20);
    snprintf(is, sizeof is, "%.19s", M.made_jid);
    o = pair_op(OP_KEYWORDS, other_, is); op_word(o, &o->add, &o->n_add, "$flagged"); engine_push(o);
    PAIR((P.at_set = disk_fills, P.at_who = 1, P.hold = false)); // the star is done first, and then the letter is read, for which there is no room any more
    WAIT(pair_star(1, 12) && pair_mail_of(other_, 12) && pair_mail_of(other_, 12)->flags & F_STAR, 30);
    wait_ms(300);
    o = pair_op(OP_KEYWORDS, other_, is); op_word(o, &o->remove, &o->n_remove, "$flagged"); engine_push(o);
    WAIT(!pair_star(1, 12), 20);
    for (int i = 0; i < 3; i++) engine_sync(), wait_ms(500);
    CHECK(atomic_load(&no_space) && pair_mail_of(other_, 12) && !(pair_mail_of(other_, 12)->flags & F_STAR));
    atomic_store(&no_space, false);
    engine_sync();
    WAIT(pair_quiet() && !pair_has(0, 12, 0) && !pair_marks(1, 12, NULL), 60);
    CHECK(pair_has(1, 12, 'e') == 1 && !(pair_mail_of(other_, 12)->flags & F_STAR));
    printf("  a copy that was refused is not counted any more; and whoever asks for older letters hears that there are none\n");
    Mailbox *shelf = box_get(model_box_id(other_, "e"));
    const int total = shelf->total;
    PAIR(P.full[1] = true);
    M.failed = 0;
    pair_id(0, 9, is);
    shelf->total++; // as it is shown at once
    pair_brings(me_, other_, is, 9, 708, "e", "", true);
    WAIT(M.failed == 1 && shelf->total == total, 20);
    CHECK(shelf->total == total || (printf("    it counts %d, and not %d\n", shelf->total, total), false));
    PAIR(P.full[1] = false);
    WAIT(pair_quiet(), 20);
    for (int k = 0; k < 2; k++) { // the list is told, or it would ask in each frame
        none_older = 0;
        engine_older(other_, k ? NULL : "e");
        WAIT(none_older == 1, 10);
    }
    printf("  busy for longer than six tries: nothing is given up, and the others do not wait\n");
    M.failed = 0;
    pair_id(0, 7, is);
    pthread_mutex_lock(&P.mu);
    P.busy = "Email/set", P.who = 0, P.busy_n = 7;
    pthread_mutex_unlock(&P.mu);
    o = pair_op(OP_KEYWORDS, me_, is); op_word(o, &o->add, &o->n_add, "$flagged"); engine_push(o);
    wait_ms(1200); // it is the first
    char is8[20] = "";
    pair_id(0, 8, is8);
    o = pair_op(OP_KEYWORDS, me_, is8); op_word(o, &o->add, &o->n_add, "$flagged"); engine_push(o);
    o = pair_op(OP_BOXES, me_, is); op_id(o, &o->add, &o->n_add, me_, "e"); op_id(o, &o->remove, &o->n_remove, me_, "i"); engine_push(o); // about the same letter: that one waits behind it
    WAIT(pair_star(0, 8) && engine_pending() == 2, 90);
    CHECK((!M.failed && engine_pending() == 2 && PAIR(P.busy_said) >= 6 && !pair_star(0, 7) && pair_has(0, 7, 'i') == 1) || (printf("    failed %d (%s), %d wait, busy %d\n", M.failed, M.refused, engine_pending(), P.busy_said), false));
    PAIR(P.busy = NULL);
    WAIT(pair_quiet(), 90);
    CHECK(!M.failed && pair_star(0, 7) && pair_has(0, 7, 'e') == 1);
    printf("  nor is a mailbox that it was too busy to make, by order or on the way\n");
    for (int k = 0; k < 2; k++) { // a new one, or the archive, for the first letter that goes there
        pthread_mutex_lock(&P.mu);
        P.busy = "Mailbox/get", P.busy_n = 0, P.busy_said = 0, P.boxes = 0;
        pthread_mutex_unlock(&P.mu);
        if (!k) { o = op_new(OP_BOX_NEW, me_); o->name = xstrdup("New"); o->temp = 800; }
        else { pair_id(0, 9, is); o = pair_op(OP_BOXES, me_, is); op_id(o, &o->add, &o->n_add, me_, "#archive"); op_id(o, &o->remove, &o->n_remove, me_, "i"); }
        engine_push(o);
        WAIT(PAIR(P.busy_said) >= 3, 30); // the look before it: whether there is one
        PAIR((P.busy_said = 0, P.busy = "Mailbox/set"));
        WAIT(PAIR(P.busy_said) >= 2, 60); // and the making
        PAIR(P.busy = NULL);
        WAIT(pair_quiet() && PAIR(P.boxes) == 1, 60);
        CHECK(!M.failed && (!k || pair_has(0, 9, 'm') == 1));
    }
    printf("  an answer that is none is not taken for a yes: a false, another account, not a word about what was asked\n");
    jmap_settle = 1;
    for (int k = 0; k < COUNT(LIES); k++) {
        pthread_mutex_lock(&P.mu);
        const int n = 20 + k;
        pair_put(0, n, 'i');
        P.lie = "Email/set", P.how = k, P.lies = 2;
        pthread_mutex_unlock(&P.mu);
        engine_sync();
        WAIT(pair_mail_of(me_, n), 20);
        pair_id(0, n, is);
        o = pair_op(OP_KEYWORDS, me_, is); op_word(o, &o->add, &o->n_add, "$flagged"); engine_push(o);
        WAIT(pair_quiet() && !PAIR(P.lies), 30);
        CHECK((!M.failed && pair_star(0, n)) || (printf("    lie %d: failed %d (%s), star %d\n", k, M.failed, M.refused, pair_star(0, n)), false));
        PAIR((P.lie = "Email/import", P.lies = 2)); // and the old one is not deleted on such a word
        pair_brings(me_, other_, is, n, 900 + k, "e", "i", false);
        WAIT(!PAIR(P.lies), 60);
        CHECK(pair_has(0, n, 'i') == 1);
        WAIT(pair_quiet() && pair_has(1, n, 'e') == 1 && !pair_has(0, n, 0), 90);
        CHECK(!M.failed || (printf("    lie %d, moving: %s\n", k, M.refused), false));
    }
    jmap_settle = settle;
    printf("  and what it can never do is given up in the end, and said\n");
    jmap_busy = 4;
    PAIR((P.busy_n = 7, P.busy = "Email/set"));
    pair_id(0, 7, is);
    o = pair_op(OP_KEYWORDS, me_, is); op_word(o, &o->remove, &o->n_remove, "$flagged"); engine_push(o);
    wait_ms(1200);
    o = pair_op(OP_KEYWORDS, me_, is8); op_word(o, &o->remove, &o->n_remove, "$flagged"); engine_push(o);
    WAIT(M.failed == 1 && !engine_pending(), 120);
    CHECK(!pair_star(0, 8) && pair_star(0, 7) && strstr(M.refused, "serverUnavailable"));
    engine_stop(); model_clear();
    printf(bad ? "%d wrong\n" : "across: good\n", bad);
    return bad != 0;
}

#ifndef WALKS
#define WALKS false
#endif
// A server that closes the connection after every answer: nothing can be tied to it, so each order says of itself that it is only for the one that was looked at (ifInState), and what cannot say
// so waits. Each kind of order twice: the server is the one that it was; and just when the order arrives another one stands there, which gives the same names to other things
static void shares_told(const Shares *s, const char *err, void *user) { snprintf(user, 200, "%s", err ? err : s && s->n ? "done" : "nobody"); }
static bool c_settled(void) { const Account *a = account_get(id); return a && a->state == ACC_OK && a->sync >= 1; }
static bool bar_says(const char *what) { const Account *a = account_get(id); for (int i = 0; a && i < a->says.n; i++) if (strstr(a->says.v[i].text, what)) return true; return false; } // what the bar of the window is going to show
static char *account_says(void) { const Account *a = account_get(id); return a && a->error ? a->error : ""; }
typedef enum { K_STAR, K_MOVE, K_DELETE, K_DRAFT, K_SEND, K_UNSEND, K_BOX, K_BOX_NEW, K_EVENT, K_CARD, K_SHARE, K_IMPORT, K_ALL } Kind;
static const char *const KIND_NAMES[] = {"star", "move", "delete", "draft", "sending", "undo of a sending", "mailbox", "new mailbox", "event", "contact", "share", "import"};
static char shared_[200];
static void c_order(Kind k, int temp) {
    Op *o = NULL;
    switch (k) {
    case K_STAR: o = on_mail(OP_KEYWORDS, "e1"); op_word(o, &o->add, &o->n_add, "$flagged"); break;
    case K_MOVE: o = on_mail(OP_BOXES, "e2"); op_id(o, &o->add, &o->n_add, id, "b"); op_id(o, &o->remove, &o->n_remove, id, "inbox"); break;
    case K_DELETE: o = on_mail(OP_DESTROY, "e3"); op_id(o, &o->remove, &o->n_remove, id, "inbox"); break;
    case K_DRAFT: {
        Draft *d = xcalloc(1, sizeof *d);
        d->id = temp; d->account = id; d->subject = xstrdup("A draft"); d->text = xstrdup("words"); d->plain = true;
        o = op_new(OP_DRAFT, id); o->draft = d; o->temp = temp;
        break;
    }
    case K_SEND: post(temp, "Goes out", "you@x.ge", NULL, false); return;
    case K_UNSEND: unsend(temp); return;
    case K_BOX: o = op_new(OP_BOX_SET, id); op_id(o, &o->jids, &o->n, id, "b"); o->json = xstrdup("{\"name\":\"Called so\"}"); break;
    case K_BOX_NEW: o = op_new(OP_BOX_NEW, id); o->name = xstrdup("A new one"); o->temp = temp; break;
    case K_EVENT: o = op_new(OP_PUT, id); o->kind = xstrdup("CalendarEvent"); o->json = xstrdup("{\"title\":\"Changed\"}"); op_id(o, &o->jids, &o->n, id, "v1"); break;
    case K_CARD: o = op_new(OP_PUT, id); o->kind = xstrdup("ContactCard"); o->json = xstrdup("{\"name\":{\"full\":\"Changed\"}}"); op_id(o, &o->jids, &o->n, id, "c1"); break;
    case K_SHARE: {
        Arena arena = {0};
        Principal *who = principal_read(json_parse(&arena, "{\"p2\":true}", 11)->child, LEARNED_LISTED);
        for (int i = 0; i < cal_count(); i++) if (cal_at(i)->account == id) share_give(SHARE_CALENDAR, cal_at(i)->id, who, SHARE_WRITE, shares_told, shared_);
        principal_drop(who);
        arena_free(&arena);
        return;
    }
    case K_IMPORT: import_push("comes", false, ""); return;
    case K_ALL: return;
    }
    engine_push(o);
}
static bool c_imported(int server) { for (int i = 0; i < C.s[server].n; i++) if (strstr(C.s[server].t[i].json, "\"blobId\":\"up")) return true; return false; } // under S.mu
static bool c_done(Kind k, int server) { // under S.mu
    switch (k) {
    case K_STAR: return c_has(server, "Email", "e1", "$flagged");
    case K_MOVE: return c_has(server, "Email", "e2", "\"b\":true");
    case K_DELETE: return !c_find(&C.s[server], "Email", "e3");
    case K_DRAFT: for (int i = 0; i < C.s[server].n; i++) if (!C.s[server].t[i].dead && strstr(C.s[server].t[i].json, "A draft")) return true; return false;
    case K_SEND: { int n = 0; for (const char *g = C.given[server]; (g = strstr(g, "Goes out")); g++) n++; CHECK(n <= 1); return n; }
    case K_UNSEND: for (int i = 0; i < C.s[server].n; i++) if (strstr(C.s[server].t[i].json, "\"undoStatus\":\"canceled\"")) return true; return false;
    case K_BOX: return c_has(server, "Mailbox", "b", "Called so");
    case K_BOX_NEW: for (int i = 0; i < C.s[server].n; i++) if (strstr(C.s[server].t[i].json, "A new one")) return true; return false;
    case K_EVENT: return c_has(server, "CalendarEvent", "v1", "Changed");
    case K_CARD: return c_has(server, "ContactCard", "c1", "Changed");
    case K_SHARE: return c_has(server, "Calendar", "home", "\"mayWriteAll\":true,\"mayWriteOwn\":true,\"mayDelete\":false") || c_has(server, "Calendar", "home", "\"p2\":{\"mayReadFreeBusy\"");
    case K_IMPORT: return c_imported(server);
    case K_ALL: return false;
    }
    return false;
}
static void closing(void) {
    extern atomic_int jmap_pause;
    jmap_pause = 1;
    enum { KEEPS, CLOSES, IGNORES };
    for (int mode = KEEPS; mode <= IGNORES; mode++) for (int swap = 0; swap < (mode == KEEPS ? 3 : 2); swap++) for (Kind k = 0; k < K_ALL; k++) { // swap 2: before the letter of an import has gone up
        if (swap == 2 && k != K_IMPORT) continue;
        const bool ignores = mode == IGNORES;
        static int temp = 20000;
        temp++;
        LOCKED((C.on = true, C.closes = mode != KEEPS && !(ignores && k == K_UNSEND), c_fill(), 0)); // where nothing can be sent the server closes only once the letter lies there
        C.ignores = ignores ? "Email EmailSubmission Identity Mailbox CalendarEvent Calendar ContactCard AddressBook" : "EmailSubmission Identity"; // as James does; else the two that Stalwart does not heed
        memset(&imp, 0, sizeof imp);
        *shared_ = 0;
        M.failed = M.sent_ok = M.sent_bad = in_doubt = 0; *M.why = 0;
        id = engine_add_account("me@x.ge", "Me", "https://api.x.ge/session", "", "pw", false);
        WAIT(c_settled() && by_subject(id, "Ours 1"), 20);
        for (double end = now_s() + 20; now_s() < end;) { // the events and the cards, too
            char *v = engine_object(id, "CalendarEvent", "v1"), *c = engine_object(id, "ContactCard", "c1");
            const bool there_ = v && c;
            free(v); free(c);
            if (there_ && cal_count() && box_role(id, ROLE_DRAFTS)) break;
            wait_ms(50);
        }
        all_quiet();
        if (k == K_UNSEND) {
            after(7200, temp, "For later");
            WAIT(!engine_on_the_way(id, temp) && LOCKED(strstr(C.s[0].t[C.s[0].n - 1].json, "pending") || C.ids) && engine_pending() == 0, 20);
            for (double end = now_s() + 20; now_s() < end; wait_ms(50)) { bool held = false; LOCKED(({ for (int i = 0; i < C.s[0].n; i++) held |= strstr(C.s[0].t[i].json, "pending") != NULL; 0; })); if (held && !engine_on_the_way(id, temp)) break; }
            all_quiet();
            // The other server holds a letter of its own under the same number. That one goes at its time, whatever is called off here. Only where the connection is closed every time and no
            // condition is heeded nobody can prevent it
            if (swap) {
                LOCKED(({ for (int i = 0; i < C.s[0].n; i++) if (str_eq(C.s[0].t[i].type, "EmailSubmission") && !C.s[0].t[i].dead) { char v[200], at[40]; time_iso(at, time(NULL) + 7200); snprintf(v, sizeof v, "{\"id\":\"%s\",\"emailId\":\"strange\",\"undoStatus\":\"pending\",\"sendAt\":\"%s\"}", C.s[0].t[i].id, at); c_put(&C.s[1], "EmailSubmission", C.s[0].t[i].id, v); } 0; }));
                if (mode == CLOSES) C.ignores = "Identity";
            }
            CHECK(engine_take_back(id, temp) == TAKEN);
        }
        const int had = LOCKED(C.requests), without = LOCKED(C.asked_without);
        if (swap) LOCKED(C.swap_at = k == K_SEND ? mode == KEEPS ? "EmailSubmission/set" : "#e" : k == K_UNSEND ? "canceled" : k == K_SHARE ? "Calendar/set" : k == K_IMPORT ? swap == 2 ? "/upload/" : "Email/import" : "/set\"");
        if (k == K_UNSEND && ignores) LOCKED(C.closes = true); // before the order: over a connection that is open and was looked at it may go without a condition, and a quick worker had it gone by then
        c_order(k, temp);
        const bool can = mode == KEEPS || k == K_UNSEND || (k != K_IMPORT && !ignores);
        const double end = now_s() + 20;
        if (can && !swap) while (now_s() < end && !LOCKED(c_done(k, 0))) wait_ms(20);
        else if (can) while (now_s() < end && !(M.failed + M.sent_bad + M.sent_ok + imp.refused || *shared_ || LOCKED(c_done(k, 0) || c_done(k, 1)))) wait_ms(20);
        else while (now_s() < end && !*account_says() && !*shared_) wait_ms(20);
        const int cost = LOCKED(C.requests) - had;
        wait_ms(swap || !can ? 1500 : 300);
        const bool here = LOCKED(c_done(k, 0)), there_ = LOCKED(c_done(k, 1)), new_one = k == K_DRAFT || k == K_SEND || k == K_BOX_NEW;
        // What is only new may go on to the other one, once that has been looked at; what names something of the old one never does
        bool good = LOCKED(C.uploads) == (mode == KEEPS && k == K_IMPORT && swap < 2) && (mode == KEEPS || LOCKED(C.asked_without) == without) && (!there_ || (swap && new_one && !ignores) || (swap && k == K_UNSEND && ignores)) && (!here || !there_);
        if (!can && k == K_SEND) { // while it waits nothing computes: once the worker asked itself without a pause whether its time had come
            struct timespec a_, b_;
            clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &a_);
            const double since = now_s();
            wait_ms(1500);
            clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &b_);
            const double used = (double)(b_.tv_sec - a_.tv_sec) + (double)(b_.tv_nsec - a_.tv_nsec) / 1e9;
            CHECK(used < (now_s() - since) / 4 || (printf("    it computes while the letter waits: %.2f of %.2f s\n", used, now_s() - since), false));
        }
        if (!can) good &= !here && !there_ && (k == K_SHARE ? strstr(shared_, "Nothing was shared") != NULL : strstr(account_says(), "closes the connection") && bar_says("closes the connection"));
        else if (!swap) good &= here && !M.failed && !M.sent_bad;
        else good &= !here && (there_ || M.failed || M.sent_bad || imp.refused || *shared_ || k == K_UNSEND); // the server behind this address has lost the letter, and sends it no more
        CHECK(good || (printf("    %s, %s, %s: done here %d, there %d; told %d, sent %d, back %d %s; %d without a condition, %d files up; it says \"%s\" \"%s\"\n", ignores ? "it takes no condition" : mode ? "it closes" : "it keeps the connection", swap ? "exchanged" : "the same", KIND_NAMES[k], here, there_,
            M.failed, M.sent_ok, M.sent_bad, M.why, LOCKED(C.asked_without) - without, LOCKED(C.uploads), account_says(), shared_), false));
        if (can && !swap) printf("    %s, %s: %d requests\n", mode ? "closes" : "keeps", KIND_NAMES[k], cost);
        if (!can && !swap && k != K_SHARE) { // and when the connections stay open again, what has waited goes, once
            LOCKED(C.closes = false);
            engine_sync();
            for (double till = now_s() + (k == K_IMPORT ? 90 : 20); now_s() < till && !LOCKED(c_done(k, 0));) wait_ms(50);
            WAIT(!*account_says(), 5);
            CHECK((LOCKED(c_done(k, 0)) && !bar_says("closes the connection") && (k == K_IMPORT || !*account_says())) || (printf("    %s, %s: it did not go when the connections stayed; it says %s\n", ignores ? "it takes no condition" : "it closes", KIND_NAMES[k], account_says()), false));
        }
        engine_imports_stop(none_wanted);
        engine_remove_account(id);
        engine_stop(); model_clear(); loop_step(0);
        engine_start();
    }
    // The look comes in pieces. Behind the first ones another server stands there, which has the last of them just as the old one: that one does not vouch for the rest
    LOCKED((C.closes = false, c_fill(), free(c_find(&C.s[1], "ContactCard", "c1")->json), c_find(&C.s[1], "ContactCard", "c1")->json = xstrdup(c_find(&C.s[0], "ContactCard", "c1")->json), 0));
    id = engine_add_account("me@x.ge", "Me", "https://api.x.ge/session", "", "pw", false);
    WAIT(c_settled() && by_subject(id, "Ours 1"), 20);
    for (double end = now_s() + 20; now_s() < end; wait_ms(50)) { char *v = engine_object(id, "CalendarEvent", "v1"), *c = engine_object(id, "ContactCard", "c1"); const bool there_ = v && c; free(v); free(c); if (there_) break; }
    all_quiet();
    M.failed = 0;
    LOCKED(C.down = true);
    c_order(K_EVENT, 1); c_order(K_CARD, 1);
    wait_ms(200);
    LOCKED((C.swap_look = "ContactCard/get\",{\"accountId\":\"A\",\"ids\":[\"c1\"]", C.down = false));
    for (double end = now_s() + 20; now_s() < end && !M.failed && !LOCKED(c_done(K_EVENT, 1));) engine_sync(), wait_ms(50);
    wait_ms(500);
    CHECK((!LOCKED(C.swap_look) && M.failed >= 1 && !LOCKED(c_done(K_EVENT, 1))) || (printf("    in pieces: %s, told %d, the event of the other one %s\n", LOCKED(C.swap_look) ? "it was never exchanged" : "exchanged", M.failed, LOCKED(c_done(K_EVENT, 1)) ? "changed" : "whole"), false));
    // Each piece over its own connection, and the states are the same on both: only the session says that the last one comes from another server. (One that is the same in that, too, is a
    // copy of this very server: see docs/architecture.md)
    engine_sync();
    all_quiet();
    engine_remove_account(id);
    LOCKED((C.front = 0, C.alike = true, c_fill(), free(c_find(&C.s[1], "ContactCard", "c1")->json), c_find(&C.s[1], "ContactCard", "c1")->json = xstrdup(c_find(&C.s[0], "ContactCard", "c1")->json), 0));
    C.ignores = "Identity";
    id = engine_add_account("me@x.ge", "Me", "https://api.x.ge/session", "", "pw", false);
    WAIT(c_settled() && by_subject(id, "Ours 1"), 20);
    for (double end = now_s() + 20; now_s() < end; wait_ms(50)) { char *v = engine_object(id, "CalendarEvent", "v1"), *c = engine_object(id, "ContactCard", "c1"); const bool there_ = v && c; free(v); free(c); if (there_) break; }
    all_quiet();
    M.failed = 0;
    LOCKED((C.down = true, C.closes = true));
    c_order(K_EVENT, 1); c_order(K_CARD, 1);
    wait_ms(200);
    LOCKED((C.skip = 1, C.swap_look = "ContactCard/get\",{\"accountId\":\"A\",\"ids\":[\"c1\"]", C.down = false));
    for (double end = now_s() + 20; now_s() < end && !M.failed && !LOCKED(c_done(K_EVENT, 1));) engine_sync(), wait_ms(50);
    wait_ms(500);
    CHECK((!LOCKED(C.swap_look) && M.failed >= 1 && !LOCKED(c_done(K_EVENT, 1))) || (printf("    in pieces, each over its own connection: %s, told %d, the event of the other one %s\n", LOCKED(C.swap_look) ? "it was never exchanged" : "exchanged", M.failed, LOCKED(c_done(K_EVENT, 1)) ? "changed" : "as it was"), false));
    LOCKED((C.alike = C.closes = false, C.skip = 0));
    // A file of a letter that is being written. It is not "could not be uploaded", which would stop the letter: it waits as it does without a connection, and goes up when the connections stay
    engine_sync();
    all_quiet();
    LOCKED((C.closes = true, C.uploads = 0));
    char *blob_ = NULL;
    free(up_err), up_err = NULL;
    engine_upload(id, "A paper of ours", 15, "text/plain", on_up, &blob_);
    wait_ms(3000);
    CHECK((!up_err && !blob_ && !LOCKED(C.uploads)) || (printf("    a file of a letter: %s, %d went up\n", up_err ? up_err : "nothing said", LOCKED(C.uploads)), false));
    LOCKED(C.closes = false);
    WAIT(blob_, 40);
    CHECK(!up_err && LOCKED(C.uploads) == 1);
    free(blob_);
    // Three times in a row the connection is gone just behind the look, and the next one holds: that was the line, and not a server that closes each. A finished letter goes, which has to go up as a
    // file, and nobody reads that his server closes them
    all_quiet();
    LOCKED(C.breaks = 3);
    {
        Account *said_of = account_get(id);
        free(said_of->error), said_of->error = NULL;
        M.sent_ok = M.sent_bad = 0;
        Draft *f = xcalloc(1, sizeof *f);
        f->id = 29001; f->account = id; f->sign = f->plain = true; f->subject = xstrdup("Finished"); f->text = xstrdup("x");
        vec_push(&f->to, ((Addr){NULL, xstrdup("you@x.ge")}));
        Op *o = op_new(OP_SEND, id);
        o->draft = f; o->temp = 29001;
        o->json = xstrdup("From: me@x.ge\r\nTo: you@x.ge\r\nSubject: Finished\r\nMessage-ID: <finished-closing@x.ge>\r\n\r\nx\r\n");
        engine_push(o);
        bool untrue_ = false;
        for (double end = now_s() + 20; now_s() < end && !M.sent_ok && !M.sent_bad && !untrue_;) wait_ms(20), untrue_ |= strstr(account_says(), "closes the connection") != NULL;
        CHECK((M.sent_ok == 1 && !untrue_ && !LOCKED(C.breaks)) || (printf("    three broken lines: sent %d, back %d %s, says \"%s\", %d of them left\n", M.sent_ok, M.sent_bad, M.why, account_says(), LOCKED(C.breaks)), false));
    }
    // One that does not say that it closes: it is seen by what it does, and the order goes all the same
    all_quiet();
    const int without = LOCKED((C.closes = C.silent = true, S.lines++, C.asked_without)); // over the one that is open and was looked at it may go without a condition
    c_order(K_STAR, 1);
    for (double end = now_s() + 20; now_s() < end && !LOCKED(c_done(K_STAR, 0) || c_done(K_STAR, 1));) wait_ms(20);
    CHECK((LOCKED(c_done(K_STAR, 0) || c_done(K_STAR, 1)) && LOCKED(C.asked_without) == without) || (printf("    it closes and does not say so: done %d, %d without a condition\n", LOCKED(c_done(K_STAR, 0) || c_done(K_STAR, 1)), LOCKED(C.asked_without) - without), false));
    LOCKED(C.silent = false);
    // An order waits, as nothing says that it would reach the right mailbox; and then the server heeds it after all. What was ordered for the same letter afterwards does not overtake it: the star comes off in the end
    all_quiet();
    engine_remove_account(id);
    WAIT(!mail_removing(), 20);
    LOCKED((c_fill(), C.closes = true, S.lines++, C.ignores = "Email", 0));
    id = engine_add_account("me@x.ge", "Me", "https://api.x.ge/session", "", "pw", false); // of a new one nobody knows yet what its server heeds
    WAIT(c_settled() && by_subject(id, "Ours 1"), 20);
    all_quiet();
    for (int off = 0; off < 2; off++) {
        Op *o = op_new(OP_KEYWORDS, id);
        op_id(o, &o->jids, &o->n, id, "e2");
        if (off) op_word(o, &o->remove, &o->n_remove, "$flagged"); else op_word(o, &o->add, &o->n_add, "$flagged");
        engine_push(o);
        if (!off) { WAIT(strstr(account_says(), "closes the connection"), 20); LOCKED(C.ignores = NULL); }
        else CHECK(!IN_TIME(!engine_pending(), 3) && engine_pending() == 2); // both of them wait
    }
    CHECK(IN_TIME(!engine_pending(), 90) && !LOCKED(strstr(c_find(&C.s[C.front], "Email", "e2")->json, "flagged\":true") != NULL));
    LOCKED((C.on = C.closes = false, S.lines++));
}
static struct { int n; bool known; } told_busy;
static void busy_told(const char *email, const Busy *b, int n, bool known, void *user) { (void)email, (void)b, (void)user; told_busy.n = n, told_busy.known = known; }
static void guests_here(void) { // two servers, and on each an "ana" shares a calendar with us: only the one on this server is the guest
    const i64 t = 1930000000;
    static const struct { int id, parent; const char *email; } who[] = {{901, 0, "me@first.example"}, {902, 0, "me@second.example"}, {903, 901, "ana"}, {904, 902, "ana"}, {905, 902, "eka@second.example"}};
    for (int i = 0; i < COUNT(who); i++) {
        model_account(who[i].id, who[i].email)->parent = who[i].parent;
        if (!who[i].parent) continue;
        Calendar *c = model_calendar(who[i].id, "c");
        if (who[i].parent != 902) continue;
        CalEvent *e = model_event(who[i].id, "e");
        e->calendar = c->id, e->start = t, e->end = t + 3600, e->busy = true;
    }
    static const struct { int account; const char *guest; int n; bool known; } ask[] = {
        {901, "ana@first.example", 0, true}, {903, "ana@first.example", 0, true}, {902, "ana@second.example", 1, true}, {904, "ana@second.example", 1, true}, // 903: an event in a calendar that is shared with us
        {902, "ana@elsewhere.example", 0, false}, {901, "eka@second.example", 0, false}, {902, "eka@second.example", 1, true}, {0, "ana@first.example", 0, false}};
    for (int i = 0; i < COUNT(ask); i++) {
        jmap_busy_here(ask[i].account, ask[i].guest, t - 3600, t + 7200, busy_told, NULL);
        CHECK((told_busy.n == ask[i].n && told_busy.known == ask[i].known) || (printf("    %s, asked from %d: %d, %d\n", ask[i].guest, ask[i].account, told_busy.n, told_busy.known), false));
    }
    model_clear();
}
static void availability(void) { // an answer that cannot be read in full is no time to be free
    static const struct { const char *list; bool known; int n; } t[] = {
        {"[{\"utcStart\":\"2031-03-12T10:00:00Z\",\"utcEnd\":\"2031-03-12T11:00:00Z\"}]", true, 1},
        {"[{}]", false, 0}, {"[{\"utcStart\":\"soon\",\"utcEnd\":\"2031-03-12T11:00:00Z\"}]", false, 0}, {"[{\"utcStart\":\"2031-03-12T12:00:00Z\",\"utcEnd\":\"2031-03-12T11:00:00Z\"}]", false, 0}};
    for (int i = 0; i < COUNT(t); i++) {
        Arena a = {0};
        Busy *v;
        int n;
        CHECK(jmap_busy_list(json_parse(&a, t[i].list, strlen(t[i].list)), &v, &n) == t[i].known && (!t[i].known || n == t[i].n));
        free(v);
        arena_free(&a);
    }
}
// Nearly all of the time goes into waiting: for pauses that the engine makes between two tries, for what is looked at once more a while later. So the parts run side by side, each a
// program of its own with a server and an account of its own, and in each the tests one after another, for some go by what those before them have left there. `jmap part4` is one alone
// A new test goes at the end of one of the lines below, before its "break;". One that needs a program of its own (files of its own, its own account) gets a word in main and in OTHERS
enum { PARTS = 10 };
static void one_part(int n) {
    setting_up(); first_sync();
    switch (n) {
    case 1: web_pictures(); at_once(); changes(); trouble(); both_or_neither(); filters(); searches(); box_stays_away(); box_with_letters(); scripts(); send_once(); packed_quote(); sealed_once(); imports_wait(); refused_untold(); busy_letters(); answers_in_order(); sent_late(); break;
    case 2: never_open(); swept(); filed_and_moved(); taken_out(); refused_login(); stolen_server(); locked_keyring(); unlocked_elsewhere(); hanging_keyring(); slept(); very_long(); left_over(); nothing_known(); one_gesture(); certain_after_a_round(); ended_anywhere(); in_several(); break;
    case 3: parts_forgotten(); deleted_later(); stumbles(); versions_left(); doubt_cut(); small_ends(); undone_in_time(); undone_and_cut(); one_look(); any_record_lost(); break;
    case 4: undone_and_refused(); withdrawn_on_the_way(); unsent_in_doubt(); held_and_cut(); held_and_found(); small_server(); limit_lowered(); told_and_ordered(); break;
    case 5: answer_whole(); told_and_killed(); held_not_to_all(); in_one_order(); refused_drafts(); made_unnoted(); sent_elsewhere(); never_deleted(); break;
    case 6: drafts_left(); put_off(); taken_back(); never_again(); notes_of_old(); hidden_calendars(); sharing(); strangers(); gate(); failed_and_unsealed(); full_disk(); again_anywhere(); left_among_drafts(); too_many_notes(); full_and_cut(); break;
    case 7: parts_full_and_cut(); full_and_lost(); full_anywhere(); unnoted(); too_much_uploaded(); rights_gone(); hanging_disk(); break;
    case 8: polling(); comes_in_time(); push_comes_back(); shared_meanwhile(); looked_at(); only_a_calendar(); a_bad_moment(); nobody_to_send(); empty_lists(); break;
    case 9: counted(); answers_to_both(); made_once(); marked(); named(); right_sender(); behind_a_gateway(); never_says(); order_forgotten(); two_accounts(); draft_by_its_mark(); break;
    case 10: by_browser(); token_runs_out(); by_code(); asked_and_gone(); gone_and_not_told(); another_server(); same_or_other(); set_back(); other_servers(); first_looked(); right_server(); imported_and_back(); left_behind(); unclear_answers(); reports(); broken_there(); break;
    }
    engine_remove_account(id);
    engine_stop();
    loop_step(0);
    model_clear();
}
static const char *const OTHERS[] = {"undone", "worse", "across", "files", "uids", "very", "way", "late", "nothing", "closing", "single", "pages", "peers", "list", "lost", "removed", "marks", "beside", "older", "record", "emptied", "onecard", "photos", "cards", "news", "strange", "proved", "availability", "old one", "old two"}; // the long ones first
static struct { const char *self, *dir; atomic_int next; pthread_mutex_t mu; } side = {.mu = PTHREAD_MUTEX_INITIALIZER};
static void *side_run(void *none) {
    for (int i; (i = atomic_fetch_add(&side.next, 1)) < PARTS + COUNT(OTHERS);) {
        char part[20], cmd[900], said[2000];
        snprintf(part, sizeof part, "part%d", i + 1);
        const char *what = i < PARTS ? part : OTHERS[i - PARTS], *old = str_starts(what, "old ") ? what + 4 : NULL; // a store of an earlier version, put there before
        int n = 0;
        if (old) n = snprintf(cmd, sizeof cmd, "mkdir -p %s/%d && cp -r tests/stores/24dec-%s %s/%d/fosta && ", side.dir, i, old, side.dir, i);
        snprintf(cmd + n, sizeof cmd - (size_t)n, "XDG_DATA_HOME=%s/%d XDG_CACHE_HOME=%s/%d/cache exec %s %s 2>&1", side.dir, i, side.dir, i, side.self, what);
        const double t = now_s();
        Buf all = {0}; // what each says stands together
        FILE *f = popen(cmd, "r");
        while (f && fgets(said, sizeof said, f)) buf_str(&all, said);
        const int end = f ? pclose(f) : -1;
        pthread_mutex_lock(&side.mu);
        printf("  %s: %.0f s\n%s", what, now_s() - t, all.n ? all.p : "");
        unmeasured |= WIFEXITED(end) && WEXITSTATUS(end) == 3 && str_eq(what, "way");
        CHECK(!end || (str_eq(what, "way") && unmeasured) || (printf("    %s ended with %d\n", what, end), false));
        pthread_mutex_unlock(&side.mu);
        buf_free(&all);
    }
    return none;
}
static void side_by_side(const char *self, const char *dir) {
    pthread_t t[8]; // so many at once: more need the memory, and end no sooner than the longest one
    const int most = getenv("AT_ONCE") ? CLAMP(atoi(getenv("AT_ONCE")), 1, COUNT(t)) : COUNT(t);
    side.self = self, side.dir = dir;
    int n = 0;
    for (int i = 0; i < most; i++) if (!pthread_create(&t[n], NULL, side_run, NULL)) n++;
    CHECK(n == most);
    if (!n) side_run(NULL);
    while (n) pthread_join(t[--n], NULL);
}
int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IOLBF, 0); // read by the one who has begun this, and all there when it ends in the middle
    extern double jmap_end_wait;
    lo_before = interface_locks;
    jmap_end_wait = INFINITY; // until the run is over, and not 5 seconds: what is done to the files or the server after engine_stop means that. hanging_disk, which is about the 5 seconds, sets its own
    if (argc > 1 && str_eq(argv[1], "availability")) { M.thread = pthread_self(); loop_init(); availability(); guests_here(); printf(bad ? "%d wrong\n" : "availability: good\n", bad); return bad != 0; } // no engine and no files
    availability();
    if (argc > 1 && str_eq(argv[1], "groups")) { M.thread = pthread_self(); loop_init(); groups(); printf(bad ? "%d wrong\n" : "groups: good\n", bad); return bad != 0; }
    if (argc > 1 && str_eq(argv[1], "maps")) { maps(); single_dates(); day_elsewhere(); there_and_back(); printf(bad ? "%d wrong\n" : "maps: good\n", bad); return bad != 0; } // no engine and no files
    extern atomic_int jmap_busy;
    if (argc < 2 || (!str_eq(argv[1], "across") && !str_eq(argv[1], "worse"))) {
        // The patience with a server that says it is busy is a quarter of an hour, and a day where nothing else of the account goes. The older parts ask what comes after it: that an order is given up,
        // is told, and is not done by halves. With the real one each of these would last that quarter of an hour. So it is off there, and on where it is the patience that is asked for: a whole program each,
        // across and worse, and one case of files and of left_behind, which set it themselves
        jmap_busy = 0;
    }
    // These parts work in the folder that they are given, delete accounts and mail there, and are told apart by their name. Begun by hand without one that would be the person's own
    static const char *const GIVEN[] = {"pages", "files", "list", "lost", "marks", "beside", "peers", "photos", "cards", "removed", "single", "old", "across", "worse"};
    for (int i = 0; argc > 1 && i < COUNT(GIVEN); i++) if (str_eq(argv[1], GIVEN[i])) {
        const char *d = getenv("XDG_DATA_HOME"), *c = getenv("XDG_CACHE_HOME");
        if (!d || !c || !str_starts(d, "/tmp/") || !str_starts(c, "/tmp/")) { printf("%s: give it an XDG_DATA_HOME and an XDG_CACHE_HOME of its own under /tmp\n", argv[1]); return 2; }
    }
    if (argc > 1 && str_eq(argv[1], "photos")) { M.thread = pthread_self(); loop_init(); return contact_photos(); }
    if (argc > 1 && str_eq(argv[1], "across")) { M.thread = pthread_self(); loop_init(); return across(); }
    if (argc > 1 && str_eq(argv[1], "worse")) { M.thread = pthread_self(); loop_init(); return across_worse(); }
    if (argc > 1 && str_eq(argv[1], "news")) { M.thread = pthread_self(); loop_init(); return contact_news(); }
    if (argc > 1 && str_eq(argv[1], "cards")) { M.thread = pthread_self(); loop_init(); return cards_apart(); }
    if (argc > 1 && str_eq(argv[1], "pages")) { M.thread = pthread_self(); loop_init(); return by_pages(); }
    if (argc > 1 && str_eq(argv[1], "lost")) { M.thread = pthread_self(); loop_init(); return lost_list(); }
    if (argc > 1 && str_eq(argv[1], "uids")) { M.thread = pthread_self(); loop_init(); return own_uids(); }
    if (argc > 1 && str_eq(argv[1], "single")) { M.thread = pthread_self(); loop_init(); return only_letter(); }
    if (argc > 1 && str_eq(argv[1], "removed")) { M.thread = pthread_self(); loop_init(); return removed_wholly(); }
    if (argc > 1 && str_eq(argv[1], "peers")) { M.thread = pthread_self(); loop_init(); return sealed_peers(); }
    if (argc > 1 && str_eq(argv[1], "list")) { M.thread = pthread_self(); loop_init(); return unread_list(); }
    if (argc > 1 && str_eq(argv[1], "onecard")) { M.thread = pthread_self(); loop_init(); return one_contact(); }
    if (argc > 1 && str_eq(argv[1], "beside")) { M.thread = pthread_self(); loop_init(); return moves_back_beside(); }
    if (argc > 1 && str_eq(argv[1], "marks")) { M.thread = pthread_self(); loop_init(); return marks(); }
    if (argc > 1 && str_eq(argv[1], "files")) { M.thread = pthread_self(); loop_init(); return files_move(); }
    if (argc > 2) { M.thread = pthread_self(); loop_init(); return old_store(argv[2]); }
    char dir[60] = "/tmp/fosta-jmap-XXXXXX", env[100];
    const char *in = getenv("XDG_DATA_HOME");
    // One of those side by side says where. Only a folder that is made here and now: all of it is deleted at the end
    const bool ours = in && str_starts(in, "/tmp/fosta-jmap-") && strlen(in) < sizeof dir && !in[strspn(in, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-/")] && !mkdir(in, 0700);
    if (ours) snprintf(dir, sizeof dir, "%s", in); else if (!mkdtemp(dir)) return 1;
    snprintf(env, sizeof env, "%s/data", dir); setenv("XDG_DATA_HOME", env, 1);
    snprintf(env, sizeof env, "%s/cache", dir); setenv("XDG_CACHE_HOME", env, 1);
    M.thread = pthread_self();
    loop_init();
    extern atomic_int jmap_poll;
    jmap_poll = NEVER;
    if (argc > 1 && str_eq(argv[1], "boxes")) { setting_up(); first_sync(); box_stays_away(); box_with_letters(); engine_stop(); model_clear(); printf(bad ? "%d wrong\n" : "boxes: good\n", bad); return bad != 0; }
    if (argc > 1 && str_eq(argv[1], "web")) { setting_up(); first_sync(); web_pictures(); at_once(); engine_stop(); model_clear(); printf(bad ? "%d wrong\n" : "web: good\n", bad); return bad != 0; }
    if (argc > 1 && str_eq(argv[1], "scripts")) { setting_up(); first_sync(); scripts(); engine_stop(); model_clear(); printf(bad ? "%d wrong\n" : "scripts: good\n", bad); return bad != 0; }
    if (argc > 1 && str_eq(argv[1], "searches")) { setting_up(); first_sync(); filters(); searches(); box_stays_away(); engine_stop(); model_clear(); printf(bad ? "%d wrong\n" : "searches: good\n", bad); return bad != 0; }
    if (argc > 1 && str_eq(argv[1], "imports")) { setting_up(); first_sync(); imports_wait(); engine_stop(); model_clear(); printf(bad ? "%d wrong\n" : "imports: good\n", bad); return bad != 0; }
    if (argc > 1 && str_eq(argv[1], "tokens")) { setting_up(); first_sync(); by_browser(); token_runs_out(); engine_stop(); model_clear(); printf(bad ? "%d wrong\n" : "tokens: good\n", bad); return bad != 0; }
    if (argc > 1 && str_eq(argv[1], "servers")) { setting_up(); first_sync(); other_servers(); first_looked(); engine_stop(); model_clear(); printf(bad ? "%d wrong\n" : "servers: good\n", bad); return bad != 0; }
    if (argc > 1 && str_eq(argv[1], "closing")) { closing(); engine_stop(); model_clear(); printf(bad ? "%d wrong\n" : "closing: good\n", bad); return bad != 0; }
    if (argc > 1 && str_eq(argv[1], "undone")) { setting_up(); first_sync(); many_and_back(201, false, false); many_and_back(450, false, false); many_and_back(450, true, false); many_and_back(201, false, true); many_and_back(450, true, true); engine_stop(); model_clear(); printf(bad ? "%d wrong\n" : "undone: good\n", bad); return bad != 0; } // on its own: it needs more letters than part10 has room for
    if (argc > 1 && str_eq(argv[1], "right")) { setting_up(); first_sync(); right_server(); imported_and_back(); engine_stop(); model_clear(); printf(bad ? "%d wrong\n" : "right: good\n", bad); return bad != 0; }
    if (argc > 1 && str_eq(argv[1], "sharing")) { setting_up(); first_sync(); sharing(); engine_stop(); model_clear(); printf(bad ? "%d wrong\n" : "sharing: good\n", bad); return bad != 0; }
    if (argc > 1 && str_eq(argv[1], "hidden")) { setting_up(); first_sync(); hidden_calendars(); engine_stop(); model_clear(); printf(bad ? "%d wrong\n" : "hidden: good\n", bad); return bad != 0; }
    if (argc > 1 && str_eq(argv[1], "shared")) { setting_up(); first_sync(); only_a_calendar(); engine_stop(); model_clear(); printf(bad ? "%d wrong\n" : "shared: good\n", bad); return bad != 0; }
    if (argc > 1 && str_eq(argv[1], "broken")) { setting_up(); first_sync(); broken_there(); engine_stop(); model_clear(); printf(bad ? "%d wrong\n" : "broken: good\n", bad); return bad != 0; }
    if (argc > 1 && str_eq(argv[1], "reports")) { setting_up(); first_sync(); reports(); engine_stop(); model_clear(); printf(bad ? "%d wrong\n" : "reports: good\n", bad); return bad != 0; }
    if (argc > 1 && str_eq(argv[1], "unclear")) { setting_up(); first_sync(); unclear_answers(); engine_stop(); model_clear(); printf(bad ? "%d wrong\n" : "unclear: good\n", bad); return bad != 0; }
    if (argc > 1 && str_eq(argv[1], "left")) { setting_up(); first_sync(); left_behind(); engine_stop(); model_clear(); printf(bad ? "%d wrong\n" : "left: good\n", bad); return bad != 0; }
    if (argc > 1 && str_eq(argv[1], "gesture")) { setting_up(); first_sync(); both_or_neither(); engine_stop(); model_clear(); printf(bad ? "%d wrong\n" : "gesture: good\n", bad); return bad != 0; }
    if (argc > 1 && str_eq(argv[1], "proved")) { setting_up(); first_sync(); proved(); engine_stop(); model_clear(); printf(bad ? "%d wrong\n" : "proved: good\n", bad); return bad != 0; }
    if (argc > 1 && str_eq(argv[1], "refused")) { setting_up(); first_sync(); refused_drafts(); engine_stop(); model_clear(); printf(bad ? "%d wrong\n" : "refused: good\n", bad); return bad != 0; }
    if (argc > 1 && str_eq(argv[1], "sender")) { setting_up(); first_sync(); right_sender(); engine_stop(); model_clear(); printf(bad ? "%d wrong\n" : "sender: good\n", bad); return bad != 0; }
    if (argc > 1 && str_eq(argv[1], "nothing")) { setting_up(); first_sync(); nothing_known(); lost_and_one_other(); lost_and_exchanged(); engine_stop(); model_clear(); printf(bad ? "%d wrong\n" : "nothing known: good\n", bad); return bad != 0; }
    if (argc > 1 && str_eq(argv[1], "ended")) { setting_up(); first_sync(); for (int i = 0; i < 6; i++) ended_anywhere(); engine_stop(); model_clear(); printf(bad ? "%d wrong\n" : "ended: good\n", bad); return bad != 0; }
    if (argc > 1 && str_eq(argv[1], "packed")) { setting_up(); first_sync(); packed_quote(); engine_stop(); model_clear(); printf(bad ? "%d wrong\n" : "packed: good\n", bad); return bad != 0; }
    if (argc > 1 && str_eq(argv[1], "another")) { setting_up(); first_sync(); gone_and_not_told(); another_server(); same_or_other(); engine_stop(); model_clear(); printf(bad ? "%d wrong\n" : "another: good\n", bad); return bad != 0; }
    if (argc > 1 && str_eq(argv[1], "very")) { setting_up(); first_sync(); very_many_orders(); engine_stop(); model_clear(); printf(bad ? "%d wrong\n" : "very many: good\n", bad); return bad != 0; }
    if (argc > 1 && str_eq(argv[1], "way")) { book_on_its_way(); engine_stop(); model_clear(); printf(bad ? "%d wrong\n" : unmeasured ? "on its way: nothing wrong, and the end of an order NOT MEASURED\n" : "on its way: good\n", bad); return bad ? 1 : unmeasured ? 3 : 0; }
    if (argc > 1 && str_eq(argv[1], "late")) { cards_late(); engine_stop(); model_clear(); printf(bad ? "%d wrong\n" : "late: good\n", bad); return bad != 0; }
    if (argc > 1 && str_eq(argv[1], "never")) { setting_up(); first_sync(); never_deleted(); engine_stop(); model_clear(); printf(bad ? "%d wrong\n" : "never: good\n", bad); return bad != 0; }
    if (argc > 1 && str_eq(argv[1], "putoff")) { setting_up(); first_sync(); put_off(); words(); engine_stop(); model_clear(); printf(bad ? "%d wrong\n" : "put off: good\n", bad); return bad != 0; }
    if (argc > 1 && str_eq(argv[1], "full")) { setting_up(); first_sync(); failed_and_unsealed(); full_disk(); engine_stop(); model_clear(); printf(bad ? "%d wrong\n" : "full: good\n", bad); return bad != 0; }
    if (argc > 1 && str_eq(argv[1], "later")) { setting_up(); first_sync(); made_unnoted(); deleted_later(); sent_elsewhere(); engine_stop(); model_clear(); printf(bad ? "%d wrong\n" : "later: good\n", bad); return bad != 0; }
    if (argc > 1 && str_eq(argv[1], "parts")) { setting_up(); first_sync(); parts_full_and_cut(); engine_stop(); model_clear(); printf(bad ? "%d wrong\n" : "parts: good\n", bad); return bad != 0; }
    if (argc > 1 && str_eq(argv[1], "cutback")) { setting_up(); first_sync(); undone_and_cut(); engine_stop(); model_clear(); printf(bad ? "%d wrong\n" : "cutback: good\n", bad); return bad != 0; }
    if (argc > 1 && str_eq(argv[1], "refuse")) { setting_up(); first_sync(); undone_and_refused(); engine_stop(); model_clear(); printf(bad ? "%d wrong\n" : "refuse: good\n", bad); return bad != 0; }
    if (argc > 1 && str_eq(argv[1], "ontheway")) { setting_up(); first_sync(); withdrawn_on_the_way(); unsent_in_doubt(); engine_stop(); model_clear(); printf(bad ? "%d wrong\n" : "ontheway: good\n", bad); return bad != 0; }
    if (argc > 1 && str_eq(argv[1], "back")) { setting_up(); first_sync(); set_back(); engine_stop(); model_clear(); printf(bad ? "%d wrong\n" : "back: good\n", bad); return bad != 0; }
    if (argc > 1 && str_eq(argv[1], "held")) { setting_up(); first_sync(); held_and_cut(); held_and_found(); engine_stop(); model_clear(); printf(bad ? "%d wrong\n" : "held: good\n", bad); return bad != 0; }
    if (argc > 1 && str_eq(argv[1], "told")) { setting_up(); first_sync(); told_and_ordered(); answer_whole(); engine_stop(); model_clear(); printf(bad ? "%d wrong\n" : "told: good\n", bad); return bad != 0; }
    if (argc > 1 && str_eq(argv[1], "records")) { setting_up(); first_sync(); any_record_lost(); engine_stop(); model_clear(); printf(bad ? "%d wrong\n" : "records: good\n", bad); return bad != 0; }
    if (argc > 1 && str_eq(argv[1], "ends")) { setting_up(); first_sync(); small_ends(); engine_stop(); model_clear(); printf(bad ? "%d wrong\n" : "ends: good\n", bad); return bad != 0; }
    if (argc > 1 && str_eq(argv[1], "last")) { setting_up(); first_sync(); stumbles(); versions_left(); doubt_cut(); engine_stop(); model_clear(); printf(bad ? "%d wrong\n" : "last: good\n", bad); return bad != 0; }
    if (argc > 1 && str_eq(argv[1], "doubt")) { setting_up(); first_sync(); again_anywhere(); full_and_cut(); full_and_lost(); engine_stop(); model_clear(); printf(bad ? "%d wrong\n" : "doubt: good\n", bad); return bad != 0; }
    if (argc > 1 && str_eq(argv[1], "unnoted")) { setting_up(); first_sync(); unnoted(); engine_stop(); model_clear(); printf(bad ? "%d wrong\n" : "unnoted: good\n", bad); return bad != 0; }
    if (argc > 1 && str_eq(argv[1], "cut")) { setting_up(); first_sync(); full_and_cut(); engine_stop(); model_clear(); printf(bad ? "%d wrong\n" : "cut: good\n", bad); return bad != 0; }
    if (argc > 1 && str_eq(argv[1], "nospace")) { setting_up(); first_sync(); full_anywhere(); engine_stop(); model_clear(); printf(bad ? "%d wrong\n" : "nospace: good\n", bad); return bad != 0; }
    if (WALKS || (argc > 1 && str_eq(argv[1], "walk"))) { setting_up(); first_sync(); files_walk(); engine_stop(); model_clear(); printf(bad ? "%d wrong\n" : "walk: good\n", bad); return bad != 0; }
    if (argc > 1 && str_eq(argv[1], "in time")) { setting_up(); first_sync(); undone_in_time(); undone_and_cut(); one_look(); refused_drafts(); engine_stop(); model_clear(); printf(bad ? "%d wrong\n" : "in time: good\n", bad); return bad != 0; }
    if (argc > 1 && str_eq(argv[1], "again")) { setting_up(); first_sync(); one_gesture(); certain_after_a_round(); never_again(); notes_of_old(); engine_stop(); model_clear(); printf(bad ? "%d wrong\n" : "again: good\n", bad); return bad != 0; }
    if (argc > 1 && str_eq(argv[1], "marked")) { setting_up(); first_sync(); marked(); engine_stop(); model_clear(); printf(bad ? "%d wrong\n" : "marked: good\n", bad); return bad != 0; }
    if (argc > 1 && str_eq(argv[1], "record")) { setting_up(); first_sync(); record_of_another(); engine_stop(); model_clear(); printf(bad ? "%d wrong\n" : "record: good\n", bad); return bad != 0; }
    if (argc > 1 && str_eq(argv[1], "emptied")) { setting_up(); first_sync(); emptied(); engine_stop(); model_clear(); printf(bad ? "%d wrong\n" : "emptied: good\n", bad); return bad != 0; }
    if (argc > 1 && str_eq(argv[1], "older")) { setting_up(); first_sync(); older_copy(); copies_of_a_letter(); engine_stop(); model_clear(); printf(bad ? "%d wrong\n" : "older: good\n", bad); return bad != 0; }
    if (argc > 1 && str_eq(argv[1], "killed")) { setting_up(); first_sync(); told_and_killed(); held_not_to_all(); in_one_order(); engine_stop(); model_clear(); printf(bad ? "%d wrong\n" : "killed: good\n", bad); return bad != 0; }
    if (argc > 1 && str_eq(argv[1], "empty")) { setting_up(); first_sync(); empty_lists(); engine_stop(); model_clear(); printf(bad ? "%d wrong\n" : "empty: good\n", bad); return bad != 0; }
    if (argc > 1 && str_eq(argv[1], "strange")) { setting_up(); first_sync(); strange_servers(); engine_stop(); model_clear(); printf(bad ? "%d wrong\n" : "strange: good\n", bad); return bad != 0; }
    if (argc > 1 && str_eq(argv[1], "small")) { setting_up(); first_sync(); small_server(); limit_lowered(); engine_stop(); model_clear(); printf(bad ? "%d wrong\n" : "small: good\n", bad); return bad != 0; }
    if (argc > 1 && str_eq(argv[1], "joined")) { setting_up(); first_sync(); answers_to_both(); engine_stop(); model_clear(); printf(bad ? "%d wrong\n" : "joined: good\n", bad); return bad != 0; }
    if (argc > 1 && str_eq(argv[1], "proofs")) { setting_up(); first_sync(); behind_a_gateway(); never_says(); order_forgotten(); two_accounts(); draft_by_its_mark(); engine_stop(); model_clear(); printf(bad ? "%d wrong\n" : "proofs: good\n", bad); return bad != 0; }
    if (argc > 1 && str_eq(argv[1], "answers")) { setting_up(); first_sync(); answers_in_order(); engine_stop(); model_clear(); printf(bad ? "%d wrong\n" : "answers: good\n", bad); return bad != 0; }
    if (argc > 1 && str_eq(argv[1], "several")) { setting_up(); first_sync(); ended_anywhere(); in_several(); engine_stop(); model_clear(); printf(bad ? "%d wrong\n" : "several: good\n", bad); return bad != 0; }
    if (argc > 1 && str_starts(argv[1], "part") && atoi(argv[1] + 4) > 0) one_part(atoi(argv[1] + 4));
    else {
        demo(); maps(); single_dates(); day_elsewhere(); there_and_back(); groups(); words(); results();
        side_by_side(argv[0], dir);
    }
    free(S.last);
    snprintf(env, sizeof env, "rm -rf %s", dir);
    if (system(env)) bad++;
    if (bad) printf("%d wrong\n", bad); else if (unmeasured) printf("%s: nothing wrong, and the end of an order NOT MEASURED\n", argc > 1 ? argv[1] : "jmap"); else printf("%s: good\n", argc > 1 ? argv[1] : "jmap");
    return bad != 0;
}
