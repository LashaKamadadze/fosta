// WebP: lossy (VP8, RFC 6386), lossless (VP8L), alpha and animation (RFC 9649).
#include "draw/image_priv.h"

// ── Tables from the standards ───────────────────────────────────
static const u8 COEF_START[4 * 8 * 3 * 11] = {
    128,128,128,128,128,128,128,128,128,128,128,128,128,128,128,128,128,128,128,128,128,128,128,128,128,128,128,128,128,128,128,128,128,
    253,136,254,255,228,219,128,128,128,128,128,189,129,242,255,227,213,255,219,128,128,128,106,126,227,252,214,209,255,255,128,128,128,1,
    98,248,255,236,226,255,255,128,128,128,181,133,238,254,221,234,255,154,128,128,128,78,134,202,247,198,180,255,219,128,128,128,1,185,
    249,255,243,255,128,128,128,128,128,184,150,247,255,236,224,128,128,128,128,128,77,110,216,255,236,230,128,128,128,128,128,1,101,251,
    255,241,255,128,128,128,128,128,170,139,241,252,236,209,255,255,128,128,128,37,116,196,243,228,255,255,255,128,128,128,1,204,254,255,
    245,255,128,128,128,128,128,207,160,250,255,238,128,128,128,128,128,128,102,103,231,255,211,171,128,128,128,128,128,1,152,252,255,240,
    255,128,128,128,128,128,177,135,243,255,234,225,128,128,128,128,128,80,129,211,255,194,224,128,128,128,128,128,1,1,255,128,128,128,
    128,128,128,128,128,246,1,255,128,128,128,128,128,128,128,128,255,128,128,128,128,128,128,128,128,128,128,198,35,237,223,193,187,162,
    160,145,155,62,131,45,198,221,172,176,220,157,252,221,1,68,47,146,208,149,167,221,162,255,223,128,1,149,241,255,221,224,255,255,128,
    128,128,184,141,234,253,222,220,255,199,128,128,128,81,99,181,242,176,190,249,202,255,255,128,1,129,232,253,214,197,242,196,255,255,
    128,99,121,210,250,201,198,255,202,128,128,128,23,91,163,242,170,187,247,210,255,255,128,1,200,246,255,234,255,128,128,128,128,128,
    109,178,241,255,231,245,255,255,128,128,128,44,130,201,253,205,192,255,255,128,128,128,1,132,239,251,219,209,255,165,128,128,128,94,
    136,225,251,218,190,255,255,128,128,128,22,100,174,245,186,161,255,199,128,128,128,1,182,249,255,232,235,128,128,128,128,128,124,143,
    241,255,227,234,128,128,128,128,128,35,77,181,251,193,211,255,205,128,128,128,1,157,247,255,236,231,255,255,128,128,128,121,141,235,
    255,225,227,255,255,128,128,128,45,99,188,251,195,217,255,224,128,128,128,1,1,251,255,213,255,128,128,128,128,128,203,1,248,255,255,
    128,128,128,128,128,128,137,1,177,255,224,255,128,128,128,128,128,253,9,248,251,207,208,255,192,128,128,128,175,13,224,243,193,185,
    249,198,255,255,128,73,17,171,221,161,179,236,167,255,234,128,1,95,247,253,212,183,255,255,128,128,128,239,90,244,250,211,209,255,255,
    128,128,128,155,77,195,248,188,195,255,255,128,128,128,1,24,239,251,218,219,255,205,128,128,128,201,51,219,255,196,186,128,128,128,
    128,128,69,46,190,239,201,218,255,228,128,128,128,1,191,251,255,255,128,128,128,128,128,128,223,165,249,255,213,255,128,128,128,128,
    128,141,124,248,255,255,128,128,128,128,128,128,1,16,248,255,255,128,128,128,128,128,128,190,36,230,255,236,255,128,128,128,128,128,
    149,1,255,128,128,128,128,128,128,128,128,1,226,255,128,128,128,128,128,128,128,128,247,192,255,128,128,128,128,128,128,128,128,240,
    128,255,128,128,128,128,128,128,128,128,1,134,252,255,255,128,128,128,128,128,128,213,62,250,255,255,128,128,128,128,128,128,55,93,
    255,128,128,128,128,128,128,128,128,128,128,128,128,128,128,128,128,128,128,128,128,128,128,128,128,128,128,128,128,128,128,128,128,
    128,128,128,128,128,128,128,128,128,202,24,213,235,186,191,220,160,240,175,255,126,38,182,232,169,184,228,174,255,187,128,61,46,138,
    219,151,178,240,170,255,216,128,1,112,230,250,199,191,247,159,255,255,128,166,109,228,252,211,215,255,174,128,128,128,39,77,162,232,
    172,180,245,178,255,255,128,1,52,220,246,198,199,249,220,255,255,128,124,74,191,243,183,193,250,221,255,255,128,24,71,130,219,154,170,
    243,182,255,255,128,1,182,225,249,219,240,255,224,128,128,128,149,150,226,252,216,205,255,171,128,128,128,28,108,170,242,183,194,254,
    223,255,255,128,1,81,230,252,204,203,255,192,128,128,128,123,102,209,247,188,196,255,233,128,128,128,20,95,153,243,164,173,255,203,
    128,128,128,1,222,248,255,216,213,128,128,128,128,128,168,175,246,252,235,205,255,255,128,128,128,47,116,215,255,211,212,255,255,128,
    128,128,1,121,236,253,212,214,255,255,128,128,128,141,84,213,252,201,202,255,219,128,128,128,42,80,160,240,162,185,255,205,128,128,
    128,1,1,255,128,128,128,128,128,128,128,128,244,1,255,128,128,128,128,128,128,128,128,238,1,255,128,128,128,128,128,128,128,128
};
static const u8 COEF_UPDATE[4 * 8 * 3 * 11] = {
    255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,
    176,246,255,255,255,255,255,255,255,255,255,223,241,252,255,255,255,255,255,255,255,255,249,253,253,255,255,255,255,255,255,255,255,
    255,244,252,255,255,255,255,255,255,255,255,234,254,254,255,255,255,255,255,255,255,255,253,255,255,255,255,255,255,255,255,255,255,
    255,246,254,255,255,255,255,255,255,255,255,239,253,254,255,255,255,255,255,255,255,255,254,255,254,255,255,255,255,255,255,255,255,
    255,248,254,255,255,255,255,255,255,255,255,251,255,254,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,
    255,253,254,255,255,255,255,255,255,255,255,251,254,254,255,255,255,255,255,255,255,255,254,255,254,255,255,255,255,255,255,255,255,
    255,254,253,255,254,255,255,255,255,255,255,250,255,254,255,254,255,255,255,255,255,255,254,255,255,255,255,255,255,255,255,255,255,
    255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,
    217,255,255,255,255,255,255,255,255,255,255,225,252,241,253,255,255,254,255,255,255,255,234,250,241,250,253,255,253,254,255,255,255,
    255,254,255,255,255,255,255,255,255,255,255,223,254,254,255,255,255,255,255,255,255,255,238,253,254,254,255,255,255,255,255,255,255,
    255,248,254,255,255,255,255,255,255,255,255,249,254,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,
    255,253,255,255,255,255,255,255,255,255,255,247,254,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,
    255,253,254,255,255,255,255,255,255,255,255,252,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,
    255,254,254,255,255,255,255,255,255,255,255,253,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,
    255,254,253,255,255,255,255,255,255,255,255,250,255,255,255,255,255,255,255,255,255,255,254,255,255,255,255,255,255,255,255,255,255,
    255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,
    186,251,250,255,255,255,255,255,255,255,255,234,251,244,254,255,255,255,255,255,255,255,251,251,243,253,254,255,254,255,255,255,255,
    255,253,254,255,255,255,255,255,255,255,255,236,253,254,255,255,255,255,255,255,255,255,251,253,253,254,254,255,255,255,255,255,255,
    255,254,254,255,255,255,255,255,255,255,255,254,254,254,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,
    255,254,255,255,255,255,255,255,255,255,255,254,254,255,255,255,255,255,255,255,255,255,254,255,255,255,255,255,255,255,255,255,255,
    255,255,255,255,255,255,255,255,255,255,255,254,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,
    255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,
    255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,
    255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,
    248,255,255,255,255,255,255,255,255,255,255,250,254,252,254,255,255,255,255,255,255,255,248,254,249,253,255,255,255,255,255,255,255,
    255,253,253,255,255,255,255,255,255,255,255,246,253,253,255,255,255,255,255,255,255,255,252,254,251,254,254,255,255,255,255,255,255,
    255,254,252,255,255,255,255,255,255,255,255,248,254,253,255,255,255,255,255,255,255,255,253,255,254,254,255,255,255,255,255,255,255,
    255,251,254,255,255,255,255,255,255,255,255,245,251,254,255,255,255,255,255,255,255,255,253,253,254,255,255,255,255,255,255,255,255,
    255,251,253,255,255,255,255,255,255,255,255,252,253,254,255,255,255,255,255,255,255,255,255,254,255,255,255,255,255,255,255,255,255,
    255,252,255,255,255,255,255,255,255,255,255,249,255,254,255,255,255,255,255,255,255,255,255,255,254,255,255,255,255,255,255,255,255,
    255,255,253,255,255,255,255,255,255,255,255,250,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,
    255,255,255,255,255,255,255,255,255,255,255,254,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255
};
static const u8 SUB_PROB[10 * 10 * 9] = { // by the mode above, then the mode to the left
    231,120,48,89,115,113,120,152,112,152,179,64,126,170,118,46,70,95,175,69,143,80,85,82,72,155,103,56,58,10,171,218,189,17,13,152,114,
    26,17,163,44,195,21,10,173,121,24,80,195,26,62,44,64,85,144,71,10,38,171,213,144,34,26,170,46,55,19,136,160,33,206,71,63,20,8,114,114,
    208,12,9,226,81,40,11,96,182,84,29,16,36,134,183,89,137,98,101,106,165,148,72,187,100,130,157,111,32,75,80,66,102,167,99,74,62,40,234,
    128,41,53,9,178,241,141,26,8,107,74,43,26,146,73,166,49,23,157,65,38,105,160,51,52,31,115,128,104,79,12,27,217,255,87,17,7,87,68,71,
    44,114,51,15,186,23,47,41,14,110,182,183,21,17,194,66,45,25,102,197,189,23,18,22,88,88,147,150,42,46,45,196,205,43,97,183,117,85,38,
    35,179,61,39,53,200,87,26,21,43,232,171,56,34,51,104,114,102,29,93,77,39,28,85,171,58,165,90,98,64,34,22,116,206,23,34,43,166,73,107,
    54,32,26,51,1,81,43,31,68,25,106,22,64,171,36,225,114,34,19,21,102,132,188,16,76,124,62,18,78,95,85,57,50,48,51,193,101,35,159,215,
    111,89,46,111,60,148,31,172,219,228,21,18,111,112,113,77,85,179,255,38,120,114,40,42,1,196,245,209,10,25,109,88,43,29,140,166,213,37,
    43,154,61,63,30,155,67,45,68,1,209,100,80,8,43,154,1,51,26,71,142,78,78,16,255,128,34,197,171,41,40,5,102,211,183,4,1,221,51,50,17,
    168,209,192,23,25,82,138,31,36,171,27,166,38,44,229,67,87,58,169,82,115,26,59,179,63,59,90,180,59,166,93,73,154,40,40,21,116,143,209,
    34,39,175,47,15,16,183,34,223,49,45,183,46,17,33,183,6,98,15,32,183,57,46,22,24,128,1,54,17,37,65,32,73,115,28,128,23,128,205,40,3,9,
    115,51,192,18,6,223,87,37,9,115,59,77,64,21,47,104,55,44,218,9,54,53,130,226,64,90,70,205,40,41,23,26,57,54,57,112,184,5,41,38,166,
    213,30,34,26,133,152,116,10,32,134,39,19,53,221,26,114,32,73,255,31,9,65,234,2,15,1,118,73,75,32,12,51,192,255,160,43,51,88,31,35,67,
    102,85,55,186,85,56,21,23,111,59,205,45,37,192,55,38,70,124,73,102,1,34,98,125,98,42,88,104,85,117,175,82,95,84,53,89,128,100,113,101,
    45,75,79,123,47,51,128,81,171,1,57,17,5,71,102,57,53,41,49,38,33,13,121,57,73,26,1,85,41,10,67,138,77,110,90,47,114,115,21,2,10,102,
    255,166,23,6,101,29,16,10,85,128,101,196,26,57,18,10,102,102,213,34,20,43,117,20,15,36,163,128,68,1,26,102,61,71,37,34,53,31,243,192,
    69,60,71,38,73,119,28,222,37,68,45,128,34,1,47,11,245,171,62,17,19,70,146,85,55,62,70,37,43,37,154,100,163,85,160,1,63,9,92,136,28,64,
    32,201,85,75,15,9,9,64,255,184,119,16,86,6,28,5,64,255,25,248,1,56,8,17,132,137,255,55,116,128,58,15,20,82,135,57,26,121,40,164,50,31,
    137,154,133,25,35,218,51,103,44,131,131,123,31,6,158,86,40,64,135,148,224,45,183,128,22,26,17,131,240,154,14,1,209,45,16,21,91,64,222,
    7,1,197,56,21,39,155,60,138,23,102,213,83,12,13,54,192,255,68,47,28,85,26,85,85,128,128,32,146,171,18,11,7,63,144,171,4,4,246,35,27,
    10,146,174,171,12,26,128,190,80,35,99,180,80,126,54,45,85,126,47,87,176,51,41,20,32,101,75,128,139,118,146,116,128,85,56,41,15,176,
    236,85,37,9,62,71,30,17,119,118,255,17,18,138,101,38,60,138,55,70,43,26,142,146,36,19,30,171,255,97,27,20,138,45,61,62,219,1,81,188,
    64,32,41,20,117,151,142,20,21,163,112,19,12,61,195,128,48,4,24
};
static const u8 DC_STEP[128] = {
    4,5,6,7,8,9,10,10,11,12,13,14,15,16,17,17,18,19,20,20,21,21,22,22,23,23,24,25,25,26,27,28,29,30,31,32,33,34,35,36,37,37,38,39,40,41,
    42,43,44,45,46,46,47,48,49,50,51,52,53,54,55,56,57,58,59,60,61,62,63,64,65,66,67,68,69,70,71,72,73,74,75,76,76,77,78,79,80,81,82,83,
    84,85,86,87,88,89,91,93,95,96,98,100,101,102,104,106,108,110,112,114,116,118,122,124,126,128,130,132,134,136,138,140,143,145,148,151,
    154,157
};
static const u16 AC_STEP[128] = {
    4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31,32,33,34,35,36,37,38,39,40,41,42,43,44,45,46,47,48,49,
    50,51,52,53,54,55,56,57,58,60,62,64,66,68,70,72,74,76,78,80,82,84,86,88,90,92,94,96,98,100,102,104,106,108,110,112,114,116,119,122,
    125,128,131,134,137,140,143,146,149,152,155,158,161,164,167,170,173,177,181,185,189,193,197,201,205,209,213,217,221,225,229,234,239,
    245,249,254,259,264,269,274,279,284
};
static const i8 NEAR[120 * 2] = { // x and y of the short distances
    0,1,1,0,1,1,-1,1,0,2,2,0,1,2,-1,2,2,1,-2,1,2,2,-2,2,0,3,3,0,1,3,-1,3,3,1,-3,1,2,3,-2,3,3,2,-3,2,0,4,4,0,1,4,-1,4,4,1,-4,1,3,3,-3,3,2,
    4,-2,4,4,2,-4,2,0,5,3,4,-3,4,4,3,-4,3,5,0,1,5,-1,5,5,1,-5,1,2,5,-2,5,5,2,-5,2,4,4,-4,4,3,5,-3,5,5,3,-5,3,0,6,6,0,1,6,-1,6,6,1,-6,1,2,
    6,-2,6,6,2,-6,2,4,5,-4,5,5,4,-5,4,3,6,-3,6,6,3,-6,3,0,7,7,0,1,7,-1,7,5,5,-5,5,7,1,-7,1,4,6,-4,6,6,4,-6,4,2,7,-2,7,7,2,-7,2,3,7,-3,7,7,
    3,-7,3,5,6,-5,6,6,5,-6,5,8,0,4,7,-4,7,7,4,-7,4,8,1,8,2,6,6,-6,6,8,3,5,7,-5,7,7,5,-7,5,8,4,6,7,-6,7,7,6,-7,6,8,5,7,7,-7,7,8,6,8,7
};

// ── VP8: the arithmetic decoder ─────────────────────────────────
typedef struct { const u8 *p, *end; u64 v; u32 range; int bits; bool dry; } Bool; // bits: how many are held below the top eight

static Bool bool_new(const u8 *p, size_t n) { return (Bool){.p = p, .end = p + n, .range = 255, .bits = -8}; }
static inline int flip(Bool *b, u32 prob) {
    if (b->bits < 0) {
        do {
            b->v <<= 8;
            if (b->p < b->end) b->v |= *b->p++;
            else if (b->bits < -8 + 1) b->dry = b->p != NULL;
            b->bits += 8;
        } while (b->bits < 40 && b->p < b->end);
    }
    u32 split = 1 + (((b->range - 1) * prob) >> 8);
    u64 big = (u64)split << b->bits;
    int bit = b->v >= big;
    if (bit) b->v -= big, b->range -= split;
    else b->range = split;
    int shift = __builtin_clz(b->range) - 24;
    b->range <<= shift;
    b->bits -= shift;
    return bit;
}
static int number(Bool *b, int n) { int v = 0; while (n--) v = v << 1 | flip(b, 128); return v; }
static int signed_number(Bool *b, int n) { int v = number(b, n); return flip(b, 128) ? -v : v; }
static int maybe(Bool *b, int n) { return flip(b, 128) ? signed_number(b, n) : 0; }

// ── VP8: a frame ────────────────────────────────────────────────
enum { M_DC, M_TM, M_V, M_H, M_SUB };
enum { S_DC, S_TM, S_VE, S_HE, S_RD, S_VR, S_LD, S_VL, S_HD, S_HU };
typedef struct { int y1[2], y2[2], uv[2]; } Steps; // for the mean and for the rest
typedef struct { u8 level, inner, limit, hev; } Edge;
typedef struct {
    Bool head, part[8];
    int w, h, mw, mh, parts;
    u8 *plane[3]; // with a border of one row above and 32 bytes to the left
    size_t stride[3];
    bool simple, skips, segmented, map, absolute, deltas;
    int level, sharp, seg_q[4], seg_level[4], ref_delta, sub_delta, skip_prob;
    u8 seg_prob[3], coef[4][8][3][11];
    Steps steps[4];
    Edge *edges;
    u8 *above_modes, left_modes[4];
    u8 *above_any, left_any[9]; // per block: were there coefficients? 4 luma, 2+2 chroma, 1 for the means
} Vp8;

static int step_of(int q, bool ac) { q = CLAMP(q, 0, 127); return ac ? AC_STEP[q] : DC_STEP[q]; }
static bool vp8_header(Vp8 *f, const u8 *p, size_t n) {
    if (n < 10 || p[0] & 1 || p[3] != 0x9D || p[4] != 1 || p[5] != 0x2A) return false;
    size_t first = le24(p) >> 5;
    f->w = (int)(le16(p + 6) & 0x3FFF);
    f->h = (int)(le16(p + 8) & 0x3FFF);
    if (!f->w || !f->h || (i64)f->w * f->h > MAX_PIXELS) return false;
    f->mw = (f->w + 15) / 16;
    f->mh = (f->h + 15) / 16;
    p += 10;
    n -= 10;
    first = MIN(first, n);
    Bool *b = &f->head;
    *b = bool_new(p, first);
    number(b, 2);
    f->segmented = number(b, 1);
    memset(f->seg_prob, 255, 3);
    if (f->segmented) {
        f->map = number(b, 1);
        if (number(b, 1)) {
            f->absolute = number(b, 1);
            for (int i = 0; i < 4; i++) f->seg_q[i] = maybe(b, 7);
            for (int i = 0; i < 4; i++) f->seg_level[i] = maybe(b, 6);
        }
        if (f->map) for (int i = 0; i < 3; i++) if (number(b, 1)) f->seg_prob[i] = (u8)number(b, 8);
    }
    f->simple = number(b, 1);
    f->level = number(b, 6);
    f->sharp = number(b, 3);
    f->deltas = number(b, 1);
    if (f->deltas && number(b, 1)) {
        int d[8];
        for (int i = 0; i < 8; i++) d[i] = maybe(b, 6);
        f->ref_delta = d[0];
        f->sub_delta = d[4];
    }
    f->parts = 1 << number(b, 2);
    size_t at = first + 3 * (size_t)(f->parts - 1);
    if (at > n) return false;
    for (int i = 0; i < f->parts; i++) {
        size_t size = i < f->parts - 1 ? le24(p + first + 3 * i) : n - at;
        size = MIN(size, n - at);
        f->part[i] = bool_new(p + at, size);
        at += size;
    }
    int q = number(b, 7), d[5];
    for (int i = 0; i < 5; i++) d[i] = maybe(b, 4);
    for (int i = 0; i < 4; i++) {
        int s = f->segmented ? f->seg_q[i] + (f->absolute ? 0 : q) : q;
        f->steps[i] = (Steps){{step_of(s + d[0], 0), step_of(s, 1)}, {step_of(s + d[1], 0) * 2, MAX(8, step_of(s + d[2], 1) * 155 / 100)},
                              {MIN(132, step_of(s + d[3], 0)), step_of(s + d[4], 1)}};
    }
    number(b, 1);
    for (int i = 0; i < COUNT(COEF_START); i++)
        f->coef[i / 264][i / 33 % 8][i / 11 % 3][i % 11] = flip(b, COEF_UPDATE[i]) ? (u8)number(b, 8) : COEF_START[i];
    f->skips = number(b, 1);
    f->skip_prob = f->skips ? number(b, 8) : 0;
    return true;
}

static int read_block(Bool *b, const u8 prob[8][3][11], int ctx, int from, const int step[2], i16 *out) { // returns the end
    static const u8 band[17] = {0,1,2,3,6,4,5,6,6,6,6,6,6,6,6,7,0}, zig[16] = {0,1,4,8,5,2,3,6,9,12,13,10,7,11,14,15};
    static const u8 more[4][12] = {{173,148,140}, {176,155,140,135}, {180,157,141,134,130}, {254,254,243,230,196,177,153,140,133,130,129}};
    const u8 *p = prob[band[from]][ctx];
    for (int i = from; i < 16; i++) {
        if (!flip(b, p[0])) return i;
        while (!flip(b, p[1])) {
            if (++i == 16) return 16;
            p = prob[band[i]][0];
        }
        int v = 1;
        if (flip(b, p[2])) {
            if (!flip(b, p[3])) v = flip(b, p[4]) ? 3 + flip(b, p[5]) : 2;
            else if (!flip(b, p[6])) {
                if (!flip(b, p[7])) v = 5 + flip(b, 159);
                else { v = 7 + 2 * flip(b, 165); v += flip(b, 145); }
            } else {
                int hi = flip(b, p[8]), cat = 2 * hi + flip(b, p[9 + hi]);
                v = 0;
                for (const u8 *m = more[cat]; *m; m++) v = v * 2 + flip(b, *m);
                v += 3 + (8 << cat);
            }
        }
        p = prob[band[i + 1]][v > 1 ? 2 : 1];
        out[zig[i]] = (i16)((flip(b, 128) ? -v : v) * step[i > 0]);
    }
    return 16;
}
static inline u8 clip(int v) { return (u8)CLAMP(v, 0, 255); }
static void add_block(const i16 *in, u8 *d, size_t st) {
#define M1(a) ((((a) * 20091) >> 16) + (a))
#define M2(a) (((a) * 35468) >> 16)
    int t[16];
    for (int i = 0; i < 4; i++) {
        int a = in[i] + in[8 + i], b = in[i] - in[8 + i], c = M2(in[4 + i]) - M1(in[12 + i]), e = M1(in[4 + i]) + M2(in[12 + i]);
        t[4 * i] = a + e; t[4 * i + 1] = b + c; t[4 * i + 2] = b - c; t[4 * i + 3] = a - e;
    }
    for (int i = 0; i < 4; i++, d += st) {
        int a = t[i] + 4 + t[8 + i], b = t[i] + 4 - t[8 + i], c = M2(t[4 + i]) - M1(t[12 + i]), e = M1(t[4 + i]) + M2(t[12 + i]);
        d[0] = clip(d[0] + ((a + e) >> 3)); d[1] = clip(d[1] + ((b + c) >> 3));
        d[2] = clip(d[2] + ((b - c) >> 3)); d[3] = clip(d[3] + ((a - e) >> 3));
    }
#undef M1
#undef M2
}
static void means(const i16 *in, i16 (*out)[16]) { // the second transform, over the means of the 16 blocks
    int t[16];
    for (int i = 0; i < 4; i++) {
        int a = in[i] + in[12 + i], b = in[4 + i] + in[8 + i], c = in[4 + i] - in[8 + i], d = in[i] - in[12 + i];
        t[i] = a + b; t[8 + i] = a - b; t[4 + i] = d + c; t[12 + i] = d - c;
    }
    for (int i = 0; i < 4; i++) {
        const int *q = t + 4 * i;
        int a = q[0] + 3 + q[3], b = q[1] + q[2], c = q[1] - q[2], d = q[0] + 3 - q[3];
        out[4 * i][0] = (i16)((a + b) >> 3); out[4 * i + 1][0] = (i16)((d + c) >> 3);
        out[4 * i + 2][0] = (i16)((a - b) >> 3); out[4 * i + 3][0] = (i16)((d - c) >> 3);
    }
}
static void predict(u8 *d, size_t st, int size, int mode, bool top, bool left) {
    const u8 *a = d - st;
    int sum = 0, n = 0, dc = 128;
    if (mode == M_DC) {
        if (top) for (int i = 0; i < size; i++) sum += a[i];
        if (left) for (int i = 0; i < size; i++) sum += (d + (size_t)i * st)[-1];
        n = (top + left) * size;
        if (n) dc = (sum + n / 2) / n;
    }
    for (int y = 0; y < size; y++, d += st) {
        if (mode == M_DC) memset(d, dc, (size_t)size);
        else if (mode == M_V) memcpy(d, a, (size_t)size);
        else if (mode == M_H) memset(d, d[-1], (size_t)size);
        else for (int x = 0, k = d[-1] - a[-1]; x < size; x++) d[x] = clip(a[x] + k);
    }
}
static void predict_sub(u8 *d, size_t st, int mode, const u8 *right) {
    // The edge as one line: up the left side, the corner, and along the top
    u8 edge[13], *e = edge + 4;
    for (int i = 0; i < 4; i++) edge[3 - i] = (d + (size_t)i * st)[-1], e[1 + i] = d[(ptrdiff_t)i - (ptrdiff_t)st], e[5 + i] = right[i];
    e[0] = d[-(ptrdiff_t)st - 1];
#define A2(i) ((e[i] + e[(i) + 1] + 1) >> 1)
#define A3(i) ((e[(i) - 1] + 2 * e[i] + e[(i) + 1] + 2) >> 2)
#define AT(x, y) d[(size_t)(y) * st + (x)]
    for (int y = 0; y < 4; y++) for (int x = 0; x < 4; x++) {
        int v = 0, k;
        switch (mode) {
        case S_DC: v = (e[1] + e[2] + e[3] + e[4] + e[-1] + e[-2] + e[-3] + e[-4] + 4) >> 3; break;
        case S_TM: v = clip(e[1 + x] + e[-1 - y] - e[0]); break;
        case S_VE: v = A3(1 + x); break;
        case S_HE: v = y < 3 ? A3(-1 - y) : (e[-3] + 3 * e[-4] + 2) >> 2; break;
        case S_RD: v = A3(x - y); break;
        case S_LD: v = x + y < 6 ? A3(2 + x + y) : (e[7] + 3 * e[8] + 2) >> 2; break;
        case S_VR: k = 2 * x - y; v = k < -1 ? A3(k + 1) : k & 1 ? A3((k + 1) / 2) : A2(k / 2); break;
        case S_HD: k = 2 * y - x; v = k < -1 ? A3(-k - 1) : k & 1 ? A3(-(k + 1) / 2) : A2(-1 - k / 2); break;
        case S_VL: k = x + y / 2; v = x == 3 && y >= 2 ? A3(4 + y) : y & 1 ? A3(2 + k) : A2(1 + k); break;
        case S_HU: k = 2 * y + x; v = k > 5 ? e[-4] : k == 5 ? (e[-3] + 3 * e[-4] + 2) >> 2 : k & 1 ? A3(-2 - k / 2) : A2(-2 - k / 2); break;
        }
        AT(x, y) = (u8)v;
    }
#undef A2
#undef A3
#undef AT
}
static int sub_mode(Bool *b, const u8 *p) {
    if (!flip(b, p[0])) return S_DC;
    if (!flip(b, p[1])) return S_TM;
    if (!flip(b, p[2])) return S_VE;
    if (!flip(b, p[3])) return !flip(b, p[4]) ? S_HE : !flip(b, p[5]) ? S_RD : S_VR;
    if (!flip(b, p[6])) return S_LD;
    if (!flip(b, p[7])) return S_VL;
    return !flip(b, p[8]) ? S_HD : S_HU;
}
static void macroblock(Vp8 *f, int mx, int my) {
    work(5000);
    Bool *b = &f->head, *t = &f->part[my & (f->parts - 1)];
    int seg = f->map ? flip(b, f->seg_prob[0]) ? 2 + flip(b, f->seg_prob[2]) : flip(b, f->seg_prob[1]) : 0;
    bool skip = f->skips && flip(b, (u32)f->skip_prob);
    u8 *above = f->above_modes + 4 * mx, *left = f->left_modes, sub[16] = {0};
    int mode = M_SUB, color;
    if (flip(b, 145)) mode = flip(b, 156) ? flip(b, 128) ? M_TM : M_H : flip(b, 163) ? M_V : M_DC;
    if (mode == M_SUB) for (int i = 0; i < 16; i++) above[i % 4] = left[i / 4] = sub[i] = (u8)sub_mode(b, SUB_PROB + 9 * (10 * above[i % 4] + left[i / 4]));
    else memset(above, mode, 4), memset(left, mode, 4); // the whole-block modes have the same numbers as their small ones
    color = !flip(b, 142) ? M_DC : !flip(b, 114) ? M_V : flip(b, 183) ? M_TM : M_H;

    i16 c[25][16] = {0};
    u8 *up = f->above_any + 9 * mx, *side = f->left_any;
    int ends[24] = {0}, any = 0;
    const Steps *s = &f->steps[seg];
    if (!skip) {
        int type = 3, from = 0;
        if (mode != M_SUB) {
            int end = read_block(t, f->coef[1], up[8] + side[8], 0, s->y2, c[24]);
            up[8] = side[8] = end > 0;
            if (end) means(c[24], c);
            type = 0;
            from = 1;
        }
        for (int i = 0; i < 16; i++) {
            ends[i] = read_block(t, f->coef[type], up[i % 4] + side[i / 4], from, s->y1, c[i]);
            up[i % 4] = side[i / 4] = ends[i] > from;
            any |= ends[i] > from;
            if (mode != M_SUB && c[i][0]) ends[i] = MAX(ends[i], 1);
        }
        any |= mode != M_SUB && up[8];
        for (int i = 16; i < 24; i++) {
            int k = 4 + (i - 16) / 4 * 2;
            u8 *u = &up[k + i % 2], *l = &side[k + i / 2 % 2];
            ends[i] = read_block(t, f->coef[2], *u + *l, 0, s->uv, c[i]);
            *u = *l = ends[i] > 0;
            any |= ends[i];
        }
    } else {
        memset(up, 0, 8);
        memset(side, 0, 8);
        if (mode != M_SUB) up[8] = side[8] = 0;
    }

    size_t st = f->stride[0];
    u8 *y = f->plane[0] + (size_t)my * 16 * st + (size_t)mx * 16;
    if (mode == M_SUB) {
        u8 beyond[4]; // the four pixels right of the row above; every row of blocks uses the same
        if (my && mx == f->mw - 1) memset(beyond, y[15 - (ptrdiff_t)st], 4);
        else memcpy(beyond, y + 16 - st, 4);
        for (int i = 0; i < 16; i++) {
            u8 *d = y + (size_t)(i / 4 * 4) * st + (size_t)(i % 4 * 4);
            predict_sub(d, st, sub[i], i % 4 == 3 ? beyond : d + 4 - st);
            if (ends[i]) add_block(c[i], d, st);
        }
    } else {
        predict(y, st, 16, mode, my > 0, mx > 0);
        for (int i = 0; i < 16; i++) if (ends[i]) add_block(c[i], y + (size_t)(i / 4 * 4) * st + (size_t)(i % 4 * 4), st);
    }
    for (int k = 0; k < 2; k++) {
        st = f->stride[1 + k];
        u8 *d = f->plane[1 + k] + (size_t)my * 8 * st + (size_t)mx * 8;
        predict(d, st, 8, color, my > 0, mx > 0);
        for (int i = 0; i < 4; i++) if (ends[16 + 4 * k + i]) add_block(c[16 + 4 * k + i], d + (size_t)(i / 2 * 4) * st + (size_t)(i % 2 * 4), st);
    }

    int level = f->segmented ? f->seg_level[seg] + (f->absolute ? 0 : f->level) : f->level;
    if (f->deltas) level += f->ref_delta + (mode == M_SUB ? f->sub_delta : 0);
    level = CLAMP(level, 0, 63);
    int limit = level;
    if (f->sharp) limit = MIN(level >> (f->sharp > 4 ? 2 : 1), 9 - f->sharp);
    f->edges[my * f->mw + mx] = (Edge){(u8)level, any || mode == M_SUB, (u8)MAX(limit, 1), level >= 40 ? 2 : level >= 15 ? 1 : 0};
}

// ── VP8: smoothing the block edges ──────────────────────────────
static inline int sc(int v) { return CLAMP(v, -128, 127); }
static inline void adjust(u8 *p, ptrdiff_t s, bool outer, bool spread) {
    int p1 = p[-2 * s] - 128, p0 = p[-s] - 128, q0 = p[0] - 128, q1 = p[s] - 128;
    int a = sc((outer ? sc(p1 - q1) : 0) + 3 * (q0 - p0)), b = sc(a + 3) >> 3;
    a = sc(a + 4) >> 3;
    p[0] = (u8)(sc(q0 - a) + 128);
    p[-s] = (u8)(sc(p0 + b) + 128);
    if (!spread) return;
    a = (a + 1) >> 1;
    p[s] = (u8)(sc(q1 - a) + 128);
    p[-2 * s] = (u8)(sc(p1 + a) + 128);
}
// s steps across the edge, along steps down it
static void edge_simple(u8 *p, ptrdiff_t s, ptrdiff_t along, int n, int limit) {
    for (; n--; p += along)
        if (abs(p[-s] - p[0]) * 2 + abs(p[-2 * s] - p[s]) / 2 <= limit) adjust(p, s, true, false);
}
static void edge_normal(u8 *p, ptrdiff_t s, ptrdiff_t along, int n, int limit, const Edge *e, bool block) {
    for (; n--; p += along) {
        int p3 = p[-4 * s], p2 = p[-3 * s], p1 = p[-2 * s], p0 = p[-s], q0 = p[0], q1 = p[s], q2 = p[2 * s], q3 = p[3 * s], in = e->limit;
        if (abs(p0 - q0) * 2 + abs(p1 - q1) / 2 > limit || abs(p3 - p2) > in || abs(p2 - p1) > in || abs(p1 - p0) > in ||
            abs(q3 - q2) > in || abs(q2 - q1) > in || abs(q1 - q0) > in) continue;
        bool hev = abs(p1 - p0) > e->hev || abs(q1 - q0) > e->hev;
        if (hev) adjust(p, s, true, false);
        else if (!block) adjust(p, s, false, true);
        else {
            int w = sc(sc(p1 - q1) + 3 * (q0 - p0));
            for (int i = 0; i < 3; i++) {
                int a = (9 * (3 - i) * w + 63) >> 7;
                p[i * s] = (u8)(sc(p[i * s] - 128 - a) + 128);
                p[-(i + 1) * s] = (u8)(sc(p[-(i + 1) * s] - 128 + a) + 128);
            }
        }
    }
}
static void smooth(Vp8 *f, int mx, int my) {
    const Edge *e = &f->edges[my * f->mw + mx];
    if (!e->level) return;
    int small = 2 * e->level + e->limit, big = small + 4;
    for (int k = 0; k < (f->simple ? 1 : 3); k++) {
        int size = k ? 8 : 16;
        ptrdiff_t st = (ptrdiff_t)f->stride[k];
        u8 *p = f->plane[k] + my * size * st + mx * size;
        for (int dir = 0; dir < 2; dir++) {
            ptrdiff_t across = dir ? st : 1, along = dir ? 1 : st;
            if (dir ? my : mx) {
                if (f->simple) edge_simple(p, across, along, size, big);
                else edge_normal(p, across, along, size, big, e, true);
            }
            if (e->inner) for (int i = 4; i < size; i += 4) {
                if (f->simple) edge_simple(p + i * across, across, along, size, small);
                else edge_normal(p + i * across, across, along, size, small, e, false);
            }
        }
    }
}

// ── VP8: colours ────────────────────────────────────────────────
static inline u8 clip6(int v) { return v < 0 ? 0 : v > 16383 ? 255 : (u8)(v >> 6); }
static inline u32 yuv(int y, int u, int v) {
    int l = y * 19077 >> 8;
    return 0xFF000000u | (u32)clip6(l + (v * 26149 >> 8) - 14234) << 16 | (u32)clip6(l - (u * 6419 >> 8) - (v * 13320 >> 8) + 8708) << 8 |
           clip6(l + (u * 33050 >> 8) - 17685);
}
static void chroma_row(const u8 *near, const u8 *far, int n, u8 *out) { // twice as wide, a quarter of the way to the far row
    int l = near[0], fl = far[0];
    out[0] = (u8)((3 * l + fl + 2) >> 2);
    for (int x = 1; x < n; x++) {
        int c = near[x], fc = far[x], sum = l + c + fl + fc + 8;
        out[2 * x - 1] = (u8)((((sum + 2 * (c + fl)) >> 3) + l) >> 1);
        out[2 * x] = (u8)((((sum + 2 * (l + fc)) >> 3) + c) >> 1);
        l = c;
        fl = fc;
    }
    out[2 * n - 1] = (u8)((3 * l + fl + 2) >> 2);
}
static Image *vp8_decode(const u8 *p, size_t n, int most_w, int most_h) {
    Vp8 *f = xcalloc(1, sizeof *f);
    Image *im = NULL;
    u8 *mem[3] = {0};
    if (!vp8_header(f, p, n) || f->w > most_w || f->h > most_h) { free(f); return NULL; }
    work_for_pixels((i64)f->w * f->h);
    for (int k = 0; k < 3; k++) {
        size_t size = k ? 8 : 16, rows = size * (size_t)f->mh;
        f->stride[k] = size * (size_t)f->mw + 64;
        mem[k] = xcalloc(f->stride[k], rows + 1);
        f->plane[k] = mem[k] + f->stride[k] + 32;
        memset(mem[k], 127, f->stride[k]);
        for (size_t y = 1; y <= rows; y++) mem[k][y * f->stride[k] + 31] = 129; // left of each row
    }
    f->edges = xcalloc((size_t)f->mw * (size_t)f->mh, sizeof *f->edges);
    f->above_modes = xcalloc((size_t)f->mw, 4);
    f->above_any = xcalloc((size_t)f->mw, 9);
    int rows = 0;
    for (; rows < f->mh; rows++) {
        memset(f->left_modes, 0, 4);
        memset(f->left_any, 0, 9);
        Bool *t = &f->part[rows & (f->parts - 1)];
        if (f->head.dry || t->dry || !work(100)) break; // cut off: the rest stays empty
        for (int x = 0; x < f->mw; x++) macroblock(f, x, rows);
    }
    if (rows) {
        if (f->level || f->segmented) for (int y = 0; y < rows && !work_cancelled(); y++) for (int x = 0; x < f->mw; x++) smooth(f, x, y);
        im = image_new(f->w, f->h);
        int cw = (f->w + 1) / 2, ch = (MIN(f->h, rows * 16) + 1) / 2;
        u8 *u = xmalloc(4 * (size_t)cw), *v = u + 2 * cw;
        for (int y = 0; y < MIN(f->h, rows * 16) && !work_cancelled(); y++) {
            int near = y / 2, far = CLAMP(y & 1 ? near + 1 : near - 1, 0, ch - 1);
            chroma_row(f->plane[1] + (size_t)near * f->stride[1], f->plane[1] + (size_t)far * f->stride[1], cw, u);
            chroma_row(f->plane[2] + (size_t)near * f->stride[2], f->plane[2] + (size_t)far * f->stride[2], cw, v);
            const u8 *l = f->plane[0] + (size_t)y * f->stride[0];
            u32 *d = im->px + (size_t)y * (size_t)f->w;
            for (int x = 0; x < f->w; x++) d[x] = yuv(l[x], u[x], v[x]);
        }
        free(u);
    }
    for (int k = 0; k < 3; k++) free(mem[k]);
    free(f->edges);
    free(f->above_modes);
    free(f->above_any);
    free(f);
    return im;
}

// ── VP8L: bits and codes ────────────────────────────────────────
typedef struct { const u8 *p; size_t n, at; u64 v; int nb; bool dry; } Bits;
typedef struct { u32 at; u8 bits; } Code;   // a table in the pool, looked up with that many bits
typedef struct { Code c[5]; } Group;        // green and lengths, red, blue, alpha, distance
typedef struct { Bits b; u32 *pool; u32 pool_n, pool_cap; int depth; } Vl;

static inline void more_bits(Bits *b) {
    while (b->nb <= 56 && b->at < b->n) { b->v |= (u64)b->p[b->at++] << b->nb; b->nb += 8; }
}
static u32 take(Bits *b, int n) {
    if (b->nb < n) more_bits(b);
    if (b->nb < n) { b->dry = true; b->nb = 0; b->v = 0; return 0; }
    u32 v = (u32)(b->v & ((1ull << n) - 1));
    b->v >>= n;
    b->nb -= n;
    return v;
}
// A table entry: symbol << 8 | length, or for longer codes: place of the second table << 8 | its bits << 4 | 15 | 128
enum { ROOT = 8, SECOND = 0x80 };
static bool build(Vl *d, const u8 *len, int n, Code *out) {
    int count[16] = {0}, used = 0, only = 0, top = 0;
    for (int i = 0; i < n; i++) if (len[i]) count[len[i]]++, used++, only = i, top = MAX(top, len[i]);
    if (!used || !work(200 + 2 * n)) return false;
    int root = used == 1 ? 0 : MIN(top, ROOT);
    // Room for the first table and, at worst, all second tables
    u32 need = (1u << root) + (top > ROOT && used > 1 ? (u32)used << (top - ROOT) : 0), limit = 32u << 20;
    if (used > 1) {
        int left = 1;
        for (int i = 1; i < 16; i++) if ((left = left * 2 - count[i]) < 0) return false;
        if (left) return false;
    }
    if (!work(need)) return false;
    if (d->pool_n + need > d->pool_cap) {
        if (d->pool_n + need > limit) return false;
        d->pool_cap = MAX(d->pool_cap * 2, d->pool_n + need + 4096);
        d->pool = xrealloc(d->pool, d->pool_cap * sizeof *d->pool);
    }
    u32 *t = d->pool + d->pool_n, end = 1u << root, code = 0;
    *out = (Code){d->pool_n, (u8)root};
    if (used == 1) { t[0] = (u32)only << 8; d->pool_n++; return true; }
    memset(t, 0, sizeof *t << root);
    for (int l = 1; l <= top; l++, code <<= 1)
        for (int s = 0; s < n && count[l]; s++) {
            if (len[s] != l) continue;
            u32 r = 0;
            for (int i = 0; i < l; i++) r |= (code >> i & 1) << (l - 1 - i);
            code++;
            if (l <= root) { for (u32 i = r; i < 1u << root; i += 1u << l) t[i] = (u32)s << 8 | (u32)l; continue; }
            u32 *e = &t[r & ((1u << root) - 1)], sub = (u32)(top - root);
            if (!*e) { *e = end << 8 | SECOND | sub; end += 1u << sub; }
            for (u32 i = r >> root; i < 1u << sub; i += 1u << (l - root)) t[(*e >> 8) + i] = (u32)s << 8 | (u32)(l - root);
        }
    d->pool_n += end;
    return true;
}
static inline int symbol(Vl *d, Code c) { // needs 15 bits, or the end of the data
    const u32 *t = d->pool + c.at;
    u32 e = t[d->b.v & ((1u << c.bits) - 1)];
    if (e & SECOND) {
        d->b.v >>= ROOT;
        d->b.nb -= ROOT;
        e = t[(e >> 8) + (d->b.v & ((1u << (e & 15)) - 1))];
    }
    d->b.v >>= e & 15;
    d->b.nb -= (int)(e & 15);
    if (d->b.nb < 0) { d->b.dry = true; d->b.nb = 0; d->b.v = 0; }
    return (int)(e >> 8);
}
static bool read_code(Vl *d, int n, Code *out) {
    static const u8 order[19] = {17,18,0,1,2,3,4,5,16,6,7,8,9,10,11,12,13,14,15};
    Bits *b = &d->b;
    u8 len[280 + 2048] = {0};
    if (take(b, 1)) { // one or two symbols, spelled out
        int two = (int)take(b, 1), s = (int)take(b, take(b, 1) ? 8 : 1);
        if (s >= n) return false;
        len[s] = 1;
        if (two) { if ((s = (int)take(b, 8)) >= n) return false; len[s] = 1; }
        return !b->dry && build(d, len, n, out);
    }
    u8 cl[19] = {0};
    int count = 4 + (int)take(b, 4);
    for (int i = 0; i < count; i++) cl[order[i]] = (u8)take(b, 3);
    int most = n;
    if (take(b, 1)) most = 2 + (int)take(b, 2 + 2 * (int)take(b, 3));
    Code c;
    u32 mark = d->pool_n;
    if (!build(d, cl, 19, &c)) return false;
    int prev = 8;
    for (int i = 0; i < n && most-- > 0;) {
        more_bits(b);
        int s = symbol(d, c);
        if (b->dry) return false;
        if (s < 16) { len[i++] = (u8)s; if (s) prev = s; continue; }
        int rep = s == 16 ? 3 + (int)take(b, 2) : s == 17 ? 3 + (int)take(b, 3) : 11 + (int)take(b, 7);
        if (i + rep > n) return false;
        memset(len + i, s == 16 ? prev : 0, (size_t)rep);
        i += rep;
    }
    d->pool_n = mark;
    return build(d, len, n, out);
}

// ── VP8L: pixels ────────────────────────────────────────────────
static u32 distance_or_length(Bits *b, int s) {
    if (s < 4) return (u32)s + 1;
    int extra = (s - 2) >> 1;
    return ((2u + ((u32)s & 1)) << extra) + take(b, extra) + 1;
}
// Reads one entropy-coded image of w by h. The outermost one may use several groups of codes.
static bool read_pixels(Vl *d, int w, int h, bool outer, u32 *out) {
    Bits *b = &d->b;
    int cache_bits = take(b, 1) ? (int)take(b, 4) : 0, block = 0, groups = 1, gw = 0;
    if (cache_bits > 11 || !work((i64)w * h / 2 + 200)) return false; // for clearing the memory
    u32 *cache = cache_bits ? xcalloc(1u << cache_bits, 4) : NULL, *which = NULL, mark = d->pool_n;
    Group *g = NULL;
    bool ok = false;
    if (outer && take(b, 1)) {
        block = 2 + (int)take(b, 3);
        gw = (w + (1 << block) - 1) >> block;
        int gh = (h + (1 << block) - 1) >> block;
        which = xcalloc((size_t)gw * (size_t)gh, 4);
        if (!read_pixels(d, gw, gh, false, which)) goto out;
        for (int i = 0; i < gw * gh; i++) { which[i] = which[i] >> 8 & 0xFFFF; groups = MAX(groups, (int)which[i] + 1); }
    }
    g = xcalloc((size_t)groups, sizeof *g);
    for (int i = 0; i < groups; i++) for (int k = 0; k < 5; k++)
        if (!read_code(d, k == 0 ? 280 + (cache_bits ? 1 << cache_bits : 0) : k == 4 ? 40 : 256, &g[i].c[k])) goto out;
    size_t total = (size_t)w * (size_t)h, cached = 0;
    int x = 0, y = 0;
    const Group *q = g;
    ok = true;
    for (size_t i = 0; i < total;) {
        if (which && !(x & ((1 << block) - 1))) q = &g[which[(size_t)(y >> block) * (size_t)gw + (size_t)(x >> block)]];
        more_bits(b);
        int s = symbol(d, q->c[0]);
        if (s < 256 && !(q->c[0].bits | q->c[1].bits | q->c[2].bits | q->c[3].bits)) { // one colour as far as this group goes
            u32 c = d->pool[q->c[3].at] >> 8 << 24 | d->pool[q->c[1].at] >> 8 << 16 | (u32)s << 8 | d->pool[q->c[2].at] >> 8;
            size_t run = which ? (size_t)MIN((1 << block) - (x & ((1 << block) - 1)), w - x) : total - i;
            for (size_t k = 0; k < run; k++) out[i++] = c;
            work((i64)run);
            if (which && (x += (int)run) >= w) x = 0, y++;
        } else if (s < 256) {
            int r = symbol(d, q->c[1]);
            more_bits(b);
            int bl = symbol(d, q->c[2]), a = symbol(d, q->c[3]);
            out[i++] = (u32)a << 24 | (u32)r << 16 | (u32)s << 8 | (u32)bl;
            if (++x == w) x = 0, y++;
        } else if (s < 280) {
            size_t len = distance_or_length(b, s - 256);
            more_bits(b);
            size_t dist = distance_or_length(b, symbol(d, q->c[4]));
            if (dist > 120) dist -= 120;
            else {
                i64 near = (i64)NEAR[2 * dist - 1] * w + NEAR[2 * dist - 2];
                dist = near < 1 ? 1 : (size_t)near;
            }
            if (b->dry || dist > i) break;
            len = MIN(len, total - i);
            work((i64)len);
            for (size_t k = 0; k < len; k++, i++) out[i] = out[i - dist];
            x += (int)(len % (size_t)w);
            y += (int)(len / (size_t)w);
            if (x >= w) x -= w, y++;
            if (which && y < h) q = &g[which[(size_t)(y >> block) * (size_t)gw + (size_t)(x >> block)]];
        } else {
            for (; cached < i; cached++) cache[out[cached] * 0x1E35A7BDu >> (32 - cache_bits)] = out[cached];
            out[i++] = cache[s - 280];
            if (++x == w) x = 0, y++;
        }
        if (b->dry || !work(18)) { ok = outer; break; } // the outer picture shows as much as there is
    }
    if (b->dry && !outer) ok = false;
out:
    free(cache);
    free(which);
    free(g);
    d->pool_n = mark;
    return ok;
}

// ── VP8L: undoing the transforms ────────────────────────────────
static inline u32 add_px(u32 a, u32 b) { return (((a & 0xFF00FF00u) + (b & 0xFF00FF00u)) & 0xFF00FF00u) | (((a & 0x00FF00FFu) + (b & 0x00FF00FFu)) & 0x00FF00FFu); }
static inline u32 avg_px(u32 a, u32 b) { return (((a ^ b) & 0xFEFEFEFEu) >> 1) + (a & b); }
static inline int ch(u32 c, int k) { return (int)(c >> (8 * k) & 255); }
static u32 select_px(u32 l, u32 t, u32 tl) {
    int d = 0;
    for (int k = 0; k < 4; k++) d += abs(ch(t, k) - ch(tl, k)) - abs(ch(l, k) - ch(tl, k));
    return d < 0 ? l : t; // how far the guess l + t - tl is from each
}
static u32 clamp_add(u32 a, u32 b, u32 c, bool half) {
    u32 o = 0;
    for (int k = 0; k < 4; k++) {
        int v = half ? ch(a, k) + (ch(a, k) - ch(b, k)) / 2 : ch(a, k) + ch(b, k) - ch(c, k);
        o |= (u32)clip(v) << (8 * k);
    }
    return o;
}
static u32 guess(int mode, u32 l, const u32 *t) { // t points at the pixel above
    switch (mode) {
    case 0: case 14: case 15: return 0xFF000000u;
    case 1: return l;
    case 2: return t[0];
    case 3: return t[1];
    case 4: return t[-1];
    case 5: return avg_px(avg_px(l, t[1]), t[0]);
    case 6: return avg_px(l, t[-1]);
    case 7: return avg_px(l, t[0]);
    case 8: return avg_px(t[-1], t[0]);
    case 9: return avg_px(t[0], t[1]);
    case 10: return avg_px(avg_px(l, t[-1]), avg_px(t[0], t[1]));
    case 11: return select_px(l, t[0], t[-1]);
    case 12: return clamp_add(l, t[0], t[-1], false);
    default: return clamp_add(avg_px(l, t[0]), t[-1], 0, true);
    }
}
typedef struct { int kind, bits, w; u32 *data; } Transform;
static void undo(const Transform *t, u32 *px, int h) {
    int w = t->w, tw = (w + (1 << t->bits) - 1) >> t->bits;
    if (t->kind == 0) {
        for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
            u32 *p = px + (size_t)y * (size_t)w + x;
            u32 g = !y ? x ? p[-1] : 0xFF000000u : !x ? p[-w] : guess((int)(t->data[(y >> t->bits) * tw + (x >> t->bits)] >> 8 & 15), p[-1], p - w);
            *p = add_px(*p, g);
        }
    } else if (t->kind == 1) {
        for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
            u32 *p = px + (size_t)y * (size_t)w + x, m = t->data[(y >> t->bits) * tw + (x >> t->bits)];
            i8 g = (i8)(*p >> 8), g2r = (i8)m, g2b = (i8)(m >> 8), r2b = (i8)(m >> 16);
            u32 r = ((*p >> 16) + (u32)(g2r * g >> 5)) & 255;
            u32 b = (*p + (u32)(g2b * g >> 5) + (u32)(r2b * (i8)r >> 5)) & 255;
            *p = (*p & 0xFF00FF00u) | r << 16 | b;
        }
    } else if (t->kind == 2) {
        for (size_t i = 0; i < (size_t)w * (size_t)h; i++) { u32 g = px[i] >> 8 & 255; px[i] = add_px(px[i], g << 16 | g); }
    } else { // a palette; small ones have several pixels packed into one
        int per = 1 << t->bits, size = 8 >> t->bits;
        for (int y = h - 1; y >= 0; y--) { // from the end, as the rows grow in place
            const u32 *s = px + (size_t)y * (size_t)tw;
            u32 *d = px + (size_t)y * (size_t)w;
            for (int x = w - 1; x >= 0; x--) d[x] = t->data[s[x >> t->bits] >> 8 >> (x % per * size) & ((1u << size) - 1)];
        }
    }
}
static bool vp8l_pixels(const u8 *p, size_t n, int w, int h, u32 *px) { // straight ARGB; px holds zeros
    Vl d = {.b = {.p = p, .n = n}};
    Transform t[4];
    int tn = 0, seen = 0, cur = w;
    bool ok = true;
    while (ok && take(&d.b, 1)) {
        int kind = (int)take(&d.b, 2);
        if (seen >> kind & 1 || d.b.dry) { ok = false; break; }
        seen |= 1 << kind;
        t[tn] = (Transform){.kind = kind, .w = cur};
        if (kind == 3) {
            int colors = 1 + (int)take(&d.b, 8);
            u32 *pal = t[tn].data = xcalloc(256, 4);
            t[tn].bits = colors <= 2 ? 3 : colors <= 4 ? 2 : colors <= 16 ? 1 : 0;
            ok = read_pixels(&d, colors, 1, false, pal);
            for (int i = 1; i < colors; i++) pal[i] = add_px(pal[i], pal[i - 1]);
            cur = (cur + (1 << t[tn].bits) - 1) >> t[tn].bits;
        } else if (kind != 2) {
            int bits = t[tn].bits = 2 + (int)take(&d.b, 3), tw = (cur + (1 << bits) - 1) >> bits, th = (h + (1 << bits) - 1) >> bits;
            t[tn].data = xcalloc((size_t)tw * (size_t)th, 4);
            ok = read_pixels(&d, tw, th, false, t[tn].data);
        }
        tn++;
    }
    if (ok) ok = read_pixels(&d, cur, h, true, px);
    while (tn--) {
        if (ok) { undo(&t[tn], px, h); work(4 * (i64)w * h); }
        free(t[tn].data);
    }
    free(d.pool);
    return ok;
}
static Image *vp8l_decode(const u8 *p, size_t n, int most_w, int most_h) {
    if (n < 5 || p[0] != 0x2F) return NULL;
    u32 v = le32(p + 1);
    int w = (int)(v & 0x3FFF) + 1, h = (int)(v >> 14 & 0x3FFF) + 1;
    if (v >> 29 || (i64)w * h > MAX_PIXELS || w > most_w || h > most_h) return NULL;
    work_for_pixels((i64)w * h);
    Image *im = image_new(w, h);
    if (!vp8l_pixels(p + 5, n - 5, w, h, im->px)) { image_free(im); return NULL; }
    bool alpha = v >> 28 & 1;
    work(5 * (i64)w * h);
    for (size_t i = 0; i < (size_t)w * (size_t)h; i++) {
        u32 c = im->px[i];
        im->px[i] = premul(c >> 16 & 255, c >> 8 & 255, c & 255, alpha ? c >> 24 : 255);
    }
    return im;
}

// ── Alpha, and the container ────────────────────────────────────
static void apply_alpha(Image *im, const u8 *p, size_t n) {
    if (n < 2) return;
    int method = p[0] & 3, filter = p[0] >> 2 & 3, w = im->w, h = im->h;
    size_t area = (size_t)w * (size_t)h;
    if (!work(4 * (i64)area)) return;
    u8 *a = xcalloc(area, 1);
    if (method == 0) memcpy(a, p + 1, MIN(area, n - 1));
    else if (method == 1) {
        u32 *px = xcalloc(area, 4);
        bool ok = vp8l_pixels(p + 1, n - 1, w, h, px);
        for (size_t i = 0; ok && i < area; i++) a[i] = (u8)(px[i] >> 8);
        free(px);
        if (!ok) { free(a); return; }
    } else { free(a); return; }
    if (filter) for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
        u8 *q = a + (size_t)y * (size_t)w + x;
        int g = !y ? x ? q[-1] : 0 : !x ? q[-w] : filter == 1 ? q[-1] : filter == 2 ? q[-w] : clip(q[-1] + q[-w] - q[-w - 1]);
        *q = (u8)(*q + g);
    }
    for (size_t i = 0; i < area; i++) {
        u32 c = im->px[i];
        if (c >> 24) im->px[i] = premul(c >> 16 & 255, c >> 8 & 255, c & 255, a[i]);
    }
    free(a);
}
typedef struct { const u8 *p; size_t n, at; } Chunks;
static bool next_chunk(Chunks *c, const u8 **tag, const u8 **p, size_t *n) {
    if (c->n - c->at < 8) return false;
    *tag = c->p + c->at;
    *p = *tag + 8;
    *n = MIN((size_t)le32(*tag + 4), c->n - c->at - 8);
    c->at = MIN(c->n, c->at + 8 + *n + (*n & 1));
    return true;
}
static Image *still(const u8 *p, size_t n, int most_w, int most_h) { // the picture made of the chunks in p, if it is no larger
    Chunks c = {.p = p, .n = n};
    const u8 *tag, *d, *alpha = NULL;
    size_t dn, an = 0;
    while (next_chunk(&c, &tag, &d, &dn)) {
        if (!memcmp(tag, "ALPH", 4)) alpha = d, an = dn;
        else if (!memcmp(tag, "VP8L", 4)) return vp8l_decode(d, dn, most_w, most_h);
        else if (!memcmp(tag, "VP8 ", 4)) {
            Image *im = vp8_decode(d, dn, most_w, most_h);
            if (im && alpha) apply_alpha(im, alpha, an);
            return im;
        }
    }
    return NULL;
}
static Image *animation(const u8 *p, size_t n, int w, int h) {
    Image *im = image_new(w, h);
    if (!im) return NULL;
    size_t area = (size_t)w * (size_t)h;
    u32 *canvas = xcalloc(area, 4);
    Vec(int) delays = {0};
    Chunks c = {.p = p, .n = n};
    const u8 *tag, *d;
    size_t dn;
    while (next_chunk(&c, &tag, &d, &dn)) {
        if (memcmp(tag, "ANMF", 4) || dn < 16) continue;
        if ((i64)area * (delays.n + 1) > MAX_PIXELS || !work(3 * (i64)area + 500)) break;
        work_for_pixels((i64)area);
        int fx = (int)le24(d) * 2, fy = (int)le24(d + 3) * 2, wait = (int)le24(d + 12), flags = d[15];
        if (fx >= w || fy >= h) continue;
        Image *f = still(d + 16, dn - 16, w - fx, h - fy); // frames lie inside of the picture: otherwise a few bytes ask for millions of pixels nobody sees
        if (!f) continue;
        for (int y = 0; y < f->h && fy + y < h; y++) for (int x = 0; x < f->w && fx + x < w; x++) {
            u32 *q = canvas + (size_t)(fy + y) * (size_t)w + (size_t)(fx + x), s = f->px[(size_t)y * (size_t)f->w + (size_t)x], ia = 255 - (s >> 24);
            if (flags & 2 || !ia) { *q = s; continue; }
            u32 rb = (*q & 0xFF00FF) * ia + 0x800080, ag = (*q >> 8 & 0xFF00FF) * ia + 0x800080;
            rb = (rb + (rb >> 8 & 0xFF00FF)) >> 8 & 0xFF00FF;
            ag = (ag + (ag >> 8 & 0xFF00FF)) & 0xFF00FF00u;
            *q = s + (rb | ag);
        }
        im->px = xrealloc(im->px, area * 4 * (size_t)(delays.n + 1));
        memcpy(im->px + area * (size_t)delays.n, canvas, area * 4);
        vec_push(&delays, wait < 20 ? 100 : wait);
        if (flags & 1) for (int y = fy; y < MIN(h, fy + f->h); y++) for (int x = fx; x < MIN(w, fx + f->w); x++) canvas[(size_t)y * (size_t)w + (size_t)x] = 0;
        image_free(f);
    }
    free(canvas);
    if (!delays.n) { image_free(im); return NULL; }
    im->frames = delays.n;
    im->delay_ms = delays.v;
    return im;
}
static Image *webp_read(const u8 *p, size_t n) {
    if (n < 20 || memcmp(p, "RIFF", 4) || memcmp(p + 8, "WEBP", 4)) return NULL;
    p += 12;
    n -= 12;
    Image *im = NULL;
    if (!memcmp(p, "VP8X", 4) && n >= 18 && p[8] & 2) im = animation(p, n, (int)le24(p + 12) + 1, (int)le24(p + 15) + 1);
    else im = still(p, n, 1 << 14, 1 << 14);
    if (im) image_check_opaque(im);
    return im;
}
Image *webp_decode(const u8 *p, size_t n) {
    work_for_file(n);
    return image_work_done(webp_read(p, n));
}
