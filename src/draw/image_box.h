// Pictures that somebody else made: read in a box (sys/box.h), never here. For our own there is image_decode.
// Only declarations, so that a test of the toolkit can put something else in their place.
#pragma once
#include "draw/image.h"

typedef struct {
    int most_w, most_h;  // made smaller to fit, in proportion, inside of the box; 0: as it is
    i64 most_area;       // likewise, in pixels
    bool first;          // only the first frame of an animation
    const bool *stop;    // ends it within some milliseconds, NULL then; may be NULL
} ImageAsk;
typedef struct {
    int w, h;            // before it was made smaller; 0 if it could not be read
    int rounds;          // how often an animation says it runs, as browsers count; -1: for ever
    double cpu;          // processor seconds that the box took
    bool lost;           // no word on the file: the box died, took too long or could not be started (and *stop was not the reason)
} ImageGot;
// Any picture by its content, SVG too. NULL: broken, too large, stopped, or the box died. ask and got may be NULL. Blocks: call it on a thread
Image *image_foreign(const void *p, size_t n, const ImageAsk *ask, ImageGot *got);
