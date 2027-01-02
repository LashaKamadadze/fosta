// uses: base/base.c mail/parts.c mail/plain.c crypto/*.c draw/inflate.c pim/smime*.c pim/pgp*.c pim/mime*.c pim/charset.c sys/box.c sys/box_lock.c
// Lists of withdrawn certificates as others test them: NIST's PKITS, whole letters with everything in them, and x509-limbo. tests/crypto/make_lists.py
// has made lists.txt of their files; LISTS=FILE reads another one, V=1 says what came of each
#include "pim/smime_int.h"
#include "sys/box.h"
#include "sys/sys.h"
#include <time.h>
#include <unistd.h>

Mime *mime_foreign(const char *p, size_t n, Email **mail) { (void)mail; return mime_parse(p, n); }
char *secret_get(const char *a, const char *k) { (void)a, (void)k; return NULL; }
char *secret_read(const char *a, const char *k, SecretStatus *is) { (void)a, (void)k; if (is) *is = SECRET_ABSENT; return NULL; }
bool secret_set(const char *a, const char *k, const char *v) { (void)a, (void)k, (void)v; return false; }
void secret_del(const char *a, const char *k) { (void)a, (void)k; }
static i64 clock_at = 1800000000; // the files hold until 2030, the test for longer
time_t time(time_t *t) { if (t) *t = (time_t)clock_at; return (time_t)clock_at; }

static int asked;
static bool none(const char *key, Buf *out) { (void)key, (void)out; return false; }
static bool full(const char *key, const void *p, size_t n) { (void)key, (void)p, (void)n; return false; }
static void web(const char *urls, const void *about, size_t n, bool (*fn)(const void *, size_t, const void *, size_t)) { (void)urls, asked++, fn(NULL, 0, about, n); }
static void quiet(void) {}
static const ListStore NOTHING = {none, full, web, quiet};

// Those that PKITS says were withdrawn. The other bad ones cannot be told
static const char *const GONE[] = {"InvalidRevokedCATest2", "InvalidRevokedEETest3", "InvalidLongSerialNumberTest18", "InvalidNegativeSerialNumberTest15", "InvalidSeparateCertificateandCRLKeysTest20",
    "InvalidBasicSelfIssuedOldWithNewTest2", "InvalidBasicSelfIssuedNewWithOldTest5", "InvalidBasicSelfIssuedCRLSigningKeyTest7", "InvaliddistributionPointTest2", "InvaliddistributionPointTest6", "InvalidonlySomeReasonsTest15",
    "InvalidonlySomeReasonsTest16", "InvalidonlySomeReasonsTest20", "InvalidonlySomeReasonsTest21", "InvalidIDPwithindirectCRLTest23", "InvalidcRLIssuerTest31", "InvalidcRLIssuerTest32",
    "InvalidcRLIssuerTest34", "InvaliddeltaCRLTest3", "InvaliddeltaCRLTest4", "InvaliddeltaCRLTest6", "InvaliddeltaCRLTest9"};
// x509-limbo wants a list without a number refused. RFC 5280, 5.2.3 asks that of whoever writes a list, 6.3.3 nothing of whoever reads one; and what openssl
// writes when it is not told otherwise has none: refused, nobody would hear of what stands on it
static const char *const OTHERWISE[] = {"rfc5280::crl::crlnumber-missing"};
static bool among(const char *const *v, int n, const char *s) { for (int i = 0; i < n; i++) if (!strcmp(v[i], s)) return true; return false; }

static int letters, cases, bad, all_letters = -1, all_cases = -1;
static bool loud;
static void judged(const char *name, bool good, bool want, ListSays is, const char *more) {
    static const char *const says[] = {"none", "nowhere", "off", "itself", "coming", "unsure", "over", "good", "withdrawn"};
    static_assert(COUNT(says) == LIST_WITHDRAWN + 1);
    if (loud || good != want) printf("%s %-60s %s %s\n", good == want ? "   " : "BAD", name, says[is], more);
    bad += good != want;
}
static void letter(const char *name, bool want, const char *p, size_t n) {
    CryptoResult r;
    Mime *m = mime_parse(p, n);
    // As it came. All are from sender@testcertificates.gov, and no certificate bears an address: that is the one thing that is wrong with every one
    // of them, and it is found out before anybody looks at lists
    smime_lists_store(&NOTHING);
    smime_open(m, NULL, &r);
    if (r.sig == SIG_GOOD || (want && r.why != WHY_OTHER_ADDRESS) || !r.plain.p || !strstr(r.plain.p, "This is a sample signed message.")) bad++, printf("BAD %s, as it came: %d %s\n", name, r.sig, r.error);
    const bool other_address = r.why == WHY_OTHER_ADDRESS, said_why = *r.error;
    buf_free(&r.plain);
    // So once more without its From, as somebody would see it who had saved only the signed part
    char *from = strstr(m->headers, "From: ");
    if (from) memcpy(from, "Fr0m", 4); else bad++;
    smime_open(m, NULL, &r);
    judged(name, r.sig == SIG_GOOD && r.list.is == LIST_GOOD, want, r.list.is, *r.error ? r.error : smime_list_why(&r.list));
    if (other_address != r.by_certificate || !said_why) bad++, printf("BAD %s, as it came: the address is named exactly when nothing but a list could speak against it\n", name);
    const bool gone = among(GONE, COUNT(GONE), name);
    if (gone != (r.list.is == LIST_WITHDRAWN)) bad++, printf("BAD %s: withdrawn or not\n", name);
    smime_lists_store(NULL);
    buf_free(&r.plain);
    mime_free(m);
    char path[300];
    snprintf(path, sizeof path, "rm -rf '%s/fosta/keys'", getenv("HOME")); // what was found out of the one is not to help with the next
    if (system(path)) bad++;
    letters++;
}
static int ders(char *s, Buf *out, int max) { // several with a comma between
    int n = 0;
    for (char *save, *p = strtok_r(s, ",", &save); p && n < max; p = strtok_r(NULL, ",", &save)) base64_decode(p, strlen(p), &out[n++]);
    return n;
}
static void one_case(char *line) {
    char *save, *name = strtok_r(line, " ", &save), *good = strtok_r(NULL, " ", &save), *at = strtok_r(NULL, " ", &save), *leaf = strtok_r(NULL, " ", &save), *roots = strtok_r(NULL, " ", &save), *lists = strtok_r(NULL, " ", &save);
    Buf c[2] = {0}, r[4] = {0}, l[4] = {0};
    Der path[2], given[4];
    Cert who, up;
    if (!lists) { bad++; return; }
    ders(leaf, c, 1);
    const int nr = ders(roots, r, 4), nl = ders(lists, l, 4);
    path[0] = (Der){(u8 *)c[0].p, c[0].n};
    const i64 was = clock_at;
    clock_at = atoll(at);
    bool found = false;
    for (int i = 0; i < nr && !found && cert_parse(path[0].p, path[0].n, &who); i++)
        if (cert_parse((u8 *)r[i].p, r[i].n, &up) && cert_same_name(up.subject, who.issuer) && cert_verify_sig(&who, &up)) path[1] = up.whole, found = true;
    for (int i = 0; i < nl; i++) given[i] = (Der){(u8 *)l[i].p, l[i].n};
    smime_lists_store(&NOTHING);
    const Withdrawn w = found ? smime_list_look(path, 2, NULL, 0, given, nl) : (Withdrawn){0};
    smime_lists_store(NULL);
    judged(name, w.is == LIST_GOOD, *good == '1' || among(OTHERWISE, COUNT(OTHERWISE), name), w.is, found ? smime_list_why(&w) : "no issuer");
    clock_at = was;
    for (int i = 0; i < 4; i++) buf_free(&r[i]), buf_free(&l[i]);
    buf_free(&c[0]);
    cases++;
}
int main(void) {
    char dir[] = "/tmp/fosta-crlp-XXXXXX", file[100];
    const char *lists = getenv("LISTS");
    loud = getenv("V");
    if (!mkdtemp(dir)) return 2;
    setenv("HOME", dir, 1), setenv("XDG_DATA_HOME", dir, 1), setenv("XDG_CONFIG_HOME", dir, 1), setenv("XDG_CACHE_HOME", dir, 1);
    snprintf(file, sizeof file, "%s/root.pem", dir);
    setenv("SSL_CERT_FILE", file, 1);
    Buf all = {0};
    if (!read_file(lists ? lists : "tests/crypto/lists.txt", &all) || !all.n) { puts("run this from the top of the tree"); return 2; }
    smime_lists_allow(true);
    for (char *p = all.p, *next; p && *p; p = next) {
        next = strchr(p, '\n');
        if (next) *next++ = 0;
        if (str_starts(p, "root ")) { Buf pem = {0}; buf_fmt(&pem, "-----BEGIN CERTIFICATE-----\n%s\n-----END CERTIFICATE-----\n", p + 5); write_file(file, pem.p, pem.n, 0600); buf_free(&pem); }
        else if (str_starts(p, "case ")) one_case(p + 5);
        else if (str_starts(p, "all ")) sscanf(p, "all %d %d", &all_letters, &all_cases);
        else if (str_starts(p, "letter ") && next) {
            char name[200] = "";
            int good = 0;
            size_t n = 0;
            sscanf(p + 7, "%199s %d %zu", name, &good, &n);
            const char *body = next;
            if (!n || n > (size_t)(all.p + all.n - body)) { bad++; break; }
            next += n + 1;
            letter(name, good, body, n);
        }
    }
    buf_free(&all);
    if (asked) bad++, puts("somebody on the web was asked");
    if (letters != 74 || cases != 22 || all_letters != letters || all_cases != cases) bad++, puts("not all were there");
    char cmd[200];
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", dir);
    if (system(cmd)) return 2;
    printf("%d letters of PKITS, %d cases of x509-limbo, %d wrong\n", letters, cases, bad);
    return bad > 0;
}
