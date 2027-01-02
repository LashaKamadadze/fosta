// How long one waits, on the real clock, told from the picture alone, so that any two versions can be compared (speed.sh):
//   first   from the deed until the first frame in which anything changed where one looks
//   whole   until the last one that still changed something there (animations are off; a blinking caret does not count)
//   stuck   the longest time the interface answered nothing in between
//   its cpu the processor time of the interface thread in the most expensive of these steps
//   Minstr  its instructions, in millions: the same however busy the machine is
//   rest    its cycles in ms of a processor of 4.5 GHz: about what it takes on this machine at rest, and rather more on one that is not (memory that others use as well). Without the kernel
// TIMES=1: when it was stuck, for perf report --time (perf record -k CLOCK_MONOTONIC)
// And scrolling at 120 steps a second: what a frame costs, and how many showed something else than is there when one waits.
// SCENES="...": open boxes search compose typing long mega look quick scroll pages answers many book days talk list_to texts. book50: 50,000 people instead of 20,000. FILM=folder: every frame as a picture; TRACE=1: every change
#define script_run script_run_plain
#include "app/script.c"
#undef script_run
#include "app/contacts.h"
#include "app/settings.h"
#include "mail/model.h"
#include "wl/plat.h"
#include <linux/perf_event.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

typedef struct { Window base; Target *target; u32 *px; int pw, ph; } Seen; // begins like HWindow in wl/headless.c
enum { DOWN = 8, ACROSS = 3, MOST = 600, ROUNDS = 40 };
static float lx0, ly0, lx1, ly1; // where one looks, in logical pixels
static u32 *old_px, *now_px;
static int n_px, cap_px;
static struct { double at, cost; int changed; } fr[MOST];
static int n_fr;
static double frame_from, sampling, t0;
static bool filming;
static void film_keep(const Seen *s, double at);

static void sample(Window *w) {
    Seen *s = (Seen *)w;
    float k = (float)s->pw / (float)w->w;
    int x0 = (int)(lx0 * k), x1 = MIN(s->pw, (int)(lx1 * k)), y0 = (int)(ly0 * k), y1 = MIN(s->ph, (int)(ly1 * k));
    int need = ((x1 - x0) / ACROSS + 2) * ((y1 - y0) / DOWN + 2);
    if (need > cap_px) cap_px = need, old_px = xrealloc(old_px, (size_t)need * 4), now_px = xrealloc(now_px, (size_t)need * 4);
    n_px = 0;
    for (int y = y0; y < y1; y += DOWN) for (int x = x0 + y / DOWN % ACROSS; x < x1; x += ACROSS) now_px[n_px++] = s->px[y * s->pw + x];
}
static int differing(const u32 *a, const u32 *b, int n) { int c = 0; for (int i = 0; i < n; i++) c += a[i] != b[i]; return c; }

void __real_ui_begin(UI *ui);
void __wrap_ui_begin(UI *ui);
void __wrap_ui_begin(UI *ui) { if (ui == app.ui) frame_from = now_s(); __real_ui_begin(ui); }
void __real_win_present(Window *w, DrawList *d);
void __wrap_win_present(Window *w, DrawList *d);
void __wrap_win_present(Window *w, DrawList *d) {
    __real_win_present(w, d);
    if (w != app.win || !((Seen *)w)->px) return;
    double t = now_s();
    int before = n_px;
    sample(w);
    int changed = before == n_px ? differing(old_px, now_px, n_px) : n_px;
    u32 *x = old_px; old_px = now_px, now_px = x; // old_px: what is on the screen
    if (n_fr < MOST) fr[n_fr].at = t, fr[n_fr].cost = t - frame_from, fr[n_fr].changed = changed, n_fr++;
    if (filming) film_keep((Seen *)w, t);
    sampling += now_s() - t;
}
static void look(float x0, float y0, float x1, float y1) { lx0 = x0, ly0 = y0, lx1 = x1, ly1 = y1; n_px = 0; ui_repaint(app.ui); settle(.05); }
static void reader(void) { look(720, 70, 1500, 950); }
static void everything(void) { look(0, 0, 1536, 960); }

typedef struct { double first[ROUNDS], whole[ROUNDS], stuck[ROUNDS], cost[ROUNDS], work[ROUNDS], ins[ROUNDS], cyc[ROUNDS]; int n, never; } Got;
// FILM=folder: every frame of a deed as a picture. Kept in memory and written afterwards, so that writing costs no time
static u32 *kept[120];
static double kept_at[120];
static int n_kept, n_film;
static bool filming;
static int up(const void *a, const void *b) { return *(const double *)a < *(const double *)b ? -1 : *(const double *)a > *(const double *)b; }
static double med(double *v, int n) { qsort(v, (size_t)n, sizeof *v, up); return v[n / 2] * 1e3; }
static double work_most, ins_most, cyc_most, still; // the longest that nothing was answered, also where nothing changed
static void tell(const char *name, Got *g) {
    if (!g->n) { printf("%-38s nothing changed (%d times), %.1f ms of work, %.1f Minstr, %.1f at rest%s", name, g->never, work_most * 1e3, ins_most, cyc_most / 4.5, still < .05 ? "\n" : ""); work_most = ins_most = cyc_most = 0; if (still >= .05) printf(", and STOOD STILL for %.0f ms\n", still * 1e3); still = 0; return; }
    still = 0;
    double a = med(g->first, g->n), b = med(g->whole, g->n), c = med(g->stuck, g->n), d = med(g->cost, g->n), e = med(g->work, g->n), f = med(g->ins, g->n), h = med(g->cyc, g->n);
    printf("%-38s %3d  %7.1f %7.1f %7.1f  %7.1f %7.1f %7.1f  %7.1f %7.1f  %6.1f %6.1f  %6.1f %6.1f  %6.1f %6.1f  %6.1f %6.1f%s\n", name, g->n, a, g->first[0] * 1e3, g->first[g->n - 1] * 1e3, b, g->whole[0] * 1e3, g->whole[g->n - 1] * 1e3, c,
           g->stuck[g->n - 1] * 1e3, d, g->cost[g->n - 1] * 1e3, e, work_most * 1e3, f / 1e3, ins_most, h / 1e3 / 4.5, cyc_most / 4.5, g->never ? "  (some changed nothing)" : "");
    work_most = ins_most = cyc_most = 0;
    fflush(stdout);
}
static void film_keep(const Seen *s, double at) {
    if (n_kept == COUNT(kept)) return;
    size_t n = (size_t)s->pw * (size_t)s->ph * 4;
    kept[n_kept] = xmalloc(n), kept_at[n_kept] = at;
    memcpy(kept[n_kept++], s->px, n);
}
__attribute__((weak)) bool write_chosen(const char *path, const void *p, size_t n, int mode); // versions before the fence have none
static void film_write(void) {
    Seen *s = (Seen *)app.win;
    for (int i = 0; i < n_kept; i++) {
        char path[300];
        snprintf(path, sizeof path, "%s/%02d-%03d-%04d.ppm", getenv("FILM"), n_film, i, (int)((kept_at[i] - t0) * 1e3));
        Buf b = {0};
        buf_fmt(&b, "P6 %d %d 255\n", s->pw, s->ph);
        for (int k = 0; k < s->pw * s->ph; k++) { u32 c = kept[i][k]; buf_add(&b, (u8[]){(u8)(c >> 16), (u8)(c >> 8), (u8)c}, 3); }
        if (write_chosen) write_chosen(path, b.p, b.n, 0644); else write_file(path, b.p, b.n, 0644);
        buf_free(&b);
        free(kept[i]);
    }
    n_kept = 0, n_film++;
}
static void quiet(void) { // until nothing has moved for a while
    for (double end = now_s() + 4, still = now_s(); now_s() < end && now_s() - still < .25;) { n_fr = 0; loop_step(.004); for (int i = 0; i < n_fr; i++) if (fr[i].changed > n_px / 500) still = now_s(); }
}
static double watch_s = .7;
static bool (*deed_over)(void); // the end of this deed, where it has one of its own: then it is watched until that, and for a minute at most
static int counter, counter_c;
__attribute__((constructor)) static void counter_open(void) { // later the program may not
    struct perf_event_attr a = {.type = PERF_TYPE_HARDWARE, .size = sizeof a, .config = PERF_COUNT_HW_INSTRUCTIONS, .exclude_kernel = 1, .exclude_hv = 1};
    counter = (int)syscall(SYS_perf_event_open, &a, 0, -1, -1, PERF_FLAG_FD_CLOEXEC);
    a.config = PERF_COUNT_HW_CPU_CYCLES;
    counter_c = (int)syscall(SYS_perf_event_open, &a, 0, -1, -1, PERF_FLAG_FD_CLOEXEC);
}
static double instructions(void) { // of this thread, in millions
    u64 v = 0;
    return counter >= 0 && read(counter, &v, sizeof v) == sizeof v ? (double)v / 1e6 : 0;
}
static double cycles(void) { u64 v = 0; return counter_c >= 0 && read(counter_c, &v, sizeof v) == sizeof v ? (double)v / 1e6 : 0; }
static double thread_s(void) { struct timespec t; clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t); return (double)t.tv_sec + (double)t.tv_nsec * 1e-9; }
static int unended; // deeds of which the end was asked for and was not there: the program ends with 1
static void ended(bool is, const char *what) { if (!is) unended++, printf("  NOT at its end: %s\n", what); }
static void timed(Got *g, void (*deed)(int), int arg) {
    quiet();
    n_fr = 0;
    double stuck = 0, prev = t0 = now_s();
    filming = getenv("FILM") != NULL;
    double c0 = thread_s(), i0 = instructions(), y0 = cycles(), work = 0, ins = 0, cyc = 0;
    deed(arg);
    stuck = now_s() - prev;
    work = thread_s() - c0, ins = instructions() - i0, cyc = cycles() - y0;
    while (now_s() - t0 < (deed_over ? 60 : watch_s) + (act_long_goes(NULL, NULL, NULL) ? 60 : 0) && !(deed_over && deed_over())) { double a = now_s(); c0 = thread_s(), i0 = instructions(), y0 = cycles(); loop_step(.002); work = MAX(work, thread_s() - c0), ins = MAX(ins, instructions() - i0), cyc = MAX(cyc, cycles() - y0); if (now_s() - a > stuck) stuck = now_s() - a, prev = a; }
    ended(!act_long_goes(NULL, NULL, NULL) && (!deed_over || deed_over()), "a deed that takes long");
    if (getenv("TIMES")) printf("      stuck from %.6f to %.6f\n", prev, prev + stuck);
    work_most = MAX(work_most, work), ins_most = MAX(ins_most, ins), cyc_most = MAX(cyc_most, cyc);
    if (filming) filming = false, film_write();
    double first = 0, whole = 0, cost = 0;
    for (int i = 0; i < n_fr; i++) {
        cost = MAX(cost, fr[i].cost);
        if (fr[i].changed <= n_px / 2000) continue; // a caret, a clock
        if (getenv("TRACE")) printf("      %.1f ms: %d of %d\n", (fr[i].at - t0) * 1e3, fr[i].changed, n_px);
        if (first && fr[i].changed <= n_px / 50) continue; // the mark that it was read, a third of a second later
        if (!first) first = fr[i].at - t0;
        whole = fr[i].at - t0;
    }
    still = MAX(still, stuck);
    if (!first || g->n == ROUNDS) { g->never += !first; return; }
    g->first[g->n] = first, g->whole[g->n] = whole, g->stuck[g->n] = stuck, g->work[g->n] = work, g->ins[g->n] = ins, g->cyc[g->n] = cyc, g->cost[g->n++] = cost;
}

// ── Letters to measure with ─────────────────────────────────────
static const char *const words[] = {"the", "press", "kiln", "letters", "in", "Tbilisi", "and", "a", "shelf", "for", "winter", "paper", "ink", "with", "every", "morning",
                                    "report", "you", "asked", "about", "before", "Friday", "invoice", "we", "could", "meet", "at", "noon", "გამარჯობა", "schedule"};
static u32 seed = 7;
static u32 rnd(u32 n) { seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5; return seed % n; }
static void say(Buf *b, int n) { while (n--) { buf_str(b, words[rnd(COUNT(words))]); buf_ch(b, ' '); } }
static int thread_named(const char *subject) {
    for (int i = m.n_em - 1; i > 0; i--) if (email_live(i) && m.em[i]->subject && str_eq(m.em[i]->subject, subject)) return m.em[i]->thread;
    return 0;
}
// Written before main(): afterwards the program may write in its own folders only (sys/self.c)
enum { LONG = 110000, MEGA = 1000000, COPIES = 5 };
static char letters_at[64];
static void letter_write(const char *title, int n, size_t size) { // HTML with cards, tables and lists until it is so large
    char path[100];
    Buf b = {0};
    buf_fmt(&b, "From: Long Letters <long@perf.example>\r\nTo: me@perf.example\r\nSubject: %s %d\r\nMessage-ID: <%zu-%d-%d@perf.example>\r\nDate: Thu, 24 Dec 2026 01:00:00 +0000\r\n"
            "MIME-Version: 1.0\r\nContent-Type: text/html; charset=utf-8\r\nContent-Transfer-Encoding: 8bit\r\n\r\n<html><head><style>.card{border:1px solid #ccc;border-radius:8px;padding:12px;margin:12px 0}"
            "td{padding:6px;border-bottom:1px solid #ddd}h2{color:#1C5C9E}.big{font-size:18px;line-height:1.5}</style></head><body>", title, n, size, n, (int)getpid());
    for (int i = 0; b.n < size; i++) {
        buf_fmt(&b, "<div class=card><h2>Part %d: ", i + 1); say(&b, 5);
        buf_str(&b, "</h2>\r\n<p class=big>");
        for (int k = 0; k < 12; k++) { say(&b, 9); buf_str(&b, "<b>"); say(&b, 2); buf_str(&b, "</b>.\r\n"); }
        buf_str(&b, "</p><table width=100%>");
        for (int k = 0; k < 5; k++) { buf_str(&b, "<tr><td>"); say(&b, 3); buf_str(&b, "</td><td>"); say(&b, 7); buf_fmt(&b, "</td><td align=right>%u.%02u</td></tr>\r\n", rnd(900), rnd(100)); }
        buf_str(&b, "</table><ul>");
        for (int k = 0; k < 4; k++) { buf_str(&b, "<li>"); say(&b, 14); buf_str(&b, "</li>\r\n"); }
        buf_str(&b, "</ul></div>");
    }
    buf_str(&b, "</body></html>");
    snprintf(path, sizeof path, "%s/%s-%d.eml", letters_at, title, n);
    FILE *f = fopen(path, "w");
    if (f) fwrite(b.p, 1, b.n, f), fclose(f);
    buf_free(&b);
}
static void letters_gone_now(void *unused) {
    (void)unused;
    char path[100];
    for (int i = 0; i < 2 * COPIES; i++) { snprintf(path, sizeof path, "%s/%s-%d.eml", letters_at, i % 2 ? "Long" : "Mega", i / 2); unlink(path); }
    static const char *const more[] = {"book.vcf", "days.ics", "more.vcf"};
    for (int i = 0; i < COUNT(more); i++) { snprintf(path, sizeof path, "%s/%s", letters_at, more[i]); unlink(path); }
    rmdir(letters_at);
}
__attribute__((weak)) extern void (*run_outside)(void (*fn)(void *user), void *user); // the program itself may only write in its own folders
static void letters_gone(void) { if (&run_outside) run_outside(letters_gone_now, NULL); else letters_gone_now(NULL); }
static bool scene_asked(const char *s) { const char *list = getenv("SCENES"), *at = list ? strstr(list, s) : ""; return at != NULL; }
static int people_most(void) { return scene_asked("book50") ? 50000 : 20000; }
static const char *const GIVEN[] = {"Nino", "Ana", "Dato", "Eka", "Levan", "Salome", "Giorgi", "Tamar", "ნინო", "Otar"}, *const FAMILY[] = {"Beridze", "Kancheli", "Lomidze", "Gelashvili", "Maisuradze", "Kapanadze", "Abashidze"};
enum { DAYS = 5000 };
static void book_write(void) { // an address book and a calendar
    char path[100];
    FILE *f = NULL;
    for (int more = 0; more < 2; more++) { // more: each of them with a number that is new
    snprintf(path, sizeof path, more ? "%s/more.vcf" : "%s/book.vcf", letters_at);
    f = fopen(path, "w");
    for (int i = 0; f && i < people_most(); i++)
        fprintf(f, more ? "BEGIN:VCARD\r\nVERSION:3.0\r\nFN:%s %s %d\r\nN:%s;%s;%d;;\r\nEMAIL;TYPE=WORK:p%d@perf.example\r\nEMAIL;TYPE=HOME:q%d@home.example\r\nTEL;TYPE=CELL:+995 577 %06d\r\nORG:House %d\r\nEND:VCARD\r\n" : "BEGIN:VCARD\r\nVERSION:3.0\r\nFN:%s %s %d\r\nN:%s;%s;%d;;\r\nEMAIL;TYPE=WORK:p%d@perf.example\r\nEMAIL;TYPE=HOME:q%d@home.example\r\nTEL;TYPE=CELL:+995 555 %06d\r\nORG:House %d\r\nNOTE:met at noon\r\nEND:VCARD\r\n",
                GIVEN[i % COUNT(GIVEN)], FAMILY[i % COUNT(FAMILY)], i, FAMILY[i % COUNT(FAMILY)], GIVEN[i % COUNT(GIVEN)], i, i, i, i, i % 400);
    if (f) fclose(f);
    }
    snprintf(path, sizeof path, "%s/days.ics", letters_at);
    f = fopen(path, "w");
    if (f) fprintf(f, "BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//perf//EN\r\n");
    for (int i = 0; f && i < DAYS; i++) {
        time_t t = time(NULL) / 3600 * 3600 + (i - DAYS / 2) * 7200l;
        struct tm g;
        char at[40], to[40];
        gmtime_r(&t, &g); strftime(at, sizeof at, "%Y%m%dT%H%M%SZ", &g);
        t += 3600;
        gmtime_r(&t, &g); strftime(to, sizeof to, "%Y%m%dT%H%M%SZ", &g);
        fprintf(f, "BEGIN:VEVENT\r\nUID:perf-%d@perf.example\r\nDTSTAMP:20261201T000000Z\r\nDTSTART:%s\r\nDTEND:%s\r\nSUMMARY:Kiln %d\r\nLOCATION:Studio %d\r\n%sEND:VEVENT\r\n", i, at, to, i, i % 9,
                i % 20 ? "" : i % 40 ? "RRULE:FREQ=WEEKLY\r\n" : "RRULE:FREQ=MONTHLY;COUNT=40\r\n");
    }
    if (f) fprintf(f, "END:VCALENDAR\r\n"), fclose(f);
}
__attribute__((constructor(200))) static void letters_write(void) {
    snprintf(letters_at, sizeof letters_at, "/tmp/fosta-speed-XXXXXX");
    if (!mkdtemp(letters_at)) { letters_at[0] = 0; return; }
    if (scene_asked("book") || scene_asked("days")) book_write();
    for (int i = 0; i < COPIES; i++) letter_write("Long", i, LONG), letter_write("Mega", i, MEGA);
}
static int letter_of(const char *title, int n) {
    char path[100], subject[60], err[256] = "";
    snprintf(path, sizeof path, "%s/%s-%d.eml", letters_at, title, n);
    snprintf(subject, sizeof subject, "%s %d", title, n);
    double from = now_s();
    bool ok = mail_import(path, box_role(account_at(0)->id, ROLE_INBOX)->id, err);
    double call = now_s() - from;
    int t = 0;
    for (double end = now_s() + 20; ok && !t && now_s() < end;) { loop_step(.002); t = thread_named(subject); }
    if (!t) printf("the letter '%s' did not come in: %s\n", subject, err);
    else if (!n) printf("  '%s' read from its file in %.0f ms, the call %.1f ms\n", subject, (now_s() - from) * 1e3, call * 1e3);
    settle(.3);
    return t;
}

// ── Deeds ───────────────────────────────────────────────────────
static void do_open(int t) { open_thread(t); }
static void do_close(void) { app.thread = 0; ui_repaint(app.ui); settle(.3); }
static void do_key(int key) { headless_event(app.win, &(Event){.type = EV_KEY, .key = key, .down = true}); }
static void do_text(int c) { char s[2] = {(char)c, 0}; do_key(c == ' ' ? KEY_SPACE : c); headless_event(app.win, &(Event){.type = EV_TEXT, .text = s}); }
static void do_box(int role) { go_box(box_role(account_at(0)->id, (Role)role)->id); }
static void do_cmd(int c) { cmd_run((Cmd)c); }
static int row_nth(int n) { const int *ids; int c = list_ids(&app.query, &ids); return n < c ? ids[n] : 0; }
static void shut(void) { if (app.composers.n) compose_close_all(); settle(.4); }

static void do_theme(int unused UNUSED) { cmd_run(CMD_THEME); }
static void do_size(int percent) { cfg.text_scale = (float)percent / 100; ui_repaint(app.ui); }
static void look_scene(const char *name, int thread) { // with a letter open: colours, and letters larger and smaller again
    if (!thread) return;
    open_thread(thread);
    settle(1.2);
    everything();
    char s[80];
    Got g = {0}, z = {0};
    for (int i = 0; i < 8; i++) timed(&g, do_theme, 0);
    snprintf(s, sizeof s, "light, dark, over %s", name);
    tell(s, &g);
    for (int i = 0; i < 8; i++) timed(&z, do_size, i % 2 ? 100 : 150);
    snprintf(s, sizeof s, "text of 150 %%, 100 %%, over %s", name);
    tell(s, &z);
    do_close();
}
static void open_scene(const char *first_name, const char *again_name) {
    reader();
    int t[12];
    for (int i = 0; i < 12; i++) t[i] = row_thread(row_nth(i));
    for (int k = 0; k < 2; k++) {
        Got g = {0};
        for (int i = 0; i < 12; i++) if (t[i]) { timed(&g, do_open, t[i]); do_close(); }
        tell(k ? again_name : first_name, &g);
    }
}
static void quick_scene(int gap) { // J again and again: is each letter whole in its first frame, or does it come in pieces
    reader();
    do_close();
    quiet();
    app.cursor = 0;
    int late = 0, never = 0, n = 0;
    double worst = 0, sum = 0, slow = 0;
    for (int i = 0; i < 24; i++) {
        int t = row_nth(i) ? row_thread(row_nth(i)) : 0;
        if (!t) break;
        n_fr = 0;
        double from = t0 = now_s(), first = 0, whole = 0;
        filming = getenv("FILM") && gap < 50;
        open_thread(t);
        while (now_s() - from < gap / 1000.0) { double a = now_s(); loop_step(.002); slow = MAX(slow, now_s() - a); }
        if (filming) filming = false, film_write();
        for (int k = 0; k < n_fr; k++) if (fr[k].changed > n_px / 50) { if (!first) first = fr[k].at - from; whole = fr[k].at - from; }
        n++, never += !first, late += whole > first, worst = MAX(worst, whole), sum += first;
    }
    printf("leafing, a letter every %3d ms          %3d  first %.1f ms on average; came in pieces: %d, showed nothing: %d; the last piece after %.1f ms at worst; stuck %.1f ms at worst\n", gap, n, sum / MAX(1, n - never) * 1e3, late, never, worst * 1e3, slow * 1e3);
    fflush(stdout);
    do_close();
}
static int longs[5], megas[5];
static void letters_scene(const char *name, const char *title, int *t) {
    for (int i = 0; i < COPIES; i++) if (!t[i]) t[i] = letter_of(title, i);
    reader();
    Got g = {0};
    watch_s = 3;
    for (int k = 0; k < 2; k++) for (int i = 0; i < 5; i++) if (t[i]) { timed(&g, do_open, t[i]); do_close(); }
    watch_s = .7;
    tell(name, &g);
}
static void focus_reader(void) { send_motion(1100, 500, 0); }
static void jump(float d) { headless_event(app.win, &(Event){.type = EV_SCROLL, .x = 1100, .y = 500, .dy = d, .smooth = true}); }
static void do_jump(int d) { jump((float)d); }

static void scroll_scene(const char *name, int thread, float step, int steps) { // the same way twice: waiting at each step, and at full speed
    if (!thread) return;
    do_close();
    open_thread(thread);
    settle(2.5);
    focus_reader();
    look(720, 120, 1480, 930);
    settle(.5);
    u32 *want = xmalloc((size_t)n_px * (size_t)steps * 4);
    int n = n_px, wrong = 0, worst_run = 0, run = 0, over = 0;
    for (int i = 0; i < steps; i++) { jump(step); settle(.05); memcpy(want + (size_t)i * (size_t)n, old_px, (size_t)n * 4); }
    for (int i = 0; i < steps; i++) { jump(-step); settle(.004); }
    settle(1.5);
    static double cost[2000];
    int nc = 0;
    double due = now_s();
    for (int i = 0; i < steps; i++) {
        jump(step);
        double a = now_s(), s0 = sampling;
        loop_step(0);
        ui_repaint(app.ui);
        frame_draw();
        double c = now_s() - a - (sampling - s0);
        if (nc < COUNT(cost)) cost[nc++] = c;
        over += c > 1.0 / 120;
        bool bad = n_px == n && differing(old_px, want + (size_t)i * (size_t)n, n) > n / 50;
        wrong += bad, run = bad ? run + 1 : 0, worst_run = MAX(worst_run, run);
        due = MAX(due + 1.0 / 120, now_s());
        while (now_s() < due) usleep(200);
    }
    double middle = med(cost, nc);
    printf("%-38s %3d  frame %.1f ms, 99 %% %.1f, worst %.1f, over 8.3 ms: %d; not the final picture: %d, at most %d in a row\n", name, steps, middle, cost[nc * 99 / 100] * 1e3, cost[nc - 1] * 1e3, over, wrong, worst_run);
    fflush(stdout);
    free(want);
    do_close();
}
static bool click_body(void) {
    Rect r;
    if (!ui_access_find(app.ui, "Letter", "text", &r)) { puts("the letter field was not found"); return false; }
    send_motion(r.x + r.w / 2, r.y + 12, 0);
    send_click(BTN_LEFT, 1, 0);
    return true;
}
static void typed(Got *g, const char *text) { // a letter is too small for the grid of `sample`: the first frame after the key
    for (; *text; text++) {
        n_fr = 0;
        double p = now_s(), stuck = 0;
        do_text(*text);
        while (now_s() - p < .15) { double a = now_s(); loop_step(.002); stuck = MAX(stuck, now_s() - a); }
        if (n_fr && g->n < ROUNDS) g->first[g->n] = g->whole[g->n] = fr[0].at - p, g->cost[g->n] = fr[0].cost, g->stuck[g->n++] = stuck;
    }
}
static void typing_scene(void) {
    Draft d = {0};
    Buf b = {0};
    for (int i = 0; i < 300; i++) { buf_str(&b, "<p>"); say(&b, 60); buf_str(&b, "</p>"); }
    d.html = b.p;
    compose_open(&d);
    settle(1.5);
    everything();
    if (click_body()) {
        Got g = {0};
        watch_s = .12;
        static const char text[] = "Dear Nino, the kiln is warm and the letters dry";
        for (int i = 0; i < 40; i++) { n_fr = 0; int was = n_px; double p = now_s(); do_text(text[i]); while (now_s() - p < .1) loop_step(.002);
            if (n_fr && was) { g.first[g.n] = g.whole[g.n] = fr[0].at - p; g.stuck[g.n] = g.cost[g.n] = fr[0].cost; g.n++; } }
        watch_s = .7;
        tell("a key in a letter of 18 000 words", &g);
    }
    shut();
}
static bool want(int argc, char **argv, const char *s) { for (int i = 0; i < argc; i++) if (str_eq(argv[i], s)) return true; return !argc; }
// ── 100,000 letters in one mailbox ──────────────────────────────
static int crowd;
static void crowd_come(int n) {
    static const char *const words[] = {"the", "press", "kiln", "letters", "Tbilisi", "shelf", "winter", "paper", "ink", "morning", "report", "invoice", "meet", "noon", "გამარჯობა", "schedule"};
    const Account *a = account_at(0);
    Mailbox *b = model_box(a->id, "crowd");
    set_str(&b->name, "Everything");
    crowd = b->id;
    model_changed(CH_BOXES);
    i64 now = clock_now();
    for (int i = 0; i < n; i++) {
        char jid[32], thread[32], mail[64];
        snprintf(jid, sizeof jid, "crowd-%d", i);
        snprintf(thread, sizeof thread, "crowdt-%d", i % 4 ? i : i / 8 * 8);
        snprintf(mail, sizeof mail, "p%u@perf.example", rnd(900));
        Email *e = model_email(a->id, jid, thread);
        vec_push(&e->from, ((Addr){.name = xstrdup(words[rnd(COUNT(words))]), .email = xstrdup(mail)}));
        vec_push(&e->to, ((Addr){.name = xstrdup("Me"), .email = xstrdup(a->email)}));
        vec_push(&e->boxes, b->id);
        for (int k = 0; k < 2; k++) {
            Buf t = {0};
            for (int j = 0; j < (k ? 18 : 5); j++) buf_str(&t, words[rnd(COUNT(words))]), buf_ch(&t, ' ');
            char **to = k ? &e->preview : &e->subject;
            set_str(to, NULL);
            *to = t.p;
        }
        e->date = e->sent = now - 60 * (i64)i - rnd(50);
        e->size = 2000 + rnd(60000), e->flags = i % 7 ? F_SEEN : 0;
        model_email_ready(e, false);
    }
    model_changed(CH_EMAILS | CH_BOXES);
}
static void do_crowd(int id) { go_box(id); }
static void do_edge(int d) { list_edge(d); }
static void do_wheel(int d) { headless_event(app.win, &(Event){.type = EV_SCROLL, .x = 420, .y = 500, .dy = (float)d, .smooth = true}); }
static void once(const char *name, void (*fn)(int), int arg, int times, void (*back)(int), int back_arg) { // and what puts it back as it was, unmeasured
    Got g = {0};
    for (int i = 0; i < times; i++) { timed(&g, fn, arg); if (back) back(back_arg), quiet(); }
    tell(name, &g);
}
static void crowd_scene(void) {
    double from = now_s();
    crowd_come(100000);
    printf("100,000 letters came in within %.0f ms\n", (now_s() - from) * 1e3);
    everything();
    do_box(ROLE_INBOX);
    watch_s = 1.5;
    once("100k: their mailbox opened", do_crowd, crowd, 5, do_box, ROLE_INBOX);
    do_crowd(crowd); quiet();
    once("100k: to the end", do_edge, 1, 5, do_edge, -1);
    once("100k: scrolled by 3000 px", do_wheel, 3000, 8, NULL, 0);
    do_edge(-1); quiet();
    once("100k: the next letter", do_cmd, CMD_NEXT, 8, NULL, 0);
    once("100k: archive one", do_cmd, CMD_ARCHIVE, 4, NULL, 0);
    once("100k: undo that", do_cmd, CMD_UNDO, 4, NULL, 0);
    once("100k: star one", do_cmd, CMD_STAR, 4, NULL, 0);
    do_close(); quiet();
    once("100k: select all", do_cmd, CMD_SELECT_ALL, 4, do_key, KEY_ESC);
    watch_s = 3;
    do_cmd(CMD_SELECT_ALL); quiet();
    once("100k: mark all read", do_cmd, CMD_READ, 1, NULL, 0);
    once("100k: undo that", do_cmd, CMD_UNDO, 1, NULL, 0);
    do_cmd(CMD_SELECT_ALL); quiet();
    once("100k: star all", do_cmd, CMD_STAR, 1, NULL, 0);
    once("100k: undo that", do_cmd, CMD_UNDO, 1, NULL, 0);
    do_cmd(CMD_SELECT_ALL); quiet();
    once("100k: archive all", do_cmd, CMD_ARCHIVE, 1, NULL, 0);
    once("100k: undo that", do_cmd, CMD_UNDO, 1, NULL, 0);
    do_cmd(CMD_SELECT_ALL); quiet();
    once("100k: all to the trash", do_cmd, CMD_TRASH, 1, NULL, 0);
    once("100k: undo that", do_cmd, CMD_UNDO, 1, NULL, 0);
    do_cmd(CMD_GO_ALL); quiet();
    once("All mail, 100k: select all", do_cmd, CMD_SELECT_ALL, 3, do_key, KEY_ESC);
    do_cmd(CMD_SELECT_ALL); quiet();
    once("All mail, 100k: all to the trash", do_cmd, CMD_TRASH, 1, NULL, 0);
    once("All mail, 100k: undo that", do_cmd, CMD_UNDO, 1, NULL, 0);
    do_key(KEY_ESC); do_crowd(crowd); quiet();
    Mailbox *b = box_get(crowd); // as if somebody else had shared it: first all may be done, but not in every mailbox; then one may only read
    account_get(b->account)->parent = account_at(1)->id;
    for (int k = 0; k < 2; k++) {
        b->may_seen = b->may_remove = b->may_keywords = !k;
        for (int i = 1; k == 0 && i < m.n_em; i += 2) if (email_live(i) && email_in(m.em[i], crowd)) vec_push(&m.em[i]->boxes, box_role(b->account, ROLE_SENT)->id);
        if (!k) box_role(b->account, ROLE_SENT)->may_seen = box_role(b->account, ROLE_SENT)->may_keywords = false;
        model_changed(CH_EMAILS | CH_BOXES); quiet();
        once(k ? "100k, only to be read: select all" : "100k, half may be changed: select all", do_cmd, CMD_SELECT_ALL, 2, do_key, KEY_ESC);
        do_cmd(CMD_SELECT_ALL); quiet();
        once("  star all", do_cmd, CMD_STAR, 1, NULL, 0);
        do_cmd(CMD_SELECT_ALL); quiet();
        once("  mark all read", do_cmd, CMD_TOGGLE_READ, 1, NULL, 0);
        do_key(KEY_ESC); quiet();
    }
    account_get(b->account)->parent = 0;
    watch_s = 1;
    do_key(KEY_ESC); quiet();
    for (int k = 0; k < 3; k++) {
        Got g = {0};
        search_open(); settle(.5);
        for (const char *p = "kiln winter"; *p; p++) timed(&g, do_text, *p);
        tell("100k: a letter typed in the search", &g);
        once("100k: search left", do_key, KEY_ESC, 1, NULL, 0);
        search_close(); settle(.4);
    }
    do_box(ROLE_INBOX);
}
static void pages_scene(void) {
    everything();
    watch_s = 1;
    once("calendar opened", do_cmd, CMD_GO_CALENDAR, 5, do_cmd, CMD_GO_MAIL);
    once("contacts opened", do_cmd, CMD_GO_CONTACTS, 5, do_cmd, CMD_GO_MAIL);
    once("commands opened (Ctrl+K)", do_cmd, CMD_PALETTE, 5, do_key, KEY_ESC);
    once("settings opened", do_cmd, CMD_SETTINGS, 5, do_key, KEY_ESC);
    open_thread(row_thread(row_nth(1))); quiet();
    once("print window opened", do_cmd, CMD_PRINT, 4, do_key, KEY_ESC);
    once("find in the letter opened", do_cmd, CMD_FIND, 4, do_key, KEY_ESC);
    do_close();
}
static void close_all(int unused UNUSED) { compose_close_all(); }
static void answers_scene(void) { // what one does with a letter of 1 MB, and with a very long answer
    for (int i = 0; i < 3; i++) if (!megas[i]) megas[i] = letter_of("Mega", i);
    if (!megas[0]) return;
    everything();
    watch_s = 5;
    static const struct { int cmd; const char *name; } T[] = {{CMD_REPLY, "1 MB: reply"}, {CMD_FORWARD, "1 MB: forward"}};
    for (int k = 0; k < 2; k++) {
        Got g = {0}, c = {0}, t = {0};
        for (int i = 0; i < 3; i++) {
            open_thread(megas[i]); settle(2);
            timed(&g, do_cmd, T[k].cmd);
            if (click_body()) { settle(.5); typed(&t, "Dear Nino"); }
            settle(1.5);
            timed(&c, close_all, 0);
            shut(); do_close();
        }
        tell(T[k].name, &g);
        tell("  a letter typed in it", &t);
        tell("  closed", &c);
    }
    open_thread(megas[0]); settle(2);
    do_cmd(CMD_FIND); settle(.4);
    Got f = {0};
    watch_s = 1.5;
    for (const char *p = "kiln"; *p; p++) timed(&f, do_text, *p);
    tell("1 MB: a letter typed in find", &f);
    do_key(KEY_ESC); do_close();
    Draft d = {0};
    Buf b = {0};
    for (int i = 0; i < 1500; i++) { buf_str(&b, "<p>"); say(&b, 60); buf_str(&b, "</p>"); }
    d.html = b.p;
    printf("an answer of %zu KB\n", b.n >> 10);
    watch_s = 3;
    compose_open(&d); settle(3);
    if (click_body()) {
        settle(.5);
        Got t = {0}, del = {0}, un = {0}, sh = {0};
        typed(&t, "Dear Nino");
        tell("90,000 words: a letter typed", &t);
        watch_s = 3;
        headless_event(app.win, &(Event){.type = EV_KEY, .key = 'a', .down = true, .mods = MOD_CTRL}); settle(1);
        timed(&del, do_key, KEY_BACKSPACE);
        tell("90,000 words: all deleted", &del);
        n_fr = 0;
        double at = now_s();
        headless_event(app.win, &(Event){.type = EV_KEY, .key = 'z', .down = true, .mods = MOD_CTRL});
        double stuck = 0; while (now_s() - at < 3) { double a = now_s(); loop_step(.002); stuck = MAX(stuck, now_s() - a); }
        un.n = 1, un.first[0] = un.whole[0] = n_fr ? fr[0].at - at : 0, un.stuck[0] = stuck, un.cost[0] = n_fr ? fr[0].cost : 0;
        tell("90,000 words: undo of that", &un);
        settle(2);
        timed(&sh, close_all, 0);
        tell("90,000 words: closed", &sh);
    }
    shut();
}

// ── An address book, a calendar, a conversation and a list of recipients, all of them large ──
static void do_drop(int which) {
    char uri[120];
    snprintf(uri, sizeof uri, "file://%s/%s\r\n", letters_at, which == 2 ? "more.vcf" : which ? "days.ics" : "book.vcf");
    files_dropped(uri, strlen(uri), 0);
}
static void do_typed(int c) { do_text(c); }
static void word_typed(const char *name, const char *word) { Got g = {0}; for (; *word; word++) timed(&g, do_typed, *word); tell(name, &g); }
static void do_ctrl(int key) { headless_event(app.win, &(Event){.type = EV_KEY, .key = key, .down = true, .mods = MOD_CTRL}); }
static int due[] = {1, 0, 1, 1, 0, 1}, due_at; // after each deed: all of them or nobody
static void here_are(int n) { printf("  %d are here\n", n); ended(due_at >= COUNT(due) || n == due[due_at] * people_most(), "as many contacts as there should be"); due_at++; }
static void book_scene(void) {
    everything();
    const int before = contact_count(), n = people_most();
    do_cmd(CMD_GO_CONTACTS); quiet();
    watch_s = 8;
    printf("%d people\n", n);
    once("book: brought in", do_drop, 0, 1, NULL, 0);
    here_are(contact_count() - before);
    watch_s = 1;
    once("book: scrolled", do_wheel, 3000, 8, NULL, 0);
    once("book: opened again", do_cmd, CMD_GO_CONTACTS, 3, do_cmd, CMD_GO_MAIL);
    do_cmd(CMD_GO_CONTACTS); quiet();
    Contact *c = contact_copy(contact_at(contact_count() / 2));
    set_str(&c->notes, "changed");
    double at = now_s();
    contact_save(c);
    printf("  one saved: the call %.1f ms\n", (now_s() - at) * 1e3);
    { Got g = {0}; timed(&g, do_edge, 0); tell("book: and what follows", &g); }
    contact_free(c);
    do_cmd(CMD_UNDO); quiet();
    do_key('/'); settle(.3);
    word_typed("book: a letter typed in its search", "nino 77");
    do_key(KEY_ESC); do_key(KEY_ESC); quiet();
    do_ctrl('a'); quiet();
    { Got g = {0}; timed(&g, do_ctrl, 'a'); tell("book: all chosen", &g); }
    do_key(KEY_ESC); quiet();
    at = now_s(); contacts_twins_open(); printf("  who stands twice: the call %.1f ms\n", (now_s() - at) * 1e3);
    { Got g = {0}; timed(&g, do_edge, 0); tell("book: and what follows", &g); }
    do_key(KEY_ESC); quiet();
    do_cmd(CMD_GO_MAIL); quiet();
    watch_s = 1;
    do_cmd(CMD_COMPOSE); settle(1);
    word_typed("book: a letter typed in To", "nino ber");
    shut();
    search_open(); settle(.5);
    word_typed("book: a letter typed in the search of letters", "from:nin");
    search_close(); settle(.4);
    do_cmd(CMD_PALETTE); settle(.4);
    word_typed("book: a letter typed in the commands", "nino");
    do_key(KEY_ESC); quiet();
    reader();
    open_scene("book: a conversation opened", "book: the same again");
    everything();
    do_cmd(CMD_GO_CONTACTS); quiet();
    watch_s = 8;
    printf("  what Undo would undo: %s\n", act_last() ? act_last() : "nothing");
    once("book: taken back", do_cmd, CMD_UNDO, 1, NULL, 0);
    here_are(contact_count() - before);
    once("book: brought in after that", do_drop, 0, 1, NULL, 0); // and what could be done again is thrown away
    do_cmd(CMD_UNDO); settle(people_most() > 20000 ? 8 : 4); quiet();
    once("book: done again", do_cmd, CMD_REDO, 1, NULL, 0);
    here_are(contact_count() - before);
    once("book: brought in once more", do_drop, 0, 1, NULL, 0);
    here_are(contact_count() - before);
    once("book: with a new number for each", do_drop, 2, 1, NULL, 0);
    printf("  %d are here; what Undo would undo: %s\n", contact_count() - before, act_last() ? act_last() : "nothing");
    once("book: that taken back", do_cmd, CMD_UNDO, 1, NULL, 0);
    once("book: that done again", do_cmd, CMD_REDO, 1, NULL, 0);
    int *ids = xmalloc((size_t)contact_count() * sizeof *ids), k = 0;
    for (int i = 0; i < contact_count(); i++) { const Contact *x = contact_at(i); if (x->emails.n && strstr(x->emails.v[0].value, "@perf.example")) ids[k++] = x->id; }
    at = now_s();
    const double y0 = cycles();
    contacts_delete(ids, k);
    printf("  %d deleted: the call %.1f ms, %.1f at rest\n", k, (now_s() - at) * 1e3, (cycles() - y0) / 4.5);
    free(ids);
    { Got g = {0}; timed(&g, do_edge, 0); tell("book: and what follows", &g); }
    here_are(contact_count() - before);
    once("book: the deletion taken back", do_cmd, CMD_UNDO, 1, NULL, 0);
    here_are(contact_count() - before);
    do_cmd(CMD_GO_MAIL); quiet();
}
static void do_days_out(int calendar) {
    char path[300], err[256] = "";
    snprintf(path, sizeof path, "%s/speed-days.ics", getenv("XDG_CACHE_HOME"));
    if (!cal_export(calendar, path, err)) printf("  not exported: %s\n", err);
}
static void days_scene(void) {
    everything();
    do_cmd(CMD_GO_CALENDAR); quiet();
    watch_s = 15;
    once("days: brought in", do_drop, 1, 1, NULL, 0);
    watch_s = 1.5;
    for (const char *k = "dwm"; *k; k++) {
        char name[60];
        do_text(*k); quiet();
        snprintf(name, sizeof name, "days: the next page, view %c", *k);
        once(name, do_key, KEY_RIGHT, 6, NULL, 0);
        snprintf(name, sizeof name, "days: scrolled, view %c", *k);
        once(name, do_wheel, 300, 6, NULL, 0);
    }
    do_text('a'); quiet();
    once("days: agenda, scrolled", do_wheel, 2000, 6, NULL, 0);
    do_key('/'); settle(.3);
    word_typed("days: a letter typed in its search", "kiln 77");
    do_key(KEY_ESC); do_key(KEY_ESC); quiet();
    Occurrence o[1];
    const i64 now = clock_now();
    if (cal_range(now + 86400 * 3, now + 86400 * 9, o, 1)) {
        once("days: exported", do_days_out, event_get(o[0].event)->calendar, 1, NULL, 0);
        CalEvent *e = event_copy(event_get(o[0].event));
        set_str(&e->title, "Changed");
        double at = now_s();
        event_save(e, 0, 0);
        printf("  one saved: the call %.1f ms\n", (now_s() - at) * 1e3);
        Got g = {0}; timed(&g, do_edge, 0); tell("days: and what follows", &g);
        event_free(e);
        once("days: that taken back", do_cmd, CMD_UNDO, 1, NULL, 0);
    }
    watch_s = 15;
    printf("  what Undo would undo: %s\n", act_last() ? act_last() : "nothing");
    once("days: taken back", do_cmd, CMD_UNDO, 1, NULL, 0);
    if (app.ui) do_key(KEY_ENTER), quiet();
    once("days: done again", do_cmd, CMD_REDO, 1, NULL, 0);
    do_cmd(CMD_GO_MAIL); quiet();
}
static int talk_come(const char *id, int n, int to) { // n letters in one conversation, each to so many people
    const Account *a = account_at(0);
    const i64 now = clock_now();
    int thread = 0;
    for (int i = 0; i < n; i++) {
        char jid[40], mail[64];
        snprintf(jid, sizeof jid, "%s-%d", id, i);
        Email *e = model_email(a->id, jid, id);
        snprintf(mail, sizeof mail, "t%d@perf.example", i % 40);
        vec_push(&e->from, ((Addr){.name = xstrdup(GIVEN[i % COUNT(GIVEN)]), .email = xstrdup(mail)}));
        vec_push(&e->to, ((Addr){.name = xstrdup("Me"), .email = xstrdup(a->email)}));
        for (int k = 0; k < to; k++) { char who[40]; snprintf(who, sizeof who, "%s %s", GIVEN[k % COUNT(GIVEN)], FAMILY[k % COUNT(FAMILY)]); snprintf(mail, sizeof mail, "list%d@perf.example", k); vec_push(&e->to, ((Addr){.name = xstrdup(who), .email = xstrdup(mail)})); }
        vec_push(&e->boxes, box_role(a->id, ROLE_INBOX)->id);
        Buf t = {0}, p = {0};
        for (int k = 0; k < 6; k++) { buf_str(&t, "<p>"); say(&t, 30); buf_str(&t, "</p>"); }
        say(&p, 12);
        set_str(&e->subject, id); set_str(&e->preview, NULL);
        free(e->html);
        e->html = t.p, e->preview = p.p, e->body = BODY_READY;
        e->date = e->sent = now - 60 * (i64)(n - i);
        e->size = 2000, e->flags = i % 7 ? F_SEEN : 0;
        model_email_ready(e, true);
        thread = e->thread;
    }
    model_changed(CH_EMAILS | CH_BOXES | CH_BODY);
    return thread;
}
static void do_wheel_reader(int d) { headless_event(app.win, &(Event){.type = EV_SCROLL, .x = 1100, .y = 500, .dy = (float)d, .smooth = true}); }
static void do_close_now(int unused UNUSED) { app.thread = 0; ui_repaint(app.ui); }
static int pages_said(void) { // on US Letter: negative
    for (int i = 2; i < 3000; i++) for (int us = 0; us < 2; us++) { char said[60]; snprintf(said, sizeof said, us ? "%d pages, US Letter" : "%d pages, A4", i); if (ui_access_find(app.ui, said, NULL, NULL)) return us ? -i : i; }
    return 0;
}
static bool pages_there(void) { // looked at ten times a second, for looking takes time as well
    static double at;
    static bool is;
    if (now_s() - at > .1) is = pages_said() != 0, at = now_s();
    return is;
}
static void talk_scene(void) {
    const int t = talk_come("Talk of 500", 500, 0);
    quiet(); everything();
    watch_s = 3;
    Got g = {0}, c = {0};
    for (int i = 0; i < 4; i++) { timed(&g, do_open, t); timed(&c, do_close_now, 0); }
    tell("talk: opened", &g); tell("talk: closed", &c);
    open_thread(t); quiet();
    focus_reader();
    watch_s = 1;
    if (getenv("SHOT")) { setenv("FILM", getenv("SHOT"), 1); film_keep((Seen *)app.win, t0); film_write(); unsetenv("FILM"); }
    once("talk: scrolled", do_wheel_reader, 600, 12, NULL, 0);
    once("talk: far", do_wheel_reader, 20000, 4, NULL, 0);
    once("talk: letters opened out", do_text, 'n', 6, NULL, 0);
    once("talk: starred", do_cmd, CMD_STAR, 4, NULL, 0);
    once("talk: read, unread", do_cmd, CMD_TOGGLE_READ, 4, NULL, 0);
    { Got r = {0}; for (int i = 0; i < 4; i++) { timed(&r, do_cmd, CMD_REPLY); shut(); } tell("talk: reply", &r); }
    do_cmd(CMD_FIND); settle(.4);
    word_typed("talk: a letter typed in find", "kiln");
    do_key(KEY_ESC); quiet();
    for (int round = 0; round < 2; round++) {
        deed_over = pages_there;
        once("talk: printed, to the last page", do_cmd, CMD_PRINT, 1, NULL, 0);
        deed_over = NULL;
        const int pages = pages_said(); // as many as these letters take, no more and no fewer
        printf("  %d pages\n", pages);
        const bool all = pages == 259; // on A4. Another text, font or paper gives another number: then look at the last page, and write it here
        ended(all, "printing 500 letters");
        do_key(KEY_ESC); quiet();
    }
    watch_s = 1;
    once("talk: archived", do_cmd, CMD_ARCHIVE, 1, NULL, 0);
    once("talk: undo that", do_cmd, CMD_UNDO, 1, NULL, 0);
    do_close(); quiet();
}
static void exported(bool ok, const char *err, void *user) { (void)user; printf("  exported: %s %s\n", ok ? "yes" : "no", err ? err : ""); }
static void do_export(int with) {
    char path[300];
    snprintf(path, sizeof path, "%s/speed-people.vcf", getenv("XDG_CACHE_HOME"));
    if (!contacts_export_then(path, exported, NULL)) puts("  it exports still");
    (void)with;
}
static void photos_scene(void) { // 200 people with a photo of 640 px each
    enum { N = 200, SIDE = 640 };
    everything();
    Ints ids = {0};
    for (int i = 0; i < N; i++) {
        char name[40], mail[60];
        snprintf(name, sizeof name, "Photo %d", i); snprintf(mail, sizeof mail, "photo%d@perf.example", i);
        Contact *c = contact_copy(contact_at(0));
        set_str(&c->name, name);
        if (c->photo) image_free(c->photo);
        Image *im = image_new(SIDE, SIDE);
        c->id = 0, c->is_group = false, c->photo = im, im->opaque = true;
        for (int y = 0; y < SIDE; y++) for (int x = 0; x < SIDE; x++) im->px[y * SIDE + x] = 0xFF000000u | (u32)((x * 7 + i) & 255) << 16 | (u32)((x * y / 97 + i) & 255) << 8 | (rnd(32) + (u32)(y & 127));
        vec_push(&ids, contact_save(c));
        contact_free(c);
    }
    do_cmd(CMD_GO_CONTACTS); quiet();
    watch_s = 12;
    once("photos: exported", do_export, 0, 1, NULL, 0);
    once("photos: exported again", do_export, 0, 1, NULL, 0);
    watch_s = 3;
    contacts_delete(ids.v, ids.n); settle(3); quiet();
    once("photos: the deletion taken back", do_cmd, CMD_UNDO, 1, NULL, 0);
    once("photos: deleted again", do_cmd, CMD_REDO, 1, NULL, 0);
    do_cmd(CMD_UNDO); quiet();
    vec_free(&ids);
}
static void to_scene(void) {
    const int t = talk_come("To 2000 people", 1, 2000);
    quiet(); everything();
    watch_s = 2;
    Got g = {0}, r = {0}, w = {0}, s = {0};
    for (int i = 0; i < 3; i++) { timed(&g, do_open, t); do_close(); }
    tell("2,000: letter opened", &g);
    open_thread(t); quiet();
    for (int i = 0; i < 3; i++) {
        timed(&r, do_cmd, CMD_REPLY_ALL);
        if (click_body()) { settle(.5); typed(&w, "Dear Nino"); }
        settle(1.5);
        Rect at;
        if (!i && ui_access_find(app.ui, "To", NULL, &at)) {
            send_motion(at.x + at.w / 2, at.y + at.h / 2, 0); send_click(BTN_LEFT, 1, 0); quiet();
            word_typed("2,000: a letter typed in To", "nino@");
        }
        shut();
    }
    tell("2,000: reply to all", &r); tell("  a letter typed in it", &w);
    do_close();
    Buf b = {0};
    for (int i = 0; i < 2000; i++) buf_fmt(&b, "%s %s <paste%d@perf.example>, ", GIVEN[i % COUNT(GIVEN)], FAMILY[i % COUNT(FAMILY)], i);
    do_cmd(CMD_COMPOSE); settle(1);
    clip_set(&(ClipItem){"text/plain", b.p, b.n}, 1);
    timed(&s, do_ctrl, 'v');
    tell("2,000: pasted into To", &s);
    buf_free(&b);
    word_typed("  a letter typed behind them", "nino");
    once("  one taken out", do_key, KEY_BACKSPACE, 8, NULL, 0);
    shut();
}
static void texts_scene(void) { // search as one types, with letters of 1 MB among 100,000
    for (int i = 0; i < 5; i++) if (!megas[i]) megas[i] = letter_of("Mega", i);
    for (int i = 0; i < 3 && megas[i]; i++) { open_thread(megas[i]); settle(1.5); } // read, and so indexed once more
    do_close();
    crowd_come(100000);
    everything();
    do_box(ROLE_INBOX); quiet();
    watch_s = .8;
    static const char *const typed_in[] = {"kiln winter", "subject:mega part", "\"winter paper\"", "nowhere to be found"};
    for (int k = 0; k < COUNT(typed_in); k++) {
        char name[80];
        search_open(); settle(.5);
        snprintf(name, sizeof name, "texts: typed: %s", typed_in[k]);
        word_typed(name, typed_in[k]);
        search_close(); settle(.4);
    }
}
static char *scenes[20];
static int n_scenes;

void script_run(const char *path);
void script_run(const char *path) {
    script_name = path;
    char list[200];
    snprintf(list, sizeof list, "%s", getenv("SCENES") ? getenv("SCENES") : "");
    for (char *p = strtok(list, " "); p && n_scenes < COUNT(scenes); p = strtok(NULL, " ")) scenes[n_scenes++] = p;
    cfg.reduce_motion = true;
    cfg.undo_send = 0;
    settle(1.5);
    printf("%-38s %3s  %23s  %23s  %15s  %13s  %13s  %13s  %13s\n%-38s %3s  %7s %7s %7s  %7s %7s %7s  %7s %7s  %6s %6s  %6s %6s  %6s %6s  %6s %6s\n", "ms", "", "first change", "whole", "stuck", "a frame", "its cpu", "Minstr", "rest", "", "n", "median", "best", "worst", "median", "best", "worst",
           "median", "worst", "median", "worst", "median", "worst", "median", "worst", "median", "worst");
#define ON(s) want(n_scenes, scenes, s)
    if (ON("open")) open_scene("a conversation of the demo, first time", "the same again");
    if (ON("quick")) { quick_scene(300); quick_scene(90); quick_scene(33); quick_scene(33); }
    if (ON("boxes")) {
        look(300, 70, 700, 950);
        Got g = {0};
        static const int roles[] = {ROLE_SENT, ROLE_ARCHIVE, ROLE_INBOX, ROLE_TRASH};
        for (int i = 0; i < 16; i++) timed(&g, do_box, roles[i % COUNT(roles)]);
        tell("another mailbox", &g);
        do_box(ROLE_INBOX);
        settle(.3);
    }
    if (ON("search")) {
        look(300, 70, 700, 950);
        Got g = {0};
        for (int k = 0; k < 3; k++) {
            search_open(); settle(.3);
            for (const char *p = "nino"; *p; p++) timed(&g, do_text, *p);
            search_close(); settle(.4);
        }
        tell("a letter typed in the search", &g);
    }
    if (ON("compose")) {
        everything();
        Got g = {0};
        for (int i = 0; i < 10; i++) { timed(&g, do_cmd, CMD_COMPOSE); shut(); }
        tell("new letter", &g);
        open_thread(row_thread(row_nth(0))); settle(1);
        Got r = {0};
        for (int i = 0; i < 10; i++) { timed(&r, do_cmd, CMD_REPLY); shut(); }
        tell("reply to a short letter", &r);
        do_close();
    }
    if (ON("typing")) typing_scene();
    if (ON("pages")) pages_scene();
    if (ON("answers")) answers_scene();
    if (ON("many")) crowd_scene();
    if (ON("book") || (n_scenes && scene_asked("book"))) book_scene();
    if (ON("days")) days_scene();
    if (ON("talk")) talk_scene();
    if (ON("texts")) texts_scene();
    if (ON("list_to")) to_scene();
    if (ON("photos")) photos_scene();
    if (ON("long") || ON("scroll")) letters_scene("a letter of 30 screens", "Long", longs);
    if (ON("mega")) {
        letters_scene("a letter of 1 MB", "Mega", megas);
        Got g = {0}, j = {0};
        watch_s = 4;
        for (int i = 0; i < 5; i++) if (megas[i]) { open_thread(megas[i]); settle(3); everything(); timed(&g, do_cmd, CMD_REPLY); shut(); settle(.5); do_close(); }
        tell("reply to the letter of 1 MB", &g);
        Got f = {0}, w = {0};
        for (int i = 0; i < 5; i++) if (megas[i]) { open_thread(megas[i]); settle(3); everything(); timed(&f, do_cmd, CMD_FORWARD); shut(); settle(.5); do_close(); }
        tell("forward the letter of 1 MB", &f);
        watch_s = 2.5;
        for (int i = 0; i < 5; i++) if (megas[i]) { // the first words, and what is saved a second later
            open_thread(megas[i]); settle(3); do_cmd(CMD_REPLY); settle(3); everything(); timed(&w, do_text, 'x'); shut(); settle(.5); do_close();
        }
        tell("the first letter typed into it, saved", &w);
        watch_s = 1.5;
        if (megas[0]) { open_thread(megas[0]); settle(3); focus_reader(); reader(); for (int i = 0; i < 12; i++) timed(&j, do_jump, i % 2 ? -30000 : 30000 + i * 700); do_close(); }
        tell("30 screens on, in the letter of 1 MB", &j);
        watch_s = .7;
    }
    if (ON("look")) {
        look_scene("a short letter", row_thread(row_nth(2)));
        look_scene("a conversation", row_thread(row_nth(1)));
        look_scene("pictures", row_thread(row_nth(6)));
        if (!longs[0]) longs[0] = letter_of("Long", 0);
        look_scene("30 screens", longs[0]);
        if (!megas[0]) megas[0] = letter_of("Mega", 0);
        look_scene("1 MB", megas[0]);
    }
    if (ON("scroll")) {
        scroll_scene("30 screens, 60 px a step", longs[0], 60, 300);
        scroll_scene("30 screens, 200 px a step", longs[1], 200, 90);
        if (megas[0]) scroll_scene("1 MB, 200 px a step", megas[0], 200, 200);
        scroll_scene("a conversation of the demo", row_thread(row_nth(1)), 20, 60);
    }
    letters_gone();
    if (unended) fflush(stdout), _exit(1);
    app_quit();
}
