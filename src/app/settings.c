// The settings: one text file that a person can read and edit. Lines we do not
// know, comments and the order of lines are kept. Edits from outside and from
// here are merged key by key.
#include "app/settings.h"
#include "app/app.h"
#include "base/loop.h"
#include <errno.h>
#include <locale.h>
#include <math.h>
#include <poll.h>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

Settings cfg = {
    .theme = 0, .density = 1, .preview_lines = 1, .layout = 0, .text_scale = 1, .reading_font = 0,
    .threads = true, .newest_first = false, .split_inbox = false, .reduce_motion = false, .group_by_date = true, .show_stamps = true,
    .images = 0, .withdrawn = true, .clean_links = true, .receipts = 0, .undo_send = 10, .mark_read = 0, .after_action = 0,
    .notify = true, .notify_shows = 1, .notify_sound = false, .quiet_from = -1, .quiet_to = -1,
    .tray = true, .start_hidden = false, .spell = true, .photo_place = true, .markdown = true, .dark_letters = true, .week_monday = true, .clock24 = true,
    .spell_langs = "en_US", .keys = "default", .swipe_left = CMD_ARCHIVE, .swipe_right = CMD_SNOOZE, .language = "",
    .side_w = 232, .list_w = 384, .lock_on_idle = false, .lock_minutes = 10,
};

// ── What is in the file ─────────────────────────────────────────
typedef struct { const char *word; int value; } Word;
typedef enum { K_BOOL, K_INT, K_FLOAT, K_DOUBLE, K_WORD, K_TEXT, K_CLOCK } Kind;
typedef struct {
    const char *key;
    Kind kind;
    int at, size;
    double lo, hi;
    const Word *words;
    const char *help; // the comment above it in a new file
} Key;

#define WORDS(...) (const Word[]){__VA_ARGS__, {0}}
#define AT(f) (int)offsetof(Settings, f), (int)sizeof(((Settings *)0)->f)
#define BOOL(f, help) {#f, K_BOOL, AT(f), 0, 1, NULL, help}
#define INT(f, lo, hi, help) {#f, K_INT, AT(f), lo, hi, NULL, help}
#define WORD(f, help, ...) {#f, K_WORD, AT(f), 0, 0, WORDS(__VA_ARGS__), help}
#define TEXT(f, help) {#f, K_TEXT, AT(f), 0, 0, NULL, help}
#define SWIPES {"nothing", CMD_NONE}, {"archive", CMD_ARCHIVE}, {"trash", CMD_TRASH}, {"snooze", CMD_SNOOZE}, {"read", CMD_TOGGLE_READ}, \
               {"star", CMD_STAR}, {"move", CMD_MOVE}, {"label", CMD_LABEL}, {"spam", CMD_SPAM}, {"pin", CMD_PIN}, {"mute", CMD_MUTE}

static const Key keys[] = {
    TEXT(language, "Interface language: en, ka, or empty for the system's"),
    WORD(theme, "system, light, dark", {"system", 0}, {"light", 1}, {"dark", 2}),
    WORD(accent, "Accent colour: yellow, prussian, viridian, moss, plum, slate",
         {"yellow", 0}, {"prussian", 1}, {"viridian", 2}, {"moss", 3}, {"plum", 4}, {"slate", 5}),
    WORD(density, "roomy, normal, compact", {"roomy", 0}, {"normal", 1}, {"compact", 2}),
    WORD(layout, "columns, stacked, list", {"columns", 0}, {"stacked", 1}, {"list", 2}),
    INT(preview_lines, 0, 3, "Lines of the letter shown in the list, 0 to 3"),
    {"text_scale", K_FLOAT, AT(text_scale), 0.85, 1.5, NULL, "Text size, 0.85 to 1.5"},
    WORD(reading_font, "sans, serif, mono", {"sans", 0}, {"serif", 1}, {"mono", 2}),
    BOOL(show_stamps, "A stamp beside every sender"),
    BOOL(reduce_motion, "No animations"),
    WORD(clock, "auto, 24, 12: 14:02 or 2:02 PM; auto is what is usual for the language", {"auto", 0}, {"24", 1}, {"12", 2}),
    WORD(week_start, "auto, monday, sunday", {"auto", 0}, {"monday", 1}, {"sunday", 2}),
    INT(side_w, 160, 480, "Width of the sidebar"),
    INT(list_w, 240, 900, "Width of the list of letters"),
    BOOL(threads, "Group letters into conversations"),
    BOOL(newest_first, "Newest letter on top in a conversation"),
    BOOL(split_inbox, "People, notifications and newsletters apart"),
    BOOL(group_by_date, "Headings for today, yesterday and so on"),
    WORD(after_action, "Where to go after archiving or deleting: next, previous, list", {"next", 0}, {"previous", 1}, {"list", 2}),
    INT(mark_read, -1, 60, "Seconds until an open letter counts as read, -1 for by hand"),
    BOOL(dark_letters, "Darken letters in dark mode"),
    WORD(swipe_left, "nothing, archive, trash, snooze, read, star, move, label, spam, pin, mute", SWIPES),
    WORD(swipe_right, "The same words as above", SWIPES),
    {"undo_send", K_DOUBLE, AT(undo_send), 0, 120, NULL, "Seconds in which a sent letter can be taken back"},
    BOOL(spell, "Check spelling"),
    TEXT(spell_langs, "Dictionaries, separated by commas"),
    BOOL(photo_place, "Send photos and videos without their location and camera details"),
    BOOL(markdown, "Turn **bold**, # headings and - lists into formatting as you type"),
    BOOL(notify, "Notifications for new mail"),
    WORD(notify_shows, "What a notification shows: mail (only that there is some), subject (sender and subject), words (the first words of the letter too)",
         {"mail", 0}, {"subject", 1}, {"words", 2}),
    BOOL(notify_sound, "A sound with notifications"),
    {"quiet_from", K_CLOCK, AT(quiet_from), 0, 0, NULL, "Quiet hours, 22:00 to 07:00 for example, or off"},
    {"quiet_to", K_CLOCK, AT(quiet_to), 0, 0, NULL, NULL},
    BOOL(tray, "Icon in the tray; closing the window keeps Fosta running"),
    BOOL(start_hidden, "Start without a window"),
    WORD(images, "Remote pictures in letters: ask, always, never", {"ask", 0}, {"always", 1}, {"never", 2}),
    BOOL(withdrawn, "Load the lists in which issuers say which S/MIME certificates they have withdrawn"),
    BOOL(clean_links, "Remove tracking from links"),
    WORD(receipts, "Read receipts: ask, always, never", {"ask", 0}, {"always", 1}, {"never", 2}),
    BOOL(lock_on_idle, "Ask for the passphrase after a while without use"),
    INT(lock_minutes, 1, 240, "How long that while is, in minutes"),
    TEXT(keys, "Shortcuts: default, gmail, vim"),
    TEXT(translate_cmd, "Commands that read a letter and print the result"),
    TEXT(summarize_cmd, NULL),
};

typedef struct { char *key, *value; } Extra;
static Vec(Extra) extras;     // keys without a field
static Vec(char *) touched;   // extras changed here and not written yet
static Settings saved;        // what the file says, as far as we know
static int timer, watch_fd = -1;
static u64 file_hash;         // of the content last read or written
static bool loaded, was_there;
typedef struct { void (*fn)(void *); void *user; } Listener;
static Vec(Listener) listeners;

static void *field(Settings *s, const Key *k) { return (char *)s + k->at; }
static const Key *key_find(const char *name) {
    for (int i = 0; i < COUNT(keys); i++) if (!strcmp(keys[i].key, name)) return &keys[i];
    return NULL;
}
static bool same(Settings *a, Settings *b, const Key *k) {
    if (k->kind == K_TEXT) return !strcmp(field(a, k), field(b, k));
    return !memcmp(field(a, k), field(b, k), (size_t)k->size);
}
static bool parse_clock(const char *v, int *out) {
    int h, m = 0, used = 0;
    if (str_ieq(v, "off") || !*v) { *out = -1; return true; }
    if (sscanf(v, "%2d:%2d%n", &h, &m, &used) != 2 || v[used] || h < 0 || h > 23 || m < 0 || m > 59) return false;
    *out = h * 60 + m;
    return true;
}
// Leaves the field alone when the value makes no sense
static bool set_value(Settings *s, const Key *k, const char *v) {
    void *f = field(s, k);
    char *end;
    double num;
    switch (k->kind) {
    case K_BOOL: {
        bool yes = str_ieq(v, "yes") || str_ieq(v, "true") || str_ieq(v, "on") || !strcmp(v, "1");
        if (!yes && !str_ieq(v, "no") && !str_ieq(v, "false") && !str_ieq(v, "off") && strcmp(v, "0")) return false;
        *(bool *)f = yes;
        return true;
    }
    case K_INT: case K_FLOAT: case K_DOUBLE:
        num = strtod(v, &end);
        if (end == v || *end || !isfinite(num)) return false;
        num = CLAMP(num, k->lo, k->hi);
        if (k->kind == K_INT) *(int *)f = (int)lround(num);
        else if (k->kind == K_FLOAT) *(float *)f = (float)num;
        else *(double *)f = num;
        return true;
    case K_WORD:
        for (const Word *w = k->words; w->word; w++) if (str_ieq(w->word, v)) { *(int *)f = w->value; return true; }
        return false;
    case K_CLOCK: return parse_clock(v, f);
    case K_TEXT: {
        size_t n = strlen(v);
        if (n >= (size_t)k->size) n = (size_t)utf8_prev(v, k->size);
        memset(f, 0, (size_t)k->size);
        memcpy(f, v, n);
        return true;
    }
    }
    return false;
}
static void put_value(Settings *s, const Key *k, Buf *b) {
    void *f = field(s, k);
    switch (k->kind) {
    case K_BOOL: buf_str(b, *(bool *)f ? "yes" : "no"); break;
    case K_INT: buf_fmt(b, "%d", *(int *)f); break;
    case K_FLOAT: buf_fmt(b, "%g", round((double)*(float *)f * 1000) / 1000); break;
    case K_DOUBLE: buf_fmt(b, "%g", *(double *)f); break;
    case K_CLOCK: if (*(int *)f < 0) buf_str(b, "off"); else buf_fmt(b, "%02d:%02d", *(int *)f / 60, *(int *)f % 60); break;
    case K_TEXT: buf_str(b, f); break;
    case K_WORD: {
        const char *word = k->words[0].word;
        for (const Word *w = k->words; w->word; w++) if (w->value == *(int *)f) word = w->word;
        buf_str(b, word);
    }
    }
}

// ── Reading ─────────────────────────────────────────────────────
static const char *path_file(void) {
    static char p[1100];
    snprintf(p, sizeof p, "%s/settings", dir_config());
    return p;
}
static bool blank(char c) { return c == ' ' || c == '\t' || c == '\r'; }
// "key = value" → its parts in place; false for comments and the rest.
// The value keeps where it began, so that a comment after it survives.
typedef struct { const char *key; int key_n; const char *val; int val_n; } Line;
static bool line_split(const char *s, int n, Line *out) {
    int a = 0, eq;
    while (a < n && blank(s[a])) a++;
    if (a >= n || s[a] == '#') return false;
    for (eq = a; eq < n && s[eq] != '='; eq++) {}
    if (eq >= n) return false;
    int ke = eq, v = eq + 1, ve = n;
    while (ke > a && blank(s[ke - 1])) ke--;
    while (v < n && blank(s[v])) v++;
    while (ve > v && blank(s[ve - 1])) ve--;
    if (ke == a) return false;
    *out = (Line){s + a, ke - a, s + v, ve - v};
    // "yes   # because": only where a value cannot hold a '#' itself
    char name[64];
    if (out->key_n < (int)sizeof name) {
        snprintf(name, sizeof name, "%.*s", out->key_n, out->key);
        const Key *k = key_find(name);
        if (k && k->kind != K_TEXT)
            for (int i = 0; i < out->val_n; i++) if (out->val[i] == '#') {
                while (i > 0 && blank(out->val[i - 1])) i--;
                out->val_n = i;
            }
    }
    return true;
}
static int next_line(const Buf *b, int at) { // the end of the line that starts at `at`
    const char *nl = memchr(b->p + at, '\n', b->n - (size_t)at);
    return nl ? (int)(nl - b->p) : (int)b->n;
}
static Extra *extra_find(const char *key) {
    for (int i = 0; i < extras.n; i++) if (!strcmp(extras.v[i].key, key)) return &extras.v[i];
    return NULL;
}
static bool is_touched(const char *key) {
    for (int i = 0; i < touched.n; i++) if (!strcmp(touched.v[i], key)) return true;
    return false;
}
// Takes over what the file says, except where a change of ours is waiting
static void take(const Buf *b) {
    for (int i = extras.n - 1; i >= 0; i--) if (!is_touched(extras.v[i].key)) {
        free(extras.v[i].key); free(extras.v[i].value);
        vec_del(&extras, i);
    }
    for (int at = 0; at < (int)b->n;) {
        int end = next_line(b, at);
        Line l;
        if (line_split(b->p + at, end - at, &l)) {
            char *key = xstrndup(l.key, (size_t)l.key_n), *val = xstrndup(l.val, (size_t)l.val_n);
            const Key *k = key_find(key);
            if (k) {
                bool mine = !same(&cfg, &saved, k);
                if (!set_value(&saved, k, val)) log_msg("settings: \"%s\" is not a value for %s", val, key);
                else if (!mine) set_value(&cfg, k, val);
            } else if (!is_touched(key)) {
                Extra *e = extra_find(key);
                if (e) { free(e->value); e->value = xstrdup(val); }
                else vec_push(&extras, ((Extra){xstrdup(key), xstrdup(val)}));
            }
            free(key); free(val);
        }
        at = end + 1;
    }
}
// ── What the system suggests ────────────────────────────────────
static const char *locale_env(const char *category) {
    const char *names[] = {"LC_ALL", category, "LANG"};
    for (int i = 0; i < 3; i++) { const char *v = getenv(names[i]); if (v && *v) return v; }
    return "";
}
static bool country_in(const char *locale, const char *list) { // "en_US.UTF-8", " US CA "
    const char *u = strchr(locale, '_');
    if (!u || strlen(u) < 3) return false;
    char c[5] = {' ', u[1], u[2], ' ', 0};
    return strstr(list, c) != NULL;
}
static bool half_days(void) { return country_in(locale_env("LC_TIME"), " US CA AU NZ PH IN PK BD EG SA MY "); }
static bool sundays(void) { return country_in(locale_env("LC_TIME"), " US CA MX JP IL BR IN PH KR TW HK ZA SA CO PE VE "); }
static bool speaks(const char *locale, const char *lang) { // "" and "C" are English
    if (!*locale || !strcmp(locale, "C") || str_starts(locale, "C.") || !strcmp(locale, "POSIX")) locale = "en";
    size_t n = strcspn(lang, "_.@");
    return strcspn(locale, "_.@") == n && !strncmp(locale, lang, n);
}
// Whoever chose a language here that the system does not speak gets its clock and its week too, not those of the
// system's country: nobody in Georgia writes AM. What was set by hand goes before all of it
static void follow(void) {
    bool other = *cfg.language && !speaks(locale_env("LC_MESSAGES"), cfg.language) && !speaks(locale_env("LC_TIME"), cfg.language);
    cfg.clock24 = cfg.clock ? cfg.clock == 1 : other || !half_days();
    cfg.week_monday = cfg.week_start ? cfg.week_start == 1 : other || !sundays();
    lang_is_ka(); // the other threads hear of a new language
}
static void changed(void) { for (int i = 0; i < listeners.n; i++) listeners.v[i].fn(listeners.v[i].user); }
void settings_on_change(void (*fn)(void *), void *user) { vec_push(&listeners, ((Listener){fn, user})); }

void settings_changed(void) { follow(); settings_save(); changed(); }

static void reload(void) {
    Buf b = {0};
    if (late_read(path_file(), &b)) { // as it is to be: an event may still tell of the version before
        u64 h = hash_bytes(b.p, b.n, 7);
        if (h != file_hash) {
            file_hash = h;
            take(&b);
            follow();
            log_msg("settings: read again");
            changed();
        }
    }
    buf_free(&b);
}
static void on_inotify(int fd, int revents, void *user) {
    (void)revents; (void)user;
    _Alignas(struct inotify_event) char ev[4096];
    ssize_t n;
    bool ours = false;
    while ((n = read(fd, ev, sizeof ev)) > 0)
        for (char *p = ev; p < ev + n;) {
            struct inotify_event *e = (void *)p;
            if (e->len && !strcmp(e->name, "settings")) ours = true;
            p += sizeof *e + e->len;
        }
    if (ours) reload();
}

// ── Writing ─────────────────────────────────────────────────────
static void append(Buf *b, const char *help, const char *key, const char *value) {
    if (b->n && b->p[b->n - 1] != '\n') buf_ch(b, '\n');
    if (help) buf_fmt(b, "\n# %s\n", help);
    buf_fmt(b, "%s = %s\n", key, value);
}
// The file as it is now, with our changes put in their places
// What the last writing that has not ended yet brings to the disk. Until it has, a value that is as it was saved before is a change as well: else what is on its way would stay (the location in photos)
static Settings sent;
static bool on_way;
static bool differs(const Key *k) { return !same(&cfg, &saved, k) || (on_way && !same(&cfg, &sent, k)); }
static void merge(const Buf *old, Buf *out) {
    bool fresh = !old->n;
    bool seen[COUNT(keys)] = {0};
    Vec(char *) done = {0};
    if (fresh) buf_str(out, "# Settings of " APP_NAME ". Edit them here or in the window; both notice each other at once.\n");
    for (int at = 0; at < (int)old->n;) {
        int end = next_line(old, at);
        Line l;
        const char *line = old->p + at;
        bool keep = true;
        if (line_split(line, end - at, &l)) {
            char *key = xstrndup(l.key, (size_t)l.key_n);
            const Key *k = key_find(key);
            Buf v = {0};
            bool replace = false;
            if (k) {
                seen[k - keys] = true;
                if ((replace = differs(k))) put_value(&cfg, k, &v);
            } else if (is_touched(key)) {
                Extra *e = extra_find(key);
                if ((replace = e != NULL)) { buf_str(&v, e->value); vec_push(&done, xstrdup(key)); }
                else keep = false;
            }
            if (replace) {
                buf_add(out, line, (size_t)(l.val - line));
                buf_add(out, v.p ? v.p : "", v.n);
                buf_add(out, l.val + l.val_n, (size_t)(old->p + end - (l.val + l.val_n)));
                buf_ch(out, '\n');
                keep = false;
            }
            buf_free(&v);
            free(key);
        }
        if (keep) { buf_add(out, line, (size_t)(end - at)); buf_ch(out, '\n'); }
        at = end + 1;
    }
    for (int i = 0; i < COUNT(keys); i++) if (!seen[i] && (fresh || differs(&keys[i]))) {
        Buf v = {0};
        put_value(&cfg, &keys[i], &v);
        append(out, keys[i].help, keys[i].key, v.p ? v.p : "");
        buf_free(&v);
    }
    bool gap = fresh;
    for (int i = 0; i < extras.n; i++) {
        bool there = !fresh && !is_touched(extras.v[i].key);
        for (int j = 0; j < done.n && !there; j++) there = !strcmp(done.v[j], extras.v[i].key);
        if (there) continue;
        if (gap) buf_ch(out, '\n');
        gap = false;
        append(out, NULL, extras.v[i].key, extras.v[i].value);
    }
    for (int i = 0; i < done.n; i++) free(done.v[i]);
    vec_free(&done);
}
static bool (*on_unsaved)(const char *why), unsaved_said;
void settings_on_unsaved(bool (*fn)(const char *why)) { on_unsaved = fn; }
static void unsaved(const char *path, const char *what, int why, bool tell) { // else the change is gone at the next start, and nobody knows why (647)
    log_msg("settings: cannot %s %s: %s", what, path, strerror(why));
    if (!tell || unsaved_said || !on_unsaved) return;
    char text[600];
    if (why == ENOSPC || why == EDQUOT) snprintf(text, sizeof text, "%s", tr("This could not be saved, so it holds only until Fosta closes. Check that there is room on the disk."));
    else snprintf(text, sizeof text, tr("This could not be saved, so it holds only until Fosta closes. Check the file %.300s"), path);
    unsaved_said = on_unsaved(text);
}
static int flushes, touched_sent; // the last one counts; so many of `touched` are in it
typedef struct { int no, touched; bool mine; Settings is; Buf text; } Flush;
static void flushed(void *user, int why) {
    Flush *f = user;
    if (f->no == flushes) on_way = false;
    if (why) unsaved(path_file(), "write", why, f->mine);
    else if (f->no == flushes) {
        saved = f->is;
        for (int i = 0; i < f->touched; i++) free(touched.v[i]);
        for (int i = f->touched; i < touched.n; i++) touched.v[i - f->touched] = touched.v[i];
        touched.n -= f->touched, touched_sent = 0;
        if (!touched.n) vec_free(&touched);
        take(&f->text); // what others changed meanwhile was kept by the merge: that holds as well
        was_there = true;
    }
    buf_free(&f->text);
    free(f);
}
static bool any_changed(bool *mine) { // false: there is nothing to be written
    *mine = touched.n; // the person has changed something; without that a file with the standard ones is made
    for (int i = 0; i < COUNT(keys) && !*mine; i++) *mine = differs(&keys[i]);
    return *mine || !was_there;
}
static bool all_sent(void) { // what is on its way is all there is: at the end it is not given to the disk a second time, when nobody waits for that any more
    bool all = on_way && touched.n == touched_sent;
    for (int i = 0; i < COUNT(keys) && all; i++) all = same(&cfg, &sent, &keys[i]);
    return all;
}
static int file_read(const char *path, Buf *out) { // 0, or errno: it is there, and cannot be read just now: that is no empty one, over which everything is written as we think it is
    if (late_read(path, out)) return 0;
    const int why = errno;
    return !access(path, F_OK) && why != ENOENT ? why : 0;
}
static void flush_over(Buf *old, int why, bool mine) { // old: the file as it is to be by now
    Buf now = {0};
    if (why) { unsaved(path_file(), "read", why, mine); return; }
    merge(old, &now);
    file_hash = hash_bytes(now.p, now.n, 7);
    Flush *f = xcalloc(1, sizeof *f);
    *f = (Flush){.no = ++flushes, .touched = touched_sent = touched.n, .mine = mine, .is = cfg};
    buf_add(&f->text, now.p, now.n);
    if (!on_way && old->n && old->n == now.n && !memcmp(old->p, now.p, now.n)) flushed(f, 0); // it is there already
    else sent = cfg, on_way = true, file_later(path_file(), now.p, now.n, 0600, flushed, f);
    buf_free(&now);
}
void settings_flush(void) {
    bool mine;
    if (!loaded) return;
    if (timer) loop_cancel(timer);
    timer = 0;
    if (!any_changed(&mine) || all_sent()) return;
    Buf old = {0};
    const int why = file_read(path_file(), &old);
    flush_over(&old, why, mine);
    buf_free(&old);
}
// The same while the program runs: the file is read by a thread, for the folder may be one that does not answer
typedef struct { char *path; Buf old; int why, no; } Look;
static bool looks;
static void look_done(void *user) {
    Look *l = user;
    bool mine;
    looks = false;
    if (l->no != flushes || !str_eq(l->path, path_file())) settings_now(); // it has been written since, or is another one (the demo)
    else if (loaded && any_changed(&mine)) flush_over(&l->old, l->why, mine);
    free(l->path), buf_free(&l->old), free(l);
}
static void *look_run(void *user) {
    Look *l = user;
    l->why = file_read(l->path, &l->old);
    loop_post(look_done, l);
    return NULL;
}
void settings_now(void) {
    bool mine;
    if (!loaded) return;
    if (timer) loop_cancel(timer);
    timer = 0;
    if (looks || !any_changed(&mine)) return; // what has changed meanwhile goes along: it is asked when the file has been read
    Look *l = xcalloc(1, sizeof *l);
    *l = (Look){.path = xstrdup(path_file()), .no = flushes};
    looks = true;
    loop_thread(look_run, l);
}
bool settings_looks(void) { return looks; }
static void on_timer(void *user) { (void)user; timer = 0; settings_now(); }
void settings_save(void) {
    if (!loaded) return;
    if (timer) loop_cancel(timer);
    timer = loop_timer(0.2, on_timer, NULL);
}

const char *setting_get(const char *key) {
    Extra *e = extra_find(key);
    return e ? e->value : NULL;
}
void setting_set(const char *key, const char *value) {
    Extra *e = extra_find(key);
    if (e ? value && !strcmp(e->value, value) : !value) return;
    bool noted = false; // since the last writing: what is on its way says what stood there before
    for (int i = touched_sent; i < touched.n; i++) noted |= !strcmp(touched.v[i], key);
    if (!noted) vec_push(&touched, xstrdup(key));
    if (!value) {
        int i = (int)(e - extras.v);
        free(e->key); free(e->value);
        vec_del(&extras, i);
    } else {
        char *v = xstrdup(value);
        for (char *c = v; *c; c++) if (*c == '\n' || *c == '\r') *c = ' ';
        if (e) { free(e->value); e->value = v; }
        else vec_push(&extras, ((Extra){xstrdup(key), v}));
    }
    settings_save();
}

static void system_defaults(void) {
    const char *l = locale_env("LC_MESSAGES");
    if (str_starts(l, "ka")) snprintf(cfg.spell_langs, sizeof cfg.spell_langs, "ka_GE,en_US");
    else if (strlen(l) >= 5 && l[2] == '_') snprintf(cfg.spell_langs, sizeof cfg.spell_langs, "%.5s", l);
}
// Files from before had yes or no for clock and week, written also where nobody had chosen. What differs from the system was.
// Notifications the same: "yes" was the standard, so only "no" was a choice
static void old_names(void) {
    const char *p = setting_get("notify_preview");
    bool no = p && (str_ieq(p, "no") || str_ieq(p, "off") || str_ieq(p, "false") || str_eq(p, "0"));
    if (no && cfg.notify_shows == 1) cfg.notify_shows = 0;
    setting_set("notify_preview", NULL);
    const char *c = setting_get("clock24"), *w = setting_get("week_monday");
    if (c && !cfg.clock && str_ieq(c, "yes") == half_days()) cfg.clock = str_ieq(c, "yes") ? 1 : 2;
    if (w && !cfg.week_start && str_ieq(w, "yes") == sundays()) cfg.week_start = str_ieq(w, "yes") ? 1 : 2;
    setting_set("clock24", NULL);
    setting_set("week_monday", NULL);
}
static Settings standard; // as above, before anything was read
static void watch_end(void) {
    if (watch_fd < 0) return;
    loop_unwatch(watch_fd);
    close(watch_fd);
    watch_fd = -1;
}
void settings_load(void) {
    if (loaded) { reload(); return; }
    static bool again;
    if (!again) standard = cfg;
    system_defaults();
    saved = cfg;
    Buf b = {0};
    was_there = late_read(path_file(), &b) && b.n;
    file_hash = hash_bytes(b.p ? b.p : "", b.n, 7);
    if (was_there) take(&b);
    buf_free(&b);
    loaded = true;
    old_names();
    follow();
    watch_end();
    watch_fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (watch_fd >= 0) {
        inotify_add_watch(watch_fd, dir_config(), IN_CLOSE_WRITE | IN_MOVED_TO);
        // Where a link points to, so that edits there are seen too
        char *real = realpath(path_file(), NULL), *slash = real ? strrchr(real, '/') : NULL;
        if (slash && strcmp(real, path_file())) { *slash = 0; inotify_add_watch(watch_fd, real, IN_CLOSE_WRITE | IN_MOVED_TO); }
        free(real);
        loop_watch(watch_fd, POLLIN, on_inotify, NULL);
    }
    if (!again) atexit(settings_flush);
    again = true;
}

// ── Senders whose pictures load ─────────────────────────────────
static Vec(char *) allowed;
static bool allowed_read, allowed_due; // due: what is in memory is not in the file
static const char *allowed_path(void) {
    static char p[1100];
    snprintf(p, sizeof p, "%s/allowed-senders", dir_config());
    return p;
}
static int allowed_find(const char *s);
static int allowed_no;
static void allowed_saved(void *user, int why) {
    if ((intptr_t)user != allowed_no) return;
    allowed_due = why;
    if (why) unsaved(allowed_path(), "write", why, true);
}
static void allowed_save(void) {
    if (!allowed_read) { unsaved(allowed_path(), "read", EIO, true); return; } // it is there and could not be read: nobody else has the names in it (646)
    Buf b = {0};
    buf_str(&b, "# Pictures in letters from these senders load without asking\n");
    for (int k = 0; k < allowed.n; k++) buf_fmt(&b, "%s\n", allowed.v[k]);
    file_later(allowed_path(), b.p, b.n, 0600, allowed_saved, (void *)(intptr_t)++allowed_no);
    buf_free(&b);
}
static void allowed_load(void) { // again and again, until it can be read
    if (allowed_read) return;
    Buf b = {0};
    struct stat st;
    if (!late_read(allowed_path(), &b) && !lstat(allowed_path(), &st)) { buf_free(&b); return; }
    allowed_read = true;
    for (int at = 0; at < (int)b.n;) {
        int end = next_line(&b, at), a = at, z = end;
        while (a < z && blank(b.p[a])) a++;
        while (z > a && blank(b.p[z - 1])) z--;
        char *who = xstrndup(b.p + a, (size_t)(z - a));
        if (*who && *who != '#' && allowed_find(who) < 0) vec_push(&allowed, who); else free(who);
        at = end + 1;
    }
    buf_free(&b);
    if (allowed_due) allowed_save(); // chosen meanwhile
}
static int allowed_find(const char *s) {
    for (int i = 0; i < allowed.n; i++) if (str_ieq(allowed.v[i], s)) return i;
    return -1;
}
bool sender_allowed(const char *email) {
    allowed_load();
    if (!email || !*email) return false;
    const char *at = strrchr(email, '@');
    return allowed_find(email) >= 0 || (at && allowed_find(at) >= 0);
}
void sender_allow(const char *email, bool on) {
    allowed_load();
    if (!email || !*email || strpbrk(email, "\n\r")) return;
    int i = allowed_find(email);
    if (on == (i >= 0)) return;
    if (on) vec_push(&allowed, xstrdup(email));
    else { free(allowed.v[i]); vec_del(&allowed, i); }
    allowed_due = true;
    allowed_save();
}
int sender_allowed_count(void) { allowed_load(); return allowed.n; }
const char *sender_allowed_at(int i) { allowed_load(); return i >= 0 && i < allowed.n ? allowed.v[i] : ""; }

// ── May it ring? ────────────────────────────────────────────────
bool quiet_now(void) {
    int a = cfg.quiet_from, b = cfg.quiet_to;
    if (a < 0 || b < 0 || a == b) return false;
    time_t t = time(NULL);
    struct tm tm;
    localtime_r(&t, &tm);
    int m = tm.tm_hour * 60 + tm.tm_min;
    return a < b ? m >= a && m < b : m >= a || m < b; // over midnight
}
// Mailbox numbers change between starts, so a mailbox goes by its server name.
// Weak: small tests do without the mail model
extern __typeof(box_get) box_get __attribute__((weak));
static bool notify_key(int account, int box, char *out, size_t n) {
    if (!box) { snprintf(out, n, "notify.account.%d", account); return true; }
    Mailbox *b = box_get ? box_get(box) : NULL;
    if (box_get && (!b || !b->jid)) return false;
    if (b) snprintf(out, n, "notify.box.%d.%s", account, b->jid);
    else snprintf(out, n, "notify.box.%d.%d", account, box);
    return true;
}
// What others share with us is quiet until asked for
extern __typeof(account_get) account_get __attribute__((weak));
static bool quiet_at_first(int account, int box) {
    Account *a = !box && account_get ? account_get(account) : NULL;
    return a && a->parent;
}
bool notify_silenced(int account, int box) {
    char k[300];
    if (!notify_key(account, box, k, sizeof k)) return false;
    const char *v = setting_get(k);
    return v ? str_eq(v, "no") : quiet_at_first(account, box);
}
void notify_silence(int account, int box, bool on) {
    char k[300];
    if (notify_key(account, box, k, sizeof k)) setting_set(k, on == quiet_at_first(account, box) ? NULL : on ? "no" : "yes");
}
bool notify_wanted(int account, int box) {
    Mailbox *b = box_get ? box_get(box) : NULL;
    if (b && (b->role == ROLE_JUNK || b->role == ROLE_TRASH || b->role == ROLE_SENT || b->role == ROLE_DRAFTS || b->role == ROLE_SCHEDULED)) return false;
    return cfg.notify && !quiet_now() && !notify_silenced(account, 0) && !notify_silenced(account, box);
}
// ── Space on the disk ───────────────────────────────────────────
extern __typeof(mail_cache_limit) mail_cache_limit __attribute__((weak));
int cache_limit_mb(void) {
    const char *v = setting_get("cache_mb");
    int mb = v ? atoi(v) : 0;
    return mb > 0 ? CLAMP(mb, 50, 1000000) : 1000;
}
void cache_limit_apply(void) { if (mail_cache_limit) mail_cache_limit((u64)cache_limit_mb() * 1000000); }
void cache_limit_set(int mb) {
    char v[16];
    snprintf(v, sizeof v, "%d", mb);
    setting_set("cache_mb", v);
    cache_limit_apply();
}
void settings_forget(void) {
    if (timer) loop_cancel(timer);
    timer = 0;
    loaded = false;
}
void settings_anew(void) {
    settings_forget();
    for (int i = 0; i < extras.n; i++) free(extras.v[i].key), free(extras.v[i].value);
    for (int i = 0; i < touched.n; i++) free(touched.v[i]);
    for (int i = 0; i < allowed.n; i++) free(allowed.v[i]);
    vec_free(&extras), vec_free(&touched), vec_free(&allowed);
    touched_sent = 0, flushes++, on_way = false; // what is still on its way says nothing about these any more
    allowed_read = allowed_due = unsaved_said = false;
    cfg = standard;
    settings_load();
    changed();
}
const char *app_version(void) { return APP_VERSION; }
