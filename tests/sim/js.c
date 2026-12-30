#include "js.h"
static u8 mem[32 << 20];
static size_t used;
void js_reset(void) { used = 0; }
void *js_mem(size_t n) {
    n = (n + 15) & ~(size_t)15;
    if (used + n > sizeof mem) die("js: too much");
    used += n;
    return memset(mem + used - n, 0, n);
}
typedef struct { const char *p, *end; } In;
static void gap(In *i) { while (i->p < i->end && strchr(" \t\r\n", *i->p) && *i->p) i->p++; }
static bool text(In *i, const char **out, size_t *n) { // behind the first quote
    const char *e = i->p;
    while (e < i->end && *e != '"') e += *e == '\\' ? 2 : 1;
    if (e >= i->end) return false;
    char *s = js_mem((size_t)(e - i->p) + 1), *w = s;
    for (const char *p = i->p; p < e; p++) {
        if (*p != '\\') { if ((u8)*p < 32) return false; *w++ = *p; continue; }
        switch (*++p) {
        case 'n': *w++ = '\n'; break; case 't': *w++ = '\t'; break; case 'r': *w++ = '\r'; break;
        case 'b': *w++ = '\b'; break; case 'f': *w++ = '\f'; break;
        case 'u': {
            unsigned c = 0, d = 0;
            if (e - p < 5 || sscanf(p + 1, "%4x", &c) != 1) return false;
            p += 4;
            if (c >= 0xD800 && c < 0xDC00 && e - p > 6 && p[1] == '\\' && p[2] == 'u' && sscanf(p + 3, "%4x", &d) == 1) c = 0x10000 + ((c - 0xD800) << 10) + (d - 0xDC00), p += 6;
            w += utf8_put(w, c);
            break;
        }
        default: *w++ = *p;
        }
    }
    *out = s, *n = (size_t)(w - s), i->p = e + 1;
    return true;
}
static J *value(In *i, int deep) {
    gap(i);
    if (i->p >= i->end || deep > 60) return NULL;
    J *v = js_mem(sizeof *v), **tail = &v->kid;
    char c = *i->p++;
    if (c == '{' || c == '[') {
        const char close = c == '{' ? '}' : ']';
        v->t = c == '{' ? 'o' : 'a';
        gap(i);
        if (i->p < i->end && *i->p == close) { i->p++; return v; }
        for (;;) {
            const char *key = NULL;
            size_t n;
            if (c == '{') {
                gap(i);
                if (i->p >= i->end || *i->p++ != '"' || !text(i, &key, &n)) return NULL;
                gap(i);
                if (i->p >= i->end || *i->p++ != ':') return NULL;
            }
            J *k = value(i, deep + 1);
            if (!k) return NULL;
            k->key = key, *tail = k, tail = &k->next, v->len++;
            gap(i);
            if (i->p >= i->end) return NULL;
            if (*i->p == close) { i->p++; return v; }
            if (*i->p++ != ',') return NULL;
        }
    }
    if (c == '"') { v->t = 's'; return text(i, &v->s, &v->n) ? v : NULL; }
    i->p--;
    static const struct { const char *w; char t; } words[] = {{"true", 'T'}, {"false", 'F'}, {"null", '0'}};
    for (int k = 0; k < 3; k++) if ((size_t)(i->end - i->p) >= strlen(words[k].w) && !memcmp(i->p, words[k].w, strlen(words[k].w))) { i->p += strlen(words[k].w); v->t = words[k].t; return v; }
    char num[40] = "";
    size_t n = strspn(i->p, "+-0123456789.eE");
    if (!n || n >= sizeof num) return NULL;
    memcpy(num, i->p, n);
    v->t = 'n', v->num = strtod(num, NULL), i->p += n;
    return v;
}
J *js_read(const char *p, size_t n) { In i = {p, p + n}; J *v = value(&i, 0); gap(&i); return v && i.p == i.end ? v : NULL; }
const J *js_get(const J *o, const char *key) { for (const J *k = o && o->t == 'o' ? o->kid : NULL; k; k = k->next) if (!strcmp(k->key, key)) return k; return NULL; }
const char *js_s(const J *o, const char *key) { const J *v = js_get(o, key); return v && v->t == 's' ? v->s : NULL; }
double js_n(const J *o, const char *key, double other) { const J *v = js_get(o, key); return v && v->t == 'n' ? v->num : other; }
bool js_true(const J *o, const char *key) { const J *v = js_get(o, key); return v && v->t == 'T'; }
void js_strn(Buf *b, const char *s, size_t n) {
    buf_ch(b, '"');
    for (size_t i = 0; i < n; i++) {
        if (s[i] == '"' || s[i] == '\\') buf_ch(b, '\\'), buf_ch(b, s[i]);
        else if (s[i] == '\n') buf_str(b, "\\n"); else if (s[i] == '\r') buf_str(b, "\\r"); else if (s[i] == '\t') buf_str(b, "\\t");
        else if ((u8)s[i] < 32) buf_fmt(b, "\\u%04x", s[i]);
        else buf_ch(b, s[i]);
    }
    buf_ch(b, '"');
}
void js_str(Buf *b, const char *s) { if (s) js_strn(b, s, strlen(s)); else buf_str(b, "null"); }
void js_put(Buf *b, const J *v) {
    switch (v ? v->t : '0') {
    case 's': js_strn(b, v->s, v->n); break;
    case 'n': buf_fmt(b, "%.15g", v->num); break;
    case 'T': buf_str(b, "true"); break;
    case 'F': buf_str(b, "false"); break;
    case 'o': case 'a':
        buf_ch(b, v->t == 'o' ? '{' : '[');
        for (const J *k = v->kid; k; k = k->next) { if (v->t == 'o') js_str(b, k->key), buf_ch(b, ':'); js_put(b, k); if (k->next) buf_ch(b, ','); }
        buf_ch(b, v->t == 'o' ? '}' : ']');
        break;
    default: buf_str(b, "null");
    }
}
