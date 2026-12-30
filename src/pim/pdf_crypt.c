// Encrypted PDFs that open without a password: RC4 and AES, revisions 2 to 6.
#include "pim/pdf_priv.h"
#include "crypto/crypto.h"

// ── MD5 and RC4: long broken, but they are what old files use ───
static void md5(const u8 *p, size_t n, u8 out[16]) {
    static const u8 turn[4][4] = {{7, 12, 17, 22}, {5, 9, 14, 20}, {4, 11, 16, 23}, {6, 10, 15, 21}};
    static const u32 k[64] = {
        0xd76aa478,0xe8c7b756,0x242070db,0xc1bdceee,0xf57c0faf,0x4787c62a,0xa8304613,0xfd469501,0x698098d8,0x8b44f7af,0xffff5bb1,0x895cd7be,
        0x6b901122,0xfd987193,0xa679438e,0x49b40821,0xf61e2562,0xc040b340,0x265e5a51,0xe9b6c7aa,0xd62f105d,0x02441453,0xd8a1e681,0xe7d3fbc8,
        0x21e1cde6,0xc33707d6,0xf4d50d87,0x455a14ed,0xa9e3e905,0xfcefa3f8,0x676f02d9,0x8d2a4c8a,0xfffa3942,0x8771f681,0x6d9d6122,0xfde5380c,
        0xa4beea44,0x4bdecfa9,0xf6bb4b60,0xbebfbc70,0x289b7ec6,0xeaa127fa,0xd4ef3085,0x04881d05,0xd9d4d039,0xe6db99e5,0x1fa27cf8,0xc4ac5665,
        0xf4292244,0x432aff97,0xab9423a7,0xfc93a039,0x655b59c3,0x8f0ccc92,0xffeff47d,0x85845dd1,0x6fa87e4f,0xfe2ce6e0,0xa3014314,0x4e0811a1,
        0xf7537e82,0xbd3af235,0x2ad7d2bb,0xeb86d391};
    u32 h[4] = {0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476};
    size_t total = (n + 8) / 64 * 64 + 64;
    u8 *m = xcalloc(total, 1);
    memcpy(m, p, n);
    m[n] = 0x80;
    for (int i = 0; i < 8; i++) m[total - 8 + (size_t)i] = (u8)((u64)n * 8 >> (8 * i));
    for (size_t at = 0; at < total; at += 64) {
        u32 a = h[0], b = h[1], c = h[2], d = h[3];
        for (u32 i = 0; i < 64; i++) {
            u32 f = i < 16 ? (b & c) | (~b & d) : i < 32 ? (d & b) | (~d & c) : i < 48 ? b ^ c ^ d : c ^ (b | ~d);
            u32 g = i < 16 ? i : i < 32 ? (5 * i + 1) % 16 : i < 48 ? (3 * i + 5) % 16 : 7 * i % 16;
            f += a + k[i] + le32(m + at + 4 * g);
            a = d; d = c; c = b;
            b += f << turn[i / 16][i % 4] | f >> (32 - turn[i / 16][i % 4]);
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d;
    }
    free(m);
    for (int i = 0; i < 16; i++) out[i] = (u8)(h[i / 4] >> (8 * (i % 4)));
}
static void rc4(const u8 *key, int kn, u8 *p, size_t n) {
    u8 s[256], t;
    for (int i = 0; i < 256; i++) s[i] = (u8)i;
    for (int i = 0, j = 0; i < 256; i++) { j = (j + s[i] + key[i % kn]) & 255; t = s[i]; s[i] = s[j]; s[j] = t; }
    int i = 0, j = 0;
    while (n--) { i = (i + 1) & 255; j = (j + s[i]) & 255; t = s[i]; s[i] = s[j]; s[j] = t; *p++ ^= s[(s[i] + s[j]) & 255]; }
}
static void cbc_open(const u8 *key, int bytes, const u8 *iv, u8 *p, size_t n) {
    Aes a;
    aes_init(&a, key, bytes * 8);
    u8 last[16], now[16];
    memcpy(last, iv, 16);
    for (size_t i = 0; i + 16 <= n; i += 16) {
        memcpy(now, p + i, 16);
        aes_block_dec(&a, now, p + i);
        for (int k = 0; k < 16; k++) p[i + (size_t)k] ^= last[k];
        memcpy(last, now, 16);
    }
}

// ── The key ─────────────────────────────────────────────────────
static void hash_r6(const void *salt, u8 out[32]) { // for the empty password (ISO 32000-2, 7.6.4.3.4)
    u8 k[64], e[64 * 64];
    int kn = 32;
    sha256(salt, 8, k);
    for (int round = 0, last = 0; round < 64 || last > round - 32; round++) {
        u8 iv[16];
        size_t n = 0;
        for (int i = 0; i < 64; i++, n += (size_t)kn) memcpy(e + n, k, (size_t)kn);
        Aes a;
        aes_init(&a, k, 128);
        memcpy(iv, k + 16, 16);
        for (size_t i = 0; i < n; i += 16) {
            for (int j = 0; j < 16; j++) iv[j] ^= e[i + (size_t)j];
            aes_block(&a, iv, iv);
            memcpy(e + i, iv, 16);
        }
        int sum = 0;
        for (int i = 0; i < 16; i++) sum += e[i];
        Hash h;
        hash_init(&h, sum % 3 == 0 ? 256 : sum % 3 == 1 ? 384 : 512);
        hash_add(&h, e, n);
        kn = hash_end(&h, k);
        last = e[n - 1];
    }
    memcpy(out, k, 32);
}
bool pdf_crypt_open(Pdf *p, const Obj *enc) {
    static const u8 pad[33] = "\x28\xBF\x4E\x5E\x4E\x75\x8A\x41\x64\x00\x4E\x56\xFF\xFA\x01\x08\x2E\x2E\x00\xB6\xD0\x68\x3E\x80\x2F\x0C\xA9\xFE\x64\x53\x69\x7A";
    PdfCrypt *c = &p->crypt;
    const Obj *o = pdf_get(p, enc, "O"), *u = pdf_get(p, enc, "U"), *ue = pdf_get(p, enc, "UE"), *id = pdf_item(p, pdf_get(p, &p->trailer, "ID"), 0);
    int v = pdf_int(pdf_get(p, enc, "V"), 0), r = pdf_int(pdf_get(p, enc, "R"), 2);
    u32 perm = (u32)(i64)pdf_num(pdf_get(p, enc, "P"), 0);
    c->version = v;
    c->bytes = v == 1 ? 5 : CLAMP(pdf_int(pdf_get(p, enc, "Length"), 40) / 8, 5, 16);
    if (v >= 4) {
        const Obj *filters = pdf_get(p, enc, "CF");
        for (int k = 0; k < 2; k++) {
            const Obj *name = pdf_get(p, enc, k ? "StrF" : "StmF"), *f = name->kind == O_NAME ? pdf_get(p, filters, name->s) : &OBJ_NULL;
            const Obj *how = pdf_get(p, f, "CFM");
            bool plain = f->kind != O_DICT || pdf_is(how, "None");
            if (k) c->plain_strings = plain;
            else c->plain_streams = plain;
            if (pdf_is(how, "AESV2") || pdf_is(how, "AESV3")) c->aes = true;
        }
        c->bytes = 16;
        if (c->plain_strings && c->plain_streams) return true; // only the attachments are secret
    }
    if (v >= 5) {
        if (u->kind != O_STR || u->n < 48 || ue->kind != O_STR || ue->n < 32) return false;
        u8 k[32];
        if (r >= 6) hash_r6(u->s + 32, k);
        else sha256(u->s + 32, 8, k);
        if (memcmp(k, u->s, 32)) return false;
        if (r >= 6) hash_r6(u->s + 40, k);
        else sha256(u->s + 40, 8, k);
        memcpy(c->key, ue->s, 32);
        cbc_open(k, 32, (const u8[16]){0}, c->key, 32);
        c->bytes = 32;
        c->on = true;
        return true;
    }
    Buf b = {0};
    buf_add(&b, pad, 32);
    if (o->kind == O_STR) buf_add(&b, o->s, (size_t)MIN(o->n, 32));
    buf_add(&b, &perm, 4);
    if (id->kind == O_STR) buf_add(&b, id->s, (size_t)id->n);
    const Obj *meta = pdf_get(p, enc, "EncryptMetadata");
    if (r >= 4 && meta->kind == O_BOOL && !meta->i) buf_add(&b, "\xFF\xFF\xFF\xFF", 4);
    md5((u8 *)b.p, b.n, c->key);
    if (r >= 3) for (int i = 0; i < 50; i++) md5(c->key, (size_t)c->bytes, c->key);
    buf_free(&b);
    // The key is right if it gives what the file says it does
    u8 test[32], key[16];
    if (r <= 2) { memcpy(test, pad, 32); rc4(c->key, c->bytes, test, 32); }
    else {
        buf_add(&b, pad, 32);
        if (id->kind == O_STR) buf_add(&b, id->s, (size_t)id->n);
        md5((u8 *)b.p, b.n, test);
        buf_free(&b);
        for (int i = 0; i < 20; i++) {
            for (int k = 0; k < 16; k++) key[k] = (u8)(c->key[k] ^ i);
            rc4(key, c->bytes, test, 16);
        }
    }
    c->on = true;
    return u->kind == O_STR && u->n >= (r <= 2 ? 32 : 16) && !memcmp(test, u->s, r <= 2 ? 32 : 16);
}
void pdf_decrypt(const PdfCrypt *c, u32 num, u32 gen, Buf *b, bool string) {
    if (!work(1500 + 20 * (i64)b->n)) { buf_free(b); buf_str(b, ""); return; }
    if (!c->on || !b->n || (string ? c->plain_strings : c->plain_streams)) return;
    u8 key[32], *p = (u8 *)b->p;
    int n = c->bytes;
    memcpy(key, c->key, 32);
    if (c->version < 5) {
        u8 t[16 + 9];
        memcpy(t, c->key, (size_t)n);
        t[n] = (u8)num; t[n + 1] = (u8)(num >> 8); t[n + 2] = (u8)(num >> 16); t[n + 3] = (u8)gen; t[n + 4] = (u8)(gen >> 8);
        memcpy(t + n + 5, "sAlT", 4);
        md5(t, (size_t)n + (c->aes ? 9 : 5), key);
        n = MIN(n + 5, 16);
    }
    if (!c->aes) { rc4(key, n, p, b->n); return; }
    if (b->n < 32) { b->n = 0; p[0] = 0; return; }
    size_t body = (b->n - 16) / 16 * 16;
    cbc_open(key, n, p, p + 16, body);
    int fill = p[15 + body];
    if (fill >= 1 && fill <= 16) body -= (size_t)fill;
    memmove(p, p + 16, body);
    b->n = body;
    p[body] = 0;
}
