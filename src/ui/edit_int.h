// What the files of the editor share: src/ui/edit*.c and its tests, nobody else.
//
// The document is a flat list of paragraphs. A table is a stretch of paragraphs
// with the same `tab`, ordered by row and column, at least one for each cell.
// Paragraphs are never changed once they are in the document: an edit puts new
// ones in their place. So undo only swaps lists of pointers, and everything
// worked out for a paragraph (its lines, its spelling) stays true.
#pragma once
#include "ui/edit.h"

typedef struct { int p, b; } Pos; // paragraph, byte
// A style of text; kept once per editor and named by its index
typedef struct { u32 flags; Color color, back; float size; int link, pic; float pic_w; } Sty; // link, pic: 0 for none
typedef struct { int end, sty; } Span;
typedef struct {
    char *src, *alt; const Image *im; Image *own;
    float w, h;   // natural size as the HTML says, 0: it does not
    float nw, nh; // natural size of a file whose pixels were scaled down
    int tries;    // that ended without an answer from the box
    // Of the ones that carry their own bytes. Lost: it is tried again in a moment; bad: broken, or more than one letter may ask for
    enum { PIC_NEW, PIC_WAIT, PIC_LOST, PIC_BAD } state;
} Picture;

typedef struct { int from, to; float y, h, base, w; } Line; // base: the baseline, from y
typedef struct { int from, to, sty; float x, w; bool rtl; } Piece;
typedef struct { Line *line; int n; float h; bool rtl; Piece *piece; int *first; int npiece; } Lay; // pieces of line i: first[i]..first[i+1]
typedef struct { int from, to; } Bad;

typedef struct Para {
    int refs;
    u8 kind, level, quote; // kind is never P_QUOTE, P_TABLE or P_IMAGE: those are seen from outside only
    i8 align;
    int start;             // a numbered list begins here with this number, 0: 1. With JUMP it has this number also in the middle of one
    char count;            // of an item with a number: how it counts, 'a', 'A', 'i' or 'I'; 0: 1, 2, 3
    int tab, row, col;     // tab 0: not in a table
    bool mirror;           // of a table written from right to left: column 0 stands at the right
    float weight;          // of the column, in the first row of a table
    u8 over;               // of an empty cell: the one above it (1) or to the left of it (2) goes on here, or one that does both (3)
    Color ground;          // of the whole paragraph, or of the cell when all in it have the same; 0: none
    int sty;               // for text typed while it is empty
    char *s; int n;
    Span *span; int nspan;
    Lay *lay; u64 lay_key;
    Bad *bad; int nbad; int spelled; // number of the spelling run that filled bad
} Para;
typedef Vec(Para *) Paras;
enum { START_MOST = 99999, JUMP = 1 << 20 };

typedef struct { int at; Para **old; int nold; Para **now; int nnow; } Change;
typedef enum { STEP_OTHER, STEP_TYPE, STEP_BACK, STEP_DEL, STEP_SIZE } StepKind; // STEP_SIZE: while a corner or a column is dragged
typedef struct { Vec(Change) c; Pos a0, c0, a1, c1; StepKind kind; double time; size_t bytes; } Step;

typedef struct { float x, y, w, h; bool guess; } ParaBox; // of the text of a paragraph, from the top left of the editor; guess: h is only an estimate, it has not been laid out
typedef struct { int first, end, rows, cols; bool mirror; float *x, *y; int *of; } Grid; // cols+1 and rows+1 lines, x from left to right
// of: for each cell, row by row, the one that is shown there: its own number, or that of the cell that reaches over it
static inline bool grid_one(const Grid *g, int row, int col, int row2, int col2) { return g->of[row * g->cols + col] == g->of[row2 * g->cols + col2]; }
static inline int grid_place(const Grid *g, int col) { return g->mirror ? g->cols - 1 - col : col; } // of a column, counted from the left; and back
// HTML that the box was late with. The words are shown, and what was set is kept: editor_html gives it back until somebody changes the
// words, and nobody can before it was read or the person has said that the words are enough
// insert: only a part, pasted or a template. Its words stand in the text and one goes on writing; when the rest comes it takes the place of
// those words, wherever they are by then
typedef struct Late {
    char *html; size_t n; // n 0: nothing to try again, only to be told
    struct HtmlJob *job;  // NULL: it failed
    double since;
    u64 version;          // of the text with only the words
    bool open;            // the person has said that they are enough
    bool insert, paste, stepped; // stepped: they are the last step
    bool empty;           // not even the words are shown: editor_set_html_late
    bool said, closed;    // editor_part_lost has been true; the line about it was closed
    u64 looked;           // the version in which its words were looked for last
    bool left;            // one before this was still on its way: that remains words
    char *text; int size, from, to; // the text with them, and where they stood in it
} Late;
typedef enum { M_NONE, M_SELECT, M_MAYBE, M_DRAG, M_RESIZE, M_COLUMN } Mode;

struct Editor {
    bool rich, markdown;
    Paras doc;
    Vec(Sty) stys; int *sty_hash; int sty_cap;
    Vec(char *) links;
    Vec(Picture) pics; u64 pic_serial; // grows when one gets its pixels
    i64 pic_worked; float moved; // nanoseconds spent on them; by how much what is seen was pushed down when one came
    int next_tab;
    Pos a, c;          // anchor and cursor
    bool eol;          // the cursor stands at the end of a wrapped line, not at the start of the next
    float goal;        // the column up and down keep to, -1: where the cursor is
    int typing;        // style chosen for the next character, -1: that of its neighbours
    Vec(Step) steps; int done; int depth; size_t undo_bytes;
    bool step_open;    // the last step may grow
    StepKind step_kind; Pos step_a, step_c; bool step_new; // of the edit that is going on
    u64 version, seen, serial; // serial names it in answers that come later
    double now;        // of the last view, for grouping

    // Spelling
    bool (*ok)(const char *, int, void *); void *ok_user;
    int spell_run; u64 *words; int nwords, capwords; // checked words: hash with the answer in the lowest bit
    Pos busy;          // the end of the word being typed

    // The view
    UI *ui; EditOpt opt; TextStyle base; float width, scale, lead; u64 key, look; // lead: the height of a line, times its size
    Vec(ParaBox) box; Vec(Grid) grid; Vec(int) number; float height;
    Buf pre; int pre_cursor; Para *shown; int shown_at; // the paragraph as it looks with preedit, or with a password
    float top, low;    // what can be seen of it, from its own top
    int pending, budget; // paragraphs with a guessed height; how much text the next pass may lay out besides what is seen
    bool chase;        // the cursor is to be shown, and what lies on the way there is still being laid out
    bool leave;        // Escape was pressed: the next Tab leaves
    Buf plain; u64 plain_version; // its text, for screen readers
    float sx;          // a single line scrolled sideways
    bool reveal, focused;
    double active;     // the cursor stays lit for a moment after this
    Mode mode; int clicks; float px, py; Pos m0, m1, drop; bool drop_on; // m0..m1: what was taken by the first click
    Pos pic_at; int corner; float pic_from, pic_w; int col_grid, col_i;
    void (*open)(const char *, void *); void *open_user;
    struct Late *late; // what was set and has not been read yet (edit_wire.c), or NULL
    Buf link; Rect caret; // caret: in the window, for others
    u64 told;          // what the input method was told last
};

// ── edit_doc.c: paragraphs, styles, changes, undo ───────────────
#define OBJ "\xEF\xBF\xBC" // U+FFFC stands for a picture
static inline Sty *sty_at(const Editor *e, int i) { return &e->stys.v[i]; } // a function: i may be a call that moves the list
#define STY(e, i) (*sty_at(e, i))
static inline int pos_cmp(Pos a, Pos b) { return a.p != b.p ? (a.p < b.p ? -1 : 1) : a.b != b.b ? (a.b < b.b ? -1 : 1) : 0; }
static inline bool pos_eq(Pos a, Pos b) { return a.p == b.p && a.b == b.b; }
static inline Pos sel_from(const Editor *e) { return pos_cmp(e->a, e->c) <= 0 ? e->a : e->c; }
static inline Pos sel_to(const Editor *e) { return pos_cmp(e->a, e->c) <= 0 ? e->c : e->a; }
static inline bool has_sel(const Editor *e) { return !pos_eq(e->a, e->c); }
static inline Para *at(const Editor *e, int p) { return e->doc.v[p]; }
static inline bool same_cell(const Para *a, const Para *b) { return a->tab == b->tab && (!a->tab || (a->row == b->row && a->col == b->col)); }
static inline bool is_list(const Para *p) { return p->kind == P_BULLET || p->kind == P_NUMBER; }

Para *para_new(ParaKind kind);
Para *para_like(const Para *p);                    // empty, with everything but the text
Para *para_cut(const Para *p, int from, int to);   // a copy of a part
void para_add(Para *p, const char *s, int n, int sty); // only while it is not in the document
void para_append(Para *p, const Para *q, int from, int to);
void para_unref(Para *p);
void paras_free(Paras *v);
int para_sty(const Para *p, int byte);             // of the character at byte
int para_sty_before(const Para *p, int byte);
float color_light(Color c);                        // relative luminance
Color ink_readable(Color c, Color ground, float most);   // the colour, changed until it can be read there; most: how much they have to differ
Color ink_out(const Para *p, const Sty *s);        // the colour that others are told: s->color, unless nobody could read it on what lies under it there. 0: their own
int sty_of(Editor *e, Sty s);
int link_of(Editor *e, const char *url);
int pic_of(Editor *e, const char *src, const char *alt, float w, float h);
Sty sty_plain(void);

void step_begin(Editor *e, StepKind kind);
void step_end(Editor *e);
void step_close(Editor *e);                        // the next edit starts a new step
void doc_splice(Editor *e, int at, int nold, Para **now, int nnow); // takes the references
Pos doc_delete(Editor *e, Pos a, Pos b);
Pos doc_insert(Editor *e, Pos p, Paras *frag);     // takes the paragraphs; returns the end
void doc_fix(Editor *e);                           // a paragraph after every table, and at least one
void doc_reset(Editor *e, Paras *with);            // without undo
Paras doc_copy(Editor *e, Pos a, Pos b);
void table_fill(Paras *v);                         // every cell there, rows and columns from 0
void table_bounds(const Editor *e, int p, int *first, int *end, int *rows, int *cols);
int table_quote(Para *const *v, int n);            // how deep a table stands in quotes: its least quoted paragraph
int cell_first(const Editor *e, int p);
int cell_end(const Editor *e, int p);
void set_sel(Editor *e, Pos a, Pos c);
Pos pos_clamp(const Editor *e, Pos p);
Pos pos_of(const Editor *e, int offset);
int offset_of(const Editor *e, Pos p);
void paras_text(const Paras *v, int from, int to, Buf *out);
Paras text_paras(Editor *e, const char *s, int n, const Para *like, int sty); // cleaned and split at line ends
const char *editor_broken(Editor *e);              // for tests: what is wrong with the document, or NULL

// ── edit_cmd.c: what a person can do, without a view ────────────
void cmd_type(Editor *e, const char *s, int n);    // typed, with Markdown and links
void cmd_enter(Editor *e, bool soft);
void cmd_backspace(Editor *e, bool word);
void cmd_delete(Editor *e, bool word);
bool cmd_tab(Editor *e, bool back);                // false: nothing for it to do here, it goes to the next field
bool cmd_tab_here(const Editor *e);                // the cursor stands where Tab means something to the text
void cmd_table(Editor *e, int op);
enum { TB_ROW_ABOVE = 0x7E01, TB_ROW_BELOW, TB_COL_LEFT, TB_COL_RIGHT, TB_DEL_ROW, TB_DEL_COL, TB_DEL,
       TB_CUT, TB_COPY, TB_PASTE, TB_PASTE_PLAIN, TB_ALL };
void cmd_replace(Editor *e, Paras *frag);          // the selection
void restyle(Editor *e, Pos a, Pos b, void (*fn)(Editor *, Sty *, const void *), const void *arg);
Pos word_left(const Editor *e, Pos p);
Pos word_right(const Editor *e, Pos p);
void word_around(const Para *p, int b, int *from, int *to);
Pos char_left(const Editor *e, Pos p);
Pos char_right(const Editor *e, Pos p);
bool link_safe(const char *url);
void link_paras(Editor *e, Paras *v);              // plain text that comes from elsewhere
int link_scan(const char *s, int n);               // an address or link that is all of s: how much of it

// ── edit_html.c ─────────────────────────────────────────────────
Paras html_parse(Editor *e, const char *s, int n, bool paste, bool *whole); // in the box only. whole: false when it was too much, and words are missing
void paras_html(Editor *e, const Paras *v, int from, int to, Buf *out);
bool turns(const Para *p, bool around); // does it run from right to left, where what is around it does so or not: a number alone goes with that
int *table_cells(const Paras *v, int from, int end, int rows, int cols); // Grid.of, as the table is written out
void paras_plain(Editor *e, const Paras *v, int from, int to, Buf *out);
void list_numbers(const Paras *v, int from, int to, int *out); // of each paragraph, 0 when it has none

// ── edit_wire.c ─────────────────────────────────────────────────
Paras html_paras(Editor *e, const char *s, int n, bool paste); // read in a box; only the words when that fails
bool wire_take(Editor *e, const u8 *p, size_t size, Paras *v);              // what the box answered, checked
void fresh(Editor *e, Paras *v);                   // another text, nothing to undo (edit.c)
void pictures_load(Editor *e);                     // sends the next one on its way (edit.c)
Editor *editor_by_serial(void *user);              // NULL: it is gone (edit.c)
void late_end(Editor *e);
void put_html(Editor *e, const char *s, int n, bool paste); // at the cursor
void put_paras(Editor *e, Paras *v);               // the same, already read (edit.c)
bool late_shown(const Editor *e);                  // there is something to say about it
static inline bool locked(const Editor *e) { return e->late && !e->late->open && !e->late->insert; } // shown, and not to be changed
static inline bool as_set(const Editor *e) { return e->late && !e->late->insert && e->late->version == e->version; } // what was set is worth more than what is shown
float late_bar(UI *ui, Id id, Editor *e, Rect r, bool act); // the line above the text that says so; returns its height
extern double html_patience;                       // how long the window waits for the box; tests that read without one take their time

// ── edit_layout.c: places are from the top left of the editor ───
void lay_free(Lay *l);
void lay_doc(Editor *e, UI *ui, float width, EditOpt opt); // cheap when nothing changed
void lay_again(Editor *e);                         // the same after an edit
float lay_seen(Editor *e, float top, float low);   // lays out what is between the two; returns by how much what is seen moved down
float lay_more(Editor *e);                         // a slice of what still waits; the same
float lay_place(Editor *e, int *first); // where the first paragraph that is seen begins; the same one again when first is given back
const Para *shown_para(const Editor *e, int p);
int to_shown(const Editor *e, Pos p);
const Lay *lay_of(Editor *e, int p);               // with its pieces
TextStyle lay_style(const Editor *e, const Para *p, int sty);
Rect lay_caret(Editor *e, Pos p, bool eol);
bool lay_covered(Editor *e, int p);
Pos lay_shown(Editor *e, Pos p);
Pos lay_hit(Editor *e, float x, float y, bool *eol);
Pos lay_vertical(Editor *e, Pos p, bool *eol, float goal, int dir); // a line up or down
Pos lay_edge(Editor *e, Pos p, bool *eol, bool end); // of the line
bool lay_picture(Editor *e, float x, float y, Pos *out);
Rect lay_picture_rect(Editor *e, Pos p);
int lay_spans(Editor *e, int p, int line, int from, int to, float (*out)[2], int max); // in bytes of the shown paragraph
enum { QUOTE_IN = 16, LIST_IN = 24, CODE_X = 12, CODE_Y = 10, CELL_X = 10, CELL_Y = 6 };
