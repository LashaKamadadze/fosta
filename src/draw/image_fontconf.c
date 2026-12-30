// Where the fonts of the system are: the settings of fontconfig, without fontconfig.
// Its files are XML, and all we need from them is <dir> and <include>.
#include "draw/image_font.h"
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

static const char SYSTEM[] = "/etc/fonts";

static bool conf_find(const char *name, char *out, size_t n) { // a name without a directory is looked for in FONTCONFIG_PATH and in /etc/fonts
    const char *home = getenv("HOME"), *path = getenv("FONTCONFIG_PATH");
    if (*name == '/' || *name == '~') return snprintf(out, n, "%s%s", *name == '~' && home ? home : "", *name == '~' ? name + 1 : name) < (int)n && !access(out, R_OK);
    for (const char *p = path ? path : ""; *p; p += strcspn(p, ":"), p += *p == ':') {
        int len = (int)MIN(strcspn(p, ":"), 4096);
        if (*p == '/' && snprintf(out, n, "%.*s/%s", len, p, name) < (int)n && !access(out, R_OK)) return true;
    }
    return snprintf(out, n, "%s/%s", SYSTEM, name) < (int)n && !access(out, R_OK);
}
void font_conf(char *out, size_t n) { // as fontconfig does: FONTCONFIG_FILE, and what the system has when that is not there
    const char *file = getenv("FONTCONFIG_FILE");
    if (!conf_find(file && *file ? file : "fonts.conf", out, n)) snprintf(out, n, "%s/fonts.conf", SYSTEM);
}

typedef struct { void (*dir)(const char *, void *), (*conf)(const char *, void *); void *user; Vec(char *) seen; } Walk;
static void conf_read(Walk *w, const char *path, int depth) {
    for (int i = 0; i < w->seen.n; i++) if (!strcmp(w->seen.v[i], path)) return;
    if (depth > 8 || w->seen.n > 1000) return;
    vec_push(&w->seen, xstrdup(path));
    if (w->conf) w->conf(path, w->user);
    struct stat st;
    if (!stat(path, &st) && S_ISDIR(st.st_mode)) { // conf.d: the files in it that begin with a number
        DIR *d = opendir(path);
        for (struct dirent *e; d && (e = readdir(d));) {
            char p[4096];
            if (*e->d_name >= '0' && *e->d_name <= '9' && str_ends(e->d_name, ".conf") && snprintf(p, sizeof p, "%s/%s", path, e->d_name) < (int)sizeof p) conf_read(w, p, depth + 1);
        }
        if (d) closedir(d);
        return;
    }
    Buf b = {0};
    const char *home = getenv("HOME"), *data = getenv("XDG_DATA_HOME"), *conf = getenv("XDG_CONFIG_HOME");
    read_file(path, &b);
    for (char *s = b.p; s && (s = strchr(s, '<'));) {
        if (str_starts(s, "<!--")) { s = strstr(s, "-->"); continue; }
        bool dir = str_starts(s, "<dir") && s[4] && strchr(" \t\r\n>", s[4]), include = str_starts(s, "<include") && s[8] && strchr(" \t\r\n>", s[8]);
        if (!dir && !include) { s++; continue; }
        char *open = strchr(s, '>'), *end = open ? strchr(open, '<') : NULL;
        if (!end) break;
        *open = *end = 0;
        char *in = open + 1, p[4096], found[4096];
        while (cp_is_space((u8)*in)) in++;
        for (char *e = end; e > in && cp_is_space((u8)e[-1]);) *--e = 0;
        const char *base = dir ? data : conf;
        int len = !strstr(s, "xdg") ? snprintf(p, sizeof p, "%s%s", *in == '~' && home ? home : "", *in == '~' ? in + 1 : in)
                : base && *base == '/' ? snprintf(p, sizeof p, "%s/%s", base, in) : snprintf(p, sizeof p, "%s/%s/%s", home ? home : "", dir ? ".local/share" : ".config", in);
        if (len < (int)sizeof p && dir && *p == '/') w->dir(p, w->user);
        else if (len < (int)sizeof p && include && *p && conf_find(p, found, sizeof found)) conf_read(w, found, depth + 1);
        s = end + 1;
    }
    buf_free(&b);
}
void font_dirs(void (*dir)(const char *path, void *user), void (*conf)(const char *path, void *user), void *user) {
    char start[4096];
    Walk w = {.dir = dir, .conf = conf, .user = user};
    font_conf(start, sizeof start);
    conf_read(&w, start, 0);
    for (int i = 0; i < w.seen.n; i++) free(w.seen.v[i]);
    vec_free(&w.seen);
}
