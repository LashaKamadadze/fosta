// uses: base/base.c base/json.c base/loop.c mail/jmap.c mail/jmap_net.c mail/principal.c mail/jmap_auth.c mail/jmap_sync.c mail/jmap_ops.c mail/jmap_bring.c mail/jmap_send.c pim/mime.c pim/mime_head.c pim/mime_write.c mail/jmap_blob.c mail/jmap_search.c mail/jmap_map.c mail/draft_json.c mail/parts.c mail/store.c net/*.c crypto/*.c draw/image*.c sys/box.c sys/box_image.c sys/box_lock.c draw/inflate.c pim/zone.c pim/ics*.c pim/charset.c pim/mime_code.c mail/plain.c
// The engine against a real server, started by run.sh. What the engine did is
// looked up on the server with curl, not with the engine's own code.
#include "../some_events.h"
#include "draw/image.h"
#include "../engine_model.h"
#include <math.h>
#include <signal.h>
#include <sys/wait.h>

int contact_count(void) { return M.contacts.n; }
Contact *contact_at(int i) { return M.contacts.v[i]; }
bool secret_unlocked(void) { return !secrets_shut && !atomic_load(&secrets_wait); }
void sys_on_keyring(void (*fn)(void *user), void *user) { (void)fn; (void)user; }
static char opened[2600];
void open_uri(const char *uri, const char *token) { (void)token; snprintf(opened, sizeof opened, "%s", uri); }

static const char *URL, *URLS, *DIR_;
static double started;
static void title(const char *s) { printf("%6.2f  %s\n", now_s() - started, s); fflush(stdout); }

// ── The server, seen past the engine ────────────────────────────
static Arena A;
static const char *account_id(const char *user) {
    char cmd[400], out[4096];
    snprintf(cmd, sizeof cmd, "curl -s -u %s:%s-secret %s/jmap/session", user, user, URL);
    FILE *f = popen(cmd, "r");
    size_t n = fread(out, 1, sizeof out, f);
    Buf b = {0};
    buf_add(&b, out, n);
    while ((n = fread(out, 1, sizeof out, f))) buf_add(&b, out, n);
    pclose(f);
    const char *id = json_str(json_path(json_parse(&A, b.p, b.n), "primaryAccounts"), "urn:ietf:params:jmap:mail");
    buf_free(&b);
    return id ? id : "?";
}
static const Json *ask(const char *user, const char *method, const char *args) { // args: JSON without the braces
    char path[100], cmd[500];
    Buf b = {0}, out = {0};
    buf_fmt(&b, "{\"using\":[\"urn:ietf:params:jmap:core\",\"urn:ietf:params:jmap:mail\",\"urn:ietf:params:jmap:submission\",\"urn:ietf:params:jmap:calendars\","
                "\"urn:ietf:params:jmap:contacts\",\"urn:ietf:params:jmap:sieve\",\"urn:ietf:params:jmap:vacationresponse\"],\"methodCalls\":[[\"%s\",{\"accountId\":\"%s\"%s%s},\"0\"]]}",
            method, account_id(user), *args ? "," : "", args);
    snprintf(path, sizeof path, "%s/ask.json", DIR_);
    write_file(path, b.p, b.n, 0600);
    snprintf(cmd, sizeof cmd, "curl -s -u %s:%s-secret -H 'Content-Type: application/json' --data-binary @%s %s/jmap/", user, user, path, URL);
    FILE *f = popen(cmd, "r");
    char t[8192];
    for (size_t n; (n = fread(t, 1, sizeof t, f));) buf_add(&out, t, n);
    pclose(f);
    const Json *r = json_path(json_parse(&A, out.p, out.n), "methodResponses/0/1");
    buf_free(&b); buf_free(&out);
    return r;
}
static const Json *server_email(const char *user, const char *jid) {
    char args[600];
    snprintf(args, sizeof args, "\"ids\":[\"%s\"],\"fetchTextBodyValues\":true,\"properties\":[\"id\",\"mailboxIds\",\"keywords\",\"subject\",\"to\",\"cc\",\"bcc\",\"from\",\"messageId\",\"inReplyTo\",\"references\",\"bodyStructure\",\"bodyValues\",\"attachments\",\"textBody\",\"htmlBody\",\"headers\"]", jid);
    return json_path(ask(user, "Email/get", args), "list/0");
}
static int server_count(const char *user, const char *subject) { // listed, not searched: the server's index comes later
    const Json *ids = json_get(ask(user, "Email/query", "\"limit\":500"), "ids");
    JW w = {0};
    jw_key(&w, "ids");
    Buf b = {0};
    json_write(ids, &b);
    jw_raw(&w, b.p);
    buf_str(&w.b, ",\"properties\":[\"subject\"]");
    const Json *list = json_get(ask(user, "Email/get", w.b.p), "list");
    int n = 0;
    for (const Json *e = list ? list->child : NULL; e; e = e->next) n += str_eq(json_str(e, "subject"), subject);
    buf_free(&b); buf_free(&w.b);
    return n;
}
static int deliver(const char *to, const char *file) {
    char cmd[500];
    snprintf(cmd, sizeof cmd, "tests/stalwart/deliver.sh %s@example.org %s", to, file);
    return system(cmd);
}
static void deliver_text(const char *to, const char *subject, const char *text) {
    char path[300];
    Buf b = {0};
    static int n;
    buf_fmt(&b, "From: Outside <outside@example.net>\r\nTo: %s@example.org\r\nSubject: %s\r\nMessage-ID: <t%d-%d@example.net>\r\nDate: Thu, 24 Dec 2026 10:00:00 +0400\r\n\r\n%s\r\n", to, subject, (int)getpid(), n++, text);
    snprintf(path, sizeof path, "%s/letter.eml", DIR_);
    write_file(path, b.p, b.n, 0600);
    CHECK(deliver(to, path) == 0);
    buf_free(&b);
}

// ── Helpers ─────────────────────────────────────────────────────
static int add(const char *user) {
    char mail[60], secret[60];
    snprintf(mail, sizeof mail, "%s@example.org", user);
    snprintf(secret, sizeof secret, "%s-secret", user);
    return engine_add_account(mail, "", str_eq(user, "ana") ? URLS : URL, "", secret, false); // one over TLS, one without
}
static bool ready(int id) { Account *a = account_get(id); return a && a->state == ACC_OK && a->sync >= 1 && engine_pending() == 0; }
static Op *op_on(OpType t, int account, const char *jid) { Op *o = op_new(t, account); if (jid) op_id(o, &o->jids, &o->n, o->account, jid); return o; }
static void keyword(int account, const char *jid, const char *kw, bool on) {
    Op *o = op_on(OP_KEYWORDS, account, jid);
    if (on) op_word(o, &o->add, &o->n_add, kw); else op_word(o, &o->remove, &o->n_remove, kw);
    engine_push(o);
}
static void move(int account, const char *jid, const char *from, const char *to) {
    Op *o = op_on(OP_BOXES, account, jid);
    if (to) op_id(o, &o->add, &o->n_add, o->account, to);
    if (from) op_id(o, &o->remove, &o->n_remove, o->account, from);
    engine_push(o);
}
static Draft *letter(int id, int account, const char *to, const char *subject, const char *html) {
    Draft *d = xcalloc(1, sizeof *d);
    d->id = id; d->account = account;
    vec_push(&d->to, ((Addr){xstrdup("Somebody"), xstrdup(to)}));
    d->subject = xstrdup(subject); d->html = xstrdup(html);
    return d;
}
static int temp = 100;
static int send_draft(Draft *d) { Op *o = op_new(OP_SEND, d->account); o->draft = d; o->temp = ++temp; if (d->send_at > time(NULL) + 120) o->name = xstrdup("later"); engine_push(o); return temp; } // as out_order (mail/draft.c) has it: without that word the seconds are only those for an Undo
static void restart(void) { engine_stop(); while (loop_step(0), false) {} model_clear(); loop_step(0); engine_start(); }

// ── The tests ───────────────────────────────────────────────────
static int ana, beka;
static void setup(void) {
    title("setting up: a wrong password, then by DNS, then by hand");
    static SetupState st;
    engine_probe("ana@example.org", URLS, "", "wrong", false, &st);
    WAIT(st.done, 20);
    CHECK(!st.ok && st.step == 2 && str_ifind(st.text, "password"));
    printf("        %s\n", st.text);
    engine_probe("ana@example.org", "", "", "ana-secret", false, &st); // SRV leads to https://localhost:18443, with our own CA
    WAIT(st.done, 20);
    CHECK(!st.ok && st.needs_ok && str_eq(st.host, "localhost")); // not part of example.org: the person is asked first
    printf("        %s\n", st.text);
    account_accept_host("ana@example.org", st.host);
    engine_probe("ana@example.org", "", "", "ana-secret", false, &st);
    WAIT(st.done, 20);
    CHECK(st.ok && str_starts(st.url, "https://localhost:"));
    printf("        %s, %s\n", st.text, st.url);
    engine_probe("x@nowhere.example", "", "", "x", false, &st);
    WAIT(st.done, 30);
    CHECK(!st.ok);
    printf("        %s\n", st.text);
    engine_probe("ana@example.org", "http://example.org", "", "ana-secret", false, &st);
    WAIT(st.done, 20);
    CHECK(!st.ok);
    printf("        %s\n", st.text);
}
static void first_sync(void) {
    title("first sync");
    static const char *const FILES[] = {"html", "list", "invite", "reply", "signed"};
    for (int i = 0; i < 5; i++) { char p[100]; snprintf(p, sizeof p, "tests/stalwart/mail/%s.eml", FILES[i]); CHECK(deliver("ana", p) == 0); }
    WAIT(json_get(ask("ana", "Email/query", ""), "ids")->len == 5, 10);
    ana = add("ana");
    if (!WAIT(ready(ana), 20)) printf("        %s\n", account_get(ana)->error ? account_get(ana)->error : "?");
    const Account *a = account_get(ana);
    WAIT(a->identities.n == 1 && M.calendars.n == 1, 5);
    CHECK(email_count(ana) == 5 && a->can_calendar && a->can_contacts && a->can_sieve && a->can_vacation && a->can_send_later && a->quota_total == 2000000000);
    CHECK(str_eq(a->identities.v[0].email, "ana@example.org") && str_eq(a->identities.v[0].name, "Ana Test"));
    CHECK(box_role(ana, ROLE_INBOX) && box_role(ana, ROLE_TRASH) && box_role(ana, ROLE_INBOX)->total == 5);
    const Email *l = by_subject(ana, "The weekly letter"), *r = by_subject(ana, "Re: The weekly letter"), *i = by_subject(ana, "Invitation: Planning"), *s = by_subject(ana, "Signed");
    CHECK(l && r && l->thread == r->thread && str_eq(l->list_unsub, "<mailto:off@example.net?subject=off>, <https://example.net/off?u=1>") && l->flags & F_MDN_ASKED);
    CHECK(r && str_eq(r->in_reply_to, "<list-1@example.net>") && str_eq(r->references, "<older@example.net> <list-1@example.net>"));
    CHECK(i && i->flags & F_INVITE && s && s->flags & F_SIGNED && M.news == 0);
}
static struct { Buf data; bool done; char err[768]; } got;
static void on_blob(const void *p, size_t n, const char *err, void *user) { (void)user; got.data.n = 0; buf_add(&got.data, p, n); snprintf(got.err, sizeof got.err, "%s", err ? err : ""); got.done = true; }
static void bodies(void) {
    title("bodies, attachments, headers");
    Email *e = by_subject(ana, "გეგმა and pictures");
    if (!e) { bad++; return; }
    engine_want_body(e);
    WAIT(e->body == BODY_READY, 10);
    CHECK(str_eq(e->html, "<p>Hello <b>Ana</b></p><img src=\"cid:pic1@example.net\">") && e->flowed && str_starts(e->text, "A line that is flowed \nand"));
    CHECK(e->files.n == 2 && str_eq(e->files.v[0].cid, "pic1@example.net") && e->files.v[0].inline_ && str_eq(e->files.v[1].name, "report.pdf") && !e->files.v[1].inline_);
    CHECK(e->spf == 1 && e->dkim == 0 && e->dmarc == 0); // the forged header in the letter says dkim=pass and dmarc=pass
    CHECK(str_ifind(e->headers, "\nSubject: =?UTF-8?B?"));
    engine_blob(ana, e->jid, e->files.v[1].blob, "report.pdf", "application/pdf", on_blob, NULL);
    WAIT(got.done, 10);
    CHECK(!*got.err && got.data.n == 21 && !memcmp(got.data.p, "%PDF-1.4", 8));
    got.done = false;
    engine_source(ana, e->jid, on_blob, NULL);
    WAIT(got.done, 10);
    CHECK(str_ifind(got.data.p, "\nContent-Type: multipart/mixed") && str_ifind(got.data.p, "Received: from mail.example.net"));
}
static void push(void) {
    title("push: how long until a new letter is here");
    loop_step(1);
    double sum = 0, worst = 0;
    for (int i = 0; i < 5; i++) {
        char s[40];
        snprintf(s, sizeof s, "Pushed %d", i);
        deliver_text("ana", s, "Fresh");
        double t = now_s();
        WAIT(by_subject(ana, s), 10);
        sum += now_s() - t;
        worst = MAX(worst, now_s() - t);
    }
    printf("        %.0f ms on average, %.0f ms at most, after the SMTP server took it\n", sum / 5 * 1000, worst * 1000);
    CHECK(worst < 2.5 && M.news == 5);
}
static void flags(void) {
    title("flags, labels, moves, snoozing, both ways");
    Email *e = by_subject(ana, "Pushed 0"), *f = by_subject(ana, "Pushed 1");
    char id[100], args[300];
    snprintf(id, sizeof id, "%s", e->jid);
    keyword(ana, e->jid, "$seen", true); keyword(ana, e->jid, "$flagged", true); keyword(ana, e->jid, "work/now", true);
    WAIT(engine_pending() == 0, 10);
    const Json *s = server_email("ana", id);
    CHECK(json_path(s, "keywords/$seen") && json_path(s, "keywords/$flagged") && json_get(json_get(s, "keywords"), "work/now"));
    WAIT(e->flags & F_STAR && e->labels.n == 1, 5);
    keyword(ana, e->jid, "$flagged", false);
    char snooze[40];
    kw_snooze(snooze, 1893456000);
    keyword(ana, e->jid, snooze, true);
    move(ana, e->jid, box_role(ana, ROLE_INBOX)->jid, "#snoozed"); // no such mailbox yet
    WAIT(engine_pending() == 0 && box_role(ana, ROLE_SNOOZED), 10);
    WAIT(in_box(e, ROLE_SNOOZED) && !in_box(e, ROLE_INBOX) && e->snooze_until == 1893456000 && !(e->flags & F_STAR), 5);
    s = server_email("ana", id);
    CHECK(json_get(s, "mailboxIds")->len == 1 && !json_path(s, "keywords/$flagged"));
    // From outside
    snprintf(args, sizeof args, "\"update\":{\"%s\":{\"keywords/$answered\":true}},\"destroy\":[\"%s\"]", id, f->jid);
    ask("ana", "Email/set", args);
    WAIT(e->flags & F_ANSWERED && !by_subject(ana, "Pushed 1"), 5);
    // Deleting for good; and something that is gone already
    Op *o = op_on(OP_DESTROY, ana, by_subject(ana, "Pushed 2")->jid);
    op_id(o, &o->jids, &o->n, o->account, "zzzz");
    op_id(o, &o->remove, &o->n_remove, o->account, box_role(ana, ROLE_INBOX)->jid); // where it was seen: elsewhere it stays
    engine_push(o);
    WAIT(engine_pending() == 0 && !by_subject(ana, "Pushed 2"), 10);
    CHECK(M.failed == 0);
    move(ana, e->jid, NULL, "nosuchbox");
    WAIT(M.failed == 1, 10);
    printf("        refused: %s\n", M.why);
    M.failed = 0;
}
static void boxes(void) {
    title("mailboxes: made, filled at once, renamed, deleted");
    Op *o = op_new(OP_BOX_NEW, ana);
    o->temp = ++temp; o->name = xstrdup("Projects");
    engine_push(o);
    char ref[20];
    snprintf(ref, sizeof ref, "#%d", temp);
    Email *e = by_subject(ana, "Pushed 3");
    move(ana, e->jid, NULL, ref); // before the server has given it an id
    o = op_new(OP_BOX_NEW, ana);
    o->temp = ++temp; o->name = xstrdup("Inside"); o->parent = xstrdup(ref);
    engine_push(o);
    WAIT(engine_pending() == 0 && box_named(ana, "Projects") && box_named(ana, "Inside"), 10);
    Mailbox *p = box_named(ana, "Projects"), *in = box_named(ana, "Inside");
    WAIT(M.failed == 0 && in->parent == p->id && e->boxes.n == 2, 5);
    o = op_on(OP_BOX_SET, ana, p->jid);
    o->json = xstrdup("{\"name\":\"Plans\",\"sortOrder\":7}");
    engine_push(o);
    WAIT(box_named(ana, "Plans") && box_named(ana, "Plans")->sort == 7, 10);
    o = op_on(OP_BOX_SET, ana, in->jid);
    o->json = xstrdup("{\"parentId\":null}");
    engine_push(o);
    engine_push(op_on(OP_BOX_DEL, ana, p->jid)); // still holds a letter
    WAIT(engine_pending() == 0 && !box_named(ana, "Plans") && box_named(ana, "Inside")->parent == 0, 10);
    CHECK(M.failed == 0 && by_subject(ana, "Pushed 3"));
}
static void sending(void) {
    CHECK(account_get(ana)->max_files >= 1000000 && account_get(ana)->max_file >= 1000000);
    title("sending between accounts, with files; answered; Bcc stays secret");
    beka = add("beka");
    WAIT(ready(beka), 20);
    Email *re = by_subject(ana, "The weekly letter");
    Draft *d = letter(1, ana, "beka@example.org", "Grüße, ბექა", "<p>Hello <b>you</b></p><img src=\"cid:p1\">");
    vec_push(&d->bcc, ((Addr){NULL, xstrdup("dato@example.org")}));
    d->reply_to_email = re->id;
    d->priority = 1;
    vec_push(&d->files, ((OutFile){.name = xstrdup("p.png"), .type = xstrdup("image/png"), .cid = xstrdup("p1"), .size = 9}));
    buf_add(&d->files.v[0].data, "\x89PNGabcde", 9);
    vec_push(&d->files, ((OutFile){.name = xstrdup("წერილი.txt"), .type = xstrdup("text/plain"), .size = 5}));
    buf_add(&d->files.v[1].data, "file!", 5);
    int t = send_draft(d);
    WAIT(M.sent_ok == 1 && M.last_sent == t, 10);
    if (!M.sent_ok) printf("        %s\n", M.why);
    WAIT(by_subject(beka, "Grüße, ბექა") && in_box(by_subject(ana, "Grüße, ბექა"), ROLE_SENT), 10);
    Email *in = by_subject(beka, "Grüße, ბექა"), *out = by_subject(ana, "Grüße, ბექა");
    if (!in || !out) return;
    CHECK(!(out->flags & F_DRAFT) && out->flags & F_SEEN && in->flags & F_ATTACH && !in->bcc.n && str_eq(in->from.v[0].name, "Ana Test"));
    CHECK(str_eq(in->in_reply_to, "<list-1@example.net>") && str_eq(in->references, "<list-1@example.net>"));
    const Json *s = server_email("beka", in->jid);
    Buf b = {0};
    json_write(json_get(s, "headers"), &b);
    CHECK(!str_ifind(b.p, "dato") && str_ifind(b.p, "X-Priority"));
    buf_free(&b);
    CHECK(str_eq(json_str(json_get(s, "bodyStructure"), "type"), "multipart/mixed") && str_eq(json_str(json_path(s, "bodyStructure/subParts/0"), "type"), "multipart/alternative"));
    engine_want_body(in);
    WAIT(in->body == BODY_READY, 10);
    CHECK(in->files.n == 2 && in->files.v[0].inline_ && str_eq(in->files.v[1].name, "წერილი.txt") && str_ifind(in->html, "<b>you</b>") && str_ifind(in->text, "Hello you"));
    got.done = false;
    engine_blob(beka, in->jid, in->files.v[1].blob, "x", "text/plain", on_blob, NULL);
    WAIT(got.done, 10);
    CHECK(got.data.n == 5 && !memcmp(got.data.p, "file!", 5));
    WAIT(re->flags & F_ANSWERED, 5);
    CHECK(json_get(ask("dato", "Email/query", ""), "ids")->len == 1);

    title("a letter to nobody, one to be signed, and a bad address");
    d = letter(2, ana, "beka@example.org", "Unsigned", "x");
    d->sign = true;
    send_draft(d);
    WAIT(M.sent_bad == 1, 5);
    printf("        %s\n", M.why);
    d = letter(3, ana, "not an address", "Bad", "x");
    send_draft(d);
    WAIT(M.sent_bad == 2, 10);
    printf("        %s\n", M.why);
    d = letter(4, ana, "nobody@example.org", "To nobody", "x"); // the server takes this one, and only then refuses it
    send_draft(d);
    WAIT(M.sent_bad == 3, 10);
    printf("        %s\n", M.why);
    int ok = M.sent_ok;
    d = letter(5, ana, "nobody@example.org", "To one of two", "x");
    vec_push(&d->cc, ((Addr){NULL, xstrdup("beka@example.org")}));
    send_draft(d);
    WAIT(M.sent_bad == 4 && M.sent_ok == ok && in_parts.partly && by_subject(beka, "To one of two"), 10); // it has gone, and the outbox keeps it all the same: somebody has not got it (593)
    CHECK(str_ifind(M.why, "nobody@example.org"));
    loop_step(0.5);
    CHECK(!by_subject(ana, "Bad") && !by_subject(ana, "Unsigned") && !by_subject(ana, "To nobody"));
}
static void drafts(void) {
    title("drafts: saved over and over, then sent; only the letter remains");
    for (int i = 1; i <= 5; i++) {
        char s[40];
        snprintf(s, sizeof s, "Draft, version %d", i);
        Op *o = op_new(OP_DRAFT, ana);
        o->draft = letter(10, ana, "beka@example.org", s, "text");
        engine_push(o);
        loop_step(i % 2 ? 0 : 0.3);
    }
    WAIT(engine_pending() == 0 && by_subject(ana, "Draft, version 5"), 10);
    Mailbox *b = box_role(ana, ROLE_DRAFTS);
    char args[200];
    snprintf(args, sizeof args, "\"filter\":{\"inMailbox\":\"%s\"}", b->jid);
    WAIT(json_get(ask("ana", "Email/query", args), "ids")->len == 1, 5);
    Email *e = by_subject(ana, "Draft, version 5");
    CHECK(e->flags & F_DRAFT && in_box(e, ROLE_DRAFTS) && str_eq(M.made_kind, "Draft") && M.made_temp == 10 && str_eq(M.made_jid, e->jid));
    Draft *d = letter(10, ana, "beka@example.org", "Draft, finished", "text");
    d->draft_email = e->id;
    int before = M.sent_ok;
    send_draft(d);
    WAIT(M.sent_ok == before + 1 && by_subject(beka, "Draft, finished"), 10);
    WAIT(json_get(ask("ana", "Email/query", args), "ids")->len == 0 && !by_subject(ana, "Draft, version 5"), 5);
}
static void undo(void) {
    title("taking back: within the seconds here, and one the server holds");
    int before = M.sent_ok;
    Draft *d = letter(20, ana, "beka@example.org", "Taken back", "x");
    d->send_at = time(NULL) + 3;
    int t = send_draft(d);
    loop_step(0.3);
    Op *o = op_new(OP_UNSEND, ana);
    o->temp = t;
    engine_push(o);
    WAIT(engine_pending() == 0, 5);
    d = letter(21, ana, "beka@example.org", "After a moment", "x");
    d->send_at = time(NULL) + 2;
    double t0 = now_s();
    send_draft(d);
    WAIT(M.sent_ok == before + 1, 10);
    CHECK(now_s() - t0 > 0.9);
    d = letter(22, ana, "beka@example.org", "Tomorrow", "x");
    d->send_at = time(NULL) + 86400;
    t = send_draft(d);
    WAIT(by_subject(ana, "Tomorrow"), 10);
    Email *e = by_subject(ana, "Tomorrow");
    WAIT(e && in_box(e, ROLE_SCHEDULED) && llabs(e->send_at - time(NULL) - 86400) < 10 && engine_pending() == 0, 5);
    CHECK(!(e->flags & F_DRAFT) && M.sent_ok == before + 1);
    o = op_new(OP_UNSEND, ana);
    o->temp = t;
    o->name = xstrdup("later"); // likewise (unsend_out)
    engine_push(o);
    WAIT(!by_subject(ana, "Tomorrow") && engine_pending() == 0, 10);
    CHECK(M.failed == 0);
    loop_step(3);
    CHECK(!by_subject(beka, "Taken back") && !by_subject(beka, "Tomorrow") && by_subject(beka, "After a moment"));
}
static void searching(void) {
    title("search on the server");
    const struct { const char *q; int n; } Q[] = {{"weekly", 2}, {"from:news", 1}, {"subject:\"weekly letter\" -from:beka", 1}, {"has:attachment", json_get(ask("ana", "Email/query", "\"filter\":{\"hasAttachment\":true}"), "ids")->len}, {"is:answered from:news", 1},
        {"in:sent", 4}, {"nothingofthekind", 0}, {"from:nino OR from:key", 2}, {"on:1999-01-01", 0}, {"larger:1K", -1}};
    for (int i = 0; i < COUNT(Q); i++) {
        M.search_token = 50 + i; M.found = 0; M.search_done = false;
        engine_search(ana, Q[i].q, 50 + i);
        WAIT(M.search_done, 10);
        if (Q[i].n >= 0 && M.found != Q[i].n) { bad++; printf("  search %s: %d, not %d\n", Q[i].q, M.found, Q[i].n); }
    }
}
static i64 utc(int y, int mo, int d, int h) { char s[40]; snprintf(s, sizeof s, "%04d-%02d-%02dT%02d:00:00Z", y, mo, d, h); return time_parse_iso(s); }
static const Json *server_event(const char *jid) { char a[400]; snprintf(a, sizeof a, "\"ids\":[\"%s\"]", jid); return json_path(ask("ana", "CalendarEvent/get", a), "list/0"); }
static void calendar(void) {
    title("calendar: a series with a guest, exceptions, an answer");
    CalEvent e = {.title = xstrdup("Standup"), .place = xstrdup("Room 3"), .notes = xstrdup("Bring coffee"), .zone = xstrdup("Europe/Berlin"), .start = utc(2027, 3, 1, 8), .end = utc(2027, 3, 1, 9),
                  .busy = true, .rrule = xstrdup("FREQ=WEEKLY;BYDAY=MO,WE;UNTIL=20270630T215959Z")};
    vec_push(&e.alarms, 10);
    vec_push(&e.exdates, utc(2027, 3, 3, 8));
    vec_push(&e.guests, ((Guest){xstrdup("Ana"), xstrdup("ana@example.org"), 1, true, false}));
    vec_push(&e.guests, ((Guest){xstrdup("Beka"), xstrdup("beka@example.org"), 0, false, false}));
    Op *o = op_new(OP_PUT, ana);
    o->kind = xstrdup("CalendarEvent"); o->temp = ++temp; o->json = event_to_json(&e, NULL, NULL);
    engine_push(o);
    WAIT(str_eq(M.made_kind, "CalendarEvent") && M.made_temp == temp && engine_pending() == 0, 10);
    char id[300];
    snprintf(id, sizeof id, "%s", M.made_jid);
    WAIT(event_at(ana, id), 5);
    CalEvent *x = event_at(ana, id);
    if (!x) { printf("        %s\n", M.why); event_clear(&e); return; }
    CHECK(str_eq(x->title, "Standup") && str_eq(x->place, "Room 3") && str_eq(x->notes, "Bring coffee") && x->start == e.start && x->end == e.end && str_eq(x->zone, "Europe/Berlin"));
    CHECK(str_eq(x->rrule, "FREQ=WEEKLY;UNTIL=20270630T215959Z;BYDAY=MO,WE") && x->exdates.n == 1 && x->exdates.v[0] == e.exdates.v[0] && x->alarms.n == 1 && x->alarms.v[0] == 10);
    CHECK(x->guests.n == 2 && x->my_status == 1);
    // One occurrence moved, after the clocks have changed
    CalEvent moved = *event_at(ana, id);
    i64 when = utc(2027, 4, 5, 7);
    moved.start = when + 7200; moved.end = when + 9000; moved.title = xstrdup("Standup, later");
    o = op_on(OP_PUT, ana, id);
    o->kind = xstrdup("CalendarEvent"); o->json = event_exception_json(x, when, &moved);
    free(moved.title);
    engine_push(o);
    char xid[340];
    snprintf(xid, sizeof xid, "%s/2027-04-05T09:00:00", id);
    WAIT(event_at(ana, xid), 10);
    CalEvent *m = event_at(ana, xid);
    CHECK(m && m->recurrence == when && m->start == when + 7200 && m->end == when + 9000 && str_eq(m->title, "Standup, later") && str_eq(m->place, "Room 3"));
    // Another one deleted, then brought back; the exception stays
    CalEvent copy = *event_at(ana, id);
    copy.exdates = (typeof(copy.exdates)){0};
    vec_push(&copy.exdates, utc(2027, 3, 10, 8));
    o = op_on(OP_PUT, ana, id);
    o->kind = xstrdup("CalendarEvent"); o->json = event_to_json(&copy, event_at(ana, id), NULL);
    engine_push(o);
    vec_free(&copy.exdates);
    WAIT(event_at(ana, id)->exdates.v[0] == utc(2027, 3, 10, 8) && engine_pending() == 0, 10);
    const Json *s = server_event(id);
    CHECK(json_get(s, "recurrenceOverrides")->len == 2 && event_at(ana, xid));
    // Beka finds the invitation in his calendar and accepts
    WAIT(json_get(ask("beka", "CalendarEvent/get", "\"ids\":null"), "list")->len == 1, 90); // the server takes its time
    const char *bid = json_str(json_path(ask("beka", "CalendarEvent/get", "\"ids\":null"), "list/0"), "id");
    WAIT(bid && event_at(beka, bid) && str_eq(event_at(beka, bid)->uid, event_at(ana, id)->uid) && event_at(beka, bid)->my_status == 0, 10);
    o = op_on(OP_ANSWER, beka, bid);
    o->json = event_answer_json(1, "Gladly");
    engine_push(o);
    WAIT(engine_pending() == 0, 10);
    CHECK(M.failed == 0);
    if (M.failed) printf("        %s\n", M.why);
    bool yes = false;
    for (double end = now_s() + 10; !yes && now_s() < end;) {
        loop_step(0.2);
        const Json *ps = json_get(server_event(id), "participants");
        for (const Json *p = ps ? ps->child : NULL; p; p = p->next) yes |= str_ifind(json_str(p, "calendarAddress"), "beka") && str_eq(json_str(p, "participationStatus"), "accepted");
    }
    CHECK(yes); // the server told the organiser
    o = op_on(OP_DEL, ana, id);
    o->kind = xstrdup("CalendarEvent");
    engine_push(o);
    WAIT(engine_pending() == 0 && !server_event(id), 10);
    // A whole day, in a new calendar
    Calendar c = {.name = (char[]){"Trips"}, .color = 0xFF23806B, .visible = true};
    o = op_new(OP_PUT, ana);
    o->kind = xstrdup("Calendar"); o->temp = ++temp; o->json = calendar_to_json(&c, NULL);
    engine_push(o);
    char ref[20];
    snprintf(ref, sizeof ref, "#%d", temp);
    CalEvent day = {.title = (char[]){"Svaneti"}, .all_day = true, .start = utc(2027, 7, 1, 0), .end = utc(2027, 7, 4, 0)};
    o = op_new(OP_PUT, ana);
    o->kind = xstrdup("CalendarEvent"); o->temp = ++temp; o->json = event_to_json(&day, NULL, ref);
    engine_push(o);
    WAIT(M.made_temp == temp && engine_pending() == 0 && event_at(ana, M.made_jid), 10);
    x = event_at(ana, M.made_jid);
    CHECK(x && x->all_day && x->start == day.start && x->end == day.end && !x->busy);
    Calendar *in = NULL;
    for (int i = 0; x && i < M.calendars.n; i++) if (M.calendars.v[i]->id == x->calendar) in = M.calendars.v[i];
    CHECK(in && str_eq(in->name, "Trips") && in->color == 0xFF23806B);
    if (M.failed) printf("        %s\n", M.why);
    event_clear(&e);
}
static void send_event(Op *o, char *json) { o->kind = xstrdup("CalendarEvent"); o->json = json; engine_push(o); }
static void there_and_back(void) { // whole calendars, with single dates (RDATE), deleted and changed days, whole days in timed series: what the server gives back is what it got
    title("calendar: what a file can hold, there and back");
    for (int c = 1; c <= 12; c++) {
        SomeEvents v = some_calendar((u32)c + 2000);
        for (int i = 0; i < v.n; i++) { char uid[40]; snprintf(uid, sizeof uid, "%s-back-%d", v.v[i]->uid, c); free(v.v[i]->uid); v.v[i]->uid = xstrdup(uid); }
        for (int i = 0; i < v.n; i++) {
            CalEvent *e = v.v[i];
            if (e->recurrence) continue;
            const int failed = M.failed;
            Op *o = op_new(OP_PUT, ana);
            o->temp = ++temp;
            send_event(o, event_to_json(e, NULL, NULL));
            WAIT(engine_pending() == 0, 20);
            if (M.failed > failed) { CHECK(!"it is taken"); printf("        %s: %s, zone %s, rule %s\n", e->uid, M.why, e->zone ? e->zone : "-", e->rrule ? e->rrule : "-"); continue; }
            char id[300];
            snprintf(id, sizeof id, "%s", M.made_jid);
            WAIT(event_at(ana, id), 10);
            for (int k = 0; k < v.n; k++) if (v.v[k]->recurrence && str_eq(v.v[k]->uid, e->uid)) send_event(op_on(OP_PUT, ana, id), event_exception_json(e, v.v[k]->recurrence, v.v[k]));
            WAIT(engine_pending() == 0, 20);
            CHECK(M.failed == failed);
            if (M.failed > failed) printf("        %s: a changed day: %s\n", e->uid, M.why);
            for (int k = 0; k < v.n; k++) {
                const CalEvent *x = v.v[k];
                if (!str_eq(x->uid, e->uid)) continue;
                char xid[340];
                snprintf(xid, sizeof xid, "%s", id);
                if (x->recurrence) {
                    int d[6];
                    zone_from_utc(e->all_day ? "UTC" : e->zone, x->recurrence, d);
                    snprintf(xid, sizeof xid, "%s/%04d-%02d-%02dT%02d:%02d:%02d", id, d[0], d[1], d[2], d[3], d[4], d[5]);
                }
                WAIT(event_at(ana, xid) && (x->recurrence || event_at(ana, xid)->start == x->start), 10);
                CHECK(event_at(ana, xid) && same_event(x, event_at(ana, xid), !x->recurrence, c, __LINE__));
                if (!event_at(ana, xid)) { char *was = event_to_json(e, NULL, NULL), *day = x->recurrence ? event_exception_json(e, x->recurrence, x) : NULL; Buf b = {0}; json_write(server_event(id), &b); printf("        %s is not there\n        sent %s\n        %s\n        it has %s\n", xid, was, day ? day : "", b.p); free(was); free(day); buf_free(&b); }
            }
            send_event(op_on(OP_DEL, ana, id), NULL);
            WAIT(engine_pending() == 0, 20);
        }
        for (int i = 0; i < v.n; i++) ics_event_free(v.v[i]);
        vec_free(&v);
    }
}
static int child_of(int parent) { for (int i = 0; i < account_count(); i++) if (account_at(i)->parent == parent) return account_at(i)->id; return 0; }
static struct { bool done, known; int n; Busy b[10]; } busy;
static void on_busy(const char *email, const Busy *b, int n, bool known, void *user) {
    (void)email; (void)user;
    busy.n = n; busy.known = known; busy.done = true;
    for (int i = 0; i < n && i < 10; i++) busy.b[i] = b[i];
}
static void sharing(void) {
    title("shared: ana shows beka her inbox to read, a mailbox to work in, and her calendar");
    char args[900], a[60], b[60];
    extern atomic_int jmap_poll;
    jmap_poll = 2; // Stalwart 0.15 does not push for shared accounts
    snprintf(a, sizeof a, "%s", account_id("ana")); snprintf(b, sizeof b, "%s", account_id("beka"));
    const char *inbox = box_role(ana, ROLE_INBOX)->jid;
    const char *cal = json_str(json_path(ask("ana", "Calendar/get", "\"ids\":null"), "list/0"), "id");
    deliver_text("ana", "For both", "x");
    WAIT(by_subject(ana, "For both"), 10);
    CHECK(!child_of(beka));
    double t = now_s();
    snprintf(args, sizeof args, "\"update\":{\"%s\":{\"shareWith/%s\":{\"mayReadItems\":true,\"maySetSeen\":true}}},\"create\":{\"t\":{\"name\":\"Team\",\"shareWith\":{\"%s\":"
             "{\"mayReadItems\":true,\"mayAddItems\":true,\"mayRemoveItems\":true,\"maySetSeen\":true,\"maySetKeywords\":true}}}}", inbox, b, b);
    const Json *made = ask("ana", "Mailbox/set", args);
    CHECK(json_path(made, "created/t"));
    char team[60];
    snprintf(team, sizeof team, "%s", json_str(json_path(made, "created/t"), "id"));
    snprintf(args, sizeof args, "\"update\":{\"%s\":{\"shareWith/%s\":{\"mayReadItems\":true,\"mayReadFreeBusy\":true}}}", cal, b);
    ask("ana", "Calendar/set", args);
    ask("ana", "CalendarEvent/set", "\"create\":{\"e\":{\"uid\":\"shared-1\",\"calendarIds\":{\"b\":true},\"title\":\"Dentist\",\"start\":\"2027-09-01T10:00:00\",\"timeZone\":\"Etc/UTC\",\"duration\":\"PT1H\"}}");
    loop_step(1);
    if (!child_of(beka)) engine_sync(); // a refresh always finds it
    WAIT(child_of(beka), 10);
    int c = child_of(beka);
    if (!c) return;
    WAIT(account_get(c)->state == ACC_OK && account_get(c)->sync >= 1 && by_subject(c, "For both") && box_named(c, "Team"), 20);
    printf("        there after %.1f s, called %s\n", now_s() - t, account_get(c)->email);
    const Mailbox *in = box_role(c, ROLE_INBOX), *tm = box_named(c, "Team");
    CHECK(in && !in->may_add && !in->may_remove && in->may_seen && !in->may_delete && !in->may_rename && !in->may_child && in->subscribed);
    CHECK(tm && tm->may_add && tm->may_remove && tm->may_keywords && !tm->may_delete);
    CHECK(box_role(beka, ROLE_INBOX)->may_remove && box_role(beka, ROLE_INBOX)->may_child && !account_get(c)->identities.n && !account_get(c)->can_sieve);
    CHECK(!box_named(c, "Drafts") && !by_subject(c, "Tomorrow")); // only what she shares
    CalEvent *e = NULL;
    for (double end = now_s() + 10; !e && now_s() < end; loop_step(0.05)) for (int i = 0; i < M.events.n; i++) if (str_eq(M.events.v[i]->uid, "shared-1") && M.event_account.v[i] == c) e = M.events.v[i];
    CHECK(e && str_eq(e->title, "Dentist") && cal_get(e->calendar) && cal_get(e->calendar)->readonly);
    // Read by one, read for the other; moving out of the inbox is not allowed, and undone here
    Email *m = by_subject(c, "For both");
    keyword(c, m->jid, "$seen", true);
    WAIT(by_subject(ana, "For both")->flags & F_SEEN, 10);
    M.failed = 0;
    char jid[100];
    snprintf(jid, sizeof jid, "%s", m->jid);
    m->boxes.n = 0;
    move(c, jid, in->jid, team);
    WAIT(M.failed == 1 && in_box(model_find(c, jid), ROLE_INBOX), 10);
    printf("        refused: %s\n", M.why);
    M.failed = 0;
    // In the team's mailbox both work
    snprintf(args, sizeof args, "\"update\":{\"%s\":{\"mailboxIds/%s\":true}}", jid, team);
    ask("ana", "Email/set", args);
    WAIT(model_find(c, jid)->boxes.n == 2, 10);
    move(c, jid, team, NULL);
    WAIT(engine_pending() == 0 && M.failed == 0 && by_subject(ana, "For both")->boxes.n == 1, 10);
    if (M.failed) printf("        %s\n", M.why);
    t = now_s();
    deliver_text("ana", "Seen by two", "x");
    WAIT(by_subject(c, "Seen by two") && by_subject(ana, "Seen by two"), 10);
    printf("        a new letter reaches both after %.0f ms\n", (now_s() - t) * 1000);

    title("free and busy: from the server, from a calendar that is here, or unknown");
    WAIT(account_get(beka)->can_busy, 5);
    mail_busy(beka, "ana@example.org", utc(2027, 9, 1, 0), utc(2027, 9, 2, 0), on_busy, NULL);
    WAIT(busy.done, 10);
    CHECK(busy.known && busy.n == 1 && busy.b[0].from == utc(2027, 9, 1, 10) && busy.b[0].to == utc(2027, 9, 1, 11));
    busy.done = false;
    mail_busy(beka, "ana@example.org", utc(2027, 10, 1, 0), utc(2027, 10, 2, 0), on_busy, NULL); // nothing there, and her calendar is here to prove it
    WAIT(busy.done, 10);
    CHECK(busy.known && busy.n == 0);
    busy.done = false;
    mail_busy(beka, "big@example.org", utc(2027, 9, 1, 0), utc(2027, 9, 2, 0), on_busy, NULL); // shares nothing: the server says nothing, and so do we
    WAIT(busy.done, 10);
    CHECK(!busy.known && !busy.n);
    busy.done = false;
    mail_busy(0, "ana@example.org", utc(2027, 9, 1, 0), utc(2027, 9, 2, 0), on_busy, NULL); // herself
    WAIT(busy.done, 10);
    CHECK(busy.known && busy.n == 1);

    title("shared no longer; and one that is not wanted");
    engine_stop(); model_clear(); loop_step(0); engine_start();
    WAIT(account_get(c) && account_get(c)->parent == beka && account_get(c)->state == ACC_OK && by_subject(c, "Seen by two"), 15); // also after a restart
    account_remove(c); // the person does not want to see it
    engine_sync();
    loop_step(1);
    CHECK(!child_of(beka));
    WAIT(by_subject(ana, "Seen by two"), 15); // she reads her own store after the start, and on a slow machine that takes a while
    CHECK(!child_of(beka));
    WAIT(ready(ana) && ready(beka), 15);
    snprintf(args, sizeof args, "\"update\":{\"%s\":{\"shareWith/%s\":null},\"%s\":{\"shareWith/%s\":null}}", inbox = box_role(ana, ROLE_INBOX)->jid, b, team, b);
    ask("ana", "Mailbox/set", args);
    snprintf(args, sizeof args, "\"update\":{\"%s\":{\"shareWith/%s\":null}}", cal, b);
    ask("ana", "Calendar/set", args);
    // big gets something shared, and it goes away again
    int d = add("dato");
    WAIT(ready(d), 20);
    snprintf(args, sizeof args, "\"update\":{\"%s\":{\"shareWith/%s\":{\"mayReadItems\":true}}}", inbox, account_id("dato"));
    ask("ana", "Mailbox/set", args);
    engine_sync();
    WAIT(child_of(d) && account_get(child_of(d))->state == ACC_OK, 15);
    snprintf(args, sizeof args, "\"update\":{\"%s\":{\"shareWith/%s\":null}}", inbox, account_id("dato"));
    ask("ana", "Mailbox/set", args);
    engine_sync();
    WAIT(!child_of(d), 15);
    account_remove(d);
    jmap_poll = 60;
    CHECK(account_get(ana)->state == ACC_OK && account_count() == 2);
}
static char allow[3000];
static void oauth(void) {
    title("OAuth: a code to type in, and the browser where the server offers it; the tokens of 0.15 last 12 seconds");
    static SetupState st;
    account_ways("dato@example.org", URLS, &st);
    WAIT(st.done, 15);
    const char *is = getenv("STALWART_IS");
    bool one = str_eq(is, "1");
    CHECK(st.ok && st.ways == (WAY_PASSWORD | WAY_CODE | (one ? WAY_BROWSER : 0))); // 0.15 announces no PKCE, and takes no answer on a port of this computer
    account_sign_in("dato@example.org", URLS, WAY_CODE, &st);
    WAIT(*st.code || st.done, 15);
    printf("        %s, at %s\n", *st.code ? st.code : st.text, st.url);
    char cmd[400];
    snprintf(cmd, sizeof cmd, "curl -s -u dato:dato-secret %s/api/oauth -H 'Content-Type: application/json' -d '{\"type\":\"device\",\"code\":\"%s\"}' | grep -q true", URL, st.code);
    if (one) snprintf(cmd, sizeof cmd, "python3 tests/stalwart/allow.py dato %s", st.code);
    CHECK(system(cmd) == 0); // what its page does when somebody allows it
    WAIT(st.done, 20);
    if (!st.ok) printf("        %s\n", st.text);
    CHECK(st.ok);
    int d = engine_add_account("dato@example.org", "", st.url, NULL, NULL, true);
    WAIT(ready(d) && account_get(d)->oauth, 20);
    for (int i = 0; i < 3; i++) { // over several lives of the token
        double end = now_s() + 9;
        while (now_s() < end) loop_step(0.1);
        char s[30];
        snprintf(s, sizeof s, "Token %d", i);
        deliver_text("dato", s, "x");
        WAIT(by_subject(d, s), 10);
        keyword(d, by_subject(d, s)->jid, "$flagged", true);
        WAIT(engine_pending() == 0, 10);
        CHECK(account_get(d)->state == ACC_OK && M.failed == 0);
    }
    Email *e = by_subject(d, "Token 0");
    engine_want_body(e);
    WAIT(e->body == BODY_READY, 10);
    engine_stop(); model_clear(); loop_step(0); engine_start();
    WAIT(ready(d), 20);
    CHECK(account_get(d)->oauth && by_subject(d, "Token 2")->flags & F_STAR);
    account_remove(d);
    if (!one) return;
    // In the browser. Without the right names of what we want there is a token, and with it a session in which nothing is
    *opened = 0;
    account_sign_in("dato@example.org", URLS, WAY_BROWSER, &st);
    WAIT(*opened || st.done, 15);
    CHECK(strstr(opened, "scope%3Amail") && strstr(opened, "scope%3Acontacts") && strstr(opened, "scope%3Acalendars") && strstr(opened, "offline_access") && !strstr(opened, "settings") && !strstr(opened, "security"));
    snprintf(allow, sizeof allow, "python3 tests/stalwart/allow.py dato '%s'", opened);
    CHECK(system(allow) == 0);
    WAIT(st.done, 20);
    if (!st.ok) printf("        %s\n", st.text);
    CHECK(st.ok);
    d = engine_add_account("dato@example.org", "", st.url, NULL, NULL, true);
    WAIT(ready(d), 20);
    const Account *a = account_get(d);
    CHECK(a->oauth && a->can_send_later && a->can_sieve && a->can_vacation && a->can_calendar && a->can_contacts && a->identities.n == 1);
    deliver_text("dato", "After the browser", "x");
    WAIT(by_subject(d, "After the browser"), 10);
    if (getenv("LONG_TOKEN")) { // over the life of the token, which is ten minutes here
        for (double end = now_s() + 660; now_s() < end;) loop_step(0.2);
        deliver_text("dato", "After the token", "x");
        WAIT(by_subject(d, "After the token"), 15);
        keyword(d, by_subject(d, "After the token")->jid, "$flagged", true);
        WAIT(engine_pending() == 0, 15);
        CHECK(account_get(d)->state == ACC_OK && !account_get(d)->error && M.failed == 0);
        printf("        good after %s\n", "eleven minutes");
    }
    account_remove(d);
}
static const char *member_jid(int id) { for (int i = 0; i < M.contacts.n; i++) if (M.contacts.v[i]->id == id) return M.contacts.v[i]->jid; return NULL; }
static void contacts(void) {
    title("contacts: made, changed, a group, a picture");
    Contact c = {.name = (char[]){"Nino Beridze"}, .company = (char[]){"Fosta"}, .notes = (char[]){"Met in Batumi"}, .birthday = 19900517, .favorite = true};
    vec_push(&c.emails, ((Field){"work", "nino@example.net"})); vec_push(&c.emails, ((Field){"", "nino@example.com"}));
    vec_push(&c.phones, ((Field){"mobile", "+995 555 12 34 56"}));
    vec_push(&c.addresses, ((Field){"home", "Rustaveli 1, Tbilisi"}));
    Op *o = op_new(OP_PUT, ana);
    o->kind = xstrdup("ContactCard"); o->temp = ++temp; o->json = contact_to_json(&c, NULL);
    engine_push(o);
    WAIT(engine_pending() == 0 && contact_named("Nino Beridze"), 10);
    Contact *n = contact_named("Nino Beridze");
    if (!n) { printf("        %s\n", M.why); return; }
    CHECK(str_eq(n->company, "Fosta") && n->birthday == 19900517 && n->favorite && n->emails.n == 2 && str_eq(n->emails.v[0].label, "work") && str_eq(n->phones.v[0].label, "mobile"));
    CHECK(str_eq(n->notes, "Met in Batumi") && n->addresses.n == 1 && str_eq(n->addresses.v[0].value, "Rustaveli 1, Tbilisi"));
    Contact later = c;
    later.company = NULL; later.name = (char[]){"Nino B."};
    o = op_on(OP_PUT, ana, n->jid);
    o->kind = xstrdup("ContactCard"); char *card = engine_object(ana, "ContactCard", n->jid); o->json = contact_patch_json(card, &c, &later, NULL); free(card);
    engine_push(o);
    WAIT(contact_named("Nino B.") && !contact_named("Nino B.")->company, 10);
    Contact g = {.name = (char[]){"Friends"}, .is_group = true};
    vec_push(&g.members, contact_named("Nino B.")->id);
    o = op_new(OP_PUT, ana);
    o->kind = xstrdup("ContactCard"); o->temp = ++temp; o->json = contact_to_json(&g, member_jid);
    engine_push(o);
    WAIT(contact_named("Friends"), 10);
    CHECK(contact_named("Friends")->is_group && contact_named("Friends")->members.n == 1 && contact_named("Friends")->members.v[0] == contact_named("Nino B.")->id);
    ask("ana", "ContactCard/set", "\"create\":{\"x\":{\"uid\":\"urn:uuid:1\",\"name\":{\"components\":[{\"kind\":\"given\",\"value\":\"Pic\"},{\"kind\":\"surname\",\"value\":\"Ture\"}]},\"addressBookIds\":{\"b\":true},"
        "\"media\":{\"m\":{\"kind\":\"photo\",\"uri\":\"data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mNk+M9QDwADhgGAWjR9awAAAABJRU5ErkJggg==\"}}}}");
    WAIT(contact_named("Pic Ture") && contact_named("Pic Ture")->photo, 10);
    o = op_on(OP_DEL, ana, contact_named("Nino B.")->jid);
    o->kind = xstrdup("ContactCard");
    engine_push(o);
    WAIT(engine_pending() == 0 && !contact_named("Nino B."), 10);
    vec_free(&c.emails); vec_free(&c.phones); vec_free(&c.addresses); vec_free(&g.members);
    CHECK(M.failed == 0);
}
static void account_things(void) {
    title("identities, vacation, rules");
    Account *a = account_get(ana);
    Identity i = {.name = (char[]){"Ana B."}, .email = a->identities.v[0].email, .signature_html = (char[]){"<b>Ana</b><br>Tbilisi"}};
    Op *o = op_on(OP_PUT, ana, a->identities.v[0].id);
    o->kind = xstrdup("Identity"); o->json = identity_to_json(&i, &a->identities.v[0]);
    engine_push(o);
    WAIT(str_eq(a->identities.v[0].name, "Ana B.") && str_eq(a->identities.v[0].signature_html, "<b>Ana</b><br>Tbilisi"), 10);
    Vacation v = {.on = true, .to = utc(2027, 1, 10, 0), .subject = (char[]){"Away"}, .text = (char[]){"Back soon"}}, w = {0};
    o = op_new(OP_VACATION, ana);
    o->json = vacation_to_json(&v);
    engine_push(o);
    char key[30], *s = NULL;
    snprintf(key, sizeof key, "vacation-%d", ana);
    for (double end = now_s() + 10; now_s() < end && !str_ifind(s, "Back soon");) { free(s); loop_step(0.05); s = engine_load_blob(key); }
    if (s) vacation_from_json(s, &w);
    CHECK(w.on && w.to == v.to && !w.from && str_eq(w.subject, "Away") && str_eq(w.text, "Back soon"));
    free(s); free(w.subject); free(w.text);
    o = op_new(OP_VACATION, ana);
    o->json = xstrdup("{\"isEnabled\":false}");
    engine_push(o);
    char over[2][20]; // what it was made from: one that has been written over by somebody else since is not replaced (714)
    snprintf(over[0], sizeof over[0], "%016llx", (unsigned long long)hash_str(""));
    o = op_new(OP_SIEVE, ana);
    o->parent = xstrdup(over[0]);
    o->name = xstrdup("fosta"); o->json = xstrdup("require [\"fileinto\", \"imap4flags\"];\r\nif header :contains \"subject\" \"sorted\" { addflag \"$flagged\"; fileinto \"Archive\"; }\r\n");
    snprintf(over[1], sizeof over[1], "%016llx", (unsigned long long)hash_str(o->json));
    engine_push(o);
    WAIT(engine_pending() == 0, 10);
    if (M.failed) printf("        %s\n", M.why);
    bool active = false;
    const Json *scripts = json_get(ask("ana", "SieveScript/get", "\"ids\":null"), "list");
    for (const Json *x = scripts->child; x; x = x->next) active |= str_eq(json_str(x, "name"), "fosta") && json_bool(x, "isActive", false);
    CHECK(M.failed == 0 && active);
    o = op_new(OP_SIEVE, ana);
    o->parent = xstrdup(over[1]);
    o->name = xstrdup("fosta"); o->json = xstrdup("this is no sieve {");
    engine_push(o);
    WAIT(M.failed == 1, 10);
    printf("        refused: %s\n", M.why);
    M.failed = 0;
    ask("ana", "Mailbox/set", "\"create\":{\"a\":{\"name\":\"Archive\",\"role\":\"archive\"}}");
    deliver_text("ana", "To be sorted", "x");
    WAIT(by_subject(ana, "To be sorted"), 10);
    CHECK(in_box(by_subject(ana, "To be sorted"), ROLE_ARCHIVE) && by_subject(ana, "To be sorted")->flags & F_STAR);
}
static void on_import(const char *jid, const char *err, void *user) { *(int *)user = jid ? 1 : -1; if (err) printf("        %s\n", err); }
static float up_progress;
static char up_blob[300];
static void on_upload(const char *blob, const char *err, float p, void *user) { (void)user; up_progress = p; if (blob) snprintf(up_blob, sizeof up_blob, "%s", blob); if (err) printf("        %s\n", err); }
static void files(void) {
    title("upload with progress, import of an .eml");
    size_t n = 20 << 20;
    char *big = xmalloc(n);
    random_bytes(big, n);
    double t = now_s();
    engine_upload(ana, big, n, "application/octet-stream", on_upload, NULL);
    WAIT(*up_blob, 30);
    CHECK(up_progress == 1);
    printf("        20 MB up in %.2f s\n", now_s() - t);
    Draft *d = letter(30, ana, "beka@example.org", "Large", "x");
    vec_push(&d->files, ((OutFile){.name = xstrdup("big.bin"), .type = xstrdup("application/octet-stream"), .blob = xstrdup(up_blob), .size = n}));
    send_draft(d);
    WAIT(by_subject(beka, "Large"), 30);
    Email *e = by_subject(beka, "Large");
    if (e) {
        engine_want_body(e);
        WAIT(e->body == BODY_READY, 10);
        got.done = false;
        engine_blob(beka, e->jid, e->files.v[0].blob, "big.bin", "application/octet-stream", on_blob, NULL);
        WAIT(got.done, 30);
        CHECK(got.data.n == n && !memcmp(got.data.p, big, n));
    }
    free(big);
    Buf eml = {0};
    int done = 0;
    buf_str(&eml, "From: Old <old@example.net>\r\nTo: ana@example.org\r\nSubject: Imported\r\nDate: Mon, 3 Feb 2020 10:00:00 +0400\r\n\r\nhi\r\n");
    engine_import(ana, eml.p, eml.n, box_role(ana, ROLE_INBOX)->jid, &(ImportAs){.flags = F_SEEN}, on_import, &done);
    WAIT(done, 10);
    WAIT(by_subject(ana, "Imported"), 5);
    CHECK(done == 1 && by_subject(ana, "Imported")->date == utc(2020, 2, 3, 6));
    buf_free(&eml);
}
static int control(const char *what) { char cmd[400]; snprintf(cmd, sizeof cmd, "tests/stalwart/server.sh %s %s", what, DIR_); return system(cmd); }
static int limiter(const char *rate) { // of letters from one domain to one address; NULL: off
    char cmd[1200];
    if (str_eq(getenv("STALWART_IS"), "1")) {
        snprintf(cmd, sizeof cmd, "python3 tests/stalwart/one.py limit %s %d 10", URL, rate ? atoi(rate) : 0);
        return system(cmd);
    }
    snprintf(cmd, sizeof cmd, "curl -sf -o /dev/null -u admin:admin-secret -H 'Content-Type: application/json' -d '[{\"type\":\"insert\",\"prefix\":\"queue.limiter.inbound.sender\",\"values\":"
             "[[\"enable\",\"%s\"],[\"rate\",\"%s\"],[\"key.0000\",\"sender_domain\"],[\"key.0001\",\"rcpt\"]],\"assert_empty\":false}]' %s/api/settings && curl -sf -o /dev/null -u admin:admin-secret %s/api/reload",
             rate ? "true" : "false", rate ? rate : "100000/1s", URL, URL);
    return system(cmd);
}
static void limited(void) {
    title("more letters than the server takes: they wait, and go out by themselves");
    extern atomic_int jmap_pause;
    jmap_pause = 3;
    WAIT(ready(ana) && ready(beka) && engine_pending() == 0, 20);
    CHECK(limiter("1/10s") == 0);
    int ok = M.sent_ok, no = M.sent_bad;
    for (;;) { // it counts by the clock, in tens of seconds: the first two have to be in the same ten
        struct timespec now;
        clock_gettime(CLOCK_REALTIME, &now);
        if (now.tv_sec % 10 < 3) break;
        loop_step(0.1);
    }
    send_draft(letter(20, ana, "beka@example.org", "Limited 1", "x"));
    WAIT(M.sent_ok == ok + 1, 10);
    Draft *d = letter(21, ana, "beka@example.org", "Limited 2", "x"); // dato gets it at once, beka later
    vec_push(&d->cc, ((Addr){NULL, xstrdup("dato@example.org")}));
    send_draft(d);
    WAIT(account_get(ana)->error, 10);
    printf("        %s\n", account_get(ana)->error ? account_get(ana)->error : "");
    CHECK(M.sent_ok == ok + 1 && engine_pending() == 1 && !by_subject(beka, "Limited 2"));
    WAIT(M.sent_ok == ok + 2 && by_subject(beka, "Limited 2"), 60);
    send_draft(letter(22, ana, "beka@example.org", "Limited 3", "x")); // nobody gets this one at first
    WAIT(account_get(ana)->error, 10);
    CHECK(!by_subject(ana, "Limited 3") || !in_box(by_subject(ana, "Limited 3"), ROLE_SENT));
    WAIT(M.sent_ok == ok + 3 && by_subject(beka, "Limited 3"), 60);
    CHECK(limiter(NULL) == 0);
    WAIT(!account_get(ana)->error && engine_pending() == 0, 10);
    loop_step(1);
    CHECK(M.sent_bad == no && json_get(ask("dato", "Email/query", "\"filter\":{\"subject\":\"Limited\"}"), "ids")->len == 1 && json_get(ask("beka", "Email/query", "\"filter\":{\"subject\":\"Limited\"}"), "ids")->len == 3);
    CHECK(json_get(ask("ana", "Email/query", "\"filter\":{\"subject\":\"Limited\"}"), "ids")->len == 3);
    jmap_pause = 60;
}
static void offline(void) {
    title("offline: the server stops; actions wait, also through a restart of ours");
    Email *a = by_subject(ana, "Pushed 4"), *b = by_subject(ana, "Pushed 3"), *w = by_subject(ana, "The weekly letter");
    char ida[100], idb[100], idw[100], inbox[100], trash[100], args[600];
    snprintf(ida, sizeof ida, "%s", a->jid); snprintf(idb, sizeof idb, "%s", b->jid); snprintf(idw, sizeof idw, "%s", w->jid);
    snprintf(inbox, sizeof inbox, "%s", box_role(ana, ROLE_INBOX)->jid); snprintf(trash, sizeof trash, "%s", box_role(ana, ROLE_TRASH)->jid);
    control("stop");
    WAIT(account_get(ana)->state == ACC_OFFLINE || account_get(ana)->state == ACC_ERROR, 20);
    printf("        %s\n", account_get(ana)->error);
    WAIT(!engine_online(), 20);
    keyword(ana, ida, "$flagged", true);
    move(ana, ida, inbox, "#archive");
    move(ana, idb, inbox, "#archive");
    keyword(ana, idw, "$flagged", true);
    Op *o = op_new(OP_BOX_NEW, ana);
    o->temp = ++temp; o->name = xstrdup("Made offline");
    engine_push(o);
    char ref[20];
    snprintf(ref, sizeof ref, "#%d", temp);
    move(ana, idw, NULL, ref);
    Draft *d = letter(40, ana, "beka@example.org", "Written offline", "x");
    vec_push(&d->files, ((OutFile){.name = xstrdup("a.txt"), .type = xstrdup("text/plain"), .size = 3}));
    buf_add(&d->files.v[0].data, "abc", 3);
    send_draft(d);
    loop_step(0.5);
    CHECK(engine_pending() == 7);
    restart();
    WAIT(account_get(ana) && email_count(ana) > 5 && engine_pending() == 7, 5);
    a = by_subject(ana, "Pushed 4");
    CHECK(a && a->flags & F_STAR && !in_box(a, ROLE_INBOX)); // what waits is laid over what the disk says
    // Meanwhile somebody puts one of them into the trash. We are not running then, or we could be faster
    engine_stop(); model_clear(); loop_step(0);
    control("start");
    snprintf(args, sizeof args, "\"update\":{\"%s\":{\"mailboxIds\":{\"%s\":true}}}", idb, trash);
    ask("ana", "Email/set", args);
    double t = now_s();
    engine_start();
    WAIT(account_get(ana) && account_get(ana)->state == ACC_OK && engine_pending() == 0, 60);
    printf("        everything sent %.1f s after the next start\n", now_s() - t);
    WAIT(M.sent_ok == 1 && by_subject(beka, "Written offline"), 15);
    const Json *sa = server_email("ana", ida), *sb = server_email("ana", idb), *sw = server_email("ana", idw);
    const char *arch = box_role(ana, ROLE_ARCHIVE)->jid;
    CHECK(json_path(sa, "keywords/$flagged") && json_get(sa, "mailboxIds")->len == 1 && json_get(json_get(sa, "mailboxIds"), arch));
    CHECK(json_get(sb, "mailboxIds")->len == 1 && json_get(json_get(sb, "mailboxIds"), arch));
    CHECK(json_path(sw, "keywords/$flagged") && json_get(sw, "mailboxIds")->len == 2);
    CHECK(M.failed == 0 && server_count("beka", "Written offline") == 1);
}
static void crash(void) { // killed while sending, again and again: each letter arrives exactly once
    title("kill -9 while sending: nothing lost, nothing twice");
    char doubts[300];
    snprintf(doubts, sizeof doubts, "%s/doubts", DIR_);
    write_file(doubts, "", 0, 0600);
    doubt_file = doubts;
    engine_stop();
    model_clear();
    loop_step(0);
    enum { LETTERS = 24 };
    int next = 0;
    bool sure[LETTERS] = {0}; // it was pushed for certain, and not only about to be
    for (int round = 0; round < 60 && next < LETTERS; round++) {
        int fd[2];
        CHECK(!pipe(fd));
        fflush(stdout);
        pid_t p = fork();
        if (!p) {
            close(fd[0]);
            M.thread = pthread_self();
            mail_files_begin(); // as main.c: what a slow disk had not taken when the last one was killed
            engine_start();
            for (int i = next; i < LETTERS; i++) {
                char s[40];
                snprintf(s, sizeof s, "Crash %d", i);
                if (write(fd[1], "a", 1) < 0) _exit(1);
                temp = 1000 + i - 1; // each letter has a number of its own, in every run
                send_draft(letter(100 + i, ana, "beka@example.org", s, "x"));
                if (write(fd[1], "p", 1) < 0) _exit(1);
                loop_step(0.03);
            }
            close(fd[1]);
            for (;;) loop_step(1);
        }
        close(fd[1]);
        int take = 1 + rand() % 3;
        char c;
        for (int had = 0; had < take && read(fd[0], &c, 1) == 1;) if (c == 'p') { sure[next++] = true; had++; }
        usleep((useconds_t)(rand() % 120000));
        kill(p, SIGKILL);
        bool about = false;
        while (read(fd[0], &c, 1) == 1) { about = c == 'a'; if (c == 'p') sure[next++] = true; }
        next += about;
        close(fd[0]);
        waitpid(p, NULL, 0);
    }
    mail_files_begin();
    engine_start();
    WAIT(account_get(ana) && account_get(ana)->state == ACC_OK && engine_pending() == 0, 60);
    int once = 0, twice = 0, none = 0, asked = 0;
    Buf told = {0};
    read_file(doubts, &told);
    doubt_file = NULL;
    loop_step(1);
    int count[LETTERS];
    for (int i = 0; i < LETTERS; i++) { char t[40]; snprintf(t, sizeof t, "Crash %d", i); count[i] = server_count("beka", t); if (count[i] != 1) printf("        %s%s: beka %d, ana %d\n", t, sure[i] ? "" : " (perhaps never pushed)", count[i], server_count("ana", t)); }
    for (int i = 0; i < LETTERS; i++) {
        char number[20];
        snprintf(number, sizeof number, "[%d]", 1000 + i);
        bool doubt = told.p && strstr(told.p, number); // the person is asked about it, and has it in the outbox
        asked += doubt;
        if (count[i] == 1) once++; else if (count[i]) twice++; else none += sure[i] && !doubt;
    }
    if (none) printf("        in doubt: %s\n", told.p ? told.p : "nobody");
    buf_free(&told);
    printf("        %d letters once, %d more than once, %d pushed but never; the person is asked about %d\n", once, twice, none, asked);
    CHECK(twice == 0 && none == 0);
}
static void big(void) {
    title("a mailbox of 20 000 letters");
    int id = add("big");
    double t = now_s();
    WAIT(email_count(id) >= 50, 20);
    double first = now_s() - t;
    double longest = 0;
    while (now_s() < t + 180 && !(account_get(id)->sync >= 1 && account_get(id)->state == ACC_OK)) { double s = now_s(); loop_step(0); longest = MAX(longest, now_s() - s); usleep(1000); }
    printf("        the first 50 after %.2f s, all %d after %.1f s; the interface never waited longer than %.0f ms\n", first, email_count(id), now_s() - t, longest * 1000);
    CHECK(email_count(id) >= 20000);
    engine_stop();
    model_clear();
    loop_step(0);
    t = now_s();
    engine_start();
    WAIT(email_count(id) >= 20000, 10);
    printf("        again from the disk after %.0f ms\n", (now_s() - t) * 1000);
    WAIT(account_get(id)->state == ACC_OK, 10);
    // All of them read at once
    Op *o = op_new(OP_KEYWORDS, id);
    for (int i = 0; i < M.emails.n; i++) if (M.emails.v[i] && M.emails.v[i]->account == id) op_id(o, &o->jids, &o->n, o->account, M.emails.v[i]->jid);
    op_word(o, &o->add, &o->n_add, "$seen");
    M.failed = 0;
    t = now_s();
    engine_push(o);
    WAIT(engine_pending() == 0, 180);
    CHECK(!M.failed);
    printf("        20 000 marked as read in %.1f s\n", now_s() - t);
    WAIT(box_role(id, ROLE_INBOX)->unread == 0, 30);
    if (box_role(id, ROLE_INBOX)->unread) { Buf q = {0}; json_write(json_get(ask("big", "Mailbox/get", "\"ids\":null,\"properties\":[\"role\",\"unreadEmails\"]"), "list"), &q); printf("        here %d, there %s\n", box_role(id, ROLE_INBOX)->unread, q.p); buf_free(&q); }
    engine_remove_account(id);
}
static void removing(void) {
    title("a password that has changed, and an account that goes");
    int id = engine_add_account("ana@example.org", "", URL, "", "wrong", false);
    CHECK(id == ana);
    WAIT(account_get(ana)->state == ACC_AUTH, 20);
    printf("        %s\n", account_get(ana)->error);
    CHECK(add("ana") == ana);
    WAIT(account_get(ana)->state == ACC_OK, 20);
    char path[1200];
    snprintf(path, sizeof path, "%s/mail-%d.log", dir_data(), beka);
    CHECK(!access(path, F_OK));
    engine_remove_account(beka);
    engine_stop();
    CHECK(access(path, F_OK));
    model_clear();
}
int main(int argc, char **argv) {
    URL = getenv("URL"); URLS = getenv("URLS"); DIR_ = getenv("DIR");
    if (!URL || !DIR_) die("run me through tests/stalwart/run.sh");
    const char *only = argc > 1 ? argv[1] : "";
    started = now_s();
    M.thread = pthread_self();
    loop_init();
    srand(5);
    if (getenv("ONLY_CRASH")) { srand((unsigned)atoi(getenv("ONLY_CRASH"))); setup(); first_sync(); crash(); engine_stop(); model_clear(); goto end; }
    if (getenv("ONLY_BACK")) { setup(); first_sync(); there_and_back(); engine_stop(); model_clear(); goto end; }
    if (str_eq(only, "big")) { big(); engine_stop(); model_clear(); goto end; }
    setup(); first_sync(); bodies(); push(); flags(); boxes(); sending(); drafts(); undo(); searching(); calendar(); there_and_back(); contacts(); account_things(); files(); sharing(); oauth(); limited(); offline(); crash();
    if (!str_eq(only, "quick")) big();
    removing();
end:
    loop_step(0);
    arena_free(&A);
    buf_free(&got.data);
    printf(bad ? "%d wrong\n" : "live: good\n", bad);
    return bad != 0;
}
