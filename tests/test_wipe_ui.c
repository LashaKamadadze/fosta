// uses: app/[a-k]*.c app/list.c app/[n-o]*.c app/palette.c app/prefs.c app/prefs_[aklrs]*.c app/preview.c app/print.c app/r*.c app/search.c app/settings.c app/s[hi]*.c app/[t-z]*.c base/*.c crypto/*.c draw/*.c font/*.c html/*.c mail/*.c net/*.c pim/*.c sys/*.c ui/*.c wl/*.c
// The passwords and passphrases that somebody types into the windows: while the buffer behind a field grows, when some of it is taken back and
// when the page is left, nothing of them stays in it or in memory that was given back (776)
#include "crypto/crypto.h"
#include "crypto/left.h"
#define forget lock_forget
#include "../src/app/lock.c"
#undef forget
#define text(b) pgp_text(b)
#include "../src/app/prefs_pgp.c"
#undef text
#include "../src/app/prefs_privacy.c"
#define text(b) setup_text(b)
#define start setup_start
#include "../src/app/setup.c"
#undef text
#undef start
#include "ui/ui_impl.h"
#include "wl/plat.h"
#include <fcntl.h>

static char pass[300];
static Buf *into;
static void (*leaves)(void);
static void typed(void) { // as ui_field does it: after every key all of it anew
    const size_t n = strlen(pass);
    buf_free(into); // left_case comes twice: it has to grow each time
    for (size_t k = 1; k <= n; k++) into->n = 0, buf_add(into, pass, k);
    into->n = 0, buf_add(into, "abc", 3); // taken back but for three letters: the room behind them still has the rest
    leaves();
}
static void lock_left(void) { lock_try(); lock_forget(lk.next); lk.next = NULL; } // it opens, or not: either way the field is empty
static void setup_left(void) { set(&su.secret, NULL); }

// ── The field itself: it has an editor with paragraphs, undo and lines (780) ──
static Window *win;
static UI *ui;
static Buf typed_in = {.secret = true};
static bool there;     // the page with the field is open
static double fake = 100;
static char half[60];  // what an input method has put together and then took back
static u32 wide[COUNT(pass)];
static double test_clock(void) { return fake; }
static void show(void) {
    fake += .05;
    ui_begin(ui);
    if (there) ui_field(ui, ID("secret"), rect(20, 20, 300, 32), &typed_in, (FieldOpt){.password = true, .placeholder = "Password"});
    ui_end(ui);
    win_present(win, ui->d);
    text_gc();
}
static void on_event(Window *w, const Event *e, void *user) { (void)w, (void)user; if (e->type == EV_FRAME) show(); else ui_event(ui, e); }
static void frame(Event e) { headless_event(win, &e); do show(); while (ui->s->q.n); }
static void press_key(int k, int mods) { frame((Event){.type = EV_KEY, .key = k, .mods = mods, .down = true}); frame((Event){.type = EV_KEY, .key = k, .mods = mods}); }
static void click_eye(const char *name) {
    Rect r = {0};
    if (!ui_access_find(ui, name, "button", &r)) die("no eye: %s", name);
    const float x = r.x + r.w / 2, y = r.y + r.h / 2;
    frame((Event){.type = EV_MOTION, .x = x, .y = y});
    for (int down = 1; down >= 0; down--) frame((Event){.type = EV_BUTTON, .x = x, .y = y, .button = BTN_LEFT, .down = down, .clicks = 1});
}
static bool eye, wiped; // it is looked at meanwhile; the page empties the buffer before it goes
static void field_used(void) {
    there = true;
    show();
    ui_focus(ui, ID("secret"));
    show();
    for (int i = 0; pass[i]; i++) {
        if (eye && (i == 100 || i == 200)) click_eye(i == 100 ? "Show password" : "Hide password"), ui_focus(ui, ID("secret")), press_key(KEY_END, 0);
        frame((Event){.type = EV_TEXT, .text = (char[]){pass[i], 0}});
    }
    if (typed_in.n != strlen(pass) || memcmp(typed_in.p, pass, typed_in.n)) { size_t k = 0; while (k < typed_in.n && typed_in.p[k] == pass[k]) k++; die("not what was typed: %zu of %zu, other from %zu on", typed_in.n, strlen(pass), k); }
    frame((Event){.type = EV_PREEDIT, .text = half, .cursor = 5});
    frame((Event){.type = EV_PREEDIT, .text = ""});
    for (int i = 0; i < 5; i++) press_key(KEY_BACKSPACE, 0);
    for (int i = 0; i < 3; i++) press_key('z', MOD_CTRL);
    press_key('a', MOD_CTRL);
    if (eye) click_eye("Show password"); // and the page is left like this
    if (wiped) pref_wipe(&typed_in), show();
    there = false;
    show();
    buf_free(&typed_in);
}
static int anywhere(void) { // in what the program may write to
    static u8 copy[(1 << 16) + 8]; // read through the kernel: other threads give memory back meanwhile
    static struct { size_t a, b; } part[4000];
    char line[600];
    const struct { const void *p; size_t n; } ours[] = {{left_table, sizeof left_table}, {pass, sizeof pass}, {half, sizeof half}, {wide, sizeof wide}, {copy, sizeof copy}};
    int found = 0, n = 0;
#ifdef __SANITIZE_ADDRESS__ // most of what it may write to is the sanitizer's own, and without end
    return 0;
#endif
    FILE *f = fopen("/proc/self/maps", "re");
    while (f && n < COUNT(part) && fgets(line, sizeof line, f)) {
        char how[8];
        if (sscanf(line, "%zx-%zx %7s", &part[n].a, &part[n].b, how) == 3 && how[1] == 'w' && !strstr(line, "/dev/") && !strstr(line, "[v")) n++;
    }
    if (f) fclose(f);
    const int mem = open("/proc/self/mem", O_RDONLY | O_CLOEXEC);
    if (mem < 0 || n < 5) die("cannot look at our own memory");
    for (int i = 0; i < n; i++) for (size_t at = part[i].a; at < part[i].b; at += 1 << 16) {
        const ssize_t got = pread(mem, copy, MIN(sizeof copy, part[i].b - at), (off_t)at);
        for (ssize_t k = 0; k + 8 <= got && k < 1 << 16; k++) {
            const int h = left_find(copy + k);
            bool own = false;
            for (int o = 0; o < COUNT(ours) && h >= 0; o++) own |= at + (size_t)k + 8 > (size_t)ours[o].p && at + (size_t)k < (size_t)ours[o].p + ours[o].n;
            if (h < 0 || own) continue;
            if (found++ < 4) printf("  at %zx, %zx into its part: %s%s + %d\n", at + (size_t)k, at + (size_t)k - part[i].a, left_table[h].how, left_names[left_table[h].name], left_table[h].at);
            k += 7;
        }
    }
    close(mem);
    return found;
}
static int field_cases(void) {
    int stays = 0;
    loop_init();
    if (!plat_init(true)) die("no window");
    font_init();
    ui_clock = test_clock;
    win = win_open("test", 640, 480, 100, 100, on_event, NULL);
    ui = ui_new(win);
    snprintf(half, sizeof half, "%s", "Half-A-Word-That-Was-Never-Meant-7531");
    for (int i = 0; pass[i]; i++) wide[i] = (u8)pass[i];
    left_secret("in the works", half, strlen(half));
    left_secret("characters", wide, strlen(pass) * 4);
    static const char *const WHAT[] = {"the field", "the field, emptied by its page", "the field, looked at", "the field, looked at and emptied"};
    for (int i = 0; i < 4; i++) {
        eye = i & 2, wiped = i & 1;
        left_case(WHAT[i], field_used, NULL);
        const int n = anywhere();
        if (n) stays++, printf("%s: %d pieces are still in memory\n", WHAT[i], n);
    }
    ui_free(ui);
    win_close(win);
    return stays;
}
int main(void) {
    char dir[] = "/tmp/fosta-wipe-XXXXXX", cmd[100];
    if (!mkdtemp(dir)) return 1;
    const char *vars[] = {"HOME", "XDG_DATA_HOME", "XDG_CONFIG_HOME", "XDG_CACHE_HOME", "XDG_STATE_HOME", "XDG_RUNTIME_DIR"};
    for (int i = 0; i < COUNT(vars); i++) setenv(vars[i], dir, 1);
    for (int i = 0; i < 299; i++) pass[i] = "abcdefghijklmnopqrstuvwxyzABCDEF0123456789"[(i * i + i / 7) % 42];
    left_secret("passphrase", pass, 299);
    lk.busy = true; // the one before is still being checked, so no thread begins here
    const struct { const char *what; Buf *b; void (*leaves)(void); } T[] = {
        {"lock", &lk.pass, lock_left}, {"new passphrase of the lock", &pr.pass, privacy_leave}, {"the same again", &pr.again, privacy_leave}, {"the old one", &pr.old, privacy_leave},
        {"passphrase of a key", &pg.pass, pgp_leave}, {"that again", &pg.again, pgp_leave}, {"its old one", &pg.old, pgp_leave},
        {"file with a key", &pg.p12, pgp_leave}, {"passphrase of the file", &pg.p12_pass, pgp_leave}, {"password of the account", &su.secret, setup_left}};
    int stays = 0;
    for (int i = 0; i < COUNT(T); i++) {
        into = T[i].b, leaves = T[i].leaves;
        left_case(T[i].what, typed, NULL);
        for (size_t at = 0; into->p && at + 8 <= into->cap; at++) if (left_find((u8 *)into->p + at) >= 0) { stays++; printf("%s: stays in its buffer, %zu of %zu\n", T[i].what, at, into->cap); break; }
        if (into->n) stays++, printf("%s: is not empty\n", T[i].what);
        buf_free(into);
    }
    stays += field_cases();
    left_forget();
    snprintf(cmd, sizeof cmd, "rm -rf %s", dir);
    if (system(cmd)) puts("could not clean up");
    printf("%d buffers and 4 times a field, %d leave something, %d keep something\n", COUNT(T), left_bad, stays);
    return left_bad || stays;
}
