// Search: an inverted index over words, folded so that case and accents do not
// matter, and the query language on top of it. Every word matches as a prefix.
#include "mail/model.h"
#include "mail/jmap_map.h"
#include <ctype.h>

// ── Words ───────────────────────────────────────────────────────
// Base letters of U+00C0..U+017F; ' ' where there is none, or two follow from fold2
static const char BASE[] = "aaaaaa ceeeeiiiidnooooo ouuuuy  aaaaaa ceeeeiiiidnooooo ouuuuy y"
                           "aaaaaaccccccccddddeeeeeeeeeegggggggghhhhiiiiiiiiii  jjkkklllllll"
                           "lllnnnnnnnnnoooooo  rrrrrrssssssssttttttuuuuuuuuuuuuwwyyyzzzzzzs";
_Static_assert(sizeof BASE == 0x180 - 0xC0 + 1);
static const char *fold2(u32 c) {
    switch (c) {
    case 0xC6: case 0xE6: return "ae";
    case 0xDE: case 0xFE: return "th";
    case 0xDF: return "ss";
    case 0x132: case 0x133: return "ij";
    case 0x152: case 0x153: return "oe";
    default: return NULL;
    }
}
static u32 fold_cp(u32 c) {
    if (c < 0x80) return c >= 'A' && c <= 'Z' ? c + 32 : c;
    if (c >= 0xC0 && c < 0x180 && BASE[c - 0xC0] != ' ') return (u32)BASE[c - 0xC0];
    c = cp_lower(c);
    switch (c) {
    case 0x451: return 0x435;                           // ё
    case 0x386: case 0x3AC: return 0x3B1;               // Greek with tonos
    case 0x388: case 0x3AD: return 0x3B5;
    case 0x389: case 0x3AE: return 0x3B7;
    case 0x38A: case 0x3AF: case 0x3CA: case 0x390: return 0x3B9;
    case 0x38C: case 0x3CC: return 0x3BF;
    case 0x38E: case 0x3CD: case 0x3CB: case 0x3B0: return 0x3C5;
    case 0x38F: case 0x3CE: return 0x3C9;
    case 0x3C2: return 0x3C3;                           // final sigma
    default: return c;
    }
}
static bool word_cp(u32 c) {
    if (c < 0x80) return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
    if (c < 0xC0) return c == 0xAA || c == 0xB5 || c == 0xBA;
    if (c == 0xD7 || c == 0xF7 || c == 0xFFFD || c == 0x10FB) return false;
    return !(c >= 0x2000 && c < 0x2070) && !(c >= 0x20A0 && c < 0x20D0) && !(c >= 0x3000 && c < 0x3040) && !(c >= 0xFE00 && c < 0xFE10) && !cp_is_space(c);
}
static bool ignored_cp(u32 c) { return c == 0xAD || (c >= 0x300 && c < 0x370) || (c >= 0x200B && c <= 0x200D) || c == 0x2060 || c == 0xFEFF; }
// Written without spaces: every character is a word
static bool single_cp(u32 c) { return (c >= 0x2E80 && c < 0xA000) || (c >= 0xF900 && c < 0xFB00) || (c >= 0x1F000 && c < 0x1FB00) || (c >= 0x20000 && c < 0x40000); }

int fold_word(const char **sp, const char *end, char out[64]) {
    const char *s = *sp;
    int n = 0;
    while (s < end) {
        u8 b = (u8)*s;
        if (b < 0x80) { // most of the text there is
            s++;
            char l = (char)(b >= 'A' && b <= 'Z' ? b + 32 : b);
            if ((l >= 'a' && l <= 'z') || (l >= '0' && l <= '9')) { if (n <= 58) out[n++] = l; }
            else if (n) break;
            continue;
        }
        const char *at = s;
        u32 c = utf8_next(&s, end);
        if (ignored_cp(c)) continue;
        if (!word_cp(c)) { if (n) break; continue; }
        if (single_cp(c)) {
            if (n) s = at; else n = utf8_put(out, c);
            break;
        }
        const char *two = fold2(c);
        if (n > 58) continue; // the rest of a very long word does not count
        if (two) { out[n++] = two[0]; out[n++] = two[1]; }
        else n += utf8_put(out + n, fold_cp(c));
    }
    *sp = s;
    out[n] = 0;
    return n;
}

// ── The text of an email, field by field ────────────────────────
enum { IN_FROM = 1, IN_TO = 2, IN_CC = 4, IN_SUBJECT = 8, IN_BODY = 16, IN_FILE = 32, IN_ALL = 63 };
typedef bool (*TextFn)(int field, const char *s, size_t n, void *user); // true: stop

static void strip_html(const char *h, Buf *out) {
    const char *end = h + strlen(h);
    while (h < end) {
        if (*h == '<') {
            bool skip = str_istarts(h, "<style") || str_istarts(h, "<script") || str_istarts(h, "<title");
            const char *close = skip ? (h[2] == 't' || h[2] == 'T' ? "</style" : h[2] == 'c' || h[2] == 'C' ? "</script" : "</title") : NULL;
            if (!strncmp(h, "<!--", 4)) { const char *e = strstr(h + 4, "-->"); h = e ? e + 3 : end; continue; }
            if (close) { while (h < end && !str_istarts(h, close)) h++; }
            // Tags inside a word do not split it: <b>n</b>ew
            const char *t = h + 1 + (h[1] == '/');
            bool inl = false;
            static const char *const INLINE[] = {"b>", "i>", "u>", "em", "strong", "span", "a ", "a>", "font", "b ", "i ", "wbr"};
            for (int i = 0; i < COUNT(INLINE); i++) inl |= str_istarts(t, INLINE[i]);
            while (h < end && *h != '>') h++;
            h += h < end;
            if (!inl) buf_ch(out, ' ');
        } else if (*h == '&') {
            static const struct { const char *name; u32 cp; } ENT[] = {{"&amp;", '&'}, {"&nbsp;", ' '}, {"&lt;", '<'}, {"&gt;", '>'}, {"&quot;", '"'}, {"&shy;", 0xAD},
                {"&auml;", 0xE4}, {"&ouml;", 0xF6}, {"&uuml;", 0xFC}, {"&szlig;", 0xDF}, {"&eacute;", 0xE9}, {"&egrave;", 0xE8}, {"&agrave;", 0xE0}, {"&ccedil;", 0xE7}};
            u32 cp = 0;
            size_t used = 1;
            for (int i = 0; i < COUNT(ENT) && !cp; i++) if (str_istarts(h, ENT[i].name)) { cp = ENT[i].cp; used = strlen(ENT[i].name); }
            if (h[1] == '#') {
                char *e;
                bool hex = h[2] == 'x' || h[2] == 'X';
                unsigned long v = strtoul(h + 2 + hex, &e, hex ? 16 : 10);
                if (e > h + 2 + hex) { cp = v > 0x10FFFF || !v ? ' ' : (u32)v; used = (size_t)(e - h) + (*e == ';'); }
            }
            buf_utf8(out, cp ? cp : ' ');
            h += used;
        } else {
            const char *s = h;
            while (h < end && *h != '<' && *h != '&') h++;
            buf_add(out, s, (size_t)(h - s));
        }
    }
}
static bool addrs_text(const Addrs *a, int field, TextFn fn, void *user) {
    for (int i = 0; i < a->n; i++) {
        const char *name = a->v[i].name, *email = a->v[i].email, *known = email ? person_name(email, name) : NULL;
        if (name && *name && fn(field, name, strlen(name), user)) return true;
        if (email && fn(field, email, strlen(email), user)) return true;
        if (known && !str_eq(known, name) && !str_eq(known, email) && fn(field, known, strlen(known), user)) return true;
    }
    return false;
}
// The words of a very long text, folded, a blank before each: to find some that stand in a row it is read with every letter typed, and a letter of 1 MB is slow to take apart.
// Made when the letter comes into the index, and kept as long as its text: with it that takes twice the room
enum { LONG_TEXT = 1 << 15 };
typedef struct { int id; u64 key; char *words; size_t n; } Folded;
static struct { Vec(Folded) v; Dict at; } folded; // at: place + 1, by letter
static void folded_drop(int i) {
    dict_set(&folded.at, dict_of(folded.v.v[i].id), 0);
    free(folded.v.v[i].words);
    folded.v.v[i] = folded.v.v[--folded.v.n];
    if (i < folded.v.n) dict_set(&folded.at, dict_of(folded.v.v[i].id), i + 1);
}
static const Folded *folded_of(const Email *e) { // NULL: it is not that long
    const char *text = e->text ? e->text : e->html;
    const bool html = !e->text;
    const size_t n = text ? strlen(text) : 0;
    const int at = dict_get(&folded.at, dict_of(e->id));
    const u64 key = n < LONG_TEXT ? 0 : hash_bytes(text, n, 11 + html);
    if (at && folded.v.v[at - 1].key == key) return &folded.v.v[at - 1];
    if (at) folded_drop(at - 1);
    if (n < LONG_TEXT) return NULL;
    for (int i = folded.v.n; i-- > 0;) if (!email_live(folded.v.v[i].id)) folded_drop(i);
    Buf plain = {0}, b = {0};
    if (html) strip_html(text, &plain);
    words_folded(html ? plain.p ? plain.p : "" : text, &b);
    buf_ch(&b, ' '); // behind the last one, too
    buf_free(&plain);
    vec_push(&folded.v, ((Folded){e->id, key, xrealloc(b.p, b.n + 1), b.n}));
    dict_set(&folded.at, dict_of(e->id), folded.v.n);
    return &folded.v.v[folded.v.n - 1];
}
static bool email_text(const Email *e, int mask, TextFn fn, void *user) {
    if (mask & IN_FROM && addrs_text(&e->from, IN_FROM, fn, user)) return true;
    if (mask & IN_TO && addrs_text(&e->to, IN_TO, fn, user)) return true;
    if (mask & IN_CC && (addrs_text(&e->cc, IN_CC, fn, user) || addrs_text(&e->bcc, IN_CC, fn, user))) return true;
    if (mask & IN_SUBJECT && e->subject && fn(IN_SUBJECT, e->subject, strlen(e->subject), user)) return true;
    if (mask & IN_FILE) for (int i = 0; i < e->files.n; i++)
        if (e->files.v[i].name && !e->files.v[i].inline_ && fn(IN_FILE, e->files.v[i].name, strlen(e->files.v[i].name), user)) return true;
    if (!(mask & IN_BODY)) return false;
    if (e->preview && fn(IN_BODY, e->preview, strlen(e->preview), user)) return true;
    if (e->text) return fn(IN_BODY, e->text, strlen(e->text), user);
    if (!e->html) return false;
    Buf b = {0};
    strip_html(e->html, &b);
    bool stop = b.n && fn(IN_BODY, b.p, b.n, user);
    buf_free(&b);
    return stop;
}

// ── The index ───────────────────────────────────────────────────
// A letter whose text is another one now gets a new number in here, and the old one means nobody: its postings are passed over, and swept out when they are many. So the index is always right,
// and no letter has to be read again to find out
typedef struct { const char *s; int len; u32 *v; int n, cap; } Term; // postings: number << 6 | fields
typedef struct { int id, posts; } Numbered;
static struct {
    Arena names;
    Vec(Term) terms;
    Dict by_word;
    int *sorted; int n_sorted;  // term ids by text; those from n_sorted on are not in it yet
    struct { u64 head, body; int number; } *done; int cap_done; // by email; number 0: not in it yet
    Vec(Numbered) of;                   // by number
    i64 posts, dead;                    // all postings, and those of numbers that mean nobody
    int sweep;                          // the next term to be swept, 0: none
    Ints wait; int next, timer;
    size_t read;                        // so many bytes of letters were gone through since search_some began, whatever came of them
    bool asked;                         // a search waits for the rest
} ix;

static void post(const char *w, int len, int number, int field) {
    u64 h = hash_bytes(w, (size_t)len, 7);
    if (!h) h = 1;
    int t = dict_get(&ix.by_word, h);
    if (!t) {
        if (!ix.terms.n) vec_push(&ix.terms, (Term){0});
        t = ix.terms.n;
        Term fresh = {arena_strndup(&ix.names, w, (size_t)len), len, NULL, 0, 0};
        vec_push(&ix.terms, fresh);
        dict_set(&ix.by_word, h, t);
    }
    Term *T = &ix.terms.v[t];
    if (T->n && T->v[T->n - 1] >> 6 == (u32)number) { T->v[T->n - 1] |= (u32)field; return; }
    if (T->n == T->cap) { T->cap = T->cap ? T->cap * 2 : 2; T->v = xrealloc(T->v, (size_t)T->cap * sizeof *T->v); }
    T->v[T->n++] = (u32)number << 6 | (u32)field;
    ix.posts++, ix.of.v[number].posts++;
}
static bool index_text(int field, const char *s, size_t n, void *user) {
    char w[64];
    const char *end = s + n;
    int len;
    while ((len = fold_word(&s, end, w))) post(w, len, *(int *)user, field);
    return false;
}
static u64 hash_addrs(const Addrs *a, u64 h) {
    for (int i = 0; i < a->n; i++) h = h * 31 + hash_str(a->v[i].name) + 7 * hash_str(a->v[i].email);
    return h;
}
int search_numbers = (1 << 26) - 1; // so many letters, or versions of one, have a number in the postings. A test sets fewer
static void index_empty(void) {
    for (int i = 0; i < ix.terms.n; i++) free(ix.terms.v[i].v);
    vec_free(&ix.terms); vec_free(&ix.wait); vec_free(&ix.of);
    arena_free(&ix.names); dict_free(&ix.by_word);
    free(ix.sorted); free(ix.done);
    ix.sorted = NULL, ix.n_sorted = 0, ix.done = NULL, ix.cap_done = 0, ix.posts = ix.dead = 0, ix.sweep = ix.next = 0;
}
static size_t addrs_size(const Addrs *a) { // as addrs_text reads them, and so with the name that stands in the contacts
    size_t n = 0;
    for (int i = 0; i < a->n; i++) {
        const char *name = a->v[i].name, *email = a->v[i].email, *known = email ? person_name(email, name) : NULL;
        n += (name ? strlen(name) : 0) + (email ? strlen(email) : 0) + (known && known != name && known != email ? strlen(known) : 0);
    }
    return n;
}
static size_t letter_size(const Email *e) { // all that is read of it for the index
    #define LEN(s) ((s) ? strlen(s) : 0)
    size_t n = addrs_size(&e->from) + addrs_size(&e->to) + addrs_size(&e->cc) + addrs_size(&e->bcc) + LEN(e->subject) + LEN(e->preview) + (e->text ? strlen(e->text) : LEN(e->html));
    for (int i = 0; i < e->files.n; i++) n += LEN(e->files.v[i].name);
    #undef LEN
    return n;
}
static void index_one(int id) {
    Email *e = m.em[id];
    if (!e || !email_live(id)) return;
    ix.read += letter_size(e);
    if (id >= ix.cap_done) {
        int cap = MAX(ix.cap_done * 2, m.cap_em);
        ix.done = xrealloc(ix.done, (size_t)cap * sizeof *ix.done);
        memset(ix.done + ix.cap_done, 0, (size_t)(cap - ix.cap_done) * sizeof *ix.done);
        ix.cap_done = cap;
    }
    u64 head = hash_addrs(&e->bcc, hash_addrs(&e->cc, hash_addrs(&e->to, hash_addrs(&e->from, hash_str(e->subject)))));
    head = head * 31 + hash_str(e->preview);
    u64 body = e->text ? hash_str(e->text) : e->html ? hash_str(e->html) : 0;
    for (int i = 0; i < e->files.n; i++) body = body * 31 + hash_str(e->files.v[i].name);
    int number = ix.done[id].number;
    if (number && ix.done[id].head == head && ix.done[id].body == body) return;
    if (number && (ix.done[id].head != head || ix.done[id].body)) { // some of its words may be gone. Else its text has only come now
        ix.dead += ix.of.v[number].posts;
        ix.of.v[number].id = 0;
        number = 0;
        if (!ix.sweep && ix.dead > 1 << 16 && ix.dead > ix.posts / 2) ix.sweep = 1;
    }
    if (!number) {
        if (ix.of.n >= search_numbers) { // no number is left, after 67 million changes: all are read anew, as after the start
            index_empty();
            for (int i = 1; i < m.n_em; i++) if (email_live(i)) vec_push(&ix.wait, i);
            return;
        }
        if (!ix.of.n) vec_push(&ix.of, ((Numbered){0}));
        number = ix.of.n;
        vec_push(&ix.of, ((Numbered){id, 0}));
    }
    ix.done[id] = (typeof(*ix.done)){head, body, number};
    const Folded *f = folded_of(e);
    email_text(e, f ? IN_ALL & ~IN_BODY : IN_ALL, index_text, &number);
    if (f && e->preview) index_text(IN_BODY, e->preview, strlen(e->preview), &number);
    for (const char *s = f ? f->words : NULL, *end = f ? s + f->n - 1 : NULL; s < end;) { // its words stand there already
        const char *next = memchr(s + 1, ' ', (size_t)(end + 1 - s - 1));
        post(s + 1, (int)(next - s - 1), number, IN_BODY);
        s = next;
    }
    lists_text(id, false);
}
static void sweep_some(double until) { // the postings of nobody go, term by term
    while (ix.sweep && now_s() < until)
        for (int k = 0; k < 64 && ix.sweep; k++) {
            Term *T = &ix.terms.v[ix.sweep];
            int n = 0;
            for (int i = 0; i < T->n; i++) if (ix.of.v[T->v[i] >> 6].id) T->v[n++] = T->v[i]; else ix.of.v[T->v[i] >> 6].posts--, ix.dead--, ix.posts--;
            T->n = n;
            if (++ix.sweep >= ix.terms.n) ix.sweep = 0;
        }
}
void search_finish(void) {
    while (ix.next < ix.wait.n) index_one(ix.wait.v[ix.next++]);
    vec_free(&ix.wait);
    ix.next = 0;
    if (ix.asked) ix.asked = false, touch(CH_SEARCH | CH_EMAILS);
}
bool search_behind(void) { return ix.next < ix.wait.n; }
static void index_some(void *user);
// Somebody types while very many letters have only just come, or the program with 100,000 of them has only just started: a piece now, and the rest quickly beside the window.
// By bytes and not by the clock, so that the same letters are found the same way everywhere. False: not all are in it yet
static bool search_some(void) {
    enum { AT_ONCE = 1 << 20, EACH = 256 };
    size_t each = 0;
    for (ix.read = 0; ix.next < ix.wait.n && ix.read + each < AT_ONCE; each += EACH) index_one(ix.wait.v[ix.next++]);
    if (!search_behind()) { search_finish(); return true; }
    ix.asked = true;
    if (ix.timer) loop_cancel(ix.timer);
    ix.timer = loop_timer(0.001, index_some, NULL);
    return false;
}
static void index_some(void *user) { // a few milliseconds at a time
    (void)user;
    ix.timer = 0;
    double until = now_s() + (ix.asked ? 0.012 : 0.004);
    while (ix.next < ix.wait.n && now_s() < until) index_one(ix.wait.v[ix.next++]);
    if (ix.next >= ix.wait.n) search_finish(), sweep_some(until);
    if (ix.next < ix.wait.n || ix.sweep) ix.timer = loop_timer(ix.asked ? 0.001 : 0.01, index_some, NULL);
}
void search_index(Email *e) {
    lists_text(e->id, true);
    vec_push(&ix.wait, e->id);
    if (!ix.timer) ix.timer = loop_timer(0.2, index_some, NULL);
}
void search_reset(void) {
    if (ix.timer) loop_cancel(ix.timer);
    index_empty();
    while (folded.v.n) folded_drop(folded.v.n - 1);
    vec_free(&folded.v), dict_free(&folded.at);
    memset(&ix, 0, sizeof ix);
}
static int term_cmp(const void *a, const void *b) { return strcmp(ix.terms.v[*(const int *)a].s, ix.terms.v[*(const int *)b].s); }
static void sort_terms(void) {
    int n = ix.terms.n - 1, tail = n - ix.n_sorted;
    if (tail <= 0) return;
    int *t = xmalloc((size_t)tail * sizeof *t), *all = xmalloc((size_t)n * sizeof *all);
    for (int i = 0; i < tail; i++) t[i] = ix.n_sorted + 1 + i; // ids are given in order, so the tail is the newest
    qsort(t, (size_t)tail, sizeof *t, term_cmp);
    for (int a = 0, b = 0, o = 0; o < n; o++) all[o] = b >= tail || (a < ix.n_sorted && term_cmp(&ix.sorted[a], &t[b]) <= 0) ? ix.sorted[a++] : t[b++];
    free(t); free(ix.sorted);
    ix.sorted = all;
    ix.n_sorted = n;
}
// Calls fn for every term that starts with w (or is w)
static void each_term(const char *w, bool whole, void (*fn)(const Term *t, void *user), void *user) {
    size_t len = strlen(w);
    sort_terms();
    int lo = 0, hi = ix.n_sorted;
    while (lo < hi) { int mid = (lo + hi) / 2; if (strcmp(ix.terms.v[ix.sorted[mid]].s, w) < 0) lo = mid + 1; else hi = mid; }
    for (; lo < ix.n_sorted; lo++) {
        const Term *t = &ix.terms.v[ix.sorted[lo]];
        if (strncmp(t->s, w, len) || (whole && t->len != (int)len)) break;
        fn(t, user);
    }
}

// ── The query ───────────────────────────────────────────────────
typedef enum { S_ALL, S_AND, S_OR, S_NOT, S_WORDS, S_FLAG, S_UNFLAG, S_MINE, S_TO_ME, S_BOX, S_ROLE, S_LABEL, S_SINCE, S_UNTIL, S_LARGER, S_SMALLER, S_FILE_TYPE, S_SNOOZED } SType;
struct SNode {
    SType type;
    SNode **kid; int n_kid;
    int fields;
    char (*word)[64]; int n_word; bool last_whole, first_free;
    Ints ids;
    u32 flag;
    i64 num;
    bool hidden;
};
typedef struct { const char *p, *end; int depth; bool hidden; } Parse;

static SNode *node(SType t) { SNode *s = xcalloc(1, sizeof *s); s->type = t; return s; }
static void add_kid(SNode *s, SNode *k) { s->kid = xrealloc(s->kid, (size_t)(s->n_kid + 1) * sizeof *s->kid); s->kid[s->n_kid++] = k; }
void search_free(SNode *s) {
    if (!s) return;
    for (int i = 0; i < s->n_kid; i++) search_free(s->kid[i]);
    vec_free(&s->ids);
    free(s->kid); free(s->word); free(s);
}
static SNode *words(const char *s, size_t n, int fields, bool whole) {
    SNode *w = node(S_WORDS);
    const char *end = s + n;
    char t[64];
    while (w->n_word < 32 && fold_word(&s, end, t)) {
        w->word = xrealloc(w->word, (size_t)(w->n_word + 1) * sizeof *w->word);
        memcpy(w->word[w->n_word++], t, sizeof t);
    }
    w->fields = fields;
    w->last_whole = whole;
    if (!w->n_word) w->type = S_ALL; // nothing to look for yet
    return w;
}
static bool fold_starts(const char *s, const char *prefix, bool whole) { // word by word: "to-do" is "To do"
    char a[64], b[64];
    const char *se = s + strlen(s), *pe = prefix + strlen(prefix);
    for (;;) {
        int nb = fold_word(&prefix, pe, b), na = fold_word(&s, se, a);
        if (!nb) return !whole || !na;
        if (na < nb || memcmp(a, b, (size_t)nb)) return false;
        if (na > nb) return !whole && !fold_word(&prefix, pe, b);
    }
}
static const struct { const char *word; u32 flag; bool off; const char *help; } IS[] = {
    {"unread", F_SEEN, true, "Not read yet"}, {"read", F_SEEN, false, "Already read"}, {"starred", F_STAR, false, "With a star"}, {"flagged", F_STAR, false, NULL},
    {"unstarred", F_STAR, true, NULL}, {"pinned", F_PINNED, false, "Pinned to the top"}, {"answered", F_ANSWERED, false, "You have replied"},
    {"replied", F_ANSWERED, false, NULL}, {"unanswered", F_ANSWERED, true, "You have not replied"}, {"forwarded", F_FORWARDED, false, "You have forwarded it"},
    {"draft", F_DRAFT, false, "Not sent yet"}, {"muted", F_MUTED, false, "Muted conversations"}, {"important", F_IMPORTANT, false, "Marked as important"},
    {"signed", F_SIGNED, false, NULL}, {"encrypted", F_ENCRYPTED, false, NULL}, {"newsletter", F_BULK, false, "Newsletters and lists"},
    {"notification", F_NOTICE, false, "Sent by machines"}};
static const struct { const char *word; Role role; } PLACES[] = {
    {"inbox", ROLE_INBOX}, {"archive", ROLE_ARCHIVE}, {"sent", ROLE_SENT}, {"drafts", ROLE_DRAFTS}, {"trash", ROLE_TRASH}, {"bin", ROLE_TRASH}, {"spam", ROLE_JUNK},
    {"junk", ROLE_JUNK}, {"snoozed", ROLE_SNOOZED}, {"scheduled", ROLE_SCHEDULED}, {"templates", ROLE_TEMPLATES}};
static const struct { const char *name, *help; } OPS[] = {
    {"from:", "Who sent it"}, {"to:", "Who received it"}, {"cc:", "Who got a copy"}, {"subject:", "Words in the subject"}, {"has:", "attachment, pdf, image, invite"},
    {"is:", "unread, starred, answered"}, {"in:", "In a mailbox"}, {"label:", "With a label"}, {"before:", "A date, or 2w for two weeks ago"},
    {"after:", "A date, or 2w for two weeks ago"}, {"on:", "A date, today or yesterday"}, {"larger:", "For example 5M"}, {"smaller:", "For example 100K"},
    {"filename:", "Name of an attachment"}};

static SNode *operator(Parse *P, const char *op, const char *v) {
    if (!*v) return node(S_ALL);
    if (!strcmp(op, "from:")) return str_ieq(v, "me") ? node(S_MINE) : words(v, strlen(v), IN_FROM, false);
    if (!strcmp(op, "to:")) return str_ieq(v, "me") ? node(S_TO_ME) : words(v, strlen(v), IN_TO | IN_CC, false);
    if (!strcmp(op, "cc:")) return words(v, strlen(v), IN_CC, false);
    if (!strcmp(op, "subject:")) return words(v, strlen(v), IN_SUBJECT, false);
    if (!strcmp(op, "filename:")) return words(v, strlen(v), IN_FILE, false);
    SNode *s = node(S_ALL);
    if (!strcmp(op, "is:")) {
        if (str_ieq(v, "snoozed")) s->type = S_SNOOZED;
        for (int i = 0; i < COUNT(IS); i++) if (str_ieq(v, IS[i].word)) { s->type = IS[i].off ? S_UNFLAG : S_FLAG; s->flag = IS[i].flag; }
    } else if (!strcmp(op, "has:")) {
        if (str_ieq(v, "attachment") || str_ieq(v, "attachments") || str_ieq(v, "file")) { s->type = S_FLAG; s->flag = F_ATTACH; }
        else if (str_ieq(v, "invite") || str_ieq(v, "invitation")) { s->type = S_FLAG; s->flag = F_INVITE; }
        else if (str_ieq(v, "star")) { s->type = S_FLAG; s->flag = F_STAR; }
        else if (str_ieq(v, "label")) s->type = S_LABEL;
        else if (str_istarts("pdf", v) && strlen(v) == 3) { s->type = S_FILE_TYPE; s->num = 1; }
        else if (str_ieq(v, "image") || str_ieq(v, "picture") || str_ieq(v, "photo")) { s->type = S_FILE_TYPE; s->num = 2; }
        else if (str_ieq(v, "document")) { s->type = S_FILE_TYPE; s->num = 3; }
        else if (str_ieq(v, "spreadsheet")) { s->type = S_FILE_TYPE; s->num = 4; }
    } else if (!strcmp(op, "in:")) {
        if (str_ieq(v, "anywhere") || str_ieq(v, "all")) { P->hidden = true; return s; }
        for (int i = 0; i < COUNT(PLACES); i++) if (str_ieq(v, PLACES[i].word)) { s->type = S_ROLE; s->num = PLACES[i].role; }
        for (int pass = 0; s->type != S_ROLE && !s->ids.n && pass < 2; pass++)
            for (int i = 1; i < m.n_box; i++) if (m.box[i] && fold_starts(m.box[i]->name, v, !pass)) vec_push(&s->ids, i);
        if (s->type != S_ROLE) s->type = S_BOX;
        if (s->type == S_ROLE && ROLE_BIT(s->num) & HIDDEN_ROLES) P->hidden = true;
        for (int i = 0; i < s->ids.n; i++) P->hidden |= (ROLE_BIT(m.box[s->ids.v[i]]->role) & HIDDEN_ROLES) != 0;
    } else if (!strcmp(op, "label:")) {
        s->type = S_LABEL;
        for (int pass = 0; !s->ids.n && pass < 2; pass++)
            for (int i = 0; i < m.labels.n; i++) if (fold_starts(m.labels.v[i]->name, v, !pass)) vec_push(&s->ids, m.labels.v[i]->id);
        if (!s->ids.n) vec_push(&s->ids, -1);
    } else if (!strcmp(op, "larger:") || !strcmp(op, "smaller:")) {
        char *e;
        double k = strtod(v, &e);
        if (e == v || !(k >= 0) || k > 1e9) return s;
        int u = tolower((u8)*e);
        s->num = (i64)(k * (u == 'g' ? 1 << 30 : u == 'm' ? 1 << 20 : u == 'k' ? 1 << 10 : 1));
        s->type = op[0] == 'l' ? S_LARGER : S_SMALLER;
    } else {
        i64 from, to;
        if (!search_day(v, clock_now(), &from, &to)) return s;
        if (!strcmp(op, "after:")) { s->type = S_SINCE; s->num = from; }
        else if (!strcmp(op, "before:")) { s->type = S_UNTIL; s->num = from; }
        else {
            SNode *a = node(S_SINCE), *b = node(S_UNTIL);
            a->num = from; b->num = to;
            s->type = S_AND;
            add_kid(s, a); add_kid(s, b);
        }
    }
    return s;
}
static void spaces(Parse *P) { while (P->p < P->end && (*P->p == ' ' || *P->p == '\t' || *P->p == '\n')) P->p++; }
static bool take_word(Parse *P, const char *w) {
    size_t n = strlen(w);
    if ((size_t)(P->end - P->p) < n || memcmp(P->p, w, n) || (P->p + n < P->end && P->p[n] != ' ' && P->p[n] != '(')) return false;
    P->p += n;
    return true;
}
static SNode *parse_and(Parse *P);
static SNode *parse_term(Parse *P) {
    spaces(P);
    while (take_word(P, "OR")) spaces(P); // nothing on its left
    if (P->p >= P->end || *P->p == ')') return NULL;
    if (P->depth > 40) { P->p = P->end; return NULL; }
    if ((*P->p == '-' && P->p + 1 < P->end && P->p[1] != ' ') || take_word(P, "NOT")) {
        if (*P->p == '-') P->p++;
        P->depth++;
        SNode *k = parse_term(P);
        P->depth--;
        if (!k) return NULL;
        if (k->type == S_ALL) return k; // "-" and "-from:" say nothing yet
        SNode *s = node(S_NOT);
        add_kid(s, k);
        return s;
    }
    if (*P->p == '(') {
        P->p++;
        P->depth++;
        SNode *s = parse_and(P);
        P->depth--;
        spaces(P);
        if (P->p < P->end && *P->p == ')') P->p++;
        return s;
    }
    const char *op = NULL;
    for (int i = 0; i < COUNT(OPS) && !op; i++) if (str_istarts(P->p, OPS[i].name)) op = OPS[i].name;
    if (op) P->p += strlen(op);
    bool quoted = P->p < P->end && *P->p == '"';
    const char *s = P->p += quoted;
    while (P->p < P->end && (quoted ? *P->p != '"' : *P->p != ' ' && *P->p != ')')) P->p++;
    size_t n = (size_t)(P->p - s);
    bool closed = quoted && P->p < P->end;
    if (closed) P->p++;
    if (!op) return words(s, n, IN_ALL, closed);
    char *v = xstrndup(s, n);
    SNode *r = operator(P, op, v);
    if (r->type == S_WORDS && closed) r->last_whole = true;
    free(v);
    return r;
}
static SNode *parse_or(Parse *P) { // binds closer than standing side by side: a OR b c is (a OR b) and c
    SNode *s = parse_term(P);
    for (;;) {
        spaces(P);
        if (!s || !take_word(P, "OR")) return s;
        SNode *k = parse_term(P);
        if (!k) return s;
        if (s->type != S_OR) { SNode *o = node(S_OR); add_kid(o, s); s = o; }
        add_kid(s, k);
    }
}
static SNode *parse_and(Parse *P) {
    SNode *s = node(S_AND);
    for (;;) {
        const char *at = P->p;
        SNode *k = parse_or(P);
        if (k) add_kid(s, k);
        else if (P->p == at || P->p >= P->end || *P->p == ')') return s;
    }
}
SNode *search_parse(const char *q) {
    if (!q) return NULL;
    Parse P = {.p = q, .end = q + strnlen(q, 4096)};
    SNode *s = node(S_AND);
    while (P.p < P.end) {
        SNode *k = parse_and(&P);
        if (k->n_kid) add_kid(s, k); else search_free(k);
        if (P.p < P.end) P.p++; // a ")" too many
    }
    if (!s->n_kid) { search_free(s); return NULL; }
    s->hidden = P.hidden;
    return s;
}
bool search_hidden_too(const SNode *s) { return s && s->hidden; }

// ── One email against the query ─────────────────────────────────
typedef struct { const SNode *s; } Look;
static bool look_long(const SNode *q, const Folded *t) { // in the body only the alphabet that was typed counts
    Buf b = {0};
    for (int k = 0; k < q->n_word; k++) buf_ch(&b, ' '), buf_str(&b, q->word[k]);
    if (q->last_whole) buf_ch(&b, ' ');
    const bool is = memmem(t->words, t->n, b.p, b.n) != NULL;
    buf_free(&b);
    return is;
}
static bool look_text(int field, const char *s, size_t n, void *user);
static bool email_says(const Email *e, const SNode *s, int fields) { // these words stand in it, in a row, in one of these fields
    const Folded *t = fields & IN_BODY ? folded_of(e) : NULL;
    if (!t) return email_text(e, fields, look_text, &(Look){s});
    return email_text(e, fields & ~IN_BODY, look_text, &(Look){s}) || (e->preview && look_text(IN_BODY, e->preview, strlen(e->preview), &(Look){s})) || look_long(s, t);
}
enum { IN_NAMES = IN_FROM | IN_TO | IN_CC }; // people are found in either alphabet, see word_spelt
static bool same_word(const char *w, const char *want, bool whole, int field) {
    if (whole ? !strcmp(w, want) : !strncmp(w, want, strlen(want))) return true;
    return field & IN_NAMES && want[1] && word_spelt(w, want, whole);
}
static bool look_text(int field, const char *s, size_t n, void *user) {
    const SNode *q = ((Look *)user)->s;
    const char *end = s + n;
    char w[64];
    // Try to match the words in a row from every word on
    for (;;) {
        const char *at = s;
        int len = fold_word(&s, end, w);
        if (!len) return false;
        const char *next = s;
        if (w[0] != q->word[0][0] && !(field & IN_NAMES)) continue;
        s = at;
        int k = 0;
        for (; k < q->n_word; k++) {
            len = fold_word(&s, end, w);
            if (!len || !same_word(w, q->word[k], k < q->n_word - 1 || q->last_whole, field)) break;
        }
        if (k == q->n_word) return true;
        s = next;
    }
}
static bool file_is(const Attachment *f, i64 kind) {
    const char *t = f->type ? f->type : "", *n = f->name ? f->name : "";
    if (f->inline_ && kind != 2) return false;
    switch (kind) {
    case 1: return str_ieq(t, "application/pdf") || str_ends(n, ".pdf");
    case 2: return str_istarts(t, "image/") && !f->inline_;
    case 3: return str_ifind(t, "word") || str_ifind(t, "opendocument.text") || str_ends(n, ".docx") || str_ends(n, ".odt") || str_ends(n, ".pdf");
    default: return str_ifind(t, "sheet") || str_ifind(t, "excel") || str_ends(n, ".xlsx") || str_ends(n, ".ods") || str_ends(n, ".csv");
    }
}
static bool says(const SNode *s, int id) { // everything but words and the logic
    const Hot *h = &m.hot[id];
    const Email *e = m.em[id];
    switch (s->type) {
    case S_FLAG: return h->flags & s->flag;
    case S_UNFLAG: return !(h->flags & s->flag);
    case S_MINE: return h->bits & H_MINE;
    case S_TO_ME: return h->bits & H_TO_ME;
    case S_ROLE: return h->roles & ROLE_BIT(s->num);
    case S_BOX: for (int i = 0; i < s->ids.n; i++) if (email_in(e, s->ids.v[i])) return true; return false;
    case S_LABEL:
        if (!s->ids.n) return e->labels.n > 0;
        for (int i = 0; i < s->ids.n; i++) if (ints_has(e->labels.v, e->labels.n, s->ids.v[i])) return true;
        return false;
    case S_SINCE: return e->date >= s->num;
    case S_UNTIL: return e->date < s->num;
    case S_LARGER: return (i64)e->size > s->num;
    case S_SMALLER: return (i64)e->size < s->num;
    case S_SNOOZED: return e->snooze_until > clock_now();
    case S_FILE_TYPE: for (int i = 0; i < e->files.n; i++) if (file_is(&e->files.v[i], s->num)) return true; return false;
    default: return true;
    }
}
bool search_one(const SNode *s, int id) {
    switch (s->type) {
    case S_AND: for (int i = 0; i < s->n_kid; i++) if (!search_one(s->kid[i], id)) return false; return true;
    case S_OR: for (int i = 0; i < s->n_kid; i++) if (search_one(s->kid[i], id)) return true; return false;
    case S_NOT: return !search_one(s->kid[0], id);
    case S_WORDS: return email_says(m.em[id], s, s->fields);
    default: return says(s, id);
    }
}
bool text_here(const Email *e) { return m.demo || email_local(e) || e->body == BODY_READY || e->text || e->html; }
bool text_whole(const Email *e) { return text_here(e) && !e->cut; } // the server did not give all of a very long one: what we do not see there it may have seen
SearchIs search_is(const SNode *s, int id, bool blind) {
    const Email *e = m.em[id];
    switch (s->type) {
    case S_AND: case S_OR: {
        const SearchIs ends = s->type == S_AND ? IS_NOT : IS_SO;
        SearchIs all = s->type == S_AND ? IS_SO : IS_NOT;
        for (int i = 0; i < s->n_kid; i++) {
            const SearchIs k = search_is(s->kid[i], id, blind);
            if (k == ends) return k;
            if (k >= IS_ASK) all = MAX(all, k);
        }
        return all;
    }
    case S_NOT: { const SearchIs k = search_is(s->kid[0], id, blind); return k == IS_SO ? IS_NOT : k == IS_NOT ? IS_SO : k; }
    case S_WORDS:
        if (email_says(e, s, s->fields)) return IS_SO;
        if (!(s->fields & (IN_BODY | IN_FILE))) return IS_NOT;
        if (s->fields == IN_FILE) return text_here(e) || !(e->flags & F_ATTACH) ? IS_NOT : IS_LOOK;
        if (s->n_word > 1) return text_whole(e) ? IS_NOT : text_here(e) ? IS_ASK : IS_LOOK;
        return text_whole(e) && !blind && !(e->flags & F_ATTACH) ? IS_NOT : IS_ASK; // servers read the files as well. blind: one that was shown does not go away by being opened
    case S_FILE_TYPE: return says(s, id) ? IS_SO : text_here(e) || !(e->flags & F_ATTACH) ? IS_NOT : IS_LOOK;
    case S_FLAG: return says(s, id) ? IS_SO : s->flag & (F_BULK | F_NOTICE) && !text_here(e) ? IS_ASK : IS_NOT; // the headers may say it
    default: return says(s, id) ? IS_SO : IS_NOT;
    }
}
int search_kinds(const SNode *s) {
    if (!s) return 0;
    int k = s->type == S_NOT ? SEARCH_NEGATES : s->type == S_FILE_TYPE || (s->type == S_WORDS && (s->fields == IN_FILE || (s->fields == IN_ALL && s->n_word > 1))) ? SEARCH_WIDE : 0;
    if (s->type == S_FILE_TYPE || (s->type == S_WORDS && s->fields & (IN_BODY | IN_FILE))) k |= SEARCH_TEXT;
    for (int i = 0; i < s->n_kid; i++) k |= search_kinds(s->kid[i]);
    return k;
}

// ── All emails against the query ────────────────────────────────
typedef struct { u64 *b; u32 fields; u8 *in; } Fill; // in: by letter the fields, or NULL
static void fill_term(const Term *t, void *user) {
    Fill *f = user;
    for (int i = 0; i < t->n; i++) {
        if (!(t->v[i] & f->fields)) continue;
        const int id = ix.of.v[t->v[i] >> 6].id; // 0, nobody, is no letter's
        f->b[id >> 6] |= 1ull << (id & 63);
        if (f->in) f->in[id] |= (u8)(t->v[i] & f->fields);
    }
}
typedef struct { Fill f; const char *typed; bool whole; } Other;
static void fill_other(const Term *t, void *user) {
    Other *o = user;
    if (word_spelt(t->s, o->typed, o->whole)) fill_term(t, &o->f);
}
static void fill_names(const char *typed, bool whole, Fill f) { // names in the other alphabet: only words that begin with a fitting letter are looked at
    Other o = {{f.b, f.fields & IN_NAMES, f.in}, typed, whole};
    if (!o.f.fields || !typed[1]) return;
    char one[4] = "";
    if ((u8)typed[0] < 0x80) for (int i = 0x90; i <= 0xB0; i++) { snprintf(one, sizeof one, "\xE1\x83%c", i); if (word_spelt(one, (char[]){typed[0], 0}, false)) each_term(one, false, fill_other, &o); }
    else for (one[0] = 'a'; one[0] <= 'z'; one[0]++) {
        const char first[4] = {typed[0], typed[1], typed[2], 0};
        if (word_spelt(first, one, false)) each_term(one, false, fill_other, &o);
    }
}
static void run(const SNode *s, u64 *out, int w) {
    memset(out, 0, (size_t)w * sizeof *out);
    if (s->type == S_AND || s->type == S_OR || s->type == S_NOT) {
        u64 *t = xmalloc((size_t)w * sizeof *t);
        if (s->type == S_AND) memset(out, 0xFF, (size_t)w * sizeof *out);
        for (int k = 0; k < s->n_kid; k++) {
            run(s->kid[k], t, w);
            for (int i = 0; i < w; i++) out[i] = s->type == S_AND ? out[i] & t[i] : s->type == S_OR ? out[i] | t[i] : ~t[i];
        }
        free(t);
        return;
    }
    if (s->type == S_ALL) { memset(out, 0xFF, (size_t)w * sizeof *out); return; }
    if (s->type != S_WORDS) {
        for (int i = 1; i < m.n_em; i++) if (m.hot[i].bits & H_LIVE && says(s, i)) out[i >> 6] |= 1ull << (i & 63);
        return;
    }
    u64 *t = xmalloc((size_t)w * sizeof *t);
    // Whether several stand in a row the letter itself has to say, and only in the fields in which it has all of them: "winter paper" may be asked of 50,000
    const bool row = s->n_word > 1;
    const size_t n = row ? (size_t)w * 64 : 0;
    u8 *in = row ? xmalloc(n) : NULL, *all = row ? xmalloc(n) : NULL;
    if (row) memset(all, 0xFF, n);
    for (int k = 0; k < s->n_word; k++) {
        Fill f = {k ? t : out, (u32)s->fields, in};
        memset(f.b, 0, (size_t)w * sizeof *t);
        if (row) memset(in, 0, n);
        each_term(s->word[k], k < s->n_word - 1 || s->last_whole, fill_term, &f);
        fill_names(s->word[k], k < s->n_word - 1 || s->last_whole, f);
        for (int i = 0; k && i < w; i++) out[i] &= t[i];
        for (size_t i = 0; i < n; i++) all[i] &= in[i];
    }
    free(t);
    for (int i = 0; i < w; i++)
        for (u64 b = out[i]; b; b &= b - 1) {
            int id = i * 64 + __builtin_ctzll(b);
            if (id >= m.n_em || !email_live(id) || (row && (!all[id] || !email_says(m.em[id], s, all[id])))) out[i] &= ~(b & -b);
        }
    free(in), free(all);
}
bool search_run(const SNode *s, u64 *bits) {
    const bool whole = search_some();
    run(s, bits, (m.n_em + 63) / 64);
    for (int i = ix.next; !whole && i < ix.wait.n; i++) bits[ix.wait.v[i] >> 6] &= ~(1ull << (ix.wait.v[i] & 63)); // nothing is known of them yet, and "not this word" would name them all
    return whole;
}

// ── Remembered and saved searches ───────────────────────────────
typedef struct { int id; char *name, *query; } Saved;
static Vec(Saved *) saved;
static Vec(char *) recent;
static int saved_last;

static Saved *saved_get(int id) { for (int i = 0; i < saved.n; i++) if (saved.v[i]->id == id) return saved.v[i]; return NULL; }
static void *ks_get(int id) { return saved_get(id); }
static void *ks_copy(const void *p) { const Saved *s = p; Saved *c = xmalloc(sizeof *c); *c = (Saved){s->id, xstrdup(s->name), xstrdup(s->query)}; return c; }
static void ks_free(void *p) { Saved *s = p; free(s->name); free(s->query); free(s); }
static void ks_put(int id, const void *from, const void *to) {
    int at = 0;
    while (at < saved.n && saved.v[at]->id < id) at++;
    bool have = at < saved.n && saved.v[at]->id == id;
    if (!have && from && to) return; // it was only to be changed, and is gone
    if (have) after_frame(ks_free, saved.v[at]);
    if (!to) { if (have) vec_del(&saved, at); }
    else {
        if (!have) { vec_push(&saved, NULL); memmove(saved.v + at + 1, saved.v + at, (size_t)(saved.n - 1 - at) * sizeof *saved.v); }
        saved.v[at] = ks_copy(to);
        saved.v[at]->id = id;
    }
    lists_drop_search();
    keep(KEEP_SAVED);
    touch(CH_BOXES | CH_SETTINGS);
}
const KindInfo kind_saved = {ks_get, ks_copy, ks_free, ks_put};
int search_save(const char *name, const char *q) {
    if (!q || !*q) return 0;
    Saved s = {++saved_last, xstrdup(name && *name ? name : q), xstrdup(q)};
    act_begin();
    change(K_SAVED, s.id, &s);
    act_end(tr("Saved the search %s"), s.name);
    free(s.name); free(s.query);
    return SMART_SAVED - s.id;
}
void search_unsave(int smart) {
    Saved *s = saved_get(SMART_SAVED - smart);
    if (!s) return;
    char *name = xstrdup(s->name);
    act_begin();
    change(K_SAVED, s->id, NULL);
    act_end(tr("Removed the search %s"), name);
    free(name);
}
void search_rename(int smart, const char *name) {
    const Saved *s = saved_get(SMART_SAVED - smart);
    if (!s || !name || !*name || str_eq(s->name, name)) return;
    Saved t = {s->id, xstrdup(name), s->query};
    act_begin();
    change(K_SAVED, t.id, &t);
    act_end(tr("Renamed the search to %s"), t.name);
    free(t.name);
}
int saved_count(void) { return saved.n; }
const char *saved_at(int i, const char **query, int *smart) {
    if (i < 0 || i >= saved.n) return NULL;
    if (query) *query = saved.v[i]->query;
    if (smart) *smart = SMART_SAVED - saved.v[i]->id;
    return saved.v[i]->name;
}
const char *saved_query(int smart) { Saved *s = saved_get(SMART_SAVED - smart); return s ? s->query : "in:nowhere"; }
void saved_save(JW *w) {
    jw_kint(w, "next", saved_last);
    jw_key(w, "searches");
    jw_arr(w);
    for (int i = 0; i < saved.n; i++) {
        jw_obj(w); jw_kint(w, "id", saved.v[i]->id); jw_kstr(w, "name", saved.v[i]->name); jw_kstr(w, "query", saved.v[i]->query); jw_end_obj(w);
    }
    jw_end_arr(w);
}
void saved_load(const Json *j) {
    for (const Json *s = json_get(j, "searches") ? json_get(j, "searches")->child : NULL; s; s = s->next) {
        int id = (int)json_int(s, "id", 0);
        bool there = false;
        for (int i = 0; i < saved.n; i++) there |= str_eq(saved.v[i]->query, json_str(s, "query"));
        if (there || !json_str(s, "query")) continue;
        if (id <= saved_last) id = saved_last + 1; // read late, or damaged
        Saved *n = xmalloc(sizeof *n);
        *n = (Saved){id, xstrdup(json_str(s, "name")), xstrdup(json_str(s, "query"))};
        vec_push(&saved, n);
        saved_last = id;
    }
    saved_last = MAX(saved_last, (int)json_int(j, "next", 0));
}
void search_remember(const char *q) {
    while (q && *q == ' ') q++;
    if (!q || !*q) return;
    char *c = xstrdup(q);
    for (size_t n = strlen(c); n && c[n - 1] == ' ';) c[--n] = 0;
    for (int i = recent.n; i-- > 0;) if (str_ieq(recent.v[i], c)) { after_frame(free, recent.v[i]); vec_del(&recent, i); }
    if (recent.n >= 30) { after_frame(free, recent.v[recent.n - 1]); recent.n--; }
    vec_push(&recent, NULL);
    memmove(recent.v + 1, recent.v, (size_t)(recent.n - 1) * sizeof *recent.v);
    recent.v[0] = c;
    keep(KEEP_RECENT);
}
void recent_save(JW *w) {
    jw_key(w, "recent");
    jw_arr(w);
    for (int i = 0; i < recent.n; i++) jw_str(w, recent.v[i]);
    jw_end_arr(w);
}
void recent_load(const Json *j) {
    for (const Json *s = json_get(j, "recent") ? json_get(j, "recent")->child : NULL; s && recent.n < 30; s = s->next)
        if (s->type == J_STR) { bool there = false; for (int i = 0; i < recent.n; i++) there |= str_ieq(recent.v[i], s->str); if (!there) vec_push(&recent, xstrdup(s->str)); }
}

// ── Suggestions ─────────────────────────────────────────────────
// Kinds 0 to 3 stand in for the word at the cursor, 4 and 5 for all that was typed
static Arena sug;
void searches_reset(void) {
    for (int i = 0; i < saved.n; i++) after_frame(ks_free, saved.v[i]);
    for (int i = 0; i < recent.n; i++) after_frame(free, recent.v[i]);
    vec_free(&saved); vec_free(&recent);
    saved_last = 0;
    arena_free(&sug);
}
typedef struct { Suggestion *v; int n, max; } Out;
static void offer(Out *o, const char *text, const char *detail, int kind, int id) {
    if (o->n >= o->max) return;
    for (int i = 0; i < o->n; i++) if (o->v[i].kind == kind && str_ieq(o->v[i].text, text)) return;
    o->v[o->n++] = (Suggestion){text, detail, kind, id};
}
static const char *quoted(const char *op, const char *v) { return arena_printf(&sug, strchr(v, ' ') ? "%s\"%s\"" : "%s%s", op, v); }
static bool any_word_starts(const char *s, const char *prefix) {
    char w[64];
    const char *end = s + strlen(s);
    while (*s) {
        if (fold_starts(s, prefix, false)) return true;
        if (!fold_word(&s, end, w)) return false;
    }
    return false;
}
static void offer_people(Out *o, const char *op, const char *prefix, int max) {
    Addr a[8];
    int n = people_match(prefix, a, MIN(max, COUNT(a)));
    for (int i = 0; i < n; i++) {
        const char *name = person_name(a[i].email, a[i].name);
        offer(o, quoted(op, arena_strndup(&sug, a[i].email, strlen(a[i].email))), arena_strndup(&sug, name, strlen(name)), 1, 0);
    }
}
static void offer_boxes(Out *o, const char *prefix, int max) {
    for (int i = 0; i < box_count() && max; i++) {
        Mailbox *b = box_at(i);
        if (!any_word_starts(b->name, prefix)) continue;
        Account *a = account_of(b->account);
        offer(o, quoted("in:", b->name), m.accounts.n > 1 && a ? a->name : tr("Mailbox"), 2, b->id);
        max--;
    }
}
static void offer_labels(Out *o, const char *prefix, int max) {
    for (int i = 0; i < m.labels.n && max; i++)
        if (any_word_starts(m.labels.v[i]->name, prefix)) { offer(o, quoted("label:", m.labels.v[i]->name), tr("Label"), 3, m.labels.v[i]->id); max--; }
}
typedef struct { const Term *best[3]; const char *typed; } Top;
static void top_term(const Term *t, void *user) {
    Top *p = user;
    if (t->n < 2 || !strcmp(t->s, p->typed)) return;
    for (int i = 0; i < 3; i++)
        if (!p->best[i] || t->n > p->best[i]->n) { memmove(p->best + i + 1, p->best + i, (size_t)(2 - i) * sizeof *p->best); p->best[i] = t; return; }
}
int mail_suggest(const char *input, int cursor, Suggestion *out, int max) {
    Out o = {out, 0, max};
    arena_reset(&sug);
    input = input ? input : "";
    int n = (int)strlen(input), a = cursor = CLAMP(cursor, 0, n);
    // The word at the cursor; a quotation counts as one
    bool in_quote = false;
    for (int i = 0, start = 0; i <= cursor; i++) {
        if (i == cursor || !input[i]) { a = start; break; }
        if (input[i] == '"') in_quote = !in_quote;
        else if (input[i] == ' ' && !in_quote) start = i + 1;
    }
    while (a < cursor && (input[a] == '-' || input[a] == '(')) a++;
    char *word = arena_strndup(&sug, input + a, (size_t)(cursor - a));
    bool blank = !*word;
    if (!input[strspn(input, " ")]) {
        for (int i = 0; i < recent.n && o.n < MAX(max - 3, max / 2); i++) offer(&o, recent.v[i], tr("Recent"), 4, 0);
        for (int i = 0; i < saved.n; i++) offer(&o, saved.v[i]->query, saved.v[i]->name, 5, SMART_SAVED - saved.v[i]->id);
        for (int i = 0; i < COUNT(OPS); i++) offer(&o, OPS[i].name, tr(OPS[i].help), 0, 0);
        return o.n;
    }
    if (blank) return 0;
    const char *op = NULL;
    for (int i = 0; i < COUNT(OPS); i++) if (str_istarts(word, OPS[i].name)) op = OPS[i].name;
    if (op) {
        const char *v = word + strlen(op);
        v += *v == '"';
        if (!strcmp(op, "from:") || !strcmp(op, "to:") || !strcmp(op, "cc:")) {
            if (*op != 'c' && str_istarts("me", v)) offer(&o, arena_printf(&sug, "%sme", op), tr("You"), 0, 0);
            offer_people(&o, op, v, max);
        } else if (!strcmp(op, "in:")) {
            offer_boxes(&o, v, max);
            if (str_istarts("anywhere", v)) offer(&o, "in:anywhere", tr("Trash and spam too"), 0, 0);
        } else if (!strcmp(op, "label:")) offer_labels(&o, v, max);
        else if (!strcmp(op, "is:")) {
            for (int i = 0; i < COUNT(IS); i++) if (IS[i].help && str_istarts(IS[i].word, v)) offer(&o, arena_printf(&sug, "is:%s", IS[i].word), tr(IS[i].help), 0, 0);
            if (str_istarts("snoozed", v)) offer(&o, "is:snoozed", tr("Comes back later"), 0, 0);
        } else if (!strcmp(op, "has:")) {
            static const struct { const char *word, *help; } HAS[] = {{"attachment", "Any file"}, {"pdf", "A PDF document"}, {"image", "A picture"}, {"document", "A text document"},
                                                 {"spreadsheet", "A table"}, {"invite", "An invitation"}, {"label", "Any label"}};
            for (int i = 0; i < COUNT(HAS); i++) if (str_istarts(HAS[i].word, v)) offer(&o, arena_printf(&sug, "has:%s", HAS[i].word), tr(HAS[i].help), 0, 0);
        } else if (!strcmp(op, "before:") || !strcmp(op, "after:") || !strcmp(op, "on:")) {
            static const struct { const char *word, *help; } WHEN[] = {{"today", "Today"}, {"yesterday", "Yesterday"}, {"7d", "A week ago"}, {"1m", "A month ago"}, {"1y", "A year ago"}};
            for (int i = 0; i < COUNT(WHEN); i++) if (str_istarts(WHEN[i].word, v)) offer(&o, arena_printf(&sug, "%s%s", op, WHEN[i].word), tr(WHEN[i].help), 0, 0);
        } else if (!strcmp(op, "larger:") || !strcmp(op, "smaller:")) {
            static const char *const SIZE[] = {"100K", "1M", "5M", "20M"};
            for (int i = 0; i < COUNT(SIZE); i++) if (str_istarts(SIZE[i], v)) offer(&o, arena_printf(&sug, "%s%s", op, SIZE[i]), "", 0, 0);
        }
        return o.n;
    }
    for (int i = 0, k = 0; i < recent.n && k < 2; i++) if (str_ifind(recent.v[i], input) == recent.v[i] && !str_eq(recent.v[i], input)) { offer(&o, recent.v[i], tr("Recent"), 4, 0); k++; }
    for (int i = 0; i < saved.n; i++) if (any_word_starts(saved.v[i]->name, input)) offer(&o, saved.v[i]->query, saved.v[i]->name, 5, SMART_SAVED - saved.v[i]->id);
    offer_people(&o, "from:", word, 4);
    for (int i = 0; i < COUNT(OPS); i++) if (str_istarts(OPS[i].name, word)) offer(&o, OPS[i].name, tr(OPS[i].help), 0, 0);
    offer_boxes(&o, word, 2);
    offer_labels(&o, word, 2);
    char w[64];
    const char *p = word;
    if (fold_word(&p, word + strlen(word), w) && !*p) {
        Top top = {.typed = w};
        search_some();
        each_term(w, false, top_term, &top);
        for (int i = 0; i < 3 && top.best[i]; i++) offer(&o, top.best[i]->s, "", 0, 0);
    }
    return o.n;
}
