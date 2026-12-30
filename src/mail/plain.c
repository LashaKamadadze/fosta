// The words of some HTML, without a parser: for previews, for quoting where nothing else can be had, and to know whether there are
// any. This is the one place in the program itself that reads HTML of strangers (all else is done in the box), so it keeps no
// tree, allocates nothing, goes through the input once and holds to `end`. It cuts tags, comments and raw text exactly as
// html/parse.c does: a letter whose words the reader would show must never be called empty. Where the two differ this one sees more:
// what a style hides, buttons, lists to choose from.
#include "html/html.h"
#include "mail/model.h"

typedef struct {
    const char *s, *end;
    char tag[12];        // the last one, in small letters; "" when it is longer
    bool closing, no_comment, no_raw[3]; // an end that is missing once is missing for good
    int hidden;          // so deep in elements of the name `in`, of which nothing is shown
    bool tags_only;      // no text is asked for
    bool passed;         // something was passed over, a sheet or a drawing
    const char *from, *attr;           // where the last tag begins, and its attributes
    const char *class; size_t class_n; // of it
    bool cites;          // of it: marked as a quotation, type=cite or cite=...
    char in[12];
} Scan;
enum { AT_END = 0x110000, AT_TAG };

static char low(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; }
static bool letter(char c) { return low(c) >= 'a' && low(c) <= 'z'; }
static bool space(char c) { return c == ' ' || (c >= 9 && c <= 13); }
static bool one_of(const char *name, const char *const *list) { while (*list && strcmp(name, *list)) list++; return *list != NULL; }
static const char *behind(const char *s, const char *end) { const char *e = memchr(s, '>', (size_t)(end - s)); return e ? e + 1 : end; }

static const char *comment_end(Scan *z) { // s stands at "<!--"
    const char *q = z->s + 4, *end = z->end;
    if (q < end && *q == '>') return q + 1;
    if (end - q >= 2 && q[0] == '-' && q[1] == '>') return q + 2;
    for (; !z->no_comment && (q = memchr(q, '-', (size_t)(end - q))); q++) {
        if (end - q >= 3 && q[1] == '-' && q[2] == '>') return q + 3;
        if (end - q >= 4 && q[1] == '-' && q[2] == '!' && q[3] == '>') return q + 4;
    }
    z->no_comment = true;
    return behind(z->s, end); // it never ends: the reader shows what follows, too
}
static const char *raw_end(const char *s, const char *end, const char *name) { // the "</name" that ends raw text
    size_t n = strlen(name);
    for (; (s = memchr(s, '<', (size_t)(end - s))); s++) {
        if ((size_t)(end - s) < n + 2) return NULL;
        size_t i = 0;
        while (s[1] == '/' && i < n && low(s[2 + i]) == name[i]) i++;
        const char *q = s + 2 + n;
        if (i == n && (q >= end || space(*q) || *q == '>' || *q == '/')) return s;
    }
    return NULL;
}
static bool named(const char *s, size_t n, const char *name) {
    size_t i = 0;
    while (i < n && name[i] && low(s[i]) == name[i]) i++;
    return i == n && !name[i];
}
static void attribute(Scan *z, const char *name, size_t nn, const char *v, size_t n) { // of two with one name the first counts
    if (named(name, nn, "class")) { if (!z->class) z->class = v, z->class_n = n; }
    else if (named(name, nn, "cite") || (named(name, nn, "type") && named(v, n, "cite"))) z->cites = true;
}
static const char *attributes(Scan *z, const char *s, const char *end, bool *self_close) { // a '>' between quotes ends no tag
    *self_close = false;
    z->class = NULL, z->class_n = 0, z->cites = false;
    while (s < end) {
        while (s < end && (space(*s) || *s == '/')) *self_close = *s++ == '/';
        if (s >= end) break;
        if (*s == '>') return s + 1;
        *self_close = false;
        const char *name = s;
        if (*s == '=') s++;
        while (s < end && !space(*s) && *s != '/' && *s != '>' && *s != '=') s++;
        size_t nn = (size_t)(s - name);
        while (s < end && space(*s)) s++;
        if (s >= end || *s != '=') continue;
        s++;
        while (s < end && space(*s)) s++;
        if (s < end && (*s == '"' || *s == '\'')) {
            const char *e = memchr(s + 1, *s, (size_t)(end - s - 1));
            if (e) { attribute(z, name, nn, s + 1, (size_t)(e - s - 1)); s = e + 1; continue; }
            while (s < end && *s != '>') s++; // the quote never ends
        } else {
            const char *v = s;
            while (s < end && !space(*s) && *s != '>') s++;
            attribute(z, name, nn, v, (size_t)(s - v));
        }
    }
    return end;
}
// In the order of strcmp. Bare: good without a ';' too. All names that stand for something not to be seen are among them
static const struct { char name[15]; bool bare; u16 cp; } NAMES[] = {
    {"AElig", 1, 0xC6}, {"AMP", 1, 0x26}, {"Aacute", 1, 0xC1}, {"Acirc", 1, 0xC2}, {"Agrave", 1, 0xC0}, {"Aring", 1, 0xC5}, {"Atilde", 1, 0xC3},
    {"Auml", 1, 0xC4}, {"COPY", 1, 0xA9}, {"Ccedil", 1, 0xC7}, {"ETH", 1, 0xD0}, {"Eacute", 1, 0xC9}, {"Ecirc", 1, 0xCA}, {"Egrave", 1, 0xC8},
    {"Euml", 1, 0xCB}, {"GT", 1, 0x3E}, {"Iacute", 1, 0xCD}, {"Icirc", 1, 0xCE}, {"Igrave", 1, 0xCC}, {"Iuml", 1, 0xCF}, {"LT", 1, 0x3C},
    {"NoBreak", 0, 0x2060}, {"Ntilde", 1, 0xD1}, {"OElig", 0, 0x152}, {"Oacute", 1, 0xD3}, {"Ocirc", 1, 0xD4}, {"Ograve", 1, 0xD2},
    {"Oslash", 1, 0xD8}, {"Otilde", 1, 0xD5}, {"Ouml", 1, 0xD6}, {"QUOT", 1, 0x22}, {"REG", 1, 0xAE}, {"Scaron", 0, 0x160}, {"THORN", 1, 0xDE},
    {"Uacute", 1, 0xDA}, {"Ucirc", 1, 0xDB}, {"Ugrave", 1, 0xD9}, {"Uuml", 1, 0xDC}, {"Yacute", 1, 0xDD}, {"Yuml", 0, 0x178},
    {"ZeroWidthSpace", 0, 0x200B}, {"aacute", 1, 0xE1}, {"acirc", 1, 0xE2}, {"acute", 1, 0xB4}, {"aelig", 1, 0xE6}, {"agrave", 1, 0xE0},
    {"amp", 1, 0x26}, {"apos", 0, 0x27}, {"aring", 1, 0xE5}, {"atilde", 1, 0xE3}, {"auml", 1, 0xE4}, {"bdquo", 0, 0x201E}, {"brvbar", 1, 0xA6},
    {"bull", 0, 0x2022}, {"ccedil", 1, 0xE7}, {"cedil", 1, 0xB8}, {"cent", 1, 0xA2}, {"check", 0, 0x2713}, {"copy", 1, 0xA9}, {"curren", 1, 0xA4},
    {"dagger", 0, 0x2020}, {"darr", 0, 0x2193}, {"deg", 1, 0xB0}, {"divide", 1, 0xF7}, {"eacute", 1, 0xE9}, {"ecirc", 1, 0xEA}, {"egrave", 1, 0xE8},
    {"emsp", 0, 0x2003}, {"emsp13", 0, 0x2004}, {"emsp14", 0, 0x2005}, {"ensp", 0, 0x2002}, {"eth", 1, 0xF0}, {"euml", 1, 0xEB}, {"euro", 0, 0x20AC},
    {"frac12", 1, 0xBD}, {"frac14", 1, 0xBC}, {"frac34", 1, 0xBE}, {"ge", 0, 0x2265}, {"gt", 1, 0x3E}, {"hairsp", 0, 0x200A}, {"hellip", 0, 0x2026},
    {"iacute", 1, 0xED}, {"icirc", 1, 0xEE}, {"iexcl", 1, 0xA1}, {"igrave", 1, 0xEC}, {"iquest", 1, 0xBF}, {"iuml", 1, 0xEF}, {"laquo", 1, 0xAB},
    {"larr", 0, 0x2190}, {"ldquo", 0, 0x201C}, {"le", 0, 0x2264}, {"lrm", 0, 0x200E}, {"lsaquo", 0, 0x2039}, {"lsquo", 0, 0x2018}, {"lt", 1, 0x3C},
    {"macr", 1, 0xAF}, {"mdash", 0, 0x2014}, {"micro", 1, 0xB5}, {"middot", 1, 0xB7}, {"minus", 0, 0x2212}, {"nbsp", 1, 0xA0}, {"ndash", 0, 0x2013},
    {"ne", 0, 0x2260}, {"not", 1, 0xAC}, {"ntilde", 1, 0xF1}, {"numero", 0, 0x2116}, {"numsp", 0, 0x2007}, {"oacute", 1, 0xF3}, {"ocirc", 1, 0xF4},
    {"oelig", 0, 0x153}, {"ograve", 1, 0xF2}, {"ordf", 1, 0xAA}, {"ordm", 1, 0xBA}, {"oslash", 1, 0xF8}, {"otilde", 1, 0xF5}, {"ouml", 1, 0xF6},
    {"para", 1, 0xB6}, {"permil", 0, 0x2030}, {"plusmn", 1, 0xB1}, {"pound", 1, 0xA3}, {"puncsp", 0, 0x2008}, {"quot", 1, 0x22}, {"raquo", 1, 0xBB},
    {"rarr", 0, 0x2192}, {"rdquo", 0, 0x201D}, {"reg", 1, 0xAE}, {"rlm", 0, 0x200F}, {"rsaquo", 0, 0x203A}, {"rsquo", 0, 0x2019},
    {"sbquo", 0, 0x201A}, {"scaron", 0, 0x161}, {"sect", 1, 0xA7}, {"shy", 1, 0xAD}, {"sup1", 1, 0xB9}, {"sup2", 1, 0xB2}, {"sup3", 1, 0xB3},
    {"szlig", 1, 0xDF}, {"thinsp", 0, 0x2009}, {"thorn", 1, 0xFE}, {"times", 1, 0xD7}, {"trade", 0, 0x2122}, {"uacute", 1, 0xFA}, {"uarr", 0, 0x2191},
    {"ucirc", 1, 0xFB}, {"ugrave", 1, 0xF9}, {"uml", 1, 0xA8}, {"uuml", 1, 0xFC}, {"yacute", 1, 0xFD}, {"yen", 1, 0xA5}, {"yuml", 1, 0xFF},
    {"zwj", 0, 0x200D}, {"zwnj", 0, 0x200C},
};
static u32 named_character(const char *s, size_t n, bool bare) { // by halves: a letter may be nothing but '&'
    int lo = 0, hi = COUNT(NAMES) - 1;
    while (lo <= hi) {
        int at = (lo + hi) / 2, d = strncmp(NAMES[at].name, s, n);
        if (!d && NAMES[at].name[n]) d = 1;
        if (!d) return bare && !NAMES[at].bare ? 0 : NAMES[at].cp;
        if (d < 0) lo = at + 1; else hi = at - 1;
    }
    return 0;
}
static u32 reference(Scan *z) { // at '&'
    static const u16 WINDOWS[32] = {0x20AC, 0x81, 0x201A, 0x192, 0x201E, 0x2026, 0x2020, 0x2021, 0x2C6, 0x2030, 0x160, 0x2039, 0x152, 0x8D, 0x17D, 0x8F,
        0x90, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014, 0x2DC, 0x2122, 0x161, 0x203A, 0x153, 0x9D, 0x17E, 0x178};
    const char *s = ++z->s, *end = z->end;
    size_t left = (size_t)(end - s);
    if (left && *s == '#') {
        bool hex = left > 1 && low(s[1]) == 'x';
        u32 v = 0;
        const char *from = s += 1 + hex;
        for (; s < end; s++) {
            int d = *s >= '0' && *s <= '9' ? *s - '0' : hex && low(*s) >= 'a' && low(*s) <= 'f' ? low(*s) - 'a' + 10 : -1;
            if (d < 0) break;
            v = MIN(v * (hex ? 16 : 10) + (u32)d, 0x110000u);
        }
        if (s == from) return '&';
        z->s = s + (s < end && *s == ';');
        if (v >= 0x80 && v < 0xA0) v = WINDOWS[v - 0x80];
        return !v || v > 0x10FFFF || (v >= 0xD800 && v < 0xE000) ? 0xFFFD : v;
    }
    size_t n = 0;
    while (n < left && n < 32 && (letter(s[n]) || (s[n] >= '0' && s[n] <= '9'))) n++;
    u32 cp = n < sizeof NAMES[0].name && n < left && s[n] == ';' ? named_character(s, n, false) : 0;
    if (cp) { z->s = s + n + 1; return cp; }
    for (size_t k = MIN(n, 6); k >= 2; k--) if ((cp = named_character(s, k, true))) { z->s = s + k; return cp; }
    return '&';
}
static u32 next(Scan *z) { // a character that is text, AT_TAG or AT_END
    static const char *const RAW[] = {"title", "iframe", "textarea", "style", "script", NULL};
    static const char *const HIDDEN[] = {"object", "svg", "template", "xml", NULL};
    const char *end = z->end;
    while (z->s < end) {
        const char *s = z->s;
        if (*s != '<') {
            if (z->hidden || z->tags_only) { const char *lt = memchr(s, '<', (size_t)(end - s)); z->s = lt ? lt : end; continue; }
            if (!*s) { z->s++; continue; }
            return *s == '&' ? reference(z) : utf8_next(&z->s, end);
        }
        char c = s + 1 < end ? s[1] : 0;
        z->closing = c == '/';
        const char *name = s + 1 + z->closing, *q = name;
        if (c == '!' || c == '?' || (z->closing && (name >= end || !letter(*name)))) {
            z->s = end - s >= 4 && !memcmp(s, "<!--", 4) ? comment_end(z) : behind(s, end);
            continue;
        }
        if (name >= end || !letter(*name)) { z->s++; if (z->hidden) continue; return '<'; } // "1 < 2"
        while (q < end && !space(*q) && *q != '>' && *q != '/') q++;
        size_t n = (size_t)(q - name);
        if (n >= sizeof z->tag) n = 0;
        for (size_t i = 0; i < n; i++) z->tag[i] = low(name[i]);
        z->tag[n] = 0;
        bool self_close;
        z->from = s, z->attr = q;
        z->s = attributes(z, q, end, &self_close);
        if (z->hidden) { if (!strcmp(z->tag, z->in)) z->hidden += z->closing ? -1 : !self_close; continue; }
        if (memchr(z->tag, 0, n)) z->tag[0] = 0; // no name that we know has a zero in it
        if (z->closing) return AT_TAG;
        int raw = 0;
        while (RAW[raw] && strcmp(RAW[raw], z->tag)) raw++;
        if (RAW[raw]) {
            z->passed = true;
            const char *e = raw < 3 && z->no_raw[raw] ? NULL : raw_end(z->s, end, z->tag);
            if (e) z->s = behind(e, end);
            else if (raw < 3) z->no_raw[raw] = true; // what follows is shown
            else z->s = end;
            continue;
        }
        if (one_of(z->tag, HIDDEN)) { z->passed = true; if (!self_close) z->hidden = 1, memcpy(z->in, z->tag, sizeof z->in); continue; }
        return AT_TAG;
    }
    return AT_END;
}

static bool to_be_seen(u32 c) {
    return c > 32 && c != 127 && !(c >= 0x80 && c < 0xA0) && c != 0xAD && !cp_is_space(c) && !(c >= 0x200B && c <= 0x200F) && !(c >= 0x202A && c <= 0x202E) &&
           !(c >= 0x2060 && c <= 0x206F) && c != 0xFEFF && c != 0xFFFD;
}
bool words_in(const char *s) {
    for (const char *end = s ? s + strlen(s) : s; s < end;) if (to_be_seen(utf8_next(&s, end))) return true;
    return false;
}
bool html_has_words(const char *html, size_t n) {
    static const char *const SEEN[] = {"hr", "li", "img", "image", NULL}; // a line, a dot, a picture and what stands for it
    if (n > 24 << 20) return true; // more than the reader reads: nobody can tell
    Scan z = {.s = html, .end = html + n};
    for (u32 c; (c = next(&z)) != AT_END;) if (c == AT_TAG ? !z.closing && one_of(z.tag, SEEN) : to_be_seen(c)) return true;
    return false;
}
bool html_hollow(const char *html, const char *text) {
    if (!words_in(text) || !html) return false;
    if (strcasestr(html, "<img") || strcasestr(html, "url(") || strcasestr(html, "background=")) return false;
    return !html_has_words(html, strlen(html));
}
static void words_of(const char *html, size_t n, Buf *out) {
    static const char *const LINES[] = {"p", "div", "li", "tr", "h1", "h2", "h3", "h4", "h5", "h6", NULL};
    static const char *const BLOCKS[] = {"blockquote", "ul", "ol", "table", "pre", "section", "article", "header", "footer", "main", "address", "center", "dl", "dt", "dd", "hr", NULL};
    Scan z = {.s = html, .end = html + n};
    bool gap = true;
    for (u32 c; (c = next(&z)) != AT_END;) {
        if (c == AT_TAG) {
            bool line = one_of(z.tag, LINES);
            if (!strcmp(z.tag, "br") || (z.closing && line) || (!gap && (line || one_of(z.tag, BLOCKS)))) buf_ch(out, '\n'), gap = true;
            else if (!gap && (!strcmp(z.tag, "td") || !strcmp(z.tag, "th"))) buf_ch(out, ' '), gap = true;
            continue;
        }
        bool sp = c < 0x80 && space((char)c);
        if (!sp) buf_utf8(out, c == 0xA0 ? ' ' : c); else if (!gap) buf_ch(out, ' ');
        gap = sp;
    }
    buf_add(out, "", 0);
}

// ── The parts of a draft ────────────────────────────────────────
// Only the class of an element is a mark: words of a letter, a title or an address that look like one mean nothing
static bool class_is(const Scan *z, const char *word) {
    size_t w = strlen(word);
    for (size_t i = 0; i < z->class_n;) {
        while (i < z->class_n && space(z->class[i])) i++;
        size_t from = i;
        while (i < z->class_n && !space(z->class[i])) i++;
        if (i - from == w && !memcmp(z->class + from, word, w)) return true;
    }
    return false;
}
static bool quotes_ours(const Scan *z) { return class_is(z, "fosta-quote"); }
static bool quotes(const Scan *z) { return class_is(z, "gmail_quote") || class_is(z, "moz-cite-prefix") || (z->cites && !strcmp(z->tag, "blockquote")); }
static const char *const VOID[] = {"br", "hr", "img", "col", "wbr", "input", "meta", "link", "area", "base", "embed", "param", "source", "track", NULL};
static bool signs(const Scan *z) { return class_is(z, "fosta-signature") || class_is(z, "gmail_signature") || class_is(z, "moz-signature"); }
// The element that has just begun; z goes on behind it. False: where it ends is in doubt, because something in it is not closed in turn. A
// parser would pass over an end that belongs to nothing, or close more than one with it
static bool element(Scan *z, const char *html, bool alone, HtmlPart *p) { // alone: no quotation may be in it
    static const char *const LOOSE[] = {"p", "li", "dt", "dd", "td", "th", "tr", "tbody", "thead", "tfoot", "colgroup", "option", NULL}; // their ends may be left out
    char open[256][sizeof z->tag];
    int depth = 1;
    memcpy(open[0], z->tag, sizeof z->tag);
    *p = (HtmlPart){.at = (size_t)(z->from - html), .in = (size_t)(z->s - html)};
    for (u32 c; (c = next(z)) != AT_END;) {
        if (c != AT_TAG || one_of(z->tag, VOID)) continue;
        if (!z->closing) {
            if (depth == COUNT(open) || (alone && (quotes_ours(z) || quotes(z)))) return false;
            memcpy(open[depth++], z->tag, sizeof z->tag);
            continue;
        }
        while (depth > 1 && strcmp(open[depth - 1], z->tag) && one_of(open[depth - 1], LOOSE)) depth--;
        if (strcmp(open[depth - 1], z->tag)) return false;
        if (!--depth) { p->in_end = (size_t)(z->from - html), p->end = (size_t)(z->s - html); return true; }
    }
    return false;
}
static void to_the_end(Scan *z, const char *html, HtmlPart *p) { // of the letter: before a </body> behind which there is nothing. One that is followed by something came with what is quoted
    p->end = (size_t)(z->end - html);
    z->tags_only = false;
    for (u32 c; (c = next(z)) != AT_END;) {
        if (c == AT_TAG && z->closing && !strcmp(z->tag, "body")) p->end = (size_t)(z->from - html);
        else if (c == AT_TAG ? !z->closing || strcmp(z->tag, "html") : to_be_seen(c)) p->end = (size_t)(z->end - html);
    }
    p->in_end = p->end;
}
void html_parts(const char *html, size_t n, HtmlPart *signature, HtmlPart *quote) {
    Scan z = {.s = html, .end = html + n, .tags_only = true};
    bool no_signature = false;
    int divs = 0;
    Scan mark = z;
    *signature = *quote = (HtmlPart){0};
    for (u32 c; (c = next(&z)) != AT_END;) {
        if (c != AT_TAG) continue;
        bool doubt = quote->end && !z.closing && (quotes_ours(&z) || quotes(&z)); // a second one: words of a stranger once more
        if (z.closing) {
            if (strcmp(z.tag, "div") || --divs >= 0) continue;
            divs = 0;
            doubt = quote->end; // it ends nothing: the quotation was closed too early, by an end that came from inside of it
            if (!doubt) continue;
        }
        if (doubt) {
            to_the_end(&mark, html, quote);
            if (signature->at >= quote->at) *signature = (HtmlPart){0}; // then this came from inside as well
            return;
        }
        if (quotes_ours(&z) || quotes(&z)) {
            bool ours = quotes_ours(&z);
            mark = z;
            if (!ours) { *quote = (HtmlPart){.at = (size_t)(z.from - html), .in = (size_t)(z.from - html)}; to_the_end(&z, html, quote); return; }
            bool whole = element(&z, html, false, quote);
            quote->ours = true;
            if (!whole) { to_the_end(&mark, html, quote); return; }
        } else if (!no_signature && !signature->end && !strcmp(z.tag, "div") && signs(&z)) {
            Scan was = z;
            if (!element(&z, html, true, signature)) *signature = (HtmlPart){0}, z = was, no_signature = true, divs++; // asked once, so that this stays one pass
        } else divs += !strcmp(z.tag, "div");
    }
}
bool html_element(const char *html, size_t n, const char *name, HtmlPart *out) {
    Scan z = {.s = html, .end = html + n, .tags_only = true};
    *out = (HtmlPart){0};
    for (u32 c; (c = next(&z)) != AT_END;) if (c == AT_TAG && !z.closing && !strcmp(z.tag, name)) {
        if (!element(&z, html, false, out)) out->in_end = out->end = n;
        return true;
    }
    return false;
}
bool html_closed(const char *html, size_t n, bool marks) { // not the scan, which goes on whatever comes: a grammar so narrow that nobody can read it in two ways
    static const char *const NEVER[] = {"title", "iframe", "textarea", "style", "script", "object", "svg", "template", "xml", "math", "select", "plaintext", "xmp", "noscript", "noembed", "noframes", "html", "head", "body", "frame", "frameset", NULL};
    char open[250][sizeof ((Scan *)0)->tag]; // less than element() allows: something goes around it
    int depth = 0;
    const char *s = html, *end = html + n;
    if (memchr(html, 0, n)) return false;
    while ((s = memchr(s, '<', (size_t)(end - s)))) {
        Scan z = {0};
        size_t k = 0;
        bool closing = ++s < end && *s == '/';
        s += closing;
        for (; s < end && (letter(*s) || (k && *s >= '0' && *s <= '9')); s++) { if (k == sizeof z.tag - 1) return false; z.tag[k++] = low(*s); }
        if (!k || one_of(z.tag, NEVER)) return false;
        while (!closing && s < end && *s == ' ') {
            const char *name = ++s;
            while (s < end && (letter(*s) || *s == '-' || (*s >= '0' && *s <= '9'))) s++;
            size_t nn = (size_t)(s - name);
            if (!nn || end - s < 2 || s[0] != '=' || s[1] != '"') return false;
            const char *v = s + 2, *q = memchr(v, '"', (size_t)(end - v));
            if (!q || memchr(v, '<', (size_t)(q - v)) || memchr(v, '>', (size_t)(q - v))) return false;
            attribute(&z, name, nn, v, (size_t)(q - v));
            s = q + 1;
        }
        if (s >= end || *s++ != '>') return false;
        if (!marks && (quotes_ours(&z) || quotes(&z) || signs(&z))) return false;
        if (one_of(z.tag, VOID)) { if (closing) return false; continue; }
        if (!closing) {
            if (depth == COUNT(open)) return false;
            memcpy(open[depth++], z.tag, sizeof z.tag);
        } else if (!depth || strcmp(open[--depth], z.tag)) return false;
    }
    return !depth;
}
bool html_is_blank(const char *html, size_t n) {
    static const char *const SEEN[] = {"hr", "li", "img", "image", "table", NULL};
    Scan z = {.s = html, .end = html + n};
    for (u32 c; (c = next(&z)) != AT_END;) if (c == AT_TAG ? !z.closing && one_of(z.tag, SEEN) : to_be_seen(c)) return false;
    return !z.passed;
}
bool html_has_format(const char *html, size_t n) {
    static const char *const PLAIN[] = {"div", "p", "br", "span", "html", "head", "body", NULL};
    static const char *const LOOKS[] = {"color", "font-", "text-decoration", "text-align:center", "text-align:right", "text-align: center", "text-align: right"};
    Scan z = {.s = html, .end = html + n, .tags_only = true};
    for (u32 c; (c = next(&z)) != AT_END;) {
        if (c != AT_TAG) continue;
        if (!one_of(z.tag, PLAIN)) return true;
        for (int i = 0; i < COUNT(LOOKS); i++) if (memmem(z.attr, (size_t)(z.s - z.attr), LOOKS[i], strlen(LOOKS[i]))) return true;
    }
    return z.passed;
}

// ── A quotation that could not be cleaned ───────────────────────
// While the box hangs an answer still has to keep the letter whole (400). As it came it must not stand in a draft: it could close our
// frame, and its words would be the person's own. So it is packed, as text, which nothing in it can get out of. What the box
// writes has no classes, so no letter can bring this mark along
extern __typeof(html_sanitize) html_sanitize __attribute__((weak)); // some tests do without
static bool packed(const char *html, HtmlPart *p) {
    static const char MARK[] = "fosta-raw";
    size_t n = html ? strlen(html) : 0;
    if (!n || !memmem(html, n, MARK, sizeof MARK - 1)) return false;
    Scan z = {.s = html, .end = html + n, .tags_only = true};
    for (u32 c; (c = next(&z)) != AT_END;) {
        if (c != AT_TAG || z.closing || strcmp(z.tag, "div") || !class_is(&z, MARK)) continue;
        *p = (HtmlPart){.at = (size_t)(z.from - html), .in = (size_t)(z.s - html)};
        const char *lt = strchr(z.s, '<');
        p->in_end = lt ? (size_t)(lt - html) : n;
        p->end = lt && !strncmp(lt, "</div>", 6) ? p->in_end + 6 : p->in_end;
        return true;
    }
    return false;
}
static char *original(const char *html, const HtmlPart *p) {
    static const struct { const char *name; char c; } THESE[] = {{"&lt;", '<'}, {"&gt;", '>'}, {"&quot;", '"'}, {"&amp;", '&'}};
    char *s = xstrndup(html + p->in, p->in_end - p->in), *out = s;
    for (const char *r = s; *r;) {
        const size_t n = strcspn(r, "&");
        memmove(out, r, n), out += n, r += n;
        if (!*r) break;
        int k = 0;
        while (k < COUNT(THESE) && strncmp(r, THESE[k].name, strlen(THESE[k].name))) k++;
        if (k < COUNT(THESE)) *out++ = THESE[k].c, r += strlen(THESE[k].name); else *out++ = *r++;
    }
    *out = 0;
    return s;
}
static void escaped(const char *s, Buf *out) {
    for (;; s++) {
        const size_t n = strcspn(s, "<>\"&");
        if (n) buf_add(out, s, n), s += n;
        if (!*s) return;
        buf_str(out, *s == '<' ? "&lt;" : *s == '>' ? "&gt;" : *s == '"' ? "&quot;" : "&amp;");
    }
}
void raw_pack(const char *html, Buf *out) {
    buf_str(out, "<div class=\"fosta-raw\">");
    escaped(html, out);
    buf_str(out, "</div>");
}
bool raw_packed(const char *html) { HtmlPart p; return packed(html, &p); }
char *raw_open(const char *html) {
    HtmlPart p;
    if (!packed(html, &p)) return xstrdup(html);
    char *was = original(html, &p);
    Buf b = {0};
    buf_add(&b, html, p.at);
    buf_str(&b, was);
    buf_str(&b, html + p.end);
    free(was);
    return b.p;
}
static bool clean_one(char **html, const HtmlPart *p, bool only_words) {
    char *was = original(*html, p);
    Buf b = {0};
    buf_add(&b, *html, p->at);
    size_t from = b.n;
    bool ok = only_words || (html_sanitize && html_sanitize(was, strlen(was), &b));
    if (ok && b.n == from) { // nothing that could be shown: its words, if there are any
        Buf t = {0};
        words_of(was, strlen(was), &t);
        escaped(t.p, &b);
        buf_free(&t);
    }
    free(was);
    if (!ok) { buf_free(&b); return false; }
    buf_str(&b, *html + p->end);
    free(*html);
    *html = b.p;
    return true;
}
bool raw_clean(char **html) {
    HtmlPart p;
    if (!packed(*html, &p)) return true;
    char *now = xstrdup(*html);
    bool ok = true;
    for (int i = 0; ok && packed(now, &p); i++) ok = i < 64 && clean_one(&now, &p, i > 3); // we write one, but whoever sends counts on none
    if (ok) free(*html), *html = now; else free(now);
    return ok;
}
void html_words(const char *html, size_t n, Buf *out) {
    HtmlPart p;
    char *whole = n && memmem(html, n, "fosta-raw", 9) ? xstrndup(html, n) : NULL;
    if (packed(whole, &p)) { // the words of the letter, not of its source; by itself, for nothing in it may swallow what stands behind it
        char *was = original(whole, &p);
        words_of(whole, p.at, out);
        if (out->n && out->p[out->n - 1] != '\n') buf_ch(out, '\n');
        words_of(was, strlen(was), out);
        if (out->n && out->p[out->n - 1] != '\n') buf_ch(out, '\n');
        words_of(whole + p.end, strlen(whole + p.end), out);
        free(was);
    } else words_of(html, n, out);
    free(whole);
}
