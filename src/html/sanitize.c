// A letter's HTML made harmless for quoting, and turned into plain text.
#include "html/style.h"
#include <math.h>

void html_escape(Buf *out, const char *s, int n) {
    if (n < 0) n = s ? (int)strlen(s) : 0;
    int from = 0;
    for (int i = 0; i < n; i++) {
        const char *r = s[i] == '<' ? "&lt;" : s[i] == '>' ? "&gt;" : s[i] == '&' ? "&amp;" : s[i] == '"' ? "&quot;" : NULL;
        if (!r) continue;
        buf_add(out, s + from, (size_t)(i - from));
        buf_str(out, r);
        from = i + 1;
    }
    buf_add(out, s + from, (size_t)(n - from));
}

// ── Declarations ────────────────────────────────────────────────
static bool contains(const char *s, size_t n, const char *w) { return find_ci(s, s + n, w) != NULL; }
static bool name_is(const char *s, size_t n, const char *w) { return strlen(w) == n && find_ci(s, s + n, w); }
// Colours, sums and gradients: every other function may fetch something, today or in the next browser (url, image, image-set, cross-fade, src)
static bool only_harmless_functions(const char *v, size_t n) {
    static const char *const good[] = {"rgb", "rgba", "hsl", "hsla", "calc", "min", "max", "clamp", "linear-gradient", "radial-gradient", "repeating-linear-gradient", "repeating-radial-gradient"};
    for (size_t i = 0; i < n; i++) {
        if (v[i] != '(') continue;
        size_t from = i;
        while (from && (((v[from - 1] | 32) >= 'a' && (v[from - 1] | 32) <= 'z') || v[from - 1] == '-' || (v[from - 1] >= '0' && v[from - 1] <= '9'))) from--;
        bool ok = from == i; // a bracket in a sum
        for (int k = 0; k < COUNT(good) && !ok; k++) ok = name_is(v + from, i - from, good[k]);
        if (!ok) return false;
    }
    return true;
}
bool css_harmless(const char *s, size_t n) {
    return !contains(s, n, "expression") && !contains(s, n, "javascript") && !contains(s, n, "behavior") && !contains(s, n, "binding") && !memchr(s, '@', n) && !memchr(s, '\\', n) && !memchr(s, '<', n) &&
           only_harmless_functions(s, n);
}
void css_safe_decls(const char *s, size_t n, Buf *out) {
    static const char *const good[] = {"color", "background", "background-color", "font", "font-size", "font-family", "font-weight", "font-style", "line-height",
        "letter-spacing", "word-spacing", "text-align", "text-decoration", "text-decoration-line", "text-decoration-color", "text-transform", "text-indent", "white-space",
        "word-break", "word-wrap", "overflow-wrap", "direction", "list-style", "list-style-type", "list-style-position", "border-collapse", "border-spacing", "display", "float",
        "clear", "vertical-align", "box-sizing", "table-layout", "opacity", "width", "height", "min-width", "max-width", "min-height", "max-height", "overflow", "gap", "flex",
        "flex-direction", "flex-wrap", "justify-content", "align-items", "box-shadow", "background-image", "background-size", "background-position", "background-repeat"};
    const char *end = s + n, *name, *val;
    size_t nn, vn;
    bool imp, any = false;
    while (decl_next(&s, end, &name, &nn, &val, &vn, &imp)) {
        bool ok = !nn ? false : (nn >= 6 && find_ci(name, name + 6, "border")) || (nn >= 6 && find_ci(name, name + 6, "margin")) ||
                  (nn >= 7 && find_ci(name, name + 7, "padding"));
        for (int i = 0; i < COUNT(good) && !ok; i++) ok = name_is(name, nn, good[i]);
        if (!ok || !vn || vn > 1000) continue;
        for (size_t i = 0; i < nn; i++) if (!((name[i] | 32) >= 'a' && (name[i] | 32) <= 'z') && name[i] != '-') ok = false;
        if (!ok) continue;
        size_t from = out->n;
        if (any) buf_ch(out, ';');
        buf_add(out, name, nn);
        buf_ch(out, ':');
        buf_add(out, val, vn);
        if (!css_harmless(out->p + from, out->n - from)) { out->p[out->n = from] = 0; continue; } // the same question as the program asks when it gets it back
        any = true;
        if (imp) buf_str(out, " !important");
    }
}
bool css_declares_hidden(const char *style) {
    const char *s = style, *end = s + strlen(s), *name, *val;
    size_t nn, vn;
    bool imp;
    while (decl_next(&s, end, &name, &nn, &val, &vn, &imp)) {
        if (name_is(name, nn, "display") && name_is(val, vn, "none")) return true;
        if (name_is(name, nn, "visibility") && name_is(val, vn, "hidden")) return true;
        if ((name_is(name, nn, "max-height") || name_is(name, nn, "opacity") || name_is(name, nn, "mso-hide")) && vn && (*val == '0' || name_is(val, vn, "all")) &&
            (vn == 1 || val[1] == 'p')) return true;
    }
    return false;
}
static void put_color(Buf *out, const char *name, Color c) { buf_fmt(out, "%s:#%06x;", name, c & 0xFFFFFF); }
void css_inline(Buf *out, const Style *st, const Style *parent, float zoom) { // what this style changes, in the design's own colours
    if (!st->ink_auto && st->ink_src >> 24 && (!parent || st->ink_src != parent->ink_src)) put_color(out, "color", st->ink_src);
    if (st->bg >> 24 && (!parent || parent->bg_src != st->bg_src)) put_color(out, "background-color", st->bg_src);
    if (parent && st->weight != parent->weight) buf_fmt(out, "font-weight:%d;", st->weight);
    if (parent && st->italic != parent->italic) buf_fmt(out, "font-style:%s;", st->italic ? "italic" : "normal");
    if (parent && st->size >= 1 && fabsf(st->size - parent->size) > 0.4f) { // around columns the size is often 0, and nothing times 0 is seen again
        if (parent->size > 1) buf_fmt(out, "font-size:%.2fem;", (double)(st->size / parent->size)); else buf_fmt(out, "font-size:%.1fpx;", (double)(st->size / zoom));
    }
    if (parent && st->family != parent->family) buf_fmt(out, "font-family:%s;", st->family == FAM_MONO ? "monospace" : st->family == FAM_SERIF ? "serif" : "sans-serif");
}

// ── Sanitising ──────────────────────────────────────────────────
static bool plain_name(const char *s) {
    for (const char *p = s; *p; p++) if (!((*p | 32) >= 'a' && (*p | 32) <= 'z') && !(*p >= '0' && *p <= '9')) return false;
    return *s != 0;
}
static void open_tag(const Node *n, Buf *out) {
    static const AttrId keep[] = {A_align, A_valign, A_bgcolor, A_border, A_bordercolor, A_cellpadding, A_cellspacing, A_colspan, A_rowspan, A_width, A_height, A_color,
                                  A_face, A_size, A_dir, A_start, A_type, A_value, A_alt, A_title, A_nowrap, A_span, A_cite, A_text, A_clear, A_hspace, A_vspace};
    buf_fmt(out, "<%s", n->tag == T_OTHER ? "span" : n->tag == T_body ? "div" : tag_name(n));
    for (int i = 0; i < n->nattr; i++) {
        const Attr *a = &n->attr[i];
        bool ok = false;
        for (int k = 0; k < COUNT(keep) && !ok; k++) ok = a->id == keep[k];
        if (a->id == A_text && n->tag != T_body) ok = false;
        if (a->id == A_cite) ok = link_ok(a->val);
        if (a->id == A_href && n->tag == T_a) ok = link_ok(a->val);
        if (a->id == A_src && n->tag == T_img) ok = image_quotable(a->val);
        if (a->id == A_style) {
            Buf css = {0};
            css_safe_decls(a->val, strlen(a->val), &css);
            if (css.n) { buf_str(out, " style=\""); html_escape(out, css.p, (int)css.n); buf_ch(out, '"'); }
            buf_free(&css);
            continue;
        }
        if (!ok) continue;
        buf_fmt(out, " %s=\"", a->name);
        html_escape(out, a->val, -1);
        buf_ch(out, '"');
    }
    buf_ch(out, '>');
}
static bool dropped(const Node *n) {
    switch (n->tag) {
    case T_input: case T_button: case T_select: case T_textarea: case T_option: case T_embed: case T_area: case T_map: case T_video: case T_toggle: case T_wbr: return true;
    default: return tag_flags(n->tag) & TF_H;
    }
}
static bool only_inside(const Node *n) { return n->tag == T_form || n->tag == T_label || (n->tag == T_OTHER && !(n->text && plain_name(n->text))) || n->tag == T_picture; }
// Nobody has read what the sender hides, so nobody shall send it on without knowing (363). What that is says the reader's own look at the
// letter, sight_mark: laid out at its usual width, whatever way it was hidden
static void sight_note(Page *d) {
    page_layout(d, 700, 1);
    sight_mark(d);
    for (int i = 0; i < d->leafs.n; i++) for (Node *n = d->leafs.v[i]->unseen ? NULL : d->leafs.v[i]->node; n && !n->seen; n = n->parent) n->seen = true;
    for (Node *x = d->tree.body; x; x = node_next(x, d->tree.body)) // words and pictures without a box, or with one that nobody can see
        if (!x->seen && (x->tag == T_TEXT ? !x->ws : x->tag == T_img)) for (Node *n = x; n && !n->unseen; n = n->parent) n->unseen = true;
}
static bool never_shown(const Node *n) { return !n->seen && (n->unseen || (n->st && n->st->display == DISP_NONE)); } // what is empty stays: a line, a cell, a ground

void page_sanitize(const char *html, size_t n, Buf *out) {
    Page *d = page_bare(html, n);
    Tree *t = &d->tree;
    sight_note(d);
    // Rules of a sheet become part of the elements: quoted somewhere else, the sheet would not come along
    Css *css = t->sheets.n ? css_new(&d->dom) : NULL;
    if (css) {
        for (int i = 0; i < t->sheets.n; i++) css_add(css, t->sheets.v[i].p, t->sheets.v[i].n, t->sheets.v[i].media, false);
        css_inline_rules(css, t);
    }
    bool own_ground = attr_get(t->body, A_style) || attr_get(t->body, A_bgcolor);
    if (own_ground) open_tag(t->body, out);
    Node *x = t->body->first;
    while (x) {
        bool skip = never_shown(x) || (x->tag != T_TEXT && dropped(x));
        if (x->tag == T_img && (image_is_tracker(x, attr_get(x, A_src)) || image_declares_hidden(x))) skip = true;
        if (x->tag == T_TEXT) { if (!skip) html_escape(out, x->text, x->n); }
        else if (!skip && !only_inside(x)) open_tag(x, out);
        if (x->first && !skip) { x = x->first; continue; }
        for (;;) { // close what ends here
            if (x->tag != T_TEXT && !skip && !only_inside(x) && !(tag_flags(x->tag) & TF_V)) buf_fmt(out, "</%s>", x->tag == T_OTHER ? "span" : tag_name(x));
            skip = false;
            if (x->next) { x = x->next; break; }
            x = x->parent;
            if (!x || x == t->body) { x = NULL; break; }
        }
    }
    if (own_ground) buf_str(out, "</div>");
    buf_add(out, "", 0);
    css_free(css);
    page_free(d);
}

// ── Plain text ──────────────────────────────────────────────────
typedef struct { Buf *out; int breaks; bool gap, any; int depth, before; } Plain; // before: depth of the last line
static void plain_break(Plain *p, int n) { p->breaks = MAX(p->breaks, n); p->gap = false; }
static void plain_flush(Plain *p) { // before the next word: the line ends collected so far
    if (p->breaks && p->any) for (int i = 0; i < p->breaks; i++) {
        if (i) for (int k = 0; k < MIN(p->depth, p->before); k++) buf_ch(p->out, '>');
        buf_ch(p->out, '\n');
    }
    if (p->breaks || !p->any) {
        for (int k = 0; k < p->depth; k++) buf_ch(p->out, '>');
        if (p->depth) buf_ch(p->out, ' ');
    } else if (p->gap) buf_ch(p->out, ' ');
    p->breaks = 0;
    p->gap = false;
    p->any = true;
    p->before = p->depth;
}
static void plain_words(Plain *p, const char *s, int n, bool pre) {
    for (int i = 0; i < n;) {
        char c = s[i];
        if (pre && c == '\n') { p->breaks++; i++; continue; }
        if ((u8)c <= ' ') {
            if (pre) { plain_flush(p); buf_ch(p->out, c == '\t' ? '\t' : ' '); } else p->gap = p->gap || (p->any && !p->breaks);
            i++;
            continue;
        }
        int j = i;
        while (j < n && (u8)s[j] > ' ') j++;
        plain_flush(p);
        for (int k = i; k < j; k++) {
            if (k + 1 < j && (u8)s[k] == 0xC2 && (u8)s[k + 1] == 0xA0) buf_ch(p->out, ' '), k++;
            else if (k + 1 < j && (u8)s[k] == 0xC2 && (u8)s[k + 1] == 0xAD) k++;
            else if (k + 2 < j && (u8)s[k] == 0xE2 && (u8)s[k + 1] == 0x80 && (u8)s[k + 2] == 0x8B) k += 2; // but not the joiners behind it: emoji and Persian words are made with them
            else buf_ch(p->out, s[k]);
        }
        i = j;
    }
}
static bool keeps_lines(const char *style, bool pre) { // white-space, where a style attribute says it
    const char *name, *v;
    size_t nn, vn;
    bool imp;
    for (const char *s = style, *end = s ? s + strlen(s) : s; s && decl_next(&s, end, &name, &nn, &v, &vn, &imp);)
        if (nn == 11 && !strncasecmp(name, "white-space", 11)) pre = (vn >= 3 && !strncasecmp(v, "pre", 3)) || (vn == 12 && !strncasecmp(v, "break-spaces", 12));
    return pre;
}
static char list_kind(const Node *li) { // 'a' for a, b, c: somebody may have written "see b"
    for (const Node *n = li; n && (n == li || n == li->parent); n = n->parent) {
        const char *type = attr_get(n, A_type), *style = attr_get(n, A_style), *is = style ? strcasestr(style, "list-style") : NULL;
        const char *end = is ? strchrnul(is, ';') : NULL;
        static const struct { char name[12]; char kind; } kinds[] = {{"lower-alpha", 'a'}, {"lower-latin", 'a'}, {"upper-alpha", 'A'}, {"upper-latin", 'A'}, {"lower-roman", 'i'}, {"upper-roman", 'I'}, {"decimal", '1'}};
        for (int i = 0; is && i < COUNT(kinds); i++) { const char *at = strcasestr(is, kinds[i].name); if (at && at < end) return kinds[i].kind; }
        if (type && *type && !type[1] && strchr("1aAiI", *type)) return *type;
    }
    return '1';
}
static bool struck_out(const Node *n, const char *style) {
    const char *is = style ? strcasestr(style, "line-through") : NULL;
    return n->tag == T_s || n->tag == T_strike || n->tag == T_del || (is && !(tag_flags(n->tag) & TF_B));
}
static void plain_node(Plain *p, const Node *n, bool pre, int level) {
    if (level > MAX_DEPTH + 4) return;
    if (n->tag == T_TEXT) {
        if (!(pre && n->ws && (p->breaks || !p->any) && memchr(n->text, '\n', (size_t)n->n))) plain_words(p, n->text, n->n, pre); // else it only sets the source in lines
        return;
    }
    if (dropped(n) && n->tag != T_button) return;
    const char *st = attr_get(n, A_style);
    if (st && css_declares_hidden(st)) return;
    int f = tag_flags(n->tag);
    bool own = n->tag == T_OTHER && n->text && str_starts(n->text, "x-");
    bool block = f & TF_B || n->tag == T_table || n->tag == T_tr || own, wide = n->tag == T_p || n->tag == T_blockquote || n->tag == T_ul || n->tag == T_ol || (n->tag >= T_h1 && n->tag <= T_h6);
    switch (n->tag) {
    case T_br: p->breaks++; p->gap = false; return;
    case T_hr: plain_break(p, 1); plain_flush(p); buf_str(p->out, "--------------------"); plain_break(p, 1); return;
    case T_img: { const char *alt = attr_get(n, A_alt); if (alt && *alt) plain_words(p, alt, (int)strlen(alt), false); return; }
    default: break;
    }
    if (block) plain_break(p, wide ? 2 : 1);
    if (n->tag == T_td || n->tag == T_th) if (n->prev && p->any && !p->breaks) p->gap = true;
    bool quote = n->tag == T_blockquote || (own && str_eq(n->text, "x-quote"));
    if (quote && p->depth < 20) p->depth++; else quote = false;
    if (n->tag == T_li) {
        plain_flush(p);
        for (const Node *a = n->parent; a; a = a->parent) if ((a->tag == T_ul || a->tag == T_ol) && a->parent && a->parent->tag == T_li) buf_str(p->out, "  ");
        if (n->parent && n->parent->tag == T_ol) {
            char no[32];
            text_count(list_kind(n), li_number((Node *)n), no);
            buf_fmt(p->out, "%s.", no);
        }
        else buf_str(p->out, "*");
        p->gap = true;
    }
    const bool up = n->tag == T_sup, script = (up || n->tag == T_sub) && n->first, struck = struck_out(n, st) && n->first;
    const Node *word = script ? n->first : NULL;
    while (word && word->tag != T_TEXT && !(tag_flags(word->tag) & TF_B)) word = word->first;
    if (((script || struck) && p->gap) || (word && word->tag == T_TEXT && !word->ws)) plain_flush(p); // the space, the line end and the sign of a quotation stand before it, not in it (853)
    size_t from = p->out->n;
    pre = keeps_lines(st, pre || n->tag == T_pre || (own && !str_eq(n->text, "x-quote")));
    for (const Node *c = n->first; c; c = c->next) plain_node(p, c, pre, level + 1);
    if (script && p->out->n > from && !memchr(p->out->p + from, '\n', p->out->n - from)) {
        char *words = xstrndup(p->out->p + from, p->out->n - from);
        p->out->p[p->out->n = from] = 0;
        text_script(words, (int)strlen(words), up, p->out);
        free(words);
    }
    if (struck && p->out->n > from && !memchr(p->out->p + from, '\n', p->out->n - from)) { // what no longer counts must not read as if it did
        char *words = xstrndup(p->out->p + from, p->out->n - from);
        p->out->n = from;
        buf_fmt(p->out, "~%s~", words);
        free(words);
    }
    if (n->tag == T_a) { // where it leads, unless that is what it says
        const char *href = attr_get(n, A_href);
        if (href && link_ok(href) && p->out->n > from) {
            const char *bare = strstr(href, "://") ? strstr(href, "://") + 3 : str_istarts(href, "mailto:") ? href + 7 : href;
            size_t k = strlen(bare);
            while (k && bare[k - 1] == '/') k--;
            char *shown = xstrndup(bare, k);
            if (k && !strstr(p->out->p + from, shown) && !str_istarts(href, "tel:") && strlen(href) < 2000) buf_fmt(p->out, " <%s>", href);
            free(shown);
        }
    }
    if (block) { if (quote) p->breaks = MAX(p->breaks, 1); plain_break(p, wide ? 2 : 1); }
    if (quote) p->depth--;
}
void page_to_text(const char *html, size_t n, Buf *out) {
    Arena mem = {0};
    Tree t;
    Buf mend = {0};
    html = whole_text(html, &n, &mend);
    parse_html(&t, &mem, html, n);
    buf_free(&mend);
    Plain p = {.out = out};
    plain_node(&p, t.body, false, 0);
    buf_add(out, "", 0);
    vec_free(&t.sheets);
    arena_free(&mem);
}
