// OpenType layout: GSUB replaces glyphs, GPOS places them. Lookups run over the
// glyphs in reading order, for right-to-left text too.
#include "font/font_i.h"
#include <math.h>

enum { MAX_CONTEXT = 64, MAX_NEST = 8, LF_IGNORE = 0x0E, LF_IGNORE_MARKS = 0x08 };

typedef struct {
    Face *f;
    Plan *p;
    Shape *s;
    Tab table, lookups;
    bool pos;
    // The lookup that runs now
    int flags, set;      // lookup flags; mark filtering set, or -1
    u32 mask;
    bool zwnj, zwj, per_syl;
    int i;               // the glyph it stands at
    int nest;
    bool dry;            // only ask whether it would match
} Ctx;

// ── Common tables ───────────────────────────────────────────────
static int coverage_find(Tab c, int g) {
    int fmt = t16(c, 0), lo = 0, hi = t16(c, 2);
    while (lo < hi) {
        int mid = (lo + hi) / 2;
        if (fmt == 1) {
            int v = t16(c, 4 + 2 * (u32)mid);
            if (v == g) return mid;
            if (v < g) lo = mid + 1; else hi = mid;
        } else {
            u32 r = 4 + 6 * (u32)mid;
            if (g < t16(c, r)) hi = mid;
            else if (g > t16(c, r + 2)) lo = mid + 1;
            else return r + 6 <= c.n ? (t16(c, r + 4) + g - t16(c, r)) & 0xFFFF : -1;
        }
    }
    return -1;
}
static int class_find(Tab c, int g) {
    if (t16(c, 0) == 1) {
        int a = t16(c, 2), n = t16(c, 4);
        return g >= a && g < a + n ? t16(c, 6 + 2 * (u32)(g - a)) : 0;
    }
    int lo = 0, hi = t16(c, 2);
    while (lo < hi) {
        int mid = (lo + hi) / 2;
        u32 r = 4 + 6 * (u32)mid;
        if (g < t16(c, r)) hi = mid;
        else if (g > t16(c, r + 2)) lo = mid + 1;
        else return t16(c, r + 4);
    }
    return 0;
}
// The same letters meet the same tables again and again: remember the answers
typedef struct { const u8 *p; int glyph, value; } Memo;
static Memo cov_memo[4096], cls_memo[4096];
static Memo *memo_at(Memo *m, Tab c, int g) { return &m[((uintptr_t)c.p * 31 ^ (u32)g * 0x9E3779B1u >> 16) & 4095]; }
static int coverage(Tab c, int g) {
    if (!c.p) return -1;
    Memo *m = memo_at(cov_memo, c, g);
    if (m->p != c.p || m->glyph != g) *m = (Memo){c.p, g, coverage_find(c, g)};
    return m->value;
}
static int class_of(Tab c, int g) {
    if (!c.p) return 0;
    Memo *m = memo_at(cls_memo, c, g);
    if (m->p != c.p || m->glyph != g) *m = (Memo){c.p, g, class_find(c, g)};
    return m->value;
}
void layout_forget(void) { memset(cov_memo, 0, sizeof cov_memo); memset(cls_memo, 0, sizeof cls_memo); }
void layout_props(Face *f, Item *it) {
    Tab classes = toff16(f->gdef, 4);
    if (classes.n) {
        it->gclass = (u8)MIN(class_of(classes, it->glyph), 4);
        it->attach_class = it->gclass == 3 ? (u8)class_of(toff16(f->gdef, 10), it->glyph) : 0;
    } else {
        it->gclass = (uni(it->cp)->flags & UF_MN) && !it->ignorable ? 3 : 1;
        it->attach_class = 0;
    }
}
static int mark_set(Tab gdef, int set, int g) {
    if (t16(gdef, 2) < 2) return -1;
    Tab sets = toff16(gdef, 12);
    return set < t16(sets, 2) ? coverage(toff32(sets, 4 + 4 * (u32)set), g) : -1;
}

// ── Which glyphs a lookup looks past ────────────────────────────
static bool sees(const Ctx *c, const Item *it) {
    static const u8 bit[5] = {0, 2, 4, 8, 0};
    if (bit[it->gclass] & c->flags) return false;
    if (it->gclass != 3) return true;
    if (c->flags & 0x10) return mark_set(c->f->gdef, c->set, it->glyph) >= 0;
    if (c->flags & 0xFF00) return c->flags >> 8 == it->attach_class;
    return true;
}
typedef bool (*MatchFn)(Tab data, int value, int glyph);
static bool match_glyph(Tab d, int v, int g) { (void)d; return v == g; }
static bool match_class(Tab d, int v, int g) { return class_of(d, g) == v; }
static bool match_cover(Tab d, int off, int g) { return off && coverage(tsub(d, (u32)off), g) >= 0; }

// The next glyph from `at` in direction dir, that has to match; -1 when it does not
static int step(const Ctx *c, int at, int dir, bool context, MatchFn fn, Tab data, int value) {
    const Item *v = c->s->it.v;
    int syl = c->per_syl ? v[c->i].syl : 0;
    bool past_zwnj = c->pos || (context && c->zwnj), past_zwj = context || c->zwj;
    for (int i = at + dir; i >= 0 && i < c->s->it.n && c->s->ops > 0; i += dir) {
        const Item *it = &v[i];
        c->s->ops--;
        if (!sees(c, it)) continue;
        bool may_skip = it->ignorable && !it->subst && (c->pos || !it->hidden) && (past_zwnj || it->cp != 0x200C) && (past_zwj || it->cp != 0x200D);
        bool ok = (context || (it->mask & c->mask)) && (!syl || syl == it->syl);
        if (ok && fn) ok = fn(data, value, it->glyph);
        else if (ok && may_skip) continue; // anything will do, but not this
        if (ok) return i;
        if (!may_skip) return -1;
    }
    return -1;
}
static int comps_of(const Item *it) { return it->gclass == 2 && it->lig_id && !it->lig_comp ? MAX(1, it->lig_n) : 1; }

// Positions of a sequence whose first glyph is the current one
static bool match_input(Ctx *c, int n, Tab values, MatchFn fn, Tab data, int *at, int *total) {
    if (n < 1 || n > MAX_CONTEXT || 2 * (u32)(n - 1) > values.n) return false;
    const Item *v = c->s->it.v, *first = &v[c->i];
    int comps = comps_of(first), base_ok = -1;
    at[0] = c->i;
    for (int k = 1; k < n; k++) {
        int i = step(c, at[k - 1], 1, false, fn, data, t16(values, 2 * (u32)(k - 1)));
        if (i < 0) return false;
        at[k] = i;
        if (first->lig_id && first->lig_comp) {
            // Marks on one part of a ligature go together, not with those of another part
            if (first->lig_id != v[i].lig_id || first->lig_comp != v[i].lig_comp) {
                if (base_ok < 0) {
                    int j = c->i;
                    while (j && v[j - 1].lig_id == first->lig_id && v[j - 1].lig_comp) j--;
                    base_ok = j && v[j - 1].lig_id == first->lig_id && !sees(c, &v[j - 1]);
                }
                if (!base_ok) return false;
            }
        } else if (v[i].lig_id && v[i].lig_comp && v[i].lig_id != first->lig_id) return false;
        comps += comps_of(&v[i]);
    }
    if (total) *total = comps;
    return true;
}
static bool match_context(const Ctx *c, int from, int dir, int n, Tab values, MatchFn fn, Tab data) {
    if (2 * (u32)n > values.n) return false;
    for (int k = 0; k < n; k++) if ((from = step(c, from, dir, true, fn, data, t16(values, 2 * (u32)k))) < 0) return false;
    return true;
}

// ── Changing the glyphs ─────────────────────────────────────────
static void merge(Shape *s, int a, int b) { // [a, b] become one cluster
    Item *v = s->it.v;
    b = MIN(b, s->it.n - 1);
    while (a > 0 && v[a - 1].byte == v[a].byte) a--;
    while (b + 1 < s->it.n && v[b + 1].byte == v[b].byte) b++;
    int lo = v[a].byte;
    for (int i = a; i <= b; i++) lo = MIN(lo, v[i].byte);
    for (int i = a; i <= b; i++) v[i].byte = lo;
}
static void set_glyph(Ctx *c, Item *it, int g, int guess) { // guess: its class where the font does not say
    it->glyph = (u16)g;
    it->subst = true;
    if (toff16(c->f->gdef, 4).n) layout_props(c->f, it);
    else if (guess) it->gclass = (u8)guess;
}
static void drop(Shape *s, int i) { vec_del(&s->it, i); }

static bool sub_multiple(Ctx *c, Tab seq) {
    Shape *s = c->s;
    int n = t16(seq, 0), i = c->i;
    if (2 * (u32)n + 2 > seq.n || s->it.n + n > s->most) return false;
    if (n == 0) {
        if (s->it.n > 1) merge(s, i ? i - 1 : 0, i ? i : 1);
        drop(s, i);
        return true;
    }
    if (n == 1) { set_glyph(c, &s->it.v[i], t16(seq, 2), 0); c->i++; return true; }
    Item one = s->it.v[i];
    int guess = one.gclass == 2 ? 1 : 0;
    (void)vec_room(&s->it, n);
    memmove(s->it.v + i + n, s->it.v + i + 1, (size_t)(s->it.n - i - 1) * sizeof *s->it.v);
    s->it.n += n - 1;
    for (int k = 0; k < n; k++) {
        Item *t = &s->it.v[i + k];
        *t = one;
        set_glyph(c, t, t16(seq, 2 + 2 * (u32)k), guess);
        t->multiplied = true;
        if (!one.lig_id) t->lig_comp = (u8)MIN(k, 255);
    }
    c->i += n;
    return true;
}
static int next_lig(Shape *s) { return s->lig_ids = s->lig_ids % 255 + 1; }
static void ligate(Ctx *c, int n, const int *at, int glyph, int total) {
    Shape *s = c->s;
    Item *v = s->it.v;
    merge(s, at[0], at[n - 1]);
    bool base = v[at[0]].gclass == 1, mark = v[at[0]].gclass == 3;
    for (int k = 1; k < n; k++) if (v[at[k]].gclass != 3) base = mark = false;
    bool real = !base && !mark;
    int id = real ? next_lig(s) : 0, last_id = v[at[0]].lig_id, last_n = comps_of(&v[at[0]]), so_far = last_n;
    if (real) v[at[0]].lig_id = (u8)id, v[at[0]].lig_comp = 0, v[at[0]].lig_n = (u8)MIN(total, 255);
    set_glyph(c, &v[at[0]], glyph, real ? 2 : 0);
    v[at[0]].ligated = true;
    v[at[0]].multiplied = false;
#define MARK_ON(m) do { int k_ = (m)->lig_comp ? (m)->lig_comp : last_n; \
        (m)->lig_id = (u8)id; (m)->lig_comp = (u8)MIN(255, so_far - last_n + MIN(k_, last_n)); } while (0)
    int to = at[0] + 1; // glyphs in between stay, and learn which part they belong to
    for (int k = 1; k < n; k++) {
        for (int i = at[k - 1] + 1; i < at[k]; i++) { if (real) MARK_ON(&v[i]); v[to++] = v[i]; }
        last_id = v[at[k]].lig_id;
        last_n = comps_of(&v[at[k]]);
        so_far += last_n;
    }
    int from = at[n - 1] + 1;
    if (!mark && last_id) for (int i = from; i < s->it.n && v[i].lig_id == last_id && v[i].lig_comp; i++) if (real) MARK_ON(&v[i]);
#undef MARK_ON
    memmove(v + to, v + from, (size_t)(s->it.n - from) * sizeof *v);
    s->it.n -= from - to;
    c->i = to;
}

// ── Contexts, for both tables ───────────────────────────────────
static bool apply_one(Ctx *c, int lookup);
static bool apply_records(Ctx *c, int n, int *at, Tab recs, int nrec) {
    if (c->dry) return true;
    int end = at[n - 1] + 1;
    for (int r = 0; r < nrec && c->s->ops > 0; r++) {
        int k = t16(recs, 4 * (u32)r), before = c->s->it.n;
        if (k >= n || at[k] >= before) continue;
        c->i = at[k];
        if (!apply_one(c, t16(recs, 4 * (u32)r + 2))) continue;
        int delta = c->s->it.n - before;
        if (!delta) continue;
        end += delta;
        if (end < at[k]) delta += at[k] - end, end = at[k];
        int next = k + 1;
        if (delta > 0) { if (delta + n > MAX_CONTEXT) break; }
        else { delta = MAX(delta, next - n); next -= delta; }
        memmove(at + next + delta, at + next, (size_t)(n - next) * sizeof *at);
        next += delta;
        n += delta;
        for (int j = k + 1; j < next; j++) at[j] = at[j - 1] + 1;
        for (; next < n; next++) at[next] += delta;
    }
    c->i = end;
    return true;
}
static bool rule_set(Ctx *c, Tab set, bool chain, MatchFn fn, Tab back_cls, Tab in_cls, Tab ahead_cls) {
    int n = t16(set, 0), at[MAX_CONTEXT + 1];
    for (int k = 0; k < n && c->s->ops-- > 0; k++) {
        Tab r = toff16(set, 2 + 2 * (u32)k), none = {0};
        if (!r.n) continue;
        if (!chain) {
            int len = t16(r, 0), nrec = t16(r, 2);
            if (len && match_input(c, len, tsub(r, 4), fn, in_cls, at, NULL)) return apply_records(c, len, at, tsub(r, 4 + 2 * (u32)(len - 1)), nrec);
            continue;
        }
        int nb = t16(r, 0);
        Tab back = tsub(r, 2), q = tsub(r, 2 + 2 * (u32)nb);
        int len = t16(q, 0);
        if (!len) continue;
        Tab in = tsub(q, 2), a = tsub(q, 2 + 2 * (u32)(len - 1));
        int na = t16(a, 0);
        Tab ahead = tsub(a, 2), recs = tsub(a, 2 + 2 * (u32)na);
        if ((nb && !back.n) || (na && !ahead.n)) continue;
        if (!match_input(c, len, len > 1 ? in : none, fn, in_cls, at, NULL)) continue;
        if (!match_context(c, c->i, -1, nb, back, fn, back_cls) || !match_context(c, at[len - 1], 1, na, ahead, fn, ahead_cls)) continue;
        return apply_records(c, len, at, tsub(recs, 2), t16(recs, 0));
    }
    return false;
}
static bool apply_context(Ctx *c, Tab t, bool chain) {
    int g = c->s->it.v[c->i].glyph, fmt = t16(t, 0), at[MAX_CONTEXT + 1];
    Tab none = {0};
    if (fmt == 1) {
        int k = coverage(toff16(t, 2), g);
        return k >= 0 && k < t16(t, 4) && rule_set(c, toff16(t, 6 + 2 * (u32)k), chain, match_glyph, none, none, none);
    }
    if (fmt == 2) {
        if (coverage(toff16(t, 2), g) < 0) return false;
        if (!chain) {
            Tab cls = toff16(t, 4);
            int k = class_of(cls, g);
            return k < t16(t, 6) && rule_set(c, toff16(t, 8 + 2 * (u32)k), false, match_class, none, cls, none);
        }
        Tab in = toff16(t, 6);
        int k = class_of(in, g);
        return k < t16(t, 10) && rule_set(c, toff16(t, 12 + 2 * (u32)k), true, match_class, toff16(t, 4), in, toff16(t, 8));
    }
    if (fmt != 3) return false;
    if (!chain) {
        int n = t16(t, 2), nrec = t16(t, 4);
        if (!n || !match_cover(t, t16(t, 6), g) || !match_input(c, n, tsub(t, 8), match_cover, t, at, NULL)) return false;
        return apply_records(c, n, at, tsub(t, 6 + 2 * (u32)n), nrec);
    }
    u32 nb = t16(t, 2), o = 4 + 2 * nb, n = t16(t, o), a = o + 2 + 2 * n, na = t16(t, a), r = a + 2 + 2 * na;
    if (!n || !match_cover(t, t16(t, o + 2), g) || !match_input(c, (int)n, tsub(t, o + 4), match_cover, t, at, NULL)) return false;
    if (!match_context(c, c->i, -1, (int)nb, tsub(t, 4), match_cover, t) || !match_context(c, at[n - 1], 1, (int)na, tsub(t, a + 2), match_cover, t)) return false;
    return apply_records(c, (int)n, at, tsub(t, r + 2), t16(t, r));
}

// ── Substitution ────────────────────────────────────────────────
static bool apply_ligature(Ctx *c, Tab set) {
    int n = t16(set, 0), at[MAX_CONTEXT + 1], total, next = -1; // next: the glyph that has to be the second part
    int j = c->i + 1;
    while (j < c->s->it.n && !sees(c, &c->s->it.v[j])) j++, c->s->ops--;
    if (j < c->s->it.n && !c->s->it.v[j].ignorable) next = c->s->it.v[j].glyph;
    for (int k = 0; k < n; k++) {
        Tab l = toff16(set, 2 + 2 * (u32)k);
        int len = t16(l, 2);
        if (len > 1 && (j == c->s->it.n || (next >= 0 && t16(l, 4) != next))) continue; // the usual end, quickly
        if (c->s->ops-- <= 0) break;
        if (!len || !l.n) continue;
        if (len == 1) { if (!c->dry) set_glyph(c, &c->s->it.v[c->i++], t16(l, 0), 0); return true; }
        if (!match_input(c, len, tsub(l, 4), match_glyph, (Tab){0}, at, &total)) continue;
        if (!c->dry) ligate(c, len, at, t16(l, 0), total);
        return true;
    }
    return false;
}
static bool apply_sub(Ctx *c, int type, Tab t) {
    Item *it = &c->s->it.v[c->i];
    int g = it->glyph, fmt = t16(t, 0);
    if (type == 5 || type == 6) return apply_context(c, t, type == 6);
    int k = coverage(toff16(t, 2), g);
    if (k < 0) return false;
    switch (type) {
    case 1: {
        int to = fmt == 1 ? (g + ts16(t, 4)) & 0xFFFF : k < t16(t, 4) ? t16(t, 6 + 2 * (u32)k) : -1;
        if (to < 0 || fmt > 2) return false;
        if (!c->dry) set_glyph(c, it, to, 0), c->i++;
        return true; }
    case 2: { Tab seq = k < t16(t, 4) ? toff16(t, 6 + 2 * (u32)k) : (Tab){0}; return seq.n && (c->dry || sub_multiple(c, seq)); }
    case 3: {
        Tab alt = k < t16(t, 4) ? toff16(t, 6 + 2 * (u32)k) : (Tab){0};
        if (!t16(alt, 0)) return false;
        if (!c->dry) set_glyph(c, it, t16(alt, 2), 0), c->i++;
        return true; }
    case 4: return k < t16(t, 4) && apply_ligature(c, toff16(t, 6 + 2 * (u32)k));
    case 8: {
        u32 nb = t16(t, 4), a = 6 + 2 * nb, na = t16(t, a), s = a + 2 + 2 * na;
        if (c->nest > 1 || k >= t16(t, s)) return false;
        if (!match_context(c, c->i, -1, (int)nb, tsub(t, 6), match_cover, t) || !match_context(c, c->i, 1, (int)na, tsub(t, a + 2), match_cover, t)) return false;
        if (!c->dry) set_glyph(c, it, t16(t, s + 2 + 2 * (u32)k), 0);
        return true; }
    }
    return false;
}

// ── Position ────────────────────────────────────────────────────
static float device(Ctx *c, Tab base, u32 at) {
    Tab d = toff16(base, at);
    if (!c->p->coord.n || t16(d, 4) != 0x8000 || t16(c->f->gdef, 2) < 3) return 0;
    return roundf(store_delta(toff32(c->f->gdef, 14), &c->p->coord, t16(d, 0), t16(d, 2)));
}
static void add_value(Ctx *c, Tab base, u32 at, int fmt, Item *it) {
    if (fmt & 1) it->dx += ts16(base, at), at += 2;
    if (fmt & 2) it->dy += ts16(base, at), at += 2;
    if (fmt & 4) it->adv += ts16(base, at), at += 2;
    if (fmt & 8) at += 2;
    if (!(fmt & 0x70)) return;
    if (fmt & 16) it->dx += device(c, base, at), at += 2;
    if (fmt & 32) it->dy += device(c, base, at), at += 2;
    if (fmt & 64) it->adv += device(c, base, at);
}
static void anchor(Ctx *c, Tab a, float *x, float *y) {
    *x = ts16(a, 2); *y = ts16(a, 4);
    if (t16(a, 0) == 3) *x += device(c, a, 6), *y += device(c, a, 8);
}
static u32 value_size(int fmt) { return 2 * (u32)__builtin_popcount((unsigned)fmt & 0xFF); }
static bool apply_pair(Ctx *c, Tab t) {
    Item *v = c->s->it.v;
    int k = coverage(toff16(t, 2), v[c->i].glyph);
    if (k < 0) return false;
    int j = step(c, c->i, 1, false, NULL, t, 0);
    if (j < 0) return false;
    int f1 = t16(t, 4), f2 = t16(t, 6), b = v[j].glyph;
    u32 s1 = value_size(f1), size = s1 + value_size(f2), r;
    Tab base = t;
    if (t16(t, 0) == 1) {
        base = k < t16(t, 8) ? toff16(t, 10 + 2 * (u32)k) : (Tab){0};
        int lo = 0, hi = t16(base, 0);
        for (;;) {
            if (lo >= hi) return false;
            int mid = (lo + hi) / 2;
            r = 2 + (2 + size) * (u32)mid;
            int g = t16(base, r);
            if (g == b) break;
            if (g < b) lo = mid + 1; else hi = mid;
        }
        r += 2;
    } else if (t16(t, 0) == 2) {
        int c1 = class_of(toff16(t, 8), v[c->i].glyph), c2 = class_of(toff16(t, 10), b), n1 = t16(t, 12), n2 = t16(t, 14);
        if (c1 >= n1 || c2 >= n2) return false;
        r = 16 + size * ((u32)c1 * (u32)n2 + (u32)c2);
    } else return false;
    add_value(c, base, r, f1, &v[c->i]);
    add_value(c, base, r + s1, f2, &v[j]);
    c->i = j + (f2 != 0);
    return true;
}
static void unchain(Item *v, int n, int i, int parent, int depth) { // turns round a chain of cursive joins
    int to = v[i].attach;
    if (!to || v[i].attach_kind != 2) return;
    v[i].attach = 0;
    int j = i + to;
    if (j == parent || j < 0 || j >= n || depth > 256) return;
    unchain(v, n, j, parent, depth + 1);
    v[j].dy = -v[i].dy;
    v[j].attach = (i16)-to;
    v[j].attach_kind = 2;
}
static bool apply_cursive(Ctx *c, Tab t) {
    Item *v = c->s->it.v;
    int j = c->i, k = coverage(toff16(t, 2), v[j].glyph);
    Tab entry = k >= 0 && k < t16(t, 4) ? toff16(t, 6 + 4 * (u32)k) : (Tab){0};
    if (!entry.n) return false;
    int i = step(c, j, -1, false, NULL, t, 0);
    if (i < 0) return false;
    k = coverage(toff16(t, 2), v[i].glyph);
    Tab leave = k >= 0 && k < t16(t, 4) ? toff16(t, 8 + 4 * (u32)k) : (Tab){0};
    if (!leave.n) return false;
    float ex, ey, nx, ny;
    anchor(c, leave, &ex, &ey);
    anchor(c, entry, &nx, &ny);
    if (!c->s->rtl) {
        v[i].adv = ex + v[i].dx;
        float d = nx + v[j].dx;
        v[j].adv -= d; v[j].dx -= d;
    } else {
        float d = ex + v[i].dx;
        v[i].adv -= d; v[i].dx -= d;
        v[j].adv = nx + v[j].dx;
    }
    int child = i, parent = j;
    float dy = ny - ey;
    if (!(c->flags & 1)) child = j, parent = i, dy = -dy;
    unchain(v, c->s->it.n, child, parent, 0);
    v[child].attach_kind = 2;
    v[child].attach = (i16)(parent - child);
    v[child].dy = dy;
    if (v[parent].attach == -v[child].attach && v[parent].attach) v[parent].attach = 0, v[parent].dy = 0;
    c->i++;
    return true;
}
static bool hang(Ctx *c, Tab marks, int k, Tab row, int classes, int on) { // the mark at i on the glyph at `on`
    if (k >= t16(marks, 0)) return false;
    int cls = t16(marks, 2 + 4 * (u32)k);
    if (cls >= classes) return false;
    Tab ma = toff16(marks, 4 + 4 * (u32)k);
    if (!ma.n) return false;
    Item *it = &c->s->it.v[c->i];
    float mx, my, bx, by;
    if (!row.n) return false;
    anchor(c, ma, &mx, &my);
    anchor(c, row, &bx, &by);
    it->dx = bx - mx;
    it->dy = by - my;
    it->attach_kind = 1;
    it->attach = (i16)(on - c->i);
    c->i++;
    return true;
}
static bool apply_mark(Ctx *c, int type, Tab t) {
    Item *v = c->s->it.v, *m = &v[c->i];
    int k = coverage(toff16(t, 2), m->glyph), flags = c->flags, j = c->i;
    if (k < 0) return false;
    c->flags = type == 6 ? flags & ~LF_IGNORE : LF_IGNORE_MARKS;
    do j = step(c, j, -1, false, NULL, t, 0); // the first glyph of those that one became
    while (type == 4 && j > 0 && v[j].multiplied && v[j].lig_comp && !v[j].lig_id && v[j - 1].gclass != 3 && v[j - 1].multiplied && v[j - 1].lig_comp + 1 == v[j].lig_comp);
    c->flags = flags;
    if (j < 0) return false;
    if (type == 6) {
        if (v[j].gclass != 3) return false;
        int a = m->lig_id, b = v[j].lig_id, ca = m->lig_comp, cb = v[j].lig_comp;
        bool ok = a == b ? !a || ca == cb : (a && !ca) || (b && !cb);
        if (!ok) return false;
    }
    int on = coverage(toff16(t, 4), v[j].glyph), classes = t16(t, 6);
    if (on < 0) return false;
    Tab marks = toff16(t, 8), bases = toff16(t, 10);
    if (on >= t16(bases, 0) || k >= t16(marks, 0)) return false;
    u32 cls = t16(marks, 2 + 4 * (u32)k);
    if (type != 5) return hang(c, marks, k, toff16(bases, 2 + 2 * ((u32)on * (u32)classes + cls)), classes, j);
    Tab lig = toff16(bases, 2 + 2 * (u32)on);
    int n = t16(lig, 0);
    if (!n) return false;
    int part = v[j].lig_id && v[j].lig_id == m->lig_id && m->lig_comp ? MIN(n, m->lig_comp) - 1 : n - 1;
    return hang(c, marks, k, toff16(lig, 2 + 2 * ((u32)part * (u32)classes + cls)), classes, j);
}
static bool apply_pos(Ctx *c, int type, Tab t) {
    Item *it = &c->s->it.v[c->i];
    switch (type) {
    case 1: {
        int k = coverage(toff16(t, 2), it->glyph), fmt = t16(t, 4);
        if (k < 0) return false;
        if (t16(t, 0) == 1) add_value(c, t, 6, fmt, it);
        else if (k < t16(t, 6)) add_value(c, t, 8 + value_size(fmt) * (u32)k, fmt, it);
        else return false;
        c->i++;
        return true; }
    case 2: return apply_pair(c, t);
    case 3: return apply_cursive(c, t);
    case 4: case 5: case 6: return apply_mark(c, type, t);
    case 7: case 8: return apply_context(c, t, type == 8);
    }
    return false;
}

// ── Running lookups ─────────────────────────────────────────────
static Tab lookup_enter(Ctx *c, int lookup, int *type) {
    Tab lk = lookup < t16(c->lookups, 0) ? toff16(c->lookups, 2 + 2 * (u32)lookup) : (Tab){0};
    *type = t16(lk, 0);
    c->flags = t16(lk, 2);
    c->set = c->flags & 0x10 ? t16(lk, 6 + 2 * (u32)t16(lk, 4)) : -1;
    return lk;
}
static Tab subtable(const Ctx *c, Tab lk, int k, int *type) {
    Tab t = toff16(lk, 6 + 2 * (u32)k);
    if (*type != (c->pos ? 9 : 7)) return t;
    *type = t16(t, 2);
    return *type == (c->pos ? 9 : 7) ? (Tab){0} : toff32(t, 4);
}
static bool apply_subtables(Ctx *c, Tab lk, int type) {
    int n = t16(lk, 4);
    for (int k = 0; k < n && c->s->ops > 0; k++) {
        int ty = type;
        Tab t = subtable(c, lk, k, &ty);
        c->s->ops--;
        if (t.n && (c->pos ? apply_pos(c, ty, t) : apply_sub(c, ty, t))) return true;
    }
    return false;
}
static bool apply_one(Ctx *c, int lookup) { // called from a context, for the glyph at i
    if (c->nest >= MAX_NEST || c->s->ops-- <= 0) return false;
    int flags = c->flags, set = c->set, type;
    c->nest++;
    Tab lk = lookup_enter(c, lookup, &type);
    bool did = sees(c, &c->s->it.v[c->i]) && apply_subtables(c, lk, type);
    c->nest--;
    c->flags = flags;
    c->set = set;
    return did;
}
static u64 dig_bit(int g, int shift) { return (u64)1 << (g >> shift & 63); }
static void digest(Ctx *c, PlanLookup *l) {
    static const int shift[3] = {4, 0, 9};
    int type;
    Tab lk = lookup_enter(c, l->lookup, &type);
    int n = t16(lk, 4), *work = &c->p->dig_work;
    l->dug = true;
    for (int k = 0; k < n; k++) {
        int ty = type;
        Tab t = subtable(c, lk, k, &ty), cov;
        bool ctx = ty == (c->pos ? 7 : 5), chain = ty == (c->pos ? 8 : 6);
        if ((ctx || chain) && t16(t, 0) == 3) cov = toff16(t, ctx ? 6 : 6 + 2 * (u32)t16(t, 2));
        else cov = toff16(t, 2);
        int cn = MIN(t16(cov, 2), (int)(cov.n / 2)), fmt = t16(cov, 0);
        if ((*work -= cn + 1) < 0) { memset(l->dig, 0xFF, sizeof l->dig); return; }
        for (int i = 0; i < cn; i++) {
            int a = t16(cov, fmt == 1 ? 4 + 2 * (u32)i : 4 + 6 * (u32)i), b = fmt == 1 ? a : t16(cov, 6 + 6 * (u32)i);
            for (int d = 0; d < 3; d++) {
                if ((b >> shift[d]) - (a >> shift[d]) >= 63) { l->dig[d] = ~(u64)0; continue; }
                for (int g = a >> shift[d]; g <= b >> shift[d]; g++, --*work) l->dig[d] |= (u64)1 << (g & 63);
            }
        }
    }
}
static void run_lookup(Ctx *c, PlanLookup *l) {
    if (!l->dug) digest(c, l);
    int type;
    Tab lk = lookup_enter(c, l->lookup, &type);
    c->mask = l->mask; c->zwnj = l->zwnj; c->zwj = l->zwj; c->per_syl = l->per_syl;
    int real = type;
    if (!c->pos && type == 7) subtable(c, lk, 0, &real);
    Shape *s = c->s;
#define MAY(g) ((l->dig[0] & dig_bit(g, 4)) && (l->dig[1] & dig_bit(g, 0)) && (l->dig[2] & dig_bit(g, 9)))
    if (!c->pos && real == 8) {
        for (c->i = s->it.n - 1; c->i >= 0; c->i--) {
            Item *it = &s->it.v[c->i];
            if (MAY(it->glyph) && (it->mask & c->mask) && sees(c, it) && s->ops-- > 0) apply_subtables(c, lk, type);
        }
        return;
    }
    for (c->i = 0; c->i < s->it.n && s->ops > 0;) {
        Item *it = &s->it.v[c->i];
        int from = c->i, left = s->it.n - c->i;
        if (!MAY(it->glyph) || !(it->mask & c->mask) || !sees(c, it)) { c->i++; continue; }
        s->ops--;
        if (!apply_subtables(c, lk, type)) c->i = from + 1;
        else if (c->i <= from && s->it.n - c->i >= left) c->i = from + 1; // always onwards
    }
#undef MAY
}
static Ctx ctx_new(Face *f, Plan *p, Shape *s, bool pos) {
    Ctx c = {.f = f, .p = p, .s = s, .table = pos ? f->gpos : f->gsub, .pos = pos};
    c.lookups = toff16(c.table, 8);
    return c;
}
void layout_sub(Face *f, Plan *p, Shape *s, int stage) {
    Ctx c = ctx_new(f, p, s, false);
    for (int l = stage ? p->stage_end[stage - 1] : 0; l < p->stage_end[stage] && s->it.n; l++) run_lookup(&c, &p->sub.v[l]);
}
bool layout_would(Face *f, Plan *p, u32 mask, const u16 *glyphs, int n) {
    Item it[4] = {0};
    if (n > 4 || n < 1) return false;
    for (int i = 0; i < n; i++) it[i] = (Item){.glyph = glyphs[i], .mask = ~0u, .gclass = 0};
    Shape s = {.ops = 4000};
    s.it.v = it; s.it.n = n;
    Ctx c = ctx_new(f, p, &s, false);
    c.dry = true;
    c.mask = ~0u;
    for (int l = 0; l < p->sub.n; l++) {
        if (!(p->sub.v[l].mask & mask)) continue;
        int type;
        Tab lk = lookup_enter(&c, p->sub.v[l].lookup, &type);
        int subs = t16(lk, 4);
        c.flags = 0;
        for (int k = 0; k < subs; k++) {
            int ty = type;
            Tab t = subtable(&c, lk, k, &ty);
            c.i = 0;
            if (ty != 4) { if (n == 1 || ty == 5 || ty == 6) { if (apply_sub(&c, ty, t)) return true; } continue; }
            Tab set = {0};
            int cov = coverage(toff16(t, 2), glyphs[0]);
            if (cov >= 0 && cov < t16(t, 4)) set = toff16(t, 6 + 2 * (u32)cov);
            for (int q = 0; q < t16(set, 0); q++) { // the whole of it, no less
                Tab lig = toff16(set, 2 + 2 * (u32)q);
                bool same = t16(lig, 2) == n;
                for (int j = 1; j < n && same; j++) same = t16(lig, 2 + 2 * (u32)j) == glyphs[j];
                if (same) return true;
            }
        }
    }
    return false;
}

// ── The old kern table ──────────────────────────────────────────
static float kern_pair(Tab k, int a, int b) {
    int n = t16(k, 2);
    float sum = 0;
    u32 at = 4;
    for (int i = 0; i < n && i < 16; i++) {
        Tab t = tsub(k, at);
        u32 len = t16(t, 2), cov = t16(t, 4), want = (u32)a << 16 | (u32)b;
        if (cov >> 8 == 0 && (cov & 7) == 1) {
            u32 lo = 0, hi = MIN((u32)t16(t, 6), t.n / 6);
            while (lo < hi) {
                u32 mid = (lo + hi) / 2, v = t32(t, 14 + 6 * mid);
                if (v == want) { sum += ts16(t, 18 + 6 * mid); break; }
                if (v < want) lo = mid + 1; else hi = mid;
            }
        }
        at += MAX(len, 6u);
    }
    return sum;
}
static void old_kern(Ctx *c) {
    Item *v = c->s->it.v;
    c->flags = LF_IGNORE_MARKS;
    c->mask = ~0u;
    c->zwj = true;
    for (int i = 0; i < c->s->it.n;) {
        c->i = i;
        int j = step(c, i, 1, false, NULL, c->table, 0);
        if (j < 0) { i++; continue; }
        float k = kern_pair(c->f->kern, v[i].glyph, v[j].glyph), half = floorf(k / 2);
        v[i].adv += half;
        v[j].adv += k - half;
        v[j].dx += k - half;
        i = j;
    }
}

static void settle(Shape *s, int i, int depth) { // offsets become absolute
    Item *v = s->it.v, *it = &v[i];
    int to = it->attach, j = i + to;
    if (!to) return;
    it->attach = 0;
    if (j < 0 || j >= s->it.n || depth > 64) return;
    settle(s, j, depth + 1);
    it->dy += v[j].dy;
    if (it->attach_kind == 2) return;
    it->dx += v[j].dx;
    if (!s->rtl) for (int k = j; k < i; k++) it->dx -= v[k].adv;
    else for (int k = j + 1; k <= i; k++) it->dx += v[k].adv;
}
void layout_pos(Face *f, Plan *p, Shape *s) {
    Ctx c = ctx_new(f, p, s, true);
    for (int l = 0; l < p->pos.n; l++) run_lookup(&c, &p->pos.v[l]);
    if (p->kern_table) old_kern(&c);
    if (p->zero_marks) for (int i = 0; i < s->it.n; i++) {
        Item *it = &s->it.v[i];
        if (it->gclass != 3) continue;
        if (!f->gpos.n && !s->rtl) it->dx -= it->adv;
        it->adv = 0;
    }
    for (int i = 0; i < s->it.n; i++) settle(s, i, 0);
}

// ── Plans: which lookups run, for which script and features ─────
static int script_tags(int script, char out[4][5]) {
    static const struct { u8 script; char tag[5]; } newer[] = {
        {SC_DEVANAGARI, "dev2"}, {SC_BENGALI, "bng2"}, {SC_GURMUKHI, "gur2"}, {SC_GUJARATI, "gjr2"}, {SC_ORIYA, "ory2"},
        {SC_TAMIL, "tml2"}, {SC_TELUGU, "tel2"}, {SC_KANNADA, "knd2"}, {SC_MALAYALAM, "mlm2"}, {SC_MYANMAR, "mym2"},
    };
    int n = 0;
    for (int i = 0; i < COUNT(newer); i++) if (newer[i].script == script) strcpy(out[n++], newer[i].tag);
    strcpy(out[n], uni_script(script));
    out[n][0] = (char)(out[n][0] | 32);
    if (script == SC_HIRAGANA) strcpy(out[n], "kana");
    if (script == SC_LAO) strcpy(out[n], "lao ");
    if (script == SC_YI) strcpy(out[n], "yi  ");
    if (script == SC_NKO) strcpy(out[n], "nko ");
    if (script == SC_VAI) strcpy(out[n], "vai ");
    return n + 1;
}
static Tab find_script(Tab table, int script, bool *old_spec) {
    Tab list = toff16(table, 4);
    char tags[7][5];
    int n = script > SC_INHERITED ? script_tags(script, tags) : 0, own = n;
    strcpy(tags[n++], "DFLT"); strcpy(tags[n++], "dflt"); strcpy(tags[n++], "latn");
    int count = MIN(t16(list, 0), (int)(list.n / 6));
    for (int t = 0; t < n; t++)
        for (int i = 0; i < count; i++) {
            u32 r = 2 + 6 * (u32)i;
            if (r + 6 > list.n || memcmp(list.p + r, tags[t], 4)) continue;
            if (old_spec) *old_spec = t == own - 1;
            return toff16(list, r + 4);
        }
    return (Tab){0};
}
bool layout_knows(Face *f, int script) { // whether the font was made for it, not only for scripts in general
    bool own = false;
    Tab list = toff16(f->gsub, 4);
    char tags[4][5];
    for (int t = script_tags(script, tags) - 1; t >= 0; t--)
        for (int i = MIN(t16(list, 0), (int)(list.n / 6)) - 1; i >= 0; i--) {
            u32 r = 2 + 6 * (u32)i;
            own |= r + 6 <= list.n && !memcmp(list.p + r, tags[t], 4);
        }
    return own;
}
static Tab varied_features(Tab table, const Coord *c) { // replacements for features at this place on the axes
    if (t16(table, 2) < 1) return (Tab){0};
    Tab v = toff32(table, 10);
    u32 n = MIN(t32(v, 4), v.n / 8);
    for (u32 i = 0; i < n; i++) {
        Tab set = toff32(v, 8 + 8 * i);
        int conds = t16(set, 0);
        bool ok = true;
        for (int k = 0; k < conds && ok; k++) {
            Tab q = toff32(set, 2 + 4 * (u32)k);
            int axis = t16(q, 2);
            float at = axis < c->n ? c->at[axis] : 0;
            ok = t16(q, 0) == 1 && at >= tf2(q, 4) && at <= tf2(q, 6);
        }
        if (ok) return toff32(v, 12 + 8 * i);
    }
    return (Tab){0};
}
typedef Vec(PlanLookup) Lookups;
static int by_lookup(const void *a, const void *b) { return ((const PlanLookup *)a)->lookup - ((const PlanLookup *)b)->lookup; }
static void add_feature(Tab table, Tab varied, int index, const Feature *ft, Lookups *out) {
    Tab feats = toff16(table, 6), t = toff16(feats, 6 + 6 * (u32)index);
    int nv = t16(varied, 4);
    for (int i = 0; i < nv; i++) if (t16(varied, 6 + 6 * (u32)i) == index) t = toff32(varied, 8 + 6 * (u32)i);
    int n = MIN(t16(t, 2), (int)(t.n / 2));
    for (int i = 0; i < n && out->n < 4096; i++)
        vec_push(out, ((PlanLookup){.lookup = t16(t, 4 + 2 * (u32)i), .mask = ft->mask, .zwnj = !(ft->flags & FF_MANUAL_ZWNJ),
                                    .zwj = !(ft->flags & FF_MANUAL_ZWJ), .per_syl = ft->flags & FF_SYL}));
}
static void finish_stage(Lookups *l, int from) { // in the font's order, each lookup once
    if (l->n - from < 2) return;
    qsort(l->v + from, (size_t)(l->n - from), sizeof *l->v, by_lookup);
    int m = from;
    for (int i = from + 1; i < l->n; i++) {
        PlanLookup *a = &l->v[m], *b = &l->v[i];
        if (a->lookup != b->lookup) { l->v[++m] = *b; continue; }
        a->mask |= b->mask; a->zwnj &= b->zwnj; a->zwj &= b->zwj;
    }
    l->n = m + 1;
}
void plan_build(Face *f, Plan *p, const Feature *feat, int n) {
    bool kern_found = false;
    p->dig_work = 1 << 21;
    for (int pos = 0; pos < 2; pos++) {
        Tab table = pos ? f->gpos : f->gsub, script = find_script(table, p->script, pos ? NULL : &p->old_spec);
        Tab lang = toff16(script, 0), feats = toff16(table, 6), varied = varied_features(table, &p->coord);
        int count = MIN(t16(lang, 4), (int)(lang.n / 2)), must = t16(lang, 2), stage = 0;
        Lookups l = {0};
        for (int stages = pos ? 1 : MAX_STAGES; stage < stages; stage++) {
            int from = l.n;
            if (stage == (pos ? 0 : 1) && must != 0xFFFF && lang.n) add_feature(table, varied, must, &(Feature){.mask = 1}, &l);
            for (int k = 0; k < n; k++) {
                if (!!(feat[k].flags & FF_POS) != pos || (!pos && feat[k].stage != stage)) continue;
                for (int i = 0; i < count; i++) {
                    int ix = t16(lang, 6 + 2 * (u32)i);
                    u32 r = 2 + 6 * (u32)ix;
                    if (r + 6 > feats.n || memcmp(feats.p + r, feat[k].tag, 4)) continue;
                    add_feature(table, varied, ix, &feat[k], &l);
                    p->has |= feat[k].mask;
                    if (pos && !memcmp(feat[k].tag, "kern", 4)) kern_found = true;
                    if (pos && !memcmp(feat[k].tag, "mark", 4)) p->pos_marks = true;
                }
            }
            finish_stage(&l, from);
            if (!pos) p->stage_end[stage] = l.n;
        }
        if (pos) memcpy(&p->pos, &l, sizeof l); else memcpy(&p->sub, &l, sizeof l);
    }
    p->kern_table = !kern_found && f->kern.n && t16(f->kern, 0) == 0;
}
