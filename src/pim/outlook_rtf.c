// The text of a letter from Outlook: RTF, packed ([MS-OXRTFCP]); often HTML is wrapped into it, and is taken out again whole ([MS-OXRTFEX]).
#include "pim/outlook.h"

bool rtf_unpack(const u8 *p, size_t n, Buf *out, bool *lost) { // lost: as in Outlook
    static const char BEGIN[] = "{\\rtf1\\ansi\\mac\\deff0\\deftab720{\\fonttbl;}{\\f0\\fnil \\froman \\fswiss \\fmodern \\fscript \\fdecor MS Sans SerifSymbolArialTimes New RomanCourier"
                                "{\\colortbl\\red0\\green0\\blue0\r\n\\par \\pard\\plain\\f0\\fs20\\b\\i\\u\\tab\\tx";
    if (n < 16) return false;
    const size_t whole = le32(p + 4);
    const u32 kind = le32(p + 8);
    p += 16, n -= 16;
    if (kind == 0x414C454D) { buf_add(out, p, MIN(n, whole)); *lost |= n < whole; return true; }
    if (kind != 0x75465A4C) return false;
    char seen[4096] = {0};
    memcpy(seen, BEGIN, sizeof BEGIN - 1);
    size_t to = sizeof BEGIN - 1, from = out->n;
    for (size_t i = 0; i < n;) {
        const u8 flags = p[i++];
        for (int bit = 0; bit < 8 && i < n; bit++) {
            if (!(flags >> bit & 1)) { buf_ch(out, seen[to++ & 4095] = (char)p[i++]); }
            else {
                if (i + 2 > n) break;
                size_t at = (size_t)p[i] << 4 | p[i + 1] >> 4, len = (p[i + 1] & 15) + 2u;
                i += 2;
                if (at == (to & 4095)) return true; // the end
                while (len--) { buf_ch(out, seen[to & 4095] = seen[at++ & 4095]); to++; }
            }
            if (out->n - from >= whole) return true;
        }
    }
    *lost = true;
    return true;
}

typedef struct { bool skip, tag, hidden, fonts; int font, after; } Group; // tag: HTML of the sender. hidden: only for those who read RTF. after: so many signs stand behind \u for others
typedef struct { Buf *out, raw; int set; } Words; // raw: bytes of the character set `set`, not yet read
static const char *set_name(int cp, char name[24]) {
    if (cp == 65001) return "utf-8";
    if (cp >= 28591 && cp <= 28606) snprintf(name, 24, "iso-8859-%d", cp - 28590); else snprintf(name, 24, "cp%d", cp);
    return name;
}
static void flush(Words *w) {
    char name[24];
    if (w->raw.n) charset_to_utf8(set_name(w->set, name), w->raw.p, w->raw.n, w->out);
    w->raw.n = 0;
}
static void byte(Words *w, int set, char c) {
    if (w->raw.n && w->set != set) flush(w);
    w->set = set;
    buf_ch(&w->raw, c);
}
static void sign(Words *w, u32 c) { flush(w); buf_utf8(w->out, c); }
static int set_of_font(int charset) { // \fcharset
    static const int sets[][2] = {{0, 1252}, {77, 10000}, {128, 932}, {129, 949}, {134, 936}, {136, 950}, {161, 1253}, {162, 1254}, {163, 1258}, {177, 1255}, {178, 1256}, {186, 1257}, {204, 1251}, {222, 874}, {238, 1250}};
    for (int i = 0; i < COUNT(sets); i++) if (sets[i][0] == charset) return sets[i][1];
    return 0;
}
static const struct { const char *word; u32 c; } signs[] = {{"tab", '\t'}, {"lquote", 0x2018}, {"rquote", 0x2019}, {"ldblquote", 0x201C}, {"rdblquote", 0x201D}, {"bullet", 0x2022}, {"endash", 0x2013}, {"emdash", 0x2014},
    {"enspace", 0x2002}, {"emspace", 0x2003}, {"zwj", 0x200D}, {"zwnj", 0x200C}};
enum { SEEN = 10 }; // so many of these somebody would have seen: pictures, and words that stand elsewhere on a page
static const char *const silent[] = {"pict", "objdata", "header", "footer", "headerl", "headerr", "headerf", "footerl", "footerr", "footnote", "footerf", "object", "colortbl", "stylesheet", "info", "fldinst", "listtable", "listoverridetable", "revtbl", "rsidtbl", "generator", "themedata", "datastore", "xmlnstbl", "filetbl"};

bool rtf_words(const char *p, size_t n, Buf *out, bool *lost) {
    enum { DEEPEST = 200, FONTS = 1 << 15 };
    const char *end = p + n;
    const bool html = memmem(p, MIN(n, 4096), "\\fromhtml", 9) != NULL;
    Group g[DEEPEST] = {{.after = 1}}, *now = g;
    int depth = 0, set = 1252, leave = 0, below = 0; // below: groups deeper than are remembered
    u32 high = 0;                                   // the first half of a pair
    int *fonts = xcalloc(FONTS, sizeof *fonts);     // the character set of each, 0: not said
    Words w = {out, {0}, 1252};
    for (const char *s = p; s < end;) {
        const char c = *s++;
        const bool quiet = now->skip || now->hidden || below;
        const int here = !now->tag && fonts[now->font] ? fonts[now->font] : set;
        if (c == '{') {
            leave = 0;
            if (below || depth + 1 >= DEEPEST) { below++; continue; }
            g[depth + 1] = g[depth]; now = &g[++depth];
            continue;
        }
        if (c == '}') {
            leave = 0;
            if (below) below--; else if (depth) now = &g[--depth];
            continue;
        }
        if (c == '\r' || c == '\n') continue;
        if (c != '\\' || s >= end) { if (leave) leave--; else if (!quiet) byte(&w, here, c); continue; }
        if (!((*s | 32) >= 'a' && (*s | 32) <= 'z')) { // a sign
            const char k = *s++;
            if (k == '\'' && end - s >= 2) {
                char hex[3] = {s[0], s[1], 0};
                s += 2;
                if (leave) leave--; else if (!quiet) byte(&w, here, (char)strtoul(hex, NULL, 16));
            } else if (k == '*') { // may be left out by whoever does not know it
                const char *t = s;
                while (t < end && (*t == ' ' || *t == '\r' || *t == '\n')) t++;
                if (html && end - t > 8 && !memcmp(t, "\\htmltag", 8)) now->tag = true; else now->skip = true;
            } else if (leave) leave--;
            else if (quiet) {}
            else if (strchr("\\{}", k)) byte(&w, here, k);
            else if (k == '~') sign(&w, 0xA0);
            else if (k == '_') sign(&w, 0x2011);
            else if (k == '\r' || k == '\n') buf_str((flush(&w), out), "\r\n");
            continue;
        }
        char word[32];
        int k = 0;
        for (; s < end && (*s | 32) >= 'a' && (*s | 32) <= 'z'; s++) if (k < (int)sizeof word - 1) word[k++] = *s;
        word[k] = 0;
        const bool minus = s < end && *s == '-';
        const char *digits = s + minus;
        i64 v = 0;
        bool given = false;
        for (; digits < end && *digits >= '0' && *digits <= '9'; digits++) { given = true; if (v < 100000000) v = v * 10 + *digits - '0'; }
        if (given) s = digits, v = minus ? -v : v;
        if (s < end && *s == ' ') s++;
        if (str_eq(word, "bin")) { s += CLAMP(v, 0, end - s); continue; }
        if (str_eq(word, "f") || str_eq(word, "deff")) { now->font = (int)CLAMP(v, 0, FONTS - 1); continue; }
        if (str_eq(word, "htmlrtf")) { now->hidden = !given || v; continue; }
        if (str_eq(word, "ansicpg")) { set = (int)CLAMP(v, 1, 99999); continue; }
        if (str_eq(word, "uc")) { now->after = (int)CLAMP(v, 0, 100); continue; }
        if (str_eq(word, "fonttbl")) { now->fonts = now->skip = true; continue; }
        if (now->fonts && str_eq(word, "fcharset")) fonts[now->font] = set_of_font((int)v);
        if (now->fonts && str_eq(word, "cpg")) fonts[now->font] = (int)CLAMP(v, 1, 99999);
        if (str_eq(word, "u") && given) {
            if (leave) { leave--; continue; }
            u32 u = (u32)v & 0xFFFF;
            leave = now->after;
            if (quiet) continue;
            if (u >= 0xD800 && u < 0xDC00) { high = u; continue; }
            if (u >= 0xDC00 && u < 0xE000) { if (!high) continue; u = 0x10000 + ((high - 0xD800) << 10) + (u - 0xDC00); }
            high = 0;
            sign(&w, u ? u : 0xFFFD);
            continue;
        }
        if (leave) { leave--; continue; }
        for (int i = 0; i < SEEN && !html; i++) *lost |= str_eq(word, silent[i]);
        for (int i = 0; i < COUNT(silent) && !now->skip; i++) now->skip = str_eq(word, silent[i]);
        if (quiet || now->skip) continue;
        if (str_eq(word, "par") || str_eq(word, "line") || str_eq(word, "sect") || str_eq(word, "page") || (!html && str_eq(word, "row"))) { flush(&w); buf_str(out, "\r\n"); continue; }
        if (!html && str_eq(word, "cell")) { sign(&w, '\t'); continue; }
        for (int i = 0; i < COUNT(signs); i++) if (str_eq(word, signs[i].word)) sign(&w, signs[i].c);
    }
    flush(&w);
    buf_free(&w.raw);
    free(fonts);
    return html;
}
