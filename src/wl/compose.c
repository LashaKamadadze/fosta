// The user's own Compose file, or the system's: read when the first dead or
// Compose key is pressed. keysym.c has a small table for when there is none.
#include "wl/keymap.h"
#include "wl/wl.h"
#include <limits.h>
#include <locale.h>

enum { NODES_MAX = 200000, FILE_MAX = 4 << 20, INCLUDE_MAX = 5, KEYS_MAX = 16, MEMO = 4096 };

// A tree of keys; node 0 is the start. Results are strings in `texts`, 0: none
typedef struct { Sym sym; u32 child, sibling, text; } Node; // text: an offset
static struct {
    Vec(Node) nodes;
    Buf texts;
    bool loaded;
    struct { u64 name; Sym sym; } *memo; // names come again and again; only while reading
} T;

// ── Reading ─────────────────────────────────────────────────────
static Sym named(const char *s, size_t n) {
    u64 h = hash_bytes(s, n, 11) | 1;
    size_t at = (size_t)(h >> 20) % MEMO;
    if (T.memo[at].name != h) {
        T.memo[at].name = h;
        T.memo[at].sym = sym_from_name(s, n);
    }
    return T.memo[at].sym;
}
static u32 child_of(u32 node, Sym s) {
    for (u32 c = T.nodes.v[node].child; c; c = T.nodes.v[c].sibling) if (T.nodes.v[c].sym == s) return c;
    return 0;
}
static void add(const Sym *keys, int n, const Buf *text) {
    u32 at = 0;
    for (int i = 0; i < n; i++) {
        u32 c = child_of(at, keys[i]);
        if (!c) {
            if (T.nodes.n >= NODES_MAX) return;
            c = (u32)T.nodes.n;
            Node fresh = {.sym = keys[i], .sibling = T.nodes.v[at].child};
            vec_push(&T.nodes, fresh);
            T.nodes.v[at].child = c;
        }
        at = c;
    }
    // A later line replaces an earlier one, so that the user's file may correct what it includes
    T.nodes.v[at].text = (u32)T.texts.n;
    buf_add(&T.texts, text->p, text->n + 1);
}
static const char *blanks(const char *s) { return s + strspn(s, " \t\r"); }
static int digit(char c, int base) {
    int d = c >= '0' && c <= '9' ? c - '0' : (c | 32) >= 'a' && (c | 32) <= 'f' ? (c | 32) - 'a' + 10 : 99;
    return d < base ? d : -1;
}
static bool quoted(const char *s, Buf *out) { // after the opening quote; false when it never closes
    while (*s && *s != '"') {
        if (*s != '\\' || !s[1]) { buf_ch(out, *s++); continue; }
        s++;
        bool hex = (*s | 32) == 'x';
        if (!hex && digit(*s, 8) < 0) { buf_ch(out, *s == 'n' ? '\n' : *s); s++; continue; }
        s += hex;
        int v = 0;
        for (int i = 0; i < (hex ? 2 : 3) && digit(*s, hex ? 16 : 8) >= 0; i++, s++) v = v * (hex ? 16 : 8) + digit(*s, hex ? 16 : 8);
        if (v) buf_ch(out, (char)v);
    }
    return *s;
}
static bool valid_text(const Buf *b) {
    const char *s = b->p, *end = s + b->n;
    while (s < end) if (utf8_next(&s, end) == 0xFFFD) return false; // a table for another encoding
    return b->n > 0 && b->n < 32;
}
static void read_table(const char *path, int depth);
static void include(const char *s, int depth);

static void read_line(const char *s, int depth) {
    s = blanks(s);
    if (!strncmp(s, "include", 7)) { include(s + 7, depth); return; }
    Sym keys[KEYS_MAX];
    int n = 0;
    while (*s == '<') { // lines with modifiers begin otherwise: nobody writes them
        const char *end = strchr(++s, '>');
        if (!end || n == KEYS_MAX) return;
        Sym k = named(s, (size_t)(end - s));
        if (!k) return;
        keys[n++] = k;
        s = blanks(end + 1);
    }
    if (!n || *s != ':') return;
    s = blanks(s + 1);
    Buf text = {0};
    if (*s == '"') { if (!quoted(s + 1, &text)) buf_free(&text); }
    else {
        Sym k = sym_from_name(s, strcspn(s, " \t\r#"));
        if (k && !(k & (SYM_OTHER | SYM_DEAD | SYM_COMPOSE)) && SYM_VALUE(k) >= 0x20 && SYM_VALUE(k) < 0x110000) buf_utf8(&text, SYM_VALUE(k));
    }
    if (text.n && valid_text(&text)) add(keys, n, &text);
    buf_free(&text);
}
static void read_table(const char *path, int depth) {
    Map m = map_file(path); // a system file: it does not change under us as a socket's would
    if (!m.p) return;
    Buf all = {0};
    if (m.n <= FILE_MAX) buf_add(&all, m.p, m.n);
    unmap(m);
    for (char *line = all.p, *next; line; line = next) {
        next = strchr(line, '\n');
        if (next) *next++ = 0;
        read_line(line, depth);
    }
    buf_free(&all);
}

// ── Where the files are ─────────────────────────────────────────
static const char *locale_name(void) {
    static const char *const vars[] = {"LC_ALL", "LC_CTYPE", "LANG"};
    for (int i = 0; i < COUNT(vars); i++) {
        const char *v = getenv(vars[i]);
        if (v && *v) return v;
    }
    return "C";
}
// The file for the user's locale in one libX11 locale directory
static bool in_directory(const char *dir, char path[PATH_MAX]) {
    if ((size_t)snprintf(path, PATH_MAX, "%s/compose.dir", dir) >= PATH_MAX) return false;
    Buf list = {0};
    if (!read_file(path, &list)) return false;
    // We always type UTF-8, whatever LANG says: fall back to the table that nearly all such locales share
    const char *locale = locale_name();
    char want[128], file[256] = "en_US.UTF-8/Compose";
    snprintf(want, sizeof want, "%.*s.UTF-8", (int)MIN(strcspn(locale, ".@"), 100u), locale);
    char *save = NULL;
    for (char *l = strtok_r(list.p, "\n", &save); l; l = strtok_r(NULL, "\n", &save)) {
        char name[256], loc[128];
        if (sscanf(l, " %255[^: \t]%*[: \t]%127s", name, loc) == 2 && !strcmp(loc, want)) { strcpy(file, name); break; }
    }
    buf_free(&list);
    if (strstr(file, "..")) return false;
    return (size_t)snprintf(path, PATH_MAX, "%s/%s", dir, file) < PATH_MAX;
}
static bool system_table(char path[PATH_MAX], char dir[PATH_MAX]) {
    const char *own = getenv("XLOCALEDIR"), *data = getenv("XDG_DATA_DIRS");
    Buf dirs = {0};
    if (own && *own) buf_fmt(&dirs, "%s:", own);
    buf_str(&dirs, "/usr/share/X11/locale:/usr/local/share/X11/locale:/usr/lib/X11/locale:/run/current-system/sw/share/X11/locale");
    for (const char *d = data; d && *d;) {
        size_t n = strcspn(d, ":");
        if (n && n < 1000) buf_fmt(&dirs, ":%.*s/X11/locale", (int)n, d);
        d += n + (d[n] == ':');
    }
    bool found = false;
    char *save = NULL;
    for (char *d = strtok_r(dirs.p, ":", &save); d && !found; d = strtok_r(NULL, ":", &save)) {
        found = in_directory(d, path);
        if (found) snprintf(dir, PATH_MAX, "%s", d);
    }
    buf_free(&dirs);
    return found;
}
static void include(const char *s, int depth) {
    s = blanks(s);
    if (*s != '"' || depth >= INCLUDE_MAX) return;
    char table[PATH_MAX] = "", dir[PATH_MAX] = "";
    const char *home = getenv("HOME");
    Buf name = {0}, path = {0};
    if (quoted(s + 1, &name) && name.n) {
        for (const char *p = name.p; *p; p++) { // %H the home, %L the locale's table, %S the directory of all of them
            if (*p != '%' || !p[1]) { buf_ch(&path, *p); continue; }
            p++;
            if ((*p == 'L' || *p == 'S') && !*dir && !system_table(table, dir)) { buf_free(&path); break; }
            buf_str(&path, *p == 'H' ? (home ? home : "") : *p == 'L' ? table : *p == 'S' ? dir : "%");
        }
    }
    if (path.n) read_table(path.p, depth + 1);
    buf_free(&name);
    buf_free(&path);
}

static void load(void) {
    T.loaded = true;
    T.memo = xcalloc(MEMO, sizeof *T.memo);
    vec_push(&T.nodes, (Node){0});
    buf_ch(&T.texts, 0); // offset 0 is "no text"
    const char *file = getenv("XCOMPOSEFILE"), *home = getenv("HOME");
    char path[PATH_MAX], dir[PATH_MAX];
    double start = now_s();
    if (file && *file) read_table(file, 0);
    if (T.nodes.n == 1 && home && snprintf(path, sizeof path, "%s/.XCompose", home) < (int)sizeof path) read_table(path, 0);
    if (T.nodes.n == 1 && system_table(path, dir)) read_table(path, 0);
    free(T.memo);
    T.memo = NULL;
    log_msg("compose: %d nodes in %.1f ms", T.nodes.n, (now_s() - start) * 1000);
}
void compose_forget(void) {
    vec_free(&T.nodes);
    buf_free(&T.texts);
    T.loaded = false;
}

// ── Typing ──────────────────────────────────────────────────────
// The file decides. Our own rules listen along, and speak where the file has nothing to say
int compose_feed(Compose *c, Sym s, char out[32]) {
    if (!s || s & SYM_OTHER) return COMPOSE_NONE; // Shift in the middle of a sequence
    if (!c->busy) {
        // One key for two letters, on Arabic and Khmer keyboards: known without the file
        static const struct { u32 c; const char *text; } pairs[] = {
            {0xFEFB, "لا"}, {0xFEF9, "لإ"}, {0xFEF7, "لأ"}, {0xFEF5, "لآ"}, {0x17FF, "ាំ"}, {0x17FE, "ោះ"}, {0x17FD, "េះ"}, {0x17FC, "ុំ"}, {0x17FB, "ុះ"},
        };
        for (int i = 0; i < COUNT(pairs); i++) if (pairs[i].c == s) { snprintf(out, 32, "%s", pairs[i].text); return COMPOSE_TEXT; }
        if (!(s & SYM_DEAD) && s != SYM_COMPOSE) return COMPOSE_NONE;
        if (!T.loaded) load();
        *c = (Compose){.busy = true, .file = true, .rules = true};
    }
    u32 v = SYM_VALUE(s);
    bool is_char = !(s & SYM_DEAD) && s != SYM_COMPOSE;
    if (is_char && (v < 0x20 || v == KEY_DELETE || v >= 0x110000)) {
        *c = (Compose){0}; // Esc and Backspace give up; the other keys do so and work as usual
        return v == KEY_ESC || v == KEY_BACKSPACE ? COMPOSE_WAIT : COMPOSE_NONE;
    }
    if (c->rules) {
        int said = compose_rules(&c->r, s, c->held);
        c->rules = said == COMPOSE_WAIT && (c->r.n || c->r.multi);
    } else if (*c->held && is_char) { // the file has waited for more in vain, unless this key is it
        size_t n = strlen(c->held);
        if (n + 5 < sizeof c->held) c->held[n + (size_t)utf8_put(c->held + n, v)] = 0;
    }
    u32 next = c->file ? child_of(c->at, s) : 0;
    if (c->file && !next && s & SYM_KEYPAD) next = child_of(c->at, v); // 1 on the keypad is as good as the other one
    if (next && T.nodes.v[next].child) { c->at = next; return COMPOSE_WAIT; } // where both are possible the longer one wins
    c->file = false;
    if (next || *c->held) {
        snprintf(out, 32, "%s", next ? T.texts.p + T.nodes.v[next].text : c->held);
        *c = (Compose){0};
        return COMPOSE_TEXT;
    }
    if (!c->rules) *c = (Compose){0};
    return COMPOSE_WAIT;
}
