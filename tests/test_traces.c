// uses: base/base.c crypto/*.c
// The conversations that RFC 8448 prints, byte for byte: what tests/test_tls.c cannot see, because there both sides are
// ours or openssl. And that nothing of their secrets stays on the stack (tests/crypto/left.h)
#include "crypto/crypto.h"
// Our own hello differs from that of the RFC. Where it goes into the transcript after a retry, theirs takes its place
static const Buf *instead, *theirs; // theirs: the first hello, which stays
static void transcribe(Hash *h, const void *p, size_t n) {
    if (instead && n > 4 && *(const u8 *)p == 1 && p != theirs->p) p = instead->p, n = instead->n;
    hash_add(h, p, n);
}
#define hash_add transcribe
#include "../src/net/tls.c" // whole: every trace begins behind a hello
#undef hash_add
#include "crypto/left.h"
#include "net/pki.h"

static const char text[] = {
#embed "crypto/rfc8448.txt" suffix(, 0)
};
static int part; // 3 to 7: the section of the RFC
static Buf get(const char *name) {
    Buf b = {.secret = true}; // the test itself must not leave them either
    char head[64];
    snprintf(head, sizeof head, "\n%d.%s ", part, name);
    const char *s = strstr(text, head);
    if (!s) die("no %d.%s in rfc8448.txt", part, name);
    for (s += strlen(head); *s > ' '; s += 2) {
        unsigned v;
        sscanf(s, "%2x", &v);
        buf_ch(&b, (char)v);
    }
    return b;
}
static bool is(const void *p, size_t n, const char *name) {
    Buf b = get(name);
    bool ok = b.n == n && !memcmp(b.p, p, n);
    if (!ok) printf("section %d, %s\n", part, name);
    buf_free(&b);
    return ok;
}
typedef struct { Buf in, out; size_t at; } Wire;
static ssize_t wire_read(void *u, void *p, size_t n) {
    Wire *w = u;
    n = MIN(n, w->in.n - w->at);
    memcpy(p, w->in.p + w->at, n);
    w->at += n;
    return (ssize_t)n;
}
static bool wire_write(void *u, const void *p, size_t n) { buf_add(&((Wire *)u)->out, p, n); return true; }
static void comes(Wire *w, const char *name) { Buf b = get(name); buf_add(&w->in, b.p, b.n); buf_free(&b); }
static Ticket first; // what section 3 leaves for section 4

// The message at the head of t->hs, if it is of this kind
static bool next_is(Tls *t, Msg *m, int type) { return have_msg(t, m) && m->type == type; }
static void done_with(Tls *t, const Msg *m) { add_msg(t, m); buf_drop(&t->hs, m->whole); }

static void conversation(void) {
    Wire w = {0};
    Msg m;
    Tls *t = tls_new("server", 443, (TlsIo){wire_read, wire_write, &w});
    Buf priv = get("client_private"), hello = get("server_hello"), flight = get("flight"), second = {0}, cert = {0};
    t->hello1 = get(part == 4 ? "hello_payload" : "client_hello");
    t->hello_sent = t->ccs_sent = true;
    CHECK(set_suite(t, AES128_GCM));
    if (part == 5) { // a retry with P-256 and a cookie. Ours asks for P-256 at once, so it could not come: only what it does to the transcript, and the cookie
        Buf retry = get("retry");
        second = get("client_hello2");
        const u8 *cookie = memmem(retry.p, retry.n, "\0\x2c", 2);
        const size_t n = (size_t)cookie[2] << 8 | cookie[3];
        Ext ex[3] = {[2] = {EX_COOKIE, {cookie + 4, n, false}}};
        buf_add(&t->hs, retry.p, retry.n);
        CHECK(next_is(t, &m, HS_SERVER_HELLO));
        instead = &second;
        theirs = &t->hello1;
        CHECK(on_retry(t, &m, ex) && t->retried && memmem(w.out.p, w.out.n, cookie, n + 4)); // the cookie goes back as it came
        instead = NULL;
        t->hs.n = w.out.n = 0;
        buf_free(&retry);
        memcpy(t->p_priv, priv.p, 32);
        t->p_group = SECP256;
        t->x_share = false;
    } else {
        memcpy(t->x_priv, priv.p, 32);
        t->x_share = true;
    }
    if (part == 4) { // our binder over their hello, then the ticket is taken
        Buf prefix = get("client_hello");
        u8 binder[HASH_MAX];
        t->psk = first;
        t->psk.id = (Buf){0};
        binder_of(t, &prefix, prefix.n, binder);
        CHECK(is(binder, 32, "binder"));
        t->offered_psk = t->resumed = true;
        buf_free(&prefix);
    }
    if (part == 7) { // with a session id, as ours always has: this answer is read as any other
        const u8 *id = (const u8 *)t->hello1.p + 4 + 2 + 32;
        CHECK(*id == 32);
        memcpy(t->session, id + 1, 32);
        comes(&w, "server_hello_record");
        CHECK(read_msg(t, &m) && on_msg(t, &m) && t->state == WAIT_EXTS);
        buf_add(&w.in, "\x14\3\3\0\1\1", 6); // and a ChangeCipherSpec that means nothing
    } else {
        if (part != 5) {
            hash_init(&t->transcript, t->kind);
            hash_add(&t->transcript, t->hello1.p, t->hello1.n);
        }
        hash_add(&t->transcript, hello.p, hello.n);
        const size_t n = part == 5 ? 69 : 36;
        const u8 *share = memmem(hello.p, hello.n, part == 5 ? "\0\x33\0\x45" : "\0\x33\0\x24", 4);
        u8 dhe[48];
        size_t dn = 0;
        CHECK(share && shared_secret(t, (Rd){share + 4, n, false}, dhe, &dn) && is(dhe, dn, "shared"));
        handshake_secrets(t, dhe, dn);
        wipe(dhe, sizeof dhe);
        set_keys(t, &t->rx, t->s_hs);
        set_keys(t, &t->tx, t->c_hs);
        t->state = WAIT_EXTS;
    }
    CHECK(is(t->c_hs, 32, "c_hs") && is(t->s_hs, 32, "s_hs"));

    comes(&w, "flight_record");
    CHECK(read_record(t) && t->plain_type == RT_HANDSHAKE && t->plain_n == flight.n && !memcmp(t->plain, flight.p, flight.n));
    buf_add(&t->hs, t->plain, t->plain_n);
    t->plain_n = 0;
    // Their extensions answer some that we never ask for (record_size_limit, early_data)
    CHECK(next_is(t, &m, HS_ENCRYPTED_EXTS));
    done_with(t, &m);
    t->state = part == 4 ? WAIT_FINISHED : WAIT_CERT_OR_REQUEST;
    if (part == 6) {
        CHECK(next_is(t, &m, HS_CERT_REQUEST) && on_cert_request(t, &m) && t->state == WAIT_CERT && t->cert_wanted);
        done_with(t, &m);
    }
    if (part != 4) {
        CHECK(next_is(t, &m, HS_CERT));
        buf_add(&cert, m.body.p + 7, (size_t)m.body.p[5] << 8 | m.body.p[6]);
        CHECK(cert_parse((u8 *)cert.p, cert.n, &t->cert)); // nobody vouches for it, so on_cert would refuse it
        t->trusted_until = (i64)time(NULL) + 3600;
        done_with(t, &m);
        t->state = WAIT_VERIFY;
        CHECK(next_is(t, &m, HS_CERT_VERIFY) && on_verify(t, &m) && t->state == WAIT_FINISHED);
        Hash good = t->transcript;
        hash_add(&t->transcript, "x", 1); // good for this conversation only
        t->hello_sent = false; // says nothing
        CHECK(!on_verify(t, &m));
        t->transcript = good;
        t->hello_sent = true;
        t->dead = false;
        done_with(t, &m);
    }
    CHECK(next_is(t, &m, HS_FINISHED));
    if (part == 4 || part == 6) { // the client says more there than we do: the end of its early data; a certificate
        Buf a = get(part == 4 ? "end_of_early" : "client_certificate"), b = part == 6 ? get("client_verify") : (Buf){0};
        Hash h = t->transcript;
        u8 mac[HASH_MAX + 4] = {HS_FINISHED, 0, 0, 32}, early[HASH_MAX], res[HASH_MAX], none[HASH_MAX] = {0}, master[HASH_MAX];
        hash_add(&h, t->hs.p, m.whole);
        hash_add(&h, a.p, a.n);
        hash_add(&h, b.p, b.n);
        finished_mac(t->kind, t->c_hs, &h, mac + 4);
        CHECK(is(mac, 36, "client_finished"));
        hash_add(&h, mac, 36);
        derive(t->kind, t->hs_secret, "derived", NULL, early);
        hkdf_extract(t->kind, early, 32, none, 32, master);
        derive(t->kind, master, "res master", &h, res);
        CHECK(is(res, 32, "res_master"));
        if (part == 6) { // all of it in one record, as they send it
            Buf all = {0};
            buf_add(&all, a.p, a.n); buf_add(&all, b.p, b.n); buf_add(&all, mac, 36);
            put_handshake(t, &all);
            CHECK(is(t->out.p, t->out.n, "client_flight"));
            t->out.n = 0;
            buf_free(&all);
        }
        wipe(early, sizeof early); wipe(master, sizeof master); wipe(res, sizeof res);
        buf_free(&a); buf_free(&b);
    }
    CHECK(on_msg(t, &m) && t->state == OPEN && !t->hs.n);
    CHECK(is(t->c_ap, 32, "c_ap") && is(t->s_ap, 32, "s_ap"));
    if (part != 4 && part != 6) CHECK(is(w.out.p, w.out.n, "client_finished_record") && is(t->res_master, 32, "res_master"));

    if (part <= 4) {
        u8 data[50], got[100];
        for (int i = 0; i < 50; i++) data[i] = (u8)i;
        w.out.n = 0;
        CHECK(tls_write(t, data, 50) && is(w.out.p, w.out.n, "client_data_record"));
        if (part == 3) comes(&w, "ticket_record");
        comes(&w, "server_data_record");
        CHECK(tls_read(t, got, sizeof got) == 50 && !memcmp(got, data, 50));
    }
    comes(&w, "server_alert_record");
    CHECK(tls_fill(t) == 0 && !tls_dead(t));
    w.out.n = 0;
    tls_free(t, true);
    CHECK(is(w.out.p, w.out.n, "client_alert_record"));
    if (part == 3) { // the ticket: as long as the server said
        Ticket k;
        char where[280];
        snprintf(where, sizeof where, "server, port 443,");
        CHECK(ticket_take(where, &k) && k.age_add == 0xfad6aac5 && k.suite == AES128_GCM && is(k.secret, 32, "resumption") && k.until - k.got_ms <= 30 * 1000);
        ticket_free(&first);
        first = k;
        wipe(&k, sizeof k);
    }
    Buf *all[] = {&priv, &hello, &flight, &second, &cert, &w.in, &w.out};
    for (int i = 0; i < COUNT(all); i++) buf_free(all[i]);
}
static void tell(const char *name) { Buf b = get(name); left_secret(name, b.p, b.n); buf_free(&b); }
int main(void) {
    for (part = 3; part <= 7; part++) {
        conversation();
        left_forget();
        for (int i = 0; i < 5; i++) tell((const char *const[]){"c_hs", "s_hs", "c_ap", "s_ap", "res_master"}[i]);
        tell("shared");
        if (part == 3) tell("resumption");
        for (int i = 0; i < 4; i++) { // and what is made of them
            Buf b = get((const char *const[]){"c_hs", "s_hs", "c_ap", "s_ap"}[i]);
            u8 k[32];
            Aes a;
            expand_label(256, (u8 *)b.p, "key", NULL, 0, k, 16);
            aes_init(&a, k, 128);
            left_secret("round keys", a.rk, 176);
            expand_label(256, (u8 *)b.p, "finished", NULL, 0, k, 32);
            left_secret("finished", k, 32);
            buf_free(&b);
        }
        char what[40];
        snprintf(what, sizeof what, "section %d", part);
        left_case(what, conversation, NULL);
    }
    ticket_free(&first);
    printf("%d checks, %d failed; %d conversations, %d leave something\n", checks, failures, left_cases, left_bad);
    return failures || left_bad;
}
