#include "ui/edit_int.h"

// ── Characters and words ────────────────────────────────────────
Pos char_left(const Editor *e, Pos p) {
    if (p.b > 0) return (Pos){p.p, text_prev_cluster(at(e, p.p)->s, at(e, p.p)->n, p.b)};
    return p.p > 0 ? (Pos){p.p - 1, at(e, p.p - 1)->n} : p;
}
Pos char_right(const Editor *e, Pos p) {
    if (p.b < at(e, p.p)->n) return (Pos){p.p, text_next_cluster(at(e, p.p)->s, at(e, p.p)->n, p.b)};
    return p.p + 1 < e->doc.n ? (Pos){p.p + 1, 0} : p;
}
enum { W_SPACE, W_PUNCT, W_WORD, W_HIRA, W_KATA, W_HAN, W_SIGN };
static u32 cp_at(const Para *p, int b) { const char *s = p->s + b; return b < p->n ? utf8_next(&s, p->s + p->n) : 0; }
static u32 cp_before(const Para *p, int b) { return b > 0 ? cp_at(p, utf8_prev(p->s, b)) : 0; }
static int cp_class(u32 c) {
    if (!c || cp_is_space(c)) return W_SPACE;
    if (c >= 0x3041 && c <= 0x309F) return W_HIRA;
    if ((c >= 0x30A0 && c <= 0x30FF) || (c >= 0xFF66 && c <= 0xFF9F)) return W_KATA;
    if ((c >= 0x3400 && c <= 0x9FFF) || (c >= 0xF900 && c <= 0xFAFF) || (c >= 0x20000 && c <= 0x3FFFF)) return W_HAN;
    if ((c >= 0x2190 && c <= 0x2BFF) || (c >= 0x1F000 && c <= 0x1FAFF) || c == 0xFFFC) return W_SIGN;
    if ((c >= 0xA1 && c <= 0xBF && c != 0xAA && c != 0xB5 && c != 0xBA) || c == 0xD7 || c == 0xF7 || (c >= 0x3000 && c <= 0x303F) ||
        (c >= 0xFF01 && c <= 0xFF0F) || (c >= 0xFF1A && c <= 0xFF20)) return W_PUNCT;
    return cp_is_word(c) ? W_WORD : W_PUNCT;
}
static int class_at(const Para *p, int b) {
    u32 c = cp_at(p, b);
    int k = cp_class(c);
    if (k != W_PUNCT || !b) return k;
    u32 was = cp_before(p, b), next = cp_at(p, utf8_after(p->s, p->n, b));
    if ((c == '\'' || c == 0x2019) && cp_class(was) == W_WORD && cp_class(next) == W_WORD) return W_WORD;    // don't
    if ((c == '.' || c == ',') && was >= '0' && was <= '9' && next >= '0' && next <= '9') return W_WORD;      // 3.14
    return k;
}
static int class_before(const Para *p, int b) { return b > 0 ? class_at(p, text_prev_cluster(p->s, p->n, b)) : W_SPACE; }
Pos word_left(const Editor *e, Pos p) {
    const Para *q = at(e, p.p);
    if (!p.b) return char_left(e, p);
    while (p.b > 0 && class_before(q, p.b) <= W_PUNCT) p.b = text_prev_cluster(q->s, q->n, p.b);
    for (int k = class_before(q, p.b); p.b > 0 && class_before(q, p.b) == k;) p.b = text_prev_cluster(q->s, q->n, p.b);
    return p;
}
Pos word_right(const Editor *e, Pos p) {
    const Para *q = at(e, p.p);
    if (p.b >= q->n) return char_right(e, p);
    while (p.b < q->n && class_at(q, p.b) <= W_PUNCT) p.b = text_next_cluster(q->s, q->n, p.b);
    for (int k = class_at(q, p.b); p.b < q->n && class_at(q, p.b) == k;) p.b = text_next_cluster(q->s, q->n, p.b);
    return p;
}
void word_around(const Para *p, int b, int *from, int *to) {
    int f = b, t = b, k;
    if (b >= p->n || (class_at(p, b) <= W_PUNCT && class_before(p, b) >= W_WORD)) k = class_before(p, b); // just behind a word
    else k = class_at(p, b);
    if (p->n) {
        while (f > 0 && class_before(p, f) == k) f = text_prev_cluster(p->s, p->n, f);
        while (t < p->n && class_at(p, t) == k) t = text_next_cluster(p->s, p->n, t);
    }
    *from = f;
    *to = t;
}

// ── Links ───────────────────────────────────────────────────────
bool link_safe(const char *url) {
    static const char *ok[] = {"http://", "https://", "mailto:", "tel:", "sms:", "ftp://", "geo:", "xmpp:", "matrix:", "#"};
    for (int i = 0; i < COUNT(ok); i++) if (str_istarts(url, ok[i])) return true;
    return false;
}
static bool host_ok(const char *s, int n) { // "example.org", with anything behind it
    int dots = 0, label = 0;
    for (int i = 0; i < n; i++) {
        u8 c = (u8)s[i];
        if (c == '/' || c == '?' || c == '#' || c == ':') break;
        if (c == '.') { if (!label) return false; dots++; label = 0; }
        else if (c >= 0x80 || c == '-' || (c >= '0' && c <= '9') || ((c | 32) >= 'a' && (c | 32) <= 'z')) label++;
        else return false;
    }
    return dots && label > 1;
}
int link_scan(const char *s, int n) {
    while (n > 0 && strchr(".,;:!?'\")]}>", s[n - 1])) {
        if (s[n - 1] == ')' && memchr(s, '(', (size_t)n)) break;
        n--;
    }
    if (n < 5 || memchr(s, '<', (size_t)n)) return 0;
    char head[9] = "";
    memcpy(head, s, (size_t)MIN(n, 8));
    int skip = str_istarts(head, "https://") ? 8 : str_istarts(head, "http://") ? 7 : str_istarts(head, "www.") ? 4 : 0;
    if (skip) return skip != 4 ? (n > skip ? n : 0) : host_ok(s + skip, n - skip) ? n : 0;
    const char *a = memchr(s, '@', (size_t)n);
    if (!a || a == s || memchr(a + 1, '@', (size_t)(n - (a + 1 - s))) || memchr(a, '/', (size_t)(n - (a - s)))) return 0;
    for (const char *c = s; c < a; c++) if (!cp_is_word((u8)*c) && !strchr(".+-%'", *c)) return 0;
    return host_ok(a + 1, n - (int)(a + 1 - s)) ? n : 0;
}
static char *full_link(const char *s, int n) { // "www.x.org" → "https://www.x.org"; malloc'd
    char *t = xstrndup(s, (size_t)n), *out = NULL;
    if (link_safe(t)) return t;
    if (strchr(t, ':') && !strchr(t, '@') && !host_ok(t, n)) { free(t); return NULL; } // javascript: and its friends
    if (asprintf(&out, "%s%s", strchr(t, '@') && !strchr(t, '/') ? "mailto:" : "https://", t) < 0) die("out of memory");
    free(t);
    return out;
}

// ── Changing styles ─────────────────────────────────────────────
void restyle(Editor *e, Pos a, Pos b, void (*fn)(Editor *, Sty *, const void *), const void *arg) {
    if (pos_cmp(a, b) > 0) return;
    Paras v = {0};
    for (int i = a.p; i <= b.p; i++) {
        const Para *p = at(e, i);
        int from = i == a.p ? a.b : 0, to = i == b.p ? b.b : p->n;
        Para *q = para_like(p);
        q->start = p->start;
        for (int k = 0, f = 0; k < p->nspan; f = p->span[k++].end) {
            int t = p->span[k].end, x = CLAMP(from, f, t), y = CLAMP(to, x, t);
            Sty s = STY(e, p->span[k].sty);
            fn(e, &s, arg);
            para_add(q, p->s + f, x - f, p->span[k].sty);
            if (y > x) para_add(q, p->s + x, y - x, sty_of(e, s));
            para_add(q, p->s + y, t - y, p->span[k].sty);
        }
        if (!p->n) { Sty s = STY(e, p->sty); fn(e, &s, arg); q->sty = sty_of(e, s); }
        vec_push(&v, q);
    }
    Pos sa = e->a, sc = e->c;
    step_begin(e, STEP_OTHER);
    doc_splice(e, a.p, v.n, v.v, v.n);
    e->a = sa;
    e->c = sc;
    step_end(e);
    step_close(e);
    vec_free(&v);
}
static int sty_here(const Editor *e, Pos p) { // of a character typed at p
    const Para *q = at(e, p.p);
    int i = p.b ? para_sty_before(q, p.b) : q->n ? para_sty(q, 0) : q->sty;
    Sty s = STY(e, i);
    const Sty *behind = p.b && p.b < q->n ? &STY(e, para_sty(q, p.b)) : NULL;
    if (s.link && (!behind || behind->link != s.link)) s.link = 0; // a link does not grow at its ends
    if (!behind || (behind->flags ^ s.flags) & (ST_SUP | ST_SUB)) s.flags &= ~(u32)(ST_SUP | ST_SUB); // nor does an exponent: nothing else would lead out of it
    s.pic = 0;
    s.pic_w = 0;
    return sty_of((Editor *)e, s);
}
static int sty_typing(const Editor *e) { return e->typing >= 0 ? e->typing : sty_here(e, sel_from(e)); }
static bool only_picture(const Para *p) { return p->n == 3 && !memcmp(p->s, OBJ, 3); }

static void fn_flag(Editor *e, Sty *s, const void *arg) {
    (void)e;
    const u32 *f = arg; // the flag, and whether to set it
    if (s->pic) return;
    if (f[1]) s->flags |= f[0]; else s->flags &= ~f[0];
}
static void fn_color(Editor *e, Sty *s, const void *arg) {
    (void)e;
    const Color *c = arg;
    if (s->pic) return;
    if (c[0]) s->color = c[0] == 1 ? 0 : c[0];
    if (c[1]) s->back = c[1] == 1 ? 0 : c[1];
}
static void fn_size(Editor *e, Sty *s, const void *arg) { (void)e; if (!s->pic) s->size = *(const float *)arg; }
static void fn_link(Editor *e, Sty *s, const void *arg) { (void)e; s->link = *(const int *)arg; }
static void fn_clear(Editor *e, Sty *s, const void *arg) {
    (void)e; (void)arg;
    if (!s->pic) *s = sty_plain();
}
static void style_now(Editor *e, void (*fn)(Editor *, Sty *, const void *), const void *arg) {
    if (!e->rich || locked(e)) return;
    if (has_sel(e)) { restyle(e, sel_from(e), sel_to(e), fn, arg); return; }
    Sty s = STY(e, sty_typing(e));
    fn(e, &s, arg);
    e->typing = sty_of(e, s);
}
CharStyle editor_style(Editor *e) {
    Pos a = sel_from(e), b = sel_to(e);
    Sty s = STY(e, sty_typing(e));
    int link = 0;
    if (has_sel(e)) {
        u32 flags = ~0u;
        bool any = false;
        for (int i = a.p; i <= b.p; i++) {
            const Para *p = at(e, i);
            int from = i == a.p ? a.b : 0, to = i == b.p ? b.b : p->n;
            for (int k = 0, f = 0; k < p->nspan; f = p->span[k++].end) {
                if (p->span[k].end <= from || f >= to) continue;
                Sty q = STY(e, p->span[k].sty);
                if (!any) { s = q; link = q.link; }
                if (q.link != link) link = 0;
                if (!q.pic) flags &= q.flags;
                any = true;
            }
        }
        s.flags = any && flags != ~0u ? flags : any ? 0 : s.flags;
    } else {
        const Para *p = at(e, a.p);
        link = a.b < p->n ? STY(e, para_sty(p, a.b)).link : 0;
        if (!link && a.b) link = STY(e, para_sty_before(p, a.b)).link;
    }
    return (CharStyle){s.flags | (link ? ST_LINK : 0), s.color, s.back, s.size, link ? e->links.v[link] : NULL};
}
void editor_toggle(Editor *e, u32 flag) {
    if (flag == ST_LINK) { editor_set_link(e, NULL); return; }
    u32 arg[2] = {flag, !(editor_style(e).flags & flag)};
    style_now(e, fn_flag, arg);
}
void editor_set_color(Editor *e, Color text, Color back) { style_now(e, fn_color, (Color[2]){text, back}); }
void editor_set_size(Editor *e, float size) { if (size > 0) size = CLAMP(size, 6, 96); style_now(e, fn_size, &size); }
static bool link_around(const Editor *e, Pos p, Pos *a, Pos *b) {
    const Para *q = at(e, p.p);
    int link = p.b < q->n ? STY(e, para_sty(q, p.b)).link : 0;
    if (!link && p.b) link = STY(e, para_sty_before(q, p.b)).link;
    if (!link) return false;
    int from = p.b, to = p.b;
    while (from > 0 && STY(e, para_sty_before(q, from)).link == link) from = utf8_prev(q->s, from);
    while (to < q->n && STY(e, para_sty(q, to)).link == link) to = utf8_after(q->s, q->n, to);
    *a = (Pos){p.p, from};
    *b = (Pos){p.p, to};
    return true;
}
void editor_set_link(Editor *e, const char *url) {
    if (!e->rich || locked(e)) return;
    Pos a = sel_from(e), b = sel_to(e);
    char *full = url && *url ? full_link(url, (int)strlen(url)) : NULL;
    if (url && *url && !full) return;
    int link = link_of(e, full);
    if (has_sel(e) || link_around(e, e->c, &a, &b)) restyle(e, a, b, fn_link, &link);
    else if (link) {
        Sty s = STY(e, sty_typing(e));
        s.link = link;
        Paras v = text_paras(e, url, -1, at(e, a.p), sty_of(e, s));
        step_begin(e, STEP_OTHER);
        a = doc_insert(e, a, &v);
        set_sel(e, a, a);
        step_end(e);
        step_close(e);
    }
    free(full);
}

// ── Changing paragraphs ─────────────────────────────────────────
typedef struct { int what, value; } ParaChange;
enum { PC_KIND, PC_QUOTE, PC_LEVEL, PC_ALIGN, PC_GROUND };
static void sel_paras(const Editor *e, int *first, int *last) {
    Pos a = sel_from(e), b = sel_to(e);
    *first = a.p;
    *last = b.p > a.p && !b.b ? b.p - 1 : b.p; // a selection that ends before a paragraph does not mean it
}
static int level_most(const Editor *e, const Paras *done, int first, int i) { // an item goes one deeper than the one before it
    const Para *p = i > first ? done->v[i - first - 1] : i ? at(e, i - 1) : NULL;
    return p && same_cell(p, at(e, i)) && is_list(p) ? MIN(p->level + 1, 8) : 0;
}
static void paras_change(Editor *e, ParaChange c) {
    int first, last;
    if (!e->rich || locked(e)) return;
    sel_paras(e, &first, &last);
    Paras v = {0};
    for (int i = first; i <= last; i++) {
        const Para *p = at(e, i);
        Para *q = para_cut(p, 0, p->n);
        q->start = p->start;
        vec_push(&v, q);
        if (p->kind == P_RULE) { if (c.what == PC_QUOTE) q->quote = (u8)CLAMP(c.value, 0, 8); continue; }
        if (c.what == PC_QUOTE) q->quote = (u8)CLAMP(c.value, 0, 8);
        else if (c.what == PC_ALIGN) { if (p->kind != P_CODE) q->align = (i8)CLAMP(c.value, -1, 1); }
        else if (c.what == PC_GROUND) q->ground = 0;
        else if (c.what == PC_LEVEL) {
            if (p->kind != P_BODY && !is_list(p)) continue;
            int most = is_list(p) && c.value > 0 ? MAX(p->level, level_most(e, &v, first, i)) : 8;
            q->level = (u8)CLAMP(p->level + c.value, 0, most);
        } else {
            q->kind = (u8)c.value;
            q->start = 0, q->count = 0;
            if (q->kind == P_CODE) q->ground = 0; // it has its own
            if (!is_list(q) || !is_list(p)) q->level = is_list(q) && p->kind == P_BODY ? (u8)MAX(0, p->level - 1) : 0;
            if (q->kind == P_CODE) {
                q->align = -1;
                Para *t = para_like(q);
                for (int k = 0, f = 0; k < q->nspan; f = q->span[k++].end)
                    if (!STY(e, q->span[k].sty).pic) para_add(t, q->s + f, q->span[k].end - f, 0);
                t->sty = 0;
                para_unref(q);
                v.v[v.n - 1] = t;
            }
        }
    }
    Pos a = e->a, b = e->c;
    step_begin(e, STEP_OTHER);
    doc_splice(e, first, v.n, v.v, v.n);
    e->a = a;
    e->c = b;
    step_end(e);
    step_close(e);
    vec_free(&v);
}
void editor_set_para(Editor *e, ParaKind kind) {
    int first, last;
    if (kind == P_RULE) { editor_insert_rule(e); return; }
    if (kind == P_TABLE || kind == P_IMAGE) return;
    sel_paras(e, &first, &last);
    bool all = true, quoted = true;
    for (int i = first; i <= last; i++) {
        if (at(e, i)->kind == P_RULE) continue;
        all = all && at(e, i)->kind == kind;
        quoted = quoted && at(e, i)->quote;
    }
    if (kind == P_QUOTE) paras_change(e, (ParaChange){PC_QUOTE, quoted ? at(e, first)->quote - 1 : at(e, first)->quote + 1});
    else if (kind == P_BODY && all && quoted) paras_change(e, (ParaChange){PC_QUOTE, 0});
    else if (kind != P_BODY || !all) paras_change(e, (ParaChange){PC_KIND, all ? P_BODY : kind});
}
void editor_indent(Editor *e, int by) { paras_change(e, (ParaChange){PC_LEVEL, by}); }
void editor_align(Editor *e, int align) { paras_change(e, (ParaChange){PC_ALIGN, align}); }
ParaStyle editor_para(Editor *e) {
    const Para *p = at(e, sel_from(e).p);
    ParaStyle s = {p->kind, p->level, p->align};
    if (p->kind == P_BODY && p->quote) s.kind = P_QUOTE, s.level = p->quote - 1;
    else if (p->kind == P_BODY && only_picture(p)) s.kind = P_IMAGE;
    return s;
}
void editor_clear_format(Editor *e) {
    if (!e->rich || locked(e)) return;
    Pos a = sel_from(e), b = sel_to(e);
    if (pos_eq(a, b)) a.b = 0, b.b = at(e, b.p)->n;
    bool whole = !a.b && b.b == at(e, b.p)->n;
    restyle(e, a, b, fn_clear, NULL);
    if (whole && at(e, a.p)->kind >= P_H1 && at(e, a.p)->kind <= P_H3) paras_change(e, (ParaChange){PC_KIND, P_BODY});
    bool ground = false;
    for (int i = a.p; whole && i <= b.p && i < e->doc.n; i++) ground |= at(e, i)->ground != 0;
    if (ground) paras_change(e, (ParaChange){PC_GROUND, 0});
    e->typing = 0;
}

// ── Typing ──────────────────────────────────────────────────────
void cmd_replace(Editor *e, Paras *frag) {
    if (locked(e)) { paras_free(frag); return; }
    step_begin(e, STEP_OTHER);
    Pos p = doc_delete(e, sel_from(e), sel_to(e));
    p = doc_insert(e, p, frag);
    set_sel(e, p, p);
    step_end(e);
    step_close(e);
}
static void insert_piece(Editor *e, const char *s, int n, int sty) { // no line ends taken apart
    Para *q = para_new(P_BODY);
    para_add(q, s, n, sty);
    Paras v = {0};
    vec_push(&v, q);
    Pos p = doc_insert(e, e->c, &v);
    set_sel(e, p, p);
}
static void drop_bytes(Editor *e, int p, int from, int to) { // keeps the cursor where it is in the text
    Pos c = e->c;
    doc_delete(e, (Pos){p, from}, (Pos){p, to});
    if (c.p == p && c.b >= to) c.b -= to - from;
    else if (c.p == p && c.b > from) c.b = from;
    e->a = e->c = c;
}
static void set_kind(Editor *e, int p, ParaKind kind, int level, int quote, int start) {
    const Para *o = at(e, p);
    Para *q = para_cut(o, 0, o->n);
    q->kind = (u8)kind; q->level = (u8)level; q->quote = (u8)quote; q->start = start;
    if (kind != o->kind && o->kind == P_CODE) q->align = -1;
    doc_splice(e, p, 1, &q, 1);
}
static bool auto_link(Editor *e, Pos end) { // the word that ends at `end`
    const Para *p = at(e, end.p);
    int from = end.b;
    if (p->kind == P_CODE) return false;
    while (from > 0 && !cp_is_space(cp_before(p, from)) && cp_before(p, from) != 0xFFFC) from = utf8_prev(p->s, from);
    while (from < end.b && strchr("([{<\"'", p->s[from])) from++;
    int n = link_scan(p->s + from, end.b - from);
    if (!n) return false;
    for (int i = from; i < from + n; i = utf8_after(p->s, p->n, i)) {
        Sty s = STY(e, para_sty(p, i));
        if (s.link || s.pic || s.flags & ST_CODE) return false;
    }
    char *url = full_link(p->s + from, n);
    if (!url) return false;
    int link = link_of(e, url);
    free(url);
    restyle(e, (Pos){end.p, from}, (Pos){end.p, from + n}, fn_link, &link);
    return true;
}
void link_paras(Editor *e, Paras *v) { // addresses in pasted text become links
    for (int i = 0; i < v->n; i++) {
        Para *p = v->v[i], *q = para_like(p);
        int done = 0;
        if (p->kind == P_CODE) { para_unref(q); continue; }
        for (int b = 0; b < p->n;) {
            int from = b, to = b;
            while (to < p->n && !cp_is_space(cp_at(p, to))) to = utf8_after(p->s, p->n, to);
            while (from < to && strchr("([{<\"'", p->s[from])) from++;
            int n = to > from ? link_scan(p->s + from, to - from) : 0;
            char *url = n ? full_link(p->s + from, n) : NULL;
            if (url) {
                Sty s = STY(e, para_sty(p, from));
                s.link = link_of(e, url);
                para_append(q, p, done, from);
                para_add(q, p->s + from, n, sty_of(e, s));
                done = from + n;
                free(url);
            }
            b = to < p->n ? utf8_after(p->s, p->n, to) : to;
        }
        para_append(q, p, done, p->n);
        q->start = p->start;
        para_unref(p);
        v->v[i] = q;
    }
}
static bool wrap_with(Editor *e, const char *mark, u32 flag) { // **this** when its last star has just been typed
    const Para *p = at(e, e->c.p);
    int m = (int)strlen(mark), b = e->c.b, end = b - m;
    if (end < m + 1 || memcmp(p->s + end, mark, (size_t)m)) return false;
    if (cp_is_space(cp_before(p, end)) || p->s[end - 1] == *mark) return false;
    if (flag != ST_CODE && STY(e, para_sty(p, end)).flags & ST_CODE) return false;
    for (int i = end - m - 1; i >= 0; i--) {
        if (memcmp(p->s + i, mark, (size_t)m) || p->s[i + m] == *mark || cp_is_space(cp_at(p, i + m))) continue;
        if (i && (p->s[i - 1] == *mark || cp_class(cp_before(p, i)) >= W_WORD)) continue;
        for (int k = i; k < end; k++) if (p->s[k] == '\n') return false;
        int c = e->c.p;
        step_begin(e, STEP_OTHER);
        drop_bytes(e, c, end, end + m);
        drop_bytes(e, c, i, i + m);
        restyle(e, (Pos){c, i}, (Pos){c, end - m}, fn_flag, (u32[2]){flag, 1});
        Sty s = STY(e, sty_here(e, e->c));
        s.flags &= ~flag;
        step_end(e);
        step_close(e);
        e->typing = sty_of(e, s);
        return true;
    }
    return false;
}
static bool wrap_link(Editor *e) { // [text](address)
    const Para *p = at(e, e->c.p);
    int b = e->c.b, mid = b - 2, from;
    while (mid > 0 && !(p->s[mid] == ']' && p->s[mid + 1] == '(')) { if (cp_is_space((u8)p->s[mid])) return false; mid--; }
    if (mid < 2 || mid + 3 > b - 1) return false;
    for (from = mid - 1; from >= 0 && p->s[from] != '[' && p->s[from] != '\n'; from--) {}
    if (from < 0 || p->s[from] != '[' || from + 1 == mid) return false;
    char *url = full_link(p->s + mid + 2, b - 1 - (mid + 2));
    if (!url) return false;
    int c = e->c.p, link = link_of(e, url);
    free(url);
    step_begin(e, STEP_OTHER);
    drop_bytes(e, c, mid, b);
    drop_bytes(e, c, from, from + 1);
    restyle(e, (Pos){c, from}, (Pos){c, mid - 1}, fn_link, &link);
    step_end(e);
    step_close(e);
    return true;
}
static bool line_mark(Editor *e) { // "# ", "- ", "1. ", "> " at the start of a paragraph, the space just typed
    const Para *p = at(e, e->c.p);
    int b = e->c.b, c = e->c.p, start = 0;
    if (p->kind == P_CODE || b < 2 || b > 5) return false;
    char m[6] = "";
    memcpy(m, p->s, (size_t)b - 1);
    ParaKind kind = !strcmp(m, "#") ? P_H1 : !strcmp(m, "##") ? P_H2 : !strcmp(m, "###") ? P_H3 : !strcmp(m, "```") ? P_CODE :
                    !strcmp(m, "-") || !strcmp(m, "*") || !strcmp(m, "+") ? P_BULLET : !strcmp(m, ">") ? P_QUOTE : P_BODY;
    if (kind == P_BODY && (m[b - 2] == '.' || m[b - 2] == ')') && b >= 3) {
        for (int i = 0; i < b - 2; i++) { if (m[i] < '0' || m[i] > '9') return false; start = start * 10 + m[i] - '0'; }
        kind = P_NUMBER;
    }
    if (kind == P_BODY || (p->kind != P_BODY && kind != P_QUOTE) || (kind == P_QUOTE && p->quote >= 8)) return false;
    step_begin(e, STEP_OTHER);
    drop_bytes(e, c, 0, b);
    p = at(e, c);
    if (kind == P_QUOTE) set_kind(e, c, p->kind, p->level, p->quote + 1, p->start);
    else set_kind(e, c, kind, kind == P_BULLET || kind == P_NUMBER ? MAX(0, p->level - 1) : 0, p->quote, start > 1 ? start : 0);
    step_end(e);
    step_close(e);
    return true;
}
void cmd_type(Editor *e, const char *s, int n) {
    if (n < 0) n = (int)strlen(s);
    Pos f = sel_from(e);
    int sty = e->rich ? sty_typing(e) : 0;
    Paras v = text_paras(e, s, n, at(e, f.p), sty);
    if (v.n == 1 && !v.v[0]->n) { paras_free(&v); return; }
    bool one = v.n == 1 && text_next_cluster(v.v[0]->s, v.v[0]->n, 0) == v.v[0]->n;
    u32 c = cp_at(v.v[0], 0);
    if (!cp_is_space(c) && cp_is_space(cp_before(at(e, f.p), f.b))) step_close(e); // undo goes word by word
    step_begin(e, one ? STEP_TYPE : STEP_OTHER);
    Pos p = doc_delete(e, f, sel_to(e));
    p = doc_insert(e, p, &v);
    set_sel(e, p, p);
    step_end(e);
    e->busy = e->c;
    if (!e->rich || !one) return;
    if (cp_is_space(c)) {
        if (e->markdown && line_mark(e)) return;
        auto_link(e, (Pos){e->c.p, e->c.b - utf8_put((char[4]){0}, c)});
    } else if (e->markdown && at(e, e->c.p)->kind != P_CODE) {
        if (c == '*' && !wrap_with(e, "**", ST_BOLD)) wrap_with(e, "*", ST_ITALIC);
        if (c == '_' && !wrap_with(e, "__", ST_BOLD)) wrap_with(e, "_", ST_ITALIC);
        if (c == '~') wrap_with(e, "~~", ST_STRIKE);
        if (c == '`') wrap_with(e, "`", ST_CODE);
        if (c == ')') wrap_link(e);
    }
}
void cmd_enter(Editor *e, bool soft) {
    if (e->opt.single_line) return;
    if (e->rich && !has_sel(e)) auto_link(e, e->c);
    step_begin(e, STEP_OTHER);
    int sty = e->rich ? sty_typing(e) : 0;
    Pos c = doc_delete(e, sel_from(e), sel_to(e));
    e->a = e->c = c;
    const Para *p = at(e, c.p);
    bool heading = p->kind >= P_H1 && p->kind <= P_H3;
    if (soft && e->rich && p->kind != P_CODE && p->kind != P_RULE) insert_piece(e, "\n", 1, sty);
    else if (e->markdown && e->rich && p->kind == P_BODY && c.b == p->n && p->n == 3 && (!strcmp(p->s, "---") || !strcmp(p->s, "***"))) {
        Para *v[2] = {para_like(p), para_like(p)};
        v[0]->kind = P_RULE;
        v[0]->sty = v[1]->sty = 0;
        doc_splice(e, c.p, 1, v, 2);
        e->a = e->c = (Pos){c.p + 1, 0};
    } else if (e->markdown && e->rich && p->kind == P_BODY && c.b == p->n && !strcmp(p->s, "```")) {
        drop_bytes(e, c.p, 0, 3);
        set_kind(e, c.p, P_CODE, 0, p->quote, 0);
    } else if (!c.p && !c.b && p->tab && !p->row && !p->col) { // the only way to a line above a table that comes first
        Para *q = para_new(P_BODY);
        doc_splice(e, 0, 0, &q, 1);
        e->a = e->c = (Pos){0, 0};
    } else if (!p->n && is_list(p)) set_kind(e, c.p, p->level ? p->kind : P_BODY, MAX(0, p->level - 1), p->quote, 0);
    else if (!p->n && (heading || (p->kind == P_CODE && c.p && at(e, c.p - 1)->kind == P_CODE))) set_kind(e, c.p, P_BODY, 0, p->quote, 0);
    else if (!p->n && p->kind == P_BODY && p->ground && !p->tab) paras_change(e, (ParaChange){PC_GROUND, 0});
    else if (!p->n && p->kind == P_BODY && p->level) set_kind(e, c.p, P_BODY, p->level - 1, p->quote, 0);
    else if (!p->n && p->kind == P_BODY && p->quote) set_kind(e, c.p, P_BODY, 0, p->quote - 1, 0);
    else {
        Para *v[2] = {para_cut(p, 0, c.b), para_cut(p, c.b, p->n)};
        v[1]->start = 0;
        if (p->kind == P_RULE) v[1]->kind = P_BODY;
        if (heading && c.b == p->n) v[1]->kind = P_BODY, sty = 0;
        else if (heading && !c.b) v[0]->kind = P_BODY;
        if (!v[1]->n) v[1]->sty = sty;
        int in = 0;
        while (p->kind == P_CODE && in < c.b && p->s[in] == ' ') in++; // code keeps its indentation
        if (in) {
            Para *q = para_like(v[1]);
            para_add(q, p->s, in, 0);
            para_append(q, v[1], 0, v[1]->n);
            para_unref(v[1]);
            v[1] = q;
        }
        doc_splice(e, c.p, 1, v, 2);
        e->a = e->c = (Pos){c.p + 1, in};
    }
    step_end(e);
    step_close(e);
}

// ── Deleting ────────────────────────────────────────────────────
static bool delete_sel(Editor *e) {
    if (!has_sel(e)) return false;
    step_begin(e, STEP_OTHER);
    Pos p = doc_delete(e, sel_from(e), sel_to(e));
    set_sel(e, p, p);
    step_end(e);
    step_close(e);
    return true;
}
static void change_kind(Editor *e, ParaKind kind, int level, int quote) { // as an undo step of its own
    step_begin(e, STEP_OTHER);
    set_kind(e, e->c.p, kind, level, quote, 0);
    step_end(e);
    step_close(e);
}
void cmd_backspace(Editor *e, bool word) {
    if (delete_sel(e)) return;
    Pos c = e->c;
    const Para *p = at(e, c.p), *q = c.p ? at(e, c.p - 1) : NULL;
    if (c.b) {
        step_begin(e, word ? STEP_OTHER : STEP_BACK);
        Pos to = doc_delete(e, word ? word_left(e, c) : char_left(e, c), c);
        set_sel(e, to, to);
        step_end(e);
        e->busy = e->c;
        return;
    }
    bool top = !q || !same_cell(p, q);
    bool alone = top || (q->kind == P_CODE) != (p->kind == P_CODE);
    if (is_list(p)) change_kind(e, P_BODY, p->level, p->quote);
    else if (p->kind == P_BODY && p->level) change_kind(e, P_BODY, p->level - 1, p->quote);
    else if (p->quote && (top || q->quote < p->quote)) change_kind(e, p->kind, p->level, p->quote - 1);
    else if (p->kind != P_BODY && p->kind != P_RULE && (top || (alone && p->kind == P_CODE))) change_kind(e, P_BODY, 0, p->quote);
    else if (top && p->align >= 0) editor_align(e, -1);
    else if (top && q && !p->tab) set_sel(e, (Pos){c.p - 1, q->n}, (Pos){c.p - 1, q->n}); // into the table above
    else if (!top) {
        step_begin(e, STEP_OTHER);
        Pos to = doc_delete(e, (Pos){c.p - 1, q->n}, c);
        set_sel(e, to, to);
        step_end(e);
        step_close(e);
    }
}
void cmd_delete(Editor *e, bool word) {
    if (delete_sel(e)) return;
    Pos c = e->c;
    const Para *p = at(e, c.p), *q = c.p + 1 < e->doc.n ? at(e, c.p + 1) : NULL;
    if (c.b < p->n) {
        step_begin(e, word ? STEP_OTHER : STEP_DEL);
        doc_delete(e, c, word ? word_right(e, c) : char_right(e, c));
        set_sel(e, c, c);
        step_end(e);
        return;
    }
    if (!q) return;
    step_begin(e, STEP_OTHER);
    if (same_cell(p, q)) doc_delete(e, c, (Pos){c.p + 1, 0});
    else if (!p->n && !p->tab) doc_splice(e, c.p, 1, NULL, 0); // an empty line above a table
    set_sel(e, c, c);
    step_end(e);
    step_close(e);
}

// ── Tab, tables ─────────────────────────────────────────────────
static void select_cell(Editor *e, int p) { // by one of its paragraphs
    int l = cell_end(e, p) - 1;
    set_sel(e, (Pos){cell_first(e, p), 0}, (Pos){l, at(e, l)->n});
}
bool cmd_tab_here(const Editor *e) {
    const Para *p = at(e, e->c.p);
    return e->rich && !e->opt.single_line && !e->opt.readonly && (is_list(p) || p->kind == P_CODE || p->tab);
}
bool cmd_tab(Editor *e, bool back) {
    if (!e->rich || e->opt.single_line) return false;
    int p = e->c.p;
    const Para *q = at(e, p);
    if (is_list(q)) {
        bool deep = !back;
        for (int i = sel_from(e).p; i <= sel_to(e).p; i++) deep = deep || (is_list(at(e, i)) && at(e, i)->level);
        if (deep) editor_indent(e, back ? -1 : 1);
        return deep;
    }
    if (q->kind == P_CODE) {
        int n = 0;
        if (!back) { cmd_type(e, "    ", 4); return true; }
        while (n < 4 && q->s[n] == ' ') n++;
        if (!n) return false;
        step_begin(e, STEP_OTHER);
        drop_bytes(e, p, 0, n);
        step_end(e);
        step_close(e);
        return true;
    }
    if (!q->tab) return false;
    int first, end, rows, cols;
    table_bounds(e, p, &first, &end, &rows, &cols);
    int to = back ? cell_first(e, p) - 1 : cell_end(e, p);
    while (to >= first && to < end && lay_covered(e, to)) to = back ? cell_first(e, to) - 1 : cell_end(e, to);
    if (to < first) return false;
    if (to >= end) {
        cmd_table(e, TB_ROW_BELOW);
        return true;
    }
    select_cell(e, to);
    return true;
}
static int by_cell(const void *x, const void *y) {
    const Para *a = *(Para *const *)x, *b = *(Para *const *)y;
    return a->row != b->row ? a->row - b->row : a->col != b->col ? a->col - b->col : a->start - b->start;
}
void cmd_table(Editor *e, int op) {
    int first, end, rows, cols, p = e->c.p;
    if (!at(e, p)->tab) return;
    table_bounds(e, p, &first, &end, &rows, &cols);
    int r = at(e, p)->row, c = at(e, p)->col, id = at(e, p)->tab;
    bool add_row = op == TB_ROW_ABOVE || op == TB_ROW_BELOW, add_col = op == TB_COL_LEFT || op == TB_COL_RIGHT;
    bool mirror = at(e, p)->mirror;
    if ((add_row && rows >= 1000) || (add_col && cols >= 32)) return;
    if (op == TB_ROW_BELOW) r++;
    if (op == (mirror ? TB_COL_LEFT : TB_COL_RIGHT)) c++;
    step_begin(e, STEP_OTHER);
    if (op == TB_DEL || (op == TB_DEL_ROW && rows == 1) || (op == TB_DEL_COL && cols == 1)) {
        doc_splice(e, first, end - first, NULL, 0);
        e->a = e->c = (Pos){first, 0};
        step_end(e);
        step_close(e);
        return;
    }
    float *weight = xcalloc((size_t)cols + 1, sizeof *weight);
    for (int i = first, n = 0; i < end && !at(e, i)->row; i++)
        if (i == first || at(e, i)->col != at(e, i - 1)->col) weight[n++] = at(e, i)->weight;
    if (add_col) { // as wide as the others are on average
        float sum = 0;
        for (int i = 0; i < cols; i++) sum += weight[i];
        memmove(weight + c + 1, weight + c, (size_t)(cols - c) * sizeof *weight);
        weight[c] = sum / (float)cols;
    }
    if (op == TB_DEL_COL) memmove(weight + c, weight + c + 1, (size_t)(cols - c) * sizeof *weight);
    Vec(int) starts = {0};
    Paras v = {0};
    for (int i = first; i < end; i++) {
        const Para *o = at(e, i);
        if ((op == TB_DEL_ROW && o->row == r) || (op == TB_DEL_COL && o->col == c)) continue;
        Para *q = para_cut(o, 0, o->n);
        vec_push(&starts, o->start);
        q->weight = 0;
        if (add_row && q->row >= r) q->row++;
        if (add_col && q->col >= c) q->col++;
        if (op == TB_DEL_ROW && q->row > r) q->row--;
        if (op == TB_DEL_COL && q->col > c) q->col--;
        vec_push(&v, q);
    }
    int kept = v.n;
    for (int i = 0; i < (add_row ? cols : add_col ? rows : 0); i++) {
        Para *q = para_new(P_BODY);
        q->tab = id;
        q->row = add_row ? r : i;
        q->col = add_row ? i : c;
        q->mirror = mirror;
        q->quote = (u8)table_quote(e->doc.v + first, end - first);
        vec_push(&v, q);
    }
    for (int i = 0; i < kept; i++) v.v[i]->start = i + 1; // keeps their order while sorting
    qsort(v.v, (size_t)v.n, sizeof *v.v, by_cell);
    int want = 0;
    if (add_row) c = 0;
    if (op == TB_DEL_ROW) r = MIN(r, rows - 2);
    if (op == TB_DEL_COL) c = MIN(c, cols - 2);
    for (int i = v.n - 1; i >= 0; i--) {
        Para *q = v.v[i];
        if (q->start) q->start = starts.v[q->start - 1];
        if (!q->row) q->weight = weight[q->col];
        if (q->row == r && q->col == c) want = i;
    }
    vec_free(&starts);
    free(weight);
    doc_splice(e, first, end - first, v.v, v.n);
    vec_free(&v);
    e->a = e->c = (Pos){first + want, 0};
    step_end(e);
    step_close(e);
}
bool editor_in_table(Editor *e) { return at(e, e->c.p)->tab > 0; }
void editor_insert_table(Editor *e, int rows, int cols) {
    if (!e->rich || locked(e)) return;
    rows = CLAMP(rows, 1, 200);
    cols = CLAMP(cols, 1, 16);
    Paras v = {0};
    for (int i = 0; i < rows * cols; i++) {
        Para *p = para_new(P_BODY);
        p->tab = 1; p->row = i / cols; p->col = i % cols;
        p->quote = at(e, sel_from(e).p)->quote;
        vec_push(&v, p);
    }
    step_begin(e, STEP_OTHER);
    Pos c = doc_delete(e, sel_from(e), sel_to(e));
    if (at(e, c.p)->tab) { // not a table in a table: under it
        int first, end, r, k;
        table_bounds(e, c.p, &first, &end, &r, &k);
        c = (Pos){end, 0};
    }
    c = doc_insert(e, c, &v);
    e->a = e->c = (Pos){c.p - rows * cols, 0};
    step_end(e);
    step_close(e);
}

// ── What others may ask for ─────────────────────────────────────
void editor_insert_text(Editor *e, const char *s, int n) {
    Paras v = text_paras(e, s, n, at(e, sel_from(e).p), e->rich ? sty_typing(e) : 0);
    cmd_replace(e, &v);
}
void editor_replace_selection(Editor *e, const char *s) {
    Pos a = sel_from(e);
    const Para *p = at(e, a.p);
    int sty = has_sel(e) && a.b < p->n ? para_sty(p, a.b) : sty_typing(e);
    Sty q = STY(e, sty);
    q.pic = 0;
    q.pic_w = 0;
    Paras v = text_paras(e, s, -1, p, sty_of(e, q));
    cmd_replace(e, &v);
}
void editor_insert_rule(Editor *e) {
    if (!e->rich) return;
    Paras v = {0};
    vec_push(&v, para_new(P_RULE));
    v.v[0]->quote = at(e, sel_from(e).p)->quote;
    cmd_replace(e, &v);
}
void editor_select(Editor *e, int from, int to) { set_sel(e, pos_of(e, from), pos_of(e, to)); step_close(e); }
void editor_selection(Editor *e, int *from, int *to) {
    if (from) *from = offset_of(e, sel_from(e));
    if (to) *to = offset_of(e, sel_to(e));
}
void editor_text(Editor *e, Buf *out) { paras_text(&e->doc, 0, e->doc.n, out); }
void editor_plain(Editor *e, Buf *out) { paras_plain(e, &e->doc, 0, e->doc.n, out); }
void editor_html(Editor *e, Buf *out) { if (as_set(e)) buf_add(out, e->late->html, e->late->n); else paras_html(e, &e->doc, 0, e->doc.n, out); }
void editor_selected_text(Editor *e, Buf *out) {
    if (!has_sel(e)) return;
    Paras v = doc_copy(e, sel_from(e), sel_to(e));
    paras_text(&v, 0, v.n, out);
    paras_free(&v);
}
void editor_selected_html(Editor *e, Buf *out) {
    if (!has_sel(e)) return;
    Paras v = doc_copy(e, sel_from(e), sel_to(e));
    paras_html(e, &v, 0, v.n, out);
    paras_free(&v);
}
bool editor_empty(Editor *e) { return !as_set(e) && e->doc.n == 1 && !at(e, 0)->n && at(e, 0)->kind != P_RULE; }
bool editor_late(const Editor *e) { return late_shown(e); }
bool editor_only_words(Editor *e) { if (!as_set(e) || !e->late->open) return false; late_end(e); return true; }
u64 editor_version(Editor *e) { return e->version; }
int editor_find(Editor *e, const char *needle, int from) {
    if (!needle || !*needle) return -1;
    Pos p = pos_of(e, from);
    for (int i = p.p; i < e->doc.n; i++) {
        const char *s = at(e, i)->s, *hit = str_ifind(s + (i == p.p ? p.b : 0), needle);
        if (!hit) continue;
        const char *h = hit, *nd = needle;
        while (*nd && *h) utf8_next(&nd, nd + strlen(nd)), utf8_next(&h, s + at(e, i)->n);
        set_sel(e, (Pos){i, (int)(hit - s)}, (Pos){i, (int)(h - s)});
        return offset_of(e, sel_from(e));
    }
    return -1;
}
int editor_word_before(Editor *e, char *out, int max, Rect *caret) {
    const Para *p = at(e, e->c.p);
    int b = e->c.b, from = b;
    if (caret) *caret = e->caret;
    while (from > 0) {
        u32 c = cp_before(p, from);
        bool sign = c == ':' || c == ';' || c == '@' || c == '/' || c == '#';
        if (!sign && c != '+' && c != '-' && c != '.' && class_before(p, from) != W_WORD) break;
        from = utf8_prev(p->s, from);
        if (sign) break;
    }
    int n = b - from;
    if (out && max > 0) {
        while (n >= max) from = utf8_after(p->s, p->n, from), n = b - from;
        memcpy(out, p->s + from, (size_t)n);
        out[n] = 0;
    }
    return n;
}
