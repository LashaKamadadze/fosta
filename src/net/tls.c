// TLS 1.3 and nothing older: RFC 8446. One client, no early data, no client
// certificates. Every message has one place where it may come; anything else
// ends the connection with the alert the standard names.
#include "net/tls.h"
#include <pthread.h>
#include <time.h>

enum { REC_PLAIN = 16384, REC_CIPHER = REC_PLAIN + 256, HASH_MAX = 64 };
enum { RT_CCS = 20, RT_ALERT, RT_HANDSHAKE, RT_DATA };
enum { HS_CLIENT_HELLO = 1, HS_SERVER_HELLO = 2, HS_TICKET = 4, HS_ENCRYPTED_EXTS = 8, HS_CERT = 11, HS_CERT_REQUEST = 13,
       HS_CERT_VERIFY = 15, HS_FINISHED = 20, HS_KEY_UPDATE = 24, HS_MESSAGE_HASH = 254 };
enum { EX_NAME = 0, EX_STATUS = 5, EX_GROUPS = 10, EX_SIGS = 13, EX_ALPN = 16, EX_PSK = 41, EX_EARLY = 42, EX_VERSIONS = 43, EX_COOKIE = 44,
       EX_PSK_MODES = 45, EX_KEY_SHARE = 51 };
enum { AL_CLOSE = 0, AL_UNEXPECTED = 10, AL_BAD_MAC = 20, AL_OVERFLOW = 22, AL_HANDSHAKE = 40, AL_ILLEGAL = 47, AL_DECODE = 50,
       AL_DECRYPT = 51, AL_VERSION = 70, AL_INTERNAL = 80, AL_CANCELED = 90, AL_MISSING_EXT = 109, AL_UNSUPPORTED_EXT = 110, AL_ALPN = 120 };
enum { X25519 = 0x1D, SECP256 = 0x17, SECP384 = 0x18 };
enum { AES128_GCM = 0x1301, AES256_GCM = 0x1302, CHACHA_POLY = 0x1303 };
enum { MAX_CERT_MSG = 256 * 1024, MAX_MSG = 64 * 1024, MAX_CERTS = 64, MAX_IDLE_RECORDS = 32, REKEY_AFTER = 1 << 22 };

typedef enum { WAIT_HELLO, WAIT_EXTS, WAIT_CERT_OR_REQUEST, WAIT_CERT, WAIT_VERIFY, WAIT_FINISHED, OPEN } State;
typedef struct { Aes aes; u8 key[32], iv[12]; u64 seq; bool on; } Keys;
typedef struct { u8 secret[HASH_MAX]; Buf id; u32 age_add; int suite; i64 got_ms, until; } Ticket;

struct Tls {
    TlsIo io;
    char host[256], where[280], err[768];
    State state;
    bool dead, ended, hello_sent, retried, ccs_sent, cert_wanted, resumed, apart, keys_owed, heard; // apart: see tls_apart; keys_owed: it asked for new ones; heard: a first record has come, so this is TLS
    int suite, kind; // cipher suite and the size of its hash
    // Records
    u8 in[2 * (5 + REC_CIPHER)], plain[REC_CIPHER];
    size_t in_at, in_n, plain_at, plain_n;
    int plain_type, quiet; // quiet: records in a row that carried nothing for the user
    Buf hs, out;           // handshake bytes not used yet; records to send
    Keys rx, tx;
    // The handshake
    u8 random[32], session[32], x_priv[32], p_priv[48];
    int p_group; // the group p_priv belongs to: P-256, or P-384 after a retry; 0: none
    bool x_share;
    Buf hello1, cookie;
    Hash transcript;
    u8 hs_secret[HASH_MAX], c_hs[HASH_MAX], s_hs[HASH_MAX], c_ap[HASH_MAX], s_ap[HASH_MAX], res_master[HASH_MAX];
    Ticket psk;
    bool offered_psk;
    Cert cert;
    Buf cert_msg; // cert points into it
    i64 trusted_until;
};

// ── Reading and writing messages ────────────────────────────────
typedef struct { const u8 *p; size_t n; bool bad; } Rd;
static u32 rd(Rd *r, int bytes) {
    u32 v = 0;
    if (r->bad || r->n < (size_t)bytes) { r->bad = true; return 0; }
    for (int i = 0; i < bytes; i++) v = v << 8 | r->p[i];
    r->p += bytes;
    r->n -= (size_t)bytes;
    return v;
}
static Rd rd_bytes(Rd *r, size_t n) {
    if (r->bad || r->n < n) { r->bad = true; return (Rd){.bad = true}; }
    Rd v = {r->p, n, false};
    r->p += n;
    r->n -= n;
    return v;
}
static Rd rd_vec(Rd *r, int len_bytes) { return rd_bytes(r, rd(r, len_bytes)); }

static void put(Buf *b, u32 v, int bytes) { while (bytes--) buf_ch(b, (char)(v >> (8 * bytes))); }
static size_t open_len(Buf *b, int bytes) { put(b, 0, bytes); return b->n; }
static void close_len(Buf *b, size_t at, int bytes) {
    size_t n = b->n - at;
    for (int i = 0; i < bytes; i++) b->p[at - 1 - (size_t)i] = (char)(n >> (8 * i));
}
static void buf_wipe(Buf *b) {
    if (b->p) wipe(b->p, b->cap);
    buf_free(b);
}

// ── Failing ─────────────────────────────────────────────────────
static void send_alert(Tls *t, int level, int what);
static void put_ccs(Tls *t);
PRINTF(3, 4) static bool fail(Tls *t, int alert, const char *fmt, ...) { // alert -1: say nothing to the other side
    if (t->dead) return false;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(t->err, sizeof t->err, fmt, ap);
    va_end(ap);
    if (alert >= 0) send_alert(t, 2, alert);
    log_msg("tls: %s: alert %d: %s", t->host, alert, t->err);
    t->dead = true;
    return false;
}
// The other side broke the rules. `what` is for whoever has to look into it.
_Thread_local const char *tls_fault;
static bool broken(Tls *t, int alert, const char *what) {
    tls_fault = what;
    if (!t->dead) log_msg("tls: %s: %s", t->host, what);
    return fail(t, alert, tr("%.120s does not encrypt correctly. Try again; if it stays like this, the server or something in between has a fault."), t->host);
}
static bool too_old(Tls *t, int alert) {
    return fail(t, alert, tr("%.120s only offers an outdated kind of encryption. Fosta needs TLS 1.3; the server has to be updated."), t->host);
}
static bool got_alert(Tls *t, int what) {
    const char *h = t->host;
    log_msg("tls: %s: sent alert %d", h, what);
    switch (what) {
    case AL_VERSION: return too_old(t, -1);
    case AL_HANDSHAKE: case 71:
        return fail(t, -1, tr("%.120s refused the encryption offered. It probably does not support TLS 1.3 and has to be updated."), h);
    case 112: return fail(t, -1, tr("The server does not know the name %.120s. Check the server name."), h);
    case 116: return fail(t, -1, tr("%.120s asks for a client certificate, which Fosta does not support."), h);
    case 42: case 43: case 44: case 45: case 46: case 48: case 49:
        return fail(t, -1, tr("%.120s refused the connection because it wants a client certificate, which Fosta does not support."), h);
    case AL_INTERNAL: return fail(t, -1, tr("%.120s has an internal problem. Try again later."), h);
    }
    return fail(t, -1, tr("%.120s ended the connection with an error. Try again later."), h);
}

// ── Secrets ─────────────────────────────────────────────────────
static int hash_len(int kind) { return kind / 8; }
static int kind_of(int suite) { return suite == AES256_GCM ? 384 : 256; }
static int key_len(int suite) { return suite == AES128_GCM ? 16 : 32; }

static void expand_label(int kind, const u8 *secret, const char *label, const u8 *ctx, size_t cn, u8 *out, size_t n) {
    u8 info[2 + 1 + 6 + 32 + 1 + 255]; // the longest context is a ticket's nonce, and the server chooses its length
    size_t ln = strlen(label), at = 0;
    if (ln > 32 || cn > 255) die("TLS label too long");
    info[at++] = (u8)(n >> 8);
    info[at++] = (u8)n;
    info[at++] = (u8)(6 + ln);
    memcpy(info + at, "tls13 ", 6);
    memcpy(info + at + 6, label, ln);
    at += 6 + ln;
    info[at++] = (u8)cn;
    if (cn) memcpy(info + at, ctx, cn);
    hkdf_expand(kind, secret, info, at + cn, out, n);
}
static void hash_now(const Hash *h, u8 *out) { // the hash so far; h goes on
    Hash copy = *h;
    hash_end(&copy, out);
}
static void derive(int kind, const u8 *secret, const char *label, const Hash *transcript, u8 *out) {
    u8 h[HASH_MAX];
    Hash none;
    hash_init(&none, kind);
    hash_now(transcript ? transcript : &none, h);
    expand_label(kind, secret, label, h, (size_t)hash_len(kind), out, (size_t)hash_len(kind));
}
static void finished_mac(int kind, const u8 *secret, const Hash *transcript, u8 *out) {
    u8 key[HASH_MAX], h[HASH_MAX];
    size_t n = (size_t)hash_len(kind);
    expand_label(kind, secret, "finished", NULL, 0, key, n);
    hash_now(transcript, h);
    hmac(kind, key, n, h, n, out);
    wipe(key, sizeof key);
}
static void set_keys(Tls *t, Keys *k, const u8 *secret) {
    int n = key_len(t->suite);
    wipe(k, sizeof *k);
    expand_label(t->kind, secret, "key", NULL, 0, k->key, (size_t)n);
    expand_label(t->kind, secret, "iv", NULL, 0, k->iv, 12);
    if (t->suite != CHACHA_POLY) aes_init(&k->aes, k->key, n * 8);
    k->on = true;
}
static void next_secret(Tls *t, u8 *secret, Keys *k) {
    u8 next[HASH_MAX];
    expand_label(t->kind, secret, "traffic upd", NULL, 0, next, (size_t)hash_len(t->kind));
    memcpy(secret, next, sizeof next);
    wipe(next, sizeof next);
    set_keys(t, k, secret);
}

// ── Records going out ───────────────────────────────────────────
static void nonce_of(Keys *k, u8 nonce[12]) {
    memcpy(nonce, k->iv, 12);
    for (int i = 0; i < 8; i++) nonce[11 - i] ^= (u8)(k->seq >> (8 * i));
    k->seq++;
}
static void put_record(Tls *t, int type, const void *p, size_t n) { // n at most REC_PLAIN
    u8 head[5] = {(u8)type, 3, (u8)(t->hello_sent ? 3 : 1), (u8)(n >> 8), (u8)n};
    if (!t->tx.on || type == RT_CCS) {
        buf_add(&t->out, head, 5);
        buf_add(&t->out, p, n);
        return;
    }
    static _Thread_local u8 inner[REC_PLAIN + 1], sealed[REC_PLAIN + 1];
    u8 nonce[12], tag[16];
    size_t full = n + 1 + 16;
    if (n) memcpy(inner, p, n);
    inner[n] = (u8)type;
    head[0] = RT_DATA;
    head[3] = (u8)(full >> 8);
    head[4] = (u8)full;
    nonce_of(&t->tx, nonce);
    if (t->suite == CHACHA_POLY) chapoly_seal(t->tx.key, nonce, head, 5, inner, n + 1, sealed, tag);
    else aes_gcm_seal(&t->tx.aes, nonce, head, 5, inner, n + 1, sealed, tag);
    buf_add(&t->out, head, 5);
    buf_add(&t->out, sealed, n + 1);
    buf_add(&t->out, tag, 16);
    wipe(inner, n + 1);
}
static bool flush(Tls *t) {
    if (!t->out.n) return true;
    bool ok = t->io.write(t->io.user, t->out.p, t->out.n);
    t->out.n = 0;
    if (!ok) t->dead = true; // part of a record may be out: nothing can follow it
    return ok;
}
static void send_alert(Tls *t, int level, int what) {
    if (!t->hello_sent) return;
    if (t->tx.on) put_ccs(t);
    put_record(t, RT_ALERT, (u8[]){(u8)level, (u8)what}, 2);
    bool was = t->dead;
    flush(t);
    t->dead = was;
}
static void put_handshake(Tls *t, const Buf *msg) {
    for (size_t at = 0; at < msg->n; at += REC_PLAIN) put_record(t, RT_HANDSHAKE, msg->p + at, MIN(msg->n - at, (size_t)REC_PLAIN));
}
static void put_ccs(Tls *t) { // looks like TLS 1.2 to boxes in between (appendix D.4)
    if (!t->ccs_sent) put_record(t, RT_CCS, "\1", 1);
    t->ccs_sent = true;
}

// ── Records coming in ───────────────────────────────────────────
static bool need(Tls *t, size_t n) { // so many bytes at in + in_at
    while (t->in_n - t->in_at < n) {
        if (t->in_at) {
            memmove(t->in, t->in + t->in_at, t->in_n - t->in_at);
            t->in_n -= t->in_at;
            t->in_at = 0;
        }
        ssize_t r = t->io.read(t->io.user, t->in + t->in_n, sizeof t->in - t->in_n);
        if (r < 0) return false; // the reader knows why; nothing is lost
        if (!r) {
            if (t->state == WAIT_HELLO)
                return fail(t, -1, tr("%.120s closed the connection instead of starting encryption. It may only support outdated encryption, or not be a TLS server."), t->host);
            return fail(t, -1, tr("The connection to %.120s was cut off. Try again."), t->host);
        }
        t->in_n += (size_t)r;
    }
    return true;
}
static bool open_record(Tls *t, const u8 *rec, size_t n) {
    if (n < 17) return broken(t, AL_BAD_MAC, "record too short");
    u8 nonce[12];
    size_t m = n - 16;
    const u8 *in = rec + 5, *tag = in + m;
    nonce_of(&t->rx, nonce);
    bool ok = t->suite == CHACHA_POLY ? chapoly_open(t->rx.key, nonce, rec, 5, in, m, tag, t->plain)
                                      : aes_gcm_open(&t->rx.aes, nonce, rec, 5, in, m, tag, t->plain);
    if (!ok) return fail(t, AL_BAD_MAC, tr("Data from %.120s was damaged or altered on the way. Try again, on another network if it happens often."), t->host);
    if (m > REC_PLAIN + 1) return broken(t, AL_OVERFLOW, "record too long");
    while (m && !t->plain[m - 1]) m--; // padding
    if (!m) return broken(t, AL_UNEXPECTED, "record without a type");
    t->plain_type = t->plain[--m];
    t->plain_n = m;
    return true;
}
// Gets the next record into plain. False: error, or a timeout if not dead.
static bool read_record(Tls *t) {
    for (;;) {
        if (t->dead || !need(t, 5)) return false;
        const u8 *h = t->in + t->in_at;
        int type = h[0];
        size_t n = (size_t)h[3] << 8 | h[4];
        if (type < RT_CCS || type > RT_DATA || (!t->heard && h[1] != 3)) { // the version says whether this is TLS at all, and means nothing after that (5.1)
            if (t->state == WAIT_HELLO && !t->hs.n) return fail(t, -1, tr("%s does not answer with TLS. Check the port, and whether the server expects encryption there."), t->where);
            return broken(t, AL_UNEXPECTED, "unknown record");
        }
        t->heard = true;
        if (n > (type == RT_DATA && t->rx.on ? REC_CIPHER : REC_PLAIN)) return broken(t, AL_OVERFLOW, "record too long");
        if (!need(t, 5 + n)) return false;
        h = t->in + t->in_at;
        t->in_at += 5 + n;
        t->plain_at = t->plain_n = 0;
        if (type == RT_CCS) { // means nothing, but may come until the server has finished
            if (t->state == OPEN || !t->hello_sent || t->hs.n || n != 1 || h[5] != 1) return broken(t, AL_UNEXPECTED, "misplaced ChangeCipherSpec");
            if (++t->quiet > MAX_IDLE_RECORDS) return broken(t, AL_UNEXPECTED, "too many empty records");
            continue;
        }
        if (t->rx.on) {
            if (type != RT_DATA) return broken(t, AL_UNEXPECTED, "unencrypted record");
            if (!open_record(t, h, n)) return false;
        } else {
            if (type == RT_DATA) return broken(t, AL_UNEXPECTED, "data before the handshake");
            memcpy(t->plain, h + 5, n);
            t->plain_type = type;
            t->plain_n = n;
        }
        if (t->plain_type < RT_ALERT || t->plain_type > RT_DATA) return broken(t, AL_UNEXPECTED, "unknown record inside");
        if (!t->plain_n && t->plain_type != RT_DATA) return broken(t, AL_UNEXPECTED, "empty record");
        if (t->hs.n && t->plain_type != RT_HANDSHAKE) return broken(t, AL_UNEXPECTED, "interrupted handshake message");
        if (t->plain_type != RT_ALERT) return true;
        if (t->plain_n != 2) return broken(t, AL_DECODE, "malformed alert");
        int what = t->plain[1];
        t->plain_n = 0;
        if (what == AL_CLOSE) {
            t->ended = true;
            if (t->state != OPEN) return fail(t, -1, tr("%.120s ended the connection before it was ready. Try again later."), t->host);
            return false;
        }
        if (what != AL_CANCELED) return got_alert(t, what);
        if (++t->quiet > MAX_IDLE_RECORDS) return broken(t, AL_UNEXPECTED, "too many warnings");
    }
}

// ── Handshake messages ──────────────────────────────────────────
typedef struct { int type; Rd body; size_t whole; } Msg; // the message is the first `whole` bytes of hs

static size_t limit_of(int type) { return type == HS_CERT ? MAX_CERT_MSG : MAX_MSG + 1024; }
static bool have_msg(Tls *t, Msg *m) { // whether hs holds a whole one
    if (t->hs.n < 4) return false;
    const u8 *p = (const u8 *)t->hs.p;
    size_t n = (size_t)p[1] << 16 | (size_t)p[2] << 8 | p[3];
    if (n > limit_of(p[0])) return broken(t, AL_ILLEGAL, "handshake message too long");
    if (t->hs.n < 4 + n) return false;
    *m = (Msg){p[0], {p + 4, n, false}, 4 + n};
    return true;
}
static bool read_msg(Tls *t, Msg *m) {
    while (!have_msg(t, m)) {
        if (t->dead || !read_record(t)) return false;
        if (t->plain_type != RT_HANDSHAKE) return broken(t, AL_UNEXPECTED, "data during the handshake");
        buf_add(&t->hs, t->plain, t->plain_n);
        t->plain_n = 0;
    }
    return true;
}
static void add_msg(Tls *t, const Msg *m) { hash_add(&t->transcript, t->hs.p, m->whole); }
static bool at_boundary(Tls *t, const Msg *m) { // keys change after this message: nothing may share its record
    return t->hs.n == m->whole || broken(t, AL_UNEXPECTED, "handshake data across a change of keys");
}

// Goes through a list of extensions. `known` ends with -1; the others are errors.
typedef struct { int type; Rd body; } Ext;
static bool read_exts(Tls *t, Rd list, const int *known, Ext *out) { // out has one per known type
    static const int offered[] = {EX_NAME, EX_STATUS, EX_GROUPS, EX_SIGS, EX_ALPN, EX_PSK, EX_VERSIONS, EX_COOKIE, EX_PSK_MODES, EX_KEY_SHARE};
    while (list.n) {
        int type = (int)rd(&list, 2), i = 0;
        Rd body = rd_vec(&list, 2);
        if (list.bad) return broken(t, AL_DECODE, "malformed extensions");
        while (known[i] >= 0 && known[i] != type) i++;
        if (known[i] < 0) {
            for (int k = 0; k < COUNT(offered); k++)
                if (offered[k] == type && (type != EX_PSK || t->offered_psk)) return broken(t, AL_ILLEGAL, "misplaced extension");
            return broken(t, AL_UNSUPPORTED_EXT, "extension nobody asked for");
        }
        if (out[i].body.p) return broken(t, AL_ILLEGAL, "repeated extension");
        out[i] = (Ext){type, body};
    }
    return !list.bad || broken(t, AL_DECODE, "malformed extensions");
}

// ── Tickets: kept in memory only, each used once ────────────────
enum { TICKETS = 32, TICKET_MAX = 8192, TICKET_LIFE = 24 * 3600 };
static struct { Ticket t; char where[280]; } tickets[TICKETS];
static int ticket_at;
static pthread_mutex_t ticket_lock = PTHREAD_MUTEX_INITIALIZER;

static i64 clock_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_BOOTTIME, &ts);
    return (i64)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}
static void ticket_free(Ticket *k) {
    buf_wipe(&k->id);
    wipe(k, sizeof *k);
}
static void ticket_keep(const char *where, Ticket *k) { // takes it over
    pthread_mutex_lock(&ticket_lock);
    int i = ticket_at++ % TICKETS;
    ticket_free(&tickets[i].t);
    tickets[i].t = *k;
    snprintf(tickets[i].where, sizeof tickets[i].where, "%s", where);
    pthread_mutex_unlock(&ticket_lock);
}
static bool ticket_take(const char *where, Ticket *out) { // the newest
    bool found = false;
    pthread_mutex_lock(&ticket_lock);
    for (int k = 1; k <= TICKETS && !found; k++) {
        int i = ((ticket_at - k) % TICKETS + TICKETS) % TICKETS;
        if (!tickets[i].t.id.n || strcmp(tickets[i].where, where)) continue;
        *out = tickets[i].t;
        tickets[i].t = (Ticket){0};
        found = clock_ms() < out->until;
        if (!found) ticket_free(out);
    }
    pthread_mutex_unlock(&ticket_lock);
    return found;
}
CLEAN_VOID(tls_forget_tickets, BELOW_4K, (void), ()) {
    pthread_mutex_lock(&ticket_lock);
    for (int i = 0; i < TICKETS; i++) ticket_free(&tickets[i].t);
    pthread_mutex_unlock(&ticket_lock);
}

// ── ClientHello ─────────────────────────────────────────────────
static const u16 GROUPS[] = {X25519, SECP256, SECP384};
// PKCS#1 is for certificates only; it is refused in the handshake itself
static const u16 SCHEMES[] = {0x0403, 0x0503, 0x0807, 0x0804, 0x0805, 0x0806, 0x0809, 0x080a, 0x080b, 0x0401, 0x0501, 0x0601};

static void make_nist_key(Tls *t, int group, u8 *point) {
    size_t n = group == SECP256 ? 32 : 48;
    do random_bytes(t->p_priv, n); while (!ec_public(group == SECP256 ? EC_P256 : EC_P384, point, t->p_priv));
    t->p_group = group;
}
static size_t open_ext(Buf *b, int type) { put(b, (u32)type, 2); return open_len(b, 2); }

static void binder_of(Tls *t, const Buf *hello, size_t upto, u8 *out) {
    int kind = kind_of(t->psk.suite);
    u8 early[HASH_MAX], key[HASH_MAX], zero[HASH_MAX] = {0};
    size_t n = (size_t)hash_len(kind);
    Hash h;
    if (t->retried) h = t->transcript;
    else hash_init(&h, kind);
    hash_add(&h, hello->p, upto);
    hkdf_extract(kind, zero, n, t->psk.secret, n, early);
    derive(kind, early, "res binder", NULL, key);
    finished_mac(kind, key, &h, out);
    wipe(early, sizeof early);
    wipe(key, sizeof key);
}
static bool send_hello(Tls *t, int retry_group) { // retry_group: the one the server asked for, or 0
    static const u16 suites[] = {CHACHA_POLY, AES128_GCM, AES256_GCM};
    Buf b = {0};
    u8 addr[16], share[97];
    put(&b, HS_CLIENT_HELLO, 1);
    size_t all = open_len(&b, 3);
    put(&b, 0x0303, 2);
    buf_add(&b, t->random, 32);
    put(&b, 32, 1);
    buf_add(&b, t->session, 32);
    size_t list = open_len(&b, 2);
    for (int i = 0; i < COUNT(suites); i++) put(&b, suites[i], 2);
    close_len(&b, list, 2);
    put(&b, 0x0100, 2); // no compression
    size_t exts = open_len(&b, 2), e;
    if (!host_address(t->host, addr)) {
        e = open_ext(&b, EX_NAME);
        size_t names = open_len(&b, 2);
        put(&b, 0, 1);
        size_t name = open_len(&b, 2);
        buf_str(&b, t->host);
        close_len(&b, name, 2);
        close_len(&b, names, 2);
        close_len(&b, e, 2);
    }
    e = open_ext(&b, EX_STATUS); // has the certificate been revoked? The server brings the answer along: nobody else is asked,
    buf_add(&b, "\1\0\0\0\0", 5); // because that would tell the authority whom we visit
    close_len(&b, e, 2);
    e = open_ext(&b, EX_GROUPS);
    list = open_len(&b, 2);
    for (int i = 0; i < COUNT(GROUPS); i++) put(&b, GROUPS[i], 2);
    close_len(&b, list, 2);
    close_len(&b, e, 2);
    e = open_ext(&b, EX_SIGS);
    list = open_len(&b, 2);
    for (int i = 0; i < COUNT(SCHEMES); i++) put(&b, SCHEMES[i], 2);
    close_len(&b, list, 2);
    close_len(&b, e, 2);
    e = open_ext(&b, EX_ALPN);
    buf_add(&b, "\0\x09\x08http/1.1", 11);
    close_len(&b, e, 2);
    e = open_ext(&b, EX_VERSIONS);
    buf_add(&b, "\x02\x03\x04", 3);
    close_len(&b, e, 2);
    e = open_ext(&b, EX_PSK_MODES);
    buf_add(&b, "\x01\x01", 2); // always with a fresh key exchange
    close_len(&b, e, 2);
    if (t->cookie.n) {
        e = open_ext(&b, EX_COOKIE);
        put(&b, (u32)t->cookie.n, 2);
        buf_add(&b, t->cookie.p, t->cookie.n);
        close_len(&b, e, 2);
    }
    e = open_ext(&b, EX_KEY_SHARE);
    list = open_len(&b, 2);
    if (!t->retried || retry_group) t->x_share = !retry_group || retry_group == X25519;
    if (t->x_share) {
        if (!t->retried) random_bytes(t->x_priv, 32);
        x25519_base(share, t->x_priv);
        put(&b, X25519, 2);
        put(&b, 32, 2);
        buf_add(&b, share, 32);
    }
    if (!t->retried || retry_group) {
        int g = retry_group ? retry_group : SECP256;
        t->p_group = 0;
        if (g != X25519) make_nist_key(t, g, share);
    } else if (t->p_group) ec_public(t->p_group == SECP256 ? EC_P256 : EC_P384, share, t->p_priv); // the same share again
    if (t->p_group) {
        size_t n = t->p_group == SECP256 ? 65 : 97;
        put(&b, (u32)t->p_group, 2);
        put(&b, (u32)n, 2);
        buf_add(&b, share, n);
    }
    close_len(&b, list, 2);
    close_len(&b, e, 2);
    t->offered_psk = t->psk.id.n > 0;
    if (t->offered_psk) { // always last: it signs everything before it
        size_t n = (size_t)hash_len(kind_of(t->psk.suite));
        u8 binder[HASH_MAX] = {0};
        e = open_ext(&b, EX_PSK);
        list = open_len(&b, 2);
        put(&b, (u32)t->psk.id.n, 2);
        buf_add(&b, t->psk.id.p, t->psk.id.n);
        put(&b, (u32)(clock_ms() - t->psk.got_ms) + t->psk.age_add, 4);
        close_len(&b, list, 2);
        size_t upto = b.n;
        put(&b, (u32)n + 1, 2);
        put(&b, (u32)n, 1);
        buf_add(&b, binder, n);
        close_len(&b, e, 2);
        close_len(&b, exts, 2);
        close_len(&b, all, 3);
        binder_of(t, &b, upto, binder);
        memcpy(b.p + b.n - n, binder, n);
    } else {
        close_len(&b, exts, 2);
        close_len(&b, all, 3);
    }
    if (t->retried) {
        put_ccs(t);
        hash_add(&t->transcript, b.p, b.n);
    } else buf_add(&t->hello1, b.p, b.n);
    put_handshake(t, &b);
    t->hello_sent = true;
    buf_free(&b);
    return flush(t);
}

// ── ServerHello ─────────────────────────────────────────────────
static const u8 RETRY[32] = {0xCF, 0x21, 0xAD, 0x74, 0xE5, 0x9A, 0x61, 0x11, 0xBE, 0x1D, 0x8C, 0x02, 0x1E, 0x65, 0xB8, 0x91,
                             0xC2, 0xA2, 0x11, 0x16, 0x7A, 0xBB, 0x8C, 0x5E, 0x07, 0x9E, 0x09, 0xE2, 0xC8, 0xA8, 0x33, 0x9C};

static bool set_suite(Tls *t, int suite) {
    if (suite != AES128_GCM && suite != AES256_GCM && suite != CHACHA_POLY) return broken(t, AL_ILLEGAL, "cipher nobody offered");
    if (t->retried && suite != t->suite) return broken(t, AL_ILLEGAL, "cipher changed after a retry");
    t->suite = suite;
    t->kind = kind_of(suite);
    return true;
}
static bool on_retry(Tls *t, const Msg *m, const Ext *ex) { // versions, key_share, cookie
    if (t->retried) return broken(t, AL_UNEXPECTED, "second retry");
    int group = 0;
    Rd share = ex[1].body, cookie = ex[2].body;
    if (share.p) {
        group = (int)rd(&share, 2);
        if (share.bad || share.n) return broken(t, AL_DECODE, "malformed key share");
        // It must be one that was offered, and not one whose share it already has
        if (group != SECP384) return broken(t, AL_ILLEGAL, "retry for a key it already has");
    }
    if (cookie.p) {
        Rd c = rd_vec(&cookie, 2);
        if (cookie.bad || cookie.n || !c.n) return broken(t, AL_DECODE, "malformed cookie");
        if (c.n > MAX_MSG / 2) return broken(t, AL_ILLEGAL, "cookie too long");
        buf_add(&t->cookie, c.p, c.n);
    }
    if (!group && !cookie.p) return broken(t, AL_ILLEGAL, "retry without a change");
    if (!at_boundary(t, m)) return false;
    u8 h[4 + HASH_MAX] = {HS_MESSAGE_HASH, 0, 0, (u8)hash_len(t->kind)}; // stands for the first hello
    hash_init(&t->transcript, t->kind);
    hash_add(&t->transcript, t->hello1.p, t->hello1.n);
    hash_end(&t->transcript, h + 4);
    hash_init(&t->transcript, t->kind);
    hash_add(&t->transcript, h, 4 + (size_t)hash_len(t->kind));
    add_msg(t, m);
    t->retried = true;
    if (t->psk.id.n && kind_of(t->psk.suite) != t->kind) ticket_free(&t->psk);
    return send_hello(t, group);
}
static bool shared_secret(Tls *t, Rd share, u8 *out, size_t *n) {
    int group = (int)rd(&share, 2);
    Rd key = rd_vec(&share, 2);
    if (share.bad || share.n) return broken(t, AL_DECODE, "malformed key share");
    if (group == X25519 && t->x_share) {
        if (key.n != 32) return broken(t, AL_ILLEGAL, "bad key share");
        *n = 32;
        return x25519_shared(out, t->x_priv, key.p) || broken(t, AL_ILLEGAL, "bad key share");
    }
    if (!group || group != t->p_group) return broken(t, AL_ILLEGAL, "key share nobody offered");
    *n = group == SECP256 ? 32 : 48;
    return (key.n == 2 * *n + 1 && key.p[0] == 4 && ecdh(group == SECP256 ? EC_P256 : EC_P384, out, t->p_priv, key.p, key.n)) ||
           broken(t, AL_ILLEGAL, "bad key share");
}
static void handshake_secrets(Tls *t, const u8 *dhe, size_t dn) {
    u8 zero[HASH_MAX] = {0}, early[HASH_MAX], salt[HASH_MAX];
    size_t n = (size_t)hash_len(t->kind);
    hkdf_extract(t->kind, zero, n, t->resumed ? t->psk.secret : zero, n, early);
    derive(t->kind, early, "derived", NULL, salt);
    hkdf_extract(t->kind, salt, n, dhe, dn, t->hs_secret);
    derive(t->kind, t->hs_secret, "c hs traffic", &t->transcript, t->c_hs);
    derive(t->kind, t->hs_secret, "s hs traffic", &t->transcript, t->s_hs);
    wipe(early, sizeof early);
    wipe(salt, sizeof salt);
}
static bool on_server_hello(Tls *t, const Msg *m) {
    Rd b = m->body;
    const int old = (int)rd(&b, 2);
    Rd random = rd_bytes(&b, 32), session = rd_vec(&b, 1);
    int suite = (int)rd(&b, 2), compression = (int)rd(&b, 1);
    Rd exts = {.p = b.p};
    if (b.n) exts = rd_vec(&b, 2); // TLS 1.2 servers may leave them out
    if (b.bad || b.n) return broken(t, AL_DECODE, "malformed ServerHello");
    // The version decides what the rest means, so look for it first
    bool modern = false;
    for (Rd l = exts; l.n && !l.bad;) {
        int type = (int)rd(&l, 2);
        Rd body = rd_vec(&l, 2);
        if (type != EX_VERSIONS || l.bad) continue;
        if (body.n != 2) return broken(t, AL_DECODE, "malformed version");
        if (body.p[0] != 3 || body.p[1] != 4) return broken(t, AL_ILLEGAL, "version nobody offered");
        modern = true;
    }
    if (!modern) {
        if (!memcmp(random.p + 24, "DOWNGRD", 7) && random.p[31] <= 1)
            return fail(t, AL_ILLEGAL, tr("Something between this computer and %.120s is weakening the encryption. Do not use this network for mail."), t->host);
        return too_old(t, AL_VERSION);
    }
    // RFC 8446 lets us pass over the old number, its successor (draft 8446bis-14) does not. BoringSSL refuses as well: no server that Chrome can talk to has another one
    if (old != 0x0303) return broken(t, AL_ILLEGAL, "version nobody offered");
    if (compression) return broken(t, AL_ILLEGAL, "bad ServerHello");
    if (session.n != 32 || memcmp(session.p, t->session, 32)) return broken(t, AL_ILLEGAL, "wrong session id");
    bool retry = !memcmp(random.p, RETRY, 32);
    Ext ex[3] = {0};
    if (!read_exts(t, exts, retry ? (const int[]){EX_VERSIONS, EX_KEY_SHARE, EX_COOKIE, -1} :
                            t->offered_psk ? (const int[]){EX_VERSIONS, EX_KEY_SHARE, EX_PSK, -1} : (const int[]){EX_VERSIONS, EX_KEY_SHARE, -1}, ex)) return false;
    if (!set_suite(t, suite)) return false;
    if (retry) return on_retry(t, m, ex);

    if (!ex[1].body.p) return broken(t, AL_MISSING_EXT, "no key share");
    if (ex[2].body.p) {
        Rd id = ex[2].body;
        int which = (int)rd(&id, 2);
        if (id.bad || id.n) return broken(t, AL_DECODE, "malformed ticket choice");
        if (which || kind_of(t->psk.suite) != t->kind) return broken(t, AL_ILLEGAL, "ticket nobody offered");
        t->resumed = true;
    }
    if (!at_boundary(t, m)) return false;
    u8 dhe[48];
    size_t dn = 0;
    if (!shared_secret(t, ex[1].body, dhe, &dn)) return false;
    if (!t->retried) {
        hash_init(&t->transcript, t->kind);
        hash_add(&t->transcript, t->hello1.p, t->hello1.n);
    }
    add_msg(t, m);
    handshake_secrets(t, dhe, dn);
    wipe(dhe, sizeof dhe);
    wipe(t->x_priv, sizeof t->x_priv);
    wipe(t->p_priv, sizeof t->p_priv);
    set_keys(t, &t->rx, t->s_hs);
    set_keys(t, &t->tx, t->c_hs);
    t->state = WAIT_EXTS;
    return true;
}

// ── The encrypted part of the handshake ─────────────────────────
static bool on_exts(Tls *t, const Msg *m) {
    Rd b = m->body, list = rd_vec(&b, 2);
    Ext ex[3] = {0};
    if (b.bad || b.n) return broken(t, AL_DECODE, "malformed EncryptedExtensions");
    if (!read_exts(t, list, (const int[]){EX_NAME, EX_GROUPS, EX_ALPN, -1}, ex)) return false;
    if (ex[0].body.p && host_address(t->host, (u8[16]){0})) return broken(t, AL_UNSUPPORTED_EXT, "extension nobody asked for");
    if (ex[0].body.p && ex[0].body.n) return broken(t, AL_DECODE, "malformed name");
    Rd alpn = ex[2].body;
    if (alpn.p) {
        Rd names = rd_vec(&alpn, 2), name = rd_vec(&names, 1);
        if (alpn.bad || alpn.n || names.bad || names.n || !name.n) return broken(t, AL_DECODE, "malformed protocol choice");
        if (name.n != 8 || memcmp(name.p, "http/1.1", 8)) return broken(t, AL_ILLEGAL, "protocol nobody offered");
    }
    t->state = t->resumed ? WAIT_FINISHED : WAIT_CERT_OR_REQUEST;
    return true;
}
static bool on_cert_request(Tls *t, const Msg *m) { // answered with "none"
    Rd b = m->body, ctx = rd_vec(&b, 1), list = rd_vec(&b, 2);
    if (b.bad || b.n) return broken(t, AL_DECODE, "malformed certificate request");
    if (ctx.n) return broken(t, AL_ILLEGAL, "certificate request with a context");
    bool sigs = false;
    while (list.n && !list.bad) {
        int type = (int)rd(&list, 2);
        Rd body = rd_vec(&list, 2);
        if (type != EX_SIGS || list.bad) continue;
        Rd s = rd_vec(&body, 2);
        if (sigs || body.bad || body.n || !s.n || s.n % 2) return broken(t, AL_DECODE, "malformed certificate request");
        sigs = true;
    }
    if (list.bad) return broken(t, AL_DECODE, "malformed certificate request");
    if (!sigs) return broken(t, AL_MISSING_EXT, "certificate request without signature types");
    t->cert_wanted = true;
    t->state = WAIT_CERT;
    return true;
}
static bool on_cert(Tls *t, const Msg *m) {
    t->cert_msg.n = 0;
    buf_add(&t->cert_msg, m->body.p, m->body.n);
    Rd b = {(const u8 *)t->cert_msg.p, t->cert_msg.n, false}, ctx = rd_vec(&b, 1), list = rd_vec(&b, 3);
    if (b.bad || b.n) return broken(t, AL_DECODE, "malformed certificate message");
    if (ctx.n) return broken(t, AL_ILLEGAL, "certificate with a context");
    if (!list.n) return broken(t, AL_DECODE, "no certificate");
    Der chain[MAX_CERTS], staple = {0};
    int n = 0;
    while (list.n) {
        Rd der = rd_vec(&list, 3), exts = rd_vec(&list, 2);
        if (list.bad || !der.n) return broken(t, AL_DECODE, "malformed certificate message");
        Ext ex[1] = {0};
        if (!read_exts(t, exts, (const int[]){EX_STATUS, -1}, ex)) return false;
        if (ex[0].body.p) {
            int kind = (int)rd(&ex[0].body, 1);
            Rd answer = rd_vec(&ex[0].body, 3);
            if (ex[0].body.bad || ex[0].body.n || kind != 1 || !answer.n) return broken(t, AL_DECODE, "malformed certificate status");
            if (!n) staple = (Der){answer.p, answer.n}; // those of the authorities above are not looked at
        }
        if (n < MAX_CERTS) chain[n++] = (Der){der.p, der.n};
    }
    int why = 42;
    i64 good_until;
    const char *bad = cert_check_stapled(chain, n, staple, t->host, (i64)time(NULL), &why, &good_until);
    if (bad) return fail(t, why, "%s", bad);
    if (!cert_parse(chain[0].p, chain[0].n, &t->cert)) return broken(t, 42, "bad certificate");
    t->trusted_until = good_until ? MIN(good_until, t->cert.not_after) : t->cert.not_after; // no ticket outlives the answer
    t->state = WAIT_VERIFY;
    return true;
}
static bool on_verify(Tls *t, const Msg *m) {
    Rd b = m->body;
    int scheme = (int)rd(&b, 2);
    Rd sig = rd_vec(&b, 2);
    if (b.bad || b.n) return broken(t, AL_DECODE, "malformed signature");
    bool offered = false;
    for (int i = 0; i < COUNT(SCHEMES); i++) offered |= SCHEMES[i] == scheme && (scheme & 0xFF) != 1;
    if (!offered) return broken(t, AL_ILLEGAL, "signature type nobody offered");
    u8 msg[64 + 34 + HASH_MAX];
    memset(msg, ' ', 64);
    memcpy(msg + 64, "TLS 1.3, server CertificateVerify", 34);
    hash_now(&t->transcript, msg + 98);
    if (!verify_signature(&t->cert, scheme, msg, 98 + (size_t)hash_len(t->kind), sig.p, sig.n))
        return fail(t, AL_DECRYPT, tr("The server at %.120s could not prove that its certificate is its own. Someone may be intercepting the connection."), t->host);
    t->state = WAIT_FINISHED;
    return true;
}
static void send_finished(Tls *t) {
    Buf b = {.secret = true};
    put_ccs(t);
    if (t->cert_wanted) {
        buf_add(&b, "\x0b\0\0\x04\0\0\0\0", 8); // no certificate
        hash_add(&t->transcript, b.p, b.n);
        put_handshake(t, &b);
        b.n = 0;
    }
    u8 mac[HASH_MAX];
    finished_mac(t->kind, t->c_hs, &t->transcript, mac);
    put(&b, HS_FINISHED, 1);
    put(&b, (u32)hash_len(t->kind), 3);
    buf_add(&b, mac, (size_t)hash_len(t->kind));
    hash_add(&t->transcript, b.p, b.n);
    put_handshake(t, &b);
    buf_free(&b);
}
static bool on_finished(Tls *t, const Msg *m) {
    u8 mac[HASH_MAX], salt[HASH_MAX], master[HASH_MAX], zero[HASH_MAX] = {0};
    size_t n = (size_t)hash_len(t->kind);
    finished_mac(t->kind, t->s_hs, &t->transcript, mac);
    if (m->body.n != n) return broken(t, AL_DECODE, "malformed Finished");
    if (!ct_equal(mac, m->body.p, n))
        return fail(t, AL_DECRYPT, tr("The connection to %.120s was altered on the way. Do not use this network for mail."), t->host);
    if (!at_boundary(t, m)) return false;
    add_msg(t, m);
    derive(t->kind, t->hs_secret, "derived", NULL, salt);
    hkdf_extract(t->kind, salt, n, zero, n, master);
    derive(t->kind, master, "c ap traffic", &t->transcript, t->c_ap);
    derive(t->kind, master, "s ap traffic", &t->transcript, t->s_ap);
    send_finished(t);
    derive(t->kind, master, "res master", &t->transcript, t->res_master);
    set_keys(t, &t->rx, t->s_ap);
    set_keys(t, &t->tx, t->c_ap);
    wipe(master, sizeof master);
    wipe(salt, sizeof salt);
    wipe(t->hs_secret, sizeof t->hs_secret);
    wipe(t->c_hs, sizeof t->c_hs);
    wipe(t->s_hs, sizeof t->s_hs);
    t->state = OPEN;
    t->quiet = 0;
    return flush(t);
}

// ── After the handshake ─────────────────────────────────────────
static bool on_ticket(Tls *t, const Msg *m) {
    Rd b = m->body;
    u32 life = rd(&b, 4), add = rd(&b, 4);
    Rd nonce = rd_vec(&b, 1), id = rd_vec(&b, 2), exts = rd_vec(&b, 2);
    if (b.bad || b.n || !id.n) return broken(t, AL_DECODE, "malformed ticket");
    bool early = false;
    while (exts.n) {
        int type = (int)rd(&exts, 2);
        Rd body = rd_vec(&exts, 2);
        if (exts.bad || (type == EX_EARLY && body.n != 4)) return broken(t, AL_DECODE, "malformed ticket");
        if (type == EX_EARLY && early) return broken(t, AL_ILLEGAL, "repeated extension");
        early |= type == EX_EARLY;
    }
    // A resumed connection does not show the certificate again, so do not go on
    // that way for longer than a day, or beyond the certificate's own end
    i64 left = MIN(life, (u32)TICKET_LIFE);
    if (!t->resumed) left = MIN(left, t->trusted_until - (i64)time(NULL));
    if (left <= 0 || id.n > TICKET_MAX) return true;
    Ticket k = {.age_add = add, .suite = t->suite, .got_ms = clock_ms()};
    k.until = k.got_ms + left * 1000;
    if (t->resumed) k.until = MIN(k.until, t->psk.until); // counted from when the certificate was seen
    size_t n = (size_t)hash_len(t->kind);
    expand_label(t->kind, t->res_master, "resumption", nonce.p, nonce.n, k.secret, n);
    buf_add(&k.id, id.p, id.n);
    if (t->apart) ticket_free(&k); else ticket_keep(t->where, &k);
    wipe(&k, sizeof k);
    return true;
}
static void send_key_update(Tls *t, bool ask) {
    Buf b = {0};
    put(&b, HS_KEY_UPDATE, 1);
    put(&b, 1, 3);
    put(&b, ask, 1);
    put_handshake(t, &b);
    buf_free(&b);
    next_secret(t, t->c_ap, &t->tx);
    t->keys_owed = false;
}
static bool on_key_update(Tls *t, const Msg *m) {
    if (m->body.n != 1) return broken(t, AL_DECODE, "malformed key update");
    int ask = m->body.p[0];
    if (ask > 1) return broken(t, AL_ILLEGAL, "malformed key update");
    if (!at_boundary(t, m)) return false;
    if (++t->quiet > MAX_IDLE_RECORDS) return broken(t, AL_UNEXPECTED, "too many key updates");
    next_secret(t, t->s_ap, &t->rx);
    t->keys_owed |= ask; // it goes out before our next data: one answer, however often it asks meanwhile (4.6.3)
    return true;
}

// ── The state machine ───────────────────────────────────────────
static bool on_msg(Tls *t, const Msg *m) {
    static const struct { State s; int type; bool (*fn)(Tls *, const Msg *); bool hash; } T[] = {
        {WAIT_HELLO, HS_SERVER_HELLO, on_server_hello, false}, // these two add themselves to the transcript
        {WAIT_EXTS, HS_ENCRYPTED_EXTS, on_exts, true},
        {WAIT_CERT_OR_REQUEST, HS_CERT_REQUEST, on_cert_request, true},
        {WAIT_CERT_OR_REQUEST, HS_CERT, on_cert, true},
        {WAIT_CERT, HS_CERT, on_cert, true},
        {WAIT_VERIFY, HS_CERT_VERIFY, on_verify, true},
        {WAIT_FINISHED, HS_FINISHED, on_finished, false},
        {OPEN, HS_TICKET, on_ticket, false},
        {OPEN, HS_KEY_UPDATE, on_key_update, false},
    };
    for (int i = 0; i < COUNT(T); i++) {
        if (T[i].s != t->state || T[i].type != m->type) continue;
        if (!T[i].fn(t, m)) return false;
        if (T[i].hash) add_msg(t, m);
        buf_drop(&t->hs, m->whole);
        return true;
    }
    return broken(t, AL_UNEXPECTED, "message out of order");
}
CLEAN(bool, tls_handshake, BELOW_256K, (Tls *t), (t)) { // with what it takes to look at the certificates
    random_bytes(t->random, 32);
    random_bytes(t->session, 32);
    if (!t->apart && ticket_take(t->where, &t->psk)) log_msg("tls: %s: offering a ticket", t->host);
    if (!send_hello(t, 0)) return false;
    while (t->state != OPEN) {
        Msg m;
        if (!read_msg(t, &m) || !on_msg(t, &m)) { t->dead = true; return false; }
    }
    wipe(&t->psk.secret, sizeof t->psk.secret);
    buf_wipe(&t->hello1);
    buf_free(&t->cert_msg);
    t->cert = (Cert){0};
    log_msg("tls: %s: suite %04x%s%s", t->host, t->suite, t->retried ? ", retried" : "", t->resumed ? ", resumed" : "");
    return true;
}

// ── Data ────────────────────────────────────────────────────────
// Whoever reads or writes: a letter with a password in it, and the keys may change
CLEAN(int, tls_fill, BELOW_16K, (Tls *t), (t)) {
    while (!t->plain_n) {
        if (t->ended && !t->dead) return 0;
        if (t->dead) return -1;
        Msg m;
        if (have_msg(t, &m)) {
            if (!on_msg(t, &m)) return -1;
            continue;
        }
        if (t->dead) return -1;
        if (!read_record(t)) { if (t->ended && !t->dead) return 0; return -1; }
        if (t->plain_type == RT_HANDSHAKE) {
            buf_add(&t->hs, t->plain, t->plain_n);
            t->plain_n = 0;
        }
        if (t->plain_n) t->quiet = 0;
        else if (t->plain_type == RT_DATA && ++t->quiet > MAX_IDLE_RECORDS) { broken(t, AL_UNEXPECTED, "too many empty records"); return -1; }
    }
    return 1;
}
CLEAN(ssize_t, tls_read, BELOW_4K, (Tls *t, void *p, size_t n), (t, p, n)) {
    int r = tls_fill(t);
    if (r <= 0) return r;
    n = MIN(n, t->plain_n);
    memcpy(p, t->plain + t->plain_at, n);
    wipe(t->plain + t->plain_at, n);
    t->plain_at += n;
    t->plain_n -= n;
    return (ssize_t)n;
}
CLEAN(bool, tls_write, BELOW_16K, (Tls *t, const void *p, size_t n), (t, p, n)) {
    const u8 *s = p;
    while (n && !t->dead && t->state == OPEN) {
        size_t k = MIN(n, (size_t)REC_PLAIN);
        if (t->keys_owed || t->tx.seq >= REKEY_AFTER) send_key_update(t, false); // long before AES-GCM wears out
        put_record(t, RT_DATA, s, k);
        if (!flush(t)) return false;
        s += k;
        n -= k;
    }
    return !n;
}
bool tls_dead(const Tls *t) { return t->dead; }
const char *tls_error(const Tls *t) { return t->err; }

Tls *tls_new(const char *host, int port, TlsIo io) {
    Tls *t = xcalloc(1, sizeof *t);
    t->io = io;
    t->hs.secret = true;
    snprintf(t->host, sizeof t->host, "%s", host);
    snprintf(t->where, sizeof t->where, "%s, port %d,", host, port);
    return t;
}
void tls_apart(Tls *t) { t->apart = true; }
CLEAN_VOID(tls_free, BELOW_16K, (Tls *t, bool say_goodbye), (t, say_goodbye)) {
    if (!t) return;
    if (say_goodbye && !t->dead && t->state == OPEN) send_alert(t, 1, AL_CLOSE);
    Buf *bufs[] = {&t->hs, &t->out, &t->hello1, &t->cookie, &t->cert_msg};
    for (int i = 0; i < COUNT(bufs); i++) buf_wipe(bufs[i]);
    ticket_free(&t->psk);
    wipe(t, sizeof *t);
    free(t);
}
