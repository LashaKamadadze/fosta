#include "base/json.h"
#include <float.h>
#include <locale.h>
#include <math.h>
#include <pthread.h>

// The text is copied once and strings are decoded in place in that copy: an
// escape is never shorter than what it stands for.
typedef struct { Arena *a; char *p, *end; } Parser;
enum { MAX_DEPTH = 256 };

static void skip_space(Parser *s) {
    while (s->p < s->end && (*s->p == ' ' || *s->p == '\n' || *s->p == '\r' || *s->p == '\t')) s->p++;
}

// ── Strings ─────────────────────────────────────────────────────
static int hex4(const char *p, const char *end) {
    if (end - p < 4) return -1;
    int v = 0;
    for (int i = 0; i < 4; i++) {
        int d = hex_value(p[i]);
        if (d < 0) return -1;
        v = v << 4 | d;
    }
    return v;
}
// p after "\u"; lone surrogates become U+FFFD
static bool unicode_escape(const char **p, const char *end, char **out) {
    int c = hex4(*p, end);
    if (c < 0) return false;
    *p += 4;
    if (c >= 0xD800 && c < 0xDC00 && end - *p >= 6 && (*p)[0] == '\\' && (*p)[1] == 'u') {
        int low = hex4(*p + 2, end);
        if (low >= 0xDC00 && low < 0xE000) {
            c = 0x10000 + ((c - 0xD800) << 10) + (low - 0xDC00);
            *p += 6;
        }
    }
    if (!c) c = 0xFFFD; // our strings end at a NUL: whatever came after it would be gone without a word
    *out += utf8_put(*out, (u32)c); // turns what is left of surrogates into U+FFFD
    return true;
}
// Is there a quote, a backslash, a control character or a byte over 0x7F among these eight?
static bool all_plain(u64 v) {
    const u64 ones = ~(u64)0 / 255, high = ones << 7;
    u64 q = v ^ (ones * '"'), b = v ^ (ones * '\\');
    return !(((q - ones) | (b - ones) | (v - ones * 0x20) | v) & high);
}
// s->p is after the opening quote; the result ends in a NUL
static bool parse_string(Parser *s, const char **str, int *len) {
    char *start = s->p, *w = start;
    const char *r = start;
    for (;;) {
        for (u64 v; s->end - r >= 8; r += 8, w += 8) {
            memcpy(&v, r, 8);
            if (!all_plain(v)) break;
            if (w != r) memcpy(w, &v, 8);
        }
        if (r >= s->end) return false;
        u8 c = (u8)*r;
        if (c == '"') break;
        if (c < 0x20) return false;
        if (c >= 0x80) {
            // Mail is full of broken text: a bad byte becomes '?', it does not cost the whole answer
            const char *from = r;
            bool bad = utf8_next(&r, s->end) == 0xFFFD && r - from == 1;
            if (bad) *w++ = '?';
            else { memmove(w, from, (size_t)(r - from)); w += r - from; }
            continue;
        }
        r++;
        if (c != '\\') { *w++ = (char)c; continue; }
        if (r >= s->end) return false;
        switch (*r++) {
        case '"': *w++ = '"'; break;
        case '\\': *w++ = '\\'; break;
        case '/': *w++ = '/'; break;
        case 'b': *w++ = '\b'; break;
        case 'f': *w++ = '\f'; break;
        case 'n': *w++ = '\n'; break;
        case 'r': *w++ = '\r'; break;
        case 't': *w++ = '\t'; break;
        case 'u': if (!unicode_escape(&r, s->end, &w)) return false; break;
        default: return false;
        }
    }
    s->p = (char *)r + 1;
    *w = 0; // at most over the closing quote
    *str = start;
    *len = (int)(w - start);
    return true;
}

// ── Numbers ─────────────────────────────────────────────────────
static locale_t c_locale;
static void make_locale(void) { c_locale = newlocale(LC_ALL_MASK, "C", NULL); }
static double slow_number(const char *s) { // the decimal point must not depend on the user's language
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, make_locale);
    double v = strtod_l(s, NULL, c_locale);
    return isinf(v) ? copysign(DBL_MAX, v) : v;
}
static bool digit(const Parser *s) { return s->p < s->end && *s->p >= '0' && *s->p <= '9'; }
static bool parse_number(Parser *s, double *out) {
    static const double tens[] = {1e0, 1e1, 1e2, 1e3, 1e4, 1e5, 1e6, 1e7, 1e8, 1e9, 1e10, 1e11, 1e12, 1e13, 1e14, 1e15, 1e16, 1e17, 1e18, 1e19, 1e20, 1e21, 1e22};
    const char *start = s->p;
    bool neg = *s->p == '-';
    if (neg) s->p++;
    if (!digit(s)) return false;
    u64 m = 0;
    int digits = 0, scale = 0;
    if (*s->p == '0') {
        s->p++;
        if (digit(s)) return false;
    } else for (; digit(s); s->p++) if (++digits < 19) m = m * 10 + (u64)(*s->p - '0');
    if (s->p < s->end && *s->p == '.') {
        s->p++;
        if (!digit(s)) return false;
        for (; digit(s); s->p++) if (++digits < 19) m = m * 10 + (u64)(*s->p - '0'), scale--;
    }
    if (s->p < s->end && (*s->p == 'e' || *s->p == 'E')) {
        s->p++;
        bool minus = s->p < s->end && *s->p == '-';
        if (s->p < s->end && (*s->p == '-' || *s->p == '+')) s->p++;
        if (!digit(s)) return false;
        int e = 0;
        for (; digit(s); s->p++) e = MIN(e * 10 + (*s->p - '0'), 100000);
        scale += minus ? -e : e;
    }
    // Exact when both fit a double: one rounding only
    if (digits < 19 && m <= (u64)1 << 53 && scale >= -22 && scale <= 22) {
        double v = scale < 0 ? (double)m / tens[-scale] : (double)m * tens[scale];
        *out = neg ? -v : v;
    } else *out = slow_number(start); // the copy ends in a NUL
    return true;
}

// ── Values ──────────────────────────────────────────────────────
static bool word(Parser *s, const char *w) {
    size_t n = strlen(w);
    if ((size_t)(s->end - s->p) < n || memcmp(s->p, w, n)) return false;
    s->p += n;
    return true;
}
static Json *parse_value(Parser *s, int depth);

static bool parse_children(Parser *s, Json *j, char close, int depth) {
    Json **tail = &j->child;
    s->p++;
    skip_space(s);
    if (s->p < s->end && *s->p == close) { s->p++; return true; }
    for (;;) {
        const char *key = NULL;
        int key_n;
        skip_space(s);
        if (close == '}') {
            if (s->p >= s->end || *s->p != '"') return false;
            s->p++;
            if (!parse_string(s, &key, &key_n)) return false;
            skip_space(s);
            if (s->p >= s->end || *s->p != ':') return false;
            s->p++;
        }
        Json *c = parse_value(s, depth + 1);
        if (!c) return false;
        c->key = key;
        *tail = c;
        tail = &c->next;
        j->len++;
        skip_space(s);
        if (s->p >= s->end) return false;
        char ch = *s->p++;
        if (ch == close) return true;
        if (ch != ',') return false;
    }
}
static Json *parse_value(Parser *s, int depth) {
    skip_space(s);
    if (s->p >= s->end || depth > MAX_DEPTH) return NULL;
    Json *j = arena_alloc(s->a, sizeof *j);
    bool ok;
    switch (*s->p) {
    case '{': j->type = J_OBJ; ok = parse_children(s, j, '}', depth); break;
    case '[': j->type = J_ARR; ok = parse_children(s, j, ']', depth); break;
    case '"': j->type = J_STR; s->p++; ok = parse_string(s, &j->str, &j->len); break;
    case 't': j->type = J_BOOL; j->b = true; ok = word(s, "true"); break;
    case 'f': j->type = J_BOOL; ok = word(s, "false"); break;
    case 'n': ok = word(s, "null"); break;
    default: j->type = J_NUM; ok = parse_number(s, &j->num); break;
    }
    return ok ? j : NULL;
}
Json *json_parse(Arena *a, const char *text, size_t n) {
    if (!text || !n || n > INT32_MAX) return NULL;
    Parser s = {.a = a, .p = arena_strndup(a, text, n)};
    s.end = s.p + n;
    Json *j = parse_value(&s, 0);
    skip_space(&s);
    return j && s.p == s.end ? j : NULL;
}

// ── Reading ─────────────────────────────────────────────────────
Json *json_get(const Json *o, const char *key) {
    if (!o || o->type != J_OBJ) return NULL;
    for (Json *c = o->child; c; c = c->next) if (*c->key == *key && !strcmp(c->key, key)) return c; // most are told apart by the first letter
    return NULL;
}
Json *json_at(const Json *a, int i) {
    if (!a || (a->type != J_ARR && a->type != J_OBJ) || i < 0) return NULL;
    Json *c = a->child;
    while (c && i--) c = c->next;
    return c;
}
Json *json_path(const Json *o, const char *path) {
    const Json *j = o;
    while (j && *path) {
        char part[256];
        size_t n = strcspn(path, "/");
        if (n >= sizeof part) return NULL;
        memcpy(part, path, n);
        part[n] = 0;
        path += n + (path[n] == '/');
        if (j->type == J_ARR) {
            char *end;
            long i = strtol(part, &end, 10);
            j = n && !*end && i >= 0 && i < j->len ? json_at(j, (int)i) : NULL;
        } else j = json_get(j, part);
    }
    return (Json *)j;
}
const char *json_str(const Json *o, const char *key) {
    const Json *j = json_get(o, key);
    return j && j->type == J_STR ? j->str : NULL;
}
double json_num(const Json *o, const char *key, double fallback) {
    const Json *j = json_get(o, key);
    return j && j->type == J_NUM ? j->num : fallback;
}
i64 json_int(const Json *o, const char *key, i64 fallback) {
    const Json *j = json_get(o, key);
    if (!j || j->type != J_NUM) return fallback;
    if (j->num > -9e15 && j->num < 9e15 && (double)(i64)j->num != j->num) return fallback; // 1.5 is no count of anything. What is too large stays the largest: some servers say so that there is no limit
    return j->num >= 9223372036854775807.0 ? INT64_MAX : j->num <= -9223372036854775808.0 ? INT64_MIN : (i64)j->num;
}
bool json_bool(const Json *o, const char *key, bool fallback) {
    const Json *j = json_get(o, key);
    return j && j->type == J_BOOL ? j->b : fallback;
}

// ── Writing ─────────────────────────────────────────────────────
static void write_string(Buf *b, const char *s, size_t n) {
    static const char hex[] = "0123456789abcdef";
    const char *end = s + n, *run = s;
    buf_ch(b, '"');
    while (s < end) {
        u8 c = (u8)*s;
        if (c >= 0x20 && c < 0x80 && c != '"' && c != '\\') { s++; continue; }
        if (c >= 0x80) {
            const char *from = s;
            if (utf8_next(&s, end) != 0xFFFD || s - from > 1) continue;
            buf_add(b, run, (size_t)(from - run));
            buf_str(b, "\xEF\xBF\xBD"); // never send broken UTF-8
            run = s;
            continue;
        }
        if (s > run) buf_add(b, run, (size_t)(s - run));
        if (c == '"' || c == '\\') { buf_ch(b, '\\'); buf_ch(b, (char)c); run = ++s; continue; } // JSON in JSON is full of them
        char esc[6] = {'\\', 'u', '0', '0', hex[c >> 4], hex[c & 15]};
        const char *shorts = "\"\\\b\f\n\r\t", *names = "\"\\bfnrt", *at = c ? strchr(shorts, c) : NULL;
        if (at) { esc[1] = names[at - shorts]; buf_add(b, esc, 2); }
        else buf_add(b, esc, 6);
        run = ++s;
    }
    buf_add(b, run, (size_t)(s - run));
    buf_ch(b, '"');
}
static void write_number(Buf *b, double v) {
    if (!isfinite(v)) { buf_str(b, "null"); return; }
    if (v == floor(v) && fabs(v) <= 9007199254740992.0) { buf_fmt(b, "%lld", (long long)v); return; }
    char t[40];
    for (int digits = 15; digits <= 17; digits++) {
        snprintf(t, sizeof t, "%.*g", digits, v);
        for (char *c = t; *c; c++) if (*c == ',') *c = '.';
        if (slow_number(t) == v) break;
    }
    buf_str(b, t);
}
void json_write(const Json *j, Buf *out) {
    if (!j) { buf_str(out, "null"); return; }
    switch (j->type) {
    case J_NULL: buf_str(out, "null"); break;
    case J_BOOL: buf_str(out, j->b ? "true" : "false"); break;
    case J_NUM: write_number(out, j->num); break;
    case J_STR: write_string(out, j->str, (size_t)j->len); break;
    case J_ARR: case J_OBJ:
        buf_ch(out, j->type == J_ARR ? '[' : '{');
        for (const Json *c = j->child; c; c = c->next) {
            if (c != j->child) buf_ch(out, ',');
            if (j->type == J_OBJ) { write_string(out, c->key, strlen(c->key)); buf_ch(out, ':'); }
            json_write(c, out);
        }
        buf_ch(out, j->type == J_ARR ? ']' : '}');
    }
}

static void before(JW *w) { if (w->comma) buf_ch(&w->b, ','); w->comma = true; }
void jw_obj(JW *w) { before(w); buf_ch(&w->b, '{'); w->comma = false; }
void jw_end_obj(JW *w) { buf_ch(&w->b, '}'); w->comma = true; }
void jw_arr(JW *w) { before(w); buf_ch(&w->b, '['); w->comma = false; }
void jw_end_arr(JW *w) { buf_ch(&w->b, ']'); w->comma = true; }
void jw_key(JW *w, const char *k) {
    before(w);
    write_string(&w->b, k, strlen(k));
    buf_ch(&w->b, ':');
    w->comma = false;
}
void jw_strn(JW *w, const char *s, int n) { before(w); write_string(&w->b, s ? s : "", s ? (size_t)n : 0); }
void jw_str(JW *w, const char *s) { if (s) jw_strn(w, s, (int)strlen(s)); else jw_null(w); }
void jw_int(JW *w, i64 v) { before(w); buf_fmt(&w->b, "%lld", (long long)v); }
void jw_num(JW *w, double v) { before(w); write_number(&w->b, v); }
void jw_bool(JW *w, bool v) { before(w); buf_str(&w->b, v ? "true" : "false"); }
void jw_null(JW *w) { before(w); buf_str(&w->b, "null"); }
void jw_raw(JW *w, const char *json) { before(w); buf_str(&w->b, json); }
void jw_kstr(JW *w, const char *k, const char *v) { jw_key(w, k); jw_str(w, v); }
void jw_kint(JW *w, const char *k, i64 v) { jw_key(w, k); jw_int(w, v); }
void jw_kbool(JW *w, const char *k, bool v) { jw_key(w, k); jw_bool(w, v); }
