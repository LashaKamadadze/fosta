// Character references: names, numbers, and the old ones that need no semicolon.
#include "html/internal.h"

// A leading '!' marks names also valid without ';'.
static const struct { const char *name; u16 cp; } names[] = {
    {"!AElig", 0xC6}, {"!AMP", '&'}, {"!Aacute", 0xC1}, {"!Acirc", 0xC2}, {"!Agrave", 0xC0}, {"!Aring", 0xC5}, {"!Atilde", 0xC3},
    {"!Auml", 0xC4}, {"!COPY", 0xA9}, {"!Ccedil", 0xC7}, {"!ETH", 0xD0}, {"!Eacute", 0xC9}, {"!Ecirc", 0xCA}, {"!Egrave", 0xC8},
    {"!Euml", 0xCB}, {"!GT", '>'}, {"!Iacute", 0xCD}, {"!Icirc", 0xCE}, {"!Igrave", 0xCC}, {"!Iuml", 0xCF}, {"!LT", '<'},
    {"!Ntilde", 0xD1}, {"!Oacute", 0xD3}, {"!Ocirc", 0xD4}, {"!Ograve", 0xD2}, {"!Oslash", 0xD8}, {"!Otilde", 0xD5}, {"!Ouml", 0xD6},
    {"!QUOT", '"'}, {"!REG", 0xAE}, {"!THORN", 0xDE}, {"!Uacute", 0xDA}, {"!Ucirc", 0xDB}, {"!Ugrave", 0xD9}, {"!Uuml", 0xDC},
    {"!Yacute", 0xDD}, {"!aacute", 0xE1}, {"!acirc", 0xE2}, {"!acute", 0xB4}, {"!aelig", 0xE6}, {"!agrave", 0xE0}, {"!amp", '&'},
    {"!aring", 0xE5}, {"!atilde", 0xE3}, {"!auml", 0xE4}, {"!brvbar", 0xA6}, {"!ccedil", 0xE7}, {"!cedil", 0xB8}, {"!cent", 0xA2},
    {"!copy", 0xA9}, {"!curren", 0xA4}, {"!deg", 0xB0}, {"!divide", 0xF7}, {"!eacute", 0xE9}, {"!ecirc", 0xEA}, {"!egrave", 0xE8},
    {"!eth", 0xF0}, {"!euml", 0xEB}, {"!frac12", 0xBD}, {"!frac14", 0xBC}, {"!frac34", 0xBE}, {"!gt", '>'}, {"!iacute", 0xED},
    {"!icirc", 0xEE}, {"!iexcl", 0xA1}, {"!igrave", 0xEC}, {"!iquest", 0xBF}, {"!iuml", 0xEF}, {"!laquo", 0xAB}, {"!lt", '<'},
    {"!macr", 0xAF}, {"!micro", 0xB5}, {"!middot", 0xB7}, {"!nbsp", 0xA0}, {"!not", 0xAC}, {"!ntilde", 0xF1}, {"!oacute", 0xF3},
    {"!ocirc", 0xF4}, {"!ograve", 0xF2}, {"!ordf", 0xAA}, {"!ordm", 0xBA}, {"!oslash", 0xF8}, {"!otilde", 0xF5}, {"!ouml", 0xF6},
    {"!para", 0xB6}, {"!plusmn", 0xB1}, {"!pound", 0xA3}, {"!quot", '"'}, {"!raquo", 0xBB}, {"!reg", 0xAE}, {"!sect", 0xA7},
    {"!shy", 0xAD}, {"!sup1", 0xB9}, {"!sup2", 0xB2}, {"!sup3", 0xB3}, {"!szlig", 0xDF}, {"!thorn", 0xFE}, {"!times", 0xD7},
    {"!uacute", 0xFA}, {"!ucirc", 0xFB}, {"!ugrave", 0xF9}, {"!uml", 0xA8}, {"!uuml", 0xFC}, {"!yacute", 0xFD}, {"!yen", 0xA5},
    {"!yuml", 0xFF},
    {"Alpha", 0x391}, {"Beta", 0x392}, {"Gamma", 0x393}, {"Delta", 0x394}, {"Epsilon", 0x395}, {"Zeta", 0x396}, {"Eta", 0x397},
    {"Theta", 0x398}, {"Iota", 0x399}, {"Kappa", 0x39A}, {"Lambda", 0x39B}, {"Mu", 0x39C}, {"Nu", 0x39D}, {"Xi", 0x39E},
    {"Omicron", 0x39F}, {"Pi", 0x3A0}, {"Rho", 0x3A1}, {"Sigma", 0x3A3}, {"Tau", 0x3A4}, {"Upsilon", 0x3A5}, {"Phi", 0x3A6},
    {"Chi", 0x3A7}, {"Psi", 0x3A8}, {"Omega", 0x3A9}, {"alpha", 0x3B1}, {"beta", 0x3B2}, {"gamma", 0x3B3}, {"delta", 0x3B4},
    {"epsilon", 0x3B5}, {"zeta", 0x3B6}, {"eta", 0x3B7}, {"theta", 0x3B8}, {"iota", 0x3B9}, {"kappa", 0x3BA}, {"lambda", 0x3BB},
    {"mu", 0x3BC}, {"nu", 0x3BD}, {"xi", 0x3BE}, {"omicron", 0x3BF}, {"pi", 0x3C0}, {"rho", 0x3C1}, {"sigmaf", 0x3C2},
    {"sigma", 0x3C3}, {"tau", 0x3C4}, {"upsilon", 0x3C5}, {"phi", 0x3C6}, {"chi", 0x3C7}, {"psi", 0x3C8}, {"omega", 0x3C9},
    {"thetasym", 0x3D1}, {"upsih", 0x3D2}, {"piv", 0x3D6}, {"OElig", 0x152}, {"oelig", 0x153}, {"Scaron", 0x160}, {"scaron", 0x161},
    {"Yuml", 0x178}, {"fnof", 0x192}, {"circ", 0x2C6}, {"tilde", 0x2DC}, {"ensp", 0x2002}, {"emsp", 0x2003}, {"emsp13", 0x2004},
    {"emsp14", 0x2005}, {"numsp", 0x2007}, {"puncsp", 0x2008}, {"thinsp", 0x2009}, {"hairsp", 0x200A}, {"ZeroWidthSpace", 0x200B},
    {"zwnj", 0x200C}, {"zwj", 0x200D}, {"lrm", 0x200E}, {"rlm", 0x200F}, {"hyphen", 0x2010}, {"dash", 0x2010}, {"ndash", 0x2013},
    {"mdash", 0x2014}, {"horbar", 0x2015}, {"lsquo", 0x2018}, {"rsquo", 0x2019}, {"rsquor", 0x2019}, {"sbquo", 0x201A},
    {"lsquor", 0x201A}, {"ldquo", 0x201C}, {"rdquo", 0x201D}, {"rdquor", 0x201D}, {"bdquo", 0x201E}, {"ldquor", 0x201E},
    {"dagger", 0x2020}, {"Dagger", 0x2021}, {"ddagger", 0x2021}, {"bull", 0x2022}, {"bullet", 0x2022}, {"hellip", 0x2026},
    {"mldr", 0x2026}, {"permil", 0x2030}, {"prime", 0x2032}, {"Prime", 0x2033}, {"lsaquo", 0x2039}, {"rsaquo", 0x203A},
    {"oline", 0x203E}, {"caret", 0x2041}, {"hybull", 0x2043}, {"frasl", 0x2044}, {"NoBreak", 0x2060}, {"euro", 0x20AC},
    {"image", 0x2111}, {"numero", 0x2116}, {"copysr", 0x2117}, {"weierp", 0x2118}, {"real", 0x211C}, {"trade", 0x2122},
    {"TRADE", 0x2122}, {"alefsym", 0x2135}, {"frac13", 0x2153}, {"frac23", 0x2154}, {"frac15", 0x2155}, {"frac25", 0x2156},
    {"frac35", 0x2157}, {"frac45", 0x2158}, {"frac16", 0x2159}, {"frac56", 0x215A}, {"frac18", 0x215B}, {"frac38", 0x215C},
    {"frac58", 0x215D}, {"frac78", 0x215E}, {"larr", 0x2190}, {"leftarrow", 0x2190}, {"uarr", 0x2191}, {"uparrow", 0x2191},
    {"rarr", 0x2192}, {"rightarrow", 0x2192}, {"darr", 0x2193}, {"downarrow", 0x2193}, {"harr", 0x2194}, {"varr", 0x2195},
    {"nwarr", 0x2196}, {"nearr", 0x2197}, {"searr", 0x2198}, {"swarr", 0x2199}, {"crarr", 0x21B5}, {"lArr", 0x21D0},
    {"uArr", 0x21D1}, {"rArr", 0x21D2}, {"dArr", 0x21D3}, {"hArr", 0x21D4}, {"forall", 0x2200}, {"part", 0x2202}, {"exist", 0x2203},
    {"empty", 0x2205}, {"nabla", 0x2207}, {"isin", 0x2208}, {"notin", 0x2209}, {"ni", 0x220B}, {"prod", 0x220F}, {"sum", 0x2211},
    {"minus", 0x2212}, {"mnplus", 0x2213}, {"lowast", 0x2217}, {"radic", 0x221A}, {"prop", 0x221D}, {"infin", 0x221E}, {"ang", 0x2220},
    {"and", 0x2227}, {"or", 0x2228}, {"cap", 0x2229}, {"cup", 0x222A}, {"int", 0x222B}, {"there4", 0x2234}, {"sim", 0x223C},
    {"cong", 0x2245}, {"asymp", 0x2248}, {"ne", 0x2260}, {"equiv", 0x2261}, {"le", 0x2264}, {"leq", 0x2264}, {"ge", 0x2265},
    {"geq", 0x2265}, {"sub", 0x2282}, {"sup", 0x2283}, {"nsub", 0x2284}, {"sube", 0x2286}, {"supe", 0x2287}, {"oplus", 0x2295},
    {"otimes", 0x2297}, {"perp", 0x22A5}, {"sdot", 0x22C5}, {"vellip", 0x22EE}, {"lceil", 0x2308}, {"rceil", 0x2309},
    {"lfloor", 0x230A}, {"rfloor", 0x230B}, {"lang", 0x27E8}, {"rang", 0x27E9}, {"boxh", 0x2500}, {"boxv", 0x2502},
    {"block", 0x2588}, {"squ", 0x25A1}, {"square", 0x25A1}, {"squf", 0x25AA}, {"utri", 0x25B5}, {"utrif", 0x25B4}, {"rtri", 0x25B9},
    {"rtrif", 0x25B8}, {"dtri", 0x25BF}, {"dtrif", 0x25BE}, {"ltri", 0x25C3}, {"ltrif", 0x25C2}, {"loz", 0x25CA}, {"cir", 0x25CB},
    {"starf", 0x2605}, {"bigstar", 0x2605}, {"star", 0x2606}, {"phone", 0x260E}, {"female", 0x2640}, {"male", 0x2642},
    {"spades", 0x2660}, {"clubs", 0x2663}, {"hearts", 0x2665}, {"diams", 0x2666}, {"sung", 0x266A}, {"flat", 0x266D},
    {"check", 0x2713}, {"checkmark", 0x2713}, {"cross", 0x2717}, {"malt", 0x2720}, {"sext", 0x2736},
    {"Tab", 9}, {"NewLine", 10}, {"excl", '!'}, {"num", '#'}, {"dollar", '$'}, {"percnt", '%'}, {"apos", '\''}, {"lpar", '('},
    {"rpar", ')'}, {"ast", '*'}, {"plus", '+'}, {"comma", ','}, {"period", '.'}, {"sol", '/'}, {"colon", ':'}, {"semi", ';'},
    {"equals", '='}, {"quest", '?'}, {"commat", '@'}, {"lsqb", '['}, {"lbrack", '['}, {"bsol", '\\'}, {"rsqb", ']'}, {"rbrack", ']'},
    {"Hat", '^'}, {"lowbar", '_'}, {"grave", '`'}, {"lcub", '{'}, {"lbrace", '{'}, {"verbar", '|'}, {"vert", '|'}, {"rcub", '}'},
    {"rbrace", '}'}, {"NonBreakingSpace", 0xA0}, {"half", 0xBD}, {"centerdot", 0xB7}, {"pm", 0xB1}, {"div", 0xF7}, {"strns", 0xAF},
    {"Amacr", 0x100}, {"amacr", 0x101}, {"Abreve", 0x102}, {"abreve", 0x103}, {"Aogon", 0x104}, {"aogon", 0x105}, {"Cacute", 0x106},
    {"cacute", 0x107}, {"Ccaron", 0x10C}, {"ccaron", 0x10D}, {"Dcaron", 0x10E}, {"dcaron", 0x10F}, {"Dstrok", 0x110}, {"dstrok", 0x111},
    {"Emacr", 0x112}, {"emacr", 0x113}, {"Eogon", 0x118}, {"eogon", 0x119}, {"Ecaron", 0x11A}, {"ecaron", 0x11B}, {"Gbreve", 0x11E},
    {"gbreve", 0x11F}, {"Imacr", 0x12A}, {"imacr", 0x12B}, {"Idot", 0x130}, {"imath", 0x131}, {"inodot", 0x131}, {"Lstrok", 0x141},
    {"lstrok", 0x142}, {"Nacute", 0x143}, {"nacute", 0x144}, {"Ncaron", 0x147}, {"ncaron", 0x148}, {"Odblac", 0x150}, {"odblac", 0x151},
    {"Rcaron", 0x158}, {"rcaron", 0x159}, {"Sacute", 0x15A}, {"sacute", 0x15B}, {"Scedil", 0x15E}, {"scedil", 0x15F}, {"Tcaron", 0x164},
    {"tcaron", 0x165}, {"Umacr", 0x16A}, {"umacr", 0x16B}, {"Uring", 0x16E}, {"uring", 0x16F}, {"Udblac", 0x170}, {"udblac", 0x171},
    {"Zacute", 0x179}, {"zacute", 0x17A}, {"Zdot", 0x17B}, {"zdot", 0x17C}, {"Zcaron", 0x17D}, {"zcaron", 0x17E},
};
enum { SLOTS = 1024 };
static u16 slots[SLOTS]; // index + 1

static void names_index(void) {
    for (int i = 0; i < COUNT(names); i++) {
        const char *s = names[i].name + (names[i].name[0] == '!');
        u32 h = (u32)(hash_bytes(s, strlen(s), 5) >> 20) & (SLOTS - 1);
        while (slots[h]) h = (h + 1) & (SLOTS - 1);
        slots[h] = (u16)(i + 1);
    }
}
static int name_find(const char *s, size_t n) {
    static bool done;
    if (!done) done = true, names_index();
    for (u32 h = (u32)(hash_bytes(s, n, 5) >> 20) & (SLOTS - 1); slots[h]; h = (h + 1) & (SLOTS - 1)) {
        const char *t = names[slots[h] - 1].name;
        t += t[0] == '!';
        if (strlen(t) == n && !memcmp(t, s, n)) return slots[h] - 1;
    }
    return -1;
}

static bool alnum(char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }

// s points behind the '&'. Returns the bytes used, 0 when this is just an ampersand
static size_t reference(const char *s, size_t n, bool attr, u32 *cp) {
    static const u16 win[32] = {0x20AC, 0x81, 0x201A, 0x192, 0x201E, 0x2026, 0x2020, 0x2021, 0x2C6, 0x2030, 0x160, 0x2039, 0x152, 0x8D,
                                0x17D, 0x8F, 0x90, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014, 0x2DC, 0x2122, 0x161, 0x203A,
                                0x153, 0x9D, 0x17E, 0x178};
    if (n && s[0] == '#') {
        size_t i = 1;
        bool hex = i < n && (s[i] | 32) == 'x';
        i += hex;
        size_t from = i;
        u32 v = 0;
        for (; i < n; i++) {
            int c = (u8)s[i], d = c >= '0' && c <= '9' ? c - '0' : hex && (c | 32) >= 'a' && (c | 32) <= 'f' ? (c | 32) - 'a' + 10 : -1;
            if (d < 0) break;
            v = MIN(v * (hex ? 16 : 10) + (u32)d, 0x110000u);
        }
        if (i == from) return 0;
        if (v >= 0x80 && v < 0xA0) v = win[v - 0x80];
        *cp = !v || v > 0x10FFFF || (v >= 0xD800 && v < 0xE000) ? 0xFFFD : v;
        return i + (i < n && s[i] == ';');
    }
    size_t i = 0;
    while (i < n && i < 32 && alnum(s[i])) i++;
    if (i < n && s[i] == ';') {
        int k = name_find(s, i);
        if (k >= 0) { *cp = names[k].cp; return i + 1; }
    }
    if (attr && i < n && s[i] == '=') return 0;
    for (size_t k = MIN(i, 6); k >= 2; k--) {
        int e = name_find(s, k);
        if (e < 0 || names[e].name[0] != '!') continue;
        if (attr && k < i) return 0; // "&copy_id=1" in an address
        *cp = names[e].cp;
        return k;
    }
    return 0;
}

// Copies text with references resolved, NULs dropped and broken UTF-8 replaced
char *decode_entities(Arena *mem, const char *s, size_t n, bool attr, size_t *out_n) {
    size_t cap = n + 1;
    for (size_t i = 0; i < n; i++) if ((u8)s[i] >= 0x80) cap += 2; // a bad byte grows into U+FFFD
    char *out = arena_alloc(mem, cap), *o = out;
    const char *end = s + n;
    while (s < end) {
        u8 c = (u8)*s;
        if (c == '&') {
            u32 cp;
            size_t used = reference(s + 1, (size_t)(end - s - 1), attr, &cp);
            if (used) o += utf8_put(o, cp), s += used + 1; // never longer than its name
            else *o++ = '&', s++;
        } else if (c >= 0x80) o += utf8_put(o, utf8_next(&s, end));
        else if (c == '\r') { s++; if (s >= end || *s != '\n') *o++ = '\n'; }
        else if (c) *o++ = (char)c, s++;
        else s++;
    }
    *o = 0;
    if (out_n) *out_n = (size_t)(o - out);
    return out;
}
