// uses: base/*.c mail/*.c net/*.c crypto/*.c draw/image*.c sys/box.c sys/box_image.c sys/box_lock.c draw/inflate.c pim/*.c sys/secret.c sys/conn.c sys/wire.c sys/dh.c sys/tpm.c app/settings.c app/tr.c app/tr_ka.c
// The real model on the real engine against the real server, only through
// mail.h: that the two halves mean the same things.
#include "base/loop.h"
#include "mail/mail.h"
#include "mail/engine.h"
#include "mail/jmap_map.h"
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
static void set_title(CalEvent *e, const char *s) { free(e->title); e->title = xstrdup(s); }
static char *plan_there(int account, const char *uid) { const int id = event_find(account, uid, 0); return id ? engine_object(account, "CalendarEvent", event_get(id)->jid) : NULL; }
static bool plan_has(int account, const char *uid, const char *what) { char *j = plan_there(account, uid); const bool has = j && strstr(j, what); free(j); return has; }
static void patch_there(int account, const char *uid, const char *json) { // as another program would write it
    Op *o = op_new(OP_PUT, account);
    o->kind = xstrdup("CalendarEvent"); o->quiet = true; o->json = xstrdup(json);
    op_id(o, &o->jids, &o->n, account, event_get(event_find(account, uid, 0))->jid);
    engine_push(o);
}
static int plan_calendar(int account) { for (int i = 0; i < cal_count(); i++) if (cal_at(i)->account == account) return cal_at(i)->id; return 0; }
static int plan_with_beka(int ana, int beka, const char *uid, char *rule) { // she has said yes; its number in the calendar of ana
    CalEvent ev = {.title = "Plan", .uid = (char *)uid, .start = 1799056800, .end = 1799060400, .busy = true, .calendar = plan_calendar(ana), .rrule = rule};
    vec_push(&ev.guests, ((Guest){.name = xstrdup("Beka"), .email = xstrdup("beka@example.org")}));
    event_organise(&ev);
    const int id = event_save(&ev, 0, 0);
    for (int i = 0; i < ev.guests.n; i++) free(ev.guests.v[i].name), free(ev.guests.v[i].email);
    vec_free(&ev.guests);
    WAIT(in_order(ana) && event_find(beka, uid, 0), 20);
    CHECK(event_answer(event_find(beka, uid, 0), 1, NULL));
    return id;
}
static int plan_said(int id) { const CalEvent *e = event_get(id); for (int i = 0; e && i < e->guests.n; i++) if (str_eq(e->guests.v[i].email, "beka@example.org")) return e->guests.v[i].status; return -1; }
static int plan_shown(int account, const char *title, i64 from) { // how often it stands in her calendar on this day
    static Occurrence o[200];
    int n = 0;
    for (int i = 0, k = cal_range(from, from + 86400, o, COUNT(o)); i < k; i++) { const CalEvent *e = event_get(o[i].event); n += cal_get(e->calendar)->account == account && !e->cancelled && str_eq(e->title, title); }
    return n;
}
static char *plan_letters(int account, const char *with) { // what came to her about it, the newest first
    static char out[3000];
    const List l = mail_list(&(Query){.box = box_role(account, ROLE_INBOX)->id});
    size_t n = 0;
    *out = 0;
    for (int i = 0; i < l.n; i++) if (strstr(email_get(l.v[i])->subject, with)) n += (size_t)snprintf(out + n, n < sizeof out ? sizeof out - n : 0, "    %s\n", email_get(l.v[i])->subject);
    return out;
}
static i64 plan_day_heard(int account) { // when the day is of which the newest letter speaks; -1: it is called off
    const List l = mail_list(&(Query){.box = box_role(account, ROLE_INBOX)->id});
    int newest = 0;
    for (int i = 0; i < l.n; i++) if (strstr(email_get(l.v[i])->subject, "Plan") && (!newest || email_get(l.v[i])->date > email_get(newest)->date || (email_get(l.v[i])->date == email_get(newest)->date && l.v[i] > newest))) newest = l.v[i];
    CalEvent v = {0};
    char method[16] = "";
    if (!newest || !WAIT(event_from_email(newest, &v, method), 10)) return 0;
    printf("  %s: %s, %d days beside it, starts %lld, day %lld, asked %d\n", email_get(newest)->subject, method, event_letter_days(&v), (long long)v.start, (long long)v.recurrence, event_me(&v) ? event_me(&v)->status : -1);
    const i64 at = v.cancelled || str_eq(method, "CANCEL") ? -1 : !v.recurrence && event_letter_days(&v) ? 0 : v.start; // 0: Stalwart 0.15 tells of the whole series, with each changed day beside it (1105). Whether they are right is seen in meetings.py
    event_clear(&v); free(v.jid);
    return at;
}
static void rests(int a, int b, double secs) { // so long after the last order is through, for letters about one meeting go four seconds apart (1080); 40 at most
    for (double end = now_s() + secs, most = now_s() + 40; now_s() < end && now_s() < most; loop_step(.02)) if (!in_order(a) || !in_order(b)) end = now_s() + secs;
}
// 940 to 944: a meeting with a file in it is changed, called off, and Undo: its guest hears that it takes place after all, and all of it is there again
static void called_off_and_on(int ana, int beka) {
    const i64 DAY0 = 1799056800 / 86400 * 86400;
    const bool one = str_eq(getenv("STALWART_IS"), "1"); // 0.15 does not put into her calendar what comes after her answer: there only the letters count
    int id = plan_with_beka(ana, beka, "plan-1", NULL);
    WAIT(plan_said(id) == 1, 20);
    patch_there(ana, "plan-1", "{\"color\":\"teal\",\"links\":{\"f\":{\"@type\":\"Link\",\"href\":\"data:text/plain;base64,aGVsbG8gZmlsZQ==\",\"contentType\":\"text/plain\",\"title\":\"plan.txt\"}}}");
    WAIT(in_order(ana) && plan_has(ana, "plan-1", "teal") && plan_has(ana, "plan-1", "plan.txt"), 15);
    for (int i = 0; i < 3; i++) {
        CalEvent *t = event_copy(event_get(id));
        t->start += 3600; t->end += 3600;
        event_save(t, 0, 0); event_free(t);
        WAIT(in_order(ana), 15);
    }
    const CalEvent *there = NULL;
    WAIT((there = event_get(event_find(beka, "plan-1", 0))) && there->start == 1799056800 + 3 * 3600 && !plan_said(id), 15);
    CHECK(event_answer(there->id, 1, NULL)); // who has said yes is not invited to an event that is made: Undo has to ask her anew
    WAIT(plan_said(id) == 1, 20);
    event_delete(id, 0, 0);
    WAIT(in_order(ana) && !plan_shown(beka, "Plan", DAY0), 20);
    CHECK(act_undo(NULL, 0));
    WAIT(in_order(ana) && plan_shown(ana, "Plan", DAY0), 15);
    if (!WAIT(plan_shown(beka, "Plan", DAY0), 20)) printf("  she has heard:\n%s", plan_letters(beka, "Plan"));
    char *j = plan_there(ana, "plan-1");
    CHECK(j && strstr(j, "teal") && strstr(j, "plan.txt"));
    free(j);
    // One day of a series goes to another hour and back, by Undo and by hand
    char rule[] = "FREQ=DAILY;COUNT=6";
    id = plan_with_beka(ana, beka, "plan-2", rule);
    WAIT(plan_said(id) == 1 && plan_shown(beka, "Plan", DAY0 + 2 * 86400) == 1, 20);
    for (int k = 0; k < 2; k++) {
        const i64 day = 1799056800 + (2 + k) * 86400;
        CalEvent *t = event_copy(event_get(id));
        t->start = day + 7200; t->end = t->start + 3600;
        event_save(t, 1, day); event_free(t);
        rests(ana, beka, 3);
        const i64 heard = plan_day_heard(beka);
        CHECK(heard == day + 7200 || (!heard && !one));
        if (k) { t = event_copy(event_get(event_find(ana, "plan-2", day))); t->start = day; t->end = day + 3600; event_save(t, 0, 0); event_free(t); } else CHECK(act_undo(NULL, 0));
        rests(ana, beka, 3);
        const i64 last = plan_day_heard(beka);
        if (last != day && (last || one)) { bad++; printf("  the last that she has heard of day %d is another time; she has heard:\n%s", 2 + k, plan_letters(beka, "Plan")); }
        if (one && plan_shown(beka, "Plan", DAY0 + (2 + k) * 86400) != 1) { bad++; printf("  it is not in her calendar on day %d; she has heard:\n%s", 2 + k, plan_letters(beka, "Plan")); }
    }
    event_delete(id, 1, 1799056800 + 4 * 86400); // which must not take the others with it
    rests(ana, beka, 3);
    for (int k = 2; one && k < 5; k++) if (plan_shown(beka, "Plan", DAY0 + k * 86400) != (k < 4)) { bad++; printf("  day %d is there %d times; she has heard:\n%s", k, plan_shown(beka, "Plan", DAY0 + k * 86400), plan_letters(beka, "Plan")); }
    // The later days become a series of their own
    CalEvent *t = event_copy(event_get(id));
    t->start = 1799056800 + 5 * 86400; t->end = t->start + 3600; set_title(t, "Other");
    event_save(t, 2, t->start); event_free(t);
    WAIT(in_order(ana) && plan_shown(ana, "Other", DAY0 + 5 * 86400) == 1, 10);
    if (!WAIT(plan_shown(beka, "Other", DAY0 + 5 * 86400) == 1, 20)) printf("  she has heard:\n%s", plan_letters(beka, ""));
    // 953: one day with a file of its own is deleted, and Undo: the file is there again, though the server had thrown it away with the day
    char five[] = "FREQ=DAILY;COUNT=5";
    CalEvent alone = {.title = "Alone", .uid = "plan-4", .start = 1799056800, .end = 1799060400, .busy = true, .calendar = plan_calendar(ana), .rrule = five};
    id = event_save(&alone, 0, 0);
    WAIT(in_order(ana) && plan_has(ana, "plan-4", "Alone"), 15);
    t = event_copy(event_get(id));
    const i64 its = 1799056800 + 2 * 86400;
    t->start = its + 3600; t->end = t->start + 3600; set_title(t, "Theirs");
    event_save(t, 1, its); event_free(t);
    rests(ana, beka, 2);
    char name[24], order4[500];
    time_iso(name, its + 4 * 3600); name[19] = 0; // by the clock of Tbilisi
    snprintf(order4, sizeof order4, "{\"recurrenceOverrides/%s/links\":{\"f\":{\"@type\":\"Link\",\"href\":\"data:text/plain;base64,aGVsbG8gZmlsZQ==\",\"contentType\":\"text/plain\",\"title\":\"day.txt\"}},\"recurrenceOverrides/%s/color\":\"teal\"}", name, name);
    patch_there(ana, "plan-4", order4);
    rests(ana, beka, 2);
    CHECK(plan_has(ana, "plan-4", "day.txt") && plan_has(ana, "plan-4", "teal"));
    event_delete(event_find(ana, "plan-4", its), 1, its);
    rests(ana, beka, 2);
    CHECK(!plan_has(ana, "plan-4", "day.txt"));
    act_undo(NULL, 0);
    rests(ana, beka, 2);
    CHECK(plan_has(ana, "plan-4", "day.txt") && plan_has(ana, "plan-4", "teal") && plan_has(ana, "plan-4", "Theirs"));
    if (one) CHECK(plan_has(ana, "plan-4", "blobId")); // the bytes themselves, not an address
    for (int i = 0; i < account_count(); i++) if (account_at(i)->error) { printf("  %s\n", account_at(i)->error); bad++; }
    // 948: another program writes the list of guests anew, with other names in it, and in the same moment the meeting is moved here: the order was made for the old names
    id = plan_with_beka(ana, beka, "plan-3", NULL);
    WAIT(plan_said(id) == 1, 20);
    rests(ana, beka, 1);
    char order[2000];
    snprintf(order, sizeof order,
             "python3 -c \"import json,os,base64,urllib.request as u\n"
             "h={'Authorization':'Basic '+base64.b64encode(b'ana:ana-secret').decode(),'Content-Type':'application/json'}\n"
             "g=lambda p,d=None: json.load(u.urlopen(u.Request(os.environ['URL']+p,d,h)))\n"
             "a=g('/jmap/session')['primaryAccounts']['urn:ietf:params:jmap:mail']\n"
             "w=lambda n,s,**r: {'@type':'Participant','name':n,'calendarAddress':'mailto:'+n+'@example.org','roles':{'attendee':True,**r},'participationStatus':s}\n"
             "r=g('/jmap/',json.dumps({'using':['urn:ietf:params:jmap:core','urn:ietf:params:jmap:calendars'],'methodCalls':[['CalendarEvent/set',{'accountId':a,'update':{'%s':{'participants':{'x1':w('ana','accepted',owner=True),'x2':w('dato','accepted'),'x3':w('beka','accepted')}}}},'0']]}).encode())\n"
             "assert r['methodResponses'][0][1].get('updated'),r\"", event_get(id)->jid);
    CHECK(system(order) == 0);
    t = event_copy(event_get(id));
    t->start += 7200; t->end += 7200;
    event_save(t, 0, 0); event_free(t);
    rests(ana, beka, 3);
    CHECK(event_get(id)->start == 1799056800 + 7200 && plan_said(id) == 0 && plan_has(ana, "plan-3", "dato@example.org"));
    for (int i = 0; i < event_get(id)->guests.n; i++) CHECK(!str_eq(event_get(id)->guests.v[i].email, "dato@example.org") || event_get(id)->guests.v[i].status == 1);
    for (int i = 0; i < account_count(); i++) if (account_at(i)->error) { printf("  %s\n", account_at(i)->error); bad++; }
}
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

    printf("called off, and on again\n");
    called_off_and_on(ana, beka);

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
