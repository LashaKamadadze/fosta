#include "pim/pgp_int.h"
#include <strings.h>

enum { MAX_COMPS = 128, MAX_SIGS = 64 }; // more than any honest key has

// ── One key ─────────────────────────────────────────────────────
static const struct { PgpCurve curve; u8 n, oid[10]; } CURVES[] = {
    {CV_P256, 8, {0x2A, 0x86, 0x48, 0xCE, 0x3D, 3, 1, 7}}, {CV_P384, 5, {0x2B, 0x81, 4, 0, 0x22}},
    {CV_ED25519, 9, {0x2B, 6, 1, 4, 1, 0xDA, 0x47, 0x0F, 1}}, {CV_X25519, 10, {0x2B, 6, 1, 4, 1, 0x97, 0x55, 1, 5, 1}}};

static void read_curve(Rd *r, PgpKey *k) {
    k->oid = pgp_rd_bytes(r, pgp_rd_be(r, 1));
    for (int i = 0; i < COUNT(CURVES); i++)
        if (k->oid.n == CURVES[i].n && !memcmp(k->oid.p, CURVES[i].oid, k->oid.n)) k->curve = CURVES[i].curve;
    k->point = pgp_rd_mpi(r);
    bool edwards = k->curve == CV_ED25519 || k->curve == CV_X25519;
    if (edwards && k->point.n == 33 && k->point.p[0] == 0x40) k->point = (Bytes){k->point.p + 1, 32};
    else if (edwards || k->point.n != (k->curve == CV_P256 ? 65u : 97u) || k->point.p[0] != 4) k->curve = CV_NONE;
    // Each algorithm has its own curves
    bool nist = k->curve == CV_P256 || k->curve == CV_P384;
    if (!(k->algo == ALG_EDDSA ? k->curve == CV_ED25519 : nist || (k->algo == ALG_ECDH && k->curve == CV_X25519)) || (k->ver == 6 && edwards)) k->curve = CV_NONE;
}
bool pgp_key_parse(Bytes body, bool secret, PgpKey *k) {
    *k = (PgpKey){0};
    Rd r = pgp_rd_of(body.p, body.n);
    k->ver = (int)pgp_rd_be(&r, 1);
    if (k->ver != 4 && k->ver != 6) return false;
    k->created = pgp_rd_be(&r, 4);
    k->algo = (int)pgp_rd_be(&r, 1);
    Rd fields = r;
    if (k->ver == 6) {
        Bytes f = pgp_rd_bytes(&r, pgp_rd_be(&r, 4));
        fields = pgp_rd_of(f.p, f.n);
    }
    if (r.bad) return false;
    switch (k->algo) {
    case ALG_RSA: case ALG_RSA_E: case ALG_RSA_S: k->n = pgp_rd_mpi(&fields); k->e = pgp_rd_mpi(&fields); break;
    case ALG_ECDH: {
        read_curve(&fields, k);
        Bytes kdf = pgp_rd_bytes(&fields, pgp_rd_be(&fields, 1));
        if (kdf.n < 3 || kdf.p[0] != 1) return false;
        k->kdf_hash = kdf.p[1];
        k->kdf_sym = kdf.p[2];
        break;
    }
    case ALG_ECDSA: case ALG_EDDSA: read_curve(&fields, k); break;
    case ALG_X25519: case ALG_ED25519:
        k->point = pgp_rd_bytes(&fields, 32);
        k->curve = k->algo == ALG_X25519 ? CV_X25519 : CV_ED25519;
        break;
    case 16: case 17: for (int i = 0; i < (k->algo == 16 ? 3 : 4); i++) pgp_rd_mpi(&fields); break; // ElGamal, DSA: known by name only
    default: if (secret && k->ver == 4) return false; fields.p = fields.end;
    }
    if (fields.bad) return false;
    if (k->ver == 4) r.p = fields.p;
    else if (pgp_rd_left(&fields)) return false;
    if (!secret && pgp_rd_left(&r)) return false;
    k->pub = (Bytes){body.p, (size_t)(r.p - body.p)};
    if (k->pub.n > 65535) return false;
    if (secret) k->secret = (Bytes){r.p, pgp_rd_left(&r)};
    Hash h;
    hash_init(&h, k->ver == 6 ? 256 : 160);
    pgp_key_hash(&h, k);
    k->fpr_n = (size_t)hash_end(&h, k->fpr);
    memcpy(k->id, k->ver == 6 ? k->fpr : k->fpr + 12, 8);
    return true;
}
void pgp_key_hash(Hash *h, const PgpKey *k) {
    size_t n = k->pub.n;
    u8 head[5] = {0x99, (u8)(n >> 8), (u8)n};
    if (k->ver == 6) { head[0] = 0x9B; for (int i = 0; i < 4; i++) head[1 + i] = (u8)(n >> (24 - 8 * i)); }
    hash_add(h, head, k->ver == 6 ? 5 : 3);
    hash_add(h, k->pub.p, n);
}
bool pgp_key_strong(const PgpKey *k) {
    if (k->algo <= ALG_RSA_S) return k->n.n >= 256 && k->n.n <= 1024 && k->e.n;
    return k->curve != CV_NONE;
}
static bool can_sign(const PgpKey *k) { return k->algo == ALG_RSA || k->algo == ALG_RSA_S || k->algo == ALG_ECDSA || k->algo == ALG_EDDSA || k->algo == ALG_ED25519; }
static bool can_encrypt(const PgpKey *k) { return k->algo == ALG_RSA || k->algo == ALG_RSA_E || k->algo == ALG_ECDH || k->algo == ALG_X25519; }

// ── Its secret part ─────────────────────────────────────────────
bool pgp_key_has_secret(const PgpKey *k) {
    if (!k->secret.n) return false;
    u8 usage = k->secret.p[0];
    // GnuPG writes a specifier of its own where the key is on a card or was left out
    if (usage == 254 || usage == 255) return k->secret.n > 3 && k->secret.p[2] <= 4;
    return !usage || usage == 253;
}
static bool secret_fields(const PgpKey *k, const u8 *p, size_t n, Secret *out) {
    Rd r = pgp_rd_of(p, n);
    if (k->algo <= ALG_RSA_S) {
        Bytes d = pgp_rd_mpi(&r);
        for (int i = 0; i < 3; i++) pgp_rd_mpi(&r); // p, q, u
        if (r.bad || pgp_rd_left(&r) || !d.n || d.n > sizeof out->d) return false;
        memcpy(out->d, d.p, out->n = d.n);
        return true;
    }
    size_t want = k->curve == CV_P384 ? 48 : 32;
    bool raw = k->algo == ALG_X25519 || k->algo == ALG_ED25519;
    Bytes v = raw ? pgp_rd_bytes(&r, 32) : pgp_rd_mpi(&r);
    if (r.bad || pgp_rd_left(&r) || v.n > want || k->curve == CV_NONE) return false;
    memset(out->d, 0, want);
    memcpy(out->d + want - v.n, v.p, v.n);
    if (k->curve == CV_X25519 && !raw) // written the other way round
        for (int i = 0; i < 16; i++) { u8 t = out->d[i]; out->d[i] = out->d[31 - i]; out->d[31 - i] = t; }
    out->n = want;
    // The two halves must belong together, or a changed public half would betray the secret one
    u8 pub[97];
    bool ok = true;
    if (k->curve == CV_ED25519) ed25519_public(pub, out->d);
    else if (k->curve == CV_X25519) x25519_base(pub, out->d);
    else ok = ec_public(k->curve == CV_P256 ? EC_P256 : EC_P384, pub, out->d);
    return ok && ct_equal(pub, k->point.p, k->point.n);
}
// The secret fields as they stand in the packet, without lock and check sum
Unlock pgp_key_plain(const PgpKey *k, bool sub, const char *pass, Buf *out) {
    if (!pgp_key_has_secret(k)) return UNLOCK_NONE;
    Rd r = pgp_rd_of(k->secret.p, k->secret.n);
    u32 usage = pgp_rd_be(&r, 1);
    if (!usage) {
        size_t n = pgp_rd_left(&r), sum = 0;
        if (k->ver == 4) { // two bytes of sum
            if (n < 2) return UNLOCK_NONE;
            n -= 2;
            for (size_t i = 0; i < n; i++) sum += r.p[i];
            if ((sum & 0xFFFF) != ((u32)r.p[n] << 8 | r.p[n + 1])) return UNLOCK_NONE;
        }
        buf_add(out, r.p, n);
        return UNLOCK_OK;
    }
    if (k->ver == 6) pgp_rd_be(&r, 1);
    int sym = (int)pgp_rd_be(&r, 1), aead = usage == 253 ? (int)pgp_rd_be(&r, 1) : 0, bits = pgp_cipher_bits(sym);
    if (k->ver == 6) pgp_rd_be(&r, 1);
    Bytes spec, iv;
    if (!pgp_s2k_read(&r, &spec) || !bits || (usage == 253 && !pgp_aead_nonce(aead)) || (usage != 253 && spec.p[0] == 4)) return UNLOCK_NONE;
    iv = pgp_rd_bytes(&r, usage == 253 ? (size_t)pgp_aead_nonce(aead) : 16);
    size_t n = pgp_rd_left(&r), tail = usage == 253 ? 16 : usage == 254 ? 20 : 2;
    if (r.bad || n < tail) return UNLOCK_NONE;
    if (!pass) return UNLOCK_NEEDS_PASS;
    u8 key[32];
    if (!pgp_s2k_key(spec, pass, key, (size_t)bits / 8)) return UNLOCK_NONE;
    u8 *t = xmalloc(n);
    bool ok;
    Aes a;
    if (usage == 253) {
        u8 kek[32], info[4] = {(u8)(0xC0 | (sub ? PKT_SECSUB : PKT_SECKEY)), (u8)k->ver, (u8)sym, (u8)aead}, prk[32];
        hkdf_extract(256, NULL, 0, key, (size_t)bits / 8, prk);
        hkdf_expand(256, prk, info, 4, kek, (size_t)bits / 8);
        aes_init(&a, kek, bits);
        Buf aad = {0};
        buf_ch(&aad, (char)info[0]);
        buf_add(&aad, k->pub.p, k->pub.n);
        ok = pgp_aead_open(aead, &a, iv.p, aad.p, aad.n, r.p, n - 16, r.p + n - 16, t);
        buf_free(&aad);
        wipe(kek, sizeof kek);
        wipe(prk, sizeof prk);
    } else {
        aes_init(&a, key, bits);
        pgp_cfb_decrypt(&a, iv.p, r.p, t, n);
        if (usage == 254) {
            Hash h;
            u8 sum[20];
            hash_init(&h, 160);
            hash_add(&h, t, n - 20);
            hash_end(&h, sum);
            ok = ct_equal(sum, t + n - 20, 20);
        } else {
            u32 sum = 0;
            for (size_t i = 0; i < n - 2; i++) sum += t[i];
            ok = (sum & 0xFFFF) == ((u32)t[n - 2] << 8 | t[n - 1]);
        }
    }
    if (ok) buf_add(out, t, n - tail);
    wipe(t, n);
    wipe(key, sizeof key);
    wipe(&a, sizeof a);
    free(t);
    return ok ? UNLOCK_OK : UNLOCK_WRONG_PASS;
}
Unlock pgp_key_unlock(const PgpKey *k, bool sub, const char *pass, Secret *out) {
    Buf t = {.secret = true};
    out->n = 0;
    Unlock u = pgp_key_plain(k, sub, pass, &t);
    if (u == UNLOCK_OK && !secret_fields(k, (u8 *)t.p, t.n, out)) u = UNLOCK_NONE;
    buf_free(&t);
    return u;
}
// A whole secret key packet. v4 is locked the way GnuPG can read, v6 with Argon2id and OCB
void pgp_key_secret_put(Bytes pub, bool sub, const Buf *plain, const char *pass, Buf *out) {
    bool v6 = pub.p[0] == 6;
    buf_add(out, pub.p, pub.n);
    if (!pass || !*pass) {
        u32 sum = 0;
        for (size_t i = 0; i < plain->n; i++) sum += (u8)plain->p[i];
        pgp_put_be(out, 0, 1);
        buf_add(out, plain->p, plain->n);
        if (!v6) pgp_put_be(out, sum & 0xFFFF, 2);
        return;
    }
    size_t n = plain->n;
    u8 *t = xmalloc(n + 20), key[32], iv[16], tag[16];
    memcpy(t, plain->p, n);
    random_bytes(iv, sizeof iv);
    Aes a;
    if (v6) {
        u8 spec[20] = {4}, prk[32], kek[32], info[4] = {(u8)(0xC0 | (sub ? PKT_SECSUB : PKT_SECKEY)), 6, 9, AEAD_OCB};
        random_bytes(spec + 1, 16);
        spec[17] = 3; spec[18] = 4; spec[19] = 16; // 64 MB, three times
        pgp_s2k_key((Bytes){spec, 20}, pass, key, 32);
        hkdf_extract(256, NULL, 0, key, 32, prk);
        hkdf_expand(256, prk, info, 4, kek, 32);
        aes_init(&a, kek, 256);
        Buf aad = {0};
        buf_ch(&aad, (char)info[0]);
        buf_add(&aad, pub.p, pub.n);
        pgp_aead_seal(AEAD_OCB, &a, iv, aad.p, aad.n, t, n, t, tag);
        buf_free(&aad);
        buf_add(out, (u8[]){253, 3 + 20 + 15, 9, AEAD_OCB, 20}, 5);
        buf_add(out, spec, 20);
        buf_add(out, iv, 15);
        buf_add(out, t, n);
        buf_add(out, tag, 16);
        wipe(prk, sizeof prk);
        wipe(kek, sizeof kek);
    } else {
        u8 spec[11] = {3, 8};
        random_bytes(spec + 2, 8);
        spec[10] = 0xFF; // 65 million bytes to hash
        Hash h;
        hash_init(&h, 160);
        hash_add(&h, t, n);
        hash_end(&h, t + n);
        pgp_s2k_key((Bytes){spec, 11}, pass, key, 32);
        aes_init(&a, key, 256);
        pgp_cfb_encrypt(&a, iv, t, t, n + 20);
        buf_add(out, (u8[]){254, 9}, 2);
        buf_add(out, spec, 11);
        buf_add(out, iv, 16);
        buf_add(out, t, n + 20);
    }
    wipe(t, n);
    wipe(key, sizeof key);
    wipe(&a, sizeof a);
    free(t);
}

// ── Signatures: reading and checking ────────────────────────────
static void subpackets(Sig *s, Bytes area, bool hashed) {
    Rd r = pgp_rd_of(area.p, area.n);
    while (pgp_rd_left(&r) && !r.bad) {
        size_t n = pgp_rd_be(&r, 1);
        if (n >= 192 && n < 255) n = ((n - 192) << 8) + pgp_rd_be(&r, 1) + 192;
        else if (n == 255) n = pgp_rd_be(&r, 4);
        Bytes b = pgp_rd_bytes(&r, n);
        if (r.bad || !b.n) { s->critical_unknown = true; return; }
        int type = b.p[0] & 127;
        bool critical = b.p[0] >> 7;
        Rd v = pgp_rd_of(b.p + 1, b.n - 1);
        // Outside the hashed area anyone could have written it: only hints on who signed, and what proves itself
        if (type == 16) { Bytes id = pgp_rd_bytes(&v, 8); if (id.n) { memcpy(s->issuer, id.p, 8); s->has_issuer = true; } continue; }
        if (type == 33) { u32 ver = pgp_rd_be(&v, 1); s->issuer_fpr = pgp_rd_bytes(&v, ver == 4 ? 20 : ver == 6 ? 32 : 0); continue; }
        if (type == 32) { s->embedded = pgp_rd_bytes(&v, pgp_rd_left(&v)); continue; }
        if (!hashed) continue;
        switch (type) {
        case 2: s->created = pgp_rd_be(&v, 4); break;
        case 3: s->expires_in = pgp_rd_be(&v, 4); break;
        case 9: s->key_expires_in = pgp_rd_be(&v, 4); break;
        case 11: s->pref_sym = pgp_rd_bytes(&v, pgp_rd_left(&v)); break;
        case 25: s->primary_uid = pgp_rd_be(&v, 1); break;
        case 27: s->flags = pgp_rd_left(&v) ? (int)pgp_rd_be(&v, 1) : 0; break;
        case 29: s->reason = (int)pgp_rd_be(&v, 1); break;
        case 30: s->seipd2 = pgp_rd_left(&v) && pgp_rd_be(&v, 1) & 8; break;
        case 35:
            pgp_rd_be(&v, 1);
            if (s->n_recipients < COUNT(s->recipients)) s->recipients[s->n_recipients++] = pgp_rd_bytes(&v, pgp_rd_left(&v));
            break;
        case 39: s->pref_aead = pgp_rd_bytes(&v, pgp_rd_left(&v)); break;
        case 4: case 5: case 7: case 21: case 22: case 23: case 24: case 26: case 28: case 31: case 34: break;
        default: s->critical_unknown |= critical;
        }
        s->critical_unknown |= v.bad;
    }
}
bool pgp_sig_parse(Bytes body, Sig *s) {
    *s = (Sig){.flags = -1, .reason = -1};
    Rd r = pgp_rd_of(body.p, body.n);
    s->ver = (int)pgp_rd_be(&r, 1);
    if (s->ver != 4 && s->ver != 6) return false;
    s->type = (int)pgp_rd_be(&r, 1);
    s->algo = (int)pgp_rd_be(&r, 1);
    s->hash = (int)pgp_rd_be(&r, 1);
    int wide = s->ver == 6 ? 4 : 2;
    Bytes hashed = pgp_rd_bytes(&r, pgp_rd_be(&r, wide));
    s->head = (Bytes){body.p, (size_t)(r.p - body.p)};
    Bytes loose = pgp_rd_bytes(&r, pgp_rd_be(&r, wide));
    Bytes left = pgp_rd_bytes(&r, 2);
    if (left.n) memcpy(s->left, left.p, 2);
    if (s->ver == 6) s->salt = pgp_rd_bytes(&r, pgp_rd_be(&r, 1));
    if (r.bad) return false;
    s->mpis = (Bytes){r.p, pgp_rd_left(&r)};
    s->hashed = hashed;
    s->loose = loose;
    if (s->ver == 6 && (int)s->salt.n != (s->hash == 8 ? 16 : s->hash == 9 ? 24 : s->hash == 10 ? 32 : (int)s->salt.n)) return false;
    subpackets(s, loose, false);
    subpackets(s, hashed, true);
    if (s->issuer_fpr.n) { memcpy(s->issuer, s->issuer_fpr.p + (s->issuer_fpr.n == 20 ? 12 : 0), 8); s->has_issuer = true; }
    return s->created != 0; // the one subpacket that must be there
}
bool pgp_sig_begin(const Sig *s, Hash *h) {
    int kind = pgp_hash(s->hash);
    if (!kind) return false;
    hash_init(h, kind);
    hash_add(h, s->salt.p, s->salt.n);
    return true;
}
static void sig_trailer(Hash *h, int ver, Bytes head) {
    u8 t[6] = {(u8)ver, 0xFF, (u8)(head.n >> 24), (u8)(head.n >> 16), (u8)(head.n >> 8), (u8)head.n};
    hash_add(h, head.p, head.n);
    hash_add(h, t, 6);
}
static bool native_64(Bytes r, Bytes s, u8 out[64]) {
    if (r.n > 32 || s.n > 32) return false;
    memset(out, 0, 64);
    memcpy(out + 32 - r.n, r.p, r.n);
    memcpy(out + 64 - s.n, s.p, s.n);
    return true;
}
bool pgp_sig_check(const Sig *s, Hash h, const PgpKey *k) {
    u8 sum[64], native[64];
    if (s->algo != k->algo || s->ver != k->ver || !can_sign(k)) return false;
    sig_trailer(&h, s->ver, s->head);
    size_t hn = (size_t)hash_end(&h, sum);
    Rd r = pgp_rd_of(s->mpis.p, s->mpis.n);
    if (memcmp(sum, s->left, 2)) return false;
    if (k->algo == ALG_ED25519) {
        Bytes v = pgp_rd_bytes(&r, 64);
        return !r.bad && !pgp_rd_left(&r) && hn >= 32 && ed25519_verify(v.p, sum, hn, k->point.p);
    }
    if (k->algo <= ALG_RSA_S) {
        Bytes v = pgp_rd_mpi(&r);
        if (r.bad || pgp_rd_left(&r) || !k->n.n || k->n.n > 1024 || v.n > k->n.n) return false;
        u8 full[1024] = {0};
        memcpy(full + k->n.n - v.n, v.p, v.n);
        return rsa_verify_pkcs1(k->n.p, k->n.n, k->e.p, k->e.n, (int)hn * 8, sum, full, k->n.n);
    }
    Bytes a = pgp_rd_mpi(&r), b = pgp_rd_mpi(&r);
    if (r.bad || pgp_rd_left(&r) || k->curve == CV_NONE) return false;
    if (k->algo == ALG_EDDSA) return native_64(a, b, native) && ed25519_verify(native, sum, hn, k->point.p);
    if (a.n > 48 || b.n > 48) return false;
    Buf der = {0};
    pgp_ecdsa_to_der(a, b, &der);
    bool ok = ecdsa_verify(k->curve == CV_P256 ? EC_P256 : EC_P384, sum, hn, k->point.p, k->point.n, (u8 *)der.p, der.n);
    buf_free(&der);
    return ok;
}
// Over a letter SHA-1 gets a warning of its own (judge in pgp.c), not the word that somebody changed it. But what holds a
// key together has to be sound: programs that make Ed25519 keys never needed SHA-1 (RFC 9580, 5.2.3)
static bool weak_bind(const Sig *s, const PgpKey *k) { return s->hash == 2 && (k->algo == ALG_EDDSA || s->created >= 1675209600); } // February 2023
bool pgp_sig_by(const Sig *s, const PgpKey *k) {
    if (s->issuer_fpr.n) return s->issuer_fpr.n == k->fpr_n && !memcmp(s->issuer_fpr.p, k->fpr, k->fpr_n);
    return s->has_issuer && !memcmp(s->issuer, k->id, 8);
}

// ── Signatures: making ──────────────────────────────────────────
void pgp_subpacket(Buf *b, int type, const void *p, size_t n) {
    if (n + 1 < 192) buf_ch(b, (char)(n + 1));
    else { buf_ch(b, (char)255); pgp_put_be(b, n + 1, 4); }
    buf_ch(b, (char)type);
    buf_add(b, p, n);
}
void pgp_sigmake_begin(SigMaker *m, const PgpKey *k, int type) { // SHA-256, but GnuPG wants no hash shorter than the curve
    *m = (SigMaker){.type = type, .key = k, .hash = k->curve == CV_P384 ? 9 : 8};
    hash_init(&m->h, pgp_hash(m->hash));
    if (k->ver != 6) return;
    m->salt_n = m->hash == 9 ? 24 : 16;
    random_bytes(m->salt, m->salt_n);
    hash_add(&m->h, m->salt, m->salt_n);
}
bool pgp_sigmake_end(SigMaker *m, const Secret *s, i64 now, const Buf *subs, Buf *out) {
    const PgpKey *k = m->key;
    Buf area = {0}, head = {0}, der = {0};
    u8 t[4] = {(u8)(now >> 24), (u8)(now >> 16), (u8)(now >> 8), (u8)now}, who[33] = {(u8)k->ver}, sum[64], sig[1024];
    pgp_subpacket(&area, 2 | 128, t, 4);
    memcpy(who + 1, k->fpr, k->fpr_n);
    pgp_subpacket(&area, 33, who, k->fpr_n + 1);
    if (k->ver == 4) pgp_subpacket(&area, 16, k->id, 8);
    if (subs) buf_add(&area, subs->p, subs->n);
    int wide = k->ver == 6 ? 4 : 2;
    pgp_put_be(&head, (u32)k->ver, 1);
    pgp_put_be(&head, (u32)m->type, 1);
    pgp_put_be(&head, (u32)k->algo, 1);
    pgp_put_be(&head, (u32)m->hash, 1);
    pgp_put_be(&head, area.n, wide);
    buf_add(&head, area.p, area.n);
    Hash h = m->h;
    sig_trailer(&h, k->ver, (Bytes){(u8 *)head.p, head.n});
    size_t hn = (size_t)hash_end(&h, sum), start = out->n;
    buf_add(out, head.p, head.n);
    pgp_put_be(out, 0, wide);
    buf_add(out, sum, 2);
    if (k->ver == 6) { pgp_put_be(out, m->salt_n, 1); buf_add(out, m->salt, m->salt_n); }
    bool ok = s->n != 0;
    if (ok && k->algo <= ALG_RSA_S) {
        ok = pgp_rsa_sign_pkcs1(k->n, (Bytes){s->d, s->n}, (int)hn * 8, sum, sig);
        pgp_put_mpi(out, sig, k->n.n);
    } else if (ok && (k->algo == ALG_EDDSA || k->algo == ALG_ED25519)) {
        ed25519_sign(sig, sum, hn, s->d, k->point.p);
        if (k->algo == ALG_ED25519) buf_add(out, sig, 64);
        else { pgp_put_mpi(out, sig, 32); pgp_put_mpi(out, sig + 32, 32); }
    } else if (ok) {
        Bytes a, b;
        ok = k->algo == ALG_ECDSA && ecdsa_sign(k->curve == CV_P256 ? EC_P256 : EC_P384, sum, hn, s->d, &der) && pgp_ecdsa_from_der((u8 *)der.p, der.n, &a, &b);
        if (ok) { pgp_put_mpi(out, a.p, a.n); pgp_put_mpi(out, b.p, b.n); }
    }
    // A signature that does not check out would betray the key (a fault, or numbers that do not belong together)
    Sig made;
    ok = ok && pgp_sig_parse((Bytes){(u8 *)out->p + start, out->n - start}, &made) && pgp_sig_check(&made, m->h, k);
    if (!ok) out->n = start;
    buf_free(&area);
    buf_free(&head);
    buf_free(&der);
    return ok;
}

// ── Certificates ────────────────────────────────────────────────
static bool is_key(int tag) { return tag == PKT_SECKEY || tag == PKT_PUBKEY || tag == PKT_SECSUB || tag == PKT_PUBSUB; }
static bool is_secret(int tag) { return tag == PKT_SECKEY || tag == PKT_SECSUB; }
void pgp_cert_free(PgpCert *c) {
    if (!c) return;
    for (int i = 0; i < c->c.n; i++) vec_free(&c->c.v[i].sigs);
    vec_free(&c->c);
    buf_free(&c->raw);
    free(c);
}
PgpCert *pgp_cert_read(Rd *r, bool *more) {
    PgpCert *c = xcalloc(1, sizeof *c);
    c->raw.secret = true;
    const u8 *start = NULL, *end;
    Pkt k;
    for (Rd at = *r;;) { // from one primary key up to the next
        end = at.p;
        if (!pgp_pkt_next(&at, &k)) { r->bad |= at.bad; break; }
        pgp_pkt_free(&k);
        if (k.tag != PKT_SECKEY && k.tag != PKT_PUBKEY) continue;
        if (start) break;
        start = end;
    }
    r->p = r->bad ? r->end : end;
    *more = pgp_rd_left(r) > 0;
    if (!start) { pgp_cert_free(c); return NULL; }
    buf_add(&c->raw, start, (size_t)(end - start));
    Rd in = pgp_rd_of(c->raw.p, c->raw.n);
    Comp *on = NULL;
    while (pgp_pkt_next(&in, &k)) {
        if (k.own.p) { pgp_pkt_free(&k); on = NULL; continue; }
        Sig s;
        if (k.tag == PKT_SIG) {
            // What others say about this key is not kept: it grows without end and we do not use it
            if (on && on->sigs.n < MAX_SIGS && pgp_sig_parse(k.body, &s) && (!s.has_issuer || pgp_sig_by(&s, &c->c.v[0].key))) vec_push(&on->sigs, k.body);
            continue;
        }
        if (k.tag == PKT_TRUST || k.tag == PKT_MARKER || k.tag == PKT_PADDING) continue;
        on = NULL;
        Comp x = {.tag = k.tag, .body = k.body};
        bool ok = is_key(k.tag) ? pgp_key_parse(k.body, is_secret(k.tag), &x.key) : k.tag == PKT_UID || k.tag == PKT_UATTR;
        if (!c->c.n && !ok) break;
        if (!ok || c->c.n >= MAX_COMPS) continue;
        vec_push(&c->c, x);
        on = &c->c.v[c->c.n - 1];
    }
    if (c->c.n) return c;
    pgp_cert_free(c);
    return NULL;
}
void pgp_comp_write(const Comp *x, bool secret, Buf *out) {
    if (is_secret(x->tag) && !secret) pgp_pkt_put(out, x->tag == PKT_SECKEY ? PKT_PUBKEY : PKT_PUBSUB, x->key.pub.p, x->key.pub.n);
    else pgp_pkt_put(out, x->tag, x->body.p, x->body.n);
    for (int i = 0; i < x->sigs.n; i++) pgp_pkt_put(out, PKT_SIG, x->sigs.v[i].p, x->sigs.v[i].n);
}
void pgp_cert_write(const PgpCert *c, bool secret, Buf *out) { for (int i = 0; i < c->c.n; i++) pgp_comp_write(&c->c.v[i], secret, out); }
static bool same_bytes(Bytes a, Bytes b) { return a.n == b.n && !memcmp(a.p, b.p, a.n); }
static bool same_comp(const Comp *a, const Comp *b) {
    if (is_key(a->tag) != is_key(b->tag)) return false;
    return is_key(a->tag) ? same_bytes(a->key.pub, b->key.pub) : a->tag == b->tag && same_bytes(a->body, b->body);
}
PgpCert *pgp_cert_merge(const PgpCert *a, const PgpCert *b) {
    Buf out = {.secret = true};
    for (int i = 0; i < a->c.n; i++) {
        const Comp *x = &a->c.v[i], *y = NULL;
        for (int k = 0; k < b->c.n && !y; k++) if (same_comp(x, &b->c.v[k])) y = &b->c.v[k];
        const Comp *main = y && pgp_key_has_secret(&y->key) && !pgp_key_has_secret(&x->key) ? y : x;
        pgp_pkt_put(&out, main->tag, main->body.p, main->body.n);
        for (int k = 0; y && k < y->sigs.n; k++) pgp_pkt_put(&out, PKT_SIG, y->sigs.v[k].p, y->sigs.v[k].n);
        for (int k = 0; k < x->sigs.n; k++) {
            bool there = false;
            for (int j = 0; y && j < y->sigs.n; j++) there |= same_bytes(x->sigs.v[k], y->sigs.v[j]);
            if (!there) pgp_pkt_put(&out, PKT_SIG, x->sigs.v[k].p, x->sigs.v[k].n);
        }
    }
    for (int i = 0; i < b->c.n; i++) {
        bool there = false;
        for (int k = 0; k < a->c.n; k++) there |= same_comp(&b->c.v[i], &a->c.v[k]);
        if (!there) pgp_comp_write(&b->c.v[i], true, &out);
    }
    Rd r = pgp_rd_of(out.p, out.n);
    bool more;
    PgpCert *c = pgp_cert_read(&r, &more);
    buf_free(&out);
    return c;
}

// ── What the signatures on a certificate say ────────────────────
static bool self_ok(const PgpCert *c, const Comp *x, const Sig *s) {
    Hash h;
    const PgpKey *primary = &c->c.v[0].key;
    if (s->critical_unknown || !pgp_sig_begin(s, &h)) return false;
    pgp_key_hash(&h, primary);
    if (x != &c->c.v[0] && is_key(x->tag)) pgp_key_hash(&h, &x->key);
    else if (!is_key(x->tag)) {
        u8 head[5] = {x->tag == PKT_UID ? 0xB4 : 0xD1, (u8)(x->body.n >> 24), (u8)(x->body.n >> 16), (u8)(x->body.n >> 8), (u8)x->body.n};
        hash_add(&h, head, 5);
        hash_add(&h, x->body.p, x->body.n);
    }
    return !weak_bind(s, primary) && pgp_sig_check(s, h, primary);
}
// A subkey that signs must say itself that it belongs to this key, or it could be somebody else's
static bool signed_back(const PgpCert *c, const Comp *x, const Sig *bind) {
    Sig s;
    Hash h;
    if (!bind->embedded.n || !pgp_sig_parse(bind->embedded, &s) || s.type != 0x19 || s.critical_unknown || !pgp_sig_begin(&s, &h)) return false;
    pgp_key_hash(&h, &c->c.v[0].key);
    pgp_key_hash(&h, &x->key);
    return !weak_bind(&s, &x->key) && pgp_sig_check(&s, h, &x->key);
}
static void take_key(PgpKey *k, const Sig *s) {
    k->bound = true;
    if (s->flags >= 0) k->flags = s->flags;
    k->expires = s->key_expires_in ? (i64)k->created + s->key_expires_in : 0;
}
static void take_prefs(PgpCert *c, const Sig *s) {
    c->seipd2 = s->seipd2;
    c->aes256 = s->pref_sym.n && memchr(s->pref_sym.p, 9, s->pref_sym.n);
    c->ocb256 = false;
    for (size_t i = 0; i + 1 < s->pref_aead.n; i += 2) c->ocb256 |= s->pref_aead.p[i] == 9 && s->pref_aead.p[i + 1] == AEAD_OCB;
}
void pgp_show_name(Bytes id, char *out, size_t max) { // as it is, without what could play tricks on a screen
    const char *p = (const char *)id.p, *end = p + id.n;
    size_t at = 0;
    while (p < end && at + 5 < max) {
        u32 cp = utf8_next(&p, end);
        if (cp < 0x20 || (cp >= 0x7F && cp < 0xA0) || (cp >= 0x200E && cp <= 0x200F) || (cp >= 0x2028 && cp <= 0x202E) || (cp >= 0x2066 && cp <= 0x2069)) continue;
        at += (size_t)utf8_put(out + at, cp);
    }
    out[at] = 0;
}
void pgp_cert_judge(PgpCert *c, i64 now) {
    PgpKey *primary = &c->c.v[0].key;
    Sig best, direct, s;
    bool have_direct = false, have_uid = false;
    int named = -1;
    c->name[0] = 0;
    for (int i = 0; i < c->c.n; i++) {
        Comp *x = &c->c.v[i];
        bool sub = i && is_key(x->tag), found = false;
        i64 revoked = 0;
        for (int k = 0; k < x->sigs.n; k++) {
            if (!pgp_sig_parse(x->sigs.v[k], &s)) continue;
            bool revokes = s.type == (!i ? 0x20 : sub ? 0x28 : 0x30);
            bool binds = !i ? s.type == 0x1F : sub ? s.type == 0x18 : s.type >= 0x10 && s.type <= 0x13;
            if ((!revokes && !binds) || s.created > now + 86400) continue;
            if (binds && ((s.expires_in && s.created + s.expires_in <= now) || (found && s.created <= best.created))) continue;
            if (!self_ok(c, x, &s)) continue;
            if (binds) { best = s; found = true; x->bind = x->sigs.v[k]; continue; }
            if (i && !sub) { revoked = MAX(revoked, s.created); continue; }
            int how = s.reason >= 1 && s.reason <= 3 && s.reason != 2 ? 1 : 2; // replaced or retired; everything else means danger
            if (how > x->key.revoked || (how == x->key.revoked && s.created < x->key.revoked_at)) x->key.revoked_at = s.created;
            x->key.revoked = MAX(x->key.revoked, how);
        }
        if (is_key(x->tag)) x->key.flags = (can_sign(&x->key) ? CAN_SIGN | (i ? 0 : CAN_CERTIFY) : 0) | (can_encrypt(&x->key) ? CAN_ENCRYPT : 0);
        if (!i) { if (found) { direct = best; have_direct = true; } continue; }
        if (!found) continue;
        if (sub) {
            take_key(&x->key, &best);
            if (x->key.flags & CAN_SIGN && !signed_back(c, x, &best)) x->key.flags &= ~CAN_SIGN;
            continue;
        }
        x->valid = !revoked || revoked < best.created;
        x->since = best.created;
        x->primary = best.primary_uid;
        if (!x->valid || x->tag != PKT_UID) continue;
        const Comp *old = named >= 0 ? &c->c.v[named] : NULL;
        if (old && (old->primary > x->primary || (old->primary == x->primary && (!x->primary || old->since >= x->since)))) continue;
        named = i;
        have_uid = true;
        // The key's own properties are in the signature on its main user id
        if (primary->ver == 4) { take_key(primary, &best); take_prefs(c, &best); }
    }
    if (have_direct && (primary->ver == 6 || !have_uid)) { take_key(primary, &direct); take_prefs(c, &direct); }
    if (named >= 0) pgp_show_name(c->c.v[named].body, c->name, sizeof c->name);
    // Some programs keep the name and the address in user ids of their own
    for (int i = 0; i < c->c.n && c->name[0] && !strchr(c->name, '@'); i++) {
        const Comp *x = &c->c.v[i];
        char t[200];
        if (x->tag != PKT_UID || !x->valid || !memchr(x->body.p, '@', x->body.n) || strlen(c->name) > 40) continue;
        pgp_show_name(x->body, t, sizeof t);
        snprintf(c->name + strlen(c->name), sizeof c->name - strlen(c->name), *t == '<' ? " %s" : " <%s>", t);
    }
    if (!c->name[0]) pgp_hex_of(primary->id, 8, c->name, sizeof c->name);
}
bool pgp_key_good(const PgpCert *c, const PgpKey *k, i64 at) {
    const PgpKey *both[2] = {&c->c.v[0].key, k};
    for (int i = 0; i < 2; i++) {
        const PgpKey *x = both[i];
        if (!x->bound || x->revoked == 2 || (x->revoked && x->revoked_at <= at) || (x->expires && x->expires <= at)) return false;
        if ((i64)x->created > at + 86400) return false;
    }
    return true;
}
const PgpKey *pgp_cert_key(const PgpCert *c, int flags, bool secret, i64 now) {
    const PgpKey *best = NULL;
    for (int i = c->c.n - 1; i >= 0; i--) { // a subkey before the primary key, a newer one before an older one
        const PgpKey *k = &c->c.v[i].key;
        if (!is_key(c->c.v[i].tag) || !(k->flags & flags) || !pgp_key_strong(k) || (secret && !pgp_key_has_secret(k)) || !pgp_key_good(c, k, now)) continue;
        if (flags & CAN_ENCRYPT ? !can_encrypt(k) : !can_sign(k)) continue;
        if (!best || (i && k->created > best->created)) best = k;
    }
    return best;
}
bool pgp_cert_is_secret(const PgpCert *c) {
    for (int i = 0; i < c->c.n; i++) if (is_key(c->c.v[i].tag) && pgp_key_has_secret(&c->c.v[i].key)) return true;
    return false;
}
bool pgp_cert_has_email(const PgpCert *c, const char *email) {
    size_t n = strlen(email);
    for (int i = 0; n && i < c->c.n; i++) {
        const Comp *x = &c->c.v[i];
        if (x->tag != PKT_UID || !x->valid) continue;
        // "Name <address>", or an address alone
        const char *p = (const char *)x->body.p, *end = p + x->body.n;
        if (end > p && end[-1] == '>') {
            const char *lt = memrchr(p, '<', x->body.n);
            if (!lt) continue;
            p = lt + 1;
            end--;
        }
        if ((size_t)(end - p) == n && !strncasecmp(p, email, n)) return true;
    }
    return false;
}
