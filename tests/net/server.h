// A TLS 1.3 server for tests, written apart from src/net/tls.c so that the two
// check each other. It can get anything wrong on request.
#pragma once
#include "net/tls.h"
#include "pki.h"
#include <arpa/inet.h>
#include <pthread.h>
#include <sys/socket.h>

typedef enum {
    B_NONE,
    // ServerHello
    B_SESSION, B_SUITE, B_COMPRESSION, B_OLD, B_DOWNGRADE, B_VERSION, B_OLD_NUMBER, B_EXT_TWICE, B_EXT_UNKNOWN, B_NO_SHARE, B_GROUP, B_ZERO_POINT, B_OFF_CURVE,
    B_HELLO_SHORT, B_HELLO_LONG, B_PSK_UNASKED, B_PSK_INDEX, B_HELLO_JOINED, B_HELLO_COOKIE,
    // HelloRetryRequest
    B_RETRY_TWICE, B_RETRY_SAME, B_RETRY_NOTHING, B_RETRY_SUITE, B_RETRY_GROUP,
    // The encrypted messages
    B_ALPN, B_EE_NAME, B_EE_UNKNOWN, B_EE_SHARE, B_EE_SKIPPED, B_CERT_EMPTY, B_CERT_CONTEXT, B_CERT_SKIPPED, B_CERT_GARBAGE, B_CERT_EXT, B_VERIFY_BAD, B_VERIFY_PKCS1, B_VERIFY_OTHER_KEY,
    B_VERIFY_CLIENT, B_VERIFY_SKIPPED, B_FINISHED_BAD, B_FINISHED_SHORT, B_FINISHED_JOINED, B_CERT_TWICE, B_REQUEST_BARE,
    B_STAPLE_KIND, B_STAPLE_EMPTY, B_STAPLE_LONG, B_STAPLE_TWICE, B_STAPLE_EARLY,
    // Records
    B_ALTERED, B_TINY, B_OVERSIZE, B_OVERSIZE_INSIDE, B_ZEROS, B_TYPE, B_UNENCRYPTED, B_EMPTY, B_INTERRUPTED, B_CCS_BAD, B_HUGE_MESSAGE,
    // The connection
    B_CLOSE_EARLY, B_CLOSE_MIDDLE, B_NOTIFY_EARLY, B_TEXT, B_ALERT_VERSION, B_ALERT_HANDSHAKE, B_ALERT_NAME, B_SILENT,
    // After the handshake
    B_CUT, B_CUT_RECORD, B_DATA_ALTERED, B_REPLAY, B_UPDATE_BAD, B_UPDATE_FLOOD, B_UPDATE_JOINED, B_LATE_REQUEST, B_LATE_CCS, B_LATE_HELLO, B_TICKET_BAD, B_EMPTY_FLOOD, B_LATE_PLAIN,
    // Data before Finished, and no Finished at all
    B_DATA_EARLY, B_FINISHED_SKIPPED,
} Bug;

typedef struct Server {
    // What to do
    Bug bug;
    int suite, group, retry_group, conns; // 0: the usual
    bool retry_cookie, request_cert, refuse_tickets, dribble, pad, forget_notify;
    bool odd; // every record but the first of a connection says version 9.9, which means nothing
    int records; // sent on this connection
    int update; // so many times in a row it asks for new keys, before each answer
    int tickets;
    const Key *key, *other_key;
    const Buf *chain[4], *staple[4]; // staple: what it has been told about each of them (OCSP)
    void (*serve)(struct Server *s); // instead of echoing
    void *user;
    // What came of it
    int port, listener, alert, fd;
    bool done, resumed, client_ok, saw_psk, saw_alpn, saw_early, saw_status;
    int updates; // how many times the client took new keys
    char sni[128];
    // Inside
    pthread_t thread;
    Hash hash;
    int kind;
    u8 rx_secret[48], tx_secret[48], c_ap[48], res[48];
    struct SrvKeys { u8 key[32], iv[12]; Aes aes; u64 seq; bool on; } rx, tx;
    u8 psk[48];
    u32 ticket_age;    // in milliseconds, as the client says
    int psk_suite;
    bool have_psk;
    Buf in; // handshake bytes
    u8 data[17000];
    size_t data_n;
} Server;

// ── Key schedule ────────────────────────────────────────────────
static size_t srv_hl(const Server *s) { return (size_t)s->kind / 8; }
static void srv_expand(const Server *s, const u8 *secret, const char *label, const void *ctx, size_t cn, u8 *out, size_t n) {
    Buf b = {0};
    buf_ch(&b, (char)(n >> 8));
    buf_ch(&b, (char)n);
    buf_ch(&b, (char)(strlen(label) + 6));
    buf_fmt(&b, "tls13 %s", label);
    buf_ch(&b, (char)cn);
    buf_add(&b, ctx, cn);
    hkdf_expand(s->kind, secret, b.p, b.n, out, n);
    buf_free(&b);
}
static void srv_derive(const Server *s, const u8 *secret, const char *label, const Hash *h, u8 *out) {
    u8 d[64];
    Hash c;
    if (h) c = *h;
    else hash_init(&c, s->kind);
    hash_end(&c, d);
    srv_expand(s, secret, label, d, srv_hl(s), out, srv_hl(s));
}
static void srv_mac(const Server *s, const u8 *secret, const Hash *h, u8 *out) {
    u8 key[64], d[64];
    Hash c = *h;
    srv_expand(s, secret, "finished", "", 0, key, srv_hl(s));
    hash_end(&c, d);
    hmac(s->kind, key, srv_hl(s), d, srv_hl(s), out);
}
static void srv_keys(const Server *s, struct SrvKeys *k, const u8 *secret) {
    size_t n = s->suite == 0x1301 ? 16 : 32;
    srv_expand(s, secret, "key", "", 0, k->key, n);
    srv_expand(s, secret, "iv", "", 0, k->iv, 12);
    aes_init(&k->aes, k->key, (int)n * 8);
    k->seq = 0;
    k->on = true;
}
static void srv_nonce(struct SrvKeys *k, u8 *n) {
    memcpy(n, k->iv, 12);
    for (int i = 0; i < 8; i++) n[4 + i] ^= (u8)(k->seq >> (56 - 8 * i));
    k->seq++;
}

// ── Records ─────────────────────────────────────────────────────
static bool srv_raw(Server *s, const void *p, size_t n) {
    for (const char *c = p; n;) {
        ssize_t r = send(s->fd, c, n, MSG_NOSIGNAL);
        if (r <= 0) return false;
        c += r;
        n -= (size_t)r;
    }
    return true;
}
static bool srv_record(Server *s, int type, const void *p, size_t n, size_t zeros) {
    Buf b = {0}, in = {0};
    const u8 v = s->records++ && s->odd ? 9 : 3;
    if (!s->tx.on) {
        buf_add(&b, (u8[]){(u8)type, v, v, (u8)(n >> 8), (u8)n}, 5);
        buf_add(&b, p, n);
    } else {
        u8 nonce[12], tag[16];
        buf_add(&in, p, n);
        buf_ch(&in, (char)type);
        while (zeros--) buf_ch(&in, 0);
        u8 h[5] = {23, v, v, (u8)((in.n + 16) >> 8), (u8)(in.n + 16)};
        u8 *out = xmalloc(in.n);
        srv_nonce(&s->tx, nonce);
        if (s->suite == 0x1303) chapoly_seal(s->tx.key, nonce, h, 5, (u8 *)in.p, in.n, out, tag);
        else aes_gcm_seal(&s->tx.aes, nonce, h, 5, (u8 *)in.p, in.n, out, tag);
        buf_add(&b, h, 5);
        buf_add(&b, out, in.n);
        buf_add(&b, tag, 16);
        free(out);
    }
    bool ok = srv_raw(s, b.p, b.n);
    buf_free(&b);
    buf_free(&in);
    return ok;
}
static bool srv_hs_bytes(Server *s, const Buf *m) {
    if (!s->dribble) return srv_record(s, 22, m->p, m->n, s->pad ? 100 : 0);
    for (size_t i = 0; i < m->n; i += 7) if (!srv_record(s, 22, m->p + i, MIN(m->n - i, (size_t)7), i % 3)) return false;
    return true;
}
static bool srv_all(Server *s, u8 *p, size_t n) {
    for (size_t at = 0; at < n;) {
        ssize_t r = recv(s->fd, p + at, n - at, 0);
        if (r <= 0) return false;
        at += (size_t)r;
    }
    return true;
}
static int srv_next(Server *s) { // reads a record into data; its type, or -1
    static _Thread_local u8 b[17000];
    u8 h[5];
    if (!srv_all(s, h, 5)) return -1;
    size_t n = (size_t)h[3] << 8 | h[4];
    if (n > sizeof b || !srv_all(s, b, n)) return -1;
    if (h[0] == 20) return srv_next(s);
    int type = h[0];
    if (s->rx.on && type == 23) {
        u8 nonce[12];
        srv_nonce(&s->rx, nonce);
        bool ok = s->suite == 0x1303 ? chapoly_open(s->rx.key, nonce, h, 5, b, n - 16, b + n - 16, s->data)
                                     : aes_gcm_open(&s->rx.aes, nonce, h, 5, b, n - 16, b + n - 16, s->data);
        if (!ok) { s->alert = -2; return -1; }
        n -= 16;
        while (n && !s->data[n - 1]) n--;
        type = s->data[--n];
    } else memcpy(s->data, b, n);
    s->data_n = n;
    if (type == 21) { s->alert = s->data[1]; return -1; }
    return type;
}
static bool srv_message(Server *s, Buf *m) { // one handshake message, header included
    for (;;) {
        if (s->in.n >= 4) {
            const u8 *p = (u8 *)s->in.p;
            size_t n = 4 + ((size_t)p[1] << 16 | (size_t)p[2] << 8 | p[3]);
            if (s->in.n >= n) {
                m->n = 0;
                buf_add(m, p, n);
                buf_drop(&s->in, n);
                return true;
            }
        }
        if (srv_next(s) != 22) return false;
        buf_add(&s->in, s->data, s->data_n);
    }
}

// ── Messages ────────────────────────────────────────────────────
static void w(Buf *b, u32 v, int n) { while (n--) buf_ch(b, (char)(v >> (8 * n))); }
static size_t wo(Buf *b, int n) { w(b, 0, n); return b->n; }
static void wc(Buf *b, size_t at, int n) { for (int i = 0; i < n; i++) b->p[at - 1 - (size_t)i] = (char)((b->n - at) >> (8 * i)); }
static size_t msg_open(Buf *b, int type) { b->n = 0; w(b, (u32)type, 1); return wo(b, 3); }

typedef struct { const u8 *session, *shares, *psk; size_t shares_n, psk_n, binders_at; } Hello;
static bool srv_parse(Server *s, const Buf *m, Hello *h) {
    const u8 *p = (u8 *)m->p, *end = p + m->n;
    *h = (Hello){.session = p + 4 + 2 + 32 + 1};
    if (p[0] != 1 || h->session[-1] != 32) return false;
    p = h->session + 32;
    p += 2 + (p[0] << 8 | p[1]);
    p += 1 + p[0] + 2;
    s->saw_psk = s->saw_alpn = s->saw_early = s->saw_status = false;
    *s->sni = 0;
    while (p + 4 <= end) {
        int type = p[0] << 8 | p[1];
        size_t n = (size_t)p[2] << 8 | p[3];
        p += 4;
        if (type == 0) snprintf(s->sni, sizeof s->sni, "%.*s", (int)n - 5, p + 5);
        if (type == 16) s->saw_alpn = n == 11 && !memcmp(p + 3, "http/1.1", 8);
        if (type == 42) s->saw_early = true;
        if (type == 5) s->saw_status = n == 5 && !memcmp(p, "\1\0\0\0\0", 5); // for any speaker, nothing special asked
        if (type == 51) { h->shares = p + 2; h->shares_n = n - 2; }
        if (type == 41) { h->psk = p; h->psk_n = n; s->saw_psk = true; if (p + n != end) return false; }
        p += n;
    }
    return p == end;
}
static const u8 *srv_share(const Hello *h, int group, size_t *n) {
    for (size_t i = 0; i + 4 <= h->shares_n;) {
        const u8 *p = h->shares + i;
        *n = (size_t)p[2] << 8 | p[3];
        if ((p[0] << 8 | p[1]) == group) return p + 4;
        i += 4 + *n;
    }
    return NULL;
}
static void srv_hello(Server *s, Buf *b, const Hello *h, const u8 *random, int group, const u8 *share, size_t sn, bool retry) {
    size_t m = msg_open(b, 2);
    Bug g = s->bug;
    w(b, g == B_OLD_NUMBER ? 0x1234 : 0x0303, 2);
    buf_add(b, random, 32);
    if (g == B_DOWNGRADE) memcpy(b->p + b->n - 8, "DOWNGRD\1", 8);
    w(b, 32, 1);
    buf_add(b, h->session, 32);
    if (g == B_SESSION) b->p[b->n - 1] ^= 1;
    w(b, g == B_SUITE ? 0x1304 : g == B_RETRY_SUITE && !retry ? 0x1301u + (s->suite == 0x1301) : (u32)s->suite, 2);
    w(b, g == B_COMPRESSION, 1);
    size_t ex = wo(b, 2);
    if (g != B_OLD && g != B_DOWNGRADE) { w(b, 43, 2); w(b, 2, 2); w(b, g == B_VERSION ? 0x0303 : 0x0304, 2); }
    if (g == B_EXT_TWICE) { w(b, 51, 2); w(b, 0, 2); }
    if (g == B_EXT_UNKNOWN) { w(b, 0xABCD, 2); w(b, 0, 2); }
    if (g == B_HELLO_COOKIE) { w(b, 44, 2); w(b, 3, 2); w(b, 1, 2); w(b, 7, 1); }
    if (retry) {
        if (group) { w(b, 51, 2); w(b, 2, 2); w(b, (u32)group, 2); }
        if (s->retry_cookie) { w(b, 44, 2); w(b, 6, 2); w(b, 4, 2); w(b, 0xC00C1E55, 4); }
    } else if (g != B_NO_SHARE) {
        w(b, 51, 2);
        w(b, (u32)sn + 4, 2);
        w(b, g == B_GROUP ? 0x19 : (u32)group, 2);
        w(b, (u32)sn, 2);
        buf_add(b, share, sn);
        if (g == B_ZERO_POINT) memset(b->p + b->n - sn, 0, sn);
        if (g == B_OFF_CURVE) b->p[b->n - 1] ^= 1;
    }
    if (s->resumed || g == B_PSK_UNASKED || g == B_PSK_INDEX) { w(b, 41, 2); w(b, 2, 2); w(b, g == B_PSK_INDEX, 2); }
    wc(b, ex, 2);
    if (g == B_HELLO_LONG) w(b, 0, 1);
    if (g == B_HELLO_SHORT) b->n--;
    wc(b, m, 3);
}
static void srv_roll(Server *s, struct SrvKeys *k, u8 *secret) {
    u8 n[48];
    srv_expand(s, secret, "traffic upd", "", 0, n, srv_hl(s));
    memcpy(secret, n, 48);
    srv_keys(s, k, secret);
}
static void srv_send(Server *s, Buf *b) { hash_add(&s->hash, b->p, b->n); srv_hs_bytes(s, b); }

static const u8 SRV_RETRY[32] = {0xCF, 0x21, 0xAD, 0x74, 0xE5, 0x9A, 0x61, 0x11, 0xBE, 0x1D, 0x8C, 0x02, 0x1E, 0x65, 0xB8, 0x91,
                                 0xC2, 0xA2, 0x11, 0x16, 0x7A, 0xBB, 0x8C, 0x5E, 0x07, 0x9E, 0x09, 0xE2, 0xC8, 0xA8, 0x33, 0x9C};
static bool srv_psk_ok(Server *s, const Buf *ch, const Hello *h, const Hash *before) { // our one ticket, with a binder that checks
    if (!h->psk || !s->have_psk || s->refuse_tickets || s->psk_suite != s->suite) return false;
    size_t ids = (size_t)h->psk[0] << 8 | h->psk[1];
    if (ids != 2 + 6 + 4 || memcmp(h->psk + 4, "ticket", 6)) return false;
    const u8 *age = h->psk + 4 + 6, *binder = h->psk + 2 + ids + 3;
    s->ticket_age = ((u32)age[0] << 24 | (u32)age[1] << 16 | (u32)age[2] << 8 | age[3]) - 0x11223344;
    u8 zero[48] = {0}, early[48], key[48], want[48];
    Hash t = *before;
    hash_add(&t, ch->p, (size_t)(h->psk + 2 + ids - (u8 *)ch->p));
    hkdf_extract(s->kind, zero, srv_hl(s), s->psk, srv_hl(s), early);
    srv_derive(s, early, "res binder", NULL, key);
    srv_mac(s, key, &t, want);
    CHECK(binder[-1] == srv_hl(s) && !memcmp(want, binder, srv_hl(s)), "binder");
    return true;
}
static bool srv_handshake(Server *s) {
    Buf m = {0}, b = {0};
    Hello h;
    u8 random[32], priv[48], pub[97], dhe[48], zero[48] = {0}, early[48], salt[48], hs[48], master[48], mac[48], c_hs[48], s_hs[48];
    Bug g = s->bug;
    bool ok = false;
    s->kind = s->suite == 0x1302 ? 384 : 256;
    if (g == B_TEXT) { srv_raw(s, "HTTP/1.1 400 Bad\r\n\r\n", 20); goto out; }
    if (g == B_SILENT) { srv_all(s, priv, 1); usleep(800000); goto out; }
    if (!srv_message(s, &m) || !srv_parse(s, &m, &h)) goto out;
    if (g == B_CLOSE_EARLY) { ok = true; goto out; }
    if (g == B_ALERT_VERSION) { srv_record(s, 21, "\2\106", 2, 0); goto out; }
    if (g == B_ALERT_HANDSHAKE) { srv_record(s, 21, "\2\50", 2, 0); goto out; }
    if (g == B_ALERT_NAME) { srv_record(s, 21, "\2\160", 2, 0); goto out; }
    hash_init(&s->hash, s->kind);
    int group = s->group ? s->group : 0x1D;
    bool retry = s->retry_cookie || s->retry_group || (g >= B_RETRY_TWICE && g <= B_RETRY_GROUP);
    if (retry) {
        if (s->retry_group) group = s->retry_group;
        for (int i = 0; i < 1 + (g == B_RETRY_TWICE); i++) {
            Buf hash = {0};
            u8 d[64];
            hash_add(&s->hash, m.p, m.n);
            hash_end(&s->hash, d);
            w(&hash, 254, 1);
            w(&hash, (u32)srv_hl(s), 3);
            buf_add(&hash, d, srv_hl(s));
            hash_init(&s->hash, s->kind);
            hash_add(&s->hash, hash.p, hash.n);
            buf_free(&hash);
            srv_hello(s, &b, &h, SRV_RETRY, g == B_RETRY_SAME ? 0x1D : g == B_RETRY_GROUP ? 0x1E : g == B_RETRY_TWICE ? 0x18 : s->retry_group, NULL, 0, true);
            srv_send(s, &b);
            if (g == B_RETRY_TWICE && !i) { srv_message(s, &m); if (!srv_parse(s, &m, &h)) goto out; }
        }
        srv_record(s, 20, "\1", 1, 0);
        if (!srv_message(s, &m) || !srv_parse(s, &m, &h)) goto out;
        if (s->retry_cookie) CHECK(memmem(m.p, m.n, "\0\x2c\0\6\0\4\xC0\x0C\x1E\x55", 10), "cookie");
    }
    s->resumed = srv_psk_ok(s, &m, &h, &s->hash);
    size_t tn, pn = group == 0x1D ? 32 : group == 0x17 ? 65 : 97, dn = group == 0x18 ? 48 : 32;
    const u8 *theirs = srv_share(&h, group, &tn);
    CHECK(theirs && tn == pn, "key share for %x", group);
    if (!theirs) goto out;
    random_bytes(random, 32);
    if (group == 0x1D) { random_bytes(priv, 32); x25519_base(pub, priv); x25519(dhe, priv, theirs); }
    else {
        Curve c = group == 0x17 ? EC_P256 : EC_P384;
        do random_bytes(priv, dn); while (!ec_public(c, pub, priv));
        CHECK(ecdh(c, dhe, priv, theirs, tn));
    }
    hash_add(&s->hash, m.p, m.n);
    srv_hello(s, &b, &h, random, group, pub, pn, false);
    hash_add(&s->hash, b.p, b.n);
    if (g == B_HELLO_JOINED) buf_add(&b, "\x08\0\0\2\0\0", 6);
    if (g == B_EMPTY) srv_record(s, 22, "", 0, 0);
    if (g == B_INTERRUPTED) { srv_record(s, 22, b.p, 10, 0); srv_record(s, 20, "\1", 1, 0); buf_drop(&b, 10); }
    if (g == B_HUGE_MESSAGE) { b.n = 0; buf_add(&b, "\2\xFF\xFF\xFF", 4); }
    if (g == B_CLOSE_MIDDLE) { srv_record(s, 22, b.p, 10, 0); ok = true; goto out; }
    srv_hs_bytes(s, &b);
    srv_record(s, 20, g == B_CCS_BAD ? "\2" : "\1", 1, 0);

    hkdf_extract(s->kind, zero, srv_hl(s), s->resumed ? s->psk : zero, srv_hl(s), early);
    srv_derive(s, early, "derived", NULL, salt);
    hkdf_extract(s->kind, salt, srv_hl(s), dhe, dn, hs);
    srv_derive(s, hs, "c hs traffic", &s->hash, c_hs);
    srv_derive(s, hs, "s hs traffic", &s->hash, s_hs);
    if (g != B_UNENCRYPTED) srv_keys(s, &s->tx, s_hs);
    srv_keys(s, &s->rx, c_hs);
    if (g == B_NOTIFY_EARLY) { srv_record(s, 21, "\1\0", 2, 0); goto drain; }
    if (g == B_ALTERED) { srv_raw(s, "\x17\3\3\0\x20" "0123456789abcdef0123456789abcdef", 37); goto drain; }
    if (g == B_TINY) { srv_raw(s, "\x17\3\3\0\x0f" "0123456789abcde", 20); goto drain; }
    if (g == B_OVERSIZE) { srv_raw(s, "\x17\3\3\x41\x01", 5); goto drain; }
    if (g == B_OVERSIZE_INSIDE) { srv_record(s, 22, zero, 1, 16384); goto drain; }
    if (g == B_ZEROS) { srv_record(s, 0, "", 0, 5); goto drain; }
    if (g == B_TYPE) { srv_record(s, 24, "x", 1, 0); goto drain; }

    size_t mo = msg_open(&b, 8), ex = wo(&b, 2);
    if (s->saw_alpn) { w(&b, 16, 2); size_t e = wo(&b, 2), l = wo(&b, 2); w(&b, 8, 1); buf_str(&b, g == B_ALPN ? "http/0.9" : "http/1.1"); wc(&b, l, 2); wc(&b, e, 2); }
    if (g == B_EE_NAME) { w(&b, 0, 2); w(&b, 0, 2); }
    if (g == B_EE_UNKNOWN) { w(&b, 0x1234, 2); w(&b, 0, 2); }
    if (g == B_STAPLE_EARLY) { w(&b, 5, 2); w(&b, 0, 2); }
    if (g == B_EE_SHARE) { w(&b, 51, 2); w(&b, 2, 2); w(&b, 0x1D, 2); }
    wc(&b, ex, 2);
    wc(&b, mo, 3);
    if (g != B_EE_SKIPPED) srv_send(s, &b);
    if (!s->resumed) {
        if (s->request_cert || g == B_REQUEST_BARE) {
            mo = msg_open(&b, 13);
            w(&b, 0, 1);
            ex = wo(&b, 2);
            if (g != B_REQUEST_BARE) { w(&b, 13, 2); w(&b, 4, 2); w(&b, 2, 2); w(&b, 0x0403, 2); }
            wc(&b, ex, 2);
            wc(&b, mo, 3);
            srv_send(s, &b);
        }
        mo = msg_open(&b, 11);
        w(&b, g == B_CERT_CONTEXT, 1);
        if (g == B_CERT_CONTEXT) w(&b, 1, 1);
        size_t list = wo(&b, 3);
        for (int i = 0; i < 4 && s->chain[i] && g != B_CERT_EMPTY; i++) {
            w(&b, (u32)s->chain[i]->n, 3);
            buf_add(&b, s->chain[i]->p, s->chain[i]->n);
            if (g == B_CERT_GARBAGE) b.p[b.n - s->chain[i]->n + 5] ^= 0x55;
            if (g == B_CERT_EXT) { w(&b, 4, 2); w(&b, 18, 2); w(&b, 0, 2); } // a list of logs, which nobody asked for
            else {
                size_t xs = wo(&b, 2);
                for (int k = 0; s->staple[i] && k < 1 + (g == B_STAPLE_TWICE); k++) {
                    w(&b, 5, 2);
                    size_t x = wo(&b, 2);
                    w(&b, g == B_STAPLE_KIND ? 2 : 1, 1);
                    size_t l = wo(&b, 3);
                    if (g != B_STAPLE_EMPTY) buf_add(&b, s->staple[i]->p, s->staple[i]->n);
                    wc(&b, l, 3);
                    if (g == B_STAPLE_LONG) w(&b, 0, 1);
                    wc(&b, x, 2);
                }
                wc(&b, xs, 2);
            }
        }
        wc(&b, list, 3);
        wc(&b, mo, 3);
        if (g != B_CERT_SKIPPED) srv_send(s, &b);
        if (g == B_CERT_TWICE) srv_send(s, &b);

        u8 tosign[64 + 34 + 64];
        Hash t = s->hash;
        Buf sig = {0};
        memset(tosign, 32, 64);
        memcpy(tosign + 64, g == B_VERIFY_CLIENT ? "TLS 1.3, client CertificateVerify" : "TLS 1.3, server CertificateVerify", 34);
        hash_end(&t, tosign + 98);
        key_sign(g == B_VERIFY_OTHER_KEY ? s->other_key : s->key, tosign, 98 + srv_hl(s), &sig);
        if (g == B_VERIFY_BAD) sig.p[sig.n - 1] ^= 1;
        mo = msg_open(&b, 15);
        w(&b, g == B_VERIFY_PKCS1 ? 0x0401 : s->key->type == PK_ED25519 ? 0x0807 : s->key->type == PK_P256 ? 0x0403 : 0x0503, 2);
        w(&b, (u32)sig.n, 2);
        buf_add(&b, sig.p, sig.n);
        wc(&b, mo, 3);
        buf_free(&sig);
        if (g != B_VERIFY_SKIPPED) srv_send(s, &b);
    }
    if (g == B_DATA_EARLY) { srv_record(s, 23, "evil", 4, 0); goto drain; }
    if (g == B_FINISHED_SKIPPED) { srv_record(s, 22, "\x18\0\0\1\0", 5, 0); goto drain; }
    srv_mac(s, s_hs, &s->hash, mac);
    if (g == B_FINISHED_BAD) mac[3] ^= 1;
    mo = msg_open(&b, 20);
    buf_add(&b, mac, srv_hl(s) - (g == B_FINISHED_SHORT));
    wc(&b, mo, 3);
    hash_add(&s->hash, b.p, b.n);
    if (g == B_FINISHED_JOINED) buf_add(&b, "\x18\0\0\1\0", 5);
    srv_hs_bytes(s, &b);

    srv_derive(s, hs, "derived", NULL, salt);
    hkdf_extract(s->kind, salt, srv_hl(s), zero, srv_hl(s), master);
    srv_derive(s, master, "c ap traffic", &s->hash, s->c_ap);
    srv_derive(s, master, "s ap traffic", &s->hash, s->tx_secret);
    if (!srv_message(s, &m)) goto out;
    if (s->request_cert) {
        CHECK(m.n == 8 && m.p[0] == 11, "empty certificate");
        hash_add(&s->hash, m.p, m.n);
        if (!srv_message(s, &m)) goto out;
    }
    srv_mac(s, c_hs, &s->hash, mac);
    s->client_ok = m.p[0] == 20 && m.n == 4 + srv_hl(s) && !memcmp(m.p + 4, mac, srv_hl(s));
    hash_add(&s->hash, m.p, m.n);
    srv_derive(s, master, "res master", &s->hash, s->res);
    srv_keys(s, &s->tx, s->tx_secret);
    srv_keys(s, &s->rx, s->c_ap);
    ok = s->client_ok;
    goto out;
drain:
    srv_next(s);
out:
    buf_free(&m);
    buf_free(&b);
    return ok;
}
static void srv_ticket(Server *s, bool bad) {
    Buf b = {0};
    size_t mo = msg_open(&b, 4);
    w(&b, 3600, 4);
    w(&b, 0x11223344, 4);
    w(&b, 0x0207, 2);
    b.p[b.n - 2] = 1; // a nonce of one byte
    w(&b, 6, 2);
    buf_str(&b, "ticket");
    w(&b, bad ? 5 : 4, 2);
    w(&b, 0x7F7F0000, 4);
    wc(&b, mo, 3);
    srv_hs_bytes(s, &b);
    srv_expand(s, s->res, "resumption", "\7", 1, s->psk, srv_hl(s));
    s->psk_suite = s->suite;
    s->have_psk = true;
    buf_free(&b);
}
static bool srv_write(Server *s, const void *p, size_t n) {
    for (const char *c = p; n;) {
        size_t k = MIN(n, (size_t)16384);
        if (!srv_record(s, 23, c, k, 0)) return false;
        c += k;
        n -= k;
    }
    return true;
}
static ssize_t srv_read(Server *s, void *p, size_t n) { // whole records; n at least 16384
    for (;;) {
        int type = srv_next(s);
        if (type == 22 && s->data_n == 5 && s->data[0] == 24) { s->updates++; srv_roll(s, &s->rx, s->c_ap); continue; }
        if (type != 23) return s->alert == 0 && type == -1 ? 0 : -1;
        memcpy(p, s->data, MIN(n, s->data_n));
        return (ssize_t)s->data_n;
    }
}
static void srv_echo(Server *s) {
    static _Thread_local u8 b[17000];
    Buf late = {0};
    for (;;) {
        ssize_t n = srv_read(s, b, sizeof b);
        if (n <= 0) break;
        for (int i = 0; i < s->update; i++) { srv_record(s, 22, "\x18\0\0\1\1", 5, 0); srv_roll(s, &s->tx, s->tx_secret); }
        switch (s->bug) {
        case B_CUT: srv_write(s, b, (size_t)n); shutdown(s->fd, SHUT_RDWR); return;
        case B_CUT_RECORD: srv_raw(s, "\x17\3\3\1\0abc", 8); shutdown(s->fd, SHUT_RDWR); return;
        case B_DATA_ALTERED: s->tx.key[0] ^= 1; aes_init(&s->tx.aes, s->tx.key, s->suite == 0x1301 ? 128 : 256); break;
        case B_REPLAY: srv_write(s, b, (size_t)n); s->tx.seq--; break;
        case B_UPDATE_BAD: srv_record(s, 22, "\x18\0\0\1\2", 5, 0); break;
        case B_UPDATE_FLOOD: for (int i = 0; i < 100; i++) { srv_record(s, 22, "\x18\0\0\1\0", 5, 0); srv_roll(s, &s->tx, s->tx_secret); } break;
        case B_UPDATE_JOINED: srv_record(s, 22, "\x18\0\0\1\0\x18", 6, 0); break;
        case B_LATE_REQUEST: srv_record(s, 22, "\x0d\0\0\x0b\0\0\x08\0\x0d\0\4\0\2\4\3", 15, 0); break;
        case B_LATE_CCS: srv_raw(s, "\x14\3\3\0\1\1", 6); break;
        case B_LATE_HELLO: srv_record(s, 22, "\0\0\0\0", 4, 0); break;
        case B_TICKET_BAD: srv_ticket(s, true); break;
        case B_EMPTY_FLOOD: for (int i = 0; i < 100; i++) srv_record(s, 23, "", 0, 0); break;
        case B_LATE_PLAIN: s->tx.on = false; break;
        default:;
        }
        srv_write(s, b, (size_t)n);
    }
    buf_free(&late);
}
static void *srv_run(void *p) {
    Server *s = p;
    for (int i = 0; i < MAX(s->conns, 1); i++) {
        s->fd = accept(s->listener, NULL, NULL);
        if (s->fd < 0) break;
        struct timeval tv = {10, 0};
        setsockopt(s->fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
        s->rx.on = s->tx.on = s->resumed = s->client_ok = false;
        s->alert = -1;
        s->in.n = 0;
        s->records = 0;
        if (srv_handshake(s)) {
            for (int k = 0; k < s->tickets; k++) srv_ticket(s, false);
            if (s->serve) s->serve(s);
            else if (s->bug != B_CLOSE_EARLY && s->bug != B_CLOSE_MIDDLE) srv_echo(s);
            if (!s->forget_notify && s->tx.on && s->bug != B_CUT) srv_record(s, 21, "\1\0", 2, 0);
        }
        shutdown(s->fd, SHUT_WR);
        char junk[4096];
        while (recv(s->fd, junk, sizeof junk, 0) > 0) {}
        close(s->fd);
    }
    close(s->listener);
    buf_free(&s->in);
    s->done = true;
    return NULL;
}
static UNUSED int listen_here(int *port) { // on 127.0.0.1, any port
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_addr = {htonl(INADDR_LOOPBACK)}};
    socklen_t n = sizeof a;
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (bind(fd, (struct sockaddr *)&a, n) || listen(fd, 16) || getsockname(fd, (struct sockaddr *)&a, &n)) die("cannot listen");
    *port = ntohs(a.sin_port);
    return fd;
}
static UNUSED void srv_start(Server *s) {
    tls_forget_tickets(); // by chance it may listen where an earlier one did, whose ticket it could not read
    if (!s->suite) s->suite = 0x1301;
    s->listener = listen_here(&s->port);
    pthread_create(&s->thread, NULL, srv_run, s);
}
static UNUSED void srv_wait(Server *s) { pthread_join(s->thread, NULL); }
