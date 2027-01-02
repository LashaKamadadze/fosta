// A small model for testing the engine without the real one: keeps what the
// engine tells it, and stops the test when the engine calls from the wrong
// thread. Also a stand-in for the secrets, in a file under XDG_DATA_HOME.
#pragma once
#include "base/json.h"
#include "steady.h"
#include "mail/engine.h"
#include "mail/jmap_map.h"
#include "sys/sys.h"
#include <pthread.h>
#include <stdatomic.h>
#include <time.h>
#include <unistd.h>

static int bad;
#define CHECK(c) ((c) ? (void)0 : (void)(bad++, printf("  line %d: %s\n", __LINE__, #c), fflush(stdout)))

static struct {
    Vec(Account *) accounts; Vec(Mailbox *) boxes; Vec(Email *) emails; Vec(Calendar *) calendars; Vec(CalEvent *) events; Vec(int) event_account; Vec(Contact *) contacts; Vec(Label *) labels;
    Vec(int) by_hash; // open addressing over emails
    u32 changed; int kept_again, said, news, failed, sent_ok, sent_bad, last_sent, search_token, found; bool search_done; SearchEnd search_end;
    char refused[256], why[256], made_kind[40], made_jid[300], box_jid[300]; int made_temp;
    pthread_t thread; bool demo;
} M;
static void here(void) { if (!pthread_equal(M.thread, pthread_self())) die("the engine called the model from another thread"); }

bool engine_is_demo(void) { return M.demo; }
void demo_fill(void) {}
void addrs_free(Addrs *a) { for (int i = 0; i < a->n; i++) { free(a->v[i].name); free(a->v[i].email); } vec_free(a); }
void draft_free(Draft *d) {
    addrs_free(&d->to); addrs_free(&d->cc); addrs_free(&d->bcc); addrs_free(&d->reply_to);
    for (int i = 0; i < d->files.n; i++) { OutFile *f = &d->files.v[i]; free(f->mark); free(f->name); free(f->type); free(f->cid); free(f->path); free(f->blob); free(f->error); free(f->kept); free(f->was); free(f->sha); buf_free(&f->data); }
    vec_free(&d->files);
    free(d->identity); free(d->subject); free(d->html); free(d->text); free(d->sealed); free(d->mark); free(d->from);
}
static void account_free(Account *a) {
    for (int k = 0; k < a->identities.n; k++) { Identity *d = &a->identities.v[k]; free(d->id); free(d->name); free(d->email); free(d->signature_html); addrs_free(&d->reply_to); addrs_free(&d->bcc); }
    vec_free(&a->identities);
    free(a->name); free(a->email); free(a->error); free(a->unsaved); account_unsay(a, NULL); vec_free(&a->says); free(a);
}
Account *account_get(int id) { for (int i = 0; i < M.accounts.n; i++) if (M.accounts.v[i]->id == id) return M.accounts.v[i]; return NULL; }
int account_count(void) { return M.accounts.n; }
Account *account_at(int i) { return M.accounts.v[i]; }
Account *model_account(int id, const char *email) {
    here();
    Account *a = account_get(id);
    if (a) return a;
    a = xcalloc(1, sizeof *a);
    a->id = id; a->email = xstrdup(email); a->name = xstrdup(email); a->color = 0xFF112233;
    vec_push(&M.accounts, a);
    return a;
}
int box_count(void) { return M.boxes.n; }
Mailbox *box_at(int i) { return M.boxes.v[i]; }
Mailbox *box_role(int account, Role r) { for (int i = 0; i < M.boxes.n; i++) if (M.boxes.v[i]->account == account && M.boxes.v[i]->role == r) return M.boxes.v[i]; return NULL; }
int label_count(void) { return M.labels.n; }
Label *label_at(int i) { return M.labels.v[i]; }
static UNUSED Mailbox *box_named(int account, const char *name) { for (int i = 0; i < M.boxes.n; i++) if (M.boxes.v[i]->account == account && str_eq(M.boxes.v[i]->name, name)) return M.boxes.v[i]; return NULL; }
static Mailbox *box_by_id(int id) { for (int i = 0; i < M.boxes.n; i++) if (M.boxes.v[i]->id == id) return M.boxes.v[i]; return NULL; }
static UNUSED int box_away; // deleted here a moment ago: its number is known, and there is no such mailbox (723)
Mailbox *box_get(int id) { return id && id == box_away ? NULL : box_by_id(id); }
int model_box_id(int account, const char *jid) { for (int i = 0; i < M.boxes.n; i++) if (M.boxes.v[i]->account == account && str_eq(M.boxes.v[i]->jid, jid)) return M.boxes.v[i]->id; return 0; }
Mailbox *act_box_held(int account, const char *jid) { (void)account; (void)jid; return NULL; }
Mailbox *model_box(int account, const char *jid) {
    static int next = 1;
    here();
    int id = model_box_id(account, jid);
    if (id && id != box_away) return box_by_id(id);
    Mailbox *b = xcalloc(1, sizeof *b);
    b->id = next++; b->account = account; b->jid = xstrdup(jid); b->name = xstrdup("");
    vec_push(&M.boxes, b);
    return b;
}
void model_box_gone(int account, const char *jid) {
    here();
    for (int i = 0; i < M.boxes.n; i++) if (M.boxes.v[i]->account == account && str_eq(M.boxes.v[i]->jid, jid)) { free(M.boxes.v[i]->jid); free(M.boxes.v[i]->name); free(M.boxes.v[i]); vec_del(&M.boxes, i); return; }
}
Email *email_get(int id) { for (int i = 0; i < M.emails.n; i++) if (M.emails.v[i] && M.emails.v[i]->id == id) return M.emails.v[i]; return NULL; }
Email *email_known(int id) { return email_get(id); }
static u32 email_slot(int account, const char *jid) {
    u32 mask = (u32)M.by_hash.n - 1, i = (u32)(hash_str(jid) + (u64)account * 977) & mask;
    while (M.by_hash.v[i] && !(M.by_hash.v[i] > 0 && M.emails.v[M.by_hash.v[i] - 1]->account == account && str_eq(M.emails.v[M.by_hash.v[i] - 1]->jid, jid))) i = (i + 1) & mask;
    return i;
}
const Email *model_draft_was(const Draft *d) { return d->draft_email ? email_get(d->draft_email) : NULL; }
Email *model_find(int account, const char *jid) {
    if (!M.by_hash.n) return NULL;
    int k = M.by_hash.v[email_slot(account, jid)];
    return k ? M.emails.v[k - 1] : NULL;
}
int email_find(int account, const char *jid) { const Email *e = model_find(account, jid); return e ? e->id : 0; }
Email *model_email(int account, const char *jid, const char *thread) {
    here();
    Email *e = model_find(account, jid);
    if (e) return e;
    if ((M.emails.n + 1) * 2 > M.by_hash.n) {
        int n = MAX(M.by_hash.n * 2, 256);
        free(M.by_hash.v);
        M.by_hash.v = xcalloc((size_t)n, sizeof(int)); M.by_hash.n = M.by_hash.cap = n;
        for (int i = 0; i < M.emails.n; i++) if (M.emails.v[i]) M.by_hash.v[email_slot(M.emails.v[i]->account, M.emails.v[i]->jid)] = i + 1;
    }
    e = xcalloc(1, sizeof *e);
    e->id = M.emails.n + 1; e->account = account; e->jid = xstrdup(jid); e->thread = (int)(hash_str(thread) & 0x7FFFFFFF);
    vec_push(&M.emails, e);
    M.by_hash.v[email_slot(account, jid)] = M.emails.n;
    return e;
}
void email_free(Email *e) {
    Addrs *l[] = {&e->from, &e->to, &e->cc, &e->bcc, &e->reply_to};
    for (int i = 0; i < 5; i++) addrs_free(l[i]);
    char *s[] = {e->jid, e->subject, e->preview, e->message_id, e->in_reply_to, e->references, e->list_unsub, e->list_unsub_post, e->list_id, e->written};
    for (int i = 0; i < COUNT(s); i++) free(s[i]);
    email_clear_body(e);
    vec_free(&e->boxes); vec_free(&e->labels);
    free(e);
}
void model_email_ready(Email *e, bool is_new) { here(); (void)e; M.news += is_new; }
void model_email_gone(int account, const char *jid) {
    here();
    Email *e = model_find(account, jid);
    if (!e) return;
    M.by_hash.v[email_slot(account, jid)] = -1;
    M.emails.v[e->id - 1] = NULL;
    email_free(e);
}
static int label_id(const char *kw) {
    for (int i = 0; i < M.labels.n; i++) if (str_eq(M.labels.v[i]->keyword, kw)) return M.labels.v[i]->id;
    Label *l = xcalloc(1, sizeof *l);
    l->id = M.labels.n + 1; l->name = xstrdup(kw); l->keyword = xstrdup(kw);
    vec_push(&M.labels, l);
    return l->id;
}
void model_keywords(Email *e, const char *const *kw, int n) {
    here();
    u32 keep = F_ATTACH | F_INVITE | F_SIGNED | F_ENCRYPTED | F_MDN_ASKED;
    e->flags &= keep;
    e->labels.n = 0;
    for (int i = 0; i < n; i++) { u32 f = flag_of_kw(kw[i]); e->flags |= f; if (!f && !kw_snooze_time(kw[i]) && !str_istarts(kw[i], "$has")) vec_push(&e->labels, label_id(kw[i])); }
}
void model_body(Email *e, BodyState st) { here(); e->body = st; }
static Vec(AddressBook *) M_books;
int book_count(void) { return M_books.n; }
AddressBook *book_at(int i) { return i >= 0 && i < M_books.n ? M_books.v[i] : NULL; }
AddressBook *book_get(int id) { for (int i = 0; i < M_books.n; i++) if (M_books.v[i]->id == id) return M_books.v[i]; return NULL; }
AddressBook *model_book(int account, const char *jid) {
    for (int i = 0; i < M_books.n; i++) if (M_books.v[i]->account == account && str_eq(M_books.v[i]->jid, jid)) return M_books.v[i];
    static int last;
    AddressBook *b = xcalloc(1, sizeof *b);
    *b = (AddressBook){.id = ++last, .account = account, .jid = xstrdup(jid), .name = xstrdup("")};
    vec_push(&M_books, b);
    return b;
}
void model_book_gone(int account, const char *jid) {
    for (int i = M_books.n; i-- > 0;) if (M_books.v[i]->account == account && str_eq(M_books.v[i]->jid, jid)) { free(M_books.v[i]->jid); free(M_books.v[i]->name); free(M_books.v[i]); vec_del(&M_books, i); }
}
Calendar *model_calendar(int account, const char *jid) {
    here();
    for (int i = 0; i < M.calendars.n; i++) if (M.calendars.v[i]->account == account && str_eq(M.calendars.v[i]->jid, jid)) return M.calendars.v[i];
    Calendar *c = xcalloc(1, sizeof *c);
    c->id = M.calendars.n + 1; c->account = account; c->jid = xstrdup(jid);
    vec_push(&M.calendars, c);
    return c;
}
void model_calendar_gone(int account, const char *jid) {
    for (int i = 0; i < M.calendars.n; i++) { Calendar *c = M.calendars.v[i]; if (c->account == account && str_eq(c->jid, jid)) { free(c->jid); free(c->name); free(c); vec_del(&M.calendars, i); return; } }
}
static int event_index(int account, const char *jid) { for (int i = 0; i < M.events.n; i++) if (M.event_account.v[i] == account && str_eq(M.events.v[i]->jid, jid)) return i; return -1; }
static UNUSED CalEvent *event_at(int account, const char *jid) { int i = event_index(account, jid); return i < 0 ? NULL : M.events.v[i]; }
CalEvent *model_event(int account, const char *jid) {
    static int next = 1;
    here();
    CalEvent *e = event_at(account, jid);
    if (e) return e;
    e = xcalloc(1, sizeof *e);
    e->id = next++; e->jid = xstrdup(jid);
    vec_push(&M.events, e);
    vec_push(&M.event_account, account);
    return e;
}
static void event_drop_at(int i) { event_clear(M.events.v[i]); free(M.events.v[i]->jid); free(M.events.v[i]); vec_del(&M.events, i); vec_del(&M.event_account, i); }
void model_event_gone(int account, const char *jid) { here(); int i = event_index(account, jid); if (i >= 0) event_drop_at(i); }
static UNUSED Contact *contact_named(const char *name) { for (int i = 0; i < M.contacts.n; i++) if (str_eq(M.contacts.v[i]->name, name)) return M.contacts.v[i]; return NULL; }
Contact *model_contact(int account, const char *jid) {
    here();
    for (int i = 0; i < M.contacts.n; i++) if (M.contacts.v[i]->account == account && str_eq(M.contacts.v[i]->jid, jid)) return M.contacts.v[i];
    static int next = 1;
    Contact *c = xcalloc(1, sizeof *c);
    c->id = next++; c->account = account; c->jid = xstrdup(jid);
    vec_push(&M.contacts, c);
    return c;
}
static void contact_drop(int i) { Contact *c = M.contacts.v[i]; contact_clear(c); image_free(c->photo); free(c->jid); free(c); vec_del(&M.contacts, i); }
void model_contact_gone(int account, const char *jid) { here(); for (int i = 0; i < M.contacts.n; i++) if (M.contacts.v[i]->account == account && str_eq(M.contacts.v[i]->jid, jid)) { contact_drop(i); return; } }
static bool forgotten; // the outbox has nothing any more
bool outbox_knows(int temp) { (void)temp; return !forgotten; }
bool mail_outbox_has(const char *letter) { (void)letter; return false; }
int outbox_count(void) { return 0; }
static int in_doubt;
static const char *doubt_file; // the letters nobody knows about, over several runs: their numbers
static int outbox_kept; // the letter with this number stands in an outbox of one word, which is written down as the real one: "waits", "undone", "failed", or "gone"
static void (*at_news)(void); // right after that
static int said_else; // so often something was said of a letter that is not the one in that outbox
static void outbox_is(int temp, Sent how) { said_else += temp != outbox_kept; char *is = temp == outbox_kept ? engine_load_blob("outbox") : NULL; if (is && !str_eq(is, "gone")) engine_save_blob("outbox", how == SENT_YES ? "gone" : "failed"); free(is); if (temp == outbox_kept && at_news) at_news(); }
static UNUSED void (*on_word)(int outbox, Sent how); // whoever wants to look at each word about a letter
static UNUSED struct { int from, n; struct { int times; Sent how; bool went; char why[900]; } of[400]; } every; // what was said of each letter from this number on
void model_sent(int outbox, Sent how, const char *err) { here(); if (on_word) on_word(outbox, how); M.last_sent = outbox; if (outbox >= every.from && outbox < every.from + every.n) { typeof(every.of[0]) *e_ = &every.of[outbox - every.from]; e_->times++, e_->how = how; snprintf(e_->why, sizeof e_->why, "%s", err ? err : ""); } if (outbox_kept) outbox_is(outbox, how); if (how == SENT_DOUBT && doubt_file) { FILE *f = fopen(doubt_file, "a"); if (f) { fprintf(f, "[%d]", outbox); fclose(f); } } in_doubt += how == SENT_DOUBT; if (how == SENT_YES) M.sent_ok++; else M.sent_bad++; snprintf(M.why, sizeof M.why, "%s", err ? err : ""); }
static struct { int begun, partly; char jid[80]; } in_parts; // letters that leave as several
void model_begun(int outbox) { here(); in_parts.begun = outbox; }
void model_partly(int outbox, const char *jid) { here(); in_parts.partly = outbox; if (outbox >= every.from && outbox < every.from + every.n) every.of[outbox - every.from].went = true; if (jid) snprintf(in_parts.jid, sizeof in_parts.jid, "%s", jid); }
static struct { int n, temp; char subject[60], *whole; } outgoing; // whole: its finished message, of what is neither signed nor encrypted
static int temp_most, undone_temp;
static int no_account; // the letter that was told so last
void model_no_account(int temp) { here(); no_account = temp; }
void model_called_off(int temp) { here(); if (temp == outbox_kept) engine_save_blob("outbox", "undone"); }
void model_answer_name(Draft *d, const char *message) { (void)d; (void)message; }
bool model_undone(int temp) { if (outbox_kept) { char *is = engine_load_blob("outbox"); const bool yes = str_eq(is, "undone"); free(is); return yes; } here(); return temp == undone_temp; }
void model_temp_used(int temp) { here(); temp_most = MAX(temp_most, temp); }
static UNUSED int letters_gone; // of so many removed accounts
static UNUSED unsigned letters_of; // and which: a bit for each below 32
static UNUSED unsigned traces_of; // a bit for each removed account whose rules, reminders and the like were to go
void model_account_gone(int id) { here(); traces_of |= id < 32 ? 1u << id : 0; }
void outbox_account_gone(int id) { letters_gone++, letters_of |= id < 32 ? 1u << id : 0; }
void model_outgoing(int account, int temp, const Draft *d, i64 made, i64 when, const char *answers, const char *forwards) { here(); if (outbox_kept == temp && model_undone(temp)) { Op *o = op_new(OP_UNSEND, account); o->temp = temp; engine_push(o); } // as the real one: that order was lost
    (void)account; (void)made; (void)when; (void)answers; (void)forwards; outgoing.n++; outgoing.temp = temp; snprintf(outgoing.subject, sizeof outgoing.subject, "%s", d->subject); free(outgoing.whole); outgoing.whole = d->sealed ? xstrdup(d->sealed) : NULL; }
static struct { int temp, n; char why[256]; } watched; // refusals of one op, and what was said of it last
void model_says(int account, const char *what) { here(); M.said++; Account *a = account_get(account); if (a) { free(a->error); a->error = xstrdup(what); } }
static UNUSED bool nobody_reads; // no window is there to say what was refused
static UNUSED u64 refused_as; // and as which one it was told
static UNUSED char refused_from[60]; // of a letter that was to go elsewhere: where it lies, "#" for nowhere
static UNUSED bool no_word; // what is refused is not worth one: the real model says so on the spot
static UNUSED void window_shows(void *account) { if (!nobody_reads) engine_told((int)(intptr_t)account, NULL, 0); } // a moment later, as a window does it; until then a run that ends has not told it
static int to_read; // the account whose refusal stands in the window
static UNUSED void window_read(void) { if (to_read) window_shows((void *)(intptr_t)to_read); to_read = 0; } // before the program is ended the person has read what stands there, and nothing else
void model_heard(int account) { if (!nobody_reads) engine_told(account, NULL, 0); }
char **model_words(const Email *e, Arena *arena, int *n) { char **v = arena_alloc(arena, sizeof *v); *n = 0; if (e->flags & F_STAR) v[(*n)++] = (char *)"$flagged"; return v; }
static struct { int n, account; char jid[60]; bool star; } copied;
void model_letter_copied(int email, int account, const char *jid, char *const *boxes, int n, char *const *kw, int n_kw) { here(); (void)email; (void)boxes; (void)n; copied.n++, copied.star = false; for (int i = 0; i < n_kw; i++) copied.star |= str_eq(kw[i], "$flagged"); copied.account = account; snprintf(copied.jid, sizeof copied.jid, "%s", jid);
    const Email *of = email_get(email); Email *c = of ? model_email(account, jid, "copied") : NULL; if (c) { free(c->subject); c->subject = xstrdup(of->subject ? of->subject : ""); } } // it stands there, as in the real one
static int none_older; // so often an account said that there is nothing older
void model_nothing_older(int account, const char *jid) { here(); (void)account; (void)jid; none_older++; }
void model_letters_twice(int account, int n, const char *why) { here(); (void)account; (void)n; (void)why; }
void model_op_failed(const Op *o, const char *why) { here(); if (o->temp && o->temp == watched.temp) watched.n++, snprintf(watched.why, sizeof watched.why, "%s", why); Account *a = account_get(o->account); if (a) { free(a->error); a->error = xstrdup(why); a->told = true; } M.failed++; snprintf(M.why, sizeof M.why, "%s", why); snprintf(M.refused, sizeof M.refused, "%s", why); refused_as = engine_telling(); snprintf(refused_from, sizeof refused_from, "%s", o->from_jid ? o->from_jid : ""); if (no_word) model_heard(o->account); else { window_read(); to_read = o->account; loop_timer(.02, window_shows, (void *)(intptr_t)o->account); } }
static struct { int temp, n, dropped, lacks; char why[1024]; } refusal; // of a draft
static struct { int temp, n; char was[60], is[60]; } naming;
void model_draft_files(int account, int temp, const char *const *names, int n) { here(); (void)account; naming.temp = temp; naming.n = n / 2; snprintf(naming.was, 60, "%s", names[0]); snprintf(naming.is, 60, "%s", names[1]); }
void model_draft_news(int account, int temp, DraftNews what, const char *why) {
    here(); (void)account;
    if (what == DRAFT_DROPPED) { refusal.dropped++; return; }
    refusal.temp = temp; if (what == DRAFT_LACKS) refusal.lacks++; else refusal.n++;
    snprintf(refusal.why, sizeof refusal.why, "%s", why);
}
static UNUSED int box_called, boxes_called; // the last one that is called otherwise, and how many times that was said
void model_box_called(int id) { here(); box_called = id; boxes_called++; }
void model_box_made(int temp, const char *jid) { here(); M.made_temp = temp; snprintf(M.box_jid, sizeof M.box_jid, "%s", jid); }
void model_put_made(const char *kind, int temp, const char *jid) {
    here(); M.made_temp = temp; snprintf(M.made_kind, sizeof M.made_kind, "%s", kind); snprintf(M.made_jid, sizeof M.made_jid, "%s", jid);
    char ref[16];
    snprintf(ref, sizeof ref, "#%d", temp);
    for (int a = 0; a < M.accounts.n; a++) { // what stood here under our number is that one now, as in people.c and calmodel.c
        const int id = M.accounts.v[a]->id, e = str_eq(kind, "CalendarEvent") ? event_index(id, ref) : -1;
        if (e >= 0) { model_event_gone(id, jid); CalEvent *is = event_at(id, ref); free(is->jid); is->jid = xstrdup(jid); }
        Contact *c = NULL;
        for (int i = 0; str_eq(kind, "ContactCard") && i < M.contacts.n && !c; i++) if (M.contacts.v[i]->account == id && str_eq(M.contacts.v[i]->jid, ref)) c = M.contacts.v[i];
        if (c) { model_contact_gone(id, jid); free(c->jid); c->jid = xstrdup(jid); }
    }
}
typedef struct { int token; SearchEnd end; } SearchOver;
static Vec(SearchOver) search_ends;
void model_search_result(int token, int account, const char *const *jids, int n, SearchEnd end) {
    here();
    if (end) vec_push(&search_ends, ((SearchOver){token, end}));
    if (token != M.search_token) return;
    for (int i = 0; i < n; i++) if (!model_find(account, jids[i])) { bad++; printf("  search named a letter that is not there\n"); }
    M.found += n; M.search_done |= end != SEARCH_GOES_ON; M.search_end = end;
}
static void (*outbox_read)(void);
void model_kept_again(void) { here(); M.kept_again++; if (outbox_read) outbox_read(); }
int cal_count(void) { return M.calendars.n; }
Calendar *cal_at(int i) { return M.calendars.v[i]; }
Calendar *cal_get(int id) { for (int i = 0; i < M.calendars.n; i++) if (M.calendars.v[i]->id == id) return M.calendars.v[i]; return NULL; }
CalEvent *event_get(int id) { for (int i = 0; i < M.events.n; i++) if (M.events.v[i]->id == id) return M.events.v[i]; return NULL; }
int cal_range(i64 from, i64 to, Occurrence *out, int max) { // without repetition
    int n = 0;
    for (int i = 0; i < M.events.n && n < max; i++) if (M.events.v[i]->start < to && M.events.v[i]->end > from) out[n++] = (Occurrence){M.events.v[i]->id, M.events.v[i]->start, M.events.v[i]->end};
    return n;
}
void account_remove(int id) { // as model.c does it: the engine first, then everything of that account
    here();
    if (!account_get(id)) return;
    engine_remove_account(id);
    for (int i = M.boxes.n; i-- > 0;) if (M.boxes.v[i]->account == id) model_box_gone(id, M.boxes.v[i]->jid);
    for (int i = 0; i < M.emails.n; i++) if (M.emails.v[i] && M.emails.v[i]->account == id) model_email_gone(id, M.emails.v[i]->jid);
    for (int i = M.calendars.n; i-- > 0;) if (M.calendars.v[i]->account == id) model_calendar_gone(id, M.calendars.v[i]->jid);
    for (int i = M_books.n; i-- > 0;) if (M_books.v[i]->account == id) model_book_gone(id, M_books.v[i]->jid);
    for (int i = 0; i < M.accounts.n; i++) if (M.accounts.v[i]->id == id) { account_free(M.accounts.v[i]); vec_del(&M.accounts, i); break; }
}
void model_changed(u32 what) { here(); M.changed |= what; }
void account_say(Account *a, const char *what) { here(); if (!a) return; free(a->error); a->error = xstrdup(what); account_unsay(a, what); vec_push(&a->says, ((Heard){xstrdup(what), false})); a->told = a->news = true; M.changed |= CH_ACCOUNTS; }

static void model_clear(void) { // as a new start of the program
    for (int i = 0; i < M.accounts.n; i++) account_free(M.accounts.v[i]);
    while (M.boxes.n) model_box_gone(M.boxes.v[0]->account, M.boxes.v[0]->jid);
    for (int i = 0; i < M.emails.n; i++) if (M.emails.v[i]) email_free(M.emails.v[i]);
    while (M.calendars.n) model_calendar_gone(M.calendars.v[0]->account, M.calendars.v[0]->jid);
    while (M_books.n) model_book_gone(M_books.v[0]->account, M_books.v[0]->jid);
    vec_free(&M_books);
    while (M.events.n) event_drop_at(0);
    while (M.contacts.n) contact_drop(0);
    for (int i = 0; i < M.labels.n; i++) { free(M.labels.v[i]->name); free(M.labels.v[i]->keyword); free(M.labels.v[i]); }
    vec_free(&M.accounts); vec_free(&M.boxes); vec_free(&M.emails); vec_free(&M.calendars); vec_free(&M.events); vec_free(&M.event_account); vec_free(&M.contacts); vec_free(&M.labels); vec_free(&M.by_hash);
    memset(&M, 0, sizeof M);
    M.thread = pthread_self();
}
static int email_count(int account) { int n = 0; for (int i = 0; i < M.emails.n; i++) n += M.emails.v[i] && M.emails.v[i]->account == account; return n; }
static Email *by_subject(int account, const char *s) { for (int i = M.emails.n; i-- > 0;) if (M.emails.v[i] && M.emails.v[i]->account == account && str_eq(M.emails.v[i]->subject, s)) return M.emails.v[i]; return NULL; }
static bool in_box(const Email *e, Role r) {
    for (int i = 0; e && i < e->boxes.n; i++) { Mailbox *b = box_by_id(e->boxes.v[i]); if (b && b->role == r) return true; }
    return false;
}
// So many seconds are enough on a machine at rest; a busy one gets more. What has to be there sooner than by another way says so by itself
#define WAIT(c, secs) ({ double end_ = now_s() + MAX((secs), STEADY); while (!(c) && now_s() < end_) loop_step(0.02); bool ok_ = (c); if (!ok_) { bad++; printf("  line %d: %s has not come\n", __LINE__, #c); fflush(stdout); } ok_; })

// ── Secrets ─────────────────────────────────────────────────────
static const char *secret_path(const char *a, const char *k) { static __thread char p[1400]; char n[300]; snprintf(n, sizeof n, "%s.%s", a, k); for (char *c = n; *c; c++) if (*c == '/') *c = '_'; snprintf(p, sizeof p, "%s/secret.%s", dir_data(), n); return p; }
static UNUSED bool secrets_shut;
static atomic_bool secrets_wait; // the keyring asks for its password, and nobody answers
static UNUSED atomic_bool password_wait; // it does so only for the passwords of the accounts
bool secret_set(const char *a, const char *k, const char *v) { return !secrets_shut && write_file(secret_path(a, k), v, strlen(v), 0600); }
char *secret_get(const char *a, const char *k) { Buf b = {0}; while (atomic_load(&secrets_wait) || (atomic_load(&password_wait) && str_eq(k, "password"))) usleep(5000); if (secrets_shut) return NULL; if (read_file(secret_path(a, k), &b) && b.n) return b.p; buf_free(&b); return NULL; }
static atomic_int secret_reads;
char *secret_read(const char *a, const char *k, SecretStatus *st) { atomic_fetch_add(&secret_reads, 1); char *s = secret_get(a, k); *st = s ? SECRET_READ : secrets_shut ? SECRET_LATER : SECRET_ABSENT; return s; }
const char *secret_why(void) { return secrets_shut ? "The keyring is locked." : ""; }
static atomic_int secret_reads, secret_dels, secret_slow; // slow: ms that a deletion takes
void secret_del(const char *a, const char *k) { atomic_fetch_add(&secret_dels, 1); usleep((unsigned)atomic_load(&secret_slow) * 1000); if (!secrets_shut) unlink(secret_path(a, k)); }
SecretStore secret_where(const char *a, const char *k) { return access(secret_path(a, k), F_OK) ? SECRET_NOWHERE : SECRET_SERVICE; }
