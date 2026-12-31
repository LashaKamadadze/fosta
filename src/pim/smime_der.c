#include "pim/smime_int.h"

// ── Reading ─────────────────────────────────────────────────────
bool smime_der_take(Der *d, int tag, DerItem *out) {
    if (!d->n || d->p[0] != tag) return false;
    return der_next(d, out);
}
bool smime_der_small(Der *d, u32 *v) {
    DerItem it;
    if (!smime_der_take(d, 0x02, &it) || !it.body.n || it.body.n > 5 || it.body.p[0] >> 7 || (it.body.n == 5 && it.body.p[0])) return false;
    *v = 0;
    for (size_t i = 0; i < it.body.n; i++) *v = *v << 8 | it.body.p[i];
    return true;
}
bool smime_der_alg(Der alg, Der *oid, Der *params) {
    DerItem it;
    if (!smime_der_take(&alg, 0x06, &it)) return false;
    *oid = it.body;
    *params = (Der){0};
    if (!alg.n) return true;
    if (!der_next(&alg, &it) || alg.n) return false;
    *params = it.whole;
    return true;
}
int smime_digest_kind(Der o) {
    if (OID_IS(o, OID_SHA1)) return 160;
    if (o.n == 9 && !memcmp(o.p, OID_SHA2, 8)) return o.p[8] == 1 ? 256 : o.p[8] == 2 ? 384 : o.p[8] == 3 ? 512 : 0;
    return 0;
}

bool smime_der_implicit(const DerItem *it, Buf *out) { // [0] IMPLICIT OCTET STRING, whole or in pieces
    if (!out->p) buf_add(out, "", 0);
    if (it->tag == 0x80) { buf_add(out, it->body.p, it->body.n); return true; }
    Der d = it->body;
    DerItem x;
    if (it->tag != 0xA0) return false;
    while (d.n) { if (!smime_der_take(&d, 0x04, &x)) return false; buf_add(out, x.body.p, x.body.n); }
    return true;
}

// Programs that stream write lengths they do not know yet as "until the end
// mark" and cut strings into pieces. What is already DER is copied byte for
// byte, so that signatures over it still fit.
typedef struct { int tag; size_t head, len; bool open; } Ber; // open: up to the end mark
static bool ber_head(const u8 *p, size_t n, Ber *b) {
    if (n < 2 || (p[0] & 31) == 31) return false;
    *b = (Ber){.tag = p[0], .head = 2, .len = p[1]};
    if (p[1] < 128) return b->len <= n - 2;
    size_t k = p[1] & 127;
    if (!k) { b->open = true; b->len = n - 2; return p[0] & 32; }
    if (k > 8 || n < 2 + k) return false;
    b->head += k;
    b->len = 0;
    for (size_t i = 0; i < k; i++) { if (b->len >> 48) return false; b->len = b->len << 8 | p[2 + i]; }
    return b->len <= n - b->head;
}
static void der_head(Buf *b, int tag, size_t n) {
    buf_ch(b, (char)tag);
    if (n < 128) { buf_ch(b, (char)n); return; }
    int k = 1;
    while (n >> (8 * k)) k++;
    buf_ch(b, (char)(128 | k));
    while (k--) buf_ch(b, (char)(n >> (8 * k)));
}
// Rewrites the element at p into out and says how long it was, 0 when it is broken
static size_t ber_copy(const u8 *p, size_t n, Buf *out, int depth) {
    Ber b;
    if (depth > 24 || !ber_head(p, n, &b)) return 0;
    if (!(b.tag & 32)) {
        der_head(out, b.tag, b.len);
        buf_add(out, p + b.head, b.len);
        return b.head + b.len;
    }
    Buf in = {.secret = out->secret};
    const u8 *s = p + b.head, *end = s + b.len;
    bool ended = !b.open;
    while (s < end) {
        if (b.open && end - s >= 2 && !s[0] && !s[1]) { s += 2; ended = true; break; }
        size_t m = ber_copy(s, (size_t)(end - s), &in, depth + 1);
        if (!m) break;
        s += m;
    }
    bool ok = ended && (b.open || s == end);
    if (ok && b.tag == 0x24) { // an OCTET STRING in pieces. Under an implicit tag they stay: there only the reader knows
        Buf all = {.secret = out->secret};
        Der d = {(u8 *)in.p, in.n};
        DerItem it;
        while (d.n && (ok = smime_der_take(&d, 0x04, &it))) buf_add(&all, it.body.p, it.body.n);
        der_head(out, 0x04, all.n);
        buf_add(out, all.p, all.n);
        buf_free(&all);
    } else if (ok) { der_head(out, b.tag, in.n); buf_add(out, in.p, in.n); }
    buf_free(&in);
    return ok ? (size_t)(s - p) : 0;
}
bool smime_ber_to_der(const u8 *p, size_t n, Buf *out) {
    size_t used = ber_copy(p, n, out, 0);
    for (size_t i = used; i < n; i++) if (p[i] && p[i] != '\r' && p[i] != '\n') return false; // some senders pad
    return used > 0;
}

// ── Writing ─────────────────────────────────────────────────────
size_t smime_der_open(Buf *b, int tag) { buf_ch(b, (char)tag); return b->n; }
void smime_der_close(Buf *b, size_t at) {
    size_t n = b->n - at;
    u8 h[9];
    int k = 0;
    if (n < 128) h[k++] = (u8)n;
    else {
        int bytes = 1;
        while (n >> (8 * bytes)) bytes++;
        h[k++] = (u8)(128 | bytes);
        while (bytes--) h[k++] = (u8)(n >> (8 * bytes));
    }
    static const u8 room[9];
    buf_add(b, room, (size_t)k);
    memmove(b->p + at + k, b->p + at, n);
    memcpy(b->p + at, h, (size_t)k);
}
void smime_der_put(Buf *b, int tag, const void *p, size_t n) { der_head(b, tag, n); buf_add(b, p, n); }
void smime_der_uint(Buf *b, u32 v) {
    u8 t[5] = {0, (u8)(v >> 24), (u8)(v >> 16), (u8)(v >> 8), (u8)v};
    int i = 0;
    while (i < 4 && !t[i] && t[i + 1] < 128) i++;
    smime_der_put(b, 2, t + i, (size_t)(5 - i));
}
void smime_der_alg_put(Buf *b, const char *oid, size_t on, bool null) {
    size_t at = smime_der_open(b, 0x30);
    smime_der_put(b, 6, oid, on);
    if (null) smime_der_put(b, 5, "", 0);
    smime_der_close(b, at);
}
