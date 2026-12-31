// Damages the fixtures again and again and feeds them to every parser of pgp*.c and smime*.c.
// With gcc:   gcc -std=gnu23 -g -O1 -fsanitize=address,undefined -Isrc -o fuzz tests/pgp/fuzz.c ...; ./fuzz [SEED] [ROUNDS]
//              ./fuzz seeds DIR writes the undamaged inputs
// With clang: add -DLIBFUZZER -fsanitize=fuzzer,address,undefined and run with a directory of inputs
#include "pim/pgp_int.h"
#include "pim/smime_int.h"
#include "sys/sys.h"
#include <unistd.h>

static const u8 gia[] = {
#embed "fix/gia.key"
}, rusa[] = {
#embed "fix/rusa.pub"
}, six[] = {
#embed "fix/six.key"
}, sq6[] = {
#embed "fix/sq-v6.eml"
}, enc[] = {
#embed "fix/gpg-encrypted.eml"
}, ocb[] = {
#embed "fix/gpg-ocb-bzip2.eml"
}, sig[] = {
#embed "fix/gpg-signed.eml"
}, clear[] = {
#embed "fix/gpg-clear.eml"
}, lia[] = {
#embed "fix/lia.p12"
}, eka[] = {
#embed "fix/eka.p12"
}, cms1[] = {
#embed "fix/cms-signed.eml"
}, cms2[] = {
#embed "fix/cms-opaque.eml"
}, cms3[] = {
#embed "fix/cms-rsa-cbc.eml"
}, cms4[] = {
#embed "fix/cms-oaep-gcm.eml"
}, cms5[] = {
#embed "fix/cms-ecdh-signed.eml"
};
static char secrets[8][3][200]; // the Secret Service, played by a table
char *secret_get(const char *a, const char *k) {
    for (int i = 0; i < 8; i++) if (secrets[i][0][0] && str_eq(secrets[i][0], a) && str_eq(secrets[i][1], k)) return xstrdup(secrets[i][2]);
    return NULL;
}
char *secret_read(const char *a, const char *k, SecretStatus *is) { char *s = secret_get(a, k); if (is) *is = s ? SECRET_READ : SECRET_ABSENT; return s; }
bool secret_set(const char *a, const char *k, const char *v) {
    static int n;
    char *s[3] = {secrets[n % 8][0], secrets[n % 8][1], secrets[n % 8][2]};
    const char *from[3] = {a, k, v};
    for (int i = 0; i < 3; i++) snprintf(s[i], 200, "%s", from[i]);
    n++;
    return true;
}
void secret_del(const char *a, const char *k) { (void)a; (void)k; }

static void setup(void) {
    static bool done;
    if (done) return;
    done = true;
    static char dir[] = "/tmp/fosta-fuzz-XXXXXX";
    if (!mkdtemp(dir)) exit(2);
    setenv("HOME", dir, 1);
    setenv("XDG_DATA_HOME", dir, 1);
    setenv("XDG_CONFIG_HOME", dir, 1);
    char err[CRYPT_ERR];
    if (!pgp_import((const char *)gia, sizeof gia, err) || !pgp_import((const char *)rusa, sizeof rusa, err) || !pgp_import((const char *)six, sizeof six, err) ||
        !smime_import(lia, sizeof lia, "pw", err) || !smime_import(eka, sizeof eka, "pw", err)) { fprintf(stderr, "setup: %s\n", err); exit(2); }
}
static void open_both(const Mime *m, const char *pass) {
    CryptoResult r;
    pgp_open(m, pass, &r);
    buf_free(&r.plain);
    smime_open(m, pass, &r);
    buf_free(&r.plain);
}
int LLVMFuzzerTestOneInput(const u8 *p, size_t n) {
    setup();
    if (!n) return 0;
    int kind = *p++ % 7;
    n--;
    char err[CRYPT_ERR];
    Buf b = {0};
    if (kind == 0) { // a letter
        Mime *m = mime_parse((const char *)p, n);
        open_both(m, NULL);
        mime_free(m);
    } else if (kind == 1) { // packets, or CMS, with no armor around
        Mime m = {.type = (char *)"application/octet-stream", .name = (char *)"x.pgp", .body = {(char *)p, n, n}, .raw = (const char *)p, .raw_n = n};
        CryptoResult r;
        if (n && *p >> 7) { pgp_open(&m, "pw", &r); buf_free(&r.plain); }
        m.type = (char *)"application/pkcs7-mime";
        smime_open(&m, NULL, &r);
        buf_free(&r.plain);
    } else if (kind == 2) { // keys
        Rd r = pgp_rd_of(p, n);
        bool more = true;
        while (more) {
            PgpCert *c = pgp_cert_read(&r, &more);
            if (!c) continue;
            pgp_cert_judge(c, 1800000000);
            PgpCert *d = pgp_cert_merge(c, c);
            if (d) pgp_cert_judge(d, 1800000000);
            pgp_cert_write(c, false, &b);
            Secret s;
            for (int i = 0; i < c->c.n; i++) if (c->c.v[i].key.ver) pgp_key_unlock(&c->c.v[i].key, i, NULL, &s);
            pgp_cert_free(d);
            pgp_cert_free(c);
        }
    } else if (kind == 3) smime_import(p, n, "pw", err);
    else if (kind == 4) smime_ber_to_der(p, n, &b);
    else if (kind == 6) { // fields of Autocrypt, and the letter that hands over a key
        char *h = xstrndup((const char *)p, n), begin[8];
        AutocryptPeer peer;
        pgp_autocrypt_seen(h);
        pgp_gossip_seen(h, h);
        pgp_autocrypt_peer("rusa@x.ge", &peer);
        Mime *m = mime_parse(h, strlen(h));
        if (pgp_autocrypt_is_setup(m, begin)) pgp_autocrypt_setup(m, "1742-0185-6197-1303-7016-8412-3581-4441-0597", err);
        mime_free(m);
        free(h);
    }
    else {
        const char *at = (const char *)p, *end = at + n;
        char name[40];
        while (at < end && b.n < 1 << 20) pgp_armor_next(&at, end, name, &b);
        b.n = 0;
        pgp_bzip2_decode(p, n, &b, 1 << 20);
    }
    buf_free(&b);
    return 0;
}
#ifndef LIBFUZZER
static u64 state;
static u32 rnd(u32 n) { state = state * 6364136223846793005u + 1442695040888963407u; return (u32)((state >> 33) % n); }
int main(int argc, char **argv) {
    state = argc > 1 ? strtoull(argv[1], NULL, 10) : 1;
    int rounds = argc > 2 ? atoi(argv[2]) : 20000;
    setup();
    struct { int kind; Buf b; } seeds[32];
    int n = 0;
    const Bytes mails[] = {{sq6, sizeof sq6}, {enc, sizeof enc}, {ocb, sizeof ocb}, {sig, sizeof sig}, {clear, sizeof clear}, {cms1, sizeof cms1},
                           {cms2, sizeof cms2}, {cms3, sizeof cms3}, {cms4, sizeof cms4}, {cms5, sizeof cms5}};
    for (int i = 0; i < COUNT(mails); i++) { // as they are, and what is in them without the armor
        Mime *m = mime_parse((const char *)mails[i].p, mails[i].n);
        const Mime *in = m->child && m->child->next ? m->child->next : m;
        Buf raw = {0};
        char kind[40];
        const char *at = in->body.p, *end = at + in->body.n;
        if (i < 4) pgp_armor_next(&at, end, kind, &raw); else buf_add(&raw, in->body.p, in->body.n);
        seeds[n].kind = 0; seeds[n].b = (Buf){0}; buf_add(&seeds[n++].b, mails[i].p, mails[i].n);
        seeds[n].kind = 1; seeds[n++].b = raw;
        mime_free(m);
    }
    const Bytes keys[] = {{gia, sizeof gia}, {rusa, sizeof rusa}, {six, sizeof six}};
    for (int i = 0; i < 3; i++) {
        char kind[40];
        const char *at = (const char *)keys[i].p;
        seeds[n].kind = 2; seeds[n].b = (Buf){0};
        pgp_armor_next(&at, at + keys[i].n, kind, &seeds[n++].b);
    }
    seeds[n].kind = 3; seeds[n].b = (Buf){0}; buf_add(&seeds[n++].b, eka, sizeof eka);
    seeds[n].kind = 5; seeds[n].b = (Buf){0}; buf_add(&seeds[n++].b, gia, sizeof gia);
    Buf raw = {0}, field = {0};
    char kind_[40];
    const char *at_ = (const char *)rusa;
    pgp_armor_next(&at_, at_ + sizeof rusa, kind_, &raw);
    base64_encode(raw.p, raw.n, false, &field);
    for (int i = 0; i < 2; i++) {
        seeds[n].kind = 6; seeds[n].b = (Buf){0};
        buf_fmt(&seeds[n].b, "From: Rusa <rusa@x.ge>\r\nTo: gia@x.ge, rusa@x.ge\r\nDate: Mon, 21 Dec 2026 10:00:00 +0400\r\n");
        if (i) buf_fmt(&seeds[n].b, "Autocrypt-Setup-Message: v1\r\nContent-Type: multipart/mixed; boundary=b\r\n\r\n--b\r\nContent-Type: application/autocrypt-setup\r\n\r\n"
                       "<pre>\n-----BEGIN PGP MESSAGE-----\nPassphrase-Begin: 17\n\njA0EBwMCAAAAAAAAAADQAAAA\n-----END PGP MESSAGE-----\n</pre>\r\n--b--\r\n");
        else buf_fmt(&seeds[n].b, "Autocrypt: addr=rusa@x.ge; prefer-encrypt=mutual; keydata=%s\r\nAutocrypt-Gossip: addr=rusa@x.ge; keydata=%s\r\n\r\nx", field.p, field.p);
        n++;
    }
    buf_free(&raw);
    buf_free(&field);
    if (argc > 2 && str_eq(argv[1], "seeds")) { // written out, for libFuzzer to start from
        for (int i = 0; i < n; i++) {
            char path[1024];
            Buf x = {0};
            buf_ch(&x, (char)seeds[i].kind);
            buf_add(&x, seeds[i].b.p, seeds[i].b.n);
            snprintf(path, sizeof path, "%s/%d", argv[2], i);
            write_file(path, x.p, x.n, 0600);
            buf_free(&x);
        }
        rounds = 0;
    }
    for (int i = 0; i < rounds; i++) {
        int k = (int)rnd((u32)n);
        const Buf *s = &seeds[k].b;
        Buf x = {0};
        buf_ch(&x, (char)(rnd(20) ? seeds[k].kind : (int)rnd(7)));
        buf_add(&x, s->p, s->n);
        for (u32 c = 1 + rnd(4); c-- && x.n > 2;) {
            size_t at = 1 + rnd((u32)x.n - 1);
            switch (rnd(6)) {
            case 0: x.p[at] = (char)rnd(256); break;
            case 1: x.p[at] ^= (char)(1 << rnd(8)); break;
            case 2: x.n = at + 1; break;
            case 3: { size_t m = rnd(40); m = MIN(m, x.n - at); memmove(x.p + at, x.p + at + m, x.n - at - m); x.n -= m; break; }
            case 4: { size_t from = 1 + rnd((u32)x.n - 1), m = rnd(60); m = MIN(m, x.n - MAX(at, from)); memmove(x.p + at, x.p + from, m); break; }
            case 5: x.p[at] = (char)(u8[]){0, 127, 128, 255, 0x84, 0x30, 0xFE, 224}[rnd(8)]; break;
            }
        }
        u8 *exact = xmalloc(x.n); // so that reading one byte too far is seen
        memcpy(exact, x.p, x.n);
        LLVMFuzzerTestOneInput(exact, x.n);
        free(exact);
        buf_free(&x);
    }
    for (int i = 0; i < n; i++) buf_free(&seeds[i].b);
    printf("%d rounds\n", rounds);
}
#endif
