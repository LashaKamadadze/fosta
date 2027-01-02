// Letters survive a crash: while one is open, a copy of it lies in our data
// directory, sealed with a key from the secret store. It goes away when the
// letter is sent, closed or thrown away. A thread of its own does the writing.
// The same for a form that is being filled in: an event, a contact.
#include "app/compose.h"
#include "app/shell.h"
#include "mail/draft_json.h"
#include "base/loop.h"
#include "crypto/crypto.h"
#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdatomic.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define SEALED ".sealed" // beside a copy: Encrypt has been switched on since it was written

// ── The writing thread ──────────────────────────────────────────
enum { JOB_RESTORE = 0, JOB_TRY = -1, JOB_AFRESH = -2, JOB_LOOK = -3, JOB_REMOVE = -4 }; // look: try, if anything waits for the key; remove: only `old`
typedef struct { int num; char *json; int seal; char *old; bool after; int bare; } Job; // bare: see Standing; after: the letter was taken back or its open version is asked away, and that has to be on the disk first; num > 0: the letter, json NULL: remove it, and old; seal: of the note when it was pushed
// How it stands with each open letter. why: errno, or one of these; old: its file of an earlier run, needed until the new one is written
enum { WHY_LOCKED = 0, WHY_GONE = -1, WHY_CHIP = -2, WHY_HANGS = -3 }; // chip: no keyring, and what seals the file of secrets does not answer just now
// seal: how often Encrypt was switched on since a copy that says so was written; while it is not 0 a file beside the copy says it
// bare: errno, the words are kept, and a file of the letter has no copy: it is there only as long as the person leaves the original where it is, so that is said (keep_bare)
typedef struct { int num; KeepState is; int why; char *old; int seal, bare; } Standing;
typedef struct { int num; char *name, *path; Buf b; u64 sum; } Aside; // sum: of what has to lie at path; a file too large for the letter's copy: it is written first, sealed, under a name that the copy says (mail_file_aside)
static void push_job(int num, char *json, char *old, bool after, int bare);
static void push(int num, char *json);
static void gone(const char *path);
static void outs_gone(const char *path, const char *json);
#define TAKEN ".out-" // and behind it the mark of a file that was taken out since the copy was written
static struct {
    pthread_mutex_t lock;
    pthread_cond_t more, idle;
    Vec(Job) jobs;
    Vec(Standing) notes;
    Vec(Aside) asides;
    bool running, busy;
    u32 session;
    char dir[1100];
} k = {.lock = PTHREAD_MUTEX_INITIALIZER, .more = PTHREAD_COND_INITIALIZER, .idle = PTHREAD_COND_INITIALIZER};

// ── The key. Only the thread touches it ─────────────────────────
// While the keyring is locked, or the key is gone although letters sealed with it are still here,
// nothing is replaced: the files stay, the letters live in memory, and we look again later.
typedef enum { KEY_UNKNOWN, KEY_HERE, KEY_LATER, KEY_GONE } KeyState;
static u8 key[32];
static int key_why; // errno, when it is the disk that stands in the way, else WHY_…
static KeyState key_is;
static bool key_odd; // something stands there, and it is no key
static double ask_again;
static atomic_bool asking; // the keyring has been asked, and may be waiting for somebody to type its password

static void show_state(void *user) {
    (void)user;
    for (int i = 0; i < app.composers.n; i++) {
        Composer *c = app.composers.v[i];
        if (c->taken_back && keep_state(c->num) == KEEP_DONE) mail_have_again(c->taken_back), c->taken_back = 0;
        if (!c->dead && keep_state(c->num) == KEEP_DONE) mail_letter_kept(c->d.letter, c->d.rev);
        compose_redraw(c);
    }
}
static void write_again(void *user);
static void again_soon(void *user) { // a disk makes no noise when there is room again. Sooner where a file is only being read still
    static int timer;
    if (user) { timer = 0; write_again(NULL); return; }
    bool reads = false;
    for (int i = 0; i < app.composers.n; i++) reads |= !app.composers.v[i]->dead && keep_bare(app.composers.v[i]->num) == EAGAIN;
    if (timer && reads) loop_cancel(timer), timer = 0;
    if (!timer) timer = loop_timer(reads ? 1 : 10, again_soon, &timer);
}
static Standing *note_of(int num) { for (int i = 0; i < k.notes.n; i++) if (k.notes.v[i].num == num) return &k.notes.v[i]; return NULL; } // under the lock
static void tell(int num, bool ok, int why, int bare) {
    char *old = NULL;
    bool news = false;
    pthread_mutex_lock(&k.lock);
    Standing *n = note_of(num); // NULL: the letter has gone meanwhile
    bool newer = false;
    for (int i = 0; i < k.jobs.n; i++) newer |= k.jobs.v[i].num == num;
    if (n && !newer) {
        news = true;
        n->is = ok ? KEEP_DONE : KEEP_FAILED;
        n->why = why, n->bare = ok ? bare : 0;
    }
    if (n && ok) old = n->old, n->old = NULL;
    pthread_mutex_unlock(&k.lock);
    if (old) gone(old);
    free(old);
    if (news) loop_post(show_state, NULL);
    if (ok ? bare : why > 0 || why == WHY_CHIP) loop_post(again_soon, NULL);
}
static bool foreign(const char *name) { // a letter from an earlier run
    char mine[16];
    snprintf(mine, sizeof mine, "%08x-", k.session);
    return !strchr(name, '.') && !str_starts(name, mine);
}
static int waiting_files(void) {
    DIR *d = opendir(k.dir);
    int n = 0;
    for (struct dirent *e; d && (e = readdir(d));) n += foreign(e->d_name);
    if (d) closedir(d);
    return n;
}
static void set_aside(const char *path) { // never over an earlier one, never thrown away
    char to[1500];
    for (int i = 0; i < 1000; i++) {
        snprintf(to, sizeof to, "%s.unreadable-%d", path, i);
        if (access(to, F_OK)) { rename(path, to); return; }
    }
}
static void set_all_aside(void) {
    DIR *d = opendir(k.dir);
    for (struct dirent *e; d && (e = readdir(d));) {
        if (!foreign(e->d_name)) continue;
        char path[1400];
        snprintf(path, sizeof path, "%s/%s", k.dir, e->d_name);
        set_aside(path);
    }
    if (d) closedir(d);
}
static const char *check_path(void) {
    static char p[1200];
    snprintf(p, sizeof p, "%.1000s/key.check", k.dir);
    return p;
}
static void check_of(const u8 secret[32], u8 out[32]) { hmac(256, secret, 32, "fosta letters", 13, out); }
static bool new_key(void) {
    Buf e = {.p = xmalloc(128), .cap = 128};
    random_bytes(key, 32);
    base64_encode(key, 32, false, &e);
    char *stands = NULL;
    bool ok = secret_make(APP_ID, "open-letters", e.p, &stands);
    e.n = 0;
    ok = ok && strlen(stands) < 100 && base64_decode(stands, strlen(stands), &e) && e.n == 32;
    if (ok) memcpy(key, e.p, 32); // ours, or that of another process
    if (stands) wipe(stands, strlen(stands));
    free(stands);
    wipe(e.p, e.cap);
    buf_free(&e);
    u8 check[32];
    check_of(key, check);
    make_dirs(k.dir);
    if (!ok) return false;
    ok = write_file(check_path(), check, 16, 0600);
    key_why = ok ? 0 : errno;
    return ok;
}
static int disk_trouble(void) { // errno when nothing can be written there
    char p[1200];
    snprintf(p, sizeof p, "%.1000s/try", dir_data());
    u8 page[4096] = {0};
    bool ok = write_file(p, page, sizeof page, 0600);
    int why = ok ? 0 : errno ? errno : EIO;
    if (ok) unlink(p);
    return why;
}
static void start_afresh(void *user) { (void)user; push(JOB_AFRESH, NULL); }
static void say_locked(void *user) {
    (void)user;
    if (app.ui) ui_toast(app.ui, tr("Your keyring is locked. Unfinished letters come back when it is open."), NULL, NULL, NULL);
}
static void say_chip(void *user) { // letters from before are waiting for it
    (void)user;
    if (app.ui) ui_toast(app.ui, tr("This computer’s security chip does not answer. Unfinished letters come back when it does."), NULL, NULL, NULL);
}
static void say_gone(void *user) {
    (void)user;
    if (app.ui) ui_toast(app.ui, tr("The key to your unfinished letters is gone. They stay on the disk, but cannot be opened."), tr("Use a new key"), start_afresh, NULL);
}
static void look_again(void *user) { (void)user; push(JOB_LOOK, NULL); }
static void wait_for_key(void *user) { // user: the time has come
    static int timer;
    if (user) { timer = 0; look_again(NULL); }
    else if (!timer) timer = loop_timer(300, wait_for_key, &timer);
}
static void wait_for_chip(void *user) {
    static int timer;
    if (user) { timer = 0; look_again(NULL); }
    else if (!timer) timer = loop_timer(10, wait_for_chip, &timer);
}
static void all_again(void *user);
static bool have_key(void) {
    if (key_is == KEY_HERE) return true;
    if (key_is && key_why <= 0 && now_s() < ask_again) return false; // the question of the keyring is not asked at every stroke
    SecretStatus is = SECRET_LATER;
    key_why = 0;
    atomic_store(&asking, true);
    char *s = secret_read(APP_ID, "open-letters", &is);
    atomic_store(&asking, false);
    Buf b = {.p = xmalloc(128), .cap = 128}, known = {0};
    KeyState was = key_is;
    int files = waiting_files();
    bool good = s && strlen(s) < 100 && base64_decode(s, strlen(s), &b) && b.n == 32;
    key_odd = s && !good;
    if (good) {
        u8 want[32];
        check_of((const u8 *)b.p, want);
        // Another key than the one these letters were sealed with opens nothing
        if (files && read_file(check_path(), &known) && known.n == 16 && memcmp(known.p, want, 16)) key_is = KEY_GONE;
        else {
            memcpy(key, b.p, 32);
            make_dirs(k.dir);
            write_file(check_path(), want, 16, 0600);
            key_is = KEY_HERE;
        }
    } else switch (is) {
    case SECRET_READ: key_is = KEY_GONE; break; // what stands there is no key: it stays until the person wants a new one
    case SECRET_ABSENT: key_is = files ? KEY_GONE : new_key() ? KEY_HERE : KEY_LATER; break;
    case SECRET_LATER: key_is = KEY_LATER; break; // nobody can tell: nothing takes its place
    }
    if (s) wipe(s, strlen(s));
    free(s);
    wipe(b.p, b.cap);
    buf_free(&b), buf_free(&known);
    if (key_is == KEY_HERE) {
        if (was) loop_post(all_again, NULL); // whoever has asked for it, as the next letter to be written does: what waited for the key comes now, for nobody asks again
        return true;
    }
    // Without a keyring the key lies on the same disk as the letters
    if (key_is == KEY_LATER && !key_why && secret_store() == SECRET_FILE && !(key_why = disk_trouble())) key_why = WHY_CHIP;
    if (key_is == KEY_GONE) key_why = WHY_GONE;
    ask_again = now_s() + (key_why == WHY_CHIP ? 5 : 299); // nobody is asked for anything there: soon again
    if (key_is != was && (files || key_odd)) loop_post(key_is == KEY_GONE ? say_gone : key_why == WHY_CHIP ? say_chip : say_locked, NULL);
    if (key_is == KEY_LATER) loop_post(key_why == WHY_CHIP ? wait_for_chip : wait_for_key, NULL);
    return false;
}
static void path_of(int num, char *out, int n) { snprintf(out, (size_t)n, "%.1000s/%08x-%d", k.dir, k.session, num); }

// What a letter answers, forwards and was saved as is kept by its name on the server: our own numbers are new in each run
typedef struct { Draft d; char *path, *links[LINKS]; int links_in[LINKS]; Vec(Was) was; i64 at; bool over, unsent; char *beside; int held, taken_back; bool called; } Kept; // called: it was on its way, and has just been called off by one_of_each; held, beside, taken_back: see Composer. at: when it was written, for those of an earlier version, which are not counted; over: there is a later one of the same letter
static const char *const link_keys[LINKS] = {"answers", "forwards", "saved"}, *const link_in_keys[LINKS] = {"answersIn", "forwardsIn", "savedIn"};
static int *link_of(Draft *d, int i) { return i == LINK_ANSWERS ? &d->reply_to_email : i == LINK_FORWARDS ? &d->forward_email : &d->draft_email; }
static char *link_name(const Composer *c, int i, int *in) { // malloc'd
    const Email *e = email_get(*link_of((Draft *)&c->d, i));
    *in = e ? e->account : c->links_in[i];
    return e ? mail_name(e) : c->links[i] ? xstrdup(c->links[i]) : NULL;
}
bool links_wait(const Composer *c) { return c->links[0] || c->links[1] || c->links[2]; }
bool links_find(Composer *c, bool now) { // now: no longer waiting for what is not here yet. True: something has changed
    if (!links_wait(c)) return false;
    enum { PATIENCE = 10 }; // seconds: without a server nobody says that everything has been read
    bool late = now || now_s() - c->links_since > PATIENCE, news = false;
    for (int i = 0; i < LINKS; i++) {
        if (!c->links[i]) continue;
        const Account *a = account_get(c->links_in[i]);
        int found = email_find(c->links_in[i], c->links[i]);
        if (!found && i == LINK_SAVED) found = draft_find(c->links_in[i], c->d.mark); // it has another name since: each version gets a new one
        if (!found && !late && !(a && a->state == ACC_OK && a->sync >= 1)) continue;
        *link_of(&c->d, i) = found;
        free(c->links[i]);
        c->links[i] = NULL;
        news = true;
    }
    return news;
}
typedef struct { char *json, *path, id[24]; int rev; bool told, wanted, open; } KeptForm; // told: a message says that it is there; wanted: by its button; open: and nobody has turned to it yet (form_asleep)
typedef struct { Vec(Kept) v; Vec(KeptForm) forms; double since; u64 sure, called; bool told; } Found; // sure, called: see bring_back
static void forms_found(KeptForm *v, int n);
static void forms_again(void);
// The end can come between any two steps, so the same letter may lie in several copies, and in the outbox as well. It counts once: the outbox before
// the copies (mail_posted), and of these the last one that was written
static bool same_letter(const Draft *a, const Draft *b) { return *a->letter && *b->letter ? str_eq(a->letter, b->letter) : a->mark && b->mark && str_eq(a->mark, b->mark); }
static void kept_free(Kept *k_) {
    draft_free(&k_->d);
    for (int i = 0; i < LINKS; i++) free(k_->links[i]);
    for (int i = 0; i < k_->was.n; i++) free(k_->was.v[i].mark);
    vec_free(&k_->was);
    free(k_->path), free(k_->beside);
}
// The last one that was written, whatever order the directory gives them in
static bool later(const Kept *a, const Kept *b) { return a->d.rev != b->d.rev ? a->d.rev > b->d.rev : a->at != b->at ? a->at > b->at : strcmp(a->path, b->path) > 0; }
static void one_of_each(Found *f) {
    for (int i = 0; i < f->v.n; i++) {
        Kept *old = &f->v.v[i], *last = old;
        for (int j = 0; j < f->v.n; j++) if (same_letter(&f->v.v[j].d, &old->d) && later(&f->v.v[j], last)) last = &f->v.v[j];
        if (last == old) continue;
        // Encrypt may have been switched on in any of them, and then all names that it ever had here are looked for on the server
        old->over = true;
        last->d.encrypt |= old->d.encrypt;
        if (old->d.mark && !str_eq(old->d.mark, last->d.mark)) vec_push(&last->was, ((Was){xstrdup(old->d.mark), old->d.account}));
        for (int k_ = 0; k_ < old->was.n; k_++) vec_push(&last->was, old->was.v[k_]);
        old->was.n = 0;
    }
    for (int i = f->v.n; i-- > 0;) {
        Kept *old = &f->v.v[i];
        if (sent_opens(&old->d)) { kept_free(old); vec_del(&f->v, i); continue; } // the disk takes too long: the file stays where it is, and the next start looks at it
        bool goes = old->over;
        for (int j = 0; j < app.composers.n && !goes; j++) { // the files are looked at once more when the keyring opens
            const Composer *c = app.composers.v[j];
            if (c->dead || !same_letter(&c->d, &old->d)) continue;
            pthread_mutex_lock(&k.lock);
            const Standing *s = note_of(c->num);
            goes = !(s && s->old && str_eq(s->old, old->path));
            pthread_mutex_unlock(&k.lock);
            if (goes && old->d.rev <= c->d.rev) break;
            goes = false, kept_free(old); // it came out of this very file, which it still needs; or nobody can say
            vec_del(&f->v, i);
            old = NULL;
            break;
        }
        if (!old) continue;
        const int said = goes ? -1 : mail_unsent(&old->d);
        const OutItem was = goes ? (OutItem){0} : outbox_last(old->d.letter, 0);
        char *mark = goes || !old->d.mark ? NULL : xstrdup(old->d.mark);
        if (!goes && (old->taken_back = mail_posted_join(&old->d)) && mark && !str_eq(mark, old->d.mark)) vec_push(&old->was, ((Was){mark, old->d.account})), mark = NULL;
        free(mark);
        if (!goes && (old->taken_back || !mail_posted(&old->d))) { if (said >= 0) old->unsent = said; old->called = was.id && was.state != 2 && !mail_outbox_has(old->d.letter); continue; } // it was sent, by all that the person saw, and lies open again
        if (!goes) mail_letter_kept(old->d.letter, INT_MAX);
        push_job(JOB_REMOVE, NULL, old->path, false, 0), old->path = NULL;
        kept_free(old);
        vec_del(&f->v, i);
    }
}
// Copies that are older than what was saved among the drafts, for the disk had been full, or so slow that the end came first. The newer one stays as it is: the copy opens beside it, as a letter of its own, or
// its first words would take the place of the newer ones, and who throws it away would throw them away. That holds with Encrypt as well: the newer words may be nowhere else. But where the order to take the
// open ones away has outlived this, it is the letter itself. As long as the disk is full this very copy is found at each start, so it gets the same number and the same mark each time; and when something
// was saved under those too, it is older than that as well. Was it sent, or is there a copy of the later one, it does not open
static void take_newest(Kept *k_);
static bool needs(int num, const char *path) { // it came out of this very file, and is not written anew yet
    pthread_mutex_lock(&k.lock);
    const Standing *s = note_of(num);
    const bool is = s && s->old && str_eq(s->old, path);
    pthread_mutex_unlock(&k.lock);
    return is;
}
static void set_beside(Found *f) {
    for (int i = f->v.n; i-- > 0;) {
        Kept *k_ = &f->v.v[i];
        bool over = false, needed = false; // needed: it lies open beside the newer one already, for the files are looked at once more when the keyring opens
        for (int c = 0; c < app.composers.n && !needed; c++) needed = !app.composers.v[c]->dead && needs(app.composers.v[c]->num, k_->path);
        if (needed) { kept_free(k_); vec_del(&f->v, i); continue; }
        take_newest(k_);
        for (int level = 0; level < 50 && !over && k_->d.mark && *k_->d.letter && !draft_was_sealed(k_->d.mark) && draft_saved_rev(k_->d.letter) > k_->d.rev; level++) {
            char *newer = draft_saved_mark(k_->d.letter), *own = mark_beside(k_->d.mark, k_->d.rev);
            free(k_->beside), k_->beside = newer ? newer : xstrdup(k_->d.mark);
            free(k_->d.mark), k_->d.mark = own;
            letter_beside(k_->d.letter, k_->d.rev);
            k_->d.draft_email = 0, k_->held = k_->d.rev;
            free(k_->links[LINK_SAVED]), k_->links[LINK_SAVED] = NULL;
            for (int j = 0; j < f->v.n; j++) over |= j != i && str_eq(f->v.v[j].d.letter, k_->d.letter);
            for (int c = 0; c < app.composers.n; c++) over |= !app.composers.v[c]->dead && str_eq(app.composers.v[c]->d.letter, k_->d.letter); // and has been written anew
            over |= mail_posted(&k_->d);
        }
        if (!over) continue;
        push_job(JOB_REMOVE, NULL, k_->path, false, 0), k_->path = NULL;
        kept_free(k_);
        vec_del(&f->v, i);
    }
    for (int i = f->v.n; i-- > 0;) { // the run before had opened it beside the newer one, and nobody has written on in it. Now the letter opens as itself, with these words or with newer ones, for a power cut took the note of the newer one, or brought back its order: then this older copy is not needed beside it
        Kept *k_ = &f->v.v[i];
        bool twice = false;
        for (int j = 0; j < f->v.n && k_->held && !twice; j++) {
            Draft *d = &f->v.v[j].d;
            char own[17];
            snprintf(own, sizeof own, "%s", d->letter);
            letter_beside(own, k_->held);
            twice = j != i && *d->letter && str_eq(own, k_->d.letter);
        }
        if (!twice) continue;
        push_job(JOB_REMOVE, NULL, k_->path, false, 0), k_->path = NULL;
        kept_free(k_);
        vec_del(&f->v, i);
    }
}
// The run ended before the bytes of a file stood beside the order, as on a slow disk: then they are in the sealed copy, or this older copy of the letter has them, and it goes as soon as the newer words are written
// Where it was taken from another file may lie by now. Of one that has been read already only its sum says that, and nobody reads it here: it gets what the older copy has in any case, and that is used as soon as the other does not fit (photo_waits)
static void files_join(Draft *to, Draft *from) {
    for (int i = 0; i < to->files.n; i++) {
        OutFile *f = &to->files.v[i];
        if (f->blob || f->data.n || !f->size || (f->path && f->stamp && draft_stamp(f->path) == f->stamp)) continue;
        for (int j = 0; j < from->files.n && !(f->kept && mail_kept_there(f->kept)); j++) {
            OutFile *o = &from->files.v[j];
            const u64 sum = o->data.n ? draft_sum(o) : o->sum;
            if (!f->mark || !str_eq(o->mark, f->mark) || o->size != f->size || (sum && f->sum && sum != f->sum) || !(o->data.n || o->blob)) continue;
            f->data = o->data, o->data = (Buf){0};
            if (o->blob) f->blob = o->blob, o->blob = NULL, f->blob_in = o->blob_in, f->progress = 1, memcpy(f->store, o->store, sizeof f->store);
            break;
        }
        const char *at = f->path ? f->path : f->was;
        if (!f->blob && !f->data.n && f->kept && mail_kept_there(f->kept) && ((f->path && f->stamp) || !at || access(at, R_OK))) f->blob = f->kept, f->kept = NULL, f->blob_in = to->account, f->progress = 1; // else it is asked for when what lies there does not fit
        if ((f->blob || f->data.n) && f->path) free(f->was), f->was = f->path, f->path = NULL; // not the one that lies there
    }
}
// The newest version has not left this computer yet: it waits in our own queue for a connection. Then the letter opens with those words, and nothing opens beside it: with Encrypt on that version must not go at all
static void take_newest(Kept *k_) {
    const int there = k_->d.mark && *k_->d.letter && !draft_was_sealed(k_->d.mark) ? draft_saved_rev(k_->d.letter) : 0;
    if (there <= k_->d.rev) return;
    k_->unsent |= draft_saved_unsent(k_->d.letter); // Send was pressed after this copy was written, and the program ended before the letter could go: the slow disk had room for no copy that says so, and he would take it for sent
    char *mark = draft_saved_mark(k_->d.letter);
    Draft is = {0};
    if (draft_waits_here(k_->d.account, mark ? mark : k_->d.mark, &is)) {
        is.encrypt = k_->d.encrypt, is.rev = there; // Sign stands in the order, as it was last
        snprintf(is.letter, sizeof is.letter, "%s", k_->d.letter);
        is.id = is.draft_email = 0, is.reply_to_email = k_->d.reply_to_email, is.forward_email = k_->d.forward_email; // the numbers are of another run
        if (!is.mark) is.mark = xstrdup(mark ? mark : k_->d.mark);
        if (!str_eq(is.mark, k_->d.mark)) vec_push(&k_->was, ((Was){xstrdup(k_->d.mark), k_->d.account}));
        files_join(&is, &k_->d);
        draft_free(&k_->d);
        k_->d = is;
        free(k_->links[LINK_SAVED]), k_->links[LINK_SAVED] = NULL;
    }
    free(mark);
}
static Found *calls_off; // these wait for the disk: nobody else looks what the outbox has meanwhile, or a letter would open twice
static void bring_back(void *user) {
    enum { PATIENCE = 30 }; // seconds, for a disk that takes its time. Longer nobody waits for his letter
    Found *f = user;
    if (calls_off && calls_off != f) { loop_timer(.05, bring_back, f); return; }
    if (!f->since) f->since = now_s();
    if (f->called) { // as after Undo (once_certain): until the disk has it a power cut would bring the order back, and he would have seen the letter open, and not sent
        const int is = mail_certain(f->called);
        if (!is && now_s() - f->since < PATIENCE) {
            if (!f->told && now_s() - f->since > 1 && app.ui && !app.locked) f->told = true, ui_toast(app.ui, tr("The disk is slow. The letter opens in a moment."), NULL, NULL, NULL);
            loop_timer(.05, bring_back, f);
            return;
        }
        for (int i = 0; i < f->v.n && is <= 0; i++) if (f->v.v[i].called) mail_unsend_unsure(&f->v.v[i].d, is < 0); // it takes nothing at all, or not in all that time: then it opens, and that is said
        calls_off = NULL;
    }
    bool first = !f->called && f->v.n && !mail_read(); // the outbox comes first, and a letter that was just taken back out of it: one_of_each
    for (int i = 0; i < f->v.n && !f->called; i++) first |= sent_opens(&f->v.v[i].d);
    // What was read may be in the memory of the computer only: the program was killed before the disk had it. Of a letter that was taken back then a power cut in this moment would leave the one that goes, and he has seen it lie open
    if (f->v.n && !f->sure) f->sure = mail_certain_when();
    first |= !f->called && f->sure && !mail_certain(f->sure);
    if (first && now_s() - f->since < PATIENCE) {
        // Only where it is the disk that is waited for: nobody else would say why his letter is not there
        if (!f->told && now_s() - f->since > 3 && f->sure && !mail_certain(f->sure) && mail_read() && app.ui && !app.locked) f->told = true, ui_toast(app.ui, tr("The disk is slow. The letter opens in a moment."), NULL, NULL, NULL);
        loop_timer(.05, bring_back, f);
        return;
    }
    int n = 0, besides = 0;
    bool called = false;
    if (!f->called) one_of_each(f);
    for (int i = 0; i < f->v.n; i++) called |= f->v.v[i].called;
    if (called && !f->called) {
        f->called = mail_certain_when(), f->since = now_s(), f->told = false, calls_off = f;
        loop_timer(.005, bring_back, f);
        return;
    }
    set_beside(f);
    for (int i = 0; i < f->v.n; i++) {
        Kept *k_ = &f->v.v[i];
        // -1: an email that is not here yet; the letter is laid out as what it is all the same
        for (int l = 0; l < LINK_SAVED; l++) if (k_->links[l]) *link_of(&k_->d, l) = -1;
        bool nameless = !k_->d.mark;
        if (k_->d.mark && draft_was_sealed(k_->d.mark)) k_->d.encrypt = true; // the order to take the open version away outlived the copy
        besides += k_->held > 0;
        mail_files_back(&k_->d);
        const bool busy = compose_busy(NULL); // the keyring opens late, or the disk is slow: somebody writes something else by now
        const bool pressed = app.locked || (window_presses() && window_still() < 1); // right after the first sign-in: the next key may still be meant for that, so it lies open, and the keyboard is not in it
        Composer *c = busy || pressed ? compose_aside(&k_->d) : compose_open(&k_->d);
        c->nameless = nameless, c->beside = k_->beside, k_->beside = NULL, c->held = c->d.encrypt ? 0 : k_->held;
        if (k_->unsent) c->unsent = UNSENT_SAY;
        c->taken_back = k_->taken_back;
        for (int l = 0; l < LINKS; l++) { free(c->links[l]); c->links[l] = k_->links[l]; c->links_in[l] = k_->links_in[l]; }
        c->links_since = now_s();
        links_find(c, false);
        c->opened = c->touched = c->dirty = true;
        for (int w = 0; w < k_->was.n; w++) {
            if (c->d.encrypt && !str_eq(k_->was.v[w].mark, c->d.mark) && !(k_->held && str_eq(k_->was.v[w].mark, c->beside))) taking_add(c, draft_take_back_mark(&c->d, k_->was.v[w].account, k_->was.v[w].mark), k_->was.v[w].mark, k_->was.v[w].account);
            free(k_->was.v[w].mark);
        }
        vec_free(&k_->was);
        if (c->d.encrypt) open_take_back(c); // the end may have come before the server had done it
        // Those to be encrypted were put aside on purpose, if they were not to be sent; the others were open when the program went away
        if ((c->d.encrypt && !c->unsent) || n++ || busy) c->place = PLACE_TAB, c->back = PLACE_DOCK;
        else if (!c->win) c->place = PLACE_DOCK;
        keep_instead(c->num, f->v.v[i].path);
        compose_save(c);
        if (c->held) files_home(c), files_upload(c); // while the newer one is there, which has them; and by names of its own, or Send would wait for them for ever
    }
    if (n && app.ui) ui_toast(app.ui, n == 1 ? tr("The letter you were writing is back.") : tr("The letters you were writing are back."), NULL, NULL, NULL);
    if (besides && app.ui) ui_toast(app.ui, tr("A newer version of this letter is in Drafts."), NULL, NULL, NULL);
    vec_free(&f->v);
    forms_found(f->forms.v, f->forms.n);
    vec_free(&f->forms);
    free(f);
    draft_waits_over();
    outbox_copies_wait(NULL);
}
static void key_waits(void *user) { outbox_copies_wait(user ? "This computer’s security chip does not answer. Unfinished letters come back when it does." : "Your keyring is locked. Unfinished letters come back when it is open."); }
static void none_there(void *user) { (void)user; draft_waits_over(); outbox_copies_wait(NULL); }
static void read_back(void) {
    if (!waiting_files() || !have_key()) { // not now: they stay where they are
        if (!waiting_files() || key_is == KEY_GONE) loop_post(none_there, NULL);
        else loop_post(key_waits, key_why == WHY_CHIP ? &key_why : NULL); // they come as soon as it opens (have_key)
        return;
    }
    DIR *d = opendir(k.dir);
    if (!d) { loop_post(none_there, NULL); return; }
    Found *f = xcalloc(1, sizeof *f);
    for (struct dirent *e; (e = readdir(d));) {
        if (!foreign(e->d_name) || f->v.n + f->forms.n >= 30) continue;
        char path[1400];
        snprintf(path, sizeof path, "%s/%s", k.dir, e->d_name);
        Buf b = {0};
        if (!read_file(path, &b)) continue;
        bool ok = false;
        if (b.n > 28) {
            u8 *p = (u8 *)b.p, *out = xmalloc(b.n);
            Kept got = {0};
            ok = chapoly_open(key, p, APP_ID, strlen(APP_ID), p + 28, b.n - 28, p + 12, out);
            Arena fa = {0};
            const Json *form = ok ? json_parse(&fa, (char *)out, b.n - 28) : NULL;
            if (json_str(form, "form")) {
                KeptForm x = {.json = xstrndup((char *)out, b.n - 28), .path = xstrdup(path), .rev = (int)json_int(form, "rev", 0)};
                snprintf(x.id, sizeof x.id, "%s", json_str(form, "id") ? json_str(form, "id") : "");
                vec_push(&f->forms, x);
            } else if (ok && (ok = draft_from_json((char *)out, b.n - 28, &got.d))) {
                Arena a = {0};
                const Json *o = json_parse(&a, (char *)out, b.n - 28);
                for (int i = 0; i < LINKS; i++) got.links_in[i] = (int)json_int(o, link_in_keys[i], got.d.account), got.links[i] = mail_name_read(got.links_in[i], json_str(o, link_keys[i]));
                got.path = xstrdup(path);
                struct stat st;
                got.at = stat(path, &st) ? 0 : (i64)st.st_mtim.tv_sec * 1000000000 + st.st_mtim.tv_nsec;
                got.unsent = json_bool(o, "unsent", false), got.beside = json_str(o, "beside") ? xstrdup(json_str(o, "beside")) : NULL, got.held = got.beside ? (int)json_int(o, "held", 0) : 0;
                const Json *was = json_get(o, "was");
                for (const Json *w = was && was->type == J_ARR ? was->child : NULL; w; w = w->next) if (json_str(w, "mark")) vec_push(&got.was, ((Was){xstrdup(json_str(w, "mark")), (int)json_int(w, "in", 0)}));
                arena_free(&a);
                char sealed[1500];
                snprintf(sealed, sizeof sealed, "%s" SEALED, path);
                Buf mark = {0};
                if (late_read(sealed, &mark)) got.d.encrypt = true;
                buf_free(&mark);
                for (int i = got.d.files.n; i-- > 0;) { // taken out, and the end came before the copy without it
                    snprintf(sealed, sizeof sealed, "%s" TAKEN "%.40s", path, got.d.files.v[i].mark);
                    Buf is_out = {0};
                    if (late_read(sealed, &is_out)) draft_file_out(&got.d, i);
                    buf_free(&is_out);
                }
                vec_push(&f->v, got);
            }
            arena_free(&fa);
            wipe(out, b.n);
            free(out);
        }
        buf_free(&b);
        if (!ok) set_aside(path); // damaged, or of a key from long ago
    }
    closedir(d);
    if (f->v.n || f->forms.n) loop_post(bring_back, f);
    else free(f), loop_post(none_there, NULL);
}
static void write_again(void *user) {
    (void)user;
    for (int i = 0; i < app.composers.n; i++) if (!app.composers.v[i]->dead && (keep_state(app.composers.v[i]->num) == KEEP_FAILED || keep_bare(app.composers.v[i]->num))) keep_write(app.composers.v[i]);
    forms_again();
}
static void all_again(void *user) { // the key is back: what lived in memory is written, what waited comes back
    write_again(user);
    keep_restore();
}
static void file_changed(void *user) { // the sealed copy of it was to be made
    for (int i = 0; i < app.composers.n; i++) for (int n = 0; n < app.composers.v[i]->d.files.n; n++) {
        Composer *c = app.composers.v[i];
        OutFile *f = &c->d.files.v[n];
        if (!f->kept || !f->path || f->error || !str_eq(f->kept, user)) continue;
        char why[256];
        snprintf(why, sizeof why, tr("“%.120s” has changed since it was attached. Attach it once more."), f->name ? f->name : "");
        f->error = xstrdup(why);
        compose_redraw(c);
    }
    free(user);
}
static int asides_put(int num, bool lies, int *bare) { // errno, or 0. lies: those of files that lie where they were taken from
    int why = 0;
    Vec(Aside) again = {0};
    pthread_mutex_lock(&k.lock);
    for (int i = 0; i < k.asides.n;) {
        bool newer = false; // words that were written since, or that Send was pressed: they go first, and the file with them
        for (int x = 0; lies && x < k.jobs.n; x++) newer |= k.jobs.v[x].num == num && k.jobs.v[x].json;
        if (newer) break;
        if (k.asides.v[i].num != num || lies != (k.asides.v[i].path != NULL)) { i++; continue; }
        Aside a = k.asides.v[i];
        vec_del(&k.asides, i);
        pthread_mutex_unlock(&k.lock);
        errno = 0;
        const bool have = !a.path || draft_bytes(&(OutFile){.path = a.path, .sum = a.sum}, &a.b);
        if (!have && !access(a.path, R_OK)) { // not the one that was attached: nobody has that one any more, and it is said at the file
            loop_post(file_changed, a.name);
            free(a.path), buf_free(&a.b);
            pthread_mutex_lock(&k.lock);
            continue;
        }
        if (!have || !mail_aside_put(a.name, a.b.p, a.b.n)) {
            *(a.path && have ? bare : &why) = errno ? errno : EIO; // keep_write gives it again. One that has a path is still there
            pthread_mutex_lock(&k.lock);
            for (int x = 0; x < k.jobs.n; x++) newer |= k.jobs.v[x].num == num && k.jobs.v[x].json;
            pthread_mutex_unlock(&k.lock);
            if (newer && have) { // unless it has done so already: it found this one still waiting, and would call the letter saved with a file that has no copy
                vec_push(&again, a);
                pthread_mutex_lock(&k.lock);
                continue;
            }
        }
        free(a.name), free(a.path), buf_free(&a.b);
        pthread_mutex_lock(&k.lock);
    }
    for (int i = 0; i < again.n; i++) {
        bool there = false;
        for (int x = 0; x < k.asides.n; x++) there |= k.asides.v[x].num == num && str_eq(k.asides.v[x].name, again.v[i].name);
        if (!there) vec_push(&k.asides, again.v[i]); else free(again.v[i].name), free(again.v[i].path), buf_free(&again.v[i].b);
    }
    vec_free(&again);
    pthread_mutex_unlock(&k.lock);
    return why;
}
static bool sure; // what opens the copies, and the directory they lie in, are on the disk for certain: asked once for each run and each key
static void do_job(const Job *j) {
    char path[1200];
    if (j->num == JOB_RESTORE) { read_back(); return; }
    if (j->num == JOB_REMOVE) { if (mail_to_disk() && sync_path(k.dir)) gone(j->old); return; } // the later copy may have its name only in the kernel's memory: that run was killed right then
    if (j->num < 0) {
        if (key_is == KEY_HERE || (j->num == JOB_LOOK && !waiting_files() && keep_works())) return; // nobody is asked for a password for nothing
        ask_again = 0;
        if (j->num == JOB_AFRESH && !have_key() && key_is == KEY_GONE) {
            set_all_aside();
            if (key_odd) secret_del(APP_ID, "open-letters");
            key_is = new_key() ? KEY_HERE : KEY_LATER;
            sure = false;
        }
        const bool says = key_is == KEY_UNKNOWN || key_is == KEY_HERE; // else have_key does
        if (have_key() && says) loop_post(all_again, NULL);
        return;
    }
    const bool here = !j->json || have_key(); // it may be a new one, and has to be on the disk before what it opens
    const bool safe = j->json && !j->after ? true : mail_to_disk(); // else the words come first: nobody has them but this program
    path_of(j->num, path, sizeof path);
    if (!j->json) { // when even that cannot be written it stays, and the next start knows by its number whether it is still needed
        if (safe) gone(path);
        if (safe && j->old) gone(j->old);
        return;
    }
    if (!here) { tell(j->num, false, key_why, 0); return; }
    int bare = j->bare;
    int short_ = asides_put(j->num, false, &bare);
    size_t n = strlen(j->json);
    u8 *b = xmalloc(n + 28);
    random_bytes(b, 12);
    chapoly_seal(key, b, APP_ID, strlen(APP_ID), (const u8 *)j->json, n, b + 28, b + 12);
    make_dirs(k.dir);
    bool ok = write_file(path, b, n + 28, 0600) && sync_path(k.dir); // its name as well, before the one of an earlier run goes
    if (ok && !sure) ok = sure = mail_to_disk(); // a copy without its key is none
    if (ok) outs_gone(path, j->json);
    if (ok && j->seal) { // the copy itself says it now, unless it has been switched again since
        pthread_mutex_lock(&k.lock);
        Standing *s = note_of(j->num);
        if (!s || s->seal == j->seal) {
            char sealed[1300];
            snprintf(sealed, sizeof sealed, "%s" SEALED, path);
            file_later(sealed, NULL, 0, 0, NULL, NULL);
            if (s) s->seal = 0;
        }
        pthread_mutex_unlock(&k.lock);
    }
    if (ok && !short_) short_ = asides_put(j->num, true, &bare); // after the words: on a slow disk a large file takes long, and the words have no other copy
    if (ok && short_) ok = false, errno = short_; // the words are there, and the letter is not whole
    tell(j->num, ok, ok ? 0 : errno ? errno : EIO, bare);
    free(b);
}
static void *run(void *unused) {
    dirs_stay(NULL); // nothing of the demo comes here, but it may look for its key again while that is on
    pthread_mutex_lock(&k.lock);
    for (;;) {
        while (!k.jobs.n) {
            k.busy = false;
            pthread_cond_broadcast(&k.idle);
            pthread_cond_wait(&k.more, &k.lock);
        }
        Job j = k.jobs.v[0];
        vec_del(&k.jobs, 0);
        k.busy = true;
        pthread_mutex_unlock(&k.lock);
        do_job(&j);
        if (j.json) wipe(j.json, strlen(j.json));
        free(j.json), free(j.old);
        pthread_mutex_lock(&k.lock);
    }
    return unused;
}
static void start(void) {
    if (k.running) return;
    random_bytes(&k.session, sizeof k.session);
    snprintf(k.dir, sizeof k.dir, "%s/letters", dir_data());
    pthread_t t;
    k.running = !pthread_create(&t, NULL, run, NULL);
    if (k.running) { pthread_detach(t); sys_on_keyring(look_again, NULL); }
}
static void outs_gone(const char *path, const char *json) { // those that the copy knows of: it does not have the file any more. json NULL: all
    const char *name = strrchr(path, '/') + 1;
    const size_t n = strlen(name);
    DIR *d = opendir(k.dir);
    for (struct dirent *e; d && (e = readdir(d));) {
        if (strncmp(e->d_name, name, n) || !str_starts(e->d_name + n, TAKEN) || (json && strstr(json, e->d_name + n + strlen(TAKEN)))) continue;
        char out[1500];
        snprintf(out, sizeof out, "%s/%s", k.dir, e->d_name);
        file_later(out, NULL, 0, 0, NULL, NULL); // in its order as well
    }
    if (d) closedir(d);
}
static void gone(const char *path) { // the copy, and what stood beside it
    outs_gone(path, NULL);
    char sealed[1500];
    snprintf(sealed, sizeof sealed, "%s" SEALED, path);
    unlink(path);
    file_later(sealed, NULL, 0, 0, NULL, NULL); // in its order: it may still be on its way there
}
static void seal_says(Composer *c) {
    char text[600];
    Arena arena = {0};
    if (!c->d.encrypt || !app.ui) return;
    if (c->subject.n) snprintf(text, sizeof text, tr("The disk has not noted yet that Encrypt is on for “%.90s”. If the computer goes off now, the letter may come back without it."), arena_clip(&arena, c->subject.p, 60));
    if (!c->subject.n || !ui_toast_fits(app.ui, text, NULL)) snprintf(text, sizeof text, "%s", tr("The disk has not noted yet that Encrypt is on. If the computer goes off now, the letter may come back without it."));
    arena_free(&arena);
    ui_toast(app.ui, text, NULL, NULL, NULL);
}
static void seal_slow(void *user) { // it takes long: then it is not on for certain either
    Composer *c = compose_by_num((int)(intptr_t)user);
    if (!c || !c->seal_waits) return;
    if (c->seal_unsure & c->seal_waits) { seal_says(c); return; } // it stood at the foot of the letter already
    c->seal_unsure |= c->seal_waits;
    loop_timer(.7, seal_slow, user);
    compose_redraw(c);
}
static void sealed_told(void *user, int why) { // it lies there for certain, or why it does not. Then it is tried again, and lies in memory as long as the computer runs
    const int is = (int)(intptr_t)user; // which letter, and at which of its two copies
    Composer *c = compose_by_num(is / 2);
    const int bit = 1 << is % 2, was = c ? c->seal_unsure : 0;
    if (!c) return;
    c->seal_waits &= ~bit;
    c->seal_unsure = why ? was | bit : was & ~bit;
    if (why && !(was & bit)) seal_says(c);
    compose_redraw(c);
}
static void seal_file(const char *copy, int is) { // empty, beside the copy. By another thread: a hanging disk must not hold up the window
    char sealed[1500];
    snprintf(sealed, sizeof sealed, "%s" SEALED, copy);
    file_later(sealed, "", 0, 0600 | FILE_KEEP | FILE_FIRST, sealed_told, (void *)(intptr_t)is);
}
static void taken_told(void *user, int why) { // as with Encrypt: it is tried again, and lies in memory as long as the computer runs
    (void)user;
    if (why && app.ui) ui_toast(app.ui, tr("The disk has not noted yet that a file was taken out of a letter. If the computer goes off now, it may be in it again: look before you send it."), NULL, NULL, NULL);
}
void keep_taken(int num, const char *mark) {
    if (app.demo || !mark) return;
    char path[1200], out[1500];
    path_of(num, path, sizeof path);
    pthread_mutex_lock(&k.lock);
    const Standing *n = note_of(num);
    const char *const all[] = {path, n ? n->old : NULL}; // its copy of the run before may still be the only one
    for (int i = 0; i < 2; i++) if (all[i]) snprintf(out, sizeof out, "%s" TAKEN "%.40s", all[i], mark), file_later(out, "", 0, 0600 | FILE_KEEP | FILE_FIRST, taken_told, NULL); // with the name of it in its folder (file_sure); in its order, and not waited for
    pthread_mutex_unlock(&k.lock);
}
void keep_seal(int num) {
    if (app.demo) return;
    char path[1200];
    start();
    path_of(num, path, sizeof path);
    pthread_mutex_lock(&k.lock);
    Standing *n = note_of(num);
    if (!n) { vec_push(&k.notes, ((Standing){.num = num})); n = &k.notes.v[k.notes.n - 1]; }
    static int count;
    n->seal = ++count;
    char *old = n->old ? xstrdup(n->old) : NULL; // its copy of the run before may still be the only one
    pthread_mutex_unlock(&k.lock);
    Composer *c = compose_by_num(num);
    if (c) c->seal_waits = old ? 3 : 1, loop_timer(.3, seal_slow, (void *)(intptr_t)num);
    seal_file(path, num * 2);
    if (old) seal_file(old, num * 2 + 1);
    free(old);
}
static void push(int num, char *json) { push_job(num, json, NULL, false, 0); }
static void push_job(int num, char *json, char *old, bool after, int bare) {
    start();
    pthread_mutex_lock(&k.lock);
    Standing *n = num > 0 ? note_of(num) : NULL;
    if (num > 0 && json) {
        if (!n) { vec_push(&k.notes, ((Standing){.num = num})); n = &k.notes.v[k.notes.n - 1]; }
        n->is = k.running ? KEEP_BUSY : KEEP_FAILED, n->why = k.running ? 0 : EAGAIN;
    } else if (n) {
        char *his = n->old;
        n->old = NULL;
        vec_del(&k.notes, n - k.notes.v);
        free(old);
        old = his;
    }
    for (int i = k.jobs.n - 1; i >= 0; i--) if (num > 0 && k.jobs.v[i].num == num) { after |= k.jobs.v[i].after; free(k.jobs.v[i].json); vec_del(&k.jobs, i); } // only the newest counts
    for (int i = k.asides.n; num > 0 && !json && i-- > 0;) if (k.asides.v[i].num == num) free(k.asides.v[i].name), free(k.asides.v[i].path), buf_free(&k.asides.v[i].b), vec_del(&k.asides, i);
    if (k.running) vec_push(&k.jobs, ((Job){num, json, num > 0 && json ? n->seal : 0, old, after, bare}));
    else free(json), free(old);
    pthread_cond_signal(&k.more);
    pthread_mutex_unlock(&k.lock);
}

void keep_write(Composer *c) {
    if (app.demo) return; // the made-up mailbox leaves no trace
    JW w = {0};
    jw_obj(&w);
    c->d.rev++;
    draft_marks(&c->d);
    int bare = 0;
    for (int i = 0; i < c->d.files.n; i++) {
        const char *name = mail_file_aside(&c->d, i);
        bool waits = false;
        if (!name && !c->d.files.v[i].error && mail_file_bare(&c->d.files.v[i])) { // too large for a copy, or gone
            OutFile *f = &c->d.files.v[i];
            if (f->data.n || !access(f->path, R_OK)) bare = MAX(bare, f->sum ? EFBIG : EAGAIN); // EAGAIN: it is just being read
            else { char why[256]; file_unread(f->path, why); f->error = xstrdup(why); }
        }
        pthread_mutex_lock(&k.lock);
        for (int x = 0; name && x < k.asides.n; x++) waits |= k.asides.v[x].num == c->num && str_eq(k.asides.v[x].name, name);
        if (name && !waits) {
            const OutFile *f = &c->d.files.v[i];
            Aside a = {c->num, xstrdup(name), f->path ? xstrdup(f->path) : NULL, {0}, f->sum};
            if (!f->path) buf_add(&a.b, f->data.p, f->data.n);
            vec_push(&k.asides, a);
        }
        pthread_mutex_unlock(&k.lock);
    }
    draft_put(&w, &c->d, true);
    if (c->sends || (c->unsent && c->unsent != UNSENT_SAID)) jw_kbool(&w, "unsent", true); // Send was pressed, and this copy is still needed
    if (c->beside) jw_kstr(&w, "beside", c->beside);
    if (c->held) jw_kint(&w, "held", c->held);
    if (c->was.n) {
        jw_key(&w, "was"); jw_arr(&w);
        for (int i = 0; i < c->was.n; i++) { jw_obj(&w); jw_kstr(&w, "mark", c->was.v[i].mark); jw_kint(&w, "in", c->was.v[i].account); jw_end_obj(&w); }
        jw_end_arr(&w);
    }
    for (int i = 0; i < LINKS; i++) {
        int in;
        char *jid = i == LINK_SAVED && c->d.encrypt ? NULL : link_name(c, i, &in);
        if (jid) jw_kstr(&w, link_keys[i], jid), jw_kint(&w, link_in_keys[i], in);
        free(jid);
    }
    jw_end_obj(&w);
    push_job(c->num, w.b.p, NULL, c->taken_back || c->taking.n, bare);
}
void keep_instead(int num, char *old) { // the file is needed until this letter is written, or gone
    pthread_mutex_lock(&k.lock);
    if (!note_of(num)) vec_push(&k.notes, ((Standing){.num = num}));
    Standing *n = note_of(num);
    free(n->old);
    n->old = old;
    pthread_mutex_unlock(&k.lock);
}
u64 keep_name(const Composer *c) {
    int in;
    char *jid = c->d.encrypt ? NULL : link_name(c, LINK_SAVED, &in);
    const u64 is = jid ? hash_str(jid) : 0;
    free(jid);
    return is;
}
// Letters that are open no more, and whose copies still have to stay: what took their place is not written yet, or its pasted files are not
typedef struct { int num; bool files, sent, over; char letter[17]; int taken_back; } Leaving; // taken_back: see Composer. over: nobody has the letter after this, and the sealed copies of its files go as well
static Vec(Leaving) leaving;
static int leaving_timer;
static void leaving_look(void *user) {
    if (user) leaving_timer = 0;
    for (int i = 0; i < leaving.n; i++) {
        Leaving *l = &leaving.v[i];
        // On a full disk nobody can write down that it was sent. When it has gone, and is not open again, there is nothing left to be written
        bool gone_ = l->sent && !mail_outbox_has(l->letter);
        bool open = false, alone = false; // it was taken back, and what is open now is not on the disk yet: this may be the last copy that has the files (589)
        for (int c = 0; c < app.composers.n; c++) {
            const Composer *o = app.composers.v[c];
            if (o->dead || !str_eq(o->d.letter, l->letter)) continue;
            gone_ = false, open |= o->num != l->num;
            alone |= l->sent && o->num != l->num && !mail_outbox_has(l->letter) && keep_state(o->num) != KEEP_DONE;
        }
        if (alone) continue;
        if (!gone_ && l->files && mail_kept()) l->files = false, mail_posted_whole(l->letter); // and that has to be written, too
        if (!gone_ && (l->files || !mail_kept())) continue;
        push(l->num, NULL);
        if (l->over && !open) mail_back_gone(l->letter);
        if (l->taken_back) mail_have_again(l->taken_back);
        vec_del(&leaving, i);
        i--;
    }
    if (leaving.n && !leaving_timer) leaving_timer = loop_timer(.1, leaving_look, &leaving_timer);
}
bool beside_there(const Composer *c) { // as far as anybody knows: it may be only on the server yet
    const Account *a = account_get(c->d.account);
    return c->beside && (draft_find(c->d.account, c->beside) > 0 || !a || a->state != ACC_OK || a->sync < 1);
}
void keep_drop(int num) {
    if (app.demo) return;
    const Composer *c = compose_by_num(num);
    Leaving l = {.num = num};
    if (c) snprintf(l.letter, sizeof l.letter, "%s", c->d.letter), l.sent = mail_outbox_has(l.letter);
    for (int i = 0; c && i < c->d.files.n; i++) l.files |= !c->d.files.v[i].blob && c->d.files.v[i].data.n;
    for (int i = 0; i < app.composers.n; i++) if (app.composers.v[i] == c) l.taken_back = c->taken_back, app.composers.v[i]->taken_back = 0;
    bool asks = false; // it still waits for one of these files: whoever has the letter now looks for it
    for (int i = 0; c && i < c->d.files.n; i++) asks |= c->d.files.v[i].blob && *c->d.files.v[i].blob == '#';
    l.over = c && !l.sent && !asks;
    if (c) mail_letter_kept(l.letter, INT_MAX);
    vec_push(&leaving, l);
    leaving_look(NULL);
}
void keep_leave(double seconds) {
    for (double till = now_s() + seconds; leaving.n && now_s() < till; usleep(2000)) leaving_look(NULL);
    vec_free(&leaving);
    for (int i = 0; i < app.composers.n; i++) if (app.composers.v[i]->taken_back && keep_state(app.composers.v[i]->num) == KEEP_DONE) mail_have_again(app.composers.v[i]->taken_back);
}
void keep_restore(void) { if (!app.demo) outbox_copies_wait("The disk is slow. The letter opens in a moment."), push(JOB_RESTORE, NULL); }
void keep_try_again(void) { if (!app.demo) push(JOB_TRY, NULL); }
KeepState keep_state(int num) {
    pthread_mutex_lock(&k.lock);
    const Standing *n = note_of(num);
    KeepState is = n ? n->is : KEEP_NEVER;
    pthread_mutex_unlock(&k.lock);
    return is;
}
int keep_bare(int num) {
    pthread_mutex_lock(&k.lock);
    const Standing *n = note_of(num);
    const int bare = n && n->is == KEEP_DONE ? n->bare : 0;
    pthread_mutex_unlock(&k.lock);
    return bare;
}
bool keep_reads(int num) { return keep_bare(num) == EAGAIN; }
bool keep_works(void) {
    bool ok = true;
    pthread_mutex_lock(&k.lock);
    for (int i = 0; i < k.notes.n; i++) ok &= k.notes.v[i].is != KEEP_FAILED;
    pthread_mutex_unlock(&k.lock);
    return ok;
}
bool keep_has_old(int num) { // the file of an earlier run that it came out of is there still
    pthread_mutex_lock(&k.lock);
    const Standing *n = note_of(num);
    const bool is = n && n->old;
    pthread_mutex_unlock(&k.lock);
    return is;
}
bool keep_asks(void) { return atomic_load(&asking); }
bool keep_no_disk(int num) {
    pthread_mutex_lock(&k.lock);
    const Standing *n = note_of(num);
    bool no = n && n->is == KEEP_FAILED && n->why > 0;
    pthread_mutex_unlock(&k.lock);
    return no;
}
const char *keep_trouble(int num) { // still at it after a while: the keyring is waiting for its password, or the disk hangs
    pthread_mutex_lock(&k.lock);
    const Standing *n = note_of(num);
    int why = n && n->is == KEEP_FAILED ? n->why : n && n->is == KEEP_BUSY && !keep_asks() ? WHY_HANGS : WHY_LOCKED;
    pthread_mutex_unlock(&k.lock);
    return why == WHY_HANGS ? tr("Not saved: the disk does not answer") : why == ENOSPC || why == EDQUOT ? tr("Not saved: the disk is full") : why > 0 ? tr("Not saved: the disk cannot be written to")
         : why == WHY_CHIP ? tr("Not saved: this computer’s security chip does not answer") : why == WHY_GONE ? tr("Not saved: the key to your letters is gone") : tr("Not saved: your keyring is locked");
}
void keep_flush(double seconds) {
    if (!k.running) return;
    struct timespec end;
    clock_gettime(CLOCK_REALTIME, &end);
    i64 ns = end.tv_nsec + (i64)(seconds * 1e9);
    end.tv_sec += ns / 1000000000, end.tv_nsec = ns % 1000000000;
    pthread_mutex_lock(&k.lock);
    while ((k.jobs.n || k.busy) && !pthread_cond_timedwait(&k.idle, &k.lock, &end)) {}
    pthread_mutex_unlock(&k.lock);
}

// ── Forms ───────────────────────────────────────────────────────
// An event or a contact that is being filled in is asked about when somebody quits. When nobody can be asked (logout, a
// crash) it comes back from here at the next start: open, as it was, and never saved or sent by itself
enum { FORM_NUM = 1 << 24 }; // the letters count from 1
static const char *const form_names[FORMS] = {"event", "contact"};
static struct { int num, rev, timer; char id[24], *last; bool asleep; double since; } forms[FORMS];
static struct { bool let_go; int count; Vec(int) leaving; Vec(KeptForm) back; double since; } fk;

static void form_clear(FormKind i) { free(forms[i].last); forms[i].last = NULL; forms[i].num = forms[i].rev = 0; forms[i].id[0] = 0; forms[i].asleep = false; }
static void form_write(FormKind i) {
    if (app.demo || fk.let_go || forms[i].asleep) return; // asleep: it lies there as it came
    char *now = i == FORM_EVENT ? event_form_text() : contact_form_text();
    if (!now) { // closed, or as it was when it was opened
        if (forms[i].num) push(forms[i].num, NULL);
        form_clear(i);
        return;
    }
    if (forms[i].last && str_eq(forms[i].last, now)) { free(now); return; }
    if (!forms[i].num) forms[i].num = FORM_NUM + ++fk.count;
    if (!forms[i].id[0]) {
        u64 id;
        random_bytes(&id, sizeof id);
        snprintf(forms[i].id, sizeof forms[i].id, "%016llx", (unsigned long long)id);
    }
    JW w = {0};
    jw_obj(&w);
    jw_kstr(&w, "form", form_names[i]); jw_kstr(&w, "id", forms[i].id); jw_kint(&w, "rev", ++forms[i].rev);
    jw_key(&w, "is"); jw_raw(&w, now);
    jw_end_obj(&w);
    push(forms[i].num, w.b.p);
    free(forms[i].last);
    forms[i].last = now;
}
static void form_time(void *user) { FormKind i = (FormKind)(intptr_t)user; forms[i].timer = 0; form_write(i); }
void form_look(FormKind i) { if (!forms[i].timer && !app.demo) forms[i].timer = loop_timer(.4, form_time, (void *)(intptr_t)i); }
static void back_gone(int i) { gone(fk.back.v[i].path); free(fk.back.v[i].path); free(fk.back.v[i].json); vec_del(&fk.back, i); }
static void form_gone(void *user) {
    for (int i = 0; i < fk.leaving.n; i++) if (fk.leaving.v[i] == (int)(intptr_t)user) { vec_del(&fk.leaving, i); push((int)(intptr_t)user, NULL); return; }
}
void form_closed(FormKind i, bool saved) {
    if (forms[i].timer) loop_cancel(forms[i].timer), forms[i].timer = 0;
    for (int j = fk.back.n; forms[i].asleep && j-- > 0;) if (fk.back.v[j].open) back_gone(j);
    // What was saved is kept a moment longer, until it is certainly written down where it belongs. If the program ends between
    // the two, the form is found to be saved already and does not come back (event_form_back, contact_form_back)
    if (forms[i].num && saved) vec_push(&fk.leaving, forms[i].num), loop_timer(3, form_gone, (void *)(intptr_t)forms[i].num);
    else if (forms[i].num) push(forms[i].num, NULL);
    form_clear(i);
}
void forms_keep(void) { for (int i = 0; i < FORMS; i++) form_write((FormKind)i); }
void forms_let_go(void) {
    for (int i = 0; i < FORMS; i++) form_closed((FormKind)i, false);
    fk.let_go = true;
}
void forms_end(void) {
    while (fk.leaving.n) form_gone((void *)(intptr_t)fk.leaving.v[0]);
    keep_flush(1);
}
static void forms_again(void) { for (int i = 0; i < FORMS; i++) if (forms[i].num && keep_state(forms[i].num) == KEEP_FAILED) free(forms[i].last), forms[i].last = NULL, form_write((FormKind)i); }
static void forms_found(KeptForm *v, int n) {
    for (int i = 0; i < n; i++) {
        bool again = false;
        for (int j = 0; j < fk.back.n; j++) again |= str_eq(fk.back.v[j].path, v[i].path); // the files have been looked at once more
        for (int j = 0; j < fk.back.n && !again && v[i].id[0]; j++) { // one form in two files: the end came between writing it anew and removing the old one
            KeptForm *o = &fk.back.v[j];
            if (!str_eq(o->id, v[i].id)) continue;
            again = true;
            if (o->rev < v[i].rev) { KeptForm older = *o; *o = v[i]; v[i] = older; }
            gone(v[i].path);
        }
        if (again) free(v[i].json), free(v[i].path); else vec_push(&fk.back, v[i]);
    }
    if (!fk.since) fk.since = now_s();
    if (app.ui) ui_repaint(app.ui);
}
static void form_wanted(void *user) { // "Open" was pressed
    for (int i = 0; i < fk.back.n; i++) if (hash_str(fk.back.v[i].path) == (u64)(uintptr_t)user) fk.back.v[i].wanted = true;
    if (app.ui) ui_repaint(app.ui);
}
// It must not come between somebody and what he is doing: the letter's Ctrl+Enter would send its invitations. While anything
// is being written, or is open, or has just been pressed, a message says that it is there; it opens by itself when all is still
enum { STILL = 2 }; // seconds
static bool writing(void) { for (int i = 0; i < app.composers.n; i++) if (app.composers.v[i]->place != PLACE_TAB) return true; return false; } // one that is folded away can wait
static bool begun(void) { return writing() || app.setup_open || app.settings_open || app.palette_open || app.shortcuts_open; }
static bool in_the_way(void) { return compose_busy(NULL) || window_still() < STILL; }
static void form_taken(FormKind kind, int i) { // it goes on as a form of this run, and its old file goes when the new one is written
    KeptForm f = fk.back.v[i];
    vec_del(&fk.back, i);
    form_clear(kind);
    forms[kind].num = FORM_NUM + ++fk.count;
    forms[kind].rev = f.rev;
    snprintf(forms[kind].id, sizeof forms[kind].id, "%s", f.id);
    keep_instead(forms[kind].num, f.path);
    form_write(kind);
    free(f.json);
}
bool form_asleep(UI *ui, FormKind kind, Rect r) {
    if (!forms[kind].asleep) return false;
    static double last; // the last key that it was given
    int n = 0;
    Event *e = ui_events(ui, &n);
    if (last < forms[kind].since) last = forms[kind].since;
    for (int i = 0; i < n; i++) {
        const bool plain = e[i].type == EV_KEY && e[i].down && !e[i].mods && now_s() - last > 1; // not in the middle of typing: it has been seen
        if ((e[i].type == EV_BUTTON && e[i].down && now_s() - forms[kind].since > .5 && inside(r, e[i].x, e[i].y)) || (plain && (e[i].key == KEY_TAB || e[i].key == KEY_ESC))) {
            for (int j = fk.back.n; j-- > 0;) if (fk.back.v[j].open) form_taken(kind, j);
            ui_focus(ui, 0);
            return false;
        }
        if (e[i].type == EV_KEY && e[i].down) e[i].key = KEY_NONE, last = now_s();
        else if (e[i].type == EV_TEXT || e[i].type == EV_PREEDIT) e[i].text = "", last = now_s();
    }
    ui_focus(ui, ID("form-asleep")); // and no field looks as if one could type into it
    return true;
}
void forms_back(void) { // in each frame: opens one, when nothing else is being filled in
    static double next;
    if (!fk.back.n) return;
    for (int kind = 0; kind < FORMS; kind++) {
        if (!forms[kind].asleep) continue;
        if (!begun()) return;
        if (kind == FORM_CONTACT) contact_form_shut(); else event_form_shut(); // nobody had turned to it, and something else has been begun: it steps back
        forms[kind].asleep = false;
        for (int i = 0; i < fk.back.n; i++) fk.back.v[i].open = false;
    }
    ui_repaint_in(app.ui, .5);
    if (now_s() < next || event_form_open() || contact_form_open()) return; // one at a time
    next = now_s() + .2;
    enum { PATIENCE = 10 }; // seconds, as for the letters: without a server nobody says that everything has been read
    for (int i = 0; i < fk.back.n; i++) {
        KeptForm *f = &fk.back.v[i];
        const bool waits = !f->wanted && in_the_way();
        if (waits && f->told) continue;
        const char *say = NULL;
        Arena a = {0};
        const Json *o = json_parse(&a, f->json, strlen(f->json)), *is = json_get(o, "is");
        FormKind kind = str_eq(json_str(o, "form"), form_names[FORM_CONTACT]) ? FORM_CONTACT : FORM_EVENT;
        FormBack got = kind == FORM_CONTACT ? contact_form_back(is, now_s() - fk.since > PATIENCE, &say) : event_form_back(is, now_s() - fk.since > PATIENCE, &say);
        arena_free(&a);
        if (got == FORM_LATER) continue;
        if (got == FORM_OPENED && waits) { // looked at only to know that there is something to be told
            if (kind == FORM_CONTACT) contact_form_shut(); else event_form_shut();
            f->told = true;
            ui_toast_for(app.ui, say, tr("Open"), 30, form_wanted, (void *)(uintptr_t)hash_str(f->path));
            return;
        }
        if (got == FORM_OPENED) {
            ui_toast_drop(app.ui, form_wanted);
            for (int j = 0; j < fk.back.n; j++) fk.back.v[j].told = false; // the other one is said again, if it has to wait on
            if (!f->wanted) ui_toast(app.ui, say, NULL, NULL, NULL);
        }
        if (got == FORM_NOTHING) back_gone(i); // it was saved after all
        else if (f->wanted) form_taken(kind, i);
        else f->open = forms[kind].asleep = true, forms[kind].since = now_s();
        return;
    }
}
