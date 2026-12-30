// Shaping one run: characters of one font, script and direction become glyphs.
#include "font/font_i.h"
#include <math.h>

// ── Features by script ──────────────────────────────────────────
enum { M_ALL = 1, M_ISOL = 1 << 1, M_FINA = 1 << 2, M_MEDI = 1 << 3, M_INIT = 1 << 4, M_FIN2 = 1 << 5, M_FIN3 = 1 << 6, M_MED2 = 1 << 7 }; // indic.c has bits of its own
static bool script_joins(int sc) {
    static const u8 list[] = {SC_ARABIC, SC_SYRIAC, SC_NKO, SC_MONGOLIAN, SC_MANDAIC, SC_MANICHAEAN, SC_PSALTER_PAHLAVI, SC_PHAGS_PA, SC_ADLAM,
                              SC_HANIFI_ROHINGYA, SC_SOGDIAN, SC_CHORASMIAN, SC_OLD_UYGHUR};
    for (int i = 0; i < COUNT(list); i++) if (list[i] == sc) return true;
    return false;
}
static Plan *plan_for(Face *f, TextStyle st, int script, bool rtl) {
    int weight = f->var ? st.weight : 0;
    bool tracked = st.track != 0;
    for (Plan *p = f->plans; p; p = p->next)
        if (p->script == script && p->weight == weight && p->rtl == rtl && p->tabular == st.tabular && p->tracked == tracked) return p;
    Plan *p = xcalloc(1, sizeof *p);
    *p = (Plan){.next = f->plans, .script = script, .weight = weight, .rtl = rtl, .tabular = st.tabular, .tracked = tracked};
    p->coord = *face_coord(f, st.weight);
    f->plans = p;
    Feature ft[64];
    int n = 0, stage = 1;
#define ADD(t, m, fl) ft[n++] = (Feature){{(t)[0], (t)[1], (t)[2], (t)[3]}, (m), (u8)stage, (fl)}
    ft[n++] = (Feature){"rvrn", M_ALL, 0, 0};
    ADD(rtl ? "rtla" : "ltra", M_ALL, 0);
    ADD(rtl ? "rtlm" : "ltrm", M_ALL, 0);
    p->zero_marks = true;
    p->indic = indic_is(script) && layout_knows(f, script);
    if (p->indic) {
        int k = indic_features(script, ft + n);
        stage = k ? ft[n + k - 1].stage : 1;
        n += k;
        p->zero_marks = false;
    } else if (script_joins(script)) {
        stage = 2;
        ADD("ccmp", M_ALL, FF_MANUAL_ZWJ); ADD("locl", M_ALL, FF_MANUAL_ZWJ); stage++;
        ADD("isol", M_ISOL, FF_MANUAL_ZWJ); stage++;
        ADD("fina", M_FINA, FF_MANUAL_ZWJ); stage++;
        ADD("fin2", M_FIN2, FF_MANUAL_ZWJ); stage++;
        ADD("fin3", M_FIN3, FF_MANUAL_ZWJ); stage++;
        ADD("medi", M_MEDI, FF_MANUAL_ZWJ); stage++;
        ADD("med2", M_MED2, FF_MANUAL_ZWJ); stage++;
        ADD("init", M_INIT, FF_MANUAL_ZWJ); stage++;
        ADD("rlig", M_ALL, FF_MANUAL_ZWJ); stage++;
        ADD("rclt", M_ALL, FF_MANUAL_ZWJ); ADD("calt", M_ALL, FF_MANUAL_ZWJ); stage++;
        ADD("mset", M_ALL, 0);
    }
    static const char sub[][5] = {"ccmp", "locl", "rlig", "calt", "rclt", "liga", "clig", "tnum"};
    for (int i = 0, have = n; i < COUNT(sub); i++) {
        if ((tracked && (i == 5 || i == 6)) || (p->indic && i == 5) || (!st.tabular && i == 7)) continue;
        bool seen = false; // a script may have wanted it earlier
        for (int k = 0; k < have; k++) seen |= !memcmp(ft[k].tag, sub[i], 4);
        if (!seen) ADD(sub[i], M_ALL, 0);
    }
    static const char pos[][5] = {"kern", "mark", "mkmk", "curs", "dist", "abvm", "blwm"};
    for (int i = 0; i < COUNT(pos); i++) ADD(pos[i], M_ALL, FF_POS);
#undef ADD
    plan_build(f, p, ft, n);
    return p;
}
void face_free(Face *f) {
    if (!f) return;
    if (f->plans) layout_forget();
    for (Plan *p = f->plans, *next; p; p = next) {
        next = p->next;
        vec_free(&p->sub);
        vec_free(&p->pos);
        free(p);
    }
    unmap(f->map);
    free(f);
}

// ── Characters: composed or taken apart, as the font has them ───
static u8 mark_order(u32 cp, u8 ccc) { // the order fonts expect, where it is not Unicode's
    static const u8 hebrew[] = {22, 15, 16, 17, 23, 18, 19, 20, 21, 14, 24, 12, 25, 13, 10, 11, 26};
    static const u8 arabic[] = {28, 29, 30, 31, 32, 33, 27, 34, 35};
    if (cp == 0x1A60 || cp == 0xFC6) return 254;
    if (cp == 0xF39) return 127;
    if (ccc >= 10 && ccc <= 26) return hebrew[ccc - 10];
    if (ccc >= 27 && ccc <= 35) return arabic[ccc - 27];
    if (ccc == 84 || ccc == 91) return 0;
    if (ccc == 103) return 3;
    if (ccc == 130) return 132;
    if (ccc == 132) return 131;
    return ccc;
}
static Item *put(Shape *s, u32 cp, int byte) {
    const UniRec *r = uni(cp);
    vec_push(&s->it, ((Item){.cp = cp, .byte = byte, .mask = M_ALL, .ccc = mark_order(cp, r->ccc), .ignorable = (r->flags & UF_IGNORE) && cp != 0x115F && cp != 0x1160,
                               .hidden = cp == 0x34F || (cp >= 0x180B && cp <= 0x180F && cp != 0x180E) || (cp >= 0xE0020 && cp <= 0xE007F)}));
    return &s->it.v[s->it.n - 1];
}
static bool split_ok(int script, u32 cp) { // Indic: some letters stay whole
    if (!indic_is(script)) return true;
    return cp != 0x931 && cp != 0x9DC && cp != 0x9DD && cp != 0xB94;
}
static int take_apart(Face *f, Shape *s, int script, u32 cp, int byte, bool shortest) { // number of characters written, 0: it stays whole
    u32 a, b;
    if (!split_ok(script, cp) || !uni_decompose(cp, &a, &b) || (b && !face_glyph(f, b))) return 0;
    bool has = face_glyph(f, a) != 0;
    int n = 0;
    if (!(shortest && has)) n = take_apart(f, s, script, a, byte, shortest);
    if (!n) { if (!has) return 0; put(s, a, byte); n = 1; }
    if (b) put(s, b, byte), n++;
    return n;
}
static bool is_mark(u32 cp) { return uni(cp)->flags & UF_MARK; }
static bool is_jamo(u32 cp) { return cp >= 0x1161 && cp < 0x1200; }
static void to_chars(Face *f, int script, const u32 *cp, const int *byte, int n, Shape *s) {
    bool indic = indic_is(script);
    for (int i = 0; i < n;) {
        int j = i + 1;
        while (j < n && (is_mark(cp[j]) || is_jamo(cp[j]))) j++;
        if (j == i + 1 && (cp[i] < 0xC0 || (!indic && face_glyph(f, cp[i])))) { put(s, cp[i], byte[i]); i = j; continue; }
        int from = s->it.n;
        for (int k = i; k < j; k++) if (!take_apart(f, s, script, cp[k], byte[k], j == i + 1 && !indic)) put(s, cp[k], byte[k]);
        // Marks in their canonical order
        for (int k = from + 1; k < s->it.n; k++) {
            Item it = s->it.v[k];
            int q = k;
            if (!it.ccc) continue;
            while (q > from && s->it.v[q - 1].ccc > it.ccc) s->it.v[q] = s->it.v[q - 1], q--;
            s->it.v[q] = it;
        }
        // Together again, where the font has the whole
        int start = from, to = from + 1;
        for (int k = from + 1; k < s->it.n; k++) {
            Item it = s->it.v[k];
            u32 c = is_mark(it.cp) || is_jamo(it.cp) ? s->it.v[start].cp : 0, whole = 0;
            if (c && !(indic && is_mark(c)) && (start == to - 1 || s->it.v[to - 1].ccc < it.ccc)) whole = uni_compose(c, it.cp);
            if (whole && face_glyph(f, whole)) { s->it.v[start].cp = whole; continue; }
            if (!it.ccc) start = to;
            s->it.v[to++] = it;
        }
        s->it.n = to;
        i = j;
    }
}
static void thai_am(Shape *s, int base) { // SARA AM is NIKHAHIT and SARA AA; the first goes below the tone marks
    for (int i = 0; i < s->it.n; i++) {
        u32 off = s->it.v[i].cp - (u32)base;
        if (off != 0xE33 - 0xE00) continue;
        Item aa = s->it.v[i], nik = aa;
        nik.cp = (u32)base + 0x4D; nik.ccc = 0;
        aa.cp = (u32)base + 0x32;
        s->it.v[i] = aa;
        int at = i;
        while (at > 0) {
            u32 t = s->it.v[at - 1].cp - (u32)base;
            if (t == 0x31 || (t >= 0x34 && t <= 0x37) || t == 0x3B || (t >= 0x47 && t <= 0x4E)) at--; else break;
        }
        (void)vec_room(&s->it, 1);
        memmove(s->it.v + at + 1, s->it.v + at, (size_t)(s->it.n - at) * sizeof nik);
        s->it.n++;
        nik.byte = s->it.v[at + 1].byte;
        s->it.v[at] = nik;
        i++;
    }
}
static float space_width(u32 cp) { // of an em; for fonts that have no such space
    static const float w[] = {1 / 2.f, 1, 1 / 2.f, 1, 1 / 3.f, 1 / 4.f, 1 / 6.f, -1, -2, 1 / 5.f, 1 / 10.f};
    if (cp >= 0x2000 && cp <= 0x200A) return w[cp - 0x2000];
    return cp == 0x202F ? -3 : cp == 0x205F ? 4 / 18.f : cp == 0x3000 ? 1 : 0;
}
static void to_glyphs(Face *f, bool rtl, Shape *s) {
    int to = 0;
    for (int i = 0; i < s->it.n; i++) {
        Item it = s->it.v[i];
        if (((it.cp >= 0xFE00 && it.cp <= 0xFE0F) || (it.cp >= 0xE0100 && it.cp <= 0xE01EF)) && to) { // picks a variant
            int g = face_variant(f, s->it.v[to - 1].cp, it.cp);
            if (g) { if (g > 0) s->it.v[to - 1].glyph = (u16)g; continue; }
        }
        u32 cp = it.cp;
        int g = 0;
        if (rtl) { u32 m = uni_mirrored(cp); if (m != cp && (g = face_glyph(f, m))) cp = m; }
        if (!g) g = face_glyph(f, cp);
        if (cp == '\t') g = face_glyph(f, ' ');
        if (!g && cp == 0x2011) g = face_glyph(f, 0x2010);
        if (!g && (cp == 0x2010 || cp == 0x2011 || cp == 0x2212)) g = face_glyph(f, '-');
        if (!g && (cp == 0xA0 || space_width(cp) != 0)) g = face_glyph(f, ' ');
        it.glyph = (u16)g;
        layout_props(f, &it);
        s->it.v[to++] = it;
    }
    s->it.n = to;
}
static void join_letters(Shape *s, int before, int after) {
    int prev = -1;
    bool open = before; // the letter before can join this one
    for (int i = 0; i < s->it.n; i++) {
        Item *it = &s->it.v[i];
        int t = uni(it->cp)->join;
        if (t == JT_T) continue;
        bool takes = t == JT_D || t == JT_R || t == JT_C, gives = t == JT_D || t == JT_L || t == JT_C;
        it->join = open && takes; // bit 0: joined to the one before, bit 1: to the one after
        if (it->join && prev >= 0) s->it.v[prev].join |= 2;
        open = gives;
        prev = i;
    }
    if (prev >= 0 && open && after) s->it.v[prev].join |= 2;
    static const u32 form[4] = {M_ISOL, M_FINA, M_INIT, M_MEDI};
    prev = -1;
    for (int i = 0; i < s->it.n; i++) {
        Item *it = &s->it.v[i];
        int t = uni(it->cp)->join;
        if (t == JT_T) continue;
        u32 last = prev >= 0 ? s->it.v[prev].cp : 0;
        if (t != JT_U) it->mask |= form[it->join];
        if (last == 0x710 && (t == JT_R || t == JT_D)) { // Syriac alaph has forms for its neighbours too
            u32 *m = &s->it.v[prev].mask;
            if (*m & M_FINA) *m ^= M_FINA | M_MED2;
            else if (*m & (M_FIN2 | M_FIN3)) *m = (*m & ~(u32)(M_FIN2 | M_FIN3)) | M_ISOL;
        }
        if (it->cp == 0x710 && !it->join && last && uni(last)->join == JT_R)
            it->mask ^= M_ISOL | (last == 0x715 || last == 0x716 || last == 0x72A || last == 0x72F ? M_FIN3 : M_FIN2);
        prev = i;
    }
}

// Marks a font has no anchors for are centred over or under their letter
static void box_of(Face *f, int glyph, int weight, float *b) {
    Outline o = {0};
    face_outline(f, glyph, weight, &o, NULL);
    b[0] = b[1] = 1e9f; b[2] = b[3] = -1e9f;
    for (int i = 0; i < o.pts.n; i++) {
        Pt p = o.pts.v[i];
        b[0] = MIN(b[0], p.x); b[1] = MIN(b[1], p.y); b[2] = MAX(b[2], p.x); b[3] = MAX(b[3], p.y);
    }
    if (!o.pts.n) b[0] = b[1] = b[2] = b[3] = 0;
    outline_free(&o);
}
static void place_marks(Face *f, int weight, Shape *s) {
    float b[4] = {0}, gap = (float)f->units / 16;
    int base = -1;
    for (int i = 0; i < s->it.n; i++) {
        Item *it = &s->it.v[i];
        int ccc = uni(it->cp)->ccc;
        if (!(uni(it->cp)->flags & UF_MARK) || !ccc) { base = i; box_of(f, it->glyph, weight, b); continue; }
        if (base < 0 || (ccc != 230 && ccc != 220)) continue;
        float m[4], pen = 0;
        box_of(f, it->glyph, weight, m);
        for (int k = base; k < i; k++) if (!s->rtl) pen += s->it.v[k].adv;
        if (s->rtl) for (int k = base + 1; k <= i; k++) pen -= s->it.v[k].adv;
        it->dx = (b[0] + b[2] - m[0] - m[2]) / 2 - pen;
        it->dy = ccc == 230 ? b[3] + gap - m[1] : b[1] - gap - m[3];
        if (ccc == 230 && it->dy < 0) it->dy = 0;
        if (ccc == 230) b[3] = m[3] + it->dy; else b[1] = m[1] + it->dy;
    }
}
void shape_run(Face *f, TextStyle st, int script, bool rtl, const u32 *cp, const int *byte, int n, int join_before, int join_after, Shape *s) {
    s->it.n = 0;
    s->rtl = rtl;
    s->lig_ids = 0;
    s->ops = (1 << 16) + n * 512;
    s->most = 256 + n * 16;
    Plan *p = plan_for(f, st, script, rtl);
    to_chars(f, script, cp, byte, n, s);
    if (script == SC_THAI) thai_am(s, 0xE00);
    if (script == SC_LAO) thai_am(s, 0xE80);
    if (script_joins(script)) join_letters(s, join_before, join_after);
    to_glyphs(f, rtl, s);
    bool indic = p->indic;
    if (f->gsub.n) for (int k = 0, last = -1; k < MAX_STAGES; k++) {
        if (indic && k == 1) { indic_shape(f, p, s); }
        else if (p->stage_end[k] != last && !(indic && k > 1)) layout_sub(f, p, s, k);
        last = p->stage_end[k];
    }
    int space = face_glyph(f, ' ');
    for (int i = 0; i < s->it.n; i++) {
        Item *it = &s->it.v[i];
        it->adv = face_advance(f, it->glyph, st.weight);
        float w = it->glyph == space && it->cp != ' ' ? space_width(it->cp) : 0;
        if (it->cp == '\t') it->adv *= 4;
        if (w == -1) it->adv = face_advance(f, face_glyph(f, '0'), st.weight);
        else if (w == -2) it->adv = face_advance(f, face_glyph(f, '.'), st.weight);
        else if (w == -3) it->adv /= 2;
        else if (w) it->adv = w * (float)f->units;
    }
    layout_pos(f, p, s);
    if (!p->pos_marks && !f->cbdt.n && (script <= SC_CYRILLIC || script == SC_HEBREW)) place_marks(f, st.weight, s);
    for (int i = 0; i < s->it.n; i++) { // joiners and the like have done their work
        Item *it = &s->it.v[i];
        if (it->ignorable && !it->subst) it->glyph = (u16)space, it->adv = it->dx = it->dy = 0;
    }
    if (rtl) for (int a = 0, b = s->it.n - 1; a < b; a++, b--) { Item t = s->it.v[a]; s->it.v[a] = s->it.v[b]; s->it.v[b] = t; }
}
