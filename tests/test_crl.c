// uses: base/base.c mail/parts.c mail/plain.c crypto/*.c draw/inflate.c pim/smime.c pim/smime_der.c pim/pgp*.c pim/mime*.c pim/charset.c sys/box.c sys/box_lock.c
// Lists of withdrawn certificates: made by openssl and by hand, good ones and hostile ones, read in a real box; when one is fetched and
// when not; and what comes of it for a signature and for whoever wants to encrypt.
#include "net/pki.h"
#include "pim/pgp_mail.h"
#include "../src/pim/smime_crl.c"
#include "../src/pim/smime_store.c"
#include <sys/stat.h>
#include "steady.h"
#include "sys/box.h"
#include "sys/sys.h"
#include <pthread.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/wait.h>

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
static const char *late_url;      // only this one comes later
static bool slow;                 // it comes only with arrive()
static CameFn wait_fn; static Buf wait_about; static char wait_urls[4000];
static pthread_mutex_t disk_mu = PTHREAD_MUTEX_INITIALIZER;
// The authority CA was certified by Root, who also keeps a list, and without that nobody would know whether CA itself is still good. So that each test
// can be about one list alone it is there from the start, and neither counted nor awaited
#define ABOVE "http://root.test/above"
static Buf above; static struct { char key[65]; Buf b; } above_kept; static _Thread_local bool quiet;
// What the program asks the disk to make certain is written down here instead: to wait for a real disk each time would take minutes, and prove nothing without a power cut
static char synced[2000];
int fsync(int fd) { char at[64], path[1000]; snprintf(at, sizeof at, "/proc/self/fd/%d", fd); const ssize_t n = readlink(at, path, sizeof path - 1); if (n > 0) { path[n] = 0; const size_t have = strlen(synced); if (have + (size_t)n + 2 < sizeof synced) snprintf(synced + have, sizeof synced - have, "%s\n", path); } return 0; }
static void (*during)(void); static int during_at; // once, while the so manieth list is read from the disk
static bool d_get(const char *key, Buf *out) { bool ok = false; if (during && !quiet && !--during_at) { void (*fn)(void) = during; during = NULL; fn(); } pthread_mutex_lock(&disk_mu); if (str_eq(above_kept.key, key)) { buf_add(out, above_kept.b.p, above_kept.b.n); ok = true; } for (int i = 0; i < on_disk; i++) if (str_eq(disk[i].key, key)) { buf_add(out, disk[i].b.p, disk[i].b.n); ok = true; } pthread_mutex_unlock(&disk_mu); return ok; }
static bool d_put(const char *key, const void *p, size_t n) {
    if (quiet) {
        pthread_mutex_lock(&disk_mu);
        snprintf(above_kept.key, 65, "%s", key), above_kept.b.n = 0;
        buf_add(&above_kept.b, p, n);
        pthread_mutex_unlock(&disk_mu);
        return true;
    }
    if (full) return false;
    pthread_mutex_lock(&disk_mu);
    int i = 0;
    while (i < on_disk && !str_eq(disk[i].key, key)) i++;
    if (i == on_disk) on_disk++;
    snprintf(disk[i].key, 65, "%s", key);
    disk[i].b.n = 0;
    buf_add(&disk[i].b, p, n);
    puts_++;
    pthread_mutex_unlock(&disk_mu);
    return true;
}
static struct { const char *url; Buf *list; } pages[12]; // or by its address: then only this counts
static void give(const char *urls, CameFn fn, const void *about, size_t n) { // as list_run in mail/jmap_blob.c
    bool used = false;
    for (const char *u = urls; pages[0].url && *u && !used; u += strcspn(u, "\n"), u += *u == '\n')
        for (int i = 0; i < COUNT(pages) && pages[i].url && !used; i++)
            if (strlen(pages[i].url) == strcspn(u, "\n") && !strncmp(u, pages[i].url, strlen(pages[i].url)) && pages[i].list) used = fn(pages[i].list->p, pages[i].list->n, about, n);
    if (pages[0].url) { if (!used) fn(NULL, 0, about, n); return; }
    for (int i = 0; i < 2 && !used; i++) if (answers[i].n) used = fn(answers[i].p, answers[i].n, about, n);
    if (!used) fn(NULL, 0, about, n);
}
static void d_fetch(const char *urls, const void *about, size_t n, CameFn fn) {
    if (str_eq(urls, ABOVE)) { quiet = true; fn(above.p, above.n, about, n); quiet = false; return; }
    asked++;
    snprintf(last_urls, sizeof last_urls, "%s", urls);
    if (slow || (late_url && !strcmp(urls, late_url))) { wait_fn = fn; snprintf(wait_urls, sizeof wait_urls, "%s", urls); wait_about.n = 0; buf_add(&wait_about, about, n); } else give(urls, fn, about, n);
}
static void arrive(void) { CameFn fn = wait_fn; wait_fn = NULL; if (fn) give(wait_urls, fn, wait_about.p, wait_about.n); }
static void d_news(void) { if (!quiet) __atomic_add_fetch(&news, 1, __ATOMIC_SEQ_CST); }
static const ListStore WEB = {d_get, d_put, d_fetch, d_news};
static void anew(void) { // as after a start: what was on the disk stays
    smime_lists_store(NULL);
    smime_lists_store(&WEB);
    asked = news = 0, slow = false;
}
static void web_gives(Buf *one, Buf *two) { for (int i = 0; i < 2; i++) { Buf *b = i ? two : one; answers[i].n = 0; if (b) buf_add(&answers[i], b->p, b->n); } }
static void lists_gone(void) { on_disk = 0; anew(); }
static void notes_gone(void) {
    unsaved.n = 0;
    char cmd[200];
    snprintf(cmd, sizeof cmd, "rm -f %s/fosta/keys/*.withdrawn", work);
    if (system(cmd)) exit(2);
}
static void nothing_kept(void) { // nor what was found out: as on another computer
    lists_gone();
    notes_gone();
}

// ── By hand: what a list may say ────────────────────────────────
#define HERE "http://crl.example.test/a.crl"
static Key rootk, root2k, caw, leafk, other;
static Buf root, ca, leaf, second;
static Withdrawn look(const Buf *of) {
    Der chain[] = {{(u8 *)of->p, of->n}, {(u8 *)ca.p, ca.n}}, path[CERT_PATH];
    int why, steps;
    const char *no = cert_check_path(chain, 2, time(NULL), &why, path, &steps);
    CHECK(!no && steps == 3, "%s %d", no ? no : "", steps);
    return smime_list_look(path, steps, NULL, 0, NULL, 0);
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
        {"for authorities only, and names it", {OF, .authorities = true, GONE}, LIST_WITHDRAWN, 1}, // good for nothing else, but its issuer has signed that
        {"for authorities only, and names it as on hold", {OF, .authorities = true, .gone = {{&leaf, 6, -H}}}, LIST_WITHDRAWN, 6}, // the same: until a newer list that knows of the same reasons says something else
        {"for people and for authorities only", {OF, .authorities = true, .people = true}, LIST_UNSURE},
        {"for attributes", {OF, .attributes = true}, LIST_UNSURE},
        {"only some reasons, not on it", {OF, .partly = "12"}, LIST_UNSURE},
        {"only some reasons, on it", {OF, .partly = "12", GONE}, LIST_WITHDRAWN, 1},
        {"for others as well", {OF, .indirect = true, GONE}, LIST_WITHDRAWN, 1},
        {"for others as well, and it is one of somebody else", {OF, .indirect = true, .gone = {{&leaf, 1, -H, .issuer = "CA2"}}}, LIST_GOOD},
        {"the one before it says of whom they are", {OF, .indirect = true, .gone = {{&second, 1, -H, .issuer = "CA2"}, {&leaf, 1, -H}}}, LIST_GOOD},
        {"and then it is about our own again", {OF, .indirect = true, .gone = {{&second, 1, -H, .issuer = "CA2"}, {&leaf, 1, -H, .issuer = "ca"}}}, LIST_WITHDRAWN, 1},
        {"an entry of another issuer", {OF, .gone = {{&second, 1, -H, 29}}}, LIST_UNSURE},
        {"an entry with an unknown rule", {OF, .gone = {{&second, 1, -H, 98}}}, LIST_UNSURE},
        {"every reason, said one by one", {OF, .partly = "12345678"}, LIST_GOOD},
        {"a delta, and nothing that it changes", {OF, .base = 6}, LIST_UNSURE},
        {"named by a part of the issuer's name", {OF, .place = "~p"}, LIST_UNSURE},
        {"without a number", {OF, .number = -1}, LIST_GOOD},
        {"on it twice, for good and for now", {OF, .gone = {{&leaf, 6, -H}, {&leaf, 1, -2 * H}, {&leaf, 6, -3 * H}}}, LIST_WITHDRAWN, 1},
        {"somebody else on it twice", {OF, .gone = {{&second, 1, -H}, {&second, 1, -H}}}, LIST_UNSURE},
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
        {"out of date, and it was on hold", {.issuer = "CA", .by = &caw, .from = -9 * H, .to = -H, .gone = {{&leaf, 6, -H}}}, LIST_WITHDRAWN, 6}, // demanded "not known" until now; but it is the newest word there is, and nobody has lifted it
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
        {"only by ldap", FROM(.place = "ldap://crl.example.test/cn=x file:///etc/passwd ftp://a.test/b"), 0, LIST_UNSURE, ""},
        {"two addresses of one place", FROM(.place = "ldap://a.test/b http://a.test/1 https://a.test/2"), 1, LIST_GOOD, "http://a.test/1\nhttps://a.test/2"},
        {"the first place will do", FROM(.place = "http://a.test/1|http://a.test/2"), 1, LIST_GOOD, "http://a.test/1"},
        {"an address with a line end in it", FROM(.place = "http://a.test/1\nhttp://b.test/"), 0, LIST_UNSURE, ""},
        {"it has expired", FROM(.place = HERE, .from = -9, .to = -1), 0, LIST_OVER, ""},
    };
    Buf chain[2] = {{0}, ca};
    for (int i = 0; i < COUNT(T); i++) {
        nothing_kept();
        web_gives(&bad, &good); // the first address gives nonsense, the second the list
        last_urls[0] = 0;
        chain[0] = T[i].c;
        Der path[3] = {{(u8 *)chain[0].p, chain[0].n}, {(u8 *)ca.p, ca.n}, {(u8 *)root.p, root.n}};
        const Withdrawn w = smime_list_look(path, 3, NULL, 0, NULL, 0);
        CHECK(w.is == T[i].is && asked == T[i].asked && str_eq(last_urls, T[i].urls), "%s: %d, asked %d, %s", T[i].what, w.is, asked, last_urls);
        buf_free(&chain[0]);
    }
    // Two places, and the first has nothing: then the second
    Buf two = FROM(.place = "http://a.test/1|http://a.test/2");
    Der path[3] = {{(u8 *)two.p, two.n}, {(u8 *)ca.p, ca.n}, {(u8 *)root.p, root.n}};
    nothing_kept();
    slow = true;
    web_gives(NULL, NULL);
    CHECK(smime_list_look(path, 3, NULL, 0, NULL, 0).is == LIST_COMING && asked == 1 && str_eq(last_urls, "http://a.test/1"));
    CHECK(smime_list_look(path, 3, NULL, 0, NULL, 0).is == LIST_COMING && asked == 1); // it is on its way
    arrive();
    CHECK(asked == 2 && str_eq(last_urls, "http://a.test/2"), "%d %s", asked, last_urls);
    web_gives(&good, NULL);
    arrive();
    CHECK(smime_list_look(path, 3, NULL, 0, NULL, 0).is == LIST_GOOD && asked == 2);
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
    Withdrawn w = smime_list_look(path, 3, NULL, 0, NULL, 0);
    CHECK(w.is == LIST_WITHDRAWN && str_eq(w.authority, "CA") && w.reason == 2 && asked == 2, "%d %s %d", w.is, w.authority, asked);
    // An authority that may not sign lists
    Buf mute = cert_make(&(Spec){.subject = "CA", .issuer = "Root", .key = &caw, .by = &rootk, .ca = true, .ku = KU_CERTS});
    Cert c;
    Der tbs;
    CHECK(cert_parse((u8 *)mute.p, mute.n, &c) && !crl_signed((Der){(u8 *)good.p, good.n}, &c, &tbs) && cert_parse((u8 *)ca.p, ca.n, &c) && crl_signed((Der){(u8 *)good.p, good.n}, &c, &tbs));
    buf_free(&good), buf_free(&bad), buf_free(&two), buf_free(&up), buf_free(&gone), buf_free(&mute);
}
// The other shapes of a list (RFC 5280, 5.2.4, 5.2.5, 4.2.1.13), from the web: what has changed since another list, lists that somebody else keeps, places
// that are named relative to somebody, several lists for several reasons
#define NOW .from = -60, .to = 3600
static void other_shapes(void) {
    enum { H = 3600 };
    #define P1 "http://a.test/1"
    #define P2 "http://a.test/2"
    #define LIST(n) .issuer = "CA", .by = &caw, NOW, .number = n
    #define BASE LIST(7)
    #define DELTA_(n, b, key) .issuer = "CA", .by = key, NOW, .number = n, .base = b
    #define DELTA DELTA_(9, 7, &caw)
    static Key keeper, stranger;
    keeper = key_new(PK_P256), stranger = key_new(PK_P256);
    Buf plain = FROM(.place = P1), said = FROM(.place = P1, .fresh = P2), others = FROM(.place = P1 " !Keeper"), only_by = FROM(.place = P1 " /Keeper !Keeper"), rel = FROM(.place = "~p|" P1 " /CN"), two = FROM(.place = P1 " #12|" P2 " #345678"), short_ = FROM(.place = P1 " #12|" P2 " #345");
    Buf kc = cert_make(&(Spec){.subject = "Keeper", .issuer = "Root", .key = &keeper, .by = &rootk, .ku = KU_CRL, .place = "http://root.test/r"}), sc = cert_make(&(Spec){.subject = "Keeper", .issuer = "Keeper", .key = &stranger, .by = &stranger, .ku = KU_CRL, .ca = true}),
        far = cert_make(&(Spec){.subject = "Keeper", .issuer = "Root 2", .key = &stranger, .by = &root2k, .ku = KU_CRL}),
        mute = cert_make(&(Spec){.subject = "Keeper", .issuer = "Root", .key = &keeper, .by = &rootk, .ku = KU_SIGN}), second_key = cert_make(&(Spec){.subject = "CA", .issuer = "Root", .key = &keeper, .by = &rootk, .ku = KU_CRL});
    Buf root_good = crl_make(&(Crl){.issuer = "Root", .by = &rootk, NOW}), root_gone = crl_make(&(Crl){.issuer = "Root", .by = &rootk, NOW, .gone = {{&kc, 1, -H}}}), root_hold = crl_make(&(Crl){.issuer = "Root", .by = &rootk, NOW, .gone = {{&kc, 6, -H}}});
    const struct { const char *what; Buf *cert; Crl a, b; ListSays is; int reason, asked; const Buf *with, *of_root; int later; } T[] = { // later: so often the web is asked after a start, for what has run out or is behind
        // b is a delta to a
        {"nothing has changed", &said, {BASE}, {DELTA}, LIST_GOOD, 0, 2},
        {"withdrawn since", &said, {BASE}, {DELTA, .gone = {{&said, 1, -30}}}, LIST_WITHDRAWN, 1, 2},
        {"the list itself says where the delta is", &plain, {BASE, .fresh = P2}, {DELTA, .gone = {{&plain, 4, -30}}}, LIST_WITHDRAWN, 4, 2},
        {"a hold that was lifted", &said, {BASE, .gone = {{&said, 6, -H}}}, {DELTA, .gone = {{&said, 8, -30}}}, LIST_GOOD, 0, 2},
        {"a hold that became more", &said, {BASE, .gone = {{&said, 6, -H}}}, {DELTA, .gone = {{&said, 1, -30}}}, LIST_WITHDRAWN, 1, 2},
        {"withdrawn before, and the delta does not say it again", &said, {BASE, .gone = {{&said, 1, -H}}}, {DELTA}, LIST_WITHDRAWN, 1, 2},
        {"made for an older list", &said, {BASE}, {DELTA_(9, 3, &caw), .gone = {{&said, 1, -30}}}, LIST_WITHDRAWN, 1, 2},
        // This one demanded LIST_GOOD until now, for 6.3.3 (c) (4) lets nobody use a delta whose base is later than the list: "If the complete CRL includes ... the
        // CRL number of the complete CRL is equal to or greater than the BaseCRLNumber specified in the delta CRL". That only says how a status is found out by
        // both together. What the delta says of itself is signed by the issuer, and "an entry MUST NOT be removed from the CRL until it appears on one
        // regularly scheduled CRL issued beyond the revoked certificate's validity period" (3.3): so whoever is on it for good is that. And whoever is not on
        // it may have been put on list 8, which we do not have: 6.3.3 ends with "UNDETERMINED" where it cannot say more
        {"made for a later list: something is missing between", &said, {BASE}, {DELTA_(9, 8, &caw), .gone = {{&said, 1, -30}}}, LIST_WITHDRAWN, 1, 2, .later = 1},
        {"the same, on hold", &said, {BASE}, {DELTA_(9, 8, &caw), .gone = {{&said, 6, -30}}}, LIST_WITHDRAWN, 6, 2, .later = 1},
        {"the same, taken off the list", &said, {BASE}, {DELTA_(9, 8, &caw), .gone = {{&said, 8, -30}}}, LIST_UNSURE, 0, 2},
        {"the same, and it is not on it", &said, {BASE}, {DELTA_(9, 8, &caw)}, LIST_UNSURE, 0, 2},
        {"the delta has run out, and names it", &said, {BASE}, {.issuer = "CA", .by = &caw, .from = -9 * H, .to = -H, .number = 9, .base = 7, .gone = {{&said, 1, -9 * H}}}, LIST_WITHDRAWN, 1, 2, .later = 1},
        {"the delta has run out", &said, {BASE}, {.issuer = "CA", .by = &caw, .from = -9 * H, .to = -H, .number = 9, .base = 7}, LIST_UNSURE, 0, 2},
        {"there is no delta where one should be", &said, {BASE}, {}, LIST_UNSURE, 0, 2},
        {"older than the list", &said, {BASE}, {DELTA_(6, 5, &caw), .gone = {{&said, 8, -30}}}, LIST_GOOD, 0, 2},
        {"a list without a number", &said, {LIST(-1)}, {DELTA, .gone = {{&said, 1, -30}}}, LIST_WITHDRAWN, 1, 2},
        {"a list without a number, and it is not on the delta", &said, {LIST(-1)}, {DELTA}, LIST_UNSURE, 0, 2},
        {"of another scope", &said, {BASE, .people = true}, {DELTA, .gone = {{&said, 1, -30}}}, LIST_WITHDRAWN, 1, 2},
        {"of another scope, and it is not on it", &said, {BASE, .people = true}, {DELTA}, LIST_UNSURE, 0, 2},
        {"of the same scope", &said, {BASE, .people = true}, {DELTA, .people = true, .gone = {{&said, 1, -30}}}, LIST_WITHDRAWN, 1, 2},
        {"signed by somebody else", &said, {BASE}, {DELTA_(9, 7, &other), .gone = {{&said, 1, -30}}}, LIST_UNSURE, 0, 2}, // nobody says that it was withdrawn; but the delta is not had either
        {"what was for good is no hold: a delta cannot lift it", &said, {BASE, .gone = {{&said, 1, -H}}}, {DELTA, .gone = {{&said, 8, -30}}}, LIST_WITHDRAWN, 1, 2},
        {"nor what was replaced", &said, {BASE, .gone = {{&said, 4, -H}}}, {DELTA, .gone = {{&said, 8, -30}}}, LIST_WITHDRAWN, 4, 2},
        {"twice in the delta, lifted and for good", &said, {BASE, .gone = {{&said, 6, -H}}}, {DELTA, .gone = {{&said, 8, -30}, {&said, 1, -30}}}, LIST_WITHDRAWN, 1, 2},
        {"somebody else twice in the delta: it is not sound", &said, {BASE}, {DELTA, .gone = {{&second, 1, -30}, {&second, 6, -30}}}, LIST_UNSURE, 0, 2},
        {"no delta at all, a second list", &said, {BASE}, {LIST(9), .gone = {{&said, 1, -30}}}, LIST_WITHDRAWN, 1, 2},
        {"a second list, and it is not on it", &said, {BASE}, {LIST(6)}, LIST_UNSURE, 0, 2},
        {"a delta where the list should be", &said, {DELTA}, {DELTA}, LIST_UNSURE, 0, 1},
        // a is kept by somebody else
        {"kept by somebody else", &others, {.issuer = "Keeper", .by = &keeper, NOW, .indirect = true}, {}, LIST_GOOD, 0, 2, &kc, &root_good},
        {"and it is on it", &others, {.issuer = "Keeper", .by = &keeper, NOW, .indirect = true, .gone = {{&others, 1, -H, .issuer = "CA"}}}, {}, LIST_WITHDRAWN, 1, 2, &kc, &root_good},
        {"a certificate of the keeper with this number", &others, {.issuer = "Keeper", .by = &keeper, NOW, .indirect = true, .gone = {{&others, 1, -H}}}, {}, LIST_GOOD, 0, 2, &kc, &root_good},
        {"he does not say that he keeps it for others", &others, {.issuer = "Keeper", .by = &keeper, NOW}, {}, LIST_UNSURE, 0, 1, &kc, &root_good},
        {"the issuer has signed it himself", &others, {.issuer = "CA", .by = &caw, NOW, .indirect = true}, {}, LIST_UNSURE, 0, 1, &kc, &root_good},
        {"the keeper is not here", &others, {.issuer = "Keeper", .by = &keeper, NOW, .indirect = true}, {}, LIST_UNSURE, 0, 0, NULL, &root_good},
        {"somebody of his name, of no root of ours", &others, {.issuer = "Keeper", .by = &stranger, NOW, .indirect = true}, {}, LIST_UNSURE, 0, 0, &sc, &root_good},
        {"somebody of his name, of another root that is trusted here", &others, {.issuer = "Keeper", .by = &stranger, NOW, .indirect = true}, {}, LIST_UNSURE, 0, 0, &far, &root_good},
        {"he may not sign lists", &others, {.issuer = "Keeper", .by = &keeper, NOW, .indirect = true}, {}, LIST_UNSURE, 0, 0, &mute, &root_good},
        {"the keeper himself was withdrawn", &others, {.issuer = "Keeper", .by = &keeper, NOW, .indirect = true}, {}, LIST_UNSURE, 0, 2, &kc, &root_gone},
        {"the keeper is on hold", &others, {.issuer = "Keeper", .by = &keeper, NOW, .indirect = true}, {}, LIST_UNSURE, 0, 2, &kc, &root_hold},
        {"nobody knows whether the keeper was", &others, {.issuer = "Keeper", .by = &keeper, NOW, .indirect = true}, {}, LIST_UNSURE, 0, 2, &kc, NULL},
        {"the list names the place, too", &only_by, {.issuer = "Keeper", .by = &keeper, NOW, .indirect = true, .place = "/keeper"}, {}, LIST_GOOD, 0, 2, &kc, &root_good},
        {"the authority has another key for its lists", &plain, {.issuer = "CA", .by = &keeper, NOW, .gone = {{&plain, 1, -H}}}, {}, LIST_WITHDRAWN, 1, 1, &second_key, NULL},
        {"and that is not here", &plain, {.issuer = "CA", .by = &keeper, NOW, .gone = {{&plain, 1, -H}}}, {}, LIST_UNSURE, 0, 1, NULL, NULL},
        // places and reasons
        {"both name the place by a part of the issuer's name", &rel, {.issuer = "CA", .by = &caw, NOW, .place = P1}, {}, LIST_GOOD, 0, 1},
        {"two lists for all reasons", &two, {BASE, .partly = "12", .place = P1}, {BASE, .partly = "345678", .place = P2}, LIST_GOOD, 0, 2},
        {"on the second", &two, {BASE, .partly = "12", .place = P1}, {BASE, .partly = "345678", .place = P2, .gone = {{&two, 3, -H}}}, LIST_WITHDRAWN, 3, 2},
        {"they leave one out", &two, {BASE, .partly = "12", .place = P1}, {BASE, .partly = "34567", .place = P2}, LIST_UNSURE, 0, 2},
        {"the certificate leaves some out", &short_, {BASE, .place = P1}, {BASE, .place = P2}, LIST_UNSURE, 0, 2},
    };
    for (int i = 0; i < COUNT(T); i++) for (int late = 0; late < 2; late++) {
        nothing_kept();
        Buf a = crl_make(&T[i].a), b = T[i].b.issuer ? crl_make(&T[i].b) : (Buf){0};
        pages[0].url = P1, pages[0].list = &a, pages[1].url = P2, pages[1].list = b.n ? &b : NULL, pages[2].url = "http://root.test/r", pages[2].list = (Buf *)T[i].of_root;
        slow = late;
        const Der path[3] = {{(u8 *)T[i].cert->p, T[i].cert->n}, {(u8 *)ca.p, ca.n}, {(u8 *)root.p, root.n}}, with[1] = {{(u8 *)(T[i].with ? T[i].with->p : NULL), T[i].with ? T[i].with->n : 0}};
        CryptoResult r = {.sig = SIG_GOOD, .by_certificate = true};
        smime_cert_id(path[0], r.fingerprint);
        r.list = smime_list_look(path, 3, with, T[i].with != NULL, NULL, 0);
        if (late) for (int k = 0; k < 4 && wait_fn; k++) { // as a letter that lies open sees it: until the last one is here it knows nothing
            CHECK(r.list.is == LIST_COMING ? r.sig == SIG_GOOD : r.list.is == LIST_WITHDRAWN && T[i].is == LIST_WITHDRAWN, "%s: %d before all is known", T[i].what, r.list.is);
            arrive();
            smime_look_again(&r);
        }
        CHECK(r.list.is == T[i].is && r.list.reason == T[i].reason && asked == T[i].asked, "%s, %s: %d, reason %d, asked %d, %s", T[i].what, late ? "late" : "at once", r.list.is, r.list.reason, asked, smime_list_why(&r.list));
        // From the disk, and with nobody there who had brought the keeper along; and what was found out is forgotten, so that the lists alone speak
        anew();
        notes_gone();
        pages[0].list = pages[1].list = pages[2].list = NULL;
        const Withdrawn w = smime_list_look(path, 3, NULL, 0, NULL, 0);
        if (T[i].is != LIST_UNSURE) CHECK(w.is == T[i].is && asked == T[i].later, "%s, from the disk: %d, asked %d", T[i].what, w.is, asked);
        buf_free(&a), buf_free(&b);
    }
    // The delta was made for list 8, and 7 lies here: it is not waited until 7 has run out, 8 is fetched at once, and with both nothing is open
    nothing_kept();
    Buf seven = crl_make(&(Crl){BASE}), eight = crl_make(&(Crl){LIST(8)}), nine = crl_make(&(Crl){DELTA_(9, 8, &caw)});
    pages[0].url = P1, pages[0].list = &seven, pages[1].url = P2, pages[1].list = &nine;
    const Der path[3] = {{(u8 *)said.p, said.n}, {(u8 *)ca.p, ca.n}, {(u8 *)root.p, root.n}};
    CHECK(smime_list_look(path, 3, NULL, 0, NULL, 0).is == LIST_UNSURE && asked == 2);
    anew();
    pages[0].list = &eight;
    CHECK(smime_list_look(path, 3, NULL, 0, NULL, 0).is == LIST_GOOD && asked == 1 && str_eq(last_urls, P1), "%d %s", asked, last_urls);
    buf_free(&seven), buf_free(&eight), buf_free(&nine);
    memset(pages, 0, sizeof pages);
    Buf *all[] = {&plain, &said, &others, &only_by, &rel, &two, &short_, &kc, &sc, &far, &mute, &second_key, &root_good, &root_gone, &root_hold};
    for (int i = 0; i < COUNT(all); i++) buf_free(all[i]);
}
// What was once found out is kept beside the certificate
static void forget_it(const char *id) { // as the person deletes it; and then what was found out about it, which that leaves
    char p[300];
    snprintf(p, sizeof p, "%s/fosta/keys/%s.crt", work, id);
    if (!access(p, F_OK)) CHECK(smime_delete(id, false) && access(p, F_OK));
    snprintf(p, sizeof p, "%s/fosta/keys/%s.withdrawn", work, id);
    CHECK(!unlink(p) || errno == ENOENT);
}
static Memo of_note(const char *id) { Memo m; if (memo_read(id, &m) != NOTE_READ) m = (Memo){.reason = -1}; return m; }
static Memo withdrawn_for(int reason, i64 when, i64 of) { Memo m = {0}; if (reason == HOLD) memo_word(&m, of, 0, 0, CRL_ALL, when); else memo_gone(&m, when, reason, of); return m; }
static void remembered(void) {
    char err[CRYPT_ERR], id[65], keys[200];
    Der path[3] = {{(u8 *)leaf.p, leaf.n}, {(u8 *)ca.p, ca.n}, {(u8 *)root.p, root.n}};
    enum { H = 3600 };
    enum { STORED = 1, SHUT = 2 }; // the certificate is kept here; nothing new can be made on the disk when it is found out
    const struct { const char *what; int reason; i64 from; int how; ListSays is; } T[] = {
        {"a hold, and a newer list without it", 6, -60, STORED, LIST_GOOD}, {"a hold, and an older list that somebody sends once more", 6, -2 * H, STORED, LIST_WITHDRAWN},
        {"a hold, and a list of the same second", 6, -H, STORED, LIST_WITHDRAWN},
        {"for good, and a newer list without it", 1, -60, STORED, LIST_WITHDRAWN}, {"for good, and an older list", 4, -2 * H, STORED, LIST_WITHDRAWN},
        {"of somebody whose certificate is not kept", 1, -2 * H, 0, LIST_WITHDRAWN}, {"on a full disk", 1, -2 * H, STORED | SHUT, LIST_WITHDRAWN},
    };
    smime_cert_id(path[0], id);
    snprintf(keys, sizeof keys, "%s/fosta/keys", work);
    for (int i = 0; i < COUNT(T); i++) {
        if (T[i].how & STORED) CHECK(smime_store_add(path[0], NULL, 0, err)); else make_dirs(keys);
        Crl say = {.issuer = "CA", .by = &caw, .from = -H, .to = H, .gone = {{&leaf, T[i].reason, -H}}}, none = {.issuer = "CA", .by = &caw, .from = T[i].from, .to = H};
        Buf gone = crl_make(&say), clean = crl_make(&none);
        for (Cert c; T[i].from == -H;) { // truly of one second
            CrlHead a, b;
            Der x = {0}, y = {0};
            CHECK(cert_parse((u8 *)ca.p, ca.n, &c) && crl_signed((Der){(u8 *)gone.p, gone.n}, &c, &x) && crl_signed((Der){(u8 *)clean.p, clean.n}, &c, &y));
            const CrlWant want = {c.subject, c.subject, {0}};
            Table t = {0};
            if (crl_read(x, &want, &a, put_entry, &t) && crl_read(y, &want, &b, put_entry, &t) && a.from == b.from) { buf_free(&t.out); break; }
            buf_free(&t.out), buf_free(&gone), buf_free(&clean);
            gone = crl_make(&say), clean = crl_make(&none);
        }
        lists_gone();
        web_gives(&gone, NULL);
        if (T[i].how & SHUT) CHECK(!chmod(keys, 0500));
        CHECK(look(&leaf).is == LIST_WITHDRAWN);
        lists_gone();
        CHECK(!unsaved.n, "%s: it is on the disk", T[i].what); // even now, while nothing new can be made there
        if (T[i].how & SHUT) CHECK(!chmod(keys, 0700));
        web_gives(&clean, NULL);
        CHECK(look(&leaf).is == T[i].is, "%s: %d", T[i].what, look(&leaf).is);
        lists_gone();
        web_gives(NULL, NULL);
        CHECK(look(&leaf).is == (T[i].is == LIST_GOOD ? LIST_UNSURE : LIST_WITHDRAWN), "%s, later", T[i].what);
        if (T[i].how & STORED && T[i].is == LIST_WITHDRAWN) { // thrown away, and come back with a letter
            CHECK(smime_delete(id, false) && smime_store_add(path[0], NULL, 0, err) && look(&leaf).is == LIST_WITHDRAWN, "%s, deleted and back", T[i].what);
        }
        forget_it(id);
        buf_free(&gone), buf_free(&clean);
    }
    // For whoever writes it is encrypted as well: not when his own certificate was withdrawn
    static const char mail[] = "From: leaf@x.test\r\nTo: second@x.test\r\nContent-Type: text/plain\r\n\r\nOne\r\n";
    Buf sealed = {0};
    CHECK(smime_store_add(path[0], NULL, 0, err) && smime_store_add((Der){(u8 *)second.p, second.n}, NULL, 0, err) && smime_store_add((Der){(u8 *)ca.p, ca.n}, NULL, 0, err));
    Buf well = crl_make(&(Crl){.issuer = "CA", .by = &caw, .from = -60, .to = H});
    lists_gone();
    web_gives(&well, NULL);
    CHECK(pgp_crypt_mail(CRYPT_SMIME, mail, sizeof mail - 1, "leaf@x.test", (const char *const[]){"second@x.test", NULL}, false, true, NULL, &sealed, err) && sealed.n, "%s", err);
    sealed.n = 0;
    smime_store_settle(id, &(Memo){.when = 1700000000, .reason = 1, .of = 1700000000}, (Withdrawn){0});
    CHECK(!pgp_crypt_mail(CRYPT_SMIME, mail, sizeof mail - 1, "leaf@x.test", (const char *const[]){"second@x.test", NULL}, false, true, NULL, &sealed, err) && !sealed.n && strstr(err, "leaf@x.test was withdrawn"), "%s", err);
    forget_it(id);
    char id2[65];
    smime_cert_id((Der){(u8 *)second.p, second.n}, id2);
    forget_it(id2);
    smime_cert_id((Der){(u8 *)ca.p, ca.n}, id2);
    forget_it(id2);
    buf_free(&sealed), buf_free(&well);
    // Not even its room is there: in this run it is known, and written as soon as the disk takes something
    Buf gone = crl_make(&(Crl){.issuer = "CA", .by = &caw, .from = -H, .to = H, .gone = {{&leaf, 1, -H}}}), clean = crl_make(&(Crl){.issuer = "CA", .by = &caw, .from = -2 * H, .to = H});
    lists_gone();
    web_gives(&gone, NULL);
    CHECK(!chmod(keys, 0500) && look(&leaf).is == LIST_WITHDRAWN);
    lists_gone();
    CHECK(unsaved.n == 1);
    web_gives(&clean, NULL);
    CHECK(look(&leaf).is == LIST_WITHDRAWN);
    CHECK(!chmod(keys, 0700));
    smime_lists_store(NULL); // as at the end of the program
    Memo m;
    CHECK(!unsaved.n && memo_read(id, &m) == NOTE_READ && m.when && m.reason == 1);
    forget_it(id);
    buf_free(&gone), buf_free(&clean);
}
// Whoever signs a list for others is found among what lies here, though he is no authority; and however many others lie there as well
static void among_many(void) {
    enum { MANY = 130 };
    char err[CRYPT_ERR], id[65];
    Key keeper = key_new(PK_P256), mid = key_new(PK_P256);
    Buf kc = cert_make(&(Spec){.subject = "Keeper", .issuer = "Middle", .key = &keeper, .by = &mid, .ku = KU_CRL}), mc = cert_make(&(Spec){.subject = "Middle", .issuer = "Root", .key = &mid, .by = &rootk, .ca = true}),
        others = FROM(.place = P1 " !Keeper"), list = crl_make(&(Crl){.issuer = "Keeper", .by = &keeper, NOW, .indirect = true, .gone = {{&others, 1, -60, .issuer = "CA"}}}), crowd[MANY];
    for (int i = 0; i < MANY; i++) {
        char name[20];
        snprintf(name, sizeof name, "Crowd %d", i);
        crowd[i] = cert_make(&(Spec){.subject = name, .issuer = "Root", .key = &mid, .by = &rootk, .ca = true});
        CHECK(smime_store_add((Der){(u8 *)crowd[i].p, crowd[i].n}, NULL, 0, err));
    }
    Buf *of[] = {&kc, &mc, &others, &ca};
    for (int i = 0; i < COUNT(of); i++) CHECK(smime_store_add((Der){(u8 *)of[i]->p, of[i]->n}, NULL, 0, err));
    nothing_kept();
    web_gives(&list, NULL);
    StoredCerts all = {0};
    smime_store_load(&all);
    const StoredCert *x = smime_store_by_id(&all, (Der){(u8 *)others.p, others.n});
    const Withdrawn w = x ? smime_list_look_stored(&all, x, NULL) : (Withdrawn){0};
    CHECK(w.is == LIST_WITHDRAWN && w.reason == 1, "%d %s", w.is, smime_list_why(&w));
    smime_store_free(&all);
    // The window asks about every recipient at every frame: a hundred of them, thirty times
    const double from = work_s();
    int have = 0;
    for (int i = 0; i < 3000; i++) { char name[256]; i64 when; have += !smime_has("x@x.test", false) && smime_withdrawn("x@x.test", name, &when); }
    CHECK(have == 3000 && work_s() - from < 1.5 * tired(), "%d, %.2f s", have, work_s() - from);
    for (int i = 0; i < MANY + COUNT(of); i++) { Buf *b = i < MANY ? &crowd[i] : of[i - MANY]; smime_cert_id((Der){(u8 *)b->p, b->n}, id); forget_it(id); if (b != &ca) buf_free(b); }
    buf_free(&list);
}
// Several of one chain at once: the worst has the word, and as long as something is awaited nothing is settled
static void one_above_the_other(void) {
    Buf up = cert_make(&(Spec){.subject = "CA", .issuer = "Root", .key = &caw, .by = &rootk, .ca = true, .ku = KU_CERTS | KU_CRL, .place = "http://root.test/r"}), who = FROM(.place = P1);
    Buf clean = crl_make(&(Crl){.issuer = "CA", .by = &caw, NOW}), replaced = crl_make(&(Crl){.issuer = "CA", .by = &caw, NOW, .gone = {{&who, 4, 3600}}});
    Buf root_clean = crl_make(&(Crl){.issuer = "Root", .by = &rootk, NOW}), root_replaced = crl_make(&(Crl){.issuer = "Root", .by = &rootk, NOW, .gone = {{&up, 4, 3600}}}), root_lost = crl_make(&(Crl){.issuer = "Root", .by = &rootk, NOW, .gone = {{&up, 2, 3600}}});
    const struct { const char *what; Buf *list, *of_root; SigState sig; ListSays is; bool unsure; } T[] = {
        {"the authority was replaced", &clean, &root_replaced, SIG_GOOD, LIST_WITHDRAWN, false}, {"both were replaced", &replaced, &root_replaced, SIG_GOOD, LIST_WITHDRAWN, false},
        {"it was replaced, and the key of the authority is lost", &replaced, &root_lost, SIG_UNTRUSTED, LIST_WITHDRAWN, false}, {"it was replaced, and of the authority nobody knows", &replaced, NULL, SIG_GOOD, LIST_WITHDRAWN, true},
        {"the authority was replaced, and of it nobody knows", NULL, &root_replaced, SIG_GOOD, LIST_WITHDRAWN, true}, {"all is well", &clean, &root_clean, SIG_GOOD, LIST_GOOD, false},
    };
    const Der path[3] = {{(u8 *)who.p, who.n}, {(u8 *)up.p, up.n}, {(u8 *)root.p, root.n}};
    for (int i = 0; i < COUNT(T); i++) for (int first = 0; first < 2; first++) { // which of the two lists is awaited while the other one is here
        nothing_kept();
        pages[0].url = P1, pages[0].list = T[i].list, pages[1].url = "http://root.test/r", pages[1].list = T[i].of_root;
        late_url = first ? P1 : "http://root.test/r";
        CryptoResult r = {.sig = SIG_GOOD, .by_certificate = true, .signed_at = time(NULL)};
        smime_cert_id(path[0], r.fingerprint);
        r.list = smime_list_look(path, 3, NULL, 0, NULL, 0);
        CHECK(wait_fn && r.list.coming, "%s: awaited (%d)", T[i].what, first); // whatever is known already
        if (!smime_list_judge(&r)) r.sig = SIG_UNTRUSTED;
        late_url = NULL;
        arrive();
        smime_look_again(&r);
        if (r.sig == SIG_GOOD && !smime_list_judge(&r)) r.sig = SIG_UNTRUSTED;
        CryptoResult lost = {.sig = SIG_GOOD, .by_certificate = true, .list = {.is = LIST_COMING, .coming = true}, .fingerprint = "of nobody"};
        smime_look_again(&lost);
        CHECK(lost.list.is == LIST_UNSURE && !lost.list.coming);
        CHECK(r.sig == T[i].sig && r.list.is == T[i].is && r.list.unsure == T[i].unsure && !(r.sig == SIG_GOOD && r.list.coming), "%s (%d): sig %d, %d, unsure %d, coming %d", T[i].what, first, r.sig, r.list.is, r.list.unsure, r.list.coming);
    }
    memset(pages, 0, sizeof pages);
    Buf *all[] = {&up, &who, &clean, &replaced, &root_clean, &root_replaced, &root_lost};
    for (int i = 0; i < COUNT(all); i++) buf_free(all[i]);
}
// What a letter brings along itself: that a certificate was withdrawn is believed; that it was not only where the certificate names no address
static void brought_along(void) {
    Buf plain = FROM(.place = P1), nowhere = FROM(.place = NULL), dir = FROM(.place = "/Lists");
    Buf clean = crl_make(&(Crl){.issuer = "CA", .by = &caw, NOW}), at_dir = crl_make(&(Crl){.issuer = "CA", .by = &caw, NOW, .place = "/lists"}), forged = crl_make(&(Crl){.issuer = "CA", .by = &other, NOW}), old = crl_make(&(Crl){.issuer = "CA", .by = &caw, .from = -9999, .to = -3600});
    Buf gone[3];
    Buf *certs[] = {&plain, &nowhere, &dir};
    for (int i = 0; i < 3; i++) gone[i] = crl_make(&(Crl){.issuer = "CA", .by = &caw, NOW, .gone = {{certs[i], 1, -60}}});
    const struct { const char *what; Buf *cert, *list; ListSays is; } T[] = {
        {"clean, but there is an address", &plain, &clean, LIST_UNSURE}, {"withdrawn, whatever the address would say", &plain, &gone[0], LIST_WITHDRAWN},
        {"no place", &nowhere, &clean, LIST_GOOD}, {"no place, withdrawn", &nowhere, &gone[1], LIST_WITHDRAWN}, {"no place, nothing with it", &nowhere, NULL, LIST_NOWHERE},
        {"no place, somebody else's", &nowhere, &forged, LIST_UNSURE}, {"no place, out of date", &nowhere, &old, LIST_UNSURE},
        {"a name in the directory", &dir, &at_dir, LIST_GOOD}, {"a name in the directory, withdrawn", &dir, &gone[2], LIST_WITHDRAWN}, {"a name in the directory, nothing with it", &dir, NULL, LIST_UNSURE},
        {"the list is for another place", &nowhere, &at_dir, LIST_UNSURE},
    };
    for (int i = 0; i < COUNT(T); i++) {
        nothing_kept();
        web_gives(NULL, NULL);
        const Der path[3] = {{(u8 *)T[i].cert->p, T[i].cert->n}, {(u8 *)ca.p, ca.n}, {(u8 *)root.p, root.n}}, with[1] = {{(u8 *)(T[i].list ? T[i].list->p : NULL), T[i].list ? T[i].list->n : 0}};
        const Withdrawn w = smime_list_look(path, 3, NULL, 0, with, T[i].list != NULL);
        CHECK(w.is == T[i].is, "%s: %d %s", T[i].what, w.is, smime_list_why(&w));
    }
    // A current list lies here and is clean; the letter brings a newer one, or an older one that is still current
    Buf held_gone = crl_make(&(Crl){.issuer = "CA", .by = &caw, .from = -30, .to = 3600, .gone = {{&plain, 6, -30}}}), once_held = crl_make(&(Crl){.issuer = "CA", .by = &caw, .from = -900, .to = 3600, .gone = {{&plain, 6, -950}}}), newer = crl_make(&(Crl){.issuer = "CA", .by = &caw, .from = -30, .to = 3600, .gone = {{&plain, 1, -30}}}),
        once = crl_make(&(Crl){.issuer = "CA", .by = &caw, .from = -900, .to = 3600, .gone = {{&plain, 1, -950}}});
    Buf newer_here = crl_make(&(Crl){.issuer = "CA", .by = &caw, .from = -30, .to = 3600, .place = P1, .gone = {{&plain, 1, -30}}}), held_here = crl_make(&(Crl){.issuer = "CA", .by = &caw, .from = -30, .to = 3600, .place = P1, .gone = {{&plain, 6, -30}}});
    const struct { const char *what; Buf *list; ListSays is; int reason; } U[] = {{"newer, withdrawn", &newer, LIST_WITHDRAWN, 1}, {"newer, on hold", &held_gone, LIST_WITHDRAWN, 6}, {"older, on hold: lifted since", &once_held, LIST_GOOD, 0}, {"older, for good", &once, LIST_WITHDRAWN, 1}, {"newer, and only for this place", &newer_here, LIST_WITHDRAWN, 1}, {"newer, on hold, and only for this place", &held_here, LIST_WITHDRAWN, 6}};
    for (int i = 0; i < COUNT(U); i++) {
        nothing_kept();
        web_gives(&clean, NULL);
        const Der path[3] = {{(u8 *)plain.p, plain.n}, {(u8 *)ca.p, ca.n}, {(u8 *)root.p, root.n}}, with = {(u8 *)U[i].list->p, U[i].list->n};
        CHECK(smime_list_look(path, 3, NULL, 0, NULL, 0).is == LIST_GOOD);
        const Withdrawn w = smime_list_look(path, 3, NULL, 0, &with, 1);
        CHECK(w.is == U[i].is && w.reason == U[i].reason && asked == 1, "%s: %d, reason %d", U[i].what, w.is, w.reason);
    }
    Buf *all[] = {&plain, &nowhere, &dir, &clean, &at_dir, &forged, &old, &gone[0], &gone[1], &gone[2], &held_gone, &once_held, &newer, &newer_here, &held_here, &once};
    for (int i = 0; i < COUNT(all); i++) buf_free(all[i]);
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
    buf_add(&job, (u32[]){(u32)name.n, (u32)name.n, 0}, 12), buf_add(&job, name.p, name.n), buf_add(&job, name.p, name.n), buf_add(&job, t.p, t.n);
    const double from = work_s();
    box_do_crl((u8 *)job.p, job.n, &out);
    CHECK(out.n == 112 + 32ul * N, "%zu", out.n);
    CHECK(work_s() - from < 2 * tired(), "%.2f s", work_s() - from);
    for (u32 i = 112; i + 64 <= out.n; i += 32) if (memcmp(out.p + i, out.p + i + 32, 22) >= 0) { CHECK(false, "not in order at %u", i); break; }
    // Whatever stands before it, in any length: no answer, and no reading beyond the end
    for (u32 i = 0; i < 40; i++) { Buf o = {0}; box_do_crl((u8 *)job.p, i, &o); CHECK(!o.n); u32 was[3]; memcpy(was, job.p, 12); memcpy(job.p, (u32[]){i % 2 ? UINT32_MAX : (u32)job.n - i, i * 999, i % 3 ? UINT32_MAX - i : i}, 12); box_do_crl((u8 *)job.p, 300, &o); CHECK(!o.n); memcpy(job.p, was, 12); buf_free(&o); }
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
static Buf openssl_list(const char *reason, i64 when, bool pem) { // reason NULL: nobody is on it, and the list is of now; the others are half a minute older
    char line[200], at[20], of[20], p[300];
    struct tm tm;
    gmtime_r(&(time_t){(time_t)(time(NULL) + when)}, &tm);
    strftime(at, sizeof at, "%y%m%d%H%M%SZ", &tm);
    snprintf(line, sizeof line, "%s\t490101000000Z\t%s%s%s\t1234567890ABCDEF\tunknown\t/CN=Eka\n", reason ? "R" : "V", reason ? at : "", reason && *reason ? "," : "", reason ? reason : "");
    snprintf(p, sizeof p, "%s/o/index.txt", work);
    write_file(p, line, strlen(line), 0600);
    gmtime_r(&(time_t){time(NULL) - (reason ? 30 : 0)}, &tm);
    strftime(of, sizeof of, "%y%m%d%H%M%SZ", &tm);
    CHECK(!sh("openssl ca -config cnf -gencrl -crl_lastupdate %s -crldays 7 -out l.pem && openssl crl -in l.pem -outform DER -out l.der", of));
    return file(pem ? "l.pem" : "l.der");
}
// A letter brings a second certificate of his, to encrypt for, and a list on which that one was withdrawn. The list that lies here is older, and clean
static void second_one(void) {
    Buf older = openssl_list(NULL, 0, false);
    nothing_kept();
    web_gives(&older, NULL);
    CHECK(!sh("openssl req -new -newkey rsa:2048 -nodes -keyout e2.key -out e2.csr -subj /CN=Eka -config cnf && openssl x509 -req -in e2.csr -CA ca.crt -CAkey ca.key -set_serial 0x22 -out e2.crt -days 300 -extfile cnf -extensions leaf"
              " && openssl x509 -in e2.crt -outform DER -out e2.der && openssl cms -sign -binary -signer e.crt -inkey e.key -certfile e2.crt -in part -outform DER -out two.der"
              " && printf 'R\\t490101000000Z\\t260101000000Z,keyCompromise\\t22\\tunknown\\t/CN=Eka\\n' >index.txt && openssl ca -config cnf -gencrl -crldays 7 -out l.pem && openssl crl -in l.pem -outform DER -out l.der"));
    Buf cms = file("two.der"), list = file("l.der"), cert = file("e2.der"), part_ = file("part"), all = {0}, mail = {0};
    // The list goes behind the certificates: SignedData { version, digests, content, [0] certificates, [1] lists, signers }
    Der d = {(u8 *)cms.p, cms.n};
    DerItem seq, oid, wrap, in, it;
    CHECK(der_next(&d, &seq) && der_next(&seq.body, &oid) && der_next(&seq.body, &wrap) && der_next(&wrap.body, &in));
    const size_t a = der_open(&all, 0x30);
    buf_add(&all, oid.whole.p, oid.whole.n);
    const size_t b = der_open(&all, 0xA0), c = der_open(&all, 0x30);
    while (der_next(&in.body, &it)) {
        buf_add(&all, it.whole.p, it.whole.n);
        if (it.tag == 0xA0) { const size_t l = der_open(&all, 0xA1); buf_add(&all, list.p, list.n); der_close(&all, l); }
    }
    der_close(&all, c), der_close(&all, b), der_close(&all, a);
    buf_fmt(&mail, "From: Eka <eka@x.test>\r\nContent-Type: multipart/signed; protocol=\"application/pkcs7-signature\"; micalg=sha-256; boundary=\"b\"\r\n\r\n--b\r\n%s\r\n--b\r\nContent-Type: application/pkcs7-signature\r\nContent-Transfer-Encoding: base64\r\n\r\n", part_.p);
    base64_encode(all.p, all.n, true, &mail);
    buf_str(&mail, "\r\n--b--\r\n");
    char p[300], id[65];
    snprintf(p, sizeof p, "%s/o/two.eml", work);
    write_file(p, mail.p, mail.n, 0600);
    const CryptoResult r = opened("two.eml");
    smime_cert_id((Der){(u8 *)cert.p, cert.n}, id);
    CHECK(r.sig == SIG_GOOD && r.list.is == LIST_GOOD, "%d %d %s", r.sig, r.list.is, r.error);
    CHECK(of_note(id).reason == 1 && of_note(id).when && asked == 1, "%d", of_note(id).reason);
    forget_it(id), forget_it(r.fingerprint);
    Buf *of[] = {&older, &cms, &list, &cert, &part_, &all, &mail};
    for (int i = 0; i < COUNT(of); i++) buf_free(of[i]);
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
    char eka[72] = "";
    for (int i = 0; i < COUNT(T); i++) for (int late = 0; late < 2; late++) { // the list is here at once; or it comes when the letter is open already
        Buf l = openssl_list(T[i].reason, T[i].when, i & 1);
        nothing_kept();
        web_gives(&l, NULL);
        slow = late;
        if (*eka) forget_it(eka); // and what was found out about it
        CryptoResult r = opened(T[i].letter);
        snprintf(eka, sizeof eka, "%s", r.fingerprint);
        if (late) {
            CHECK(r.sig == SIG_GOOD && r.list.is == LIST_COMING && !r.error[0] && smime_has("eka@x.test", false));
            arrive();
            CHECK(news == 1, "%d", news);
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
            lists_gone();
            web_gives(NULL, NULL);
            CHECK(smime_has("eka@x.test", false) == may);
            CertInfo k[4];
            CHECK(smime_certs(k, 4) == 1 && !k[0].withdrawn == may);
            // A later list does not name it any more. That lifts a hold; what was withdrawn for good stays so (RFC 5280, 3.3), whatever a list says
            const bool lifts = may || strstr(T[i].reason, "hold");
            const bool counts = lifts || (T[i].when > 0 && strstr("superseded cessationOfOperation affiliationChanged", *T[i].reason ? T[i].reason : "none")); // this letter bears the date of now
            Buf clean = openssl_list(NULL, 0, false);
            lists_gone();
            web_gives(&clean, NULL);
            r = opened("now.eml");
            CHECK(r.list.is == (lifts ? LIST_GOOD : LIST_WITHDRAWN) && smime_has("eka@x.test", false) == lifts && r.sig == (counts ? SIG_GOOD : SIG_UNTRUSTED), "%s: %d %d %s", T[i].reason ? T[i].reason : "none", r.sig, r.list.is, smime_list_why(&r.list));
            buf_free(&clean);
        }
        buf_free(&out), buf_free(&l);
    }
    forget_it(eka);
    // A delta as openssl makes it, of a certificate that was withdrawn since (it never says that a hold was lifted)
    {
        Cert c, up;
        Buf der = {0}, pem = file("e.crt"), root_pem = file("ca.crt"), root_der = {0}, base = openssl_list(NULL, 0, false);
        const char *at = pem.p, *at2 = root_pem.p;
        CHECK(pem_next(&at, pem.p + pem.n, "CERTIFICATE", &der) && cert_parse((u8 *)der.p, der.n, &c) && pem_next(&at2, root_pem.p + root_pem.n, "CERTIFICATE", &root_der) && cert_parse((u8 *)root_der.p, root_der.n, &up));
        CHECK(!sh("cp l.pem base.pem"));
        Buf whole = openssl_list("keyCompromise", -60, false);
        CHECK(!sh("openssl crl -in base.pem -gendelta l.pem -key ca.key -sha256 -outform DER -out delta.der"));
        Buf delta = file("delta.der"), both[2] = {0};
        Head h[2];
        const Der names = {0}, root_way = {(u8 *)root_der.p, root_der.n};
        const CrlWant want = {c.issuer, c.issuer, names};
        CHECK(table_make((Der){(u8 *)base.p, base.n}, &want, &root_way, 1, &both[0], &h[0]) && table_make((Der){(u8 *)delta.p, delta.n}, &want, &root_way, 1, &both[1], &h[1]) && h[1].delta && !h[0].delta);
        Changed is = {0};
        CHECK(goes_with(&both[0], &h[0], &both[1], &h[1]));
        lay_over(&both[1], &h[1], c.serial, NULL, &is);
        CHECK(is.on && is.e.reason == 1);
        Buf *all[] = {&der, &pem, &root_pem, &root_der, &base, &whole, &delta, &both[0], &both[1]};
        for (int i = 0; i < COUNT(all); i++) buf_free(all[i]);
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
    forget_it(eka);
    second_one();
    // Of a certificate that nobody vouches for, nobody is asked: anybody could name an address of his in it
    smime_lists_store(NULL);
    nothing_kept();
    CHECK(!sh("openssl req -x509 -newkey rsa:2048 -nodes -keyout own.key -out own.crt -days 90 -subj /CN=Own -config cnf -extensions leaf && { printf 'From: Eka <eka@x.test>\\r\\n'; openssl cms -sign -binary -signer own.crt -inkey own.key -in part; } >own.eml"));
    r = opened("own.eml");
    CHECK(r.sig == SIG_UNTRUSTED && r.list.is == LIST_NONE && !asked);
    Buf own = file("own.crt");
    CHECK(smime_import((u8 *)own.p, own.n, "", err)); // also not when the person herself trusts it
    r = opened("own.eml");
    CHECK(r.sig == SIG_GOOD && r.list.is == LIST_ITSELF && lists_mean(&r.list) == LISTS_CLEAR && !asked, "%d %d %s", r.sig, r.list.is, r.error);
    buf_free(&own), buf_free(&l);
}

// ── Several at once ─────────────────────────────────────────────
// One thread looks with the clean list that lies here, without a pause; meanwhile a letter brings the newer one, on which it is withdrawn for good. Both read
// what is written beside the certificate and write there: none of them may take the other's word back
static _Atomic bool race_over;
static void *looks_clean(void *user) { (void)user; while (!race_over) { const Der path[3] = {{(u8 *)leaf.p, leaf.n}, {(u8 *)ca.p, ca.n}, {(u8 *)root.p, root.n}}; smime_list_look(path, 3, NULL, 0, NULL, 0); } return NULL; }
static void *deletes(void *user) { while (!race_over) { char err[CRYPT_ERR]; smime_delete(user, false); smime_store_add((Der){(u8 *)leaf.p, leaf.n}, NULL, 0, err); } return NULL; }
static void two_at_once(void) {
    char err[CRYPT_ERR], id[65];
    const Der path[3] = {{(u8 *)leaf.p, leaf.n}, {(u8 *)ca.p, ca.n}, {(u8 *)root.p, root.n}};
    smime_cert_id(path[0], id);
    Buf clean = crl_make(&(Crl){.issuer = "CA", .by = &caw, .from = -600, .to = 3600}), gone = crl_make(&(Crl){.issuer = "CA", .by = &caw, .from = -30, .to = 3600, .gone = {{&leaf, 1, -30}}});
    const Der with = {(u8 *)gone.p, gone.n};
    int lost = 0, sealed = 0, odd = 0;
    for (int i = 0; i < 480; i++) { // the last of them: it is deleted and comes back meanwhile
        nothing_kept();
        CHECK(smime_store_add(path[0], NULL, 0, err));
        web_gives(&clean, NULL);
        smime_list_look(path, 3, NULL, 0, NULL, 0);
        pthread_t t;
        race_over = false;
        CHECK(!pthread_create(&t, NULL, i < 400 ? looks_clean : deletes, id));
        odd += smime_list_look(path, 3, NULL, 0, &with, 1).is != LIST_WITHDRAWN;
        race_over = true;
        pthread_join(t, NULL);
        int reason;
        i64 of;
        Memo m;
        if (smime_store_withdrawn_when(id, &reason, &of) && reason == 1 && memo_read(id, &m) == NOTE_READ && m.reason == 1) continue; // it is known, and on the disk
        lost++;
        Buf out = {0};
        sealed += smime_encrypt("x", 1, (const char *const[]){"leaf@x.test", NULL}, &out, err);
        buf_free(&out);
    }
    CHECK(!odd && !lost && !sealed, "%d were not withdrawn, %d were and that was lost, for %d of them it was encrypted", odd, lost, sealed);
    // Whoever comes by whichever way: what was for good stays, and becomes only worse
    const i64 later = time(NULL) + 86400;
    Memo clear = {0};
    memo_word(&clear, later, 0, 0, CRL_ALL, 0);
    const Memo held_ = withdrawn_for(HOLD, 5, later), replaced = withdrawn_for(4, 5, later), nothing = {0};
    const struct { const char *what; const Memo *said; Withdrawn w; } T[] = {
        {"a clean list of tomorrow", &clear, {.is = LIST_GOOD, .of = later}}, {"on hold", &held_, {.is = LIST_GOOD}}, {"replaced", &replaced, {.is = LIST_GOOD}},
        {"nothing is known", &nothing, {.is = LIST_UNSURE, .unsure = true}}, {"nobody looks", &nothing, {.is = LIST_OFF}}, {"nobody could", &nothing, {.is = LIST_ITSELF}}, {"nothing", &nothing, {0}}, {"it is awaited", &nothing, {.is = LIST_COMING, .coming = true}},
        {"it is no longer good for anything", &nothing, {.is = LIST_OVER}},
    };
    for (int i = 0; i < COUNT(T); i++) {
        const Withdrawn w = smime_store_settle(id, T[i].said, T[i].w);
        const Memo m = of_note(id);
        CHECK(w.is == LIST_WITHDRAWN && w.reason == 1 && m.when && m.reason == 1, "%s: %d %d", T[i].what, w.is, m.reason);
    }
    // Killed at any moment between two writes, it is the old or the new one, never something in between or nothing
    int bad = 0;
    #define SOMEBODY "0123456789012345678901234567890123456789012345678901234567890123"
    CHECK(memo_write(&(Memo){.when = 1700000000, .reason = 1, .of = 1700000000, .id = SOMEBODY}));
    for (int i = 0; i < 60; i++) {
        const pid_t pid = fork();
        if (!pid) {
            for (i64 k = 0;; k++) memo_write(&(Memo){.when = 1700000000 + k % 2 * 77777777777, .reason = k % 2 ? 10 : 1, .of = 1700000000, .id = SOMEBODY});
        }
        usleep((useconds_t)(3000 + i * 171));
        kill(pid, SIGKILL);
        waitpid(pid, NULL, 0);
        const Memo m = of_note(SOMEBODY);
        bad += !(m.reason == 1 ? m.when == 1700000000 : m.reason == 10 && m.when == 1700000000 + 77777777777) || m.of != 1700000000;
    }
    CHECK(!bad, "%d of 60", bad);
    // A full disk, and the clean one comes after it
    nothing_kept();
    char keys[200];
    snprintf(keys, sizeof keys, "%s/fosta/keys", work);
    forget_it(id);
    CHECK(!chmod(keys, 0500));
    web_gives(&clean, NULL);
    CHECK(smime_list_look(path, 3, NULL, 0, &with, 1).is == LIST_WITHDRAWN && unsaved.n == 1);
    pthread_t t[4];
    race_over = false;
    for (int i = 0; i < 4; i++) CHECK(!pthread_create(&t[i], NULL, looks_clean, NULL));
    usleep(100000);
    CHECK(!chmod(keys, 0700));
    usleep(100000);
    race_over = true;
    for (int i = 0; i < 4; i++) pthread_join(t[i], NULL);
    Memo m;
    CHECK(!unsaved.n && memo_read(id, &m) == NOTE_READ && m.reason == 1 && look(&leaf).is == LIST_WITHDRAWN, "%d %d", unsaved.n, m.reason);
    forget_it(id), forget_it(SOMEBODY);
    buf_free(&clean), buf_free(&gone);
}
// ── What is asked ───────────────────────────────────────────────
static Withdrawn awaited(const char *mail, char id[65]) { Withdrawn w = {0}; HAPPENS((w = smime_list_of(mail, id), !w.coming)); return w; }
static bool seals(const char *mail) { char err[CRYPT_ERR]; Buf out = {0}; const bool ok = smime_encrypt("x", 1, (const char *const[]){mail, NULL}, &out, err); CHECK(ok || (!out.n && smime_in_doubt(err)), "%s", err); buf_free(&out); return ok; }
static void what_is_asked(void) {
    // Every value there is, with and without what may come with it: only what is named here goes without a question
    for (int is = LIST_NONE; is <= LIST_WITHDRAWN + 3; is++) for (int k = 0; k < 4; k++) {
        const Withdrawn w = {.is = (ListSays)is, .coming = k & 1, .unsure = k & 2};
        const ListsMean want = is == LIST_WITHDRAWN ? LISTS_GONE : k & 1 || is == LIST_COMING ? LISTS_WAIT : is == LIST_OFF || (!(k & 2) && (is == LIST_GOOD || is == LIST_ITSELF)) ? LISTS_CLEAR : LISTS_ASK;
        CHECK(lists_mean(&w) == want, "%d %d", is, k);
        StoredCert x = {.id = "AB"};
        CHECK(smime_may_seal(&x, &w) == (want == LISTS_CLEAR), "%d %d", is, k);
        Doubt d;
        smime_doubt("AB", &w, d);
        smime_accept((char *[]){d, NULL});
        CHECK(smime_may_seal(&x, &w) == (want != LISTS_GONE), "%d %d, and she was asked", is, k); // what is known she cannot take back
        smime_accept(NULL);
        smime_doubt("CD", &w, d);
        smime_accept((char *[]){d, NULL});
        CHECK(smime_may_seal(&x, &w) == (want == LISTS_CLEAR), "%d %d, and she was asked about somebody else", is, k);
        const Withdrawn other_ = {.is = LIST_UNSURE, .unsure = true, .why = TOO_OLD};
        smime_doubt("AB", &other_, d);
        smime_accept((char *[]){d, NULL});
        CHECK(smime_may_seal(&x, &w) == (want == LISTS_CLEAR), "%d %d, and she was asked about something else", is, k);
        smime_accept(NULL);
    }
    // Kept without the authority between it and the root: there is a list, and nobody can look at it
    char err[CRYPT_ERR], id[65], idc[65];
    const Der c = {(u8 *)leaf.p, leaf.n}, up = {(u8 *)ca.p, ca.n};
    Buf clean = crl_make(&(Crl){.issuer = "CA", .by = &caw, NOW});
    smime_cert_id(up, idc), forget_it(idc);
    nothing_kept();
    web_gives(&clean, NULL);
    CHECK(smime_store_add(c, NULL, CAP_TRUSTED, err));
    Withdrawn w = awaited("leaf@x.test", id);
    CHECK(w.is == LIST_UNSURE && w.unsure && w.why == NO_CHAIN && lists_mean(&w) == LISTS_ASK && !asked && *smime_list_why(&w), "%d %d", w.is, w.why);
    CHECK(!seals("leaf@x.test"));
    Doubt d;
    smime_doubt(id, &w, d);
    smime_accept((char *[]){d, NULL});
    CHECK(seals("leaf@x.test"));
    smime_accept(NULL);
    CHECK(!seals("leaf@x.test")); // for that letter only
    CHECK(smime_store_add(up, NULL, 0, err)); // and with it he is found
    anew();
    w = awaited("leaf@x.test", id);
    CHECK(w.is == LIST_GOOD && lists_mean(&w) == LISTS_CLEAR && asked == 1 && seals("leaf@x.test"), "%d %s", w.is, smime_list_why(&w));
    // The person does not want anybody to look: she has said so in the settings, and is not asked at each letter
    lists_gone();
    smime_lists_allow(false);
    w = awaited("leaf@x.test", id);
    CHECK(w.is == LIST_OFF && lists_mean(&w) == LISTS_CLEAR && seals("leaf@x.test"), "%d", w.is);
    smime_lists_allow(true);
    HAPPENS((w = smime_list_of("leaf@x.test", id), w.is == LIST_GOOD)); // he is looked at once more now, and that has to be over before it is counted again
    CHECK(w.is == LIST_GOOD, "%d", w.is);
    // More people than are remembered at a time would be pushed out by each other, and be unknown for ever
    enum { MANY = 600 };
    static char ids[MANY][65];
    nothing_kept();
    web_gives(&clean, NULL);
    for (int i = 0; i < MANY; i++) {
        char name[20], san[40];
        snprintf(name, sizeof name, "m%d", i), snprintf(san, sizeof san, "@m%d@x.test", i);
        Buf m = cert_make(&(Spec){.subject = name, .issuer = "CA", .key = &leafk, .by = &caw, .san = san, .eku = "m", .place = HERE});
        smime_cert_id((Der){(u8 *)m.p, m.n}, ids[i]);
        char at[300];
        snprintf(at, sizeof at, "%s/fosta/keys/%.64s.crt", work, ids[i]);
        FILE *f = fopen(at, "w"); // as smime_store_add does, without waiting for the disk each time
        CHECK(f && fwrite(m.p, m.n, 1, f) == 1 && !fclose(f));
        buf_free(&m);
    }
    int open = 0;
    const double from = work_s();
    for (int round = 0; round < 400; round++) {
        open = 0;
        for (int i = 0; i < MANY; i++) { char mail[40]; snprintf(mail, sizeof mail, "m%d@x.test", i); const Withdrawn x = smime_list_of(mail, id); open += lists_mean(&x) != LISTS_CLEAR; }
        if (!open) break;
        usleep(20000);
    }
    CHECK(!open && asked == 1, "of %d people %d were still not known after %.1f s of work, asked %d times", MANY, open, work_s() - from, asked);
    for (int i = 0; i < MANY; i++) forget_it(ids[i]);
    smime_cert_id(c, id), forget_it(id), forget_it(idc);
    buf_free(&clean);
}

// ── One record ──────────────────────────────────────────────────
static i64 day_of(const Buf *list) { Der tbs = {0}; Cert c; CrlHead h = {0}; CHECK(cert_parse((u8 *)ca.p, ca.n, &c) && crl_signed((Der){(u8 *)list->p, list->n}, &c, &tbs)); Table t = {0}; const CrlWant want = {c.subject, c.subject, {0}}; crl_read(tbs, &want, &h, put_entry, &t); buf_free(&t.out); return h.from; }
typedef struct { Buf der; int number, base, reasons, entry; i64 day; bool over; } Word_; // entry: -1 not on it, else the reason, 8: taken off; base: of a delta, else 0; over: it has run out
// What has to come out, worked out slowly: each time from everything that was ever heard, in whatever order
typedef Vec(Word_ *) Round_;
static bool fits_(const Word_ *d, const Word_ *f) { return d->base && !d->over && d->reasons == f->reasons && d->base <= f->number && d->number > f->number; }
static void judge_(const Round_ *rounds, int n, int *is, int *reason, bool *good) { // rounds: each with what came at once. good: whether the last one alone shows that it is well
    *is = 0, *good = false;
    i64 newest[9] = {0};
    int nth[9] = {0}, scope[9] = {0};
    bool on[9] = {0};
    // Of two of one second the one with the higher number, if both are about the same reasons; else the hold
    #define SAYS(w, day_, number_, hold) { for (int q = 1; q < 9; q++) if ((w)->reasons >> q & 1) { \
        const bool after = (day_) != newest[q] ? (day_) > newest[q] : scope[q] == (w)->reasons && nth[q] != (number_) ? (number_) > nth[q] : (hold) && !on[q]; \
        if (after) newest[q] = (day_), nth[q] = (number_), scope[q] = (w)->reasons, on[q] = (hold); } }
    for (int i = 0; i < n; i++) {
        int known_ = 0;
        bool doubt_ = false;
        for (int k = 0; k < rounds[i].n; k++) {
            const Word_ *w = rounds[i].v[k];
            if (w->entry >= 0 && w->entry != 6 && w->entry != 8) { const bool bad = w->entry != 4; if (!*is || (bad && *reason == 4)) *reason = w->entry; *is = 2; }
            if (w->entry == 6 && w->base) SAYS(w, w->day, w->number, true)
            if (w->base) continue;
            const Word_ *last = NULL;
            for (int m = 0; m < rounds[i].n && !w->over; m++) {
                const Word_ *d = rounds[i].v[m];
                if (fits_(d, w)) { if (!last || d->number > last->number) last = d; } else doubt_ |= d->base && !d->over && d->number > w->number;
            }
            const int says = last && last->entry >= 0 ? last->entry : w->entry;
            const i64 day = last ? last->day : w->day;
            const int number = last ? last->number : w->number;
            if (says == 6) { SAYS(w, day, number, true) } else if (says < 0 || says == 8) { SAYS(w, day, number, false) if (!w->over) known_ |= w->reasons; }
        }
        *good = known_ == 0x1FE && !doubt_;
    }
    if (*is) return;
    for (int b = 1; b < 9; b++) if (on[b]) *is = 1, *reason = 6;
}
static void by_chance(void) {
    enum { WORLDS = 150, LISTS = 10, ROUNDS = 7 };
    char err[CRYPT_ERR], id[65];
    Buf who = FROM(.place = NULL);
    const Der path[3] = {{(u8 *)who.p, who.n}, {(u8 *)ca.p, ca.n}, {(u8 *)root.p, root.n}};
    smime_cert_id(path[0], id);
    const u32 seed = getenv("SEED") ? (u32)atoi(getenv("SEED")) : 1, worlds = getenv("WORLDS") ? (u32)atoi(getenv("WORLDS")) : WORLDS;
    int met[3] = {0}, wrong = 0;
    for (u32 world = seed; world < seed + worlds && wrong < 5; world++) {
        u32 x = world * 2654435761u | 1;
        #define DICE(n) ((x ^= x << 13, x ^= x >> 17, x ^= x << 5) % (u32)(n))
        nothing_kept();
        CHECK(smime_store_add(path[0], NULL, 0, err));
        Word_ w[LISTS] = {0};
        const bool calm = DICE(2); // no withdrawal for good, which would hide everything else
        for (int i = 0; i < LISTS; i++) {
            static const char *const some[] = {NULL, NULL, NULL, "12", "345678", "1678"};
            static const int bits[] = {0x1FE, 0x1FE, 0x1FE, 6, 0x1F8, 0x1C2}, entries[] = {-1, -1, -1, 6, 6, 8, 4, 1};
            const int part = (int)DICE(6), day = (int)DICE(6);
            w[i].number = 1 + 2 * day + (int)DICE(2), w[i].reasons = bits[part], w[i].over = !DICE(6);
            w[i].base = day && !DICE(3) ? 1 + (int)DICE(2 * day + 2) : 0;
            if (w[i].base > w[i].number) w[i].base = w[i].number;
            w[i].entry = entries[DICE(calm ? 6 : 8)];
            if (w[i].entry == 8 && !w[i].base) w[i].entry = -1;
            w[i].der = crl_make(&(Crl){.issuer = "CA", .by = &caw, .from = -7000 + 1000 * day, .to = w[i].over ? -700 : 5000, .number = w[i].number, .base = w[i].base, .partly = some[part], .gone = {{w[i].entry < 0 ? &second : &who, w[i].entry < 0 ? 1 : w[i].entry, -8000}}});
            w[i].day = day_of(&w[i].der);
        }
        Round_ heard[ROUNDS] = {0};
        struct { int met[3], wrong; } *told = mmap(NULL, sizeof *told, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
        pid_t child = 0; // the program that looks: killed after some of the rounds, and another one goes on with what lies on the disk
        for (int i = 0; i < ROUNDS; i++) {
            const int n = (int)DICE(5);
            Der with[5];
            for (int k = 0; k < n; k++) { Word_ *one = &w[DICE(LISTS)]; vec_push(&heard[i], one); with[k] = (Der){(u8 *)one->der.p, one->der.n}; }
            const bool kills = !DICE(3) || i == ROUNDS - 1;
            if (child > 0) { if (kills) child = 0; continue; } // this round was the last one's
            fflush(stdout);
            if (!child && (child = fork()) > 0) { int how; waitpid(child, &how, 0); CHECK(WIFSIGNALED(how) && WTERMSIG(how) == SIGKILL); if (kills) child = 0; continue; }
            child = -1;
            const Withdrawn got = smime_list_look(path, 3, NULL, 0, with, n);
            int is, reason = 0;
            bool good;
            judge_(heard, i + 1, &is, &reason, &good);
            const bool right = is ? got.is == LIST_WITHDRAWN && got.reason == reason : good ? got.is == LIST_GOOD : got.is != LIST_GOOD && got.is != LIST_WITHDRAWN;
            told->met[is ? 2 : good]++;
            if (!right) {
                told->wrong++;
                printf("world %u, round %d: %d, reason %d (%s), but %s %d\n", world, i, got.is, got.reason, smime_list_why(&got), is ? "withdrawn" : good ? "good" : "not known", reason);
                for (int a = 0; a <= i; a++) for (int k = 0; k < heard[a].n; k++) { const Word_ *o = heard[a].v[k]; printf("    %d: day %lld number %d base %d reasons %x entry %d%s\n", a, (long long)o->day % 10000, o->number, o->base, o->reasons, o->entry, o->over ? " over" : ""); }
            }
            fflush(stdout);
            if (kills) kill(getpid(), SIGKILL);
        }
        for (int i = 0; i < 3; i++) met[i] += told->met[i];
        wrong += told->wrong;
        munmap(told, sizeof *told);
        for (int i = 0; i < ROUNDS; i++) vec_free(&heard[i]);
        for (int i = 0; i < LISTS; i++) buf_free(&w[i].der);
    }
    CHECK(!wrong && (worlds < 150 || (met[0] > 30 && met[1] > 30 && met[2] > 30)), "%d %d %d", met[0], met[1], met[2]);
    forget_it(id);
    buf_free(&who);
}
static void takes_long(void) { sleep(5); }
static char gone_while[65];
static void withdraws(void) { smime_store_settle(gone_while, &(Memo){.when = 1700000000, .reason = 1, .of = 1700000000}, (Withdrawn){0}); }
static void third_look(void) {
    enum { H = 3600 };
    char err[CRYPT_ERR], id[65], id2[65], idc[65], key[65];
    const Der path[3] = {{(u8 *)leaf.p, leaf.n}, {(u8 *)ca.p, ca.n}, {(u8 *)root.p, root.n}};
    smime_cert_id(path[0], id), smime_cert_id((Der){(u8 *)second.p, second.n}, id2), smime_cert_id(path[1], idc);
    // 1: one is withdrawn while the other is being looked at
    Buf clean = crl_make(&(Crl){.issuer = "CA", .by = &caw, NOW});
    for (int who = 0; who < 2; who++) { // himself; the authority above both
        nothing_kept();
        web_gives(&clean, NULL);
        CHECK(smime_store_add(path[0], NULL, 0, err) && smime_store_add((Der){(u8 *)second.p, second.n}, NULL, 0, err) && smime_store_add(path[1], NULL, 0, err));
        const char *const both[] = {"leaf@x.test", "second@x.test", NULL};
        Buf out = {0};
        CHECK(smime_encrypt("x", 1, both, &out, err) && out.n, "%s", err);
        out.n = 0;
        memcpy(gone_while, who ? idc : id, sizeof gone_while);
        pthread_mutex_lock(&mu);
        for (int i = 0; i < tables.n; i++) buf_free(&tables.v[i].table);
        tables.n = 0;
        pthread_mutex_unlock(&mu);
        during = withdraws, during_at = 3; // two lists for the first person, who is well then; and now it is looked at the second
        CHECK(!smime_encrypt("x", 1, both, &out, err) && !out.n && strstr(err, "withdrawn"), "%d: %s", who, err);
        CHECK(!during);
        during = NULL;
        buf_free(&out);
    }
    // 2: an older hold does not take the place of a newer one
    nothing_kept();
    CHECK(smime_store_add(path[0], NULL, 0, err));
    const i64 now = time(NULL);
    Memo m = withdrawn_for(HOLD, now - 30, now - 30);
    smime_store_settle(id, &m, (Withdrawn){0});
    m = withdrawn_for(HOLD, now - 50, now - 50);
    smime_store_settle(id, &m, (Withdrawn){0});
    m = (Memo){0}, memo_word(&m, now - 40, 0, 0, CRL_ALL, 0);
    CHECK(smime_store_settle(id, &m, (Withdrawn){.is = LIST_GOOD}).is == LIST_WITHDRAWN);
    // 3: nor does a list for other reasons lift it
    m = (Memo){0}, memo_word(&m, now - 10, 0, 0, 2 | 4, 0);
    CHECK(smime_store_settle(id, &m, (Withdrawn){.is = LIST_GOOD}).is == LIST_WITHDRAWN);
    m = (Memo){0}, memo_word(&m, now - 10, 0, 0, CRL_ALL, 0);
    CHECK(smime_store_settle(id, &m, (Withdrawn){.is = LIST_GOOD}).is == LIST_GOOD);
    // 9: what a power cut can leave of a record. One of its two places is written at a time: cut off anywhere, or rubbish in it, the other one holds
    char file_[300], note[2 * SLOT];
    snprintf(file_, sizeof file_, "%s/fosta/keys/%s.withdrawn", work, id);
    for (int i = 0; i < 2; i++) {
        m = withdrawn_for(i ? 1 : 4, now, now);
        Buf before = {0}, after = {0};
        CHECK(read_file(file_, &before) && before.n == sizeof note);
        CHECK(smime_store_settle(id, &m, (Withdrawn){0}).is == LIST_WITHDRAWN && read_file(file_, &after) && after.n == sizeof note);
        int worst = 0;
        const Memo new_ = of_note(id);
        CHECK(write_file(file_, before.p, before.n, 0600));
        const Memo old = of_note(id);
        for (int how = 0; how < 3; how++) for (int k = 0; k <= 2 * SLOT; k += 61) {
            memcpy(note, before.p, sizeof note);
            for (int b = 0; b < 2 * SLOT; b++) if (before.p[b] != after.p[b] || b / SLOT == (memcmp(before.p, after.p, SLOT) ? 0 : 1)) note[b] = b < k ? after.p[b] : how == 0 ? before.p[b] : how == 1 ? 0 : (char)(b * 37 + k);
            CHECK(write_file(file_, note, sizeof note, 0600));
            const Memo is = of_note(id);
            worst |= !same_words(&is, &old) && !same_words(&is, &new_);
        }
        CHECK(!worst, "%d", i);
        CHECK(write_file(file_, after.p, after.n, 0600));
        buf_free(&before), buf_free(&after);
    }
    // And what cannot be read at all is not "nothing": nobody writes over it, and it is asked. Only "for good" goes in
    memset(note, 'x', sizeof note);
    const struct { const char *what; size_t n; } L[] = {{"rubbish", sizeof note}, {"empty", 0}, {"half", SLOT}, {"some letters", 9}};
    for (int i = 0; i < COUNT(L); i++) {
        CHECK(write_file(file_, note, L[i].n, 0600));
        anew();
        web_gives(&clean, NULL);
        Withdrawn w = smime_list_look(path, 3, NULL, 0, NULL, 0);
        CHECK(w.is == LIST_UNSURE && lists_mean(&w) == LISTS_ASK && strstr(smime_list_why(&w), "cannot be read") && of_note(id).reason == -1, "%s: %d", L[i].what, w.is);
    }
    // What is said against him now counts at once, beside that
    for (int hold = 0; hold < 2; hold++) {
        CHECK(write_file(file_, note, 9, 0600));
        lists_gone();
        Buf on = crl_make(&(Crl){.issuer = "CA", .by = &caw, .from = -40, .to = H, .gone = {{&leaf, hold ? 6 : 1, -40}}});
        web_gives(&on, NULL);
        Withdrawn w = smime_list_look(path, 3, NULL, 0, NULL, 0);
        CHECK(w.is == LIST_WITHDRAWN && w.reason == (hold ? 6 : 1) && lists_mean(&w) == LISTS_GONE, "%d: %d %d", hold, w.is, w.reason);
        lists_gone();
        web_gives(&clean, NULL); // from before
        Buf old = crl_make(&(Crl){.issuer = "CA", .by = &caw, .from = -900, .to = H});
        web_gives(&old, NULL);
        w = smime_list_look(path, 3, NULL, 0, NULL, 0);
        char e[CRYPT_ERR];
        Buf out = {0};
        Doubt yes;
        smime_doubt(id, &w, yes), smime_accept((char *[]){yes, NULL});
        CHECK(w.is == LIST_WITHDRAWN && !smime_encrypt("x", 1, (const char *const[]){"leaf@x.test", NULL}, &out, e), "%d: %d", hold, w.is);
        smime_accept(NULL);
        if (hold) { // a newer one lifts it, and then it is as it was: not known
            lists_gone();
            Buf lifts = crl_make(&(Crl){.issuer = "CA", .by = &caw, .from = -5, .to = H});
            web_gives(&lifts, NULL);
            w = smime_list_look(path, 3, NULL, 0, NULL, 0);
            CHECK(w.is == LIST_UNSURE && strstr(smime_list_why(&w), "cannot be read") && of_note(id).reason == -1, "%d", w.is);
            buf_free(&lifts);
        } else CHECK(of_note(id).reason == 1); // for good is written over it
        buf_free(&on), buf_free(&old), buf_free(&out);
    }
    unsaved.n = 0;
    lists_gone(), web_gives(&clean, NULL);
    CHECK(!unlink(file_) && !mkdir(file_, 0700) && smime_list_look(path, 3, NULL, 0, NULL, 0).is == LIST_UNSURE && !rmdir(file_));
    CHECK(smime_list_look(path, 3, NULL, 0, NULL, 0).is == LIST_GOOD); // and certainly nothing there
    m = withdrawn_for(1, now, now);
    CHECK(write_file(file_, note, 9, 0600) && smime_store_settle(id, &m, (Withdrawn){0}).is == LIST_WITHDRAWN && of_note(id).reason == 1);
    // As the versions before have written it
    CHECK(write_file(file_, "1700000000 1", 12, 0600) && of_note(id).reason == 1 && of_note(id).when == 1700000000);
    CHECK(write_file(file_, "1700000000 6", 12, 0600) && of_note(id).on[0].held == 1700000000 && of_note(id).on[7].held == 1700000000 && !of_note(id).when);
    // 4: a large one takes the place of the small one that is in memory, or takes it out; and what the disk did not take stays there
    nothing_kept();
    Buf small = {0}, large = {0}, got = {0};
    buf_str(&small, "small");
    for (int i = 0; i < 300000; i++) buf_str(&large, "large");
    memset(key, 'A', 64), key[64] = 0;
    Head h;
    table_hold(key, &small, true), d_put(key, large.p, large.n), table_hold(key, &large, true);
    table_get(&WEB, key, &got, &h);
    CHECK(got.n == large.n, "%zu", got.n);
    table_hold(key, &small, false);
    for (int i = 0; i < 9; i++) { char other_[65]; memset(other_, 'B' + i, 64), other_[64] = 0; table_hold(other_, &small, true); }
    table_get(&WEB, key, &got, &h);
    CHECK(got.n == small.n && tables.n <= 5, "%zu", got.n); // older is what lies on the disk
    buf_free(&small), buf_free(&large), buf_free(&got);
    // 5: more than is looked at: nothing of it is left out in silence
    Buf gone = crl_make(&(Crl){.issuer = "CA", .by = &caw, NOW, .gone = {{&leaf, 1, -30}}}), strange = crl_make(&(Crl){.issuer = "Nobody", .by = &other, NOW}), nowhere = FROM(.place = NULL);
    for (int n = 15; n < 18; n++) {
        Der many[18];
        nothing_kept();
        web_gives(&clean, NULL);
        for (int i = 0; i < n; i++) many[i] = (Der){(u8 *)strange.p, strange.n};
        many[n] = (Der){(u8 *)gone.p, gone.n};
        const Withdrawn w = smime_list_look(path, 3, NULL, 0, many, n + 1);
        CHECK(n == 15 ? w.is == LIST_WITHDRAWN : w.is == LIST_UNSURE && strstr(smime_list_why(&w), "more lists"), "%d: %d", n, w.is);
    }
    { // and that it was more is still known when the web has answered
        Der many[17];
        nothing_kept();
        web_gives(&clean, NULL), slow = true;
        for (int i = 0; i < 17; i++) many[i] = i < 16 ? (Der){(u8 *)strange.p, strange.n} : (Der){(u8 *)gone.p, gone.n};
        CryptoResult r = {.sig = SIG_GOOD, .by_certificate = true, .list = smime_list_look(path, 3, NULL, 0, many, 17)};
        memcpy(r.fingerprint, id, sizeof id);
        CHECK(r.list.is == LIST_COMING);
        for (int i = 0; i < 3; i++) arrive(), smime_look_again(&r);
        CHECK(r.list.is == LIST_UNSURE && strstr(smime_list_why(&r.list), "more lists"), "%d %s", r.list.is, smime_list_why(&r.list));
    }
    char places[900] = "", fresh[900] = "";
    for (int i = 0; i < 9; i++) sprintf(places + strlen(places), "%shttp://a.test/%d", i ? "|" : "", i), sprintf(fresh + strlen(fresh), "%shttp://a.test/%d", i ? "|" : "", i);
    Buf nine = FROM(.place = HERE, .fresh = fresh), nine_p = FROM(.place = places);
    Buf *of[] = {&nine, &nine_p};
    Buf fits = crl_make(&(Crl){DELTA_(9, 7, &caw)});
    static char where[9][30];
    for (int i = 0; i < 2; i++) {
        nothing_kept();
        web_gives(&clean, NULL);
        if (!i) { // nine deltas, all of them good
            pages[9].url = HERE, pages[9].list = &clean;
            for (int k = 0; k < 9; k++) snprintf(where[k], 30, "http://a.test/%d", k), pages[k].url = where[k], pages[k].list = &fits;
        }
        const Der p[3] = {{(u8 *)of[i]->p, of[i]->n}, path[1], path[2]};
        const Withdrawn w = smime_list_look(p, 3, NULL, 0, NULL, 0);
        CHECK(w.is == LIST_UNSURE && strstr(smime_list_why(&w), "more lists") && asked <= 9, "%d: %d %s", i, w.is, smime_list_why(&w));
        memset(pages, 0, sizeof pages);
    }
    // 7: a letter lies open, and one of its lists runs out
    nothing_kept();
    web_gives(&clean, NULL);
    CHECK(smime_store_add(path[0], NULL, 0, err) && smime_store_add(path[1], NULL, 0, err));
    CryptoResult r = {.sig = SIG_GOOD, .by_certificate = true};
    memcpy(r.fingerprint, id, sizeof id);
    r.list = smime_list_look(path, 3, NULL, 0, NULL, 0);
    CHECK(r.list.is == LIST_GOOD && r.list.to > now && r.list.to <= now + 2 * H && lists_mean(&r.list) == LISTS_CLEAR);
    smime_look_again(&r);
    CHECK(lists_mean(&r.list) == LISTS_CLEAR);
    r.list.to = now - 700;
    CHECK(lists_mean(&r.list) == LISTS_WAIT); // at once, before anybody looks
    pthread_mutex_lock(&mu);
    for (int i = 0; i < known.n; i++) known.v[i].is.to = now - 700, known.v[i].until = 0;
    pthread_mutex_unlock(&mu);
    smime_look_again(&r);
    CHECK(r.list.is == LIST_COMING && r.sig == SIG_GOOD);
    CHECK(HAPPENS((smime_look_again(&r), !r.list.coming)) && lists_mean(&r.list) == LISTS_CLEAR); // the one here was still good
    // And while it is being encrypted: he is well when he is looked at, and his list ends while the others are
    nothing_kept();
    Buf ends = crl_make(&(Crl){.issuer = "CA", .by = &caw, .from = -900, .to = -597}); // in three seconds, with what is allowed for clocks
    web_gives(&ends, NULL);
    CHECK(smime_store_add((Der){(u8 *)second.p, second.n}, NULL, 0, err) && smime_store_add(path[0], NULL, 0, err) && smime_store_add(path[1], NULL, 0, err));
    CHECK(smime_list_look(path, 3, NULL, 0, NULL, 0).is == LIST_GOOD);
    pthread_mutex_lock(&mu);
    for (int i = 0; i < tables.n; i++) buf_free(&tables.v[i].table);
    tables.n = 0;
    pthread_mutex_unlock(&mu);
    during = takes_long, during_at = 4; // both have been found well by then, or their list read
    Buf late_ = {0};
    CHECK(!smime_encrypt("x", 1, (const char *const[]){"leaf@x.test", "second@x.test", NULL}, &late_, err) && !late_.n && smime_in_doubt(err) && !during, "%s", err);
    during = NULL;
    buf_free(&ends), buf_free(&late_);
    // The fifth look. The same where the word is not "good": the authority names no list, which she has said yes to, and the clean list of the person ends meanwhile
    Buf mute_ca = cert_make(&(Spec){.subject = "CA", .issuer = "Root", .key = &caw, .by = &rootk, .ca = true, .ku = KU_CERTS | KU_CRL});
    forget_it(id), forget_it(idc), forget_it(id2);
    nothing_kept();
    Buf soon = crl_make(&(Crl){.issuer = "CA", .by = &caw, .from = -900, .to = -597});
    web_gives(&soon, NULL);
    CHECK(smime_store_add(path[0], NULL, 0, err) && smime_store_add((Der){(u8 *)second.p, second.n}, NULL, 0, err) && smime_store_add((Der){(u8 *)mute_ca.p, mute_ca.n}, NULL, 0, err));
    char *yeses[3] = {0};
    Doubt yes_[2];
    for (int i = 0; i < 2; i++) { const Withdrawn w = awaited(i ? "second@x.test" : "leaf@x.test", key); CHECK(w.is == LIST_NOWHERE && w.to, "%d", w.is); smime_doubt(key, &w, yes_[i]), yeses[i] = yes_[i]; }
    smime_accept(yeses);
    pthread_mutex_lock(&mu);
    for (int i = 0; i < tables.n; i++) buf_free(&tables.v[i].table);
    tables.n = 0;
    pthread_mutex_unlock(&mu);
    during = takes_long, during_at = 2;
    Buf none_ = {0};
    CHECK(!smime_encrypt("x", 1, (const char *const[]){"leaf@x.test", "second@x.test", NULL}, &none_, err) && !none_.n && smime_in_doubt(err) && !during, "%s", err);
    during = NULL, smime_accept(NULL);
    char id3[65];
    smime_cert_id((Der){(u8 *)mute_ca.p, mute_ca.n}, id3), forget_it(id3);
    buf_free(&mute_ca), buf_free(&soon), buf_free(&none_);
    // 5, fourth look: somebody else keeps the list, and his own certificate is vouched for only until this evening
    Key keeper_ = key_new(PK_P256);
    Buf kc = cert_make(&(Spec){.subject = "Keeper", .issuer = "Root", .key = &keeper_, .by = &rootk, .ku = KU_CRL, .place = "http://root.test/r"}), kept_by = FROM(.place = P1 " !Keeper");
    Buf his = crl_make(&(Crl){.issuer = "Root", .by = &rootk, .from = -60, .to = 500}), long_ = crl_make(&(Crl){.issuer = "Keeper", .by = &keeper_, .from = -60, .to = 9 * H, .indirect = true});
    nothing_kept();
    pages[0].url = P1, pages[0].list = &long_, pages[1].url = "http://root.test/r", pages[1].list = &his;
    const Der by_him[3] = {{(u8 *)kept_by.p, kept_by.n}, path[1], path[2]}, with_him = {(u8 *)kc.p, kc.n};
    Withdrawn ends_ = smime_list_look(by_him, 3, &with_him, 1, NULL, 0);
    CHECK(ends_.is == LIST_GOOD && ends_.to < time(NULL) + 600, "%d, in %lld s", ends_.is, (long long)(ends_.to - time(NULL)));
    // And he is withdrawn himself while somebody else is being looked at
    char idk[65], idb[65];
    smime_cert_id(with_him, idk), smime_cert_id(by_him[0], idb);
    CHECK(smime_store_add(by_him[0], NULL, 0, err) && smime_store_add(with_him, NULL, 0, err) && smime_store_add(path[1], NULL, 0, err) && smime_store_add((Der){(u8 *)second.p, second.n}, NULL, 0, err));
    pages[2].url = HERE, pages[2].list = &clean;
    Buf to_him = {0};
    const char *const two_[] = {"x@x.test", "second@x.test", NULL};
    CHECK(smime_encrypt("x", 1, two_, &to_him, err) && to_him.n, "%s", err);
    to_him.n = 0;
    pthread_mutex_lock(&mu);
    for (int i = 0; i < tables.n; i++) buf_free(&tables.v[i].table);
    tables.n = 0;
    pthread_mutex_unlock(&mu);
    memcpy(gone_while, idk, sizeof gone_while);
    during = withdraws, during_at = 4; // the list, his, and that of the root; then the second person's
    CHECK(!smime_encrypt("x", 1, two_, &to_him, err) && !to_him.n && !during, "%s", err);
    during = NULL;
    buf_free(&to_him);
    forget_it(idk), forget_it(idb);
    memset(pages, 0, sizeof pages);
    // A letter lies open and is good; then another one brings the list on which its certificate is
    for (int kept = 0; kept < 2; kept++) { // his certificate lies here, or not
        nothing_kept();
        web_gives(&clean, NULL);
        forget_it(id);
        if (kept) CHECK(smime_store_add(path[0], NULL, 0, err) && smime_store_add(path[1], NULL, 0, err));
        CryptoResult lies = {.sig = SIG_GOOD, .by_certificate = true, .list = smime_list_look(path, 3, NULL, 0, NULL, 0)};
        memcpy(lies.fingerprint, id, sizeof id);
        CHECK(lies.list.is == LIST_GOOD);
        const Der bad_ = {(u8 *)gone.p, gone.n};
        const int told = news;
        smime_list_hear(path, 3, NULL, 0, &bad_, 1);
        CHECK(news > told, "the window hears of it");
        CHECK(HAPPENS((smime_look_again(&lies), lies.sig == SIG_UNTRUSTED)) && lies.list.is == LIST_WITHDRAWN, "%d: %d %d", kept, lies.sig, lies.list.is);
    }
    forget_it(id);
    // The disk is full just when the certificate has been saved: no room for its record. That is said, and made up for before anything has to be noted
    nothing_kept();
    struct rlimit much, little;
    signal(SIGXFSZ, SIG_IGN);
    CHECK(!getrlimit(RLIMIT_FSIZE, &much));
    little = much, little.rlim_cur = SLOT + SLOT / 2; // a certificate has room, a record has not
    err[0] = 0;
    CHECK(!setrlimit(RLIMIT_FSIZE, &little) && smime_store_add(path[0], NULL, 0, err) && !setrlimit(RLIMIT_FSIZE, &much));
    CHECK(unsaved.n == 1 && strstr(err, "no room") && access(file_, F_OK), "%d %s", unsaved.n, err);
    synced[0] = 0;
    smime_store_notes();
    CHECK(!unsaved.n && !access(file_, F_OK));
    const char *const sure[] = {"/fosta/keys\n", "/fosta\n", "\n"}; // that the file has its name, and that the folders have theirs
    for (int i = 0; i < 3; i++) { char line_[300]; snprintf(line_, sizeof line_, "%s%s", work, sure[i]); CHECK(strstr(synced, line_), "%s", line_); }
    buf_free(&kc), buf_free(&kept_by), buf_free(&his), buf_free(&long_);
    // 6, fourth look: on hold, lifted, deleted; and the old list comes back with it
    nothing_kept();
    CHECK(smime_store_add(path[0], NULL, 0, err));
    Buf was_on = crl_make(&(Crl){.issuer = "CA", .by = &caw, .from = -900, .to = H, .gone = {{&leaf, 6, -900}}});
    web_gives(&was_on, NULL);
    CHECK(look(&leaf).is == LIST_WITHDRAWN);
    lists_gone(), web_gives(&clean, NULL);
    CHECK(look(&leaf).is == LIST_GOOD && smime_delete(id, false));
    lists_gone(), web_gives(&was_on, NULL);
    const Memo stays = of_note(id);
    CHECK(smime_store_add(path[0], NULL, 0, err) && !memcmp(stays.on, of_note(id).on, sizeof stays.on) && look(&leaf).is != LIST_WITHDRAWN);
    buf_free(&was_on);
    // 8: an authority that offers no way at all: asked once, and remembered on the disk until the chain is another one
    nothing_kept();
    CHECK(smime_store_add((Der){(u8 *)nowhere.p, nowhere.n}, NULL, 0, err) && smime_store_add(path[1], NULL, 0, err));
    char idn[65];
    Withdrawn w = awaited("x@x.test", idn);
    CHECK(w.is == LIST_NOWHERE && lists_mean(&w) == LISTS_ASK && !seals("x@x.test"), "%d", w.is);
    Doubt d;
    smime_doubt(idn, &w, d);
    smime_known(d);
    for (int i = 0; i < 2; i++) { // at once, and after a start
        w = awaited("x@x.test", idn);
        CHECK(w.is == LIST_NOWHERE && lists_mean(&w) == LISTS_KNOWN && seals("x@x.test") && strstr(smime_list_why(&w), "publishes no list"), "%d: %d", i, w.is);
        anew();
    }
    Buf ca2 = cert_make(&(Spec){.subject = "CA", .issuer = "Root", .key = &caw, .by = &rootk, .ca = true, .ku = KU_CERTS | KU_CRL, .place = ABOVE, .to = 99});
    const Der other_way[3] = {{(u8 *)nowhere.p, nowhere.n}, {(u8 *)ca2.p, ca2.n}, path[2]};
    w = smime_list_look(other_way, 3, NULL, 0, NULL, 0);
    CHECK(w.is == LIST_NOWHERE && lists_mean(&w) == LISTS_ASK, "%d", w.is);
    // "Could not be checked just now" is asked each time
    nothing_kept();
    web_gives(NULL, NULL);
    w = smime_list_look(path, 3, NULL, 0, NULL, 0);
    smime_doubt(id, &w, d);
    smime_known(d);
    w = smime_list_look(path, 3, NULL, 0, NULL, 0);
    CHECK(w.is == LIST_UNSURE && lists_mean(&w) == LISTS_ASK);
    forget_it(id), forget_it(id2), forget_it(idc), forget_it(idn);
    Buf *all[] = {&clean, &gone, &strange, &nowhere, &nine, &nine_p, &ca2, &fits};
    for (int i = 0; i < COUNT(all); i++) buf_free(all[i]);
}

int main(void) {
    snprintf(work, sizeof work, "/tmp/fosta-crl-XXXXXX");
    if (!mkdtemp(work)) return 2;
    char p[300];
    snprintf(p, sizeof p, "%s/roots.pem", work);
    setenv("HOME", work, 1), setenv("XDG_DATA_HOME", work, 1), setenv("XDG_CONFIG_HOME", work, 1), setenv("XDG_CACHE_HOME", work, 1);
    setenv("SSL_CERT_FILE", p, 1);
    rootk = key_new(PK_P256), root2k = key_new(PK_P256), caw = key_new(PK_P384), leafk = key_new(PK_P256), other = key_new(PK_P384);
    root = cert_make(&(Spec){.subject = "Root", .issuer = "Root", .key = &rootk, .by = &rootk, .ca = true, .ku = KU_CERTS | KU_CRL});
    ca = cert_make(&(Spec){.subject = "CA", .issuer = "Root", .key = &caw, .by = &rootk, .ca = true, .ku = KU_CERTS | KU_CRL, .place = ABOVE});
    above = crl_make(&(Crl){.issuer = "Root", .by = &rootk, .from = -60, .to = 86400});
    leaf = cert_make(&(Spec){.subject = "leaf", .issuer = "CA", .key = &leafk, .by = &caw, .san = "@leaf@x.test", .eku = "m", .place = HERE});
    second = cert_make(&(Spec){.subject = "second", .issuer = "CA", .key = &leafk, .by = &caw, .san = "@second@x.test", .eku = "m", .place = HERE});
    Buf roots = {0};
    pem_add(&roots, &root);
    Buf root2 = cert_make(&(Spec){.subject = "Root 2", .issuer = "Root 2", .key = &root2k, .by = &root2k, .ca = true, .ku = KU_CERTS | KU_CRL});
    pem_add(&roots, &root2);
    buf_free(&root2);
    write_file(p, roots.p, roots.n, 0600);
    smime_lists_allow(true);
    // In a process of its own, and before anything else: it kills others that read lists in boxes, and a box belongs to the one that began it
    fflush(stdout);
    const pid_t apart = fork();
    if (!apart) { by_chance(); printf("by chance: %d checks, %d failed\n", checks, failures); fflush(stdout); _exit(failures > 0); }
    int how;
    waitpid(apart, &how, 0);
    CHECK(WIFEXITED(how) && !WEXITSTATUS(how));
    if (getenv("SEED")) goto end; // SEED=1000 WORLDS=9000: other ones, and nothing else
    with_openssl(); // first: it adds its own root before they are read
    by_hand();
    when_asked();
    other_shapes();
    brought_along();
    remembered();
    among_many();
    one_above_the_other();
    long_one();
    two_at_once();
    what_is_asked();
    third_look();
end:
    smime_lists_store(NULL);
    Buf *all[] = {&root, &ca, &leaf, &second, &roots, &answers[0], &answers[1], &wait_about, &above, &above_kept.b};
    for (int i = 0; i < COUNT(all); i++) buf_free(all[i]);
    for (int i = 0; i < COUNT(disk); i++) buf_free(&disk[i].b);
    snprintf(p, sizeof p, "rm -rf '%s'", work);
    if (!getenv("KEEP") && system(p)) return 2;
    printf("%d checks, %d failed\n", checks, failures);
    return failures > 0;
}
