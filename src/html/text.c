// Letters written as plain text: turned into the few elements the engine knows
// for them (x-text, x-mono, x-quote, x-dim), and the history found in any letter.
#include "html/style.h"
#include <math.h>

typedef struct { const char *s; int n, depth; bool soft; } TextLine; // soft: goes on in the next (format=flowed)
typedef Vec(TextLine) TextLines;

static bool blank(const TextLine *l) {
    for (int i = 0; i < l->n; i++) if (l->s[i] != ' ' && l->s[i] != '\t') return false;
    return true;
}
static void read_lines(const char *s, size_t n, bool flowed, TextLines *out) {
    const char *end = s + n;
    while (s < end) {
        const char *e = memchr(s, '\n', (size_t)(end - s));
        if (!e) e = end;
        TextLine l = {.s = s, .n = (int)(e - s)};
        if (l.n && l.s[l.n - 1] == '\r') l.n--;
        // "> > text", ">>text"
        while (l.depth < 20) {
            int i = 0;
            if (l.depth && !flowed) while (i < l.n && i < 2 && l.s[i] == ' ') i++;
            if (i >= l.n || l.s[i] != '>' || (!l.depth && l.n >= 5 && !memcmp(l.s, ">From", 5))) break;
            l.s += i + 1, l.n -= i + 1;
            l.depth++;
        }
        if ((l.depth || flowed) && l.n && l.s[0] == ' ') l.s++, l.n--;
        else if (!l.depth && l.n >= 5 && !memcmp(l.s, ">From", 5)) l.s++, l.n--;
        bool sig = l.n == 3 && !memcmp(l.s, "-- ", 3);
        if (flowed && !sig && l.n && l.s[l.n - 1] == ' ') l.soft = true;
        vec_push(out, l);
        s = e + 1;
    }
}

// Columns set with spaces, drawn tables, code: only these want letters of one width
static bool looks_set(const TextLine *l, int n) {
    int gaps = 0, pipes = 0, code = 0, full = 0, shared = 0, drawn = 0, solid = 0;
    int cols[2][8], nc[2] = {0};
    for (int i = 0; i < n; i++) {
        const char *s = l[i].s;
        int k = l[i].n, indent = 0, g = 0, bars = 0;
        while (indent < k && s[indent] == ' ') indent++;
        if (indent < k && s[indent] == '\t') indent = 4;
        if (indent == k) continue;
        full++;
        nc[i & 1] = 0;
        for (int j = indent + 1; j + 2 < k; j++) {
            if (s[j] == ' ' && s[j + 1] == ' ' && s[j - 1] != ' ' && s[j - 1] != '.' && s[j - 1] != '!' && s[j - 1] != '?') {
                int e = j;
                while (e < k && s[e] == ' ') e++;
                if (e < k) { g++; if (nc[i & 1] < 8) cols[i & 1][nc[i & 1]++] = e; }
            }
        }
        for (int j = indent; j < k; j++) bars += s[j] == '|' || (j + 2 < k && (u8)s[j] == 0xE2 && (u8)s[j + 1] >= 0x94 && (u8)s[j + 1] <= 0x96);
        for (int a = 0; i && a < nc[0]; a++) for (int b = 0; b < nc[1]; b++) if (cols[0][a] == cols[1][b]) { shared++; a = 8; break; }
        gaps += g > 0;
        pipes += bars >= 2;
        int ink = 0, art = 0; // + - | and arrows: a drawing
        bool side = bars > 0;
        for (int j = indent; j < k; j++) if (s[j] != ' ') {
            bool line = strchr("+-|/\\_<>^=[]", s[j]) || (s[j] == 'v' && (j + 1 == k || s[j + 1] == ' ') && s[j - (j > 0)] == ' ') || (u8)s[j] == 0xE2 || ((u8)s[j] >= 0x80 && (u8)s[j] < 0xC0);
            ink++;
            art += line;
            side |= s[j] == '+' && ((j + 1 < k && s[j + 1] == '-') || (j && s[j - 1] == '-'));
        }
        drawn += bars >= 2 || art * 5 >= ink * 3;
        solid += side;
        char last = s[k - 1];
        code += indent >= 2 && (last == ';' || last == '{' || last == '}' || last == ')' || last == ',');
        if (indent == 0 && (last == '{' || last == ';' || (last == '}' && k < 4))) code++;
    }
    return full >= 2 && (pipes * 2 >= full || (solid >= 2 && drawn * 2 >= full) || (gaps * 3 >= full * 2 && shared * 2 >= gaps - 1) || (code >= 2 && code * 2 >= full));
}
bool is_attribution(const char *s, size_t n) {
    static const char *const ends[] = {"wrote:", "writes:", "schrieb:", "a écrit :", "a écrit:", "escribió:", "ha scritto:", "schreef:", "escreveu:", "skrev:", "yazdı:",
                                       "napisał:", "napisał(a):", "написал:", "написала:", "написал(а):", "написал(a):", "пишет:", "писал:", "писала:", "писал(а):", "написав:",
                                       "написала(в):", "пише:", "დაწერა:", "დაწერა :", "წერდა:", "წერს:", "მოგწერათ:", "მოგწერა:", "მომწერა:", "wrote :", "schrieb :"};
    while (n && ((u8)*s <= ' ')) s++, n--;
    if (n >= 2 && !memcmp(s, "\xC2\xA0", 2)) s += 2, n -= 2;
    while (n && (u8)s[n - 1] <= ' ') n--;
    if (n >= 2 && !memcmp(s + n - 2, "\xC2\xA0", 2)) n -= 2;
    if (n < 8 || n > 400) return false;
    bool sign = str_starts(s, "On ") || str_starts(s, "Am ") || str_starts(s, "Le ");
    for (size_t i = 0; i < n && !sign; i++) sign = s[i] == '@' || (s[i] >= '0' && s[i] <= '9');
    if (!sign) return false;
    if (n > 2 && s[n - 1] == ':' && s[n - 2] == '>' && memchr(s, '@', n)) // 17.12.2026, 16:02, "Name" <a@b.example>:
        for (size_t i = 1; i + 2 < n; i++) if (s[i] == ':' && s[i - 1] >= '0' && s[i - 1] <= '9' && s[i + 1] >= '0' && s[i + 1] <= '9' && s[i + 2] >= '0' && s[i + 2] <= '9') return true;
    for (int i = 0; i < COUNT(ends); i++) {
        size_t k = strlen(ends[i]);
        if (n >= k && !memcmp(s + n - k, ends[i], k)) return true;
    }
    return false;
}

static void put_text(Buf *out, const TextLine *l, int n) {
    for (int i = 0; i < n; i++) {
        html_escape(out, l[i].s, l[i].n);
        if (i + 1 < n && !(l[i].soft && l[i].depth == l[i + 1].depth)) buf_ch(out, '\n');
        else if (i + 1 < n && l[i].n && l[i].s[l[i].n - 1] != ' ') buf_ch(out, ' ');
    }
}
static int letters(const char *s, int n) {
    int k = 0;
    for (int i = 0; i < n; i++) k += ((u8)s[i] & 0xC0) != 0x80;
    return k;
}
// Lines broken by the sender's program at 72 letters or so are one paragraph:
// a line goes on when the next word would not have fitted
static int first_word(const TextLine *l) {
    const char *sp = memchr(l->s, ' ', (size_t)l->n);
    return sp ? (int)(sp - l->s) : l->n;
}
static bool stands_alone(const TextLine *l, const TextLine *next) { // nobody's program has broken this one: it announces what follows, or an address stands beside it
    const char *s = next->s;
    const int n = next->n, word = first_word(l);
    return l->s[l->n - 1] == ':' || (n > 8 && (!memcmp(s, "https://", 8) || !memcmp(s, "http://", 7) || !memcmp(s, "www.", 4))) || (word == l->n && l->n > 8 && (!memcmp(l->s, "http", 4) || !memcmp(l->s, "www.", 4)));
}
static void join_wrapped(TextLine *l, int n) {
    int widest = 0, full = 0;
    for (int i = 0; i < n; i++) widest = MAX(widest, letters(l[i].s, l[i].n));
    if (widest < 55 || widest > 100) return;
    int limit = MIN(widest, 76);
    for (int i = 0; i + 1 < n; i++) full += letters(l[i].s, l[i].n) + 1 + letters(l[i + 1].s, first_word(&l[i + 1])) > limit;
    if (n < 3 || full < n - 1) limit = MAX(limit, 70); // no proof of a narrower wrap
    for (int i = 0; i + 1 < n; i++) {
        const char *next = l[i + 1].s;
        int word = first_word(&l[i + 1]);
        bool list = *next == ' ' || *next == '\t' || ((*next == '-' || *next == '*' || *next == '+') && word == 1) || (u8)*next == 0xE2 ||
                    (*next >= '0' && *next <= '9' && word > 1 && word < 5 && (next[word - 1] == '.' || next[word - 1] == ')'));
        if (!list && l[i].n && !stands_alone(&l[i], &l[i + 1]) && l[i].s[0] != ' ' && letters(l[i].s, l[i].n) + 1 + letters(next, word) > limit) l[i].soft = true;
    }
}
static bool patch_starts(const TextLine *l, int n) { // "diff --git a/x b/x", "@@ -1,4 +1,5 @@"
    for (int i = 0; i < n; i++) if ((l[i].n > 11 && !memcmp(l[i].s, "diff --git ", 11)) || (l[i].n > 7 && !memcmp(l[i].s, "@@ -", 4) && memmem(l[i].s, (size_t)l[i].n, " @@", 3))) return true;
    return false;
}
static void paragraph(Buf *out, TextLine *l, int n, bool patch) {
    int split = 0; // the line that announces the quotation stands on its own
    if (n > 1) for (int k = 1; k <= 3 && k < n && !split; k++) {
        Buf t = {0};
        for (int i = n - k; i < n; i++) buf_add(&t, l[i].s, (size_t)l[i].n), buf_ch(&t, ' ');
        if (is_attribution(t.p, t.n)) split = n - k;
        buf_free(&t);
    }
    if (split) { paragraph(out, l, split, false); l += split; n -= split; }
    if (patch || (n > 1 && looks_set(l, n))) {
        int wide = 0;
        for (int i = 0; i < n; i++) wide = MAX(wide, l[i].n);
        buf_str(out, wide <= 100 ? "<x-mono style=\"white-space:pre\">" : "<x-mono>");
        put_text(out, l, n);
        buf_str(out, "</x-mono>");
        return;
    }
    join_wrapped(l, n);
    buf_str(out, "<x-text dir=auto>");
    put_text(out, l, n);
    buf_str(out, "</x-text>");
}

void text_to_html(const char *s, size_t n, bool flowed, Buf *out) {
    TextLines l = {0};
    read_lines(s, MIN(n, (size_t)MAX_INPUT / 2), flowed, &l);
    int depth = 0, first = 0, last = l.n;
    while (first < last && blank(&l.v[first]) && !l.v[first].depth) first++;
    while (last > first && blank(&l.v[last - 1])) last--;
    int dim = -1, dimmed = -1; // where the signature starts
    for (int i = last - 1; i >= first && last - i < 40 && dim < 0; i--)
        if (!l.v[i].depth && l.v[i].n >= 2 && l.v[i].n <= 3 && !memcmp(l.v[i].s, "-- ", (size_t)l.v[i].n)) dim = i;
    bool patch = false; // a patch goes on until the signature, or until somebody else speaks
    for (int i = first; i < last;) {
        TextLine *t = &l.v[i];
        if (depth != t->depth || i == dim) patch = false;
        while (depth > t->depth) buf_str(out, "</x-quote>"), depth--;
        while (depth < t->depth) buf_str(out, "<x-quote>"), depth++;
        if (i == dim) { buf_str(out, "<x-dim>"); dimmed = i; }
        int j = i;
        if (blank(t)) {
            while (j < last && l.v[j].depth == t->depth && blank(&l.v[j]) && j != dim) j++;
            if (j == i) j++;
            if (j < last || depth) {
                buf_str(out, "<x-text>");
                for (int k = 0; k < MIN(j - i, 3); k++) buf_ch(out, '\n');
                buf_str(out, "</x-text>");
            }
        } else {
            while (j < last && l.v[j].depth == t->depth && !blank(&l.v[j]) && (j == i || j != dim)) j++;
            patch = patch || patch_starts(t, j - i);
            paragraph(out, t, j - i, patch);
        }
        i = j;
    }
    while (depth--) buf_str(out, "</x-quote>");
    if (dimmed >= 0) buf_str(out, "</x-dim>");
    vec_free(&l);
}

// ── The history in a letter ─────────────────────────────────────
static bool has_class(const Node *n, const char *w) {
    const char *c = attr_get(n, A_class);
    size_t k = strlen(w);
    for (const char *s = c; s && (s = strstr(s, w)); s++) if ((s == c || (u8)s[-1] <= ' ') && ((u8)s[k] <= ' ')) return true;
    return false;
}
static bool is_quote(const Node *n) { return n->tag == T_blockquote || (n->tag == T_OTHER && str_eq(n->text, "x-quote")); }
static void gather(const Node *from, Buf *out, size_t max) { // the text in an element
    for (Node *x = (Node *)from; x && out->n < max; x = node_next(x, from)) {
        if (x->tag == T_TEXT) buf_add(out, x->text, (size_t)x->n);
        else if (x->tag == T_br) buf_ch(out, ' ');
    }
}
static bool blockish(const Node *n) { return n->tag != T_TEXT && ((tag_flags(n->tag) & (TF_B | TF_S)) || (n->tag == T_OTHER && n->text && str_starts(n->text, "x-"))); }
static Node *attribution_before(Node *q) { // the first node of "On … wrote:", when it stands right before
    Node *n = q->prev, *top = q;
    for (int k = 0; !n && k < 3 && top->parent && top->parent->tag != T_body && top->parent->tag != T_td; k++) top = top->parent, n = top->prev;
    while (n && ((n->tag == T_TEXT && n->ws) || n->tag == T_br || (blockish(n) && !n->first))) n = n->prev;
    if (n && n->tag == T_OTHER && n->first && n->first->tag == T_TEXT && n->first->ws) n = n->prev; // an empty line
    if (!n) return NULL;
    Buf t = {0};
    Node *start = NULL;
    if (blockish(n)) {
        gather(n, &t, 500);
        if (t.n && is_attribution(t.p, t.n)) start = n;
    } else {
        for (Node *x = n; x && !blockish(x) && t.n < 500; x = x->prev) { // back to a line whose end closes it
            Buf part = {0};
            gather(x, &part, 500);
            buf_ch(&part, ' ');
            buf_add(&part, t.p ? t.p : "", t.n);
            buf_free(&t);
            t = part;
            if (is_attribution(t.p, t.n) && (!x->prev || x->prev->tag == T_br || blockish(x->prev))) { start = x; break; }
        }
    }
    buf_free(&t);
    return start;
}
static bool announced_inside(const Node *q) { // Mail.ru puts the line with the date into the quotation
    Buf t = {0};
    for (Node *x = node_next((Node *)q, q); x && t.n < 400; x = node_next(x, q)) {
        if (x->tag == T_TEXT) buf_add(&t, x->text, (size_t)x->n);
        else if ((x->tag == T_br || blockish(x)) && t.n) break;
    }
    bool yes = t.n && is_attribution(t.p, t.n);
    buf_free(&t);
    return yes;
}
enum { Q_NO, Q_THIS, Q_REST }; // this element; this and everything after it
static int quote_kind(const Node *n) {
    static const char *const classes[] = {"gmail_quote", "gmail_quote_container", "yahoo_quoted", "protonmail_quote", "tutanota_quote", "fosta-quote", "zmail_extra",
                                          "moz-forward-container", "yandex_quote"};
    if (n->tag == T_blockquote) {
        const char *type = attr_get(n, A_type);
        return str_ieq(type, "cite") || has_class(n, "gmail_quote") || attribution_before((Node *)n) || announced_inside(n) ? Q_THIS : Q_NO;
    }
    if (is_quote(n)) return Q_THIS;
    // Outlook on the desktop, Lotus Notes and letters of plain text only put a line or a head before the letter they answer. What is
    // typed into it looks like the rest, so nobody can tell whether it is only history: they are not even looked for
    const char *id = attr_get(n, A_id);
    if (id && (str_ends(id, "divRplyFwdMsg") || str_ends(id, "appendonsend"))) return Q_REST;
    for (int i = 0; i < COUNT(classes); i++) if (has_class(n, classes[i])) return Q_THIS;
    return Q_NO;
}
static bool is_forward(const Node *n, int kind) {
    static const char *const words[] = {"Forwarded message", "forwarded message", "Forwarded Message", "Пересылаемое сообщение", "Пересланное сообщение", "Переслан",
                                        "გადამისამართებული", "გადაგზავნილი", "Weitergeleitete Nachricht", "Message transféré"};
    Buf t = {0};
    for (const Node *x = n; x && t.n < 300; x = kind == Q_REST ? x->next : NULL) gather(x, &t, 300);
    bool yes = false;
    for (int i = 0; i < COUNT(words) && t.p && !yes; i++) { const char *f = strstr(t.p, words[i]); yes = f && f - t.p < 120; }
    buf_free(&t);
    return yes;
}
// What stands behind a quotation: words, or only a signature or the footer of a list, and those are no answer to it
typedef struct { int words; bool footer; } Behind;
static void behind(Behind *b, const Node *n) {
    const char *s = n->text, *end = s + n->n;
    if (n->tag != T_TEXT || b->footer) return;
    while (s < end && ((u8)*s <= ' ' || (end - s > 1 && !memcmp(s, "\xC2\xA0", 2)) || (end - s > 2 && (u8)s[0] == 0xE2 && (u8)s[1] == 0x80 && (u8)s[2] >= 0x8B && (u8)s[2] <= 0x8F)))
        s += (u8)*s <= ' ' ? 1 : (u8)*s == 0xC2 ? 2 : 3;
    if (s == end) return;
    int bars = 0;
    while (s + bars < end && s[bars] == '_') bars++;
    if (bars >= 20 || (end - s >= 2 && s[0] == '-' && s[1] == '-' && (end - s == 2 || (u8)s[2] <= ' ' || (u8)s[2] == 0xC2))) b->footer = true;
    else b->words += (int)(end - s);
}
static bool shown_not(const Node *n) { return n->tag == T_style || (attr_get(n, A_style) && css_declares_hidden(attr_get(n, A_style))); }
static bool is_signature(const Node *n) { return has_class(n, "gmail_signature") || has_class(n, "moz-signature") || has_class(n, "fosta-signature"); }
// ── Whether it is only history ──────────────────────────────────
// Words of the sender must never be folded away; history that stays in sight does little harm. So a part is folded only
// when it is certain that nobody has written into it, and in doubt it is not

// Another colour, ground or kind of letters is how people mark their answers. Whether the words from here to the end of
// `in` (or only those within `from`) all look alike; marks: bold and slanted lines count as well
typedef struct { Color ink, ground; u8 family; float size; u64 face; } Look;
static Color plain_ink(Color c) { Lab l = oklab(c); return l.L < 0.4f && hypotf(l.a, l.b) < 0.05f ? 0xFF000000 : c; } // black is black
static u64 face_of(const Node *n, const Node *in) { // the font that is named nearest to it, whether we have it or not
    for (; n && n != in; n = n->parent) {
        const char *v = n->tag == T_font ? attr_get(n, A_face) : NULL, *st = attr_get(n, A_style), *name, *val;
        size_t k = v ? strcspn(v, ",") : 0, nn, vn;
        bool imp;
        if (st) for (const char *p = st, *end = st + strlen(st); decl_next(&p, end, &name, &nn, &val, &vn, &imp);)
            if (nn == 11 && find_ci(name, name + nn, "font-family")) { const char *c = memchr(val, ',', vn); v = val, k = c ? (size_t)(c - val) : vn; }
        if (!v) continue;
        char t[64];
        size_t m = 0;
        for (size_t i = 0; i < k && m < sizeof t; i++) if (!space(v[i]) && v[i] != '"' && v[i] != '\'') t[m++] = low(v[i]);
        return hash_bytes(t, m, 5) | 1;
    }
    return 0;
}
static bool all_alike(const Node *from, const Node *in, const Node *but, bool marks) {
    Look first = {0};
    bool any = false, bold = true, slanted = true, line = false, one_bold = false, one_slanted = false, lines_ = false;
    for (Node *x = (Node *)from; ; x = x == but ? node_skip(x, in) : node_next(x, in)) {
        if (x == but && x) continue;
        if (!x || x->tag == T_br || blockish(x)) {
            if (line && marks) {
                if (lines_ && (bold != one_bold || slanted != one_slanted)) return false;
                one_bold = bold, one_slanted = slanted, lines_ = true;
            }
            line = false, bold = slanted = true;
            if (!x) return true;
        }
        if (x->tag == T_del || x->tag == T_ins || x->tag == T_mark) return false;
        const Style *st = x->st;
        Behind b = {0};
        behind(&b, x);
        if (!b.words || !st || st->display == DISP_NONE || st->hidden) continue;
        bool link = false;
        Color ground = 0xFFFFFFFF;
        for (const Node *p = x->parent; p && p != in->parent; p = p->parent) {
            link |= p->tag == T_a && attr_get(p, A_href);
            if (ground == 0xFFFFFFFF && p->st && p->st->bg >> 24 > 8) ground = p->st->bg_src;
        }
        if (link) continue;
        Look now = {plain_ink(st->ink_src), ground, marks ? st->family : 0, marks ? st->size : 0, marks ? face_of(x->parent, in) : 0};
        if (any && (now.ink != first.ink || now.ground != first.ground || now.family != first.family || fabsf(now.size - first.size) > 0.6f || now.face != first.face)) return false;
        first = now, any = line = true;
        bold &= st->weight >= 600, slanted &= st->italic;
    }
}
static bool holds(const Node *box, int tag) {
    for (Node *x = node_next((Node *)box, box); x; x = node_next(x, box)) if (x->tag == tag) return true;
    return false;
}
static bool quote_alike(const Node *q) { return holds(q, T_table) || all_alike(q, q, NULL, false); } // what a program has made has many colours
// Gmail and others put the line "On ... wrote:", the quotation and the answers between its parts into one box. Certain is only
// one that holds that line and quotations, and nothing behind them
static bool box_certain(const Node *box) {
    Behind b = {0};
    Buf head = {0};
    bool quoted = false, ok = true;
    for (Node *x = node_next((Node *)box, box); x && ok;) {
        if (is_quote(x)) {
            if (!quoted) {
                size_t at = 0;
                while (at < head.n && (u8)head.p[at] <= ' ') at++;
                ok = at == head.n || is_attribution(head.p, head.n);
            }
            quoted = true;
            b.footer = false;
            ok = ok && quote_alike(x);
            x = node_skip(x, box);
            continue;
        }
        if (shown_not(x) || (quoted && is_signature(x))) { x = node_skip(x, box); continue; }
        if (quoted) behind(&b, x);
        else if (x->tag == T_TEXT) buf_add(&head, x->text, (size_t)x->n);
        ok = ok && !b.words;
        x = node_next(x, box);
    }
    buf_free(&head);
    return quoted && ok;
}
// Who writes into the quotation in the same letters says so before. The words for it, in the languages our letters come in
static bool announced(const Node *body, const Node *until) {
    static const char *const cues[] = {"below", "inline", "in line", "in-line", "inside", "within", "between the lines", "interspersed", "in red", "in blue", "in green", "my answers", "my comments", "my replies",
        "my responses", "unten", "nachfolgend", "zwischen den zeilen", "in rot", "in blau", "in grün", "im text", "meine antworten", "ci-dessous", "dans le texte", "dans le corps", "entre les lignes", "en rouge",
        "en bleu", "mes réponses", "más abajo", "abajo", "entre líneas", "en rojo", "en azul", "mis respuestas", "abaixo", "minhas respostas", "sotto", "in rosso", "in blu", "nel testo", "le mie risposte",
        "hieronder", "in het rood", "mijn antwoorden", "nedan", "nedenfor", "i rött", "poniżej", "w treści", "na czerwono", "níže", "ниже", "внутри", "между строк", "красным", "синим", "в тексте", "мои ответы",
        "мои комментарии", "нижче", "червоним", "синім", "в тексті", "мої відповіді", "ქვემოთ", "შიგნით", "წითლად", "ლურჯად", "ტექსტში", "ჩემი პასუხ", "პასუხები", "aşağıda", "içinde", "kırmızı", "cevaplarım",
        "למטה", "בתוך", "באדום", "أدناه", "بالأحمر", "در زیر", "以下", "下記", "赤字", "见下", "如下", "红色", "아래"};
    Buf own = {0};
    for (Node *x = node_next((Node *)body, body); x && x != until; x = node_next(x, body)) if (x->tag == T_TEXT) buf_add(&own, x->text, (size_t)x->n), buf_ch(&own, ' ');
    bool yes = false;
    for (int i = 0; i < COUNT(cues) && !yes; i++) yes = str_ifind(own.p ? own.p : "", cues[i]) != NULL;
    buf_free(&own);
    return yes;
}
// Outlook on the web gives what is typed there the class elementToProof. Where the letter has it and what follows the head
// has not, and all of that looks alike, it is the letter before
static bool rest_certain(const Node *from, const Node *body, const Node *own_end) {
    bool marks = false, certain = true;
    for (Node *x = node_next((Node *)body, body); x && x != own_end && !marks; x = node_next(x, body)) marks = x->tag != T_TEXT && has_class(x, "elementToProof");
    const Node *head = NULL;
    for (Node *x = (Node *)from; x && certain; x = node_next(x, body)) {
        if (x->tag == T_TEXT) continue;
        const char *id = attr_get(x, A_id);
        if (!head && id && str_ends(id, "divRplyFwdMsg")) head = x;
        certain = !has_class(x, "elementToProof") && !is_quote(x);
    }
    return marks && certain && head && all_alike(from, body, head, true);
}
static void mark_rest(Node *n, const Node *body) {
    for (Node *a = n; a && a != body; a = a->parent) for (Node *s = a == n ? a : a->next; s; s = s->next) s->quote = true;
}
static bool any_quote(const Node *body) {
    for (Node *n = node_next((Node *)body, body); n; n = node_next(n, body)) if (n->tag != T_TEXT && quote_kind(n) != Q_NO) return true;
    return false;
}
void quotes_mark(Page *d) {
    Node *body = d->tree.body, *first = NULL;
    int before = 0, between = 0, inside = 0, regions = 0, pending = 0;
    bool answered = false;
    if (!any_quote(body)) return;
    // How it all looks, in the letter's own colours; doc.c gives it its real styles later
    StyleEnv plain = {.width = 700, .zoom = 1, .recolor = true, .reader = true, .text = 0xFF17202C, .link = 0xFF1C5C9E, .quote = 0xFF6F7680, .sheet = 0xFF263445, .body.size = 15};
    css_apply(d->css, &d->tree, &plain);
    Behind after = {0};
    for (Node *n = node_next(body, body); n;) {
        int kind = n->tag == T_TEXT ? Q_NO : quote_kind(n);
        if (kind != Q_NO && !is_forward(n, kind)) {
            Node *at = attribution_before(n);
            if (pending > 0 && regions) between += pending;
            Buf t = {0};
            gather(n, &t, 2000);
            inside += (int)t.n;
            buf_free(&t);
            if (at) for (Node *x = at; x && x != n; x = x->next) x->quote = true;
            if (at) for (Node *p = n->parent; p && p != body && p != at->parent; p = p->parent) if (p->prev == at) p->quote = true;
            if (!first) first = at ? at : n;
            if (!regions && !d->is_text) answered = announced(body, first); // in a letter of plain text every quoted line has its sign
            regions++;
            pending = 0;
            after = (Behind){0};
            answered = answered || (kind == Q_THIS && !(is_quote(n) ? quote_alike(n) : box_certain(n)));
            n->quote = true;
            if (kind == Q_REST) {
                mark_rest(n, body);
                Buf rest = {0};
                for (Node *x = n; x && rest.n < 2000; x = node_next(x, body)) if (x->tag == T_TEXT && !x->ws) buf_add(&rest, x->text, (size_t)x->n);
                inside += (int)rest.n;
                buf_free(&rest);
                answered = answered || !rest_certain(n, body, first);
                break;
            }
            n = node_skip(n, body);
            continue;
        }
        if (shown_not(n) || (regions && is_signature(n))) { n = node_skip(n, body); continue; }
        if (regions) behind(&after, n);
        int len = n->tag == T_TEXT && !n->ws ? n->n : n->tag == T_img ? 1 : 0;
        if (regions) pending += len; else before += len;
        n = node_next(n, body);
    }
    // Words of the sender behind or between the quotations answer them, and a letter may be nothing but a quotation: then everything stays in sight
    bool fold = first && inside && before > 0 && !after.words && !answered && !(regions > 1 && between > 0) && d->tree.nodes < MAX_NODES;
    d->has_quote = fold;
    d->folded = fold;
    if (!fold) {
        for (Node *n = body; n; n = node_next(n, body)) n->quote = false;
        return;
    }
    Node *t = node_new(&d->tree, T_toggle);
    for (Node *p = first->parent; p && p != body; p = p->parent) if (p->quote) first = p; // the iPhone has a box around the first part: the button stands before what is folded, never in it
    t->order = first->order;
    node_before(first, t);
}
