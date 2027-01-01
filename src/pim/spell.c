// Spelling with the dictionaries that are installed for hunspell, and a list of
// the user's own words. Checking may happen on any thread while another loads.
#include "pim/spell_int.h"
#include "base/loop.h"
#include <dirent.h>
#include <pthread.h>
#include <sys/stat.h>
#include <unistd.h>

enum { MAX_LOADED = 8 };
typedef struct { Speller *s[MAX_LOADED]; int n; u32 scripts; } Loaded;
static Loaded loaded;
static char *loaded_as;                 // the languages that were asked for
static pthread_rwlock_t lock = PTHREAD_RWLOCK_INITIALIZER;
static pthread_mutex_t loading = PTHREAD_MUTEX_INITIALIZER;

// ── Where dictionaries are ──────────────────────────────────────
typedef void (*DirFn)(const char *dir, void *user);
static void each_part(const char *list, const char *below, DirFn fn, void *user) { // a:b:c
    for (const char *p = list; p && *p;) {
        size_t n = strcspn(p, ":");
        char dir[1024];
        if (n && n < 900) { snprintf(dir, sizeof dir, "%.*s%s", (int)n, p, below); fn(dir, user); }
        p += n + (p[n] == ':');
    }
}
static void each_dir(DirFn fn, void *user) {
    char dir[1024];
    const char *home = getenv("HOME"), *data = getenv("XDG_DATA_HOME");
    each_part(getenv("DICPATH"), "", fn, user);
    if (data && *data == '/') { snprintf(dir, sizeof dir, "%.900s/hunspell", data); fn(dir, user); }
    else if (home) { snprintf(dir, sizeof dir, "%.900s/.local/share/hunspell", home); fn(dir, user); }
    const char *dirs = getenv("XDG_DATA_DIRS");
    each_part(dirs && *dirs ? dirs : "/usr/local/share:/usr/share", "/hunspell", fn, user);
    each_part(dirs && *dirs ? dirs : "/usr/local/share:/usr/share", "/myspell/dicts", fn, user);
    if (home) { snprintf(dir, sizeof dir, "%.900s/.nix-profile/share/hunspell", home); fn(dir, user); }
    fn("/run/current-system/sw/share/hunspell", user);
    DIR *d = opendir("/etc/profiles/per-user");
    for (struct dirent *e; d && (e = readdir(d));) {
        if (*e->d_name == '.') continue;
        snprintf(dir, sizeof dir, "/etc/profiles/per-user/%s/share/hunspell", e->d_name);
        fn(dir, user);
    }
    if (d) closedir(d);
    static const char *const more[] = {"/usr/share/hunspell", "/usr/share/myspell", "/usr/share/myspell/dicts", "/usr/local/share/hunspell", "/usr/lib/libreoffice/share/extensions"};
    for (int i = 0; i < COUNT(more); i++) fn(more[i], user);
}
typedef struct { char (*out)[16]; int n, max; } Names;
static void list_dir(const char *dir, void *user) {
    Names *names = user;
    DIR *d = opendir(dir);
    for (struct dirent *e; d && (e = readdir(d));) {
        size_t n = strlen(e->d_name);
        char path[2048];
        if (n < 6 || n - 4 > 15 || !str_ends(e->d_name, ".aff") || names->n >= names->max || str_starts(e->d_name, "hyph")) continue;
        snprintf(path, sizeof path, "%s/%.*s.dic", dir, (int)n - 4, e->d_name);
        if (access(path, R_OK)) continue;
        bool twice = false;
        for (int i = 0; i < names->n; i++) twice |= strlen(names->out[i]) == n - 4 && !memcmp(names->out[i], e->d_name, n - 4);
        if (!twice) snprintf(names->out[names->n++], 16, "%.*s", (int)n - 4, e->d_name);
    }
    if (d) closedir(d);
}
static int by_text(const void *a, const void *b) { return strcmp(a, b); }
int spell_available(char out[][16], int max) {
    Names n = {out, 0, max};
    each_dir(list_dir, &n);
    qsort(out, (size_t)n.n, 16, by_text);
    return n.n;
}

typedef struct { const char *want; char path[1200], name[32]; int fit; } Lookup;
static char same_mark(char c) { return c == '-' ? '_' : c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; }
static void look_in(const char *dir, void *user) { // en_US, or en-US; else a variant (en_US-large); else the same language elsewhere
    Lookup *l = user;
    if (l->fit >= 4) return;
    DIR *d = opendir(dir);
    for (struct dirent *e; d && (e = readdir(d));) {
        size_t n = strlen(e->d_name), w = strlen(l->want), k = 0, lang = strcspn(l->want, "_-");
        if (n < 6 || n - 4 > 31 || !str_ends(e->d_name, ".aff") || str_starts(e->d_name, "hyph")) continue;
        n -= 4;
        while (k < n && k < w && same_mark(e->d_name[k]) == same_mark(l->want[k])) k++;
        bool ends = k == n || strchr("_-.@", e->d_name[k]);
        int fit = k == w && k == n ? (memcmp(e->d_name, l->want, n) ? 3 : 4) : k == w && ends ? 2 : k >= lang && lang >= 2 && (n == lang || strchr("_-", e->d_name[lang])) ? 1 : 0;
        if (fit <= l->fit) continue;
        char path[1200];
        snprintf(path, sizeof path, "%.900s/%.*s", dir, (int)n, e->d_name);
        char dic[1240];
        snprintf(dic, sizeof dic, "%s.dic", path);
        if (access(dic, R_OK)) continue;
        l->fit = fit;
        snprintf(l->path, sizeof l->path, "%s", path);
        snprintf(l->name, sizeof l->name, "%.*s", (int)n, e->d_name);
    }
    if (d) closedir(d);
}

// ── The user's own words ────────────────────────────────────────
static struct { char **v; int n, cap; } own; // in small letters where that is how they were learned; sorted
static bool own_read, own_due; // due: what is in memory is not in the file
static void own_path(char out[1200]) { snprintf(out, 1200, "%s/words.txt", dir_config()); }
static int own_at(const char *w) { // where it is, or -1 - where it belongs
    int lo = 0, hi = own.n;
    while (lo < hi) { int mid = (lo + hi) / 2, c = strcmp(own.v[mid], w); if (!c) return mid; if (c < 0) lo = mid + 1; else hi = mid; }
    return -1 - lo;
}
static bool own_add(const char *w) {
    int at = own_at(w);
    if (at >= 0) return false;
    at = -1 - at;
    vec_push(&own, NULL);
    memmove(own.v + at + 1, own.v + at, (size_t)(own.n - 1 - at) * sizeof *own.v);
    own.v[at] = xstrdup(w);
    return true;
}
extern __typeof(loop_timer) loop_timer __attribute__((weak)); // single tests go without
static pthread_rwlock_t lock;
static void own_save(void);
static int own_no;
static void own_again(void *user) { // a full disk may have room by now
    (void)user;
    pthread_rwlock_wrlock(&lock);
    if (own_due && own_read) own_save();
    pthread_rwlock_unlock(&lock);
}
static void own_saved(void *user, int why) {
    if ((intptr_t)user != own_no) return;
    own_due = why;
    if (!why) return;
    log_msg("spelling: cannot write words.txt: %s", strerror(why));
    if (loop_timer) loop_timer(10, own_again, NULL);
}
static void own_save(void) {
    char path[1200];
    own_path(path);
    Buf b = {0};
    for (int i = 0; i < own.n; i++) { buf_str(&b, own.v[i]); buf_ch(&b, '\n'); }
    file_later(path, b.p, b.n, 0600, own_saved, (void *)(intptr_t)++own_no);
    buf_free(&b);
}
static void own_load(void) { // one word to a line; may be edited by hand
    if (own_read) return;
    char path[1200];
    own_path(path);
    Buf b = {0};
    struct stat st;
    const bool got = late_read(path, &b);
    if (!got && !lstat(path, &st)) { buf_free(&b); return; } // it is there, and cannot be read just now: tried again with the next word, and not written over (646)
    own_read = true;
    if (got) {
        char *rest = b.p;
        for (char *w; rest && (w = strsep(&rest, "\r\n"));) {
            while (*w == ' ') w++;
            size_t n = strlen(w);
            while (n && w[n - 1] == ' ') w[--n] = 0;
            if (n && n < 200 && *w != '#') own_add(w);
        }
    }
    buf_free(&b);
    if (own_due) own_save(); // learned meanwhile
}
static bool own_has(const char *w, size_t n) { // nino also as Nino and NINO; Fosta as FOSTA, but not as fosta
    char t[900], low[900];
    if (!own.n || n > 200) return false;
    memcpy(t, w, n);
    t[n] = 0;
    if (own_at(t) >= 0) return true;
    Casing how = spell_casing(w, n);
    if (how != CASE_FIRST && how != CASE_ALL) return false;
    size_t k = spell_lower(w, n, low);
    if (own_at(low) >= 0) return true;
    spell_title(low, k, t);
    return how == CASE_ALL && own_at(t) >= 0;
}
void spell_words_anew(void) {
    pthread_rwlock_wrlock(&lock);
    for (int i = 0; i < own.n; i++) free(own.v[i]);
    vec_free(&own);
    own_read = own_due = false;
    own_load();
    pthread_rwlock_unlock(&lock);
}
void spell_learn(const char *word) {
    size_t n = strlen(word);
    if (!n || n > 200 || strpbrk(word, "\r\n")) return;
    pthread_rwlock_wrlock(&lock);
    own_load();
    if (own_add(word)) {
        own_due = true;
        if (own_read) own_save();
    }
    pthread_rwlock_unlock(&lock);
}

// ── Loading ─────────────────────────────────────────────────────
bool spell_load(const char *langs) {
    Loaded next = {0};
    pthread_mutex_lock(&loading);
    langs = langs ? langs : "";
    if (loaded_as && str_eq(loaded_as, langs)) {
        pthread_mutex_unlock(&loading);
        return loaded.n > 0;
    }
    for (const char *p = langs; *p && next.n < MAX_LOADED;) {
        size_t n = strcspn(p, ", ;");
        char want[32];
        if (n && n < sizeof want) {
            snprintf(want, sizeof want, "%.*s", (int)n, p);
            Lookup l = {.want = want};
            if (!strpbrk(want, "/.")) each_dir(look_in, &l);
            bool twice = false;
            for (int i = 0; i < next.n; i++) twice |= str_eq(next.s[i]->name, l.name);
            if (l.fit && !twice) {
                char aff[1240], dic[1240];
                snprintf(aff, sizeof aff, "%s.aff", l.path);
                snprintf(dic, sizeof dic, "%s.dic", l.path);
                Speller *s = speller_load(aff, dic, l.name);
                if (s) { next.scripts |= s->scripts; next.s[next.n++] = s; }
            }
        }
        p += n + (p[n] != 0);
    }
    pthread_rwlock_wrlock(&lock);
    own_load();
    Loaded old = loaded;
    loaded = next;
    free(loaded_as);
    loaded_as = xstrdup(langs);
    pthread_rwlock_unlock(&lock);
    for (int i = 0; i < old.n; i++) speller_free(old.s[i]);
    pthread_mutex_unlock(&loading);
    return next.n > 0;
}

// ── Asking ──────────────────────────────────────────────────────
static u32 scripts_of(const char *w, size_t n) {
    u32 bits = 0;
    for (const char *p = w, *end = w + n; p < end;) bits |= spell_script_bit(utf8_next(&p, end));
    return bits;
}
bool spell_ok(const char *word, int n) {
    if (n <= 0) return true;
    pthread_rwlock_rdlock(&lock);
    // Nothing is said about words in an alphabet that none of the dictionaries knows
    u32 bits = scripts_of(word, (size_t)n);
    bool ok = !loaded.n || !bits || !(bits & loaded.scripts) || own_has(word, (size_t)n);
    for (int i = 0; i < loaded.n && !ok; i++) ok = speller_check(loaded.s[i], word, (size_t)n);
    pthread_rwlock_unlock(&lock);
    return ok;
}
static int near_own(const char *w, size_t n, const char *mine) { // slips between them, up to 2
    u32 a[64], b[64];
    int an = 0, bn = 0, d[3][66];
    for (const char *p = w, *end = w + n; p < end && an < 64;) a[an++] = letter_lower(utf8_next(&p, end));
    for (const char *p = mine, *end = p + strlen(p); p < end && bn < 64;) b[bn++] = letter_lower(utf8_next(&p, end));
    if (abs(an - bn) > 2) return 9;
    for (int j = 0; j <= bn; j++) d[0][j] = j;
    for (int i = 1; i <= an; i++) {
        int *now = d[i % 3], *was = d[(i + 2) % 3], *before = d[(i + 1) % 3];
        now[0] = i;
        for (int j = 1; j <= bn; j++) {
            now[j] = MIN(MIN(was[j], now[j - 1]) + 1, was[j - 1] + (a[i - 1] != b[j - 1]));
            if (i > 1 && j > 1 && a[i - 1] == b[j - 2] && a[i - 2] == b[j - 1]) now[j] = MIN(now[j], before[j - 2] + 1);
        }
    }
    return d[an % 3][bn];
}
int spell_suggest(const char *word, int n, char out[][64], int max) {
    Guess all[MAX_LOADED * 10 + 10];
    int count = 0;
    if (n <= 0 || max <= 0) return 0;
    pthread_rwlock_rdlock(&lock);
    u32 bits = scripts_of(word, (size_t)n);
    for (int i = 0; i < own.n && count < 10; i++) {
        size_t len = strlen(own.v[i]);
        int d = len < sizeof all[0].word && n < 200 ? near_own(word, (size_t)n, own.v[i]) : 9;
        if (d > (n > 5 ? 2 : 1)) continue;
        memcpy(all[count].word, own.v[i], len + 1);
        all[count++].cost = .8f * (float)d;
    }
    for (int i = 0; i < loaded.n; i++) {
        if (bits && !(bits & loaded.s[i]->scripts)) continue;
        int k = 0;
        speller_suggest(loaded.s[i], word, (size_t)n, all + count, &k, MIN(10, COUNT(all) - count));
        for (int j = 0; j < k; j++) all[count + j].cost += .02f * (float)i; // the first language first
        count += k;
    }
    pthread_rwlock_unlock(&lock);
    int given = 0;
    while (given < max) {
        int best = -1;
        for (int i = 0; i < count; i++) if (all[i].cost < 90 && (best < 0 || all[i].cost < all[best].cost)) best = i;
        if (best < 0) break;
        all[best].cost = 99;
        bool twice = false;
        for (int i = 0; i < given; i++) twice |= !strcmp(out[i], all[best].word);
        if (!twice) memcpy(out[given++], all[best].word, 64);
    }
    return given;
}
