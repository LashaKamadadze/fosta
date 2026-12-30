// uses: base/base.c base/loop.c app/calendar_remind.c app/calendar_date.c app/settings.c app/tr.c app/tr_ka.c pim/zone.c pim/ics_line.c pim/charset.c
// Reminders without a window: on time, once, snoozed, after a change, and not for what was declined.
#include "app/calendar.h"
#include "app/shell.h"
#include "steady.h"
#include "sys/sys.h"
#include <time.h>

// ── A calendar and a desktop of our own ─────────────────────────
App app; // app.ui is NULL: the window is closed
CalView cal;
static CalEvent ev[6];
static int n_ev, raised, shown_at;
static u64 version = 1;
static struct { char title[64], body[256], actions[256]; void (*fn)(const char *, const char *, const char *, void *); void *user; } note[32];
static int notes;
int notify(const Note *n, void (*fn)(const char *, const char *, const char *, void *), void *user) {
    if (notes == 32) abort();
    snprintf(note[notes].title, 64, "%s", n->title);
    snprintf(note[notes].body, 256, "%s", n->body);
    for (int i = 0; n->actions[i]; i++) snprintf(note[notes].actions + strlen(note[notes].actions), 256 - strlen(note[notes].actions), "%s|", n->actions[i]);
    note[notes].fn = fn;
    note[notes].user = user;
    return ++notes;
}
u64 mail_version(void) { return version; }
CalEvent *event_get(int id) { return id > 0 && id <= n_ev ? &ev[id - 1] : NULL; }
int cal_range(i64 from, i64 to, Occurrence *out, int max) {
    int k = 0;
    for (int i = 0; i < n_ev && k < max; i++) if (ev[i].start < to && ev[i].end > from) out[k++] = (Occurrence){i + 1, ev[i].start, ev[i].end};
    return k;
}
const char *event_title(const CalEvent *e) { return e->title; }
void app_raise(const char *token) { (void)token; raised++; }
void calendar_show(i64 t) { shown_at = (int)(t & 0xffffff); }
void open_uri(const char *u, const char *t) { (void)u; (void)t; }

static int bad;
#define CHECK(c) do { if (!(c)) { bad++; printf("%s:%d: %s (%d notes, last \"%s\" \"%s\")\n", __FILE__, __LINE__, #c, notes, notes ? note[notes - 1].title : "", notes ? note[notes - 1].body : ""); } } while (0)
static CalEvent *add(const char *title, i64 start, int minutes_before) {
    CalEvent *e = &ev[n_ev++];
    *e = (CalEvent){.id = n_ev, .title = (char *)title, .start = start, .end = start + 3600, .busy = true};
    vec_push(&e->alarms, minutes_before);
    version++;
    return e;
}
static void run(double seconds) { for (double end = now_s() + seconds; now_s() < end;) loop_step(MIN(.05, end - now_s())); }

int main(void) {
    loop_init();
    strcpy(cfg.language, "en");
    cfg.clock24 = cfg.notify = true, cfg.notify_shows = 1;
    i64 now = time(NULL);
    while (time(NULL) == now) loop_step(.002); // from the beginning of a second, or two seconds may be little more than one
    now = time(NULL);
    ev[0].place = NULL;
    add("Long past", now - 7200, 10);
    add("Soon", now + 602, 10)->place = "Studio"; // due in two seconds
    add("No thanks", now + 602, 10)->my_status = 2;
    calendar_start();
    calendar_start(); // twice does no harm
    for (int before = 0; time(NULL) < now + 2; before = notes) { CHECK(before == 0); loop_step(.05); } // nothing before its time
    CHECK(COMES(notes));
    CHECK(notes == 1 && !strcmp(note[0].title, "Soon") && strstr(note[0].body, "Begins in 10 min") && strstr(note[0].body, "Studio") && strstr(note[0].actions, "snooze5"));
    // A change of anything looks again, but tells nothing twice
    version++;
    run(1.6);
    CHECK(notes == 1);
    // One that is added late is told at once
    add("Added", now + 120, 10);
    CHECK(COMES(notes == 2) && !strcmp(note[1].title, "Added"));
    if (notes < 2) { puts("nobody is told: nothing to go on with"); return 1; }
    // Snoozed for no less than it says; a click opens the window at that time
    note[0].fn("snooze5", NULL, NULL, note[0].user);
    note[1].fn("default", "token", NULL, note[1].user);
    note[1].fn("default", "token", NULL, note[1].user); // answered twice: harmless
    CHECK(raised == 2 && shown_at == (int)((now + 120) & 0xffffff) && cal.event == 4);
    run(1.2);
    CHECK(notes == 2);
    // Locked, or without previews: nobody reads the title over a shoulder
    app.locked = true;
    add("Secret", now + 60, 5);
    CHECK(COMES(notes == 3) && !strcmp(note[2].title, "Reminder") && !note[2].body[0]);
    // Switched off
    app.locked = false;
    cfg.notify = false;
    add("Quiet", now + 60, 5);
    run(2.2);
    CHECK(notes == 3);
    for (int i = 0; i < n_ev; i++) vec_free(&ev[i].alarms);
    printf(bad ? "%d failures\n" : "remind ok\n", bad);
    return bad != 0;
}
