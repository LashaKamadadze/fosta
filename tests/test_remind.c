// uses: base/base.c base/loop.c app/calendar_remind.c app/calendar_date.c app/settings.c app/tr.c app/tr_ka.c pim/zone.c pim/ics_line.c pim/charset.c
// Reminders without a window: on time, once, snoozed, after a change, and not for what was declined.
#include "app/calendar.h"
#include "app/shell.h"
#include "steady.h"
#include "sys/sys.h"
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/timerfd.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

// ── A clock that can be put forward, as if the machine had slept ─
static i64 slept;
time_t time(time_t *out) {
    struct timespec t;
    syscall(SYS_clock_gettime, CLOCK_REALTIME, &t);
    if (out) *out = t.tv_sec + slept;
    return t.tv_sec + slept;
}
int timerfd_settime(int fd, int flags, const struct itimerspec *at, struct itimerspec *old) {
    struct itimerspec here = *at;
    here.it_value.tv_sec = MAX(here.it_value.tv_sec - slept, 1);
    return (int)syscall(SYS_timerfd_settime, fd, flags, &here, old);
}

// ── A calendar and a desktop of our own ─────────────────────────
App app; // app.ui is NULL: the window is closed
CalView cal;
static CalEvent ev[20];
static int n_ev, raised, shown_at;
static int apart; // this one has an answer of its own, which its series does not say: no
static u64 version = 1;
static struct { char title[64], body[256], actions[256]; void (*fn)(const char *, const char *, const char *, void *); void *user; } note[32];
static int notes;
int notify(const Note *n, void (*fn)(const char *, const char *, const char *, void *), void *user) {
    const int at = n->replaces ? n->replaces - 1 : notes++; // in the place of the old one
    if (at >= 32) abort();
    snprintf(note[at].title, 64, "%s", n->title);
    snprintf(note[at].body, 256, "%s", n->body);
    note[at].actions[0] = 0;
    for (int i = 0; n->actions[i]; i++) snprintf(note[at].actions + strlen(note[at].actions), 256 - strlen(note[at].actions), "%s|", n->actions[i]);
    note[at].fn = fn;
    note[at].user = user;
    return at + 1;
}
static int away; // the person has closed this one
bool notify_there(int id) { return id && id != away; }
void notify_close(int id) { note[id - 1].title[0] = 0; }
u64 mail_version(void) { return version; }
CalEvent *event_get(int id) { return id > 0 && id <= n_ev ? &ev[id - 1] : NULL; }
int cal_due(i64 after, i64 until, Due *out, int max) {
    int k = 0;
    for (int i = 0; i < n_ev; i++) for (int j = 0; j < ev[i].alarms.n && k < max; j++) { i64 at = ev[i].start - ev[i].alarms.v[j] * 60ll; if (at > after && at <= until) out[k++] = (Due){i + 1, ev[i].start, at, i + 1 == apart ? 3 : 0}; }
    for (int i = 1; i < k; i++) for (int j = i; j > 0 && out[j].at < out[j - 1].at; j--) { Due d = out[j]; out[j] = out[j - 1]; out[j - 1] = d; }
    return k;
}
bool event_begins(const CalEvent *e, i64 start) { return e->start == start; }
bool event_series(const CalEvent *e) { (void)e; return false; }
int event_day_said(const CalEvent *e, i64 day) { return apart && e == &ev[apart - 1] && day == e->start ? 2 : -1; }
Calendar *cal_get(int id) { (void)id; return NULL; }
static DueNote kept[64];
static int n_kept;
void due_note(const CalEvent *e, i64 start, i64 at, bool snoozed) { if (n_kept == 64) abort(); kept[n_kept++] = (DueNote){.uid = e->uid, .start = start, .at = at, .snoozed = snoozed}; }
int due_notes(const DueNote **out) { *out = kept; return n_kept; }
void due_forget(int i) { memmove(kept + i, kept + i + 1, (size_t)(--n_kept - i) * sizeof *kept); }
int event_find(int account, const char *uid, i64 day) { (void)account, (void)day; for (int i = 0; i < n_ev; i++) if (!strcmp(ev[i].uid, uid)) return i + 1; return 0; }
const char *event_title(const CalEvent *e) { return e->title; }
void app_raise(const char *token) { (void)token; raised++; }
void calendar_show(i64 t) { shown_at = (int)(t & 0xffffff); }
void open_uri(const char *u, const char *t) { (void)u; (void)t; }

static int bad;
#define CHECK(c) do { if (!(c)) { bad++; printf("%s:%d: %s (%d notes, last \"%s\" \"%s\")\n", __FILE__, __LINE__, #c, notes, notes ? note[notes - 1].title : "", notes ? note[notes - 1].body : ""); } } while (0)
static CalEvent *add(const char *title, i64 start, int minutes_before) {
    CalEvent *e = &ev[n_ev++];
    *e = (CalEvent){.id = n_ev, .title = (char *)title, .uid = (char *)title, .start = start, .end = start + 3600, .busy = true};
    vec_push(&e->alarms, minutes_before);
    version++;
    return e;
}
static void run(double seconds) { for (double end = now_s() + seconds; now_s() < end;) loop_step(MIN(.05, end - now_s())); }

static void wakes(i64 seconds) { slept += seconds; version++; notes = 0; memset(note, 0, sizeof note); run(1.6); }

// The program is shut and started again: what was said is not said twice, and what was put off still comes (699)
static void before_the_end(void) {
    typedef struct { int n; DueNote v[8]; } Disk;
    Disk *disk = mmap(NULL, sizeof *disk, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    fflush(stdout);
    const i64 now = time(NULL);
    add("Call", now + 540, 10); add("Tea", now + 560, 10);
    pid_t child = fork();
    if (!child) {
        loop_init();
        calendar_start();
        CHECK(COMES(notes == 2));
        note[1].fn("snooze5", NULL, NULL, note[1].user);
        disk->n = n_kept;
        memcpy(disk->v, kept, (size_t)n_kept * sizeof *kept);
        fflush(stdout);
        _exit(bad != 0);
    }
    int status = 1;
    waitpid(child, &status, 0);
    CHECK(!status && disk->n == 3);
    memcpy(kept, disk->v, sizeof disk->v);
    n_kept = disk->n;
    munmap(disk, sizeof *disk);
}
int main(void) {
    strcpy(cfg.language, "en");
    cfg.clock24 = cfg.notify = true, cfg.notify_shows = 1;
    before_the_end();
    loop_init();
    calendar_start();
    run(1.6);
    CHECK(!notes);
    wakes(310);
    CHECK(notes == 1 && !strcmp(note[0].title, "Tea") && strstr(note[0].body, "Begins in"));
    wakes(4 * 3600);
    CHECK(!notes);
    for (int i = 0; i < n_ev; i++) vec_free(&ev[i].alarms);
    n_ev = 0;
    i64 now = time(NULL);
    while (time(NULL) == now) loop_step(.002); // from the beginning of a second, or two seconds may be little more than one
    now = time(NULL);
    ev[0].place = NULL;
    add("Long past", now - 7200, 10);
    add("Soon", now + 602, 10)->place = "Studio"; // due in two seconds
    add("No thanks", now + 602, 10)->my_status = 2;
    notes = 0; version++;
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
    add("No thanks that day", now + 120, 10)->my_status = 1, apart = n_ev; // and a reminder of it that was put off before
    due_note(&ev[apart - 1], now + 120, now - 1, true);
    version++;
    run(1.2);
    CHECK(notes == 2);
    // Locked, or without previews: nobody reads the title over a shoulder. Those that still stand there say no more either (670), and can
    // be put off as before; one that was closed does not come back
    app.locked = true;
    away = 1;
    reminders_away();
    CHECK(notes == 2 && !strcmp(note[1].title, "Reminder") && !note[1].body[0] && strstr(note[1].actions, "snooze5") && !strcmp(note[0].title, "Soon"));
    note[1].fn("default", "token", NULL, note[1].user);
    CHECK(raised == 3 && cal.event == 4);
    add("Secret", now + 60, 5);
    CHECK(COMES(notes == 3) && !strcmp(note[2].title, "Reminder") && !note[2].body[0]);
    // "Notify about new mail" is off: a meeting is not mail, and comes all the same (1042)
    app.locked = false;
    cfg.notify = false;
    add("Not mail", now + 60, 5);
    CHECK(COMES(notes == 4) && !strcmp(note[3].title, "Not mail"));
    // The lid was shut for ten hours: what is still to come is told, once, and of what is over there is one word
    cfg.notify = true;
    for (int i = 0; i < n_ev; i++) vec_free(&ev[i].alarms);
    n_ev = 0;
    now = time(NULL);
    add("Standup", now + 1200, 10); add("Lunch", now + 4 * 3600, 10);
    CalEvent *twice = add("Dinner", now + 11 * 3600, 90);
    vec_push(&twice->alarms, 75);
    add("Workshop", now + 9 * 3600, 10)->end = now + 12 * 3600;
    add("No thanks to this", now + 3 * 3600, 10)->my_status = 2;
    wakes(10 * 3600);
    CHECK(notes == 3);
    for (int i = 0, seen = 0; i < notes; i++) {
        const int which = !strcmp(note[i].title, "Workshop") ? 1 : !strcmp(note[i].title, "Dinner") ? 2 : !strcmp(note[i].title, "You missed 2 reminders") && !strcmp(note[i].body, "Standup, Lunch") ? 4 : 0;
        CHECK(which && !(seen & which));
        seen |= which;
    }
    wakes(1);
    CHECK(!notes);
    // One alone says when it was; and nothing at all with the title hidden
    add("Haircut", time(NULL) + 3600, 10);
    wakes(3 * 3600);
    CHECK(notes == 1 && !strcmp(note[0].title, "You missed a reminder") && strstr(note[0].body, "Haircut, "));
    app.locked = true;
    add("Secret", time(NULL) + 3600, 10);
    wakes(3 * 3600);
    CHECK(notes == 1 && !note[0].body[0]);
    // One that names them, and then Fosta is locked: the names go (670)
    app.locked = false;
    away = 0;
    add("Dentist", time(NULL) + 3600, 10);
    wakes(3 * 3600);
    CHECK(notes == 1 && strstr(note[0].body, "Dentist"));
    app.locked = true;
    reminders_away();
    CHECK(notes == 1 && !strcmp(note[0].title, "You missed a reminder") && !note[0].body[0]);
    // On time it is told, even if it is a moment without a length
    app.locked = false;
    add("Moment", time(NULL) + 2, 0);
    ev[n_ev - 1].end = ev[n_ev - 1].start;
    notes = 0;
    CHECK(COMES(notes) && !strcmp(note[0].title, "Moment"));
    // Put off, and then it was called off, declined, or moved: only what still takes place is told, with the time that it has now (836)
    static const char *const FOUR[] = {"Off", "Declined", "Later", "As it was"};
    for (int i = 0; i < n_ev; i++) vec_free(&ev[i].alarms);
    n_ev = 0, notes = 0, now = time(NULL);
    for (int i = 0; i < COUNT(FOUR); i++) add(FOUR[i], now + 590, 10);
    CHECK(COMES(notes == 4));
    for (int i = 0; i < 4; i++) note[i].fn("snooze5", NULL, NULL, note[i].user);
    ev[0].cancelled = true, ev[1].my_status = 2, ev[2].start += 3 * 3600, ev[2].end += 3 * 3600;
    wakes(310);
    CHECK(notes == 2);
    for (int i = 0; i < notes; i++) CHECK(!strcmp(note[i].title, "As it was") ? strstr(note[i].body, "Begins in 5 min") || strstr(note[i].body, "Begins in 4 min") : !strcmp(note[i].title, "Later") && strstr(note[i].body, "Begins in 3 h"));
    for (int i = 0; i < notes; i++) if (strcmp(note[i].title, "As it was") && strcmp(note[i].title, "Later")) printf("    told: %s, %s\n", note[i].title, note[i].body);
    for (int i = 0; i < n_ev; i++) vec_free(&ev[i].alarms);
    printf(bad ? "%d failures\n" : "remind ok\n", bad);
    return bad != 0;
}
