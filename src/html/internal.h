// What the parts of the letter engine share. Only src/html includes this.
#pragma once
#include "html/page.h"
#include "html/links.h"
#include "html/wire.h"

static inline bool space(char c) { return c == ' ' || (c >= 9 && c <= 13); }
static inline char low(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; }

// ── Limits: a letter is hostile input ───────────────────────────
enum {
    MAX_INPUT = 24 << 20, // bytes read of one letter
    MAX_NODES = 600000,
    MAX_DEPTH = 200,      // deeper elements become siblings
    MAX_STACK = 400,      // open elements kept in mind
    MAX_RULES = 40000,
    MAX_SPAN = 1000,
};

// ── Elements ────────────────────────────────────────────────────
// name, flags: V void, B block that closes a paragraph, F formatting, S scope boundary, H content never shown
#define TAGS(X) \
    X(a, F) X(abbr, 0) X(acronym, 0) X(address, B) X(area, V) X(article, B) X(aside, B) X(b, F) X(base, V) X(bdi, 0) X(bdo, 0) \
    X(big, F) X(blockquote, B) X(body, 0) X(br, V) X(button, 0) X(caption, S) X(center, B) X(cite, 0) X(code, F) X(col, V) \
    X(colgroup, 0) X(dd, B) X(del, 0) X(details, B) X(dfn, 0) X(dir, B) X(div, B) X(dl, B) X(dt, B) X(em, F) X(embed, V) \
    X(fieldset, B) X(figcaption, B) X(figure, B) X(font, F) X(footer, B) X(form, B) X(h1, B) X(h2, B) X(h3, B) X(h4, B) X(h5, B) \
    X(h6, B) X(head, 0) X(header, B) X(hr, V | B) X(html, S) X(i, F) X(iframe, H) X(img, V) X(input, V) X(ins, 0) X(kbd, 0) \
    X(label, 0) X(legend, B) X(li, B) X(link, V) X(main, B) X(map, 0) X(mark, 0) X(menu, B) X(meta, V) X(nav, B) X(nobr, F) \
    X(noscript, 0) X(object, H) X(ol, B) X(option, 0) X(p, B) X(param, V) X(picture, 0) X(pre, B) X(q, 0) X(s, F) X(samp, 0) \
    X(script, H) X(section, B) X(select, 0) X(small, F) X(source, V) X(span, 0) X(strike, F) X(strong, F) X(style, H) X(sub, 0) \
    X(summary, B) X(sup, 0) X(svg, H) X(table, S) X(tbody, 0) X(td, S) X(template, H) X(textarea, 0) X(tfoot, 0) X(th, S) \
    X(thead, 0) X(time, 0) X(title, H) X(tr, 0) X(track, V) X(tt, F) X(u, F) X(ul, B) X(var, 0) X(video, 0) X(wbr, V) X(xml, H)
enum { TF_V = 1, TF_B = 2, TF_F = 4, TF_S = 8, TF_H = 16 };
typedef enum {
    T_TEXT, T_OTHER, // text; an element we do not know
#define X(n, f) T_##n,
    TAGS(X)
#undef X
    T_COUNT,
    T_toggle, // ours: the "…" that unfolds quoted text
} Tag;

#define ATTRS(X) \
    X(align) X(alt) X(background) X(bgcolor) X(border) X(bordercolor) X(cellpadding) X(cellspacing) X(cite) X(class) X(clear) X(color) \
    X(cols) X(colspan) X(content) X(dir) X(face) X(height) X(hidden) X(href) X(hspace) X(id) X(name) X(nowrap) X(poster) X(rowspan) \
    X(rules) X(size) X(span) X(src) X(srcset) X(start) X(style) X(text) X(title) X(type) X(valign) X(value) X(vspace) X(width) X(link)
typedef enum {
    A_OTHER,
#define X(n) A_##n,
    ATTRS(X)
#undef X
    A_COUNT
} AttrId;

typedef struct { u8 id; const char *name, *val; } Attr;
typedef struct Node Node;
typedef struct Style Style;
struct Node {
    u16 tag;
    u16 nattr;
    u16 depth;
    bool quote : 1;     // part of the quoted history
    bool tracker : 1;
    bool cleared : 1, ground_cleared : 1; // its picture, the one behind it: somebody can see them, so they may be asked for
    bool ground_spy : 1;                  // nobody can
    bool ws : 1;        // text: nothing but white space
    bool seen : 1, unseen : 1; // for page_sanitize: something in it can be seen; something is there that cannot
    bool code : 1;      // a table: a bar code drawn with its cells
    int n;              // text: bytes
    int order;          // place in the document
    int nth, kids;      // place among the elements beside it and how many it holds, once somebody asked
    int number;         // of a list item; the column of a cell; which link
    Attr *attr;
    const char *text;   // text, or the name of an element we do not know
    Node *parent, *first, *last, *prev, *next;
    const Style *st;
};
typedef struct { const char *p; size_t n; const char *media; } Sheet;
typedef struct {
    Arena *mem;
    Node *html, *body;
    Vec(Sheet) sheets;
    int nodes;
    bool quirks;
} Tree;

void parse_html(Tree *t, Arena *mem, const char *s, size_t n);
const char *attr_get(const Node *n, AttrId id); // NULL when absent
const char *attr_named(const Node *n, const char *name);
void attr_set(Arena *mem, Node *n, AttrId id, const char *val);
Node *node_new(Tree *t, Tag tag);
void node_append(Node *parent, Node *c);
void node_before(Node *ref, Node *c);
void node_remove(Node *c);
int node_nth(Node *n);       // counting from 1, elements only
int li_number(Node *li);
Node *node_next(Node *n, const Node *root);  // document order
Node *node_skip(Node *n, const Node *root);  // the same, without the children
const char *tag_name(const Node *n);
int tag_flags(int tag);
char *decode_entities(Arena *mem, const char *s, size_t n, bool attr, size_t *out_n);
const char *find_ci(const char *s, const char *end, const char *needle); // ASCII, case folded

// ── Styles ──────────────────────────────────────────────────────
typedef Vec(Dim) Dims;
enum { DISP_INLINE, DISP_NONE, DISP_BLOCK, DISP_INLINE_BLOCK, DISP_LIST_ITEM, DISP_TABLE, DISP_INLINE_TABLE, DISP_ROW, DISP_ROW_GROUP,
       DISP_HEAD_GROUP, DISP_FOOT_GROUP, DISP_CELL, DISP_CAPTION, DISP_COL, DISP_COL_GROUP, DISP_FLEX, DISP_INLINE_FLEX, DISP_CONTENTS };
enum { SIDE_NONE, SIDE_LEFT, SIDE_RIGHT, SIDE_BOTH };
enum { POS_STATIC, POS_RELATIVE, POS_ABSOLUTE };
enum { WS_NORMAL, WS_NOWRAP, WS_PRE, WS_PRE_WRAP, WS_PRE_LINE };
enum { AL_START, AL_LEFT, AL_CENTER, AL_RIGHT, AL_JUSTIFY, AL_END, AL_WK_LEFT, AL_WK_CENTER, AL_WK_RIGHT }; // WK: moves blocks too
enum { VA_BASELINE, VA_TOP, VA_MIDDLE, VA_BOTTOM, VA_SUB, VA_SUPER, VA_TEXT_TOP, VA_TEXT_BOTTOM, VA_LEN };
enum { TT_NONE, TT_UPPER, TT_LOWER, TT_CAPITAL };
enum { LS_NONE, LS_DISC, LS_CIRCLE, LS_SQUARE, LS_DECIMAL, LS_LOWER_ALPHA, LS_UPPER_ALPHA, LS_LOWER_ROMAN, LS_UPPER_ROMAN, LS_DECIMAL0,
       LS_LOWER_GREEK };
enum { LH_NORMAL, LH_FACTOR, LH_PX };
enum { FX_START, FX_CENTER, FX_END, FX_BETWEEN, FX_AROUND, FX_EVENLY, FX_STRETCH, FX_BASELINE, FX_AUTO };
enum { WB_NORMAL, WB_BREAK_ALL, WB_KEEP_ALL, WB_ANYWHERE };


struct Style { // interned: no padding may hold rubbish, so always start from zeroed memory
    // Inherited
    Color color;
    Color ink_src, bg_src, bg_new;  // the design's own text colour and ground, and what the ground became
    float size, whole;         // whole: as large as it would be, had the text size not made it smaller
    float line, track, word, indent, spacing_h, spacing_v;
    u16 weight;
    u8 family, italic, line_kind, ws, align, transform, list, list_inside, dir, dir_auto, wbreak, hidden, collapse;
    u8 kept;       // the ground here keeps its colour, so what is on it does too
    u8 ink_auto;   // 1: nobody chose the text colour, 2: a link nobody coloured
    u8 deco;       // with those of the parents
    u8 empty_hide, tabular;
    u8 lit;        // on the light plate of a bar code: every colour stays
    Color deco_color;
    // Not inherited
    u8 display, floats, clear, position, valign, clip, border_box, fixed_table;
    u8 fdir, frev, fwrap, justify, items, self;
    u8 bstyle[4];
    u8 quirk_mt, quirk_mb;    // margins nobody asked for
    u8 bg_size, bg_repeat_x, bg_repeat_y, has_shadow;
    u8 bg_gone;               // its picture is not there, or nothing but holes
    u8 cut;                   // clipped to nothing
    u8 plate;                 // a bar code, which gets a light ground
    u8 gridded, grid, span;   // display:grid; how many columns; for a child, how many it takes, 255 all
    i16 forder;
    Dim valign_len, width, height, min_w, min_h, max_w, max_h, margin[4], pad[4], inset[4], basis, radius[4];
    Dim bg_w, bg_h, bg_x, bg_y;
    float bwidth[4];
    Color bcolor[4], bg;
    float opacity, gap_x, gap_y, grow, shrink;
    Shadow shadow;
    const char *bg_url;
    const Gradient *grad;
};

typedef struct Css Css;
Css *css_new(Arena *mem);
void css_free(Css *c);
void css_add(Css *c, const char *s, size_t n, const char *media, bool ua);
typedef struct {
    float width;     // of the view, in CSS pixels
    float zoom;
    bool dark, recolor, quirks, reader; // reader: nothing designed, so line height and font are ours
    Color text, link, quote, sheet;
    TextStyle body;
    bool (*there)(void *user, const char *url); // whether the picture behind something is there; NULL: yes
    void *user;
} StyleEnv;
u64 css_media_state(Css *c, const StyleEnv *e); // changes when another set of rules applies
bool css_uses_viewport(Css *c);
void css_apply(Css *c, Tree *t, const StyleEnv *e); // gives every element its style
void css_inline_rules(Css *c, Tree *t); // copies what the sheets say into the style attributes
void css_inline(Buf *out, const Style *st, const Style *parent, float zoom); // as declarations, for copying
bool css_color(const char *s, size_t n, Color *out);
bool css_declares_hidden(const char *style); // "display:none" and friends, without a cascade
void css_safe_decls(const char *s, size_t n, Buf *out); // only harmless declarations
TextStyle text_style(const Style *st);

// ── Recolouring (color.c) ───────────────────────────────────────
typedef struct { float L, a, b; } Lab;
Lab oklab(Color c);
Color oklab_color(Lab l, u8 alpha);
Color color_over(Color top, Color under);
void recolor(Style *st, const Style *parent, const StyleEnv *e); // after the cascade

// ── Boxes ───────────────────────────────────────────────────────
typedef struct Box Box;
typedef struct Lines Lines;
typedef struct Table Table;
typedef Vec(Box *) Boxes;
enum { BX_BLOCK, BX_LINES, BX_TABLE, BX_ROW, BX_CELL, BX_FLEX, BX_IMAGE, BX_INLINE, BX_TEXT, BX_RULE, BX_TOGGLE };
enum { TK_WORD, TK_SPACE, TK_TAB, TK_BREAK }; // TK_BREAK: a line ends here
typedef struct {
    int at, n;
    float w;
    u8 kind;
    bool brk : 1;    // a line may end before this
    bool soft : 1;   // a soft hyphen follows
    u8 dir : 2;      // 0 neutral, 1 left to right, 2 right to left, 3 number
    u8 level;        // in runs with both directions; odd ones run right to left
} Token;
typedef struct { float pos, neg; bool quirk; } Margin;
struct Box {
    u8 kind, level;     // level: of the direction, for pictures and blocks on a line
    bool floats : 1, abs : 1, bfc : 1, laid : 1, blocked : 1, pending : 1;
    bool unseen : 1;    // leafs: nobody can see it, once sight_mark has looked
    Node *node;
    const Style *st;
    Box *parent, *first, *last, *next; // block level tree
    float x, y, w, h;       // border box, from the border box of the parent
    float dx, dy;           // position: relative
    float drop;             // cells: how far the content is moved down
    float full;             // cells: the height of the content with the padding
    float mr, ml;           // used margins at the sides
    Margin top, bottom;     // those above and below, run together with the children's
    float top_cw, bottom_cw; // for a container this wide; -1: not known yet
    u8 nothing;             // 1: an empty block, 2: not one, 0: not known yet
    float pt, pr, pb, pl;   // padding with border
    float min_c, max_c;     // intrinsic widths of the border box
    float avail, forced_h;  // what the last layout was asked
    float base;             // first baseline from the top, or -1
    Rect ink;               // everything drawn, from the border box
    union {
        Lines *lines;
        Table *table;
        struct { char *text; Token *tok; int n, ntok; } t;
        struct { const Image *im; const char *alt; int w, h; } img; // w, h: of the picture, which may be known before it is there
    };
    const Lines *run;   // leafs: the lines they stand on
    float begins, ends; // leafs: where the first line begins and the last one ends, once sight_mark has looked
    int br_before;      // leafs: <br> since the one before, on the same lines
    int seq;            // place among the leafs, for text and pictures
    Box *in;            // the inline element around it, or NULL
    char *marker;
    const Image *paint; // the picture behind it
    int paint_no, pic_no; // its number and that of the picture itself, -1: none
};
enum { IT_TEXT, IT_OPEN, IT_CLOSE, IT_ATOM, IT_FLOAT, IT_BR, IT_WBR, IT_ABS };
typedef struct { u8 kind; bool cont; Box *box; } Item; // cont: the element goes on elsewhere
enum { FR_TEXT, FR_BOX, FR_ATOM, FR_GAP }; // a gap is padding or margin, kept apart where both directions meet
typedef struct {
    Box *box;
    float x, y, w, sp;  // y: the baseline; sp: added to every space
    int at, n;          // the text; for FR_BOX, n is the piece after its last one
    u8 kind, level;
    bool rtl : 1, hyphen : 1, open : 1, close : 1; // open, close: the element's own ends
} Frag;
typedef struct { float y, h, base, x, w; int frag, nfrag; } Line;
struct Lines {
    Vec(Item) items;
    Vec(Frag) frags;
    Vec(Line) lines;
    bool rtl, has_rtl;
    int breaks; // <br> since the last leaf, while building
};
typedef struct { Box *box; int row, col, rs, cs; } Cell;
struct Table {
    Vec(Cell) cells;
    Vec(Box *) rows;
    Box *caption;
    int cols;
    Dim *colw;        // from <col>
    float *min, *max, *pct, *fix, *w, *rowh; // one allocation, at min
    float lo, hi;     // widths the content asks for, with everything around it
    bool ready;
};

typedef struct { int leaf, at; } Spot; // a place in the text: which text box, which byte
typedef struct { Spot a, b; } Span;
typedef struct { const Node *a; int first, last; Rect r; bool found; } LinkSpot; // the leafs that belong to it
struct Page {
    Arena dom, boxes;
    Tree tree;
    Css *css;
    DocOptions o;
    char *needle;
    bool is_text, designed;
    bool styled, built, laid;
    bool has_quote, folded;
    bool button;             // the "…" has a place among the boxes
    float width, zoom, out_w, out_h;
    u64 media;
    Box *root;
    Vec(Box *) leafs;        // text boxes and pictures in reading order
    Vec(Lines *) all_lines;
    Vec(Table *) all_tables;
    Easel easel;             // what drawing it in this process needs; its pictures by number, as they were asked for
    Vec(u64) grounds;        // addresses of pictures behind something that have come
    bool grounds_new;
    int blocked, trackers;
    int undecided;           // pictures from the web of which only the layout tells whether anybody can see them
    bool hides;              // there are some that nobody can, at this width
    Spot sel_a, sel_b;       // anchor, moving end
    Span sel_unit;           // the word or paragraph first clicked
    int sel_clicks;
    bool has_sel;
    Vec(Span) marks;
    int mark_now;
    Buf hit_text, hit_href, hit_raw;
    Vec(LinkSpot) links;       // where they stand, once somebody asked
    bool linked;             // and that is still so
    bool sighted;            // the leafs know whether they can be seen
    const char *lie_href, *lie_text;
};

void page_build(Page *d);
void boxes_build(Page *d);
void boxes_free(Page *d);
Page *page_bare(const char *html, size_t n);  // as it came: no links made of words, no quotation folded
void sight_mark(Page *d);     // which words and pictures nobody can see: clear, clipped, beside the letter
void layout_root(Page *d, float width);
const Image *page_image(Page *d, const char *url, bool *pending, bool *blocked, int *number, const Image **size); // size: how large it is or will be; NULL: not known
const char *image_url(const Node *n);
bool from_web(const char *url);
const char *whole_text(const char *s, size_t *n, Buf *mend); // the same, or mended into mend
float box_height_of_line(const Style *st, float *asc, float *desc); // with half the leading on both sides

// ── Text and addresses (text.c, links.c) ────────────────────────
void text_to_html(const char *s, size_t n, bool flowed, Buf *out);
bool find_link(const char *s, size_t n, size_t from, size_t *start, size_t *end, bool *mail);
void autolink(Tree *t);   // bare addresses in HTML text become links
bool image_is_tracker(const Node *n, const char *url); // by its size or its address
bool image_declares_hidden(const Node *n);             // by its own style; a sheet may still bring it into sight
void quotes_mark(Page *d); // finds the quoted history and puts the toggle there
bool is_attribution(const char *s, size_t n);   // "On … wrote:"

// ── Positions ───────────────────────────────────────────────────
int spot_cmp(Spot a, Spot b);
bool page_selected(Page *d, int leaf, int len, int *from, int *to);
void find_again(Page *d);
float frag_x(const Frag *f, int byte);           // of a byte of the text, from the start of the piece
int frag_at(const Frag *f, float x);             // the byte nearest to x
// Calls fn for every line near the band y0..y1, with the corner of its run of lines; stops when fn returns false
typedef bool LineFn(void *user, const Box *x, const Line *line, float ox, float oy);
bool lines_each(const Page *d, float y0, float y1, LineFn *fn, void *user);
