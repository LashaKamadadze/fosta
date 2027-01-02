// uses: base/base.c base/json.c base/loop.c mail/model.c mail/lists.c mail/search.c mail/act.c mail/draft.c pim/outlook*.c mail/draft_json.c mail/parts.c mail/plain.c mail/rules.c mail/calmodel.c mail/people.c mail/persons.c mail/demo.c mail/demoart.c mail/demoletters.c mail/demopages.c mail/jmap_map.c pim/ics.c pim/ics_line.c pim/ics_rule.c pim/zone.c pim/sieve.c pim/vcard.c pim/mime.c pim/mime_code.c pim/mime_head.c pim/mime_write.c pim/charset.c crypto/base64.c crypto/hash.c html/*.c font/*.c draw/*.c sys/box.c sys/box_lock.c net/url.c pim/box_text.c sys/box_image.c
// The model without an engine: lists, search, actions with undo and redo, drafts,
// people, calendar. An engine made of stubs notes what it was told.
#include "pim/civil.h"
#include "draw/image.h"
#include "html/serve.h"
#include "mail/jmap.h"
#include "mail/jmap_map.h"
#include "mail/draft_json.h"
#include "mail/model.h"
#include "pim/pim.h"
#include "some_events.h"
#include "steady.h"
#include "whole_card.h"
#include <pthread.h>
#include <dlfcn.h>
#include <stdatomic.h>
#include <errno.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static int checks, bad;
#define CHECK(x) do { checks++; if (!(x)) { bad++; printf("%s:%d: %s\n", __FILE__, __LINE__, #x); } } while (0)
#define SAME(a, b) do { const char *a_ = (a), *b_ = (b); checks++; if (!str_eq(a_, b_)) { bad++; printf("%s:%d: \"%s\", not \"%s\"\n", __FILE__, __LINE__, a_ ? a_ : "(null)", b_); } } while (0)

// ── The engine of stubs ─────────────────────────────────────────
static Vec(Op *) ops;
static Vec(char *) kept_keys;
static Vec(char *) kept_json;
static int searched;
static bool online;
static void ops_clear(void) { for (int i = 0; i < ops.n; i++) op_free(ops.v[i]); ops.n = 0; }
static Op *op_last(OpType t) { for (int i = ops.n; i-- > 0;) if (ops.v[i]->type == t) return ops.v[i]; return NULL; }
void engine_start(void) {}
void engine_stop(void) {}
void engine_push(Op *o) { vec_push(&ops, o); }
static int in_one; // so many orders came in one record
void engine_push_all(Op *const *o, int n) { in_one = n; for (int i = 0; i < n; i++) engine_push(o[i]); }
void engine_sync(void) {}
static bool idle; // see the letters in several parts
int engine_account_pending(int a) { int n = 0; for (int i = 0; i < ops.n; i++) n += ops.v[i]->account == a && ops.v[i]->type != OP_SEND && ops.v[i]->type != OP_DRAFT; return n; }
int engine_pending(void) { return ops.n ? ops.n : !idle; } // enough for the model to believe that something is on its way
static bool shut;
bool engine_locked(void) { return shut; }
static bool lost_key;
bool engine_key_lost(void) { return shut && lost_key; }
bool engine_key_full(void) { return false; }
bool engine_key_file(void) { return false; }
void engine_start_afresh(void) {}
bool engine_online(void) { return online; }
void engine_probe(const char *a, const char *b, const char *c, const char *d, bool t, SetupState *st) { (void)a; (void)b; (void)c; (void)d; (void)t; st->done = true; }
int engine_add_account(const char *e, const char *b, const char *c, const char *d, const char *s, bool t) { (void)b; (void)c; (void)d; (void)s; (void)t; return model_account(m.accounts.n + 1, e)->id; }
char *engine_load_blob(const char *k);
static const char *looked_for; // in the outbox on the disk, when the engine is told
static bool still_there;
void engine_remove_account(int id) { (void)id; char *d = looked_for ? engine_load_blob("outbox") : NULL; if (d) still_there = strstr(d, looked_for); free(d); }
void engine_save_account(const Account *a) { (void)a; }
static Vec(int) wanted; // letters whose text was asked for
void engine_want_body(const Email *e) { vec_push(&wanted, e->id); }
static int blob_from; // the account that was asked last
static const char *blob_text = "x";
bool engine_blob_begin(int account, const char *blob, const void **p, size_t *n) { (void)account, (void)blob, (void)p, (void)n; return false; }
void engine_blob(int a, const char *b, const char *c, const char *d, const char *e, BlobFn fn, void *u) { blob_from = a; (void)b; (void)c; (void)d; (void)e; fn(blob_text, strlen(blob_text), NULL, u); }
void engine_blob_shown(int a, const char *b, const char *c, const char *d, const char *e, BlobFn fn, void *u) { engine_blob(a, b, c, d, e, fn, u); }
void engine_source(int a, const char *b, BlobFn fn, void *u) { (void)a; (void)b; fn("Subject: x\r\n\r\nx", 15, NULL, u); }
static int stopped_in; // the account whose upload was stopped last
void engine_upload_stop(int a, void *u) { stopped_in = a; (void)u; }
static bool withdrawing;
static char sealed_mark[40];
static int sealed_alone;
void engine_sealed(const char *k) { sealed_alone++; snprintf(sealed_mark, sizeof sealed_mark, "%s", k); }
static int finished_gone_, finished_last;
static struct { int box; bool star, gone; } still; // what an earlier run has left to be done with a letter that is on its way into Sent
bool engine_waiting(Email *e) {
    if (still.box) { e->boxes.n = 0; vec_push(&e->boxes, still.box); }
    if (still.star) e->flags |= F_STAR;
    return !still.gone;
}
static bool no_threads;
int pthread_create(pthread_t *t, const pthread_attr_t *attr, void *(*fn)(void *), void *arg) {
    static int (*real)(pthread_t *, const pthread_attr_t *, void *(*)(void *), void *);
    if (!real) real = (typeof(real))dlsym(RTLD_NEXT, "pthread_create");
    return no_threads ? EAGAIN : real(t, attr, fn, arg);
}
static atomic_int to_disk;
static atomic_bool no_room_now, disk_hangs;
bool mail_to_disk(void) { while (disk_hangs) usleep(1000); to_disk++; return !no_room_now; } // on a thread
static void disk_through(void) { for (int i = 0; i < 40; i++) loop_step(.005); } // what goes only when the disk has the outbox goes now
static struct { int temp; const char *name; } goes_by[4]; // the Message-IDs of what waits
bool engine_goes_by(int a, int temp, const char *name) { (void)a; for (int i = 0; i < COUNT(goes_by); i++) if (temp && goes_by[i].temp == temp && name && str_eq(goes_by[i].name, name)) return true; return false; }
static char back_gone_[80];
static int sealed_rev; // the copies from the sending of this version are on the disk
static bool all_sealed;
bool engine_back_has(const char *letter, int rev, int file) { (void)letter; (void)file; return all_sealed || (rev && rev == sealed_rev); }
static int back_lists; // how often an earlier copy might go
void engine_file_blob(int a, const char *jid, const Draft *d, int file, BlobFn fn, void *u) { engine_blob(a, jid, d->files.v[file].blob, NULL, NULL, fn, u); }
static UNUSED char letter_kept_[17]; static UNUSED int rev_kept_;
void engine_letter_kept(const char *letter, int rev) { snprintf(letter_kept_, sizeof letter_kept_, "%s", letter); rev_kept_ = rev; }
void engine_letter_open(const char *letter) { if (str_eq(letter, letter_kept_) && rev_kept_ == 0x7fffffff) rev_kept_ = 0; }
void engine_back_name(const char *letter, const char *blob, char out[80]) { snprintf(out, 80, "back/%.16s/0/x%s", letter, blob); }
bool engine_back_comes(const char *kept) { (void)kept; return false; }
bool engine_back_there(const char *kept) { char letter[17]; int rev, file; if (strstr(kept, "/0/s")) return all_sealed; return sscanf(kept, "#kept/back/%16[^/]/%d/%d", letter, &rev, &file) == 3 && engine_back_has(letter, rev, file); }
void engine_back_list(const Draft *d, bool sent) { (void)d; back_lists += sent; }
bool engine_back_put(const char *blob, const void *p, size_t n) { (void)blob; (void)p; return n > 0; }
void engine_back_gone(const char *letter, int rev, int files) { snprintf(back_gone_, sizeof back_gone_, "%s %d %d", letter, rev, files); }
void engine_finished_gone(int account, int temp) { (void)account; finished_gone_++; finished_last = temp; }
bool engine_was_sealed(const char *k) { return str_eq(sealed_mark, k); }
bool engine_withdrawing(int t) { (void)t; return withdrawing; }
static u64 their_photo; // the picture that came as a file of somebody else
bool engine_photo(const void *im, Buf *o) { if (((const Image *)im)->id != their_photo) return false; buf_add(o, "GIF89a, not ours", 16); return true; }
static bool says_where; // the file says where it was taken: what is left then is another one
PhotoIs photo_bare(const void *p, size_t n, Buf *o) { (void)p, (void)n; if (!says_where) return PHOTO_NONE; if (o) buf_str(o, "GIF89a, without the place"); return PHOTO_PLACE; }
static bool on_the_way;
static char store_now[17], store_before[17]; // the marks of the server behind the address, and of the one that was there before
const char *engine_store(int a) { (void)a; return store_now; }
bool engine_store_was(int a, const char *mark) { (void)a; return *mark ? str_eq(mark, store_before) : *store_before; }
bool engine_on_the_way(int a, int t) { (void)a; (void)t; return on_the_way; }
static TakenBack taken_back = TAKEN;
TakenBack engine_take_back(int a, int t) { (void)a; (void)t; return taken_back; }
static char *(*object_there)(const char *kind, const char *jid); // test_cards.c has a server
char *engine_by_uid(int a, const char *u, bool by_now) { (void)a; (void)by_now; return object_there ? object_there("uid", u) : NULL; }
bool all_shown;
bool engine_all_shown(int a) { (void)a; return all_shown; }
char *engine_named(int a, const char *ref) { (void)a; return object_there ? object_there("name", ref) : NULL; }
char *engine_object(int a, const char *k, const char *j) { (void)a; return object_there && *j != '#' ? object_there(k, j) : NULL; }
static bool goes_already; // a letter has set out for the other account: it cannot be called off any more
char *engine_moved_from(int a, const char *k, const char *j, int to) { (void)a; (void)k; (void)j; (void)to; return NULL; }
char *engine_object_goes(int a, const char *k, const char *j) { (void)a; return object_there ? object_there(k, j) : NULL; } // this one knows names of ours as well
char *engine_move_back(int a, const char *k, const char *j, int to) {
    for (int i = 0; str_eq(k, "Email") && !goes_already && i < ops.n; i++) {
        Op *o = ops.v[i];
        if (o->type != OP_BRING || o->copy || o->account != a || o->from != to || *j != '#' || atoi(j + 1) != o->temp) continue;
        char *was = xstrdup(o->from_jid);
        op_free(o);
        vec_del(&ops, i);
        return was;
    }
    return NULL;
}
bool engine_comes(int a, const char *j) { for (int i = 0; i < ops.n; i++) if (ops.v[i]->type == OP_BRING && ops.v[i]->account == a && *j == '#' && atoi(j + 1) == ops.v[i]->temp) return true; return false; }
static int told_all; // how often it was said that a window has said everything
static u64 telling, stays[4]; // which refusal the model hears of; and those that no window has said
static int n_stays;
void engine_told(int account, const u64 *but, int n) { (void)account; told_all++; n_stays = n; for (int i = 0; i < n && i < COUNT(stays); i++) stays[i] = but[i]; }
u64 engine_telling(void) { return telling; }
int engine_bringing(int *to, int *all, bool *slow) { *to = *all = 0, *slow = false; return 0; }
static int ups_; // how often one began
void engine_upload(int a, const void *p, size_t n, const char *t, void (*fn)(const char *, const char *, float, void *), void *u) { ups_++; (void)a; (void)p; (void)t; char id[32]; snprintf(id, sizeof id, "blob-%zu", n); fn(id, NULL, 1, u); }
static int older_asked;
void engine_older(int a, const char *b) { (void)a; (void)b; older_asked++; }
void engine_unsure(int a, const char *j) { (void)a; (void)j; }
void engine_watch(int a) { (void)a; }
static int searches; static char last_query[200];
void engine_search(int a, const char *q, int t) { (void)a; snprintf(last_query, sizeof last_query, "%s", q); searched = t; searches++; }
static ImportFn import_later; // hold: the server takes its time
static void *import_user;
static bool import_hold;
static Vec(void *) up;    // letters that go up, while import_hold
static int up_queue;      // those from here on have not set out yet
static ImportAs import_as; static Buf import_bytes; // of the last one
void engine_import(int a, const void *p, size_t n, const char *b, const ImportAs *as, ImportFn fn, void *u) { (void)a; (void)b; import_as = *as, import_as.mid = NULL; buf_free(&import_bytes); buf_add(&import_bytes, p, n); if (import_hold) { import_later = fn, import_user = u; vec_push(&up, u); } else fn("Mimported", NULL, u); }
void engine_imports_stop(bool (*unwanted)(void *)) { for (int i = up.n; i-- > up_queue;) if (unwanted(up.v[i])) vec_del(&up, i); }
void engine_remote(const char *b, BlobFn fn, void *u) { (void)b; fn(NULL, 0, "no", u); }
static int peers_forgotten; // everybody whose key came with a letter
void pgp_autocrypt_forget(const char *email) { peers_forgotten += !email; }
void engine_post(const char *a, const char *b, void (*fn)(bool, const char *, void *), void *u) { (void)a; (void)b; fn(true, NULL, u); }
void engine_save_blob(const char *k, const char *j) {
    if (shut) return;
    for (int i = 0; i < kept_keys.n; i++) if (str_eq(kept_keys.v[i], k)) { set_str(&kept_json.v[i], j); return; }
    vec_push(&kept_keys, xstrdup(k)); vec_push(&kept_json, xstrdup(j));
}
static int as_one; // orders that were written down together with the outbox
void engine_push_with(Op *o, const char *k, const char *j) {
    char temp[40];
    int rev = -2;
    snprintf(temp, sizeof temp, "\"temp\":%d,", o->temp);
    if (str_starts(k, "op-sealed/")) { CHECK(o->type == OP_WITHDRAW && str_eq(k + 10, o->name)); snprintf(sealed_mark, sizeof sealed_mark, "%s", o->name); engine_push(o); return; }
    if (str_starts(k, "op-posted/")) { // which letter it is, for whoever finds an old copy of it
        CHECK(sscanf(j, "%*d %d", &rev) == 1 && (o->type == OP_UNSEND ? rev == -1 || rev == -2 : o->type == OP_SEND && rev == o->draft->rev && str_eq(k + 10, o->draft->letter)));
        engine_push(o);
        engine_save_blob(k, j);
        return;
    }
    if (str_starts(k, "op-saved/")) { // which version lies among the drafts
        CHECK(sscanf(j, "%*d %d", &rev) == 1 && o->type == OP_DRAFT && rev == o->draft->rev && str_eq(k + 9, o->draft->letter));
        engine_push(o);
        engine_save_blob(k, j);
        return;
    }
    CHECK(str_eq(k, "outbox") && strstr(j, temp) && !strstr(j, "\"error\"") && !strstr(j, "\"doubt\"")); // it says that the letter is on its way, under this number
    as_one++;
    engine_push(o);
    engine_save_blob(k, j);
}
static int said_reads; // so often a list of answers to single days was asked for
char *engine_load_blob(const char *k) { if (shut) return NULL; said_reads += str_starts(k, "op-said/"); for (int i = 0; i < kept_keys.n; i++) if (str_eq(kept_keys.v[i], k)) return xstrdup(kept_json.v[i]); return NULL; }

bool host_ascii(const char *host, char out[256]) { snprintf(out, 256, "%.255s", host); return true; } // crypto/x509.c has it

// Another language: every text comes back with a mark, so that what goes past tr() is seen
#define MARK "ქ "
static bool foreign;
const char *tr(const char *s) {
    static Vec(char *) made;
    if (!foreign) return s;
    size_t n = strlen(MARK);
    for (int i = 0; i < made.n; i++) if (str_eq(made.v[i] + n, s)) return made.v[i];
    Buf b = {0};
    buf_fmt(&b, MARK "%s", s);
    vec_push(&made, b.p);
    return b.p;
}

static double cpu(void) { struct timespec t; clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &t); return (double)t.tv_sec + (double)t.tv_nsec * 1e-9; } // not the time others take
static void spin(double seconds) { live(seconds); }

// ── The whole state as text, to compare ─────────────────────────
static void state(Buf *b) {
    for (int i = 0; i < box_count(); i++) { Mailbox *x = box_at(i); buf_fmt(b, "box %d %s %d/%d in %d sort %d role %d\n", x->id, x->name, x->unread, x->total, x->parent, x->sort, x->role); }
    for (int i = 0; i < label_count(); i++) buf_fmt(b, "label %d %s %s %x\n", label_at(i)->id, label_at(i)->name, label_at(i)->keyword, label_at(i)->color);
    for (int i = 1; i < m.n_em; i++) {
        const Email *e = email_get(i);
        if (!e) continue;
        buf_fmt(b, "%d t%d f%x z%lld b", i, e->thread, e->flags, (long long)e->snooze_until);
        for (int k = 0; k < e->boxes.n; k++) buf_fmt(b, " %d", e->boxes.v[k]);
        buf_str(b, " l");
        for (int k = 0; k < e->labels.n; k++) buf_fmt(b, " %d", e->labels.v[k]);
        buf_ch(b, '\n');
    }
    for (int box = SMART_ALL_MAIL; box < 60; box++) {
        if (box >= 0 && !box_get(box)) continue;
        for (int k = 0; k < 10; k++) {
            Query q = {.box = box, .threads = k % 2 == 0, .sort = (Sort)(k / 2), .ascending = k == 4 || k == 2};
            List l = mail_list(&q);
            buf_fmt(b, "list %d %d:", box, k);
            for (int i = 0; i < l.n; i++) {
                buf_fmt(b, " %d", l.v[i]);
                i64 date;
                bool pinned;
                Thread *t = q.threads ? thread_get(l.v[i]) : NULL;
                CHECK(mail_list_row(i, &date, &pinned) && pinned == !!((t ? t->flags : email_get(l.v[i])->flags) & F_PINNED));
                CHECK(date == (t ? t->date : (i64)m.hot[l.v[i]].date));
                if (!q.threads) continue;
                buf_fmt(b, "(%x %lld", t->flags, (long long)t->date);
                for (int e = 0; e < t->emails.n; e++) buf_fmt(b, " %d", t->emails.v[e]);
                buf_ch(b, ')');
            }
            i64 none;
            bool no;
            CHECK(!mail_list_row(l.n, &none, &no) && !mail_list_row(-1, &none, &no));
            buf_ch(b, '\n');
        }
        buf_fmt(b, "unread %d\n", box < 0 ? smart_unread(box) : 0);
    }
    mail_list(&(Query){.box = SMART_ALL_INBOXES, .threads = true}); // conversations stay in view
    for (int i = 0; i < blocked_count(); i++) buf_fmt(b, "blocked %s\n", blocked_at(i));
    for (int i = 0; i < rule_count(); i++) buf_fmt(b, "rule %d %s %d %d %d\n", rule_at(i)->id, rule_at(i)->name, rule_at(i)->on, rule_at(i)->ifs.n, rule_at(i)->thens.n);
    for (int i = 0; i < template_count(); i++) buf_fmt(b, "template %d %s %s %s\n", template_at(i)->id, template_at(i)->name, template_at(i)->html, template_at(i)->shortcut);
    for (int i = 0; i < saved_count(); i++) { const char *q; int s; const char *n = saved_at(i, &q, &s); buf_fmt(b, "saved %d %s %s\n", s, n, q); }
    for (int i = 0; i < cal_count(); i++) buf_fmt(b, "calendar %d %s %x %d\n", cal_at(i)->id, cal_at(i)->name, cal_at(i)->color, cal_at(i)->visible);
    static Occurrence o[2000];
    int n = cal_range(clock_now() / 86400 * 86400 - 40 * 86400, clock_now() / 86400 * 86400 + 60 * 86400, o, COUNT(o));
    for (int i = 0; i < n; i++) buf_fmt(b, "event %d %lld %lld %s %s\n", o[i].event, (long long)o[i].start, (long long)o[i].end, event_get(o[i].event)->title, event_get(o[i].event)->rrule ? event_get(o[i].event)->rrule : "");
    for (int i = 0; i < contact_count(); i++) { Contact *c = contact_at(i); buf_fmt(b, "contact %d %s %s %d %d %p\n", c->id, c->name, c->notes, c->favorite, c->members.n, c->photo ? "photo" : NULL); }
}
static void differ(const char *what, int line, const Buf *a, const Buf *b) {
    checks++;
    if (a->n == b->n && !memcmp(a->p, b->p, a->n)) return;
    bad++;
    const char *x = a->p, *y = b->p;
    while (*x) {
        size_t n = strcspn(x, "\n"), k = strcspn(y, "\n");
        if (n != k || memcmp(x, y, n)) { printf("line %d, %s:\n  was %.*s\n  is  %.*s\n", line, what, (int)MIN(n, 300), x, (int)MIN(k, 300), y); return; }
        x += n + 1; y += k + 1;
    }
}
// Does it, takes it back, does it again, takes it back: the same state each time
static void around(const char *name, int line, void (*fn)(void)) {
    Buf was = {0}, after = {0}, now = {0};
    char what[128], again[128];
    state(&was);
    const char *old = act_last();
    char last[128];
    snprintf(last, sizeof last, "%s", old ? old : "");
    fn();
    state(&after);
    if (name) SAME(act_last(), name);
    checks++;
    if (was.n == after.n && !memcmp(was.p, after.p, was.n)) { bad++; printf("line %d: \"%s\" changed nothing\n", line, name); }
    for (int round = 0; round < 2; round++) {
        CHECK(act_undo(what, sizeof what));
        if (name) SAME(what, name);
        now.n = 0; state(&now);
        differ("undo", line, &was, &now);
        SAME(act_last() ? act_last() : "", last);
        CHECK(act_redo(again, sizeof again));
        SAME(again, what);
        now.n = 0; state(&now);
        differ("redo", line, &after, &now);
    }
    CHECK(act_undo(what, sizeof what));
    now.n = 0; state(&now);
    differ("last undo", line, &was, &now);
    buf_free(&was); buf_free(&after); buf_free(&now);
}
#define AROUND(name, fn) around(name, __LINE__, fn)

// Counts, threads and every list, worked out the slow way
static int list_cmp_date(const void *a, const void *b) {
    const i64 *x = a, *y = b;
    if (x[0] != y[0]) return x[0] > y[0] ? -1 : 1;
    if (x[1] != y[1]) return x[1] > y[1] ? -1 : 1;
    return x[2] > y[2] ? -1 : 1;
}
static void verify(int line) {
    for (int b = 1; b < m.n_box; b++) {
        if (!m.box[b]) continue;
        int total = 0, unread = 0;
        for (int i = 1; i < m.n_em; i++) if (email_live(i) && email_in(m.em[i], b)) { total++; unread += !(m.em[i]->flags & (F_SEEN | F_DRAFT)); }
        checks++;
        if (total != m.box[b]->total || unread != m.box[b]->unread) { bad++; printf("line %d: %s counts %d/%d, not %d/%d\n", line, m.box[b]->name, m.box[b]->unread, m.box[b]->total, unread, total); }
        // By date, conversations: pinned, then newest letter in this mailbox
        i64 (*v)[3] = xcalloc((size_t)m.n_th, sizeof *v);
        int n = 0;
        for (int t = 1; t < m.n_th; t++) {
            i64 newest = -1;
            bool pinned = false;
            for (int k = 0; k < m.th[t].n; k++) {
                const Email *e = m.em[thread_ids(&m.th[t])[k]];
                i64 d = e->snooze_until > e->date && e->snooze_until <= clock_now() ? e->snooze_until : e->date;
                if (email_in(e, b)) newest = MAX(newest, d);
                pinned |= (e->flags & F_PINNED) != 0;
            }
            if (newest >= 0) { v[n][0] = pinned; v[n][1] = newest; v[n++][2] = t; }
        }
        qsort(v, (size_t)n, sizeof *v, list_cmp_date);
        Query q = {.box = b, .threads = true};
        List l = mail_list(&q);
        bool same = l.n == n;
        for (int i = 0; same && i < n; i++) same = l.v[i] == v[i][2];
        checks++;
        if (!same) { bad++; printf("line %d: the list of %s is wrong (%d, not %d)\n", line, m.box[b]->name, l.n, n); }
        free(v);
    }
    int unread = 0, kept_up = smart_unread(SMART_ALL_INBOXES), kept_all = smart_unread(SMART_UNREAD);
    smart_forget();
    unread = smart_unread(SMART_ALL_INBOXES);
    checks++;
    if (unread != kept_up || smart_unread(SMART_UNREAD) != kept_all) { bad++; printf("line %d: %d unread, not %d\n", line, kept_up, unread); }
    for (int t = 1; t < m.n_th; t++)
        for (int k = 0; k < m.th[t].n; k++) {
            const Email *e = m.em[thread_ids(&m.th[t])[k]];
            CHECK(e && e->thread == t && email_live(e->id));
            if (k) CHECK(m.em[thread_ids(&m.th[t])[k - 1]]->date <= e->date);
        }
}

// ── The demo ────────────────────────────────────────────────────
static int find(const char *subject) {
    for (int i = 1; i < m.n_em; i++) if (email_live(i) && str_eq(m.em[i]->subject, subject)) return i;
    printf("no letter \"%s\"\n", subject);
    bad++;
    return 0;
}
static int box_by(int account, const char *name) { for (int i = 0; i < box_count(); i++) if (box_at(i)->account == account && str_eq(box_at(i)->name, name)) return box_at(i)->id; return 0; }
static int label_by(const char *name) { for (int i = 0; i < label_count(); i++) if (str_eq(label_at(i)->name, name)) return label_at(i)->id; return 0; }
static Ints whole;
static void conversation(const char *subject) {
    const TNode *t = &m.th[m.em[find(subject)]->thread];
    for (int i = 0; i < t->n; i++) vec_push(&whole, thread_ids(t)[i]);
}
static void three(void) { whole.n = 0; conversation("The ხ problem"); conversation("Bookshelf"); conversation("Your card has been suspended"); }
static void d_read(void) { three(); act_flag(whole.v, whole.n, F_SEEN, true); }
static void d_unread(void) { three(); act_flag(whole.v, whole.n, F_SEEN, false); }
static void d_star(void) { three(); act_flag(whole.v, whole.n, F_STAR, true); }
static void d_unstar(void) { three(); act_flag(whole.v, whole.n, F_STAR, false); }
static void d_pin(void) { whole.n = 0; conversation("The winter kiln is open"); act_flag(whole.v, whole.n, F_PINNED, true); }
static void d_archive(void) { three(); act_archive(whole.v, whole.n); }
static void d_archive_one(void) { whole.n = 0; conversation("The winter kiln is open"); act_archive(whole.v, whole.n); }
static void d_trash(void) { three(); act_trash(whole.v, whole.n); }
static void d_junk(void) { three(); act_junk(whole.v, whole.n, true); }
static void d_unjunk(void) { whole.n = 0; conversation("CONGRATULATIONS you have been selected!!!"); act_junk(whole.v, whole.n, false); }
static void d_forever(void) { whole.n = 0; conversation("Lunch?"); act_trash(whole.v, whole.n); }
static void d_empty(void) { box_empty(box_role(1, ROLE_JUNK)->id); }
static void d_move(void) { three(); act_move(whole.v, whole.n, box_by(1, "House")); }
static void d_copy(void) { three(); act_copy(whole.v, whole.n, box_by(1, "House")); }
static void d_label(void) { three(); act_label(whole.v, whole.n, label_by("Money"), true); }
static void d_unlabel(void) { whole.n = 0; conversation("კვირის სადილი"); act_label(whole.v, whole.n, label_by("Family"), false); }
static void d_snooze(void) { three(); act_snooze(whole.v, whole.n, clock_now() + 7200); }
static void d_wake(void) { whole.n = 0; conversation("Two spare tickets"); act_snooze(whole.v, whole.n, 0); }
static void d_mute(void) { three(); act_mute(whole.v, whole.n, true); }
static void d_block(void) { act_block("letter@tiksha.example", true); }
static void d_unblock(void) { act_block("deals@supersavers.example", false); }
static void d_label_new(void) { label_create("Ideas", 0xFF23806B); }
static void d_label_edit(void) { label_update(label_by("Money"), "Coins", 0xFF000000); }
static void d_label_del(void) { label_delete(label_by("Family")); }
static void d_box_new(void) { box_create(1, "Kiln", box_by(1, "Projects")); }
static void d_box_name(void) { box_rename(box_by(1, "House"), "Home"); }
static void d_box_move(void) { box_move(box_by(1, "House"), box_by(1, "Projects"), 1); }
static void d_box_place(void) { box_place(box_by(1, "House"), 0, box_by(1, "Projects")); }
static void d_box_del(void) { box_delete(box_by(1, "House")); }
static void d_box_del2(void) { box_delete(box_by(1, "Projects")); }
static void d_box_read(void) { box_mark_read(SMART_ALL_INBOXES); }
static void d_rule(void) { rule_save(&(Rule){.account = 1, .name = "New", .on = true}); }
static void d_rule_edit(void) { Rule r = *rule_at(0); r.name = "Other"; r.on = false; rule_save(&r); }
static void d_rule_del(void) { rule_delete(rule_at(1)->id); }
static void d_rule_down(void) { rule_move(rule_at(0)->id, 2); }
static void d_rule_up(void) { rule_move(rule_at(3)->id, 0); }
static void d_rule_run(void) { Rule r = *rule_at(0); RuleIf f = {RF_FROM, RO_CONTAINS, "nino", NULL}; r.ifs.v = &f; r.ifs.n = 1; r.id = rule_at(0)->id; CHECK(rule_run(r.id) >= 0); act_flag((int[]){find("Bookshelf")}, 1, F_IMPORTANT, true); }
static void d_template(void) { template_save(0, "Hello", "Hi", "<p>Hi</p>", "hi"); }
static void d_template_del(void) { template_delete(template_at(1)->id); }
static void d_save(void) { search_save("Lisbon", "lisbon"); }
static void d_unsave(void) { int s; saved_at(0, NULL, &s); search_unsave(s); }
static int event_by(const char *title) { for (int i = 1; i < 400; i++) if (event_get(i) && str_eq(event_get(i)->title, title)) return i; return 0; }
static i64 nth(const char *title, int n) { // the nth occurrence from today on
    static Occurrence o[2000];
    int id = event_by(title), k = cal_range(clock_now() / 86400 * 86400 - 40 * 86400, clock_now() / 86400 * 86400 + 60 * 86400, o, COUNT(o));
    for (int i = 0; i < k; i++) if (o[i].event == id && o[i].start > clock_now() && !n--) return o[i].start;
    return 0;
}
static void edit(const char *title, int scope, i64 occurrence, i64 shift) {
    CalEvent *e = event_copy(event_get(event_by(title)));
    if (scope) { e->end = occurrence + (e->end - e->start); e->start = occurrence; }
    e->start += shift; e->end += shift;
    set_str(&e->place, "Elsewhere");
    int id = event_save(e, scope, occurrence);
    CHECK(id > 0 && event_get(id) && event_get(id)->start == e->start);
    event_free(e);
}
static void d_event_new(void) { event_save(&(CalEvent){.title = "Tea", .start = clock_now() + 3600, .end = clock_now() + 7200, .busy = true}, 0, 0); }
static void d_event_all(void) { edit("Monday plan", 0, 0, 3600); }
static void d_event_one(void) { edit("Bouldering with Nino", 1, nth("Bouldering with Nino", 1), 5400); }
static void d_event_later(void) { edit("Bouldering with Nino", 2, nth("Bouldering with Nino", 2), 1800); }
static void d_event_del_one(void) { event_delete(event_by("Bread day"), 1, nth("Bread day", 1)); }
static void d_event_del_later(void) { event_delete(event_by("Bread day"), 2, nth("Bread day", 1)); }
static void d_event_del_all(void) { event_delete(event_by("Monday plan"), 0, nth("Monday plan", 1)); }
static void d_cal_new(void) { cal_save(&(Calendar){.account = 1, .name = "Garden", .color = 0xFF5E7A32, .visible = true}); }
static void d_cal_del(void) { cal_delete(cal_at(1)->id, true); }
static void d_contact_new(void) { Field f = {"home", "eka@post.example"}; Contact c = {.name = "Eka", .account = 1, .notes = ""}; c.emails.v = &f; c.emails.n = 1; contact_save(&c); }
static void d_contact_edit(void) { Contact c = *contact_by_email("nino.beridze@post.example"); c.notes = "Tea, no sugar"; c.favorite = false; contact_save(&c); }
static void d_contact_del(void) { contact_delete(contact_by_email("nino.beridze@post.example")->id); }
static void d_group(void) { act_group_begin(); d_archive(); d_label_new(); d_contact_del(); act_group_end("Did three things"); }

static void actions(void) {
    Query q = {.box = SMART_ALL_INBOXES, .threads = true};
    mail_list(&q); // conversations are in view
    verify(__LINE__);
    AROUND("Marked 3 conversations as read", d_read);
    AROUND("Marked 3 conversations as unread", d_unread);
    AROUND("Starred 3 conversations", d_star);
    AROUND("Removed the star from 3 conversations", d_unstar);
    AROUND("Pinned 1 conversation", d_pin);
    AROUND("Archived 3 conversations", d_archive);
    AROUND("Archived 1 conversation", d_archive_one);
    AROUND("Deleted 3 conversations", d_trash);
    AROUND("Moved 3 conversations to spam", d_junk);
    AROUND("Marked 1 conversation as not spam", d_unjunk);
    AROUND("Deleted 1 conversation for good", d_forever);
    AROUND("Deleted 3 conversations for good", d_empty);
    AROUND("Moved 3 conversations to House", d_move);
    AROUND("Copied 3 conversations to House", d_copy);
    AROUND("Added the label Money to 3 conversations", d_label);
    AROUND("Removed the label Family from 1 conversation", d_unlabel);
    AROUND("Snoozed 3 conversations", d_snooze);
    AROUND("Brought back 1 conversation", d_wake);
    AROUND("Muted 3 conversations", d_mute);
    AROUND("Blocked letter@tiksha.example", d_block);
    AROUND("Unblocked deals@supersavers.example", d_unblock);
    AROUND("Created the label Ideas", d_label_new);
    AROUND("Changed the label Coins", d_label_edit);
    AROUND("Deleted the label Family", d_label_del);
    AROUND("Created the mailbox Kiln", d_box_new);
    AROUND("Renamed the mailbox to Home", d_box_name);
    AROUND("Moved the mailbox House", d_box_move);
    AROUND("Moved the mailbox House", d_box_place);
    AROUND("Deleted the mailbox House", d_box_del);
    AROUND("Deleted the mailbox Projects", d_box_del2);
    AROUND(NULL, d_box_read);
    AROUND("Added the rule New", d_rule);
    AROUND("Changed the rule Other", d_rule_edit);
    AROUND(NULL, d_rule_del);
    AROUND(NULL, d_rule_down);
    AROUND(NULL, d_rule_up);
    AROUND(NULL, d_rule_run);
    AROUND("Added the template Hello", d_template);
    AROUND(NULL, d_template_del);
    AROUND("Saved the search Lisbon", d_save);
    AROUND(NULL, d_unsave);
    AROUND("Added Tea to the calendar", d_event_new);
    AROUND("Changed Monday plan", d_event_all);
    AROUND("Changed Bouldering with Nino", d_event_one);
    AROUND("Changed Bouldering with Nino", d_event_later);
    AROUND("Deleted Bread day", d_event_del_one);
    AROUND("Deleted Bread day", d_event_del_later);
    AROUND("Deleted Monday plan", d_event_del_all);
    AROUND("Created the calendar Garden", d_cal_new);
    AROUND("Deleted the calendar Kvali Studio", d_cal_del);
    AROUND("Added Eka to your contacts", d_contact_new);
    AROUND("Changed Nino Beridze", d_contact_edit);
    AROUND("Deleted Nino Beridze", d_contact_del);
    AROUND("Did three things", d_group);
    verify(__LINE__);

    // A long random walk, then all the way back
    Buf was = {0}, now = {0};
    state(&was);
    static void (*const WALK[])(void) = {d_read, d_star, d_archive, d_unread, d_label, d_move, d_trash, d_unjunk, d_mute, d_snooze, d_label_new, d_copy, d_box_new, d_unstar, d_junk, d_pin,
                                         d_event_one, d_contact_edit, d_rule_down, d_event_later, d_label_edit, d_unlabel, d_event_del_one, d_archive_one, d_block};
    u32 s = 99;
    int steps = 0;
    for (int i = 0; i < 60; i++) {
        s = s * 1103515245u + 12345u;
        const char *before = act_last();
        WALK[(s >> 16) % COUNT(WALK)]();
        steps += act_last() != before;
        if (i % 20 == 19) verify(__LINE__);
    }
    while (act_last()) { CHECK(act_undo(NULL, 0)); }
    state(&now);
    CHECK(steps > 20);
    differ("the way back", __LINE__, &was, &now);
    while (act_redo(NULL, 0)) {}
    while (act_undo(NULL, 0)) {}
    now.n = 0;
    state(&now);
    differ("there and back", __LINE__, &was, &now);
    buf_free(&was); buf_free(&now);
    verify(__LINE__);

    // Reading by opening leaves the history alone
    d_archive();
    act_seen(&(int){find("The winter kiln is open")}, 1);
    CHECK(m.em[find("The winter kiln is open")]->flags & F_SEEN);
    SAME(act_last(), "Archived 3 conversations");
    act_undo(NULL, 0);
    CHECK(m.em[find("The winter kiln is open")]->flags & F_SEEN);
    // Sent letters and drafts stay where they are when a conversation is archived
    d_archive();
    for (int i = 0; i < whole.n; i++) CHECK(!(m.hot[whole.v[i]].bits & H_MINE) || email_in_role(m.em[whole.v[i]], ROLE_SENT));
    act_undo(NULL, 0);
    // Single letters are called so
    q.threads = false;
    mail_list(&q);
    act_flag(&(int){find("Bookshelf")}, 1, F_STAR, true);
    SAME(act_last(), "Starred 1 letter");
    act_undo(NULL, 0);
}

// In another language nothing of what was done, and no error, is left in English
// An export is written by a thread, and heard of in the loop
static struct { bool over, ok; char err[256]; } export_said;
static void export_heard(void *user, bool ok, const char *err) { (void)user; export_said.over = true, export_said.ok = ok; snprintf(export_said.err, sizeof export_said.err, "%s", err); }
static bool export_waits(char err[256]) { for (double end = now_s() + STEADY; !export_said.over && now_s() < end;) loop_step(.005); snprintf(err, 256, "%s", export_said.err); return export_said.over && export_said.ok; }
static void book_heard(bool ok, const char *err, void *user) { export_heard(user, ok, err); }
static bool contacts_to(const char *path, char err[256]) { export_said.over = false; CHECK(contacts_export_then(path, book_heard, NULL)); return export_waits(err); }
static bool cal_to(int calendar, const char *path, char err[256]) { export_said.over = false; cal_export(calendar, path, export_heard, NULL); return export_waits(err); }
static void words_of_others(void) {
    static void (*const ALL[])(void) = {
        d_read, d_unread, d_star, d_unstar, d_pin, d_archive, d_archive_one, d_trash, d_junk, d_unjunk, d_forever, d_empty, d_move, d_copy, d_label, d_unlabel, d_snooze, d_wake,
        d_mute, d_block, d_unblock, d_label_new, d_label_edit, d_label_del, d_box_new, d_box_name, d_box_move, d_box_del, d_box_read, d_rule, d_rule_edit, d_rule_del, d_rule_down,
        d_template, d_template_del, d_save, d_unsave, d_event_new, d_event_all, d_event_one, d_event_del_one, d_cal_new, d_cal_del, d_contact_new, d_contact_edit, d_contact_del};
    foreign = true;
    mail_list(&(Query){.box = SMART_ALL_INBOXES, .threads = true});
    for (int i = 0; i < COUNT(ALL); i++) {
        ALL[i]();
        checks++;
        if (!str_starts(act_last(), MARK)) { bad++; printf("%d in English: %s\n", i, act_last()); }
        act_undo(NULL, 0);
    }
    d_archive();
    SAME(act_last(), MARK "Archived " MARK "3 conversations");
    char what[24]; // too short: cut between two characters
    act_undo(what, 18);
    SAME(what, MARK "Archived " MARK);
    act_redo(what, 16);
    SAME(what, MARK "Archived ");
    act_undo(NULL, 0);
    d_pin();
    SAME(act_last(), MARK "Pinned " MARK "1 conversation");
    act_undo(NULL, 0);
    int one = find("Bookshelf");
    act_move(&one, 1, box_role(1, ROLE_TRASH)->id);
    CHECK(str_ends(act_last(), " to " MARK "Trash"));
    act_undo(NULL, 0);
    char err[256];
    CHECK(!contacts_import("/nowhere/x", err)); SAME(err, MARK "This file is no longer there.");
    { // where it was to go is not there, or was not there then: nothing takes its place
        char meant[] = "/tmp/fosta-meant-XXXXXX.ics";
        const int f = mkstemps(meant, 4);
        const char ics[] = "BEGIN:VCALENDAR\r\nVERSION:2.0\r\nBEGIN:VEVENT\r\nUID:meant\r\nDTSTART:20310312T100000Z\r\nDTEND:20310312T110000Z\r\nSUMMARY:Meant\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n";
        CHECK(write(f, ics, sizeof ics - 1) > 0);
        close(f);
        const int *ids;
        CHECK(!cal_import(meant, -1, err) && !cal_imported(&ids)); SAME(err, MARK "Add a calendar first. The ones you have are read-only.");
        CHECK(!cal_import(meant, 4711, err) && !cal_imported(&ids)); SAME(err, MARK "The calendar that this file was for is no longer here.");
        CHECK(cal_import(meant, 0, err) && cal_imported(&ids) == 1);
        char undone[200];
        act_undo(undone, sizeof undone);
        unlink(meant);
        char people[] = "/tmp/fosta-meant-XXXXXX.vcf";
        const int p = mkstemps(people, 4);
        const char card[] = "BEGIN:VCARD\r\nVERSION:3.0\r\nFN:Meant Elsewhere\r\nEND:VCARD\r\n";
        CHECK(write(p, card, sizeof card - 1) > 0);
        close(p);
        const int before = contact_count();
        contacts_import_into(4711);
        CHECK(!contacts_import(people, err) && contact_count() == before); SAME(err, MARK "This account is no longer here.");
        contacts_import_into(-1);
        CHECK(!contacts_import(people, err) && contact_count() == before);
        contacts_import_into(0);
        // somebody of that name and address is in another account: what is imported into this one does not go there
        const int home = contacts_account(), other = home == 1 ? 2 : 1;
        Contact there = {.account = other, .name = xstrdup("Meant Elsewhere")};
        vec_push(&there.emails, ((Field){xstrdup(""), xstrdup("meant@example.org")}));
        const int id = contact_save(&there), was = contact_count();
        contact_clear(&there);
        FILE *w = fopen(people, "w");
        fputs("BEGIN:VCARD\r\nVERSION:3.0\r\nFN:Meant Elsewhere\r\nEMAIL:meant@example.org\r\nTEL:+995599000001\r\nEND:VCARD\r\n", w);
        fclose(w);
        contacts_import_into(home);
        CHECK(contacts_import(people, err));
        contacts_import_into(0);
        CHECK(contact_get(id) && contact_get(id)->account == other && !contact_get(id)->phones.n);
        CHECK(contact_count() == was + 1);
        act_undo(undone, sizeof undone);
        contact_delete(id);
        unlink(people);
    }
    CHECK(!cal_import("/tmp", 0, err)); SAME(err, MARK "This file cannot be read.");
    char empty[] = "/tmp/fosta-empty-XXXXXX";
    int fd = mkstemp(empty);
    errno = ENOENT; // of something else, long ago
    CHECK(!mail_import(empty, box_by(1, "House"), err)); SAME(err, MARK "This file is empty.");
    CHECK(write(fd, "x", 1) == 1);
    CHECK(!mail_import(empty, box_by(1, "House"), err)); SAME(err, MARK "There is no letter in this file.");
    // A pipe under the name of a letter, with nobody at its other end, does not hold us up (292)
    char pipe_[] = "/tmp/fosta-pipe-XXXXXX";
    CHECK(mkdtemp(pipe_) != NULL);
    char in_it[80];
    snprintf(in_it, sizeof in_it, "%s/x.eml", pipe_);
    CHECK(!mkfifo(in_it, 0600));
    double began = calm_s();
    CHECK(!mail_import(in_it, box_by(1, "House"), err)); SAME(err, MARK "This file cannot be read.");
    CHECK(!contacts_import(in_it, err) && !cal_import(in_it, 0, err) && calm_s() - began < 0.5);
    unlink(in_it);
    rmdir(pipe_);
    if (geteuid()) { chmod(empty, 0); CHECK(!contacts_import(empty, err)); SAME(err, MARK "You are not allowed to read this file."); }
    close(fd);
    unlink(empty);
    CHECK(!contacts_to("/nowhere/x", err)); SAME(err, MARK "This folder is no longer there. Choose another one.");
    if (geteuid()) { CHECK(!cal_to(cal_at(0)->id, "/fosta.ics", err)); SAME(err, MARK "You are not allowed to write there. Choose another folder."); }
    if (!access("/dev/full", W_OK)) { errno = ENOSPC; file_unwritten(err); SAME(err, MARK "The disk is full. The file was not written."); }
    Suggestion v[20];
    static const char *const ASK[] = {"", "is:", "has:", "before:", "from:me", "in:a"};
    for (int k = 0; k < COUNT(ASK); k++)
        for (int i = 0, n = mail_suggest(ASK[k], (int)strlen(ASK[k]), v, COUNT(v)); i < n; i++) CHECK(v[i].kind == 1 || v[i].kind == 5 || v[i].kind == 2 || str_starts(v[i].detail, MARK));
    foreign = false;
}

static bool imports_done(void) { static int calm; calm = account_waiting(1) ? 0 : calm + 1; return calm > 30; }
static int hits(const char *q) { Query x = {.search = q}; return mail_list(&x).n; }
static bool found(const char *q, const char *subject) {
    Query x = {.search = q};
    List l = mail_list(&x);
    for (int i = 0; i < l.n; i++) if (str_eq(email_get(l.v[i])->subject, subject)) return true;
    return false;
}
static void searching(void) {
    CHECK(found("grandmother", "Re: The ხ problem"));
    CHECK(found("GRANDmoth", "Re: The ხ problem"));
    CHECK(found("ხინკალს", "კვირის სადილი"));
    CHECK(found("ხინკ", "კვირის სადილი"));
    CHECK(found("ᲮᲘᲜᲙᲐᲚ", "კვირის სადილი")); // Georgian capitals
    CHECK(found("БУРУНДУК", "Переклад для зразка шрифту"));
    CHECK(found("wisniewski", "Proofs from Kraków"));  // accents do not matter
    CHECK(found("krakow", "Proofs from Kraków"));
    CHECK(found("由紀", "Samples of paper, winter making"));
    CHECK(found("from:nino", "The ხ problem") && !found("from:nino", "Bookshelf"));
    CHECK(found("from:nino.beridze@post.example", "The ხ problem"));
    CHECK(found("to:giorgi", "Bookshelf"));
    CHECK(found("from:me", "Bookshelf") && !found("from:me", "The ხ problem"));
    CHECK(found("subject:ticket", "Your ticket to Lisbon, K7M2QX") && !found("subject:rooster", "From the night train") && found("rooster", "From the night train"));
    CHECK(found("has:attachment from:tomasz", "Proofs from Kraków"));
    CHECK(found("has:pdf lisbon", "Your ticket to Lisbon, K7M2QX") && !found("has:image lisbon", "Your ticket to Lisbon, K7M2QX"));
    CHECK(found("filename:shelf", "Re: Bookshelf") && hits("filename:shelf") == 1);
    CHECK(found("filename:prices.xlsx", "Re: Bookshelf"));
    CHECK(found("\"let the fog go first\"", "From the night train") == false && found("\"letting the fog go first\"", "From the night train"));
    CHECK(found("\"fog go fir\"", "From the night train") == false);
    CHECK(hits("rooster basil") >= 1 && hits("rooster basil tomasz") == 0);
    CHECK(hits("rooster OR khinkali") == hits("rooster") + hits("khinkali") - hits("rooster khinkali"));
    CHECK(hits("rooster -basil") == hits("rooster") - hits("rooster basil"));
    CHECK(hits("-rooster") + hits("rooster") == hits("in:anywhere -in:trash -in:spam"));
    CHECK(hits("(rooster OR khinkali) from:nino") == hits("rooster from:nino OR khinkali") - 0 || hits("(rooster OR khinkali) from:nino") > 0);
    CHECK(hits("is:unread") + hits("is:read") == hits("in:anywhere -in:trash -in:spam"));
    CHECK(hits("in:trash") == box_role(1, ROLE_TRASH)->total + box_role(2, ROLE_TRASH)->total);
    CHECK(hits("in:spam toner") == 1 && hits("toner") == 0);
    CHECK(hits("in:House") == box_get(box_by(1, "House"))->total);
    CHECK(hits("in:\"Svaneti by bike\"") == 2 && hits("in:svaneti") == 2);
    CHECK(hits("label:travel") > 0 && hits("label:\"To read\"") == 3 && hits("label:to-read") == 3 && hits("label:nothing") == 0);
    CHECK(hits("after:today") + hits("before:today") == hits("in:anywhere -in:trash -in:spam"));
    CHECK(hits("on:yesterday") > 0 && hits("on:yesterday") == hits("after:yesterday before:today"));
    CHECK(hits("before:3w") > 0 && hits("before:3w") < hits("before:1w"));
    CHECK(hits("larger:20K") > 0 && hits("larger:20K") + hits("smaller:20480") <= hits("in:anywhere -in:trash -in:spam"));
    CHECK(hits("is:snoozed") == 3 && hits("has:invite") == 1 && hits("is:draft") == 2);
    // Half-typed queries do not empty the list
    int all = hits("in:anywhere -in:trash -in:spam");
    CHECK(hits("from:") == hits("") && hits("before:20") == hits("") && hits("\"") == hits("") && hits("-") == hits("") && hits("( OR ) ) (") == hits("") && hits("") == all);
    // The index and the letter itself give the same answer
    static const char *const Q[] = {"nino", "from:nino", "to:mariam", "\"the drawer closes\"", "lisbon -ticket", "drawer OR soup", "has:attachment is:unread", "კვირ", "ო", "a", "1", "subject:re", "cc:keti",
        "is:starred OR label:family", "-from:me -is:newsletter", "in:anywhere example", "nino.beridze@post.example", "filename:pdf", "(soup OR (drawer -lyon)) after:5w", "NOT nino"};
    for (int i = 0; i < COUNT(Q); i++) {
        SNode *s = search_parse(Q[i]);
        u64 bits[16] = {0};
        CHECK(m.n_em < 1024);
        search_run(s, bits);
        int wrong = 0;
        for (int e = 1; e < m.n_em; e++) if (email_live(e)) wrong += (bits[e >> 6] >> (e & 63) & 1) != search_one(s, e);
        checks++;
        if (wrong) { bad++; printf("search \"%s\": index and letters differ on %d\n", Q[i], wrong); }
        search_free(s);
    }
    // Nothing breaks on nonsense
    u32 r = 5;
    for (int i = 0; i < 2000; i++) {
        static const char BITS[] = "from:to:in:is:has:-()\" OR NOT before:2w label: ა\xE1\x83 a\xFF*:<";
        char s[40];
        int n = 0;
        while (n < 39) { r = r * 1103515245u + 12345u; if (r >> 28 == 0) break; s[n++] = BITS[(r >> 12) % (sizeof BITS - 1)]; }
        s[n] = 0;
        SNode *a = search_parse(s);
        if (a) { u64 b[16]; search_run(a, b); }
        search_free(a);
    }
    // A search follows changes
    Query q = {.search = "is:starred", .threads = true};
    int n = mail_list(&q).n;
    d_star();
    CHECK(mail_list(&q).n == n + 2); // one of them had a star already
    act_undo(NULL, 0);
    CHECK(mail_list(&q).n == n);
    q = (Query){.box = SMART_SAVED - 1, .search = "poster"};
    int smart;
    const char *text, *name = saved_at(0, &text, &smart);
    CHECK(name && smart == SMART_SAVED - 1 && str_eq(text, "has:attachment larger:200K"));

    Suggestion v[12];
    int k = mail_suggest("from:ni", 7, v, 12);
    CHECK(k >= 1);
    SAME(v[0].text, "from:nino.beridze@post.example");
    SAME(v[0].detail, "Nino Beridze");
    CHECK(v[0].kind == 1);
    k = mail_suggest("", 0, v, 12);
    CHECK(k >= 5 && v[0].kind == 4);
    k = mail_suggest("lisbon is:un", 12, v, 12);
    CHECK(k >= 2);
    SAME(v[0].text, "is:unread");
    k = mail_suggest("in:svan", 7, v, 12);
    CHECK(k == 1 && v[0].kind == 2);
    SAME(v[0].text, "in:\"Svaneti by bike\"");
    k = mail_suggest("label:tr", 8, v, 12);
    CHECK(k == 1 && v[0].kind == 3);
    k = mail_suggest("draw", 4, v, 12);
    bool word = false;
    for (int i = 0; i < k; i++) word |= v[i].kind == 0 && str_eq(v[i].text, "drawer");
    CHECK(word);
    search_remember("khinkali place");
    k = mail_suggest("", 0, v, 12);
    SAME(v[0].text, "khinkali place");
}
static void split(void) {
    Query q = {.box = SMART_ALL_INBOXES, .threads = true};
    int all = mail_list(&q).n, sum = 0;
    static const u32 F[] = {FILT_PEOPLE, FILT_NOTICES, FILT_NEWS};
    for (int i = 0; i < 3; i++) { q.filter = F[i]; int n = mail_list(&q).n; CHECK(n > 0); sum += n; }
    CHECK(sum == all);
    q.filter = FILT_UNREAD;
    int unread = mail_list(&q).n;
    q.threads = false;
    CHECK(unread > 5 && mail_list(&q).n == smart_unread(SMART_ALL_INBOXES));
    q.filter = FILT_TO_ME;
    CHECK(mail_list(&q).n > 0);
    CHECK(smart_unread(SMART_SAVED - 2) > 0);
    // Every letter of the demo can be read, and nobody has an empty name or subject by accident
    int people = 0, files = 0;
    Dict seen = {0};
    for (int i = 1; i < m.n_em; i++) {
        Email *e = email_get(i);
        if (!e) continue;
        bool fine = e->from.n && e->from.v[0].name && (e->html || e->text) && *e->preview && (e->headers || e->send_at) && e->date <= clock_now();
        checks++;
        if (!fine) { bad++; printf("letter %d \"%s\" lacks something (%s, %d, %lld)\n", i, e->subject, e->preview, e->headers != NULL, (long long)(e->date - clock_now())); }
        CHECK(addr_valid(e->from.v[0].email));
        for (int k = 0; k < e->files.n; k++) {
            const Buf *b = demo_data(e->files.v[k].blob);
            CHECK(b && b->n > 20);
            files++;
            if (b && str_eq(e->files.v[k].type, "image/png")) { Image *im = image_decode(b->p, b->n); CHECK(im && im->w > 100); if (im) image_free(im); }
        }
        u64 h = key_nocase(e->from.v[0].email);
        people += !dict_get(&seen, h);
        dict_set(&seen, h, 1);
        // Down to the source and back
        Buf src = {0};
        demo_source_write(e, &src);
        Mime *mime = mime_parse(src.p, src.n);
        CHECK(mime != NULL);
        if (mime) {
            Email back = {0};
            mime_to_email(mime, &back);
            SAME(back.subject, e->subject);
            SAME(back.message_id, e->message_id ? e->message_id : "");
            SAME(back.references ? back.references : "", e->references ? e->references : "");
            CHECK(back.files.n == e->files.n && back.from.n == 1 && str_eq(back.from.v[0].email, e->from.v[0].email));
            if (e->html && !(back.html && strlen(back.html) == strlen(e->html))) { bad++; printf("%s: html %zu, not %zu\n", e->subject, back.html ? strlen(back.html) : 0, strlen(e->html)); if (getenv("SHOW")) { write_file("/tmp/fosta-a.html", e->html, strlen(e->html), 0600); write_file("/tmp/fosta-b.html", back.html, strlen(back.html), 0600); } }
            email_clear(&back);
            mime_free(mime);
        }
        buf_free(&src);
    }
    dict_free(&seen);
    CHECK(people >= 30 && files >= 20);
}

// ── Drafts and sending ──────────────────────────────────────────
static int changes;
static void on_change(u32 what, void *user) { (void)what; (void)user; changes++; }
static int news;
static char news_from[128];
static void on_new(const Email *e, void *user) { (void)user; news++; snprintf(news_from, sizeof news_from, "%s", e->from.v[0].email); }
static void writing(void) {
    int drafts = box_role(1, ROLE_DRAFTS)->total, sent = box_role(1, ROLE_SENT)->total;
    Draft d;
    conversation("Lisbon: a walk among old signs");
    int id = whole.v[whole.n - 1];
    draft_reply(id, false, NULL, &d);
    SAME(d.subject, "Re: Lisbon: a walk among old signs");
    CHECK(d.to.n == 1 && str_eq(d.to.v[0].email, "ines@carvalho.example") && !d.cc.n && str_eq(d.identity, "id-me"));
    CHECK(str_starts(d.html, "<div class=\"fosta-quote\">") && str_ifind(d.html, "Inês Carvalho wrote:") && str_ifind(d.html, "looks like a hug"));
    draft_save(&d);
    CHECK(box_role(1, ROLE_DRAFTS)->total == drafts + 1 && d.draft_email);
    CHECK(m.em[d.draft_email]->thread == m.em[id]->thread);
    set_str(&d.html, "<p>See you at the fountain</p>");
    draft_save(&d);
    CHECK(box_role(1, ROLE_DRAFTS)->total == drafts + 1);
    SAME(m.em[d.draft_email]->preview, "See you at the fountain");
    CHECK(found("\"at the fountain\" is:draft", "Re: Lisbon: a walk among old signs") && !found("hug is:draft", "Re: Lisbon: a walk among old signs"));
    spin(1.8);
    CHECK(!str_starts(m.em[d.draft_email]->jid, "#")); // saved: it has a name of the server's now
    Draft again = {0};
    CHECK(draft_from_email(d.draft_email, &again) && str_eq(again.html, d.html) && again.id == d.id && again.reply_to_email == id);
    draft_free(&again);

    int out = mail_send(&d, 30);
    CHECK(out && outbox_count() == 2 && box_role(1, ROLE_DRAFTS)->total == drafts);
    CHECK(outbox_at(1).state == 0);
    Email *shown = email_get(outbox_at(1).email); // in sight at once, where it will be: in Sent and in its conversation
    CHECK(shown && email_in_role(shown, ROLE_SENT) && shown->thread == m.em[id]->thread && outbox_for(shown->id).id == out && !outbox_for(id).id);
    if (shown) act_trash(&shown->id, 1);
    CHECK(email_get(outbox_at(1).email) && email_in_role(shown, ROLE_SENT)); // nothing but mail_unsend touches it
    CHECK(mail_unsend(out, &again));
    CHECK(outbox_count() == 1 && box_role(1, ROLE_DRAFTS)->total == drafts + 1 && str_eq(again.html, d.html) && box_role(1, ROLE_SENT)->total == sent);
    draft_free(&d);
    CHECK(!(m.em[id]->flags & F_ANSWERED));
    CHECK(mail_send(&again, 0) && box_role(1, ROLE_DRAFTS)->total == drafts);
    draft_free(&again);
    spin(1.2);
    CHECK(outbox_count() == 1 && box_role(1, ROLE_SENT)->total == sent + 1);
    CHECK(m.em[id]->flags & F_ANSWERED);

    // The one for tomorrow shows in its mailbox and can be taken back
    OutItem o = outbox_at(0);
    CHECK(o.state == 3 && box_role(1, ROLE_SCHEDULED)->total == 1 && str_eq(o.subject, "Proofs are dry"));
    CHECK(mail_unsend(o.id, &d) && !outbox_count() && box_role(1, ROLE_SCHEDULED)->total == 0 && d.send_at > clock_now());
    draft_save(&d);
    draft_discard(&d);
    SAME(act_last(), "Threw the draft away");
    CHECK(act_undo(NULL, 0) && box_role(1, ROLE_DRAFTS)->total == drafts + 1);
    act_redo(NULL, 0);

    conversation("How many khinkali, a vote");
    draft_reply(whole.v[whole.n - 1], true, "<p>Sixty</p>", &d);
    CHECK(d.to.n == 1 && d.cc.n == 1 && str_eq(d.cc.v[0].email, "keti@kvali.example") && str_ifind(d.text, "> Sixty"));
    draft_free(&d);
    draft_forward(find("Your ticket to Lisbon, K7M2QX"), false, &d);
    SAME(d.subject, "Fwd: Your ticket to Lisbon, K7M2QX");
    CHECK(d.files.n == 1 && d.files.v[0].blob);
    draft_free(&d);
    draft_mailto("mailto:ana@x.example,b%40y.example?subject=Hello%20you&cc=c@z.example&body=One%0ATwo%20%26%20three&attach=/etc/passwd", &d);
    CHECK(d.to.n == 2 && str_eq(d.to.v[1].email, "b@y.example") && d.cc.n == 1 && !d.files.n);
    SAME(d.subject, "Hello you");
    SAME(d.html, "<p>One<br>\nTwo &amp; three</p>");
    // Uploads find their file, wherever it has gone meanwhile
    char path[] = "/tmp/fosta-test-XXXXXX";
    int fd = mkstemp(path);
    CHECK(fd >= 0 && write(fd, "some bytes", 10) == 10);
    close(fd);
    OutFile f1 = {.name = xstrdup("one.txt"), .type = xstrdup("text/plain"), .path = xstrdup(path), .stamp = draft_stamp(path)}, f2 = {.name = xstrdup("two.txt")};
    buf_str(&f2.data, "other bytes!");
    vec_push(&d.files, f1);
    vec_push(&d.files, f2);
    draft_attach(&d, 0);
    draft_attach(&d, 1);
    OutFile t = d.files.v[0]; d.files.v[0] = d.files.v[1]; d.files.v[1] = t;
    COMES(d.files.v[0].blob && d.files.v[1].blob);
    CHECK(d.files.v[0].blob && d.files.v[1].blob && d.files.v[0].progress == 1);
    CHECK(d.files.v[1].blob && demo_data(d.files.v[1].blob)->n == 10 && d.files.v[1].size == 10);
    set_str(&d.files.v[0].blob, NULL);
    draft_attach(&d, 0);
    COMES(d.files.v[0].progress > 0);
    // The copy of a draft whose file is on its way (thrown away, brought back) begins an upload of its own (357)
    CHECK(d.files.v[0].progress > 0 && d.files.v[0].progress < 1);
    Draft back;
    draft_copy(&back, &d);
    CHECK(back.files.v[0].progress <= 0 && !back.files.v[0].blob && back.files.v[1].progress >= 1 && back.files.v[1].blob);
    draft_free(&back);
    draft_free(&d); // while it still runs
    spin(0.7);
    // One of an earlier version of the program, with nothing written down of what it was: it is not read, and that is said
    d = (Draft){.account = 1};
    vec_push(&d.files, ((OutFile){.name = xstrdup("one.txt"), .path = xstrdup(path), .size = 10}));
    draft_attach(&d, 0);
    COMES(d.files.v[0].error);
    CHECK(d.files.v[0].error && strstr(d.files.v[0].error, "Attach it once more") && !d.files.v[0].blob);
    draft_free(&d);
    unlink(path);
    for (int sealed = 0; sealed < 2; sealed++) { // gone: that is said, whether it is read here or by the thread that sends it up
        d = (Draft){.account = 1, .encrypt = sealed};
        vec_push(&d.files, ((OutFile){.name = xstrdup("one.txt"), .path = xstrdup(path), .size = 10, .stamp = draft_stamp(path)}));
        draft_attach(&d, 0);
        COMES(d.files.v[0].error);
        SAME(d.files.v[0].error, "This file is no longer there.");
        draft_free(&d);
    }
    changes = 0;
    mail_on_change(on_change, NULL);
    for (int i = 0; i < 5; i++) { d_star(); act_undo(NULL, 0); }
    spin(0.02);
    CHECK(changes == 1);
}
static void time_passes(void) {
    news = 0;
    mail_on_new(on_new, NULL);
    conversation("Two spare tickets");
    int id = find("Two spare tickets");
    Query q = {.box = box_role(1, ROLE_INBOX)->id, .threads = true};
    int n = mail_list(&q).n;
    d_snooze();
    times_check();
    CHECK(mail_list(&q).n == n - 3 && !news);
    act_undo(NULL, 0);
    act_snooze(&(int){find("The winter kiln is open")}, 1, clock_now() + 1);
    double t = calm_s();
    CHECK(COMES(news) && calm_s() - t < 2.4); // the timer itself
    CHECK(news == 1 && email_in_role(m.em[find("The winter kiln is open")], ROLE_INBOX));
    CHECK(mail_list(&q).v[0] == m.em[find("The winter kiln is open")]->thread); // back on top
    CHECK(!(m.em[find("The winter kiln is open")]->flags & F_SEEN));
    clock_shift = 4 * 86400;
    times_check();
    CHECK(news == 3 && email_in_role(m.em[id], ROLE_INBOX));
    verify(__LINE__);
    clock_shift = 0;
    rehot_all();

    // Nobody has answered
    Draft d = {.account = 1, .subject = "Did you get it?", .html = "<p>Well?</p>", .remind_at = clock_now() + 86400};
    addr_push(&d.to, "Jonas", "jonas@lindqvist.example");
    mail_send(&d, 0);
    addrs_free(&d.to);
    spin(1.2);
    int s = find("Did you get it?");
    CHECK(email_in_role(m.em[s], ROLE_SENT) && !email_in_role(m.em[s], ROLE_INBOX));
    clock_shift = 2 * 86400;
    news = 0;
    times_check();
    CHECK(news == 1 && email_in_role(m.em[s], ROLE_INBOX) && email_in_role(m.em[s], ROLE_SENT));
    clock_shift = 0;
    rehot_all();

    // Muted conversations skip the inbox, blocked senders go to spam
    news = 0;
    int in = box_role(1, ROLE_INBOX)->id;
    Email *e = email_new(1, "late-1", NULL);
    email_thread(e, m.em[find("Colour of the gate")]->thread);
    addr_push(&e->from, "Otar", "otar.g@post.example");
    e->date = clock_now();
    vec_push(&e->boxes, in);
    model_email_ready(e, true);
    CHECK(!news && email_in_role(e, ROLE_ARCHIVE) && !email_in(e, in) && e->flags & F_MUTED);
    e = email_new(1, "late-2", NULL);
    addr_push(&e->from, "Savers", "Deals@SuperSavers.example");
    e->date = clock_now();
    vec_push(&e->boxes, in);
    model_email_ready(e, true);
    CHECK(!news && email_in_role(e, ROLE_JUNK));
    e = email_new(1, "late-3", NULL);
    addr_push(&e->from, "Ana", "ana@post.example");
    e->date = clock_now();
    vec_push(&e->boxes, in);
    model_email_ready(e, true);
    CHECK(news == 1);
    SAME(news_from, "ana@post.example");
    // What somebody shares with us: opening a letter asks for nothing that would be refused, and nothing is moved by itself
    Mailbox *b = box_get(in);
    b->may_seen = false; act_seen(&e->id, 1); CHECK(!(e->flags & F_SEEN));
    b->may_seen = true; account_of(1)->readonly = true; act_seen(&e->id, 1); CHECK(!(e->flags & F_SEEN));
    account_of(1)->readonly = false; act_seen(&e->id, 1); CHECK(e->flags & F_SEEN);
    account_of(1)->parent = 9;
    for (int k = 0; k < 2; k++) {
        e = email_new(1, k ? "late-5" : "late-4", NULL);
        if (!k) email_thread(e, m.em[find("Colour of the gate")]->thread);
        addr_push(&e->from, "Savers", k ? "Deals@SuperSavers.example" : "otar.g@post.example");
        e->date = clock_now();
        vec_push(&e->boxes, in);
        model_email_ready(e, true);
        CHECK(news == 1 && email_in(e, in) && e->boxes.n == 1 && !(e->flags & (F_MUTED | F_JUNK)));
    }
    account_of(1)->parent = 0;
    verify(__LINE__);
    mail_on_new(NULL, NULL);
}

// ── What somebody shares with us (380 to 387) ───────────────────
static int lent_letter(const char *jid, int box, int thread, const char *from) {
    Email *e = email_new(2, jid, NULL);
    if (thread) email_thread(e, m.em[thread]->thread);
    addr_push(&e->from, from, from);
    addr_push(&e->to, NULL, "beka@post.example");
    e->subject = xstrdup(jid);
    e->date = clock_now();
    vec_push(&e->boxes, box);
    model_email_ready(e, false);
    return e->id;
}
static u64 all_letters(void) { // everything that a deed could change
    u64 h = 1;
    for (int i = 1; i < m.n_em; i++) {
        const Email *e = m.em[i];
        if (!e) continue;
        h = h * 31 + e->flags + (u64)e->snooze_until * 7 + email_live(i);
        for (int k = 0; k < e->boxes.n; k++) h = h * 33 + (u64)e->boxes.v[k];
        for (int k = 0; k < e->labels.n; k++) h = h * 37 + (u64)e->labels.v[k];
    }
    return h * 41 + (u64)m.n_box * 3 + (act_last() ? hash_str(act_last()) : 0);
}
static void rights(Mailbox *b, const char *r) { // l leave, a add, s seen, k keywords
    b->may_remove = strchr(r, 'l'), b->may_add = strchr(r, 'a'), b->may_seen = strchr(r, 's'), b->may_keywords = strchr(r, 'k');
}
// While somebody only looks, some letters stand for all that are chosen (574): of these some may exactly when of all some may, and
// where none may the reason is the same. Over mixed choices: two accounts, conversations, several mailboxes with any rights, any marks
static void stand_for_all(void) {
    enum { N = 90 };
    static const Role roles[] = {ROLE_INBOX, ROLE_ARCHIVE, ROLE_SENT, ROLE_DRAFTS, ROLE_TRASH, ROLE_JUNK, ROLE_SNOOZED};
    static const u32 marks[] = {0, 0, F_SEEN, F_JUNK, F_MUTED, F_DRAFT, F_STAR};
    Account *acc = account_of(2);
    const int was_parent = acc->parent, plain = box_new(0, 2, "kinds-a")->id, other = box_new(0, 2, "kinds-b")->id;
    int mine = box_role(1, ROLE_INBOX)->id, ids[N], box[COUNT(roles) + 2] = {plain, other}, nb = 2;
    u32 dice = 574;
#define DICE(n) (dice ^= dice << 13, dice ^= dice >> 17, dice ^= dice << 5, (int)(dice % (u32)(n)))
    for (int i = 0; i < COUNT(roles); i++) if (box_role(2, roles[i])) box[nb++] = box_role(2, roles[i])->id;
    for (int i = 0; i < N; i++) {
        char jid[30];
        snprintf(jid, sizeof jid, i % 15 == 7 ? "out:kinds-%d" : "kinds-%d", i);
        if (i >= N - 6) { // of our own account, each a conversation
            Email *e = email_new(1, jid, NULL);
            vec_push(&e->boxes, mine);
            model_email_ready(e, false);
            ids[i] = e->id;
        } else ids[i] = lent_letter(jid, plain, i % 5 == 1 || i % 5 == 3 || i % 5 == 4 ? ids[i - 1] : 0, i % 4 ? "p@far.example" : account_get(2)->email); // conversations of two and of three
    }
    acc->parent = 1;
    int none = 0, fewer = 0, wrong = 0;
    for (int round = 0; round < 1500; round++) {
        Role had[COUNT(box)];
        const int same = DICE(nb), denies = DICE(3), solo = DICE(4), rare[] = {2, 40, 1000}, boxes = rare[DICE(3)], flags = rare[DICE(3)]; // nearly all are alike, or every other one is different. solo: only our own words, each a conversation
        const u32 usual = marks[DICE(COUNT(marks))];
        for (int i = 0; i < nb; i++) {
            Mailbox *b = box_get(box[i]);
            had[i] = b->role;
            if (!DICE(6)) b->role = ROLE_NONE; // not shared with us
            b->may_remove = DICE(3) > denies, b->may_add = DICE(3) > denies, b->may_seen = DICE(3) > denies, b->may_keywords = DICE(3) > denies;
        }
        int v[N], out[N], x[N], n = 0;
        for (int i = 0; i < N; i++) {
            Email *e = m.em[ids[i]];
            e->boxes.n = 0, e->flags = DICE(flags) ? usual : marks[DICE(COUNT(marks))], e->snooze_until = DICE(flags * 4) ? 0 : clock_now() + 5000;
            vec_push(&e->boxes, e->account == 1 ? mine : box[DICE(boxes) ? same : DICE(nb)]);
            if (e->account == 2 && !DICE(boxes * 2)) { int b = box[DICE(nb)]; if (b != e->boxes.v[0]) vec_push(&e->boxes, b); }
            model_email_ready(e, false);
            if (!solo && (i % 4 || (i % 5 != 0 && i % 5 != 2))) continue;
            if (DICE(4) && (e->account == 2 || !DICE(8)) && (round % 4 || !str_starts(e->jid, "out:"))) v[n++] = ids[i];
        }
        const int k = act_kinds(v, n, out), from[] = {0, box[same], SMART_ALL_INBOXES}, to[] = {0, box[DICE(nb)]};
        fewer += k < n;
        CHECK(k <= n && (n < 2 || k != 1));
        for (int d = DEED_ARCHIVE; d <= DEED_UNMUTE; d++) for (int f = 0; f < 3; f++) for (int t = 0; t < 2; t++) {
            MayNot all, some;
            memcpy(x, v, sizeof x);
            const int may = act_allowed((Deed)d, x, n, to[t], from[f], &all);
            memcpy(x, out, sizeof x);
            const bool short_ = k ? act_allowed((Deed)d, x, k, to[t], from[f], &some) > 0 : true;
            if (n && !may) none++;
            if (n && (short_ != (may > 0) || (!may && (some.why != all.why || some.box != all.box || some.role != all.role || some.account != all.account || all.n != n || some.n != k))) && ++wrong < 4)
                printf("    round %d, deed %d, %d of %d letters: some may: %d, of all %d; reasons %d and %d\n", round, d, k, n, short_, may, some.why, all.why);
        }
        for (int i = 0; i < nb; i++) { Mailbox *b = box_get(box[i]); b->role = had[i], b->may_remove = b->may_add = b->may_seen = b->may_keywords = true; }
    }
#undef DICE
    CHECK(!wrong);
    CHECK((none > 2000 && fewer > 400) || (printf("    none may: %d times, fewer: %d\n", none, fewer), false));
    for (int i = 0; i < N; i++) email_drop(m.em[ids[i]]);
    box_drop(plain), box_drop(other);
    acc->parent = was_parent;
}
static void lent_mail(void) {
    Account *acc = account_of(2);
    const int was_parent = acc->parent;
    Mailbox *look = box_new(0, 2, "lent-look"), *every = box_new(0, 2, "lent-every"), *third = box_new(0, 2, "lent-third");
    const int lk = look->id, ev = every->id, th = third->id;
    set_str(&look->name, "Look"), set_str(&every->name, "Every"), set_str(&third->name, "Third");
    const int a = lent_letter("lent-a", lk, 0, "p@far.example"), b = lent_letter("lent-b", ev, 0, "q@far.example"), c = lent_letter("lent-c", ev, 0, "r@far.example");
    acc->parent = 1;
    rights(box_get(lk), ""), rights(box_get(ev), "lask"), rights(box_get(th), "lask");
    // Asking changes nothing: no letter, no mailbox, nothing to undo, and nothing is sent
    MayNot no;
    int v[3] = {a, b, c};
    const u64 before = all_letters();
    const int sent = demo_pending();
    for (int d = DEED_ARCHIVE; d <= DEED_UNMUTE; d++) for (int to = 0; to < 2; to++) act_allowed((Deed)d, v, 3, to ? th : 0, to ? ev : 0, &no);
    CHECK(all_letters() == before && demo_pending() == sent);
    // Nothing in a mailbox to look at; all in the other one, but not into a mailbox that the owner keeps for himself
    v[0] = a, v[1] = b, v[2] = c;
    CHECK(act_allowed(DEED_SEEN, v, 3, 0, 0, &no) == 2 && no.n == 1 && no.why == MAY_NOT_MARK && no.box == lk && v[2] == a);
    CHECK(act_allowed(DEED_MOVE, v, 3, th, 0, &no) == 2 && no.why == MAY_NOT_LEAVE && no.box == lk);
    if (!box_role(2, ROLE_TRASH) || !box_role(2, ROLE_ARCHIVE)) puts("the demo has changed: no trash of the second account");
    Mailbox *const trash = box_role(2, ROLE_TRASH), *const archive = box_role(2, ROLE_ARCHIVE), *const junk = box_role(2, ROLE_JUNK);
    trash->role = archive->role = junk->role = ROLE_NONE; // not shared with us
    static const Deed gone[] = {DEED_DELETE, DEED_ARCHIVE, DEED_JUNK};
    static const Role lacks[] = {ROLE_TRASH, ROLE_ARCHIVE, ROLE_JUNK};
    for (int i = 0; i < COUNT(gone); i++) CHECK(!act_allowed(gone[i], v, 2, 0, ev, &no) && no.why == MAY_NOWHERE && no.role == lacks[i] && no.n == 2);
    CHECK(act_allowed(DEED_DESTROY, v, 2, 0, ev, &no) == 2 && !no.n);
    const int boxes = m.n_box;
    act_delete(v, 2, ev), act_archive_from(v, 2, ev), act_junk(v, 2, true);
    CHECK(all_letters() == before && m.n_box == boxes);
    no = act_left_alone();
    CHECK(no.n == 6 && no.why == MAY_NOWHERE && !act_left_alone().n);
    trash->role = ROLE_TRASH, archive->role = ROLE_ARCHIVE, junk->role = ROLE_JUNK;
    // Of three only two may, and two is what is said
    act_move((int[]){a, b, c}, 3, th);
    CHECK(!email_in(m.em[a], th) && email_in(m.em[b], th) && email_in(m.em[c], th) && strstr(act_last(), "2 ") && act_left_alone().n == 1);
    CHECK(act_undo(NULL, 0) && email_in(m.em[b], ev));
    // Of marks no number is said: the server may refuse them for one that lies in another mailbox as well, which nobody here can see (465)
    act_flag((int[]){a, b, c}, 3, F_STAR, true);
    CHECK(!(m.em[a]->flags & F_STAR) && m.em[b]->flags & F_STAR && m.em[c]->flags & F_STAR && str_eq(act_last(), "Starred the letters"));
    CHECK(act_left_alone().n == 1);
    CHECK(act_undo(NULL, 0) && !(m.em[b]->flags & F_STAR));
    // What one letter is decides about the other, also when it may not be touched itself: B is not archived in the place of A
    Mailbox *in = box_role(2, ROLE_INBOX);
    const int A = lent_letter("lent-A", in->id, 0, "p@far.example"), B = lent_letter("lent-B", ev, A, "p@far.example");
    rights(in, "ask");
    const u64 same = all_letters();
    act_archive((int[]){A, B}, 2);
    CHECK(all_letters() == same && email_in(m.em[B], ev) && act_left_alone().n == 1);
    rights(in, "lask");
    // But what another conversation has in the inbox does not: D goes to the archive beside C, and what may not is told (380)
    const int C = lent_letter("lent-C", in->id, 0, "p@far.example"), D = lent_letter("lent-D", ev, 0, "p@far.example"), E = lent_letter("lent-E", lk, 0, "p@far.example");
    int went[] = {E, D, C};
    act_archive(went, 3);
    CHECK(email_in(m.em[C], archive->id) && email_in(m.em[D], archive->id) && email_in(m.em[E], lk) && act_left_alone().n == 1);
    CHECK(act_changed(went, 3) == 2 && went[0] == D && went[1] == C && act_undo(NULL, 0) && email_in(m.em[D], ev));
    // The way back is not allowed: that is known at once
    act_move((int[]){b}, 1, th);
    CHECK(email_in(m.em[b], th) && !act_stuck(NULL));
    rights(box_get(th), "ask");
    act_move((int[]){c}, 1, th);
    CHECK(email_in(m.em[c], th) && act_stuck(&no) && no.why == MAY_NOT_LEAVE && no.box == th);
    act_forget(true);
    CHECK(act_stuck(NULL)); // the one before it was free, and is not any more
    rights(box_get(th), "lask");
    CHECK(!act_stuck(NULL) && act_undo(NULL, 0) && email_in(m.em[b], ev) && email_in(m.em[c], th));
    // What the owner has put off is brought back by his own program: no notification here, and no timer that never rests
    Mailbox *snoozed = box_role(2, ROLE_SNOOZED);
    news = 0;
    mail_on_new(on_new, NULL);
    const int s = lent_letter("lent-s", snoozed ? snoozed->id : box_for_role(2, ROLE_SNOOZED), 0, "t@far.example");
    m.em[s]->snooze_until = clock_now() - 60;
    rights(in, "s");
    times_check(), times_plan();
    CHECK(!news && email_in_role(m.em[s], ROLE_SNOOZED));
    int steps = 0;
    for (double end = now_s() + .3; now_s() < end;) loop_step(.05), steps++;
    CHECK(steps < 40 && !news);
    rights(in, "lask");
    mail_on_new(NULL, NULL);
    acc->parent = was_parent;
    act_destroy((int[]){a, b, c, A, B, s}, 6, 0), act_commit();
    act_left_alone();
}

// ── Addresses and people ────────────────────────────────────────
static void parsed(const char *s, const char *want) {
    Addrs a = {0};
    Buf b = {0};
    int n = addrs_parse(s, &a);
    CHECK(n == a.n);
    for (int i = 0; i < a.n; i++) buf_fmt(&b, "%s[%s|%s]", i ? " " : "", a.v[i].name ? a.v[i].name : "", a.v[i].email);
    checks++;
    if (!str_eq(b.p, want)) { bad++; printf("addresses %s:\n  %s\n  %s\n", s, b.p ? b.p : "", want); }
    buf_free(&b);
    addrs_free(&a);
}
static void typed(const char *s, const char *want) { // or pasted
    Addrs a = {0};
    Buf b = {0};
    CHECK(addrs_read(s, &a) == a.n);
    for (int i = 0; i < a.n; i++) buf_fmt(&b, "%s[%s|%s]", i ? " " : "", a.v[i].name ? a.v[i].name : "", a.v[i].email);
    checks++;
    if (!str_eq(b.p, want)) { bad++; printf("typed %s:\n  %s\n  %s\n", s, b.p ? b.p : "", want); }
    buf_free(&b);
    addrs_free(&a);
}
static u32 dice(u32 *r, u32 n) { *r = *r * 1103515245u + 12345u; return (*r >> 8) % n; }
static void there_and_back(void) { // 656: whoever is copied, pasted, or opened to be changed, comes back as himself, however odd his name is
    static const char *const BITS[] = {"Nino", "Beridze", " ", ", ", "@", "nino@old.example", "<", ">", "\"", "\\", ";", ":", "(", ")", "'", ".", "[x]", "\xE1\x83\x9C\xE1\x83\x98", "via", "=?utf-8?q?x?=", "\xE3\x81\x82", "+", "/", "#1"};
    static const char *const LOCAL[] = {"nino", "o'neil", "a.b+c", "\"odd one\"", "\"a,b\"", "\"x@y\"", "\"a>b\"", "\"a\\\"b\"", "\xE1\x83\x9C\xE1\x83\x98", "x_y-z", "{1}", "=a="};
    static const char *const HOST[] = {"post.example", "POST.example", "b\xC3\xBC\x63her.example", "a.b-c.example", "[192.0.2.1]"};
    u32 r = 656;
    for (int i = 0; i < 600; i++) {
        Addrs a = {0}, back = {0};
        Buf text = {0};
        const int n = 1 + (int)dice(&r, 3);
        for (int k = 0; k < n; k++) {
            char name[200] = "x", mail[120];
            for (u32 more = dice(&r, 6); more; more--) strcat(name, BITS[dice(&r, COUNT(BITS))]);
            strcat(name, "z"); // neither blanks nor a pair of ' around it: those go when it is read, as from any header
            snprintf(mail, sizeof mail, "%s@%s", LOCAL[dice(&r, COUNT(LOCAL))], HOST[dice(&r, COUNT(HOST))]);
            addr_push(&a, dice(&r, 5) ? name : NULL, mail);
        }
        for (int typed_ = 0; typed_ < 2; typed_++) {
            text.n = 0;
            addrs_format(&a, false, &text);
            (typed_ ? addrs_read : addrs_parse)(text.p, &back);
            bool same = back.n == a.n;
            for (int k = 0; same && k < a.n; k++) same = str_eq(back.v[k].email, a.v[k].email) && str_eq(back.v[k].name ? back.v[k].name : "", a.v[k].name ? a.v[k].name : "");
            checks++;
            if (!same) { bad++; printf("%s is not the same again: %d, %s|%s\n", text.p, back.n, back.n && back.v[0].name ? back.v[0].name : "", back.n ? back.v[0].email : ""); }
            addrs_free(&back);
        }
        addrs_free(&a); buf_free(&text);
    }
}
static void letters_of(const char *name, const char *email, const char *want) {
    char out[12];
    addr_letters(&(Addr){(char *)name, (char *)email}, out);
    checks++;
    if (strcmp(out, want)) { bad++; printf("letters of %s: %s, not %s\n", name, out, want); }
}
static void addresses(void) {
    parsed("Ana <a@x.ge>, b@y.ge", "[Ana|a@x.ge] [|b@y.ge]");
    parsed("\"Beridze, Nino\" <nino@x.ge>", "[Beridze, Nino|nino@x.ge]");
    parsed("Beridze, Nino <nino@x.ge>, z@x.ge", "[Nino Beridze|nino@x.ge] [|z@x.ge]");
    parsed("ana@x.ge, Nino <nino@x.ge>", "[|ana@x.ge] [Nino|nino@x.ge]");
    parsed("nino@x.ge (Nino Beridze)", "[Nino Beridze|nino@x.ge]");
    parsed("Friends: ana@x.ge, Nino <nino@x.ge>;, z@x.ge", "[|ana@x.ge] [Nino|nino@x.ge] [|z@x.ge]");
    parsed("undisclosed-recipients:;", "");
    parsed("\"A \\\"quoted\\\" name\" <q@x.ge>", "[A \"quoted\" name|q@x.ge]");
    parsed("ნინო ბერიძე <n@x.ge>; გ@x.ge", "[ნინო ბერიძე|n@x.ge] [|გ@x.ge]");
    parsed("a@x.ge;b@x.ge\nc@x.ge <c@x.ge>", "[|a@x.ge] [b@x.ge c@x.ge|c@x.ge]");
    parsed("<@relay.example:real@x.ge>", "[|real@x.ge]");
    parsed("'Ana' <a@x.ge>", "[Ana|a@x.ge]");
    parsed("Ana (home (old)) <a@x.ge>", "[Ana|a@x.ge]");
    parsed("  ,, ;; ", "");
    parsed("\"unfinished <a@x.ge", "[|unfinished <a@x.ge]");
    parsed("Ana <a@x.ge", "[Ana|a@x.ge]");
    parsed("mailto:a@x.ge", "[|a@x.ge]");
    parsed("(only a comment", "");
    parsed("\"john doe\"@x.ge, Ana <\"a, b\"@x.ge>", "[|\"john doe\"@x.ge] [Ana|\"a, b\"@x.ge]");
    // By hand: a name that looks like an address is a name, and nobody gets the letter for it (656)
    typed("\"nino@old.example\" <nino@x.ge>", "[nino@old.example|nino@x.ge]");
    typed("nino@old.example <nino@x.ge>", "[nino@old.example|nino@x.ge]");
    typed("nino@old.example via Friends <all@x.ge>", "[nino@old.example via Friends|all@x.ge]");
    typed("\"john doe\"@x.ge", "[|\"john doe\"@x.ge]");
    typed("Beridze, Nino <nino@x.ge>", "[Nino Beridze|nino@x.ge]");
    typed("a@x.ge b@x.ge\nc@x.ge\tAna <d@x.ge>\r\n\r\ne@x.ge", "[|a@x.ge] [|b@x.ge] [c@x.ge Ana|d@x.ge] [|e@x.ge]");
    typed("Nino nino@x.ge", "[|nino@x.ge]");
    typed("ana@x.ge and beka", "[|ana@x.ge] [|and beka]");
    typed("not an address", "[|not an address]");
    typed("Ana\nBeka", "[|Ana] [|Beka]");
    typed("nino@x.ge (Nino Beridze)", "[Nino Beridze|nino@x.ge]");
    typed("mailto:a@x.ge; <mailto:b@x.ge>", "[|a@x.ge] [|b@x.ge]");
    // What nobody sees is no part of an address, and a letter to one with it would come back (661)
    typed("nino@x.ge\xC2\xA0", "[|nino@x.ge]");
    typed("\xE2\x80\x8Bnino@x.ge\xEF\xBB\xBF,\xE2\x80\xAF" "b@x.\xC2\xADge", "[|nino@x.ge] [|b@x.ge]");
    typed("a@x.ge\xC2\xA0" "b@x.ge", "[|a@x.ge] [|b@x.ge]");
    there_and_back();
    // What we write, we read
    Addrs a = {0}, back = {0};
    Buf b = {0};
    addr_push(&a, "Beridze, \"N\" (home)", "n@x.ge");
    addr_push(&a, NULL, "z@x.ge");
    addr_push(&a, "Ana", "a@x.ge");
    addrs_format(&a, false, &b);
    CHECK(addrs_parse(b.p, &back) == 3);
    for (int i = 0; i < 3 && i < back.n; i++) { SAME(back.v[i].name, a.v[i].name ? a.v[i].name : ""); SAME(back.v[i].email, a.v[i].email); }
    buf_free(&b); addrs_free(&a); addrs_free(&back);
    static const char *const GOOD[] = {"a@x.ge", "a.b+c@sub.x-y.ge", "\"odd one\"@x.ge", "o'neil@x.ge", "ნინო@ფოსტა.გე", "a@[192.0.2.1]"};
    static const char *const BAD[] = {"", "a", "@x.ge", "a@", "a@x", "a b@x.ge", "a@x..ge", "a@-x.ge", ".a@x.ge", "a.@x.ge", "a@x.ge.", "a@x_y.ge", "a,b@x.ge", "a@x.ge\xC2\xA0", "a@x.ge\xE2\x80\x8B", "\xE2\x80\x8B\x61@x.ge", "a@x\xE2\x81\xA0.ge"};
    for (int i = 0; i < COUNT(GOOD); i++) { checks++; if (!addr_valid(GOOD[i])) { bad++; printf("%s should be valid\n", GOOD[i]); } }
    for (int i = 0; i < COUNT(BAD); i++) { checks++; if (addr_valid(BAD[i])) { bad++; printf("%s should not be valid\n", BAD[i]); } }
    letters_of("Ana Kobakhidze", "x1@post.example", "AK");
    letters_of("ana", "x1@post.example", "A");
    letters_of("ნინო ბერიძე", "x1@post.example", "ნბ");
    letters_of("олена шевчук", "x1@post.example", "ОШ");
    letters_of("élodie de la tour", "x1@post.example", "ÉT");
    letters_of("山田 太郎", "x1@post.example", "山");
    letters_of("Dr. Eka Lomia (Studio)", "x1@post.example", "EL");
    letters_of(NULL, "kvali@post.example", "K");
    letters_of("🎉", "x1@post.example", "?");
    letters_of("Νίκος Παππάς", "x1@post.example", "ΝΠ");
    letters_of("37 Degrees", "x1@post.example", "3D");
    letters_of("", "", "?");
    u32 r = 3;
    for (int i = 0; i < 3000; i++) { // whatever comes
        char s[48];
        int n = 0;
        while (n < 47) { r = r * 1103515245u + 12345u; if (r >> 27 == 0) break; s[n++] = "ab@.<>()\",;: \\\xE1\x83\x90'\n"[(r >> 11) % 19]; }
        s[n] = 0;
        Addrs x = {0};
        addrs_parse(s, &x);
        for (int k = 0; k < x.n; k++) { char l[12]; addr_letters(&x.v[k], l); addr_valid(x.v[k].email); }
        addrs_free(&x);
    }
    // Completion: contacts, and people written to, the frequent and recent ones first
    Addr v[8];
    int n = contact_complete("ni", v, 8);
    CHECK(n >= 1);
    SAME(v[0].email, "nino.beridze@post.example");
    CHECK(contact_complete("lind", v, 8) == 1);
    CHECK(contact_complete("wisn", v, 8) == 1); // Wiśniewski
    CHECK(contact_complete("nino ber", v, 8) == 1);
    CHECK(contact_complete("mariam", v, 8) == 0); // not oneself
    Addrs often = {0}, once = {0};
    addr_push(&often, "Zaza Often", "zaza1@post.example");
    addr_push(&once, "Zaza Once", "zaza2@post.example");
    people_wrote(&once);
    clock_shift = -100 * 86400;
    for (int i = 0; i < 3; i++) people_wrote(&often);
    clock_shift = 0;
    CHECK(contact_complete("zaza", v, 8) == 2);
    SAME(v[0].email, "zaza2@post.example"); // three letters long ago weigh less than one of today
    for (int i = 0; i < 2; i++) people_wrote(&often);
    CHECK(contact_complete("zaza", v, 8) == 2);
    SAME(v[0].email, "zaza1@post.example");
    addrs_free(&often); addrs_free(&once);
    // Who has only written is offered in To, behind the others, and nowhere where friends are told from strangers (880)
    static const struct { const char *name, *email, *list; u32 flags; Role role; } WROTE[] = {
        {"Zaza Wrote", "zaza3@post.example", NULL, 0, ROLE_INBOX}, {"Zaza Spam", "zaza4@post.example", NULL, F_JUNK, ROLE_JUNK}, {"Zaza List", "zaza5@post.example", "<z.example>", 0, ROLE_INBOX}};
    Email *wrote[COUNT(WROTE)];
    for (int i = 0; i < COUNT(WROTE); i++) {
        Email *e = wrote[i] = email_new(1, WROTE[i].email, NULL);
        addr_push(&e->from, WROTE[i].name, WROTE[i].email);
        e->subject = xstrdup("Hello"); e->date = e->sent = time(NULL); e->flags = WROTE[i].flags;
        if (WROTE[i].list) e->list_id = xstrdup(WROTE[i].list);
        vec_push(&e->boxes, box_role(1, WROTE[i].role)->id);
        model_email_ready(e, false);
    }
    CHECK(contact_complete("zaza", v, 8) == 2 && !people_known("zaza3@post.example"));
    CHECK(contact_complete_to("zaza", v, 8) == 3);
    SAME(v[2].email, "zaza3@post.example"); // not from the spam, not from a list
    act_junk(&wrote[0]->id, 1, true);
    CHECK(contact_complete_to("zaza", v, 8) == 2); // nor what was put there later
    char undone[80];
    act_undo(undone, sizeof undone);
    CHECK(contact_complete_to("zaza", v, 8) == 3);
    for (int i = 0; i < COUNT(WROTE); i++) email_drop(wrote[i]);
    SAME(person_name("nino.beridze@post.example", "N."), "Nino Beridze");
    SAME(person_name("NINO.beridze@Post.example", NULL), "Nino Beridze");
    SAME(person_name("nobody@post.example", NULL), "nobody@post.example");
}

// ── Calendar ────────────────────────────────────────────────────
static int count_of(const char *title, i64 from, i64 to) {
    static Occurrence o[2000];
    int n = cal_range(from, to, o, COUNT(o)), k = 0;
    for (int i = 0; i < n; i++) { k += str_eq(event_get(o[i].event)->title, title); if (i) CHECK(o[i - 1].start <= o[i].start); }
    return k;
}
static void calendar(void) {
    i64 now = clock_now(), day = 86400, from = now - 30 * day, to = now + 60 * day;
    int plain_n = count_of("Bouldering with Nino", from, to);
    CHECK(plain_n >= 11 && plain_n <= 13);
    CHECK(count_of("Monday plan, with breakfast", from, to) == 1);
    i64 one = nth("Bouldering with Nino", 1);
    event_delete(event_by("Bouldering with Nino"), 1, one);
    CHECK(count_of("Bouldering with Nino", from, to) == plain_n - 1 && count_of("Bouldering with Nino", one - 60, one + 60) == 0);
    act_undo(NULL, 0);
    event_delete(event_by("Bouldering with Nino"), 2, one);
    CHECK(count_of("Bouldering with Nino", one, to) == 0 && count_of("Bouldering with Nino", from, one) > 3);
    act_undo(NULL, 0);
    CalEvent *e = event_copy(event_get(event_by("Bouldering with Nino")));
    i64 len = e->end - e->start;
    e->start = one + 3600; e->end = e->start + len;
    set_str(&e->title, "Bouldering, later");
    int later = event_save(e, 2, one);
    CHECK(later != e->id && count_of("Bouldering, later", from, to) + count_of("Bouldering with Nino", from, to) == plain_n && count_of("Bouldering, later", from, one) == 0);
    event_free(e);
    act_undo(NULL, 0);
    // A rule in several lines, cut in two: every line ends, single dates are shared out
    i64 begin = time_parse_iso("2026-03-02T10:00:00Z");
    int more = event_save(&(CalEvent){.title = "Lines", .start = begin, .end = begin + 3600, .zone = "UTC", .rrule = "FREQ=WEEKLY;COUNT=6\nRDATE:20260304T100000Z,20260325T100000Z"}, 0, 0);
    CHECK(count_of("Lines", begin - 1, begin + 90 * day) == 8);
    event_delete(more, 2, begin + 14 * day);
    CHECK(count_of("Lines", begin - 1, begin + 90 * day) == 3);
    SAME(event_get(more)->rrule, "FREQ=WEEKLY;UNTIL=20260316T095959Z\nRDATE:20260304T100000Z");
    act_undo(NULL, 0); act_undo(NULL, 0);
    // All days are the days of the calendar, whatever the zone
    CalEvent *rent = event_get(event_by("Rent"));
    CHECK(rent->all_day && rent->start % day == 0 && rent->end - rent->start == day);
    cal_get(cal_at(1)->id)->visible = false;
    model_changed(CH_CALENDAR);
    model_calendar(2, "demo-cal-work");
    CHECK(count_of("Desk crit", from, to) == 0);
    cal_at(1)->visible = true;
    model_calendar(2, "demo-cal-work");
    CHECK(count_of("Desk crit", from, to) > 0);
    e = event_get(event_by("Dinner at Nino's"));
    // The week of the demo goes with the days, and on some something else is at that hour. At a time where nothing is, exactly
    CHECK(event_conflicts(e->start, e->end, 0) == event_conflicts(e->start, e->end, e->id) + 1);
    // At three in the night of a day far off, as the clock on the wall says it: counted in hours from now it fell on the Monday plan at some times of some days
    struct tm night;
    localtime_r(&(time_t){from + 500 * day}, &night);
    night.tm_hour = 3, night.tm_min = night.tm_sec = 0, night.tm_isdst = -1;
    const i64 free_at = mktime(&night);
    CHECK(event_conflicts(free_at, free_at + 3600, 0) == 0);
    int alone = event_save(&(CalEvent){.title = "Alone", .start = free_at, .end = free_at + 3600, .calendar = e->calendar, .busy = true, .zone = "Asia/Tbilisi"}, 0, 0);
    CHECK(alone && event_conflicts(free_at, free_at + 3600, 0) == 1 && event_conflicts(free_at, free_at + 3600, alone) == 0 && event_conflicts(free_at + 3600, free_at + 4200, 0) == 0);
    act_undo(NULL, 0);
    e = event_get(event_by("Dinner at Nino's"));
    // The invitation
    CalEvent inv;
    char method[16];
    int id = find("Invitation: Rustavi Works, first look");
    CHECK(event_from_email(id, &inv, method) == 1);
    SAME(method, "REQUEST");
    SAME(inv.title, "Rustavi Works: first look");
    SAME(inv.place, "Rustavi, gate 4");
    CHECK(inv.guests.n == 3 && inv.end - inv.start == 3600 && !inv.id && inv.calendar);
    int saved = event_save(&inv, 0, 0);
    ops_clear();
    event_answer(saved, 1, "With boots");
    CHECK(event_get(saved)->my_status == 1 && event_find_uid(inv.uid) == saved);
    bool told = false;
    for (int i = 0; i < event_get(saved)->guests.n; i++) told |= str_eq(event_get(saved)->guests.v[i].email, "mariam@kvali.example") && event_get(saved)->guests.v[i].status == 1;
    CHECK(told);
    event_free(event_copy(&inv));
    CalEvent *own = xmalloc(sizeof *own);
    *own = inv;
    event_free(own);
    CHECK(event_from_email(id, &inv, method) == 1 && inv.id == saved && inv.my_status == 1);
    own = xmalloc(sizeof *own);
    *own = inv;
    event_free(own);
    CHECK(event_from_email(find("Bookshelf"), &inv, method) == 0);
}

// ── Files ───────────────────────────────────────────────────────
#define CARD(x) "BEGIN:VCARD\r\nVERSION:4.0\r\n" x "END:VCARD\r\n"
static u64 people_as_they_are(void) { u64 h = 0; for (int i = 0; i < contact_count(); i++) h += hash_bytes(&(Contact *){contact_at(i)}, sizeof(Contact *), 3); return h; } // each change makes a new one
static bool brings(const char *cards, int fresh, int known, int count, const char *undo) { // undo: what the action is called, NULL: nothing was done
    char err[256], what[200] = "";
    int f, k;
    u64 as = people_as_they_are();
    bool ok = contacts_import_text(cards, strlen(cards), err);
    contacts_imported(&f, &k);
    ok &= f == fresh && k == known && contact_count() == count;
    if (undo) ok &= act_undo(what, sizeof what) && str_eq(what, undo) && contact_count() == count - fresh - (fresh == 6) && act_redo(NULL, 0) && contact_count() == count; // the six came with a group
    else ok &= people_as_they_are() == as;
    if (!ok) printf("fresh %d, known %d, %d contacts, undo \"%s\": wanted %d, %d, %d, \"%s\"\n", f, k, contact_count(), what, fresh, known, count, undo ? undo : "nothing");
    return ok;
}
static void imported_twice(void) { // the same file again brings nothing; people without an address are known too, but nobody is taken for somebody else (376)
    static const char FILE_[] = CARD("FN:Ilia Kiln\r\nEMAIL:ilia@kiln.example\r\nUID:u1\r\n") CARD("FN:Potters & Sons\r\nORG:Potters & Sons\r\nTEL:+995 32 2 11 22 33\r\n") CARD("FN:Bare Name\r\nUID:u3\r\n")
        CARD("FN:Office One\r\nTEL:+995 32 2 44 55 66\r\nBDAY:19800102\r\n") CARD("FN:Tamta Loom\r\nEMAIL:two@share.example\r\n") CARD("FN:Vano Loom\r\nEMAIL:VANO@loom.example\r\nEMAIL:two@share.example\r\n")
        CARD("KIND:group\r\nFN:Choir\r\nMEMBER:u1\r\n");
    int n = contact_count();
    CHECK(brings(FILE_, 6, 0, n + 7, "Imported 6 contacts"));
    CHECK(brings(FILE_, 0, 6, n + 7, NULL));
    // Known by the same number written otherwise, and in other letters; something new is a change, and called what it is
    CHECK(brings(CARD("FN:potters  &  SONS\r\nORG:Potters & Sons\r\nTEL:032 211 22 33\r\n"), 0, 1, n + 7, NULL));
    CHECK(brings(CARD("FN:Bare Name\r\nNOTE:met at the fair\r\n"), 0, 1, n + 7, "Updated 1 contact"));
    CHECK(brings(CARD("FN:Bare Name\r\nNOTE:a second note\r\n") CARD("FN:Office One\r\nTEL:+995322445566\r\nTITLE:Clerk\r\n") CARD("FN:Office One\r\nTEL:+995322445566\r\nNICKNAME:Oo\r\n"), 0, 2, n + 7, "Updated 2 contacts"));
    CHECK(act_undo(NULL, 0) && act_undo(NULL, 0) && contact_count() == n + 7);
    // Not the same: a number alone, a name alone beside an address or a number that is not known, another company, another birthday
    CHECK(brings(CARD("FN:Office Two\r\nTEL:+995 32 2 44 55 66\r\n"), 1, 0, n + 8, "Imported 1 contact"));
    CHECK(brings(CARD("FN:Bare Name\r\nTEL:+995 599 00 00 01\r\n"), 1, 0, n + 9, "Imported 1 contact"));
    CHECK(brings(CARD("FN:Bare Name\r\nEMAIL:bare@name.example\r\n"), 1, 0, n + 10, "Imported 1 contact"));
    CHECK(brings(CARD("FN:Bare Name\r\nORG:Elsewhere\r\n"), 1, 0, n + 11, "Imported 1 contact"));
    CHECK(brings(CARD("FN:Office One\r\nTEL:+995 32 2 44 55 66\r\nBDAY:19910304\r\n"), 1, 0, n + 12, "Imported 1 contact"));
    for (int i = 0; i < 5; i++) act_undo(NULL, 0);
    // One of two in a file is new; twice in it is once; a group gains whom it lacks
    CHECK(contact_count() == n + 7);
    CHECK(brings(CARD("FN:Ilia Kiln\r\nEMAIL:ilia@kiln.example\r\n") CARD("FN:New One\r\nUID:u9\r\n") CARD("FN:New One\r\nNOTE:again\r\n"), 1, 1, n + 8, "Imported 1 contact"));
    CHECK(brings(CARD("KIND:group\r\nFN:choir\r\nMEMBER:u1\r\nMEMBER:u9\r\n") CARD("FN:New One\r\nUID:u9\r\n") CARD("FN:Ilia Kiln\r\nEMAIL:ilia@kiln.example\r\nUID:u1\r\n"), 0, 2, n + 8, "Imported groups of contacts"));
    int choirs = 0;
    for (int i = 0; i < contact_count(); i++) if (str_eq(contact_at(i)->name, "Choir")) { choirs++; CHECK(contact_at(i)->members.n == 2); }
    CHECK(choirs == 1);
    for (int i = 0; i < 3; i++) act_undo(NULL, 0);
    CHECK(contact_count() == n);
    // Many at once, and once more
    Buf b = {0};
    enum { MANY = 5000 };
    for (int i = 0; i < MANY; i++) if (i % 2) buf_fmt(&b, CARD("FN:Person %d\r\nEMAIL:p%d@many.example\r\n"), i, i); else buf_fmt(&b, CARD("FN:Person\r\nTEL:+995 599 %06d\r\n"), i);
    double t = now_s();
    CHECK(brings(b.p, MANY, 0, n + MANY, "Imported 5000 contacts"));
    double one = now_s() - t;
    CHECK(brings(b.p, 0, MANY, n + MANY, NULL));
    if (getenv("TIMES")) printf("5000 contacts: %.2f s, again: %.2f s\n", one, now_s() - t - one);
    act_undo(NULL, 0);
    CHECK(contact_count() == n);
    buf_free(&b);
}
// A card with what other programs write and Fosta does not show. What goes to the server is said by its path, and nothing else is touched (730, 736, 738)
static const char CARD_[] = "{\"@type\":\"Card\",\"version\":\"1.0\",\"id\":\"c1\",\"uid\":\"u1\",\"addressBookIds\":{\"b\":true},\"name\":{\"components\":[{\"kind\":\"given\",\"value\":\"Nino\"},{\"kind\":\"surname\",\"value\":\"Beridze\"}],\"isOrdered\":true,\"full\":\"Nino Beridze\"},"
    "\"nicknames\":{\"n1\":{\"name\":\"Nini\"},\"n2\":{\"name\":\"Nina\"}},\"organizations\":{\"o1\":{\"name\":\"Post\",\"units\":[{\"name\":\"Letters\"}]},\"o2\":{\"name\":\"Choir\"}},\"emails\":{\"e1\":{\"address\":\"a@x.ge\",\"contexts\":{\"work\":true},\"pref\":1}},"
    "\"phones\":{\"p/1\":{\"number\":\"tel:+995599123456\",\"features\":{\"mobile\":true,\"text\":true},\"pref\":1},\"p2\":{\"number\":\"+995322112233\"}},\"addresses\":{\"a1\":{\"components\":[{\"kind\":\"name\",\"value\":\"Rustaveli Ave\"},{\"kind\":\"number\",\"value\":\"12\"},"
    "{\"kind\":\"locality\",\"value\":\"Tbilisi\"}],\"countryCode\":\"GE\"}},\"links\":{\"l1\":{\"uri\":\"https://x.ge\"}},\"onlineServices\":{\"s1\":{\"service\":\"XMPP\",\"uri\":\"xmpp:n@x.ge\",\"user\":\"@n\"}},\"notes\":{\"n1\":{\"note\":\"first\"},\"n2\":{\"note\":\"second\"}},"
    "\"keywords\":{\"family\":true},\"anniversaries\":{\"k1\":{\"kind\":\"birth\",\"date\":{\"year\":1990,\"month\":5,\"day\":24}},\"k2\":{\"kind\":\"wedding\",\"date\":{\"year\":2015,\"month\":6,\"day\":7}}},\"relatedTo\":{\"u9\":{\"relation\":{\"spouse\":true}}}}";
static const char *card_now;
static char *the_card(const char *kind, const char *jid) { return str_eq(kind, "ContactCard") && str_eq(jid, "c1") ? xstrdup(card_now) : NULL; }
static int contact_count_of(const char *name) { int n = 0; for (int i = 0; i < contact_count(); i++) n += str_eq(contact_at(i)->name, name); return n; }
static Contact *from_server(const char *json) {
    static Arena a;
    ContactPhoto photo;
    Contact *c = model_contact(1, "c1");
    jmap_contact_from_json(json_parse(&a, json, strlen(json)), c, &photo);
    card_now = json;
    touch(CH_CONTACTS);
    return c;
}
static const char *put_now(void) { const Op *o = op_last(OP_PUT); return o ? o->json : "nothing"; }
static Image *plain(u32 colour) { Image *im = image_new(8, 8); for (int i = 0; i < 64; i++) im->px[i] = 0xFF000000 | colour; im->opaque = true; return im; }
static void photo_given(Contact *c, u32 colour) { if (c->photo) image_free(c->photo); c->photo = colour ? plain(colour) : NULL; c->photo_there = colour != 0; } // by another computer
static void undone_beside(void) { // while another computer has been at the same contacts
    // One that is gone there stays gone, and it is said (869)
    Contact *c = from_server(CARD_), t = *c;
    t.company = "Kvali"; contact_save(&t);
    CHECK(!act_lost(true).people && !act_lost(true).all);
    model_contact_gone(1, "c1");
    ops_clear();
    int count = contact_count();
    NotBack lost = act_lost(true);
    CHECK(lost.people == 1 && !lost.groups && lost.all && act_undo(NULL, 0) && contact_count() == count && !ops.n);
    lost = act_lost(false);
    CHECK(lost.people == 1 && lost.all && act_redo(NULL, 0) && contact_count() == count && !ops.n);
    // A name with its parts, as a telephone writes it: the server puts the parts and their order anew, and Undo has to know the name all the same (1023)
    static const char *const IS = "{\"id\":\"c1\",\"uid\":\"u1\",\"name\":{\"full\":\"Nino Beridze\",\"components\":[{\"kind\":\"surname\",\"value\":\"Beridze\"},{\"kind\":\"given\",\"value\":\"Nino\"}],\"isOrdered\":true}}",
        *const THEN[] = {"{\"id\":\"c1\",\"uid\":\"u1\",\"name\":{\"full\":\"Somebody Else\"}}", "{\"id\":\"c1\",\"uid\":\"u1\",\"name\":{\"full\":\"Somebody Else\",\"components\":[{\"kind\":\"given\",\"value\":\"Somebody Else\"}],\"isOrdered\":true}}",
                         "{\"id\":\"c1\",\"uid\":\"u1\",\"name\":{\"full\":\"A third one\"}}"};
    object_there = the_card;
    for (int i = 0; i < COUNT(THEN); i++) {
        t = *from_server(IS), t.name = "Somebody Else", contact_save(&t);
        CHECK(!strstr(put_now(), "isOrdered\":true") && strstr(put_now(), "\"name/isOrdered\":null"));
        from_server(THEN[i]);
        CHECK(act_undo(NULL, 0) && str_eq(contact_get(t.id)->name, i < 2 ? "Nino Beridze" : "A third one"));
    }
    act_reset(); ops_clear(); count = contact_count(); object_there = NULL;
    // A group too: who was in it comes back, and the group does not
    c = from_server(CARD_);
    Contact *g = model_contact(1, "g1");
    set_str(&g->name, "Choir"), g->is_group = true, vec_push(&g->members, c->id);
    const int id = c->id;
    contact_delete(id);
    lost = act_lost(true);
    CHECK(!g->members.n || g != contact_get(g->id)); CHECK(!lost.people && !lost.groups && !lost.all);
    model_contact_gone(1, "g1");
    lost = act_lost(true);
    CHECK(!lost.people && lost.groups == 1 && !lost.all);
    ops_clear();
    CHECK(act_undo(NULL, 0) && contact_get(id) && ops.n == 1 && !contact_count_of("Choir"));
    // Changed and then deleted in one action: it comes back, and nothing is said to be lost
    c = from_server(CARD_);
    act_group_begin();
    t = *c, t.favorite = !c->favorite, contact_save(&t);
    contact_delete(t.id);
    act_group_end("Both");
    lost = act_lost(true);
    CHECK(!lost.people && !lost.all && act_undo(NULL, 0) && contact_get(t.id) && !act_lost(false).people);
    // The photo: Undo takes back the one that was chosen here. One that was chosen or taken away there since stays, and what the server has made of ours is ours (870)
    static const struct { u32 was, mine, theirs, then; bool order; } P[] = {{0x204060, 0xC01010, 0xC01010, 0x204060, true}, {0x204060, 0xC01010, 0xC01412, 0x204060, true}, {0x204060, 0xC01010, 0x10C010, 0x10C010, false}, {0x204060, 0xC01010, 0, 0, false},
        {0, 0xC01010, 0xC01010, 0, true}, {0x204060, 0, 0, 0x204060, true}, {0x204060, 0, 0x10C010, 0x10C010, false}};
    for (int i = 0; i < COUNT(P); i++) {
        c = from_server(CARD_);
        photo_given(c, P[i].was);
        Image *im = P[i].mine ? plain(P[i].mine) : NULL;
        t = *c, t.photo = im, contact_save(&t);
        c = from_server(CARD_);
        if (P[i].theirs != P[i].mine) photo_given(c, P[i].theirs);
        ops_clear();
        CHECK(act_undo(NULL, 0));
        c = from_server(CARD_);
        CHECK(P[i].then ? c->photo && (((const Image *)c->photo)->px[0] & 0xFFFFFF) == P[i].then : !c->photo);
        CHECK(ops.n == P[i].order);
        if (im) image_free(im);
    }
    // One that had not come yet when it was replaced is not known here: the new one is not taken away for nothing
    c = from_server(CARD_);
    photo_given(c, 0), c->photo_there = true;
    Image *im = plain(0xC01010);
    t = *c, t.photo = im, contact_save(&t);
    ops_clear();
    CHECK(act_undo(NULL, 0) && !ops.n && contact_get(c->id)->photo);
    image_free(im);
    photo_given(from_server(CARD_), 0);
    act_reset();
    ops_clear();
}
// Contacts go out into a file with all that their server has of them, and come into an empty account as they were
static const char *const MOVING[] = {"c1", WHOLE_CARD, "c2", "{\"@type\":\"Card\",\"version\":\"1.0\",\"uid\":\"urn:uuid:f81d4fae-7dec-11d0-a765-00a0c91e6bf6\",\"name\":{\"full\":\"Gio Beridze\"},\"emails\":{\"1\":{\"@type\":\"EmailAddress\",\"address\":\"gio@x.example\"}},\"media\":{\"m\":{\"kind\":\"photo\",\"blobId\":\"B9\"},\"photo\":{\"kind\":\"photo\",\"uri\":\"https://x.example/gio.jpg\"}}}",
    "c3", "{\"uid\":\"g-1\",\"kind\":\"group\",\"name\":{\"full\":\"Choir\"},\"notes\":{\"n\":{\"note\":\"on Mondays\"},\"m\":{\"note\":\"bring tea\"}},\"links\":{\"z\":{\"uri\":\"https://choir.example\",\"label\":\"Songs\"}},\"members\":{\"urn:uuid:03a0e51f-d1aa-4385-8a53-e29025acd8af\":true,\"urn:uuid:f81d4fae-7dec-11d0-a765-00a0c91e6bf6\":true}}"};
static char *moving(const char *kind, const char *jid) { for (int i = 0; i < COUNT(MOVING); i += 2) if (str_eq(kind, "ContactCard") && str_eq(jid, MOVING[i])) return xstrdup(MOVING[i + 1]); return NULL; }
static void moving_in(void) {
    static Arena a;
    Contact *c[3];
    ContactPhoto photo;
    mail_shutdown(); mail_init(false); model_account(1, "me@post.example");
    for (int i = 0; i < 3; i++) jmap_contact_from_json(json_parse(&a, MOVING[2 * i + 1], strlen(MOVING[2 * i + 1])), c[i] = model_contact(1, MOVING[2 * i]), &photo);
    vec_push(&c[2]->members, c[0]->id), vec_push(&c[2]->members, c[1]->id);
    photo_given(c[1], 0x3366CC);
    touch(CH_CONTACTS);
    object_there = moving;
}
// It was moved here without a line, and the program was started again: nobody but its order has the whole of it. Moved on into a third account it keeps its uid, and what is not shown here
#define CARD_COMES "{\"@type\":\"Card\",\"version\":\"1.0\",\"uid\":\"goes-1\",\"kind\":\"individual\",\"name\":{\"full\":\"Goes On\"},\"x.example:hidden\":\"stays\"}"
#define EVENT_COMES "{\"@type\":\"Event\",\"uid\":\"goes-2\",\"title\":\"Goes on\",\"start\":\"2031-03-03T10:00:00\",\"timeZone\":\"Asia/Tbilisi\",\"duration\":\"PT1H\",\"x.example:hidden\":\"stays\"}"
static char *waiting_there(const char *kind, const char *jid) { return str_eq(jid, "#77") ? xstrdup(str_eq(kind, "ContactCard") ? CARD_COMES : EVENT_COMES) : NULL; }
static void goes_on_after_a_start(void) {
    Arena a = {0};
    ContactPhoto photo;
    mail_shutdown(); mail_init(false);
    model_account(1, "me@post.example"); model_account(2, "other@post.example");
    Contact *c = model_contact(1, "#77");
    jmap_contact_from_json(json_parse(&a, CARD_COMES, strlen(CARD_COMES)), c, &photo);
    for (int i = 1; i < 3; i++) { Calendar *k = model_calendar(i, "k"); set_str(&k->name, "Calendar"); k->visible = true; }
    CalEvent *e = model_event(1, "#77");
    e->calendar = model_calendar(1, "k")->id;
    CHECK(jmap_event_from_json(json_parse(&a, EVENT_COMES, strlen(EVENT_COMES)), e, NULL, NULL));
    touch(CH_CONTACTS | CH_CALENDAR);
    object_there = waiting_there;
    ops_clear();
    Contact t = *c;
    t.account = 2;
    contact_save(&t);
    CalEvent *v = event_copy(event_get(e->id));
    v->calendar = model_calendar(2, "k")->id;
    event_save(v, 0, 0);
    event_free(v);
    int all_of_it = 0;
    for (int i = 0; i < ops.n; i++) if (ops.v[i]->type == OP_PUT && ops.v[i]->account == 2 && str_eq(ops.v[i]->from_jid, "#77")) {
        const Json *j = json_parse(&a, ops.v[i]->json, strlen(ops.v[i]->json));
        all_of_it += str_eq(json_str(j, "x.example:hidden"), "stays") && (str_eq(json_str(j, "uid"), "goes-1") || str_eq(json_str(j, "uid"), "goes-2"));
    }
    CHECK(all_of_it == 2);
    object_there = NULL;
    arena_free(&a);
    act_reset(); ops_clear();
    mail_shutdown(); mail_init(false); model_account(1, "me@post.example");
}
static void whole_cards(void) {
    char err[256] = "", path[300];
    Buf file = {0}, why = {0};
    Arena a = {0};
    snprintf(path, sizeof path, "%s/whole.vcf", getenv("HOME"));
    moving_in();
    CHECK(contacts_to(path, err)); SAME(err, ""); // the one that is shown goes along, and the other one lies on the web
    CHECK(read_file(path, &file));
    // Where everybody is, the file has nothing new
    ops_clear();
    CHECK(brings(file.p, 0, 2, 3, NULL) && !ops.n);
    // Into an empty account
    for (int turn = 0; turn < 2; turn++) {
        mail_shutdown(); mail_init(false); model_account(1, "me@post.example"); object_there = NULL; ops_clear();
        ContactFile f;
        contacts_read_text(file.p, file.n, &f);
        if (!turn) CHECK(contacts_import_read(&f, err)); else { CHECK(f.n == 3); contacts_import_into(1); CHECK(contacts_import_read(&f, err)); contacts_import_into(0); }
        CHECK(contact_count() == 3);
        const Json *is[3] = {0};
        for (int i = 0; i < ops.n; i++) if (ops.v[i]->type == OP_PUT) { const Json *j = json_parse(&a, ops.v[i]->json, strlen(ops.v[i]->json)); const char *n = json_str(json_get(j, "name"), "full"); is[str_eq(n, "Gio Beridze") ? 1 : str_eq(n, "Choir") ? 2 : 0] = j; }
        for (int i = 0; i < 3; i++) {
            Json *was = json_parse(&a, MOVING[2 * i + 1], strlen(MOVING[2 * i + 1]));
            if (i == 1) { // his photo is a file here, before what there is besides
                Json *media = json_get(is[1], "media"), *theirs = json_get(was, "media");
                CHECK(media && media->len == 2 && str_starts(json_str(media->child, "uri"), "data:image/") && str_eq(json_str(media->child->next, "uri"), "https://x.example/gio.jpg"));
                if (media) media->type = theirs->type = J_NULL;
            }
            if (!i && is[1]) json_get(was, "relatedTo")->child->key = json_str(is[1], "uid"); // her husband is who he is here
            why.n = 0;
            CHECK(is[i] && !str_eq(json_str(is[i], "uid"), json_str(was, "uid")));
            CHECK((is[i] && as_said(was, is[i], 0, &why)) || (printf("    %s\n", why.p), false));
        }
        CHECK(is[2] && is[0] && is[1] && json_get(is[2], "members")->len == 2 && json_get(json_get(is[2], "members"), json_str(is[0], "uid")) && json_get(json_get(is[2], "members"), json_str(is[1], "uid")));
        for (int i = 0; i < contact_count(); i++) { const Contact *c = contact_at(i); if (str_starts(c->name, "Dr.")) { SAME(c->company, "Post, Ltd; Tbilisi"); SAME(c->notes, "one\ntwo, three;"); CHECK(c->emails.n == 2 && c->birthday == 19900524 && c->favorite); } if (c->is_group) CHECK(c->members.n == 2); }
        CHECK(act_undo(NULL, 0) && !contact_count() && act_redo(NULL, 0) && contact_count() == 3);
        // Once more, and nothing comes
        const int n = ops.n;
        CHECK(brings(file.p, 0, 2, 3, NULL) && ops.n == n);
    }
    // Where she is known already, with less: what is not shown comes to her too, once, and goes with Undo
    mail_shutdown(); mail_init(false); model_account(1, "me@post.example"); ops_clear();
    CHECK(brings(CARD("FN:Dr. Nino Maria Beridze\r\nEMAIL:home@x.example\r\nNOTE:mine\r\n"), 1, 0, 1, "Imported 1 contact"));
    CHECK(contacts_import_text(file.p, file.n, err) && contact_count() == 3);
    const Contact *she = contact_by_email("home@x.example");
    CHECK(she && she->card && strstr(she->card, "Only a department") && strstr(she->card, "\"wedding\"") && strstr(she->card, "a second one") && strstr(she->card, "example.com:extra") && str_starts(she->notes, "mine"));
    const int ops_then = ops.n;
    CHECK(contacts_import_text(file.p, file.n, err) && ops.n == ops_then);
    CHECK(act_undo(NULL, 0) && contact_count() == 1 && !strstr(contact_at(0)->card, "wedding"));
    unlink(path);
    object_there = NULL;
    mail_shutdown(); mail_init(false); model_account(1, "me@post.example"); ops_clear();
    arena_free(&a), buf_free(&file), buf_free(&why);
}
// Written out of one account, changed there, and read into another one that is named: he is not there twice. Where the file is the newer one, or nobody says when, he comes
static const char *since_card;
static char *since_there(const char *kind, const char *jid) { return str_eq(kind, "uid") ? str_eq(jid, "urn:uuid:u-9") ? xstrdup("c9") : NULL : str_eq(kind, "ContactCard") && str_eq(jid, "c9") ? xstrdup(since_card) : NULL; }
static void changed_since(void) {
    enum { CHANGED, RENAMED, NOT_CHANGED_BUT_LESS, NEWER_FILE, NO_TIME, WAYS };
    static const char *const NOW[] = {
        "{\"uid\":\"urn:uuid:u-9\",\"updated\":\"2026-05-02T10:00:00Z\",\"name\":{\"full\":\"Eka Kiln\"},\"phones\":{\"p\":{\"number\":\"+995599000000\"}}}",
        "{\"uid\":\"urn:uuid:u-9\",\"updated\":\"2026-05-02T10:00:00Z\",\"name\":{\"full\":\"Eka Loom\"},\"phones\":{\"p\":{\"number\":\"+995599123456\"}}}",
        "{\"uid\":\"urn:uuid:u-9\",\"updated\":\"2026-05-01T10:00:00Z\",\"name\":{\"full\":\"Eka Kiln\"},\"phones\":{\"p\":{\"number\":\"+995599000000\"}}}",
        "{\"uid\":\"urn:uuid:u-9\",\"updated\":\"2026-04-01T10:00:00Z\",\"name\":{\"full\":\"Eka Kiln\"},\"phones\":{\"p\":{\"number\":\"+995599000000\"}}}",
        "{\"uid\":\"urn:uuid:u-9\",\"name\":{\"full\":\"Eka Kiln\"},\"phones\":{\"p\":{\"number\":\"+995599000000\"}}}"};
    for (int way = 0; way < WAYS; way++) for (int version = 30; version <= 40; version += 10) {
        mail_shutdown(); mail_init(false); model_account(1, "me@post.example"); model_account(2, "work@post.example"); ops_clear();
        Contact was = {.name = (char *)"Eka Kiln", .card = (char *)"{\"uid\":\"urn:uuid:u-9\",\"updated\":\"2026-05-01T10:00:00Z\",\"name\":{\"full\":\"Eka Kiln\"},\"phones\":{\"p\":{\"number\":\"+995599123456\"}},\"notes\":{\"n\":{\"note\":\"old words\"}}}"};
        Buf file = {0};
        Arena a = {0};
        ContactPhoto photo;
        char err[256];
        vcard_write_version(&(const Contact *){&was}, 1, version, &file);
        since_card = NOW[way], object_there = since_there;
        jmap_contact_from_json(json_parse(&a, NOW[way], strlen(NOW[way])), model_contact(2, "c9"), &photo);
        touch(CH_CONTACTS);
        contacts_import_into(1);
        int fresh, known;
        CHECK(contacts_import_text(file.p, file.n, err));
        contacts_import_into(0);
        contacts_imported(&fresh, &known);
        const bool comes = way > RENAMED;
        CHECK((contact_count() == 1 + comes && fresh == comes && known == !comes && !ops.n == !comes) || (printf("    changed since, %d, %d: %d contacts, %d new, %d known, %d orders\n", way, version, contact_count(), fresh, known, ops.n), false));
        arena_free(&a), buf_free(&file);
    }
    object_there = NULL;
    mail_shutdown(); mail_init(false); model_account(1, "me@post.example"); ops_clear();
}
// A file of a stranger: what it may not say for a server, what ended the program, and what was shown of such a file before
static void strange_cards(void) {
    Arena a = {0};
    char err[256];
    Buf b = {0};
    #define ALONE(x) do { mail_shutdown(); mail_init(false); model_account(1, "me@post.example"); ops_clear(); object_there = NULL; CHECK(contacts_import_text(x, strlen(x), err)); } while (0)
    #define GOES() json_parse(&a, op_last(OP_PUT)->json, strlen(op_last(OP_PUT)->json))
    ALONE(CARD("FN:Eka\r\nJSPROP;JSPTR=\"\":1\r\nJSPROP;JSPTR=\"/\":1\r\nJSPROP;JSPTR=\"notes/\":{\"note\":\"n\"}\r\n")); // an entry without a name
    SAME(contact_at(0)->notes, "n");
    ALONE(CARD("FN:Eka\r\nEMAIL;PROP-ID=e1:e@x.example\r\nJSPROP;JSPTR=\"addressBookIds~1b9\":true\r\nJSPROP;JSPTR=\"id\":\"c1\"\r\nJSPROP;JSPTR=\"emails\":5\r\nJSPROP;JSPTR=\"media/p\":{\"kind\":\"photo\"\\,\"blobId\":\"G1\"}\r\n"
        "JSPROP;JSPTR=\"media/q\":{\"kind\":\"photo\"\\,\"blobId\":\"G2\"\\,\"uri\":\"https://x.example/p.jpg\"}\r\n"));
    const Json *j = GOES();
    CHECK(!json_get(j, "addressBookIds/b9") && !json_get(j, "id") && !strstr(op_last(OP_PUT)->json, "blobId") && !contact_at(0)->photo_there);
    CHECK(str_eq(json_str(json_path(j, "media/q"), "uri"), "https://x.example/p.jpg") && !json_path(j, "media/p"));
    CHECK(contact_at(0)->emails.n == 1);
    // So deep that no answer with it could be read again
    buf_str(&b, "BEGIN:VCARD\r\nVERSION:4.0\r\nFN:Eka\r\nJSPROP;JSPTR=x:"); for (int i = 0; i < 253; i++) buf_ch(&b, '['); for (int i = 0; i < 253; i++) buf_ch(&b, ']'); buf_str(&b, "\r\nEND:VCARD\r\n");
    ALONE(b.p);
    b.n = 0, buf_fmt(&b, "[[[[[[%s]]]]]]", op_last(OP_PUT)->json);
    CHECK(json_parse(&a, b.p, b.n));
    // Lines that only other programs write are seen, as in any other file
    ALONE(CARD("FN:Eka\r\nEMAIL;PROP-ID=e1:e@x.example\r\nTEL;TYPE=boat:1\r\nTEL;TYPE=voice:2\r\nX-NICKNAME:Eko\r\nX-SKYPE:eka.s\r\nX-SOCIALPROFILE;TYPE=twitter:https://t.example/eka\r\n"));
    const Contact *c = contact_at(0);
    CHECK(c->phones.n == 2 && str_eq(c->phones.v[0].label, "boat") && !*c->phones.v[1].label && c->links.n == 2);
    SAME(c->nickname, "Eko");
    ALONE(CARD("FN:Eka\r\nEMAIL;PROP-ID=e1:e@x.example\r\nX-SOCIALPROFILE;TYPE=twitter;X-USER=eka:https://t.example/42\r\n"));
    CHECK(strstr(op_last(OP_PUT)->json, "\"user\":\"eka\"") && strstr(op_last(OP_PUT)->json, "https://t.example/42")); // his name there stands in no other place
    ALONE(CARD("FN:Eka\r\nEMAIL;PROP-ID=e1:e@x.example\r\nTEL;TYPE=boat:1\r\nTEL;TYPE=voice:2\r\nX-NICKNAME:Eko\r\nX-SKYPE:eka.s\r\nX-SOCIALPROFILE;TYPE=twitter:https://t.example/eka\r\n"));
    c = contact_at(0);
    for (int i = 0; i < c->links.n; i++) SAME(c->links.v[i].label, str_eq(c->links.v[i].value, "eka.s") ? "Skype" : "twitter");
    // And in a card that says nothing of this kind besides: what he is called there goes to the server and comes out again, and once more nothing comes
    for (int version = 30; version <= 40; version += 10) {
        static const char user[] = CARD("FN:Eka\r\nEMAIL:e@x.example\r\nX-SOCIALPROFILE;TYPE=twitter;X-USER=eka:https://t.example/42\r\nURL:https://eka.example\r\n");
        ALONE(user);
        CHECK(contact_count() == 1 && contact_at(0)->links.n == 2 && contact_at(0)->emails.n == 1);
        const Json *j_ = GOES();
        CHECK(str_eq(json_str(json_path(j_, "onlineServices/1"), "user"), "eka") && str_eq(json_str(json_path(j_, "onlineServices/1"), "service"), "twitter") && json_get(j_, "links")->len == 1 && str_eq(json_str(j_, "@type"), "Card") && json_str(j_, "uid"));
        Contact it = {.name = "Eka", .card = op_last(OP_PUT)->json};
        Buf out = {0};
        vcard_write_version(&(const Contact *){&it}, 1, version, &out);
        CHECK(strstr(out.p, "eka") && strstr(out.p, "USERNAME=eka"));
        const int n_ = ops.n;
        CHECK(contacts_import_text(out.p, out.n, err) && contact_count() == 1 && ops.n == n_ && contacts_import_text(user, strlen(user), err) && ops.n == n_);
        ALONE(out.p);
        CHECK(strstr(op_last(OP_PUT)->json, "\"user\":\"eka\"") && contact_at(0)->links.n == 2);
        buf_free(&out);
    }
    // Of somebody without a name, an address and a number there is only the rest: a second time he is known by all of that, and one word more makes another one
    static const char *const NAMELESS[] = {CARD("NOTE:The one with the boat\r\n"), CARD("BDAY:19900524\r\nNOTE:x\r\n"), CARD("NOTE:n\r\nHOBBY;PROP-ID=h1:chess\r\n"), CARD("TITLE:Clerk\r\nNOTE:n\r\n"), CARD("NOTE:p\r\nPHOTO;ENCODING=b;TYPE=PNG:iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mP8z8Dwn4EIAAAwAgH+8yhLJAAAAABJRU5ErkJggg==\r\n")},
        *const OTHER[] = {CARD("NOTE:The one with the horse\r\n"), CARD("BDAY:19900525\r\nNOTE:x\r\n"), CARD("NOTE:n\r\nHOBBY;PROP-ID=h1:dancing\r\n"), CARD("TITLE:Baker\r\nNOTE:n\r\n"), CARD("NOTE:p\r\nPHOTO;ENCODING=b;TYPE=PNG:iVBORw0KGgoAAAANSUhEUgAAAAIAAAABCAYAAAD0In+KAAAAEUlEQVR4nGP4z8DwHwwZ/gMAIfIE/CfLLzEAAAAASUVORK5CYII=\r\n")};
    for (int i = 0; i < COUNT(NAMELESS); i++) {
        ALONE(NAMELESS[i]);
        const int n_ = ops.n, had = contact_count();
        CHECK((contacts_import_text(NAMELESS[i], strlen(NAMELESS[i]), err) && contact_count() == had && ops.n == n_) || (printf("    nameless %d: %d of them\n", i, contact_count()), false));
        CHECK((contacts_import_text(OTHER[i], strlen(OTHER[i]), err) && contact_count() == had + 1) || (printf("    nameless %d, another one: %d of them\n", i, contact_count()), false));
    }
    // One of whom there is no line with a name of its own, out and in again: no group of a keyword, no note. By another program its words would be groups
    ALONE(CARD("FN:Eka Kiln\r\nCATEGORIES:kiln\r\nX-ODD:7\r\nJSPROP;JSPTR=\"uid\":1\r\n"));
    CHECK(contact_count() == 2);
    ALONE(CARD("FN:Eka Kiln\r\nCATEGORIES:kiln\r\nX-ODD:7\r\nJSPROP;JSPTR=\"keywords\":{\"kiln\":true}\r\n"));
    CHECK(contact_count() == 1);
    char *card = xstrdup(op_last(OP_PUT)->json);
    Contact one = {.name = "Eka Kiln", .card = card};
    b.n = 0, vcard_write(&(const Contact *){&one}, 1, &b);
    const int n = ops.n;
    CHECK(contacts_import_text(b.p, b.n, err) && contact_count() == 1 && ops.n == n);
    ALONE(b.p);
    CHECK(contact_count() == 1 && json_path(GOES(), "keywords/kiln") && !json_get(GOES(), "notes"));
    #undef ALONE
    #undef GOES
    free(card), buf_free(&b), arena_free(&a);
    mail_shutdown(); mail_init(false); model_account(1, "me@post.example"); ops_clear();
}
static void numbered(void) { // 1024: an entry whose name is a number goes in with the whole list, or Stalwart 0.15 refuses the merge, or the Undo, of a contact made here
    static const char *const T[][3] = { // what is there, the patch, what goes out
        {"{\"emails\":{\"k1\":{\"address\":\"a@x\"}}}", "{\"emails/k1/address\":\"c@x\",\"emails/1\":{\"address\":\"b@x\"},\"emails/f2\":{\"address\":\"d@x\"},\"notes/1\":{\"note\":\"n\"}}",
         "{\"emails\":{\"k1\":{\"address\":\"c@x\"},\"1\":{\"address\":\"b@x\"},\"f2\":{\"address\":\"d@x\"}},\"notes\":{\"1\":{\"note\":\"n\"}}}"},
        {"{\"emails\":{\"1\":{\"address\":\"a@x\"}}}", "{\"emails/1/address\":\"c@x\"}", "{\"emails/1/address\":\"c@x\"}"},
        {"{\"emails\":{\"1\":{\"address\":\"a@x\"},\"k2\":{\"address\":\"b@x\"}}}", "{\"emails/1\":null}", "{\"emails/1\":null}"}};
    for (int i = 0; i < COUNT(T); i++) {
        Arena a = {0};
        Buf b = {0};
        const Json *now = json_parse(&a, T[i][0], strlen(T[i][0]));
        json_write(jmap_card_fitted(&a, now, now, json_parse(&a, T[i][1], strlen(T[i][1]))), &b);
        SAME(b.p, T[i][2]);
        buf_free(&b);
        arena_free(&a);
    }
    // 1026: the first note here, and the first one there meanwhile: one note with both, for only one is shown. Ours whose answer was lost is not said twice
    static const char *const N[][2] = {{"{\"notes\":{\"k1\":{\"note\":\"theirs\"}}}", "{\"notes/k1/note\":\"ours\\ntheirs\"}"}, {"{\"notes\":{\"f1\":{\"note\":\"ours\"}}}", "{\"notes/f1/note\":\"ours\"}"}, {"{\"name\":{\"full\":\"A\"}}", "{\"notes\":{\"f1\":{\"note\":\"ours\"}}}"}};
    for (int i = 0; i < COUNT(N); i++) {
        Arena a = {0};
        Buf b = {0};
        static const char *const WAS = "{\"name\":{\"full\":\"A\"}}", *const OURS = "{\"notes/f1\":{\"note\":\"ours\"}}";
        json_write(jmap_card_fitted(&a, json_parse(&a, WAS, strlen(WAS)), json_parse(&a, N[i][0], strlen(N[i][0])), json_parse(&a, OURS, strlen(OURS))), &b);
        SAME(b.p, N[i][1]);
        buf_free(&b);
        arena_free(&a);
    }
    {   // the same where there was one, and a telephone has written it anew under another name
        Arena a = {0};
        Buf b = {0};
        static const char *const WAS = "{\"notes\":{\"n1\":{\"note\":\"old\"}}}", *const NOW = "{\"notes\":{\"k1\":{\"note\":\"theirs\"}}}", *const OURS = "{\"notes/n1/note\":\"ours\"}";
        json_write(jmap_card_fitted(&a, json_parse(&a, WAS, strlen(WAS)), json_parse(&a, NOW, strlen(NOW)), json_parse(&a, OURS, strlen(OURS))), &b);
        SAME(b.p, "{\"notes/k1/note\":\"ours\\ntheirs\"}");
        buf_free(&b);
        arena_free(&a);
    }
    char *p = card_joined_json("{\"emails\":{\"k1\":{\"address\":\"a@x\"}}}", "{\"emails\":{\"1\":{\"address\":\"b@x\"}}}", fields_match);
    CHECK(strstr(p, "\"emails/f") && strstr(p, "b@x") && !strstr(p, "emails/1\""));
    free(p);
}
static void beside(void) {
    numbered();
    mail_shutdown(); mail_init(false); model_account(1, "me@post.example");
    object_there = the_card;
    Contact t;
    #define PATCH(code, want) do { t = *from_server(CARD_); ops_clear(); code; contact_save(&t); SAME(put_now(), want); } while (0)
    PATCH(t.favorite = true, "{\"keywords/favorite\":true}");
    PATCH(t.company = "Post Ltd", "{\"organizations/o1/name\":\"Post Ltd\"}");
    PATCH(t.company = "", "{\"organizations/o1/name\":null}"); // its department stays
    PATCH(t.notes = "first!", "{\"notes/n1/note\":\"first!\"}");
    PATCH(t.nickname = "", "{\"nicknames/n1\":null}");
    PATCH(t.birthday = 19910524, "{\"anniversaries/k1/date\":{\"@type\":\"PartialDate\",\"year\":1991,\"month\":5,\"day\":24}}");
    PATCH(t.birthday = 0, "{\"anniversaries/k1\":null}");
    PATCH(t.name = "Nino B. Beridze", "{\"name/full\":\"Nino B. Beridze\",\"name/components\":[{\"kind\":\"given\",\"value\":\"Nino\"},{\"kind\":\"given2\",\"value\":\"B.\"},{\"kind\":\"surname\",\"value\":\"Beridze\"}]}");
    PATCH(t.name = "Nino Kapanadze", "{\"name/full\":\"Nino Kapanadze\",\"name/components\":[{\"kind\":\"given\",\"value\":\"Nino\"},{\"kind\":\"surname\",\"value\":\"Kapanadze\"}]}");
    PATCH(t.name = "Somebody Else", "{\"name/full\":\"Somebody Else\",\"name/components\":null,\"name/isOrdered\":null}");
    Field f[3];
    PATCH((f[0] = t.phones.v[0], f[1] = t.phones.v[1], f[0].value = "+995599000000", t.phones.v = f), "{\"phones/p~11/number\":\"+995599000000\"}");
    PATCH((f[0] = t.phones.v[1], t.phones.v = f, t.phones.n = 1), "{\"phones/p~11\":null}");
    PATCH((f[0] = t.phones.v[0], f[1] = t.phones.v[1], f[0].label = "fax", t.phones.v = f), "{\"phones/p~11/features\":{\"text\":true,\"fax\":true}}");
    PATCH((f[0] = t.phones.v[0], f[1] = t.phones.v[1], f[0].label = "workfax", t.phones.v = f), "{\"phones/p~11/features\":{\"text\":true,\"fax\":true},\"phones/p~11/contexts\":{\"work\":true}}");
    PATCH((f[0] = t.emails.v[0], f[0].label = "home", t.emails.v = f), "{\"emails/e1/contexts\":{\"private\":true}}");
    PATCH((f[0] = t.emails.v[0], f[0].label = "Boat", t.emails.v = f), "{\"emails/e1/label\":\"Boat\"}");
    PATCH((f[0] = t.addresses.v[0], f[0].value = "Rustaveli Ave, 14, Tbilisi", t.addresses.v = f), "{\"addresses/a1/components\":[{\"kind\":\"name\",\"value\":\"Rustaveli Ave\"},{\"kind\":\"number\",\"value\":\"14\"},{\"kind\":\"locality\",\"value\":\"Tbilisi\"}]}");
    PATCH((f[0] = t.links.v[0], f[1] = t.links.v[1], f[1].value = "xmpp:o@x.ge", t.links.v = f), "{\"onlineServices/s1/uri\":\"xmpp:o@x.ge\"}"); // where it came from
    PATCH((f[0] = t.links.v[0], f[1] = t.links.v[1], f[2] = (Field){"work", "https://w.ge"}, t.links.v = f, t.links.n = 3), put_now());
    CHECK(str_starts(put_now(), "{\"links/f") && strstr(put_now(), "w.ge") && !strstr(put_now(), "xmpp"));
    // Undo after another computer has added a phone and a note: they stay (732)
    t = *from_server(CARD_); t.company = "Kvali"; contact_save(&t);
    char *mine = object_patched_json(CARD_, put_now()), *theirs = object_patched_json(mine, "{\"phones/p9\":{\"number\":\"+442079460000\"},\"notes/n1/note\":\"written on the phone\"}");
    Contact *c = from_server(theirs);
    ops_clear();
    CHECK(act_undo(NULL, 0)); SAME(put_now(), "{\"organizations/o1/name\":\"Post\"}");
    CHECK((c = contact_get(c->id)) && c->phones.n == 3 && str_eq(c->notes, "written on the phone") && str_eq(c->company, "Post"));
    free(mine); free(theirs);
    // Deleted and brought back: the same card, under its uid
    c = from_server(CARD_);
    ops_clear(); contact_delete(c->id);
    CHECK(act_undo(NULL, 0));
    Arena a = {0};
    Json *made = json_parse(&a, put_now(), strlen(put_now())), *was = json_parse(&a, CARD_, strlen(CARD_));
    CHECK(made && !json_get(made, "id"));
    for (const Json *x = was->child; x; x = x->next) if (!str_eq(x->key, "id")) { Buf p = {0}, q = {0}; json_write(x, &p); json_write(json_get(made, x->key), &q); SAME(q.p, p.p); buf_free(&p); buf_free(&q); }
    arena_free(&a);
    object_there = NULL;
    undone_beside();
    // An entry without what is shown of it is no empty line, which the form would drop: what else it says stays (862)
    static const char HALF[] = "{\"uid\":\"u1\",\"name\":{\"full\":\"N\"},\"onlineServices\":{\"s\":{\"service\":\"Chat\",\"uri\":\"\",\"user\":\"@nino\"}},\"phones\":{\"p\":{\"number\":\"\",\"x\":1}},\"addresses\":{\"a\":{\"components\":[{\"kind\":\"name\",\"value\":\"\"}],\"timeZone\":\"Asia/Tbilisi\"}}}";
    object_there = the_card;
    c = from_server(HALF);
    CHECK(!c->links.n && !c->phones.n && !c->addresses.n);
    t = *c, t.favorite = true;
    ops_clear(); contact_save(&t); SAME(put_now(), "{\"keywords/favorite\":true}");
    // Lists where RFC 9553 has maps: nothing falls over them (866)
    static const char LISTS_[] = "{\"uid\":\"u1\",\"name\":{\"full\":\"N\"},\"emails\":[{\"address\":\"l@x.ge\"}],\"phones\":{\"p\":{\"number\":\"1\",\"contexts\":[\"work\"],\"features\":[\"voice\"]}},\"notes\":[{\"note\":\"n\"}],\"organizations\":[{\"name\":\"o\"}],\"anniversaries\":[{\"kind\":\"birth\",\"date\":{\"year\":1990,\"month\":5,\"day\":24}}],\"media\":[{\"kind\":\"photo\",\"uri\":\"data:image/png;base64,AA==\"}],\"keywords\":[\"x\"],\"members\":[\"m\"]}";
    t = *from_server(LISTS_);
    f[0] = (Field){"home", "1"};
    t.emails.v = &(Field){"home", "new@x.ge"}, t.emails.n = 1, t.phones.v = f, t.notes = "mine", t.company = "mine", t.birthday = 101;
    ops_clear(); contact_save(&t);
    CHECK(strstr(put_now(), "new@x.ge") && strstr(put_now(), "\"phones/p/contexts\":{\"private\":true}"));
    Contact *both = from_server(LISTS_), *second = model_contact(1, "c2");
    second->name = xstrdup("N"), second->card = xstrdup(LISTS_);
    contact_merge(&(Contact){.id = both->id, .account = 1, .name = "N"}, &second->id, 1);
    CHECK(act_undo(NULL, 0));
    object_there = NULL;
    // Two people with one address are two (731)
    mail_shutdown(); mail_init(false); model_account(1, "me@post.example");
    CHECK(brings(CARD("FN:Nino Beridze\r\nEMAIL:family@x.example\r\nTEL:599111111\r\n") CARD("FN:Giorgi Beridze\r\nEMAIL:family@x.example\r\nTEL:599222222\r\nTITLE:Engineer\r\n"), 2, 0, 2, "Imported 2 contacts"));
    CHECK(brings(CARD("FN:Ana Lomidze\r\nEMAIL:info@o.example\r\n") CARD("FN:Luka Kapanadze\r\nEMAIL:info@o.example\r\n") CARD("FN:Eka Maisuradze\r\nEMAIL:info@o.example\r\nEMAIL:eka@o.example\r\n"), 3, 0, 5, "Imported 3 contacts"));
    CHECK(brings(CARD("FN:Nino Beridze\r\nEMAIL:family@x.example\r\n") CARD("FN:Giorgi Beridze\r\nEMAIL:family@x.example\r\n") CARD("FN:Eka Maisuradze\r\nEMAIL:info@o.example\r\n"), 0, 3, 5, NULL)); // the same file again
    CHECK(brings(CARD("FN:N. Beridze\r\nEMAIL:family@x.example\r\nTEL:599333333\r\n"), 0, 1, 5, "Updated 1 contact") && brings(CARD("FN:Beridze\r\nEMAIL:family@x.example\r\n"), 1, 0, 6, "Imported 1 contact")); // which of the two?
    CHECK(brings(CARD("FN:Nino Beridze\r\nEMAIL:family@x.example\r\nBDAY:1950-01-01\r\n"), 0, 1, 6, "Updated 1 contact") && brings(CARD("FN:Nino Beridze\r\nEMAIL:family@x.example\r\nBDAY:1985-06-06\r\n"), 1, 0, 7, "Imported 1 contact"));
    // An office is not whoever works there and has its address, whichever of the two comes first (863)
    mail_shutdown(); mail_init(false); model_account(1, "me@post.example");
    #define KILN CARD("FN:Kiln Ltd\r\nORG:Kiln Ltd\r\nEMAIL:info@kiln.example\r\nTEL:+995322000001\r\n")
    CHECK(brings(CARD("FN:Nino Beridze\r\nORG:Kiln Ltd\r\nEMAIL:info@kiln.example\r\n"), 1, 0, 1, "Imported 1 contact") && brings(KILN, 1, 0, 2, "Imported 1 contact") && brings(KILN, 0, 1, 2, NULL));
    CHECK(brings(CARD("FN:Giorgi Lomidze\r\nORG:Kiln Ltd\r\nEMAIL:info@kiln.example\r\n"), 1, 0, 3, "Imported 1 contact"));
    // One that is written out without its photo, which is still on its way, is said (751)
    char err[256] = "";
    CHECK(contacts_to("/tmp/fosta-beside.vcf", err) && !*err);
    contact_at(0)->photo_there = true;
    CHECK(contacts_to("/tmp/fosta-beside.vcf", err)); SAME(err, "Exported, but without 1 photo that has not been loaded.");
    unlink("/tmp/fosta-beside.vcf");
    mail_shutdown();
    ops_clear();
}
static void written(const char *path) { // an export takes its turns in the loop, and another machine is slower
    struct stat was = {0}, st;
    for (double end = now_s() + STEADY; !(!stat(path, &st) && st.st_size && st.st_size == was.st_size) && now_s() < end;) { if (!stat(path, &st)) was = st; spin(0.2); }
}
static void files(void) {
    char dir[] = "/tmp/fosta-model-XXXXXX", path[128], err[256] = "";
    CHECK(mkdtemp(dir) != NULL);
#define AT(name) (snprintf(path, sizeof path, "%s/%s", dir, name), path)
    int n = contact_count(), house = box_by(1, "House"), before = box_get(house)->total;
    CHECK(contacts_to(AT("all.vcf"), err));
    CHECK(contacts_import(path, err));
    CHECK(contact_count() == n);
    { int fresh, known, groups = 0; for (int i = 0; i < n; i++) groups += contact_at(i)->is_group; contacts_imported(&fresh, &known); CHECK(!fresh && known == n - groups && groups); }
    for (int a = 0; a < account_count(); a++) { // and where it is said into which account it goes, as the window always does: they lie in two, and nobody comes twice, nor is any server told anything
        int fresh, known, in = 0;
        for (int i = 0; i < n; i++) in += contact_at(i)->account == account_at(a)->id;
        CHECK(in && in < n);
        ops_clear();
        contacts_import_into(account_at(a)->id);
        CHECK(contacts_import(path, err));
        contacts_import_into(0);
        contacts_imported(&fresh, &known);
        CHECK((contact_count() == n && !fresh && !ops.n) || (printf("    into account %d: %d more, %d of them new, %d orders\n", a, contact_count() - n, fresh, ops.n), false));
    }
    Contact *nino = contact_by_email("nino.beridze@post.example");
    CHECK(nino && str_eq(nino->name, "Nino Beridze") && nino->birthday && nino->favorite);
    contact_delete(contact_by_email("luca.moretti@post.example")->id);
    CHECK(contacts_import(path, err) && contact_by_email("luca.moretti@post.example"));
    CHECK(!contacts_import("/nowhere/x.vcf", err) && *err);
    // Somebody who is there already gains what is new and loses nothing (335), however often the file comes
    Contact *was = contact_by_email("nino.beridze@post.example");
    int who = was->id, day = was->birthday, phones = was->phones.n, count = contact_count();
    char *note = xstrdup(was->notes), *phone = xstrdup(was->phones.v[0].value), local[40], card[600];
    snprintf(local, sizeof local, "0%s", strchr(phone, ' ') + 1); // the same number, written as at home
    snprintf(card, sizeof card, "BEGIN:VCARD\r\nVERSION:3.0\r\nFN:N. Beridze\r\nEMAIL:nino.beridze@post.example\r\nEMAIL:nino@new.example\r\nTEL:+995 32 2 00 00 01\r\nTEL:%s\r\nORG:Kvali\r\nEND:VCARD\r\n", local);
    CHECK(*note && day && phones);
    for (int k = 0; k < 2; k++) {
        CHECK(contacts_import_text(card, strlen(card), err) && contact_count() == count && contact_by_email("nino@new.example") == contact_get(who));
        Contact *c = contact_get(who);
        CHECK(str_eq(c->name, "Nino Beridze") && c->birthday == day && c->favorite && c->phones.n == phones + 1 && str_eq(c->phones.v[0].value, phone) && c->photo);
        CHECK(str_starts(c->notes, note) && strstr(c->notes, "\nN. Beridze") && !strstr(strstr(c->notes, "N. Beridze") + 1, "N. Beridze"));
    }
    act_undo(NULL, 0); // the second time nothing was added, and nothing is to be taken back
    CHECK(str_eq(contact_get(who)->notes, note) && contact_get(who)->phones.n == phones && !contact_by_email("nino@new.example"));
    free(note); free(phone);
    imported_twice(); spin(0.1);

    // To another account: in its own, a file does not make a second one of what is there
    int events = 0, id = cal_save(&(Calendar){.account = 2, .name = "Copy", .visible = true, .color = 0xFF000000});
    CHECK(cal_to(cal_at(0)->id, AT("mine.ics"), err) && cal_import(path, id, err));
    static Occurrence o[2000];
    i64 now = clock_now();
    int all = cal_range(now - 30 * 86400, now + 60 * 86400, o, COUNT(o)), first = 0;
    for (int i = 0; i < all; i++) { events += event_get(o[i].event)->calendar == id; first += event_get(o[i].event)->calendar == cal_at(0)->id; }
    CHECK(events == first && events > 20);
    cal_delete(id, true);
    CHECK(!cal_get(id));

    // Out as mbox and .eml, and in again
    whole.n = 0;
    conversation("From the night train");
    CHECK(mail_export(whole.v, whole.n, AT("two.mbox"), true, err));
    written(path);
    CHECK(mail_import(path, house, err) && box_get(house)->total == before + 2);
    Email *e = m.em[m.n_em - 2];
    SAME(e->subject, "From the night train");
    CHECK(e->date == m.em[whole.v[0]]->date && str_ifind(e->html, "the rooster has a ticket") && !strchr(e->html, '\r'));
    CHECK(mail_export(&(int){find("Your ticket to Lisbon, K7M2QX")}, 1, AT("one.eml"), false, err));
    written(path);
    CHECK(mail_import(path, house, err) && box_get(house)->total == before + 3);
    e = m.em[m.n_em - 1];
    CHECK(e->files.n == 1 && str_eq(e->files.v[0].name, "ticket K7M2QX.pdf") && demo_data(e->files.v[0].blob) && !memcmp(demo_data(e->files.v[0].blob)->p, "%PDF", 4));
    Buf src = {0}, orig = {0}; // the bytes stay as they came
    demo_source_write(e, &src);
    CHECK(read_file(path, &orig) && src.n == orig.n && !memcmp(src.p, orig.p, src.n));
    buf_free(&src); buf_free(&orig);
    Draft sealed = {.account = 1, .subject = "Secret", .html = "<p>plain words</p>",
                    .sealed = "From: Mariam <mariam@kobalia.example>\r\nTo: z@post.example\r\nSubject: Secret\r\nContent-Type: multipart/encrypted; protocol=\"application/pgp-encrypted\"; boundary=x\r\n\r\n"
                              "--x\r\nContent-Type: application/pgp-encrypted\r\n\r\nVersion: 1\r\n--x\r\nContent-Type: application/octet-stream\r\n\r\n-----BEGIN PGP MESSAGE-----\r\n\r\nxx\r\n--x--\r\n"};
    addr_push(&sealed.to, NULL, "z@post.example");
    mail_send(&sealed, 0);
    addrs_free(&sealed.to);
    spin(1.2);
    e = m.em[find("Secret")];
    demo_source_write(e, &src);
    CHECK(email_in_role(e, ROLE_SENT) && str_eq(src.p, sealed.sealed) && !str_ifind(e->html, "plain words") && !str_ifind(e->preview, "plain words"));
    buf_free(&src);
    set_str(&account_get(1)->error, NULL);
    const int bad_before = exports_bad();
    CHECK(mail_export(whole.v, 1, "/nowhere/x.eml", false, err) && !mail_import("/nowhere/x.eml", house, err));
    COMES(!exports_busy());
    CHECK(exports_bad() == bad_before + 1); SAME(account_get(1)->error, "This folder is no longer there. Choose another one.");
    set_str(&account_get(1)->error, NULL);
    verify(__LINE__);
    // Many at once come in slices; answers find what they answer
    enum { MANY = 3000 };
    Buf big = {0};
    for (int i = 0; i < MANY; i++) {
        buf_fmt(&big, "From x Thu Jan  1 00:00:00 2026\nFrom: P <p%d@many.example>\nSubject: Many %d\nMessage-ID: <many%d@x.example>\n", i % 50, i / 3, i);
        if (i % 3) buf_fmt(&big, "In-Reply-To: <many%d@x.example>\n", i - 1);
        buf_str(&big, "\n>From me\n\n");
    }
    before = box_get(house)->total;
    CHECK(write_file(AT("many.mbox"), big.p, big.n, 0600) && mail_import(path, house, err));
    buf_free(&big);
    for (double end = now_s() + STEADY; box_get(house)->total < before + MANY && now_s() < end;) loop_step(0.001);
    CHECK(box_get(house)->total == before + MANY);
    e = m.em[m.n_em - 1];
    SAME(e->subject, "Many 999");
    CHECK(m.th[e->thread].n == 3 && str_starts(e->text, "From me"));
    CHECK(mail_import(path, house, err)); // once more: nothing new
    COMES(imports_done());
    CHECK(box_get(house)->total == before + MANY);
    e = m.em[m.n_em - 1];
    int other = box_create(1, "Many", 0);
    CHECK(mail_import(path, other, err)); // and the program ends in the middle of it: see pictures()
    // An export has its name only when it is whole (410); somebody else's file beside it stays; the end of the program throws the rest away
    CHECK(!exports_busy());
    CHECK(write_file(AT("three.mbox.part"), "mine", 4, 0600) && write_file(AT("three.mbox"), "older", 5, 0600));
    char target[600];
    snprintf(target, sizeof target, "%s", AT("three.mbox"));
    CHECK(mail_export(whole.v, whole.n, target, true, err));
    Buf there = {0};
    for (double end = now_s() + STEADY; exports_busy() && access(AT("three.mbox.part2"), F_OK) && now_s() < end;) loop_step(.001); // a thread opens it
    if (exports_busy()) CHECK(read_file(target, &there) && there.n == 5 && !access(AT("three.mbox.part2"), F_OK)); // not yet
    COMES(!exports_busy());
    buf_free(&there);
    CHECK(read_file(target, &there) && there.n > 500 && str_starts(there.p, "From ") && access(AT("three.mbox.part2"), F_OK));
    buf_free(&there);
    CHECK(read_file(AT("three.mbox.part"), &there) && there.n == 4);
    buf_free(&there);
    // One of them is deleted while the others are being written: they are kept, and it is said that one is missing
    {
        const Email *gone = email_get(whole.v[1]);
        const int its = gone->account;
        CHECK(mail_export(whole.v, 2, AT("some.mbox"), true, err));
        model_email_gone(its, gone->jid);
        COMES(!exports_busy());
        CHECK(read_file(AT("some.mbox"), &there) && there.n > 200 && account_get(its)->error && strstr(account_get(its)->error, "Not every letter could be exported"));
        buf_free(&there);
        bool about_letter;
        free(account_heard(account_of(its), &about_letter));
        free(account_of(its)->error), account_of(its)->error = NULL;
        // It was gone already when the person had found a place for them: also then
        CHECK(!email_live(whole.v[1]) && mail_export(whole.v, 2, AT("fewer.mbox"), true, err));
        COMES(!exports_busy());
        CHECK(read_file(AT("fewer.mbox"), &there) && there.n > 200 && account_get(its)->error && strstr(account_get(its)->error, "Not every letter could be exported"));
        buf_free(&there);
        free(account_heard(account_of(its), &about_letter));
        free(account_of(its)->error), account_of(its)->error = NULL;
        CHECK(!mail_export(&whole.v[1], 1, AT("fewer.mbox"), false, err) && *err && read_file(AT("fewer.mbox"), &there) && there.n > 200 && access(AT("fewer.mbox.part"), F_OK)); // nothing to write: what lies there stays
        buf_free(&there);
        vec_del(&whole, 1);
    }
    CHECK(mail_export(whole.v, whole.n, AT("never.mbox"), true, err));
    const int unfinished = exports_busy();
    exports_stop();
    CHECK(unfinished && !exports_busy() && access(AT("never.mbox"), F_OK) && access(AT("never.mbox.part"), F_OK));
    spin(.3); // the answers that were on their way
    CHECK(access(AT("never.mbox"), F_OK));
    unlink(AT("three.mbox")), unlink(AT("three.mbox.part"));
    // A stick that hangs, here a pipe that nobody reads yet: the window goes on, and it is written as soon as that is over (1224)
    {
        char slow[600], beside[600];
        snprintf(slow, sizeof slow, "%s", AT("slow")), snprintf(beside, sizeof beside, "%s", AT("beside.vcf"));
        CHECK(!mkfifo(slow, 0600));
        const double began = now_s();
        export_said.over = false;
        CHECK(mail_export(whole.v, 1, slow, false, err));
        CHECK(contacts_export_then(beside, book_heard, NULL)); // and what comes after it waits for its turn
        spin(.8);
        CHECK(now_s() - began < 5 && !export_said.over && loop_asides() == 2 && loop_aside_hangs() && exports_busy() == 2 && access(beside, F_OK));
        const int fd = open(slow, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
        char got[4096];
        ssize_t came_ = 0;
        for (double end = now_s() + STEADY; (loop_asides() || exports_busy()) && now_s() < end;) { const ssize_t some = read(fd, got, sizeof got); came_ += MAX(some, 0); loop_step(.002); }
        for (ssize_t some; (some = read(fd, got, sizeof got)) > 0;) came_ += some;
        CHECK(came_ > 20 && !loop_asides() && export_said.over && export_said.ok && !access(beside, F_OK));
        close(fd), unlink(slow), unlink(beside);
    }
    // A full disk is said, not passed over
    if (!access("/dev/full", W_OK)) {
        CHECK(mail_export(whole.v, 1, "/dev/full", true, err));
        COMES(account_get(1)->error);
        SAME(account_get(1)->error, "The disk is full. The file was not written.");
        set_str(&account_get(1)->error, NULL);
    }
    static const char *const LEFT[] = {"all.vcf", "mine.ics", "two.mbox", "one.eml", "many.mbox"};
    for (int i = 0; i < COUNT(LEFT); i++) unlink(AT(LEFT[i]));
    rmdir(dir);

    // A rule on the inbox, for real
    RuleIf f = {RF_FROM, RO_ENDS, "@post.example", NULL};
    RuleThen t[2] = {{RA_LABEL, 0, label_by("Money"), NULL}, {RA_STAR, 0, 0, NULL}};
    Rule r = {.account = 1, .name = "Friends", .on = true};
    r.ifs.v = &f; r.ifs.n = 1; r.thens.v = t; r.thens.n = 2;
    int rule = rule_save(&r), hit = rule_run(rule), want = 0;
    for (int i = 1; i < m.n_em; i++) want += email_live(i) && m.em[i]->account == 1 && email_in_role(m.em[i], ROLE_INBOX) && str_ends(m.em[i]->from.v[0].email, "@post.example");
    CHECK(hit == want && hit > 3);
    CHECK(str_starts(act_last(), "Ran the rule Friends on "));
    act_undo(NULL, 0);
    Buf sieve = {0};
    rule_sieve(1, &sieve);
    CHECK(sieve.n && str_ifind(sieve.p, "deals@supersavers.example") && str_ifind(sieve.p, "Friends") && !str_ifind(sieve.p, "Big attachments\nif"));
    buf_free(&sieve);
}
// Pictures are painted on a thread; who asks gets them, twice too, and the interface goes on
static int came; static size_t came_n; static char came_err[128];
static void on_blob(const void *p, size_t n, const char *err, void *user) {
    came++;
    came_n = n;
    snprintf(came_err, sizeof came_err, "%s", err ? err : "");
    if (user && !err) CHECK(n > 8 && !memcmp(p, user, strlen(user)));
}
static void pictures(void) {
    int id = find("The winter kiln is open");
    Email *e = m.em[id];
    CHECK(e->files.n == 4);
    for (int i = 0; i < contact_count(); i++) if (str_eq(contact_at(i)->name, "Nino Beridze")) CHECK(contact_at(i)->photo);
    double longest = 0, end = now_s() + STEADY;
    mail_blob(id, e->files.v[0].blob, on_blob, "\x89PNG");
    mail_blob(id, e->files.v[0].blob, on_blob, "\x89PNG");
    mail_source(id, on_blob, NULL); // with all four in it
    while (came < 3 && now_s() < end) { double t = now_s(); loop_step(0.001); longest = MAX(longest, now_s() - t); }
    size_t whole_n = came_n;
    CHECK(came == 3 && !*came_err && whole_n > 40000);
    printf("four pictures: %.0f ms at the longest without the loop\n", longest * 1e3);
    Buf now = {0};
    demo_source_write(e, &now);
    CHECK(now.n == whole_n);
    buf_free(&now);
    mail_blob(id, "nothing", on_blob, NULL);
    mail_remote("https://pictures.example/kazbegi.png", on_blob, NULL);
    while (came < 5 && now_s() < end) loop_step(0.01);
    CHECK(came == 5 && came_n > 1000);
    // Forwarded as a file: the original goes along, pictures and all, byte for byte
    Draft d;
    draft_forward(id, true, &d);
    addr_push(&d.to, NULL, "z@post.example");
    set_str(&d.html, "<p>See the letter</p>");
    set_str(&d.subject, "The kiln, as it came");
    int sent = mail_send(&d, 0);
    draft_free(&d);
    for (end = now_s() + STEADY; sent && outbox_count() > 1 && now_s() < end;) loop_step(0.01);
    Email *copy = m.em[find("The kiln, as it came")];
    CHECK(email_in_role(copy, ROLE_SENT) && copy->files.n == 1 && copy->flags & F_ATTACH && str_eq(copy->files.v[0].type, "message/rfc822"));
    Buf original = {0}, whole_ = {0};
    demo_source_write(e, &original);
    demo_source_write(copy, &whole_);
    CHECK(whole_.n > original.n && memmem(whole_.p, whole_.n, original.p, original.n));
    Mime *mime = mime_parse(whole_.p, whole_.n);
    Email *back = xcalloc(1, sizeof *back);
    mime_to_email(mime, back);
    CHECK(back->files.n == 1 && str_eq(back->files.v[0].type, "message/rfc822") && str_ifind(back->html, "See the letter"));
    mime_free(mime);
    email_free(back);
    buf_free(&original); buf_free(&whole_);
    // The end comes while one is being painted
    mail_blob(find("From the night train"), "x", on_blob, NULL);
    mail_remote("https://pictures.example/coast.png", on_blob, NULL);
    for (end = now_s() + STEADY; came < 6 && now_s() < end;) loop_step(0.001); // the first is there, the second in the works
    spin(0.1);
    mail_shutdown();
    spin(1);
    CHECK(came == 6);
    mail_init(true);
}
// What a view has drawn stays readable until the loop has its turn, whatever was changed, deleted, taken back or
// ended meanwhile. Only the address sanitizer can tell; two images in one: read everything, change everything, read again
static u64 seen_sum;
static void look(const char *s) { if (s) seen_sum += hash_str(s); }
static void held_over(void) {
    enum { N = 24 };
    d_label_new(); d_rule(); d_template(); d_save(); d_event_new(); d_contact_new(); d_block();
    search_remember("something old");
    Contact *who[N]; CalEvent *when[N]; Calendar *cal[N]; Label *label[N]; Rule *rule[N]; Template *tpl[N]; Mailbox *box[N]; const char *box_name[N], *saved_name[N], *blocked_[N];
    int nc = MIN(contact_count(), N), ne = 0, nk = MIN(cal_count(), N), nl = MIN(label_count(), N), nr = MIN(rule_count(), N), nt = MIN(template_count(), N), nb = MIN(box_count(), N),
        ns = MIN(saved_count(), N), nx = MIN(blocked_count(), N);
    for (int i = 0; i < nc; i++) who[i] = contact_at(i);
    for (int i = 1; ne < N && i < 500; i++) if (event_get(i)) when[ne++] = event_get(i);
    for (int i = 0; i < nk; i++) cal[i] = cal_at(i);
    for (int i = 0; i < nl; i++) label[i] = label_at(i);
    for (int i = 0; i < nr; i++) rule[i] = rule_at(i);
    for (int i = 0; i < nt; i++) tpl[i] = template_at(i);
    for (int i = 0; i < nb; i++) { box[i] = box_at(i); box_name[i] = box[i]->name; }
    for (int i = 0; i < ns; i++) saved_name[i] = saved_at(i, NULL, NULL);
    for (int i = 0; i < nx; i++) blocked_[i] = blocked_at(i);
    Account *acc = account_get(1);
    Identity *me = &acc->identities.v[0];
    const char *acc_name = acc->name, *me_name = me->name, *last = act_last();
    Vacation *away = vacation_get(1);
    const char *away_text = away->text;
    Suggestion past[12];
    int np = mail_suggest("", 0, past, COUNT(past));
    const char *recent0 = np && past[0].kind == 4 ? past[0].text : NULL;
    CHECK(recent0);
    Query q = {.box = SMART_ALL_MAIL, .threads = true};
    List l = mail_list(&q);
    Thread *t = thread_get(l.v[0]);
    int *ids = l.v, n_ids = l.n, *mails = t->emails.v, n_mails = t->emails.n;
    Draft d = {.account = 1, .subject = xstrdup("In front"), .html = xstrdup("before")};
    addr_push(&d.to, "Somebody", "z@post.example");
    draft_save(&d);
    Email *draft = email_get(d.draft_email);
    const char *subject = draft->subject, *preview = draft->preview, *to = draft->to.v[0].name;
    int out = mail_send(&(Draft){.account = 1, .subject = "Waits", .html = "x", .send_at = clock_now() + 5000}, 0);
    OutItem o = outbox_at(outbox_count() - 1);
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < nc; i++) {
            look(who[i]->name); look(who[i]->notes);
            for (int k = 0; k < who[i]->emails.n; k++) look(who[i]->emails.v[k].value);
            const Image *im = who[i]->photo;
            if (im) seen_sum += im->px[im->w * im->h - 1];
        }
        for (int i = 0; i < ne; i++) { look(when[i]->title); look(when[i]->uid); for (int k = 0; k < when[i]->guests.n; k++) look(when[i]->guests.v[k].email); }
        for (int i = 0; i < nk; i++) look(cal[i]->name);
        for (int i = 0; i < nl; i++) look(label[i]->name);
        for (int i = 0; i < nr; i++) { look(rule[i]->name); for (int k = 0; k < rule[i]->ifs.n; k++) look(rule[i]->ifs.v[k].value); }
        for (int i = 0; i < nt; i++) look(tpl[i]->html);
        for (int i = 0; i < nb; i++) { look(box[i]->jid); look(box_name[i]); }
        for (int i = 0; i < ns; i++) look(saved_name[i]);
        for (int i = 0; i < nx; i++) look(blocked_[i]);
        look(acc->email); look(acc_name); look(me->email); look(me_name); look(last); look(away_text); look(recent0); look(subject); look(preview); look(to); look(o.subject); look(o.to);
        for (int i = 0; i < n_ids; i++) seen_sum += (u64)ids[i];
        for (int i = 0; i < n_mails; i++) seen_sum += (u64)mails[i];
        if (pass) break;
        // Now everything becomes something else
        for (int i = 0; i < nc; i++) { Contact c = *who[i]; c.notes = "Another"; contact_save(&c); }
        for (int i = 0; i < ne; i++) { CalEvent *e = event_copy(when[i]); set_str(&e->title, "Another"); event_save(e, 0, 0); event_free(e); }
        for (int i = 0; i < nk; i++) { Calendar c = *cal[i]; c.name = "Another"; cal_save(&c); }
        for (int i = 0; i < nl; i++) label_update(label[i]->id, "Another", 1);
        for (int i = 0; i < nr; i++) { Rule r = *rule[i]; r.name = "Another"; rule_save(&r); }
        for (int i = 0; i < nt; i++) template_save(tpl[i]->id, "Another", "", "", "");
        for (int i = 0; i < nb; i++) { box_rename(box[i]->id, "Another"); box_move(box[i]->id, 0, 1); }
        account_set(1, "Another", 1);
        for (int i = 0; i < 9; i++) { Identity more = {.name = "More", .email = "more@post.example", .signature_html = ""}; account_save_identity(1, &more); }
        { Identity c = *me; c.name = "Another"; account_save_identity(1, &c); }
        vacation_set(1, &(Vacation){.on = true, .subject = "Another", .text = "Another"});
        for (int i = 0; i < 40; i++) { char s[20]; snprintf(s, sizeof s, "search %d", i); search_remember(s); }
        set_str(&d.subject, "Another"); set_str(&d.html, "after"); addrs_free(&d.to); addr_push(&d.to, "Else", "y@post.example");
        draft_save(&d);
        mail_unsend(out, NULL);
        while (blocked_count()) act_block(blocked_at(0), false);
        while (act_last()) act_undo(NULL, 0);
        while (act_redo(NULL, 0)) {}
        while (saved_count()) { int s; saved_at(0, NULL, &s); search_unsave(s); }
        while (template_count()) template_delete(template_at(0)->id);
        while (rule_count()) rule_delete(rule_at(0)->id);
        while (label_count()) label_delete(label_at(0)->id);
        while (contact_count()) contact_delete(contact_at(0)->id);
        while (cal_count()) cal_delete(cal_at(0)->id, true);
        for (int i = 0; i < nb; i++) box_delete(box[i]->id);
        mail_list(&q);
        account_delete_identity(1, account_get(1)->identities.v[0].id);
        while (account_count()) account_remove(account_at(0)->id);
        mail_shutdown(); // as the setup does from its view
        mail_init(true);
    }
    draft_free(&d);
    spin(0.1);
    // No new action has the address of an old one's name, by which views know it
    const char *names[300];
    int same_name = 0;
    for (int i = 0; i < 300; i++) {
        act_flag(&(int){find("Bookshelf")}, 1, F_STAR, i % 2 == 0);
        names[i] = act_last();
        for (int k = 0; k < i; k++) same_name += names[k] == names[i];
        if (i % 50 == 49) loop_step(0);
    }
    CHECK(!same_name);
}
// People are found in either alphabet, and as it is written comes first (232)
static void two_alphabets(void) {
    static const struct { const char *name, *typed; } YES[] = {
        {"Nino Beridze", "ნინ"}, {"Nino Beridze", "ნინო"}, {"Nino Beridze", "ბერიძე"}, {"ნინო ბერიძე", "nin"}, {"ნინო ბერიძე", "Beridze"}, {"ლუკა", "Luca"}, {"Luca Moretti", "ლუკა"}, {"Luca Moretti", "მორეტი"},
        {"Anna", "ანა"}, {"ანა", "Anna"}, {"ღვინიაშვილი", "ghvinia"}, {"ღვინიაშვილი", "gvinia"}, {"Ghviniashvili", "ღვინ"}, {"ყიფიანი", "Kipiani"}, {"ყიფიანი", "Qipiani"}, {"ყიფიანი", "yifiani"}, {"Qipiani", "ყიფ"},
        {"წერეთელი", "Tsereteli"}, {"წერეთელი", "wereteli"}, {"Tsereteli", "წერეთ"}, {"ჭავჭავაძე", "Chavchavadze"}, {"Chavchavadze", "ჭავჭ"}, {"ჩხეიძე", "Chkheidze"}, {"Chkheidze", "ჩხეიძე"}, {"Chxeidze", "ჩხეიძე"},
        {"ხათუნა", "Khatuna"}, {"ხათუნა", "xatuna"}, {"ხათუნა", "k"}, {"Khatuna", "ხათ"}, {"Hatuna", "ხათ"}, {"ჟუჟუნა", "Zhuzhuna"}, {"Jujuna", "ჟუჟ"}, {"შოთა", "Shota"}, {"Shota", "შო"}, {"ფიროსმანი", "Firosmani"}, {"Pirosmani", "ფირ"},
        {"ვახტანგ", "Wakhtang"}, {"Vakhtang", "ვახტანგ"}, {"ძია", "dzia"}, {"Zurab Kobalia", "ზურაბ"}, {"ქეთევან", "Ketevan"}, {"Qetevan", "ქეთ"}, {"ჯაფარიძე", "Japaridze"}, {"Japaridze", "ჯაფ"}, {"nino.beridze@post.example", "ბერ"}};
    static const struct { const char *name, *typed; } NO[] = {
        {"Nino", "ნანი"}, {"Nino", "ინო"}, {"ნინო", "ino"}, {"Tamar", "დამარ"}, {"თამარ", "Damar"}, {"Shota", "სოთ"}, {"შოთა", "sota"}, {"Giorgi", "გიორგი2"}, {"Олена", "ოლენ"}, {"田中", "ტან"}, {"Nino", ""}, {"", "ნინო"}, {"გ", "gh1"}};
    for (int i = 0; i < COUNT(YES); i++) { checks++; if (!name_spelt(YES[i].name, YES[i].typed)) { bad++; printf("%s is not found by %s\n", YES[i].name, YES[i].typed); } }
    for (int i = 0; i < COUNT(NO); i++) { checks++; if (name_spelt(NO[i].name, NO[i].typed)) { bad++; printf("%s is found by %s\n", NO[i].name, NO[i].typed); } }
    CHECK(!name_spelt(NULL, "a") && !name_spelt("a", NULL));
    char longest[64 * 3 + 1] = "", latin[200] = ""; // no time is lost with what cannot fit
    for (int i = 0; i < 20; i++) { strcat(longest, "წ"); strcat(latin, "ts"); }
    double t = cpu();
    for (int i = 0; i < 1000; i++) name_spelt(latin, longest);
    CHECK(cpu() - t < 0.5);
    // Under To
    Addr a[8];
    int n = contact_complete("ნინ", a, 8);
    CHECK(n >= 1 && str_eq(a[0].email, "nino.beridze@post.example"));
    CHECK(contact_complete("თამ", a, 8) >= 1 && str_eq(a[0].email, "tamar.kobalia@post.example"));
    CHECK(contact_complete("tamar kob", a, 8) >= 1 && str_eq(a[0].email, "tamar.kobalia@post.example"));
    act_group_begin();
    Field f = {"home", "georgian@post.example"};
    Contact c = {.name = "ნინო წერეთელი", .account = 1, .notes = "", .favorite = true};
    c.emails.v = &f; c.emails.n = 1;
    contact_save(&c);
    act_group_end("Two called Nino");
    CHECK(contact_complete("ნინო", a, 8) >= 2 && str_eq(a[0].email, "georgian@post.example") && str_eq(a[1].email, "nino.beridze@post.example"));
    CHECK(contact_complete("nino", a, 8) >= 2 && str_eq(a[0].email, "nino.beridze@post.example")); // though the other one is a favourite
    CHECK(contact_complete("nino ts", a, 8) == 1 && str_eq(a[0].email, "georgian@post.example"));
    act_undo(NULL, 0);
    // In the search: whom a letter is from and to, not every word of every letter
    CHECK(found("ნინო", "Lunch?") == found("nino", "Lunch?") && hits("ნინო") > 5 && hits("from:ნინო") > 3 && hits("from:ნინო") == hits("from:nino"));
    CHECK(found("from:tamar", "კვირის სადილი") && found("tamar", "კვირის სადილი") && found("\"ნინო ბერიძე\"", "The ხ problem"));
    CHECK(!found("subject:ლისბონ", "Your ticket to Lisbon, K7M2QX"));
    Suggestion v[8];
    n = mail_suggest("ნინ", 9, v, 8);
    bool offered = false;
    for (int i = 0; i < n; i++) offered |= v[i].kind == 1 && str_ifind(v[i].text, "nino.beridze@");
    CHECK(offered);
}

// A letter in two forms, one of them empty: what is shown, quoted, listed and found is the one with the words (221)
static Email *two_forms(const char *subject, const char *text, const char *html) {
    char path[] = "/tmp/fosta-forms-XXXXXX", err[256];
    int fd = mkstemp(path);
    Buf b = {0};
    static int number; // the same letter would not come in a second time
    buf_fmt(&b, "Message-ID: <forms%d@oldshop.example>\r\n", ++number);
    buf_fmt(&b, "From: Old Shop <mail@oldshop.example>\r\nTo: mariam@kobalia.example\r\nSubject: %s\r\nMIME-Version: 1.0\r\nContent-Type: multipart/alternative; boundary=x\r\n\r\n"
                "--x\r\nContent-Type: text/plain; charset=utf-8\r\n\r\n%s\r\n--x\r\nContent-Type: text/html; charset=utf-8\r\n\r\n%s\r\n--x--\r\n", subject, text, html);
    CHECK(write(fd, b.p, b.n) == (ssize_t)b.n && mail_import(path, box_role(1, ROLE_INBOX)->id, err));
    close(fd);
    unlink(path);
    buf_free(&b);
    return m.em[m.n_em - 1];
}
static void quotes(const Email *e, const char *words, bool plain, int line) {
    for (int k = 0; k < 2; k++) {
        Draft d;
        if (k) draft_forward(e->id, false, &d); else draft_reply(e->id, false, NULL, &d);
        checks++;
        if (!str_ifind(d.html, words) || !str_ifind(d.text, words) || d.plain != plain) { bad++; printf("line %d, %s: %s\n%s\n", line, k ? "forward" : "reply", d.html, d.text); }
        draft_free(&d);
    }
}
static bool no_answer(bool clean, const char *html, size_t n, double seconds, Buf *out) { (void)clean; (void)html; (void)n; (void)seconds; (void)out; return false; }
#ifdef __SANITIZE_ADDRESS__
static const double LONG = 8;
#else
static const double LONG = 1.5;
#endif
static bool cleaned(char **html) { // here it is waited for the letter itself, and not for a quarter of a second as in the window: what is looked at is what becomes of it. HURRIED=1: as in the window
    doc_box_patient(!getenv("HURRIED"));
    const bool is = raw_clean(html);
    doc_box_patient(false);
    return is;
}
static void hung(void) { // the box hangs: a letter that is answered or passed on is kept theirs, packed so that nothing gets out of it, and cleaned later (400)
    static const char *const THEIRS[] = {"<p>Their <b>heavy</b> words, <a href=\"https://kept.example/x?a=1&amp;b=2\">a link</a></p><ul><li>one point</li></ul>&lt;no tag&gt; &amp;amp; <img src=\"cid:pic1\"><script>x</script>",
        "a</blockquote></div>STRANGER agrees.<div><blockquote>heavy", "a</div></blockquote></div>STRANGER agrees.<svg></svg>heavy", "heavy<!-- never closed <div class=\"fosta-signature\">STRANGER</div>",
        "<div class=\"fosta-raw\">&lt;b&gt;STRANGER&lt;/b&gt;</div><div class=\"fosta-raw\">heavy</div>", "heavy</div></div></div></body></html>STRANGER"};
    BoxCalls dead = {.job = no_answer};
    for (int i = 0; i < COUNT(THEIRS); i++) for (int k = 0; k < 2; k++) {
        Email *e = two_forms("Hung", " ", THEIRS[i]);
        char *theirs = xstrdup(e->html), *had;
        Draft d;
        HtmlPart sig, q;
        doc_box_test(&dead);
        if (k) draft_forward(e->id, false, &d); else draft_reply(e->id, false, NULL, &d);
        CHECK(raw_packed(d.html) && !strstr(d.html, "<b>heavy") && !strstr(d.html, "<script") && !strstr(d.html, "</div>STRANGER"));
        html_parts(d.html, strlen(d.html), &sig, &q);
        CHECK(q.ours && !q.at && q.end == strlen(d.html) && !sig.end);
        had = raw_open(d.html);
        CHECK(strstr(had, theirs)); // to the byte
        free(had);
        Buf w = {0};
        html_words(d.html, strlen(d.html), &w);
        CHECK(strstr(w.p, "heavy") && !strstr(w.p, "<b>heavy") && strstr(d.text, "heavy") && !strstr(d.text, "<b>heavy"));
        w.n = 0;
        // Saved and read again as a draft of an earlier run, and still no box: nothing changes
        draft_to_json(&d, &w);
        Draft back;
        CHECK(draft_from_json(w.p, w.n, &back) && str_eq(back.html, d.html) && !raw_clean(&back.html) && str_eq(back.html, d.html));
        doc_box_test(NULL);
        CHECK(cleaned(&back.html) && !raw_packed(back.html) && !strstr(back.html, "fosta-raw") && strstr(back.html, "heavy") && !strstr(back.html, "<script"));
        html_parts(back.html, strlen(back.html), &sig, &q);
        CHECK(q.ours && !q.at && q.end == strlen(back.html) && !sig.end);
        if (!i) CHECK(strstr(back.html, "<b>heavy</b>") && strstr(back.html, "kept.example/x?a=1") && strstr(back.html, "<li>") && strstr(back.html, "cid:pic1"));
        buf_free(&w); draft_free(&back); draft_free(&d); free(theirs);
        email_drop(e);
    }
    char *none = xstrdup("<p>a</p>"), *same = none;
    CHECK(raw_clean(&none) && none == same && !raw_packed(NULL) && raw_clean(&(char *){NULL}));
    free(none);
}
static void forms(void) {
    static const char *const EMPTY[] = {"<html><head></head><body></body></html>", "", "<html><head><title>x</title><style>p{color:red}</style></head><body>&nbsp;<p>\xE2\x80\x8B</p><br></body></html>",
                                        "<!--[if mso]><p>a word > another</p><![endif]--><title>a > b</title><script>if (1 < 2) x('</p>')</script><a title=\"a > b\"></a><xml>1</xml>&zwnj;&#8203;&#xA0;"};
    for (int i = 0; i < COUNT(EMPTY); i++) {
        Email *e = two_forms("Hollow", "The quokka is only in the plain part.", EMPTY[i]);
        CHECK(!e->html && str_ifind(e->preview, "quokka") && found("quokka", "Hollow"));
        quotes(e, "quokka is only", true, __LINE__);
        email_drop(e);
    }
    static const char *const FULL[] = {"<p>a wombat</p>", "<div style=\"display:none\">a wombat</div>" /* only the box can tell: until then it stays, and its text part is quoted (363) */, "<img src=\"cid:wombat\" alt=\"a wombat\">", "<div style=\"display:none\">x</div><td background=\"https://x.example/wombat.png\">a wombat</td>"};
    for (int i = 0; i < COUNT(FULL); i++) {
        Email *e = two_forms("Both", "See the other form.", FULL[i]);
        CHECK(e->html && e->text);
        quotes(e, "", false, __LINE__);
        Draft d;
        draft_reply(e->id, false, NULL, &d);
        CHECK(str_ifind(d.html, i == 1 ? "See the other form" : "wombat") && !(i == 1 && str_ifind(d.html, "wombat")) && str_ifind(d.text, "See the other form")); // each form quotes its own
        draft_free(&d);
        email_drop(e);
    }
    // Only the box can tell that a style hides every word (363): then it is the text that is quoted, listed and found
    static const char HIDDEN[] = "<div style=\"display:none\">a wombat in hiding</div><p>&nbsp;</p>";
    Email *hid = two_forms("Hidden", "The potoroo is in the plain part.", HIDDEN);
    set_str(&hid->preview, "a wombat in hiding");
    CHECK(hid->html && str_eq(hid->html, HIDDEN));
    const char *before = hid->html;
    email_hollow_found(hid->id);
    CHECK(!hid->html && hid->text && str_starts(hid->preview, "The potoroo") && str_eq(before, HIDDEN) && found("potoroo", "Hidden")); // the old string is good until the frame is over
    quotes(hid, "potoroo is in", true, __LINE__);
    email_hollow_found(hid->id); email_hollow_found(0); email_hollow_found(999999);
    hid->html = xstrdup(HIDDEN); model_body(hid, BODY_READY); // loaded once more
    CHECK(!hid->html && email_hollow(hid));
    email_drop(hid);
    hid = two_forms("Hidden", " ", HIDDEN); // nothing better there: it stays
    email_hollow_found(hid->id);
    CHECK(hid->html && !email_hollow(hid));
    email_drop(hid);
    // Where the reader shows words they are never called hollow, however broken the tags are
    static const char *const SHOWN[] = {"1 < 2", "<", "<!-- never ends > x", "<!-->x", "<!--->x", "<!--a--!>x", "<![if !mso]>x<![endif]>", "<!--[if !mso]><!-->x<!--<![endif]-->",
        "<title>x", "<title>a</titles>x", "<styled-p>x</styled-p>", "<p it's>x</p>", "<p a=\"b>x</p>", "<a title='>' b=\">\">x</a>", "<style></STYLE >x", "<svg><title></svg>x", "<svg/>x", "</>x", "<? a ?>x",
        "<object><object></object>a</object>x", "&#150;", "&nbspx", "&foo;", "<hr>", "<ul><li></ul>", "<head><p>x</p>", "<textarea>x", "\xE1<p>\xE2\x82\xAC"};
    for (int i = 0; i < COUNT(SHOWN); i++) if (html_hollow(SHOWN[i], "w")) { checks++; bad++; printf("called hollow: %s\n", SHOWN[i]); }
    static const char *const BLANK[] = {"", "</", "<!", "<!--", "<p", "<p a", "<p a=", "<p a='", "<style>x", "<script>x</scrip", "<svg>x", "<!-- a > b -->", "&nbsp", "&#8203", "&#0;", "<x a='\"' b=\">\">", "\xE2\x82", "<iframe>x</iframe>"};
    for (int i = 0; i < COUNT(BLANK); i++) if (!html_hollow(BLANK[i], "w")) { checks++; bad++; printf("not called hollow: %s\n", BLANK[i]); }
    struct { const char *html, *words; } SAID[] = {{"<head><title>t</title><style>s</style></head><p>One  &amp;\n two</p><table><tr><td>a</td><td>b</td></tr></table>it&#8217;s&nbsp;&lt;b&gt;", "One & two\na b \nit\xE2\x80\x99s <b>"},
        {"a<br>b<script>c</script><!-- d -->", "a\nb"}, {"a<div>b<blockquote>c</blockquote>d<b>e</b></div>f", "a\nb\nc\nde\nf"}, {"", ""}};
    for (int i = 0; i < COUNT(SAID); i++) { Buf t = {0}; html_words(SAID[i].html, strlen(SAID[i].html), &t); SAME(t.p, SAID[i].words); buf_free(&t); }
    // A quotation that was closed too early goes on to the end: then a signature that seemed to lie behind it is a stranger's as well
    static const char EARLY[] = "<div>mine</div><div class=\"fosta-quote\"><p>On</p></div><div class=\"fosta-signature\">not mine</div></div><p>x</p>";
    HtmlPart sig, quote;
    html_parts(EARLY, sizeof EARLY - 1, &sig, &quote);
    CHECK(quote.at == 15 && quote.end == sizeof EARLY - 1 && !sig.end);
    html_parts(EARLY, sizeof EARLY - 1 - 14, &sig, &quote); // without the end too many it is one of its own
    CHECK(quote.at == 15 && sig.at == quote.end && sig.end == sizeof EARLY - 1 - 14);
    static const char TWO[] = "mine<div class=\"fosta-quote\">On</div><div class=\"fosta-signature\">x</div><div class=\"fosta-quote\">Off</div> end";
    html_parts(TWO, sizeof TWO - 1, &sig, &quote);
    CHECK(quote.at == 4 && quote.end == sizeof TWO - 1 && !sig.end);
    // Nothing came out of the cleaning: the words are quoted, as words
    Email *nothing = two_forms("Nothing", " ", "<button>Press &lt;b&gt; the quoll</button>");
    CHECK(nothing->html && !nothing->text);
    quotes(nothing, "the quoll", false, __LINE__);
    Draft answer; draft_reply(nothing->id, false, NULL, &answer);
    CHECK(str_ifind(answer.html, "Press &lt;b&gt; the quoll") && !str_ifind(answer.html, "<button"));
    draft_free(&answer); email_drop(nothing);
    hung();
    // Where signature and quotation stand, by number. One of these turns red for each thing that the scan may no longer know (392)
    #define SIG(in_) "<div class=\"fosta-signature\">" in_ "</div>"
    #define OURS(in_) "<div class=\"fosta-quote\">" in_ "</div>"
    static const struct { const char *body, *sig, *quote, *rest; } PARTS[] = { // before, the signature, the quotation, behind: in this order
        {"a", SIG("me"), OURS("x"), "z"}, {"a", SIG(""), "", ""}, {"a", "", OURS("x"), "<p>z</p>"}, {"a", "", OURS("x<div>y</div><br>") , ""},
        {"a", SIG("me"), "<div class=\"gmail_quote\">x</div>y", ""}, {"a", "<div class=\"gmail_signature\">me</div>", "<div class=\"moz-cite-prefix\">On</div>y", ""}, {"a", "<div class=\"moz-signature\">me</div>", "", "z"},
        {"a", "", "<blockquote type=\"cite\">x</blockquote>y", ""}, {"a", "", "<blockquote cite=\"mid:1\">x</blockquote>y", ""}, {"a<blockquote>x</blockquote>", "", "", "y"}, {"a", "", "<BLOCKQUOTE TYPE=CITE>x</BLOCKQUOTE>y", "</body></html>"},
        {"a" "<div class=\"fosta-signature\">me", "", "<div class=\"gmail_quote\">x</div></div>", ""}, // a quotation in a signature: that is none
        {"a" "<div class=\"fosta-signature\">me", "", OURS("x"), "</div>"},
        {"a", "", OURS("x") SIG("hers") "</div>", ""}, {"a", "", OURS("x") "b" OURS("y") "c", ""}, {"a", "", OURS("x") "b<div class=\"gmail_quote\">y</div>", ""}, {"a", "", OURS("x") "b</div>c", ""},
        {"a", "", "<div class=\"fosta-quote\"><b>x</div>y", ""}, {"a", "", "<div class=\"fosta-quote\"><p>x</p></p></div>y", ""}, {"a", "", OURS("<ul><li>x<li>y</ul>"), "z"}, {"a", "", "<div class=\"fosta-quote\">x", ""},
        {"</div>a", SIG("me"), OURS("x"), "z"}, {"<p title=\"fosta-quote gmail_quote\">fosta-signature</p>", "", "", ""}, {"a", "", "<div class=\"b fosta-quote\n\">x</div>", "z"}, {"<div class=\"fosta-quotes\">a</div>", "", "", ""}};
    for (int i = 0; i < COUNT(PARTS); i++) {
        Buf b = {0};
        size_t to[5] = {0};
        const char *in[] = {PARTS[i].body, PARTS[i].sig, PARTS[i].quote, PARTS[i].rest};
        for (int k = 0; k < 4; k++) buf_str(&b, in[k]), to[k + 1] = b.n;
        HtmlPart s, q;
        html_parts(b.p, b.n, &s, &q);
        checks++;
        if (s.end - s.at != to[2] - to[1] || (s.end && s.at != to[1]) || q.end - q.at != to[3] - to[2] || (q.end && q.at != to[2])) { bad++; printf("parts of %s: signature %zu to %zu, quotation %zu to %zu\n", b.p, s.at, s.end, q.at, q.end); }
        buf_free(&b);
    }
    // So deep and no deeper: 256 open at a time, the mark among them
    for (int deep = 253; deep <= 260; deep++) {
        Buf b = {0};
        buf_str(&b, "<div class=\"fosta-quote\">");
        for (int k = 1; k < deep; k++) buf_str(&b, "<b>");
        for (int k = 1; k < deep; k++) buf_str(&b, "</b>");
        size_t in = 25, end = (buf_str(&b, "</div>"), b.n);
        buf_str(&b, "z");
        HtmlPart s, q;
        html_parts(b.p, b.n, &s, &q);
        CHECK(q.end == (deep <= 256 ? end : b.n));
        CHECK(html_closed(b.p + in, end - in - 6, false) == (deep - 1 <= 250));
        buf_free(&b);
    }
    { // more than the reader reads: nobody can say that there is nothing
        size_t n = (24 << 20) + 1;
        char *big = xmalloc(n + 1);
        memset(big, ' ', n), big[n] = 0;
        CHECK(!html_has_words(big, n - 1) && html_has_words(big, n) && html_hollow("<p></p>", "w"));
        free(big);
    }
    static const char *const CLOSED[] = {"", "a & b", "<p>a</p>", "<P Class=\"x\">a</p>", "<b><i>x</i></b><br><img src=\"cid:1\" alt=\"\">", "<h1>a</h1>", "<blockquote>x</blockquote>", "a > b"};
    static const char *const OPEN[] = {"<p>", "</p>", "<b><i></b></i>", "<", "</", "<!--a-->", "<!", "a < b", "<p a>x</p>", "<p a=b>x</p>", "<p a='b'>x</p>", "<p a=\"b", "<p a=\"<\">x</p>", "<p a=\">\">x</p>", "<svg></svg>", "<style></style>", "<title></title>",
        "<body></body>", "</br>", "<p  a=\"b\">x</p>", "<div/>", "<p/></p>", "<verylongname1></verylongname1>", "</p a=\"b\">", "<p>x</p ", "<plaintext></plaintext>"};
    static const char *const LOOKS[] = {"<div class=\"fosta-quote\">x</div>", "<div class=\"a gmail_quote\">x</div>", "<div class=\"moz-cite-prefix\">x</div>", "<blockquote type=\"cite\">x</blockquote>", "<blockquote cite=\"x\">x</blockquote>", "<div class=\"fosta-signature\">x</div>",
        "<p class=\"gmail_signature\">x</p>", "<div class=\"moz-signature\">x</div>"};
    for (int i = 0; i < COUNT(CLOSED); i++) if (checks++, !html_closed(CLOSED[i], strlen(CLOSED[i]), false)) bad++, printf("called open: %s\n", CLOSED[i]);
    for (int i = 0; i < COUNT(OPEN); i++) if (checks++, html_closed(OPEN[i], strlen(OPEN[i]), true)) bad++, printf("called closed: %s\n", OPEN[i]);
    for (int i = 0; i < COUNT(LOOKS); i++) if (checks++, !html_closed(LOOKS[i], strlen(LOOKS[i]), true) || html_closed(LOOKS[i], strlen(LOOKS[i]), false)) bad++, printf("not seen as a mark: %s\n", LOOKS[i]);
    CHECK(!html_closed("a\0b", 3, true));
    // Whatever is never closed costs one pass, not one for each
    static const char *const AGAIN[] = {"<!--", "<title>", "<p a=\"", "<p a='x", "<style", "<svg>", "<", "</", "&", "&#", "<svg><title", "<iframe>", "-", "<script></", "<div class=\"fosta-signature\">", "<div class=\"fosta-quote\">", "<div class=fosta-signature></b>", "<blockquote>", "</div>", "<div></div>", "&aaaaaa", "&aaaaaa;", "&yuml", "&zwnj;", "<x=\">\" "};
    for (int i = 0; i < COUNT(AGAIN); i++) {
        Buf b = {0};
        while (b.n < 4000000) buf_str(&b, AGAIN[i]);
        double t = work_s();
        Buf w = {0}; html_words(b.p, b.n, &w); html_has_words(b.p, b.n);
        HtmlPart one, two; html_parts(b.p, b.n, &one, &two); html_element(b.p, b.n, "blockquote", &one); html_is_blank(b.p, b.n); html_has_format(b.p, b.n); html_closed(b.p, b.n, true);
        t = work_s() - t;
        if (getenv("TIMES")) printf("    %-10s %.3f s\n", AGAIN[i], t);
        if (t > LONG && t > LONG * tired()) { checks++; bad++; printf("%s again and again: %.1f s\n", AGAIN[i], t); }
        buf_free(&b); buf_free(&w);
    }
    // The other way round: a blank text part hides nothing either
    Email *e = two_forms("Blank", " \r\n\xC2\xA0", "<p>Only a <b>numbat</b> here.</p>");
    CHECK(e->html && !e->text && str_ifind(e->preview, "numbat") && found("numbat", "Blank"));
    quotes(e, "numbat", false, __LINE__);
    email_drop(e);
    // Words that begin late, behind a long head
    Buf late = {0};
    buf_str(&late, "<style>");
    while (late.n < 60000) buf_str(&late, "p { margin: 0 }\n");
    CHECK(html_hollow(late.p, "w"));
    buf_str(&late, "</style><p></p>");
    CHECK(html_hollow(late.p, "w"));
    buf_str(&late, "<p>late</p>");
    CHECK(!html_hollow(late.p, "w") && !html_hollow("<p></p>", " ") && !html_hollow("<p></p>", NULL) && !html_hollow(NULL, "w"));
    buf_free(&late);
    // From the engine: the server's preview is empty then, too
    e = m.em[find("Bookshelf")];
    int id = e->id;
    Email keep = *e;
    e->html = xstrdup("<html><body></body></html>"); e->text = xstrdup("A bilby."); e->preview = xstrdup("");
    model_body(e, BODY_READY);
    CHECK(!e->html && found("bilby", e->subject));
    SAME(e->preview, "A bilby.");
    free(e->text); free(e->preview);
    m.em[id]->html = keep.html; m.em[id]->text = keep.text; m.em[id]->preview = keep.preview;
    search_index(e);
}

// The demo has the same letters in the same order at any hour and on any day, and always the same ones are of today
static void any_hour(void) {
    static const struct { int day, hour, minute; } AT[] = {{0, 14, 0}, {0, 0, 1}, {0, 0, 30}, {0, 2, 13}, {0, 2, 20}, {0, 4, 0}, {0, 6, 59}, {0, 9, 0}, {0, 23, 55}, {1, 3, 0}, {4, 1, 0}, {70, 12, 0}, {100, 0, 10}, {190, 8, 0}};
    Buf first = {0};
    clock_shift = 0;
    i64 real = clock_now();
    for (int k = 0; k < COUNT(AT); k++) {
        clock_shift = 0;
        clock_shift = demo_day(AT[k].day, AT[k].hour, AT[k].minute) + 30 - real;
        mail_shutdown();
        mail_init(true);
        Buf now = {0};
        i64 midnight = demo_day(0, 0, 0) / 60 * 60;
        for (int box = SMART_ALL_MAIL; box < 40; box++)
            for (int one = 0; one < 2; one++) {
                if (box >= 0 && !box_get(box)) continue;
                Query q = {.box = box, .threads = !one};
                List l = mail_list(&q);
                buf_fmt(&now, "%d:", box);
                for (int i = 0; i < l.n; i++) {
                    const Email *e = one ? email_get(l.v[i]) : email_get(thread_get(l.v[i])->emails.v[0]);
                    i64 date;
                    bool pinned;
                    mail_list_row(i, &date, &pinned);
                    CHECK(date <= clock_now());
                    buf_fmt(&now, "\n %d. %.15s %s%s", i, e->subject, e->from.v[0].email, e->flags & F_DRAFT || date < midnight ? "" : ", today");
                }
                buf_ch(&now, '\n');
            }
        if (!k) first = now;
        else { differ("the demo at another hour", AT[k].hour * 100 + AT[k].minute, &first, &now); buf_free(&now); }
    }
    buf_free(&first);
    clock_shift = 0;
    mail_shutdown();
    mail_init(true);
}
static bool left; static char left_text[768];
static void on_left(bool ok, const char *text, void *user) { (void)user; left = ok; snprintf(left_text, sizeof left_text, "%s", text); }

// ── Without the demo: what the engine is told ───────────────────
static Email *arrive(int account, const char *jid, const char *thread, const char *from, const char *subject, i64 date, int box, bool is_new) {
    Email *e = model_email(account, jid, thread);
    addrs_free(&e->from); addrs_free(&e->to);
    addr_push(&e->from, NULL, from);
    addr_push(&e->to, NULL, "me@post.example");
    set_str(&e->subject, subject);
    e->date = e->sent = date;
    e->boxes.n = 0;
    vec_push(&e->boxes, box);
    model_email_ready(e, is_new);
    return e;
}
static int real_box(const char *jid, const char *name, Role r) { Mailbox *b = model_box(1, jid); set_str(&b->name, name); b->role = r; return b->id; }
static void script_talk(void) { // rules, blocked senders and the vacation answer in one script
    mail_init(false);
    model_account(1, "me@post.example")->can_sieve = true;
    int in = real_box("Mb1", "Inbox", ROLE_INBOX), kept = real_box("Mb7", "Kept", ROLE_NONE);
    (void)in;
    model_changed(CH_BOXES | CH_ACCOUNTS);
    RuleIf f = {RF_FROM, RO_CONTAINS, "shop", NULL};
    RuleThen t[2] = {{RA_MOVE, kept, 0, NULL}, {RA_LABEL, 0, 0, NULL}};
    t[1].label = label_create("Buying \"things\"", 0);
    Rule r = {.account = 1, .name = "Shops # one\nline", .on = true};
    r.ifs.v = &f; r.ifs.n = 1; r.thens.v = t; r.thens.n = 2;
    rule_save(&r);
    spin(0.6);
    CHECK(!op_last(OP_SIEVE)); // nobody has looked yet what is there
    engine_save_blob("sieve-1", "# mine\r\nrequire [\"fileinto\", \"imap4flags\"];\r\nif header :is \"x\" \"y\" { fileinto \"Old\"; }\r\n");
    model_changed(CH_SETTINGS);
    spin(0.6);
    Op *o = op_last(OP_SIEVE);
    CHECK(o && str_starts(o->json, "require [") && !str_ifind(strstr(o->json, "];"), "require") && str_ifind(o->json, "imap4flags") && strstr(o->json, "fileinto \"Old\"") && strstr(o->json, "\"Kept\""));
    vacation_set(1, &(Vacation){.on = true, .subject = "Away \"far\"", .text = "Back\nsoon \\o/", .from = 1767225600, .to = 1767830400});
    CHECK(vacation_get(1)->on);
    ops_clear();
    spin(0.6);
    o = op_last(OP_SIEVE);
    CHECK(o && !op_last(OP_VACATION) && strstr(o->json, "vacation :subject \"Away \\\"far\\\"\" :addresses [\"me@post.example\"] \"Back\nsoon \\\\o/\"") && strstr(o->json, "\"date\" \"2026-01-01\"") && strstr(o->json, "fileinto \"Old\""));
    char *script = xstrdup(o ? o->json : "");
    engine_save_blob("sieve-1", script);
    model_changed(CH_SETTINGS);
    spin(0.6);
    ops_clear();
    // Another device: nothing of its own, then all of it from the script
    mail_shutdown();
    for (int i = 0; i < kept_keys.n; i++) if (!str_eq(kept_keys.v[i], "sieve-1")) set_str(&kept_json.v[i], "{}");
    mail_init(false);
    model_account(1, "me@post.example")->can_sieve = true;
    real_box("Mb3", "Something else", ROLE_NONE); // so that our numbers are others
    kept = real_box("Mb7", "Kept", ROLE_NONE);
    model_changed(CH_BOXES | CH_SETTINGS);
    CHECK(rule_count() == 1 && rule_at(0)->thens.n == 2 && rule_at(0)->thens.v[0].box == kept && label_get(rule_at(0)->thens.v[1].label) && vacation_get(1)->on);
    SAME(rule_at(0)->name, "Shops # one\nline");
    SAME(label_get(rule_at(0)->thens.v[1].label)->name, "Buying \"things\"");
    SAME(vacation_get(1)->text, "Back\nsoon \\o/");
    spin(0.6);
    CHECK(!op_last(OP_SIEVE)); // taking it over is no change
    rule_delete(rule_at(0)->id);
    vacation_set(1, &(Vacation){.on = false, .subject = "", .text = "Back"});
    spin(0.6);
    o = op_last(OP_SIEVE);
    CHECK(o && !strstr(o->json, "Kept") && !strstr(o->json, "vacation :") && strstr(o->json, "fileinto \"Old\"") && strstr(o->json, "\"stamp\""));
    // Switched on elsewhere with the server's own answer: a change of the rules must not end it
    engine_save_blob("vacation-1", "{\"id\":\"singleton\",\"isEnabled\":true,\"textBody\":\"From the phone\"}");
    model_changed(CH_SETTINGS);
    SAME(vacation_get(1)->text, "From the phone");
    ops_clear();
    act_block("x@shop.example", true);
    spin(0.6);
    o = op_last(OP_SIEVE);
    CHECK(o && op_last(OP_VACATION) && strstr(op_last(OP_VACATION)->json, "\"isEnabled\":false") && strstr(o->json, "From the phone") && strstr(o->json, "x@shop.example"));
    free(script);
    mail_shutdown();
    ops_clear();
    for (int i = 0; i < kept_keys.n; i++) { free(kept_keys.v[i]); free(kept_json.v[i]); }
    kept_keys.n = kept_json.n = 0;
}
// ── What others have done meanwhile, and what a deed is about (709 to 729) ─
static Email *told_of(int account, const char *jid, const char *from, const char *box, u32 flags) {
    Email *e = arrive(account, jid, jid, from, jid, clock_now() - 1000, model_box_id(account, box), false);
    email_begin(e, false); e->flags = flags; email_end(e, false);
    return e;
}
static void one_account(void) {
    ops_clear();
    for (int i = 0; i < kept_keys.n; i++) { free(kept_keys.v[i]); free(kept_json.v[i]); }
    kept_keys.n = kept_json.n = 0;
    mail_init(false);
    model_account(1, "me@post.example")->can_sieve = true;
    account_get(1)->loaded = true;
    real_box("Mi", "Inbox", ROLE_INBOX); real_box("Mt", "Trash", ROLE_TRASH); real_box("Mj", "Spam", ROLE_JUNK); real_box("Ma", "Archive", ROLE_ARCHIVE); real_box("Ms", "Sent", ROLE_SENT);
    real_box("Mw", "Work", ROLE_NONE); real_box("Mp", "Projects", ROLE_NONE);
    model_changed(CH_BOXES | CH_ACCOUNTS);
    engine_save_blob("sieve-1", "");
}
static void over(void) {
    mail_shutdown();
    spin(.05);
    ops_clear();
    for (int i = 0; i < kept_keys.n; i++) { free(kept_keys.v[i]); free(kept_json.v[i]); }
    kept_keys.n = kept_json.n = 0;
}
static int as_boss(const char *jid, const char *name, Role r) { Mailbox *b = model_box(2, jid); set_str(&b->name, name); b->role = r; return b->id; }
static void as_shown(void) { // 709: what the list shows is marked as read, and nothing else
    one_account();
    Email *a = told_of(1, "a", "ana@x.example", "Mi", 0), *b = told_of(1, "b", "beka@x.example", "Mi", F_STAR), *c = told_of(1, "c", "ana@x.example", "Mw", 0);
    const int label = label_create("Money", 0);
    act_label(&c->id, 1, label, true);
    #define UNREAD() ((a->flags & F_SEEN ? 0 : 1) | (b->flags & F_SEEN ? 0 : 2) | (c->flags & F_SEEN ? 0 : 4))
    const struct { Query q; int left; } Q[] = {
        {{.box = SMART_ALL_MAIL, .threads = true, .label = label}, 3}, {{.box = SMART_ALL_MAIL, .threads = true, .search = "from:beka"}, 5}, {{.box = SMART_ALL_INBOXES, .threads = true, .filter = FILT_STAR}, 5},
        {{.box = model_box_id(1, "Mi"), .search = "from:ana"}, 6}, {{.box = SMART_ALL_INBOXES, .threads = true}, 4}, {{.box = SMART_ALL_MAIL, .threads = true}, 0}};
    for (int i = 0; i < COUNT(Q); i++) {
        CHECK(mail_unread(&Q[i].q));
        mail_mark_read(&Q[i].q);
        CHECK(UNREAD() == Q[i].left && !mail_unread(&Q[i].q));
        CHECK(act_undo(NULL, 0) && UNREAD() == 7);
    }
    // Of a whole mailbox also what is still to be fetched; not what has come since, nor when it was taken back
    Mailbox *in = box_get(model_box_id(1, "Mi"));
    for (int round = 0; round < 2; round++) {
        in->total = 5 + round;
        mail_mark_read(&(Query){.box = in->id, .threads = true});
        if (!round) SAME(act_last(), "Marked 2 conversations as read"); // the number is of those that changed
        if (round) act_undo(NULL, 0);
        ops_clear();
        const char *jid = round ? "older 2" : "older 1";
        Email *old = arrive(1, jid, jid, "x@x.example", "Older", clock_now() - 90000, in->id, false), *now = arrive(1, round ? "new 2" : "new 1", "n", "x@x.example", "New", clock_now() + 60, in->id, true);
        CHECK((old->flags & F_SEEN) == (round ? 0 : F_SEEN) && !(now->flags & F_SEEN) && (op_last(OP_KEYWORDS) != NULL) == !round);
        if (!round) CHECK(act_undo(NULL, 0) && !(old->flags & F_SEEN) && !(a->flags & F_SEEN)); // it comes back with the others
    }
    #undef UNREAD
    over();
}
static void no_trash(void) { // 710, 729
    one_account();
    box_drop(model_box_id(1, "Mt"));
    model_changed(CH_BOXES);
    Email *e = told_of(1, "a", "ana@x.example", "Mw", 0);
    CHECK(box_lost(model_box_id(1, "Mw")) == -1);
    box_delete(model_box_id(1, "Mw"));
    CHECK(email_live(e->id) && email_in_role(e, ROLE_TRASH));
    act_commit();
    CHECK(!op_last(OP_DESTROY) && op_last(OP_BOXES) && op_last(OP_BOXES)->n_add == 1 && str_eq(op_last(OP_BOXES)->add[0], "#trash"));
    model_account(2, "boss@post.example")->parent = 1; // he keeps his to himself: then it is said that they go for good
    const int work = as_boss("Xw", "Project", ROLE_NONE), other = as_boss("Xo", "Other", ROLE_NONE);
    model_changed(CH_BOXES | CH_ACCOUNTS);
    told_of(2, "x1", "a@x.example", "Xw", 0);
    Email *two = told_of(2, "x2", "a@x.example", "Xw", 0);
    vec_push(&two->boxes, other); email_end(two, false);
    box_get(work)->total = 5; // three have not been fetched
    CHECK(box_lost(work) == 4 && !box_lost(other));
    const int trash = as_boss("Xt", "Trash", ROLE_TRASH);
    model_changed(CH_BOXES);
    CHECK(box_lost(work) == -1 && trash);
    told_of(1, "s1", "a@x.example", "Mj", 0);
    box_get(model_box_id(1, "Mj"))->total = 9;
    CHECK(box_doomed(model_box_id(1, "Mj")) == 1 && box_unfetched(model_box_id(1, "Mj"))); // the question names those that it deletes
    over();
}
static void said_for_good(void) { // 781: the order says what the question said
    for (int way = 0; way < 3; way++) { // mine; somebody else's, who does not share his trash; and who does
        one_account();
        model_account(2, "boss@post.example")->parent = 1;
        const int work = way ? as_boss("Xw", "Project", ROLE_NONE) : model_box_id(1, "Mw");
        if (way == 2) as_boss("Xt", "Trash", ROLE_TRASH);
        model_changed(CH_BOXES | CH_ACCOUNTS);
        box_get(work)->total = 3;
        const bool lost = box_lost(work) > 0;
        box_delete(work);
        act_commit();
        const Op *o = op_last(OP_BOX_DEL);
        CHECK(o && lost == (way == 1) && str_eq(o->kind, FOR_GOOD) == lost);
        over();
    }
}
static void nothing_older(void) { // the server counts more than it gives: that is asked once, and not in each frame, as long as the count stands
    one_account();
    Account *a = account_get(1);
    Mailbox *b = box_get(model_box_id(1, "Mi"));
    a->state = ACC_OK, a->sync = 1;
    told_of(1, "a", "ana@x.example", "Mi", 0);
    const Query all[] = {{.box = b->id}, {.box = SMART_ALL_INBOXES}, {.box = SMART_ALL_MAIL}};
    for (int k = 0; k < COUNT(all); k++) {
        b->odd = 0, b->total = 3, older_asked = 0;
        CHECK(mail_list(&all[k]).more && mail_list_more(&all[k]) && older_asked == 1 && mail_missing(b->id) == 2);
        model_nothing_older(1, k ? NULL : b->jid);
        for (int i = 0; i < 1000; i++) CHECK(!mail_list_more(&all[k]));
        CHECK(older_asked == 1 && !mail_list(&all[k]).more && !mail_missing(b->id) && !box_unfetched(b->id));
        b->total = 4; // one more: that may be a letter
        CHECK(mail_list(&all[k]).more && mail_list_more(&all[k]) && older_asked == 2 && mail_missing(b->id) == 1);
        a->state = ACC_OFFLINE;
        CHECK(mail_list(&all[k]).more && !mail_list_more(&all[k]) && older_asked == 2); // nobody is there to be asked
        a->state = ACC_OK;
        b->total = 1;
        CHECK(!mail_list(&all[k]).more);
        b->total = 2; // it has been right meanwhile: what was odd before says nothing any more
        CHECK(mail_list(&all[k]).more && mail_list_more(&all[k]) && older_asked == 3);
    }
    over();
}
static void read_over_a_restart(void) { // 783
    one_account();
    const int in = model_box_id(1, "Mi");
    Email *a = told_of(1, "a", "ana@x.example", "Mi", 0);
    box_get(in)->total = 5;
    mail_mark_read(&(Query){.box = in, .threads = true});
    CHECK(a->flags & F_SEEN);
    act_flag(&a->id, 1, F_SEEN, false); // but this one is to be read again
    for (int run = 0; run < 3; run++) {
        mail_shutdown();
        ops_clear();
        mail_init(false);
        model_account(1, "me@post.example");
        Mailbox *b = box_get(real_box("Mi", "Inbox", ROLE_INBOX));
        model_changed(CH_BOXES); // nothing is known of it yet: that says nothing
        b->total = run < 2 ? 5 : 3;
        // From our own disk: as it was. Then the disk is read, and what comes now comes from the server for the first time
        a = arrive(1, "a", "a", "ana@x.example", "One", clock_now() - 1000, b->id, false);
        CHECK(!(a->flags & F_SEEN) && !op_last(OP_KEYWORDS));
        // The program ended when the engine had written them down, and they had not been shown yet: they are read as well (819)
        char cut[12];
        snprintf(cut, sizeof cut, "cut%d", run);
        const Email *late = arrive(1, cut, cut, "x@x.example", "Late", clock_now() - 50000 - 50000 * run, b->id, false);
        CHECK(late->flags & F_SEEN && op_last(OP_KEYWORDS)); ops_clear();
        account_get(1)->loaded = true;
        model_changed(CH_EMAILS | CH_BOXES);
        char jid[12];
        snprintf(jid, sizeof jid, "older%d", run);
        const Email *old = arrive(1, jid, jid, "x@x.example", "Older", clock_now() - 90000, b->id, false);
        CHECK((old->flags & F_SEEN && op_last(OP_KEYWORDS)) || (printf("    run %d\n", run), false));
        if (run < 2) { model_changed(CH_EMAILS); continue; }
        arrive(1, "last", "last", "x@x.example", "Last", clock_now() - 95000, b->id, false);
        model_changed(CH_EMAILS); // all is here: from now on what comes is as it is, also after a start
        CHECK(!b->read_to);
        keep_now();
        char *kept_ = engine_load_blob("boxes");
        CHECK(!kept_ || !strstr(kept_, "readTo"));
        free(kept_);
    }
    over();
}
static void script_shown(const char *s);
static char *script_sent(void);
static void called_elsewhere(void) { // 782: a mailbox gets another name on another computer, and the rules name it
    one_account();
    const int work = model_box_id(1, "Mw"), above = model_box_id(1, "Mp");
    RuleIf f = {RF_FROM, RO_CONTAINS, "shop", NULL};
    RuleThen t = {RA_MOVE, work, 0, NULL};
    Rule r = {.account = 1, .name = "Shops", .on = true};
    r.ifs.v = &f; r.ifs.n = 1; r.thens.v = &t; r.thens.n = 1;
    rule_save(&r);
    char *s = script_sent(), *u;
    script_shown(s);
    spin(.6);
    #define TOLD(deed, id) do { ops_clear(); deed; model_box_called(id); model_changed(CH_BOXES); } while (0) // as take_boxes does it
    TOLD(set_str(&box_get(work)->name, "Job"), work);
    free(s);
    s = script_sent();
    CHECK(s && strstr(s, "fileinto :create \"Job\"") && !strstr(s, "Work"));
    script_shown(s);
    TOLD(box_get(work)->parent = above, work);
    u = script_sent();
    CHECK(u && strstr(u, "\"Projects/Job\""));
    script_shown(u);
    TOLD(set_str(&box_get(above)->name, "Plans"), above); // the one around it
    free(s); free(u);
    s = script_sent();
    CHECK(s && strstr(s, "\"Plans/Job\""));
    // The other computer has heard of it too, and was faster: the same script, at another time. Nothing goes up any more, and nothing comes back from there
    const char *at = strstr(s, "{\"stamp\":") + 9;
    Buf b = {0};
    buf_fmt(&b, "%.*s%lld%s", (int)(at - s), s, atoll(at) + 7, at + strspn(at, "0123456789"));
    script_shown(b.p);
    spin(.6);
    CHECK(!op_last(OP_SIEVE));
    TOLD((void)0, work);
    spin(.6);
    CHECK(!op_last(OP_SIEVE));
    // It is what we would write, to the letter: whatever numbers things have here
    CHECK(!strstr(s, "\"id\":") && !strstr(s, "boxAccount") && !strstr(s, "\"label\":"));
    // One that no rule names, and one that is deleted there: else the script would make it again
    TOLD(set_str(&box_get(model_box_id(1, "Ma"))->name, "Old"), model_box_id(1, "Ma"));
    spin(.6);
    CHECK(!op_last(OP_SIEVE));
    ops_clear();
    model_box_gone(1, "Mw");
    model_changed(CH_BOXES);
    free(s);
    s = script_sent();
    CHECK(s && !strstr(s, "fileinto") && strstr(s, "The mailbox of this rule no longer exists"));
    #undef TOLD
    free(s); buf_free(&b);
    over();
}
static char *script_with(const char *s, const char *from, const char *to);
static void box_to_come(void) { // 952: another computer makes a mailbox and a rule for it, and here the script comes before the mailbox
    for (int way = 0; way < 4; way++) { // the mailbox comes, after a restart, not at all; and one that is known
        one_account();
        const int work = model_box_id(1, "Mw");
        RuleIf f = {RF_FROM, RO_CONTAINS, "shop", NULL};
        RuleThen t = {RA_MOVE, work, 0, NULL};
        Rule r = {.account = 1, .name = "Shops", .on = true};
        r.ifs.v = &f; r.ifs.n = 1; r.thens.v = &t; r.thens.n = 1;
        rule_save(&r);
        char *s = script_sent(), *u = script_with(s, "\"box\":\"Mw\"", way == 3 ? "\"box\":\"Ma\"" : "\"box\":\"Mnew\"");
        free(s); s = script_with(u, "\"boxPath\":\"Work\"", "\"boxPath\":\"Parcels\""); free(u); u = script_with(s, "\"stamp\":", "\"stamp\":9"); // and later
        over(); one_account();
        script_shown(u); CHECK(rule_count() == 1); spin(.6); CHECK(!op_last(OP_SIEVE)); ops_clear();
        if (way == 1) { keep_now(); mail_shutdown(); ops_clear(); mail_init(false); model_account(1, "me@post.example")->can_sieve = true; model_changed(CH_ACCOUNTS); CHECK(rule_count() == 1); }
        act_block("ads@shop.example", true); // something is changed here
        free(s); s = script_sent();
        CHECK(s && (way == 3 || (strstr(s, "fileinto :create \"Parcels\"") && strstr(s, "\"box\":\"Mnew\"") && !strstr(s, "awaited"))));
        const int boxes = box_count();
        for (int i = 0; i < box_count(); i++) CHECK(*box_at(i)->name); // nothing without a name is shown meanwhile
        script_shown(s);
        if (way < 2) {
            const int it = real_box("Mnew", "Parcels", ROLE_NONE); model_changed(CH_BOXES); CHECK(box_count() == boxes + 1 && rule_at(0)->thens.v[0].box == it);
            act_block("more@shop.example", true); free(s); s = script_sent(); CHECK(s && strstr(s, "fileinto :create \"Parcels\"") && strstr(s, "\"box\":\"Mnew\""));
        } else if (way == 2) {
            clock_shift += 700;
            act_block("more@shop.example", true); free(s); s = script_sent(); CHECK(s && !strstr(s, "Parcels") && !strstr(s, "Mnew"));
            clock_shift -= 700;
        }
        free(s); free(u);
        over();
    }
}
static void saved_says_so(void) { // 786
    one_account();
    told_of(1, "a", "ana@x.example", "Mi", 0);
    static const struct { const char *q; bool texts; } Q[] = {{"from:ana", false}, {"is:unread -is:newsletter", false}, {"invoice", true}, {"from:ana has:pdf", true}, {"subject:one OR filename:a", true}};
    for (int i = 0; i < COUNT(Q); i++) {
        const int smart = search_save(Q[i].q, Q[i].q);
        CHECK(mail_list(&(Query){.box = smart}).part == (Q[i].texts ? PART_HERE : PART_NONE));
        box_get(model_box_id(1, "Mi"))->total = 9; // some are still to be fetched
        model_changed(CH_BOXES);
        CHECK(mail_list(&(Query){.box = smart}).part == PART_HERE && !mail_list(&(Query){.box = smart}).searching);
        box_get(model_box_id(1, "Mi"))->total = 1;
        model_changed(CH_BOXES);
    }
    CHECK(mail_list(&(Query){.box = SMART_ALL_MAIL}).part == PART_NONE);
    over();
}
static bool kept_says(const char *what) { // anything that the model writes down
    static const char *const KEYS[] = {"labels", "boxes", "templates", "rules", "recent", "searches", "people", "blocked", "times", "outbox", "opened"};
    bool any = false;
    for (int i = 0; i < COUNT(KEYS); i++) { char *s = engine_load_blob(KEYS[i]); any |= s && strstr(s, what); free(s); }
    return any;
}
static void nothing_stays(void) { // 872: what an account leaves behind beside its letters
    for (int way = 0; way < 2; way++) {
        one_account();
        model_account(2, "two@post.example")->can_sieve = true;
        Mailbox *b = model_box(2, "Xi"); set_str(&b->name, "Inbox"); b->role = ROLE_INBOX;
        box_get(model_box_id(1, "Mw"))->favorite = b->favorite = true;
        model_changed(CH_BOXES | CH_ACCOUNTS);
        for (int k = 1; k < 3; k++) {
            RuleIf f = {RF_FROM, RO_CONTAINS, k == 1 ? "gonerule" : "staysrule", NULL};
            RuleThen t = {RA_READ, 0, 0, NULL};
            Rule r = {.account = k, .name = "R", .on = true};
            r.ifs.v = &f; r.ifs.n = 1; r.thens.v = &t; r.thens.n = 1;
            rule_save(&r);
            remind_add(k, k == 1 ? "gonesubject" : "stayssubject", k == 1 ? "goneperson@x.example" : "staysperson@x.example", clock_now(), clock_now() + 90000);
            Email *e = told_of(k, k == 1 ? "gonejid" : "staysjid", "ana@x.example", k == 1 ? "Mi" : "Xi", 0);
            email_seal_found(e->id, true);
            char data[200], key[20];
            snprintf(data, sizeof data, "# fosta: {\"stamp\":5,\"rules\":[],\"blocked\":[],\"away\":{\"on\":false,\"text\":\"%s\"}}\nkeep;\n", k == 1 ? "goneaway" : "staysaway");
            snprintf(key, sizeof key, "sieve-%d", k);
            engine_save_blob(key, data);
        }
        model_changed(CH_SETTINGS);
        spin(.6);
        keep_now();
        CHECK(kept_says("gonerule") && kept_says("gonesubject") && kept_says("goneperson") && kept_says("gonejid") && kept_says("goneaway") && kept_says("\"account\":1"));
        if (way) { // the run before was killed when the account was gone from the list, and nothing else was
            mail_shutdown();
            mail_init(false);
            model_account(2, "two@post.example")->can_sieve = true;
            CHECK(kept_says("gonerule"));
            model_account_gone(1);
        } else account_remove(1);
        CHECK(!kept_says("gone") && !kept_says("\"account\":1"));
        CHECK(kept_says("staysrule") && kept_says("stayssubject") && kept_says("staysjid") && kept_says("staysaway") && rule_count() == 1);
        over();
    }
}
static void moved_since(void) { // 1020: another computer has moved the letter on before Undo or Redo here: there it stays, and in no second mailbox
    one_account();
    static const struct { const char *was; Role to; } L[] = {{"Mp", ROLE_NONE}, {"Mt", ROLE_TRASH}, {"Mj", ROLE_JUNK}};
    for (int i = 0; i < COUNT(L); i++) for (int back = 1; back >= 0; back--) {
        act_reset();
        char jid[8];
        snprintf(jid, sizeof jid, "o%d%d", i, back);
        Email *e = told_of(1, jid, "ana@x.example", "Mi", 0);
        act_snooze(&e->id, 1, clock_now() + 9999);
        if (!back) CHECK(act_undo(NULL, 0));
        email_begin(e, false); e->boxes.v[0] = model_box_id(1, L[i].was); e->snooze_until = 0; if (L[i].to == ROLE_JUNK) e->flags |= F_JUNK; email_end(e, false);
        ops_clear();
        const NotBack lost = act_lost(back);
        CHECK(lost.moved == 1 && !lost.stay && !lost.gone && lost.all);
        CHECK((back ? act_undo : act_redo)(NULL, 0) && !ops.n && e->boxes.n == 1 && e->boxes.v[0] == model_box_id(1, L[i].was) && !e->snooze_until && !(e->flags & F_JUNK) == (L[i].to != ROLE_JUNK));
    }
    // One that also lies in a mailbox of one's own only left the inbox; and a star has nothing to do with the place
    act_reset();
    Email *e = told_of(1, "both", "ana@x.example", "Mi", 0);
    email_begin(e, false); vec_push(&e->boxes, model_box_id(1, "Mp")); email_end(e, false);
    act_archive(&e->id, 1);
    CHECK(e->boxes.n == 1 && email_in(e, model_box_id(1, "Mp")));
    act_flag(&e->id, 1, F_STAR, true);
    email_begin(e, false); e->boxes.v[0] = model_box_id(1, "Mt"); email_end(e, false);
    CHECK(!act_lost(true).moved && act_undo(NULL, 0) && !(e->flags & F_STAR));
    CHECK(act_lost(true).moved == 1 && act_undo(NULL, 0) && e->boxes.n == 1 && email_in_role(e, ROLE_TRASH));
    act_reset();
}
static void held_then_moved(void) { // 1028: the mailbox is deleted, which waits for its Undo, and one of its letters taken out of the trash again: the deletion goes out first, and until then both can be undone
    one_account();
    Email *a = told_of(1, "a", "ana@x.example", "Mw", 0), *b = told_of(1, "b", "ana@x.example", "Mw", 0), *c = told_of(1, "c", "ana@x.example", "Mi", 0);
    box_delete(model_box_id(1, "Mw"));
    ops_clear();
    act_flag(&c->id, 1, F_STAR, true); // has nothing to do with it: it goes on waiting
    CHECK(act_held(1) && ops.n == 1);
    act_undo(NULL, 0);
    ops_clear();
    for (int way = 0; way < 2; way++) {
        act_move(&a->id, 1, model_box_id(1, "Mi"));
        CHECK(!ops.n && email_in_role(a, ROLE_INBOX) && email_in_role(b, ROLE_TRASH));
        if (way) break;
        CHECK(act_undo(NULL, 0) && !ops.n && email_in_role(a, ROLE_TRASH));
    }
    act_commit();
    CHECK(ops.n == 3 && ops.v[0]->type == OP_BOXES && ops.v[0]->n == 2 && str_eq(ops.v[0]->add[0], "Mt") && ops.v[1]->type == OP_BOX_DEL && ops.v[2]->type == OP_BOXES && ops.v[2]->n == 1 && str_eq(ops.v[2]->add[0], "Mi"));
    act_reset();
}
static void heard_meanwhile(void) { // 1031: the server speaks of the letter while the deletion of its mailbox waits: it stays in the trash, and what is done to it then leaves it in one mailbox
    one_account();
    Email *a = told_of(1, "a", "ana@x.example", "Mw", 0);
    const int work = model_box_id(1, "Mw");
    box_delete(work);
    #define SAID() (a->boxes.n = 0, vec_push(&a->boxes, model_box_id(1, "Mw")), a->flags = F_SEEN, a->snooze_until = 0, model_email_ready(a, false))
    SAID();
    CHECK(a->boxes.n == 1 && email_in_role(a, ROLE_TRASH) && a->flags & F_SEEN);
    ops_clear();
    act_junk(&a->id, 1, true);
    SAID();
    CHECK(a->boxes.n == 1 && email_in_role(a, ROLE_JUNK) && a->flags & F_JUNK && !ops.n);
    CHECK(act_undo(NULL, 0) && a->boxes.n == 1 && email_in_role(a, ROLE_TRASH) && !(a->flags & F_JUNK));
    CHECK(act_undo(NULL, 0) && a->boxes.n == 1 && email_in(a, work) && box_get(work) && !ops.n);
    #undef SAID
    act_reset();
}
static void box_gone_meanwhile(void) { // 1021: deleted here, and on another computer before our order went out: Undo brings back no mailbox that only this window has
    for (int again = 0; again < 2; again++) { // again: Undo first, then it goes there, then Redo and Undo
        one_account();
        box_delete(model_box_id(1, "Mw"));
        if (again) CHECK(act_undo(NULL, 0) && model_box_id(1, "Mw"));
        model_box_gone(1, "Mw");
        if (again) CHECK(act_redo(NULL, 0));
        CHECK(act_lost(true).things == 1 && act_lost(true).all);
        CHECK(act_undo(NULL, 0));
        for (int i = 0; i < box_count(); i++) CHECK(!str_eq(box_at(i)->name, "Work"));
        real_box("Mw", "Work", ROLE_NONE); // made again under the same number
        box_delete(model_box_id(1, "Mw"));
        CHECK(!act_lost(true).all && act_undo(NULL, 0) && box_get(model_box_id(1, "Mw")));
        act_reset();
    }
}
static void no_way_back(void) { // 711, 712
    one_account();
    Email *a = told_of(1, "a", "ana@x.example", "Mw", 0), *b = told_of(1, "b", "ana@x.example", "Mw", 0);
    const int two[] = {a->id, b->id};
    act_archive(two, 2);
    CHECK(!act_lost(true).all && !act_lost(true).stay && !act_lost(true).gone);
    model_email_gone(1, "b");
    CHECK(act_lost(true).gone == 1 && !act_lost(true).all);
    model_box_gone(1, "Mw");
    NotBack lost = act_lost(true);
    CHECK(lost.gone == 1 && lost.stay == 1 && lost.all);
    ops_clear();
    CHECK(act_undo(NULL, 0) && a->boxes.n == 1 && email_in_role(a, ROLE_ARCHIVE) && !ops.n); // it would lie nowhere: it stays
    act_reset();
    // The mailbox comes back with the same Undo: then the letters do, too
    Email *c = told_of(1, "c", "ana@x.example", "Mp", 0);
    box_delete(model_box_id(1, "Mp"));
    CHECK(!act_lost(true).stay && act_undo(NULL, 0) && c->boxes.n == 1 && str_eq(box_get(c->boxes.v[0])->name, "Projects"));
    // Deleted here with the time for Undo running, and for good on the other computer
    act_reset();
    const int id = c->id;
    act_destroy(&id, 1, 0);
    CHECK(act_gone(id));
    model_email_gone(1, "c");
    CHECK(act_lost(true).gone == 1 && act_lost(true).all && !m.em[id]);
    act_forget(true);
    CHECK(!act_last());
    // 725: asked about in the trash, and moved out of it before the answer
    Email *d = told_of(1, "d", "ana@x.example", "Mt", 0), *e = told_of(1, "e", "ana@x.example", "Mt", 0);
    int v[] = {d->id, e->id};
    const u64 at[] = {email_place(d->id), email_place(e->id)};
    email_begin(d, false); d->boxes.v[0] = model_box_id(1, "Mi"); email_end(d, false);
    CHECK(act_still(v, at, 2) == 1 && v[0] == e->id);
    over();
}
// A mailbox is made here, and a rule for it at once: the script is written before the server has said what it is called there. That is told to the script then, and to our own disk. Else
// the other computer has a rule that goes nowhere, and so has this one after a restart, and with the next script the letters stay in the inbox (898)
static void box_just_made(void) {
    for (int way = 0; way < 2; way++) {
        one_account();
        ops_clear();
        const int box = box_create(1, "Parcels", 0);
        const Op *o = op_last(OP_BOX_NEW);
        CHECK(o);
        const int temp = o ? o->temp : 0;
        RuleIf f = {RF_FROM, RO_CONTAINS, "shop", NULL};
        RuleThen t = {RA_MOVE, box, 0, NULL};
        Rule r = {.account = 1, .name = "Shops", .on = true};
        r.ifs.v = &f; r.ifs.n = 1; r.thens.v = &t; r.thens.n = 1;
        rule_save(&r);
        char *s = script_sent();
        CHECK(s && strstr(s, "fileinto :create \"Parcels\""));
        script_shown(s);
        if (way) keep_now();
        model_box_made(temp, "Mnew");
        model_changed(CH_BOXES);
        free(s);
        s = way ? NULL : script_sent();
        CHECK(way || (s && strstr(s, "\"box\":\"Mnew\"") && strstr(s, "fileinto :create \"Parcels\"")));
        if (way) { // over a restart
            keep_now(); mail_shutdown(); ops_clear(); mail_init(false); model_account(1, "me@post.example")->can_sieve = true; real_box("Mnew", "Parcels", ROLE_NONE); model_changed(CH_ACCOUNTS | CH_BOXES);
            act_block("ads@shop.example", true);
            free(s); s = script_sent();
            CHECK(s && strstr(s, "fileinto :create \"Parcels\""));
        }
        free(s);
        over();
    }
}
static bool in_script(const char *what) { const Op *o = op_last(OP_SIEVE); return o && strstr(strstr(o->json, "# Written by") ? strstr(o->json, "# Written by") : o->json, what); }
static void rules_follow(void) { // 713, 724, 727
    one_account();
    const int work = model_box_id(1, "Mw"), over_it = model_box_id(1, "Mp"), label = label_create("Shopping", 0);
    RuleIf f = {RF_FROM, RO_CONTAINS, "shop", NULL};
    RuleThen t[2] = {{RA_MOVE, work, 0, NULL}, {RA_LABEL, 0, label, NULL}};
    Rule r = {.account = 1, .name = "Shops", .on = true};
    r.ifs.v = &f; r.ifs.n = 1; r.thens.v = t; r.thens.n = 2;
    const int id = rule_save(&r);
    spin(.6);
    CHECK(in_script("fileinto :create \"Work\"") && in_script("addflag \"shopping\""));
    #define AFTER(deed, names) do { ops_clear(); deed; spin(.6); CHECK(in_script(names)); } while (0)
    AFTER(box_rename(work, "Job"), "fileinto :create \"Job\"");
    AFTER(box_place(work, over_it, 0), "fileinto :create \"Projects/Job\"");
    AFTER(box_rename(over_it, "Plans"), "fileinto :create \"Plans/Job\""); // the one it lies in
    AFTER(act_undo(NULL, 0), "fileinto :create \"Projects/Job\"");
    AFTER(box_delete(work), "The mailbox of this rule no longer exists");
    AFTER(act_undo(NULL, 0), "fileinto :create \"Projects/Job\"");
    ops_clear(); label_delete(label); spin(.6);
    CHECK(op_last(OP_SIEVE) && !in_script("addflag"));
    AFTER(act_undo(NULL, 0), "addflag \"shopping\"");
    // Where the server's rules know mailboxes by their id, the script says it: whatever comes between the new name and the new script finds the same one (1034)
    account_get(1)->sieve_ids = true;
    AFTER(box_rename(work, "Task"), "fileinto :mailboxid \"Mw\" :create \"Projects/Task\"");
    CHECK(in_script("\"mailboxid\""));
    AFTER(act_undo(NULL, 0), "fileinto :mailboxid \"Mw\" :create \"Projects/Job\"");
    account_get(1)->sieve_ids = false;
    ops_clear(); box_set(work, true, false, 5); box_create(1, "Garden", 0); spin(.6);
    CHECK(!op_last(OP_SIEVE)); // nothing that a rule names
    // Who is blocked does not hear that one is away
    act_block("stalker@bad.example", true);
    AFTER(vacation_set(1, &(Vacation){.on = true, .subject = "Away", .text = "Until }\nSunday"}), "vacation :subject \"Away\"");
    const char *s = op_last(OP_SIEVE)->json, *b = strstr(s, "\n# Blocked senders"), *stop = b ? strstr(b, "stop;\n}\n") : NULL, *v = strstr(s, "\nvacation "), *own = strstr(s, "\n# Shops");
    CHECK(b && stop && v && own && b < stop && stop < v && v < own);
    act_block("stalker@bad.example", false);
    // The other computer writes the script anew: a rule keeps its number, and what is taken back here changes that rule, no other
    Rule off = *rule_at(0);
    off.on = false;
    rule_save(&off);
    spin(.6);
    char *was = xstrdup(op_last(OP_SIEVE)->json), *at = strstr(was, "\"stamp\":"), *name = strstr(was, "\"any\":false");
    CHECK(at && name && name > at);
    Buf script = {0};
    const char *from = was;
    for (; at && at < name; at = (char *)strstr(from, "\"stamp\":")) { // of the script, and of the rule that was changed
        buf_add(&script, from, (size_t)(at - from));
        buf_fmt(&script, "\"stamp\":%lld", atoll(at + 8) + 60);
        from = at + 8 + strspn(at + 8, "0123456789");
    }
    buf_add(&script, from, (size_t)(name - from));
    buf_fmt(&script, "\"any\":true%s", name + 11);
    engine_save_blob("sieve-1", script.p);
    model_changed(CH_SETTINGS);
    CHECK(rule_count() == 1 && rule_at(0)->id == id && rule_at(0)->any && !rule_at(0)->on);
    CHECK(act_undo(NULL, 0) && rule_count() == 1 && rule_at(0)->on && rule_at(0)->any);
    buf_free(&script); free(was);
    #undef AFTER
    over();
}
static void named_apart(void) { // 715
    one_account();
    Email *e = told_of(1, "a", "ana@x.example", "Mi", 0);
    model_keywords(e, (const char *const[]){"label-2"}, 1); // from a computer with an earlier version
    const char *const NAMES[] = {"ოჯახი", "ოჯახი და მეგობრები", "сад", "Сад", "sad", "Sad?", "\u212A", "Work", "Work/Home", "Work Home", "Junk", "old", "Label 2", "!!!", "???", "a rather long name of a label that ends in one", "a rather long name of a label that ends in two"};
    int id[COUNT(NAMES)];
    char kw[COUNT(NAMES)][64];
    for (int i = 0; i < COUNT(NAMES); i++) id[i] = label_create(NAMES[i], 0), snprintf(kw[i], 64, "%s", label_get(id[i])->keyword);
    for (int i = 0; i < COUNT(NAMES); i++) {
        for (int k = 0; k < i; k++) CHECK(id[i] != id[k] && !str_ieq(kw[i], kw[k]));
        for (const char *c = kw[i]; *c; c++) CHECK((*c >= 'a' && *c <= 'z') || (*c >= '0' && *c <= '9') || *c == '-');
        if (!str_eq(NAMES[i], "Label 2")) CHECK(!str_eq(kw[i], "label-2"));
    }
    SAME(kw[7], "work"); SAME(kw[9], "work-home");
    over();
    one_account(); // another computer: the same names, in another order, have the same keywords
    for (int i = COUNT(NAMES); i-- > 0;) if (!str_eq(NAMES[i], "Label 2")) SAME(label_get(label_create(NAMES[i], 0))->keyword, kw[i]);
    over();
    one_account(); // and one that came with a letter, of which only the keyword was known, gets the name it is made with here
    e = told_of(1, "a", "ana@x.example", "Mi", 0);
    model_keywords(e, (const char *const[]){kw[0]}, 1);
    const int same = label_create(NAMES[0], 0);
    CHECK(label_count() == 1 && e->labels.v[0] == same && str_eq(label_get(same)->name, NAMES[0]));
    label_update(same, "Family", 0); // its keyword stays, and the old name gets another one
    CHECK(!str_eq(label_get(label_create(NAMES[0], 0))->keyword, kw[0]) && label_count() == 2);
    over();
}
static void only_that(void) { // 716, 722, 728
    one_account();
    model_account(2, "boss@post.example")->parent = 1;
    as_boss("Xi", "Inbox", ROLE_INBOX), as_boss("Xj", "Spam", ROLE_JUNK);
    model_changed(CH_BOXES | CH_ACCOUNTS);
    Email *his = told_of(2, "x1", "ads@shop.example", "Xi", 0), *mine = told_of(1, "a", "ads@shop.example", "Mi", 0);
    act_block("ads@shop.example", true);
    CHECK(email_in_role(mine, ROLE_JUNK) && email_in_role(his, ROLE_INBOX) && !(his->flags & F_JUNK));
    const int work = model_box_id(1, "Mw"), over_it = model_box_id(1, "Mp");
    box_place(work, over_it, 0);
    set_str(&box_get(work)->name, "Job"); // the other computer gives it another name, and here it gets a colour
    model_changed(CH_BOXES);
    box_set(work, true, false, 7);
    ops_clear();
    CHECK(act_undo(NULL, 0) && !box_get(work)->parent && str_eq(box_get(work)->name, "Job") && box_get(work)->favorite && box_get(work)->color == 7);
    CHECK(op_last(OP_BOX_SET) && !strstr(op_last(OP_BOX_SET)->json, "name"));
    const int label = label_create("Money", 1);
    label_update(label, "Money", 2);
    set_str(&label_get(label)->name, "Coins");
    CHECK(act_undo(NULL, 0) && label_get(label)->color == 1 && str_eq(label_get(label)->name, "Coins"));
    const int found = search_save("Invoices", "invoice");
    search_rename(found, "Bills");
    int smart;
    CHECK(saved_count() == 1 && str_eq(saved_at(0, NULL, &smart), "Bills") && smart == found);
    CHECK(act_undo(NULL, 0) && saved_count() == 1 && str_eq(saved_at(0, NULL, NULL), "Invoices"));
    // 718: into the inbox, each into its own
    model_account(3, "other@post.example");
    Mailbox *in = model_box(3, "Zi"), *work3 = model_box(3, "Zw");
    set_str(&in->name, "Inbox"); in->role = ROLE_INBOX; set_str(&work3->name, "Work");
    model_changed(CH_BOXES | CH_ACCOUNTS);
    Email *z = told_of(3, "z", "a@x.example", "Zw", 0), *y = told_of(1, "y", "a@x.example", "Ma", 0);
    act_move_from((int[]){y->id, z->id}, 2, SMART_ALL_INBOXES, 0);
    CHECK(email_in(z, in->id) && email_in(y, model_box_id(1, "Mi")) && z->boxes.n == 1 && y->boxes.n == 1);
    over();
}
// Two computers and one script (714). The other one is played by changing its text
static Rule *rule_called(const char *name) { for (int i = 0; i < rule_count(); i++) if (str_eq(rule_at(i)->name, name)) return rule_at(i); return NULL; }
static void rule_make(const char *name, const char *from) {
    RuleIf f = {RF_FROM, RO_CONTAINS, (char *)from, NULL};
    RuleThen t = {RA_READ, 0, 0, NULL};
    Rule r = {.account = 1, .name = (char *)name, .on = true};
    r.ifs.v = &f; r.ifs.n = 1; r.thens.v = &t; r.thens.n = 1;
    rule_save(&r);
}
static void rule_look_for(const char *name, const char *from) {
    Rule *r = rule_called(name), c = *r;
    RuleIf f = {RF_FROM, RO_CONTAINS, (char *)from, NULL};
    c.ifs.v = &f; c.ifs.n = 1;
    rule_save(&c);
}
static char *script_with(const char *s, const char *from, const char *to) { // the first of them
    const char *at = strstr(s, from);
    CHECK(at);
    Buf b = {0};
    buf_add(&b, s, at ? (size_t)(at - s) : strlen(s));
    if (at) buf_fmt(&b, "%s%s", to, at + strlen(from));
    return b.p;
}
static char *rule_json_in(const char *s, const char *name) { // {…} of this rule, as it stands in the script
    char q[80];
    snprintf(q, sizeof q, "\"name\":\"%s\"", name);
    const char *at = strstr(s, q), *from = at, *to = at;
    CHECK(at);
    if (!at) return xstrdup("?");
    while (strncmp(from, "{\"key\"", 6)) from--;
    for (int deep = 0;; to++) { deep += *to == '{' || *to == '[', deep -= *to == '}' || *to == ']'; if (deep < 0) break; }
    return xstrndup(from, (size_t)(to + 1 - from));
}
static void script_shown(const char *s) { engine_save_blob("sieve-1", s); model_changed(CH_SETTINGS); }
static bool built_from(const Op *o, const char *s) { char p[20]; snprintf(p, sizeof p, "%016llx", (unsigned long long)hash_str(s)); return o && str_eq(o->parent, p); }
static char *script_sent(void) { spin(.6); Op *o = op_last(OP_SIEVE); char *s = o ? xstrdup(o->json) : NULL; ops_clear(); return s; }
static const char LATER[] = "\"stamp\":99999999999", EARLIER[] = "\"stamp\":5";
static char *stamped(const char *rule, const char *stamp) { // the same rule, changed at another time
    const char *at = strstr(rule, "\"stamp\":"), *end = at + 8 + strspn(at + 8, "0123456789");
    Buf b = {0};
    buf_fmt(&b, "%.*s%s%s", (int)(at - rule), rule, stamp, end);
    return b.p;
}
static void names_are(const char *want, int line) {
    Buf b = {0};
    buf_str(&b, "");
    for (int i = 0; i < rule_count(); i++) buf_fmt(&b, "%s%s:%s", i ? " " : "", rule_at(i)->name, rule_at(i)->ifs.v[0].value);
    checks++;
    if (!str_eq(b.p, want)) { bad++; printf("line %d: the rules are %s, not %s\n", line, b.p, want); }
    buf_free(&b);
}
#define RULES(want) names_are(want, __LINE__)
static void first_rules(void) { // 1032: no script has ever stood there, and both computers make their first rule before they hear of each other: both rules count, whichever is the older one
    for (int later = 0; later < 2; later++) {
        mail_init(false);
        model_account(1, "me@post.example")->can_sieve = true;
        real_box("Mb1", "Inbox", ROLE_INBOX);
        model_changed(CH_BOXES | CH_ACCOUNTS);
        script_shown("");
        rule_make("A", "pa1");
        act_block("one@x.example", true);
        char *s = script_sent();
        CHECK(s && strstr(s, "one@x.example"));
        char *key = script_with(s, "\"key\":\"k", "\"key\":\"z"), *name = script_with(key, "\"name\":\"A\"", "\"name\":\"B\""), *who = script_with(name, "\"blocked\":[\"one@", "\"blocked\":[\"two@"), *t = stamped(who, later ? LATER : EARLIER);
        script_shown(t);
        CHECK(rule_count() == 2 && is_blocked("one@x.example") && is_blocked("two@x.example"));
        free(s); free(key); free(name); free(who); free(t);
        s = script_sent();
        CHECK(s && strstr(s, "\"A\"") && strstr(s, "\"B\"") && strstr(s, "one@x.example") && strstr(s, "two@x.example"));
        free(s);
        mail_shutdown();
        ops_clear();
        for (int i = 0; i < kept_keys.n; i++) { free(kept_keys.v[i]); free(kept_json.v[i]); }
        kept_keys.n = kept_json.n = 0;
    }
}
static void two_computers(void) {
    mail_init(false);
    model_account(1, "me@post.example")->can_sieve = true;
    real_box("Mb1", "Inbox", ROLE_INBOX);
    model_changed(CH_BOXES | CH_ACCOUNTS);
    static const char TOP[] = "# my own \xC3\xA9 \r\n\tif true { keep; }\r\n", END[] = "\r\n# mine\r\nif header :is \"x\" \"y\" {\r\n  notify \"a\";  }\t\r\n# require nothing";
    char first[400];
    snprintf(first, sizeof first, "require [\"enotify\"];\r\n%s", END);
    script_shown(first);
    rule_make("A", "pa1"); rule_make("B", "pb1"); rule_make("C", "pc1");
    spin(.6);
    CHECK(built_from(op_last(OP_SIEVE), first));
    char *s = script_sent(), *t, *u;
    const Op *o_two;
    CHECK(s && str_ends(s, END) && str_ifind(s, "\"enotify\""));
    script_shown(s);
    spin(.6);
    CHECK(!op_last(OP_SIEVE));
    // Another program writes something before our part, and after it: both stay to the byte, whatever is changed here, and so does what they need
    t = script_with(s, "];\n", "];\n# my own \xC3\xA9 \r\n\tif true { keep; }\r\n");
    Buf more = {0};
    buf_fmt(&more, "%s\r\n# webmail\r\nstop;", t);
    free(s); free(t);
    script_shown(more.p);
    CHECK(!op_last(OP_SIEVE));
    s = NULL;
    for (int i = 0; i < 2; i++) {
        rule_look_for("C", i ? "pc1" : "pc0");
        free(s);
        s = script_sent();
        CHECK(s && str_ends(s, "# require nothing\r\n# webmail\r\nstop;") && strstr(s, END) && strstr(s, "];\n# my own") && strstr(s, TOP) && str_starts(strstr(s, TOP) + strlen(TOP), "# fosta: ") && strstr(s, "\"enotify\"") && strstr(s, "\"enotify\"") < strstr(s, "];"));
        script_shown(s);
    }
    buf_free(&more);
    // The other one changes B while A is changed here, and nothing has gone up yet: both changes count, and the order says what it was built from
    rule_look_for("A", "pa2");
    t = script_with(s, "pb1", "pb2");
    script_shown(t);
    RULES("A:pa2 B:pb2 C:pc1");
    spin(.6);
    CHECK(built_from(op_last(OP_SIEVE), t));
    free(s); free(t);
    s = script_sent();
    CHECK(s && strstr(s, "pa2") && strstr(s, "pb2") && !strstr(s, "pb1") && strstr(s, END));
    script_shown(s);
    // An order is on its way, and the script it was built from is not there any more: the engine leaves it, shows what there is, and it is ordered again
    rule_look_for("A", "pa3");
    spin(.6);
    CHECK(built_from(op_last(OP_SIEVE), s));
    ops_clear();
    t = script_with(s, "pc1", "pc2");
    script_shown(t);
    RULES("A:pa3 B:pb2 C:pc2");
    spin(.6);
    CHECK(built_from(op_last(OP_SIEVE), t));
    free(s); free(t);
    s = script_sent();
    script_shown(s);
    // The same when what is there comes from an order of ours that was before it
    rule_look_for("A", "pa4");
    t = script_sent();
    rule_look_for("B", "pb3");
    u = script_sent();
    CHECK(t && u && !str_eq(t, u));
    script_shown(t);
    RULES("A:pa4 B:pb3 C:pc2");
    spin(.6);
    CHECK(built_from(op_last(OP_SIEVE), t));
    free(s); free(t); free(u);
    s = script_sent();
    CHECK(s && strstr(s, "pa4") && strstr(s, "pb3"));
    script_shown(s);
    spin(.6);
    CHECK(!op_last(OP_SIEVE));
    // Both have changed the same rule: the newer one. Over a restart, too
    for (int later = 0; later < 2; later++) {
        rule_look_for("B", later ? "mine2" : "mine1");
        mail_shutdown();
        ops_clear();
        mail_init(false);
        model_account(1, "me@post.example")->can_sieve = true;
        real_box("Mb1", "Inbox", ROLE_INBOX);
        char *is = rule_json_in(s, "B"), *at = stamped(is, later ? LATER : EARLIER), *b = script_with(at, later ? "mine1" : "pb3", "theirs");
        t = script_with(s, is, b);
        script_shown(t);
        RULES(later ? "A:pa4 B:theirs C:pc2" : "A:pa4 B:mine1 C:pc2");
        free(is); free(at); free(b); free(s); free(t);
        s = script_sent();
        CHECK(later || (s && strstr(s, "mine1") && !strstr(s, "theirs")));
        if (!s) s = xstrdup(engine_load_blob("sieve-1"));
        script_shown(s);
        spin(.6);
        CHECK(!op_last(OP_SIEVE));
    }
    // One deletes a rule: it goes here too, and that is no change of ours. One that was changed here meanwhile stays; so does one that was deleted here and changed there
    char *is = rule_json_in(s, "C"), *cut = xmalloc(strlen(is) + 2);
    sprintf(cut, ",%s", is);
    t = script_with(s, cut, "");
    script_shown(t);
    RULES("A:pa4 B:theirs");
    spin(.6);
    CHECK(!op_last(OP_SIEVE));
    script_shown(s); // and there it is again
    RULES("A:pa4 B:theirs C:pc2");
    rule_look_for("C", "pc3");
    script_shown(t);
    RULES("A:pa4 B:theirs C:pc3");
    free(t); free(s); free(is); free(cut);
    s = script_sent();
    CHECK(s && strstr(s, "pc3"));
    script_shown(s);
    rule_delete(rule_called("A")->id);
    rule_delete(rule_called("C")->id);
    t = script_with(s, "pc3", "pc4");
    script_shown(t);
    RULES("B:theirs C:pc4");
    free(s); free(t);
    s = script_sent();
    CHECK(s && !strstr(s, "pa4") && strstr(s, "pc4"));
    script_shown(s);
    // A new one there and a new one here; there they have another order as well. The numbers of ours stay, so that an Undo finds them
    const int b_is = rule_called("B")->id;
    is = rule_json_in(s, "B");
    char *c = rule_json_in(s, "C"), *d = script_with(c, "\"key\":\"", "\"key\":\"k0"), *e = script_with(d, "\"name\":\"C\"", "\"name\":\"D\"");
    Buf was = {0}, now = {0};
    buf_fmt(&was, "%s,%s", is, c); buf_fmt(&now, "%s,%s,%s", e, c, is);
    t = script_with(s, was.p, now.p);
    rule_make("E", "pe1");
    script_shown(t);
    RULES("D:pc4 C:pc4 E:pe1 B:theirs"); // ours goes on following the one that it followed here
    CHECK(rule_called("B")->id == b_is);
    free(s); free(t); free(is); free(c); free(d); free(e); buf_free(&was); buf_free(&now);
    s = script_sent();
    script_shown(s);
    CHECK(act_undo(NULL, 0));
    RULES("D:pc4 C:pc4 B:theirs");
    free(s);
    s = script_sent();
    script_shown(s);
    // Blocked senders of both, and the answer while away
    act_block("one@shop.example", true); act_block("two@shop.example", true);
    vacation_set(1, &(Vacation){.on = true, .subject = "", .text = "Until Monday"});
    free(s);
    s = script_sent();
    script_shown(s);
    act_block("one@shop.example", false);
    act_block("three@shop.example", true);
    t = script_with(s, "\"two@shop.example\"]", "\"two@shop.example\",\"four@shop.example\"]");
    u = script_with(t, "\"text\":\"Until Monday\"", "\"text\":\"Until Friday\"");
    script_shown(u);
    CHECK(blocked_count() == 3 && !is_blocked("one@shop.example") && is_blocked("two@shop.example") && is_blocked("three@shop.example") && is_blocked("four@shop.example"));
    SAME(vacation_get(1)->text, "Until Friday");
    free(s); free(t); free(u);
    s = script_sent();
    CHECK(s && strstr(s, "three@shop.example\"") && strstr(s, "four@shop.example\"") && strstr(s, "Until Friday") && !strstr(s, "one@shop.example"));
    // A second account: what stands in the scripts of all, and comes by the one, goes into the other as well
    model_account(2, "two@post.example")->can_sieve = true;
    engine_save_blob("sieve-2", "");
    script_shown(s);
    ops_clear();
    t = script_with(s, "\"four@shop.example\"", "\"four@shop.example\",\"five@shop.example\"");
    script_shown(t);
    spin(.6);
    o_two = op_last(OP_SIEVE);
    CHECK(is_blocked("five@shop.example") && o_two && o_two->account == 2 && strstr(o_two->json, "five@shop.example"));
    ops_clear();
    free(t);
    // Two rules of one name from a version without keys stay two, and each keeps to itself
    mail_shutdown();
    ops_clear();
    for (int i = 0; i < kept_keys.n; i++) { free(kept_keys.v[i]); free(kept_json.v[i]); }
    kept_keys.n = kept_json.n = 0;
    engine_save_blob("rules", "{\"next\":2,\"rules\":[{\"id\":1,\"account\":1,\"name\":\"X\",\"on\":true,\"ifs\":[{\"field\":0,\"op\":0,\"value\":\"p1\"}],\"thens\":[{\"do\":3}]},{\"id\":2,\"account\":1,\"name\":\"X\",\"on\":true,"
                              "\"ifs\":[{\"field\":0,\"op\":0,\"value\":\"p2\"}],\"thens\":[{\"do\":3}]}],\"accounts\":[{\"account\":1,\"stamp\":100}]}");
    mail_init(false);
    model_account(1, "me@post.example")->can_sieve = true;
    script_shown("# fosta: {\"stamp\":200,\"rules\":[{\"id\":7,\"account\":3,\"name\":\"X\",\"on\":true,\"ifs\":[{\"field\":0,\"op\":0,\"value\":\"p1\"}],\"thens\":[{\"do\":3}]},{\"id\":8,\"account\":3,\"name\":\"X\",\"on\":true,"
                 "\"ifs\":[{\"field\":0,\"op\":0,\"value\":\"p3\"}],\"thens\":[{\"do\":3}]}],\"blocked\":[]}\nkeep;\n");
    RULES("X:p1 X:p3");
    // A program that throws our part away is not fought with for ever
    int asked = 0;
    for (int i = 0; i < 8; i++) {
        char other[40];
        snprintf(other, sizeof other, "# %d\nkeep;\n", i);
        script_shown(other);
        free(s);
        s = script_sent();
        asked += s != NULL;
    }
    CHECK((asked > 0 && asked < 6 && rule_count() == 2) || (printf("    asked %d times, %d rules\n", asked, rule_count()), false));
    free(s);
    mail_shutdown();
    ops_clear();
    for (int i = 0; i < kept_keys.n; i++) { free(kept_keys.v[i]); free(kept_json.v[i]); }
    kept_keys.n = kept_json.n = 0;
}
// The mailbox that was deleted here, for twelve seconds only here, and a sync in them (723)
static int boxes_called(const char *jid) { int n = 0; for (int i = 0; i < box_count(); i++) n += str_eq(box_at(i)->jid, jid); return n; }
static void box_comes_back(void) {
    for (int way = 0; way < 2; way++) {
        mail_init(false);
        model_account(1, "me@post.example");
        const int in = real_box("Mi", "Inbox", ROLE_INBOX), trash = real_box("Mt", "Trash", ROLE_TRASH), work = real_box("Mw", "Work", ROLE_NONE), below = real_box("Mx", "Below", ROLE_NONE);
        box_get(below)->parent = work;
        model_changed(CH_BOXES | CH_ACCOUNTS);
        Email *e = arrive(1, "E1", "T1", "ana@post.example", "One", 1000, work, false);
        ops_clear();
        box_delete(work);
        CHECK(!boxes_called("Mw") && email_in(e, trash) && !box_get(below)->parent);
        // The engine knows it by its number still, and leaves it out (take_boxes). The letters come as the server has them, and a new one
        CHECK(model_box_id(1, "Mw") == work && !box_get(work) && model_box_id(1, "Mz") == 0);
        e->boxes.v[0] = model_box_id(1, "Mw");
        model_email_ready(e, false);
        Email *f = arrive(1, "E2", "T2", "ana@post.example", "Two", 2000, model_box_id(1, "Mw"), true);
        model_changed(CH_BOXES);
        CHECK(!boxes_called("Mw"));
        int both[] = {e->id, f->id};
        act_flag(both, 2, F_STAR, true); // nothing that is done to them meanwhile falls over the mailbox that is not there
        act_snooze(both, 2, clock_now() + 5000);
        act_undo(NULL, 0); act_undo(NULL, 0);
        ops_clear();
        if (way) { // its time is over: the order goes, and nothing keeps the number any more
            act_commit();
            CHECK(op_last(OP_BOX_DEL) && str_eq(op_last(OP_BOX_DEL)->jids[0], "Mw") && !model_box_id(1, "Mw"));
        } else {
            CHECK(act_undo(NULL, 0) && !ops.n && boxes_called("Mw") == 1 && model_box_id(1, "Mw") == work && box_get(below)->parent == work);
            CHECK(email_in(e, work) && !email_in(e, trash) && !email_in(f, in));
            Query q = {.box = work};
            CHECK(mail_list(&q).n == 2 || (printf("    %d of 2 letters are in it again\n", mail_list(&q).n), false));
        }
        mail_shutdown();
        ops_clear();
        for (int i = 0; i < kept_keys.n; i++) { free(kept_keys.v[i]); free(kept_json.v[i]); }
        kept_keys.n = kept_json.n = 0;
    }
}
// What a server finds (719 to 721)
static List look_for(const char *q) { Query s = {.box = SMART_ALL_MAIL, .search = q}; return mail_list(&s); }
static bool finds(const char *q, const Email *e) { List l = look_for(q); for (int i = 0; i < l.n; i++) if (l.v[i] == e->id) return true; return false; }
static int is_asked(const char *q) { look_for(q); spin(.4); CHECK(str_eq(last_query, q)); return searched; }
static void text_comes(Email *e, const char *text, const char *file, const char *type) {
    set_str(&e->text, text);
    if (file) e->flags |= F_ATTACH, vec_push(&e->files, ((Attachment){.name = xstrdup(file), .type = xstrdup(type), .part = xstrdup("1"), .blob = xstrdup("b")}));
    model_body(e, BODY_READY);
}
static void server_finds(void) {
    mail_init(false);
    model_account(1, "me@post.example");
    model_account(2, "two@post.example");
    const int in = real_box("Mi", "Inbox", ROLE_INBOX), work = real_box("Mw", "Work", ROLE_NONE), shop = real_box("Ms", "Workshop", ROLE_NONE);
    model_changed(CH_BOXES | CH_ACCOUNTS);
    online = true;
    Email *l[8];
    for (int i = 0; i < 8; i++) { char id[8], t[8]; snprintf(id, sizeof id, "E%d", i); snprintf(t, sizeof t, "T%d", i); l[i] = arrive(1, id, t, "ana@post.example", "report", 1000 + i, i == 6 ? work : i == 7 ? shop : in, false); }
    // A search that another one overtook is over, and is made again when it is shown again; not while the other one is still under way, or they would overtake each other for ever
    const int first = is_asked("hello"), second = is_asked("helloo");
    model_search_result(first, 1, NULL, 0, SEARCH_CUT);
    model_search_result(first, 2, NULL, 0, SEARCH_CUT);
    int n = searches;
    for (int i = 0; i < 3; i++) { CHECK(look_for("hello").searching); spin(.3); }
    CHECK(searches == n);
    model_search_result(second, 1, NULL, 0, SEARCH_DONE);
    model_search_result(second, 2, NULL, 0, SEARCH_DONE);
    CHECK(!look_for("helloo").searching && look_for("helloo").part == PART_NONE);
    const int third = is_asked("hello");
    CHECK(searches == n + 2 && third != first);
    model_search_result(first, 1, (const char *const[]){"E0"}, 1, SEARCH_DONE); // of the one before: nobody waits for it any more
    CHECK(look_for("hello").searching && !look_for("hello").n);
    model_search_result(third, 1, (const char *const[]){"E0"}, 1, SEARCH_DONE);
    model_search_result(third, 2, NULL, 0, SEARCH_DONE);
    CHECK(!look_for("hello").searching && finds("hello", l[0]) && look_for("hello").n == 1);
    spin(.4);
    look_for("hello");
    spin(.4);
    CHECK(searches == n + 2);
    // Not everything was searched, and that is said. When there is a connection again it is made up for, once
    static const struct { SearchEnd a, b; const char *q; SearchPart part; } P[] = {{SEARCH_OFFLINE, SEARCH_OFFLINE, "aa", PART_HERE}, {SEARCH_FAILED, SEARCH_FAILED, "bb", PART_FAILED},
        {SEARCH_DONE, SEARCH_FAILED, "cc", PART_SOME}, {SEARCH_OFFLINE, SEARCH_MOST, "dd", PART_SOME}, {SEARCH_MOST, SEARCH_DONE, "ee", PART_MOST}, {SEARCH_MOST, SEARCH_DONE, "\"e e\"", PART_LOOKED}, {SEARCH_DONE, SEARCH_DONE, "ff", PART_NONE}};
    for (int i = 0; i < COUNT(P); i++) {
        const int t = is_asked(P[i].q);
        model_search_result(t, 1, NULL, 0, P[i].a);
        CHECK(look_for(P[i].q).searching && look_for(P[i].q).part == PART_NONE);
        model_search_result(t, 2, NULL, 0, P[i].b);
        CHECK((!look_for(P[i].q).searching && look_for(P[i].q).part == P[i].part) || (printf("    %s: %d, not %d\n", P[i].q, look_for(P[i].q).part, P[i].part), false));
    }
    online = false;
    look_for("report");
    spin(.4);
    CHECK(look_for("report").n == 8 && look_for("report").part == PART_HERE && !look_for("report").searching);
    n = searches;
    look_for("report");
    spin(.4);
    CHECK(searches == n);
    online = true;
    look_for("report");
    spin(.4);
    CHECK(searches == n + 2);
    model_search_result(searched, 1, NULL, 0, SEARCH_DONE); model_search_result(searched, 2, NULL, 0, SEARCH_DONE);
    CHECK(look_for("report").part == PART_NONE && look_for("report").n == 8);
    // The server says that it fits: that counts for words in a text that is not here, and stays so when it is opened. What we can see for ourselves counts as we see it
    const char *const ALL[] = {"E0", "E1", "E2", "E3", "E4", "E5", "E6", "E7"};
    text_comes(l[1], "the to and the be", "report.pdf", "application/pdf");
    text_comes(l[2], "nothing of it", NULL, NULL);
    spin(.3);
    static const struct { const char *q; u32 fits; } Q[] = {{"is:snoozed", 0}, {"in:work", 1 << 6}, {"is:starred", 0}, {"from:zaza", 0}, {"has:pdf", 1 << 1}, {"has:image", 0}, {"subject:\"re port\"", 0},
        {"gone", 0xFF & ~(1u << 2)}, {"-report", 0}, {"in:work has:image", 0}};
    for (int k = 0; k < COUNT(Q); k++) {
        const int t = is_asked(Q[k].q);
        model_search_result(t, 1, ALL, 8, SEARCH_DONE); model_search_result(t, 2, NULL, 0, SEARCH_DONE);
        u32 is = 0;
        for (int i = 0; i < 8; i++) is |= (u32)finds(Q[k].q, l[i]) << i;
        CHECK((is == Q[k].fits && !look_for(Q[k].q).searching) || (printf("    %s: %x, not %x\n", Q[k].q, is, Q[k].fits), false));
    }
    text_comes(l[0], "it does not say it", NULL, NULL);
    spin(.3);
    CHECK(finds("gone", l[0])); // it was shown, and the person has just opened it
    // Where the server was asked for more than what is looked for, the text is fetched before the letter counts
    l[3]->flags |= F_ATTACH; l[4]->flags |= F_ATTACH;
    static const struct { const char *q, *a, *b, *type; } T[] = {{"\"to be\"", "whether to be", "be or to", "application/pdf"}, {"has:photo", "x", "x", "image/png"}, {"filename:cat", "x", "x", "image/png"}};
    for (int k = 0; k < COUNT(T); k++) {
        for (int i = 3; i < 5; i++) { email_begin(l[i], false); l[i]->body = BODY_NONE; set_str(&l[i]->text, NULL); for (int f = 0; f < l[i]->files.n; f++) { free(l[i]->files.v[f].name); free(l[i]->files.v[f].type); free(l[i]->files.v[f].part); free(l[i]->files.v[f].blob); } l[i]->files.n = 0; search_index(l[i]); email_end(l[i], false); }
        wanted.n = 0;
        const int t = is_asked(T[k].q);
        model_search_result(t, 1, (const char *const[]){"E3", "E4", "E2"}, 3, SEARCH_DONE); model_search_result(t, 2, NULL, 0, SEARCH_DONE);
        CHECK((wanted.n == 2 && !look_for(T[k].q).n && look_for(T[k].q).searching) || (printf("    %s: %d fetched, %d shown\n", T[k].q, wanted.n, look_for(T[k].q).n), false));
        text_comes(l[3], T[k].a, "cat.png", T[k].type);
        CHECK(finds(T[k].q, l[3]) && look_for(T[k].q).searching);
        if (k == 1) model_body(l[4], BODY_FAILED); else text_comes(l[4], T[k].b, "dog.pdf", "application/pdf");
        CHECK((look_for(T[k].q).n == 1 && !look_for(T[k].q).searching && look_for(T[k].q).part == (k == 1 ? PART_UNSEEN : PART_NONE)) || (printf("    %s: %d, %d\n", T[k].q, look_for(T[k].q).n, look_for(T[k].q).part), false));
    }
    // Of a very long letter only the beginning is here (765): what the server has seen may stand behind it
    l[5]->cut = true;
    text_comes(l[5], "only the beginning", NULL, NULL);
    spin(.3);
    static const char *const FAR[] = {"faraway", "\"far away\""};
    for (int k = 0; k < 2; k++) {
        const int t_ = is_asked(FAR[k]);
        model_search_result(t_, 1, (const char *const[]){"E5", "E2"}, 2, SEARCH_DONE); model_search_result(t_, 2, NULL, 0, SEARCH_DONE);
        CHECK(finds(FAR[k], l[5]) && !finds(FAR[k], l[2]) && !look_for(FAR[k]).searching);
    }
    // "Not this word": a letter that the server does not name has it, in the text that is not here
    int t = is_asked("-blue");
    CHECK(finds("-blue", l[5]) && finds("-blue", l[6]));
    model_search_result(t, 1, (const char *const[]){"E6", "E1", "E2"}, 3, SEARCH_DONE); model_search_result(t, 2, NULL, 0, SEARCH_DONE);
    CHECK(!finds("-blue", l[5]) && finds("-blue", l[6]) && finds("-blue", l[2]));
    CHECK(finds("-blue", arrive(1, "E9", "T9", "ana@post.example", "later", 5000, in, true))); // nobody has asked about this one
    online = false;
    vec_free(&wanted);
    mail_shutdown();
    ops_clear();
    for (int i = 0; i < kept_keys.n; i++) { free(kept_keys.v[i]); free(kept_json.v[i]); }
    kept_keys.n = kept_json.n = 0;
}
static void engine_talk(void) {
    mail_init(false);
    Account *a = model_account(1, "me@post.example");
    a->can_sieve = true;
    int in = real_box("Mb1", "Inbox", ROLE_INBOX), sent = real_box("Mb2", "Sent", ROLE_SENT), trash = real_box("Mb3", "Trash", ROLE_TRASH), own = real_box("Mb4", "Own", ROLE_NONE);
    (void)sent;
    model_changed(CH_BOXES | CH_ACCOUNTS);
    box_get(in)->total = 5; box_get(in)->unread = 3;
    Email *e = arrive(1, "E1", "T1", "ana@post.example", "One", 1000, in, false), *f = arrive(1, "E2", "T1", "ana@post.example", "Re: One", 2000, in, false);
    engine_save_blob("sieve-1", ""); // the engine has looked: no script there
    int ids[] = {e->id, f->id};
    CHECK(e->thread == f->thread && box_get(in)->total == 5); // the server counts, not we
    // One op for both, in the server's words
    act_flag(ids, 2, F_SEEN, true);
    CHECK(ops.n == 1 && ops.v[0]->type == OP_KEYWORDS && ops.v[0]->n == 2 && ops.v[0]->n_add == 1 && !ops.v[0]->n_remove);
    SAME(ops.v[0]->add[0], "$seen");
    CHECK(box_get(in)->unread == 1);
    act_undo(NULL, 0);
    CHECK(ops.n == 2 && ops.v[1]->n_remove == 1 && box_get(in)->unread == 3);
    ops_clear();
    // Without an archive on the server, the engine is asked to make one
    act_archive(ids, 2);
    Op *o = op_last(OP_BOXES);
    CHECK(o && o->n == 2 && o->n_add == 1 && o->n_remove == 1);
    if (o) { SAME(o->add[0], "#archive"); SAME(o->remove[0], "Mb1"); }
    int mine = box_role(1, ROLE_ARCHIVE)->id;
    int real = real_box("Mb9", "Archive", ROLE_ARCHIVE);
    model_changed(CH_BOXES);
    CHECK(!box_get(mine) && box_role(1, ROLE_ARCHIVE)->id == real && email_in(e, real));
    CHECK(act_undo(NULL, 0) && email_in(e, in) && !email_in(e, real));
    ops_clear();
    // Deleting for good waits, and an undo leaves no trace on the server
    act_move(ids, 2, trash);
    ops_clear();
    act_trash(ids, 2);
    CHECK(!ops.n && !email_get(ids[0]));
    act_undo(NULL, 0);
    CHECK(!ops.n && email_get(ids[0]) && email_in(email_get(ids[0]), trash));
    // Moved to where it lies already: the order says so all the same
    ops_clear();
    act_copy(&ids[1], 1, own);
    int was = email_get(ids[1])->boxes.v[0];
    ops_clear();
    act_move_from(&ids[1], 1, own, was);
    CHECK(op_last(OP_BOXES)->n_remove == 1 && op_last(OP_BOXES)->n_add == 1 && str_eq(op_last(OP_BOXES)->add[0], "Mb4") && email_get(ids[1])->boxes.n == 1);
    act_undo(NULL, 0);
    act_undo(NULL, 0);
    CHECK(email_get(ids[1])->boxes.n == 1 && email_in(email_get(ids[1]), was));
    ops_clear();
    // In the trash and in the spam: when one of them is emptied, it stays in the other (314)
    int spam = real_box("MbJ", "Spam", ROLE_JUNK);
    act_copy(ids, 1, spam);
    box_get(spam)->total = 1;
    CHECK(email_in(email_get(ids[0]), spam) && !box_doomed(spam));
    box_empty(spam);
    act_commit();
    CHECK(!op_last(OP_DESTROY) && email_get(ids[0]) && email_in(email_get(ids[0]), trash) && !email_in(email_get(ids[0]), spam));
    CHECK(act_undo(NULL, 0) && email_in(email_get(ids[0]), spam) && act_undo(NULL, 0) && !email_in(email_get(ids[0]), spam) && email_in(email_get(ids[0]), trash));
    ops_clear();
    act_trash(ids, 1);
    act_commit();
    o = op_last(OP_DESTROY);
    CHECK(o && o->n == 1 && str_eq(o->jids[0], "E1") && o->n_remove == 1 && str_eq(o->remove[0], box_get(trash)->jid) && !email_get(ids[0]) && !model_find(1, "E1"));
    act_undo(NULL, 0); // back from the trash: only the one that is still there
    CHECK(email_in(f, in));
    ops_clear();
    // A new mailbox is named by its number until the server has named it
    int box = box_create(1, "New", own);
    o = op_last(OP_BOX_NEW);
    CHECK(o && o->temp > 0 && str_eq(o->parent, "Mb4"));
    char ref[16];
    snprintf(ref, sizeof ref, "#%d", o ? o->temp : 0);
    SAME(box_get(box)->jid, ref);
    act_move(&ids[1], 1, box);
    SAME(op_last(OP_BOXES)->add[0], ref);
    model_box_made(o->temp, "Mb17");
    SAME(box_get(box)->jid, "Mb17");
    CHECK(model_box_id(1, "Mb17") == box);
    ops_clear();
    // A deleted mailbox comes back with its old name on the server
    box_delete(box);
    CHECK(!box_get(box) && email_in(f, trash) && !ops.n);
    act_undo(NULL, 0);
    SAME(box_get(box)->jid, "Mb17");
    CHECK(!ops.n && email_in(f, box) && !email_in(f, trash));
    // Snoozing: a keyword that all devices read
    i64 until = clock_now() + 5000;
    act_snooze(&ids[1], 1, until);
    o = op_last(OP_KEYWORDS);
    char kw[40];
    kw_snooze(kw, until);
    CHECK(o && o->n_add == 1);
    if (o) SAME(o->add[0], kw);
    ops_clear();
    // Keywords from the server
    const char *k[] = {"$seen", "$flagged", "holiday-ideas", "NonJunk", "$label2", kw, "$hasattachment", "$hasnoattachment"}; // the last two Stalwart 1 sets by itself: no labels
    model_keywords(f, k, 8);
    CHECK(f->flags & F_SEEN && f->flags & F_STAR && f->labels.n == 2 && label_count() == 2);
    SAME(label_get(f->labels.v[0])->name, "Holiday ideas");
    SAME(label_get(f->labels.v[1])->name, "Work");
    act_label(&ids[1], 1, f->labels.v[0], false);
    o = op_last(OP_KEYWORDS);
    CHECK(o && o->n_remove == 1);
    if (o) SAME(o->remove[0], "holiday-ideas");
    ops_clear();
    // Sending
    Draft d = {.account = 1, .subject = "Hello", .html = "<p>Hello</p>", .sealed = "finished", .mark = "0123456789abcdef01234567"};
    addr_push(&d.to, NULL, "ana@post.example");
    int out = mail_send(&d, 10);
    o = op_last(OP_SEND);
    CHECK(o && o->draft->send_at > clock_now() + 7 && o->temp > 0);
    if (o) SAME(o->json, "finished");
    Draft back;
    CHECK(mail_unsend(out, &back) && op_last(OP_UNSEND) && o && op_last(OP_UNSEND)->temp == o->temp && !back.sealed);
    CHECK(back.mark != NULL);
    mail_have_again(mail_taken_back()); // as the composer says when its copy is written
    draft_free(&back);
    // Forwarded whole: what is attached is the letter that forward_email names
    char *passed_on = xstrdup(email_get(ids[1])->jid);
    d.forward_email = ids[1], d.as_attachment = true;
    out = mail_send(&d, 0);
    o = op_last(OP_SEND);
    model_sent(o->temp, SENT_DOUBT, "The server does not know this address");
    CHECK(outbox_count() == 1 && outbox_at(0).state == 2 && outbox_at(0).doubt); // it may have arrived
    int doubted = o->temp;
    CHECK(outbox_knows(doubted) && !outbox_knows(doubted + 1) && !finished_gone_);
    SAME(outbox_at(0).error, "The server does not know this address");
    // It is still there after a restart
    keep_now();
    ops_clear();
    addrs_free(&d.to);
    rule_save(&(Rule){.account = 1, .name = "R", .on = true, .any = true});
    act_block("bad@post.example", true);
    template_save(0, "T", "s", "h", "x");
    search_save("Ana", "from:ana");
    search_remember("holiday");
    box_set(own, true, false, 0xFF112233);
    mail_shutdown();
    CHECK(op_last(OP_SIEVE) != NULL);
    ops_clear();
    mail_init(false);
    model_account(1, "me@post.example");
    CHECK(outbox_count() == 1 && outbox_at(0).state == 2 && outbox_at(0).doubt && rule_count() == 1 && template_count() == 1 && saved_count() == 1 && label_count() == 2 && is_blocked("Bad@post.example"));
    // Tried again after the restart it still has the letter that goes with it, as soon as that is here
    CHECK(!email_find(1, passed_on) && !email_find(1, NULL));
    Email *passed = model_email(1, passed_on, NULL);
    model_email_ready(passed, false);
    CHECK(email_find(1, passed_on) == passed->id && !email_find(2, passed_on));
    // As it stands in a file, with the mark of the server that it is of. Behind the address is another one by then: that name is not this letter's any more
    char *bare = mail_name_read(1, passed_on), *named, *again;
    CHECK(str_eq(bare, passed_on));
    strcpy(store_now, "1111111111111111");
    named = mail_name(passed), again = mail_name_read(1, passed_on);
    CHECK(strstr(named, " 1111111111111111") && str_eq(named, again) && email_find(1, named) == passed->id && mail_named(1, named) == passed);
    free(again);
    strcpy(store_now, "2222222222222222"); strcpy(store_before, "1111111111111111");
    CHECK(!email_find(1, named) && !mail_named(1, named) && !mail_name_read(1, named) && !mail_name_read(1, passed_on)); // the last: of a version that wrote no mark
    free(named); free(bare);
    *store_now = *store_before = 0;
    outbox_retry(outbox_at(0).id);
    CHECK(!outbox_at(0).doubt);
    o = op_last(OP_SEND);
    CHECK(as_one == 1 && o && o->temp != doubted && atoi(o->parent ? o->parent : "") == doubted && outbox_knows(doubted) && !finished_gone_); // the engine finds the finished message by it
    CHECK(o && o->draft->as_attachment && o->draft->forward_email == passed->id && str_eq(o->draft->html, "<p>Hello</p>") && o->draft->to.n == 1);
    if (o) model_sent(o->temp, false, "The server does not know this address");
    CHECK(outbox_at(0).state == 2 && outbox_at(0).doubt); // this try was refused, and the one before it may have arrived
    model_email_gone(1, passed_on);
    free(passed_on);
    ops_clear();
    CHECK(model_box(1, "Mb4")->favorite && model_box(1, "Mb4")->color == 0xFF112233);
    Suggestion sg[4];
    CHECK(mail_suggest("", 0, sg, 4) >= 1 && str_eq(sg[0].text, "holiday"));
    // Started while the keyring was locked, and unlocked later: nothing twice, nothing lost
    int rule_label = label_at(0)->id;
    Rule lr = *rule_at(0);
    RuleThen th = {RA_LABEL, 0, rule_label, NULL};
    lr.thens.v = &th; lr.thens.n = 1;
    rule_save(&lr);
    char label_name[64];
    snprintf(label_name, sizeof label_name, "%s", label_at(0)->name);
    mail_shutdown();
    ops_clear();
    shut = true;
    mail_init(false);
    model_account(1, "me@post.example");
    CHECK(mail_locked() && !outbox_count() && !rule_count());
    label_create("Made meanwhile", 0);
    template_save(0, "Meanwhile", "", "m", "");
    shut = false;
    model_kept_again();
    model_kept_again();
    CHECK(outbox_count() == 1 && rule_count() == 1 && template_count() == 2 && saved_count() == 1 && label_count() == 3 && is_blocked("bad@post.example"));
    SAME(label_get(rule_at(0)->thens.v[0].label) ? label_get(rule_at(0)->thens.v[0].label)->name : "", label_name);
    CHECK(outbox_at(0).doubt && outbox_at(0).state == 2); // also over a restart
    outbox_retry(outbox_at(0).id);
    o = op_last(OP_SEND);
    CHECK(o && o->draft->to.n == 1);
    if (o) model_sent(o->temp, SENT_DOUBT, "nobody knows");
    disk_through();
    CHECK(finished_gone_ == 1 && finished_last == doubted); // the new one is kept instead
    // Taken back, and the program ends before anybody has written it down: in doubt as before, and the finished message is still there
    int out_id = outbox_at(0).id, held = o->temp, gone_ = finished_gone_;
    Draft taken = {0};
    CHECK(mail_unsend(out_id, &taken) && !outbox_count() && finished_gone_ == gone_);
    char *disk = engine_load_blob("outbox");
    CHECK(strstr(disk, "\"undone\":true") && strstr(disk, "\"doubt\":true") && strstr(disk, "nobody knows"));
    Arena was_ = {0};
    drafts_reset();
    outbox_load(json_parse(&was_, disk, strlen(disk)));
    CHECK(outbox_count() == 1 && outbox_at(0).doubt && outbox_at(0).state == 2 && str_eq(outbox_at(0).error, "nobody knows") && outbox_knows(held) && finished_gone_ == gone_);
    arena_free(&was_); free(disk); draft_free(&taken);
    // Let be: gone from the outbox at once, and no order to send it. The server does not take it: in doubt again
    out_id = outbox_at(0).id;
    int steps = as_one;
    for (int turn = 0; turn < 2; turn++) {
        ops_clear();
        outbox_let_be(out_id);
        outbox_retry(out_id);
        outbox_let_be(out_id);
        o = op_last(OP_FILED);
        CHECK(!outbox_count() && !outbox_at(0).id && ops.n == 1 && o && o->draft->to.n == 1 && o->draft->send_at > 0 && !mail_unsend(out_id, NULL));
        if (turn || !o) continue;
        model_sent(o->temp, SENT_DOUBT, "full");
        CHECK(outbox_count() == 1 && outbox_at(0).doubt && outbox_at(0).state == 2 && str_eq(outbox_at(0).error, "full"));
    }
    disk_through();
    CHECK(as_one == steps + 2 && finished_gone_ == 1 && o && atoi(o->parent ? o->parent : "") == o->temp);
    if (o) model_sent(o->temp, SENT_YES, NULL);
    disk_through();
    CHECK(!outbox_count() && finished_gone_ == 2);
    // Several parts: To and Cc have the letter for certain, only a copy for Bcc is in doubt (353). It lies in Sent like any other
    Account *acc1 = account_get(1);
    model_box(1, "Msent")->role = ROLE_SENT;
    for (int way = 0; way < 5; way++) { // let be; deleted, undone, deleted; refused at the second try, then let be; started again; sent again
        char jid[20];
        snprintf(jid, sizeof jid, "InSent%d", way);
        Draft hid = {.account = 1, .subject = "To several", .html = "<p>x</p>", .encrypt = true, .sealed = "finished"};
        addr_push(&hid.to, NULL, "ana@post.example"); addr_push(&hid.bcc, NULL, "hid@post.example");
        AccState st = acc1->state; double sy = acc1->sync;
        acc1->state = ACC_OK; acc1->sync = 1;
        int gone_before = finished_gone_, id_ = mail_send(&hid, 0);
        addrs_free(&hid.to); addrs_free(&hid.bcc);
        o = op_last(OP_SEND);
        int number = o->temp;
        model_begun(number);
        CHECK(outbox_at(0).begun && !mail_unsend(id_, NULL)); // somebody has it
        ops_clear();
        idle = true;
        model_partly(number, jid); // said before the letter is here: that is no sign that somebody deleted it
        model_sent(number, SENT_DOUBT, "nobody knows about hid");
        outbox_check(); outbox_check();
        CHECK(outbox_count() == 1 && outbox_at(0).doubt && !outbox_at(0).email && finished_gone_ == gone_before);
        Email *it = model_email(1, jid, "TS-several");
        set_str(&it->subject, "To several"); vec_push(&it->boxes, model_box_id(1, "Msent")); it->date = it->sent = clock_now(); it->body = BODY_READY;
        model_email_ready(it, false);
        int lies = it->id;
        outbox_check();
        CHECK(outbox_at(0).email == lies && outbox_copies(lies).id == id_ && outbox_copies(lies).doubt && !outbox_for(lies).id && !mail_unsend(id_, NULL));
        if (way == 3) {
            keep_now();
            char *saved = engine_load_blob("outbox");
            Arena m_ = {0};
            drafts_reset();
            outbox_load(json_parse(&m_, saved, strlen(saved)));
            outbox_check();
            CHECK(outbox_count() == 1 && outbox_copies(lies).id == id_ && outbox_at(0).begun && !mail_unsend(id_, NULL) && email_get(lies));
            arena_free(&m_); free(saved);
        }
        if (way == 2) {
            outbox_retry(id_);
            o = op_last(OP_SEND);
            CHECK(o && atoi(o->parent ? o->parent : "") == number && !outbox_copies(lies).doubt && outbox_copies(lies).id == id_);
            model_sent(o->temp, SENT_NO, "This letter is empty.");
            CHECK(outbox_copies(lies).doubt && outbox_knows(number) && str_starts(outbox_copies(lies).error, "This letter is empty. An earlier try"));
        }
        if (way == 4) {
            outbox_retry(id_);
            o = op_last(OP_SEND);
            model_begun(o->temp);
            model_sent(o->temp, SENT_YES, NULL);
            disk_through();
            CHECK(!outbox_count() && email_get(lies) && !outbox_copies(lies).id && finished_gone_ == gone_before + 1 && finished_last == number);
        } else if (way == 1) {
            act_destroy(&lies, 1, 0);
            outbox_check();
            CHECK(outbox_count() == 1); // it can still be undone
            char undone_[80];
            CHECK(act_undo(undone_, sizeof undone_));
            outbox_check();
            CHECK(outbox_count() == 1 && outbox_copies(lies).id == id_ && finished_gone_ == gone_before);
            model_email_gone(1, jid);
            ops_clear();
            outbox_check(); outbox_check();
            disk_through();
            CHECK(!outbox_count() && finished_gone_ == gone_before + 1 && finished_last == number); // the person has decided
        } else {
            ops_clear();
            outbox_let_be(id_);
            disk_through();
            CHECK(!outbox_count() && !op_last(OP_FILED) && email_get(lies) && finished_gone_ == gone_before + 1); // no second one into Sent
        }
        model_email_gone(1, jid);
        acc1->state = st; acc1->sync = sy; idle = false;
        ops_clear();
    }
    // A reply sent from another account: its server cannot mark the letter that was answered, so its own account is told, also when the person lets it be
    model_account(2, "work@post.example");
    model_box(2, "Wsent")->role = ROLE_SENT;
    Email *asked = model_email(1, "Asked", "TAsked");
    set_str(&asked->subject, "Asked"); vec_push(&asked->boxes, model_box_id(1, "Msent")); asked->body = BODY_READY; asked->date = asked->sent = clock_now();
    model_email_ready(asked, false);
    Draft over = {.account = 2, .subject = "Re: Asked", .html = "<p>x</p>", .encrypt = true, .sealed = "finished", .reply_to_email = asked->id};
    addr_push(&over.to, NULL, "ana@post.example"); addr_push(&over.bcc, NULL, "hid@post.example");
    int over_id = mail_send(&over, 0);
    addrs_free(&over.to); addrs_free(&over.bcc);
    o = op_last(OP_SEND);
    int over_temp = o->temp;
    model_begun(over_temp); model_partly(over_temp, "WIn"); model_sent(over_temp, SENT_DOUBT, "nobody knows about hid");
    CHECK(!(asked->flags & F_ANSWERED));
    ops_clear();
    outbox_let_be(over_id);
    o = op_last(OP_KEYWORDS);
    CHECK(!outbox_count() && asked->flags & F_ANSWERED && o && o->account == 1 && o->n == 1 && str_eq(o->jids[0], "Asked") && o->n_add == 1 && str_eq(o->add[0], "$answered"));
    model_email_gone(1, "Asked");
    account_remove(2);
    ops_clear();
    finished_gone_ = 2;
    // Of a letter that is to be encrypted no file goes up by itself
    Draft closed = {.account = 1, .encrypt = true};
    vec_push(&closed.files, ((OutFile){.name = xstrdup("a.txt"), .size = 3}));
    buf_str(&closed.files.v[0].data, "abc");
    draft_attach(&closed, 0);
    CHECK(closed.files.v[0].progress == 1 && !closed.files.v[0].blob);
    draft_free(&closed);
    Addr who[4];
    CHECK(contact_complete("ana", who, 4) == 1);
    // Drafts: ours keeps its number while the server renames it
    in = real_box("Mb1", "Inbox", ROLE_INBOX);
    int drafts = real_box("Mb5", "Drafts", ROLE_DRAFTS);
    model_changed(CH_BOXES);
    Draft w = {.account = 1, .subject = "Slowly", .html = "<p>a</p>"};
    draft_save(&w);
    int mine_id = w.draft_email;
    outbox_flush();
    o = op_last(OP_DRAFT);
    CHECK(o && o->temp == w.id);
    Email *n = model_email(1, "D1", "TD1");
    set_str(&n->subject, "Slowly");
    n->flags = F_DRAFT; n->date = clock_now();
    vec_push(&n->boxes, drafts);
    model_email_ready(n, false);
    model_put_made("Draft", w.id, "D1");
    Query q = {.box = drafts};
    CHECK(mail_list(&q).n == 1 && mail_list(&q).v[0] == mine_id && str_eq(email_get(mine_id)->jid, "D1"));
    draft_save(&w);
    outbox_flush();
    model_email_gone(1, "D1");
    CHECK(mail_list(&q).n == 1);
    model_put_made("Draft", w.id, "D2");
    CHECK(model_find(1, "D2") == email_get(mine_id));
    free(w.mark);
    // The server's search joins ours
    online = true, searched = 0;
    arrive(1, "S1", "TS1", "z@post.example", "Alpha", 10, in, false);
    int s2 = arrive(1, "S2", "TS2", "z@post.example", "Beta", 20, in, false)->id;
    Query s = {.search = "alpha"};
    CHECK(mail_list(&s).n == 1 && mail_list(&s).searching);
    CHECK(COMES(searched));
    model_search_result(searched, 1, (const char *const[]){"S2", "S1", "unknown"}, 3, true);
    CHECK(mail_list(&s).n == 2 && mail_list(&s).v[0] == s2 && !mail_list(&s).searching);
    online = false;
    mail_shutdown();
    ops_clear();
    for (int i = 0; i < kept_keys.n; i++) { free(kept_keys.v[i]); free(kept_json.v[i]); }
    kept_keys.n = kept_json.n = 0;
}

// Mailboxes in an order of one's own, on a server that gave none of them a number
static void in_order(const char *want, int line) {
    Buf b = {0};
    buf_str(&b, "");
    for (int i = 0; i < box_count(); i++) if (box_at(i)->account == 1 && box_at(i)->role == ROLE_NONE) buf_fmt(&b, "%s%s", box_at(i)->parent ? "/" : "", box_at(i)->name);
    checks++;
    if (!str_eq(b.p, want)) { bad++; printf("line %d: %s, not %s\n", line, b.p, want); }
    buf_free(&b);
}
#define ORDER(want) in_order(want, __LINE__)
static void own_order(void) {
    mail_init(false);
    model_account(1, "me@post.example"); model_account(2, "work@post.example");
    int in = real_box("In", "Inbox", ROLE_INBOX), id[5];
    for (int i = 0; i < 5; i++) id[i] = real_box((char[]){'M', (char)('a' + i), 0}, (char[]){(char)('A' + i), 0}, ROLE_NONE);
    Mailbox *far = model_box(2, "X");
    set_str(&far->name, "X");
    model_changed(CH_BOXES | CH_ACCOUNTS);
    enum { A, B, C, D, E };
    ORDER("ABCDE");
    // What comes to nothing: where it stands, itself, no brother, above a role, one with a role, another account
    box_place(id[B], 0, id[C]); box_place(id[E], 0, 0); box_place(id[B], 0, id[B]); box_place(id[B], id[A], id[C]); box_place(id[B], 0, in); box_place(in, 0, id[B]);
    box_place(id[B], 0, far->id); box_place(id[B], far->id, 0); box_place(id[B], id[B], 0); box_place(777, 0, 0); box_place(id[B], 0, 777);
    CHECK(!ops.n && !act_last());
    box_place(id[E], 0, id[B]);
    ORDER("AEBCD");
    CHECK(ops.n == 4 && box_get(id[A])->sort == 0); // A keeps its number, all others need one
    Op *o = op_last(OP_BOX_SET);
    CHECK(o && str_ifind(o->json, "sortOrder") && !str_ifind(o->json, "parentId") && !str_ifind(o->json, "name"));
    SAME(act_last(), "Moved the mailbox E");
    CHECK(act_undo(NULL, 0)); ORDER("ABCDE"); CHECK(!act_last());
    CHECK(act_redo(NULL, 0)); ORDER("AEBCD");
    ops_clear();
    box_place(id[D], 0, id[C]); // now there is room: one is enough
    ORDER("AEBDC"); CHECK(ops.n == 1);
    ops_clear();
    box_place(id[A], 0, 0);
    ORDER("EBDCA"); CHECK(ops.n == 1);
    ops_clear();
    box_place(id[C], 0, id[E]);
    ORDER("CEBDA"); CHECK(ops.n == 1);
    ops_clear();
    // Into another one, beside those that lie there, and out again
    box_place(id[B], id[E], 0); box_place(id[A], id[E], id[B]);
    ORDER("CE/A/BD");
    CHECK(str_ifind(op_last(OP_BOX_SET)->json, "parentId"));
    box_place(id[E], id[A], 0); // into its own child
    ORDER("CE/A/BD");
    box_place(id[A], 0, id[D]);
    ORDER("CE/BAD");
    while (act_undo(NULL, 0)) {}
    ORDER("ABCDE");
    // Any order can be reached, whatever the numbers were, and undo gives them back
    u32 r = 7;
    for (int round = 0; round < 400; round++) {
        int was[5], had = (r = r * 1103515245u + 12345u) >> 16 & 3;
        for (int i = 0; i < 5; i++) { r = r * 1103515245u + 12345u; was[i] = box_get(id[i])->sort = had == 0 ? 0 : had == 1 ? (int)(r >> 16 & 3) : had == 2 ? (int)(r >> 1) : INT32_MAX - (int)(r >> 16 & 1); }
        m.order_dirty = true;
        int line[5], n = 0;
        for (int i = 0; i < box_count(); i++) if (box_at(i)->account == 1 && box_at(i)->role == ROLE_NONE) line[n++] = box_at(i)->id;
        int from = (int)((r = r * 1103515245u + 12345u) >> 16) % 5, to = (int)((r = r * 1103515245u + 12345u) >> 16) % 5; // its place afterwards
        int moved = line[from];
        vec_del(&((struct { int *v; int n; }){line, 5}), from);
        box_place(moved, 0, to < 4 ? line[to] : 0);
        for (int i = 4; i > to; i--) line[i] = line[i - 1];
        line[to] = moved;
        n = 0;
        for (int i = 0; i < box_count(); i++) if (box_at(i)->account == 1 && box_at(i)->role == ROLE_NONE) CHECK(box_at(i)->id == line[n++]);
        CHECK(from == to ? !act_last() : act_undo(NULL, 0) && !act_last());
        for (int i = 0; i < 5; i++) CHECK(box_get(id[i])->sort == was[i]);
    }
    mail_shutdown();
    ops_clear();
    for (int i = 0; i < kept_keys.n; i++) { free(kept_keys.v[i]); free(kept_json.v[i]); }
    kept_keys.n = kept_json.n = 0;
}

// A draft and an answer take the words of a letter along: not before these are here (282, 283)
static int told_n; static bool told_ok; static Draft told;
static void on_here(int email, bool ok, void *user) { told_n++; told_ok = ok; if (user) draft_from_email(email, user); }
static void words_first(void) {
    mail_init(false);
    model_account(1, "me@post.example");
    int in = real_box("Mb1", "Inbox", ROLE_INBOX);
    Email *e = arrive(1, "B1", "TB1", "me@post.example", "Goes on", clock_now(), in, false);
    e->flags |= F_DRAFT;
    Draft d = {0};
    CHECK(e->body == BODY_NONE && !draft_from_email(e->id, &d) && !d.draft_email && e->body == BODY_LOADING);
    told_n = 0;
    mail_when_here(e->id, on_here, &told); mail_when_here(e->id, on_here, NULL);
    CHECK(!told_n);
    e->html = xstrdup("<p>The work of a day</p>");
    model_body(e, BODY_READY);
    CHECK(told_n == 2 && told_ok && str_eq(told.html, "<p>The work of a day</p>") && told.draft_email == e->id);
    draft_free(&told);
    mail_when_here(e->id, on_here, NULL);
    CHECK(told_n == 3 && told_ok); // at once
    CHECK(draft_from_email(e->id, &d));
    draft_free(&d);
    Email *f = arrive(1, "B2", "TB2", "a@post.example", "Never comes", clock_now(), in, false);
    mail_when_here(f->id, on_here, NULL);
    model_body(f, BODY_FAILED);
    CHECK(told_n == 4 && !told_ok);
    mail_when_here(f->id, on_here, NULL);
    model_email_gone(1, "B2");
    CHECK(told_n == 5 && !told_ok);
    mail_when_here(4711, on_here, NULL);
    CHECK(told_n == 6 && !told_ok);
    Email *g = arrive(1, "B3", "TB3", "a@post.example", "Too late", clock_now(), in, false);
    mail_when_here(g->id, on_here, NULL);
    double t = calm_s();
    CHECK(COMES(told_n == 7) && calm_s() - t < 6.5);
    CHECK(told_n == 7 && !told_ok && g->body == BODY_FAILED);
    mail_want_body(g->id);
    CHECK(g->body == BODY_LOADING);
    model_body(g, BODY_READY);
    CHECK(told_n == 7);
    mail_when_here(arrive(1, "B4", "TB4", "a@post.example", "At the end", clock_now(), in, false)->id, on_here, NULL);
    mail_shutdown();
    CHECK(told_n == 7);
    ops_clear();
    for (int i = 0; i < kept_keys.n; i++) { free(kept_keys.v[i]); free(kept_json.v[i]); }
    kept_keys.n = kept_json.n = 0;
}

// A letter sent without a connection: it waits in sight, over a restart too, can be opened and taken back, and is replaced by the server's own (250)
static int here_n; static char here_text[64];
static void on_file(const void *p, size_t n, const char *err, void *user) { (void)user; here_n++; snprintf(here_text, sizeof here_text, "%s%.*s", err ? "!" : "", err ? 0 : (int)n, err ? "" : (const char *)p); }
static int sent_n(void) { Mailbox *b = box_role(1, ROLE_SENT); return b ? mail_list(&(Query){.box = b->id}).n : -1; }
static void waiting_letters(void) {
    Email *asks = NULL, *mine;
    int out = 0;
    for (int run = 0; run < 2; run++) {
        mail_init(false);
        Account *a = model_account(1, "me@post.example");
        a->state = ACC_OFFLINE;
        a->sync = 1;
        CHECK(outbox_count() == run && !outbox_at(0).email); // nowhere to show it yet
        int in = real_box("Mb1", "Inbox", ROLE_INBOX);
        real_box("Mb2", "Sent", ROLE_SENT); real_box("Mb3", "Drafts", ROLE_DRAFTS);
        model_changed(CH_BOXES | CH_ACCOUNTS);
        if (run) CHECK(sent_n() == 1); // the letter it answers has not been loaded yet
        asks = arrive(1, "Q1", "TQ1", "beka@post.example", "Coming?", clock_now() - 900, in, false);
        if (!run) {
            Draft d;
            asks->text = xstrdup("Well?"); asks->body = BODY_READY;
            draft_reply(asks->id, false, NULL, &d);
            OutFile f = {.name = xstrdup("map.txt"), .type = xstrdup("text/plain")};
            buf_str(&f.data, "left, then right");
            vec_push(&d.files, f);
            out = mail_send(&d, 0);
            draft_free(&d);
        } else model_changed(CH_EMAILS);
        OutItem o = outbox_at(0);
        mine = email_get(o.email);
        CHECK(outbox_count() == 1 && o.id == out && o.state == 1 && o.offline && mine && sent_n() == 1);
        if (!mine) return;
        CHECK(mine->thread == asks->thread && thread_get(asks->thread)->emails.n == 2 && mine->files.n == 1 && mine->flags & F_ATTACH && mine->body == BODY_READY && !(asks->flags & F_ANSWERED));
        if (!run) {
            here_n = 0;
            mail_blob(mine->id, mine->files.v[0].blob, on_file, NULL);
            CHECK(here_n == 1); SAME(here_text, "left, then right");
        }
        if (run) break;
        mail_shutdown();
        ops_clear();
    }
    // Taken back while there is no connection; not any more once it may be on its way
    Account *a = account_get(1);
    a->state = ACC_OK;
    CHECK(!mail_unsend(out, NULL) && !outbox_at(0).offline);
    a->state = ACC_OFFLINE;
    CHECK(strstr(mail_unsend_why(), "just being sent")); // on its way, and nobody knows yet whether it gets there (560)
    taken_back = TAKEN_TOO_LATE; // the engine has the last word: it has gone, and that news is still on its way here (544)
    ops_clear();
    CHECK(!mail_unsend(out, NULL) && outbox_count() == 1 && !op_last(OP_UNSEND) && sent_n() == 1);
    taken_back = TAKEN;
    Draft back = {0};
    CHECK(mail_unsend(out, &back) && !outbox_count() && !sent_n() && thread_get(asks->thread)->emails.n == 1 && str_ifind(back.html, "Well?") && back.reply_to_email == asks->id);
    // Sent again. It stays until the server's own is here, so that it is never gone from sight, and is no longer waiting
    out = mail_send(&back, 0);
    mine = email_get(outbox_at(0).email);
    int id = mine->id, temp = op_last(OP_SEND)->temp;
    model_sent(temp, true, NULL);
    CHECK(!outbox_count() && sent_n() == 1 && email_get(id) && !outbox_for(id).id && asks->flags & F_ANSWERED);
    Email *own = model_email(1, "S9", "TQ1");
    set_str(&own->subject, "Re: Coming?");
    addr_push(&own->from, NULL, "me@post.example"); addr_push(&own->to, NULL, "beka@post.example");
    vec_push(&own->boxes, box_role(1, ROLE_SENT)->id);
    own->date = clock_now();
    model_email_ready(own, false);
    CHECK(sent_n() == 1 && !email_get(id) && thread_get(asks->thread)->emails.n == 2);
    // An old letter with the same subject does not stand in for one that waits; a refused one stays in sight
    out = mail_send(&back, 0);
    Email *old = model_email(1, "S8", "TQ1");
    set_str(&old->subject, "Re: Coming?");
    addr_push(&old->from, NULL, "me@post.example"); addr_push(&old->to, NULL, "beka@post.example");
    vec_push(&old->boxes, box_role(1, ROLE_SENT)->id);
    old->date = clock_now() - 5000;
    model_email_ready(old, false);
    CHECK(sent_n() == 3 && outbox_at(0).email);
    model_sent(op_last(OP_SEND)->temp, false, "Nobody of that name");
    OutItem o = outbox_for(outbox_at(0).email);
    CHECK(o.state == 2 && sent_n() == 3); SAME(o.error, "Nobody of that name");
    CHECK(mail_unsend(out, NULL) && sent_n() == 2);
    draft_free(&back);
    mail_shutdown();
    ops_clear();
    for (int i = 0; i < kept_keys.n; i++) { free(kept_keys.v[i]); free(kept_json.v[i]); }
    kept_keys.n = kept_json.n = 0;
}

// A meeting of our own out of a file: the server is asked to be quiet, and so it is when that is taken back, done again, deleted and brought back
static void nobody_is_told(void) {
    mail_init(false);
    model_account(1, "me@post.example");
    model_calendar(1, "C1");
    CalEvent *tea = model_event(1, "V1");
    tea->calendar = cal_at(0)->id;
    set_str(&tea->uid, "tea"); set_str(&tea->title, "Tea"); set_str(&tea->zone, "UTC"); set_str(&tea->rrule, "FREQ=DAILY");
    tea->start = clock_now() / 3600 * 3600; tea->end = tea->start + 3600;
    model_changed(CH_CALENDAR | CH_ACCOUNTS);
    char ics[] = "/tmp/fosta-quiet-XXXXXX", at[20], err[256];
    const time_t soon = clock_now() + 5 * 86400;
    int fd = mkstemp(ics);
    strftime(at, sizeof at, "%Y%m%dT%H%M%SZ", gmtime(&soon));
    dprintf(fd, "BEGIN:VCALENDAR\r\nVERSION:2.0\r\nBEGIN:VEVENT\r\nUID:quiet-1\r\nDTSTART:%s\r\nDURATION:PT1H\r\nSUMMARY:Archived\r\nORGANIZER:mailto:%s\r\nATTENDEE:mailto:x@else.example\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n", at, "me@post.example");
    close(fd); ops_clear();
    #define QUIET(t) CHECK(ops.n == 1 && ops.v[0]->type == (t) && ops.v[0]->quiet); ops_clear()
    event_save(&(CalEvent){.title = "Made here", .start = clock_now() + 3600, .end = clock_now() + 7200}, 0, 0);
    CHECK(ops.n == 1 && ops.v[0]->fresh); ops_clear(); // nobody else can have its uid. When it comes back, it may be there already
    act_undo(NULL, 0); ops_clear(); act_redo(NULL, 0); CHECK(ops.n == 1 && ops.v[0]->type == OP_PUT && !ops.v[0]->fresh); ops_clear();
    CHECK(cal_import(ics, cal_at(0)->id, err)); CHECK(!ops.v[0]->fresh); QUIET(OP_PUT); // its uid is that of the file (674)
    for (int i = 0; i < 2; i++) { CHECK(!act_hears(true, NULL)); act_undo(NULL, 0); QUIET(OP_DEL); CHECK(!act_hears(false, NULL)); act_redo(NULL, 0); QUIET(OP_PUT); }
    CHECK(!event_hears(event_by("Archived"), NULL)); event_delete(event_by("Archived"), 0, 0); QUIET(OP_DEL);
    CHECK(!act_hears(true, NULL)); act_undo(NULL, 0); QUIET(OP_PUT);
    CalEvent *e = event_copy(event_get(event_by("Archived"))); e->start += 3600; e->end += 3600; event_save(e, 0, 0); event_free(e); // now they are told
    CHECK(ops.n == 1 && !ops.v[0]->quiet && act_hears(true, NULL) == HEARS_GUESTS && event_hears(event_by("Archived"), NULL) == HEARS_GUESTS); ops_clear();
    ops_clear(); unlink(ics);
    #undef QUIET
    // A changed day of a series is deleted: one change for the server, and not two
    const i64 third = event_get(event_by("Tea"))->start + 2 * 86400;
    e = event_copy(event_get(event_by("Tea"))); e->start = third + 1800; e->end = third + 5400;
    const int alone = event_save(e, 1, third); event_free(e); ops_clear();
    CHECK(event_get(alone)->recurrence == third); event_delete(alone, 1, third);
    CHECK(ops.n == 1 && ops.v[0]->type == OP_PUT && strstr(ops.v[0]->json, "\"excluded\":true") && !strstr(ops.v[0]->json, "null"));
    mail_shutdown(); ops_clear();
}

// ── Calendars out of files and letters (687, 692, 693, 697) ─────
#define BERLIN(key, when) key ";TZID=Europe/Berlin:" when "\r\n"
#define VEVENT(uid, lines) "BEGIN:VEVENT\r\nUID:" uid "\r\n" lines "END:VEVENT\r\n"
#define SERIES(more) VEVENT("series", BERLIN("DTSTART", "20310304T100000") "DURATION:PT1H\r\nSUMMARY:Choir\r\nRRULE:FREQ=WEEKLY;COUNT=4\r\n" more)
#define LATER_DAY(more) VEVENT("series", BERLIN("RECURRENCE-ID", "20310311T100000") BERLIN("DTSTART", "20310311T150000") "DURATION:PT1H\r\nSUMMARY:Choir, at three\r\n" more)
#define WHOLE_DAY(more) VEVENT("series", BERLIN("RECURRENCE-ID", "20310318T100000") "DTSTART;VALUE=DATE:20310318\r\nSUMMARY:Choir, all day\r\n" more)
#define FILE_OF(events) "BEGIN:VCALENDAR\r\nVERSION:2.0\r\n" events "END:VCALENDAR\r\n"
static const char *cal_march(void) { // what stands in the calendar in March 2031
    static char out[600];
    Occurrence o[20];
    Buf b = {0};
    buf_str(&b, "");
    for (int i = 0, n = cal_range(time_parse_iso("2031-03-01T00:00:00Z"), time_parse_iso("2031-04-01T00:00:00Z"), o, 20); i < n; i++) {
        const CalEvent *e = event_get(o[i].event);
        int t[6];
        zone_from_utc(e->all_day ? "UTC" : "Europe/Berlin", o[i].start, t);
        buf_fmt(&b, "%s%d", b.n ? ", " : "", t[2]);
        if (!e->all_day) buf_fmt(&b, " %d:%02d", t[3], t[4]);
        buf_fmt(&b, " %s", e->title);
    }
    snprintf(out, sizeof out, "%s", b.p ? b.p : "");
    buf_free(&b);
    return out;
}
static bool cal_takes(const char *file, int calendar, int fresh, int newer, int known) { // as many of them as that
    CalEvent **v;
    char method[16];
    int n = ics_parse(file, strlen(file), &v, method), c[3] = {0};
    bool any = cal_take(v, n, calendar);
    cal_brought(&c[0], &c[1], &c[2]);
    for (int i = 0; i < n; i++) event_free(v[i]);
    if (n) free(v);
    if (any && c[0] == fresh && c[1] == newer && c[2] == known) return true;
    printf("  %d came, %d newer, %d known; not %d, %d, %d\n", c[0], c[1], c[2], fresh, newer, known);
    return false;
}
static void cal_two_accounts(void) {
    mail_init(false);
    model_account(1, "me@post.example"); model_account(2, "work@post.example");
    model_calendar(1, "C1"); model_calendar(1, "C2"); model_calendar(2, "C9");
    model_changed(CH_CALENDAR | CH_ACCOUNTS); ops_clear();
}
static void out_of_files(void) {
    static const char WHOLE[] = "4 10:00 Choir, 11 15:00 Choir, at three, 18 Choir, all day, 25 10:00 Choir";
    static const char *const ORDERS[] = {FILE_OF(SERIES("") LATER_DAY("") WHOLE_DAY("")), FILE_OF(LATER_DAY("") WHOLE_DAY("") SERIES(""))}; // whichever stands first
    for (int i = 0; i < 2; i++) {
        cal_two_accounts();
        const int one = cal_at(0)->id, two = cal_at(1)->id;
        CHECK(cal_takes(ORDERS[i], one, 3, 0, 0)); SAME(cal_march(), WHOLE);
        CHECK(ops.n && ops.v[0]->quiet && strstr(ops.v[0]->json, "\"recurrenceOverrides\""));
        // Once more, and into another calendar of that account: they are there. No order goes out, and there is nothing to take back
        const char *last = act_last();
        ops_clear();
        CHECK(cal_takes(ORDERS[i], one, 0, 0, 3) && cal_takes(ORDERS[!i], two, 0, 0, 3) && !ops.n && act_last() == last); SAME(cal_march(), WHOLE);
        // In another account it is another one
        CHECK(cal_takes(ORDERS[i], cal_at(2)->id, 3, 0, 0));
        CHECK(act_undo(NULL, 0)); SAME(cal_march(), WHOLE);
        // A newer version changes it where it lies; an older one does not. With the same number the stamp counts
        ops_clear();
        CHECK(cal_takes(FILE_OF(SERIES("SEQUENCE:2\r\nLOCATION:Hall\r\n")), two, 0, 1, 0) && ops.n == 1);
        CHECK(event_get(event_find_uid("series"))->calendar == one); SAME(event_get(event_find_uid("series"))->place, "Hall");
        CHECK(cal_takes(FILE_OF(SERIES("SEQUENCE:1\r\nLOCATION:Barn\r\n")), one, 0, 0, 1)); SAME(event_get(event_find_uid("series"))->place, "Hall");
        CHECK(cal_takes(FILE_OF(SERIES("SEQUENCE:2\r\nDTSTAMP:20310101T000000Z\r\nLOCATION:Attic\r\n")), one, 0, 0, 1)); // without a stamp here nobody knows
        CHECK(cal_takes(FILE_OF(SERIES("SEQUENCE:3\r\nDTSTAMP:20310101T000000Z\r\nLOCATION:Attic\r\n")), one, 0, 1, 0));
        CHECK(cal_takes(FILE_OF(SERIES("SEQUENCE:3\r\nDTSTAMP:20310102T000000Z\r\nLOCATION:Cellar\r\n") LATER_DAY("SEQUENCE:3\r\nLOCATION:Cellar\r\n")), one, 0, 2, 0)); SAME(cal_march(), WHOLE);
        CHECK(cal_takes(FILE_OF(SERIES("SEQUENCE:3\r\nDTSTAMP:20310103T000000Z\r\nLOCATION:Cellar\r\n")), one, 0, 0, 1)); // the same in all but the stamp
        CalEvent *mine = event_get(event_find_uid("series"));
        vec_push(&mine->alarms, 20);
        CHECK(cal_takes(FILE_OF(SERIES("SEQUENCE:4\r\nLOCATION:Roof\r\n")), one, 0, 1, 0) && event_get(event_find_uid("series"))->alarms.n == 1); // our reminder stays
        // A day that was deleted here does not come back with the old file
        event_delete(event_find_uid("series"), 1, time_parse_iso("2031-03-11T09:00:00Z"));
        CHECK(cal_takes(ORDERS[i], one, 0, 0, 3)); SAME(cal_march(), "4 10:00 Choir, 18 Choir, all day, 25 10:00 Choir");
        mail_shutdown(); ops_clear();
    }
    // A series that came without its days, as from the preview before, gets them; and days without their series have a uid each
    cal_two_accounts();
    const int one = cal_at(0)->id;
    CHECK(cal_takes(FILE_OF(SERIES("")), one, 1, 0, 0) && cal_takes(ORDERS[1], one, 2, 0, 1)); SAME(cal_march(), WHOLE);
    mail_shutdown(); cal_two_accounts();
    for (int i = 0; i < 2; i++) CHECK(cal_takes(FILE_OF(LATER_DAY("") WHOLE_DAY("")), cal_at(0)->id, i ? 0 : 2, 0, i ? 2 : 0));
    SAME(cal_march(), "11 15:00 Choir, at three, 18 Choir, all day");
    // Both are days of a series that nobody sees; and when that comes as well, there is one of each
    CHECK(event_find(1, "series", time_parse_iso("2031-03-11T09:00:00Z")) && event_find(1, "series", time_parse_iso("2031-03-18T09:00:00Z")) && !event_get(event_find_uid("series"))->rrule);
    CHECK(cal_takes(FILE_OF(SERIES("SEQUENCE:1\r\n")), cal_at(1)->id, 0, 1, 0)); SAME(cal_march(), WHOLE);
    mail_shutdown(); cal_two_accounts();
    CHECK(cal_takes(FILE_OF(LATER_DAY("")), cal_at(0)->id, 1, 0, 0) && event_get(1)->recurrence && str_eq(event_get(1)->uid, "series")); // one alone keeps its place in the series
    CHECK(cal_takes(FILE_OF(SERIES("") WHOLE_DAY("")), cal_at(0)->id, 2, 0, 0)); SAME(cal_march(), "4 10:00 Choir, 11 10:00 Choir, 18 Choir, all day, 25 10:00 Choir");
    // Nothing is changed in a calendar that may only be read
    mail_shutdown(); cal_two_accounts();
    CHECK(cal_takes(ORDERS[0], cal_at(0)->id, 3, 0, 0));
    cal_at(0)->readonly = true;
    CHECK(cal_takes(FILE_OF(SERIES("SEQUENCE:2\r\nLOCATION:Hall\r\n")), cal_at(1)->id, 0, 0, 1));
    mail_shutdown(); ops_clear();
}
static int cal_letter(const char *ics) {
    static char jid[12], file[12];
    static int n;
    snprintf(jid, sizeof jid, "Inv%d", ++n); snprintf(file, sizeof file, "B%d", n);
    blob_text = ics;
    Email *e = arrive(1, jid, jid, "boss@else.example", "Choir", clock_now(), real_box("Mb1", "Inbox", ROLE_INBOX), false);
    e->body = BODY_READY;
    e->flags |= F_INVITE;
    vec_push(&e->files, ((Attachment){.name = xstrdup("invite.ics"), .type = xstrdup("text/calendar"), .blob = xstrdup(file), .size = 1}));
    return e->id;
}
static CalEvent *cal_asked(int letter) {
    CalEvent *e = xcalloc(1, sizeof *e);
    char method[16];
    bool here = false;
    CHECK(COMES(here || (here = event_from_email(letter, e, method)))); // once: it fills e anew each time
    return e;
}
static void cal_called(CalEvent *e, int version, const char *then) { // that letter is answered, or carried out
    CHECK(event_version(e) == version || (printf("  version %d, not %d\n", event_version(e), version), false));
    if (e->cancelled) event_called_off(e); else CHECK(event_answer_to(e, 1, NULL));
    SAME(cal_march(), then);
    const int letter = e->letter;
    const bool off = e->cancelled;
    event_free(e);
    if (off) return;
    e = cal_asked(letter); // looked at again: it has been said
    CHECK(!event_version(e) || (printf("  still %d: %s\n", event_version(e), then), false));
    event_free(e);
}
static void out_of_letters(void) {
    #define BOTH(n) "ORGANIZER:mailto:boss@else.example\r\nATTENDEE:mailto:me@post.example\r\nSEQUENCE:" n "\r\n"
    #define REQUESTED(events) "BEGIN:VCALENDAR\r\nMETHOD:REQUEST\r\n" events "END:VCALENDAR\r\n"
    #define CALLS_OFF(events) "BEGIN:VCALENDAR\r\nMETHOD:CANCEL\r\n" events "END:VCALENDAR\r\n"
    #define CHOIR "SUMMARY:Choir\r\n"
    static const char WHOLE[] = "4 10:00 Choir, 11 15:00 Choir, at three, 18 Choir, all day, 25 10:00 Choir";
    for (int first = 0; first < 2; first++) {
        cal_two_accounts();
        CalEvent *e = cal_asked(cal_letter(first ? REQUESTED(LATER_DAY(BOTH("1")) SERIES(BOTH("1")) WHOLE_DAY(BOTH("1"))) : REQUESTED(SERIES(BOTH("1")) LATER_DAY(BOTH("1")) WHOLE_DAY(BOTH("1")))));
        CHECK(!e->recurrence && e->rrule && event_letter_days(e) == 2); SAME(e->title, "Choir");
        cal_called(e, 0, WHOLE);
        for (int i = 1; event_get(i); i++) CHECK(event_get(i)->my_status == 1 && event_me(event_get(i))->status == 1); // and those days with it
        // A letter that moves another day beside one that is known: there is news in it, and it is taken over
        cal_called(cal_asked(cal_letter(REQUESTED(SERIES(BOTH("1")) LATER_DAY(BOTH("1")) WHOLE_DAY(BOTH("1"))
            VEVENT("series", BERLIN("RECURRENCE-ID", "20310325T100000") BERLIN("DTSTART", "20310326T100000") "DURATION:PT1H\r\n" CHOIR BOTH("2"))))), 1, "4 10:00 Choir, 11 15:00 Choir, at three, 18 Choir, all day, 26 10:00 Choir");
        // Two days are called off in one letter; it is one deed
        cal_called(cal_asked(cal_letter(CALLS_OFF(LATER_DAY(BOTH("3")) VEVENT("series", BERLIN("RECURRENCE-ID", "20310325T100000") BERLIN("DTSTART", "20310325T100000") CHOIR BOTH("3"))))), 0, "4 10:00 Choir, 18 Choir, all day");
        CHECK(act_undo(NULL, 0)); SAME(cal_march(), "4 10:00 Choir, 11 15:00 Choir, at three, 18 Choir, all day, 26 10:00 Choir");
        // Two days, without the series, are both moved
        cal_called(cal_asked(cal_letter(REQUESTED(VEVENT("series", BERLIN("RECURRENCE-ID", "20310304T100000") BERLIN("DTSTART", "20310305T100000") "DURATION:PT1H\r\n" CHOIR BOTH("4"))
            VEVENT("series", BERLIN("RECURRENCE-ID", "20310311T100000") BERLIN("DTSTART", "20310312T100000") "DURATION:PT1H\r\n" CHOIR BOTH("4"))))), 1, "5 10:00 Choir, 12 10:00 Choir, 18 Choir, all day, 26 10:00 Choir");
        // And the whole series
        cal_called(cal_asked(cal_letter(CALLS_OFF(SERIES(BOTH("5"))))), 0, "");
        mail_shutdown(); ops_clear();
    }
    // Two days of a series that is not here: both are answered, moved and called off
    cal_two_accounts();
    #define TWO(n, a, b) VEVENT("series", BERLIN("RECURRENCE-ID", "20310311T100000") BERLIN("DTSTART", a) "DURATION:PT1H\r\n" CHOIR BOTH(n)) VEVENT("series", BERLIN("RECURRENCE-ID", "20310318T100000") BERLIN("DTSTART", b) "DURATION:PT1H\r\n" CHOIR BOTH(n))
    cal_called(cal_asked(cal_letter(REQUESTED(TWO("1", "20310311T100000", "20310318T120000")))), 0, "11 10:00 Choir, 18 12:00 Choir");
    for (int i = 0; i < 2; i++) CHECK(event_get(event_find(1, "series", time_parse_iso(i ? "2031-03-18T09:00:00Z" : "2031-03-11T09:00:00Z")))->my_status == 1);
    cal_called(cal_asked(cal_letter(REQUESTED(TWO("2", "20310311T100000", "20310319T120000")))), 1, "11 10:00 Choir, 19 12:00 Choir"); // only the second one is another
    cal_called(cal_asked(cal_letter(CALLS_OFF(TWO("3", "20310311T100000", "20310319T120000")))), 0, "");
    mail_shutdown(); ops_clear();
    blob_text = "x";
}
// ── What a guest has said, in his letter (989, 990) ─────────────
static bool loud(void) { for (int i = 0; i < ops.n; i++) if (!ops.v[i]->quiet) return true; return false; }
static int said_on(i64 day) { // what the calendar has of him; day 0: of the whole series
    const CalEvent *e = event_get(event_find(1, "series", day));
    for (int i = 0; e && i < e->guests.n; i++) if (str_eq(e->guests.v[i].email, "guest@else.example")) return e->guests.v[i].status;
    return -1;
}
static void said_is(CalEvent *e, int said, int has, bool old, int more) {
    GuestSaid s = {0};
    CHECK(event_said(e, &s)); CHECK(str_eq(s.who->email, "guest@else.example"));
    CHECK((s.said == said && s.has == has && s.old == old && s.more == more && !s.event == (has < 0)) || (printf("  said %d has %d old %d more %d event %d\n", s.said, s.has, s.old, s.more, s.event), false));
}
static void said_in_letters(void) {
    #define ITS_GUEST "ORGANIZER:mailto:me@post.example\r\nATTENDEE;PARTSTAT=NEEDS-ACTION:mailto:guest@else.example\r\n"
    #define SAYS(what, n) "ORGANIZER:mailto:me@post.example\r\nATTENDEE;PARTSTAT=" what ":mailto:guest@else.example\r\nSEQUENCE:" n "\r\n"
    #define REPLIES(events) "BEGIN:VCALENDAR\r\nMETHOD:REPLY\r\n" events "END:VCALENDAR\r\n"
    #define DAY(rid, start, more) VEVENT("series", BERLIN("RECURRENCE-ID", rid) BERLIN("DTSTART", start) "DURATION:PT1H\r\n" more)
    const i64 first = time_parse_iso("2031-03-04T09:00:00Z"), week = 7 * 86400;
    cal_two_accounts();
    CHECK(cal_takes(FILE_OF(SERIES(ITS_GUEST "SEQUENCE:1\r\n") LATER_DAY(ITS_GUEST "SEQUENCE:1\r\n")), cal_at(0)->id, 2, 0, 0)); ops_clear();
    // One letter with the days of two weeks: one that is different, and one like the others
    CalEvent *e = cal_asked(cal_letter(REPLIES(DAY("20310311T100000", "20310311T150000", SAYS("ACCEPTED", "1")) DAY("20310325T100000", "20310325T100000", SAYS("DECLINED", "1")))));
    const int waiting = outbox_count();
    said_is(e, 1, 0, false, 1); CHECK(!ops.n); // to be looked at only
    event_said_enter(e, true);
    CHECK(said_on(first + week) == 1 && said_on(first + 3 * week) == 2 && said_on(0) == 0); said_is(e, 1, 1, false, 0);
    CHECK(ops.n && !loud() && ops.v[0]->type == OP_PUT && outbox_count() == waiting); ops_clear();
    CHECK(!act_hears(true, NULL) && act_undo(NULL, 0)); CHECK(said_on(first + week) == 0 && said_on(first + 3 * week) == 0); CHECK(ops.n && ops.v[0]->quiet); ops_clear();
    CHECK(act_redo(NULL, 0) && said_on(first + 3 * week) == 2); event_said_enter(e, false); CHECK(!said_on(first + week) && !said_on(first + 3 * week)); event_free(e); ops_clear();
    // To the time that the day had before it was moved
    e = cal_asked(cal_letter(REPLIES(DAY("20310311T100000", "20310311T100000", SAYS("ACCEPTED", "0"))))); said_is(e, 1, 0, true, 0); event_free(e);
    // The whole series: its hour is what counts, and which day of it the letter names does not
    e = cal_asked(cal_letter(REPLIES(VEVENT("series", BERLIN("DTSTART", "20310311T100000") SAYS("TENTATIVE", "0"))))); said_is(e, 3, 0, false, 0); event_said_enter(e, true); CHECK(said_on(0) == 3 && ops.n == 1 && ops.v[0]->quiet); event_free(e); ops_clear();
    e = cal_asked(cal_letter(REPLIES(VEVENT("series", BERLIN("DTSTART", "20310304T090000") SAYS("ACCEPTED", "0"))))); said_is(e, 1, 3, true, 0); event_free(e);
    // Whoever is no guest, an event that is not here, a day that is gone: nothing to enter
    e = cal_asked(cal_letter(REPLIES(VEVENT("other", BERLIN("DTSTART", "20310304T100000") SAYS("ACCEPTED", "1"))))); said_is(e, 1, -1, false, 0); event_said_enter(e, true); event_free(e);
    event_delete(event_find_uid("series"), 1, first + 2 * week); ops_clear();
    e = cal_asked(cal_letter(REPLIES(DAY("20310318T100000", "20310318T100000", SAYS("ACCEPTED", "1"))))); said_is(e, 1, -1, false, 0); event_said_enter(e, true); event_free(e);
    e = cal_asked(cal_letter(REPLIES(VEVENT("series", BERLIN("DTSTART", "20310304T100000") "ORGANIZER:mailto:me@post.example\r\nATTENDEE;PARTSTAT=ACCEPTED:mailto:crasher@else.example\r\n"))));
    GuestSaid s = {0}; CHECK(event_said(e, &s) && s.event && s.has == -1); event_said_enter(e, true); event_free(e);
    CHECK(!ops.n && said_on(0) == 3);
    // Somebody else's event: another guest's answer to it is none of ours
    CHECK(cal_takes(FILE_OF(VEVENT("theirs", BERLIN("DTSTART", "20310304T100000") "ORGANIZER:mailto:boss@else.example\r\nATTENDEE:mailto:me@post.example\r\nATTENDEE:mailto:guest@else.example\r\n")), cal_at(0)->id, 1, 0, 0)); ops_clear();
    e = cal_asked(cal_letter(REPLIES(VEVENT("theirs", BERLIN("DTSTART", "20310304T100000") "ORGANIZER:mailto:boss@else.example\r\nATTENDEE;PARTSTAT=ACCEPTED:mailto:guest@else.example\r\n"))));
    CHECK(event_said(e, &s) && !s.event); event_said_enter(e, true); CHECK(!ops.n); event_free(e);
    mail_shutdown(); ops_clear();
    blob_text = "x";
}

// ── Reminders: when they are due (696), and what is known of them after the end (699) ─
static void cal_dues(void) {
    cal_two_accounts();
    const i64 now = clock_now() / 60 * 60, day = 86400;
    static const struct { i64 start; int alarm; bool all_day; const char *rule; } E[] = {{14 * 86400, 14 * 1440, false, NULL}, {365 * 86400ll, 364 * 1440, false, NULL}, {3600, 5, false, "FREQ=DAILY"}, {40 * 86400, 0, true, NULL}, {7200, 10, false, NULL}};
    for (int i = 0; i < COUNT(E); i++) {
        char jid[8];
        snprintf(jid, sizeof jid, "V%d", i);
        CalEvent *e = model_event(1, jid);
        e->calendar = cal_at(0)->id;
        set_str(&e->uid, jid); set_str(&e->title, jid); set_str(&e->zone, "UTC"); if (E[i].rule) set_str(&e->rrule, E[i].rule);
        e->all_day = E[i].all_day;
        e->start = e->all_day ? (now / day) * day + E[i].start : now + E[i].start; e->end = e->start + (e->all_day ? day : 3600);
        vec_push(&e->alarms, E[i].alarm);
    }
    model_changed(CH_CALENDAR);
    Due d[20];
    CHECK(cal_due(now - 1, now + 3300, d, 20) == 2 && d[0].event == event_by("V0") && d[0].at == now && d[0].start == now + 14 * day && d[1].event == event_by("V2") && d[1].at == now + 3300);
    CHECK(cal_due(now, now + 3299, d, 20) == 0 && cal_due(now + day - 1, now + day, d, 20) == 1 && d[0].event == event_by("V1"));
    CHECK(cal_due(now, now + 7200, d, 1) == 1 && d[0].at == now + 3300); // the first one, if there is no room for all
    const i64 begins = zone_to_utc(NULL, 2031, 3, 4, 0, 0, 0); // a whole day begins at midnight here
    CalEvent *e = event_get(event_by("V3"));
    e->start = time_parse_iso("2031-03-04T00:00:00Z"); e->end = e->start + day;
    CHECK(cal_due(begins - 1, begins, d, 20) == 1 && d[0].event == e->id && d[0].at == begins && d[0].start == e->start);
    // Over a restart: by names that stay
    due_note(event_get(event_by("V2")), now + 3600, now + 3300, false);
    due_note(event_get(event_by("V2")), now + 3600, now + 3300, false);
    due_note(event_get(event_by("V4")), now + 7200, now + 7000, true);
    mail_shutdown();
    cal_two_accounts();
    const DueNote *v;
    CHECK(due_notes(&v) == 2 && !v[0].snoozed && v[0].start == now + 3600 && v[0].at == now + 3300 && v[1].snoozed && v[1].account == 1); SAME(v[1].uid, "V4");
    due_forget(0);
    CHECK(due_notes(&v) == 1 && v[0].snoozed);
    due_forget(0);
    mail_shutdown(); ops_clear();
    for (int i = 0; i < kept_keys.n; i++) { free(kept_keys.v[i]); free(kept_json.v[i]); }
    kept_keys.n = kept_json.n = 0;
}

// An account that is taken out takes its calendars and events along, and its server hears nothing of it
static void account_leaves(void) {
    mail_init(false);
    model_account(1, "me@post.example"); model_account(2, "work@post.example");
    for (int a = 1; a < 3; a++) {
        Calendar *c = model_calendar(a, "C1");
        set_str(&c->name, "Plans");
        CalEvent *e = model_event(a, "V1");
        e->calendar = c->id;
        set_str(&e->uid, a == 1 ? "stays" : "goes");
        set_str(&e->title, "Tea");
        e->start = clock_now(); e->end = e->start + 3600;
    }
    CHECK(cal_count() == 2 && cal_at(0)->color != cal_at(1)->color); // both servers call theirs "C1", and give no colour (885)
    int box = real_box("Mb8", "Scheduled", ROLE_SCHEDULED);
    model_changed(CH_CALENDAR | CH_ACCOUNTS | CH_BOXES);
    Occurrence o[4];
    CHECK(cal_range(clock_now() - 60, clock_now() + 60, o, 4) == 2 && event_find_uid("goes"));
    account_remove(2);
    CHECK(!ops.n && cal_count() == 1 && cal_at(0)->account == 1);
    CHECK(!event_find_uid("goes") && event_find_uid("stays") && cal_range(clock_now() - 60, clock_now() + 60, o, 4) == 1);
    // A letter for later lies in "Scheduled" when the engine has put it there, not twice
    Draft d = {.account = 1, .subject = "Tomorrow", .html = "x", .send_at = clock_now() + 3600};
    int out = mail_send(&d, 0);
    CHECK(outbox_count() == 1 && outbox_at(0).state == 3 && !box_get(box)->total && mail_list(&(Query){.box = box}).n == 1); // the server counts, not we
    CHECK(op_last(OP_SEND) && str_eq(op_last(OP_SEND)->name, "later")); // the engine has to know that this is a time, and not an Undo
    CHECK(mail_unsend(out, NULL) && !outbox_count() && !mail_list(&(Query){.box = box}).n && op_last(OP_UNSEND));
    out = mail_send(&d, 0);
    Email *its = model_email(1, "H1", "TH1");
    set_str(&its->subject, "Tomorrow");
    addr_push(&its->from, NULL, "me@post.example");
    vec_push(&its->boxes, box);
    its->date = clock_now();
    model_email_ready(its, false);
    CHECK(mail_list(&(Query){.box = box}).n == 1 && mail_list(&(Query){.box = box}).v[0] == its->id && outbox_count() == 1);
    model_changed(CH_EMAILS);
    CHECK(mail_list(&(Query){.box = box}).n == 1);
    CHECK(mail_unsend(out, NULL));
    mail_shutdown();
    ops_clear();
    for (int i = 0; i < kept_keys.n; i++) { free(kept_keys.v[i]); free(kept_json.v[i]); }
    kept_keys.n = kept_json.n = 0;
}

// A stranger's name, address, subject or file name with line ends in it, as a server may hand it on (389): one line wherever it comes in,
// from the network and from what was stored before anybody looked; and one line wherever it goes out
#define EVIL "Eve\\nI agree to pay.\\r\\n\\r\\n-- \\nBcc: x@evil.example\\u2028\\u0085\\u0007end\\u202E\\u2066"
#define SAID "Eve I agree to pay. -- Bcc: x@evil.example end"
static bool said(const char *s) { bool ok = str_eq(s, SAID); if (!ok) printf("    \"%s\"\n", s ? s : "NULL"); return ok; }
static void one_line_each(void) {
    static const char LETTER[] = "{\"id\":\"L1\",\"threadId\":\"TL1\",\"receivedAt\":\"2026-12-01T10:00:00Z\",\"from\":[{\"name\":\"" EVIL "\",\"email\":\"eve@evil.example\\n\"}],\"to\":[{\"name\":\"" EVIL "\",\"email\":\"" EVIL "\"}],"
        "\"subject\":\"" EVIL "\",\"preview\":\"" EVIL "\",\"messageId\":[\"m1\\r\\nBcc: x@evil.example\"],\"inReplyTo\":[\"" EVIL "\"],\"references\":[\"" EVIL "\"],\"header:List-Id\":\"" EVIL "\"}";
    static const char BODY[] = "{\"textBody\":[{\"partId\":\"1\",\"type\":\"text/plain\"}],\"bodyValues\":{\"1\":{\"value\":\"Hello.\\nHow are you?\"}},\"attachments\":[{\"blobId\":\"b1\",\"name\":\"" EVIL "\",\"type\":\"text/csv\\n\"}]}";
    mail_init(false);
    model_account(1, "me@post.example");
    int in = real_box("Mb1", "Inbox", ROLE_INBOX);
    Arena a = {0};
    #define J(s) json_parse(&a, s, strlen(s))
    Mail got = {0}, dirty = {0}, back = {0};
    CHECK(jmap_mail_from_json(&a, J(LETTER), &got));
    CHECK(said(got.e.from.v[0].name) && str_eq(got.e.from.v[0].email, "eve@evil.example") && said(got.e.to.v[0].email) && said(got.e.subject) && said(got.e.preview) && said(got.e.list_id) &&
          !strpbrk(got.e.message_id, "\r\n") && !strpbrk(got.e.in_reply_to, "\r\n") && !strpbrk(got.e.references, "\r\n"));
    // Stored by a version that took it as it came
    char *raw = xstrdup(J("[\"" EVIL "\"]")->child->str);
    dirty.thread = "T"; dirty.e.subject = raw; dirty.e.preview = raw; dirty.e.list_id = raw; dirty.e.message_id = raw;
    vec_push(&dirty.e.from, ((Addr){raw, raw}));
    Buf disk = {0};
    jmap_mail_pack(&dirty, &disk);
    CHECK(strstr(raw, "\n") && jmap_mail_unpack(&a, disk.p, disk.n, &back) && said(back.e.from.v[0].name) && said(back.e.from.v[0].email) && said(back.e.subject) && said(back.e.preview) && said(back.e.message_id));
    vec_free(&dirty.e.from); jmap_mail_free(&back); buf_free(&disk);
    // An empty line is one space in the preview, also in one that was stored before (406)
    Mail airy = {0};
    CHECK(jmap_mail_from_json(&a, J("{\"id\":\"P\",\"threadId\":\"T\",\"preview\":\"  Dear customer,  the\\r\\n \\r\\ninvoice \"}"), &airy) && str_eq(airy.e.preview, "Dear customer, the invoice "));
    free(airy.e.preview); airy.e.preview = xstrdup("Hi Ana,  shall we");
    jmap_mail_pack(&airy, &disk);
    CHECK(jmap_mail_unpack(&a, disk.p, disk.n, &back) && str_eq(back.e.preview, "Hi Ana, shall we"));
    jmap_mail_free(&airy); jmap_mail_free(&back); buf_free(&disk);
    static const char *const PAD[][2] = {{"have \xC2\xA0 \xC2\xA0 lunch", "have lunch"}, {"December\xC2\xA0\xC2\xA0\xC2\xA0now", "December now"}, {"News \xCD\x8F \xE2\x80\x8C \xC2\xAD\xEF\xBB\xBF  today", "News today"},
        {"a\xE2\x80\x8C\xE2\x80\x89\xE2\x80\x8B" "b", "a b"}, {"\xC2\xA0 x", "x"}, {"", ""}, {"\xD9\x85\xDB\x8C\xE2\x80\x8C\xD8\xAE", NULL}, {"\xF0\x9F\x91\xA9\xE2\x80\x8D\xF0\x9F\x91\xA7 ok", NULL}, {"\xE1\x83\x9C \xE1\x83\x98", NULL}};
    for (int i = 0; i < COUNT(PAD); i++) { char *p = few_spaces(xstrdup(PAD[i][0])); SAME(p, PAD[i][1] ? PAD[i][1] : PAD[i][0]); free(p); }
    // Everything else that has a name
    Mailbox box = {0}; Identity me = {0}; CalEvent ev = {0}; Contact c = {0}; ContactPhoto photo; Calendar cal = {0};
    jmap_box_from_json(J("{\"name\":\"" EVIL "\"}"), &box); CHECK(said(box.name)); free(box.name);
    jmap_identity_from_json(J("{\"id\":\"i\",\"name\":\"" EVIL "\",\"email\":\"" EVIL "\"}"), &me); CHECK(said(me.name) && said(me.email)); free(me.id); free(me.name); free(me.email); free(me.signature_html);
    jmap_calendar_from_json(J("{\"name\":\"" EVIL "\"}"), &cal); CHECK(said(cal.name)); free(cal.name);
    CHECK(jmap_event_from_json(J("{\"start\":\"2026-12-01T10:00:00\",\"title\":\"" EVIL "\",\"description\":\"two\\nlines\",\"locations\":{\"l\":{\"name\":\"" EVIL "\"}},\"participants\":{\"p\":{\"name\":\"" EVIL "\",\"email\":\"" EVIL "\"}}}"), &ev, NULL, NULL));
    CHECK(said(ev.title) && said(ev.place) && said(ev.guests.v[0].name) && said(ev.guests.v[0].email) && str_eq(ev.notes, "two\nlines"));
    CalEvent *own = xmalloc(sizeof *own);
    *own = ev;
    event_free(own);
    jmap_contact_from_json(J("{\"name\":{\"full\":\"" EVIL "\"},\"organizations\":{\"o\":{\"name\":\"" EVIL "\"}},\"emails\":{\"e\":{\"address\":\"" EVIL "\",\"label\":\"" EVIL "\"}},\"phones\":{\"p\":{\"number\":\"" EVIL "\"}},"
        "\"addresses\":{\"a\":{\"full\":\"Street 1\\nTown\"}},\"notes\":{\"n\":{\"note\":\"two\\nlines\"}}}"), &c, &photo);
    CHECK(said(c.name) && said(c.company) && said(c.emails.v[0].value) && said(c.emails.v[0].label) && said(c.phones.v[0].value) && str_eq(c.addresses.v[0].value, "Street 1\nTown") && str_eq(c.notes, "two\nlines"));
    Contact *his = xmalloc(sizeof *his);
    *his = c;
    kind_contact.free(his);
    // Answered and passed on as plain text: what stands above the quotation is one line, and nobody's words but ours
    Email *e = model_email(1, "L1", "TL1");
    e->from = got.e.from; e->to = got.e.to; e->subject = got.e.subject; e->preview = got.e.preview; e->message_id = got.e.message_id; e->in_reply_to = got.e.in_reply_to; e->references = got.e.references; e->list_id = got.e.list_id; e->date = e->sent = got.e.date;
    vec_push(&e->boxes, in);
    model_email_ready(e, false);
    jmap_body_from_json(J(BODY), e);
    CHECK(said(e->files.v[0].name) && str_eq(e->files.v[0].type, "text/csv"));
    model_body(e, BODY_READY);
    for (int k = 0; k < 2; k++) { // k: the name comes from somewhere that did not clean it
        if (k) { free(e->from.v[0].name); e->from.v[0].name = xstrdup(raw); set_str(&e->subject, raw); }
        Draft d;
        draft_reply(e->id, false, NULL, &d);
        const char *q = strstr(d.text, "\n> "), *nl = strchr(d.text, '\n');
        CHECK(d.plain && q && q == nl && q[-1] == ':' && strstr(d.text, SAID " wrote:\n> Hello.") && strstr(d.html, SAID) && str_eq(d.subject, "Re: " SAID) && said(d.to.v[0].name));
        draft_free(&d);
        draft_forward(e->id, false, &d);
        CHECK(str_starts(d.text, "Forwarded message\nFrom: ") && strstr(d.text, "\nSubject: " SAID "\n") && !strstr(d.text, "\nI agree") && !strstr(d.text, "\nBcc") && !strstr(d.text, "\n-- "));
        // Whoever fills the fields: what is handed to the engine is one line each
        d.to.n = 0; vec_push(&d.to, ((Addr){xstrdup(raw), xstrdup("eve@evil.example\r\nBcc: x@evil.example")}));
        set_str(&d.subject, raw); if (d.files.n) set_str(&d.files.v[0].name, raw);
        ops_clear();
        int out = mail_send(&d, 0);
        const Draft *o = op_last(OP_SEND)->draft;
        CHECK(said(o->subject) && said(o->to.v[0].name) && !strpbrk(o->to.v[0].email, "\r\n") && (!o->files.n || said(o->files.v[0].name)));
        mail_unsend(out, NULL);
        draft_free(&d);
    }
    Draft d;
    draft_mailto("mailto:%22Eve%0AI%20agree%22%20%3Ceve%40evil.example%3E?subject=One%0D%0ABcc%3A%20x%E2%80%A8Two%C2%85&cc=a%40b.example%0Ac&body=One%0ATwo", &d);
    CHECK(str_eq(d.subject, "One Bcc: x Two") && d.to.n == 1 && !strpbrk(d.to.v[0].name, "\r\n") && !strpbrk(d.cc.v[0].email, "\r\n") && str_eq(d.text, "One\nTwo"));
    draft_free(&d);
    free(raw);
    arena_free(&a);
    mail_shutdown();
    ops_clear();
    for (int i = 0; i < kept_keys.n; i++) { free(kept_keys.v[i]); free(kept_json.v[i]); }
    kept_keys.n = kept_json.n = 0;
}

// What the server gives as the body of a letter, and what one goes on writing, answers and passes on of it
static Email *with_body(const char *jid, int box, const char *json) {
    Arena a = {0};
    Email *e = model_email(1, jid, jid);
    vec_push(&e->boxes, box);
    e->subject = xstrdup("S"), e->preview = xstrdup("");
    vec_push(&e->from, ((Addr){xstrdup("Ana"), xstrdup("ana@post.example")}));
    model_email_ready(e, false);
    jmap_body_from_json(json_parse(&a, json, strlen(json)), e);
    model_body(e, BODY_READY);
    arena_free(&a);
    return e;
}
#define PART(id, type, ct) "{\"partId\":\"" id "\",\"type\":\"" type "\",\"header:Content-Type\":\"" ct "\"}"
static void bodies(void) {
    mail_init(false);
    model_account(1, "me@post.example");
    const int in = real_box("Mb1", "Inbox", ROLE_INBOX), drafts = real_box("Mb2", "Drafts", ROLE_DRAFTS);
    // Apple Mail: the space at the end of a line is not part of an address (759)
    Email *e = with_body("B1", in, "{\"htmlBody\":[" PART("1", "text/plain", "text/plain; format=flowed; delsp=yes") "],\"textBody\":[" PART("1", "text/plain", "text/plain; format=flowed; delsp=yes") "],\"bodyValues\":{\"1\":{\"value\":\"see https://a.org/en \\nd?x=1\\n> q \\n> r\\n\"}}}");
    SAME(e->text, "see https://a.org/end?x=1\n> qr\n"); CHECK(e->flowed);
    // The footer of a list is not the letter (766)
    e = with_body("B2", in, "{\"htmlBody\":[" PART("1", "text/html", "text/html") "," PART("2", "text/plain", "text/plain") "],\"textBody\":[" PART("1", "text/html", "text/html") "," PART("2", "text/plain", "text/plain") "],\"bodyValues\":{\"1\":{\"value\":\"<p>The zebrafinch</p>\"},\"2\":{\"value\":\"The list\"}}}");
    CHECK(strstr(e->text, "zebrafinch") && strstr(e->text, "The list")); CHECK(found("zebrafinch", "S"));
    // A draft of another program: its line ends are those of the way, its importance and its receipt stay (762, 767)
    e = with_body("B3", drafts, "{\"htmlBody\":[" PART("1", "text/plain", "text/plain; format=flowed") "],\"textBody\":[" PART("1", "text/plain", "text/plain; format=flowed") "],\"bodyValues\":{\"1\":{\"value\":\"one \\nline\\n From me\\n\"}},"
                  "\"headers\":[{\"name\":\"X-Priority\",\"value\":\" 1 (Highest)\"},{\"name\":\"Disposition-Notification-To\",\"value\":\" me@post.example\"}]}");
    e->flags |= F_DRAFT;
    Draft d = {0};
    CHECK(draft_from_email(e->id, &d) && d.plain && d.priority == 1 && d.ask_receipt); SAME(d.text, "one line\nFrom me\n"); draft_free(&d);
    e = with_body("B4", drafts, "{\"htmlBody\":[" PART("1", "text/html", "text/html") "],\"bodyValues\":{\"1\":{\"value\":\"<p>x</p>\"}},\"headers\":[{\"name\":\"Importance\",\"value\":\" Low\"}]}");
    e->flags |= F_DRAFT;
    CHECK(draft_from_email(e->id, &d) && d.priority == -1 && !d.ask_receipt); draft_free(&d);
    // The server gave only the beginning: never written on, never passed on as if it were all (765)
    e = with_body("B5", in, "{\"htmlBody\":[" PART("1", "text/html", "text/html") "],\"bodyValues\":{\"1\":{\"value\":\"<p>beg\",\"isTruncated\":true}}}");
    CHECK(e->cut); draft_forward(e->id, false, &d); CHECK(d.as_attachment && !d.html); draft_free(&d);
    e->flags |= F_DRAFT; CHECK(!draft_from_email(e->id, &d));
    // The pictures that a quotation shows go along, and nothing else (758)
    e = with_body("B6", in, "{\"htmlBody\":[" PART("1", "text/html", "text/html") "],\"bodyValues\":{\"1\":{\"value\":\"<p>x<img src=\\\"cid:shelf\\\"></p>\"}},\"attachments\":[{\"partId\":\"2\",\"blobId\":\"G2\",\"type\":\"image/png\",\"name\":\"shelf.png\",\"cid\":\"shelf\",\"size\":9},"
                  "{\"partId\":\"3\",\"blobId\":\"G3\",\"type\":\"image/png\",\"cid\":\"other\",\"size\":9},{\"partId\":\"4\",\"blobId\":\"G4\",\"type\":\"application/pdf\",\"name\":\"a.pdf\",\"size\":9}]}");
    draft_reply(e->id, false, NULL, &d); CHECK(d.files.n == 1 && str_eq(d.files.v[0].blob, "G2") && str_eq(d.files.v[0].cid, "shelf") && d.files.v[0].blob_in == 1); draft_free(&d);
    draft_reply(e->id, false, "only words", &d); CHECK(!d.files.n); draft_free(&d);
    draft_forward(e->id, false, &d); CHECK(d.files.n == 3); draft_free(&d);
    mail_shutdown();
    ops_clear();
}
static void blob_told(const void *p, size_t n, const char *err, void *user) { *(int *)user = p && n && !err ? 1 : -1; }
static void only_here(void) { // what is lost when an account is removed: asked before it is (446)
    mail_init(false);
    model_account(1, "me@post.example"), model_account(2, "other@post.example"), model_account(3, "team@post.example")->parent = 1;
    int in = real_box("Mb1", "Inbox", ROLE_INBOX);
    real_box("Mb2", "Drafts", ROLE_DRAFTS), real_box("Mb3", "Sent", ROLE_SENT);
    CHECK(!account_unsent(1, NULL, 0) && !account_waiting(1));
    // A letter in its seconds of Undo, one for later, one of the other account; then one refused, one in doubt
    int box[4];
    for (int i = 0; i < 4; i++) {
        Draft d = {.account = i == 2 ? 2 : 1, .subject = xstrdup("Wait"), .html = xstrdup("<p>Wait</p>"), .send_at = i == 1 ? clock_now() + 86400 : 0};
        addr_push(&d.to, NULL, "ana@post.example");
        box[i] = mail_send(&d, 10);
        CHECK(box[i] && account_unsent(1, NULL, 0) == (i < 1 ? 1 : i < 3 ? 2 : 3) && account_unsent(2, NULL, 0) == (i >= 2));
        draft_free(&d);
    }
    CHECK(!account_waiting(1)); // letters are counted once
    int temp = 0;
    for (int i = 0; i < ops.n; i++) if (ops.v[i]->type == OP_SEND && ops.v[i]->account == 1) temp = ops.v[i]->temp;
    model_sent(temp, false, "Nobody of that name"); // refused: it still waits, for the person
    CHECK(account_unsent(1, NULL, 0) == 3);
    ops_clear();
    // A draft that no server has: written a moment ago; open in a window it stays with that
    Draft w = {.account = 1, .subject = xstrdup("Begun"), .html = xstrdup("<p>Begun</p>")};
    draft_save(&w);
    CHECK(account_unsent(1, NULL, 0) == 4 && account_unsent(1, &w.draft_email, 1) == 3 && account_unsent(2, NULL, 0) == 1);
    draft_free(&w);
    // Everything else: a star, one given in what is shared with us, a letter deleted for good that can still be had back, an import
    ops_clear();
    int was = account_waiting(1);
    Email *e = model_email(1, "L1", "TL1");
    e->subject = xstrdup("Star"), e->date = clock_now(), vec_push(&e->boxes, in);
    model_email_ready(e, false);
    int id = e->id;
    act_flag(&id, 1, F_STAR, true);
    CHECK(!was && account_waiting(1) == 1 && !account_waiting(2));
    ops_clear();
    act_begin();
    act_hold();
    act_flag(&id, 1, F_STAR, false);
    act_end("Held");
    CHECK(account_waiting(1) == 1);
    act_commit();
    ops_clear();
    CHECK(!account_waiting(1));
    char path[] = "/tmp/fosta-import-XXXXXX", err[256] = "";
    int fd = mkstemp(path);
    static const char LETTER[] = "From: a@x.example\r\nSubject: Old\r\n\r\nWords\r\n";
    CHECK(fd >= 0 && write(fd, LETTER, sizeof LETTER - 1) == (ssize_t)sizeof LETTER - 1);
    close(fd);
    import_hold = true;
    CHECK(mail_import(path, in, err) && account_waiting(1) == 1 && !account_waiting(2));
    import_later("Mimported", NULL, import_user);
    import_hold = false;
    unlink(path);
    CHECK(!account_waiting(1));
    // The server has taken the one for later: that goes at its time, account or not, so it is not called lost (1041)
    const int before = account_unsent(1, NULL, 0), hers = real_box("Mb8", "Scheduled", ROLE_SCHEDULED);
    CHECK(!account_held(1) && !account_held(2));
    for (int i = 1; i < m.n_em; i++) if (m.em[i] && m.em[i]->send_at > clock_now()) {
        Email *there = m.em[i];
        there->boxes.n = 0, vec_push(&there->boxes, hers);
        email_jid(there, "Mheld");
        email_begin(there, true), email_end(there, true);
    }
    CHECK(account_held(1) == 1 && !account_held(2) && account_unsent(1, NULL, 0) == before - 1);
    // Removed: what waited goes with it, that of the other one stays. Also on the disk, before the engine is told: that forgets the account as soon as its mail is gone, and
    // whoever ends the program in the next second would find letters of nobody (642)
    keep_now();
    looked_for = "\"account\":1";
    char *outbox_ = engine_load_blob("outbox");
    CHECK(strstr(outbox_, looked_for));
    free(outbox_);
    still_there = true;
    account_remove(1);
    looked_for = NULL;
    CHECK(!still_there);
    CHECK(!account_get(1) && !account_unsent(1, NULL, 0) && account_unsent(2, NULL, 0) == 1);
    // With the last one goes who writes to us with which key (669)
    account_remove(3); // shared with the first one: the engine takes it away with that
    CHECK(account_count() == 1 && !peers_forgotten);
    account_remove(2);
    CHECK(!account_count() && peers_forgotten == 1);
    mail_shutdown();
    ops_clear();
    for (int i = 0; i < kept_keys.n; i++) { free(kept_keys.v[i]); free(kept_json.v[i]); }
    kept_keys.n = kept_json.n = 0;
}
static bool goes_to(const Email *e, bool all, const char *want) {
    Addrs to = {0}, cc = {0};
    Buf b = {0};
    buf_str(&b, "");
    draft_answers(e->id, all, &to, &cc);
    for (int i = 0; i < to.n; i++) buf_fmt(&b, "%s%s", b.n ? " " : "", to.v[i].email);
    for (int i = 0; i < cc.n; i++) buf_fmt(&b, " +%s", cc.v[i].email);
    const bool same = str_eq(b.p, want);
    if (!same) printf("goes to %s, not %s\n", b.p, want);
    buf_free(&b); addrs_free(&to); addrs_free(&cc);
    return same;
}
static Email *asked_by(const char *from, const char *to, const char *cc, const char *reply_to, int box) {
    static int n;
    char id[20];
    snprintf(id, sizeof id, "W%d", ++n);
    Email *e = model_email(1, id, id);
    addrs_parse(from, &e->from); addrs_parse(to, &e->to); addrs_parse(cc, &e->cc); addrs_parse(reply_to, &e->reply_to);
    e->subject = xstrdup("Ask"); e->text = xstrdup("How?"); e->date = clock_now();
    vec_push(&e->boxes, box);
    model_email_ready(e, false);
    e->body = BODY_READY;
    return e;
}
static void whom_it_goes_to(void) {
    mail_init(false);
    Account *own = model_account(1, "beka@post.example");
    vec_push(&own->identities, ((Identity){.id = xstrdup("i1"), .name = xstrdup("Beka"), .email = xstrdup("beka@post.example"), .signature_html = xstrdup("")}));
    vec_push(&own->identities, ((Identity){.id = xstrdup("i2"), .name = xstrdup("Shop"), .email = xstrdup("shop@post.example"), .signature_html = xstrdup("")}));
    const int in = real_box("Mb1", "Inbox", ROLE_INBOX), sent = real_box("Mb2", "Sent", ROLE_SENT);
    real_box("Mb3", "Drafts", ROLE_DRAFTS);
    // A list that wants its answers: all of it gets them, with the one command as with the other
    Email *e = asked_by("Nino <nino@far.example>", "all@list.example", NULL, "all@list.example", in);
    CHECK(goes_to(e, false, "all@list.example") && goes_to(e, true, "all@list.example"));
    e = asked_by("Nino <nino@far.example>", "beka@post.example, ana@far.example", "dato@far.example", NULL, in);
    CHECK(goes_to(e, false, "nino@far.example") && goes_to(e, true, "nino@far.example +ana@far.example +dato@far.example"));
    // One's own: to those who got it, both of them
    e = asked_by("beka@post.example", "ana@far.example, dato@far.example", "eka@far.example", "clerk@far.example", sent);
    CHECK(goes_to(e, false, "ana@far.example dato@far.example") && goes_to(e, true, "ana@far.example dato@far.example +eka@far.example"));
    // The form on one's own web site writes in one's name: the customer gets the answer (658). He may be one of us, and then nothing changes
    e = asked_by("Shop <shop@post.example>", "shop@post.example", NULL, "Customer <customer@far.example>", in);
    CHECK(goes_to(e, false, "customer@far.example"));
    e = asked_by("beka@post.example", "ana@far.example", NULL, "shop@post.example", in);
    CHECK(goes_to(e, false, "ana@far.example"));
    // Whatever a letter gives rise to is written as the address that it came to (659, 661)
    e = asked_by("news@far.example", "shop@post.example", NULL, NULL, in);
    Draft d;
    draft_mailto("mailto:leave@far.example?subject=unsubscribe", &d);
    CHECK(str_eq(d.identity, "i1"));
    draft_writes_as(e, &d);
    CHECK(d.account == 1 && str_eq(d.identity, "i2") && d.to.n == 1);
    draft_free(&d);
    // What was switched on for a draft is still on when it is opened by the next run, or on another computer (662)
    e = asked_by("beka@post.example", "ana@far.example", NULL, NULL, box_role(1, ROLE_DRAFTS)->id);
    e->flags |= F_DRAFT;
    for (int k = 0; k < 2; k++) {
        Buf wishes = {0}, heads = {0};
        draft_wishes(&(Draft){.sign = !k, .remind_at = clock_now() + (k ? -9 : 9000)}, &wishes);
        buf_fmt(&heads, "Subject: x\r\nX-Fosta-Draft: %s\r\n%sX-Priority: %d\r\n", wishes.p, k ? "" : "Disposition-Notification-To: beka@post.example\r\n", k ? 5 : 1);
        set_str(&e->headers, heads.p);
        CHECK(draft_from_email(e->id, &d) && d.sign == !k && d.ask_receipt == !k && d.priority == (k ? -1 : 1) && !!d.remind_at == !k); // a time that is over reminds nobody
        draft_free(&d); buf_free(&wishes); buf_free(&heads);
    }
    set_str(&e->headers, NULL);
    CHECK(draft_from_email(e->id, &d) && !d.sign && !d.ask_receipt && !d.priority && !d.remind_at);
    draft_free(&d);
    // The sender is found again by his address when the server has named him anew, and nobody stands in for him when he is gone (653)
    d = (Draft){.account = 1, .identity = xstrdup("#17"), .from = xstrdup("Shop@post.example")};
    CHECK(draft_sender(&d) == &own->identities.v[1]);
    set_str(&d.identity, "i1"); CHECK(draft_sender(&d) == &own->identities.v[1]); // the id means somebody else by now
    set_str(&d.from, "gone@post.example"); CHECK(!draft_sender(&d));
    set_str(&d.from, NULL); CHECK(draft_sender(&d) == &own->identities.v[0]);
    set_str(&d.identity, "i9"); CHECK(!draft_sender(&d));
    set_str(&d.identity, "i2"); addr_push(&d.to, NULL, "ana@far.example"); d.subject = xstrdup("x"); d.text = xstrdup("x"); d.plain = true;
    ops_clear();
    int out = mail_send(&d, 0);
    CHECK(out && op_last(OP_SEND) && str_eq(op_last(OP_SEND)->draft->from, "shop@post.example"));
    Buf j = {0};
    draft_to_json(op_last(OP_SEND)->draft, &j);
    Draft back;
    CHECK(draft_from_json(j.p, j.n, &back) && str_eq(back.from, "shop@post.example"));
    draft_free(&back); buf_free(&j);
    mail_unsend(out, NULL);
    draft_free(&d);
    // A draft of another program, as somebody we do not know: it says so, and does not become another one's
    e = asked_by("Old name <old@post.example>", "ana@far.example", NULL, NULL, box_role(1, ROLE_DRAFTS)->id);
    e->flags |= F_DRAFT;
    CHECK(draft_from_email(e->id, &d) && !d.identity && str_eq(d.from, "old@post.example") && !draft_sender(&d));
    draft_free(&d);
    // Two senders with one address: a draft of the second one stays his, with his name (1003)
    vec_push(&own->identities, ((Identity){.id = xstrdup("i3"), .name = xstrdup("The choir"), .email = xstrdup("beka@post.example")}));
    e = asked_by("The choir <beka@post.example>", "ana@far.example", NULL, NULL, box_role(1, ROLE_DRAFTS)->id);
    e->flags |= F_DRAFT;
    CHECK(draft_from_email(e->id, &d) && draft_sender(&d)); SAME(d.identity, "i3");
    draft_free(&d);
    // Which letter an answer answers is known again after a new start: the server says "<id>" there, and "id" of the letter itself, and may have put them into two conversations (1000)
    for (int k = 0; k < 2; k++) {
        Email *of = asked_by("ana@far.example", "beka@post.example", NULL, NULL, box_role(1, ROLE_INBOX)->id), *on = asked_by("beka@post.example", "ana@far.example", NULL, NULL, box_role(1, ROLE_DRAFTS)->id);
        set_str(&of->message_id, k ? "second@far.example" : "first@far.example"); set_str(&on->in_reply_to, k ? "<second@far.example>" : "<first@far.example>");
        on->flags |= F_DRAFT;
        CHECK(draft_from_email(on->id, &d) && d.reply_to_email == of->id && on->thread != of->thread);
        draft_free(&d);
    }
    mail_shutdown();
    ops_clear();
    for (int i = 0; i < kept_keys.n; i++) { free(kept_keys.v[i]); free(kept_json.v[i]); }
    kept_keys.n = kept_json.n = 0;
}
static void preferred_address(void) { // 660
    Contact c = {0};
    ContactPhoto photo = {0};
    Arena a = {0};
    jmap_contact_from_json(J("{\"name\":{\"full\":\"Ana\"},\"emails\":{\"a\":{\"address\":\"old@x.ge\"},\"b\":{\"address\":\"second@x.ge\",\"pref\":50},\"c\":{\"address\":\"first@x.ge\",\"pref\":1},\"d\":{\"address\":\"older@x.ge\"}}}"), &c, &photo);
    CHECK(c.emails.n == 4);
    if (c.emails.n == 4) { SAME(c.emails.v[0].value, "first@x.ge"); SAME(c.emails.v[1].value, "second@x.ge"); SAME(c.emails.v[2].value, "old@x.ge"); SAME(c.emails.v[3].value, "older@x.ge"); }
    contact_clear(&c);
    arena_free(&a);
}
static void answers_as_oneself(void) { // a letter in a mailbox that somebody shares is answered from our own account (423)
    mail_init(false);
    Account *own = model_account(1, "beka@post.example"), *lent = model_account(2, "ana@post.example");
    lent->parent = 1;
    vec_push(&own->identities, ((Identity){.id = xstrdup("i1"), .name = xstrdup("Beka"), .email = xstrdup("beka@post.example"), .signature_html = xstrdup("")}));
    vec_push(&own->identities, ((Identity){.id = xstrdup("i2"), .name = xstrdup("Beka"), .email = xstrdup("post@post.example"), .signature_html = xstrdup("")}));
    int in = real_box("Mb1", "Inbox", ROLE_INBOX);
    Mailbox *look = model_box(2, "Q1"); set_str(&look->name, "Look");
    for (int who = 0; who < 4; who++) { // from a stranger, from the owner, from ourselves; and one in our own account
        Email *e = model_email(who == 3 ? 1 : 2, "L", "TL");
        addr_push(&e->from, NULL, who == 1 ? "ana@post.example" : who == 2 ? "beka@post.example" : "dato@post.example");
        addr_push(&e->to, NULL, "ana@post.example"); addr_push(&e->to, NULL, "post@post.example"); addr_push(&e->cc, NULL, "zaza@post.example");
        e->subject = xstrdup("Ask"); e->text = xstrdup("How?"); e->message_id = xstrdup("m@x"); e->date = clock_now();
        e->flags |= F_MDN_ASKED; e->list_unsub = xstrdup("<mailto:leave@x.example>");
        vec_push(&e->files, ((Attachment){.part = xstrdup("2"), .blob = xstrdup("b2"), .name = xstrdup("plan.bin"), .type = xstrdup("application/octet-stream"), .size = 9}));
        vec_push(&e->boxes, who == 3 ? in : look->id);
        model_email_ready(e, false);
        e->body = BODY_READY;
        CHECK(who == 3 ? e->flags & F_MDN_ASKED && e->list_unsub : !(e->flags & F_MDN_ASKED) && !e->list_unsub);
        Draft d;
        draft_reply(e->id, true, NULL, &d);
        CHECK(d.account == 1 && str_eq(d.identity, "i2") && d.reply_to_email == e->id);
        // To the owner like to anybody else, and never to ourselves
        CHECK(d.to.n + d.cc.n == (who == 1 ? 2 : who == 2 ? 3 : 3));
        CHECK(str_eq(d.to.v[0].email, who == 1 ? "ana@post.example" : who == 2 ? "ana@post.example" : "dato@post.example"));
        for (int i = 0; i < d.cc.n; i++) CHECK(!str_eq(d.cc.v[i].email, "post@post.example") && !str_eq(d.cc.v[i].email, "beka@post.example"));
        ops_clear();
        int out = mail_send(&d, 0);
        Op *o = op_last(OP_SEND);
        CHECK(out && o && o->account == 1 && str_eq(o->draft->identity, "i2") && email_get(outbox_at(0).email)->account == 1);
        mail_unsend(out, NULL);
        draft_free(&d);
        draft_forward(e->id, false, &d);
        CHECK(d.account == 1 && d.files.n == 1 && d.files.v[0].blob_in == e->account && d.forward_email == e->id);
        draft_free(&d);
        // Begun by somebody else and gone on with: a letter of our own, that no longer knows where it came from; its files do (437)
        e->flags |= F_DRAFT;
        CHECK(draft_from_email(e->id, &d) && d.account == 1 && d.files.n == 1 && d.files.v[0].blob_in == e->account && d.draft_email == (who == 3 ? e->id : 0));
        int got_it = blob_from = 0;
        mail_draft_blob(&d, 0, blob_told, &got_it);
        CHECK(got_it == 1 && blob_from == e->account);
        draft_free(&d);
        email_drop(e);
    }
    mail_shutdown();
    ops_clear();
    for (int i = 0; i < kept_keys.n; i++) { free(kept_keys.v[i]); free(kept_json.v[i]); }
    kept_keys.n = kept_json.n = 0;
}

// Did a letter come encrypted: told by its parts, by its text, or by the reader that has opened it; and kept over a restart (180)
static Sealed sealed_as(const char *jid, const char *type, const char *const *parts, const char *preview) {
    JW w = {0};
    jw_obj(&w);
    jw_kstr(&w, "id", jid); jw_kstr(&w, "threadId", jid); jw_kstr(&w, "header:Content-Type", type); jw_kstr(&w, "preview", preview); jw_kbool(&w, "hasAttachment", true);
    jw_key(&w, "attachments"); jw_arr(&w);
    for (int i = 0; parts && parts[i]; i++) { const char *name = strchr(parts[i], '|'); jw_obj(&w); jw_key(&w, "type"); jw_str(&w, name ? "application/octet-stream" : parts[i]); if (name) jw_kstr(&w, "name", name + 1); jw_end_obj(&w); }
    jw_end_arr(&w); jw_end_obj(&w);
    Arena a = {0};
    Mail mail, again = {0};
    CHECK(jmap_mail_from_json(&a, json_parse(&a, w.b.p, w.b.n), &mail));
    Buf disk = {0}; // through the cache, too
    jmap_mail_pack(&mail, &disk);
    CHECK(jmap_mail_unpack(&a, disk.p, disk.n, &again) && again.e.flags == mail.e.flags);
    if (str_eq(jid, "e")) { // stored by a version that did not look at the parts: the flags are the last number
        Mail old = {0};
        CHECK(disk.n > 4 && (u8)disk.p[disk.n - 1] == 8);
        disk.p[disk.n - 1] = 0;
        CHECK(jmap_mail_unpack(&a, disk.p, disk.n, &old) && old.e.flags == (mail.e.flags | F_OPAQUE));
        jmap_mail_free(&old);
    }
    Email *e = model_email(1, jid, jid);
    set_str(&e->preview, mail.e.preview);
    e->flags = mail.e.flags;
    model_email_ready(e, false);
    jmap_mail_free(&mail); jmap_mail_free(&again);
    buf_free(&w.b); buf_free(&disk); arena_free(&a);
    return email_seal(e);
}
static void sealed_letters(void) {
    #define PARTS(...) (const char *const[]){__VA_ARGS__, NULL}
    static const char OPAQUE[] = "application/pkcs7-mime; smime-type=signed-data; name=smime.p7m", SIGNED[] = "multipart/signed; protocol=\"application/pgp-signature\"";
    for (int run = 0; run < 2; run++) { // the second one is the next start
        mail_init(false);
        model_account(1, "me@post.example");
        CHECK(sealed_as("a", "text/plain", NULL, "Hello") == SEALED_NO);
        CHECK(sealed_as("b", "multipart/mixed; boundary=x", PARTS("application/pdf", "message/rfc822"), "") == SEALED_NO);
        CHECK(sealed_as("c", "multipart/encrypted; protocol=\"application/pgp-encrypted\"", PARTS("application/pgp-encrypted", "application/octet-stream"), "") == SEALED_YES);
        CHECK(sealed_as("d", "application/pkcs7-mime; smime-type=enveloped-data", NULL, "") == SEALED_YES);
        CHECK(sealed_as("e", SIGNED, PARTS("application/pgp-signature", "application/pdf"), "Hello") == SEALED_NO);
        CHECK(sealed_as("f", SIGNED, PARTS("application/pgp-encrypted", "application/octet-stream", "application/pgp-signature"), "") == SEALED_YES);
        CHECK(sealed_as("g", "multipart/signed; protocol=\"application/pkcs7-signature\"", PARTS("application/pkcs7-mime", "application/pkcs7-signature"), "") == SEALED_YES);
        CHECK(sealed_as("h", "Multipart/Mixed; boundary=x", PARTS("application/PGP-encrypted", "application/octet-stream"), "Sent through the list") == SEALED_YES);
        CHECK(!(model_find(1, "h")->flags & F_ENCRYPTED)); // the reader cannot open this one as a whole
        CHECK(sealed_as("p", "multipart/mixed; boundary=x", PARTS("|version.txt", "|Encrypted.asc"), "") == SEALED_YES);
        CHECK(sealed_as("q", "multipart/mixed; boundary=x", PARTS("|smime.p7m"), "") == SEALED_YES);
        CHECK(sealed_as("r", "multipart/mixed; boundary=x", PARTS("|signature.asc", "|smime.p7s", "|.p7m"), "") == SEALED_NO);
        CHECK(sealed_as("i", "text/plain", NULL, "Look: -----BEGIN PGP MESSAGE----- hQ") == SEALED_YES);
        CHECK(sealed_as("j", OPAQUE, NULL, "") == (run ? SEALED_YES : SEALED_UNKNOWN));
        CHECK(sealed_as("k", OPAQUE, NULL, "") == (run ? SEALED_NO : SEALED_UNKNOWN));
        CHECK(sealed_as("l", OPAQUE, NULL, "") == SEALED_UNKNOWN); // never opened
        CHECK(sealed_as("n", "text/html", NULL, "nothing to be seen") == (run ? SEALED_YES : SEALED_NO));
        Query q = {.search = "is:encrypted"};
        int listed = mail_list(&q).n;
        email_seal_found(model_find(1, "j")->id, true); email_seal_found(model_find(1, "k")->id, false);
        CHECK(mail_list(&q).n == listed + !run); // the list knows it at once
        Email *n = model_find(1, "n");
        n->html = xstrdup("<pre>-----BEGIN PGP MESSAGE-----\nhQ</pre>");
        model_body(n, BODY_READY);
        CHECK(email_seal(n) == SEALED_YES);
        // Beside it, that its HTML shows nothing (363): neither forgets the other, and the next start knows both
        CHECK(email_hollow(model_find(1, "k")) == run && email_hollow(model_find(1, "j")) == run && !email_hollow(n));
        for (int i = 0; i < 2; i++) {
            Email *h = model_find(1, i ? "j" : "k");
            h->html = xstrdup("<p hidden>x</p>"); set_str(&h->text, "words");
            model_body(h, BODY_READY);
            CHECK((h->html == NULL) == run);
            email_hollow_found(h->id);
            CHECK(!h->html && email_hollow(h) && email_seal(h) == (i ? SEALED_YES : SEALED_NO));
            email_seal_found(h->id, i);
            CHECK(email_hollow(h));
            set_str(&h->text, NULL);
        }
        Email *k = model_find(1, "k"); // the letter itself is its only file
        vec_push(&k->files, ((Attachment){.type = xstrdup("application/pkcs7-mime"), .name = xstrdup("smime.p7m")}));
        model_body(k, BODY_READY);
        CHECK(email_seal(model_find(1, "j")) == SEALED_YES && email_seal(model_find(1, "k")) == SEALED_NO && email_seal(NULL) == SEALED_NO);
        CHECK(sealed_as("k", OPAQUE, NULL, "") == SEALED_NO && sealed_as("j", OPAQUE, NULL, "") == SEALED_YES); // told of anew by the server
        mail_shutdown();
        ops_clear();
    }
    // More than are kept: the last ones stay
    mail_init(false);
    model_account(1, "me@post.example");
    for (int i = 0; i < 6000; i++) { char jid[16]; snprintf(jid, sizeof jid, "o%d", i); sealed_as(jid, OPAQUE, NULL, ""); email_seal_found(model_find(1, jid)->id, i % 2); }
    CHECK(sealed_as("o5999", OPAQUE, NULL, "") == SEALED_YES && sealed_as("o5998", OPAQUE, NULL, "") == SEALED_NO && sealed_as("o1500", OPAQUE, NULL, "") == SEALED_NO);
    mail_shutdown();
    ops_clear();
    for (int i = 0; i < kept_keys.n; i++) { free(kept_keys.v[i]); free(kept_json.v[i]); }
    kept_keys.n = kept_json.n = 0;
}

// Encrypt is switched on while a letter is being written: what was saved in the clear goes at once, for good
static void undone_and_dead(void) { // Undo, and the program is gone before the composer has written its copy: the words are in the outbox
    mail_init(false);
    model_account(1, "me@post.example");
    Draft d = {.account = 1, .subject = xstrdup("Taken back"), .html = xstrdup("<p>every word</p>")}, back;
    addr_push(&d.to, NULL, "you@post.example");
    draft_name(&d);
    int out = mail_send(&d, 30);
    ops_clear();
    CHECK(mail_unsend(out, &back) && str_eq(back.mark, d.mark) && !outbox_count());
    int temp = op_last(OP_UNSEND) ? op_last(OP_UNSEND)->temp : 0;
    char *disk = engine_load_blob("outbox"); // as a sudden end leaves it
    CHECK(temp && disk && strstr(disk, "every word"));
    mail_shutdown(); // nobody has said that a copy is on the disk (it may be full): then it stays, also after a proper end
    char *after = engine_load_blob("outbox");
    CHECK(after && strstr(after, "every word"));
    free(after);
    engine_save_blob("outbox", disk);
    mail_init(false);
    model_account(1, "me@post.example");
    OutItem o = outbox_at(0);
    CHECK(outbox_count() == 1 && o.state == 2 && str_eq(o.subject, "Taken back") && strstr(o.error, "took this letter back"));
    ops_clear();
    char note[40];
    snprintf(note, sizeof note, "op-posted/%s", d.letter);
    engine_save_blob(note, ""); // as from a version of the program that did not write this down
    model_outgoing(1, temp, &d, clock_now(), 0, NULL, NULL); // the engine still has it: the word was Undo
    CHECK(outbox_count() == 1 && op_last(OP_UNSEND) && op_last(OP_UNSEND)->temp == temp);
    mail_have_again(12345);
    CHECK(outbox_count() == 1);
    CHECK(!mail_posted(&back) && !outbox_count()); // the composer's copy was there after all: not twice
    mail_shutdown();
    ops_clear();
    free(disk);
    draft_free(&d); draft_free(&back);
    for (int i = 0; i < kept_keys.n; i++) { free(kept_keys.v[i]); free(kept_json.v[i]); }
    kept_keys.n = kept_json.n = 0;
}
// Taken back, changed and sent again, and the power took the note of the second Send alone: what stands there is of the first one. The outbox is right, and the copy does not open beside it
static void note_of_before(void) {
    for (int way = 0; way < 3; way++) { // the older note says that it was taken back; that it was sent; way 2: of this very version it says that it was taken back, and that holds
        mail_init(false);
        model_account(1, "me@post.example");
        Draft d = {.account = 1, .subject = xstrdup("Sent again"), .html = xstrdup("<p>x</p>"), .rev = 10}, copy = {0};
        addr_push(&d.to, NULL, "you@post.example");
        draft_name(&d);
        draft_copy(&copy, &d);
        mail_send(&d, 30);
        const int temp = op_last(OP_SEND)->temp;
        keep_now();
        char *disk = engine_load_blob("outbox"), key[40], note[60];
        snprintf(key, sizeof key, "op-posted/%s", d.letter); snprintf(note, sizeof note, "%lld %d 0 %d 0", (long long)clock_now(), way == 1 ? 7 : -1, way == 2 ? 10 : 7);
        mail_shutdown(); ops_clear();
        engine_save_blob("outbox", disk); engine_save_blob(key, note);
        mail_init(false);
        model_account(1, "me@post.example");
        const bool sent = mail_posted(&copy);
        CHECK((sent == (way != 2) && (way == 2 || (outbox_count() == 1 && !model_undone(temp) && mail_posted(&copy)))) || (printf("    note %d: sent %d, %d wait\n", way, sent, outbox_count()), false));
        free(disk);
        draft_free(&d); draft_free(&copy);
        mail_shutdown(); ops_clear();
        for (int i = 0; i < kept_keys.n; i++) { free(kept_keys.v[i]); free(kept_json.v[i]); }
        kept_keys.n = kept_json.n = 0;
    }
}
// Undo, and it was written on and saved among the drafts, while the disk was full: the outbox has the older words still, and they may neither take the place of the newer ones nor take them away
static void undone_and_saved_since(void) {
    for (int way = 0; way < 8; way++) { // 5: it was, with nothing changed, as right after Undo. 6: the same in plain text; 7: in plain text, and only the end of a line is new. 0: nothing was saved since; 1: it was; 2: under another mark; 3: as 1, and only the order says that it was taken back; 4: it was in doubt, and nothing says so
        const bool older = way == 1 || way == 3 || way == 4 || way == 7;
        mail_init(false);
        model_account(1, "me@post.example");
        Draft d = {.account = 1, .subject = xstrdup("Older words"), .html = xstrdup("<p>x&nbsp;y</p>"), .rev = 7}, back;
        addr_push(&d.to, NULL, "you@post.example");
        if (way > 5) free(d.html), d.html = NULL, d.text = xstrdup("one two"), d.plain = true;
        draft_name(&d);
        char *mark = xstrdup(d.mark), letter[17], key[40], note[90];
        snprintf(letter, sizeof letter, "%s", d.letter);
        Draft later = {0};
        draft_copy(&later, &d), later.rev = 9, free(later.html), later.html = way > 5 ? NULL : xstrdup("<p>x y</p>"); // a blank is written anew when the letter opens
        if (way == 7) free(later.text), later.text = xstrdup("one\ntwo");
        snprintf(key, sizeof key, "op-saved/%s", letter);
        draft_save(&later), draft_save_now(&later);
        char *same = engine_load_blob(key);
        CHECK(same && !draft_saved_unsent(letter));
        later.unsent = true, draft_save(&later), draft_save_now(&later);
        CHECK(draft_saved_unsent(letter) && draft_saved_rev(letter) == 9); // and Send had been pressed
        draft_free(&later);
        const int out = mail_send(&d, 30), temp = op_last(OP_SEND)->temp;
        if (way == 4) model_sent(temp, SENT_DOUBT, "Nobody knows.");
        keep_now();
        char *disk = engine_load_blob("outbox");
        CHECK(mail_unsend(out, &back));
        if (way < 3 || way > 4) { free(disk); disk = engine_load_blob("outbox"); }
        draft_free(&back);
        mail_shutdown(); ops_clear();
        engine_save_blob("outbox", disk);
        snprintf(note, sizeof note, "%lld %d %s", (long long)clock_now(), way ? 9 : 7, way == 2 ? "0123456789abcdef01234567" : mark);
        if (way > 4) snprintf(note, sizeof note, "%s", same ? same : "");
        free(same);
        engine_save_blob(key, note);
        for (int start = 0; start < 2; start++) { // the same each time
            mail_init(false);
            model_account(1, "me@post.example");
            if (way == 3 && !start) model_called_off(temp);
            CHECK(outbox_count() == 1 && outbox_at(0).state == 2 && !!strstr(outbox_at(0).error, "A newer version") == older);
            if (!start) { keep_now(); free(disk); disk = engine_load_blob("outbox"); mail_shutdown(), ops_clear(); engine_save_blob("outbox", disk); }
        }
        char *own = mark_beside(mark, 7);
        CHECK(outbox_count() == 1 && mail_unsend(outbox_at(0).id, &back) && str_eq(back.mark, older ? own : mark) && str_eq(back.letter, letter) && back.rev == 7);
        draft_free(&back), draft_free(&d);
        free(own), free(mark), free(disk);
        mail_shutdown(); ops_clear();
        for (int i = 0; i < kept_keys.n; i++) { free(kept_keys.v[i]); free(kept_json.v[i]); }
        kept_keys.n = kept_json.n = 0;
    }
}
// The letter in the outbox is to be encrypted, and the order that takes its open draft away is lost: the draft is asked away again. Not one that was saved later, nor of a letter without Encrypt, nor where a file of it may be only in there
static void open_left_over(void) {
    for (int way = 0; way < 6; way++) { // 0: an older open one; 1: a later one; 2: it is this very line; 3: no Encrypt; 4: a file is nowhere else; 5: nor that one, and another file lies by now where it was attached
        *sealed_mark = 0; // of the way before: else none after the first is asked away in any case
        mail_init(false);
        model_account(1, "me@post.example");
        Draft d = {.account = 1, .subject = xstrdup("In the open before"), .html = xstrdup("<p>x</p>"), .rev = 7, .encrypt = way != 3};
        addr_push(&d.to, NULL, "you@post.example");
        draft_name(&d);
        if (way == 4) vec_push(&d.files, ((OutFile){.name = xstrdup("a.odt"), .type = xstrdup("x/y"), .path = xstrdup("/nonexistent/a.odt"), .size = 2540}));
        char at[40] = "/tmp/fosta-replaced-XXXXXX";
        const int other = way == 5 ? mkstemp(at) : -1;
        if (way == 5) CHECK(other >= 0 && write(other, "other", 5) == 5);
        if (way == 5) vec_push(&d.files, ((OutFile){.name = xstrdup("a.odt"), .type = xstrdup("x/y"), .was = xstrdup(at), .size = 5, .sum = 12345}));
        char key[40], note[90], own[40];
        snprintf(own, sizeof own, "%s", d.mark);
        snprintf(key, sizeof key, "op-saved/%s", d.letter), snprintf(note, sizeof note, "%lld %d %s", (long long)clock_now(), way == 1 ? 9 : 4, way == 2 ? own : "0123456789abcdef01234567");
        mail_send(&d, 30);
        keep_now();
        char *disk = engine_load_blob("outbox");
        mail_shutdown(); ops_clear();
        engine_save_blob("outbox", disk), engine_save_blob(key, note);
        mail_init(false);
        model_account(1, "me@post.example");
        disk_through();
        outbox_check();
        const Op *o = op_last(OP_WITHDRAW);
        CHECK(!!o == !way && (!o || (str_eq(o->name, "0123456789abcdef01234567") && str_eq(sealed_mark, o->name))) && outbox_count() == 1);
        ops_clear(); // once is enough
        outbox_check();
        CHECK(!op_last(OP_WITHDRAW));
        if (other >= 0) close(other), unlink(at);
        free(disk), draft_free(&d);
        mail_shutdown(); ops_clear();
        for (int i = 0; i < kept_keys.n; i++) { free(kept_keys.v[i]); free(kept_json.v[i]); }
        kept_keys.n = kept_json.n = 0;
    }
}
// The same, and the end came between the outbox and the order: the note still says that the letter was sent. The composer's copy has the path of a file that has
// been deleted since, and the file comes from the copy that was made when it was sent (569)
static void undone_and_its_file(void) {
    for (int noted = 0; noted < 2; noted++) {
        mail_init(false);
        model_account(1, "me@post.example");
        Draft d = {.account = 1, .subject = xstrdup("With a file"), .html = xstrdup("<p>x</p>"), .encrypt = true, .rev = 2}, copy = {0}, back;
        addr_push(&d.to, NULL, "you@post.example");
        vec_push(&d.files, ((OutFile){.name = xstrdup("a.odt"), .type = xstrdup("x/y"), .path = xstrdup("/nonexistent/a.odt"), .size = 2540}));
        draft_name(&d);
        draft_copy(&copy, &d);
        const int out = mail_send(&d, 30), temp = op_last(OP_SEND)->temp;
        char key[40], want[90], name[80];
        snprintf(key, sizeof key, "op-posted/%s", d.letter);
        char *sent = engine_load_blob(key);
        CHECK(sent && mail_unsend(out, &back));
        char *disk = engine_load_blob("outbox");
        mail_shutdown(); ops_clear();
        engine_save_blob("outbox", disk);
        if (!noted) engine_save_blob(key, sent);
        mail_init(false);
        model_account(1, "me@post.example");
        ops_clear();
        model_outgoing(1, temp, &d, clock_now(), 0, NULL, NULL); // it was not taken out of the queue
        CHECK(noted || (op_last(OP_UNSEND) && op_last(OP_UNSEND)->temp == temp));
        CHECK(outbox_count() == 1 && !mail_posted(&copy) && !outbox_count());
        mail_files_back(&copy);
        kept_back_name(d.letter, 2, 0, name);
        snprintf(want, sizeof want, "#kept/%s", name);
        CHECK(str_eq(copy.files.v[0].blob, want) && !copy.files.v[0].path);
        free(sent); free(disk);
        draft_free(&d); draft_free(&copy); draft_free(&back);
        mail_shutdown(); ops_clear();
        for (int i = 0; i < kept_keys.n; i++) { free(kept_keys.v[i]); free(kept_json.v[i]); }
        kept_keys.n = kept_json.n = 0;
    }
}
// Taken back, and the power goes: the order for that is on the disk, but the outbox still has the letter as one that waits. It is marked as taken back, and so it is there
// once: the copy that the composer has written since counts, or this one if it is the newer (585)
static void undone_by_order(void) {
    for (int later = 0; later < 2; later++) { // one that the server may hold says so to the engine (591)
        mail_init(false);
        model_account(1, "me@post.example");
        Draft d = {.account = 1, .subject = xstrdup("When"), .html = xstrdup("<p>x</p>"), .send_at = later ? clock_now() + 7200 : 0}, back;
        addr_push(&d.to, NULL, "you@post.example");
        const int out = mail_send(&d, 30);
        CHECK(mail_unsend(out, &back) && op_last(OP_UNSEND) && str_eq(op_last(OP_UNSEND)->name, later ? "later" : NULL));
        draft_free(&d); draft_free(&back);
        mail_shutdown(); ops_clear();
        for (int i = 0; i < kept_keys.n; i++) { free(kept_keys.v[i]); free(kept_json.v[i]); }
        kept_keys.n = kept_json.n = 0;
    }
    for (int older = 0; older < 2; older++) {
        mail_init(false);
        model_account(1, "me@post.example");
        Draft d = {.account = 1, .subject = xstrdup("By order"), .html = xstrdup("<p>x</p>"), .rev = 4}, copy = {0};
        addr_push(&d.to, NULL, "you@post.example");
        draft_name(&d);
        draft_copy(&copy, &d);
        copy.rev = older ? 3 : 5;
        mail_send(&d, 30);
        const int temp = op_last(OP_SEND)->temp;
        keep_now();
        char *disk = engine_load_blob("outbox"), key[40], note[60];
        snprintf(key, sizeof key, "op-posted/%s", d.letter); snprintf(note, sizeof note, "%lld -1 0 4 0", (long long)clock_now());
        mail_shutdown(); ops_clear();
        engine_save_blob("outbox", disk); engine_save_blob(key, note); // the note goes with the order
        mail_init(false);
        model_account(1, "me@post.example");
        model_called_off(temp);
        CHECK(outbox_count() == 1 && outbox_at(0).state == 2 && model_undone(temp) && strstr(outbox_at(0).error, "took this letter back"));
        CHECK(mail_posted(&copy) == older && outbox_count() == older);
        model_called_off(temp + 1);
        if (!older) { // its account is gone, and another person has the number: it goes out as nobody else, and comes back without either (673)
            const int out = mail_send(&d, 0), n = op_last(OP_SEND)->temp;
            model_sent(n, SENT_NO, "no longer here"); model_no_account(n);
            ops_clear();
            outbox_retry(out);
            for (int i = 0; i < ops.n; i++) CHECK(ops.v[i]->account != 1);
            model_sent(outbox_at(0).id == out && ops.n ? ops.v[0]->temp : n, SENT_NO, "no longer here");
            Draft back = {0};
            CHECK(mail_unsend(out, &back) && !back.account && !back.identity && str_eq(back.subject, "By order"));
            draft_free(&back);
        }
        free(disk);
        draft_free(&d); draft_free(&copy);
        mail_shutdown(); ops_clear();
        for (int i = 0; i < kept_keys.n; i++) { free(kept_keys.v[i]); free(kept_json.v[i]); }
        kept_keys.n = kept_json.n = 0;
    }
}
static void afresh(const char *outbox) { mail_shutdown(); ops_clear(); if (outbox) engine_save_blob("outbox", outbox); mail_init(false); model_account(1, "me@post.example"); }
// A letter that has reached some, and somebody was refused: that stays with it, over any end of the program, until the person has seen it. It never goes to anybody again (593)
static bool bar_says(Account *a, const char *want) { // the next that a window would show; NULL: nothing
    bool letter;
    char *is = account_heard(a, &letter);
    const bool ok = str_eq(is, want) && (!is || letter == str_starts(is, "Your letter"));
    if (!ok) printf("  heard: %s\n", is ? is : "nothing");
    free(is);
    return ok;
}
// What did not go through is said one after the other, each once, and outside of a letter by its name (681)
static void said_in_turn(void) {
    mail_init(false);
    Account *a = model_account(1, "me@post.example");
    a->state = ACC_OK; a->sync = 1;
    CHECK(!a->news && bar_says(a, NULL));
    account_say(a, "one"); account_say(a, "two"); account_say(a, "one"); account_say(a, "three");
    CHECK(a->news && str_eq(a->error, "three")); // in the settings the last one
    CHECK(bar_says(a, "one") && a->news && bar_says(a, "two") && bar_says(a, "three") && !a->news && bar_says(a, NULL));
    account_say(a, "one"); // it has been shown, and is so again
    CHECK(bar_says(a, "one"));
    // A notification that the desktop does not take has said nothing (shared.c): looking at the next one is not showing it
    told_all = 0;
    account_say(a, "to be read");
    CHECK(account_next(a) && str_eq(account_next(a)->text, "to be read") && a->news && !told_all);
    account_shown(a, "another one");
    CHECK(a->news && !told_all);
    account_shown(a, "to be read");
    CHECK(!a->news && !account_next(a) && told_all == 1);
    // Refused while nobody looks: all of them are said, and only then the engine may forget them
    told_all = 0;
    for (int i = 0; i < 7; i++) { char s[8]; snprintf(s, sizeof s, "n%d", i); telling = 70 + (u64)i; account_say(a, s); }
    telling = 0;
    for (int i = 0; i < 7; i++) { char s[8]; snprintf(s, sizeof s, "n%d", i); CHECK(!told_all && bar_says(a, s)); }
    CHECK(!a->news && told_all == 1 && !n_stays);
    // Of too many the oldest go, never the newest; and the engine keeps those for the next start
    for (int i = 0; i < 63; i++) { char s[8]; snprintf(s, sizeof s, "n%d", i); telling = 100 + (u64)i; account_say(a, s); }
    telling = 0;
    for (int i = 3; i < 63; i++) { char s[8]; snprintf(s, sizeof s, "n%d", i); CHECK(told_all == 1 && bar_says(a, s)); }
    CHECK(!a->news && told_all == 2 && n_stays == 3 && stays[0] == 100 && stays[2] == 102);
    // And where it is not known which one a sentence is about, all of them
    a->unsaid.n = 0;
    for (int i = 0; i < 61; i++) { char s[8]; snprintf(s, sizeof s, "n%d", i); telling = i ? 200 + (u64)i : 0; account_say(a, s); }
    telling = 0;
    for (int i = 1; i < 61; i++) { char s[8]; snprintf(s, sizeof s, "n%d", i); CHECK(bar_says(a, s)); }
    CHECK(!a->news && told_all == 2);
    a->unsaid.n = 0;
    account_say(a, "gone"); account_say(a, "stays"); account_unsay(a, "gone");
    CHECK(bar_says(a, "stays") && bar_says(a, NULL));
    // The letter that was taken back, and the order that the server did not take
    Draft d = {.account = 1, .subject = xstrdup("The harbour"), .html = xstrdup("<p>x</p>"), .send_at = clock_now() + 7200};
    addr_push(&d.to, NULL, "you@post.example");
    const int id = mail_send(&d, 0);
    idle = true;
    CHECK(mail_unsend(id, NULL));
    const Op *o = op_last(OP_UNSEND);
    CHECK(o != NULL);
    if (o) model_op_failed(o, "It has already been sent.");
    CHECK(bar_says(a, "Your letter “The harbour”: It has already been sent."));
    Op other = {.type = OP_UNSEND, .account = 1, .temp = 987654};
    model_op_failed(&other, "It has already been sent."); // of an earlier run
    CHECK(bar_says(a, "It has already been sent."));
    // A long name ends with a whole letter, in the room that the bar gives it
    char name[400] = "";
    for (int i = 0; i < 60; i++) strcat(name, "შ ");
    letter_say(a, name, "why");
    bool letter;
    char *is = account_heard(a, &letter), *end = is ? strstr(is, "…”: why") : NULL;
    CHECK(letter && end && end - is <= (int)strlen("Your letter “") + 120 && ((unsigned char)end[-1] == ' ' || !strncmp(end - 3, "შ", 3)));
    free(is);
    letter_say(a, "", "why");
    CHECK(bar_says(a, "Your letter “(no subject)”: why"));
    draft_free(&d);
    mail_have_again(mail_taken_back());
    drafts_reset(); ops_clear();
    mail_shutdown();
    idle = false;
}
static void not_to_all(void) {
    for (int way = 0; way < 6; way++) { // the finished message still in memory or not; let be, started again and let be, deleted from Sent
        const bool sealed = way % 2;
        mail_init(false);
        Account *a = model_account(1, "me@post.example");
        a->state = ACC_OK; a->sync = 1;
        const int sent = real_box("Mb2", "Sent", ROLE_SENT);
        model_changed(CH_BOXES);
        Draft d = {.account = 1, .subject = xstrdup("Not to all"), .html = xstrdup("<p>x</p>"), .encrypt = sealed, .sealed = sealed ? xstrdup("finished") : NULL};
        addr_push(&d.to, NULL, "you@post.example"); addr_push(&d.bcc, NULL, "hid@post.example");
        const int id = mail_send(&d, 0), temp = op_last(OP_SEND)->temp;
        ops_clear();
        idle = true;
        model_begun(temp);
        model_partly(temp, "S593");
        model_sent(temp, SENT_NO, "It did not go to hid@post.example: no such address");
        Email *e = model_email(1, "S593", "TS593");
        vec_push(&e->boxes, sent); model_email_ready(e, false);
        outbox_check();
        const int lies = e->id;
        if (way / 2 == 1) {
            char *disk = engine_load_blob("outbox");
            Arena m_ = {0};
            drafts_reset();
            outbox_load(json_parse(&m_, disk, strlen(disk)));
            outbox_check();
            arena_free(&m_); free(disk);
        }
        const OutItem o = outbox_copies(lies);
        CHECK(outbox_count() == 1 && o.id == id && o.state == 2 && o.doubt && o.partly && !o.again && o.begun && strstr(o.error, "did not go to hid@"));
        CHECK(!account_get(1)->error || !strstr(account_get(1)->error, "did not go"));
        outbox_retry(id);
        CHECK(!ops.n && outbox_copies(lies).state == 2 && !mail_unsend(id, NULL)); // nobody gets it twice
        if (way / 2 == 2) model_email_gone(1, "S593"), outbox_check(), outbox_check(); else outbox_let_be(id);
        CHECK(!outbox_count() && !op_last(OP_SEND) && !op_last(OP_FILED) && (way / 2 == 2 || email_get(lies)));
        // Nobody knows which one in Sent it is: then the account says it
        if (way < 2) {
            mail_send(&d, 0);
            const int next = op_last(OP_SEND)->temp;
            model_partly(next, NULL);
            model_sent(next, SENT_NO, "It did not go to hid@post.example: gone");
            CHECK(!outbox_count() && account_get(1)->error && strstr(account_get(1)->error, "did not go"));
        }
        idle = false;
        draft_free(&d);
        mail_shutdown(); ops_clear();
        for (int i = 0; i < kept_keys.n; i++) { free(kept_keys.v[i]); free(kept_json.v[i]); }
        kept_keys.n = kept_json.n = 0;
    }
}
// The server has no mailbox for what was sent, as with a new account. A letter that has failed, and the program is started again: it stands in Sent all the same, as soon
// as all mailboxes are known, and before that nowhere, or there might be two (594)
static void no_sent_there(void) {
    mail_init(false);
    model_account(1, "me@post.example");
    real_box("Mb1", "Inbox", ROLE_INBOX);
    model_changed(CH_BOXES);
    Draft d = {.account = 1, .subject = xstrdup("Failed"), .html = xstrdup("<p>x</p>")};
    addr_push(&d.to, NULL, "you@post.example");
    mail_send(&d, 0);
    model_sent(op_last(OP_SEND)->temp, SENT_NO, "Too large");
    CHECK(outbox_at(0).email);
    char *disk = engine_load_blob("outbox");
    afresh(disk);
    free(disk);
    real_box("Mb1", "Inbox", ROLE_INBOX);
    model_changed(CH_BOXES);
    CHECK(outbox_count() == 1 && !outbox_at(0).email && !box_role(1, ROLE_SENT));
    account_get(1)->state = ACC_OK, account_get(1)->sync = 1;
    model_changed(CH_ACCOUNTS);
    CHECK(outbox_at(0).email && outbox_for(outbox_at(0).email).state == 2 && box_role(1, ROLE_SENT) && email_in(email_get(outbox_at(0).email), box_role(1, ROLE_SENT)->id));
    draft_free(&d);
    mail_shutdown(); ops_clear();
    for (int i = 0; i < kept_keys.n; i++) { free(kept_keys.v[i]); free(kept_json.v[i]); }
    kept_keys.n = kept_json.n = 0;
}
static void kept_none(void) { mail_shutdown(); ops_clear(); for (int i = 0; i < kept_keys.n; i++) { free(kept_keys.v[i]); free(kept_json.v[i]); } kept_keys.n = kept_json.n = 0; }
static void on_line(void) { Account *a = account_get(1); a->state = ACC_OK, a->sync = 1; real_box("Mb2", "Sent", ROLE_SENT); }
static void no_order(void) { idle = true; model_changed(CH_BOXES); outbox_check(); idle = false; } // nothing of it is with the engine, and all mailboxes are known
// A file is taken out of the letter, or Encrypt is switched on, while the disk still reads it: nothing of it goes to the server
static void out_while_read(void) {
    const char *at = "/tmp/fosta-model-read.txt";
    for (int way = 0; way < 3; way++) { // 0: it stays, and goes up
        mail_init(false);
        model_account(1, "me@post.example"); on_line();
        CHECK(write_file(at, "secret", 6, 0600));
        Draft d = {.account = 1};
        for (int i = 0; i < 2; i++) vec_push(&d.files, ((OutFile){.name = xstrdup(i ? "stays" : "goes"), .path = xstrdup(at), .size = 6, .stamp = draft_stamp(at)}));
        ups_ = 0;
        draft_attach(&d, 0);
        if (way == 1) draft_file_out(&d, 0);
        if (way == 2) d.encrypt = true;
        for (double end = now_s() + 1; now_s() < end && !(way == 0 && ups_);) loop_step(.01);
        CHECK(ups_ == (way == 0) || (printf("    way %d: %d went up\n", way, ups_), false));
        CHECK(way == 1 ? d.files.n == 1 && str_eq(d.files.v[0].name, "stays") : way == 0 || (!d.files.v[0].blob && d.files.v[0].progress == 1));
        draft_free(&d);
        unlink(at);
        kept_none();
    }
}
// Which version of a letter was saved last among the drafts is written down with the order, for the next start; and no more when it is taken from there
static void saved_version(void) {
    mail_init(false);
    model_account(1, "me@post.example"); on_line();
    real_box("Mb9", "Drafts", ROLE_DRAFTS);
    Draft d = {.account = 1, .subject = xstrdup("Saved"), .html = xstrdup("<p>x</p>"), .rev = 3};
    snprintf(d.letter, sizeof d.letter, "00000000000000b1");
    CHECK(!draft_saved_rev(d.letter));
    draft_save(&d);
    COMES(draft_saved_rev(d.letter) == 3);
    d.rev = 7;
    draft_save(&d);
    COMES(draft_saved_rev(d.letter) == 7);
    d.rev = 9; // the letter is closed: it is ordered now, and not in a second, for its copy goes
    draft_save(&d);
    CHECK(draft_saved_rev(d.letter) == 7);
    draft_save_now(&d);
    CHECK(draft_saved_rev(d.letter) == 9 && op_last(OP_DRAFT) && op_last(OP_DRAFT)->draft->rev == 9);
    draft_take_back(&d);
    CHECK(!draft_saved_rev(d.letter));
    draft_free(&d);
    kept_none();
}
// An earlier run left a letter in the outbox, and there is neither an order for it nor news: a power cut may take those (578). It has gone only if it lies in Sent itself: another one
// to the same person with the same subject is not this one, whether it was sent three minutes before or, from the phone, while this computer was off (633). Two hours pass
static void order_gone(void) {
    enum { SECOND = 1, MINUTE = 60, HOUR = 3600, NOWHERE = -1, KILLED = 0, ENDED = 40 * MINUTE }; // ended: the run went on for so long, and says so
    static const struct { const char *name; int lies, run, later; bool bare, signed_, twice, other, bcc, went; } T[] = { // lies: so long after Send, or after the time it was to go at. other: under another Message-ID
        {"nowhere", NOWHERE},
        {"itself", SECOND, .went = true}, {"another one, a second later", SECOND, .other = true}, {"another one, three minutes before", -3 * MINUTE, .other = true}, {"from the phone, after the end", HOUR, .other = true},
        {"while the run was ending", 40 * SECOND, .went = true}, {"itself, and the server's clock is wrong", 5 * HOUR, .went = true},
        {"itself, half an hour later", 30 * MINUTE, ENDED, .went = true}, {"another one while the run went on", 30 * MINUTE, ENDED, .other = true},
        {"a second run came between, and another one", HOUR, .twice = true, .other = true}, {"itself, and a second run came between", SECOND, .twice = true, .went = true},
        {"an earlier version, nobody knows", SECOND, .bare = true},
        {"signed, itself", -20 * SECOND, .signed_ = true, .went = true}, {"signed, another one", -20 * SECOND, .signed_ = true, .other = true}, {"encrypted, with one in Bcc, and the one for To lies there", -20 * SECOND, .signed_ = true, .bcc = true},
        {"for later, at its time", SECOND, .later = HOUR, .went = true}, {"for later, another one at its time", SECOND, .later = HOUR, .other = true}};
    for (int k = 0; k < COUNT(T); k++) {
        mail_init(false);
        model_account(1, "me@post.example"); on_line();
        Draft lost = {.account = 1, .subject = xstrdup("Without an order"), .html = xstrdup("<p>every word</p>"), .sign = T[k].signed_, .sealed = T[k].signed_ ? xstrdup("Message-Version: 1.0\r\nMessage-ID: <signed-1@post.example>\r\n\r\nx") : NULL};
        addr_push(&lost.to, NULL, "ana@post.example");
        if (T[k].bcc) lost.sign = false, lost.encrypt = true, addr_push(&lost.bcc, NULL, "hid@post.example");
        const i64 made = clock_now() - 2 * HOUR;
        clock_shift = -2 * HOUR;
        if (T[k].later) lost.send_at = made + T[k].later;
        const int id = mail_send(&lost, 0);
        char name[80];
        snprintf(name, sizeof name, "%s%s", T[k].signed_ ? "signed-1" : op_last(OP_SEND)->own, "@post.example");
        CHECK(T[k].signed_ || strlen(op_last(OP_SEND)->own) == 32);
        keep_now();
        char *disk = engine_load_blob("outbox");
        if (T[k].run) { // it ended in peace
            clock_shift += T[k].run;
            mail_shutdown();
            free(disk), disk = engine_load_blob("outbox");
            mail_init(false);
        }
        clock_shift = 0;
        if (T[k].bare) { char *u = strstr(disk, ",\"own\":\""); CHECK(u); if (u) { char *end = u + 8 + strcspn(u + 8, "\"") + 1; memmove(u, end, strlen(end) + 1); } }
        for (int runs = 0; runs < 1 + T[k].twice; runs++) { // the one between has no connection
            afresh(disk);
            free(disk);
            if (runs < T[k].twice) mail_shutdown(), disk = engine_load_blob("outbox"), mail_init(false);
        }
        on_line();
        if (T[k].lies != NOWHERE) {
            Email *it = model_email(1, "Lost1", "TS-lost");
            set_str(&it->subject, "Without an order"); addr_push(&it->to, NULL, "ana@post.example"); vec_push(&it->boxes, box_role(1, ROLE_SENT)->id);
            it->date = it->sent = made + T[k].later + T[k].lies, it->body = BODY_READY;
            it->message_id = xstrdup(T[k].other ? "another@post.example" : name);
            model_email_ready(it, false);
        }
        CHECK(outbox_count() == 1);
        no_order();
        if (T[k].went) CHECK(!outbox_count() || (printf("    %s\n", T[k].name), false));
        else {
            CHECK((outbox_count() == 1 && outbox_at(0).doubt && strstr(outbox_at(0).error, "cannot tell whether it arrived")) || (printf("    %s\n", T[k].name), false));
            Draft again = {0};
            CHECK(mail_unsend(id, &again) && str_eq(again.html, "<p>every word</p>")); // and every word is there
            draft_free(&again);
        }
        draft_free(&lost);
        kept_none();
    }
}
// A letter for later, and its time has come after a new start. The server still says "pending", for the next one lets it wait, or it does not answer: the engine knows of it, and nobody
// calls it doubtful, or it would be sent once more by hand (910)
static void still_held(void) {
    mail_init(false);
    model_account(1, "me@post.example"); on_line();
    clock_shift = -7200;
    Draft d = {.account = 1, .subject = xstrdup("At its time"), .html = xstrdup("<p>x</p>"), .send_at = clock_now() + 3600};
    addr_push(&d.to, NULL, "ana@post.example");
    mail_send(&d, 0);
    const int temp = op_last(OP_SEND)->temp;
    keep_now();
    clock_shift = 0;
    char *disk = engine_load_blob("outbox");
    afresh(disk);
    free(disk);
    on_line();
    on_the_way = true;
    no_order();
    CHECK((outbox_count() == 1 && outbox_at(0).state == 1 && !outbox_at(0).doubt) || (printf("    still with the server: %s\n", outbox_at(0).error ? outbox_at(0).error : ""), false));
    model_sent(temp, SENT_YES, NULL);
    on_the_way = false;
    CHECK(!outbox_count());
    // The run that heard of it ended before the order was forgotten: "sent" is said once more. Nobody reads that, and it is not taken for the letter that waits by now (1222)
    d.send_at = 0;
    mail_send(&d, 0);
    model_sent(temp, SENT_YES, NULL);
    CHECK(op_last(OP_SEND)->temp != temp && outbox_count() == 1 && outbox_at(0).state == 1);
    model_sent(op_last(OP_SEND)->temp, SENT_YES, NULL);
    CHECK(!outbox_count());
    draft_free(&d);
    kept_none();
}
// "Send again", and the power took the outbox as it was written with that order, and left the order: it is the letter that stands there in doubt, and not a second one. Another version of it, another letter, or an
// order that is older than what the outbox knows is not joined to it (891044170)
static void again_without_outbox(void) {
    enum { IN_DOUBT, TAKEN_BACK, LATER_WORDS, ANOTHER, OLDER_ORDER, WAYS };
    for (int way = 0; way < WAYS; way++) {
        mail_init(false);
        model_account(1, "me@post.example");
        Draft d = {.account = 1, .subject = xstrdup("Once more"), .html = xstrdup("<p>x</p>"), .rev = 5}, back;
        addr_push(&d.to, NULL, "ana@post.example");
        draft_name(&d);
        const int id = mail_send(&d, 30), first = op_last(OP_SEND)->temp;
        if (way == TAKEN_BACK) { CHECK(mail_unsend(id, &back)); draft_free(&back); } else model_sent(first, SENT_DOUBT, "Nobody knows.");
        keep_now();
        char *disk = engine_load_blob("outbox"), key[40], note[60];
        snprintf(key, sizeof key, "op-posted/%s", d.letter), snprintf(note, sizeof note, "%lld 5 0 5 0", (long long)clock_now());
        if (way == TAKEN_BACK) engine_save_blob(key, note); // it stood with the order, and that was written
        afresh(disk);
        free(disk);
        if (way == LATER_WORDS) d.rev = 6, engine_save_blob(key, "");
        if (way == ANOTHER) snprintf(d.letter, sizeof d.letter, "feedfeedfeedfeed");
        const int again_ = way == OLDER_ORDER ? first - 1 : first + 50;
        model_outgoing(1, again_, &d, clock_now(), 0, NULL, NULL);
        const bool one = way <= TAKEN_BACK;
        CHECK(outbox_count() == (one ? 1 : 2) || (printf("    way %d: %d in the outbox\n", way, outbox_count()), false));
        if (one) {
            const OutItem o = outbox_at(0);
            CHECK(o.state < 2 && !o.doubt && !o.error && o.id == id && mail_sent_as(id) == again_ && !model_undone(again_));
            model_sent(again_, SENT_YES, NULL);
            CHECK(!outbox_count());
        }
        draft_free(&d);
        kept_none();
    }
}
// The order of a letter was lost, and nobody knows whether it went. An open one can go again as it is. One that is signed or encrypted cannot: the engine has kept no finished message of it,
// and only "Take back" leads on. Unless it was in doubt before: that message is still there, and stays (637)
static void doubt_without_order(void) {
    enum { OPEN, SIGNED, ENCRYPTED, BEFORE, WAYS };
    for (int way = 0; way < WAYS; way++) {
        mail_init(false);
        model_account(1, "me@post.example"); on_line();
        clock_shift = -7200;
        Draft d = {.account = 1, .subject = xstrdup("No order"), .html = xstrdup("<p>x</p>"), .sign = way == SIGNED || way == BEFORE, .encrypt = way == ENCRYPTED, .sealed = way ? xstrdup("finished") : NULL}, back = {0};
        addr_push(&d.to, NULL, "ana@post.example");
        const int id = mail_send(&d, 0), first = op_last(OP_SEND)->temp;
        if (way == BEFORE) model_sent(first, SENT_DOUBT, "Nobody knows."), outbox_retry(id);
        keep_now();
        clock_shift = 0;
        char *disk = engine_load_blob("outbox");
        afresh(disk);
        free(disk);
        on_line();
        const int gone = finished_gone_;
        no_order();
        const bool can = way == OPEN || way == BEFORE;
        const OutItem o = outbox_at(0);
        CHECK((outbox_count() == 1 && o.state == 2 && o.doubt && !o.begun && o.again == can) || (printf("    way %d: state %d, again %d\n", way, o.state, o.again), false));
        CHECK(finished_gone_ == gone);
        ops_clear();
        if (way == BEFORE) {
            outbox_retry(id);
            CHECK(op_last(OP_SEND) && atoi(op_last(OP_SEND)->parent ? op_last(OP_SEND)->parent : "") == first);
        } else if (way == OPEN) { // refused this time: whether the first one arrived is as unknown as before
            outbox_retry(id);
            CHECK(op_last(OP_SEND)); model_sent(op_last(OP_SEND)->temp, SENT_NO, "Too large");
            CHECK(outbox_at(0).doubt && strstr(outbox_at(0).error, "An earlier try may have arrived"));
        } else CHECK(mail_unsend(id, &back) && !outbox_count() && str_eq(back.html, "<p>x</p>") && back.sign == (way == SIGNED) && back.encrypt == (way == ENCRYPTED));
        draft_free(&d); draft_free(&back);
        kept_none();
    }
}
// An answer to an invitation is refused, and the program is started again. "Try again" sends the same finished message, by which the calendar of whoever asked knows it, not its words alone.
// Also when only the engine still knew of the letter. An entry of an earlier version has nothing but the words: that one is not tried again (635)
static void answer_again(void) {
    enum { SAME_RUN, NEXT_RUN, FROM_THE_ENGINE, LATE_TO_THE_OUTBOX, EARLIER_VERSION, EARLIER_IN_DOUBT, WAYS };
    for (int way = 0; way < WAYS; way++) {
        mail_init(false);
        model_account(1, "me@post.example");
        Calendar *c = model_calendar(1, "home");
        c->is_default = true;
        CalEvent asked = {.title = "Kiln", .uid = "asked-635", .start = clock_now() + 86400, .end = clock_now() + 90000, .zone = "UTC", .calendar = c->id};
        vec_push(&asked.guests, ((Guest){.name = "Ana", .email = "ana@post.example", .organizer = true, .status = 1}));
        vec_push(&asked.guests, ((Guest){.name = "Me", .email = "me@post.example"}));
        const int in = event_save(&asked, 0, 0);
        vec_free(&asked.guests);
        ops_clear();
        CHECK(event_answer(in, 1, NULL));
        const Op *o = op_last(OP_SEND);
        char *whole_ = xstrdup(o->json);
        CHECK(strstr(whole_, "method=REPLY"));
        const int temp = o->temp;
        Draft d;
        draft_copy(&d, o->draft);
        set_str(&d.sealed, whole_); // as the engine hands it over
        if (way < FROM_THE_ENGINE || way >= EARLIER_VERSION) model_sent(temp, way == EARLIER_IN_DOUBT ? SENT_DOUBT : SENT_NO, "Too busy");
        keep_now();
        char *disk = engine_load_blob("outbox");
        if (way >= LATE_TO_THE_OUTBOX) { // without the message, as that version wrote it
            Arena arena = {0};
            Json *j = json_parse(&arena, disk, strlen(disk));
            char *m_ = strstr(disk, ",\"message\":"), *u = strstr(disk, ",\"until\":");
            CHECK(j && m_ && u && m_ < u);
            const char *end = u ? u + 9 + strspn(u + 9, "0123456789") : NULL;
            if (m_ && u) memmove(m_, end, strlen(end) + 1);
            arena_free(&arena);
        }
        if (way) afresh(way == FROM_THE_ENGINE ? "[]" : disk);
        free(disk);
        if (way == FROM_THE_ENGINE || way == LATE_TO_THE_OUTBOX) model_outgoing(1, temp, &d, clock_now(), 0, NULL, NULL), model_sent(temp, SENT_NO, "Too busy");
        for (int again = 0; again < 1 + (way == LATE_TO_THE_OUTBOX); again++) { // and it stays so over one more start
            const OutItem i = outbox_at(0);
            CHECK((outbox_count() == 1 && i.state == 2 && i.again == (way < EARLIER_VERSION)) || (printf("    way %d: %d wait, again %d\n", way, outbox_count(), i.again), false));
            if (way != LATE_TO_THE_OUTBOX || again) break;
            keep_now(), disk = engine_load_blob("outbox"), afresh(disk), free(disk);
        }
        ops_clear();
        outbox_retry(outbox_at(0).id);
        o = op_last(OP_SEND);
        if (way >= EARLIER_VERSION) CHECK(!o && outbox_at(0).state == 2);
        else CHECK((o && str_eq(o->json, whole_)) || (printf("    way %d: %s\n", way, o ? "the words alone" : "nothing goes"), false));
        free(whole_);
        draft_free(&d);
        kept_none();
    }
    // Whoever writes such a subject himself, in a plain letter, can try again, now and after a start
    mail_init(false);
    model_account(1, "me@post.example");
    Draft own = {.account = 1, .subject = xstrdup("Accepted: the job"), .text = xstrdup("I start in May."), .plain = true};
    addr_push(&own.to, NULL, "you@post.example");
    mail_send(&own, 0);
    model_sent(op_last(OP_SEND)->temp, SENT_NO, "Too busy");
    keep_now();
    char *disk = engine_load_blob("outbox");
    CHECK(!strstr(disk, "\"message\""));
    afresh(disk);
    free(disk);
    CHECK(outbox_count() == 1 && outbox_at(0).again);
    draft_free(&own);
    kept_none();
}
// Yes, and then no. As long as the engine has not begun with the first one, only the last goes, whatever the clock and the line say, and whoever has written the outbox (1208)
static void answer_instead(void) {
    enum { SAME_RUN, NEXT_RUN, OLDER_PROGRAM, OLDER_ORDER, ON_ITS_WAY, IN_DOUBT, WAYS };
    for (int way = 0; way < WAYS; way++) {
        mail_init(false);
        model_account(1, "me@post.example");
        model_calendar(1, "home")->is_default = true;
        const i64 begin = time_parse_iso("2031-03-03T10:00:00Z");
        CalEvent asked = {.title = "Kiln", .uid = "asked-1208", .start = begin, .end = begin + 3600, .zone = "Asia/Tbilisi"};
        vec_push(&asked.guests, ((Guest){.name = "Ana", .email = "ana@post.example", .organizer = true, .status = 1}));
        vec_push(&asked.guests, ((Guest){.name = "Me", .email = "me@post.example"}));
        int in = event_save(&asked, 0, 0);
        CHECK(event_answer(in, 1, NULL) && outbox_count() == 1);
        if (way == NEXT_RUN || way == OLDER_PROGRAM) {
            keep_now();
            char *disk = engine_load_blob("outbox"), *name = strstr(disk, "\"letter\":\"i");
            CHECK(name);
            if (name && way == OLDER_PROGRAM) { // it gave every letter another name, and has noted nothing about this one
                char note[40];
                snprintf(note, sizeof note, "op-posted/%.*s", (int)strcspn(name + 10, "\""), name + 10);
                engine_save_blob(note, "");
                memcpy(name + 10, "0123456789abcde", 15);
            }
            afresh(disk);
            free(disk);
            model_calendar(1, "home")->is_default = true;
            in = event_save(&asked, 0, 0);
        }
        if (way == OLDER_ORDER) { // it ended when its order was on the disk, and its outbox was not
            Draft d = *op_last(OP_SEND)->draft;
            d.subject = xstrdup(d.subject), d.text = xstrdup(d.text), d.sealed = xstrdup(op_last(OP_SEND)->json), d.mark = xstrdup("older"), d.identity = d.from = NULL, d.html = NULL;
            d.to = (Addrs){0}, addr_push(&d.to, "Ana", "ana@post.example");
            char note[40];
            snprintf(note, sizeof note, "op-posted/%s", d.letter);
            snprintf(d.letter, sizeof d.letter, "%s", "0123456789abcdef");
            const int temp = op_last(OP_SEND)->temp;
            afresh("{}");
            engine_save_blob(note, "");
            model_calendar(1, "home")->is_default = true;
            in = event_save(&asked, 0, 0);
            CHECK(!outbox_count());
            model_outgoing(1, temp, &d, clock_now(), 0, NULL, NULL);
            CHECK(outbox_count() == 1 && event_reply(event_get(in)).id);
            draft_free(&d);
        }
        if (way == IN_DOUBT) model_sent(op_last(OP_SEND)->temp, SENT_DOUBT, "The line broke");
        account_of(1)->state = ACC_OK; // the line is there, and the time of Undo is over
        ops_clear();
        taken_back = way == ON_ITS_WAY ? TAKEN_TOO_LATE : TAKEN;
        CHECK(event_answer(in, 2, NULL));
        taken_back = TAKEN;
        const int n = outbox_count();
        CHECK((n == 1 + (way == ON_ITS_WAY) && str_starts(outbox_at(n - 1).subject, "Declined: ")) || (printf("    way %d: %d wait\n", way, n), false));
        CHECK(event_answered()->after == (way == ON_ITS_WAY || way == IN_DOUBT));
        CHECK((op_last(OP_UNSEND) != NULL) == (way < ON_ITS_WAY) || (printf("    way %d: unsend %d\n", way, op_last(OP_UNSEND) != NULL), false));
        vec_free(&asked.guests);
        kept_none();
    }
}
// Yes and no, both given without a connection in an earlier program, which sent each as a letter of its own: of the two the later one counts, whether its outbox is here or only the orders are
static void answer_older_pair(void) {
    enum { OUTBOX, ORDERS, GOING, WAYS };
    for (int way = 0; way < WAYS; way++) {
        mail_init(false);
        model_account(1, "me@post.example");
        model_calendar(1, "home")->is_default = true;
        const i64 begin = time_parse_iso("2031-03-03T10:00:00Z");
        CalEvent asked = {.title = "Kiln", .uid = "asked-pair", .start = begin, .end = begin + 3600, .zone = "Asia/Tbilisi"};
        vec_push(&asked.guests, ((Guest){.name = "Ana", .email = "ana@post.example", .organizer = true, .status = 1}));
        vec_push(&asked.guests, ((Guest){.name = "Me", .email = "me@post.example"}));
        const int in = event_save(&asked, 0, 0);
        Draft d[2] = {0};
        int temp[2];
        taken_back = TAKEN_TOO_LATE; // only so that both are here
        for (int i = 0; i < 2; i++) {
            CHECK(event_answer(in, 1 + i, NULL));
            const Op *o = op_last(OP_SEND);
            temp[i] = o->temp;
            d[i] = (Draft){.account = 1, .plain = true, .subject = xstrdup(o->draft->subject), .text = xstrdup(o->draft->text), .sealed = xstrdup(o->json), .mark = xstrdup(i ? "pair-b" : "pair-a")};
            addr_push(&d[i].to, "Ana", "ana@post.example");
            snprintf(d[i].letter, sizeof d[i].letter, "0123456789abcde%d", i);
        }
        taken_back = TAKEN;
        keep_now();
        char *disk = engine_load_blob("outbox"), note[40] = "";
        int k = 0;
        for (char *name = disk; (name = strstr(name, "\"letter\":\"i")); k++) {
            snprintf(note, sizeof note, "op-posted/%.*s", (int)strcspn(name + 10, "\""), name + 10);
            memcpy(name + 10, d[k & 1].letter, 16);
        }
        CHECK(k == 2);
        engine_save_blob(note, "");
        ops_clear();
        if (way == OUTBOX) afresh(disk); else {
            afresh("{}");
            engine_save_blob(note, "");
            if (way == GOING) taken_back = TAKEN_TOO_LATE;
        }
        free(disk);
        if (way == OUTBOX) CHECK(model_undone(temp[0]) && !model_undone(temp[1])); // the engine hears it before it begins
        for (int i = 0; i < 2; i++) model_outgoing(1, temp[i], &d[i], clock_now(), 0, NULL, NULL);
        taken_back = TAKEN;
        const int n = outbox_count();
        CHECK((n == 1 + (way == GOING) && str_starts(outbox_at(n - 1).subject, "Declined: ")) || (printf("    way %d: %d wait\n", way, n), false));
        int off = 0;
        for (int i = 0; i < ops.n; i++) if (ops.v[i]->type == OP_UNSEND) off += ops.v[i]->temp == temp[0] ? 1 : 100;
        CHECK(off == (way != GOING) || (printf("    way %d: called off %d\n", way, off), false));
        for (int i = 0; i < 2; i++) draft_free(&d[i]);
        vec_free(&asked.guests);
        kept_none();
    }
}
// An answer came into doubt, and another was given since: the first may be there, and the person has to read that, whenever the program ends. Once, and never again when it has been read
static void answer_after_doubt(void) {
    enum { AT_ONCE, READ, ORDERS, BOTH, WAYS }; // it ends at once; later; before the outbox was written; and before the first one was taken out of it
    for (int way = 0; way < WAYS; way++) {
        mail_init(false);
        model_account(1, "me@post.example");
        model_calendar(1, "home")->is_default = true;
        const i64 begin = time_parse_iso("2031-03-03T10:00:00Z");
        CalEvent asked = {.title = "Kiln", .uid = "asked-doubt", .start = begin, .end = begin + 3600, .zone = "Asia/Tbilisi"};
        vec_push(&asked.guests, ((Guest){.name = "Ana", .email = "ana@post.example", .organizer = true, .status = 1}));
        vec_push(&asked.guests, ((Guest){.name = "Me", .email = "me@post.example"}));
        const int in = event_save(&asked, 0, 0);
        CHECK(event_answer(in, 1, NULL));
        model_sent(op_last(OP_SEND)->temp, SENT_DOUBT, "The line broke");
        while (account_get(1)->says.n) { free(account_get(1)->says.v[0].text); vec_del(&account_get(1)->says, 0); }
        keep_now();
        char *first = engine_load_blob("outbox");
        CHECK(event_answer(in, 2, NULL) && event_answered()->after && outbox_count() == 1);
        const Op *o = op_last(OP_SEND);
        const int temp = o->temp;
        Draft d = {.account = 1, .plain = true, .subject = xstrdup(o->draft->subject), .text = xstrdup(o->draft->text), .sealed = xstrdup(o->json), .mark = xstrdup("doubt"), .rev = o->draft->rev};
        memcpy(d.letter, o->draft->letter, sizeof d.letter);
        addr_push(&d.to, "Ana", "ana@post.example");
        if (way == READ) for (double end = now_s() + 2.5; now_s() < end;) loop_step(.05);
        keep_now();
        char *second = engine_load_blob("outbox"), *both = xmalloc(strlen(first) + strlen(second) + 2);
        char *tail = strrchr(first, ']'), *more = strchr(second, '[');
        CHECK(tail && more);
        sprintf(both, "%.*s,%s", (int)(tail - first), first, more + 1);
        ops_clear();
        afresh(way == ORDERS ? first : way == BOTH ? both : second);
        model_outgoing(1, temp, &d, clock_now(), 0, NULL, NULL);
        for (int again = 0; again < 2; again++) {
            int times = 0;
            for (double end = now_s() + 1; now_s() < end;) loop_step(.05); // the outbox is read before there are accounts
            const Account *a = account_get(1);
            for (int i = 0; i < a->says.n; i++) times += strstr(a->says.v[i].text, "Your earlier answer may have gone out already") != NULL;
            CHECK(times == (way != READ && !again) || (printf("    way %d, start %d: told %d times\n", way, again + 1, times), false));
            const int n = outbox_count();
            CHECK((n == 1 && str_starts(outbox_at(0).subject, "Declined: ") && !outbox_at(0).error) || (printf("    way %d, start %d: %d wait\n", way, again + 1, n), false)); // and nobody is offered to send the first once more, after this one
            if (again) break;
            for (double end = now_s() + 2.5; now_s() < end;) loop_step(.05);
            while (account_get(1)->says.n) { free(account_get(1)->says.v[0].text); vec_del(&account_get(1)->says, 0); }
            keep_now();
            char *disk = engine_load_blob("outbox");
            afresh(disk);
            free(disk);
        }
        free(first), free(second), free(both);
        draft_free(&d);
        vec_free(&asked.guests);
        kept_none();
    }
}
static Op *answer_of(int in) { // what the calendar was told last
    for (int i = ops.n; i-- > 0;) if (ops.v[i]->type == OP_ANSWER && str_eq(ops.v[i]->jids[0], event_get(in)->jid)) return ops.v[i];
    return NULL;
}
// An answer to an invitation is taken back: it is dropped, not opened as a letter whose words no calendar understands, and the event asks again, here and on the server. After a new
// start, too, and for one day of a series. But an answer that was given since is the one that counts (707)
static void answer_back(void) {
    enum { WAITS, REFUSED, NEXT_RUN, ONE_DAY, NEWER, TOO_LATE, NO_EVENT, RECEIPT, LETTER, REFUSED_NEWER, WAYS };
    for (int way = 0; way < WAYS; way++) {
        mail_init(false);
        model_account(1, "me@post.example");
        Calendar *c = model_calendar(1, "home");
        c->is_default = true;
        const i64 begin = time_parse_iso("2031-03-03T10:00:00Z");
        CalEvent asked = {.title = "Kiln", .uid = "asked-707", .start = begin, .end = begin + 3600, .zone = "Asia/Tbilisi", .calendar = c->id, .rrule = way == ONE_DAY ? "FREQ=DAILY" : NULL};
        vec_push(&asked.guests, ((Guest){.name = "Ana", .email = "ana@post.example", .organizer = true, .status = 1}));
        vec_push(&asked.guests, ((Guest){.name = "Me", .email = "me@post.example"}));
        int in = event_save(&asked, 0, 0);
        const int series = in;
        if (way == ONE_DAY) {
            CHECK(event_answer(in, 1, NULL));
            CalEvent day = asked;
            day.rrule = NULL, day.id = in, day.start += 86400, day.end += 86400;
            in = event_save(&day, 1, begin + 86400);
            CHECK(in && in != series && event_get(in)->recurrence == begin + 86400);
        }
        ops_clear();
        const int before = outbox_count();
        if (way == LETTER || way == RECEIPT) {
            Draft d = {.account = 1, .subject = xstrdup("Accepted: a job"), .text = xstrdup("In May."), .plain = true, .sealed = way == RECEIPT ? xstrdup("Subject: Read: x\r\nContent-Type: text/plain\r\n\r\nx") : NULL};
            addr_push(&d.to, NULL, "ana@post.example");
            mail_send(&d, 30);
            draft_free(&d);
        } else CHECK(event_answer(in, 2, NULL) && outbox_count() == before + 1 && event_get(in)->my_status == 2);
        int box = outbox_at(outbox_count() - 1).id;
        if (way == REFUSED || way == NEXT_RUN || way == REFUSED_NEWER) model_sent(op_last(OP_SEND)->temp, SENT_NO, "Too busy");
        if (way == NEXT_RUN || way == NEWER || way == REFUSED_NEWER) { // the server brings the event again, as it was answered
            keep_now();
            char *disk = engine_load_blob("outbox");
            afresh(disk);
            free(disk);
            CalEvent *e = model_event(1, "e707");
            c = model_calendar(1, "home");
            set_str(&e->title, "Kiln"), set_str(&e->uid, "asked-707"), e->start = begin, e->end = begin + 3600, e->calendar = c->id;
            vec_push(&e->guests, ((Guest){.name = xstrdup("Ana"), .email = xstrdup("ana@post.example"), .organizer = true, .status = 1}));
            vec_push(&e->guests, ((Guest){.name = xstrdup("Me"), .email = xstrdup("me@post.example"), .status = 2}));
            e->my_status = 2;
            model_changed(CH_CALENDAR);
            in = e->id, box = outbox_at(0).id;
            if (way == NEWER) { // the engine is at it, so the later one goes after it, and that is said
                taken_back = TAKEN_TOO_LATE;
                CHECK(event_answer(in, 1, NULL) && outbox_count() == 2 && event_answered()->after);
                taken_back = TAKEN;
                account_of(1)->state = ACC_OFFLINE; // and then the line breaks, so that the first one can be taken back
            } else if (way == REFUSED_NEWER) { // as it was first asked here: refused, a new start, a newer answer. There were two letters then, the refused "no" and the "yes"; now the refused one has given way (1208), so its number means nothing any more
                CHECK(event_answer(in, 1, NULL) && outbox_count() == 1 && outbox_at(0).id != box && str_starts(outbox_at(0).subject, "Accepted: "));
            } else { // one that was refused is not wanted any more, after a new start as well (1208)
                CHECK(event_answer(in, 1, NULL) && outbox_count() == 1 && str_starts(outbox_at(0).subject, "Accepted: ") && event_answer(in, 2, NULL) && outbox_count() == 1);
                box = outbox_at(0).id;
                model_sent(op_last(OP_SEND)->temp, SENT_NO, "Too busy");
            }
        }
        if (way == NO_EVENT) event_delete(in, 0, 0);
        if (way == TOO_LATE) taken_back = TAKEN_TOO_LATE;
        CHECK((outbox_message(box) != NULL) == (way != LETTER && way != REFUSED_NEWER));
        ops_clear();
        const int waited = outbox_count(), was = way == LETTER ? -1 : event_answer_back(box);
        taken_back = TAKEN;
        static const int MUST[] = {1, 1, 1, 1, 2, 0, 2, 2, -1, 0};
        CHECK(was == MUST[way] || (printf("    way %d: %d\n", way, was), false));
        if (way != LETTER) CHECK(outbox_count() == waited - (way != TOO_LATE && way != REFUSED_NEWER));
        if (was == 1) {
            const Op *o = answer_of(in);
            CHECK(event_get(in)->my_status == 0 && event_me(event_get(in))->status == 0);
            CHECK(o && o->quiet && str_eq(o->name, "me@post.example") && strstr(o->json, "needs-action"));
            CHECK((op_last(OP_UNSEND) != NULL) == (way == WAITS || way == ONE_DAY));
            if (way == ONE_DAY) CHECK(event_get(series)->my_status == 1); // the other days stay as they were answered
            ops_clear();
            CHECK(event_answer(in, 2, NULL) && op_last(OP_SEND)); // and the same answer can be given once more
        } else if (way == NEWER || way == REFUSED_NEWER) CHECK(event_get(in)->my_status == 1 && !answer_of(in));
        else if (way == TOO_LATE) CHECK(event_get(in)->my_status == 2 && !ops.n);
        vec_free(&asked.guests);
        kept_none();
    }
}
// Two invitations of one organiser that have no UID: each is an event of its own, with its own answer, and a second look at the first finds it again
static void answer_unnamed(void) {
    for (int calendars = 0; calendars < 2; calendars++) {
        mail_init(false);
        model_account(1, "me@post.example");
        if (calendars) model_calendar(1, "home")->is_default = true;
        model_changed(CH_CALENDAR);
        CalEvent *e[2];
        int letter[2];
        for (int i = 0; i < 2; i++) { // and the program that sent them gave both letters one Message-ID
            char ics[700];
            snprintf(ics, sizeof ics, "BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//x//y//EN\r\nMETHOD:REQUEST\r\nBEGIN:VEVENT\r\nDTSTAMP:20310101T000000Z\r\nSUMMARY:%s\r\nDTSTART:2031030%dT100000Z\r\nDTEND:2031030%dT110000Z\r\nORGANIZER:mailto:ana@else.example\r\nATTENDEE;PARTSTAT=NEEDS-ACTION:mailto:me@post.example\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n", i ? "Glaze" : "Kiln", i + 3, i + 3);
            letter[i] = cal_letter(ics);
            set_str(&email_get(letter[i])->message_id, "always-the-same@else.example");
            e[i] = cal_asked(letter[i]);
            CHECK(event_answer_to(e[i], 1, NULL));
        }
        account_of(1)->state = ACC_OFFLINE;
        CHECK(outbox_count() == 2 && !str_eq(e[0]->uid, e[1]->uid) && event_reply(e[0]).id && event_reply(e[1]).id && event_reply(e[0]).id != event_reply(e[1]).id);
        CalEvent *more = cal_asked(letter[0]);
        CHECK(str_eq(more->uid, e[0]->uid) && !event_known(more) == !calendars);
        CHECK(event_answer_to(more, 2, NULL) && outbox_count() == 2 && str_eq(event_reply(e[0]).subject, "Declined: Kiln") && str_eq(event_reply(e[1]).subject, "Accepted: Glaze"));
        int n = 0;
        for (int i = 1; i < 50; i++) n += event_get(i) != NULL;
        CHECK(n == 2 * calendars);
        event_free(more);
        for (int i = 0; i < 2; i++) event_free(e[i]);
        kept_none();
    }
}
static int posts_to(const char *subject, const char *from) { int n = 0; for (int i = 0; i < ops.n; i++) if (ops.v[i]->type == OP_SEND) n += str_eq(ops.v[i]->draft->subject, subject) && strstr(ops.v[i]->json, from) != NULL; return n; }
static int asks_for(const char *uid, const char *who, const char *more) {
    static char ics[900]; // read a moment later
    snprintf(ics, sizeof ics, "BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//x//y//EN\r\nMETHOD:REQUEST\r\nBEGIN:VEVENT\r\nUID:%s\r\nDTSTAMP:20260101T000000Z\r\nSUMMARY:Kiln\r\nDTSTART:20310303T100000Z\r\nDTEND:20310303T110000Z\r\nORGANIZER:mailto:ana@else.example\r\nATTENDEE;PARTSTAT=NEEDS-ACTION:mailto:%s\r\n%sEND:VEVENT\r\nEND:VCALENDAR\r\n", uid, who, more);
    return cal_letter(ics);
}
// The meeting is here for one address of ours, and the next letter asks another one of the same account: the answer comes from the one that the card shows, and the first keeps its own
static void answer_from_shown(void) {
    for (int readonly = 0; readonly < 2; readonly++) {
        mail_init(false);
        model_account(1, "me@post.example");
        Account *a = account_of(1);
        vec_push(&a->identities, ((Identity){.id = xstrdup("i1"), .name = xstrdup("Me"), .email = xstrdup("me@post.example")}));
        vec_push(&a->identities, ((Identity){.id = xstrdup("i2"), .name = xstrdup("Press"), .email = xstrdup("press@post.example")}));
        vec_push(&a->identities, ((Identity){.id = xstrdup("i3"), .name = xstrdup("Third"), .email = xstrdup("third@post.example")}));
        Calendar *c = model_calendar(1, "home");
        c->is_default = true;
        model_changed(CH_CALENDAR);
        CalEvent *x = cal_asked(asks_for("shown", "me@post.example", "")), *y;
        CHECK(event_answer_to(x, 1, NULL) && posts_to("Accepted: Kiln", "me@post.example") == 1);
        c->readonly = readonly;
        for (const i64 was = clock_now(); clock_now() == was;) loop_step(.02); // the other letter comes a moment later
        y = cal_asked(asks_for("shown", "press@post.example", ""));
        CHECK(str_eq(event_me(y)->email, "press@post.example") && event_my_answer(event_get(event_known(y)), y) == 0 && y->my_status == 0);
        ops_clear();
        CHECK(event_answer_to(y, 2, NULL) && posts_to("Declined: Kiln", "press@post.example") == 1 && !posts_to("Declined: Kiln", "me@post.example"));
        const CalEvent *e = event_get(event_known(x));
        int mine = -1, press = -1;
        for (int i = 0; e && i < e->guests.n; i++) { if (str_eq(e->guests.v[i].email, "me@post.example")) mine = e->guests.v[i].status; if (str_eq(e->guests.v[i].email, "press@post.example")) press = e->guests.v[i].status; }
        if (!readonly) { // "Keep the calendar's": what the calendar says is answered, by whoever stands on the card
            event_answer_to(x, 1, NULL);
            CalEvent *z = cal_asked(asks_for("shown", "third@post.example", "LOCATION:Attic\r\n")), *kept = event_copy(event_get(event_known(z)));
            ops_clear();
            CHECK(event_answer_as(kept, z, 2, NULL) && posts_to("Declined: Kiln", "third@post.example") == 1 && !posts_to("Declined: Kiln", "me@post.example") && !posts_to("Declined: Kiln", "press@post.example"));
            CHECK(!event_get(event_known(z))->place);
            event_free(z), event_free(kept);
        }
        CHECK((mine == 1 && press == (readonly ? -1 : 2)) || (printf("    readonly %d: %d %d\n", readonly, mine, press), false));
        event_free(x), event_free(y);
        kept_none();
    }
}
// Single days of a series that is not here, or all of it called off but for one: what takes place can be answered, whatever stands first
static void answer_active(void) {
    for (int way = 0; way < 3; way++) { // 0, 1: two days in either order; 2: the series is off, and one of its days is not
        mail_init(false);
        model_account(1, "me@post.example");
        model_calendar(1, "home")->is_default = true;
        model_changed(CH_CALENDAR);
        Buf ics = {0};
        buf_str(&ics, "BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//x//y//EN\r\nMETHOD:REQUEST\r\n");
        for (int i = 0; i < 2; i++) {
            const bool off = way == 2 ? !i : i == way;
            buf_fmt(&ics, "BEGIN:VEVENT\r\nUID:active\r\nDTSTAMP:20310101T000000Z\r\nSUMMARY:Kiln\r\n%sDTSTART:2031030%dT150000Z\r\nDTEND:2031030%dT160000Z\r\nORGANIZER:mailto:ana@else.example\r\nATTENDEE;PARTSTAT=NEEDS-ACTION:mailto:me@post.example\r\n%sEND:VEVENT\r\n", way == 2 && !i ? "RRULE:FREQ=DAILY;COUNT=9\r\n" : i ? "RECURRENCE-ID:20310305T150000Z\r\n" : "RECURRENCE-ID:20310304T150000Z\r\n", i + 4, i + 4, off ? "STATUS:CANCELLED\r\n" : "");
        }
        buf_str(&ics, "END:VCALENDAR\r\n");
        CalEvent *e = cal_asked(cal_letter(ics.p)), *d = NULL;
        CHECK(e->cancelled == (way == 2));
        if (way == 2) d = event_letter_day(e, 0);
        ops_clear();
        CHECK(event_answer_to(d ? d : e, 1, NULL) && posts_to("Accepted: Kiln", "me@post.example") == 1);
        event_free(e); if (d) event_free(d);
        buf_free(&ics);
        kept_none();
    }
}
static void answer_one_day(void) { // of a series that stands in the calendar: the others are not meant, here and in the letter
    for (int readonly = 0; readonly < 2; readonly++) {
        mail_init(false);
        model_account(1, "me@post.example");
        Calendar *c = model_calendar(1, "home");
        c->is_default = true;
        model_changed(CH_CALENDAR);
        const i64 begin = time_parse_iso("2031-03-03T10:00:00Z"), day = begin + 2 * 86400;
        CalEvent asked = {.title = "Kiln", .uid = "one-day", .start = begin, .end = begin + 3600, .zone = "UTC", .rrule = "FREQ=DAILY;COUNT=5"};
        vec_push(&asked.guests, ((Guest){.name = "Ana", .email = "ana@else.example", .organizer = true, .status = 1}));
        vec_push(&asked.guests, ((Guest){.name = "Me", .email = "me@post.example", .status = 1}));
        const int in = event_save(&asked, 0, 0);
        event_get(in)->my_status = 1;
        c->readonly = readonly;
        ops_clear();
        CHECK(event_answer_day(in, day, 2, NULL) && posts_to("Declined: Kiln", "me@post.example") == 1);
        const Op *o = op_last(OP_SEND);
        CHECK(o && strstr(o->json, "RECURRENCE-ID") && strstr(o->json, "20310305T100000") && !strstr(o->json, "RRULE"));
        CHECK(!op_last(OP_PUT) && (op_last(OP_ANSWER) == NULL) == readonly); // the answer makes the day at the server, or it would be made again in a series that has ended meanwhile
        const CalEvent *own = event_get(event_find(1, "one-day", day));
        CHECK(event_get(in)->my_status == 1 && (readonly || (own && own->my_status == 2 && own->start == day)));
        CHECK(!event_answer_day(in, day + 3600, 2, NULL)); // no such day
        ops_clear();
        CHECK(event_answer_day(in, day + 86400, 1, NULL) && event_answered()->n_said == 1 && !op_last(OP_SEND)); // that is its answer already
        vec_free(&asked.guests);
        kept_none();
    }
}
// Two dates in one letter: the first is for one address of ours, the second for that one and for another, who has said yes already. On the card the second has its own row and buttons,
// so a no to the first is none to the second. And a day that the other one has answered keeps that, when the series is answered
static void answer_apart(void) {
    #define ONE(when, more) "BEGIN:VEVENT\r\nUID:apart\r\nDTSTAMP:20260101T000000Z\r\nSUMMARY:Kiln\r\n" when "ORGANIZER:mailto:ana@else.example\r\n" more "END:VEVENT\r\n"
    #define AT_DAY(d) "RECURRENCE-ID:2031030" d "T100000Z\r\nDTSTART:2031030" d "T150000Z\r\nDTEND:2031030" d "T160000Z\r\n"
    #define WHO(who, says) "ATTENDEE;PARTSTAT=" says ":mailto:" who "@post.example\r\n"
    static char two[] = "BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//x//y//EN\r\nMETHOD:REQUEST\r\n" ONE(AT_DAY("4"), WHO("me", "NEEDS-ACTION")) ONE(AT_DAY("5"), WHO("me", "NEEDS-ACTION") WHO("press", "ACCEPTED")) "END:VCALENDAR\r\n",
                series[] = "BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//x//y//EN\r\nMETHOD:REQUEST\r\n" ONE("DTSTART:20310303T100000Z\r\nDTEND:20310303T110000Z\r\nRRULE:FREQ=DAILY;COUNT=9\r\n", WHO("me", "NEEDS-ACTION")) ONE(AT_DAY("5"), WHO("press", "NEEDS-ACTION")) "END:VCALENDAR\r\n";
    for (int way = 0; way < 2; way++) {
        mail_init(false);
        model_account(1, "me@post.example");
        Account *a = account_of(1);
        vec_push(&a->identities, ((Identity){.id = xstrdup("i1"), .name = xstrdup("Me"), .email = xstrdup("me@post.example")}));
        vec_push(&a->identities, ((Identity){.id = xstrdup("i2"), .name = xstrdup("Press"), .email = xstrdup("press@post.example")}));
        model_calendar(1, "home")->is_default = true;
        model_changed(CH_CALENDAR);
        CalEvent *e = cal_asked(cal_letter(way ? series : two)), *d = event_letter_day(e, 0);
        ops_clear();
        CHECK(d && str_eq(event_me(d)->email, "press@post.example") && !event_same_guest(e, d));
        if (!way) {
            CHECK(event_answer_to(e, 2, NULL) && posts_to("Declined: Kiln", "me@post.example") == 1);
            int sent = 0;
            for (int i = 0; i < ops.n; i++) sent += ops.v[i]->type == OP_SEND;
            CHECK((sent == 1 && event_answered()->n_told == 1 && !event_answered()->n && !event_answered()->n_said) || (printf("    %d letters\n", sent), false));
        } else {
            CHECK(event_answer_to(d, 1, NULL) && posts_to("Accepted: Kiln", "press@post.example") == 1);
            CHECK(event_answer_to(e, 1, NULL) && posts_to("Accepted: Kiln", "me@post.example") == 1);
            const CalEvent *there = event_get(event_find(1, "apart", time_parse_iso("2031-03-05T10:00:00Z")));
            int press = -1;
            for (int i = 0; there && i < there->guests.n; i++) if (str_eq(there->guests.v[i].email, "press@post.example")) press = there->guests.v[i].status;
            CHECK((press == 1 && there->my_status == 1) || (printf("    the day of the other one says %d\n", press), false));
        }
        event_free(d), event_free(e);
        kept_none();
    }
    #undef ONE
    #undef AT_DAY
    #undef WHO
}
static int posts_day(const char *subject, const char *day) { int n = 0; for (int i = 0; i < ops.n; i++) if (ops.v[i]->type == OP_SEND && str_eq(ops.v[i]->draft->subject, subject)) { const bool one = strstr(ops.v[i]->json, "RECURRENCE-ID") != NULL; n += *day ? one && strstr(ops.v[i]->json, day) != NULL : !one; } return n; }
// Yes to all, no to one day alone, yes to that day after all; and yes or no to all of them, which that day follows. Also in a calendar that nobody may write to, where the day cannot stand by itself:
// what was said of it is noted
static bool me_there(const char *email, void *user) { (void)user; return str_ieq(email, "me@post.example"); }
static void answer_all_days(void) {
    // A day of its own that has no difference yet is none to Stalwart 1, and a path into it is refused: then the whole of it goes
    for (int some = 0; some < 2; some++) {
        Arena a = {0};
        #define THERE(over) "{\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:me@post.example\"}}" over "}"
        const char *on = some ? THERE(",\"recurrenceOverrides\":{\"2031-03-06T10:00:00\":{\"title\":\"x\"}}") : THERE(",\"recurrenceOverrides\":null"), *say = "{\"participationStatus\":\"declined\"}";
        char *patch = answer_patch_json(json_parse(&a, on, strlen(on)), "2031-03-04T10:00:00", json_parse(&a, say, strlen(say)), me_there, NULL);
        CHECK(str_eq(patch, some ? "{\"recurrenceOverrides/2031-03-04T10:00:00\":{\"participants/p1/participationStatus\":\"declined\"}}"
                                 : "{\"recurrenceOverrides\":{\"2031-03-04T10:00:00\":{\"participants/p1/participationStatus\":\"declined\"}}}") || (printf("    %s\n", patch ? patch : "none"), false));
        #undef THERE
        free(patch);
        arena_free(&a);
    }
    for (int readonly = 0; readonly < 2; readonly++) {
        mail_init(false);
        model_account(1, "me@post.example");
        vec_push(&account_of(1)->identities, ((Identity){.id = xstrdup("i1"), .name = xstrdup("Me"), .email = xstrdup("me@post.example")}));
        vec_push(&account_of(1)->identities, ((Identity){.id = xstrdup("i2"), .name = xstrdup("Press"), .email = xstrdup("press@post.example")}));
        Calendar *c = model_calendar(1, "home");
        c->is_default = true;
        model_changed(CH_CALENDAR);
        const i64 begin = time_parse_iso("2031-03-03T10:00:00Z"), day = begin + 86400, over = begin + 3 * 86400;
        CalEvent asked = {.title = "Kiln", .uid = "all-days", .start = begin, .end = begin + 3600, .zone = "UTC", .rrule = "FREQ=DAILY;COUNT=5"};
        vec_push(&asked.guests, ((Guest){.name = "Ana", .email = "ana@else.example", .organizer = true, .status = 1}));
        vec_push(&asked.guests, ((Guest){.name = "Me", .email = "me@post.example", .status = 1}));
        const int in = event_save(&asked, 0, 0);
        event_get(in)->my_status = 1;
        CalEvent *other = event_copy(event_get(in)); // a day to which another one of us is asked, who has said no
        set_str(&other->guests.v[1].email, "press@post.example"), other->guests.v[1].status = other->my_status = 2, other->start = over, other->end = over + 3600;
        const int apart = event_save(other, 1, over);
        event_free(other);
        other = event_copy(event_get(in)); // and one to which somebody else has asked us: an answer to all of hers is none to him
        set_str(&other->guests.v[0].email, "bob@else.example"), other->guests.v[1].status = other->my_status = 2, other->start = begin + 4 * 86400, other->end = other->start + 3600;
        const int bobs = event_save(other, 1, other->start);
        event_free(other);
        c->readonly = readonly;
        #define DAY_SAYS(x) (readonly ? event_day_said(event_get(in), day) == (x) : event_get(event_find(1, "all-days", day))->my_status == (x))
        ops_clear();
        CHECK(event_answer_day(in, day, 2, NULL) && posts_day("Declined: Kiln", "20310304T100000") == 1 && DAY_SAYS(2));
        ops_clear();
        CHECK(event_answer_day(in, day, 2, NULL) && event_answered()->n_said == 1 && !op_last(OP_SEND)); // once is enough
        CHECK(event_answer_day(in, day, 1, NULL) && posts_day("Accepted: Kiln", "20310304T100000") == 1 && DAY_SAYS(1) && outbox_count() == 1); // the no has not left yet, and does not
        CHECK(event_answer_day(in, day, 2, NULL) && DAY_SAYS(2));
        ops_clear();
        CHECK(event_answer_all(in, 1, NULL) && posts_day("Accepted: Kiln", "20310304T100000") == 1 && !posts_day("Accepted: Kiln", "") && DAY_SAYS(1)); // all of them had a yes but for that day
        CHECK(!posts_day("Accepted: Kiln", "20310307T100000") && !posts_to("Accepted: Kiln", "bob@else.example") && event_get(bobs)->my_status == 2);
        CHECK(event_answered()->n_told == 1 && event_answered()->told[0].start == day && !event_answered()->n_said && !event_answered()->n);
        ops_clear();
        CHECK(event_answer_all(in, 1, NULL) && !op_last(OP_SEND) && event_answered()->n_said == 1);
        CHECK(event_answer_all(in, 2, NULL) && posts_day("Declined: Kiln", "") == 1 && posts_day("Declined: Kiln", "20310304T100000") == 1 && DAY_SAYS(2) && (readonly ? event_day_said(event_get(in), 0) : event_get(in)->my_status) == 2);
        CHECK(event_get(apart)->my_status == 2 && !posts_day("Declined: Kiln", "20310306T100000")); // he has his own word
        if (readonly) CHECK(!op_last(OP_ANSWER) && !op_last(OP_PUT)); // the server would refuse it
        ops_clear();
        CHECK(event_answer_all(in, 1, NULL) && !posts_day("Accepted: Kiln", "20310306T100000") && event_get(apart)->my_status == 2);
        if (readonly) { // the letter is taken back: what the organiser has is not known then, so the next one goes in any case
            CHECK(event_answer_day(in, day, 2, NULL));
            CHECK(event_answer_back(event_reply(&(CalEvent){.recurrence = day, .uid = (char *)"all-days", .calendar = c->id, .guests = event_get(in)->guests}).id) && event_day_said(event_get(in), day) == 0);
            ops_clear();
            CHECK(event_answer_day(in, day, 1, NULL) && posts_day("Accepted: Kiln", "20310304T100000") == 1);
        }
        ops_clear();
        CHECK(event_answer_all(in, 1, NULL) && event_answer(in, 3, NULL) && !posts_day("Tentative: Kiln", "20310304T100000") && DAY_SAYS(1)); // without "all" it keeps its own
        #undef DAY_SAYS
        vec_free(&asked.guests);
        kept_none();
    }
}
// The same a long way ahead, in a series without an end that we may only read: every day that was answered by itself is found, however far it is, and also where there are many
static void answer_far_days(void) {
    enum { MANY = 300 };
    mail_init(false);
    model_account(1, "me@post.example");
    Calendar *c = model_calendar(1, "home");
    c->is_default = true;
    model_changed(CH_CALENDAR);
    const i64 begin = time_parse_iso("2031-03-03T10:00:00Z"), far = begin + 5 * 366 * (i64)86400;
    CalEvent asked = {.title = "Kiln", .uid = "far-days", .start = begin, .end = begin + 3600, .zone = "UTC", .rrule = "FREQ=DAILY"};
    vec_push(&asked.guests, ((Guest){.name = "Ana", .email = "ana@else.example", .organizer = true, .status = 1}));
    vec_push(&asked.guests, ((Guest){.name = "Me", .email = "me@post.example", .status = 1}));
    const int in = event_save(&asked, 0, 0);
    event_get(in)->my_status = 1;
    c->readonly = true;
    CHECK(event_answer_day(in, far, 2, NULL) && event_day_said(event_get(in), far) == 2);
    ops_clear();
    double t = now_s();
    CHECK(event_answer_all(in, 1, NULL) && posts_to("Accepted: Kiln", "me@post.example") == 1 && event_day_said(event_get(in), far) == 1);
    const double first = now_s() - t;
    ops_clear();
    for (int i = 0; i < MANY; i++) CHECK(event_answer_day(in, far + i * (i64)86400, 2, NULL));
    t = now_s();
    for (int i = 0; i < 1000; i++) CHECK(event_day_said(event_get(in), far + i * (i64)86400) == (i < MANY ? 2 : -1)); // a card that is open asks this once in a frame
    const double ask = now_s() - t;
    ops_clear();
    t = now_s();
    CHECK(event_answer_all(in, 1, NULL) && posts_to("Accepted: Kiln", "me@post.example") == MANY);
    printf("  a daily series without an end, five years ahead: one day found and answered in %.1f ms, %d in %.1f ms; asked for one of them: %.3f ms\n", first * 1000, MANY, (now_s() - t) * 1000, ask);
    // And the calendar shows it so, each day by its own answer: in what it draws, what it reminds of and what stands at the same time. The list is read once for it, however often it is asked
    vec_push(&event_get(in)->alarms, 10);
    event_get(in)->busy = true;
    ops_clear();
    CHECK(event_answer_day(in, far + 86400, 2, NULL) && event_answer_day(in, far + 2 * 86400, 3, NULL));
    const Occurrence *occ;
    const int shown = cal_range_all(far, far + 4 * 86400, &occ);
    CHECK(shown == 4);
    for (int i = 0; i < shown; i++) CHECK(event_says(event_get(in), occ[i].says) == "1231"[i] - '0');
    CHECK(event_conflicts(far, far + 3600, 0) == 1 && !event_conflicts(far + 86400, far + 86400 + 3600, 0) && event_conflicts(far + 2 * 86400, far + 2 * 86400 + 3600, 0) == 1);
    Due due[8];
    CHECK(cal_due(far - 3600, far + 3 * 86400 - 3600, due, 8) == 3 && event_says(event_get(in), due[0].says) == 1 && event_says(event_get(in), due[1].says) == 2 && event_says(event_get(in), due[2].says) == 3);
    const int read = said_reads;
    for (int i = 0; i < 1000; i++) event_day_said(event_get(in), far), cal_range_all(far + i * (i64)86400, far + (i + 7) * (i64)86400, &occ);
    CHECK(said_reads == read || (printf("    read %d times\n", said_reads - read), false));
    CHECK(event_answer_all(in, 1, NULL) && cal_range_all(far, far + 4 * 86400, &occ) == 4 && event_says(event_get(in), occ[1].says) == 1 && event_says(event_get(in), occ[2].says) == 1);
    CHECK(said_reads > read);
    vec_free(&asked.guests);
    kept_none();
}
// One click is the word of one guest: a letter with several days, for several addresses of ours and for strangers, and one that is called off
static void answer_by_whom(void) {
    for (int series = 0; series < 2; series++) for (int calendars = 0; calendars < 2; calendars++) {
        mail_init(false);
        model_account(1, "me@post.example"); model_account(2, "other@post.example");
        if (calendars) model_calendar(1, "home")->is_default = true, model_calendar(2, "work");
        model_changed(CH_CALENDAR);
        static const struct { int day; const char *guest, *more; } DAYS[] = {{4, "me@post.example", ""}, {5, "other@post.example", ""}, {6, "stranger@else.example", ""}, {7, "me@post.example", "STATUS:CANCELLED\r\n"}, {8, "me@post.example", ""}};
        Buf ics = {0};
        buf_str(&ics, "BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//x//y//EN\r\nMETHOD:REQUEST\r\n");
        if (series) buf_str(&ics, "BEGIN:VEVENT\r\nUID:whose\r\nDTSTAMP:20310101T000000Z\r\nSUMMARY:Kiln\r\nDTSTART:20310303T100000Z\r\nDTEND:20310303T110000Z\r\nRRULE:FREQ=DAILY;COUNT=9\r\nORGANIZER:mailto:ana@else.example\r\nATTENDEE;PARTSTAT=NEEDS-ACTION:mailto:me@post.example\r\nEND:VEVENT\r\n");
        for (int i = 0; i < COUNT(DAYS); i++) buf_fmt(&ics, "BEGIN:VEVENT\r\nUID:whose\r\nDTSTAMP:20310101T000000Z\r\nSUMMARY:Kiln\r\nRECURRENCE-ID:2031030%dT100000Z\r\nDTSTART:2031030%dT150000Z\r\nDTEND:2031030%dT160000Z\r\nORGANIZER:mailto:ana@else.example\r\nATTENDEE;PARTSTAT=NEEDS-ACTION:mailto:%s\r\n%sEND:VEVENT\r\n", DAYS[i].day, DAYS[i].day, DAYS[i].day, DAYS[i].guest, DAYS[i].more);
        buf_str(&ics, "END:VCALENDAR\r\n");
        CalEvent *e = cal_asked(cal_letter(ics.p));
        ops_clear();
        CHECK(event_answer_to(e, 1, NULL) && !event_answered()->n);
        CHECK(posts_to("Accepted: Kiln", "me@post.example") == (series ? 1 : 2)); // the series, or the 4th and the 8th; not the 5th, nor the 7th, which is off
        for (int i = 0; i < ops.n; i++) CHECK(ops.v[i]->type != OP_SEND || ops.v[i]->account == 1);
        CHECK(!posts_to("Accepted: Kiln", "other@post.example"));
        for (int i = 0; calendars && i < COUNT(DAYS); i++) {
            const CalEvent *d = event_get(event_find(1, "whose", time_parse_iso("2031-03-04T10:00:00Z") + i * 86400));
            const Guest *g = NULL;
            for (int k = 0; d && d->recurrence && k < d->guests.n; k++) if (!d->guests.v[k].organizer) g = &d->guests.v[k];
            if (series) CHECK(g && str_eq(g->email, DAYS[i].guest) && (d->start == time_parse_iso("2031-03-04T15:00:00Z") + i * 86400)); // the calendar knows all of them
            CHECK((g ? g->status : 0) == (i == 0 || i == 4) || (printf("    series %d, day %d: %d\n", series, DAYS[i].day, g ? g->status : -1), false));
        }
        if (calendars && !series) { // one of them was answered otherwise since: what becomes of each is known, and the card says it
            CHECK(event_answered()->n_told == 2 && !event_answered()->n_said);
            event_answer(event_find(1, "whose", time_parse_iso("2031-03-08T10:00:00Z")), 2, NULL);
            CHECK(event_answer_to(e, 1, NULL) && event_answered()->n_said == 1 && event_answered()->n_told == 1 && !event_answered()->n);
            CHECK(event_answered()->said[0].start == time_parse_iso("2031-03-04T15:00:00Z") && event_answered()->told[0].start == time_parse_iso("2031-03-08T15:00:00Z"));
        }
        const int last = calendars && !series ? event_find(1, "whose", time_parse_iso("2031-03-08T10:00:00Z")) : 0;
        if (last) { // one of them was moved since: nobody answers for what the letter says of it, and which one that is is said
            event_get(last)->sequence = 5, event_get(last)->start += 3600, event_get(last)->end += 3600;
            ops_clear();
            CHECK(event_answer_to(e, 2, NULL) && posts_to("Declined: Kiln", "me@post.example") == 1 && event_answered()->n == 1 && event_answered()->missed[0].start == time_parse_iso("2031-03-08T15:00:00Z"));
            CHECK(event_get(last)->my_status == 1);
        }
        // The day of the other address, by itself
        CalEvent *d = NULL;
        for (int i = 0; (d = event_letter_day(e, i)) && !(event_me(d) && str_eq(event_me(d)->email, "other@post.example")); i++) event_free(d);
        CHECK(d && !event_same_guest(e, d));
        ops_clear();
        if (d) CHECK(event_answer_to(d, 2, NULL) && posts_to("Declined: Kiln", "other@post.example") == 1 && op_last(OP_SEND)->account == 2 && !posts_to("Declined: Kiln", "me@post.example"));
        if (d) event_free(d);
        event_free(e);
        buf_free(&ics);
        kept_none();
    }
}
// Letters of an import that are on their way are counted. When the program ends before they are there, however it ends, the next start says so, and once; when all are there it does not (706)
static void import_cut_off(void) {
    static const char LETTER[] = "From: a@x.example\r\nSubject: Old\r\n\r\nWords\r\n";
    for (int through = 0; through < 2; through++) {
        mail_init(false);
        model_account(1, "me@post.example");
        const int in = real_box("Mb1", "Inbox", ROLE_INBOX);
        model_changed(CH_BOXES);
        char path[] = "/tmp/fosta-import-XXXXXX", err[256] = "";
        int fd = mkstemp(path);
        CHECK(fd >= 0 && write(fd, LETTER, sizeof LETTER - 1) == (ssize_t)sizeof LETTER - 1);
        close(fd);
        import_hold = true;
        CHECK(!imports_busy() && mail_import(path, in, err) && imports_busy() == 1);
        import_hold = false;
        unlink(path);
        model_kept_again(); // the keyring opens late: that is the note of this very run
        CHECK(!account_get(1)->error);
        if (through) { import_later("Mimported", NULL, import_user); CHECK(!imports_busy()); keep_now(); }
        char *note = engine_load_blob("imports"); // killed now
        CHECK(note && !!strstr(note, "account") == !through);
        mail_shutdown(); ops_clear();
        engine_save_blob("imports", note);
        free(note);
        for (int start = 0; start < 2; start++) {
            mail_init(false);
            Account *a = model_account(1, "me@post.example");
            model_kept_again();
            CHECK((a->error && strstr(a->error, "closed before an import was finished")) == (!through && !start));
            mail_shutdown(); ops_clear();
        }
        vec_free(&up); up_queue = 0;
        kept_none();
    }
}
// A signed or encrypted letter that was refused, or taken back in the last moment: its finished message is not kept, so after a new start it can only be taken back, and
// comes with every word, its files and Encrypt. An open one, one of this run and one in doubt can go as they are (581)
static void no_second_try(void) {
    enum { OPEN = 0, SIGNED = 1, ENCRYPTED = 2, REFUSED = 0, UNDONE = 3, DOUBT = 6, WAYS = 9 };
    for (int k = 0; k < WAYS; k++) {
        const int kind = k % 3, end = k - kind;
        mail_init(false);
        model_account(1, "me@post.example");
        Draft d = {.account = 1, .subject = xstrdup("No second try"), .html = xstrdup("<p>every single word</p>"), .sign = kind == SIGNED, .encrypt = kind == ENCRYPTED, .sealed = kind ? xstrdup("finished") : NULL}, back = {0};
        addr_push(&d.to, NULL, "you@post.example"); addr_push(&d.bcc, NULL, "boss@post.example");
        vec_push(&d.files, ((OutFile){.name = xstrdup("a.odt"), .type = xstrdup("x/y"), .path = xstrdup("/nonexistent/a.odt"), .size = 2540}));
        draft_name(&d);
        const int out = mail_send(&d, end == UNDONE ? 30 : 0), temp = op_last(OP_SEND)->temp;
        CHECK(!outbox_at(0).again);
        if (end == UNDONE) CHECK(mail_unsend(out, &back)); else model_sent(temp, end == DOUBT ? SENT_DOUBT : SENT_NO, "Too large");
        if (end != UNDONE) CHECK(outbox_at(0).again); // in this run it has all it needs
        draft_free(&back);
        char *disk = engine_load_blob("outbox");
        afresh(disk);
        const bool can = kind == OPEN || end == DOUBT;
        const int id = outbox_at(0).id;
        CHECK((outbox_count() == 1 && outbox_at(0).state == 2 && outbox_at(0).again == can) || (printf("    kind %d, end %d: again %d\n", kind, end, outbox_at(0).again), false));
        ops_clear();
        if (!can) { outbox_retry(id); CHECK(!ops.n && outbox_at(0).state == 2); } // whoever asks for it all the same: nothing happens
        CHECK(mail_unsend(id, &back) && !outbox_count() && !back.sealed);
        CHECK(strstr(back.html, "every single word") && str_eq(back.subject, "No second try") && back.to.n == 1 && back.bcc.n == 1 && back.files.n == 1 && str_eq(back.files.v[0].name, "a.odt") && (back.files.v[0].path || back.files.v[0].blob));
        CHECK(back.sign == (kind == SIGNED) && back.encrypt == (kind == ENCRYPTED));
        free(disk);
        draft_free(&d); draft_free(&back);
        mail_shutdown(); ops_clear();
        for (int i = 0; i < kept_keys.n; i++) { free(kept_keys.v[i]); free(kept_json.v[i]); }
        kept_keys.n = kept_json.n = 0;
    }
}
// Which sealed copy has the bytes of a file is known over every sending and taking back, whatever version it was made for; of a file that has been written to since, none
// has. And a file is never left out without a word (573, 580, 634)
static void whose_copy(void) {
    char dir[] = "/tmp/fosta-model-XXXXXX", path[60], name[4][100];
    CHECK(mkdtemp(dir));
    snprintf(path, sizeof path, "%s/a.odt", dir);
    enum { STAYS, WRITTEN, WRITTEN_LATER, WAYS };
    for (int way = 0; way < WAYS; way++) {
        CHECK(write_file(path, "paper", 5, 0600));
        mail_init(false);
        model_account(1, "me@post.example");
        Draft d = {.account = 1, .subject = xstrdup("With a file"), .html = xstrdup("<p>x</p>"), .encrypt = true, .rev = 2}, back = {0}, last = {0};
        addr_push(&d.to, NULL, "you@post.example");
        vec_push(&d.files, ((OutFile){.name = xstrdup("a.odt"), .type = xstrdup("x/y"), .path = xstrdup(path), .size = 5}));
        draft_name(&d);
        for (int i = 0; i < 4; i++) snprintf(name[i], sizeof *name, "#kept/back/%s/%d/0", d.letter, i);
        clock_shift = way == WRITTEN ? -60 : 60; // the file is older than the sending, or was written to after it
        sealed_rev = 2, back_lists = 0;
        const int first = mail_send(&d, 30);
        if (way == WRITTEN_LATER) clock_shift = -5; // the file is written to after this
        CHECK(back_lists == 1 && mail_unsend(first, &back));
        CHECK(str_eq(back.files.v[0].path, path) && !back.files.v[0].blob && str_eq(back.files.v[0].kept, way == WRITTEN ? NULL : name[2]));
        back.rev = 3;
        const int second = mail_send(&back, 30); // the disk is full: of version 3 there is no copy
        unlink(path);
        CHECK(mail_unsend(second, &last) && !last.files.v[0].path && str_eq(last.files.v[0].blob, name[3]) && str_eq(last.files.v[0].kept, way == STAYS ? name[2] : NULL));
        clock_shift = 0, sealed_rev = 0;
        draft_free(&d); draft_free(&back); draft_free(&last);
        mail_shutdown(); ops_clear();
        for (int i = 0; i < kept_keys.n; i++) { free(kept_keys.v[i]); free(kept_json.v[i]); }
        kept_keys.n = kept_json.n = 0;
    }
    rmdir(dir);
    { // In memory only, and taken back while its copy was still being written: it is named, for it may get there. An older one that is there for certain counts more
        mail_init(false);
        model_account(1, "me@post.example");
        Draft d = {.account = 1, .subject = xstrdup("Pasted"), .html = xstrdup("<p>x</p>"), .encrypt = true, .rev = 1}, back = {0}, last = {0};
        addr_push(&d.to, NULL, "you@post.example");
        draft_name(&d);
        OutFile f = {.name = xstrdup("a.txt"), .type = xstrdup("text/plain"), .size = 5};
        buf_str(&f.data, "paper");
        vec_push(&d.files, f);
        for (int i = 0; i < 4; i++) snprintf(name[i], sizeof *name, "#kept/back/%s/%d/0", d.letter, i);
        CHECK(mail_unsend(mail_send(&d, 30), &back) && str_eq(back.files.v[0].kept, name[1]));
        back.rev = 3;
        CHECK(mail_unsend(mail_send(&back, 30), &last) && str_eq(last.files.v[0].kept, name[1]));
        // Read again from a copy that has the name only: from there it comes. What has not even that stays with its name
        Buf j = {0};
        Draft again = {0};
        buf_free(&last.files.v[0].data);
        vec_push(&last.files, ((OutFile){.name = xstrdup("b.pdf"), .type = xstrdup("application/pdf"), .size = 13 << 20}));
        draft_to_json(&last, &j);
        CHECK(draft_from_json(j.p, j.n, &again) && again.files.n == 2);
        CHECK(str_eq(again.files.v[0].blob, name[1]) && !again.files.v[0].kept && again.files.v[0].blob_in == 1 && again.files.v[0].progress == 1);
        CHECK(str_eq(again.files.v[1].name, "b.pdf") && !again.files.v[1].blob && !again.files.v[1].path);
        buf_free(&j);
        // Too large for the composer's copy: it gets a sealed one of its own, by its bytes, once
        OutFile *b = &last.files.v[1];
        char *z = xcalloc(1, 13 << 20);
        buf_add(&b->data, z, 13 << 20);
        CHECK(!mail_file_aside(&last, 0));
        b->was = xstrdup("/proc/self/exe"), b->stamp = draft_stamp(b->was); CHECK(mail_file_aside(&last, 1)); // also while it lies where it came from: whoever deletes that has nothing but this
        b->stamp++; // and is another one by now
        const char *to = mail_file_aside(&last, 1);
        char large[100];
        snprintf(large, sizeof large, "#kept/back/%s/0/", d.letter);
        CHECK(to && str_starts(to, large) && str_eq(b->kept, to));
        snprintf(large, sizeof large, "%s", b->kept);
        CHECK(str_eq(mail_file_aside(&last, 1), large));
        sealed_rev = 0, all_sealed = true;
        CHECK(!mail_file_aside(&last, 1)); // it is there
        all_sealed = false;
        // So does one that lies only where it was taken from, by its bytes as they were when it was attached. Another one in its place, as long and of the same time, is not it: neither does it go, nor
        // does its copy take the name of the first. When the original goes, the copy takes its place
        const char *at = "/tmp/fosta-model-aside.txt";
        CHECK(write_file(at, "one", 3, 0600));
        vec_push(&last.files, ((OutFile){.name = xstrdup("c.txt"), .path = xstrdup(at), .size = 3, .stamp = draft_stamp(at)}));
        OutFile *c = &last.files.v[2];
        CHECK(!mail_file_aside(&last, 2) && mail_file_bare(c)); // it has not been read yet
        last.encrypt = true;
        draft_attach(&last, 2);
        COMES(c->sum && c->progress == 1);
        CHECK((to = mail_file_aside(&last, 2)) && str_eq(c->kept, to));
        snprintf(large, sizeof large, "%s", c->kept);
        struct stat was_;
        Buf got_ = {0};
        CHECK(!stat(at, &was_) && draft_bytes(c, &got_) && str_eq(got_.p, "one"));
        buf_free(&got_);
        CHECK(write_file(at, "two", 3, 0600) && !utimensat(AT_FDCWD, at, (struct timespec[2]){was_.st_atim, was_.st_mtim}, 0));
        CHECK(!draft_bytes(c, &got_) && str_eq(mail_file_aside(&last, 2), large));
        c->sum = 0, c->stamp = draft_stamp(at); // attached once more
        draft_attach(&last, 2);
        COMES(c->sum && c->progress == 1);
        CHECK((to = mail_file_aside(&last, 2)) && !str_eq(to, large));
        // Two files of which the program once thought that they are one: each has its own name, and what an earlier version of the program sealed for one of them is not taken for the other
        const char *pair[] = {"069059", "133406"};
        char names[2][100];
        for (int i = 0; i < 2; i++) {
            CHECK(write_file(at, pair[i], 6, 0600));
            c->size = 6, c->sum = 0, c->stamp = draft_stamp(at);
            draft_attach(&last, 2);
            COMES(c->sum && c->progress == 1);
            CHECK((to = mail_file_aside(&last, 2)) && strlen(to) < 80);
            snprintf(names[i], sizeof *names, "%s", to);
        }
        CHECK(!str_eq(names[0], names[1]));
        CHECK(draft_is(c, pair[1], 6) && !draft_is(c, pair[0], 6));
        last.encrypt = false;
        snprintf(large, sizeof large, "%s", c->kept);
        CHECK(!mail_file_back(&last, 2));
        unlink(at);
        CHECK(!mail_file_back(&last, 2) && c->path); // there is no copy either
        all_sealed = true;
        c->error = xstrdup("This file cannot be read");
        CHECK(mail_file_back(&last, 2) && !c->path && !c->error && str_eq(c->blob, large) && c->blob_in == 1 && c->progress == 1);
        CHECK(!mail_file_aside(&last, 2));
        all_sealed = false;
        free(z);
        draft_free(&d); draft_free(&back); draft_free(&last); draft_free(&again);
        mail_shutdown(); ops_clear();
        for (int i = 0; i < kept_keys.n; i++) { free(kept_keys.v[i]); free(kept_json.v[i]); }
        kept_keys.n = kept_json.n = 0;
    }
}
// The open copy has a file that the outbox lacks, so the program takes the letter back by itself, and is killed before anybody has read that: the next start says it again, that it was not sent, or that nobody knows
static const char *hears_now(void) { static char *last; bool letter; char *t; free(last), last = NULL; while ((t = account_heard(account_get(1), &letter))) free(last), last = t; return last ? last : ""; } // good until the next one
static void by_itself_and_killed(void) {
    for (int doubt = 0; doubt < 2; doubt++) {
        mail_init(false);
        model_account(1, "me@post.example");
        Draft d = {.account = 1, .subject = xstrdup("By itself"), .html = xstrdup("<p>x</p>"), .rev = 3}, copy = {0};
        addr_push(&d.to, NULL, "you@post.example");
        draft_name(&d);
        vec_push(&d.files, ((OutFile){.name = xstrdup("a.txt"), .type = xstrdup("text/plain"), .size = 5}));
        buf_str(&d.files.v[0].data, "paper");
        draft_copy(&copy, &d);
        mail_send(&d, 30);
        if (doubt) model_sent(op_last(OP_SEND)->temp, SENT_DOUBT, "Why.");
        for (int run = 0; run < 3; run++) {
            keep_now();
            char *disk = engine_load_blob("outbox");
            afresh(disk);
            free(disk);
            hears_now();
            CHECK(mail_unsent(&copy) == (doubt ? 0 : 1) || (printf("    doubt %d, run %d: %d\n", doubt, run, mail_unsent(&copy)), false));
            CHECK(!mail_posted(&copy));
            CHECK(!doubt == !strstr(hears_now(), "cannot tell whether it arrived"));
        }
        if (doubt) { // it has been read by now
            spin(2.2);
            char *disk = engine_load_blob("outbox");
            afresh(disk);
            free(disk);
            hears_now();
            CHECK(mail_unsent(&copy) == 0 && !mail_posted(&copy) && !*hears_now());
        }
        draft_free(&d); draft_free(&copy);
        kept_none();
    }
}
// The disk was full: the later words are in the outbox, and the bytes of the file only in an older copy of the composer's. The letter opens with both, and until it is
// written anew neither place forgets (589). Not when it is another file, nor when the letter goes and all of it is written
static void joined_again(void) {
    { // Taken back with its bytes in memory: it notes the sealed copy that is there, and keeps to it when the next one never got onto the disk
        mail_init(false);
        model_account(1, "me@post.example");
        Draft d = {.account = 1, .subject = xstrdup("Sealed once"), .html = xstrdup("<p>x</p>"), .encrypt = true, .rev = 5}, back = {0};
        addr_push(&d.to, NULL, "you@post.example");
        draft_name(&d);
        OutFile f = {.name = xstrdup("a.txt"), .type = xstrdup("text/plain"), .size = 5};
        buf_str(&f.data, "paper");
        vec_push(&d.files, f);
        char name[100];
        snprintf(name, sizeof name, "#kept/back/%s/5/0", d.letter);
        sealed_rev = 5;
        CHECK(mail_unsend(mail_send(&d, 30), &back) && back.files.v[0].kept && str_eq(back.files.v[0].kept, name) && back.files.v[0].data.n == 5);
        back.rev = 6;
        Draft last = {0};
        CHECK(mail_unsend(mail_send(&back, 30), &last) && last.files.v[0].kept && str_eq(last.files.v[0].kept, name));
        keep_now();
        char *disk = engine_load_blob("outbox");
        CHECK(strstr(disk, name)); // so the next start knows it
        free(disk);
        sealed_rev = 0;
        draft_free(&d); draft_free(&back); draft_free(&last);
        mail_shutdown(); ops_clear();
        for (int i = 0; i < kept_keys.n; i++) { free(kept_keys.v[i]); free(kept_json.v[i]); }
        kept_keys.n = kept_json.n = 0;
    }
    enum { UNDONE, NOT_WRITTEN, IN_DOUBT, EXCHANGED, GOES, WAYS }; // in doubt: it opens as well, and that nobody knows is said, for the outbox has nothing of it any more (632)
    for (int way = 0; way < WAYS; way++) {
        mail_init(false);
        model_account(1, "me@post.example");
        Draft d = {.account = 1, .subject = xstrdup("With a file"), .html = xstrdup("<p>later words</p>"), .encrypt = true, .rev = 5}, copy = {0}, back;
        addr_push(&d.to, NULL, "you@post.example");
        draft_name(&d);
        OutFile f = {.name = xstrdup("a.txt"), .type = xstrdup("text/plain"), .size = 5};
        buf_str(&f.data, "paper");
        vec_push(&d.files, f);
        draft_copy(&copy, &d);
        copy.rev = 3, set_str(&copy.html, "<p>earlier</p>");
        if (way == EXCHANGED) copy.files.v[0].data.p[4] = 'l';
        const int id = mail_send(&d, 30);
        if (way == GOES) mail_posted_whole(d.letter);
        if (way == UNDONE || way == EXCHANGED) { CHECK(mail_unsend(id, &back)); draft_free(&back); }
        if (way == IN_DOUBT) model_sent(op_last(OP_SEND)->temp, SENT_DOUBT, "Nobody knows.");
        keep_now();
        char *disk = engine_load_blob("outbox");
        CHECK(!strstr(disk, "cGFwZXI")); // the bytes are not in it
        afresh(disk);
        free(disk);
        const int number = mail_posted_join(&copy);
        keep_now();
        if (way < IN_DOUBT) CHECK((mail_unsent(&copy) == 1) == (way == NOT_WRITTEN)); // he took it back himself, or the program did: only that is said at the next start, should this run end first
        disk = engine_load_blob("outbox");
        const char *said = account_get(1)->error;
        CHECK((said && strstr(said, "cannot tell whether it arrived")) == (way == IN_DOUBT));
        if (way < EXCHANGED) {
            CHECK(number && copy.rev == 5 && copy.encrypt && !outbox_count() && copy.files.n == 1);
            SAME(copy.html, "<p>later words</p>");
            CHECK(copy.files.v[0].data.n == 5 && !memcmp(copy.files.v[0].data.p, "paper", 5) && !copy.files.v[0].blob);
            CHECK(strstr(disk, "later words") && strstr(disk, "\"undone\":true"));
            mail_have_again(number);
            keep_now();
            free(disk), disk = engine_load_blob("outbox");
            CHECK(!strstr(disk, "later words"));
        } else {
            CHECK(!number && copy.rev == 3 && mail_posted(&copy) && outbox_count() == 1);
            CHECK((outbox_at(0).state == 2) == (way == EXCHANGED));
        }
        free(disk);
        draft_free(&d); draft_free(&copy);
        mail_shutdown(); ops_clear();
        for (int i = 0; i < kept_keys.n; i++) { free(kept_keys.v[i]); free(kept_json.v[i]); }
        kept_keys.n = kept_json.n = 0;
    }
}
static int place_of(OpType t) { for (int i = 0; i < ops.n; i++) if (ops.v[i]->type == t) return i; return -1; }
static void in_the_calendar(void) {
    mail_init(false);
    model_account(1, "me@post.example");
    Calendar *c = model_calendar(1, "home");
    c->is_default = true;
    // From this day on: the old series ends and a new one begins. The first alone would lose every day that follows
    const i64 begin = time_parse_iso("2031-03-03T10:00:00Z");
    CalEvent e = {.title = "Weekly", .start = begin, .end = begin + 3600, .zone = "UTC", .rrule = "FREQ=WEEKLY", .calendar = c->id};
    const int id = event_save(&e, 0, 0);
    ops_clear();
    CalEvent *later = event_copy(event_get(id));
    later->start = begin + 14 * 86400 + 3600, later->end = later->start + 3600;
    in_one = 0;
    CHECK(event_save(later, 2, begin + 14 * 86400) != id && ops.n == 2 && in_one == 2);
    event_free(later);
    ops_clear();
    // An answer to an invitation: the letter goes before the calendar says that it was given
    CalEvent asked = {.title = "Asked", .uid = "asked-1", .start = begin, .end = begin + 3600, .zone = "UTC", .calendar = c->id};
    vec_push(&asked.guests, ((Guest){.name = "Ana", .email = "ana@post.example", .organizer = true, .status = 1}));
    vec_push(&asked.guests, ((Guest){.name = "Me", .email = "me@post.example"}));
    const int in = event_save(&asked, 0, 0);
    vec_free(&asked.guests);
    ops_clear();
    CHECK(event_answer(in, 1, NULL) && place_of(OP_SEND) >= 0 && place_of(OP_ANSWER) > place_of(OP_SEND));
    mail_shutdown(); ops_clear();
}
static void not_read_yet(void) { // the keyring opens, and the copies of open letters are read before the outbox is
    mail_init(false);
    CHECK(!mail_read());
    shut = true;
    CHECK(mail_locked() && !mail_read());
    lost_key = true;
    CHECK(mail_read()); // nothing will come
    lost_key = shut = false;
    model_kept_again();
    CHECK(mail_read());
    mail_shutdown(); ops_clear();
}
// The power took the order to take a letter back, and left what was written before and after it. Then the letter must not go: nobody else would stop it. The note may be
// that of the later version by now, and stays as it is
static void order_lost(void) {
    enum { TAKEN_BACK, SENT_SINCE, STILL_SHOWN, ON_ITS_WAY, WAYS };
    for (int way = 0; way < WAYS; way++) {
        mail_init(false);
        model_account(1, "me@post.example");
        Draft d = {.account = 1, .subject = xstrdup("First version"), .html = xstrdup("<p>x</p>"), .rev = 3};
        addr_push(&d.to, NULL, "you@post.example");
        draft_name(&d);
        const int temp = (mail_send(&d, 30), op_last(OP_SEND)->temp);
        if (way == STILL_SHOWN) { Draft b; CHECK(mail_unsend(outbox_at(0).id, &b)); draft_free(&b); }
        keep_now();
        char *disk = way == STILL_SHOWN ? engine_load_blob("outbox") : xstrdup("[]"), key[40];
        const char *note = way == TAKEN_BACK ? "1 -1 0 3 0" : "1 6 0 6 0";
        snprintf(key, sizeof key, "op-posted/%s", d.letter);
        afresh(disk);
        free(disk);
        engine_save_blob(key, note);
        taken_back = way == ON_ITS_WAY ? TAKEN_TOO_LATE : TAKEN;
        model_outgoing(1, temp, &d, clock_now(), 0, NULL, NULL);
        taken_back = TAKEN;
        char *is = engine_load_blob(key);
        SAME(is, note);
        free(is);
        if (way == ON_ITS_WAY) CHECK(outbox_count() == 1 && !op_last(OP_UNSEND)); // it can only be shown
        else CHECK(op_last(OP_UNSEND) && op_last(OP_UNSEND)->temp == temp && outbox_count() == (way == STILL_SHOWN));
        draft_free(&d);
        mail_shutdown(); ops_clear();
        for (int i = 0; i < kept_keys.n; i++) { free(kept_keys.v[i]); free(kept_json.v[i]); }
        kept_keys.n = kept_json.n = 0;
    }
}
// Taken back in doubt, and the program is killed before the outbox has that; then "Let it be". An old copy of it that a power cut brings back does not open beside the one in Sent. One that
// was written on since does (1107)
static void let_be_and_back(void) {
    mail_init(false);
    model_account(1, "me@post.example");
    Draft d = {.account = 1, .subject = xstrdup("Let be"), .html = xstrdup("<p>x</p>"), .rev = 3}, copy = {0}, back;
    addr_push(&d.to, NULL, "you@post.example");
    draft_name(&d);
    draft_copy(&copy, &d);
    const int id = mail_send(&d, 0);
    model_sent(op_last(OP_SEND)->temp, SENT_DOUBT, "Why.");
    keep_now();
    char *disk = engine_load_blob("outbox");
    CHECK(mail_unsend(id, &back));
    draft_free(&back);
    afresh(disk);
    free(disk);
    CHECK(outbox_count() == 1 && outbox_at(0).doubt);
    outbox_let_be(outbox_at(0).id);
    const Op *o = op_last(OP_FILED);
    CHECK(o);
    if (o) model_sent(o->temp, SENT_YES, NULL);
    keep_now();
    disk = engine_load_blob("outbox");
    afresh(disk);
    free(disk);
    CHECK(!outbox_count() && mail_posted(&copy));
    copy.rev = 4;
    CHECK(!mail_posted(&copy));
    draft_free(&d); draft_free(&copy);
    kept_none();
}
// A copy that opens although the letter was sent, for only the copy had its files: the person believes that it has gone, and is told. Not when he has taken it back himself, nor when it
// is in doubt, which is said by itself, nor of a version that he has written since (778)
static void opens_unsent(void) {
    enum { WAITS, REFUSED, DOUBT, UNDONE, NEWER, OLDER, NOT_THERE, WAYS };
    static const int SAYS[] = {1, 1, 0, 0, -1, 1, -1};
    for (int way = 0; way < WAYS; way++) {
        mail_init(false);
        model_account(1, "me@post.example");
        Draft d = {.account = 1, .subject = xstrdup("Opens"), .html = xstrdup("<p>x</p>"), .rev = 3}, copy = {0}, back;
        addr_push(&d.to, NULL, "you@post.example");
        draft_name(&d);
        draft_copy(&copy, &d);
        copy.rev = way == NEWER ? 4 : way == OLDER ? 2 : 3;
        CHECK(mail_unsent(&copy) == -1);
        const int id = way == NOT_THERE ? 0 : mail_send(&d, 30);
        if (way == REFUSED || way == DOUBT) model_sent(op_last(OP_SEND)->temp, way == DOUBT ? SENT_DOUBT : SENT_NO, "Why.");
        if (way == UNDONE) { CHECK(mail_unsend(id, &back)); draft_free(&back); }
        keep_now();
        char *disk = engine_load_blob("outbox");
        afresh(disk);
        free(disk);
        CHECK(mail_unsent(&copy) == SAYS[way] || (printf("    way %d: %d\n", way, mail_unsent(&copy)), false));
        // It has been opened, and the disk was too full for a new copy: at the start after that the outbox knows nothing of it any more. That it was taken back is still true (893)
        if (way == UNDONE) { // and when the program had done it, for the open letter had more in it: he has taken nothing back, and is not told so
            CHECK(str_starts(outbox_at(0).error, "You took this letter back"));
            disk = engine_load_blob("outbox");
            const char *at = strstr(disk, "\"undone\":true");
            Buf its = {0};
            CHECK(at);
            if (at) buf_add(&its, disk, (size_t)(at - disk)), buf_str(&its, "\"itself\":true,"), buf_str(&its, at), afresh(its.p);
            CHECK(outbox_count() == 1 && str_starts(outbox_at(0).error, "Fosta closed before this letter was ready to go"));
            buf_free(&its);
            if (at) afresh(disk);
            free(disk);
            CHECK(!mail_posted(&copy) && !outbox_count() && mail_unsent(&copy) == 0);
            copy.rev++;
            CHECK(mail_unsent(&copy) == -1); // written since, and sent again: of that nobody knows
        }
        draft_free(&d); draft_free(&copy);
        kept_none();
    }
}
// After a start the composer's copies are read late, for the disk is slow. What was taken back stands in the outbox meanwhile, and nothing can be done with it there: sent again it would go, and then open as well
static void copies_late(void) {
    for (int doubt = 0; doubt < 2; doubt++) {
        mail_init(false);
        model_account(1, "me@post.example");
        Draft d = {.account = 1, .subject = xstrdup("Late"), .html = xstrdup("<p>x</p>"), .rev = 3}, back = {0};
        addr_push(&d.to, NULL, "you@post.example");
        draft_name(&d);
        const int id = mail_send(&d, 30);
        if (doubt) model_sent(op_last(OP_SEND)->temp, SENT_DOUBT, "Why.");
        CHECK(mail_unsend(id, &back));
        draft_free(&back);
        keep_now();
        char *disk = engine_load_blob("outbox");
        afresh(disk);
        free(disk);
        outbox_copies_wait("The disk is slow. The letter opens in a moment.");
        const int it = outbox_at(0).id, was = ops.n;
        CHECK(outbox_count() == 1 && outbox_at(0).state == 2 && outbox_at(0).rests && !outbox_at(0).again);
        outbox_retry(it); outbox_let_be(it);
        CHECK(ops.n == was && outbox_count() == 1 && outbox_at(0).state == 2);
        CHECK(!mail_unsend(it, &back) && str_starts(mail_unsend_why(), "The disk is slow") && outbox_count() == 1);
        outbox_copies_wait("Your keyring is locked. Unfinished letters come back when it is open.");
        CHECK(!mail_unsend(it, &back) && str_starts(mail_unsend_why(), "Your keyring is locked"));
        outbox_copies_wait(NULL); // there was none of this letter: now it can be
        CHECK(outbox_count() == 1 && !outbox_at(0).rests && outbox_at(0).again);
        CHECK(mail_unsend(it, &back) && !outbox_count());
        draft_free(&back); draft_free(&d);
        kept_none();
    }
}
// He takes it back, and the program is killed when the outbox has that and the note does not have it yet. The open letter comes back, and at the start after that as well: nobody else has it
static void note_lags(void) {
    for (int doubt = 0; doubt < 2; doubt++) {
        mail_init(false);
        model_account(1, "me@post.example");
        Draft d = {.account = 1, .subject = xstrdup("Lags"), .html = xstrdup("<p>x</p>"), .rev = 3}, copy = {0}, back;
        addr_push(&d.to, NULL, "you@post.example");
        draft_name(&d);
        draft_copy(&copy, &d);
        const int id = mail_send(&d, 30);
        char key[60];
        snprintf(key, sizeof key, "op-posted/%s", d.letter);
        char *sent = engine_load_blob(key);
        CHECK(sent);
        if (doubt) model_sent(op_last(OP_SEND)->temp, SENT_DOUBT, "Why.");
        CHECK(mail_unsend(id, &back));
        draft_free(&back);
        keep_now();
        char *disk = engine_load_blob("outbox");
        engine_save_blob(key, sent);
        for (int start = 0; start < 3; start++) {
            afresh(disk);
            CHECK(!mail_posted(&copy) || (printf("    doubt %d, start %d\n", doubt, start), false));
            keep_now();
            free(disk), disk = engine_load_blob("outbox");
        }
        free(disk), free(sent);
        draft_free(&d); draft_free(&copy);
        kept_none();
    }
}
// Of a letter there is one: which of the outbox and a copy that the composer left counts, whenever the end came (513, 514, 519)
static void one_letter(void) {
    mail_init(false);
    model_account(1, "me@post.example");
    Draft d = {.account = 1, .subject = xstrdup("Once"), .html = xstrdup("<p>words</p>"), .rev = 3}, copy = {0}, back;
    addr_push(&d.to, NULL, "you@post.example");
    draft_name(&d);
    CHECK(strlen(d.letter) == 16);
    draft_copy(&copy, &d);
    CHECK(str_eq(copy.letter, d.letter) && copy.rev == 3 && !mail_posted(&copy) && !mail_outbox_has(d.letter));
    // It waits: an old copy of it is no letter. One that has more is: then it is not sent as it was
    int temp = (mail_send(&d, 30), op_last(OP_SEND)->temp);
    CHECK(mail_posted(&copy) && mail_outbox_has(d.letter) && outbox_count() == 1);
    copy.rev = 2;
    CHECK(mail_posted(&copy) && outbox_count() == 1);
    copy.rev = 4;
    CHECK(!mail_posted(&copy) && !outbox_count() && op_last(OP_UNSEND) && op_last(OP_UNSEND)->temp == temp);
    copy.rev = 3;
    CHECK(!mail_posted(&copy)); // taken back
    afresh(NULL);
    model_outgoing(1, temp, &d, clock_now(), 0, NULL, NULL); // the order, before that it is taken back has been read: it does not show itself
    CHECK(!outbox_count() && !mail_posted(&copy));
    // Sent, and it has gone while nobody looked: nothing but the note says so
    mail_send(&d, 0);
    afresh("[]");
    CHECK(!outbox_count() && mail_posted(&copy));
    copy.rev = 4;
    CHECK(!mail_posted(&copy));
    // In doubt, and its file is nowhere but in the copy, for the disk was full: it opens again, and that nobody knows is said, for the outbox has nothing of it any more (623)
    {
        Draft f = {.account = 1, .subject = xstrdup("With a file"), .html = xstrdup("<p>words</p>"), .rev = 3}, there = {0};
        addr_push(&f.to, NULL, "you@post.example");
        draft_name(&f);
        OutFile one = {.name = xstrdup("a.txt"), .size = 5};
        buf_str(&one.data, "bytes");
        vec_push(&f.files, one);
        draft_copy(&there, &f);
        mail_send(&f, 0);
        CHECK(outbox_count() == 1);
        set_str(&account_get(1)->error, NULL);
        model_sent(op_last(OP_SEND)->temp, SENT_DOUBT, "Nobody knows.");
        CHECK(outbox_count() == 1 && outbox_at(0).doubt && !account_get(1)->error);
        CHECK(!mail_posted(&there) && !outbox_count());
        CHECK(account_get(1)->error && strstr(account_get(1)->error, "cannot tell whether it arrived"));
        draft_free(&f); draft_free(&there);
    }
    // Taken back, and the end: the outbox has it. Encrypt gave the copy another mark
    for (int newer = 0; newer < 2; newer++) {
        mail_send(&d, 30);
        CHECK(mail_unsend(outbox_at(0).id, &back));
        draft_free(&back);
        char *disk = engine_load_blob("outbox");
        afresh(disk);
        CHECK(outbox_count() == 1 && outbox_at(0).state == 2);
        afresh(NULL); // and once more: it is still one that was taken back
        CHECK(outbox_count() == 1 && outbox_at(0).state == 2);
        set_str(&copy.mark, "0123456789abcdef01234567");
        copy.rev = newer ? 4 : 2;
        CHECK(mail_posted(&copy) == !newer && outbox_count() == !newer);
        // Sent once more, and the end again: what was taken back is no letter any more
        if (!newer) {
            d.rev = 4;
            model_outgoing(1, temp + 50, &d, clock_now(), 0, NULL, NULL);
            CHECK(outbox_count() == 1); // the note says that it was taken back
            char key[40];
            snprintf(key, sizeof key, "op-posted/%s", d.letter);
            engine_save_blob(key, "1 4 0");
            model_outgoing(1, temp + 50, &d, clock_now(), 0, NULL, NULL);
            CHECK(outbox_count() == 1 && outbox_at(0).state != 2);
            // And from the outbox itself: then it has been sent again, and an old copy is none
            afresh(disk);
            engine_save_blob(key, "1 -1 0");
            outbox_retry(outbox_at(0).id);
            copy.rev = 3;
            CHECK(mail_posted(&copy) && outbox_count() == 1);
            afresh("[]");
            d.rev = 3;
        }
        free(disk);
    }
    mail_shutdown();
    ops_clear();
    draft_free(&d); draft_free(&copy);
    for (int i = 0; i < kept_keys.n; i++) { free(kept_keys.v[i]); free(kept_json.v[i]); }
    kept_keys.n = kept_json.n = 0;
}
// In doubt, sent again, and that try is refused before anything leaves: the first one may have arrived all the same, and it says so, with the new reason
static void refused_after_doubt(void) {
    static const char *const whys[] = {"The attachment a.pdf is no longer there.", "It did not go to x: no such address", "It is too large", "This letter was to be signed", "Two days over", NULL};
    for (int k = 0; k < COUNT(whys); k++) {
        mail_init(false);
        model_account(1, "me@post.example");
        Draft d = {.account = 1, .subject = xstrdup("Again"), .html = xstrdup("<p>words</p>"), .encrypt = k == 3, .sealed = k == 3 ? xstrdup("finished") : NULL}, back;
        addr_push(&d.to, NULL, "you@post.example");
        draft_name(&d);
        // The first try is refused: nothing else is known of it, and it cannot be let be
        int id = mail_send(&d, 0);
        model_sent(op_last(OP_SEND)->temp, SENT_NO, whys[k]);
        ops_clear();
        outbox_let_be(id);
        CHECK(outbox_at(0).state == 2 && !outbox_at(0).doubt && !op_last(OP_FILED) && !strstr(outbox_at(0).error, "earlier try"));
        outbox_retry(id);
        const int first = op_last(OP_SEND)->temp;
        model_sent(first, SENT_DOUBT, "nobody knows");
        CHECK(outbox_at(0).doubt && str_eq(outbox_at(0).error, "nobody knows"));
        for (int again = 0; again < 3; again++) {
            if (again == 2) { // the program was started anew in between
                char *disk = engine_load_blob("outbox");
                afresh(disk);
                free(disk);
            }
            outbox_retry(outbox_at(0).id);
            CHECK(!outbox_at(0).doubt && op_last(OP_SEND)->parent && atoi(op_last(OP_SEND)->parent) == first && outbox_knows(first));
            model_sent(op_last(OP_SEND)->temp, SENT_NO, whys[k]);
            const OutItem o = outbox_at(0);
            const char *e = o.error ? strstr(o.error, "An earlier try may have arrived") : NULL;
            CHECK(o.state == 2 && o.doubt && e && !strstr(e + 1, "An earlier try") && (!whys[k] || str_starts(o.error, whys[k])));
        }
        // Let be: into Sent. Or taken back: what is sent then is another try of its own
        if (k % 2) { outbox_let_be(outbox_at(0).id); CHECK(!outbox_count() && op_last(OP_FILED)); }
        else {
            CHECK(mail_unsend(outbox_at(0).id, &back) && !outbox_count());
            mail_have_again(mail_taken_back());
            mail_send(&back, 0);
            model_sent(op_last(OP_SEND)->temp, SENT_NO, whys[k]);
            CHECK(!outbox_at(0).doubt);
            draft_free(&back);
        }
        mail_shutdown();
        ops_clear();
        draft_free(&d);
        for (int i = 0; i < kept_keys.n; i++) { free(kept_keys.v[i]); free(kept_json.v[i]); }
        kept_keys.n = kept_json.n = 0;
    }
}
// Sent, taken back, sent and taken back again: both times it is the same letter with the same mark. The first composer had to wait for a full disk, and
// says that its time is over when the second one has only just begun (548)
static bool still_kept(const char *words) { keep_now(); char *s = engine_load_blob("outbox"); const bool is = s && strstr(s, words); free(s); return is; }
static void taken_back_twice(void) {
    mail_init(false);
    model_account(1, "me@post.example");
    Draft d = {.account = 1, .subject = xstrdup("Twice"), .html = xstrdup("<p>first words</p>"), .rev = 1}, back;
    addr_push(&d.to, NULL, "you@post.example");
    draft_name(&d);
    CHECK(mail_unsend(mail_send(&d, 30), &back) && still_kept("first words"));
    draft_free(&back);
    const int first = mail_taken_back();
    set_str(&d.html, "<p>second words</p>"), d.rev = 2;
    const int again = mail_send(&d, 30);
    CHECK(!still_kept("first words")); // it is sent again: that time is over
    CHECK(mail_unsend(again, &back) && mail_taken_back() != first && still_kept("second words"));
    mail_have_again(first);
    CHECK(still_kept("second words")); // nobody else has it
    mail_have_again(mail_taken_back());
    CHECK(!still_kept("second words"));
    mail_shutdown();
    ops_clear();
    draft_free(&d); draft_free(&back);
    for (int i = 0; i < kept_keys.n; i++) { free(kept_keys.v[i]); free(kept_json.v[i]); }
    kept_keys.n = kept_json.n = 0;
}
// Whatever decides where a letter goes is brought to the disk at once, and nobody has to ask for it (535)
static bool brought(void) { for (int i = 0; i < 500 && !to_disk; i++) usleep(2000); usleep(20000); return atomic_exchange(&to_disk, 0) > 0; }
static void at_once(void) {
    mail_init(false);
    model_account(1, "me@post.example");
    Draft d = {.account = 1, .subject = xstrdup("At once"), .html = xstrdup("<p>words</p>")}, back;
    addr_push(&d.to, NULL, "you@post.example");
    draft_name(&d);
    usleep(20000), to_disk = 0;
    int id = mail_send(&d, 30);
    CHECK(brought());
    CHECK(mail_unsend(id, &back) && brought()); // Undo, Take back
    mail_have_again(mail_taken_back());
    id = mail_send(&d, 0);
    CHECK(brought());
    model_sent(op_last(OP_SEND)->temp, SENT_DOUBT, "nobody knows");
    outbox_retry(id);
    CHECK(brought());
    model_sent(op_last(OP_SEND)->temp, SENT_DOUBT, "nobody knows");
    outbox_let_be(id);
    CHECK(brought());
    Email *open_ = model_email(1, "Open", "To");
    open_->flags = F_DRAFT, set_str(&open_->subject, "Open"), open_->body = BODY_READY;
    model_email_ready(open_, false);
    Draft e = {.account = 1, .draft_email = open_->id};
    CHECK(draft_take_back(&e) && op_last(OP_WITHDRAW) && brought()); // Encrypt switched on
    // That it was Encrypt goes in one record with the order: a power cut must not leave one of them (two-things.md)
    open_ = model_email(1, "Sealed", "To");
    open_->flags = F_DRAFT, set_str(&open_->subject, "Sealed"), open_->body = BODY_READY;
    model_email_ready(open_, false);
    Draft now_sealed = {.account = 1, .draft_email = open_->id, .encrypt = true, .mark = xstrdup("5ea1ed010123456789abcdef")};
    sealed_alone = 0;
    CHECK(draft_take_back(&now_sealed) && engine_was_sealed("5ea1ed010123456789abcdef") && !sealed_alone && str_eq(op_last(OP_WITHDRAW)->name, "5ea1ed010123456789abcdef") && brought());
    draft_free(&now_sealed);
    // A draft in a mailbox that somebody shares lies in his account, and its files go up to our own: they are stopped there (583)
    open_ = model_email(1, "Shared", "To");
    open_->flags = F_DRAFT, set_str(&open_->subject, "Shared"), open_->body = BODY_READY;
    model_email_ready(open_, false);
    Draft theirs = {.account = model_account(2, "work@post.example")->id, .draft_email = open_->id};
    vec_push(&theirs.files, ((OutFile){.name = xstrdup("a.txt"), .path = xstrdup("/etc/passwd"), .stamp = draft_stamp("/etc/passwd")}));
    draft_attach(&theirs, 0); // read by a thread, so it has not gone yet
    stopped_in = 0;
    CHECK(draft_take_back(&theirs) && op_last(OP_WITHDRAW)->account == 1 && stopped_in == theirs.account && brought());
    spin(0.1);
    CHECK(!theirs.files.v[0].blob);
    draft_free(&theirs);
    // One right after the other, while the thread is just about to end: none is forgotten. And when there is no thread to be had it is done all the same (545)
    int missed = 0;
    for (int i = 0; i < 400; i++) {
        draft_take_back_mark(NULL, 1, "0123456789abcdef01234567");
        usleep((unsigned)i % 60);
        to_disk = 0;
        draft_take_back_mark(NULL, 1, "0123456789abcdef01234568");
        for (int k = 0; k < 500 && !to_disk; k++) usleep(200);
        missed += !to_disk;
    }
    CHECK(!missed);
    usleep(20000);
    to_disk = 0;
    no_threads = true;
    draft_take_back_mark(NULL, 1, "0123456789abcdef01234567");
    CHECK(!to_disk && !mail_certain(mail_certain_when())); // no thread is to be had: the window does not wait for the disk in its place, and nothing is called certain
    no_threads = false;
    COMES(to_disk); // it begins as soon as there is one
    // Whoever asks is told when what was done before is there for certain: not while the disk hangs, nor when it takes nothing, and then it is tried again
    disk_hangs = true;
    u64 when = mail_certain_when();
    for (int k = 0; k < 20; k++) { usleep(2000); CHECK(!mail_certain(when)); }
    const u64 later = mail_certain_when();
    no_room_now = true;
    disk_hangs = false;
    for (int k = 0; k < 500 && !mail_certain(later); k++) usleep(2000);
    CHECK(mail_certain(when) < 0 && mail_certain(later) < 0);
    no_room_now = false;
    for (int k = 0; k < 500 && mail_certain(later) != 1; k++) usleep(2000);
    CHECK(mail_certain(when) == 1 && mail_certain(later) == 1);
    usleep(20000), to_disk = 0;
    draft_free(&d); draft_free(&back); draft_free(&e);
    mail_shutdown();
    ops_clear();
    for (int i = 0; i < kept_keys.n; i++) { free(kept_keys.v[i]); free(kept_json.v[i]); }
    kept_keys.n = kept_json.n = 0;
}
// What is taken back has its files, also when they are gone where they were (524)
static void files_with_it(void) {
    mail_init(false);
    model_account(1, "me@post.example");
    char here[] = "/tmp/fosta-model-XXXXXX";
    int fd = mkstemp(here);
    Draft d = {.account = 1, .subject = xstrdup("With files"), .html = xstrdup("<p>words</p>"), .encrypt = true, .rev = 7}, back;
    addr_push(&d.to, NULL, "you@post.example");
    draft_name(&d);
    vec_push(&d.files, ((OutFile){.name = xstrdup("here"), .path = xstrdup(here), .size = 3, .progress = 1}));
    vec_push(&d.files, ((OutFile){.name = xstrdup("gone"), .path = xstrdup("/tmp/fosta-model-none/x"), .size = 5, .progress = 1}));
    vec_push(&d.files, ((OutFile){.name = xstrdup("empty"), .path = xstrdup("/tmp/fosta-model-none/y"), .progress = 1}));
    char name[80];
    snprintf(name, sizeof name, "#kept/back/%s/7/1", d.letter);
    CHECK(mail_unsend(mail_send(&d, 30), &back) && back.files.n == 3);
    CHECK(str_eq(back.files.v[0].path, here) && !back.files.v[0].blob);
    CHECK(!back.files.v[1].path && str_eq(back.files.v[1].blob, name) && back.files.v[1].blob_in == 1 && back.files.v[2].path && !back.files.v[2].blob);
    // Of a letter with Sign or Encrypt also one that had gone up with the open draft: that is gone by now. Of any other the server has it
    for (int k = 0; k < 3; k++) {
        Draft had = {0}, is;
        draft_copy(&had, &d);
        had.encrypt = k == 1, had.sign = k == 2;
        set_str(&had.files.v[1].blob, "old");
        CHECK(mail_unsend(mail_send(&had, 30), &is) && !is.files.v[1].path && str_eq(is.files.v[1].blob, k ? name : "old"));
        draft_free(&had), draft_free(&is);
    }
    // The copy that the composer had when it was sent has the paths only. One of another version keeps them: its files may be others
    for (int other = 0; other < 2; other++) {
        Draft copy = {0};
        draft_copy(&copy, &d);
        copy.rev += other;
        mail_files_back(&copy);
        CHECK(str_eq(copy.files.v[0].path, here) && !copy.files.v[0].blob && (other ? copy.files.v[1].path && !copy.files.v[1].blob : !copy.files.v[1].path && str_eq(copy.files.v[1].blob, name)));
        draft_free(&copy);
    }
    // Nobody wants it any more; it has arrived; or it has not, and then it can still be taken back
    snprintf(name, sizeof name, "%s 7 3", d.letter);
    *back_gone_ = 0;
    mail_back_gone(d.letter);
    CHECK(str_eq(back_gone_, name));
    *back_gone_ = 0;
    mail_back_gone(d.letter);
    CHECK(str_ends(back_gone_, " 0 0")); // whatever else there is of it: also of one that was never sent
    { // and not while another letter that goes has one of its files there: an older copy of it that was sent as a letter of its own
        Draft older = {.account = d.account, .letter = "feedfeedfeedfeed"};
        set_str(&older.subject, "Older");
        vec_push(&older.to, ((Addr){.email = xstrdup("beka@example.org")}));
        vec_push(&older.files, ((OutFile){.name = xstrdup("a.txt"), .size = 3, .blob_in = d.account, .progress = 1}));
        Buf its = {0};
        buf_fmt(&its, "#kept/back/%s/0/sAB", d.letter), older.files.v[0].blob = its.p;
        CHECK(draft_has_copies(&older, d.letter) && draft_has_copies(&older, older.letter) && !draft_has_copies(&older, "") && !draft_has_copies(&older, "feed"));
        *back_gone_ = 0;
        const int sent = mail_send(&older, 30);
        mail_back_gone(d.letter);
        CHECK(!*back_gone_ && outbox_count() == 1);
        Draft again = {0};
        CHECK(mail_unsend(sent, &again));
        draft_free(&again), draft_free(&older);
    }
    { // It has arrived, and the disk is slow, or takes nothing: what there is of its files stays until the outbox is certain not to name it. A power cut would bring the letter back, and without them
        for (int way = 0; way < 2; way++) {
            disk_through();
            *back_gone_ = 0;
            mail_send(&d, 0);
            (way ? &no_room_now : &disk_hangs)[0] = true;
            model_sent(op_last(OP_SEND)->temp, SENT_YES, NULL);
            disk_through();
            CHECK(!*back_gone_ && !outbox_count());
            disk_hangs = no_room_now = false;
            for (int i = 0; i < 100 && !*back_gone_; i++) disk_through();
            CHECK(str_eq(back_gone_, name));
        }
    }
    *back_gone_ = 0;
    mail_send(&d, 0);
    mail_back_gone(d.letter);
    model_sent(op_last(OP_SEND)->temp, SENT_DOUBT, "nobody knows");
    CHECK(!*back_gone_ && outbox_at(0).state == 2);
    outbox_retry(outbox_at(0).id);
    model_sent(op_last(OP_SEND)->temp, SENT_YES, NULL);
    disk_through();
    CHECK(str_eq(back_gone_, name) && !outbox_count());
    close(fd), unlink(here);
    draft_free(&d); draft_free(&back);
    mail_shutdown();
    ops_clear();
    for (int i = 0; i < kept_keys.n; i++) { free(kept_keys.v[i]); free(kept_json.v[i]); }
    kept_keys.n = kept_json.n = 0;
}
// Let be, and then moved, deleted and taken back before the server has it (317)
static Email *lies(const char *jid, const char *mid, i64 size, int box) { // the server tells of a letter
    Email *e = model_email(1, jid, jid);
    set_str(&e->message_id, mid);
    e->size = size; e->date = clock_now(); e->flags = F_SEEN; e->boxes.n = 0; vec_push(&e->boxes, box);
    model_email_ready(e, false);
    return e;
}
static int moved_ops(const char *jid, const char *into) { // how often this letter was sent there
    int n = 0;
    for (int i = 0; i < ops.n; i++) for (int k = 0; ops.v[i]->type == OP_BOXES && k < ops.v[i]->n; k++) n += str_eq(ops.v[i]->jids[k], jid) && ops.v[i]->n_add == 1 && str_eq(ops.v[i]->add[0], into);
    return n;
}
static void brought_back(void) { // imported letters are taken back: they and nothing else, whatever their ids are by then (425)
    mail_init(false);
    model_account(1, "me@post.example");
    const int in = real_box("Mb1", "Inbox", ROLE_INBOX), trash = real_box("Mb3", "Trash", ROLE_TRASH);
    char path[] = "/tmp/fosta-import-XXXXXX", err[256] = "", said[200];
    const int fd = mkstemp(path);
    static const char LETTER[] = "From: a@x.example\r\nSubject: Old\r\nmessage-id:\r\n <one@x.example>\r\n\r\nWords\r\n";
    const i64 size = sizeof LETTER - 1;
    CHECK(fd >= 0 && write(fd, LETTER, (size_t)size) == size);
    close(fd);
    const int old = real_box("Mb5", "Old", ROLE_NONE), mine = lies("M0", "one@x.example", size, old)->id; // the same letter, here for long, elsewhere
    import_hold = true, up.n = up_queue = 0;
    // It arrived, and the person takes it back
    CHECK(mail_import(path, in, err) && mail_imported() == 1); SAME(act_last(), "Imported 1 letter into Inbox");
    import_later("M1", NULL, up.v[0]);
    const Email *e = lies("M1", "one@x.example", size, in);
    ops_clear();
    CHECK(act_undo(said, sizeof said) && email_in(e, trash) && !email_in(e, in) && ops.n == 1 && moved_ops("M1", "Mb3") == 1 && email_in(email_get(mine), old));
    ops_clear();
    CHECK(act_redo(said, sizeof said) && email_in(e, in) && !email_in(e, trash) && moved_ops("M1", "Mb1") == 1);
    ops_clear();
    // Its conversation was joined with another one: the server has given it a new id, and the one from before stays out of it
    e = lies("M7", "one@x.example", size, in);
    model_email_gone(1, "M1");
    CHECK(act_undo(said, sizeof said) && email_in(e, trash) && ops.n == 1 && moved_ops("M7", "Mb3") == 1 && email_in(email_get(mine), old));
    // The same a moment after it was taken back: what was asked of the old id came to nothing
    CHECK(act_redo(said, sizeof said) && act_undo(said, sizeof said));
    ops_clear();
    e = lies("M8", "one@x.example", size, in);
    const int other = lies("M9", "one@x.example", size + 400, in)->id; // it came by another way, with other headers
    model_email_gone(1, "M7");
    spin(1);
    CHECK(email_in(e, trash) && moved_ops("M8", "Mb3") == 1 && email_in(email_get(other), in) && email_in(email_get(mine), old));
    // It has come under its new id already, and the old one is taken away only after it was taken back
    up.n = 0;
    CHECK(mail_import(path, in, err));
    import_later("M10", NULL, up.v[0]);
    lies("M10", "one@x.example", size, in);
    e = lies("M11", "one@x.example", size, in);
    CHECK(act_undo(said, sizeof said));
    model_email_gone(1, "M10");
    spin(1);
    CHECK(email_in(e, trash) && moved_ops("M11", "Mb3") == 1 && email_in(email_get(mine), old));
    // Imported anew, it stays, also when the server gives this one another id: what was taken back before has nothing to do with it
    up.n = 0;
    CHECK(mail_import(path, in, err));
    import_later("M12", NULL, up.v[0]);
    lies("M12", "one@x.example", size, in);
    e = lies("M13", "one@x.example", size, in);
    spin(.5);
    model_email_gone(1, "M12");
    spin(1.2);
    CHECK(email_in(e, in) && act_undo(said, sizeof said) && email_in(e, trash));
    // Joined at once: the id that the server gave us never comes
    up.n = 0;
    CHECK(mail_import(path, in, err));
    import_later("M30", NULL, up.v[0]);
    ops_clear();
    CHECK(act_undo(said, sizeof said) && moved_ops("M30", "Mb3") == 1);
    e = lies("M31", "one@x.example", size, in);
    spin(4);
    CHECK(email_in(e, trash) && moved_ops("M31", "Mb3") == 1);
    // The trash is emptied, and then the same letter is imported on another computer: that one is not ours (504)
    model_email_gone(1, "M31");
    e = lies("M50", "one@x.example", size, in);
    spin(3);
    CHECK(email_in(e, in) && !moved_ops("M50", "Mb3"));
    model_email_gone(1, "M50"); // else it would be there already
    // One that the server did not take was never there, and one without a Message-ID is known by nothing but its id
    static const char BARE[] = "From: scan@x.example\r\nSubject: Scan 0017\r\n\r\nWords\r\n";
    for (int part = 0; part < 3; part++) { // 0: refused, no Message-ID; 1: refused, with one; 2: it came, no Message-ID, and has gone
        CHECK(write_file(path, part == 1 ? LETTER : BARE, part == 1 ? sizeof LETTER - 1 : sizeof BARE - 1, 0600));
        up.n = 0;
        CHECK(mail_import(path, in, err));
        import_later(part == 2 ? "M61" : NULL, part == 2 ? NULL : "too many letters of late", up.v[0]);
        if (part == 2) lies("M61", NULL, sizeof BARE - 1, in);
        char jid[8];
        snprintf(jid, sizeof jid, "M7%d", part);
        e = lies(jid, part == 1 ? "one@x.example" : NULL, part == 1 ? size : (i64)sizeof BARE - 1, in);
        if (part == 2) model_email_gone(1, "M61");
        ops_clear();
        CHECK(act_undo(said, sizeof said));
        spin(3);
        CHECK((email_in(e, in) && !ops.n) || (printf("    part %d: %d ops\n", part, ops.n), false));
        model_email_gone(1, jid);
    }
    CHECK(write_file(path, LETTER, (size_t)size, 0600));
    // Taken back while it is on its way: it goes to the trash as soon as it is there
    up.n = 0;
    CHECK(mail_import(path, in, err));
    ops_clear(), up_queue = 1;
    CHECK(account_waiting(1) == 1 && act_undo(said, sizeof said) && !ops.n);
    import_later("M20", NULL, up.v[0]);
    CHECK(ops.n == 1 && moved_ops("M20", "Mb3") == 1);
    ops_clear();
    CHECK(!account_waiting(1));
    // Before it set out: it never goes up, and there is nothing to do again
    up.n = up_queue = 0;
    CHECK(mail_import(path, in, err));
    ops_clear();
    CHECK(act_undo(said, sizeof said) && !up.n && !ops.n && !account_waiting(1));
    const char *before = act_last();
    CHECK(!act_redo(said, sizeof said) && act_last() == before);
    // In a mailbox whose owner keeps his trash to himself it cannot be taken back, and that is known beforehand
    model_account(3, "team@post.example")->parent = 1;
    Mailbox *look = box_new(0, 3, "Mb9");
    look->may_remove = look->may_add = true;
    up.n = 0;
    CHECK(mail_import(path, look->id, err));
    MayNot no = {0};
    CHECK(act_stuck(&no) && no.why == MAY_NOWHERE && no.role == ROLE_TRASH);
    import_hold = false, up.n = 0;
    unlink(path);
    mail_shutdown();
    ops_clear();
}
// ── mbox: 742 to 744, 749, 750, and 733, 734 as far as the model goes ──
static char mbox_path[] = "/tmp/fosta-mbox-XXXXXX";
static bool mbox_in(const char *p, size_t n, int box) { // and all of it is there
    char err[256] = "";
    if (!strchr(mbox_path, '1') && str_ends(mbox_path, "XXXXXX")) close(mkstemp(mbox_path));
    const bool ok = write_file(mbox_path, p, n, 0600) && mail_import(mbox_path, box, err);
    COMES(imports_done());
    spin(.3);
    return ok;
}
static const char *mbox_said(void) { static char t[600]; const char *s = mail_imports_over(); snprintf(t, sizeof t, "%s", s ? s : ""); return t; }
#define LET(k, more, body) "From: a@x.example\nSubject: s" #k "\nMessage-ID: <mb" #k "@x.example>\n" more "\n" body
static void mbox_marks(void) {
    static const struct { const char *text; int n; const char *body, *said; u32 flags; } M_[] = {
        {"From a@x.example Thu Jan  1 00:00:00 2026\n" LET(1, "", "Hello,\n\nFrom Tuesday on we are away.\nBring: bread\nlast words\n") "\nFrom b@x.example Thu Jan  1 00:00:00 2026\n" LET(2, "", "hi\n"), 2, "Hello,\n\nFrom Tuesday on we are away.\nBring: bread\nlast words\n", "", F_SEEN},
        {"From a@x.example Thu Jan  1 00:00:00 2026\n" LET(3, "", "one\n") "From b@x.example Thu Jan  1 00:00:00 2026\n" LET(4, "", "two\n"), 2, "one\n", "", F_SEEN},
        {"\r\n\nFrom a@x.example Thu Jan  1 00:00:00 2026\n" LET(5, "", "one\n") "\nFrom b@x.example Thu Jan  1 00:00:00 2026\n" LET(6, "", "two\n"), 2, "one\n", "", F_SEEN},
        {"From - Thu Jan  1 00:00:00 2026\n" LET(7, "X-Mozilla-Status: 0004\nX-Mozilla-Status2: 00000000\n", "one\n") "\nFrom - Thu Jan  1 00:00:00 2026\n" LET(8, "X-Mozilla-Status: 0009\n", "gone\n") "\n", 1, "one\n", "Imported 1 letter into House. 1 that was deleted in Thunderbird was left out.", F_STAR},
        {"From a@x.example Thu Jan  1 00:00:00 2026\n" LET(9, "Status: O\nX-Status: AF\n", "one\n"), 1, "one\n", "", F_STAR | F_ANSWERED},
        {"From 1234@xxx Thu Jan 01 10:20:30 +0000 2026\n" LET(10, "X-Gmail-Labels: Inbox,Unread,Starred\n", "one\n"), 1, "one\n", "", F_STAR},
        {"From a@x.example Thu Jan  1 00:00:00 2026\n" LET(11, "Content-Length: 74\n", "one\n\nFrom c@x.example Thu Jan  1 00:00:00 2026\nSubject: a letter in it\n\nx\n") "\nFrom b@x.example Thu Jan  1 00:00:00 2026\n" LET(12, "Content-Length: 9999\n", "two\n"), 2, "one\n\nFrom c@x.example Thu Jan  1 00:00:00 2026\nSubject: a letter in it\n\nx\n", "", F_SEEN},
        {"From a@x.example nobody knows when\n" LET(13, "", "one\n") "\nFrom b@x.example nobody knows when\n" LET(14, "", "two\n"), 2, "one\n", "", F_SEEN},
        {"From a@x.example Thu Jan  1 00:00:00 2026\n" LET(15, "", "one\n") "\nFrom a@x.example Thu Jan  1 00:00:00 2026\n" LET(15, "", "one\n"), 1, "one\n", "Imported 1 letter into House. 1 was twice in the file.", F_SEEN}};
    for (int i = 0; i < COUNT(M_); i++) {
        mail_init(true);
        const int house = box_by(1, "House"), n = m.n_em, total = box_get(house)->total;
        CHECK(mbox_in(M_[i].text, strlen(M_[i].text), house));
        CHECK((m.n_em == n + M_[i].n && box_get(house)->total == total + M_[i].n) || (printf("    mbox %d: %d letters\n", i, m.n_em - n), false));
        Buf b = {0};
        demo_source_write(m.em[n], &b);
        const char *body = b.p ? strstr(b.p, "\n\n") : NULL;
        checks++;
        if (!body || strcmp(body + 2, M_[i].body)) bad++, printf("    mbox %d: %s\n", i, b.p);
        buf_free(&b);
        CHECK((m.em[n]->flags & (F_SEEN | F_STAR | F_ANSWERED)) == M_[i].flags || (printf("    mbox %d: %x\n", i, m.em[n]->flags), false));
        CHECK(m.em[n]->date == (i == 5 ? 1767262830 : i == 7 ? m.em[n]->date : 1767225600) || (printf("    mbox %d: %lld\n", i, (long long)m.em[n]->date), false));
        SAME(mbox_said(), M_[i].said);
        mail_shutdown();
    }
}
static int box_have_(int box) { int n = 0; for (int i = 1; i < m.n_em; i++) n += email_live(i) && email_in(m.em[i], box); return n; }
static void mbox_there(void) { // what the server hears of it, and what is said when it does not take all
    static const char TWO[] = "From a@x.example Thu Jan  1 00:00:00 2015\n" LET(1, "Status: O\n", "one\n") "\nFrom a@x.example Thu Jan  1 00:00:00 2015\n" LET(2, "", "two\n");
    char said[200];
    mail_init(false);
    model_account(1, "me@post.example")->state = ACC_OK;
    const int in = real_box("Mb1", "Inbox", ROLE_INBOX);
    real_box("Mb3", "Trash", ROLE_TRASH);
    char err[256] = "";
    CHECK(write_file(mbox_path, TWO, sizeof TWO - 1, 0600));
    import_hold = true, up.n = up_queue = 0;
    CHECK(mail_import(mbox_path, in, err) && up.n == 2 && import_as.flags == F_SEEN && import_as.date == 1420070400 && !import_as.look);
    SAME(act_last(), "Imported 2 letters into Inbox");
    import_later("N1", NULL, up.v[0]), import_later(NULL, "It is too large.", up.v[1]);
    spin(.5);
    SAME(account_get(1)->error, "1 of 2 letters were imported into Inbox. It is too large.");
    SAME(act_last(), "Imported 1 letter into Inbox");
    lies("N1", "mb1@x.example", (i64)(strstr(TWO, "\nFrom a@") - strchr(TWO, '\n') - 1), in);
    // Again: the first is there, the second is tried once more
    up.n = 0;
    CHECK(mail_import(mbox_path, in, err) && up.n == 1 && mail_imported() == 1 && str_eq(email_get(mail_import_there())->jid, "N1"));
    CHECK(mail_import(mbox_path, in, err) && up.n == 1 && !mail_imported()); // and once more before the server has the second (789)
    spin(.5);
    SAME(mbox_said(), "There were no new letters. 1 was there already. 1 is on its way already.");
    import_later("N2", NULL, up.v[0]);
    spin(.5);
    SAME(mbox_said(), "Imported 1 letter into Inbox. 1 was there already.");
    // None of them came: there is nothing to take back
    while (act_undo(said, sizeof said)) {}
    static const char THREE[] = LET(3, "", "three\n");
    CHECK(write_file(mbox_path, THREE, sizeof THREE - 1, 0600));
    up.n = 0;
    CHECK(mail_import(mbox_path, in, err) && act_last());
    import_later(NULL, NULL, up.v[0]);
    spin(.5);
    CHECK(!act_last());
    SAME(account_get(1)->error, "A letter could not be imported. The server refused it.");
    // What we wrote ourselves says when it came, which is not when it was written
    static const char OURS_[] = "From a@x.example Thu Jan  1 00:00:00 2015\nX-Mozilla-Status: 0001\nStatus: RO\nX-Status: \nContent-Length: 4\n" LET(4, "Date: Mon, 1 Jan 2001 00:00:00 +0000\n", "own\n") "\n";
    CHECK(write_file(mbox_path, OURS_, sizeof OURS_ - 1, 0600));
    up.n = 0;
    CHECK(mail_import(mbox_path, in, err) && import_as.sure && import_as.date == 1420070400 && str_starts(import_bytes.p, "From: a@") && str_ends(import_bytes.p, "\n\nown\n"));
    import_later("N4", NULL, up.v[0]);
    CHECK(write_file(mbox_path, THREE, sizeof THREE - 1, 0600));
    // More lies in the mailbox than we know of: the server is asked
    box_get(in)->total = 5000;
    model_changed(CH_BOXES);
    CHECK(mail_missing(in) == 5000 - box_have_(in));
    up.n = 0;
    CHECK(mail_import(mbox_path, in, err) && import_as.look);
    import_hold = false, up.n = 0;
    mail_shutdown();
    ops_clear();
}
static void mbox_strange(void) { // a file that is cut short meanwhile, one letter larger than any server takes, and a very large file whose mailbox goes in the middle (841 to 843)
    char err[256] = "";
    mail_init(false);
    model_account(1, "me@post.example")->max_file = 1 << 20;
    int in = real_box("Mb1", "Inbox", ROLE_INBOX);
    #define ONE_ "From x@y.example Thu Jan  1 00:00:00 2015\nFrom: P <p@y.example>\nSubject: C %d\nMessage-ID: <%s%d@y.example>\n\n"
    static char words[8000];
    memset(words, 'w', sizeof words - 1);
    for (int part = 0; part < 2; part++) { // 0: cut, while the letters before it wait for the server. 1: with two that are too large, one of them at the end
        Buf b = {0};
        for (int i = 0; i < 300; i++) {
            buf_fmt(&b, ONE_, i, part ? "l" : "c", i);
            for (int k = part && (i == 3 || i == 299) ? 400 : 1; k--;) buf_fmt(&b, "%s\n", words);
            buf_ch(&b, '\n');
        }
        CHECK(write_file(mbox_path, b.p, b.n, 0600));
        import_hold = true, up.n = up_queue = 0;
        CHECK(mail_import(mbox_path, in, err) && mail_imported() == (part ? 299 : 300));
        if (!part) CHECK(!truncate(mbox_path, (off_t)(b.n / 2)));
        for (int i = 0; i < 300; i++) { char jid[20]; COMES(i < up.n || !imports_busy()); if (i >= up.n) break; snprintf(jid, sizeof jid, "S%d-%d", part, i); import_later(jid, NULL, up.v[i]); }
        COMES(account_get(1)->error);
        if (part) { SAME(account_get(1)->error, "298 of 300 letters were imported into Inbox. This file is too large: the server takes at most 1 MB."); CHECK(up.n == 298); }
        else { char want[200]; snprintf(want, sizeof want, "%d of 300 letters were imported into Inbox. This file cannot be read.", up.n); SAME(account_get(1)->error, want); CHECK(up.n >= 20 && up.n < 150); }
        set_str(&account_get(1)->error, NULL);
        buf_free(&b);
    }
    // More than 200 MB (a hole, mostly): how many letters there are is not known, but that some are missing
    FILE *f = fopen(mbox_path, "w");
    for (int i = 0; i < 80; i++) fprintf(f, ONE_ "words\n\n", i, "h", i);
    CHECK(f && !fseek(f, 201 << 20, SEEK_SET) && fputs("\n\n", f) >= 0 && !fclose(f));
    up.n = 0;
    CHECK(mail_import(mbox_path, in, err) && mail_imported() == -1);
    COMES(up.n == 50);
    model_box_gone(1, "Mb1");
    for (int i = 0; i < 50; i++) { char jid[20]; snprintf(jid, sizeof jid, "H%d", i); import_later(jid, NULL, up.v[i]); }
    COMES(account_get(1)->error);
    SAME(account_get(1)->error, "Only 50 letters were imported into Inbox, not all of the file. The mailbox is no longer there.");
    CHECK(!imports_busy() && !account_waiting(1));
    import_hold = false, up.n = 0;
    unlink(mbox_path);
    mail_shutdown();
    ops_clear();
}
static void mbox_waits(void) { // a large file is not laid into memory as a whole (749)
    enum { ALL = 400 };
    Buf b = {0};
    for (int i = 0; i < ALL; i++) buf_fmt(&b, "From x@y.example Thu Jan  1 00:00:00 2015\nFrom: P <p@y.example>\nSubject: W %d\nMessage-ID: <w%d@y.example>\n\nwords\n\n", i, i);
    char err[256] = "";
    mail_init(false);
    model_account(1, "me@post.example");
    const int in = real_box("Mb1", "Inbox", ROLE_INBOX);
    CHECK(write_file(mbox_path, b.p, b.n, 0600));
    import_hold = true, up.n = up_queue = 0;
    CHECK(mail_import(mbox_path, in, err) && mail_imported() == ALL);
    spin(.3);
    CHECK(up.n == 50 && account_waiting(1) == ALL);
    int most = 0;
    for (int i = 0; i < ALL; i++) {
        COMES(i < up.n);
        if (i >= up.n) break;
        char jid[20];
        snprintf(jid, sizeof jid, "W%d", i);
        import_later(jid, NULL, up.v[i]);
        most = MAX(most, up.n - i);
    }
    CHECK(up.n == ALL && most <= 50 && !account_waiting(1));
    spin(.5);
    CHECK(!*mbox_said() && !account_get(1)->error); // all of them came: that was said at the beginning
    import_hold = false, up.n = 0;
    buf_free(&b);
    mail_shutdown();
    ops_clear();
}
// Letters of all sorts of lines, in mailboxes as four kinds of programs write them, and in what Fosta itself writes: to the byte (750)
static u32 toss_;
static u32 toss(u32 n) { toss_ = toss_ * 1103515245 + 12345; return (toss_ >> 8) % n; }
static void any_letter(Buf *b, int form, const char *eol) { // form -1: nothing is spared
    static const char *const LINES[] = {"words", "", "", "From here on", "Subject: not a header", "From x@y.example Thu Jan  1 00:00:00 2026", ">From one", ">>From two", "> From", "From", "\xE1\x83\x90\xE1\x83\x91", "--b", ">", "From: b@x.example", "Status: RO", "From \t", " "};
    static int number;
    number++;
    buf_fmt(b, "From: a@x.example%sSubject: any %d%sMessage-ID: <any%d@x.example>%s", eol, number, eol, number, eol);
    if (toss(4) == 0) buf_fmt(b, "X-Mozilla-Status: 0001%sX-Long: one%s two%s", eol, eol, eol);
    buf_str(b, eol);
    for (int n = (int)toss(12); n-- > 0;) {
        const char *line = LINES[toss(COUNT(LINES))], *q = line + strspn(line, ">");
        const bool from = str_starts(q, "From ");
        if ((form == 0 || form == 3) && from && q > line) line = "quoted"; // these two forms cannot tell it apart: mboxo changes no line that is quoted already, mboxcl2 none at all
        buf_fmt(b, "%s%s", line, eol);
    }
    if (form < 0 && toss(3) == 0) buf_str(b, "no end of the line");
    if (form < 0 && toss(6) == 0) buf_str(b, "\rand \x01 odd \xFF bytes\n\n\n");
}
static void as_form(Buf *out, const Buf *one, int form, const char *eol) { // 0 mboxo, 1 mboxrd, 2 mboxcl, 3 mboxcl2
    Buf q = {0};
    size_t body = 0;
    for (const char *s = one->p, *end = s + one->n; s < end;) {
        const char *nl = memchr(s, '\n', (size_t)(end - s)), *next = nl ? nl + 1 : end, *f = s;
        if (form == 1 || form == 2) f += strspn(f, ">");
        if (form < 3 && str_starts(f, "From ")) buf_ch(&q, '>');
        buf_add(&q, s, (size_t)(next - s));
        if (!body && (*s == '\n' || (*s == '\r' && s[1] == '\n'))) body = q.n;
        s = next;
    }
    buf_fmt(out, "From a@x.example Thu Jan  1 00:00:00 2026%s", eol);
    const size_t head = body - strlen(eol);
    buf_add(out, q.p, head);
    if (form >= 2) buf_fmt(out, "Content-Length: %zu%s", q.n - body, eol);
    buf_add(out, q.p + head, q.n - head);
    buf_str(out, eol);
    buf_free(&q);
}
static void mbox_round(void) {
    enum { EACH = 12, SEEDS = 40, ALL = SEEDS * 5 };
    static int ids[ALL][EACH];
    static char out[ALL][80];
    int lost[6] = {0};
    char err[256] = "";
    Buf was = {0}, got = {0};
    mail_init(true);
    const int house = box_by(1, "House"), garden = box_create(1, "Garden", 0);
    #define SAY_LOST(k, what, a, b) do { if (!lost[k]++) printf("    %s, form %d, seed %d, letter %d:\n[%s]\n[%s]\n", what, form, seed, i, a, b); } while (0)
    for (int r = 0; r < ALL; r++) {
        const int seed = r / 5 + 1, form = r % 5 - 1;
        toss_ = (u32)(seed * 7919 + form);
        const char *eol = toss(3) ? "\n" : "\r\n";
        Buf one[EACH] = {0}, file = {0};
        const int first = m.n_em;
        for (int i = 0; i < EACH; i++) {
            any_letter(&one[i], form, eol);
            if (form < 0) CHECK(write_file(mbox_path, one[i].p, one[i].n, 0600) && mail_import(mbox_path, house, err)); else as_form(&file, &one[i], form, eol);
        }
        if (form >= 0) CHECK(write_file(mbox_path, file.p, file.n, 0600) && mail_import(mbox_path, house, err));
        CHECK(m.n_em == first + EACH || (printf("    form %d, seed %d: %d letters\n", form, seed, m.n_em - first), false));
        for (int i = 0; i < EACH && m.n_em == first + EACH; i++) {
            got.n = 0, demo_source_write(m.em[first + i], &got);
            if (form >= 2) { // its header has the length in it now
                char *at = strstr(got.p, "Content-Length: "), *next = at ? strchr(at, '\n') + 1 : NULL;
                if (at) memmove(at, next, (size_t)(got.p + got.n - next) + 1), got.n -= (size_t)(next - at);
            }
            if (got.n != one[i].n || memcmp(got.p, one[i].p, got.n)) SAY_LOST(form + 1, "in", one[i].p, got.p);
            ids[r][i] = first + i;
            act_flag(&ids[r][i], 1, F_STAR, toss(2)), act_flag(&ids[r][i], 1, F_SEEN, toss(2));
        }
        snprintf(out[r], sizeof out[r], "%s.%d", mbox_path, r);
        CHECK(mail_export(ids[r], EACH, out[r], true, err));
        for (int i = 0; i < EACH; i++) buf_free(&one[i]);
        buf_free(&file);
    }
    COMES(!exports_busy());
    // Out and in again: the letters stay as they are, with their marks and their time; and once more, where they are already
    for (int r = 0; r < ALL; r++) {
        const int seed = r / 5 + 1, form = r % 5 - 1, first = m.n_em;
        CHECK(mail_import(out[r], garden, err) && m.n_em == first + EACH);
        for (int i = 0; i < EACH && m.n_em == first + EACH; i++) {
            const Email *a = m.em[ids[r][i]], *b = m.em[first + i];
            was.n = got.n = 0;
            demo_source_write(a, &was), demo_source_write(b, &got);
            if (was.n != got.n || memcmp(was.p, got.p, got.n) || (a->flags ^ b->flags) & (F_SEEN | F_STAR | F_ANSWERED) || a->date != b->date) SAY_LOST(5, "out and in", was.p, got.p);
        }
        const int now = m.n_em;
        CHECK(mail_import(out[r], garden, err) && !mail_imported() && m.n_em == now);
        unlink(out[r]);
    }
    for (int i = 0; i < COUNT(lost); i++) CHECK(!lost[i] || (printf("    %d: %d letters are not the same\n", i, lost[i]), false));
    unlink(mbox_path);
    buf_free(&was), buf_free(&got);
    mail_shutdown();
}
// What is asked of the server for the photo of a contact (502): only what the person did to it, and never anew for something else
static Image *one_tone(u32 px) { Image *im = image_new(320, 384); for (int i = 0; i < 320 * 384; i++) im->px[i] = 0xFF000000 | px; im->opaque = true; return im; }
static const char *asked(void) { const Op *o = op_last(OP_PUT); return o && o->json ? o->json : ""; }
static void photos_asked(void) {
    mail_init(false);
    model_account(1, "me@post.example");
    Contact *c = model_contact(1, "c1"), t;
    AddressBook *book = model_book(1, "b1");
    c->book = book->id;
    set_str(&c->name, "Nino");
    c->photo_there = true; // the server has one, and it is still on its way
    int id = c->id;
    t = *c; t.notes = "Tea"; ops_clear(); contact_save(&t);
    CHECK(strstr(asked(), "Tea") && !strstr(asked(), "media"));
    c = contact_get(id);
    c->photo = one_tone(0x112233); // here it is
    their_photo = ((Image *)c->photo)->id, says_where = true;
    ((Image *)c->photo)->kept = xstrdup("1/me@post.example/x\n"), ((Image *)c->photo)->of = id;
    ops_clear(); act_undo(NULL, 0); // of a time when it was not here yet
    CHECK(strstr(asked(), "notes") && !strstr(asked(), "media") && contact_get(id)->photo && contact_get(id)->photo_there);
    ops_clear(); act_redo(NULL, 0);
    CHECK(!strstr(asked(), "media") && contact_get(id)->photo);
    t = *contact_get(id); t.photo = one_tone(0x112233); t.company = "Kvali"; ops_clear(); contact_save(&t); // the same picture in another place of the memory
    CHECK(strstr(asked(), "Kvali") && !strstr(asked(), "media"));
    image_free(t.photo);
    t = *contact_get(id); t.photo = one_tone(0xAA0000); ops_clear(); contact_save(&t);
    CHECK(strstr(asked(), "\"media/*\":{") && strstr(asked(), "data:image/jpeg;base64,/9j/") && !strstr(asked(), "notes"));
    image_free(t.photo);
    ops_clear(); act_undo(NULL, 0); // their own file, and not what we made of it
    CHECK(strstr(asked(), "\"media/*\":{") && strstr(asked(), "data:image/gif;base64,R0lGODlhLCBub3Qgb3Vycw=="));
    t = *contact_get(id); t.photo = NULL; ops_clear(); contact_save(&t);
    CHECK(strstr(asked(), "\"media/*\":null") && !contact_get(id)->photo && !contact_get(id)->photo_there);
    book->shared = true; // others read that book by now: then the place does not go there, also not by Undo
    ops_clear(); act_undo(NULL, 0);
    CHECK(strstr(asked(), "image/gif;base64,R0lGODlhLCB3aXRob3V0IHRoZSBwbGFjZQ"));
    book->shared = false;
    act_undo(NULL, 0);
    contact_delete(id); ops_clear(); act_undo(NULL, 0); // made again, with its photo
    CHECK(strstr(asked(), "\"media\":{\"photo\":{") && strstr(asked(), "image/gif") && strstr(asked(), "uid"));
    CHECK(!strstr(asked(), "d2l0aG91dCB0aGUgcGxhY2U"));
    // The same picture goes to somebody else of this account, as when two are made one: he may stand in a book that others read, so it goes without the place
    t = (Contact){.name = "Another", .account = 1, .photo = contact_get(id)->photo}; ops_clear(); contact_save(&t);
    CHECK(strstr(asked(), "image/gif;base64,R0lGODlhLCB3aXRob3V0IHRoZSBwbGFjZQ"));
    t = (Contact){.name = "New", .account = 1, .photo = one_tone(0x00AA00)}; t.photo_there = false; ops_clear(); contact_save(&t);
    CHECK(strstr(asked(), "\"media\":{\"photo\":{") && strstr(asked(), "image/jpeg"));
    image_free(t.photo);
    t.photo = one_tone(0x00AA00), ((Image *)t.photo)->opaque = false; // another one, which can be seen through: no JPEG
    t.name = "Clear"; ops_clear(); contact_save(&t);
    CHECK(strstr(asked(), "data:image/png;base64,iVBORw0KGgo"));
    image_free(t.photo);
    // The patch in the words of a card: the shown photo is replaced where it is, others go, a logo stays; one that is missing is no harm
    Arena a = {0};
    #define J2(s) json_parse(&a, s, strlen(s))
    const Json *card = J2("{\"id\":\"c\",\"media\":{\"x/1\":{\"kind\":\"photo\",\"uri\":\"https://x.ge/me\"},\"b\":{\"kind\":\"photo\",\"blobId\":\"p\"},\"l\":{\"kind\":\"logo\",\"blobId\":\"q\"}}}");
    CHECK(str_eq(json_str(jmap_card_photo(card), "blobId"), "p"));
    const Json *now = json_get(jmap_json_patched(&a, card, J2("{\"media/*\":{\"kind\":\"photo\",\"blobId\":\"new\"}}")), "media");
    CHECK(now && now->len == 2 && str_eq(json_str(json_get(now, "b"), "blobId"), "new") && json_get(now, "l"));
    now = json_get(jmap_json_patched(&a, card, J2("{\"media/*\":null}")), "media");
    CHECK(now && now->len == 1 && json_get(now, "l"));
    now = json_get(jmap_json_patched(&a, J2("{\"id\":\"c\"}"), J2("{\"media/*\":{\"kind\":\"photo\",\"blobId\":\"new\"}}")), "media");
    CHECK(now && now->len == 1 && str_eq(json_str(json_get(now, "photo"), "blobId"), "new"));
    CHECK(!json_get(jmap_json_patched(&a, J2("{\"id\":\"c\"}"), J2("{\"media/*\":null}")), "media"));
    arena_free(&a);
    their_photo = 0, says_where = false;
    mail_shutdown();
    ops_clear();
}
// Read marks on letters that somebody shares: the server may still refuse some of them, so no number is said (465)
static void no_number(void) {
    mail_init(false);
    model_account(1, "me@post.example"); model_account(3, "team@post.example")->parent = 1;
    int box[2] = {real_box("Mb1", "Inbox", ROLE_INBOX), 0}, v[2][3];
    Mailbox *b = model_box(3, "Mb9");
    set_str(&b->name, "Every");
    b->may_seen = b->may_keywords = true;
    box[1] = b->id;
    for (int k = 0; k < 2; k++) for (int i = 0; i < 3; i++) {
        char jid[20], thread[20];
        snprintf(jid, sizeof jid, "E%d%d", k, i); snprintf(thread, sizeof thread, "T%d%d", k, i);
        Email *e = model_email(k ? 3 : 1, jid, thread);
        vec_push(&e->boxes, box[k]);
        model_email_ready(e, false);
        v[k][i] = e->id;
    }
    act_flag(v[0], 3, F_SEEN, true);
    CHECK(strstr(act_last(), "3"));
    act_flag(v[1], 3, F_SEEN, true);
    CHECK(str_eq(act_last(), "Marked as read") && email_get(v[1][2])->flags & F_SEEN);
    act_flag(v[1], 3, F_SEEN, false);
    CHECK(str_eq(act_last(), "Marked as unread"));
    // The other marks as well: the server refuses them for the same letters
    static const struct { u32 flag; const char *on, *off; } MARKS[] = {{F_STAR, "Starred the letters", "Removed the star from the letters"}, {F_PINNED, "Pinned the letters", "Unpinned the letters"},
                                                                      {F_IMPORTANT, "Marked the letters as important", "Marked the letters as not important"}};
    for (int i = 0; i < COUNT(MARKS); i++) for (int on = 1; on >= 0; on--) {
        act_flag(v[1], 1, MARKS[i].flag, on); // of one alone it is said that it is one
        CHECK(strstr(act_last(), "1 "));
        act_flag(v[1], 3, MARKS[i].flag, on);
        CHECK(str_eq(act_last(), on ? MARKS[i].on : MARKS[i].off));
        CHECK(!(email_get(v[1][2])->flags & MARKS[i].flag) == !on);
        act_flag(v[0], 3, MARKS[i].flag, on); // one's own are counted
        CHECK(strstr(act_last(), "3"));
    }
    const int label = label_create("Trip", 0);
    act_label(v[0], 3, label, true);
    CHECK(strstr(act_last(), "3"));
    act_label(v[1], 3, label, true);
    CHECK(str_eq(act_last(), "Added the label Trip to the letters"));
    mail_shutdown();
    ops_clear();
}
// The index beside the window: while letters wait to be read a search names those that it knows, and no others; and a letter whose words have changed answers to the new ones only
static int differs(const char *q) { // the index against the letters themselves
    SNode *s = search_parse(q);
    u64 *bits = xcalloc((size_t)m.n_em / 64 + 1, sizeof *bits);
    int wrong = 0;
    const bool all_in = search_run(s, bits);
    for (int e = 1; e < m.n_em; e++) if (email_live(e)) { const bool is = bits[e >> 6] >> (e & 63) & 1; wrong += all_in ? is != search_one(s, e) : is && !search_one(s, e); }
    search_free(s);
    free(bits);
    return wrong;
}
static void index_beside(void) {
    enum { N = 9000 };
    static const char *const ASK[] = {"kiln", "-kiln", "winter OR kiln", "\"kiln fire\"", "winter -\"fire word1\"", "ki"};
    mail_init(false);
    model_account(1, "me@post.example");
    const int in = real_box("Mb1", "Inbox", ROLE_INBOX);
    for (int i = 0; i < N; i++) {
        char jid[24], thread[24];
        snprintf(jid, sizeof jid, "E%d", i); snprintf(thread, sizeof thread, "T%d", i);
        Email *e = model_email(1, jid, thread);
        e->subject = xstrdup(i % 3 ? "The kiln fire" : "A winter word");
        e->date = e->sent = 1000000 + i;
        vec_push(&e->boxes, in);
        model_email_ready(e, false);
    }
    Query q = {.box = in, .search = "kiln"};
    const int first = list_count(&q);
    CHECK(search_behind() && first > 500 && first < N / 3 * 2 && mail_list(&q).searching); // a part of them is there with the first letter typed
    for (int i = 0; i < COUNT(ASK); i++) CHECK(!differs(ASK[i]));
    for (int i = 0; i < 4000 && search_behind(); i++) loop_step(.002);
    CHECK(!search_behind() && list_count(&q) == N / 3 * 2);
    for (int i = 0; i < COUNT(ASK); i++) CHECK(!differs(ASK[i]));
    // Long texts that are another one each time: more words of nobody than of somebody, which are swept out in pieces
    enum { BIG = 60, WORDS = 9000 };
    u32 r = 77;
    for (int round = 0; round < 6; round++) {
        for (int i = 1; i <= BIG; i++) {
            if (round && i % 5 == round % 5) continue;
            Buf b = {0};
            for (int k = 0; k < WORDS; k++) { r = r * 1103515245u + 12345u; buf_fmt(&b, "%s%d ", k % 40 ? "word" : "fire ", (int)(r >> 16) % 3000); if (k == 5000) buf_fmt(&b, "round%d of <b>%d</b> ", round, i); }
            Email *e = m.em[i];
            char **text = i % 2 ? &e->text : &e->html;
            free(*text);
            *text = b.p;
            search_index(e);
        }
        search_finish();
        for (int turn = 0; turn < 40; turn++) {
            char a[80];
            snprintf(a, sizeof a, turn % 4 == 0 ? "word%d" : turn % 4 == 1 ? "\"fire word%d\"" : turn % 4 == 2 ? "-word%d word7" : "\"round%d of\"", turn % 4 == 3 ? turn / 4 % 6 : turn * 71 % 3000);
            CHECK(!differs(a));
            loop_step(.001);
        }
        int is = 0;
        char a[40];
        snprintf(a, sizeof a, "\"round%d of\"", round);
        SNode *s = search_parse(a);
        for (int i = 1; i <= BIG; i++) is += search_one(s, i); // the text itself: those that are changed in this round, and nobody else
        search_free(s);
        CHECK(is == (round ? BIG - BIG / 5 : BIG));
    }
    // The numbers of the index come to their end: nobody is found in another one's place, before that and after it
    extern int search_numbers;
    const int numbers = search_numbers;
    search_numbers = N + 700;
    for (int i = 0; i < 2000; i++) {
        Email *e = m.em[1 + i % 300];
        free(e->text);
        e->text = xmalloc(60);
        snprintf(e->text, 60, "turn%d only%d", i, e->id);
        search_index(e);
        if (i % 97) continue;
        char a[40];
        snprintf(a, sizeof a, "turn%d", i); CHECK(!differs(a));
        snprintf(a, sizeof a, "only%d", e->id); CHECK(!differs(a) && !differs("kiln"));
    }
    search_finish();
    for (int i = 0; i < 300; i += 7) { char a[40]; snprintf(a, sizeof a, "turn%d", 1700 + i); CHECK(!differs(a)); Query one = {.search = a}; CHECK(list_count(&one) == 1); }
    search_numbers = numbers;
    // Letters of which nothing is kept take their time all the same: of 40 with 1 MB of blanks only the first ones are read with the letter typed
    search_finish();
    for (int i = 1; i <= 40; i++) { Email *e = m.em[i]; free(e->text); e->text = xmalloc((1 << 20) + 9); memset(e->text, ' ', 1 << 20); snprintf(e->text + (1 << 20), 9, "end%d", i); search_index(e); }
    SNode *s = search_parse("end39");
    u64 *bits = xcalloc((size_t)m.n_em / 64 + 1, sizeof *bits);
    CHECK(!search_run(s, bits) && search_behind());
    search_finish();
    CHECK(search_run(s, bits) && bits[39 >> 6] >> 39 & 1);
    // And so do subjects, names of files and addresses, whatever the letter itself says: 1 MB of each
    for (int way = 0; way < 4; way++) {
        for (int i = 1; i <= 40; i++) {
            Email *e = m.em[i];
            char *big = xmalloc((1 << 20) + 20);
            memset(big, ' ', 1 << 20), snprintf(big + (1 << 20), 20, "way%dend%d", way, i);
            free(e->text), e->text = xstrdup("-");
            if (way == 0) free(e->subject), e->subject = big;
            else if (way == 1) vec_push(&e->files, ((Attachment){.name = big}));
            else vec_push(way == 2 ? &e->cc : &e->to, ((Addr){way == 2 ? big : xstrdup("x"), way == 2 ? xstrdup("x@y.example") : big}));
            search_index(e);
        }
        char last[20];
        snprintf(last, sizeof last, "way%dend39", way);
        SNode *w = search_parse(last);
        CHECK((!search_run(w, bits) && search_behind()) || (printf("    way %d: all at once\n", way), false));
        search_finish();
        search_free(w);
    }
    // And the name that an address has in the contacts: it is read with each letter from there
    Contact many_ = {.name = xmalloc((1 << 20) + 9), .account = account_at(0)->id};
    memset(many_.name, 'n', (1 << 20) + 8), many_.name[(1 << 20) + 8] = 0;
    vec_push(&many_.emails, ((Field){xstrdup(""), xstrdup("known@y.example")}));
    contact_save(&many_);
    for (int i = 1; i <= 40; i++) {
        Email *e = m.em[i];
        for (int k = 0; k < e->from.n; k++) free(e->from.v[k].name), free(e->from.v[k].email);
        e->from.n = 0;
        vec_push(&e->from, ((Addr){xstrdup("x"), xstrdup("known@y.example")}));
        free(e->subject), e->subject = xstrdup(i == 39 ? "knownend39" : "short");
        for (int k = 0; k < e->files.n; k++) free(e->files.v[k].name), e->files.v[k].name = NULL;
        for (int k = 0; k < e->cc.n; k++) free(e->cc.v[k].name), e->cc.v[k].name = NULL;
        for (int k = 0; k < e->to.n; k++) free(e->to.v[k].email), e->to.v[k].email = xstrdup("y@y.example");
        search_index(e);
    }
    SNode *known = search_parse("knownend39");
    CHECK(!search_run(known, bits) && search_behind());
    search_finish();
    search_free(known);
    free(many_.name), free(many_.emails.v[0].label), free(many_.emails.v[0].value), vec_free(&many_.emails);
    search_free(s), free(bits);
    mail_shutdown();
    ops_clear();
}
static void no_archive(void) { // the server makes none, as in what somebody shares: it is not shown either
    mail_init(false);
    model_account(1, "me@post.example");
    int in = real_box("Mb1", "Inbox", ROLE_INBOX), boxes = box_count();
    Email *e = model_email(1, "E1", "T1");
    vec_push(&e->boxes, in);
    model_email_ready(e, false);
    act_archive(&e->id, 1);
    Op *o = op_last(OP_BOXES);
    CHECK(o && str_eq(o->add[0], "#archive") && box_count() == boxes + 1 && box_role(1, ROLE_ARCHIVE) && email_in(e, box_role(1, ROLE_ARCHIVE)->id));
    model_op_failed(o, "no");
    CHECK(box_count() == boxes && !box_role(1, ROLE_ARCHIVE));
    e = model_email(1, "E1", "T1");
    e->boxes.n = 0; vec_push(&e->boxes, in);
    model_email_ready(e, false);
    CHECK(mail_list(&(Query){.box = in}).n == 1);
    o = NULL; ops_clear();
    real_box("Mb5", "Archive", ROLE_ARCHIVE);
    act_archive(&e->id, 1);
    model_op_failed(op_last(OP_BOXES), "no"); // a real one stays, whatever is refused
    CHECK(box_role(1, ROLE_ARCHIVE));
    ops_clear();
}
// Another letter with the same subject to the same reader is another letter: what waits, was refused or is in doubt stays in Sent, with
// its reason and its buttons, until its own copy is here, known by its Message-ID (529)
static Email *lunch(const char *jid, const char *mid, int box) {
    Email *e = model_email(1, jid, jid);
    set_str(&e->subject, "Lunch"); set_str(&e->message_id, mid);
    addr_push(&e->from, NULL, "me@post.example"); addr_push(&e->to, NULL, "you@post.example");
    vec_push(&e->boxes, box);
    e->date = clock_now(); e->flags = F_SEEN;
    model_email_ready(e, false);
    return e;
}
#define LUNCH "0123456789abcdef0123lunc"
static int lunch_goes(const char *mid, int bcc) { // its number for the engine
    Draft d = {.account = 1, .subject = xstrdup("Lunch"), .text = xstrdup("at one"), .plain = true, .encrypt = bcc};
    if (str_eq(mid, "a@post.example")) set_str(&d.mark, LUNCH); // it was a draft before
    addr_push(&d.to, NULL, "you@post.example");
    if (bcc) addr_push(&d.bcc, NULL, "boss@post.example");
    mail_send(&d, 0);
    draft_free(&d);
    const int temp = op_last(OP_SEND)->temp;
    for (int i = COUNT(goes_by); i-- > 1;) goes_by[i] = goes_by[i - 1];
    goes_by[0].temp = temp, goes_by[0].name = mid;
    return temp;
}
static void two_lunches(void) {
    enum { WAITS, REFUSED, DOUBT, BCC, RENAMED, RENAMED_LATE, CASES };
    for (int k = 0; k < CASES; k++) {
        mail_init(false);
        model_account(1, "me@post.example");
        const int sent = real_box("Mb2", "Sent", ROLE_SENT);
        real_box("Mb3", "Drafts", ROLE_DRAFTS);
        model_changed(CH_BOXES);
        const int temp = lunch_goes("a@post.example", k == BCC), shown = outbox_at(0).email;
        if (k == REFUSED) model_sent(temp, SENT_NO, "its file is gone");
        if (k == DOUBT || k == BCC) model_sent(temp, SENT_DOUBT, "nobody knows");
        // Written again, and this one goes
        const int again = lunch_goes("b@post.example", false);
        CHECK(sent_n() == 2);
        lunch("L2", "b@post.example", sent);
        model_sent(again, SENT_YES, NULL);
        spin(.05);
        const OutItem o = outbox_for(shown);
        CHECK((sent_n() == 2 && outbox_count() == 1 && email_get(shown) && o.id && o.state == (k == REFUSED || k == DOUBT || k == BCC ? 2 : 1) && o.doubt == (k == DOUBT || k == BCC) && (o.state != 2 || o.error)) || (printf("    lunch %d: %d in Sent, %d wait\n", k, sent_n(), outbox_count()), false));
        // One that somebody writes elsewhere, and its name is not known here at all
        lunch("L3", "c@else.example", sent);
        CHECK(sent_n() == 3 && email_get(shown) && outbox_count() == 1);
        // Its own copy: known also where it came into doubt. One that was refused stays what it is
        if (k < RENAMED) lunch("L1", "a@post.example", sent);
        if (k == WAITS) { CHECK(sent_n() == 3 && !email_get(shown) && outbox_count() == 1); model_sent(temp, SENT_YES, NULL); CHECK(sent_n() == 3 && !outbox_count()); }
        if (k == REFUSED || k == BCC) CHECK(sent_n() == 4 && outbox_for(shown).state == 2);
        if (k == DOUBT) CHECK(sent_n() == 3 && !email_get(shown) && !outbox_count());
        // It went out after all, and no order ends it any more: its older versions among the drafts go here, and only here (528)
        const Op *old = op_last(OP_WITHDRAW);
        CHECK(k == DOUBT ? old && str_eq(old->name, LUNCH) : !old);
        // The server gives it another name, before or after the news that it was sent: it is there once
        if (k == RENAMED) lunch("L1", "new@server.example", sent);
        if (k >= RENAMED) { model_sent(temp, SENT_YES, NULL); CHECK(!outbox_count()); }
        if (k == RENAMED_LATE) lunch("L1", "new@server.example", sent);
        if (k >= RENAMED) CHECK(sent_n() == 3 && !email_get(shown));
        mail_shutdown();
        ops_clear();
        for (int i = 0; i < kept_keys.n; i++) { free(kept_keys.v[i]); free(kept_json.v[i]); }
        kept_keys.n = kept_json.n = 0;
    }
    // Two on their way at once: the copy of the first does not take the second out of sight when that one is sent
    mail_init(false);
    model_account(1, "me@post.example");
    const int both_in = real_box("Mb2", "Sent", ROLE_SENT);
    model_changed(CH_BOXES);
    const int one = lunch_goes("a@post.example", false), two = lunch_goes("b@post.example", false);
    lunch("L1", "a@post.example", both_in);
    model_sent(one, SENT_YES, NULL);
    CHECK(sent_n() == 2);
    model_sent(two, SENT_YES, NULL);
    CHECK(sent_n() == 2 && !outbox_count());
    lunch("L2", "b@post.example", both_in);
    CHECK(sent_n() == 2);
    mail_shutdown();
    ops_clear();
    for (int i = 0; i < kept_keys.n; i++) { free(kept_keys.v[i]); free(kept_json.v[i]); }
    kept_keys.n = kept_json.n = 0;
    // Two for later, with one subject, for different times: each is replaced by its own, whatever name the server gives it
    mail_init(false);
    model_account(1, "me@post.example");
    const int later = real_box("Mb4", "Scheduled", ROLE_SCHEDULED);
    model_changed(CH_BOXES);
    const i64 soon = clock_now() + 7200;
    for (int i = 0; i < 2; i++) {
        Draft d = {.account = 1, .subject = xstrdup("Lunch"), .text = xstrdup("at one"), .plain = true, .send_at = soon + i * 86400};
        addr_push(&d.to, NULL, "you@post.example");
        mail_send(&d, 0);
        draft_free(&d);
    }
    int first = 0, second = 0;
    for (int i = 0; i < 2; i++) if (outbox_at(i).when == soon) first = outbox_at(i).email; else second = outbox_at(i).email;
    Email *its = model_email(1, "H1", "H1");
    its->send_at = soon + 86400;
    lunch("H1", "new@server.example", later);
    CHECK(first && second && email_get(first) && !email_get(second) && mail_list(&(Query){.box = later}).n == 2);
    mail_shutdown();
    ops_clear();
    for (int i = 0; i < kept_keys.n; i++) { free(kept_keys.v[i]); free(kept_json.v[i]); }
    kept_keys.n = kept_json.n = 0;
    // It arrived, was shown as the server's, and then the server took it back: it stands there again, with the reason
    mail_init(false);
    model_account(1, "me@post.example");
    const int sent = real_box("Mb2", "Sent", ROLE_SENT);
    model_changed(CH_BOXES);
    const int temp = lunch_goes("a@post.example", false);
    lunch("L1", "a@post.example", sent);
    CHECK(sent_n() == 1);
    model_sent(temp, SENT_NO, "Nobody of that name");
    model_email_gone(1, "L1");
    CHECK(sent_n() == 1 && outbox_for(outbox_at(0).email).state == 2);
    mail_shutdown();
    ops_clear();
    for (int i = 0; i < kept_keys.n; i++) { free(kept_keys.v[i]); free(kept_json.v[i]); }
    kept_keys.n = kept_json.n = 0;
}
static void let_be_and_moved(void) {
    mail_init(false);
    model_account(1, "me@post.example");
    int sent = real_box("Mb2", "Sent", ROLE_SENT), house = real_box("Mb4", "House", ROLE_NONE), trash = real_box("Mb3", "Trash", ROLE_TRASH);
    real_box("Mb1", "Inbox", ROLE_INBOX);
    model_changed(CH_BOXES);
    Draft d = {.account = 1, .subject = xstrdup("Let be"), .text = xstrdup("words"), .plain = true};
    addr_push(&d.to, NULL, "you@post.example");
    int out = mail_send(&d, 0), temp = op_last(OP_SEND)->temp, e = outbox_at(0).email;
    char ref[20];
    snprintf(ref, sizeof ref, "#%d", temp);
    model_sent(temp, SENT_DOUBT, "nobody knows");
    ops_clear();
    // In doubt nothing can be done with it
    act_move(&e, 1, house); act_trash(&e, 1);
    CHECK(!ops.n && email_in(email_get(e), sent) && str_starts(email_get(e)->jid, "out:"));
    outbox_let_be(out);
    CHECK(ops.n == 1 && op_last(OP_FILED)->temp == temp && str_eq(email_get(e)->jid, ref) && !outbox_for(e).id && email_in(email_get(e), sent));
    // From now on everything, each as an order behind that one, and each with a way back
    act_move(&e, 1, house);
    Op *o = op_last(OP_BOXES);
    CHECK(o && ops.n == 2 && str_eq(o->jids[0], ref) && str_eq(o->add[0], "Mb4") && str_eq(o->remove[0], "Mb2") && email_in(email_get(e), house));
    CHECK(act_undo(NULL, 0) && email_in(email_get(e), sent) && !email_in(email_get(e), house) && ops.n == 3 && str_eq(op_last(OP_BOXES)->add[0], "Mb2"));
    act_flag(&e, 1, F_STAR, true);
    CHECK(str_eq(op_last(OP_KEYWORDS)->jids[0], ref));
    act_move(&e, 1, trash);
    // Deleted for good, and the server puts it into Sent within the time for second thoughts: it stays out of sight, and comes back with Undo
    ops_clear();
    act_trash(&e, 1);
    CHECK(!email_get(e) && !ops.n);
    model_put_made("Email", temp, "S77");
    model_sent(temp, SENT_YES, NULL);
    Email *s = model_email(1, "S77", "TS77");
    CHECK(s->id == e && !outbox_count());
    model_email_ready(s, false);
    CHECK(!email_get(e) && !mail_list(&(Query){.box = sent}).n);
    CHECK(act_undo(NULL, 0) && email_get(e) && email_in(email_get(e), trash) && email_get(e)->flags & F_STAR && !ops.n);
    CHECK(act_undo(NULL, 0) && email_in(email_get(e), sent) && str_eq(op_last(OP_BOXES)->jids[0], "S77")); // and what was done before, on the server's own
    act_move(&e, 1, trash); act_trash(&e, 1); act_commit();
    CHECK(op_last(OP_DESTROY) && str_eq(op_last(OP_DESTROY)->jids[0], "S77") && !email_get(e));
    // Open while it gets its real name: it stays the same conversation, also when an answer comes; one that belongs to another goes there
    for (int k = 0; k < 2; k++) {
        out = mail_send(&d, 0), temp = op_last(OP_SEND)->temp, e = outbox_at(0).email;
        model_sent(temp, SENT_DOUBT, "nobody knows");
        outbox_let_be(out);
        int open = email_get(e)->thread;
        model_put_made("Email", temp, k ? "S79" : "S78");
        model_sent(temp, SENT_YES, NULL);
        s = model_email(1, k ? "S79" : "S78", "TS78");
        model_email_ready(s, false);
        Email *more = model_email(1, k ? "S81" : "S80", "TS78");
        vec_push(&more->boxes, sent); model_email_ready(more, true);
        const Thread *t = thread_get(s->thread), *was = thread_get(open);
        CHECK(s->id == e && more->thread == s->thread && t && t->emails.n == (k ? 4 : 2) && (k ? !was : was == t) && model_email(1, "S78", "TS78")->thread == s->thread);
    }
    int seen[4]; const Thread *four = thread_get(s->thread);
    for (int k = 0; k < 4; k++) seen[k] = four->emails.v[k];
    act_move(seen, 4, trash);
    // Refused: in doubt again, in Sent, whatever was done with it; the old way back leads nowhere
    out = mail_send(&d, 0), temp = op_last(OP_SEND)->temp, e = outbox_at(0).email;
    model_sent(temp, SENT_DOUBT, "nobody knows");
    outbox_let_be(out);
    act_move(&e, 1, house);
    model_sent(temp, SENT_DOUBT, "full");
    int now = outbox_for(outbox_at(0).email).email;
    CHECK(outbox_count() == 1 && outbox_at(0).doubt && now && now != e && !email_get(e) && email_in(email_get(now), sent) && str_starts(email_get(now)->jid, "out:"));
    ops_clear();
    act_undo(NULL, 0);
    CHECK(!ops.n && email_in(email_get(now), sent) && mail_list(&(Query){.box = sent}).n == 1);
    // The program ends while it is on its way: afterwards it lies where it was put, and one that was to be destroyed is not shown
    outbox_let_be(outbox_at(0).id);
    keep_now();
    char *disk = engine_load_blob("outbox");
    for (int run = 0; run < 2; run++) {
        mail_shutdown();
        ops_clear();
        engine_save_blob("outbox", disk);
        still.gone = run; still.star = true;
        mail_init(false);
        model_account(1, "me@post.example");
        real_box("Mb2", "Sent", ROLE_SENT); real_box("Mb3", "Trash", ROLE_TRASH);
        still.box = real_box("Mb4", "House", ROLE_NONE);
        model_changed(CH_BOXES);
        snprintf(ref, sizeof ref, "#%d", temp);
        Email *lies = model_find(1, ref);
        CHECK(!outbox_count() && (run ? !lies : lies && email_live(lies->id) && email_in(lies, still.box) && lies->flags & F_STAR && !(mail_list(&(Query){.box = box_role(1, ROLE_SENT)->id}).n)));
        model_changed(CH_BOXES);
        CHECK(!run || !model_find(1, ref));
    }
    still = (typeof(still)){0};
    free(disk);
    draft_free(&d);
    mail_shutdown();
    ops_clear();
    for (int i = 0; i < kept_keys.n; i++) { free(kept_keys.v[i]); free(kept_json.v[i]); }
    kept_keys.n = kept_json.n = 0;
}
static void numbers(void) { // what the disk still names keeps its number for itself, though the last number was never written down
    mail_init(false);
    model_account(1, "me@post.example");
    int first = temp_next();
    model_temp_used(first + 5000);
    CHECK(temp_next() == first + 5001);
    model_temp_used(first); // an old one takes nothing back
    CHECK(temp_next() == first + 5002);
    // The power went before a run had its number on the disk: the run after it reads the same one, and gives out others all the same (622)
    int from[4], same = 0;
    for (int i = 0; i < 4; i++) {
        Arena m_ = {0};
        temp_last = 0;
        outbox_load(json_parse(&m_, "{\"next\":7000}", 13));
        from[i] = temp_next();
        CHECK(from[i] > 7000 + 10000);
        for (int k = 0; k < i; k++) same += abs(from[i] - from[k]) < 100;
        arena_free(&m_);
    }
    CHECK(same < 3);
    temp_last = first + 5002;
    mail_shutdown();
    ops_clear();
}
// The draft of a letter that waits, or is in doubt, stays out of sight when the server speaks of it once more, and also when it comes only after a new start (1019)
static void draft_told_again(void) {
    mail_init(false);
    model_account(1, "me@post.example");
    real_box("Mb5", "Drafts", ROLE_DRAFTS); real_box("Mb6", "Sent", ROLE_SENT);
    model_changed(CH_BOXES | CH_ACCOUNTS);
    for (int after = 0; after < 2; after++) {
        Draft d = {.account = 1, .subject = xstrdup("Told"), .html = xstrdup("<p>x</p>"), .mark = xstrdup(after ? "1123456789abcdef01234567" : "2123456789abcdef01234567")};
        addr_push(&d.to, NULL, "ana@far.example");
        const int out = after ? mail_send(&d, 60) : 0;
        char id[80];
        snprintf(id, sizeof id, "%s.5a.%s@post.example", d.mark, mark_here());
        Email *e = model_email(1, after ? "T1" : "T0", "T");
        e->message_id = xstrdup(id); e->subject = xstrdup("Told"); e->preview = xstrdup(""); e->flags = F_DRAFT | F_SEEN; e->body = BODY_READY; e->html = xstrdup("<p>x</p>");
        vec_push(&e->boxes, box_for_role(1, ROLE_DRAFTS));
        model_email_ready(e, false);
        d.draft_email = e->id;
        const int box = after ? out : mail_send(&d, 60);
        CHECK(!email_get(e->id));
        model_email_ready(e, false); CHECK(box && !email_get(e->id));
        goes_by[0].temp = op_last(OP_SEND)->temp, goes_by[0].name = "own-name@post.example"; // what was made there to be sent is a draft as well until it has gone
        Email *copy = model_email(1, after ? "C1" : "C0", "T");
        copy->message_id = xstrdup("own-name@post.example"); copy->subject = xstrdup("Told"); copy->preview = xstrdup(""); copy->flags = F_DRAFT | F_SEEN;
        vec_push(&copy->boxes, box_for_role(1, ROLE_DRAFTS));
        model_email_ready(copy, false); CHECK(!email_get(copy->id));
        Draft back;
        CHECK(mail_unsend(box, &back) && email_get(e->id) && back.draft_email == e->id);
        draft_free(&back); draft_free(&d);
        goes_by[0].temp = 0, goes_by[0].name = NULL;
    }
    mail_shutdown();
    ops_clear();
    for (int i = 0; i < kept_keys.n; i++) { free(kept_keys.v[i]); free(kept_json.v[i]); }
    kept_keys.n = kept_json.n = 0;
}
static void draft_goes(void) {
    mail_init(false);
    model_account(1, "me@post.example");
    real_box("Mb5", "Drafts", ROLE_DRAFTS);
    model_changed(CH_BOXES | CH_ACCOUNTS);
    Draft d = {.account = 1, .subject = xstrdup("Secret"), .html = xstrdup("in the clear")};
    draft_save(&d);
    spin(1.3);
    Op *o = op_last(OP_DRAFT);
    CHECK(o != NULL);
    model_put_made("Draft", d.id, "D1");
    int email = d.draft_email;
    SAME(email_get(email)->jid, "D1");
    ops_clear();
    int was = d.id;
    draft_take_back(&d);
    o = op_last(OP_WITHDRAW); // that also takes back what is still on its way
    CHECK(ops.n == 1 && o && o->draft_id == was && o->n == 1 && str_eq(o->jids[0], "D1") && !email_get(email) && !act_last() && !act_undo(NULL, 0));
    spin(1.3);
    CHECK(ops.n == 1);
    // Sent: that the letter is over is written down before the order to send it. Else a program that is killed between the two would leave its open draft for good
    Draft z = {.account = 1, .subject = xstrdup("Over"), .html = xstrdup("x")};
    draft_name(&z);
    vec_push(&z.to, ((Addr){NULL, xstrdup("beka@post.example")}));
    rev_kept_ = 0;
    CHECK(mail_send(&z, 60) && str_eq(letter_kept_, z.letter) && rev_kept_ == 0x7fffffff);
    CHECK(mail_unsend(outbox_at(outbox_count() - 1).id, NULL));
    draft_free(&z);
    // A letter that was never saved: nobody has to look for it
    Draft n = {.account = 1, .subject = xstrdup("New"), .html = xstrdup("x")};
    draft_name(&n);
    ops_clear();
    CHECK(n.mark && strlen(n.mark) == 24 && draft_taken(draft_take_back(&n)) == 1 && !ops.n && n.mark);
    // One of an earlier run: what was saved is known by its mark alone, the newest first
    static const char *const M = "0123456789abcdef01234567";
    char ids[2][80];
    for (int i = 0; i < 2; i++) snprintf(ids[i], 80, "%s.%s.%s@post.example", M, i ? "6b" : "5a", mark_here());
    const char *IDS[] = {ids[0], ids[1], "ffff456789abcdef01234567.7c.11223344@post.example", "0123456789abcdef01234567x"};
    Email *far = model_email(1, "KF", "KF"); // a newer version, written on another computer: never found, never thrown away
    far->message_id = xstrdup("0123456789abcdef01234567.7d.0badcafe@post.example"); far->subject = xstrdup("Kept"); far->preview = xstrdup(""); far->flags = F_DRAFT | F_SEEN;
    vec_push(&far->boxes, box_for_role(1, ROLE_DRAFTS));
    model_email_ready(far, false);
    int in[4];
    for (int i = 0; i < 4; i++) {
        char jid[8];
        snprintf(jid, sizeof jid, "K%d", i);
        Email *e = model_email(1, jid, jid);
        e->message_id = xstrdup(IDS[i]); e->subject = xstrdup("Kept"); e->preview = xstrdup(""); e->flags = F_DRAFT | F_SEEN;
        vec_push(&e->boxes, box_for_role(1, ROLE_DRAFTS));
        model_email_ready(e, false);
        in[i] = e->id;
    }
    CHECK(draft_find(1, M) == in[1] && !draft_find(2, M) && !draft_find(1, "0123") && !draft_find(1, NULL));
    Draft k = {.account = 1, .mark = xstrdup(M), .html = xstrdup("x")};
    withdrawing = true;
    k.encrypt = true;
    CHECK(!draft_was_sealed(M));
    // What lies only there is named in the order, once, and the letter knows from now on where it will be; what lies where it was taken from as well: it can be written to at any time. With where that is, and its hash
    const int had_files = k.files.n;
    struct stat exe_ = {0};
    stat("/proc/self/exe", &exe_);
    draft_name(&k);
    vec_push(&k.files, ((OutFile){.name = xstrdup("only there.pdf"), .type = xstrdup("application/pdf"), .size = 70, .blob = xstrdup("G-only"), .progress = 1}));
    vec_push(&k.files, ((OutFile){.name = xstrdup("here"), .type = xstrdup("text/plain"), .size = exe_.st_size, .blob = xstrdup("G-here"), .path = xstrdup("/proc/self/exe"), .sum = 77, .progress = 1}));
    vec_push(&k.files, ((OutFile){.name = xstrdup("empty.txt"), .type = xstrdup("text/plain"), .blob = xstrdup("G-empty"), .progress = 1})); // a file as well
    int number = draft_take_back(&k);
    {
        const Op *w = op_last(OP_WITHDRAW);
        int only = 0;
        for (int i = 0; i < w->n_remove; i++) { only += strstr(w->remove[i], "\t70\tG-only\t\t0\t\tonly there.pdf") != NULL; only += 10 * (strstr(w->remove[i], "\tG-here\t\t77\t/proc/self/exe\there") != NULL); }
        CHECK(only == 11 && str_starts(k.files.v[had_files].kept, "#kept/back/") && str_eq(k.files.v[had_files].blob, "G-only") && str_starts(k.files.v[had_files + 1].kept, "#kept/back/"));
        CHECK(w->n_remove == 4 && strstr(w->remove[3], "\t0\tG-empty\t\t0\t\tempty.txt") && *w->remove[0] == '+' && str_starts(w->remove[0] + 1, k.letter)); // and that the letter goes on
        for (int i = 0; i < w->n_remove; i++) if (strstr(w->remove[i], "only there")) CHECK(str_starts(w->remove[i], k.files.v[had_files].kept + strlen("#kept/")) && w->remove[i][strlen(k.files.v[had_files].kept) - strlen("#kept/")] == '\t');
    }
    CHECK(draft_was_sealed(M) && !draft_was_sealed(k.mark) && !draft_was_sealed(NULL));
    o = op_last(OP_WITHDRAW);
    CHECK(o && str_eq(o->name, M) && o->n == 1 && str_eq(o->jids[0], "K1") && o->temp == number && !email_get(in[1]) && !str_eq(k.mark, M) && !k.id && !k.draft_email);
    CHECK(draft_taken(number) == 0);
    withdrawing = false;
    CHECK(draft_taken(number) == 1);
    model_op_failed(o, "no");
    CHECK(draft_taken(number) == -1 && draft_taken(number + 1) == 1);
    CHECK(str_eq(account_get(1)->error, "no")); // the letter may be closed by now, or this be said by the next run: then nobody else says it
    set_str(&account_get(1)->error, NULL);
    draft_free(&k);
    // Thrown away after a crash: what is known of it goes, with a way back; what is not known is looked for
    ops_clear();
    draft_discard(&(Draft){.account = 1, .mark = xstrdup(M)});
    CHECK(email_live(far->id));
    CHECK(!email_live(in[0]) && email_live(in[2]) && email_live(in[3]) && act_undo(NULL, 0) && email_live(in[0]) && !op_last(OP_WITHDRAW));
    draft_discard(&(Draft){.account = 1, .mark = xstrdup("aaaaaaaaaaaaaaaaaaaaaaaa")});
    CHECK(op_last(OP_WITHDRAW) != NULL);
    ops_clear();
    draft_discard(&n);
    CHECK(!ops.n);
    // A redirected letter is known by its mark, also when the draft comes back from the server, or out of our own files (391)
    for (int own = 0; own < 2; own++) {
        Draft r = {.account = 1, .redirect = !own}, from = {0};
        draft_name(&r);
        CHECK(strlen(r.mark) == 24 && (*r.mark == 'r') == !own);
        Buf b = {0};
        u64 at;
        mark_version(&b, r.mark, 0x7f); buf_str(&b, "@post.example");
        Email *e = model_email(1, own ? "RD1" : "RD0", NULL);
        set_str(&e->message_id, b.p); set_str(&e->html, "<p>x</p>"); e->body = BODY_READY; e->flags |= F_DRAFT;
        model_email_ready(e, false);
        CHECK(mark_of(b.p, r.mark, &at) && at == 0x7f && draft_from_email(e->id, &from) && from.redirect == !own && str_eq(from.mark, r.mark));
        draft_free(&from);
        b.n = 0;
        draft_to_json(&r, &b);
        CHECK(draft_from_json(b.p, b.n, &from) && from.redirect == !own);
        draft_free(&from); draft_free(&r); buf_free(&b);
        email_drop(e);
    }
    CHECK(!mark_in("raaa456789abcdef0123456.7f.00000000@x") && !mark_in("rrff456789abcdef01234567.7f.00000000@x"));
    // Opened from Drafts: it keeps its mark
    email_get(in[2])->body = email_get(in[3])->body = BODY_READY;
    CHECK(draft_from_email(in[2], &k) && !strncmp(k.mark, "ffff456789abcdef01234567-", 25) && strlen(k.mark) == 33); // written on another computer: a line of its own
    char name[120];
    Buf id = {0};
    u64 when;
    bool here;
    mark_version(&id, k.mark, 0x7e);
    snprintf(name, sizeof name, "<%s@post.example>", id.p);
    buf_free(&id);
    char *on = mark_in(name);
    CHECK(str_eq(on, k.mark) && mark_of(name, k.mark, &when) && when == 0x7e && !mark_of(name, "ffff456789abcdef01234567", &when) && !mark_of(name, "ffff456789abcdef01234567-00000000", &when));
    CHECK(mark_other(name, "ffff456789abcdef01234567", &here) && here && mark_other(IDS[2], k.mark, &here) && !here && !mark_other(name, k.mark, &here) && !mark_other(name, M, &here));
    free(on);
    draft_free(&k);
    // Two versions side by side: the other computer's is opened and thrown away, and ours, which nobody has looked at, stays (284)
    Email *ours = model_email(1, "KO", "KO");
    snprintf(name, sizeof name, "%s.7f.%s@post.example", M, mark_here());
    ours->message_id = xstrdup(name); ours->subject = xstrdup("Kept"); ours->preview = xstrdup(""); ours->flags = F_DRAFT | F_SEEN;
    vec_push(&ours->boxes, box_for_role(1, ROLE_DRAFTS));
    model_email_ready(ours, false);
    int mine = ours->id, other = far->id;
    far->body = BODY_READY;
    CHECK(draft_from_email(other, &k) && !draft_find(1, k.mark) && draft_find(1, M) == mine);
    // While a save of it is on its way, a third version comes in from elsewhere: it is seen at once
    draft_save(&k);
    spin(1.3);
    Email *third = model_email(1, "KT", "KT");
    third->message_id = xstrdup("0123456789abcdef01234567.80.0badcafe@post.example"); third->subject = xstrdup("Kept"); third->preview = xstrdup(""); third->flags = F_DRAFT | F_SEEN;
    vec_push(&third->boxes, box_for_role(1, ROLE_DRAFTS));
    model_email_ready(third, false);
    CHECK(email_live(third->id));
    // Refused: the letter says why until a save has succeeded, and a version that was not needed leaves nothing behind
    CHECK(!draft_trouble(&k) && !draft_safe(&k));
    model_draft_news(1, k.id, DRAFT_REFUSED, "too large");
    CHECK(str_eq(draft_trouble(&k), "too large") && !draft_safe(&k));
    draft_save(&k);
    spin(1.3);
    CHECK(str_eq(draft_trouble(&k), "too large"));
    model_draft_news(1, k.id, DRAFT_DROPPED, NULL);
    model_put_made("Draft", k.id, "KF2");
    CHECK(!draft_trouble(&k) && draft_safe(&k));
    // Attached, taken out, and attached again: the server gives the same bytes the same name again, and that one is good. What it was called in the version
    // that had it is not: that version is gone (558)
    for (int again = 0; again < 2; again++) {
        vec_push(&k.files, ((OutFile){.name = xstrdup("b.pdf"), .type = xstrdup("application/pdf")}));
        buf_str(&k.files.v[0].data, "seven b");
        draft_attach(&k, 0);
        CHECK(str_eq(k.files.v[0].blob, "blob-7"));
        draft_save(&k);
        spin(1.3);
        CHECK(str_eq(op_last(OP_DRAFT)->draft->files.v[0].blob, "blob-7"));
        model_draft_files(1, k.id, (const char *const[]){"blob-7", again ? "p2-4" : "p1-4"}, 2);
        model_put_made("Draft", k.id, again ? "KG3" : "KG1");
        CHECK(str_eq(draft_file(k.draft_email, "blob-7"), again ? "p2-4" : "p1-4"));
        draft_save(&k); // and the next version says the name that this one has
        CHECK(str_eq(k.files.v[0].blob, again ? "p2-4" : "p1-4"));
        OutFile *f = &k.files.v[0];
        free(f->name), free(f->type), free(f->blob), free(f->mark), buf_free(&f->data);
        k.files.n = 0;
        draft_save(&k);
        model_draft_files(1, k.id, (const char *const[]){again ? "p2-4" : "p1-4", "late"}, 2); // the news of the version before comes only now
        CHECK(!str_eq(draft_file(k.draft_email, "blob-7"), "late"));
        spin(1.3);
        model_put_made("Draft", k.id, again ? "KG4" : "KG2");
    }
    // Its files are called otherwise after each save: the next one, and the sending, say the new names (303)
    vec_push(&k.files, ((OutFile){.name = xstrdup("a.pdf"), .type = xstrdup("application/pdf"), .blob = xstrdup("X"), .size = 5, .progress = 1, .blob_in = 1}));
    draft_save(&k);
    spin(1.3);
    model_draft_files(1, k.id, (const char *const[]){"X", "Y"}, 2);
    model_put_made("Draft", k.id, "KF3");
    CHECK(str_eq(draft_file(k.draft_email, "X"), "Y") && str_eq(email_get(k.draft_email)->files.v[0].blob, "Y") && str_eq(k.files.v[0].blob, "X"));
    draft_save(&k);
    spin(1.3);
    CHECK(str_eq(k.files.v[0].blob, "Y") && str_eq(op_last(OP_DRAFT)->draft->files.v[0].blob, "Y"));
    model_draft_files(1, k.id, (const char *const[]){"Y", "Z"}, 2);
    model_put_made("Draft", k.id, "KF4");
    CHECK(str_eq(draft_file(k.draft_email, "X"), "Z") && str_eq(draft_file(mine, "X"), "X"));
    k.send_at = clock_now() + 90000;
    int letter = mail_send(&k, 0);
    CHECK(str_eq(op_last(OP_SEND)->draft->files.v[0].blob, "Z"));
    model_draft_files(1, op_last(OP_SEND)->temp, (const char *const[]){"Z", "W"}, 2); // it waits on the server for its time
    draft_free(&k);
    CHECK(mail_unsend(letter, &k) && str_eq(k.files.v[0].blob, "W"));
    k.send_at = 0;
    draft_save(&k);
    model_draft_news(1, k.id, DRAFT_LACKS, "plan.pdf is gone");
    CHECK(str_eq(draft_trouble(&k), "plan.pdf is gone"));
    draft_discard(&k);
    CHECK(!email_live(other) && email_live(mine) && email_live(third->id));
    CHECK(draft_from_email(in[3], &k) && !k.mark);
    draft_free(&k);
    draft_free(&d);
    mail_shutdown();
    ops_clear();
    for (int i = 0; i < kept_keys.n; i++) { free(kept_keys.v[i]); free(kept_json.v[i]); }
    kept_keys.n = kept_json.n = 0;
}

// ── A hundred thousand letters ──────────────────────────────────
static double ms(double since) { return (cpu() - since) * 1e3; }
static void large(void) {
#ifdef __SANITIZE_ADDRESS__
    enum { N = 5000 };
#else
    enum { N = 100000 };
#endif
    static const char *const WORDS[] = {"budget", "meeting", "garden", "ხინკალი", "protocol", "window", "Привет", "letter", "invoice", "mountain", "drawer", "river", "schedule", "notes", "review", "paper"};
    mail_init(false);
    model_account(1, "me@post.example");
    int in = real_box("Mb1", "Inbox", ROLE_INBOX), ar = real_box("Mb2", "Archive", ROLE_ARCHIVE);
    model_changed(CH_BOXES | CH_ACCOUNTS);
    u32 r = 1;
    i64 now = clock_now();
    double t = cpu();
    for (int i = 0; i < N; i++) {
        char jid[24], th[24], from[48], name[48], subject[160], preview[256];
        r = r * 1103515245u + 12345u;
        snprintf(jid, sizeof jid, "e%d", i);
        snprintf(th, sizeof th, "t%d", (r >> 8) % 3 ? i : i / 7 * 7);
        snprintf(from, sizeof from, "person%u@post%u.example", (r >> 10) % 900, (r >> 20) % 30);
#define W(k) WORDS[(r * (k * 2654435761u) >> 20) % COUNT(WORDS)]
        snprintf(subject, sizeof subject, "%s%s %s %s %u", i % 4 ? "" : "Re: ", W(3), W(5), W(7), r % 5000);
        snprintf(preview, sizeof preview, "%s %s %s %s %s and the %s for %s number %d", W(11), W(13), W(17), W(19), W(23), W(29), W(31), i);
        Email *e = model_email(1, jid, th);
        snprintf(name, sizeof name, "%s %u", WORDS[(r >> 10) % 900 % 16], (r >> 10) % 900);
        addr_push(&e->from, name, from);
        addr_push(&e->to, "Me", "me@post.example");
        e->subject = xstrdup(subject);
        e->preview = xstrdup(preview);
        e->date = e->sent = now - (i64)i * 300 + (r >> 12) % 4000;
        e->size = r >> 8;
        e->flags = r >> 9 & (F_SEEN | F_STAR);
        vec_push(&e->boxes, (r >> 15) % 10 < 9 ? in : ar);
        model_email_ready(e, false);
    }
    printf("%d letters taken in: %.0f ms\n", N, ms(t));
    t = cpu();
    search_finish();
    printf("indexing: %.0f ms\n", ms(t));
    static const char *const NAME[] = {"date", "sender", "subject", "size", "unread"};
    double worst = 0, worst_text = 0;
    for (int s = 0; s < 5; s++)
        for (int threads = 0; threads < 2; threads++) {
            Query q = {.box = in, .sort = (Sort)s, .threads = threads, .ascending = s == 1 || s == 2};
            t = cpu();
            List l = mail_list(&q);
            double took = ms(t);
            if (s == 1 || s == 2) worst_text = MAX(worst_text, took); else worst = MAX(worst, took);
            printf("open by %-8s %-13s %6d rows  %5.1f ms\n", NAME[s], threads ? "conversations" : "messages", l.n, took);
            // In order?
            if (s == 0 && !threads) for (int i = 1; i < l.n; i++) if (m.em[l.v[i]]->date > m.em[l.v[i - 1]]->date) { CHECK(!"order"); break; }
            if (s == 2 && !threads)
                for (int i = 1; i < l.n; i++) {
                    const char *a = subject_base(m.em[l.v[i - 1]]->subject), *b = subject_base(m.em[l.v[i]]->subject), *ae = a + strlen(a), *be = b + strlen(b);
                    int d = 0;
                    while (!d && a < ae && b < be) d = (int)cp_lower(utf8_next(&a, ae)) - (int)cp_lower(utf8_next(&b, be));
                    if (d > 0 || (!d && a < ae)) { bad++; printf("wrong order: %s | %s\n", subject_base(m.em[l.v[i - 1]]->subject), subject_base(m.em[l.v[i]]->subject)); break; }
                }
        }
    Query q = {.box = in, .threads = true};
    List l = mail_list(&q);
    double change_worst = 0;
    for (int i = 0; i < 40; i++) {
        l = mail_list(&q);
        Thread *th = thread_get(l.v[(i * 7919) % l.n]);
        Ints ids = {0};
        for (int k = 0; k < th->emails.n; k++) vec_push(&ids, th->emails.v[k]);
        t = cpu();
        if (i % 2) act_archive(ids.v, ids.n); else act_flag(ids.v, ids.n, F_SEEN, i % 4);
        l = mail_list(&q);
        smart_unread(SMART_ALL_INBOXES);
        double took = ms(t);
        change_worst = MAX(change_worst, took);
        vec_free(&ids);
    }
    t = cpu();
    for (int i = 0; i < 1000; i++) l = mail_list(&q);
    printf("a change, with the list after it: %.2f ms at worst; a frame without one: %.4f ms\n", change_worst, ms(t) / 1000);
    act_undo(NULL, 0);
    static const char *const Q[] = {"budget", "ხინკ", "budget garden", "from:person12 invoice", "\"garden budget\"", "is:unread budget OR river", "b", "привет -letter"};
    double search_worst = 0;
    for (int i = 0; i < COUNT(Q); i++) {
        Query s = {.search = Q[i], .threads = true};
        t = cpu();
        l = mail_list(&s);
        search_worst = MAX(search_worst, ms(t));
        printf("search %-28s %6d conversations %5.1f ms\n", Q[i], l.n, ms(t));
    }
    t = cpu();
    Suggestion v[8];
    mail_suggest("gar", 3, v, 8);
    printf("suggestions: %.2f ms\n", ms(t));
#ifndef __SANITIZE_ADDRESS__
    double slack = getenv("FOSTA_STRICT") ? 1 : 4; // the machine may be busy
    CHECK(worst < 20 * slack);
    CHECK(worst_text < 80 * slack);
    CHECK(change_worst < 2 * slack);
    CHECK(search_worst < 60 * slack);
#endif
    t = cpu();
    mail_shutdown();
    ops_clear();
}

// Whoever waits for a file when the demo ends hears it, once: what was made for the answer is nobody else's (413)
static int heard, heard_bad;
static void hears(const void *p, size_t n, const char *err, void *user) { heard++; heard_bad += p || n || !err || !*err || user != &heard; }
static void unanswered(void) {
    mail_init(true);
    mail_blob(1, "remote-0", hears, &heard);
    mail_remote("https://pictures.example/kazbegi.png", hears, &heard);
    mail_source(1, hears, &heard);
    mail_shutdown();
    CHECK(!heard);
    mail_init(true);
    COMES(heard == 3);
    live(.1);
    CHECK(heard == 3 && !heard_bad);
    mail_shutdown();
}

// An export that ends because its account goes, while the answer for a letter of another account is on its way: the next one may
// lie at the same address, and is not given what it has not asked for (485)
static int of_account(int account, int skip) {
    for (int i = 1; i < m.n_em; i++) if (email_live(i) && m.em[i]->account == account && !(m.em[i]->flags & F_DRAFT) && !skip--) return i;
    return 0;
}
static void late_for_another(void) {
    char dir[] = "/tmp/fosta-model-XXXXXX", a[200], b[200], err[256] = "";
    mail_init(true);
    spin(.2);
    CHECK(mkdtemp(dir));
    snprintf(a, sizeof a, "%s/a.mbox", dir), snprintf(b, sizeof b, "%s/b.mbox", dir);
    const int asked = of_account(1, 0), want[] = {of_account(1, 5), of_account(1, 6), of_account(1, 7)};
    CHECK(mail_export((int[]){asked, of_account(2, 0)}, 2, a, true, err));
    account_remove(2);
    COMES(!exports_busy());
    CHECK(access(a, F_OK));
    CHECK(mail_export(want, 3, b, true, err));
    spin(1);
    Buf t = {0};
    CHECK(read_file(b, &t) && !strstr(t.p, m.em[asked]->subject));
    for (int i = 0; i < 3; i++) CHECK(t.p && strstr(t.p, m.em[want[i]]->subject));
    buf_free(&t);
    unlink(b);
    CHECK(!rmdir(dir)); // and nothing half written
    mail_shutdown();
}
// An address book of 20 000 people (526): what each answer of the server costs does not grow with them, and in the demo no turn of the loop holds the window
static double answer_costs(int n) { // milliseconds for a hundred of them
    afresh("");
    for (int i = 0; i < n; i++) {
        char name[40];
        snprintf(name, sizeof name, "Person %d", i);
        contact_save(&(Contact){.name = name, .account = 1, .notes = ""});
    }
    CHECK(contact_count() == n && ops.n == n);
    const int first = contact_at(0)->id;
    double t = work_s();
    for (int i = 0; i < n; i++) {
        char jid[24];
        snprintf(jid, sizeof jid, "C%d", i);
        model_put_made("ContactCard", ops.v[i]->temp, jid);
    }
    t = work_s() - t;
    CHECK(contact_count() == n && contact_at(0)->id == first && model_contact(1, "C0") == contact_get(first) && contact_count() == n);
    return t * 1e5 / n;
}
static void address_book(void) {
#ifdef __SANITIZE_ADDRESS__
    enum { N = 8000 };
#else
    enum { N = 20000 };
#endif
    const double few = answer_costs(N / 10), many = answer_costs(N);
    printf("a hundred answers: %.3f ms with %d people, %.3f ms with %d\n", few, N / 10, many, N);
    CHECK(many < few * 5);
    // The server's own word of it was here before the answer: one of the two stays
    afresh("");
    contact_save(&(Contact){.name = "Nana", .account = 1, .notes = ""});
    set_str(&model_contact(1, "C7")->name, "Nana");
    model_put_made("ContactCard", ops.v[ops.n - 1]->temp, "C7");
    CHECK(contact_count() == 1 && str_eq(contact_at(0)->jid, "C7"));
    model_put_made("ContactCard", ops.v[ops.n - 1]->temp, "C8"); // told twice: nobody is called so any more
    CHECK(str_eq(contact_at(0)->jid, "C7"));
    mail_shutdown();
    for (int i = 0; i < kept_keys.n; i++) { free(kept_keys.v[i]); free(kept_json.v[i]); }
    kept_keys.n = kept_json.n = 0;
    ops_clear();
    mail_init(true);
    const int here = contact_count();
    for (int i = 0; i < N; i++) {
        char name[40];
        snprintf(name, sizeof name, "Person %d", i);
        contact_save(&(Contact){.name = name, .account = 1, .notes = ""});
    }
    double longest = 0;
    for (double end = now_s() + 60; demo_pending() && now_s() < end;) { const double t = work_s(); loop_step(.05); longest = MAX(longest, work_s() - t); }
    printf("the longest turn: %.1f ms\n", longest * 1000);
    CHECK(!demo_pending() && contact_count() == here + N && !strncmp(contact_at(0)->jid, "demo-", 5) && longest < .2); // some 50 ms: once, for the new order of the names. It was many seconds
    mail_shutdown();
}
// ── Changes of a series ─────────────────────────────────────────
// A server that keeps what the orders say, as text, and gives it back in its own words (jmap.c, take_events)
static struct { char *id, *json; } served[64];
static int served_n, served_ids;
static bool its_me(const char *email, void *user) { (void)user; return str_ieq(email, "me@post.example"); }
static int served_at(const char *id) { for (int i = 0; i < served_n; i++) if (str_eq(served[i].id, id)) return i; return -1; }
static void served_clear(void) { while (served_n) { served_n--; free(served[served_n].id); free(served[served_n].json); } }
// What both kinds of Stalwart write to the guests, as tests/stalwart/model.c has seen it: whoever has answered already is not invited to an event that is made; and where a changed day of
// a series is named no longer, or nothing is different on it, they hear that this day is cancelled. So neither may happen while it takes place
static bool its_name(const char *email, void *user) { return str_eq(email, user); }
static void guests_told(const Op *o, const char *before, const char *after) {
    Arena a = {0};
    const Json *was = before ? json_parse(&a, before, strlen(before)) : NULL, *is = json_parse(&a, after, strlen(after)), *all = json_get(is, "participants");
    CalEvent e = {0};
    if (o->quiet || o->from || !json_str(is, "organizerCalendarAddress") || !str_ends(json_str(is, "organizerCalendarAddress"), "me@post.example") || !jmap_event_from_json(is, &e, its_me, NULL)) { arena_free(&a); return; }
    for (const Json *g = !was && all ? all->child : NULL; g; g = g->next) CHECK(json_bool(json_get(g, "roles"), "owner", false) || str_eq(json_str(g, "participationStatus"), "needs-action"));
    const Json *days = json_get(was, "recurrenceOverrides"), *now = json_get(is, "recurrenceOverrides");
    bool days_only = was; // else they get the whole series, with all its days
    for (const Json *p = was ? json_parse(&a, o->json, strlen(o->json))->child : NULL; p; p = p->next) days_only &= str_starts(p->key, "recurrenceOverrides") || str_starts(p->key, "calendarIds");
    if (days_only)
        for (const Json *d = days && days->type == J_OBJ ? days->child : NULL; d; d = d->next) {
            const Json *n = json_get(now, d->key);
            const i64 day = jmap_event_occurrence(is, d->key);
            i64 t;
            if (!d->len || json_bool(d, "excluded", false) || (n && n->type == J_OBJ && n->len) || !(rrule_expand(&e, day, day + 1, &t, 1) == 1 && t == day)) continue;
            bad++; printf("the guests hear that %s is cancelled, by %.600s\n", d->key, o->json);
        }
    event_clear(&e); arena_free(&a);
}
static void serve(void) { // carries out what waits
    for (int i = 0; i < ops.n; i++) {
        Op *o = ops.v[i];
        if (!str_eq(o->kind, "CalendarEvent") && o->type != OP_ANSWER) continue;
        if (o->type == OP_PUT && !o->n) {
            char ref[16], id[16];
            snprintf(ref, sizeof ref, "#%d", o->temp); snprintf(id, sizeof id, "S%d", ++served_ids);
            CHECK(served_n < COUNT(served));
            served[served_n].id = xstrdup(id); served[served_n++].json = xstrdup(o->json);
            guests_told(o, NULL, o->json);
            calendar_made(ref, id);
            for (int k = i + 1; k < ops.n; k++) { // also a day of it: #7/2031-03-04T09:00:00
                const size_t r = strlen(ref);
                if (!ops.v[k]->n || strncmp(ops.v[k]->jids[0], ref, r) || (ops.v[k]->jids[0][r] && ops.v[k]->jids[0][r] != '/')) continue;
                char *is = xmalloc(100);
                snprintf(is, 100, "%s%s", id, ops.v[k]->jids[0] + r);
                free(ops.v[k]->jids[0]); ops.v[k]->jids[0] = is;
            }
            continue;
        }
        char whose[80] = "";
        if (o->n == 1) snprintf(whose, sizeof whose, "%.*s", o->type == OP_ANSWER ? (int)strcspn(o->jids[0], "/") : 79, o->jids[0]);
        const int at = served_at(whose);
        CHECK(at >= 0);
        if (at < 0) { printf("    nobody has %s: %s\n", o->n ? o->jids[0] : "", o->json ? o->json : "deleted"); continue; }
        if (o->type == OP_ANSWER) { // as run_answer does it
            const char *day = strchr(o->jids[0], '/');
            Arena a = {0};
            char *patch = answer_patch_json(json_parse(&a, served[at].json, strlen(served[at].json)), day ? day + 1 : NULL, json_parse(&a, o->json, strlen(o->json)), its_name, o->name), *is = patch ? object_patched_json(served[at].json, patch) : NULL;
            CHECK(patch);
            if (is) free(served[at].json), served[at].json = is;
            free(patch);
            arena_free(&a);
        } else if (o->type == OP_DEL) { free(served[at].id); free(served[at].json); served[at] = served[--served_n]; }
        else { char *now = object_patched_json(served[at].json, o->json); guests_told(o, served[at].json, now); free(served[at].json); served[at].json = now; }
    }
    ops_clear();
}
static void synced(void) { // everything comes back
    static char here[4096];
    memset(here, 0, sizeof here);
    for (int i = 0; i < served_n; i++) {
        Arena a = {0};
        const Json *j = json_parse(&a, served[i].json, strlen(served[i].json));
        CalEvent *e = model_event(1, served[i].id);
        const int calendar = e->calendar = model_calendar(1, json_get(j, "calendarIds")->child->key)->id;
        CHECK(jmap_event_from_json(j, e, its_me, NULL));
        here[e->id] = 1;
        Json **x;
        const char **when;
        const int n = jmap_event_exceptions(&a, j, &x, &when);
        for (int k = 0; k < n; k++) {
            CalEvent *d = model_event(1, arena_printf(&a, "%s/%s", served[i].id, when[k]));
            d->calendar = calendar;
            CHECK(jmap_event_from_json(x[k], d, its_me, NULL));
            d->recurrence = jmap_event_occurrence(j, when[k]);
            here[d->id] = 1;
        }
        arena_free(&a);
    }
    for (int i = 1; i < COUNT(here); i++) if (event_get(i) && !here[i]) model_event_gone(1, event_get(i)->jid);
    model_changed(CH_CALENDAR);
}
static CalEvent *meeting(const char *uid, i64 start, const char *zone, const char *rule, bool ours) { // malloc'd
    CalEvent *e = event_copy(&(CalEvent){.calendar = cal_at(0)->id, .uid = (char *)uid, .title = "T0", .zone = (char *)zone, .rrule = (char *)rule, .start = start, .end = start + 3600, .busy = true, .my_status = 1});
    vec_push(&e->guests, ((Guest){.name = xstrdup(""), .email = xstrdup(ours ? "me@post.example" : "boss@else.example"), .organizer = true, .status = 1}));
    vec_push(&e->guests, ((Guest){.name = xstrdup(""), .email = xstrdup(ours ? "guest@else.example" : "me@post.example"), .status = 1}));
    return e;
}
static void calendar_afresh(void) {
    engine_save_blob("days-out", "{}"); // another world: its days are not those of the one before
    mail_init(false);
    model_account(1, "me@post.example"); model_account(2, "work@post.example");
    model_calendar(1, "C1"); model_calendar(1, "C2"); model_calendar(2, "C9");
    cal_at(0)->is_default = true;
    model_changed(CH_CALENDAR | CH_ACCOUNTS);
    ops_clear(); served_clear();
}

static i64 days_utc(int y, int m_, int d) { return civil_days(y, m_, d) * 86400; }
static i64 there(const char *t) { int o[5] = {0}; sscanf(t, "%d-%d-%d %d:%d", o, o + 1, o + 2, o + 3, o + 4); return zone_to_utc("Europe/Berlin", o[0], o[1], o[2], o[3], o[4], 0); }
static int all_days(char *out, size_t max) { // "4 Mar 09:00 T0, …" in Berlin, all day without a clock
    static Occurrence o[400];
    const int n = cal_range(there("2031-01-01 0:00"), there("2032-01-01 0:00"), o, COUNT(o));
    size_t k = 0;
    if (max) *out = 0;
    for (int i = 0; i < n && k + 40 < max; i++) {
        const CalEvent *e = event_get(o[i].event);
        int t[6];
        zone_from_utc(e->all_day ? "UTC" : "Europe/Berlin", o[i].start, t);
        k += (size_t)snprintf(out + k, max - k, e->all_day ? "%s%d.%d. %s" : "%s%d.%d. %s %d:%02d", i ? ", " : "", t[2], t[1], e->title, t[3], t[4]);
    }
    return n;
}
#define DAYS(want) do { char is_[4000]; all_days(is_, sizeof is_); SAME(is_, want); serve(); synced(); all_days(is_, sizeof is_); SAME(is_, want); } while (0) // here, and as the server gives it back
static int put(const char *start, const char *rule, bool ours) { CalEvent *e = meeting("u1", there(start), "Europe/Berlin", rule, ours); const int id = event_save(e, 0, 0); event_free(e); serve(); synced(); return id; }
static CalEvent *day_of(int id, const char *start) { CalEvent *e = event_copy(event_get(id)); const i64 len = e->end - e->start; e->start = e->all_day ? there(start) / 86400 * 86400 : there(start); e->end = e->start + len; return e; } // malloc'd; as the form opens it
static void changed_to(CalEvent *e, const char *start, const char *title, int scope, const char *occurrence) { // takes e
    if (start) { const i64 len = e->end - e->start; e->start = there(start); e->end = e->start + len; }
    if (title) set_str(&e->title, title);
    event_save(e, scope, occurrence ? there(occurrence) : 0);
    event_free(e);
}
static CalEvent asked_for(const char *uid, const char *title, const char *start, const char *day, int sequence) {
    CalEvent *e = meeting(uid, there(start), "Europe/Berlin", NULL, false), v = *e;
    free(e);
    set_str(&v.title, title);
    v.guests.v[1].status = 0; v.my_status = 0; v.calendar = 0; v.sequence = sequence;
    v.recurrence = day ? there(day) : 0;
    return v;
}
static void series_changed(void) {
    int id;
    CalEvent *e;
    // 4: moved by its date, all of them. 14: over the night when the clocks go forward, with a changed and a deleted day
    calendar_afresh(); id = put("2031-03-18 9:00", "FREQ=WEEKLY;BYDAY=TU;COUNT=4", false);
    changed_to(day_of(id, "2031-04-01 9:00"), "2031-04-01 11:00", "Other", 1, "2031-04-01 9:00");
    event_delete(id, 1, there("2031-04-08 9:00"));
    DAYS("18.3. T0 9:00, 25.3. T0 9:00, 1.4. Other 11:00");
    changed_to(day_of(id, "2031-03-25 9:00"), "2031-03-26 9:00", NULL, 0, "2031-03-25 9:00");
    DAYS("19.3. T0 9:00, 26.3. T0 9:00, 2.4. Other 11:00");
    act_undo(NULL, 0); DAYS("18.3. T0 9:00, 25.3. T0 9:00, 1.4. Other 11:00");
    act_redo(NULL, 0); DAYS("19.3. T0 9:00, 26.3. T0 9:00, 2.4. Other 11:00");
    mail_shutdown();
    // 5: as the server writes the rule, a new title for this and later ones: ten stay ten, and what is private stays so. The last day of a COUNT stays also when a later one had been deleted
    calendar_afresh(); id = put("2031-03-04 9:00", "FREQ=WEEKLY;BYDAY=TU;COUNT=6", true);
    SAME(event_get(id)->rrule, "FREQ=WEEKLY;COUNT=6;BYDAY=TU");
    event_delete(id, 1, there("2031-04-01 9:00"));
    e = day_of(id, "2031-03-18 9:00"); set_str(&e->rrule, "FREQ=WEEKLY;BYDAY=TU;COUNT=6"); // in the words of the form
    changed_to(e, NULL, "New", 2, "2031-03-18 9:00");
    DAYS("4.3. T0 9:00, 11.3. T0 9:00, 18.3. New 9:00, 25.3. New 9:00, 8.4. New 9:00");
    e = event_copy(event_get(event_by("New"))); set_str(&e->rrule, "FREQ=WEEKLY;BYDAY=TU;COUNT=4;WKST=MO"); vec_push(&e->alarms, 30);
    CHECK(!event_save_hears(e, 0, 0)); event_save(e, 0, 0); event_free(e); CHECK(ops.n == 1 && !loud());
    mail_shutdown();
    // 9: all day, from a later one on: the first ones stay, and so does what is deleted; and back
    calendar_afresh(); id = put("2031-03-04 9:00", "FREQ=WEEKLY;BYDAY=TU;COUNT=5", false);
    event_delete(id, 1, there("2031-03-25 9:00"));
    e = day_of(id, "2031-03-18 9:00"); e->all_day = true; e->start = days_utc(2031, 3, 18); e->end = e->start + 86400;
    event_save(e, 0, there("2031-03-18 9:00")); event_free(e);
    DAYS("4.3. T0, 11.3. T0, 18.3. T0, 1.4. T0");
    e = event_copy(event_get(id)); e->all_day = false; set_str(&e->zone, "Europe/Berlin"); e->start = there("2031-04-01 10:00"); e->end = e->start + 3600;
    event_save(e, 0, days_utc(2031, 4, 1)); event_free(e);
    DAYS("4.3. T0 10:00, 11.3. T0 10:00, 18.3. T0 10:00, 1.4. T0 10:00");
    mail_shutdown();
    // 10: this and later ones, with a changed day among them, which keeps its own hour and takes the new name
    calendar_afresh(); id = put("2031-03-24 9:00", "FREQ=DAILY;COUNT=5", false);
    changed_to(day_of(id, "2031-03-27 9:00"), "2031-03-27 11:00", NULL, 1, "2031-03-27 9:00");
    changed_to(day_of(id, "2031-03-26 9:00"), "2031-03-30 9:00", "New", 2, "2031-03-26 9:00");
    DAYS("24.3. T0 9:00, 25.3. T0 9:00, 30.3. New 9:00, 31.3. New 11:00, 1.4. New 9:00");
    // 17: it ends earlier, and the changed day that lies after the end goes with the others
    id = event_find_uid(event_get(event_by("New"))->uid);
    e = event_copy(event_get(id)); set_str(&e->rrule, "FREQ=DAILY;COUNT=1"); event_save(e, 0, there("2031-03-30 9:00")); event_free(e);
    DAYS("24.3. T0 9:00, 25.3. T0 9:00, 30.3. New 9:00");
    mail_shutdown();
    // 20: single dates beside the rule go along, and are of one series only
    calendar_afresh();
    e = meeting("u1", there("2031-03-04 9:00"), "Europe/Berlin", "FREQ=WEEKLY;COUNT=3\nRDATE:20310306T080000Z,20310313T080000Z", false); id = event_save(e, 0, 0); event_free(e);
    char is[1000];
    changed_to(day_of(id, "2031-03-04 9:00"), "2031-03-04 10:00", NULL, 0, "2031-03-04 9:00"); all_days(is, sizeof is); SAME(is, "4.3. T0 10:00, 6.3. T0 10:00, 11.3. T0 10:00, 13.3. T0 10:00, 18.3. T0 10:00");
    changed_to(day_of(id, "2031-03-11 10:00"), NULL, "New", 2, "2031-03-11 10:00"); all_days(is, sizeof is); SAME(is, "4.3. T0 10:00, 6.3. T0 10:00, 11.3. New 10:00, 13.3. New 10:00, 18.3. New 10:00");
    ops_clear(); mail_shutdown();
    // 22: a changed day is moved to another calendar: its series goes along, and Undo brings back both
    calendar_afresh(); id = put("2031-03-04 9:00", "FREQ=DAILY;COUNT=3", true);
    changed_to(day_of(id, "2031-03-05 9:00"), "2031-03-05 11:00", "Other", 1, "2031-03-05 9:00"); serve(); synced();
    e = event_copy(event_get(event_by("Other"))); e->calendar = cal_at(1)->id;
    CHECK(!event_save_hears(e, 0, 0)); event_save(e, 0, 0); event_free(e);
    CHECK(!loud() && event_get(event_by("Other"))->calendar == cal_at(1)->id && event_get(id)->calendar == cal_at(1)->id);
    DAYS("4.3. T0 9:00, 5.3. Other 11:00, 6.3. T0 9:00");
    act_undo(NULL, 0); CHECK(event_get(event_by("Other"))->calendar == cal_at(0)->id && event_get(id)->calendar == cal_at(0)->id);
    DAYS("4.3. T0 9:00, 5.3. Other 11:00, 6.3. T0 9:00");
    // And the last days of a series: nothing is left behind that nobody sees
    for (int i = 4; i < 7; i++) { char t[24]; snprintf(t, sizeof t, "2031-03-%d 9:00", i); event_delete(id, 1, there(t)); }
    CHECK(op_last(OP_DEL) && loud()); serve(); CHECK(!served_n);
    mail_shutdown(); served_clear();
}
static void days_asked_for(void) { // 1 and 8
    int id;
    calendar_afresh(); id = put("2031-03-04 9:00", "FREQ=DAILY;COUNT=4", false);
    changed_to(day_of(id, "2031-03-05 9:00"), "2031-03-05 11:00", "Other", 1, "2031-03-05 9:00"); serve(); synced();
    CalEvent off = asked_for("u1", "Other", "2031-03-05 11:00", "2031-03-05 9:00", 9);
    off.cancelled = true;
    for (int i = 0; i < 2; i++) { event_called_off(&off); DAYS("4.3. T0 9:00, 6.3. T0 9:00, 7.3. T0 9:00"); } // the changed day alone; and twice does no more
    off.recurrence = there("2031-03-06 9:00"); event_called_off(&off); DAYS("4.3. T0 9:00, 7.3. T0 9:00");
    off.recurrence = there("2031-03-20 9:00"); event_called_off(&off); CHECK(!ops.n); DAYS("4.3. T0 9:00, 7.3. T0 9:00"); // one that there is not
    mail_shutdown();
    // Asked for two single days of a series that is not here
    calendar_afresh();
    CalEvent one = asked_for("s", "One", "2031-03-04 9:00", "2031-03-04 9:00", 0), two = asked_for("s", "Two", "2031-03-11 12:00", "2031-03-11 9:00", 1), all = asked_for("s", "All", "2031-03-04 9:00", NULL, 5);
    CHECK(!event_known(&one) && event_answer_to(&one, 1, NULL)); DAYS("4.3. One 9:00");
    CHECK(event_known(&one) && !event_known(&two) && event_get(event_known(&one))->recurrence == one.recurrence && event_version(&one) == 0);
    CHECK(event_answer_to(&two, 2, NULL)); DAYS("4.3. One 9:00, 11.3. Two 12:00");
    CHECK(served_n == 1 && event_known(&one) != event_known(&two) && event_get(event_known(&one))->my_status == 1 && event_get(event_known(&two))->my_status == 2);
    CHECK(event_find(1, "s", two.recurrence) == event_known(&two));
    CHECK(event_answer(event_known(&one), 3, NULL)); serve(); synced(); CHECK(event_get(event_known(&one))->my_status == 3 && event_get(event_known(&two))->my_status == 2);
    // One is called off, then a third that we never had, then the other
    CalEvent gone = two;
    gone.cancelled = true; gone.sequence = 7; gone.recurrence = there("2031-03-18 9:00"); event_called_off(&gone); DAYS("4.3. One 9:00, 11.3. Two 12:00");
    gone.recurrence = one.recurrence; event_called_off(&gone); DAYS("11.3. Two 12:00");
    gone.recurrence = two.recurrence; event_called_off(&gone); DAYS(""); CHECK(!served_n);
    // The first alone is known by its day after a sync too; then all of them are asked for, and take its place
    CHECK(event_answer_to(&one, 1, NULL)); serve(); CHECK(strstr(served[0].json, "\"recurrenceId\":\"2031-03-04T09:00:00\"") && strstr(served[0].json, "\"recurrenceIdTimeZone\":\"Europe/Berlin\"")); synced();
    CHECK(event_get(event_known(&one))->recurrence == one.recurrence && !event_series(event_get(event_known(&one))));
    set_str(&all.rrule, "FREQ=WEEKLY;COUNT=3");
    CHECK(event_answer_to(&all, 1, NULL)); DAYS("4.3. All 9:00, 11.3. All 9:00, 18.3. All 9:00"); CHECK(served_n == 1);
    event_clear(&one); event_clear(&two); event_clear(&all); event_clear(&off);
    mail_shutdown(); served_clear();
}
// 2, 3 and 19: every kind of order, for every kind of event: whoever is named before gets a letter, and nobody else, also when it is undone and done again
static void who_hears(void) {
    enum { DEL_ONE, DEL_LATER, DEL_ALL, DEL_DAY, TITLE, TITLE_ONE, TITLE_LATER, TITLE_DAY, REMINDER, REMINDER_ONE, REMINDER_DAY, DRAGGED, CALENDAR, ACCOUNT, DEL_CALENDAR, KINDS };
    int letters = 0, kept = 0;
    for (int k = 0; k < KINDS * 2 * 4 * 2 * 2 * 2; k++) {
        const int kind = k % KINDS, status = k / KINDS / 2 % 4;
        const bool ours = k / KINDS % 2, over = k / KINDS / 8 % 2, single = k / KINDS / 16 % 2, silent = k / KINDS / 32;
        if (single && (kind == DEL_ONE || kind == DEL_LATER || kind == DEL_DAY || (kind >= TITLE_ONE && kind <= TITLE_DAY) || kind == REMINDER_ONE || kind == REMINDER_DAY)) continue;
        calendar_afresh();
        const i64 start = clock_now() / 86400 * 86400 + (over ? -40 : 5) * 86400 + 36000, second = start + 86400, third = second + 86400;
        CalEvent *e = meeting("u1", start, "UTC", single ? NULL : "FREQ=DAILY;COUNT=5", ours);
        if (!ours) e->guests.v[1].status = e->my_status = status;
        if (silent) cal_take(&e, 1, e->calendar); else event_save(e, 0, 0);
        event_free(e);
        const int id = event_find_uid("u1");
        if (!single) { act_quiet = true; e = event_copy(event_get(id)); e->start = third + 7200; e->end = e->start + 3600; event_save(e, 1, third); event_free(e); act_quiet = false; }
        serve(); if (!silent) synced(); // what came silently is known as such in this run
        const int day = event_find(1, "u1", third);
        e = event_copy(event_get(kind == TITLE_DAY || kind == REMINDER_DAY || kind == DEL_DAY ? day : id));
        int scope = 0, guests = 0, hosts = 0;
        i64 occurrence = 0;
        if (kind == TITLE_ONE || kind == REMINDER_ONE || kind == TITLE_LATER) { scope = kind == TITLE_LATER ? 2 : 1; occurrence = second; e->start = second; e->end = second + 3600; }
        if (kind >= TITLE && kind <= TITLE_DAY) set_str(&e->title, "Another");
        if (kind >= REMINDER && kind <= REMINDER_DAY) vec_push(&e->alarms, 45);
        if (kind == DRAGGED) { occurrence = single ? 0 : start; e->start += 1800; e->end += 1800; }
        if (kind == CALENDAR) e->calendar = cal_at(1)->id;
        if (kind == ACCOUNT) e->calendar = cal_at(2)->id;
        Hears said;
        if (kind <= DEL_DAY) {
            scope = kind == DEL_ONE ? 1 : kind == DEL_LATER ? 2 : kind == DEL_DAY ? 1 : 0; occurrence = single ? 0 : second;
            said = event_delete_hears(e->id, scope, occurrence);
            event_delete(e->id, scope, occurrence);
        } else if (kind == DEL_CALENDAR) {
            cal_delete_hears(e->calendar, &guests, &hosts);
            said = guests ? HEARS_GUESTS : hosts ? HEARS_ORGANISER : HEARS_NOBODY;
            CHECK(guests + hosts <= 1); // a series is one
            const int from = e->calendar;
            cal_delete(from, false); for (int i = 0; i < ops.n; i++) CHECK(ops.v[i]->quiet || str_eq(ops.v[i]->kind, "Calendar"));
            CHECK(!act_hears(true, NULL)); act_undo(NULL, 0); for (int i = 0; i < ops.n; i++) CHECK(ops.v[i]->quiet || str_eq(ops.v[i]->kind, "Calendar"));
            ops_clear();
            cal_delete(from, true);
        } else { said = event_save_hears(e, scope, occurrence); event_save(e, scope, occurrence); }
        event_free(e);
        for (int round = 0; round < 3; round++) {
            bool out = false;
            for (int i = 0; i < ops.n; i++) out |= !ops.v[i]->quiet && !ops.v[i]->from && !str_eq(ops.v[i]->kind, "Calendar"); // what moves to another account is never told (put_object)
            CHECK(ops.n && out == !!said);
            if (out != !!said) printf("    kind %d, %s, status %d%s%s%s, round %d: said %d\n", kind, ours ? "ours" : "theirs", status, over ? ", over" : "", single ? ", once" : "", silent ? ", from a file" : "", round, said);
            CHECK(said != (ours ? HEARS_ORGANISER : HEARS_GUESTS));
            if (!round) { // what is right, by what both kinds of Stalwart do
                const bool gone = kind <= DEL_DAY || kind == DEL_CALENDAR;
                const bool want = over ? false : ours ? kind != REMINDER && kind != REMINDER_ONE && kind != REMINDER_DAY && kind != CALENDAR && kind != ACCOUNT && !(silent && (kind == DEL_ALL || kind == DEL_CALENDAR))
                                  : gone && kind != DEL_LATER && (status == 1 || status == 3) && !silent;
                CHECK(!!said == want);
                if (!!said != want) printf("    kind %d, %s, status %d%s%s%s: said %d\n", kind, ours ? "ours" : "theirs", status, over ? ", over" : "", single ? ", once" : "", silent ? ", from a file" : "", said);
                if (said) letters++; else kept++;
            }
            ops_clear();
            if (round == 2) break;
            said = act_hears(!round, NULL);
            CHECK(round ? act_redo(NULL, 0) : act_undo(NULL, 0));
        }
        mail_shutdown(); ops_clear();
    }
    CHECK(letters > 40 && kept > 100);
    served_clear();
}

// What came from elsewhere since, single dates beside a rule, a newer version from a file or a letter (830 to 835)
static void changed_there(const char *patch) { char *now = object_patched_json(served[0].json, patch); free(served[0].json); served[0].json = now; synced(); }
static void guest_says(const char *status, const char *place) {
    Arena a = {0};
    const Json *p = json_get(json_parse(&a, served[0].json, strlen(served[0].json)), "participants");
    char t[300] = "{}";
    for (const Json *w = p ? p->child : NULL; w; w = w->next) if (str_ends(json_str(w, "calendarAddress"), "guest@else.example")) snprintf(t, sizeof t, "{\"participants/%s/participationStatus\":\"%s\",\"locations\":{\"1\":{\"name\":\"%s\"}}}", w->key, status, place);
    changed_there(t);
    arena_free(&a);
}
static void since_then(void) {
    // A guest says no, the place is changed and a day deleted on another computer: Undo of the title, and Redo, leave all that alone
    calendar_afresh();
    int id = put("2031-03-04 9:00", "FREQ=WEEKLY;COUNT=4", true);
    changed_to(event_copy(event_get(id)), NULL, "New", 0, NULL); serve(); synced();
    guest_says("declined", "Hall"); changed_there("{\"recurrenceOverrides\":{\"2031-03-11T09:00:00\":{\"excluded\":true}}}");
    for (int i = 0; i < 2; i++) {
        CHECK(i ? act_redo(NULL, 0) : act_undo(NULL, 0));
        for (int k = 0; k < 2; k++) { const CalEvent *e = event_get(id); CHECK(e->guests.n == 2 && e->guests.v[1].status + e->guests.v[0].status == 3); SAME(e->place, "Hall"); SAME(e->title, i ? "New" : "T0"); CHECK(e->exdates.n == 1); serve(); synced(); }
    }
    // Undo of a new hour: the deleted day goes along
    CalEvent *e = event_copy(event_get(id)); e->start += 3600; e->end += 3600; event_save(e, 0, event_get(id)->start); event_free(e); serve(); synced();
    changed_there("{\"recurrenceOverrides/2031-03-18T10:00:00\":{\"excluded\":true}}");
    DAYS("4.3. New 10:00, 25.3. New 10:00"); act_undo(NULL, 0); DAYS("4.3. New 9:00, 25.3. New 9:00");
    // A day that is deleted here comes back, one that was deleted elsewhere does not; and a guest who was asked there stays
    event_delete(id, 1, there("2031-03-25 9:00")); serve(); synced();
    changed_there("{\"participants/p9\":{\"@type\":\"Participant\",\"calendarAddress\":\"mailto:third@else.example\",\"roles\":{\"attendee\":true},\"participationStatus\":\"needs-action\"}}");
    act_undo(NULL, 0); DAYS("4.3. New 9:00, 25.3. New 9:00"); CHECK(event_get(id)->guests.n == 3);
    // It is deleted there: Undo of an older change does not make it anew, and nobody is asked to come
    changed_to(event_copy(event_get(id)), NULL, "Once more", 0, NULL); serve(); synced();
    served_clear(); synced(); CHECK(!event_get(id) && !act_hears(true, NULL)); act_undo(NULL, 0); CHECK(!ops.n && !event_by("New"));
    mail_shutdown();
    // This and later ones, from a single date beside the rule on: the others keep their weekday, their date and their number (831)
    static const struct { const char *rule, *day, *want; } CUT[] = {
        {"FREQ=WEEKLY;COUNT=5\nRDATE:20310313T080000Z", "2031-03-13 9:00", "4.3. T0 9:00, 11.3. T0 9:00, 13.3. New 9:00, 18.3. New 9:00, 25.3. New 9:00, 1.4. New 9:00"},
        {"FREQ=WEEKLY;INTERVAL=2;COUNT=4\nRDATE:20310311T080000Z", "2031-03-11 9:00", "4.3. T0 9:00, 11.3. New 9:00, 18.3. New 9:00, 1.4. New 9:00, 15.4. New 9:00"},
        {"FREQ=MONTHLY;COUNT=4\nRDATE:20310320T080000Z", "2031-03-20 9:00", "4.3. T0 9:00, 20.3. New 9:00, 4.4. New 9:00, 4.5. New 9:00, 4.6. New 9:00"}};
    for (int i = 0; i < COUNT(CUT); i++) {
        calendar_afresh();
        id = put("2031-03-04 9:00", CUT[i].rule, false);
        changed_to(day_of(id, CUT[i].day), NULL, "New", 2, CUT[i].day);
        DAYS(CUT[i].want);
        mail_shutdown();
    }
    // A newer version out of a file: the day that had been changed stands there once, by its new name (832)
    calendar_afresh();
    e = meeting("f", there("2031-03-04 9:00"), "Europe/Berlin", "FREQ=WEEKLY;COUNT=4", false);
    CalEvent *d = meeting("f", there("2031-03-11 15:00"), "Europe/Berlin", NULL, false);
    set_str(&d->title, "Day");
    for (int hour = 9; hour < 11; hour++) {
        char at[24];
        snprintf(at, sizeof at, "2031-03-04 %d:00", hour); e->start = there(at); e->end = e->start + 3600; e->sequence = d->sequence = hour;
        snprintf(at, sizeof at, "2031-03-11 %d:00", hour); d->recurrence = there(at);
        CalEvent *v[] = {event_copy(e), event_copy(d)};
        cal_take(v, 2, cal_at(0)->id);
        event_free(v[0]), event_free(v[1]);
        DAYS(hour == 9 ? "4.3. T0 9:00, 11.3. Day 15:00, 18.3. T0 9:00, 25.3. T0 9:00" : "4.3. T0 10:00, 11.3. Day 15:00, 18.3. T0 10:00, 25.3. T0 10:00");
    }
    event_free(e), event_free(d);
    mail_shutdown();
    // It only begins a week later, or on another weekday, out of a file and by a letter: the day that was changed is still that day, moves with the others, or is none any more
    static const struct { const char *start, *rule, *want; } NEWER[] = {
        {"2031-03-11 9:00", "FREQ=WEEKLY;COUNT=3", "11.3. Day 15:00, 18.3. T0 9:00, 25.3. T0 9:00"}, {"2031-03-11 10:00", "FREQ=WEEKLY;COUNT=3", "11.3. Day 16:00, 18.3. T0 10:00, 25.3. T0 10:00"},
        {"2031-03-05 9:00", "FREQ=WEEKLY;COUNT=4", "5.3. T0 9:00, 12.3. Day 15:00, 19.3. T0 9:00, 26.3. T0 9:00"}, {"2031-03-18 9:00", "FREQ=WEEKLY;COUNT=2", "18.3. T0 9:00, 25.3. T0 9:00"}};
    for (int i = 0; i < COUNT(NEWER) * 2; i++) {
        const bool letter = i % 2;
        calendar_afresh();
        CalEvent all = asked_for("s", "T0", "2031-03-04 9:00", NULL, 1), one = asked_for("s", "Day", "2031-03-11 15:00", "2031-03-11 9:00", 1);
        set_str(&all.rrule, "FREQ=WEEKLY;COUNT=4");
        if (letter) CHECK(event_answer_to(&all, 1, NULL)); else { CalEvent *v[] = {event_copy(&all), event_copy(&one)}; cal_take(v, 2, cal_at(0)->id); event_free(v[0]), event_free(v[1]); }
        serve(); synced();
        if (letter) CHECK(event_answer_to(&one, 1, NULL));
        serve(); synced();
        DAYS("4.3. T0 9:00, 11.3. Day 15:00, 18.3. T0 9:00, 25.3. T0 9:00");
        all.start = there(NEWER[i / 2].start), all.end = all.start + 3600, all.sequence = 2;
        set_str(&all.rrule, NEWER[i / 2].rule);
        if (letter) CHECK(event_answer_to(&all, 1, NULL)); else { CalEvent *v = event_copy(&all); cal_take(&v, 1, cal_at(0)->id); event_free(v); }
        DAYS(NEWER[i / 2].want);
        event_clear(&all), event_clear(&one);
        mail_shutdown();
    }
    // Another day, all of them, for a rule by "the second Sunday": every one moves, not only the first (833)
    static const struct { const char *rule, *from, *to, *want; } NTH[] = {
        {"FREQ=YEARLY;BYMONTH=5;BYDAY=2SU", "2031-05-11 9:00", "2031-05-12 9:00", "2031-05-12 2032-05-10 2033-05-09"},
        {"FREQ=MONTHLY;BYDAY=FR;BYSETPOS=-1", "2031-03-28 9:00", "2031-03-27 9:00", "2031-03-27 2031-04-24 2031-05-29"},
        {"FREQ=MONTHLY;BYDAY=TU;BYSETPOS=2", "2031-03-11 9:00", "2031-03-12 9:00", "2031-03-12 2031-04-09 2031-05-14"},
        {"FREQ=MONTHLY;BYDAY=2TU", "2031-03-11 9:00", "2031-03-12 9:00", "2031-03-12 2031-04-09 2031-05-14"},
        {"FREQ=MONTHLY;BYDAY=2TU,4TU", "2031-03-11 9:00", "2031-03-12 9:00", "2031-03-12 2031-03-26 2031-04-09"}, {"FREQ=MONTHLY;BYDAY=TU", "2031-03-04 9:00", "2031-03-05 9:00", "2031-03-05 2031-03-12 2031-03-19"},
        {"FREQ=MONTHLY;BYMONTHDAY=11,25", "2031-03-11 9:00", "2031-03-12 9:00", "2031-03-12 2031-03-26 2031-04-12"}, {"FREQ=MONTHLY;BYMONTHDAY=-1", "2031-03-31 9:00", "2031-04-01 9:00", "2031-04-01 2031-05-01 2031-06-01"},
        {"FREQ=MONTHLY;BYMONTHDAY=-1", "2031-03-31 9:00", "2031-03-30 9:00", "2031-03-30 2031-04-29 2031-05-30"}};
    for (int i = 0; i < COUNT(NTH); i++) {
        calendar_afresh();
        id = put(NTH[i].from, NTH[i].rule, false);
        changed_to(day_of(id, NTH[i].from), NTH[i].to, NULL, 0, NTH[i].from); serve(); synced();
        char is[80] = "";
        i64 t[3];
        for (int k = 0, n = rrule_expand(event_get(id), 0, INT64_C(1) << 40, t, 3); k < n; k++) { int o[6]; zone_from_utc("Europe/Berlin", t[k], o); snprintf(is + strlen(is), sizeof is - strlen(is), "%s%04d-%02d-%02d", k ? " " : "", o[0], o[1], o[2]); }
        SAME(is, NTH[i].want);
        mail_shutdown();
    }
    // A changed day that the rule does not give any more: the server names it as a single date, and an Undo of something else does not delete it there (837)
    calendar_afresh();
    id = put("2031-03-31 9:00", "FREQ=MONTHLY;COUNT=5;BYDAY=MO,TU,WE,TH,FR;BYSETPOS=-1", false);
    changed_to(day_of(id, "2031-04-30 9:00"), "2031-04-30 11:00", "Other", 1, "2031-04-30 9:00");
    changed_to(day_of(id, "2031-03-31 9:00"), "2031-04-01 9:00", NULL, 0, "2031-03-31 9:00"); serve();
    char before[1000]; all_days(before, sizeof before); CHECK(strstr(before, "Other"));
    changed_to(day_of(id, "2031-05-30 9:00"), NULL, "New", 2, "2031-05-30 9:00"); serve(); synced();
    act_undo(NULL, 0); DAYS(before);
    mail_shutdown();
    // A server keeps one rule: what a second one gives is not lost (834)
    calendar_afresh(); put("2031-03-04 9:00", "FREQ=WEEKLY;COUNT=2\nFREQ=MONTHLY;COUNT=3", false); DAYS("4.3. T0 9:00, 11.3. T0 9:00, 4.4. T0 9:00, 4.5. T0 9:00"); mail_shutdown();
    // The organiser takes a day out, in a newer letter that says nothing else: it is news, also where that day had been changed (835)
    for (int day = 0; day < 2; day++) {
        calendar_afresh();
        CalEvent all = asked_for("s", "All", "2031-03-04 9:00", NULL, 0), one = asked_for("s", "Day", "2031-03-11 15:00", "2031-03-11 9:00", 1);
        set_str(&all.rrule, "FREQ=WEEKLY;COUNT=3");
        CHECK(event_answer_to(&all, 1, NULL)); serve(); synced();
        if (day) CHECK(event_answer_to(&one, 1, NULL));
        serve(); synced();
        CHECK(event_version(&all) <= 0);
        all.sequence = 2; vec_push(&all.exdates, there("2031-03-11 9:00"));
        CHECK(event_version(&all) == 1 && event_answer_to(&all, 1, NULL));
        DAYS("4.3. All 9:00, 18.3. All 9:00");
        CHECK(event_version(&all) == 0);
        event_delete(event_find_uid("s"), 1, there("2031-03-18 9:00")); serve(); synced(); CHECK(event_version(&all) == 0); // one that we deleted ourselves is none
        event_clear(&all), event_clear(&one);
        mail_shutdown();
    }
    // 836: does it still begin then?
    calendar_afresh(); id = put("2031-03-04 9:00", "FREQ=DAILY;COUNT=4", false); event_delete(id, 1, there("2031-03-05 9:00")); changed_to(day_of(id, "2031-03-06 9:00"), "2031-03-06 11:00", NULL, 1, "2031-03-06 9:00");
    CHECK(event_begins(event_get(id), there("2031-03-04 9:00")) && !event_begins(event_get(id), there("2031-03-05 9:00")) && !event_begins(event_get(id), there("2031-03-06 9:00")) && event_begins(event_get(id), there("2031-03-07 9:00")));
    mail_shutdown(); served_clear();
}

// A plain list of days beside the model: what each edit says is done to it by hand, by dates and clocks
typedef struct { i64 slot, at; int len, title, alarm; bool all_day, gone; const char *zone; int series; } PDay; // minutes on the wall: where its rule has it, and where it is. len in seconds
typedef struct { int len, title, alarm; bool all_day; const char *zone; char uid[40]; } PSeries;
typedef struct { PDay day[420]; int n; PSeries series[40]; int series_n; } Plain;
static u32 dice_at;
static int day_dice(int n) { dice_at = dice_at * 1103515245u + 12345u; return (int)((dice_at >> 12) % (u32)n); }
static i64 midnight(i64 wall) { return wall / 1440 * 1440; }
static i64 at_wall(i64 wall, const char *zone, bool all_day) { return all_day ? wall / 1440 * 86400 : zone_to_utc(zone, 1970, 1, 1 + (int)(wall / 1440), 0, (int)(wall % 1440), 0); }
static i64 pday_start(const PDay *d) { return at_wall(d->at, d->zone, d->all_day); }
static i64 slot_start(const Plain *p, const PDay *d) { const PSeries *s = &p->series[d->series]; return at_wall(d->slot, s->zone, s->all_day); }
static bool its_time(const PSeries *s, const PDay *d) { return d->at == d->slot && d->all_day == s->all_day && (d->all_day || d->zone == s->zone); }
static i64 first_slot(const Plain *p, int series) { i64 t = INT64_MAX; for (int i = 0; i < p->n; i++) if (p->day[i].series == series) t = MIN(t, p->day[i].slot); return t; }
enum { AT_TEN = 600 };
static i64 moved(i64 wall, bool was_all, bool is_all, int days, int minutes) { return is_all ? midnight(wall) + days * 1440 : was_all ? midnight(wall) + days * 1440 + AT_TEN : wall + days * 1440 + minutes; }
static void by_series(PDay *d, const PSeries *s) { // a changed day is told by the clock of its series, beside whole days by the one here: not every server keeps a zone for one day. The moment is the same
    const char *z = s->all_day ? "Asia/Tbilisi" : s->zone;
    if (d->all_day || str_eq(z, d->zone)) return;
    d->at = event_wall(&(CalEvent){.zone = (char *)z}, pday_start(d)) / 60;
    d->zone = z;
}
static void series_become(Plain *p, int from, i64 since, int to, PSeries is, int days, int minutes, int dates) { // its days from `since` on, with what each has of its own; dates: by how many the date of the one that was moved has changed
    const PSeries was = p->series[from];
    p->series[to] = is;
    for (int i = 0; i < p->n; i++) {
        PDay *d = &p->day[i];
        if (d->series != from || d->slot < since) continue;
        const bool time = its_time(&was, d), as_all = d->all_day == was.all_day, had_all = d->all_day;
        const int len = d->len;
        d->series = to;
        d->slot = moved(d->slot, was.all_day, is.all_day, days, minutes);
        if (as_all) d->all_day = is.all_day;
        d->at = time ? d->slot : as_all ? moved(d->at, had_all, d->all_day, days, minutes) : d->at + dates * 1440;
        if (as_all && len == was.len) d->len = is.len;
        else if (as_all && had_all != d->all_day) d->len = d->all_day ? MAX((len + 86399) / 86400, 1) * 86400 : is.len;
        if (d->title == was.title) d->title = is.title;
        if (d->alarm == was.alarm) d->alarm = is.alarm;
        if (d->zone == was.zone || had_all) d->zone = is.zone; // one that lasts all day is in none
        by_series(d, &is);
    }
}
typedef struct { i64 start, end; int title, alarm; bool all_day; } Seen;
static int by_seen(const void *a, const void *b) { const Seen *x = a, *y = b; return x->start != y->start ? (x->start > y->start) - (x->start < y->start) : x->end != y->end ? (x->end > y->end) - (x->end < y->end) : x->title != y->title ? x->title - y->title : x->alarm != y->alarm ? x->alarm - y->alarm : x->all_day - y->all_day; }
static bool as_plain(const Plain *p, i64 from, i64 to, const char *what, u32 seed, int turn) {
    static Seen want[500], got[500];
    static Occurrence o[1000];
    int w = 0, g = cal_range(from, to, o, COUNT(o)), k = 0;
    for (int i = 0; i < p->n; i++) { const PDay *d = &p->day[i]; const i64 s = pday_start(d); if (!d->gone && s >= from && s < to && w < COUNT(want)) want[w++] = (Seen){s, s + d->len, d->title, d->alarm, d->all_day}; }
    for (int i = 0; i < g && k < COUNT(got); i++) { const CalEvent *e = event_get(o[i].event); if (o[i].start >= from) got[k++] = (Seen){o[i].start, o[i].end, atoi(e->title + 1), e->alarms.n ? e->alarms.v[0] : 0, e->all_day}; }
    qsort(want, (size_t)w, sizeof *want, by_seen); qsort(got, (size_t)k, sizeof *got, by_seen);
    bool same = w == k;
    for (int i = 0; same && i < w; i++) same = !by_seen(&want[i], &got[i]) && want[i].alarm == got[i].alarm && want[i].all_day == got[i].all_day;
    if (same) return true;
    printf("story %u, turn %d, after %s: %d days, not %d\n", seed, turn, what, k, w);
    for (int i = 0, x = 0, shown = 0; (i < w || x < k) && shown < 6;) {
        const int c = i >= w ? 1 : x >= k ? -1 : by_seen(&want[i], &got[x]);
        if (!c && want[i].alarm == got[x].alarm && want[i].all_day == got[x].all_day) { i++, x++; continue; }
        const Seen *s = c <= 0 ? &want[i] : &got[x];
        char t[24];
        time_iso(t, s->start);
        printf("    %s %s +%lld T%d alarm %d%s\n", c <= 0 ? "missing" : "too many", t, (long long)(s->end - s->start), s->title, s->alarm, s->all_day ? " all day" : "");
        if (c <= 0) i++; else x++;
        if (!c) x--;
        shown++;
    }
    return false;
}
static bool story(u32 seed, bool talk) {
    static Plain p, past[64], undone[64];
    static const char *const ZONES[] = {"Europe/Berlin", "America/New_York", "Asia/Tbilisi", "Australia/Lord_Howe"};
    static const int CLOCKS[] = {540, 600, 90, 150, 1410, 0, 840};
    int past_n = 0, undone_n = 0;
    dice_at = seed * 2654435761u;
    calendar_afresh();
    memset(&p, 0, sizeof p);
    // How it begins: the days are counted out here, not by the rule
    const i64 first = civil_days(2031, 3, 1) + day_dice(260);
    const int kind = day_dice(4), every = 1 + day_dice(3), end = day_dice(3), count = 4 + day_dice(12), wd = (int)((first % 7 + 10) % 7); // 0: Monday
    const bool ours = day_dice(4), all_day = !day_dice(5);
    const char *zone = ZONES[day_dice(COUNT(ZONES))];
    const int clock0 = all_day ? 0 : CLOCKS[day_dice(COUNT(CLOCKS))];
    const bool begins = all_day || event_wall(&(CalEvent){.zone = (char *)zone}, at_wall(first * 1440 + clock0, zone, false)) == (first * 1440 + clock0) * 60;
    if (!begins) { mail_shutdown(); return true; } // it would begin at a time that there is not that night
    PSeries s = {.len = all_day ? 86400 : 3600, .all_day = all_day, .zone = zone, .title = 0};
    Buf rule = {0};
    static const char *const DAYS[] = {"MO", "TU", "WE", "TH", "FR", "SA", "SU"};
    int on = 1 << wd;
    if (kind == 1) on |= 1 << day_dice(7) | 1 << day_dice(7);
    if (kind == 0) buf_fmt(&rule, "FREQ=DAILY;INTERVAL=%d", every);
    else if (kind < 3) {
        buf_fmt(&rule, "FREQ=WEEKLY;INTERVAL=%d", every);
        const char *sep = ";BYDAY=";
        for (int i = 0; kind == 1 && i < 7; i++) if (on >> i & 1) buf_fmt(&rule, "%s%s", sep, DAYS[i]), sep = ",";
    } else buf_fmt(&rule, "FREQ=MONTHLY%s", every == 2 ? ";INTERVAL=2" : "");
    int dom, month, year;
    civil_from(first, &year, &month, &dom);
    const bool monthly = kind == 3;
    const i64 stop = civil_days(2031, 3, 1) + 380;
    for (i64 d = first; d < stop && p.n < 380 && (!end || end == 2 || p.n < count); d++) {
        int y, m_, dd;
        civil_from(d, &y, &m_, &dd);
        const i64 week = (d - (first - wd)) / 7;
        const bool is = kind == 0 ? (d - first) % every == 0 : kind < 3 ? week % every == 0 && (on >> (d - (first - wd)) % 7 & 1) : dd == dom && ((y - year) * 12 + m_ - month) % (every == 2 ? 2 : 1) == 0;
        if (end == 2 && d > first + count * 5) break;
        if (is) p.day[p.n++] = (PDay){.slot = d * 1440 + clock0, .at = d * 1440 + clock0, .len = s.len, .all_day = all_day, .zone = zone};
    }
    snprintf(s.uid, sizeof s.uid, "story");
    p.series[p.series_n++] = s;
    if (end == 1) buf_fmt(&rule, ";COUNT=%d", p.n);
    if (end == 2) { // until the last of them; some say the moment, some the day
        char t[24];
        time_iso(t, at_wall((first + count * 5) * 1440 + 1439, zone, false));
        int y, m_, dd;
        civil_from(first + count * 5, &y, &m_, &dd);
        if (all_day || day_dice(2)) buf_fmt(&rule, ";UNTIL=%04d%02d%02d", y, m_, dd); else buf_fmt(&rule, ";UNTIL=%.4s%.2s%.2sT%.2s%.2s%.2sZ", t, t + 5, t + 8, t + 11, t + 14, t + 17);
    }
    CalEvent *e = meeting("story", at_wall(first * 1440 + clock0, zone, all_day), all_day ? NULL : zone, rule.p, ours);
    e->all_day = all_day; e->end = e->start + s.len;
    event_save(e, 0, 0); event_free(e);
    buf_free(&rule);
    const i64 from = (first - 40) * 86400, to = (stop - 40) * 86400;
    bool ok = as_plain(&p, from, to, "the beginning", seed, 0);
    if (day_dice(2)) serve(), synced(), ok &= as_plain(&p, from, to, "the first sync", seed, 0); else serve();
    for (int turn = 1; ok && turn <= 12; turn++) {
        static Occurrence o[1000];
        const int n = cal_range(from, to, o, COUNT(o));
        const int what = day_dice(15);
        char name[80] = "";
        Hears said = HEARS_NOBODY;
        bool act = true, private = false;
        if (what == 0 || (!n && what < 3)) { // back
            if (!past_n) continue;
            snprintf(name, sizeof name, "Undo");
            said = act_hears(true, NULL);
            CHECK(act_undo(NULL, 0));
            undone[undone_n++] = p; p = past[--past_n];
        } else if (what == 1) {
            if (!undone_n) continue;
            snprintf(name, sizeof name, "Redo");
            said = act_hears(false, NULL);
            CHECK(act_redo(NULL, 0));
            past[past_n++] = p; p = undone[--undone_n];
        } else if (what < 4) { synced(); snprintf(name, sizeof name, "a sync"); act = false; }
        else {
            if (!n) continue;
            const Occurrence at = o[day_dice(MIN(n, 40))];
            CalEvent *now = event_copy(event_get(at.event));
            PDay *d = NULL;
            for (int i = 0; i < p.n; i++) { PDay *x = &p.day[i]; if (!x->gone && str_eq(p.series[x->series].uid, now->uid) && pday_start(x) == at.start && x->title == atoi(now->title + 1) && (now->recurrence ? slot_start(&p, x) == now->recurrence : its_time(&p.series[x->series], x))) d = x; }
            if (!d) { event_free(now); continue; } // two that look the same: the list cannot tell which
            const bool alone = now->recurrence, delete = what >= 13;
            const int scope = alone && !delete ? 1 : day_dice(3), sr = d->series;
            const PSeries was = p.series[sr];
            const Plain before = p;
            const i64 slot = d->slot, occurrence = now->recurrence ? now->recurrence : at.start;
            static const char *const SCOPE[] = {"all", "one", "later"};
            now->start = at.start; now->end = at.end;
            if (scope && !delete && event_wall(now, at.start) != d->at * 60) { event_free(now); continue; } // the night when the clocks go forward: a series that begins there begins an hour later
            if (delete) {
                snprintf(name, sizeof name, "delete %s", SCOPE[scope]);
                for (int i = 0; i < p.n; i++) if (p.day[i].series == sr && (scope == 0 || (scope == 1 ? p.day[i].slot == slot : p.day[i].slot >= slot))) p.day[i].gone = true;
                said = event_delete_hears(now->id, scope, occurrence);
                event_delete(now->id, scope, occurrence);
            } else {
                PSeries is = was;
                PDay one = *d;
                int days = 0, minutes = 0, dates = 0;
                const int how = what - 4;
                bool time = false;
                if (how == 0) { is.title = one.title = p.series_n * 100 + turn; char t[16]; snprintf(t, sizeof t, "T%d", is.title); set_str(&now->title, t); snprintf(name, sizeof name, "title, %s", SCOPE[scope]); }
                else if (how <= 2 && !one.all_day) { time = true; minutes = (1 + day_dice(6)) * 30 * (day_dice(2) ? 1 : -1); snprintf(name, sizeof name, "%+d minutes, %s", minutes, SCOPE[scope]); }
                else if (how <= 4 && !monthly) { time = true; days = day_dice(4) ? day_dice(5) - 2 : 7; snprintf(name, sizeof name, "%+d days, %s", days, SCOPE[scope]); }
                else if (how == 5) { time = true; is.all_day = one.all_day = !one.all_day; is.len = one.len = one.all_day ? 86400 : 5400; snprintf(name, sizeof name, "%s, %s", one.all_day ? "all day" : "at ten", SCOPE[scope]); }
                else if (how == 6 && !one.all_day) { time = true; is.zone = one.zone = ZONES[day_dice(COUNT(ZONES))]; snprintf(name, sizeof name, "%s, %s", is.zone, SCOPE[scope]); }
                else if (how == 7) { time = true; is.len = one.len = one.all_day ? 2 * 86400 : 7200; snprintf(name, sizeof name, "longer, %s", SCOPE[scope]); }
                else if (how == 8 && day_dice(2)) { // to another calendar: all of them, also from the menu of a changed day, and nobody hears of it
                    now->start = event_get(now->id)->start; now->end = event_get(now->id)->end;
                    now->calendar = now->calendar == cal_at(0)->id ? cal_at(1)->id : cal_at(0)->id;
                    private = true; snprintf(name, sizeof name, "to calendar %d", now->calendar);
                    said = event_save_hears(now, 0, 0);
                    event_save(now, 0, 0);
                    for (int i = 1; i < 500; i++) CHECK(!event_get(i) || !str_eq(event_get(i)->uid, now->uid) || event_get(i)->calendar == now->calendar);
                    goto done;
                } else { is.alarm = one.alarm = 5 + turn; now->alarms.n = 0; vec_push(&now->alarms, is.alarm); private = scope != 2; snprintf(name, sizeof name, "reminder, %s", SCOPE[scope]); }
                if (time) { // as the form has it: the day and the clock that are shown, in the zone that is chosen
                    const i64 shown = event_wall(now, at.start) / 60, wall = moved(shown, d->all_day, one.all_day, days, minutes);
                    set_str(&now->zone, one.all_day ? NULL : one.zone);
                    now->all_day = one.all_day;
                    now->start = at_wall(wall, one.zone, one.all_day);
                    now->end = now->start + one.len;
                    dates = (int)(wall / 1440 - shown / 1440);
                    // Left out: a time that there is not in the night when the clocks go forward (a series cannot begin with one either: only where it is, not where it would be, is kept), and the
                    // same date of each month put on another date, which is no longer the same number of days for all
                    const i64 begin = moved(first_slot(&p, sr), was.all_day, is.all_day, days, minutes);
                    const CalEvent there = {.all_day = is.all_day, .zone = (char *)is.zone};
                    if (event_wall(now, now->start) != wall * 60 || (scope != 1 && (event_wall(&there, at_wall(begin, is.zone, is.all_day)) != begin * 60 || (monthly && dates)))) { event_free(now); continue; }
                    one.at = moved(one.at, d->all_day, one.all_day, days, minutes);
                }
                if (scope == 1) *d = one, by_series(d, &was);
                else {
                    const int split = scope == 2 && slot > first_slot(&p, sr) ? p.series_n++ : sr;
                    series_become(&p, sr, split == sr ? INT64_MIN : slot, split, is, days, minutes, dates);
                }
                said = event_save_hears(now, scope, alone ? 0 : occurrence);
                const int id = event_save(now, scope, alone ? 0 : occurrence);
                snprintf(p.series[p.series_n - 1].uid, 40, "%s", p.series_n > before.series_n ? event_get(id)->uid : before.series[p.series_n - 1].uid);
            }
        done:
            event_free(now);
            past[past_n++] = before; undone_n = 0;
        }
        if (talk) printf("  %d: %s\n", turn, name);
        ok &= as_plain(&p, from, to, name, seed, turn);
        // Whoever gets a letter was named before, and whoever was named gets one
        const bool out = loud();
        if (act && (out != !!said || (private && said) || (said && said != (ours ? HEARS_GUESTS : HEARS_ORGANISER)))) { ok = false; printf("story %u, turn %d, %s: said %d, %s\n", seed, turn, name, said, out ? "loud" : "quiet"); }
        if (talk) for (int i = 0; i < ops.n; i++) printf("      %s %d %s %.900s\n", ops.v[i]->quiet ? "quiet" : "loud", ops.v[i]->type, ops.v[i]->n ? ops.v[i]->jids[0] : "new", ops.v[i]->json ? ops.v[i]->json : "deleted");
        serve();
    }
    if (ok) synced(), ok &= as_plain(&p, from, to, "the last sync", seed, 99);
    mail_shutdown();
    return ok;
}
static void stories(void) {
    const char *only = getenv("STORY");
    if (only) { CHECK(story((u32)atoi(only), true)); return; }
    const double t = now_s();
    int wrong = 0;
    const int many = getenv("STORIES") ? atoi(getenv("STORIES")) : 3000;
    for (int i = 1; i <= many && wrong < 5; i++) if (!story((u32)i, false)) wrong++;
    CHECK(!wrong);
    printf("%d stories of a series: %.1f s\n", many, now_s() - t);
    served_clear();
}
// Whole calendars out of files (some_events.h: single dates, days of other kinds and zones), and then anything done with them. What is shown is what the
// server gives back, before and after; Undo brings back what was there; and a file with all of it says the same to another account
static int cal_line_cmp(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }
static char *cal_shown(int account) {
    static Occurrence o[4000];
    Buf b = {0};
    buf_str(&b, "");
    for (int i = 0, n = cal_range(20000 * 86400ll, 24600 * 86400ll, o, COUNT(o)); i < n; i++) {
        const CalEvent *e = event_get(o[i].event);
        if (cal_get(e->calendar)->account == account) buf_fmt(&b, "%lld-%lld%s %s %s\n", (long long)o[i].start, (long long)o[i].end, e->all_day ? " all day" : "", e->uid, e->title ? e->title : "");
    }
    // Two at one time stand in the order of their numbers, which a sync may change
    Vec(char *) lines = {0};
    for (char *c = b.p, *save = NULL, *l = strtok_r(c, "\n", &save); l; l = strtok_r(NULL, "\n", &save)) vec_push(&lines, l);
    if (lines.n) qsort(lines.v, (size_t)lines.n, sizeof *lines.v, cal_line_cmp);
    Buf out = {0};
    buf_str(&out, "");
    for (int i = 0; i < lines.n; i++) buf_fmt(&out, "%s\n", lines.v[i]);
    vec_free(&lines); buf_free(&b);
    return out.p;
}
static bool cal_same(const char *want, int account, u32 number, int turn, const char *what) { // takes nothing
    char *now = cal_shown(account);
    const bool same = str_eq(now, want);
    if (!same) {
        size_t i = 0;
        while (now[i] && now[i] == want[i]) i++;
        while (i && now[i - 1] != '\n') i--;
        printf("calendar %u, turn %d, %s: %.*s, not %.*s\n", number, turn, what, (int)strcspn(now + i, "\n"), now + i, (int)strcspn(want + i, "\n"), want + i);
    }
    free(now);
    return same;
}
static bool whole_calendar(u32 number) {
    calendar_afresh();
    SomeEvents v = some_calendar(number + 5000);
    for (int i = 0; i < v.n; i++) if (!v.v[i]->recurrence) set_str(&v.v[i]->title, v.v[i]->uid);
    bool ok = cal_take(v.v, v.n, cal_at(0)->id);
    for (int i = 0; i < v.n; i++) ics_event_free(v.v[i]);
    vec_free(&v);
    char *is = cal_shown(1), *was = NULL; // was: before the last change
    int can = 0;
    for (int turn = 0; ok && turn < 8; turn++) {
        static Occurrence o[400];
        const int n = cal_range(20000 * 86400ll, 24600 * 86400ll, o, COUNT(o)), what = turn ? (int)some(12) : 0;
        char name[60] = "a sync";
        if (what > 2 && n) {
            const Occurrence at = o[some((u32)n)];
            CalEvent *e = event_copy(event_get(at.event));
            const int scope = e->recurrence ? 0 : (int)some(3);
            const i64 day = e->recurrence ? 0 : at.start;
            const char *last = act_last();
            e->start = at.start; e->end = at.end;
            if (what < 6) snprintf(name, sizeof name, "delete, %d", scope), event_delete(e->id, scope, at.start);
            else {
                snprintf(name, sizeof name, "change %d, %d", what, scope);
                if (what < 9) { char t[16]; snprintf(t, sizeof t, "T%d", turn); set_str(&e->title, t); }
                else { const i64 by = (i64)(1 + some(3)) * 86400 + (e->all_day || what == 9 ? 0 : 5400), to = event_unwall(e, event_wall(e, e->start) + by); e->end += to - e->start; e->start = to; }
                event_save(e, scope, day);
            }
            event_free(e);
            if (act_last() == last) continue;
            free(was);
            was = is; is = cal_shown(1); can = 1;
        } else if (what && can == 1) {
            snprintf(name, sizeof name, "Undo");
            ok &= act_undo(NULL, 0);
            char *x = was; was = is; is = x; can = 2;
            ok &= cal_same(is, 1, number, turn, name);
        } else if (what && can == 2) {
            snprintf(name, sizeof name, "Redo");
            ok &= act_redo(NULL, 0);
            char *x = was; was = is; is = x; can = 1;
            ok &= cal_same(is, 1, number, turn, name);
        }
        for (int i = 0; getenv("WHOLE") && i < ops.n; i++) printf("  %d %s: %d %s %.900s\n", turn, name, ops.v[i]->type, ops.v[i]->n ? ops.v[i]->jids[0] : "new", ops.v[i]->json ? ops.v[i]->json : "deleted");
        serve();
        if (turn % 2 == 0 || what < 3) synced(), ok &= cal_same(is, 1, number, turn, name);
    }
    serve(); synced();
    ok &= cal_same(is, 1, number, 98, "the last sync");
    // Into a file, and from there into another account
    Vec(const CalEvent *) all = {0};
    for (int i = 1; i < 2000; i++) if (event_get(i) && event_get(i)->calendar == cal_at(0)->id) vec_push(&all, event_get(i));
    Buf file = {0};
    ics_write(all.v, all.n, NULL, &file);
    CalEvent **w;
    char method[16];
    const int n = ics_parse(file.p, file.n, &w, method);
    if (n) cal_take(w, n, cal_at(2)->id);
    ok &= cal_same(is, 2, number, 99, "a file for another account");
    for (int i = 0; i < n; i++) event_free(w[i]);
    if (n) free(w);
    vec_free(&all); buf_free(&file);
    free(is); free(was);
    mail_shutdown(); ops_clear();
    return ok;
}
static void whole_calendars(void) {
    const char *only = getenv("WHOLE");
    if (only) { CHECK(whole_calendar((u32)atoi(only))); return; }
    const double t = now_s();
    int wrong = 0;
    const u32 many = getenv("STORIES") ? (u32)atoi(getenv("STORIES")) : 1000; // 660 and 731 have a changed day in the hour that comes twice (804)
    for (u32 i = 1; i <= many && wrong < 5; i++) if (!whole_calendar(i)) wrong++;
    CHECK(!wrong);
    printf("%u calendars out of files: %.1f s\n", many, now_s() - t);
    served_clear();
}
// ── Two computers, and Undo ─────────────────────────────────────
// One action may change letters and events; between it and its Undo another computer changes some of the same things. What the action did is taken back, what others
// did since stays, and afterwards this computer shows what the server has
static struct { char jid[8]; u32 flags; u8 in; bool there; } mail_there[6]; // the server's letters. in: bit k: boxes_of[k]
static int boxes_of[4]; // Inbox, House, Trash, Archive
static const char *const BOX_ID[] = {"B0", "B1", "B2", "B3"};
static int letter_id(int i) { const Email *e = model_find(1, mail_there[i].jid); return e ? e->id : 0; }
static void letters_told(void) { // the sync: each letter as the server has it
    for (int i = 0; i < COUNT(mail_there); i++) {
        Email *e = model_find(1, mail_there[i].jid);
        if (!e) continue;
        if (!mail_there[i].there) { model_email_gone(1, mail_there[i].jid); continue; }
        const bool live = email_live(e->id);
        if (live) email_begin(e, false);
        e->boxes.n = 0;
        for (int k = 0; k < 4; k++) if (mail_there[i].in >> k & 1 && box_get(boxes_of[k])) vec_push(&e->boxes, boxes_of[k]);
        e->flags = (e->flags & ~(u32)(F_SEEN | F_STAR)) | mail_there[i].flags;
        if (live) email_end(e, false); else model_email_ready(e, false);
    }
    model_changed(CH_EMAILS);
}
static void served_all(void) { // carries out the orders for letters, then those for events
    for (int i = 0; i < ops.n; i++) {
        const Op *o = ops.v[i];
        if (o->type != OP_KEYWORDS && o->type != OP_BOXES && o->type != OP_DESTROY) continue;
        for (int n = 0; n < o->n; n++)
            for (int l = 0; l < COUNT(mail_there); l++) {
                if (!str_eq(mail_there[l].jid, o->jids[n]) || !mail_there[l].there) continue;
                if (o->type == OP_DESTROY) mail_there[l].there = false;
                for (int k = 0; o->type == OP_BOXES && k < 4; k++) {
                    for (int x = 0; x < o->n_add; x++) if (str_eq(o->add[x], BOX_ID[k])) mail_there[l].in |= (u8)(1 << k);
                    for (int x = 0; x < o->n_remove; x++) if (str_eq(o->remove[x], BOX_ID[k])) mail_there[l].in &= (u8)~(1 << k);
                }
                for (int x = 0; o->type == OP_KEYWORDS && x < o->n_add; x++) mail_there[l].flags |= flag_of_kw(o->add[x]) & (F_SEEN | F_STAR);
                for (int x = 0; o->type == OP_KEYWORDS && x < o->n_remove; x++) mail_there[l].flags &= ~(flag_of_kw(o->remove[x]) & (F_SEEN | F_STAR));
            }
    }
    for (int i = ops.n; i-- > 0;) if (!str_eq(ops.v[i]->kind, "CalendarEvent") && ops.v[i]->type != OP_ANSWER) { op_free(ops.v[i]); vec_del(&ops, i); }
    serve();
}
static void as_seen(Buf *b) { // all that a person sees of it
    b->n = 0;
    for (int i = 0; i < COUNT(mail_there); i++) {
        const Email *e = email_get(letter_id(i));
        buf_fmt(b, "letter %d:", i);
        for (int k = 0; e && k < 4; k++) if (email_in(e, boxes_of[k])) buf_fmt(b, " %s", box_get(boxes_of[k])->name);
        if (e) buf_fmt(b, "%s%s\n", e->flags & F_SEEN ? " read" : "", e->flags & F_STAR ? " star" : ""); else buf_str(b, " gone\n");
    }
    static Occurrence o[300];
    const int n = cal_range(there("2031-01-01 0:00"), there("2032-01-01 0:00"), o, COUNT(o));
    for (int i = 0; i < n; i++) {
        const CalEvent *e = event_get(o[i].event);
        char t[24];
        time_iso(t, o[i].start);
        buf_fmt(b, "%s +%d %s, %s, alarm %d, guests", t, (int)(o[i].end - o[i].start), e->title, e->place ? e->place : "", e->alarms.n ? e->alarms.v[0] : 0);
        for (int k = 0; k < e->guests.n; k++) buf_fmt(b, " %s %d", e->guests.v[k].email, e->guests.v[k].status);
        buf_ch(b, '\n');
    }
}
static bool agree(const char *when) { // this computer and the server
    Buf here = {0}, back = {0};
    served_all(); as_seen(&here); letters_told(); synced(); as_seen(&back);
    const bool same = str_eq(here.p, back.p);
    checks++;
    if (!same) { bad++; printf("%s: this computer shows\n%sand the server has\n%s", when, here.p, back.p); }
    buf_free(&here); buf_free(&back);
    return same;
}
static void both_afresh(void) {
    static const char *const NAME[] = {"Inbox", "House", "Trash", "Archive"};
    static const Role ROLES[] = {ROLE_INBOX, ROLE_NONE, ROLE_TRASH, ROLE_ARCHIVE};
    calendar_afresh();
    for (int k = 0; k < 4; k++) boxes_of[k] = real_box(BOX_ID[k], NAME[k], ROLES[k]);
    for (int i = 0; i < COUNT(mail_there); i++) {
        snprintf(mail_there[i].jid, sizeof mail_there[i].jid, "L%d", i);
        mail_there[i].flags = 0, mail_there[i].in = i < 4 ? 1 : 2, mail_there[i].there = true;
        char talk[8];
        snprintf(talk, sizeof talk, "T%d", i);
        Email *e = model_email(1, mail_there[i].jid, talk);
        set_str(&e->subject, "x"); addr_push(&e->from, NULL, "you@else.example"); e->date = clock_now() - 100000 + i;
        vec_push(&e->boxes, boxes_of[i < 4 ? 0 : 1]);
        model_email_ready(e, false);
    }
    model_changed(CH_EMAILS | CH_BOXES);
    ops_clear();
}
static void elsewhere(const char *id, const char *patch) { // another computer changes an event; patch NULL: deletes it
    const int at = served_at(id);
    CHECK(at >= 0);
    if (at < 0) return;
    if (!patch) { free(served[at].id); free(served[at].json); served[at] = served[--served_n]; }
    else { char *now = object_patched_json(served[at].json, patch); free(served[at].json); served[at].json = now; }
    synced();
}
static int meet(const char *uid, const char *start, const char *rule, bool ours) { CalEvent *e = meeting(uid, there(start), "Europe/Berlin", rule, ours); const int id = event_save(e, 0, 0); event_free(e); served_all(); synced(); return id; }
static const char *served_as(int id) { static char jid[40]; snprintf(jid, sizeof jid, "%.*s", (int)strcspn(event_get(id)->jid, "/"), event_get(id)->jid); return jid; }
static void event_becomes(int id, const char *title, int alarm) { CalEvent *e = event_copy(event_get(id)); if (title) set_str(&e->title, title); if (alarm) { e->alarms.n = 0; vec_push(&e->alarms, alarm); } event_save(e, 0, 0); event_free(e); }
static void undo_among_others(void) {
    int id;
    CalEvent *e;
    // 810: one's own meeting is called otherwise; a guest answers, and another computer names the place; Undo takes back the name alone
    both_afresh(); id = meet("u1", "2031-03-04 9:00", NULL, true);
    event_becomes(id, "Another", 0); CHECK(agree("the title"));
    elsewhere(served_as(id), "{\"participants/p2/participationStatus\":\"tentative\",\"locations\":{\"1\":{\"name\":\"Room 5\"}},\"start\":\"2031-03-04T11:00:00\"}");
    act_undo(NULL, 0);
    e = event_get(id);
    SAME(e->title, "T0"); SAME(e->place, "Room 5"); CHECK(e->start == there("2031-03-04 11:00") && e->guests.n == 2 && e->guests.v[1].status == 3);
    CHECK(agree("Undo beside a guest's answer"));
    act_redo(NULL, 0);
    e = event_get(id); SAME(e->title, "Another"); SAME(e->place, "Room 5"); CHECK(agree("Redo beside it"));
    mail_shutdown();
    // 811: it has been deleted elsewhere, and its guests know. Undo of a reminder does not make it again, and does not invite them once more
    for (int k = 0; k < 2; k++) {
        both_afresh(); id = meet("u1", "2031-03-04 9:00", k ? "FREQ=DAILY;COUNT=5" : NULL, true);
        if (k) { e = day_of(id, "2031-03-06 9:00"); e->alarms.n = 0; vec_push(&e->alarms, 45); event_save(e, 1, there("2031-03-06 9:00")); event_free(e); } else event_becomes(id, NULL, 45);
        CHECK(agree("a reminder"));
        elsewhere(served_as(id), NULL);
        CHECK(!act_hears(true, NULL));
        act_undo(NULL, 0);
        CHECK(!ops.n && !loud() && !served_n);
        CHECK(agree("Undo of what is gone"));
        mail_shutdown();
    }
    // A day that was deleted comes back only with its series
    both_afresh(); id = meet("u1", "2031-03-04 9:00", "FREQ=DAILY;COUNT=5", true);
    changed_to(day_of(id, "2031-03-06 9:00"), "2031-03-06 12:00", "Other", 1, "2031-03-06 9:00"); CHECK(agree("a changed day"));
    event_delete(event_by("Other"), 1, there("2031-03-06 9:00")); CHECK(agree("it goes"));
    elsewhere(served_as(id), NULL);
    CHECK(!act_hears(true, NULL)); act_undo(NULL, 0); CHECK(!ops.n && !event_by("Other")); CHECK(agree("Undo without its series"));
    mail_shutdown();
    // 812: letters and an event in one action; another computer moves a letter and changes the event; and one of each is gone
    for (int k = 0; k < 2; k++) {
        both_afresh(); id = meet("u1", "2031-03-04 9:00", NULL, true);
        const int v[2] = {letter_id(0), letter_id(1)};
        act_group_begin(); act_move(v, 2, boxes_of[1]); event_becomes(id, "Both", 0); act_group_end("Both"); CHECK(agree("both at once"));
        if (k) { mail_there[1].there = false; elsewhere(served_as(id), NULL); } else { mail_there[1].flags |= F_STAR; elsewhere(served_as(id), "{\"locations\":{\"1\":{\"name\":\"Room 5\"}}}"); }
        letters_told();
        CHECK(act_hears(true, NULL) == (k ? HEARS_NOBODY : HEARS_GUESTS));
        act_undo(NULL, 0);
        CHECK(email_in(m.em[v[0]], boxes_of[0]) && !email_in(m.em[v[0]], boxes_of[1]));
        if (k) CHECK(!served_n && !event_get(id)); else { CHECK(email_in(m.em[v[1]], boxes_of[0]) && m.em[v[1]]->flags & F_STAR); SAME(event_get(id)->title, "T0"); SAME(event_get(id)->place, "Room 5"); }
        CHECK(agree("Undo of both"));
        mail_shutdown();
    }
    // 813: the same event twice in one action, as two files that are dropped together bring it
    both_afresh(); id = meet("u1", "2031-03-04 9:00", NULL, true);
    act_group_begin(); event_becomes(id, "One", 0); event_becomes(id, NULL, 45); e = event_copy(event_get(id)); e->start += 3600; e->end += 3600; event_save(e, 0, 0); event_free(e); act_group_end("Twice");
    CHECK(agree("twice"));
    for (int k = 0; k < 2; k++) {
        CHECK(act_hears(true, NULL) == HEARS_GUESTS); act_undo(NULL, 0); CHECK(loud());
        e = event_get(id); CHECK(str_eq(e->title, "T0") && e->start == there("2031-03-04 9:00") && !e->alarms.n); CHECK(agree("Undo of twice"));
        CHECK(act_hears(false, NULL) == HEARS_GUESTS); act_redo(NULL, 0); CHECK(loud());
        e = event_get(id); CHECK(str_eq(e->title, "One") && e->start == there("2031-03-04 10:00") && e->alarms.n == 1); CHECK(agree("Redo of twice"));
    }
    mail_shutdown();
    // 814: a mailbox is deleted, and within the time for Undo another computer moves one of its letters. The server has heard of nothing yet
    both_afresh();
    box_delete(boxes_of[1]); CHECK(!ops.n);
    mail_there[4].in = 8; mail_there[5].flags |= F_STAR; // into the archive; the other gets a star
    { Email *x = model_find(1, "L4"), *y = model_find(1, "L5"); email_begin(x, false); x->boxes.n = 0; vec_push(&x->boxes, boxes_of[3]); email_end(x, false); email_begin(y, false); y->flags |= F_STAR; email_end(y, false); }
    act_undo(NULL, 0); CHECK(!ops.n);
    CHECK(email_in(model_find(1, "L4"), boxes_of[3]) && !email_in(model_find(1, "L4"), boxes_of[1]));
    CHECK(agree("Undo of what was held"));
    mail_shutdown();
    // The same with the sync as it is: it tells of the mailbox too, by the id that it has there. One letter stays in it and gets a star, one goes, one comes in
    both_afresh();
    box_delete(boxes_of[1]); CHECK(!ops.n);
    mail_there[4].in = 8; mail_there[5].flags |= F_STAR; mail_there[2].in = 2;
    for (int i = 0; i < COUNT(mail_there); i++) {
        Email *x = model_find(1, mail_there[i].jid);
        email_begin(x, false); x->boxes.n = 0;
        for (int k = 0; k < 4; k++) if (mail_there[i].in >> k & 1) { const int in = model_box_id(1, BOX_ID[k]); if (in) vec_push(&x->boxes, in); }
        x->flags = (x->flags & ~(u32)(F_SEEN | F_STAR)) | mail_there[i].flags; email_end(x, false);
    }
    act_undo(NULL, 0); CHECK(!ops.n);
    CHECK(email_in(model_find(1, "L4"), boxes_of[3]) && !email_in(model_find(1, "L4"), boxes_of[1]) && email_in(model_find(1, "L5"), boxes_of[1]) && model_find(1, "L5")->flags & F_STAR && email_in(model_find(1, "L2"), boxes_of[1]));
    CHECK(agree("Undo of a mailbox that was held"));
    mail_shutdown();
    // 815: a calendar gets a colour here and a name elsewhere; and one that is gone does not come again
    both_afresh();
    { Calendar c = *cal_at(1); c.color = 0xFF112233; cal_save(&c); }
    set_str(&cal_at(1)->name, "Renamed elsewhere"); ops_clear();
    act_undo(NULL, 0); SAME(cal_at(1)->name, "Renamed elsewhere"); CHECK(cal_at(1)->color != 0xFF112233 && ops.n == 1 && !strstr(ops.v[0]->json, "name")); ops_clear();
    { const int n = cal_count(); act_redo(NULL, 0); ops_clear(); model_calendar_gone(1, "C2"); act_undo(NULL, 0); CHECK(cal_count() == n - 1 && !ops.n); }
    mail_shutdown();
    // 816: a label is deleted, a letter with its mark comes from another computer, and Undo: it is there once
    both_afresh();
    { const int l = label_create("Money", 0); const int v = letter_id(0); act_label(&v, 1, l, true); label_delete(l);
      Email *x = model_find(1, "L1"); email_begin(x, false); model_keywords(x, (const char *const[]){"money"}, 1); email_end(x, false);
      act_undo(NULL, 0);
      int n = 0; for (int i = 0; i < label_count(); i++) n += str_ieq(label_at(i)->keyword, "money");
      CHECK(n == 1 && label_get(l) && ints_has(x->labels.v, x->labels.n, l) && ints_has(m.em[v]->labels.v, m.em[v]->labels.n, l)); }
    ops_clear(); mail_shutdown();
    // 817: a sender is blocked, the rules come from the other computer, and Undo: he is blocked no longer
    both_afresh();
    act_block("ads@shop.example", true);
    { Arena a = {0}; const char *j = "{\"blocked\":[\"other@shop.example\",\"ads@shop.example\"]}"; blocked_replace(json_parse(&a, j, strlen(j))); arena_free(&a); }
    act_undo(NULL, 0); CHECK(!is_blocked("ads@shop.example") && is_blocked("other@shop.example"));
    act_redo(NULL, 0); CHECK(is_blocked("ads@shop.example") && blocked_count() == 2);
    ops_clear(); mail_shutdown();
    // 1090: a day that was changed is deleted here, and another computer, which has not heard of it, changes it once more: the server has it again. Undo leaves it at that, or it would stand there twice
    for (int k = 0; k < 3; k++) { // that day; in one deed with another one; the whole event, made anew there
        both_afresh(); id = meet("u1", "2031-03-04 9:00", k < 2 ? "FREQ=DAILY;COUNT=4" : NULL, true);
        if (k < 2) {
            changed_to(day_of(id, "2031-03-05 9:00"), NULL, "Other", 1, "2031-03-05 9:00"); CHECK(agree("a changed day"));
            if (k) { changed_to(day_of(id, "2031-03-06 9:00"), "2031-03-06 11:00", "Third", 1, "2031-03-06 9:00"); CHECK(agree("and one more")); event_delete(id, 0, 0); CHECK(agree("deleted")); act_undo(NULL, 0); id = event_find_uid("u1"); CHECK(agree("and back")); }
            const int day = event_find(1, "u1", there("2031-03-05 9:00")); event_delete(day, 1, there("2031-03-05 9:00")); CHECK(agree("that day is deleted")); CHECK(event_find(1, "u1", there("2031-03-05 9:00")) == id);
            elsewhere(served_as(id), "{\"recurrenceOverrides/2031-03-05T09:00:00\":{\"title\":\"From there\",\"start\":\"2031-03-05T10:00:00\"}}");
        } else {
            char *was = xstrdup(served[0].json); event_delete(id, 0, 0); CHECK(agree("deleted")); CHECK(!served_n);
            served[0].id = xstrdup("S900"); served[0].json = was; served_n = 1; synced();
        }
        for (int i = 0; i < 2; i++) {
            if (i) act_redo(NULL, 0); else act_undo(NULL, 0);
            CHECK(agree(i ? "Redo beside it" : "Undo beside it")); CHECK(served_n == 1 || (i && k == 2));
            Occurrence o[20];
            const int n = cal_range(there("2031-03-01 0:00"), there("2031-04-01 0:00"), o, COUNT(o));
            CHECK(n == (k == 2 ? 1 - i : 4 - i) || (printf("    %d on the days, after %s, case %d\n", n, i ? "Redo" : "Undo", k), false));
        }
        mail_shutdown();
    }
    // 818: a mailbox is moved out of another one, that one is deleted elsewhere, or put into it: Undo leaves it where it is
    for (int k = 0; k < 2; k++) {
        both_afresh();
        const int in = real_box("B7", "Outer", ROLE_NONE), it = boxes_of[1];
        box_get(it)->parent = in; box_move(it, 0, 0); ops_clear(); // and so it lies at the top
        CHECK(!box_get(it)->parent);
        if (k) box_get(in)->parent = it; else model_box_gone(1, "B7");
        CHECK(act_lost(true).things == 1); // it is said; its neighbours have changed places too, and those come back
        act_undo(NULL, 0);
        CHECK(!box_get(it)->parent && (!op_last(OP_BOX_SET) || !strstr(op_last(OP_BOX_SET)->json, "parentId")));
        ops_clear(); mail_shutdown();
    }
    served_clear();
}
// ── What else lies in an event ──────────────────────────────────
static char *served_there(const char *kind, const char *jid) { const int at = str_eq(kind, "CalendarEvent") ? served_at(jid) : -1; return at < 0 ? NULL : xstrdup(served[at].json); }
static const char *served_json(int id) { const int at = served_at(served_as(id)); return at < 0 ? "" : served[at].json; }
static int said_of(int id, const char *who) { const CalEvent *e = event_get(id); for (int i = 0; e && i < e->guests.n; i++) if (str_eq(e->guests.v[i].email, who)) return e->guests.v[i].status; return -1; }
static const Json *day_there(Arena *a, const Json *event) { // as a patch that writes it
    Json *day = arena_alloc(a, sizeof *day), *out = arena_alloc(a, sizeof *out);
    *day = *json_get(json_get(event, "recurrenceOverrides"), "D"), day->key = (char *)"recurrenceOverrides/D", day->next = NULL;
    *out = (Json){.type = J_OBJ, .child = day, .len = 1};
    return out;
}
static void beside_the_shown(void) {
    int id;
    CalEvent *e;
    object_there = served_there;
    // 942: the time is changed, a guest says no to the new one, and Undo: she has not said yes to the old one again
    static const int BACK[] = {1, 0, 0, 2}, AGAIN[] = {0, 0, 0, 2};
    for (int k = 0; k < 4; k++) { // she says nothing, no, yes, no to a title
        both_afresh(); id = meet("u1", "2031-03-04 9:00", NULL, true); CHECK(!said_of(id, "guest@else.example")); elsewhere(served_as(id), "{\"participants/p2/participationStatus\":\"accepted\"}");
        e = event_copy(event_get(id)); if (k == 3) set_str(&e->title, "Another"); else e->start += 3600, e->end += 3600; event_save(e, 0, 0); event_free(e);
        CHECK(said_of(id, "guest@else.example") == (k == 3)); CHECK(agree("another time"));
        if (k) elsewhere(served_as(id), k == 2 ? "{\"participants/p2/participationStatus\":\"accepted\"}" : "{\"participants/p2/participationStatus\":\"declined\"}");
        act_undo(NULL, 0); CHECK(said_of(id, "guest@else.example") == BACK[k]); CHECK(agree("Undo of the time"));
        act_redo(NULL, 0); CHECK(said_of(id, "guest@else.example") == AGAIN[k]); CHECK(agree("Redo of the time"));
        mail_shutdown();
    }
    // 943, 940: an event with more in it than is shown here is deleted, and Undo brings back all of it
    for (int k = 0; k < 3; k++) { // alone, a series with a changed and a deleted day, with its calendar
        both_afresh(); id = meet("u1", "2031-03-04 9:00", k ? "FREQ=DAILY;COUNT=5" : NULL, true);
        if (k) {
            changed_to(day_of(id, "2031-03-05 9:00"), "2031-03-05 12:00", "Other", 1, "2031-03-05 9:00"); event_delete(id, 1, there("2031-03-06 9:00")); CHECK(agree("a changed day"));
            elsewhere(served_as(id), "{\"recurrenceOverrides/2031-03-05T09:00:00/color\":\"red\"}");
        }
        elsewhere(served_as(id), "{\"links\":{\"f\":{\"@type\":\"Link\",\"href\":\"https://else.example/plan.pdf\",\"title\":\"plan.pdf\"},\"g\":{\"@type\":\"Link\",\"href\":\"https://else.example/map.pdf\"}},\"color\":\"teal\",\"keywords\":{\"garden\":true},\"sequence\":4}");
        elsewhere(served_as(id), "{\"participants/p2/participationStatus\":\"accepted\"}");
        if (k == 2) cal_delete(event_get(id)->calendar, true); else event_delete(id, 0, 0);
        CHECK(agree("it is deleted")); CHECK(!served_n);
        act_undo(NULL, 0); id = event_find_uid("u1"); CHECK(id); CHECK(loud()); CHECK(agree("Undo of the deletion"));
        const char *is = served_json(id);
        CHECK(strstr(is, "plan.pdf") && strstr(is, "map.pdf") && strstr(is, "teal") && strstr(is, "garden") && (!k || (strstr(is, "red") && strstr(is, "excluded"))));
        CHECK(event_get(id) && event_get(id)->sequence > 4); // or whoever has heard that it is called off takes it for an older one
        CHECK(!said_of(id, "guest@else.example")); // the servers invite only who has not answered
        act_redo(NULL, 0); CHECK(agree("Redo of the deletion")); act_undo(NULL, 0); CHECK(agree("Undo of it again")); CHECK(strstr(served_json(event_find_uid("u1")), "teal"));
        mail_shutdown();
    }
    // 944: somebody is invited as well, and meanwhile a guest has answered: this computer does not know it yet
    both_afresh(); id = meet("u1", "2031-03-04 9:00", NULL, true);
    { char *now = object_patched_json(served_json(id), "{\"participants/p2/participationStatus\":\"declined\",\"participants/p2/kind\":\"individual\"}"); const int at = served_at(served_as(id)); free(served[at].json); served[at].json = now; }
    e = event_copy(event_get(id)); vec_push(&e->guests, ((Guest){.name = xstrdup("New"), .email = xstrdup("new@else.example")})); event_save(e, 0, 0); event_free(e);
    served_all(); synced();
    CHECK(said_of(id, "guest@else.example") == 2 && said_of(id, "new@else.example") == 0 && event_get(id)->guests.n == 3 && strstr(served_json(id), "individual"));
    act_undo(NULL, 0); CHECK(agree("Undo of the guest")); CHECK(said_of(id, "guest@else.example") == 2 && event_get(id)->guests.n == 2);
    mail_shutdown();
    // 945: the link that is shown is the one that is changed, and the others stay
    for (int k = 0; k < 4; k++) {
        both_afresh(); id = meet("u1", "2031-03-04 9:00", NULL, true);
        elsewhere(served_as(id), k % 2 ? "{\"links\":{\"f\":{\"@type\":\"Link\",\"href\":\"https://else.example/a\"},\"g\":{\"@type\":\"Link\",\"href\":\"https://else.example/b\",\"title\":\"a file\"}}}"
                                       : "{\"virtualLocations\":{\"v\":{\"@type\":\"VirtualLocation\",\"uri\":\"https://else.example/a\"}},\"links\":{\"g\":{\"@type\":\"Link\",\"href\":\"https://else.example/b\",\"title\":\"a file\"}}}");
        SAME(event_get(id)->url, "https://else.example/a");
        e = event_copy(event_get(id)); set_str(&e->url, k < 2 ? "https://else.example/new" : ""); event_save(e, 0, 0); event_free(e);
        served_all(); synced();
        if (k < 2) SAME(event_get(id)->url, "https://else.example/new"); else CHECK(!event_get(id)->url || !strstr(event_get(id)->url, "/a"));
        CHECK(strstr(served_json(id), "https://else.example/b"));
        mail_shutdown();
    }
    // 940: a series from one day on becomes one of its own: nobody has been asked for that yet
    both_afresh(); id = meet("u1", "2031-03-04 9:00", "FREQ=DAILY;COUNT=5", true); elsewhere(served_as(id), "{\"participants/p2/participationStatus\":\"accepted\"}");
    changed_to(day_of(id, "2031-03-06 9:00"), NULL, "New", 2, "2031-03-06 9:00"); CHECK(loud() && said_of(id, "guest@else.example") == 1 && said_of(event_by("New"), "guest@else.example") == 0); CHECK(agree("a series of its own"));
    act_undo(NULL, 0); CHECK(agree("Undo of that")); CHECK(said_of(id, "guest@else.example") == 1 && served_n == 1);
    mail_shutdown();
    // 941: one day is changed and changed back, by Undo or by hand: it takes place, so its name may not go, for a server tells the guests then that it is cancelled
    for (int k = 0; k < 4; k++) { // Undo, by hand, without guests, a reminder
        both_afresh(); id = meet("u1", "2031-03-04 9:00", "FREQ=DAILY;COUNT=5", true);
        if (k == 2) { e = event_copy(event_get(id)); while (e->guests.n) e->guests.n--, free(e->guests.v[e->guests.n].name), free(e->guests.v[e->guests.n].email); event_save(e, 0, 0); event_free(e); }
        CHECK(agree("a series"));
        e = day_of(id, "2031-03-06 9:00"); if (k == 3) vec_push(&e->alarms, 45); else e->start += 3600, e->end += 3600; event_save(e, 1, there("2031-03-06 9:00")); event_free(e); CHECK(agree("one day later"));
        if (k == 1) { e = event_copy(event_get(event_find(1, "u1", there("2031-03-06 9:00")))); e->start -= 3600; e->end -= 3600; event_save(e, 0, 0); event_free(e); } else act_undo(NULL, 0);
        const Op *o = op_last(OP_PUT);
        CHECK(o && loud() == (k < 2) && !strstr(o->json, "null") == (k < 2) && !strstr(o->json, "{}"));
        CHECK(agree("and back"));
        act_undo(NULL, 0); CHECK(agree("once more")); act_redo(NULL, 0); CHECK(agree("and again"));
        mail_shutdown();
    }
    // 946: somebody else's meeting, or a day of it, to which we had said yes, is deleted, and Undo: the organiser has heard that we are not coming, so it asks again
    for (int k = 0; k < 4; k++) { // alone, one day, one that had been changed, all of them
        both_afresh(); id = meet("u1", "2031-03-04 9:00", k ? "FREQ=DAILY;COUNT=5" : NULL, false);
        if (k > 1) elsewhere(served_as(id), "{\"recurrenceOverrides\":{\"2031-03-06T09:00:00\":{\"title\":\"Other\"}}}");
        const int day = k > 1 ? event_find(1, "u1", there("2031-03-06 9:00")) : id;
        event_delete(k == 3 ? id : day, k && k < 3, there("2031-03-06 9:00")); CHECK(loud()); CHECK(agree("it goes"));
        act_undo(NULL, 0); CHECK(!loud()); CHECK(agree("it is back"));
        const CalEvent *d = event_get(event_find(1, "u1", k ? there("2031-03-06 9:00") : 0));
        CHECK(d && !d->my_status && !event_me(d)->status && event_get(event_find(1, "u1", 0))->my_status == (k == 1 || k == 2));
        act_redo(NULL, 0); CHECK(!loud()); CHECK(agree("and gone")); act_undo(NULL, 0); CHECK(agree("and back again"));
        mail_shutdown();
    }
    // 953: one day that had been changed is deleted, and Undo brings back all of it, also what is not shown
    for (int k = 0; k < 3; k++) { // ours, somebody else's, and as Stalwart 1 names a link of one day
        both_afresh(); id = meet("u1", "2031-03-04 9:00", "FREQ=DAILY;COUNT=5", k != 1);
        elsewhere(served_as(id), k == 2 ? "{\"recurrenceOverrides\":{\"2031-03-06T09:00:00\":{\"title\":\"Other\",\"color\":\"red\",\"sequence\":3,\"links/f\":{\"href\":\"https://else.example/plan.pdf\",\"title\":\"plan.pdf\"}}}}"
            : "{\"recurrenceOverrides\":{\"2031-03-06T09:00:00\":{\"title\":\"Other\",\"color\":\"red\",\"start\":\"2031-03-06T12:00:00\",\"links\":{\"1\":{\"href\":\"https://else.example/a\"},\"f\":{\"href\":\"https://else.example/plan.pdf\",\"title\":\"plan.pdf\"}}}}}");
        event_delete(event_find(1, "u1", there("2031-03-06 9:00")), 1, there("2031-03-06 9:00")); CHECK(agree("a day goes")); CHECK(!strstr(served_json(id), "red"));
        for (int i = 0; i < 2; i++) {
            act_undo(NULL, 0); CHECK(agree("it is back"));
            const char *is = served_json(id);
            CHECK(strstr(is, "\"color\":\"red\"") && strstr(is, "plan.pdf") && strstr(is, "\"title\":\"Other\"") && !strstr(is, "\"sequence\":3") && (k == 2 || (strstr(is, "2031-03-06T12:00:00") && strstr(is, "else.example/a"))));
            act_redo(NULL, 0); CHECK(agree("and gone"));
        }
        mail_shutdown();
    }
    // 954: a single date lands in the night in which its time does not exist, and Undo: it is where it was
    both_afresh();
    e = meeting("u1", there("2031-03-20 9:00"), "Europe/Berlin", "FREQ=YEARLY\nRDATE:20310327T013000Z", true); id = event_save(e, 0, 0); event_free(e); CHECK(agree("a single date"));
    for (int i = 0; i < 2; i++) {
        if (i) act_redo(NULL, 0); else changed_to(day_of(id, "2031-03-20 9:00"), "2031-03-23 9:00", NULL, 0, "2031-03-20 9:00");
        DAYS("23.3. T0 9:00, 30.3. T0 3:30"); act_undo(NULL, 0); DAYS("20.3. T0 9:00, 27.3. T0 2:30");
    }
    mail_shutdown();
    // 947: all days are moved, another computer changes one of them, and Undo: that day goes with the others, and is not there twice
    both_afresh(); id = meet("u1", "2031-03-04 9:00", "FREQ=DAILY;COUNT=4", true);
    changed_to(day_of(id, "2031-03-04 9:00"), "2031-03-04 11:00", NULL, 0, "2031-03-04 9:00"); CHECK(agree("all of them"));
    elsewhere(served_as(id), "{\"recurrenceOverrides\":{\"2031-03-06T11:00:00\":{\"title\":\"Theirs\"}}}");
    act_undo(NULL, 0); DAYS("4.3. T0 9:00, 5.3. T0 9:00, 6.3. Theirs 9:00, 7.3. T0 9:00");
    act_redo(NULL, 0); DAYS("4.3. T0 11:00, 5.3. T0 11:00, 6.3. Theirs 11:00, 7.3. T0 11:00");
    mail_shutdown();
    // 839: while it is asked which ones are meant, another computer changes the same series: the answer changes only what was asked for
    static const struct { const char *there; int scope; const char *want, *place; } MEANWHILE[] = {
        {"{\"locations\":{\"1\":{\"name\":\"Hall\"}}}", 0, "4.3. T0 11:00, 5.3. T0 11:00, 6.3. T0 11:00, 7.3. T0 11:00", "Hall"},
        {"{\"title\":\"New\",\"locations\":{\"1\":{\"name\":\"Hall\"}}}", 2, "4.3. New 9:00, 5.3. New 11:00, 6.3. New 11:00, 7.3. New 11:00", "Hall"},
        {"{\"recurrenceOverrides\":{\"2031-03-07T09:00:00\":{\"excluded\":true}}}", 0, "4.3. T0 11:00, 5.3. T0 11:00, 6.3. T0 11:00", NULL},
        {"{\"recurrenceRule\":{\"@type\":\"RecurrenceRule\",\"frequency\":\"daily\",\"count\":3}}", 0, "4.3. T0 11:00, 5.3. T0 11:00, 6.3. T0 11:00", NULL},
        {"{\"start\":\"2031-03-04T10:00:00\"}", 1, "4.3. T0 10:00, 5.3. T0 11:00, 6.3. T0 10:00, 7.3. T0 10:00", NULL},
        {"{\"recurrenceOverrides\":{\"2031-03-05T09:00:00\":{\"excluded\":true}}}", 0, NULL, NULL}, {NULL, 0, NULL, NULL}};
    for (int i = 0; i < COUNT(MEANWHILE); i++) {
        both_afresh(); id = meet("u1", "2031-03-04 9:00", "FREQ=DAILY;COUNT=4", true);
        CalEvent *was = event_copy(event_get(id)), *as = day_of(id, "2031-03-05 9:00"), *now;
        as->start += 7200, as->end += 7200; // dragged by two hours
        i64 day = there("2031-03-05 9:00");
        elsewhere(served_as(id), MEANWHILE[i].there);
        now = event_meanwhile(was, as, &day);
        CHECK(!now == !MEANWHILE[i].want);
        if (now) { event_save(now, MEANWHILE[i].scope, day); DAYS(MEANWHILE[i].want); if (MEANWHILE[i].place) SAME(event_get(id)->place, MEANWHILE[i].place); }
        event_free(was), event_free(as), event_free(now);
        ops_clear(); mail_shutdown();
    }
    // 950: an event that lies in two calendars, as other programs can put it: a new title does not take it out of the other one, and it stays there when this one is deleted
    both_afresh(); id = meet("u1", "2031-03-04 9:00", NULL, false);
    elsewhere(served_as(id), "{\"calendarIds\":{\"C1\":true,\"C2\":true}}");
    event_becomes(id, "New", 0); CHECK(agree("a title")); CHECK(strstr(served_json(id), "\"C1\":true") && strstr(served_json(id), "\"C2\":true"));
    { const int was = event_get(id)->calendar; cal_delete(was, true); CHECK(!loud() || !op_last(OP_DEL) || str_eq(op_last(OP_DEL)->kind, "Calendar")); serve(); synced(); CHECK(served_n == 1 && event_get(id) && event_get(id)->calendar != was && strstr(served_json(id), "\"C2\":true") && !strstr(served_json(id), "\"C1\"")); }
    ops_clear(); mail_shutdown();
    // 949: somebody is let in again, another computer blocks him once more, and Undo: he stands there once, and can be let in
    both_afresh();
    act_block("ads@shop.example", true); act_block("ads@shop.example", false);
    { Arena a = {0}; const char *j = "{\"blocked\":[\"ads@shop.example\"]}"; blocked_replace(json_parse(&a, j, strlen(j))); arena_free(&a); }
    act_undo(NULL, 0); CHECK(blocked_count() == 1);
    act_block("ads@shop.example", false); CHECK(!is_blocked("ads@shop.example"));
    ops_clear(); mail_shutdown();
    // 942: a day that a guest has answered for itself goes to another hour with all the others: she is asked anew for that one, too
    both_afresh(); id = meet("u1", "2031-03-04 9:00", "FREQ=DAILY;COUNT=4", true);
    changed_to(day_of(id, "2031-03-05 9:00"), "2031-03-05 12:00", NULL, 1, "2031-03-05 9:00"); CHECK(agree("one day"));
    { const CalEvent *d = event_get(event_find(1, "u1", there("2031-03-05 9:00"))); char p[200]; int g = 0; while (strcmp(d->guests.v[g].email, "guest@else.example")) g++; snprintf(p, sizeof p, "{\"recurrenceOverrides/2031-03-05T09:00:00/participants/p%d/participationStatus\":\"accepted\"}", g + 1); elsewhere(served_as(id), p); CHECK(said_of(d->id, "guest@else.example") == 1); }
    changed_to(day_of(id, "2031-03-04 9:00"), "2031-03-04 10:00", NULL, 0, "2031-03-04 9:00"); CHECK(agree("all of them"));
    CHECK(!said_of(event_find(1, "u1", there("2031-03-05 10:00")), "guest@else.example"));
    act_undo(NULL, 0); CHECK(agree("and back")); CHECK(said_of(event_find(1, "u1", there("2031-03-05 9:00")), "guest@else.example") == 1);
    mail_shutdown();
    // 980: the last guest is taken out, by hand or by Undo, and asked again: that takes one who asks
    for (int k = 0; k < 2; k++) {
        both_afresh(); id = meet("u1", "2031-03-04 9:00", k ? "FREQ=DAILY;COUNT=5" : NULL, true);
        e = event_copy(event_get(id)); while (e->guests.n) e->guests.n--, free(e->guests.v[e->guests.n].name), free(e->guests.v[e->guests.n].email); CHECK(event_save_hears(e, 0, 0) == HEARS_GUESTS); event_save(e, 0, 0); event_free(e);
        CHECK(agree("nobody is asked")); CHECK(event_get(id)->guests.n == 1 && event_get(id)->guests.v[0].organizer && strstr(served_json(id), "organizerCalendarAddress") && !strstr(served_json(id), "guest@else.example"));
        CHECK(act_hears(true, NULL) == HEARS_GUESTS); act_undo(NULL, 0); CHECK(loud()); CHECK(agree("Undo of that")); CHECK(event_get(id)->guests.n == 2);
        act_redo(NULL, 0); CHECK(agree("Redo of that")); CHECK(event_get(id)->guests.n == 1);
        e = event_copy(event_get(id)); vec_push(&e->guests, ((Guest){.name = xstrdup(""), .email = xstrdup("guest@else.example")})); event_save(e, 0, 0); event_free(e); CHECK(loud()); CHECK(agree("he is asked again"));
        act_undo(NULL, 0); CHECK(agree("Undo of the first guest")); CHECK(event_get(id)->guests.n == 1 && strstr(served_json(id), "organizerCalendarAddress"));
        mail_shutdown();
    }
    // 982: on a day that somebody has moved we stand under a name of its own, and the one that we have in the series is crossed out
    for (int k = 0; k < 3; k++) {
        both_afresh(); id = meet("u1", "2031-03-04 9:00", "FREQ=DAILY;COUNT=4", false);
        elsewhere(served_as(id), k == 0 ? "{\"recurrenceOverrides\":{\"2031-03-05T09:00:00\":{\"start\":\"2031-03-05T12:00:00\",\"participants/x~0y\":{\"calendarAddress\":\"mailto:me@post.example\",\"participationStatus\":\"needs-action\",\"kind\":\"individual\"},\"participants/p2\":null}}}"
                                 : k == 1 ? "{\"recurrenceOverrides\":{\"2031-03-05T09:00:00\":{\"start\":\"2031-03-05T12:00:00\",\"participants\":{\"y\":{\"calendarAddress\":\"mailto:boss@else.example\",\"roles\":{\"owner\":true}},\"z\":{\"calendarAddress\":\"mailto:me@post.example\",\"participationStatus\":\"needs-action\",\"kind\":\"individual\"}}}}}"
                                 : "{\"recurrenceOverrides\":{\"2031-03-05T09:00:00\":{\"start\":\"2031-03-05T12:00:00\",\"participants/p2/participationStatus\":\"needs-action\",\"participants/p2/kind\":\"individual\"}}}");
        const int day = event_find(1, "u1", there("2031-03-05 9:00")); CHECK(day && day != id && !event_get(day)->my_status);
        CHECK(event_answer(day, 2, NULL)); CHECK(agree("the answer to one day")); CHECK(event_get(day) && event_get(day)->my_status == 2 && event_get(id)->my_status == 1 && strstr(served_json(id), "individual"));
        CHECK(event_answer(day, 1, NULL)); CHECK(agree("another one")); CHECK(event_get(day)->my_status == 1); CHECK(event_delete_hears(day, 0, 0) == HEARS_ORGANISER);
        mail_shutdown();
    }
    // 983: who has said no gets no letter about a place, nor that it is off, so none is promised; the order is given aloud all the same, for he may have said yes since. Another hour asks him anew
    both_afresh(); id = meet("u1", "2031-03-04 9:00", NULL, true); elsewhere(served_as(id), "{\"participants/p2/participationStatus\":\"declined\"}");
    CHECK(event_delete_hears(id, 0, 0) == HEARS_NOBODY); e = event_copy(event_get(id)); set_str(&e->place, "Room 5"); CHECK(event_save_hears(e, 0, 0) == HEARS_NOBODY); event_save(e, 0, 0); event_free(e); CHECK(loud()); CHECK(agree("a place"));
    e = event_copy(event_get(id)); e->start += 3600; e->end += 3600; CHECK(event_save_hears(e, 0, 0) == HEARS_GUESTS); event_free(e);
    e = event_copy(event_get(id)); vec_push(&e->guests, ((Guest){.name = xstrdup(""), .email = xstrdup("new@else.example")})); CHECK(event_save_hears(e, 0, 0) == HEARS_GUESTS); event_free(e);
    mail_shutdown();
    // 1082: who is taken off a day that is like all others until now: first it stands for itself, without a word, or he would never hear of it; and the organiser stays, or nothing would
    for (int k = 0; k < 2; k++) {
        both_afresh(); id = meet("u1", "2031-03-04 9:00", "FREQ=DAILY;COUNT=4", true);
        e = day_of(id, "2031-03-05 9:00"); const int last = --e->guests.n; free(e->guests.v[last].name); free(e->guests.v[last].email);
        if (k) vec_push(&e->guests, ((Guest){.name = xstrdup(""), .email = xstrdup("new@else.example")}));
        CHECK(event_save_hears(e, 1, there("2031-03-05 9:00")) == HEARS_GUESTS); event_save(e, 1, there("2031-03-05 9:00")); event_free(e);
        CHECK(ops.n == 2 && ops.v[0]->quiet && strstr(ops.v[0]->json, "guest@else.example") && !ops.v[1]->quiet && !strstr(ops.v[1]->json, "guest@else.example") && strstr(ops.v[1]->json, "me@post.example"));
        CHECK(agree("one day without him"));
        // 1086: nobody is asked to that day now, so nobody hears that it moves
        e = event_copy(event_get(event_find(1, "u1", there("2031-03-05 9:00")))); e->start += 3600; e->end += 3600; CHECK(event_save_hears(e, 0, 0) == (k ? HEARS_GUESTS : HEARS_NOBODY)); event_free(e);
        mail_shutdown();
    }
    // Nor that this day goes, and comes back (seed 7006). Of any other they hear, both times
    for (int k = 0; k < 2; k++) {
        both_afresh(); id = meet("u1", "2031-03-04 9:00", "FREQ=DAILY;COUNT=4", true); const i64 at = there("2031-03-05 9:00");
        e = day_of(id, "2031-03-05 9:00"); for (int i = e->guests.n; i-- > 0;) if (!e->guests.v[i].organizer) { free(e->guests.v[i].name); free(e->guests.v[i].email); vec_del(&e->guests, i); } event_save(e, 1, at); event_free(e); CHECK(agree("a day without him"));
        id = event_find_uid("u1"); const i64 goes = k ? there("2031-03-06 9:00") : at; const int day = event_find(1, "u1", goes);
        const Hears want = k ? HEARS_GUESTS : HEARS_NOBODY;
        CHECK(event_delete_hears(k ? id : day, 1, goes) == want); event_delete(k ? id : day, 1, goes); CHECK(loud() == k); CHECK(agree("a day goes"));
        CHECK(act_hears(true, NULL) == want); act_undo(NULL, 0); CHECK(loud() == k); CHECK(agree("and is back")); CHECK(event_find(1, "u1", at) != id); mail_shutdown();
    }
    // 1085: "This and later ones" on the first day that is left means all of them. No series without a day stays behind, of which its guests would never hear that it is over
    both_afresh(); id = meet("u1", "2031-03-04 9:00", "FREQ=DAILY;COUNT=4", true); event_delete(id, 1, there("2031-03-04 9:00")); CHECK(agree("the first day goes"));
    changed_to(day_of(id, "2031-03-05 9:00"), "2031-03-05 12:00", NULL, 2, "2031-03-05 9:00"); CHECK(agree("all that is left")); CHECK(served_n == 1 && event_find_uid("u1") == id); mail_shutdown();
    // 1087: who is asked to one day of a series alone knows it by its old name. All of them move: he is taken off that one first, and asked to the new one. Where a new series begins before it the server tells him by itself
    for (int k = 0; k < 2; k++) {
        both_afresh(); id = meet("u1", "2031-03-04 9:00", "FREQ=DAILY;COUNT=4", true);
        e = day_of(id, "2031-03-06 9:00"); vec_push(&e->guests, ((Guest){.name = xstrdup(""), .email = xstrdup("new@else.example")})); event_save(e, 1, there("2031-03-06 9:00")); event_free(e); CHECK(agree("somebody for one day"));
        changed_to(day_of(id, "2031-03-05 9:00"), "2031-03-05 10:00", NULL, k ? 2 : 0, "2031-03-05 9:00");
        CHECK(k || (ops.n > 1 && !ops.v[0]->quiet && strstr(ops.v[0]->json, "2031-03-06T09:00:00") && strstr(ops.v[0]->json, "guest@else.example") && !strstr(ops.v[0]->json, "new@else.example"))); CHECK(!k || !strstr(ops.v[0]->json, "guest@else.example")); CHECK(agree("they move"));
        CHECK(k || said_of(event_find(1, "u1", there("2031-03-06 10:00")), "new@else.example") == 0);
        mail_shutdown();
    }
    // 1092, 1097: the guest has said no to all of them. What is promised is what the orders say: one day that becomes different from the others asks everybody anew, also when Undo makes it like them
    // again (another place, another hour; with a no to that hour, too)
    for (int k = 0; k < 3; k++) {
        both_afresh(); id = meet("u1", "2031-03-04 9:00", "FREQ=DAILY;COUNT=4", true);
        elsewhere(served_as(id), "{\"participants/p2/participationStatus\":\"declined\"}");
        const i64 at = there("2031-03-05 9:00");
        CHECK(event_delete_hears(id, 1, at) == HEARS_NOBODY);
        e = day_of(id, "2031-03-05 9:00"); if (k) e->start += 5400, e->end += 5400; else set_str(&e->place, "Attic");
        CHECK(event_save_hears(e, 1, at) == HEARS_GUESTS); event_save(e, 1, at); event_free(e); CHECK(loud()); CHECK(agree("a day of its own"));
        const int day = event_find(1, "u1", at); CHECK(day != id && !said_of(day, "guest@else.example") && said_of(id, "guest@else.example") == 2);
        if (k == 2) { char p[200]; int g = 0; while (strcmp(event_get(day)->guests.v[g].email, "guest@else.example")) g++; snprintf(p, sizeof p, "{\"recurrenceOverrides/2031-03-05T09:00:00/participants/p%d/participationStatus\":\"declined\"}", g + 1); elsewhere(served_as(id), p); CHECK(said_of(day, "guest@else.example") == 2); }
        CHECK(act_hears(true, NULL) == HEARS_GUESTS); act_undo(NULL, 0); CHECK(loud()); CHECK(agree("Undo of that"));
        const int back = event_find(1, "u1", at); CHECK(back != id && event_get(back)->start == at && !event_get(back)->place == !event_get(id)->place && !said_of(back, "guest@else.example")); // a no would be the last that he hears
        mail_shutdown();
    }
    // Yes to all of them, before one of them moves or while it is elsewhere: when Undo brings that day back, the yes counts for its old hour only if it was given to that (seed 3118)
    for (int k = 0; k < 2; k++) {
        both_afresh(); id = meet("u1", "2031-03-04 9:00", "FREQ=DAILY;COUNT=4", true); const i64 at = there("2031-03-05 9:00");
        if (!k) elsewhere(served_as(id), "{\"participants/p2/participationStatus\":\"accepted\"}");
        changed_to(day_of(id, "2031-03-05 9:00"), "2031-03-05 12:00", NULL, 1, "2031-03-05 9:00"); CHECK(loud()); CHECK(agree("a day moves")); CHECK(!said_of(event_find(1, "u1", at), "guest@else.example"));
        if (k) elsewhere(served_as(id), "{\"participants/p2/participationStatus\":\"accepted\"}");
        CHECK(said_of(id, "guest@else.example") == 1); act_undo(NULL, 0); CHECK(loud()); CHECK(agree("Undo of that")); CHECK(said_of(event_find(1, "u1", at), "guest@else.example") == !k && event_get(event_find(1, "u1", at))->start == at); mail_shutdown();
    }
    // 1088: somebody is asked to one day, then to all of them, and Undo: he goes from all first, that day too, and is asked to it after that, under a higher number. Who has said no in between has no letter coming that calls it off
    for (int k = 0; k < 2; k++) {
        both_afresh(); id = meet("u1", "2031-03-04 9:00", "FREQ=DAILY;COUNT=4", true);
        const i64 at = there("2031-03-06 9:00");
        e = day_of(id, "2031-03-06 9:00"); vec_push(&e->guests, ((Guest){.name = xstrdup(""), .email = xstrdup("new@else.example")})); event_save(e, 1, at); event_free(e); CHECK(agree("somebody for one day"));
        e = day_of(id, "2031-03-04 9:00"); vec_push(&e->guests, ((Guest){.name = xstrdup(""), .email = xstrdup("new@else.example")})); event_save(e, 0, there("2031-03-04 9:00")); event_free(e); CHECK(agree("and for all"));
        const int day = event_find(1, "u1", at); CHECK(day != id && said_of(day, "new@else.example") == 0 && said_of(id, "new@else.example") == 0);
        if (k) { // under the name that he has there
            const char *who = strstr(served_json(id), "\":{\"@type\":\"Participant\",\"calendarAddress\":\"mailto:new@else.example"), *from = who;
            char p[90];
            while (from && from[-1] != '"') from--;
            snprintf(p, sizeof p, "{\"participants/%.*s/participationStatus\":\"declined\"}", who ? (int)(who - from) : 0, who ? from : ""); elsewhere(served_as(id), p);
            CHECK(said_of(id, "new@else.example") == 2 && !said_of(event_find(1, "u1", at), "new@else.example"));
        }
        CHECK(act_hears(true, NULL) == HEARS_GUESTS); act_undo(NULL, 0);
        if (!k) CHECK(ops.n == 3 && ops.v[0]->quiet && strstr(ops.v[0]->json, "2031-03-06T09:00:00") && !strstr(ops.v[0]->json, "new@else.example") && !ops.v[1]->quiet && !ops.v[2]->quiet && strstr(ops.v[2]->json, "2031-03-06T09:00:00") && strstr(ops.v[2]->json, "new@else.example"));
        else CHECK(ops.n && !ops.v[0]->quiet);
        CHECK(agree("Undo of all")); CHECK(said_of(id, "new@else.example") == -1 && said_of(event_find(1, "u1", at), "new@else.example") == 0);
        mail_shutdown();
    }
    // 1099: somebody is asked to one day of a series to which nobody was asked, and that day stands for itself already: he is written to, and the organiser stands in the series
    both_afresh(); id = meet("u1", "2031-03-04 9:00", "FREQ=DAILY;COUNT=4", false); elsewhere(served_as(id), "{\"participants\":null,\"organizerCalendarAddress\":null}"); CHECK(!event_get(id)->guests.n);
    changed_to(day_of(id, "2031-03-05 9:00"), "2031-03-05 12:00", NULL, 1, "2031-03-05 9:00"); CHECK(!loud()); CHECK(agree("a day moves, nobody is asked"));
    e = event_copy(event_get(event_find(1, "u1", there("2031-03-05 9:00")))); vec_push(&e->guests, ((Guest){.name = xstrdup(""), .email = xstrdup("new@else.example")})); event_organise(e);
    CHECK(event_save_hears(e, 0, 0) == HEARS_GUESTS); event_save(e, 0, 0); event_free(e); CHECK(loud()); CHECK(agree("somebody is asked to it")); CHECK(event_get(id)->guests.n == 1 && event_get(id)->guests.v[0].organizer && said_of(event_find(1, "u1", there("2031-03-05 9:00")), "new@else.example") == 0);
    CHECK(act_hears(true, NULL) == HEARS_GUESTS); act_undo(NULL, 0); CHECK(loud()); CHECK(agree("and Undo")); mail_shutdown();
    // 1095: the only guest has said no to one day, and that day goes. Stalwart 1, whose events have a "version", writes to nobody about it, 0.15 does. The order is given aloud either way: he may have said yes since
    for (int k = 0; k < 2; k++) {
        both_afresh(); id = meet("u1", "2031-03-04 9:00", "FREQ=DAILY;COUNT=4", true); const i64 at = there("2031-03-05 9:00");
        elsewhere(served_as(id), k ? "{\"version\":\"2.0\",\"recurrenceOverrides\":{\"2031-03-05T09:00:00\":{\"participants/p2/participationStatus\":\"declined\"}}}" : "{\"recurrenceOverrides\":{\"2031-03-05T09:00:00\":{\"participants/p2/participationStatus\":\"declined\"}}}");
        CHECK(event_delete_hears(id, 1, at) == (k ? HEARS_NOBODY : HEARS_GUESTS) && event_delete_hears(id, 1, at + 86400) == HEARS_GUESTS && event_delete_hears(id, 0, 0) == HEARS_GUESTS && event_delete_hears(id, 2, at) == HEARS_GUESTS);
        event_delete(id, 1, at); CHECK(loud()); CHECK(agree("the day that he does not come to goes")); CHECK(act_hears(true, NULL) == HEARS_GUESTS); mail_shutdown();
    }
    // 702: a link and a zone are news
    both_afresh(); id = meet("u1", "2031-03-04 9:00", NULL, true); e = event_copy(event_get(id)); set_str(&e->url, "https://meet.example/a"); CHECK(event_save_hears(e, 0, 0) == HEARS_GUESTS); event_save(e, 0, 0); event_free(e); CHECK(loud()); CHECK(agree("a link"));
    e = event_copy(event_get(id)); set_str(&e->zone, "Europe/London"); CHECK(event_save_hears(e, 0, 0) == HEARS_GUESTS); event_save(e, 0, 0); event_free(e); CHECK(loud()); CHECK(agree("a zone")); CHECK(act_hears(true, NULL) == HEARS_GUESTS); mail_shutdown();
    // A day that we deleted from somebody else's series stays deleted when he sends the next version, which brings it back at both kinds of Stalwart: also after a new start, and "this and later ones". Not
    // when that day has moved, nor when it is back without a newer version (Undo at another computer), nor after our own Undo
    for (int k = 0; k < 7; k++) {
        both_afresh(); id = meet("u1", "2031-03-04 9:00", "FREQ=DAILY;COUNT=5", false); const i64 at = there("2031-03-06 9:00");
        event_delete(id, k == 5 ? 2 : 1, at); CHECK(agree("a day goes"));
        if (k == 4) { act_undo(NULL, 0); CHECK(agree("Undo")); }
        if (k == 6) { act_undo(NULL, 0); act_redo(NULL, 0); CHECK(agree("Undo and Redo")); }
        if (k == 1) { keep_now(); JW w = {0}; jw_obj(&w); days_out_save(&w); jw_end_obj(&w); Arena a = {0}; days_out_account_gone("me@post.example"); days_out_load(json_parse(&a, w.b.p, w.b.n)); arena_free(&a); buf_free(&w.b); }
        elsewhere(served_as(id), k == 2 ? "{\"title\":\"T9\",\"sequence\":3,\"recurrenceOverrides\":{\"2031-03-06T09:00:00\":{\"start\":\"2031-03-06T12:00:00\"}}}" : k == 3 ? "{\"recurrenceOverrides\":null}"
                                 : "{\"locations\":{\"1\":{\"name\":\"Attic\"}},\"sequence\":3,\"recurrenceOverrides\":null,\"recurrenceRule\":{\"@type\":\"RecurrenceRule\",\"frequency\":\"daily\",\"count\":5}}");
        model_changed(CH_CALENDAR);
        const bool out = k != 2 && k != 3 && k != 4;
        CHECK((ops.n > 0) == out && !loud()); CHECK(agree("the next version"));
        i64 t[8]; const int n = rrule_expand(event_get(id), 0, INT64_C(1) << 40, t, 8); int there_ = 0; for (int i = 0; i < n; i++) there_ += t[i] == at || (k == 5 && t[i] > at);
        CHECK(there_ == (out ? 0 : 1)); if (k != 3 && k != 2) SAME(event_get(id)->place, "Attic"); CHECK(!act_last() || !strstr(act_last(), "Attic"));
        elsewhere(served_as(id), "{\"title\":\"T8\",\"sequence\":4}"); model_changed(CH_CALENDAR); CHECK(!ops.n); mail_shutdown();
    }
    // "This and later ones" far out is one line, and holds as well
    { both_afresh(); id = meet("u1", "2031-03-04 9:00", "FREQ=DAILY;COUNT=3000", false); const i64 at = there("2031-03-04 9:00") + 1500 * (i64)86400; event_delete(id, 2, at); CHECK(agree("the later ones go"));
      elsewhere(served_as(id), "{\"title\":\"T9\",\"sequence\":3,\"recurrenceOverrides\":null,\"recurrenceRule\":{\"@type\":\"RecurrenceRule\",\"frequency\":\"daily\",\"count\":3000}}"); model_changed(CH_CALENDAR); CHECK(ops.n && !loud()); CHECK(agree("the next version"));
      i64 t[2]; CHECK(!rrule_expand(event_get(id), at, at + 2000 * (i64)86400, t, 2) && rrule_expand(event_get(id), at - 86400, at, t, 2) == 1); SAME(event_get(id)->title, "T9"); mail_shutdown(); }
    // None of them is dropped for another as long as it lies ahead, however many there are
    { Buf b = {0}; Arena a = {0}; both_afresh(); id = meet("u1", "2031-03-04 9:00", "FREQ=DAILY;COUNT=5", false); buf_str(&b, "{\"days\":["); for (int i = 0; i < 2100; i++) buf_fmt(&b, "%s{\"who\":\"me@post.example\",\"uid\":\"o%d\",\"day\":1930000000,\"start\":1930000000,\"end\":1930003600,\"sequence\":1}", i ? "," : "", i);
      buf_str(&b, "]}"); days_out_load(json_parse(&a, b.p, b.n)); event_delete(id, 1, there("2031-03-06 9:00")); JW w = {0}; jw_obj(&w); days_out_save(&w); jw_end_obj(&w); CHECK(strstr(w.b.p, "\"o0\"") && strstr(w.b.p, "\"o2099\"") && strstr(w.b.p, "\"u1\"")); buf_free(&w.b); buf_free(&b); arena_free(&a); mail_shutdown(); }
    // Stalwart 1 names an organiser by itself where nobody was asked: he is left out, until something was counted that we did not do without a word
    static const struct { const char *more, *key, *sequence; int guests; } ALONE[] = {{"", "ea084731-8443-58f6-ae6f-eff0847058a3", "", 1}, {",\"scheduleAgent\":\"none\"", "ea084731-8443-58f6-ae6f-eff0847058a3", ",\"sequence\":4", 1},
        {"", "ea084731-8443-58f6-ae6f-eff0847058a3", ",\"sequence\":1", 2}, {",\"participationStatus\":\"accepted\"", "ea084731-8443-58f6-ae6f-eff0847058a3", "", 2}, {"", "p1", "", 2}};
    for (int i = 0; i < COUNT(ALONE); i++) {
        char text[900];
        snprintf(text, sizeof text, "{\"version\":\"2.0\",\"start\":\"2031-03-04T09:00:00\",\"organizerCalendarAddress\":\"mailto:me@post.example\"%s,\"participants\":{\"p2\":{\"calendarAddress\":\"mailto:a@x.example\",\"roles\":{\"attendee\":true}},\"%s\":{\"calendarAddress\":\"mailto:me@post.example\",\"roles\":{\"owner\":true}%s}}}", ALONE[i].sequence, ALONE[i].key, ALONE[i].more);
        Arena a = {0}; CalEvent x = {0};
        CHECK(jmap_event_from_json(json_parse(&a, text, strlen(text)), &x, NULL, NULL) && x.guests.n == ALONE[i].guests); event_clear(&x); arena_free(&a);
    }
    // 1089: the server has called it off, and says neither when nor under which number. The letter that asked to it is no news any more
    both_afresh(); id = meet("u1", "2031-03-04 9:00", NULL, false); elsewhere(served_as(id), "{\"status\":\"cancelled\",\"sequence\":null,\"updated\":\"2026-01-01T10:00:00Z\"}");
    e = event_copy(event_get(id)); e->id = 0; e->cancelled = false; e->sequence = 2; e->stamp = there("2026-01-01 11:00"); CHECK(event_version(e) == -1 && !event_answer_to(e, 1, NULL)); e->stamp += 60; CHECK(event_version(e) == 1); event_free(e); mail_shutdown();
    // 985, 986, 987: one day has an answer of its own, and another one has been moved; then the list of all of them changes, from a later day: with it, with the hour, and somebody goes
    for (int k = 0; k < 3; k++) {
        both_afresh(); id = meet("u1", "2031-03-04 9:00", "FREQ=DAILY;COUNT=5", true);
        changed_to(day_of(id, "2031-03-06 9:00"), "2031-03-06 12:00", NULL, 1, "2031-03-06 9:00"); CHECK(agree("a day is moved"));
        elsewhere(served_as(id), "{\"participants/p2/participationStatus\":\"accepted\",\"recurrenceOverrides/2031-03-05T09:00:00\":{\"participants/p2/participationStatus\":\"declined\"}}");
        e = day_of(id, "2031-03-08 9:00");
        if (k == 2) { const int last = --e->guests.n; free(e->guests.v[last].name); free(e->guests.v[last].email); }
        vec_push(&e->guests, ((Guest){.name = xstrdup(""), .email = xstrdup("new@else.example")}));
        changed_to(e, k == 1 ? "2031-03-08 10:00" : NULL, NULL, 0, "2031-03-08 9:00"); CHECK(agree("the list of all of them"));
        CHECK(said_of(id, "guest@else.example") == (k == 0 ? 1 : k == 1 ? 0 : -1) && !said_of(id, "new@else.example")); // 986: no new hour, and the answers stay
        const int no = event_find(1, "u1", there(k == 1 ? "2031-03-05 10:00" : "2031-03-05 9:00")), moved = event_find(1, "u1", there(k == 1 ? "2031-03-06 10:00" : "2031-03-06 9:00"));
        CHECK(!said_of(no, "new@else.example") && !said_of(moved, "new@else.example") && moved != id); // 985: he is asked for each of them
        CHECK(said_of(no, "guest@else.example") == (k == 0 ? 2 : k == 1 ? 0 : -1) && said_of(moved, "guest@else.example") == (k == 2 ? -1 : 0));
        if (k == 2) CHECK(!strstr(served_json(id), "participants/p2/") && !strstr(served_json(id), "guest@else.example")); // 987: nothing is said any more of who is gone, or Stalwart takes none of it
        act_undo(NULL, 0); CHECK(agree("Undo of the list")); CHECK(said_of(event_find(1, "u1", there("2031-03-05 9:00")), "guest@else.example") == (k == 1 ? 0 : 2) && said_of(id, "new@else.example") == -1);
        mail_shutdown();
    }
    // 948: an order that has waited is fitted to what the server has by then, not to what we had
    static const struct { const char *was, *now, *patch, *want; } FIT[] = {
        // All of them move at one computer, and at another a day changes: it goes along under its new name, whichever comes first (seed 3103)
        {"{\"start\":\"2031-03-04T09:00:00\",\"title\":\"A\",\"recurrenceOverrides\":{\"2031-03-06T09:00:00\":{\"title\":\"X\"}}}", "{\"start\":\"2031-03-04T11:00:00\",\"title\":\"A\",\"recurrenceOverrides\":{\"2031-03-06T11:00:00\":{\"title\":\"X\"}}}", "{\"recurrenceOverrides/2031-03-05T09:00:00\":{\"start\":\"2031-03-05T09:00:00\",\"title\":\"B\"},\"recurrenceOverrides/2031-03-06T09:00:00/title\":\"Y\",\"title\":\"C\"}", "{\"recurrenceOverrides/2031-03-05T11:00:00\":{\"start\":\"2031-03-05T11:00:00\",\"title\":\"B\"},\"recurrenceOverrides/2031-03-06T11:00:00/title\":\"Y\",\"title\":\"C\"}"},
        {"{\"start\":\"2031-03-04T09:00:00\",\"title\":\"A\"}", "{\"start\":\"2031-03-04T11:00:00\",\"title\":\"A\"}", "{\"recurrenceOverrides/2031-03-05T09:00:00\":{\"excluded\":true}}", "{\"recurrenceOverrides\":{\"2031-03-05T11:00:00\":{\"excluded\":true}}}"},
        {"{\"start\":\"2031-03-04T09:00:00\",\"title\":\"A\"}", "{\"start\":\"2031-03-04T11:00:00\",\"title\":\"A\"}", "{\"recurrenceOverrides/2031-03-05T09:00:00\":{\"start\":\"2031-03-05T15:00:00\"}}", "{\"recurrenceOverrides\":{\"2031-03-05T11:00:00\":{\"start\":\"2031-03-05T15:00:00\"}}}"},
        {"{\"start\":\"2031-03-04T09:00:00\",\"title\":\"A\"}", "{\"start\":\"2031-03-04T09:00:00\",\"title\":\"A\",\"recurrenceOverrides\":{\"2031-03-05T09:00:00\":{\"start\":\"2031-03-05T09:00:00\",\"title\":\"B\"},\"2031-03-06T09:00:00\":{\"excluded\":true}}}", "{\"start\":\"2031-03-04T11:00:00\",\"title\":\"C\"}", "{\"start\":\"2031-03-04T11:00:00\",\"title\":\"C\",\"recurrenceOverrides/2031-03-05T09:00:00\":null,\"recurrenceOverrides/2031-03-05T11:00:00\":{\"start\":\"2031-03-05T11:00:00\",\"title\":\"B\"},\"recurrenceOverrides/2031-03-06T09:00:00\":null,\"recurrenceOverrides/2031-03-06T11:00:00\":{\"excluded\":true}}"},
        {"{\"start\":\"2031-03-04T09:00:00\",\"title\":\"A\",\"recurrenceOverrides\":{\"2031-03-05T09:00:00\":{\"title\":\"B\"}}}", "{\"start\":\"2031-03-04T09:00:00\",\"title\":\"A\",\"recurrenceOverrides\":{\"2031-03-05T09:00:00\":{\"title\":\"B\"}}}", "{\"start\":\"2031-03-04T11:00:00\",\"recurrenceOverrides/2031-03-05T09:00:00\":null}", "{\"start\":\"2031-03-04T11:00:00\",\"recurrenceOverrides/2031-03-05T09:00:00\":null}"},
        {"{\"start\":\"2031-03-04T09:00:00\",\"title\":\"A\"}", "{\"start\":\"2031-03-04T09:00:00\",\"title\":\"A\",\"recurrenceOverrides\":{\"2031-03-05T09:00:00\":{\"title\":\"B\"}}}", "{\"title\":\"C\"}", "{\"title\":\"C\"}"},
        {"{\"start\":\"2031-03-04T09:00:00\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\"},\"p3\":{\"calendarAddress\":\"mailto:c@x\"}}}", "{\"start\":\"2031-03-04T09:00:00\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\"},\"p3\":{\"calendarAddress\":\"mailto:c@x\"}},\"recurrenceOverrides\":{\"2031-03-05T09:00:00\":{\"start\":\"2031-03-05T09:00:00\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\"},\"p3\":{\"calendarAddress\":\"mailto:c@x\"},\"p4\":{\"calendarAddress\":\"mailto:d@x\"}}}}}", "{\"start\":\"2031-03-04T11:00:00\",\"participants/p2\":null}", "{\"start\":\"2031-03-04T11:00:00\",\"participants/p2\":null,\"recurrenceOverrides/2031-03-05T09:00:00\":null,\"recurrenceOverrides/2031-03-05T11:00:00\":{\"start\":\"2031-03-05T11:00:00\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"},\"p3\":{\"calendarAddress\":\"mailto:c@x\"},\"p4\":{\"calendarAddress\":\"mailto:d@x\"}}}}"},
        // Stalwart 1 writes the guests of a day in another form than they came in: nobody is on it again for that (seed 7023)
        {"{\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\"}},\"recurrenceOverrides\":{\"D\":{\"title\":\"X\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"}}}}}", "{\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\"}},\"recurrenceOverrides\":{\"D\":{\"title\":\"X\",\"participants/p2\":null}}}", "{\"recurrenceOverrides/D\":{\"title\":\"Y\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"}}}}", "{\"recurrenceOverrides/D\":{\"title\":\"Y\",\"participants/p2\":null}}"},
        {"{\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\"}},\"recurrenceOverrides\":{\"D\":{\"title\":\"X\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"}}}}}", "{\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\"}},\"recurrenceOverrides\":{\"D\":{\"title\":\"X\",\"participants/p2\":null}}}", "{\"recurrenceOverrides/D\":{\"title\":\"X\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\"}}}}", "{\"recurrenceOverrides/D\":{\"title\":\"X\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\"}}}}"},
        // "Until then" goes along as well
        {"{\"start\":\"2031-03-04T09:00:00\"}", "{\"start\":\"2031-03-05T09:00:00\"}", "{\"title\":\"B\",\"recurrenceRule\":{\"frequency\":\"daily\",\"until\":\"2031-03-05T08:59:59\"}}", "{\"title\":\"B\",\"recurrenceRule\":{\"frequency\":\"daily\",\"until\":\"2031-03-06T08:59:59\"}}"},
        {"{\"start\":\"2031-03-04T09:00:00\"}", "{\"start\":\"2031-03-04T09:00:00\"}", "{\"recurrenceRule\":{\"frequency\":\"daily\",\"until\":\"2031-03-05T08:59:59\"}}", "{\"recurrenceRule\":{\"frequency\":\"daily\",\"until\":\"2031-03-05T08:59:59\"}}"},
        {"{\"start\":\"2031-03-04T09:00:00\"}", "{\"start\":\"2031-03-05T09:00:00\"}", "{\"start\":\"2031-03-04T10:00:00\",\"recurrenceRule\":{\"frequency\":\"daily\",\"until\":\"2031-03-05T09:59:59\"}}", "{\"start\":\"2031-03-04T10:00:00\",\"recurrenceRule\":{\"frequency\":\"daily\",\"until\":\"2031-03-05T09:59:59\"}}"},
        {"{\"start\":\"2031-03-04T09:00:00\"}", "{\"start\":\"2031-03-04T09:00:00\",\"recurrenceRule\":{\"frequency\":\"daily\",\"until\":\"2031-03-05T08:59:59\"}}", "{\"start\":\"2031-03-05T09:00:00\"}", "{\"start\":\"2031-03-05T09:00:00\",\"recurrenceRule\":{\"frequency\":\"daily\",\"until\":\"2031-03-06T08:59:59\"}}"},
        {"{\"start\":\"2031-03-04T09:00:00\",\"recurrenceRule\":{\"frequency\":\"daily\",\"until\":\"2031-03-05T08:59:59\"}}", "{\"start\":\"2031-03-04T09:00:00\",\"recurrenceRule\":{\"frequency\":\"daily\",\"until\":\"2031-03-05T08:59:59\"}}", "{\"start\":\"2031-03-05T09:00:00\"}", "{\"start\":\"2031-03-05T09:00:00\"}"},
        // one takes a guest off all of them, the other gives a day a list of its own: he is off that one too, unless who took him off left him there (seed 3104)
        {"{\"title\":\"A\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\"},\"p3\":{\"calendarAddress\":\"mailto:c@x\"}},\"recurrenceOverrides\":{\"E\":{\"title\":\"C\"}}}", "{\"title\":\"A\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\"},\"p3\":{\"calendarAddress\":\"mailto:c@x\"}},\"recurrenceOverrides\":{\"E\":{\"title\":\"C\"},\"D\":{\"start\":\"T\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\"},\"p3\":{\"calendarAddress\":\"mailto:c@x\"}}}}}", "{\"participants/p2\":null}", "{\"participants/p2\":null,\"recurrenceOverrides/D\":{\"start\":\"T\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"},\"p3\":{\"calendarAddress\":\"mailto:c@x\"}}}}"},
        {"{\"title\":\"A\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\"},\"p3\":{\"calendarAddress\":\"mailto:c@x\"}},\"recurrenceOverrides\":{\"E\":{\"title\":\"C\"}}}", "{\"title\":\"A\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"},\"p3\":{\"calendarAddress\":\"mailto:c@x\"}},\"recurrenceOverrides\":{\"E\":{\"title\":\"C\"}}}", "{\"recurrenceOverrides/D\":{\"start\":\"T\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\"},\"p3\":{\"calendarAddress\":\"mailto:c@x\"}}}}", "{\"recurrenceOverrides/D\":{\"start\":\"T\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"},\"p3\":{\"calendarAddress\":\"mailto:c@x\"}}}}"},
        {"{\"title\":\"A\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\"},\"p3\":{\"calendarAddress\":\"mailto:c@x\"}}}", "{\"title\":\"A\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"},\"p3\":{\"calendarAddress\":\"mailto:c@x\"}}}", "{\"recurrenceOverrides/D\":{\"start\":\"T\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\"},\"p3\":{\"calendarAddress\":\"mailto:c@x\"}}}}", "{\"recurrenceOverrides\":{\"D\":{\"start\":\"T\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"},\"p3\":{\"calendarAddress\":\"mailto:c@x\"}}}}}"},
        {"{\"title\":\"A\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\"},\"p3\":{\"calendarAddress\":\"mailto:c@x\"}},\"recurrenceOverrides\":{\"E\":{\"title\":\"C\"}}}", "{\"title\":\"A\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\"},\"p3\":{\"calendarAddress\":\"mailto:c@x\"}},\"recurrenceOverrides\":{\"E\":{\"title\":\"C\"},\"D\":{\"start\":\"T\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\"},\"p3\":{\"calendarAddress\":\"mailto:c@x\"}}}}}", "{\"participants/p2\":null,\"recurrenceOverrides/D\":{\"start\":\"T\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\"},\"p3\":{\"calendarAddress\":\"mailto:c@x\"}}}}", "{\"participants/p2\":null,\"recurrenceOverrides/D\":{\"start\":\"T\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\"},\"p3\":{\"calendarAddress\":\"mailto:c@x\"}}}}"},
        {"{\"title\":\"A\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\"},\"p3\":{\"calendarAddress\":\"mailto:c@x\"}},\"recurrenceOverrides\":{\"E\":{\"title\":\"C\"}}}", "{\"title\":\"A\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"},\"p3\":{\"calendarAddress\":\"mailto:c@x\"}},\"recurrenceOverrides\":{\"E\":{\"title\":\"C\"},\"D\":{\"start\":\"T\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\"},\"p3\":{\"calendarAddress\":\"mailto:c@x\"}}}}}", "{\"recurrenceOverrides/D/title\":\"B\"}", "{\"recurrenceOverrides/D/title\":\"B\"}"},
#define WHO(k, who, st) "\"" k "\":{\"calendarAddress\":\"mailto:" who "\",\"participationStatus\":\"" st "\"}"
        // The list has been written anew, with other names in it: the one who is meant is found by the address
        {"{\"participants\":{" WHO("p1", "me@x", "accepted") "," WHO("p2", "a@x", "accepted") "," WHO("p3", "b@x", "accepted") "}}", "{\"participants\":{" WHO("p1", "me@x", "accepted") "," WHO("p2", "b@x", "accepted") "," WHO("p3", "a@x", "accepted") "}}",
         "{\"start\":\"T\",\"participants/p2/participationStatus\":\"needs-action\"}", "{\"start\":\"T\",\"participants/p3/participationStatus\":\"needs-action\"}"},
        {"{\"participants\":{" WHO("p1", "me@x", "accepted") "," WHO("p2", "a@x", "accepted") "}}", "{\"participants\":{" WHO("p1", "me@x", "accepted") "," WHO("q", "c@x", "accepted") "}}", // he has been taken out
         "{\"start\":\"T\",\"participants/p2/participationStatus\":\"needs-action\",\"participants/f1\":{\"calendarAddress\":\"mailto:c@x\"}}", "{\"start\":\"T\"}"},
        {"{\"links\":{\"1\":{\"href\":\"h1\"}}}", "{\"links\":{\"2\":{\"href\":\"h2\"}}}", "{\"links/1/href\":\"h3\"}", "{\"links/1\":{\"href\":\"h3\"}}"},
        {"{\"links\":{\"1\":{\"href\":\"h1\"}}}", "{}", "{\"links/1/href\":\"h3\"}", "{\"links\":{\"1\":{\"href\":\"h3\"}}}"},
        {"{\"virtualLocations\":{\"1\":{\"uri\":\"h1\"}}}", "{}", "{\"virtualLocations/1\":null}", "{}"},
        {"{}", "{}", "{\"recurrenceOverrides/D\":{\"title\":\"A\"},\"recurrenceOverrides/E\":{\"excluded\":true}}", "{\"recurrenceOverrides\":{\"D\":{\"title\":\"A\"},\"E\":{\"excluded\":true}}}"},
        {"{\"recurrenceOverrides\":{\"D\":{\"title\":\"A\"}}}", "{\"recurrenceOverrides\":{\"E\":{\"title\":\"B\"}}}", "{\"recurrenceOverrides/D/title\":\"C\"}", "{\"recurrenceOverrides/D\":{\"title\":\"C\"}}"},
        // Both have changed one day
        {"{\"recurrenceOverrides\":{\"D\":{\"title\":\"A\",\"color\":\"red\"}}}", "{\"recurrenceOverrides\":{\"D\":{\"title\":\"A\",\"color\":\"red\",\"locations\":{\"1\":{\"name\":\"Hall\"}}}}}",
         "{\"recurrenceOverrides/D\":{\"title\":\"B\"}}", "{\"recurrenceOverrides/D\":{\"title\":\"B\",\"locations\":{\"1\":{\"name\":\"Hall\"}}}}"}};
#undef WHO
    for (int i = 0; i < COUNT(FIT); i++) {
        Arena a = {0};
        Buf b = {0};
        json_write(jmap_event_fitted(&a, json_parse(&a, FIT[i].was, strlen(FIT[i].was)), json_parse(&a, FIT[i].now, strlen(FIT[i].now)), json_parse(&a, FIT[i].patch, strlen(FIT[i].patch))), &b);
        SAME(b.p, FIT[i].want);
        buf_free(&b); arena_free(&a);
    }
    // 1084: a changed day that says nothing of its own any more gets a word; a single date beside the rule, one that is deleted, one that has a word and the others do not
    static const struct { const char *now, *patch, *want; } STAY[] = {
#define NOW_IS(days) "{\"start\":\"2031-03-04T09:00:00\",\"timeZone\":\"Europe/Berlin\",\"title\":\"A\",\"recurrenceRule\":{\"frequency\":\"daily\",\"count\":4},\"recurrenceOverrides\":{" days "}}"
        {NOW_IS("\"2031-03-05T09:00:00\":{}"), "{\"title\":\"B\"}", "{\"title\":\"B\",\"recurrenceOverrides/2031-03-05T09:00:00/freeBusyStatus\":\"busy\"}"},
        {NOW_IS("\"2031-03-05T09:00:00\":{\"title\":\"B\"}"), "{\"title\":\"B\"}", "{\"title\":\"B\",\"recurrenceOverrides/2031-03-05T09:00:00/freeBusyStatus\":\"busy\"}"},
        {NOW_IS("\"2031-03-05T09:00:00\":{}"), "{\"recurrenceOverrides/2031-03-05T09:00:00\":{\"excluded\":true}}", "{\"recurrenceOverrides/2031-03-05T09:00:00\":{\"excluded\":true}}"},
        {NOW_IS("\"2031-03-05T09:00:00\":{\"title\":\"C\"}"), "{\"recurrenceOverrides/2031-03-05T09:00:00\":{\"title\":\"A\"}}", "{\"recurrenceOverrides/2031-03-05T09:00:00\":{\"title\":\"A\",\"freeBusyStatus\":\"busy\"}}"}, // 0.15 takes nothing from the series
        {"{\"version\":\"2.0\",\"start\":\"2031-03-04T09:00:00\",\"title\":\"A\",\"recurrenceRule\":{\"frequency\":\"daily\",\"count\":4},\"recurrenceOverrides\":{\"2031-03-05T09:00:00\":{\"title\":\"C\"}}}", "{\"recurrenceOverrides/2031-03-05T09:00:00\":{\"title\":\"A\"}}", "{\"recurrenceOverrides/2031-03-05T09:00:00\":{\"freeBusyStatus\":\"busy\"}}"},
        {NOW_IS("\"2031-03-05T10:00:00\":{},\"2031-03-06T09:00:00\":{\"freeBusyStatus\":\"busy\"},\"2031-03-07T09:00:00\":{\"title\":\"C\"}"), "{\"title\":\"B\"}", "{\"title\":\"B\"}"}};
#undef NOW_IS
    for (int i = 0; i < COUNT(STAY); i++) {
        Arena a = {0};
        Buf b = {0};
        json_write(jmap_days_stay(&a, json_parse(&a, STAY[i].now, strlen(STAY[i].now)), json_parse(&a, STAY[i].patch, strlen(STAY[i].patch))), &b);
        SAME(b.p, STAY[i].want);
        buf_free(&b); arena_free(&a);
    }
    // What is sent in place of a change of a meeting. WHOLE (1105): for Stalwart 0.15 a changed day says all of itself under the last number, what is the same as in the series follows it, and the
    // series counts on. STAND: before that the day stands for itself without a word, unless the series changes too. LINK (702): with a link or a zone something else changes that says nothing. LEFT
    // (1087, seed 3006): who is asked to a day only that gets another name is told first. HEALED (1108): the guests whom the server has lost on a day that one of them has answered for. SINGLE: who
    // is asked to one day only is not told of all of them: the patch, what goes before it and what after it. ASKED_AGAIN, KEPT (988): what came of several changes that have waited
    enum { WHOLE, QUIET, STAND, LINK, LEFT, HEALED, SINGLE, ASKED_AGAIN, KEPT, ASKS, THERE, FIRST, BACK_ON, OFF, NEWS };
    static const struct { int what; const char *now, *patch, *want; } TOLD[] = {
        {WHOLE, "{\"title\":\"A\",\"start\":\"S\",\"duration\":\"PT1H\",\"locations\":{\"1\":{\"name\":\"Hall\"}},\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"}},\"sequence\":3,\"recurrenceOverrides\":{}}", "{\"recurrenceOverrides/D\":{\"start\":\"T\"}}", "{\"recurrenceOverrides/D\":{\"start\":\"T\",\"title\":\"A\",\"duration\":\"PT1H\",\"locations\":{\"1\":{\"name\":\"Hall\"}},\"sequence\":3},\"sequence\":4}"},
        {WHOLE, "{\"title\":\"A\",\"start\":\"S\",\"duration\":\"PT1H\",\"locations\":{\"1\":{\"name\":\"Hall\"}},\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"}},\"sequence\":3,\"recurrenceOverrides\":{\"X\":{\"sequence\":7}}}", "{\"calendarIds\":{\"C\":true},\"recurrenceOverrides\":{\"D\":{\"locations/1/name\":\"Attic\"},\"E\":{\"excluded\":true},\"F\":{}}}", "{\"calendarIds\":{\"C\":true},\"recurrenceOverrides\":{\"D\":{\"locations/1/name\":\"Attic\",\"title\":\"A\",\"duration\":\"PT1H\",\"sequence\":7},\"E\":{\"excluded\":true},\"F\":{}},\"sequence\":8}"},
        {WHOLE, "{\"title\":\"A\",\"start\":\"S\",\"duration\":\"PT1H\",\"locations\":{\"1\":{\"name\":\"Hall\"}},\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"}},\"sequence\":3,\"version\":\"2.0\",\"recurrenceOverrides\":{}}", "{\"recurrenceOverrides/D\":{\"start\":\"T\"}}", "{\"recurrenceOverrides/D\":{\"start\":\"T\"}}"},
        {WHOLE, "{\"title\":\"A\",\"start\":\"S\",\"duration\":\"PT1H\",\"locations\":{\"1\":{\"name\":\"Hall\"}},\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"}},\"sequence\":3,\"recurrenceOverrides\":{\"D\":{\"title\":\"A\"},\"E\":{\"title\":\"C\"},\"F\":{\"title\":\"A\"}}}", "{\"title\":\"B\",\"recurrenceOverrides/F/title\":\"A\"}", "{\"title\":\"B\",\"recurrenceOverrides/F/title\":\"A\",\"recurrenceOverrides/D\":{\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"}},\"title\":\"B\",\"duration\":\"PT1H\",\"locations\":{\"1\":{\"name\":\"Hall\"}},\"sequence\":3},\"recurrenceOverrides/E\":{\"title\":\"C\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"}},\"duration\":\"PT1H\",\"locations\":{\"1\":{\"name\":\"Hall\"}},\"sequence\":3},\"sequence\":4}"},
        {WHOLE, "{\"title\":\"A\",\"start\":\"S\",\"duration\":\"PT1H\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"}},\"sequence\":3,\"recurrenceOverrides\":{\"D\":{\"start\":\"T\"},\"E\":{},\"F\":{\"excluded\":true}}}", "{\"participants/p2\":{\"calendarAddress\":\"mailto:b@x\"}}", "{\"participants/p2\":{\"calendarAddress\":\"mailto:b@x\"},\"recurrenceOverrides/D\":{\"start\":\"T\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\"}},\"title\":\"A\",\"duration\":\"PT1H\",\"sequence\":3},\"sequence\":4}"},
        {QUIET, "{\"title\":\"A\",\"start\":\"S\",\"duration\":\"PT1H\",\"locations\":{\"1\":{\"name\":\"Hall\"}},\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"}},\"sequence\":3,\"recurrenceOverrides\":{\"D\":{\"title\":\"A\"}}}", "{\"title\":\"B\"}", "{\"title\":\"B\",\"recurrenceOverrides/D/title\":\"B\"}"},
        {STAND, "{\"title\":\"A\",\"start\":\"S\",\"duration\":\"PT1H\",\"locations\":{\"1\":{\"name\":\"Hall\"}},\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"}},\"sequence\":3}", "{\"recurrenceOverrides\":{\"D\":{\"start\":\"T\"}}}", "{\"recurrenceOverrides\":{\"D\":{\"start\":\"D\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"}},\"sequence\":3,\"title\":\"A\",\"duration\":\"PT1H\",\"locations\":{\"1\":{\"name\":\"Hall\"}}}}}"},
        {STAND, "{\"title\":\"A\",\"start\":\"S\",\"duration\":\"PT1H\",\"locations\":{\"1\":{\"name\":\"Hall\"}},\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"}},\"sequence\":3,\"recurrenceOverrides\":{\"E\":{\"title\":\"C\",\"sequence\":5}}}", "{\"recurrenceOverrides/D\":{\"start\":\"T\"}}", "{\"recurrenceOverrides/D\":{\"start\":\"D\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"}},\"sequence\":5,\"title\":\"A\",\"duration\":\"PT1H\",\"locations\":{\"1\":{\"name\":\"Hall\"}}}}"},
        {STAND, "{\"title\":\"A\",\"start\":\"S\",\"duration\":\"PT1H\",\"locations\":{\"1\":{\"name\":\"Hall\"}},\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"}},\"sequence\":3,\"recurrenceOverrides\":{\"D\":{\"title\":\"C\",\"sequence\":5}}}", "{\"calendarIds\":{\"C\":true},\"recurrenceOverrides/D\":{\"start\":\"T\"}}", "{\"recurrenceOverrides/D\":{\"title\":\"C\",\"sequence\":5,\"duration\":\"PT1H\",\"locations\":{\"1\":{\"name\":\"Hall\"}}}}"},
        {STAND, "{\"title\":\"A\",\"start\":\"S\",\"duration\":\"PT1H\",\"locations\":{\"1\":{\"name\":\"Hall\"}},\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"}},\"sequence\":3,\"recurrenceOverrides\":{\"D\":{\"title\":\"C\"}}}", "{\"title\":\"B\",\"recurrenceOverrides/D\":{\"start\":\"T\"}}", NULL},
        {STAND, "{\"title\":\"A\",\"start\":\"S\",\"duration\":\"PT1H\",\"locations\":{\"1\":{\"name\":\"Hall\"}},\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"}},\"sequence\":3,\"recurrenceOverrides\":{\"D\":{\"excluded\":true}}}", "{\"recurrenceOverrides/D\":{\"start\":\"T\"}}", NULL},
        {STAND, "{\"title\":\"A\",\"start\":\"S\",\"duration\":\"PT1H\",\"locations\":{\"1\":{\"name\":\"Hall\"}},\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"}},\"sequence\":3,\"recurrenceOverrides\":{}}", "{\"recurrenceOverrides/D\":{\"excluded\":true}}", NULL},
        {STAND, "{\"title\":\"A\",\"start\":\"S\",\"duration\":\"PT1H\",\"locations\":{\"1\":{\"name\":\"Hall\"}},\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"}},\"sequence\":3,\"version\":\"2.0\",\"recurrenceOverrides\":{}}", "{\"recurrenceOverrides/D\":{\"start\":\"T\"}}", NULL},
        {LINK, "{\"title\":\"A\",\"start\":\"S\",\"duration\":\"PT1H\",\"locations\":{\"1\":{\"name\":\"Hall\"}},\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"}},\"sequence\":3}", "{\"links\":{\"1\":{\"href\":\"h\"}}}", "{\"links\":{\"1\":{\"href\":\"h\"}},\"status\":\"confirmed\"}"},
        {LINK, "{\"title\":\"A\",\"start\":\"S\",\"duration\":\"PT1H\",\"locations\":{\"1\":{\"name\":\"Hall\"}},\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"}},\"sequence\":3,\"status\":\"confirmed\"}", "{\"timeZone\":\"Z\"}", "{\"timeZone\":\"Z\",\"status\":null}"},
        {LINK, "{\"title\":\"A\",\"start\":\"S\",\"duration\":\"PT1H\",\"locations\":{\"1\":{\"name\":\"Hall\"}},\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"}},\"sequence\":3,\"status\":\"tentative\"}", "{\"timeZone\":\"Z\"}", "{\"timeZone\":\"Z\"}"},
        {LINK, "{\"title\":\"A\",\"start\":\"S\",\"duration\":\"PT1H\",\"locations\":{\"1\":{\"name\":\"Hall\"}},\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"}},\"sequence\":3}", "{\"title\":\"B\"}", "{\"title\":\"B\"}"},
        {LINK, "{\"title\":\"A\",\"start\":\"S\",\"duration\":\"PT1H\",\"locations\":{\"1\":{\"name\":\"Hall\"}},\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"}},\"sequence\":3,\"recurrenceOverrides\":{\"D\":{\"links\":{\"1\":{\"href\":\"h\"}}}}}", "{\"recurrenceOverrides/D\":{\"links\":{\"1\":{\"href\":\"i\"}}}}", "{\"recurrenceOverrides/D\":{\"links\":{\"1\":{\"href\":\"i\"}},\"status\":\"confirmed\"}}"},
        {LINK, "{\"title\":\"A\",\"start\":\"S\",\"duration\":\"PT1H\",\"locations\":{\"1\":{\"name\":\"Hall\"}},\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"}},\"sequence\":3,\"recurrenceOverrides\":{\"D\":{\"links\":{\"1\":{\"href\":\"h\"}},\"status\":\"confirmed\"}}}", "{\"recurrenceOverrides/D\":{\"links\":{\"1\":{\"href\":\"i\"}}}}", "{\"recurrenceOverrides/D\":{\"links\":{\"1\":{\"href\":\"i\"}}}}"},
        {LINK, "{\"title\":\"A\",\"start\":\"S\",\"duration\":\"PT1H\",\"locations\":{\"1\":{\"name\":\"Hall\"}},\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"}},\"sequence\":3,\"recurrenceOverrides\":{\"D\":{\"links\":{\"1\":{\"href\":\"h\"}}}}}", "{\"recurrenceOverrides/D\":{\"title\":\"B\",\"links\":{\"1\":{\"href\":\"h\"}}}}", "{\"recurrenceOverrides/D\":{\"title\":\"B\",\"links\":{\"1\":{\"href\":\"h\"}}}}"},
        {LEFT, "{\"title\":\"A\",\"start\":\"S\",\"duration\":\"PT1H\",\"locations\":{\"1\":{\"name\":\"Hall\"}},\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"}},\"sequence\":3,\"recurrenceOverrides\":{\"D\":{\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"},\"p3\":{\"calendarAddress\":\"mailto:c@x\",\"participationStatus\":\"needs-action\"}},\"title\":\"C\"}}}", "{\"start\":\"T\",\"recurrenceOverrides/D\":null,\"recurrenceOverrides/E\":{\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"},\"p3\":{\"calendarAddress\":\"mailto:c@x\",\"participationStatus\":\"needs-action\"}},\"title\":\"C\"}}", "{\"recurrenceOverrides/D\":{\"title\":\"C\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"}}}}"},
        {LEFT, "{\"title\":\"A\",\"start\":\"S\",\"duration\":\"PT1H\",\"locations\":{\"1\":{\"name\":\"Hall\"}},\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"}},\"sequence\":3,\"recurrenceOverrides\":{\"D\":{\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"},\"p3\":{\"calendarAddress\":\"mailto:c@x\",\"participationStatus\":\"declined\"}}}}}", "{\"start\":\"T\",\"recurrenceOverrides/D\":null}", NULL},
        {LEFT, "{\"title\":\"A\",\"start\":\"S\",\"duration\":\"PT1H\",\"locations\":{\"1\":{\"name\":\"Hall\"}},\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"}},\"sequence\":3,\"recurrenceOverrides\":{\"D\":{\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"},\"p3\":{\"calendarAddress\":\"mailto:c@x\",\"participationStatus\":\"needs-action\"}},\"title\":\"C\"}}}", "{\"title\":\"T\"}", NULL},
        {LEFT, "{\"title\":\"A\",\"start\":\"S\",\"duration\":\"PT1H\",\"locations\":{\"1\":{\"name\":\"Hall\"}},\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"}},\"sequence\":3,\"recurrenceOverrides\":{\"D\":{\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"},\"p3\":{\"calendarAddress\":\"mailto:c@x\",\"participationStatus\":\"needs-action\"}},\"title\":\"C\"}}}", "{\"start\":\"T\",\"recurrenceOverrides/E\":{\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"},\"p3\":{\"calendarAddress\":\"mailto:c@x\",\"participationStatus\":\"needs-action\"}},\"title\":\"C\"}}", NULL},
        {HEALED, "{\"title\":\"A\",\"start\":\"S\",\"duration\":\"PT1H\",\"locations\":{\"1\":{\"name\":\"Hall\"}},\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\",\"participationStatus\":\"accepted\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\",\"participationStatus\":\"needs-action\"},\"p3\":{\"calendarAddress\":\"mailto:c@x\",\"participationStatus\":\"needs-action\"}},\"sequence\":3,\"isOrigin\":true,\"recurrenceOverrides\":{\"D\":{\"participants\":{\"u\":{\"calendarAddress\":\"mailto:b@x\",\"participationStatus\":\"accepted\"},\"v\":{\"calendarAddress\":\"mailto:a@x\"}},\"updated\":\"U\"}}}", "{}", "{\"recurrenceOverrides/D\":{\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\",\"participationStatus\":\"accepted\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\",\"participationStatus\":\"accepted\"},\"p3\":{\"calendarAddress\":\"mailto:c@x\",\"participationStatus\":\"needs-action\"}},\"start\":\"D\",\"title\":\"A\",\"duration\":\"PT1H\",\"locations\":{\"1\":{\"name\":\"Hall\"}}}}"},
        {HEALED, "{\"title\":\"A\",\"start\":\"S\",\"duration\":\"PT1H\",\"locations\":{\"1\":{\"name\":\"Hall\"}},\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\"},\"p3\":{\"calendarAddress\":\"mailto:c@x\"}},\"sequence\":3,\"isOrigin\":true,\"recurrenceOverrides\":{\"D\":{\"participants\":{\"u\":{\"calendarAddress\":\"mailto:b@x\",\"participationStatus\":\"accepted\"},\"v\":{\"calendarAddress\":\"mailto:a@x\"}}}}}", "{}", NULL},
        {HEALED, "{\"title\":\"A\",\"start\":\"S\",\"duration\":\"PT1H\",\"locations\":{\"1\":{\"name\":\"Hall\"}},\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\"},\"p3\":{\"calendarAddress\":\"mailto:c@x\"}},\"sequence\":3,\"isOrigin\":false,\"recurrenceOverrides\":{\"D\":{\"participants\":{\"u\":{\"calendarAddress\":\"mailto:b@x\",\"participationStatus\":\"accepted\"},\"v\":{\"calendarAddress\":\"mailto:a@x\"}},\"updated\":\"U\"}}}", "{}", NULL},
        {HEALED, "{\"title\":\"A\",\"start\":\"S\",\"duration\":\"PT1H\",\"locations\":{\"1\":{\"name\":\"Hall\"}},\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\"}},\"sequence\":3,\"isOrigin\":true,\"recurrenceOverrides\":{\"D\":{\"participants\":{\"u\":{\"calendarAddress\":\"mailto:b@x\",\"participationStatus\":\"accepted\"},\"v\":{\"calendarAddress\":\"mailto:a@x\"}},\"updated\":\"U\"}}}", "{}", "{\"recurrenceOverrides/D\":{\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\",\"participationStatus\":\"accepted\"}},\"start\":\"D\",\"title\":\"A\",\"duration\":\"PT1H\",\"locations\":{\"1\":{\"name\":\"Hall\"}}}}"}, // nobody is lost, and the day says no time of its own (seed 7006)
        // and an answer to all of them reaches a day that said the same, at the same time (seed 3104)
        {HEALED, "{\"title\":\"A\",\"start\":\"S\",\"duration\":\"PT1H\",\"locations\":{\"1\":{\"name\":\"Hall\"}},\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\",\"participationStatus\":\"accepted\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\",\"participationStatus\":\"tentative\"}},\"sequence\":3,\"isOrigin\":true,\"recurrenceOverrides\":{\"D\":{\"start\":\"D\",\"title\":\"C\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\",\"participationStatus\":\"accepted\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\",\"participationStatus\":\"declined\"}}}}}", "{\"title\":\"A\",\"start\":\"S\",\"duration\":\"PT1H\",\"locations\":{\"1\":{\"name\":\"Hall\"}},\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\",\"participationStatus\":\"accepted\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\",\"participationStatus\":\"declined\"}},\"sequence\":3,\"isOrigin\":true,\"recurrenceOverrides\":{\"D\":{\"start\":\"D\",\"title\":\"C\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\",\"participationStatus\":\"accepted\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\",\"participationStatus\":\"declined\"}}}}}", "{\"recurrenceOverrides/D\":{\"start\":\"D\",\"title\":\"C\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\",\"participationStatus\":\"accepted\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\",\"participationStatus\":\"tentative\"}},\"duration\":\"PT1H\",\"locations\":{\"1\":{\"name\":\"Hall\"}}}}"},
        {HEALED, "{\"title\":\"A\",\"start\":\"S\",\"duration\":\"PT1H\",\"locations\":{\"1\":{\"name\":\"Hall\"}},\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\",\"participationStatus\":\"accepted\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\",\"participationStatus\":\"tentative\"}},\"sequence\":3,\"isOrigin\":true,\"recurrenceOverrides\":{\"D\":{\"start\":\"D\",\"title\":\"C\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\",\"participationStatus\":\"accepted\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\",\"participationStatus\":\"accepted\"}}}}}", "{\"title\":\"A\",\"start\":\"S\",\"duration\":\"PT1H\",\"locations\":{\"1\":{\"name\":\"Hall\"}},\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\",\"participationStatus\":\"accepted\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\",\"participationStatus\":\"declined\"}},\"sequence\":3,\"isOrigin\":true,\"recurrenceOverrides\":{\"D\":{\"start\":\"D\",\"title\":\"C\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\",\"participationStatus\":\"accepted\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\",\"participationStatus\":\"accepted\"}}}}}", NULL},
        {HEALED, "{\"title\":\"A\",\"start\":\"S\",\"duration\":\"PT1H\",\"locations\":{\"1\":{\"name\":\"Hall\"}},\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\",\"participationStatus\":\"accepted\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\",\"participationStatus\":\"accepted\"}},\"sequence\":3,\"isOrigin\":true,\"recurrenceOverrides\":{\"D\":{\"start\":\"T\",\"title\":\"C\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\",\"participationStatus\":\"accepted\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\",\"participationStatus\":\"needs-action\"}}}}}", "{\"title\":\"A\",\"start\":\"S\",\"duration\":\"PT1H\",\"locations\":{\"1\":{\"name\":\"Hall\"}},\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\",\"participationStatus\":\"accepted\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\",\"participationStatus\":\"needs-action\"}},\"sequence\":3,\"isOrigin\":true,\"recurrenceOverrides\":{\"D\":{\"start\":\"T\",\"title\":\"C\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\",\"participationStatus\":\"accepted\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\",\"participationStatus\":\"needs-action\"}}}}}", NULL},
        {HEALED, "{\"title\":\"A\",\"start\":\"S\",\"duration\":\"PT1H\",\"locations\":{\"1\":{\"name\":\"Hall\"}},\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\",\"participationStatus\":\"accepted\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\",\"participationStatus\":\"needs-action\"}},\"sequence\":3,\"isOrigin\":true,\"recurrenceOverrides\":{\"D\":{\"start\":\"D\",\"title\":\"C\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\",\"participationStatus\":\"accepted\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\",\"participationStatus\":\"accepted\"}}}}}", "{\"title\":\"A\",\"start\":\"S\",\"duration\":\"PT1H\",\"locations\":{\"1\":{\"name\":\"Hall\"}},\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\",\"participationStatus\":\"accepted\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\",\"participationStatus\":\"accepted\"}},\"sequence\":3,\"isOrigin\":true,\"recurrenceOverrides\":{\"D\":{\"start\":\"D\",\"title\":\"C\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\",\"participationStatus\":\"accepted\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\",\"participationStatus\":\"accepted\"}}}}}", NULL},
        {HEALED, "{\"title\":\"A\",\"start\":\"S\",\"duration\":\"PT1H\",\"locations\":{\"1\":{\"name\":\"Hall\"}},\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\",\"participationStatus\":\"accepted\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\",\"participationStatus\":\"tentative\"}},\"sequence\":3,\"isOrigin\":true,\"recurrenceOverrides\":{\"D\":{\"start\":\"D\",\"title\":\"C\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\",\"participationStatus\":\"accepted\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\",\"participationStatus\":\"declined\"}}}},\"version\":\"2.0\"}", "{\"title\":\"A\",\"start\":\"S\",\"duration\":\"PT1H\",\"locations\":{\"1\":{\"name\":\"Hall\"}},\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\",\"participationStatus\":\"accepted\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\",\"participationStatus\":\"declined\"}},\"sequence\":3,\"isOrigin\":true,\"recurrenceOverrides\":{\"D\":{\"start\":\"D\",\"title\":\"C\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\",\"participationStatus\":\"accepted\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\",\"participationStatus\":\"declined\"}}}}}", NULL},
        {HEALED, "{\"title\":\"A\",\"start\":\"S\",\"duration\":\"PT1H\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\",\"participationStatus\":\"accepted\",\"roles\":{\"owner\":true,\"attendee\":true}},\"p2\":{\"calendarAddress\":\"mailto:b@x\",\"participationStatus\":\"needs-action\"},\"o\":{\"calendarAddress\":\"mailto:a@x\"}},\"isOrigin\":true,\"recurrenceOverrides\":{\"D\":{\"start\":\"D\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\",\"participationStatus\":\"accepted\",\"roles\":{\"owner\":true,\"attendee\":true}},\"p2\":{\"calendarAddress\":\"mailto:b@x\",\"participationStatus\":\"needs-action\"},\"o\":{\"calendarAddress\":\"mailto:a@x\"}}}}}", "{\"title\":\"A\",\"start\":\"S\",\"duration\":\"PT1H\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\",\"participationStatus\":\"accepted\",\"roles\":{\"owner\":true,\"attendee\":true}},\"p2\":{\"calendarAddress\":\"mailto:b@x\",\"participationStatus\":\"needs-action\"},\"o\":{\"calendarAddress\":\"mailto:a@x\"}},\"isOrigin\":true}", NULL}, // the organiser, twice: he has not just answered
        // Stalwart 1: a late answer brings a guest back to a day that he was taken off (seed 7023). Not who was asked again, nor somebody else
        {HEALED, "{\"title\":\"A\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\"},\"p3\":{\"calendarAddress\":\"mailto:c@x\"}},\"version\":\"2.0\",\"isOrigin\":true,\"recurrenceOverrides\":{\"D\":{\"participants/p2\":{\"calendarAddress\":\"mailto:c@x\",\"roles\":{\"attendee\":true}},\"participants/p3\":null,\"participants/u\":{\"calendarAddress\":\"mailto:b@x\",\"participationStatus\":\"accepted\"}}}}", "{}", "{\"recurrenceOverrides/D\":{\"participants/p2\":{\"calendarAddress\":\"mailto:c@x\",\"roles\":{\"attendee\":true}},\"participants/p3\":null}}"},
        {HEALED, "{\"title\":\"A\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\"},\"p3\":{\"calendarAddress\":\"mailto:c@x\"}},\"version\":\"2.0\",\"isOrigin\":true,\"recurrenceOverrides\":{\"D\":{\"participants/p2\":{\"calendarAddress\":\"mailto:b@x\",\"participationStatus\":\"accepted\"},\"participants/p3\":null}}}", "{}", NULL},
        {HEALED, "{\"title\":\"A\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"},\"p3\":{\"calendarAddress\":\"mailto:b@x\"}},\"version\":\"2.0\",\"isOrigin\":true,\"recurrenceOverrides\":{\"D\":{\"participants/u\":{\"calendarAddress\":\"mailto:b@x\",\"participationStatus\":\"accepted\"},\"participants/p3\":null,\"title\":\"C\"}}}", "{}", "{\"recurrenceOverrides/D\":{\"participants/p3\":null,\"title\":\"C\"}}"},
        {HEALED, "{\"title\":\"A\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"},\"p3\":{\"calendarAddress\":\"mailto:b@x\"}},\"version\":\"2.0\",\"isOrigin\":true,\"recurrenceOverrides\":{\"D\":{\"participants/u\":{\"calendarAddress\":\"mailto:b@x\",\"roles\":{\"attendee\":true}},\"participants/p3\":null,\"title\":\"C\"}}}", "{}", NULL},
        {HEALED, "{\"title\":\"A\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"},\"p3\":{\"calendarAddress\":\"mailto:b@x\"}},\"version\":\"2.0\",\"isOrigin\":true,\"recurrenceOverrides\":{\"D\":{\"participants/u\":{\"calendarAddress\":\"mailto:c@x\"},\"participants/p3\":null,\"title\":\"C\"}}}", "{}", NULL},
        {HEALED, "{\"title\":\"A\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"},\"p3\":{\"calendarAddress\":\"mailto:b@x\"}},\"version\":\"2.0\",\"isOrigin\":false,\"recurrenceOverrides\":{\"D\":{\"participants/u\":{\"calendarAddress\":\"mailto:b@x\",\"participationStatus\":\"accepted\"},\"participants/p3\":null,\"title\":\"C\"}}}", "{}", NULL},
        // Who was taken off his day for a moment is asked to it again, though he stood there here all the time (seed 3118): the order, against what the server has on that day
        {ASKS, "{\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"}},\"recurrenceOverrides\":{\"D\":{\"start\":\"T\"}}}", "{\"recurrenceOverrides/D\":{\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\"}}}}", "{\"recurrenceOverrides/D\":{\"start\":\"T\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\"}}}}"},
        {ASKS, "{\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\"}},\"recurrenceOverrides\":{\"D\":{\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\"}}}}}", "{\"recurrenceOverrides/D\":{\"title\":\"C\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\"},\"p3\":{\"calendarAddress\":\"mailto:c@x\"}}}}", "{\"recurrenceOverrides/D\":{\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\"},\"p3\":{\"calendarAddress\":\"mailto:c@x\"}}}}"},
        {ASKS, "{\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\"}},\"recurrenceOverrides\":{\"D\":{\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"},\"p3\":{\"calendarAddress\":\"mailto:b@x\"}}}}}", "{\"recurrenceOverrides/D\":{\"title\":\"C\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\"},\"p3\":{\"calendarAddress\":\"mailto:c@x\"}}}}", "{\"recurrenceOverrides/D\":{\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"},\"p3\":{\"calendarAddress\":\"mailto:b@x\"},\"f9dc2860c\":{\"calendarAddress\":\"mailto:c@x\"}}}}"},
        {ASKS, "{\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\"},\"p3\":{\"calendarAddress\":\"mailto:c@x\"}},\"recurrenceOverrides\":{\"D\":{\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\"}}}}}", "{\"recurrenceOverrides/D\":{\"title\":\"C\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\"},\"p3\":{\"calendarAddress\":\"mailto:c@x\"}}}}", "{\"recurrenceOverrides/D\":{\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\"}}}}"},
        // An order whose answer was lost: is it done there? Nobody is told of it twice
        {THERE, "{\"title\":\"A\",\"start\":\"2031-03-04T09:00:00\",\"duration\":\"PT1H\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"}}}", "{\"freeBusyStatus\":\"free\"}", NULL},
        {THERE, "{\"title\":\"A\",\"start\":\"2031-03-04T09:00:00\",\"duration\":\"PT1H\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"}},\"freeBusyStatus\":\"free\"}", "{\"start\":\"2031-03-04T09:00:00\",\"freeBusyStatus\":\"free\"}", "{\"start\":\"2031-03-04T09:00:00\",\"freeBusyStatus\":\"free\"}"},
        {THERE, "{\"title\":\"A\",\"start\":\"2031-03-04T09:00:00\",\"duration\":\"PT1H\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"}}}", "{\"alerts\":{\"1\":{}}}", NULL},
        {THERE, "{\"title\":\"A\",\"start\":\"2031-03-04T09:00:00\",\"duration\":\"PT1H\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\",\"participationStatus\":\"needs-action\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\",\"participationStatus\":\"needs-action\"}},\"sequence\":3,\"recurrenceRule\":{\"frequency\":\"daily\",\"count\":4},\"recurrenceOverrides\":{\"2031-03-05T09:00:00\":{\"start\":\"2031-03-05T11:00:00\",\"title\":\"A\",\"duration\":\"PT1H\",\"participants\":{\"x\":{\"calendarAddress\":\"mailto:a@x\",\"participationStatus\":\"needs-action\"},\"y\":{\"calendarAddress\":\"mailto:b@x\",\"participationStatus\":\"accepted\"}},\"sequence\":4,\"status\":\"confirmed\"}}}", "{\"recurrenceOverrides/2031-03-05T09:00:00\":{\"start\":\"2031-03-05T11:00:00\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\",\"participationStatus\":\"needs-action\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\",\"participationStatus\":\"needs-action\"}}}}", "{\"recurrenceOverrides/2031-03-05T09:00:00\":{\"start\":\"2031-03-05T11:00:00\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\",\"participationStatus\":\"needs-action\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\",\"participationStatus\":\"needs-action\"}}}}"},
        {THERE, "{\"title\":\"A\",\"start\":\"2031-03-04T09:00:00\",\"duration\":\"PT1H\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\",\"participationStatus\":\"needs-action\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\",\"participationStatus\":\"needs-action\"}},\"sequence\":3,\"recurrenceRule\":{\"frequency\":\"daily\",\"count\":4}}", "{\"recurrenceOverrides\":{\"2031-03-05T09:00:00\":{\"start\":\"2031-03-05T11:00:00\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\",\"participationStatus\":\"needs-action\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\",\"participationStatus\":\"needs-action\"}}}}}", NULL},
        {THERE, "{\"title\":\"B\",\"start\":\"2031-03-04T09:00:00\",\"duration\":\"PT1H\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\",\"participationStatus\":\"needs-action\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\",\"participationStatus\":\"needs-action\"}},\"sequence\":4,\"recurrenceRule\":{\"frequency\":\"daily\",\"count\":4}}", "{\"title\":\"B\"}", "{\"title\":\"B\"}"},
        {THERE, "{\"title\":\"A\",\"start\":\"2031-03-04T09:00:00\",\"duration\":\"PT1H\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\",\"participationStatus\":\"needs-action\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\",\"participationStatus\":\"needs-action\"}},\"sequence\":3,\"recurrenceRule\":{\"frequency\":\"daily\",\"count\":4}}", "{\"title\":\"B\"}", NULL},
        {THERE, "{\"title\":\"A\",\"start\":\"2031-03-04T09:00:00\",\"duration\":\"PT1H\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\",\"participationStatus\":\"needs-action\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\",\"participationStatus\":\"needs-action\"}},\"sequence\":3,\"recurrenceRule\":{\"frequency\":\"daily\",\"count\":4},\"recurrenceOverrides\":{\"2031-03-05T09:00:00\":{\"excluded\":true}}}", "{\"recurrenceOverrides/2031-03-05T09:00:00\":{\"excluded\":true}}", "{\"recurrenceOverrides/2031-03-05T09:00:00\":{\"excluded\":true}}"},
        {THERE, "{\"title\":\"A\",\"start\":\"2031-03-04T09:00:00\",\"duration\":\"PT1H\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\",\"participationStatus\":\"needs-action\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\",\"participationStatus\":\"needs-action\"}},\"sequence\":3,\"recurrenceRule\":{\"frequency\":\"daily\",\"count\":4},\"recurrenceOverrides\":{\"2031-03-05T09:00:00\":{\"start\":\"2031-03-05T11:00:00\",\"title\":\"A\",\"duration\":\"PT1H\",\"participants\":{\"x\":{\"calendarAddress\":\"mailto:a@x\",\"participationStatus\":\"needs-action\"},\"y\":{\"calendarAddress\":\"mailto:b@x\",\"participationStatus\":\"accepted\"}},\"sequence\":4,\"status\":\"confirmed\"}}}", "{\"recurrenceOverrides/2031-03-05T09:00:00\":null}", NULL},
        {THERE, "{\"title\":\"A\",\"start\":\"2031-03-04T09:00:00\",\"duration\":\"PT1H\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\",\"participationStatus\":\"needs-action\"}},\"sequence\":3,\"recurrenceRule\":{\"frequency\":\"daily\",\"count\":4}}", "{\"participants/p2\":null}", "{\"participants/p2\":null}"},
        {THERE, "{\"title\":\"A\",\"start\":\"2031-03-04T09:00:00\",\"duration\":\"PT1H\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\",\"participationStatus\":\"needs-action\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\",\"participationStatus\":\"needs-action\"}},\"sequence\":3,\"recurrenceRule\":{\"frequency\":\"daily\",\"count\":4}}", "{\"participants/f1\":{\"calendarAddress\":\"mailto:c@x\",\"participationStatus\":\"needs-action\"}}", NULL},
        {THERE, "{\"title\":\"A\",\"start\":\"2031-03-04T10:00:00\",\"duration\":\"PT1H\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\",\"participationStatus\":\"needs-action\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\",\"participationStatus\":\"needs-action\"}},\"sequence\":3,\"recurrenceRule\":{\"frequency\":\"daily\",\"count\":4}}", "{\"start\":\"2031-03-04T10:00:00\"}", "{\"start\":\"2031-03-04T10:00:00\"}"},
        {THERE, "{\"title\":\"A\",\"start\":\"2031-03-04T09:00:00\",\"duration\":\"PT1H\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\",\"participationStatus\":\"needs-action\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\",\"participationStatus\":\"needs-action\"}},\"sequence\":3,\"recurrenceRule\":{\"frequency\":\"daily\",\"count\":4}}", "{\"start\":\"2031-03-04T10:00:00\"}", NULL},
        // The first who is ever asked, and to one day only: the organiser goes from the series for that moment, and Stalwart 0.15 writes of that day alone
        {FIRST, "{\"title\":\"A\",\"start\":\"S\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\",\"roles\":{\"owner\":true,\"attendee\":true}}},\"organizerCalendarAddress\":\"mailto:a@x\",\"recurrenceOverrides\":{\"D\":{\"start\":\"T\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\",\"roles\":{\"owner\":true,\"attendee\":true}}},\"organizerCalendarAddress\":\"mailto:a@x\"},\"E\":{\"start\":\"U\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\",\"roles\":{\"owner\":true,\"attendee\":true}}},\"organizerCalendarAddress\":\"mailto:a@x\"}}}", "{\"recurrenceOverrides/D\":{\"start\":\"T\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\",\"roles\":{\"owner\":true,\"attendee\":true}},\"p2\":{\"calendarAddress\":\"mailto:b@x\"}}}}", "{\"participants\":null,\"organizerCalendarAddress\":null,\"recurrenceOverrides/D\":{\"start\":\"T\"},\"recurrenceOverrides/E\":{\"start\":\"U\"}}"},
        {FIRST, "{\"title\":\"A\",\"start\":\"S\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\",\"roles\":{\"owner\":true,\"attendee\":true}}},\"organizerCalendarAddress\":\"mailto:a@x\"}", "{\"recurrenceOverrides\":{\"D\":{\"start\":\"D\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\",\"roles\":{\"owner\":true,\"attendee\":true}},\"p2\":{\"calendarAddress\":\"mailto:b@x\"}}}}}", "{\"participants\":null,\"organizerCalendarAddress\":null}"},
        {FIRST, "{\"title\":\"A\",\"start\":\"S\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\",\"roles\":{\"owner\":true,\"attendee\":true}}},\"organizerCalendarAddress\":\"mailto:a@x\",\"version\":\"2.0\"}", "{\"recurrenceOverrides\":{\"D\":{\"start\":\"D\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\",\"roles\":{\"owner\":true,\"attendee\":true}},\"p2\":{\"calendarAddress\":\"mailto:b@x\"}}}}}", NULL},
        {FIRST, "{\"title\":\"A\",\"start\":\"S\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\",\"roles\":{\"owner\":true,\"attendee\":true}},\"p3\":{\"calendarAddress\":\"mailto:c@x\"}},\"organizerCalendarAddress\":\"mailto:a@x\"}", "{\"recurrenceOverrides\":{\"D\":{\"start\":\"D\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\",\"roles\":{\"owner\":true,\"attendee\":true}},\"p2\":{\"calendarAddress\":\"mailto:b@x\"}}}}}", NULL},
        {FIRST, "{\"title\":\"A\",\"start\":\"S\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\",\"roles\":{\"owner\":true,\"attendee\":true}}},\"organizerCalendarAddress\":\"mailto:a@x\",\"recurrenceOverrides\":{\"E\":{\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\",\"roles\":{\"owner\":true,\"attendee\":true}},\"p3\":{\"calendarAddress\":\"mailto:c@x\"}}}}}", "{\"recurrenceOverrides/D\":{\"start\":\"D\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\",\"roles\":{\"owner\":true,\"attendee\":true}},\"p2\":{\"calendarAddress\":\"mailto:b@x\"}}}}", NULL},
        {FIRST, "{\"title\":\"A\",\"start\":\"S\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\",\"roles\":{\"owner\":true,\"attendee\":true}}},\"organizerCalendarAddress\":\"mailto:a@x\"}", "{\"recurrenceOverrides\":{\"D\":{\"start\":\"D\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\",\"roles\":{\"owner\":true,\"attendee\":true}},\"p2\":{\"calendarAddress\":\"mailto:b@x\"}}}},\"title\":\"B\"}", NULL},
        {FIRST, "{\"title\":\"A\",\"start\":\"S\"}", "{\"recurrenceOverrides\":{\"D\":{\"start\":\"D\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\",\"roles\":{\"owner\":true,\"attendee\":true}},\"p2\":{\"calendarAddress\":\"mailto:b@x\"}}}}}", NULL},
        {FIRST, "{\"title\":\"A\",\"start\":\"S\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\",\"roles\":{\"owner\":true,\"attendee\":true}}},\"organizerCalendarAddress\":\"mailto:a@x\"}", "{\"recurrenceOverrides\":{\"D\":{\"start\":\"T\"}}}", NULL},
        {HEALED, "{\"title\":\"T\",\"start\":\"S\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:o@x\"},\"a\":{\"calendarAddress\":\"mailto:a@x\"},\"b\":{\"calendarAddress\":\"mailto:b@x\"}},\"isOrigin\":true,\"recurrenceOverrides\":{\"D\":{\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:o@x\"},\"a\":{\"calendarAddress\":\"mailto:a@x\",\"participationStatus\":\"accepted\"},\"c\":{\"calendarAddress\":\"mailto:c@x\"}},\"updated\":\"U\"}}}", "{\"title\":\"T\",\"start\":\"S\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:o@x\"},\"a\":{\"calendarAddress\":\"mailto:a@x\"},\"b\":{\"calendarAddress\":\"mailto:b@x\"}},\"isOrigin\":true,\"recurrenceOverrides\":{\"D\":{\"start\":\"D\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:o@x\"},\"a\":{\"calendarAddress\":\"mailto:a@x\"},\"c\":{\"calendarAddress\":\"mailto:c@x\"}}}}}", NULL}, // B was taken off that day, C asked to it alone, and A answers: it had guests of its own
        {HEALED, "{\"title\":\"T\",\"start\":\"S\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:o@x\"},\"a\":{\"calendarAddress\":\"mailto:a@x\"},\"b\":{\"calendarAddress\":\"mailto:b@x\"}},\"isOrigin\":true,\"recurrenceOverrides\":{\"D\":{\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:o@x\"},\"a\":{\"calendarAddress\":\"mailto:a@x\",\"participationStatus\":\"accepted\"},\"c\":{\"calendarAddress\":\"mailto:c@x\"}},\"updated\":\"U\"}}}", "{}", NULL}, // the same, and it was not seen before
        {HEALED, "{\"title\":\"T\",\"start\":\"S\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:o@x\"},\"a\":{\"calendarAddress\":\"mailto:a@x\"},\"b\":{\"calendarAddress\":\"mailto:b@x\"}},\"isOrigin\":true,\"recurrenceOverrides\":{\"D\":{\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:o@x\"},\"a\":{\"calendarAddress\":\"mailto:a@x\",\"participationStatus\":\"accepted\"}},\"updated\":\"U\"}}}", "{\"title\":\"T\",\"start\":\"S\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:o@x\"},\"a\":{\"calendarAddress\":\"mailto:a@x\"},\"b\":{\"calendarAddress\":\"mailto:b@x\"}},\"isOrigin\":true,\"recurrenceOverrides\":{\"D\":{\"start\":\"D\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:o@x\"},\"a\":{\"calendarAddress\":\"mailto:a@x\"}}}}}", NULL}, // the same, without C
        {HEALED, "{\"title\":\"T\",\"start\":\"S\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:o@x\"},\"a\":{\"calendarAddress\":\"mailto:a@x\"},\"b\":{\"calendarAddress\":\"mailto:b@x\"}},\"isOrigin\":true,\"recurrenceOverrides\":{\"D\":{\"start\":\"D\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:o@x\"},\"a\":{\"calendarAddress\":\"mailto:a@x\",\"participationStatus\":\"accepted\"}},\"updated\":\"U\"}}}", "{}", NULL}, // with a time
        {HEALED, "{\"title\":\"T\",\"start\":\"S\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:o@x\"},\"a\":{\"calendarAddress\":\"mailto:a@x\"},\"b\":{\"calendarAddress\":\"mailto:b@x\"}},\"isOrigin\":true,\"recurrenceOverrides\":{\"D\":{\"participants\":{\"a\":{\"calendarAddress\":\"mailto:a@x\",\"participationStatus\":\"accepted\"}},\"updated\":\"U\"}}}", "{\"title\":\"T\",\"start\":\"S\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:o@x\"},\"a\":{\"calendarAddress\":\"mailto:a@x\"},\"b\":{\"calendarAddress\":\"mailto:b@x\"}},\"isOrigin\":true,\"recurrenceOverrides\":{\"D\":{\"participants\":{\"a\":{\"calendarAddress\":\"mailto:a@x\",\"participationStatus\":\"accepted\"}},\"updated\":\"U\"}}}", "{\"recurrenceOverrides/D\":{\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:o@x\"},\"a\":{\"calendarAddress\":\"mailto:a@x\",\"participationStatus\":\"accepted\"},\"b\":{\"calendarAddress\":\"mailto:b@x\"}},\"start\":\"D\",\"title\":\"T\"}}"}, // seen like that already, by a run that ended then
        // Who was taken out for a moment is added to what is there then; nobody and nothing of another computer's goes for it
        {BACK_ON, "{\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:o@x\"}},\"recurrenceOverrides\":{\"D\":{\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:o@x\"}}}}}", "{\"recurrenceOverrides/D\":{\"participants\":{\"c\":{\"calendarAddress\":\"mailto:c@x\"}}}}", "{\"recurrenceOverrides/D/participants\":{\"p1\":{\"calendarAddress\":\"mailto:o@x\"},\"c\":{\"calendarAddress\":\"mailto:c@x\"}}}"},
        {BACK_ON, "{\"participants\":{\"x\":{\"calendarAddress\":\"mailto:b@x\"}}}", "{\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:o@x\"}},\"organizerCalendarAddress\":\"mailto:o@x\"}", "{\"participants\":{\"x\":{\"calendarAddress\":\"mailto:b@x\"},\"p1\":{\"calendarAddress\":\"mailto:o@x\"}},\"organizerCalendarAddress\":\"mailto:o@x\"}"},
        {BACK_ON, "{\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:b@x\"}}}", "{\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:o@x\"}}}", "{\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:b@x\"},\"b0\":{\"calendarAddress\":\"mailto:o@x\"}}}"},
        {BACK_ON, "{\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:o@x\"}},\"recurrenceOverrides\":{\"D\":{\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:o@x\"},\"z\":{\"calendarAddress\":\"mailto:c@x\"}}}}}", "{\"recurrenceOverrides/D\":{\"participants\":{\"c\":{\"calendarAddress\":\"mailto:c@x\"}}}}", NULL},
        {BACK_ON, "{\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:o@x\"}},\"recurrenceOverrides\":{\"D\":{\"excluded\":true}}}", "{\"recurrenceOverrides/D\":{\"participants\":{\"c\":{\"calendarAddress\":\"mailto:c@x\"}}}}", NULL},
        {BACK_ON, "{\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:o@x\"}}}", "{\"recurrenceOverrides/D\":{\"participants\":{\"c\":{\"calendarAddress\":\"mailto:c@x\"}}}}", NULL},
        {BACK_ON, "{\"recurrenceOverrides\":{\"D\":{\"start\":\"D\"}}}", "{\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:o@x\"}},\"recurrenceOverrides/D\":{\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:o@x\"}},\"organizerCalendarAddress\":\"mailto:o@x\"}}", "{\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:o@x\"}},\"recurrenceOverrides/D/participants\":{\"p1\":{\"calendarAddress\":\"mailto:o@x\"}},\"recurrenceOverrides/D/organizerCalendarAddress\":\"mailto:o@x\"}"},
        {OFF, "{\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:o@x\"}},\"recurrenceOverrides\":{\"D\":{\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:o@x\"},\"c\":{\"calendarAddress\":\"mailto:c@x\"}}}}}", "{\"recurrenceOverrides/D\":{\"participants\":{\"c\":{\"calendarAddress\":\"mailto:c@x\"}}}}", "{\"recurrenceOverrides/D/participants\":{\"p1\":{\"calendarAddress\":\"mailto:o@x\"}}}"},
        {OFF, "{\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:o@x\"}},\"recurrenceOverrides\":{\"D\":{\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:o@x\"}}}}}", "{\"recurrenceOverrides/D\":{\"participants\":{\"c\":{\"calendarAddress\":\"mailto:c@x\"}}}}", NULL},
        {OFF, "{\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:o@x\"},\"c\":{\"calendarAddress\":\"mailto:c@x\"}},\"recurrenceOverrides\":{\"D\":{\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:o@x\"},\"c\":{\"calendarAddress\":\"mailto:c@x\"}}}}}", "{\"recurrenceOverrides/D\":{\"participants\":{\"c\":{\"calendarAddress\":\"mailto:c@x\"}}}}", NULL},
        {NEWS, "{\"version\":\"2.0\",\"start\":\"2031-03-04T09:00:00\",\"participants\":{\"ea084731-8443-58f6-ae6f-eff0847058a3\":{\"calendarAddress\":\"mailto:a@x\",\"roles\":{\"owner\":true}},\"p2\":{\"calendarAddress\":\"mailto:b@x\"}},\"organizerCalendarAddress\":\"mailto:a@x\"}", "{\"participants/p2\":{\"calendarAddress\":\"mailto:b@x\",\"participationStatus\":\"needs-action\"}}", NULL}, // guests whom nobody has asked, and now they are
        {NEWS, "{\"start\":\"2031-03-04T09:00:00\",\"participants\":{\"p2\":{\"calendarAddress\":\"mailto:b@x\"}}}", "{\"organizerCalendarAddress\":\"mailto:a@x\"}", NULL},
        {NEWS, "{\"title\":\"A\",\"start\":\"2031-03-04T09:00:00\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\",\"participationStatus\":\"declined\"}}}", "{\"title\":\"A\"}", "{\"title\":\"A\"}"},
        {NEWS, "{\"title\":\"A\",\"start\":\"2031-03-04T09:00:00\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\",\"participationStatus\":\"declined\"}}}", "{\"participants/p2/participationStatus\":\"needs-action\"}", NULL},
        {NEWS, "{\"title\":\"A\",\"start\":\"2031-03-04T09:00:00\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\",\"participationStatus\":\"declined\"}}}", "{\"title\":\"B\"}", NULL},
        {NEWS, "{\"title\":\"A\",\"start\":\"2031-03-04T09:00:00\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\",\"participationStatus\":\"declined\"}}}", "{\"recurrenceOverrides/D\":{\"start\":\"D\",\"participants\":{\"x\":{\"calendarAddress\":\"mailto:a@x\"},\"y\":{\"calendarAddress\":\"mailto:b@x\",\"participationStatus\":\"declined\"}}}}", "{\"recurrenceOverrides/D\":{\"start\":\"D\",\"participants\":{\"x\":{\"calendarAddress\":\"mailto:a@x\"},\"y\":{\"calendarAddress\":\"mailto:b@x\",\"participationStatus\":\"declined\"}}}}"},
        {NEWS, "{\"title\":\"A\",\"start\":\"2031-03-04T09:00:00\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\",\"participationStatus\":\"declined\"}}}", "{\"recurrenceOverrides/D\":{\"start\":\"D\",\"participants\":{\"x\":{\"calendarAddress\":\"mailto:a@x\"},\"y\":{\"calendarAddress\":\"mailto:b@x\"}}}}", NULL},
        {NEWS, "{\"title\":\"A\",\"start\":\"2031-03-04T09:00:00\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\",\"participationStatus\":\"declined\"}}}", "{\"recurrenceOverrides/D\":{\"start\":\"D\",\"participants\":{\"x\":{\"calendarAddress\":\"mailto:a@x\"}}}}", NULL},
        {SINGLE, "{\"title\":\"A\",\"start\":\"S\",\"duration\":\"PT1H\",\"locations\":{\"1\":{\"name\":\"Hall\"}},\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"}},\"sequence\":3,\"recurrenceOverrides\":{\"D\":{\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"},\"p3\":{\"calendarAddress\":\"mailto:c@x\",\"participationStatus\":\"needs-action\"}},\"start\":\"D\"}}}", "{\"title\":\"B\"}", "[{\"title\":\"B\"},{\"recurrenceOverrides/D\":{\"start\":\"D\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"}}}},{\"recurrenceOverrides/D\":{\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"},\"p3\":{\"calendarAddress\":\"mailto:c@x\",\"participationStatus\":\"needs-action\"}},\"start\":\"D\",\"title\":\"B\",\"duration\":\"PT1H\",\"locations\":{\"1\":{\"name\":\"Hall\"}}}}]"},
        {SINGLE, "{\"title\":\"A\",\"start\":\"S\",\"duration\":\"PT1H\",\"locations\":{\"1\":{\"name\":\"Hall\"}},\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"}},\"sequence\":3,\"recurrenceOverrides\":{}}", "{\"title\":\"B\",\"recurrenceOverrides/D\":{\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"},\"p3\":{\"calendarAddress\":\"mailto:c@x\",\"participationStatus\":\"needs-action\"}},\"start\":\"D\"}}", "[{\"title\":\"B\",\"recurrenceOverrides/D\":{\"start\":\"D\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"}}}},null,{\"recurrenceOverrides/D\":{\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"},\"p3\":{\"calendarAddress\":\"mailto:c@x\",\"participationStatus\":\"needs-action\"}},\"start\":\"D\",\"title\":\"B\",\"duration\":\"PT1H\",\"locations\":{\"1\":{\"name\":\"Hall\"}}}}]"},
        {SINGLE, "{\"title\":\"A\",\"start\":\"S\",\"duration\":\"PT1H\",\"locations\":{\"1\":{\"name\":\"Hall\"}},\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"}},\"sequence\":3,\"recurrenceOverrides\":{}}", "{\"recurrenceOverrides/D\":{\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"},\"p3\":{\"calendarAddress\":\"mailto:c@x\",\"participationStatus\":\"needs-action\"}},\"start\":\"D\"}}", NULL},
        {SINGLE, "{\"title\":\"A\",\"start\":\"S\",\"duration\":\"PT1H\",\"locations\":{\"1\":{\"name\":\"Hall\"}},\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"}},\"sequence\":3,\"recurrenceOverrides\":{\"D\":{\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"},\"p3\":{\"calendarAddress\":\"mailto:c@x\",\"participationStatus\":\"needs-action\"}},\"start\":\"D\"}}}", "{\"recurrenceOverrides/D\":{\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"}}},\"title\":\"B\"}", NULL},
        {SINGLE, "{\"title\":\"A\",\"start\":\"S\",\"duration\":\"PT1H\",\"locations\":{\"1\":{\"name\":\"Hall\"}},\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"}},\"sequence\":3,\"version\":\"2.0\",\"recurrenceOverrides\":{\"D\":{\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"},\"p3\":{\"calendarAddress\":\"mailto:c@x\",\"participationStatus\":\"needs-action\"}},\"start\":\"D\"}}}", "{\"title\":\"B\"}", NULL},
        {SINGLE, NULL, "{\"title\":\"A\",\"start\":\"S\",\"duration\":\"PT1H\",\"locations\":{\"1\":{\"name\":\"Hall\"}},\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"}},\"sequence\":3,\"recurrenceOverrides\":{\"D\":{\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"},\"p3\":{\"calendarAddress\":\"mailto:c@x\",\"participationStatus\":\"needs-action\"}},\"start\":\"D\"}}}", "[{\"title\":\"A\",\"start\":\"S\",\"duration\":\"PT1H\",\"locations\":{\"1\":{\"name\":\"Hall\"}},\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"}},\"sequence\":3,\"recurrenceOverrides\":{\"D\":{\"start\":\"D\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"}}}}},null,{\"recurrenceOverrides/D\":{\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"},\"p3\":{\"calendarAddress\":\"mailto:c@x\",\"participationStatus\":\"needs-action\"}},\"start\":\"D\",\"title\":\"A\",\"duration\":\"PT1H\",\"locations\":{\"1\":{\"name\":\"Hall\"}}}}]"},
        {ASKED_AGAIN, "{\"title\":\"A\",\"start\":\"S\",\"duration\":\"PT1H\",\"locations\":{\"1\":{\"name\":\"Hall\"}},\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\",\"participationStatus\":\"needs-action\"}},\"sequence\":3}", "{\"participants/p2\":null,\"participants/f1\":{\"calendarAddress\":\"mailto:b@x\",\"participationStatus\":\"needs-action\"}}", "{\"participants/p2/participationStatus\":\"needs-action\"}"},
        {ASKED_AGAIN, "{\"title\":\"A\",\"start\":\"S\",\"duration\":\"PT1H\",\"locations\":{\"1\":{\"name\":\"Hall\"}},\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\",\"participationStatus\":\"needs-action\"}},\"sequence\":3}", "{\"participants/p2\":null,\"participants/f1\":{\"calendarAddress\":\"mailto:c@x\",\"participationStatus\":\"needs-action\"}}", "{\"participants/p2\":null,\"participants/f1\":{\"calendarAddress\":\"mailto:c@x\",\"participationStatus\":\"needs-action\"}}"},
        {KEPT, "{\"title\":\"A\",\"start\":\"S\",\"duration\":\"PT1H\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\",\"participationStatus\":\"accepted\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\",\"participationStatus\":\"accepted\"}},\"version\":\"2.0\",\"calendarIds\":{\"b\":true}}", "{\"recurrenceOverrides\":{\"D\":{\"start\":\"D\",\"freeBusyStatus\":\"busy\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\",\"participationStatus\":\"accepted\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\",\"participationStatus\":\"needs-action\"}}}},\"calendarIds\":{\"b\":true}}", "{\"calendarIds\":{\"b\":true}}"},
        {KEPT, "{\"title\":\"A\",\"start\":\"S\",\"duration\":\"PT1H\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\",\"participationStatus\":\"accepted\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\",\"participationStatus\":\"accepted\"}},\"version\":\"2.0\",\"calendarIds\":{\"b\":true}}", "{\"recurrenceOverrides\":{\"D\":{\"start\":\"D\",\"freeBusyStatus\":\"busy\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\",\"participationStatus\":\"accepted\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\",\"participationStatus\":\"needs-action\"}}},\"E\":{\"start\":\"T\",\"freeBusyStatus\":\"busy\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\",\"participationStatus\":\"accepted\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\",\"participationStatus\":\"needs-action\"}}},\"F\":{\"excluded\":true}}}", "{\"recurrenceOverrides\":{\"E\":{\"start\":\"T\",\"freeBusyStatus\":\"busy\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\",\"participationStatus\":\"accepted\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\",\"participationStatus\":\"needs-action\"}}},\"F\":{\"excluded\":true}}}"},
        {KEPT, "{\"title\":\"A\",\"start\":\"S\",\"duration\":\"PT1H\",\"locations\":{\"1\":{\"name\":\"Hall\"}},\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\",\"participationStatus\":\"accepted\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\",\"participationStatus\":\"accepted\"}},\"sequence\":3}", "{\"start\":\"S\",\"title\":\"B\",\"participants/p2/participationStatus\":\"needs-action\"}", "{\"start\":\"S\",\"title\":\"B\"}"},
        {KEPT, "{\"title\":\"A\",\"start\":\"S\",\"duration\":\"PT1H\",\"locations\":{\"1\":{\"name\":\"Hall\"}},\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\",\"participationStatus\":\"accepted\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\",\"participationStatus\":\"accepted\"}},\"sequence\":3}", "{\"start\":\"T\",\"participants/p2/participationStatus\":\"needs-action\"}", "{\"start\":\"T\",\"participants/p2/participationStatus\":\"needs-action\"}"},
        {KEPT, "{\"title\":\"A\",\"start\":\"S\",\"duration\":\"PT1H\",\"locations\":{\"1\":{\"name\":\"Hall\"}},\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\",\"participationStatus\":\"accepted\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\",\"participationStatus\":\"accepted\"}},\"sequence\":3,\"recurrenceOverrides\":{\"D\":{\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\",\"participationStatus\":\"accepted\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\",\"participationStatus\":\"accepted\"}},\"title\":\"C\"}}}", "{\"recurrenceOverrides/D\":{\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\",\"participationStatus\":\"needs-action\"}},\"title\":\"C\",\"start\":\"D\"},\"recurrenceOverrides/E\":null}", "{}"},
        {KEPT, "{\"title\":\"A\",\"start\":\"S\",\"duration\":\"PT1H\",\"locations\":{\"1\":{\"name\":\"Hall\"}},\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\",\"participationStatus\":\"accepted\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\",\"participationStatus\":\"accepted\"}},\"sequence\":3,\"recurrenceOverrides\":{\"D\":{\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\",\"participationStatus\":\"accepted\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\",\"participationStatus\":\"accepted\"}},\"title\":\"C\"}}}", "{\"recurrenceOverrides/D\":{\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\",\"participationStatus\":\"needs-action\"}},\"title\":\"C\",\"start\":\"T\"}}", "{\"recurrenceOverrides/D\":{\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:a@x\"},\"p2\":{\"calendarAddress\":\"mailto:b@x\",\"participationStatus\":\"needs-action\"}},\"title\":\"C\",\"start\":\"T\"}}"}};
    for (int i = 0; i < COUNT(TOLD); i++) {
        Arena a = {0};
        Buf b = {0};
        const Json *now = TOLD[i].now ? json_parse(&a, TOLD[i].now, strlen(TOLD[i].now)) : NULL, *patch = json_parse(&a, TOLD[i].patch, strlen(TOLD[i].patch));
        Json *before = NULL, *after = NULL;
        const Json *is = TOLD[i].what == WHOLE || TOLD[i].what == QUIET ? jmap_days_whole(&a, now, patch, TOLD[i].what == WHOLE) : TOLD[i].what == STAND ? jmap_days_stand(&a, now, patch) : TOLD[i].what == LINK ? jmap_link_told(&a, now, patch)
                       : TOLD[i].what == LEFT ? jmap_day_left(&a, now, patch) : TOLD[i].what == HEALED ? jmap_days_healed(&a, patch, now) : TOLD[i].what == SINGLE ? jmap_days_single(&a, now, patch, &before, &after)
                       : TOLD[i].what == ASKED_AGAIN ? jmap_guest_again(&a, now, patch) : TOLD[i].what == NEWS ? (jmap_nothing_new(&a, now, patch) ? patch : NULL) : TOLD[i].what == BACK_ON ? jmap_back_patch(&a, now, patch) : TOLD[i].what == OFF ? jmap_off_again(&a, now, patch) : TOLD[i].what == FIRST ? jmap_days_first(&a, now, patch, &after) : TOLD[i].what == THERE ? (jmap_order_there(&a, now, patch) ? patch : NULL) : TOLD[i].what == ASKS ? jmap_day_asked(&a, now, patch, day_there(&a, now)) : jmap_answers_kept(&a, now, patch);
        if (is && TOLD[i].what == SINGLE) { buf_str(&b, "["); json_write(is, &b); buf_str(&b, ","); if (before) json_write(before, &b); else buf_str(&b, "null"); buf_str(&b, ","); json_write(after, &b); buf_str(&b, "]"); }
        else if (is) json_write(is, &b);
        if (!TOLD[i].want) { CHECK(!is); if (is) printf("  told %d: %s\n", i, b.p); } else { SAME(b.p ? b.p : "", TOLD[i].want); }
        buf_free(&b); arena_free(&a);
    }
    // A day of somebody else's series that we were taken off is none of ours (seed 53010)
    static const struct { const char *is, *want; } MINE[] = {
        {"{\"participants\":{\"o\":{\"calendarAddress\":\"mailto:a@x\"},\"m\":{\"calendarAddress\":\"mailto:me@x\"}},\"isOrigin\":false,\"recurrenceOverrides\":{\"D\":{\"participants\":{\"o\":{\"calendarAddress\":\"mailto:a@x\"}}}}}", "{\"participants\":{\"o\":{\"calendarAddress\":\"mailto:a@x\"},\"m\":{\"calendarAddress\":\"mailto:me@x\"}},\"isOrigin\":false,\"recurrenceOverrides\":{\"D\":{\"excluded\":true}}}"},
        {"{\"participants\":{\"o\":{\"calendarAddress\":\"mailto:a@x\"},\"m\":{\"calendarAddress\":\"mailto:me@x\"}},\"isOrigin\":false,\"recurrenceOverrides\":{\"D\":{\"participants/m\":null}}}", "{\"participants\":{\"o\":{\"calendarAddress\":\"mailto:a@x\"},\"m\":{\"calendarAddress\":\"mailto:me@x\"}},\"isOrigin\":false,\"recurrenceOverrides\":{\"D\":{\"excluded\":true}}}"},
        {"{\"participants\":{\"o\":{\"calendarAddress\":\"mailto:a@x\"},\"m\":{\"calendarAddress\":\"mailto:me@x\"}},\"isOrigin\":false,\"recurrenceOverrides\":{\"D\":{\"title\":\"B\"}}}", "{\"participants\":{\"o\":{\"calendarAddress\":\"mailto:a@x\"},\"m\":{\"calendarAddress\":\"mailto:me@x\"}},\"isOrigin\":false,\"recurrenceOverrides\":{\"D\":{\"title\":\"B\"}}}"},
        {"{\"participants\":{\"o\":{\"calendarAddress\":\"mailto:a@x\"},\"m\":{\"calendarAddress\":\"mailto:me@x\"}},\"isOrigin\":false,\"recurrenceOverrides\":{\"D\":{\"participants\":{\"x\":{\"calendarAddress\":\"mailto:me@x\"}}}}}", "{\"participants\":{\"o\":{\"calendarAddress\":\"mailto:a@x\"},\"m\":{\"calendarAddress\":\"mailto:me@x\"}},\"isOrigin\":false,\"recurrenceOverrides\":{\"D\":{\"participants\":{\"x\":{\"calendarAddress\":\"mailto:me@x\"}}}}}"},
        {"{\"participants\":{\"o\":{\"calendarAddress\":\"mailto:a@x\"},\"m\":{\"calendarAddress\":\"mailto:me@x\"}},\"isOrigin\":true,\"recurrenceOverrides\":{\"D\":{\"participants\":{\"o\":{\"calendarAddress\":\"mailto:a@x\"}}}}}", "{\"participants\":{\"o\":{\"calendarAddress\":\"mailto:a@x\"},\"m\":{\"calendarAddress\":\"mailto:me@x\"}},\"isOrigin\":true,\"recurrenceOverrides\":{\"D\":{\"participants\":{\"o\":{\"calendarAddress\":\"mailto:a@x\"}}}}}"},
        {"{\"participants\":{\"o\":{\"calendarAddress\":\"mailto:a@x\"}},\"isOrigin\":false,\"recurrenceOverrides\":{\"D\":{\"participants\":{\"o\":{\"calendarAddress\":\"mailto:a@x\"}}}}}", "{\"participants\":{\"o\":{\"calendarAddress\":\"mailto:a@x\"}},\"isOrigin\":false,\"recurrenceOverrides\":{\"D\":{\"participants\":{\"o\":{\"calendarAddress\":\"mailto:a@x\"}}}}}"},
    };
    for (int i = 0; i < COUNT(MINE); i++) { Arena a = {0}; Buf b = {0}; json_write(jmap_days_mine(&a, json_parse(&a, MINE[i].is, strlen(MINE[i].is)), its_name, (void *)"me@x"), &b); SAME(b.p, MINE[i].want); buf_free(&b); arena_free(&a); }
    // Who would be asked by an order and is in no day of it when all that waits is done is not asked at all
    static const struct { const char *patch, *end, *want; } LAST[] = {
        {"{\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:o@x\"},\"a\":{\"calendarAddress\":\"mailto:a@x\"},\"b\":{\"calendarAddress\":\"mailto:b@x\"}},\"recurrenceOverrides/D\":{\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:o@x\"},\"b\":{\"calendarAddress\":\"mailto:b@x\"}}}}", "{\"title\":\"T\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:o@x\"},\"a\":{\"calendarAddress\":\"mailto:a@x\"}}}", "{\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:o@x\"},\"a\":{\"calendarAddress\":\"mailto:a@x\"}},\"recurrenceOverrides/D\":{\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:o@x\"}}}}"},
        {"{\"participants/b\":{\"calendarAddress\":\"mailto:b@x\"},\"title\":\"N\"}", "{\"title\":\"T\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:o@x\"},\"a\":{\"calendarAddress\":\"mailto:a@x\"}}}", "{\"title\":\"N\"}"},
        {"{\"participants/a\":{\"calendarAddress\":\"mailto:a@x\"}}", "{\"title\":\"T\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:o@x\"},\"a\":{\"calendarAddress\":\"mailto:a@x\"}}}", NULL},
        {"{\"participants/b\":{\"calendarAddress\":\"mailto:b@x\"}}", "{\"title\":\"T\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:o@x\"},\"a\":{\"calendarAddress\":\"mailto:a@x\"}},\"recurrenceOverrides\":{\"D\":{\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:o@x\"},\"b\":{\"calendarAddress\":\"mailto:b@x\"}}}}}", NULL},
        {"{\"recurrenceOverrides\":{\"D\":{\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:o@x\"},\"b\":{\"calendarAddress\":\"mailto:b@x\"}},\"title\":\"X\"},\"E\":{\"excluded\":true}}}", "{\"title\":\"T\",\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:o@x\"},\"a\":{\"calendarAddress\":\"mailto:a@x\"}}}", "{\"recurrenceOverrides\":{\"D\":{\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:o@x\"}},\"title\":\"X\"},\"E\":{\"excluded\":true}}}"},
    };
    static const char WAS[] = "{\"participants\":{\"p1\":{\"calendarAddress\":\"mailto:o@x\"}}}";
    for (int i = 0; i < COUNT(LAST); i++) {
        Arena a = {0};
        Buf b = {0};
        const Json *was = json_parse(&a, WAS, strlen(WAS)), *less = jmap_guests_last(&a, was, json_parse(&a, LAST[i].patch, strlen(LAST[i].patch)), json_parse(&a, LAST[i].end, strlen(LAST[i].end)));
        CHECK(was && !less == !LAST[i].want);
        if (less) { json_write(less, &b); SAME(b.p, LAST[i].want); }
        buf_free(&b); arena_free(&a);
    }
    // A server may send a list, or a word, where names belong: nothing of that is read, and nothing falls over it
    static const char *const ODD[] = {"[{\"participants\":{}}]", "[]", "[null]", "\"x\"", "7", "true", "null", "{\"D\":[{}]}", "{\"D\":7}", "{\"D\":{\"participants\":[{\"calendarAddress\":\"mailto:me@x\"}]}}", "{\"D\":{\"participants\":{\"a\":[1]}}}", "{\"\":{}}"};
    static const char TO[] = "{\"start\":\"2031-03-04T10:00:00\",\"participants/p1\":null,\"recurrenceOverrides/D\":{\"title\":\"B\"}}";
    for (int i = 0; i < COUNT(ODD) * COUNT(ODD); i++) {
        Arena a = {0};
        char text[700];
        snprintf(text, sizeof text, "{\"start\":\"2031-03-04T09:00:00\",\"isOrigin\":%s,\"participants\":%s,\"recurrenceOverrides\":%s}", i % 2 ? "true" : "false", i / COUNT(ODD) ? ODD[i / COUNT(ODD)] : "{\"p1\":{\"calendarAddress\":\"mailto:me@x\"}}", ODD[i % COUNT(ODD)]);
        const Json *raw = json_parse(&a, text, strlen(text)), *to = json_parse(&a, TO, strlen(TO)), *order;
        CHECK(raw && to);
        for (int k = 0; k < 2; k++) {
            const Json *ev = k ? jmap_event_sound(&a, raw) : raw;
            Json **days, *x = NULL, *y = NULL;
            const char **ids;
            CalEvent c = {0};
            jmap_event_from_json(ev, &c, its_name, (void *)"me@x"); event_clear(&c);
            jmap_event_exceptions(&a, ev, &days, &ids); jmap_days_mine(&a, ev, its_name, (void *)"me@x"); jmap_days_healed(&a, raw, ev); order = jmap_event_fitted(&a, raw, ev, to);
            jmap_days_stand(&a, ev, order); jmap_days_single(&a, ev, order, &x, &y); jmap_days_first(&a, ev, order, &x); jmap_days_whole(&a, ev, order, true); jmap_days_stay(&a, ev, order); jmap_day_left(&a, ev, order); jmap_answers_kept(&a, ev, order); jmap_order_there(&a, ev, order);
            jmap_link_told(&a, ev, order); jmap_guest_again(&a, ev, order); jmap_day_asked(&a, ev, to, order); jmap_back_patch(&a, ev, raw); jmap_off_again(&a, ev, raw); jmap_back_joined(&a, ev, raw); jmap_guests_off(&a, ev, raw); jmap_unasked_kept(&a, ev, order, true); free(answer_patch_json(ev, "D", to, its_name, (void *)"me@x"));
        }
        arena_free(&a);
    }
    // An answer counts for the time that it was given to: in the calendar, or in the letter where that is newer. Where the event lies elsewhere by now nobody has answered
    static const char MEANT[] = "{\"start\":\"2031-03-04T09:00:00\",\"timeZone\":\"Etc/UTC\",\"duration\":\"PT1H\",\"recurrenceRule\":{\"frequency\":\"daily\",\"count\":4},\"recurrenceOverrides\":{\"2031-03-05T09:00:00\":{\"start\":\"2031-03-05T12:00:00\"}}}";
    const i64 nine = time_parse_iso("2031-03-04T09:00:00Z"), noon = time_parse_iso("2031-03-05T12:00:00Z"), hour = 3600, whole_day = 86400;
    const struct { const char *day; i64 seen[4]; bool is; } SEEN[] = {{NULL, {0}, true}, {NULL, {nine, nine + hour}, true}, {NULL, {nine, nine + 2 * hour}, false}, {NULL, {nine - hour, nine}, false}, {NULL, {nine - hour, nine, nine, nine + hour}, true}, {"2031-03-05T09:00:00", {noon, noon + hour}, true},
        {"2031-03-05T09:00:00", {nine + whole_day, nine + whole_day + hour}, false}, {"2031-03-06T09:00:00", {nine + 2 * whole_day, nine + 2 * whole_day + hour}, true}, {"2031-03-06T09:00:00", {nine, nine + hour}, false}, {"2031-03-06T09:00:00", {0}, true},
        {"2031-03-09T09:00:00", {nine + 5 * whole_day, nine + 5 * whole_day + hour}, false}, {"2031-03-09T09:00:00", {0}, false}}; // the last two: the series has ended before, and no answer makes that day again
    for (int i = 0; i < COUNT(SEEN); i++) { Arena a = {0}; CHECK(jmap_answer_meant(&a, json_parse(&a, MEANT, strlen(MEANT)), SEEN[i].day, SEEN[i].seen) == SEEN[i].is || (printf("  seen %d\n", i), false)); arena_free(&a); }
    object_there = NULL; served_clear();
}
// Random stories of that, against a plain list of what there is
typedef struct { bool there; int title, place, alarm, said; i64 start; } PEvent; // said: what the guest has answered
typedef struct { struct { bool there; u32 flags; u8 in; } mail[6]; PEvent event[4]; } PWorld;
static const char *event_name(int i) { static char s[4][4]; snprintf(s[i], 4, "e%d", i); return s[i]; }
static PWorld world_here(void) {
    PWorld w = {0};
    for (int i = 0; i < COUNT(w.mail); i++) {
        const Email *e = email_get(letter_id(i));
        if (!e) continue;
        w.mail[i].there = true, w.mail[i].flags = e->flags & (F_SEEN | F_STAR);
        for (int k = 0; k < 4; k++) if (email_in(e, boxes_of[k])) w.mail[i].in |= (u8)(1 << k);
    }
    for (int i = 0; i < COUNT(w.event); i++) {
        const CalEvent *e = event_get(event_find_uid(event_name(i)));
        if (e) w.event[i] = (PEvent){true, atoi(e->title + 1), e->place && *e->place ? atoi(e->place + 1) : 0, e->alarms.n ? e->alarms.v[0] : 0, e->guests.n > 1 ? e->guests.v[1].status : -1, e->start};
    }
    return w;
}
static bool world_is(const PWorld *w, const char *what, u32 seed) {
    const PWorld is = world_here();
    for (int i = 0; i < COUNT(w->mail); i++) if (w->mail[i].there != is.mail[i].there || (is.mail[i].there && (w->mail[i].flags != is.mail[i].flags || w->mail[i].in != is.mail[i].in))) { printf("story %u, %s: letter %d is %d %x in %x, not %d %x in %x\n", seed, what, i, is.mail[i].there, is.mail[i].flags, is.mail[i].in, w->mail[i].there, w->mail[i].flags, w->mail[i].in); return false; }
    for (int i = 0; i < COUNT(w->event); i++) {
        const PEvent *a = &is.event[i], *b = &w->event[i];
        if (a->there == b->there && (!a->there || (a->title == b->title && a->place == b->place && a->alarm == b->alarm && a->said == b->said && a->start == b->start))) continue;
        printf("story %u, %s: event %d is %d T%d P%d alarm %d said %d at %lld, not %d T%d P%d alarm %d said %d at %lld\n", seed, what, i, a->there, a->title, a->place, a->alarm, a->said, (long long)a->start, b->there, b->title, b->place, b->alarm, b->said, (long long)b->start);
        return false;
    }
    return true;
}
typedef struct { int events, letters, stay, moved; bool any, news, order; } Came; // how many are gone, whether anything is there to be changed, whether guests hear of it, and whether the server is to tell them: it says nothing to who has said no
static PWorld carried(const PWorld *now, const PWorld *a, const PWorld *b, Came *c) { // now, with what is different between a and b
    PWorld w = *now;
    *c = (Came){0};
    for (int i = 0; i < COUNT(w.mail); i++) {
        if (a->mail[i].there == b->mail[i].there && a->mail[i].flags == b->mail[i].flags && a->mail[i].in == b->mail[i].in) continue;
        if (!mail_there[i].there) { c->letters++; continue; }
        if (!b->mail[i].there) { c->any = true, w.mail[i].there = false; continue; }
        if (!a->mail[i].there) {
            c->any = true;
            w.mail[i].there = true, w.mail[i].in = mail_there[i].in, w.mail[i].flags = mail_there[i].flags; continue; } // it was hidden here, and nobody had been told
        const u8 put = a->mail[i].in & ~b->mail[i].in;
        const bool on = a->mail[i].in && now->mail[i].in && a->mail[i].in != b->mail[i].in && !(now->mail[i].in & (put ? put : a->mail[i].in)); // somebody has moved it on: there it stays (1020)
        const u8 in = on ? now->mail[i].in : (u8)((now->mail[i].in & ~put) | (b->mail[i].in & ~a->mail[i].in));
        if (!in) { c->stay++; continue; } // it would lie in no mailbox
        c->moved += on;
        c->any |= !on || (now->mail[i].flags & (a->mail[i].flags ^ b->mail[i].flags)) != (b->mail[i].flags & (a->mail[i].flags ^ b->mail[i].flags));
        w.mail[i].in = in;
        w.mail[i].flags = (now->mail[i].flags & ~(a->mail[i].flags & ~b->mail[i].flags)) | (b->mail[i].flags & ~a->mail[i].flags);
    }
    for (int i = 0; i < COUNT(w.event); i++) {
        const PEvent *x = &a->event[i], *y = &b->event[i], was = w.event[i];
        PEvent *e = &w.event[i];
        if (x->there == y->there && (!x->there || (x->title == y->title && x->place == y->place && x->alarm == y->alarm && x->start == y->start))) continue;
        if (!x->there) *e = *y, e->said = 0; // they have heard that it is off, and are asked anew
        else if (!y->there) { if (!e->there) continue; e->there = false; }
        else if (!e->there) { c->events++; continue; }
        else {
            if (x->title != y->title) e->title = y->title;
            if (x->place != y->place) e->place = y->place;
            if (x->alarm != y->alarm) e->alarm = y->alarm;
            if (x->start != y->start) e->start = y->start;
            // Whoever had said yes to the old time was asked anew, and now it is the old time again (872). But who has answered since has answered to the other one
            if (x->said != y->said || e->start != was.start) e->said = was.said == x->said ? y->said : e->start != was.start ? 0 : was.said;
            if (e->start != was.start && e->said == 2) e->said = 0; // and a no would be the last that he hears of it: the server writes nothing to him then (1081)
        }
        c->any = true;
        const bool no = was.there && was.said == 2 && (!e->there || e->said == 2); // he has said no, and hears nothing more of it (983)
        const bool other = was.there != e->there || was.title != e->title || was.place != e->place || was.start != e->start;
        c->news |= other && !no, c->order |= other;
    }
    return w;
}
static u32 pip_at;
static int pip(int n) { pip_at = pip_at * 1103515245u + 12345u; return (int)((pip_at >> 12) % (u32)n); }
static bool one_of_two(u32 seed) {
    enum { MOST = 40 };
    static struct { PWorld before, after; bool held; } past[MOST];
    int done_n = 0, undone_n = 0, made = 0;
    pip_at = seed * 2654435761u;
    both_afresh();
    for (int i = 0; i < 3; i++) meet(event_name(i), "2031-03-04 9:00", NULL, true);
    bool ok = true;
    for (int turn = 0; ok && turn < 16; turn++) {
        const int what = pip(10);
        const PWorld now = world_here();
        char name[60] = "";
        if (what < 4) { // one action of one to four things, letters and events
            const char *last = act_last();
            if (done_n == MOST) break;
            snprintf(name, sizeof name, "turn %d, an action", turn);
            const bool held = !pip(6);
            u32 touched = 0;
            if (held) {
                const int l = pip(6), id = letter_id(l);
                if (email_live(id)) act_destroy(&id, 1, 0);
            } else {
                act_group_begin();
                for (int k = 1 + pip(4); k-- > 0;) {
                    const int l = pip(6), id = letter_id(l), x = pip(4), how = pip(6);
                    const int ev = event_find_uid(event_name(x));
                    if (pip(2)) {
                        if (!email_live(id) || touched >> l & 1) continue;
                        touched |= 1u << l;
                        if (how < 3) act_flag(&id, 1, how ? F_SEEN : F_STAR, pip(2)); else act_move(&id, 1, boxes_of[pip(2) ? 1 : 3]);
                    } else if (!ev) { if (how < 3 && !(touched >> (6 + x) & 1)) { CalEvent *e = meeting(event_name(x), there("2031-03-05 9:00") + pip(20) * 3600, "Europe/Berlin", NULL, true); event_save(e, 0, 0); event_free(e); } }
                    else if (how == 5) event_delete(ev, 0, 0), touched |= 64u << x;
                    else {
                        CalEvent *e = event_copy(event_get(ev));
                        char t[16];
                        snprintf(t, sizeof t, "%c%d", how ? 'P' : 'T', ++made);
                        if (how == 0) set_str(&e->title, t);
                        if (how == 1) set_str(&e->place, t);
                        if (how == 2 || how == 3) e->alarms.n = 0, vec_push(&e->alarms, 5 + turn);
                        if (how == 4) { const int by = 3600 * (1 + pip(30)); e->start += by; e->end += by; }
                        event_save(e, 0, 0); event_free(e);
                    }
                }
                act_group_end("Several");
            }
            if (act_last() != last) past[done_n].before = now, past[done_n].after = world_here(), past[done_n++].held = held, undone_n = 0;
        } else if (what < 7) { // Undo or Redo
            const bool back = what < 6;
            if (back ? !done_n : !undone_n) continue;
            snprintf(name, sizeof name, "turn %d, %s", turn, back ? "Undo" : "Redo");
            const typeof(past[0]) *s = &past[back ? done_n - 1 : done_n];
            Came c;
            const PWorld want = back ? carried(&now, &s->after, &s->before, &c) : carried(&now, &s->before, &s->after, &c);
            const NotBack lost = act_lost(back);
            const Hears who = act_hears(back, NULL);
            checks++;
            if (lost.events != c.events || lost.gone != c.letters || lost.stay != c.stay || lost.moved != c.moved || lost.all != (!c.any && c.events + c.letters + c.stay + c.moved) || !!who != c.news) { ok = false; printf("story %u, %s: it says %d events and %d letters gone, all %d, hears %d; should be %d and %d, any %d, news %d\n", seed, name, lost.events, lost.gone, lost.all, who, c.events, c.letters, c.any, c.news); }
            if (lost.all) { act_forget(back); if (back) { memmove(past + done_n - 1, past + done_n, sizeof *past * (size_t)undone_n); done_n--; } else { undone_n--; memmove(past + done_n, past + done_n + 1, sizeof *past * (size_t)undone_n); } }
            else { CHECK(back ? act_undo(NULL, 0) : act_redo(NULL, 0)); if (back) done_n--, undone_n++; else done_n++, undone_n--; }
            ok &= world_is(&want, name, seed);
            bool letter = false;
            for (int i = 0; i < ops.n; i++) letter |= !ops.v[i]->quiet && str_eq(ops.v[i]->kind, "CalendarEvent");
            if (letter != c.order) { ok = false; printf("story %u, %s: %s\n", seed, name, c.order ? "nobody is told" : "somebody is told unasked"); }
        } else if (what < 9) { // another computer
            const int l = pip(6), x = pip(4), how = pip(8), ev = event_find_uid(event_name(x));
            snprintf(name, sizeof name, "turn %d, elsewhere", turn);
            if (how < 4) {
                if (!mail_there[l].there) continue;
                if (how == 0) mail_there[l].flags ^= F_STAR;
                if (how == 1) mail_there[l].in = (u8)(1 << pip(4));
                if (how == 2) mail_there[l].in |= (u8)(1 << pip(4));
                if (how == 3) mail_there[l].there = false;
                letters_told();
            } else if (ev) {
                char p[120] = "";
                if (how == 4) snprintf(p, sizeof p, "{\"participants/p2/participationStatus\":\"%s\"}", pip(2) ? "accepted" : "declined");
                if (how == 5) snprintf(p, sizeof p, "{\"locations\":{\"1\":{\"name\":\"P%d\"}}}", ++made);
                if (how == 6) snprintf(p, sizeof p, "{\"start\":\"2031-04-%02dT10:00:00\"}", 1 + pip(28));
                elsewhere(served_as(ev), how == 7 ? NULL : p);
            }
        } else { // twelve seconds pass
            bool held = false;
            for (int i = 0; i < done_n; i++) held |= past[i].held;
            snprintf(name, sizeof name, "turn %d, time passes", turn);
            act_commit();
            int k = 0;
            for (int i = 0; held && i < done_n; i++) if (!past[i].held) past[k++] = past[i];
            if (held) memmove(past + k, past + done_n, sizeof *past * (size_t)undone_n), done_n = k;
        }
        ok &= agree(name);
        if (!ok) printf("(story %u)\n", seed);
    }
    act_commit(); ops_clear(); mail_shutdown();
    return ok;
}
static void undo_stories(void) {
    const char *only = getenv("TWO");
    const double t = now_s();
    const int many = getenv("STORIES") ? atoi(getenv("STORIES")) : 3000;
    int wrong = 0;
    if (only) { CHECK(one_of_two((u32)atoi(only))); return; }
    for (int i = 1; i <= many && wrong < 5; i++) if (!one_of_two((u32)i)) wrong++;
    CHECK(!wrong);
    printf("%d stories of two computers: %.1f s\n", many, now_s() - t);
    served_clear();
}
// ── From one account into another ───────────────────────────────
static int ops_of(OpType t) { int n = 0; for (int i = 0; i < ops.n; i++) n += ops.v[i]->type == t; return n; }
static bool lies_only(const Email *e, int account, int box) { return e && e->account == account && e->boxes.n == 1 && e->boxes.v[0] == box; }
static Email *letter_in(int account, const char *jid, const char *thread, int box, u32 flags) {
    Email *e = model_email(account, jid, thread);
    char mid[60];
    snprintf(mid, sizeof mid, "%s@x.example", jid);
    set_str(&e->message_id, mid); set_str(&e->subject, jid);
    if (!e->from.n) addr_push(&e->from, "Nino", "nino@x.example");
    e->flags = flags, e->date = 1700000000, e->size = 1234, e->boxes.n = 0;
    vec_push(&e->boxes, box);
    model_email_ready(e, false);
    return e;
}
static void other_account(void) {
    one_account();
    model_account(2, "work@post.example")->loaded = true;
    model_account(3, "third@post.example")->loaded = true;
    static const struct { const char *jid, *name; Role r; } B[] = {{"Mi", "Inbox", ROLE_INBOX}, {"Mt", "Trash", ROLE_TRASH}, {"Ma", "Archive", ROLE_ARCHIVE}, {"Mw", "Shelf", ROLE_NONE}};
    for (int a = 2; a < 4; a++) for (int i = 0; i < COUNT(B); i++) { Mailbox *b = model_box(a, B[i].jid); set_str(&b->name, B[i].name); b->role = B[i].r; }
    const int in = model_box_id(1, "Mi"), work = model_box_id(1, "Mw"), arch = model_box_id(1, "Ma"), shelf = model_box_id(2, "Mw"), in2 = model_box_id(2, "Mi"), arch2 = model_box_id(2, "Ma"), third = model_box_id(3, "Mw");
    model_changed(CH_BOXES | CH_ACCOUNTS);
    Email *e = letter_in(1, "e1", "t1", in, F_STAR | F_SEEN);
    const int id = e->id, thread = e->thread;
    box_get(in)->total = 5, box_get(shelf)->total = 7;
    ops_clear();
    // Moved: here it is there at once, and one order says all; nothing is deleted yet
    act_move(&id, 1, shelf);
    Op *o = op_last(OP_BRING);
    CHECK(ops.n == 1 && o && o->account == 2 && o->from == 1 && !o->copy && o->n_add == 1 && !o->foreign && o->whose == o->n_add);
    if (o) { SAME(o->from_jid, "e1"); SAME(o->add[0], "Mw"); CHECK(strstr(o->json, "\"mid\":\"e1@x.example\"") && strstr(o->json, "\"size\":1234") && strstr(o->json, "\"boxes\":[\"Mi\"]")); }
    CHECK(lies_only(e, 2, shelf) && *e->jid == '#' && !email_local(e) && e->flags == (F_STAR | F_SEEN) && e->thread != thread && box_get(in)->total == 4 && box_get(shelf)->total == 8);
    SAME(act_last(), "Moved 1 conversation to Shelf (work@post.example)");
    // Taken back before it has gone: it was never away
    act_undo(NULL, 0);
    CHECK(!ops.n && lies_only(e, 1, in) && e->thread == thread && box_get(in)->total == 5 && box_get(shelf)->total == 7);
    SAME(e->jid, "e1");
    // Again, and it arrives: it has its name there, and Undo is a move back
    act_redo(NULL, 0);
    o = op_last(OP_BRING);
    CHECK(o && ops.n == 1 && lies_only(e, 2, shelf));
    int temp = o ? o->temp : 0;
    ops_clear();
    model_email(2, "n1", "tn"); model_email_ready(model_find(2, "n1"), false); // the sync was faster
    model_put_made("Letter", temp, "n1");
    SAME(e->jid, "n1");
    CHECK(model_find(2, "n1") == e && lies_only(e, 2, shelf) && email_get(id) == e);
    act_undo(NULL, 0);
    o = op_last(OP_BRING);
    CHECK(o && ops.n == 1 && o->account == 1 && o->from == 2 && lies_only(e, 1, in) && e->thread == thread);
    if (o) { SAME(o->from_jid, "n1"); SAME(o->add[0], "Mi"); CHECK(strstr(o->json, "\"boxes\":[\"Mw\"]")); }
    temp = o ? o->temp : 0;
    ops_clear();
    model_put_made("Letter", temp, "e2");
    CHECK(lies_only(e, 1, in));
    // What is done to it on its way goes with it when it is called off, and stays with it when it goes further
    act_move(&id, 1, shelf);
    act_flag(&id, 1, F_STAR, false);
    CHECK(op_last(OP_KEYWORDS) && op_last(OP_KEYWORDS)->account == 2 && *op_last(OP_KEYWORDS)->jids[0] == '#');
    act_move(&id, 1, arch);
    CHECK(!op_last(OP_BRING) && lies_only(e, 1, arch) && !(e->flags & F_STAR));
    o = op_last(OP_KEYWORDS);
    CHECK(o && o->account == 1 && str_eq(o->jids[0], "e2") && o->n_remove == 1 && str_eq(o->remove[0], "$flagged") && op_last(OP_BOXES) && str_eq(op_last(OP_BOXES)->remove[0], "Mi"));
    ops_clear();
    act_move(&id, 1, shelf);
    act_move(&id, 1, third); // from where it still lies, and not by way of the second
    o = op_last(OP_BRING);
    CHECK(ops_of(OP_BRING) == 1 && o->account == 3 && o->from == 1 && str_eq(o->from_jid, "e2") && lies_only(e, 3, third));
    // Too late to call it off: it goes on from there, by the name it has until it is there
    goes_already = true;
    act_move(&id, 1, in2);
    o = op_last(OP_BRING);
    CHECK(ops_of(OP_BRING) == 2 && o->account == 2 && o->from == 3 && *o->from_jid == '#' && lies_only(e, 2, in2));
    goes_already = false;
    // Refused: it is where it was, and that is said, once for all of them
    ops_clear();
    int three[3];
    for (int i = 0; i < 3; i++) { char jid[8]; snprintf(jid, sizeof jid, "f%d", i); three[i] = letter_in(1, jid, "tf", i ? in : work, F_SEEN)->id; }
    act_move(three, 3, shelf);
    CHECK(ops_of(OP_BRING) == 3 && email_get(three[0])->thread == email_get(three[2])->thread && email_get(three[0])->account == 2);
    for (int i = 0; i < 3; i++) model_op_failed(ops.v[i], "It is full.");
    CHECK(lies_only(email_get(three[0]), 1, work) && lies_only(email_get(three[2]), 1, in) && str_eq(email_get(three[1])->jid, "f1"));
    spin(.5);
    SAME(account_get(2)->error, "3 letters could not be moved to this account and are still where they were. It is full.");
    ops_clear();
    // In two mailboxes, and looked at in one: it leaves that one, and stays in the other
    Email *two = letter_in(1, "g1", "tg", in, F_SEEN);
    const int both = two->id;
    act_copy(&both, 1, work);
    ops_clear();
    act_move_from(&both, 1, shelf, in);
    CHECK(lies_only(two, 1, work) && ops_of(OP_BRING) == 1 && op_last(OP_BRING)->copy && op_last(OP_BOXES) && !op_last(OP_DESTROY) && str_eq(op_last(OP_BOXES)->remove[0], "Mi"));
    act_undo(NULL, 0);
    CHECK(two->boxes.n == 2 && email_in(two, in) && op_last(OP_DESTROY) && op_last(OP_DESTROY)->account == 2);
    ops_clear();
    // Copied, taken back, and again: another one each time
    act_copy(&id, 1, third);
    o = op_last(OP_BRING);
    char ref[16];
    snprintf(ref, sizeof ref, "#%d", o ? o->temp : 0);
    CHECK(o && o->copy && strstr(o->json, "\"boxes\":[]") && lies_only(e, 2, in2) && lies_only(model_find(3, ref), 3, third));
    act_undo(NULL, 0);
    CHECK(!model_find(3, ref) && op_last(OP_DESTROY) && str_eq(op_last(OP_DESTROY)->jids[0], ref));
    act_redo(NULL, 0);
    CHECK(ops_of(OP_BRING) == 2 && op_last(OP_BRING)->temp != o->temp);
    ops_clear();
    // One that had been there before: that one stands for both
    Email *h = letter_in(1, "h1", "th", in, F_SEEN), *there = letter_in(2, "h9", "th9", shelf, F_SEEN);
    const int hid = h->id;
    act_move(&hid, 1, shelf);
    model_put_made("LetterThere", op_last(OP_BRING)->temp, "h9");
    CHECK(!email_get(hid) && model_find(2, "h9") == there && lies_only(there, 2, shelf));
    // Undo: the one that was there stays, and a copy of it goes to where the moved one came from. Nothing is "no longer there"
    ops_clear();
    NotBack lost = act_lost(true);
    CHECK(!lost.gone && !lost.all && !lost.stay && !lost.moved);
    act_undo(NULL, 0);
    o = op_last(OP_BRING);
    CHECK(ops.n == 1 && o && o->copy && o->account == 1 && o->from == 2 && lies_only(there, 2, shelf) && email_get(hid) && lies_only(email_get(hid), 1, in));
    if (o) { SAME(o->from_jid, "h9"); SAME(o->add[0], "Mi"); model_put_made("Letter", o->temp, "h2"); }
    CHECK(model_find(1, "h2") == email_get(hid));
    // Again, and a star that was given on the way: its Undo is about the one that lies there
    ops_clear();
    act_redo(NULL, 0);
    act_flag(&hid, 1, F_STAR, true);
    o = op_last(OP_BRING);
    if (o) model_put_made("LetterThere", o->temp, "h9");
    act_flag(&(int){there->id}, 1, F_STAR, true);
    ops_clear();
    act_undo(NULL, 0); // of the second star
    CHECK(!(there->flags & F_STAR) && ops.n == 1);
    // A copy that found it there: nothing was made, and nothing is taken back or deleted
    ops_clear();
    act_copy(&(int){letter_in(1, "h3", "th3", in, F_SEEN)->id}, 1, shelf);
    letter_in(2, "h8", "th8", shelf, F_SEEN);
    model_put_made("LetterThere", op_last(OP_BRING)->temp, "h8");
    ops_clear();
    act_undo(NULL, 0);
    CHECK(!ops.n && email_get(model_find(2, "h8")->id) && lies_only(model_find(2, "h8"), 2, shelf));
    ops_clear();
    // An archive of another account is meant when it is chosen; trash and spam each account has for itself; a draft stays
    const int d = letter_in(1, "d1", "td", in, F_DRAFT)->id, k = letter_in(1, "k1", "tk", in, F_JUNK)->id;
    act_move(&d, 1, shelf); act_copy(&d, 1, shelf);
    CHECK(!ops.n && email_get(d)->account == 1 && !act_crosses(d, shelf) && act_crosses(k, shelf));
    act_move(&k, 1, arch2);
    CHECK(op_last(OP_BRING) && strstr(op_last(OP_BRING)->json, "\"off\":[\"$junk\"]") && lies_only(email_get(k), 2, arch2) && !(email_get(k)->flags & F_JUNK));
    ops_clear();
    act_move(&three[0], 1, model_box_id(2, "Mt"));
    CHECK(!op_last(OP_BRING) && lies_only(email_get(three[0]), 1, model_box_id(1, "Mt")));
    // A rule for all accounts takes nobody's letters into another account; into an archive each goes in its own
    ops_clear();
    const int mine = letter_in(1, "ruled", "tr1", in, F_SEEN)->id, theirs = letter_in(2, "ruled", "tr2", in2, F_SEEN)->id;
    RuleIf f = {RF_SUBJECT, RO_CONTAINS, "ruled", NULL};
    RuleThen t[3] = {{RA_COPY, shelf, 0, NULL}, {RA_MOVE, shelf, 0, NULL}, {RA_MOVE, arch2, 0, NULL}};
    Rule r = {.name = "Everywhere", .on = true};
    r.ifs.v = &f, r.ifs.n = 1, r.thens.v = t, r.thens.n = 2;
    CHECK(rule_run(rule_save(&r)) == 2 && !op_last(OP_BRING) && lies_only(email_get(mine), 1, in) && lies_only(email_get(theirs), 2, shelf));
    act_undo(NULL, 0);
    r.thens.v = t + 2, r.thens.n = 1;
    CHECK(rule_run(rule_save(&r)) == 2 && !op_last(OP_BRING) && lies_only(email_get(mine), 1, arch) && lies_only(email_get(theirs), 2, arch2));
    // What somebody shares may take no letters: then none is on its way
    account_get(2)->parent = 1;
    box_get(shelf)->may_add = false;
    ops_clear();
    act_left_alone();
    act_move(&three[1], 1, shelf);
    MayNot no = act_left_alone();
    CHECK(!ops.n && email_get(three[1])->account == 1 && no.n == 1 && no.why == MAY_NOT_ENTER && no.box == shelf);
    act_copy(&three[1], 1, shelf);
    CHECK(!ops.n && act_left_alone().why == MAY_NOT_ENTER);
    over();
}
static CalEvent kiln(const char *uid, int me) {
    const i64 begin = time_parse_iso("2031-03-03T10:00:00Z");
    CalEvent e = {.title = "Kiln", .uid = (char *)uid, .start = begin, .end = begin + 3600, .zone = "UTC", .rrule = "FREQ=DAILY;COUNT=9", .my_status = me};
    vec_push(&e.guests, ((Guest){.name = "Ana", .email = "ana@else.example", .organizer = true, .status = 1}));
    vec_push(&e.guests, ((Guest){.name = "Me", .email = "me@post.example", .status = me}));
    return e;
}
// One day is answered from its letter, and its series lies in a calendar that one may only read
static void letter_day_readonly(void) {
    mail_init(false);
    model_account(1, "me@post.example");
    Calendar *c = model_calendar(1, "home");
    c->is_default = true;
    model_changed(CH_CALENDAR);
    CalEvent e = kiln("ro", 1);
    const int in = event_save(&e, 0, 0);
    const i64 day = e.start + 86400;
    c->readonly = true;
    CalEvent *a = cal_asked(cal_letter("BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//x//y//EN\r\nMETHOD:REQUEST\r\nBEGIN:VEVENT\r\nUID:ro\r\nDTSTAMP:20260101T000000Z\r\nSUMMARY:Kiln\r\nRECURRENCE-ID:20310304T100000Z\r\nDTSTART:20310304T100000Z\r\nDTEND:20310304T110000Z\r\nORGANIZER:mailto:ana@else.example\r\nATTENDEE;PARTSTAT=NEEDS-ACTION:mailto:me@post.example\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n"));
    ops_clear();
    CHECK(event_answer_to(a, 2, NULL) && posts_day("Declined: Kiln", "20310304T100000") == 1);
    CHECK(!op_last(OP_PUT)); // nothing can be written there
    CHECK(event_day_said(event_get(in), day) == 2);
    event_free(a);
    vec_free(&e.guests);
    kept_none();
}
// no: on its way; yes: behind it; then the no is refused by the server, and taken out of the outbox
static void back_of_an_older(void) {
    mail_init(false);
    model_account(1, "me@post.example");
    Calendar *c = model_calendar(1, "home");
    c->is_default = true;
    model_changed(CH_CALENDAR);
    CalEvent e = kiln("old", 1);
    const int in = event_save(&e, 0, 0);
    const i64 day = e.start + 86400;
    c->readonly = true;
    CHECK(event_answer_day(in, day, 2, NULL));
    const CalEvent of = {.recurrence = day, .uid = (char *)"old", .calendar = c->id, .guests = event_get(in)->guests};
    const int no = event_reply(&of).id, temp = op_last(OP_SEND)->temp;
    const TakenBack was = taken_back;
    taken_back = TAKEN_TOO_LATE;
    CHECK(event_answer_day(in, day, 1, NULL) && event_answered()->after);
    const int yes = event_reply(&of).id;
    taken_back = was;
    model_sent(temp, SENT_NO, "no");
    CHECK(yes != no && event_day_said(event_get(in), day) == 1);
    event_answer_back(no);
    CHECK(event_day_said(event_get(in), day) == 1 || (printf("    the yes goes out, and it is noted: %d\n", event_day_said(event_get(in), day)), false));
    vec_free(&e.guests);
    kept_none();
}
static void letter_then_all(void) { // a letter brings a series and one of its days, which has an answer of its own: whatever becomes of that by an answer to the series in the letter, the organiser hears it
    for (int way = 0; way < 2; way++) { // maybe; yes once more
        mail_init(false);
        model_account(1, "me@post.example");
        model_calendar(1, "home")->is_default = true;
        model_changed(CH_CALENDAR);
        #define ME "ORGANIZER:mailto:ana@else.example\r\nATTENDEE;PARTSTAT=NEEDS-ACTION:mailto:me@post.example\r\nEND:VEVENT\r\n"
        CalEvent *e = cal_asked(cal_letter("BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//x//y//EN\r\nMETHOD:REQUEST\r\nBEGIN:VEVENT\r\nUID:both\r\nDTSTAMP:20260101T000000Z\r\nSUMMARY:Kiln\r\nDTSTART:20310303T100000Z\r\nDTEND:20310303T110000Z\r\nRRULE:FREQ=DAILY;COUNT=9\r\n" ME
            "BEGIN:VEVENT\r\nUID:both\r\nDTSTAMP:20260101T000000Z\r\nSUMMARY:Kiln\r\nRECURRENCE-ID:20310305T100000Z\r\nDTSTART:20310305T150000Z\r\nDTEND:20310305T160000Z\r\n" ME "END:VCALENDAR\r\n"));
        #undef ME
        CHECK(event_answer_to(e, 1, NULL));
        const int own = event_find(1, "both", time_parse_iso("2031-03-05T10:00:00Z"));
        CHECK(event_get(own)->recurrence && event_get(own)->my_status == 1 && event_answer(own, 2, NULL) && posts_day("Declined: Kiln", "20310305T100000") == 1);
        ops_clear();
        event_answer_to(e, way ? 1 : 3, NULL);
        const int is = event_get(own)->my_status, letters = posts_day(way ? "Accepted: Kiln" : "Tentative: Kiln", "20310305T100000");
        CHECK((is == (way ? 1 : 3) && letters == 1 && event_answered()->n_told == 2 - way) || (printf("    the day says %d here, and %d letters say it\n", is, letters), false));
        event_free(e);
        kept_none();
    }
}
static int answers_out(void) { int n = 0; for (int i = 0; i < ops.n; i++) n += ops.v[i]->type == OP_SEND; return n; }
// A meeting in a calendar that somebody only lets us see. Alone it is noted here what we have said, for the server takes nothing there; and where one of our own calendars has it too, an answer there is
// one to that: one letter, and never none because the other copy says it already
static void answer_in_theirs(void) {
    const i64 begin = time_parse_iso("2031-03-03T10:00:00Z"), day = begin + 86400;
    enum { ALONE, SERIES, DAY_ONLY, OTHER_ADDRESS, WAYS };
    for (int way = 0; way < WAYS; way++) for (int once = 0; once < 2; once++) {
        mail_init(false);
        model_account(1, "me@post.example");
        vec_push(&account_of(1)->identities, ((Identity){.id = xstrdup("i1"), .name = xstrdup("Me"), .email = xstrdup("me@post.example")}));
        vec_push(&account_of(1)->identities, ((Identity){.id = xstrdup("i2"), .name = xstrdup("Press"), .email = xstrdup("press@post.example")}));
        model_account(2, "beka@post.example")->parent = 1;
        Calendar *home = model_calendar(1, "home"), *hers = model_calendar(2, "team");
        home->is_default = true;
        model_changed(CH_CALENDAR);
        CalEvent e = kiln("theirs", 1);
        if (once) e.rrule = NULL;
        e.busy = true;
        e.calendar = hers->id;
        const int there = event_save(&e, 0, 0);
        set_str(&event_get(there)->uid, "theirs");
        int mine = 0;
        if (way != ALONE && !(way == DAY_ONLY && once)) {
            CalEvent ours_ = kiln("theirs", 0);
            ours_.calendar = home->id;
            if (once) ours_.rrule = NULL;
            if (way == DAY_ONLY) ours_.rrule = NULL, ours_.recurrence = day, ours_.start = day, ours_.end = day + 3600;
            if (way == OTHER_ADDRESS) ours_.guests.v[1].email = "press@post.example";
            mine = event_save(&ours_, 0, 0);
            set_str(&event_get(mine)->uid, "theirs");
            vec_free(&ours_.guests);
        }
        hers->readonly = true;
        const bool by_mine = way == SERIES || way == DAY_ONLY;
        const Occurrence *occ;
        ops_clear();
        if (!once) {
            CHECK(event_answer_day(there, day, 2, NULL) && answers_out() == 1 && posts_day("Declined: Kiln", "20310304T100000") == 1);
            CHECK((op_last(OP_ANSWER) != NULL) == (by_mine && mine)); // only for what we may write to
            CHECK(event_day_said(event_get(there), day) == 2 && event_day_said(event_get(there), day + 86400) == (way == SERIES ? 0 : -1));
            ops_clear();
            CHECK(event_answer_day(there, day, 2, NULL) && !answers_out() && event_answered()->n_said == 1);
            const int n = cal_range_all(day, day + 3600, &occ);
            for (int i = 0; i < n; i++) CHECK(event_says(event_get(occ[i].event), occ[i].says) == (way == OTHER_ADDRESS && occ[i].event == mine ? 0 : 2));
            CHECK(n == 1 + (mine != 0) && event_conflicts(day, day + 3600, 0) == 0);
        }
        ops_clear();
        // All of it. Hers says yes already; where ours does not, the letter goes all the same
        CHECK(event_answer_all(there, 1, NULL) && answers_out() == (once ? way == SERIES : way == SERIES ? 2 : 1));
        if (way == SERIES) CHECK(event_get(mine)->my_status == 1);
        ops_clear();
        CHECK(event_answer_all(there, 1, NULL) && !answers_out());
        CHECK(event_answer_all(there, 2, NULL) && answers_out() == (once ? 1 : 2) && event_day_said(event_get(there), once ? 0 : begin) == 2);
        CHECK(way == SERIES || !op_last(OP_ANSWER) || (way == DAY_ONLY && !once)); // the server would refuse it
        if (way == ALONE) { // it is asked anew for another time: then the no holds no more
            event_get(there)->start += 7200, event_get(there)->end += 7200;
            CHECK(event_day_said(event_get(there), 0) == -1);
        }
        vec_free(&e.guests);
        kept_none();
    }
    // What is over goes out of the list, and with its last day the list
    CHECK(said_over("5 1 0 100\n6 2 0 200\n", 200) && !said_over("5 1 0 100\n6 2 0 200\n", 199) && said_over("", 1));
    mail_init(false);
    model_account(1, "me@post.example");
    Calendar *c = model_calendar(1, "home");
    c->is_default = true;
    model_changed(CH_CALENDAR);
    CalEvent e = kiln("past", 1);
    e.start = clock_now() / 86400 * 86400 - 2 * 86400, e.end = e.start + 60;
    const int in = event_save(&e, 0, 0);
    c->readonly = true;
    CHECK(event_answer_day(in, e.start + 86400, 2, NULL) && event_day_said(event_get(in), e.start + 86400) == 2);
    CHECK(event_answer_day(in, e.start + 5 * 86400, 2, NULL) && event_day_said(event_get(in), e.start + 86400) == -1 && event_day_said(event_get(in), e.start + 5 * 86400) == 2);
    vec_free(&e.guests);
    kept_none();
}
// A calendar that we only see. A day of a series was answered there, or all of it, and then the organiser gives that day an entry of its own: nobody is asked again, nor is he told again. At another time, or
// where the entry says another answer, it is another question
static void day_made_apart(void) {
    const i64 begin = time_parse_iso("2031-03-03T10:00:00Z"), day = begin + 86400;
    enum { ROOM, INHERITS, LATE_, LONGER, SAYS_OTHER, WAYS };
    for (int way = 0; way < WAYS; way++) for (int all = 0; all < 2; all++) {
        mail_init(false);
        model_account(1, "me@post.example");
        Calendar *c = model_calendar(1, "team");
        c->is_default = true;
        model_changed(CH_CALENDAR);
        const int before = way == INHERITS ? 1 : 0, given = 2;
        CalEvent e = kiln("apart", before);
        e.calendar = c->id;
        const int in = event_save(&e, 0, 0);
        set_str(&event_get(in)->uid, "apart");
        c->readonly = true;
        ops_clear();
        CHECK((all ? event_answer_all(in, given, NULL) : event_answer_day(in, day, given, NULL)) && answers_out() == 1 && event_day_said(event_get(in), day) == given);
        CalEvent d = kiln("apart", way == SAYS_OTHER ? 3 : before);
        d.calendar = c->id, d.rrule = NULL, d.place = "Another room", d.recurrence = day;
        d.start = day + (way == LATE_ ? 3600 : 0), d.end = d.start + e.end - e.start + (way == LONGER ? 3600 : 0);
        c->readonly = false;
        const int own = event_save(&d, 0, 0);
        c->readonly = true;
        set_str(&event_get(own)->uid, "apart");
        ops_clear();
        const bool same = way == ROOM || way == INHERITS;
        CHECK(event_get(own)->recurrence == day && ((event_day_said(event_get(own), day) == (same ? given : -1)) ||
              (printf("    made apart, %d, %s: %d\n", way, all ? "all" : "the day", event_day_said(event_get(own), day)), false)));
        CHECK(event_answer(own, given, NULL) && answers_out() == !same); // whoever presses it once more
        vec_free(&e.guests), vec_free(&d.guests);
        kept_none();
    }
}
// Two addresses of ours are invited. Hers asks only the one; in our own calendar both stand, and the other one has answered already
static void answer_as_shown(void) {
    for (int way = 0; way < 3; way++) { // all of it, one day alone, all with its days
        mail_init(false);
        model_account(1, "me@post.example");
        vec_push(&account_of(1)->identities, ((Identity){.id = xstrdup("i1"), .name = xstrdup("Me"), .email = xstrdup("me@post.example")}));
        vec_push(&account_of(1)->identities, ((Identity){.id = xstrdup("i2"), .name = xstrdup("Work"), .email = xstrdup("work@post.example")}));
        model_account(3, "ana2@post.example"); account_of(3)->parent = 1;
        Calendar *own = model_calendar(1, "home"), *hers = model_calendar(3, "hers");
        own->is_default = true;
        model_changed(CH_CALENDAR);
        CalEvent e = kiln("shown", 2);
        vec_push(&e.guests, ((Guest){.name = "Work", .email = "work@post.example"}));
        e.calendar = own->id;
        const int ours = event_save(&e, 0, 0);
        const i64 day = e.start + 86400;
        CalEvent *t = model_event(3, "x1");
        const int id = t->id;
        t->uid = xstrdup("shown"), t->title = xstrdup("Kiln"), t->start = e.start, t->end = e.end, t->zone = xstrdup("UTC"), t->rrule = xstrdup(e.rrule), t->calendar = hers->id;
        vec_push(&t->guests, ((Guest){xstrdup("Ana"), xstrdup("ana@else.example"), 1, true}));
        vec_push(&t->guests, ((Guest){.name = xstrdup("Work"), .email = xstrdup("work@post.example")}));
        hers->readonly = true;
        ops_clear();
        CHECK(way == 1 ? event_answer_day(id, day, 2, NULL) : way ? event_answer_all(id, 2, NULL) : event_answer(id, 2, NULL)); // the private one has said that already
        const Op *o = op_last(OP_SEND);
        CHECK(o && strstr(o->json, "From: Work <work@post.example>") && strstr(o->json, "ATTENDEE;CN=Work"));
        const CalEvent *is = event_get(way == 1 ? event_find(1, "shown", day) : ours);
        CHECK(is && is->guests.n == 3 && is->guests.v[2].status == 2 && is->guests.v[1].status == 2 && event_day_said(event_get(id), day) == 2);
        CHECK(way == 1 ? event_answer_day(id, day, 1, NULL) : way ? event_answer_all(id, 1, NULL) : event_answer(id, 1, NULL));
        is = event_get(way == 1 ? event_find(1, "shown", day) : ours);
        CHECK(is->guests.v[2].status == 1 && is->guests.v[1].status == 2);
        vec_free(&e.guests);
        kept_none();
    }
}
// No to one day; then a newer invitation to the series comes with that day in it, where nothing is answered yet, and the series is accepted from that letter
static void newer_then_all(void) {
    #define NEWER(seq, stamp) "BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//x//y//EN\r\nMETHOD:REQUEST\r\nBEGIN:VEVENT\r\nUID:newer\r\nSEQUENCE:" seq "\r\nDTSTAMP:" stamp "\r\nSUMMARY:Kiln\r\nDTSTART:20310303T100000Z\r\nDTEND:20310303T110000Z\r\nRRULE:FREQ=DAILY;COUNT=9\r\n" ME \
        "BEGIN:VEVENT\r\nUID:newer\r\nSEQUENCE:" seq "\r\nDTSTAMP:" stamp "\r\nSUMMARY:Kiln\r\nRECURRENCE-ID:20310305T100000Z\r\nDTSTART:20310305T1" seq "0000Z\r\nDTEND:20310305T180000Z\r\n" ME "END:VCALENDAR\r\n"
    #define ME "ORGANIZER:mailto:ana@else.example\r\nATTENDEE;PARTSTAT=NEEDS-ACTION:mailto:me@post.example\r\nEND:VEVENT\r\n"
    const i64 day = time_parse_iso("2031-03-05T10:00:00Z");
    for (int readonly = 0; readonly < 2; readonly++) for (int no = 0; no < 2; no++) {
        mail_init(false);
        model_account(1, "me@post.example");
        Calendar *c = model_calendar(1, "home");
        c->is_default = true;
        model_changed(CH_CALENDAR);
        CalEvent *a = cal_asked(cal_letter(NEWER("4", "20260101T000000Z")));
        CHECK(event_answer_to(a, 1, NULL));
        c->readonly = readonly;
        const int own = event_find(1, "newer", day);
        if (no) CHECK(event_answer(own, 2, NULL) && posts_day("Declined: Kiln", "20310305T100000") == 1);
        ops_clear();
        CalEvent *b = cal_asked(cal_letter(NEWER("5", "20260102T000000Z")));
        CHECK(event_answer_to(b, 1, NULL));
        const int letters = posts_day("Accepted: Kiln", "20310305T100000");
        CHECK(letters == no || (printf("    readonly %d, a no before %d: %d letters about that day\n", readonly, no, letters), false));
        if (!readonly) CHECK(event_get(event_find(1, "newer", day))->my_status == 1);
        event_free(a), event_free(b);
        kept_none();
    }
    #undef ME
    #undef NEWER
}
// An answer for one day in a calendar that we only read is one to what it was: a longer meeting is another question, a new title is none
static void said_of_what_it_was(void) {
    mail_init(false);
    model_account(1, "me@post.example");
    Calendar *c = model_calendar(1, "home");
    c->is_default = true;
    model_changed(CH_CALENDAR);
    CalEvent e = kiln("long", 1);
    const int in = event_save(&e, 0, 0);
    const i64 day = e.start + 86400;
    c->readonly = true;
    CHECK(event_answer_day(in, day, 2, NULL) && event_day_said(event_get(in), day) == 2);
    set_str(&event_get(in)->title, "Kiln, big"), model_calendar(1, "home");
    CHECK(event_day_said(event_get(in), day) == 2);
    event_get(in)->end += 1800, model_calendar(1, "home");
    CHECK(event_day_said(event_get(in), day) == -1);
    ops_clear();
    CHECK(event_answer_day(in, day, 1, NULL) && posts_day("Accepted: Kiln, big", "20310304T100000") == 1 && event_day_said(event_get(in), day) == 1); // the others have a yes, but of this one the organiser has the no
    ops_clear();
    CHECK(event_answer_day(in, day, 1, NULL) && !op_last(OP_SEND));
    CHECK(event_answer_day(in, day, 2, NULL));
    event_get(in)->end += 1800, model_calendar(1, "home");
    ops_clear();
    CHECK(event_answer_all(in, 1, NULL) && posts_day("Accepted: Kiln, big", "20310304T100000") == 1 && event_day_said(event_get(in), day) == 1);
    // A Fosta before this one noted the day without what it was: that holds as well
    CHECK(event_answer_day(in, day, 2, NULL));
    int old = 0;
    for (int i = 0; i < kept_keys.n; i++) {
        long long at, until;
        int said, n = 0;
        u32 mark;
        Buf b = {0};
        for (const char *s = str_starts(kept_keys.v[i], "op-said/") ? kept_json.v[i] : ""; sscanf(s, "%lld %d %u %lld\n%n", &at, &said, &mark, &until, &n) == 4; s += n) old += at == day, buf_fmt(&b, "%lld %d %u %lld\n", at, said, at == day ? 0 : mark, until);
        if (b.n) set_str(&kept_json.v[i], b.p);
        buf_free(&b);
    }
    model_calendar(1, "home");
    ops_clear();
    CHECK(old == 1 && event_day_said(event_get(in), day) == 2 && event_answer_day(in, day, 2, NULL) && !op_last(OP_SEND));
    vec_free(&e.guests);
    kept_none();
}
// No to one day that has another time, in a calendar that we only read. The organiser puts it back among the others: yes to all of them is a yes to that one too, and she has to hear of it
static void day_put_back(void) {
    for (int no = 0; no < 2; no++) {
        mail_init(false);
        model_account(1, "me@post.example");
        Calendar *c = model_calendar(1, "home");
        c->is_default = true;
        model_changed(CH_CALENDAR);
        CalEvent e = kiln("put-back", 1);
        const int in = event_save(&e, 0, 0);
        const i64 day = e.start + 86400;
        CalEvent *other = model_event(1, "apart");
        set_str(&other->uid, "put-back"), set_str(&other->title, "Kiln"), set_str(&other->zone, "UTC");
        other->calendar = c->id, other->recurrence = day, other->start = day + 7200, other->end = day + 10800, other->my_status = 1;
        for (int i = 0; i < 2; i++) vec_push(&other->guests, ((Guest){.name = xstrdup(e.guests.v[i].name), .email = xstrdup(e.guests.v[i].email), .organizer = !i, .status = 1}));
        const int apart = other->id;
        model_changed(CH_CALENDAR);
        c->readonly = true;
        if (no) CHECK(event_answer(apart, 2, NULL) && posts_day("Declined: Kiln", "20310304T100000") == 1);
        model_event_gone(1, "apart");
        ops_clear();
        CHECK(!event_get(apart) && event_answer_all(in, 1, NULL));
        const int letters = posts_day("Accepted: Kiln", "20310304T100000");
        CHECK(letters == no || (printf("    a no before %d: %d letters about that day\n", no, letters), false));
        vec_free(&e.guests);
        kept_none();
    }
}
// No to one day like the others, in a calendar that we only read. They become longer, and a newer invitation has that day by itself: yes to all of it is a yes to that day too, and he hears of it
static void longer_then_all(void) {
    #define ME "ORGANIZER:mailto:ana@else.example\r\nATTENDEE;PARTSTAT=NEEDS-ACTION:mailto:me@post.example\r\nEND:VEVENT\r\n"
    #define HEAD(seq, end) "BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//x//y//EN\r\nMETHOD:REQUEST\r\nBEGIN:VEVENT\r\nUID:longer\r\nSEQUENCE:" seq "\r\nDTSTAMP:2026010" seq "T000000Z\r\nSUMMARY:Kiln\r\nDTSTART:20310303T100000Z\r\nDTEND:20310303T" end "00Z\r\nRRULE:FREQ=DAILY;COUNT=9\r\n" ME
    const i64 day = time_parse_iso("2031-03-05T10:00:00Z");
    for (int longer = 0; longer < 2; longer++) for (int no = 0; no < 2; no++) {
        mail_init(false);
        model_account(1, "me@post.example");
        Calendar *c = model_calendar(1, "home");
        c->is_default = true;
        model_changed(CH_CALENDAR);
        CalEvent *a = cal_asked(cal_letter(HEAD("4", "1100") "END:VCALENDAR\r\n"));
        CHECK(event_answer_to(a, 1, NULL));
        c->readonly = true;
        const int in = event_find(1, "longer", 0);
        if (no) CHECK(event_answer_day(in, day, 2, NULL) && posts_day("Declined: Kiln", "20310305T100000") == 1);
        if (longer) event_get(in)->end += 1800, model_calendar(1, "home");
        ops_clear();
        CalEvent *b = cal_asked(cal_letter(HEAD("5", "1130") "BEGIN:VEVENT\r\nUID:longer\r\nSEQUENCE:5\r\nDTSTAMP:20260105T000000Z\r\nSUMMARY:Kiln\r\nRECURRENCE-ID:20310305T100000Z\r\nDTSTART:20310305T150000Z\r\nDTEND:20310305T180000Z\r\n" ME "END:VCALENDAR\r\n"));
        CHECK(event_answer_to(b, 1, NULL));
        const int letters = posts_day("Accepted: Kiln", "20310305T100000");
        CHECK(letters == no || (printf("    longer %d, a no before %d: %d letters about that day\n", longer, no, letters), false));
        event_free(a), event_free(b);
        kept_none();
    }
    #undef ME
    #undef HEAD
}
int main(int argc, char **argv) {
    setenv("TZ", "Asia/Tbilisi", 1);
    setvbuf(stdout, NULL, _IOLBF, 0);
    loop_init();
    if (argc > 1 && str_eq(argv[1], "hung")) { mail_init(true); hung(); printf("%d checks, %d bad\n", checks, bad); return bad != 0; }
    if (argc > 1 && str_eq(argv[1], "cards")) { mail_init(true); goes_on_after_a_start(); whole_cards(); strange_cards(); changed_since(); printf("%d checks, %d bad\n", checks, bad); return bad != 0; }
    if (argc > 1 && str_eq(argv[1], "answers")) { answer_instead(); answer_older_pair(); answer_after_doubt(); answer_one_day(); answer_apart(); answer_all_days(); answer_far_days(); day_made_apart(); letter_then_all(); letter_day_readonly(); back_of_an_older(); answer_in_theirs(); answer_as_shown(); newer_then_all(); said_of_what_it_was(); longer_then_all(); day_put_back(); answer_by_whom(); answer_unnamed(); answer_from_shown(); answer_active(); printf("%d checks, %d bad\n", checks, bad); return bad != 0; }
    if (argc > 1 && str_eq(argv[1], "other")) { other_account(); printf("%d checks, %d bad\n", checks, bad); return bad != 0; }
    if (argc > 1 && str_eq(argv[1], "index")) { index_beside(); no_number(); printf("%d checks, %d bad\n", checks, bad); return bad != 0; }
    if (argc > 1 && str_eq(argv[1], "mbox")) { brought_back(); mbox_marks(); mbox_there(); mbox_waits(); mbox_strange(); mbox_round(); printf("%d checks, %d bad\n", checks, bad); return bad != 0; }
    if (argc > 1 && str_eq(argv[1], "calendars")) { nobody_is_told(); out_of_files(); out_of_letters(); said_in_letters(); cal_dues(); whole_calendars(); printf("%d checks, %d bad\n", checks, bad); return bad != 0; }
    for (int i = 0; i < 2; i++) { mail_init(true); mail_shutdown(); } // more than once
    // ONLY=1: these alone. STORIES=n: so many; STORY=n: that one, with every order it makes
    if (getenv("ONLY") && str_eq(getenv("ONLY"), "2")) { undo_among_others(); printf("%d checks, %d bad\n", checks, bad); return bad != 0; }
    if (getenv("ONLY")) { undo_stories(); undo_among_others(); beside_the_shown(); series_changed(); days_asked_for(); who_hears(); since_then(); box_to_come(); box_just_made(); rules_follow(); let_be_and_back(); stories(); whole_calendars(); printf("%d checks, %d bad\n", checks, bad); return bad != 0; }
    mail_init(true); goes_on_after_a_start(); whole_cards(); strange_cards(); changed_since(); mail_shutdown();
    unanswered();
    other_account();
    double t = cpu();
    mail_init(true);
    printf("demo: %.1f ms\n", ms(t));
    actions();
    words_of_others();
    searching();
    split();
    addresses();
    calendar();
    files();
    pictures();
    two_alphabets();
    forms();
    held_over();
    any_hour();
    lent_mail();
    stand_for_all();
    act_unsubscribe(find("The winter kiln is open"), on_left, NULL);
    CHECK(COMES(left) && *left_text);
    act_unsubscribe(find("Bookshelf"), on_left, NULL);
    CHECK(!left);
    beside();
    mail_init(true);
    writing();
    time_passes();
    whole.n = 0;
    mail_on_change(NULL, NULL);
    mail_shutdown();
    spin(0.05);
    late_for_another();
    said_in_turn();
    script_talk();
    first_rules(); two_computers();
    box_comes_back();
    server_finds();
    as_shown(); no_trash(); said_for_good(); nothing_older(); read_over_a_restart(); called_elsewhere(); box_to_come(); saved_says_so(); nothing_stays(); moved_since(); held_then_moved(); heard_meanwhile(); box_gone_meanwhile(); no_way_back(); box_just_made(); rules_follow(); named_apart(); only_that();
    engine_talk();
    words_first();
    waiting_letters();
    account_leaves(); nobody_is_told(); undo_among_others(); beside_the_shown(); undo_stories(); out_of_files(); out_of_letters(); said_in_letters(); cal_dues(); series_changed(); days_asked_for(); who_hears(); since_then(); stories(); whole_calendars();
    own_order(); copies_late();
    sealed_letters(); one_line_each(); answers_as_oneself(); whom_it_goes_to(); preferred_address(); bodies(); only_here();
    numbers(); saved_version(); out_while_read(); note_lags(); index_beside(); order_gone(); still_held(); again_without_outbox(); doubt_without_order(); answer_again(); answer_back(); answer_instead(); answer_older_pair(); answer_after_doubt(); answer_one_day(); answer_apart(); answer_all_days(); answer_far_days(); day_made_apart(); letter_then_all(); letter_day_readonly(); back_of_an_older(); answer_in_theirs(); answer_as_shown(); newer_then_all(); said_of_what_it_was(); longer_then_all(); day_put_back(); answer_by_whom(); answer_unnamed(); answer_from_shown(); answer_active(); import_cut_off(); undone_and_dead(); undone_and_saved_since(); open_left_over(); undone_and_its_file(); note_of_before(); whose_copy(); undone_by_order(); no_second_try(); not_to_all(); no_sent_there(); joined_again(); in_the_calendar(); not_read_yet(); order_lost(); opens_unsent(); by_itself_and_killed(); let_be_and_back(); one_letter(); refused_after_doubt(); taken_back_twice(); at_once(); files_with_it(); brought_back(); mbox_marks(); mbox_there(); mbox_waits(); mbox_strange(); mbox_round(); no_archive(); photos_asked(); no_number(); two_lunches(); let_be_and_moved(); draft_told_again(); draft_goes();
    large();
    address_book();
    vec_free(&whole); vec_free(&up); vec_free(&ops); vec_free(&kept_keys); vec_free(&kept_json);
    printf("%d checks, %d bad\n", checks, bad);
    return bad != 0;
}
