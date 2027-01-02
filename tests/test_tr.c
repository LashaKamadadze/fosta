// uses: base/base.c base/loop.c app/settings.c app/tr.c app/tr_ka.c
// Every string of the interface has a Georgian translation that fits it: reads
// the sources, finds what goes through tr(), and checks each against the table.
// With an argument ("list") it prints what is missing, ready to paste.
#include <errno.h>
#include "app/settings.h"
#include "app/tr.h"
#include <dirent.h>

typedef struct { char *s, *file; int line; } Found;
static Vec(Found) found;

// ── A little C reader: strings, names, signs; no comments ───────
typedef enum { T_END, T_STR, T_NAME, T_SIGN } Kind;
typedef struct { Kind kind; char *s; char c; int line; } Tok;
typedef struct { Tok *v; int n, cap; } Toks;

static void escape(const char **p, Buf *b) {
    char c = *(*p)++;
    if (c == 'n') buf_ch(b, '\n');
    else if (c == 't') buf_ch(b, '\t');
    else if (c == 'x') { char *e; buf_ch(b, (char)strtol(*p, &e, 16)); *p = e; }
    else if (c >= '0' && c <= '7') { int v = c - '0'; while (**p >= '0' && **p <= '7') v = v * 8 + *(*p)++ - '0'; buf_ch(b, (char)v); }
    else buf_ch(b, c);
}
static Toks lex(const char *p) {
    Toks t = {0};
    int line = 1;
    while (*p) {
        if (*p == '\n') { line++; p++; continue; }
        if (p[0] == '/' && p[1] == '/') { while (*p && *p != '\n') p++; continue; }
        if (p[0] == '/' && p[1] == '*') { for (p += 2; *p && !(p[0] == '*' && p[1] == '/'); p++) if (*p == '\n') line++; if (*p) p += 2; continue; }
        if (*p == '\'') { for (p++; *p && *p != '\''; p++) if (*p == '\\') p++; if (*p) p++; continue; }
        if (*p == '"') {
            Buf b = {0};
            buf_str(&b, "");
            for (p++; *p && *p != '"';) { if (*p == '\\') { p++; if (*p == '\n') { p++; line++; } else escape(&p, &b); } else buf_ch(&b, *p++); }
            if (*p) p++;
            if (t.n && t.v[t.n - 1].kind == T_STR) { // "a" "b" is one string
                char *joined = xmalloc(strlen(t.v[t.n - 1].s) + b.n + 1);
                sprintf(joined, "%s%s", t.v[t.n - 1].s, b.p ? b.p : "");
                free(t.v[t.n - 1].s);
                t.v[t.n - 1].s = joined;
                buf_free(&b);
            } else vec_push(&t, ((Tok){T_STR, b.p ? b.p : xstrdup(""), 0, line}));
            continue;
        }
        if (cp_is_word((u8)*p) && (u8)*p < 128) {
            const char *a = p;
            while (*p && (u8)*p < 128 && cp_is_word((u8)*p)) p++;
            vec_push(&t, ((Tok){T_NAME, xstrndup(a, (size_t)(p - a)), 0, line}));
            continue;
        }
        if (*p != ' ' && *p != '\t' && *p != '\r') vec_push(&t, ((Tok){T_SIGN, NULL, *p, line}));
        p++;
    }
    for (int i = 0; i < 4; i++) vec_push(&t, ((Tok){.kind = T_END, .line = line}));
    t.n -= 4;
    return t;
}
static bool sign(const Tok *t, char c) { return t->kind == T_SIGN && t->c == c; }
static bool name(const Tok *t, const char *s) { return t->kind == T_NAME && !strcmp(t->s, s); }
static int closing(const Toks *t, int open) { // the matching bracket
    int depth = 0;
    for (int i = open; i < t->n; i++) {
        if (t->v[i].kind != T_SIGN) continue;
        if (strchr("([{", t->v[i].c)) depth++;
        if (strchr(")]}", t->v[i].c) && !--depth) return i;
    }
    return t->n;
}

// ── What is shown to people ─────────────────────────────────────
static bool has_words(const char *s) {
    for (const char *p = s; *p; p++) {
        if (*p == '%') { // a format is no word
            p++;
            while (*p && strchr("0123456789.*-+ l", *p)) p++;
            if (!*p) break;
            continue;
        }
        if ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z')) return true;
    }
    return false;
}
static bool translated(const char *s) { for (int k = 0; k < tr_ka_count; k++) if (!strcmp(tr_ka[k].en, s)) return true; return false; }
static void add(const char *s, const char *file, int line) {
    char head[1024];
    const char *bar = strchr(s, '|');
    if (bar && bar > s && bar[1] && !translated(s)) { // "Archive|e": the part before the shortcut; "Archive|verb" is in the table as it is
        snprintf(head, sizeof head, "%.*s", (int)(bar - s), s);
        s = head;
    }
    if (!has_words(s)) return;
    for (int i = 0; i < found.n; i++) if (!strcmp(found.v[i].s, s)) return;
    vec_push(&found, ((Found){xstrdup(s), xstrdup(file), line}));
}
static void add_range(const Toks *t, int from, int to, const char *file) { // not what is handed to other functions
    for (int i = from; i < to; i++) {
        if (t->v[i].kind == T_NAME && sign(&t->v[i + 1], '(') && strcmp(t->v[i].s, "tr")) { i = closing(t, i + 1); continue; }
        if (t->v[i].kind == T_STR && !(i > 0 && sign(&t->v[i - 1], '='))) add(t->v[i].s, file, t->v[i].line);
    }
}
static void add_table(const Toks *t, const char *table, bool records, const char *file) {
    for (int i = 0; i < t->n; i++) {
        if (!name(&t->v[i], table) || !sign(&t->v[i + 1], '[')) continue;
        int k = closing(t, i + 1) + 1;
        while (k < t->n && sign(&t->v[k], '[')) k = closing(t, k) + 1;
        if (k + 1 >= t->n || !sign(&t->v[k], '=') || !sign(&t->v[k + 1], '{')) continue;
        for (int j = k + 1, end = closing(t, k + 1); j < end; j++) {
            if (t->v[j].kind != T_STR) continue;
            const char *s = t->v[j].s;
            // In records there are keys and addresses beside the names
            if (records && !(s[0] >= 'A' && s[0] <= 'Z') && !strchr(s, ' ')) continue;
            if (records && (strchr(s, '@') || (strchr(s, '.') && !strchr(s, ' ')))) continue;
            // words to search for, all in small letters, are not shown
            if (records && !(s[0] >= 'A' && s[0] <= 'Z') && !strcmp(file, "src/app/prefs.c")) continue;
            add(s, file, t->v[j].line);
        }
    }
}
// tr(name): what the variable was given in this function, before: "name = a ? "One" : "Two";", or a table of records
static bool one_of_us(const Tok *t, const char *file) { return name(t, "tr") || name(t, "ui_tr") || (name(t, "say") && strstr(file, "src/sys/")); }
static void add_assigned(const Toks *t, const char *var, int use, const char *file) {
    int from = use, depth = 0;
    while (from > 0 && depth > -1) { // the bracket that opens the function: the outermost one that is still open
        from--;
        if (sign(&t->v[from], '}')) depth++;
        if (sign(&t->v[from], '{') && depth-- == 0) {
            int out = from - 1, d = 0;
            for (; out >= 0; out--) { if (sign(&t->v[out], '}')) d++; if (sign(&t->v[out], '{') && !d--) break; }
            if (out >= 0) depth = 0;
        }
    }
    for (int i = from; i < use; i++) {
        if (!name(&t->v[i], var) || !sign(&t->v[i + 1], '=') || sign(&t->v[i + 2], '=') || sign(&t->v[i + 2], '{') || (i && (sign(&t->v[i - 1], '.') || sign(&t->v[i - 1], '>')))) continue;
        int end = i + 2, d = 0;
        for (; end < use; end++) {
            if (t->v[end].kind != T_SIGN) continue;
            if (strchr("([{", t->v[end].c)) d++;
            if (strchr(")]}", t->v[end].c) && --d < 0) break;
            if (!d && (t->v[end].c == ';' || t->v[end].c == ',')) break;
        }
        add_range(t, i + 2, end, file);
        for (int k = i + 2; k < end; k++) if (t->v[k].kind == T_NAME && !sign(&t->v[k + 1], '(') && strcmp(t->v[k].s, var)) add_table(t, t->v[k].s, true, file);
    }
}
static void add_variables(const Toks *t, int from, int to, const char *file) {
    for (int i = from; i < to; i++) {
        if (t->v[i].kind != T_NAME) continue;
        if (sign(&t->v[i + 1], '(')) { i = closing(t, i + 1); continue; }
        if (i > from && (sign(&t->v[i - 1], '.') || sign(&t->v[i - 1], '>'))) continue; // a field
        add_assigned(t, t->v[i].s, from, file);
    }
}
// In the settings the words to choose from stand in tables and reach tr() by many ways: where one of them is translated, all
// have to be (490: "contains" and "is" had been taken out as not used)
static void whole_tables(const Toks *t, const char *file) {
    for (int i = 0; i + 4 < t->n; i++) {
        if (t->v[i].kind != T_NAME || !sign(&t->v[i + 1], '[')) continue;
        int k = closing(t, i + 1) + 1;
        if (k + 1 >= t->n || !sign(&t->v[k], '=') || !sign(&t->v[k + 1], '{')) continue;
        bool any = false, plain = true;
        int end = closing(t, k + 1);
        for (int j = k + 2; j < end; j++) if (t->v[j].kind == T_STR) any |= translated(t->v[j].s); else plain &= sign(&t->v[j], ',');
        for (int j = k + 2; any && plain && j < end; j++)
            if (t->v[j].kind == T_STR && strcmp(t->v[j].s, "Gmail") && strcmp(t->v[j].s, "Vim")) add(t->v[j].s, file, t->v[j].line);
    }
}
// Functions that translate what they are given: which arguments, counted from 0
static const struct { const char *fn; int args[3]; } wrappers[] = {
    {"pref_row", {0, 1, -1}}, {"pref_toggle", {0, 1, -1}}, {"pref_select", {0, 1, -1}}, {"pref_choice", {0, 1, -1}}, {"words_row", {0, 1, -1}},
    {"pref_button", {0, 1, 4}}, {"pref_text", {0, 1, 4}}, {"pref_section", {0, 1, -1}}, {"pref_note", {0, -1, -1}}, {"pref_rich", {3, 4, -1}},
    {"pref_row_as", {1, 2, -1}}, {"pref_toggle_as", {1, 2, -1}}, {"pref_select_as", {1, 2, -1}}, {"pref_choice_as", {1, 2, -1}}, {"pref_button_as", {1, 2, 5}}, {"pref_text_as", {1, 2, 5}},
    {"pref_section_as", {1, 2, -1}},
    {"swipe_row", {0, -1, -1}}, {"clock_row", {0, -1, -1}}, {"command_row", {0, 1, -1}}, {"pref_password", {0, 1, -1}}, {"pref_form", {0, -1, -1}},
    {"small_add", {1, -1, -1}}, {"labelled", {1, -1, -1}}, {"pref_error", {0, -1, -1}},
    {"text_row", {2, -1, -1}}, {"select_of", {2, -1, -1}}, {"pref_date", {2, -1, -1}}, {"contact_label", {1, -1, -1}}, {"CHOICE", {0, -1, -1}}, {"pref_hit", {1, 2, -1}},
};
static void scan(const char *path) {
    Buf b = {0};
    if (!read_file(path, &b) || !b.n) { printf("%s cannot be read: %s\n", path, strerror(errno)); buf_free(&b); return; } // else its sentences would only seem to be gone
    Toks t = lex(b.p);
    bool commands = str_ends(path, "commands.c");
    for (int i = 0; i < t.n; i++) {
        if (t.v[i].kind != T_NAME) continue;
        // error = "..." in the forms of the settings
        if (str_ends(t.v[i].s, "error") && sign(&t.v[i + 1], '=') && strstr(path, "app/")) {
            for (int k = i + 2; k < t.n && !sign(&t.v[k], ';'); k++) if (t.v[k].kind == T_STR) add(t.v[k].s, path, t.v[k].line);
            continue;
        }
        if (!sign(&t.v[i + 1], '(')) continue;
        int end = closing(&t, i + 1);
        if (commands && name(&t.v[i], "C")) { // C(id, slug, name, ...)
            int commas = 0;
            for (int k = i + 2; k < end && commas < 3; k++) {
                if (sign(&t.v[k], ',')) commas++;
                else if (commas == 2 && t.v[k].kind == T_STR) add(t.v[k].s, path, t.v[k].line);
            }
        }
        if (one_of_us(&t.v[i], path)) {
            add_range(&t, i + 2, end, path);
            add_variables(&t, i + 2, end, path);
            for (int k = i + 2; k < end; k++) if (t.v[k].kind == T_NAME && sign(&t.v[k + 1], '[')) add_table(&t, t.v[k].s, sign(&t.v[closing(&t, k + 1) + 1], '.'), path);
            for (int k = i + 2; k < end; k++) if (t.v[k].kind == T_NAME && (sign(&t.v[k + 1], ')') || sign(&t.v[k + 1], ':'))) add_table(&t, t.v[k].s, false, path);
            continue;
        }
        for (int w = 0; w < COUNT(wrappers); w++) if (name(&t.v[i], wrappers[w].fn)) {
            int from = i + 2, arg = 0;
            for (int k = i + 2; k <= end; k++) {
                if (k < end && t.v[k].kind == T_SIGN && strchr("([{", t.v[k].c)) { k = closing(&t, k); continue; }
                if (k < end && !sign(&t.v[k], ',')) continue;
                for (int a = 0; a < 3; a++) if (wrappers[w].args[a] == arg) {
                    add_range(&t, from, k, path);
                    add_variables(&t, from, k, path);
                    for (int m = from; m < k; m++) if (t.v[m].kind == T_NAME) add_table(&t, t.v[m].s, false, path);
                    for (int m = from; m < k; m++) // or a table of them: groups[g].title
                        if (t.v[m].kind == T_NAME && sign(&t.v[m + 1], '[')) add_table(&t, t.v[m].s, sign(&t.v[closing(&t, m + 1) + 1], '.'), path);
                }
                arg++;
                from = k + 1;
            }
            if (!strcmp(wrappers[w].fn, "words_row")) // its choices
                for (int k = i + 2; k < end; k++) if (t.v[k].kind == T_NAME) add_table(&t, t.v[k].s, false, path);
        }
    }
    if (str_ends(path, "app/emoji.c")) add_table(&t, "names", false, path); // emoji_group
    if (strstr(path, "app/prefs")) whole_tables(&t, path);
    for (int i = 0; i < t.n; i++) free(t.v[i].s);
    free(t.v);
    buf_free(&b);
}

// ── Do the two fit? ─────────────────────────────────────────────
static void formats(const char *s, char *out, size_t n) { // "%d of %s" → "d s "
    size_t k = 0;
    for (; *s; s++) {
        if (*s != '%') continue;
        s++;
        if (*s == '%') continue;
        if (*s == ' ' || !*s) { if (!*s) break; continue; } // "100 % of"
        int pos = 0;
        const char *digits = s;
        while (*digits >= '0' && *digits <= '9') pos = pos * 10 + *digits++ - '0';
        if (*digits == '$') s = digits + 1; // "%2$s": the order may differ; compared as it is counted
        else pos = 0;
        size_t from = k;
        if (pos && k + 4 < n) k += (size_t)snprintf(out + k, n - k, "%d", pos);
        while (*s && strchr("0123456789.*-+", *s)) { if (*s == '*' && k + 2 < n) out[k++] = '*'; s++; }
        while (*s == 'l' || *s == 'z') { if (k + 2 < n) out[k++] = *s; s++; }
        if (k + 2 < n && *s) out[k++] = *s;
        if (k + 2 < n) out[k++] = ' ';
        (void)from;
        if (!*s) break;
    }
    out[k] = 0;
}
static bool same_formats(const char *en, const char *ka) {
    char a[256], b[256], c[256] = "";
    formats(en, a, sizeof a);
    formats(ka, b, sizeof b);
    if (!strcmp(a, b)) return true;
    // Numbered: put the Georgian ones back in order
    char *parts[16];
    int n = 0;
    for (char *save, *p = strtok_r(b, " ", &save); p && n < 16; p = strtok_r(NULL, " ", &save)) parts[n++] = p;
    for (int want = 1; want <= n; want++)
        for (int i = 0; i < n; i++) if (atoi(parts[i]) == want) { strcat(c, parts[i] + (want > 9 ? 2 : 1)); strcat(c, " "); }
    return !strcmp(a, c);
}
static void print_c(const char *s) {
    for (; *s; s++) if (*s == '"' || *s == '\\') printf("\\%c", *s); else if (*s == '\n') printf("\\n"); else putchar(*s);
}

int main(int argc, char **argv) {
    bool list = argc > 1 && !strcmp(argv[1], "list");
    DIR *src = opendir("src");
    if (!src) { fprintf(stderr, "run this from the top of the tree\n"); return 1; }
    char path[1024];
    for (struct dirent *d; (d = readdir(src));) {
        if (d->d_name[0] == '.') continue;
        snprintf(path, sizeof path, "src/%s", d->d_name);
        DIR *sub = opendir(path);
        if (!sub) continue;
        for (struct dirent *f; (f = readdir(sub));) {
            if (!str_ends(f->d_name, ".c") || !strcmp(f->d_name, "tr_ka.c") || !strcmp(f->d_name, "emoji_table.c")) continue;
            snprintf(path, sizeof path, "src/%.200s/%.200s", d->d_name, f->d_name);
            scan(path);
        }
        closedir(sub);
    }
    closedir(src);
    int bad = 0;
    for (int i = 0; i < found.n; i++) {
        const char *ka = NULL;
        for (int k = 0; k < tr_ka_count && !ka; k++) if (!strcmp(tr_ka[k].en, found.v[i].s)) ka = tr_ka[k].ka;
        if (ka) continue;
        bad++;
        if (list) { printf("    {\""); print_c(found.v[i].s); printf("\", \"\"}, // %s:%d\n", found.v[i].file, found.v[i].line); }
        else if (bad <= 20) fprintf(stderr, "%s:%d: no translation for \"%s\"\n", found.v[i].file, found.v[i].line, found.v[i].s);
    }
    if (list) return 0;
    if (bad > 20) fprintf(stderr, "and %d more\n", bad - 20);
    strcpy(cfg.language, "ka");
    int stale = 0;
    for (int k = 0; k < tr_ka_count; k++) {
        const char *en = tr_ka[k].en, *ka = tr_ka[k].ka;
        if (!*ka) { fprintf(stderr, "\"%s\": empty\n", en); bad++; }
        if (!same_formats(en, ka)) { fprintf(stderr, "\"%s\": its %% signs differ in \"%s\"\n", en, ka); bad++; }
        if (strcmp(tr(en), ka)) { fprintf(stderr, "\"%s\" is there twice\n", en); bad++; }
        size_t a = strlen(en), b = strlen(ka);
        if (a && b && (en[a - 1] == ' ') != (ka[b - 1] == ' ')) { fprintf(stderr, "\"%s\": the space at the end\n", en); bad++; }
        bool used = false;
        for (int i = 0; i < found.n && !used; i++) used = !strcmp(found.v[i].s, en);
        if (!used) { stale++; if (argc > 1) printf("not used: %s\n", en); }
    }
    strcpy(cfg.language, "en"); // "Archive|verb": nobody sees what is behind the bar
    for (int k = 0; k < tr_ka_count; k++) {
        const char *en = tr_ka[k].en, *bar = strchr(en, '|'), *said = tr(en);
        size_t n = bar ? (size_t)(bar - en) : strlen(en);
        if (strlen(said) != n || memcmp(said, en, n)) { fprintf(stderr, "\"%s\": in English it says \"%s\"\n", en, said); bad++; }
    }
    printf("%d strings, %d translated, %d of those not found in the sources\n", found.n, tr_ka_count, stale);
    return bad != 0;
}
