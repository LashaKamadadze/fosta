// The whole program under a slow-motion camera: time stands still between the
// frames, so that every animation can be looked at picture by picture and a
// script gives the same result on a busy machine. Built and started by film.sh.
//
// Everything of docs/headless.md works, and besides:
//   film PREFIX        from now on every frame is written to PREFIX-<number>-<milliseconds>.png
//   watch              the same report without the pictures; `cut` ends either
//   down PLACE, up     press and let go of the left button
//   glide PLACE MS     the pointer travels there in so much time, 8 ms a step
//   fingers DX DY MS   two fingers on the touchpad, without lifting them; `lift` lifts them
//   repeat KEY N GAP   a key that is held: pressed once, then N repeats, GAP ms apart
//   focusout, focusin  the window loses and gets the keyboard
//   cost               prints the real time of the slowest frame since the last `cost`
//   quiet MS           fails when anything moves on the screen within so long
//   moves MS           fails when nothing does
//   settles MS         fails when it is still moving after so long
// The report: when, how many pixels changed, and in which rectangle.
#define script_run script_run_plain
#include "app/script.c"
#undef script_run
#include "wl/plat.h"
#include <math.h>
#include <unistd.h>

static double ahead;
double __real_now_s(void);
double __wrap_now_s(void);
double __wrap_now_s(void) {
    static double start;
    if (start == 0) start = __real_now_s();
    return start + ahead;
}
void __real_loop_step(double seconds);
void __wrap_loop_step(double seconds);
void __wrap_loop_step(double seconds) {
    double left = seconds;
    do {
        __real_loop_step(0);
        double one = MIN(left, .001);
        if (one <= 0) break;
        ahead += one, left -= one;
        usleep(60); // the other threads live in real time
    } while (left > 1e-9 && !app_run.quitting);
}

typedef struct { Window base; Target *target; u32 *px; int pw, ph; } Seen; // begins like HWindow in wl/headless.c
static struct { bool on; char prefix[200]; double from; int n; u32 *old; int w, h; } film;
static double slowest, frame_from;
static long changed_total; // pixels that changed since it was last set to 0

static void film_frame(Window *w) {
    Seen *s = (Seen *)w;
    if (!s->px) return;
    long n = 0;
    int x0 = s->pw, y0 = s->ph, x1 = 0, y1 = 0;
    if (film.old && film.w == s->pw && film.h == s->ph) {
        for (int y = 0; y < s->ph; y++) for (int x = 0; x < s->pw; x++) {
            if (film.old[y * s->pw + x] == s->px[y * s->pw + x]) continue;
            n++, x0 = MIN(x0, x), x1 = MAX(x1, x + 1), y0 = MIN(y0, y), y1 = MAX(y1, y + 1);
        }
    } else {
        n = (long)s->pw * s->ph, x0 = y0 = 0, x1 = s->pw, y1 = s->ph;
        free(film.old);
        film.old = xmalloc((size_t)n * 4);
        film.w = s->pw, film.h = s->ph;
    }
    memcpy(film.old, s->px, (size_t)s->pw * (size_t)s->ph * 4);
    changed_total += n;
    if (!film.on) return;
    int ms = (int)lround((ahead - film.from) * 1000);
    if (n) printf("%4d ms  %7ld px  %4d %4d  %4dx%-4d\n", ms, n, x0, y0, x1 - x0, y1 - y0);
    else printf("%4d ms  nothing\n", ms);
    if (film.prefix[0]) {
        char path[260];
        snprintf(path, sizeof path, "%s-%03d-%04d.png", film.prefix, film.n, ms);
        if (!headless_shot(w, path)) script_fail("could not write", path);
    }
    film.n++;
}
void __real_ui_begin(UI *ui);
void __wrap_ui_begin(UI *ui);
void __wrap_ui_begin(UI *ui) {
    if (ui == app.ui) frame_from = __real_now_s();
    __real_ui_begin(ui);
}
void __real_win_present(Window *w, DrawList *d);
void __wrap_win_present(Window *w, DrawList *d);
void __wrap_win_present(Window *w, DrawList *d) {
    __real_win_present(w, d);
    if (w != app.win) return;
    slowest = MAX(slowest, __real_now_s() - frame_from);
    film_frame(w);
}

static bool film_command(char *line) {
    char word[16] = "", rest[300] = "";
    if (sscanf(line, "%15s %299[^\n]", word, rest) < 1) return true;
    float x = 0, y = 0, ms = 0;
    if (str_eq(word, "film") || str_eq(word, "watch")) {
        snprintf(film.prefix, sizeof film.prefix, "%s", word[0] == 'f' ? rest : "");
        film.on = true, film.from = ahead, film.n = 0;
    } else if (str_eq(word, "cut")) film.on = false;
    else if (str_eq(word, "down")) {
        script_place(rest, &x, &y);
        send_motion(x, y, script_mods);
        send_button(BTN_LEFT, true, 1, script_mods);
    } else if (str_eq(word, "up")) send_button(BTN_LEFT, false, 1, script_mods);
    else if (str_eq(word, "glide")) {
        ms = (float)atof(script_place(rest, &x, &y));
        float x0 = at_x, y0 = at_y;
        int n = MAX(1, (int)(ms / 8));
        for (int i = 1; i <= n; i++) {
            at_x = x0 + (x - x0) * (float)i / (float)n, at_y = y0 + (y - y0) * (float)i / (float)n;
            headless_event(app.win, &(Event){.type = EV_MOTION, .x = at_x, .y = at_y, .mods = script_mods});
            settle(ms / 1000 / (float)n);
        }
    } else if (str_eq(word, "fingers")) {
        if (sscanf(rest, "%f %f %f", &x, &y, &ms) != 3) script_fail("expected DX DY MS", rest);
        int n = MAX(1, (int)(ms / 8));
        for (int i = 0; i < n; i++) {
            headless_event(app.win, &(Event){.type = EV_SCROLL, .x = at_x, .y = at_y, .dx = x / (float)n, .dy = y / (float)n, .smooth = true, .mods = script_mods});
            settle(ms / 1000 / (float)n);
        }
    } else if (str_eq(word, "lift")) headless_event(app.win, &(Event){.type = EV_SCROLL, .x = at_x, .y = at_y, .smooth = true, .stop = true}), settle(.001);
    else if (str_eq(word, "repeat")) {
        char name[32] = "", text[8] = "";
        int n = 0;
        if (sscanf(rest, "%31s %d %f", name, &n, &ms) != 3) script_fail("expected KEY N GAP", rest);
        send_key(name);
        static const struct { const char *name; int key; } named[] = {{"up", KEY_UP}, {"down", KEY_DOWN}, {"left", KEY_LEFT}, {"right", KEY_RIGHT}, {"delete", KEY_DELETE}, {"backspace", KEY_BACKSPACE}, {"enter", KEY_ENTER}, {"esc", KEY_ESC}, {"space", KEY_SPACE}, {"pagedown", KEY_PGDN}, {"tab", KEY_TAB}};
        int key = name[1] ? 0 : name[0];
        for (int i = 0; i < COUNT(named); i++) if (str_eq(name, named[i].name)) key = named[i].key;
        if (!key) script_fail("cannot repeat this key", name);
        if (!name[1]) text[0] = name[0];
        for (int i = 0; i < n && !app_run.quitting; i++) {
            settle(ms / 1000);
            headless_event(app.win, &(Event){.type = EV_KEY, .key = key, .down = true, .repeat = true});
            if (text[0]) headless_event(app.win, &(Event){.type = EV_TEXT, .text = text, .repeat = true});
        }
        settle(.02);
    } else if (str_eq(word, "focusout")) headless_event(app.win, &(Event){.type = EV_FOCUS}), settle(.02);
    else if (str_eq(word, "focusin")) ui_event(app.ui, &(Event){.type = EV_FOCUS, .focused = true}), settle(.02);
    else if (str_eq(word, "cost")) printf("slowest frame %.1f ms\n", slowest * 1000), slowest = 0;
    else if (str_eq(word, "quiet") || str_eq(word, "moves") || str_eq(word, "settles")) {
        if (word[0] == 's') settle(atof(rest) / 1000);
        changed_total = 0;
        settle(word[0] == 's' ? .3 : atof(rest) / 1000);
        if (word[0] == 'm' ? !changed_total : changed_total > 0) script_fail(word[0] == 'm' ? "nothing moved" : "something is moving", rest);
    } else return false;
    return true;
}

void script_run(const char *path);
void script_run(const char *path) {
    Buf b = {0};
    if (!read_file(path, &b)) die("cannot read %s", path);
    script_name = path;
    setvbuf(stdout, NULL, _IOLBF, 0);
    settle(.05);
    char *line = b.p, *end = b.p + b.n;
    while (line && line < end && !app_run.quitting) {
        char *next = memchr(line, '\n', (size_t)(end - line));
        if (next) *next++ = 0;
        script_line++;
        while (*line == ' ' || *line == '\t') line++;
        if (*line && *line != '#' && !film_command(line)) script_command(line);
        line = next;
    }
    buf_free(&b);
    if (!app_run.quitting) app_quit();
}
