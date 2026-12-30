// Inside src/font: properties of characters and the bidirectional algorithm.
#pragma once
#include "font/unidata.h"

const UniRec *uni(u32 cp);
u32 uni_mirrored(u32 cp);          // the glyph for right-to-left text, or cp itself
const char *uni_script(int script); // its ISO 15924 tag
u32 uni_compose(u32 a, u32 b);     // 0 when there is no such character
bool uni_decompose(u32 cp, u32 *a, u32 *b); // b is 0 for a single one
// Levels for one paragraph. *base is 0, 1 or -1 (find it, and store it).
// cp may be NULL: then there are no brackets to pair.
void bidi_levels(const u8 *cls, const u32 *cp, int n, int *base, u8 *level);
bool text_may_be_rtl(const char *s, int n); // quick; may say yes in vain
