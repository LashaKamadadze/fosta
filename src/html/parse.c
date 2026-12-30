// HTML to a tree, the way browsers do it: nothing is an error, tables keep what
// belongs in them, and formatting that was closed in the wrong order still works.
#include "html/internal.h"

static const struct { const char *name; u8 flags; } tags[T_COUNT] = {
#define V TF_V
#define B TF_B
#define F TF_F
#define S TF_S
#define H TF_H
#define X(n, f) [T_##n] = {#n, f},
    TAGS(X)
#undef X
#undef V
#undef B
#undef F
#undef S
#undef H
};
static const char *attr_names[A_COUNT] = {
#define X(n) [A_##n] = #n,
    ATTRS(X)
#undef X
};

// ── Names ───────────────────────────────────────────────────────
typedef struct { u16 slot[512]; } NameIndex;
static u32 name_hash(const char *s, size_t n) { return (u32)(hash_bytes(s, n, 11) >> 24) & 511; }
static void index_add(NameIndex *ix, const char *s, int id) {
    u32 h = name_hash(s, strlen(s));
    while (ix->slot[h]) h = (h + 1) & 511;
    ix->slot[h] = (u16)id;
}
static int tag_find(const char *s, size_t n) {
    static NameIndex ix;
    static bool done;
    if (!done) {
        done = true;
        for (int i = T_OTHER + 1; i < T_COUNT; i++) index_add(&ix, tags[i].name, i);
    }
    for (u32 h = name_hash(s, n); ix.slot[h]; h = (h + 1) & 511) {
        const char *t = tags[ix.slot[h]].name;
        if (strlen(t) == n && !memcmp(t, s, n)) return ix.slot[h];
    }
    return n == 5 && !memcmp(s, "image", 5) ? T_img : T_OTHER;
}
static int attr_find(const char *s, size_t n) {
    static NameIndex ix;
    static bool done;
    if (!done) {
        done = true;
        for (int i = 1; i < A_COUNT; i++) index_add(&ix, attr_names[i], i);
    }
    for (u32 h = name_hash(s, n); ix.slot[h]; h = (h + 1) & 511) {
        const char *t = attr_names[ix.slot[h]];
        if (strlen(t) == n && !memcmp(t, s, n)) return ix.slot[h];
    }
    return A_OTHER;
}
const char *tag_name(const Node *n) {
    return n->tag == T_OTHER ? (n->text ? n->text : "span") : n->tag > T_OTHER && n->tag < T_COUNT ? tags[n->tag].name : "";
}
int tag_flags(int tag) { return tag > T_OTHER && tag < T_COUNT ? tags[tag].flags : 0; }

// ── Tree ────────────────────────────────────────────────────────
Node *node_new(Tree *t, Tag tag) {
    Node *n = arena_alloc(t->mem, sizeof *n);
    n->tag = (u16)tag;
    t->nodes++;
    return n;
}
void node_append(Node *p, Node *c) {
    c->parent = p;
    c->next = NULL;
    c->prev = p->last;
    if (p->last) p->last->next = c; else p->first = c;
    p->last = c;
}
void node_before(Node *ref, Node *c) {
    Node *p = ref->parent;
    if (!p) return;
    c->parent = p;
    c->next = ref;
    c->prev = ref->prev;
    if (ref->prev) ref->prev->next = c; else p->first = c;
    ref->prev = c;
}
void node_remove(Node *c) {
    if (!c->parent) return;
    if (c->prev) c->prev->next = c->next; else c->parent->first = c->next;
    if (c->next) c->next->prev = c->prev; else c->parent->last = c->prev;
    c->parent = c->prev = c->next = NULL;
}
Node *node_skip(Node *n, const Node *root) {
    while (n && n != root) {
        if (n->next) return n->next;
        n = n->parent;
    }
    return NULL;
}
Node *node_next(Node *n, const Node *root) { return n->first ? n->first : node_skip(n, root); }
static bool is_element(const Node *n) { return n->tag != T_TEXT && n->tag != T_toggle; }
int node_nth(Node *n) { // each one asks the one before, so a long row is counted once
    Node *s = n;
    while (!s->nth && s->prev) s = s->prev;
    int k = s->nth ? s->nth : is_element(s);
    s->nth = s->nth ? s->nth : MAX(k, 0);
    while (s != n) { s = s->next; k += is_element(s); s->nth = k; }
    if (n->parent && !n->parent->kids) for (const Node *c = n->parent->first; c; c = c->next) n->parent->kids += is_element(c);
    return MAX(n->nth, 1);
}
int li_number(Node *li) {
    const Node *list = li->parent;
    Node *s = li;
    while (!s->number && s->prev) s = s->prev;
    if (!s->number) {
        const char *start = list && list->tag == T_ol ? attr_get(list, A_start) : NULL;
        s->number = CLAMP(start ? atoi(start) : 1, -99999, 99999) + 200000 - (s->tag != T_li ? 1 : 0); // never 0
        const char *v = s->tag == T_li ? attr_get(s, A_value) : NULL;
        if (v) s->number = CLAMP(atoi(v), -99999, 99999) + 200000;
    }
    while (s != li) {
        int k = s->number;
        s = s->next;
        const char *v = s->tag == T_li ? attr_get(s, A_value) : NULL;
        s->number = v ? CLAMP(atoi(v), -99999, 99999) + 200000 : k + (s->tag == T_li);
    }
    return li->number - 200000;
}
const char *attr_get(const Node *n, AttrId id) {
    for (int i = 0; i < n->nattr; i++) if (n->attr[i].id == id) return n->attr[i].val;
    return NULL;
}
const char *attr_named(const Node *n, const char *name) {
    for (int i = 0; i < n->nattr; i++) if (!strcmp(n->attr[i].name, name)) return n->attr[i].val;
    return NULL;
}
void attr_set(Arena *mem, Node *n, AttrId id, const char *val) {
    for (int i = 0; i < n->nattr; i++) if (n->attr[i].id == id) { n->attr[i].val = val; return; }
    Attr *a = arena_alloc(mem, (size_t)(n->nattr + 1) * sizeof *a);
    if (n->nattr) memcpy(a, n->attr, n->nattr * sizeof *a);
    a[n->nattr] = (Attr){(u8)id, attr_names[id], val};
    n->attr = a;
    n->nattr++;
}

// ── The builder ─────────────────────────────────────────────────
typedef struct {
    Tree *t;
    Node *stack[MAX_STACK];
    int n;
    Node *active[64];   // formatting elements still in force; NULL is a marker
    int na;
    Buf text;           // characters waiting to become a node
    Attr attrs[64];
    int nattr;
} Parser;

static Node *cur(Parser *p) { return p->stack[p->n - 1]; }
static bool is_table_part(int tag) { return tag == T_table || tag == T_tbody || tag == T_thead || tag == T_tfoot || tag == T_tr; }
static bool is_heading(int tag) { return tag >= T_h1 && tag <= T_h6; }

static void push(Parser *p, Node *n) {
    if (p->n < MAX_STACK) p->stack[p->n++] = n;
}
static void attach(Parser *p, Node *parent, Node *n) {
    while (parent->depth >= MAX_DEPTH && parent->parent) parent = parent->parent;
    n->depth = (u16)(parent->depth + 1);
    if (is_table_part(parent->tag) && parent == cur(p) && n->tag != T_caption && n->tag != T_col && n->tag != T_colgroup &&
        !is_table_part(n->tag) && n->tag != T_td && n->tag != T_th) { // does not belong here: goes in front of the table
        int i = p->n - 1;
        while (i > 0 && p->stack[i]->tag != T_table) i--;
        Node *table = p->stack[i];
        if (i > 0 && table->parent) {
            n->depth = (u16)(table->parent->depth + 1);
            node_before(table, n);
            return;
        }
    }
    node_append(parent, n);
}
static Node *insert(Parser *p, int tag, const char *name) {
    Node *n = node_new(p->t, tag);
    n->text = name;
    if (p->nattr) {
        n->attr = arena_alloc(p->t->mem, (size_t)p->nattr * sizeof *n->attr);
        memcpy(n->attr, p->attrs, (size_t)p->nattr * sizeof *n->attr);
        n->nattr = (u16)p->nattr;
    }
    attach(p, cur(p), n);
    return n;
}
static Node *clone(Parser *p, const Node *o) {
    Node *n = node_new(p->t, o->tag);
    n->text = o->text;
    n->attr = o->attr;
    n->nattr = o->nattr;
    return n;
}
static int on_stack(Parser *p, const Node *n) {
    for (int i = p->n - 1; i >= 0; i--) if (p->stack[i] == n) return i;
    return -1;
}
static void active_del(Parser *p, int i) {
    memmove(p->active + i, p->active + i + 1, (size_t)(p->na - i - 1) * sizeof *p->active);
    p->na--;
}
static void active_add(Parser *p, Node *n) {
    if (n) { // the same thing opened over and over counts three times at most
        int same = 0, oldest = -1;
        for (int i = p->na - 1; i >= 0 && p->active[i]; i--) {
            const Node *a = p->active[i];
            if (a->tag != n->tag || a->nattr != n->nattr) continue;
            bool eq = true;
            for (int k = 0; k < n->nattr && eq; k++) eq = !strcmp(a->attr[k].name, n->attr[k].name) && !strcmp(a->attr[k].val, n->attr[k].val);
            if (eq) same++, oldest = i;
        }
        if (same >= 3) active_del(p, oldest);
    }
    if (p->na == COUNT(p->active)) active_del(p, 0);
    p->active[p->na++] = n;
}
static void active_to_marker(Parser *p) {
    while (p->na && p->active[--p->na]) {}
}
static void reconstruct(Parser *p) {
    int i = p->na;
    while (i > 0 && p->active[i - 1] && on_stack(p, p->active[i - 1]) < 0) i--;
    for (; i < p->na; i++) {
        Node *n = clone(p, p->active[i]);
        attach(p, cur(p), n);
        if (p->n < MAX_STACK) p->stack[p->n++] = n; else return;
        p->active[i] = n;
    }
}
static void flush_text(Parser *p) {
    if (!p->text.n) return;
    size_t n = p->text.n;
    const char *s = p->text.p;
    bool ws = true;
    for (size_t i = 0; i < n && ws; i++) ws = s[i] == ' ' || (s[i] >= 9 && s[i] <= 13);
    if (ws && (is_table_part(cur(p)->tag) || cur(p)->tag == T_html)) { p->text.n = 0; return; }
    if (!ws) reconstruct(p);
    if (p->t->nodes < MAX_NODES) {
        size_t len;
        char *txt = decode_entities(p->t->mem, s, n, false, &len);
        Node *c = node_new(p->t, T_TEXT);
        c->text = txt;
        c->n = (int)len;
        c->ws = ws;
        attach(p, cur(p), c);
    }
    p->text.n = 0;
}

static int in_scope(Parser *p, int tag, bool list) { // index on the stack, or -1
    for (int i = p->n - 1; i > 0; i--) {
        int t = p->stack[i]->tag;
        if (t == tag) return i;
        if (tags[t].flags & TF_S || (list && (t == T_ul || t == T_ol))) return -1;
    }
    return -1;
}
static int in_table_scope(Parser *p, int tag) {
    for (int i = p->n - 1; i > 0; i--) {
        if (p->stack[i]->tag == tag) return i;
        if (p->stack[i]->tag == T_table) return -1;
    }
    return -1;
}
static void pop_to(Parser *p, int i) { // i goes as well
    for (int k = i; k < p->n; k++) {
        int t = p->stack[k]->tag;
        if (t == T_td || t == T_th || t == T_caption) { // whatever was opened in the cell ends with it
            active_to_marker(p);
        }
    }
    p->n = MAX(i, 2);
}
static void close_p(Parser *p) {
    int i = in_scope(p, T_p, false);
    if (i > 0) pop_to(p, i);
}

// "The adoption agency": </b> with blocks still open inside it
static void adopt(Parser *p, int tag) {
    if (cur(p)->tag == tag) {
        bool listed = false;
        for (int i = 0; i < p->na; i++) listed |= p->active[i] == cur(p);
        if (!listed) { p->n = MAX(p->n - 1, 2); return; }
    }
    for (int outer = 0; outer < 8; outer++) {
        int fa = p->na - 1;
        while (fa >= 0 && p->active[fa] && p->active[fa]->tag != tag) fa--;
        if (fa < 0 || !p->active[fa]) { // not formatting: an ordinary end tag
            int i = in_scope(p, tag, false);
            if (i > 0) pop_to(p, i);
            return;
        }
        Node *fmt = p->active[fa];
        int fs = on_stack(p, fmt);
        if (fs < 0) { active_del(p, fa); return; }
        int block = -1;
        for (int i = p->n - 1; i > fs; i--) {
            int f = tags[p->stack[i]->tag].flags;
            if (f & TF_S) return; // a table between: the end tag is not ours
            if (f & TF_B) block = i;
        }
        if (block < 0) {
            active_del(p, fa);
            pop_to(p, fs);
            return;
        }
        Node *furthest = p->stack[block], *ancestor = p->stack[fs - 1], *last = furthest;
        int mark = fa, i = block;
        for (int inner = 1; ; inner++) {
            Node *node = p->stack[--i];
            if (node == fmt) break;
            int a = p->na - 1;
            while (a >= 0 && p->active[a] != node) a--;
            if (a >= 0 && inner > 3) {
                active_del(p, a);
                if (a < mark) mark--;
                a = -1;
            }
            if (a < 0) {
                memmove(p->stack + i, p->stack + i + 1, (size_t)(p->n - i - 1) * sizeof *p->stack);
                p->n--;
                block--;
                continue;
            }
            Node *copy = clone(p, node);
            copy->depth = node->depth;
            p->active[a] = p->stack[i] = copy;
            if (last == furthest) mark = a + 1;
            node_remove(last);
            node_append(copy, last);
            last = copy;
        }
        node_remove(last);
        if (is_table_part(ancestor->tag) && ancestor->tag != T_table && ancestor->parent) node_append(ancestor->parent, last);
        else node_append(ancestor, last);
        Node *copy = clone(p, fmt);
        copy->depth = (u16)(furthest->depth + 1);
        while (furthest->first) {
            Node *c = furthest->first;
            node_remove(c);
            node_append(copy, c);
        }
        node_append(furthest, copy);
        for (int a = p->na - 1; a >= 0; a--) if (p->active[a] == fmt) {
            active_del(p, a);
            if (a < mark) mark--;
            break;
        }
        mark = CLAMP(mark, 0, p->na);
        if (p->na < COUNT(p->active)) {
            memmove(p->active + mark + 1, p->active + mark, (size_t)(p->na - mark) * sizeof *p->active);
            p->active[mark] = copy;
            p->na++;
        }
        fs = on_stack(p, fmt);
        if (fs >= 0) {
            memmove(p->stack + fs, p->stack + fs + 1, (size_t)(p->n - fs - 1) * sizeof *p->stack);
            p->n--;
        }
        int at = on_stack(p, furthest);
        if (at >= 0 && p->n < MAX_STACK) {
            memmove(p->stack + at + 2, p->stack + at + 1, (size_t)(p->n - at - 1) * sizeof *p->stack);
            p->stack[at + 1] = copy;
            p->n++;
        }
    }
}

// The parts of a table that may be left out
static void table_context(Parser *p, int tag) {
    if (tag == T_td || tag == T_th) {
        int i = in_table_scope(p, T_td), k = in_table_scope(p, T_th);
        if (MAX(i, k) > 0) pop_to(p, MAX(i, k));
        table_context(p, T_OTHER);
        if (in_table_scope(p, T_tr) < 0 && in_table_scope(p, T_table) > 0) {
            table_context(p, T_tr);
            p->nattr = 0;
            push(p, insert(p, T_tr, NULL));
        }
    } else if (tag == T_tr) {
        int i = in_table_scope(p, T_tr);
        if (i > 0) pop_to(p, i);
        table_context(p, T_OTHER);
        if (cur(p)->tag == T_table) {
            p->nattr = 0;
            push(p, insert(p, T_tbody, NULL));
        }
    } else if (tag == T_tbody) { // any group, caption or column: back to the table itself
        int i = in_table_scope(p, T_table);
        if (i > 0) pop_to(p, i + 1);
    } else { // back to the nearest table part
        int i = p->n - 1;
        while (i > 0 && !is_table_part(p->stack[i]->tag)) {
            if (p->stack[i]->tag == T_td || p->stack[i]->tag == T_th || p->stack[i]->tag == T_html) return;
            i--;
        }
        if (i > 0) pop_to(p, i + 1);
    }
}

static void merge_attrs(Parser *p, Node *n) {
    for (int i = 0; i < p->nattr; i++)
        if (p->attrs[i].id && !attr_get(n, p->attrs[i].id)) attr_set(p->t->mem, n, p->attrs[i].id, p->attrs[i].val);
}

static void start_tag(Parser *p, int tag, const char *name) {
    Tree *t = p->t;
    flush_text(p);
    if (t->nodes >= MAX_NODES) return;
    switch (tag) {
    case T_html: merge_attrs(p, t->html); return;
    case T_body: merge_attrs(p, t->body); return;
    case T_head: case T_meta: case T_link: case T_base: case T_param: case T_source: case T_track: case T_noscript: return;
    default: break;
    }
    bool in_table = in_table_scope(p, T_table) > 0;
    if (tag == T_td || tag == T_th || tag == T_tr || tag == T_tbody || tag == T_thead || tag == T_tfoot || tag == T_caption ||
        tag == T_col || tag == T_colgroup) {
        if (!in_table) return; // a cell without a table is only its content
        Attr keep[COUNT(p->attrs)];
        int nk = p->nattr;
        memcpy(keep, p->attrs, (size_t)nk * sizeof *keep);
        if (tag == T_col && in_table_scope(p, T_colgroup) > 0) pop_to(p, in_table_scope(p, T_colgroup) + 1);
        else table_context(p, tag == T_td || tag == T_th || tag == T_tr ? tag : T_tbody);
        memcpy(p->attrs, keep, (size_t)nk * sizeof *keep);
        p->nattr = nk;
        Node *n = insert(p, tag, NULL);
        if (tag != T_col) push(p, n);
        if (tag == T_td || tag == T_th || tag == T_caption) active_add(p, NULL);
        return;
    }
    int flags = tags[tag].flags;
    if (is_table_part(cur(p)->tag) && tag == T_form) return; // <table><form><tr>: the form is only in the way
    if (flags & TF_B) close_p(p);
    if (tag == T_table && !t->quirks) close_p(p);
    if (tag == T_table && is_table_part(cur(p)->tag)) {
        int i = in_table_scope(p, T_table);
        if (i > 0) pop_to(p, i);
    }
    if (is_heading(tag) && is_heading(cur(p)->tag)) p->n--;
    if (tag == T_li) { int i = in_scope(p, T_li, true); if (i > 0) pop_to(p, i); }
    if (tag == T_dt || tag == T_dd) {
        int i = in_scope(p, T_dt, true), k = in_scope(p, T_dd, true);
        int dl = in_scope(p, T_dl, true);
        if (MAX(i, k) > dl) pop_to(p, MAX(i, k));
    }
    if (tag == T_option && cur(p)->tag == T_option) p->n--;
    if (tag == T_a || tag == T_nobr) {
        for (int i = p->na - 1; i >= 0 && p->active[i]; i--) if (p->active[i]->tag == tag) {
            Node *old = p->active[i];
            Attr keep[COUNT(p->attrs)];
            int nk = p->nattr;
            memcpy(keep, p->attrs, (size_t)nk * sizeof *keep);
            adopt(p, tag);
            for (int k = 0; k < p->na; k++) if (p->active[k] == old) { active_del(p, k); break; }
            memcpy(p->attrs, keep, (size_t)nk * sizeof *keep);
            p->nattr = nk;
            break;
        }
    }
    if (!(flags & (TF_B | TF_S))) reconstruct(p);
    Node *n = insert(p, tag, name);
    if (flags & TF_V) return;
    push(p, n);
    if (flags & TF_F && cur(p) == n) active_add(p, n);
}

static void end_tag(Parser *p, int tag, const char *name) {
    flush_text(p);
    switch (tag) {
    case T_html: case T_body: case T_head: case T_noscript: return;
    case T_br: p->nattr = 0; start_tag(p, T_br, NULL); return;
    case T_p:
        if (in_scope(p, T_p, false) < 0) { p->nattr = 0; if (!is_table_part(cur(p)->tag)) push(p, insert(p, T_p, NULL)); }
        close_p(p);
        return;
    case T_table: case T_tbody: case T_thead: case T_tfoot: case T_tr: case T_td: case T_th: case T_caption: case T_colgroup: {
        int i = in_table_scope(p, tag);
        if (i > 0) pop_to(p, i);
        return;
    }
    default: break;
    }
    int f = tags[tag].flags;
    if (f & TF_V) return;
    if (f & TF_F) { adopt(p, tag); return; }
    for (int i = p->n - 1; i > 1; i--) {
        Node *s = p->stack[i];
        if (s->tag == tag && (tag != T_OTHER || str_eq(s->text, name))) { pop_to(p, i); return; }
        if (is_heading(tag) && is_heading(s->tag)) { pop_to(p, i); return; }
        if (tags[s->tag].flags & TF_S) return;
        if (!(f & TF_B) && tags[s->tag].flags & TF_B) return; // </span> does not close a block
    }
}

// ── The tokenizer ───────────────────────────────────────────────
static bool letter(char c) { return low(c) >= 'a' && low(c) <= 'z'; }

const char *find_ci(const char *s, const char *end, const char *needle) {
    size_t n = strlen(needle);
    char a = low(needle[0]), b = a >= 'a' && a <= 'z' ? (char)(a - 32) : a;
    for (; (size_t)(end - s) >= n; s++) {
        if (*s != a && *s != b) continue;
        size_t i = 1;
        while (i < n && low(s[i]) == low(needle[i])) i++;
        if (i == n) return s;
    }
    return NULL;
}

static const char *attributes(Parser *p, const char *s, const char *end, bool *self_close) {
    Arena *mem = p->t->mem;
    p->nattr = 0;
    *self_close = false;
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
        const char *val = s;
        size_t vn = 0;
        if (s < end && *s == '=') {
            s++;
            while (s < end && space(*s)) s++;
            if (s < end && (*s == '"' || *s == '\'')) {
                char q = *s++;
                val = s;
                const char *e = memchr(s, q, (size_t)(end - s));
                if (!e) { // the quote never ends: take what looks like the value
                    e = s;
                    while (e < end && *e != '>') e++;
                    s = e;
                } else s = e + 1;
                vn = (size_t)(e - val);
            } else {
                val = s;
                while (s < end && !space(*s) && *s != '>') s++;
                vn = (size_t)(s - val);
            }
        }
        if (p->nattr == COUNT(p->attrs) || !nn || nn > 100) continue;
        char lower[101];
        for (size_t i = 0; i < nn; i++) lower[i] = low(name[i]);
        lower[nn] = 0;
        int id = attr_find(lower, nn);
        bool dup = false;
        for (int i = 0; i < p->nattr && !dup; i++) dup = !strcmp(p->attrs[i].name, lower);
        if (dup) continue;
        p->attrs[p->nattr++] = (Attr){(u8)id, id ? attr_names[id] : arena_strndup(mem, lower, nn), decode_entities(mem, val, vn, true, NULL)};
    }
    return end;
}

static const char *raw_end(const char *s, const char *end, const char *name) { // the "</name" that ends raw text
    char t[16];
    snprintf(t, sizeof t, "</%s", name);
    size_t n = strlen(t);
    for (const char *q = s; (q = find_ci(q, end, t)); q += n)
        if (q + n >= end || space(q[n]) || q[n] == '>' || q[n] == '/') return q;
    return NULL;
}

void parse_html(Tree *t, Arena *mem, const char *s, size_t n) {
    *t = (Tree){.mem = mem, .quirks = true};
    n = MIN(n, (size_t)MAX_INPUT);
    const char *end = s + n;
    if (n >= 3 && !memcmp(s, "\xEF\xBB\xBF", 3)) s += 3;
    Parser *p = xcalloc(1, sizeof *p);
    p->t = t;
    t->html = node_new(t, T_html);
    t->body = node_new(t, T_body);
    node_append(t->html, t->body);
    t->body->depth = 1;
    push(p, t->html);
    push(p, t->body);
    int hidden = 0; // inside <svg> and such
    char hidden_tag[64] = "";
    bool skip_nl = false, comment_open = false, raw_open[T_COUNT] = {0}; // an end that is missing once is missing for good
    while (s < end) {
        const char *lt = memchr(s, '<', (size_t)(end - s));
        if (!lt) lt = end;
        if (skip_nl && lt > s) {
            if (*s == '\r') s++;
            if (s < lt && *s == '\n') s++;
        }
        skip_nl = false;
        if (!hidden) buf_add(&p->text, s, (size_t)(lt - s));
        s = lt;
        if (s >= end) break;
        char c = s + 1 < end ? s[1] : 0;
        if (c == '!' || c == '?' || (c == '/' && (s + 2 >= end || !letter(s[2])))) {
            if (end - s >= 4 && !memcmp(s, "<!--", 4)) {
                const char *q = s + 4;
                if (q < end && *q == '>') { s = q + 1; continue; }
                if (end - q >= 2 && q[0] == '-' && q[1] == '>') { s = q + 2; continue; }
                const char *e = NULL;
                for (; !comment_open && (q = memchr(q, '-', (size_t)(end - q))); q++) {
                    if (end - q >= 3 && q[1] == '-' && q[2] == '>') { e = q + 3; break; }
                    if (end - q >= 4 && q[1] == '-' && q[2] == '!' && q[3] == '>') { e = q + 4; break; }
                }
                if (!e) comment_open = true;
                if (!e) { // never ends: hide up to the next tag end rather than the whole letter
                    e = memchr(s, '>', (size_t)(end - s));
                    e = e ? e + 1 : end;
                }
                s = e;
                continue;
            }
            if (end - s > 9 && find_ci(s, s + 9, "<!doctype")) {
                const char *e = memchr(s, '>', (size_t)(end - s));
                if (!e) e = end;
                bool loose = find_ci(s, e, "transitional") || find_ci(s, e, "frameset") || find_ci(s, e, "html 3") || find_ci(s, e, "html 2");
                bool system = find_ci(s, e, "loose.dtd") || find_ci(s, e, "xhtml1");
                if (t->nodes <= 2) t->quirks = loose && !system;
                s = e < end ? e + 1 : end;
                continue;
            }
            if (c == '/' && s + 2 >= end) { s = end; continue; }
            const char *e = memchr(s, '>', (size_t)(end - s));
            s = e ? e + 1 : end;
            continue;
        }
        bool closing = c == '/';
        const char *name = s + 1 + closing;
        if (name >= end || !letter(*name)) { if (!hidden) buf_ch(&p->text, '<'); s++; continue; }
        const char *q = name;
        while (q < end && !space(*q) && *q != '>' && *q != '/') q++;
        size_t nn = (size_t)(q - name);
        char lower[64];
        for (size_t i = 0; i < nn && i < sizeof lower - 1; i++) lower[i] = low(name[i]);
        lower[MIN(nn, sizeof lower - 1)] = 0;
        int tag = nn < sizeof lower ? tag_find(lower, nn) : T_OTHER;
        bool self_close;
        s = attributes(p, q, end, &self_close);
        if (hidden) {
            if (!strcmp(lower, hidden_tag)) hidden += closing ? -1 : self_close ? 0 : 1;
            continue;
        }
        if (closing) { end_tag(p, tag, lower); continue; }
        if (tag == T_style || tag == T_script || tag == T_title || tag == T_iframe || tag == T_textarea) {
            const char *e = raw_open[tag] ? NULL : raw_end(s, end, tags[tag].name);
            bool found = e != NULL;
            raw_open[tag] = !found;
            if (!e) e = tag == T_style || tag == T_script ? end : s;
            if (tag == T_style && t->sheets.n < 256) {
                const char *media = NULL;
                for (int i = 0; i < p->nattr; i++) if (!strcmp(p->attrs[i].name, "media")) media = p->attrs[i].val;
                vec_push(&t->sheets, ((Sheet){arena_strndup(mem, s, (size_t)(e - s)), (size_t)(e - s), media}));
            }
            if (tag == T_textarea) {
                start_tag(p, tag, NULL);
                buf_add(&p->text, s, (size_t)(e - s));
                end_tag(p, tag, NULL);
            }
            const char *gt = found ? memchr(e, '>', (size_t)(end - e)) : NULL;
            s = !found ? e : gt ? gt + 1 : end;
            continue;
        }
        if (tags[tag].flags & TF_H && !(tags[tag].flags & TF_V)) {
            if (!self_close) hidden = 1, snprintf(hidden_tag, sizeof hidden_tag, "%s", lower);
            continue;
        }
        start_tag(p, tag, tag == T_OTHER ? arena_strndup(mem, lower, strlen(lower)) : NULL);
        skip_nl = tag == T_pre;
    }
    flush_text(p);
    buf_free(&p->text);
    free(p);
    int order = 0;
    for (Node *x = t->html; x; x = node_next(x, t->html)) x->order = order++;
}
