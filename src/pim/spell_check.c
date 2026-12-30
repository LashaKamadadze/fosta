// Is this a word? Stems with their affixes, compounds, capitals, breaks.
#include "pim/spell_int.h"

enum { MAX_WORD = 180 }; // bytes; longer ones are not words

// ── Stems and affixes ───────────────────────────────────────────
typedef enum { ALONE, CPD_BEGIN, CPD_MIDDLE, CPD_END } Place;
typedef struct { i32 root; const Affix *prefix, *suffix; } Form; // the outermost suffix; root -1: none
static const Form no_form = {-1, NULL, NULL};
static bool cont_has(const Speller *s, const Affix *a, u16 flag) { return a && spell_set_has(s, a->cont, flag); }

// Takes an affix off; false if the rest cannot be a stem of it
static bool take_off(const Speller *s, const Affix *a, const char *w, size_t n, char *stem, size_t *stem_n) {
    size_t left = n - a->add_n;
    if (n < a->add_n || (!left && !s->full_strip) || left + a->strip_n > MAX_WORD) return false;
    if (a->prefix) { memcpy(stem, a->strip, a->strip_n); memcpy(stem + a->strip_n, w + a->add_n, left); }
    else { memcpy(stem, w, left); memcpy(stem + left, a->strip, a->strip_n); }
    *stem_n = left + a->strip_n;
    return spell_cond_fits(s, a->cond, stem, *stem_n, a->prefix);
}
// A stem that allows this suffix (and prefix). outer: a further suffix, taken off before, that this one must allow
static i32 stem_for(const Speller *s, const char *stem, size_t n, const Affix *suf, const Affix *pre, const Affix *outer, u16 need, Place at) {
    for (i32 i = speller_find(s, stem, n); i >= 0; i = s->entries.v[i].next) {
        u32 f = s->entries.v[i].flags;
        if (suf) {
            if (!spell_set_has(s, f, suf->flag) && !cont_has(s, pre, suf->flag)) continue;
            if (pre && !spell_set_has(s, f, pre->flag) && !spell_set_has(s, suf->cont, pre->flag)) continue;
            if (outer && !spell_set_has(s, suf->cont, outer->flag)) continue;
            if (at == ALONE && spell_set_has(s, f, s->f_only_compound)) continue;
            if (need && !spell_set_has(s, f, need) && !spell_set_has(s, suf->cont, need)) continue;
        } else {
            if (!spell_set_has(s, f, pre->flag) || spell_set_has(s, pre->cont, s->f_need_affix)) continue;
            if (need && !spell_set_has(s, f, need) && !spell_set_has(s, pre->cont, need)) continue;
        }
        return i;
    }
    return -1;
}
static bool suffix_allowed(const Speller *s, const Affix *a, const Affix *pre, const Affix *outer, Place at) {
    if (outer && !a->cont) return false;
    if (at == CPD_BEGIN && !spell_set_has(s, a->cont, s->f_permit)) return false;
    if (cont_has(s, pre, s->f_circumfix) != spell_set_has(s, a->cont, s->f_circumfix) && s->f_circumfix) return false;
    if (spell_set_has(s, a->cont, s->f_only_compound) && (at == ALONE || (at == CPD_END && !pre && a->add_n))) return false;
    if (!outer && spell_set_has(s, a->cont, s->f_need_affix) && !(pre && !spell_set_has(s, pre->cont, s->f_need_affix))) return false;
    return true;
}
static Form try_suffix(const Speller *s, const char *w, size_t n, const Affix *pre, const Affix *outer, u16 need, Place at) {
    char stem[2 * MAX_WORD + 8];
    size_t k;
    for (size_t len = 0; len <= n && (int)len <= s->by_add[0].longest; len++)
        for (i32 i = spell_affix_find(s, false, w + n - len, len); i >= 0; i = s->affixes.v[i].next) {
            const Affix *a = &s->affixes.v[i];
            if ((pre && !a->cross) || !suffix_allowed(s, a, pre, outer, at) || !take_off(s, a, w, n, stem, &k)) continue;
            i32 r = stem_for(s, stem, k, a, pre, outer, need, at);
            if (r >= 0) return (Form){r, pre, a};
        }
    return no_form;
}
static Form try_two_suffixes(const Speller *s, const char *w, size_t n, const Affix *pre, u16 need) {
    char stem[2 * MAX_WORD + 8];
    size_t k;
    for (size_t len = 0; len <= n && (int)len <= s->by_add[0].longest; len++)
        for (i32 i = spell_affix_find(s, false, w + n - len, len); i >= 0; i = s->affixes.v[i].next) {
            const Affix *a = &s->affixes.v[i];
            if ((pre && !a->cross) || !take_off(s, a, w, n, stem, &k)) continue;
            // The prefix may belong to the outer suffix rather than to the stem
            const Affix *inner_pre = pre && spell_set_has(s, a->cont, pre->flag) ? NULL : pre;
            Form f = try_suffix(s, stem, k, inner_pre, a, need, ALONE);
            if (f.root >= 0) return (Form){f.root, pre, a};
        }
    return no_form;
}
static bool prefix_allowed(const Speller *s, const Affix *a, Place at) {
    if (at == ALONE && spell_set_has(s, a->cont, s->f_only_compound)) return false;
    return at != CPD_END || spell_set_has(s, a->cont, s->f_permit);
}
static Form try_prefix(const Speller *s, const char *w, size_t n, bool two, u16 need, Place at) {
    char stem[2 * MAX_WORD + 8];
    size_t k;
    for (size_t len = 0; len <= n && (int)len <= s->by_add[1].longest; len++)
        for (i32 i = spell_affix_find(s, true, w, len); i >= 0; i = s->affixes.v[i].next) {
            const Affix *a = &s->affixes.v[i];
            // One half of a circumfix alone begins no compound
            bool alone_ok = at == ALONE || !spell_set_has(s, a->cont, s->f_circumfix);
            if (!prefix_allowed(s, a, at) || !take_off(s, a, w, n, stem, &k)) continue;
            Form f = no_form;
            if (!two) {
                i32 r = stem_for(s, stem, k, NULL, a, NULL, need, at);
                if (r >= 0 && alone_ok) return (Form){r, a, NULL};
                if (a->cross) f = try_suffix(s, stem, k, a, NULL, need, at);
            } else if (a->cross) f = try_two_suffixes(s, stem, k, a, need);
            if (f.root >= 0) return f;
        }
    return no_form;
}
static Form try_affixes(const Speller *s, const char *w, size_t n, u16 need, Place at) {
    Form f = try_prefix(s, w, n, false, need, at);
    if (f.root < 0) f = try_suffix(s, w, n, NULL, NULL, need, at);
    if (f.root < 0 && s->two_suffixes) {
        f = try_two_suffixes(s, w, n, NULL, need);
        if (f.root < 0) f = try_prefix(s, w, n, true, need, at);
    }
    return f;
}

// ── Compounds ───────────────────────────────────────────────────
typedef struct {
    const Speller *s;
    const char *w; size_t n;
    bool failed[MAX_WORD + 1];      // no way on from here
    bool stop;                      // a forbidden word was met: the whole is wrong
    bool original_case;             // written with capitals
    bool two;                       // no more than two parts
    int budget, tripled;
} Cpd;
static bool banned(const Speller *s, const Entry *e) { return e->hidden || spell_set_has(s, e->flags, s->f_forbidden); }

// A word that differs from a real one by a typical mistake is that mistake, not a compound
static bool rep_fault(const Speller *s, const char *w, size_t n) {
    char t[2 * MAX_WORD + 8];
    for (int i = 0; i < s->rep.n; i++) {
        const Swap *r = &s->rep.v[i];
        size_t a = strlen(r->from), b = strlen(r->to);
        if (n - a + b > MAX_WORD || a > n) continue;
        for (const char *p = w; (p = memmem(p, n - (size_t)(p - w), r->from, a)); p++) {
            size_t at = (size_t)(p - w);
            if ((r->start && at) || (r->end && at + a != n)) continue;
            memcpy(t, w, at); memcpy(t + at, r->to, b); memcpy(t + at + b, p + a, n - at - a);
            if (speller_find(s, t, n - a + b) >= 0 || try_affixes(s, t, n - a + b, 0, ALONE).root >= 0) return true;
        }
    }
    return false;
}
static bool pair_fault(const Speller *s, const char *w, size_t n) { // "a lot" is in the list, so "alot" is none
    char t[MAX_WORD + 8];
    if (n >= MAX_WORD) return false;
    for (size_t i = 1; i < n; i++) {
        if (((u8)w[i] & 0xC0) == 0x80) continue;
        memcpy(t, w, i); t[i] = ' '; memcpy(t + i + 1, w + i, n - i);
        if (speller_find(s, t, n + 1) >= 0) return true;
    }
    return false;
}
static bool seam_ok(Cpd *c, size_t i, const Form *a, i32 b) { // where two parts meet
    const Speller *s = c->s;
    const char *w = c->w;
    if (s->cpd_triple && !c->tripled) {
        int p = utf8_prev(w, (int)i), pp = p > 0 ? utf8_prev(w, p) : -1, q = utf8_after(w, (int)c->n, (int)i);
        size_t k = i - (size_t)p;
        bool same = (size_t)q - i == k && !memcmp(w + p, w + i, k);
        bool before = pp >= 0 && (size_t)(p - pp) == k && !memcmp(w + pp, w + p, k), after = (size_t)q + k <= c->n && !memcmp(w + q, w + i, k);
        if (same && (before || after)) return false;
    }
    if (s->cpd_case) {
        const char *x = w + utf8_prev(w, (int)i), *y = w + i;
        u32 l = utf8_next(&x, w + c->n), r = utf8_next(&y, w + c->n);
        if ((letter_lower(l) != l || letter_lower(r) != r) && l != '-' && r != '-') return false;
    }
    for (int k = 0; k < s->seams.n; k++) {
        const Seam *p = &s->seams.v[k];
        size_t an = strlen(p->a), bn = strlen(p->b);
        bool zero = an == 1 && *p->a == '0'; // only an unmarked first part
        if (!zero && (an > i || memcmp(w + i - an, p->a, an))) continue;
        if (bn > c->n - i || memcmp(w + i, p->b, bn)) continue;
        if (p->flag_a && !spell_set_has(s, s->entries.v[a->root].flags, p->flag_a)) continue;
        if (p->flag_b && !(b >= 0 && spell_set_has(s, s->entries.v[b].flags, p->flag_b))) continue;
        return false;
    }
    return true;
}
static bool forbids_compound(const Speller *s, const Form *f) { return cont_has(s, f->prefix, s->f_forbid) || cont_has(s, f->suffix, s->f_forbid); }
static Form first_part(Cpd *c, const char *w, size_t n, int number) {
    const Speller *s = c->s;
    u16 place = number ? s->f_middle : s->f_begin;
    for (i32 i = speller_find(s, w, n); i >= 0; i = s->entries.v[i].next) {
        u32 f = s->entries.v[i].flags;
        if (!spell_set_has(s, f, s->f_need_affix) && (spell_set_has(s, f, s->f_compound) || spell_set_has(s, f, place))) return banned(s, &s->entries.v[i]) ? no_form : (Form){i, NULL, NULL};
    }
    Form f = no_form;
    if (s->f_compound) {
        f = try_prefix(s, w, n, false, s->f_compound, CPD_BEGIN);
        if (f.root < 0) {
            f = try_suffix(s, w, n, NULL, NULL, s->f_compound, CPD_BEGIN);
            if (f.root < 0 && s->cpd_more_suffixes) f = try_two_suffixes(s, w, n, NULL, s->f_compound);
            if (f.root >= 0 && cont_has(s, f.suffix, s->f_end)) f = no_form;
        }
    }
    if (f.root < 0 && place) {
        f = try_suffix(s, w, n, NULL, NULL, place, CPD_BEGIN);
        if (f.root < 0 && s->cpd_more_suffixes) f = try_two_suffixes(s, w, n, NULL, place);
        if (f.root < 0) f = try_prefix(s, w, n, false, place, CPD_BEGIN);
    }
    if (f.root < 0 || forbids_compound(s, &f)) return no_form;
    if (banned(s, &s->entries.v[f.root])) { c->stop = true; return no_form; }
    return f;
}
static bool whole_ok(Cpd *c, size_t from) { // the last tests on an accepted (part of a) compound
    const char *w = c->w + from;
    size_t n = c->n - from;
    if ((c->s->cpd_rep && rep_fault(c->s, w, n)) || pair_fault(c->s, w, n)) { c->stop = true; return false; }
    return true;
}
static bool last_part(Cpd *c, size_t from, size_t i, const Form *first, int number) {
    const Speller *s = c->s;
    const char *w = c->w + i;
    size_t n = c->n - i;
    if (s->cpd_max && number + 2 > s->cpd_max) return false;
    for (i32 k = speller_find(s, w, n); k >= 0; k = s->entries.v[k].next) {
        u32 f = s->entries.v[k].flags;
        if (spell_set_has(s, f, s->f_need_affix) || !(spell_set_has(s, f, s->f_compound) || spell_set_has(s, f, s->f_end)) || !seam_ok(c, i, first, k)) continue;
        if (spell_set_has(s, f, s->f_force_upper) && !c->original_case) break;
        if (banned(s, &s->entries.v[k])) { c->stop = true; return false; }
        if (s->cpd_dup && k == first->root) break;
        return whole_ok(c, from);
    }
    Form f = no_form;
    if (s->f_compound) f = try_affixes(s, w, n, s->f_compound, CPD_END);
    if (f.root < 0 && s->f_end) f = try_affixes(s, w, n, s->f_end, CPD_END);
    if (f.root < 0 || forbids_compound(s, &f) || !seam_ok(c, i, first, f.root)) return false;
    if (spell_set_has(s, s->entries.v[f.root].flags, s->f_force_upper) && !c->original_case) return false;
    if (banned(s, &s->entries.v[f.root])) { c->stop = true; return false; }
    if (s->cpd_dup && f.root == first->root) return false;
    return whole_ok(c, from);
}
static size_t skip_chars(const char *w, size_t n, size_t at, int count) { while (count-- > 0 && at < n) at = (size_t)utf8_after(w, (int)n, (int)at); return at; }
static i32 compound(Cpd *c, size_t from, int number) { // the root of the first part, or -1
    const Speller *s = c->s;
    if (number > 50 || c->failed[from]) return -1;
    size_t last = c->n;
    for (int k = 0; k < s->cpd_min; k++) { if (!last) return -1; last = (size_t)utf8_prev(c->w, (int)last); }
    for (size_t i = skip_chars(c->w, c->n, from, s->cpd_min); i <= last && i > from && i < c->n; i = (size_t)utf8_after(c->w, (int)c->n, (int)i)) {
        if (--c->budget < 0) return -1;
        Form f = first_part(c, c->w + from, i - from, number);
        if (c->stop) { c->stop = false; break; }
        if (f.root < 0) continue;
        if (last_part(c, from, i, &f, number)) return f.root;
        if (c->stop) { c->stop = false; break; }
        if (!c->two && seam_ok(c, i, &f, -1)) {
            i32 r = compound(c, i, number + 1);
            if (r >= 0 && !(s->cpd_dup && r == f.root)) {
                if (s->cpd_rep && rep_fault(s, c->w + from, c->n - from)) break;
                return f.root;
            }
        }
        // Schiffahrt: one of three f is left out
        int p = utf8_prev(c->w, (int)i), pp = p > 0 ? utf8_prev(c->w, p) : 0;
        size_t k = i - (size_t)p;
        if (s->cpd_simple_triple && !c->tripled && p > 0 && (size_t)(p - pp) == k && !memcmp(c->w + p, c->w + pp, k) && c->n + k < MAX_WORD) {
            char t[MAX_WORD + 8];
            memcpy(t, c->w, i); memcpy(t + i, c->w + p, k); memcpy(t + i + k, c->w + i, c->n - i);
            Cpd more = {.s = s, .w = t, .n = c->n + k, .original_case = c->original_case, .two = c->two, .budget = c->budget / 2, .tripled = 1};
            if (last_part(&more, from, i, &f, number) || (!more.stop && !more.two && compound(&more, i, number + 1) >= 0)) return f.root;
            c->budget -= c->budget / 2 - more.budget;
        }
    }
    c->failed[from] = true;
    return -1;
}

static bool plain_word(const Speller *s, const char *w, size_t n) { // in the list or made from it with affixes, no compound
    for (i32 i = speller_find(s, w, n); i >= 0; i = s->entries.v[i].next) {
        u32 f = s->entries.v[i].flags;
        if (spell_set_has(s, f, s->f_forbidden)) return false;
        if (!spell_set_has(s, f, s->f_need_affix) && !spell_set_has(s, f, s->f_only_compound) && !spell_set_has(s, f, s->f_no_suggest) && !s->entries.v[i].hidden) return true;
    }
    Form f = try_affixes(s, w, n, 0, ALONE);
    return f.root >= 0 && !banned(s, &s->entries.v[f.root]) && !spell_set_has(s, s->entries.v[f.root].flags, s->f_only_compound) && !spell_set_has(s, s->entries.v[f.root].flags, s->f_no_suggest);
}
static bool near_word(const Speller *s, const char *w, size_t n) { // one slip away from a word, or two words without their space
    char t[2 * MAX_WORD + 8];
    if (rep_fault(s, w, n)) return true;
    for (size_t i = 0, e; i < n; i = e) {
        e = (size_t)utf8_after(w, (int)n, (int)i);
        if (i && plain_word(s, w, i) && plain_word(s, w + i, n - i)) return true;
        memcpy(t, w, i); memcpy(t + i, w + e, n - e); // one letter too many
        if (plain_word(s, t, n - (e - i))) return true;
        if (e < n) { // two exchanged
            size_t e2 = (size_t)utf8_after(w, (int)n, (int)e);
            memcpy(t + i, w + e, e2 - e); memcpy(t + i + e2 - e, w + i, e - i); memcpy(t + e2, w + e2, n - e2);
            if (plain_word(s, t, n)) return true;
        }
        for (const char *c = s->try; *c;) { // a wrong one, and one missing
            size_t k = (size_t)utf8_after(c, 4, 0);
            memcpy(t, w, i); memcpy(t + i, c, k); memcpy(t + i + k, w + e, n - e);
            if ((k != e - i || memcmp(c, w + i, k)) && plain_word(s, t, i + k + n - e)) return true;
            memcpy(t + i + k, w + i, n - i);
            if (plain_word(s, t, n + k)) return true;
            c += k;
        }
    }
    return false;
}

// COMPOUNDRULE: a pattern over the flags of the parts, like n*1t
typedef struct { const Speller *s; const char *w; size_t n; const CompoundRule *r; int budget; u64 dead[MAX_WORD / 4]; } RuleRun;
static bool rule_match(RuleRun *r, size_t at, int item) {
    if (at >= r->n) { // the rest of the pattern must be able to be nothing
        for (; item < r->r->n; item++) if (!r->r->item[item].repeat) return false;
        return true;
    }
    if (item >= r->r->n || --r->budget < 0) return false;
    size_t key = at * 100 + (size_t)MIN(item, 99);
    if (key / 64 < COUNT(r->dead) && r->dead[key / 64] >> key % 64 & 1) return false;
    const RuleItem *it = &r->r->item[item];
    if (it->repeat && rule_match(r, at, item + 1)) return true;
    for (size_t e = skip_chars(r->w, r->n, at, r->s->cpd_min); e <= r->n && e > at; e = e < r->n ? (size_t)utf8_after(r->w, (int)r->n, (int)e) : r->n + 1) {
        if (e < r->n && (int)(r->n - e) < r->s->cpd_min) break;
        bool fits = false;
        if (e - at > r->s->rule_longest) e = r->n; // only the last part can be longer, by its ending
        for (i32 k = speller_find(r->s, r->w + at, e - at); k >= 0 && !fits; k = r->s->entries.v[k].next)
            fits = spell_set_has(r->s, r->s->entries.v[k].flags, it->flag) && !banned(r->s, &r->s->entries.v[k]) && !spell_set_has(r->s, r->s->entries.v[k].flags, r->s->f_need_affix);
        if (!fits && e == r->n && at) { Form f = try_affixes(r->s, r->w + at, e - at, 0, CPD_END); fits = f.root >= 0 && spell_set_has(r->s, r->s->entries.v[f.root].flags, it->flag); }
        if (fits && ((it->repeat == '*' && rule_match(r, e, item)) || rule_match(r, e, item + 1))) return true;
    }
    if (key / 64 < COUNT(r->dead)) r->dead[key / 64] |= 1ull << key % 64;
    return false;
}

// ── One spelling as it stands ───────────────────────────────────
typedef struct { bool forbidden, original_case, first_large, suggesting, compound; } Info;
static i32 check_word(const Speller *s, const char *w, size_t n, Info *info) { // its root, or -1
    if (!n || n > MAX_WORD) return -1;
    i32 i = speller_find(s, w, n);
    if (i >= 0 && spell_set_has(s, s->entries.v[i].flags, s->f_forbidden)) { info->forbidden = true; return -1; }
    for (; i >= 0; i = s->entries.v[i].next) {
        const Entry *e = &s->entries.v[i];
        if (!spell_set_has(s, e->flags, s->f_need_affix) && !spell_set_has(s, e->flags, s->f_only_compound) && !(info->first_large && e->hidden)) break;
    }
    if (i >= 0) return info->suggesting && spell_set_has(s, s->entries.v[i].flags, s->f_no_suggest) ? -1 : i;
    Form f = try_affixes(s, w, n, 0, ALONE);
    if (f.root >= 0 && ((spell_set_has(s, s->entries.v[f.root].flags, s->f_only_compound)) || (info->first_large && s->entries.v[f.root].hidden))) f = no_form;
    if (f.root >= 0) {
        if (spell_set_has(s, s->entries.v[f.root].flags, s->f_forbidden)) { info->forbidden = true; return -1; }
        return info->suggesting && spell_set_has(s, s->entries.v[f.root].flags, s->f_no_suggest) ? -1 : f.root;
    }
    if (s->f_compound || s->f_begin) {
        Cpd c = {.s = s, .w = w, .n = n, .original_case = info->original_case, .budget = info->suggesting ? 200 : 5000};
        // Three parts and more are only believed when the word is not simply mistyped
        c.two = true;
        i = compound(&c, 0, 0);
        if (i < 0 && !info->suggesting) {
            memset(c.failed, 0, sizeof c.failed);
            c.two = c.stop = false;
            i = compound(&c, 0, 0);
            if (i >= 0 && !(*w >= '0' && *w <= '9') && near_word(s, w, n)) i = -1;
        }
        if (i >= 0) { info->compound = true; return i; }
    }
    for (int k = 0; k < s->rules.n; k++) {
        RuleRun r = {.s = s, .w = w, .n = n, .r = &s->rules.v[k], .budget = 5000};
        if (!rule_match(&r, 0, 0)) continue;
        info->compound = true;
        return s->entries.n; // a word without a root of its own
    }
    return -1;
}
static bool keeps_case(const Speller *s, i32 root) { return root >= 0 && root < s->entries.n && spell_set_has(s, s->entries.v[root].flags, s->f_keep_case); }

// ── Capitals ────────────────────────────────────────────────────
static i32 check_sharps(const Speller *s, char *w, size_t n, size_t from, int depth, Info *info) { // STRASSE: each ss may have been ß
    char *p = from < n && depth < 6 ? memmem(w + from, n - from, "ss", 2) : NULL;
    if (!p) return depth ? check_word(s, w, n, info) : -1;
    memcpy(p, "ß", 2);
    i32 r = check_sharps(s, w, n, (size_t)(p - w) + 2, depth + 1, info);
    if (r >= 0) return r;
    memcpy(p, "ss", 2);
    return check_sharps(s, w, n, (size_t)(p - w) + 2, depth, info) >= 0 ? 0 : depth ? check_word(s, w, n, info) : -1;
}
static i32 check_dotted(const Speller *s, char *w, size_t n, bool dot, Info *info) { // with the dot of an abbreviation, too
    i32 r = check_word(s, w, n, info);
    if (r >= 0 || !dot) return r;
    w[n] = '.';
    r = check_word(s, w, n + 1, info);
    w[n] = 0;
    return r;
}
static bool check_cased(const Speller *s, const char *word, size_t n, bool dot, Info *info) {
    char w[4 * MAX_WORD + 16], low[4 * MAX_WORD + 16];
    Casing how = spell_casing(word, n);
    memcpy(w, word, n);
    w[n] = 0;
    if (how == CASE_LOWER || how == CASE_MIXED || how == CASE_MIXED_FIRST) {
        info->original_case = how != CASE_LOWER;
        return check_dotted(s, w, n, dot, info) >= 0;
    }
    info->original_case = true;
    size_t k;
    if (how == CASE_ALL) {
        if (check_dotted(s, w, n, dot, info) >= 0) return true;
        k = spell_lower(word, n, low);
        char *mark = strchr(low, '\'');
        if (mark && mark[1]) { // SANT'ELIA: Sant'Elia
            char t[4 * MAX_WORD + 16];
            size_t head = (size_t)(mark + 1 - low), m;
            memcpy(t, low, head);
            m = head + spell_title(low + head, k - head, t + head);
            if (check_word(s, t, m, info) >= 0) return true;
            m = spell_title(t, m, w);
            if (check_word(s, w, m, info) >= 0) return true;
        }
        if (s->sharps && memmem(low, k, "ss", 2)) {
            char t[4 * MAX_WORD + 16];
            for (int title = 0; title < 2; title++) {
                size_t m = title ? spell_title(low, k, t) : (memcpy(t, low, k + 1), k);
                if (check_sharps(s, t, m, 0, 0, info) >= 0) return true;
                if (dot) { t[m] = '.'; if (check_sharps(s, t, m + 1, 0, 0, info) >= 0) return true; }
            }
        }
        n = spell_title(low, k, w);
    }
    // As a name, or as the first word of a sentence
    info->first_large = how == CASE_FIRST;
    i32 r = check_word(s, w, n, info);
    info->first_large = false;
    if (info->forbidden) return false;
    if (r >= 0 && !(how == CASE_ALL && keeps_case(s, r))) return true;
    k = spell_lower(w, n, low);
    r = check_word(s, low, k, info);
    if (r < 0 && dot) {
        low[k] = '.';
        r = check_word(s, low, k + 1, info);
        low[k] = 0;
        if (r < 0) {
            info->first_large = how == CASE_FIRST;
            w[n] = '.';
            r = check_word(s, w, n + 1, info);
            info->first_large = false;
            return r >= 0 && !(how == CASE_ALL && keeps_case(s, r));
        }
    }
    if (r >= 0 && keeps_case(s, r) && (how == CASE_ALL || !(s->sharps && strstr(low, "ß")))) return false;
    return r >= 0;
}

// ── The whole ───────────────────────────────────────────────────
static bool is_number(const char *w, size_t n) { // 12, 3.14, 1,000.50, 2026-12-24
    bool digit = false, any = false;
    for (size_t i = 0; i < n; i++) {
        if (w[i] >= '0' && w[i] <= '9') digit = any = true;
        else if ((w[i] == '.' || w[i] == ',' || w[i] == '-') && digit) digit = false;
        else return false;
    }
    return any && digit;
}
static int check_broken(const Speller *s, const char *w, size_t n, bool suggesting, int depth) { // like speller_judge
    while (n && *w == ' ') w++, n--;
    size_t dots = 0;
    while (n && w[n - 1] == '.') n--, dots++;
    if (!n) return 1;
    if (n > MAX_WORD) return 0;
    if (is_number(w, n)) return 1;
    Info info = {.suggesting = suggesting};
    if (check_cased(s, w, n, dots > 0, &info)) return info.compound ? 2 : 1;
    if (depth > 10) return 0;
    int marks = 0;
    for (int i = 0; i < s->breaks.n; i++) {
        const char *b = s->breaks.v[i];
        size_t k = strlen(b);
        for (const char *p = w; k && (p = memmem(p, n - (size_t)(p - w), b, k)); p += k) marks++;
    }
    if (marks >= 10) return 0;
    for (int i = 0; i < s->breaks.n; i++) { // at the ends
        const char *b = s->breaks.v[i];
        size_t k = strlen(b);
        if (k < 2 || k > n) continue;
        if (*b == '^' && !memcmp(w, b + 1, k - 1) && check_broken(s, w + k - 1, n - k + 1, suggesting, depth + 1)) return 2;
        if (b[k - 1] == '$' && !memcmp(w + n - k + 1, b, k - 1) && check_broken(s, w, n - k + 1, suggesting, depth + 1)) return 2;
    }
    for (int second = 1; second >= 0; second--) // at the second place first: well-to-do may hold a word with a dash
        for (int i = 0; i < s->breaks.n; i++) {
            const char *b = s->breaks.v[i], *p = memmem(w, n, b, strlen(b));
            size_t k = strlen(b);
            if (!p || p == w || (size_t)(p - w) >= n - k) continue;
            if (second) { const char *q = memmem(p + 1, n - (size_t)(p + 1 - w), b, k); if (q && (size_t)(q - w) < n - k) p = q; }
            if (check_broken(s, p + k, n - (size_t)(p - w) - k, suggesting, depth + 1) && check_broken(s, w, (size_t)(p - w), suggesting, depth + 1)) return 2;
        }
    return 0;
}
static size_t convert(const Speller *s, const char *w, size_t n, char *out, size_t room) { // ICONV and IGNORE
    size_t k = 0;
    for (size_t i = 0; i < n && k + 8 < room;) {
        const Swap *best = NULL;
        size_t len = 0;
        for (int c = 0; c < s->iconv.n; c++) {
            const Swap *r = &s->iconv.v[c];
            size_t m = strlen(r->from);
            if (m > len && m <= n - i && !memcmp(w + i, r->from, m) && !(r->start && i) && !(r->end && i + m != n) && k + strlen(r->to) + 8 < room) best = r, len = m;
        }
        if (best) { memcpy(out + k, best->to, strlen(best->to)); k += strlen(best->to); i += len; continue; }
        const char *p = w + i;
        u32 cp = utf8_next(&p, w + n);
        bool skip = false;
        for (int c = 0; c < s->n_ignore; c++) skip |= s->ignore[c] == cp;
        if (!skip) { memcpy(out + k, w + i, (size_t)(p - w) - i); k += (size_t)(p - w) - i; }
        i = (size_t)(p - w);
    }
    out[k] = 0;
    return k;
}
static int check(const Speller *s, const char *w, size_t n, bool suggesting) {
    char t[2 * MAX_WORD];
    if (n > MAX_WORD || !spell_valid(w, n)) return 0;
    if (s->iconv.n || s->n_ignore) { n = convert(s, w, n, t, sizeof t); w = t; }
    return check_broken(s, w, n, suggesting, 0);
}
bool speller_check(const Speller *s, const char *w, size_t n) { return check(s, w, n, false); }
int speller_judge(const Speller *s, const char *w, size_t n) { return check(s, w, n, true); }
