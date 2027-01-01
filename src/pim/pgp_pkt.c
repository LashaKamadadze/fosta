#include "pim/pgp_int.h"

// ── Packets ─────────────────────────────────────────────────────
void pgp_pkt_free(Pkt *k) { if (k->own.p) wipe(k->own.p, k->own.n); buf_free(&k->own); }
bool pgp_pkt_next(Rd *r, Pkt *k) {
    *k = (Pkt){0};
    if (!pgp_rd_left(r)) return false;
    u32 head = pgp_rd_be(r, 1);
    if (!(head & 0x80)) { r->bad = true; return false; }
    if (!(head & 0x40)) {
        k->tag = head >> 2 & 15;
        int kind = head & 3;
        k->body = pgp_rd_bytes(r, kind == 3 ? pgp_rd_left(r) : pgp_rd_be(r, 1 << kind));
        r->bad |= !k->tag; // or a caller would wait forever for the next one
        return !r->bad;
    }
    k->tag = head & 63;
    for (bool first = true;; first = false) {
        u32 a = pgp_rd_be(r, 1);
        if (a >= 224 && a < 255) { // a piece; more to come
            bool data = k->tag == PKT_COMPRESSED || k->tag == PKT_SED || k->tag == PKT_LITERAL || k->tag == PKT_SEIPD || k->tag == PKT_AED;
            Bytes b = pgp_rd_bytes(r, (size_t)1 << (a & 31));
            if (!data || (first && b.n < 512)) r->bad = true;
            if (r->bad) { pgp_pkt_free(k); return false; }
            buf_add(&k->own, b.p, b.n);
            continue;
        }
        size_t n = a < 192 ? a : a < 224 ? ((a - 192) << 8) + pgp_rd_be(r, 1) + 192 : pgp_rd_be(r, 4);
        k->body = pgp_rd_bytes(r, n);
        if (r->bad || !k->tag) { r->bad = true; pgp_pkt_free(k); return false; }
        if (!first) {
            buf_add(&k->own, k->body.p, k->body.n);
            k->body = (Bytes){(u8 *)k->own.p, k->own.n};
        }
        return true;
    }
}
void pgp_put_be(Buf *b, u64 v, int n) { while (n--) buf_ch(b, (char)(v >> (8 * n))); }
void pgp_put_mpi(Buf *b, const u8 *p, size_t n) {
    while (n && !*p) p++, n--;
    pgp_put_be(b, n ? n * 8 - (size_t)(__builtin_clz(*p) - 24) : 0, 2);
    buf_add(b, p, n);
}
void pgp_pkt_put(Buf *out, int tag, const void *p, size_t n) {
    buf_ch(out, (char)(0xC0 | tag));
    if (n < 192) buf_ch(out, (char)n);
    else if (n < 8384) pgp_put_be(out, (n - 192) + (192 << 8), 2);
    else { buf_ch(out, (char)0xFF); pgp_put_be(out, n, 4); }
    buf_add(out, p, n);
}

// ── Armor ───────────────────────────────────────────────────────
static const char *line_end(const char *p, const char *end) {
    const char *e = memchr(p, '\n', (size_t)(end - p));
    return e ? e : end;
}
static size_t trimmed(const char *p, const char *e) {
    while (e > p && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r')) e--;
    return (size_t)(e - p);
}
bool pgp_armor_next(const char **pp, const char *end, char kind[40], Buf *out) {
    static const char begin[] = "-----BEGIN PGP ";
    const size_t bn = sizeof begin - 1;
    for (const char *p = *pp; p < end;) {
        const char *e = line_end(p, end);
        size_t n = trimmed(p, e);
        if (n < bn + 6 || n - bn - 5 >= 40 || memcmp(p, begin, bn) || memcmp(p + n - 5, "-----", 5)) { p = MIN(e + 1, end); continue; }
        snprintf(kind, 40, "%.*s", (int)(n - bn - 5), p + bn);
        // Headers up to an empty line; some mailers lose that line when there are no headers
        for (p = MIN(e + 1, end); p < end; p = MIN(e + 1, end)) {
            e = line_end(p, end);
            n = trimmed(p, e);
            if (!n) { p = MIN(e + 1, end); break; }
            if (!memchr(p, ':', n)) break;
        }
        Buf text = {.secret = true}; // it may be a private key
        bool closed = false;
        while (p < end) {
            e = line_end(p, end);
            n = trimmed(p, e);
            const char *line = p;
            p = MIN(e + 1, end);
            if (n >= 5 && !memcmp(line, "-----", 5)) { closed = n > 13 && !memcmp(line, "-----END PGP ", 13); break; }
            if (n == 5 && *line == '=') continue; // the checksum, which says nothing a signature does not say better
            buf_add(&text, line, n);
        }
        bool ok = closed && base64_decode(text.p ? text.p : "", text.n, out);
        buf_free(&text);
        *pp = p;
        return ok;
    }
    *pp = end;
    return false;
}
void pgp_armor_put(const char *kind, const void *p, size_t n, Buf *out) {
    u32 crc = 0xB704CE;
    const u8 *s = p;
    for (size_t i = 0; i < n; i++) {
        crc ^= (u32)s[i] << 16;
        for (int k = 0; k < 8; k++) crc = crc << 1 ^ (crc & 0x800000 ? 0x1864CFB : 0);
    }
    crc &= 0xFFFFFF;
    buf_fmt(out, "-----BEGIN PGP %s-----\n\n", kind);
    for (size_t at = 0; at < n; at += 48) {
        base64_encode(s + at, MIN(n - at, 48), false, out);
        buf_ch(out, '\n');
    }
    u8 c[3] = {(u8)(crc >> 16), (u8)(crc >> 8), (u8)crc};
    buf_ch(out, '=');
    base64_encode(c, 3, false, out);
    buf_fmt(out, "\n-----END PGP %s-----\n", kind);
}

// ── Numbers for algorithms, keys from passwords ─────────────────
int pgp_hash(int id) { return id == 2 ? 160 : id == 8 ? 256 : id == 9 ? 384 : id == 10 ? 512 : 0; }
int pgp_cipher_bits(int id) { return id == 7 ? 128 : id == 8 ? 192 : id == 9 ? 256 : 0; }

bool pgp_s2k_read(Rd *r, Bytes *spec) {
    const u8 *start = r->p;
    u32 type = pgp_rd_be(r, 1);
    pgp_rd_bytes(r, type == 0 ? 1 : type == 1 ? 9 : type == 3 ? 10 : type == 4 ? 19 : (size_t)-1);
    *spec = (Bytes){start, (size_t)(r->p - start)};
    return !r->bad;
}
bool pgp_s2k_weak(Bytes spec) { return spec.n > 1 && spec.p[0] != 4 && (spec.p[1] < 8 || !spec.p[0]); }
CLEAN(bool, pgp_s2k_key, BELOW_16K, (Bytes spec, const char *pass, u8 *key, size_t n), (spec, pass, key, n)) {
    size_t pn = strlen(pass);
    if (!spec.n) return false;
    if (spec.p[0] == 4) {
        u32 passes = spec.p[17], lanes = spec.p[18], bits = spec.p[19];
        // The message chooses these: not more than a few seconds and 2 GB
        if (bits > 21 || !passes || (u64)passes << bits > (u64)1 << 24) return false;
        return pgp_argon2id(pass, pn, spec.p + 1, 16, NULL, 0, NULL, 0, passes, lanes, 1u << bits, key, n);
    }
    int kind = pgp_hash(spec.p[1]);
    if (!kind) return false;
    const u8 *salt = spec.p + 2;
    size_t sn = spec.p[0] ? 8 : 0, total = sn + pn;
    if (spec.p[0] == 3) total = MAX(total, (size_t)(16 + (spec.p[10] & 15)) << ((spec.p[10] >> 4) + 6));
    // Hashing the salt and passphrase again and again goes faster in long pieces
    size_t unit = MAX(sn + pn, 1), times = MAX(4096 / unit, 1);
    u8 *run = xmalloc(unit * times + 1), out[64];
    for (size_t i = 0; i < times && sn + pn; i++) { memcpy(run + i * unit, salt, sn); memcpy(run + i * unit + sn, pass, pn); }
    static const u8 zeros[32];
    for (size_t at = 0, round = 0; at < n; round++) {
        Hash h;
        hash_init(&h, kind);
        hash_add(&h, zeros, round);
        for (size_t left = total; left;) {
            size_t m = MIN(left, unit * times);
            hash_add(&h, run, m);
            left -= m;
        }
        size_t m = (size_t)hash_end(&h, out);
        m = MIN(m, n - at);
        memcpy(key + at, out, m);
        at += m;
    }
    wipe(run, unit * times);
    wipe(out, sizeof out);
    free(run);
    return true;
}

// ── Encrypted data ──────────────────────────────────────────────
static bool open_mdc(Bytes b, const Session *s, Buf *plain) {
    if (b.n < 1 + 18 + 22) return false;
    size_t n = b.n - 1, start = plain->n;
    Aes a;
    aes_init(&a, s->key, pgp_cipher_bits(s->sym));
    static const u8 iv[16];
    u8 *t = xmalloc(n), sum[20];
    pgp_cfb_decrypt(&a, iv, b.p + 1, t, n);
    Hash h;
    hash_init(&h, 160);
    hash_add(&h, t, n - 20);
    hash_end(&h, sum);
    bool ok = ct_equal(sum, t + n - 20, 20) & (t[n - 22] == 0xD3) & (t[n - 21] == 0x14);
    if (ok) buf_add(plain, t + 18, n - 18 - 22);
    wipe(t, n);
    wipe(&a, sizeof a);
    free(t);
    return ok && plain->n >= start;
}
// Chunks, each with its own tag, and a last tag over the whole length. info goes into every one
static bool open_chunks(const Aes *a, int aead, const u8 *iv, size_t counter_at, const u8 *info, size_t in, bool index_in_aad,
                        int chunk_bits, const u8 *p, size_t n, Buf *plain) {
    size_t chunk = (size_t)1 << chunk_bits, start = plain->n;
    if (n < 16) return false;
    size_t total = 0;
    n -= 16;
    u8 aad[32], nonce[16];
    int nn = pgp_aead_nonce(aead);
    memcpy(aad, info, in);
    for (u64 i = 0;; i++) {
        memcpy(nonce, iv, (size_t)nn);
        size_t an = in;
        for (int k = 0; k < 8; k++) nonce[counter_at + (size_t)k] ^= (u8)(i >> (56 - 8 * k));
        if (index_in_aad) { for (int k = 0; k < 8; k++) aad[in + (size_t)k] = (u8)(i >> (56 - 8 * k)); an += 8; }
        if (!n) {
            for (int k = 0; k < 8; k++) aad[an + (size_t)k] = (u8)((u64)total >> (56 - 8 * k));
            u8 none[1];
            if (pgp_aead_open(aead, a, nonce, aad, an + 8, none, 0, p, none)) return true;
            break;
        }
        if (n <= 16) break;
        size_t m = MIN(n - 16, chunk);
        u8 *t = xmalloc(m);
        bool ok = pgp_aead_open(aead, a, nonce, aad, an, p, m, p + m, t);
        if (ok) buf_add(plain, t, m);
        wipe(t, m);
        free(t);
        if (!ok) break;
        p += m + 16; n -= m + 16; total += m;
    }
    if (plain->p) wipe(plain->p + start, plain->n - start);
    plain->n = start;
    return false;
}
static void seipd2_keys(const Session *s, const u8 info[5], const u8 salt[32], Aes *a, u8 iv[16]) {
    u8 prk[32], okm[32 + 16];
    size_t kn = (size_t)pgp_cipher_bits(info[2]) / 8, nn = (size_t)pgp_aead_nonce(info[3]) - 8;
    hkdf_extract(256, salt, 32, s->key, s->n, prk);
    hkdf_expand(256, prk, info, 5, okm, kn + nn);
    aes_init(a, okm, (int)kn * 8);
    memset(iv, 0, 16);
    memcpy(iv, okm + kn, nn);
    wipe(prk, sizeof prk);
    wipe(okm, sizeof okm);
}
CLEAN(bool, pgp_seipd_open, BELOW_16K, (int tag, Bytes b, const Session *s, Buf *plain), (tag, b, s, plain)) {
    Rd r = pgp_rd_of(b.p, b.n);
    u32 ver = pgp_rd_be(&r, 1);
    bool ok = false;
    if (tag == PKT_SEIPD && ver == 1) return pgp_cipher_bits(s->sym) == (int)s->n * 8 && open_mdc(b, s, plain);
    if (!(tag == PKT_SEIPD && ver == 2) && !(tag == PKT_AED && ver == 1)) return false;
    int sym = (int)pgp_rd_be(&r, 1), aead = (int)pgp_rd_be(&r, 1), bits = (int)pgp_rd_be(&r, 1) + 6, nn = pgp_aead_nonce(aead);
    if (r.bad || !nn || bits > 28 || pgp_cipher_bits(sym) != (int)s->n * 8) return false;
    Aes a;
    u8 iv[16] = {0}, info[5] = {(u8)(0xC0 | tag), (u8)ver, (u8)sym, (u8)aead, (u8)(bits - 6)};
    if (tag == PKT_SEIPD) {
        Bytes salt = pgp_rd_bytes(&r, 32);
        if (r.bad) return false;
        seipd2_keys(s, info, salt.p, &a, iv);
        ok = open_chunks(&a, aead, iv, (size_t)nn - 8, info, 5, false, bits, r.p, pgp_rd_left(&r), plain);
    } else { // the draft's packet, which GnuPG writes for keys that ask for it
        Bytes v = pgp_rd_bytes(&r, (size_t)nn);
        if (r.bad || sym != s->sym) return false;
        memcpy(iv, v.p, v.n);
        aes_init(&a, s->key, pgp_cipher_bits(sym));
        ok = open_chunks(&a, aead, iv, (size_t)nn - 8, info, 5, true, bits, r.p, pgp_rd_left(&r), plain);
    }
    wipe(&a, sizeof a);
    return ok;
}
CLEAN_VOID(pgp_seipd1_put, BELOW_16K, (const Session *s, const Buf *plain, Buf *out), (s, plain, out)) {
    size_t n = 18 + plain->n + 22;
    u8 *t = xmalloc(n + 1);
    t[0] = 1;
    u8 *d = t + 1;
    random_bytes(d, 16);
    d[16] = d[14];
    d[17] = d[15];
    memcpy(d + 18, plain->p, plain->n);
    d[n - 22] = 0xD3;
    d[n - 21] = 0x14;
    Hash h;
    hash_init(&h, 160);
    hash_add(&h, d, n - 20);
    hash_end(&h, d + n - 20);
    Aes a;
    aes_init(&a, s->key, pgp_cipher_bits(s->sym));
    static const u8 iv[16];
    pgp_cfb_encrypt(&a, iv, d, d, n);
    pgp_pkt_put(out, PKT_SEIPD, t, n + 1);
    wipe(&a, sizeof a);
    free(t);
}
CLEAN_VOID(pgp_seipd2_put, BELOW_16K, (const Session *s, int aead, const Buf *plain, Buf *out), (s, aead, plain, out)) {
    enum { BITS = 16 }; // chunks of 64 KB
    u8 info[5] = {0xC0 | PKT_SEIPD, 2, (u8)s->sym, (u8)aead, BITS - 6}, salt[32], iv[16], tag[16], aad[13];
    random_bytes(salt, 32);
    Aes a;
    seipd2_keys(s, info, salt, &a, iv);
    Buf b = {0};
    buf_add(&b, info + 1, 4);
    buf_add(&b, salt, 32);
    size_t nn = (size_t)pgp_aead_nonce(aead);
    u8 *t = xmalloc((size_t)1 << BITS);
    u64 i = 0;
    memcpy(aad, info, 5);
    for (size_t at = 0;; i++) {
        for (int k = 0; k < 8; k++) iv[nn - 8 + (size_t)k] = (u8)(i >> (56 - 8 * k));
        size_t m = MIN(plain->n - at, (size_t)1 << BITS);
        if (!m) break;
        pgp_aead_seal(aead, &a, iv, aad, 5, (u8 *)plain->p + at, m, t, tag);
        buf_add(&b, t, m);
        buf_add(&b, tag, 16);
        at += m;
    }
    for (int k = 0; k < 8; k++) aad[5 + k] = (u8)((u64)plain->n >> (56 - 8 * k));
    pgp_aead_seal(aead, &a, iv, aad, 13, t, 0, t, tag);
    buf_add(&b, tag, 16);
    pgp_pkt_put(out, PKT_SEIPD, b.p, b.n);
    wipe(&a, sizeof a);
    free(t);
    buf_free(&b);
}
