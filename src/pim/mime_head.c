// Header fields: encoded words, parameters, addresses, dates.
#include "pim/civil.h"
#include "pim/mime_code.h"

static bool is_space(int c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }
static bool is_alpha(int c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
static bool is_digit(int c) { return c >= '0' && c <= '9'; }

// ── Text ────────────────────────────────────────────────────────
void mime_clean(const char *s, Buf *out) {
    if (!out->p) buf_add(out, "", 0);
    if (!s) return;
    bool gap = false;
    for (const char *end = s + strlen(s); s < end;) {
        const char *was = s;
        u32 c = utf8_next(&s, end);
        if (cp_ends_line(c)) { gap = true; continue; } // the same as str_line
        if (cp_turns(c)) continue;
        if (gap && c != ' ' && out->n && out->p[out->n - 1] != ' ') buf_ch(out, ' ');
        gap = false;
        if (c == 0xFFFD) buf_utf8(out, c);
        else buf_add(out, was, (size_t)(s - was));
    }
}

typedef struct { char charset[48]; bool base64; const char *text; size_t n; const char *next; } Word;
static bool read_word(const char *s, const char *end, Word *w) {
    if (end - s < 6 || s[0] != '=' || s[1] != '?') return false;
    const char *p = s + 2;
    int n = 0;
    for (; p < end && *p != '?'; p++) {
        if (is_space(*p) || n >= 47) return false;
        w->charset[n++] = *p;
    }
    w->charset[n] = 0;
    char *lang = strchr(w->charset, '*');
    if (lang) *lang = 0;
    if (end - p < 3 || p[2] != '?' || !strchr("bBqQ", p[1])) return false;
    w->base64 = p[1] == 'b' || p[1] == 'B';
    w->text = p += 3;
    const char *stop = NULL;
    for (; p + 1 < end; p++) {
        if (p[0] != '?' || p[1] != '=') continue;
        // An unescaped question mark before an escape: the word goes on if it ends properly later
        if (!w->base64 && p + 3 < end && hex_value(p[2]) >= 0 && hex_value(p[3]) >= 0) {
            const char *q = p + 2;
            while (q + 1 < end && !is_space(*q) && !(q[0] == '?' && q[1] == '=') && !(q[0] == '=' && q[1] == '?')) q++;
            if (q + 1 < end && q[0] == '?') continue;
        }
        stop = p;
        break;
    }
    if (stop) { w->n = (size_t)(stop - w->text); w->next = stop + 2; return true; }
    for (p = w->text; p < end && !is_space(*p); p++) {} // cut off
    w->n = (size_t)(p - w->text);
    w->next = p;
    if (w->n && w->text[w->n - 1] == '?') w->n--;
    return true;
}
static void add_word(const Word *w, Buf *raw) {
    if (w->base64) { mime_b64_loose(w->text, w->n, raw); return; }
    for (size_t i = 0; i < w->n; i++) {
        char c = w->text[i];
        if (c == '=' && i + 2 < w->n + 0 && hex_value(w->text[i + 1]) >= 0 && hex_value(w->text[i + 2]) >= 0) {
            buf_ch(raw, (char)(hex_value(w->text[i + 1]) << 4 | hex_value(w->text[i + 2])));
            i += 2;
        } else if (c != '\r' && c != '\n') buf_ch(raw, c == '_' ? ' ' : c);
    }
}
static bool wide_charset(const char *cs) { return str_istarts(cs, "utf-16") || str_istarts(cs, "utf-32"); }
void mime_words(const char *s, size_t n, Buf *out) {
    const char *end = s + n, *plain = s;
    Buf all = {0}, raw = {0};
    char charset[48] = "";
    bool open = false; // raw holds the bytes of the words just before
    while (s <= end) {
        Word w;
        bool word = s < end && s[0] == '=' && s + 1 < end && s[1] == '?' && read_word(s, end, &w);
        if (!word && s < end) { s++; continue; }
        // The text since the last word; only space between two words means nothing
        const char *a = plain;
        while (a < s && is_space(*a)) a++;
        bool blank = a == s;
        if (open && (!word || !blank || !str_ieq(charset, w.charset) || wide_charset(charset))) {
            if (raw.n) charset_to_utf8(charset, raw.p, raw.n, &all);
            raw.n = 0;
            open = false;
            if (blank && word) plain = s;
        } else if (open) plain = s;
        if (plain < s) charset_to_utf8(NULL, plain, (size_t)(s - plain), &all);
        if (!word) break;
        add_word(&w, &raw);
        snprintf(charset, sizeof charset, "%s", w.charset);
        open = true;
        s = plain = w.next;
    }
    size_t zero = 0;
    for (size_t i = 0; i < all.n; i++) if (all.p[i]) all.p[zero++] = all.p[i];
    if (all.p) all.p[zero] = 0;
    mime_clean(all.p, out);
    buf_free(&all);
    buf_free(&raw);
}

// ── Parameters ──────────────────────────────────────────────────
typedef struct { const char *name; size_t name_n; char *value; bool quoted; } Param;
static bool next_param(const char **sp, Param *p) {
    const char *s = *sp;
    for (;;) {
        while (*s == ';' || is_space(*s)) s++;
        if (!*s) { *sp = s; return false; }
        p->name = s;
        while (*s && *s != '=' && *s != ';' && !is_space(*s)) s++;
        p->name_n = (size_t)(s - p->name);
        const char *t = s;
        while (is_space(*t)) t++;
        if (*t == '=' && p->name_n) { s = t + 1; break; }
        if (s == p->name) s++;
    }
    while (is_space(*s)) s++;
    Buf v = {0};
    buf_add(&v, "", 0);
    p->quoted = *s == '"';
    if (p->quoted) {
        const char *close = s + 1;
        while (*close && *close != '"') close += *close == '\\' && close[1] ? 2 : 1;
        for (s++; *s && *s != '"'; s++) {
            if (!*close && *s == ';') break; // never closed
            if (*s == '\\' && (s[1] == '"' || s[1] == '\\')) s++;
            if (*s != '\r' && *s != '\n') buf_ch(&v, *s);
        }
        if (*s == '"') s++;
    } else {
        for (; *s && *s != ';'; s++) {
            if (is_space(*s)) { // the next parameter, if a semicolon was forgotten
                const char *t = s;
                while (is_space(*t)) t++;
                const char *u = t;
                while (is_alpha(*u) || is_digit(*u) || *u == '-' || *u == '*') u++;
                if (u > t && *u == '=') break;
            }
            if (*s != '\r' && *s != '\n') buf_ch(&v, *s);
        }
        while (v.n && is_space(v.p[v.n - 1])) v.p[--v.n] = 0;
    }
    p->value = v.p;
    *sp = s;
    return true;
}
static void percent(const char *s, Buf *out) {
    for (; *s; s++) {
        if (*s == '%' && hex_value(s[1]) >= 0 && hex_value(s[2]) >= 0) { buf_ch(out, (char)(hex_value(s[1]) << 4 | hex_value(s[2]))); s += 2; }
        else buf_ch(out, *s);
    }
}
static const char *take_charset(const char *v, char out[48]) { // utf-8'en'text
    const char *a = strchr(v, '\''), *b = a ? strchr(a + 1, '\'') : NULL;
    if (!b || a - v > 47) return v;
    snprintf(out, 48, "%.*s", (int)(a - v), v);
    return b + 1;
}
char *mime_param(const char *value, const char *name) {
    if (!value) return NULL;
    size_t nn = strlen(name);
    enum { MAX_PIECES = 200 };
    struct { int at; bool enc; char *v; } piece[MAX_PIECES];
    int pieces = 0;
    char *plain = NULL, *star = NULL;
    const char *s = value;
    bool quoted = false; // the value itself comes first
    while (*s && (quoted || *s != ';')) quoted ^= *s++ == '"';
    if (!*s && strchr(value, ';')) s = strchr(value, ';');
    Param p;
    while (next_param(&s, &p)) {
        char part[128];
        snprintf(part, sizeof part, "%.*s", (int)MIN(p.name_n, 127), p.name);
        if (!str_istarts(part, name) || (part[nn] && part[nn] != '*')) { free(p.value); continue; }
        if (!part[nn]) { if (!plain) plain = p.value; else free(p.value); continue; }
        if (!part[nn + 1]) { if (!star) star = p.value; else free(p.value); continue; }
        char *e;
        long at = strtol(part + nn + 1, &e, 10);
        if (e == part + nn + 1 || at < 0 || at > 9999 || pieces >= MAX_PIECES) { free(p.value); continue; }
        piece[pieces].at = (int)at;
        piece[pieces].enc = *e == '*';
        piece[pieces++].v = p.value;
    }
    Buf raw = {0}, out = {0};
    char charset[48] = "";
    if (star) percent(take_charset(star, charset), &raw);
    else if (pieces) {
        for (int want = -1, n = 0; n < pieces; n++) { // in order of their numbers, gaps skipped
            int best = -1;
            for (int i = 0; i < pieces; i++) if (piece[i].at > want && (best < 0 || piece[i].at < piece[best].at)) best = i;
            if (best < 0) break;
            want = piece[best].at;
            const char *v = piece[best].v;
            if (piece[best].enc && !n) v = take_charset(v, charset);
            if (piece[best].enc) percent(v, &raw);
            else buf_str(&raw, v);
        }
    }
    if (star || pieces) {
        Buf t = {0};
        if (strstr(raw.p ? raw.p : "", "=?")) mime_words(raw.p, raw.n, &out);
        else { charset_to_utf8(*charset ? charset : NULL, raw.p, raw.n, &t); mime_clean(t.p, &out); }
        buf_free(&t);
    } else if (plain) mime_words(plain, strlen(plain), &out);
    free(plain);
    free(star);
    for (int i = 0; i < pieces; i++) free(piece[i].v);
    buf_free(&raw);
    return out.p;
}

char *mime_header(const char *headers, const char *name, bool decode) {
    if (!headers) return NULL;
    const char *semi = strchr(name, ';');
    size_t nn = semi ? (size_t)(semi - name) : strlen(name);
    for (const char *s = headers; *s;) {
        const char *end = s;
        for (;;) { // to the end of the field, with its continuations
            end += strcspn(end, "\n");
            if (*end && (end[1] == ' ' || end[1] == '\t')) end++;
            else break;
        }
        size_t k = 0;
        while (k < nn && s[k] && (s[k] | 32) == (name[k] | 32)) k++;
        const char *c = s + k;
        while (*c == ' ' || *c == '\t') c++;
        if (k == nn && *c == ':') {
            for (c++; c < end && is_space(*c); c++) {}
            const char *stop = end;
            while (stop > c && is_space(stop[-1])) stop--;
            if (semi) {
                char *v = xstrndup(c, (size_t)(stop - c)), *r = mime_param(v, semi + 1);
                free(v);
                return r;
            }
            Buf out = {0};
            buf_add(&out, "", 0);
            if (decode) mime_words(c, (size_t)(stop - c), &out);
            else for (; c < stop; c++) if (*c != '\r' && *c != '\n') buf_ch(&out, *c == '\t' ? ' ' : *c);
            return out.p;
        }
        s = *end ? end + 1 : end;
    }
    return NULL;
}

// ── Addresses ───────────────────────────────────────────────────
static char *tidy(Buf *b) { // without space and quotes around it; empties b
    size_t a = 0, n = b->n;
    for (;;) {
        while (a < n && is_space(b->p[a])) a++;
        while (n > a && is_space(b->p[n - 1])) n--;
        if (n - a >= 2 && b->p[a] == b->p[n - 1] && (b->p[a] == '\'' || b->p[a] == '"')) a++, n--;
        else break;
    }
    Buf out = {0};
    mime_words(b->p ? b->p + a : "", n - a, &out);
    b->n = 0;
    if (b->p) b->p[0] = 0;
    // A word may have hidden more space
    size_t k = 0;
    for (size_t i = 0; i < out.n; i++) if (out.p[i] != ' ' || (k && out.p[k - 1] != ' ')) out.p[k++] = out.p[i];
    while (k && out.p[k - 1] == ' ') k--;
    out.p[k] = 0;
    return out.p;
}
static char *clean_address(const char *s, size_t n) {
    Buf b = {0};
    buf_add(&b, "", 0);
    if (n > 7 && str_istarts(s, "mailto:")) s += 7, n -= 7;
    if (n && s[0] == '@') { const char *c = memchr(s, ':', n); if (c) n -= (size_t)(c + 1 - s), s = c + 1; } // an old route
    bool quoted = false;
    int depth = 0; // of comments
    for (size_t i = 0; i < n; i++) {
        u8 c = (u8)s[i];
        if (c == '"') quoted = !quoted;
        if (!quoted && c == '(' && memchr(s + i, ')', n - i)) depth++;
        if (depth) { if (c == ')') depth--; continue; }
        if (c < 0x20 || c == 0x7F || (is_space(c) && !quoted) || c == '<' || c == '>') continue;
        buf_ch(&b, (char)c);
    }
    if (b.n > 2 && b.p[0] == '\'' && b.p[b.n - 1] == '\'') { b.p[--b.n] = 0; buf_drop(&b, 1); }
    Buf u = {0};
    if (strstr(b.p, "=?")) mime_words(b.p, b.n, &u);
    else { Buf t = {0}; charset_to_utf8("us-ascii", b.p, b.n, &t); mime_clean(t.p, &u); buf_free(&t); }
    buf_free(&b);
    return u.p;
}
typedef struct { Buf name, mail, note, held; bool angle; Addrs *out; } AddrState;
static void push_addr(AddrState *a, char *name, char *email) {
    if (a->out->n >= 10000) { free(name); free(email); return; }
    vec_push(a->out, ((Addr){name, email}));
}
static void end_held(AddrState *a) {
    if (!a->held.n) return;
    char *name = tidy(&a->held);
    if (*name) push_addr(a, name, xstrdup(""));
    else free(name);
}
static void end_addr(AddrState *a, bool comma) {
    if (a->angle) {
        char *mail = clean_address(a->mail.p ? a->mail.p : "", a->mail.n);
        if (a->held.n) { // Beridze, Nino <nino@example.ge>, written without the quotes it needs
            buf_str(&a->held, ", ");
            buf_add(&a->held, a->name.p, a->name.n);
            Buf t = a->held; a->held = a->name; a->name = t;
            a->held.n = 0;
        }
        char *name = tidy(&a->name);
        if (!*name) { free(name); name = tidy(&a->note); }
        if (*mail || *name) push_addr(a, name, mail);
        else { free(mail); free(name); }
    } else {
        // The last word with an @ is the address, what stands before it the name
        const char *s = a->name.p ? a->name.p : "", *at = memrchr(s, '@', a->name.n);
        if (at) {
            const char *b = at, *e = at, *end = s + a->name.n;
            if (b > s && b[-1] == '"') { b--; while (b > s && b[-1] != '"') b--; if (b > s) b--; }
            else while (b > s && !is_space(b[-1])) b--;
            while (e < end && !is_space(*e)) e++;
            char *mail = clean_address(b, (size_t)(e - b));
            Buf rest = {0};
            buf_add(&rest, s, (size_t)(b - s));
            buf_add(&rest, e, (size_t)(end - e));
            end_held(a);
            char *name = tidy(&rest);
            if (!*name) { free(name); name = tidy(&a->note); }
            buf_free(&rest);
            push_addr(a, name, mail);
        } else if (a->name.n) {
            char *whole = tidy(&a->name); // decoded: the word may hold name and address
            char *lt = strrchr(whole, '<'), *gt = lt ? strchr(lt, '>') : NULL;
            if (gt && memchr(lt, '@', (size_t)(gt - lt))) {
                end_held(a);
                char *mail = clean_address(lt + 1, (size_t)(gt - lt - 1));
                while (lt > whole && lt[-1] == ' ') lt--;
                push_addr(a, xstrndup(whole, (size_t)(lt - whole)), mail);
            } else if (strchr(whole, '@') && !strchr(whole, ' ')) {
                end_held(a);
                push_addr(a, xstrdup(""), clean_address(whole, strlen(whole)));
            } else if (*whole) {
                end_held(a);
                buf_str(&a->held, whole);
            }
            free(whole);
        }
    }
    a->name.n = a->mail.n = a->note.n = 0;
    if (!comma) end_held(a);
    a->angle = false;
}
void mime_addrs(const char *raw, Addrs *out) {
    if (!raw) return;
    AddrState a = {.out = out};
    const char *end = raw + strlen(raw);
    for (const char *s = raw; s < end;) {
        Word w;
        char c = *s;
        if (c == '=' && s[1] == '?' && read_word(s, end, &w)) {
            if (a.angle) end_addr(&a, false);
            buf_add(&a.name, s, (size_t)(w.next - s));
            s = w.next;
        } else if (c == '"') {
            const char *e = s + 1;
            while (e < end && *e != '"') e += *e == '\\' && e + 1 < end ? 2 : 1;
            if (e >= end) { s++; continue; } // a stray one
            bool local = e[1] == '@';
            if (a.angle && !local) end_addr(&a, false);
            if (local) buf_ch(&a.name, '"');
            for (s++; s < e; s++) {
                if (*s == '\\' && s + 1 < e) { s++; if (local) buf_ch(&a.name, '\\'); }
                buf_ch(&a.name, *s);
            }
            if (local) buf_ch(&a.name, '"');
            s = e + 1;
        } else if (c == '(') {
            int depth = 0;
            a.note.n = 0;
            for (; s < end; s++) {
                if (*s == '\\' && s + 1 < end) { buf_ch(&a.note, *++s); continue; }
                if (*s == '(' && depth++ == 0) continue;
                if (*s == ')' && --depth == 0) { s++; break; }
                buf_ch(&a.note, *s);
            }
        } else if (c == '<') {
            if (a.angle) end_addr(&a, false);
            while (s < end && *s == '<') s++;
            const char *e = memchr(s, '>', (size_t)(end - s));
            if (!e) for (e = s; e < end && *e != ',' && *e != ';' && !is_space(*e); e++) {}
            a.mail.n = 0;
            buf_add(&a.mail, s, (size_t)(e - s));
            a.angle = true;
            s = e;
            while (s < end && *s == '>') s++;
        } else if (c == ',' || c == ';') {
            end_addr(&a, c == ',');
            s++;
        } else if (c == ':' && !a.angle && !(a.name.n && memchr(a.name.p, '@', a.name.n))) { // a group: its name says nothing
            a.name.n = a.held.n = 0;
            s++;
        } else {
            if (a.angle && !is_space(c)) end_addr(&a, false);
            buf_ch(&a.name, c);
            s++;
        }
    }
    end_addr(&a, false);
    buf_free(&a.name); buf_free(&a.mail); buf_free(&a.note); buf_free(&a.held);
}

// ── Dates ───────────────────────────────────────────────────────
static int month_of(const char *s, size_t n) {
    static const char *const en[] = {"jan", "feb", "mar", "apr", "may", "jun", "jul", "aug", "sep", "oct", "nov", "dec"};
    static const struct { const char *s; int m; } other[] = { // what careless programs send in their own language
        {"mai", 5}, {"okt", 10}, {"dez", 12}, {"mrz", 3}, {"mär", 3}, {"fev", 2}, {"fév", 2}, {"avr", 4}, {"jui", 6}, {"aou", 8}, {"aoû", 8}, {"déc", 12},
        {"ene", 1}, {"abr", 4}, {"ago", 8}, {"dic", 12}, {"gen", 1}, {"mag", 5}, {"giu", 6}, {"lug", 7}, {"set", 9}, {"ott", 10}, {"out", 10}, {"maj", 5},
        {"янв", 1}, {"фев", 2}, {"мар", 3}, {"апр", 4}, {"май", 5}, {"мая", 5}, {"июн", 6}, {"июл", 7}, {"авг", 8}, {"сен", 9}, {"окт", 10}, {"ноя", 11}, {"дек", 12}};
    char t[32];
    snprintf(t, sizeof t, "%.*s", (int)MIN(n, 31), s);
    for (int i = 0; i < 12; i++) if (str_istarts(t, en[i])) return i + 1;
    if (str_istarts(t, "juillet") || str_istarts(t, "juil")) return 7;
    for (int i = 0; i < COUNT(other); i++) if (str_ifind(t, other[i].s) == t) return other[i].m;
    return 0;
}
static bool zone_name(const char *s, size_t n, int *minutes) {
    static const struct { const char *s; int m; } z[] = {
        {"UT", 0}, {"UTC", 0}, {"GMT", 0}, {"Z", 0}, {"WET", 0}, {"EST", -300}, {"EDT", -240}, {"CST", -360}, {"CDT", -300}, {"MST", -420}, {"MDT", -360},
        {"PST", -480}, {"PDT", -420}, {"AKST", -540}, {"AKDT", -480}, {"HST", -600}, {"BRT", -180}, {"ART", -180}, {"BST", 60}, {"WEST", 60}, {"CET", 60},
        {"MET", 60}, {"MEZ", 60}, {"CEST", 120}, {"MEST", 120}, {"MESZ", 120}, {"EET", 120}, {"SAST", 120}, {"EEST", 180}, {"MSK", 180}, {"MSD", 240}, {"GET", 240},
        {"IST", 330}, {"SGT", 480}, {"HKT", 480}, {"AWST", 480}, {"JST", 540}, {"KST", 540}, {"AEST", 600}, {"AEDT", 660}, {"NZST", 720}, {"NZDT", 780}};
    for (int i = 0; i < COUNT(z); i++) if (strlen(z[i].s) == n && !strncasecmp(z[i].s, s, n)) { *minutes = z[i].m; return true; }
    return false;
}
static int full_year(int y, int digits) { return digits >= 4 ? y : digits == 3 ? y + 1900 : y < 50 ? y + 2000 : y + 1900; }
i64 mime_date(const char *s) {
    if (!s) return 0;
    int y = -1, mo = 0, d = 0, h = 0, mi = 0, sec = 0, off = 0, depth = 0;
    bool timed = false, zoned = false;
    const char *named = NULL; // where the name of the month ended: 1-Jul-2003
    for (int guard = 0; *s && guard < 400; guard++) {
        if (*s == '(') { depth++; s++; continue; }
        if (*s == ')') { if (depth) depth--; s++; continue; }
        if (depth) { s++; continue; }
        if ((*s == '+' || *s == '-') && timed && is_digit(s[1]) && s != named) {
            int sign = *s == '-' ? -1 : 1, v = 0, n = 0;
            for (s++; is_digit(*s) && n < 6; s++) v = v * 10 + *s - '0', n++;
            if (*s == ':' && is_digit(s[1])) { v = v * 100 + atoi(s + 1) % 100; n += 2; for (s++; is_digit(*s) || *s == ':'; s++) {} }
            else if (n <= 2) v *= 100;
            if (v / 100 <= 24 && v % 100 < 60) off = sign * (v / 100 * 60 + v % 100), zoned = true;
            continue;
        }
        if (is_digit(*s)) {
            int v[3] = {0}, n[3] = {0}, k = 0;
            const char *p = s;
            char sep = 0;
            for (;;) { // up to three numbers with the same mark between them
                for (; is_digit(*p) && n[k] < 8; p++) v[k] = v[k] * 10 + *p - '0', n[k]++;
                while (is_digit(*p)) p++;
                if (k == 2 || !*p || !strchr(":-/.", *p) || !is_digit(p[1]) || (sep && *p != sep)) break;
                sep = *p++;
                k++;
            }
            if (sep == ':' || (sep == '.' && k >= 1 && d && !timed)) {
                if (!timed && v[0] < 25 && v[1] < 60 && v[2] < 62) h = v[0], mi = v[1], sec = MIN(v[2], 59), timed = true;
                if (*p == '.' || *p == ',') { const char *f = p + 1; while (is_digit(*f)) f++; if (f > p + 1) p = f; }
            } else if (k == 2) {
                if (n[0] >= 3) y = v[0], mo = v[1], d = v[2];
                else {
                    y = full_year(v[2], n[2]);
                    bool us = v[1] > 12 || (sep == '/' && v[0] <= 12); // 7/1/2003 comes from American software
                    mo = us ? v[0] : v[1];
                    d = us ? v[1] : v[0];
                }
                if (sep == '-' && y >= 1000 && !is_digit(*p) && (*p == 'T' || *p == 't')) p++;
            } else if (n[0] == 8 && !d) { // 20260101T100000
                y = v[0] / 10000, mo = v[0] / 100 % 100, d = v[0] % 100;
                if ((*p == 'T' || *p == 't') && strspn(p + 1, "0123456789") >= 6) {
                    int t = 0;
                    for (int i = 1; i <= 6; i++) t = t * 10 + p[i] - '0';
                    h = t / 10000, mi = t / 100 % 100, sec = t % 100, timed = true;
                    p += 7;
                }
            } else {
                // One number, or two that do not belong together (1-Jul, 2003-10): take the first
                p = s;
                while (is_digit(*p)) p++;
                if (!d && n[0] <= 2 && v[0] >= 1 && v[0] <= 31) d = v[0];
                else if (y < 0 && n[0] >= 2 && n[0] <= 4) y = full_year(v[0], n[0]);
            }
            s = p;
            continue;
        }
        if (is_alpha(*s) || (u8)*s >= 0x80) {
            const char *p = s;
            while (is_alpha(*p) || (u8)*p >= 0x80) p++;
            size_t n = (size_t)(p - s);
            int m, z;
            if (timed && n == 2 && (s[1] | 32) == 'm' && ((s[0] | 32) == 'p' || (s[0] | 32) == 'a')) {
                if (h == 12) h = 0;
                if ((s[0] | 32) == 'p' && h < 12) h += 12;
            } else if (!mo && (m = month_of(s, n))) mo = m, named = p;
            else if (timed && !zoned && zone_name(s, n, &z)) off = z, zoned = z != 0;
            s = p;
            continue;
        }
        s++;
    }
    if (y < 1900 || y > 9999 || mo < 1 || mo > 12 || d < 1 || d > 31) return 0;
    return civil_days(y, mo, d) * 86400 + h * 3600 + mi * 60 + sec - off * 60;
}
void mime_method(const char *content_type, char out[16]) {
    Buf h = {0};
    buf_fmt(&h, "Content-Type: %s\r\n", content_type ? content_type : "");
    char *v = mime_header(h.p, "Content-Type;method", true);
    snprintf(out, 16, "%s", v ? v : "");
    for (char *c = out; *c; c++) if ((*c | 32) >= 'a' && (*c | 32) <= 'z') *c &= ~32; else *c = 0;
    free(v);
    buf_free(&h);
}
