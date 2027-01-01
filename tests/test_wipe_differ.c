// uses: base/base.c crypto/*.c pim/pgp_prim.c sys/dh.c
// Whatever is made of a key or of the text under it is gone when the function comes back: also half a block, a subkey, a tag that was refused. Every way out by itself,
// with nothing run after it that could hide it (tests/crypto/left.h, left_differs)
#include "crypto/crypto.h"
#include "crypto/left.h"
#include "pim/pgp_prim.h"
#include "sys/dh.h"
#include <ctype.h>

enum { MOST = 340 }; // with a rest in the last block of everything
static struct { u8 key[64], text[MOST], sealed[MOST + 32], tag[16], scalar[48], point[97], shared[48], em[256]; size_t sealed_n; Buf cbc; Aes aes; } two[2], now, *is = &now; // now: at one place for both, or their addresses would differ as well
static u8 peer[128], nonce[16], aad[21], res[MOST + 64], tag[16], n_[256], other[97];
static Buf out = {.secret = true}, open;
static size_t len;  // of the text
static int alg;
static bool ok, want;
static void be(int which) {
    static Buf cbc;
    is = &now, now = two[which], out.n = cbc.n = 0;
    buf_add(&cbc, two[which].cbc.p, two[which].cbc.n), now.cbc = cbc;
}


#define DONE do { if (ok != want) die("%s: it says %d", what_, ok); } while (0)
static const char *what_;
static void differs(const char *what, void (*fn)(void), bool good) { what_ = what; want = good; ok = !good; left_differs(what, fn, be, NULL); DONE; }

// Block ciphers and what is built on them
static void f_init(void) { static Aes a; aes_init(&a, is->key, 256); ok = true; }
static void f_block(void) { aes_block(&is->aes, nonce, res); ok = true; }
static void f_back(void) { aes_block_dec(&is->aes, nonce, res); ok = true; }
static void f_cbc(void) { ok = pgp_cbc_decrypt(&is->aes, nonce, (u8 *)is->cbc.p, is->cbc.n, &out); }
static void f_cbc_not(void) { ok = pgp_cbc_decrypt(&is->aes, nonce, nonce, 16, &out); } // no padding there
static void f_cbc_put(void) { pgp_cbc_encrypt(&is->aes, nonce, is->text, len, &out); ok = true; }
static void f_cfb(void) { pgp_cfb_decrypt(&is->aes, nonce, is->sealed, res, len); ok = true; }
static void f_cfb_put(void) { pgp_cfb_encrypt(&is->aes, nonce, is->text, res, len); ok = true; }
static void f_seal(void) { pgp_aead_seal(alg, &is->aes, nonce, aad, sizeof aad, is->text, len, res, tag); ok = true; }
static void f_open(void) { ok = pgp_aead_open(alg, &is->aes, nonce, aad, sizeof aad, is->sealed, len, is->tag, res); }
static void f_open_not(void) { ok = pgp_aead_open(alg, &is->aes, nonce, aad, sizeof aad, is->sealed, len, nonce, res); }
static void f_gcm(void) { aes_gcm_seal(&is->aes, nonce, aad, sizeof aad, is->text, 40, res, tag); ok = true; }
static void f_gcm_open(void) { ok = aes_gcm_open(&is->aes, nonce, aad, sizeof aad, is->sealed, 40, is->tag, res); }
static void f_wrap(void) { pgp_key_wrap(&is->aes, is->text, 40, res); ok = true; }
static void f_unwrap(void) { ok = pgp_key_unwrap(&is->aes, is->sealed, 48, res); }
static void f_unwrap_not(void) { ok = pgp_key_unwrap(&is->aes, n_, 48, res); }
static void f_des(void) { ok = pgp_des3_cbc_decrypt(is->key, is->tag, is->sealed, 48, &out); }
static void f_des_not(void) { ok = pgp_des3_cbc_decrypt(is->key, nonce, n_, 48, &out); }
static void f_bus(void) { cbc_seal(is->key, nonce, is->text, len, &out); ok = true; }
static void f_bus_open(void) { ok = cbc_open(is->key, nonce, (u8 *)is->cbc.p, is->cbc.n, &out); }
static void f_bus_not(void) { ok = cbc_open(is->key, nonce, n_, 48, &out); }
static void f_chacha(void) { chacha20(is->key, 1, nonce, is->text, res, len); ok = true; }
static void f_poly(void) { chapoly_seal(is->key, nonce, aad, sizeof aad, is->text, len, res, tag); ok = true; }
static void f_poly_open(void) { ok = chapoly_open(is->key, nonce, aad, sizeof aad, is->sealed, len, is->tag, res); }
static void f_poly_not(void) { ok = chapoly_open(is->key, nonce, aad, sizeof aad, is->sealed, len, nonce, res); }
// Hashes and keys out of passphrases
static void f_hash(void) { sha256(is->text, len, res), sha512(is->text, len, res); ok = true; } // hash_add and hash_end alone leave their schedule: whoever calls them with a secret is CLEAN
static void f_hmac(void) { hmac(256, is->key, 32, aad, 21, res); hmac(512, is->text, 200, is->text, len, res); ok = true; }
static void f_hkdf(void) { hkdf_extract(256, NULL, 0, is->key, 32, res); hkdf_expand(256, is->key, aad, 21, res, 77); hkdf_expand(512, is->text, aad, 21, res, 77); ok = true; }
static void f_pbkdf(void) { pgp_pbkdf2(256, is->key, 40, nonce, 16, 3, res, 40); pgp_pbkdf2(160, is->text, 100, nonce, 16, 3, res, 40); ok = true; }
static void f_pkcs12(void) { pgp_pkcs12_kdf(160, 1, is->key, 40, nonce, 16, 3, res, 40); pgp_pkcs12_kdf(512, 1, is->key, 40, nonce, 16, 3, res, 40); ok = true; }
static void f_pbkdf_256(void) { pbkdf2_sha256((const char *)is->key, nonce, 16, 3, res, 40); ok = true; }
static void f_blake(void) { pgp_blake2b(is->key, 32, is->text, len, res, 32); ok = true; }
static void f_argon(void) { ok = pgp_argon2id((const char *)is->key, 21, nonce, 16, NULL, 0, NULL, 0, 1, 1, 64, res, 32); }
static void f_base64(void) { Buf b = {.secret = true}, d = {.secret = true}; base64_encode(is->text, len, false, &b); ok = base64_decode(b.p, b.n, &d) && !base64_decode("####", 4, &d); buf_free(&b); buf_free(&d); }
// Curves and RSA
static void f_x25519(void) { ok = x25519_shared(res, is->scalar, other); }
static void f_base(void) { x25519_base(res, is->scalar); x25519(res + 32, is->scalar, other); ok = true; } // for everybody
static void f_dh(void) { ok = dh_finish(res, is->em, peer, 128); }
static void f_dh_not(void) { ok = dh_finish(res, is->em, (const u8[1]){1}, 1); }
static void f_dh_power(void) { dh_power(res, peer, is->em); ok = true; }
static void f_dh_start(void) { static u8 secret[128]; dh_start(secret, res); ok = true; } // its secret is the dice's
static void f_ed25519(void) { ed25519_public(res, is->key); ok = true; }
static void f_sign(void) { ed25519_sign(res, aad, 21, is->key, res + 64); ok = true; }
static void f_public(void) { ok = ec_public(alg, res, is->scalar); }
static void f_ecdh(void) { ok = ecdh(alg, res, is->scalar, other, alg == EC_P256 ? 65 : 97); }
static void f_ecdsa(void) { ok = ecdsa_sign(alg, aad, 21, is->scalar, &out); }
static void f_too_large(void) { ok = ec_public(EC_P256, res, is->em) || ecdsa_sign(EC_P256, aad, 21, is->em, &out); }
static void f_rsa(void) { ok = rsa_private(n_, 256, is->scalar, 48, other, 90, res); }
static void f_pkcs1(void) { ok = pgp_rsa_seal_pkcs1((Bytes){n_, 256}, (Bytes){(const u8 *)"\1\0\1", 3}, is->key, 32, res); }
static void f_oaep(void) { ok = pgp_rsa_seal_oaep((Bytes){n_, 256}, (Bytes){(const u8 *)"\1\0\1", 3}, 256, is->key, 32, res); }
static void f_rsa_sign(void) { ok = pgp_rsa_sign_pkcs1((Bytes){n_, 256}, (Bytes){is->scalar, 48}, 256, other, res); }
static void f_unpad(void) { ok = pgp_rsa_unpad_pkcs1(is->em, 256, res, 32) || pgp_rsa_unpad_oaep(256, 256, is->em, 256, res, 32); }

static Buf told_[2];
static void be_told(int which) { be(which); open.n = 0; buf_add(&open, told_[which].p, told_[which].n); }
static void changes(const char *what, void (*fn)(void)) { // its result is for everybody: a sealed text, a signature, a public key
    what_ = what, want = true;
    for (int w = 0; w < 2; w++) {
        be(w), ok = false;
        left_same_dice(fn);
        DONE;
        told_[w].n = 0, buf_add(&told_[w], res, sizeof res), buf_add(&told_[w], tag, 16), buf_add(&told_[w], out.p, out.n);
    }
    left_differs(what, fn, be_told, &open);
}
// Nobody has to remember to come here: every function that these headers offer is called by one of the f_ above, or stands here with the reason why not
static const char headers[] = {
#embed "../src/crypto/crypto.h"
    , '\n',
#embed "../src/pim/pgp_prim.h"
    , '\n',
#embed "../src/sys/dh.h"
    , 0}, myself[] = {
#embed "test_wipe_differ.c"
    , 0};
static const char *const not_here[][2] = {
    {"hash_init", "see f_hash"}, {"hash_add", "see f_hash"}, {"hash_end", "see f_hash"}, {"ct_equal", "every f_open_not goes through it"}, {"wipe", "is the cure"}, {"wipe_wiped", "is the cure"}, {"wipe_below", "is the cure"},
    {"ed25519_verify", "nothing secret"}, {"ecdsa_verify", "nothing secret"}, {"rsa_verify_pkcs1", "nothing secret"}, {"rsa_verify_pss", "nothing secret"}, {"rsa_verify_pss_salt", "nothing secret"},
    {"rsa_public", "by f_pkcs1 and f_oaep"}, {"pgp_rd_of", "moves a pointer"}, {"pgp_rd_left", "moves a pointer"}, {"pgp_rd_bytes", "moves a pointer"}, {"pgp_rd_be", "moves a pointer"}, {"pgp_rd_mpi", "moves a pointer"},
    {"pgp_aead_nonce", "a length"}, {"pgp_hash_len", "a length"}, {"pgp_ecdsa_to_der", "a signature"}, {"pgp_ecdsa_from_der", "a signature"}, {"pgp_bzip2_decode", "an open text, into a buffer of whoever calls"},
    {"pgp_hex_of", "into a place of whoever calls"}, {"pgp_field_next", "an address"}, {"pgp_field_addresses", "an address"}, {"pgp_from_address", "an address"},
    {"kept_sha", "the name of a file on the disk; sha256 is looked at"}, {"data_url_end", "a length"}, {"data_url", "a picture that stands in a letter; base64_decode is looked at"}};
static int not_looked_at(void) {
    int n = 0, all = 0;
    for (const char *l = headers, *e; *l; l = *e ? e + 1 : e) {
        e = strchrnul(l, '\n');
        // A declaration, or a function in the header: it begins in the first column with a type, and its name stands before the first bracket
        const char *b = memchr(l, '(', (size_t)(e - l)), *at = b;
        if (!b || !strchr("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ", *l) || str_starts(l, "typedef") || str_starts(l, "enum") || str_starts(l, "extern")) continue;
        while (at > l && (isalnum((u8)at[-1]) || at[-1] == '_')) at--;
        char name[60], call[62];
        snprintf(name, sizeof name, "%.*s", (int)(b - at), at), snprintf(call, sizeof call, "%s(", name);
        if (at == b || at == l) continue;
        all++;
        bool seen = false;
        for (int i = 0; i < COUNT(not_here); i++) seen |= !strcmp(not_here[i][0], name);
        for (const char *m = myself, *me; !seen && *m; m = *me ? me + 1 : me) { // in the line of an f_ that is used further down
            me = strchrnul(m, '\n');
            if (!str_starts(m, "static void f_")) continue;
            for (const char *c = m; !seen && (c = memmem(c, (size_t)(me - c), call, strlen(call))); c++) seen = !isalnum((u8)c[-1]) && c[-1] != '_';
        }
        if (!seen) n++, printf("nobody looks at what %s leaves behind\n", name);
    }
    if (all < 60) n++, printf("only %d functions in the headers: they are not read as they should be\n", all);
    return n;
}
static void be_dice(int which) { be(0); left_seed = which ? 99 : 1; open.n = 0; buf_add(&open, told_[which].p, told_[which].n); }
static void dice_differ(const char *what, void (*fn)(void)) { // its secret comes from the kernel
    for (int w = 0; w < 2; w++) left_seed = w ? 99 : 1, left_same_dice(fn), told_[w].n = 0, buf_add(&told_[w], res, sizeof res);
    left_differs(what, fn, be_dice, &open);
    left_seed = 1;
}
int main(void) {
    left_bad += not_looked_at();
    be(0);
    random_bytes(nonce, 16), random_bytes(aad, 21), random_bytes(n_, 256);
    for (bool small = true; small;) { // like a modulus: with a small factor most numbers have no inverse
        random_bytes(n_, 256), n_[0] |= 128, n_[255] |= 1, small = false;
        for (u32 p = 3; p < 2000 && !small; p += 2) { u32 rest = 0; for (int i = 0; i < 256; i++) rest = (rest << 8 | n_[i]) % p; small = !rest; }
    }
    for (int w = 0; w < 2; w++) for (bool taken = true; taken;) { // rubbish has a good padding by chance, once in 256: a key with which that is so is none for the cases that are refused
        random_bytes(&two[w].key, sizeof two[w].key), random_bytes(two[w].text, MOST), random_bytes(two[w].scalar, 48), random_bytes(two[w].em, 256);
        two[w].key[21] = 0;
        two[w].scalar[0] = 0x7F, memset(two[w].em, 0xFF, 8);
        for (int i = 0; i < 40; i++) two[w].key[i] |= !two[w].key[i];
        aes_init(&two[w].aes, two[w].key, 256);
        is = &two[w], f_cbc_not(), taken = ok, f_bus_not(), taken |= ok, f_des_not(), taken |= ok;
    }
    #define EACH for (int w_ = 0; w_ < 2 && (is = &two[w_], out.n = 0, true); w_++)
    differs("aes_init", f_init, true), differs("aes_block", f_block, true), differs("aes_block_dec", f_back, true);
    static const size_t lens[] = {13, 40, 333}; // less than a block, a rest of eight, many
    for (int l = 0; l < COUNT(lens); l++) {
        len = lens[l];
        EACH is->cbc.n = 0, pgp_cbc_encrypt(&is->aes, nonce, is->text, len, &is->cbc);
        differs("cbc, opened", f_cbc, true);
        EACH pgp_cfb_encrypt(&is->aes, nonce, is->text, is->sealed, len);
        differs("cfb, opened", f_cfb, true);
        for (alg = AEAD_EAX; alg <= AEAD_GCM; alg++) {
            static const char *const N[] = {"", "eax", "ocb", "gcm"};
            char t[40];
            EACH pgp_aead_seal(alg, &is->aes, nonce, aad, sizeof aad, is->text, len, is->sealed, is->tag);
            snprintf(t, sizeof t, "%s, opened", N[alg]), differs(t, f_open, true);
            snprintf(t, sizeof t, "%s, damaged", N[alg]), differs(t, f_open_not, false);
        }
        EACH chapoly_seal(is->key, nonce, aad, sizeof aad, is->text, len, is->sealed, is->tag);
        differs("chapoly, opened", f_poly_open, true), differs("chapoly, damaged", f_poly_not, false);
        EACH is->cbc.n = 0, cbc_seal(is->key, nonce, is->text, len, &is->cbc);
        differs("cbc of the bus, opened", f_bus_open, true);
        changes("cbc", f_cbc_put), changes("cfb", f_cfb_put), changes("chacha20", f_chacha), changes("chapoly", f_poly), changes("cbc of the bus", f_bus);
        alg = AEAD_EAX, changes("eax", f_seal), alg = AEAD_OCB, changes("ocb", f_seal), alg = AEAD_GCM, changes("gcm", f_seal);
        differs("hash", f_hash, true), differs("hmac", f_hmac, true), differs("blake2b", f_blake, true), differs("base64", f_base64, true);
    }
    differs("cbc, no padding", f_cbc_not, false), differs("cbc of the bus, no padding", f_bus_not, false);
    EACH pgp_key_wrap(&is->aes, is->text, 40, is->sealed);
    differs("key, unwrapped", f_unwrap, true), differs("key, damaged", f_unwrap_not, false);
    EACH { random_bytes(is->sealed, 48), random_bytes(is->tag, 8); for (int i = 0; i < 256 && (is->sealed[39] = (u8)i, out.n = 0, !pgp_des3_cbc_decrypt(is->key, is->tag, is->sealed, 48, &out)); i++) {} }
    differs("3des, opened", f_des, true), differs("3des, no padding", f_des_not, false);
    differs("hkdf", f_hkdf, true), differs("pbkdf2", f_pbkdf, true), differs("pbkdf2, for a lock", f_pbkdf_256, true), differs("pkcs12", f_pkcs12, true), differs("argon2id", f_argon, true);
    random_bytes(other, 32), random_bytes(peer, 128), peer[0] = 0x7F;
    differs("x25519", f_x25519, true), changes("x25519, public", f_base);
    differs("dh of the bus", f_dh, true), differs("dh of the bus, refused", f_dh_not, false), differs("dh of the bus, a power", f_dh_power, true);
    dice_differ("dh of the bus, a new key", f_dh_start);
    for (alg = EC_P256; alg <= EC_P384; alg++) { u8 k[48]; random_bytes(k, 48), k[0] = 1; ec_public(alg, other, k); differs(alg == EC_P256 ? "ecdh p-256" : "ecdh p-384", f_ecdh, true); }
    differs("a scalar above the order", f_too_large, false);
    differs("rsa", f_rsa, true), differs("rsa, unpadded", f_unpad, false);
    changes("key, wrapped", f_wrap), changes("ed25519, public", f_ed25519), changes("ed25519", f_sign);
    EACH aes_gcm_seal(&is->aes, nonce, aad, sizeof aad, is->text, 40, is->sealed, is->tag);
    changes("gcm by itself", f_gcm), differs("gcm by itself, opened", f_gcm_open, true), changes("rsa, signed", f_rsa_sign);
    changes("rsa, sealed", f_pkcs1), changes("rsa, sealed with oaep", f_oaep);
    for (alg = EC_P256; alg <= EC_P384; alg++) changes(alg == EC_P256 ? "p-256, public" : "p-384, public", f_public), changes(alg == EC_P256 ? "ecdsa p-256" : "ecdsa p-384", f_ecdsa);
    printf("%d cases, %d leave something\n", left_cases, left_bad);
    return left_bad != 0;
}
