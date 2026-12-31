// uses: base/base.c mail/parts.c mail/plain.c crypto/*.c draw/inflate.c pim/smime*.c pim/pgp*.c pim/mime*.c pim/charset.c sys/box.c sys/box_lock.c
// Lists of withdrawn certificates: made by openssl and by hand, good ones and hostile ones, read in a real box; when one is fetched and
// when not; and what comes of it for a signature and for whoever wants to encrypt.
#include "net/pki.h"
#include "pim/pgp_mail.h"
#include "pim/smime_int.h"
#include "steady.h"
#include "sys/box.h"
#include "sys/sys.h"
#include <pthread.h>

Mime *mime_foreign(const char *p, size_t n, Email **mail) { (void)mail; return mime_parse(p, n); }
static struct { char name[100], value[100]; } secrets[16];
static int n_secrets;
char *secret_get(const char *a, const char *k) { (void)k; for (int i = n_secrets; i--;) if (str_eq(secrets[i].name, a)) return xstrdup(secrets[i].value); return NULL; }
char *secret_read(const char *a, const char *k, SecretStatus *is) { char *s = secret_get(a, k); if (is) *is = s ? SECRET_READ : SECRET_ABSENT; return s; }
bool secret_set(const char *a, const char *k, const char *v) { (void)k; snprintf(secrets[n_secrets].name, 100, "%s", a); snprintf(secrets[n_secrets++].value, 100, "%s", v); return true; }
void secret_del(const char *a, const char *k) { (void)a, (void)k; }

// ── The web and the disk, played ────────────────────────────────
typedef bool (*CameFn)(const void *p, size_t n, const void *about, size_t about_n);
static struct { char key[65]; Buf b; } disk[16];
static int on_disk, asked, news, puts_;
static bool full;                 // the disk takes nothing
static char last_urls[4000];
static Buf answers[2];            // what the web gives: one after the other for each address
static bool slow;                 // it comes only with arrive()
static CameFn wait_fn; static Buf wait_about;
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static bool d_get(const char *key, Buf *out) { bool ok = false; pthread_mutex_lock(&mu); for (int i = 0; i < on_disk; i++) if (str_eq(disk[i].key, key)) { buf_add(out, disk[i].b.p, disk[i].b.n); ok = true; } pthread_mutex_unlock(&mu); return ok; }
static bool d_put(const char *key, const void *p, size_t n) {
    if (full) return false;
    pthread_mutex_lock(&mu);
    int i = 0;
    while (i < on_disk && !str_eq(disk[i].key, key)) i++;
    if (i == on_disk) on_disk++;
    snprintf(disk[i].key, 65, "%s", key);
    disk[i].b.n = 0;
    buf_add(&disk[i].b, p, n);
    puts_++;
    pthread_mutex_unlock(&mu);
    return true;
}
static void give(CameFn fn, const void *about, size_t n) { // as list_run in mail/jmap_blob.c
    bool used = false;
    for (int i = 0; i < 2 && !used; i++) if (answers[i].n) used = fn(answers[i].p, answers[i].n, about, n);
    if (!used) fn(NULL, 0, about, n);
}
static void d_fetch(const char *urls, const void *about, size_t n, CameFn fn) {
    asked++;
    snprintf(last_urls, sizeof last_urls, "%s", urls);
    if (slow) { wait_fn = fn; wait_about.n = 0; buf_add(&wait_about, about, n); } else give(fn, about, n);
}
static void arrive(void) { CameFn fn = wait_fn; wait_fn = NULL; if (fn) give(fn, wait_about.p, wait_about.n); }
static void d_news(void) { __atomic_add_fetch(&news, 1, __ATOMIC_SEQ_CST); }
static const ListStore WEB = {d_get, d_put, d_fetch, d_news};
static void anew(void) { // as after a start: what was on the disk stays
    smime_lists_store(NULL);
    smime_lists_store(&WEB);
    asked = news = 0, slow = false;
}
static void web_gives(Buf *one, Buf *two) { for (int i = 0; i < 2; i++) { Buf *b = i ? two : one; answers[i].n = 0; if (b) buf_add(&answers[i], b->p, b->n); } }
static void nothing_kept(void) { on_disk = 0; anew(); }

// ── By hand: what a list may say ────────────────────────────────
#define HERE "http://crl.example.test/a.crl"
static Key rootk, caw, leafk, other;
static Buf root, ca, leaf, second;
static Withdrawn look(const Buf *of) {
    Der chain[] = {{(u8 *)of->p, of->n}, {(u8 *)ca.p, ca.n}}, path[CERT_PATH];
    int why, steps;
    const char *no = cert_check_path(chain, 2, time(NULL), &why, path, &steps);
    CHECK(!no && steps == 3, "%s %d", no ? no : "", steps);
    return smime_list_look(path, steps);
}
enum { FLIP = 1, CUT = 2, TAIL = 4, WRONG = 8, PEM = 16 };
static void by_hand(void) {
    enum { H = 3600 };
    #define OF .issuer = "CA", .by = &caw, .from = -H, .to = 24 * H
    #define GONE .gone = {{&leaf, 1, -2 * H}}
    const struct { const char *what; Crl list; ListSays is; int reason, how; } T[] = {
        {"nobody is on it", {OF}, LIST_GOOD},
        {"it is on it", {OF, GONE}, LIST_WITHDRAWN, 1},
        {"as PEM", {OF, GONE}, LIST_WITHDRAWN, 1, PEM},
        {"somebody else is on it", {OF, .gone = {{&second, 1, -H}}}, LIST_GOOD},
        {"it among others, not in order", {OF, .gone = {{&second, 1, -H}, {&leaf, 4, -H}, {&ca, 0, -H}}}, LIST_WITHDRAWN, 4},
        {"without a reason", {OF, .gone = {{&leaf, -1, -H}}}, LIST_WITHDRAWN, 0},
        {"on hold", {OF, .gone = {{&leaf, 6, -H}}}, LIST_WITHDRAWN, 6},
        {"taken off the list, which only a delta can say", {OF, .gone = {{&leaf, 8, -H}}}, LIST_GOOD},
        {"for this place", {OF, .place = HERE}, LIST_GOOD},
        {"for this place among others", {OF, .place = "ldap://x/y " HERE}, LIST_GOOD},
        {"for another place", {OF, .place = "http://crl.example.test/b.crl"}, LIST_UNSURE},
        {"for people only", {OF, .people = true, GONE}, LIST_WITHDRAWN, 1},
        {"for authorities only", {OF, .authorities = true}, LIST_UNSURE},
        {"for authorities only, and names it", {OF, .authorities = true, GONE}, LIST_UNSURE},
        {"for people and for authorities only", {OF, .authorities = true, .people = true}, LIST_UNSURE},
        {"for attributes", {OF, .attributes = true}, LIST_UNSURE},
        {"only some reasons, not on it", {OF, .partly = true}, LIST_UNSURE},
        {"only some reasons, on it", {OF, .partly = true, GONE}, LIST_WITHDRAWN, 1},
        {"indirect", {OF, .indirect = true, GONE}, LIST_UNSURE},
        {"an entry of another issuer", {OF, .gone = {{&second, 1, -H, 29}}}, LIST_UNSURE},
        {"an entry with an unknown rule", {OF, .gone = {{&second, 1, -H, 98}}}, LIST_UNSURE},
        {"a delta", {OF, .delta = true}, LIST_UNSURE},
        {"named by a part of the issuer's name", {OF, .relative = true}, LIST_UNSURE},
        {"an unknown rule", {OF, .unknown_critical = true}, LIST_UNSURE},
        {"an unknown remark", {OF, .unknown = true}, LIST_GOOD},
        {"an extension twice", {OF, .twice = true}, LIST_UNSURE},
        {"version 1", {OF, .v1 = true, .gone = {{&second, -1, -H}}}, LIST_GOOD},
        {"version 1, and it is on it", {OF, .v1 = true, .gone = {{&leaf, -1, -H}}}, LIST_WITHDRAWN},
        {"version 1 that says more than it can", {OF, .v1 = true, GONE}, LIST_UNSURE},
        {"without an end", {OF, .endless = true}, LIST_UNSURE},
        {"signed by somebody else", {.issuer = "CA", .by = &other, .from = -H, .to = H}, LIST_UNSURE},
        {"of somebody else, signed with the right key", {.issuer = "Root", .by = &caw, .from = -H, .to = H}, LIST_UNSURE},
        {"changed", {OF, GONE}, LIST_UNSURE, 0, FLIP},
        {"cut", {OF, GONE}, LIST_UNSURE, 0, CUT},
        {"with something behind it", {OF}, LIST_UNSURE, 0, TAIL},
        {"something else altogether", {OF}, LIST_UNSURE, 0, WRONG},
        {"out of date", {.issuer = "CA", .by = &caw, .from = -9 * H, .to = -H}, LIST_UNSURE},
        {"out of date, but it is on it", {.issuer = "CA", .by = &caw, .from = -9 * H, .to = -H, GONE}, LIST_WITHDRAWN, 1},
        {"out of date, and it was on hold", {.issuer = "CA", .by = &caw, .from = -9 * H, .to = -H, .gone = {{&leaf, 6, -H}}}, LIST_UNSURE},
        {"from the future", {.issuer = "CA", .by = &caw, .from = 9 * H, .to = 99 * H}, LIST_UNSURE},
        {"ends before it begins", {.issuer = "CA", .by = &caw, .from = H / 60, .to = -H}, LIST_UNSURE},
    };
    for (int i = 0; i < COUNT(T); i++) {
        nothing_kept();
        Buf l = crl_make(&T[i].list);
        if (T[i].how & FLIP) l.p[60] ^= 1;
        if (T[i].how & CUT) l.n -= 5;
        if (T[i].how & TAIL) buf_str(&l, "x");
        if (T[i].how & WRONG) l.n = 0, buf_str(&l, "<html>Not found</html>");
        if (T[i].how & PEM) {
            Buf pem = {0};
            buf_str(&pem, "-----BEGIN X509 CRL-----\n");
            base64_encode(l.p, l.n, false, &pem);
            buf_str(&pem, "\n-----END X509 CRL-----\n");
            buf_free(&l);
            l = pem;
        }
        web_gives(&l, NULL);
        const Withdrawn w = look(&leaf);
        CHECK(w.is == T[i].is && w.reason == T[i].reason && asked == 1 && news == 1 && !*w.authority, "%s: %d, reason %d, asked %d", T[i].what, w.is, w.reason, asked);
        CHECK(w.is != LIST_UNSURE || *smime_list_why(&w), "%s", T[i].what);
        // At once again, and after a new start: nobody is asked again for what is here, or was tried just now
        CHECK(look(&leaf).is == T[i].is && asked == 1, "%s, again: %d", T[i].what, asked);
        if (T[i].is == LIST_GOOD) { anew(); CHECK(look(&leaf).is == LIST_GOOD && !asked, "%s, from the disk", T[i].what); }
        // Nothing may hang on where it was damaged: no list that was changed or cut anywhere says anything
        if (i == 1) for (size_t k = 0; k < l.n; k += 7) {
            Cert c;
            Der tbs;
            CHECK(cert_parse((u8 *)ca.p, ca.n, &c));
            l.p[k] ^= 0x20;
            CHECK(!crl_signed((Der){(u8 *)l.p, l.n}, &c, &tbs), "%zu", k);
            l.p[k] ^= 0x20;
            CHECK(!crl_signed((Der){(u8 *)l.p, k}, &c, &tbs), "%zu", k);
        }
        buf_free(&l);
    }
}
// Whether one is fetched at all, from where, and how often
static void when_asked(void) {
    Buf good = crl_make(&(Crl){.issuer = "CA", .by = &caw, .from = -3600, .to = 3600}), bad = {0};
    buf_str(&bad, "nonsense");
    #define FROM(...) cert_make(&(Spec){.subject = "x", .issuer = "CA", .key = &leafk, .by = &caw, .san = "@x@x.test", .eku = "m", __VA_ARGS__})
    const struct { const char *what; Buf c; int asked; ListSays is; const char *urls; } T[] = {
        {"no place is named", FROM(.place = NULL), 0, LIST_NOWHERE, ""},
        {"only by ldap", FROM(.place = "ldap://crl.example.test/cn=x file:///etc/passwd ftp://a.test/b"), 0, LIST_NOWHERE, ""},
        {"two addresses of one place", FROM(.place = "ldap://a.test/b http://a.test/1 https://a.test/2"), 1, LIST_GOOD, "http://a.test/1\nhttps://a.test/2"},
        {"the first place will do", FROM(.place = "http://a.test/1|http://a.test/2"), 1, LIST_GOOD, "http://a.test/1"},
        {"an address with a line end in it", FROM(.place = "http://a.test/1\nhttp://b.test/"), 0, LIST_NOWHERE, ""},
        {"it has expired", FROM(.place = HERE, .from = -9, .to = -1), 0, LIST_OVER, ""},
    };
    Buf chain[2] = {{0}, ca};
    for (int i = 0; i < COUNT(T); i++) {
        nothing_kept();
        web_gives(&bad, &good); // the first address gives nonsense, the second the list
        last_urls[0] = 0;
        chain[0] = T[i].c;
        Der path[3] = {{(u8 *)chain[0].p, chain[0].n}, {(u8 *)ca.p, ca.n}, {(u8 *)root.p, root.n}};
        const Withdrawn w = smime_list_look(path, 3);
        CHECK(w.is == T[i].is && asked == T[i].asked && str_eq(last_urls, T[i].urls), "%s: %d, asked %d, %s", T[i].what, w.is, asked, last_urls);
        buf_free(&chain[0]);
    }
    // Two places, and the first has nothing: then the second
    Buf two = FROM(.place = "http://a.test/1|http://a.test/2");
    Der path[3] = {{(u8 *)two.p, two.n}, {(u8 *)ca.p, ca.n}, {(u8 *)root.p, root.n}};
    nothing_kept();
    slow = true;
    web_gives(NULL, NULL);
    CHECK(smime_list_look(path, 3).is == LIST_COMING && asked == 1 && str_eq(last_urls, "http://a.test/1"));
    CHECK(smime_list_look(path, 3).is == LIST_COMING && asked == 1); // it is on its way
    arrive();
    CHECK(asked == 2 && str_eq(last_urls, "http://a.test/2"), "%d %s", asked, last_urls);
    web_gives(&good, NULL);
    arrive();
    CHECK(smime_list_look(path, 3).is == LIST_GOOD && asked == 2);
    // The person does not want it: nobody is asked, but what is here counts. And when she wants it after all
    nothing_kept();
    smime_lists_allow(false);
    CHECK(look(&leaf).is == LIST_OFF && !asked);
    smime_lists_allow(true);
    CHECK(HAPPENS(__atomic_load_n(&news, __ATOMIC_SEQ_CST)) && look(&leaf).is == LIST_GOOD && asked == 1, "%d", asked);
    smime_lists_allow(false);
    anew();
    CHECK(look(&leaf).is == LIST_GOOD && !asked);
    smime_lists_allow(true);
    // The disk takes nothing: for this run it holds
    nothing_kept();
    full = true;
    CHECK(look(&leaf).is == LIST_GOOD && look(&leaf).is == LIST_GOOD && asked == 1 && !on_disk);
    full = false;
    // Nobody has lent a store: nothing is known and nobody asked
    smime_lists_store(NULL);
    CHECK(look(&leaf).is == LIST_NONE);
    // What lies on the disk is believed no more than a box
    nothing_kept();
    look(&leaf);
    for (int i = 0; i < 40; i++) {
        disk[0].b.p[i % 32] ^= (char)(1 << i % 8);
        anew();
        look(&leaf);
    }
    // The authority itself was withdrawn, by the one above it
    Buf up = cert_make(&(Spec){.subject = "CA", .issuer = "Root", .key = &caw, .by = &rootk, .ca = true, .ku = KU_CERTS | KU_CRL, .place = "http://root.test/r"});
    Buf gone = crl_make(&(Crl){.issuer = "Root", .by = &rootk, .from = -60, .to = 3600, .gone = {{&up, 2, -60}}});
    path[0] = (Der){(u8 *)leaf.p, leaf.n}, path[1] = (Der){(u8 *)up.p, up.n};
    nothing_kept();
    web_gives(&good, &gone);
    Withdrawn w = smime_list_look(path, 3);
    CHECK(w.is == LIST_WITHDRAWN && str_eq(w.authority, "CA") && w.reason == 2 && asked == 2, "%d %s %d", w.is, w.authority, asked);
    // An authority that may not sign lists
    Buf mute = cert_make(&(Spec){.subject = "CA", .issuer = "Root", .key = &caw, .by = &rootk, .ca = true, .ku = KU_CERTS});
    Cert c;
    Der tbs;
    CHECK(cert_parse((u8 *)mute.p, mute.n, &c) && !crl_signed((Der){(u8 *)good.p, good.n}, &c, &tbs) && cert_parse((u8 *)ca.p, ca.n, &c) && crl_signed((Der){(u8 *)good.p, good.n}, &c, &tbs));
    buf_free(&good), buf_free(&bad), buf_free(&two), buf_free(&up), buf_free(&gone), buf_free(&mute);
}
// Every entry of a long list is found, and none beside them; and it does not take long
static void long_one(void) {
    enum { N = 300000 };
    Buf t = {0};
    size_t a = der_open(&t, 0x30), alg, l;
    PUT(&t, 2, "\x01");
    alg = der_open(&t, 0x30); PUT(&t, 6, "\x2b\x65\x70"); der_close(&t, alg);
    der_name(&t, "CA");
    der_time(&t, time(NULL) - 60), der_time(&t, time(NULL) + 3600);
    Buf in = {0};
    for (u32 i = 0; i < N; i++) {
        const u32 s = i * 2654435761u | 1; // all different, in no order
        u8 e[] = {0x30, 0x15, 2, 4, (u8)(s >> 24 & 0x3F) | 0x40, (u8)(s >> 16), (u8)(s >> 8), (u8)s, 0x17, 13, '2', '6', '0', '1', '0', '2', '0', '3', '0', '4', '0', '5', 'Z'};
        buf_add(&in, e, sizeof e);
    }
    l = der_open(&t, 0x30); buf_add(&t, in.p, in.n); der_close(&t, l);
    der_close(&t, a);
    Buf name = {0}, job = {0}, out = {0};
    der_name(&name, "CA");
    buf_add(&job, (u32[]){(u32)name.n, 0}, 8), buf_add(&job, name.p, name.n), buf_add(&job, t.p, t.n);
    const double from = work_s();
    box_do_crl((u8 *)job.p, job.n, &out);
    CHECK(out.n == 32 + 32ul * N, "%zu", out.n);
    CHECK(work_s() - from < 2 * tired(), "%.2f s", work_s() - from);
    for (u32 i = 32; i + 64 <= out.n; i += 32) if (memcmp(out.p + i, out.p + i + 32, 22) > 0) { CHECK(false, "not in order at %u", i); break; }
    // Whatever stands before it, in any length: no answer, and no reading beyond the end
    for (u32 i = 0; i < 40; i++) { Buf o = {0}; box_do_crl((u8 *)job.p, i, &o); CHECK(!o.n); u32 was[2]; memcpy(was, job.p, 8); memcpy(job.p, (u32[]){i % 2 ? UINT32_MAX : (u32)job.n - i, i * 999}, 8); box_do_crl((u8 *)job.p, 300, &o); CHECK(!o.n); memcpy(job.p, was, 8); buf_free(&o); }
    buf_free(&t), buf_free(&in), buf_free(&name), buf_free(&job), buf_free(&out);
}

// ── Lists and letters of openssl ────────────────────────────────
static int sh(const char *fmt, ...) {
    char cmd[3000];
    int n = snprintf(cmd, sizeof cmd, "cd %s/o && exec 2>>log && ", work);
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(cmd + n, sizeof cmd - (size_t)n, fmt, ap);
    va_end(ap);
    return system(cmd);
}
static Buf file(const char *name) { char p[300]; Buf b = {0}; snprintf(p, sizeof p, "%s/o/%s", work, name); buf_add(&b, "", 0); read_file(p, &b); return b; }
static CryptoResult opened(const char *name) {
    Buf b = file(name);
    CryptoResult r;
    Mime *m = mime_parse(b.p, b.n);
    smime_open(m, NULL, &r);
    mime_free(m);
    buf_free(&b), buf_free(&r.plain);
    return r;
}
static Buf openssl_list(const char *reason, i64 when, bool pem) { // reason NULL: nobody is on it
    char line[200], at[20], p[300];
    struct tm tm;
    gmtime_r(&(time_t){(time_t)(time(NULL) + when)}, &tm);
    strftime(at, sizeof at, "%y%m%d%H%M%SZ", &tm);
    snprintf(line, sizeof line, "%s\t490101000000Z\t%s%s%s\t1234567890ABCDEF\tunknown\t/CN=Eka\n", reason ? "R" : "V", reason ? at : "", reason && *reason ? "," : "", reason ? reason : "");
    snprintf(p, sizeof p, "%s/o/index.txt", work);
    write_file(p, line, strlen(line), 0600);
    CHECK(!sh("openssl ca -config cnf -gencrl -crldays 7 -out l.pem && openssl crl -in l.pem -outform DER -out l.der"));
    return file(pem ? "l.pem" : "l.der");
}
static void with_openssl(void) {
    if (system("openssl version >/dev/null 2>&1")) { puts("no openssl here: its lists and letters are left out"); return; }
    char p[300], err[CRYPT_ERR], name[256];
    snprintf(p, sizeof p, "%s/o", work);
    make_dirs(p);
    snprintf(p, sizeof p, "%s/o/cnf", work);
    static const char cnf[] = "[ca]\ndefault_ca=me\n[me]\ndatabase=index.txt\ncertificate=ca.crt\nprivate_key=ca.key\ndefault_md=sha256\ncrlnumber=no\ncrl_extensions=lx\n[lx]\nauthorityKeyIdentifier=keyid\n"
                              "[req]\ndistinguished_name=d\n[d]\n[top]\nbasicConstraints=critical,CA:TRUE\nkeyUsage=critical,keyCertSign,cRLSign\nsubjectKeyIdentifier=hash\n"
                              "[leaf]\nbasicConstraints=critical,CA:FALSE\nextendedKeyUsage=emailProtection\nsubjectKeyIdentifier=hash\nauthorityKeyIdentifier=keyid\nsubjectAltName=email:eka@x.test\ncrlDistributionPoints=URI:" HERE "\n";
    write_file(p, cnf, sizeof cnf - 1, 0600);
    static const char *const kinds[] = {"rsa:2048", "ec -pkeyopt ec_paramgen_curve:P-256", "ec -pkeyopt ec_paramgen_curve:P-384", "ed25519"};
    for (int k = 0; k < COUNT(kinds); k++) {
        const bool all = k == 1; // the root that the system knows; the others only show that their lists are read
        CHECK(!sh("echo 01 >no; openssl req -x509 -newkey %s -nodes -keyout ca.key -out ca.crt -days 900 -subj '/O=Test/CN=Lists %d' -config cnf -extensions top", kinds[k], k));
        if (k == 3) CHECK(!sh("sed -i s/=sha256/=null/ cnf"));
        Buf l = openssl_list("superseded", -60, false), pem = file("ca.crt"), der = {0};
        const char *at = pem.p;
        Cert issuer;
        Der tbs;
        CHECK(pem_next(&at, pem.p + pem.n, "CERTIFICATE", &der) && cert_parse((u8 *)der.p, der.n, &issuer) && crl_signed((Der){(u8 *)l.p, l.n}, &issuer, &tbs), "%s", kinds[k]);
        if (all) { char q[300]; snprintf(q, sizeof q, "%s/roots.pem", work); Buf r = {0}; read_file(q, &r); buf_add(&r, pem.p, pem.n); write_file(q, r.p, r.n, 0600); buf_free(&r); sh("cp ca.crt keep.crt; cp ca.key keep.key"); }
        buf_free(&l), buf_free(&pem), buf_free(&der);
    }
    CHECK(!sh("sed -i s/=null/=sha256/ cnf; cp keep.crt ca.crt; cp keep.key ca.key; openssl req -new -newkey rsa:2048 -nodes -keyout e.key -out e.csr -subj /CN=Eka -config cnf"
              " && openssl x509 -req -in e.csr -CA ca.crt -CAkey ca.key -set_serial 0x1234567890ABCDEF -out e.crt -days 300 -extfile cnf -extensions leaf"
              " && printf 'Content-Type: text/plain\\r\\n\\r\\nHello\\r\\n' >part && { printf 'From: Eka <eka@x.test>\\r\\n'; openssl cms -sign -binary -signer e.crt -inkey e.key -in part; } >now.eml"
              " && { printf 'From: Eka <eka@x.test>\\r\\n'; openssl cms -sign -binary -noattr -signer e.crt -inkey e.key -in part; } >undated.eml"));
    const struct { const char *reason; i64 when; const char *letter; SigState sig; const char *says; } T[] = { // the letters were signed just now
        {NULL, 0, "now.eml", SIG_GOOD, NULL},
        {"superseded", 7200, "now.eml", SIG_GOOD, "still counts"}, {"cessationOfOperation", 7200, "now.eml", SIG_GOOD, "still counts"}, {"affiliationChanged", 7200, "now.eml", SIG_GOOD, "still counts"},
        {"superseded", -7200, "now.eml", SIG_UNTRUSTED, "does not bear an earlier date"}, {"superseded", 7200, "undated.eml", SIG_UNTRUSTED, "does not bear an earlier date"},
        {"keyCompromise", 7200, "now.eml", SIG_UNTRUSTED, "could write any date"}, {"CACompromise", 7200, "now.eml", SIG_UNTRUSTED, "could write any date"}, {"", 7200, "now.eml", SIG_UNTRUSTED, "could write any date"},
        {"unspecified", 7200, "now.eml", SIG_UNTRUSTED, "could write any date"}, {"keyCompromise", -7200, "now.eml", SIG_UNTRUSTED, "does not bear an earlier date"},
        {"holdInstruction,holdInstructionReject", 7200, "now.eml", SIG_UNTRUSTED, "may be lifted"},
    };
    i64 when;
    for (int i = 0; i < COUNT(T); i++) for (int late = 0; late < 2; late++) { // the list is here at once; or it comes when the letter is open already
        Buf l = openssl_list(T[i].reason, T[i].when, i & 1);
        nothing_kept();
        web_gives(&l, NULL);
        slow = late;
        CertInfo had;
        if (late && smime_certs(&had, 1)) CHECK(smime_delete(had.fingerprint, false)); // what was found out about it goes too
        CryptoResult r = opened(T[i].letter);
        if (late) {
            CHECK(r.sig == SIG_GOOD && r.list.is == LIST_COMING && !r.error[0] && smime_has("eka@x.test", false));
            arrive();
            CHECK(news == 1);
            smime_look_again(&r);
        }
        CHECK(r.sig == T[i].sig && (T[i].says ? strstr(r.error, T[i].says) && strstr(r.error, "withdrawn by its issuer on") && r.list.is == LIST_WITHDRAWN : !r.error[0] && r.list.is == LIST_GOOD) &&
              (r.why == WHY_WITHDRAWN) == !!T[i].says, "%s %lld %d: %d, list %d (%s), %s", T[i].reason ? T[i].reason : "none", (long long)T[i].when, late, r.sig, r.list.is, smime_list_why(&r.list), r.error);
        // To encrypt
        Buf out = {0};
        const bool may = !T[i].reason;
        if (late) {
            CHECK(smime_has("eka@x.test", false) == may && smime_withdrawn("eka@x.test", name, &when) == !may, "%s", T[i].reason ? T[i].reason : "none");
            CHECK(smime_encrypt("x", 1, (const char *const[]){"eka@x.test", NULL}, &out, err) == may && (may || (!out.n && strstr(err, "was withdrawn by its issuer on"))), "%s", err);
            // Also after a start without a line and without the list
            nothing_kept();
            web_gives(NULL, NULL);
            CHECK(smime_has("eka@x.test", false) == may);
            CertInfo k[4];
            CHECK(smime_certs(k, 4) == 1 && !k[0].withdrawn == may);
            // A later list that does not name it any more, as after a hold: then it is good again
            Buf clean = openssl_list(NULL, 0, false);
            nothing_kept();
            web_gives(&clean, NULL);
            r = opened("now.eml");
            CHECK(r.sig == SIG_GOOD && r.list.is == LIST_GOOD && smime_has("eka@x.test", false), "%d %d %s", r.sig, r.list.is, smime_list_why(&r.list));
            buf_free(&clean);
        }
        buf_free(&out), buf_free(&l);
    }
    // It could not be loaded: the letter is as good as before, and says so. Tried once, not at every letter
    nothing_kept();
    web_gives(NULL, NULL);
    CryptoResult r = opened("now.eml");
    CHECK(r.sig == SIG_GOOD && !r.error[0] && r.list.is == LIST_UNSURE && strstr(smime_list_why(&r.list), "could not be loaded") && asked == 1);
    opened("now.eml"), opened("now.eml");
    CHECK(asked == 1 && smime_has("eka@x.test", false));
    // From the compose window, with nothing looked up yet: the question goes out behind it, and once
    Buf l = openssl_list("keyCompromise", -60, false);
    nothing_kept();
    web_gives(&l, NULL);
    smime_has("eka@x.test", false);
    CHECK(HAPPENS(!smime_has("eka@x.test", false)) && asked == 1);
    CHECK(smime_delete(({ static CertInfo k[4]; smime_certs(k, 4); k[0].fingerprint; }), false));
    // Of a certificate that nobody vouches for, nobody is asked: anybody could name an address of his in it
    smime_lists_store(NULL);
    nothing_kept();
    CHECK(!sh("openssl req -x509 -newkey rsa:2048 -nodes -keyout own.key -out own.crt -days 90 -subj /CN=Own -config cnf -extensions leaf && { printf 'From: Eka <eka@x.test>\\r\\n'; openssl cms -sign -binary -signer own.crt -inkey own.key -in part; } >own.eml"));
    r = opened("own.eml");
    CHECK(r.sig == SIG_UNTRUSTED && r.list.is == LIST_NONE && !asked);
    Buf own = file("own.crt");
    CHECK(smime_import((u8 *)own.p, own.n, "", err)); // also not when the person herself trusts it
    r = opened("own.eml");
    CHECK(r.sig == SIG_GOOD && r.list.is == LIST_NONE && !asked, "%d %d %s", r.sig, r.list.is, r.error);
    buf_free(&own), buf_free(&l);
}

int main(void) {
    snprintf(work, sizeof work, "/tmp/fosta-crl-XXXXXX");
    if (!mkdtemp(work)) return 2;
    char p[300];
    snprintf(p, sizeof p, "%s/roots.pem", work);
    setenv("HOME", work, 1), setenv("XDG_DATA_HOME", work, 1), setenv("XDG_CONFIG_HOME", work, 1), setenv("XDG_CACHE_HOME", work, 1);
    setenv("SSL_CERT_FILE", p, 1);
    rootk = key_new(PK_P256), caw = key_new(PK_P384), leafk = key_new(PK_P256), other = key_new(PK_P384);
    root = cert_make(&(Spec){.subject = "Root", .issuer = "Root", .key = &rootk, .by = &rootk, .ca = true, .ku = KU_CERTS | KU_CRL});
    ca = cert_make(&(Spec){.subject = "CA", .issuer = "Root", .key = &caw, .by = &rootk, .ca = true, .ku = KU_CERTS | KU_CRL});
    leaf = cert_make(&(Spec){.subject = "leaf", .issuer = "CA", .key = &leafk, .by = &caw, .san = "@leaf@x.test", .eku = "m", .place = HERE});
    second = cert_make(&(Spec){.subject = "second", .issuer = "CA", .key = &leafk, .by = &caw, .san = "@second@x.test", .eku = "m", .place = HERE});
    Buf roots = {0};
    pem_add(&roots, &root);
    write_file(p, roots.p, roots.n, 0600);
    smime_lists_allow(true);
    with_openssl(); // first: it adds its own root before they are read
    by_hand();
    when_asked();
    long_one();
    smime_lists_store(NULL);
    Buf *all[] = {&root, &ca, &leaf, &second, &roots, &answers[0], &answers[1], &wait_about};
    for (int i = 0; i < COUNT(all); i++) buf_free(all[i]);
    for (int i = 0; i < COUNT(disk); i++) buf_free(&disk[i].b);
    snprintf(p, sizeof p, "rm -rf '%s'", work);
    if (!getenv("KEEP") && system(p)) return 2;
    printf("%d checks, %d failed\n", checks, failures);
    return failures > 0;
}
