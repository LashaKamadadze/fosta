// uses: base/*.c mail/draft_json.c crypto/aead.c crypto/hash.c crypto/base64.c
// Copies of open letters while the keyring is locked, or their key is gone:
// nothing is lost, nothing is replaced, and all comes back with the key.
#include "base/base.h"
static int names_synced; // the folder of the copies was brought to the disk so often
static bool sync_seen(const char *path) { const size_t n = strlen(path); names_synced += n > 8 && !strcmp(path + n - 8, "/letters"); return sync_path(path); }
#define sync_path sync_seen
#include "../src/app/compose_keep.c"
#undef sync_path
#include "steady.h"
#include <sys/resource.h>
#include <signal.h>
#include <stdatomic.h>
#include <sys/stat.h>
#include <sys/wait.h>

App app;
static int checks, failed;
#define CHECK(x) do { checks++; if (!(x)) { failed++; printf("%s:%d: %s\n", __FILE__, __LINE__, #x); } } while (0)

// ── A keyring that can be shut, and the rest of the program ─────
static char *held;
static SecretStatus says = SECRET_ABSENT; // when there is nothing, or it is shut
static bool shut;
static atomic_bool slow; // it is asking for its password
static int asked, sets;
static atomic_int key_slow; static atomic_bool key_asked; // ms, until the keyring answers
char *secret_read(const char *a, const char *kind, SecretStatus *st) { if (key_slow) atomic_store(&key_asked, true), usleep((unsigned)key_slow * 1000); (void)a, (void)kind; asked++; while (slow) usleep(1000); if (!shut && held) { *st = SECRET_READ; return xstrdup(held); } *st = shut ? SECRET_LATER : says; return NULL; }
static SecretStore store = SECRET_SERVICE; // SECRET_FILE: the secrets lie on the same disk
SecretStore secret_store(void) { return store; }
static LoopFn on_keyring; static void *on_keyring_user;
void sys_on_keyring(LoopFn fn, void *user) { on_keyring = fn, on_keyring_user = user; }
bool secret_set(const char *a, const char *kind, const char *v) { (void)a, (void)kind; if (shut) return false; sets++; free(held); held = xstrdup(v); return true; }
void secret_del(const char *a, const char *kind) { (void)a, (void)kind; free(held); held = NULL; }
bool secret_make(const char *a, const char *kind, const char *v, char **stands) { *stands = NULL; if (held) v = held; char *mine = xstrdup(v); const bool ok = secret_set(a, kind, mine); if (ok) *stands = xstrdup(held); free(mine); return ok; }
const char *tr(const char *s) { return s; }
static char said[600]; static void (*said_fn)(void *);
void ui_toast(UI *ui, const char *text, const char *action, void (*fn)(void *), void *user) { (void)ui, (void)action, (void)user; snprintf(said, sizeof said, "%s", text); said_fn = fn; }
void ui_repaint(UI *ui) { (void)ui; }
void ui_repaint_in(UI *ui, double seconds) { (void)ui, (void)seconds; }
// The forms have a live test of their own (forms.py); here none is open
char *event_form_text(void) { return NULL; }
char *contact_form_text(void) { return NULL; }
bool event_form_open(void) { return false; }
bool contact_form_open(void) { return false; }
void event_form_shut(void) {}
void contact_form_shut(void) {}
double window_still(void) { return 60; }
u32 window_presses(void) { return 0; }
static bool busy; static int asides;
bool compose_busy(const Composer *c) { (void)c; return busy; }
bool ui_covered(UI *ui) { (void)ui; return false; }
bool ui_typing(UI *ui) { (void)ui; return false; }
void ui_focus(UI *ui, Id id) { (void)ui, (void)id; }
Id ui_id(UI *ui, const char *fmt, ...) { (void)ui, (void)fmt; return 1; }
Event *ui_events(UI *ui, int *n) { (void)ui; *n = 0; return NULL; }
void ui_toast_drop(UI *ui, void (*fn)(void *)) { (void)ui, (void)fn; }
void ui_toast_drop_one(UI *ui, void (*fn)(void *), const void *user) { (void)ui, (void)fn, (void)user; }
bool ui_toast_fits(UI *ui, const char *text, const char *action) { (void)ui, (void)text, (void)action; return true; }
void ui_toast_for(UI *ui, const char *text, const char *action, double seconds, void (*fn)(void *), void *user) { (void)seconds; ui_toast(ui, text, action, fn, user); }
FormBack event_form_back(const Json *o, bool late, const char **say) { (void)o, (void)late, (void)say; return FORM_NOTHING; }
FormBack contact_form_back(const Json *o, bool late, const char **say) { (void)o, (void)late, (void)say; return FORM_NOTHING; }
void compose_redraw(Composer *c) { (void)c; }
// Two emails that are here only after a while
static bool loaded; static Account account = {.id = 1, .state = ACC_CONNECTING};
static Email mails[] = {{0}, {.id = 1, .account = 1, .jid = "asked"}, {.id = 2, .account = 1, .jid = "draft-2"}};
Email *email_get(int id) { return id > 0 && id < COUNT(mails) ? &mails[id] : NULL; }
char *mail_name(const Email *e) { return xstrdup(e->jid); }
char *mail_name_read(int acc, const char *name) { (void)acc; return name ? xstrdup(name) : NULL; }
int email_find(int acc, const char *jid) { for (int i = 1; i < COUNT(mails) && loaded; i++) if (mails[i].account == acc && str_eq(mails[i].jid, jid)) return i; return 0; }
static int newest, orders; // what draft_find gives; how often open versions were asked away
static int again, again_time;
void mail_have_again(int time_) { again++, again_time = time_; }
static const char *ordered; // the mark of an order that Encrypt gave
bool draft_was_sealed(const char *mark) { return ordered && str_eq(mark, ordered); }
int draft_find(int account_, const char *mark) { (void)account_; return loaded && mark && str_eq(mark, "m1") ? newest : 0; }
void open_take_back(Composer *c) { orders++; c->d.draft_email = c->d.id = 0; free(c->links[LINK_SAVED]); c->links[LINK_SAVED] = NULL; }
Account *account_get(int id) { return id == 1 ? &account : NULL; }
Composer *compose_by_num(int num) { for (int i = 0; i < app.composers.n; i++) if (app.composers.v[i]->num == num) return app.composers.v[i]; return NULL; }
static const char *opening; // the letter that was taken back and waits for the disk
bool sent_opens(const Draft *d) { return opening && str_eq(d->letter, opening); }
static int went_up; static const Composer *went_home; UNUSED void files_home(Composer *c) { went_home = c; }
void files_upload(Composer *c) { went_up += went_home == c; } // after that
void draft_file_out(Draft *d, int i) { OutFile *f = &d->files.v[i]; free(f->name), free(f->type), free(f->blob), free(f->mark); vec_del(&d->files, i); }
void draft_free(Draft *d) {
    for (int i = 0; i < d->files.n; i++) { OutFile *f = &d->files.v[i]; free(f->name), free(f->type), free(f->cid), free(f->path), free(f->blob), free(f->error), free(f->kept), free(f->was), free(f->mark), free(f->sha), buf_free(&f->data); }
    vec_free(&d->files);
    free(d->identity), free(d->from), free(d->subject), free(d->mark), free(d->html), free(d->text);
    *d = (Draft){0};
}
void taking_add(Composer *c, int number, const char *mark, int in) { if (number) { vec_push(&c->taking, number); vec_push(&c->was, ((Was){xstrdup(mark), in})); } }
static char withdrawn[200]; // the marks that were asked away
static UNUSED char kept_letter[17]; static UNUSED int kept_rev;
void mail_letter_kept(const char *letter, int rev) { snprintf(kept_letter, sizeof kept_letter, "%s", letter); kept_rev = rev; }
int draft_take_back_mark(Draft *d, int in, const char *mark) { (void)d; size_t n = strlen(withdrawn); snprintf(withdrawn + n, sizeof withdrawn - n, "%s@%d ", mark, in); return 1; }
// The outbox: is what was ordered written, is it certain, has the last run been read, and which letters does it have
static bool written = true, has_read = true;
static atomic_bool certain = true;
static atomic_int syncs;
static int whole_disk = 1; // what mail_certain says
static const char *copies_waited; void outbox_copies_wait(const char *why) { copies_waited = why; }
static u64 asked_when; static bool counts_; // what was read is certain (the first one), and what is done then is not
u64 mail_certain_when(void) { return counts_ ? ++asked_when : 1; }
int mail_certain(u64 when) { return counts_ && when == 1 ? 1 : whole_disk; }
static const char *posted;
static char *whole;
static int saved_rev;
static const char *saved_letter; static char older_letter[17]; // whose it is; NULL: of any
UNUSED int draft_saved_rev(const char *l) { return *l && (!saved_letter || str_eq(l, saved_letter)) ? saved_rev : 0; }
UNUSED char *draft_saved_mark(const char *l) { (void)l; return NULL; }
static bool saved_unsent; UNUSED bool draft_saved_unsent(const char *l) { return saved_unsent && draft_saved_rev(l) > 0; }
static bool newest_here; // it waits in our own queue
UNUSED static int waits_over; UNUSED void draft_waits_over(void) { waits_over++; }
static const char *newest_at = "/nonexistent/scan.pdf"; static u64 newest_unread, newest_sum; // where it was attached; the stamp of it, when nobody had read it; its sum, when it had been
static const char *newest_file; static bool newest_kept; // and it has this file (its mark), of which nothing lies beside the order; kept: there is the sealed copy
UNUSED bool draft_waits_here(int a_, const char *mark_, Draft *out) {
    (void)a_; (void)mark_;
    if (!newest_here) return false;
    *out = (Draft){.account = 1, .mark = xstrdup("m1"), .subject = xstrdup("Newest"), .html = xstrdup("<p>the newest words</p>")};
    if (newest_file) vec_push(&out->files, ((OutFile){.name = xstrdup("scan.pdf"), .type = xstrdup("application/pdf"), .size = 5, .mark = xstrdup(newest_file), .was = newest_unread ? NULL : xstrdup(newest_at), .path = newest_unread ? xstrdup(newest_at) : NULL, .stamp = newest_unread, .sum = newest_sum, .kept = newest_kept ? xstrdup("#kept/back/here") : NULL}));
    return true;
}
bool mail_kept_there(const char *kept) { return kept && str_eq(kept, "#kept/back/here"); }
bool mail_kept(void) { return written; }
bool mail_to_disk(void) { syncs++; return certain; }
bool mail_read(void) { return has_read; }
bool mail_posted(const Draft *copy) { return posted && str_eq(copy->letter, posted); }
static int unsent_ = -1;
int mail_unsent(const Draft *copy) { (void)copy; return unsent_; }
static int joins; // the number that it is taken back under
static bool on_way; static int unsures; // the outbox still had an order for it
OutItem outbox_last(const char *l, int before) { (void)before; return on_way && posted && str_eq(l, posted) ? (OutItem){.id = 1, .state = 1} : (OutItem){0}; }
void mail_unsend_unsure(const Draft *d, bool full) { (void)d, (void)full; unsures++; }
int mail_posted_join(Draft *copy) { if (!joins || !mail_posted(copy)) return 0; free(copy->mark), copy->mark = xstrdup("later"); return joins; }
void mail_files_back(Draft *copy) { (void)copy; }
static char aside_there[80]; // the sealed copy that is on the disk
static atomic_bool aside_full;
static atomic_int asides_put_; // how often one was written
const char *mail_file_aside(Draft *d, int i) {
    OutFile *f = &d->files.v[i];
    if (f->path) { if (!f->kept) f->kept = xstrdup("#kept/back/path/0/2"); return str_eq(aside_there, f->kept) ? NULL : f->kept; }
    if (f->data.n <= DRAFT_DATA || f->path || f->blob) return NULL;
    if (!f->kept) f->kept = xstrdup("#kept/back/large/0/1");
    return str_eq(aside_there, f->kept) ? NULL : f->kept;
}
void file_unread(const char *path, char err[256]) { (void)path; snprintf(err, 256, "gone"); }
bool mail_file_bare(const OutFile *f) { return f->path && !f->data.n && !f->blob && !(f->kept && str_eq(aside_there, f->kept)); }
bool mail_aside_put(const char *name, const void *p, size_t n) {
    (void)p;
    if (aside_full) { errno = ENOSPC; return false; }
    CHECK(n > DRAFT_DATA || str_eq(name, "#kept/back/path/0/2"));
    asides_put_++;
    snprintf(aside_there, sizeof aside_there, "%s", name);
    return true;
}
static char *unwanted;
void mail_back_gone(const char *l) { free(unwanted), unwanted = xstrdup(l); }
void mail_posted_whole(const char *l) { free(whole), whole = xstrdup(l); }
static const char *waits_; // in the outbox
bool mail_outbox_has(const char *l) { return waits_ && str_eq(waits_, l); }
static int numbers;
static Vec(Composer *) made; // so that nothing is lost sight of
Composer *compose_open(Draft *d) { Composer *c = xcalloc(1, sizeof *c); vec_push(&made, c); c->num = ++numbers; c->d = *d; *d = (Draft){0}; vec_push(&app.composers, c); return c; }
Composer *compose_aside(Draft *d) { asides++; Composer *c = compose_open(d); c->place = PLACE_TAB; return c; }
void compose_save(Composer *c) { keep_write(c); c->saved_once = true; }

static struct { FileDone done; void *user; } notes_[8]; static int noted_n;
static void note_waits(const char *path, const void *p, size_t n, int mode, FileDone done, void *user) { (void)path, (void)n, (void)mode; if (p && noted_n < 8) notes_[noted_n].done = done, notes_[noted_n++].user = user; }
static void settle(void) { for (int i = 0; i < 12; i++) { if (k.running) keep_flush(STEADY); loop_step(.004); } }
static char home[] = "/tmp/fosta-keep-XXXXXX";
static int count(const char *part) { // files whose name has it; NULL: letters
    DIR *d = opendir(k.dir);
    int n = 0;
    for (struct dirent *e; d && (e = readdir(d));) n += part ? strstr(e->d_name, part) != NULL : e->d_name[0] != '.' && !strchr(e->d_name, '.');
    if (d) closedir(d);
    return n;
}
static Composer *letter(const char *subject) { Draft d = {.subject = xstrdup(subject), .encrypt = true}; Composer *c = compose_open(&d); compose_save(c); settle(); return c; }
static bool open_with(const char *subject) { for (int i = 0; i < app.composers.n; i++) if (str_eq(app.composers.v[i]->d.subject, subject)) return true; return false; }
static int opened_times(const char *subject) { int n = 0; for (int i = 0; i < app.composers.n; i++) n += !app.composers.v[i]->dead && str_eq(app.composers.v[i]->d.subject, subject); return n; }
static void next_start(void) { // the program begins anew; the files are what is left
    app.composers.n = 0;
    settle();
    wipe(key, 32);
    for (int i = 0; i < k.notes.n; i++) free(k.notes.v[i].old);
    k.notes.n = 0;
    key_is = KEY_UNKNOWN, key_why = 0, ask_again = 0, said[0] = 0, said_fn = NULL, sure = false;
    k.session++;
}

// A file is attached, and the program is killed with -9 while nobody has read it yet; another one is written to its path; the program begins again, as a process of its own each time.
// The letter says then which one was attached: with that compose_photos.c refuses the other (test_compose.c, test_exchanged_photo)
static int lived(const char *act) {
    char path[300], key_[300];
    Buf b = {0};
    snprintf(path, sizeof path, "%s/holiday.jpg", getenv("HOME")); snprintf(key_, sizeof key_, "%s/held", getenv("HOME"));
    app.ui = xcalloc(1, 4096);
    loop_init();
    if (*act != '1' && read_file(key_, &b)) held = xstrndup(b.p, b.n);
    if (*act == '1') {
        Composer *c = letter("Killed");
        vec_push(&c->d.files, ((OutFile){.name = xstrdup("holiday.jpg"), .type = xstrdup("image/jpeg"), .path = xstrdup(path), .size = 5, .stamp = draft_stamp(path), .spot = SPOT_LOOK}));
        keep_write(c); settle();
        if (keep_state(c->num) != KEEP_DONE || !held || !write_file(key_, held, strlen(held), 0600)) return 3;
        raise(SIGKILL);
    }
    keep_restore(); settle();
    const OutFile *f = app.composers.n == 1 && app.composers.v[0]->d.files.n == 1 ? &app.composers.v[0]->d.files.v[0] : NULL;
    Buf got = {0};
    const int is = !f || !str_eq(f->path, path) ? 4 : draft_bytes(f, &got) ? *act == '2' ? 0 : 5 : 6; // 6: it is not taken
    buf_free(&got), buf_free(&b);
    return is;
}
static int lives(const char *act) { // the exit, or minus the signal
    const pid_t p = fork();
    int is = 0;
    if (!p) { setenv("LIVED", act, 1); execl("/proc/self/exe", "test", NULL); _exit(9); }
    waitpid(p, &is, 0);
    return WIFSIGNALED(is) ? -WTERMSIG(is) : WEXITSTATUS(is);
}
static void killed_for_good(void) {
    char path[300], wipe_all[2400];
    snprintf(wipe_all, sizeof wipe_all, "rm -f '%s'/0* '%s'/[1-9a-f]*", k.dir, k.dir);
    snprintf(path, sizeof path, "%s/holiday.jpg", getenv("HOME"));
    CHECK(write_file(path, "paper", 5, 0600));
    CHECK(!system(wipe_all) && lives("1") == -SIGKILL);
    CHECK(lives("2") == 0); // it is the same one
    CHECK(!system(wipe_all) && lives("1") == -SIGKILL && write_file(path, "straw", 5, 0600));
    CHECK(lives("3") == 6);
    CHECK(!system(wipe_all));
}
static void refused_later(const char *path, const void *p, size_t n, int mode, FileDone done, void *user) { (void)path, (void)p, (void)n, (void)mode; if (done) done(user, ENOSPC); }
int main(void) {
    if (getenv("LIVED")) return lived(getenv("LIVED"));
    if (!mkdtemp(home)) return 2;
    static const char *const vars[] = {"HOME", "XDG_DATA_HOME", "XDG_CONFIG_HOME", "XDG_CACHE_HOME"};
    for (int i = 0; i < COUNT(vars); i++) setenv(vars[i], home, 1);
    app.ui = xcalloc(1, 4096);
    loop_init();

    // The first letter makes the key; the next start brings it back
    letter("One");
    CHECK(sets == 1 && count(NULL) == 1 && keep_works());
    next_start(); keep_restore(); settle();
    CHECK(open_with("One") && app.composers.n == 1); CHECK(count(NULL) == 1 && sets == 1);
    CHECK(orders == 1); // it is to be encrypted: whatever the last run left in the open goes

    // Locked: the files stay, no key is made, a new letter lives in memory, and it is said
    char *first = xstrdup(held);
    next_start(); shut = true; keep_restore(); settle();
    CHECK(app.composers.n == 0 && count(NULL) == 1 && sets == 1); CHECK(strstr(said, "locked"));
    letter("Two");
    CHECK(!keep_works() && count(NULL) == 1);
    int before = asked;
    for (int i = 0; i < 20; i++) letter("More");
    CHECK(asked == before); // the keyring is not asked at every stroke
    while (app.composers.n > 1) keep_drop(app.composers.v[--app.composers.n]->num);
    // Open again: what waited comes back, what lived in memory is written
    shut = false; keep_try_again(); settle(); settle();
    CHECK(open_with("One") && open_with("Two") && keep_works()); CHECK(count(NULL) == 2 && sets == 1); CHECK(str_eq(held, first)); free(first);
    next_start(); keep_restore(); settle();
    CHECK(open_with("One") && open_with("Two"));

    // The key is not there although letters are: they are not touched, and no new key is made by itself
    next_start(); char *kept = held; held = NULL; says = SECRET_ABSENT; keep_restore(); settle();
    CHECK(app.composers.n == 0 && count(NULL) == 2 && sets == 1); CHECK(strstr(said, "gone") && said_fn);
    letter("Three"); CHECK(!keep_works() && sets == 1);
    // It turns up after all
    held = kept; keep_try_again(); settle(); settle();
    CHECK(open_with("One") && open_with("Two") && keep_works() && sets == 1);

    // Another key in its place opens nothing: the same
    next_start(); free(held); held = xstrdup("AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA="); keep_restore(); settle();
    CHECK(app.composers.n == 0 && count(NULL) == 3 && count("unreadable") == 0 && sets == 1);
    // Lost for good, and the person wants a new key: the old letters are set aside, not deleted
    next_start(); free(held); held = NULL; says = SECRET_ABSENT; keep_restore(); settle();
    CHECK(count(NULL) == 3 && said_fn);
    letter("Four"); CHECK(!keep_works());
    if (said_fn) said_fn(NULL);
    settle(); settle();
    CHECK(keep_works() && sets == 2); CHECK(count("unreadable") == 3 && count(NULL) == 1);
    next_start(); keep_restore(); settle(); CHECK(open_with("Four") && app.composers.n == 1);

    // A damaged copy is set aside, the others come back
    next_start();
    char path[1300]; snprintf(path, sizeof path, "%s/00000000-9", k.dir); write_file(path, "this is not a sealed letter at all, but long enough", 51, 0600);
    keep_restore(); settle();
    CHECK(open_with("Four") && count("unreadable") == 4);

    // What it answers and was saved as is found again, however late the mailbox comes; what is gone is given up
    next_start();
    char wipe_all[2400]; snprintf(wipe_all, sizeof wipe_all, "rm -f '%s'/0* '%s'/[1-9a-f]*", k.dir, k.dir); CHECK(!system(wipe_all));
    Composer *re = compose_open(&(Draft){.subject = xstrdup("Reply"), .account = 2, .reply_to_email = 1, .draft_email = 2, .mark = xstrdup("m1")});
    compose_save(re); settle();
    next_start(); keep_restore(); settle();
    CHECK(app.composers.n == 1); re = app.composers.v[0];
    CHECK(links_wait(re) && re->d.reply_to_email == -1 && !re->d.draft_email && str_eq(re->links[LINK_SAVED], "draft-2"));
    CHECK(!links_find(re, false) && links_wait(re));
    next_start(); keep_restore(); settle(); // once more, before anything was loaded: the names are still there
    re = app.composers.v[0]; CHECK(links_wait(re) && str_eq(re->links[LINK_ANSWERS], "asked"));
    loaded = true;
    CHECK(links_find(re, false) && !links_wait(re) && re->d.reply_to_email == 1 && re->d.draft_email == 2 && !re->d.forward_email);
    mails[2].jid = "draft-3"; // the server has a newer one than the copy knows
    next_start(); keep_restore(); settle(); re = app.composers.v[0];
    CHECK(links_wait(re) && re->d.reply_to_email == 1);
    newest = 2; // found by its mark, although it has another name
    CHECK(links_find(re, false) && !links_wait(re) && re->d.draft_email == 2);
    mails[2].jid = "draft-2"; newest = 0; compose_save(re); settle(); mails[2].jid = "draft-3";
    next_start(); keep_restore(); settle(); re = app.composers.v[0];
    CHECK(links_wait(re) && !re->d.draft_email);
    account.state = ACC_OK, account.sync = 1;
    CHECK(links_find(re, false) && !links_wait(re) && !re->d.draft_email);
    keep_drop(re->num); settle();
    next_start(); letter("Four");

    // A disk that takes nothing: a file may have no bytes. The letter knows, and the others are not blamed for it
    struct rlimit none = {0, RLIM_INFINITY}, all = {RLIM_INFINITY, RLIM_INFINITY};
    signal(SIGXFSZ, SIG_IGN);
    getrlimit(RLIMIT_FSIZE, &all);
    none.rlim_max = all.rlim_max;
    Composer *four = app.composers.v[0];
    CHECK(keep_state(four->num) == KEEP_DONE);
    int files = count(NULL);
    setrlimit(RLIMIT_FSIZE, &none);
    Composer *five = letter("Five");
    CHECK(keep_state(five->num) == KEEP_FAILED && keep_state(four->num) == KEEP_DONE && !keep_works());
    CHECK(strstr(keep_trouble(five->num), "disk"));
    // Letters of an earlier run come back, but their new copies cannot be written: the old ones stay
    next_start(); keep_restore(); settle();
    CHECK(open_with("Four") && keep_state(app.composers.v[0]->num) == KEEP_FAILED && count(NULL) == files);
    next_start(); keep_restore(); settle();
    CHECK(open_with("Four"));
    setrlimit(RLIMIT_FSIZE, &all);
    write_again(NULL); settle();
    CHECK(keep_works() && count(NULL) == files); // written, and only now the old one went
    next_start(); keep_restore(); settle();
    CHECK(open_with("Four") && app.composers.n == 1);

    // The copy is older than what was saved among the drafts. 0: it is not: it opens as what it was. 1: it is: it opens as a letter of its own, or it would take the place of the newer one, and that is said.
    // 2: and the copy says Encrypt: the same, for nobody has ordered that the open ones go, and the newer words may be nowhere else. 3: that was ordered: it is found by its old name
    for (int way = 0; way < 4; way++) {
        static const char *const NAME[] = {"As it was", "Older", "Older, and sealed", "Older, and ordered"};
        next_start();
        Composer *older = letter(NAME[way]);
        older->d.encrypt = way > 1, older->d.mark = xstrdup("m7");
        snprintf(older->d.letter, sizeof older->d.letter, "00000000000000a%d", way);
        older->d.rev = 4;
        keep_write(older); settle();
        CHECK(keep_state(older->num) == KEEP_DONE && older->d.rev == 5);
        saved_rev = way ? 8 : 5, ordered = way == 3 ? "m7" : NULL;
        snprintf(older_letter, sizeof older_letter, "%s", older->d.letter), saved_letter = older_letter;
        char name_then[60] = "";
        for (int start = 0; start < 2; start++) { // the disk stays full: the next start finds the same copy once more, and it has the same name then
            const bool beside = way == 1 || way == 2;
            next_start();
            if (!start) setrlimit(RLIMIT_FSIZE, &none);
            went_up = 0, went_home = NULL;
            keep_restore(); settle();
            const Composer *is = NULL;
            for (int i = 0; i < app.composers.n; i++) if (str_eq(app.composers.v[i]->d.subject, NAME[way])) is = app.composers.v[i];
            CHECK(is && is->d.mark && is->d.encrypt == (way > 1) && str_eq(is->d.mark, "m7") == !beside && (!beside || (!is->d.draft_email && strcmp(is->d.letter, older_letter) && str_eq(is->beside, "m7") && is->held == (way == 1 ? 5 : 0))));
            CHECK((strstr(said, "A newer version of this letter") != NULL) == beside);
            CHECK(went_up == (way == 1)); // its files have no names there any more, so they go up anew
            keep_restore(), settle(); // the keyring opens, and the files are looked at once more: it lies open already, and is there once
            CHECK(opened_times(NAME[way]) == 1);
            if (way == 1 && start) { // there is room, and it is written anew, under its own number: at the next start too it is a copy in which nobody has written on
                setrlimit(RLIMIT_FSIZE, &all);
                write_again(NULL); settle();
                next_start(); keep_restore(); settle();
                is = NULL;
                for (int i = 0; i < app.composers.n; i++) if (str_eq(app.composers.v[i]->d.subject, NAME[way])) is = app.composers.v[i];
                CHECK(is && is->held == 5 && is->beside && str_eq(is->beside, "m7") && str_eq(is->d.mark, name_then));
                next_start(), keep_restore(), keep_restore(), settle(); // both have read the same file before it opens
                CHECK(opened_times(NAME[way]) == 1);
                is = NULL;
                for (int i = 0; i < app.composers.n; i++) if (str_eq(app.composers.v[i]->d.subject, NAME[way])) is = app.composers.v[i];
            }
            if (is && is->d.mark) { CHECK(!start || str_eq(name_then, is->d.mark)); snprintf(name_then, sizeof name_then, "%s", is->d.mark); }
        }
        setrlimit(RLIMIT_FSIZE, &all);
        *withdrawn = 0, saved_rev = 0, ordered = NULL, saved_letter = NULL;
        for (int i = app.composers.n; i-- > 0;) keep_drop(app.composers.v[i]->num), app.composers.v[i]->dead = true;
        settle();
        next_start(); keep_restore(); settle();
        for (int i = app.composers.n; i-- > 0;) if (str_eq(app.composers.v[i]->d.subject, NAME[way])) keep_drop(app.composers.v[i]->num), app.composers.v[i]->dead = true;
        settle();
    }

    // A large file, a full disk, and the letter is written a second time while the first writing still waits for the key: it is not called saved, for the file has no copy
    next_start();
    {
        Draft d = {.subject = xstrdup("Large, twice")};
        OutFile f = {.name = xstrdup("scan.pdf"), .type = xstrdup("application/pdf"), .size = DRAFT_DATA + 1};
        char *z = xcalloc(1, DRAFT_DATA + 1);
        buf_add(&f.data, z, DRAFT_DATA + 1), free(z);
        vec_push(&d.files, f);
        *aside_there = 0; aside_full = true; key_slow = 300;
        Composer *c = compose_open(&d);
        keep_write(c);
        for (double end = now_s() + STEADY; now_s() < end && !key_asked;) usleep(1000);
        keep_write(c);
        settle();
        CHECK(!*aside_there && (keep_state(c->num) != KEEP_DONE || keep_bare(c->num)));
        aside_full = false; key_slow = 0;
        keep_write(c); settle();
        CHECK(*aside_there && keep_state(c->num) == KEEP_DONE && !keep_bare(c->num));
        *aside_there = 0;
        asides_put_ = 0;
    }

    // The newest version waits here for a connection, and has not been on the server yet: the letter opens with those words, as what it was, with Encrypt or without, and nothing beside it
    for (int way = 0; way < 2; way++) {
        next_start();
        Composer *older = letter("Not newest");
        older->d.encrypt = way, older->d.mark = xstrdup("m1");
        snprintf(older->d.letter, sizeof older->d.letter, "00000000000000b%d", way);
        older->d.rev = 4;
        keep_write(older); settle();
        waits_over = 0, saved_rev = 8, newest_here = true, loaded = true, newest = 2, mails[2].jid = "#draft7";
        next_start(); keep_restore(); settle();
        CHECK(waits_over == 1); // and the words of it are let go
        const Composer *is = NULL;
        for (int i = 0; i < app.composers.n; i++) { if (str_eq(app.composers.v[i]->d.subject, "Newest")) is = app.composers.v[i]; CHECK(!str_eq(app.composers.v[i]->d.subject, "Not newest")); }
        CHECK(is && str_eq(is->d.mark, "m1") && !is->beside && !is->held && is->d.encrypt == way && is->d.rev > 8 && str_ifind(is->d.html, "newest words") && !strstr(said, "A newer version"));
        saved_rev = 0, newest_here = false, loaded = false, newest = 0, mails[2].jid = "draft-2";
        for (int i = app.composers.n; i-- > 0;) keep_drop(app.composers.v[i]->num), app.composers.v[i]->dead = true;
        settle();
    }

    // The newest version waits here, and its order has not the bytes of a file yet: the sealed copy has them, or the older copy that came back does (837024200)
    for (int way = 0; way < 2; way++) {
        next_start();
        Composer *older = letter("Not newest, with a file");
        older->d.mark = xstrdup("m1"), older->d.rev = 4;
        snprintf(older->d.letter, sizeof older->d.letter, "00000000000000d%d", way);
        OutFile f = {.name = xstrdup("scan.pdf"), .type = xstrdup("application/pdf"), .size = 5, .mark = xstrdup("abcdefabcdefabcdefabcdefabcdefabcdef")};
        buf_add(&f.data, "bytes", 5);
        vec_push(&older->d.files, f);
        keep_write(older); settle();
        saved_rev = 8, newest_here = true, newest_file = older->d.files.v[0].mark, newest_kept = !way, loaded = true, newest = 2;
        next_start(); keep_restore(); settle();
        const Composer *is = NULL;
        for (int i = 0; i < app.composers.n; i++) if (str_eq(app.composers.v[i]->d.subject, "Newest")) is = app.composers.v[i];
        CHECK(is && is->d.files.n == 1);
        if (is && is->d.files.n) CHECK(way ? is->d.files.v[0].data.n == 5 && !memcmp(is->d.files.v[0].data.p, "bytes", 5) : str_eq(is->d.files.v[0].blob, "#kept/back/here"));
        saved_rev = 0, newest_here = false, newest_file = NULL, loaded = false, newest = 0;
        for (int i = app.composers.n; i-- > 0;) keep_drop(app.composers.v[i]->num), app.composers.v[i]->dead = true;
        settle();
    }
    // The same, and another file lies by now where that one was attached, as long as it is: the bytes that the older copy has are not let go for it. Nor is the one there taken for it
    for (int way = 0; way < 4; way++) { // 1, 3: nobody had read it yet when the run ended; 2, 3: it is still the same one
        next_start(); CHECK(!system(wipe_all));
        char at[300];
        snprintf(at, sizeof at, "%s/replaced.pdf", getenv("HOME"));
        CHECK(write_file(at, "bytes", 5, 0600));
        const u64 stamp = draft_stamp(at);
        Composer *older = letter("Not newest, and its file");
        older->d.mark = xstrdup("m1"), older->d.rev = 4;
        snprintf(older->d.letter, sizeof older->d.letter, "0000000000000d1%d", way);
        OutFile f = {.name = xstrdup("scan.pdf"), .type = xstrdup("application/pdf"), .size = 5, .mark = xstrdup("abcdefabcdefabcdefabcdefabcdefabcdef")};
        buf_add(&f.data, "bytes", 5);
        vec_push(&older->d.files, f);
        keep_write(older); settle();
        if (way < 2) CHECK(!unlink(at) && write_file(at, "other", 5, 0600) && draft_stamp(at) != stamp);
        saved_rev = 8, newest_here = true, newest_file = older->d.files.v[0].mark, newest_kept = false, loaded = true, newest = 2;
        newest_at = at, newest_unread = way & 1 ? stamp : 0, newest_sum = way & 1 ? 0 : draft_sum(&older->d.files.v[0]);
        next_start(); keep_restore(); settle();
        const Composer *is = NULL;
        for (int i = 0; i < app.composers.n; i++) if (str_eq(app.composers.v[i]->d.subject, "Newest")) is = app.composers.v[i];
        const OutFile *o = is && is->d.files.n == 1 ? &is->d.files.v[0] : NULL;
        CHECK(o && (way == 3 ? o->path && !o->data.n : o->data.n == 5 && !memcmp(o->data.p, "bytes", 5) && !o->path));
        saved_rev = 0, newest_here = false, newest_file = NULL, loaded = false, newest = 0, newest_at = "/nonexistent/scan.pdf", newest_unread = newest_sum = 0;
        for (int i = app.composers.n; i-- > 0;) keep_drop(app.composers.v[i]->num), app.composers.v[i]->dead = true;
        settle(), unlink(at);
    }
    // The older copy had opened beside the newer one and was written down, and the power takes the note of the newer one: the letter opens as itself, and not that one beside it (833043586)
    for (int way = 0; way < 2; way++) { // 1: somebody has written on in it: both are there
        next_start(); CHECK(!system(wipe_all));
        Composer *a = letter("Itself, and beside itself"), *b = letter("Itself, and beside itself");
        snprintf(a->d.letter, sizeof a->d.letter, "00000000000000e1"), snprintf(b->d.letter, sizeof b->d.letter, "00000000000000e1");
        a->d.mark = xstrdup("m7"), b->d.mark = xstrdup("m8"), a->d.encrypt = b->d.encrypt = false;
        a->d.rev = 4, keep_write(a), settle();
        letter_beside(b->d.letter, 5), b->d.rev = 5, b->held = way ? 0 : 5, b->beside = xstrdup("m7"), keep_write(b), settle();
        next_start(); keep_restore(); settle();
        CHECK(opened_times("Itself, and beside itself") == 1 + way);
        for (int i = app.composers.n; i-- > 0;) keep_drop(app.composers.v[i]->num), app.composers.v[i]->dead = true;
        settle();
    }

    // Send was pressed, the program ended before the letter could go, and the slow disk has only an older copy: what was saved last says it, and so does the letter that opens, beside the newer one or with its words (848041222)
    for (int way = 0; way < 4; way++) { // 1, 3: Send had not been pressed; 2, 3: the newest version waits here
        next_start(); CHECK(!system(wipe_all));
        Composer *older = letter("Older than Send");
        older->d.encrypt = false, older->d.mark = xstrdup("m1"), older->d.rev = 4;
        snprintf(older->d.letter, sizeof older->d.letter, "00000000000000f%d", way);
        keep_write(older); settle();
        snprintf(older_letter, sizeof older_letter, "%s", older->d.letter), saved_letter = older_letter;
        saved_rev = 8, saved_unsent = !(way & 1), newest_here = way > 1;
        next_start(); keep_restore(); settle();
        CHECK(app.composers.n == 1 && app.composers.v[0]->unsent == (way & 1 ? UNSENT_NOT : UNSENT_SAY) && !!app.composers.v[0]->beside == (way < 2));
        saved_rev = 0, saved_unsent = newest_here = false, saved_letter = NULL;
        for (int i = app.composers.n; i-- > 0;) keep_drop(app.composers.v[i]->num), app.composers.v[i]->dead = true;
        settle();
    }

    // The first key cannot be put anywhere, as the secrets lie on the same disk: the keyring is not to blame
    next_start(); store = SECRET_FILE; shut = true; setrlimit(RLIMIT_FSIZE, &none);
    five = letter("Six");
    CHECK(keep_state(five->num) == KEEP_FAILED && strstr(keep_trouble(five->num), "disk"));
    setrlimit(RLIMIT_FSIZE, &all); shut = false; store = SECRET_SERVICE;
    write_again(NULL); settle();
    CHECK(keep_state(five->num) == KEEP_DONE);

    // No keyring at all, a file that a chip seals, and the chip does not answer for a moment: not the keyring, and tried again soon
    next_start(); store = SECRET_FILE; shut = true;
    five = letter("Chip");
    CHECK(keep_state(five->num) == KEEP_FAILED && strstr(keep_trouble(five->num), "chip"));
    int tried = asked;
    shut = false; ask_again = 0; write_again(NULL); settle(); store = SECRET_SERVICE;
    CHECK(asked > tried && keep_state(five->num) == KEEP_DONE);

    // Encrypt is switched on while the disk does not answer: the copy still says no, but it comes back switched on (291)
    next_start();
    five = letter("Sealed late"); five->d.encrypt = false; keep_write(five); settle();
    CHECK(keep_state(five->num) == KEEP_DONE && count(".sealed") == 0);
    five->d.encrypt = true; keep_seal(five->num);
    CHECK(count(".sealed") == 1);
    next_start(); keep_restore(); settle(); // killed before the new copy was written
    int late = -1;
    for (int i = 0; i < app.composers.n; i++) if (str_eq(app.composers.v[i]->d.subject, "Sealed late")) late = i;
    CHECK(late >= 0 && app.composers.v[late]->d.encrypt); CHECK(count(".sealed") == 0); // bring_back has written it anew, with the switch in it
    // A file is taken out, and the program is killed before the copy without it is written: it stays out, and the other one is there. Once the copy knows it, nothing lies beside it
    five = letter("Taken out");
    for (int i = 0; i < 2; i++) vec_push(&five->d.files, ((OutFile){.name = xstrdup(i ? "stays" : "goes"), .type = xstrdup("text/plain"), .blob = xstrdup(i ? "b2" : "b1"), .size = 5, .progress = 1}));
    keep_write(five); settle();
    // The disk takes no note of it: that is said
    void (*later_was)(const char *, const void *, size_t, int, FileDone, void *) = file_later;
    *said = 0, file_later = refused_later;
    keep_taken(five->num, five->d.files.v[0].mark);
    file_later = later_was;
    CHECK(strstr(said, "a file was taken out") && count(".out-") == 0);
    *said = 0;
    keep_taken(five->num, five->d.files.v[0].mark);
    CHECK(count(".out-") == 1 && !*said);
    next_start(); keep_restore(); settle();
    late = -1;
    for (int i = 0; i < app.composers.n; i++) if (str_eq(app.composers.v[i]->d.subject, "Taken out")) late = i;
    CHECK(late >= 0 && app.composers.v[late]->d.files.n == 1 && str_eq(app.composers.v[late]->d.files.v[0].name, "stays")); CHECK(count(".out-") == 0);
    // Where the disk does not take that note it is said, and no more as soon as it has it; and the window does not wait for it
    Composer *l_ = app.composers.v[late];
    void (*goes)(const char *, const void *, size_t, int, FileDone, void *) = file_later;
    file_later = note_waits, noted_n = 0;
    keep_seal(l_->num);
    CHECK(noted_n >= 1 && !l_->seal_unsure);
    for (int i = 0; i < noted_n; i++) notes_[i].done(notes_[i].user, ENOSPC);
    CHECK(l_->seal_unsure);
    for (int i = 0; i < noted_n; i++) notes_[i].done(notes_[i].user, 0);
    CHECK(!l_->seal_unsure);
    file_later = goes;
    // The power goes, and of the two only the order was on the disk
    five = letter("Order only"); five->d.encrypt = false; five->d.mark = xstrdup("m7"); keep_write(five); settle();
    ordered = "m7"; next_start(); keep_restore(); settle(); ordered = NULL;
    for (int i = late = 0; i < app.composers.n; i++) if (str_eq(app.composers.v[i]->d.subject, "Order only")) late = app.composers.v[i]->d.encrypt;
    CHECK(late == 1);
    // Taken back from the outbox: that lets go of it when the copy here is on the disk, not before; and when a letter comes back
    five = letter("Taken back"); int calls = again;
    five->taken_back = 8; five->d.mark = xstrdup("m8");
    CHECK(again == calls);
    keep_write(five); settle();
    CHECK(again == calls + 1 && again_time == 8 && !five->taken_back);
    next_start(); keep_restore(); settle(); CHECK(again == calls + 1); // of an earlier run the outbox itself knows (mail_posted)
    // Switched to and fro: only a copy written after the last switch takes the file away
    five = letter("To and fro"); five->d.encrypt = false; keep_write(five); settle();
    keep_seal(five->num); keep_seal(five->num); five->d.encrypt = true; keep_write(five); settle();
    CHECK(count(".sealed") == 0 && keep_state(five->num) == KEEP_DONE);
    keep_seal(five->num); keep_drop(five->num); settle();
    CHECK(count(".sealed") == 0);

    // A letter that was sent: its copy goes only when the outbox is on the disk, for certain, and has the pasted files as well (514)
    next_start(); CHECK(!system(wipe_all));
    Composer *sent = compose_open(&(Draft){.subject = xstrdup("Sent"), .letter = "aaaa"}); compose_save(sent); settle();
    written = false; keep_drop(sent->num); settle(); CHECK(count(NULL) == 1);
    written = true, certain = false; loop_step(.2); settle(); CHECK(count(NULL) == 1);
    sent = compose_open(&(Draft){.subject = xstrdup("Sent"), .letter = "bbbb"});
    vec_push(&sent->d.files, ((OutFile){.name = xstrdup("a.txt"), .size = 3})); buf_str(&sent->d.files.v[0].data, "abc");
    compose_save(sent); settle(); certain = true;
    int synced = syncs; keep_drop(sent->num); CHECK(whole && str_eq(whole, "bbbb")); settle();
    CHECK(count(NULL) == 1 && syncs > synced);
    // The words go to the disk at once, and wait for nothing else; only when it was taken back that comes first, or the next start finds both
    sent = compose_open(&(Draft){.subject = xstrdup("Words"), .letter = "9999"});
    synced = syncs; compose_save(sent); settle(); CHECK(syncs == synced && count(NULL) == 2);
    // The first one of a run is not called kept before its key is certain, too: without that nobody can read it after a power cut
    sure = false;
    certain = false;
    compose_save(sent); settle(); CHECK(keep_state(sent->num) != KEEP_DONE);
    certain = true;
    synced = syncs; compose_save(sent); settle(); CHECK(syncs == synced + 1 && keep_state(sent->num) == KEEP_DONE);
    synced = syncs, sent->taken_back = 21; compose_save(sent); settle(); CHECK(syncs == synced + 1 && !sent->taken_back && again_time == 21);
    // The sealed copies of its files stay while it is open, also when this copy has them: the next ones may not get onto a full disk, and this copy goes when it is sent (573)
    free(unwanted), unwanted = NULL;
    vec_push(&sent->d.files, ((OutFile){.name = xstrdup("a.txt"), .size = 3, .blob = xstrdup("#kept/back/9999/1/0")}));
    compose_save(sent); settle(); CHECK(!unwanted);
    free(sent->d.files.v[0].blob), sent->d.files.v[0].blob = NULL; buf_str(&sent->d.files.v[0].data, "abc"); sent->dirty = true; compose_redraw(sent);
    compose_save(sent); sent->dirty = false; settle(); CHECK(!unwanted);
    sent->d.files.n = 0;
    { // Closed or thrown away they go, but not before what took its place is written, and not when the letter is open once more by then (Undo)
        for (int again_ = 0; again_ < 2; again_++) {
            Composer *shut_ = compose_open(&(Draft){.subject = xstrdup("Closed"), .letter = "7777"}); compose_save(shut_); settle();
            written = false; keep_drop(shut_->num); shut_->dead = true; loop_step(.2); settle(); CHECK(!unwanted);
            Composer *open = again_ ? compose_open(&(Draft){.subject = xstrdup("Closed"), .letter = "7777"}) : NULL;
            written = true; loop_step(.2); settle(); CHECK(again_ ? !unwanted : unwanted && str_eq(unwanted, "7777"));
            free(unwanted), unwanted = NULL;
            if (open) { keep_drop(open->num); open->dead = true; settle(); CHECK(unwanted && str_eq(unwanted, "7777")); free(unwanted), unwanted = NULL; }
        }
    }
    { // A file that is too large for this copy, and only in memory: it is not called kept before it lies beside it, sealed, and it is written once. The next start finds it (634)
        Composer *big = compose_open(&(Draft){.subject = xstrdup("Large"), .letter = "1212", .encrypt = true, .account = 1});
        OutFile f = {.name = xstrdup("scan.pdf"), .type = xstrdup("application/pdf"), .size = DRAFT_DATA + 1};
        char *z = xcalloc(1, DRAFT_DATA + 1);
        buf_add(&f.data, z, DRAFT_DATA + 1), free(z);
        vec_push(&big->d.files, f);
        aside_full = true; compose_save(big); settle(); CHECK(keep_state(big->num) == KEEP_FAILED && str_ifind(keep_trouble(big->num), "disk is full") && !asides_put_);
        aside_full = false; compose_save(big); settle(); CHECK(keep_state(big->num) == KEEP_DONE && asides_put_ == 1);
        compose_save(big); settle(); CHECK(keep_state(big->num) == KEEP_DONE && asides_put_ == 1);
        next_start(); keep_restore(); settle();
        Composer *b = NULL;
        for (int i = 0; i < app.composers.n; i++) if (str_eq(app.composers.v[i]->d.letter, "1212")) b = app.composers.v[i];
        CHECK(b && b->d.files.n == 1 && str_eq(b->d.files.v[0].blob, aside_there) && b->d.files.v[0].blob_in == 1);
        for (int i = app.composers.n; i-- > 0;) if (str_eq(app.composers.v[i]->d.letter, "1212")) { b->d.files.n = 0; keep_drop(app.composers.v[i]->num); app.composers.v[i]->dead = true; }
        settle();
        // One that lies where it was taken from has a copy as well. Where the disk is full it has none, and the letter is whole all the same
        CHECK(write_file("/tmp/fosta-keep-path.txt", "words", 5, 0600));
        Composer *at = compose_open(&(Draft){.subject = xstrdup("Path"), .letter = "3434", .encrypt = true, .account = 1});
        vec_push(&at->d.files, ((OutFile){.name = xstrdup("a.txt"), .type = xstrdup("text/plain"), .path = xstrdup("/tmp/fosta-keep-path.txt"), .size = 5, .sum = draft_sum(&(OutFile){.data = {.p = (char *)"words", .n = 5}})}));
        const int put = asides_put_;
        aside_full = true; compose_save(at); settle(); CHECK(keep_state(at->num) == KEEP_DONE && asides_put_ == put && keep_bare(at->num) == ENOSPC); // and that it has none is said: whoever tidies up would lose it
        aside_full = false; compose_save(at); settle(); CHECK(keep_state(at->num) == KEEP_DONE && asides_put_ == put + 1 && str_eq(aside_there, "#kept/back/path/0/2") && !keep_bare(at->num));
        compose_save(at); settle(); CHECK(asides_put_ == put + 1);
        *aside_there = 0, aside_full = true; compose_save(at); settle(); CHECK(keep_bare(at->num) == ENOSPC); // the original counts as long as it is there
        unlink("/tmp/fosta-keep-path.txt"); compose_save(at); settle(); CHECK(keep_state(at->num) == KEEP_FAILED && !keep_bare(at->num));
        aside_full = false;
        keep_drop(at->num); at->d.files.n = 0; at->dead = true; settle();
        for (int i = 0; i < app.composers.n; i++) if (str_eq(app.composers.v[i]->d.letter, "9999")) sent = app.composers.v[i];
        CHECK(sent->d.letter[0] == '9'); free(unwanted), unwanted = NULL;
    }
    // Sent again before its copy could be written: that time is over only when this one may go, and it is said of no other time (548)
    sent->taken_back = 22, written = false, calls = again;
    keep_drop(sent->num); loop_step(.2); settle(); CHECK(again == calls && !sent->taken_back);
    written = true; loop_step(.2); settle(); CHECK(again == calls + 1 && again_time == 22);
    compose_save(sent); settle();
    keep_drop(sent->num); settle(); CHECK(count(NULL) == 1); sent->dead = true;
    // The disk is full, so nothing can be written about it: it goes when the letter has gone, but not when it was only taken back. Then it may be the last one that has
    // the files, whatever the outbox has written: it goes when the letter that is open now is on the disk (589)
    for (int back = 0; back < 2; back++) {
        sent = compose_open(&(Draft){.subject = xstrdup("Full"), .letter = "ffff"}); compose_save(sent); settle();
        waits_ = "ffff", written = false; keep_drop(sent->num); sent->dead = true; loop_step(.2); settle(); CHECK(count(NULL) == 2);
        Composer *b = back ? compose_open(&(Draft){.subject = xstrdup("Full"), .letter = "ffff"}) : NULL;
        waits_ = NULL; loop_step(.2); settle(); CHECK(count(NULL) == 1 + back);
        written = true; loop_step(.2); settle(); CHECK(count(NULL) == 1 + back);
        if (!b) continue;
        sure = certain = false; compose_save(b); settle(); loop_step(.2); settle(); CHECK(keep_state(b->num) != KEEP_DONE && count(NULL) == 3);
        certain = true; compose_save(b); settle(); loop_step(.2); settle(); CHECK(count(NULL) == 2);
        keep_drop(b->num); b->dead = true; settle(); CHECK(count(NULL) == 1);
    }
    // Not at the end of the program either: what cannot go stays, and the next start sees to it
    sent = compose_open(&(Draft){.subject = xstrdup("Sent"), .letter = "cccc"}); compose_save(sent); settle();
    written = false; keep_drop(sent->num); keep_leave(.05); written = true; loop_step(.2); settle(); CHECK(count(NULL) == 2);
    // The next start finds the letter in both places: it is not open again (513). And it waits until it is known what the outbox has
    posted = "cccc", has_read = false; next_start(); keep_restore(); settle(); CHECK(!app.composers.n && count(NULL) == 2);
    has_read = true; for (int i = 0; i < 20; i++) loop_step(.02);
    settle(); CHECK(app.composers.n == 1 && str_eq(app.composers.v[0]->d.letter, "aaaa") && count(NULL) == 1);
    posted = NULL;
    // The outbox has later words, and only this copy the bytes: it opens as both, the outbox keeps its own until that is written, and the name it had is asked for (589)
    sent = compose_open(&(Draft){.subject = xstrdup("Joined"), .letter = "eeee", .mark = xstrdup("earlier"), .encrypt = true, .rev = 1}); compose_save(sent); settle();
    posted = "eeee", joins = 31, calls = again; next_start(); keep_restore(); settle();
    Composer *both = NULL;
    for (int i = 0; i < app.composers.n; i++) if (str_eq(app.composers.v[i]->d.letter, "eeee")) both = app.composers.v[i];
    CHECK(both && str_eq(both->d.mark, "later") && both->was.n == 1 && str_eq(both->was.v[0].mark, "earlier"));
    CHECK(again == calls + 1 && again_time == 31 && !both->taken_back);
    if (both) { keep_drop(both->num); both->dead = true; settle(); }
    posted = NULL, joins = 0;
    // It was on its way, and is called off because this copy has more: it opens when the disk has that for certain, and not before, or a power cut brings the order back. Once, though the copies are read again. Where the disk takes nothing it opens, and that is said
    for (int way = 0; way < 2; way++) {
        sent = compose_open(&(Draft){.subject = xstrdup("Called off"), .letter = "c0ff", .mark = xstrdup("earlier"), .encrypt = true, .rev = 1}); compose_save(sent); settle();
        posted = "c0ff", joins = 31, on_way = true, unsures = 0; next_start();
        counts_ = true, asked_when = 0, whole_disk = 0;
        keep_restore(); settle();
        for (int i = 0; i < 20; i++) loop_step(.01);
        CHECK(!opened_times("Called off"));
        keep_restore(); settle();
        CHECK(!opened_times("Called off"));
        whole_disk = way ? -1 : 1, posted = NULL, joins = 0, on_way = false;
        for (int i = 0; i < 20; i++) loop_step(.01);
        settle();
        CHECK(opened_times("Called off") == 1 && unsures == way);
        whole_disk = 1, counts_ = false;
        for (int i = app.composers.n; i-- > 0;) if (str_eq(app.composers.v[i]->d.letter, "c0ff")) keep_drop(app.composers.v[i]->num), app.composers.v[i]->dead = true;
        settle();
    }
    // Send had been pressed when the end came: the copy says so until that has been seen, and no longer. Or the outbox had it, and it opens all the same (778)
    for (int way = 0; way < 4; way++) { // sending, said and seen, the outbox had it, taken back from there
        next_start(); CHECK(!system(wipe_all));
        sent = compose_open(&(Draft){.subject = xstrdup("Unsent"), .letter = "7780", .encrypt = true});
        sent->sends = way != 2; compose_save(sent); settle();
        if (way == 1) sent->sends = false, sent->unsent = UNSENT_SAID, compose_save(sent), settle();
        unsent_ = way < 2 ? -1 : way == 2;
        next_start(); keep_restore(); settle();
        unsent_ = -1;
        CHECK(app.composers.n == 1 && (app.composers.v[0]->unsent == UNSENT_SAY) == (way == 0 || way == 2));
        next_start(); keep_restore(); settle(); // nobody has looked at it yet
        CHECK(app.composers.n == 1 && (app.composers.v[0]->unsent == UNSENT_SAY) == (way == 0 || way == 2));
        keep_drop(app.composers.v[0]->num); settle();
    }

    // Three copies of one letter, in every order that a directory can give them in: the last one counts, Encrypt stays, and every name it ever had is
    // looked for on the server (543)
    next_start(); CHECK(!system(wipe_all));
    static const int given[6][3] = {{0, 1, 2}, {0, 2, 1}, {1, 0, 2}, {1, 2, 0}, {2, 0, 1}, {2, 1, 0}};
    for (int kind = 0; kind < 8; kind++) for (int o = 0; o < 6; o++) { // kind: which of the three has Encrypt on
        Found f = {0};
        for (int i = 0; i < 3; i++) {
            const int w = given[o][i];
            Kept x = {.d = {.subject = xstrdup(w == 2 ? "last" : "earlier"), .mark = xstrdup(w == 2 ? "m2" : w ? "m1" : "m0"), .letter = "abcd", .rev = w + 1, .account = 4, .encrypt = kind >> w & 1}, .at = 10 - w};
            Buf at = {0};
            buf_fmt(&at, "%s/none-%d", home, w), x.path = at.p;
            if (w == 0) vec_push(&x.was, ((Was){xstrdup("before"), 3}));
            vec_push(&f.v, x);
        }
        const int synced_before = names_synced;
        one_of_each(&f); settle();
        CHECK(names_synced == synced_before + 2); // before each of the two older ones goes: the name of the last one may not be certain
        char names[80] = "";
        for (int i = 0; f.v.n && i < f.v.v[0].was.n; i++) strcat(strcat(names, f.v.v[0].was.v[i].mark), " ");
        CHECK(f.v.n == 1 && str_eq(f.v.v[0].d.subject, "last") && f.v.v[0].d.encrypt == (kind != 0));
        CHECK(f.v.n == 1 && f.v.v[0].was.n == 3 && strstr(names, "m0 ") && strstr(names, "m1 ") && strstr(names, "before "));
        for (int i = 0; i < f.v.n; i++) kept_free(&f.v.v[i]);
        vec_free(&f.v);
    }
    // Two letters with the same subject are two, also when one has no words yet: each comes back, once, and again after the next sudden end. As the simulator
    // left them (519, seed 12123385). With one number they are the same letter, and the last one written counts
    for (int same = 0; same < 2; same++) {
        next_start(); CHECK(!system(wipe_all));
        Composer *a = compose_open(&(Draft){.subject = xstrdup("Letter fga"), .mark = xstrdup("160c639ef4bd101bcf63175a"), .letter = "4793331e756e8ef3", .rev = 4, .encrypt = true, .html = xstrdup("<div>five words were in it</div>")});
        keep_write(a); settle();
        Composer *b = compose_open(&(Draft){.subject = xstrdup("Letter fga"), .mark = xstrdup("7508094b6c260945d99b0baf"), .letter = "b567765a7dcf5029", .rev = 1, .html = xstrdup("<div><br></div>")});
        if (same) strcpy(b->d.letter, a->d.letter);
        keep_write(b); settle(); CHECK(count(NULL) == 2);
        for (int start = 0; start < 2; start++) {
            next_start(); keep_restore(); settle();
            int words = 0, empty = 0;
            for (int i = 0; i < app.composers.n; i++) { const Draft *d = &app.composers.v[i]->d; if (strstr(d->html, "five words") && d->encrypt) words++; else empty++; }
            CHECK(words == 1 && empty == !same && count(NULL) == 2 - same);
        }
    }
    // Killed again right after a start: the old copy and the new one are one letter, and the newer words count (519)
    next_start(); CHECK(!system(wipe_all));
    for (int way = 0; way < 2; way++) { // by its number, or as an earlier version of the program wrote it, by its mark
        for (int i = 0; i < 3; i++) {
            Composer *c = compose_open(&(Draft){.subject = xstrdup(i == 1 + way ? "The newest" : "An older one"), .mark = xstrdup(way ? "same" : i ? "new mark" : "old mark"), .rev = i == 1 ? 7 : i, .encrypt = i == 1 + way, .account = 4});
            if (!way) strcpy(c->d.letter, "dddd");
            keep_write(c); settle(); // one after the other: by the time of the file it is told where nothing else says it
        }
        settle(); CHECK(count(NULL) == 3);
        next_start(); withdrawn[0] = 0; keep_restore(); settle();
        CHECK(app.composers.n == 1 && open_with("The newest") && app.composers.v[0]->d.encrypt && (way || app.composers.v[0]->d.rev >= 8));
        CHECK(!way == !!strstr(withdrawn, "old mark@4")); // it was open under that name
        settle(); CHECK(count(NULL) == 1);
        // The files are looked at once more, with the letter open: nothing changes, also while its new copy cannot be written
        keep_restore(); settle(); CHECK(app.composers.n == 1 && count(NULL) == 1);
        next_start(); setrlimit(RLIMIT_FSIZE, &none); keep_restore(); settle(); keep_restore(); settle(); CHECK(app.composers.n == 1 && count(NULL) == 1);
        setrlimit(RLIMIT_FSIZE, &all); write_again(NULL); settle(); CHECK(count(NULL) == 1);
        keep_drop(app.composers.v[0]->num); settle(); CHECK(count(NULL) == 0);
    }
    // Encrypt, and what lies open on the server under an earlier mark is in the copy itself: the order may be lost (515)
    next_start();
    sent = compose_open(&(Draft){.subject = xstrdup("Taken off"), .letter = "eeee", .mark = xstrdup("now"), .encrypt = true}); taking_add(sent, 5, "before", 3); compose_save(sent); settle();
    next_start(); withdrawn[0] = 0; keep_restore(); settle();
    CHECK(app.composers.n == 1 && str_eq(withdrawn, "before@3 ") && app.composers.v[0]->was.n == 1);
    next_start(); withdrawn[0] = 0; keep_restore(); settle(); CHECK(str_eq(withdrawn, "before@3 ")); // and again, until the server has done it
    keep_drop(app.composers.v[0]->num); settle();

    // The keyring opens, and says so: nobody has to wait five minutes
    next_start(); shut = true; five = letter("Seven");
    CHECK(keep_state(five->num) == KEEP_FAILED && strstr(keep_trouble(five->num), "keyring"));
    shut = false; on_keyring(on_keyring_user); settle(); settle();
    CHECK(keep_state(five->num) == KEEP_DONE);
    int then = asked;
    on_keyring(on_keyring_user); settle();
    CHECK(asked == then); // nothing waits: no question

    // A keyring that waits for its password: nobody waits for it, and nothing is called saved
    next_start(); slow = true;
    double t = calm_s();
    keep_flush(.1); // nothing to do
    five = compose_open(&(Draft){.subject = xstrdup("Eight")}); compose_save(five);
    keep_flush(.3);
    CHECK(calm_s() - t < 1 && keep_state(five->num) == KEEP_BUSY);
    CHECK(strstr(keep_trouble(five->num), "keyring"));
    slow = false; keep_flush(STEADY); settle();
    CHECK(keep_state(five->num) == KEEP_DONE);

    // 530: it comes back while something else is being written, for the keyring opened late: as a tab, and the keyboard stays where it is
    for (int k_ = 0; k_ < 2; k_++) {
        next_start(); five = compose_open(&(Draft){.subject = xstrdup("Nine")}); compose_save(five); settle();
        next_start(); busy = k_; asides = 0; keep_restore(); settle(); busy = false;
        Composer *back = NULL;
        for (int i = 0; i < app.composers.n; i++) if (str_eq(app.composers.v[i]->d.subject, "Nine")) back = app.composers.v[i];
        CHECK(back && asides >= k_ && (k_ == 0 || back->place == PLACE_TAB));
    }
    // Right after a start, and the disk is slow: a letter is taken back out of the outbox before the copies are read. An older copy of it does not open beside it, nor instead of it; the others come
    {
        next_start(); CHECK(!system(wipe_all));
        static const char its[] = "0123456789abcdef";
        Composer *c = letter("Taken back"); snprintf(c->d.letter, sizeof c->d.letter, "%s", its); compose_save(c); settle();
        letter("Another");
        next_start(); opening = its; keep_restore(); settle();
        for (double end = now_s() + .3; now_s() < end;) loop_step(.01);
        CHECK(!open_with("Taken back"));
        Draft d = {.subject = xstrdup("Taken back, all of it"), .encrypt = true, .rev = 50};
        snprintf(d.letter, sizeof d.letter, "%s", its);
        opening = NULL; compose_save(compose_open(&d));
        for (double end = now_s() + STEADY; now_s() < end && !open_with("Another");) loop_step(.01);
        for (double end = now_s() + .3; now_s() < end;) loop_step(.01);
        settle();
        CHECK(app.composers.n == 2 && open_with("Another") && open_with("Taken back, all of it") && !open_with("Taken back"));
        CHECK(count(NULL) == 2);
    }
    { // what was read at the start is not certain yet: nothing opens before, and a disk that takes nothing holds nothing up
        next_start(); CHECK(!system(wipe_all)); letter("Not certain");
        for (int full = 0; full < 2; full++) {
            next_start(); whole_disk = 0; keep_restore(); settle();
            for (double end = now_s() + .3; now_s() < end;) loop_step(.01);
            CHECK(!app.composers.n && copies_waited); // so long the outbox does not send what was taken back
            whole_disk = full ? -1 : 1;
            for (double end = now_s() + STEADY; now_s() < end && !app.composers.n;) loop_step(.01);
            CHECK(app.composers.n == 1 && open_with("Not certain") && !copies_waited);
            settle(); whole_disk = 1;
        }
        next_start(); CHECK(!system(wipe_all)); copies_waited = "x"; keep_restore(); settle();
        CHECK(!copies_waited); // there is none
        // The keyring is locked at the start, and it is the next letter to be written that finds it open: what waited comes back all the same, and the outbox hears of it
        letter("Waited for the key"); next_start(); shut = true; keep_restore(); settle();
        for (double end = now_s() + .2; now_s() < end;) loop_step(.01);
        CHECK(!app.composers.n && copies_waited && str_starts(copies_waited, "Your keyring is locked"));
        shut = false; ask_again = 0; // the time has come
        letter("The next one");
        for (double end = now_s() + 5; now_s() < end && copies_waited;) loop_step(.01);
        settle();
        CHECK(app.composers.n == 2 && open_with("Waited for the key") && open_with("The next one") && !copies_waited);
        next_start(); CHECK(!system(wipe_all));
    }
    next_start(); killed_for_good();
    printf("%d checks, %d failed\n", checks, failed);
    char cmd[100]; snprintf(cmd, sizeof cmd, "rm -rf '%s'", home);
    return system(cmd) || failed;
}
