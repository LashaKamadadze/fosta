// Between layout.c and table.c.
#pragma once
#include "html/internal.h"

typedef struct { float x, y, w, h; u8 side; } Floated;
// Floats, measured from the corner of the box that contains them all. low: where the lowest on each side ends; sweep: how many to look through again
typedef struct { Vec(Floated) f; float low[2]; int sweep; } Flow;
typedef struct { Page *d; float view; int depth; bool quirks; } Lay;

float dim_px(Dim v, float of, float otherwise);
void edges(Box *x, float cw);                       // padding, border and side margins
void intrinsic(Lay *l, Box *x);                     // min_c and max_c, once
void width_set(Lay *l, Box *x, float cw, bool shrink); // x->w and the side margins
void layout_inside(Lay *l, Box *x, Flow *flow, float fx, float fy); // contents and x->h, for the width it has
float last_base(const Box *x);                      // baseline of the last line, or -1
void table_measure(Lay *l, Box *x);
void table_layout(Lay *l, Box *x);
float table_fit(Lay *l, Box *x, float want, bool given);   // the width the table takes when asked for this one
