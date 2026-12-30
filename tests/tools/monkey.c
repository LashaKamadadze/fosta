// The monkey: somebody who does everything at any moment, reproducibly.
//
//   --headless monkey:SEED:STEPS    makes up a session and writes it to $MONKEY_LOG line by line
//   --headless FILE                 plays one back: the commands of docs/headless.md and those below
//
// Linked with the whole program (monkey.sh) in the place of app/script.c, whose commands
// it includes. Time is made: a wait costs nothing, the clock jumps to the next timer as soon
// as no thread of the program is at work, so hours pass in seconds and the same script does
// the same again. After each command the state is checked. What goes wrong ends the run with
// "MONKEY kind: what" on stderr and exit code 77 (a signal: 78).
//
// More commands than docs/headless.md has:
//   use N                  the window that input goes to from now on (0 the main one)
//   rawsize W H SCALE      any size; decorated yes|no
//   text TEXT              what an input method commits; preedit TEXT; delaround BEFORE AFTER
//   tap X Y, touch X Y DX DY, longdrag X Y DX DY, pinch X Y STEPS     a finger
//   down X Y [right], up X Y, leave, focus yes|no, closewin
//   dropdata X Y MIME PATH data of any type from another program; paste MIME PATH puts it on the clipboard and presses ctrl+v
//   jump SECONDS           the clock is set, forwards or back
//   lang en|ka, set KEY N  settings (see setters below)
//   arrive N PATH, gone N, remark N FLAG, nobody N    the server: letters come, go, change, lose their body
//   unlock                 when a passphrase has been set
//   calm                   Esc until nothing changes: no overlay may be left
//   rest                   nothing is drawn after two seconds
//   wreck gone|closed|full the home directory of a sandbox vanishes, may not be written, has no room
//   mark, undoall          undoes to the mark: all must be as it was
#include "app/shell.h"
#include "app/compose.h"
#include "base/loop.h"
#include "mail/model.h"
#include "ui/ui_impl.h"
#include "wl/plat.h"
#include <errno.h>
#include <execinfo.h>
#include <fcntl.h>
#include <ftw.h>
#include <poll.h>
#include <pthread.h>
#include <setjmp.h>
#include <signal.h>
#include <stdatomic.h>
#include <sys/resource.h>
#include <sys/timerfd.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

extern long monkey_frames, monkey_compared;
extern int monkey_compare_every;
char monkey_dir[400] = "/tmp";
_Noreturn void monkey_fail(const char *kind, const char *fmt, ...) PRINTF(2, 3);

// ── Time ────────────────────────────────────────────────────────
int __real_clock_gettime(clockid_t c, struct timespec *t);
time_t __real_time(time_t *t);
int __real_poll(struct pollfd *p, nfds_t n, int ms);
int __real_nanosleep(const struct timespec *t, struct timespec *left);
int __real_usleep(useconds_t us);
int __real_pthread_create(pthread_t *t, const pthread_attr_t *a, void *(*fn)(void *), void *arg);
int __real_pthread_cond_wait(pthread_cond_t *c, pthread_mutex_t *l);
int __real_pthread_cond_timedwait(pthread_cond_t *c, pthread_mutex_t *l, const struct timespec *t);
int __real_pthread_cond_signal(pthread_cond_t *c);
int __real_pthread_cond_broadcast(pthread_cond_t *c);
long __real_sysconf(int name);

static __thread bool is_main;
static atomic_llong clock_ns = 1000000000000ll; // since "boot"
static atomic_llong wall_ns = 1798099200000000000ll; // 24 December 2026, 08:00 UTC, when clock_ns was 0
static atomic_int live, blocked, signalled;
static i64 polled_at; // real, when the program last went to sleep
static atomic_ulong turns;
static long pool_threads = 1;
static double waited; // for threads at work, in real seconds

static i64 real_ns(void) {
    struct timespec t;
    __real_clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000000000ll + t.tv_nsec;
}
int __wrap_clock_gettime(clockid_t c, struct timespec *t) {
    if (c == CLOCK_PROCESS_CPUTIME_ID || c == CLOCK_THREAD_CPUTIME_ID) return __real_clock_gettime(c, t);
    i64 v;
    if (is_main) {
        // Looking at the clock takes a moment, so that who waits by looking gets on. And what takes
        // long really takes long: the program has limits of its own that must work
        v = atomic_fetch_add(&clock_ns, 1000);
        i64 now = real_ns(), over = now - polled_at - 250000000;
        if (over > 0) { atomic_fetch_add(&clock_ns, over); polled_at += over; }
    } else v = atomic_load(&clock_ns);
    if (c == CLOCK_REALTIME || c == CLOCK_REALTIME_COARSE) v += atomic_load(&wall_ns);
    t->tv_sec = v / 1000000000;
    t->tv_nsec = v % 1000000000;
    return 0;
}
time_t __wrap_time(time_t *t) {
    time_t v = (time_t)((atomic_load(&clock_ns) + atomic_load(&wall_ns)) / 1000000000);
    if (t) *t = v;
    return v;
}
static void sleep_until(i64 due) { // a worker that naps wakes when the made time is there
    atomic_fetch_add(&blocked, 1);
    while (atomic_load(&clock_ns) < due) __real_usleep(300);
    atomic_fetch_sub(&blocked, 1);
}
int __wrap_nanosleep(const struct timespec *t, struct timespec *left) {
    i64 ns = t->tv_sec * 1000000000ll + t->tv_nsec;
    if (is_main) atomic_fetch_add(&clock_ns, ns), __real_usleep(50);
    else sleep_until(atomic_load(&clock_ns) + ns);
    if (left) *left = (struct timespec){0};
    return 0;
}
int __wrap_usleep(useconds_t us) { return __wrap_nanosleep(&(struct timespec){us / 1000000, us % 1000000 * 1000}, NULL); }
long __wrap_sysconf(int name) { return name == _SC_NPROCESSORS_ONLN ? pool_threads : __real_sysconf(name); }

// The kernel compares a timer on the wall clock with the real date, not with the made one: such a one would ring for ever, or never.
// So it lies still, and rings when the made clock is there
static struct { int fd; i64 due; } alarms[8]; // due: by the made wall clock, in ns; 0: none
int __real_timerfd_settime(int fd, int flags, const struct itimerspec *to, struct itimerspec *was);
int __wrap_timerfd_settime(int fd, int flags, const struct itimerspec *to, struct itimerspec *was) {
    if (!(flags & TFD_TIMER_ABSTIME)) return __real_timerfd_settime(fd, flags, to, was);
    for (int i = 0; i < COUNT(alarms); i++) if (alarms[i].fd == fd || !alarms[i].fd) {
        alarms[i].fd = fd;
        alarms[i].due = to->it_value.tv_sec * 1000000000ll + to->it_value.tv_nsec;
        return __real_timerfd_settime(fd, 0, &(struct itimerspec){0}, was);
    }
    return __real_timerfd_settime(fd, flags, to, was);
}
static i64 alarms_ring(void) { // those that are due; returns how long until the next one, in ns
    i64 now = atomic_load(&clock_ns) + atomic_load(&wall_ns), next = INT64_MAX;
    for (int i = 0; i < COUNT(alarms); i++) {
        if (!alarms[i].due) continue;
        if (alarms[i].due <= now) alarms[i].due = 0, __real_timerfd_settime(alarms[i].fd, 0, &(struct itimerspec){.it_value.tv_nsec = 1}, NULL);
        else next = MIN(next, alarms[i].due - now);
    }
    return next;
}
int __wrap_poll(struct pollfd *p, nfds_t n, int ms) {
    if (!is_main) {
        atomic_fetch_add(&blocked, 1);
        int r = __real_poll(p, n, ms);
        atomic_fetch_sub(&blocked, 1);
        return r;
    }
    atomic_fetch_add(&turns, 1);
    i64 alarm = alarms_ring();
    int r = __real_poll(p, n, 0);
    if (!r && ms) {
        if (atomic_exchange(&signalled, 0)) __real_usleep(80); // let those wake that were called
        i64 from = real_ns();
        while (!r && atomic_load(&live) > atomic_load(&blocked) && real_ns() - from < 5000000000ll) r = __real_poll(p, n, 1);
        waited += (double)(real_ns() - from) / 1e9;
        if (!r) r = __real_poll(p, n, 0);
        if (!r) atomic_fetch_add(&clock_ns, MIN((ms < 0 ? 3600000ll : ms) * 1000000, alarm));
    }
    polled_at = real_ns();
    atomic_fetch_add(&turns, 1);
    return r;
}

// Who is at work: all threads but those that wait
typedef struct { void *(*fn)(void *); void *arg; } Born;
static void ended(void *p UNUSED) { atomic_fetch_sub(&live, 1); atomic_store(&signalled, 1); }
static void *born(void *p) {
    Born b = *(Born *)p;
    free(p);
    void *r;
    pthread_cleanup_push(ended, NULL);
    r = b.fn(b.arg);
    pthread_cleanup_pop(1);
    return r;
}
int __wrap_pthread_create(pthread_t *t, const pthread_attr_t *a, void *(*fn)(void *), void *arg) {
    Born *b = xmalloc(sizeof *b);
    *b = (Born){fn, arg};
    atomic_fetch_add(&live, 1);
    int r = __real_pthread_create(t, a, born, b);
    if (r) atomic_fetch_sub(&live, 1), free(b);
    return r;
}
int __wrap_pthread_cond_wait(pthread_cond_t *c, pthread_mutex_t *l) {
    if (!is_main) atomic_fetch_add(&blocked, 1);
    int r = __real_pthread_cond_wait(c, l);
    if (!is_main) atomic_fetch_sub(&blocked, 1);
    return r;
}
int __wrap_pthread_cond_timedwait(pthread_cond_t *c, pthread_mutex_t *l, const struct timespec *t) {
    i64 due = t->tv_sec * 1000000000ll + t->tv_nsec;
    if (due > 1000000000000000000ll) due -= atomic_load(&wall_ns);
    if (!is_main) atomic_fetch_add(&blocked, 1);
    int r;
    do {
        i64 at = real_ns() + 2000000;
        r = pthread_cond_clockwait(c, l, CLOCK_MONOTONIC, &(struct timespec){at / 1000000000, at % 1000000000});
        if (is_main) atomic_fetch_add(&clock_ns, 2000000);
    } while (r == ETIMEDOUT && atomic_load(&clock_ns) < due);
    if (!is_main) atomic_fetch_sub(&blocked, 1);
    return r;
}
int __wrap_pthread_cond_signal(pthread_cond_t *c) { atomic_store(&signalled, 1); return __real_pthread_cond_signal(c); }
int __wrap_pthread_cond_broadcast(pthread_cond_t *c) { atomic_store(&signalled, 1); return __real_pthread_cond_broadcast(c); }

// ── Chance, ours and the program's ──────────────────────────────
static u64 dice = 88172645463325252ull, their_dice = 1;
static u64 roll(u64 *s) {
    *s ^= *s << 13; *s ^= *s >> 7; *s ^= *s << 17;
    return *s * 0x2545F4914F6CDD1Dull;
}
static int below(int n) { return n > 0 ? (int)(roll(&dice) >> 33) % n : 0; }
static bool chance(int percent) { return below(100) < percent; }
void __wrap_random_bytes(void *p, size_t n) { // the program's ids are the same in each run
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&lock);
    for (u8 *b = p; n--;) *b++ = (u8)(roll(&their_dice) >> 40);
    pthread_mutex_unlock(&lock);
}

// ── Failing ─────────────────────────────────────────────────────
static char now_doing[300] = "starting";
static long steps_done;
static bool in_session;
static int log_fd = -1;

void monkey_fail(const char *kind, const char *fmt, ...) {
    char what[900];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(what, sizeof what, fmt, ap);
    va_end(ap);
    fprintf(stderr, "MONKEY %s: %s\n  after %ld steps, in: %s\n", kind, what, steps_done, now_doing);
    fflush(NULL);
    _exit(77);
}
static void trace_to_stderr(void) {
    void *at[64];
    backtrace_symbols_fd(at, backtrace(at, 64), 2);
}
static void on_crash(int sig) {
    char t[400];
    int n = snprintf(t, sizeof t, "MONKEY %s: signal %d\n  after %ld steps, in: %s\n", sig == SIGUSR2 ? "hang" : sig == SIGABRT ? "abort" : "crash", sig, steps_done, now_doing);
    if (write(2, t, (size_t)n) < 0) {}
    trace_to_stderr();
    _exit(78);
}
static void on_exit_early(void) {
    if (!in_session) return;
    in_session = false;
    fprintf(stderr, "MONKEY exit: the program ended by itself\n  after %ld steps, in: %s\n", steps_done, now_doing);
    trace_to_stderr();
    fflush(NULL);
    _exit(77);
}

// The interface must come back to its loop: processor time, so that a busy machine is no hang
static clockid_t main_cpu;
static double hang_after = 2;
static _Atomic double worst_turn;
static char worst_in[300];
static double cpu_of_main(void) {
    struct timespec t;
    __real_clock_gettime(main_cpu, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}
static void *watch(void *arg) {
    unsigned long seen = 0;
    double from = cpu_of_main(), wall = (double)real_ns() / 1e9;
    for (;; __real_usleep(20000)) {
        unsigned long now = atomic_load(&turns);
        double cpu = cpu_of_main(), real = (double)real_ns() / 1e9;
        if (now != seen) { seen = now; from = cpu; wall = real; continue; }
        if (cpu - from > atomic_load(&worst_turn)) { atomic_store(&worst_turn, cpu - from); snprintf(worst_in, sizeof worst_in, "%s", now_doing); }
        if (cpu - from > hang_after || (real - wall > 60 + 10 * hang_after && in_session)) {
            fprintf(stderr, "MONKEY hang: the interface has not come back for %.1f s (%.1f s of work)\n", real - wall, cpu - from);
            pthread_kill(*(pthread_t *)arg, SIGUSR2);
            __real_usleep(3000000);
            _exit(78);
        }
    }
}

// ── Windows ─────────────────────────────────────────────────────
static Vec(UI *) uis;
UI *__real_ui_new(Window *w);
void __real_ui_free(UI *ui);
UI *__wrap_ui_new(Window *w) { UI *u = __real_ui_new(w); vec_push(&uis, u); return u; }
void __wrap_ui_free(UI *u) {
    for (int i = 0; i < uis.n; i++) if (uis.v[i] == u) { vec_del(&uis, i); break; }
    __real_ui_free(u);
}
static Window *target; // NULL: the main window
static UI *ui_of(Window *w) {
    for (int i = 0; i < uis.n; i++) if (uis.v[i]->win == w) return uis.v[i];
    return NULL;
}
static Window *target_win(void) {
    for (Window *w = windows; w && target; w = w->next) if (w == target && !w->closed) return w;
    target = NULL;
    return app.win;
}
static UI *target_ui(void) { return ui_of(target_win()); }
static void monkey_event(Window *w UNUSED, const Event *e) {
    Window *t = target_win();
    if (t) headless_event(t, e);
}
bool monkey_find(UI *ui UNUSED, const char *name, const char *role, Rect *out) {
    UI *u = target_ui();
    return u && ui_access_find(u, name, role, out);
}

// ── The commands everybody has: app/script.c as it is ───────────
static jmp_buf script_out;
static bool failing;
_Noreturn static void script_exit(int code UNUSED) { longjmp(script_out, 1); }
#define exit script_exit
#define headless_event monkey_event
#define ui_access_find monkey_find
#define script_run script_run_plain
#include "app/script.c"
#undef script_run
#undef ui_access_find
#undef headless_event
#undef exit

static void pass(double seconds) { // like settle, in larger steps
    double end = now_s() + seconds;
    do loop_step(MAX(0, end - now_s())); while (now_s() < end && !app_run.quitting);
}

// ── What must hold after every step ─────────────────────────────
static int live_in(int box, int *unread) {
    int n = 0;
    *unread = 0;
    for (int i = 1; i < m.n_em; i++) {
        if (!email_live(i) || !email_in(m.em[i], box)) continue;
        n++;
        *unread += !(m.em[i]->flags & (F_SEEN | F_DRAFT));
    }
    return n;
}
static void check_counts(void) {
    int inboxes = 0;
    for (int i = 0; i < box_count(); i++) {
        Mailbox *b = box_at(i);
        int unread, n = live_in(b->id, &unread);
        if (b->total != n || b->unread != unread)
            monkey_fail("counts", "mailbox \"%s\" says %d letters, %d unread; there are %d and %d", b->name, b->total, b->unread, n, unread);
        Query q = {.box = b->id};
        int listed = list_count(&q);
        if (listed != n) monkey_fail("list", "the list of \"%s\" has %d rows, there are %d letters", b->name, listed, n);
        const int *ids;
        int k = list_ids(&q, &ids);
        for (int j = 0; j < k; j++) if (!email_live(ids[j]) || !email_in(m.em[ids[j]], b->id)) monkey_fail("list", "the list of \"%s\" shows letter %d, which is not in it", b->name, ids[j]);
        if (b->role == ROLE_INBOX) inboxes += unread;
    }
    if (smart_unread(SMART_ALL_INBOXES) != inboxes) monkey_fail("counts", "all inboxes say %d unread, together they have %d", smart_unread(SMART_ALL_INBOXES), inboxes);
}
static const char *state_wrong(void) {
    static char out[300];
    if (app.thread) {
        Thread *t = thread_get(app.thread);
        if (!t || !t->emails.n) return snprintf(out, sizeof out, "conversation %d is open and does not exist", app.thread), out;
        for (int i = 0; i < t->emails.n; i++) if (!email_get(t->emails.v[i])) return snprintf(out, sizeof out, "the open conversation %d has a letter %d that does not exist", app.thread, t->emails.v[i]), out;
    }
    for (int i = 0; app.view == VIEW_MAIL && i < app.selected.n; i++) { // the list puts it right when it is drawn again
        int id = app.selected.v[i];
        if (app.query.threads ? !thread_get(id) : !email_get(id)) return snprintf(out, sizeof out, "row %d is selected and does not exist", id), out;
        for (int k = 0; k < i; k++) if (app.selected.v[k] == id) return snprintf(out, sizeof out, "row %d is selected twice", id), out;
    }
    if (app.query.box > 0 && !box_get(app.query.box)) return snprintf(out, sizeof out, "mailbox %d is showing and does not exist", app.query.box), out;
    if (app.query.label && !label_get(app.query.label)) return snprintf(out, sizeof out, "label %d is showing and does not exist", app.query.label), out;
    for (int i = 0; i < uis.n; i++) {
        UI *u = uis.v[i];
        UIState *s = u->s;
        if (!s->frame || s->in_frame || u->win->closed) continue;
        if (!isfinite(u->mx) || !isfinite(u->my)) return snprintf(out, sizeof out, "window %d: the pointer is at %f %f", i, (double)u->mx, (double)u->my), out;
        if (!s->focus || u->win->redraw) continue;
        bool there = false;
        for (int k = 0; k < s->stops.n && !there; k++) there = s->stops.v[k].id == s->focus;
        for (int k = 0; k < s->nodes.n && !there; k++) there = s->nodes.v[k].id == s->focus;
        for (int k = 0; k < s->zones.n && !there; k++) there = s->zones.v[k].id == s->focus;
        for (int k = 0; k < s->texts.n && !there; k++) there = s->texts.v[k] == s->focus;
        if (!there) return snprintf(out, sizeof out, "window %d of %d (\"%s\"): the focus is on something that is not showing", i, uis.n, win_title(u->win)), out;
    }
    return NULL;
}
static int strict_focus = -1; // MONKEY_FOCUS=1
static void check(void) {
    if (app_run.quitting) return;
    const char *bad = state_wrong();
    if (bad) { // it may need a frame to notice
        pass(.6);
        if (app_run.quitting) return;
        bad = state_wrong();
        if (strict_focus < 0) strict_focus = getenv("MONKEY_FOCUS") != NULL;
        if (bad && (strict_focus || !strstr(bad, "focus"))) monkey_fail("state", "%s", bad);
    }
    if (steps_done % 16 == 0 && m.n_em < 3000) check_counts();
    if (steps_done % 256 == 0) {
        if (m.n_em >= 3000) check_counts();
        static long limit;
        if (!limit) limit = getenv("MONKEY_MB") ? atol(getenv("MONKEY_MB")) : 1800;
        long pages = 0;
        FILE *f = fopen("/proc/self/statm", "r");
        if (f && fscanf(f, "%*d %ld", &pages) != 1) pages = 0;
        if (f) fclose(f);
        if (pages / 256 > limit) monkey_fail("memory", "%ld MB are in use", pages / 256);
    }
}

// ── Undo back to the start ──────────────────────────────────────
typedef struct { u64 boxes, labels, subject; u32 flags; i64 snooze; bool there, draft, waits; } Seen;
static struct { bool on; Seen *v; int n; u64 rest[6]; } mark;
static u64 mixed(u64 h, u64 v) { return (h ^ v) * 0x9E3779B97F4A7C15ull ^ h >> 31; }
static u64 str_or(const char *s) { return hash_str(s ? s : ""); }
static Seen was_of(int id) {
    Seen w = {0};
    if (!email_live(id)) return w;
    const Email *e = m.em[id];
    w.there = true;
    w.flags = e->flags & (F_STAR | F_JUNK | F_MUTED | F_PINNED);
    w.snooze = e->snooze_until;
    w.draft = e->flags & F_DRAFT;
    w.waits = e->jid && str_starts(e->jid, "out:");
    w.subject = str_or(e->subject);
    for (int i = 0; i < e->boxes.n; i++) { Mailbox *b = box_get(e->boxes.v[i]); if (b) w.boxes += mixed(str_or(b->name), (u64)b->account); }
    for (int i = 0; i < e->labels.n; i++) { Label *l = label_get(e->labels.v[i]); if (l) w.labels += mixed(str_or(l->name), 7); }
    return w;
}
static const char *const REST[] = {"mailboxes", "labels", "contacts", "events", "rules", "templates"};
static void rest_of(u64 out[6]) {
    memset(out, 0, 6 * sizeof *out);
    for (int i = 0; i < box_count(); i++) {
        Mailbox *b = box_at(i), *p = box_get(b->parent);
        out[0] += mixed(mixed(str_or(b->name), str_or(p ? p->name : "")), (u64)b->account);
    }
    for (int i = 0; i < label_count(); i++) out[1] += mixed(str_or(label_at(i)->name), label_at(i)->color);
    for (int i = 0; i < contact_count(); i++) {
        Contact *c = contact_at(i);
        u64 h = mixed(str_or(c->name), str_or(c->notes));
        for (int k = 0; k < c->emails.n; k++) h = mixed(h, str_or(c->emails.v[k].value));
        for (int k = 0; k < c->phones.n; k++) h = mixed(h, str_or(c->phones.v[k].value));
        out[2] += mixed(h, (u64)c->favorite);
    }
    for (int i = 1; i < 4000; i++) {
        CalEvent *e = event_get(i);
        if (!e) continue;
        u64 h = mixed(mixed(str_or(e->title), (u64)e->start), (u64)e->end);
        h = mixed(mixed(h, str_or(e->rrule)), (u64)e->exdates.n);
        out[3] += mixed(h, str_or(e->place));
    }
    for (int i = 0; i < rule_count(); i++) out[4] += mixed(str_or(rule_at(i)->name), (u64)rule_at(i)->on);
    for (int i = 0; i < template_count(); i++) out[5] += mixed(str_or(template_at(i)->name), str_or(template_at(i)->html));
}
static void undo_mark(void) {
    act_commit();
    act_reset();
    free(mark.v);
    mark.n = m.n_em;
    mark.v = xcalloc((size_t)mark.n, sizeof *mark.v);
    for (int i = 1; i < mark.n; i++) mark.v[i] = was_of(i);
    rest_of(mark.rest);
    mark.on = true;
}
// A draft may have been sent meanwhile, which undoing does not take back: then it waits in the outbox, or has gone. And of one that
// waited the copy may be gone, with the sent one in its place. No other letter has such an excuse (309)
static bool was_sent(const Seen *w) {
    for (int i = 0; i < outbox_count(); i++) {
        const char *subject = outbox_at(i).subject;
        if (w->subject == str_or(subject) || (w->subject == str_or("") && str_eq(subject, tr("(no subject)")))) return true;
    }
    for (int i = 1; i < m.n_em; i++) if (email_live(i) && !(m.em[i]->flags & F_DRAFT) && email_in_role(m.em[i], ROLE_SENT) && str_or(m.em[i]->subject) == w->subject) return true;
    return false;
}
static void undo_all(void) {
    if (!mark.on) return;
    char what[200] = "", names[600] = "";
    int n = 0;
    for (; n < 400 && act_undo(what, sizeof what); n++) {
        size_t at = strlen(names);
        if (at < sizeof names - 80) snprintf(names + at, sizeof names - at, "%s%.70s", at ? "; " : "", what);
        settle(.02);
    }
    mark.on = false;
    for (int i = 1; i < mark.n; i++) {
        Seen now = was_of(i), was = mark.v[i];
        if (!was.there && !now.there) continue;
        if ((was.draft || was.waits) && !now.there && was_sent(&was)) continue;
        if (was.snooze && was.snooze <= (i64)time(NULL)) continue; // it woke meanwhile, by the clock
        if (was.there && !(m.em[i] && email_live(i))) monkey_fail("undo", "letter %d has not come back; undone: %s", i, names);
        if (!was.there) monkey_fail("undo", "letter %d is there and was not; undone: %s", i, names);
        if (m.em[i]->flags & F_DRAFT) continue;
        const char *d = now.boxes != was.boxes ? "mailboxes" : now.labels != was.labels ? "labels" : now.flags != was.flags ? "flags" : now.snooze != was.snooze ? "snoozing" : NULL;
        if (d) monkey_fail("undo", "letter %d (\"%s\") does not have the %s it had (flags %x, now %x); undone: %s", i, m.em[i]->subject, d, was.flags, now.flags, names);
    }
    u64 rest[6];
    rest_of(rest);
    for (int i = 0; i < 6; i++) if (rest[i] != mark.rest[i]) monkey_fail("undo", "the %s are not as they were; undone: %s", REST[i], names);
}

// ── Our own commands ────────────────────────────────────────────
static int nth_live(int k) { // the k-th letter there is, counted round
    int n = 0;
    for (int i = 1; i < m.n_em; i++) n += email_live(i);
    if (!n) return 0;
    k = (k % n + n) % n;
    for (int i = 1; i < m.n_em; i++) if (email_live(i) && !k--) return i;
    return 0;
}
static void server_counts(void) { // the server tells them along with what it changes
    for (int i = 0; i < box_count(); i++) box_at(i)->total = live_in(box_at(i)->id, &box_at(i)->unread);
}
static void arrive(int n, const char *path) {
    Buf b = {0};
    if (!read_file(path, &b)) { buf_free(&b); return; }
    static int serial;
    for (int i = 0; i < n && account_count(); i++) {
        Mailbox *in = box_role(account_at(serial % account_count())->id, ROLE_INBOX);
        Mime *mime = in ? mime_parse(b.p, b.n) : NULL;
        if (!mime) break;
        char jid[40];
        snprintf(jid, sizeof jid, "monkey-%d", ++serial);
        Email *e = email_new(in->account, jid, NULL);
        mime_to_email(mime, e);
        e->date = clock_now();
        e->size = b.n;
        e->body = BODY_READY;
        vec_push(&e->boxes, in->id);
        demo_import(e, mime);
        demo_keep_source(e, b.p, b.n);
        model_email_ready(e, true);
        mime_free(mime);
    }
    model_changed(CH_EMAILS | CH_BOXES);
    buf_free(&b);
}
static void put_setting(const char *key, int v) {
    static const struct { const char *key; int *i; bool *b; int max; } setters[] = {
        {"density", &cfg.density, NULL, 2}, {"preview", &cfg.preview_lines, NULL, 3}, {"layout", &cfg.layout, NULL, 2}, {"font", &cfg.reading_font, NULL, 2},
        {"threads", NULL, &cfg.threads, 1}, {"newest", NULL, &cfg.newest_first, 1}, {"split", NULL, &cfg.split_inbox, 1}, {"still", NULL, &cfg.reduce_motion, 1},
        {"group", NULL, &cfg.group_by_date, 1}, {"stamps", NULL, &cfg.show_stamps, 1}, {"images", &cfg.images, NULL, 2}, {"after", &cfg.after_action, NULL, 2},
        {"markread", &cfg.mark_read, NULL, 5}, {"darkletters", NULL, &cfg.dark_letters, 1}, {"monday", NULL, &cfg.week_monday, 1}, {"clock24", NULL, &cfg.clock24, 1},
        {"markdown", NULL, &cfg.markdown, 1}, {"spell", NULL, &cfg.spell, 1},
    };
    for (int i = 0; i < COUNT(setters); i++) {
        if (!str_eq(setters[i].key, key)) continue;
        if (setters[i].i) *setters[i].i = CLAMP(v, 0, setters[i].max); else *setters[i].b = v != 0;
    }
    if (str_eq(key, "textscale")) cfg.text_scale = (float)CLAMP(v, 70, 250) / 100;
    if (str_eq(key, "keys")) snprintf(cfg.keys, sizeof cfg.keys, "%s", v == 1 ? "gmail" : v == 2 ? "vim" : "default");
    if (app.query.threads != cfg.threads) app.cursor = 0, app.selected.n = 0; // rows are something else now; list.c does the same
    app.query.threads = cfg.threads;
    settings_changed();
}
static int wreck_one(const char *path, const struct stat *st UNUSED, int type, struct FTW *f) {
    if (f->level > 0) (void)(type == FTW_DP ? rmdir(path) : unlink(path));
    return 0;
}
static int wreck_shut(const char *path, const struct stat *st UNUSED, int type UNUSED, struct FTW *f UNUSED) { return chmod(path, 0400), 0; }
static void wreck_now(void *user) {
    const char *how = user;
    static const char home[] = "/work/home"; // only what monkey.py has put there
    if (!str_eq(getenv("MONKEY_DIR"), "/work") || !str_eq(getenv("HOME"), home)) return;
    if (*how == 'g') nftw(home, wreck_one, 16, FTW_DEPTH | FTW_PHYS);
    else if (*how == 'c') nftw(home, wreck_shut, 16, FTW_DEPTH | FTW_PHYS);
    else {
        FILE *f = fopen("/work/home/filler", "w");
        static const char block[4096];
        for (int i = 0; f && i < 20000 && fwrite(block, sizeof block, 1, f) == 1 && !fflush(f); i++) {}
        if (f) fclose(f);
    }
}
static void wreck(const char *how) { run_outside(wreck_now, (void *)how); } // somebody else does it: the program itself writes in its own folders alone
static void send_touch(Event e) {
    e.touch = true;
    Window *w = target_win();
    if (w) headless_event(w, &e);
    settle(.012);
}
static void redraw_all(void) { for (int i = 0; i < uis.n; i++) ui_repaint(uis.v[i]); }
static bool own_command(const char *line) {
    char word[16] = "", path[600] = "", mime[80] = "";
    int used = 0, n = 0;
    float x = 0, y = 0, a = 0, b = 0;
    sscanf(line, "%15s%n", word, &used);
    const char *arg = line + used;
    while (*arg == ' ') arg++;
    Window *w = target_win();
    if (str_eq(word, "wait")) pass(atof(arg) / 1000);
    else if (str_eq(word, "use")) {
        target = NULL;
        n = atoi(arg);
        for (Window *k = windows; k && n > 0; k = k->next) if (k != app.win && !k->closed && !--n) target = k;
        Window *to = target_win();
        if (to) headless_event(to, &(Event){.type = EV_FOCUS, .focused = true});
        settle(.02);
    } else if (str_eq(word, "rawsize")) {
        int rw = 1, rh = 1;
        a = 1;
        sscanf(arg, "%d %d %f", &rw, &rh, &a);
        if (w) headless_set_size(w, rw, rh, a);
        settle(.05);
    } else if (str_eq(word, "decorated")) { if (w) headless_set_decorated(w, *arg == 'y'); settle(.03); }
    else if (str_eq(word, "text") || str_eq(word, "preedit")) {
        bool pre = word[0] == 'p';
        if (w) headless_event(w, &(Event){.type = pre ? EV_PREEDIT : EV_TEXT, .text = arg, .cursor = pre ? (int)strlen(arg) : 0});
        settle(.02);
    } else if (str_eq(word, "delaround")) {
        int before = 0, after = 0;
        sscanf(arg, "%d %d", &before, &after);
        if (w) headless_event(w, &(Event){.type = EV_DELETE_AROUND, .before = before, .after = after});
        settle(.02);
    } else if (str_eq(word, "tap") || str_eq(word, "touch") || str_eq(word, "longdrag") || str_eq(word, "pinch")) {
        if (sscanf(arg, "%f %f %f %f", &x, &y, &a, &b) < 2) return true;
        send_touch((Event){.type = EV_SCROLL, .x = x, .y = y, .smooth = true});
        if (word[1] == 'a' || word[0] == 'l') {
            send_touch((Event){.type = EV_MOTION, .x = x, .y = y});
            send_touch((Event){.type = EV_BUTTON, .button = BTN_LEFT, .x = x, .y = y, .down = true, .clicks = 1});
            for (int i = 1; word[0] == 'l' && i <= 8; i++) send_touch((Event){.type = EV_MOTION, .x = x + a * (float)i / 8, .y = y + b * (float)i / 8});
            send_touch((Event){.type = EV_BUTTON, .button = BTN_LEFT, .x = x + a, .y = y + b, .clicks = 1});
            send_touch((Event){.type = EV_LEAVE});
        } else if (word[0] == 't') {
            for (int i = 0; i < 10; i++) send_touch((Event){.type = EV_SCROLL, .x = x, .y = y, .dx = a / 10, .dy = b / 10, .smooth = true});
            send_touch((Event){.type = EV_SCROLL, .x = x, .y = y, .smooth = true, .stop = true});
        } else for (int i = 0; i < abs((int)a) && i < 40; i++) send_touch((Event){.type = EV_SCROLL, .x = x, .y = y, .dy = a < 0 ? -35 : 35, .mods = MOD_CTRL});
    } else if (str_eq(word, "down")) {
        if (sscanf(arg, "%f %f", &x, &y) == 2) { send_motion(x, y, script_mods); send_button(strstr(arg, "right") ? BTN_RIGHT : BTN_LEFT, true, 1, script_mods); }
    } else if (str_eq(word, "up")) {
        if (sscanf(arg, "%f %f", &x, &y) == 2) { send_motion(x, y, script_mods); send_button(strstr(arg, "right") ? BTN_RIGHT : BTN_LEFT, false, 1, script_mods); }
    } else if (str_eq(word, "leave")) { if (w) headless_event(w, &(Event){.type = EV_LEAVE}); settle(.02); }
    else if (str_eq(word, "focus")) { if (w && *arg != 'y') win_emit(w, &(Event){.type = EV_FOCUS}); else if (w) win_emit(w, &(Event){.type = EV_FOCUS, .focused = true}); settle(.02); }
    else if (str_eq(word, "closewin")) { if (w) win_emit(w, &(Event){.type = EV_CLOSE}); settle(.05); }
    else if (str_eq(word, "dropdata") || str_eq(word, "paste")) {
        bool drops = word[0] == 'd';
        if (drops ? sscanf(arg, "%f %f %79s %599[^\n]", &x, &y, mime, path) != 4 : sscanf(arg, "%79s %599[^\n]", mime, path) != 2) return true;
        Buf data = {0};
        if (str_eq(mime, "text/uri-list")) buf_fmt(&data, "file://%s\r\n", path);
        else read_file(path, &data);
        if (drops && w) {
            const char *const mimes[] = {mime, NULL};
            for (int i = 0; i < 3; i++) headless_event(w, &(Event){.type = EV_DRAG_OVER, .x = x, .y = y, .mimes = mimes}), settle(.02);
            headless_event(w, &(Event){.type = EV_DROP, .x = x, .y = y, .mime = mime, .data = data.p ? data.p : "", .size = data.n});
        } else if (!drops) {
            clip_set(&(ClipItem){mime, data.p ? data.p : "", data.n}, 1);
            send_key("ctrl+v");
        }
        settle(.05);
        buf_free(&data);
    } else if (str_eq(word, "jump")) { atomic_fetch_add(&wall_ns, (i64)(atof(arg) * 1e9)); list_stale(); redraw_all(); settle(.05); }
    else if (str_eq(word, "lang")) { snprintf(cfg.language, sizeof cfg.language, "%.6s", arg); settings_changed(); redraw_all(); settle(.05); }
    else if (str_eq(word, "set")) {
        char key[24] = "";
        if (sscanf(arg, "%23s %d", key, &n) == 2) put_setting(key, n);
        redraw_all();
        settle(.03);
    } else if (str_eq(word, "arrive")) {
        check_counts();
        if (sscanf(arg, "%d %599[^\n]", &n, path) == 2) arrive(n, path);
        server_counts();
        settle(.03);
    } else if (str_eq(word, "gone")) {
        check_counts();
        int id = nth_live(atoi(arg));
        if (id) { mark.on = false; model_email_gone(m.em[id]->account, m.em[id]->jid); }
        server_counts();
        settle(.03);
    } else if (str_eq(word, "remark")) {
        int bit = 0;
        if (sscanf(arg, "%d %d", &n, &bit) == 2) {
            check_counts();
            int id = nth_live(n);
            mark.on = false;
            const char *kw = bit == 0 ? "$seen" : bit == 1 ? "$flagged" : bit == 2 ? "$answered" : "$junk";
            if (id) model_keywords(m.em[id], &kw, 1), model_email_ready(m.em[id], false); // as jmap_sync.c does
            server_counts();
            model_changed(CH_EMAILS | CH_BOXES);
        }
        settle(.03);
    } else if (str_eq(word, "nobody")) {
        int id = nth_live(atoi(arg));
        if (id) model_body(m.em[id], BODY_FAILED);
        settle(.03);
    } else if (str_eq(word, "unlock")) { app.locked = false; redraw_all(); settle(.05); }
    else if (str_eq(word, "calm")) {
        for (int k = 0; k < uis.n; k++) {
            Window *of = uis.v[k]->win;
            for (int i = 0; i < 24 && ui_of(of) && ui_ov_top(ui_of(of)); i++) {
                headless_event(of, &(Event){.type = EV_KEY, .key = KEY_ESC, .down = true});
                pass(.3);
                UI *now = ui_of(of);
                if (i < 4 || !now || !ui_ov_top(now)) continue;
                bool asks = false; // "Leave without saving?": to that Esc says no, for ever
                for (int j = 0; j < now->s->nodes.n; j++) asks |= now->s->nodes.v[j].layer == ui_ov_top(now)->id && str_eq(now->s->nodes.v[j].role, "dialog") && ui_ov_top(now)->r.w <= 640 && ui_ov_top(now)->r.h <= 340;
                static const int YES[] = {KEY_TAB, KEY_TAB, KEY_ENTER}; // "Leave" is the second answer, or the first
                for (int j = i / 2 % 2; asks && j < 3; j++) headless_event(of, &(Event){.type = EV_KEY, .key = YES[j], .down = true}), pass(.3);
            }
            UI *u = ui_of(of);
            const Overlay *o = u ? ui_ov_top(u) : NULL;
            if (o && !app.setup_open && !app.locked) monkey_fail("overlay", "24 times Esc and an overlay (kind %d, %g x %g) is still over \"%s\"", o->kind, (double)o->r.w, (double)o->r.h, win_title(of));
        }
    } else if (str_eq(word, "rest")) {
        pass(2.2);
        for (int i = 0; i < 40; i++) { // a countdown in a toast may still run
            int t = 0;
            for (int k = 0; k < uis.n; k++) t += uis.v[k]->s->toasts.n;
            if (!t) break;
            pass(1);
        }
        pass(.5);
        bool typing = false; // the text cursor blinks for ten seconds, and only that
        for (int k = 0; k < uis.n; k++) typing |= ui_typing(uis.v[k]);
        long from = monkey_frames;
        if (typing) {
            pass(5);
            long moves = monkey_frames - from - 11 * uis.n;
            if (moves > 0 && moves <= 20) from = monkey_frames, pass(5); // one message that comes or goes, as below; more is no message
            if (monkey_frames - from > 11 * uis.n && !app_run.quitting) monkey_fail("redrawing", "%ld frames in 5 s of rest with a text cursor", monkey_frames - from);
            pass(6);
        }
        from = monkey_frames;
        pass(5);
        if (monkey_frames - from > 3) from = monkey_frames, pass(5); // one message that comes or goes by itself is no unrest
        if (monkey_frames - from > 3 && !app_run.quitting) monkey_fail("redrawing", "%ld frames in 5 s of rest", monkey_frames - from);
    } else if (str_eq(word, "wreck")) wreck(arg);
    else if (str_eq(word, "mark")) undo_mark();
    else if (str_eq(word, "undoall")) undo_all();
    else return false;
    return true;
}
static void run_line(const char *line) {
    snprintf(now_doing, sizeof now_doing, "%s", line);
    static char copy[8192];
    snprintf(copy, sizeof copy, "%s", line);
    steps_done++;
    failing = false;
    script_line = (int)steps_done;
    static int slow = -1;
    if (slow < 0) slow = getenv("MONKEY_SLOW") != NULL;
    double from = slow ? cpu_of_main() : 0;
    if (setjmp(script_out)) failing = true;
    else if (!own_command(copy) && app.win) script_command(copy);
    if (slow && cpu_of_main() - from > .3) fprintf(stderr, "%.2f s: %s\n", cpu_of_main() - from, line);
    check();
}

// ── Making things up ────────────────────────────────────────────
static const char *const TEXTS[] = {
    "hello", "Dear Nino, thank you for the letter", "გამარჯობა, როგორ ხარ?", "Привет, как дела?", "مرحبا بك في البريد", "שלום עולם", "你好，世界", "こんにちは", "안녕하세요", "नमस्ते दुनिया",
    "ไทยไม่มีเว้นวรรค", "👩‍👩‍👧‍👦🏳️‍🌈👍🏽", "Z͑ͫ̓ͪ̂ͫ̽͏̴̙̤̞͉͚̯̞̠͍A̴̵̜̰͔ͫ͗͢L̠ͨͧͩ͘G̴̻͈͍͔̹̑͗̎̅͛́Ǫ̵̹̻̝̳͂̌̌͘!", "a‮b‬c‍​﻿", "from:nino has:attachment", "is:unread OR (from:", "\"\"\" -- NOT", "in:inbox before:2026 larger:1M",
    "ana@example.org", "ana@example.org, \"B, C\" <b@example.org>; ", "tomorrow 5pm", "every monday 10:00-11:30", "31 February 25:61", "lunch with Ana next friday at noon in Batumi", "# heading", "- item", "**bold** _it_ `code`",
    "https://example.org/?q=1&b=<x>", ":smile", ";quote", "please see the attached file", "%s%n%d%x", "<b>&amp;</b><script>", "0", "-1", "99999999999999999999", "1.5e400", "a/b/../c", "::::", "    ", ",", "\\", "'",
    "Donaudampfschifffahrtsgesellschaftskapitänsmützenabzeichenverordnungsdurchführungsgesetzesänderung", "ß ẞ İ ı ǅ ﬁ", "é é ệ",
};
static const char *const KEYS[] = {"enter", "esc", "tab", "shift+tab", "space", "backspace", "delete", "left", "right", "up", "down", "home", "end", "pageup", "pagedown", "menu", "insert", "f1", "f5", "f10", "shift+f10", "f11", "f12"};
static const char *const CTRLS[] = {"a", "b", "c", "d", "e", "f", "g", "h", "i", "j", "k", "l", "m", "n", "o", "p", "r", "s", "t", "u", "v", "w", "x", "y", "z", "1", "2", "3", "0", "=", "-", ",", ".", "/", "enter", "backspace", "delete", "left", "right", "up", "down", "home", "end", "tab", "space"};
static const char *const SETS[] = {"density", "preview", "layout", "font", "threads", "newest", "split", "still", "group", "stamps", "images", "after", "markread", "darkletters", "monday", "clock24", "markdown", "spell", "keys"};
static Vec(char *) files, letters_there; // $MONKEY_FILES: a list of paths
static bool quiet_time; // between mark and undoall: nothing that waits long or comes from outside

static void say(const char *fmt, ...) PRINTF(1, 2);
static void say(const char *fmt, ...) { // write it down, then do it
    char line[8192];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line - 1, fmt, ap);
    va_end(ap);
    size_t n = strlen(line);
    for (size_t i = 0; i < n; i++) if (line[i] == '\n' || line[i] == '\r') line[i] = ' ';
    if (log_fd >= 0) {
        line[n] = '\n';
        if (write(log_fd, line, n + 1) < 0) {}
        line[n] = 0;
    }
    run_line(line);
}
static void window_size(float *w, float *h) {
    *w = 800, *h = 600;
    Window *t = target_win();
    if (t) win_size(t, w, h, NULL);
}
// A place worth a click: mostly on something, by its name where that is clear
static const char *place(void) {
    static char out[4][400];
    static int turn;
    char *o = out[turn++ & 3];
    float w, h;
    window_size(&w, &h);
    UI *u = target_ui();
    int n = 0;
    const AccessNode *v = u ? ui_access_nodes(u, &n) : NULL;
    if (n && chance(82)) {
        const Overlay *top = ui_ov_top(u);
        for (int tries = 0; tries < 12; tries++) {
            const AccessNode *a = &v[below(n)];
            float cx = a->r.x + a->r.w / 2, cy = a->r.y + a->r.h / 2;
            if (a->r.w < 1 || a->r.h < 1 || cx < 0 || cy < 0 || cx >= w || cy >= h) continue;
            if (top && a->layer != top->id && tries < 8 && !chance(10)) continue;
            if (str_eq(a->role, "label") && tries < 4) continue;
            Rect r;
            if (a->name && a->role && *a->name && strlen(a->name) < 120 && !strpbrk(a->name, "\"\n\r") && strspn(a->role, "abcdefghijklmnopqrstuvwxyz") == strlen(a->role) &&
                ui_access_find(u, a->name, a->role, &r) && r.x == a->r.x && r.y == a->r.y) snprintf(o, 400, "\"%s\" %s", a->name, a->role);
            else snprintf(o, 400, "%.0f %.0f", (double)cx, (double)cy);
            return o;
        }
    }
    if (chance(4)) snprintf(o, 400, "%d %d", below(9000) - 2000, below(7000) - 2000);
    else snprintf(o, 400, "%d %d", below((int)w), below((int)h));
    return o;
}
static void spot(float *x, float *y) { // the same as numbers
    float w, h;
    window_size(&w, &h);
    const char *p = place();
    Rect r;
    char name[256] = "", role[32] = "";
    if (*p == '"' && sscanf(p, "\"%255[^\"]\" %31[a-z]", name, role) == 2 && monkey_find(NULL, name, role, &r)) *x = r.x + r.w / 2, *y = r.y + r.h / 2;
    else if (sscanf(p, "%f %f", x, y) != 2) *x = w / 2, *y = h / 2;
}
static const char *a_file(void) { return files.n ? files.v[below(files.n)] : "/etc/passwd"; }

enum { K_KEY, K_SHORTCUT, K_CTRL, K_TYPE, K_TEXT, K_CLICK, K_RCLICK, K_DCLICK, K_MODCLICK, K_MOVE, K_DRAG, K_SCROLL, K_SWIPE, K_TOUCH, K_SIZE, K_LOOK, K_SET, K_CMD, K_FILE,
       K_WINDOW, K_WAIT, K_CLOCK, K_SERVER, K_FLOOD, K_IME, K_FOCUS, K_CHECK, K_UNDO, K_CLOSE, K_MASH, K_N };
static const int USUAL[K_N] = {[K_KEY] = 14, [K_SHORTCUT] = 8, [K_CTRL] = 5, [K_TYPE] = 7, [K_TEXT] = 2, [K_CLICK] = 34, [K_RCLICK] = 4, [K_DCLICK] = 3, [K_MODCLICK] = 3, [K_MOVE] = 3,
    [K_DRAG] = 4, [K_SCROLL] = 4, [K_SWIPE] = 3, [K_TOUCH] = 4, [K_SIZE] = 2, [K_LOOK] = 1, [K_SET] = 1, [K_CMD] = 12, [K_FILE] = 3, [K_WINDOW] = 3, [K_WAIT] = 6, [K_CLOCK] = 1,
    [K_SERVER] = 3, [K_FLOOD] = 0, [K_IME] = 1, [K_FOCUS] = 1, [K_CHECK] = 1, [K_UNDO] = 1, [K_CLOSE] = 0, [K_MASH] = 1};
static const Cmd ACTS[] = {CMD_ARCHIVE, CMD_TRASH, CMD_SPAM, CMD_READ, CMD_UNREAD, CMD_TOGGLE_READ, CMD_STAR, CMD_PIN, CMD_MUTE, CMD_BLOCK, CMD_NEXT, CMD_PREV, CMD_SELECT, CMD_SELECT_ALL, CMD_OPEN,
    CMD_GO_INBOX, CMD_GO_STARRED, CMD_GO_SENT, CMD_GO_ARCHIVE, CMD_GO_ALL, CMD_DELETE_FOREVER, CMD_MARK_ALL_READ};

static void usual_size(float scale) { // at most two million pixels: a session is to go on
    int w = 300 + below(1300), h = 300 + below(800);
    while ((float)w * (float)h * scale * scale > 2e6f) w = w * 4 / 5, h = h * 4 / 5;
    say("rawsize %d %d %g", w, h, (double)scale);
}
static void one_thing(const int *weights, int sum) {
    int k = 0;
    for (int at = below(sum); at >= weights[k]; k++) at -= weights[k];
    float w, h, x, y;
    window_size(&w, &h);
    switch (k) {
    case K_KEY: {
        const char *key = KEYS[below(COUNT(KEYS))];
        int n = chance(20) ? 2 + below(12) : 1;
        for (int i = 0; i < n; i++) say("key %s%s", chance(12) ? "shift+" : "", str_starts(key, "shift+") ? key + 6 : key);
        break;
    }
    case K_SHORTCUT: {
        const char *key = cmd_key((Cmd)(1 + below(CMD_QUIT - 1)));
        if (key && *key) say("key %s", key);
        break;
    }
    case K_CTRL: say("key %s%s%s", chance(85) ? "ctrl+" : "alt+", chance(25) ? "shift+" : "", CTRLS[below(COUNT(CTRLS))]); break;
    case K_TYPE: say("type %s", TEXTS[below(COUNT(TEXTS))]); if (chance(40)) say("key %s", chance(70) ? "enter" : "tab"); break;
    case K_TEXT: say("text %s", TEXTS[below(COUNT(TEXTS))]); break;
    case K_CLICK: say("%s %s", chance(97) ? "click" : "mclick", place()); break;
    case K_RCLICK: say("rclick %s", place()); break;
    case K_DCLICK: say("dclick %s", place()); break;
    case K_MODCLICK: say("hold %s", chance(50) ? "ctrl" : chance(80) ? "shift" : "ctrl shift"); say("click %s", place()); if (chance(60)) say("click %s", place()); say("hold"); break;
    case K_MOVE: say("move %s", place()); if (chance(30)) say("wait 700"); break;
    case K_DRAG: {
        int how = below(10);
        if (how < 6) say("drag %s %s", place(), place());
        else if (how < 8) { say("dragover %s %s", place(), place()); if (chance(50)) say("key esc"); if (chance(30)) say("leave"); say("release"); }
        else { spot(&x, &y); say("down %.0f %.0f%s", (double)x, (double)y, chance(20) ? " right" : ""); one_thing(weights, sum); say("up %d %d", below((int)w), below((int)h)); }
        break;
    }
    case K_SCROLL: say("scroll %s %d %d", place(), chance(15) ? below(400) - 200 : 0, (below(9) - 4) * (chance(10) ? 4000 : 100)); break;
    case K_SWIPE: say("swipe %s %d %d%s", place(), chance(60) ? below(800) - 400 : 0, chance(50) ? below(1600) - 800 : 0, chance(15) ? " hold" : ""); break;
    case K_TOUCH: {
        int how = below(10);
        spot(&x, &y);
        if (how < 5) say("tap %.0f %.0f", (double)x, (double)y);
        else if (how < 8) say("touch %.0f %.0f %d %d", (double)x, (double)y, below(600) - 300, below(1200) - 600);
        else if (how < 9) say("longdrag %.0f %.0f %d %d", (double)x, (double)y, below(600) - 300, below(600) - 300);
        else say("pinch %.0f %.0f %d", (double)x, (double)y, below(30) - 15);
        break;
    }
    case K_SIZE: {
        static const float SCALES[] = {1, 1, 1, 2, 1.25f, 1.5f, 1.75f, .5f, 3, 4, .25f, 1.3333f};
        float s = SCALES[below(COUNT(SCALES))];
        int how = below(20);
        if (how < 1) say("rawsize 1 1 %g", (double)s);
        else if (how < 2) say("rawsize 5000 3000 1");
        else if (how < 4) say("rawsize %d %d %g", 1 + below(400), 1 + below(400), (double)s);
        else if (how < 5) say("decorated %s", chance(50) ? "yes" : "no");
        if (how < 4 && chance(80)) one_thing(weights, sum); // these are visited, not lived in
        if (how < 2 || how > 4 || chance(70)) usual_size(s > 2 ? 1 : s);
        break;
    }
    case K_LOOK: if (chance(60)) say("theme %s", chance(50) ? "dark" : "light"); else say("lang %s", chance(60) ? "ka" : "en"); break;
    case K_SET: if (chance(15)) say("set textscale %d", 70 + below(180)); else say("set %s %d", SETS[below(COUNT(SETS))], below(4)); break;
    case K_CMD: say("cmd %s", cmd_slug((Cmd)(1 + below(CMD_QUIT - 1)))); break;
    case K_FILE: {
        const char *f = a_file();
        static const char *const MIMES[] = {"text/plain", "text/html", "image/png", "text/uri-list", "application/octet-stream", "text/calendar", "message/rfc822"};
        const char *type = MIMES[below(COUNT(MIMES))];
        int how = below(10);
        if (how < 5) say("drop %s %s", place(), f);
        else if (how < 6) { spot(&x, &y); say("dropdata %.0f %.0f %s %s", (double)x, (double)y, type, f); }
        else say("paste %s %s", type, f);
        break;
    }
    case K_WINDOW:
        if (chance(25)) say("cmd new-window");
        say("use %d", below(4));
        break;
    case K_WAIT: say("wait %d", quiet_time ? below(120) : chance(80) ? below(600) : below(20000)); break;
    case K_CLOCK: if (!quiet_time) say("jump %d", chance(50) ? below(172800) - 86400 : (below(200) - 100) * 864000); break;
    case K_SERVER:
        if (quiet_time) break;
        if (chance(40) && letters_there.n) say("arrive %d %s", 1 + below(3), letters_there.v[below(letters_there.n)]);
        else if (chance(50)) say("gone %d", below(500));
        else if (chance(70)) say("remark %d %d", below(500), below(4));
        else say("nobody %d", below(500));
        break;
    case K_FLOOD: if (!quiet_time && letters_there.n) say("arrive %d %s", 50 + below(300), letters_there.v[below(letters_there.n)]); break;
    case K_IME: if (chance(60)) say("preedit %s", chance(70) ? TEXTS[below(COUNT(TEXTS))] : ""); else say("delaround %d %d", below(9), below(9)); break;
    case K_FOCUS: say("focus no"); if (chance(50)) one_thing(weights, sum); say("focus yes"); break;
    case K_CHECK: if (!quiet_time) say("%s", chance(70) ? "calm" : "rest"); break;
    case K_UNDO:
        if (quiet_time) break;
        quiet_time = true;
        say("calm");
        say("cmd go-mail");
        say("mark");
        for (int i = 3 + below(12); i--;) {
            say("cmd %s", cmd_slug(ACTS[below(COUNT(ACTS))]));
            if (chance(15)) say("cmd %s", chance(60) ? "undo" : "redo");
        }
        say("undoall");
        quiet_time = false;
        break;
    case K_CLOSE: if (target && target_win() != app.win) say("closewin"); break;
    case K_MASH: for (int i = 3 + below(25); i--;) say("key %c", 'a' + below(26)); break;
    }
    if (app.locked && chance(5)) say("unlock");
}
static void read_list(void) {
    Buf b = {0};
    const char *from = getenv("MONKEY_FILES");
    if (!from || !read_file(from, &b)) return;
    for (char *save, *l = strtok_r(b.p, "\n", &save); l; l = strtok_r(NULL, "\n", &save)) {
        vec_push(&files, xstrdup(l));
        if (str_ends(l, ".eml")) vec_push(&letters_there, xstrdup(l));
    }
    buf_free(&b);
}

// ── Long runs: a line for each hour of made time ────────────────
static void sample(FILE *f) {
    long rss = 0, fds = 0, threads = 0;
    char t[256];
    FILE *s = fopen("/proc/self/status", "r");
    while (s && fgets(t, sizeof t, s)) { sscanf(t, "VmRSS: %ld", &rss); sscanf(t, "Threads: %ld", &threads); }
    if (s) fclose(s);
    for (int i = 0; i < 1024; i++) fds += fcntl(i, F_GETFD) >= 0;
    struct timespec c;
    __real_clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &c);
    int letters = 0;
    for (int i = 1; i < m.n_em; i++) letters += email_live(i);
    fprintf(f, "%.2f\t%ld\t%ld\t%ld\t%ld\t%.1f\t%ld\t%d\t%d\n", (double)(atomic_load(&clock_ns) - 1000000000000ll) / 3.6e12, steps_done, rss / 1024, fds, threads, (double)c.tv_sec + (double)c.tv_nsec / 1e9, monkey_frames, letters, uis.n);
    fflush(f);
}

static void session(u64 seed, long steps) {
    dice = seed * 0x9E3779B97F4A7C15ull + 1;
    for (int i = 0; i < 8; i++) roll(&dice);
    their_dice = seed + 77;
    // Each session has its own habits: some things often, some never
    int weights[K_N], sum = 0;
    for (int i = 0; i < K_N; i++) weights[i] = chance(25) ? 0 : USUAL[i] * (chance(20) ? 4 : 1);
    if (chance(6)) weights[K_FLOOD] = 1;
    if (chance(25)) weights[K_CLOSE] = 2;
    if (getenv("MONKEY_SOAK")) weights[K_FLOOD] = weights[K_CLOCK] = 0, weights[K_CLOSE] = 6;
    weights[K_CLICK] = MAX(weights[K_CLICK], 5);
    for (int i = 0; i < K_N; i++) sum += weights[i];
    if (!getenv("MONKEY_SOAK")) {
        if (chance(60)) usual_size(chance(80) ? 1 : 2);
        if (chance(30)) say("lang ka");
        if (chance(40)) say("theme light");
        if (chance(10)) say("decorated no");
    }
    static const Cmd VIEWS[] = {CMD_GO_INBOX, CMD_GO_CALENDAR, CMD_GO_CONTACTS, CMD_COMPOSE, CMD_SETTINGS, CMD_SEARCH};
    if (chance(60)) say("cmd %s", cmd_slug(VIEWS[below(COUNT(VIEWS))]));
    FILE *table = getenv("MONKEY_SOAK") ? open_chosen(getenv("MONKEY_SOAK"), "w") : NULL;
    if (getenv("MONKEY_SOAK") && !table) { perror(getenv("MONKEY_SOAK")); exit(2); }
    if (table) fputs("hours\tsteps\trss_mb\tfds\tthreads\tcpu_s\tframes\tletters\twindows\n", table);
    double next = 0;
    while (steps_done < steps && !app_run.quitting) {
        one_thing(weights, sum);
        if (!table) continue;
        if (chance(3)) say("wait %d", 60000 + below(600000));
        if (chance(1)) { say("calm"); say("cmd go-inbox"); }
        while (uis.n > 6) { target = uis.v[uis.n - 1]->win; run_line("closewin"); target = NULL; }
        if (now_s() < next) continue;
        next = now_s() + 3600;
        sample(table);
    }
    if (!app_run.quitting) { say("hold"); say("calm"); say("rest"); }
    if (table) { sample(table); fclose(table); }
}
static void replay(const char *path) {
    Buf b = {0};
    if (str_eq(path, "-")) for (char c[4096]; fgets(c, sizeof c, stdin);) buf_str(&b, c);
    else if (!read_file(path, &b)) die("cannot read %s", path);
    for (char *line = b.p, *next; line && *line && !app_run.quitting; line = next) {
        next = strchr(line, '\n');
        if (next) *next++ = 0;
        if (*line && *line != '#') run_line(line);
        if (failing && getenv("MONKEY_STRICT")) monkey_fail("script", "line %ld did not work", steps_done);
    }
    buf_free(&b);
}

void script_run(const char *path) {
    static pthread_t self, watcher;
    static char stack[65536];
    self = pthread_self();
    pthread_getcpuclockid(self, &main_cpu);
    sigaltstack(&(stack_t){.ss_sp = stack, .ss_size = sizeof stack}, NULL);
    void *warm_up[2];
    backtrace(warm_up, 2); // loads what it needs now, not in the handler
    signal(SIGUSR2, on_crash);
#ifndef __SANITIZE_ADDRESS__
    static const int BAD[] = {SIGSEGV, SIGBUS, SIGFPE, SIGILL, SIGABRT};
    for (int i = 0; i < COUNT(BAD); i++) sigaction(BAD[i], &(struct sigaction){.sa_handler = on_crash, .sa_flags = SA_ONSTACK}, NULL);
#endif
    if (getenv("MONKEY_HANG")) hang_after = atof(getenv("MONKEY_HANG"));
    if (getenv("MONKEY_DIR")) snprintf(monkey_dir, sizeof monkey_dir, "%s", getenv("MONKEY_DIR"));
    if (getenv("MONKEY_COMPARE")) monkey_compare_every = atoi(getenv("MONKEY_COMPARE"));
    if (getenv("MONKEY_LOG")) { // behind the program's own fence (sys/self.c), so not by open()
        FILE *f = open_chosen(getenv("MONKEY_LOG"), "we");
        if (!f) { perror(getenv("MONKEY_LOG")); exit(2); }
        log_fd = fileno(f);
    }
    atexit(on_exit_early);
    polled_at = real_ns();
    pthread_attr_t at;
    pthread_attr_init(&at);
    __real_pthread_create(&watcher, &at, watch, &self);
    pthread_attr_destroy(&at);
    in_session = true;
    if (!getenv("MONKEY_LOUD")) { int null = open("/dev/null", O_WRONLY); fflush(stdout); dup2(null, 1); close(null); }
    script_name = path;
    settle(.05);
    unsigned long long seed = 1;
    long steps = 500;
    if (sscanf(path, "monkey:%llu:%ld", &seed, &steps) >= 1) { read_list(); session(seed, steps); }
    else replay(path);
    in_session = false;
    fprintf(stderr, "MONKEY good: %ld steps, %ld frames, %ld compared, %.3f h, longest turn %.3f s, %.1f s of waiting for threads, %.1f s of work, in: %s\n", steps_done, monkey_frames, monkey_compared,
            (double)(atomic_load(&clock_ns) - 1000000000000ll) / 3.6e12, atomic_load(&worst_turn), waited, cpu_of_main(), worst_in);
    snprintf(now_doing, sizeof now_doing, "leaving");
    for (int i = 0; i < files.n; i++) free(files.v[i]);
    for (int i = 0; i < letters_there.n; i++) free(letters_there.v[i]);
    vec_free(&files);
    vec_free(&letters_there);
    free(mark.v);
    mark.v = NULL;
    if (!app_run.quitting) app_quit();
}
__attribute__((constructor)) static void first(void) {
    is_main = true;
    polled_at = real_ns();
    if (getenv("MONKEY_THREADS")) pool_threads = atol(getenv("MONKEY_THREADS"));
}
