// Reading hunspell's .aff and .dic files, as hunspell(5) describes them.
#include "pim/spell_int.h"
#include <pthread.h>

enum { MAX_WORDS = 4000000, MAX_LINE = 4096 };

// ── Flags ───────────────────────────────────────────────────────
static u16 read_flag(const Speller *s, const char **p, const char *end) { // the next one, 0 at the end
    const u8 *u = (const u8 *)*p;
    if (*p >= end) return 0;
    if (s->flag_kind == FLAG_LONG) { u16 f = (u16)(u[0] << 8 | (*p + 1 < end ? u[1] : 0)); *p += MIN(2, end - *p); return f; }
    if (s->flag_kind == FLAG_NUMBER) {
        u32 v = 0;
        while (*p < end && **p >= '0' && **p <= '9') { v = (v * 10 + (u32)(**p - '0')) & 0xFFFFF; ++*p; }
        while (*p < end && !(**p >= '0' && **p <= '9')) ++*p;
        return (u16)v;
    }
    if (s->flag_kind == FLAG_UTF8) return (u16)utf8_next(p, end);
    ++*p;
    return u[0];
}
static u16 one_flag(const Speller *s, const char *v) { return read_flag(s, &v, v + strlen(v)); }
static int by_value(const void *a, const void *b) { return *(const u16 *)a - *(const u16 *)b; }
typedef struct { u32 *table; u32 mask; int n; } Interned; // flag sets already there, by hash
static u32 intern(Speller *s, Interned *in, u16 *f, int n) {
    if (!n) return 0;
    qsort(f, (size_t)n, sizeof *f, by_value);
    int k = 0;
    for (int i = 0; i < n; i++) if (!k || f[k - 1] != f[i]) f[k++] = f[i];
    if ((u32)in->n * 2 >= in->mask) {
        u32 size = in->table ? (in->mask + 1) * 2 : 1024;
        u32 *t = xcalloc(size, sizeof *t);
        for (int i = 1; i < s->sets.n; i++) {
            u32 h = (u32)hash_bytes(s->flags.v + s->sets.v[i].at, (size_t)s->sets.v[i].n * 2, 5) & (size - 1);
            while (t[h]) h = (h + 1) & (size - 1);
            t[h] = (u32)i;
        }
        free(in->table);
        in->table = t;
        in->mask = size - 1;
    }
    u32 h = (u32)hash_bytes(f, (size_t)k * 2, 5) & in->mask;
    for (; in->table[h]; h = (h + 1) & in->mask) {
        FlagSet o = s->sets.v[in->table[h]];
        if (o.n == k && !memcmp(s->flags.v + o.at, f, (size_t)k * 2)) return in->table[h];
    }
    FlagSet set = {s->flags.n, k};
    (void)vec_room(&s->flags, k);
    memcpy(s->flags.v + s->flags.n, f, (size_t)k * 2);
    s->flags.n += k;
    vec_push(&s->sets, set);
    in->table[h] = (u32)s->sets.n - 1;
    in->n++;
    return in->table[h];
}
static u32 read_flags(Speller *s, Interned *in, const char *p, size_t n) { // the field after a slash
    u16 f[1024];
    int k = 0;
    const char *end = p + n;
    if (s->aliases.n && n && strspn(p, "0123456789") >= n) { int i = atoi(p); return i >= 1 && i <= s->aliases.n ? s->aliases.v[i - 1] : 0; }
    while (p < end && k < COUNT(f)) { u16 x = read_flag(s, &p, end); if (x) f[k++] = x; }
    return intern(s, in, f, k);
}
bool spell_set_has(const Speller *s, u32 set, u16 flag) {
    if (!flag || !set) return false;
    FlagSet f = s->sets.v[set];
    const u16 *v = s->flags.v + f.at;
    int lo = 0, hi = f.n;
    while (lo < hi) { int mid = (lo + hi) / 2; if (v[mid] < flag) lo = mid + 1; else hi = mid; }
    return lo < f.n && v[lo] == flag;
}

// ── Text ────────────────────────────────────────────────────────
bool spell_valid(const char *p, size_t n) {
    for (const char *end = p + n; p < end;) { const char *was = p; if (utf8_next(&p, end) == 0xFFFD && p - was == 1) return false; }
    return true;
}
static void set_charset(Speller *s, const char *name) { // all but UTF-8 have one byte to a letter
    snprintf(s->charset, sizeof s->charset, "%s", name);
    s->utf8 = str_ieq(name, "UTF-8") || str_ieq(name, "UTF8");
    for (int i = 0; i < 256; i++) {
        Buf b = {0};
        char c = (char)i;
        charset_to_utf8(name, &c, 1, &b);
        snprintf(s->bytes[i], sizeof s->bytes[i], "%s", b.p);
        buf_free(&b);
    }
}
static void to_utf8(const Speller *s, const char *p, size_t n, Buf *out) {
    if (s->utf8) { // always valid afterwards: the rest relies on whole characters
        if (spell_valid(p, n)) buf_add(out, p, n); else charset_to_utf8("utf-8", p, n, out);
        return;
    }
    char t[1024];
    size_t k = 0;
    for (size_t i = 0; i < n; i++) {
        for (const char *c = s->bytes[(u8)p[i]]; *c; c++) t[k++] = *c;
        if (k > sizeof t - 8) { buf_add(out, t, k); k = 0; }
    }
    buf_add(out, t, k);
}
static char *own_text(Speller *s, const char *p, size_t n) { // UTF-8, without the characters to ignore
    Buf b = {0};
    to_utf8(s, p, n, &b);
    if (s->n_ignore) {
        Buf t = {0};
        buf_add(&t, "", 0);
        for (const char *c = b.p, *end = b.p + b.n; c < end;) {
            u32 cp = utf8_next(&c, end);
            bool skip = false;
            for (int i = 0; i < s->n_ignore; i++) skip |= s->ignore[i] == cp;
            if (!skip) buf_utf8(&t, cp);
        }
        buf_free(&b);
        b = t;
    }
    char *r = arena_strndup(&s->text, b.p, b.n);
    buf_free(&b);
    return r;
}
u32 spell_script_bit(u32 c) {
    if (letter_lower(c) == c && letter_upper(c) == c && c < 0x590 && !(c >= 0x10D0)) return c == 0xDF || c == 0x131 || c == 0x138 ? 1 : 0;
    return c < 0x250 || (c >= 0x1E00 && c < 0x1F00) ? 1 : c >= 0x370 && c < 0x400 ? 2 : c >= 0x1F00 && c < 0x2000 ? 2 : c >= 0x400 && c < 0x530 ? 4 : c >= 0x530 && c < 0x590 ? 8
         : c >= 0x590 && c < 0x600 ? 16 : c >= 0x600 && c < 0x780 ? 32 : c >= 0x900 && c < 0xE00 ? 64 : c >= 0xE00 && c < 0xE80 ? 128
         : (c >= 0x10A0 && c < 0x1100) || (c >= 0x1C90 && c < 0x1CC0) ? 256 : c >= 0x1100 && c < 0x1200 ? 512 : c >= 0xAC00 && c < 0xD7B0 ? 512 : c >= 0x3040 && c < 0xA000 ? 1024 : 0;
}

// ── Letters ─────────────────────────────────────────────────────
u32 spell_plain(u32 c) { // without its accent
    static const char *const groups[] = {"aàáâãäåāăą", "cçćĉċč", "dďđ", "eèéêëēĕėęě", "gĝğġģ", "iìíîïĩīĭįı", "lĺļľŀł", "nñńņň", "oòóôõöøōŏő", "rŕŗř", "sśŝşšșß", "tţťŧț", "uùúûüũūŭůűų", "yýÿŷ", "zźżž",
        "еёэ", "иій", "ьъ", "гґ", "уў", "αά", "εέ", "ηή", "ιίϊΐ", "οό", "υύϋΰ", "ωώ", "σς"};
    if (c < 0x80) return c;
    for (int i = 0; i < COUNT(groups); i++) {
        const char *p = groups[i], *end = p + strlen(p);
        u32 first = utf8_next(&p, end);
        while (p < end) if (utf8_next(&p, end) == c) return first;
    }
    return c;
}
u32 spell_letters_bit(const Speller *s, u32 cp) { return 1u << (cp < COUNT(s->slot) ? s->slot[cp] : cp % 31); }

// ── Conditions: [^aeiou]y ───────────────────────────────────────
static int read_cond(Speller *s, const char *t) {
    if (!*t || str_eq(t, ".")) return -1;
    Vec(CondItem) items = {0};
    for (const char *p = t, *end = t + strlen(t); p < end;) {
        CondItem it = {0};
        Vec(u32) cps = {0};
        u32 c = utf8_next(&p, end);
        if (c == '.') it.not = true;
        else if (c == '[') {
            if (p < end && *p == '^') { it.not = true; p++; }
            while (p < end && *p != ']') vec_push(&cps, utf8_next(&p, end));
            if (p < end) p++;
        } else vec_push(&cps, c);
        it.n = cps.n;
        it.cp = arena_alloc(&s->text, (size_t)cps.n * 4);
        if (cps.n) memcpy(it.cp, cps.v, (size_t)cps.n * 4);
        vec_free(&cps);
        vec_push(&items, it);
    }
    Cond c = {items.n, arena_alloc(&s->text, (size_t)items.n * sizeof(CondItem))};
    memcpy(c.item, items.v, (size_t)items.n * sizeof(CondItem));
    vec_free(&items);
    vec_push(&s->conds, c);
    return s->conds.n - 1;
}
static bool item_fits(const CondItem *it, u32 cp) {
    bool in = false;
    for (int i = 0; i < it->n && !in; i++) in = it->cp[i] == cp;
    return in != it->not;
}
bool spell_cond_fits(const Speller *s, int cond, const char *p, size_t n, bool prefix) {
    if (cond < 0) return true;
    const Cond *c = &s->conds.v[cond];
    const char *end = p + n;
    if (prefix) {
        for (int i = 0; i < c->n; i++) if (p >= end || !item_fits(&c->item[i], utf8_next(&p, end))) return false;
        return true;
    }
    int at = (int)n;
    for (int i = c->n; i-- > 0;) {
        if (at <= 0) return false;
        at = utf8_prev(p, at);
        const char *q = p + at;
        if (!item_fits(&c->item[i], utf8_next(&q, end))) return false;
    }
    return true;
}

// ── The affix file ──────────────────────────────────────────────
typedef struct { const char *p, *end; } File;
static bool next_line(File *f, char line[MAX_LINE]) {
    if (f->p >= f->end) return false;
    const char *nl = memchr(f->p, '\n', (size_t)(f->end - f->p)), *e = nl ? nl : f->end;
    size_t n = MIN((size_t)(e - f->p), MAX_LINE - 1);
    memcpy(line, f->p, n);
    while (n && (line[n - 1] == '\r' || line[n - 1] == ' ' || line[n - 1] == '\t')) n--;
    line[n] = 0;
    for (size_t i = 0; i < n; i++) if (!line[i]) line[i] = ' ';
    f->p = nl ? nl + 1 : f->end;
    return true;
}
static int split(char *line, char *word[], int max) {
    int n = 0;
    for (char *p = line; *p && n < max;) {
        p += strspn(p, " \t");
        if (!*p) break;
        word[n++] = p;
        p += strcspn(p, " \t");
        if (*p) *p++ = 0;
    }
    return n;
}
static const char *underscores(char *t) { for (char *c = t; *c; c++) if (*c == '_') *c = ' '; return t; }
static void read_affix(Speller *s, Interned *in, char *w[], int n, u8 *seen) {
    bool prefix = w[0][0] == 'P';
    u16 flag = one_flag(s, w[1]);
    u8 bit = prefix ? 1 : 2;
    if (!(seen[flag] & bit)) { // the head: SFX flag Y count
        seen[flag] |= bit;
        if (n > 2 && w[2][0] == 'Y') seen[flag] |= (u8)(bit << 2);
        return;
    }
    if (n < 4 || s->affixes.n > 200000) return;
    Affix a = {.flag = flag, .prefix = prefix, .cross = seen[flag] & (bit << 2), .next = -1};
    char *slash = strchr(w[3], '/');
    while (slash && slash > w[3] && slash[-1] == '\\') slash = strchr(slash + 1, '/');
    if (slash) { *slash = 0; a.cont = read_flags(s, in, slash + 1, strlen(slash + 1)); }
    a.strip = str_eq(w[2], "0") ? "" : own_text(s, w[2], strlen(w[2]));
    a.add = str_eq(w[3], "0") ? "" : own_text(s, w[3], strlen(w[3]));
    a.strip_n = (u16)strlen(a.strip);
    a.add_n = (u16)strlen(a.add);
    if (n > 4) { Buf t = {0}; to_utf8(s, w[4], strlen(w[4]), &t); a.cond = read_cond(s, t.p); buf_free(&t); }
    else a.cond = -1;
    vec_push(&s->affixes, a);
}
static void read_aff(Speller *s, Interned *in, File f) {
    char line[MAX_LINE], *w[8];
    File first = f;
    u8 *seen = xcalloc(65536, 1);
    // What the rest depends on may stand anywhere
    while (next_line(&first, line)) {
        if (line[0] != 'S' && line[0] != 'F' && line[0] != 'I' && line[0] != (char)0xEF) continue;
        char *t = str_starts(line, "\xEF\xBB\xBF") ? line + 3 : line;
        if (split(t, w, 8) < 2) continue;
        if (str_eq(w[0], "SET")) set_charset(s, w[1]);
        else if (str_eq(w[0], "FLAG")) s->flag_kind = str_ieq(w[1], "long") ? FLAG_LONG : str_ieq(w[1], "num") ? FLAG_NUMBER : str_ieq(w[1], "UTF-8") ? FLAG_UTF8 : FLAG_BYTE;
        else if (str_eq(w[0], "IGNORE")) {
            Buf t2 = {0};
            to_utf8(s, w[1], strlen(w[1]), &t2);
            for (const char *p = t2.p, *end = t2.p + t2.n; p < end && s->n_ignore < COUNT(s->ignore);) s->ignore[s->n_ignore++] = utf8_next(&p, end);
            buf_free(&t2);
        }
    }
    static const struct { const char *name; size_t at; } flags[] = {
#define F(n, f) {n, offsetof(Speller, f)}
        F("NEEDAFFIX", f_need_affix), F("PSEUDOROOT", f_need_affix), F("FORBIDDENWORD", f_forbidden), F("KEEPCASE", f_keep_case), F("NOSUGGEST", f_no_suggest),
        F("ONLYINCOMPOUND", f_only_compound), F("CIRCUMFIX", f_circumfix), F("FORCEUCASE", f_force_upper), F("WARN", f_warn), F("SUBSTANDARD", f_substandard), F("COMPOUNDFLAG", f_compound),
        F("COMPOUNDBEGIN", f_begin), F("COMPOUNDMIDDLE", f_middle), F("COMPOUNDEND", f_end), F("COMPOUNDLAST", f_end), F("COMPOUNDPERMITFLAG", f_permit), F("COMPOUNDFORBIDFLAG", f_forbid), F("COMPOUNDROOT", f_root)};
    static const struct { const char *name; size_t at; } switches[] = {
        F("FULLSTRIP", full_strip), F("CHECKSHARPS", sharps), F("COMPLEXPREFIXES", complex_prefixes), F("CHECKCOMPOUNDDUP", cpd_dup), F("CHECKCOMPOUNDREP", cpd_rep), F("CHECKCOMPOUNDCASE", cpd_case),
        F("CHECKCOMPOUNDTRIPLE", cpd_triple), F("SIMPLIFIEDTRIPLE", cpd_simple_triple), F("COMPOUNDMORESUFFIXES", cpd_more_suffixes), F("NOSPLITSUGS", no_split)};
#undef F
    bool counted[8] = {0}; // tables begin with a line that only says how long they are
    while (next_line(&f, line)) {
        if (*line == '#' || !*line) continue;
        int n = split(line, w, 8);
        if (!n) continue;
        if ((str_eq(w[0], "PFX") || str_eq(w[0], "SFX")) && n > 2) { read_affix(s, in, w, n, seen); continue; }
        for (int i = 0; i < COUNT(switches); i++) if (str_eq(w[0], switches[i].name)) *(bool *)((char *)s + switches[i].at) = true;
        if (str_eq(w[0], "BREAK")) s->has_breaks = true;
        if (n < 2) continue;
        for (int i = 0; i < COUNT(flags); i++) if (str_eq(w[0], flags[i].name)) *(u16 *)((char *)s + flags[i].at) = one_flag(s, w[1]);
        if (str_eq(w[0], "COMPOUNDMIN")) s->cpd_min = CLAMP(atoi(w[1]), 1, 100);
        else if (str_eq(w[0], "COMPOUNDWORDMAX")) s->cpd_max = MAX(atoi(w[1]), 0);
        else if (str_eq(w[0], "TRY")) s->try = own_text(s, w[1], strlen(w[1]));
        else if (str_eq(w[0], "KEY")) s->keys = own_text(s, w[1], strlen(w[1]));
        static const char *const tables[] = {"AF", "REP", "MAP", "BREAK", "ICONV", "OCONV", "COMPOUNDRULE", "CHECKCOMPOUNDPATTERN"};
        int t = -1;
        for (int i = 0; i < COUNT(tables); i++) if (str_eq(w[0], tables[i])) t = i;
        if (t < 0) continue;
        if (!counted[t]) { counted[t] = true; continue; }
        if (t == 0) vec_push(&s->aliases, ({ int keep = s->aliases.n; s->aliases.n = 0; u32 v = read_flags(s, in, w[1], strlen(w[1])); s->aliases.n = keep; v; }));
        else if (t == 1 && n > 2) {
            bool a = w[1][0] == '^', b = str_ends(w[1], "$") && strlen(w[1]) > 1;
            size_t k = strlen(w[1]) - a - b;
            Swap r = {underscores(own_text(s, w[1] + a, k)), str_eq(w[2], "0") ? "" : underscores(own_text(s, w[2], strlen(w[2]))), a, b};
            if (*r.from) vec_push(&s->rep, r);
        } else if (t == 2) vec_push(&s->map, own_text(s, w[1], strlen(w[1])));
        else if (t == 3) { char *b = own_text(s, w[1], strlen(w[1])); if (*b) vec_push(&s->breaks, b); }
        else if ((t == 4 || t == 5) && n > 2) {
            bool a = w[1][0] == '_' && w[1][1], b = str_ends(w[1], "_") && strlen(w[1]) > 1u + a;
            Swap c = {own_text(s, w[1] + a, strlen(w[1]) - a - b), underscores(own_text(s, w[2], strlen(w[2]))), a, b};
            if (!*c.from) continue;
            if (t == 4) vec_push(&s->iconv, c);
            else vec_push(&s->oconv, c);
        } else if (t == 6) {
            Vec(RuleItem) items = {0};
            for (const char *p = w[1], *end = p + strlen(p); p < end && items.n < 100;) {
                RuleItem it = {0};
                bool paren = *p == '(';
                if (paren) {
                    const char *close = strchr(++p, ')');
                    const char *stop = close ? close : end;
                    it.flag = read_flag(s, &p, stop);
                    p = close ? close + 1 : end;
                } else if (s->flag_kind == FLAG_LONG || s->flag_kind == FLAG_NUMBER) break; // these need the brackets
                else it.flag = read_flag(s, &p, end);
                if (p < end && (*p == '*' || *p == '?')) it.repeat = *p++;
                vec_push(&items, it);
            }
            CompoundRule r = {items.n, arena_alloc(&s->text, (size_t)items.n * sizeof(RuleItem) + 1)};
            if (items.n) memcpy(r.item, items.v, (size_t)items.n * sizeof(RuleItem));
            vec_free(&items);
            if (r.n) vec_push(&s->rules, r);
        } else if (t == 7 && n > 2) {
            Seam p = {0};
            for (int i = 1; i <= 2; i++) {
                char *slash = strchr(w[i], '/');
                if (slash) { *slash = 0; *(i == 1 ? &p.flag_a : &p.flag_b) = one_flag(s, slash + 1); }
                char *v = own_text(s, w[i], strlen(w[i]));
                if (i == 1) p.a = v; else p.b = v;
            }
            if (n < 4) vec_push(&s->seams, p); // with a replacement it allows instead of forbids; no common dictionary does that
        }
    }
    free(seen);
}

// ── The word list ───────────────────────────────────────────────
Casing spell_casing(const char *w, size_t n) {
    int large = 0, neutral = 0, count = 0;
    bool first = false;
    for (const char *p = w, *end = w + n; p < end; count++) {
        u32 c = utf8_next(&p, end), low = letter_lower(c), up = letter_upper(c);
        if (low != c) { large++; if (!count) first = true; }
        else if (up == c) neutral++;
    }
    if (!large) return CASE_LOWER;
    if (large == 1 && first) return CASE_FIRST;
    if (large + neutral == count) return CASE_ALL;
    return first ? CASE_MIXED_FIRST : CASE_MIXED;
}
static size_t map_case(const char *w, size_t n, char *out, u32 (*first)(u32), u32 (*rest)(u32)) {
    size_t k = 0;
    int i = 0;
    for (const char *p = w, *end = w + n; p < end; i++) {
        u32 c = utf8_next(&p, end);
        u32 (*f)(u32) = i ? rest : first;
        k += (size_t)utf8_put(out + k, f ? f(c) : c);
    }
    out[k] = 0;
    return k;
}
size_t spell_lower(const char *w, size_t n, char *out) { return map_case(w, n, out, letter_lower, letter_lower); }
size_t spell_title(const char *w, size_t n, char *out) { return map_case(w, n, out, letter_upper, NULL); }
size_t spell_upper(const char *w, size_t n, char *out) { return map_case(w, n, out, letter_upper, letter_upper); }

i32 speller_find(const Speller *s, const char *w, size_t n) {
    for (u32 h = (u32)hash_bytes(w, n, 9) & s->mask; s->table[h]; h = (h + 1) & s->mask) {
        const Entry *e = &s->entries.v[s->table[h] - 1];
        if (e->len == n && !memcmp(e->word, w, n)) return s->table[h] - 1;
    }
    return -1;
}
static void add_entry(Speller *s, const char *word, size_t n, u32 flags, bool hidden) {
    if (n > 60000) return;
    if ((u32)s->entries.n * 2 >= s->mask) {
        u32 size = (s->mask + 1) * 2;
        i32 *t = xcalloc(size, sizeof *t);
        for (u32 i = 0; i <= s->mask; i++) {
            if (!s->table[i]) continue;
            const Entry *e = &s->entries.v[s->table[i] - 1];
            u32 h = (u32)hash_bytes(e->word, e->len, 9) & (size - 1);
            while (t[h]) h = (h + 1) & (size - 1);
            t[h] = s->table[i];
        }
        free(s->table);
        s->table = t;
        s->mask = size - 1;
    }
    Entry e = {.word = word, .flags = flags, .next = -1, .len = (u16)n, .hidden = hidden};
    int count = 0;
    for (const char *p = word, *end = word + n; p < end; count++) e.letters |= spell_letters_bit(s, utf8_next(&p, end));
    e.count = (u8)MIN(count, 255);
    i32 same = speller_find(s, word, n);
    vec_push(&s->entries, e);
    if (same >= 0) {
        while (s->entries.v[same].next >= 0) same = s->entries.v[same].next;
        s->entries.v[same].next = s->entries.n - 1;
        return;
    }
    u32 h = (u32)hash_bytes(word, n, 9) & s->mask;
    while (s->table[h]) h = (h + 1) & s->mask;
    s->table[h] = s->entries.n;
}
static void read_dic(Speller *s, Interned *in, File f) {
    char line[MAX_LINE];
    int scripts[32] = {0}, sampled = 0;
    bool first = true;
    while (next_line(&f, line) && s->entries.n < MAX_WORDS) {
        char *p = line;
        if (first && str_starts(p, "\xEF\xBB\xBF")) p += 3;
        if (first && *p >= '0' && *p <= '9') { first = false; continue; }
        first = false;
        if (!*p || *p == '\t') continue;
        // word/flags, then what it means: after a tab, or a space and "xx:"
        char *end = p + strcspn(p, "\t");
        for (char *c = p; c < end; c++) if (*c == ' ' && c[1] && c[2] && c[3] == ':') { end = c; break; }
        while (end > p && end[-1] == ' ') end--;
        *end = 0;
        char *slash = p;
        while ((slash = strchr(slash, '/')) && slash > p && slash[-1] == '\\') slash++;
        if (slash == p) slash = NULL;
        u32 flags = 0;
        if (slash) {
            size_t k = strcspn(slash + 1, " ");
            flags = read_flags(s, in, slash + 1, k);
            *slash = 0;
        }
        char *o = p;
        for (char *c = p; *c; c++) { if (*c == '\\' && c[1] == '/') continue; *o++ = *c; }
        *o = 0;
        char *word = own_text(s, p, (size_t)(o - p));
        size_t n = strlen(word);
        if (!n) continue;
        add_entry(s, word, n, flags, false);
        // NATO's in capitals is looked for as Nato's: that form has to be known, but only for this
        Casing how = spell_casing(word, n);
        if ((how == CASE_MIXED || how == CASE_MIXED_FIRST || (how == CASE_ALL && flags)) && !spell_set_has(s, flags, s->f_forbidden) && n < 200) {
            char low[512], title[1100];
            size_t k = spell_lower(word, n, low);
            k = spell_title(low, k, title);
            add_entry(s, arena_strndup(&s->text, title, k), k, flags, true);
        }
        if ((s->entries.n < 1000 || s->entries.n % 16 == 0) && sampled < 20000) {
            sampled++;
            const char *c = word;
            u32 bit = spell_script_bit(utf8_next(&c, word + n));
            if (bit) scripts[__builtin_ctz(bit)]++;
        }
    }
    for (int i = 0; i < 32; i++) if (scripts[i] * 50 > sampled) s->scripts |= 1u << i;
    if (!s->scripts) s->scripts = ~0u;
}
i32 spell_affix_find(const Speller *s, bool prefix, const char *add, size_t n) {
    if (n < 64 && !(s->by_add[prefix].lengths >> n & 1)) return -1;
    if (!s->by_add[prefix].table) return -1;
    u32 mask = s->by_add[prefix].mask;
    for (u32 h = (u32)hash_bytes(add, n, 3) & mask; s->by_add[prefix].table[h]; h = (h + 1) & mask) {
        i32 i = s->by_add[prefix].table[h] - 1;
        if (s->affixes.v[i].add_n == n && !memcmp(s->affixes.v[i].add, add, n)) return i;
    }
    return -1;
}
static void index_affixes(Speller *s) {
    for (int p = 0; p < 2; p++) {
        u32 size = 64;
        while (size < (u32)s->affixes.n * 2) size *= 2;
        s->by_add[p].table = xcalloc(size, sizeof(i32));
        s->by_add[p].mask = size - 1;
    }
    for (i32 i = s->affixes.n; i-- > 0;) { // backwards, so that the chains run in the order of the file
        Affix *a = &s->affixes.v[i];
        i32 *t = s->by_add[a->prefix].table;
        u32 mask = s->by_add[a->prefix].mask, h = (u32)hash_bytes(a->add, a->add_n, 3) & mask;
        for (; t[h]; h = (h + 1) & mask) { const Affix *o = &s->affixes.v[t[h] - 1]; if (o->add_n == a->add_n && !memcmp(o->add, a->add, a->add_n)) break; }
        a->next = t[h] - 1;
        t[h] = i + 1;
        if (a->add_n < 64) s->by_add[a->prefix].lengths |= 1ull << a->add_n;
        s->by_add[a->prefix].longest = MAX(s->by_add[a->prefix].longest, a->add_n);
        // Does an ending ever carry another one?
        FlagSet c = s->sets.v[a->cont];
        for (int k = 0; k < c.n && !s->two_suffixes; k++) {
            u16 f = s->flags.v[c.at + k];
            if (f != s->f_need_affix && f != s->f_circumfix && f != s->f_only_compound && f != s->f_permit && f != s->f_forbid && f != s->f_compound && f != s->f_begin && f != s->f_middle && f != s->f_end)
                s->two_suffixes = true;
        }
    }
}
static const Affix *sorting; // qsort has no room for it; loading happens one at a time
static int by_flag(const void *a, const void *b) {
    const i32 x = *(const i32 *)a, y = *(const i32 *)b;
    int d = sorting[x].flag - sorting[y].flag;
    return d ? d : (x > y) - (x < y);
}
Speller *speller_load(const char *aff, const char *dic, const char *name) {
    Map a = map_file(aff), d = map_file(dic);
    if (!a.p || !d.p) { unmap(a); unmap(d); return NULL; }
    Speller *s = xcalloc(1, sizeof *s);
    snprintf(s->name, sizeof s->name, "%s", name);
    set_charset(s, "ISO8859-1");
    s->cpd_min = 3;
    for (u32 c = 0; c < COUNT(s->slot); c++) s->slot[c] = (u8)(spell_plain(letter_lower(c)) % 31);
    s->try = s->keys = (char *)"";
    s->table = xcalloc(1024, sizeof *s->table);
    s->mask = 1023;
    vec_push(&s->sets, ((FlagSet){0, 0}));
    Interned in = {0};
    read_aff(s, &in, (File){(const char *)a.p, (const char *)a.p + a.n});
    read_dic(s, &in, (File){(const char *)d.p, (const char *)d.p + d.n});
    if (!s->has_breaks) { // what hunspell does when nothing is said
        vec_push(&s->breaks, (char *)"-");
        vec_push(&s->breaks, (char *)"^-");
        vec_push(&s->breaks, (char *)"-$");
    }
    index_affixes(s);
    u8 *in_rule = xcalloc((size_t)s->sets.n, 1); // by flag set: there are far fewer of them than words
    for (int i = 0; i < s->rules.n; i++) for (int k = 0; k < s->rules.v[i].n; k++) for (int f = 1; f < s->sets.n; f++) in_rule[f] |= spell_set_has(s, (u32)f, s->rules.v[i].item[k].flag);
    for (i32 i = 0; i < s->entries.n; i++) if (in_rule[s->entries.v[i].flags]) s->rule_longest = MAX(s->rule_longest, s->entries.v[i].len);
    free(in_rule);
    for (i32 i = 0; i < s->affixes.n; i++) vec_push(&s->by_flag, i);
    static pthread_mutex_t one = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&one);
    sorting = s->affixes.v;
    if (s->by_flag.n) qsort(s->by_flag.v, (size_t)s->by_flag.n, sizeof(i32), by_flag);
    pthread_mutex_unlock(&one);
    free(in.table);
    unmap(a);
    unmap(d);
    return s;
}
void speller_free(Speller *s) {
    if (!s) return;
    arena_free(&s->text);
    vec_free(&s->flags); vec_free(&s->sets); vec_free(&s->entries); vec_free(&s->affixes); vec_free(&s->by_flag); vec_free(&s->conds); vec_free(&s->aliases);
    vec_free(&s->rep); vec_free(&s->iconv); vec_free(&s->oconv); vec_free(&s->map); vec_free(&s->breaks); vec_free(&s->seams); vec_free(&s->rules);
    free(s->by_add[0].table);
    free(s->by_add[1].table);
    free(s->table);
    free(s);
}
