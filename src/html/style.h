// Between value.c, which reads declarations, and css.c, which applies them.
#pragma once
#include "html/internal.h"

typedef struct { float px, em, rem, pct, vw, vh, num; u8 kind; } Len;
enum { L_BAD, L_AUTO, L_LEN, L_NUM };

// Longhands. The name is the field group they set
typedef enum {
    P_COLOR, P_SIZE, P_FAMILY, P_WEIGHT, P_ITALIC, P_LINE, P_TRACK, P_WORD, P_INDENT, P_ALIGN, P_TRANSFORM, P_WS, P_WBREAK, P_DIR,
    P_LIST, P_LIST_POS, P_VISIBILITY, P_COLLAPSE, P_SPACING, P_EMPTY, P_TABULAR,
    P_DISPLAY, P_FLOAT, P_CLEAR, P_POSITION, P_VALIGN, P_OVERFLOW, P_BOX, P_TABLE_LAYOUT, P_DECO, P_DECO_COLOR, P_OPACITY,
    P_WIDTH, P_HEIGHT, P_MIN_W, P_MIN_H, P_MAX_W, P_MAX_H,
    P_MARGIN_T, P_MARGIN_R, P_MARGIN_B, P_MARGIN_L, P_PAD_T, P_PAD_R, P_PAD_B, P_PAD_L,
    P_BW_T, P_BW_R, P_BW_B, P_BW_L, P_BS_T, P_BS_R, P_BS_B, P_BS_L, P_BC_T, P_BC_R, P_BC_B, P_BC_L,
    P_RADIUS_TL, P_RADIUS_TR, P_RADIUS_BR, P_RADIUS_BL, P_INSET_T, P_INSET_R, P_INSET_B, P_INSET_L,
    P_BG, P_BG_IMAGE, P_BG_SIZE, P_BG_REPEAT, P_BG_POS, P_SHADOW,
    P_FDIR, P_FWRAP, P_JUSTIFY, P_ITEMS, P_SELF, P_GROW, P_SHRINK, P_BASIS, P_ORDER, P_GAP_X, P_GAP_Y, P_GRID, P_SPAN, P_CUT,
    P_COUNT
} Prop;
enum { V_SET, V_INHERIT, V_INITIAL, V_UNSET };
typedef struct {
    u8 prop, mode;
    bool important;
    u8 kw, kw2;
    union { Len len; Color c; const char *s; const Gradient *g; Shadow sh; } u;
    Dim *pair; // two lengths: background size and position, border spacing
} Decl;
typedef Vec(Decl) Decls;

typedef struct { const char *name, *val; } Var;
typedef Vec(Var) Vars;
enum { COL_CURRENT = 1 }; // kw of a colour: the text colour

void decls_parse(Arena *mem, const Vars *vars, const char *s, size_t n, Decls *out);
bool decl_parse(Arena *mem, const char *name, const char *v, size_t n, bool important, Decls *out);
Len len_parse(const char *s, size_t n);
int family_of(const char *s, size_t n);
bool uses_viewport(const Decl *d);
// One declaration after the other; s moves on. False at the end
bool decl_next(const char **s, const char *end, const char **name, size_t *nn, const char **val, size_t *vn, bool *important);
