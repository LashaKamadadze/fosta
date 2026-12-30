// The PDF reader's own header: objects, colours, fonts, drawing.
#pragma once
#include "draw/image_font.h"
#include "draw/image_priv.h"
#include "pim/pim.h"

// ── Objects ─────────────────────────────────────────────────────
typedef enum { O_NULL, O_BOOL, O_INT, O_REAL, O_STR, O_NAME, O_ARRAY, O_DICT, O_STREAM, O_REF, O_OP, O_END } ObjKind; // O_OP: a bare word
typedef struct Obj Obj;
struct Obj {
    u8 kind;
    int n;            // bytes, items, or pairs of a dictionary
    union {
        i64 i;
        double r;
        const char *s; // NUL-terminated
        const Obj *v;  // items, or key, value, key, value
    };
    u32 num, gen;     // O_REF: what it points to; O_STREAM: which object it is
    size_t at, len;   // O_STREAM: the bytes in the file
};
typedef struct { const u8 *p; size_t n, at; } Lex;
typedef struct { u8 kind; u16 gen; u64 at; u32 in; Obj *obj; bool busy, unpacked; } XEntry; // kind 0 none, 1 at a place, 2 in object stream `in`; unpacked: an object stream that has been read
typedef struct { u8 key[32]; int bytes, version; bool on, aes, plain_strings, plain_streams; u32 skip; } PdfCrypt;
typedef struct { const Obj *dict, *resources; double box[4]; int rotate; } PdfPage;
struct PdfFont;
struct Pdf {
    const u8 *p;
    size_t n, base;   // base: where "%PDF" is
    u8 *own;          // a copy of the bytes
    Arena mem;
    XEntry *x;
    u32 xn;
    Obj trailer;
    bool repaired;
    PdfCrypt crypt;
    Vec(PdfPage) pages;
    struct PdfFont *fonts;
    int functions;    // opened so far
};

// Everything here works within the budget of the call from outside (see work() in draw/image_priv.h).
Obj pdf_lex(Pdf *p, Lex *l, Arena *a, bool refs, int depth); // one object or word
const Obj *pdf_deref(Pdf *p, const Obj *o);                  // never NULL
const Obj *pdf_get(Pdf *p, const Obj *dict, const char *key); // follows references; O_NULL when missing
const Obj *pdf_raw(const Obj *dict, const char *key);        // as it stands, or NULL
const Obj *pdf_item(Pdf *p, const Obj *array, int i);
double pdf_num(const Obj *o, double other);
int pdf_int(const Obj *o, int other);
bool pdf_is(const Obj *o, const char *name);                 // that name or word
int pdf_nums(Pdf *p, const Obj *array, double *out, int max); // how many were numbers
Mat pdf_mat(Pdf *p, const Obj *array);
static const Obj OBJ_NULL = {0};

// ── Streams ─────────────────────────────────────────────────────
// Undoes the filters. A picture format at the end is left as it is and named in *last, with its parameters.
typedef enum { F_NONE, F_DCT, F_JPX, F_JBIG2 } LastFilter;
bool pdf_stream(Pdf *p, const Obj *stream, Buf *out, LastFilter *last, const Obj **parms);
bool pdf_filter(Pdf *p, const char *name, const Obj *parms, Buf *b); // in place
size_t ccitt_decode(const u8 *p, size_t n, int k, int columns, int rows, bool align, bool black_is_1, Buf *out); // returns the bytes it took
bool jbig2_decode(const u8 *globals, size_t gn, const u8 *p, size_t n, int w, int h, Buf *out); // rows of bits, 0 is black

bool pdf_crypt_open(Pdf *p, const Obj *enc); // false when it wants a password
void pdf_decrypt(const PdfCrypt *c, u32 num, u32 gen, Buf *b, bool string);

// ── Functions and colours ───────────────────────────────────────
typedef struct Fn Fn;
Fn *fn_open(Pdf *p, const Obj *o, int depth); // lives as long as the Pdf; NULL if unusable
int fn_run(const Fn *f, const double *in, double *out); // returns the number of outputs, at most 32

typedef enum { CS_GRAY, CS_RGB, CS_CMYK, CS_LAB, CS_INDEXED, CS_TINT, CS_PATTERN } CsKind;
typedef struct ColorSpace ColorSpace;
struct ColorSpace {
    CsKind kind;
    int n;
    const ColorSpace *base; // of an indexed, tinted or pattern space
    const u8 *table;        // indexed
    int table_n, high;
    const Fn *fn;           // CS_TINT
    bool none;              // the colorant None: leaves no mark
    double white[3], range[4];
};
const ColorSpace *cs_open(Pdf *p, const Obj *o, const Obj *resources, int depth); // never NULL
extern const ColorSpace CS_GRAY_, CS_RGB_, CS_CMYK_;
u32 cs_color(const ColorSpace *cs, const double *v); // 0xRRGGBB
void cs_start(const ColorSpace *cs, double *v);       // its first colour

// ── Fonts ───────────────────────────────────────────────────────
typedef struct PdfFont PdfFont;
struct PdfFont {
    PdfFont *next;
    const Obj *dict;
    bool composite, type3, vertical, borrowed; // borrowed: a font of the system stands in
    OFont *own;
    const OFont *font;
    Buf bytes;                    // of the embedded file
    int glyph[256];               // simple fonts; -1 missing
    u32 cp[256];
    double width[256];            // in ems
    // Composite fonts
    const Obj *procs, *resources; // type 3
    const Obj *proc[256];
    Mat matrix;
    struct { u32 from, to; double w; } *widths;
    int nwidths;
    double missing;
    u8 *cid_gid;
    size_t cid_gid_n;
    struct CMap *codes, *unicode;
    Path *cache;                  // by glyph
    u8 *cached;
    int ncache;
    Path other[64];               // characters taken from yet another font
    u32 other_cp[64];
    double other_width[64];
};
typedef struct { u32 code; int glyph, bytes; double width; u32 cp[8]; int ncp; } PdfChar;
PdfFont *pdf_font(Pdf *p, const Obj *dict);
bool pdf_next_char(PdfFont *f, const u8 *s, int n, int *at, PdfChar *out);
const Path *pdf_glyph(PdfFont *f, const PdfChar *c, double *squeeze); // the outline, an em being 1; NULL if there is none
void pdf_fonts_free(Pdf *p);

// ── Drawing ─────────────────────────────────────────────────────
typedef struct { float x, y, x1, y1, size, dx, dy; int at, n; bool space; } TextBit; // a character: where on the page, and its text
typedef struct { Vec(TextBit) v; Buf text; } TextOut;
void pdf_draw_page(Pdf *p, const PdfPage *page, Canvas *to, Mat m, TextOut *text); // `to` NULL: only the text
Mat pdf_page_matrix(const PdfPage *page, double width, double height);
