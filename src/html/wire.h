// What goes between the program and the box in which letters are read (doc_wire.c), and how the program paints it (show.c).
// The program trusts nothing in it: whatever reads here checks. One function writes and reads each thing, so that both
// sides cannot differ; reading, it refuses what is out of bounds and never looks at it again.
#pragma once
#include "html/html.h"

enum {
    WIRE_PICS = 100000,       // pictures of one letter
    WIRE_ITEMS = 100000,      // painted in one band
    WIRE_LINKS = 5000,
    WIRE_TEXT = 64 << 20,     // bytes of one text
    WIRE_BEGIN = 256 << 10,   // of a picture that is still coming: a photograph may have that much before its size
    WIRE_PARA = 1 << 16,      // of a paragraph in two directions that goes along whole
};
typedef struct {
    Buf *out;         // writing: to here; NULL: reading
    const u8 *p;      // reading: from here
    size_t n, at;
    bool bad;         // something was wrong: nothing that was read may be used
    Arena *mem;       // where texts that were read lie
    const char *para; // the paragraph that pieces of text belong to
    int para_n;
} Wire;
static inline Wire wire_to(Buf *out) { return (Wire){.out = out}; }
static inline Wire wire_from(const void *p, size_t n, Arena *mem) { return (Wire){.p = p, .n = n, .mem = mem}; }
bool wire_done(Wire *w); // reading: all of it was good and nothing is left
void w_float(Wire *w, float *v);                 // finite, up to ten million
void w_int(Wire *w, int *v, int lo, int hi);
void w_u8(Wire *w, u8 *v, int hi);
void w_yes(Wire *w, bool *v);
void w_color(Wire *w, u32 *v);
void w_long(Wire *w, u64 *v);
void w_text(Wire *w, const char **s, int *n, int most); // UTF-8 without a NUL inside; read, it ends with one
void w_bytes(Wire *w, const char **s, int *n, int most); // the letter itself, to the box: as it came, unchecked. Writing: only how many, they follow by themselves; read, they lie where they came
void w_rect(Wire *w, Rect *r);
void w_style(Wire *w, TextStyle *ts);
void w_options(Wire *w, DocOptions *o, bool *image); // image: whether there is somebody to ask for pictures
void w_hit(Wire *w, DocHit *h);
bool utf8_good(const char *s, size_t n);         // and no NUL
bool image_url_ok(const char *url);              // a kind of address a picture may come from at all
bool quoted_html_ok(const char *s, size_t n, bool numbered); // only what page_sanitize and the copies write: known elements and attributes, no script, no strange address; numbered: pictures may still be named by their number

// ── What is painted ─────────────────────────────────────────────
// In the coordinates of the letter, not yet on the pixel grid: the program does that, for every place it is scrolled to
typedef struct { float px, pct; u32 kind; } Dim; // px + pct % of the container
enum { D_AUTO, D_LEN };
enum { BG_AUTO, BG_COVER, BG_CONTAIN, BG_SIZE };
enum { BS_NONE, BS_SOLID, BS_DASHED, BS_DOTTED, BS_DOUBLE };
enum { TOP, RIGHT, BOTTOM, LEFT };
enum { DECO_UNDER = 1, DECO_OVER = 2, DECO_STRIKE = 4 };
typedef struct { Color c; float at; bool has_at; } Stop;
typedef struct { float angle; int n; Stop stop[8]; } Gradient; // degrees, 0 upwards, clockwise
typedef struct { float x, y, blur, spread; Color c; } Shadow;

typedef enum { W_BOX, W_PIC, W_GAP, W_PARA, W_TEXT, W_LIT, W_RECT, W_SHEET, W_MARK, W_TOGGLE, W_CLIP, W_UNCLIP, W_ALPHA, W_UNALPHA, W_KINDS } WKind;
typedef struct {
    Rect r;
    Dim radius[4];
    bool rounded, open, close;  // open, close: it does not go on before or after
    bool own;                   // may have a picture or a slanted gradient behind it
    bool plate;                 // the light ground of a bar code
    Color bg;
    bool shaded, fades, framed; // what follows is there
    Shadow shadow;
    Gradient grad;
    int pic;                    // behind it; -1: none
    u8 size, repeat_x, repeat_y;
    Dim w, h, x, y;
    float bw[4];
    u8 bs[4];
    Color bc[4];
} WBox;
typedef struct { Rect r; float radius, alpha; int pic; bool plate; Color ground; } WPic; // plate: put a light one behind it, if it would not be seen on this ground
typedef struct { Rect r; float radius, size; Color c; const char *alt; int n; } WGap; // where a picture is missing
typedef struct {
    float x, y, w;              // y: the baseline
    TextStyle ts;
    Color c;
    const char *s; int n;       // the words; mixed: at that place of the paragraph
    bool mixed, rtl; int at, para_n; // para_n: reading, how long that paragraph is, which begins `at` before s
    bool spaced; float space;   // every space is this much wider
    bool hyphen;
    u8 deco; Color deco_c;
    bool now; float a, b; Color now_c; // between a and b in another colour: the match one stands on
} WText;
typedef struct { float x, w; bool line; float top, bottom; float up, down; Color c; float radius; } WLit; // the ground of selected or found words; line: from top to bottom, else around the baseline `top`
typedef struct { Rect r; Color c; float edge; } WRect;
typedef struct { u8 kind; float x, y, size; Color c; } WMark; // of a list: disc, circle, square; also the button for quoted text
typedef struct { Rect r; float radius, alpha; } WClip;
typedef struct {
    u8 kind;
    float y0, y1; // reading: where it is, roughly
    union { WBox box; WPic pic; WGap gap; WText text; WLit lit; WRect rect; WMark mark; WClip clip; };
} WItem;
void w_item(Wire *w, WItem *it); // kind is set by whoever writes

typedef struct { Arena mem; Vec(WItem) items; float y0, y1; } Show;
bool show_read(Show *s, const void *p, size_t n, int npics); // false: nothing of it can be used
void show_free(Show *s);

// The pictures, by the number they were asked for with, and what is made for painting
typedef struct {
    Vec(const Image *) pics;
    Vec(Image *) made, old;  // gradients as pictures; the renderer may still look at the old ones
    Vec(u64) made_for;
    Vec(struct { u64 id; Color ground; bool lost; }) logos; // pictures looked at: would they vanish on this ground
} Easel;
void easel_turn(Easel *e); // the letter is built anew: its pictures get new numbers
void easel_free(Easel *e);
float color_contrast(Color a, Color b); // color.c
bool image_covers(const Image *im); // whether it hides what is behind it, or is a pattern with holes
void show_draw(const Show *s, Easel *e, const DocOptions *o, float zoom, DrawList *dl, float x, float y, Rect visible);
void clip_pictures(Easel *e, Buf *html);  // <img src="fosta:NUMBER"> gets its pixels, as data:

// ── Where the pointer meets something ───────────────────────────
typedef struct { Rect in, r; int link, pic; u8 kind; bool top; } Area; // in: where; r: all of it; link, pic: which, or -1; top: words, and no line above them to which their upper edge belongs
enum { AREA_TOGGLE, AREA_PIC, AREA_WORDS, AREA_BUTTON, AREA_KINDS }; // asked in this order
typedef struct { int key; const char *href, *raw, *text; bool lies; } WLink; // key: which link of the letter
typedef struct { int url; const char *src, *alt; } WSeen;        // a picture; url: its number, or -1 and src
typedef struct { Arena mem; Vec(Area) areas; Vec(WLink) links; Vec(WSeen) pics; float y0, y1; } Places;
void w_places(Wire *w, Places *p, int npics);

// ── The conversation ────────────────────────────────────────────
// To the box: the number of the letter, then any number of orders, at most one question behind them. Back: BACK_ASK for a
// picture in the middle of it, then BACK_ANSWER with the number of the question. One question is under way at a time.
enum { SAY_HTML, SAY_TEXT, SAY_OPTIONS, SAY_PICTURES, SAY_TOGGLE, SAY_SELECT, SAY_SELECT_TO, SAY_SELECT_ALL, SAY_SELECT_NONE, SAY_CLOSE, SAY_PICTURE,
       ASK_STATE, ASK_SHOW, ASK_LINKS, ASK_LINK, ASK_HIT, ASK_LIES, ASK_WORDS, ASK_FIND, ASK_GOTO, SAY_COUNT };
enum { BACK_ASK, BACK_ANSWER };
enum { READY_OPEN, READY_STYLE, READY_BUILT, READY_LAID };         // how far a letter has to be for ASK_STATE
enum { WORDS_SELECTED, WORDS_HTML, WORDS_CLIP, WORDS_ALL };
enum { SPIES = 256 };                                              // addresses of trackers that are named
typedef struct {
    int ready;
    bool designed, has_quote, folded, has_sel, paints, button;
    int blocked, trackers, nspies;
    const char *spy[SPIES];
    float h, w;
    Rect at;   // of the button for what is quoted
} State;
void w_state(Wire *w, State *s);
// About one picture. Of one that is pending w and h may be known already, or else the n first bytes of its file are there, which follow by themselves
typedef struct { bool there, pending, blocked, covers; int w, h, frames, most, n; const char *p; } Answer;
void w_answer(Wire *w, Answer *a);
typedef struct { Rect r; int key; } Spotted; // a link
