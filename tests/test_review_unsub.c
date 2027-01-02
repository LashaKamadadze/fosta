// uses: app/[b-l]*.c app/[n-r]*.c app/se*.c app/sh*.c app/si*.c app/[t-z]*.c base/*.c crypto/*.c draw/*.c font/*.c html/*.c mail/[b-z]*.c net/*.c pim/*.c sys/*.c ui/*.c wl/*.c
// "Unsubscribe" sends a letter in the user's name that the sender of another letter
// has written. What may he make us say, and to whom?
#include "mail/mail.h"
static int caught(const Draft *d, double wait);
#define mail_send caught
#include "../src/mail/act.c"
#undef mail_send
#include "app/app.h"
#include "app_alone.h"
#include "review.h"

void app_notify_clear(void) {}

static char sent[2000], as[200]; // as: whose name it carries
static int caught(const Draft *d, double wait) {
    (void)wait;
    snprintf(sent, sizeof sent, "to=%d:%s cc=%d bcc=%d files=%d subject=%s text=%s", d->to.n, d->to.n ? d->to.v[0].email : "", d->cc.n, d->bcc.n, d->files.n, d->subject, d->text);
    const Account *a = account_get(d->account);
    *as = 0;
    for (int i = 0; a && i < a->identities.n; i++) if (str_eq(a->identities.v[i].id, d->identity)) snprintf(as, sizeof as, "%s", a->identities.v[i].email);
    return 1;
}
static void told(bool ok, const char *text, void *user) { (void)text; *(int *)user = ok ? 1 : 2; }
static const char *unsubscribe(const char *header) {
    Email *e = NULL;
    for (int i = 1; !e && i < 5000; i++) e = email_get(i);
    free(e->list_unsub); free(e->list_unsub_post);
    e->list_unsub = xstrdup(header);
    e->list_unsub_post = NULL;
    static int state;
    *sent = 0;
    m.demo = false;
    act_unsubscribe(e->id, told, &state);
    m.demo = true;
    return sent;
}
int main(void) {
    char dir[] = "/tmp/fosta-review-XXXXXX", cmd[100];
    if (!mkdtemp(dir)) return 1;
    const char *vars[] = {"HOME", "XDG_DATA_HOME", "XDG_CONFIG_HOME", "XDG_CACHE_HOME", "XDG_RUNTIME_DIR"};
    for (int i = 0; i < COUNT(vars); i++) setenv(vars[i], dir, 1);
    setenv("DBUS_SESSION_BUS_ADDRESS", "unix:path=/nonexistent", 1);
    loop_init();
    mail_init(true);
    HOLDS(str_eq(unsubscribe("<mailto:leave@list.test>"), "to=1:leave@list.test cc=0 bcc=0 files=0 subject=unsubscribe text=unsubscribe"), "the plain case");
    HOLDS(strstr(unsubscribe("<mailto:l@list.test?subject=unsubscribe%20news-42&body=aXs81>"), "subject=unsubscribe news-42 text=aXs81"), "the codes of a list");
    int to_press = 0; // the list knows only the address it writes to, and learns no other one of ours (659)
    for (int i = 1; !to_press && i < 5000; i++) { Email *e = email_get(i); if (e) to_press = i, addrs_free(&e->to), addrs_free(&e->cc), e->to = e->cc = (Addrs){0}, addr_push(&e->to, NULL, "press@kobalia.example"); }
    unsubscribe("<mailto:leave@list.test>");
    HOLDS(str_eq(as, "press@kobalia.example"), "a list is told another address than the one it writes to");
    const char *s = unsubscribe("<mailto:boss@work.test,press@paper.test?cc=a@b.test&bcc=c@d.test&subject=I%20quit&body=You%20are%20all%0Aidiots>");
    HOLDS(strstr(s, "to=1:") && strstr(s, "cc=0 bcc=0") && !strstr(s, "quit") && !strstr(s, "idiots"), "a stranger's words go out in the user's name with one click");
    HOLDS(!*unsubscribe("<http://list.test/x>") && !*unsubscribe("<javascript:x>") && !*unsubscribe("<https://list.test/x>"), "nothing is sent for a web page");
    mail_shutdown();
    snprintf(cmd, sizeof cmd, "rm -rf %s", dir);
    if (system(cmd)) puts("could not clean up");
    return review_end();
}
