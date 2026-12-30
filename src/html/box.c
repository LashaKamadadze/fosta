// From styled elements to boxes: blocks that hold blocks, and runs of lines that hold text.
#include "html/internal.h"
#include <math.h>

typedef struct {
    Page *d;
    Box *block;          // where block boxes go now
    Lines *run;          // the open run of lines in it
    Box *run_box;
    Box *chain[64];      // inline elements open right now
    int nchain;
    bool blank;          // the run ends with white space, or has not begun
    int depth;
    int boxes;
} Build;

// In the dark a picture brings its light ground along, once it is there. One of holes, a pattern, does not cover anything
static void ground_came(Page *d, const char *url, const Image *im) {
    u64 h = hash_str(url);
    for (int i = 0; i < d->grounds.n; i++) if (d->grounds.v[i] == h) return;
    if (!image_covers(im) || d->grounds.n > 10000) return;
    vec_push(&d->grounds, h);
    d->grounds_new = true;
}
static Box *box_new(Build *b, int kind, Node *n, const Style *st) {
    Box *x = arena_alloc(&b->d->boxes, sizeof *x);
    x->kind = (u8)kind;
    x->node = n;
    x->st = st;
    x->min_c = x->max_c = -1;
    x->avail = x->top_cw = x->bottom_cw = -1;
    x->base = -1;
    x->paint_no = x->pic_no = -1;
    b->boxes++;
    if (n && kind != BX_INLINE && kind != BX_TEXT && st->bg_url && !n->ground_spy) { // a picture behind the box
        if (from_web(st->bg_url) && !n->ground_cleared) { b->d->undecided++; return x; }
        bool pending = false, blocked = false;
        const Image *size;
        x->paint = page_image(b->d, st->bg_url, &pending, &blocked, &x->paint_no, &size);
        if (x->paint) ground_came(b->d, st->bg_url, x->paint);
        if (blocked) b->d->blocked++;
    }
    return x;
}
static void box_append(Box *p, Box *c) {
    c->parent = p;
    if (p->last) p->last->next = c; else p->first = c;
    p->last = c;
}
static const Style *plain_style(Build *b, const Style *from, int display) { // for boxes without an element: inherits, adds nothing
    Style *s = arena_alloc(&b->d->boxes, sizeof *s);
    memcpy(s, from, offsetof(Style, display));
    s->display = (u8)display;
    s->opacity = 1;
    s->shrink = 1;
    s->items = s->self = s->justify = FX_AUTO;
    s->bg_repeat_x = s->bg_repeat_y = 1;
    for (int i = 0; i < 4; i++) s->margin[i].kind = D_LEN;
    return s;
}

// ── Text into tokens ────────────────────────────────────────────
static int char_dir(u32 c) { // 1 left to right, 2 right to left, 3 number, 0 neutral
    if (c < 0x41) return c >= '0' && c <= '9' ? 3 : 0;
    if (c < 0x5B || (c >= 0x61 && c < 0x7B)) return 1;
    if (c < 0xAA) return 0;
    if ((c >= 0x590 && c < 0x8FF) || (c >= 0xFB1D && c < 0xFE00) || (c >= 0xFE70 && c < 0xFEFF) || c == 0x200F) return c >= 0x660 && c <= 0x669 ? 3 : 2;
    if ((c >= 0x2010 && c < 0x2070) || (c >= 0x2190 && c < 0x2C00) || (c >= 0x3000 && c < 0x3005) || c >= 0x1F000) return 0;
    return 1;
}
static bool is_ideograph(u32 c) {
    return (c >= 0x2E80 && c < 0x3000) || (c >= 0x3041 && c < 0xA4D0) || (c >= 0xAC00 && c < 0xD7A4) || (c >= 0xF900 && c < 0xFB00) ||
           (c >= 0xFF01 && c < 0xFF61) || (c >= 0x20000 && c < 0x3FFFF);
}
static bool no_start(u32 c) { // may not begin a line
    return c == 0x3001 || c == 0x3002 || c == 0xFF0C || c == 0xFF0E || c == 0xFF01 || c == 0xFF1F || c == 0x300D || c == 0x300F || c == 0x3011 ||
           c == 0xFF09 || c == 0x30FC || c == 0x3005 || c == 0xFF1A || c == 0xFF1B;
}
static u32 upper(u32 c) {
    if (c >= 'a' && c <= 'z') return c - 32;
    if (c < 0x80 || c == 0xDF || c == 0xFF || c == 0x138 || c == 0x149) return c;
    if ((c >= 0xE0 && c <= 0xFE && c != 0xF7) || (c >= 0x430 && c <= 0x44F) || (c >= 0x3B1 && c <= 0x3C9 && c != 0x3C2)) return c - 32;
    if (c >= 0x450 && c <= 0x45F) return c - 80;
    if ((c >= 0x100 && c <= 0x137 && c != 0x131) || (c >= 0x14A && c <= 0x177) || (c >= 0x460 && c <= 0x481) || (c >= 0x1E00 && c <= 0x1EFF)) return c & ~1u;
    if ((c >= 0x139 && c <= 0x148) || (c >= 0x179 && c <= 0x17E)) return c & 1 ? c : c - 1;
    return c; // Georgian has no capitals in running text
}
static bool spacing(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f'; }

static char *collapse_text(Build *b, const char *s, int n, const Style *st, int *out_n) {
    char *out = arena_alloc(&b->d->boxes, (size_t)n + (st->transform ? (size_t)n / 2 : 0) + 4), *o = out;
    const char *end = s + n;
    bool keep = st->ws == WS_PRE || st->ws == WS_PRE_WRAP, lines = keep || st->ws == WS_PRE_LINE;
    bool word = !b->blank;
    while (s < end) {
        char c = *s;
        if (spacing(c)) {
            word = false;
            if (keep) { *o++ = c == '\r' || c == '\f' ? ' ' : c; s++; b->blank = false; continue; }
            bool nl = false;
            while (s < end && spacing(*s)) nl |= *s++ == '\n';
            if (nl && lines) {
                while (o > out && o[-1] == ' ') o--;
                *o++ = '\n';
                b->blank = true;
            } else if (!b->blank) *o++ = ' ', b->blank = true;
            continue;
        }
        b->blank = false;
        if (!st->transform) { *o++ = c; s++; continue; }
        u32 cp = utf8_next(&s, end), t = cp;
        if (st->transform == TT_UPPER || (st->transform == TT_CAPITAL && !word)) t = upper(cp);
        else if (st->transform == TT_LOWER) t = cp_lower(cp);
        if (t >= 0x1C90 && t <= 0x1CBF) t = cp;
        word = cp_is_word(cp) || (word && (cp == '\'' || cp == 0x2019));
        o += utf8_put(o, t);
    }
    *o = 0;
    *out_n = (int)(o - out);
    return out;
}

static void tokenize(Build *b, Box *x) {
    static Vec(Token) v;
    v.n = 0;
    const Style *st = x->st;
    TextStyle ts = text_style(st);
    const char *s = x->t.text, *end = s + x->t.n;
    float space = -1;
    bool wrap = st->ws != WS_NOWRAP && st->ws != WS_PRE;
    bool brk = false; // a break is allowed before the next token
    bool any = false;
    for (const char *p = s; p < end;) {
        Token t = {.at = (int)(p - s), .brk = brk && wrap};
        brk = false;
        if (*p == '\n') {
            t.kind = TK_BREAK; t.n = 1; t.brk = false;
            p++;
        } else if (*p == '\t') {
            t.kind = TK_TAB; t.n = 1; t.w = 0;
            p++;
            brk = true;
        } else if (*p == ' ') {
            const char *q = p;
            while (q < end && *q == ' ') q++;
            if (space < 0) space = text_width(ts, " ", 1) + st->word;
            t.kind = TK_SPACE; t.n = (int)(q - p); t.w = space * (float)t.n;
            t.brk = false; // hangs at the end of the line
            p = q;
            brk = true;
        } else {
            const char *q = p, *stop = NULL;
            u32 prev = 0;
            t.kind = TK_WORD;
            while (q < end && *q != ' ' && *q != '\n' && *q != '\t') {
                const char *c0 = q;
                u32 c = (u8)*q < 0x80 ? (u8)*q++ : utf8_next(&q, end);
                int dir = char_dir(c);
                if (dir && (!t.dir || (t.dir == 3 && dir != 3))) t.dir = (u8)dir & 3;
                if (prev) {
                    bool split = (is_ideograph(c) || is_ideograph(prev)) && !no_start(c);
                    split |= prev == '-' && c0 - p > 1 && dir == 1; // well-known, not -5
                    split |= prev == 0x2013 || prev == 0x2014 || prev == 0x200B;
                    split |= (prev == '/' || prev == '?' || prev == '&') && c0 - p > 24 && dir; // long addresses
                    split |= st->wbreak == WB_BREAK_ALL;
                    if (split) { q = c0; stop = c0; break; }
                }
                if (c == 0xAD) { t.soft = true; stop = q; break; }
                if (c0 - p > 200) { stop = q; break; } // nothing written is longer; keeps every step short
                prev = c;
            }
            t.n = (int)(q - p);
            t.w = text_width(ts, p, t.n);
            brk = stop != NULL && q - p <= 200;
            if (st->wbreak == WB_KEEP_ALL && !t.soft) brk = false;
            p = q;
            any = true;
        }
        vec_push(&v, t);
    }
    x->t.ntok = v.n;
    x->t.tok = arena_alloc(&b->d->boxes, (size_t)MAX(v.n, 1) * sizeof(Token));
    if (v.n) memcpy(x->t.tok, v.v, (size_t)v.n * sizeof(Token));
    for (int i = 0; any && i < v.n && !b->run->has_rtl; i++) b->run->has_rtl = v.v[i].dir == 2;
}

// ── Runs of lines ───────────────────────────────────────────────
static void item(Build *b, int kind, Box *x, bool cont) {
    if (x && kind >= IT_ATOM) x->in = b->nchain ? b->chain[b->nchain - 1] : NULL;
    vec_push(&b->run->items, ((Item){(u8)kind, cont, x}));
}
static void run_open(Build *b) {
    if (b->run) return;
    Box *x = box_new(b, BX_LINES, NULL, b->block->st);
    x->lines = arena_alloc(&b->d->boxes, sizeof *x->lines);
    x->lines->rtl = b->block->st->dir;
    vec_push(&b->d->all_lines, x->lines);
    b->run = x->lines;
    b->run_box = x;
    b->blank = true;
    for (int i = 0; i < b->nchain; i++) item(b, IT_OPEN, b->chain[i], true);
}
// Both directions on these lines: levels for the whole paragraph, and pieces cut where they change
static void run_levels(Build *b, Lines *L) {
    Buf all = {0};
    for (int i = 0; i < L->items.n; i++) {
        const Item *it = &L->items.v[i];
        if (it->kind == IT_TEXT) buf_add(&all, it->box->t.text, (size_t)it->box->t.n);
        else if (it->kind == IT_ATOM) buf_str(&all, "\xEF\xBF\xBC");
        else if (it->kind == IT_BR) buf_ch(&all, '\n');
    }
    u8 *level = xcalloc(all.n + 1, 1);
    text_levels(all.p ? all.p : "", (int)all.n, L->rtl, level);
    int at = 0;
    for (int i = 0; i < L->items.n; i++) {
        const Item *it = &L->items.v[i];
        if (it->kind == IT_ATOM) { it->box->level = level[at]; at += 3; }
        else if (it->kind == IT_BR) at++;
        if (it->kind != IT_TEXT) continue;
        Box *x = it->box;
        TextStyle ts = text_style(x->st);
        Vec(Token) v = {0};
        for (int k = 0; k < x->t.ntok; k++) {
            Token t = x->t.tok[k], piece = t;
            for (int from = t.at, e; from < t.at + t.n; from = e) {
                for (e = from + 1; e < t.at + t.n && level[at + e] == level[at + from]; e++) {}
                piece.at = from; piece.n = e - from;
                piece.level = level[at + from];
                piece.brk = t.brk && from == t.at;
                piece.soft = t.soft && e == t.at + t.n;
                if (t.kind == TK_WORD) piece.w = text_run_in(ts, x->t.text, x->t.n, from, e, piece.level & 1)->width;
                vec_push(&v, piece);
            }
        }
        x->t.ntok = v.n;
        x->t.tok = arena_alloc(&b->d->boxes, (size_t)MAX(v.n, 1) * sizeof(Token));
        if (v.n) memcpy(x->t.tok, v.v, (size_t)v.n * sizeof(Token));
        vec_free(&v);
        at += x->t.n;
    }
    free(level);
    buf_free(&all);
}
static void run_close(Build *b) {
    if (!b->run) return;
    bool full = false;
    for (int i = 0; i < b->run->items.n && !full; i++) {
        const Item *it = &b->run->items.v[i];
        if (it->kind == IT_TEXT) full = it->box->t.n > (it->box->t.text[0] == ' ' && !it->box->t.text[1]);
        else if (it->kind == IT_OPEN || it->kind == IT_CLOSE) {
            const Style *s = it->box->st;
            full = !it->cont && (it->kind == IT_OPEN ? s->pad[LEFT].px + s->bwidth[LEFT] : s->pad[RIGHT].px + s->bwidth[RIGHT]) > 0;
        } else full = it->kind != IT_WBR;
    }
    if (full) {
        for (int i = b->nchain - 1; i >= 0; i--) item(b, IT_CLOSE, b->chain[i], true);
        // Which way the paragraph reads, when it was left to the text
        if (b->run_box->st->dir_auto) {
            int dir = 0;
            for (int i = 0; i < b->run->items.n && !dir; i++) {
                const Box *x = b->run->items.v[i].box;
                if (b->run->items.v[i].kind == IT_TEXT) for (int k = 0; k < x->t.ntok && !dir; k++) if (x->t.tok[k].dir == 1 || x->t.tok[k].dir == 2) dir = x->t.tok[k].dir;
            }
            b->run->rtl = dir == 2;
        }
        if (b->run->has_rtl || b->run->rtl) b->run->has_rtl = true, run_levels(b, b->run);
        box_append(b->block, b->run_box);
    } else vec_free(&b->run->items);
    b->run = NULL;
    b->run_box = NULL;
}

static void build_node(Build *b, Node *n);
static bool table_piece(int d) { return d >= DISP_ROW && d <= DISP_COL_GROUP; }
static bool in_table(const Node *n) { return n->tag != T_TEXT && table_piece(n->st->display); }
static void table_build(Build *b, Box *x, Node *first, const Node *end);
static void build_children(Build *b, Node *n) {
    for (Node *c = n->first; c;) {
        if (!in_table(c) || (c->quote && b->d->folded) || c->st->position == POS_ABSOLUTE || c->st->floats) { build_node(b, c); c = c->next; continue; }
        Node *end = c->next, *last = c; // rows and cells without their table: one is put around them
        for (; end && (in_table(end) || (end->tag == T_TEXT && end->ws)); end = end->next) if (end->tag != T_TEXT) last = end;
        end = last->next;
        Style *s = (Style *)plain_style(b, c->parent->st, DISP_TABLE);
        s->border_box = 1;
        if (!s->collapse && c->parent->tag != T_table) s->spacing_h = s->spacing_v = 0;
        Box *x = box_new(b, BX_TABLE, NULL, s);
        x->bfc = true;
        run_close(b);
        box_append(b->block, x);
        table_build(b, x, c, end);
        c = end;
    }
}
typedef struct { Box *block, *run_box; Lines *run; int nchain; bool blank; Box *chain[64]; } Saved;
static Saved *enter(Build *b, Box *block) { // a new container; the lines around it stay open
    Saved *s = xmalloc(sizeof *s);
    s->block = b->block; s->run_box = b->run_box; s->run = b->run; s->nchain = b->nchain; s->blank = b->blank;
    memcpy(s->chain, b->chain, (size_t)b->nchain * sizeof *s->chain);
    b->block = block;
    b->run = NULL;
    b->run_box = NULL;
    b->nchain = 0;
    return s;
}
static void leave(Build *b, Saved *s) {
    run_close(b);
    b->block = s->block; b->run_box = s->run_box; b->run = s->run; b->nchain = s->nchain; b->blank = s->blank;
    memcpy(b->chain, s->chain, (size_t)b->nchain * sizeof *s->chain);
    free(s);
}

static void leaf(Build *b, Box *x) {
    x->seq = b->d->leafs.n;
    x->run = b->run;
    if (b->run) x->br_before = b->run->breaks, b->run->breaks = 0;
    vec_push(&b->d->leafs, x);
}
static void add_text(Build *b, Node *n, const Style *st, const char *s, int len) {
    if (!b->run && st->ws != WS_PRE && st->ws != WS_PRE_WRAP) { // white space between blocks opens nothing
        int i = 0;
        while (i < len && spacing(s[i]) && !(st->ws == WS_PRE_LINE && s[i] == '\n')) i++;
        if (i == len) return;
    }
    run_open(b);
    int k;
    char *t = collapse_text(b, s, len, st, &k);
    if (!k) return;
    Box *x = box_new(b, BX_TEXT, n, st);
    x->t.text = t;
    x->t.n = k;
    x->in = b->nchain ? b->chain[b->nchain - 1] : NULL;
    for (Box *p = b->block; p && !x->marker; p = p->parent) x->marker = p->marker;
    leaf(b, x);
    tokenize(b, x);
    item(b, IT_TEXT, x, false);
}

// ── Lists ───────────────────────────────────────────────────────
static void roman(char *out, int v, bool up) {
    static const struct { int v; const char *s; } r[] = {{1000, "m"}, {900, "cm"}, {500, "d"}, {400, "cd"}, {100, "c"}, {90, "xc"}, {50, "l"}, {40, "xl"},
                                                         {10, "x"}, {9, "ix"}, {5, "v"}, {4, "iv"}, {1, "i"}};
    char *o = out;
    for (int i = 0; i < COUNT(r); i++)
        for (; v >= r[i].v; v -= r[i].v)
            for (const char *s = r[i].s; *s; s++) *o++ = (char)(up ? *s - 32 : *s);
    *o = 0;
}
static char *marker_text(Build *b, Node *li, const Style *st) {
    if (st->list == LS_NONE) return NULL;
    if (st->list <= LS_SQUARE) return (char *)(st->list == LS_DISC ? "•" : st->list == LS_CIRCLE ? "◦" : "▪");
    int v = li_number(li);
    v = CLAMP(v, -99999, 99999);
    char t[64];
    if (st->list == LS_DECIMAL0) snprintf(t, sizeof t, "%02d.", v);
    else if ((st->list == LS_LOWER_ROMAN || st->list == LS_UPPER_ROMAN) && v > 0 && v < 4000) { roman(t, v, st->list == LS_UPPER_ROMAN); strcat(t, "."); }
    else if ((st->list == LS_LOWER_ALPHA || st->list == LS_UPPER_ALPHA) && v > 0) {
        char r[16];
        int k = 0;
        for (int x = v; x > 0 && k < 15; x = (x - 1) / 26) r[k++] = (char)((st->list == LS_LOWER_ALPHA ? 'a' : 'A') + (x - 1) % 26);
        int o = 0;
        while (k) t[o++] = r[--k];
        t[o++] = '.';
        t[o] = 0;
    } else if (st->list == LS_LOWER_GREEK && v > 0 && v < 25) {
        int k = utf8_put(t, 0x3B1 + (u32)v - 1 + (v > 17));
        t[k] = '.', t[k + 1] = 0;
    } else snprintf(t, sizeof t, "%d.", v);
    return arena_strndup(&b->d->boxes, t, strlen(t));
}

// ── Tables ──────────────────────────────────────────────────────
static int span_of(const Node *n, AttrId id) {
    const char *v = attr_get(n, id);
    return v ? CLAMP(atoi(v), 1, MAX_SPAN) : 1;
}
typedef struct { Build *b; Box *table; Table *t; Box *row; int nrow, col; Color ground; Vec(int) open; Saved *stray; Box *stray_cell; } Rows; // open: rows still to cover, by column

static void row_begin(Rows *r, Node *n, const Style *st) {
    if (r->ground && !st->bg) { // the group's ground belongs to its rows
        Style *s = arena_alloc(&r->b->d->boxes, sizeof *s);
        *s = *st;
        s->bg = r->ground;
        st = s;
    }
    r->row = box_new(r->b, BX_ROW, n, st);
    box_append(r->table, r->row);
    vec_push(&r->t->rows, r->row);
    r->nrow = r->t->rows.n - 1;
    r->col = 0;
}
static void row_end(Rows *r) {
    for (int i = 0; i < r->open.n; i++) if (r->open.v[i] > 0) r->open.v[i]--;
    r->row = NULL;
}
static Box *cell_add(Rows *r, Node *n, const Style *st) {
    while (r->col < r->open.n && r->open.v[r->col] > 0) r->col++;
    int cs = n ? span_of(n, A_colspan) : 1, rs = n ? span_of(n, A_rowspan) : 1;
    if (r->col + cs > 4000) cs = MAX(1, 4000 - r->col);
    Box *x = box_new(r->b, BX_CELL, n, st);
    if (n) n->number = r->col;
    x->bfc = true;
    box_append(r->row, x);
    vec_push(&r->t->cells, ((Cell){x, r->nrow, r->col, rs, cs}));
    while (r->open.n < r->col + cs) vec_push(&r->open, 0);
    for (int i = 0; i < cs; i++) r->open.v[r->col + i] = rs;
    r->col += cs;
    r->t->cols = MAX(r->t->cols, r->col);
    return x;
}
static void stray_end(Rows *r) {
    if (r->stray) leave(r->b, r->stray), r->stray = NULL;
}
static void col_add(Node *n, Dims *w) {
    for (int i = span_of(n, A_span); i > 0 && w->n < 4000; i--) vec_push(w, n->st->width);
}
static void rows_build(Rows *r, Node *from, const Node *end, Dims *cols) { // head groups are taken where they stand
    Build *b = r->b;
    for (Node *n = from; n && n != end; n = n->next) {
        int d = n->tag == T_TEXT ? -1 : n->st->display;
        if (d == DISP_NONE || (n->tag == T_TEXT && n->ws) || (d >= 0 && n->st->position == POS_ABSOLUTE)) continue;
        if (n->tag == T_toggle && !b->d->has_quote) continue;
        if (d == DISP_ROW) { stray_end(r); if (r->row) row_end(r); row_begin(r, n, n->st);
            for (Node *c = n->first; c; c = c->next) {
                if (c->tag != T_TEXT && c->st->display == DISP_NONE) continue;
                if (c->tag != T_TEXT && c->st->display == DISP_CELL) {
                    stray_end(r);
                    Box *x = cell_add(r, c, c->st);
                    Saved *s = enter(b, x);
                    build_children(b, c);
                    leave(b, s);
                } else if (!(c->tag == T_TEXT && c->ws)) {
                    if (!r->stray) {
                        r->stray_cell = cell_add(r, NULL, plain_style(b, n->st, DISP_CELL));
                        r->stray = enter(b, r->stray_cell);
                    }
                    build_node(b, c);
                }
            }
            stray_end(r);
            row_end(r);
        } else if (d == DISP_ROW_GROUP || d == DISP_HEAD_GROUP || d == DISP_FOOT_GROUP) {
            stray_end(r);
            if (r->row) row_end(r);
            r->ground = n->st->bg;
            if (b->depth < MAX_DEPTH) b->depth++, rows_build(r, n->first, NULL, cols), b->depth--;
            if (r->row) row_end(r);
            r->ground = 0;
        } else if (d == DISP_CELL) {
            stray_end(r);
            if (!r->row) row_begin(r, NULL, plain_style(b, r->table->st, DISP_ROW));
            Box *x = cell_add(r, n, n->st);
            Saved *s = enter(b, x);
            build_children(b, n);
            leave(b, s);
        } else if (d == DISP_CAPTION && !r->t->caption) {
            Box *x = box_new(b, BX_BLOCK, n, n->st);
            x->bfc = true;
            x->parent = r->table;
            r->t->caption = x;
            Saved *s = enter(b, x);
            build_children(b, n);
            leave(b, s);
        } else if (d == DISP_COL) col_add(n, cols);
        else if (d == DISP_COL_GROUP) {
            bool any = false;
            for (Node *c = n->first; c; c = c->next) if (c->tag == T_col) col_add(c, cols), any = true;
            if (!any) col_add(n, cols);
        } else {
            if (!r->stray) {
                if (!r->row) row_begin(r, NULL, plain_style(b, r->table->st, DISP_ROW));
                r->stray_cell = cell_add(r, NULL, plain_style(b, r->table->st, DISP_CELL));
                r->stray = enter(b, r->stray_cell);
            }
            build_node(b, n);
        }
    }
}
// border-collapse: of the borders that meet, the widest is drawn, by the cell it belongs to
static void side_take(Box *x, int side, const Style *from, int fs) {
    Style *s = (Style *)x->st; // a copy of our own
    s->bwidth[side] = from ? from->bwidth[fs] : 0;
    s->bstyle[side] = from ? from->bstyle[fs] : 0;
    s->bcolor[side] = from ? from->bcolor[fs] : 0;
}
static void table_collapse(Build *b, Box *x) {
    Table *t = x->table;
    size_t size = (size_t)t->rows.n * (size_t)t->cols;
    if (!size || size > 1000000) return;
    int *grid = xcalloc(size, sizeof *grid); // which cell, counted from 1
    for (int i = 0; i < t->cells.n; i++) {
        Cell *c = &t->cells.v[i];
        Style *s = arena_alloc(&b->d->boxes, sizeof *s);
        *s = *c->box->st;
        c->box->st = s;
        for (int r = c->row; r < c->row + c->rs; r++) for (int k = c->col; k < c->col + c->cs; k++) grid[(size_t)r * (size_t)t->cols + (size_t)k] = i + 1;
        const Style *row = t->rows.v[c->row]->st, *end = t->rows.v[c->row + c->rs - 1]->st;
        if (row->bwidth[TOP] > s->bwidth[TOP]) side_take(c->box, TOP, row, TOP);
        if (end->bwidth[BOTTOM] > s->bwidth[BOTTOM]) side_take(c->box, BOTTOM, end, BOTTOM);
        if (c->col == 0 && x->st->bwidth[LEFT] > s->bwidth[LEFT]) side_take(c->box, LEFT, x->st, LEFT);
        if (c->row == 0 && x->st->bwidth[TOP] > s->bwidth[TOP]) side_take(c->box, TOP, x->st, TOP);
        if (c->col + c->cs == t->cols && x->st->bwidth[RIGHT] > s->bwidth[RIGHT]) side_take(c->box, RIGHT, x->st, RIGHT);
        if (c->row + c->rs == t->rows.n && x->st->bwidth[BOTTOM] > s->bwidth[BOTTOM]) side_take(c->box, BOTTOM, x->st, BOTTOM);
    }
    for (int i = 0; i < t->cells.n; i++) {
        const Cell *c = &t->cells.v[i];
        for (int side = 0; side < 2; side++) { // the neighbour above, the one to the left
            int r = side ? c->row : c->row - 1, k = side ? c->col - 1 : c->col, o = r < 0 || k < 0 ? 0 : grid[(size_t)r * (size_t)t->cols + (size_t)k];
            if (!o) continue;
            Box *other = t->cells.v[o - 1].box;
            int mine = side ? LEFT : TOP, theirs = side ? RIGHT : BOTTOM;
            float a = c->box->st->bwidth[mine], z = other->st->bwidth[theirs];
            if (a > z && c->rs == 1 && c->cs == 1) side_take(other, theirs, NULL, 0);
            else if (z > 0) side_take(c->box, mine, NULL, 0);
        }
    }
    free(grid);
}
static void table_build(Build *b, Box *x, Node *first, const Node *end) {
    x->table = arena_alloc(&b->d->boxes, sizeof *x->table);
    vec_push(&b->d->all_tables, x->table);
    Rows r = {.b = b, .table = x, .t = x->table};
    Dims cols = {0};
    Saved *s = enter(b, x);
    rows_build(&r, first, end, &cols);
    stray_end(&r);
    if (r.row) row_end(&r);
    leave(b, s);
    Table *t = x->table;
    t->colw = arena_alloc(&b->d->boxes, (size_t)MAX(t->cols, 1) * sizeof(Dim));
    for (int i = 0; i < t->cols && i < cols.n; i++) t->colw[i] = cols.v[i];
    for (int i = 0; i < t->cells.n; i++) t->cells.v[i].rs = MIN(t->cells.v[i].rs, t->rows.n - t->cells.v[i].row);
    vec_free(&cols);
    vec_free(&r.open);
    if (x->st->collapse) table_collapse(b, x);
}

// ── One element ─────────────────────────────────────────────────

static void fill(Build *b, Box *x, Node *n) {
    Saved *s = enter(b, x);
    if (n->tag == T_input) {
        const char *v = attr_get(n, A_value);
        const char *type = attr_get(n, A_type);
        if (str_ieq(type, "checkbox") || str_ieq(type, "radio")) v = attr_named(n, "checked") ? "✓" : " ";
        add_text(b, n, x->st, v ? v : "", v ? (int)strlen(v) : 0);
    } else build_children(b, n);
    leave(b, s);
}
static Box *image_box(Build *b, Node *n) {
    Page *d = b->d;
    Box *x = box_new(b, BX_IMAGE, n, n->st);
    bool pending = false, blocked = false;
    const char *url = image_url(n);
    const Image *size = NULL;
    if (url && from_web(url) && !n->cleared) d->undecided++, pending = true;
    else x->img.im = url ? page_image(d, url, &pending, &blocked, &x->pic_no, &size) : NULL;
    if (size) x->img.w = size->w, x->img.h = size->h;
    x->pending = pending;
    x->blocked = blocked;
    if (blocked) d->blocked++;
    const char *alt = attr_get(n, A_alt);
    if (!alt || !*alt) alt = attr_get(n, A_title);
    x->img.alt = alt ? alt : "";
    leaf(b, x);
    return x;
}
static void build_node(Build *b, Node *n) {
    if (b->boxes > MAX_NODES || b->depth > MAX_DEPTH + 40) return;
    Page *d = b->d;
    if (n->quote && d->folded && n->tag != T_toggle) return;
    if (n->tag == T_TEXT) { add_text(b, n, n->st, n->text, n->n); return; }
    const Style *st = n->st;
    if (st->display == DISP_NONE && n->tag != T_toggle) return;
    if (n->tag == T_toggle) {
        if (!d->has_quote) return;
        run_close(b);
        Box *x = box_new(b, BX_TOGGLE, n, plain_style(b, st, DISP_BLOCK));
        box_append(b->block, x);
        d->button = true;
        return;
    }
    b->depth++;
    if (n->tag == T_br) {
        if (st->clear) {
            run_open(b);
            item(b, IT_BR, box_new(b, BX_INLINE, n, st), false);
        } else { run_open(b); item(b, IT_BR, NULL, false); }
        b->run->breaks++;
        b->blank = true;
    } else if (n->tag == T_wbr) { run_open(b); item(b, IT_WBR, NULL, false); }
    else if (n->tag == T_img) {
        if (!n->tracker) {
            Box *x = image_box(b, n);
            if (st->position == POS_ABSOLUTE) x->abs = true;
            if (st->floats || x->abs) {
                x->floats = st->floats != 0;
                if (b->run) item(b, x->abs ? IT_ABS : IT_FLOAT, x, false), x->parent = b->run_box; else box_append(b->block, x);
            } else if (st->display == DISP_BLOCK || st->display == DISP_TABLE || b->block->kind == BX_FLEX) {
                run_close(b);
                box_append(b->block, x);
            } else {
                run_open(b);
                item(b, IT_ATOM, x, false);
                x->parent = b->run_box;
                b->blank = false;
            }
        }
    } else if (st->display == DISP_CONTENTS) build_children(b, n);
    else if (st->display == DISP_INLINE && b->block->kind != BX_FLEX) {
        Box *x = box_new(b, BX_INLINE, n, st);
        x->in = b->nchain ? b->chain[b->nchain - 1] : NULL;
        bool chained = b->nchain < COUNT(b->chain);
        if (!b->run && !n->first && !st->bwidth[LEFT] && st->pad[LEFT].px <= 0 && st->pad[RIGHT].px <= 0) { b->depth--; return; }
        run_open(b);
        item(b, IT_OPEN, x, false);
        Lines *mine = b->run;
        if (chained) b->chain[b->nchain++] = x;
        if (n->tag == T_q) add_text(b, NULL, st, "“", 3);
        build_children(b, n);
        if (n->tag == T_q) add_text(b, NULL, st, "”", 3);
        if (chained) b->nchain--;
        if (b->run && (b->run == mine || chained)) item(b, IT_CLOSE, x, false);
    } else {
        int disp = st->display;
        bool in_line = disp == DISP_INLINE_BLOCK || disp == DISP_INLINE_TABLE || disp == DISP_INLINE_FLEX;
        if (table_piece(disp)) disp = DISP_BLOCK; // where no table can be made
        int kind = n->tag == T_hr ? BX_RULE : disp == DISP_TABLE || disp == DISP_INLINE_TABLE ? BX_TABLE : disp == DISP_FLEX || disp == DISP_INLINE_FLEX ? BX_FLEX : BX_BLOCK;
        Box *x = box_new(b, kind, n, st);
        x->floats = st->floats != 0;
        x->abs = st->position == POS_ABSOLUTE;
        x->bfc = x->floats || x->abs || in_line || st->clip || kind != BX_BLOCK || b->block->kind == BX_FLEX;
        if (b->block->kind == BX_FLEX) in_line = false, x->floats = false;
        if (x->abs || x->floats) {
            if (b->run) item(b, x->abs ? IT_ABS : IT_FLOAT, x, false), x->parent = b->run_box; else box_append(b->block, x);
        } else if (in_line) {
            run_open(b);
            item(b, IT_ATOM, x, false);
            x->parent = b->run_box;
            b->blank = false;
        } else {
            run_close(b);
            box_append(b->block, x);
        }
        if (n->tag == T_li && st->display == DISP_LIST_ITEM) x->marker = marker_text(b, n, st);
        if (kind == BX_TABLE) table_build(b, x, n->first, NULL);
        else if (kind != BX_RULE) fill(b, x, n);
    }
    b->depth--;
}

// ── The whole letter ────────────────────────────────────────────
void boxes_free(Page *d) {
    for (int i = 0; i < d->all_lines.n; i++) {
        vec_free(&d->all_lines.v[i]->items);
        vec_free(&d->all_lines.v[i]->frags);
        vec_free(&d->all_lines.v[i]->lines);
    }
    for (int i = 0; i < d->all_tables.n; i++) {
        vec_free(&d->all_tables.v[i]->cells);
        vec_free(&d->all_tables.v[i]->rows);
        free(d->all_tables.v[i]->min);
    }
    easel_turn(&d->easel);
    d->all_lines.n = d->all_tables.n = d->leafs.n = 0;
    d->root = NULL;
    arena_reset(&d->boxes);
}
void boxes_build(Page *d) {
    boxes_free(d);
    d->blocked = 0;
    d->button = false;
    Build *b = xcalloc(1, sizeof *b);
    b->d = d;
    Node *body = d->tree.body;
    Box *root = box_new(b, BX_BLOCK, body, body->st);
    root->bfc = true;
    d->root = b->block = root;
    b->blank = true;
    if (body->st->display != DISP_NONE) build_children(b, body);
    run_close(b);
    free(b);
}
