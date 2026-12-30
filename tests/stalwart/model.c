// uses: base/*.c mail/*.c net/*.c crypto/*.c draw/image*.c sys/box.c sys/box_image.c sys/box_lock.c draw/inflate.c pim/*.c sys/secret.c sys/conn.c sys/wire.c sys/dh.c sys/tpm.c app/settings.c app/tr.c app/tr_ka.c
// The real model on the real engine against the real server, only through
// mail.h: that the two halves mean the same things.
#include "base/loop.h"
#include "mail/mail.h"
#include <time.h>
#include <unistd.h>

void sys_on_keyring(void (*fn)(void *user), void *user) { (void)fn; (void)user; } // no bus here, and no browser
void open_uri(const char *uri, const char *token) { (void)uri; (void)token; }
static int bad;
#define CHECK(c) ((c) ? (void)0 : (void)(bad++, printf("  line %d: %s\n", __LINE__, #c), fflush(stdout)))
#define WAIT(c, secs) ({ double end_ = now_s() + (secs); while (!(c) && now_s() < end_) loop_step(0.02); bool ok_ = (c); if (!ok_) { bad++; printf("  line %d: waited %.0f s for %s\n", __LINE__, (double)(secs), #c); fflush(stdout); } ok_; })

static Email *find(int account, Role role, const char *subject) {
    Mailbox *b = box_role(account, role);
    if (!b) return NULL;
    Query q = {.box = b->id};
    List l = mail_list(&q);
    for (int i = 0; i < l.n; i++) if (str_eq(email_get(l.v[i])->subject, subject)) return email_get(l.v[i]);
    return NULL;
}
static bool in_order(int account) { Account *a = account_get(account); return a && a->state == ACC_OK && a->sync >= 1 && mail_pending() == 0; }
static int add(const char *user) {
    char mail[60], secret[60];
    snprintf(mail, sizeof mail, "%s@example.org", user);
    snprintf(secret, sizeof secret, "%s-secret", user);
    return account_add(mail, "", getenv("URLS"), mail, secret, false);
}
static Draft letter(int account, const char *to, const char *subject) {
    Draft d = {.account = account, .subject = xstrdup(subject), .html = xstrdup("<p>Hello</p>"), .text = xstrdup("Hello")};
    vec_push(&d.to, ((Addr){NULL, xstrdup(to)}));
    return d;
}
static void deliver(const char *to, const char *file) { char c[300]; snprintf(c, sizeof c, "tests/stalwart/deliver.sh %s@example.org %s", to, file); CHECK(system(c) == 0); }
static int news;
static void on_new(const Email *e, void *user) { (void)e; (void)user; news++; }

int main(void) {
    loop_init();
    mail_on_new(on_new, NULL);
    mail_init(false);
    CHECK(account_count() == 0);
    deliver("ana", "tests/stalwart/mail/list.eml");
    int ana = add("ana"), beka = add("beka");
    WAIT(in_order(ana) && in_order(beka) && find(ana, ROLE_INBOX, "The weekly letter"), 30);

    printf("acting\n");
    Email *e = find(ana, ROLE_INBOX, "The weekly letter");
    if (!e) return 1;
    int id = e->id;
    act_flag(&id, 1, F_STAR, true);
    int work = label_create("Work", 0);
    act_label(&id, 1, work, true);
    act_archive(&id, 1); // the server has no archive yet
    WAIT(in_order(ana) && find(ana, ROLE_ARCHIVE, "The weekly letter") && *box_role(ana, ROLE_ARCHIVE)->jid != '#', 15);
    char what[100];
    CHECK(act_undo(what, sizeof what));
    WAIT(in_order(ana) && find(ana, ROLE_INBOX, "The weekly letter") && !find(ana, ROLE_ARCHIVE, "The weekly letter"), 15);
    act_snooze(&id, 1, (i64)time(NULL) + 86400);
    WAIT(in_order(ana) && find(ana, ROLE_SNOOZED, "The weekly letter"), 15);
    act_snooze(&id, 1, 0);
    WAIT(in_order(ana) && find(ana, ROLE_INBOX, "The weekly letter"), 15);
    int box = box_create(ana, "Papers", 0);
    act_move(&id, 1, box); // at once, before the server knows it
    WAIT(in_order(ana) && *box_get(box)->jid != '#' && email_get(id)->boxes.v[0] == box, 15);

    printf("writing\n");
    Draft d = letter(ana, "beka@example.org", "Through the model");
    int out = mail_send(&d, 2);
    CHECK(out > 0);
    WAIT(find(beka, ROLE_INBOX, "Through the model") && in_order(ana), 20);
    CHECK(news >= 1 && find(ana, ROLE_SENT, "Through the model") && outbox_count() == 0);
    draft_free(&d);
    d = letter(ana, "beka@example.org", "Called back");
    out = mail_send(&d, 5);
    Draft again = {0};
    loop_step(0.2);
    CHECK(mail_unsend(out, &again) && str_eq(again.subject, "Called back"));
    draft_free(&d); draft_free(&again);
    d = (Draft){0};
    draft_reply(find(beka, ROLE_INBOX, "Through the model")->id, false, NULL, &d);
    CHECK(d.to.n == 1 && str_eq(d.to.v[0].email, "ana@example.org"));
    out = mail_send(&d, 0);
    draft_free(&d);
    WAIT(find(ana, ROLE_INBOX, "Re: Through the model") && find(beka, ROLE_INBOX, "Through the model")->flags & F_ANSWERED, 20);
    CHECK(find(ana, ROLE_INBOX, "Re: Through the model")->thread == find(ana, ROLE_SENT, "Through the model")->thread);

    printf("the body, a search, an event, a contact\n");
    mail_want_body(id);
    WAIT(email_get(id)->body == BODY_READY && str_ifind(email_get(id)->html, "News"), 10);
    Query q = {.search = "weekly"};
    WAIT((mail_list(&q), mail_list(&q).n >= 1), 10);
    CalEvent ev = {.title = xstrdup("Walk"), .start = 1799000000, .end = 1799003600, .busy = true, .calendar = cal_count() ? cal_at(0)->id : 0};
    int event = event_save(&ev, 0, 0);
    Contact c = {.account = ana, .name = xstrdup("Eka")};
    vec_push(&c.emails, ((Field){xstrdup("work"), xstrdup("eka@example.net")}));
    int contact = contact_save(&c);
    WAIT(in_order(ana) && event_get(event) && *event_get(event)->jid != '#' && contact_get(contact) && *contact_get(contact)->jid != '#', 15);
    for (int i = 0; i < account_count(); i++) if (account_at(i)->error) { printf("  %s\n", account_at(i)->error); bad++; }
    free(ev.title); free(c.name); free(c.emails.v[0].label); free(c.emails.v[0].value); vec_free(&c.emails);

    printf("after a restart\n");
    mail_shutdown();
    mail_init(false);
    WAIT(find(ana, ROLE_SENT, "Through the model") && in_order(ana) && in_order(beka), 15);
    e = NULL;
    for (int i = 0; i < box_count(); i++) if (str_eq(box_at(i)->name, "Papers")) { Query p = {.box = box_at(i)->id}; List l = mail_list(&p); if (l.n == 1) e = email_get(l.v[0]); }
    CHECK(e && e->flags & F_STAR && e->labels.n == 1 && label_get(e->labels.v[0]) && str_eq(label_get(e->labels.v[0])->name, "Work"));
    CHECK(contact_by_email("eka@example.net") && cal_count() >= 1);
    mail_shutdown();
    loop_step(0);
    printf(bad ? "%d wrong\n" : "model on engine: good\n", bad);
    return bad != 0;
}
