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

CLEAN_VOID(base64_encode, BELOW_4K, (const void *p, size_t n, bool url, Buf *out), (p, n, url, out)) {
    const u8 *s = p;
    char t[1024];
    size_t k = 0, whole = 0;
    for (; n - whole >= 48; whole += 48) { // most of it in rows of 64, which the compiler makes of a few instructions: 200 photos are 80 MB
        u16 v[64];
        for (int i = 0; i < 16; i++) {
            const u8 *b = s + whole + i * 3;
            v[4 * i] = b[0] >> 2, v[4 * i + 1] = (u16)((b[0] & 3) << 4 | b[1] >> 4), v[4 * i + 2] = (u16)((b[1] & 15) << 2 | b[2] >> 6), v[4 * i + 3] = b[2] & 63;
        }
        const int at62 = url ? 13 : 15, at63 = url ? 49 : 3;
        for (int i = 0; i < 64; i++) { const int x = v[i]; t[i] = (char)(x + 'A' + ((25 - x) >> 8 & 6) - ((51 - x) >> 8 & 75) - ((61 - x) >> 8 & at62) + ((62 - x) >> 8 & at63)); }
        buf_add(out, t, 64);
        wipe(v, sizeof v);
    }
    for (size_t i = whole; i < n; i += 3) {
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

CLEAN(bool, base64_decode, BELOW_4K, (const char *s, size_t n, Buf *out), (s, n, out)) {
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
// One reader for all places. The head goes up to the first comma: a type, then what may follow it behind semicolons, in any letters and with spaces; what comes behind
// is base64, with percent signs or line ends in it as well, or the bytes themselves with percent signs
size_t data_url_end(const char *s, size_t n, char before) { // before: what stands in front of it, a quote or a bracket, or what else
    const char shut = before == '"' || before == '\'' ? before : before == '(' ? ')' : 0;
    size_t i = 0;
    while (i < n && s[i] && (shut ? s[i] != shut : !strchr("\"'<>) \t\r\n", s[i]))) i++;
    return i;
}
bool data_url(const char *s, size_t n, char type[48], Buf *out) {
    const char *comma = n > 5 && !strncasecmp(s, "data:", 5) ? memchr(s, ',', n) : NULL;
    if (!comma) return false;
    const char *from = s + 5, *to = comma;
    while (from < to && (u8)*from <= ' ') from++;
    while (to > from && (u8)to[-1] <= ' ') to--;
    snprintf(type, 48, "%.*s", (int)MIN(strcspn(from, ";, \t\r\n"), (size_t)(to - from)), from);
    bool packed = to - from >= 6 && !strncasecmp(to - 6, "base64", 6);
    if (packed) { const char *q = to - 6; while (q > from && (u8)q[-1] <= ' ') q--; packed = q > from && q[-1] == ';'; }
    Buf bytes = {0};
    for (const char *p = comma + 1; p < s + n; p++) {
        const int high = *p == '%' && s + n - p > 2 ? hex_value(p[1]) : -1, low = high >= 0 ? hex_value(p[2]) : -1;
        buf_ch(&bytes, low >= 0 ? (char)(high << 4 | low) : *p);
        if (low >= 0) p += 2;
    }
    if (!packed) { buf_add(out, bytes.p, bytes.n); buf_free(&bytes); return out->n; }
    const bool ok = bytes.n && base64_decode(bytes.p, bytes.n, out) && out->n;
    buf_free(&bytes);
    return ok;
}
void kept_sha(const void *p, size_t n, char out[44]) {
    u8 is[32];
    Buf b = {0};
    sha256(p, n, is);
    base64_encode(is, 32, true, &b);
    snprintf(out, 44, "%s", b.p);
    buf_free(&b);
}
