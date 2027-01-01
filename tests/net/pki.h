// A small certificate authority for tests: writes any certificate, right or
// wrong, signed with the keys of crypto.h.
#pragma once
#include "crypto/x509.h"
#include <time.h>
#include <unistd.h>

static int checks, failures;
#define CHECK(x, ...) do { checks++; if (!(x)) { failures++; printf("%s:%d: %s: ", __FILE__, __LINE__, #x); printf(" " __VA_ARGS__); puts(""); } } while (0)

typedef struct { int type; u8 priv[48], pub[97]; size_t n; } Key;
static UNUSED Key key_new(int type) {
    Key k = {.type = type, .n = type == PK_ED25519 ? 32 : type == PK_P256 ? 65 : 97};
    if (type == PK_ED25519) { random_bytes(k.priv, 32); ed25519_public(k.pub, k.priv); return k; }
    do random_bytes(k.priv, type == PK_P256 ? 32 : 48); while (!ec_public(type == PK_P256 ? EC_P256 : EC_P384, k.pub, k.priv));
    return k;
}
static UNUSED void key_sign(const Key *k, const void *p, size_t n, Buf *sig) {
    if (k->type == PK_ED25519) {
        u8 s[64];
        ed25519_sign(s, p, n, k->priv, k->pub);
        buf_add(sig, s, 64);
        return;
    }
    u8 h[64];
    Hash s;
    hash_init(&s, k->type == PK_P256 ? 256 : 384);
    hash_add(&s, p, n);
    int hn = hash_end(&s, h);
    if (!ecdsa_sign(k->type == PK_P256 ? EC_P256 : EC_P384, h, (size_t)hn, k->priv, sig)) die("cannot sign");
}

// ── Writing DER: open, fill, close ──────────────────────────────
static UNUSED size_t der_open(Buf *b, int tag) { buf_ch(b, (char)tag); return b->n; }
static UNUSED void der_close(Buf *b, size_t at) {
    size_t n = b->n - at;
    u8 head[5];
    int k = 0;
    if (n < 128) head[k++] = (u8)n;
    else {
        int bytes = n < 256 ? 1 : n < 65536 ? 2 : 3;
        head[k++] = (u8)(0x80 | bytes);
        for (int i = bytes - 1; i >= 0; i--) head[k++] = (u8)(n >> (8 * i));
    }
    buf_add(b, head, (size_t)k);
    memmove(b->p + at + k, b->p + at, n);
    memcpy(b->p + at, head, (size_t)k);
}
static UNUSED void der_put(Buf *b, int tag, const void *p, size_t n) {
    size_t at = der_open(b, tag);
    buf_add(b, p, n);
    der_close(b, at);
}
#define PUT(b, tag, s) der_put(b, tag, s, sizeof(s) - 1)
static UNUSED void der_time(Buf *b, i64 t) {
    char s[32];
    struct tm tm;
    gmtime_r(&(time_t){(time_t)t}, &tm);
    bool gen = tm.tm_year >= 150;
    strftime(s, sizeof s, gen ? "%Y%m%d%H%M%SZ" : "%y%m%d%H%M%SZ", &tm);
    der_put(b, gen ? 0x18 : 0x17, s, strlen(s));
}
static UNUSED void der_name(Buf *b, const char *cn) {
    size_t a = der_open(b, 0x30);
    if (*cn) {
        size_t c = der_open(b, 0x31), d = der_open(b, 0x30);
        PUT(b, 6, "\x55\x04\x03");
        der_put(b, 0x0C, cn, strlen(cn));
        der_close(b, d);
        der_close(b, c);
    }
    der_close(b, a);
}
static UNUSED void der_spki(Buf *b, const Key *k) {
    size_t a = der_open(b, 0x30), c = der_open(b, 0x30);
    if (k->type == PK_ED25519) PUT(b, 6, "\x2b\x65\x70");
    else {
        PUT(b, 6, "\x2a\x86\x48\xce\x3d\x02\x01");
        if (k->type == PK_P256) PUT(b, 6, "\x2a\x86\x48\xce\x3d\x03\x01\x07");
        else PUT(b, 6, "\x2b\x81\x04\x00\x22");
    }
    der_close(b, c);
    c = der_open(b, 3);
    buf_ch(b, 0);
    buf_add(b, k->pub, k->n);
    der_close(b, c);
    der_close(b, a);
}
static UNUSED void der_alg(Buf *b, const Key *k) {
    size_t a = der_open(b, 0x30);
    if (k->type == PK_ED25519) PUT(b, 6, "\x2b\x65\x70");
    else if (k->type == PK_P256) PUT(b, 6, "\x2a\x86\x48\xce\x3d\x04\x03\x02");
    else PUT(b, 6, "\x2a\x86\x48\xce\x3d\x04\x03\x03");
    der_close(b, a);
}
static UNUSED void ext_open(Buf *b, size_t at[2], int id, bool critical) {
    at[0] = der_open(b, 0x30);
    der_put(b, 6, (u8[]){0x55, 0x1D, (u8)id}, 3);
    if (critical) PUT(b, 1, "\xFF");
    at[1] = der_open(b, 4);
}
static UNUSED void ext_close(Buf *b, size_t at[2]) { der_close(b, at[1]); der_close(b, at[0]); }

// ── Certificates ────────────────────────────────────────────────
#define DAY 86400
typedef struct {
    const char *subject, *issuer;
    const Key *key, *by;           // its key, and who signs
    int from, to;                  // days from now; both 0: -1 to 90
    const char *san;               // "a.example b.example 10.0.0.1 @mail.example"
    bool ca, no_basic, v1;
    int path_len;                  // 0: none given, n: n - 1
    int ku;                        // KU_*, 0: absent
    const char *eku;               // letters: s(erver), c(lient), m(ail), a(ny), o(csp)
    const char *permit, *exclude;  // name constraints, like san; "/CN" for a directory name
    bool unknown_critical, unknown_plain, twice, ski, must_staple;
    const char *place, *fresh;     // where the list of what was withdrawn is, and what has changed since. "|" between places, " " in one: an address, /CN a name in the directory, ~CN one
                                   // relative to the issuer (alone), !CN who else keeps the list, #12 only the reasons 1 and 2
} Spec;
static void der_general(Buf *b, const char *list, bool tree) {
    while (list && *list) {
        size_t n = strcspn(list, " ");
        char s[256];
        snprintf(s, sizeof s, "%.*s", (int)n, list);
        list += n + (list[n] == ' ');
        size_t at = tree ? der_open(b, 0x30) : 0;
        u8 a[32];
        char *mask = tree ? strchr(s, '/') : NULL;
        int an = mask && mask > s ? (*mask = 0, host_address(s, a)) : host_address(s, a);
        if (mask && mask > s && an) {
            int bits = atoi(mask + 1);
            for (int i = 0; i < an; i++) a[an + i] = (u8)(bits >= 8 ? 255 : bits <= 0 ? 0 : 0xFF << (8 - bits)), bits -= 8;
            der_put(b, 0x87, a, (size_t)an * 2);
        } else if (an) der_put(b, 0x87, a, (size_t)an);
        else if (*s == '/') { size_t d = der_open(b, 0xA4); der_name(b, s + 1); der_close(b, d); }
        else if (*s == '@') der_put(b, 0x81, s + 1, strlen(s) - 1);
        else der_put(b, 0x82, s, strlen(s));
        if (tree) der_close(b, at);
    }
}
static UNUSED void der_reasons(Buf *b, int tag, const char *digits) {
    u8 v[3] = {0};
    for (; *digits >= '1' && *digits <= '8'; digits++) v[1 + (*digits - '0') / 8] |= (u8)(0x80 >> (*digits - '0') % 8);
    const int n = v[2] ? 3 : 2;
    while (v[0] < 7 && !(v[n - 1] >> v[0] & 1)) v[0]++;
    der_put(b, tag, v, (size_t)n);
}
static UNUSED void der_place(Buf *b, const char *s) { // the fields of a DistributionPoint, up to "|"
    size_t n = strcspn(s, "|"), p = 0, f = 0;
    char *in = strndup(s, n), *by = NULL, *why = NULL;
    for (char *save, *w = strtok_r(in, " ", &save); w; w = strtok_r(NULL, " ", &save)) {
        if (*w == '!') { by = w + 1; continue; }
        if (*w == '#') { why = w + 1; continue; }
        if (!p) p = der_open(b, 0xA0), f = der_open(b, *w == '~' ? 0xA1 : 0xA0);
        if (*w == '~') { Buf whole = {0}; der_name(&whole, w + 1); buf_add(b, whole.p + 4, whole.n - 4); buf_free(&whole); } // what is in its one SET
        else if (*w == '/') { size_t d = der_open(b, 0xA4); der_name(b, w + 1); der_close(b, d); }
        else der_put(b, 0x86, w, strlen(w));
    }
    if (p) der_close(b, f), der_close(b, p);
    if (why) der_reasons(b, 0x81, why);
    if (by) { size_t c = der_open(b, 0xA2), d = der_open(b, 0xA4); der_name(b, by); der_close(b, d); der_close(b, c); }
    free(in);
}
static UNUSED void ext_places(Buf *t, int id, const char *places) {
    size_t e[2], a;
    ext_open(t, e, id, false);
    a = der_open(t, 0x30);
    for (const char *p = places; *p; p += strcspn(p, "|"), p += *p == '|') { size_t one = der_open(t, 0x30); der_place(t, p); der_close(t, one); }
    der_close(t, a);
    ext_close(t, e);
}
static UNUSED Buf cert_make(const Spec *s) {
    Buf t = {0}, c = {0}, sig = {0};
    static u8 serial = 1;
    i64 now = time(NULL);
    size_t tbs = der_open(&t, 0x30), a;
    if (!s->v1) buf_add(&t, "\xA0\x03\x02\x01\x02", 5);
    der_put(&t, 2, (u8[]){1, serial++}, 2);
    der_alg(&t, s->by);
    der_name(&t, s->issuer);
    a = der_open(&t, 0x30);
    der_time(&t, now + (s->from || s->to ? s->from : -1) * DAY);
    der_time(&t, now + (s->from || s->to ? s->to : 90) * DAY);
    der_close(&t, a);
    der_name(&t, s->subject);
    der_spki(&t, s->key);
    if (!s->v1) {
        size_t e0 = der_open(&t, 0xA3), e1 = der_open(&t, 0x30), e[2];
        for (int i = 0; !s->no_basic && i < 1 + s->twice; i++) {
            ext_open(&t, e, 19, true);
            a = der_open(&t, 0x30);
            if (s->ca) PUT(&t, 1, "\xFF");
            if (s->path_len) der_put(&t, 2, (u8[]){(u8)(s->path_len - 1)}, 1);
            der_close(&t, a);
            ext_close(&t, e);
        }
        if (s->ku) {
            ext_open(&t, e, 15, true);
            u8 bits = 0;
            int unused = 0;
            for (int i = 0; i < 8; i++) if (s->ku >> i & 1) bits |= (u8)(0x80 >> i);
            while (!(bits >> unused & 1)) unused++;
            der_put(&t, 3, (u8[]){(u8)unused, bits}, 2);
            ext_close(&t, e);
        }
        if (s->eku) {
            ext_open(&t, e, 37, false);
            a = der_open(&t, 0x30);
            for (const char *p = s->eku; *p; p++) {
                if (*p == 'a') PUT(&t, 6, "\x55\x1d\x25\x00");
                else der_put(&t, 6, (u8[]){0x2b, 6, 1, 5, 5, 7, 3, *p == 's' ? 1 : *p == 'c' ? 2 : *p == 'o' ? 9 : 4}, 8);
            }
            der_close(&t, a);
            ext_close(&t, e);
        }
        if (s->san) {
            ext_open(&t, e, 17, false);
            a = der_open(&t, 0x30);
            der_general(&t, s->san, false);
            der_close(&t, a);
            ext_close(&t, e);
        }
        if (s->permit || s->exclude) {
            ext_open(&t, e, 30, true);
            a = der_open(&t, 0x30);
            size_t g;
            if (s->permit) { g = der_open(&t, 0xA0); der_general(&t, s->permit, true); der_close(&t, g); }
            if (s->exclude) { g = der_open(&t, 0xA1); der_general(&t, s->exclude, true); der_close(&t, g); }
            der_close(&t, a);
            ext_close(&t, e);
        }
        u8 id[32];
        if (s->ski || s->ca) {
            sha256(s->key->pub, s->key->n, id);
            ext_open(&t, e, 14, false);
            der_put(&t, 4, id, 20);
            ext_close(&t, e);
        }
        if (!str_eq(s->subject, s->issuer)) {
            sha256(s->by->pub, s->by->n, id);
            ext_open(&t, e, 35, false);
            a = der_open(&t, 0x30);
            der_put(&t, 0x80, id, 20);
            der_close(&t, a);
            ext_close(&t, e);
        }
        if (s->place) ext_places(&t, 31, s->place);
        if (s->fresh) ext_places(&t, 46, s->fresh);
        if (s->must_staple) {
            a = der_open(&t, 0x30);
            PUT(&t, 6, "\x2b\x06\x01\x05\x05\x07\x01\x18");
            PUT(&t, 4, "\x30\x03\x02\x01\x05");
            der_close(&t, a);
        }
        if (s->unknown_critical || s->unknown_plain) {
            a = der_open(&t, 0x30);
            PUT(&t, 6, "\x2a\x03\x04\x05");
            if (s->unknown_critical) PUT(&t, 1, "\xFF");
            PUT(&t, 4, "\x05\x00");
            der_close(&t, a);
        }
        der_close(&t, e1);
        der_close(&t, e0);
    }
    der_close(&t, tbs);
    a = der_open(&c, 0x30);
    buf_add(&c, t.p, t.n);
    der_alg(&c, s->by);
    key_sign(s->by, t.p, t.n, &sig);
    size_t d = der_open(&c, 3);
    buf_ch(&c, 0);
    buf_add(&c, sig.p, sig.n);
    der_close(&c, d);
    der_close(&c, a);
    buf_free(&t);
    buf_free(&sig);
    return c;
}
// ── A list of what an authority has withdrawn (CRL) ─────────────
typedef struct {
    const char *issuer;
    const Key *by;
    i64 from, to;                  // seconds from now
    struct { const Buf *of; int reason; i64 when; int odd; const char *issuer; } gone[6]; // when: seconds from now; reason -1: none given; odd: the number of an extension that it has as well, critical; issuer: of whom it is, as the entry says
    const char *place;             // it is only for this one: as in Spec
    const char *partly, *fresh;    // it is only for these reasons, "12"; where its deltas are
    int number, base;              // number 0: 7, -1: none; base: it is a delta to the list of that number
    bool people, authorities, attributes, indirect, v1, endless, unknown, unknown_critical, twice; // and what else a list can say
} Crl;
static UNUSED Buf crl_make(const Crl *l) {
    Buf t = {0}, c = {0}, sig = {0};
    const i64 now = time(NULL);
    size_t tbs = der_open(&t, 0x30), a, e[2];
    if (!l->v1) PUT(&t, 2, "\x01");
    der_alg(&t, l->by);
    der_name(&t, l->issuer);
    der_time(&t, now + l->from);
    if (!l->endless) der_time(&t, now + l->to);
    if (l->gone[0].of) {
        a = der_open(&t, 0x30);
        for (int i = 0; i < COUNT(l->gone) && l->gone[i].of; i++) {
            Cert x;
            if (!cert_parse((u8 *)l->gone[i].of->p, l->gone[i].of->n, &x)) die("crl_make");
            size_t one = der_open(&t, 0x30);
            der_put(&t, 2, x.serial.p, x.serial.n);
            der_time(&t, now + l->gone[i].when);
            if (l->gone[i].reason >= 0 || l->gone[i].odd || l->gone[i].issuer) {
                size_t x0 = der_open(&t, 0x30);
                if (l->gone[i].reason >= 0) { ext_open(&t, e, 21, false); der_put(&t, 0x0A, (u8[]){(u8)l->gone[i].reason}, 1); ext_close(&t, e); }
                if (l->gone[i].odd) { ext_open(&t, e, l->gone[i].odd, true); PUT(&t, 0x30, ""); ext_close(&t, e); }
                if (l->gone[i].issuer) { ext_open(&t, e, 29, true); size_t g = der_open(&t, 0x30), d = der_open(&t, 0xA4); der_name(&t, l->gone[i].issuer); der_close(&t, d); der_close(&t, g); ext_close(&t, e); }
                der_close(&t, x0);
            }
            der_close(&t, one);
        }
        der_close(&t, a);
    }
    if (!l->v1) {
        size_t e0 = der_open(&t, 0xA0), e1 = der_open(&t, 0x30);
        for (int i = 0; i < 1 + l->twice; i++) if (l->number >= 0) { ext_open(&t, e, 20, false); der_put(&t, 2, (u8[]){(u8)(l->number ? l->number : 7)}, 1); ext_close(&t, e); }
        if (l->base) { ext_open(&t, e, 27, true); der_put(&t, 2, (u8[]){(u8)l->base}, 1); ext_close(&t, e); }
        if (l->fresh) ext_places(&t, 46, l->fresh);
        if (l->place || l->people || l->authorities || l->attributes || l->partly || l->indirect) {
            ext_open(&t, e, 28, true);
            a = der_open(&t, 0x30);
            if (l->place) der_place(&t, l->place);
            if (l->people) PUT(&t, 0x81, "\xFF");
            if (l->authorities) PUT(&t, 0x82, "\xFF");
            if (l->partly) der_reasons(&t, 0x83, l->partly);
            if (l->indirect) PUT(&t, 0x84, "\xFF");
            if (l->attributes) PUT(&t, 0x85, "\xFF");
            der_close(&t, a);
            ext_close(&t, e);
        }
        if (l->unknown || l->unknown_critical) { ext_open(&t, e, 99, l->unknown_critical); PUT(&t, 5, ""); ext_close(&t, e); }
        der_close(&t, e1);
        der_close(&t, e0);
    }
    der_close(&t, tbs);
    a = der_open(&c, 0x30);
    buf_add(&c, t.p, t.n);
    der_alg(&c, l->by);
    key_sign(l->by, t.p, t.n, &sig);
    size_t d = der_open(&c, 3);
    buf_ch(&c, 0);
    buf_add(&c, sig.p, sig.n);
    der_close(&c, d);
    der_close(&c, a);
    buf_free(&t);
    buf_free(&sig);
    return c;
}
// ── An authority's answer about one certificate (OCSP) ──────────
typedef struct {
    const Buf *of, *issuer;        // about which certificate, and that of its authority
    const Key *by;                 // who signs
    const Buf *with[3];            // certificates that go along
    int status;                    // 0 good, 1 revoked, 2 unknown
    int from, to;                  // hours from now; to -9999: none given
    int hash;                      // of the names: 160 if 0
    bool by_key, critical, critical_one, damaged, other_serial;
    int refuses;                   // the status of the whole: 0 is success
} Answer;
static UNUSED void der_gentime(Buf *b, i64 t) {
    char s[32];
    struct tm tm;
    gmtime_r(&(time_t){(time_t)t}, &tm);
    strftime(s, sizeof s, "%Y%m%d%H%M%SZ", &tm);
    der_put(b, 0x18, s, strlen(s));
}
static UNUSED void der_hash(Buf *b, int kind, const void *p, size_t n) {
    u8 h[64];
    Hash s;
    hash_init(&s, kind);
    hash_add(&s, p, n);
    int k = hash_end(&s, h);
    der_put(b, 4, h, (size_t)k);
}
static UNUSED Buf answer_make(const Answer *a) {
    Buf t = {0}, sig = {0}, out = {0};
    Cert leaf, ca;
    i64 now = time(NULL);
    int kind = a->hash ? a->hash : 160;
    if (!cert_parse((const u8 *)a->of->p, a->of->n, &leaf) || !cert_parse((const u8 *)a->issuer->p, a->issuer->n, &ca)) die("no certificate to speak of");
    size_t data = der_open(&t, 0x30), x, y, z;
    if (a->by_key) { x = der_open(&t, 0xA2); der_hash(&t, 160, ca.key_point.p, ca.key_point.n); der_close(&t, x); }
    else der_put(&t, 0xA1, ca.subject.p, ca.subject.n);
    der_gentime(&t, now + a->from * 3600);
    x = der_open(&t, 0x30);
    y = der_open(&t, 0x30);
    z = der_open(&t, 0x30);
    size_t alg = der_open(&t, 0x30);
    if (kind == 160) PUT(&t, 6, "\x2b\x0e\x03\x02\x1a"); else PUT(&t, 6, "\x60\x86\x48\x01\x65\x03\x04\x02\x01");
    PUT(&t, 5, "");
    der_close(&t, alg);
    der_hash(&t, kind, ca.subject.p, ca.subject.n);
    der_hash(&t, kind, ca.key_point.p, ca.key_point.n);
    if (a->other_serial) PUT(&t, 2, "\x01\xF7\x01"); else der_put(&t, 2, leaf.serial.p, leaf.serial.n);
    der_close(&t, z);
    if (a->status == 1) { z = der_open(&t, 0xA1); der_gentime(&t, now - DAY); der_close(&t, z); } else der_put(&t, a->status ? 0x82 : 0x80, "", 0);
    der_gentime(&t, now + a->from * 3600);
    if (a->to != -9999) { z = der_open(&t, 0xA0); der_gentime(&t, now + a->to * 3600); der_close(&t, z); }
    for (int i = 0; i < 2; i++) { // extensions of the one answer, and of all
        if (i ? a->critical : a->critical_one) {
            z = der_open(&t, 0xA1);
            size_t l = der_open(&t, 0x30), e = der_open(&t, 0x30);
            PUT(&t, 6, "\x2a\x03\x04\x05"); PUT(&t, 1, "\xFF"); PUT(&t, 4, "\x05\x00");
            der_close(&t, e); der_close(&t, l); der_close(&t, z);
        }
        if (!i) der_close(&t, y), der_close(&t, x);
    }
    der_close(&t, data);
    key_sign(a->by, t.p, t.n, &sig);
    if (a->damaged) t.p[t.n - 20] ^= 1;
    size_t all = der_open(&out, 0x30);
    der_put(&out, 0x0A, (u8[]){(u8)a->refuses}, 1);
    if (!a->refuses) {
        x = der_open(&out, 0xA0);
        y = der_open(&out, 0x30);
        PUT(&out, 6, "\x2b\x06\x01\x05\x05\x07\x30\x01\x01");
        z = der_open(&out, 4);
        size_t basic = der_open(&out, 0x30);
        buf_add(&out, t.p, t.n);
        der_alg(&out, a->by);
        size_t s = der_open(&out, 3);
        buf_ch(&out, 0);
        buf_add(&out, sig.p, sig.n);
        der_close(&out, s);
        if (a->with[0]) {
            s = der_open(&out, 0xA0);
            size_t l = der_open(&out, 0x30);
            for (int i = 0; i < 3 && a->with[i]; i++) buf_add(&out, a->with[i]->p, a->with[i]->n);
            der_close(&out, l);
            der_close(&out, s);
        }
        der_close(&out, basic); der_close(&out, z); der_close(&out, y); der_close(&out, x);
    }
    der_close(&out, all);
    buf_free(&t); buf_free(&sig);
    return out;
}
static UNUSED void pem_add(Buf *out, const Buf *der) {
    Buf b = {0};
    base64_encode(der->p, der->n, false, &b);
    buf_str(out, "-----BEGIN CERTIFICATE-----\n");
    for (size_t i = 0; i < b.n; i += 64) { buf_add(out, b.p + i, MIN(b.n - i, (size_t)64)); buf_ch(out, '\n'); }
    buf_str(out, "-----END CERTIFICATE-----\n");
    buf_free(&b);
}

// ── A place for files, and openssl if there is one ──────────────
static char work[64];
static UNUSED void work_begin(void) {
    snprintf(work, sizeof work, "/tmp/fosta-test-XXXXXX");
    if (!mkdtemp(work)) die("no temporary directory");
    setenv("HOME", work, 1);
}
static UNUSED void work_end(void) {
    char cmd[128];
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", work);
    if (system(cmd)) puts("could not clean up");
}
static UNUSED const char *work_file(const char *name) {
    static char p[4][160];
    static int i;
    i = (i + 1) % 4;
    snprintf(p[i], sizeof p[i], "%s/%s", work, name);
    return p[i];
}
// From PATH, or from the Nix store if it is there already; never downloads
static UNUSED const char *find_tool(const char *name, const char *pkg) {
    static char path[4][300];
    static int i;
    i = (i + 1) % 4;
    char cmd[512];
    snprintf(cmd, sizeof cmd, "command -v %s 2>/dev/null || { d=$(timeout 20 nix build --offline --no-link --print-out-paths nixpkgs#%s 2>/dev/null) && test -x $d/bin/%s && echo $d/bin/%s; }", name, pkg, name, name);
    FILE *f = popen(cmd, "r");
    bool ok = f && fgets(path[i], sizeof path[i], f);
    if (f) pclose(f);
    if (!ok) return NULL;
    path[i][strcspn(path[i], "\n")] = 0;
    return path[i];
}
