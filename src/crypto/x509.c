// X.509 certificates by RFC 5280, and host names by RFC 6125. Everything read
// here comes from strangers: strict DER, every length checked, all work bounded.
#include "crypto/x509.h"
#include <arpa/inet.h>
#include <pthread.h>
#include <time.h>

enum { MAX_EXT = 64, MAX_DEPTH = 10, MAX_POOL = 64, MAX_SIGS = 100, MAX_COMPARE = 200000, MIN_RSA = 256 };
enum { WHY_BAD = 42, WHY_UNSUPPORTED = 43, WHY_REVOKED = 44, WHY_NO_STAPLE = 113, WHY_EXPIRED = 45, WHY_OTHER = 46, WHY_UNKNOWN_CA = 48 };

// ── DER ─────────────────────────────────────────────────────────
bool der_next(Der *d, DerItem *out) {
    if (d->n < 2 || !d->p[0] || (d->p[0] & 31) == 31) return false; // certificates have no tags above 30
    size_t len = d->p[1], head = 2;
    if (len & 0x80) {
        size_t k = len & 0x7F;
        if (!k || k > 4 || d->n < 2 + k || !d->p[2]) return false;
        len = 0;
        for (size_t i = 0; i < k; i++) len = len << 8 | d->p[2 + i];
        if (len < 128) return false; // only the shortest form is DER
        head += k;
    }
    if (len > d->n - head) return false;
    *out = (DerItem){d->p[0], {d->p + head, len}, {d->p, head + len}};
    d->p += head + len;
    d->n -= head + len;
    return true;
}
static bool take(Der *d, int tag, DerItem *out) { // moves on only if the tag is right
    if (!d->n || d->p[0] != tag) return false;
    return der_next(d, out);
}
static bool same(Der a, Der b) { return a.n == b.n && (!a.n || !memcmp(a.p, b.p, a.n)); }
#define IS(d, s) ((d).n == sizeof(s) - 1 && !memcmp((d).p, s, sizeof(s) - 1))

static bool good_int(Der b) { // shortest form
    return b.n && !(b.n > 1 && ((b.p[0] == 0 && b.p[1] < 128) || (b.p[0] == 0xFF && b.p[1] >= 128)));
}
static bool take_small(Der *d, int *v) {
    DerItem it;
    if (!take(d, 0x02, &it) || !good_int(it.body) || it.body.n > 4 || it.body.p[0] >= 128) return false;
    u32 x = 0;
    for (size_t i = 0; i < it.body.n; i++) x = x << 8 | it.body.p[i];
    *v = (int)x;
    return true;
}
static bool take_big(Der *d, Der *v) { // positive, without the leading zero
    DerItem it;
    if (!take(d, 0x02, &it) || !good_int(it.body) || it.body.p[0] >= 128) return false;
    *v = it.body;
    if (v->n > 1 && !v->p[0]) v->p++, v->n--;
    return v->n > 1 || v->p[0];
}
static bool take_bits(Der *d, Der *v) { // a bit string of whole bytes
    DerItem it;
    if (!take(d, 0x03, &it) || !it.body.n || it.body.p[0]) return false;
    *v = (Der){it.body.p + 1, it.body.n - 1};
    return true;
}

static bool two(const u8 *p, int *v) {
    if (p[0] < '0' || p[0] > '9' || p[1] < '0' || p[1] > '9') return false;
    *v = (p[0] - '0') * 10 + p[1] - '0';
    return true;
}
static bool take_time(Der *d, i64 *out) {
    DerItem it;
    if (!der_next(d, &it)) return false;
    const u8 *p = it.body.p;
    int cent, yy, mo, da, h, mi, s;
    if (it.tag == 0x17 && it.body.n == 13) {
        if (!two(p, &yy)) return false;
        cent = yy >= 50 ? 19 : 20;
        p += 2;
    } else if (it.tag == 0x18 && it.body.n == 15) {
        if (!two(p, &cent) || !two(p + 2, &yy)) return false;
        p += 4;
    } else return false;
    if (!two(p, &mo) || !two(p + 2, &da) || !two(p + 4, &h) || !two(p + 6, &mi) || !two(p + 8, &s) || p[10] != 'Z') return false;
    static const u8 days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    int y = cent * 100 + yy;
    bool leap = y % 4 == 0 && (y % 100 || y % 400 == 0);
    if (mo < 1 || mo > 12 || da < 1 || da > days[mo - 1] + (mo == 2 && leap) || h > 23 || mi > 59 || s > 59) return false;
    // By hand: timegm looks for the time zone first, and in a box there is no file to look into. Years begin in March, so that the odd day comes last
    const i64 from_march = y - (mo < 3), day = from_march * 365 + from_march / 4 - from_march / 100 + from_march / 400 + ((mo + 9) % 12 * 153 + 2) / 5 + da - 1;
    *out = (day - 719468) * 86400 + h * 3600 + mi * 60 + s;
    return true;
}

// ── Algorithms and keys ─────────────────────────────────────────
#define OID_RSA "\x2a\x86\x48\x86\xf7\x0d\x01\x01"
#define OID_SHA "\x60\x86\x48\x01\x65\x03\x04\x02"

static int hash_of(Der alg) { // the body of an AlgorithmIdentifier
    DerItem id, par;
    if (!take(&alg, 0x06, &id) || (alg.n && (!take(&alg, 0x05, &par) || par.body.n || alg.n))) return 0;
    return IS(id.body, OID_SHA "\x01") ? 256 : IS(id.body, OID_SHA "\x02") ? 384 : IS(id.body, OID_SHA "\x03") ? 512 : 0;
}
// RSASSA-PSS parameters: the one hash used for everything, or 0
static int pss_hash_of(Der par, int *salt) {
    DerItem seq, it, alg, id;
    int hash = 0, trailer = 1;
    *salt = 20;
    if (!take(&par, 0x30, &seq) || par.n) return 0;
    Der d = seq.body;
    if (!take(&d, 0xA0, &it) || !take(&it.body, 0x30, &alg) || it.body.n || !(hash = hash_of(alg.body))) return 0;
    if (!take(&d, 0xA1, &it) || !take(&it.body, 0x30, &alg) || it.body.n) return 0;
    if (!take(&alg.body, 0x06, &id) || !IS(id.body, OID_RSA "\x08")) return 0;
    if (!take(&alg.body, 0x30, &it) || alg.body.n || hash_of(it.body) != hash) return 0;
    if (take(&d, 0xA2, &it) && (!take_small(&it.body, salt) || it.body.n || *salt > 1024)) return 0;
    if (take(&d, 0xA3, &it) && (!take_small(&it.body, &trailer) || it.body.n)) return 0;
    return !d.n && trailer == 1 ? hash : 0;
}
static bool parse_sig_alg(Der alg, Cert *c) { // false: malformed. An unknown one is PK_NONE
    DerItem id, par;
    c->sig_alg = PK_NONE;
    c->sig_hash = 0;
    if (!take(&alg, 0x06, &id)) return false;
    Der o = id.body, rest = alg;
    bool none = !alg.n;
    if (alg.n && (!der_next(&alg, &par) || alg.n)) return false;
    bool null = !none && par.tag == 0x05 && !par.body.n;
    struct { const char *oid; size_t n; int alg, hash; } known[] = {
        {OID_RSA "\x0b", 9, PK_RSA, 256}, {OID_RSA "\x0c", 9, PK_RSA, 384}, {OID_RSA "\x0d", 9, PK_RSA, 512},
        {"\x2a\x86\x48\xce\x3d\x04\x03\x02", 8, PK_P256, 256}, {"\x2a\x86\x48\xce\x3d\x04\x03\x03", 8, PK_P256, 384},
        {"\x2a\x86\x48\xce\x3d\x04\x03\x04", 8, PK_P256, 512}, {"\x2b\x65\x70", 3, PK_ED25519, 512},
    };
    for (int i = 0; i < COUNT(known); i++)
        if (o.n == known[i].n && !memcmp(o.p, known[i].oid, o.n)) {
            if (!none && !(known[i].alg == PK_RSA && null)) return false;
            c->sig_alg = known[i].alg;
            c->sig_hash = known[i].hash;
        }
    if (IS(o, OID_RSA "\x0a") && (c->sig_hash = pss_hash_of(rest, &c->pss_salt))) c->sig_alg = PK_RSA_PSS;
    return true;
}
static bool parse_key(Der spki, Cert *c) { // false: malformed. An unknown kind is PK_NONE
    DerItem seq, alg, id, par = {0};
    Der bits;
    int least; // the shortest salt the key asks for: not enforced, a short one weakens nothing we rely on
    if (!take(&spki, 0x30, &seq) || spki.n) return false;
    Der d = seq.body;
    if (!take(&d, 0x30, &alg) || !take_bits(&d, &bits) || d.n || !take(&alg.body, 0x06, &id)) return false;
    Der rest = alg.body;
    if (alg.body.n && (!der_next(&alg.body, &par) || alg.body.n)) return false;
    bool pss = IS(id.body, OID_RSA "\x0a");
    if (pss || IS(id.body, OID_RSA "\x01")) {
        if (!pss && (par.tag != 0x05 || par.body.n)) return false;
        if (pss && par.tag && !(c->pss_hash = pss_hash_of(rest, &least))) return true;
        if (!take(&bits, 0x30, &seq) || bits.n || !take_big(&seq.body, &c->key_n) || !take_big(&seq.body, &c->key_e) || seq.body.n) return false;
        // Odd exponents of ordinary size only: a huge one would make checking a signature slow
        bool ok = c->key_n.n <= 1024 && c->key_e.n <= 8 && (c->key_e.p[c->key_e.n - 1] & 1) && (c->key_e.n > 1 || c->key_e.p[0] >= 3);
        if (ok) c->key_type = pss ? PK_RSA_PSS : PK_RSA;
    } else if (IS(id.body, "\x2a\x86\x48\xce\x3d\x02\x01")) {
        bool p256 = par.tag == 0x06 && IS(par.body, "\x2a\x86\x48\xce\x3d\x03\x01\x07");
        bool p384 = par.tag == 0x06 && IS(par.body, "\x2b\x81\x04\x00\x22");
        if ((!p256 && !p384) || bits.n != (p256 ? 65 : 97) || bits.p[0] != 4) return true;
        c->key_type = p256 ? PK_P256 : PK_P384;
        c->key_point = bits;
    } else if (IS(id.body, "\x2b\x65\x70") || IS(id.body, "\x2b\x65\x6e")) {
        if (par.tag || bits.n != 32) return false;
        c->key_type = id.body.p[2] == 0x70 ? PK_ED25519 : PK_X25519;
        c->key_point = bits;
    }
    return true;
}

// ── Names ───────────────────────────────────────────────────────
static bool text_of(DerItem v, Buf *out) { // any ASN.1 string as UTF-8
    const char *s = (const char *)v.body.p, *end = s + v.body.n;
    switch (v.tag) {
    case 0x0C: case 0x12: case 0x13: case 0x16: case 0x1A:
        while (s < end) buf_utf8(out, utf8_next(&s, end));
        return true;
    case 0x14: // T61: Latin-1 in practice
        while (s < end) buf_utf8(out, (u8)*s++);
        return true;
    case 0x1E:
        if (v.body.n % 2) return false;
        for (size_t i = 0; i < v.body.n; i += 2) buf_utf8(out, (u32)v.body.p[i] << 8 | v.body.p[i + 1]);
        return true;
    }
    return false;
}
static bool valid_name(Der name) {
    DerItem seq, set, atv, id, v;
    if (!take(&name, 0x30, &seq) || name.n) return false;
    while (seq.body.n) {
        if (!take(&seq.body, 0x31, &set) || !set.body.n) return false;
        while (set.body.n)
            if (!take(&set.body, 0x30, &atv) || !take(&atv.body, 0x06, &id) || !der_next(&atv.body, &v) || atv.body.n) return false;
    }
    return true;
}
static void add_len(Buf *b, size_t n) { buf_add(b, &(u32){(u32)n}, 4); }
// A form in which equal names are equal bytes: strings in lower case, spaces
// folded, whatever string type they had (RFC 5280, 7.1). A name that begins
// with the parts of another begins with its bytes.
static void fold_name(Der name, Buf *out) {
    DerItem seq, set, atv, id, v;
    if (!take(&name, 0x30, &seq)) return;
    while (take(&seq.body, 0x31, &set)) {
        size_t at = out->n;
        add_len(out, 0);
        while (take(&set.body, 0x30, &atv) && take(&atv.body, 0x06, &id) && der_next(&atv.body, &v)) {
            add_len(out, id.body.n);
            buf_add(out, id.body.p, id.body.n);
            Buf t = {0}, folded = {0};
            if (text_of(v, &t)) {
                for (size_t i = 0; i < t.n; i++) {
                    if (t.p[i] != ' ') buf_ch(&folded, t.p[i] >= 'A' && t.p[i] <= 'Z' ? (char)(t.p[i] + 32) : t.p[i]);
                    else if (folded.n && folded.p[folded.n - 1] != ' ') buf_ch(&folded, ' ');
                }
                if (folded.n && folded.p[folded.n - 1] == ' ') folded.n--;
            } else buf_add(&folded, v.whole.p, v.whole.n);
            add_len(out, folded.n);
            buf_add(out, folded.p, folded.n);
            buf_free(&t);
            buf_free(&folded);
        }
        u32 len = (u32)(out->n - at - 4);
        memcpy(out->p + at, &len, 4);
    }
}
void cert_show_name(Der name, char out[256]) { // the common name, else the organisation, else its unit
    DerItem seq, set, atv, id, v;
    int best = 0;
    *out = 0;
    if (!take(&name, 0x30, &seq)) return;
    while (take(&seq.body, 0x31, &set))
        while (take(&set.body, 0x30, &atv) && take(&atv.body, 0x06, &id) && der_next(&atv.body, &v)) {
            int rank = IS(id.body, "\x55\x04\x03") ? 3 : IS(id.body, "\x55\x04\x0a") ? 2 : IS(id.body, "\x55\x04\x0b") ? 1 : 0;
            Buf t = {0};
            if (rank <= best || !text_of(v, &t) || !t.n) { buf_free(&t); continue; }
            best = rank;
            int n = 0;
            for (const char *s = t.p, *end = t.p + t.n; s < end;) {
                u32 cp = utf8_next(&s, end);
                // Nothing that could garble or reverse the line it is shown in
                if (cp < 32 || (cp >= 127 && cp < 160) || (cp >= 0x200B && cp <= 0x200F) || (cp >= 0x2028 && cp <= 0x202E) || (cp >= 0x2060 && cp <= 0x206F)) continue;
                if (n > 250) break;
                n += utf8_put(out + n, cp);
            }
            out[n] = 0;
            buf_free(&t);
        }
}
static bool valid_general_names(Der list) {
    DerItem it;
    if (!list.n) return false;
    while (list.n) {
        if (!der_next(&list, &it) || (it.tag & 0xC0) != 0x80) return false;
        if (it.tag == 0x87 && it.body.n != 4 && it.body.n != 16) return false;
        if (it.tag == 0xA4 && !valid_name(it.body)) return false;
        if (it.tag == 0x81 || it.tag == 0x82 || it.tag == 0x86)
            for (size_t i = 0; i < it.body.n; i++) if (it.body.p[i] < 33 || it.body.p[i] > 126) return false;
    }
    return true;
}

// ── Reading a certificate ───────────────────────────────────────
static bool parse_eku(Der d, Cert *c) {
    DerItem seq, id;
    c->eku_ok_server = c->eku_ok_email = false;
    if (!take(&d, 0x30, &seq) || d.n || !seq.body.n) return false;
    while (seq.body.n) {
        if (!take(&seq.body, 0x06, &id)) return false;
        bool any = IS(id.body, "\x55\x1d\x25\x00");
        if (any || IS(id.body, "\x2b\x06\x01\x05\x05\x07\x03\x01")) c->eku_ok_server = true;
        if (any || IS(id.body, "\x2b\x06\x01\x05\x05\x07\x03\x04")) c->eku_ok_email = true;
        if (IS(id.body, "\x2b\x06\x01\x05\x05\x07\x03\x09")) c->eku_ocsp = true; // "any" does not make one a judge
    }
    return true;
}
static bool parse_ext(Der id, Der v, bool critical, Cert *c) {
    DerItem it, x;
    if (IS(id, "\x2b\x06\x01\x05\x05\x07\x01\x18")) { // TLS features: extensions the server promises to answer
        int feature;
        if (!take(&v, 0x30, &it) || v.n) return false;
        while (it.body.n) if (!take_small(&it.body, &feature)) return false; else if (feature == 5) c->must_staple = true;
        return true;
    }
    if (id.n != 3 || id.p[0] != 0x55 || id.p[1] != 0x1D) {
        if (critical) c->critical_unknown = true;
        return true;
    }
    switch (id.p[2]) {
    case 14:
        if (!take(&v, 0x04, &it) || v.n) return false;
        c->ski = it.body;
        return true;
    case 15: {
        if (!take(&v, 0x03, &it) || v.n || it.body.n < 2 || it.body.n > 3 || it.body.p[0] > 7) return false;
        int unused = it.body.p[0], ku = 0;
        if (it.body.p[it.body.n - 1] & ((1 << unused) - 1)) return false;
        for (int i = 0; i < 9; i++)
            if ((size_t)(1 + i / 8) < it.body.n && it.body.p[1 + i / 8] >> (7 - i % 8) & 1) ku |= 1 << i;
        c->key_usage = ku;
        return true;
    }
    case 17:
        if (!take(&v, 0x30, &it) || v.n || !valid_general_names(it.body)) return false;
        c->san = it.body;
        return true;
    case 19:
        if (!take(&v, 0x30, &it) || v.n) return false;
        c->has_basic = true;
        if (take(&it.body, 0x01, &x)) {
            if (x.body.n != 1 || (x.body.p[0] && x.body.p[0] != 0xFF)) return false;
            c->is_ca = x.body.p[0];
        }
        if (it.body.n && (!take_small(&it.body, &c->path_len) || it.body.n)) return false;
        return true;
    case 30:
        if (!take(&v, 0x30, &it) || v.n || !it.body.n) return false;
        c->constraints = it.body;
        return true;
    case 31: // read when it is needed (pim/smime_crl.c). One that must be understood is left to those who always look
    case 46:
        if (take(&v, 0x30, &it) && !v.n) *(id.p[2] == 31 ? &c->places : &c->fresh) = it.body;
        break;
    case 32: // Policies: every policy is acceptable here, so there is nothing to enforce
        return true;
    case 35:
        if (!take(&v, 0x30, &it) || v.n) return false;
        if (take(&it.body, 0x80, &x)) c->aki = x.body;
        return true;
    case 37:
        return parse_eku(v, c);
    }
    if (critical) c->critical_unknown = true;
    return true;
}
static bool parse_extensions(Der d, Cert *c) {
    DerItem seq, ext, id, crit, val;
    Der seen[MAX_EXT];
    int n = 0;
    if (!take(&d, 0x30, &seq) || d.n || !seq.body.n) return false;
    while (seq.body.n) {
        if (n == MAX_EXT || !take(&seq.body, 0x30, &ext) || !take(&ext.body, 0x06, &id)) return false;
        bool critical = false;
        if (take(&ext.body, 0x01, &crit)) {
            if (crit.body.n != 1 || (crit.body.p[0] && crit.body.p[0] != 0xFF)) return false;
            critical = crit.body.p[0];
        }
        if (!take(&ext.body, 0x04, &val) || ext.body.n) return false;
        for (int i = 0; i < n; i++) if (same(seen[i], id.body)) return false;
        seen[n++] = id.body;
        if (!parse_ext(id.body, val.body, critical, c)) return false;
    }
    return true;
}
bool cert_parse(const u8 *der, size_t n, Cert *c) {
    DerItem cert, tbs, it, alg, alg2;
    Der d = {der, n};
    *c = (Cert){.path_len = -1, .key_usage = -1, .eku_ok_server = true, .eku_ok_email = true, .version = 1};
    if (!take(&d, 0x30, &cert) || d.n) return false;
    c->whole = cert.whole;
    if (!take(&cert.body, 0x30, &tbs) || !take(&cert.body, 0x30, &alg) || !take_bits(&cert.body, &c->sig) || cert.body.n) return false;
    c->tbs = tbs.whole;
    d = tbs.body;
    if (take(&d, 0xA0, &it)) {
        if (!take_small(&it.body, &c->version) || it.body.n || c->version < 1 || c->version > 2) return false;
        c->version++;
    }
    if (!take(&d, 0x02, &it) || !good_int(it.body) || it.body.n > 21) return false;
    c->serial = it.body;
    if (!take(&d, 0x30, &alg2) || !same(alg.whole, alg2.whole) || !parse_sig_alg(alg.body, c)) return false;
    if (!take(&d, 0x30, &it) || !valid_name(it.whole)) return false;
    c->issuer = it.whole;
    if (!take(&d, 0x30, &it) || !take_time(&it.body, &c->not_before) || !take_time(&it.body, &c->not_after) || it.body.n) return false;
    if (!take(&d, 0x30, &it) || !valid_name(it.whole)) return false;
    c->subject = it.whole;
    if (!take(&d, 0x30, &it) || !parse_key(it.whole, c)) return false;
    c->spki = it.whole;
    if (c->version >= 2) { // the unique identifiers nobody uses
        take(&d, 0x81, &it);
        take(&d, 0x82, &it);
    }
    if (c->version == 3 && take(&d, 0xA3, &it) && !parse_extensions(it.body, c)) return false;
    if (d.n) return false;
    cert_show_name(c->subject, c->name);
    return true;
}

// ── Signatures ──────────────────────────────────────────────────
static bool check_sig(const Cert *key, int alg, int kind, int salt, Der msg, Der sig) {
    u8 h[64];
    if (alg == PK_ED25519) return key->key_type == PK_ED25519 && sig.n == 64 && ed25519_verify(sig.p, msg.p, msg.n, key->key_point.p);
    if (kind != 256 && kind != 384 && kind != 512) return false;
    Hash s;
    hash_init(&s, kind);
    hash_add(&s, msg.p, msg.n);
    hash_end(&s, h);
    Der n = key->key_n, e = key->key_e, pt = key->key_point;
    switch (alg) {
    case PK_RSA:
        return key->key_type == PK_RSA && rsa_verify_pkcs1(n.p, n.n, e.p, e.n, kind, h, sig.p, sig.n);
    case PK_RSA_PSS:
        if (key->key_type != PK_RSA && (key->key_type != PK_RSA_PSS || (key->pss_hash && key->pss_hash != kind))) return false;
        return rsa_verify_pss_salt(n.p, n.n, e.p, e.n, kind, h, sig.p, sig.n, salt);
    case PK_P256:
        if (key->key_type != PK_P256 && key->key_type != PK_P384) return false;
        return ecdsa_verify(key->key_type == PK_P256 ? EC_P256 : EC_P384, h, (size_t)kind / 8, pt.p, pt.n, sig.p, sig.n);
    }
    return false;
}
bool cert_verify_sig(const Cert *c, const Cert *issuer) { return check_sig(issuer, c->sig_alg, c->sig_hash, c->pss_salt, c->tbs, c->sig); }

bool verify_signature(const Cert *c, int scheme, const u8 *msg, size_t mn, const u8 *sig, size_t sn) {
    static const struct { int scheme, key, alg, hash; } T[] = {
        {0x0403, PK_P256, PK_P256, 256}, {0x0503, PK_P384, PK_P256, 384}, {0x0807, PK_ED25519, PK_ED25519, 512},
        {0x0804, PK_RSA, PK_RSA_PSS, 256}, {0x0805, PK_RSA, PK_RSA_PSS, 384}, {0x0806, PK_RSA, PK_RSA_PSS, 512},
        {0x0809, PK_RSA_PSS, PK_RSA_PSS, 256}, {0x080a, PK_RSA_PSS, PK_RSA_PSS, 384}, {0x080b, PK_RSA_PSS, PK_RSA_PSS, 512},
        {0x0401, PK_RSA, PK_RSA, 256}, {0x0501, PK_RSA, PK_RSA, 384}, {0x0601, PK_RSA, PK_RSA, 512},
    };
    for (int i = 0; i < COUNT(T); i++)
        if (T[i].scheme == scheme) return c->key_type == T[i].key && check_sig(c, T[i].alg, T[i].hash, T[i].hash / 8, (Der){msg, mn}, (Der){sig, sn});
    return false;
}

// ── PEM ─────────────────────────────────────────────────────────
bool pem_next(const char **p, const char *end, const char *label, Buf *der) {
    while (*p < end) {
        const char *b = memmem(*p, (size_t)(end - *p), "-----BEGIN ", 11);
        if (!b) break;
        const char *name = b + 11, *close = memmem(name, (size_t)MIN(end - name, 80), "-----", 5);
        *p = name;
        if (!close || memchr(name, '\n', (size_t)(close - name))) continue;
        char stop[128];
        int sn = snprintf(stop, sizeof stop, "-----END %.*s-----", (int)(close - name), name);
        // Only up to where the next one begins, or many beginnings without an end would take for ever
        const char *body = close + 5, *next = memmem(body, (size_t)(end - body), "-----BEGIN ", 11);
        const char *e = memmem(body, (size_t)((next ? next : end) - body), stop, (size_t)sn);
        if (!e) continue;
        *p = e + sn;
        if (label && (strlen(label) != (size_t)(close - name) || memcmp(label, name, (size_t)(close - name)))) continue;
        der->n = 0;
        if (base64_decode(body, (size_t)(e - body), der) && der->n) return true;
    }
    *p = end;
    return false;
}

// ── Host names ──────────────────────────────────────────────────
int host_address(const char *host, u8 out[16]) {
    char t[64];
    size_t n = strlen(host);
    if (n > 2 && host[0] == '[' && host[n - 1] == ']') host++, n -= 2;
    if (!n || n >= sizeof t) return 0;
    memcpy(t, host, n);
    t[n] = 0;
    return inet_pton(AF_INET, t, out) == 1 ? 4 : inet_pton(AF_INET6, t, out) == 1 ? 16 : 0;
}
static int puny_digit(u32 d) { return (int)(d < 26 ? 'a' + d : '0' + d - 26); }
static bool puny_label(const u32 *cp, int n, Buf *out) { // RFC 3492
    size_t start = out->n;
    int basic = 0;
    buf_str(out, "xn--");
    for (int i = 0; i < n; i++) if (cp[i] < 128) buf_ch(out, (char)cp[i]), basic++;
    if (basic) buf_ch(out, '-');
    u32 at = 128, delta = 0, bias = 72;
    for (int done = basic; done < n;) {
        u32 next = UINT32_MAX;
        for (int i = 0; i < n; i++) if (cp[i] >= at && cp[i] < next) next = cp[i];
        delta += (next - at) * (u32)(done + 1); // 63 characters below 0x110000: far from overflow
        at = next;
        for (int i = 0; i < n; i++) {
            if (cp[i] < at) delta++;
            if (cp[i] != at) continue;
            u32 q = delta;
            for (u32 k = 36;; k += 36) {
                u32 t = k <= bias ? 1 : k >= bias + 26 ? 26 : k - bias;
                if (q < t) break;
                buf_ch(out, (char)puny_digit(t + (q - t) % (36 - t)));
                q = (q - t) / (36 - t);
            }
            buf_ch(out, (char)puny_digit(q));
            delta = done == basic ? delta / 700 : delta / 2;
            delta += delta / (u32)(done + 1);
            u32 k = 0;
            for (; delta > 455; k += 36) delta /= 35;
            bias = k + 36 * delta / (delta + 38);
            delta = 0;
            done++;
        }
        delta++;
        at++;
    }
    return out->n - start <= 63;
}
bool host_ascii(const char *host, char out[256]) {
    u8 addr[16];
    size_t len = strlen(host);
    if (host_address(host, addr)) {
        bool br = *host == '[';
        snprintf(out, 256, "%.*s", (int)(len - (br ? 2 : 0)), host + br);
        for (char *s = out; *s; s++) if (*s >= 'A' && *s <= 'Z') *s = (char)(*s + 32);
        return true;
    }
    Buf b = {0};
    u32 label[64];
    int n = 0;
    bool ok = len > 0 && len < 1024, wide = false;
    const char *s = host, *end = host + len;
    while (ok && s <= end) {
        u32 c = s < end ? utf8_next(&s, end) : (s++, '.');
        if (c >= 0xFF01 && c <= 0xFF5E) c -= 0xFEE0; // full-width forms
        if (c == 0x3002 || c == 0xFF61) c = '.';
        if (c == '.') {
            if (!n && s > end && b.n) break; // a dot at the end is fine
            ok = n > 0 && b.n < 250;
            if (!ok) break;
            if (b.n) buf_ch(&b, '.');
            if (wide) ok = puny_label(label, n, &b);
            else for (int i = 0; i < n; i++) buf_ch(&b, (char)label[i]);
            n = 0;
            wide = false;
            continue;
        }
        c = cp_lower(c);
        bool plain = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
        bool odd = c < 0xA1 || c == 0xAD || c == 0xFFFD || c == 0xFEFF || cp_is_space(c) || (c >= 0x200B && c <= 0x206F) || (c >= 0xE000 && c <= 0xF8FF);
        ok = (plain || !odd) && n < 63;
        if (ok) label[n++] = c;
        wide |= c >= 128;
    }
    ok = ok && b.n && b.n <= 253;
    const char *last = ok ? strrchr(b.p, '.') : NULL;
    last = last ? last + 1 : b.p;
    if (ok && !last[strspn(last, "0123456789")]) ok = false; // looks like an address, but is none
    if (ok) memcpy(out, b.p, b.n + 1);
    buf_free(&b);
    return ok;
}

static bool ieq(const u8 *a, const u8 *b, size_t n) {
    for (size_t i = 0; i < n; i++) {
        u8 x = a[i], y = b[i];
        if ((x >= 'A' && x <= 'Z' ? x + 32 : x) != (y >= 'A' && y <= 'Z' ? y + 32 : y)) return false;
    }
    return true;
}
static bool dns_matches(Der pat, const char *host) {
    size_t hn = strlen(host);
    if (pat.n > 2 && pat.p[0] == '*' && pat.p[1] == '.') { // stands for exactly one whole label
        const char *dot = strchr(host, '.');
        Der rest = {pat.p + 1, pat.n - 1};
        if (!dot || dot == host || !memchr(rest.p + 1, '.', rest.n - 1)) return false; // never "*.com"
        hn -= (size_t)(dot - host);
        return rest.n == hn && ieq(rest.p, (const u8 *)dot, hn);
    }
    return pat.n == hn && ieq(pat.p, (const u8 *)host, hn);
}
bool cert_matches_host(const Cert *c, const char *host) {
    char h[256];
    u8 addr[16];
    int an = host_address(host, addr);
    if (!an && !host_ascii(host, h)) return false;
    Der list = c->san;
    DerItem it;
    while (list.n && der_next(&list, &it)) {
        if (an && it.tag == 0x87 && it.body.n == (size_t)an && !memcmp(it.body.p, addr, (size_t)an)) return true;
        if (!an && it.tag == 0x82 && dns_matches(it.body, h)) return true;
    }
    return false;
}

// ── Name constraints ────────────────────────────────────────────
static bool under(Der name, Der base) { // the domain itself or anything below it; ".x" is below only
    if (!base.n) return true;
    if (name.n == base.n) return ieq(name.p, base.p, name.n);
    if (name.n < base.n || !ieq(name.p + name.n - base.n, base.p, base.n)) return false;
    return base.p[0] == '.' || name.p[name.n - base.n - 1] == '.';
}
static bool host_or_below(Der host, Der base) { // for mail and web addresses: one host, or ".x" for all below
    if (base.n && base.p[0] == '.') return host.n > base.n && under(host, base);
    return host.n == base.n && ieq(host.p, base.p, host.n);
}
// 1: the name is covered, 0: it is not, -1: cannot be told
static int covered(int tag, Der name, Der base, bool excluded) {
    if (tag == 0x82) {
        if (under(name, base)) return 1;
        // "*.x" also stands for an excluded "a.x"
        if (excluded && name.n > 2 && name.p[0] == '*') {
            const u8 *dot = memchr(base.p, '.', base.n);
            Der parent = dot ? (Der){dot, (size_t)(base.p + base.n - dot)} : (Der){0};
            return dot && dot > base.p && parent.n == name.n - 1 && ieq(parent.p, name.p + 1, parent.n);
        }
        return 0;
    }
    if (tag == 0x87) {
        if (base.n != 8 && base.n != 32) return -1;
        if (name.n * 2 != base.n) return 0;
        for (size_t i = 0; i < name.n; i++) if ((name.p[i] ^ base.p[i]) & base.p[name.n + i]) return 0;
        return 1;
    }
    if (tag == 0x81) {
        const u8 *at = memrchr(name.p, '@', name.n), *bat = memrchr(base.p, '@', base.n);
        if (!at) return -1;
        Der host = {at + 1, (size_t)(name.p + name.n - at - 1)};
        if (!bat) return host_or_below(host, base);
        Der bhost = {bat + 1, (size_t)(base.p + base.n - bat - 1)};
        return same((Der){name.p, (size_t)(at - name.p)}, (Der){base.p, (size_t)(bat - base.p)}) && host.n == bhost.n && ieq(host.p, bhost.p, host.n);
    }
    if (tag == 0x86) {
        const u8 *s = memmem(name.p, name.n, "://", 3), *end = name.p + name.n;
        if (!s) return -1;
        s += 3;
        for (const u8 *q = s; q < end; q++) if (*q == '/' || *q == '?' || *q == '#') { end = q; break; }
        const u8 *at = memrchr(s, '@', (size_t)(end - s));
        if (at) s = at + 1;
        const u8 *colon = memchr(s, ':', (size_t)(end - s));
        if (colon) end = colon;
        if (end == s || *s == '[' || (end[-1] >= '0' && end[-1] <= '9')) return -1; // an address, not a name
        return host_or_below((Der){s, (size_t)(end - s)}, base);
    }
    if (tag == 0xA4) {
        if (!valid_name(base)) return -1;
        Buf a = {0}, b = {0};
        fold_name(name, &a);
        fold_name(base, &b);
        int r = a.n >= b.n && (!b.n || !memcmp(a.p, b.p, b.n));
        buf_free(&a);
        buf_free(&b);
        return r;
    }
    return -1;
}
static bool trees_allow(Der trees, bool excluded, int tag, Der name, int *budget) {
    DerItem tree, base;
    bool any = false;
    while (trees.n) {
        if (--*budget < 0 || !take(&trees, 0x30, &tree) || !der_next(&tree.body, &base) || tree.body.n) return false;
        if (base.tag != tag) continue;
        int r = covered(tag, name, base.body, excluded);
        if (r < 0 || (r && excluded)) return false;
        if (r) return true;
        any = true;
    }
    return excluded || !any;
}
// Whether an authority with these constraints may vouch for this certificate
static bool constraints_allow(Der nc, const Cert *c, int *budget) {
    DerItem permitted = {0}, excluded = {0}, it;
    if (!nc.n) return true;
    if (take(&nc, 0xA0, &permitted) && !permitted.body.n) return false;
    if (take(&nc, 0xA1, &excluded) && !excluded.body.n) return false;
    if (nc.n || (!permitted.body.n && !excluded.body.n)) return false;
#define ALLOWED(tag, name) (trees_allow(excluded.body, true, tag, name, budget) && trees_allow(permitted.body, false, tag, name, budget))
    bool has_mail = false;
    for (Der list = c->san; list.n && der_next(&list, &it);) {
        has_mail |= it.tag == 0x81;
        if (!ALLOWED(it.tag, it.body)) return false;
    }
    if (c->subject.n > 2 && !ALLOWED(0xA4, c->subject)) return false;
    if (has_mail) return true;
    DerItem seq, set, atv, id, v; // old certificates keep the mail address in the subject
    Der name = c->subject;
    if (!take(&name, 0x30, &seq)) return false;
    while (take(&seq.body, 0x31, &set))
        while (take(&set.body, 0x30, &atv) && take(&atv.body, 0x06, &id) && der_next(&atv.body, &v))
            if (IS(id.body, "\x2a\x86\x48\x86\xf7\x0d\x01\x09\x01") && !ALLOWED(0x81, v.body)) return false;
    return true;
#undef ALLOWED
}

// ── The system's roots, read once, in order of their folded subject ─
typedef struct { Cert c; Buf der; u64 key; } Root;
static Vec(Root) roots;
static pthread_once_t roots_once = PTHREAD_ONCE_INIT;

static u64 name_key(Der name) {
    Buf b = {0};
    fold_name(name, &b);
    u64 k = hash_bytes(b.p, b.n, 7);
    buf_free(&b);
    return k;
}
static bool same_name(Der a, Der b) {
    if (same(a, b)) return true;
    Buf x = {0}, y = {0};
    fold_name(a, &x);
    fold_name(b, &y);
    bool r = x.n == y.n && (!x.n || !memcmp(x.p, y.p, x.n));
    buf_free(&x);
    buf_free(&y);
    return r;
}
static int by_key(const void *a, const void *b) {
    u64 x = ((const Root *)a)->key, y = ((const Root *)b)->key;
    return (x > y) - (x < y);
}
static void load_roots(void) {
    const char *env = getenv("SSL_CERT_FILE"), *nix = getenv("NIX_SSL_CERT_FILE");
    const char *paths[] = {env, nix, "/etc/ssl/certs/ca-certificates.crt", "/etc/ssl/certs/ca-bundle.crt",
                           "/etc/pki/tls/certs/ca-bundle.crt", "/etc/ssl/cert.pem"};
    for (int i = 0; i < COUNT(paths) && !roots.n; i++) {
        Map m = paths[i] && *paths[i] ? map_file(paths[i]) : (Map){0};
        if (!m.p) continue;
        const char *p = (const char *)m.p, *end = p + m.n;
        Root r = {0};
        while (pem_next(&p, end, "CERTIFICATE", &r.der)) {
            if (!cert_parse((const u8 *)r.der.p, r.der.n, &r.c)) continue;
            r.key = name_key(r.c.subject);
            vec_push(&roots, r);
            r = (Root){0};
        }
        buf_free(&r.der);
        unmap(m);
        log_msg("%d trusted roots from %s", roots.n, paths[i]);
    }
    if (roots.n) qsort(roots.v, (size_t)roots.n, sizeof *roots.v, by_key);
}
int cert_roots(void) {
    pthread_once(&roots_once, load_roots);
    return roots.n;
}
static int first_root(u64 key) {
    int lo = 0, hi = roots.n;
    while (lo < hi) {
        int mid = (lo + hi) / 2;
        if (roots.v[mid].key < key) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

// ── Building and checking the path ──────────────────────────────
typedef struct {
    Cert *pool; int n;
    const char *host;
    i64 now;
    int sigs, compares, why;
    char err[768];
    const Cert *issuer; // of the certificate in question, once the path stands. NULL: it is trusted by itself
    const Cert *path[MAX_DEPTH + 1]; int steps; // the path, with its root
} Check;
static_assert(CERT_PATH == MAX_DEPTH + 1);
// The language of the interface (app/tr.c); by themselves these files speak English
__attribute__((weak)) const char *tr(const char *english) { return english; }
static _Thread_local char last_error[768];

PRINTF(3, 4) static bool no(Check *k, int why, const char *fmt, ...) { // the first reason found is the one told
    if (*k->err) return false;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(k->err, sizeof k->err, fmt, ap);
    va_end(ap);
    k->why = why;
    return false;
}
void cert_show_day(char out[60], i64 t) {
    const char *M[] = {tr("January"), tr("February"), tr("March"), tr("April"), tr("May"), tr("June"), tr("July"), tr("August"),
                       tr("September"), tr("October"), tr("November"), tr("December")};
    struct tm tm;
    time_t v = (time_t)t;
    gmtime_r(&v, &tm);
    snprintf(out, 60, "%d %s %d", tm.tm_mday, M[tm.tm_mon], tm.tm_year + 1900);
}
static bool in_date(Check *k, const Cert *c, const char *what) {
    char d[60];
    if (k->now > c->not_after) {
        cert_show_day(d, c->not_after);
        return no(k, WHY_EXPIRED, tr("%s expired on %s. Its owner has to renew it. If the date on this computer is wrong, correct that."), what, d);
    }
    if (k->now < c->not_before) {
        cert_show_day(d, c->not_before);
        return no(k, WHY_EXPIRED, tr("%s is only valid from %s. Check the date on this computer."), what, d);
    }
    return true;
}
bool cert_key_strong(const Cert *c) {
    if (c->key_type == PK_RSA || c->key_type == PK_RSA_PSS) return c->key_n.n >= MIN_RSA && (c->key_n.n > MIN_RSA || c->key_n.p[0] >= 128);
    return c->key_type != PK_NONE;
}
static bool self_issued(const Cert *c) { return same_name(c->issuer, c->subject); }

// Whether a certificate that did sign path[n-1] was entitled to
static bool may_issue(Check *k, const Cert *ca, const Cert *const *path, int n, bool root) {
    char what[420];
    snprintf(what, sizeof what, tr("The certificate of the authority \"%.200s\""), ca->name);
    if (!in_date(k, ca, what)) return false;
    if (ca->critical_unknown) return no(k, WHY_UNSUPPORTED, tr("%s has rules that Fosta does not know, so it cannot be trusted."), what);
    bool old_root = root && ca->version < 3; // from before there was a way to say so
    if (!old_root && !ca->is_ca) return no(k, WHY_BAD, tr("\"%s\" signed the server's certificate but is not a certificate authority."), ca->name);
    if (ca->key_usage >= 0 && !(ca->key_usage & KU_CERTS)) return no(k, WHY_BAD, tr("%s does not allow it to sign other certificates."), what);
    if (!(k->host ? ca->eku_ok_server : ca->eku_ok_email)) return no(k, WHY_BAD, k->host ? tr("%s is not meant for servers.") : tr("%s is not meant for mail."), what);
    if (!cert_key_strong(ca)) return no(k, WHY_UNSUPPORTED, tr("%s has a key that is too weak or of an unknown kind."), what);
    int below = 0;
    for (int i = 1; i < n; i++) below += !self_issued(path[i]);
    if (ca->path_len >= 0 && below > ca->path_len) return no(k, WHY_BAD, tr("%s does not allow a chain this long."), what);
    for (int i = 0; ca->constraints.n && i < n; i++)
        if ((!i || !self_issued(path[i])) && !constraints_allow(ca->constraints, path[i], &k->compares))
            return no(k, WHY_BAD, tr("The authority \"%s\" may not issue certificates for this name."), ca->name);
    return true;
}
static bool signed_by(Check *k, const Cert *c, const Cert *ca) {
    if (k->sigs <= 0) return false;
    k->sigs--;
    return cert_verify_sig(c, ca);
}
static bool extend(Check *k, const Cert **path, int n) {
    const Cert *cur = path[n - 1];
    if (cur->issuer.n <= 2) return false;
    u64 key = name_key(cur->issuer);
    for (int i = first_root(key); i < roots.n && roots.v[i].key == key; i++) {
        const Cert *r = &roots.v[i].c;
        if (same_name(r->subject, cur->issuer) && signed_by(k, cur, r) && may_issue(k, r, path, n, true)) { if (n == 1) k->issuer = r; path[n] = r, k->steps = n + 1; return true; }
    }
    if (n >= MAX_DEPTH) return false;
    // First those whose key identifier fits, then the others: it is only a hint
    for (int pass = 0; pass < 2; pass++)
        for (int i = 1; i < k->n; i++) {
            const Cert *c = &k->pool[i];
            bool fits = !cur->aki.n || !c->ski.n || same(cur->aki, c->ski), used = false;
            if (fits != (pass == 0)) continue;
            for (int j = 0; j < n; j++) used |= same(path[j]->spki, c->spki) && same(path[j]->subject, c->subject);
            if (used || !same_name(c->subject, cur->issuer) || !signed_by(k, cur, c) || !may_issue(k, c, path, n, false)) continue;
            path[n] = c;
            if (extend(k, path, n + 1)) { if (n == 1) k->issuer = c; return true; }
        }
    return false;
}
static bool check_leaf(Check *k, const Cert *c) {
    char what[420], names[200] = "";
    if (k->host) snprintf(what, sizeof what, tr("The certificate of %.255s"), k->host);
    else snprintf(what, sizeof what, tr("The certificate of \"%.255s\""), c->name);
    if (!in_date(k, c, what)) return false;
    if (k->host && !cert_matches_host(c, k->host)) {
        DerItem it;
        for (Der l = c->san; l.n && der_next(&l, &it);)
            if (it.tag == 0x82 && !*names) snprintf(names, sizeof names, "%.*s", (int)MIN(it.body.n, 150), (const char *)it.body.p);
        if (!*names) snprintf(names, sizeof names, "%.150s", *c->name ? c->name : tr("no name at all"));
        return no(k, WHY_BAD, tr("The server showed a certificate for %s, not for %s. Check the server name. "
                     "If it is right, someone may be intercepting the connection."), names, k->host);
    }
    if (c->critical_unknown) return no(k, WHY_UNSUPPORTED, tr("%s has rules that Fosta does not know, so it cannot be trusted."), what);
    if (!(k->host ? c->eku_ok_server : c->eku_ok_email)) return no(k, WHY_UNSUPPORTED, k->host ? tr("%s is not meant for servers.") : tr("%s is not meant for mail."), what);
    if (k->host && c->key_usage >= 0 && !(c->key_usage & KU_SIGN)) return no(k, WHY_UNSUPPORTED, tr("%s does not allow its key to sign, which TLS 1.3 needs."), what);
    if (!cert_key_strong(c)) return no(k, WHY_UNSUPPORTED, tr("%s has a key that is too weak or of an unknown kind."), what);
    return true;
}
static bool check_all(Check *k) {
    const Cert *c = k->path[0] = &k->pool[0];
    k->steps = 1;
    if (!check_leaf(k, c)) return false;
    // Trusted by name on this very computer: nobody has to vouch for it
    u64 key = name_key(c->subject);
    for (int i = first_root(key); i < roots.n && roots.v[i].key == key; i++)
        if (same(roots.v[i].c.whole, c->whole)) return true;
    if (!roots.n) return no(k, WHY_UNKNOWN_CA, "%s", tr("This computer has no list of trusted certificate authorities. Install the ca-certificates package, or set SSL_CERT_FILE."));
    if (extend(k, k->path, 1)) return true;
    if (c->sig_alg == PK_NONE) return no(k, WHY_UNSUPPORTED, "%s", tr("The certificate is signed in an outdated or unknown way. Its owner has to replace it."));
    if (self_issued(c) && cert_verify_sig(c, c))
        return no(k, WHY_UNKNOWN_CA, "%s", tr("The server made its own certificate, so nobody confirms that it is genuine. If it is your server, add the certificate to this computer's trusted ones."));
    char issuer[256];
    cert_show_name(c->issuer, issuer);
    return no(k, WHY_UNKNOWN_CA, tr("The certificate was issued by \"%s\", which this computer does not trust."), *issuer ? issuer : tr("an unnamed authority"));
}

// ── Stapled OCSP answers (RFC 6960) ─────────────────────────────
enum { MAX_ANSWERS = 64, MAX_SPEAKERS = 4, SKEW = 600, WITHOUT_END = 7 * 86400 }; // WITHOUT_END: for an answer that does not say how long it holds
static bool no_critical(Der *d, int tag) { // the extensions behind `tag`, if there are any: none may be one that has to be understood
    DerItem it, seq, ext, x;
    if (!take(d, tag, &it)) return true;
    if (!take(&it.body, 0x30, &seq) || it.body.n) return false;
    while (seq.body.n) {
        if (!take(&seq.body, 0x30, &ext) || !take(&ext.body, 0x06, &x)) return false;
        if (take(&ext.body, 0x01, &x) && (x.body.n != 1 || x.body.p[0])) return false;
        if (!take(&ext.body, 0x04, &x) || ext.body.n) return false;
    }
    return true;
}
static bool take_gentime(Der *d, i64 *out) { return d->n && d->p[0] == 0x18 && take_time(d, out); }
static bool names_it(Der id, const Cert *leaf, const Cert *issuer) { // is a CertID that of this certificate?
    DerItem alg, oid, null, name, key, serial, spki, skip;
    Der bits, d = issuer->spki;
    if (!take(&id, 0x30, &alg) || !take(&id, 0x04, &name) || !take(&id, 0x04, &key) || !take(&id, 0x02, &serial) || id.n || !same(serial.body, leaf->serial)) return false;
    if (!take(&alg.body, 0x06, &oid) || (alg.body.n && (!take(&alg.body, 0x05, &null) || null.body.n || alg.body.n))) return false;
    int kind = IS(oid.body, "\x2b\x0e\x03\x02\x1a") ? 160 : IS(oid.body, OID_SHA "\x01") ? 256 : IS(oid.body, OID_SHA "\x02") ? 384 : IS(oid.body, OID_SHA "\x03") ? 512 : 0;
    if (!kind || !take(&d, 0x30, &spki) || !take(&spki.body, 0x30, &skip) || !take_bits(&spki.body, &bits)) return false;
    const Der of[2] = {leaf->issuer, bits}, said[2] = {name.body, key.body};
    for (int i = 0; i < 2; i++) {
        u8 h[64];
        Hash s;
        hash_init(&s, kind);
        hash_add(&s, of[i].p, of[i].n);
        if (!same(said[i], (Der){h, (size_t)hash_end(&s, h)})) return false;
    }
    return true;
}
Staple staple_read(Der response, const Cert *leaf, const Cert *issuer, i64 now, i64 *good_until) {
    DerItem it, seq, basic, data, alg, list, one, id, status, certs;
    Der sig;
    Cert how = {0};
    *good_until = 0;
    if (!take(&response, 0x30, &seq) || response.n || !take(&seq.body, 0x0A, &it) || it.body.n != 1 || it.body.p[0]) return STAPLE_NONE;
    if (!take(&seq.body, 0xA0, &it) || seq.body.n || !take(&it.body, 0x30, &seq) || it.body.n) return STAPLE_NONE;
    if (!take(&seq.body, 0x06, &it) || !IS(it.body, "\x2b\x06\x01\x05\x05\x07\x30\x01\x01") || !take(&seq.body, 0x04, &it) || seq.body.n) return STAPLE_NONE;
    if (!take(&it.body, 0x30, &basic) || it.body.n) return STAPLE_NONE;
    if (!take(&basic.body, 0x30, &data) || !take(&basic.body, 0x30, &alg) || !take_bits(&basic.body, &sig) || !parse_sig_alg(alg.body, &how)) return STAPLE_NONE;
    Der d = data.body, speakers = {0};
    if (take(&basic.body, 0xA0, &certs)) {
        if (!take(&certs.body, 0x30, &seq) || certs.body.n) return STAPLE_NONE;
        speakers = seq.body;
    }
    if (basic.body.n) return STAPLE_NONE;
    int version = 0;
    i64 made;
    if (take(&d, 0xA0, &it) && (!take_small(&it.body, &version) || it.body.n || version)) return STAPLE_NONE;
    if (!take(&d, 0xA1, &it) && !take(&d, 0xA2, &it)) return STAPLE_NONE; // who speaks: the signature shows it better
    if (!take_gentime(&d, &made) || !take(&d, 0x30, &list) || !no_critical(&d, 0xA1) || d.n) return STAPLE_NONE;
    Staple said = STAPLE_NONE;
    i64 until = 0;
    for (int i = 0; list.body.n; i++) {
        i64 from, to;
        if (i == MAX_ANSWERS || !take(&list.body, 0x30, &one) || !take(&one.body, 0x30, &id) || !der_next(&one.body, &status) || !take_gentime(&one.body, &from)) return STAPLE_NONE;
        to = from + WITHOUT_END;
        if (take(&one.body, 0xA0, &it) && (!take_gentime(&it.body, &to) || it.body.n)) return STAPLE_NONE;
        if (!no_critical(&one.body, 0xA1) || one.body.n) return STAPLE_NONE;
        if (!names_it(id.body, leaf, issuer) || from > now + SKEW) continue;
        if (status.tag == 0xA1) said = STAPLE_REVOKED; // however old: nobody takes that back
        else if (status.tag == 0x80 && !status.body.n && to >= from && now <= to + SKEW && said != STAPLE_REVOKED) said = STAPLE_GOOD, until = MAX(until, to);
    }
    if (said == STAPLE_NONE) return said;
    // Only now, when it matters, the signature: by the issuer, or by somebody whom the issuer has made its speaker
    bool ok = cert_key_strong(issuer) && check_sig(issuer, how.sig_alg, how.sig_hash, how.pss_salt, data.whole, sig);
    for (int i = 0; !ok && i < MAX_SPEAKERS && take(&speakers, 0x30, &it); i++) {
        Cert c;
        if (!cert_parse(it.whole.p, it.whole.n, &c) || !c.eku_ocsp || c.critical_unknown || !cert_key_strong(&c) || (c.key_usage >= 0 && !(c.key_usage & KU_SIGN))) continue;
        if (made < c.not_before - SKEW || made > c.not_after || !same_name(c.issuer, issuer->subject)) continue;
        ok = check_sig(&c, how.sig_alg, how.sig_hash, how.pss_salt, data.whole, sig) && cert_verify_sig(&c, issuer);
    }
    if (!ok) return STAPLE_NONE;
    if (said == STAPLE_GOOD) *good_until = until;
    return said;
}
static bool check_staple(Check *k, Der staple, i64 *good_until) {
    const Cert *c = &k->pool[0];
    if (!k->issuer) return true; // trusted by name on this very computer: nobody else has a say in it
    Staple s = staple.n ? staple_read(staple, c, k->issuer, k->now, good_until) : STAPLE_NONE;
    if (s == STAPLE_REVOKED)
        return no(k, WHY_REVOKED, tr("The certificate of %.255s has been revoked by the authority \"%.200s\", which had issued it. Someone else may have its key. Fosta connects again when the server has a new one."), k->host, k->issuer->name);
    if (s == STAPLE_NONE && c->must_staple)
        return no(k, WHY_NO_STAPLE, tr("The certificate of %.255s asks for a fresh proof that it was not revoked, and the server did not send one. Its owner has to switch on OCSP stapling, or get a certificate that does not ask for it."), k->host);
    if (s == STAPLE_NONE && staple.n) log_msg("tls: the stapled answer about the certificate of %s cannot be used", k->host);
    return true;
}
static const char *check_whole(const Der *chain, int n, const Der *staple, const char *host, i64 now, int *why, i64 *good_until, Der *path, int *steps) {
    Check k = {.host = host, .now = now, .sigs = MAX_SIGS, .compares = MAX_COMPARE};
    cert_roots();
    k.pool = xcalloc((size_t)CLAMP(n, 1, MAX_POOL), sizeof *k.pool);
    bool ok = n > 0 && cert_parse(chain[0].p, chain[0].n, &k.pool[k.n++]);
    // What else the server sent only matters if it helps: broken ones are passed over
    for (int i = 1; i < MIN(n, MAX_POOL); i++) if (cert_parse(chain[i].p, chain[i].n, &k.pool[k.n])) k.n++;
    if (!ok) no(&k, WHY_BAD, "%s", tr("The certificate is damaged and cannot be read."));
    else ok = check_all(&k) && (!staple || check_staple(&k, *staple, good_until));
    for (int i = 0; ok && steps && i < k.steps; i++) path[(*steps)++] = k.path[i]->whole;
    free(k.pool);
    if (ok) return NULL;
    if (why) *why = k.why;
    memcpy(last_error, k.err, sizeof last_error);
    return last_error;
}
const char *cert_check_why(const Der *chain, int n, const char *host, i64 now, int *why) { return check_whole(chain, n, NULL, host, now, why, NULL, NULL, NULL); }
const char *cert_check_path(const Der *chain, int n, i64 now, int *why, Der path[CERT_PATH], int *steps) { *steps = 0; return check_whole(chain, n, NULL, NULL, now, why, NULL, path, steps); }
const char *cert_check(const Der *chain, int n, const char *host, i64 now) { return cert_check_why(chain, n, host, now, NULL); }
const char *cert_check_stapled(const Der *chain, int n, Der staple, const char *host, i64 now, int *why, i64 *good_until) {
    *good_until = 0;
    return check_whole(chain, n, &staple, host, now, why, good_until, NULL, NULL);
}

// ── Revocation lists (RFC 5280, 5) ──────────────────────────────
bool crl_signed(Der list, const Cert *issuer, Der *tbs) {
    DerItem seq, body, alg, inside, it;
    Der sig, d;
    Cert how = {0};
    if (!take(&list, 0x30, &seq) || list.n || !take(&seq.body, 0x30, &body) || !take(&seq.body, 0x30, &alg) || !take_bits(&seq.body, &sig) || seq.body.n) return false;
    d = body.body;
    take(&d, 0x02, &it);
    if (!take(&d, 0x30, &inside) || !same(alg.whole, inside.whole) || !parse_sig_alg(alg.body, &how)) return false;
    if (issuer->key_usage >= 0 && !(issuer->key_usage & KU_CRL)) return false;
    *tbs = body.whole;
    return cert_key_strong(issuer) && check_sig(issuer, how.sig_alg, how.sig_hash, how.pss_salt, body.whole, sig);
}
static bool take_flag(Der *d, int tag, bool *v) {
    DerItem it;
    if (!take(d, tag, &it)) return true;
    *v = it.body.n == 1 && it.body.p[0] == 0xFF;
    return *v; // DER leaves out what is false
}
static bool take_reasons(Der bits, int *out) { // ReasonFlags, 4.2.1.13. The first, "unused", says nothing
    if (bits.n < 2 || bits.n > 3 || bits.p[0] > 7) return false;
    *out = 0;
    for (int i = 1; i < 9; i++) if ((size_t)(1 + i / 8) < bits.n && bits.p[1 + i / 8] >> (7 - i % 8) & 1) *out |= 1 << i;
    return true;
}
static void put_head(Buf *b, int tag, size_t n) { // of up to 65535 bytes
    buf_ch(b, (char)tag);
    if (n > 255) buf_ch(b, (char)0x82), buf_ch(b, (char)(n >> 8)); else if (n > 127) buf_ch(b, (char)0x81);
    buf_ch(b, (char)n);
}
// A DistributionPointName as GeneralNames: as they stand, or the issuer's name with one part more behind it (nameRelativeToCRLIssuer)
static bool put_names(Der point, Der issuer, Buf *out) {
    DerItem it, seq;
    if (take(&point, 0xA0, &it) && !point.n) { buf_add(out, it.body.p, it.body.n); return valid_general_names(it.body); }
    if (!take(&point, 0xA1, &it) || point.n || !take(&issuer, 0x30, &seq) || issuer.n) return false;
    if (seq.body.n + it.body.n > 60000) return false;
    Buf set = {0}, name = {0};
    put_head(&set, 0x31, it.body.n), buf_add(&set, it.body.p, it.body.n);
    put_head(&name, 0x30, seq.body.n + set.n), buf_add(&name, seq.body.p, seq.body.n), buf_add(&name, set.p, set.n);
    const bool ok = valid_name((Der){(u8 *)name.p, name.n});
    put_head(out, 0xA4, name.n), buf_add(out, name.p, name.n);
    buf_free(&set), buf_free(&name);
    return ok;
}
bool cert_same_name(Der a, Der b) { return same_name(a, b); }
static bool share_a_name(Der a, Der b) {
    DerItem x, y;
    int budget = 1000;
    while (a.n && der_next(&a, &x))
        for (Der d = b; d.n && der_next(&d, &y) && budget-- > 0;)
            if (x.tag == y.tag && (same(x.body, y.body) || (x.tag == 0xA4 && same_name(x.body, y.body)))) return true;
    return false;
}
bool crl_place(Der *places, Der issuer, CrlPlace *out) {
    DerItem point, name = {0}, it;
    while (take(places, 0x30, &point)) {
        out->names.n = 0, out->by = (Der){0}, out->reasons = CRL_ALL;
        const bool named = take(&point.body, 0xA0, &name);
        if (take(&point.body, 0x81, &it) && !take_reasons(it.body, &out->reasons)) continue;
        if (take(&point.body, 0xA2, &it)) { // the names of whoever keeps the list: one of them is his in the directory
            DerItem x;
            bool whole = true;
            for (Der d = it.body; whole && d.n;) if ((whole = der_next(&d, &x)) && !out->by.n && x.tag == 0xA4 && valid_name(x.body)) out->by = x.body;
            if (!whole || !out->by.n) continue;
            if (!named) buf_add(&out->names, it.body.p, it.body.n);
        }
        if (point.body.n || (!named && !out->by.n) || (named && !put_names(name.body, out->by.n ? out->by : issuer, &out->names))) continue;
        if (out->by.n && same_name(out->by, issuer)) out->by = (Der){0}; // the same after all
        return true;
    }
    return false;
}
static bool take_scope(Der v, const CrlWant *want, CrlHead *h) { // IssuingDistributionPoint: which certificates the list is about
    DerItem seq, point, it;
    bool attributes = false;
    h->scope = v;
    if (!take(&v, 0x30, &seq) || v.n) return false;
    if (take(&seq.body, 0xA0, &point)) {
        Buf names = {0};
        const bool ok = put_names(point.body, want->by, &names);
        h->here = ok && share_a_name((Der){(u8 *)names.p, names.n}, want->names);
        buf_free(&names);
        if (!ok) return false;
    }
    if (!take_flag(&seq.body, 0x81, &h->people) || !take_flag(&seq.body, 0x82, &h->authorities)) return false;
    if (take(&seq.body, 0x83, &it) && !take_reasons(it.body, &h->reasons)) return false;
    if (!take_flag(&seq.body, 0x84, &h->indirect) || !take_flag(&seq.body, 0x85, &attributes)) return false;
    return !seq.body.n && !attributes && !(h->people && h->authorities);
}
static bool take_number(Der v, Der *out) { // up to 20 bytes, 5.2.3
    DerItem it;
    if (!take(&v, 0x02, &it) || v.n || !good_int(it.body) || it.body.p[0] >= 128 || it.body.n > 21) return false;
    *out = it.body;
    return true;
}
typedef struct { int reason; Der of; } Entry; // of: whose certificates, from this entry on (certificateIssuer)
// The extensions of the list, or of one entry (e not NULL). False also for one that is critical and not known
static bool crl_extensions(Der d, Entry *e, const CrlWant *want, CrlHead *h) {
    DerItem ext, id, crit, val, it;
    Der seen[MAX_EXT];
    for (int n = 0; d.n; n++) {
        if (n == MAX_EXT || !take(&d, 0x30, &ext) || !take(&ext.body, 0x06, &id)) return false;
        bool critical = false;
        if (take(&ext.body, 0x01, &crit)) {
            if (crit.body.n != 1 || (crit.body.p[0] && crit.body.p[0] != 0xFF)) return false;
            critical = crit.body.p[0];
        }
        if (!take(&ext.body, 0x04, &val) || ext.body.n) return false;
        for (int i = 0; i < n; i++) if (same(seen[i], id.body)) return false;
        seen[n] = id.body;
        const int which = id.body.n == 3 && id.body.p[0] == 0x55 && id.body.p[1] == 0x1D ? id.body.p[2] : 0;
        if (e && which == 21) {
            if (!take(&val.body, 0x0A, &it) || val.body.n || it.body.n != 1 || it.body.p[0] > 10 || it.body.p[0] == 7) return false;
            e->reason = it.body.p[0];
        } else if (e && which == 29) {
            if (!h->indirect || !take(&val.body, 0x30, &it) || val.body.n || !valid_general_names(it.body)) return false;
            e->of = it.body;
        } else if (e && which == 24) {} // the day on which the key was lost
        else if (!e && which == 20) { if (critical || !take_number(val.body, &h->number)) return false; } // 5.2.3: never critical
        else if (!e && which == 27) { if (!take_number(val.body, &h->base)) return false; h->delta = true; }
        else if (!e && which == 28) { if (!take_scope(val.body, want, h)) return false; }
        else if (!e && which == 46) { if (!take(&val.body, 0x30, &it) || val.body.n) return false; h->fresh = it.body; }
        else if (critical && (e || which != 35)) return false; // the key of the issuer
    }
    return true;
}
bool crl_issuer(Der list, Der *name) {
    DerItem seq, body, it;
    if (!take(&list, 0x30, &seq) || !take(&seq.body, 0x30, &body)) return false;
    take(&body.body, 0x02, &it);
    if (!take(&body.body, 0x30, &it)) return false; // how it is signed
    if (!take(&body.body, 0x30, &it) || !valid_name(it.whole)) return false;
    *name = it.whole;
    return true;
}
bool crl_read(Der tbs, const CrlWant *want, CrlHead *h, void (*fn)(Der serial, i64 when, int reason, void *user), void *user) {
    DerItem seq, it, list = {0}, one, serial;
    int version;
    *h = (CrlHead){.here = true, .reasons = CRL_ALL};
    if (!take(&tbs, 0x30, &seq) || tbs.n) return false;
    Der d = seq.body;
    const bool v2 = d.n && d.p[0] == 0x02; // else version 1: openssl writes that when nothing is asked of it. It cannot say more than who is on it
    if ((v2 && (!take_small(&d, &version) || version != 1)) || !take(&d, 0x30, &it)) return false;
    if (!take(&d, 0x30, &it) || !valid_name(it.whole) || !same_name(it.whole, want->by)) return false;
    if (!take_time(&d, &h->from) || !d.n || (d.p[0] != 0x17 && d.p[0] != 0x18) || !take_time(&d, &h->to) || h->to < h->from) return false; // without an end it could be shown to us for ever
    take(&d, 0x30, &list);
    // What the list is about stands behind it, and is needed to read it
    if (v2 && take(&d, 0xA0, &it) && (!take(&it.body, 0x30, &seq) || it.body.n || !crl_extensions(seq.body, NULL, want, h))) return false;
    if (d.n) return false;
    bool ours = same_name(want->by, want->of);
    if (!ours && !h->indirect) return false; // who keeps a list for others has to say so, 6.3.3 (b) (1)
    while (list.body.n) {
        i64 when;
        Entry e = {0};
        if (!take(&list.body, 0x30, &one) || !take(&one.body, 0x02, &serial) || !good_int(serial.body) || serial.body.n > 21 || !take_time(&one.body, &when)) return false;
        if (v2 && take(&one.body, 0x30, &it) && !crl_extensions(it.body, &e, want, h)) return false;
        if (one.body.n) return false;
        if (e.of.n) { // holds for the entries behind it as well, 5.3.3
            ours = false;
            for (Der n = e.of; !ours && n.n && der_next(&n, &it);) ours = it.tag == 0xA4 && same_name(it.body, want->of);
        }
        if (ours) fn(serial.body, when, e.reason, user);
    }
    return true;
}
