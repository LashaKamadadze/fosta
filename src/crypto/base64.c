// Base64 (RFC 4648). Keys and passwords pass through here, so characters are
// computed and not looked up, and only the shape of the text decides a branch.
#include "crypto/crypto_int.h"

// All ones when lo <= c <= hi, for values below 256
static inline u32 within(u32 c, u32 lo, u32 hi) { return (u32)ct_mask(((lo - 1 - c) & (c - hi - 1)) >> 31); }

static char letter(u32 v, bool url) {
    u32 c = (within(v, 0, 25) & (v + 'A')) | (within(v, 26, 51) & (v - 26 + 'a')) | (within(v, 52, 61) & (v - 52 + '0')) |
            (within(v, 62, 62) & (url ? '-' : '+')) | (within(v, 63, 63) & (url ? '_' : '/'));
    return (char)c;
}
static u32 value(u32 c) { // 255 when it is not one of the 64
    u32 v = (within(c, 'A', 'Z') & (c - 'A' + 1)) | (within(c, 'a', 'z') & (c - 'a' + 27)) | (within(c, '0', '9') & (c - '0' + 53)) |
            ((within(c, '+', '+') | within(c, '-', '-')) & 63) | ((within(c, '/', '/') | within(c, '_', '_')) & 64);
    return (v - 1) & 255;
}

void base64_encode(const void *p, size_t n, bool url, Buf *out) {
    const u8 *s = p;
    char t[1024];
    size_t k = 0;
    for (size_t i = 0; i < n; i += 3) {
        size_t have = MIN(n - i, (size_t)3);
        u32 v = (u32)s[i] << 16 | (have > 1 ? (u32)s[i + 1] << 8 : 0) | (have > 2 ? s[i + 2] : 0);
        for (size_t j = 0; j < 4; j++) {
            if (j <= have) t[k++] = letter(v >> (18 - 6 * j) & 63, url);
            else if (!url) t[k++] = '=';
        }
        if (k > sizeof t - 4) buf_add(out, t, k), k = 0;
    }
    buf_add(out, t, k);
    wipe(t, sizeof t);
}

bool base64_decode(const char *s, size_t n, Buf *out) {
    char t[1024];
    size_t k = 0;
    u32 v = 0;
    int have = 0, pads = 0; // letters of the current group of four, '=' seen
    bool ok = true;
    for (size_t i = 0; i < n; i++) {
        u32 c = (u8)s[i], x;
        u32 space = within(c, 9, 13) | within(c, ' ', ' '), pad = within(c, '=', '=');
        CT_PUBLIC(&space, 4);
        CT_PUBLIC(&pad, 4);
        if (space) continue;
        if (pad) { pads++; continue; }
        x = value(c);
        u32 wrong = within(x, 255, 255);
        CT_PUBLIC(&wrong, 4);
        if (wrong || pads) { ok = false; break; }
        v = v << 6 | x;
        if (++have < 4) continue;
        t[k++] = (char)(v >> 16); t[k++] = (char)(v >> 8); t[k++] = (char)v;
        have = 0;
        if (k > sizeof t - 4) buf_add(out, t, k), k = 0;
    }
    if (have == 1 || (pads && (have < 2 || have + pads != 4))) ok = false;
    if (have == 2) t[k++] = (char)(v >> 4);
    if (have == 3) t[k++] = (char)(v >> 10), t[k++] = (char)(v >> 2);
    buf_add(out, t, k);
    wipe(t, sizeof t);
    return ok;
}
