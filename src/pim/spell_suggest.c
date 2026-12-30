// What was meant? Everything within one slip of the word, then the nearest
// words of the whole list, ordered by how easily the one is written for the other.
#include "pim/spell_int.h"
#include <time.h>

enum { MAX_LETTERS = 48, MAX_KEEP = 64, MAX_ROOTS = 80 };
typedef struct { u32 c[MAX_LETTERS + 2]; int n; } Letters;
typedef struct { int len, n; u32 to[8]; bool start, end; } Ending; // a rule of the dictionary whose wrong form, len letters long, ends here
typedef struct { float d[MAX_LETTERS + 1][MAX_LETTERS + 1]; float low[MAX_LETTERS + 1]; u32 c[MAX_LETTERS + 1]; } Table;
typedef struct { const Affix *a; Letters rest; } Front; // a prefix that the word seems to begin with, and the word without it
typedef struct {
    const Speller *s;
    Letters word;
    Front front[12]; int fronts;
    Vec(Ending) at[MAX_LETTERS + 1];
    Guess best[MAX_KEEP]; int n;
    struct { u32 cp; float cost; } memo[MAX_LETTERS + 1][64]; // the last row: of a letter left out
    Table table, stem;
    bool apostrophe, dash;      // has one already
    bool small;                 // written without capitals
    float limit;
    int budget;
    double start;               // a menu waits for this: whatever has been found in time is the answer
} Search;

// The usual mistakes of English, beyond those that its dictionaries list
static const Swap english[] = {
    {"ally", "ly", false, true}, {"f", "ph"}, {"k", "c"}, {"k", "ck"}, {"c", "ck"}, {"k", "ch"}, {"n", "kn", true}, {"r", "wr", true}, {"w", "wh", true}, {"sh", "ch"}, {"sh", "ti"}, {"s", "sc"}, {"g", "gu"},
    {"er", "ar", false, true}, {"ar", "er", false, true}, {"or", "er", false, true}, {"er", "or", false, true}, {"ence", "ance"}, {"ance", "ence"}, {"ent", "ant"}, {"ant", "ent"}, {"ible", "able"}, {"able", "ible"},
    {"ei", "ie"}, {"ie", "ei"}, {"ea", "ee"}, {"ee", "ea"}, {"os", "oes", false, true}, {"end", "ened", false, true}, {"y", "ey", false, true}, {"ys", "ies", false, true}, {"full", "ful", false, true},
    {"im", "I'm", true, true}, {"ive", "I've", true, true}, {"id", "I'd", true, true}, {"u", "you", true, true}, {"r", "are", true, true}, {"nite", "night"}, {"thru", "through", true, true}, {"tho", "though", true, true}};

// ── How far apart ───────────────────────────────────────────────
static bool vowel(u32 c) {
    c = spell_plain(c);
    if (c < 0x80) return c && strchr("aeiouy", (int)c);
    static const u32 others[] = {0x430, 0x435, 0x438, 0x43E, 0x443, 0x44B, 0x44E, 0x44F, 0x457, 0x454, 0x3B1, 0x3B5, 0x3B7, 0x3B9, 0x3BF, 0x3C5, 0x3C9, 0x10D0, 0x10D4, 0x10D8, 0x10DD, 0x10E3, 0xE6, 0x153};
    for (int i = 0; i < COUNT(others); i++) if (others[i] == c) return true;
    return false;
}
static bool in_pair(u32 a, u32 b, const char *pairs) { // "bp dt gk"
    for (const char *p = pairs, *end = p + strlen(p); p < end;) {
        u32 x = utf8_next(&p, end), y = p < end ? utf8_next(&p, end) : 0;
        if ((x == a && y == b) || (x == b && y == a)) return true;
        if (p < end) p++;
    }
    return false;
}
static bool neighbours(const Speller *s, u32 a, u32 b) { // on the keyboard
    static const char *const rows[] = {"qwertyuiop", "asdfghjkl", "zxcvbnm", "йцукенгшщзхъ", "фывапролджэ", "ячсмитьбю"};
    if (s->keys && *s->keys) {
        u32 was = 0;
        for (const char *p = s->keys, *end = p + strlen(p); p < end;) { u32 c = utf8_next(&p, end); if (was && ((was == a && c == b) || (was == b && c == a))) return true; was = c == '|' ? 0 : c; }
        return false;
    }
    int ra = -9, rb = -9, ca = 0, cb = 0;
    for (int r = 0; r < COUNT(rows); r++) {
        int col = 0;
        for (const char *p = rows[r], *end = p + strlen(p); p < end; col++) { u32 c = utf8_next(&p, end); if (c == a) ra = r, ca = col; if (c == b) rb = r, cb = col; }
    }
    return ra / 3 == rb / 3 && ra >= 0 && rb >= 0 && abs(ra - rb) <= 1 && abs(ca - cb) <= 1;
}
static float change_cost(const Speller *s, u32 a, u32 b) { // a was written, b is meant
    if (!a) return vowel(b) ? .9f : 1.0f; // left out
    if (a == b) return 0;
    if (letter_lower(a) == letter_lower(b)) return .15f;
    a = letter_lower(a); b = letter_lower(b);
    if (spell_plain(a) == spell_plain(b)) return .3f;
    if (vowel(a) && vowel(b)) return .7f;
    if (in_pair(a, b, "bp dt gk sz ck cs fv vw mn iy gj qk xs оа еи бп вф гк дт жш зс шщ цс чщ თტ ქკ ყკ ქყ ხქ ხყ ფპ ცწ ჩჭ ძზ ღგ ღხ შჩ ჯჩ ძწ")) return .65f;
    return neighbours(s, a, b) ? .85f : 1.05f;
}
// Column by column over the right word, so that words with the same beginning share their work
static float cost_at(Search *q, int i, u32 b) { // change_cost of the word's letter i, remembered
    typeof(q->memo[0][0]) *m = &q->memo[i][b % COUNT(q->memo[0])];
    if (m->cp != b) *m = (typeof(*m)){b, change_cost(q->s, q->word.c[i], b)};
    return m->cost;
}
static void column(Search *q, Table *t, int j, u32 b, bool last) { // the right word's letter j, counted from 1
    const Letters *w = &q->word;
    float *now = t->d[j];
    const float *was = j ? t->d[j - 1] : NULL;
    t->c[j] = b;
    if (!j) { for (int i = 0; i <= w->n; i++) now[i] = (float)i; t->low[0] = 0; return; }
    float lost = j > 1 && b == t->c[j - 1] ? .55f : j == 1 ? 1.2f : b == '\'' ? .4f : cost_at(q, w->n, b), low = now[0] = (float)j;
    for (int i = 1; i <= w->n; i++) {
        u32 a = w->c[i - 1];
        float best = was[i - 1] + (a == b ? 0 : cost_at(q, i - 1, b) + (i == 1 && j == 1 ? .3f : 0));
        float extra = now[i - 1] + (i > 1 && a == w->c[i - 2] ? .55f : i == 1 ? 1.2f : 1.0f);
        best = MIN(best, MIN(extra, was[i] + lost));
        if (i > 1 && j > 1 && a == t->c[j - 1] && b == w->c[i - 2] && a != b) best = MIN(best, t->d[j - 2][i - 2] + .7f);
        for (int k = 0; k < q->at[i].n; k++) {
            const Ending *r = &q->at[i].v[k];
            if (r->n > j || r->to[r->n ? r->n - 1 : 0] != (r->n ? b : r->to[0]) || (r->start && (i != r->len || j != r->n)) || (r->end && (i != w->n || !last))) continue;
            bool fits = true;
            for (int x = 0; x < r->n && fits; x++) fits = r->to[x] == t->c[j - r->n + 1 + x];
            if (!fits) continue;
            float from = r->n ? t->d[j - r->n][i - r->len] : now[i - r->len];
            best = MIN(best, from + .55f);
        }
        now[i] = best;
        low = MIN(low, best);
    }
    t->low[j] = low;
}
static float result(const Search *q, const Table *t, int n) {
    bool owner = n > 2 && t->c[n] == 's' && t->c[n - 1] == '\''; // Tom's is rarely what toms was meant to be
    return t->d[n][q->word.n] + (owner && !q->apostrophe ? .4f : 0);
}
static float distance(Search *q, const Letters *to, float limit) {
    Table *t = &q->table;
    column(q, t, 0, 0, false);
    for (int j = 1; j <= to->n; j++) {
        column(q, t, j, to->c[j - 1], j == to->n);
        if (t->low[j] > limit && t->low[j - 1] > limit) return 99;
    }
    return result(q, t, to->n);
}

static double cpu_s(void) { // the work of this thread: by the clock on the wall a busy machine would leave searches out
    struct timespec t;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}
static bool late(const Search *q, double after) { return cpu_s() - q->start > after; }

// ── Collecting ──────────────────────────────────────────────────
static void letters_of(const char *w, size_t n, Letters *l) {
    l->n = 0;
    for (const char *p = w, *end = w + n; p < end && l->n < MAX_LETTERS;) l->c[l->n++] = utf8_next(&p, end);
}
static float worst(const Search *q) { return q->n < MAX_KEEP / 2 ? q->limit : MIN(q->limit, q->best[q->n - 1].cost); }
static void keep(Search *q, const char *w, size_t n, float cost) {
    if (!n || n >= sizeof q->best[0].word || cost > q->limit || ((*w == '-' || w[n - 1] == '-') && !q->dash)) return;
    int at = q->n;
    for (int i = 0; i < q->n; i++) {
        if (strlen(q->best[i].word) != n || memcmp(q->best[i].word, w, n)) continue;
        if (q->best[i].cost <= cost) return;
        at = i;
        break;
    }
    if (at == MAX_KEEP) { if (q->best[at - 1].cost <= cost) return; at--; }
    else if (at == q->n) q->n++;
    for (; at > 0 && q->best[at - 1].cost > cost; at--) q->best[at] = q->best[at - 1];
    memcpy(q->best[at].word, w, n);
    q->best[at].word[n] = 0;
    q->best[at].cost = cost;
}
static void offer(Search *q, const char *w, size_t n, float extra) { // if it is a word, as it is or with a capital
    char t[2 * 200 + 8];
    if (!n || n > 150 || late(q, .1)) return;
    int kind = speller_judge(q->s, w, n);
    if (!kind) {
        if (!q->small) return;
        n = spell_title(w, n, t);
        w = t;
        if (!(kind = speller_judge(q->s, w, n))) return;
        extra += .25f; // a name
    }
    Letters l;
    letters_of(w, n, &l);
    keep(q, w, n, distance(q, &l, q->limit) + extra + (kind == 2 ? .8f : 0));
}

static const Swap *slip_at(const Search *q, int i) { // the dictionary's, then ours
    if (i < q->s->rep.n) return &q->s->rep.v[i];
    i -= q->s->rep.n;
    return str_starts(q->s->name, "en") && i < COUNT(english) ? &english[i] : NULL;
}
static void by_rules(Search *q, const char *w, size_t n, int depth) { // fonetik takes two of them
    const Speller *s = q->s;
    const Swap *r;
    char t[480];
    for (int i = 0; (r = slip_at(q, i)); i++) {
        size_t a = strlen(r->from), b = strlen(r->to);
        for (const char *p = w; a <= n && (p = memmem(p, n - (size_t)(p - w), r->from, a)); p++) {
            size_t at = (size_t)(p - w);
            if ((r->start && at) || (r->end && at + a != n) || n - a + b > 200) continue;
            memcpy(t, w, at); memcpy(t + at, r->to, b); memcpy(t + at + b, p + a, n - at - a);
            t[n - a + b] = 0;
            char *gap = memchr(t, ' ', n - a + b); // "alot" for "a lot"
            if (gap) {
                size_t head = (size_t)(gap - t), tail = n - a + b - head - 1;
                if (!depth && speller_judge(s, t, head) && speller_judge(s, gap + 1, tail)) keep(q, t, n - a + b, .4f);
                continue;
            }
            offer(q, t, n - a + b, -.1f);
            if (!depth && --q->budget > 0) by_rules(q, t, n - a + b, 1);
        }
    }
}
static void one_slip(Search *q, const char *w, size_t n) {
    const Speller *s = q->s;
    char t[480];
    // The letters to try: those the dictionary names, which stand in the order of their use
    const char *letters = *s->try ? s->try : "esianrtolcdugmphbyfvkwzxjq";
    by_rules(q, w, n, 0);
    for (size_t i = 0, e; i <= n; i = e) {
        e = i < n ? (size_t)utf8_after(w, (int)n, (int)i) : n + 1;
        if (i < n) {
            memcpy(t, w, i); memcpy(t + i, w + e, n - e);
            offer(q, t, n - (e - i), 0);
            // Exchanged, also over the letter between them
            size_t f = e;
            for (int far = 0; far < 2 && f < n; far++) {
                size_t g = (size_t)utf8_after(w, (int)n, (int)f), k = i;
                memcpy(t, w, i);
                memcpy(t + k, w + f, g - f); k += g - f;
                memcpy(t + k, w + e, f - e); k += f - e;
                memcpy(t + k, w + i, e - i); k += e - i;
                memcpy(t + k, w + g, n - g);
                offer(q, t, n, 0);
                f = g;
            }
            // Taken from its place and put down a little further on, or back
            size_t to = (size_t)utf8_after(w, (int)n, (int)e);
            for (int far = 0; far < 3 && to < n && !late(q, .1); far++) {
                to = (size_t)utf8_after(w, (int)n, (int)to);
                memcpy(t, w, i); memcpy(t + i, w + e, to - e); memcpy(t + i + to - e, w + i, e - i); memcpy(t + to, w + to, n - to);
                if (speller_judge(s, t, n) == 1) keep(q, t, n, .85f);
                size_t last = (size_t)utf8_prev(w, (int)to), k = to - last;
                memcpy(t, w, i); memcpy(t + i, w + last, k); memcpy(t + i + k, w + i, last - i); memcpy(t + to, w + to, n - to);
                if (speller_judge(s, t, n) == 1) keep(q, t, n, .85f);
            }
        }
        for (const char *c = letters, *end = c + strlen(c); c < end;) {
            const char *was = c;
            u32 cp = utf8_next(&c, end);
            if (q->small && letter_lower(cp) != cp) continue;
            size_t k = (size_t)(c - was);
            memcpy(t, w, i); memcpy(t + i, was, k); memcpy(t + i + k, w + i, n - i);
            offer(q, t, n + k, 0);
            if (i >= n) continue;
            memcpy(t + i + k, w + e, n - e);
            offer(q, t, n - (e - i) + k, 0);
        }
    }
    for (int m = 0; m < s->map.n; m++) { // letters that look or sound alike, (ss) as one
        const char *v = s->map.v[m];
        struct { const char *p; size_t n; } part[40];
        int parts = 0;
        for (const char *p = v, *end = v + strlen(v); p < end && parts < 40;) {
            const char *close = *p == '(' ? strchr(p, ')') : NULL;
            if (close) { part[parts].p = p + 1; part[parts++].n = (size_t)(close - p - 1); p = close + 1; }
            else { part[parts].p = p; utf8_next(&p, end); part[parts].n = (size_t)(p - part[parts].p); parts++; }
        }
        for (int a = 0; a < parts; a++)
            for (const char *p = w; part[a].n && (p = memmem(p, n - (size_t)(p - w), part[a].p, part[a].n)); p++)
                for (int b = 0; b < parts; b++) {
                    size_t at = (size_t)(p - w), len = n - part[a].n + part[b].n;
                    if (a == b || len > 200) continue;
                    memcpy(t, w, at); memcpy(t + at, part[b].p, part[b].n); memcpy(t + at + part[b].n, p + part[a].n, n - at - part[a].n);
                    offer(q, t, len, -.2f);
                }
    }
}
static void two_words(Search *q, const char *w, size_t n) {
    char t[256];
    if (q->s->no_split || n > 200) return;
    for (size_t i = (size_t)utf8_after(w, (int)n, 0); i < n && !late(q, .15); i = (size_t)utf8_after(w, (int)n, (int)i)) {
        bool tiny = i < 2 || n - i < 2; // a and i are words, but seldom what was meant
        if (speller_judge(q->s, w, i) != 1 || speller_judge(q->s, w + i, n - i) != 1) continue;
        memcpy(t, w, i); t[i] = ' '; memcpy(t + i + 1, w + i, n - i);
        keep(q, t, n + 1, tiny ? 1.4f : i < 4 || n - i < 4 ? 1.25f : 1.05f);
    }
}

// ── The whole list ──────────────────────────────────────────────
typedef struct { i32 entry; float cost; const Affix *front; } Root;
static float rough(const Letters *w, const Letters *r, float limit) { // the root against the word, whose ending may be a suffix
    float a[MAX_LETTERS + 2], b[MAX_LETTERS + 2], c[MAX_LETTERS + 2], *now = a, *was = b, *before = c, best = 99;
    for (int j = 0; j <= w->n; j++) was[j] = (float)j;
    for (int i = 1; i <= r->n; i++) {
        float low = now[0] = (float)i;
        for (int j = 1; j <= w->n; j++) {
            bool same = r->c[i - 1] == w->c[j - 1];
            float v = was[j - 1] + (same ? 0 : 1);
            v = MIN(v, MIN(was[j], now[j - 1]) + 1);
            if (i > 1 && j > 1 && !same && r->c[i - 1] == w->c[j - 2] && r->c[i - 2] == w->c[j - 1]) v = MIN(v, before[j - 2] + .7f);
            now[j] = v;
            low = MIN(low, v);
        }
        if (i >= r->n - 2) {
            for (int j = MAX(1, w->n - 6); j <= w->n; j++) {
                bool whole = i == r->n && j == w->n;
                best = MIN(best, now[j] + (whole ? 0 : .3f + .25f * (float)(r->n - i) + .12f * (float)(w->n - j)));
            }
        }
        if (low > limit) break;
        float *t = before; before = was; was = now; now = t;
    }
    return best;
}
static void form(Search *q, const char *t, size_t len, float extra) {
    Letters l;
    if (!len || len > 150) return;
    letters_of(t, len, &l);
    float top = worst(q);
    if ((float)abs(l.n - q->word.n) * .55f > top) return;
    float d = distance(q, &l, top) + (q->small && letter_lower(l.c[0]) != l.c[0] ? .25f : 0) + extra;
    if (d < top && speller_judge(q->s, t, len) == 1) keep(q, t, len, d);
}
// A suffix, when the columns of the root's letters are there already
static float with_suffix(Search *q, const Letters *root, const Affix *a) {
    Table *t = &q->stem;
    Letters add;
    int strip = 0;
    letters_of(a->add, a->add_n, &add);
    for (int i = 0; i < a->strip_n; i++) strip += ((u8)a->strip[i] & 0xC0) != 0x80;
    int from = root->n - strip, n = from + add.n;
    if (from < 0 || n < 1 || n > MAX_LETTERS || abs(n - q->word.n) > 5 || t->low[from] > worst(q)) return 99;
    if (!add.n) { u32 c = t->c[n]; column(q, t, n, c, true); }
    for (int j = 1; j <= add.n; j++) column(q, t, from + j, add.c[j - 1], j == add.n);
    float d = result(q, t, n);
    for (int j = from + !!add.n; j <= root->n && j <= n; j++) if (j) column(q, t, j, root->c[j - 1], false); // as it was
    return d;
}
static size_t put_on(const Affix *a, const char *w, size_t n, char *t) { // the word with the affix, 0 if it does not go
    if (n < a->strip_n || n + a->add_n > 400 || memcmp(a->prefix ? w : w + n - a->strip_n, a->strip, a->strip_n)) return 0;
    size_t left = n - a->strip_n;
    if (a->prefix) { memcpy(t, a->add, a->add_n); memcpy(t + a->add_n, w + a->strip_n, left); }
    else { memcpy(t, w, left); memcpy(t + left, a->add, a->add_n); }
    return left + a->add_n;
}
static void forms_of(Search *q, const Entry *e, const Affix *front) { // the root and what can be made of it with an ending
    const Speller *s = q->s;
    char t[600], t2[1100];
    size_t k;
    Letters root;
    letters_of(e->word, e->len, &root);
    if (root.n >= MAX_LETTERS) return;
    if (!front) {
        form(q, e->word, e->len, 0);
        for (int j = 0; j <= root.n; j++) column(q, &q->stem, j, j ? root.c[j - 1] : 0, false);
    }
    if (front && (k = put_on(front, e->word, e->len, t))) form(q, t, k, .05f);
    FlagSet f = s->sets.v[e->flags];
    for (int i = 0; i < f.n; i++) {
        u16 flag = s->flags.v[f.at + i];
        int lo = 0, hi = s->by_flag.n;
        while (lo < hi) { int mid = (lo + hi) / 2; if (s->affixes.v[s->by_flag.v[mid]].flag < flag) lo = mid + 1; else hi = mid; }
        for (; lo < s->by_flag.n; lo++) {
            const Affix *a = &s->affixes.v[s->by_flag.v[lo]];
            if (a->flag != flag) break;
            if (!front && !a->prefix && with_suffix(q, &root, a) + .05f >= worst(q)) continue;
            if ((front && (a->prefix || !a->cross)) || !(k = put_on(a, e->word, e->len, t)) || !spell_cond_fits(s, a->cond, e->word, e->len, a->prefix)) continue;
            if (!front) form(q, t, k, .05f);
            else if ((k = put_on(front, t, k, t2))) form(q, t2, k, .1f);
        }
    }
}
static void find_fronts(Search *q) { // un-, re-, dis-: exact, or with one letter doubled or halved after them
    const Speller *s = q->s;
    for (int i = 0; i < s->affixes.n && q->fronts < COUNT(q->front); i++) {
        const Affix *a = &s->affixes.v[i];
        Letters p;
        if (!a->prefix || !a->add_n) continue;
        letters_of(a->add, a->add_n, &p);
        if (p.n < 2 || q->word.n < p.n + 3) continue;
        bool same = true;
        for (int k = 0; k < p.n && same; k++) same = letter_lower(q->word.c[k]) == letter_lower(p.c[k]);
        for (int k = 0; k < q->fronts && same; k++) same = q->front[k].a->flag != a->flag;
        if (!same) continue;
        Front *f = &q->front[q->fronts++];
        f->a = a;
        f->rest.n = q->word.n - p.n;
        for (int k = 0; k < f->rest.n; k++) f->rest.c[k] = letter_lower(q->word.c[p.n + k]);
    }
}
static void whole_list(Search *q) {
    const Speller *s = q->s;
    Root root[MAX_ROOTS];
    int n = 0;
    Letters low = q->word;
    for (int i = 0; i < low.n; i++) low.c[i] = letter_lower(low.c[i]);
    u32 bits = 0;
    for (int i = 0; i < low.n; i++) bits |= spell_letters_bit(s, low.c[i]);
    int foreign = low.n < 7 ? 2 : 3; // letters that the word does not have
    float limit = MIN(3.2f, .8f + .4f * (float)low.n);
    find_fronts(q);
    for (i32 i = 0; i < s->entries.n; i++) {
        const Entry *e = &s->entries.v[i];
        if (e->hidden || __builtin_popcount(e->letters & ~bits) > foreign || e->count > low.n + 4 || e->count < 2) continue;
        if (spell_set_has(s, e->flags, s->f_no_suggest) || spell_set_has(s, e->flags, s->f_forbidden)) continue;
        Letters l;
        letters_of(e->word, e->len, &l);
        for (int k = 0; k < l.n; k++) l.c[k] = letter_lower(l.c[k]);
        for (int k = 0; k < q->fronts; k++) {
            const Front *f = &q->front[k];
            if (l.n > f->rest.n + 3 || l.n + 6 < f->rest.n || l.n < 3 || !spell_set_has(s, e->flags, f->a->flag)) continue;
            float top = n < MAX_ROOTS ? limit : MIN(limit, root[n - 1].cost), d = rough(&f->rest, &l, top) + .1f;
            if (d >= top) continue;
            int at = n < MAX_ROOTS ? n++ : n - 1;
            for (; at > 0 && root[at - 1].cost > d; at--) root[at] = root[at - 1];
            root[at] = (Root){i, d, f->a};
        }
        if (l.n > low.n + 4 || l.n + 8 < low.n || l.n < 2) continue;
        float top = n < MAX_ROOTS ? limit : MIN(limit, root[n - 1].cost);
        float d = rough(&low, &l, top);
        if (l.c[0] != low.c[0]) d += .3f;
        if (d >= top) continue;
        int at = n < MAX_ROOTS ? n++ : n - 1;
        for (; at > 0 && root[at - 1].cost > d; at--) root[at] = root[at - 1];
        root[at] = (Root){i, d, NULL};
    }
    for (int i = 0; i < n && !late(q, .2); i++) forms_of(q, &s->entries.v[root[i].entry], root[i].front);
}

void speller_suggest(const Speller *s, const char *word, size_t n, Guess *out, int *count, int max) {
    char w[400], t[1700];
    *count = 0;
    if (!n || n > 150 || !spell_valid(word, n)) return;
    // Curly apostrophes are straight in the lists; the answer has what was written
    bool curly = memmem(word, n, "’", 3) != NULL;
    size_t k = 0, word_n = n;
    for (size_t i = 0; i < n;) { if (n - i >= 3 && !memcmp(word + i, "’", 3)) { w[k++] = '\''; i += 3; } else w[k++] = word[i++]; }
    n = k;
    w[n] = 0;
    Casing how = spell_casing(w, n);
    Search *q = xcalloc(1, sizeof *q);
    q->s = s;
    char low[1700];
    size_t low_n = spell_lower(w, n, low);
    bool fold = how == CASE_FIRST || how == CASE_ALL;
    const char *base = fold ? low : w;
    size_t base_n = fold ? low_n : n;
    q->small = fold || how == CASE_LOWER;
    letters_of(base, base_n, &q->word);
    if (q->word.n >= MAX_LETTERS) { free(q); return; }
    q->dash = memchr(base, '-', base_n) != NULL;
    q->apostrophe = memchr(base, '\'', base_n) != NULL;
    q->start = cpu_s();
    q->budget = 40;
    q->limit = MIN(2.8f, .45f + .28f * (float)q->word.n);
    const Swap *r;
    for (int i = 0; (r = slip_at(q, i)); i++) {
        size_t a = strlen(r->from);
        Ending end = {.start = r->start, .end = r->end};
        for (size_t c = 0; c < a; c++) end.len += ((u8)r->from[c] & 0xC0) != 0x80;
        bool fits = !strchr(r->to, ' ');
        for (const char *c = r->to, *stop = c + strlen(c); c < stop && fits;) { u32 cp = utf8_next(&c, stop); if (end.n < COUNT(end.to)) end.to[end.n++] = cp; else fits = false; }
        for (const char *p = base; fits && a <= base_n && (p = memmem(p, base_n - (size_t)(p - base), r->from, a)); p++) {
            int at = 0;
            for (const char *c = base; c < p + a; c++) at += ((u8)*c & 0xC0) != 0x80;
            vec_push(&q->at[at], end);
        }
    }
    // Only the capitals are wrong?
    size_t m = spell_title(low, low_n, t);
    bool known = speller_judge(s, base, base_n);
    if (how != CASE_FIRST && !known && speller_judge(s, t, m) == 1) keep(q, t, m, .1f);
    if (how == CASE_MIXED || how == CASE_MIXED_FIRST) if (speller_judge(s, low, low_n)) keep(q, low, low_n, .05f);
    if (how == CASE_LOWER || how == CASE_FIRST) { m = spell_upper(low, low_n, t); if (speller_find(s, t, m) >= 0 && !known) keep(q, t, m, .3f); }
    one_slip(q, base, base_n);
    if (how == CASE_MIXED || how == CASE_MIXED_FIRST) one_slip(q, low, low_n);
    two_words(q, base, base_n);
    if (q->n < 4 || q->best[0].cost > .8f || q->best[3].cost > 1.5f) whole_list(q);

    for (int i = 0; i < q->n && *count < max; i++) {
        Guess g = q->best[i];
        // Far worse than the best is not worth showing
        if (*count && g.cost > q->best[0].cost + 1.1f && *count >= 3) break;
        if (*count && g.cost > q->best[0].cost * 2 + 1.2f) break;
        size_t len = strlen(g.word);
        if (how == CASE_FIRST) len = spell_title(g.word, len, t);
        else if (how == CASE_ALL) len = spell_upper(g.word, len, t);
        else memcpy(t, g.word, len + 1);
        k = 0;
        char o[sizeof g.word];
        bool fits = true;
        for (size_t c = 0; c < len && fits; c++) {
            fits = k + 4 < sizeof o;
            if (fits && curly && t[c] == '\'') { memcpy(o + k, "’", 3); k += 3; }
            else if (fits) o[k++] = t[c];
        }
        if (!fits) continue;
        o[k] = 0;
        bool twice = k == word_n && !memcmp(o, word, k);
        for (int c = 0; c < *count; c++) twice |= !strcmp(out[c].word, o);
        if (twice) continue;
        memcpy(out[*count].word, o, k + 1);
        out[(*count)++].cost = g.cost;
    }
    for (int i = 0; i <= MAX_LETTERS; i++) vec_free(&q->at[i]);
    free(q);
}
