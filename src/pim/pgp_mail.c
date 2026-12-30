#include "pim/pgp_mail.h"
#include "pim/pgp_int.h"
#include "mail/parts.h"

static void crlf(Buf *b, const char *p, size_t n) {
    for (size_t i = 0; i < n; i++) {
        if (p[i] == '\n' && (!i || p[i - 1] != '\r')) buf_ch(b, '\r');
        buf_ch(b, p[i]);
    }
}
static void lines_of(const Buf *der, Buf *out) {
    for (size_t at = 0; at < der->n; at += 57) {
        base64_encode(der->p + at, MIN(der->n - at, 57), false, out);
        buf_str(out, "\r\n");
    }
}
static void bury(Buf *b) { if (b->p) wipe(b->p, b->n); buf_free(b); }
// The fields that describe the body go inside with it
static void split(const Buf *msg, Buf *outer, Buf *inner) {
    const char *p = msg->p, *end = p + msg->n;
    Buf *to = outer;
    bool any = false;
    while (p < end) {
        const char *e = memchr(p, '\n', (size_t)(end - p));
        e = e ? e + 1 : end;
        if (*p == '\r' || *p == '\n') { p = e; break; }
        if (*p != ' ' && *p != '\t') {
            to = str_istarts(p, "Content-") ? inner : outer;
            any |= to == inner;
        }
        buf_add(to, p, (size_t)(e - p));
        p = e;
    }
    if (!any) buf_str(inner, "Content-Type: text/plain; charset=utf-8\r\n");
    buf_str(inner, "\r\n");
    buf_add(inner, p, (size_t)(end - p));
}
// The signature knows its hash: it depends on the key
static const char *micalg(CryptKind kind, const Buf *sig) {
    static const char *const pgp[] = {"pgp-sha256", "pgp-sha384", "pgp-sha512"}, *const cms[] = {"sha-256", "sha-384", "sha-512"};
    if (kind == CRYPT_SMIME) { // the first algorithm in it is the digest
        const char *at = memmem(sig->p, sig->n, "\x60\x86\x48\x01\x65\x03\x04\x02", 8);
        return cms[at && at[8] >= 1 && at[8] <= 3 ? at[8] - 1 : 0];
    }
    const char *p = sig->p;
    char name[40];
    Buf raw = {0};
    Pkt k = {0};
    Sig s = {0};
    if (pgp_armor_next(&p, p + sig->n, name, &raw) && pgp_pkt_next(&(Rd){(u8 *)raw.p, (u8 *)raw.p + raw.n, false}, &k)) pgp_sig_parse(k.body, &s);
    pgp_pkt_free(&k);
    buf_free(&raw);
    return pgp[s.hash >= 8 && s.hash <= 10 ? s.hash - 8 : 0];
}
static void boundary(char mark[40], const char *start) {
    u8 r[12];
    char hex[25];
    random_bytes(r, sizeof r);
    for (int i = 0; i < 12; i++) snprintf(hex + 2 * i, 3, "%02x", r[i]);
    snprintf(mark, 40, "%s%s", start, hex);
}
static void signed_parts(CryptKind kind, const Buf *inner, const Buf *sig, Buf *out) {
    char mark[40];
    boundary(mark, "=_sig_");
    const char *type = kind == CRYPT_PGP ? "application/pgp-signature" : "application/pkcs7-signature";
    buf_fmt(out, "Content-Type: multipart/signed; micalg=%s;\r\n protocol=\"%s\";\r\n boundary=\"%s\"\r\n\r\n--%s\r\n", micalg(kind, sig), type, mark, mark);
    buf_add(out, inner->p, inner->n);
    buf_fmt(out, "\r\n--%s\r\nContent-Type: %s; name=\"%s\"\r\n", mark, type, kind == CRYPT_PGP ? "signature.asc" : "smime.p7s");
    if (kind == CRYPT_PGP) { buf_str(out, "Content-Description: OpenPGP digital signature\r\n\r\n"); crlf(out, sig->p, sig->n); }
    else { buf_str(out, "Content-Transfer-Encoding: base64\r\nContent-Disposition: attachment; filename=\"smime.p7s\"\r\n\r\n"); lines_of(sig, out); }
    buf_fmt(out, "\r\n--%s--\r\n", mark);
}
bool pgp_crypt_ready(CryptKind kind, const char *const *to, char missing[256]) {
    missing[0] = 0;
    for (int i = 0; to && to[i]; i++) {
        KeyInfo k;
        if (kind == CRYPT_PGP ? pgp_find(to[i], &k) && k.encrypts : smime_has(to[i], false)) continue;
        snprintf(missing, 256, "%s", to[i]);
        return false;
    }
    return to && to[0];
}
typedef Vec(const char *) Names;
static void field_drop(Buf *headers, const char *field) { // with the lines that go on with it
    Buf kept = {0};
    bool gone = false;
    size_t n = strlen(field);
    buf_add(&kept, "", 0);
    for (const char *p = headers->p, *end = p + headers->n, *e; p < end; p = e) {
        e = memchr(p, '\n', (size_t)(end - p));
        e = e ? e + 1 : end;
        if (*p != ' ' && *p != '\t') gone = (size_t)(e - p) > n && !strncasecmp(p, field, n) && p[n + strspn(p + n, " \t")] == ':';
        if (!gone) buf_add(&kept, p, (size_t)(e - p));
    }
    buf_free(headers);
    *headers = kept;
}
static bool in_field(const char *headers, const char *field, const char *email) {
    Addrs a = {0};
    bool found = false;
    pgp_field_addresses(headers, field, &a);
    for (int i = 0; i < a.n; i++) { found |= str_ieq(a.v[i].email, email); free(a.v[i].email); }
    vec_free(&a);
    return found;
}
typedef enum { BCC_HIDE, BCC_ALONE, BCC_GONE } Bcc; // hidden among the others; there are no others: nobody to hide from; and without the field
static bool crypt_mail(CryptKind kind, const char *msg, size_t n, const char *from, const char *const *to, bool sign, bool encrypt,
                const char *pass, Bcc bcc, Buf *out, char err[CRYPT_ERR]) {
    Buf whole = {0}, outer = {0}, inner = {0}, sig = {0}, sealed = {0};
    err[0] = 0;
    if (!sign && !encrypt) { buf_add(out, msg, n); return true; }
    crlf(&whole, msg, n);
    if (!whole.p) buf_add(&whole, "", 0);
    split(&whole, &outer, &inner);
    if (bcc == BCC_GONE) field_drop(&outer, "Bcc");
    // Others can see for which keys a letter was encrypted, so whoever is only in Bcc must be hidden
    Names all = {0}, hidden = {0};
    for (int i = 0; to && to[i]; i++) {
        bool secret = bcc == BCC_HIDE && in_field(outer.p, "Bcc", to[i]) && !in_field(outer.p, "To", to[i]) && !in_field(outer.p, "Cc", to[i]) && !str_ieq(to[i], from);
        if (secret) vec_push(&hidden, to[i]); else vec_push(&all, to[i]);
    }
    bool someone = all.n || hidden.n, ok = true;
    vec_push(&all, from);
    vec_push(&all, NULL);
    if (encrypt && kind == CRYPT_SMIME && hidden.n) {
        CRYPT_SAY(err, tr("With S/MIME everybody could see that the letter also goes to %.120s. Send the Bcc copies as letters of their own."), hidden.v[0]);
        ok = false;
    }
    vec_push(&hidden, NULL);
    char *there = mime_header(outer.p, "Autocrypt", false);
    Buf key = {0};
    if (!there && pgp_autocrypt_header(from, &key)) buf_fmt(&outer, "Autocrypt: %s\r\n", key.p);
    free(there);
    buf_free(&key);
    if (encrypt && !someone) { CRYPT_SAY(err, tr("There is nobody to encrypt this for.")); ok = false; }
    if (ok && kind == CRYPT_PGP && encrypt) pgp_gossip_put(outer.p, &inner);
    if (ok && kind == CRYPT_PGP && encrypt) ok = pgp_encrypt_to(inner.p, inner.n, all.v, hidden.v, sign ? from : NULL, pass, &sealed, err); // both in one
    else if (ok) {
        if (sign) {
            ok = kind == CRYPT_PGP ? pgp_sign(inner.p, inner.n, from, pass, &sig, err) : smime_sign(inner.p, inner.n, from, &sig, err);
            if (ok) {
                Buf both = {0};
                signed_parts(kind, &inner, &sig, &both);
                bury(&inner);
                inner = both;
            }
        }
        if (ok && encrypt) ok = smime_encrypt(inner.p, inner.n, all.v, &sealed, err);
    }
    if (ok) {
        buf_add(out, outer.p, outer.n);
        if (!encrypt) buf_add(out, inner.p, inner.n);
        else if (kind == CRYPT_SMIME) {
            // authEnveloped-data when it says so inside
            bool code = sealed.n > 40 && memmem(sealed.p, 40, "\x2a\x86\x48\x86\xf7\x0d\x01\x09\x10\x01\x17", 11);
            buf_fmt(out, "Content-Type: application/pkcs7-mime; smime-type=%s; name=\"smime.p7m\"\r\nContent-Transfer-Encoding: base64\r\n"
                         "Content-Disposition: attachment; filename=\"smime.p7m\"\r\n\r\n", code ? "authEnveloped-data" : "enveloped-data");
            lines_of(&sealed, out);
        } else {
            char mark[40];
            boundary(mark, "=_enc_");
            buf_fmt(out, "Content-Type: multipart/encrypted; protocol=\"application/pgp-encrypted\";\r\n boundary=\"%s\"\r\n\r\n--%s\r\n"
                         "Content-Type: application/pgp-encrypted\r\n\r\nVersion: 1\r\n\r\n--%s\r\nContent-Type: application/octet-stream; name=\"encrypted.asc\"\r\n"
                         "Content-Disposition: inline; filename=\"encrypted.asc\"\r\n\r\n", mark, mark, mark);
            crlf(out, sealed.p, sealed.n);
            buf_fmt(out, "\r\n--%s--\r\n", mark);
        }
    }
    vec_free(&all);
    vec_free(&hidden);
    bury(&whole); bury(&inner); buf_free(&outer); buf_free(&sig); buf_free(&sealed);
    return ok;
}
bool pgp_crypt_mail(CryptKind kind, const char *msg, size_t n, const char *from, const char *const *to, bool sign, bool encrypt,
                const char *pass, Buf *out, char err[CRYPT_ERR]) {
    return crypt_mail(kind, msg, n, from, to, sign, encrypt, pass, BCC_HIDE, out, err);
}
bool pgp_crypt_letters(CryptKind kind, const char *msg, size_t n, const char *from, const char *const *to, bool sign, bool encrypt,
                const char *pass, Buf *out, char err[CRYPT_ERR]) {
    enum { MOST = 400 << 20 }; // all of them together: they lie in memory at once
    const char *end = memmem(msg, n, "\r\n\r\n", 4), *other = memmem(msg, n, "\n\n", 2);
    if (!end || (other && other < end)) end = other;
    char *head = xstrndup(msg, end ? (size_t)(end - msg) + 1 : n);
    Names open = {0}, hidden = {0};
    for (int i = 0; to && to[i]; i++) {
        bool twice = false, secret = in_field(head, "Bcc", to[i]) && !in_field(head, "To", to[i]) && !in_field(head, "Cc", to[i]) && !str_ieq(to[i], from);
        for (int k = 0; k < open.n; k++) twice |= str_ieq(open.v[k], to[i]);
        for (int k = 0; k < hidden.n; k++) twice |= str_ieq(hidden.v[k], to[i]);
        if (twice) continue;
        if (secret) vec_push(&hidden, to[i]); else vec_push(&open, to[i]);
    }
    free(head);
    bool alone = !open.n && hidden.n, ok;
    if (alone) { vec_push(&open, hidden.v[0]); vec_del(&hidden, 0); }
    if (!encrypt || !hidden.n) {
        ok = crypt_mail(kind, msg, n, from, to, sign, encrypt, pass, BCC_ALONE, out, err);
        vec_free(&open), vec_free(&hidden);
        return ok;
    }
    vec_push(&open, NULL);
    Buf one = {0};
    ok = crypt_mail(kind, msg, n, from, open.v, sign, true, pass, BCC_ALONE, &one, err);
    if (ok && one.n * (size_t)(hidden.n + 1) > MOST) { CRYPT_SAY(err, tr("Everybody in Bcc gets an encrypted copy of their own, and these are too large together. Send links instead of the files, or write to fewer people.")); ok = false; }
    if (ok) part_put(out, open.v, open.n - 1, false, one.p, one.n);
    for (int i = 0; ok && i < hidden.n; i++) {
        one.n = 0;
        ok = crypt_mail(kind, msg, n, from, (const char *const[]){hidden.v[i], NULL}, sign, true, pass, BCC_GONE, &one, err);
        if (ok) part_put(out, &hidden.v[i], 1, false, one.p, one.n);
    }
    if (!ok) buf_free(out);
    buf_free(&one);
    vec_free(&open), vec_free(&hidden);
    return ok;
}
