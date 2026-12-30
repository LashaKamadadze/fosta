// uses: base/base.c base/json.c base/loop.c mail/model.c mail/lists.c mail/search.c mail/act.c mail/draft.c mail/draft_json.c mail/parts.c mail/plain.c mail/rules.c mail/calmodel.c mail/people.c mail/demo.c mail/demoart.c mail/demoletters.c mail/demopages.c mail/jmap_map.c pim/ics.c pim/ics_line.c pim/ics_rule.c pim/zone.c pim/sieve.c pim/vcard.c pim/mime.c pim/mime_code.c pim/mime_head.c pim/mime_write.c pim/charset.c crypto/base64.c crypto/hash.c html/*.c font/*.c draw/*.c sys/box.c sys/box_lock.c net/url.c pim/box_text.c sys/box_image.c
// The model without an engine: lists, search, actions with undo and redo, drafts,
// people, calendar. An engine made of stubs notes what it was told.
#include "draw/image.h"
#include "html/serve.h"
#include "mail/jmap.h"
#include "mail/jmap_map.h"
#include "mail/draft_json.h"
#include "mail/model.h"
#include "pim/pim.h"
#include "steady.h"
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
void engine_sync(void) {}
static bool idle; // see the letters in several parts
int engine_account_pending(int a) { int n = 0; for (int i = 0; i < ops.n; i++) n += ops.v[i]->account == a && ops.v[i]->type != OP_SEND && ops.v[i]->type != OP_DRAFT; return n; }
int engine_pending(void) { return ops.n ? ops.n : !idle; } // enough for the model to believe that something is on its way
static bool shut;
bool engine_locked(void) { return shut; }
bool engine_key_lost(void) { return false; }
bool engine_key_full(void) { return false; }
void engine_start_afresh(void) {}
bool engine_online(void) { return online; }
void engine_probe(const char *a, const char *b, const char *c, const char *d, bool t, SetupState *st) { (void)a; (void)b; (void)c; (void)d; (void)t; st->done = true; }
int engine_add_account(const char *e, const char *b, const char *c, const char *d, const char *s, bool t) { (void)b; (void)c; (void)d; (void)s; (void)t; return model_account(m.accounts.n + 1, e)->id; }
void engine_remove_account(int id) { (void)id; }
void engine_save_account(const Account *a) { (void)a; }
void engine_want_body(const Email *e) { (void)e; }
static int blob_from; // the account that was asked last
bool engine_blob_begin(int account, const char *blob, const void **p, size_t *n) { (void)account, (void)blob, (void)p, (void)n; return false; }
void engine_blob(int a, const char *b, const char *c, const char *d, const char *e, BlobFn fn, void *u) { blob_from = a; (void)b; (void)c; (void)d; (void)e; fn("x", 1, NULL, u); }
void engine_source(int a, const char *b, BlobFn fn, void *u) { (void)a; (void)b; fn("Subject: x\r\n\r\nx", 15, NULL, u); }
void engine_upload_stop(int a, void *u) { (void)a; (void)u; }
static bool withdrawing;
static char sealed_mark[40];
void engine_sealed(const char *k) { snprintf(sealed_mark, sizeof sealed_mark, "%s", k); }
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
bool mail_to_disk(void) { to_disk++; return true; } // on a thread
static struct { int temp; const char *name; } goes_by[4]; // the Message-IDs of what waits
bool engine_goes_by(int a, int temp, const char *name) { (void)a; for (int i = 0; i < COUNT(goes_by); i++) if (temp && goes_by[i].temp == temp && name && str_eq(goes_by[i].name, name)) return true; return false; }
static char back_gone_[80];
void engine_back_gone(const char *letter, int rev, int files) { snprintf(back_gone_, sizeof back_gone_, "%s %d %d", letter, rev, files); }
void engine_finished_gone(int account, int temp) { (void)account; finished_gone_++; finished_last = temp; }
bool engine_was_sealed(const char *k) { return str_eq(sealed_mark, k); }
bool engine_withdrawing(int t) { (void)t; return withdrawing; }
static u64 their_photo; // the picture that came as a file of somebody else
bool engine_photo(u64 i, Buf *o) { if (i != their_photo) return false; buf_add(o, "GIF89a, not ours", 16); return true; }
bool engine_on_the_way(int a, int t) { (void)a; (void)t; return false; }
static TakenBack taken_back = TAKEN;
TakenBack engine_take_back(int a, int t) { (void)a; (void)t; return taken_back; }
char *engine_object(int a, const char *k, const char *j) { (void)a; (void)k; (void)j; return NULL; }
char *engine_move_back(int a, const char *k, const char *j, int to) { (void)a; (void)k; (void)j; (void)to; return NULL; }
void engine_upload(int a, const void *p, size_t n, const char *t, void (*fn)(const char *, const char *, float, void *), void *u) { (void)a; (void)p; (void)t; char id[32]; snprintf(id, sizeof id, "blob-%zu", n); fn(id, NULL, 1, u); }
void engine_older(int a, const char *b) { (void)a; (void)b; }
void engine_unsure(int a, const char *j) { (void)a; (void)j; }
void engine_watch(int a) { (void)a; }
void engine_search(int a, const char *q, int t) { (void)a; (void)q; searched = t; }
static ImportFn import_later; // hold: the server takes its time
static void *import_user;
static bool import_hold;
static Vec(void *) up;    // letters that go up, while import_hold
static int up_queue;      // those from here on have not set out yet
void engine_import(int a, const void *p, size_t n, const char *b, ImportFn fn, void *u) { (void)a; (void)p; (void)n; (void)b; if (import_hold) { import_later = fn, import_user = u; vec_push(&up, u); } else fn("Mimported", NULL, u); }
void engine_imports_stop(bool (*unwanted)(void *)) { for (int i = up.n; i-- > up_queue;) if (unwanted(up.v[i])) vec_del(&up, i); }
void engine_remote(const char *b, BlobFn fn, void *u) { (void)b; fn(NULL, 0, "no", u); }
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
    if (str_starts(k, "op-posted/")) { // which letter it is, for whoever finds an old copy of it
        CHECK(sscanf(j, "%*d %d", &rev) == 1 && (o->type == OP_UNSEND ? rev == -1 : o->type == OP_SEND && rev == o->draft->rev && str_eq(k + 10, o->draft->letter)));
        engine_push(o);
        engine_save_blob(k, j);
        return;
    }
    CHECK(str_eq(k, "outbox") && strstr(j, temp) && !strstr(j, "\"error\"") && !strstr(j, "\"doubt\"")); // it says that the letter is on its way, under this number
    as_one++;
    engine_push(o);
    engine_save_blob(k, j);
}
char *engine_load_blob(const char *k) { if (shut) return NULL; for (int i = 0; i < kept_keys.n; i++) if (str_eq(kept_keys.v[i], k)) return xstrdup(kept_json.v[i]); return NULL; }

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
static void d_cal_del(void) { cal_delete(cal_at(1)->id); }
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
    CHECK(!contacts_export("/nowhere/x", err)); SAME(err, MARK "This folder is no longer there. Choose another one.");
    if (geteuid()) { CHECK(!cal_export(cal_at(0)->id, "/fosta.ics", err)); SAME(err, MARK "You are not allowed to write there. Choose another folder."); }
    if (!access("/dev/full", W_OK)) { errno = ENOSPC; file_unwritten(err); SAME(err, MARK "The disk is full. The file was not written."); }
    Suggestion v[20];
    static const char *const ASK[] = {"", "is:", "has:", "before:", "from:me", "in:a"};
    for (int k = 0; k < COUNT(ASK); k++)
        for (int i = 0, n = mail_suggest(ASK[k], (int)strlen(ASK[k]), v, COUNT(v)); i < n; i++) CHECK(v[i].kind == 1 || v[i].kind == 5 || v[i].kind == 2 || str_starts(v[i].detail, MARK));
    foreign = false;
}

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
    OutFile f1 = {.name = xstrdup("one.txt"), .type = xstrdup("text/plain"), .path = xstrdup(path)}, f2 = {.name = xstrdup("two.txt")};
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
    unlink(path);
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
    act_flag((int[]){a, b, c}, 3, F_STAR, true);
    CHECK(!(m.em[a]->flags & F_STAR) && m.em[b]->flags & F_STAR && m.em[c]->flags & F_STAR && strstr(act_last(), "2 ") && act_left_alone().n == 1);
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
    act_forget();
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
    static const char *const BAD[] = {"", "a", "@x.ge", "a@", "a@x", "a b@x.ge", "a@x..ge", "a@-x.ge", ".a@x.ge", "a.@x.ge", "a@x.ge.", "a@x_y.ge", "a,b@x.ge"};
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
    const i64 free_at = from + 500 * day + 10 * 3600;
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
static void written(const char *path) { // an export takes its turns in the loop, and another machine is slower
    struct stat was = {0}, st;
    for (double end = now_s() + STEADY; !(!stat(path, &st) && st.st_size && st.st_size == was.st_size) && now_s() < end;) { if (!stat(path, &st)) was = st; spin(0.2); }
}
static void files(void) {
    char dir[] = "/tmp/fosta-model-XXXXXX", path[128], err[256] = "";
    CHECK(mkdtemp(dir) != NULL);
#define AT(name) (snprintf(path, sizeof path, "%s/%s", dir, name), path)
    int n = contact_count(), house = box_by(1, "House"), before = box_get(house)->total;
    CHECK(contacts_export(AT("all.vcf"), err));
    CHECK(contacts_import(path, err));
    CHECK(contact_count() == n);
    { int fresh, known, groups = 0; for (int i = 0; i < n; i++) groups += contact_at(i)->is_group; contacts_imported(&fresh, &known); CHECK(!fresh && known == n - groups && groups); }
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

    int events = 0, id = cal_save(&(Calendar){.account = 1, .name = "Copy", .visible = true, .color = 0xFF000000});
    CHECK(cal_export(cal_at(0)->id, AT("mine.ics"), err) && cal_import(path, id, err));
    static Occurrence o[2000];
    i64 now = clock_now();
    int all = cal_range(now - 30 * 86400, now + 60 * 86400, o, COUNT(o)), first = 0;
    for (int i = 0; i < all; i++) { events += event_get(o[i].event)->calendar == id; first += event_get(o[i].event)->calendar == cal_at(0)->id; }
    CHECK(events == first && events > 20);
    cal_delete(id);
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
    CHECK(!mail_export(whole.v, 1, "/nowhere/x.eml", false, err) && !mail_import("/nowhere/x.eml", house, err));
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
    CHECK(mail_import(path, house, err)); // and the program ends in the middle of it: see pictures()
    // An export has its name only when it is whole (410); somebody else's file beside it stays; the end of the program throws the rest away
    CHECK(!exports_busy());
    CHECK(write_file(AT("three.mbox.part"), "mine", 4, 0600) && write_file(AT("three.mbox"), "older", 5, 0600));
    char target[600];
    snprintf(target, sizeof target, "%s", AT("three.mbox"));
    CHECK(mail_export(whole.v, whole.n, target, true, err));
    Buf there = {0};
    if (exports_busy()) CHECK(read_file(target, &there) && there.n == 5 && !access(AT("three.mbox.part2"), F_OK)); // not yet
    COMES(!exports_busy());
    buf_free(&there);
    CHECK(read_file(target, &there) && there.n > 500 && str_starts(there.p, "From ") && access(AT("three.mbox.part2"), F_OK));
    buf_free(&there);
    CHECK(read_file(AT("three.mbox.part"), &there) && there.n == 4);
    buf_free(&there);
    CHECK(mail_export(whole.v, whole.n, AT("never.mbox"), true, err));
    const int unfinished = exports_busy();
    exports_stop();
    CHECK(unfinished && !exports_busy() && access(AT("never.mbox"), F_OK) && access(AT("never.mbox.part"), F_OK));
    spin(.3); // the answers that were on their way
    CHECK(access(AT("never.mbox"), F_OK));
    unlink(AT("three.mbox")), unlink(AT("three.mbox.part"));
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
        while (cal_count()) cal_delete(cal_at(0)->id);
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
        CHECK(raw_clean(&back.html) && !raw_packed(back.html) && !strstr(back.html, "fosta-raw") && strstr(back.html, "heavy") && !strstr(back.html, "<script"));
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
    CHECK(as_one == steps + 2 && finished_gone_ == 1 && o && atoi(o->parent ? o->parent : "") == o->temp);
    if (o) model_sent(o->temp, SENT_YES, NULL);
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
            CHECK(!outbox_count() && finished_gone_ == gone_before + 1 && finished_last == number); // the person has decided
        } else {
            ops_clear();
            outbox_let_be(id_);
            CHECK(!outbox_count() && !op_last(OP_FILED) && email_get(lies) && finished_gone_ == gone_before + 1); // no second one into Sent
        }
        model_email_gone(1, jid);
        acc1->state = st; acc1->sync = sy; idle = false;
        ops_clear();
    }
    // An earlier run left a letter in the outbox, and there is neither an order for it nor news: a power cut may take those (578). It has gone only if it lies in Sent
    for (int lies = 0; lies < 2; lies++) {
        Draft lost = {.account = 1, .subject = "Without an order", .html = "<p>every word</p>"};
        addr_push(&lost.to, NULL, "ana@post.example");
        AccState st = acc1->state; double sy = acc1->sync;
        acc1->state = ACC_OK; acc1->sync = 1;
        int id_ = mail_send(&lost, 0);
        addrs_free(&lost.to);
        keep_now();
        char *saved = engine_load_blob("outbox"), *when = strstr(saved, "\"when\":");
        CHECK(when != NULL);
        for (char *c = when ? when + 7 : ""; *c >= '0' && *c <= '9'; c++) *c = c == when + 7 ? '1' : '0'; // long ago
        Arena m_ = {0};
        drafts_reset(); ops_clear();
        if (lies) {
            Email *it = model_email(1, "Lost1", "TS-lost");
            set_str(&it->subject, "Without an order"); addr_push(&it->to, NULL, "ana@post.example"); vec_push(&it->boxes, model_box_id(1, "Msent")); it->date = it->sent = clock_now(); it->body = BODY_READY;
            model_email_ready(it, false);
        }
        outbox_load(json_parse(&m_, saved, strlen(saved)));
        idle = true;
        outbox_check();
        if (lies) CHECK(!outbox_count());
        else {
            CHECK(outbox_count() == 1 && outbox_at(0).doubt && strstr(outbox_at(0).error, "cannot tell whether it arrived"));
            Draft again_ = {0};
            CHECK(mail_unsend(id_, &again_) && str_eq(again_.html, "<p>every word</p>")); // and every word is there
            draft_free(&again_);
        }
        model_email_gone(1, "Lost1");
        arena_free(&m_); free(saved);
        drafts_reset(); ops_clear();
        acc1->state = st; acc1->sync = sy; idle = false;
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
    online = true;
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
    CHECK(cal_import(ics, cal_at(0)->id, err)); QUIET(OP_PUT);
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
    // Removed: what waited goes with it, that of the other one stays
    account_remove(1);
    CHECK(!account_get(1) && !account_unsent(1, NULL, 0) && account_unsent(2, NULL, 0) == 1);
    mail_shutdown();
    ops_clear();
    for (int i = 0; i < kept_keys.n; i++) { free(kept_keys.v[i]); free(kept_json.v[i]); }
    kept_keys.n = kept_json.n = 0;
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
        mail_blob_in(d.files.v[0].blob_in, d.draft_email, &d.files.v[0], blob_told, &got_it);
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
        free(disk);
        draft_free(&d); draft_free(&copy);
        mail_shutdown(); ops_clear();
        for (int i = 0; i < kept_keys.n; i++) { free(kept_keys.v[i]); free(kept_json.v[i]); }
        kept_keys.n = kept_json.n = 0;
    }
}
// Of a letter there is one: which of the outbox and a copy that the composer left counts, whenever the end came (513, 514, 519)
static void afresh(const char *outbox) { mail_shutdown(); ops_clear(); if (outbox) engine_save_blob("outbox", outbox); mail_init(false); model_account(1, "me@post.example"); }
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
        Draft d = {.account = 1, .subject = xstrdup("Again"), .html = xstrdup("<p>words</p>"), .encrypt = k == 3}, back;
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
    // One right after the other, while the thread is just about to end: none is forgotten. And when there is no thread to be had it is done all the same (545)
    int missed = 0;
    for (int i = 0; i < 400; i++) {
        draft_take_back_mark(1, "0123456789abcdef01234567");
        usleep((unsigned)i % 60);
        to_disk = 0;
        draft_take_back_mark(1, "0123456789abcdef01234568");
        for (int k = 0; k < 500 && !to_disk; k++) usleep(200);
        missed += !to_disk;
    }
    CHECK(!missed);
    usleep(20000);
    to_disk = 0;
    no_threads = true;
    draft_take_back_mark(1, "0123456789abcdef01234567");
    no_threads = false;
    CHECK(to_disk == 1);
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
    CHECK(!*back_gone_);
    mail_send(&d, 0);
    mail_back_gone(d.letter);
    model_sent(op_last(OP_SEND)->temp, SENT_DOUBT, "nobody knows");
    CHECK(!*back_gone_ && outbox_at(0).state == 2);
    outbox_retry(outbox_at(0).id);
    model_sent(op_last(OP_SEND)->temp, SENT_YES, NULL);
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
    const int mine = lies("M0", "one@x.example", size, in)->id; // the same letter, here for long
    import_hold = true, up.n = up_queue = 0;
    // It arrived, and the person takes it back
    CHECK(mail_import(path, in, err) && mail_imported() == 1); SAME(act_last(), "Imported 1 letter into Inbox");
    import_later("M1", NULL, up.v[0]);
    const Email *e = lies("M1", "one@x.example", size, in);
    ops_clear();
    CHECK(act_undo(said, sizeof said) && email_in(e, trash) && !email_in(e, in) && ops.n == 1 && moved_ops("M1", "Mb3") == 1 && email_in(email_get(mine), in));
    ops_clear();
    CHECK(act_redo(said, sizeof said) && email_in(e, in) && !email_in(e, trash) && moved_ops("M1", "Mb1") == 1);
    ops_clear();
    // Its conversation was joined with another one: the server has given it a new id, and the one from before stays out of it
    e = lies("M7", "one@x.example", size, in);
    model_email_gone(1, "M1");
    CHECK(act_undo(said, sizeof said) && email_in(e, trash) && ops.n == 1 && moved_ops("M7", "Mb3") == 1 && email_in(email_get(mine), in));
    // The same a moment after it was taken back: what was asked of the old id came to nothing
    CHECK(act_redo(said, sizeof said) && act_undo(said, sizeof said));
    ops_clear();
    e = lies("M8", "one@x.example", size, in);
    const int other = lies("M9", "one@x.example", size + 400, in)->id; // it came by another way, with other headers
    model_email_gone(1, "M7");
    spin(1);
    CHECK(email_in(e, trash) && moved_ops("M8", "Mb3") == 1 && email_in(email_get(other), in) && email_in(email_get(mine), in));
    // It has come under its new id already, and the old one is taken away only after it was taken back
    up.n = 0;
    CHECK(mail_import(path, in, err));
    import_later("M10", NULL, up.v[0]);
    lies("M10", "one@x.example", size, in);
    e = lies("M11", "one@x.example", size, in);
    CHECK(act_undo(said, sizeof said));
    model_email_gone(1, "M10");
    spin(1);
    CHECK(email_in(e, trash) && moved_ops("M11", "Mb3") == 1 && email_in(email_get(mine), in));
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
// What is asked of the server for the photo of a contact (502): only what the person did to it, and never anew for something else
static Image *one_tone(u32 px) { Image *im = image_new(320, 384); for (int i = 0; i < 320 * 384; i++) im->px[i] = 0xFF000000 | px; im->opaque = true; return im; }
static const char *asked(void) { const Op *o = op_last(OP_PUT); return o && o->json ? o->json : ""; }
static void photos_asked(void) {
    mail_init(false);
    model_account(1, "me@post.example");
    Contact *c = model_contact(1, "c1"), t;
    set_str(&c->name, "Nino");
    c->photo_there = true; // the server has one, and it is still on its way
    int id = c->id;
    t = *c; t.notes = "Tea"; ops_clear(); contact_save(&t);
    CHECK(strstr(asked(), "Tea") && !strstr(asked(), "media"));
    c = contact_get(id);
    c->photo = one_tone(0x112233); // here it is
    their_photo = ((Image *)c->photo)->id;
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
    ops_clear(); act_undo(NULL, 0); act_undo(NULL, 0);
    contact_delete(id); ops_clear(); act_undo(NULL, 0); // made again, with its photo
    CHECK(strstr(asked(), "\"media\":{\"photo\":{") && strstr(asked(), "image/gif") && strstr(asked(), "uid"));
    t = (Contact){.name = "New", .account = 1, .photo = one_tone(0x00AA00)}; t.photo_there = false; ops_clear(); contact_save(&t);
    CHECK(strstr(asked(), "\"media\":{\"photo\":{") && strstr(asked(), "image/jpeg"));
    ((Image *)t.photo)->opaque = false; // it can be seen through: no JPEG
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
    their_photo = 0;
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
    b->may_seen = true;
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
    mail_shutdown();
    ops_clear();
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
    int number = draft_take_back(&k);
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
        free(f->name), free(f->type), free(f->blob), buf_free(&f->data);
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
    CHECK(!exports_busy() && access(a, F_OK));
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
int main(void) {
    setenv("TZ", "Asia/Tbilisi", 1);
    setvbuf(stdout, NULL, _IOLBF, 0);
    loop_init();
    for (int i = 0; i < 2; i++) { mail_init(true); mail_shutdown(); } // more than once
    unanswered();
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
    mail_shutdown();
    mail_init(true);
    writing();
    time_passes();
    whole.n = 0;
    mail_on_change(NULL, NULL);
    mail_shutdown();
    spin(0.05);
    late_for_another();
    script_talk();
    engine_talk();
    words_first();
    waiting_letters();
    account_leaves(); nobody_is_told();
    own_order();
    sealed_letters(); one_line_each(); answers_as_oneself(); only_here();
    numbers(); undone_and_dead(); undone_and_its_file(); undone_by_order(); one_letter(); refused_after_doubt(); taken_back_twice(); at_once(); files_with_it(); brought_back(); no_archive(); photos_asked(); no_number(); two_lunches(); let_be_and_moved(); draft_goes();
    large();
    address_book();
    vec_free(&whole); vec_free(&up); vec_free(&ops); vec_free(&kept_keys); vec_free(&kept_json);
    printf("%d checks, %d bad\n", checks, bad);
    return bad != 0;
}
