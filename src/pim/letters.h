// Capital and small letters for all alphabets that have them and are likely in
// mail, independent of the locale. Shared inside src/pim.
#pragma once
#include "base/base.h"

static inline u32 letter_lower(u32 c) {
    if (c == 0x178) return 0xFF;
    if (c == 0x130) return 'i';
    if (c == 0x1E9E) return 0xDF;
    if ((c >= 0x48A && c <= 0x4BF) || (c >= 0x4D0 && c <= 0x52F) || (c >= 0x1F8 && c <= 0x21F) || (c >= 0x222 && c <= 0x233) || (c >= 0x1DE && c <= 0x1EF)) return c | 1;
    if ((c >= 0x4C1 && c <= 0x4CE) || (c >= 0x1CD && c <= 0x1DC)) return c & 1 ? c + 1 : c;
    if (c == 0x18F) return 0x259; // Azerbaijani
    if (c == 0x4C0) return 0x4CF;
    if (c == 0x1A0 || c == 0x1AF) return c + 1; // Vietnamese
    if (c >= 0x531 && c <= 0x556) return c + 48;
    if (c == 0x386) return 0x3AC;
    if (c >= 0x388 && c <= 0x38A) return c + 37;
    if (c == 0x38C) return 0x3CC;
    if (c == 0x38E || c == 0x38F) return c + 63;
    if (c >= 0x3A9 && c <= 0x3AB) return c + 32;
    if (c == 0x138 || c == 0x149 || (c >= 0x1E95 && c <= 0x1E9F)) return c; // no pairs here
    return cp_lower(c);
}
static inline u32 letter_upper(u32 c) { // the letter itself if it has no capital
    if (c >= 'a' && c <= 'z') return c - 32;
    if (c < 0xB5 || c == 0xDF || c == 0x131) return c;
    if (c >= 0x10D0 && c <= 0x10FF) return c; // Georgian is not written with capitals
    if (c == 0xFF) return 0x178;
    if (c == 0x259) return 0x18F;
    if (c == 0x3C2) return 0x3A3; // the final sigma
    if (c == 0x4CF) return 0x4C0;
    static const i16 steps[] = {-32, -1, -80, -48, -37, -38, -63, -64, -15};
    for (int i = 0; i < COUNT(steps); i++) { u32 u = (u32)((i32)c + steps[i]); if (letter_lower(u) == c && u != c) return u; }
    return c;
}
