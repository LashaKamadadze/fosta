#include "ui/edit_int.h"

// ── Paragraphs ──────────────────────────────────────────────────
Para *para_new(ParaKind kind) {
    Para *p = xcalloc(1, sizeof *p);
    p->refs = 1;
    p->kind = (u8)kind;
    p->align = -1;
    p->s = xcalloc(1, 8);
    return p;
}
Para *para_like(const Para *p) {
    Para *q = para_new(p->kind);
    q->level = p->level; q->quote = p->quote; q->align = p->align;
    q->tab = p->tab; q->row = p->row; q->col = p->col; q->weight = p->weight; q->mirror = p->mirror; q->over = p->over;
    q->ground = p->ground; q->count = p->count;
    q->sty = p->sty;
    return q;
}
// Every key makes new paragraphs, and undo keeps the old ones: what was typed lies in dozens of them, a password too. None is
// given back with its words, whoever it belongs to; that costs nothing beside what made them (780)
void para_unref(Para *p) {
    if (!p || --p->refs) return;
    explicit_bzero(p->s, (size_t)p->n);
    lay_free(p->lay);
    free(p->bad);
    free(p->span);
    free(p->s);
    free(p);
}
void paras_free(Paras *v) {
    for (int i = 0; i < v->n; i++) para_unref(v->v[i]);
    vec_free(v);
}
static size_t room_for(size_t n) { // what a block of n bytes was allocated with
    size_t c = 8;
    while (c < n) c *= 2;
    return c;
}
void para_add(Para *p, const char *s, int n, int sty) {
    if (n <= 0) return;
    size_t had = room_for((size_t)p->n + 1), want = room_for((size_t)p->n + (size_t)n + 1);
    if (want != had) { // not realloc, which leaves the old place as it was
        char *more = xmalloc(want);
        memcpy(more, p->s, (size_t)p->n + 1);
        explicit_bzero(p->s, (size_t)p->n);
        free(p->s);
        p->s = more;
    }
    memcpy(p->s + p->n, s, (size_t)n);
    p->n += n;
    p->s[p->n] = 0;
    if (p->nspan && p->span[p->nspan - 1].sty == sty) { p->span[p->nspan - 1].end = p->n; return; }
    had = p->nspan ? room_for((size_t)p->nspan) : 0;
    want = room_for((size_t)p->nspan + 1);
    if (want != had) p->span = xrealloc(p->span, want * sizeof *p->span);
    p->span[p->nspan++] = (Span){p->n, sty};
}
void para_append(Para *p, const Para *q, int from, int to) {
    for (int i = 0, b = 0; i < q->nspan && b < to; b = q->span[i++].end) {
        int f = MAX(b, from), t = MIN(q->span[i].end, to);
        para_add(p, q->s + f, t - f, q->span[i].sty);
    }
}
Para *para_cut(const Para *p, int from, int to) {
    Para *q = para_like(p);
    if (!from) q->start = p->start;
    para_append(q, p, from, to);
    if (!q->n && p->n) q->sty = para_sty_before(p, from);
    return q;
}
int para_sty(const Para *p, int byte) {
    int lo = 0, hi = p->nspan;
    while (lo < hi) {
        int m = (lo + hi) / 2;
        if (p->span[m].end > byte) hi = m; else lo = m + 1;
    }
    return lo < p->nspan ? p->span[lo].sty : p->nspan ? p->span[p->nspan - 1].sty : p->sty;
}
int para_sty_before(const Para *p, int byte) { return p->n ? para_sty(p, MAX(0, byte - 1)) : p->sty; }

// ── Styles, links, pictures: kept once, named by a number ───────
Sty sty_plain(void) { Sty s; memset(&s, 0, sizeof s); return s; }
static u32 sty_slot(const Editor *e, const Sty *s) {
    u32 h = (u32)hash_bytes(s, sizeof *s, 7) & (u32)(e->sty_cap - 1);
    while (e->sty_hash[h] && memcmp(&e->stys.v[e->sty_hash[h] - 1], s, sizeof *s)) h = (h + 1) & (u32)(e->sty_cap - 1);
    return h;
}
int sty_of(Editor *e, Sty s) {
    s.flags &= ST_BOLD | ST_ITALIC | ST_UNDERLINE | ST_STRIKE | ST_CODE | (s.flags & ST_SUP ? ST_SUP : ST_SUB);
    if (e->stys.n * 2 >= e->sty_cap) {
        free(e->sty_hash);
        e->sty_cap = MAX(32, e->sty_cap * 2);
        e->sty_hash = xcalloc((size_t)e->sty_cap, sizeof *e->sty_hash);
        for (int i = 0; i < e->stys.n; i++) e->sty_hash[sty_slot(e, &e->stys.v[i])] = i + 1;
    }
    u32 h = sty_slot(e, &s);
    if (!e->sty_hash[h]) {
        vec_push(&e->stys, s);
        e->sty_hash[h] = e->stys.n;
    }
    return e->sty_hash[h] - 1;
}
int link_of(Editor *e, const char *url) {
    if (!url || !*url) return 0;
    if (!e->links.n) vec_push(&e->links, NULL);
    for (int i = e->links.n - 1; i > 0 && i > e->links.n - 200; i--) if (!strcmp(e->links.v[i], url)) return i;
    vec_push(&e->links, xstrdup(url));
    return e->links.n - 1;
}
int pic_of(Editor *e, const char *src, const char *alt, float w, float h) {
    if (!e->pics.n) vec_push(&e->pics, (Picture){0});
    for (int i = e->pics.n - 1; i > 0; i--) if (!strcmp(e->pics.v[i].src, src)) return i;
    if (e->pics.n > 4000) return 1;
    vec_push(&e->pics, ((Picture){.src = xstrdup(src), .alt = xstrdup(alt), .w = w, .h = h}));
    return e->pics.n - 1;
}

// ── Places ──────────────────────────────────────────────────────
Pos pos_clamp(const Editor *e, Pos p) {
    if (p.p < 0) return (Pos){0, 0};
    if (p.p >= e->doc.n) return (Pos){e->doc.n - 1, at(e, e->doc.n - 1)->n};
    const Para *q = at(e, p.p);
    p.b = CLAMP(p.b, 0, q->n);
    while (p.b > 0 && p.b < q->n && ((u8)q->s[p.b] & 0xC0) == 0x80) p.b--;
    return p;
}
Pos pos_of(const Editor *e, int offset) {
    int p = 0;
    offset = MAX(0, offset);
    for (; p < e->doc.n - 1 && offset > at(e, p)->n; p++) offset -= at(e, p)->n + 1;
    return pos_clamp(e, (Pos){p, offset});
}
int offset_of(const Editor *e, Pos p) {
    int o = p.b;
    for (int i = 0; i < p.p; i++) o += at(e, i)->n + 1;
    return o;
}
void set_sel(Editor *e, Pos a, Pos c) {
    a = pos_clamp(e, a);
    c = pos_clamp(e, c);
    if (!pos_eq(a, e->a) || !pos_eq(c, e->c)) e->typing = -1;
    e->a = a;
    e->c = c;
    e->eol = false;
    e->goal = -1;
    e->reveal = true;
}
void table_bounds(const Editor *e, int p, int *first, int *end, int *rows, int *cols) {
    int t = at(e, p)->tab, f = p, l = p;
    while (f > 0 && at(e, f - 1)->tab == t) f--;
    while (l < e->doc.n && at(e, l)->tab == t) l++;
    *first = f;
    *end = l;
    *rows = at(e, l - 1)->row + 1;
    *cols = at(e, l - 1)->col + 1;
}
int table_quote(Para *const *v, int n) {
    int q = 8;
    for (int i = 0; i < n; i++) q = MIN(q, v[i]->quote);
    return q;
}
int cell_first(const Editor *e, int p) { while (p > 0 && same_cell(at(e, p - 1), at(e, p))) p--; return p; }
int cell_end(const Editor *e, int p) { int q = p; while (q < e->doc.n && same_cell(at(e, q), at(e, p))) q++; return q; }

// ── Changes and undo ────────────────────────────────────────────
static void step_drop(Step *s) {
    for (int i = 0; i < s->c.n; i++) {
        Change *c = &s->c.v[i];
        for (int k = 0; k < c->nold; k++) para_unref(c->old[k]);
        for (int k = 0; k < c->nnow; k++) para_unref(c->now[k]);
        free(c->old);
        free(c->now);
    }
    vec_free(&s->c);
}
static void steps_cut(Editor *e, int from) {
    for (int i = from; i < e->steps.n; i++) { e->undo_bytes -= e->steps.v[i].bytes; step_drop(&e->steps.v[i]); }
    e->steps.n = MIN(e->steps.n, from);
}
void step_begin(Editor *e, StepKind kind) {
    if (e->depth++) return;
    const Step *last = e->done && e->done == e->steps.n ? &e->steps.v[e->done - 1] : NULL;
    bool grows = last && e->step_open && kind != STEP_OTHER && last->kind == kind && e->now - last->time < 1.2 &&
                 pos_eq(e->a, e->c) && pos_eq(e->c, last->c1);
    if (last && e->step_open && kind == STEP_SIZE && last->kind == kind) grows = true;
    e->step_new = !grows;
    e->step_kind = kind;
    e->step_a = e->a;
    e->step_c = e->c;
}
void step_close(Editor *e) { e->step_open = false; }
void step_end(Editor *e) {
    if (e->depth == 1) {
        doc_fix(e);
        e->a = pos_clamp(e, e->a);
        e->c = pos_clamp(e, e->c);
    }
    if (--e->depth) return;
    if (e->step_new) return; // nothing was changed
    Step *s = &e->steps.v[e->done - 1];
    s->a1 = e->a;
    s->c1 = e->c;
    s->time = e->now;
    e->step_open = true;
    e->typing = -1;
    e->goal = -1;
    e->eol = false;
    e->reveal = true;
}
static Step *step_now(Editor *e) {
    if (!e->step_new) return &e->steps.v[e->done - 1];
    steps_cut(e, e->done);
    int drop = 0;
    size_t bytes = e->undo_bytes;
    while (drop < e->steps.n && (e->steps.n - drop >= 1000 || bytes > (size_t)64 << 20)) bytes -= e->steps.v[drop++].bytes;
    if (drop) {
        for (int i = 0; i < drop; i++) step_drop(&e->steps.v[i]);
        memmove(e->steps.v, e->steps.v + drop, (size_t)(e->steps.n - drop) * sizeof *e->steps.v);
        e->steps.n -= drop;
        e->undo_bytes = bytes;
    }
    vec_push(&e->steps, ((Step){.a0 = e->step_a, .c0 = e->step_c, .kind = e->step_kind}));
    e->done = e->steps.n;
    e->step_new = false;
    return &e->steps.v[e->done - 1];
}
static void put(Editor *e, int where, int nold, Para **now, int nnow) { // moves pointers, counts nothing
    vec_room(&e->doc, MAX(0, nnow - nold));
    memmove(e->doc.v + where + nnow, e->doc.v + where + nold, (size_t)(e->doc.n - where - nold) * sizeof *e->doc.v);
    if (nnow) memcpy(e->doc.v + where, now, (size_t)nnow * sizeof *now);
    e->doc.n += nnow - nold;
    e->version++;
    e->key = 0;
}
void doc_splice(Editor *e, int where, int nold, Para **now, int nnow) {
    bool alone = !e->depth;
    if (alone) step_begin(e, STEP_OTHER);
    Step *s = step_now(e);
    Change *last = s->c.n ? &s->c.v[s->c.n - 1] : NULL;
    size_t ptrs = sizeof(Para *);
    if (last && last->at == where && last->nnow == nold) { // the same paragraphs again: only their newest state counts
        for (int i = 0; i < nold; i++) para_unref(last->now[i]);
        for (int i = 0; i < nold; i++) para_unref(at(e, where + i));
        last->now = xrealloc(last->now, (size_t)nnow * ptrs);
    } else {
        Change c = {.at = where, .nold = nold, .old = xmalloc((size_t)nold * ptrs), .now = xmalloc((size_t)nnow * ptrs)};
        if (nold) memcpy(c.old, e->doc.v + where, (size_t)nold * ptrs);
        for (int i = 0; i < nold; i++) s->bytes += (size_t)c.old[i]->n + sizeof(Para), e->undo_bytes += (size_t)c.old[i]->n + sizeof(Para);
        vec_push(&s->c, c);
        last = &s->c.v[s->c.n - 1];
    }
    if (nnow) memcpy(last->now, now, (size_t)nnow * ptrs);
    last->nnow = nnow;
    for (int i = 0; i < nnow; i++) now[i]->refs++;
    put(e, where, nold, now, nnow);
    if (alone) step_end(e);
}
static void swap_in(Editor *e, int where, Para **from, int nfrom, Para **to, int nto) {
    for (int i = 0; i < nto; i++) to[i]->refs++;
    for (int i = 0; i < nfrom; i++) para_unref(from[i]);
    put(e, where, nfrom, to, nto);
}
void editor_undo(Editor *e) {
    if (!e->done || e->depth) return;
    Step *s = &e->steps.v[--e->done];
    for (int i = s->c.n - 1; i >= 0; i--) { Change *c = &s->c.v[i]; swap_in(e, c->at, c->now, c->nnow, c->old, c->nold); }
    set_sel(e, s->a0, s->c0);
    step_close(e);
}
void editor_redo(Editor *e) {
    if (e->done >= e->steps.n || e->depth) return;
    Step *s = &e->steps.v[e->done++];
    for (int i = 0; i < s->c.n; i++) { Change *c = &s->c.v[i]; swap_in(e, c->at, c->old, c->nold, c->now, c->nnow); }
    set_sel(e, s->a1, s->c1);
    step_close(e);
}
void doc_reset(Editor *e, Paras *with) {
    steps_cut(e, 0);
    e->done = 0;
    paras_free(&e->doc);
    e->doc = *with;
    *with = (Paras){0};
    e->version++;
    e->key = 0;
    e->pending = 0;
    if (!e->doc.n) vec_push(&e->doc, para_new(P_BODY));
    doc_fix(e);
    steps_cut(e, 0);
    e->done = 0;
    e->a = e->c = (Pos){0, 0};
    e->typing = -1;
    e->goal = -1;
    e->eol = false;
    e->sx = 0;
    step_close(e);
}

// ── Deleting and inserting ──────────────────────────────────────
void doc_fix(Editor *e) {
    if (!e->doc.n) { Para *p = para_new(P_BODY); doc_splice(e, 0, 0, &p, 1); }
    for (int i = 0; i < e->doc.n; i++) {
        int t = at(e, i)->tab;
        if (!t || (i + 1 < e->doc.n && (at(e, i + 1)->tab == t || !at(e, i + 1)->tab))) continue;
        Para *p = para_new(P_BODY);
        p->quote = at(e, i)->quote;
        doc_splice(e, i + 1, 0, &p, 1);
        if (e->a.p > i) e->a.p++;
        if (e->c.p > i) e->c.p++;
    }
}
// What is left of the paragraphs h and t when everything from byte hb of the first to byte tb of the second goes
static Para *join(const Para *h, int hb, const Para *t, int tb) {
    bool as_tail = h != t && (h->kind == P_RULE || (!hb && t->n > tb));
    Para *q = para_like(as_tail ? t : h);
    q->start = as_tail ? t->start : h->start;
    q->weight = h->weight;
    para_append(q, h, 0, hb);
    para_append(q, t, tb, t->n);
    if (!q->n) q->sty = h->n ? para_sty(h, MIN(hb, h->n - 1)) : h->sty;
    if (q->kind == P_RULE && (h != t || q->n)) q->kind = P_BODY;
    return q;
}
Pos doc_delete(Editor *e, Pos a, Pos b) {
    if (pos_cmp(a, b) >= 0) return a;
    const Para *pa = at(e, a.p), *pb = at(e, b.p);
    if (same_cell(pa, pb)) {
        Para *q = join(pa, a.b, pb, b.b);
        doc_splice(e, a.p, b.p - a.p + 1, &q, 1);
        return a;
    }
    // Across cells their text goes but the table stays, unless all of it was chosen
    Paras out = {0};
    for (int i = a.p; i <= b.p;) {
        const Para *p = at(e, i);
        if (p->tab) {
            int f, t, rows, cols;
            table_bounds(e, i, &f, &t, &rows, &cols);
            if ((f > a.p || (f == a.p && !a.b)) && (t <= b.p || (t - 1 == b.p && b.b == pb->n))) { i = t; continue; }
        }
        int j = i + 1;
        while (j <= b.p && same_cell(at(e, j), p)) j++;
        vec_push(&out, join(p, i == a.p ? a.b : 0, at(e, j - 1), j - 1 == b.p ? b.b : at(e, j - 1)->n));
        i = j;
    }
    if (!out.n) vec_push(&out, para_new(P_BODY));
    doc_splice(e, a.p, b.p - a.p + 1, out.v, out.n);
    vec_free(&out);
    return pos_clamp(e, a);
}
static bool joins(const Para *p, bool cell) { return p->kind != P_RULE && (cell || !p->tab); }
static bool plain_para(const Para *p) { return p->kind == P_BODY && !p->level && !p->quote && p->align < 0 && !p->ground; }
static void take_look(Para *p, const Para *of) {
    p->kind = of->kind; p->level = of->level; p->quote = of->quote; p->align = of->align; p->start = of->start; p->count = of->count; p->ground = of->ground;
}
Pos doc_insert(Editor *e, Pos p, Paras *frag) {
    if (!frag->n) return p;
    const Para *t = at(e, p.p);
    int last_tab = 0, new_tab = 0;
    for (int i = 0; i < frag->n; i++) {
        Para *q = frag->v[i];
        if (t->tab || !q->tab) { q->tab = t->tab; q->row = t->row; q->col = t->col; q->weight = 0; q->mirror = t->mirror; q->over = 0; last_tab = 0; continue; }
        if (q->tab != last_tab) last_tab = q->tab, new_tab = ++e->next_tab;
        q->tab = new_tab;
    }
    Paras out = {0};
    Para *head = para_cut(t, 0, p.b), *tail = para_cut(t, p.b, t->n);
    tail->start = 0;
    if (t->kind == P_RULE) { // the rule stays, the text goes under it
        vec_push(&out, head);
        head = para_like(t);
        head->kind = P_BODY;
        tail->kind = P_BODY;
        t = NULL;
    }
    bool one = frag->n == 1, empty = !t || !t->n, cell = at(e, p.p)->tab > 0;
    Pos end;
    Para *first = frag->v[0], *z;
    if (joins(first, cell)) {
        if (!plain_para(first) ? empty || (!p.b && !one) : !p.b && !one && !empty) take_look(head, first);
        if (!p.b && t && !head->start && head->kind == t->kind) head->start = t->start;
        if (!head->n && !first->n) head->sty = first->sty;
        para_append(head, first, 0, first->n);
        vec_push(&out, head);
        para_unref(first);
    } else {
        if (head->n) vec_push(&out, head);
        else para_unref(head);
        vec_push(&out, first);
    }
    for (int i = 1; i < frag->n; i++) vec_push(&out, frag->v[i]);
    z = out.v[out.n - 1]; // the text behind the cursor goes on here
    if (joins(z, cell)) {
        end = (Pos){p.p + out.n - 1, z->n};
        if (!one && tail->n) take_look(z, tail);
        para_append(z, tail, 0, tail->n);
        para_unref(tail);
    } else {
        end = (Pos){p.p + out.n, 0};
        vec_push(&out, tail);
    }
    out.v[0]->weight = at(e, p.p)->weight;
    doc_splice(e, p.p, 1, out.v, out.n);
    vec_free(&out);
    vec_free(frag);
    return end;
}

// ── Copies ──────────────────────────────────────────────────────
void table_fill(Paras *v) {
    Paras out = {0};
    for (int i = 0; i < v->n;) {
        int t = v->v[i]->tab, j = i, r0 = v->v[i]->row, cols = 1;
        if (!t) { vec_push(&out, v->v[i++]); continue; }
        for (; j < v->n && v->v[j]->tab == t; j++) cols = MAX(cols, v->v[j]->col + 1);
        int rows = v->v[j - 1]->row - r0 + 1, quote = table_quote(v->v + i, j - i);
        for (int r = 0, k = i; r < rows; r++)
            for (int c = 0; c < cols; c++) {
                bool any = false;
                for (; k < j && v->v[k]->row - r0 == r && v->v[k]->col == c; k++) { vec_push(&out, v->v[k]); any = true; }
                if (!any) {
                    Para *p = para_new(P_BODY);
                    p->tab = t; p->row = r + r0; p->col = c; p->mirror = v->v[i]->mirror;
                    p->quote = (u8)quote;
                    vec_push(&out, p);
                }
            }
        for (int k = out.n - 1; k >= 0 && out.v[k]->tab == t; k--) out.v[k]->row -= r0;
        i = j;
    }
    vec_free(v);
    *v = out;
}
Paras doc_copy(Editor *e, Pos a, Pos b) {
    Paras v = {0};
    bool inside = same_cell(at(e, a.p), at(e, b.p));
    for (int i = a.p; i <= b.p; i++) {
        Para *q = para_cut(at(e, i), i == a.p ? a.b : 0, i == b.p ? b.b : at(e, i)->n);
        if (inside && at(e, a.p)->tab) q->tab = 0, q->over = 0;
        vec_push(&v, q);
    }
    table_fill(&v);
    return v;
}
void paras_text(const Paras *v, int from, int to, Buf *out) {
    for (int i = from; i < to; i++) {
        const Para *p = v->v[i], *q = i + 1 < to ? v->v[i + 1] : NULL;
        buf_add(out, p->s, (size_t)p->n);
        if (q) buf_ch(out, p->tab && q->tab == p->tab && q->row == p->row && q->col != p->col ? '\t' : '\n');
    }
}
static void text_flush(Para *p, Buf *t, int sty) {
    para_add(p, t->p, (int)t->n, sty);
    t->n = 0;
}
Paras text_paras(Editor *e, const char *s, int n, const Para *like, int sty) {
    Paras v = {0};
    Buf t = {.secret = true};
    if (n < 0) n = s ? (int)strlen(s) : 0;
    const char *end = s + n;
    Para *p = para_like(like);
    if (p->kind == P_RULE) p->kind = P_BODY;
    p->sty = sty;
    vec_push(&v, p);
    while (s < end) {
        u32 c = utf8_next(&s, end);
        if (c == '\r') { if (s < end && *s == '\n') s++; c = '\n'; }
        if (c == 0x2028 || c == 0x2029) c = '\n';
        if (c == '\n' && e->opt.single_line) c = ' ';
        if (c == '\n') {
            text_flush(p, &t, sty);
            p = para_like(p);
            p->weight = 0;
            vec_push(&v, p);
        } else if (c == '\t' && (e->rich || e->opt.single_line)) { // to the next stop, as a terminal does it: so columns stand under each other
            int at_ = 0;
            for (int i = 0; i < p->n; i++) at_ += ((u8)p->s[i] & 0xC0) != 0x80;
            for (size_t i = 0; i < t.n; i++) at_ += ((u8)t.p[i] & 0xC0) != 0x80;
            for (int k = e->opt.single_line ? 1 : 8 - at_ % 8; k > 0; k--) buf_ch(&t, ' ');
        }
        else if ((c >= 32 && c != 127 && c != 0xFFFC && c != 0xFEFF && !(c >= 0x80 && c < 0xA0)) || c == '\t') buf_utf8(&t, c);
    }
    text_flush(p, &t, sty);
    buf_free(&t);
    return v;
}

// ── What must always be true ────────────────────────────────────
static const char *para_broken(const Editor *e, const Para *p) {
    if (p->refs < 1) return "a paragraph without an owner";
    if (p->kind > P_RULE || p->kind == P_QUOTE || p->kind == P_TABLE || p->kind == P_IMAGE) return "a kind that is not kept";
    if (p->quote > 8 || p->level > 8 || p->align < -1 || p->align > 1) return "a level that cannot be";
    if (p->kind == P_RULE && p->n) return "text in a rule";
    if (p->over > 3 || (p->over && !p->tab)) return "a cell that goes on where there is none";
    if ((int)strlen(p->s) != p->n) return "a wrong length";
    if (p->nspan ? p->span[p->nspan - 1].end != p->n : p->n) return "styles that do not reach the end";
    if (p->sty < 0 || p->sty >= e->stys.n) return "an unknown style";
    for (int i = 0, b = 0; i < p->nspan; b = p->span[i++].end) {
        const Span *q = &p->span[i];
        if (q->end <= b) return "an empty style";
        if (q->sty < 0 || q->sty >= e->stys.n) return "an unknown style";
        if (i && p->span[i - 1].sty == q->sty) return "a style cut in two";
        for (const char *s = p->s + b, *end = p->s + q->end; s < end;) {
            const char *was = s;
            u32 c = utf8_next(&s, end);
            if (c == 0xFFFD && s - was != 3) return "broken UTF-8";
            if ((c == 0xFFFC) != (STY(e, q->sty).pic > 0)) return "a picture without a character, or the other way round";
        }
    }
    return NULL;
}
const char *editor_broken(Editor *e) {
    if (e->doc.n < 1) return "no paragraph";
    if (e->depth) return "an edit without an end";
    for (int i = 0; i < e->doc.n; i++) {
        const Para *p = at(e, i), *q = i + 1 < e->doc.n ? at(e, i + 1) : NULL;
        const char *why = para_broken(e, p);
        if (why) return why;
        if (!p->tab) continue;
        if (!q || (q->tab && q->tab != p->tab)) return "a table without a paragraph after it";
        int first, end, rows, cols;
        table_bounds(e, i, &first, &end, &rows, &cols);
        if (first == i && (p->row || p->col)) return "a table that does not begin with its first cell";
        if (q->tab && !same_cell(p, q)) {
            bool next = q->row == p->row && q->col == p->col + 1, line = q->row == p->row + 1 && !q->col && p->col == cols - 1;
            if (!next && !line) return "a table with a hole";
        }
    }
    if (!pos_eq(e->a, pos_clamp(e, e->a)) || !pos_eq(e->c, pos_clamp(e, e->c))) return "a cursor outside of the text";
    return NULL;
}
