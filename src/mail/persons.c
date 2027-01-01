// One person or two: whether two descriptions mean the same one, and one contact out of both. No network, no state.
#include "mail/model.h"
#include "pim/pim.h"

// ── Texts and numbers ───────────────────────────────────────────
char *text_folded(const char *s) { // small letters, and one space where there are some
    Buf b = {0};
    buf_str(&b, "");
    bool gap = false;
    for (const char *end = s ? s + strlen(s) : s; s < end;) {
        u32 c = utf8_next(&s, end);
        if (c <= 32 || cp_is_space(c)) { gap = b.n > 0; continue; }
        if (gap) buf_ch(&b, ' ');
        gap = false;
        buf_utf8(&b, cp_lower(c));
    }
    return b.p;
}
bool text_same(const char *a, const char *b) {
    char *x = text_folded(a), *y = text_folded(b);
    bool yes = !strcmp(x, y);
    free(x); free(y);
    return yes;
}
bool text_within(const char *a, const char *b) { // b stands in a, and not as a piece of a word: SAP is not in Sappi, and "room 5" not in "room 55"
    const size_t n = strlen(b);
    const char *first = b, *end = a + strlen(a);
    const bool word = n && cp_is_word(utf8_next(&first, b + n));
    for (const char *p = a; (p = strstr(p, b)); p++) {
        const char *before = a + utf8_prev(a, (int)(p - a)), *after = p + n, *last = b + utf8_prev(b, (int)n);
        if ((p == a || !word || !cp_is_word(utf8_next(&before, p))) && (after == end || !n || !cp_is_word(utf8_next(&last, b + n)) || !cp_is_word(utf8_next(&after, end)))) return true;
        if (!*p) break;
    }
    return false;
}
static bool holds(const char *a, const char *b) { // the same, however it is written
    char *x = text_folded(a), *y = text_folded(b);
    bool yes = text_within(x, y);
    free(x); free(y);
    return yes;
}
static size_t digits_of(const char *s, char out[40]) {
    size_t n = 0;
    for (; s && *s && n < 39; s++) if (*s >= '0' && *s <= '9') out[n++] = *s;
    out[n] = 0;
    return n;
}
static bool ends_with(const char *all, const char *end) { const size_t n = strlen(all), k = strlen(end); return k >= 7 && k <= n && !strcmp(all + n - k, end); }
bool fields_match(const char *a, const char *b, bool phone) {
    char x[40], y[40];
    if (str_ieq(a, b)) return true;
    const size_t nx = phone ? digits_of(a, x) : 0, ny = phone ? digits_of(b, y) : 0;
    const bool same = (*a == '+') == (*b == '+'), first = nx != ny ? nx < ny : *a != '+';
    if (nx == ny && nx && same) return nx >= 7 && !strcmp(x, y); // both of them whole: +1 212 555 1234 is not +1 312 555 1234 (963)
    // +995 599 12 34 56 and 599 12 34 56 are the same line: all of the shorter one stands in the other, but for what is dialled before it within a country, 0, 00 or the Russian 8. Not 312 555 1234 in +1 212 555 1234
    const char *in = first ? y : x, *s = first ? x : y;
    while (*s == '0') s++;
    return ends_with(in, s) || (*s == '8' && strlen(s) == 11 && ends_with(in, s + 1)) || (same && *a == '+' && nx > 9 && ny > 9 && !strcmp(x + nx - 9, y + ny - 9)); // the last: +44 (0)20 ...
}
typedef Vec(Field) Fields;
bool fields_share(const void *fa, const void *fb, bool phone) {
    const Fields *a = fa, *b = fb;
    for (int i = 0; i < a->n; i++) for (int k = 0; k < b->n; k++) if (a->v[i].value && *a->v[i].value && fields_match(a->v[i].value, b->v[k].value, phone)) return true;
    return false;
}

// ── Names in the other alphabet ─────────────────────────────────
// ნინო is Nino, and ყიფიანი Kipiani, Qipiani or Yipiani. Both words are folded (fold_word), one is Georgian, one Latin
static const char *const SPELT[33][4] = { // from ა on; the national transliteration first, then what people write
    {"a"}, {"b"}, {"g"}, {"d"}, {"e"}, {"v", "w"}, {"z"}, {"t"}, {"i"}, {"k", "c"}, {"l"}, {"m"}, {"n"}, {"o"}, {"p"}, {"zh", "j"}, {"r"}, {"s"}, {"t"}, {"u"}, {"p", "f", "ph"},
    {"k", "q"}, {"gh", "g"}, {"q", "y", "k"}, {"sh"}, {"ch"}, {"ts", "c", "tz"}, {"dz"}, {"ts", "w", "tz", "c"}, {"ch", "tch"}, {"kh", "x", "h"}, {"j", "dj"}, {"h"}};
static int geo_letter(const char *s) { // its place in SPELT, or -1
    const u8 *u = (const u8 *)s;
    if (u[0] != 0xE1 || u[1] != 0x83 || u[2] < 0x90 || u[2] > 0xB0) return -1;
    return u[2] - 0x90;
}
static bool spelt(const char *g, const char *l, bool latin_typed, bool whole) {
    if (latin_typed ? !*l : !*g) return !whole || (!*l && !*g);
    int at = *g ? geo_letter(g) : -1;
    if (at < 0) return false;
    for (int i = 0; i < 4 && SPELT[at][i]; i++) {
        const char *w = SPELT[at][i];
        size_t n = 0;
        while (w[n] && w[n] == l[n]) n++;
        if (w[n]) { if (latin_typed && !whole && n && !l[n]) return true; continue; } // "nino k" on the way to "kh"
        if (spelt(g + 3, l + n, latin_typed, whole)) return true;
        if (l[n] && l[n] == l[n - 1] && geo_letter(g + 3) != at && spelt(g + 3, l + n + 1, latin_typed, whole)) return true; // Anna is ანა
    }
    return false;
}
bool word_spelt(const char *word, const char *typed, bool whole) { // typed begins this word, or is it, written in the other alphabet
    bool g = geo_letter(typed) >= 0;
    if (g == (geo_letter(word) >= 0) || (u8)*(g ? word : typed) >= 0x80) return false;
    return g ? spelt(typed, word, false, whole) : spelt(word, typed, true, whole);
}

// ── Do two names mean one person ────────────────────────────────
enum { MOST_WORDS = 12 };
typedef struct { char w[MOST_WORDS][48]; int n; } Words;
static void words_of(const char *s, Words *out) { // small letters; of an address what stands before the @
    const char *end = s ? s + strlen(s) : NULL, *at = s ? strchr(s, '@') : NULL;
    if (at && !strchr(s, ' ')) end = at;
    out->n = 0;
    while (s && s < end && out->n < MOST_WORDS) {
        size_t len = 0;
        while (s < end) {
            u32 c = cp_lower(utf8_next(&s, end));
            if (!cp_is_word(c)) break;
            if (len < sizeof out->w[0] - 5) len += (size_t)utf8_put(out->w[out->n] + len, c);
        }
        out->w[out->n][len] = 0;
        out->n += len > 0;
    }
}
static bool one_letter(const char *w) { const char *s = w, *end = w + strlen(w); if (!*w) return false; utf8_next(&s, end); return s == end; }
static bool word_fits(const char *a, const char *b) {
    if (!strcmp(a, b)) return true;
    if (one_letter(a) && str_starts(b, a)) return true; // "N. Beridze"
    if (one_letter(b) && str_starts(a, b)) return true;
    return word_spelt(a, b, true); // ნინო is Nino
}
bool names_agree(const char *a, const char *b) { // every word of the shorter one stands in the longer one; no name at all speaks against nobody
    if (str_eq(a, b)) return true; // mostly, where a file is brought in once more
    Words x, y;
    words_of(a, &x); words_of(b, &y);
    if (text_same(a, b)) return true;
    if (x.n > y.n) { Words t = x; x = y; y = t; }
    bool used[MOST_WORDS] = {0};
    int whole = !x.n;
    for (int pass = 0; pass < 2; pass++) // whole words first, so that a letter takes no word that another one needs
        for (int i = 0; i < x.n; i++) {
            if (!x.w[i][0]) continue;
            int k = 0;
            while (k < y.n && (used[k] || (pass ? !word_fits(x.w[i], y.w[k]) : strcmp(x.w[i], y.w[k]) != 0))) k++;
            if (k < y.n) used[k] = true, whole += !one_letter(x.w[i]) && !one_letter(y.w[k]), x.w[i][0] = 0;
            else if (pass) return false;
        }
    return whole > 0;
}
static const char *name_said(const Contact *c) { // NULL: it has none of its own, and is only called like its address. The card of an office is called like the company, and is not whoever works there and has its address (863)
    if (!c->name || !*c->name) return NULL;
    for (int i = 0; i < c->emails.n; i++) if (str_ieq(c->name, c->emails.v[i].value)) return NULL;
    return c->name;
}
static bool other_day(int a, int b) { return a && b && (a % 10000 != b % 10000 || (a >= 10000 && b >= 10000 && a != b)); }
bool contacts_agree(const Contact *a, const Contact *b) {
    if (a->is_group != b->is_group || other_day(a->birthday, b->birthday)) return false;
    const char *x = name_said(a), *y = name_said(b);
    return x && y ? names_agree(x, y) : true;
}

// ── One out of two ──────────────────────────────────────────────
static void note_add(Contact *c, const char *s) {
    if (!s || !*s || (c->notes && text_within(c->notes, s))) return;
    Buf b = {0};
    if (c->notes && *c->notes) buf_fmt(&b, "%s\n", c->notes);
    buf_str(&b, s);
    free(c->notes);
    c->notes = b.p;
}
static void set_text(char **to, const char *s) { char *n = xstrdup(s); free(*to); *to = n; }
static void word_add(Contact *c, char **to, const char *from) { // there is room for one: the longer way to write it, and another one goes to the notes
    if (!from || !*from || (*to && holds(*to, from))) return;
    if (!*to || !**to || holds(from, *to)) set_text(to, from); else note_add(c, from);
}
static bool words_within(const char *a, const char *b) { // every word of b is one of a, whole
    Words x, y;
    words_of(a, &x); words_of(b, &y);
    bool all = y.n > 0 && y.n < MOST_WORDS;
    for (int i = 0; i < y.n && all; i++) { all = false; for (int k = 0; k < x.n; k++) all |= !strcmp(x.w[k], y.w[i]); }
    return all;
}
static void name_add(Contact *c, const char *from) { // "Beridze, Nino" says nothing new
    if (from && *from && c->name && *c->name) {
        if (words_within(c->name, from)) return;
        if (words_within(from, c->name)) { set_text(&c->name, from); return; }
    }
    word_add(c, &c->name, from);
}
static void fields_add(void *to, const void *from, bool phone) {
    Fields *t = to;
    const Fields *f = from;
    for (int i = 0; i < f->n; i++) {
        int k = 0;
        while (k < t->n && !fields_match(t->v[k].value, f->v[i].value, phone)) k++;
        if (k == t->n) vec_push(t, ((Field){xstrdup(f->v[i].label), xstrdup(f->v[i].value)}));
        else if (phone && f->v[i].value && *f->v[i].value == '+' && t->v[k].value && *t->v[k].value != '+') set_text(&t->v[k].value, f->v[i].value); // the one with the country
    }
}
void contact_join(Contact *c, const Contact *more) { // what finds no room goes to the notes. The photo and the members of a group are the caller's
    name_add(c, more->name);
    word_add(c, &c->company, more->company);
    word_add(c, &c->title, more->title);
    word_add(c, &c->nickname, more->nickname);
    note_add(c, more->notes);
    fields_add(&c->emails, &more->emails, false); fields_add(&c->phones, &more->phones, true);
    fields_add(&c->addresses, &more->addresses, false); fields_add(&c->links, &more->links, false);
    if (!c->birthday || (c->birthday < 10000 && more->birthday % 10000 == c->birthday)) c->birthday = more->birthday ? more->birthday : c->birthday;
    else if (other_day(c->birthday, more->birthday)) {
        char t[80];
        const int b = more->birthday;
        if (b >= 10000) snprintf(t, sizeof t, "%.40s: %04d-%02d-%02d", tr("Birthday"), b / 10000, b / 100 % 100, b % 100);
        else snprintf(t, sizeof t, "%.40s: --%02d-%02d", tr("Birthday"), b / 100, b % 100);
        note_add(c, t);
    }
    c->favorite |= more->favorite;
}
