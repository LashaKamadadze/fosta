#include "pim/ics_line.h"
#include "pim/pim.h"

static char upper(char c) { return c >= 'a' && c <= 'z' ? (char)(c - 32) : c; }
static bool name_char(char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_'; }

char *ics_file_text(const char *p, size_t n) {
    Buf b = {0};
    size_t zeros = 0;
    for (size_t i = 0; i < n && i < 200; i++) zeros += !p[i];
    bool wide = n >= 2 && (((u8)p[0] == 0xFF && (u8)p[1] == 0xFE) || ((u8)p[0] == 0xFE && (u8)p[1] == 0xFF) || zeros > 20);
    Buf whole = {0};
    if (!wide) for (size_t i = 0; i < n; i++) { // some programs fold by octets, within a letter: put together first, or it would not be UTF-8, and all of it be read as something else
        size_t k = i + (p[i] == '\r');
        if (i && (u8)p[i - 1] >= 0x80 && k + 2 < n && p[k] == '\n' && (p[k + 1] == ' ' || p[k + 1] == '\t') && ((u8)p[k + 2] & 0xC0) == 0x80) i = k + 1;
        else buf_ch(&whole, p[i]);
    }
    if (whole.n) p = whole.p, n = whole.n;
    charset_to_utf8(wide ? "utf-16" : "us-ascii", p, n, &b);
    buf_free(&whole);
    size_t k = 0;
    for (size_t i = 0; i < b.n; i++) if (b.p[i]) b.p[k++] = b.p[i];
    b.p[k] = 0;
    return b.p;
}
void ics_line_free(CardLine *l) {
    free(l->group); free(l->name); free(l->value);
    for (int i = 0; i < l->params.n; i++) { free(l->params.v[i].name); free(l->params.v[i].value); }
    vec_free(&l->params);
    *l = (CardLine){0};
}
const char *ics_line_param(const CardLine *l, const char *name) {
    for (int i = 0; i < l->params.n; i++) if (str_eq(l->params.v[i].name, name)) return l->params.v[i].value;
    return NULL;
}
bool ics_line_has_type(const CardLine *l, const char *type) {
    size_t n = strlen(type);
    for (int i = 0; i < l->params.n; i++) {
        if (!str_eq(l->params.v[i].name, "TYPE")) continue;
        for (const char *s = l->params.v[i].value; *s;) {
            size_t k = strcspn(s, ",");
            if (k == n && !strncasecmp(s, type, n)) return true;
            s += k + (s[k] == ',');
        }
    }
    return false;
}

// Does a new property start here, or is this the rest of one that was broken off?
static bool starts_property(const char *p, const char *end) {
    const char *s = p;
    while (s < end && (name_char(*s) || *s == '.')) s++;
    if (end - s > 2 && s[0] == ':' && s[1] == '/' && s[2] == '/') return false; // a link
    return s > p && s < end && (*s == ':' || *s == ';');
}
static void read_param(CardLine *l, const char *s, const char *end) {
    const char *eq = memchr(s, '=', (size_t)(end - s));
    if (end == s || l->params.n > 200) return;
    LineParam p;
    if (!eq) { // vCard 2.1: the value alone
        p.value = xstrndup(s, (size_t)(end - s));
        bool enc = str_ieq(p.value, "QUOTED-PRINTABLE") || str_ieq(p.value, "BASE64") || str_ieq(p.value, "8BIT") || str_ieq(p.value, "7BIT");
        p.name = xstrdup(enc ? "ENCODING" : "TYPE");
    } else {
        const char *e = eq;
        while (e > s && e[-1] == ' ') e--;
        p.name = xstrndup(s, (size_t)(e - s));
        for (char *c = p.name; *c; c++) *c = upper(*c);
        Buf v = {0};
        buf_add(&v, "", 0);
        for (s = eq + 1; s < end; s++) {
            if (*s == '"') continue;
            if (*s == '^' && s + 1 < end && strchr("n^'", s[1])) { buf_ch(&v, s[1] == 'n' ? '\n' : s[1] == '^' ? '^' : '"'); s++; } // RFC 6868
            else buf_ch(&v, *s);
        }
        p.value = v.p;
    }
    vec_push(&l->params, p);
}
bool ics_line_next(LineReader *r, CardLine *l) {
    ics_line_free(l);
    Buf b = {0};
    while (r->p < r->end && !b.n) {
        bool qp = false, base64 = false, head = true, quoted = false;
        for (bool first = true; r->p < r->end; first = false) {
            const char *s = r->p, *nl = memchr(s, '\n', (size_t)(r->end - s)), *e = nl ? nl : r->end;
            const char *next = nl ? nl + 1 : r->end;
            while (e > s && e[-1] == '\r') e--;
            if (!first) {
                if (s < e && (*s == ' ' || *s == '\t')) s++;               // folded
                else if (qp && b.n && b.p[b.n - 1] == '=') { b.p[--b.n] = 0; }  // the soft line end of quoted-printable
                else if (s == e || starts_property(s, e)) break;
                else if (!base64) buf_str(&b, "\\n");                      // a line end that should have been escaped
            }
            buf_add(&b, s, (size_t)(e - s));
            for (size_t i = b.n - (size_t)(e - s); head && i < b.n; i++) {
                if (b.p[i] == '"') quoted = !quoted;
                if (b.p[i] != ':' || quoted) continue;
                head = false;
                char *h = xstrndup(b.p, i);
                qp = strcasestr(h, "QUOTED-PRINTABLE") != NULL;
                base64 = strcasestr(h, "BASE64") || strcasestr(h, "ENCODING=B");
                free(h);
            }
            r->p = next;
        }
    }
    if (!b.n) { buf_free(&b); return false; }
    // group.NAME;param=value;…:value
    const char *s = b.p, *end = b.p + b.n, *e = s;
    while (e < end && (name_char(*e) || *e == '.')) e++;
    const char *dot = memrchr(s, '.', (size_t)(e - s));
    if (dot) { l->group = xstrndup(s, (size_t)(dot - s)); s = dot + 1; }
    l->name = xstrndup(s, (size_t)(e - s));
    for (char *c = l->name; *c; c++) *c = upper(*c);
    while (e < end && *e == ';') {
        const char *from = ++e;
        bool q = false;
        while (e < end && (q || (*e != ';' && *e != ':'))) { if (*e == '"') q = !q; e++; }
        if (q) for (e = from; e < end && *e != ';' && *e != ':'; e++) {} // a quote that never ends
        read_param(l, from, e);
    }
    while (e < end && *e != ':') e++;
    if (e < end) e++;
    l->value = xstrndup(e, (size_t)(end - e));
    buf_free(&b);
    return true;
}
char *ics_line_piece(const char **sp, char sep) {
    const char *s = *sp;
    if (!s) return NULL;
    Buf b = {0};
    buf_add(&b, "", 0);
    for (; *s && (*s != sep || !sep); s++) {
        if (*s != '\\' || !s[1]) { buf_ch(&b, *s); continue; }
        s++;
        if (*s == 'n' || *s == 'N') buf_ch(&b, '\n');
        else if (strchr("\\,;:\"", *s)) buf_ch(&b, *s);
        else { buf_ch(&b, '\\'); buf_ch(&b, *s); }
    }
    *sp = *s ? s + 1 : NULL;
    return b.p;
}
char *ics_line_text(const char *value) { return ics_line_piece(&value, 0); }
void ics_line_escape(const char *s, Buf *out) {
    for (; s && *s; s++) {
        if (*s == '\\' || *s == ',' || *s == ';') { buf_ch(out, '\\'); buf_ch(out, *s); }
        else if (*s == '\n') buf_str(out, "\\n");
        else if ((u8)*s >= 32 || *s == '\t') buf_ch(out, *s);
    }
}
void ics_line_param_value(const char *s, Buf *out) {
    bool quote = s && strpbrk(s, ",;: ");
    if (quote) buf_ch(out, '"');
    for (; s && *s; s++) {
        if (*s == '"') buf_str(out, "^'");
        else if (*s == '\n') buf_str(out, "^n");
        else if (*s == '^') buf_str(out, "^^");
        else if ((u8)*s >= 32 && *s != 127) buf_ch(out, *s);
    }
    if (quote) buf_ch(out, '"');
}
void ics_line_write(const char *s, size_t n, Buf *out) {
    for (size_t i = 0, first = 1; i < n || first; first = 0) {
        size_t room = first ? 75 : 74, e = MIN(i + room, n);
        while (e < n && e > i + 1 && ((u8)s[e] & 0xC0) == 0x80) e--; // characters stay whole
        if (!first) buf_ch(out, ' ');
        buf_add(out, s + i, e - i);
        buf_str(out, "\r\n");
        i = e;
    }
}
