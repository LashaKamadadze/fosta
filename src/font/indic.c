// The scripts of India: syllables are found, their parts put in the order they
// are drawn (left vowels before, RA above after), and shaped step by step, as
// Microsoft's description of OpenType for Indic scripts lays down.
#include "font/font_i.h"

typedef enum { O_X, O_C, O_V, O_N, O_H, O_ZWNJ, O_ZWJ, O_M, O_SM, O_A, O_PLACE, O_CIRCLE, O_RS, O_REPHA, O_RA, O_CM, O_SYMBOL, O_CS } Cat;
typedef enum { P_START, P_REPH, P_PRE_M, P_PRE_C, P_BASE, P_AFTER_MAIN, P_ABOVE, P_BEFORE_SUB, P_BELOW, P_AFTER_SUB, P_BEFORE_POST, P_POST, P_AFTER_POST, P_SMVD, P_END } Pos;
enum { M_RPHF = 1 << 8, M_PREF = 1 << 9, M_BLWF = 1 << 10, M_ABVF = 1 << 11, M_HALF = 1 << 12, M_PSTF = 1 << 13, M_INITIAL = 1 << 14, M_VATU = 1 << 15 };
#define F(x) (1u << (x))
#define CONSONANT (F(O_C) | F(O_CS) | F(O_RA) | F(O_CM) | F(O_V) | F(O_PLACE) | F(O_CIRCLE))
#define JOINER (F(O_ZWJ) | F(O_ZWNJ))

enum { REPH_IMPLICIT, REPH_EXPLICIT, REPH_LETTER };
typedef struct { u8 script; u16 virama; u8 reph_pos, reph, both; } Script; // both: below-forms before the base too
static const Script scripts[] = {
    {SC_DEVANAGARI, 0x94D, P_BEFORE_POST, REPH_IMPLICIT, 1}, {SC_BENGALI, 0x9CD, P_AFTER_SUB, REPH_IMPLICIT, 1},
    {SC_GURMUKHI, 0xA4D, P_BEFORE_SUB, REPH_IMPLICIT, 1},    {SC_GUJARATI, 0xACD, P_BEFORE_POST, REPH_IMPLICIT, 1},
    {SC_ORIYA, 0xB4D, P_AFTER_MAIN, REPH_IMPLICIT, 1},       {SC_TAMIL, 0xBCD, P_AFTER_POST, REPH_IMPLICIT, 1},
    {SC_TELUGU, 0xC4D, P_AFTER_POST, REPH_EXPLICIT, 0},      {SC_KANNADA, 0xCCD, P_AFTER_POST, REPH_IMPLICIT, 0},
    {SC_MALAYALAM, 0xD4D, P_AFTER_MAIN, REPH_LETTER, 1},
};
static const Script *script_of(int sc) {
    for (int i = 0; i < COUNT(scripts); i++) if (scripts[i].script == sc) return &scripts[i];
    return NULL;
}
bool indic_is(int sc) { return script_of(sc) != NULL; }
enum { FIRST_STEP = 2, STEPS = 11 }; // stage 1 before the first reordering, then one stage a feature
int indic_features(int sc, Feature *out) {
    (void)sc;
    static const struct { char tag[5]; u32 mask; } step[STEPS] = {
        {"nukt", 1}, {"akhn", 1}, {"rphf", M_RPHF}, {"rkrf", 1}, {"pref", M_PREF}, {"blwf", M_BLWF}, {"abvf", M_ABVF}, {"half", M_HALF}, {"pstf", M_PSTF},
        {"vatu", 1}, {"cjct", 1}};
    static const char last[][5] = {"init", "pres", "abvs", "blws", "psts", "haln"};
    int n = 0;
    out[n++] = (Feature){"locl", 1, 1, FF_SYL};
    out[n++] = (Feature){"ccmp", 1, 1, FF_SYL};
    for (int i = 0; i < STEPS; i++) {
        out[n] = (Feature){.mask = step[i].mask, .stage = (u8)(FIRST_STEP + i), .flags = FF_SYL | FF_MANUAL_ZWJ | FF_MANUAL_ZWNJ};
        memcpy(out[n++].tag, step[i].tag, 4);
    }
    for (int i = 0; i < COUNT(last); i++) {
        out[n] = (Feature){.mask = i ? 1 : M_INITIAL, .stage = FIRST_STEP + STEPS, .flags = FF_SYL | FF_MANUAL_ZWJ | FF_MANUAL_ZWNJ};
        memcpy(out[n++].tag, last[i], 4);
    }
    return n;
}

// ── What each character is ──────────────────────────────────────
static Cat cat_of(u32 cp) {
    static const u8 of[] = {
        [IS_AVAGRAHA] = O_SYMBOL, [IS_BINDU] = O_SM, [IS_BRAHMI_JOINING_NUMBER] = O_PLACE, [IS_CANTILLATION_MARK] = O_A, [IS_CONSONANT] = O_C,
        [IS_CONSONANT_DEAD] = O_C, [IS_CONSONANT_FINAL] = O_CM, [IS_CONSONANT_HEAD_LETTER] = O_C, [IS_CONSONANT_INITIAL_POSTFIXED] = O_C,
        [IS_CONSONANT_KILLER] = O_M, [IS_CONSONANT_MEDIAL] = O_CM, [IS_CONSONANT_PLACEHOLDER] = O_PLACE, [IS_CONSONANT_PRECEDING_REPHA] = O_REPHA,
        [IS_CONSONANT_SUBJOINED] = O_CM, [IS_CONSONANT_SUCCEEDING_REPHA] = O_CM, [IS_CONSONANT_WITH_STACKER] = O_CS, [IS_GEMINATION_MARK] = O_SM,
        [IS_INVISIBLE_STACKER] = O_H, [IS_JOINER] = O_ZWJ, [IS_NON_JOINER] = O_ZWNJ, [IS_NUKTA] = O_N, [IS_NUMBER] = O_PLACE, [IS_NUMBER_JOINER] = O_PLACE,
        [IS_PURE_KILLER] = O_M, [IS_REGISTER_SHIFTER] = O_RS, [IS_SYLLABLE_MODIFIER] = O_SM, [IS_TONE_MARK] = O_N, [IS_VIRAMA] = O_H, [IS_VISARGA] = O_SM,
        [IS_VOWEL] = O_V, [IS_VOWEL_DEPENDENT] = O_M, [IS_VOWEL_INDEPENDENT] = O_V,
    };
    switch (cp) {
    case 0x930: case 0x9B0: case 0x9F0: case 0xA30: case 0xAB0: case 0xB30: case 0xBB0: case 0xC30: case 0xCB0: case 0xD30: return O_RA;
    case 0x953: case 0x954: return O_SM;
    case 0xA72: case 0xA73: case 0x1CF5: case 0x1CF6: return O_C;
    case 0x25CC: return O_CIRCLE;
    case 0x2010: case 0x2011: case 0x980: case 0x9FC: case 0xC80: case 0xD04: return O_PLACE;
    }
    if ((cp >= 0x1CE2 && cp <= 0x1CE8) || cp == 0x1CED) return O_A;
    if ((cp >= 0xA8F2 && cp <= 0xA8F7) || (cp >= 0x1CE9 && cp <= 0x1CF1)) return O_SYMBOL;
    int isc = uni(cp)->isc;
    return isc < COUNT(of) ? of[isc] : O_X;
}
static Pos vowel_pos(u32 cp, int sc) {
    int side = uni(cp)->ipc;
    bool telu = sc == SC_TELUGU, knda = sc == SC_KANNADA;
    switch (side) {
    case IP_LEFT: return P_PRE_M;
    case IP_RIGHT:
        if (sc == SC_DEVANAGARI) return P_AFTER_SUB;
        if (telu) return cp <= 0xC42 ? P_BEFORE_SUB : P_AFTER_SUB;
        if (knda) return cp < 0xCC3 || cp > 0xCD6 ? P_BEFORE_SUB : P_AFTER_SUB;
        return P_AFTER_POST;
    case IP_TOP:
        return telu || knda ? P_BEFORE_SUB : sc == SC_GURMUKHI ? P_AFTER_POST : sc == SC_ORIYA ? P_AFTER_MAIN : P_AFTER_SUB;
    case IP_BOTTOM:
        return telu || knda ? P_BEFORE_SUB : sc == SC_GURMUKHI || sc == SC_GUJARATI || sc == SC_TAMIL || sc == SC_MALAYALAM ? P_AFTER_POST : P_AFTER_SUB;
    default: return P_AFTER_SUB;
    }
}

// ── Syllables ───────────────────────────────────────────────────
typedef struct { const Item *v; int n; } Txt;
static bool at(Txt t, int i, u32 set) { return i < t.n && (F(t.v[i].cat) & set); }
static int nukta(Txt t, int i) { // ((ZWNJ? RS)? (N N?)?)
    if (at(t, i, F(O_RS))) i++;
    else if (at(t, i, F(O_ZWNJ)) && at(t, i + 1, F(O_RS))) i += 2;
    if (at(t, i, F(O_N))) i++;
    if (at(t, i, F(O_N)) && at(t, i - 1, F(O_N))) i++;
    return i;
}
static int letter(Txt t, int i) { // a consonant with its nukta, or -1
    if (!at(t, i, F(O_C) | F(O_RA))) return -1;
    i++;
    if (at(t, i, F(O_ZWJ))) i++;
    return nukta(t, i);
}
static int halant(Txt t, int i) { // z? H (ZWJ N?)?, or -1
    if (at(t, i, JOINER) && at(t, i + 1, F(O_H))) i++;
    if (!at(t, i, F(O_H))) return -1;
    i++;
    if (at(t, i, F(O_ZWJ))) i += at(t, i + 1, F(O_N)) ? 2 : 1;
    return i;
}
static int rest(Txt t, int i) { // everything after the first letter
    for (int h; (h = halant(t, i)) >= 0;) {
        int c = letter(t, h);
        if (c < 0) break;
        i = c;
    }
    if (at(t, i, F(O_CM))) i++;
    int h = halant(t, i);
    if (h >= 0) i = at(t, i, F(O_H)) && at(t, i + 1, F(O_ZWNJ)) ? i + 2 : h;
    else for (;;) {
        int k = i;
        while (at(t, k, JOINER)) k++;
        if (!at(t, k, F(O_M))) break;
        k++;
        if (at(t, k, F(O_N))) k++;
        if (at(t, k, F(O_H))) k++;
        i = k;
    }
    int k = at(t, i, JOINER) ? i + 1 : i;
    if (at(t, k, F(O_SM))) {
        i = k + 1;
        if (at(t, i, F(O_SM))) i++;
        if (at(t, i, F(O_ZWNJ))) i++;
    }
    while (at(t, i, F(O_A))) i++;
    return i;
}
static int syllable(Txt t, int i, bool *broken) { // its end
    *broken = false;
    int lead = at(t, i, F(O_REPHA) | F(O_CS)) ? i + 1 : i, reph = at(t, i, F(O_REPHA)) ? i + 1 : at(t, i, F(O_RA)) && at(t, i + 1, F(O_H)) ? i + 2 : i, k;
    if ((k = letter(t, lead)) >= 0) {
        int whole = rest(t, k);
        // RA + virama before an independent vowel or a dotted circle is theirs
        if (reph == i + 2 && at(t, reph, F(O_V) | F(O_CIRCLE)) && whole <= reph) { k = nukta(t, reph + 1); return at(t, k, F(O_ZWJ)) && t.v[reph].cat == O_V && rest(t, k) <= k ? k + 1 : rest(t, k); }
        if (reph == i + 2 && whole <= reph && (k = rest(t, nukta(t, reph))) > whole) { *broken = true; return k; }
        return whole;
    }
    if (at(t, reph, F(O_V))) { k = nukta(t, reph + 1); int e = rest(t, k); return e == k && at(t, k, F(O_ZWJ)) ? k + 1 : e; }
    if (at(t, lead, F(O_PLACE))) return rest(t, nukta(t, lead + 1));
    if (at(t, reph, F(O_CIRCLE))) return rest(t, nukta(t, reph + 1));
    if (at(t, i, F(O_SYMBOL))) {
        k = i + 1;
        if (at(t, k, F(O_N))) k++;
        int z = at(t, k, JOINER) ? k + 1 : k;
        if (at(t, z, F(O_SM))) { k = z + 1; if (at(t, k, F(O_SM))) k++; if (at(t, k, F(O_ZWNJ))) k++; }
        while (at(t, k, F(O_A))) k++;
        return k;
    }
    k = rest(t, nukta(t, reph));
    if (k > i) { *broken = !at(t, i, JOINER) || k > i + 1; return k; }
    return i + 1;
}

// ── First reordering: around the base letter ────────────────────
static bool is(const Item *it, u32 set) { return !it->ligated && (F(it->cat) & set); }
static bool formed(const Item *it) { return it->ligated && !it->multiplied; }
static void merge(Item *v, int n, int a, int b) { // [a, b) becomes one cluster
    if (b - a < 2) return;
    while (a > 0 && v[a - 1].byte == v[a].byte) a--;
    while (b < n && v[b].byte == v[b - 1].byte) b++;
    int lo = v[a].byte;
    for (int i = a; i < b; i++) lo = MIN(lo, v[i].byte);
    for (int i = a; i < b; i++) v[i].byte = lo;
}
static void move(Item *v, int from, int to) {
    Item t = v[from];
    if (from < to) memmove(v + from, v + from + 1, (size_t)(to - from) * sizeof t);
    else memmove(v + to + 1, v + to, (size_t)(from - to) * sizeof t);
    v[to] = t;
}
static void turn(Item *v, int a, int b) { for (b--; a < b; a++, b--) { Item t = v[a]; v[a] = v[b]; v[b] = t; } }
static bool would2(Face *f, Plan *p, u32 mask, u16 a, u16 b) { return layout_would(f, p, mask, (u16[]){a, b}, 2); }
static void first_order(Face *f, Plan *p, const Script *sc, Item *v, int total, int start, int end) {
    if (sc->script == SC_KANNADA && start + 3 <= end && is(&v[start], F(O_RA)) && is(&v[start + 1], F(O_H)) && is(&v[start + 2], F(O_ZWJ))) {
        merge(v, total, start + 1, start + 3); // RA virama ZWJ asks for no reph
        Item t = v[start + 1]; v[start + 1] = v[start + 2]; v[start + 2] = t;
    }
    int base = end, limit = start;
    bool reph = false;
    if (sc->reph != REPH_LETTER && (p->has & M_RPHF) && start + 3 <= end && v[start].cat == O_RA &&
        (sc->reph == REPH_IMPLICIT ? !is(&v[start + 2], JOINER) : v[start + 2].cat == O_ZWJ)) {
        u16 g[3] = {v[start].glyph, v[start + 1].glyph, v[start + 2].glyph};
        if (layout_would(f, p, M_RPHF, g, 2) || (sc->reph == REPH_EXPLICIT && layout_would(f, p, M_RPHF, g, 3))) limit = start + 2, reph = true;
    } else if (sc->reph == REPH_LETTER && v[start].cat == O_REPHA) limit = start + 1, reph = true;
    if (reph) { while (limit < end && is(&v[limit], JOINER)) limit++; base = start; }
    bool below = false;
    for (int i = end; i > limit;) { // the last letter that has no below or post form
        i--;
        if (is(&v[i], CONSONANT)) {
            if (v[i].pos != P_BELOW && (v[i].pos != P_POST || below)) { base = i; break; }
            below |= v[i].pos == P_BELOW;
            base = i;
        } else if (start < i && v[i].cat == O_ZWJ && v[i - 1].cat == O_H) break;
    }
    if (reph && base == start && limit - base <= 2) reph = false;
    for (int i = start; i < base; i++) v[i].pos = MIN(P_PRE_C, v[i].pos);
    if (base < end) v[base].pos = P_BASE;
    if (reph) v[start].pos = P_REPH;
    if (p->old_spec) for (int i = base + 1; i < end; i++) if (v[i].cat == O_H) { // the old way: the virama after its letters
        int j = end - 1;
        while (j > i && !is(&v[j], CONSONANT) && !(sc->script == SC_KANNADA && v[j].cat == O_H)) j--;
        if (v[j].cat != O_H && j > i) move(v, i, j);
        break;
    }
    // Marks go with what they stand on
    int last = P_START;
    for (int i = start; i < end; i++) {
        if (F(v[i].cat) & (JOINER | F(O_N) | F(O_RS) | F(O_CM) | F(O_H))) {
            v[i].pos = (u8)last;
            if (v[i].cat == O_H && last == P_PRE_M) for (int j = i; j > start; j--) if (v[j - 1].pos != P_PRE_M) { v[i].pos = v[j - 1].pos; break; }
        } else if (v[i].pos != P_SMVD) last = v[i].pos;
    }
    last = base;
    for (int i = base + 1; i < end; i++) {
        if (is(&v[i], CONSONANT)) {
            for (int j = last + 1; j < i; j++) if (v[j].pos < P_SMVD) v[j].pos = v[i].pos;
            last = i;
        } else if (v[i].cat == O_M) last = i;
    }
    int lo = end, hi = start;
    for (int i = start + 1; i < end; i++) { // a stable sort by position
        int j = i;
        while (j > start && v[j - 1].pos > v[i].pos) j--;
        if (j < i) { lo = MIN(lo, j); hi = MAX(hi, i + 1); move(v, i, j); }
    }
    int l0 = end, l1 = end;
    base = end;
    for (int i = start; i < end; i++) {
        if (v[i].pos == P_BASE) { base = i; break; }
        if (v[i].pos == P_PRE_M) { if (l0 == end) l0 = i; l1 = i; }
    }
    if (l0 < l1) { // several left vowels: the later one stands further left
        turn(v, l0, l1 + 1);
        for (int i = l0, j = l0; j <= l1; j++) if (v[j].cat == O_M) { turn(v, i, j + 1); i = j + 1; }
    }
    if (lo < hi) merge(v, total, p->old_spec ? start : MIN(lo, base), MIN(MAX(hi, base), end));
    for (int i = start; i < end && v[i].pos == P_REPH; i++) v[i].mask |= M_RPHF;
    for (int i = start; i < base; i++) v[i].mask |= M_HALF | (!p->old_spec && sc->both ? M_BLWF : 0);
    for (int i = base + 1; i < end; i++) v[i].mask |= M_BLWF | M_ABVF | M_PSTF;
    if (p->old_spec && sc->script == SC_DEVANAGARI)
        for (int i = start; i + 1 < base; i++)
            if (v[i].cat == O_RA && v[i + 1].cat == O_H && (i + 2 == base || v[i + 2].cat != O_ZWJ)) v[i].mask |= M_BLWF, v[i + 1].mask |= M_BLWF;
    if (p->has & M_PREF) for (int i = base + 1; i + 1 < end; i++)
        if (would2(f, p, M_PREF, v[i].glyph, v[i + 1].glyph)) { v[i].mask |= M_PREF; v[i + 1].mask |= M_PREF; break; }
    for (int i = start + 1; i < end; i++) if (is(&v[i], JOINER)) { // ZWNJ: no half forms before it
        int j = i;
        do { j--; if (v[i].cat == O_ZWNJ) v[j].mask &= ~(u32)M_HALF; } while (j > start && !is(&v[j], CONSONANT));
    }
}

// ── Second reordering: once the forms are known ─────────────────
static void last_order(Plan *p, const Script *sc, Item *v, int total, int start, int end, u16 virama) {
    for (int i = start; i < end; i++) if (virama && v[i].glyph == virama && v[i].ligated && v[i].multiplied) v[i].cat = O_H, v[i].ligated = v[i].multiplied = false;
    bool pref = p->has & M_PREF, south = sc->script == SC_MALAYALAM || sc->script == SC_TAMIL;
    int base = start;
    while (base < end && v[base].pos < P_BASE) base++;
    if (base < end) {
        if (pref && base + 1 < end) for (int i = base + 1; i < end; i++) if (v[i].mask & M_PREF) {
            if (!formed(&v[i])) { // it did not become one: the base is here
                base = i;
                while (base < end && is(&v[base], F(O_H))) base++;
                if (base < end) v[base].pos = P_BASE;
                pref = false;
            }
            break;
        }
        if (sc->script == SC_MALAYALAM) for (int i = base + 1; i < end; i++) {
            while (i < end && is(&v[i], JOINER)) i++;
            if (i == end || !is(&v[i], F(O_H))) break;
            i++;
            while (i < end && is(&v[i], JOINER)) i++;
            if (i < end && is(&v[i], CONSONANT) && v[i].pos == P_BELOW) base = i, v[base].pos = P_BASE;
        }
        if (base < end && start < base && v[base].pos > P_BASE) base--;
    }
    if (base == end && start < base && is(&v[base - 1], F(O_ZWJ))) base--;
    if (base < end) while (start < base && is(&v[base], F(O_N) | F(O_H))) base--;

    if (start + 1 < end && start < base) { // left vowels: after the last virama that shows
        int to = base == end ? base - 2 : base - 1;
        if (!south) {
            for (;;) {
                while (to > start && !is(&v[to], F(O_M) | F(O_H))) to--;
                if (is(&v[to], F(O_H)) && v[to].pos != P_PRE_M) {
                    if (to + 1 < end && v[to + 1].cat == O_ZWJ && to > start) { to--; continue; }
                    if (to + 1 < end && v[to + 1].cat == O_ZWNJ) to++;
                } else to = start;
                break;
            }
        }
        if (start < to && v[to].pos != P_PRE_M) {
            for (int i = to; i > start; i--) if (v[i - 1].pos == P_PRE_M) {
                if (i - 1 < base && base <= to) base--;
                move(v, i - 1, to);
                merge(v, total, to, MIN(end, base + 1));
                to--;
            }
        } else for (int i = start; i < base; i++) if (v[i].pos == P_PRE_M) { merge(v, total, i, MIN(end, base + 1)); break; }
    }
    if (start + 1 < end && v[start].pos == P_REPH && (v[start].cat == O_REPHA) != formed(&v[start])) {
        int to = start + 1;
        while (to < base && !is(&v[to], F(O_H))) to++;
        if (to < base) { if (to + 1 < base && is(&v[to + 1], JOINER)) to++; }
        else {
            to = end;
            if (sc->reph_pos == P_AFTER_MAIN) { to = base; while (to + 1 < end && v[to + 1].pos <= P_AFTER_MAIN) to++; }
            if (sc->reph_pos == P_AFTER_SUB) { to = base; while (to + 1 < end && !(F(v[to + 1].pos) & (F(P_POST) | F(P_AFTER_POST) | F(P_SMVD)))) to++; }
            if (to >= end) {
                to = end - 1;
                while (to > start && v[to].pos == P_SMVD) to--;
                if (is(&v[to], F(O_H))) for (int i = base + 1; i < to; i++) if (v[i].cat == O_M) { to--; break; }
            }
        }
        merge(v, total, start, to + 1);
        move(v, start, to);
        if (start < base && base <= to) base--;
    }
    if (pref && base + 1 < end) for (int i = base + 1; i < end; i++) if (v[i].mask & M_PREF) {
        if (formed(&v[i])) {
            int to = base;
            if (!south) while (to > start && !is(&v[to - 1], F(O_M) | F(O_H))) to--;
            if (to > start && is(&v[to - 1], F(O_H)) && to < end && is(&v[to], JOINER)) to++;
            merge(v, total, to, i + 1);
            move(v, i, to);
        }
        break;
    }
    if (v[start].pos == P_PRE_M) { // a word that begins with it
        const UniRec *before = start ? uni(v[start - 1].cp) : NULL;
        if (!before || !(before->script > SC_INHERITED || (before->flags & (UF_MN | UF_IGNORE)))) v[start].mask |= M_INITIAL;
    }
}

void indic_shape(Face *f, Plan *p, Shape *s) {
    const Script *sc = script_of(p->script);
    int circle = face_glyph(f, 0x25CC);
    for (int i = 0; i < s->it.n; i++) {
        Item *it = &s->it.v[i];
        it->cat = (u8)cat_of(it->cp);
        it->pos = F(it->cat) & CONSONANT ? P_BASE : it->cat == O_M ? (u8)vowel_pos(it->cp, p->script)
                : it->cat == O_SM || it->cat == O_A || it->cat == O_SYMBOL ? P_SMVD : P_END;
    }
    int serial = 0;
    for (int i = 0; i < s->it.n;) {
        bool broken;
        int e = syllable((Txt){s->it.v, s->it.n}, i, &broken);
        serial = serial % 250 + 1;
        if (broken && circle) { // marks with nothing to stand on
            (void)vec_room(&s->it, 1);
            int k = s->it.v[i].cat == O_REPHA ? i + 1 : i;
            memmove(s->it.v + k + 1, s->it.v + k, (size_t)(s->it.n - k) * sizeof *s->it.v);
            s->it.v[k] = (Item){.cp = 0x25CC, .glyph = (u16)circle, .gclass = 1, .mask = 1, .byte = s->it.v[MIN(k, s->it.n)].byte, .cat = O_CIRCLE, .pos = P_BASE};
            layout_props(f, &s->it.v[k]);
            s->it.v[k].byte = s->it.v[k == i ? k + 1 : i].byte;
            s->it.n++;
            e++;
        }
        for (; i < e; i++) s->it.v[i].syl = (u8)serial;
    }
    if (p->stage_end[1] > p->stage_end[0]) layout_sub(f, p, s, 1);
    u16 virama = (u16)face_glyph(f, sc->virama);
    if (virama) for (int i = 0; i < s->it.n; i++) { // which letters have forms below or after others
        Item *it = &s->it.v[i];
        if (it->pos != P_BASE) continue;
#define EITHER(m) (would2(f, p, m, virama, it->glyph) || would2(f, p, m, it->glyph, virama))
        if ((p->has & M_BLWF) && EITHER(M_BLWF)) it->pos = P_BELOW;
        else if (((p->has & M_PSTF) && EITHER(M_PSTF)) || ((p->has & M_PREF) && EITHER(M_PREF))) it->pos = P_POST;
#undef EITHER
    }
#define EACH_SYLLABLE(a, b) for (int a = 0, b; a < s->it.n; a = b) { \
        for (b = a + 1; b < s->it.n && s->it.v[b].syl == s->it.v[a].syl; b++) {}
    EACH_SYLLABLE(a, b) if (s->it.v[a].cat != O_X && s->it.v[a].cat != O_SYMBOL) first_order(f, p, sc, s->it.v, s->it.n, a, b); }
    for (int k = FIRST_STEP; k < FIRST_STEP + STEPS; k++) if (p->stage_end[k] > p->stage_end[k - 1]) layout_sub(f, p, s, k);
    EACH_SYLLABLE(a, b) if (s->it.v[a].cat != O_X && s->it.v[a].cat != O_SYMBOL) last_order(p, sc, s->it.v, s->it.n, a, b, virama); }
#undef EACH_SYLLABLE
    layout_sub(f, p, s, FIRST_STEP + STEPS);
}
