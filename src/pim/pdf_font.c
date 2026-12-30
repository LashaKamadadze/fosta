// PDF: fonts. From the bytes of a string to outlines, widths and characters.
#include "pim/pdf_priv.h"
#include "pim/conv.h"
#include <math.h>

// ── Character maps ──────────────────────────────────────────────
typedef struct { u32 from, to, out; int bytes; } Range;          // of codes to CIDs, or to characters
typedef struct { u32 code; u32 cp[8]; int n; } Text;             // a code that stands for several characters
typedef struct { u32 from, to; int bytes; } Space;               // which codes are how long
// One of the maps for Chinese, Japanese and Korean that every reader is supposed to have. We do not:
// but their codes are those of known character sets, and that is enough to write them in another font.
typedef enum { OWN, UTF16, SJIS, GBK, BIG5, EUC_JP, EUC_KR } Charset;
typedef struct CMap { Vec(Range) ranges; Vec(Text) texts; Vec(Space) spaces; bool vertical, identity; Charset set; iconv_t to; } CMap;

static u32 code_of(const Obj *o) {
    u32 v = 0;
    for (int i = 0; i < o->n && i < 4; i++) v = v << 8 | (u8)o->s[i];
    return v;
}
static int utf16_of(const Obj *o, u32 out[8]) {
    int n = 0;
    if (o->n == 1) { out[0] = (u8)o->s[0]; return 1; }
    for (int i = 0; i + 1 < o->n && n < 8; i += 2) {
        u32 c = (u32)(u8)o->s[i] << 8 | (u8)o->s[i + 1];
        if (c >= 0xD800 && c < 0xDC00 && i + 3 < o->n) {
            u32 d = (u32)(u8)o->s[i + 2] << 8 | (u8)o->s[i + 3];
            if (d >= 0xDC00 && d < 0xE000) { c = 0x10000 + ((c - 0xD800) << 10) + (d - 0xDC00); i += 2; }
        }
        out[n++] = c;
    }
    return n;
}
static int cmp_range(const void *a, const void *b) { const Range *x = a, *y = b; return x->from < y->from ? -1 : x->from > y->from; }
static int cmp_text(const void *a, const void *b) { const Text *x = a, *y = b; return x->code < y->code ? -1 : x->code > y->code; }
static Conv kept[] = {{"CP932"}, {"GBK"}, {"BIG5"}, {"CP949"}, {"EUC-JP"}};
static bool boxed;
void pdf_box_init(void) { conv_keep(kept, COUNT(kept), "UTF-16BE"); boxed = true; }
static CMap *cmap_read(Pdf *p, const Obj *o, bool unicode, int depth) {
    CMap *m = xcalloc(1, sizeof *m);
    if (o->kind == O_NAME) {
        m->vertical = str_ends(o->s, "V");
        static const struct { const char *part; Charset set; const char *name; } known[] = {{"UCS2", UTF16, NULL}, {"UTF16", UTF16, NULL}, {"RKSJ", SJIS, "CP932"},
            {"GBK", GBK, "GBK"}, {"GB-EUC", GBK, "GBK"}, {"B5pc", BIG5, "BIG5"}, {"ETen", BIG5, "BIG5"}, {"KSC", EUC_KR, "CP949"}, {"EUC", EUC_JP, "EUC-JP"}};
        for (int i = 0; i < COUNT(known) && !m->set; i++) if (strstr(o->s, known[i].part)) {
            m->set = known[i].set;
            if (known[i].name) m->to = boxed ? conv_kept(kept, COUNT(kept), known[i].name) : iconv_open("UTF-16BE", known[i].name);
            if (m->to == (iconv_t)-1) m->to = 0;
        }
        m->identity = true;
        return m;
    }
    if (o->kind != O_STREAM || depth > 4) return m;
    m->vertical = pdf_int(pdf_get(p, o, "WMode"), 0) == 1;
    const Obj *base = pdf_get(p, o, "UseCMap");
    if (base->kind == O_NAME) m->identity = str_starts(base->s, "Identity");
    Buf b = {0};
    pdf_stream(p, o, &b, NULL, NULL);
    Lex l = {(const u8 *)b.p, b.n, 0};
    Arena mem = {0};
    Obj w, last = OBJ_NULL;
    for (int words = 0; words < 1000000; words++) {
        w = pdf_lex(p, &l, &mem, false, 0);
        if (w.kind == O_END) break;
        if (w.kind == O_OP) {
            bool space = !strcmp(w.s, "begincodespacerange"), range = !strcmp(w.s, "beginbfrange") || !strcmp(w.s, "begincidrange"), single = !strcmp(w.s, "beginbfchar") || !strcmp(w.s, "begincidchar");
            if (space || range || single) for (;;) {
                Obj a = pdf_lex(p, &l, &mem, false, 0), z = single ? a : pdf_lex(p, &l, &mem, false, 0);
                if (a.kind != O_STR || z.kind != O_STR) break;
                u32 from = code_of(&a), to = code_of(&z);
                if (space) { vec_push(&m->spaces, ((Space){from, to, a.n})); continue; }
                Obj v = pdf_lex(p, &l, &mem, false, 0);
                if (to < from || m->ranges.n > 200000 || m->texts.n > 200000) continue;
                if (v.kind == O_INT) vec_push(&m->ranges, ((Range){from, to, (u32)v.i, a.n}));
                else if (v.kind == O_STR && unicode) {
                    Text t = {.code = from};
                    t.n = utf16_of(&v, t.cp);
                    if (t.n == 1) vec_push(&m->ranges, ((Range){from, to, t.cp[0], a.n}));
                    else for (u32 c = from; t.n && c <= to && c - from < 256; c++, t.code++, t.cp[t.n - 1]++) vec_push(&m->texts, t);
                } else if (v.kind == O_ARRAY) for (int i = 0; i < v.n && from + (u32)i <= to; i++) {
                    Text t = {.code = from + (u32)i};
                    if (v.v[i].kind == O_STR) t.n = utf16_of(&v.v[i], t.cp);
                    if (t.n) vec_push(&m->texts, t);
                }
            }
            else if (!strcmp(w.s, "usecmap") && last.kind == O_NAME) m->identity = str_starts(last.s, "Identity");
        }
        last = w;
    }
    arena_free(&mem);
    buf_free(&b);
    if (m->ranges.n) qsort(m->ranges.v, (size_t)m->ranges.n, sizeof *m->ranges.v, cmp_range);
    if (m->texts.n) qsort(m->texts.v, (size_t)m->texts.n, sizeof *m->texts.v, cmp_text);
    return m;
}
static void cmap_free(CMap *m) {
    if (!m) return;
    if (m->to && !boxed) iconv_close(m->to);
    vec_free(&m->ranges);
    vec_free(&m->texts);
    vec_free(&m->spaces);
    free(m);
}
static bool cmap_find(const CMap *m, u32 code, u32 *out) {
    int lo = 0, hi = m->ranges.n;
    while (lo < hi) { int mid = (lo + hi) / 2; if (m->ranges.v[mid].from <= code) lo = mid + 1; else hi = mid; }
    for (int i = lo - 1; i >= 0 && i >= lo - 4; i--) if (code <= m->ranges.v[i].to) { *out = m->ranges.v[i].out + code - m->ranges.v[i].from; return true; }
    return false;
}
static int cmap_text(const CMap *m, u32 code, u32 cp[8]) {
    if (!m) return 0;
    Text key = {.code = code}, *t = m->texts.n ? bsearch(&key, m->texts.v, (size_t)m->texts.n, sizeof key, cmp_text) : NULL;
    if (t) { memcpy(cp, t->cp, sizeof t->cp); return t->n; }
    return cmap_find(m, code, &cp[0]) && cp[0] ? 1 : 0;
}

static int set_length(Charset set, const u8 *s, int n) { // of the code at s
    return set == UTF16 ? 2 + 2 * (n >= 4 && s[0] >= 0xD8 && s[0] < 0xDC) : s[0] < 0x81 || (set == SJIS && s[0] >= 0xA0 && s[0] < 0xE0) ? 1 : 2;
}
static int set_text(const CMap *m, const u8 *s, int n, u32 cp[8]) {
    char in[4], out[8], *a = in, *b = out;
    size_t left = (size_t)MIN(n, 4), room = sizeof out;
    memcpy(in, s, left);
    if (m->set == UTF16) return utf16_of(&(Obj){.kind = O_STR, .n = n, .s = in}, cp);
    if (!m->to) return 0;
    iconv(m->to, NULL, NULL, NULL, NULL);
    if (iconv(m->to, &a, &left, &b, &room) == (size_t)-1) return 0;
    return utf16_of(&(Obj){.kind = O_STR, .n = (int)(b - out), .s = out}, cp);
}

// ── Simple fonts: one byte, one glyph ───────────────────────────
static bool has_word(const char *s, const char *w) { return s && str_ifind(s, w); }
static const Obj *embedded(Pdf *p, const Obj *desc) {
    const Obj *f = pdf_get(p, desc, "FontFile2");
    if (f->kind != O_STREAM) f = pdf_get(p, desc, "FontFile3");
    if (f->kind != O_STREAM) f = pdf_get(p, desc, "FontFile");
    return f;
}
static void find_font(Pdf *p, PdfFont *f, const Obj *dict, const Obj *desc) {
    const Obj *file = embedded(p, desc), *base = pdf_get(p, dict, "BaseFont");
    if (file->kind == O_STREAM) {
        pdf_stream(p, file, &f->bytes, NULL, NULL);
        if (f->bytes.n) f->own = ofont_open((const u8 *)f->bytes.p, f->bytes.n);
        f->font = f->own;
    }
    if (f->font) return;
    const char *name = base->kind == O_NAME ? base->s : "";
    int flags = pdf_int(pdf_get(p, desc, "Flags"), 0), weight = pdf_int(pdf_get(p, desc, "FontWeight"), 0);
    bool mono = flags & 1 || has_word(name, "courier") || has_word(name, "mono"), serif = flags & 2 || has_word(name, "times") || (has_word(name, "serif") && !has_word(name, "sans"));
    if (weight < 100 || weight > 900) weight = flags & 1 << 18 ? 700 : 400;
    f->font = ofont_system(name, mono ? GENERIC_MONO : serif ? GENERIC_SERIF : GENERIC_SANS, weight, flags & 64 || pdf_num(pdf_get(p, desc, "ItalicAngle"), 0) != 0);
    f->borrowed = true;
}
static void open_simple(Pdf *p, PdfFont *f) {
    const Obj *d = f->dict, *desc = pdf_get(p, d, "FontDescriptor"), *enc = pdf_get(p, d, "Encoding"), *base = pdf_get(p, d, "BaseFont");
    const Obj *widths = pdf_get(p, d, "Widths"), *diff = pdf_get(p, enc, "Differences"), *named = enc->kind == O_NAME ? enc : pdf_get(p, enc, "BaseEncoding");
    const char *font_name = base->kind == O_NAME ? base->s : "";
    int first = pdf_int(pdf_get(p, d, "FirstChar"), 0), flags = pdf_int(pdf_get(p, desc, "Flags"), 0);
    if (!f->type3) find_font(p, f, d, desc);
    bool symbol = f->borrowed && has_word(font_name, "symbol"), dingbats = f->borrowed && has_word(font_name, "dingbats"), known = true;
    Encoding e = ENC_STANDARD;
    if (pdf_is(named, "WinAnsiEncoding")) e = ENC_WIN;
    else if (pdf_is(named, "MacRomanEncoding")) e = ENC_MAC;
    else if (!pdf_is(named, "StandardEncoding")) known = false;
    if (symbol || dingbats) e = symbol ? ENC_SYMBOL : ENC_DINGBATS, known = true;
    // What each code is called, where the file says so
    const char *names[256] = {0};
    for (int i = 0, code = 0; diff->kind == O_ARRAY && i < diff->n; i++) {
        const Obj *o = pdf_item(p, diff, i);
        if (o->kind == O_INT) code = pdf_int(o, 0);
        else if (o->kind == O_NAME) { if (code >= 0 && code < 256) names[code] = o->s; code++; }
    }
    double missing = pdf_num(pdf_get(p, desc, "MissingWidth"), 0) / 1000;
    const OFont *o = f->font;
    bool by_name = f->own && ofont_has_names(o), symbolic = flags & 4 && !(flags & 32);
    for (int c = 0; c < 256; c++) {
        int n = names[c] ? (int)strlen(names[c]) : 0, g = -1;
        u32 cp = names[c] ? glyph_name_cp(names[c], n) : known || !f->own ? encoding_cp(e, c) : 0;
        if (f->own && by_name) {
            const char *s = names[c];
            if (!s && known) s = e == ENC_STANDARD ? standard_name(c, &n) : glyph_cp_name(cp, &n);
            if (s) g = ofont_by_name(o, s, n);
            if (g < 0 && !names[c]) g = ofont_by_code(o, c);
            if (g < 0 && cp) { g = ofont_by_cp(o, cp); if (!g) g = -1; }
            if (g < 0 && names[c] && n > 1 && names[c][0] == 'g' && names[c][1] >= '0' && names[c][1] <= '9') g = atoi(names[c] + 1);
        } else if (f->own) { // TrueType: through its own table when symbolic, else by the character
            if (symbolic && !names[c]) g = ofont_by_code(o, c);
            if (g < 0) {
                u32 u = names[c] ? cp : encoding_cp(known ? e : ENC_WIN, c);
                if (u) { g = ofont_by_cp(o, u); if (!g) g = -1; }
            }
            if (g < 0 && names[c]) g = ofont_by_name(o, names[c], n);
            if (g < 0) g = ofont_by_code(o, c);
            if (!cp && !names[c]) cp = encoding_cp(ENC_WIN, c);
        } else if (o && cp) { g = ofont_by_cp(o, cp); if (!g) g = -1; }
        f->glyph[c] = g;
        f->cp[c] = cp ? cp : names[c] || symbol || dingbats ? 0 : encoding_cp(ENC_WIN, c);
        double w = widths->kind == O_ARRAY && c >= first && c - first < widths->n ? pdf_num(pdf_item(p, widths, c - first), 0) / 1000 : -1;
        if (w < 0) {
            w = missing;
            if (widths->kind != O_ARRAY && o && g >= 0) w = MAX(0, ofont_advance(o, g)); // one of the base 14
        }
        f->width[c] = w;
    }
    if (f->type3) {
        f->matrix = pdf_mat(p, pdf_get(p, d, "FontMatrix"));
        f->resources = pdf_get(p, d, "Resources");
        const Obj *procs = pdf_get(p, d, "CharProcs");
        for (int c = 0; c < 256; c++) {
            if (names[c]) f->proc[c] = pdf_get(p, procs, names[c]);
            f->width[c] *= 1000 * f->matrix.a; // type 3 widths are in the font's own units
        }
    }
}

// ── Composite fonts: codes, then CIDs, then glyphs ──────────────
static void open_composite(Pdf *p, PdfFont *f) {
    const Obj *d = pdf_item(p, pdf_get(p, f->dict, "DescendantFonts"), 0), *enc = pdf_get(p, f->dict, "Encoding"), *map = pdf_get(p, d, "CIDToGIDMap");
    if (pdf_get(p, f->dict, "DescendantFonts")->kind == O_DICT) d = pdf_get(p, f->dict, "DescendantFonts");
    find_font(p, f, d, pdf_get(p, d, "FontDescriptor"));
    f->codes = cmap_read(p, enc, false, 0);
    f->vertical = f->codes->vertical;
    if (map->kind == O_STREAM) {
        Buf b = {0};
        pdf_stream(p, map, &b, NULL, NULL);
        f->cid_gid = (u8 *)b.p;
        f->cid_gid_n = b.n / 2;
    }
    f->missing = pdf_num(pdf_get(p, d, "DW"), 1000) / 1000;
    const Obj *w = pdf_get(p, d, "W");
    Vec(typeof(*f->widths)) v = {0};
    for (int i = 0; w->kind == O_ARRAY && i + 1 < w->n && v.n < 200000;) {
        const Obj *from = pdf_item(p, w, i), *next = pdf_item(p, w, i + 1);
        if (from->kind != O_INT) { i++; continue; }
        u32 c = (u32)MAX(from->i, 0);
        if (next->kind == O_ARRAY) {
            for (int k = 0; k < next->n; k++) vec_push(&v, ((typeof(*f->widths)){c + (u32)k, c + (u32)k, pdf_num(pdf_item(p, next, k), 1000) / 1000}));
            i += 2;
        } else {
            vec_push(&v, ((typeof(*f->widths)){c, (u32)MAX(pdf_int(next, 0), 0), pdf_num(pdf_item(p, w, i + 2), 1000) / 1000}));
            i += 3;
        }
    }
    f->widths = v.v;
    f->nwidths = v.n;
    for (int i = 1; i < v.n; i++) if (v.v[i].from < v.v[i - 1].from) { // rarely out of order
        qsort(v.v, (size_t)v.n, sizeof *v.v, cmp_range);
        break;
    }
}
static double cid_width(const PdfFont *f, u32 cid) {
    int lo = 0, hi = f->nwidths;
    while (lo < hi) { int mid = (lo + hi) / 2; if (f->widths[mid].from <= cid) lo = mid + 1; else hi = mid; }
    return lo && cid <= f->widths[lo - 1].to ? f->widths[lo - 1].w : f->missing;
}

// ── From outside ────────────────────────────────────────────────
PdfFont *pdf_font(Pdf *p, const Obj *dict) {
    for (PdfFont *f = p->fonts; f; f = f->next) if (f->dict == dict) return f;
    PdfFont *f = xcalloc(1, sizeof *f);
    f->dict = dict;
    f->next = p->fonts;
    p->fonts = f;
    const Obj *kind = pdf_get(p, dict, "Subtype"), *uni = pdf_get(p, dict, "ToUnicode");
    f->type3 = pdf_is(kind, "Type3");
    f->composite = pdf_is(kind, "Type0");
    if (uni->kind == O_STREAM) f->unicode = cmap_read(p, uni, true, 0);
    if (f->composite) open_composite(p, f);
    else open_simple(p, f);
    f->ncache = f->font ? ofont_glyphs(f->font) : 0;
    f->cache = xcalloc((size_t)f->ncache, sizeof *f->cache);
    f->cached = xcalloc((size_t)f->ncache, 1);
    return f;
}
void pdf_fonts_free(Pdf *p) {
    for (PdfFont *f = p->fonts, *next; f; f = next) {
        next = f->next;
        for (int i = 0; i < f->ncache; i++) if (f->cached[i]) path_free(&f->cache[i]);
        for (int i = 0; i < COUNT(f->other); i++) path_free(&f->other[i]);
        free(f->cache);
        free(f->cached);
        free(f->widths);
        free(f->cid_gid);
        cmap_free(f->codes);
        cmap_free(f->unicode);
        ofont_free(f->own);
        buf_free(&f->bytes);
        free(f);
    }
    p->fonts = NULL;
}
bool pdf_next_char(PdfFont *f, const u8 *s, int n, int *at, PdfChar *o) {
    if (*at >= n || !work(80)) return false;
    *o = (PdfChar){.glyph = -1};
    if (!f->composite) {
        u32 c = o->code = s[(*at)++];
        o->bytes = 1;
        o->glyph = f->glyph[c];
        o->width = f->width[c];
        o->ncp = cmap_text(f->unicode, c, o->cp);
        if (!o->ncp && f->cp[c]) o->cp[0] = f->cp[c], o->ncp = 1;
        return true;
    }
    // How long the code is: as the map says, two bytes if it does not
    int len = 2;
    const CMap *m = f->codes;
    if (m->set) len = set_length(m->set, s + *at, n - *at);
    else if (m->spaces.n) {
        u32 v = 0;
        len = 0;
        for (int k = 1; k <= 4 && *at + k <= n && !len; k++) {
            v = v << 8 | s[*at + k - 1];
            if (!work(m->spaces.n)) return false;
            for (int i = 0; i < m->spaces.n && !len; i++) if (m->spaces.v[i].bytes == k && v >= m->spaces.v[i].from && v <= m->spaces.v[i].to) len = k;
        }
        if (!len) len = m->spaces.v[0].bytes;
    }
    len = CLAMP(len, 1, MIN(4, n - *at));
    u32 code = 0, cid;
    for (int k = 0; k < len; k++) code = code << 8 | s[(*at)++];
    o->code = code;
    o->bytes = len;
    if (!cmap_find(m, code, &cid)) cid = m->identity ? code : 0;
    o->width = cid_width(f, cid);
    o->ncp = cmap_text(f->unicode, code, o->cp);
    if (!o->ncp && m->set) o->ncp = set_text(m, s + *at - len, len, o->cp);
    if (m->set && !f->nwidths && len == 1) o->width = .5;
    if (f->borrowed) o->glyph = o->ncp && f->font ? ofont_by_cp(f->font, o->cp[0]) : 0;
    else if (f->cid_gid) o->glyph = cid < f->cid_gid_n ? f->cid_gid[2 * cid] << 8 | f->cid_gid[2 * cid + 1] : 0;
    else o->glyph = f->font ? ofont_by_cid(f->font, (int)MIN(cid, 0xFFFFFFu)) : -1;
    return true;
}
const Path *pdf_glyph(PdfFont *f, const PdfChar *c, double *squeeze) {
    *squeeze = 1;
    if (f->borrowed && c->ncp && (c->glyph <= 0 || !f->font)) { // the stand-in lacks it: look further
        u32 cp = c->cp[0];
        if (cp <= 32 || cp == 0xA0) return NULL;
        int i = (int)(cp % COUNT(f->other));
        if (f->other_cp[i] != cp) {
            path_clear(&f->other[i]);
            f->other_cp[i] = cp;
            const OFont *o = ofont_with(cp, false, 400);
            int g = o ? ofont_by_cp(o, cp) : 0;
            if (g) { ofont_outline(o, g, &f->other[i]); f->other_width[i] = ofont_advance(o, g); }
        }
        if (f->other_width[i] > c->width && c->width > 0) *squeeze = c->width / f->other_width[i];
        return &f->other[i];
    }
    int g = c->glyph;
    if (g < 0 || g >= f->ncache) return NULL;
    if (!f->cached[g]) { f->cached[g] = 1; ofont_outline(f->font, g, &f->cache[g]); }
    if (f->borrowed) { // letters made for another width
        double w = ofont_advance(f->font, g);
        if (w > 0 && c->width > 0 && fabs(w - c->width) > .02 * w) *squeeze = CLAMP(c->width / w, .5, 1.15);
    }
    return &f->cache[g];
}
