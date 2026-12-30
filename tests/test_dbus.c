// uses: base/base.c sys/wire.c sys/dh.c crypto/hash.c crypto/aead.c
// D-Bus messages against those of other implementations, broken ones, random
// damage; and the Secret Service's key exchange against another library.
// Longer fuzzing: build/<you>/tests/dbus 60 (seconds)
#include "crypto/crypto.h"
#include "sys/dbus.h"
#include "sys/dh.h"

static int bad;
#define OK(x) ((x) ? 0 : (bad++, printf("line %d: %s\n", __LINE__, #x)))

static Buf unhex(const char *s) {
    Buf b = {0};
    for (; *s; s += 2) {
        unsigned v;
        sscanf(s, "%2x", &v);
        buf_ch(&b, (char)v);
    }
    return b;
}
static Msg *decode_hex(const char *s) {
    Buf b = unhex(s);
    Msg *m = msg_decode((u8 *)b.p, b.n);
    buf_free(&b);
    return m;
}

// Made by dbus-next (Python)
static const char call_hex[] =
        "6c01000174000000070000007400000001016f00060000002f612f625f31000002017300110000006f72672e6578616d706c652e4966616365000000"
        "000000000301730002000000446f00000000000006017300100000006f72672e6578616d706c652e446573740000000000000000080167000e79626e"
        "716975787464736f6761730000000000c800000001000000feffe8fd90eefeff00286bee00000000000efad5feffffff000008c5a1d8ccf900000000"
        "0000f83f13000000e183a4e1839de183a1e183a2e1839020e29c8900040000002f782f790005617b73767d0018000000010000006100000000000000"
        "000000000300000062636400";
static const char nested_hex[] =
        "6c0400019c000000090000004b00000001016f00020000002f730000000000000201730003000000612e620000000000030173000300000053696700"
        "000000000801670015617b73767d61286961792976612873617b73757d290000000000004800000000000000010000006b000261690000000c000000"
        "010000000200000003000000000000000100000065000428737629000000000001000000780001740000000000000000050000000000000018000000"
        "0000000001000000030000006162630000000000020000000000000002617300000000001c0000000000000001000000710000000c00000000000000"
        "010000007a00000001000000";
static const char error_hex[] =
        "6c03000109000000030000002f00000004017300110000006f72672e6578616d706c652e4572726f7200000000000000050175004d00000008016700"
        "01730000040000006e6f706500";
// Made by GLib, big-endian
static const char big_hex[] =
        "4204010100000070000000050000004401016f00000000022f730000000000000201730000000003612e6200000000000801670010796e7169757874"
        "6473617b73767d6267000000030173000000000353696700000000000100fffe00030000fffffffc00000005fffffffffffffffa0000000000000007"
        "3ff800000000000000000003686579000000002e00000000000000016e00016900000000fffffff7000000016c000261730000000000000e00000001"
        "7000000000000001710000000000000102616900";

static void test_read(void) {
    Msg *m = decode_hex(call_hex);
    OK(m);
    if (!m) return;
    OK(m->type == MSG_CALL && m->serial == 7 && !strcmp(m->path, "/a/b_1") && !strcmp(m->iface, "org.example.Iface") && !strcmp(m->member, "Do") &&
       !strcmp(m->dest, "org.example.Dest") && !strcmp(m->sig, "ybnqiuxtdsogas"));
    Rd r = msg_read(m), l;
    u8 y; bool b; i16 n; u16 q; i32 i; u32 u; i64 x; u64 t; double d;
    const char *s, *o, *g;
    OK(rd_get(&r, "ybnqiuxtdsog", &y, &b, &n, &q, &i, &u, &x, &t, &d, &s, &o, &g));
    OK(y == 200 && b && n == -2 && q == 65000 && i == -70000 && u == 4000000000u && x == -5000000000 && t == 18000000000000000000u && d == 1.5);
    OK(!strcmp(s, "ფოსტა ✉") && !strcmp(o, "/x/y") && !strcmp(g, "a{sv}"));
    OK(rd_into(&r, &l) && rd_get(&l, "s", &s) && !strcmp(s, "a") && rd_get(&l, "s", &s) && !*s && rd_get(&l, "s", &s) && !strcmp(s, "bcd") && !rd_more(&l) && !rd_more(&r));
    OK(!rd_get(&r, "s", &s) && r.bad); // reading on is an error, not a crash
    msg_free(m);

    OK((m = decode_hex(nested_hex)));
    r = msg_read(m);
    Rd dict, v, e;
    const u8 *p;
    size_t pn;
    OK(rd_into(&r, &dict) && rd_find(dict, "k", &v) && rd_into(&v, &l) && rd_get(&l, "i", &i) && i == 1 && rd_skip(&l) && rd_get(&l, "i", &i) && i == 3 && !rd_more(&l));
    OK(rd_find(dict, "e", &v) && rd_into(&v, &e) && rd_get(&e, "s", &s) && !strcmp(s, "x") && rd_into(&e, &v) && rd_get(&v, "t", &t) && t == 5);
    OK(!rd_find(dict, "zz", &v));
    OK(rd_into(&r, &l) && rd_into(&l, &e) && rd_get(&e, "i", &i) && rd_bytes(&e, &p, &pn) && pn == 3 && !memcmp(p, "abc", 3) && rd_skip(&l) && !rd_more(&l));
    OK(rd_skip(&r) && rd_into(&r, &l) && rd_into(&l, &e) && rd_get(&e, "s", &s) && !strcmp(s, "q") && rd_skip(&e) && !rd_more(&e) && !rd_more(&r));
    msg_free(m);

    OK((m = decode_hex(error_hex)) && m->type == MSG_ERROR && m->reply_to == 77 && !strcmp(m->error, "org.example.Error"));
    msg_free(m);

    OK((m = decode_hex(big_hex)) && m->swap && !strcmp(m->sig, "ynqiuxtdsa{sv}bg"));
    r = msg_read(m);
    OK(rd_get(&r, "ynqiuxtds", &y, &n, &q, &i, &u, &x, &t, &d, &s) && y == 1 && n == -2 && q == 3 && i == -4 && u == 5 && x == -6 && t == 7 && d == 1.5 && !strcmp(s, "hey"));
    OK(rd_into(&r, &dict) && rd_find(dict, "n", &v) && rd_get(&v, "i", &i) && i == -9 && rd_get(&r, "bg", &b, &g) && b && !strcmp(g, "ai"));
    msg_free(m);
}
static Msg *build_call(void) {
    Msg *m = msg_call("org.example.Dest", "/a/b_1", "org.example.Iface", "Do");
    msg_put(m, "ybnqiuxtdsogas", 200, 1, -2, 65000, -70000, 4000000000u, (i64)-5000000000, 18000000000000000000u, 1.5, "ფოსტა ✉", "/x/y", "a{sv}",
            (const char *const[]){"a", "", "bcd", NULL});
    return m;
}
static Msg *build_nested(void) {
    Msg *m = msg_signal("/s", "a.b", "Sig");
    msg_open_array(m, "{sv}");
    msg_open_struct(m, NULL);
    msg_put(m, "s", "k");
    msg_open_variant(m, "ai");
    msg_open_array(m, "i");
    msg_put(m, "iii", 1, 2, 3);
    msg_close(m); msg_close(m); msg_close(m);
    msg_open_struct(m, NULL);
    msg_put(m, "sv", "e", "(sv)", "x", "t", (u64)5);
    msg_close(m); msg_close(m);
    msg_open_array(m, "(iay)");
    msg_put(m, "(iay)(iay)", 1, "abc", (size_t)3, 2, "", (size_t)0);
    msg_close(m);
    msg_put(m, "v", "as", NULL);
    msg_open_array(m, "(sa{su})");
    msg_open_struct(m, NULL);
    msg_put(m, "s", "q");
    msg_open_array(m, "{su}");
    msg_open_struct(m, NULL);
    msg_put(m, "su", "z", 1u);
    msg_close(m); msg_close(m); msg_close(m); msg_close(m);
    return m;
}
static void same_body(Msg *m, const char *hex) {
    Msg *theirs = decode_hex(hex);
    Buf b = {0};
    OK(theirs && !strcmp(m->sig, theirs->sig) && m->body.n == theirs->body.n && !memcmp(m->body.p, theirs->body.p, m->body.n));
    OK(msg_encode(m, 42, &b));
    Msg *back = msg_decode((u8 *)b.p, b.n);
    OK(back && back->serial == 42 && back->type == m->type && str_eq(back->path, m->path) && str_eq(back->dest, m->dest) && !strcmp(back->sig, m->sig) &&
       back->body.n == m->body.n);
    buf_free(&b);
    msg_free(back);
    msg_free(theirs);
    msg_free(m);
}
static bool sendable(Msg *m) {
    Buf b = {0};
    bool ok = msg_encode(m, 1, &b);
    buf_free(&b);
    msg_free(m);
    return ok;
}
static void test_write(void) {
    same_body(build_call(), call_hex);
    same_body(build_nested(), nested_hex);
    Msg *m = msg_call("a.b", "/", "a.b", "C");
    msg_put(m, "s", "a\xff" "b"); // not UTF-8: mended
    Rd r = msg_read(m);
    const char *s;
    OK(rd_get(&r, "s", &s) && !strcmp(s, "a\xEF\xBF\xBD" "b"));
    OK(sendable(m));
    msg_put(m = msg_call("a.b", "/", "a.b", "C"), "o", "nopath");
    OK(!sendable(m));
    msg_open_array(m = msg_call("a.b", "/", "a.b", "C"), "s"); // not closed
    OK(!sendable(m));
    msg_open_array(m = msg_call("a.b", "/", "a.b", "C"), "s"); // not what was promised
    msg_put(m, "u", 77777u);
    msg_close(m);
    OK(!sendable(m));
    OK(!sendable(msg_call("a.b", "/x/", "a.b", "C")) && !sendable(msg_call("a.b", "/", "a.b", "C.d")) && !sendable(msg_call("a..b", "/", NULL, "C")));
    OK(sendable(msg_call(":1.2", "/", NULL, "C")));
    msg_close(m = msg_call("a.b", "/", "a.b", "C"));
    OK(!sendable(m));
}
static void test_names(void) {
    static const char *const good[] = {"", "a{sv}", "(i(as)v)", "aaaai", "a{s(iv)}", "a((so)(so)(so)iiassusau)"};
    static const char *const wrong[] = {"a", "()", "(i", "i)", "{sv}", "a{vs}", "a{s}", "a{ssi}", "a{sv", "z", "(", "a{(i)s}", ")"};
    for (int i = 0; i < COUNT(good); i++) OK(dbus_signature_ok(good[i], strlen(good[i])));
    for (int i = 0; i < COUNT(wrong); i++) OK(!dbus_signature_ok(wrong[i], strlen(wrong[i])));
    char deep[300];
    memset(deep, 'a', 300);
    deep[32] = 'i';
    OK(dbus_signature_ok(deep, 33));
    memset(deep, 'a', 300);
    deep[33] = 'i';
    OK(!dbus_signature_ok(deep, 34));
    memset(deep, '(', 33); deep[33] = 'i'; memset(deep + 34, ')', 33);
    OK(!dbus_signature_ok(deep, 67) && dbus_signature_ok(deep + 1, 65));
    memset(deep, 'i', 300);
    OK(dbus_signature_ok(deep, 255) && !dbus_signature_ok(deep, 256));
    OK(dbus_path_ok("/") && dbus_path_ok("/a_1/B") && !dbus_path_ok("") && !dbus_path_ok("a") && !dbus_path_ok("//") && !dbus_path_ok("/a/") && !dbus_path_ok("/a-b"));
    OK(dbus_name_ok(":1.42") && dbus_name_ok("a.b-c") && !dbus_name_ok("a") && !dbus_name_ok("a.1") && !dbus_name_ok(".a.b") && !dbus_name_ok("a.b.") && !dbus_name_ok(":"));
    OK(dbus_interface_ok("a.b") && !dbus_interface_ok("a.b-c") && !dbus_interface_ok("a") && dbus_member_ok("Do_1") && !dbus_member_ok("1") && !dbus_member_ok("a.b"));
}
static void set(Buf *b, size_t at, u8 v) { b->p[at] = (char)v; }
static void broken(const char *hex, size_t at, u8 v, int line) {
    Buf b = unhex(hex);
    set(&b, at, v);
    Msg *m = msg_decode((u8 *)b.p, b.n);
    if (m) bad++, printf("line %d: accepted\n", line);
    msg_free(m);
    buf_free(&b);
}
#define BROKEN(hex, at, v) broken(hex, at, v, __LINE__)
static void test_broken(void) {
    // "nope" in the error: body at 64, length word 64..67, text 68..71, NUL 72
    BROKEN(error_hex, 0, 'x'); BROKEN(error_hex, 1, 0); BROKEN(error_hex, 3, 2);
    BROKEN(error_hex, 4, 8); BROKEN(error_hex, 7, 0x7F); BROKEN(error_hex, 8, 0); BROKEN(error_hex, 15, 0xFF);
    BROKEN(error_hex, 64, 5); BROKEN(error_hex, 64, 3); BROKEN(error_hex, 67, 0xFF);
    BROKEN(error_hex, 69, 0); BROKEN(error_hex, 69, 0xFF); BROKEN(error_hex, 72, 1);
    for (size_t n = 0; n < sizeof error_hex / 2; n++) { // cut short anywhere
        Buf b = unhex(error_hex);
        Msg *m = msg_decode((u8 *)b.p, n);
        OK(!m);
        buf_free(&b);
    }
    // Variants in variants, deeper than allowed
    for (int deep = 60; deep < 70; deep++) {
        Msg *m = msg_call("a.b", "/", "a.b", "C");
        snprintf(m->sig, sizeof m->sig, "v");
        for (int i = 0; i < deep; i++) buf_add(&m->body, "\1v", 3);
        buf_add(&m->body, "\1y\0x", 4);
        OK(sendable(m) == (deep + 2 <= MSG_MAX_DEPTH));
    }
}

// Reads everything there is; what the check has passed must read without a complaint
static size_t walk(Rd r, int depth) {
    size_t n = 0;
    if (depth > 70) { bad++; return 0; }
    while (rd_more(&r)) {
        char t = rd_type(&r), one[2] = {t};
        Rd sub;
        union { u8 y; bool b; u16 q; u32 u; u64 t; double d; const char *s; } v;
        if (strchr("av({", t)) {
            if (!rd_into(&r, &sub)) break;
            n += walk(sub, depth + 1);
        } else {
            if (!rd_get(&r, one, &v)) break;
            if (strchr("sog", t)) n += strlen(v.s);
        }
        n++;
    }
    OK(!r.bad);
    return n;
}
static u32 seed = 1;
static u32 rnd(u32 n) { seed = seed * 1664525 + 1013904223; return (seed >> 8) % n; }
static void fuzz(double seconds) {
    const char *const from[] = {call_hex, nested_hex, error_hex, big_hex};
    int tried = 0, passed = 0;
    for (double end = now_s() + seconds; now_s() < end;)
        for (int k = 0; k < 500; k++, tried++) {
            Buf b = unhex(from[rnd(4)]);
            for (u32 i = 0, n = 1 + rnd(4); i < n; i++) {
                size_t at = rnd((u32)b.n);
                switch (rnd(5)) {
                case 0: b.p[at] ^= (char)(1 << rnd(8)); break;
                case 1: b.p[at] = (char)rnd(256); break;
                case 2: b.p[at] = "ybnqiuxtdsogahv(){}"[rnd(19)]; break;
                case 3: b.p[at] = (char)rnd(12); break;
                case 4: { // a piece copied over another; the lengths no longer fit
                    size_t to = rnd((u32)b.n), len = rnd(24);
                    len = MIN(len, b.n - MAX(at, to));
                    memmove(b.p + to, b.p + at, len);
                }
                }
            }
            // An exact block, so that a read past the end is seen
            u8 *exact = xmalloc(b.n);
            memcpy(exact, b.p, b.n);
            Msg *m = msg_decode(exact, b.n);
            free(exact);
            if (m) {
                passed++;
                walk(msg_read(m), 0);
                Buf again = {0};
                for (int i = 0; i < m->nfds; i++) m->fds[i] = -1;
                if (!m->swap) OK(msg_encode(m, 1, &again));
                buf_free(&again);
            }
            msg_free(m);
            buf_free(&b);
        }
    printf("fuzz: %d messages, %d still valid\n", tried, passed);
    OK(passed > 10 && passed < tried);
}

static void test_dh(void) {
    // Python's integers and the cryptography package
    Buf a = unhex("3fd4235992edcf451a1afe878b33e968617959ce3f1f65a8de5271007814e8a25f2dd97f1cfb10f62827688de6a16a3b0d464138a62332553fc1ea36"
        "f17fd374c6a5387777330bdbd7210dff076ce2ef87b0b125ec1d7da0a6eb8c9ebd69fe29d76d4330f1446beab0c11fdecb91ce375bc8fbbcbde5c099"
        "4164d8399f767c45"), pub = unhex("ef4c712832a0f2a6bc5d6608907dae58cf0fa62f31fe4baec6d14771e33aa2532040b7b0131cddeab471e52a2f12fea05c1f79e4370926a8ddf3ca2a"
        "7f84504b37d62149e2fdc6e12b3127e6e33b9b59be740954837334763a892ef3b1706f6f8396cccff9e72608208d00880ed7c2d12adbc972c28c95cf"
        "5111472c74b38f1c"), peer = unhex("0e96b8e7eed6e28fbb045ef5ef99191a7de23f230eb7db5d6e7e86382ed5141966364eb8f85b0d94021ec4e8f126dd58d109969e056b20d86e4ce669"
        "f5ff6c97da2a9f0feaf78f5318f26f2519c58c32768ed55ebb0a2f54d914366275f35040c47c71d8d05691ed378b38370b08ec6336d61c3694b85f79"
        "c22a53d73b8ae22b"), key = unhex("83dcca1a514476b67d30fc841bf57c1e");
    u8 out[128], two[128] = {[127] = 2}, k[16];
    dh_power(out, two, (u8 *)a.p);
    OK(!memcmp(out, pub.p, 128));
    OK(dh_finish(k, (u8 *)a.p, (u8 *)peer.p, 128) && !memcmp(k, key.p, 16));
    u8 s1[128], p1[128], s2[128], p2[128], k1[16], k2[16];
    dh_start(s1, p1);
    dh_start(s2, p2);
    OK(dh_finish(k1, s1, p2, 128) && dh_finish(k2, s2, p1, 128) && !memcmp(k1, k2, 16));
    u8 one[128] = {[127] = 1}, all[128];
    memset(all, 255, 128);
    OK(!dh_finish(k, s1, one, 128) && !dh_finish(k, s1, all, 128) && !dh_finish(k, s1, one, 127) && !dh_finish(k, s1, two, 0));
    buf_free(&a); buf_free(&pub); buf_free(&peer); buf_free(&key);
    // NIST SP 800-38A, F.2.1, first block; and lengths around a block
    Buf nk = unhex("2b7e151628aed2a6abf7158809cf4f3c"), iv = unhex("000102030405060708090a0b0c0d0e0f"), t = unhex("6bc1bee22e409f96e93d7e117393172a"), c = {0},
        want = unhex("7649abac8119b246cee98e9b12e9197d");
    cbc_seal((u8 *)nk.p, (u8 *)iv.p, t.p, 16, &c);
    OK(c.n == 32 && !memcmp(c.p, want.p, 16));
    for (size_t n = 0; n < 40; n++) {
        Buf x = {0}, y = {0};
        cbc_seal(k1, k2, p1, n, &x);
        OK(x.n == n / 16 * 16 + 16 && cbc_open(k1, k2, (u8 *)x.p, x.n, &y) && y.n == n && !memcmp(y.n ? y.p : "", p1, n));
        OK(!cbc_open(k1, k2, (u8 *)x.p, x.n - 1, &y));
        buf_free(&x); buf_free(&y);
    }
    buf_free(&nk); buf_free(&iv); buf_free(&t); buf_free(&c); buf_free(&want);
}

int main(int argc, char **argv) {
    test_names();
    test_read();
    test_write();
    test_broken();
    test_dh();
    fuzz(argc > 1 ? atof(argv[1]) : 0.5);
    printf(bad ? "%d failed\n" : "ok\n", bad);
    return bad != 0;
}
