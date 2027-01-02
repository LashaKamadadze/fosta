// The script that drives a run without a screen: docs/headless.md.
#include "app/calendar.h"
#include "app/compose.h"
#include "app/reader.h"
#include "app/shell.h"
#include "base/loop.h"
#include "mail/store.h"
#include "ui/ui_impl.h"
#include <unistd.h>
#include <time.h>

static const char *script_name = "";
static int script_line;
_Noreturn static void script_fail(const char *what, const char *arg) {
    fprintf(stderr, "%s:%d: %s%s%s\n", script_name, script_line, what, arg ? ": " : "", arg ? arg : "");
    exit(1);
}
// What a script says is gone (absent) has to have been there at some time, or the line would hold for any word (372). What
// must not come at all is written as never
typedef struct { char name[256], role[32]; int line; bool seen; } Gone;
static Vec(Gone) gone;
static void gone_look(void) {
    for (int i = 0; i < gone.n; i++) {
        Gone *g = &gone.v[i];
        const char *role = g->role[0] ? g->role : NULL;
        Rect r;
        if (!g->seen && app.ui) g->seen = ui_access_find(app.ui, g->name, role, &r);
        Window *w;
        UI *ui;
        for (int k = 0; !g->seen && letter_window(k, &w, &ui); k++) g->seen = ui && ui_access_find(ui, g->name, role, &r);
    }
}
static void gone_note(const char *line, int number) {
    Gone g = {.line = number};
    char one[400];
    snprintf(one, sizeof one, "%.*s", (int)strcspn(line, "\r\n"), line);
    if (str_starts(one, "absent ") && sscanf(one + 7, " \"%255[^\"]\" %31[a-z]", g.name, g.role) > 0) vec_push(&gone, g);
}
static void settle(double seconds) {
    double end = now_s() + seconds;
    do { loop_step(MIN(.004, MAX(0, end - now_s()))); gone_look(); } while (now_s() < end && !app_run.quitting);
}
static int window_n; // 0 the main window, 1 and up a letter in one of its own
static bool input_waits(void) { // none where the window has gone: what was sent may have closed it
    Window *w;
    UI *ui = app.ui;
    return (!window_n || letter_window(window_n - 1, &w, &ui)) && ui && ui->s->q.n;
}
static void taken(double seconds) { // what was sent has had its frame: a busy machine draws later than the next command would come
    settle(seconds);
    for (double end = now_s() + 2; now_s() < end && !app_run.quitting && input_waits();) settle(.004);
}
static int patience(void) { // seconds to wait for what a script expects: more where many programs share the machine
    const char *s = getenv("FOSTA_PATIENCE");
    return s ? CLAMP(atoi(s), 1, 30) : 1;
}
static Window *to_win(void) {
    Window *w = app.win;
    UI *ui;
    if (window_n && !letter_window(window_n - 1, &w, &ui)) script_fail("this window is not open", NULL);
    return w;
}
static UI *to_ui(void) {
    Window *w;
    UI *ui = app.ui;
    if (window_n && !letter_window(window_n - 1, &w, &ui)) script_fail("this window is not open", NULL);
    return ui;
}
static float at_x, at_y;
static void send_motion(float x, float y, int mods) {
    at_x = x, at_y = y;
    headless_event(to_win(), &(Event){.type = EV_MOTION, .x = x, .y = y, .mods = mods});
    taken(.012);
}
static void send_button(int button, bool down, int clicks, int mods) {
    headless_event(to_win(), &(Event){.type = EV_BUTTON, .x = at_x, .y = at_y, .button = button, .down = down, .clicks = clicks, .mods = mods});
    taken(.012);
}
static void send_click(int button, int clicks, int mods) {
    for (int i = 1; i <= clicks; i++) {
        send_button(button, true, i, mods);
        send_button(button, false, i, mods);
    }
}
static int script_mods; // held during the next clicks

// "ctrl+shift+k", "enter", "?"; what the keyboard of a US layout would send
static void send_key_held(const char *combo, int repeats, double gap) {
    static const struct { const char *name; int key; } names[] = {
        {"enter", KEY_ENTER}, {"return", KEY_ENTER}, {"esc", KEY_ESC}, {"escape", KEY_ESC}, {"tab", KEY_TAB}, {"space", KEY_SPACE},
        {"backspace", KEY_BACKSPACE}, {"delete", KEY_DELETE}, {"left", KEY_LEFT}, {"right", KEY_RIGHT}, {"up", KEY_UP}, {"down", KEY_DOWN},
        {"home", KEY_HOME}, {"end", KEY_END}, {"pageup", KEY_PGUP}, {"pgup", KEY_PGUP}, {"pagedown", KEY_PGDN}, {"pgdn", KEY_PGDN},
        {"insert", KEY_INSERT}, {"menu", KEY_MENU}, {"plus", '+'},
    };
    static const char shifted[] = "~!@#$%^&*()_+{}|:\"<>?", base[] = "`1234567890-=[]\\;',./";
    int mods = 0, key = 0;
    const char *p = combo;
    for (;;) {
        if (str_istarts(p, "ctrl+")) mods |= MOD_CTRL, p += 5;
        else if (str_istarts(p, "shift+")) mods |= MOD_SHIFT, p += 6;
        else if (str_istarts(p, "alt+")) mods |= MOD_ALT, p += 4;
        else if (str_istarts(p, "super+")) mods |= MOD_SUPER, p += 6;
        else break;
    }
    for (int i = 0; i < COUNT(names); i++) if (str_ieq(p, names[i].name)) key = names[i].key;
    if ((p[0] == 'f' || p[0] == 'F') && p[1] >= '1' && p[1] <= '9') key = KEY_F1 + atoi(p + 1) - 1;
    char text[8] = "";
    if (!key) {
        const char *q = p;
        u32 cp = utf8_next(&q, p + strlen(p));
        if (!cp || *q) script_fail("unknown key", combo);
        const char *s = cp < 128 ? strchr(shifted, (int)cp) : NULL;
        key = s ? base[s - shifted] : (int)cp_lower(cp);
        if (s || cp_lower(cp) != cp) mods |= MOD_SHIFT;
        else if (mods & MOD_SHIFT && cp >= 'a' && cp <= 'z') cp -= 32;
        text[utf8_put(text, cp)] = 0;
    } else if (key == KEY_SPACE) strcpy(text, " ");
    else if (key == '+') strcpy(text, "+"), key = '=', mods |= MOD_SHIFT;
    headless_event(to_win(), &(Event){.type = EV_KEY, .key = key, .mods = mods, .down = true});
    if (text[0] && !(mods & (MOD_CTRL | MOD_ALT | MOD_SUPER)) && to_win()) headless_event(to_win(), &(Event){.type = EV_TEXT, .text = text, .mods = mods});
    taken(.02);
    for (int i = 0; i < repeats && !app_run.quitting; i++) { // the keyboard goes on while the key is held
        settle(gap);
        headless_event(to_win(), &(Event){.type = EV_KEY, .key = key, .mods = mods, .down = true, .repeat = true});
        if (text[0] && !(mods & (MOD_CTRL | MOD_ALT | MOD_SUPER))) headless_event(to_win(), &(Event){.type = EV_TEXT, .text = text, .mods = mods, .repeat = true});
    }
    taken(.02);
}
static void send_key(const char *combo) { send_key_held(combo, 0, 0); }
static void send_text(const char *s) {
    const char *end = s + strlen(s);
    while (s < end) {
        const char *from = s;
        utf8_next(&s, end);
        char one[8] = "";
        memcpy(one, from, (size_t)MIN(s - from, 7));
        send_key(str_eq(one, " ") ? "space" : str_eq(one, "+") ? "plus" : one);
    }
}

// `"Name"`, `"Name" role`, or `X Y`: a place in the window
static const char *script_place(const char *s, float *x, float *y) {
    while (*s == ' ') s++;
    if (*s == '"') {
        char name[256];
        const char *end = strchr(s + 1, '"');
        if (!end || end - s > 255) script_fail("missing quote", s);
        snprintf(name, sizeof name, "%.*s", (int)(end - s - 1), s + 1);
        char role[32] = "";
        int used = 0;
        sscanf(end + 1, " %31[a-z]%n", role, &used);
        Rect r = {0};
        for (int i = 0; i < 100 * patience(); i++) { // up to a second for it to appear
            if (ui_access_find(to_ui(), name, role[0] ? role : NULL, &r)) {
                *x = r.x + r.w / 2, *y = r.y + r.h / 2;
                return end + 1 + used;
            }
            settle(.01);
        }
        script_fail("nothing with this name is showing", name);
    }
    int used = 0;
    if (sscanf(s, "%f %f%n", x, y, &used) != 2) script_fail("expected X Y or \"a name\"", s);
    return s + used;
}

// "check WHAT VALUE": the state must become this within a second
static const Composer *written(int *n) { // the newest letter on a sheet, and how many: a reply in the field under a letter is none
    const Composer *c = NULL;
    *n = 0;
    for (int i = 0; i < app.composers.n; i++) if (!app.composers.v[i]->under) c = app.composers.v[i], ++*n;
    return c;
}
// "keep", and "check under same": whether the mail itself, what is chosen, what is open and how far and how large it is shown
// are as they were. Whatever a hand does to something that lies over the letters, this stays
static void under_now(char *says, size_t max) {
    u64 mail = 1, chosen = 1;
    int n = 0;
    for (int id = 1, missing = 0; missing < 1000; id++) {
        const Email *e = email_get(id);
        if (!e) { missing++; continue; }
        missing = 0, n++;
        mail = hash_bytes(e->boxes.v, (size_t)e->boxes.n * sizeof *e->boxes.v, mail * 31 + (u64)id * 7 + (u64)e->flags);
    }
    for (int i = 0; i < app.selected.n; i++) chosen = hash_bytes(&app.selected.v[i], sizeof(int), chosen);
    const int zoomed = (int)lroundf(reader_zoom() * 100), at = (int)lroundf(list_place()), read = (int)lroundf(reader_scrolled());
    snprintf(says, max, "mail %08x of %d, zoom %d, list at %d, letter at %d, open %d, cursor %d, chosen %d (%08x), box %d", (u32)mail, n, zoomed, at, read, app.thread, app.cursor, app.selected.n, (u32)chosen, app.query.box);
}
static char under_was[300];
static bool check_now(const char *what, const char *want, char *is, size_t max) {
    is[0] = 0;
    if (str_eq(what, "open")) snprintf(is, max, "%s", app.thread ? "yes" : "no");
    else if (str_eq(what, "cursor")) snprintf(is, max, "%s", app.cursor ? "yes" : "no");
    else if (str_eq(what, "at") || str_eq(what, "letter")) { // the row of the cursor, the open conversation: how the subject begins
        Thread *t = str_eq(what, "letter") && app.thread ? thread_get(app.thread) : NULL;
        Email *e = str_eq(what, "at") ? app.cursor ? row_email(app.cursor) : NULL : t && t->emails.n ? email_get(t->emails.v[0]) : NULL;
        const char *s = e && e->subject ? e->subject : "nothing";
        snprintf(is, max, "%s", str_istarts(s, "re: ") ? s + 4 : s);
        return str_istarts(is, want);
    } else if (str_eq(what, "list")) snprintf(is, max, "%s", list_place() < 1 ? "top" : "scrolled");
    else if (str_eq(what, "windows")) { Window *w; UI *ui; int n = 1; while (letter_window(n - 1, &w, &ui)) n++; snprintf(is, max, "%d", n); }
    else if (str_eq(what, "settings")) snprintf(is, max, "%s", app.settings_open ? "open" : "closed");
    else if (str_eq(what, "palette")) snprintf(is, max, "%s", app.palette_open ? "open" : "closed");
    else if (str_eq(what, "selected")) snprintf(is, max, "%d", app.selected.n);
    else if (str_eq(what, "writing")) { int n; written(&n); snprintf(is, max, "%d", n); }
    else if (str_eq(what, "written")) { // where the newest letter being written stands
        int n;
        const Composer *c = written(&n);
        snprintf(is, max, "%s", !c ? "nowhere" : c->win ? "beside" : "inside");
    } else if (str_eq(what, "answers")) { // whom the newest letter being written goes to: the name begins like this, or the address
        int n;
        const Composer *c = written(&n);
        const Addr *to = c && c->d.to.n ? &c->d.to.v[0] : NULL;
        snprintf(is, max, "%s", !to ? "nobody" : to->name && *to->name ? to->name : to->email ? to->email : "");
        return str_istarts(is, want);
    } else if (str_eq(what, "words")) { // the newest letter being written begins like this, wherever it stands
        int n;
        const Composer *c = written(&n);
        Buf t = {0};
        if (c) editor_text(c->ed, &t);
        snprintf(is, max, "%s", t.n ? t.p : "");
        buf_free(&t);
        return str_starts(is, want);
    } else if (str_eq(what, "view")) snprintf(is, max, "%s", app.view == VIEW_CALENDAR ? "calendar" : app.view == VIEW_CONTACTS ? "contacts" : "mail");
    else if (str_eq(what, "box")) snprintf(is, max, "%s", app.query.label && label_get(app.query.label) ? label_get(app.query.label)->name : box_title(app.query.box));
    else if (str_eq(what, "search")) snprintf(is, max, "%s", app.search);
    else if (str_eq(what, "theme")) snprintf(is, max, "%s", app_dark() ? "dark" : "light");
    else if (str_eq(what, "undo")) { // what undo would take back begins like this
        snprintf(is, max, "%s", act_last() ? act_last() : "nothing");
        return str_istarts(is, want);
    } else if (str_eq(what, "hour")) snprintf(is, max, "%.0f", (double)cal.hour_h); // how tall an hour is in the calendar
    else if (str_eq(what, "under")) {
        under_now(is, max);
        return str_eq(is, under_was);
    } else if (str_eq(what, "zoom")) snprintf(is, max, "%.0f", (double)(preview_zoom() > 0 ? preview_zoom() : reader_zoom()) * 100); // of the open file or else the letters, in per cent
    else if (str_eq(what, "beside")) { // the day beside the mail: shut, over the letter, or how wide it is
        const float w = beside_seen();
        snprintf(is, max, beside_over() ? "over" : w > 0 ? "%.0f" : "shut", (double)w);
    } else script_fail("nothing to check with this name", what);
    return str_eq(is, want);
}
static void script_check(const char *arg) {
    char what[16] = "", is[600];
    int used = 0;
    sscanf(arg, "%15s %n", what, &used);
    if (str_eq(what, "under")) { // what the hand did has to have come to its end: a row flies for a moment before its letter is archived
        for (double end = now_s() + 3; now_s() < end && (list_busy() || to_ui()->s->q.n);) settle(.01);
        settle(.05);
        if (!check_now(what, arg + used, is, sizeof is)) { // once: what has changed does not change back
            char text[1000];
            snprintf(text, sizeof text, "under is \"%s\", not \"%s\"", is, under_was);
            script_fail(text, NULL);
        }
        return;
    }
    for (int i = 0; i < 100 * patience(); i++) {
        if (check_now(what, arg + used, is, sizeof is)) return;
        settle(.01);
    }
    char text[1000];
    snprintf(text, sizeof text, "%s is \"%s\", not \"%s\"", what, is, arg + used);
    script_fail(text, NULL);
}

static bool source_done;
static char stolen[96];
static Vec(struct { float x; float y; Buf uris; const char *mime; }) lands; // the first has the number 1
static void source_write(const void *data, size_t n, const char *err, void *user) {
    if (err || !write_chosen(user, data, n, 0600)) script_fail(err ? err : "could not write", user);
    source_done = true;
}

static void script_command(char *line) {
    char word[16] = "";
    int used = 0;
    sscanf(line, "%15s%n", word, &used);
    char *arg = line + used;
    while (*arg == ' ' || *arg == '\t') arg++;
    float x = 0, y = 0, a = 0, b = 0;
    if (str_eq(word, "wait")) settle(atof(arg) / 1000);
    else if (str_eq(word, "key")) {
        for (char *save, *k = strtok_r(arg, " ", &save); k; k = strtok_r(NULL, " ", &save)) send_key(k);
    } else if (str_eq(word, "held")) { // held KEY TIMES: the repeats of a key that stays down, 40 ms apart
        char combo[32] = "";
        int n = 0;
        if (sscanf(arg, "%31s %d", combo, &n) != 2) script_fail("expected KEY TIMES", arg);
        send_key_held(combo, n, .04);
    } else if (str_eq(word, "window")) window_n = atoi(arg);
    else if (str_eq(word, "lift")) headless_event(to_win(), &(Event){.type = EV_SCROLL, .x = at_x, .y = at_y, .smooth = true, .stop = true}), settle(.02);
    else if (str_eq(word, "type")) send_text(arg);
    else if (str_eq(word, "hold")) {
        script_mods = 0;
        if (strstr(arg, "ctrl")) script_mods |= MOD_CTRL;
        if (strstr(arg, "shift")) script_mods |= MOD_SHIFT;
        if (strstr(arg, "alt")) script_mods |= MOD_ALT;
    } else if (str_eq(word, "click") || str_eq(word, "rclick") || str_eq(word, "dclick") || str_eq(word, "mclick") || str_eq(word, "back")) {
        script_place(arg, &x, &y);
        send_motion(x, y, script_mods);
        send_click(word[0] == 'r' ? BTN_RIGHT : word[0] == 'm' ? BTN_MIDDLE : word[0] == 'b' ? BTN_BACK : BTN_LEFT, word[0] == 'd' ? 2 : 1, script_mods);
    } else if (str_eq(word, "move")) {
        script_place(arg, &x, &y);
        send_motion(x, y, script_mods);
    } else if (str_eq(word, "drag") || str_eq(word, "dragover")) {
        const char *rest = script_place(arg, &x, &y);
        script_place(rest, &a, &b);
        send_motion(x, y, script_mods);
        send_button(BTN_LEFT, true, 1, script_mods);
        for (int i = 1; i <= 10; i++) send_motion(x + (a - x) * i / 10, y + (b - y) * i / 10, script_mods);
        if (word[4] == 0) send_button(BTN_LEFT, false, 1, script_mods);
    } else if (str_eq(word, "release")) // "release unsure": the compositor does not say whether Ctrl was down with it
        headless_event(to_win(), &(Event){.type = EV_BUTTON, .x = at_x, .y = at_y, .button = BTN_LEFT, .clicks = 1, .mods = script_mods, .unsure = str_eq(arg, "unsure")}), taken(.012);
    else if (str_eq(word, "scroll") || str_eq(word, "swipe")) {
        const char *rest = script_place(arg, &x, &y);
        if (sscanf(rest, "%f %f", &a, &b) != 2) script_fail("expected X Y DX DY", arg);
        send_motion(x, y, script_mods);
        bool smooth = word[1] == 'w';
        int steps = smooth ? 12 : 1;
        for (int i = 0; i < steps; i++) {
            headless_event(to_win(), &(Event){.type = EV_SCROLL, .x = x, .y = y, .dx = a / (float)steps, .dy = b / (float)steps, .smooth = smooth, .mods = script_mods});
            settle(.012);
        }
        if (smooth && !strstr(rest, "hold")) headless_event(to_win(), &(Event){.type = EV_SCROLL, .x = x, .y = y, .smooth = true, .stop = true});
        settle(.02);
    } else if (str_eq(word, "finger") || str_eq(word, "pinch") || str_eq(word, "press")) { // on a touch screen, as wl/input.c tells it
        const char *rest = script_place(arg, &x, &y);
        const int n = sscanf(rest, "%f %f", &a, &b);
        if (n != (word[0] == 'f' ? 2 : word[1] == 'i' ? 1 : -1)) script_fail("finger PLACE DX DY, pinch PLACE STEPS or press PLACE", arg);
        at_x = x, at_y = y;
        if (word[1] != 'r') headless_event(to_win(), &(Event){.type = EV_SCROLL, .x = x, .y = y, .smooth = true, .touch = true});
        for (int i = 0; word[0] == 'f' && i < 12; i++) headless_event(to_win(), &(Event){.type = EV_SCROLL, .x = x, .y = y, .dx = a / 12, .dy = b / 12, .smooth = true, .touch = true}), settle(.012);
        if (word[0] == 'f' && strstr(rest, "cancel")) headless_event(to_win(), &(Event){.type = EV_CANCEL, .x = x, .y = y, .touch = true}); // the compositor has taken it, or a second finger came
        else if (word[0] == 'f') headless_event(to_win(), &(Event){.type = EV_SCROLL, .x = x, .y = y, .smooth = true, .stop = true, .touch = true});
        for (int i = 0; word[1] == 'i' && word[0] == 'p' && i < (int)fabsf(a); i++) headless_event(to_win(), &(Event){.type = EV_SCROLL, .x = x, .y = y, .dy = a > 0 ? -35 : 35, .mods = MOD_CTRL, .touch = true}), settle(.012);
        if (word[1] == 'r') { // held, and lifted where it was: the right button
            headless_event(to_win(), &(Event){.type = EV_MOTION, .x = x, .y = y, .touch = true}), taken(.3);
            for (int down = 1; down >= 0; down--) headless_event(to_win(), &(Event){.type = EV_BUTTON, .x = x, .y = y, .button = BTN_RIGHT, .down = down, .clicks = 1, .touch = true}), taken(.012);
            headless_event(to_win(), &(Event){.type = EV_LEAVE, .x = -1e4f, .y = -1e4f, .touch = true});
        }
        taken(.02);
    } else if (str_eq(word, "arrives") || str_eq(word, "fails")) { // the data of what "lands" let go of; arrives 2: of the second. Or it does not come
        const int no = *arg ? atoi(arg) : lands.n;
        if (no < 1 || no > lands.n) script_fail("nothing with this number has landed", arg);
        const typeof(*lands.v) *l = &lands.v[no - 1];
        headless_event(to_win(), word[0] == 'f' ? &(Event){.type = EV_DRAG_LEAVE, .landed = no} : &(Event){.type = EV_DROP, .x = l->x, .y = l->y, .mime = l->mime, .data = l->uris.p, .size = l->uris.n, .landed = no}), settle(.03);
    } else if (str_eq(word, "drop") || str_eq(word, "dropover") || str_eq(word, "lands")) { // a file from another program. lands: it takes its time, see arrives
        const char *path = script_place(arg, &x, &y);
        while (*path == ' ') path++;
        if (word[0] == 'l' && str_starts(path, "text/plain ")) { // words instead of a file
            Buf words = {0};
            buf_str(&words, path + 11);
            vec_push(&lands, ((typeof(*lands.v)){x, y, words, "text/plain"}));
            for (int landed = 0; landed < 3; landed++) headless_event(to_win(), &(Event){.type = EV_DRAG_OVER, .x = x, .y = y, .mimes = (const char *const[]){"text/plain", NULL}, .landed = landed == 2 ? lands.n : 0}), settle(.03);
            return;
        }
        static const char *const mimes[] = {"text/uri-list", NULL};
        Buf uri = {0};
        const char *const between = access(path, F_OK) ? "+" : "\n"; // a file may have a + in its name
        for (char *save, *one = strtok_r(arg + (path - arg), between, &save); one; one = strtok_r(NULL, between, &save)) { // several: PATH + PATH
            while (*one == ' ') one++;
            for (size_t n = strlen(one); n && one[n - 1] == ' ';) one[--n] = 0;
            char *full = realpath(one, NULL);
            if (!full) script_fail("no such file", one);
            buf_fmt(&uri, "file://%s\r\n", full);
            free(full);
        }
        for (int i = 0; i < 3; i++) headless_event(to_win(), &(Event){.type = EV_DRAG_OVER, .x = x, .y = y, .mimes = mimes}), settle(.02);
        if (word[0] == 'l') {
            vec_push(&lands, ((typeof(*lands.v)){x, y, uri, "text/uri-list"}));
            headless_event(to_win(), &(Event){.type = EV_DRAG_OVER, .x = x, .y = y, .mimes = mimes, .landed = lands.n}), settle(.03);
            return;
        }
        if (!word[4]) headless_event(to_win(), &(Event){.type = EV_DROP, .x = x, .y = y, .mime = mimes[0], .data = uri.p, .size = uri.n}), settle(.03);
        buf_free(&uri);
    } else if (str_eq(word, "steal")) { // another program notes what our drag, which is over it, calls itself
        const char *name = headless_offered("application/x-fosta");
        if (!name) script_fail("no letters of ours are on their way", NULL);
        snprintf(stolen, sizeof stolen, "%s", name);
    } else if (str_eq(word, "foist")) { // foist PLACE SUBJECT: and offers the same name with the number of another letter
        const char *subject = script_place(arg, &x, &y);
        while (*subject == ' ') subject++;
        int id = 0;
        for (int i = 1; i < 2000 && !id; i++) if (email_get(i) && email_get(i)->subject && str_istarts(email_get(i)->subject, subject)) id = i;
        if (!id || !*stolen) script_fail("no such letter, or nothing was stolen", subject);
        const char *const mimes[] = {stolen, NULL};
        for (int i = 0; i < 3; i++) headless_event(to_win(), &(Event){.type = EV_DRAG_OVER, .x = x, .y = y, .mimes = mimes}), settle(.02);
        headless_event(to_win(), &(Event){.type = EV_DROP, .x = x, .y = y, .mime = stolen, .data = &id, .size = sizeof id}), settle(.03);
    } else if (str_eq(word, "source")) { // the open letter as it came
        Thread *t = thread_get(app.thread);
        if (!t || !t->emails.n) script_fail("no letter is open", NULL);
        source_done = false;
        mail_source(t->emails.v[t->emails.n - 1], source_write, arg);
        for (int i = 0; i < 500 && !source_done; i++) settle(.01);
        if (!source_done) script_fail("the source did not come", NULL);
    } else if (str_eq(word, "clip")) {
        char mime[64] = "";
        int n = 0;
        Buf data = {0};
        if (sscanf(arg, "%63s %n", mime, &n) != 1 || !read_file(arg + n, &data)) script_fail("expected MIME PATH", arg);
        clip_set(&(ClipItem){mime, data.p, data.n}, 1);
        buf_free(&data);
    } else if (str_eq(word, "size")) {
        int w = 0, h = 0;
        float scale = app_run.scale;
        if (sscanf(arg, "%d %d %f", &w, &h, &scale) < 2 || w < 100 || h < 100 || w > 8192 || h > 8192 || !(scale >= .5f && scale <= 4)) script_fail("expected W H SCALE", arg);
        app_run.scale = scale;
        headless_set_size(app.win, w, h, scale);
        settle(.05);
    } else if (str_eq(word, "shot")) {
        win_redraw(to_win());
        settle(.03);
        if (!headless_shot(to_win(), arg)) script_fail("could not write", arg);
    } else if (str_eq(word, "theme")) {
        app_run.look = str_eq(arg, "light") ? 1 : str_eq(arg, "dark") ? 2 : 3;
        app_theme_apply();
        settle(.02);
    } else if (str_eq(word, "cmd")) {
        Cmd c = cmd_by_slug(arg);
        if (!c) script_fail("no such command", arg);
        cmd_run(c);
        if (app.ui) ui_repaint(app.ui);
        settle(.03);
    } else if (str_eq(word, "expect") || str_eq(word, "absent") || str_eq(word, "never")) {
        char name[256] = "", role[32] = "";
        sscanf(arg, "\"%255[^\"]\" %31[a-z]", name, role);
        if (!name[0]) script_fail("expected \"a name\"", arg);
        Rect r;
        bool want = word[0] == 'e', found = false;
        for (int i = 0; i < 100 * patience(); i++) {
            found = ui_access_find(to_ui(), name, role[0] ? role : NULL, &r);
            if (found == want) break;
            settle(.01);
        }
        if (found != want) script_fail(want ? "not showing" : "still showing", name);
    } else if (str_eq(word, "forget")) { // "forget first" or "forget all": accounts are removed, whatever is open
        do { if (account_count()) account_remove(account_at(0)->id); } while (str_eq(arg, "all") && account_count());
        settle(.1);
    } else if (str_eq(word, "tells")) { // what is said beside a name: the tip, the shortcut, the sentence of a question
        char name[256] = "";
        int at = 0, n = 0;
        sscanf(arg, "\"%255[^\"]\" %n", name, &at);
        if (!name[0] || !at || !arg[at]) script_fail("expected \"a name\" and words", arg);
        const char *seen = "nothing of this name";
        for (int i = 0; i < 100 * patience(); i++, settle(.01)) {
            const AccessNode *v = ui_access_nodes(to_ui(), &n);
            const size_t len = strlen(name);
            for (int k = 0; k < n; k++) {
                if (!v[k].name || strncmp(v[k].name, name, len) || (v[k].name[len] && v[k].name[len] != '\n')) continue; // a tip has its second line in its name
                const char *const all[] = {v[k].name + len, v[k].value, v[k].hint};
                for (int j = 0; j < 3; j++) if (all[j] && *all[j]) { seen = all[j]; if (strstr(seen, arg + at)) return; }
            }
        }
        script_fail("it tells", seen);
    } else if (str_eq(word, "keep")) settle(.3), under_now(under_was, sizeof under_was);
    else if (str_eq(word, "check")) script_check(arg);
    else if (str_eq(word, "saved")) { // only what somebody has put on its way by now: what a timer would bring later is not waited for
        for (int i = 0; i < 100 * patience() && settings_looks(); i++) settle(.01);
        if (settings_looks() || !jmap_late_through()) script_fail("the disk does not take it", NULL);
    } else if (str_eq(word, "print")) {
        int threads = app.selected.n;
        printf("%s thread=%d cursor=%d selected=%d box=%d search=%s view=%d composers=%d last=%s\n", arg, app.thread, app.cursor, threads, app.query.box,
               app.search, app.view, app.composers.n, act_last() ? act_last() : "");
        fflush(stdout);
    } else if (str_eq(word, "cpu")) { // processor time used while nothing happens, in milliseconds
        struct timespec t0, t1;
        clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &t0);
        int frames = app_run.frames;
        double end = now_s() + atof(arg) / 1000;
        while (now_s() < end) loop_step(end - now_s());
        clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &t1);
        printf("cpu %.2f ms in %s ms, %d frames\n", (double)(t1.tv_sec - t0.tv_sec) * 1e3 + (double)(t1.tv_nsec - t0.tv_nsec) / 1e6, arg, app_run.frames - frames);
        fflush(stdout);
    } else if (str_eq(word, "quit")) app_quit();
    else script_fail("unknown command", word);
}
void script_run(const char *path) {
    Buf b = {0};
    if (str_eq(path, "-")) {
        char chunk[4096];
        for (size_t n; (n = fread(chunk, 1, sizeof chunk, stdin)) > 0;) buf_add(&b, chunk, n);
    } else if (!read_file(path, &b)) die("cannot read %s", path);
    script_name = path;
    char *line = b.p, *end = b.p + b.n;
    for (char *l = line; l && l < end; l = memchr(l, '\n', (size_t)(end - l)), l = l ? l + 1 : l) gone_note(l, ++script_line);
    script_line = 0;
    settle(.05);
    while (line && line < end && !app_run.quitting) {
        char *next = memchr(line, '\n', (size_t)(end - line));
        if (next) *next++ = 0;
        script_line++;
        while (*line == ' ' || *line == '\t') line++;
        size_t n = strlen(line);
        while (n && (line[n - 1] == '\r')) line[--n] = 0;
        if (n && line[0] != '#') script_command(line);
        line = next;
    }
    buf_free(&b);
    bool empty = false;
    for (int i = 0; i < gone.n; i++) if (!gone.v[i].seen) {
        fprintf(stderr, "%s:%d: absent, but it was never there: %s. Write never, or a name that shows\n", script_name, gone.v[i].line, gone.v[i].name);
        empty = true;
    }
    if (empty) exit(1);
    if (!app_run.quitting) app_quit();
    if (!app_run.quitting) settle(2); // what was typed last still has its turn; then it asks again by itself
}

