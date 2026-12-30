// The cascade: sheets to rules, rules to elements, declarations to styles.
#include "html/style.h"
#include <math.h>

// ── Selectors ───────────────────────────────────────────────────
enum { M_TAG, M_ID, M_CLASS, M_ATTR, M_NTH, M_NTH_LAST, M_NTH_TYPE, M_LAST_TYPE, M_ROOT, M_EMPTY, M_LINK, M_NOT, M_CHECKED, M_OPEN, M_NEVER };
typedef struct Compound Compound;
typedef struct {
    u8 kind, op;     // op: attribute comparison, 0 present
    bool fold;
    u16 tag;
    int a, b;        // an+b
    const char *s, *v;
    Compound *not_;
} Match;
struct Compound { Match *m; int n; char comb; Compound *left; }; // comb: how left stands to this
typedef struct { Compound *right; u32 spec; int decl, ndecl, order; bool ua, opens; const char *body; int nbody; } Rule; // opens: once something is ticked

typedef struct { u64 key; int first; } Bucket;
typedef struct { int rule, next; } Link;
typedef struct { const char *s; size_t n; const char *media; bool ua; } Source;
typedef struct { u64 hash; int from, n; } Block;     // an inline style already read
typedef struct { u64 key; Style *st; } Interned;
struct Css {
    Arena *mem;         // of the document
    Arena rules;        // what follows from the sheets, for one state of the media
    Vec(Source) src;
    Vec(Rule) rule;
    Decls decls;
    Vars vars;
    Bucket *bucket; int nbucket;
    Vec(Link) links;
    int any;            // rules without a key
    u64 state, built;   // the media now, and when the rules were made
    bool ready, viewport, media_width;
    Block *blocks; int nblock, blockcap;
    Decls inl;
    Interned *styles; int nstyle, stylecap;
    Arena style_mem;
    int steps;          // selector work left for the letter
    bool openers, opening, open_seen; // there are rules that open something; only they are asked now; the selector being read is of one
};

enum { MAX_STEPS = 30000000 };

static bool ident(char c) { return (low(c) >= 'a' && low(c) <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || (u8)c >= 0x80 || c == '\\'; }

static const char *read_ident(Arena *mem, const char **s, const char *end, bool fold) {
    const char *p = *s;
    while (p < end && ident(*p)) p += *p == '\\' && p + 1 < end ? 2 : 1;
    char *out = arena_alloc(mem, (size_t)(p - *s) + 1), *o = out;
    for (const char *q = *s; q < p; q++) {
        if (*q == '\\') { if (++q >= p) break; }
        *o++ = fold ? low(*q) : *q;
    }
    *s = p;
    return out;
}
static void nth(const char *s, const char *e, int *a, int *b) {
    char t[32];
    int n = 0;
    for (; s < e && n < 31; s++) if (!space(*s)) t[n++] = low(*s);
    t[n] = 0;
    if (!strcmp(t, "odd")) { *a = 2; *b = 1; return; }
    if (!strcmp(t, "even")) { *a = 2; *b = 0; return; }
    char *x = strchr(t, 'n');
    if (!x) { *a = 0; *b = (int)CLAMP(strtol(t, NULL, 10), -100000, 100000); return; }
    *b = x[1] ? (int)CLAMP(strtol(x + 1, NULL, 10), -100000, 100000) : 0;
    *x = 0;
    *a = !*t || !strcmp(t, "+") ? 1 : !strcmp(t, "-") ? -1 : (int)CLAMP(strtol(t, NULL, 10), -100000, 100000);
}
static Compound *selector(Css *c, const char *s, const char *end, u32 *spec, int depth) {
    Compound *cur = NULL;
    char comb = 0;
    int parts = 0;
    while (s < end) {
        bool gap = false;
        while (s < end && space(*s)) s++, gap = true;
        if (s >= end) break;
        if (*s == '>' || *s == '+' || *s == '~') {
            if (comb && comb != ' ') return NULL;
            comb = *s++;
            continue;
        }
        if (cur && !comb) { if (!gap) return NULL; comb = ' '; }
        if (++parts > 32) return NULL;
        Match m[12];
        int n = 0;
        while (s < end && !space(*s) && *s != '>' && *s != '+' && *s != '~') {
            Match x = {0};
            if (*s == '*') { s++; continue; }
            if (*s == '#' || *s == '.') {
                bool id = *s++ == '#';
                if (s >= end || !ident(*s)) return NULL;
                x.kind = id ? M_ID : M_CLASS;
                x.s = read_ident(&c->rules, &s, end, false);
                *spec += id ? 1 << 20 : 1 << 10;
            } else if (*s == '[') {
                x.kind = M_ATTR;
                s++;
                while (s < end && space(*s)) s++;
                x.s = read_ident(&c->rules, &s, end, true);
                while (s < end && space(*s)) s++;
                if (s < end && *s != ']') {
                    x.op = (u8)*s;
                    if (*s != '=') s++;
                    if (s >= end || *s != '=') return NULL;
                    s++;
                    while (s < end && space(*s)) s++;
                    if (s < end && (*s == '"' || *s == '\'')) {
                        const char *e = memchr(s + 1, *s, (size_t)(end - s - 1));
                        if (!e) return NULL;
                        x.v = arena_strndup(&c->rules, s + 1, (size_t)(e - s - 1));
                        s = e + 1;
                    } else x.v = read_ident(&c->rules, &s, end, false);
                    while (s < end && *s != ']') { if (low(*s) == 'i') x.fold = true; s++; }
                }
                if (s >= end) return NULL;
                s++;
                *spec += 1 << 10;
            } else if (*s == ':') {
                bool element = s + 1 < end && s[1] == ':';
                s += element ? 2 : 1;
                const char *name = read_ident(&c->rules, &s, end, true), *a0 = NULL, *a1 = NULL;
                if (s < end && *s == '(') {
                    int d = 0;
                    a0 = s + 1;
                    for (; s < end; s++) if (*s == '(') d++; else if (*s == ')' && !--d) break;
                    if (s >= end) return NULL;
                    a1 = s++;
                }
                *spec += 1 << 10;
                x.b = 1;
                if (element) x.kind = M_NEVER; // ::before and friends have no box here
                else if (!strcmp(name, "first-child")) x.kind = M_NTH;
                else if (!strcmp(name, "last-child")) x.kind = M_NTH_LAST;
                else if (!strcmp(name, "only-child")) { x.kind = M_NTH; m[n++] = x; x.kind = M_NTH_LAST; }
                else if (!strcmp(name, "first-of-type")) x.kind = M_NTH_TYPE;
                else if (!strcmp(name, "last-of-type")) x.kind = M_LAST_TYPE;
                else if (a0 && !strcmp(name, "nth-child")) x.kind = M_NTH, nth(a0, a1, &x.a, &x.b);
                else if (a0 && !strcmp(name, "nth-last-child")) x.kind = M_NTH_LAST, nth(a0, a1, &x.a, &x.b);
                else if (a0 && !strcmp(name, "nth-of-type")) x.kind = M_NTH_TYPE, nth(a0, a1, &x.a, &x.b);
                else if (!strcmp(name, "root")) x.kind = M_ROOT;
                else if (!strcmp(name, "empty")) x.kind = M_EMPTY;
                else if (!strcmp(name, "link") || !strcmp(name, "any-link")) x.kind = M_LINK;
                else if (a0 && !strcmp(name, "not") && depth < 2 && !memchr(a0, ',', (size_t)(a1 - a0))) {
                    x.kind = M_NOT;
                    *spec -= 1 << 10;
                    x.not_ = selector(c, a0, a1, spec, depth + 1);
                    if (!x.not_) return NULL;
                } else if (!depth && (!strcmp(name, "checked") || !strcmp(name, "target"))) x.kind = M_OPEN, x.a = *name == 'c', c->open_seen = true;
                else if (!strcmp(name, "checked")) x.kind = M_CHECKED;
                else x.kind = M_NEVER; // :hover, :visited and what we do not know
            } else if (ident(*s)) {
                x.kind = M_TAG;
                x.s = read_ident(&c->rules, &s, end, true);
                x.tag = T_OTHER;
                for (int t = T_OTHER + 1; t < T_COUNT; t++) {
                    static const char *known[T_COUNT];
                    if (!known[t]) { Node probe = {.tag = (u16)t}; known[t] = tag_name(&probe); }
                    if (!strcmp(known[t], x.s)) { x.tag = (u16)t; break; }
                }
                *spec += 1;
            } else return NULL;
            if (n >= COUNT(m) - 1) return NULL;
            m[n++] = x;
        }
        Compound *k = arena_alloc(&c->rules, sizeof *k);
        k->n = n;
        k->m = arena_alloc(&c->rules, (size_t)MAX(n, 1) * sizeof *m);
        if (n) memcpy(k->m, m, (size_t)n * sizeof *m);
        k->left = cur;
        k->comb = cur ? comb : 0;
        cur = k;
        comb = 0;
    }
    return comb && comb != ' ' ? NULL : cur;
}

static bool has_word(const char *list, const char *w) {
    size_t n = strlen(w);
    for (const char *s = list; n && (s = strstr(s, w)); s++)
        if ((s == list || space(s[-1])) && (!s[n] || space(s[n]))) return true;
    return false;
}
static int place(const Node *n, bool type, bool last) { // counting from 1
    if (!type) {
        int at = node_nth((Node *)n);
        return last && n->parent ? n->parent->kids - at + 1 : at;
    }
    int k = 1;
    for (const Node *s = last ? n->next : n->prev; s && k < 1000; s = last ? s->next : s->prev)
        if (s->tag != T_TEXT && s->tag != T_toggle && s->tag == n->tag && (s->tag != T_OTHER || str_eq(s->text, n->text))) k++;
    return k;
}
static bool matches(Css *c, const Compound *k, const Node *n);
static bool match_one(Css *c, const Match *m, const Node *n) {
    const char *v;
    switch (m->kind) {
    case M_TAG: return m->tag == n->tag && (m->tag != T_OTHER || str_eq(n->text, m->s));
    case M_ID: v = attr_get(n, A_id); return v && !strcmp(v, m->s);
    case M_CLASS: v = attr_get(n, A_class); return v && has_word(v, m->s);
    case M_ATTR: {
        v = attr_named(n, m->s);
        if (!v) return false;
        if (!m->op) return true;
        size_t a = strlen(v), b = strlen(m->v);
        switch (m->op) {
        case '=': return m->fold ? str_ieq(v, m->v) : !strcmp(v, m->v);
        case '~': return has_word(v, m->v);
        case '|': return !strncmp(v, m->v, b) && (!v[b] || v[b] == '-');
        case '^': return b && !strncmp(v, m->v, b);
        case '$': return b && a >= b && !strcmp(v + a - b, m->v);
        case '*': return b && (m->fold ? find_ci(v, v + a, m->v) != NULL : strstr(v, m->v) != NULL);
        default: return false;
        }
    }
    case M_NTH: case M_NTH_LAST: case M_NTH_TYPE: case M_LAST_TYPE: {
        int i = place(n, m->kind == M_NTH_TYPE || m->kind == M_LAST_TYPE, m->kind == M_NTH_LAST || m->kind == M_LAST_TYPE) - m->b;
        return m->a ? i % m->a == 0 && i / m->a >= 0 : i == 0;
    }
    case M_ROOT: return n->tag == T_html;
    case M_EMPTY: return !n->first;
    case M_LINK: return n->tag == T_a && attr_get(n, A_href);
    case M_NOT: return !matches(c, m->not_, n);
    case M_CHECKED: return n->tag == T_input && attr_named(n, "checked");
    case M_OPEN: return m->a ? n->tag == T_input && (c->opening || attr_named(n, "checked")) : c->opening; // ticked from the start, or once somebody could
    default: return false;
    }
}
// Going up, the first ancestor that fits is as good as any: when the rest fails
// from there because the ancestors run out, a higher one cannot help (HOPELESS)
enum { NO, YES, HOPELESS };
static int match_from(Css *c, const Compound *k, const Node *n) {
    if (--c->steps < 0) return HOPELESS;
    for (int i = 0; i < k->n; i++) if (!match_one(c, &k->m[i], n)) return NO;
    if (!k->left) return YES;
    switch (k->comb) {
    case '>': return n->parent ? match_from(c, k->left, n->parent) : HOPELESS;
    case ' ':
        for (const Node *p = n->parent; p; p = p->parent) {
            int r = match_from(c, k->left, p);
            if (r != NO) return r;
        }
        return HOPELESS;
    default:
        for (const Node *p = n->prev; p; p = p->prev) {
            if (p->tag == T_TEXT || p->tag == T_toggle) continue;
            int r = match_from(c, k->left, p);
            if (r != NO || k->comb == '+') return r;
        }
        return NO;
    }
}
static bool matches(Css *c, const Compound *k, const Node *n) { return match_from(c, k, n) == YES; }

// ── Media ───────────────────────────────────────────────────────
static bool media_feature(Css *c, const char *s, const char *e, const StyleEnv *env) { // what is between the brackets
    while (s < e && space(*s)) s++;
    while (e > s && space(e[-1])) e--;
    const char *op = s;
    while (op < e && *op != ':' && *op != '<' && *op != '>' && *op != '=') op++;
    char name[48];
    int n = 0;
    for (const char *p = s; p < op && n < 47; p++) if (!space(*p)) name[n++] = low(*p);
    name[n] = 0;
    if (op < e && *op != ':') { // (width <= 600px)
        c->media_width = true;
        char o = *op++;
        bool eq = op < e && *op == '=';
        if (eq) op++;
        const char *v = op;
        while (op < e && *op != '<' && *op != '>') op++; // (400px < width < 600px)
        float w = env->width;
        bool ok = true;
        const char *num = !strcmp(name, "width") ? v : s;
        Len l = len_parse(num, (size_t)((num == v ? op : v - 1 - eq) - num));
        float px = l.px + l.num + (l.em + l.rem) * 16;
        if (l.kind < L_LEN) return false;
        if (num == s) o = o == '<' ? '>' : o == '>' ? '<' : o;
        ok = o == '<' ? w < px || (eq && w <= px) : o == '>' ? w > px || (eq && w >= px) : w == px;
        if (op < e && num == s) {
            char o2 = *op++;
            bool eq2 = op < e && *op == '=';
            if (eq2) op++;
            l = len_parse(op, (size_t)(e - op));
            px = l.px + l.num + (l.em + l.rem) * 16;
            ok = ok && l.kind >= L_LEN && (o2 == '<' ? w < px || (eq2 && w <= px) : w > px || (eq2 && w >= px));
        }
        return ok;
    }
    const char *v = op < e ? op + 1 : e;
    while (v < e && space(*v)) v++;
    if (!strcmp(name, "prefers-color-scheme")) return (e - v == 4 && find_ci(v, e, "dark")) == env->dark;
    bool min = str_starts(name, "min-"), max = str_starts(name, "max-");
    const char *f = name + (min || max ? 4 : 0);
    if (!strcmp(f, "width") || !strcmp(f, "device-width")) {
        c->media_width = true;
        Len l = len_parse(v, (size_t)(e - v));
        if (l.kind < L_LEN) return op >= e;
        float px = l.px + l.num + (l.em + l.rem) * 16;
        return min ? env->width >= px : max ? env->width <= px : fabsf(env->width - px) < 0.5f;
    }
    if (!strcmp(f, "height") || !strcmp(f, "device-height")) return min;
    if (strstr(name, "device-pixel-ratio") || !strcmp(f, "resolution")) { // two pixels to one, as most screens
        Len l = len_parse(v, (size_t)(e - v));
        return l.kind == L_BAD || (strstr(name, "max-") ? l.num >= 2 : l.num <= 2);
    }
    if (!strcmp(name, "orientation")) return (find_ci(v, e, "landscape") != NULL) == (env->width > 700);
    if (!strcmp(name, "hover") || !strcmp(name, "any-hover")) return find_ci(v, e, "none") == NULL;
    if (!strcmp(name, "pointer") || !strcmp(name, "any-pointer")) return find_ci(v, e, "coarse") == NULL;
    if (!strcmp(name, "color")) return true;
    if (!strcmp(name, "prefers-reduced-motion")) return find_ci(v, e, "reduce") != NULL;
    return false; // -moz-, -ms- and what aims at other programs
}
static bool media_match(Css *c, const char *s, const char *end, const StyleEnv *env) {
    bool any = false, empty = true;
    while (s < end) {
        const char *e = s;
        int d = 0;
        for (; e < end && (*e != ',' || d); e++) d += *e == '(' ? 1 : *e == ')' ? -1 : 0;
        bool ok = true, not_ = false, seen = false, either = false;
        while (s < e) {
            while (s < e && space(*s)) s++;
            if (s >= e) break;
            if (*s == '(') {
                const char *b = ++s;
                int k = 1;
                for (; s < e && k; s++) k += *s == '(' ? 1 : *s == ')' ? -1 : 0;
                bool f = media_feature(c, b, k ? s : s - 1, env);
                ok = either ? ok || f : ok && f;
                either = false;
                seen = true;
                continue;
            }
            const char *w = s;
            while (s < e && !space(*s) && *s != '(') s++;
            char t[24];
            int n = 0;
            for (const char *p = w; p < s && n < 23; p++) t[n++] = low(*p);
            t[n] = 0;
            seen = true;
            if (!strcmp(t, "not")) not_ = true;
            else if (!strcmp(t, "or")) either = true;
            else if (strcmp(t, "only") && strcmp(t, "and")) ok = ok && (!strcmp(t, "all") || !strcmp(t, "screen"));
        }
        if (seen) empty = false, any |= ok != not_;
        s = e < end ? e + 1 : end;
    }
    return any || empty;
}

// ── Sheets ──────────────────────────────────────────────────────
static const char *block_end(const char *s, const char *end) { // s behind the '{'; the matching '}'
    int d = 1;
    char q = 0;
    for (; s < end; s++) {
        if (q) { if (*s == q || *s == '\n') q = 0; else if (*s == '\\' && s + 1 < end) s++; continue; }
        if (*s == '"' || *s == '\'') q = *s;
        else if (*s == '/' && s + 1 < end && s[1] == '*') {
            s += 2;
            while (s + 1 < end && !(s[0] == '*' && s[1] == '/')) s++;
            if (s + 1 < end) s++;
        } else if (*s == '{') d++;
        else if (*s == '}' && !--d) return s;
    }
    return end;
}
enum { PASS_MEDIA, PASS_VARS, PASS_RULES };
static void walk_sheet(Css *c, const char *s, const char *end, const StyleEnv *env, bool ua, int pass, int depth) {
    while (s < end) {
        if (space(*s) || *s == '}' || *s == ';') { s++; continue; }
        if (end - s >= 2 && s[0] == '/' && s[1] == '*') {
            for (s += 2; s < end && !(s[0] == '*' && s + 1 < end && s[1] == '/');) s++;
            s = MIN(s + 2, end);
            continue;
        }
        if (end - s >= 4 && !memcmp(s, "<!--", 4)) { s += 4; continue; }
        if (end - s >= 3 && !memcmp(s, "-->", 3)) { s += 3; continue; }
        const char *head = s;
        char q = 0;
        while (s < end && (q || (*s != '{' && !(*s == ';' && *head == '@')))) {
            if (q) { if (*s == q) q = 0; }
            else if (*s == '"' || *s == '\'') q = *s;
            else if (*s == '}') break;
            s++;
        }
        if (s >= end) return;
        if (*s == '}' || *s == ';') { s++; continue; }
        const char *hend = s++, *body = s;
        s = block_end(body, end);
        const char *bend = s;
        if (s < end) s++;
        if (*head == '@') {
            bool media = hend - head > 6 && find_ci(head, head + 6, "@media");
            bool plain = (hend - head > 9 && find_ci(head, head + 9, "@supports") && !find_ci(head, hend, "not")) ||
                         (hend - head >= 6 && find_ci(head, head + 6, "@layer"));
            if (depth > 4 || (!media && !plain)) continue;
            bool on = !media || media_match(c, head + 6, hend, env);
            if (pass == PASS_MEDIA) c->state = c->state * 31 + on + 1;
            if (on || pass == PASS_MEDIA) walk_sheet(c, body, bend, env, ua, pass, depth + 1);
            continue;
        }
        if (pass == PASS_MEDIA) continue;
        if (pass == PASS_VARS) {
            const char *p = body, *name, *val;
            size_t nn, vn;
            bool imp;
            const char *dash = body;
            while ((dash = memchr(dash, '-', (size_t)(bend - dash))) && !(dash + 1 < bend && dash[1] == '-')) dash++;
            if (dash) while (decl_next(&p, bend, &name, &nn, &val, &vn, &imp))
                if (nn > 2 && name[0] == '-' && name[1] == '-' && c->vars.n < 2000)
                    vec_push(&c->vars, ((Var){arena_strndup(&c->rules, name, nn), arena_strndup(&c->rules, val, vn)}));
            continue;
        }
        int from = c->decls.n;
        decls_parse(&c->rules, &c->vars, body, (size_t)(bend - body), &c->decls);
        int n = c->decls.n - from;
        if (!n) continue;
        for (const char *a = head; a < hend && c->rule.n < MAX_RULES;) {
            const char *e = a;
            int d = 0;
            for (; e < hend && (*e != ',' || d > 0); e++) d += *e == '(' || *e == '[' ? 1 : *e == ')' || *e == ']' ? -1 : 0;
            u32 spec = 0;
            c->open_seen = false;
            Compound *k = selector(c, a, e, &spec, 0);
            if (k) vec_push(&c->rule, ((Rule){k, spec, from, n, c->rule.n, ua, c->open_seen, body, (int)(bend - body)})), c->openers |= c->open_seen;
            a = e + 1;
        }
    }
}

Css *css_new(Arena *mem) {
    Css *c = xcalloc(1, sizeof *c);
    c->mem = mem;
    return c;
}
static void forget_styles(Css *c) {
    arena_free(&c->style_mem);
    free(c->styles);
    c->styles = NULL;
    c->nstyle = c->stylecap = 0;
}
void css_free(Css *c) {
    if (!c) return;
    forget_styles(c);
    arena_free(&c->rules);
    vec_free(&c->src);
    vec_free(&c->rule);
    vec_free(&c->decls);
    vec_free(&c->vars);
    vec_free(&c->links);
    vec_free(&c->inl);
    free(c->bucket);
    free(c->blocks);
    free(c);
}
void css_add(Css *c, const char *s, size_t n, const char *media, bool ua) {
    vec_push(&c->src, ((Source){s, MIN(n, (size_t)2 << 20), media, ua}));
    c->ready = false;
}
u64 css_media_state(Css *c, const StyleEnv *env) {
    c->state = env->dark + 1u;
    for (int i = 0; i < c->src.n; i++) {
        const Source *s = &c->src.v[i];
        bool on = !s->media || media_match(c, s->media, s->media + strlen(s->media), env);
        c->state = c->state * 31 + on + 1;
        if (!s->ua) walk_sheet(c, s->s, s->s + s->n, env, s->ua, PASS_MEDIA, 0);
    }
    return c->state;
}
bool css_uses_viewport(Css *c) { return c->viewport; }

#define KEY_SEED(kind) ((u64)(kind) * 0x9E3779B97F4A7C15u + 77) // far apart: the seed is mixed with the first bytes
static u64 key_of(int kind, const char *s) { return hash_bytes(s, strlen(s), KEY_SEED(kind)) | 1; }
static int *bucket_at(Css *c, u64 key, bool make) {
    u32 h = (u32)(key >> 20) & (u32)(c->nbucket - 1);
    for (; c->bucket[h].key; h = (h + 1) & (u32)(c->nbucket - 1)) if (c->bucket[h].key == key) return &c->bucket[h].first;
    if (!make) return NULL;
    c->bucket[h] = (Bucket){key, -1};
    return &c->bucket[h].first;
}
static void prepare(Css *c, const StyleEnv *env) { // rules for this state of the media
    if (css_media_state(c, env) == c->built && c->ready) return;
    c->built = c->state;
    arena_reset(&c->rules);
    c->rule.n = c->decls.n = c->vars.n = c->links.n = c->inl.n = 0;
    free(c->blocks);
    c->blocks = NULL;
    c->nblock = c->blockcap = 0;
    c->viewport = c->openers = false;
    for (int pass = PASS_VARS; pass <= PASS_RULES; pass++)
        for (int i = 0; i < c->src.n; i++) {
            const Source *s = &c->src.v[i];
            if (!s->media || media_match(c, s->media, s->media + strlen(s->media), env)) walk_sheet(c, s->s, s->s + s->n, env, s->ua, pass, 0);
        }
    for (int i = 0; i < c->decls.n && !c->viewport; i++) c->viewport = uses_viewport(&c->decls.v[i]);
    free(c->bucket);
    c->nbucket = 64;
    while (c->nbucket < c->rule.n * 2) c->nbucket *= 2;
    c->bucket = xcalloc((size_t)c->nbucket, sizeof *c->bucket);
    c->any = -1;
    for (int i = 0; i < c->rule.n; i++) {
        const Compound *k = c->rule.v[i].right;
        u64 key = 0;
        bool never = false;
        for (int want = M_TAG; want <= M_CLASS; want++) // the most telling part last: tag, id, class
            for (int m = 0; m < k->n; m++) if (k->m[m].kind == want) key = key_of(want, k->m[m].s);
        for (int m = 0; m < k->n; m++) never |= k->m[m].kind == M_NEVER;
        if (never) continue;
        int *head = key ? bucket_at(c, key, true) : &c->any;
        vec_push(&c->links, ((Link){i, *head}));
        *head = c->links.n - 1;
    }
    c->ready = true;
}

// ── Values into styles ──────────────────────────────────────────
#define F(p, f, inh) [p] = {offsetof(Style, f), sizeof((Style *)0)->f, inh}
static const struct { u16 at, size; bool inherited; } fields[P_COUNT] = {
    F(P_COLOR, color, 1), F(P_SIZE, size, 1), F(P_FAMILY, family, 1), F(P_WEIGHT, weight, 1), F(P_ITALIC, italic, 1), F(P_LINE, line, 1),
    F(P_TRACK, track, 1), F(P_WORD, word, 1), F(P_INDENT, indent, 1), F(P_ALIGN, align, 1), F(P_TRANSFORM, transform, 1), F(P_WS, ws, 1),
    F(P_WBREAK, wbreak, 1), F(P_DIR, dir, 1), F(P_LIST, list, 1), F(P_LIST_POS, list_inside, 1), F(P_VISIBILITY, hidden, 1),
    F(P_COLLAPSE, collapse, 1), F(P_SPACING, spacing_h, 1), F(P_EMPTY, empty_hide, 1), F(P_TABULAR, tabular, 1), F(P_DISPLAY, display, 0), F(P_FLOAT, floats, 0),
    F(P_CLEAR, clear, 0), F(P_POSITION, position, 0), F(P_VALIGN, valign, 0), F(P_OVERFLOW, clip, 0), F(P_BOX, border_box, 0),
    F(P_TABLE_LAYOUT, fixed_table, 0), F(P_DECO, deco, 0), F(P_DECO_COLOR, deco_color, 0), F(P_OPACITY, opacity, 0), F(P_WIDTH, width, 0),
    F(P_HEIGHT, height, 0), F(P_MIN_W, min_w, 0), F(P_MIN_H, min_h, 0), F(P_MAX_W, max_w, 0), F(P_MAX_H, max_h, 0),
    F(P_MARGIN_T, margin[0], 0), F(P_MARGIN_R, margin[1], 0), F(P_MARGIN_B, margin[2], 0), F(P_MARGIN_L, margin[3], 0),
    F(P_PAD_T, pad[0], 0), F(P_PAD_R, pad[1], 0), F(P_PAD_B, pad[2], 0), F(P_PAD_L, pad[3], 0), F(P_BW_T, bwidth[0], 0),
    F(P_BW_R, bwidth[1], 0), F(P_BW_B, bwidth[2], 0), F(P_BW_L, bwidth[3], 0), F(P_BS_T, bstyle[0], 0), F(P_BS_R, bstyle[1], 0),
    F(P_BS_B, bstyle[2], 0), F(P_BS_L, bstyle[3], 0), F(P_BC_T, bcolor[0], 0), F(P_BC_R, bcolor[1], 0), F(P_BC_B, bcolor[2], 0),
    F(P_BC_L, bcolor[3], 0), F(P_RADIUS_TL, radius[0], 0), F(P_RADIUS_TR, radius[1], 0), F(P_RADIUS_BR, radius[2], 0),
    F(P_RADIUS_BL, radius[3], 0), F(P_INSET_T, inset[0], 0), F(P_INSET_R, inset[1], 0), F(P_INSET_B, inset[2], 0), F(P_INSET_L, inset[3], 0),
    F(P_BG, bg, 0), F(P_BG_IMAGE, bg_url, 0), F(P_BG_SIZE, bg_size, 0), F(P_BG_REPEAT, bg_repeat_x, 0), F(P_BG_POS, bg_x, 0),
    F(P_SHADOW, has_shadow, 0), F(P_FDIR, fdir, 0), F(P_FWRAP, fwrap, 0), F(P_JUSTIFY, justify, 0), F(P_ITEMS, items, 0),
    F(P_SELF, self, 0), F(P_GROW, grow, 0), F(P_SHRINK, shrink, 0), F(P_BASIS, basis, 0), F(P_ORDER, forder, 0), F(P_GAP_X, gap_x, 0),
    F(P_GAP_Y, gap_y, 0), F(P_GRID, grid, 0), F(P_SPAN, span, 0), F(P_CUT, cut, 0),
};
#undef F
typedef struct {
    Style *st;
    const Style *parent, *root;
    const StyleEnv *env;
    float root_size;
    bool ua;
    u32 bc_set;      // borders with a colour of their own
    u8 own_deco;
    bool ua_start;   // the browser's own indent, which stands where lines begin
} Apply;

static float px_of(const Apply *a, Len l, float em) { // everything but the share
    float z = a->env->zoom;
    return (l.px + l.rem * 16 + (l.vw * a->env->width + l.vh * 800) / 100) * z + l.em * em;
}
// Of type: who made the text larger in the settings (150 %) means the letters too that bring sizes of their own. Widths and pictures stay
static float grown_of(const Apply *a, Len l, float em, float k) { return px_of(a, l, 0) * k + l.em * em; }
static float shrinks(const StyleEnv *e) { return e->body.grown > 0 ? MIN(e->body.grown, 1) : 1; }
// Small print can be read as it is, and no smaller (500): below 100 % it stays, and nothing becomes smaller than that
static void size_is(Style *st, const StyleEnv *e, float whole) {
    float k = shrinks(e);
    st->whole = CLAMP(whole, 0, 400);
    st->size = k < 1 ? MAX(st->whole * k, MIN(st->whole, 12 * e->zoom)) : st->whole;
}
static float line_grown(const Style *st, const StyleEnv *e) { return shrinks(e) < 1 ? st->whole > 0 ? st->size / st->whole : 1 : e->body.grown > 0 ? e->body.grown : 1; } // its line goes with it
// A button is often made of a height and a line of the same height. When the type grows, its line must not grow out of the box, or
// the words slide down and are cut: it stays as high as the box, which has room for them, and for a second line the box itself grows
static void line_in_box(Style *st, float grown) {
    if (grown <= 0 || grown == 1 || !st->height.kind || st->height.pct || st->line_kind != LH_PX || st->line <= 0) return;
    float room = st->height.px, was = st->line / grown;
    if (st->border_box) for (int i = TOP; i <= BOTTOM; i += BOTTOM - TOP) room -= st->bwidth[i] + (st->pad[i].pct ? 0 : st->pad[i].px);
    if (was > room + .5f) return; // it did not lie in it before
    if (grown < 1) { if (was > room - .5f) st->line = was; return; }
    st->line = MAX(MIN(st->line, MAX(room, was)), MIN(st->line, st->size * 1.15f));
    if (st->clip) return; // whoever cuts off means it: words that only the list of letters shows, mostly
    if (!st->min_h.kind || (!st->min_h.pct && st->min_h.px < st->height.px)) st->min_h = st->height;
    st->height = (Dim){0};
}
static Dim dim_of(const Apply *a, Len l) {
    if (l.kind == L_AUTO) return (Dim){0};
    return (Dim){px_of(a, l, a->st->size), l.pct, D_LEN};
}
static void set_size(Apply *a, const Decl *d) {
    const float own = a->env->body.size / shrinks(a->env), parent = a->parent ? a->parent->whole : own * a->env->zoom;
    if (d->mode) { size_is(a->st, a->env, parent); return; }
    const bool ours = d->kw && a->env->reader; // our size, which has grown already
    float v = d->u.len.kind == L_AUTO ? parent : (ours ? px_of(a, d->u.len, parent) : grown_of(a, d->u.len, parent, MAX(a->env->body.grown, 1))) + d->u.len.pct / 100 * parent;
    if (ours) v *= own / 16;
    size_is(a->st, a->env, v);
}
static void apply(Apply *a, const Decl *d) {
    Style *st = a->st;
    int p = d->prop;
    if (d->mode) {
        bool inh = d->mode == V_INHERIT || (d->mode == V_UNSET && fields[p].inherited);
        const Style *from = inh && a->parent ? a->parent : a->root;
        if (p >= P_BC_T && p <= P_BC_L) { a->bc_set &= ~(1u << (p - P_BC_T)); return; }
        if (p == P_COLOR) {
            st->color = from->ink_src;
            st->ink_auto = from->ink_auto;
            return;
        }
        if (p == P_BG) { st->bg = inh && a->parent ? a->parent->bg_src : 0; return; }
        if (p == P_DECO) { a->own_deco = 0; return; }
        memcpy((char *)st + fields[p].at, (const char *)from + fields[p].at, fields[p].size);
        if (p == P_LINE) st->line_kind = from->line_kind;
        if (p == P_BG_IMAGE) st->grad = NULL;
        return;
    }
    Len l = d->u.len;
    switch (p) {
    case P_COLOR:
        if (d->kw != COL_CURRENT) st->color = d->u.c, st->ink_auto = 0;
        break;
    case P_FAMILY: st->family = d->kw; break;
    case P_WEIGHT: st->weight = (u16)(d->kw <= 100 ? d->kw * 10 : a->parent ? (d->kw == 102 ? (a->parent->weight < 600 ? 700 : 900) : (a->parent->weight > 600 ? 400 : 300)) : 400); break;
    case P_ITALIC: st->italic = d->kw; break;
    case P_LINE:
        st->line_kind = d->kw;
        st->line = d->kw == LH_FACTOR ? l.num : grown_of(a, l, st->size, line_grown(st, a->env)) + l.pct / 100 * st->size;
        break;
    case P_TRACK: st->track = CLAMP(px_of(a, l, st->size), -50, 100); break;
    case P_WORD: st->word = CLAMP(px_of(a, l, st->size), -50, 200); break;
    case P_INDENT: st->indent = CLAMP(px_of(a, l, st->size), -2000, 2000); break;
    case P_ALIGN: st->align = d->kw; break;
    case P_TRANSFORM: st->transform = d->kw; break;
    case P_WS: st->ws = d->kw; break;
    case P_WBREAK: if (d->kw != WB_NORMAL || st->wbreak != WB_BREAK_ALL) st->wbreak = d->kw; break;
    case P_DIR: st->dir = d->kw; st->dir_auto = 0; break;
    case P_LIST: st->list = d->kw; break;
    case P_LIST_POS: st->list_inside = d->kw; break;
    case P_VISIBILITY: st->hidden = d->kw; break;
    case P_COLLAPSE: st->collapse = d->kw; break;
    case P_SPACING: st->spacing_h = d->pair[0].px * a->env->zoom; st->spacing_v = d->pair[1].px * a->env->zoom; break;
    case P_EMPTY: st->empty_hide = d->kw; break;
    case P_TABULAR: st->tabular = d->kw; break;
    case P_DISPLAY: st->display = d->kw; st->gridded = d->kw2; break;
    case P_FLOAT: st->floats = d->kw; break;
    case P_CLEAR: st->clear = d->kw; break;
    case P_POSITION: st->position = d->kw; break;
    case P_VALIGN: st->valign = d->kw; if (d->kw == VA_LEN) st->valign_len = dim_of(a, l); break;
    case P_OVERFLOW: st->clip = d->kw; break;
    case P_BOX: st->border_box = d->kw; break;
    case P_TABLE_LAYOUT: st->fixed_table = d->kw; break;
    case P_DECO: a->own_deco = d->kw; break;
    case P_DECO_COLOR: st->deco_color = d->kw == COL_CURRENT ? 0 : d->u.c; break;
    case P_OPACITY: st->opacity = CLAMP(l.num, 0, 1); break;
    case P_WIDTH: st->width = dim_of(a, l); break;
    case P_HEIGHT: st->height = dim_of(a, l); break;
    case P_MIN_W: st->min_w = dim_of(a, l); break;
    case P_MIN_H: st->min_h = dim_of(a, l); break;
    case P_MAX_W: st->max_w = dim_of(a, l); break;
    case P_MAX_H: st->max_h = dim_of(a, l); break;
    case P_MARGIN_T: st->margin[0] = dim_of(a, l); st->quirk_mt = a->ua; break;
    case P_MARGIN_B: st->margin[2] = dim_of(a, l); st->quirk_mb = a->ua; break;
    case P_MARGIN_R: case P_MARGIN_L: st->margin[p - P_MARGIN_T] = dim_of(a, l); break;
    case P_PAD_T: case P_PAD_R: case P_PAD_B: case P_PAD_L: { // never negative
        Dim v = dim_of(a, l);
        if (v.px >= 0 && v.pct >= 0) st->pad[p - P_PAD_T] = v;
        if (p == P_PAD_L) a->ua_start = a->ua;
        break;
    }
    case P_BW_T: case P_BW_R: case P_BW_B: case P_BW_L: st->bwidth[p - P_BW_T] = CLAMP(px_of(a, l, st->size), 0, 500); break;
    case P_BS_T: case P_BS_R: case P_BS_B: case P_BS_L: st->bstyle[p - P_BS_T] = d->kw; break;
    case P_BC_T: case P_BC_R: case P_BC_B: case P_BC_L:
        st->bcolor[p - P_BC_T] = d->u.c;
        if (d->kw == COL_CURRENT) a->bc_set &= ~(1u << (p - P_BC_T)); else a->bc_set |= 1u << (p - P_BC_T);
        break;
    case P_RADIUS_TL: case P_RADIUS_TR: case P_RADIUS_BR: case P_RADIUS_BL: st->radius[p - P_RADIUS_TL] = dim_of(a, l); break;
    case P_INSET_T: case P_INSET_R: case P_INSET_B: case P_INSET_L: st->inset[p - P_INSET_T] = dim_of(a, l); break;
    case P_BG: st->bg = d->kw == COL_CURRENT ? st->color : d->u.c; break;
    case P_BG_IMAGE: st->bg_url = d->kw == 1 ? d->u.s : NULL; st->grad = d->kw == 2 ? d->u.g : NULL; break;
    case P_BG_SIZE:
        st->bg_size = d->kw;
        if (d->pair) st->bg_w = d->pair[0], st->bg_h = d->pair[1], st->bg_w.px *= a->env->zoom, st->bg_h.px *= a->env->zoom;
        break;
    case P_BG_REPEAT: st->bg_repeat_x = d->kw != 1 && d->kw != 3; st->bg_repeat_y = d->kw != 1 && d->kw != 2; break;
    case P_BG_POS: st->bg_x = d->pair[0]; st->bg_y = d->pair[1]; st->bg_x.px *= a->env->zoom; st->bg_y.px *= a->env->zoom; break;
    case P_SHADOW:
        st->has_shadow = d->kw;
        if (d->kw) {
            float z = a->env->zoom;
            st->shadow = (Shadow){d->u.sh.x * z, d->u.sh.y * z, d->u.sh.blur * z, d->u.sh.spread * z, d->u.sh.c};
        }
        break;
    case P_FDIR: st->fdir = d->kw >= 2; st->frev = d->kw & 1; break;
    case P_FWRAP: st->fwrap = d->kw != 0; break;
    case P_JUSTIFY: st->justify = d->kw; break;
    case P_ITEMS: st->items = d->kw; break;
    case P_SELF: st->self = d->kw; break;
    case P_GROW: st->grow = CLAMP(l.num, 0, 1e6f); break;
    case P_SHRINK: st->shrink = CLAMP(l.num, 0, 1e6f); break;
    case P_BASIS: st->basis = dim_of(a, l); break;
    case P_ORDER: st->forder = (i16)CLAMP(l.num, -30000, 30000); break;
    case P_GAP_X: st->gap_x = CLAMP(px_of(a, l, st->size), 0, 5000); break;
    case P_GRID: st->grid = d->kw; break;
    case P_SPAN: st->span = d->kw; break;
    case P_CUT: st->cut = d->kw; break;
    case P_GAP_Y: st->gap_y = CLAMP(px_of(a, l, st->size), 0, 5000); break;
    default: break;
    }
}

// ── Attributes that are styles ──────────────────────────────────
static void hint_len(Decls *out, int prop, const char *v) { // "600", "600px", "50%"
    while (space(*v)) v++;
    char *e;
    float f = strtof(v, &e);
    if (e == v || !(f >= 0) || f > 1e6f || (low(*v) >= 'a' && low(*v) <= 'z')) return;
    while (space(*e)) e++;
    Len l = {.kind = L_LEN};
    if (*e == '%') l.pct = f; else l.px = f;
    if (f == 0 && (prop == P_WIDTH || prop == P_HEIGHT) && *e == '%') return;
    vec_push(out, ((Decl){.prop = (u8)prop, .u.len = l}));
}
static void hint_kw(Decls *out, int prop, int kw) { vec_push(out, ((Decl){.prop = (u8)prop, .kw = (u8)kw})); }
static void hint_px(Decls *out, int prop, float px) { vec_push(out, ((Decl){.prop = (u8)prop, .u.len = {.kind = L_LEN, .px = px}})); }
static bool hint_color(Decls *out, int prop, const char *v) {
    Color c;
    size_t n = strlen(v);
    char t[8] = "#";
    if (!n) return false;
    if (!css_color(v, n, &c)) { // "ffffff" and worse
        int k = 0, z = 0;
        for (const char *s = v; *s && k < 6; s++) {
            if (space(*s) || *s == '#') continue;
            bool h = (*s >= '0' && *s <= '9') || (low(*s) >= 'a' && low(*s) <= 'f');
            t[++k] = h ? *s : (z++, '0');
        }
        if (z > 1 || (k != 3 && k != 6)) return false;
        if (!css_color(t, (size_t)k + 1, &c)) return false;
    }
    if (!(c >> 24)) return false;
    vec_push(out, ((Decl){.prop = (u8)prop, .u.c = c}));
    return true;
}
static int hint_align(const char *v) {
    return str_ieq(v, "left") ? 0 : str_ieq(v, "center") || str_ieq(v, "middle") || str_ieq(v, "absmiddle") ? 1 : str_ieq(v, "right") ? 2 : str_ieq(v, "justify") ? 3 : -1;
}
static void hints(const Node *n, Decls *out) {
    int tag = n->tag;
    bool cell = tag == T_td || tag == T_th;
    const Node *table = NULL;
    if (cell) for (table = n->parent; table && table->tag != T_table; table = table->parent) {}
    if (cell && table) {
        const char *v = attr_get(table, A_cellpadding), *b = attr_get(table, A_border);
        if (v) for (int p = P_PAD_T; p <= P_PAD_L; p++) hint_len(out, p, v);
        if (b && (!*b || atoi(b) > 0)) for (int s = 0; s < 4; s++) {
            hint_px(out, P_BW_T + s, 1);
            hint_kw(out, P_BS_T + s, BS_SOLID);
            const char *bc = attr_get(table, A_bordercolor);
            if (!bc || !hint_color(out, P_BC_T + s, bc)) vec_push(out, ((Decl){.prop = (u8)(P_BC_T + s), .u.c = 0xFF808080}));
        }
    }
    for (int i = 0; i < n->nattr; i++) {
        const char *v = n->attr[i].val;
        int a;
        switch (n->attr[i].id) {
        case A_width:
            if (tag == T_table || cell || tag == T_img || tag == T_col || tag == T_hr || tag == T_pre || tag == T_video) hint_len(out, P_WIDTH, v);
            break;
        case A_height: if (tag == T_table || cell || tag == T_img || tag == T_tr || tag == T_video) hint_len(out, P_HEIGHT, v); break;
        case A_bgcolor: hint_color(out, P_BG, v); break;
        case A_background: if (*v) { vec_push(out, ((Decl){.prop = P_BG_IMAGE, .kw = 1, .u.s = v})); } break;
        case A_text: if (tag == T_body) hint_color(out, P_COLOR, v); break;
        case A_color: if (tag == T_font) hint_color(out, P_COLOR, v); else if (tag == T_hr) hint_color(out, P_BG, v); break;
        case A_face: if (tag == T_font && (a = family_of(v, strlen(v))) >= 0) hint_kw(out, P_FAMILY, a); break;
        case A_size:
            if (tag == T_font) {
                static const float px[] = {10, 13, 16, 18, 24, 32, 48};
                while (space(*v)) v++;
                int s = atoi(*v == '+' ? v + 1 : v);
                if (*v == '+' || *v == '-') s += 3;
                if (s || *v == '+' || *v == '-') vec_push(out, ((Decl){.prop = P_SIZE, .kw = 1, .u.len = {.kind = L_LEN, .px = px[CLAMP(s, 1, 7) - 1]}}));
            } else if (tag == T_hr) hint_len(out, P_HEIGHT, v);
            break;
        case A_align:
            a = hint_align(v);
            if (a < 0) break;
            if (tag == T_table) {
                if (a == 1) for (int p = P_MARGIN_R; p <= P_MARGIN_L; p += 2) vec_push(out, ((Decl){.prop = (u8)p, .u.len.kind = L_AUTO}));
                else if (a < 3) hint_kw(out, P_FLOAT, a == 2 ? SIDE_RIGHT : SIDE_LEFT);
            } else if (tag == T_img) {
                if (a == 1) hint_kw(out, P_VALIGN, VA_MIDDLE);
                else if (a < 3) hint_kw(out, P_FLOAT, a == 2 ? SIDE_RIGHT : SIDE_LEFT);
            } else if (tag == T_hr) {
                if (a == 0 || a == 1) vec_push(out, ((Decl){.prop = P_MARGIN_R, .u.len.kind = L_AUTO}));
                if (a == 0) hint_px(out, P_MARGIN_L, 0);
                if (a == 2) hint_px(out, P_MARGIN_R, 0);
            } else if (tag == T_caption) { if (a < 3) hint_kw(out, P_ALIGN, AL_LEFT + a); }
            else hint_kw(out, P_ALIGN, a == 3 ? AL_JUSTIFY : AL_WK_LEFT + a);
            break;
        case A_valign:
            a = str_ieq(v, "top") ? VA_TOP : str_ieq(v, "middle") || str_ieq(v, "center") ? VA_MIDDLE : str_ieq(v, "bottom") ? VA_BOTTOM : str_ieq(v, "baseline") ? VA_BASELINE : -1;
            if (a >= 0) hint_kw(out, P_VALIGN, a);
            break;
        case A_border:
            if (tag == T_table || tag == T_img) {
                float w = *v ? strtof(v, NULL) : tag == T_table;
                if (!(w > 0) || w > 100) break;
                const char *bc = attr_get(n, A_bordercolor);
                for (int s = 0; s < 4; s++) {
                    hint_px(out, P_BW_T + s, w);
                    hint_kw(out, P_BS_T + s, BS_SOLID);
                    if (tag == T_table && (!bc || !hint_color(out, P_BC_T + s, bc))) vec_push(out, ((Decl){.prop = (u8)(P_BC_T + s), .u.c = 0xFF808080}));
                }
            }
            break;
        case A_cellspacing:
            if (tag == T_table) {
                static Dim pairs[33][2]; // small whole numbers, which is all there is
                int k = CLAMP(atoi(v), 0, 32);
                pairs[k][0].px = pairs[k][1].px = (float)k;
                vec_push(out, ((Decl){.prop = P_SPACING, .pair = pairs[k]}));
            }
            break;
        case A_nowrap: if (cell) hint_kw(out, P_WS, WS_NOWRAP); break;
        case A_dir:
            if (str_ieq(v, "rtl") || str_ieq(v, "ltr")) hint_kw(out, P_DIR, str_ieq(v, "rtl"));
            break;
        case A_hidden: hint_kw(out, P_DISPLAY, DISP_NONE); break;
        case A_clear: if (tag == T_br) hint_kw(out, P_CLEAR, str_ieq(v, "left") ? SIDE_LEFT : str_ieq(v, "right") ? SIDE_RIGHT : str_ieq(v, "none") ? SIDE_NONE : SIDE_BOTH); break;
        case A_hspace: if (tag == T_img) { hint_len(out, P_MARGIN_L, v); hint_len(out, P_MARGIN_R, v); } break;
        case A_vspace: if (tag == T_img) { hint_len(out, P_MARGIN_T, v); hint_len(out, P_MARGIN_B, v); } break;
        case A_type:
            if (tag == T_ul || tag == T_ol || tag == T_li)
                hint_kw(out, P_LIST, !strcmp(v, "a") ? LS_LOWER_ALPHA : !strcmp(v, "A") ? LS_UPPER_ALPHA : !strcmp(v, "i") ? LS_LOWER_ROMAN : !strcmp(v, "I") ? LS_UPPER_ROMAN :
                        !strcmp(v, "1") ? LS_DECIMAL : str_ieq(v, "circle") ? LS_CIRCLE : str_ieq(v, "square") ? LS_SQUARE : str_ieq(v, "none") ? LS_NONE : LS_DISC);
            break;
        default: break;
        }
    }
}

// ── From element to style ───────────────────────────────────────
static const char ua_sheet[] =
    "address,article,aside,blockquote,body,center,dd,details,dir,div,dl,dt,fieldset,figcaption,figure,footer,form,h1,h2,h3,h4,h5,h6,"
    "header,hr,html,legend,main,menu,nav,ol,p,pre,section,summary,ul{display:block}"
    "area,base,datalist,embed,head,iframe,link,meta,noembed,object,param,script,source,style,template,title,track,svg,xml{display:none}"
    "p{margin:1em 0}blockquote{margin:1em 40px}figure{margin:1em 40px}dl{margin:1em 0}dd{margin-left:40px}"
    "h1{font-size:2em;margin:.67em 0;font-weight:bold}h2{font-size:1.5em;margin:.83em 0;font-weight:bold}"
    "h3{font-size:1.17em;margin:1em 0;font-weight:bold}h4{margin:1.33em 0;font-weight:bold}"
    "h5{font-size:.83em;margin:1.67em 0;font-weight:bold}h6{font-size:.67em;margin:2.33em 0;font-weight:bold}"
    "b,strong,th{font-weight:bold}i,em,cite,dfn,var,address{font-style:italic}u,ins{text-decoration:underline}s,strike,del{text-decoration:line-through}"
    "code,kbd,samp,tt,pre{font-family:monospace;font-size:.9em}pre code,pre tt,pre samp{font-size:1em}pre{white-space:pre-wrap;margin:1em 0}"
    "big{font-size:larger}small{font-size:smaller}sub{vertical-align:sub;font-size:smaller}sup{vertical-align:super;font-size:smaller}"
    "center{text-align:-webkit-center}a[href]{text-decoration:underline}mark{background-color:#ffe066;color:#000}"
    "ul,ol,menu,dir{margin:1em 0;padding-left:40px}ul,menu,dir{list-style-type:disc}ol{list-style-type:decimal}li{display:list-item}"
    "ul ul,ol ul{list-style-type:circle}ul ul ul,ul ol ul,ol ul ul,ol ol ul{list-style-type:square}"
    "ul ul,ul ol,ol ul,ol ol{margin-top:0;margin-bottom:0}"
    "table{display:table;border-spacing:2px;border-collapse:separate;box-sizing:border-box;text-indent:0}"
    "caption{display:table-caption;text-align:center}tr{display:table-row;vertical-align:inherit}"
    "thead{display:table-header-group;vertical-align:middle}tbody{display:table-row-group;vertical-align:middle}"
    "tfoot{display:table-footer-group;vertical-align:middle}td,th{display:table-cell;vertical-align:inherit;padding:1px}"
    "col{display:table-column}colgroup{display:table-column-group}"
    "hr{border-top:1px solid #b8bec6;margin:.5em auto;height:0}img{display:inline}nobr{white-space:nowrap}"
    "button,input,select,textarea{display:inline-block;font-size:.9em;padding:2px 8px;border:1px solid #a0a6ae;border-radius:4px;text-align:left}"
    "input[type=hidden]{display:none}input[type=checkbox],input[type=radio]{width:13px;height:13px;padding:0;margin:0 5px 0 0;border-radius:3px;"
    "font-size:10px;line-height:13px;text-align:center;vertical-align:middle;overflow:hidden}input[type=radio]{border-radius:7px}"
    "button{text-align:center;background-color:#efefef;color:#000}fieldset{border:1px solid #c0c4ca;padding:.5em .75em;margin:0 2px}"
    "option{display:inline}"
    // Letters written as plain text (text.c)
    "x-text{display:block;white-space:pre-wrap}x-mono{display:block;white-space:pre-wrap;font-family:monospace;font-size:.92em}"
    "x-dim{display:block;opacity:.6}"
    // Quoted letters: a bar on the left. This colour stands for the one of its level
    "blockquote[type=cite],x-quote{display:block;margin:.4em 0;padding-left:12px;border-left:2px solid #010203}";
enum { QUOTE_BAR = 0xFF010203 };

typedef struct { u32 spec; int order, rule; } Hit;
static int hit_cmp(const void *x, const void *y) {
    const Hit *a = x, *b = y;
    return a->spec != b->spec ? (a->spec < b->spec ? -1 : 1) : a->order - b->order;
}
static void try_rules(Css *c, const Node *n, int link, Hit *hits, int *nh, int max) {
    for (; link >= 0; link = c->links.v[link].next) {
        const Rule *r = &c->rule.v[c->links.v[link].rule];
        if ((r->opens || !c->opening) && *nh < max && matches(c, r->right, n)) hits[(*nh)++] = (Hit){r->ua ? 0 : r->spec + 1, r->order, c->links.v[link].rule};
    }
}
static int collect(Css *c, const Node *n, Hit *hits, int max) {
    int nh = 0, *b;
    try_rules(c, n, c->any, hits, &nh, max);
    if ((b = bucket_at(c, key_of(M_TAG, tag_name(n)), false))) try_rules(c, n, *b, hits, &nh, max);
    const char *v = attr_get(n, A_id);
    if (v && (b = bucket_at(c, key_of(M_ID, v), false))) try_rules(c, n, *b, hits, &nh, max);
    v = attr_get(n, A_class);
    u64 seen[24];
    int ns = 0;
    while (v && *v && ns < COUNT(seen)) {
        while (space(*v)) v++;
        const char *e = v;
        while (*e && !space(*e)) e++;
        if (e == v) break;
        u64 key = hash_bytes(v, (size_t)(e - v), KEY_SEED(M_CLASS)) | 1;
        bool dup = false;
        for (int i = 0; i < ns; i++) dup |= seen[i] == key;
        seen[ns++] = key;
        if (!dup && (b = bucket_at(c, key, false))) try_rules(c, n, *b, hits, &nh, max);
        v = e;
    }
    if (nh > 1) qsort(hits, (size_t)nh, sizeof *hits, hit_cmp);
    return nh;
}
static void inline_style(Css *c, const char *s, int *from, int *n) { // the same few styles come again and again
    size_t len = strlen(s);
    u64 h = hash_bytes(s, len, 9) | 1;
    if (c->nblock * 2 >= c->blockcap) {
        int cap = c->blockcap ? c->blockcap * 2 : 256;
        Block *b = xcalloc((size_t)cap, sizeof *b);
        for (int i = 0; i < c->blockcap; i++) if (c->blocks[i].hash) {
            u32 k = (u32)(c->blocks[i].hash >> 13) & (u32)(cap - 1);
            while (b[k].hash) k = (k + 1) & (u32)(cap - 1);
            b[k] = c->blocks[i];
        }
        free(c->blocks);
        c->blocks = b;
        c->blockcap = cap;
    }
    u32 k = (u32)(h >> 13) & (u32)(c->blockcap - 1);
    while (c->blocks[k].hash && c->blocks[k].hash != h) k = (k + 1) & (u32)(c->blockcap - 1);
    if (!c->blocks[k].hash) {
        int at = c->inl.n;
        Decls tmp = {0};
        decls_parse(&c->rules, &c->vars, s, len, &tmp);
        vec_room(&c->inl, tmp.n);
        for (int i = 0; i < tmp.n; i++) {
            c->inl.v[c->inl.n++] = tmp.v[i];
            if (uses_viewport(&tmp.v[i])) c->viewport = true;
        }
        c->blocks[k] = (Block){h, at, tmp.n};
        c->nblock++;
        vec_free(&tmp);
    }
    *from = c->blocks[k].from;
    *n = c->blocks[k].n;
}
static const Style *intern(Css *c, const Style *st) {
    u64 h = hash_bytes(st, sizeof *st, 21) | 1;
    if (c->nstyle * 2 >= c->stylecap) {
        int cap = c->stylecap ? c->stylecap * 2 : 512;
        Interned *t = xcalloc((size_t)cap, sizeof *t);
        for (int i = 0; i < c->stylecap; i++) if (c->styles[i].key) {
            u32 k = (u32)(c->styles[i].key >> 17) & (u32)(cap - 1);
            while (t[k].key) k = (k + 1) & (u32)(cap - 1);
            t[k] = c->styles[i];
        }
        free(c->styles);
        c->styles = t;
        c->stylecap = cap;
    }
    u32 k = (u32)(h >> 17) & (u32)(c->stylecap - 1);
    for (; c->styles[k].key; k = (k + 1) & (u32)(c->stylecap - 1))
        if (c->styles[k].key == h && !memcmp(c->styles[k].st, st, sizeof *st)) return c->styles[k].st;
    Style *keep = arena_alloc(&c->style_mem, sizeof *keep);
    memcpy(keep, st, sizeof *keep);
    c->styles[k] = (Interned){h, keep};
    c->nstyle++;
    return keep;
}
static void root_style(Style *st, const StyleEnv *e) {
    memset(st, 0, sizeof *st);
    bool light = e->recolor || (e->dark && !e->recolor && e->sheet == 0xFFFFFFFF);
    st->color = light ? 0xFF17202C : e->text;
    st->ink_auto = 1;
    st->size = e->body.size * e->zoom;
    st->whole = st->size / shrinks(e);
    st->line_kind = e->reader ? LH_FACTOR : LH_NORMAL;
    st->line = e->reader ? 1.5f : 0;
    st->weight = e->body.weight ? e->body.weight : 400;
    st->family = e->body.family;
    st->italic = e->body.italic;
    st->spacing_h = st->spacing_v = 2 * e->zoom;
    st->list = LS_DISC;
    st->display = DISP_INLINE;
    st->opacity = 1;
    st->shrink = 1;
    st->bg_repeat_x = st->bg_repeat_y = 1;
    st->justify = FX_AUTO;
    st->items = st->self = FX_AUTO;
    for (int i = 0; i < 4; i++) st->margin[i].kind = D_LEN;
    st->bg_src = 0xFFFFFFFF;
    st->bg_new = e->sheet;
}

static Color quote_color(const Node *n, Color first) { // the same lightness, another hue for each level
    int level = 0;
    for (const Node *p = n->parent; p; p = p->parent) level += p->tag == T_blockquote || (p->tag == T_OTHER && str_eq(p->text, "x-quote"));
    if (!(level % 3)) return first;
    Lab l = oklab(first);
    float turn = (float)(level % 3) * 2.0944f, r = MAX(hypotf(l.a, l.b), 0.07f), h = atan2f(l.b, l.a) + turn;
    return oklab_color((Lab){l.L, r * cosf(h), r * sinf(h)}, (u8)(first >> 24));
}

// ── What only a click would open ────────────────────────────────
// Accordions and tabs made of a hidden tick box: nothing can be ticked here, and nothing may stay unread for that. Words
// that a sheet hides and a rule with :checked shows stand open
static bool closed(const Style *st) {
    return st->display == DISP_NONE || st->hidden || st->opacity <= 0.01f ||
           (st->clip && ((st->max_h.kind && !st->max_h.pct && st->max_h.px <= 1) || (st->height.kind && !st->height.pct && st->height.px <= 1)));
}
static bool has_words(Css *c, const Node *n) { // more than a sign to press on
    for (Node *x = (Node *)n; x && --c->steps > 0; x = node_next(x, n))
        for (const char *s = x->tag == T_TEXT && !x->ws ? x->text : NULL, *e = s ? s + x->n : NULL; s && s < e;) {
            u32 cp = utf8_next(&s, e);
            if (cp_is_word(cp) && !(cp >= 0x2010 && cp < 0x2C00)) return true; // arrows, crosses and stars are no words
        }
    return false;
}
static void open_up(Css *c, const Node *n, Apply *a) {
    Hit hits[64];
    c->opening = true;
    int nh = collect(c, n, hits, COUNT(hits));
    c->opening = false;
    if (!nh || !has_words(c, n)) return;
    Style *st = a->st;
    for (int h = 0; h < nh; h++) {
        const Rule *r = &c->rule.v[hits[h].rule];
        for (int i = r->decl; i < r->decl + r->ndecl; i++) {
            const Decl *d = &c->decls.v[i];
            if (d->mode) continue;
            if (d->prop == P_MAX_H) st->max_h = (Dim){0};
            else if (d->prop == P_HEIGHT) st->height = (Dim){0};
            else if ((d->prop == P_DISPLAY && d->kw != DISP_NONE) || (d->prop == P_VISIBILITY && !d->kw) || d->prop == P_OPACITY || (d->prop >= P_PAD_T && d->prop <= P_PAD_L)) apply(a, d);
        }
    }
}

// display:grid as lines of boxes: columns of the same width, and what spans all of them
static void grid_child(Style *st, const Style *grid) {
    int n = grid->grid, take = st->span == 255 ? n : CLAMP(st->span, 1, n);
    float share = (float)take / (float)n;
    st->basis = (Dim){-grid->gap_x * (1 - share) - 0.01f, share * 100, D_LEN};
    st->width = (Dim){0};
    st->border_box = 1;
    st->grow = 0;
    st->shrink = 0;
}

static const Style *style_of(Css *c, const Node *n, const Style *parent, const Style *root, const StyleEnv *env) {
    static Style st; // too big for the stack at every depth; no recursion in here
    memcpy(&st, root, sizeof st); // not an assignment: styles are compared byte by byte, holes included
    st.color = root->ink_src;
    if (parent) { // the inherited half comes first in the struct
        memcpy(&st, parent, offsetof(Style, display));
        st.color = parent->ink_src;
    }
    Hit hits[256];
    int nh = collect(c, n, hits, COUNT(hits)), ifrom = 0, in = 0;
    const char *inl = attr_get(n, A_style);
    if (inl && *inl) inline_style(c, inl, &ifrom, &in);
    static Decls hint;
    hint.n = 0;
    hints(n, &hint);
    Apply a = {.st = &st, .parent = parent, .root = root, .env = env};
    int nua = 0;
    while (nua < nh && hits[nua].spec == 0) nua++;
    if (n->tag == T_a && attr_get(n, A_href)) {
        const Node *body = n->parent;
        while (body && body->tag != T_body) body = body->parent;
        const char *lc = body ? attr_get(body, A_link) : NULL;
        Color col;
        if (lc && css_color(lc, strlen(lc), &col)) st.color = col, st.ink_auto = 0;
        else st.color = env->recolor || env->sheet == 0xFFFFFFFF ? 0xFF1C5C9E : env->link, st.ink_auto = 2;
    }
    if (n->tag == T_table && env->quirks) { // old pages expect tables to start over
        st.size = root->size; st.whole = root->whole; st.weight = root->weight; st.italic = root->italic; st.ws = WS_NORMAL; st.align = AL_START;
        st.line_kind = root->line_kind; st.line = root->line;
    }
    if (n->tag == T_th && st.align == AL_START) st.align = AL_WK_CENTER; // only while nothing above says how text stands
#define EACH(d, what) \
    for (int i_ = 0; i_ < 4; i_++) \
        for (int h_ = i_ == 2 ? nua : 0, hn_ = i_ == 0 ? nua : i_ == 1 ? 1 : i_ == 2 ? nh : 1; h_ < hn_; h_++) { \
            const Decl *d = i_ == 1 ? hint.v : i_ == 3 ? c->inl.v + ifrom : c->decls.v + c->rule.v[hits[h_].rule].decl; \
            const int dn_ = i_ == 1 ? hint.n : i_ == 3 ? in : c->rule.v[hits[h_].rule].ndecl; \
            for (int k_ = 0; k_ < dn_; k_++, d++) { what; } \
        }
    bool important = false;
    EACH(d, { if (d->important) important = true; else if (d->prop == P_SIZE) set_size(&a, d); })
    if (important) EACH(d, if (d->important && d->prop == P_SIZE) set_size(&a, d))
    EACH(d, { a.ua = i_ == 0; if (!d->important && d->prop != P_SIZE) apply(&a, d); })
    a.ua = false;
    if (important) EACH(d, if (d->important && d->prop != P_SIZE) apply(&a, d))
#undef EACH
    if (c->openers && parent && closed(&st)) open_up(c, n, &a);
    if (!st.gridded || st.display == DISP_NONE || st.grid < 2) st.grid = 0;
    else st.display = DISP_FLEX, st.fwrap = 1, st.fdir = st.frev = 0;
    if (parent && parent->grid) grid_child(&st, parent);
    // What depends on the rest
    line_in_box(&st, line_grown(&st, env));
    if (!parent) st.size = st.whole = 16 * env->zoom; // <html> only carries the background
    st.deco |= a.own_deco;
    if (st.dir && a.ua_start) { Dim t = st.pad[LEFT]; st.pad[LEFT] = st.pad[RIGHT]; st.pad[RIGHT] = t; }
    if (n->nattr && str_ieq(attr_get(n, A_dir), "auto")) st.dir_auto = 1;
    if (st.position == POS_ABSOLUTE) st.floats = SIDE_NONE;
    if (st.floats || st.position == POS_ABSOLUTE) {
        u8 d = st.display;
        st.display = d == DISP_INLINE || d == DISP_INLINE_BLOCK || (d >= DISP_ROW && d <= DISP_COL_GROUP) || d == DISP_CONTENTS ? DISP_BLOCK
                   : d == DISP_INLINE_TABLE ? DISP_TABLE : d == DISP_INLINE_FLEX ? DISP_FLEX : d;
        if (d == DISP_NONE) st.display = DISP_NONE;
    }
    if (st.display == DISP_INLINE_BLOCK || st.floats || st.position == POS_ABSOLUTE || st.display == DISP_INLINE_TABLE || st.display == DISP_INLINE_FLEX)
        st.deco = a.own_deco;
    for (int i = 0; i < 4; i++) {
        if (st.bstyle[i] == BS_NONE) st.bwidth[i] = 0;
        if (!(a.bc_set >> i & 1)) st.bcolor[i] = st.color;
        if (!st.bwidth[i]) st.bcolor[i] = 0, st.bstyle[i] = 0;
    }
    if (st.display == DISP_TABLE || st.display == DISP_INLINE_TABLE) if (st.align >= AL_WK_LEFT) st.align = AL_START; // moved the table, not its text
    if (st.grad && env->recolor) {
        Gradient *g = arena_alloc(&c->style_mem, sizeof *g);
        *g = *st.grad;
        st.grad = g;
    }
    bool bar = st.bcolor[LEFT] == QUOTE_BAR;
    if (env->recolor && st.bg_url && st.display != DISP_NONE && env->there) st.bg_gone = !env->there(env->user, st.bg_url);
    if (env->recolor && n->code) st.plate = 1, st.bg = 0xFFFFFFFF;
    recolor(&st, parent, env);
    if (bar) st.bcolor[LEFT] = quote_color(n, env->quote);
    return intern(c, &st);
}

void css_apply(Css *c, Tree *t, const StyleEnv *env) {
    if (!c->src.n || !c->src.v[0].ua) {
        vec_push(&c->src, ((Source){ua_sheet, sizeof ua_sheet - 1, NULL, true}));
        for (int i = c->src.n - 1; i > 0; i--) { Source x = c->src.v[i]; c->src.v[i] = c->src.v[i - 1]; c->src.v[i - 1] = x; }
    }
    prepare(c, env);
    c->steps = MAX_STEPS;
    forget_styles(c);
    static Style root;
    root_style(&root, env);
    recolor(&root, NULL, env);
    for (Node *n = t->html; n;) {
        const Style *parent = n->parent ? n->parent->st : NULL;
        if (n->tag == T_TEXT) { n->st = parent; n = node_skip(n, t->html); continue; }
        if (n->tag == T_html) n->st = style_of(c, n, NULL, &root, env);
        else if (n->tag == T_body) { // font and size start here
            Style *mid = arena_alloc(&c->style_mem, sizeof *mid);
            memcpy(mid, n->parent->st, sizeof *mid);
            mid->size = root.size, mid->whole = root.whole;
            n->st = style_of(c, n, mid, &root, env);
        } else n->st = style_of(c, n, parent, &root, env);
        if (n->st->display == DISP_NONE) { // nothing below will be shown
            for (Node *x = node_next(n, n); x; x = node_next(x, n)) x->st = n->st;
            n = node_skip(n, t->html);
        } else n = node_next(n, t->html);
    }
}
void css_inline_rules(Css *c, Tree *t) {
    StyleEnv env = {.width = 700, .zoom = 1, .body.size = 16}; // as wide as the reader mostly is: at 600 many letters turn into their narrow form
    prepare(c, &env);
    c->steps = MAX_STEPS;
    size_t total = 0;
    for (Node *n = t->body; n && total < MAX_INPUT; n = node_next(n, t->body)) {
        if (n->tag == T_TEXT) continue;
        Hit hits[256];
        int nh = collect(c, n, hits, COUNT(hits));
        if (!nh && !c->openers) continue;
        Buf b = {0};
        for (int i = 0; i < nh; i++) {
            const Rule *r = &c->rule.v[hits[i].rule];
            css_safe_decls(r->body, (size_t)r->nbody, &b);
            buf_ch(&b, ';');
        }
        const char *own = attr_get(n, A_style);
        if (own) buf_str(&b, own);
        if (c->openers) { // what stands open for the reader goes along when it is quoted
            c->opening = true;
            nh = collect(c, n, hits, COUNT(hits));
            c->opening = false;
            for (int i = 0; i < nh && (i || has_words(c, n)); i++) {
                const Rule *r = &c->rule.v[hits[i].rule];
                char *body = xstrndup(r->body, (size_t)r->nbody);
                if (!css_declares_hidden(body)) buf_ch(&b, ';'), css_safe_decls(r->body, (size_t)r->nbody, &b);
                free(body);
            }
        }
        if (b.n > 1) attr_set(t->mem, n, A_style, arena_strndup(t->mem, b.p, b.n));
        total += b.n;
        buf_free(&b);
    }
}
TextStyle text_style(const Style *st) {
    float track = st->track;
    if (st->family == FAM_UI) track -= st->size * CLAMP(st->size * 0.0008f - 0.004f, 0, 0.02f); // Inter wants to be tighter as it grows
    return (TextStyle){.size = st->size, .track = track, .weight = st->weight, .family = st->family, .italic = st->italic, .tabular = st->tabular};
}
