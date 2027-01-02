// What a frame costs: the whole program, headless, with a clock that moves 1/120 s from frame to frame.
//   perf_frames [scene ...]      scenes: list beside letter scroll long compose big pages (default: all of them)
// Built by perf.sh, which leaves src/app/main.c out of the link: this file brings it along.
// For each scene: wall time of a frame (half of them, 99 of 100, the worst), processor time of the interface thread,
// the part that is painting, frames over 8.3 ms, and instructions and cycles of all threads, which hardly depend on what else the machine does.
#define _GNU_SOURCE
#define main fosta_main
#include "app/main.c"
#undef main
#include "mail/model.h"
#include <fcntl.h>
#include <linux/perf_event.h>
#include <math.h>
#include <sys/ioctl.h>
#include <sys/syscall.h>
#include <time.h>

enum { MOST = 4000 };
static const double STEP = 1.0 / 120;
static double ahead, painting;
static int counters[2] = {-1, -1}; // instructions, cycles
static double virtual_now(void) { return now_s() + ahead; }

int __real_dl_render(DrawList *d, Target *t, u32 *px, int w, int h, int stride, IRect *dmg, int max);
int __wrap_dl_render(DrawList *d, Target *t, u32 *px, int w, int h, int stride, IRect *dmg, int max);
int __wrap_dl_render(DrawList *d, Target *t, u32 *px, int w, int h, int stride, IRect *dmg, int max) {
    double t0 = now_s();
    int n = __real_dl_render(d, t, px, w, h, stride, dmg, max);
    painting += now_s() - t0;
    return n;
}
static double thread_time(void) {
    struct timespec t;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t);
    return (double)t.tv_sec + (double)t.tv_nsec * 1e-9;
}
static u64 count(int which) {
    u64 v = 0;
    return counters[which] >= 0 && read(counters[which], &v, sizeof v) == sizeof v ? v : 0;
}
static void counters_open(void) { // before any thread starts, so that all are counted
    static const u64 what[2] = {PERF_COUNT_HW_INSTRUCTIONS, PERF_COUNT_HW_CPU_CYCLES};
    for (int i = 0; i < 2; i++) {
        struct perf_event_attr a = {.type = PERF_TYPE_HARDWARE, .size = sizeof a, .config = what[i], .exclude_kernel = 1, .exclude_hv = 1, .inherit = 1};
        counters[i] = (int)syscall(SYS_perf_event_open, &a, 0, -1, -1, PERF_FLAG_FD_CLOEXEC);
    }
}

// PERF_ONLY="letters:12-13" with perf record --control: profiles these frames of the scene whose name begins so
static bool only_on;
static void control(const char *what) {
    static int out = -2, back = -1;
    if (out == -2) { out = getenv("PERF_CTL") ? open(getenv("PERF_CTL"), O_WRONLY) : -1; back = getenv("PERF_ACK") ? open(getenv("PERF_ACK"), O_RDONLY) : -1; if (getenv("PERF_CTL") && out < 0) { perror(getenv("PERF_CTL")); exit(2); } }
    char ack[16];
    if (out >= 0 && write(out, what, strlen(what)) > 0 && back >= 0 && read(back, ack, sizeof ack) < 0) perror("perf");
}
static void only(const char *name, int frame) {
    const char *want = getenv("PERF_ONLY"), *at = want ? strchr(want, ':') : NULL;
    int a = 0, b = MOST;
    if (!at) return;
    int k = sscanf(at + 1, "%d-%d", &a, &b);
    if (k == 1) b = a;
    bool on = !strncmp(name, want, (size_t)(at - want)) && frame >= a && frame <= b;
    if (on != only_on) control(on ? "enable\n" : "disable\n");
    only_on = on;
}

// ── One scene ───────────────────────────────────────────────────
static struct { const char *name; float wall[MOST], cpu[MOST], work[MOST]; double paint; u64 ins, ins_max, cycles; int n, over; } s;
static void begin(const char *name) { s.n = s.over = 0; s.paint = 0; s.ins = s.ins_max = s.cycles = 0; s.name = name; }
static void one(void) { // whatever happened since the last frame, and the frame itself
    only(s.name, s.n);
    painting = 0;
    u64 i0 = count(0), k0 = count(1);
    double t0 = now_s(), c0 = thread_time();
    int before = app_run.frames;
    loop_step(0);
    if (app_run.frames == before) frame_draw(); // unless the loop just did
    double wall = (now_s() - t0) * 1e3, cpu = (thread_time() - c0) * 1e3;
    u64 ins = count(0) - i0;
    s.cycles += s.n < MOST ? count(1) - k0 : 0;
    ahead += MAX(0, STEP - wall / 1e3);
    if (s.n == MOST) return;
    s.wall[s.n] = (float)wall;
    s.work[s.n] = (float)((double)ins / 1e6);
    s.cpu[s.n++] = (float)cpu;
    s.over += wall > STEP * 1e3;
    s.paint += painting * 1e3;
    s.ins += ins;
    s.ins_max = MAX(s.ins_max, ins);
}
static void frames(int n) { while (n--) one(); }
static int up(const void *a, const void *b) { return *(const float *)a < *(const float *)b ? -1 : *(const float *)a > *(const float *)b; }
static void end(void) {
    only("", 0);
    int n = s.n, worst = 0;
    if (!n) return;
    for (int i = 0; i < n; i++) if (s.cpu[i] > s.cpu[worst]) worst = i;
    qsort(s.wall, (size_t)n, sizeof *s.wall, up);
    float cw = s.cpu[worst];
    qsort(s.cpu, (size_t)n, sizeof *s.cpu, up);
    printf("%-34s %5d %7.2f %7.2f %7.2f %7.2f %7.2f %7.2f %5d %8.2f %8.2f %8.2f\n", s.name, n, (double)s.wall[n / 2], (double)s.wall[n * 99 / 100], (double)s.wall[n - 1],
           (double)s.cpu[n / 2], (double)cw, s.paint / n, s.over, (double)s.ins / n / 1e6, (double)s.cycles / n / 1e6, (double)s.ins_max / 1e6);
    for (int k = 0; getenv("PERF_WHICH") && k < MIN(n, 8); k++) { // the frames with the most work
        int i = 0;
        for (int j = 1; j < n; j++) if (s.work[j] > s.work[i]) i = j;
        printf("%s%d: %.0f%s", k ? ", " : "    frame ", i, (double)s.work[i], k == MIN(n, 8) - 1 ? " Minstr\n" : "");
        s.work[i] = 0;
    }
    fflush(stdout);
}
static void rest(double seconds) { // lets timers and workers finish, unmeasured
    double t = now_s() + seconds;
    while (now_s() < t) { loop_step(.005); frame_draw(); }
}
static void wheel(float x, float y, float d, bool stop) { headless_event(app.win, &(Event){.type = EV_SCROLL, .x = x, .y = y, .dy = d, .smooth = true, .stop = stop}); }
static void scroll(float x, float y, int n, float speed) { // two fingers, slowly and then fast, and then they let go
    headless_event(app.win, &(Event){.type = EV_MOTION, .x = x, .y = y});
    one();
    for (int i = 0; i < n; i++) { wheel(x, y, speed * (.3f + .7f * (float)i / (float)n), false); one(); }
    wheel(x, y, 0, true);
    frames(90);
}

// ── Mail to measure with ────────────────────────────────────────
static const char *const words[] = {"the", "press", "kiln", "letters", "in", "Tbilisi", "and", "a", "shelf", "for", "winter", "paper", "ink", "with", "every", "morning",
                                    "report", "you", "asked", "about", "before", "Friday", "invoice", "we", "could", "meet", "at", "noon", "გამარჯობა", "schedule"};
static u32 seed = 7;
static u32 rnd(u32 n) { seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5; return seed % n; }
static void say(Buf *b, int n) { while (n--) { if (b->n) buf_ch(b, ' '); buf_str(b, words[rnd(COUNT(words))]); } }
static char *said(int n) { Buf b = {0}; say(&b, n); return b.p; }

static bool failed; // a scene that could not be made is no scene that was fast
static void unlinked(void *path) { unlink(path); }
static int long_letter(void) { // a newsletter of about thirty screens: tables, pictures, lists, quotes
    char path[60];
    Buf b = {0};
    buf_str(&b, "From: Long Letters <long@perf.example>\r\nTo: me@perf.example\r\nSubject: A long letter\r\nMessage-ID: <long@perf.example>\r\n"
                "Date: Thu, 24 Dec 2026 01:00:00 +0000\r\nMIME-Version: 1.0\r\nContent-Type: text/html; charset=utf-8\r\nContent-Transfer-Encoding: 8bit\r\n\r\n"
                "<html><head><style>.card{border:1px solid #ccc;border-radius:8px;padding:12px;margin:12px 0}td{padding:6px;border-bottom:1px solid #ddd}"
                "h2{color:#1C5C9E}.big{font-size:18px;line-height:1.5}</style></head><body>");
    for (int i = 0; i < 60; i++) {
        buf_fmt(&b, "<div class=card><h2>Part %d: ", i + 1);
        say(&b, 5);
        buf_str(&b, "</h2>\r\n<p class=big>");
        for (int k = 0; k < 12; k++) { say(&b, 9); buf_str(&b, k % 3 ? " <b>" : " <a href='https://perf.example/x'>"); say(&b, 2); buf_str(&b, k % 3 ? "</b>.\r\n" : "</a>,\r\n"); }
        buf_str(&b, "</p><table width=100%>");
        for (int k = 0; k < 5; k++) { buf_str(&b, "<tr><td>"); say(&b, 3); buf_str(&b, "</td><td>"); say(&b, 7); buf_fmt(&b, "</td><td align=right>%u.%02u</td></tr>\r\n", rnd(900), rnd(100)); }
        buf_str(&b, "</table><ul>");
        for (int k = 0; k < 4; k++) { buf_str(&b, "<li>"); say(&b, 14); buf_str(&b, "</li>\r\n"); }
        buf_str(&b, "</ul></div>");
    }
    buf_str(&b, "</body></html>");
    snprintf(path, sizeof path, "/tmp/fosta-perf-%d.eml", (int)getpid());
    bool ok = write_chosen(path, b.p, b.n, 0600); // the program itself writes in its own folders alone (sys/self.c)
    char err[256] = "";
    Mailbox *in = box_role(account_at(0)->id, ROLE_INBOX);
    ok = ok && mail_import(path, in->id, err);
    run_outside(unlinked, path);
    buf_free(&b);
    if (!ok) { printf("the long letter could not be imported: %s\n", err); return 0; }
    rest(.3);
    for (int i = m.n_em - 1; i > 0; i--) if (email_live(i) && str_eq(m.em[i]->subject, "A long letter")) return m.em[i]->thread;
    return 0;
}
static void many(int n) { // n letters more in a mailbox of their own
    Account *a = account_at(0);
    Mailbox *b = model_box(a->id, "perf-big");
    set_str(&b->name, "Everything");
    model_changed(CH_BOXES);
    i64 now = clock_now();
    for (int i = 0; i < n; i++) {
        char jid[32], thread[32], who[64], mail[64];
        snprintf(jid, sizeof jid, "perf-%d", i);
        snprintf(thread, sizeof thread, "perft-%d", i % 4 ? i : i / 8 * 8);
        Email *e = model_email(a->id, jid, thread);
        snprintf(who, sizeof who, "%s %s", words[rnd(COUNT(words))], words[rnd(COUNT(words))]);
        snprintf(mail, sizeof mail, "p%u@perf.example", rnd(900));
        vec_push(&e->from, ((Addr){.name = xstrdup(who), .email = xstrdup(mail)}));
        vec_push(&e->to, ((Addr){.name = xstrdup("Me"), .email = xstrdup(a->email)}));
        vec_push(&e->boxes, b->id);
        set_str(&e->subject, NULL);
        set_str(&e->preview, NULL);
        e->subject = said(5);
        e->preview = said(18);
        e->date = e->sent = now - 60 * (i64)i - rnd(50);
        e->size = 2000 + rnd(60000);
        e->flags = i % 7 ? F_SEEN : 0;
        model_email_ready(e, false);
    }
    model_changed(CH_EMAILS | CH_BOXES);
}
static long private_kb(void) { // what only we have: without files, and without the window's buffer
    FILE *f = fopen("/proc/self/smaps_rollup", "r");
    char line[200];
    long kb = 0, v;
    while (f && fgets(line, sizeof line, f)) if (sscanf(line, "Private_Dirty: %ld", &v) == 1) kb = v;
    if (f) fclose(f);
    return kb - 4l * (long)((float)app_run.w * app_run.scale) * (long)((float)app_run.h * app_run.scale) / 1024;
}

// ── Scenes ──────────────────────────────────────────────────────
static float list_x = 420, read_x = 1100;
static int row_nth(int n) {
    const int *ids;
    int c = list_ids(&app.query, &ids);
    return n < c ? ids[n] : 0;
}
static void close_letter(void) { app.thread = 0; rest(.4); }

static void scene_list(void) {
    begin("list, scrolled by touchpad");
    scroll(list_x, 500, 300, 24);
    end();
    begin("list, back up");
    scroll(list_x, 500, 300, -24);
    end();
    begin("pointer over the list");
    for (int i = 0; i < 240; i++) { headless_event(app.win, &(Event){.type = EV_MOTION, .x = list_x, .y = 100 + (float)(i * 3)}); one(); }
    end();
}
static void scene_beside(void) { // the same with the calendar beside the mail: compare with "list" and "letter"
    cmd_run(CMD_BESIDE);
    rest(.5);
    begin("list, a calendar beside it");
    scroll(list_x, 500, 300, 24);
    scroll(list_x, 500, 300, -24);
    end();
    begin("pointer over that list");
    for (int i = 0; i < 240; i++) { headless_event(app.win, &(Event){.type = EV_MOTION, .x = list_x, .y = 100 + (float)(i * 3)}); one(); }
    end();
    begin("letters opened beside it");
    for (int i = 0; i < 10; i++) open_thread(row_thread(row_nth(i))), frames(60);
    end();
    close_letter();
    begin("the calendar shut and opened");
    for (int i = 0; i < 6; i++) cmd_run(CMD_BESIDE), frames(40);
    end();
    cmd_run(CMD_BESIDE);
    rest(.4);
}
static void scene_letter(void) {
    begin("letters opened, with postmark");
    for (int i = 0; i < 10; i++) {
        open_thread(row_thread(row_nth(i)));
        frames(120);
        loop_step(.36); // marked as read by a timer, on the real clock
        frames(80);
    }
    end();
    close_letter();
}
static void scene_scroll(void) {
    open_thread(row_thread(row_nth(1)));
    rest(1);
    begin("conversation of 6, scrolled");
    scroll(read_x, 500, 300, 30);
    scroll(read_x, 500, 200, -30);
    end();
    close_letter();
}
static void scene_long(void) {
    int t = long_letter();
    if (!t) { failed = true; printf("FAILED: the two scenes with the long letter were not made\n"); return; }
    begin("long letter opened");
    open_thread(t);
    frames(150);
    end();
    rest(1);
    begin("long letter, scrolled");
    scroll(read_x, 500, 600, 60);
    scroll(read_x, 500, 300, -60);
    end();
    close_letter();
}
static void type_in(int n) {
    static const char text[] = "Dear Nino, the kiln is warm and the first letters are drying on the shelf. ";
    for (int i = 0; i < n; i++) {
        char c[2] = {text[i % (int)(sizeof text - 1)], 0};
        headless_event(app.win, &(Event){.type = EV_KEY, .key = c[0] == ' ' ? KEY_SPACE : (int)cp_lower((u32)c[0]), .down = true, .mods = c[0] == 'D' || c[0] == 'N' ? MOD_SHIFT : 0});
        headless_event(app.win, &(Event){.type = EV_TEXT, .text = c});
        one();
        one();
    }
}
static void to_body(void) { // a click on the first line of the letter
    Rect r;
    if (!ui_access_find(app.ui, "Letter", "text", &r)) { puts("the letter field was not found"); return; }
    Event e = {.type = EV_MOTION, .x = r.x + r.w / 2, .y = r.y + 12};
    headless_event(app.win, &e); one();
    e.type = EV_BUTTON, e.button = BTN_LEFT, e.clicks = 1;
    e.down = true; headless_event(app.win, &e); one();
    e.down = false; headless_event(app.win, &e); one();
}
static void scene_compose(void) {
    begin("composer opened");
    Draft d = {0};
    d.html = xstrdup("<p>Hello</p>");
    compose_open(&d);
    frames(90);
    end();
    rest(.3);
    to_body();
    begin("composer, typing");
    type_in(200);
    end();
    if (app.composers.n) { compose_close_all(); rest(.5); }
    d = (Draft){0};
    Buf b = {0};
    for (int i = 0; i < 300; i++) { buf_str(&b, "<p>"); Buf q = {0}; say(&q, 60); buf_add(&b, q.p, q.n); buf_free(&q); buf_str(&b, "</p>"); }
    d.html = b.p;
    compose_open(&d);
    rest(.6);
    to_body();
    begin("composer, typing, 18 000 words");
    type_in(100);
    end();
    if (app.composers.n) { compose_close_all(); rest(.5); }
}
static void scene_big(void) {
    long before = private_kb();
    double t = now_s();
    many(100000);
    rest(.5);
    printf("    100 000 letters came in within %.0f ms; %ld KB more\n", (now_s() - t - .5) * 1e3, private_kb() - before);
    Mailbox *b = box_get(model_box_id(account_at(0)->id, "perf-big"));
    begin("their mailbox opened");
    go_box(b->id);
    frames(30);
    end();
    begin("100 000 in the list, scrolled");
    scroll(list_x, 500, 500, 90);
    end();
    begin("from one end to the other");
    for (int i = 0; i < 200; i++) { list_edge(i & 1 ? 1 : -1); one(); }
    end();
    begin("letters archived, one after another");
    list_edge(-1);
    one();
    for (int i = 0; i < 20; i++) { cmd_run_on(CMD_ARCHIVE, row_nth(3)); frames(12); }
    end();
    begin("searched while typing");
    search_open();
    frames(20);
    for (const char *p = "kiln winter report"; *p; p++) {
        char c[2] = {*p, 0};
        headless_event(app.win, &(Event){.type = EV_KEY, .key = *p, .down = true});
        headless_event(app.win, &(Event){.type = EV_TEXT, .text = c});
        frames(10);
    }
    end();
    search_close();
    rest(.5);
}
static void scene_pages(void) {
    begin("calendar opened, three views");
    cmd_run(CMD_GO_CALENDAR);
    frames(60);
    for (const char *k = "dwm"; *k; k++) { headless_event(app.win, &(Event){.type = EV_KEY, .key = *k, .down = true}); frames(40); }
    end();
    begin("contacts opened, scrolled");
    cmd_run(CMD_GO_CONTACTS);
    frames(60);
    scroll(list_x, 500, 100, 20);
    end();
    cmd_run(CMD_GO_MAIL);
    begin("settings opened");
    cmd_run(CMD_SETTINGS);
    frames(60);
    end();
    app.settings_open = false;
    rest(.3);
}

static const struct { const char *name; void (*run)(void); } scenes[] = {
    {"list", scene_list}, {"beside", scene_beside}, {"letter", scene_letter}, {"scroll", scene_scroll}, {"long", scene_long}, {"compose", scene_compose}, {"pages", scene_pages}, {"big", scene_big}};
static char **chosen;
static void drive(void *user) {
    (void)user;
    static bool ran;
    if (ran || !app_run.frames) return;
    ran = true;
    ui_clock = virtual_now;
    rest(1);
    printf("private memory with the mailbox on screen: %.1f MB, without the window's buffer\n", (double)private_kb() / 1024);
    printf("%-34s %5s %7s %7s %7s %7s %7s %7s %5s %8s %8s %8s\n%-34s %5s %7s %7s %7s %7s %7s %7s %5s %8s %8s %8s\n", "", "", "ms", "ms", "ms", "ms cpu", "ms cpu", "ms", "over", "Minstr", "Mcycles", "Minstr",
           "scene", "n", "median", "99 %", "worst", "median", "worst", "paint", "8.3", "mean", "mean", "worst");
    for (int i = 0; i < COUNT(scenes); i++) {
        bool want = !*chosen;
        for (char **c = chosen; *c; c++) want |= str_eq(*c, scenes[i].name);
        if (want) scenes[i].run();
    }
    printf("private memory at the end: %.1f MB\n", (double)private_kb() / 1024);
    app_quit();
}
int main(int argc, char **argv) {
    (void)argc;
    chosen = argv + 1;
    counters_open();
    control(""); // opened now: later the program may write in its own folders alone
    static char script[] = "/tmp/fosta-perf-XXXXXX";
    int fd = mkstemp(script);
    if (fd < 0 || write(fd, "wait 100000\n", 12) != 12) return 1;
    close(fd);
    loop_init();
    loop_before_sleep(drive, NULL);
    char *args[] = {"fosta", "--demo", "--size", "1536x960", "--scale", "2", "--headless", script, NULL};
    int r = fosta_main(COUNT(args) - 1, args);
    run_outside(unlinked, script);
    return failed ? 1 : r;
}
