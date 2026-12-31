#include "mail/store.h"
#include "crypto/crypto.h"
#include "sys/sys.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

// ── The key ─────────────────────────────────────────────────────
// One master key; every file has its own, derived with the salt in its header.
// Asking for it can take minutes, when the keyring wants its password first. So the
// one who asks holds ask_lock, and the answer lies under key_lock, which nobody holds for long.
static pthread_mutex_t key_lock = PTHREAD_MUTEX_INITIALIZER, ask_lock = PTHREAD_MUTEX_INITIALIZER;
static bool have_master, key_lost, key_full, key_unsure; // unsure: a new one could not be brought to the disk for certain, though it may be read back
// Tests of single modules bring only secret_get
extern __attribute__((weak)) char *secret_read(const char *account, const char *kind, SecretStatus *status);
extern __attribute__((weak)) const char *secret_why(void);
extern __attribute__((weak)) bool secret_full(void);
extern __attribute__((weak)) void secret_del(const char *account, const char *kind);
static u8 master[32];

// ── Secrets, without being stuck in the question ────────────────
// The call runs in a thread nobody waits for any longer than they want to
typedef struct { atomic_int refs; pthread_mutex_t mu; pthread_cond_t cv; bool done, ok, full; char *account, *kind, *value; const void *dirs; SecretStatus st; char why[768]; } Question; // dirs: see dirs_stay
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
typedef enum { ASK_READ, ASK_SAVE, ASK_DELETE } Asking;
static void question_ask(Question *q, Asking what) {
    char *got = NULL;
    SecretStatus st = SECRET_LATER;
    bool ok;
    if (what == ASK_SAVE) ok = secret_set(q->account, q->kind, q->value);
    else if (what == ASK_DELETE) { if (secret_del) secret_del(q->account, q->kind); ok = true; }
    else {
        got = secret_read ? secret_read(q->account, q->kind, &st) : secret_get(q->account, q->kind);
        if ((ok = got)) st = SECRET_READ;
        else if (!secret_read) st = SECRET_ABSENT;
    }
    pthread_mutex_lock(&q->mu);
    if (what == ASK_READ) q->value = got;
    q->ok = ok;
    q->st = st;
    q->full = !ok && secret_full && secret_full();
    snprintf(q->why, sizeof q->why, "%s", ok || !secret_why ? "" : secret_why());
    q->done = true;
    pthread_cond_signal(&q->cv);
    pthread_mutex_unlock(&q->mu);
    if (what == ASK_SAVE) atomic_fetch_sub(&saves, 1);
}
static void *question_run(Question *q, Asking what) { dirs_stay(q->dirs); question_ask(q, what); question_drop(q); return NULL; }
static void *question_read(void *q) { return question_run(q, ASK_READ); }
static void *question_save(void *q) { return question_run(q, ASK_SAVE); }
static void *question_delete(void *q) { return question_run(q, ASK_DELETE); }
static bool question(Asking what, const char *account, const char *kind, const char *value, char **got, SecretStatus *st, char why[768], bool *full, const atomic_bool *stop) {
    Question *q = xcalloc(1, sizeof *q);
    atomic_init(&q->refs, 2);
    pthread_mutex_init(&q->mu, NULL);
    pthread_cond_init(&q->cv, NULL);
    q->account = xstrdup(account); q->kind = xstrdup(kind); q->value = value ? xstrdup(value) : NULL;
    q->st = SECRET_LATER;
    q->dirs = dirs_here();
    pthread_t t;
    if (what == ASK_SAVE) atomic_fetch_add(&saves, 1);
    if (!stop || pthread_create(&t, NULL, what == ASK_SAVE ? question_save : what == ASK_DELETE ? question_delete : question_read, q)) { question_ask(q, what); question_drop(q); }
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
    pthread_mutex_unlock(&q->mu);
    question_drop(q);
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
    if (question(ASK_SAVE, "cache", "key", text.p, NULL, NULL, NULL, &full, stop)) back = jmap_secret_read("cache", "key", NULL, NULL, stop);
    bool ok = back && str_eq(back, text.p);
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
    bool kept = jmap_anything_kept(), full = false; // full: the keyring is open, and only the disk has no room (678)
    if (old && strlen(old) < 100 && base64_decode(old, strlen(old), &raw) && raw.n == 32) {
        u8 want[32];
        check_value((const u8 *)raw.p, want);
        bool known = read_file(check_path(p), &check) && check.n == 16;
        if (!known && (key_unsure || !kept) && !question(ASK_SAVE, "cache", "key", old, NULL, NULL, NULL, &full, stop)) log_msg("store: the new key is not on the disk for certain, nothing is sealed with it"); // before its first use it is brought there once more: the run that made it may have been killed between the renaming and the sync of the folder, and only a power cut would show that (612). key_unsure: only whoever holds ask_lock writes it
        else if (!known || !memcmp(check.p, want, 16)) {
            key_unsure = false;
            if (!known) write_file(p, want, 16, 0600);
            key_is((const u8 *)raw.p);
        } else log_msg("store: the keyring has another key than the one our files were written with");
    } else if (!old && st == SECRET_ABSENT && !kept) new_key(stop);
    pthread_mutex_lock(&key_lock);
    if (st != SECRET_ABSENT) key_full = full;
    key_lost = secret_read && (st == SECRET_LOST || (st == SECRET_ABSENT && kept));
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
static void names_sure(const char *dir);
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
bool jmap_key_known(void) {
    pthread_mutex_lock(&key_lock);
    bool ok = have_master;
    pthread_mutex_unlock(&key_lock);
    return ok;
}
void jmap_key_forget(void) { // for tests: as at the start of the program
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
enum { HEAD = 32, FRAME = 28, TAG = 16, REC = 9, MAX_FRAME = 1 << 26, SMALL = 1 << 20, VERSION = 2 };
#define FRAME_MAGIC 0x4D415246u

#ifndef STORE_SPARE
#define STORE_SPARE (4ull << 20) // so much history may lie in a file before it is written anew. The simulator has it done with a few KB already (tests/sim/README.md)
#endif

typedef struct { u64 hash; u64 at; u32 size; u32 frame; } Slot; // at: of the record within its frame's text; size 0: free, 1: deleted
struct Db {
    pthread_mutex_t lock;   // stays where it is; jmap_db_unlock swaps all that follows
    pthread_mutex_t pen;    // so does this. Whoever waits for the disk has it, to bring the file there or to write it anew, and mostly not the lock: the window takes that one with
                            // every frame, and this one never (890). It comes before the lock; fd and key of an open file change only under both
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
    bool damaged, broken, dirty;
    int together;           // jmap_db_together: whoever holds the lock is not done yet
    u64 dirt;               // while it is opened: up to there
    bool torn;              // the end of the file was never finished: what stood there is not known
    char *early;            // keys that begin with this are too dear to be only in memory
    bool early_lost;        // and yet one is: the disk did not take it
    Buf together_early;     // those of them that were put between (s, true) and (s, false): one entry, when it ends
    Vec(char *) texts;      // decoded frames, until jmap_db_loaded
    Vec(u32) text_n;
    Buf untold;             // came out of the box, and the disk did not take it: jmap_db_each has to come by it all the same
    struct { u64 at; char *text; u32 n; } near[64]; int near_last; size_t near_size; // the frames that were read last, until something is written: whoever asks for thousands finds them in a few
    bool taking;            // what is written now was made in an earlier run: jmap_db_each has to come by it too
};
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
static bool write_frame(int fd, const u8 key[32], const char *name, u64 number, const Buf *text, u64 *end) {
    size_t total = FRAME + text->n + TAG;
    u8 *f = xmalloc(total), aad[128];
    put32(f, FRAME_MAGIC);
    put32(f + 4, (u32)text->n);
    put64(f + 8, number);
    random_bytes(f + 16, 12);
    chapoly_seal(key, f + 16, aad, bound(aad, f, name), (const u8 *)text->p, text->n, f + FRAME, f + FRAME + text->n);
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
static bool read_log(Db *s, const u8 *file, size_t n) { // false: nothing of it can be read
    u64 at = HEAD;
    while (frame_head(file + at, n - at)) {
        vec_push(&s->frames, at);
        at += FRAME + (u64)get32(file + at + 4) + TAG;
    }
    s->end = at;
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
    for (int i = 0; i < count; i++) if (s->texts.v[i]) good = i + 1;
    if (good < count) { // the end of the file is torn
        s->end = s->frames.v[good];
        s->frames.n = s->texts.n = s->text_n.n = good;
    }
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
static void names_sure(const char *dir) { // a file that was just made or renamed has its name for certain only then: not every file system writes it down with the file
    int fd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) return;
    fsync(fd);
    close(fd);
}
static char *log_path(const char *name) {
    Buf b = {0};
    buf_fmt(&b, "%s/%s.log", dir_data(), name);
    return b.p;
}
static void free_store(Db *s) {
    if (s->fd >= 0) close(s->fd);
    near_drop(s);
    for (int i = 0; i < s->texts.n; i++) free(s->texts.v[i]);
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
static Db *db_file(const char *name) { // the key is there
    Db *s = db_new(name);
    s->fd = open(s->path, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    struct stat st;
    if (s->fd < 0 || flock(s->fd, LOCK_EX | LOCK_NB) || fstat(s->fd, &st)) {
        log_msg("store: cannot use %s: %s", s->path, strerror(errno));
        free_store(s);
        return NULL;
    }
    Map m = map_file(s->path);
    bool readable = false;
    if (m.p && m.n >= HEAD && !memcmp(m.p, "FOSTALOG", 8) && get32(m.p + 8) == VERSION) {
        derive("fosta log", m.p + 16, 16, s->key);
        readable = read_log(s, m.p, m.n);
    }
    unmap(m);
    if (readable && s->dirt) end_clean(s, s->dirt);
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
static bool early_take(Db *r);
bool jmap_db_unlock(Db *s, const char *ours, const atomic_bool *stop) {
    static pthread_mutex_t one = PTHREAD_MUTEX_INITIALIZER; // two workers may come with the same wish
    if (!jmap_db_in_memory(s) || !load_master(stop)) return false;
    pthread_mutex_lock(&one);
    Db *r = jmap_db_in_memory(s) ? db_file(s->name) : NULL;
    if (r) {
        pthread_mutex_lock(&s->lock);
        pthread_mutex_lock(&early_lock);
        r->taking = true;
        const bool taken = early_take(r);
        r->taking = false;
        pthread_mutex_unlock(&early_lock);
        if (!taken) { // the disk fails: everything stays as it was, and is tried again
            pthread_mutex_unlock(&s->lock);
            free_store(r);
            pthread_mutex_unlock(&one);
            return false;
        }
        char op, k[1024];
        const char *key, *val;
        u32 kn, vn;
        for (size_t at = 0; record(s->pending.p + at, s->pending.n - at, &op, &key, &kn, &val, &vn); at += REC + (size_t)kn + vn) {
            const Slot *e = find(s, key_hash(s, key, kn));
            if (kn >= sizeof k || !e->size || e->at != at) continue;
            memcpy(k, key, kn);
            k[kn] = 0;
            if (op == 'D') { if (str_starts(k, ours)) jmap_db_del(r, k); } // the box may not have it, for the disk was full
            else if (str_starts(k, ours) || !jmap_db_has(r, k)) jmap_db_put(r, k, val, vn);
        }
        jmap_db_commit(r, true);
        // s becomes what r is; r takes the old content along. Others may be waiting for the lock, so nobody touches that
        enum { FROM = offsetof(Db, fd), REST = sizeof(Db) - FROM };
        char old[REST];
        memcpy(old, (char *)s + FROM, REST);
        memcpy((char *)s + FROM, (char *)r + FROM, REST);
        memcpy((char *)r + FROM, old, REST);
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
static void squeeze(Db *s) { // in memory only: what is overwritten must not pile up
    if (s->pending.n < SMALL + 2 * s->live_bytes + 2 * s->kept_gone) return;
    s->kept_gone = 0;
    Buf out = {0};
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
static bool write_pending(Db *s) {
    if (s->fd < 0) { squeeze(s); return true; }
    u64 at = s->end, size = FRAME + s->pending.n + TAG;
    room_for(s, size);
    if (!write_frame(s->fd, s->key, s->name, s->next, &s->pending, &s->end)) {
        log_msg("store: cannot write %s: %s", s->path, strerror(errno));
        end_clean(s, MIN(s->end + size, s->room));
        // Tried again with the next commit. Too much of it: stop, and the file stays as it was, whole
        if (s->pending.n > MAX_FRAME / 2) s->broken = true;
        return false;
    }
    vec_push(&s->frames, at);
    s->next++;
    s->room = MAX(s->room, s->end);
    // They are found in the new frame from now on
    index_frame(s, (u32)s->frames.n - 1, s->pending.p, s->pending.n);
    if (s->taking) {
        vec_push(&s->texts, s->pending.p);
        vec_push(&s->text_n, (u32)s->pending.n);
        s->pending = (Buf){0};
    }
    s->pending.n = 0;
    if (s->pending.cap > SMALL) buf_free(&s->pending);
    return s->dirty = true;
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
    static bool looked; // once in a run; early_lock is held
    struct stat st;
    u8 head[8];
    off_t at = 0;
    if (looked) return true;
    if (fstat(fd, &st)) return false;
    while (st.st_size - at >= EARLY_HEAD + TAG && read_all(fd, head, 8, at) && get32(head) == EARLY_MAGIC && get32(head + 4) <= st.st_size - at - EARLY_HEAD - TAG)
        at += EARLY_HEAD + (off_t)get32(head + 4) + TAG;
    return looked = at == st.st_size || !ftruncate(fd, at);
}
static void early_text(Buf *out, char op, const char *key, const void *val, size_t n) {
    u8 head[REC] = {(u8)op};
    put32(head + 1, (u32)strlen(key));
    put32(head + 5, (u32)n);
    buf_add(out, head, REC);
    buf_add(out, key, strlen(key));
    buf_add(out, val, n);
}
static bool early_put(const Buf *records) { // early_lock is held
    static const u8 zero[12]; // every entry has a key of its own
    Buf public = {0};
    char p[1100];
    const size_t tn = records->n;
    if (!x25519 || tn > EARLY_MAX || !read_file(early_path(p, "key.public"), &public) || public.n != 32) { buf_free(&public); return false; }
    u8 secret[32], shared[32], seal[32], *e = xmalloc(EARLY_HEAD + tn + TAG);
    put32(e, EARLY_MAGIC);
    put32(e + 4, (u32)tn);
    random_bytes(secret, 32);
    x25519(e + 8, secret, (const u8[32]){9});
    x25519(shared, secret, (const u8 *)public.p);
    early_seal_key(seal, shared, e + 8, (const u8 *)public.p);
    chapoly_seal(seal, zero, e, EARLY_HEAD, (const u8 *)records->p, tn, e + EARLY_HEAD, e + EARLY_HEAD + tn);
    int fd = open(early_path(p, "early.box"), O_RDWR | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
    struct stat st = {.st_size = -1};
    bool ok = fd >= 0 && early_whole(fd) && !fstat(fd, &st) && write(fd, e, EARLY_HEAD + tn + TAG) == (ssize_t)(EARLY_HEAD + tn + TAG);
    if (fd >= 0 && !ok && ftruncate(fd, st.st_size)) {} // half an entry would hide those after it
    if (fd >= 0) close(fd);
    wipe(secret, 32); wipe(shared, 32); wipe(seal, 32);
    free(e);
    buf_free(&public);
    return ok;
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
static atomic_bool box_unsure; // the disk has failed with it. Asked a second time it says that all is well, whatever it has forgotten: then only a new file helps
static bool early_sure(const char *path, Map m) {
    if (!sync_path(path)) atomic_store(&box_unsure, true);
    if (atomic_load(&box_unsure) && !write_file(path, m.p, m.n, 0600)) return false;
    atomic_store(&box_unsure, false);
    return true;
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
    Map m = map_file(early_path(p, "early.box"));
    early_secret(secret, public);
    const bool ok = m.p && boxed_get(m, secret, public, f, out);
    wipe(secret, 32);
    unmap(m);
    return ok;
}
static bool early_take(Db *r) { // the key is there: everything into its place, in order; early_lock is held. False: the disk fails, and nothing is taken yet
    char p[1100], out[1100], k[1024];
    Map m = map_file(early_path(p, "early.box"));
    struct stat st;
    if (!m.p && (stat(p, &st) ? errno == ENOENT : !st.st_size)) { atomic_store(&box_taken, true); return true; }
    if (!m.p) return false; // it is there and cannot be read just now: what it says would be done a second time by the next run
    if (!x25519) { unmap(m); return true; }
    if (!early_sure(p, m)) { log_msg("store: the box cannot be brought to the disk: %s", strerror(errno)); unmap(m); return false; }
    u8 secret[32], public[32];
    int taken = 0, closed = 0;
    size_t from = 0, last = SIZE_MAX;
    Buf mark = {0};
    early_secret(secret, public);
    early_path(out, "out");
    const bool known = jmap_db_get(r, EARLY_TAKEN, &mark) && mark.n >= 64 && m.n >= EARLY_HEAD && !memcmp(m.p + 8, mark.p, 32);
    if (known) {
        from = m.n;
        for (size_t at = 0, n; (n = early_entry(m, at)); at += n) if (!memcmp(m.p + at + 8, mark.p + 32, 32)) from = at + n;
    }
    while (boxed.n) boxed_del(boxed.n - 1);
    for (size_t at = 0, size; (size = early_entry(m, at)); at += size) {
        u32 tn, kn, vn;
        const char *key, *val;
        char op, *text = early_open(m, at, secret, public, &tn);
        const bool now = at >= from;
        if (!text || !record(text, tn, &op, &key, &kn, &val, &vn)) closed++;
        else for (size_t in = 0; record(text + in, tn - in, &op, &key, &kn, &val, &vn); in += REC + (size_t)kn + vn) { // more than one: they belong together
            if (kn >= sizeof k) { closed++; continue; }
            memcpy(k, key, kn);
            k[kn] = 0;
            if (op == 'P' && now) jmap_db_put(r, k, val, vn);
            else if (op == 'D' && now) jmap_db_del(r, k);
            else if (op == 'F' || op == 'G' || op == 'N') boxed_drop(k); // the last word counts
            if (op == 'F') vec_push(&boxed, ((Boxed){xstrdup(k), at, !now, false}));
            if (op == 'G' && now) file_del(out, k);
            taken += now;
        }
        if (text) wipe(text, tn);
        free(text);
        last = at;
    }
    bool files = false;
    Buf left = {0};
    for (int i = boxed.n; i-- > 0;) {
        const Boxed *f = &boxed.v[i];
        bool wanted = !f->before || (known && mark.n == 64); // the version before did not write down which
        for (size_t n = 65; f->before && !wanted && n < mark.n; n += strlen(mark.p + n) + 1) wanted = str_eq(mark.p + n, f->key);
        Buf b = {0};
        if (wanted && !(f->before && file_there(out, f->key)) && boxed_get(m, secret, public, f, &b)) {
            files = true;
            if (!file_put(out, f->key, b.p ? b.p : "", b.n)) {
                file_del(out, f->key); // an older one under this name: whatever lies there after this is newer than what the box has
                buf_add(&left, f->key, strlen(f->key) + 1);
                buf_wipe(&b);
                continue; // it stays in the list
            }
        }
        buf_wipe(&b);
        boxed_del(i);
    }
    if (last != SIZE_MAX) {
        Buf now = {0};
        buf_add(&now, m.p + 8, 32), buf_add(&now, m.p + last + 8, 32), buf_ch(&now, 1);
        if (left.n) buf_add(&now, left.p, left.n);
        jmap_db_put(r, EARLY_TAKEN, now.p, now.n);
        buf_free(&now);
    }
    buf_free(&mark);
    buf_free(&left);
    wipe(secret, 32);
    unmap(m);
    if (files) names_sure(out), names_sure(dir_data()); // before the box goes, which has them too
    atomic_store(&boxed_left, boxed.n);
    atomic_store(&box_taken, true);
    log_msg("store: %d entries from before the key was there, %d that do not open, %d files that the disk does not take", taken, closed, boxed.n);
    const bool kept = jmap_db_commit(r, true);
    if (r->pending.n) buf_add(&r->untold, r->pending.p, r->pending.n);
    if (!kept || boxed.n) return true; // the box stays, and is looked at again
    if (closed) set_aside(p); else unlink(p);
    names_sure(dir_data());
    return true;
}
void jmap_db_early(Db *s, const char *prefix) {
    free(s->early);
    s->early = xstrdup(prefix);
    s->dear = true;
}
static void add_record(Db *s, char op, const char *key, const void *p, size_t n) {
    if (!s || n > MAX_FRAME / 4) return;
    pthread_mutex_lock(&s->lock);
    if (s->fd >= 0 && s->pending.n > (s->together ? MAX_FRAME / 4 * 3 - SMALL : MAX_FRAME / 2)) write_pending(s); // a frame has its limits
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
                pthread_mutex_lock(&early_lock);
                if (!early_add(op, key, p, n)) s->early_lost = true;
                pthread_mutex_unlock(&early_lock);
            }
        }
    }
    pthread_mutex_unlock(&s->lock);
}
void jmap_db_put(Db *s, const char *key, const void *p, size_t n) { add_record(s, 'P', key, p, n); }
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
    bool same = !s->pending.n;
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
        if (same && (out.n > SMALL / 4 || (i == count && out.n))) {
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
        room_for(s, 0);
    }
    pthread_mutex_unlock(&s->lock);
    if (ok) names_sure(dir_data()); // before anybody is told that what comes after it is on the disk: for that one needs the pen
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
bool jmap_db_commit(Db *s, bool durable) {
    if (!s) return true;
    pthread_mutex_lock(&s->lock);
    if (s->together) { pthread_mutex_unlock(&s->lock); return true; } // our own: at the end, all of it
    if (durable) { // the pen comes before the lock. Whoever has the same wish as somebody else waits here until that one has it done, and then finds nothing left to do
        pthread_mutex_unlock(&s->lock);
        pthread_mutex_lock(&s->pen);
        pthread_mutex_lock(&s->lock);
    }
    bool ok = !s->broken && (!s->pending.n || write_pending(s));
    const bool sync = ok && durable && s->dirty && s->fd >= 0;
    if (sync) s->dirty = false; // what others write while the disk is busy makes it true again: that is not certain with this
    pthread_mutex_unlock(&s->lock);
    if (sync && fdatasync(s->fd)) {
        ok = false;
        pthread_mutex_lock(&s->lock);
        s->dirty = true;
        pthread_mutex_unlock(&s->lock);
    }
    if (durable) pthread_mutex_unlock(&s->pen);
    return ok;
}
void jmap_db_together(Db *s, bool on) {
    if (!s) return;
    if (on) {
        pthread_mutex_lock(&s->lock);
        if (!s->together) jmap_db_commit(s, false); // what others have put before is a frame of its own
        s->together++;
        return; // the lock stays, until the end
    }
    if (!--s->together) {
        jmap_db_commit(s, false);
        if (s->together_early.n) {
            pthread_mutex_lock(&early_lock);
            if (!early_put(&s->together_early)) s->early_lost = true;
            pthread_mutex_unlock(&early_lock);
            wipe(s->together_early.p, s->together_early.n);
            buf_free(&s->together_early);
        }
    }
    pthread_mutex_unlock(&s->lock);
}
bool jmap_db_kept(Db *s) {
    if (!s) return true;
    if (pthread_mutex_trylock(&s->lock)) return false;
    bool ok = s->fd < 0 ? !s->early_lost : !s->broken && !s->pending.n;
    pthread_mutex_unlock(&s->lock);
    return ok;
}
bool jmap_db_settled(Db *s) {
    if (!s) return true;
    if (!jmap_db_in_memory(s)) return jmap_db_commit(s, false);
    pthread_mutex_lock(&s->lock);
    if (s->early_lost) { // all of them again, in their order and as one: what is in the box twice does no harm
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
        pthread_mutex_lock(&early_lock);
        s->early_lost = all.n && !early_put(&all);
        pthread_mutex_unlock(&early_lock);
        if (all.p) wipe(all.p, all.n);
        buf_free(&all);
    }
    bool ok = !s->early_lost;
    pthread_mutex_unlock(&s->lock);
    return ok;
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
        if (!from && read_all(s->fd, head, FRAME, (off_t)at) && get32(head + 4) <= MAX_FRAME) {
            size_t size = FRAME + (size_t)get32(head + 4) + TAG;
            u8 *f = xmalloc(size);
            char *text;
            if (read_all(s->fd, f, size, (off_t)at) && open_frame(s->key, s->name, f, size, &text, &n)) {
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
    jmap_db_commit(s, true);
    jmap_db_tidy(s);
    free_store(s);
}
bool mail_to_disk(void) { // by the names of the files, without their locks: whoever holds one of those may be the interface
    static const char *const all[] = {"/local.log", "/early.box", "/out", "/secrets", ""};
    char p[1100];
    bool ok = true;
    for (int i = 0; i < COUNT(all); i++) {
        snprintf(p, sizeof p, "%s%s", dir_data(), all[i]);
        if (sync_path(p)) continue;
        ok = false;
        if (i == 1) atomic_store(&box_unsure, true);
    }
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
    Map m = map_file(path.p);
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
static bool box_first(void) { char p[1100]; return !atomic_load(&box_taken) && !access(early_path(p, "early.box"), F_OK); }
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
bool jmap_kept_put(const char *key, const void *p, size_t n) {
    char d[1100], box[1100];
    pthread_mutex_lock(&early_lock); // so that nothing is added to the box while it is being emptied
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
        static atomic_bool once;
        names_sure(d);
        if (!atomic_exchange(&once, true)) names_sure(dir_data());
    }
    return ok;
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
bool jmap_kept_has(const char *key) { char d[1100]; return !going(key) && (file_there(sub_dir(d, dir_data(), "out"), key) || in_box(key, NULL)); }
bool jmap_kept_get(const char *key, Buf *out) { char d[1100]; return !going(key) && (file_get(sub_dir(d, dir_data(), "out"), key, out, false) || in_box(key, out)); }
void jmap_kept_del(const char *key) {
    char d[1100];
    pthread_mutex_lock(&early_lock);
    Writing *w = is_writing(key);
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
    Map m = map_file(path);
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
int jmap_kept_sweep(Db *s, const char *const *keys, int n) {
    char dir[1100], p[1500];
    struct stat st;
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
    int swept = 0, strange = 0;
    time_t before = time(NULL) - 60; // what this run has just written nobody has named yet
    DIR *d = opendir(dir);
    for (struct dirent *e; d && (e = readdir(d));) {
        long pid;
        bool half = half_name(e->d_name, &pid);
        int at = -1;
        if (!hex_name(e->d_name) || (!half && e->d_name[40])) continue; // none of ours
        for (int i = 0; i < n && at < 0; i++) if (!memcmp(e->d_name, named[i].name, 40)) at = i;
        snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
        if (lstat(p, &st) || !S_ISREG(st.st_mode) || st.st_uid != getuid()) continue;
        if (!half) { // a finished one is never deleted here, whoever may have forgotten it
            if (at < 0 && st.st_mtime < before) strange++, log_msg("store: nothing names out/%s, it stays", e->d_name);
            continue;
        }
        if (!is_over((pid_t)pid)) continue; // its writer lives, or somebody else has the number now: another time
        int fd = open(p, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) continue;
        if (!flock(fd, LOCK_EX | LOCK_NB)) { // else somebody is writing it whose number means nothing here: in another container
            char whole[1200];
            snprintf(whole, sizeof whole, "%s/%.40s", dir, e->d_name);
            // Killed just before it got its name: then it may be the only one there is, and without its name nobody would find it (588). It may have been killed before the disk
            // had it, too: with its name an empty file would be taken for the copy, after a power cut, and nobody would make another while there are still bytes to make it of (1100)
            if (at >= 0 && access(whole, F_OK) && blob_whole(p, named[at].k)) log_msg("store: out/%s is whole and still needed, %s", e->d_name, fsync(fd) || rename(p, whole) ? "it stays" : "it has its name now");
            else if (!unlink(p)) swept++;
        }
        close(fd);
    }
    if (d) closedir(d);
    for (int i = 0; i < n; i++) wipe(named[i].k, 32);
    free(named);
    if (swept || strange) log_msg("store: %d half-written files of earlier runs cleared up, %d finished ones that nothing names", swept, strange);
    return swept;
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
    pthread_mutex_lock(&blob_lock);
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
    if (total > blob_max) {
        qsort(all.v, (size_t)all.n, sizeof *all.v, by_age);
        for (int i = 0; i < all.n && total > blob_max / 10 * 8; i++)
            if (!unlinkat(dirfd(dir), all.v[i].name, 0)) total -= all.v[i].size;
    }
    blob_all = total;
    blob_new = 0;
    vec_free(&all);
    pthread_mutex_unlock(&blob_lock);
    closedir(dir);
}
