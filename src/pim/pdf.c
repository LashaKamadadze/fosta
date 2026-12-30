// PDF: the file. Objects, cross-reference tables and streams, object streams, and
// putting together what is broken.
#include "pim/pdf_priv.h"
#include <math.h>

// ── Words ───────────────────────────────────────────────────────
static bool is_space(int c) { return c == ' ' || c == '\n' || c == '\r' || c == '\t' || c == '\f' || c == 0; }
static bool is_delim(int c) { return c == '(' || c == ')' || c == '<' || c == '>' || c == '[' || c == ']' || c == '{' || c == '}' || c == '/' || c == '%'; }
static void skip_space(Lex *l) {
    while (l->at < l->n) {
        if (is_space(l->p[l->at])) l->at++;
        else if (l->p[l->at] == '%') while (l->at < l->n && l->p[l->at] != '\n' && l->p[l->at] != '\r') l->at++;
        else return;
    }
}
static Obj lex_number(Lex *l) {
    const u8 *p = l->p;
    size_t i = l->at;
    bool neg = false, real = false;
    while (i < l->n && (p[i] == '+' || p[i] == '-')) neg |= p[i++] == '-'; // some write --5
    double v = 0, k = 1;
    i64 whole = 0;
    for (; i < l->n; i++) {
        if (p[i] == '.' && !real) { real = true; continue; }
        if (p[i] < '0' || p[i] > '9') { if (p[i] == '-') continue; break; }
        v = v * 10 + (p[i] - '0');
        if (real) k *= 10;
        else if (whole < (i64)1 << 58) whole = whole * 10 + (p[i] - '0');
    }
    while (i < l->n && !is_space(p[i]) && !is_delim(p[i]) && ((p[i] >= '0' && p[i] <= '9') || p[i] == '.')) i++;
    l->at = i;
    if (!real) return (Obj){.kind = O_INT, .i = neg ? -whole : whole};
    return (Obj){.kind = O_REAL, .r = isfinite(v / k) ? (neg ? -v : v) / k : 0};
}
static Obj lex_string(Lex *l, Arena *a) {
    Buf b = {0};
    int depth = 1;
    for (l->at++; l->at < l->n; ) {
        int c = l->p[l->at++];
        if (c == '(') depth++;
        else if (c == ')' && !--depth) break;
        if (c == '\r') { if (l->at < l->n && l->p[l->at] == '\n') l->at++; c = '\n'; }
        else if (c == '\\' && l->at < l->n) {
            c = l->p[l->at++];
            if (c >= '0' && c <= '7') {
                c -= '0';
                for (int k = 0; k < 2 && l->at < l->n && l->p[l->at] >= '0' && l->p[l->at] <= '7'; k++) c = c * 8 + l->p[l->at++] - '0';
            }
            else if (c == '\r') { if (l->at < l->n && l->p[l->at] == '\n') l->at++; continue; }
            else if (c == '\n') continue;
            else c = c == 'n' ? '\n' : c == 'r' ? '\r' : c == 't' ? '\t' : c == 'b' ? '\b' : c == 'f' ? '\f' : c;
        }
        buf_ch(&b, (char)c);
    }
    Obj o = {.kind = O_STR, .n = (int)b.n, .s = arena_strndup(a, b.p ? b.p : "", b.n)};
    work(5 * (i64)b.n);
    buf_free(&b);
    return o;
}
static Obj lex_hex(Lex *l, Arena *a) {
    size_t from = ++l->at, k = 0;
    while (l->at < l->n && l->p[l->at] != '>') l->at++;
    work((i64)(l->at - from));
    char *s = arena_alloc(a, (l->at - from) / 2 + 2);
    int hi = -1;
    for (size_t i = from; i < l->at; i++) {
        int d = hex_value((char)l->p[i]);
        if (d < 0) continue;
        if (hi < 0) hi = d;
        else { s[k++] = (char)(hi << 4 | d); hi = -1; }
    }
    if (hi >= 0) s[k++] = (char)(hi << 4);
    l->at += l->at < l->n;
    return (Obj){.kind = O_STR, .n = (int)k, .s = s};
}
static Obj lex_name(Lex *l, Arena *a) {
    size_t from = ++l->at, k = 0;
    while (l->at < l->n && !is_space(l->p[l->at]) && !is_delim(l->p[l->at])) l->at++;
    char *s = arena_alloc(a, l->at - from + 1);
    for (size_t i = from; i < l->at; i++) {
        int c = l->p[i];
        if (c == '#' && i + 2 < l->at + (l->at < l->n) && hex_value((char)l->p[i + 1]) >= 0 && hex_value((char)l->p[i + 2]) >= 0) c = hex_value((char)l->p[i + 1]) << 4 | hex_value((char)l->p[i + 2]), i += 2;
        s[k++] = (char)c;
    }
    return (Obj){.kind = O_NAME, .n = (int)k, .s = s};
}
Obj pdf_lex(Pdf *p, Lex *l, Arena *a, bool refs, int depth) {
    size_t before = l->at;
    skip_space(l);
    if (l->at >= l->n || !work(60 + (i64)(l->at - before))) return (Obj){.kind = O_END};
    int c = l->p[l->at], next = l->at + 1 < l->n ? l->p[l->at + 1] : 0;
    if ((c >= '0' && c <= '9') || c == '+' || c == '-' || c == '.') {
        Obj o = lex_number(l);
        if (!refs || o.kind != O_INT || o.i < 0 || o.i > UINT32_MAX) return o;
        // "12 0 R" is a reference
        size_t back = l->at;
        skip_space(l);
        if (l->at < l->n && l->p[l->at] >= '0' && l->p[l->at] <= '9') {
            Obj g = lex_number(l);
            skip_space(l);
            if (g.kind == O_INT && l->at < l->n && l->p[l->at] == 'R' && (l->at + 1 >= l->n || is_space(l->p[l->at + 1]) || is_delim(l->p[l->at + 1]))) {
                l->at++;
                return (Obj){.kind = O_REF, .num = (u32)o.i, .gen = (u32)g.i};
            }
        }
        l->at = back;
        return o;
    }
    if (c == '(') return lex_string(l, a);
    if (c == '/') return lex_name(l, a);
    if (c == '<' && next != '<') return lex_hex(l, a);
    if (c == '[' || c == '<') {
        bool dict = c == '<';
        l->at += dict ? 2 : 1;
        Vec(Obj) v = {0};
        while (depth < 60) {
            Obj o = pdf_lex(p, l, a, refs, depth + 1);
            if (o.kind == O_END) break;
            if (o.kind == O_OP) { // the closing bracket, or a word that does not belong here
                if (!strcmp(o.s, dict ? ">>" : "]")) break;
                if (!strcmp(o.s, "endobj") || !strcmp(o.s, "stream")) { l->at -= (size_t)o.n; break; }
                if (dict || strcmp(o.s, "null")) continue;
                o = OBJ_NULL;
            }
            if (dict && !(v.n & 1) && o.kind != O_NAME) continue;
            vec_push(&v, o);
        }
        Obj o = {.kind = dict ? O_DICT : O_ARRAY, .n = dict ? v.n / 2 : v.n};
        Obj *copy = arena_alloc(a, (size_t)v.n * sizeof *copy + 1);
        if (v.n) memcpy(copy, v.v, (size_t)v.n * sizeof *copy);
        o.v = copy;
        vec_free(&v);
        return o;
    }
    if (c == '>' && next == '>') { l->at += 2; return (Obj){.kind = O_OP, .n = 2, .s = ">>"}; }
    if (is_delim(c)) {
        l->at++;
        return (Obj){.kind = O_OP, .n = 1, .s = c == ']' ? "]" : c == '{' ? "{" : c == '}' ? "}" : "?"};
    }
    size_t from = l->at;
    while (l->at < l->n && !is_space(l->p[l->at]) && !is_delim(l->p[l->at])) l->at++;
    size_t n = l->at - from;
    const char *w = (const char *)l->p + from;
    if (n == 4 && !memcmp(w, "true", 4)) return (Obj){.kind = O_BOOL, .i = 1};
    if (n == 5 && !memcmp(w, "false", 5)) return (Obj){.kind = O_BOOL, .i = 0};
    if (n == 4 && !memcmp(w, "null", 4)) return OBJ_NULL;
    return (Obj){.kind = O_OP, .n = (int)n, .s = arena_strndup(a, w, n)};
}

// ── Getting at things ───────────────────────────────────────────
const Obj *pdf_raw(const Obj *d, const char *key) {
    if (!d || (d->kind != O_DICT && d->kind != O_STREAM)) return NULL;
    for (int i = 0; i < d->n; i++) if (d->v[2 * i].kind == O_NAME && !strcmp(d->v[2 * i].s, key)) return &d->v[2 * i + 1];
    return NULL;
}
const Obj *pdf_get(Pdf *p, const Obj *d, const char *key) { return pdf_deref(p, pdf_raw(d, key)); }
const Obj *pdf_item(Pdf *p, const Obj *a, int i) { return a->kind == O_ARRAY && i >= 0 && i < a->n ? pdf_deref(p, &a->v[i]) : &OBJ_NULL; }
double pdf_num(const Obj *o, double other) { return o->kind == O_INT ? (double)o->i : o->kind == O_REAL ? o->r : other; }
int pdf_int(const Obj *o, int other) { double v = pdf_num(o, other); return (int)CLAMP(v, -2147483000.0, 2147483000.0); }
bool pdf_is(const Obj *o, const char *name) { return (o->kind == O_NAME || o->kind == O_OP) && !strcmp(o->s, name); }
int pdf_nums(Pdf *p, const Obj *a, double *out, int max) {
    int n = 0;
    for (; a->kind == O_ARRAY && n < a->n && n < max; n++) {
        const Obj *o = pdf_item(p, a, n);
        if (o->kind != O_INT && o->kind != O_REAL) break;
        out[n] = pdf_num(o, 0);
    }
    return n;
}
Mat pdf_mat(Pdf *p, const Obj *a) {
    double v[6];
    return pdf_nums(p, a, v, 6) == 6 ? (Mat){v[0], v[1], v[2], v[3], v[4], v[5]} : MAT_ONE;
}

// ── One object from the file ────────────────────────────────────
static void decrypt_strings(Pdf *p, Obj *o, u32 num, u32 gen) {
    if (o->kind == O_STR) {
        Buf b = {0};
        buf_add(&b, o->s, (size_t)o->n);
        pdf_decrypt(&p->crypt, num, gen, &b, true);
        o->s = arena_strndup(&p->mem, b.p, b.n);
        o->n = (int)b.n;
        buf_free(&b);
    } else if (o->kind == O_ARRAY || o->kind == O_DICT || o->kind == O_STREAM)
        for (int i = 0, n = o->kind == O_ARRAY ? o->n : 2 * o->n; i < n; i++) decrypt_strings(p, (Obj *)&o->v[i], num, gen); // ours, just read
}
static size_t find_word(const u8 *p, size_t n, size_t from, const char *w) {
    const u8 *f = from < n && work(50) ? memmem(p + from, n - from, w, strlen(w)) : NULL;
    size_t at = f ? (size_t)(f - p) : n;
    work((i64)(at - MIN(from, at)) / 4);
    return at;
}
static bool read_object(Pdf *p, size_t at, u32 want, Obj *out) { // "num gen obj ..." at a place
    Lex l = {p->p, p->n, at};
    if (at >= p->n) return false;
    Obj num = pdf_lex(p, &l, &p->mem, false, 0), gen = pdf_lex(p, &l, &p->mem, false, 0);
    if (num.kind != O_INT || gen.kind != O_INT || num.i != want) return false;
    skip_space(&l);
    if (l.at + 3 > l.n || memcmp(l.p + l.at, "obj", 3)) return false; // the next thing may touch it
    l.at += 3;
    *out = pdf_lex(p, &l, &p->mem, true, 0);
    if (out->kind == O_OP) *out = OBJ_NULL;
    if (out->kind == O_DICT) {
        skip_space(&l);
        if (l.at + 6 <= l.n && !memcmp(l.p + l.at, "stream", 6)) {
            l.at += 6;
            if (l.at < l.n && l.p[l.at] == '\r') l.at++;
            if (l.at < l.n && l.p[l.at] == '\n') l.at++;
            out->kind = O_STREAM;
            out->at = l.at;
            const Obj *len = pdf_get(p, out, "Length");
            size_t size = len->kind == O_INT && len->i >= 0 && (u64)len->i <= p->n - l.at ? (size_t)len->i : SIZE_MAX;
            if (size != SIZE_MAX) { // right only if "endstream" follows
                Lex e = {p->p, p->n, l.at + size};
                skip_space(&e);
                if (e.at + 9 > e.n || memcmp(e.p + e.at, "endstream", 9)) size = SIZE_MAX;
            }
            if (size == SIZE_MAX) {
                size_t end = find_word(p->p, p->n, l.at, "endstream");
                if (end == p->n) end = find_word(p->p, p->n, l.at, "endobj");
                if (end > l.at && p->p[end - 1] == '\n') end--;
                if (end > l.at && p->p[end - 1] == '\r') end--;
                size = end - l.at;
            }
            out->len = size;
        }
    }
    out->num = out->kind == O_REF ? out->num : want;
    out->gen = out->kind == O_REF ? out->gen : (u32)gen.i;
    if (p->crypt.on && want != p->crypt.skip) decrypt_strings(p, out, want, (u32)gen.i);
    return true;
}
static void repair(Pdf *p);
static void open_object_stream(Pdf *p, u32 num) { // reads all objects in it
    const Obj *s = pdf_deref(p, &(Obj){.kind = O_REF, .num = num});
    if (s->kind != O_STREAM || p->x[num].unpacked) return;
    p->x[num].unpacked = true;
    Buf b = {0};
    int count = pdf_int(pdf_get(p, s, "N"), 0), first = pdf_int(pdf_get(p, s, "First"), 0);
    if (pdf_stream(p, s, &b, NULL, NULL) || b.n) {
        const u8 *bytes = (const u8 *)arena_strndup(&p->mem, b.p ? b.p : "", b.n);
        Lex head = {bytes, b.n, 0};
        for (int i = 0; i < count && first >= 0 && (size_t)first <= b.n; i++) {
            Obj n = pdf_lex(p, &head, &p->mem, false, 0), off = pdf_lex(p, &head, &p->mem, false, 0);
            if (n.kind != O_INT || off.kind != O_INT) break;
            if (n.i < 0 || n.i >= p->xn || off.i < 0 || (u64)off.i > b.n) continue;
            XEntry *x = &p->x[n.i];
            if (x->kind != 2 || x->in != num || x->obj) continue;
            Lex l = {bytes, b.n, (size_t)first + (size_t)off.i};
            Obj got = pdf_lex(p, &l, &p->mem, true, 0);
            if (!work(1)) { p->x[num].unpacked = false; break; }
            x->obj = arena_alloc(&p->mem, sizeof *x->obj);
            *x->obj = got.kind >= O_OP ? OBJ_NULL : got;
        }
    }
    buf_free(&b);
}
const Obj *pdf_deref(Pdf *p, const Obj *o) {
    for (int hops = 0; o && o->kind == O_REF; hops++) {
        if (o->num >= p->xn || hops > 20 || !work(10)) return &OBJ_NULL;
        XEntry *x = &p->x[o->num];
        if (!x->obj) {
            if (x->busy || !x->kind) return &OBJ_NULL;
            x->busy = true;
            u32 num = o->num;
            if (x->kind == 2) { if (x->in < p->xn && p->x[x->in].kind == 1) open_object_stream(p, x->in); }
            else {
                Obj got;
                bool ok = read_object(p, p->base + x->at, num, &got) || (p->base && read_object(p, x->at, num, &got));
                if (!ok && !p->repaired) { // the table is wrong: find everything by looking
                    repair(p);
                    x = &p->x[num];
                    x->busy = true;
                    ok = x->kind == 1 && read_object(p, x->at, num, &got);
                    if (x->kind == 2 && !x->obj && x->in < p->xn && p->x[x->in].kind == 1) open_object_stream(p, x->in);
                }
                x = &p->x[num];
                if (ok && work(1)) { x->obj = arena_alloc(&p->mem, sizeof got); *x->obj = got; } // half an object must not be remembered
            }
            x->busy = false;
            if (!x->obj) return &OBJ_NULL;
        }
        o = x->obj;
    }
    return o ? o : &OBJ_NULL;
}

// ── The cross-reference table ───────────────────────────────────
static bool x_room(Pdf *p, u64 n) {
    if (n <= p->xn) return true;
    if (n > 8000000 || n > p->n + 1000) return false; // more objects than bytes: a lie
    u32 cap = (u32)MIN(MAX(n, (u64)p->xn * 2), 8000000);
    p->x = xrealloc(p->x, cap * sizeof *p->x);
    memset(p->x + p->xn, 0, (cap - p->xn) * sizeof *p->x);
    p->xn = cap;
    return true;
}
static void x_put(Pdf *p, u64 num, XEntry e) { if (x_room(p, num + 1) && !p->x[num].kind && !p->x[num].gen) p->x[num] = e; } // newer tables come first
static void merge_trailer(Pdf *p, const Obj *t) { if (p->trailer.kind != O_DICT || (!pdf_raw(&p->trailer, "Root") && pdf_raw(t, "Root"))) { p->trailer = *t; p->trailer.kind = O_DICT; } }

static bool read_table(Pdf *p, Lex *l, const Obj **trailer) {
    for (;;) {
        Obj a = pdf_lex(p, l, &p->mem, false, 0);
        if (a.kind == O_OP && !strcmp(a.s, "trailer")) break;
        Obj b = pdf_lex(p, l, &p->mem, false, 0);
        if (a.kind != O_INT || b.kind != O_INT || a.i < 0 || b.i < 0) return false;
        for (i64 i = 0; i < b.i; i++) {
            skip_space(l);
            if (l->at + 18 > l->n || !work(60)) return false;
            Obj at = lex_number(l);
            skip_space(l);
            Obj gen = lex_number(l);
            skip_space(l);
            int k = l->at < l->n ? l->p[l->at++] : 0;
            if (at.kind != O_INT || (k != 'n' && k != 'f')) return false;
            if (k == 'n' && at.i > 0) x_put(p, (u64)(a.i + i), (XEntry){.kind = 1, .at = (u64)at.i, .gen = (u16)gen.i});
            else x_put(p, (u64)(a.i + i), (XEntry){.gen = 1});
        }
    }
    Obj *t = arena_alloc(&p->mem, sizeof *t);
    *t = pdf_lex(p, l, &p->mem, true, 0);
    *trailer = t;
    return t->kind == O_DICT;
}
static bool read_xref_stream(Pdf *p, const Obj *s) {
    double w[3], idx[2] = {0, pdf_num(pdf_get(p, s, "Size"), 0)};
    if (s->kind != O_STREAM || pdf_nums(p, pdf_get(p, s, "W"), w, 3) != 3) return false;
    for (int i = 0; i < 3; i++) if (w[i] < 0 || w[i] > 8) return false;
    Buf b = {0};
    pdf_stream(p, s, &b, NULL, NULL);
    const Obj *index = pdf_get(p, s, "Index");
    size_t size = (size_t)(w[0] + w[1] + w[2]), at = 0;
    for (int k = 0; size && (k == 0 || k + 1 < index->n); k += 2) {
        if (index->kind == O_ARRAY) { idx[0] = pdf_num(pdf_item(p, index, k), 0); idx[1] = pdf_num(pdf_item(p, index, k + 1), 0); }
        for (i64 i = 0; i < (i64)idx[1] && at + size <= b.n && work(30); i++) {
            u64 v[3] = {0};
            for (int j = 0; j < 3; j++) for (int q = 0; q < (int)w[j]; q++) v[j] = v[j] << 8 | (u8)b.p[at++];
            if (w[0] == 0) v[0] = 1;
            if (idx[0] + (double)i < 0) continue;
            u64 num = (u64)idx[0] + (u64)i;
            if (v[0] == 1) x_put(p, num, (XEntry){.kind = 1, .at = v[1], .gen = (u16)v[2]});
            else if (v[0] == 2 && v[1] < UINT32_MAX) x_put(p, num, (XEntry){.kind = 2, .in = (u32)v[1]});
            else x_put(p, num, (XEntry){.gen = 1});
        }
        if (index->kind != O_ARRAY) break;
    }
    buf_free(&b);
    return true;
}
static bool read_xref(Pdf *p, u64 at) {
    u64 seen[64];
    for (int hops = 0; hops < 64; hops++) {
        for (int i = 0; i < hops; i++) if (seen[i] == at) return true;
        seen[hops] = at;
        if (at + p->base >= p->n) return hops > 0;
        Lex l = {p->p, p->n, p->base + (size_t)at};
        skip_space(&l);
        const Obj *t = NULL;
        Obj s;
        if (l.at + 4 <= l.n && !memcmp(l.p + l.at, "xref", 4)) {
            l.at += 4;
            if (!read_table(p, &l, &t)) return false;
            const Obj *hidden = pdf_raw(t, "XRefStm"); // a table for old readers with a stream for new ones
            if (hidden && hidden->kind == O_INT) {
                Lex h = {p->p, p->n, p->base + (size_t)MAX(hidden->i, 0)};
                Obj num = pdf_lex(p, &h, &p->mem, false, 0);
                if (num.kind == O_INT && read_object(p, p->base + (size_t)hidden->i, (u32)num.i, &s)) read_xref_stream(p, &s);
            }
        } else {
            size_t from = l.at;
            Obj num = pdf_lex(p, &l, &p->mem, false, 0);
            if (num.kind != O_INT || !read_object(p, from, (u32)num.i, &s) || !read_xref_stream(p, &s)) return false;
            t = &s;
        }
        merge_trailer(p, t);
        const Obj *prev = pdf_raw(t, "Prev");
        if (!prev || prev->kind != O_INT || prev->i <= 0) return true;
        at = (u64)prev->i;
    }
    return true;
}
static void repair(Pdf *p) {
    // Every "12 0 obj" there is; the last one of a number counts. Then the trailers.
    p->repaired = true;
    for (u32 i = 0; i < p->xn; i++) if (!p->x[i].busy) p->x[i] = (XEntry){0}; else p->x[i].kind = 0;
    p->base = 0;
    Vec(u32) streams = {0};
    const u8 *q = p->p;
    for (size_t at = 0; (at = find_word(q, p->n, at, "obj")) < p->n && work(200); at += 3) {
        if (at >= 3 && !memcmp(q + at - 3, "end", 3)) continue;
        size_t i = at;
        while (i && is_space(q[i - 1])) i--;
        size_t e = i;
        while (i && q[i - 1] >= '0' && q[i - 1] <= '9') i--;
        if (i == e || !i || !is_space(q[i - 1])) continue;
        while (i && is_space(q[i - 1])) i--;
        e = i;
        while (i && q[i - 1] >= '0' && q[i - 1] <= '9') i--;
        if (i == e || e - i > 9) continue;
        u64 num = 0;
        for (size_t k = i; k < e; k++) num = num * 10 + q[k] - '0';
        if (!x_room(p, num + 1)) continue;
        bool busy = p->x[num].busy;
        p->x[num] = (XEntry){.kind = 1, .at = i, .busy = busy};
        size_t stop = MIN(p->n, at + 400);
        if (memmem(q + at, stop - at, "/ObjStm", 7)) vec_push(&streams, (u32)num);
        if (memmem(q + at, stop - at, "/XRef", 5) && !pdf_raw(&p->trailer, "Root")) {
            Obj s;
            if (read_object(p, i, (u32)num, &s) && s.kind == O_STREAM) merge_trailer(p, &s);
        }
    }
    for (size_t at = p->n, count = 0; count < 500; count++) { // the last one says how things are now
        while (at && !(p->n - at >= 7 && q[at] == 't' && !memcmp(q + at, "trailer", 7))) at--;
        if (!at || !work(200)) break;
        Lex l = {q, p->n, at + 7};
        Obj t = pdf_lex(p, &l, &p->mem, true, 0);
        if (t.kind == O_DICT) merge_trailer(p, &t);
        at--;
    }
    for (int i = 0; i < streams.n; i++) { // what the object streams hold
        const Obj *s = pdf_deref(p, &(Obj){.kind = O_REF, .num = streams.v[i]});
        int count = pdf_int(pdf_get(p, s, "N"), 0);
        Buf b = {0};
        if (s->kind == O_STREAM && !p->crypt.on) pdf_stream(p, s, &b, NULL, NULL);
        Lex l = {(const u8 *)b.p, b.n, 0};
        for (int k = 0; k < count && b.n; k++) {
            Obj n = pdf_lex(p, &l, &p->mem, false, 0), off = pdf_lex(p, &l, &p->mem, false, 0);
            if (n.kind != O_INT || off.kind != O_INT) break;
            if (n.i >= 0) x_put(p, (u64)n.i, (XEntry){.kind = 2, .in = streams.v[i]});
        }
        buf_free(&b);
    }
    vec_free(&streams);
    if (!pdf_raw(&p->trailer, "Root")) for (u32 i = 0; i < p->xn; i++) { // no trailer at all: look for the catalog
        if (!p->x[i].kind || p->x[i].busy) continue;
        const Obj *o = pdf_deref(p, &(Obj){.kind = O_REF, .num = i});
        if (!pdf_is(pdf_get(p, o, "Type"), "Catalog")) continue;
        Obj *v = arena_alloc(&p->mem, 2 * sizeof *v);
        v[0] = (Obj){.kind = O_NAME, .n = 4, .s = "Root"};
        v[1] = (Obj){.kind = O_REF, .num = i};
        p->trailer = (Obj){.kind = O_DICT, .n = 1, .v = v};
        break;
    }
}

// ── Pages ───────────────────────────────────────────────────────
static void add_pages(Pdf *p, const Obj *node, PdfPage in, int depth, int *budget) {
    if (depth > 40 || --*budget < 0 || !work(500) || node->kind != O_DICT) return;
    const Obj *kids = pdf_get(p, node, "Kids"), *res = pdf_get(p, node, "Resources"), *rot = pdf_get(p, node, "Rotate");
    double b[4];
    if (res->kind == O_DICT) in.resources = res;
    for (int k = 0; k < 2; k++) // the crop box is what is shown, inside the media box
        if (pdf_nums(p, pdf_get(p, node, k ? "CropBox" : "MediaBox"), b, 4) == 4) {
            double x0 = MIN(b[0], b[2]), y0 = MIN(b[1], b[3]), x1 = MAX(b[0], b[2]), y1 = MAX(b[1], b[3]);
            if (k) x0 = MAX(x0, in.box[0]), y0 = MAX(y0, in.box[1]), x1 = MIN(x1, in.box[2]), y1 = MIN(y1, in.box[3]);
            if (x1 - x0 > .5 && y1 - y0 > .5) in.box[0] = x0, in.box[1] = y0, in.box[2] = x1, in.box[3] = y1;
        }
    if (rot->kind == O_INT) in.rotate = (int)((rot->i % 360 + 360) % 360 / 90);
    if (kids->kind == O_ARRAY && !pdf_is(pdf_get(p, node, "Type"), "Page")) {
        for (int i = 0; i < kids->n; i++) add_pages(p, pdf_item(p, kids, i), in, depth + 1, budget);
        return;
    }
    in.dict = node;
    vec_push(&p->pages, in);
}
static void find_pages(Pdf *p) {
    PdfPage start = {.box = {0, 0, 612, 792}};
    int budget = 100000;
    add_pages(p, pdf_get(p, pdf_get(p, &p->trailer, "Root"), "Pages"), start, 0, &budget);
    int good = 0; // a page without anything in it is a sign of a broken tree
    for (int i = 0; i < p->pages.n; i++) good += pdf_is(pdf_get(p, p->pages.v[i].dict, "Type"), "Page") || pdf_raw(p->pages.v[i].dict, "Contents");
    if (good) return;
    p->pages.n = 0;
    if (!p->repaired) repair(p);
    add_pages(p, pdf_get(p, pdf_get(p, &p->trailer, "Root"), "Pages"), start, 0, &budget);
    if (p->pages.n) return;
    for (u32 i = 0; i < p->xn; i++) {
        const Obj *o = p->x[i].kind ? pdf_deref(p, &(Obj){.kind = O_REF, .num = i}) : &OBJ_NULL;
        if (o->kind == O_DICT && pdf_is(pdf_get(p, o, "Type"), "Page")) add_pages(p, o, start, 0, &budget);
    }
}

// ── From outside ────────────────────────────────────────────────
static Pdf *open_pdf(const void *bytes, size_t n) {
    const u8 *head = n > 8 ? memmem(bytes, MIN(n, 4096), "%PDF", 4) : NULL;
    if (!head) return NULL;
    Pdf *p = xcalloc(1, sizeof *p);
    p->own = xmalloc(n);
    memcpy(p->own, bytes, n);
    p->p = p->own;
    p->n = n;
    p->base = (size_t)(head - (const u8 *)bytes);
    size_t at = n;
    for (size_t from = n > 2048 ? n - 2048 : 0, f; (f = find_word(p->p, n, from, "startxref")) < n; from = f + 9) at = f;
    bool ok = false;
    if (at < n) {
        Lex l = {p->p, n, at + 9};
        Obj o = pdf_lex(p, &l, &p->mem, false, 0);
        ok = o.kind == O_INT && o.i > 0 && read_xref(p, (u64)o.i);
    }
    if (!ok || !pdf_raw(&p->trailer, "Root")) repair(p);
    const Obj *enc = pdf_get(p, &p->trailer, "Encrypt");
    if (enc->kind == O_DICT) {
        const Obj *ref = pdf_raw(&p->trailer, "Encrypt");
        p->crypt.skip = ref->kind == O_REF ? ref->num : UINT32_MAX;
        if (!pdf_crypt_open(p, enc)) { pdf_close(p); return NULL; }
        for (u32 i = 0; i < p->xn; i++) if (i != p->crypt.skip) p->x[i].obj = NULL; // whatever was read before is still secret
    }
    find_pages(p);
    if (!p->pages.n) { pdf_close(p); return NULL; }
    return p;
}
void pdf_close(Pdf *p) {
    if (!p) return;
    pdf_fonts_free(p);
    arena_free(&p->mem);
    vec_free(&p->pages);
    free(p->x);
    free(p->own);
    free(p);
}
int pdf_pages(Pdf *p) { return p ? p->pages.n : 0; }

Mat pdf_page_matrix(const PdfPage *g, double w, double h) { // from the page's points, y upwards, to pixels
    double pw = g->box[2] - g->box[0], ph = g->box[3] - g->box[1];
    Mat m = {1 / pw, 0, 0, -1 / ph, -g->box[0] / pw, g->box[3] / ph}; // to the unit square
    static const Mat turn[4] = {{1, 0, 0, 1, 0, 0}, {0, 1, -1, 0, 1, 0}, {-1, 0, 0, -1, 1, 1}, {0, -1, 1, 0, 0, 1}};
    return mat_mul(mat_mul(m, turn[g->rotate]), (Mat){w, 0, 0, h, 0, 0});
}
static Image *render_page(Pdf *p, int page, int width) {
    if (!p || page < 0 || page >= p->pages.n || width <= 0) return NULL;
    const PdfPage *g = &p->pages.v[page];
    double w = g->box[2] - g->box[0], h = g->box[3] - g->box[1];
    if (g->rotate & 1) { double t = w; w = h; h = t; }
    int height = (int)CLAMP(lrint(width * h / w), 1, 1 << 20);
    Image *im = image_new(width, height);
    if (!im) return NULL;
    memset(im->px, 255, (size_t)width * (size_t)height * 4);
    im->opaque = true;
    Canvas c = {0, 0, width, height, im->px};
    image_work_fix(MIN(100 * (i64)width * height, 800000000));
    pdf_draw_page(p, g, &c, pdf_page_matrix(g, width, height), NULL);
    return im;
}
Image *pdf_render(Pdf *p, int page, int width) {
    image_work_begin(2200000000); // two to three seconds: more than any page asks for that was meant to be read
    Image *im = render_page(p, page, width);
    if (p && !work(1)) pdf_fonts_free(p); // the last one may be half read
    return image_work_done(im);
}
Pdf *pdf_open(const void *bytes, size_t n) {
    image_work_begin(1000000000 + 60 * (i64)MIN(n, 100u << 20));
    image_work_fix(0);
    Pdf *p = open_pdf(bytes, n);
    if (work_cancelled()) { pdf_close(p); p = NULL; }
    image_work_end();
    return p;
}
