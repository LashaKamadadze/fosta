// S/MIME letters: opening, signing, encrypting.
#include "pim/smime_int.h"
#include <time.h>

typedef struct {
    StoredCerts store;
    CryptoResult *out;
    char from[320];
    bool has_headers;
    Ders lists;   // of what was withdrawn, as they came along with the signature
    bool no_code; // decrypted, but the cipher has no integrity code
} Open;

#define say(r, ...) CRYPT_TELL(r, WHY_OTHER, __VA_ARGS__)
static void damaged(CryptoResult *r) { say(r, tr("This letter is damaged or was changed on the way.")); }
static bool same(Der a, Der b) { return a.n == b.n && a.n && !memcmp(a.p, b.p, a.n); }

// ── Who is meant: issuer and serial number, or a key identifier ─
static bool is_cert(DerItem who, const Cert *c) {
    DerItem it;
    if (who.tag == 0x80) return same(who.body, c->ski);
    if (who.tag == 0xA0) return smime_der_take(&who.body, 0x04, &it) && same(it.body, c->ski); // RecipientKeyIdentifier
    if (who.tag != 0x30 || !smime_der_take(&who.body, 0x30, &it) || !same(it.whole, c->issuer)) return false;
    return smime_der_take(&who.body, 0x02, &it) && same(it.body, c->serial);
}
static void put_who(Buf *b, const Cert *c) {
    size_t at = smime_der_open(b, 0x30);
    buf_add(b, c->issuer.p, c->issuer.n);
    smime_der_put(b, 0x02, c->serial.p, c->serial.n);
    smime_der_close(b, at);
}

// ── Signatures ──────────────────────────────────────────────────
typedef struct { Der type, digest, caps; i64 time; int types, digests; } Attrs;
static i64 read_time(DerItem it) {
    char t[20];
    size_t n = it.tag == 0x17 ? 13 : it.tag == 0x18 ? 15 : 0;
    if (!n || it.body.n != n || it.body.p[n - 1] != 'Z') return 0;
    for (size_t i = 0; i < n - 1; i++) if (it.body.p[i] < '0' || it.body.p[i] > '9') return 0;
    const char *s = (const char *)it.body.p;
    if (n == 13) snprintf(t, sizeof t, "%s%.12s", s[0] >= '5' ? "19" : "20", s); else snprintf(t, sizeof t, "%.14s", s);
    char iso[32];
    snprintf(iso, sizeof iso, "%.4s-%.2s-%.2sT%.2s:%.2s:%.2sZ", t, t + 4, t + 6, t + 8, t + 10, t + 12);
    return time_parse_iso(iso);
}
static bool read_attrs(Der d, Attrs *a) {
    *a = (Attrs){0};
    DerItem seq, id, set, v;
    while (d.n) {
        if (!smime_der_take(&d, 0x30, &seq) || !smime_der_take(&seq.body, 0x06, &id) || !smime_der_take(&seq.body, 0x31, &set) || !der_next(&set.body, &v)) return false;
        if (id.body.n != 9 || memcmp(id.body.p, "\x2a\x86\x48\x86\xf7\x0d\x01\x09", 8)) continue;
        bool one = !set.body.n;
        switch (id.body.p[8]) {
        case 3: a->type = v.body; a->types += one && v.tag == 0x06 ? 1 : 9; break;
        case 4: a->digest = v.body; a->digests += one && v.tag == 0x04 ? 1 : 9; break;
        case 5: a->time = read_time(v); break;
        case 15: a->caps = v.body; break;
        }
    }
    return a->types == 1 && a->digests == 1;
}
static int read_caps(Der d) {
    int caps = 0;
    DerItem seq, id;
    while (smime_der_take(&d, 0x30, &seq) && smime_der_take(&seq.body, 0x06, &id)) {
        if (OID_IS(id.body, OID_AES "\x2e")) caps |= CAP_GCM;
        if (OID_IS(id.body, OID_OAEP)) caps |= CAP_OAEP;
    }
    return caps;
}
static size_t digest_of(int kind, Der d, u8 out[64]) {
    Hash h;
    hash_init(&h, kind);
    hash_add(&h, d.p, d.n);
    return (size_t)hash_end(&h, out);
}
// kind comes in as the digest algorithm, and goes out as the hash that was really signed
static bool check_math(const Cert *c, Der alg, int *kind, Der msg, Der sig) {
    Der oid, par;
    u8 h[64];
    if (!smime_der_alg(alg, &oid, &par)) return false;
    bool rsa = c->key_type == PK_RSA || c->key_type == PK_RSA_PSS;
    if (OID_IS(oid, OID_ED25519)) return c->key_type == PK_ED25519 && sig.n == 64 && ed25519_verify(sig.p, msg.p, msg.n, c->key_point.p);
    if (OID_IS(oid, OID_PSS)) {
        DerItem seq, wrap, hash;
        Der id, none;
        *kind = 160;
        if (!rsa || !smime_der_take(&par, 0x30, &seq)) return false;
        if (smime_der_take(&seq.body, 0xA0, &wrap)) {
            if (!smime_der_take(&wrap.body, 0x30, &hash) || !smime_der_alg(hash.body, &id, &none)) return false;
            *kind = smime_digest_kind(id);
        }
        u32 salt = 20;
        smime_der_take(&seq.body, 0xA1, &wrap); // the mask, always made with the same hash
        if (smime_der_take(&seq.body, 0xA2, &wrap) && !smime_der_small(&wrap.body, &salt)) return false;
        if (salt > 512 || !*kind || (c->pss_hash && c->pss_hash != *kind)) return false;
        digest_of(*kind, msg, h);
        return rsa_verify_pss_salt(c->key_n.p, c->key_n.n, c->key_e.p, c->key_e.n, *kind, h, sig.p, sig.n, (int)salt);
    }
    if (oid.n == 9 && !memcmp(oid.p, OID_RSA, 8)) {
        int last = oid.p[8], own = last == 5 ? 160 : last == 11 ? 256 : last == 12 ? 384 : last == 13 ? 512 : 0;
        if (last != 1) *kind = own; // 1: plain RSA, with the digest algorithm
        if (!*kind || c->key_type != PK_RSA) return false;
        digest_of(*kind, msg, h);
        return rsa_verify_pkcs1(c->key_n.p, c->key_n.n, c->key_e.p, c->key_e.n, *kind, h, sig.p, sig.n);
    }
    if (c->key_type != PK_P256 && c->key_type != PK_P384) return false;
    if (oid.n == 8 && !memcmp(oid.p, "\x2a\x86\x48\xce\x3d\x04\x03", 7)) *kind = oid.p[7] == 2 ? 256 : oid.p[7] == 3 ? 384 : oid.p[7] == 4 ? 512 : 0;
    else if (OID_IS(oid, "\x2a\x86\x48\xce\x3d\x04\x01")) *kind = 160;
    else if (!OID_IS(oid, OID_EC)) return false;
    if (!*kind) return false;
    size_t n = digest_of(*kind, msg, h);
    return ecdsa_verify(c->key_type == PK_P256 ? EC_P256 : EC_P384, h, n, c->key_point.p, c->key_point.n, sig.p, sig.n);
}
static void show_signer(const Cert *c, const char *from, char *out, size_t max) {
    char mail[150] = "";
    Der d = c->san;
    DerItem it;
    if (*from && smime_cert_has_address(c, from)) snprintf(mail, sizeof mail, "%.149s", from);
    while (!*mail && d.n && der_next(&d, &it)) if (it.tag == 0x81) snprintf(mail, sizeof mail, "%.*s", (int)MIN(it.body.n, 149), (const char *)it.body.p);
    if (!*mail || !c->name[0] || str_ieq(mail, c->name)) snprintf(out, max, "%s", *mail ? mail : c->name);
    else snprintf(out, max, "%.100s <%s>", c->name, mail);
}
// Chains to a root of the system, with what came along and what we have; or the user brought it in himself
// path: as cert_check_path gives it; also for a certificate that he brought in, where there is one
static const char *distrust(const Open *o, const Cert *c, const Ders *certs, i64 at, int *why, Der path[CERT_PATH], int *steps) {
    *why = *steps = 0;
    const StoredCert *known = smime_store_by_id(&o->store, c->whole);
    if (c->not_after < at || c->not_before > at) { *why = 45; return tr("The certificate was not valid when this was signed."); }
    Ders all = {0};
    smime_chain(c->whole, certs->v, certs->n, &o->store, &all);
    const char *no = cert_check_path(all.v, all.n, at, why, path, steps);
    vec_free(&all);
    return known && known->marks & CAP_TRUSTED && !c->critical_unknown && c->eku_ok_email ? NULL : no;
}
// What the letter's lists say about each certificate that it brings: a second one, to encrypt for, may be saved below, or is here already
static void hear_all(const Open *o, const Ders *certs) {
    Der path[CERT_PATH];
    Cert c;
    int why, steps;
    for (int i = 0; o->lists.n && i < certs->n; i++)
        if (cert_parse(certs->v[i].p, certs->v[i].n, &c) && !distrust(o, &c, certs, time(NULL), &why, path, &steps)) smime_list_hear(path, steps, certs->v, certs->n, o->lists.v, o->lists.n);
}
static SigState judge(const Open *o, Der info, Der content, const Der *ctype, const Ders *certs, CryptoResult *r) {
    DerItem who, dig, attrs = {0}, alg, sig;
    Der oid, none;
    u32 ver;
    Attrs a = {0};
    Cert c;
    bool found = false;
    if (!smime_der_small(&info, &ver) || !der_next(&info, &who) || !smime_der_take(&info, 0x30, &dig) || !smime_der_alg(dig.body, &oid, &none)) goto broken;
    smime_der_take(&info, 0xA0, &attrs);
    if (!smime_der_take(&info, 0x30, &alg) || !smime_der_take(&info, 0x04, &sig)) goto broken;
    for (int i = 0; i < certs->n && !found; i++) found = cert_parse(certs->v[i].p, certs->v[i].n, &c) && is_cert(who, &c);
    for (int i = 0; i < o->store.n && !found; i++) if (is_cert(who, &o->store.v[i].c)) { c = o->store.v[i].c; found = true; }
    if (!found) { say(r, tr("The certificate of the signer is missing, so the signature could not be checked.")); return SIG_UNKNOWN_KEY; }
    show_signer(&c, o->from, r->signer, sizeof r->signer);
    u8 id[32];
    sha256(c.whole.p, c.whole.n, id);
    pgp_hex_of(id, 32, r->fingerprint, sizeof r->fingerprint);
    int kind = smime_digest_kind(oid), signed_kind = kind;
    if (!kind) { say(r, tr("The signature uses a hash that is not supported.")); return SIG_UNTRUSTED; }
    if (c.key_type == PK_NONE) { say(r, tr("The signature is of a kind that is not supported.")); return SIG_UNTRUSTED; } // P-521, DSA: nobody changed it
    Buf msg = {0};
    bool ok = true;
    if (attrs.whole.p) {
        u8 h[64];
        size_t n = digest_of(kind, content, h);
        ok = read_attrs(attrs.body, &a) && a.digest.n == n && ct_equal(a.digest.p, h, n) && same(a.type, *ctype);
        buf_add(&msg, attrs.whole.p, attrs.whole.n);
        msg.p[0] = 0x31; // signed as the SET it is, not under the tag it travels with
    } else {
        // Without attributes, attributes signed elsewhere could be sold as a letter
        Der d = content;
        DerItem it;
        ok = !(smime_der_take(&d, 0x31, &it) && !d.n);
        buf_add(&msg, content.p, content.n);
    }
    ok = ok && check_math(&c, alg.body, &signed_kind, (Der){(u8 *)msg.p, msg.n}, sig.body);
    buf_free(&msg);
    if (!ok) { say(r, tr("The signature does not match this letter: it was changed, or signed with another certificate.")); return SIG_BAD; }

    i64 now = time(NULL), at = a.time ? a.time : now;
    if (kind == 160 || signed_kind == 160) { say(r, tr("The signature uses SHA-1, which can be forged today.")); return SIG_UNTRUSTED; }
    if (!cert_key_strong(&c)) { say(r, tr("The signature was made with a key too short to be safe.")); return SIG_UNTRUSTED; }
    if (at > now + 86400) { say(r, tr("The date of the signature cannot be right.")); return SIG_UNTRUSTED; }
    if (c.key_usage >= 0 && !(c.key_usage & (KU_SIGN | KU_COMMIT))) { say(r, tr("The certificate is not meant for signing.")); return SIG_UNTRUSTED; }
    int why, steps, other;
    Der path[CERT_PATH], unused[CERT_PATH];
    const char *no = distrust(o, &c, certs, at, &why, path, &steps);
    if (no) { say(r, "%s", no); return why == 45 ? SIG_EXPIRED : SIG_UNTRUSTED; }
    if (o->has_headers && !(o->from[0] && smime_cert_has_address(&c, o->from))) {
        CRYPT_TELL(r, WHY_OTHER_ADDRESS, tr("Signed by %.120s, which is not the address this letter says it is from."), r->signer);
        return SIG_UNTRUSTED;
    }
    r->signed_at = a.time;
    r->by_certificate = true;
    r->list = steps < 2 ? smime_list_without(&c) : smime_list_look(path, steps, certs->v, certs->n, o->lists.v, o->lists.n);
    if (!smime_list_judge(r)) return SIG_UNTRUSTED;
    if (r->list.is == LIST_WITHDRAWN) return SIG_GOOD; // for what was signed before; but nobody writes to it any more
    // Now we can write to them encrypted. Some have a second certificate for that, which came along
    int caps = read_caps(a.caps);
    for (int i = -1; o->from[0] && i < certs->n; i++) {
        Cert x = c;
        char err[CRYPT_ERR];
        if (i >= 0 && (!cert_parse(certs->v[i].p, certs->v[i].n, &x) || x.is_ca || !smime_cert_has_address(&x, o->from) || same(x.whole, c.whole) ||
                       distrust(o, &x, certs, at, &why, unused, &other))) continue;
        const StoredCert *known = smime_store_by_id(&o->store, x.whole);
        if (!known || (known->marks | caps) != known->marks) smime_store_add(x.whole, NULL, caps, err);
    }
    // With those between it and the root it can be looked up later, too, whether it was withdrawn
    for (int i = 1; o->from[0] && i + 1 < steps; i++) {
        char err[CRYPT_ERR];
        if (!smime_store_by_id(&o->store, path[i])) smime_store_add(path[i], NULL, 0, err);
    }
    return SIG_GOOD;
broken:
    say(r, tr("The signature is damaged."));
    return SIG_BAD;
}
static bool open_signed(Open *o, Der d, const Buf *detached, Buf *text) {
    DerItem seq, set, content, type, wrap, body = {0}, it;
    u32 ver;
    Ders certs = {0};
    CryptoResult *out = o->out;
    if (!smime_der_take(&d, 0x30, &seq) || !smime_der_small(&seq.body, &ver) || !smime_der_take(&seq.body, 0x31, &set) || !smime_der_take(&seq.body, 0x30, &content) ||
        !smime_der_take(&content.body, 0x06, &type) || !OID_IS(type.body, OID_DATA)) goto broken;
    if (smime_der_take(&content.body, 0xA0, &wrap) && !smime_der_take(&wrap.body, 0x04, &body)) goto broken;
    if (smime_der_take(&seq.body, 0xA0, &set)) while (certs.n < 66 && der_next(&set.body, &it)) if (it.tag == 0x30) vec_push(&certs, it.whole);
    o->lists.n = 0;
    if (smime_der_take(&seq.body, 0xA1, &set)) while (o->lists.n < 20 && der_next(&set.body, &it)) if (it.tag == 0x30) vec_push(&o->lists, it.whole);
    if (!smime_der_take(&seq.body, 0x31, &set) || (!detached && !body.whole.p)) goto broken;
    hear_all(o, &certs);
    Der text_of = detached ? (Der){(const u8 *)detached->p, detached->n} : body.body;
    static const int rank[] = {[SIG_NONE] = 0, [SIG_UNKNOWN_KEY] = 1, [SIG_BAD] = 2, [SIG_EXPIRED] = 3, [SIG_UNTRUSTED] = 4, [SIG_GOOD] = 5};
    out->sig = SIG_NONE;
    out->error[0] = 0;
    for (int i = 0; i < 8 && smime_der_take(&set.body, 0x30, &it); i++) {
        CryptoResult t = {0};
        t.sig = judge(o, it.body, text_of, &type.body, &certs, &t);
        if (rank[t.sig] <= rank[out->sig]) continue;
        out->sig = t.sig;
        memcpy(out->signer, t.signer, sizeof t.signer);
        memcpy(out->fingerprint, t.fingerprint, sizeof t.fingerprint);
        memcpy(out->error, t.error, sizeof t.error);
        out->why = t.why;
        out->signed_at = t.signed_at;
        out->list = t.list, out->by_certificate = t.by_certificate;
    }
    vec_free(&certs);
    buf_add(text, text_of.p, text_of.n);
    return true;
broken:
    vec_free(&certs);
    out->sig = SIG_BAD;
    say(out, tr("The signature is damaged."));
    if (detached) buf_add(text, detached->p, detached->n);
    return false;
}

// ── Keys of encrypted letters ───────────────────────────────────
static int wrap_bits(Der oid) { return oid.n == 9 && !memcmp(oid.p, OID_AES, 8) ? (oid.p[8] == 5 ? 128 : oid.p[8] == 25 ? 192 : oid.p[8] == 45 ? 256 : 0) : 0; }
static const struct { char oid[12]; u8 n; int hash; bool hkdf; } KDFS[] = {
    {"\x2b\x81\x05\x10\x86\x48\x3f\x00\x02", 9, 160, false}, {"\x2b\x81\x04\x01\x0b\x01", 6, 256, false}, {"\x2b\x81\x04\x01\x0b\x02", 6, 384, false},
    {"\x2b\x81\x04\x01\x0b\x03", 6, 512, false}, {"\x2a\x86\x48\x86\xf7\x0d\x01\x09\x10\x03\x13", 11, 256, true},
    {"\x2a\x86\x48\x86\xf7\x0d\x01\x09\x10\x03\x14", 11, 384, true}, {"\x2a\x86\x48\x86\xf7\x0d\x01\x09\x10\x03\x15", 11, 512, true}};
static bool agree(int type, const u8 *scalar, Der point, u8 out[48], size_t *n) {
    if (type == PK_X25519) { *n = 32; return point.n == 32 && x25519_shared(out, scalar, point.p); }
    *n = type == PK_P256 ? 32 : 48;
    return point.n == 2 * *n + 1 && ecdh(type == PK_P256 ? EC_P256 : EC_P384, out, scalar, point.p, point.n);
}
// The key that wraps the key: from the shared secret and what both sides know (RFC 5753, 7.2)
static void derive_kek(int hash, bool hkdf, const u8 *z, size_t zn, Der wrap_alg, Der ukm, int bits, Aes *kek) {
    Buf info = {0};
    size_t at = smime_der_open(&info, 0x30);
    buf_add(&info, wrap_alg.p, wrap_alg.n);
    if (ukm.p) { size_t u = smime_der_open(&info, 0xA0); smime_der_put(&info, 0x04, ukm.p, ukm.n); smime_der_close(&info, u); }
    size_t s = smime_der_open(&info, 0xA2);
    smime_der_put(&info, 0x04, (u8[]){0, 0, (u8)(bits >> 8), (u8)bits}, 4);
    smime_der_close(&info, s);
    smime_der_close(&info, at);
    u8 key[64], prk[64];
    if (hkdf) {
        hkdf_extract(hash, NULL, 0, z, zn, prk);
        hkdf_expand(hash, prk, info.p, info.n, key, (size_t)bits / 8);
    } else for (u32 i = 1, have = 0; have < (u32)bits / 8; i++) {
        Hash h;
        u8 t[64];
        hash_init(&h, hash);
        hash_add(&h, z, zn);
        hash_add(&h, (u8[]){0, 0, 0, (u8)i}, 4);
        hash_add(&h, info.p, info.n);
        u32 n = (u32)hash_end(&h, t);
        n = MIN(n, (u32)bits / 8 - have);
        memcpy(key + have, t, n);
        have += n;
        wipe(t, sizeof t);
    }
    aes_init(kek, key, bits);
    wipe(key, sizeof key);
    wipe(prk, sizeof prk);
    buf_free(&info);
}
// In key goes something random; it stays when the padding is wrong. *fits then is 0, and the
// caller goes on as if nothing had happened: the answer must not tell the two cases apart
static bool open_rsa(Der alg, Der sealed, const PrivKey *k, u8 *key, size_t n, u32 *fits) {
    Der oid, par;
    u8 in[1024] = {0}, em[1024], t[32];
    WIPE_AFTER(em); WIPE_AFTER(t);
    if (k->type != PK_RSA || !smime_der_alg(alg, &oid, &par) || sealed.n > k->nn) return false;
    int kind = 160, mgf = 160;
    bool oaep = OID_IS(oid, OID_OAEP);
    if (oaep && par.n) {
        DerItem seq, x, a;
        Der id, p;
        if (!smime_der_take(&par, 0x30, &seq)) return false;
        if (smime_der_take(&seq.body, 0xA0, &x)) { if (!smime_der_take(&x.body, 0x30, &a) || !smime_der_alg(a.body, &id, &p)) return false; kind = smime_digest_kind(id); }
        if (smime_der_take(&seq.body, 0xA1, &x)) {
            if (!smime_der_take(&x.body, 0x30, &a) || !smime_der_alg(a.body, &id, &p) || !OID_IS(id, OID_MGF1) || !smime_der_take(&p, 0x30, &a) ||
                !smime_der_alg(a.body, &id, &p)) return false;
            mgf = smime_digest_kind(id);
        }
        if (seq.body.n || !kind || !mgf) return false; // a label: nobody uses it
    } else if (!oaep && !OID_IS(oid, OID_RSA)) return false;
    memcpy(in + k->nn - sealed.n, sealed.p, sealed.n);
    if (!rsa_private(k->n, k->nn, k->d, k->dn, in, k->nn, em)) return false;
    *fits = oaep ? pgp_rsa_unpad_oaep(kind, mgf, em, k->nn, t, n) : pgp_rsa_unpad_pkcs1(em, k->nn, t, n);
    for (size_t i = 0; i < n; i++) key[i] = (u8)((key[i] & ~*fits) | (t[i] & *fits));
    return true;
}
static bool open_agreed(Der alg, Der point, Der ukm, Der sealed, const PrivKey *k, u8 *key, size_t n) {
    Der oid, wrap, wid, none;
    DerItem w;
    u8 z[48], t[40];
    WIPE_AFTER(z); WIPE_AFTER(t);
    size_t zn;
    if (!smime_der_alg(alg, &oid, &wrap)) return false;
    Der whole = wrap;
    if (!smime_der_take(&wrap, 0x30, &w) || !smime_der_alg(w.body, &wid, &none)) return false;
    int bits = wrap_bits(wid);
    if (!bits || sealed.n != n + 8) return false;
    for (int i = 0; i < COUNT(KDFS); i++) {
        if (oid.n != KDFS[i].n || memcmp(oid.p, KDFS[i].oid, oid.n)) continue;
        if (!agree(k->type, k->d, point, z, &zn)) return false;
        Aes kek;
        WIPE_AFTER(kek);
        derive_kek(KDFS[i].hash, KDFS[i].hkdf, z, zn, whole, ukm, bits, &kek);
        bool ok = pgp_key_unwrap(&kek, sealed.p, sealed.n, t);
        if (ok) memcpy(key, t, n);
        return ok;
    }
    return false;
}
typedef enum { FOUND_NOT, FOUND_LOCKED, FOUND_BROKEN, FOUND_KEY } Found;
static Found find_key(const Open *o, Der list, u8 *key, size_t n, u32 *fits) {
    Found best = FOUND_NOT;
    DerItem it;
    for (int count = 0; count < 200 && der_next(&list, &it); count++) {
        Der d = it.body, point = {0}, ukm = {0};
        DerItem who, alg, sealed, x, y;
        u32 ver;
        DerItem keys = {0};
        if (it.tag == 0x30) { // key transport
            if (!smime_der_small(&d, &ver) || !der_next(&d, &who) || !smime_der_take(&d, 0x30, &alg) || !smime_der_take(&d, 0x04, &sealed)) continue;
        } else if (it.tag == 0xA1) { // key agreement, with a key made for this letter
            if (!smime_der_small(&d, &ver) || !smime_der_take(&d, 0xA0, &x) || !smime_der_take(&x.body, 0xA1, &y) ||
                !smime_der_take(&y.body, 0x30, &x) || !smime_der_take(&y.body, 0x03, &x) || x.body.n < 2) continue;
            point = (Der){x.body.p + 1, x.body.n - 1};
            if (smime_der_take(&d, 0xA1, &x)) { if (!smime_der_take(&x.body, 0x04, &y)) continue; ukm = y.body; }
            if (!smime_der_take(&d, 0x30, &alg) || !smime_der_take(&d, 0x30, &keys)) continue;
        } else continue;
        for (int more = 0; more < 200; more++) {
            if (it.tag == 0xA1 && (!smime_der_take(&keys.body, 0x30, &x) || !der_next(&x.body, &who) || !smime_der_take(&x.body, 0x04, &sealed))) break;
            for (int i = 0; i < o->store.n; i++) {
                const StoredCert *s = &o->store.v[i];
                if (!s->key.n || !is_cert(who, &s->c)) continue;
                PrivKey k;
                Found f = FOUND_LOCKED;
                if (smime_store_unlock(s, &k)) {
                    bool ok = it.tag == 0x30 ? open_rsa(alg.body, sealed.body, &k, key, n, fits) : open_agreed(alg.body, point, ukm, sealed.body, &k, key, n);
                    f = ok ? FOUND_KEY : FOUND_BROKEN;
                }
                wipe(&k, sizeof k);
                best = MAX(best, f);
                if (f == FOUND_KEY) return f;
            }
            if (it.tag != 0xA1) break;
        }
    }
    return best;
}
static bool open_enveloped(Open *o, Der d, bool with_code, Buf *text) {
    CryptoResult *out = o->out;
    DerItem seq, set, info, type, alg, body, attrs = {0}, mac = {0};
    u32 ver, fits = ~0u;
    Enc e;
    Buf in = {0};
    u8 key[32];
    bool ok = false;
    out->encrypted = true;
    if (!smime_der_take(&d, 0x30, &seq) || !smime_der_small(&seq.body, &ver)) goto damaged;
    smime_der_take(&seq.body, 0xA0, &set); // certificates of the sender
    if (!smime_der_take(&seq.body, 0x31, &set) || !smime_der_take(&seq.body, 0x30, &info) || !smime_der_take(&info.body, 0x06, &type) || !smime_der_take(&info.body, 0x30, &alg) ||
        !der_next(&info.body, &body) || !smime_der_implicit(&body, &in)) goto damaged;
    if (!smime_enc_read(alg.body, &e) || (e.kind == ENC_AES_GCM) != with_code) { say(out, tr("This letter uses a cipher that is not supported.")); goto out; }
    if (with_code) {
        smime_der_take(&seq.body, 0xA1, &attrs);
        if (!smime_der_take(&seq.body, 0x04, &mac) || mac.body.n != 16) goto damaged;
    }
    random_bytes(key, sizeof key);
    switch (find_key(o, set.body, key, (size_t)e.key_n, &fits)) {
    case FOUND_NOT: say(out, tr("This letter was encrypted for a certificate you do not have.")); goto out;
    case FOUND_LOCKED: say(out, tr("Your key for this letter could not be opened. Unlock your keyring and try again.")); goto out;
    case FOUND_BROKEN: goto damaged;
    case FOUND_KEY: break;
    }
    if (with_code) {
        Buf aad = {0};
        if (attrs.whole.p) { buf_add(&aad, attrs.whole.p, attrs.whole.n); aad.p[0] = 0x31; }
        u8 *t = xmalloc(in.n);
        Aes a;
        aes_init(&a, key, e.key_n * 8);
        ok = aes_gcm_open(&a, e.iv, aad.p, aad.n, (u8 *)in.p, in.n, mac.body.p, t) && fits;
        if (ok) buf_add(text, t, in.n);
        wipe(&a, sizeof a);
        wipe(t, in.n);
        free(t);
        buf_free(&aad);
    } else {
        ok = smime_enc_cbc(&e, key, (u8 *)in.p, in.n, text);
        if (!fits) { if (text->p) wipe(text->p, text->n); text->n = 0; ok = false; }
        o->no_code = ok;
    }
    if (ok) { out->decrypted = true; goto out; }
damaged:
    damaged(out);
out:
    wipe(key, sizeof key);
    buf_free(&in);
    return ok;
}

// ── The shapes a letter can have ────────────────────────────────
static bool is_mime(const Mime *m) {
    if (str_ieq(m->type, "application/pkcs7-mime") || str_ieq(m->type, "application/x-pkcs7-mime")) return true;
    return str_ieq(m->type, "application/octet-stream") && m->name && (str_ends(m->name, ".p7m") || str_ends(m->name, ".P7M"));
}
static bool is_detached(const Mime *m) {
    if (!str_ieq(m->type, "multipart/signed") || !m->child) return false;
    const char *t = m->child->next ? m->child->next->type : m->protocol;
    return str_ieq(t, "application/pkcs7-signature") || str_ieq(t, "application/x-pkcs7-signature");
}
static bool unwrap(const Mime *m, Buf *der, Der *oid, Der *inner) { // the ContentInfo around everything
    DerItem seq, id, wrap;
    Buf bin = {0};
    const char *p = m->body.p, *end = p + m->body.n;
    if (!m->body.n) return false;
    bool ok = *p == 0x30 ? smime_ber_to_der((const u8 *)p, m->body.n, der)
                         : (pem_next(&p, end, NULL, &bin) || base64_decode(m->body.p, m->body.n, &bin)) && bin.n && smime_ber_to_der((u8 *)bin.p, bin.n, der);
    buf_free(&bin);
    Der d = {(u8 *)der->p, der->n};
    if (!ok || !smime_der_take(&d, 0x30, &seq) || !smime_der_take(&seq.body, 0x06, &id) || !smime_der_take(&seq.body, 0xA0, &wrap)) return false;
    *oid = id.body;
    *inner = wrap.body;
    return true;
}
static void open_part(Open *o, const Mime *m, int depth) {
    CryptoResult *out = o->out;
    Buf der = {0}, text = {0};
    Der oid, d;
    if (is_detached(m)) {
        const Mime *part = m->child, *sig = part->next;
        Buf canon = {0};
        buf_add(&canon, "", 0);
        for (size_t i = 0; i < part->raw_n; i++) { // signed as it travelled: with CR LF
            if (part->raw[i] == '\n' && (!i || part->raw[i - 1] != '\r')) buf_ch(&canon, '\r');
            buf_ch(&canon, part->raw[i]);
        }
        if (!sig || sig->next) { out->sig = SIG_BAD; say(out, tr("This signed letter has parts the signature does not cover.")); }
        else if (!unwrap(sig, &der, &oid, &d) || !OID_IS(oid, OID_SIGNED)) { out->sig = SIG_BAD; say(out, tr("The signature is damaged.")); }
        else open_signed(o, d, &canon, &text);
        if (!text.n) buf_add(&text, canon.p, canon.n);
        buf_free(&canon);
    } else if (!unwrap(m, &der, &oid, &d)) { damaged(out); if (depth) buf_add(&text, m->raw, m->raw_n); }
    else if (OID_IS(oid, OID_SIGNED)) open_signed(o, d, NULL, &text);
    else if (OID_IS(oid, OID_ENVELOPED)) open_enveloped(o, d, false, &text);
    else if (OID_IS(oid, OID_AUTH_ENVELOPED)) open_enveloped(o, d, true, &text);
    else say(out, tr("This is a kind of S/MIME letter that is not supported."));
    if (text.n) { // a layer inside, as when a letter was signed and then encrypted
        Mime *in = depth < 4 ? mime_foreign(text.p, text.n, NULL) : NULL;
        bool more = in && (is_mime(in) || is_detached(in));
        if (more) open_part(o, in, depth + 1);
        if (!more) { if (out->plain.p) wipe(out->plain.p, out->plain.n); buf_free(&out->plain); out->plain = text; text = (Buf){0}; }
        mime_free(in);
    }
    if (text.p) wipe(text.p, text.n);
    buf_free(&text);
    buf_free(&der);
}
CLEAN_VOID(smime_open, BELOW_256K, (const Mime *m, const char *passphrase, CryptoResult *out), (m, passphrase, out)) {
    (void)passphrase; // our keys are locked by the Secret Service, not by a passphrase
    *out = (CryptoResult){0};
    if (!m || (!is_mime(m) && !is_detached(m))) return;
    char *from = m->headers ? mime_header(m->headers, "From", false) : NULL;
    Open o = {.out = out, .has_headers = from};
    free(from);
    pgp_from_address(m->headers, o.from, sizeof o.from);
    smime_store_load(&o.store);
    open_part(&o, m, 0);
    if (out->encrypted && !out->decrypted) { if (out->plain.p) wipe(out->plain.p, out->plain.n); buf_free(&out->plain); }
    // CBC does not notice changes (EFAIL). Only a signature inside can
    if (o.no_code && out->sig != SIG_GOOD && !out->error[0]) say(out, tr("This kind of encryption does not show whether the letter was changed on the way."));
    vec_free(&o.lists);
    smime_store_free(&o.store);
}

// ── Writing ─────────────────────────────────────────────────────
static int attr_order(const void *a, const void *b) {
    const Buf *x = a, *y = b;
    int s = memcmp(x->p, y->p, MIN(x->n, y->n));
    return s ? s : (x->n > y->n) - (x->n < y->n);
}
static size_t attr_open(Buf *b, u8 last, size_t *set) {
    size_t at = smime_der_open(b, 0x30);
    smime_der_put(b, 0x06, (u8[]){0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 1, 9, last}, 9);
    *set = smime_der_open(b, 0x31);
    return at;
}
static size_t info_open(Buf *b, const char *oid, size_t on, size_t *wrap) { // ContentInfo
    size_t at = smime_der_open(b, 0x30);
    smime_der_put(b, 0x06, oid, on);
    *wrap = smime_der_open(b, 0xA0);
    return at;
}
static bool sign_with(const PrivKey *k, int kind, const Buf *msg, Buf *b) { // the algorithm, then the signature
    u8 h[64], sig[1024];
    size_t n = digest_of(kind, (Der){(u8 *)msg->p, msg->n}, h);
    if (k->type == PK_RSA) {
        smime_der_alg_put(b, OID_RSA, 9, true);
        if (!pgp_rsa_sign_pkcs1((Bytes){k->n, k->nn}, (Bytes){k->d, k->dn}, kind, h, sig)) return false;
        smime_der_put(b, 0x04, sig, k->nn);
        return true;
    }
    if (k->type == PK_ED25519) {
        smime_der_alg_put(b, OID_ED25519, 3, false);
        ed25519_sign(sig, msg->p, msg->n, k->d, k->pub);
        smime_der_put(b, 0x04, sig, 64);
        return true;
    }
    Buf der = {0};
    smime_der_alg_put(b, kind == 256 ? "\x2a\x86\x48\xce\x3d\x04\x03\x02" : "\x2a\x86\x48\xce\x3d\x04\x03\x03", 8, false);
    bool ok = ecdsa_sign(k->type == PK_P256 ? EC_P256 : EC_P384, h, n, k->d, &der);
    smime_der_put(b, 0x04, der.p, der.n);
    buf_free(&der);
    return ok;
}
// As smime_store_find, and what the disk knows is asked first
static const StoredCert *find_sure(StoredCerts *s, const char *email, bool secret, bool encrypt, Withdrawn *is, Looked *at) {
    const StoredCert *x;
    for (int i = 0; i < s->n && (x = smime_store_find(s, email, secret, encrypt)); i++) {
        const Withdrawn w = *is = smime_list_look_stored(s, x, at);
        if (w.is != LIST_WITHDRAWN) return x;
        s->v[x - s->v].withdrawn = w.when; // the next best, if there is one
    }
    return NULL;
}
static void nobodys(const char *email, char err[CRYPT_ERR]) { // why there is none for him
    char name[256], day[60];
    i64 when;
    if (!smime_withdrawn(email, name, &when)) { CRYPT_SAY(err, tr("There is no valid certificate for %.200s."), email); return; }
    cert_show_day(day, when);
    CRYPT_SAY(err, tr("The certificate for %.200s was withdrawn by its issuer on %s, so nothing can be encrypted for it."), email, day);
}
CLEAN(bool, smime_sign, BELOW_256K, (const char *p, size_t n, const char *email, Buf *out, char err[CRYPT_ERR]), (p, n, email, out, err)) {
    err[0] = 0;
    StoredCerts store = {0};
    smime_store_load(&store);
    PrivKey k;
    Buf b = {0}, canon = {0}, attrs[4] = {0}, all = {0}, dig = {0};
    bool ok = false;
    const StoredCert *me = find_sure(&store, email, true, false, &(Withdrawn){0}, NULL);
    if (!me) { CRYPT_SAY(err, tr("You have no valid certificate of your own for %.200s."), email ? email : tr("this address")); goto out; }
    if (!smime_store_unlock(me, &k)) { CRYPT_SAY(err, tr("Your key could not be opened. Unlock your keyring and try again.")); goto out; }
    int kind = k.type == PK_ED25519 ? 512 : k.type == PK_P384 ? 384 : 256;
    for (size_t i = 0; i < n; i++) { if (p[i] == '\n' && (!i || p[i - 1] != '\r')) buf_ch(&canon, '\r'); buf_ch(&canon, p[i]); }
    u8 h[64];
    size_t hn = digest_of(kind, (Der){(u8 *)canon.p, canon.n}, h), set, at;

    at = attr_open(&attrs[0], 3, &set);
    smime_der_put(&attrs[0], 0x06, OID_DATA, 9);
    smime_der_close(&attrs[0], set); smime_der_close(&attrs[0], at);
    at = attr_open(&attrs[1], 4, &set);
    smime_der_put(&attrs[1], 0x04, h, hn);
    smime_der_close(&attrs[1], set); smime_der_close(&attrs[1], at);
    at = attr_open(&attrs[2], 5, &set);
    char t[24], utc[24];
    time_iso(t, time(NULL)); // "2026-12-24T10:00:00Z", as "261224100000Z"
    snprintf(utc, sizeof utc, "%.2s%.2s%.2s%.2s%.2s%.2sZ", t + 2, t + 5, t + 8, t + 11, t + 14, t + 17);
    smime_der_put(&attrs[2], 0x17, utc, 13);
    smime_der_close(&attrs[2], set); smime_der_close(&attrs[2], at);
    at = attr_open(&attrs[3], 15, &set); // what we can read
    size_t caps = smime_der_open(&attrs[3], 0x30);
    static const char *const can[] = {OID_AES "\x2e", OID_AES "\x06", OID_AES "\x2a", OID_AES "\x02", OID_OAEP};
    for (int i = 0; i < COUNT(can); i++) smime_der_alg_put(&attrs[3], can[i], 9, false);
    smime_der_close(&attrs[3], caps); smime_der_close(&attrs[3], set); smime_der_close(&attrs[3], at);
    qsort(attrs, 4, sizeof *attrs, attr_order);
    set = smime_der_open(&all, 0x31);
    for (int i = 0; i < 4; i++) buf_add(&all, attrs[i].p, attrs[i].n);
    smime_der_close(&all, set);

    size_t wrap, info = info_open(&b, OID_SIGNED, 9, &wrap), sd = smime_der_open(&b, 0x30);
    smime_der_uint(&b, 1);
    smime_der_alg_put(&dig, kind == 256 ? OID_SHA2 "\x01" : kind == 384 ? OID_SHA2 "\x02" : OID_SHA2 "\x03", 9, false);
    smime_der_put(&b, 0x31, dig.p, dig.n);
    at = smime_der_open(&b, 0x30);
    smime_der_put(&b, 0x06, OID_DATA, 9);
    smime_der_close(&b, at);
    at = smime_der_open(&b, 0xA0); // our certificate, and the ones up to the root
    const Cert *c = &me->c;
    for (int up = 0; c && up < 8; up++) {
        buf_add(&b, c->whole.p, c->whole.n);
        const Cert *next = NULL;
        for (int i = 0; i < store.n && !same(c->issuer, c->subject); i++) {
            const Cert *x = &store.v[i].c;
            if (x->is_ca && same(x->subject, c->issuer) && !same(x->subject, x->issuer)) next = x;
        }
        c = next;
    }
    smime_der_close(&b, at);
    size_t infos = smime_der_open(&b, 0x31), one = smime_der_open(&b, 0x30);
    smime_der_uint(&b, 1);
    put_who(&b, &me->c);
    buf_add(&b, dig.p, dig.n);
    size_t from = b.n;
    buf_add(&b, all.p, all.n);
    b.p[from] = (char)0xA0;
    ok = sign_with(&k, kind, &all, &b);
    smime_der_close(&b, one); smime_der_close(&b, infos); smime_der_close(&b, sd); smime_der_close(&b, wrap); smime_der_close(&b, info);
    if (ok) buf_add(out, b.p, b.n); else CRYPT_SAY(err, tr("The letter could not be signed with this certificate."));
out:
    wipe(&k, sizeof k);
    for (int i = 0; i < 4; i++) buf_free(&attrs[i]);
    buf_free(&b); buf_free(&canon); buf_free(&all); buf_free(&dig);
    smime_store_free(&store);
    return ok;
}
static bool seal_agreed(const Cert *c, const u8 *key, size_t n, Buf *b) {
    int kdf = c->key_type == PK_P256 ? 1 : c->key_type == PK_P384 ? 2 : 4;
    size_t wide = c->key_type == PK_P384 ? 48 : 32, zn, pn = c->key_type == PK_X25519 ? 32 : 2 * wide + 1;
    u8 scalar[48], point[98] = {0}, z[48], w[40];
    WIPE_AFTER(scalar); WIPE_AFTER(z);
    if (c->key_type == PK_X25519) { random_bytes(scalar, 32); x25519_base(point + 1, scalar); }
    else for (int tries = 0;; tries++) {
        random_bytes(scalar, wide);
        if (ec_public(c->key_type == PK_P256 ? EC_P256 : EC_P384, point + 1, scalar)) break;
        if (tries > 100) return false;
    }
    bool ok = agree(c->key_type, scalar, c->key_point, z, &zn);
    Buf wrap = {0};
    smime_der_alg_put(&wrap, OID_AES "\x2d", 9, false);
    if (ok) {
        Aes kek;
        derive_kek(KDFS[kdf].hash, KDFS[kdf].hkdf, z, zn, (Der){(u8 *)wrap.p, wrap.n}, (Der){0}, 256, &kek);
        pgp_key_wrap(&kek, key, n, w);
        wipe(&kek, sizeof kek);
        size_t at = smime_der_open(b, 0xA1);
        smime_der_uint(b, 3);
        size_t who = smime_der_open(b, 0xA0), pub = smime_der_open(b, 0xA1), alg = smime_der_open(b, 0x30);
        if (c->key_type == PK_X25519) smime_der_put(b, 0x06, OID_X25519, 3);
        else {
            smime_der_put(b, 0x06, OID_EC, 7);
            if (c->key_type == PK_P256) smime_der_put(b, 0x06, OID_P256, 8); else smime_der_put(b, 0x06, OID_P384, 5);
        }
        smime_der_close(b, alg);
        smime_der_put(b, 0x03, point, pn + 1);
        smime_der_close(b, pub); smime_der_close(b, who);
        alg = smime_der_open(b, 0x30);
        smime_der_put(b, 0x06, KDFS[kdf].oid, KDFS[kdf].n);
        buf_add(b, wrap.p, wrap.n);
        smime_der_close(b, alg);
        size_t keys = smime_der_open(b, 0x30), one = smime_der_open(b, 0x30);
        put_who(b, c);
        smime_der_put(b, 0x04, w, n + 8);
        smime_der_close(b, one); smime_der_close(b, keys); smime_der_close(b, at);
    }
    buf_free(&wrap);
    return ok;
}
static bool seal_rsa(const Cert *c, bool oaep, const u8 *key, size_t n, Buf *b) {
    u8 sealed[1024];
    Bytes m = {c->key_n.p, c->key_n.n}, e = {c->key_e.p, c->key_e.n};
    size_t at = smime_der_open(b, 0x30);
    smime_der_uint(b, 0);
    put_who(b, c);
    if (oaep) {
        size_t alg = smime_der_open(b, 0x30);
        smime_der_put(b, 0x06, OID_OAEP, 9);
        size_t par = smime_der_open(b, 0x30), x = smime_der_open(b, 0xA0);
        smime_der_alg_put(b, OID_SHA2 "\x01", 9, true);
        smime_der_close(b, x);
        x = smime_der_open(b, 0xA1);
        size_t mgf = smime_der_open(b, 0x30);
        smime_der_put(b, 0x06, OID_MGF1, 9);
        smime_der_alg_put(b, OID_SHA2 "\x01", 9, true);
        smime_der_close(b, mgf); smime_der_close(b, x); smime_der_close(b, par); smime_der_close(b, alg);
    } else smime_der_alg_put(b, OID_RSA, 9, true);
    bool ok = oaep ? pgp_rsa_seal_oaep(m, e, 256, key, n, sealed) : pgp_rsa_seal_pkcs1(m, e, key, n, sealed);
    smime_der_put(b, 0x04, sealed, m.n);
    smime_der_close(b, at);
    return ok;
}
static const char in_doubt[] = "It is not known whether the certificate for %.200s was withdrawn, so nothing was encrypted for it.";
bool smime_in_doubt(const char *err) { // the text may be older than a change of the language
    for (int k = 0; k < 2; k++) {
        const char *s = k ? in_doubt : tr(in_doubt), *hole = strstr(s, "%.200s"), *tail = hole + 6;
        const size_t n = strlen(err), t = strlen(tail), h = (size_t)(hole - s);
        if (n > h + t && !memcmp(err, s, h) && !strcmp(err + n - t, tail)) return true;
    }
    return false;
}
CLEAN(bool, smime_encrypt, BELOW_256K, (const char *p, size_t n, const char *const *emails, Buf *out, char err[CRYPT_ERR]), (p, n, emails, out, err)) {
    err[0] = 0;
    StoredCerts store = {0};
    smime_store_load(&store);
    Vec(const StoredCert *) to = {0};
    Vec(Looked) ways = {0};
    Vec(int) whose = {0};
    Buf b = {0}, body = {0};
    u8 key[32], iv[16], tag[16];
    bool ok = false, gcm = true, agreed = false;
    for (int i = 0; emails && emails[i]; i++) {
        Withdrawn is = {0};
        Looked at;
        const StoredCert *c = find_sure(&store, emails[i], false, true, &is, &at);
        if (!c) { nobodys(emails[i], err); goto out; }
        if (!smime_may_seal(c, &is)) { CRYPT_SAY(err, tr(in_doubt), emails[i]); goto out; }
        bool twice = false;
        for (int k = 0; k < to.n; k++) twice |= to.v[k] == c;
        if (!twice) vec_push(&to, c), vec_push(&ways, at), vec_push(&whose, i);
        // Our own program can read it, whatever nobody told us
        gcm &= c->marks & CAP_GCM || c->key.n;
        agreed |= c->c.key_type != PK_RSA;
    }
    if (!to.n) { CRYPT_SAY(err, tr("There is nobody to encrypt this for.")); goto out; }
    random_bytes(key, 32);
    random_bytes(iv, 16);
    Aes a;
    aes_init(&a, key, 256);
    if (gcm) {
        u8 *t = xmalloc(n);
        aes_gcm_seal(&a, iv, NULL, 0, (const u8 *)p, n, t, tag);
        buf_add(&body, t, n);
        free(t);
    } else pgp_cbc_encrypt(&a, iv, (const u8 *)p, n, &body);
    wipe(&a, sizeof a);

    size_t wrap, info = gcm ? info_open(&b, OID_AUTH_ENVELOPED, 11, &wrap) : info_open(&b, OID_ENVELOPED, 9, &wrap), ed = smime_der_open(&b, 0x30);
    smime_der_uint(&b, !gcm && agreed ? 2 : 0);
    // SET OF: sorted like every set
    Vec(Buf) locks = {0};
    // Somebody may have been withdrawn while the others were looked at, or whoever signs his list, or one of the lists has run out. So the whole question once
    // more, by the same function, and until the last key is wrapped no record changes: it is for these as they are now, or for nobody
    int gone = -1, over = -1; // over: it is not known any more, or something else is not
    smime_store_hold();
    for (int i = 0; i < to.n && gone < 0 && over < 0; i++) {
        const Withdrawn is = smime_list_again(to.v[i], &ways.v[i]);
        if (is.is == LIST_WITHDRAWN) gone = i; else if (!smime_may_seal(to.v[i], &is)) over = i;
    }
    ok = gone < 0 && over < 0;
    for (int i = 0; i < to.n && ok; i++) {
        Buf x = {0};
        ok = to.v[i]->c.key_type == PK_RSA ? seal_rsa(&to.v[i]->c, to.v[i]->marks & CAP_OAEP, key, 32, &x) : seal_agreed(&to.v[i]->c, key, 32, &x);
        vec_push(&locks, x);
    }
    smime_store_let();
    if (gone >= 0) CRYPT_SAY(err, tr("The certificate for %.200s was withdrawn by its issuer, so nothing was encrypted for it."), emails[whose.v[gone]]);
    else if (over >= 0) CRYPT_SAY(err, tr(in_doubt), emails[whose.v[over]]); // whoever sends it looks and asks once more
    if (ok) qsort(locks.v, (size_t)locks.n, sizeof *locks.v, attr_order);
    size_t set = smime_der_open(&b, 0x31);
    for (int i = 0; i < locks.n; i++) { buf_add(&b, locks.v[i].p, locks.v[i].n); buf_free(&locks.v[i]); }
    vec_free(&locks);
    smime_der_close(&b, set);
    size_t ci = smime_der_open(&b, 0x30);
    smime_der_put(&b, 0x06, OID_DATA, 9);
    size_t alg = smime_der_open(&b, 0x30);
    if (gcm) {
        smime_der_put(&b, 0x06, OID_AES "\x2e", 9);
        size_t par = smime_der_open(&b, 0x30);
        smime_der_put(&b, 0x04, iv, 12);
        smime_der_uint(&b, 16);
        smime_der_close(&b, par);
    } else {
        smime_der_put(&b, 0x06, OID_AES "\x2a", 9);
        smime_der_put(&b, 0x04, iv, 16);
    }
    smime_der_close(&b, alg);
    smime_der_put(&b, 0x80, body.p, body.n);
    smime_der_close(&b, ci);
    if (gcm) smime_der_put(&b, 0x04, tag, 16);
    smime_der_close(&b, ed); smime_der_close(&b, wrap); smime_der_close(&b, info);
    if (ok) buf_add(out, b.p, b.n); else if (gone < 0 && over < 0) CRYPT_SAY(err, tr("The letter could not be encrypted."));
out:
    wipe(key, sizeof key);
    vec_free(&ways), vec_free(&whose);
    vec_free(&to);
    buf_free(&b);
    buf_free(&body);
    smime_store_free(&store);
    return ok;
}
