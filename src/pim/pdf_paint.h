// PDF: pictures and shadings, for pdf_draw.c.
#pragma once
#include "pim/pdf_priv.h"

// A picture from its dictionary; bytes only for one written inside the content. Stencils take the colour.
Image *pdf_image(Pdf *p, const Obj *dict, const Buf *bytes, const Obj *res, u32 color);
size_t pdf_image_size(Pdf *p, const Obj *dict, const Obj *res); // of an unfiltered inline picture; 0 when filtered
// Fills the clip of `paint` with the shading. as_pattern: with its background too
void pdf_shading(Pdf *p, const Obj *shading, Mat m, const Obj *res, Canvas *to, const Paint *paint, bool as_pattern, i64 *pixels);
