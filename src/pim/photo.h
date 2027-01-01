// Between photo_keep.c, which writes a photo or a film anew from the parts that show it, and photo_place.c, which looks at what was left out. Everybody else takes pim.h
#pragma once
#include "pim/pim.h"

typedef enum { KEEP_NO_PHOTO, KEEP_WRITTEN, KEEP_UNSURE } KeepIs; // UNSURE: a kind whose parts are not listed, or something broken: nothing is written
KeepIs photo_keep(const u8 *p, size_t n, Buf *out, Buf *gone); // gone: all that is not in out, one part behind the other
int photo_turned(const u8 *tiff, size_t n); // how the camera was held, 1 to 8
