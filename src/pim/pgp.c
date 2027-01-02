// OpenPGP messages: opening, signing, encrypting. Nothing decrypted leaves this
// file before its integrity code was checked, and only one message with nothing
// around it is accepted, so that no unsigned text can pass as signed.
#include "pim/pgp_int.h"
#include <time.h>

typedef struct {
    const Ring *ring;
    const char *pass;
    CryptoResult *out;
    char from[320];
    bool has_headers;          // of the letter: then its sender must be the signer
    const PgpCert *opened_by;  // whose key decrypted it
    PgpCert *peer;             // what Autocrypt says is the sender's key
    Buf text;                  // of the literal packet
    bool have_text;
    Vec(Bytes) sigs;
    Vec(Buf) keep;             // unpacked layers: sigs and text point into them
} Open;

#define say(r, ...) CRYPT_TELL(r, WHY_OTHER, __VA_ARGS__)

// ── Session keys ────────────────────────────────────────────────
static bool ecdh_kek(const PgpKey *k, const u8 *shared, size_t sn, Aes *kek) { // RFC 9580, 11.5
    int kind = pgp_hash(k->kdf_hash), bits = pgp_cipher_bits(k->kdf_sym);
    if (kind < 256 || !bits) return false;
    u8 sum[64];
    Hash h;
    hash_init(&h, kind);
    hash_add(&h, "\0\0\0\1", 4);
    hash_add(&h, shared, sn);
    hash_add(&h, &(u8){(u8)k->oid.n}, 1);
    hash_add(&h, k->oid.p, k->oid.n);
    hash_add(&h, (u8[]){ALG_ECDH, 3, 1, (u8)k->kdf_hash, (u8)k->kdf_sym}, 5);
    hash_add(&h, "Anonymous Sender    ", 20);
    hash_add(&h, k->fpr, k->fpr_n);
    hash_end(&h, sum);
    aes_init(kek, sum, bits);
    wipe(sum, sizeof sum);
    return true;
}
static void x25519_kek(const u8 eph[32], const u8 *point, const u8 shared[32], Aes *kek) { // the new kind, 11.6
    u8 ikm[96], prk[32], key[16];
    memcpy(ikm, eph, 32);
    memcpy(ikm + 32, point, 32);
    memcpy(ikm + 64, shared, 32);
    hkdf_extract(256, NULL, 0, ikm, 96, prk);
    hkdf_expand(256, prk, "OpenPGP X25519", 14, key, 16);
    aes_init(kek, key, 128);
    wipe(ikm, sizeof ikm);
    wipe(prk, sizeof prk);
    wipe(key, sizeof key);
}
static bool agree(const PgpKey *k, const u8 *scalar, const u8 *point, size_t pn, u8 out[48], size_t *n) {
    if (k->curve == CV_X25519) { *n = 32; return pn == 32 && x25519_shared(out, scalar, point); }
    *n = k->curve == CV_P256 ? 32 : 48;
    return (k->curve == CV_P256 || k->curve == CV_P384) && ecdh(k->curve == CV_P256 ? EC_P256 : EC_P384, out, scalar, point, pn);
}
static u32 sum16(const u8 *p, size_t n) { u32 s = 0; while (n--) s += *p++; return s & 0xFFFF; }

// RSA must not say what was wrong with the padding (Bleichenbacher): on failure
// the key is a random one, and the message then fails like any damaged one
static bool rsa_session(const PgpKey *k, const Secret *s, int ver, Rd *r, Session *out) {
    Bytes c = pgp_rd_mpi(r);
    u8 in[1024] = {0}, em[1024], t[35];
    WIPE_AFTER(em); WIPE_AFTER(t);
    if (r->bad || pgp_rd_left(r) || k->n.n < 256 || k->n.n > 1024 || c.n > k->n.n) return false;
    memcpy(in + k->n.n - c.n, c.p, c.n);
    if (!rsa_private(k->n.p, k->n.n, s->d, s->n, in, k->n.n, em)) return false;
    size_t head = ver == 3; // the cipher comes first in the old kind
    random_bytes(out->key, 32);
    u32 sym = 9, len = 32;
    for (u32 n = 16; n <= 32; n += 8) {
        u32 ok = pgp_rsa_unpad_pkcs1(em, k->n.n, t, head + n + 2);
        u32 off = sum16(t + head, n) ^ ((u32)t[head + n] << 8 | t[head + n + 1]);
        if (head) off |= t[0] ^ (n / 8 + 5);
        ok &= ((off | -off) >> 31) - 1;
        for (u32 i = 0; i < n; i++) out->key[i] = (u8)((out->key[i] & ~ok) | (t[head + i] & ok));
        sym = (sym & ~ok) | ((n / 8 + 5) & ok);
        len = (len & ~ok) | (n & ok);
    }
    out->sym = (int)sym;
    out->n = len;
    return true;
}
static bool session_open(const PgpKey *k, const Secret *s, int ver, Rd r, Session *out) {
    r.exact = ver == 6;
    if (k->algo == ALG_RSA || k->algo == ALG_RSA_E) return rsa_session(k, s, ver, &r, out);
    Aes kek;
    u8 shared[48], t[64];
    WIPE_AFTER(kek); WIPE_AFTER(shared); WIPE_AFTER(t);
    size_t sn, n;
    *out = (Session){0};
    if (k->algo == ALG_X25519) {
        Bytes eph = pgp_rd_bytes(&r, 32), w = pgp_rd_bytes(&r, pgp_rd_be(&r, 1));
        if (r.bad || pgp_rd_left(&r) || !w.n) return false;
        if (ver == 3) { out->sym = w.p[0]; w.p++; w.n--; }
        if (w.n > 40 || !agree(k, s->d, eph.p, 32, shared, &sn)) return false;
        x25519_kek(eph.p, k->point.p, shared, &kek);
        n = w.n - 8;
        if (!pgp_key_unwrap(&kek, w.p, w.n, t)) return false;
        memcpy(out->key, t, out->n = n);
    } else if (k->algo == ALG_ECDH) {
        Bytes eph = pgp_rd_mpi(&r), w = pgp_rd_bytes(&r, pgp_rd_be(&r, 1));
        if (r.bad || pgp_rd_left(&r) || w.n < 24 || w.n > sizeof t) return false;
        if (k->curve == CV_X25519) { if (eph.n != 33 || eph.p[0] != 0x40) return false; eph.p++; eph.n--; }
        if (!agree(k, s->d, eph.p, eph.n, shared, &sn) || !ecdh_kek(k, shared, sn, &kek) || !pgp_key_unwrap(&kek, w.p, w.n, t)) return false;
        n = w.n - 8;
        size_t pad = t[n - 1], head = ver == 3;
        if (!pad || pad > n) return false;
        for (size_t i = n - pad; i < n; i++) if (t[i] != pad) return false;
        n -= pad;
        if (n < head + 2 + 16 || n > head + 2 + 32 || sum16(t + head, n - head - 2) != ((u32)t[n - 2] << 8 | t[n - 1])) return false;
        if (head) out->sym = t[0];
        memcpy(out->key, t + head, out->n = n - head - 2);
    } else return false;
    return ver == 6 || pgp_cipher_bits(out->sym) == (int)out->n * 8;
}
static bool session_put(const PgpKey *k, const Session *s, bool v6, bool hidden, Buf *out) {
    Buf b = {0};
    u8 t[48], *m = t, shared[48], eph[97], scalar[48], w[56], sealed[1024];
    size_t n = 0, sn;
    if (v6) {
        pgp_put_be(&b, 6, 1);
        pgp_put_be(&b, hidden ? 0 : k->fpr_n + 1, 1);
        if (!hidden) { pgp_put_be(&b, (u32)k->ver, 1); buf_add(&b, k->fpr, k->fpr_n); }
    } else {
        pgp_put_be(&b, 3, 1);
        buf_add(&b, hidden ? (const u8 *)"\0\0\0\0\0\0\0" : k->id, 8);
        t[n++] = (u8)s->sym;
    }
    pgp_put_be(&b, (u32)k->algo, 1);
    memcpy(t + n, s->key, s->n);
    n += s->n;
    u32 sum = sum16(s->key, s->n);
    t[n++] = (u8)(sum >> 8);
    t[n++] = (u8)sum;
    Aes kek;
    bool ok;
    if (k->algo <= ALG_RSA_S) {
        ok = pgp_rsa_seal_pkcs1(k->n, k->e, t, n, sealed);
        if (ok) pgp_put_mpi(&b, sealed, k->n.n);
    } else {
        size_t pn = 32, wide = k->curve == CV_P384 ? 48 : 32;
        ok = true;
        if (k->curve == CV_X25519) { random_bytes(scalar, 32); x25519_base(eph, scalar); }
        else {
            pn = 2 * wide + 1;
            int tries = 0;
            do random_bytes(scalar, wide); while (!(ok = ec_public(k->curve == CV_P256 ? EC_P256 : EC_P384, eph, scalar)) && ++tries < 100);
        }
        ok = ok && agree(k, scalar, k->point.p, k->point.n, shared, &sn);
        if (ok && k->algo == ALG_X25519) {
            x25519_kek(eph, k->point.p, shared, &kek);
            pgp_key_wrap(&kek, s->key, s->n, w);
            buf_add(&b, eph, 32);
            pgp_put_be(&b, s->n + 8 + !v6, 1);
            if (!v6) pgp_put_be(&b, (u32)s->sym, 1);
            buf_add(&b, w, s->n + 8);
        } else if (ok && (ok = ecdh_kek(k, shared, sn, &kek))) {
            size_t pad = 8 - n % 8;
            memset(m + n, (int)pad, pad);
            n += pad;
            pgp_key_wrap(&kek, m, n, w);
            u8 pt[98] = {0x40};
            memcpy(pt + 1, eph, pn);
            if (k->curve == CV_X25519) pgp_put_mpi(&b, pt, 33); else pgp_put_mpi(&b, eph, pn);
            pgp_put_be(&b, n + 8, 1);
            buf_add(&b, w, n + 8);
        }
    }
    if (ok) pgp_pkt_put(out, PKT_PKESK, b.p, b.n);
    wipe(t, sizeof t); wipe(shared, sizeof shared); wipe(scalar, sizeof scalar); wipe(&kek, sizeof kek);
    buf_free(&b);
    return ok;
}
static bool session_from_pass(Bytes b, const char *pass, Session *out) { // a message locked with a passphrase
    Rd r = pgp_rd_of(b.p, b.n);
    u32 ver = pgp_rd_be(&r, 1);
    u8 key[32], t[33], prk[32], kek[32], iv[16] = {0};
    Bytes spec;
    Aes a;
    WIPE_AFTER(key); WIPE_AFTER(t); WIPE_AFTER(prk); WIPE_AFTER(kek); WIPE_AFTER(a);
    if (ver != 4 && ver != 6) return false;
    if (ver == 6) pgp_rd_be(&r, 1);
    int sym = (int)pgp_rd_be(&r, 1), bits = pgp_cipher_bits(sym), aead = ver == 6 ? (int)pgp_rd_be(&r, 1) : 0;
    if (ver == 6) pgp_rd_be(&r, 1);
    if (!pgp_s2k_read(&r, &spec) || !bits || (ver == 6 && pgp_s2k_weak(spec)) || !pgp_s2k_key(spec, pass, key, (size_t)bits / 8)) return false;
    *out = (Session){.sym = sym, .n = (size_t)bits / 8};
    if (ver == 4) {
        size_t n = pgp_rd_left(&r);
        memcpy(out->key, key, 32);
        if (!n || n > 33) return !n;
        aes_init(&a, key, bits);
        pgp_cfb_decrypt(&a, iv, r.p, t, n);
        out->sym = t[0];
        out->n = n - 1;
        memcpy(out->key, t + 1, n - 1);
        return pgp_cipher_bits(out->sym) == (int)out->n * 8;
    }
    Bytes nonce = pgp_rd_bytes(&r, (size_t)pgp_aead_nonce(aead));
    size_t n = pgp_rd_left(&r);
    if (r.bad || !nonce.n || n < 32 || n > 48) return false;
    const u8 info[4] = {0xC0 | PKT_SKESK, 6, (u8)sym, (u8)aead};
    hkdf_extract(256, NULL, 0, key, (size_t)bits / 8, prk);
    hkdf_expand(256, prk, info, 4, kek, (size_t)bits / 8);
    aes_init(&a, kek, bits);
    out->n = n - 16;
    return pgp_aead_open(aead, &a, nonce.p, info, 4, r.p, n - 16, r.p + n - 16, out->key);
}

// ── Taking a message apart ──────────────────────────────────────
static void damaged(CryptoResult *r) { say(r, tr("This letter is damaged or was changed on the way.")); }
typedef struct { Vec(Bytes) pub, pass; } Locks;

static bool try_open(Open *o, int tag, Bytes body, const Session *s) {
    Buf plain = {0};
    if (!pgp_seipd_open(tag, body, s, &plain)) { buf_free(&plain); return false; }
    if (!plain.p) buf_add(&plain, "", 0);
    vec_push(&o->keep, plain);
    return true;
}
static bool unlock_message(Open *o, const Locks *l, int tag, Bytes body) {
    CryptoResult *res = o->out;
    int wanted = tag == PKT_SEIPD && body.n && body.p[0] == 2 ? 6 : 3; // new locks go with new messages only
    bool have_key = false, needs = false, wrong = false, tried = false;
    const char *whose = NULL;
    for (int i = 0; i < l->pub.n; i++) {
        Rd r = pgp_rd_of(l->pub.v[i].p, l->pub.v[i].n);
        int ver = (int)pgp_rd_be(&r, 1);
        Bytes id = pgp_rd_bytes(&r, ver == 6 ? pgp_rd_be(&r, 1) : 8);
        int algo = (int)pgp_rd_be(&r, 1);
        if (r.bad || ver != wanted) continue;
        if (ver == 6 && id.n) { id.p++; id.n--; }
        bool hidden = !id.n || (id.n == 8 && !memcmp(id.p, "\0\0\0\0\0\0\0\0", 8));
        for (int c = 0; c < o->ring->certs.n; c++)
            for (int k = 0; k < o->ring->certs.v[c]->c.n; k++) {
                const PgpCert *cert = o->ring->certs.v[c];
                const PgpKey *key = &cert->c.v[k].key;
                if (!pgp_key_has_secret(key) || key->algo != algo) continue;
                if (!hidden && (ver == 3 ? memcmp(key->id, id.p, 8) : id.n != key->fpr_n || memcmp(key->fpr, id.p, id.n))) continue;
                have_key = true;
                Secret s;
                Session ses;
                WIPE_AFTER(s); WIPE_AFTER(ses);
                Unlock u = pgp_key_unlock(key, k > 0, o->pass, &s);
                if (u == UNLOCK_NEEDS_PASS || u == UNLOCK_WRONG_PASS) { *(u == UNLOCK_NEEDS_PASS ? &needs : &wrong) = true; whose = cert->name; }
                bool ok = u == UNLOCK_OK && session_open(key, &s, ver, r, &ses);
                tried |= u == UNLOCK_OK;
                ok = ok && try_open(o, tag, body, &ses);
                if (ok) { o->opened_by = cert; return true; }
            }
    }
    for (int i = 0; i < l->pass.n && o->pass; i++) {
        if (!l->pass.v[i].n || l->pass.v[i].p[0] != (wanted == 6 ? 6 : 4)) continue;
        Session s;
        WIPE_AFTER(s);
        bool ok = session_from_pass(l->pass.v[i], o->pass, &s) && try_open(o, tag, body, &s);
        if (ok) return true;
        wrong = true;
    }
    if (tried) damaged(res);
    else if (needs) CRYPT_TELL(res, WHY_PASS_NEEDED, tr("Enter the passphrase for %.200s."), whose);
    else if (wrong) CRYPT_TELL(res, WHY_PASS_WRONG, tr("That is not the right passphrase."));
    else if (l->pass.n) CRYPT_TELL(res, WHY_PASS_NEEDED, tr("Enter the passphrase for this letter."));
    else if (have_key) say(res, tr("Your key for this letter cannot be used."));
    else say(res, tr("This letter was encrypted for a key you do not have."));
    return false;
}
static bool unpack(Bytes b, Buf *out) {
    if (!b.n) return false;
    switch (b.p[0]) {
    case 0: if (b.n - 1 > PGP_LIMIT) return false; buf_add(out, b.p + 1, b.n - 1); return true;
    case 1: return inflate_raw(b.p + 1, b.n - 1, out, PGP_LIMIT, NULL);
    case 2: return zlib_inflate(b.p + 1, b.n - 1, out, PGP_LIMIT);
    case 3: return pgp_bzip2_decode(b.p + 1, b.n - 1, out, PGP_LIMIT);
    }
    return false;
}
// message := literal | compressed | locks encrypted | one-pass message signature | signature message, and nothing after it
static bool take_message(Open *o, Rd *r, int depth) {
    CryptoResult *res = o->out;
    Locks locks = {0};
    int one_pass = 0;
    bool ok = false, done = false;
    if (depth > 8) { damaged(res); return false; }
    Pkt k;
    while (pgp_pkt_next(r, &k)) {
        if (k.own.p) { vec_push(&o->keep, k.own); k.own = (Buf){0}; }
        if (k.tag == PKT_MARKER || k.tag == PKT_PADDING || k.tag >= 40) continue;
        if (done) {
            if (k.tag != PKT_SIG || !one_pass) { ok = false; break; }
            one_pass--;
            vec_push(&o->sigs, k.body);
            continue;
        }
        bool bare = !locks.pub.n && !locks.pass.n; // between the locks and what they lock nothing may stand
        if (k.tag == PKT_PKESK && locks.pub.n < 100) { vec_push(&locks.pub, k.body); continue; }
        if (k.tag == PKT_SKESK && locks.pass.n < 4) { vec_push(&locks.pass, k.body); continue; }
        if (k.tag == PKT_OPS && bare && one_pass < 16) { one_pass++; continue; }
        if (k.tag == PKT_SIG && bare && o->sigs.n < 16) { vec_push(&o->sigs, k.body); continue; }
        done = true;
        if (k.tag == PKT_LITERAL && bare && !o->have_text) {
            Rd l = pgp_rd_of(k.body.p, k.body.n);
            pgp_rd_be(&l, 1);
            pgp_rd_bytes(&l, pgp_rd_be(&l, 1)); // a file name nobody signed
            pgp_rd_be(&l, 4);
            if (l.bad) break;
            buf_add(&o->text, l.p, pgp_rd_left(&l));
            ok = o->have_text = true;
        } else if (k.tag == PKT_COMPRESSED && bare) {
            Buf b = {0};
            ok = unpack(k.body, &b);
            vec_push(&o->keep, b);
            Rd in = pgp_rd_of(b.p, b.n);
            ok = ok && take_message(o, &in, depth + 1);
        } else if (k.tag == PKT_SEIPD || k.tag == PKT_AED) {
            res->encrypted = true;
            if (!unlock_message(o, &locks, k.tag, k.body)) goto out;
            Buf *b = &o->keep.v[o->keep.n - 1];
            Rd in = pgp_rd_of(b->p, b->n);
            ok = take_message(o, &in, depth + 1);
            res->decrypted = ok;
        } else if (k.tag == PKT_SED) {
            res->encrypted = true;
            say(res, tr("This letter has no protection against changes, so it was not opened. Ask the sender to use a newer program."));
            goto out;
        }
        if (!ok) break;
    }
    ok = ok && done && !one_pass && !r->bad;
    if (!ok && !res->error[0]) damaged(res);
out:
    pgp_pkt_free(&k);
    vec_free(&locks.pub);
    vec_free(&locks.pass);
    return ok && !res->error[0];
}

// ── Judging signatures ──────────────────────────────────────────
static void hash_text(Hash *h, const char *p, size_t n) { // line ends as CR LF
    size_t from = 0;
    for (size_t i = 0; i < n; i++) {
        if (p[i] != '\n' || (i && p[i - 1] == '\r')) continue;
        hash_add(h, p + from, i - from);
        hash_add(h, "\r", 1);
        from = i;
    }
    if (n > from) hash_add(h, p + from, n - from);
}
static SigState worth(const Open *o, const Sig *sig, const PgpKey *k, const PgpCert *cert, const Buf *text, CryptoResult *r) { // made by this key, as it says?
    const Sig s = *sig;
    Hash h;
    crypt_say(r->signer, sizeof r->signer, "%s", cert->name);
    pgp_hex_of(cert->c.v[0].key.fpr, cert->c.v[0].key.fpr_n, r->fingerprint, sizeof r->fingerprint);
    if (s.type > 1 || !pgp_sig_begin(&s, &h)) { say(r, tr("The signature is of a kind that is not supported.")); return SIG_UNTRUSTED; }
    if (s.type == 1) hash_text(&h, text->p, text->n); else hash_add(&h, text->p, text->n);
    if (!pgp_sig_check(&s, h, k)) { say(r, tr("The signature does not match this letter: it was changed, or signed with another key.")); return SIG_BAD; }
    // From here on the signature is genuine; the question is what it is worth
    const PgpKey *primary = &cert->c.v[0].key;
    i64 now = time(NULL);
    if (s.critical_unknown) { say(r, tr("The signature has conditions that are not supported.")); return SIG_UNTRUSTED; }
    if (s.hash == 2) { say(r, tr("The signature uses SHA-1, which can be forged today.")); return SIG_UNTRUSTED; }
    if (!pgp_key_strong(k) || !pgp_key_strong(primary)) { say(r, tr("The signature was made with a key too short to be safe.")); return SIG_UNTRUSTED; }
    if (k->revoked || primary->revoked) {
        bool then = pgp_key_good(cert, k, s.created);
        if (!then) { say(r, tr("The owner has withdrawn this key.")); return SIG_UNTRUSTED; }
    }
    if (s.created > now + 86400 || s.created < k->created) { say(r, tr("The date of the signature cannot be right.")); return SIG_UNTRUSTED; }
    if (s.expires_in && s.created + s.expires_in <= now) { say(r, tr("The signature has expired.")); return SIG_EXPIRED; }
    if (cert->in_doubt) { say(r, tr("Whether this key was withdrawn could not be read from the disk, so it is not believed.")); return SIG_UNTRUSTED; }
    if (!pgp_key_good(cert, k, s.created)) {
        bool expired = (k->expires && k->expires <= s.created) || (primary->expires && primary->expires <= s.created);
        say(r, expired ? tr("The key had expired when this was signed.") : tr("The key has no valid signature of its own."));
        return expired ? SIG_EXPIRED : SIG_UNTRUSTED;
    }
    if (!(k->flags & CAN_SIGN)) { say(r, tr("The key is not meant for signing.")); return SIG_UNTRUSTED; }
    if (o->opened_by && s.n_recipients) {
        bool me = false;
        const PgpKey *mine = &o->opened_by->c.v[0].key;
        for (int i = 0; i < s.n_recipients; i++) me |= s.recipients[i].n == mine->fpr_n && !memcmp(s.recipients[i].p, mine->fpr, mine->fpr_n);
        if (!me) { say(r, tr("The signer wrote this for somebody else; it was passed on to you.")); return SIG_UNTRUSTED; }
    }
    if (cert == o->peer) {
        CRYPT_TELL(r, WHY_UNCONFIRMED, tr("Signed with the key that letters from %.120s bring along. Nobody has confirmed that it is theirs."), o->from);
        return SIG_UNTRUSTED;
    }
    if (o->has_headers && !(o->from[0] && pgp_cert_has_email(cert, o->from))) {
        CRYPT_TELL(r, WHY_OTHER_ADDRESS, tr("Signed by %.120s, which is not the address this letter says it is from."), cert->name);
        return SIG_UNTRUSTED;
    }
    return SIG_GOOD;
}
static bool better(CryptoResult *best, const CryptoResult *t) { // a broken one is worse than one we cannot check
    static const int rank[] = {[SIG_NONE] = 0, [SIG_UNKNOWN_KEY] = 1, [SIG_BAD] = 2, [SIG_EXPIRED] = 3, [SIG_UNTRUSTED] = 4, [SIG_GOOD] = 5};
    if (rank[t->sig] <= rank[best->sig]) return false;
    best->sig = t->sig;
    memcpy(best->signer, t->signer, sizeof t->signer);
    memcpy(best->fingerprint, t->fingerprint, sizeof t->fingerprint);
    memcpy(best->error, t->error, sizeof t->error);
    best->why = t->why;
    return true;
}
// What it says of who made it is only a hint, and there can be several: each key that fits is tried, and the one it verifies with is the one. *by: that key, or one that was tried
static SigState judge(const Open *o, Bytes body, const Buf *text, CryptoResult *r, const PgpKey **by, const PgpCert **whose) {
    Sig s;
    const PgpCert *cert = NULL;
    *by = NULL;
    r->sig = SIG_UNKNOWN_KEY;
    if (!pgp_sig_parse(body, &s)) { say(r, tr("The signature is of a kind that is not supported.")); return r->sig; }
    int at = 0;
    for (const PgpKey *k; (k = pgp_ring_issuer(o->ring, &s, &at, &cert));) {
        CryptoResult t = {0};
        t.sig = worth(o, &s, k, cert, text, &t);
        if (better(r, &t)) *by = k, *whose = cert;
    }
    // The key that came with his letters speaks only where none of the ring has signed it
    const bool unsigned_here = r->sig == SIG_UNKNOWN_KEY || r->sig == SIG_BAD;
    for (int i = 0; unsigned_here && o->peer && i < o->peer->c.n; i++) {
        const PgpKey *k = &o->peer->c.v[i].key;
        if (!k->ver || !pgp_sig_by(&s, k)) continue;
        CryptoResult t = {0};
        t.sig = worth(o, &s, k, o->peer, text, &t);
        if (better(r, &t)) *by = k, *whose = o->peer;
    }
    if (*by) return r->sig;
    if (s.issuer_fpr.n) pgp_hex_of(s.issuer_fpr.p, s.issuer_fpr.n, r->fingerprint, sizeof r->fingerprint);
    else if (s.has_issuer) pgp_hex_of(s.issuer, 8, r->fingerprint, sizeof r->fingerprint);
    say(r, tr("You do not have the key this was signed with, so the signature could not be checked."));
    return r->sig;
}
static void judge_all(Open *o, const Buf *text) { // the best one counts
    for (int i = 0; i < MIN(o->sigs.n, 16); i++) {
        CryptoResult t = {0};
        const PgpKey *k;
        const PgpCert *cert;
        judge(o, o->sigs.v[i], text, &t, &k, &cert);
        better(o->out, &t);
    }
}

// ── The shapes a letter can have ────────────────────────────────
static bool pgp_type(const Mime *m, const char *type) { return m && str_ieq(m->type, type); }
static const char *find_block(const Buf *b, const char *kind) { // at the start of a line
    char head[64];
    int n = snprintf(head, sizeof head, "-----BEGIN PGP %s-----", kind);
    for (const char *p = b->p; b->n && (p = memmem(p, b->n - (size_t)(p - b->p), head, (size_t)n)); p++)
        if (p == b->p || p[-1] == '\n') return p;
    return NULL;
}
static bool blank(const char *p, const char *end) {
    for (; p < end; p++) if ((u8)*p > ' ') return false;
    return true;
}
static void open_packets(Open *o, const u8 *p, size_t n) {
    Rd r = pgp_rd_of(p, n);
    CryptoResult *out = o->out;
    if (!take_message(o, &r, 0)) { out->decrypted = false; return; }
    judge_all(o, &o->text);
    buf_add(&out->plain, o->text.p, o->text.n);
}
static void collect_sigs(Open *o, Bytes b) {
    Rd r = pgp_rd_of(b.p, b.n);
    Pkt k;
    while (o->sigs.n < 16 && pgp_pkt_next(&r, &k)) {
        if (k.tag == PKT_SIG && !k.own.p) vec_push(&o->sigs, k.body);
        pgp_pkt_free(&k);
    }
}
static void open_detached(Open *o, const Mime *m) {
    const Mime *text = m->child, *sig = text ? text->next : NULL;
    Buf raw = {0}, canon = {0};
    o->out->sig = SIG_BAD;
    if (!sig || sig->next) { say(o->out, tr("This signed letter has parts the signature does not cover.")); return; }
    const char *p = sig->body.p ? sig->body.p : "", *end = p + sig->body.n;
    char kind[40];
    if (sig->body.n && (u8)*p >> 7) buf_add(&raw, p, sig->body.n);
    else while (p < end && pgp_armor_next(&p, end, kind, &raw)) if (str_eq(kind, "SIGNATURE")) break; else raw.n = 0;
    collect_sigs(o, (Bytes){(u8 *)raw.p, raw.n});
    // Signed as it travelled: with CR LF
    for (size_t i = 0; i < text->raw_n; i++) {
        if (text->raw[i] == '\n' && (!i || text->raw[i - 1] != '\r')) buf_ch(&canon, '\r');
        buf_ch(&canon, text->raw[i]);
    }
    if (!canon.p) buf_add(&canon, "", 0);
    if (o->sigs.n) { o->out->sig = SIG_NONE; judge_all(o, &canon); }
    else say(o->out, tr("The signature is damaged."));
    buf_add(&o->out->plain, canon.p, canon.n);
    buf_free(&canon);
    vec_push(&o->keep, raw);
}
static void open_clear(Open *o, const char *p, const char *end) { // the cleartext signature framework
    CryptoResult *out = o->out;
    Buf text = {0}, raw = {0};
    out->sig = SIG_BAD;
    bool ok = true, head = true, first = true;
    p = memchr(p, '\n', (size_t)(end - p));
    p = p ? p + 1 : end;
    const char *sig = NULL;
    while (p < end && !sig) {
        const char *e = memchr(p, '\n', (size_t)(end - p)), *stop = e ? e : end, *next = e ? e + 1 : end;
        const bool escaped = !head && stop - p >= 2 && p[0] == '-' && p[1] == ' '; // before the spaces at the end go: an empty line may be "- "
        if (escaped) p += 2;
        while (stop > p && (stop[-1] == ' ' || stop[-1] == '\t' || stop[-1] == '\r')) stop--;
        size_t n = (size_t)(stop - p);
        if (head) { // only "Hash:" may stand here: anything else would be shown as if it were signed
            if (!n) head = false;
            else if (n < 5 || memcmp(p, "Hash:", 5) || n > 100) { ok = false; break; }
            p = next;
            continue;
        }
        if (!escaped && n && *p == '-') {
            if (n == 29 && !memcmp(p, "-----BEGIN PGP SIGNATURE-----", 29)) sig = p; else ok = false;
            break;
        }
        if (!first) buf_str(&text, "\r\n");
        first = false;
        buf_add(&text, p, n);
        p = next;
    }
    char kind[40];
    if (!ok || !sig || !pgp_armor_next(&sig, end, kind, &raw)) damaged(out);
    else {
        if (!text.p) buf_add(&text, "", 0);
        collect_sigs(o, (Bytes){(u8 *)raw.p, raw.n});
        if (o->sigs.n) { out->sig = SIG_NONE; judge_all(o, &text); } else say(out, tr("The signature is damaged."));
        buf_add(&out->plain, text.p, text.n);
        if (!str_ends(text.p, "\n")) buf_str(&out->plain, "\r\n");
        if (!blank(sig, end) && !out->error[0]) say(out, tr("The letter has more text, which is not signed and not shown."));
    }
    buf_free(&text);
    vec_push(&o->keep, raw);
}
static void open_inline(Open *o, const Mime *m) {
    CryptoResult *out = o->out;
    const char *msg = find_block(&m->body, "MESSAGE"), *clear = find_block(&m->body, "SIGNED MESSAGE"), *end = m->body.p + m->body.n;
    if (!msg && !clear) return;
    const char *at = msg && (!clear || msg < clear) ? msg : clear, *start = at;
    if (at == clear) open_clear(o, at, end);
    else {
        char kind[40];
        Buf raw = {0};
        out->encrypted = true;
        if (pgp_armor_next(&at, end, kind, &raw)) { out->encrypted = false; open_packets(o, (u8 *)raw.p, raw.n); }
        else damaged(out);
        vec_push(&o->keep, raw);
        if (!out->error[0] && !blank(at, end)) say(out, tr("The letter has more text, which was not encrypted and is not shown."));
    }
    if (!out->error[0] && !blank(m->body.p, start)) say(out, tr("The letter has more text before this, which is not protected and not shown."));
    // The result is always a MIME part, also when only text was in it
    if (!out->plain.n || !str_starts(m->type, "text/")) return;
    const char *p = out->plain.p, *stop = p + out->plain.n;
    bool utf8 = true;
    while (p < stop) { const char *was = p; if (utf8_next(&p, stop) == 0xFFFD && p - was == 1) { utf8 = false; break; } }
    Buf whole = {0};
    bool plain_name = m->charset && *m->charset && strspn(m->charset, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_.") == strlen(m->charset);
    buf_fmt(&whole, "Content-Type: text/plain; charset=%s\r\nContent-Transfer-Encoding: 8bit\r\n\r\n", utf8 ? "utf-8" : plain_name ? m->charset : "windows-1252");
    buf_add(&whole, out->plain.p, out->plain.n);
    wipe(out->plain.p, out->plain.n);
    buf_free(&out->plain);
    out->plain = whole;
}
static bool is_signed(const Mime *m) {
    if (!pgp_type(m, "multipart/signed")) return false;
    return str_ieq(m->protocol, "application/pgp-signature") || (m->child && pgp_type(m->child->next, "application/pgp-signature"));
}
static void open_clean(Open *o) {
    if (o->text.p) wipe(o->text.p, o->text.n);
    buf_free(&o->text);
    for (int i = 0; i < o->keep.n; i++) { if (o->keep.v[i].p) wipe(o->keep.v[i].p, o->keep.v[i].n); buf_free(&o->keep.v[i]); }
    vec_free(&o->keep);
    vec_free(&o->sigs);
}
CLEAN_VOID(pgp_open, BELOW_256K, (const Mime *m, const char *passphrase, CryptoResult *out), (m, passphrase, out)) {
    *out = (CryptoResult){0};
    if (!m) return;
    Ring *ring = pgp_ring_get();
    char *from = m->headers ? mime_header(m->headers, "From", false) : NULL;
    Open o = {.ring = ring, .pass = passphrase, .out = out, .has_headers = from};
    free(from);
    pgp_from_address(m->headers, o.from, sizeof o.from);
    if (o.from[0]) o.peer = pgp_peer_cert(o.from, false);
    // An encrypted letter; some servers turn its outside into multipart/mixed
    const Mime *data = NULL;
    if (pgp_type(m, "multipart/encrypted") || pgp_type(m, "multipart/mixed"))
        for (const Mime *c = m->child; c; c = c->next) if (pgp_type(c, "application/pgp-encrypted") && c->next) { data = c->next; break; }
    if (!data && pgp_type(m, "multipart/encrypted") && str_ieq(m->protocol, "application/pgp-encrypted") && m->child) data = m->child->next;
    if (is_signed(m)) open_detached(&o, m);
    else if (data) {
        open_inline(&o, &(Mime){.type = (char *)"application/octet-stream", .body = data->body});
        if (!out->encrypted && !out->error[0] && !out->plain.n) { out->encrypted = true; damaged(out); }
        // Signed first, then encrypted: the older way of putting both together
        Mime *in = out->decrypted && out->sig == SIG_NONE ? mime_foreign(out->plain.p, out->plain.n, NULL) : NULL;
        if (in && is_signed(in)) {
            wipe(out->plain.p, out->plain.n);
            buf_free(&out->plain);
            o.sigs.n = 0;
            open_detached(&o, in);
        }
        if (!in && out->decrypted) in = mime_foreign(out->plain.p ? out->plain.p : "", out->plain.n, NULL);
        if (in && o.has_headers) pgp_gossip_seen(m->headers, in->headers);
        mime_free(in);
    } else if (m->body.n && !m->child) {
        bool binary = (u8)m->body.p[0] >> 7 && (str_ends(m->name, ".pgp") || str_ends(m->name, ".gpg"));
        if (binary) open_packets(&o, (const u8 *)m->body.p, m->body.n);
        else if (!pgp_type(m, "text/html")) open_inline(&o, m);
    }
    open_clean(&o);
    pgp_cert_free(o.peer);
    pgp_ring_put(ring);
}

// ── Writing ─────────────────────────────────────────────────────
void pgp_unlock_error(Unlock u, const char *whose, char err[CRYPT_ERR]) {
    if (u == UNLOCK_NEEDS_PASS) CRYPT_SAY(err, tr("Enter the passphrase for %.200s."), whose);
    else CRYPT_SAY(err, u == UNLOCK_WRONG_PASS ? tr("That is not the right passphrase.") : tr("This key is damaged or of a kind that is not supported."));
}
// Finds the key to sign with and unlocks it
static const PgpKey *signer(const Ring *ring, const char *who, const char *pass, Secret *s, const PgpCert **cert, char err[CRYPT_ERR]) {
    const PgpCert *c = pgp_ring_find(ring, who, CAN_SIGN, true);
    const PgpKey *k = c ? pgp_cert_key(c, CAN_SIGN, true, time(NULL)) : NULL;
    if (!k) { CRYPT_SAY(err, c && c->in_doubt ? tr("Whether the key for %.200s was withdrawn could not be read from the disk, so it is not used.") : c ? tr("Your key for %.150s has expired or cannot sign.") : tr("You have no key of your own for %.150s."), who); return NULL; }
    Unlock u = pgp_key_unlock(k, k != &c->c.v[0].key, pass, s);
    *cert = c;
    if (u == UNLOCK_OK) return k;
    pgp_unlock_error(u, c->name, err);
    return NULL;
}
CLEAN(bool, pgp_sign, BELOW_256K, (const char *p, size_t n, const char *sign_as, const char *pass, Buf *armored, char err[CRYPT_ERR]), (p, n, sign_as, pass, armored, err)) {
    err[0] = 0;
    Ring *ring = pgp_ring_get();
    const PgpCert *cert;
    Secret s;
    const PgpKey *k = signer(ring, sign_as ? sign_as : "", pass, &s, &cert, err);
    bool ok = false;
    if (k) {
        // As text, so that it holds whatever happens to the line ends on the way
        SigMaker m;
        Buf sig = {0}, out = {0};
        pgp_sigmake_begin(&m, k, 1);
        hash_text(&m.h, p, n);
        ok = pgp_sigmake_end(&m, &s, time(NULL), NULL, &sig);
        if (ok) { pgp_pkt_put(&out, PKT_SIG, sig.p, sig.n); pgp_armor_put("SIGNATURE", out.p, out.n, armored); }
        else CRYPT_SAY(err, tr("The letter could not be signed with this key."));
        buf_free(&sig);
        buf_free(&out);
    }
    wipe(&s, sizeof s);
    pgp_ring_put(ring);
    return ok;
}
bool pgp_encrypt(const char *p, size_t n, const char *const *emails, const char *sign_as, const char *pass, Buf *armored, char err[CRYPT_ERR]) {
    return pgp_encrypt_to(p, n, emails, NULL, sign_as, pass, armored, err);
}
// *again: while it was at work a withdrawal was heard. Nothing has been wrapped for any key then
static bool encrypt_once(const char *p, size_t n, const char *const *emails, const char *const *hidden, const char *sign_as, const char *pass, Buf *armored, char err[CRYPT_ERR], bool *again) {
    err[0] = 0;
    Ring *ring = pgp_ring_get();
    i64 now = time(NULL);
    typedef struct { const PgpCert *c; bool hidden; } To;
    Vec(To) to = {0};
    Vec(PgpCert *) peers = {0};
    const PgpCert *me = NULL;
    const PgpKey *k = NULL;
    Secret s = {0};
    Buf plain = {0}, out = {0}, subs = {0}, sig = {0}, lit = {0};
    bool ok = false, v2 = true, aes256 = true, ocb256 = true;
    for (int list = 0; list < 2; list++) for (int i = 0; (list ? hidden : emails) && (list ? hidden : emails)[i]; i++) {
        const char *who = (list ? hidden : emails)[i];
        const PgpCert *c = pgp_ring_find(ring, who, CAN_ENCRYPT, false);
        if (!c || !pgp_cert_key(c, CAN_ENCRYPT, false, now)) {
            PgpCert *peer = pgp_peer_cert(who, true);
            if (peer) { vec_push(&peers, peer); c = peer; }
        }
        if (!c || !pgp_cert_key(c, CAN_ENCRYPT, false, now)) {
            CRYPT_SAY(err, c && c->in_doubt ? tr("Whether the key for %.200s was withdrawn could not be read from the disk, so it is not used.") : c ? tr("The key for %.200s has expired or cannot be used to encrypt.") : tr("There is no key for %.200s."), who);
            goto out;
        }
        vec_push(&to, ((To){c, list}));
    }
    if (!to.n) { CRYPT_SAY(err, tr("There is nobody to encrypt this for.")); goto out; }
    if (sign_as && !(k = signer(ring, sign_as, pass, &s, &me, err))) goto out;
    if (me && pgp_cert_key(me, CAN_ENCRYPT, false, now)) vec_push(&to, ((To){me, false})); // or the sender could not read it again
    for (int i = 0; i < to.n; i++) { v2 &= to.v[i].c->seipd2; aes256 &= to.v[i].c->aes256; ocb256 &= to.v[i].c->ocb256; }

    SigMaker m;
    if (k) {
        pgp_sigmake_begin(&m, k, 0);
        hash_add(&m.h, p, n);
        // Names whom it is for, so that a reader cannot pass it on as written to somebody else. When somebody is
        // hidden no names: his program would say that the letter was not for him
        for (int i = 0; i < MIN(to.n, 16) && !(hidden && hidden[0]); i++) {
            const PgpKey *x = &to.v[i].c->c.v[0].key;
            u8 who[33] = {(u8)x->ver};
            memcpy(who + 1, x->fpr, x->fpr_n);
            pgp_subpacket(&subs, 35, who, x->fpr_n + 1);
        }
        if (!pgp_sigmake_end(&m, &s, now, &subs, &sig)) { CRYPT_SAY(err, tr("The letter could not be signed with this key.")); goto out; }
        pgp_put_be(&lit, k->ver == 6 ? 6 : 3, 1);
        pgp_put_be(&lit, 0, 1);
        pgp_put_be(&lit, (u32)m.hash, 1);
        pgp_put_be(&lit, (u32)k->algo, 1);
        if (k->ver == 6) { pgp_put_be(&lit, m.salt_n, 1); buf_add(&lit, m.salt, m.salt_n); buf_add(&lit, k->fpr, 32); }
        else buf_add(&lit, k->id, 8);
        pgp_put_be(&lit, 1, 1);
        pgp_pkt_put(&plain, PKT_OPS, lit.p, lit.n);
        lit.n = 0;
    }
    pgp_put_be(&lit, 'b', 1);
    pgp_put_be(&lit, 0, 1 + 4);
    buf_add(&lit, p, n);
    pgp_pkt_put(&plain, PKT_LITERAL, lit.p, lit.n);
    if (k) pgp_pkt_put(&plain, PKT_SIG, sig.p, sig.n);

    aes256 = v2 ? ocb256 : aes256;
    Session ses = {.sym = aes256 ? 9 : 7, .n = aes256 ? 32 : 16};
    random_bytes(ses.key, ses.n);
    ok = pgp_withdrawn_wait(ring->news);
    *again = !ok;
    for (int i = 0; ok && i < to.n; i++) {
        bool twice = false;
        for (int j = 0; j < to.n; j++) twice |= to.v[j].c == to.v[i].c && (to.v[i].hidden > to.v[j].hidden || (to.v[i].hidden == to.v[j].hidden && j < i));
        if (!twice) ok = session_put(pgp_cert_key(to.v[i].c, CAN_ENCRYPT, false, now), &ses, v2, to.v[i].hidden, &out);
    }
    if (!*again) pgp_withdrawn_go_on();
    if (!ok) CRYPT_SAY(err, tr("The letter could not be encrypted."));
    else {
        if (v2) pgp_seipd2_put(&ses, AEAD_OCB, &plain, &out); else pgp_seipd1_put(&ses, &plain, &out);
        pgp_armor_put("MESSAGE", out.p, out.n, armored);
    }
    wipe(&ses, sizeof ses);
out:
    wipe(&s, sizeof s);
    if (plain.p) wipe(plain.p, plain.n);
    if (lit.p) wipe(lit.p, lit.n);
    buf_free(&plain); buf_free(&out); buf_free(&subs); buf_free(&sig); buf_free(&lit);
    vec_free(&to);
    for (int i = 0; i < peers.n; i++) pgp_cert_free(peers.v[i]);
    vec_free(&peers);
    pgp_ring_put(ring);
    return ok;
}
CLEAN(bool, pgp_encrypt_to, BELOW_256K, (const char *p, size_t n, const char *const *emails, const char *const *hidden, const char *sign_as, const char *pass, Buf *armored, char err[CRYPT_ERR]), (p, n, emails, hidden, sign_as, pass, armored, err)) {
    bool ok = false, again = true;
    for (int i = 0; i < 5 && again; i++) again = false, ok = encrypt_once(p, n, emails, hidden, sign_as, pass, armored, err, &again);
    return ok;
}
