#include "mail/store.h"
#include "base/loop.h"
#include "crypto/crypto.h"
#include "sys/sys.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

// ── The key ─────────────────────────────────────────────────────
// One master key; every file has its own, derived with the salt in its header.
// Asking for it can take minutes, when the keyring wants its password first. So the
// one who asks holds ask_lock, and the answer lies under key_lock, which nobody holds for long.
static pthread_mutex_t key_lock = PTHREAD_MUTEX_INITIALIZER, ask_lock = PTHREAD_MUTEX_INITIALIZER;
static bool have_master, key_lost, key_full, key_file, key_unsure; // unsure: a new one could not be brought to the disk for certain, though it may be read back
// Tests of single modules bring only secret_get
extern __attribute__((weak)) char *secret_read(const char *account, const char *kind, SecretStatus *status);
extern __attribute__((weak)) const char *secret_why(void);
extern __attribute__((weak)) bool secret_full(void);
extern __attribute__((weak)) bool secret_file_shut(void);
extern __attribute__((weak)) void secret_del(const char *account, const char *kind);
static u8 master[32];

// ── Secrets, without being stuck in the question ────────────────
// The call runs in a thread nobody waits for any longer than they want to
typedef struct { atomic_int refs; pthread_mutex_t mu; pthread_cond_t cv; bool done, ok, full, file; char *account, *kind, *value; const void *dirs; SecretStatus st; char why[768]; } Question; // dirs: see dirs_stay
static void question_drop(Question *q) {
    if (atomic_fetch_sub(&q->refs, 1) > 1) return;
    if (q->value) wipe(q->value, strlen(q->value));
    free(q->account); free(q->kind); free(q->value);
    pthread_mutex_destroy(&q->mu);
    pthread_cond_destroy(&q->cv);
    free(q);
}
static atomic_int saves;
bool jmap_secret_saving(void) { return atomic_load(&saves) > 0; }
void jmap_secret_coming(bool on) { atomic_fetch_add(&saves, on ? 1 : -1); }
typedef enum { ASK_READ, ASK_SAVE, ASK_DELETE, ASK_MAKE } Asking; // make: a key, if there is none; the answer is the one that stands then
static void question_ask(Question *q, Asking what) {
    char *got = NULL;
    SecretStatus st = SECRET_LATER;
    bool ok;
    if (what == ASK_SAVE) ok = secret_set(q->account, q->kind, q->value);
    else if (what == ASK_MAKE) ok = secret_make ? secret_make(q->account, q->kind, q->value, &got) : secret_set(q->account, q->kind, q->value) && (got = secret_get(q->account, q->kind)) && str_eq(got, q->value);
    else if (what == ASK_DELETE) { if (secret_del) secret_del(q->account, q->kind); ok = true; }
    else {
        got = secret_read ? secret_read(q->account, q->kind, &st) : secret_get(q->account, q->kind);
        if ((ok = got)) st = SECRET_READ;
        else if (!secret_read) st = SECRET_ABSENT;
    }
    pthread_mutex_lock(&q->mu);
    if (what == ASK_MAKE) wipe(q->value, strlen(q->value)), free(q->value);
    if (what == ASK_READ || what == ASK_MAKE) q->value = got;
    q->ok = ok;
    q->st = st;
    q->full = !ok && secret_full && secret_full();
    q->file = !ok && secret_file_shut && secret_file_shut();
    snprintf(q->why, sizeof q->why, "%s", ok || !secret_why ? "" : secret_why());
    q->done = true;
    pthread_cond_signal(&q->cv);
    pthread_mutex_unlock(&q->mu);
    if (what == ASK_SAVE || what == ASK_MAKE) atomic_fetch_sub(&saves, 1);
}
static void *question_run(Question *q, Asking what) { dirs_stay(q->dirs); question_ask(q, what); question_drop(q); return NULL; }
static void *question_read(void *q) { return question_run(q, ASK_READ); }
static void *question_save(void *q) { return question_run(q, ASK_SAVE); }
static void *question_make(void *q) { return question_run(q, ASK_MAKE); }
static void *question_delete(void *q) { return question_run(q, ASK_DELETE); }
static bool question(Asking what, const char *account, const char *kind, const char *value, char **got, SecretStatus *st, char why[768], bool *full, const atomic_bool *stop) { // *full: the disk. What of the file is known stays in key_file
    Question *q = xcalloc(1, sizeof *q);
    atomic_init(&q->refs, 2);
    pthread_mutex_init(&q->mu, NULL);
    pthread_cond_init(&q->cv, NULL);
    q->account = xstrdup(account); q->kind = xstrdup(kind); q->value = value ? xstrdup(value) : NULL;
    q->st = SECRET_LATER;
    q->dirs = dirs_here();
    pthread_t t;
    if (what == ASK_SAVE || what == ASK_MAKE) atomic_fetch_add(&saves, 1);
    if (!stop || pthread_create(&t, NULL, what == ASK_SAVE ? question_save : what == ASK_MAKE ? question_make : what == ASK_DELETE ? question_delete : question_read, q)) { question_ask(q, what); question_drop(q); }
    else pthread_detach(t);
    pthread_mutex_lock(&q->mu);
    while (!q->done && !atomic_load(stop)) {
        struct timespec until;
        clock_gettime(CLOCK_REALTIME, &until);
        until.tv_nsec += 50000000;
        if (until.tv_nsec >= 1000000000) { until.tv_nsec -= 1000000000; until.tv_sec++; }
        pthread_cond_timedwait(&q->cv, &q->mu, &until);
    }
    bool ok = q->done && q->ok;
    if (got) { *got = ok ? q->value : NULL; if (ok) q->value = NULL; }
    if (st) *st = q->done ? q->st : SECRET_LATER;
    if (why) snprintf(why, 768, "%s", q->why);
    if (full) *full = q->done && q->full;
    const bool file = q->done && q->file;
    pthread_mutex_unlock(&q->mu);
    question_drop(q);
    if (!strcmp(account, "cache")) { pthread_mutex_lock(&key_lock); key_file = file; pthread_mutex_unlock(&key_lock); }
    return ok;
}
char *jmap_secret_read(const char *account, const char *kind, SecretStatus *st, char why[768], const atomic_bool *stop) {
    char *v;
    question(ASK_READ, account, kind, NULL, &v, st, why, NULL, stop);
    return v;
}
bool jmap_secret_save(const char *account, const char *kind, const char *value, char why[768], const atomic_bool *stop) {
    return question(ASK_SAVE, account, kind, value, NULL, NULL, why, NULL, stop);
}
void jmap_secret_delete(const char *account, const char *kind, const atomic_bool *stop) { question(ASK_DELETE, account, kind, NULL, NULL, NULL, NULL, NULL, stop); }
static bool ask_begin(const atomic_bool *stop) { // false: told to stop while somebody else was asking
    while (pthread_mutex_trylock(&ask_lock)) {
        if (stop && atomic_load(stop)) return false;
        nanosleep(&(struct timespec){0, 20000000}, NULL);
    }
    return true;
}

static const char *check_path(char out[1100]) { snprintf(out, 1100, "%s/key.check", dir_data()); return out; }
static void check_value(const u8 key[32], u8 out[32]) { hmac(256, key, 32, "fosta key check", 15, out); }
static bool any_file(const char *dir, const char *suffix) {
    DIR *d = opendir(dir);
    bool any = false;
    for (struct dirent *e; d && !any && (e = readdir(d));) any = *e->d_name != '.' && str_ends(e->d_name, suffix);
    if (d) closedir(d);
    return any;
}
bool jmap_anything_kept(void) { // under a key that must exist then
    char p[1100];
    snprintf(p, sizeof p, "%s/out", dir_data());
    return !access(check_path((char[1100]){0}), F_OK) || any_file(dir_data(), ".log") || any_file(p, "");
}
static void key_is(const u8 key[32]) {
    pthread_mutex_lock(&key_lock);
    memcpy(master, key, 32);
    have_master = true;
    pthread_mutex_unlock(&key_lock);
}
static bool new_key(const atomic_bool *stop) { // only counts when it can be read back: files under a lost key are lost
    u8 key[32], check[32];
    char p[1100], *back = NULL;
    bool full = false;
    Buf text = {.p = xmalloc(64), .cap = 64};
    random_bytes(key, 32);
    base64_encode(key, 32, false, &text);
    bool ok = question(ASK_MAKE, "cache", "key", text.p, &back, NULL, NULL, &full, stop) && back;
    text.n = 0;
    ok = ok && strlen(back) < 60 && base64_decode(back, strlen(back), &text) && text.n == 32;
    if (ok) memcpy(key, text.p, 32); // ours, or that of another process
    if (back) wipe(back, strlen(back));
    free(back);
    wipe(text.p, text.cap);
    buf_free(&text);
    if (ok) {
        check_value(key, check);
        write_file(check_path(p), check, 16, 0600);
        key_is(key);
    }
    pthread_mutex_lock(&key_lock);
    key_full = full;
    key_unsure = !ok;
    pthread_mutex_unlock(&key_lock);
    wipe(key, 32);
    return ok;
}
// NULL from the keyring can mean "no such key" or "not now": it is locked, or does
// not answer. Whatever was written tells them apart: then there was a key, and a
// new one is made only when the person wants to start afresh. ask_lock is held
static void ask_master(const atomic_bool *stop) {
    SecretStatus st;
    char *old = jmap_secret_read("cache", "key", &st, NULL, stop), p[1100];
    if (stop && atomic_load(stop)) { if (old) wipe(old, strlen(old)); free(old); return; }
    Buf raw = {.p = xmalloc(128), .cap = 128}, check = {0};
    bool kept = jmap_anything_kept(), odd = old, full = false; // full: the keyring is open, and only the disk has no room (678)
    if (old && strlen(old) < 100 && base64_decode(old, strlen(old), &raw) && raw.n == 32) {
        u8 want[32];
        check_value((const u8 *)raw.p, want);
        bool known = read_file(check_path(p), &check) && check.n == 16;
        odd = known && memcmp(check.p, want, 16);
        if (!known && (key_unsure || !kept) && !question(ASK_SAVE, "cache", "key", old, NULL, NULL, NULL, &full, stop)) log_msg("store: the new key is not on the disk for certain, nothing is sealed with it"); // before its first use it is brought there once more: the run that made it may have been killed between the renaming and the sync of the folder, and only a power cut would show that (612). key_unsure: only whoever holds ask_lock writes it
        else if (!known || !memcmp(check.p, want, 16)) {
            key_unsure = false;
            if (!known) write_file(p, want, 16, 0600);
            key_is((const u8 *)raw.p);
        } else log_msg("store: the keyring has another key than the one our files were written with");
    } else if (st == SECRET_ABSENT && !kept) new_key(stop); // else what stands there is no key of ours, or nobody can tell: nothing takes its place
    pthread_mutex_lock(&key_lock);
    if (st != SECRET_ABSENT) key_full = full;
    key_lost = secret_read && (odd || (st == SECRET_ABSENT && kept)); // odd: one stands there that is no key, or not ours
    if (!have_master) log_msg("store: no key: nothing is read or written");
    pthread_mutex_unlock(&key_lock);
    wipe(raw.p, raw.cap);
    buf_free(&raw);
    buf_free(&check);
    if (old) wipe(old, strlen(old));
    free(old);
}
static pthread_mutex_t early_lock = PTHREAD_MUTEX_INITIALIZER; // of the box, see "Before the key is there"
static atomic_bool box_taken; // by this run. Until then what is done to files goes into it as well, or its older word on them would come after the newer one
static void early_publish(void);
static bool names_sure(const char *dir);
static bool load_master(const atomic_bool *stop) {
    if (jmap_key_known()) return true;
    if (!ask_begin(stop)) return false;
    if (!jmap_key_known()) {
        ask_master(stop);
        if (jmap_key_known()) early_publish();
    }
    pthread_mutex_unlock(&ask_lock);
    return jmap_key_known();
}
bool jmap_key_lost(void) {
    pthread_mutex_lock(&key_lock);
    bool lost = !have_master && key_lost;
    pthread_mutex_unlock(&key_lock);
    return lost;
}
bool jmap_key_full(void) {
    pthread_mutex_lock(&key_lock);
    bool full = !have_master && key_full;
    pthread_mutex_unlock(&key_lock);
    return full;
}
bool jmap_key_file(void) {
    pthread_mutex_lock(&key_lock);
    bool file = !have_master && key_file;
    pthread_mutex_unlock(&key_lock);
    return file;
}
bool jmap_key_known(void) {
    pthread_mutex_lock(&key_lock);
    bool ok = have_master;
    pthread_mutex_unlock(&key_lock);
    return ok;
}
static bool box_looked; // early_whole. Under early_lock
void jmap_key_forget(void) { // for tests: as at the start of the program
    pthread_mutex_lock(&early_lock);
    box_looked = false;
    pthread_mutex_unlock(&early_lock);
    pthread_mutex_lock(&key_lock);
    wipe(master, 32);
    have_master = false;
    pthread_mutex_unlock(&key_lock);
    atomic_store(&box_taken, false);
}
static void set_aside(const char *path) { // never over an earlier one
    Buf b = {0};
    for (int i = 0; i < 1000; i++) {
        b.n = 0;
        buf_fmt(&b, "%s.unreadable-%lld-%d", path, (long long)time(NULL), i);
        if (access(b.p, F_OK)) { if (rename(path, b.p)) log_msg("store: cannot set aside %s: %s", path, strerror(errno)); break; }
    }
    buf_free(&b);
}
bool jmap_key_afresh(const atomic_bool *stop) {
    if (load_master(stop)) return true; // there it is after all
    SecretStatus st; // or nobody can tell: then there will be no new one either, and nothing is set aside for it
    char *there = jmap_secret_read("cache", "key", &st, NULL, stop);
    Buf raw = {.secret = true};
    const bool odd = there && !(strlen(there) < 100 && base64_decode(there, strlen(there), &raw) && raw.n == 32);
    buf_free(&raw);
    if (there) wipe(there, strlen(there));
    free(there);
    if (odd) jmap_secret_delete("cache", "key", stop);
    switch (st) {
    case SECRET_LATER: return false;
    case SECRET_READ: case SECRET_ABSENT: break;
    }
    char p[2200];
    DIR *d = opendir(dir_data());
    for (struct dirent *e; d && (e = readdir(d));) { // key.public as well: what is written for the old key nobody opens any more
        if (!str_ends(e->d_name, ".log") && !str_eq(e->d_name, "out") && !str_eq(e->d_name, "key.check") && !str_eq(e->d_name, "key.public") && !str_eq(e->d_name, "early.box")) continue;
        snprintf(p, sizeof p, "%s/%s", dir_data(), e->d_name);
        set_aside(p);
    }
    if (d) closedir(d);
    names_sure(dir_data());
    if (!ask_begin(stop)) return false;
    bool ok = jmap_key_known() || new_key(stop);
    if (ok) early_publish();
    pthread_mutex_unlock(&ask_lock);
    return ok;
}
// Callers have made sure of the key: load_master or jmap_key_known
static void derive(const char *use, const u8 *salt, size_t n, u8 out[32]) {
    u8 prk[64], key[32];
    pthread_mutex_lock(&key_lock);
    memcpy(key, master, 32);
    pthread_mutex_unlock(&key_lock);
    hkdf_extract(256, salt, n, key, 32, prk);
    hkdf_expand(256, prk, use, strlen(use), out, 32);
    wipe(prk, sizeof prk);
    wipe(key, sizeof key);
}

// ── The log ─────────────────────────────────────────────────────
// File: "FOSTALOG" version(4) zero(4) salt(16), then frames.
// Frame: magic(4) length(4) number(8) nonce(12) text(length) tag(16). The number
// counts up from 0. It is sealed along with the length, the version and the name of
// the file ("mail-3": which kind, whose): frames cannot be moved about, left out in
// the front or the middle, or taken for those of another file. What is cut off at
// the end looks like a crash, and cannot be told from one.
// Text: records of op(1) key length(4) value length(4) key value.
#ifndef STORE_FRAME
#define STORE_FRAME (1 << 26) // more than that is written in several frames. test_store_power.c has it done with a few KB
#endif
enum { HEAD = 32, FRAME = 28, TAG = 16, REC = 9, MAX_FRAME = STORE_FRAME, SMALL = 1 << 20, VERSION = 2 };
#define FRAME_MAGIC 0x4D415246u

#ifndef STORE_SPARE
#define STORE_SPARE (4ull << 20) // so much history may lie in a file before it is written anew. The simulator has it done with a few KB already (tests/sim/README.md)
#endif
#ifndef STORE_FEW
#define STORE_FEW (4 << 20) // so much may wait for the disk before it is put together (line_merge). The simulator again has it with little
#endif

// What stands in line for the disk, see "In line"
typedef struct { Db *s; u64 at; u8 *p; size_t n; bool all, before, taken; char *gone, *path; int mode; u64 no, place, ino; i64 when, in_ram; FileDone done; void *user; } Job; // before: the run before left it, and may have got a piece of it onto the disk. taken: the last one with what came out of the box: nothing comes after it before it is certain. gone: the kept file. path: a small one; without p it goes. at: of a frame; 0: this is an entry for the box, sealed
typedef struct { u64 hash; u64 at; u32 size; u32 frame; } Slot; // at: of the record within its frame's text; size 0: free, 1: deleted
struct Db {
    pthread_mutex_t lock;   // stays where it is; jmap_db_unlock swaps all that follows
    pthread_mutex_t pen;    // so does this. Whoever waits for the disk has it, to bring the file there or to write it anew, and mostly not the lock: the window takes that one with
                            // every frame, and this one never (890). It comes before the lock; fd and key of an open file change only under both
    atomic_int late_n;      // so do these. So many frames of it wait in line (see "In line"), and
    size_t late_size;       // how much that is; under the lock
    Vec(Job) own;           // so does this, under line_mu: the line of a store that is not dear, for whoever has the pen. The window reads there, and does not wait for that either
    bool dear;              // so does this: it has room put by for when the disk is full
    int fd;                 // -1: only in memory, as the key is not to be had
    char *path, *name;
    u8 key[32];
    u64 seed;               // so that nobody can choose keys that collide
    Slot *slots; u32 cap, used, live;
    Vec(u64) frames;        // where each one starts
    u64 end, next;          // of what is written in the file; number of the next frame
    u64 room;               // of the file itself: behind the end lie zeros, see room_for
    u64 live_bytes;
    Buf pending;            // records of the next frame
    u64 kept_gone;          // so much of them says what was deleted in memory (squeeze)
    u64 heap, merged;       // how much they were after the last squeeze of an open file, and how much waited after the last line_merge: both are done again only when it is twice that
    bool damaged, broken;
    bool unsure;            // it could not say that it has what it took. Asked a second time it says that all is well, whatever it has forgotten: see written_again. Under the pen
    atomic_ullong written, synced; // counted in writes that have gone to the file: so many are done, and so many of them are on the disk for certain. Only what was written before the sync began counts as that
    int together;           // jmap_db_together: whoever holds the lock is not done yet
    u64 dirt;               // while it is opened: up to there
    bool foul;              // what stood behind its end may still be there, on the disk, or what came out of the box is not there yet: nothing is written before that is certain (cleaned). Under the pen, or line_run
    bool torn;              // the end of the file was never finished: what stood there is not known
    char *early;            // keys that begin with this are too dear to be only in memory
    atomic_bool early_lost; // and yet one is: the disk did not take it
    size_t early_merged;    // so much of that waited after it was put together last (jmap_db_settled). Under line_mu
    Buf together_early;     // those of them that were put between (s, true) and (s, false): one entry, when it ends
    Vec(char *) texts;      // decoded frames, until jmap_db_loaded
    Vec(u32) text_n;
    Buf untold;             // came out of the box, and the disk did not take it: jmap_db_each has to come by it all the same
    struct { u64 at; char *text; u32 n; } near[64]; int near_last; size_t near_size; // the frames that were read last, until something is written: whoever asks for thousands finds them in a few
    bool taking;            // what is written now was made in an earlier run: jmap_db_each has to come by it too
};
// ── The order of the locks ──────────────────────────────────────
// Those of this file, as they are taken; store.h has those around them. Whoever holds one takes only what stands further down
//   `one` of jmap_db_unlock
//   ask_lock            the question for the key
//   Db.pen              of one store
//   Db.lock             of one store. The window takes it, so nobody waits for the disk under it, but jmap_db_unlock and a compact that has to come to an end
//   line_run            what stands in line goes to the disk: a store that is dear, the box, a kept file
//   early_lock          the box
//   sure_lock           is it on the disk: of local.log and the box, by their names
//   key_lock, blob_lock, line_mu, note_mu, and that of the loop: nothing is taken under these
// Whoever only tries, and waits for nothing, cannot stand still: line_seen_to tries line_run with line_mu held, and lets go of that one while it waits for its turn (line_cv)
// The one exception is the store that jmap_db_unlock has just opened (r): nobody else knows of it, and it has its pen and lock taken under the lock of the other one and under early_lock. It is not dear
// yet, so none of it stands in line: whatever is done to it must not ask for line_run, which waits for early_lock (written_again)

// ── What the disk could not say that it has ─────────────────────
// Asked a second time it says that all is well, whatever it has forgotten (Db.unsure, box_unsure). Of the file that mail_to_disk speaks of the same is known here, whoever asked the disk for it: that
// one asks by its name. And the next run is told of it, which asks the same kernel: by an empty file in $XDG_RUNTIME_DIR, which is gone when the computer goes down, as all that the kernel had is
#define LOCAL "local"
#define BOX "early.box"
static atomic_bool local_unsure, box_unsure;
static pthread_mutex_t sure_lock = PTHREAD_MUTEX_INITIALIZER; // whoever asks by the name of the file, and says so when it fails: else somebody else might ask in between, and hear that all is well
static bool run_path(char out[1100], const char *what) { // one for each folder of data, where the program may write (main.c): only the person can get in there
    const char *run = getenv("XDG_RUNTIME_DIR");
    if (!run || *run != '/') return false;
    snprintf(out, 1100, "%.800s/fosta-open", run);
    mkdir(out, 0700);
    snprintf(out, 1100, "%.800s/fosta-open/%016llx.%.200s", run, (unsigned long long)hash_str(dir_data()), what);
    return true;
}
// Where no such file can be made (no inode is left there, no room, no such folder), the file itself says it, by a bit of its mode that nothing else uses: that needs neither, and the kernel forgets it
// with the rest of the file. And within this run a list does, which needs nothing: whoever opens a store again, signed out and in, knows what was heard of it before
#define UNSURE_BIT S_IXUSR
static Vec(char *) unsure_ones; // paths, under note_mu
static pthread_mutex_t note_mu = PTHREAD_MUTEX_INITIALIZER; // nothing is taken under it
static char *log_path(const char *name);
static bool unsure_listed(const char *path, int how) { // how: 0 asks, 1 puts it there, -1 takes it away
    int at = 0;
    pthread_mutex_lock(&note_mu);
    while (at < unsure_ones.n && !str_eq(unsure_ones.v[at], path)) at++;
    const bool is = at < unsure_ones.n;
    if (is && how < 0) { free(unsure_ones.v[at]); vec_del(&unsure_ones, at); }
    if (!is && how > 0) vec_push(&unsure_ones, xstrdup(path));
    pthread_mutex_unlock(&note_mu);
    return is;
}
static void unsure_note(const char *path, const char *name, bool is) {
    char p[1100], what[200];
    struct stat st;
    snprintf(what, sizeof what, "%.150s.unsure", name);
    const bool run = run_path(p, what);
    unsure_listed(path, is ? 1 : -1);
    const int fd = is && run ? open(p, O_WRONLY | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600) : -1;
    if (fd >= 0) close(fd);
    else if (is) { if (chmod(path, 0600 | UNSURE_BIT) && errno != ENOENT) log_msg("store: nowhere can be noted that %s is not certain: %s", path, strerror(errno)); }
    else {
        if (run) unlink(p);
        if (!stat(path, &st) && st.st_mode & UNSURE_BIT) chmod(path, 0600);
    }
}
static bool unsure_noted(const char *path, const char *name) {
    char p[1100], what[200];
    struct stat st;
    snprintf(what, sizeof what, "%.150s.unsure", name);
    return unsure_listed(path, 0) || (run_path(p, what) && !access(p, F_OK)) || (!stat(path, &st) && st.st_mode & UNSURE_BIT);
}
static bool is_unsure(const Db *s) { return s->unsure || (atomic_load(&local_unsure) && str_eq(s->name, LOCAL)); }
static void unsure_is(Db *s, bool is) {
    if (is != is_unsure(s)) unsure_note(s->path, s->name, is);
    s->unsure = is;
    if (str_eq(s->name, LOCAL)) atomic_store(&local_unsure, is);
}
static bool store_sure(Db *s) { // what it lacks, if it was unsure, has been written once more before this. The pen is held
    const bool its = str_eq(s->name, LOCAL);
    if (its) pthread_mutex_lock(&sure_lock);
    unsure_note(s->path, s->name, true); // before it is asked: whoever is killed while the disk hangs hears no answer, and nobody else gets that one
    const bool ok = !fdatasync(s->fd);
    s->unsure = !ok;
    if (its) atomic_store(&local_unsure, !ok);
    if (ok) unsure_note(s->path, s->name, false);
    if (its) pthread_mutex_unlock(&sure_lock);
    return ok;
}
static bool name_sure(const char *path, const char *name, atomic_bool *unsure) { // false also when it has failed before
    pthread_mutex_lock(&sure_lock);
    unsure_note(path, name, true); // as in store_sure
    if (!sync_path(path)) atomic_store(unsure, true);
    const bool ok = !atomic_load(unsure);
    if (ok) unsure_note(path, name, false);
    pthread_mutex_unlock(&sure_lock);
    return ok;
}
static void near_out(Db *s, int i) {
    if (!s->near[i].text) return;
    wipe(s->near[i].text, s->near[i].n);
    free(s->near[i].text);
    s->near[i].text = NULL, s->near_size -= s->near[i].n;
}
static void near_drop(Db *s) { for (int i = 0; s->near_size && i < COUNT(s->near); i++) near_out(s, i); }
static void buf_wipe(Buf *b) { if (b->p) wipe(b->p, b->n); buf_free(b); }
static void put32(u8 *p, u32 v) { memcpy(p, &v, 4); }
static void put64(u8 *p, u64 v) { memcpy(p, &v, 8); }
static u32 get32(const void *p) { u32 v; memcpy(&v, p, 4); return v; }
static u64 get64(const void *p) { u64 v; memcpy(&v, p, 8); return v; }

static u64 key_hash(const Db *s, const char *k, size_t n) { return hash_bytes(k, n, s->seed); }
enum { GONE = 1, PENDING = UINT32_MAX };

static Slot *find(Db *s, u64 h) {
    u32 i = (u32)h & (s->cap - 1);
    while (s->slots[i].size && s->slots[i].hash != h) i = (i + 1) & (s->cap - 1);
    return &s->slots[i];
}
static void index_room(Db *s) {
    if ((s->used + 1) * 4 < s->cap * 3) return;
    Slot *old = s->slots;
    u32 n = s->cap, stay = 0;
    const u32 least = s->fd < 0 && s->early ? GONE : GONE + 1; // the deleted ones drop out, but not while they are nowhere else: see jmap_db_unlock
    for (u32 i = 0; i < n; i++) stay += old[i].size >= least;
    s->cap = MAX(1024, stay * 4 > n ? n * 2 : n);
    s->slots = xcalloc(s->cap, sizeof *s->slots);
    s->used = 0;
    for (u32 i = 0; i < n; i++) if (old[i].size >= least) { *find(s, old[i].hash) = old[i]; s->used++; }
    free(old);
}
static void index_set(Db *s, u64 h, u32 frame, u64 at, u32 size) {
    index_room(s);
    Slot *e = find(s, h);
    if (!e->size) s->used++;
    if (e->size > GONE) s->live--, s->live_bytes -= e->size;
    if (size > GONE) s->live++, s->live_bytes += size;
    *e = (Slot){h, at, size, frame};
}
// One record at p; false when it does not fit in what is left
static bool record(const char *p, size_t left, char *op, const char **key, u32 *kn, const char **val, u32 *vn) {
    if (left < REC) return false;
    *op = p[0];
    *kn = get32(p + 1);
    *vn = get32(p + 5);
    if (left - REC < (u64)*kn + *vn) return false;
    *key = p + REC;
    *val = p + REC + *kn;
    return true;
}
// What is written at once may be more than one frame takes. Then each but the last ends with a mark, and each but the first begins with one: they count all together, or none of them (read_log). For whoever does
// not know of it it deletes what never was there: a key without a letter. Its value is the name of the group, by chance: after a power cut a frame of another history may stand beside one of these, with the
// right number and the right length. A file of an older version has marks without one; whoever reads this one there looks only whether it is a mark
enum { GROUP = 16 };
typedef struct { bool is; u32 n; const char *of; } Mark;
static Mark mark_of(const char *text, size_t n, bool next) { // to the next one, or to the one before
    char op;
    const char *key, *val;
    u32 kn, vn;
    Mark m = {0};
    for (size_t at = 0; record(text + at, n - at, &op, &key, &kn, &val, &vn) && (m = op == 'D' && !kn ? (Mark){true, vn, val} : (Mark){0}, next); at += REC + (size_t)kn + vn) {} // by the records: a value may end with the same bytes
    return m;
}
static bool one_group(Mark a, Mark b) { return a.is && b.is && a.n == b.n && !memcmp(a.of, b.of, a.n); }
static void mark_add(Buf *out, const void *of, u32 n) {
    u8 head[REC] = {'D'};
    put32(head + 5, n);
    buf_add(out, head, REC), buf_add(out, of, n);
}
static void index_frame(Db *s, u32 frame, const char *text, size_t n) {
    char op;
    const char *key, *val;
    u32 kn, vn;
    for (size_t at = 0; record(text + at, n - at, &op, &key, &kn, &val, &vn); at += REC + (size_t)kn + vn)
        index_set(s, key_hash(s, key, kn), frame, at, op == 'P' ? REC + kn + vn : GONE);
}

// ── Frames ──────────────────────────────────────────────────────
static bool write_all(int fd, const void *p, size_t n, off_t at) {
    const char *c = p;
    while (n) {
        ssize_t w = pwrite(fd, c, n, at);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) return false;
        c += w; at += w; n -= (size_t)w;
    }
    return true;
}
static bool read_all(int fd, void *p, size_t n, off_t at) {
    char *c = p;
    while (n) {
        ssize_t r = pread(fd, c, n, at);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return false;
        c += r; at += r; n -= (size_t)r;
    }
    return true;
}
static size_t bound(u8 aad[128], const u8 *head, const char *name) { // what is sealed along
    memcpy(aad, head, 16);
    return 16 + (size_t)snprintf((char *)aad + 16, 112, "fosta %d %.90s", VERSION, name);
}
static u8 *seal_frame(const u8 key[32], const char *name, u64 number, const Buf *text, size_t *size) {
    size_t total = *size = FRAME + text->n + TAG;
    u8 *f = xmalloc(total), aad[128];
    put32(f, FRAME_MAGIC);
    put32(f + 4, (u32)text->n);
    put64(f + 8, number);
    random_bytes(f + 16, 12);
    chapoly_seal(key, f + 16, aad, bound(aad, f, name), (const u8 *)text->p, text->n, f + FRAME, f + FRAME + text->n);
    return f;
}
static bool write_frame(int fd, const u8 key[32], const char *name, u64 number, const Buf *text, u64 *end) {
    size_t total;
    u8 *f = seal_frame(key, name, number, text, &total);
    bool ok = write_all(fd, f, total, (off_t)*end);
    free(f);
    if (ok) *end += total;
    return ok; // else what is left of it has to go: end_clean
}
// ── Room put by ─────────────────────────────────────────────────
// What waits to be sent is written down here, and that it is done. A disk that is full must not stop the second: else all of it
// comes back at the next start, and is done once more (521). So this file is always longer than what stands in it. What lies
// behind the end are zeros, which no frame begins with
enum { PUT_BY = 1 << 20 };
static bool zeros(int fd, u64 from, u64 to) { // over what stood there: no new room is needed for that
    static const u8 none[4096];
    for (u64 n; from < to; from += n) { n = MIN(to - from, sizeof none); if (!write_all(fd, none, n, (off_t)from)) return false; }
    return true;
}
static void end_clean(Db *s, u64 dirty) { // something stands behind the end, up to there: an old frame must never come to light behind a new one
    if (s->room > s->end && zeros(s->fd, s->end, dirty) && !ftruncate(s->fd, (off_t)s->room)) return;
    s->room = s->end;
    if (ftruncate(s->fd, (off_t)s->end)) s->broken = true;
}
static void room_for(Db *s, u64 n) {
    if (!s->dear || s->room >= s->end + n + PUT_BY / 2) return;
    if (!fallocate(s->fd, 0, (off_t)s->end, (off_t)(n + PUT_BY))) s->room = s->end + n + PUT_BY;
}
static bool open_frame(const u8 key[32], const char *name, const u8 *f, size_t left, char **text, u32 *n) {
    *n = get32(f + 4);
    if (*n > left - FRAME - TAG) return false;
    u8 aad[128];
    *text = xmalloc((size_t)*n + 1);
    if (!chapoly_open(key, f + 16, aad, bound(aad, f, name), f + FRAME, *n, f + FRAME + *n, (u8 *)*text)) {
        free(*text);
        *text = NULL;
        return false;
    }
    (*text)[*n] = 0;
    return true;
}
static bool frame_head(const u8 *p, size_t left) {
    return left >= FRAME + TAG && get32(p) == FRAME_MAGIC && get32(p + 4) <= MAX_FRAME && get32(p + 4) <= left - FRAME - TAG;
}

// ── Opening ─────────────────────────────────────────────────────
typedef struct { Db *s; const u8 *file; size_t n; int step, first; } Opener;
static void *open_some(void *arg) { // several threads share the frames out among them
    const Opener *o = arg;
    Db *s = o->s;
    for (int i = o->first; i < s->frames.n; i += o->step)
        if (!open_frame(s->key, s->name, o->file + s->frames.v[i], o->n - s->frames.v[i], &s->texts.v[i], &s->text_n.v[i])) s->texts.v[i] = NULL;
    return NULL;
}
static u64 frame_size(const u8 *p) { return FRAME + (u64)get32(p + 4) + TAG; }
static bool opens_at(const Db *s, const u8 *file, size_t n, u64 at) {
    char *text;
    u32 size;
    if (!frame_head(file + at, n - at) || !open_frame(s->key, s->name, file + at, n - at, &text, &size)) return false;
    wipe(text, size), free(text);
    return true;
}
// Where the walk from one to the next has come to an end: is there another whole one behind that? A damaged head says nothing true about how long its frame is, and what follows it was on the disk
// for certain. But zeros right behind a good one are the end, or a power cut, and what may stand behind those nobody was promised. 0: there is none
static u64 frame_behind(const Db *s, const u8 *file, size_t n, u64 at) {
    static const u8 none[FRAME];
    const u64 last = s->frames.n ? s->frames.v[s->frames.n - 1] : 0;
    if (last && !opens_at(s, file, n, last)) at = last + 1;
    else if (n - at < FRAME || !memcmp(file + at, none, FRAME)) return 0;
    for (const u8 *p = file + at, *end = file + n; (p = memmem(p, (size_t)(end - p), &(u32){FRAME_MAGIC}, 4)); p++) if (opens_at(s, file, n, (u64)(p - file))) return (u64)(p - file);
    return 0;
}
static bool read_log(Db *s, const u8 *file, size_t n) { // false: nothing of it can be read
    for (u64 at = HEAD; at;) {
        for (; frame_head(file + at, n - at); at += frame_size(file + at)) vec_push(&s->frames, at);
        at = frame_behind(s, file, n, at);
    }
    int count = s->frames.n;
    vec_room(&s->texts, count);
    vec_room(&s->text_n, count);
    if (count) memset(s->texts.v, 0, (size_t)count * sizeof *s->texts.v);
    s->texts.n = s->text_n.n = count;

    int threads = n > 1 << 20 ? 4 : 1, made = 0;
    pthread_t t[4];
    Opener o[4];
    for (int i = 0; i < threads; i++) o[i] = (Opener){s, file, n, threads, i};
    for (int i = 1; i < threads; i++) {
        if (pthread_create(&t[made], NULL, open_some, &o[i])) open_some(&o[i]);
        else made++;
    }
    open_some(&o[0]);
    while (made) pthread_join(t[--made], NULL);

    int good = 0;
    for (int turn = 0; turn < 2; turn++) for (int k = 0; k < count; k++) { // of those that belong together one is missing: what comes after it goes, then what stands before it
        const int i = turn ? count - 1 - k : k, by = turn ? i + 1 : i - 1;
        const Mark m = s->texts.v[i] ? mark_of(s->texts.v[i], s->text_n.v[i], turn) : (Mark){0};
        if (!m.is) continue;
        if (by >= 0 && by < count && s->texts.v[by] && get64(file + s->frames.v[by] + 8) + !turn == get64(file + s->frames.v[i] + 8) + turn && one_group(m, mark_of(s->texts.v[by], s->text_n.v[by], !turn))) continue;
        free(s->texts.v[i]), s->texts.v[i] = NULL;
    }
    for (int i = 0; i < count; i++) if (s->texts.v[i]) good = i + 1;
    s->end = good ? s->frames.v[good - 1] + frame_size(file + s->frames.v[good - 1]) : HEAD; // what comes after that was never finished
    s->frames.n = s->texts.n = s->text_n.n = good;
    for (int i = 0; i < good; i++) {
        if (!s->texts.v[i]) { s->damaged = true; continue; }
        u64 number = get64(file + s->frames.v[i] + 8);
        if (number != s->next) s->damaged = true; // the first one is 0
        s->next = number + 1;
        index_frame(s, (u32)i, s->texts.v[i], s->text_n.v[i]);
    }
    u64 last = n;
    while (last > s->end && !file[last - 1]) last--;
    s->torn = s->end < last;
    s->room = n;
    if (s->torn) log_msg("store: %s: dropped %llu bytes that were never finished", s->path, (unsigned long long)(last - s->end));
    if (s->torn) s->dirt = last;
    if (s->damaged) log_msg("store: %s is damaged", s->path);
    return good > 0 || last < HEAD + FRAME + TAG; // nothing but the head, and perhaps the beginning of a first one
}
static bool new_file(int fd, u8 key[32]) {
    u8 head[HEAD] = "FOSTALOG";
    put32(head + 8, VERSION);
    random_bytes(head + 16, 16);
    derive("fosta log", head + 16, 16, key);
    return !ftruncate(fd, 0) && write_all(fd, head, HEAD, 0);
}
static bool names_sure(const char *dir) { return sync_path(dir) || errno == EINVAL || errno == ENOTSUP || errno == ENOSYS; } // a file that was just made or renamed has its name for certain only then: not every file system writes it down with the file, and some cannot
static char *log_path(const char *name) {
    Buf b = {0};
    buf_fmt(&b, "%s/%s.log", dir_data(), name);
    return b.p;
}
static void lost_is(Db *s, bool is);
static void free_store(Db *s) {
    lost_is(s, false);
    if (s->fd >= 0) close(s->fd);
    near_drop(s);
    for (int i = 0; i < s->texts.n; i++) free(s->texts.v[i]);
    for (int i = 0; i < s->own.n; i++) free(s->own.v[i].p);
    vec_free(&s->own);
    vec_free(&s->texts); vec_free(&s->text_n); vec_free(&s->frames);
    buf_free(&s->pending);
    buf_wipe(&s->untold);
    wipe(s->key, 32);
    pthread_mutex_destroy(&s->lock);
    pthread_mutex_destroy(&s->pen);
    free(s->slots); free(s->path); free(s->name); free(s->early); free(s);
}
static Db *db_new(const char *name) {
    Db *s = xcalloc(1, sizeof *s);
    pthread_mutexattr_t again; // whoever has it may ask for it again, between jmap_db_together(s, true) and (s, false)
    pthread_mutexattr_init(&again);
    pthread_mutexattr_settype(&again, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(&s->lock, &again);
    pthread_mutexattr_destroy(&again);
    pthread_mutex_init(&s->pen, NULL);
    s->path = log_path(name);
    s->name = xstrdup(name);
    random_bytes(&s->seed, 8);
    s->cap = 1024;
    s->slots = xcalloc(s->cap, sizeof *s->slots);
    s->fd = -1;
    return s;
}
static size_t left_over(const char *path, const struct stat *st, Map m, Buf *all);
static void left_own(Db *s, const struct stat *st);
// A file of ours, all of it in memory. Nothing where the disk does not give a part of it: else whoever comes to that part dies of a SIGBUS, at each start anew
static Map map_ours(const char *path) {
    Map m = map_file(path);
    #ifdef MADV_POPULATE_READ
    if (m.p && madvise((void *)m.p, m.n, MADV_POPULATE_READ) && errno == EFAULT) { // an older kernel does not know the question
        log_msg("store: the disk does not give %s", path);
        unmap(m);
        m = (Map){0};
        errno = EIO;
    }
    #endif
    return m;
}
static Db *db_file(const char *name) { // the key is there
    Db *s = db_new(name);
    s->fd = open(s->path, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    struct stat st;
    if (s->fd < 0 || flock(s->fd, LOCK_EX | LOCK_NB) || fstat(s->fd, &st)) {
        log_msg("store: cannot use %s: %s", s->path, strerror(errno));
        free_store(s);
        return NULL;
    }
    Map m = map_ours(s->path);
    bool readable = false;
    if (!m.p && st.st_size > HEAD) { // it is there and cannot be read just now: that says nothing about what is in it, and it stays where it is
        log_msg("store: cannot read %s", s->path);
        free_store(s);
        return NULL;
    }
    if (m.p && m.n >= HEAD && !memcmp(m.p, "FOSTALOG", 8) && get32(m.p + 8) == VERSION) {
        derive("fosta log", m.p + 16, 16, s->key);
        Buf all = {0};
        if (left_over(s->path, &st, m, &all)) {
            readable = read_log(s, (const u8 *)all.p, all.n);
            s->room = (u64)st.st_size;
            if (readable) left_own(s, &st);
        } else readable = read_log(s, m.p, m.n);
        buf_free(&all);
    }
    unmap(m);
    if (readable && s->dirt) {
        end_clean(s, s->dirt);
        const bool before = unsure_noted(s->path, name);
        unsure_note(s->path, name, true);
        if (fdatasync(s->fd)) unsure_is(s, s->foul = true); else if (!before) unsure_note(s->path, name, false); // for certain before anything is written there: else the next power cut may bring back what stood behind it, and frame_behind would find that
    }
    if (readable && unsure_noted(s->path, name)) unsure_is(s, s->foul = true); // the run before could not make it certain
    if (readable) atomic_store(&s->written, 1); // what the run before wrote may never have got to the disk: whoever finds it done already and wants it certain has to ask for that
    if (!readable) {
        if (st.st_size > HEAD) { // not ours, or changed: keep it, and begin a new one
            set_aside(s->path);
            close(s->fd);
            s->fd = open(s->path, O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
            s->damaged = true;
        }
        if (s->fd < 0 || flock(s->fd, LOCK_EX | LOCK_NB) || !new_file(s->fd, s->key)) { free_store(s); return NULL; }
        s->end = s->room = HEAD;
        s->next = 0;
        unsure_is(s, false);
        left_own(s, &st);
        names_sure(dir_data());
    }
    return s;
}
Db *jmap_db_open(const char *name) { return load_master(NULL) ? db_file(name) : db_new(name); }
Db *jmap_db_memory(const char *name) { return db_new(name); }
bool jmap_db_in_memory(Db *s) {
    if (!s) return false;
    pthread_mutex_lock(&s->lock);
    bool yes = s->fd < 0;
    pthread_mutex_unlock(&s->lock);
    return yes;
}
static bool early_take(Db *r, Db *s, const char *ours), line_seen_to(void);
static void left_taken(void);
static bool add_record(Db *s, char op, const char *key, const void *p, size_t n);
static void own_moves(Db *from, Db *to);
static void words_of(Db *s, Db *r, const char *ours, bool all) { // what was put into s with the keyring closed. all: also what does not begin with ours
    char op, k[1024];
    const char *key, *val;
    u32 kn, vn;
    for (size_t at = 0; record(s->pending.p + at, s->pending.n - at, &op, &key, &kn, &val, &vn); at += REC + (size_t)kn + vn) {
        const Slot *e = find(s, key_hash(s, key, kn));
        if (kn >= sizeof k || !e->size || e->at != at) continue;
        memcpy(k, key, kn);
        k[kn] = 0;
        if (op == 'D') { if (str_starts(k, ours)) add_record(r, 'D', k, NULL, 0); } // the box may not have it, for the disk was full. Said also where r does not have it: what took it away there may be lost when the power goes, and this not
        else if (str_starts(k, ours) || (all && !jmap_db_has(r, k))) jmap_db_put(r, k, val, vn);
    }
}
bool jmap_db_unlock(Db *s, const char *ours, const atomic_bool *stop) {
    static pthread_mutex_t one = PTHREAD_MUTEX_INITIALIZER; // two workers may come with the same wish
    if (!jmap_db_in_memory(s) || !load_master(stop)) return false;
    pthread_mutex_lock(&one);
    Db *r = jmap_db_in_memory(s) ? db_file(s->name) : NULL;
    if (r) {
        jmap_db_commit(r, true); // what the run before left: now, and not below, where the window would wait for the disk
        line_seen_to();
        pthread_mutex_lock(&s->lock);
        line_seen_to(); // what came in between: from here on nothing for the box does
        pthread_mutex_lock(&early_lock);
        r->taking = true;
        const bool taken = early_take(r, s, ours);
        r->taking = false;
        pthread_mutex_unlock(&early_lock);
        if (!taken) { // the disk fails: everything stays as it was, and is tried again
            pthread_mutex_unlock(&s->lock);
            free_store(r);
            pthread_mutex_unlock(&one);
            return false;
        }
        r->together++; // what was written as one stays one, however much it is: more than a frame takes is split as a group
        words_of(s, r, ours, true);
        r->together--;
        jmap_db_commit(r, true);
        // s becomes what r is; r takes the old content along. Others may be waiting for the lock, so nobody touches that
        enum { FROM = offsetof(Db, fd), REST = sizeof(Db) - FROM };
        char old[REST];
        memcpy(old, (char *)s + FROM, REST);
        memcpy((char *)s + FROM, (char *)r + FROM, REST);
        memcpy((char *)r + FROM, old, REST);
        own_moves(r, s); // what the disk did not take just now
        pthread_mutex_lock(&early_lock); // whoever deletes a file may be in left_box
        left_taken();
        pthread_mutex_unlock(&early_lock);
        pthread_mutex_unlock(&s->lock);
        free_store(r);
    }
    pthread_mutex_unlock(&one);
    return r;
}
bool jmap_db_damaged(const Db *s) { return s && s->damaged; }
int jmap_db_count(Db *s) {
    if (!s) return 0;
    pthread_mutex_lock(&s->lock);
    int n = (int)s->live;
    pthread_mutex_unlock(&s->lock);
    return n;
}
void jmap_db_each(Db *s, const char *prefix, DbFn fn, void *user) {
    if (!s) return;
    size_t pn = strlen(prefix);
    char op;
    const char *key, *val;
    u32 kn, vn;
    for (int i = 0; i < s->texts.n; i++) {
        char *text = s->texts.v[i];
        if (!text) continue;
        size_t n = s->text_n.v[i];
        for (size_t at = 0; record(text + at, n - at, &op, &key, &kn, &val, &vn); at += REC + (size_t)kn + vn) {
            if (op != 'P' || kn < pn || memcmp(key, prefix, pn)) continue;
            pthread_mutex_lock(&s->lock);
            const Slot *e = find(s, key_hash(s, key, kn));
            bool live = e->size > GONE && e->frame == (u32)i && e->at == at;
            pthread_mutex_unlock(&s->lock);
            char k[1024];
            if (!live || kn >= sizeof k) continue;
            memcpy(k, key, kn);
            k[kn] = 0;
            fn(k, val, vn, user);
        }
    }
    for (size_t at = 0; record(s->untold.p + at, s->untold.n - at, &op, &key, &kn, &val, &vn); at += REC + (size_t)kn + vn) { // else what waits since the last run would be heard of at the next start only
        char k[1024], op2;
        const char *key2, *val2;
        u32 kn2, vn2;
        bool again = false; // it comes once more
        for (size_t on = at + REC + (size_t)kn + vn; !again && record(s->untold.p + on, s->untold.n - on, &op2, &key2, &kn2, &val2, &vn2); on += REC + (size_t)kn2 + vn2) again = kn2 == kn && !memcmp(key2, key, kn);
        if (again || op != 'P' || kn < pn || kn >= sizeof k || memcmp(key, prefix, pn)) continue;
        memcpy(k, key, kn);
        k[kn] = 0;
        Buf b = {0};
        if (jmap_db_get(s, k, &b)) fn(k, b.p ? b.p : "", b.n, user); // as it is by now
        buf_wipe(&b);
    }
}
void jmap_db_loaded(Db *s) {
    if (!s) return;
    pthread_mutex_lock(&s->lock); // a worker may be asking whether it is time to tidy up
    for (int i = 0; i < s->texts.n; i++) free(s->texts.v[i]);
    vec_free(&s->texts);
    vec_free(&s->text_n);
    buf_wipe(&s->untold);
    pthread_mutex_unlock(&s->lock);
}

// ── Changing ────────────────────────────────────────────────────
static bool is_early(const Db *s, const char *key, u32 kn) { return s->early && kn >= strlen(s->early) && !memcmp(key, s->early, strlen(s->early)); }
static bool last_word(Db *s, char op, const char *key, u32 kn, u32 frame, u64 at) { // no record after this one is about the same key. Of a deleted one the index may know nothing any more (index_room)
    const Slot *e = find(s, key_hash(s, key, kn));
    return !e->size ? op == 'D' : e->frame == frame && e->at == at && (op == 'P') == (e->size > GONE);
}
static void last_words(Db *s, const char *text, size_t n, u32 frame, Buf *out) {
    char op;
    const char *key, *val;
    u32 kn, vn;
    for (size_t at = 0; record(text + at, n - at, &op, &key, &kn, &val, &vn); at += REC + (size_t)kn + vn) if ((kn || op != 'D') && last_word(s, op, key, kn, frame, at)) buf_add(out, text + at, REC + (size_t)kn + vn);
}
static void squeeze(Db *s) { // in memory only: what is overwritten must not pile up
    Buf out = {0};
    if (s->fd >= 0) { // the file is open, and the disk does not take any more
        if (s->pending.n < SMALL + 2 * s->heap) return;
        last_words(s, s->pending.p, s->pending.n, PENDING, &out);
        buf_wipe(&s->pending);
        s->pending = out, s->heap = out.n;
        index_frame(s, PENDING, out.p, out.n);
        return;
    }
    if (s->pending.n < SMALL + 2 * s->live_bytes + 2 * s->kept_gone) return;
    s->kept_gone = 0;
    char op;
    const char *key, *val;
    u32 kn, vn;
    for (size_t at = 0; record(s->pending.p + at, s->pending.n - at, &op, &key, &kn, &val, &vn); at += REC + (size_t)kn + vn) {
        Slot *e = find(s, key_hash(s, key, kn));
        if (!e->size || e->at != at || (e->size == GONE && !is_early(s, key, kn))) continue; // that such a one was deleted has to be known until the file is open
        e->at = out.n;
        buf_add(&out, s->pending.p + at, REC + (size_t)kn + vn);
        if (e->size == GONE) s->kept_gone += REC + (size_t)kn;
    }
    buf_free(&s->pending);
    s->pending = out;
}
// ── In line ─────────────────────────────────────────────────────
// What the window has to have on the disk is done by another thread, in the order in which it was given: a frame of a store that is dear, an entry for the box, a kept file that goes. For
// even a plain write can stand still for seconds: where a page is just being brought to the disk, whoever wants to write into it waits for that, and an overloaded disk makes all wait (890).
// A frame has its place in the file from the first moment, and is read from here as long as it waits, so the store itself knows of no difference. One that the disk does not take stays the
// first in line, and nothing comes before it.
// On a disk that is well the window waits for the line, as it always did, a tenth of a second at most, and once in vain not again before the line is empty. Until then nothing is called
// kept (jmap_db_kept), nor certain (mail_to_disk). Whoever is not the window sees to the line himself, for as long as it takes
// While the disk hangs what stands in line lies in a file of $XDG_RUNTIME_DIR as well, which is memory: so it outlives the program, and the next one gives it to the disk (ram_back). Only when the
// computer goes down, or the person signs out, while the disk hangs, is it lost: nothing else is there that could keep it
// The small files that the window writes stand in the same line (file_later in base.h). One that the disk refuses is told, and holds up nobody
static Vec(Job) line;       // under line_mu, as all that follows. The first one stays there until it is done
static pthread_mutex_t line_mu = PTHREAD_MUTEX_INITIALIZER; // nothing is taken under it
static pthread_cond_t line_cv = PTHREAD_COND_INITIALIZER;
static pthread_mutex_t line_run = PTHREAD_MUTEX_INITIALIZER; // whoever sees to it has this one, over the disk
static bool line_helps, line_behind; // there is a thread for the window; it has waited in vain
static _Thread_local bool never_waits; // see jmap_db_hurry
static void kept_del(const char *key);
static u8 *early_seal(const Buf *records, size_t *n);
static bool early_write(const u8 *e, size_t n);
static void job_free(Job j) { free(j.p), free(j.gone), free(j.path); }
typedef struct { u64 is, at, n, ino; i64 when; u32 mode, path_n; } Ram; // before each, in that file; then its path, then the bytes. at, ino: of a frame; RAM_FILE, RAM_GONE: a small file, RAM_TOLD: one that the disk refused, and that was said, or an entry that is dealt with: the next start leaves it alone. All 0: an entry for the box
#define RAM_IS 0x324d415254534f46u
#define RAM_FILE (~0ull)
#define RAM_GONE (~0ull - 1)
#define RAM_TOLD (~0ull - 2)
static int ram = -1; // under line_mu
static char ram_name[1100]; // and where it lies: by the time it goes our folders may be the demo's (dirs_apart)
// What the last run left and a full disk does not take now either: it stays in memory and in that file, is read from here, and is tried again. Nobody else knows of it: who chose it was never told that it is saved
static Vec(Job) refused; // under line_mu
static double refused_at; // when it was tried last
// And what it left of the stores and for the box. It stays in memory and in that file until it stands where it belongs: a store that is opened takes its frames from here (db_file), and the box gets
// its entries before anybody reads it or adds to it (left_box). What the box refuses in this run comes here as well, behind those, with its store (Job.s): the disk is full, and the program may be killed before there is room
static Vec(Job) left; // under line_mu; path, ino and at: of a frame; at 0: for the box
static atomic_int left_boxes;
static Vec(i64) taken_ram; // where in that file the copies lie of what was for the box, and is in a frame that waits itself: where that one has no copy, for there is no room, these are all there is. Under line_mu
static void taken_told(void);
static void left_done(const char *path, u64 at, size_t n) { // so much stands there. The same frame may be in there twice, by itself and with those that follow it (ram_back)
    pthread_mutex_lock(&line_mu);
    for (int i = left.n; i-- > 0;) if (left.v[i].at >= at && left.v[i].at + left.v[i].n <= at + n && str_eq(left.v[i].path, path)) job_free(left.v[i]), vec_del(&left, i);
    pthread_mutex_unlock(&line_mu);
}
static size_t left_over(const char *path, const struct stat *st, Map m, Buf *all) { // the file as it will be when the disk has taken what the last run left of it; 0: nothing is missing
    pthread_mutex_lock(&line_mu);
    for (int i = 0; m.p && i < left.n; i++) {
        const Job *j = &left.v[i];
        if (!j->at || j->ino != (u64)st->st_ino || !str_eq(j->path, path)) continue;
        if (!all->n) buf_add(all, m.p, m.n);
        static const char none[4096];
        while (all->n < j->at + j->n) buf_add(all, none, MIN(sizeof none, j->at + j->n - all->n));
        memcpy(all->p + j->at, j->p, j->n);
    }
    pthread_mutex_unlock(&line_mu);
    return all->n;
}
static bool ram_over(void);
static void left_own(Db *s, const struct stat *st) { // it is read from there until then, and goes before all that comes now
    bool less = false;
    pthread_mutex_lock(&line_mu);
    for (int i = 0; i < left.n; i++) {
        const Job *j = &left.v[i];
        if (!j->at || !str_eq(j->path, s->path)) continue;
        if (j->at >= s->end || j->ino != (u64)st->st_ino) { job_free(*j), vec_del(&left, i), i--, less = true; continue; } // one before it is missing, so nobody finds it: what is written now takes its place, and it must not come over that. Or it is of a file that is not there any more
        Job own = {.s = s, .at = j->at, .n = j->n, .before = true, .p = xmalloc(j->n)};
        memcpy(own.p, j->p, j->n);
        vec_push(&s->own, own);
        atomic_fetch_add(&s->late_n, 1);
        s->late_size += j->n;
    }
    if (less) ram_over();
    pthread_mutex_unlock(&line_mu);
}
// The list of the accounts never gets to the disk before their passwords are there for certain, also those that an earlier run saved and was killed right after: with the power gone the list would be
// there, and the password not. False: the disk fails, and the list waits
static bool secrets_first(const char *path) {
    char p[1100];
    if (!str_ends(path, "/accounts.json")) return true;
    snprintf(p, sizeof p, "%s/secrets", dir_data());
    return names_sure(p); // where the keyring has all of them there is no such folder, and that is right as well (sync_path)
}
static void ram_add(Job *j) { // a kept file that is to go is no loss: whoever finds it without its letter clears it away
    struct stat st = {0}, own;
    if (j->gone || (!j->p && !j->path) || (ram < 0 && !run_path(ram_name, "line"))) return;
    if (ram < 0 && (ram = open(ram_name, O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600)) >= 0 && (flock(ram, LOCK_EX | LOCK_NB) || ftruncate(ram, 0))) close(ram), ram = -1; // another program has it
    if (ram < 0 || (j->at && j->s && fstat(j->s->fd, &st))) return;
    if (!j->s) st.st_ino = (ino_t)j->ino;
    const char *path = j->path ? j->path : j->at && j->s ? j->s->path : "";
    Buf b = {0};
    buf_add(&b, &(Ram){.is = RAM_IS, .at = !j->path || j->at ? j->at : j->p ? RAM_FILE : RAM_GONE, .n = j->n, .ino = (u64)st.st_ino, .when = j->when, .mode = (u32)j->mode, .path_n = (u32)strlen(path)}, sizeof(Ram));
    buf_str(&b, path);
    buf_add(&b, j->p, j->n);
    j->in_ram = 0;
    const bool known = !fstat(ram, &own);
    if (known && write_all(ram, b.p, b.n, own.st_size)) j->in_ram = own.st_size + 1;
    else {
        log_msg("store: what waits for the disk has no copy in memory: %s", strerror(errno));
        if (known && ftruncate(ram, own.st_size)) {} // half of one would hide those after it
    }
    buf_free(&b);
}
static int ram_most(void) { return left.n + refused.n + line.n; } // all that is to have a copy, in the order in which the next run is to do it
static Job *ram_job(int i) { return i < left.n ? &left.v[i] : (i -= left.n) < refused.n ? &refused.v[i] : &line.v[i - refused.n]; }
static bool ram_lacks(const Job *j) { return !j->in_ram && !j->gone && (j->p || j->path); }
static bool ram_over(void) { // the disk has it all, but what it refused; or what still waits has been put together (line_merge). False: the file is as it was
    char fresh[1110];
    if (ram < 0) return true;
    const int old = ram;
    ram = -1;
    if (refused.n || left.n || line.n) { // the new file is whole before it takes the place of the old one: killed in between, the next start would find neither
        snprintf(fresh, sizeof fresh, "%s.new", ram_name);
        ram = open(fresh, O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0600);
        bool ok = ram >= 0 && !flock(ram, LOCK_EX | LOCK_NB);
        const int all = ram_most();
        i64 *was = xcalloc((size_t)all, sizeof *was);
        for (int i = 0; i < all; i++) was[i] = ram_job(i)->in_ram;
        for (int i = 0; ok && i < all; i++) ram_job(i)->in_ram = 0, ram_add(ram_job(i)), ok = !ram_lacks(ram_job(i));
        ok = ok && !rename(fresh, ram_name);
        for (int i = 0; i < all && !ok; i++) ram_job(i)->in_ram = was[i];
        free(was);
        if (!ok) { // it stays as it was, and has more than it needs
            if (ram >= 0) close(ram), unlink(fresh);
            ram = old;
            return false;
        }
    } else unlink(ram_name);
    close(old);
    taken_ram.n = 0; // the new file has the frames instead
    return true;
}
static void refused_less(const char *path) { for (int i = refused.n; i-- > 0;) if (!path || str_eq(refused.v[i].path, path)) job_free(refused.v[i]), vec_del(&refused, i); }
static u64 line_last; // the number of the one that came last into the line: Job.place
static u64 job_no; // of small files, in the order in which they were given: one that is tried again never takes the place of a later one
static void refuse(Job j) { // j is copied
    for (int i = 0; i < line.n + refused.n; i++) {
        const Job *x = i < line.n ? &line.v[i] : &refused.v[i - line.n];
        if (x->path && x->no > j.no && str_eq(x->path, j.path)) return;
    }
    u8 *p = NULL;
    if (j.p) p = xmalloc(j.n + 1), memcpy(p, j.p, j.n);
    refused_less(j.path);
    j.p = p, j.path = xstrdup(j.path), j.s = NULL, j.gone = NULL;
    vec_push(&refused, j);
    refused_at = now_s();
}
static bool ram_passed(int i) { // has one a copy already that the next run must do after this one? A frame, an entry, the same small file
    const Job *j = ram_job(i);
    for (const int all = ram_most(); ++i < all;) {
        const Job *k = ram_job(i);
        if (k->in_ram && !k->at == !j->at && (j->at || !k->path == !j->path) && (j->at || !j->path || str_eq(j->path, k->path))) return true;
    }
    return false;
}
static void ram_all(void) { // what has no copy there yet, for there was no room. It never comes there behind one that is later: an order would be there again that was taken back since. So all of them are
    // copied anew, or it has none. A frame has one only when the one before it has: without that one it would stand behind a gap, and be taken for what came next, or not be found
    bool gap = false, anew = false;
    for (int i = 0, all = ram_most(); i < all && !anew; i++) anew = ram_lacks(ram_job(i)) && ram_passed(i);
    if (anew && ram >= 0 && ram_over()) return;
    for (int i = 0, all = ram_most(); i < all; i++) {
        Job *j = ram_job(i);
        if (ram_lacks(j) && !(j->at && gap) && !(anew && ram_passed(i))) ram_add(j);
        gap |= j->at && !j->in_ram;
    }
    bool lacks = false;
    for (int i = 0; taken_ram.n && i < line.n; i++) lacks |= ram_lacks(&line.v[i]);
    if (!lacks) taken_told();
}
static void ram_told(const Job *j) { // the next start leaves it alone
    if (ram >= 0 && j->in_ram && !write_all(ram, &(u64){RAM_TOLD}, sizeof(u64), j->in_ram - 1 + (i64)offsetof(Ram, at))) log_msg("store: what the disk refused may come at the next start");
}
static void taken_told(void) { // killed before this the next run finds them in the list of what was taken (taken_in). After it nobody finds them, also no older version, which has no such list
    for (int i = 0; i < taken_ram.n; i++) ram_told(&(Job){.in_ram = taken_ram.v[i]});
    taken_ram.n = 0;
}
static void refused_by_box(void) { // the first one in line, under line_mu: it stays, in its order. One that has all in it takes the place of what this run has had refused before
    const Job j = line.v[0];
    const typeof(left) was = left;
    int boxes = 1;
    vec_del(&line, 0);
    memset(&left, 0, sizeof left);
    for (int i = 0; i < was.n; i++) if (was.v[i].at || was.v[i].s != j.s || !j.all) vec_push(&left, was.v[i]), boxes += !was.v[i].at;
    vec_push(&left, j);
    if (left.n == was.n + 1 || ram_over()) {
        if (left.n < was.n + 1) for (int i = 0; i < was.n; i++) if (!was.v[i].at && was.v[i].s == j.s) job_free(was.v[i]);
        free(was.v);
    } else { // the file in memory has the others still
        free(left.v), memcpy(&left, &was, sizeof left);
        boxes = atomic_load(&left_boxes) + 1;
        vec_push(&left, j);
    }
    size_t waits = 0;
    for (int i = 0; j.all && i < left.n; i++) waits += !left.v[i].at && left.v[i].s == j.s ? left.v[i].n : 0;
    if (j.all) j.s->early_merged = waits;
    atomic_store(&left_boxes, boxes);
    ram_all(); // killed now, the next run has it all the same
}
static void left_taken(void) { // early_lock is held. All that is for the box stands in the store by now: in its file, or in line for it
    pthread_mutex_lock(&line_mu);
    for (int i = 0; i < left.n;) { // the copies of these stay until the store has it, or what stands in line has all its own (taken_told)
        if (left.v[i].at) { i++; continue; }
        if (left.v[i].in_ram) vec_push(&taken_ram, left.v[i].in_ram);
        job_free(left.v[i]), vec_del(&left, i);
    }
    atomic_store(&left_boxes, 0);
    if (taken_ram.n && line.n) line_behind = true;
    if (taken_ram.n) ram_all();
    bool waits = false;
    for (int i = 0; i < line.n && !waits; i++) waits = line.v[i].taken;
    if (!waits) taken_told();
    pthread_mutex_unlock(&line_mu);
}
static void line_up(Job j) {
    if (j.s && j.at) atomic_fetch_add(&j.s->late_n, 1);
    pthread_mutex_lock(&line_mu);
    // One that goes first stands behind the one that is just being written, and behind those that went first before it; and has its number: so the numbers of the line still only grow (line_through)
    const bool first = j.path && j.mode & FILE_FIRST && line.n;
    j.place = first ? line.v[0].place : ++line_last;
    int at = line.n;
    if (first) for (at = 1; at < line.n && line.v[at].path && line.v[at].mode & FILE_FIRST && line.v[at].place == j.place;) at++;
    vec_push(&line, j);
    if (first) memmove(line.v + at + 1, line.v + at, (size_t)(line.n - 1 - at) * sizeof *line.v), line.v[at] = j;
    if (j.path && !line_behind) line_behind = true, ram_all(); // nobody waits for a small file, not even that tenth of a second
    else if (line_behind) ram_all();
    pthread_mutex_unlock(&line_mu);
}
static void line_early_up(Db *s, Buf *records, bool all) { // which are gone after that. all: everything that the box is to have
    size_t n = 0;
    u8 *e = early_seal(records, &n);
    line_up((Job){.s = s, .p = e, .n = n, .all = all});
    wipe(records->p, records->n), buf_free(records);
}
typedef struct { FileDone done; void *user; int why; } Told;
static void done_run(void *user) { Told *t = user; t->done(t->user, t->why); free(t); }
static Told *done_of(Job j, int why) {
    if (!j.done) return NULL;
    Told *t = xcalloc(1, sizeof *t);
    *t = (Told){j.done, j.user, why};
    return t;
}
static void ram_back(void);
// An entry that the box did not take. As long as there is one nothing is certain, whatever the files say that are there: what they lack may be that a letter was taken back (mail_to_disk)
static atomic_int early_lacks;
static void lost_is(Db *s, bool is) { if (atomic_exchange(&s->early_lost, is) != is) atomic_fetch_add(&early_lacks, is ? 1 : -1); }
static bool all_again(Db *s) { // from the kernel's memory, which still has it: only what is written anew is brought to the disk once more
    enum { PIECE = 1 << 18 };
    u8 *p = xmalloc(PIECE);
    struct stat st;
    bool ok = !fstat(s->fd, &st);
    for (u64 at = 0, n; ok && at < (u64)st.st_size; at += n) n = MIN((u64)st.st_size - at, (u64)PIECE), ok = read_all(s->fd, p, n, (off_t)at) && write_all(s->fd, p, n, (off_t)at);
    free(p);
    return ok;
}
static bool cleaned(Db *s) {
    if (!s->foul) return true;
    const bool its = str_eq(s->name, LOCAL);
    bool ok = all_again(s);
    if (its) pthread_mutex_lock(&sure_lock); // as in store_sure. The note stays: whoever has the pen takes it away when he has asked as well
    if (ok) unsure_note(s->path, s->name, true), ok = !fdatasync(s->fd);
    if (!ok && its) atomic_store(&local_unsure, true);
    if (its) pthread_mutex_unlock(&sure_lock);
    return !(s->foul = !ok);
}
// All that stands there now is through. What comes meanwhile is for those who ask later: on a slow disk the line may not be empty for minutes, and nobody would ever hear that anything is certain
static bool line_through(u64 till) { return !line.n || line.v[0].place > till; } // under line_mu
static i64 wall(void) { struct timespec t; clock_gettime(CLOCK_REALTIME, &t); return (i64)t.tv_sec * 1000000000 + t.tv_nsec; }
static bool line_seen_to(void) { // false: the disk does not take the first one
    pthread_mutex_lock(&line_mu);
    const u64 till = line_last;
    for (bool mine = false; !mine;) {
        if (line.n && line_through(till)) { pthread_mutex_unlock(&line_mu); return true; }
        if ((mine = !pthread_mutex_trylock(&line_run))) break; // nobody is at it
        struct timespec soon;
        clock_gettime(CLOCK_REALTIME, &soon);
        soon.tv_sec++;
        pthread_cond_timedwait(&line_cv, &line_mu, &soon);
    }
    pthread_mutex_unlock(&line_mu);
    bool ok = true;
    for (;;) {
        pthread_mutex_lock(&line_mu);
        if (line.n && line_through(till)) { pthread_mutex_unlock(&line_mu); break; }
        const Job j = line.n ? line.v[0] : (Job){0};
        const bool any = line.n;
        Told *told = NULL;
        if (!any && (line_behind || (!refused.n && !left.n))) ram_over();
        if (!any) line_behind = false;
        pthread_mutex_unlock(&line_mu);
        if (!any) break;
        if (j.gone) kept_del(j.gone);
        else if (j.path) {
            char *log = log_path(LOCAL); // a file never gets there before what was written down earlier: the end of an order would be known, and its beginning not
            if (!(j.mode & FILE_FIRST)) name_sure(log, LOCAL, &local_unsure);
            free(log);
            const int why = secrets_first(j.path) ? file_sure(j.path, j.p, j.n, j.mode) : errno ? errno : EIO;
            if (why) log_msg("store: cannot write %s: %s", j.path, strerror(why));
            told = done_of(j, why);
            pthread_mutex_lock(&line_mu);
            if (why && (!j.done || j.mode & FILE_KEEP)) refuse(j);
            else if (why) ram_told(&line.v[0]); // he hears that it was not set, and a start after a kill does not set it all the same
            for (int i = 1; i < line.n && !why; i++) if (line.v[i].path && str_eq(line.v[i].path, j.path)) line.v[i].when = wall(); // this very program has just written it: that is no reason to leave the next word alone (ram_small), also when the copy of this one has gone (ram_over)
            pthread_mutex_unlock(&line_mu);
        }
        else if (!j.at) {
            pthread_mutex_lock(&early_lock);
            const bool in = j.p && early_write(j.p, j.n);
            if (!in) lost_is(j.s, true); else if (j.all) lost_is(j.s, false); // all that it lacked is in there now
            pthread_mutex_lock(&line_mu);
            if (in || !j.p) ram_told(&line.v[0]); // behind what comes into the box from now on it would be an old word
            else refused_by_box(), pthread_cond_broadcast(&line_cv);
            pthread_mutex_unlock(&line_mu);
            pthread_mutex_unlock(&early_lock);
            if (j.p && !in) continue;
        }
        else {
            Db *s = j.s;
            if (!(ok = cleaned(s))) { log_msg("store: what stood behind the end of %s is not gone for certain: %s", s->path, strerror(errno)); break; }
            if (s->room < j.at + j.n + PUT_BY / 2 && !fallocate(s->fd, 0, (off_t)j.at, (off_t)(j.n + PUT_BY))) s->room = j.at + j.n + PUT_BY;
            if (!(ok = write_all(s->fd, j.p, j.n, (off_t)j.at))) { log_msg("store: cannot write %s: %s", s->path, strerror(errno)); break; }
            s->room = MAX(s->room, j.at + j.n);
            atomic_fetch_add(&s->written, 1);
            s->foul |= j.taken;
            left_done(s->path, j.at, j.n);
            if (j.taken) { pthread_mutex_lock(&line_mu); taken_told(); pthread_mutex_unlock(&line_mu); }
        }
        pthread_mutex_lock(&line_mu);
        vec_del(&line, 0);
        if (j.s && j.at) atomic_fetch_sub(&j.s->late_n, 1);
        pthread_cond_broadcast(&line_cv);
        pthread_mutex_unlock(&line_mu);
        job_free(j);
        if (told) loop_post(done_run, told);
    }
    pthread_mutex_unlock(&line_run);
    pthread_mutex_lock(&line_mu);
    pthread_cond_broadcast(&line_cv); // whoever waits for his turn at it
    pthread_mutex_unlock(&line_mu);
    return ok;
}
static void *line_main(void *user) {
    for (bool more = true; more;) {
        const bool ok = line_seen_to();
        pthread_mutex_lock(&line_mu);
        more = line_helps = ok && line.n;
        pthread_cond_broadcast(&line_cv);
        pthread_mutex_unlock(&line_mu);
    }
    return user;
}
static void line_help(void) { // the window has put something there
    pthread_mutex_lock(&line_mu);
    const bool starts = line.n && !line_helps;
    line_helps |= starts;
    pthread_mutex_unlock(&line_mu);
    if (starts) loop_thread(line_main, NULL);
}
static bool caught_up(void) { // is all of it on its way with the kernel? No lock of a store is held
    enum { MOMENT = 100 }; // milliseconds
    if (!never_waits) return line_seen_to();
    line_help();
    struct timespec till;
    clock_gettime(CLOCK_REALTIME, &till);
    till.tv_nsec += MOMENT * 1000000l;
    if (till.tv_nsec >= 1000000000) till.tv_nsec -= 1000000000, till.tv_sec++;
    pthread_mutex_lock(&line_mu);
    while (line_helps && line.n && !line_behind) if (pthread_cond_timedwait(&line_cv, &line_mu, &till) == ETIMEDOUT) {
        line_behind = line.n;
        if (line_behind) ram_all();
    }
    if (line.n && !line_behind) line_behind = true, ram_all(); // it is full, and does not hang: what it does not take outlives the program all the same
    const bool ok = !line.n;
    pthread_mutex_unlock(&line_mu);
    return ok;
}
static void small_up(const char *path, const void *p, size_t n, int mode, FileDone done, void *user) {
    u8 *own = NULL;
    if (p) own = xmalloc(n + 1), memcpy(own, p, n);
    pthread_mutex_lock(&line_mu);
    const u64 no = ++job_no;
    refused_less(path);
    for (int i = line.n; mode & FILE_FIRST && i-- > 1;) if (line.v[i].path && !line.v[i].done && !(line.v[i].mode & FILE_FIRST) && str_eq(line.v[i].path, path)) job_free(line.v[i]), vec_del(&line, i); // an older word about the same file, which would come after this one
    pthread_mutex_unlock(&line_mu);
    line_up((Job){.path = xstrdup(path), .p = own, .n = p ? n : 0, .mode = mode, .no = no, .when = wall(), .done = done, .user = user});
    line_help();
}
static bool small_read(const char *path, Buf *out) {
    bool has = false, gone = false;
    pthread_mutex_lock(&line_mu);
    for (int i = line.n; i-- > 0 && !has;) if (line.v[i].path && str_eq(line.v[i].path, path)) has = true, gone = !line.v[i].p, buf_add(out, line.v[i].p, line.v[i].n);
    for (int i = 0; i < refused.n && !has; i++) if (str_eq(refused.v[i].path, path)) has = true, gone = !refused.v[i].p, buf_add(out, refused.v[i].p, refused.v[i].n);
    pthread_mutex_unlock(&line_mu);
    if (gone) errno = ENOENT;
    return has ? !gone : read_file(path, out);
}
static void refused_again(void) { // by a worker, now and then
    pthread_mutex_lock(&line_mu);
    const bool now = refused.n && now_s() - refused_at > 10;
    Vec(Job) all = {0};
    if (now) while (refused.n) { Job j = refused.v[0]; vec_del(&refused, 0); vec_push(&all, j); }
    for (int i = 0; i < all.n; i++) all.v[i].place = ++line_last, vec_push(&line, all.v[i]);
    vec_free(&all);
    pthread_mutex_unlock(&line_mu);
    if (now) line_seen_to();
}
bool jmap_late_through(void) { return line_seen_to(); }
void mail_files_begin(void) {
    ram_back();
    file_later = small_up, late_read = small_read;
}
void mail_files_drop(void) {
    pthread_mutex_lock(&line_run); // whoever is at one just now is through with it
    pthread_mutex_lock(&early_lock); // and whoever is in left_box
    pthread_mutex_lock(&line_mu);
    for (int i = line.n; i-- > 0;) if (line.v[i].path) job_free(line.v[i]), vec_del(&line, i);
    refused_less(NULL);
    while (left.n) job_free(left.v[0]), vec_del(&left, 0);
    atomic_store(&left_boxes, 0);
    if (!line.n) line_behind = false, ram_over();
    pthread_cond_broadcast(&line_cv);
    pthread_mutex_unlock(&line_mu);
    pthread_mutex_unlock(&early_lock);
    pthread_mutex_unlock(&line_run);
}
void mail_files_end(double seconds) {
    struct timespec till;
    line_help();
    loop_threads_now();
    clock_gettime(CLOCK_REALTIME, &till);
    till.tv_sec += (time_t)seconds;
    pthread_mutex_lock(&line_mu);
    while (line_helps && line.n) if (pthread_cond_timedwait(&line_cv, &line_mu, &till) == ETIMEDOUT) break;
    if (!line.n && (line_behind || (!refused.n && !left.n))) line_behind = false, ram_over(); // whoever writes does that a moment later, and the program may have ended by then
    if (line.n) line_behind = true;
    ram_all(); // also what a store that is closed has left (line_without), if there was no room then
    if (line.n) log_msg("store: the disk hangs, and %d changes are left to the next start", line.n);
    pthread_mutex_unlock(&line_mu);
}
bool jmap_db_hurry(bool on) { const bool was = never_waits; never_waits = on; return was; }
static bool job_has(const Job *j, u64 at, Buf *out) { // several that follow each other may be one (ram_back)
    if (!j->at || at < j->at || at >= j->at + j->n) return false;
    buf_add(out, j->p + (at - j->at), j->n - (size_t)(at - j->at));
    return true;
}
static bool line_has(const Db *s, u64 at, Buf *out) { // a frame that is not in the file yet
    if (!atomic_load(&s->late_n)) return false;
    bool has = false;
    pthread_mutex_lock(&line_mu);
    for (int i = 0; i < line.n && !has; i++) has = line.v[i].s == s && job_has(&line.v[i], at, out);
    for (int i = 0; i < s->own.n && !has; i++) has = job_has(&s->own.v[i], at, out);
    pthread_mutex_unlock(&line_mu);
    return has;
}
static bool line_deletes(const char *key, bool stays) { // is this file to go? stays: it is written anew, and that is not true any more
    bool goes = false;
    pthread_mutex_lock(&line_mu);
    for (int i = 0; i < line.n; i++) {
        if (!line.v[i].gone || !str_eq(line.v[i].gone, key)) continue;
        goes = true;
        if (!stays) break;
        if (i) { free(line.v[i].gone); vec_del(&line, i); i--; continue; }
        pthread_mutex_unlock(&line_mu); // perhaps it is just being done
        line_seen_to();
        pthread_mutex_lock(&line_mu);
        i = -1;
    }
    pthread_mutex_unlock(&line_mu);
    return goes;
}
static bool line_early(const Db *s) { // something for the box waits
    bool any = false;
    pthread_mutex_lock(&line_mu);
    for (int i = 0; i < line.n && !any; i++) any = line.v[i].s == s && !line.v[i].at;
    pthread_mutex_unlock(&line_mu);
    return any;
}
static void line_without(Db *s) { // it is closed, and the disk has not taken the rest: that is for the next start, as if the program had been killed, or for whoever opens it again
    struct stat st = {0};
    pthread_mutex_lock(&line_run);
    pthread_mutex_lock(&line_mu);
    for (int i = 0; i < line.n;) {
        Job j = line.v[i];
        if (j.s != s) { i++; continue; }
        if (!j.p || (j.at && fstat(s->fd, &st))) { job_free(j), vec_del(&line, i); continue; }
        if (j.at) j.ino = (u64)st.st_ino, j.path = xstrdup(s->path); else atomic_fetch_add(&left_boxes, 1);
        j.s = NULL;
        vec_push(&left, j);
        vec_del(&line, i);
    }
    for (int i = 0; i < left.n; i++) if (left.v[i].s == s) left.v[i].s = NULL; // what the box has refused
    ram_all();
    for (int i = 0; i < s->own.n; i++) job_free(s->own.v[i]);
    vec_free(&s->own);
    pthread_cond_broadcast(&line_cv);
    pthread_mutex_unlock(&line_mu);
    pthread_mutex_unlock(&line_run);
}
static bool own_seen_to(Db *s) { // the pen is held, and the lock is not
    for (;;) {
        pthread_mutex_lock(&line_mu);
        const Job j = s->own.n ? s->own.v[0] : (Job){0};
        pthread_mutex_unlock(&line_mu);
        if (!j.p) return true;
        if (!cleaned(s) || !write_all(s->fd, j.p, j.n, (off_t)j.at)) { log_msg("store: cannot write %s: %s", s->path, strerror(errno)); return false; }
        atomic_fetch_add(&s->written, 1);
        s->foul |= j.taken;
        left_done(s->path, j.at, j.n);
        pthread_mutex_lock(&line_mu);
        vec_del(&s->own, 0);
        atomic_fetch_sub(&s->late_n, 1);
        pthread_mutex_unlock(&line_mu);
        job_free(j);
    }
}
static void own_moves(Db *from, Db *to) { // the lock of `to` is held, and nobody else knows of `from`
    to->late_size = from->late_size;
    for (int i = 0; i < from->own.n; i++) {
        Job j = from->own.v[i];
        j.s = to, j.before = true; // it was tried already, and a piece of it may be there: line_merge leaves it as it is
        if (to->dear) { line_up(j); continue; }
        atomic_fetch_add(&to->late_n, 1);
        pthread_mutex_lock(&line_mu);
        vec_push(&to->own, j);
        pthread_mutex_unlock(&line_mu);
    }
    vec_free(&from->own);
}
// What waits for the disk must not grow without end. A frame that has not been tried yet can still be another one: of several versions of a record only the last one is needed, and a record that was put and
// deleted is deleted. So all of them become one, in the place of the first, with what is just to be written: what belongs together still does. The very first one in line stays what it is, for a piece of it
// may be on the disk; so does what the run before has left. The others in line suffer nothing by it: a kept file that goes, or a small file, comes after what was written down before it, and of what was
// written down later nobody was promised that it waits for them. It is done when twice as much waits as after the last time. True: that was all, s->pending too
enum { HEAP = MAX_FRAME / 2, FEW = STORE_FEW, MERGED = MAX_FRAME / 4 * 3 };
static bool line_merge(Db *s) { // the lock is held
    if (!s->dear || s->texts.v || s->taking || s->late_size + s->pending.n < FEW + 2 * s->merged) return false;
    Buf out = {0};
    int from = 1, n = 0, first = 0, k = s->frames.n;
    bool all = true;
    pthread_mutex_lock(&line_mu);
    for (int i = 1; i < line.n; i++) if (line.v[i].s == s && line.v[i].before) from = i + 1;
    for (int i = from; i < line.n; i++) if (line.v[i].s == s && line.v[i].at && !n++) first = i;
    while (n && k && s->frames.v[k - 1] >= line.v[first].at) k--;
    for (int i = first, at = k; n && all && i < line.n; i++) {
        const Job *j = &line.v[i];
        char *text;
        u32 size;
        if (j->s != s || !j->at) continue;
        if ((all = at < s->frames.n && s->frames.v[at] == j->at && open_frame(s->key, s->name, j->p, j->n, &text, &size))) {
            const Mark m = i == first ? mark_of(text, size, false) : (Mark){0};
            if (m.is) mark_add(&out, m.of, m.n); // still
            last_words(s, text, size, (u32)at++, &out), wipe(text, size), free(text);
        }
        all &= out.n <= MERGED;
    }
    if (n && all) last_words(s, s->pending.p, s->pending.n, PENDING, &out);
    bool good = n && all && out.n && out.n <= MERGED;
    if (good) {
        const typeof(line) was = line;
        const u64 number = get64(was.v[first].p + 8);
        Job j = {.s = s, .at = was.v[first].at, .place = was.v[first].place};
        size_t stay = 0; // of what is as it was
        j.p = seal_frame(s->key, s->name, number, &out, &j.n);
        memset(&line, 0, sizeof line);
        for (int i = 0; i < was.n; i++) {
            const bool its = was.v[i].s == s && was.v[i].at;
            if (its && i < first) stay += was.v[i].n;
            if (!its || i < first) vec_push(&line, was.v[i]); else if (i == first) vec_push(&line, j);
        }
        if ((good = ram_over())) {
            for (int i = first; i < was.n; i++) if (was.v[i].s == s && was.v[i].at) job_free(was.v[i]);
            free(was.v);
            atomic_fetch_sub(&s->late_n, n - 1);
            near_drop(s);
            s->frames.n = k;
            vec_push(&s->frames, j.at);
            s->next = number + 1, s->end = j.at + j.n, s->late_size = s->merged = stay + j.n;
            index_frame(s, (u32)k, out.p, out.n);
            wipe(s->pending.p, s->pending.n), s->pending.n = 0;
            if (s->pending.cap > SMALL) buf_free(&s->pending);
            log_msg("store: %s: %d frames wait as one, %llu bytes in all", s->path, n, (unsigned long long)s->late_size);
        } else free(j.p), free(line.v), memcpy(&line, &was, sizeof line); // what they have in memory says it as well
    }
    pthread_mutex_unlock(&line_mu);
    if (!good && n) s->merged = s->late_size + s->pending.n; // not again at once
    buf_wipe(&out);
    return good;
}
// Into the line, and whoever may wait for the disk sees to it once he has let go of the lock (caught_up, own_seen_to). False: more than HEAP would wait. Then the rest stays in s->pending, of each record the
// last version, as with the keyring closed, and goes as soon as the disk has taken what stands in line (jmap_db_commit). Nothing of it is lost, unless the program is killed before that
static bool write_pending(Db *s) {
    if (s->fd < 0) { squeeze(s); return true; }
    if (!atomic_load(&s->late_n)) s->late_size = s->merged = 0;
    if (s->late_size && line_merge(s)) return true;
    if (s->late_size && s->late_size + s->pending.n > HEAP) { squeeze(s); return false; }
    s->heap = 0;
    u8 group[GROUP];
    if (s->pending.n > MAX_FRAME) random_bytes(group, GROUP);
    while (s->pending.n) {
        char op;
        const char *key, *val;
        u32 kn, vn;
        Buf rest = {0};
        if (s->pending.n > MAX_FRAME) { // after a long time without room: in several
            size_t cut = 0;
            while (record(s->pending.p + cut, s->pending.n - cut, &op, &key, &kn, &val, &vn) && cut + REC + kn + vn <= MERGED) cut += REC + (size_t)kn + vn;
            mark_add(&rest, group, GROUP);
            buf_add(&rest, s->pending.p + cut, s->pending.n - cut);
            s->pending.n = cut;
            mark_add(&s->pending, group, GROUP);
        }
        const u64 at = s->end;
        size_t n;
        u8 *f = seal_frame(s->key, s->name, s->next, &s->pending, &n);
        s->end += n;
        const Job j = {.s = s, .at = at, .p = f, .n = n};
        if (s->dear) line_up(j); else {
            atomic_fetch_add(&s->late_n, 1);
            pthread_mutex_lock(&line_mu);
            vec_push(&s->own, j);
            pthread_mutex_unlock(&line_mu);
        }
        s->late_size += n;
        vec_push(&s->frames, at);
        s->next++;
        // They are found in the new frame from now on
        index_frame(s, (u32)s->frames.n - 1, s->pending.p, s->pending.n);
        if (s->taking) {
            vec_push(&s->texts, s->pending.p);
            vec_push(&s->text_n, (u32)s->pending.n);
            s->pending = (Buf){0};
        }
        s->pending.n = 0;
        if (rest.n) buf_free(&s->pending), s->pending = rest, index_frame(s, PENDING, rest.p, rest.n);
    }
    if (s->pending.cap > SMALL) buf_free(&s->pending);
    return true;
}
// ── Before the key is there ─────────────────────────────────────
// What the person does must survive a crash also while the keyring is still closed.
// Nothing can be sealed under a key we do not have; but to one: beside the files
// lies a public key, made from ours. Whoever writes makes a key pair for one entry
// (X25519) and throws its half away: only the opened keyring can read it again.
// Entry: magic(4) length(4) public(32) text tag(16); text: a record as in the log, or several that belong together (jmap_db_together).
// 'F' and 'G' are files of dir_data()/out, put and deleted; 'N': the one that the box has for the disk did not take it is not wanted any more.
#define EARLY_MAGIC 0x4C524145u
enum { EARLY_HEAD = 40, EARLY_MAX = 80 << 20 };
extern __attribute__((weak)) void x25519(u8 out[32], const u8 scalar[32], const u8 point[32]); // single tests go without
static bool file_put(const char *dir, const char *key, const void *p, size_t n);
static void file_del(const char *dir, const char *key);
static bool file_there(const char *dir, const char *key);
static const char *early_path(char out[1100], const char *name) { snprintf(out, 1100, "%s/%s", dir_data(), name); return out; }
static void early_secret(u8 secret[32], u8 public[32]) {
    derive("fosta early", (const u8 *)"early", 5, secret);
    x25519(public, secret, (const u8[32]){9});
}
static void early_publish(void) { // for the next time the keyring is closed
    u8 secret[32], public[32];
    Buf old = {0};
    char p[1100];
    if (!x25519) return;
    early_secret(secret, public);
    if (!read_file(early_path(p, "key.public"), &old) || old.n != 32 || memcmp(old.p, public, 32)) write_file(p, public, 32, 0600);
    wipe(secret, 32);
    buf_free(&old);
}
static void early_seal_key(u8 key[32], const u8 shared[32], const u8 mine[32], const u8 theirs[32]) {
    u8 prk[64], both[64];
    memcpy(both, mine, 32);
    memcpy(both + 32, theirs, 32);
    hkdf_extract(256, both, 64, shared, 32, prk);
    hkdf_expand(256, prk, "fosta early entry", 17, key, 32);
    wipe(prk, sizeof prk);
}
static bool early_whole(int fd) { // half an entry, left by a crash or a power cut, would hide all that come after it
    struct stat st;
    u8 head[8];
    off_t at = 0;
    if (box_looked) return true; // once in a run; early_lock is held
    if (fstat(fd, &st)) return false;
    while (st.st_size - at >= EARLY_HEAD + TAG) {
        if (!read_all(fd, head, 8, at)) return false; // that says nothing about what is there
        if (get32(head) != EARLY_MAGIC || get32(head + 4) > st.st_size - at - EARLY_HEAD - TAG) break;
        at += EARLY_HEAD + (off_t)get32(head + 4) + TAG;
    }
    if (at == st.st_size) return box_looked = true;
    // It is half an entry, or one in the middle is damaged and hides those behind it, which are whole. Nobody can open them now: what says how long it is, and has its end in the file, is taken for one and stays (early_next)
    u8 *all = xmalloc((size_t)st.st_size);
    const bool given = read_all(fd, all, (size_t)st.st_size, 0);
    for (const u8 *p = all, *end = all + st.st_size; given && (p = memmem(p, (size_t)(end - p), &(u32){EARLY_MAGIC}, 4)); p++)
        if (end - p >= EARLY_HEAD + TAG && get32(p + 4) <= end - p - EARLY_HEAD - TAG) at = MAX(at, p - all + EARLY_HEAD + (off_t)get32(p + 4) + TAG);
    free(all);
    return given && (box_looked = at == st.st_size || !ftruncate(fd, at));
}
static void early_text(Buf *out, char op, const char *key, const void *val, size_t n) {
    u8 head[REC] = {(u8)op};
    put32(head + 1, (u32)strlen(key));
    put32(head + 5, (u32)n);
    buf_add(out, head, REC);
    buf_add(out, key, strlen(key));
    buf_add(out, val, n);
}
static u8 *early_seal(const Buf *records, size_t *n) { // an entry, malloc'd; NULL: there is no key for one
    static const u8 zero[12]; // every entry has a key of its own
    Buf public = {0};
    char p[1100];
    const size_t tn = records->n;
    if (!x25519 || tn > EARLY_MAX || !read_file(early_path(p, "key.public"), &public) || public.n != 32) { buf_free(&public); return NULL; }
    u8 secret[32], shared[32], seal[32], *e = xmalloc(EARLY_HEAD + tn + TAG);
    put32(e, EARLY_MAGIC);
    put32(e + 4, (u32)tn);
    random_bytes(secret, 32);
    x25519(e + 8, secret, (const u8[32]){9});
    x25519(shared, secret, (const u8 *)public.p);
    early_seal_key(seal, shared, e + 8, (const u8 *)public.p);
    chapoly_seal(seal, zero, e, EARLY_HEAD, (const u8 *)records->p, tn, e + EARLY_HEAD, e + EARLY_HEAD + tn);
    wipe(secret, 32); wipe(shared, 32); wipe(seal, 32);
    buf_free(&public);
    *n = EARLY_HEAD + tn + TAG;
    return e;
}
static bool box_add(const u8 *e, size_t n) {
    char p[1100];
    int fd = open(early_path(p, "early.box"), O_RDWR | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
    struct stat st = {.st_size = -1};
    bool ok = fd >= 0 && early_whole(fd) && !fstat(fd, &st) && write(fd, e, n) == (ssize_t)n;
    if (fd >= 0 && !ok && st.st_size >= 0 && ftruncate(fd, st.st_size)) box_looked = false; // half an entry would hide those after it: looked for again before the next one comes
    if (fd >= 0) close(fd);
    return ok;
}
static bool left_box(void) { // early_lock is held: what the last run left for it comes first. False: the disk does not take it
    char p[1100];
    Buf box = {0};
    bool earlier = false; // what this run has is not in there
    pthread_mutex_lock(&line_mu);
    for (int i = 0; i < left.n; i++) earlier |= !left.v[i].at && !left.v[i].s;
    pthread_mutex_unlock(&line_mu);
    if (earlier && !read_file(early_path(p, BOX), &box) && errno != ENOENT) { buf_free(&box); return false; }
    while (atomic_load(&left_boxes)) {
        pthread_mutex_lock(&line_mu);
        int i = 0;
        while (i < left.n && left.v[i].at) i++;
        const Job j = i < left.n ? left.v[i] : (Job){0}; // nobody else takes one of these out without early_lock
        pthread_mutex_unlock(&line_mu);
        if (j.p && !(box.n && memmem(box.p, box.n, j.p, j.n)) && !box_add(j.p, j.n)) { buf_free(&box); return false; } // that program may have got further than its file in memory says. All of it: a piece goes (early_whole)
        pthread_mutex_lock(&line_mu);
        if (j.p) {
            for (i = 0; left.v[i].p != j.p;) i++; // a frame before it may have gone meanwhile (left_done), and its store may have been closed (line_without)
            if (left.v[i].s && j.all) lost_is(left.v[i].s, false); // all that it lacked is in there now
            ram_told(&left.v[i]); // else the next run would bring it behind what has come since, or after the box has been taken and is gone
            job_free(j), vec_del(&left, i);
        }
        pthread_mutex_unlock(&line_mu);
        atomic_fetch_sub(&left_boxes, 1);
    }
    buf_free(&box);
    return true;
}
static bool early_write(const u8 *e, size_t n) { return left_box() && box_add(e, n); } // early_lock is held
static bool early_put(const Buf *records) { // likewise
    size_t n;
    u8 *e = early_seal(records, &n);
    const bool ok = e && early_write(e, n);
    free(e);
    return ok;
}
// The program before this one was killed while the disk hung: what then stood in line (ram_add) gets its place now, before anybody reads what is there. A frame goes only to where nothing stands yet,
// or a piece of itself, an entry only into a box that lacks it: else that program had got further, or another one has written since
enum { FITS, FITS_NOT, NOT_NOW };
static int ram_frame(const Ram *h, const char *path, const u8 *f) {
    for (int i = 0; i < left.n; i++) if (left.v[i].at && left.v[i].ino == h->ino && str_eq(left.v[i].path, path)) return NOT_NOW; // one before it waits
    const int fd = open(path, O_RDWR | O_CLOEXEC);
    struct stat st;
    u8 is[4096];
    if (fd < 0) return errno == ENOENT ? FITS_NOT : NOT_NOW;
    int how = flock(fd, LOCK_EX | LOCK_NB) || fstat(fd, &st) ? NOT_NOW : (u64)st.st_ino == h->ino && (u64)st.st_size >= h->at ? FITS : FITS_NOT;
    for (u64 k = 0; how == FITS && k < h->n && h->at + k < (u64)st.st_size;) {
        const u64 n = MIN(MIN(sizeof is, h->n - k), (u64)st.st_size - h->at - k);
        if (!read_all(fd, is, n, (off_t)(h->at + k))) how = NOT_NOW;
        for (u64 i = 0; how == FITS && i < n; i++) if (is[i] && is[i] != f[k + i]) how = FITS_NOT;
        k += n;
    }
    if (how == FITS && !write_all(fd, f, h->n, (off_t)h->at)) how = NOT_NOW;
    close(fd);
    return how;
}
// A small file, unless somebody has written it since: a person with an editor, or another version of us
static bool ram_small(const Buf *b, size_t upto, const Ram *h, const char *path, const char *what) { // false: the disk does not take it
    struct stat st;
    Buf is = {0};
    bool ours = stat(path, &st) || (i64)st.st_mtim.tv_sec * 1000000000 + st.st_mtim.tv_nsec <= h->when;
    Ram k;
    if (!ours && read_file(path, &is)) for (size_t at = 0; at <= upto && !ours; at += sizeof k + k.path_n + k.n) { // or that program itself, an earlier one of its own or this very one: that it is there does not say that it stays when the power goes
        memcpy(&k, b->p + at, sizeof k);
        ours = k.at == RAM_FILE && k.path_n == h->path_n && !memcmp(b->p + at + sizeof k, path, h->path_n) && k.n == is.n && (!is.n || !memcmp(b->p + at + sizeof k + k.path_n, is.p, is.n));
    }
    buf_free(&is);
    const int why = !ours ? 0 : secrets_first(path) ? file_sure(path, h->at == RAM_GONE ? NULL : what, h->n, (int)h->mode) : errno ? errno : EIO;
    if (why) log_msg("store: cannot write %s: %s", path, strerror(why));
    return !why;
}
static bool ram_newer(const Buf *b, size_t at, const Ram *h, const char *path) { // comes the same small file once more, from here on?
    Ram k;
    for (; b->n - at >= sizeof k; at += sizeof k + k.path_n + k.n) {
        memcpy(&k, b->p + at, sizeof k);
        if (k.is != RAM_IS || k.n > b->n || k.path_n + k.n > b->n - at - sizeof k) return false;
        if (k.at >= RAM_TOLD && k.path_n == h->path_n && !memcmp(b->p + at + sizeof k, path, h->path_n)) return true;
    }
    return false;
}
static void ram_back(void) { // once, before there are other threads: they would take what this run puts there for what the last one left
    Buf b = {0};
    char *log = log_path(LOCAL), box[1100];
    atomic_store(&local_unsure, unsure_noted(log, LOCAL)), atomic_store(&box_unsure, unsure_noted(early_path(box, BOX), BOX));
    free(log);
    if (!run_path(ram_name, "line")) return;
    const int fd = open(ram_name, O_RDWR | O_CLOEXEC | O_NOFOLLOW);
    if (fd >= 0 && !flock(fd, LOCK_EX | LOCK_NB) && read_file(ram_name, &b)) {
        pthread_mutex_lock(&early_lock);
        int n = 0;
        Ram h = {0}, next;
        for (size_t at = 0, end; b.n - at >= sizeof h; at = end) {
            Buf all = {0}; // frames that follow each other are one write: the disk may hang still
            char path[1200] = "";
            for (end = at; b.n - end >= sizeof next; end += sizeof next + next.path_n + next.n, n++) {
                memcpy(&next, b.p + end, sizeof next);
                if (next.is != RAM_IS || next.path_n >= sizeof path || next.n > b.n || next.path_n + next.n > b.n - end - sizeof next) break;
                const char *its = b.p + end + sizeof next;
                if (end > at && (!h.at || h.at >= RAM_TOLD || next.at != h.at + all.n || next.ino != h.ino || next.path_n != h.path_n || memcmp(its, path, h.path_n))) break;
                if (end == at) h = next, memcpy(path, its, next.path_n), path[next.path_n] = 0;
                buf_add(&all, its + next.path_n, next.n);
            }
            if (end == at) break;
            const u8 *what = (const u8 *)(all.p ? all.p : "");
            const bool small = h.at >= RAM_TOLD;
            // The last one of each: what came before it may have been on the disk for certain, and the power may go between the two
            if (small && h.at != RAM_TOLD && !ram_newer(&b, end, &h, path) && !ram_small(&b, at, &h, path, (const char *)what)) {
                pthread_mutex_lock(&line_mu);
                refuse((Job){.path = path, .p = h.at == RAM_GONE ? NULL : (u8 *)what, .n = all.n, .mode = (int)h.mode, .when = h.when});
                pthread_mutex_unlock(&line_mu);
            }
            h.n = all.n;
            const bool entry = !small && !h.at;
            const int how = small ? FITS : !entry ? ram_frame(&h, path, what) : h.n <= EARLY_HEAD ? FITS_NOT : NOT_NOW; // an entry: see left_box
            if (how == NOT_NOW) { // the disk does not take it: it is kept, and comes there as soon as there is room
                Job j = {.p = xmalloc(h.n + 1), .n = h.n, .at = h.at, .ino = h.ino, .when = h.when, .mode = (int)h.mode, .path = entry ? NULL : xstrdup(path)};
                memcpy(j.p, what, h.n);
                pthread_mutex_lock(&line_mu);
                vec_push(&left, j);
                pthread_mutex_unlock(&line_mu);
                if (entry) atomic_fetch_add(&left_boxes, 1);
            }
            if (how == FITS_NOT) log_msg("store: what the last run had for %s does not fit any more", *path ? path : "the box");
            buf_free(&all);
        }
        left_box();
        pthread_mutex_unlock(&early_lock);
        if (b.n) log_msg("store: the disk hung when the program ended: of %d changes that it had not taken yet %d still wait", n, left.n + refused.n);
        pthread_mutex_lock(&line_mu);
        ram = fd;
        ram_over();
        pthread_mutex_unlock(&line_mu);
    } else {
        const int why = errno;
        if (fd >= 0 ? why != EWOULDBLOCK : why != ENOENT) set_aside(ram_name); // it cannot be read just now: this run begins its own, and does not write over that one. Else another program has it
        if (fd >= 0) close(fd);
    }
    buf_free(&b);
}
static bool early_add(char op, const char *key, const void *val, size_t n) { // likewise
    Buf b = {0};
    early_text(&b, op, key, val, n);
    const bool ok = early_put(&b);
    wipe(b.p, b.n);
    buf_free(&b);
    return ok;
}
// How far the box has been taken stands in the log, in one record with what came out of it. The box itself may be there again: the power went before it was certain
// that it is gone, or the log could not be written at once. Read a second time its orders, long carried out, would be carried out again. Each entry has a public
// key of its own: that of the first says which box it was, that of the last how far; then a 1, and the names of the files that the disk did not take, each with its NUL.
// So before it is written the box has to be on the disk whole: come back shorter it would not have the last one, and what is added to it later would count as taken (638)
#define EARLY_TAKEN "early-taken"
static bool early_sure(const char *path, Map m) { // early_lock is held. Once the disk has failed with it only a new file helps
    if (!atomic_load(&box_unsure) && name_sure(path, BOX, &box_unsure)) return true;
    if (!write_file(path, m.p, m.n, 0600) || !names_sure(dir_data())) return false;
    atomic_store(&box_unsure, false), unsure_note(path, BOX, false);
    return true;
}
static bool box_sure(void) { // with its name: it may be new
    char p[1100];
    struct stat st;
    early_path(p, BOX);
    if (name_sure(p, BOX, &box_unsure)) return names_sure(dir_data());
    pthread_mutex_lock(&early_lock);
    Map m = map_ours(p);
    const bool none = !m.p && (stat(p, &st) ? errno == ENOENT : !st.st_size), ok = none || (m.p && early_sure(p, m));
    if (none) atomic_store(&box_unsure, false), unsure_note(p, BOX, false);
    unmap(m);
    pthread_mutex_unlock(&early_lock);
    return ok;
}
static size_t early_entry(Map m, size_t at) { // how long the one that begins there is, 0: there is none
    if (m.n - at < EARLY_HEAD + TAG || get32(m.p + at) != EARLY_MAGIC) return 0;
    const u32 tn = get32(m.p + at + 4);
    return tn > EARLY_MAX || tn > m.n - at - EARLY_HEAD - TAG ? 0 : EARLY_HEAD + (size_t)tn + TAG;
}
static char *early_open(Map m, size_t at, const u8 secret[32], const u8 public[32], u32 *tn) { // malloc'd; NULL: it does not open
    static const u8 zero[12];
    const u8 *e = m.p + at;
    u8 shared[32], seal[32], *text = xmalloc((size_t)(*tn = get32(e + 4)) + 1);
    x25519(shared, secret, e + 8);
    early_seal_key(seal, shared, e + 8, public);
    const bool ok = chapoly_open(seal, zero, e, EARLY_HEAD, e + EARLY_HEAD, *tn, e + EARLY_HEAD + *tn, text);
    wipe(shared, 32); wipe(seal, 32);
    if (!ok) free(text), text = NULL;
    return (char *)text;
}
static char *early_next(Map m, size_t *at, const u8 secret[32], const u8 public[32], u32 *tn, int *closed) { // the next one from there on that opens, and where it is; malloc'd. NULL: there is none. One that is damaged says nothing true about how long it is: what comes behind it is looked for by its sign (as frame_behind does). closed: counts those
    bool passed = false;
    for (const u8 *p; m.n > *at && m.n - *at >= EARLY_HEAD + TAG; *at = (size_t)(p - m.p)) {
        const bool whole = early_entry(m, *at);
        char *text = whole ? early_open(m, *at, secret, public, tn) : NULL;
        if (text) { *closed += passed; return text; }
        passed = true;
        if (!(p = memmem(m.p + *at + 1, m.n - *at - 1, &(u32){EARLY_MAGIC}, 4))) { *closed += whole; break; } // else it is half of one, at the end
    }
    return NULL;
}
// Files of the box: which entry has the one that counts. After early_take those that the disk did not take: the box stays for them, and they are read from there
typedef struct { char *key; size_t at; bool before, gone; } Boxed; // before: this entry was taken by an earlier run. gone: deleted since, and the full disk has not let the box know
static Vec(Boxed) boxed; // early_lock is held
static atomic_int boxed_left; // how many there are after early_take: mostly none, and then nobody waits for that lock
static void boxed_del(int i) { free(boxed.v[i].key); vec_del(&boxed, i); }
static void boxed_drop(const char *key) { for (int i = boxed.n; i-- > 0;) if (str_eq(boxed.v[i].key, key)) boxed_del(i); }
static bool boxed_get(Map m, const u8 secret[32], const u8 public[32], const Boxed *f, Buf *out) {
    char op;
    const char *key, *val;
    u32 tn, kn, vn;
    char *text = early_entry(m, f->at) ? early_open(m, f->at, secret, public, &tn) : NULL;
    const bool ok = text && record(text, tn, &op, &key, &kn, &val, &vn) && op == 'F' && kn == strlen(f->key) && !memcmp(key, f->key, kn);
    if (ok) buf_add(out, val, vn);
    if (text) wipe(text, tn);
    free(text);
    return ok;
}
static bool boxed_find(const char *name, Buf *out) { // out may be NULL
    char p[1100];
    u8 secret[32], public[32];
    const Boxed *f = NULL;
    for (int i = 0; i < boxed.n && !f; i++) if (str_eq(boxed.v[i].key, name) && !boxed.v[i].gone) f = &boxed.v[i];
    if (!f || !out) return f;
    Map m = map_ours(early_path(p, "early.box"));
    early_secret(secret, public);
    const bool ok = m.p && boxed_get(m, secret, public, f, out);
    wipe(secret, 32);
    unmap(m);
    return ok;
}
static bool same_again(Db *r, const char *key) { // the word on it that stands now. False: it cannot be read
    Buf b = {0};
    const bool has = jmap_db_has(r, key), ok = !has || jmap_db_get(r, key, &b);
    if (ok && has) jmap_db_put(r, key, b.p ? b.p : "", b.n); else if (ok) add_record(r, 'D', key, NULL, 0);
    buf_wipe(&b);
    return ok;
}
// Which entries were taken stands behind the 1 as well, as one name that no file has: a sign, and the first bytes of each one's key. So it is known of each by itself, whatever has become of the first or
// the last one of them. A version that does not know of it passes over it
enum { TAKEN_SIGN = 1, TAKEN_EACH = 16 };
static void taken_name(const u8 *entry, char out[TAKEN_EACH + 1]) { for (int i = 0; i < TAKEN_EACH / 2; i++) snprintf(out + 2 * i, 3, "%02x", entry[8 + i]); }
static const char *taken_list(const Buf *mark) { // NULL: an older version has written it
    for (size_t n = 65; n < mark->n; n += strlen(mark->p + n) + 1) if (mark->p[n] == TAKEN_SIGN) return mark->p + n + 1;
    return NULL;
}
static bool taken_in(const char *list, const u8 *entry) {
    char name[TAKEN_EACH + 1];
    taken_name(entry, name);
    for (const char *const end = list + strlen(list); end - list >= TAKEN_EACH; list += TAKEN_EACH) if (!memcmp(list, name, TAKEN_EACH)) return true;
    return false;
}
static bool early_take(Db *r, Db *s, const char *ours) { // the key is there: everything into its place, in order; early_lock is held. False: the disk fails, and nothing is taken yet
    char p[1100], out[1100], k[1024];
    left_box(); // what the full disk does not take now is read from where it waits, behind what is in the box: there is room put by in the store, and none in the box
    Map m = map_ours(early_path(p, "early.box"));
    struct stat st;
    if (!m.p && (stat(p, &st) ? errno != ENOENT : st.st_size)) return false; // it is there and cannot be read just now: what it says would be done a second time by the next run
    if (!m.p && !atomic_load(&left_boxes)) { atomic_store(&box_taken, true); return true; }
    if (!x25519) { unmap(m); return true; }
    if (m.p && !early_sure(p, m)) { log_msg("store: the box cannot be brought to the disk: %s", strerror(errno)); unmap(m); return false; }
    u8 secret[32], public[32];
    int taken = 0, closed = 0;
    size_t from = 0;
    Buf mark = {0}, list = {0};
    if (!jmap_db_get(r, EARLY_TAKEN, &mark) && jmap_db_has(r, EARLY_TAKEN)) { unmap(m); return false; } // it cannot be read just now: all of the box would be done once more
    early_secret(secret, public);
    early_path(out, "out");
    const u8 *const upto = mark.n >= 64 && m.p ? memmem(m.p, m.n, mark.p + 32, 32) : NULL, *last = NULL;
    const bool known = mark.n >= 64 && m.n >= EARLY_HEAD && (upto || !memcmp(m.p + 8, mark.p, 32));
    const char *const before = taken_list(&mark);
    if (known) from = upto ? (size_t)(upto - m.p) : m.n;
    Vec(Map) all = {0}; // the box, and each that waits
    bool others = false; // one of these is of an earlier run: nobody else has it
    vec_push(&all, m);
    pthread_mutex_lock(&line_mu);
    for (int i = 0; i < left.n; i++) if (!left.v[i].at && left.v[i].p) { u8 *own = xmalloc(left.v[i].n); memcpy(own, left.v[i].p, left.v[i].n); vec_push(&all, ((Map){own, left.v[i].n})); others |= left.v[i].s != s; }
    pthread_mutex_unlock(&line_mu);
    while (boxed.n) boxed_del(boxed.n - 1);
    // What an earlier run took of it may not be on the disk yet, and may be lost when the power goes; and then the word on how far the box was taken must not be there without it. So it is said once more with that
    const bool sure = jmap_db_commit(r, true);
    bool unread = false;
    r->together++; // all of it, and how far that was, are one. Nobody else knows of r
    buf_ch(&list, TAKEN_SIGN);
    for (int part = 0; part < all.n; part++) {
        const Map its = all.v[part];
        u32 tn, kn, vn;
        const char *key, *val;
        char op, *text, name[TAKEN_EACH + 1];
        for (size_t at = 0; (text = early_next(its, &at, secret, public, &tn, &closed)); at += EARLY_HEAD + (size_t)tn + TAG) {
            const bool now = before ? !taken_in(before, its.p + at) : part || at >= from;
            if (!record(text, tn, &op, &key, &kn, &val, &vn)) closed++;
            else for (size_t in = 0; record(text + in, tn - in, &op, &key, &kn, &val, &vn); in += REC + (size_t)kn + vn) { // more than one: they belong together
                if (kn >= sizeof k) { closed++; continue; }
                memcpy(k, key, kn);
                k[kn] = 0;
                if (op == 'P' && now) jmap_db_put(r, k, val, vn);
                else if (op == 'D' && now) add_record(r, 'D', k, NULL, 0); // as in words_of
                else if ((op == 'P' || op == 'D') && !sure) unread |= !same_again(r, k);
                else if (op == 'F' || op == 'G' || op == 'N') boxed_drop(k); // the last word counts
                if (op == 'F' && !part) vec_push(&boxed, ((Boxed){xstrdup(k), at, !now, false}));
                if (op == 'G' && now) file_del(out, k);
                taken += now;
            }
            wipe(text, tn);
            free(text);
            taken_name(its.p + at, name), buf_str(&list, name);
            if (!part || !m.p) last = its.p + at + 8; // an older version goes by this one: the last one of the box, or where there is none of those that will make a new one
        }
    }
    if (s->early_lost) words_of(s, r, ours, false); // the box refused something: that an order was taken back, perhaps. It comes with the order, or a kill in between would leave that alone
    bool files = false;
    Buf lacks = {0};
    for (int i = boxed.n; i-- > 0;) {
        const Boxed *f = &boxed.v[i];
        bool wanted = !f->before || (known && mark.n == 64); // the version before did not write down which
        for (size_t n = 65; f->before && !wanted && n < mark.n; n += strlen(mark.p + n) + 1) wanted = str_eq(mark.p + n, f->key);
        Buf b = {0};
        if (wanted && !(f->before && file_there(out, f->key)) && boxed_get(m, secret, public, f, &b)) {
            files = true;
            if (!file_put(out, f->key, b.p ? b.p : "", b.n)) {
                file_del(out, f->key); // an older one under this name: whatever lies there after this is newer than what the box has
                buf_add(&lacks, f->key, strlen(f->key) + 1);
                buf_wipe(&b);
                continue; // it stays in the list
            }
        }
        buf_wipe(&b);
        boxed_del(i);
    }
    if (unread || (files && !(names_sure(out) && names_sure(dir_data())))) { // before the box goes, which has them too
        log_msg("store: what the box has is not on the disk for certain: %s", strerror(errno));
        r->together--, buf_free(&mark), buf_free(&lacks), buf_free(&list), wipe(secret, 32), unmap(m);
        for (int i = 1; i < all.n; i++) free((u8 *)all.v[i].p);
        vec_free(&all);
        return false;
    }
    if (last) {
        Buf now = {0};
        buf_add(&now, m.p ? m.p + 8 : last, 32), buf_add(&now, last, 32), buf_ch(&now, 1);
        if (lacks.n) buf_add(&now, lacks.p, lacks.n);
        buf_add(&now, list.p, list.n + 1); // with its NUL
        jmap_db_put(r, EARLY_TAKEN, now.p, now.n);
        buf_free(&now);
    }
    r->together--;
    buf_free(&mark);
    buf_free(&lacks);
    buf_free(&list);
    wipe(secret, 32);
    const bool box = m.p;
    unmap(m);
    for (int i = 1; i < all.n; i++) free((u8 *)all.v[i].p);
    vec_free(&all);
    const bool kept = jmap_db_commit(r, true), there = !atomic_load(&r->late_n);
    if (!there && r->own.n) r->own.v[r->own.n - 1].taken = true; // nobody else knows of r
    if ((!there && others) || r->pending.n) return false; // the store takes nothing either: what is of an earlier run waits where it is. Or it is too much for the line (HEAP), and killed then nobody would have it
    if (there) left_taken();
    atomic_store(&boxed_left, boxed.n);
    atomic_store(&box_taken, true);
    log_msg("store: %d entries from before the key was there, %d that do not open, %d files that the disk does not take", taken, closed, boxed.n);
    if (!kept && there) r->foul = true; // the box stays. What is written from now on must not outlive a power cut without what came out of it: the next run would take that once more, and lay it over what is newer
    if (!kept || boxed.n) return true; // it is looked at again
    if (!box) return true;
    if (closed) set_aside(p); else unlink(p);
    names_sure(dir_data());
    return true;
}
void jmap_db_early(Db *s, const char *prefix) {
    free(s->early);
    s->early = xstrdup(prefix);
    s->dear = true;
    pthread_mutex_lock(&line_mu); // what the last run left of it (left_own)
    Vec(Job) own = {0};
    for (int i = 0; i < s->own.n; i++) vec_push(&own, s->own.v[i]);
    s->own.n = 0;
    pthread_mutex_unlock(&line_mu);
    for (int i = 0; i < own.n; i++) atomic_fetch_sub(&s->late_n, 1), line_up(own.v[i]);
    vec_free(&own);
}
static bool add_record(Db *s, char op, const char *key, const void *p, size_t n) { // false: too large for a record
    if (!s || n > RECORD_MAX) return !s;
    bool now = false;
    pthread_mutex_lock(&s->lock);
    if (s->fd >= 0 && !s->together && s->pending.n > MAX_FRAME / 2) write_pending(s); // a frame has its limits. What belongs together comes whole, at the end
    if (!s->broken) {
        u8 head[REC] = {(u8)op};
        u32 kn = (u32)strlen(key);
        u64 h = key_hash(s, key, kn), at = s->pending.n;
        put32(head + 1, kn);
        put32(head + 5, (u32)n);
        buf_add(&s->pending, head, REC);
        buf_add(&s->pending, key, kn);
        buf_add(&s->pending, p, n);
        index_set(s, h, PENDING, at, op == 'P' ? (u32)(REC + kn + n) : GONE);
        if (s->fd < 0 && s->early && str_starts(key, s->early)) {
            if (s->together) early_text(&s->together_early, op, key, p, n);
            else {
                Buf b = {0};
                early_text(&b, op, key, p, n);
                line_early_up(s, &b, false);
                now = true;
            }
        }
    }
    pthread_mutex_unlock(&s->lock);
    if (now && never_waits) line_help(); else if (now) line_seen_to();
    return true;
}
bool jmap_db_put(Db *s, const char *key, const void *p, size_t n) { return add_record(s, 'P', key, p, n); }
void jmap_db_del(Db *s, const char *key) { if (jmap_db_has(s, key)) add_record(s, 'D', key, NULL, 0); }

// The live records, copied to a new file that then replaces the old one. The pen is held, and the lock only in between (alone: all the time). It is a picture of the store
// at one moment: as soon as anybody has put, deleted or written anything it is of no use, and the old file stays as it is. So nothing has to be brought together (1060)
static void compact(Db *s, bool alone) {
    Buf tmp = {0}, out = {0};
    buf_fmt(&tmp, "%s.new", s->path);
    int fd = open(tmp.p, O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    u8 key[32];
    u64 end = HEAD, next = 0;
    Vec(u64) frames = {0};
    // Under the new index only once all of it is there
    Db fresh = {.seed = s->seed, .cap = 1024};
    fresh.slots = xcalloc(fresh.cap, sizeof *fresh.slots);
    bool ok = fd >= 0 && !flock(fd, LOCK_EX | LOCK_NB) && new_file(fd, key);
    pthread_mutex_lock(&s->lock);
    const u64 of = s->next; // the picture is taken of this
    bool same = !s->pending.n && !atomic_load(&s->late_n);
    const int count = s->frames.n;
    if (!alone) pthread_mutex_unlock(&s->lock);
    for (int i = 0; ok && same && i <= count; i++) {
        if (i < count) {
            u8 head[FRAME];
            pthread_mutex_lock(&s->lock);
            u64 at = s->frames.v[i], size;
            pthread_mutex_unlock(&s->lock);
            if (!read_all(s->fd, head, FRAME, (off_t)at)) { ok = false; break; }
            size = FRAME + (u64)get32(head + 4) + TAG;
            u8 *f = xmalloc(size);
            char *text = NULL, op;
            const char *k, *v;
            u32 n = 0, kn, vn;
            if (read_all(s->fd, f, size, (off_t)at)) open_frame(s->key, s->name, f, size, &text, &n);
            if (out.n && (u64)out.n + n > MAX_FRAME) vec_push(&frames, end), ok = write_frame(fd, key, s->name, next++, &out, &end), out.n = 0; // both in one nobody would read
            pthread_mutex_lock(&s->lock);
            same = s->next == of && !s->pending.n;
            for (size_t p = 0; same && text && record(text + p, n - p, &op, &k, &kn, &v, &vn); p += REC + (size_t)kn + vn) {
                const Slot *e = find(s, key_hash(s, k, kn));
                if (e->size <= GONE || e->frame != (u32)i || e->at != p) continue;
                index_set(&fresh, e->hash, (u32)frames.n, out.n, e->size);
                buf_add(&out, text + p, e->size);
            }
            pthread_mutex_unlock(&s->lock);
            free(text);
            free(f);
        }
        if (ok && same && (out.n > SMALL / 4 || (i == count && out.n))) {
            vec_push(&frames, end);
            ok = write_frame(fd, key, s->name, next++, &out, &end);
            out.n = 0;
        }
    }
    // What is too dear to be lost has its room before the old file, with that of its own, goes. When the disk has none, that one's bytes are free right after
    const u64 room = ok && same && s->dear && !fallocate(fd, 0, (off_t)end, PUT_BY) ? end + PUT_BY : end;
    ok = ok && same && !fsync(fd);
    if (!alone) pthread_mutex_lock(&s->lock);
    // A frame that could not be read just now is missing in the new file: then the old one stays, too
    ok = ok && s->next == of && !s->pending.n && fresh.live == s->live && !rename(tmp.p, s->path);
    if (ok) {
        log_msg("store: %s: %llu bytes, now %llu", s->path, (unsigned long long)s->end, (unsigned long long)end);
        near_drop(s); // the new file has other frames at the same places
        close(s->fd); // its bytes are free with that, for room_for
        free(s->slots);
        vec_free(&s->frames);
        s->fd = fd;
        memcpy(s->key, key, 32);
        s->slots = fresh.slots; s->cap = fresh.cap; s->used = fresh.used; s->live = fresh.live; s->live_bytes = fresh.live_bytes;
        s->frames.v = frames.v; s->frames.n = frames.n; s->frames.cap = frames.cap;
        s->end = end; s->room = room; s->next = next;
        unsure_is(s, s->foul = false); // the new one is there for certain
        room_for(s, 0);
    }
    pthread_mutex_unlock(&s->lock);
    if (ok) { if (!names_sure(dir_data())) atomic_store(&s->synced, 0); } // then it is asked for again, see jmap_db_commit. Before anybody is told that what comes after it is on the disk: for that one needs the pen
    else {
        if (fd >= 0) { close(fd); unlink(tmp.p); }
        free(fresh.slots);
        vec_free(&frames);
    }
    wipe(key, 32);
    buf_free(&tmp);
    buf_free(&out);
}
void jmap_db_tidy(Db *s) {
    if (!s) return;
    pthread_mutex_lock(&s->pen);
    pthread_mutex_lock(&s->lock);
    // Not before the first reading is over, which goes by the old places. Whoever puts something meanwhile disturbs, and it is tried again the next time. But it has to come
    // to an end: when much has come together, nobody comes in between
    const bool thin = !s->broken && s->fd >= 0 && !s->texts.v && !s->pending.n && s->end > 2 * s->live_bytes + STORE_SPARE, much = s->end > 8 * s->live_bytes + (64 << 20);
    pthread_mutex_unlock(&s->lock);
    if (thin) compact(s, much);
    pthread_mutex_unlock(&s->pen);
}
static bool written_again(Db *s) { // the pen is held
    const bool line_too = s->dear; // nobody writes meanwhile. Of a store that is not dear nothing stands in line, and early_lock may be held (see "The order of the locks")
    if (line_too) pthread_mutex_lock(&line_run);
    const bool ok = all_again(s);
    if (line_too) pthread_mutex_unlock(&line_run);
    return ok;
}
bool jmap_db_commit(Db *s, bool durable) {
    if (!s) return true;
    pthread_mutex_lock(&s->lock);
    if (s->together) { pthread_mutex_unlock(&s->lock); return true; } // our own: at the end, all of it
    const bool own = !s->dear && s->fd >= 0;
    if (durable || own) { // the pen comes before the lock. Whoever has the same wish as somebody else waits here until that one has it done, and then finds nothing left to do
        pthread_mutex_unlock(&s->lock);
        pthread_mutex_lock(&s->pen);
        pthread_mutex_lock(&s->lock);
    }
    bool ok = !s->broken && (!s->pending.n || write_pending(s));
    for (bool more = own || (s->fd < 0 ? s->early != NULL : s->dear); more;) {
        pthread_mutex_unlock(&s->lock);
        const bool there = own ? own_seen_to(s) : durable ? line_seen_to() : caught_up();
        pthread_mutex_lock(&s->lock);
        more = there && !ok && !s->broken && s->fd >= 0; // it was too much for the line, and now there is room in it
        if (more) ok = !s->pending.n || write_pending(s); else ok &= there || s->fd < 0;
    }
    if (ok && s->fd >= 0) lost_is(s, false); // it is open by now, and has what the box had not
    const u64 upto = atomic_load(&s->written); // all of ours is among them: it has gone by now. What others write while the disk is busy is not certain with this
    const bool sync = ok && durable && s->fd >= 0 && (atomic_load(&s->synced) < upto || is_unsure(s));
    const bool box = ok && durable && s->fd < 0 && s->early, lost = s->early_lost;
    pthread_mutex_unlock(&s->lock);
    if (box) { // the keyring is closed. What is early lies in the box, and where there is no key for one nothing does: the next run finds no order, and carries none out
        char p[1100];
        ok = !access(early_path(p, "key.public"), F_OK) ? !lost && !atomic_load(&left_boxes) && box_sure() : true;
    }
    if (sync && !atomic_load(&s->synced) && !names_sure(dir_data())) ok = false; // the first time: the run before may have been killed right after it gave a store that was written anew its name (compact)
    else if (sync && ((is_unsure(s) && !written_again(s)) || !store_sure(s))) ok = false;
    else if (sync) atomic_store(&s->synced, upto); // under the pen
    if (durable || own) pthread_mutex_unlock(&s->pen);
    return ok;
}
void jmap_db_together(Db *s, bool on) {
    if (!s) return;
    if (on) {
        pthread_mutex_lock(&s->lock);
        if (!s->together && s->pending.n && !s->broken) write_pending(s); // what others have put before is a frame of its own
        s->together++;
        return; // the lock stays, until the end
    }
    const bool over = !--s->together, lines = s->fd < 0 ? s->early != NULL : s->dear;
    if (over) {
        if (s->pending.n && !s->broken) write_pending(s);
        if (s->together_early.n) line_early_up(s, &s->together_early, false);
    }
    const bool own = !s->dear && s->fd >= 0;
    pthread_mutex_unlock(&s->lock);
    if (over && (lines || own)) jmap_db_commit(s, false);
}
void jmap_db_hand_on(Db *s) {
    if (!s || pthread_mutex_trylock(&s->lock)) return;
    const bool any = s->dear && s->fd >= 0 && s->pending.n && !s->broken && !s->together;
    if (any) write_pending(s);
    pthread_mutex_unlock(&s->lock);
    if (any) line_help();
}
bool jmap_db_kept(Db *s) {
    if (!s) return true;
    if (pthread_mutex_trylock(&s->lock)) return false;
    bool ok = s->fd < 0 ? !s->early_lost && !line_early(s) : !s->broken && !s->pending.n && !atomic_load(&s->late_n);
    pthread_mutex_unlock(&s->lock);
    return ok;
}
bool jmap_db_settled(Db *s) {
    if (!s) return true;
    refused_again();
    if (!jmap_db_in_memory(s)) return jmap_db_commit(s, atomic_load(&local_unsure) && str_eq(s->name, LOCAL)); // till it is written once more nothing counts as certain (mail_to_disk)
    pthread_mutex_lock(&early_lock);
    bool room = left_box(); // first what it has refused
    pthread_mutex_unlock(&early_lock);
    pthread_mutex_lock(&s->lock);
    if (!room) {
        size_t waits = 0;
        pthread_mutex_lock(&line_mu);
        ram_all(); // there may be room by now
        for (int i = 0; i < left.n; i++) waits += !left.v[i].at && left.v[i].s == s ? left.v[i].n : 0;
        room = waits > FEW + 2 * s->early_merged; // not without end: of several versions of a record only the last one is needed (refused_by_box)
        pthread_mutex_unlock(&line_mu);
    }
    if (room && s->early_lost) { // all of them again, in their order and as one: what is in the box twice does no harm
        char op, k[1024];
        const char *key, *val;
        u32 kn, vn;
        Buf all = {0};
        for (size_t at = 0; record(s->pending.p + at, s->pending.n - at, &op, &key, &kn, &val, &vn); at += REC + (size_t)kn + vn) {
            if (kn >= sizeof k) continue;
            memcpy(k, key, kn);
            k[kn] = 0;
            if (str_starts(k, s->early)) early_text(&all, op, k, val, vn);
        }
        if (all.n) line_early_up(s, &all, true); else lost_is(s, false); // until it is written it is missing
    }
    pthread_mutex_unlock(&s->lock);
    line_seen_to();
    return !s->early_lost;
}
bool jmap_db_has(Db *s, const char *key) {
    if (!s) return false;
    pthread_mutex_lock(&s->lock);
    bool has = find(s, key_hash(s, key, strlen(key)))->size > GONE;
    pthread_mutex_unlock(&s->lock);
    return has;
}
bool jmap_db_get(Db *s, const char *key, Buf *out) {
    if (!s) return false;
    pthread_mutex_lock(&s->lock);
    Slot e = *find(s, key_hash(s, key, strlen(key)));
    char op;
    const char *k, *v, *from = NULL;
    u32 kn, vn, n = 0;
    if (e.size > GONE && e.frame == PENDING) from = s->pending.p, n = (u32)MIN(s->pending.n, (size_t)UINT32_MAX);
    else if (e.size > GONE) {
        u8 head[FRAME];
        const u64 at = s->frames.v[e.frame];
        for (int i = 0; s->near_size && i < COUNT(s->near) && !from; i++) if (s->near[i].text && s->near[i].at == at) from = s->near[i].text, n = s->near[i].n;
        Buf waits = {0};
        const bool here = !from && line_has(s, at, &waits); // asked first: what is not in line any more is in the file
        if (here || (!from && read_all(s->fd, head, FRAME, (off_t)at) && get32(head + 4) <= MAX_FRAME)) {
            size_t size = here ? waits.n : FRAME + (size_t)get32(head + 4) + TAG;
            u8 *f = here ? (u8 *)waits.p : xmalloc(size);
            char *text;
            if ((here || read_all(s->fd, f, size, (off_t)at)) && open_frame(s->key, s->name, f, size, &text, &n)) {
                if (s->near_size + n > 32u << 20) near_drop(s);
                near_out(s, s->near_last = (s->near_last + 1) % COUNT(s->near));
                s->near[s->near_last].at = at, s->near[s->near_last].text = text, s->near[s->near_last].n = n;
                s->near_size += n;
                from = text;
            }
            free(f);
        }
    }
    bool ok = from && e.at < n && record(from + e.at, n - e.at, &op, &k, &kn, &v, &vn) && kn == strlen(key) && !memcmp(k, key, kn);
    if (ok) buf_add(out, v, vn);
    if (s->dear) near_drop(s); // what waits here to be sent, and passwords, do not lie about
    pthread_mutex_unlock(&s->lock);
    return ok;
}
void jmap_db_close(Db *s) {
    if (!s) return;
    if (atomic_load(&s->early_lost)) jmap_db_settled(s); // there is no later
    jmap_db_commit(s, true);
    pthread_mutex_lock(&s->lock);
    if (s->dear && s->fd >= 0 && s->pending.n && !s->broken) s->late_size = 0, write_pending(s); // it was too much for the line (HEAP). There is no later any more: now all of it goes there, and with it to the next start
    pthread_mutex_unlock(&s->lock);
    line_without(s);
    jmap_db_tidy(s);
    free_store(s);
}
bool mail_to_disk(void) { // by the names of the files, without their locks: whoever holds one of those may be the interface
    static const char *const all[] = {"/out", "/secrets", ""};
    char p[1100];
    bool ok = line_seen_to() && !atomic_load(&early_lacks); // first what is still in line: the files are asked for by what stands in them. And nothing may be missing before they are
    pthread_mutex_lock(&line_mu);
    ok &= !left.n; // nor what the last run had, and a full disk does not take yet
    pthread_mutex_unlock(&line_mu);
    snprintf(p, sizeof p, "%s/" LOCAL ".log", dir_data());
    ok &= name_sure(p, LOCAL, &local_unsure);
    ok &= box_sure();
    for (int i = 0; i < COUNT(all); i++) snprintf(p, sizeof p, "%s%s", dir_data(), all[i]), ok &= sync_path(p);
    return ok;
}
void jmap_db_remove(const char *name) { // with what was once set aside of it
    char prefix[200], p[2200];
    size_t n = (size_t)snprintf(prefix, sizeof prefix, "%.150s.log", name);
    DIR *d = opendir(dir_data());
    for (struct dirent *e; d && (e = readdir(d));) {
        if (strncmp(e->d_name, prefix, n) || (e->d_name[n] && !str_starts(e->d_name + n, ".unreadable") && !str_starts(e->d_name + n, ".new"))) continue;
        snprintf(p, sizeof p, "%s/%s", dir_data(), e->d_name);
        unlink(p);
    }
    if (d) closedir(d);
    char *log = log_path(name);
    unsure_note(log, name, false);
    free(log);
}

// ── Blobs ───────────────────────────────────────────────────────
// File: "FOSTABLB" nonce(12) text tag(16); the name is a keyed hash, so that a
// listing of the directory says nothing.
enum { BLOB_HEAD = 20 };
static u64 blob_max = (u64)1 << 30, blob_all, blob_new; // blob_all: what lay there at the last look; written since the last look at the directory
static pthread_mutex_t blob_lock = PTHREAD_MUTEX_INITIALIZER;

static void blob_name(const char *dir, const char *key, Buf *path, u8 k[32]) {
    u8 h[32], names[32];
    derive("fosta names", (const u8 *)"blobs", 5, names);
    hmac(256, names, 32, key, strlen(key), h);
    derive("fosta blob", h, 32, k);
    buf_str(path, dir);
    for (int i = 0; i < 20; i++) buf_fmt(path, i == 0 ? "/%02x" : "%02x", h[i]);
}
static bool file_put(const char *dir, const char *key, const void *p, size_t n) {
    Buf path = {0}, f = {0};
    u8 k[32], tag[16], head[BLOB_HEAD] = "FOSTABLB";
    if (!jmap_key_known()) return false;
    make_dirs(dir);
    blob_name(dir, key, &path, k);
    random_bytes(head + 8, 12);
    buf_add(&f, head, BLOB_HEAD);
    f.p = xrealloc(f.p, f.cap = BLOB_HEAD + n + TAG + 1);
    chapoly_seal(k, head + 8, head, 8, p, n, (u8 *)f.p + BLOB_HEAD, tag);
    f.n += n;
    buf_add(&f, tag, TAG);
    bool ok = write_file_held(path.p, f.p, f.n, 0600);
    wipe(k, 32);
    buf_free(&path);
    buf_free(&f);
    return ok;
}
static bool file_get(const char *dir, const char *key, Buf *out, bool touch) {
    Buf path = {0};
    u8 k[32];
    if (!jmap_key_known()) return false; // and leave the file alone
    blob_name(dir, key, &path, k);
    Map m = map_ours(path.p);
    bool ok = false;
    if (m.p && m.n >= BLOB_HEAD + TAG && !memcmp(m.p, "FOSTABLB", 8)) {
        size_t n = m.n - BLOB_HEAD - TAG, old = out->n;
        out->p = xrealloc(out->p, out->cap = old + n + 1);
        ok = chapoly_open(k, m.p + 8, m.p, 8, m.p + BLOB_HEAD, n, m.p + BLOB_HEAD + n, (u8 *)out->p + old);
        if (ok) out->n += n;
        out->p[out->n] = 0;
    }
    if (m.p && !ok) unlink(path.p); // broken, or under another key: useless either way
    else if (ok && touch) utimensat(AT_FDCWD, path.p, NULL, 0); // recently used
    unmap(m);
    wipe(k, 32);
    buf_free(&path);
    return ok;
}
static void file_del(const char *dir, const char *key) {
    Buf path = {0};
    u8 k[32];
    if (!jmap_key_known()) return;
    blob_name(dir, key, &path, k);
    unlink(path.p);
    buf_free(&path);
}
static const char *sub_dir(char out[1100], const char *base, const char *sub) {
    snprintf(out, 1100, "%s/%s", base, sub);
    return out;
}
bool jmap_cache_put(const char *key, const void *p, size_t n) {
    char d[1100];
    pthread_mutex_lock(&blob_lock);
    u64 max = blob_max;
    pthread_mutex_unlock(&blob_lock);
    if (n > max / 4) return false; // one file must not push out all the others
    if (!file_put(sub_dir(d, dir_cache(), "blobs"), key, p, n)) return false;
    pthread_mutex_lock(&blob_lock);
    bool look = (blob_new += n) > max / 16;
    pthread_mutex_unlock(&blob_lock);
    if (look) jmap_cache_trim();
    return true;
}
bool jmap_cache_get(const char *key, Buf *out) { char d[1100]; return file_get(sub_dir(d, dir_cache(), "blobs"), key, out, true); }
bool jmap_cache_has(const char *key) { char d[1100]; return file_there(sub_dir(d, dir_cache(), "blobs"), key); }
void jmap_cache_del(const char *key) { char d[1100]; file_del(sub_dir(d, dir_cache(), "blobs"), key); }
static bool box_first(void) { char p[1100]; return !atomic_load(&box_taken) && (atomic_load(&left_boxes) || !access(early_path(p, "early.box"), F_OK)); }
static void boxed_told(void) { // early_lock is held
    for (int i = boxed.n; i-- > 0;) if (boxed.v[i].gone && early_add('N', boxed.v[i].key, NULL, 0)) boxed_del(i);
    atomic_store(&boxed_left, boxed.n);
}
// A file of 30 MB takes its time until the disk has it, and the window deletes such files. So once the box is empty and gone nobody waits for that lock meanwhile, but all comes out as if
// each had waited: whoever writes the same one again comes after it, and what is deleted while it is written goes as soon as it has its name (890)
typedef struct Writing { const char *key; bool gone; struct Writing *next; } Writing;
static Writing *writing; // early_lock is held
static pthread_cond_t written = PTHREAD_COND_INITIALIZER;
static atomic_int called_off; // so many of them are gone
static Writing *is_writing(const char *key) { Writing *w = writing; while (w && !str_eq(w->key, key)) w = w->next; return w; }
static bool going(const char *key) { // it may have its name already, and is not there all the same
    if (!atomic_load(&called_off)) return false;
    pthread_mutex_lock(&early_lock);
    const Writing *w = is_writing(key);
    const bool yes = w && w->gone;
    pthread_mutex_unlock(&early_lock);
    return yes;
}
static Vec(char *) this_run; // early_lock is held: the keys of what this run has written. Perhaps nobody has named it yet
static Vec(char *) forgotten; // and the paths of finished files that nothing named when all orders and letters had been read
static bool of_this_run(const char *dir, const char *path) {
    pthread_mutex_lock(&early_lock);
    bool is = false;
    for (int i = 0; i < this_run.n && !is; i++) {
        Buf own = {0};
        u8 k[32];
        blob_name(dir, this_run.v[i], &own, k);
        is = str_eq(own.p, path);
        wipe(k, 32), buf_free(&own);
    }
    pthread_mutex_unlock(&early_lock);
    return is;
}
bool jmap_kept_put(const char *key, const void *p, size_t n) {
    char d[1100], box[1100];
    line_deletes(key, true);
    pthread_mutex_lock(&early_lock); // so that nothing is added to the box while it is being emptied
    bool noted = false;
    for (int i = 0; i < this_run.n && !noted; i++) noted = str_eq(this_run.v[i], key);
    if (!noted) vec_push(&this_run, xstrdup(key));
    while (is_writing(key)) pthread_cond_wait(&written, &early_lock);
    const bool known = jmap_key_known() && !box_first();
    if (known) boxed_told();
    sub_dir(d, dir_data(), "out");
    bool ok;
    if (known && atomic_load(&box_taken) && !boxed.n && access(early_path(box, "early.box"), F_OK)) {
        Writing w = {key, false, writing}, **at = &writing;
        writing = &w;
        pthread_mutex_unlock(&early_lock);
        ok = file_put(d, key, p, n);
        pthread_mutex_lock(&early_lock);
        while (*at != &w) at = &(*at)->next;
        *at = w.next;
        if (w.gone) file_del(d, key), atomic_fetch_sub(&called_off, 1);
        pthread_cond_broadcast(&written);
    } else ok = known ? file_put(d, key, p, n) : early_add('F', key, p, n);
    pthread_mutex_unlock(&early_lock);
    if (known && ok) { // before anybody relies on it: what is left of a letter in parts is good for nothing without it
        ok = folders_sure(d, 3);
    }
    return ok;
}
bool jmap_kept_sure(void) { // the names of the kept files. Less than mail_to_disk, for what hangs on nothing else
    char d[1100];
    return folders_sure(sub_dir(d, dir_data(), "out"), 3) && box_sure(); // with the keyring closed they lie in there
}
static bool file_there(const char *dir, const char *key) {
    Buf path = {0};
    u8 k[32];
    if (!jmap_key_known()) return false;
    blob_name(dir, key, &path, k);
    bool has = !access(path.p, R_OK);
    wipe(k, 32);
    buf_free(&path);
    return has;
}
static bool in_box(const char *key, Buf *out) { // the disk did not take it when the box was opened
    if (!atomic_load(&boxed_left) || !jmap_key_known()) return false;
    pthread_mutex_lock(&early_lock);
    const bool has = boxed_find(key, out);
    pthread_mutex_unlock(&early_lock);
    return has;
}
bool jmap_kept_has(const char *key) { char d[1100]; return !going(key) && !line_deletes(key, false) && (file_there(sub_dir(d, dir_data(), "out"), key) || in_box(key, NULL)); }
static const char *said_sha(const char *key) { const char *s = str_starts(key, "back/") ? strstr(key, "/0/s") : NULL; return s ? s + 4 : NULL; } // of the bytes: mail_file_aside
static bool kept_right(const char *key, const void *p, size_t n) { char sha[44]; const char *s = said_sha(key); return !s || (kept_sha(p, n, sha), str_eq(sha, s)); }
bool jmap_kept_get(const char *key, Buf *out) {
    char d[1100];
    const size_t had = out->n;
    if (going(key) || line_deletes(key, false) || !(file_get(sub_dir(d, dir_data(), "out"), key, out, false) || in_box(key, out))) return false;
    if (kept_right(key, out->p + had, out->n - had)) return true;
    log_msg("store: a kept file does not hold what its name says");
    out->n = had;
    return false;
}
void jmap_kept_del(const char *key) { if (never_waits) line_up((Job){.gone = xstrdup(key)}), line_help(); else kept_del(key); } // after what was written down before it
static void kept_del(const char *key) {
    char d[1100];
    pthread_mutex_lock(&early_lock);
    Writing *w = is_writing(key);
    for (int i = this_run.n; i-- > 0;) if (str_eq(this_run.v[i], key)) { free(this_run.v[i]); vec_del(&this_run, i); }
    if (w && !w->gone) w->gone = true, atomic_fetch_add(&called_off, 1);
    if (jmap_key_known() && !box_first()) {
        file_del(sub_dir(d, dir_data(), "out"), key);
        for (int i = 0; i < boxed.n; i++) if (str_eq(boxed.v[i].key, key)) boxed.v[i].gone = true;
        boxed_told();
    } else early_add('G', key, NULL, 0);
    pthread_mutex_unlock(&early_lock);
}
// A kept file is written beside its place and gets its name when it is whole: "NAME.newPID-N". A run that was killed leaves such
// a one behind. Here lie the only copies of letters that have not gone yet, so everything has to be certain before one is deleted
static bool hex_name(const char *s) { return strspn(s, "0123456789abcdef") >= 40; }
static bool half_name(const char *s, long *pid) { // exactly that, and nothing behind it
    if (strspn(s, "0123456789abcdef") != 40 || strncmp(s + 40, ".new", 4)) return false;
    const char *p = s + 44;
    size_t a = strspn(p, "0123456789"), b = a && p[a] == '-' ? strspn(p + a + 1, "0123456789") : 0;
    if (!a || a > 9 || !b || p[a + 1 + b]) return false;
    *pid = strtol(p, NULL, 10);
    return *pid > 0;
}
static bool is_over(pid_t pid) { // or dead, and only not collected by its parent yet: such a one writes nothing any more
    char p[40];
    Buf b = {0};
    if (kill(pid, 0) && errno == ESRCH) return true;
    snprintf(p, sizeof p, "/proc/%d/stat", (int)pid);
    const char *name_ends = read_file(p, &b) ? strrchr(b.p, ')') : NULL; // "805 (fosta) Z ..."; the name may hold anything
    bool dead = name_ends && name_ends[1] == ' ' && (name_ends[2] == 'Z' || name_ends[2] == 'X');
    buf_free(&b);
    return dead;
}
static bool blob_whole(const char *path, const u8 k[32]) {
    Map m = map_ours(path);
    bool ok = false;
    if (m.p && m.n >= BLOB_HEAD + TAG && !memcmp(m.p, "FOSTABLB", 8)) {
        size_t n = m.n - BLOB_HEAD - TAG;
        u8 *text = xmalloc(n + 1);
        ok = chapoly_open(k, m.p + 8, m.p, 8, m.p + BLOB_HEAD, n, m.p + BLOB_HEAD + n, text);
        wipe(text, n);
        free(text);
    }
    unmap(m);
    return ok;
}
static int sweep(Db *s, const char *const *keys, int n, bool forgets, bool *certain) { // certain: nothing that nobody names is left, now or after the power goes // forgets: finished ones too, when nothing names them
    char dir[1100], p[1500];
    struct stat st;
    *certain = false;
    if (!s || !jmap_key_known() || jmap_key_lost()) return 0;
    pthread_mutex_lock(&s->lock);
    bool sure = s->fd >= 0 && !s->damaged && !s->torn && !s->broken; // open, so it is ours alone, and read to its end
    pthread_mutex_unlock(&s->lock);
    early_path(p, "early.box");
    if (!sure || !lstat(p, &st) || errno != ENOENT) { log_msg("store: not certain what is needed, so nothing is cleared up"); return 0; }
    struct { char name[41]; u8 k[32]; } *named = xcalloc((size_t)n + 1, sizeof *named);
    sub_dir(dir, dir_data(), "out");
    for (int i = 0; i < n; i++) {
        Buf path = {0};
        blob_name(dir, keys[i], &path, named[i].k);
        snprintf(named[i].name, sizeof named[i].name, "%s", path.p + path.n - 40);
        buf_free(&path);
    }
    int swept = 0, strange = 0, stays = 0;
    for (int i = forgotten.n; i--;) free(forgotten.v[i]);
    forgotten.n = 0;
    DIR *d = opendir(dir);
    bool whole_ = d || errno == ENOENT; // read to its end
    while (d) {
        errno = 0;
        struct dirent *const e = readdir(d);
        if (!e) { whole_ = !errno; break; }
        long pid;
        bool half = half_name(e->d_name, &pid);
        int at = -1;
        if (!hex_name(e->d_name) || (!half && e->d_name[40])) continue; // none of ours
        for (int i = 0; i < n && at < 0; i++) if (!memcmp(e->d_name, named[i].name, 40)) at = i;
        snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
        if (lstat(p, &st) || !S_ISREG(st.st_mode) || st.st_uid != getuid()) continue;
        if (!half) { // a finished one stays, whoever may have forgotten it, until an account is removed: it may be of that one, and nothing here could open it any more
            if (at >= 0 || of_this_run(dir, p)) continue;
            if (forgets) { if (!unlink(p)) swept++; else stays++, log_msg("store: out/%s cannot be deleted: %s", e->d_name, strerror(errno)); continue; }
            strange++, vec_push(&forgotten, xstrdup(p)), log_msg("store: nothing names out/%s, it stays", e->d_name);
            continue;
        }
        stays += at < 0; // until it is gone
        if (!is_over((pid_t)pid)) continue; // its writer lives, or somebody else has the number now: another time
        int fd = open(p, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) continue;
        if (!flock(fd, LOCK_EX | LOCK_NB)) { // else somebody is writing it whose number means nothing here: in another container
            char whole[1200];
            snprintf(whole, sizeof whole, "%s/%.40s", dir, e->d_name);
            // Killed just before it got its name: then it may be the only one there is, and without its name nobody would find it (588). It may have been killed before the disk
            // had it, too: with its name an empty file would be taken for the copy, after a power cut, and nobody would make another while there are still bytes to make it of (1100)
            if (at >= 0 && access(whole, F_OK) && blob_whole(p, named[at].k)) log_msg("store: out/%s is whole and still needed, %s", e->d_name, fsync(fd) || rename(p, whole) ? "it stays" : "it has its name now");
            else if (!unlink(p)) swept++, stays -= at < 0;
        }
        close(fd);
    }
    *certain = whole_ && !stays && !strange;
    if (d) { *certain &= !fsync(dirfd(d)); closedir(d); }
    for (int i = 0; i < n; i++) wipe(named[i].k, 32);
    free(named);
    if (swept || strange) log_msg("store: %d %s of earlier runs cleared up, %d finished ones that nothing names", swept, forgets ? "files" : "half-written files", strange);
    return swept;
}
int jmap_kept_sweep(Db *s, const char *const *keys, int n) { bool certain; return sweep(s, keys, n, false, &certain); }
int jmap_kept_sweep_all(Db *s, const char *const *keys, int n, bool *certain) { return sweep(s, keys, n, true, certain); }
int jmap_kept_noted(void) { pthread_mutex_lock(&early_lock); const int n = this_run.n; pthread_mutex_unlock(&early_lock); return n; }
int jmap_kept_forgotten_gone(void) {
    char dir[1100];
    int gone = 0;
    if (!jmap_key_known()) return 0;
    sub_dir(dir, dir_data(), "out");
    for (int i = 0; i < forgotten.n; i++) { gone += !of_this_run(dir, forgotten.v[i]) && !unlink(forgotten.v[i]); free(forgotten.v[i]); }
    forgotten.n = 0;
    return gone;
}

typedef struct { i64 used; u64 size; char name[48]; } Old;
static int by_age(const void *a, const void *b) {
    i64 x = ((const Old *)a)->used, y = ((const Old *)b)->used;
    return (x > y) - (x < y);
}
void jmap_cache_limit(u64 bytes) {
    pthread_mutex_lock(&blob_lock);
    blob_max = bytes;
    pthread_mutex_unlock(&blob_lock);
}
u64 jmap_cache_size(void) {
    pthread_mutex_lock(&blob_lock);
    u64 n = blob_all + blob_new;
    pthread_mutex_unlock(&blob_lock);
    return n;
}
void jmap_cache_trim(void) {
    char d[1100];
    DIR *dir = opendir(sub_dir(d, dir_cache(), "blobs"));
    if (!dir) return;
    pthread_mutex_lock(&blob_lock); // not while the disk is waited for: the settings ask how much it is (jmap_cache_size)
    const u64 max = blob_max, had = blob_new;
    pthread_mutex_unlock(&blob_lock);
    Vec(Old) all = {0};
    u64 total = 0;
    struct stat st;
    for (struct dirent *e; (e = readdir(dir));) {
        if (fstatat(dirfd(dir), e->d_name, &st, AT_SYMLINK_NOFOLLOW) || !S_ISREG(st.st_mode)) continue;
        if (strlen(e->d_name) != 40) { // left over by a crash in the middle of writing
            if (st.st_mtim.tv_sec < time(NULL) - 3600) unlinkat(dirfd(dir), e->d_name, 0);
            continue;
        }
        Old o = {.used = st.st_mtim.tv_sec * 1000 + st.st_mtim.tv_nsec / 1000000, .size = (u64)st.st_size};
        memcpy(o.name, e->d_name, 41);
        vec_push(&all, o);
        total += o.size;
    }
    if (total > max) {
        qsort(all.v, (size_t)all.n, sizeof *all.v, by_age);
        for (int i = 0; i < all.n && total > max / 10 * 8; i++)
            if (!unlinkat(dirfd(dir), all.v[i].name, 0)) total -= all.v[i].size;
    }
    pthread_mutex_lock(&blob_lock);
    blob_all = total;
    blob_new -= MIN(had, blob_new);
    pthread_mutex_unlock(&blob_lock);
    vec_free(&all);
    closedir(dir);
}
