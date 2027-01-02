#include "mail/draft_json.h"
#include "mail/parts.h"

// A head of its own: a build that does not know this takes it for a message that is not encrypted, and sends nothing
static const char MAGIC[] = "Fosta-Parts: 1\r\n\r\n";
void part_put(Buf *out, const char *const *to, int n_to, bool done, const char *msg, size_t n) {
    if (!out->n) buf_str(out, MAGIC);
    buf_fmt(out, "%d %zu", done, n);
    for (int i = 0; i < n_to; i++) {
        buf_ch(out, ' ');
        for (const char *c = to[i]; *c; c++) if ((u8)*c <= ' ' || *c == '%') buf_fmt(out, "%%%02x", (u8)*c); else buf_ch(out, *c); // "a b"@x.ge is an address
    }
    buf_ch(out, '\n');
    buf_add(out, msg, n);
    buf_ch(out, '\n');
}
void part_again(Buf *out, const Piece *p, bool done) {
    if (!out->n) buf_str(out, MAGIC);
    buf_fmt(out, "%d %zu %.*s\n", done, p->n, p->to_n, p->to);
    buf_add(out, p->msg, p->n);
    buf_ch(out, '\n');
}
bool parts_many(const char *s) { return s && !strncmp(s, MAGIC, sizeof MAGIC - 1); }
static bool part_next(const char **at, const char *end, Piece *p) {
    const char *s = *at, *line = s < end ? memchr(s, '\n', (size_t)(end - s)) : NULL;
    char *e;
    if (!line || (*s != '0' && *s != '1') || s[1] != ' ' || s[2] < '0' || s[2] > '9') return false;
    unsigned long long n = strtoull(s + 2, &e, 10);
    if (e > line || (*e != ' ' && *e != '\n') || !n || n >= (unsigned long long)(end - line - 1) || line[1 + n] != '\n') return false;
    *p = (Piece){.msg = line + 1, .n = (size_t)n, .to = e + (*e == ' '), .done = *s == '1'};
    p->to_n = (int)(line - p->to);
    *at = line + 2 + n;
    return p->to_n > 0;
}
const char *sealed_name(const char *s, size_t *n) {
    Piece p;
    if (!s || !part_at(s, 0, &p)) return NULL;
    const char *end = memmem(p.msg, p.n, "\r\n\r\n", 4), *own = memmem(p.msg, p.n, "\r\nMessage-ID: <", 15);
    *n = own ? strcspn(own + 15, ">\r\n") : 0;
    return *n && end && own < end ? own + 15 : NULL;
}
bool part_at(const char *s, int i, Piece *out) {
    *out = (Piece){0};
    if (!s || i < 0) return false;
    if (!parts_many(s)) { *out = (Piece){.msg = s, .n = strlen(s), .to = ""}; return !i; }
    const char *at = s + sizeof MAGIC - 1, *end = at + strlen(at);
    for (int k = 0; k <= i; k++) if (!part_next(&at, end, out)) { *out = (Piece){0}; return false; }
    return true;
}
bool parts_next(const char *s, PartWalk *w, Piece *out) {
    if (!w->at) w->at = s + sizeof MAGIC - 1, w->end = w->at + strlen(w->at);
    return part_next(&w->at, w->end, out);
}
int parts_count(const char *s) {
    if (!s) return 0;
    if (!parts_many(s)) return 1;
    const char *at = s + sizeof MAGIC - 1, *end = at + strlen(at);
    int n = 0;
    for (Piece p; part_next(&at, end, &p);) n++;
    return at == end ? n : 0; // one that ends in the middle is none
}
char *part_to(const Piece *p, int i) {
    const char *s = p->to, *end = s + p->to_n;
    for (; i > 0 && s < end; i--) { s = memchr(s, ' ', (size_t)(end - s)); s = s ? s + 1 : end; }
    if (s >= end) return NULL;
    const char *e = memchr(s, ' ', (size_t)(end - s));
    Buf b = {0};
    for (e = e ? e : end; s < e; s++) {
        unsigned c;
        if (*s == '%' && e - s > 2 && sscanf(s + 1, "%2x", &c) == 1) buf_ch(&b, (char)c), s += 2; else buf_ch(&b, *s);
    }
    return b.p;
}
