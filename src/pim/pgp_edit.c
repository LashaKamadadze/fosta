// Making a key, and changing one: passphrase, expiry, addresses, revocation.
#include "pim/pgp_int.h"
#include <time.h>
#include <unistd.h>

static void uid_hash(Hash *h, Bytes id) {
    u8 head[5] = {0xB4, (u8)(id.n >> 24), (u8)(id.n >> 16), (u8)(id.n >> 8), (u8)id.n};
    hash_add(h, head, 5);
    hash_add(h, id.p, id.n);
}
static bool uid_text(const char *name, const char *email, Buf *uid) { // "Name <address>"
    if (!email || !strchr(email, '@') || strpbrk(email, "<> \t\r\n") || strlen(email) > 200) return false;
    for (const char *p = name ? name : "", *end = p + strlen(p); p < end && uid->n < 200;) {
        u32 cp = utf8_next(&p, end);
        if (cp >= ' ' && cp != '<' && cp != '>' && cp != '(' && cp != ')') buf_utf8(uid, cp);
    }
    if (uid->n) buf_fmt(uid, " <%s>", email); else buf_str(uid, email);
    return true;
}

// ── A new key: Ed25519 to certify and sign, X25519 to encrypt ───
// In the older encoding, which GnuPG and all others read
static void make_pair(bool encrypts, u32 created, const char *pass, Buf *pub, Buf *all, Secret *s) {
    static const u8 ed[] = {9, 0x2B, 6, 1, 4, 1, 0xDA, 0x47, 0x0F, 1}, x[] = {10, 0x2B, 6, 1, 4, 1, 0x97, 0x55, 1, 5, 1}, kdf[] = {3, 1, 8, 9};
    u8 point[33] = {0x40}, big[32];
    random_bytes(s->d, 32);
    s->n = 32;
    if (encrypts) { s->d[0] &= 248; s->d[31] = (u8)((s->d[31] & 127) | 64); x25519_base(point + 1, s->d); }
    else ed25519_public(point + 1, s->d);
    pgp_put_be(pub, 4, 1);
    pgp_put_be(pub, created, 4);
    pgp_put_be(pub, encrypts ? ALG_ECDH : ALG_EDDSA, 1);
    if (encrypts) buf_add(pub, x, sizeof x); else buf_add(pub, ed, sizeof ed);
    pgp_put_mpi(pub, point, 33);
    if (encrypts) buf_add(pub, kdf, sizeof kdf);
    for (int i = 0; i < 32; i++) big[i] = s->d[encrypts ? 31 - i : i];
    Buf mpi = {.secret = true};
    pgp_put_mpi(&mpi, big, 32);
    pgp_key_secret_put((Bytes){(u8 *)pub->p, pub->n}, encrypts, &mpi, pass, all);
    buf_free(&mpi);
    wipe(big, sizeof big);
}
CLEAN(bool, pgp_generate, BELOW_256K, (const char *name, const char *email, const char *pass, char err[CRYPT_ERR]), (name, email, pass, err)) {
    err[0] = 0;
    Buf uid = {0}, pub[2] = {0}, all[2] = {{.secret = true}, {.secret = true}}, subs = {0}, sig = {0}, out = {.secret = true};
    if (!uid_text(name, email, &uid)) { CRYPT_SAY(err, tr("A key needs an email address.")); return false; }
    i64 now = time(NULL);
    Secret s[2];
    PgpKey k[2];
    for (int i = 0; i < 2; i++) {
        make_pair(i, (u32)now, pass, &pub[i], &all[i], &s[i]);
        pgp_key_parse((Bytes){(u8 *)pub[i].p, pub[i].n}, false, &k[i]);
    }
    // The user id, with what this key wants to receive: AES, AEAD where the sender can
    SigMaker m;
    pgp_subpacket(&subs, 27, &(u8){CAN_CERTIFY | CAN_SIGN}, 1);
    pgp_subpacket(&subs, 11, (u8[]){9, 8, 7}, 3);
    pgp_subpacket(&subs, 21, (u8[]){10, 9, 8}, 3);
    pgp_subpacket(&subs, 22, (u8[]){2, 1, 0}, 3);
    pgp_subpacket(&subs, 25, &(u8){1}, 1);
    pgp_subpacket(&subs, 30, &(u8){1 | 8}, 1);
    pgp_subpacket(&subs, 39, (u8[]){9, AEAD_OCB, 7, AEAD_OCB}, 4);
    pgp_sigmake_begin(&m, &k[0], 0x13);
    pgp_key_hash(&m.h, &k[0]);
    uid_hash(&m.h, (Bytes){(u8 *)uid.p, uid.n});
    bool ok = pgp_sigmake_end(&m, &s[0], now, &subs, &sig);
    pgp_pkt_put(&out, PKT_SECKEY, all[0].p, all[0].n);
    pgp_pkt_put(&out, PKT_UID, uid.p, uid.n);
    pgp_pkt_put(&out, PKT_SIG, sig.p, sig.n);
    subs.n = sig.n = 0;
    pgp_subpacket(&subs, 27, &(u8){CAN_ENCRYPT}, 1);
    pgp_sigmake_begin(&m, &k[0], 0x18);
    pgp_key_hash(&m.h, &k[0]);
    pgp_key_hash(&m.h, &k[1]);
    ok = ok && pgp_sigmake_end(&m, &s[0], now, &subs, &sig);
    pgp_pkt_put(&out, PKT_SECSUB, all[1].p, all[1].n);
    pgp_pkt_put(&out, PKT_SIG, sig.p, sig.n);
    Imported im = {0};
    ok = ok && pgp_ring_add((u8 *)out.p, out.n, &im) && im.added;
    if (im.refused) CRYPT_SAY(err, "%s", im.bad.p);
    buf_free(&im.good); buf_free(&im.bad);
    // Now, while the key is open, also the means to call it back when the passphrase is forgotten
    Rd in = pgp_rd_of(out.p, out.n);
    bool more;
    char path[4096];
    PgpCert *c = ok ? pgp_cert_read(&in, &more, NULL) : NULL;
    if (c) {
        Buf text = {0};
        pgp_rev_make(c, &s[0], now, &text);
        // The key is there all the same, and in use. It is made up for with the next change of the key (pgp_ring_edit)
        if (!text.n || !pgp_rev_path(c, path, sizeof path) || !write_file(path, text.p, text.n, 0600)) CRYPT_SAY(err, tr("The key is ready, but the file that can cancel it later could not be saved. Check that there is room on the disk."));
        buf_free(&text);
        pgp_cert_free(c);
    }
    if (!ok && !err[0]) CRYPT_SAY(err, tr("The key could not be made."));
    wipe(s, sizeof s);
    for (int i = 0; i < 2; i++) { buf_free(&all[i]); buf_free(&pub[i]); }
    buf_free(&uid); buf_free(&subs); buf_free(&sig); buf_free(&out);
    return ok;
}

// ── Passphrase ──────────────────────────────────────────────────
typedef struct { const char *old, *now; } PassArg;
static bool edit_pass(const PgpCert *c, const Secret *s, i64 now, void *arg, Buf *out, char err[CRYPT_ERR]) {
    (void)s, (void)now;
    const PassArg *a = arg;
    for (int i = 0; i < c->c.n; i++) {
        const Comp *x = &c->c.v[i];
        if (!pgp_key_has_secret(&x->key)) { pgp_comp_write(x, true, out); continue; }
        Buf plain = {.secret = true}, body = {.secret = true};
        Unlock u = pgp_key_plain(&x->key, i > 0, a->old, &plain);
        if (u == UNLOCK_OK) {
            pgp_key_secret_put(x->key.pub, i > 0, &plain, a->now, &body);
            pgp_pkt_put(out, x->tag, body.p, body.n);
            for (int k = 0; k < x->sigs.n; k++) pgp_pkt_put(out, PKT_SIG, x->sigs.v[k].p, x->sigs.v[k].n);
        } else pgp_unlock_error(u, c->name, err);
        buf_free(&plain);
        buf_free(&body);
        if (u != UNLOCK_OK) return false;
    }
    return true;
}
bool pgp_set_passphrase(const char *fingerprint, const char *old, const char *now, char err[CRYPT_ERR]) {
    return pgp_ring_edit(fingerprint, true, old, edit_pass, &(PassArg){old && *old ? old : NULL, now}, err);
}

// ── New signatures over what is there ───────────────────────────
// What the old one said, except when it was made, by whom, and until when
static void keep_words(Bytes bind, bool primary, Buf *subs) {
    Sig old;
    if (!pgp_sig_parse(bind, &old)) return;
    bool embedded = false;
    for (int area = 0; area < 2; area++) {
        Bytes a = area ? old.loose : old.hashed;
        Rd r = pgp_rd_of(a.p, a.n);
        while (pgp_rd_left(&r) && !r.bad) {
            const u8 *start = r.p;
            size_t n = pgp_rd_be(&r, 1);
            if (n >= 192 && n < 255) n = ((n - 192) << 8) + pgp_rd_be(&r, 1) + 192;
            else if (n == 255) n = pgp_rd_be(&r, 4);
            Bytes b = pgp_rd_bytes(&r, n);
            if (r.bad || !b.n) break;
            int type = b.p[0] & 127;
            if (type == 2 || type == 3 || type == 9 || type == 16 || type == 33 || (type == 25 && !primary)) continue;
            if (area ? type != 32 || embedded : false) continue; // from outside only the subkey's own signature: it proves itself
            embedded |= type == 32;
            buf_add(subs, start, (size_t)(r.p - start));
        }
    }
}
static i64 after(Bytes bind, i64 now) { // the newest signature counts, so it must be newer
    Sig old;
    return bind.n && pgp_sig_parse(bind, &old) ? MAX(now, old.created + 1) : now;
}
static bool renew(const PgpCert *c, int i, const Secret *s, i64 now, i64 expires, Buf *out) {
    const Comp *x = &c->c.v[i];
    const PgpKey *primary = &c->c.v[0].key;
    bool uid = x->tag == PKT_UID;
    const PgpKey *k = uid ? primary : &x->key;
    Buf subs = {0}, sig = {0};
    keep_words(x->bind, true, &subs);
    i64 for_ = expires - k->created;
    if (expires) pgp_subpacket(&subs, 9 | 128, (u8[]){(u8)(for_ >> 24), (u8)(for_ >> 16), (u8)(for_ >> 8), (u8)for_}, 4);
    SigMaker m;
    pgp_sigmake_begin(&m, primary, uid ? 0x13 : i ? 0x18 : 0x1F);
    pgp_key_hash(&m.h, primary);
    if (uid) uid_hash(&m.h, x->body); else if (i) pgp_key_hash(&m.h, &x->key);
    bool ok = for_ <= 0xFFFFFFFF && pgp_sigmake_end(&m, s, after(x->bind, now), &subs, &sig);
    if (ok) pgp_pkt_put(out, PKT_SIG, sig.p, sig.n);
    buf_free(&subs);
    buf_free(&sig);
    return ok;
}

// ── Expiry ──────────────────────────────────────────────────────
// A subkey that was let go earlier on purpose stays gone; one that ended with the key comes back with it
static bool goes_along(const PgpCert *c, int i, i64 now) {
    const PgpKey *k = &c->c.v[i].key, *primary = &c->c.v[0].key;
    if (!k->bound || k->revoked) return false;
    if (!k->expires || k->expires > now) return true;
    if (primary->expires && llabs(primary->expires - k->expires) < 2 * 86400) return true;
    for (int j = 1; j < c->c.n; j++) {
        const PgpKey *o = &c->c.v[j].key;
        if (o->ver && o != k && o->bound && !o->revoked && o->flags & k->flags && (o->created > k->created || !o->expires || o->expires > now)) return false;
    }
    return true;
}
static bool edit_expiry(const PgpCert *c, const Secret *s, i64 now, void *arg, Buf *out, char err[CRYPT_ERR]) {
    i64 expires = *(i64 *)arg;
    const PgpKey *primary = &c->c.v[0].key;
    if (primary->revoked) { CRYPT_SAY(err, tr("This key was withdrawn. Nothing can bring it back.")); return false; }
    if (expires && expires <= now) { CRYPT_SAY(err, tr("This day is over. Choose a later one.")); return false; }
    bool ok = true, any = false;
    for (int i = 0; ok && i < c->c.n; i++) {
        const Comp *x = &c->c.v[i];
        pgp_comp_write(x, true, out);
        bool here = !i ? x->bind.n : x->tag == PKT_UID ? x->valid && x->bind.n && primary->ver == 4 : x->key.ver && goes_along(c, i, now);
        if (!here) continue;
        ok = renew(c, i, s, now, expires, out);
        any |= !i || x->tag == PKT_UID;
    }
    return ok && any;
}
bool pgp_set_expiry(const char *fingerprint, i64 expires, const char *pass, char err[CRYPT_ERR]) {
    return pgp_ring_edit(fingerprint, true, pass, edit_expiry, &expires, err);
}

// ── Another address ─────────────────────────────────────────────
typedef struct { const char *name, *email; } AddressArg;
static bool edit_address(const PgpCert *c, const Secret *s, i64 now, void *arg, Buf *out, char err[CRYPT_ERR]) {
    const AddressArg *a = arg;
    const PgpKey *primary = &c->c.v[0].key;
    const Comp *main = NULL, *same = NULL;
    char name[256];
    snprintf(name, sizeof name, "%s", c->name);
    name[strcspn(name, "<")] = 0; // the same person, when no name is given
    for (size_t n = strlen(name); n && name[n - 1] == ' ';) name[--n] = 0;
    if (strchr(name, '@')) *name = 0;
    Buf uid = {0}, subs = {0}, sig = {0};
    bool ok = false;
    if (primary->revoked) { CRYPT_SAY(err, tr("This key was withdrawn. Nothing can bring it back.")); return false; }
    if (!uid_text(a->name && *a->name ? a->name : name, a->email, &uid)) { CRYPT_SAY(err, tr("Write a whole address, like name@example.org.")); goto out; }
    if (pgp_cert_has_email(c, a->email)) { CRYPT_SAY(err, tr("This address is on the key already.")); goto out; }
    for (int i = 0; i < c->c.n; i++) {
        const Comp *x = &c->c.v[i];
        if (x->tag != PKT_UID) continue;
        if (x->valid && x->bind.n && (!main || x->primary > main->primary)) main = x;
        if (x->body.n == uid.n && !memcmp(x->body.p, uid.p, uid.n)) same = x; // it was there once, and was revoked
    }
    if (main) {
        Sig old;
        keep_words(main->bind, false, &subs);
        if (pgp_sig_parse(main->bind, &old) && old.key_expires_in) {
            u32 v = old.key_expires_in;
            pgp_subpacket(&subs, 9 | 128, (u8[]){(u8)(v >> 24), (u8)(v >> 16), (u8)(v >> 8), (u8)v}, 4);
        }
    }
    SigMaker m;
    pgp_sigmake_begin(&m, primary, 0x13);
    pgp_key_hash(&m.h, primary);
    uid_hash(&m.h, (Bytes){(u8 *)uid.p, uid.n});
    // Later than whatever took it away
    i64 when = now;
    for (int k = 0; same && k < same->sigs.n; k++) when = after(same->sigs.v[k], when);
    if (!pgp_sigmake_end(&m, s, when, &subs, &sig)) goto out;
    bool put = false;
    for (int i = 0; i < c->c.n; i++) {
        const Comp *x = &c->c.v[i];
        if (!put && !same && x->key.ver && i) { // user ids before the subkeys
            pgp_pkt_put(out, PKT_UID, uid.p, uid.n);
            pgp_pkt_put(out, PKT_SIG, sig.p, sig.n);
            put = true;
        }
        pgp_comp_write(x, true, out);
        if (x == same) { pgp_pkt_put(out, PKT_SIG, sig.p, sig.n); put = true; }
    }
    if (!put) { pgp_pkt_put(out, PKT_UID, uid.p, uid.n); pgp_pkt_put(out, PKT_SIG, sig.p, sig.n); }
    ok = true;
out:
    buf_free(&uid);
    buf_free(&subs);
    buf_free(&sig);
    return ok;
}
bool pgp_add_address(const char *fingerprint, const char *name, const char *email, const char *pass, char err[CRYPT_ERR]) {
    return pgp_ring_edit(fingerprint, true, pass, edit_address, &(AddressArg){name, email}, err);
}

// ── Revocation ──────────────────────────────────────────────────
static bool revocation(const PgpCert *c, const Secret *s, i64 now, int why, Buf *body) {
    static const char *const words[] = {"", "There is a newer key.", "Somebody else may have this key.", "This key is no longer used."};
    const PgpKey *primary = &c->c.v[0].key;
    Buf subs = {0}, reason = {0};
    buf_ch(&reason, (char)why);
    buf_str(&reason, words[why]);
    pgp_subpacket(&subs, 29, reason.p, reason.n);
    SigMaker m;
    pgp_sigmake_begin(&m, primary, 0x20);
    pgp_key_hash(&m.h, primary);
    bool ok = pgp_sigmake_end(&m, s, now, &subs, body);
    buf_free(&subs);
    buf_free(&reason);
    return ok;
}
void pgp_rev_make(const PgpCert *c, const Secret *s, i64 now, Buf *text) {
    Buf body = {0}, packet = {0};
    char hex[65];
    if (revocation(c, s, now, 0, &body)) {
        const PgpKey *k = &c->c.v[0].key;
        pgp_hex_of(k->fpr, k->fpr_n, hex, sizeof hex);
        pgp_pkt_put(&packet, PKT_SIG, body.p, body.n);
        buf_fmt(text, "Revocation certificate for the OpenPGP key of\n\n    %s\n    %s\n\n"
                      "Import it, or give it to others, only when this key must not be used any more:\n"
                      "when it is stolen, or its passphrase forgotten. It cannot be taken back.\n\n", c->name, hex);
        pgp_armor_put("PUBLIC KEY BLOCK", packet.p, packet.n, text);
    }
    buf_free(&body);
    buf_free(&packet);
}
static bool edit_revoke(const PgpCert *c, const Secret *s, i64 now, void *arg, Buf *out, char err[CRYPT_ERR]) {
    (void)err;
    Buf body = {0};
    bool ok = revocation(c, s, now, CLAMP(*(PgpWhy *)arg, PGP_REPLACED, PGP_RETIRED), &body);
    for (int i = 0; ok && i < c->c.n; i++) {
        pgp_comp_write(&c->c.v[i], true, out);
        if (!i) pgp_pkt_put(out, PKT_SIG, body.p, body.n);
    }
    buf_free(&body);
    return ok;
}
bool pgp_revocation(const char *fingerprint, Buf *text) {
    Ring *r = pgp_ring_get();
    const PgpCert *c = pgp_ring_find(r, fingerprint, 0, false);
    char path[4096];
    bool ok = c && pgp_rev_path(c, path, sizeof path) && read_file(path, text) && text->n;
    pgp_ring_put(r);
    return ok;
}
bool pgp_revoke(const char *fingerprint, PgpWhy why, const char *pass, char err[CRYPT_ERR]) {
    if (!pass || !*pass) {
        Ring *r = pgp_ring_get();
        const PgpCert *c = pgp_ring_find(r, fingerprint, 0, false);
        bool open = c && pgp_key_has_secret(&c->c.v[0].key) && !c->c.v[0].key.secret.p[0];
        pgp_ring_put(r);
        Buf text = {0};
        bool have = !open && pgp_revocation(fingerprint, &text);
        bool ok = have && pgp_import(text.p, text.n, err);
        buf_free(&text);
        if (have) return ok;
    }
    return pgp_ring_edit(fingerprint, true, pass, edit_revoke, &why, err);
}
