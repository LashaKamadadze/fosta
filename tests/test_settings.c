// uses: base/base.c base/loop.c app/settings.c app/tr.c app/tr_ka.c
// The settings file: round trips, edits from outside, merging, odd values.
#include "app/app.h"
#include "steady.h"
#include <assert.h>
#include <pthread.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static char path[1200];
static char *text(void) {
    Buf b = {0};
    read_file(path, &b);
    return b.p ? b.p : xstrdup("");
}
static bool has(const char *s) { char *t = text(); bool r = strstr(t, s) != NULL; free(t); return r; }
static void put(const char *s) { assert(write_file(path, s, strlen(s), 0600)); }
static void run(double s) { live(s); }
static int changes;
static void on_change(void *u) { (void)u; changes++; }

static void *ask_ka(void *out) { *(int *)out = lang_is_ka(); return NULL; }
static bool elsewhere(void) { // the language, asked on another thread
    int v = -1;
    pthread_t t;
    assert(!pthread_create(&t, NULL, ask_ka, &v) && !pthread_join(t, NULL));
    return v;
}
static void speak(const char *lang) { snprintf(cfg.language, sizeof cfg.language, "%s", lang); settings_changed(); }

int main(void) {
    char dir[] = "/tmp/fosta-set-XXXXXX";
    assert(mkdtemp(dir));
    setenv("XDG_CONFIG_HOME", dir, 1);
    setenv("LC_ALL", "en_US.UTF-8", 1);
    snprintf(path, sizeof path, "%s/fosta", dir);
    mkdir(path, 0700);
    snprintf(path, sizeof path, "%s/fosta/settings", dir);
    loop_init();
    put("# my own words\n"
        "theme=dark   # I like it\n"
        "future_thing = kept as it is\n"
        "\n"
        "  text_scale   =   1.25\n"
        "density = enormous\n"
        "clock24 = no\n"
        "notify_preview = no\n"
        "week_monday = yes\n"
        "preview_lines = 99\n"
        "quiet_from = 22:30\n"
        "quiet_to = 7:05\n"
        "swipe_left = star\n"
        "translate_cmd = trans -b # :en\n"
        "just some words");
    settings_on_change(on_change, NULL);
    settings_load();
    assert(cfg.theme == 2 && cfg.text_scale == 1.25f);
    assert(cfg.density == 1);           // nonsense: the default stays
    assert(cfg.preview_lines == 3);     // clamped
    assert(cfg.quiet_from == 22 * 60 + 30 && cfg.quiet_to == 7 * 60 + 5);
    assert(cfg.swipe_left == CMD_STAR && !strcmp(cfg.translate_cmd, "trans -b # :en"));
    // From before: "no" is what en_US has anyway, "yes" somebody chose. Both names are gone from the file afterwards
    assert(!cfg.clock24 && !cfg.clock && cfg.week_monday && cfg.week_start == 1);
    assert(!strcmp(setting_get("future_thing"), "kept as it is"));

    // Saved later, in place, with everything else as it was
    cfg.theme = 1;
    cfg.undo_send = 20;
    setting_set("key.archive", "ctrl+e");
    assert(has("theme=dark"));
    settings_save();
    run(0.6);
    assert(has("# my own words\ntheme=light   # I like it\nfuture_thing = kept as it is\n\n  text_scale   =   1.25\n"));
    assert(has("undo_send = 20\n") && has("key.archive = ctrl+e\n") && has("just some words\n") && has("density = enormous\n"));
    assert(!has("start_hidden")); // untouched defaults are not added
    assert(cfg.notify_shows == 0 && has("notify_shows = mail\n") && !has("notify_preview")); // who had switched it off keeps it so
    assert(!has("clock24") && !has("week_monday") && has("week_start = monday\n") && !has("clock ="));
    assert(!changes);

    // Clock and week go with a language that the system does not speak, unless they were chosen
    cfg.week_start = 0;
    speak("ka");
    assert(cfg.clock24 && cfg.week_monday && lang_is_ka() && elsewhere());
    speak("en");
    assert(!cfg.clock24 && !cfg.week_monday && !elsewhere());
    speak("ka");
    cfg.clock = 2, cfg.week_start = 2;
    settings_changed();
    assert(!cfg.clock24 && !cfg.week_monday);
    cfg.clock = cfg.week_start = 0;
    speak("");
    assert(!cfg.clock24 && !cfg.week_monday && !lang_is_ka());
    setenv("LC_ALL", "", 1);
    setenv("LC_MESSAGES", "ka_GE.UTF-8", 1);
    setenv("LC_TIME", "en_US.UTF-8", 1);
    settings_changed();
    assert(!cfg.clock24); // the times of the system, set apart there on purpose
    speak("en");
    assert(!cfg.clock24);
    setenv("LC_TIME", "ka_GE.UTF-8", 1);
    settings_changed();
    assert(cfg.clock24 && cfg.week_monday);
    unsetenv("LC_MESSAGES"); unsetenv("LC_TIME");
    setenv("LC_ALL", "en_US.UTF-8", 1);
    speak("");
    settings_flush();
    changes = 0;

    // Edited outside, while a change here waits: both survive
    char *t = text();
    Buf b = {0};
    char *at = strstr(t, "preview_lines = 99");
    buf_add(&b, t, (size_t)(at - t));
    buf_str(&b, "preview_lines = 0\nnotify = no\nkey.trash = x");
    buf_str(&b, at + strlen("preview_lines = 99"));
    cfg.density = 2;
    settings_save();
    put(b.p);
    run(0.8);
    assert(changes >= 1 && cfg.preview_lines == 0 && !cfg.notify && cfg.density == 2);
    assert(!strcmp(setting_get("key.trash"), "x") && !strcmp(setting_get("key.archive"), "ctrl+e"));
    assert(has("density = compact") && has("preview_lines = 0") && has("notify = no"));
    free(t);
    buf_free(&b);
    int before = changes;
    setting_set("key.trash", NULL);
    setting_set("key.archive", "e\nevil = 1");
    settings_flush();
    run(0.2);
    assert(!setting_get("key.trash") && !has("key.trash") && has("key.archive = e evil = 1\n"));
    assert(changes == before); // our own writing is no news

    // A link stays a link
    char real[1300];
    snprintf(real, sizeof real, "%s/dotfile", dir);
    assert(!rename(path, real) && !symlink(real, path));
    cfg.markdown = false;
    settings_flush();
    struct stat st;
    assert(!lstat(path, &st) && S_ISLNK(st.st_mode) && has("markdown = no"));

    // Text is cut at a whole character
    for (int i = 0; i < 40; i++) memcpy(cfg.spell_langs + i * 3, "ა", 4);
    cfg.keys[0] = 0;
    settings_flush();
    assert(has("keys = \n"));

    // Quiet hours, over midnight too
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    int m = tm.tm_hour * 60 + tm.tm_min;
    cfg.notify = true;
    cfg.quiet_from = cfg.quiet_to = -1;
    assert(!quiet_now() && notify_wanted(1, 2));
    cfg.quiet_from = (m + 1435) % 1440; cfg.quiet_to = (m + 5) % 1440;
    assert(quiet_now() && !notify_wanted(1, 2));
    cfg.quiet_from = (m + 5) % 1440; cfg.quiet_to = (m + 1435) % 1440;
    assert(!quiet_now());
    notify_silence(1, 2, true);
    assert(!notify_wanted(1, 2) && notify_wanted(1, 3));

    assert(!sender_allowed("ana@example.org"));
    sender_allow("Ana@example.org", true);
    sender_allow("@news.example", true);
    assert(sender_allowed("ana@example.org") && sender_allowed("x@news.example") && !sender_allowed("x@example.org") && sender_allowed_count() == 2);
    sender_allow("ana@example.org", false);
    assert(!sender_allowed("ana@example.org") && sender_allowed_count() == 1);

    char cmd[1300];
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", dir);
    settings_flush();
    return system(cmd);
}
