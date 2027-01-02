// uses: base/base.c mail/parts.c crypto/*.c draw/inflate.c pim/pgp*.c pim/mime*.c pim/charset.c pim/smime*.c mail/plain.c
// Forms of keys, signatures and messages that other programs write, or that a sly one might, and which the interoperability suite of
// tests.openpgp.org (tests/pgp/interop-suite.py) found us to take wrongly. Everything is made here, with keys of this test alone.
#include "pgp_make.h"

// ── Signatures ──────────────────────────────────────────────────
static void hints(void) { // who signed is only a hint, and outside the hashed area anybody can add another one
    Pair p = pair_of(4, ALG_ED25519, 0, 0, 0);
    Buf cert = {0};
    begin(&cert, &p, NULL);
    CHECK(take(&cert));
    static const u8 six[33] = {6, 1, 2, 3}, four[21] = {4, 1, 2, 3}, fake[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    // m: its own id, f: another id, s: the fingerprint of a key of version 6, which cannot have made it, n: another fingerprint
    static const struct { const char *hints; SigState want; } CASES[] = {{"m", SIG_GOOD}, {"mf", SIG_GOOD}, {"fm", SIG_GOOD}, {"ms", SIG_GOOD}, {"fms", SIG_GOOD}, {"f", SIG_UNKNOWN_KEY}, {"mn", SIG_GOOD}, {"nm", SIG_GOOD}, {"nnnnfffffffffm", SIG_GOOD}, {"n", SIG_UNKNOWN_KEY}, {"", SIG_UNKNOWN_KEY}};
    for (int i = 0; i < COUNT(CASES); i++) {
        Buf loose = {0};
        for (const char *c = CASES[i].hints; *c; c++)
            if (*c == 's' || *c == 'n') pgp_subpacket(&loose, 33, *c == 's' ? six : four, *c == 's' ? 33 : 21); else pgp_subpacket(&loose, 16, *c == 'm' ? p.k.id : fake, 8);
        Buf sig = plain_sig(&p, now - DAY, &loose);
        const SigState is = checked(&sig);
        CHECK(is == CASES[i].want, "%s: %d", CASES[i].hints, is);
        buf_free(&loose); buf_free(&sig);
    }
    buf_free(&cert); buf_free(&p.pub);
}
static void backsigs(void) { // a subkey that signs says itself whose it is
    Pair p = pair_of(4, ALG_ED25519, 0, 0, 0), sub = pair_of(4, ALG_ED25519, 0, 0, 0), other = pair_of(4, ALG_ED25519, 0, 0, 0);
    Buf end = {0}, flags = {0};
    of_time(&end, 3, 5 * DAY);
    pgp_subpacket(&flags, 27, &(u8){CAN_SIGN}, 1);
    static const struct { bool ends, stranger_too, none, want; } CASES[] = {{.want = true}, {.stranger_too = true, .want = true}, {.ends = true}, {.none = true}};
    for (int i = 0; i < COUNT(CASES); i++) {
        Buf cert = {0}, more = {0}, back = sig_of(&sub, 0x19, &p, &sub, now - 200 * DAY, CASES[i].ends ? &end : NULL), wrong = sig_of(&other, 0x19, &p, &sub, now - 200 * DAY, NULL);
        begin(&cert, &p, NULL);
        add_key(&cert, PKT_PUBSUB, &sub);
        if (!CASES[i].none) pgp_subpacket(&more, 32, back.p, back.n);
        if (CASES[i].stranger_too) pgp_subpacket(&more, 32, wrong.p, wrong.n);
        Buf bind = sig_of(&p, 0x18, &p, &sub, now - 200 * DAY, &flags), whole = loosened(&bind, &more, false);
        add(&cert, PKT_SIG, whole);
        CHECK(take(&cert) && (signed_at(&sub, now - DAY) == SIG_GOOD) == CASES[i].want, "%d", i);
        // Its own in the hashed area, and that of a stranger five times where nobody signs
        Buf in = {0}, many = {0}, full = {0};
        buf_add(&in, flags.p, flags.n);
        if (!CASES[i].none) pgp_subpacket(&in, 32, back.p, back.n);
        for (int k = 0; k < 5; k++) pgp_subpacket(&many, 32, wrong.p, wrong.n);
        Buf tight = sig_of(&p, 0x18, &p, &sub, now - 200 * DAY, &in);
        begin(&full, &p, NULL);
        add_key(&full, PKT_PUBSUB, &sub);
        add(&full, PKT_SIG, loosened(&tight, &many, false));
        CHECK(take(&full) && (signed_at(&sub, now - DAY) == SIG_GOOD) == CASES[i].want, "%d, crowded", i);
        buf_free(&in); buf_free(&many); buf_free(&full); buf_free(&tight);
        buf_free(&bind); buf_free(&back); buf_free(&wrong); buf_free(&more); buf_free(&cert);
    }
    buf_free(&end); buf_free(&flags); buf_free(&p.pub); buf_free(&sub.pub); buf_free(&other.pub);
}
static void numbers(void) { // version 6 wants every number written the one right way (RFC 9580, 3.2)
    for (int ver = 4; ver <= 6; ver += 2) {
        Pair p = pair_of(ver, ALG_ECDSA, EC_P256, 0, 0);
        Buf cert = {0}, sig = text_sig(&p, now - DAY);
        begin(&cert, &p, NULL);
        CHECK(take(&cert) && checked(&sig) == SIG_GOOD, "%d", ver);
        Sig s;
        CHECK(pgp_sig_parse((Bytes){(u8 *)sig.p, sig.n}, &s));
        const size_t at = (size_t)(s.mpis.p - (u8 *)sig.p);
        const u32 bits = (u32)s.mpis.p[0] << 8 | s.mpis.p[1];
        Buf padded = {0};
        buf_add(&padded, sig.p, at);
        pgp_put_be(&padded, (bits + 7) / 8 * 8 + 8, 2); // a zero before it, and counted
        pgp_put_be(&padded, 0, 1);
        buf_add(&padded, s.mpis.p + 2, s.mpis.n - 2);
        CHECK((checked(&padded) == SIG_GOOD) == (ver == 4), "%d, padded", ver);
        if (bits % 8) { // one bit too many, in the same bytes
            sig.p[at] = (char)((bits + 1) >> 8); sig.p[at + 1] = (char)(bits + 1);
            CHECK((checked(&sig) == SIG_GOOD) == (ver == 4), "%d, longer", ver);
        }
        buf_free(&padded); buf_free(&cert); buf_free(&sig); buf_free(&p.pub);
    }
}

// ── Keys ────────────────────────────────────────────────────────
static void withdrawn_for_a_time(void) {
    enum { UID_TOO = 1 };
    Buf ten = {0}, why[4] = {0};
    of_time(&ten, 3, 100 * DAY);
    static const u8 REASONS[] = {3, 32, 2, 0}; // retired, another name, stolen, none given
    for (int i = 0; i < 4; i++) { buf_add(&why[i], ten.p, ten.n); pgp_subpacket(&why[i], 29, &REASONS[i], 1); }
    for (int i = 0; i < 5; i++) { // 200 days ago, for 100 days; the last one withdraws only the name
        Pair p = pair_of(4, ALG_ED25519, 0, 0, 0);
        Buf cert = {0}, name = {0};
        const bool ends = i < 2 || i == 4;
        begin(&cert, &p, NULL);
        add(&name, PKT_SIG, sig_of(&p, i == 4 ? 0x30 : 0x20, &p, NULL, now - 200 * DAY, &why[i & 3]));
        if (i == 4) buf_add(&cert, name.p, name.n);
        else { // behind the key itself
            Buf whole = {0};
            const size_t head = 2 + p.pub.n;
            buf_add(&whole, cert.p, head); buf_add(&whole, name.p, name.n); buf_add(&whole, cert.p + head, cert.n - head);
            buf_free(&cert); cert = whole;
        }
        CHECK(take(&cert) || !ends, "%d", i);
        CHECK((signed_at(&p, now - DAY) == SIG_GOOD) == ends, "%d: after it", i);
        CHECK((signed_at(&p, now - 250 * DAY) == SIG_GOOD) == ends, "%d: before it", i);
        CHECK(signed_at(&p, now - 150 * DAY) != SIG_GOOD, "%d: in between", i);
        buf_free(&name); buf_free(&cert); buf_free(&p.pub);
    }
    // Withdrawn for good with the word that the name is no longer in use: nothing says that it was stolen, and what was signed before holds
    Pair p = pair_of(4, ALG_ED25519, 0, 0, 0);
    Buf cert = {0}, reason = {0}, all = {0}, rev;
    pgp_subpacket(&reason, 29, &(u8){32}, 1);
    begin(&cert, &p, NULL);
    rev = sig_of(&p, 0x20, &p, NULL, now - 200 * DAY, &reason);
    buf_add(&all, cert.p, 2 + p.pub.n); add(&all, PKT_SIG, rev); buf_add(&all, cert.p + 2 + p.pub.n, cert.n - 2 - p.pub.n);
    CHECK(take(&all) && signed_at(&p, now - 250 * DAY) == SIG_GOOD && signed_at(&p, now - DAY) != SIG_GOOD);
    for (int i = 0; i < 4; i++) buf_free(&why[i]);
    buf_free(&ten); buf_free(&cert); buf_free(&reason); buf_free(&all); buf_free(&p.pub);
}
static void twice_withdrawn(void) { // for a time, and later for another time: both count, in whatever order they come
    for (int way = 0; way < 8; way++) { // the key or its name, forwards or backwards, two or six times
        const bool name = way & 1, back = way & 2;
        const int times = way & 4 ? 6 : 2;
        Pair p = pair_of(4, ALG_ED25519, 0, 0, 0);
        Buf cert = {0}, more = {0}, why = {0};
        of_time(&why, 3, 5 * DAY);
        pgp_subpacket(&why, 29, &(u8){name ? 32 : 3}, 1);
        begin(&cert, &p, NULL);
        for (int i = 0; i < times; i++) add(&more, PKT_SIG, sig_of(&p, name ? 0x30 : 0x20, &p, NULL, now - (250 - 20 * (back ? times - 1 - i : i)) * DAY, &why));
        Buf all = with(&cert, &p, &more, !name);
        CHECK(take(&all), "%d", way);
        for (int i = 0; i < times; i++) CHECK(signed_at(&p, now - (248 - 20 * i) * DAY) != SIG_GOOD, "%d: within the %d.", way, i);
        CHECK(signed_at(&p, now - 280 * DAY) == SIG_GOOD && signed_at(&p, now - DAY) == SIG_GOOD, "%d: before and after", way);
        if (times == 2) CHECK(signed_at(&p, now - 238 * DAY) == SIG_GOOD, "%d: between the two", way);
        buf_free(&cert); buf_free(&more); buf_free(&why); buf_free(&all); buf_free(&p.pub);
    }
}
static bool nothing_known(void) { // what was ever heard of withdrawn keys, emptied: now only the certificate itself can tell (pgp_withdrawn.c)
    char cmd[200];
    snprintf(cmd, sizeof cmd, "rm -rf '%s/fosta/keys/withdrawn'", home);
    return !system(cmd);
}
static void behind_many(void) { // others can add signatures to a key as they like, and its owner may have made many: the withdrawal behind them counts
    for (int way = 0; way < 4; way++) { // 70 of its owner, or 70 that only say so; the key or its subkey
        const bool fake = way & 1, subkey = way & 2;
        Pair p = pair_of(4, ALG_ED25519, 0, 0, 0), sub = pair_of(4, ALG_X25519, 0, 0, 0);
        Buf cert = {0}, many = {0}, flags = {0}, out = {0}, back = {0};
        char err[CRYPT_ERR];
        pgp_subpacket(&flags, 27, &(u8){CAN_ENCRYPT}, 1);
        begin(&cert, &p, NULL);
        add_key(&cert, PKT_PUBSUB, &sub);
        add(&cert, PKT_SIG, sig_of(&p, 0x18, &p, &sub, now - 200 * DAY, &flags));
        CHECK(take(&cert) && pgp_encrypt("x", 1, (const char *const[]){"tea@x.ge", NULL}, NULL, NULL, &out, err), "%d: %s", way, err);
        for (int i = 0; i < 70; i++) {
            Buf one = sig_of(&p, subkey ? 0x18 : 0x1F, &p, subkey ? &sub : NULL, now - (199 - i) * DAY, subkey ? &flags : NULL);
            if (fake) one.p[one.n - 9] ^= 1;
            add(&many, PKT_SIG, one);
        }
        add(&many, PKT_SIG, sig_of(&p, subkey ? 0x28 : 0x20, &p, subkey ? &sub : NULL, now - DAY, NULL));
        Buf all = with(&cert, &p, &many, !subkey);
        CHECK(take(&all), "%d", way);
        CHECK(!pgp_encrypt("x", 1, (const char *const[]){"tea@x.ge", NULL}, NULL, NULL, &out, err), "%d: encrypted to a key that was withdrawn", way);
        // And it is in what was saved: out, away, and in again
        KeyInfo k;
        CHECK(pgp_keys(&k, 1) == 1 && pgp_export(k.fingerprint, false, &back) && pgp_delete(k.fingerprint) && nothing_known() && pgp_import(back.p, back.n, err) && !pgp_encrypt("x", 1, (const char *const[]){"tea@x.ge", NULL}, NULL, NULL, &out, err), "%d: saved", way);
        // The key comes first as it was, and the news later. Another key comes in, so the ring is read from its files
        static char zaza[] = "Zaza <zaza@x.ge>";
        const Bytes tea = UID;
        Pair z = pair_of(4, ALG_ED25519, 0, 0, 0);
        Buf other = {0};
        UID = (Bytes){(u8 *)zaza, strlen(zaza)}; begin(&other, &z, NULL); UID = tea;
        CHECK(nothing_known() && take(&cert) && pgp_encrypt("x", 1, (const char *const[]){"tea@x.ge", NULL}, NULL, NULL, &out, err) && pgp_import(all.p, all.n, err) && nothing_known() && pgp_import(other.p, other.n, err) && !pgp_encrypt("x", 1, (const char *const[]){"tea@x.ge", NULL}, NULL, NULL, &out, err), "%d: joined", way);
        buf_free(&other); buf_free(&z.pub);
        buf_free(&cert); buf_free(&many); buf_free(&flags); buf_free(&out); buf_free(&back); buf_free(&all); buf_free(&p.pub); buf_free(&sub.pub);
    }
    // Too many names: nothing of it is taken but what it withdraws, also where that stands behind a name, and nothing of what is here is lost
    Pair p = pair_of(4, ALG_ED25519, 0, 0, 0);
    Buf cert = {0}, all = {0};
    char err[CRYPT_ERR];
    begin(&cert, &p, NULL);
    buf_add(&all, cert.p, cert.n);
    for (int i = 0; i < 130; i++) { char name[20]; snprintf(name, sizeof name, "junk %d", i); pgp_pkt_put(&all, PKT_UID, name, strlen(name)); }
    add(&all, PKT_SIG, sig_of(&p, 0x20, &p, NULL, now - DAY, NULL));
    KeyInfo k;
    CHECK(take(&cert) && signed_at(&p, now - 2 * DAY) == SIG_GOOD && !pgp_import(all.p, all.n, err) && err[0] && signed_at(&p, now - 2 * DAY) != SIG_GOOD && pgp_keys(&k, 1) == 1 && k.revoked && strstr(k.name, "Tea"));
    buf_free(&cert); buf_free(&all); buf_free(&p.pub);
}
static void while_it_runs(void) { // what a signature on a key says can end while the program is open
    Pair p = pair_of(4, ALG_ED25519, 0, 0, 0), sub = pair_of(4, ALG_ED25519, 0, 0, 0), q = pair_of(4, ALG_ED25519, 0, 0, 0);
    Buf cert = {0}, end = {0}, bind = {0}, away = {0}, gone = {0}, all;
    const i64 begun = time(NULL);
    const u32 left = (u32)(200 * DAY + (begun - now) + 3);
    of_time(&end, 3, left);
    Buf back = sig_of(&sub, 0x19, &p, &sub, now - 200 * DAY, &end);
    pgp_subpacket(&bind, 27, &(u8){CAN_SIGN}, 1);
    pgp_subpacket(&bind, 32, back.p, back.n);
    begin(&cert, &p, NULL);
    add_key(&cert, PKT_PUBSUB, &sub);
    add(&cert, PKT_SIG, sig_of(&p, 0x18, &p, &sub, now - 200 * DAY, &bind));
    CHECK(take(&cert) && signed_at(&sub, time(NULL)) == SIG_GOOD);
    // Beside it a key that is withdrawn until then
    Buf other = {0};
    of_time(&away, 3, left);
    pgp_subpacket(&away, 29, &(u8){3}, 1);
    begin(&other, &q, NULL);
    add(&gone, PKT_SIG, sig_of(&q, 0x20, &q, NULL, now - 200 * DAY, &away));
    all = with(&other, &q, &gone, true);
    char err[CRYPT_ERR];
    CHECK(pgp_import(all.p, all.n, err) && signed_at(&q, time(NULL)) != SIG_GOOD);
    while (time(NULL) < begun + 4) usleep(100000);
    CHECK(signed_at(&sub, time(NULL)) != SIG_GOOD); // nobody has read the keys anew
    CHECK(signed_at(&q, time(NULL)) == SIG_GOOD);
    buf_free(&cert); buf_free(&end); buf_free(&bind); buf_free(&away); buf_free(&gone); buf_free(&all); buf_free(&other); buf_free(&back);
    buf_free(&p.pub); buf_free(&sub.pub); buf_free(&q.pub);
}
static void ends_by_the_key_itself(void) { // the end of a key stands in a signature on the key, and the one on its name says nothing of it
    static const struct { u32 direct, name; bool says, good; } CASES[] = {{100, 0, false, false}, {100, 0, true, true}, {100, 900, true, true}, {900, 0, false, true}, {900, 100, true, false}};
    for (int i = 0; i < COUNT(CASES); i++) {
        Pair p = pair_of(4, ALG_ED25519, 0, 0, 0);
        Buf d = {0}, n = {0}, cert = {0}, all = {0};
        of_time(&d, 9, CASES[i].direct * DAY);
        if (CASES[i].says) of_time(&n, 9, CASES[i].name * DAY);
        begin(&cert, &p, &n);
        const size_t head = 2 + p.pub.n;
        buf_add(&all, cert.p, head); add(&all, PKT_SIG, sig_of(&p, 0x1F, &p, NULL, now - 300 * DAY, &d)); buf_add(&all, cert.p + head, cert.n - head);
        CHECK(take(&all) && (signed_at(&p, now - DAY) == SIG_GOOD) == CASES[i].good, "%d", i);
        buf_free(&d); buf_free(&n); buf_free(&cert); buf_free(&all); buf_free(&p.pub);
    }
}
static void unknown_packets(void) { // up to 39: whoever does not know them must not go on (RFC 9580, 4.3)
    Pair p = pair_of(4, ALG_ED25519, 0, 0, 0);
    for (int tag = 22; tag <= 60; tag += 38 / 2) { // 22, 41, 60
        Buf cert = {0};
        begin(&cert, &p, NULL);
        pgp_pkt_put(&cert, tag, "what is this", 12);
        CHECK(take(&cert) == (tag >= 40), "%d", tag);
        buf_free(&cert);
    }
    buf_free(&p.pub);
}
static void lengths(void) { // RFC 9580, 12.4: nothing with less than 2048 bits, also where only the main key is short
    u8 n[256], e = 3;
    memset(n, 0xC3, sizeof n);
    PgpKey k = {.ver = 4, .algo = ALG_RSA, .n = {n, 256}, .e = {&e, 1}};
    CHECK(pgp_key_strong(&k));
    n[0] = 0x7F;
    CHECK(!pgp_key_strong(&k)); // 2047; S/MIME: tests/test_smime.c
    static const char key[] = {
#embed "pgp/fix/weak-main.pub" suffix(, 0)
    }, mail[] = {
#embed "pgp/fix/gpg-weak-main.eml" suffix(, 0)
    };
    char err[CRYPT_ERR];
    forget();
    CHECK(pgp_import(key, strlen(key), err), "%s", err);
    Mime *m = mime_parse(mail, strlen(mail));
    CryptoResult r;
    pgp_open(m, NULL, &r);
    CHECK(r.sig == SIG_UNTRUSTED && strstr(r.error, "too short"), "%d %s", r.sig, r.error);
    Buf out = {0};
    CHECK(!pgp_encrypt("x", 1, (const char *const[]){"short@x.ge", NULL}, NULL, NULL, &out, err));
    buf_free(&out); buf_free(&r.plain);
    mime_free(m);
}
static void other_ways_to_wrap(void) { // 11.5.1: nothing is encrypted to a key of version 6 that names another hash or cipher than its curve has
    static const struct { int curve, hash, sym; bool good; } CASES[] = {{EC_P256, 8, 7, true}, {EC_P384, 9, 8, true}, {EC_P384, 8, 7, false}, {EC_P256, 10, 9, false}};
    for (int ver = 4; ver <= 6; ver += 2) for (int i = 0; i < COUNT(CASES); i++) {
        Pair p = pair_of(ver, ALG_ED25519, 0, 0, 0), sub = pair_of(ver, ALG_ECDH, CASES[i].curve, CASES[i].hash, CASES[i].sym);
        Buf cert = {0}, flags = {0}, out = {0};
        char err[CRYPT_ERR];
        pgp_subpacket(&flags, 27, &(u8){CAN_ENCRYPT}, 1);
        begin(&cert, &p, NULL);
        add_key(&cert, PKT_PUBSUB, &sub);
        add(&cert, PKT_SIG, sig_of(&p, 0x18, &p, &sub, now - 200 * DAY, &flags));
        CHECK(take(&cert) && pgp_encrypt("x", 1, (const char *const[]){"tea@x.ge", NULL}, NULL, NULL, &out, err) == (CASES[i].good || ver == 4), "version %d, %d", ver, i);
        buf_free(&cert); buf_free(&flags); buf_free(&out); buf_free(&p.pub); buf_free(&sub.pub);
    }
}
static void older_lock(void) { // a key of version 6 can still be locked with CFB. But not with a passphrase hashed by SHA-1, nor with a sum of two bytes
    static const struct { u8 usage, hash; bool six; Unlock want; bool simple; } CASES[] = {{254, 8, true, UNLOCK_OK}, {254, 8, true, UNLOCK_NONE, true}, {254, 8, false, UNLOCK_OK, true}, {254, 10, true, UNLOCK_OK}, {254, 2, true, UNLOCK_NONE}, {255, 8, true, UNLOCK_NONE}, {254, 8, false, UNLOCK_OK}, {254, 2, false, UNLOCK_OK}, {255, 8, false, UNLOCK_OK}};
    for (int i = 0; i < COUNT(CASES); i++) {
        const u8 usage = CASES[i].usage;
        const bool six = CASES[i].six;
        Pair p = pair_of(six ? 6 : 4, ALG_ED25519, 0, 0, 0);
        u8 spec[11] = {3, CASES[i].hash, 1, 2, 3, 4, 5, 6, 7, 8, 0}, iv[16] = {9}, t[32 + 20], key[32];
        size_t tail = usage == 254 ? 20 : 2;
        const u8 sn = CASES[i].simple ? 2 : 11; // simple: hashed once, without salt
        if (CASES[i].simple) spec[0] = 0;
        Hash h;
        memcpy(t, p.s.d, 32);
        if (usage == 254) { hash_init(&h, 160); hash_add(&h, t, 32); hash_end(&h, t + 32); }
        else { u32 sum = 0; for (int k = 0; k < 32; k++) sum += t[k]; t[32] = (u8)(sum >> 8); t[33] = (u8)sum; }
        CHECK(pgp_s2k_key((Bytes){spec, sn}, "pw", key, 32));
        Aes a;
        aes_init(&a, key, 256);
        pgp_cfb_encrypt(&a, iv, t, t, 32 + tail);
        Buf body = {0};
        buf_add(&body, p.pub.p, p.pub.n);
        pgp_put_be(&body, usage, 1);
        if (six) pgp_put_be(&body, 1u + 1 + sn + 16, 1);
        pgp_put_be(&body, 9, 1);
        if (six) pgp_put_be(&body, sn, 1);
        buf_add(&body, spec, sn);
        buf_add(&body, iv, 16);
        buf_add(&body, t, 32 + tail);
        PgpKey k;
        Secret s = {0};
        CHECK(pgp_key_parse((Bytes){(u8 *)body.p, body.n}, true, &k));
        const Unlock is = pgp_key_unlock(&k, false, "pw", &s);
        CHECK(is == CASES[i].want && (is != UNLOCK_OK || (s.n == 32 && !memcmp(s.d, p.s.d, 32))), "%d: %d", i, is);
        if (CASES[i].want == UNLOCK_OK) CHECK(pgp_key_unlock(&k, false, "px", &s) == UNLOCK_WRONG_PASS && pgp_key_unlock(&k, false, NULL, &s) == UNLOCK_NEEDS_PASS, "%d", i);
        buf_free(&body); buf_free(&p.pub);
    }
}

// ── Messages ────────────────────────────────────────────────────
static void both_ways_at_once(void) { // RFC 9580, 10.3: what a one-pass signature is around may itself be a signature and what it signs
    Pair p = pair_of(4, ALG_ED25519, 0, 0, 0);
    Buf cert = {0}, sig = text_sig(&p, now - DAY), ops = {0}, lit = {0}, all = {0}, mail = {0};
    begin(&cert, &p, NULL);
    CHECK(take(&cert));
    pgp_put_be(&ops, 3, 1); pgp_put_be(&ops, 0, 1); pgp_put_be(&ops, 8, 1); pgp_put_be(&ops, ALG_ED25519, 1); buf_add(&ops, p.k.id, 8); pgp_put_be(&ops, 1, 1);
    pgp_put_be(&lit, 'b', 1); pgp_put_be(&lit, 0, 5); buf_str(&lit, TEXT);
    for (int after = 1; after >= 0; after--) { // with what belongs to the first one, and without
        all.n = mail.n = 0;
        pgp_pkt_put(&all, PKT_OPS, ops.p, ops.n);
        pgp_pkt_put(&all, PKT_SIG, sig.p, sig.n);
        pgp_pkt_put(&all, PKT_LITERAL, lit.p, lit.n);
        if (after) pgp_pkt_put(&all, PKT_SIG, sig.p, sig.n);
        Mime m = {.type = (char *)"application/octet-stream", .name = (char *)"x.pgp", .body = all};
        CryptoResult r;
        pgp_open(&m, NULL, &r);
        CHECK((r.sig == SIG_GOOD && str_eq(r.plain.p, TEXT)) == (after == 1), "%d: %d %s", after, r.sig, r.error);
        buf_free(&r.plain);
    }
    buf_free(&cert); buf_free(&sig); buf_free(&ops); buf_free(&lit); buf_free(&all); buf_free(&mail); buf_free(&p.pub);
}
static void every_line_escaped(void) { // 7.2: "- " may stand before any line, also before an empty one, where the spaces at the end do not count
    Pair p = pair_of(4, ALG_ED25519, 0, 0, 0);
    Buf cert = {0}, sig = {0}, raw = {0}, mail = {0};
    begin(&cert, &p, NULL);
    CHECK(take(&cert));
    SigMaker m;
    pgp_sigmake_begin(&m, &p.k, 1);
    static const char said[] = "One\r\n\r\n- two\r\n-";
    hash_add(&m.h, said, strlen(said));
    CHECK(pgp_sigmake_end(&m, &p.s, now - DAY, NULL, &sig));
    pgp_pkt_put(&raw, PKT_SIG, sig.p, sig.n);
    static const struct { const char *lines; bool good; } CASES[] = {{"One\n\n- - two\n- -\n", true}, {"- One\n- \n- - two\n- -\n", true}, {"- One\n- \n- - two\n- - \t \n", true}, {"One\n\n- two\n- -\n", false}, {"One\n-\n- - two\n- -\n", false}};
    for (int i = 0; i < COUNT(CASES); i++) {
        mail.n = 0;
        buf_fmt(&mail, "From: tea@x.ge\n\n-----BEGIN PGP SIGNED MESSAGE-----\nHash: SHA256\n\n%s", CASES[i].lines);
        pgp_armor_put("SIGNATURE", raw.p, raw.n, &mail);
        Mime *x = mime_parse(mail.p, mail.n);
        CryptoResult r;
        pgp_open(x, NULL, &r);
        CHECK((r.sig == SIG_GOOD) == CASES[i].good, "%d: %d %s", i, r.sig, r.error);
        buf_free(&r.plain);
        mime_free(x);
    }
    buf_free(&cert); buf_free(&sig); buf_free(&raw); buf_free(&mail); buf_free(&p.pub);
}

int main(void) {
    begin_home();
    hints(); backsigs(); numbers();
    withdrawn_for_a_time(); twice_withdrawn(); behind_many(); while_it_runs(); ends_by_the_key_itself(); unknown_packets(); lengths(); other_ways_to_wrap(); older_lock();
    both_ways_at_once(); every_line_escaped();
    return end_home("pgp_forms");
}
