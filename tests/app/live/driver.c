// The whole program, taking the commands of docs/headless.md from standard input
// one at a time, while it runs. After each it answers with one line: "ok" and
// what it was asked for, or "bad" and why; it goes on after a mistake.
// Beside those commands:
//   model [TEXT]        accounts, mailboxes, labels, outbox and the emails whose subject has TEXT, as JSON
//   count               how many emails there are, unsent actions, the state of each account
//   ids QUERY           the subjects that a search finds, as the list shows them; and whether more is coming
//   do WHAT "SUBJECT" [ARGUMENT]   an action of mail.h that no button gives exactly
//   calendar, people    events and contacts, as JSON
//   writing             the letters being written: their words, the draft each one is, as JSON
//   sheet               all that the letter opened last shows, as JSON: people, words, signature, quotation, files
//   rules               rules and blocked senders, as JSON; how many orders still wait for their Undo, and what Redo would do
//   where NAME ROLE     its place in the window: x y w h
//   fields              the text fields that show and what is in them, as JSON
//   stuck               the longest step of the window since this was asked last, in ms, and the processor time of the most expensive one
//   ears                a screen reader on the session bus is told of this run
//   draft ID            opens the draft with this id of ours, as a click on its row does
#include <setjmp.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include "mail/engine.h"
#include "mail/model.h"
#include "base/json.h"
_Noreturn static void driver_fail(void);
static void driver_say(FILE *f, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
#include "app/calendar.h"
#include "app/contacts.h"
#include "app/prefs.h"
#include "app/shell.h"
#include "draw/image.h"
#include "base/loop.h"
#include <fcntl.h>
#include <poll.h>
#include <time.h>
#include <unistd.h>
// How long the window stood still at most
// The end comes while one answer takes the place of another: 1: before the later one is written, 2: when it is, and the earlier one is being taken back (live.mk wraps the two calls)
static int cut_unsend;
TakenBack __real_engine_take_back(int account, int temp);
TakenBack __wrap_engine_take_back(int account, int temp);
TakenBack __wrap_engine_take_back(int account, int temp) { if (cut_unsend == 1) raise(SIGKILL); return __real_engine_take_back(account, temp); }
// As the program before did it: each answer is a letter with a name of its own, and nobody looks for an earlier one. 3: the end comes when the order is on the disk, and the outbox is not
static bool older_answers;
int __real_mail_send_instead(const Draft *d, bool *after);
int __wrap_mail_send_instead(const Draft *d, bool *after);
int __wrap_mail_send_instead(const Draft *d, bool *after) {
    if (!older_answers) return __real_mail_send_instead(d, after);
    Draft as = *d;
    as.letter[0] = 0, as.rev = 0;
    for (int i = 0; i < 16; i++) snprintf(as.letter + i, 2, "%x", rand() & 15);
    return mail_send(&as, 0);
}
void __real_engine_push_with(Op *o, const char *key, const char *json);
void __wrap_engine_push_with(Op *o, const char *key, const char *json);
void __wrap_engine_push_with(Op *o, const char *key, const char *json) {
    const bool sends = o->type == OP_SEND;
    __real_engine_push_with(o, key, json);
    if (cut_unsend == 3 && sends) raise(SIGKILL);
}
Op *__real_op_new(OpType t, int account);
Op *__wrap_op_new(OpType t, int account);
Op *__wrap_op_new(OpType t, int account) { if (cut_unsend == 2 && t == OP_UNSEND) raise(SIGKILL); return __real_op_new(t, account); }

static double stuck_wall, stuck_work;
static double thread_s(void) { struct timespec t; clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t); return (double)t.tv_sec + (double)t.tv_nsec * 1e-9; }
static void step_timed(double seconds) {
    const double a = now_s(), c = thread_s();
    loop_step(seconds);
    const double work = thread_s() - c;
    stuck_work = MAX(stuck_work, work);
    stuck_wall = MAX(stuck_wall, MAX(now_s() - a - seconds, work));
}
static void cmd_timed(Cmd what) { // "cmd ..." runs it outside of a step
    const double a = now_s(), c = thread_s();
    cmd_run(what);
    stuck_work = MAX(stuck_work, thread_s() - c), stuck_wall = MAX(stuck_wall, now_s() - a);
}
#define loop_step step_timed
#define cmd_run cmd_timed
#undef fprintf
#define exit(code) driver_fail()
#define fprintf driver_say
#define script_run script_run_file
#include "app/script.c"
#undef exit
#undef fprintf
#undef script_run

void set_str(char **p, const char *s); // model.c
static jmp_buf again;
static char said[1024];
static void driver_say(FILE *f, const char *fmt, ...) {
    (void)f;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(said, sizeof said, fmt, ap);
    va_end(ap);
    for (char *c = said; *c; c++) if (*c == '\n') *c = ' ';
}
_Noreturn static void driver_fail(void) { longjmp(again, 1); }
_Noreturn static void no(const char *why) { snprintf(said, sizeof said, "%s", why); driver_fail(); }
static void export_heard(void *user, bool ok, const char *err) { (void)user; if (!ok) no(err); } // a thread has written it
static void book_heard(bool ok, const char *err, void *user) { export_heard(user, ok, err); }

// ── What the model holds ────────────────────────────────────────
static void put_ids(JW *w, const char *key, const int *v, int n, bool labels) {
    jw_key(w, key);
    jw_arr(w);
    for (int i = 0; i < n; i++) jw_str(w, labels ? (label_get(v[i]) ? label_get(v[i])->name : "?") : (box_get(v[i]) ? box_get(v[i])->jid : "?"));
    jw_end_arr(w);
}
static void put_email(JW *w, const Email *e) {
    static const struct { u32 f; const char *name; } F[] = {{F_SEEN, "seen"}, {F_STAR, "star"}, {F_ANSWERED, "answered"}, {F_FORWARDED, "forwarded"}, {F_DRAFT, "draft"}, {F_JUNK, "junk"},
        {F_MUTED, "muted"}, {F_PINNED, "pinned"}, {F_ATTACH, "attach"}, {F_INVITE, "invite"}, {F_MDN_ASKED, "mdn"}, {F_BULK, "bulk"}, {F_NOTICE, "notice"}, {F_IMPORTANT, "important"}};
    jw_obj(w);
    jw_kint(w, "id", e->id); jw_kint(w, "account", e->account); jw_kstr(w, "jid", e->jid); jw_kint(w, "thread", e->thread);
    jw_kstr(w, "subject", e->subject); jw_kstr(w, "from", e->from.n ? e->from.v[0].email : ""); jw_kint(w, "date", e->date); jw_kint(w, "body", e->body);
    jw_kint(w, "snooze", e->snooze_until); jw_kint(w, "send_at", e->send_at); jw_kstr(w, "preview", e->preview ? e->preview : "");
    jw_key(w, "flags");
    jw_arr(w);
    for (int i = 0; i < COUNT(F); i++) if (e->flags & F[i].f) jw_str(w, F[i].name);
    jw_end_arr(w);
    put_ids(w, "boxes", e->boxes.v, e->boxes.n, false);
    put_ids(w, "labels", e->labels.v, e->labels.n, true);
    jw_key(w, "files");
    jw_arr(w);
    for (int i = 0; i < e->files.n; i++) jw_str(w, e->files.v[i].name ? e->files.v[i].name : "");
    jw_end_arr(w);
    jw_end_obj(w);
}
static List everything(void) { // all emails, trash and spam included, without a trace in the views
    static Vec(int) v;
    v.n = 0;
    for (int i = 0, misses = 0; misses < 4096; i++) { if (email_get(i)) { vec_push(&v, i); misses = 0; } else misses++; }
    return (List){.v = v.v, .n = v.n};
}
static void dump_model(const char *text, JW *w) {
    jw_obj(w);
    jw_key(w, "accounts");
    jw_arr(w);
    for (int i = 0; i < account_count(); i++) {
        Account *a = account_at(i);
        jw_obj(w);
        jw_kint(w, "id", a->id); jw_kstr(w, "email", a->email); jw_kint(w, "state", a->state); jw_kstr(w, "error", a->error ? a->error : "");
        jw_key(w, "sync"); jw_num(w, a->sync);
        jw_kint(w, "used", (i64)a->quota_used); jw_kint(w, "total", (i64)a->quota_total); jw_kbool(w, "later", a->can_send_later); jw_kbool(w, "sieve", a->can_sieve);
        jw_kbool(w, "vacation", a->can_vacation); jw_kbool(w, "calendar", a->can_calendar); jw_kbool(w, "contacts", a->can_contacts);
        jw_key(w, "identities");
        jw_arr(w);
        for (int k = 0; k < a->identities.n; k++) {
            jw_obj(w); jw_kstr(w, "id", a->identities.v[k].id); jw_kstr(w, "email", a->identities.v[k].email); jw_kstr(w, "name", a->identities.v[k].name ? a->identities.v[k].name : "");
            jw_kstr(w, "signature", a->identities.v[k].signature_html ? a->identities.v[k].signature_html : ""); jw_end_obj(w);
        }
        jw_end_arr(w);
        jw_end_obj(w);
    }
    jw_end_arr(w);
    jw_key(w, "boxes");
    jw_arr(w);
    for (int i = 0; i < box_count(); i++) {
        Mailbox *b = box_at(i);
        jw_obj(w);
        jw_kint(w, "id", b->id); jw_kint(w, "account", b->account); jw_kstr(w, "jid", b->jid); jw_kstr(w, "name", b->name); jw_kint(w, "role", b->role);
        jw_kint(w, "unread", b->unread); jw_kint(w, "total", b->total); jw_kint(w, "sort", b->sort); jw_kbool(w, "shared", b->shared); jw_kstr(w, "parent", box_get(b->parent) ? box_get(b->parent)->jid : "");
        jw_end_obj(w);
    }
    jw_end_arr(w);
    jw_key(w, "labels");
    jw_arr(w);
    for (int i = 0; i < label_count(); i++) { jw_obj(w); jw_kstr(w, "name", label_at(i)->name); jw_kstr(w, "keyword", label_at(i)->keyword); jw_end_obj(w); }
    jw_end_arr(w);
    jw_kint(w, "exports", exports_busy());
    jw_key(w, "outbox");
    jw_arr(w);
    for (int i = 0; i < outbox_count(); i++) {
        OutItem o = outbox_at(i);
        jw_obj(w); jw_kint(w, "id", o.id); jw_kstr(w, "subject", o.subject); jw_kint(w, "state", o.state); jw_kint(w, "when", o.when); jw_kstr(w, "error", o.error ? o.error : ""); jw_end_obj(w);
    }
    jw_end_arr(w);
    jw_kint(w, "pending", mail_pending()); jw_kbool(w, "online", mail_online()); jw_kstr(w, "last", act_last() ? act_last() : "");
    jw_key(w, "emails");
    jw_arr(w);
    List l = everything();
    for (int i = 0; i < l.n; i++) { const Email *e = email_get(l.v[i]); if (!*text || str_ifind(e->subject, text)) put_email(w, e); }
    jw_end_arr(w);
    jw_end_obj(w);
}
static void dump_calendar(JW *w) {
    jw_obj(w);
    jw_key(w, "calendars");
    jw_arr(w);
    for (int i = 0; i < cal_count(); i++) {
        Calendar *c = cal_at(i);
        jw_obj(w); jw_kint(w, "id", c->id); jw_kint(w, "account", c->account); jw_kstr(w, "jid", c->jid); jw_kstr(w, "name", c->name); jw_kbool(w, "default", c->is_default);
        jw_kbool(w, "visible", c->visible); jw_kbool(w, "readonly", c->readonly); jw_kbool(w, "shared", c->shared); jw_kint(w, "color", c->color & 0xffffff); jw_end_obj(w);
    }
    jw_end_arr(w);
    jw_key(w, "events");
    jw_arr(w);
    for (int i = 1; i < 5000; i++) {
        CalEvent *e = event_get(i);
        if (!e) continue;
        jw_obj(w);
        jw_kint(w, "id", i); jw_kint(w, "calendar", e->calendar); jw_kstr(w, "jid", e->jid); jw_kstr(w, "uid", e->uid ? e->uid : ""); jw_kstr(w, "title", e->title ? e->title : "");
        jw_kint(w, "start", e->start); jw_kint(w, "end", e->end); jw_kbool(w, "all_day", e->all_day); jw_kstr(w, "rrule", e->rrule ? e->rrule : ""); jw_kint(w, "recurrence", e->recurrence);
        jw_kint(w, "exdates", e->exdates.n); jw_kint(w, "my_status", e->my_status); jw_kbool(w, "cancelled", e->cancelled); jw_kstr(w, "place", e->place ? e->place : "");
        jw_key(w, "guests");
        jw_arr(w);
        for (int k = 0; k < e->guests.n; k++) { jw_obj(w); jw_kstr(w, "email", e->guests.v[k].email); jw_kint(w, "status", e->guests.v[k].status); jw_kbool(w, "organizer", e->guests.v[k].organizer); jw_end_obj(w); }
        jw_end_arr(w);
        jw_end_obj(w);
    }
    jw_end_arr(w);
    jw_end_obj(w);
}
static void put_fields(JW *w, const char *key, const Field *v, int n) {
    jw_key(w, key);
    jw_arr(w);
    for (int i = 0; i < n; i++) jw_str(w, v[i].value);
    jw_end_arr(w);
}
static void dump_people(JW *w) {
    jw_arr(w);
    for (int i = 0; i < contact_count(); i++) {
        Contact *c = contact_at(i);
        jw_obj(w);
        jw_kint(w, "id", c->id); jw_kint(w, "account", c->account); jw_kstr(w, "jid", c->jid); jw_kstr(w, "name", c->name ? c->name : ""); jw_kstr(w, "notes", c->notes ? c->notes : "");
        jw_kstr(w, "company", c->company ? c->company : ""); jw_kint(w, "birthday", c->birthday); jw_kbool(w, "group", c->is_group); jw_kint(w, "members", c->members.n); jw_kbool(w, "photo", c->photo != NULL);
        const Image *im = c->photo;
        if (im) { jw_key(w, "tone"); jw_arr(w); jw_int(w, im->w); jw_int(w, im->h); jw_int(w, im->px[(im->h / 2) * im->w + im->w / 2] & 0xFFFFFF); jw_end_arr(w); } // how large, and the colour in the middle
        put_fields(w, "emails", c->emails.v, c->emails.n); put_fields(w, "phones", c->phones.v, c->phones.n);
        jw_key(w, "names");
        jw_arr(w);
        for (int k = 0; k < c->members.n; k++) jw_str(w, contact_get(c->members.v[k]) ? contact_get(c->members.v[k])->name : "?");
        jw_end_arr(w);
        jw_end_obj(w);
    }
    jw_end_arr(w);
}

static void dump_rules(JW *w) {
    jw_obj(w);
    jw_key(w, "rules");
    jw_arr(w);
    for (int i = 0; i < rule_count(); i++) {
        const Rule *r = rule_at(i);
        const Mailbox *b = r->thens.n ? box_get(r->thens.v[0].box) : NULL;
        jw_obj(w); jw_kstr(w, "name", r->name); jw_kbool(w, "on", r->on); jw_kstr(w, "if", r->ifs.n && r->ifs.v[0].value ? r->ifs.v[0].value : ""); jw_kstr(w, "box", b ? b->jid : ""); jw_end_obj(w);
    }
    jw_end_arr(w);
    jw_key(w, "blocked");
    jw_arr(w);
    for (int i = 0; i < blocked_count(); i++) jw_str(w, blocked_at(i));
    jw_end_arr(w);
    int held = 0;
    for (int i = 0; i < account_count(); i++) held += act_held(account_at(i)->id);
    jw_kint(w, "held", held);
    const char *again_ = NULL; // what Redo would do; Undo stands in the model as "last"
    (void)act_hears(false, &again_);
    jw_kstr(w, "again", again_ ? again_ : "");
    jw_end_obj(w);
}

// ── Doing what has no button of its own ─────────────────────────
static int one_box(const char *account_slash_name) { // "ana@example.org/Work"
    const char *slash = strchr(account_slash_name, '/');
    if (!slash) no("ACCOUNT/MAILBOX expected");
    for (int i = 0; i < box_count(); i++) {
        Mailbox *b = box_at(i);
        Account *a = account_get(b->account);
        if (a && !strncmp(a->email, account_slash_name, (size_t)(slash - account_slash_name)) && str_eq(b->name, slash + 1)) return b->id;
    }
    no("no such mailbox");
}
static Contact *contact_named(const char *name) {
    for (int i = 0; i < contact_count(); i++) if (str_eq(contact_at(i)->name, name)) return contact_at(i);
    no("no such contact");
}
static Rule *rule_named(const char *name) {
    for (int i = 0; i < rule_count(); i++) if (str_eq(rule_at(i)->name, name)) return rule_at(i);
    no("no such rule");
}
static int account_by(const char *email) {
    for (int i = 0; i < account_count(); i++) if (str_eq(account_at(i)->email, email)) return account_at(i)->id;
    no("no such account");
}
static int event_by(const char *title, int account) {
    for (int i = 1; i < 5000; i++)
        if (event_get(i) && !event_get(i)->recurrence && str_eq(event_get(i)->title, title) && (!account || (cal_get(event_get(i)->calendar) && cal_get(event_get(i)->calendar)->account == account))) return i;
    no("no such event");
}
static char receipt[256];
static void on_unsub(bool ok, const char *text, void *user) { (void)user; snprintf(receipt, sizeof receipt, "%s %s", ok ? "yes" : "no", text); }
static void do_it(char *arg, Buf *out) {
    char what[24] = "", name[400] = "", err[256] = "";
    int used = 0;
    if (sscanf(arg, "%23s \"%399[^\"]\"%n", what, name, &used) < 2 || !used) no("do WHAT \"SUBJECT\" ... expected");
    char *more = arg + used;
    while (*more == ' ') more++;
    // The letters: of one account when "ana@example.org:Subject"
    Vec(int) v = {0};
    char *colon = strstr(name, "::");
    int account = 0;
    const char *subject = name;
    if (colon) { *colon = 0; account = account_by(name); subject = colon + 2; }
    List l = everything();
    for (int i = 0; i < l.n; i++) {
        const Email *e = email_get(l.v[i]);
        size_t n = strlen(subject);
        bool fits = n && subject[n - 1] == '*' ? !strncmp(e->subject, subject, n - 1) : str_eq(e->subject, subject);
        if (fits && (!account || e->account == account)) vec_push(&v, l.v[i]);
    }
    bool on = !str_starts(more, "off");
#define IS(x) str_eq(what, x)
    if (IS("sync")) mail_sync_now();
    else if (IS("box-new")) { int parent = *more ? one_box(more) : 0; box_create(account ? account : account_at(0)->id, subject, parent); }
    else if (IS("box-rename")) box_rename(one_box(name), more);
    else if (IS("box-move")) { int b = one_box(name); box_move(b, *more ? one_box(more) : 0, 1); }
    else if (IS("box-above")) { int b = one_box(name), to = one_box(more); box_place(b, box_get(to)->parent, to); } // in an order of one's own
    else if (IS("box-delete")) box_delete(one_box(name));
    else if (IS("box-empty")) box_empty(one_box(name));
    else if (IS("box-read")) box_mark_read(one_box(name));
    else if (IS("box-open")) go_box(one_box(name));
    else if (IS("label-new")) label_create(name, 0xFF23806B);
    else if (IS("label-delete")) { for (int i = 0; i < label_count(); i++) if (str_eq(label_at(i)->name, name)) { label_delete(label_at(i)->id); break; } }
    else if (IS("label-rename")) { for (int i = 0; i < label_count(); i++) if (str_eq(label_at(i)->name, name)) { label_update(label_at(i)->id, more, label_at(i)->color); break; } }
    else if (IS("rule-delete")) rule_delete(rule_named(name)->id);
    else if (IS("rule-switch")) { Rule r = *rule_named(name); r.on = on; rule_save(&r); }
    else if (IS("block")) act_block(name, on);
    else if (IS("search-save")) search_save(name, more);
    else if (IS("outbox-retry")) { for (int i = 0; i < outbox_count(); i++) if (str_eq(outbox_at(i).subject, name)) { outbox_retry(outbox_at(i).id); break; } }
    else if (IS("cut-unsend")) cut_unsend = str_eq(name, "before") ? 1 : str_eq(name, "ordered") ? 3 : 2;
    else if (IS("older-answers")) older_answers = true;
    else if (IS("unsend")) {
        Draft d;
        bool ok = false;
        for (int i = 0; i < outbox_count() && !ok; i++) if (str_eq(outbox_at(i).subject, name)) { ok = mail_unsend(outbox_at(i).id, &d); if (ok) { draft_save(&d); mail_have_again(mail_taken_back()); draft_free(&d); } } // as the composer says it, when it has written the letter down
        if (!ok) no("it cannot be taken back");
    } else if (IS("partly")) { // "Subject" OTHER: as if To and Cc had it for certain, as the letter OTHER in Sent, and only a copy for Bcc were in doubt. For pictures
        const Email *in = NULL;
        for (int i = 1; i < 5000 && !in; i++) { const Email *e = email_get(i); if (e && !email_local(e) && email_in_role(e, ROLE_SENT) && str_eq(e->subject, more)) in = e; }
        int box = 0, temp = 0;
        for (int i = 0; i < outbox_count(); i++) if (str_eq(outbox_at(i).subject, name)) box = outbox_at(i).id;
        for (int k = 1; box && in && k <= 400 && !temp; k++) if (outbox_knows(box + k - 200)) { temp = box + k - 200; }
        if (!temp) no("no such letter");
        else { model_partly(temp, in->jid); model_sent(temp, SENT_DOUBT, tr("The connection broke while the Bcc copy for dato@example.org was being sent, and Fosta cannot tell whether it arrived. The letter itself went out. Ask whether it came before you send it again.")); }
    } else if (IS("send")) { // "Subject" TO [later SECONDS] [receipt]: the shortest letter
        Draft d = {.account = account ? account : account_at(0)->id};
        char to_[100] = "", key[20] = "";
        draft_name(&d); // every letter from the composer has a mark
        int secs = 0;
        sscanf(more, "%99s %19s %d", to_, key, &secs);
        addrs_parse(to_, &d.to);
        set_str(&d.subject, subject);
        Buf h = {0};
        buf_fmt(&h, "<p>%s, in a few words</p>", subject);
        d.html = h.p;
        if (str_eq(key, "later")) d.send_at = time(NULL) + secs;
        if (str_eq(key, "receipt")) d.ask_receipt = true;
        if (str_eq(key, "remind")) d.remind_at = time(NULL) + secs;
        buf_fmt(out, "%d", mail_send(&d, str_eq(key, "undo") ? secs : 0));
        draft_free(&d);
    } else if (IS("rule")) { // "Name" FROM-PART BOX: move what comes from there
        char from[100] = "", box[200] = "";
        sscanf(more, "%99s %199[^\n]", from, box);
        RuleIf f = {RF_FROM, RO_CONTAINS, from, NULL};
        RuleThen t = {RA_MOVE, one_box(box), 0, NULL};
        Rule r = {.account = box_get(t.box)->account, .name = name, .on = true};
        r.ifs.v = &f; r.ifs.n = 1; r.thens.v = &t; r.thens.n = 1;
        rule_save(&r);
    } else if (IS("vacation")) { // "Text" ACCOUNT on|off
        char mail_[100] = "", state[8] = "";
        sscanf(more, "%99s %7s", mail_, state);
        vacation_set(account_by(mail_), &(Vacation){.on = str_eq(state, "on"), .subject = "Away", .text = name});
    } else if (IS("event-new")) { // "Title" START MINUTES [RRULE|-] [GUEST]
        long long start = 0;
        int minutes = 0;
        char rule[200] = "", who[100] = "";
        sscanf(more, "%lld %d %199s %99s", &start, &minutes, rule, who);
        CalEvent e = {.title = (char *)subject, .start = start, .end = start + minutes * 60, .busy = true, .calendar = cal_default(), .rrule = rule[0] && rule[0] != '-' ? rule : NULL};
        for (int i = 0; account && i < cal_count(); i++) if (cal_at(i)->account == account && (cal_get(e.calendar)->account != account || cal_at(i)->is_default)) e.calendar = cal_at(i)->id; // chosen in the form
        Guest g = {who, who, 0, false, false}; // what the form hands over, and no more: it saves with the same call
        if (who[0]) { e.guests.v = &g; e.guests.n = 1; }
        cal_save_event(event_copy(&e), 0, true);
        buf_fmt(out, "%d", cal.event);
    } else if (IS("event-edit")) { // "Title" SCOPE OCCURRENCE NEW-START NEW-TITLE
        long long occ = 0, start = 0;
        int scope = 0, k = 0;
        sscanf(more, "%d %lld %lld %n", &scope, &occ, &start, &k);
        CalEvent *e = event_copy(event_get(event_by(subject, account)));
        i64 len = e->end - e->start;
        e->start = start; e->end = start + len;
        set_str(&e->title, more + k);
        event_organise(e);
        buf_fmt(out, "%d", event_save(e, scope, occ));
        event_free(e);
    } else if (IS("event-delete")) {
        long long occ = 0;
        int scope = 0;
        sscanf(more, "%d %lld", &scope, &occ);
        event_delete(event_by(subject, account), scope, occ);
    } else if (IS("event-days")) { // "UID" FROM TO: each day of it that shows, as JSON
        long long a = 0, b = 0;
        sscanf(more, "%lld %lld", &a, &b);
        static Occurrence o[2000];
        const int n = cal_range(a, b, o, COUNT(o));
        JW w = {0};
        jw_arr(&w);
        for (int i = 0; i < n; i++) {
            const CalEvent *e = event_get(o[i].event);
            if (!str_eq(e->uid, name)) continue;
            jw_obj(&w); jw_kint(&w, "start", o[i].start); jw_kint(&w, "end", o[i].end); jw_kstr(&w, "title", e->title ? e->title : ""); jw_kstr(&w, "place", e->place ? e->place : "");
            jw_kbool(&w, "own", e->recurrence != 0); jw_kint(&w, "mine", e->my_status); jw_kbool(&w, "off", e->cancelled); jw_key(&w, "guests"); jw_obj(&w);
            for (int k = 0; k < e->guests.n; k++) jw_kint(&w, e->guests.v[k].email, e->guests.v[k].status);
            jw_end_obj(&w); jw_end_obj(&w);
        }
        jw_end_arr(&w);
        buf_add(out, w.b.p, w.b.n); buf_free(&w.b);
    } else if (IS("event-form") || IS("event-drop") || IS("event-says")) { // "UID" DAY ...: what the form, the Delete key and the answers do with the day that begins then. UID "new": there is none yet
        long long at = 0;
        int k = 0;
        sscanf(more, "%lld %n", &at, &k);
        static Occurrence o[2000];
        const bool fresh = str_eq(name, "new");
        const int n = fresh ? 0 : cal_range(at, at + 1, o, COUNT(o));
        const CalEvent *there = NULL;
        for (int i = 0; i < n; i++) if (o[i].start == at && str_eq(event_get(o[i].event)->uid, name)) there = event_get(o[i].event);
        if (!fresh && !there) no("no such day");
        const i64 day = there && event_series(there) && !there->recurrence ? at : 0;
        if (IS("event-says")) buf_fmt(out, "%d", event_answer(there->id, atoi(more + k), NULL)); // STATUS
        else if (IS("event-drop")) { // SCOPE: who hears of it, is it asked
            const i64 of = there->recurrence ? there->recurrence : day;
            const int scope = atoi(more + k), hears = event_delete_hears(there->id, event_series(there) ? scope : 0, event_series(there) ? of : 0);
            const bool series = event_series(there);
            cal_delete_event(there, at);
            buf_fmt(out, "%d %d %d", hears, cal_asking(), series);
        } else { // {"scope":, "title":, "place":, "start":, "minutes":, "rrule":, "add": [], "drop": []}: who hears of it, is it asked, is it a day that stands for itself, UID
            Arena a = {0};
            const Json *j = json_parse(&a, more + k, strlen(more + k));
            CalEvent *e = there ? event_copy(there) : xcalloc(1, sizeof *e);
            if (!there) e->busy = true, e->calendar = cal_default(), e->start = at, e->end = at + 3600; else e->end = at + e->end - e->start, e->start = at;
            const i64 len = json_int(j, "minutes", 0) ? json_int(j, "minutes", 0) * 60 : e->end - e->start;
            if (json_str(j, "title")) set_str(&e->title, json_str(j, "title"));
            if (json_str(j, "place")) set_str(&e->place, json_str(j, "place"));
            if (json_str(j, "rrule")) set_str(&e->rrule, json_str(j, "rrule"));
            e->start = json_int(j, "start", e->start); e->end = e->start + len;
            for (const Json *x = json_get(j, "drop") ? json_get(j, "drop")->child : NULL; x; x = x->next)
                for (int i = e->guests.n; i-- > 0;) if (str_ieq(e->guests.v[i].email, x->str)) { free(e->guests.v[i].name), free(e->guests.v[i].email); vec_del(&e->guests, i); }
            for (const Json *x = json_get(j, "add") ? json_get(j, "add")->child : NULL; x; x = x->next) vec_push(&e->guests, ((Guest){.name = xstrdup(""), .email = xstrdup(x->str)}));
            const int scope = (int)json_int(j, "scope", 0), own = there && there->recurrence;
            event_organise(e);
            const int hears = event_save_hears(e, day ? scope : 0, day);
            cal_save_event(e, at, true);
            buf_fmt(out, "%d %d %d %s", hears, cal_asking(), own, !there && event_get(cal.event) ? event_get(cal.event)->uid : "");
            arena_free(&a);
        }
    } else if (IS("event-last")) { if (event_get(cal.event)) buf_str(out, event_get(cal.event)->uid); // the UID of the one that was made or changed last
    } else if (IS("undo-hears")) { // "back" or "again": who would hear of it, and what it is
        const char *is = NULL;
        const int hears = act_hears(str_eq(name, "back"), &is);
        buf_fmt(out, "%d %s", hears, is ? is : "");
    } else if (IS("letter-says")) { // "ID of the letter on the server" STATUS, or look: as its buttons do. The version of what it says beside the calendar, and whether the organiser is told
        int at = 0;
        for (int i = 0; i < l.n; i++) if (str_eq(email_get(l.v[i])->jid, name)) at = l.v[i];
        CalEvent *e = xcalloc(1, sizeof *e);
        char method[16] = "";
        for (int i = 0; at && !e->uid && i < 300; i++) if (!event_from_email(at, e, method)) settle(.02);
        if (!e->uid) { event_free(e); no("no invitation in it (yet)"); }
        const int version = event_version(e);
        if (str_eq(more, "look")) buf_fmt(out, "%d", version); // what its card goes by, and nothing is pressed
        else if (str_ieq(method, "CANCEL")) event_called_off(e), buf_fmt(out, "%d off", version);
        else buf_fmt(out, "%d %d", version, event_answer_to(e, atoi(more), NULL));
        event_free(e);
    } else if (IS("letter-show")) { // "ID of the letter on the server": opens it in the reader
        int at = 0;
        for (int i = 0; i < l.n; i++) if (str_eq(email_get(l.v[i])->jid, name)) at = l.v[i];
        if (!at) no("no such letter");
        open_thread(email_get(at)->thread);
    } else if (IS("event-answer")) (void)event_answer(event_by(subject, account), atoi(more), "");
    else if (IS("event-take")) { // from the invitation in a letter
        CalEvent *e = xcalloc(1, sizeof *e);
        char method[16];
        if (!v.n || !event_from_email(v.v[v.n - 1], e, method)) { free(e); vec_free(&v); no("no invitation in it (yet)"); }
        buf_fmt(out, "%s %d", method, e->id); // only read: the program puts one into a calendar when it is answered, and not before
        event_free(e);
    } else if (IS("occurrences")) { // "Title" FROM TO
        long long a = 0, b = 0;
        sscanf(more, "%lld %lld", &a, &b);
        static Occurrence o[2000];
        int n = cal_range(a, b, o, COUNT(o));
        buf_ch(out, '[');
        for (int i = 0, k = 0; i < n; i++) if (str_starts(event_get(o[i].event)->title, name)) buf_fmt(out, "%s%lld", k++ ? "," : "", (long long)o[i].start);
        buf_ch(out, ']');
    } else if (IS("contact-new")) { // "Name" EMAIL [ACCOUNT]
        char mail_[100] = "", acc[100] = "";
        sscanf(more, "%99s %99s", mail_, acc);
        Field f = {"home", mail_};
        Contact c = {.name = name, .account = acc[0] ? account_by(acc) : account_at(0)->id};
        c.emails.v = &f; c.emails.n = 1;
        buf_fmt(out, "%d", contact_save(&c));
    } else if (IS("group-new")) { // "Name" EMAIL ACCOUNT: with somebody in it who is made in the same breath
        char mail_[100] = "", acc[100] = "";
        sscanf(more, "%99s %99s", mail_, acc);
        int in = acc[0] ? account_by(acc) : account_at(0)->id;
        Field f = {"home", mail_};
        Contact c = {.name = mail_, .account = in};
        c.emails.v = &f; c.emails.n = 1;
        int who = contact_save(&c);
        Contact g = {.name = name, .account = in, .is_group = true};
        g.members.v = &who; g.members.n = 1;
        contact_save(&g);
    } else if (IS("contact-merge")) { // "NAME" OTHER: as the button does it; NAME stays
        const int ids[2] = {contact_named(name)->id, contact_named(more)->id};
        contacts_merge(ids, 2);
    } else if (IS("contact-in") || IS("contact-out")) contact_set_group(contact_named(name)->id, contact_named(more)->id, IS("contact-in")); // "NAME" GROUP
    else if (IS("contact-phone") || IS("contact-rename") || IS("contact-notes")) { // "NAME" WHAT: one line of the form
        Contact t = *contact_named(name);
        Field f = {"mobile", more};
        if (IS("contact-rename")) t.name = more;
        else if (IS("contact-notes")) t.notes = more;
        else t.phones.v = &f, t.phones.n = 1;
        contact_save(&t);
    } else if (IS("contacts-import")) { if (!contacts_import(name, err)) no(err); // "FILE"
    } else if (IS("contacts-export")) { if (!contacts_export_then(name, book_heard, NULL)) no("another export is still going on");
    } else if (IS("contact-photo") || IS("contact-move")) { // "NAME" FILE, or "none": as if it were chosen in the form. "NAME" ACCOUNT
        const Contact *c = NULL;
        for (int i = 0; i < contact_count(); i++) if (str_eq(contact_at(i)->name, name)) c = contact_at(i);
        if (!c) no("no such contact");
        Contact t = *c;
        if (IS("contact-move")) t.account = account_by(more);
        else {
            Map f = map_file(more);
            Image *im = f.p ? image_decode(f.p, f.n) : NULL;
            if (!im && !str_eq(more, "none")) no("no picture");
            t.photo = im ? photo_cut(im, .5f, .5f, 1, 320, 384) : NULL;
            image_free(im);
            unmap(f);
        }
        contact_save(&t);
        if (t.photo != c->photo && !IS("contact-move")) image_free(t.photo);
    } else if (IS("contact-edit") || IS("contact-delete")) {
        Contact *c = NULL;
        for (int i = 0; i < contact_count(); i++) if (str_eq(contact_at(i)->name, name)) c = contact_at(i);
        if (!c) no("no such contact");
        if (IS("contact-delete")) contact_delete(c->id);
        else { Contact t = *c; t.notes = more; t.birthday = 19910514; contact_save(&t); }
    } else if (IS("export-all")) export_to(name, NULL); // "FOLDER"
    else if (IS("import")) { if (!mail_import(more, one_box(name), err)) no(err); }
    else if (!v.n) no("no such letter");
    else if (IS("seen")) act_flag(v.v, v.n, F_SEEN, on);
    else if (IS("star")) act_flag(v.v, v.n, F_STAR, on);
    else if (IS("pin")) act_flag(v.v, v.n, F_PINNED, on);
    else if (IS("move")) act_move(v.v, v.n, one_box(more));
    else if (IS("copy")) act_copy(v.v, v.n, one_box(more));
    else if (IS("archive")) act_archive(v.v, v.n);
    else if (IS("trash")) act_trash(v.v, v.n);
    else if (IS("junk")) act_junk(v.v, v.n, on);
    else if (IS("mute")) act_mute(v.v, v.n, on);
    else if (IS("label") || IS("unlabel")) { int id = 0; for (int i = 0; i < label_count(); i++) if (str_eq(label_at(i)->name, more)) id = label_at(i)->id; if (!id) no("no such label"); act_label(v.v, v.n, id, IS("label")); }
    else if (IS("snooze")) act_snooze(v.v, v.n, atoi(more) ? time(NULL) + atoi(more) : 0);
    else if (IS("receipt")) act_read_receipt(v.v[0], on);
    else if (IS("export")) { char why[256] = ""; if (!mail_export(v.v, v.n, more, v.n > 1, why)) no(why); } // into this file; it goes on by itself
    else if (IS("unsubscribe")) { receipt[0] = 0; act_unsubscribe(v.v[0], on_unsub, NULL); for (int i = 0; i < 500 && !receipt[0]; i++) settle(.02); buf_str(out, receipt); }
    else if (IS("body")) { mail_want_body(v.v[0]); for (int i = 0; i < 500 && email_get(v.v[0]) && email_get(v.v[0])->body < BODY_READY; i++) settle(.02); const Email *e = email_get(v.v[0]); if (!e || e->body != BODY_READY) no("the body did not come"); JW w = {0}; jw_obj(&w); jw_kstr(&w, "html", e->html ? e->html : ""); jw_kstr(&w, "text", e->text ? e->text : ""); jw_end_obj(&w); buf_add(out, w.b.p, w.b.n); buf_free(&w.b); }
    else no("nobody knows how to do this");
    vec_free(&v);
}

// ── What is being written ───────────────────────────────────────
#include "app/compose.h"
static void dump_writing(JW *w) {
    jw_arr(w);
    for (int i = 0; i < app.composers.n; i++) {
        Composer *c = app.composers.v[i];
        const Email *e = email_get(c->d.draft_email);
        Buf t = {0};
        if (c->dead) continue;
        editor_text(c->ed, &t);
        jw_obj(w);
        jw_kint(w, "num", c->num); jw_kstr(w, "subject", c->subject.p ? c->subject.p : ""); jw_kstr(w, "text", t.p ? t.p : "");
        jw_kint(w, "email", c->d.draft_email); jw_kstr(w, "jid", e ? e->jid : ""); jw_kstr(w, "mark", c->d.mark ? c->d.mark : "");
        jw_kbool(w, "encrypt", c->d.encrypt); jw_kbool(w, "saved", c->saved_once && !c->dirty); jw_kint(w, "files", c->d.files.n); jw_kbool(w, "safe", draft_safe(&c->d));
        jw_kstr(w, "trouble", draft_trouble(&c->d) ? draft_trouble(&c->d) : "");
        jw_kstr(w, "file_error", c->d.files.n && c->d.files.v[0].error ? c->d.files.v[0].error : "");
        jw_key(w, "each"); jw_arr(w);
        for (int k = 0; k < c->d.files.n; k++) { const OutFile *f = &c->d.files.v[k]; jw_str(w, arena_printf(&app.ui->frame, "%s blob %s in %d data %zu progress %g error %.60s", f->name, f->blob ? f->blob : "-", f->blob_in, f->data.n, (double)f->progress, f->error ? f->error : "-")); }
        jw_end_arr(w);
        jw_end_obj(w);
        buf_free(&t);
    }
    jw_end_arr(w);
}
// Everything that the sheet in front shows, as the person sees it: what goes out has to be this
static void put_people(JW *w, const char *key, const Addrs *a) {
    jw_key(w, key); jw_arr(w);
    for (int i = 0; i < a->n; i++) jw_str(w, a->v[i].email);
    jw_end_arr(w);
}
static void dump_sheet(JW *w) {
    Composer *c = NULL;
    for (int i = 0; i < app.composers.n; i++) if (!app.composers.v[i]->dead) c = app.composers.v[i];
    if (!c) no("no letter is open");
    Buf body = {0}, sig = {0};
    editor_text(c->ed, &body), editor_text(c->sig, &sig);
    char *whole = c->quote_gone ? xstrdup("") : c->d.plain ? xstrdup(c->quote_raw) : raw_open(c->quote_raw), *quote = c->d.plain || c->quote_gone ? xstrdup(whole) : to_text(whole);
    if (c->quote && quote_edited(c)) { Buf q = {0}; buf_str(&q, ""), editor_text(c->quote, &q), free(quote), quote = q.p; }
    const Identity *me = letter_nobody(c) ? NULL : letter_identity(c);
    jw_obj(w);
    jw_kstr(w, "from", me ? me->email : ""); jw_kstr(w, "name", me && me->name ? me->name : ""); jw_kint(w, "account", c->d.account);
    put_people(w, "to", &c->d.to); put_people(w, "cc", &c->d.cc); put_people(w, "bcc", &c->d.bcc); put_people(w, "reply", &c->d.reply_to);
    jw_kstr(w, "subject", c->subject.p ? c->subject.p : ""); jw_kstr(w, "body", body.p ? body.p : ""); jw_kstr(w, "sig", sig.p ? sig.p : ""); jw_kstr(w, "quote", quote);
    jw_kbool(w, "plain", c->d.plain); jw_kbool(w, "sign", c->d.sign); jw_kbool(w, "encrypt", c->d.encrypt); jw_kbool(w, "redirect", c->redirect); jw_kbool(w, "whole", c->d.as_attachment);
    jw_kint(w, "priority", c->d.priority); jw_kbool(w, "receipt", c->d.ask_receipt); jw_kstr(w, "error", c->seal_error); jw_kint(w, "answers", c->d.reply_to_email); jw_kint(w, "forwards", c->d.forward_email);
    jw_key(w, "files"); jw_arr(w);
    for (int i = 0; i < c->d.files.n; i++) {
        const OutFile *f = &c->d.files.v[i];
        jw_obj(w); jw_kstr(w, "name", f->name); jw_kstr(w, "type", f->type ? f->type : ""); jw_kstr(w, "cid", f->cid ? f->cid : ""); jw_kint(w, "size", (i64)f->size); jw_kstr(w, "error", f->error ? f->error : ""); jw_end_obj(w);
    }
    jw_end_arr(w);
    jw_key(w, "asks"); jw_arr(w);
    for (int i = 0; c->checking && i < c->problems.n; i++) jw_str(w, c->problems.v[i].title);
    jw_end_arr(w);
    jw_end_obj(w);
    buf_free(&body), buf_free(&sig), free(whole), free(quote);
}
static void draft_now(int email, bool ok, int what, bool beside) {
    (void)what;
    Draft d = {0};
    if (ok && draft_from_email(email, &d)) compose_there(&d, beside);
}

// ── One line at a time ──────────────────────────────────────────
static char *line_now;
static void answer(const char *how, const char *text) { printf("%s%s%s\n", how, text && *text ? " " : "", text ? text : ""); fflush(stdout); }
static void obey(char *line) {
    static Buf out;
    out.n = 0;
    said[0] = 0;
    line_now = line;
    if (setjmp(again)) { answer("bad", said); return; }
    JW w = {0};
    if (str_eq(line, "model") || str_starts(line, "model ")) dump_model(line[5] ? line + 6 : "", &w);
    else if (str_eq(line, "calendar")) dump_calendar(&w);
    else if (str_eq(line, "people")) dump_people(&w);
    else if (str_eq(line, "rules")) dump_rules(&w);
    else if (str_eq(line, "writing")) dump_writing(&w);
    else if (str_eq(line, "sheet")) dump_sheet(&w);
    else if (str_starts(line, "where ")) {
        const char *role = strrchr(line, ' ') + 1;
        char name[256];
        Rect r;
        snprintf(name, sizeof name, "%.*s", (int)(role - line - 7), line + 6);
        settle(.03);
        if (!ui_access_find(to_ui(), name, role, &r)) no("it does not show");
        buf_fmt(&out, "%.0f %.0f %.0f %.0f", r.x, r.y, r.w, r.h);
    }
    else if (str_eq(line, "fields")) {
        int n = 0;
        settle(.03);
        const AccessNode *v = ui_access_nodes(to_ui(), &n);
        jw_obj(&w);
        for (int i = 0; i < n; i++) if (str_eq(v[i].role, "text")) jw_kstr(&w, v[i].name, v[i].value ? v[i].value : "");
        jw_end_obj(&w);
    }
    else if (str_starts(line, "draft ")) { if (!email_get(atoi(line + 6))) no("no such letter"); when_here(atoi(line + 6), 0, draft_now); settle(.3); }
    else if (str_starts(line, "later ")) { // the letter in front goes to the server, to be sent after so many seconds
        Composer *c = NULL;
        for (int i = 0; i < app.composers.n; i++) if (!app.composers.v[i]->dead) c = app.composers.v[i];
        if (!c) no("no letter is open");
        if (c->d.encrypt || c->d.sign) { send_try(c, time(NULL) + atoi(line + 6)); settle(1.5); } // it is finished first
        else {
        compose_save(c);
        c->d.send_at = time(NULL) + atoi(line + 6);
        mail_send(&c->d, 0);
        compose_leave(c, false);
        }
        settle(.3);
    } else if (str_starts(line, "let-be ")) { // it has arrived, says the person
        int id = 0;
        for (int i = 0; i < outbox_count(); i++) if (str_eq(outbox_at(i).subject, line + 7) && outbox_at(i).doubt) id = outbox_at(i).id;
        if (!id) no("it is not in doubt");
        outbox_let_be(id);
        settle(.3);
    } else if (str_starts(line, "take-back ")) { // as the toast does, and the row in Scheduled
        int id = 0;
        for (int i = 0; i < outbox_count(); i++) if (str_eq(outbox_at(i).subject, line + 10)) id = outbox_at(i).id;
        if (!id) no("it does not wait");
        sent_take_back(id);
        settle(.3);
    }
    else if (str_eq(line, "stuck")) { buf_fmt(&out, "%.1f %.1f", stuck_wall * 1e3, stuck_work * 1e3); stuck_wall = stuck_work = 0; }
    else if (str_eq(line, "count")) {
        buf_fmt(&out, "%d %d", everything().n, mail_pending());
        for (int i = 0; i < account_count(); i++) buf_fmt(&out, " %d", account_at(i)->state);
    } else if (str_starts(line, "ids ")) {
        Query q = {.box = SMART_ALL_MAIL, .search = line + 4};
        List l = mail_list(&q);
        jw_obj(&w);
        jw_kbool(&w, "searching", l.searching); jw_kbool(&w, "more", l.more); jw_kint(&w, "n", l.n);
        jw_key(&w, "subjects");
        jw_arr(&w);
        for (int i = 0; i < l.n && i < 500; i++) jw_str(&w, email_get(l.v[i])->subject);
        jw_end_arr(&w);
        jw_end_obj(&w);
    } else if (str_starts(line, "sees ")) { // sees ONE|OTHER ...: waits until one of them shows, and says which
        for (int i = 0; i < 100 * patience() && !out.n; i++) {
            for (const char *p = line + 5, *e; *p && !out.n; p = *e ? e + 1 : e) {
                char name[256];
                Rect r;
                e = strchrnul(p, '|');
                snprintf(name, sizeof name, "%.*s", (int)(e - p), p);
                if (ui_access_find(to_ui(), name, NULL, &r)) buf_str(&out, name);
            }
            if (!out.n) settle(.01);
        }
        if (!out.n) no("none of them shows");
    } else if (str_eq(line, "ears")) { // a screen reader on the bus of DBUS_SESSION_BUS_ADDRESS hears this run, too (tests/app/orca.py)
        if (!bus_start()) no("there is no bus");
        ui_a11y_close(app.ui), ui_a11y_open(app.ui);
        ui_repaint(app.ui);
        for (int i = 0; i < 300 && !ui_access_wanted(app.ui); i++) settle(.01);
    } else if (str_starts(line, "do ")) do_it(line + 3, &out);
    else if (*line && *line != '#') script_command(line);
    if (w.b.n) { answer("ok", w.b.p); buf_free(&w.b); }
    else answer("ok", out.n ? out.p : NULL);
}
static void wake_up(int fd, int revents, void *user) { (void)fd; (void)revents; (void)user; }
void script_run(const char *path) {
    (void)path;
    script_name = "driver";
    settle(.05);
    fcntl(0, F_SETFL, fcntl(0, F_GETFL) | O_NONBLOCK);
    loop_watch(0, POLLIN, wake_up, NULL);
    Buf in = {0};
    answer("ready", NULL);
    while (!app_run.quitting) {
        char *nl = in.n ? memchr(in.p, '\n', in.n) : NULL;
        if (nl) {
            char *line = xstrndup(in.p, (size_t)(nl - in.p));
            buf_drop(&in, (size_t)(nl - in.p) + 1);
            obey(line);
            free(line);
            continue;
        }
        char t[4096];
        ssize_t r = read(0, t, sizeof t);
        if (r == 0) break;
        if (r > 0) { buf_add(&in, t, (size_t)r); continue; }
        loop_step(.5);
    }
    loop_unwatch(0);
    buf_free(&in);
    if (!app_run.quitting) app_quit();
}
