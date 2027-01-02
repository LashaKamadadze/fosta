// uses: base/*.c mail/*.c net/*.c crypto/*.c draw/image*.c sys/box.c sys/box_image.c sys/box_lock.c draw/inflate.c pim/*.c sys/secret.c sys/conn.c sys/wire.c sys/dh.c sys/tpm.c app/settings.c app/tr.c app/tr_ka.c
// Two accounts whose letters, mailboxes, events and contacts have the same ids, as Stalwart
// gives them out: nothing done in one may touch the other. Then events that move from one to
// the other: made there first, deleted here only then; undone; without a server; refused.
#include <pthread.h>
#include "base/json.h"
#include "base/loop.h"
#include "crypto/crypto.h"
#include "mail/jmap.h"
#include "mail/mail.h"
#include <stdatomic.h>
#include <time.h>
#include <unistd.h>

static int bad;
#define CHECK(c) ((c) ? (void)0 : (void)(bad++, printf("  line %d: %s\n", __LINE__, #c), fflush(stdout)))
#define WAIT(c, secs) ({ double end_ = now_s() + (secs); while (!(c) && now_s() < end_) loop_step(0.02); bool ok_ = (c); if (!ok_) { bad++; printf("  line %d: waited %.0f s for %s\n", __LINE__, (double)(secs), #c); fflush(stdout); } ok_; })
void sys_on_keyring(void (*fn)(void *user), void *user) { (void)fn; (void)user; } // no bus here, and no browser
void open_uri(const char *uri, const char *token) { (void)uri; (void)token; }

// ── The server, seen past the engine ────────────────────────────
static Arena A;
static char *run(const char *cmd) {
    Buf b = {0};
    char t[8192];
    FILE *f = popen(cmd, "r");
    for (size_t n; (n = fread(t, 1, sizeof t, f));) buf_add(&b, t, n);
    pclose(f);
    return b.p ? b.p : xstrdup("");
}
static const char *account_id(const char *user) {
    static struct { char user[10], id[20]; } known[4];
    for (int i = 0; i < 4; i++) {
        if (str_eq(known[i].user, user)) return known[i].id;
        if (*known[i].user) continue;
        char cmd[300];
        snprintf(cmd, sizeof cmd, "curl -s -u %s:%s-secret %s/jmap/session", user, user, getenv("URL"));
        char *s = run(cmd);
        snprintf(known[i].user, 10, "%s", user);
        snprintf(known[i].id, 20, "%s", json_str(json_path(json_parse(&A, s, strlen(s)), "primaryAccounts"), "urn:ietf:params:jmap:mail"));
        free(s);
        return known[i].id;
    }
    return "?";
}
static const Json *ask(const char *user, const char *method, const char *args) {
    char path[200], cmd[600];
    Buf b = {0};
    buf_fmt(&b, "{\"using\":[\"urn:ietf:params:jmap:core\",\"urn:ietf:params:jmap:mail\",\"urn:ietf:params:jmap:submission\",\"urn:ietf:params:jmap:calendars\",\"urn:ietf:params:jmap:contacts\"],\"methodCalls\":[[\"%s\",{\"accountId\":\"%s\",%s},\"0\"]]}",
            method, account_id(user), args);
    snprintf(path, sizeof path, "%s/ask.json", getenv("DIR"));
    write_file(path, b.p, b.n, 0600);
    snprintf(cmd, sizeof cmd, "curl -s -u %s:%s-secret -H 'Content-Type: application/json' --data-binary @%s %s/jmap/", user, user, path, getenv("URL"));
    char *s = run(cmd);
    const Json *r = json_path(json_parse(&A, s, strlen(s)), "methodResponses/0/1");
    buf_free(&b);
    free(s);
    return r;
}
static const Json *all_of(const char *user, const char *kind) { // every object of a kind
    char get[40];
    snprintf(get, sizeof get, "%s/get", kind);
    if (!str_eq(kind, "Email")) return json_get(ask(user, get, str_eq(kind, "Mailbox") ? "\"ids\":null,\"properties\":[\"id\",\"name\",\"parentId\"]" : "\"ids\":null"), "list");
    Buf b = {0}, ids = {0};
    json_write(json_get(ask(user, "Email/query", "\"limit\":500"), "ids"), &ids);
    buf_fmt(&b, "\"ids\":%s,\"properties\":[\"id\",\"subject\",\"mailboxIds\",\"keywords\"]", ids.p);
    const Json *r = json_get(ask(user, get, b.p), "list");
    buf_free(&b); buf_free(&ids);
    return r;
}
static const char *const KINDS[] = {"Email", "Mailbox", "CalendarEvent", "ContactCard"};
static int by_text(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }
static char *sorted(const Json *j) { // the server writes the same thing in another order each time
    Buf b = {0};
    if (!j || (j->type != J_OBJ && j->type != J_ARR)) { if (j) json_write(j, &b); else buf_str(&b, "null"); return b.p; }
    Vec(char *) v = {0};
    for (const Json *x = j->child; x; x = x->next) { char *s = sorted(x); Buf one = {0}; buf_fmt(&one, "%s:%s", j->type == J_OBJ ? x->key : "", s); free(s); vec_push(&v, one.p); }
    if (v.n) qsort(v.v, (size_t)v.n, sizeof *v.v, by_text);
    buf_ch(&b, '{');
    for (int i = 0; i < v.n; i++) { buf_fmt(&b, "%s\n", v.v[i]); free(v.v[i]); }
    buf_ch(&b, '}');
    vec_free(&v);
    return b.p;
}
static char *everything(const char *user) {
    Buf b = {0};
    for (int i = 0; i < COUNT(KINDS); i++) { char *s = sorted(all_of(user, KINDS[i])); buf_fmt(&b, "\n%s %s", KINDS[i], s); free(s); }
    return b.p;
}
static int common(const char *kind) { // how many ids name something in both
    const Json *a = all_of("ana", kind), *b = all_of("beka", kind);
    int n = 0;
    for (const Json *x = a ? a->child : NULL; x; x = x->next) for (const Json *y = b ? b->child : NULL; y; y = y->next) n += str_eq(json_str(x, "id"), json_str(y, "id"));
    return n;
}
static int titled(const char *user, const char *kind, const char *key, const char *title, const Json **out) {
    const Json *l = all_of(user, kind);
    int n = 0;
    for (const Json *x = l ? l->child : NULL; x; x = x->next) if (str_eq(json_str(x, key), title)) { n++; if (out) *out = x; }
    return n;
}
#define events(user, title) titled(user, "CalendarEvent", "title", title, NULL)
static void server(const char *what) { char c[400]; snprintf(c, sizeof c, "tests/stalwart/server.sh %s %s", what, getenv("DIR")); CHECK(system(c) == 0); }

// ── The program ─────────────────────────────────────────────────
static int ana, beka;
static bool in_order(int account) { Account *a = account_get(account); return a && a->state == ACC_OK && a->sync >= 1 && mail_pending() == 0; }
static bool calm(void) { return in_order(ana) && in_order(beka); }
static int add(const char *user) {
    char mail[60], secret[60];
    snprintf(mail, sizeof mail, "%s@example.org", user);
    snprintf(secret, sizeof secret, "%s-secret", user);
    return account_add(mail, "", getenv("URLS"), mail, secret, false);
}
static int calendar_of(int account) { for (int i = 0; i < cal_count(); i++) if (cal_at(i)->account == account && !cal_at(i)->readonly) return cal_at(i)->id; return 0; }
static int event_in(int account, const char *title) {
    for (int i = 1; i < 500; i++) { const CalEvent *e = event_get(i); const Calendar *c = e ? cal_get(e->calendar) : NULL; if (c && c->account == account && !e->recurrence && str_eq(e->title, title)) return i; }
    return 0;
}
static int new_event(int account, const char *title) {
    CalEvent e = {.title = (char *)title, .start = 1799000000, .end = 1799003600, .busy = true, .calendar = calendar_of(account)};
    return event_save(&e, 0, 0);
}
static int new_contact(int account, const char *name) { Contact c = {.account = account, .name = (char *)name}; return contact_save(&c); }
static void move_event(int id, int account) {
    CalEvent e = *event_get(id);
    e.calendar = calendar_of(account);
    event_save(&e, 0, 0);
}
static void let(double seconds) { for (double end = now_s() + seconds; now_s() < end;) loop_step(0.02); }

static void apart(void) {
    printf("the same ids in both: what is done in one\n");
    for (int i = 0; i < 4; i++) { char t[20]; snprintf(t, sizeof t, "Of ana %d", i); new_event(ana, t); new_contact(ana, t); box_create(ana, t, 0); snprintf(t, sizeof t, "Of beka %d", i); new_event(beka, t); new_contact(beka, t); box_create(beka, t, 0); }
    WAIT(calm(), 30);
    let(1);
    for (int i = 0; i < COUNT(KINDS); i++) { int n = common(KINDS[i]); printf("        %d ids of a %s name something in both\n", n, KINDS[i]); CHECK(n >= 2); }
    char *before = everything("beka");
    int letters[10], n = 0;
    for (int i = 1; i < 200 && n < 10; i++) if (email_get(i) && email_get(i)->account == ana) letters[n++] = i;
    CHECK(n >= 4);
    act_flag(letters, n, F_STAR, true);
    act_label(letters, n, label_create("Mine", 0), true);
    act_move(letters + 1, 1, event_in(ana, "Of ana 0") ? box_role(ana, ROLE_TRASH)->id : 0);
    act_archive(letters + 2, 1);
    act_trash(letters + 3, 1);
    act_trash(letters + 3, 1); // out of the trash: for good
    WAIT(calm(), 20);
    for (int i = 0; i < box_count(); i++) if (box_at(i)->account == ana && str_eq(box_at(i)->name, "Of ana 1")) { box_rename(box_at(i)->id, "Renamed"); break; }
    for (int i = 0; i < box_count(); i++) if (box_at(i)->account == ana && str_eq(box_at(i)->name, "Of ana 2")) { box_delete(box_at(i)->id); break; }
    CalEvent e = *event_get(event_in(ana, "Of ana 1"));
    e.title = (char *)"Changed";
    event_save(&e, 0, 0);
    event_delete(event_in(ana, "Of ana 2"), 0, 0);
    for (int i = 0; i < contact_count(); i++) if (contact_at(i)->account == ana && str_eq(contact_at(i)->name, "Of ana 1")) { Contact c = *contact_at(i); c.name = (char *)"Changed"; contact_save(&c); break; }
    for (int i = 0; i < contact_count(); i++) if (contact_at(i)->account == ana && str_eq(contact_at(i)->name, "Of ana 2")) { contact_delete(contact_at(i)->id); break; }
    let(14); // what can be taken back goes out only after that time
    WAIT(calm(), 20);
    char *after = everything("beka");
    CHECK(str_eq(before, after));
    if (!str_eq(before, after)) printf("%s\n---%s\n", before, after);
    CHECK(events("ana", "Changed") == 1 && events("ana", "Of ana 2") == 0); // and it was done where it belongs
    free(before); free(after);
}
// ── What is said about a letter that lies in the other account ──
static char *letters_but(const char *user, const char *subject) { // every letter but those
    const Json *l = all_of(user, "Email");
    Json list = {.type = J_ARR}, **tail = &list.child;
    for (const Json *x = l ? l->child : NULL; x; x = x->next) {
        if (subject && str_ifind(json_str(x, "subject"), subject)) continue;
        *tail = arena_alloc(&A, sizeof **tail);
        **tail = *x;
        (*tail)->next = NULL;
        tail = &(*tail)->next;
    }
    return sorted(&list);
}
static Email *letter_in(int account, const char *subject) { for (int i = 1; i < 500; i++) { Email *e = email_get(i); if (e && e->account == account && str_ifind(e->subject, subject)) return e; } return NULL; }
static bool has_keyword(const char *user, const char *subject, const char *kw) { const Json *x = NULL; titled(user, "Email", "subject", subject, &x); return x && json_bool(json_get(x, "keywords"), kw, false); }
static bool lies_in(int account, const char *subject, Role role) { Email *e = letter_in(account, subject); Mailbox *b = box_role(account, role); return e && b && e->boxes.n == 1 && e->boxes.v[0] == b->id; }
static void by_the_other(Draft *d, const char *subject) { // the sender is beka now, and it goes to dato
    d->account = beka;
    free(d->identity);
    d->identity = NULL;
    addrs_free(&d->to); addrs_free(&d->cc);
    vec_push(&d->to, ((Addr){NULL, xstrdup("dato@example.org")}));
    free(d->subject);
    d->subject = xstrdup(subject);
}
#define UNTOUCHED(before, but) ({ char *now_ = letters_but("beka", but); CHECK(str_eq(before, now_)); if (!str_eq(before, now_)) printf("%s\n---\n%s\n", before, now_); free(now_); })
static void answering(void) {
    printf("what is said in one account about a letter of the other\n");
    Email *x = letter_in(ana, "pictures"); // it has files
    if (!x) { CHECK(x); return; }
    const char *jid = x->jid;
    Email *twin = NULL;
    for (int i = 1; i < 500 && !twin; i++) if (email_get(i) && email_get(i)->account == beka && str_eq(email_get(i)->jid, jid)) twin = email_get(i);
    CHECK(twin && !str_eq(twin->subject, x->subject));
    printf("        %s is \"%s\" there and \"%s\" here\n", jid, x->subject, twin ? twin->subject : "");
    int id = x->id;
    mail_want_body(id);
    WAIT(email_get(id)->body == BODY_READY && email_get(id)->files.n, 10);
    char *before = letters_but("beka", "Theirs");

    printf("        answered\n");
    Draft d = {0};
    draft_reply(id, false, NULL, &d);
    by_the_other(&d, "Theirs, answered");
    d.files.n = 0;
    CHECK(mail_send(&d, 0));
    draft_free(&d);
    WAIT(calm() && !outbox_count() && titled("dato", "Email", "subject", "Theirs, answered", NULL) == 1, 20);
    WAIT(has_keyword("ana", email_get(id)->subject, "$answered"), 10); // where it lies
    UNTOUCHED(before, "Theirs");

    printf("        forwarded, with files that lie in the other account\n");
    draft_forward(id, false, &d);
    CHECK(d.files.n);
    by_the_other(&d, "Theirs, forwarded");
    CHECK(mail_send(&d, 0));
    WAIT(outbox_count() == 1 && outbox_at(0).state == 2, 20);
    printf("        %s\n", outbox_count() ? outbox_at(0).error : "");
    CHECK(titled("dato", "Email", "subject", "Theirs, forwarded", NULL) == 0);
    Draft back = {0};
    CHECK(mail_unsend(outbox_at(0).id, &back));
    draft_free(&back);
    for (int i = 0; i < d.files.n; i++) { OutFile *f = &d.files.v[i]; free(f->blob); f->blob = NULL; buf_str(&f->data, "again"); f->size = 5; } // from here instead
    CHECK(mail_send(&d, 0));
    draft_free(&d);
    WAIT(calm() && !outbox_count() && titled("dato", "Email", "subject", "Theirs, forwarded", NULL) == 1, 20);
    WAIT(has_keyword("ana", email_get(id)->subject, "$forwarded"), 10);
    UNTOUCHED(before, "Theirs");

    printf("        forwarded as a file\n");
    draft_forward(id, true, &d);
    by_the_other(&d, "Theirs, whole");
    CHECK(mail_send(&d, 0));
    draft_free(&d);
    WAIT(outbox_count() == 1 && outbox_at(0).state == 2, 20);
    printf("        %s\n", outbox_count() ? outbox_at(0).error : "");
    CHECK(mail_unsend(outbox_at(0).id, &back));
    draft_free(&back);
    WAIT(calm(), 10);
    CHECK(titled("dato", "Email", "subject", "Theirs, whole", NULL) == 0);
    UNTOUCHED(before, "Theirs");

    printf("        sent with a reminder, which comes due\n");
    d = (Draft){.account = ana, .subject = xstrdup("Nobody answers"), .text = xstrdup("x"), .plain = true, .remind_at = (i64)time(NULL) + 6};
    vec_push(&d.to, ((Addr){NULL, xstrdup("dato@example.org")}));
    CHECK(mail_send(&d, 0));
    draft_free(&d);
    WAIT(lies_in(ana, "Nobody answers", ROLE_SENT), 10);
    CHECK(!box_role(ana, ROLE_INBOX) || !lies_in(ana, "Nobody answers", ROLE_INBOX));
    WAIT(letter_in(ana, "Nobody answers") && email_get(letter_in(ana, "Nobody answers")->id)->boxes.n && ({ Email *e = letter_in(ana, "Nobody answers"); bool in = false; for (int i = 0; i < e->boxes.n; i++) in |= e->boxes.v[i] == box_role(ana, ROLE_INBOX)->id; in; }), 20);
    WAIT(calm(), 10);
    UNTOUCHED(before, "Theirs");

    printf("        snoozed until it comes back, muted, spam and back, read, unread, starred, copied\n");
    int star = letter_in(ana, "weekly") ? letter_in(ana, "weekly")->id : 0;
    CHECK(star);
    act_snooze(&star, 1, (i64)time(NULL) + 4);
    WAIT(lies_in(ana, "weekly", ROLE_SNOOZED), 10);
    WAIT(lies_in(ana, "weekly", ROLE_INBOX), 15);
    act_mute(&star, 1, true); act_mute(&star, 1, false);
    act_junk(&star, 1, true);
    WAIT(calm(), 10);
    act_junk(&star, 1, false);
    act_flag(&star, 1, F_SEEN, true); act_flag(&star, 1, F_SEEN, false); act_flag(&star, 1, F_IMPORTANT, true);
    act_read_receipt(star, false);
    let(1);
    WAIT(calm() && lies_in(ana, "weekly", ROLE_INBOX), 10);
    UNTOUCHED(before, "Theirs");

    printf("        by a rule for all accounts\n");
    Rule r = {.name = (char *)"Into a box of ana", .on = true};
    vec_push(&r.ifs, ((RuleIf){.field = RF_SUBJECT, .op = RO_CONTAINS, .value = (char *)"weekly"}));
    vec_push(&r.thens, ((RuleThen){.action = RA_MOVE, .box = box_role(ana, ROLE_SENT)->id}));
    int rule = rule_save(&r);
    rule_run(rule);
    WAIT(calm() && lies_in(ana, "weekly", ROLE_SENT) && lies_in(beka, "weekly", ROLE_INBOX), 10);
    UNTOUCHED(before, "Theirs");
    char what[200];
    act_undo(what, sizeof what);
    WAIT(calm() && lies_in(ana, "weekly", ROLE_INBOX), 10);
    r.id = rule;
    r.thens.v[0] = (RuleThen){.action = RA_TRASH};
    rule_save(&r);
    rule_run(rule);
    WAIT(lies_in(ana, "weekly", ROLE_TRASH) && lies_in(beka, "weekly", ROLE_TRASH), 10); // each into its own
    let(1);
    WAIT(calm(), 15);
    free(before);
    before = letters_but("beka", "weekly");
    const Json *t = NULL;
    titled("beka", "Email", "subject", "The weekly letter", &t);
    CHECK(json_get(t, "mailboxIds") && json_bool(json_get(t, "mailboxIds"), box_role(beka, ROLE_TRASH)->jid, false));
    act_undo(what, sizeof what);
    rule_delete(rule);
    WAIT(calm() && lies_in(ana, "weekly", ROLE_INBOX) && lies_in(beka, "weekly", ROLE_INBOX), 15);
    vec_free(&r.ifs); vec_free(&r.thens);
    UNTOUCHED(before, "weekly");
    free(before);
}
static void drafts(void) {
    printf("a draft that changes its sender, at any moment of its way\n");
    char *mine = everything("beka");
    for (int ms = 0; ms <= 1800; ms += 200) {
        Draft d = {.account = ana, .rev = 1, .subject = xstrdup("Changes hands"), .html = xstrdup("<p>of ana</p>")};
        draft_save(&d);
        let(ms / 1e3);
        d.account = beka;
        draft_save(&d);
        mail_letter_kept(d.letter, d.rev); // as the window says it once the letter is on the disk: until then the version of ana stays
        WAIT(calm() && titled("beka", "Email", "subject", "Changes hands", NULL) == 1, 15);
        CHECK(titled("ana", "Email", "subject", "Changes hands", NULL) == 0 || (printf("        after %d ms\n", ms), false));
        d.rev++;
        draft_take_back(&d); // Encrypt is switched on
        if (!ms) { let(2); CHECK(titled("beka", "Email", "subject", "Changes hands", NULL) == 1); } // it may be all that there is of this letter, until the window has the sealed one on the disk
        mail_letter_kept(d.letter, d.rev);
        WAIT(calm() && titled("beka", "Email", "subject", "Changes hands", NULL) == 0, 15);
        draft_free(&d);
    }
    char *now = everything("beka");
    CHECK(str_eq(mine, now));
    free(mine); free(now);
}
static void moves(void) {
    printf("an event moves to the other account\n");
    char args[900];
    // What Fosta does not show has to come along: a changed day, and a property it has never heard of
    const Json *made = json_path(ask("ana", "Calendar/get", "\"ids\":null"), "list/0");
    snprintf(args, sizeof args, "\"create\":{\"x\":{\"@type\":\"Event\",\"calendarIds\":{\"%s\":true},\"uid\":\"mover-1\",\"title\":\"Mover\",\"start\":\"2031-03-03T10:00:00\",\"timeZone\":\"Asia/Tbilisi\",\"duration\":\"PT1H\","
             "\"color\":\"teal\",\"recurrenceRule\":{\"@type\":\"RecurrenceRule\",\"frequency\":\"weekly\",\"count\":5},\"recurrenceOverrides\":{\"2031-03-10T10:00:00\":{\"title\":\"Mover, other room\"},\"2031-03-17T10:00:00\":{\"excluded\":true}}}}", json_str(made, "id"));
    made = json_path(ask("ana", "CalendarEvent/set", args), "created/x");
    if (!made) { // the edition with a list of rules
        const char *r = str_ifind(args, "\"recurrenceRule\":{");
        char more[900];
        snprintf(more, sizeof more, "%.*s\"recurrenceRules\":[{\"@type\":\"RecurrenceRule\",\"frequency\":\"weekly\",\"count\":5}]%s", (int)(r - args), args, strstr(r, ",\"recurrenceOverrides\""));
        made = json_path(ask("ana", "CalendarEvent/set", more), "created/x");
    }
    CHECK(made);
    mail_sync_now();
    WAIT(event_in(ana, "Mover"), 15);
    char *twins = everything("beka");
    int id = event_in(ana, "Mover");
    if (!id) return;
    move_event(id, beka);
    WAIT(calm() && events("beka", "Mover") == 1 && events("ana", "Mover") == 0, 15);
    const Json *there = NULL;
    titled("beka", "CalendarEvent", "title", "Mover", &there);
    const Json *o = json_get(there, "recurrenceOverrides");
    CHECK(str_eq(json_str(there, "uid"), "mover-1") && str_eq(json_str(there, "color"), "teal") && o && o->len == 2);
    CHECK(json_path(there, "recurrenceOverrides/2031-03-10T10:00:00") && str_eq(json_str(json_path(there, "recurrenceOverrides/2031-03-10T10:00:00"), "title"), "Mover, other room"));
    CHECK(event_in(beka, "Mover") == id && !event_in(ana, "Mover"));
    printf("        and back, by undo; and again, by redo\n");
    char what[200];
    CHECK(act_undo(what, sizeof what));
    WAIT(calm() && events("ana", "Mover") == 1 && events("beka", "Mover") == 0, 15);
    there = NULL;
    titled("ana", "CalendarEvent", "title", "Mover", &there);
    CHECK(there && json_get(there, "recurrenceOverrides") && json_get(there, "recurrenceOverrides")->len == 2 && str_eq(json_str(there, "color"), "teal"));
    char *now = everything("beka");
    CHECK(str_eq(twins, now)); // nothing of beka's own was touched
    free(now);
    CHECK(act_redo(what, sizeof what));
    WAIT(calm() && events("beka", "Mover") == 1 && events("ana", "Mover") == 0, 15);
    CHECK(act_undo(what, sizeof what)); // before anybody has answered
    WAIT(calm() && events("ana", "Mover") == 1 && events("beka", "Mover") == 0, 15);
    CHECK(act_redo(what, sizeof what) && act_undo(what, sizeof what) && act_redo(what, sizeof what) && act_undo(what, sizeof what));
    WAIT(calm() && events("ana", "Mover") == 1 && events("beka", "Mover") == 0, 20);
    free(twins);

    printf("        without a server: moved, and moved and taken back\n");
    int stays = new_event(ana, "Stays"), goes = new_event(ana, "Goes");
    WAIT(calm() && events("ana", "Stays") == 1 && events("ana", "Goes") == 1, 15);
    let(1);
    const Json *first = NULL;
    titled("ana", "CalendarEvent", "title", "Stays", &first);
    server("stop");
    WAIT(account_get(ana)->state != ACC_OK && account_get(beka)->state != ACC_OK, 30);
    move_event(goes, beka);
    move_event(stays, beka);
    CHECK(event_in(beka, "Stays") && event_in(beka, "Goes") && !event_in(ana, "Stays"));
    CHECK(act_undo(what, sizeof what));
    CHECK(event_in(ana, "Stays") && !event_in(beka, "Stays"));
    mail_shutdown(); // and closed meanwhile
    mail_init(false);
    WAIT(event_in(beka, "Goes") && event_in(ana, "Stays"), 10);
    CHECK(!event_in(ana, "Goes") && !event_in(beka, "Stays"));
    server("start");
    mail_sync_now();
    WAIT(calm() && events("beka", "Goes") == 1 && events("ana", "Goes") == 0, 60);
    const Json *still = NULL;
    CHECK(titled("ana", "CalendarEvent", "title", "Stays", &still) == 1 && events("beka", "Stays") == 0 && still && first && str_eq(json_str(still, "id"), json_str(first, "id"))); // never left

    printf("        where it is refused: the old one stays, and it is said\n");
    int readonly = 0;
    snprintf(args, sizeof args, "\"update\":{\"%s\":{\"shareWith/%s\":{\"mayReadItems\":true,\"mayReadFreeBusy\":true}}}", json_str(json_path(ask("dato", "Calendar/get", "\"ids\":null"), "list/0"), "id"), account_id("ana"));
    ask("dato", "Calendar/set", args);
    for (double end = now_s() + 30, next = 0; now_s() < end && !readonly; loop_step(0.05)) {
        if (now_s() > next) mail_sync_now(), next = now_s() + 3;
        for (int i = 0; i < cal_count(); i++) if (cal_at(i)->account != ana && cal_at(i)->account != beka) readonly = cal_at(i)->id;
    }
    CHECK(readonly);
    if (!readonly) return;
    WAIT(calm(), 15);
    goes = event_in(ana, "Mover");
    CalEvent e = *event_get(goes);
    e.calendar = readonly;
    event_save(&e, 0, 0);
    WAIT(mail_pending() == 0 && event_in(ana, "Mover"), 40);
    CHECK(event_in(ana, "Mover") == goes && events("ana", "Mover") == 1);
    int of_it = 0;
    for (int i = 1; i < 500; i++) of_it += event_get(i) && str_eq(event_get(i)->uid, "mover-1");
    CHECK(of_it == 2); // it and its changed day, once each
    bool told = false;
    for (int i = 0; i < account_count(); i++) if (account_at(i)->error) { told = true; printf("        %s\n", account_at(i)->error); }
    CHECK(told && !strstr(account_get(cal_get(readonly) ? cal_get(readonly)->account : ana)->error ? account_get(cal_get(readonly)->account)->error : "", "could not be changed either")); // the reason, not what followed from it
}
// Files that lie in the object itself: this server knows no others (it refuses blobId in a contact, and drops it from an
// event without a word; test_jmap.c has a server that knows them)
static const char *asked; // whose account that is, for files that lie on the server
static bool same_file(const Json *of, const char *path, const char *key, const char *want, size_t n) {
    const char *uri = json_str(json_path(of, path), key), *b64 = uri ? strstr(uri, ";base64,") : NULL, *blob = json_str(json_path(of, path), "blobId");
    Buf b = {0};
    if (blob) { // 1.x keeps them as blobs
        char cmd[900], file[200];
        snprintf(file, sizeof file, "%s/blob", getenv("DIR"));
        snprintf(cmd, sizeof cmd, "curl -s -o %s -u %s:%s-secret '%s/jmap/download/%s/%.300s/x?accept=application/octet-stream'", file, asked, asked, getenv("URL"), account_id(asked), blob);
        if (system(cmd) == 0) read_file(file, &b);
    }
    bool same = (blob || (b64 && base64_decode(b64 + 8, strlen(b64 + 8), &b))) && b.n == n && !memcmp(b.p, want, n);
    buf_free(&b);
    return same;
}
static void files(void) {
    printf("files of an event and the picture of a contact move along\n");
    static char agenda[30000], day[5000], photo[20000];
    for (size_t i = 0; i < sizeof agenda; i++) agenda[i] = (char)(i * 7 + i / 251);
    for (size_t i = 0; i < sizeof day; i++) day[i] = (char)(i * 13 + 5);
    for (size_t i = 0; i < sizeof photo; i++) photo[i] = (char)(i * 31 + i / 97);
    Buf a = {0}, d = {0}, p = {0}, args = {0};
    base64_encode(agenda, sizeof agenda, false, &a); base64_encode(day, sizeof day, false, &d); base64_encode(photo, sizeof photo, false, &p);
    buf_fmt(&args, "\"create\":{\"x\":{\"@type\":\"Event\",\"calendarIds\":{\"%s\":true},\"uid\":\"files-1\",\"title\":\"With files\",\"start\":\"2031-05-05T10:00:00\",\"timeZone\":\"Asia/Tbilisi\",\"duration\":\"PT1H\","
            "\"recurrenceRule\":{\"@type\":\"RecurrenceRule\",\"frequency\":\"weekly\",\"count\":4},\"links\":{\"a\":{\"@type\":\"Link\",\"href\":\"data:application/pdf;base64,%s\",\"title\":\"agenda.pdf\",\"rel\":\"enclosure\"},\"w\":{\"@type\":\"Link\",\"href\":\"https://example.org/x\"}},"
            "\"recurrenceOverrides\":{\"2031-05-12T10:00:00\":{\"title\":\"With files, elsewhere\",\"links\":{\"c\":{\"@type\":\"Link\",\"href\":\"data:text/plain;base64,%s\"}}}}}}",
            json_str(json_path(ask("ana", "Calendar/get", "\"ids\":null"), "list/0"), "id"), a.p, d.p);
    CHECK(json_path(ask("ana", "CalendarEvent/set", args.p), "created/x"));
    args.n = 0;
    buf_fmt(&args, "\"create\":{\"x\":{\"@type\":\"Card\",\"version\":\"1.0\",\"uid\":\"photo-1\",\"addressBookIds\":{\"%s\":true},\"name\":{\"full\":\"With a picture\"},\"media\":{\"p\":{\"@type\":\"Media\",\"kind\":\"photo\",\"mediaType\":\"image/png\",\"uri\":\"data:image/png;base64,%s\"}}}}",
            json_str(json_path(ask("ana", "AddressBook/get", "\"ids\":null"), "list/0"), "id"), p.p);
    CHECK(json_path(ask("ana", "ContactCard/set", args.p), "created/x"));
    mail_sync_now();
    int person = 0;
    WAIT(event_in(ana, "With files"), 15);
    for (double end = now_s() + 15; now_s() < end && !person; loop_step(0.02)) for (int i = 0; i < contact_count(); i++) if (str_eq(contact_at(i)->name, "With a picture")) person = contact_at(i)->id;
    CHECK(person);
    if (!person || !event_in(ana, "With files")) return;
    int id = event_in(ana, "With files");
    char what[200];
    for (int back = 0; back < 3; back++) { // there; back by undo; and there an hour later, with its days
        const char *to = back == 1 ? "ana" : "beka", *from = back == 1 ? "beka" : "ana", *when = back == 2 ? "2031-05-12T11:00:00" : "2031-05-12T10:00:00";
        if (back == 1) CHECK(act_undo(what, sizeof what) && act_undo(what, sizeof what));
        else {
            Contact c = *contact_get(person);
            c.account = beka;
            contact_save(&c);
            CalEvent e = *event_get(id);
            e.calendar = calendar_of(beka);
            if (back == 2) e.start += 3600, e.end += 3600;
            event_save(&e, 0, 0);
        }
        asked = to;
        WAIT(calm() && events(to, "With files") == 1 && events(from, "With files") == 0, 30);
        for (int i = 0; i < account_count(); i++) if (account_at(i)->error) printf("        %d: %s\n", i, account_at(i)->error);
        WAIT(titled(to, "ContactCard", "uid", "photo-1", NULL) == 1 && titled(from, "ContactCard", "uid", "photo-1", NULL) == 0, 15);
        const Json *e = NULL, *c = NULL;
        titled(to, "CalendarEvent", "title", "With files", &e);
        titled(to, "ContactCard", "uid", "photo-1", &c);
        CHECK(same_file(e, "links/a", "href", agenda, sizeof agenda) && str_eq(json_str(json_path(e, "links/a"), "title"), "agenda.pdf") && str_eq(json_str(json_path(e, "links/w"), "href"), "https://example.org/x"));
        const Json *days = json_get(e, "recurrenceOverrides"), *on = json_get(days, when);
        const Json *file = json_get(on, "links") ? json_get(on, "links")->child : NULL; // in "links", or in 1.x as "links/c"
        for (const Json *x = on ? on->child : NULL; x && !file; x = x->next) if (str_starts(x->key, "links/") && x->type == J_OBJ) file = x;
        Json one = file ? *file : (Json){.type = J_NULL};
        one.next = NULL;
        one.key = (char *)"it";
        CHECK(days && days->len == 1 && on && str_eq(json_str(on, "title"), "With files, elsewhere") && same_file(&(Json){.type = J_OBJ, .child = &one}, "it", "href", day, sizeof day) || ({ Buf is_ = {0}; json_write(days, &is_); printf("        way %d, its days: %.600s\n", back, is_.p ? is_.p : "none"); buf_free(&is_); false; }));
        CHECK(same_file(c, "media/p", "uri", photo, sizeof photo));
    }
    buf_free(&a); buf_free(&d); buf_free(&p); buf_free(&args);
}
static void contacts(void) {
    printf("a contact moves to the other account, and back\n");
    char *twins = everything("beka");
    int id = 0;
    for (int i = 0; i < contact_count(); i++) if (contact_at(i)->account == ana && str_eq(contact_at(i)->name, "Of ana 3")) id = contact_at(i)->id;
    CHECK(id);
    if (!id) return;
    const Json *was = NULL, *now = NULL;
    char uid[100] = "";
    for (const Json *x = all_of("ana", "ContactCard")->child; x; x = x->next) if (str_eq(json_str(json_get(x, "name"), "full"), "Of ana 3")) was = x;
    snprintf(uid, sizeof uid, "%s", json_str(was, "uid"));
    Contact c = *contact_get(id);
    c.account = beka;
    contact_save(&c);
    WAIT(calm() && titled("beka", "ContactCard", "uid", uid, &now) == 1 && titled("ana", "ContactCard", "uid", uid, NULL) == 0, 15);
    CHECK(str_eq(json_str(json_get(now, "name"), "full"), "Of ana 3"));
    char what[200];
    CHECK(act_undo(what, sizeof what));
    WAIT(calm() && titled("ana", "ContactCard", "uid", uid, NULL) == 1 && titled("beka", "ContactCard", "uid", uid, NULL) == 0, 15);
    char *after = everything("beka");
    CHECK(str_eq(twins, after));
    free(twins); free(after);
}
// ── A calendar for somebody else ────────────────────────────────
static struct { int calls, n; char err[300]; struct { Principal *who; char name[60], email[60]; int may; } s[5]; Principal *found; } told;
static void on_shares(const Shares *all, const char *err, void *user) {
    const Share *s = all ? all->v : NULL;
    const int n = all ? all->n : 0;
    CHECK(user == &told && (s != NULL || !n));
    told.calls++;
    told.n = n;
    snprintf(told.err, sizeof told.err, "%s", err ? err : "");
    principal_drop(told.found);
    told.found = all && all->found && all->n == 1 ? principal_hold(all->v[0].who) : NULL;
    for (int i = 0; i < 5; i++) {
        principal_drop(told.s[i].who);
        told.s[i].who = i < n ? principal_hold(s[i].who) : NULL;
        const char *name = principal_name(told.s[i].who), *email = principal_address(told.s[i].who);
        snprintf(told.s[i].name, 60, "%s", name ? name : ""); snprintf(told.s[i].email, 60, "%s", email ? email : ""); told.s[i].may = i < n ? s[i].may : -1;
    }
}
static bool share_by(int cal, const Principal *who, int may, double end) { // NULL: only who it is now
    int before = told.calls;
    if (who) share_give(SHARE_CALENDAR, cal, who, may, on_shares, &told); else share_list(SHARE_CALENDAR, cal, on_shares, &told);
    return WAIT(told.calls == before + 1, MAX(end - now_s(), 0)) && !*told.err;
}
static bool share_to(int cal, const Principal *who, int may) { return share_by(cal, who, may, now_s() + 20); }
static bool share(int cal, const char *address, int may) { // both questions together have the time that the one had
    const double end = now_s() + 20;
    int before = told.calls;
    share_find(SHARE_CALENDAR, cal, address, on_shares, &told);
    if (!WAIT(told.calls == before + 1, 20) || !told.found) return false;
    CHECK(principal_now(told.found) && str_ieq(principal_address(told.found), address));
    Principal *who = principal_hold(told.found);
    const bool yes = share_by(cal, who, may, end);
    principal_drop(who);
    return yes;
}
static Principal *who_is(const char *email) { for (int i = 0; i < told.n && i < 5; i++) if (str_eq(told.s[i].email, email)) return principal_hold(told.s[i].who); return NULL; }
static void id_out(const Principal *p, char out[40]) { JW w = {0}; principal_ask(p, &w); snprintf(out, 40, "%.*s", (int)strlen(w.b.p) - 2, w.b.p + 1); buf_free(&w.b); }
static int may_of(const char *email) { for (int i = 0; i < told.n; i++) if (str_eq(told.s[i].email, email)) return told.s[i].may; return -1; }
static int beside(void) { for (int i = 0; i < account_count(); i++) if (account_at(i)->parent == beka) return account_at(i)->id; return 0; }
static const Calendar *of_ana(void) { for (int i = 0; beside() && i < cal_count(); i++) if (cal_at(i)->account == beside()) return cal_at(i); return NULL; }
static int box_named(int account, const char *name) { for (int i = 0; i < box_count(); i++) if (box_at(i)->account == account && str_eq(box_at(i)->name, name)) return box_at(i)->id; return 0; }
static char both_out[300];
static const char *both_get(const char *id) { static char s[200]; snprintf(s, sizeof s, "\"ids\":[\"%s\"],\"properties\":[\"shareWith\"]", id); return s; }
static const char *both_gone(const char *id) { static char s[200]; snprintf(s, sizeof s, "\"destroy\":[\"%s\"]", id); return s; }
static void *box_out(void *args) { bool *yes = args; const Json *is = json_get(ask("ana", "Mailbox/set", both_out), "updated"); *yes = is && is->child; return NULL; }
static void *taken_out(void *args) { for (int i = 0; i < 20; i++) { const Json *is = json_get(ask("ana", "Calendar/set", args), "updated"); if (is && is->child) break; } return NULL; } // until the server says yes: of two changes at one moment Stalwart 0.15 refuses one // while the main thread asks nothing
static void sharing(void) {
    extern atomic_int jmap_poll;
    printf("a calendar is shared, and no longer\n");
    jmap_poll = 2; // Stalwart 0.15 does not push for shared accounts
    WAIT(calm(), 30);
    int cal = calendar_of(ana);
    CHECK(may_share(SHARE_CALENDAR, cal));
    CHECK(share_to(cal, NULL, 0) && told.n == 0);
    new_event(ana, "For both");
    CHECK(share(cal, "BEKA@example.org", SHARE_READ) && told.n == 1 && may_of("beka@example.org") == SHARE_READ && str_eq(told.s[0].name, "Beka Test"));
    Principal *her = who_is("beka@example.org");
    char beka_id[40];
    id_out(her, beka_id);
    WAIT(of_ana() && event_in(beside(), "For both"), 60);
    CHECK(of_ana() && of_ana()->readonly && !may_share(SHARE_CALENDAR, of_ana()->id));
    // Somebody the server does not know: nobody else gets it instead
    CHECK(!share(cal, "nobody@example.org", SHARE_WRITE) && strstr(told.err, "nobody@example.org"));
    CHECK(!share(cal, "ana@example.org", SHARE_READ) && *told.err);
    CHECK(share_to(cal, NULL, 0) && told.n == 1 && may_of("beka@example.org") == SHARE_READ);
    CHECK(share(cal, "dato@example.org", SHARE_BUSY) && told.n == 2 && may_of("dato@example.org") == SHARE_BUSY && may_of("beka@example.org") == SHARE_READ);
    // To change it, too
    CHECK(share_to(cal, her, SHARE_WRITE) && told.n == 2 && may_of("beka@example.org") == SHARE_WRITE);
    WAIT(of_ana() && !of_ana()->readonly, 60);
    if (of_ana()) new_event(beside(), "From beka");
    WAIT(events("ana", "From beka") == 1 && event_in(ana, "From beka"), 30);
    CHECK(!of_ana() || !may_share(SHARE_CALENDAR, of_ana()->id));
    // Somebody is taken out by another program in the very moment in which we change another one: he stays out (validation 1)
    char dato_id[40];
    CHECK(share_to(cal, NULL, 0));
    Principal *him = who_is("dato@example.org");
    CHECK(him);
    id_out(him, dato_id);
    char on_[300], off_[300], home_[60];
    snprintf(home_, sizeof home_, "%s", cal_get(cal)->jid);
    snprintf(on_, sizeof on_, "\"update\":{\"%s\":{\"shareWith/%s\":{\"mayReadItems\":true}}}", home_, dato_id);
    snprintf(off_, sizeof off_, "\"update\":{\"%s\":{\"shareWith/%s\":null}}", home_, dato_id);
    int came_back = 0;
    enum { ROUNDS = 150 };
    for (int i = 0; i < ROUNDS; i++) { // it takes the other program some 10 ms to begin: so ours starts a little later each time
        pthread_t other;
        ask("ana", "Calendar/set", on_);
        const int before = told.calls;
        CHECK(!pthread_create(&other, NULL, taken_out, off_));
        usleep((useconds_t)(i % 50) * 500);
        share_give(SHARE_CALENDAR, cal, her, i % 2 ? SHARE_READ : SHARE_WRITE, on_shares, &told);
        WAIT(told.calls == before + 1, 20);
        pthread_join(other, NULL);
        const Json *with = json_path(ask("ana", "Calendar/get", "\"ids\":null,\"properties\":[\"shareWith\"]"), "list/0/shareWith");
        came_back += json_get(with, dato_id) != NULL;
        CHECK(json_get(with, beka_id));
    }
    CHECK(!came_back || (printf("        %d of %d times he was let in again\n", came_back, ROUNDS), false));
    // And the very one whom we change is taken out in that moment, by another program: with both told that it was done he is out, or ours came first. A mailbox, as there both servers heed in which
    // state it was seen; Stalwart 0.15 does not for calendars and contacts, and nobody can close that from here
    {
        const Json *made = json_path(ask("ana", "Mailbox/set", "\"create\":{\"q\":{\"name\":\"Both sides\"}}"), "created/q");
        char box_id[40], give_[300];
        snprintf(box_id, sizeof box_id, "%s", json_str(made, "id") ? json_str(made, "id") : "");
        WAIT(box_named(ana, "Both sides"), 30);
        const int box = box_named(ana, "Both sides");
        snprintf(give_, sizeof give_, "\"update\":{\"%s\":{\"shareWith/%s\":{\"mayReadItems\":true}}}", box_id, beka_id);
        snprintf(both_out, sizeof both_out, "\"update\":{\"%s\":{\"shareWith/%s\":null}}", box_id, beka_id);
        int wrong_ = 0, out_ = 0;
        for (int i = 0; i < 60 && box; i++) {
            pthread_t other;
            bool yes = false;
            ask("ana", "Mailbox/set", give_);
            const int before = told.calls;
            CHECK(!pthread_create(&other, NULL, box_out, &yes));
            usleep((useconds_t)(i % 30) * 700);
            share_give(SHARE_BOX, box, her, (i % 2 ? SHARE_READ : SHARE_WRITE) | SHARE_THERE, on_shares, &told);
            WAIT(told.calls == before + 1, 20);
            pthread_join(other, NULL);
            const bool in = json_get(json_path(ask("ana", "Mailbox/get", both_get(box_id)), "list/0/shareWith"), beka_id);
            wrong_ += yes && in, out_ += yes && !in;
        }
        // Our order says for which state it holds (share_put), and test_jmap has a server that heeds that to the letter. Stalwart looks at the state and writes in two steps, and on a busy machine another order gets in
        // between: 1 to 3 of 60 on GitHub, none here. More than that, and it would be ours
        CHECK((box && wrong_ <= 5 && out_ >= 40) || (printf("        taken out and in again: %d, out: %d\n", wrong_, out_), false));
        ask("ana", "Mailbox/set", both_gone(box_id));
    }
    ask("ana", "Calendar/set", on_); // as it was
    CHECK(share_to(cal, her, SHARE_WRITE) && told.n == 2);
    // And taken back
    CHECK(share_to(cal, her, SHARE_NONE) && told.n == 1 && may_of("beka@example.org") == -1);
    WAIT(!of_ana(), 60);
    CHECK(!event_in(beka, "For both") && calendar_of(beka) && events("ana", "For both") == 1);
    CHECK(share_to(cal, him, SHARE_NONE) && told.n == 0);
    const Json *left = json_path(ask("ana", "Calendar/get", "\"ids\":null,\"properties\":[\"shareWith\"]"), "list/0/shareWith");
    CHECK(!left || !left->len);
    server("stop");
    CHECK(!share(cal, "beka@example.org", SHARE_READ) && *told.err);
    server("start");
    WAIT(calm(), 60);
    // It may only now notice that the server was gone; then it says so, and nothing of keeping it for later
    double until = now_s() + 60;
    bool same = false;
    while (!same && now_s() < until) {
        same = share_to(cal, NULL, 0) || !strstr(told.err, "no connection");
        if (!same) let(1);
    }
    CHECK((!*told.err && told.n == 0) || (printf("        %d people, %s\n", told.n, told.err), false)); // and it was not done later behind one's back
    jmap_poll = 60;
}

int main(void) {
    loop_init();
    mail_init(false);
    static const char *const FILES[] = {"list", "html", "invite", "reply", "signed"};
    for (int i = 0; i < COUNT(FILES); i++) for (int k = 0; k < 2; k++) {
        char c[200];
        snprintf(c, sizeof c, "tests/stalwart/deliver.sh %s@example.org tests/stalwart/mail/%s.eml", k ? "beka" : "ana", FILES[k ? COUNT(FILES) - 1 - i : i]); // so that one id names another letter
        CHECK(system(c) == 0);
    }
    ana = add("ana"); beka = add("beka");
    WAIT(calm() && calendar_of(ana) && calendar_of(beka), 30);
    let(1);
    if (getenv("ONLY_FILES")) { files(); return bad != 0; }
    if (!getenv("ONLY_SHARING")) { answering(); apart(); drafts(); contacts(); files(); moves(); }
    sharing();
    mail_shutdown();
    loop_step(0);
    arena_free(&A);
    printf(bad ? "%d wrong\n" : "twins: good\n", bad);
    return bad != 0;
}
