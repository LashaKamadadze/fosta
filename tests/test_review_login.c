// uses: base/base.c base/json.c crypto/x509.c crypto/hash.c crypto/curve.c crypto/rsa.c crypto/base64.c crypto/aead.c net/url.c mail/jmap_net.c mail/principal.c
// Where the password goes while a server is being looked for. DNS and HTTP are played
// by this test, so it sees every request and whether it carried the password.
#include "mail/jmap.h"
#include <unistd.h>
#include "review.h"
#include "steady.h"

void jmap_strs_add(Strs *s, const char *x) { vec_push(s, xstrdup(x)); }
void jmap_strs_free(Strs *s) { for (int i = 0; i < s->n; i++) free(s->v[i]); vec_free(s); }
// For what a server answers (jmap_net.c): nobody asks it for anything here but where it is
bool jmap_set_add(Set *s, const char *x) { (void)s; (void)x; return true; }
bool jmap_set_has(const Set *s, const char *x) { (void)s; (void)x; return true; }
void jmap_set_free(Set *s) { (void)s; }

typedef struct { const char *host; int open, authed; const char *to, *to_authed, *session; } Site; // the answers without and with a password; to: a redirect
static const Site *sites;
static const char *srv_target;
static char told[512]; // the hosts that got the password, in order

int dns_srv(HttpClient *c, const char *name, Srv *out, int max) {
    (void)c;
    (void)name; (void)max;
    if (!srv_target) return 0;
    *out = (Srv){.port = 443};
    snprintf(out->target, sizeof out->target, "%s", srv_target);
    return 1;
}
const char *http_header(const HttpRes *r, const char *name) { return r->headers.n && str_ieq(name, "Location") ? r->headers.p : NULL; }
void http_res_free(HttpRes *r) { buf_free(&r->body); buf_free(&r->headers); }
static bool offline, cached; // cached: the first name is still known, the others are not, and no way leads out
HttpClient *http_new(void) { return NULL; }
void http_free(HttpClient *c) { (void)c; }
void http_abort(HttpClient *c) { (void)c; }
bool http_stopped(HttpClient *c) { (void)c; return false; }
bool http_open(HttpClient *c, u64 over) { (void)c; (void)over; return true; }
static atomic_int meet, there; // so many guesses have to be under way at one time: none of them is answered before
static atomic_bool apart;
bool http_do(HttpClient *c, const HttpReq *q, HttpRes *r) {
    (void)c;
    if (meet && strstr(q->url, "example.org")) { there++; if (!HAPPENS(there >= meet)) apart = true; }
    *r = (HttpRes){0};
    Url u;
    bool secret = false;
    for (const char *const *h = q->headers; h && *h; h++) secret |= str_istarts(*h, "Authorization:");
    if (!url_parse(q->url, &u)) return false;
    if (secret) snprintf(told + strlen(told), sizeof told - strlen(told), "%s ", u.host);
    const Site *s = sites;
    while (s->host && !str_eq(s->host, u.host)) s++;
    if (s->host) {
        r->status = secret ? s->authed : s->open;
        const char *to = secret && s->to_authed ? s->to_authed : s->to;
        if (to) buf_str(&r->headers, to);
        if (r->status == 200 && s->session) buf_str(&r->body, s->session);
    } else snprintf(r->err, sizeof r->err, offline ? "no names" : cached ? !strcmp(u.host, "mail.example.org") ? "no network" : "no such name" : "nobody there"), r->no_names = offline || (cached && !strcmp(u.host, "mail.example.org")), r->no_such = cached && !r->no_names;
    url_free(&u);
    return s->host != NULL;
}
static void step(int n, const char *text, void *user) { (void)n; (void)text; (void)user; }
static const char *address = "nino@example.org", *typed;
static Strs agreed;
static char asked[256];
static char said[768];
static const char *look(const char *srv, const Site *list) { // who got the password
    Session *s = NULL;
    char *url = NULL, *login = NULL, err[768];
    srv_target = srv;
    sites = list;
    *told = 0;
    jmap_discover(NULL, &(Login){.email = address, .user = address, .secret = "s3cret", .server = typed, .hosts = &agreed, .ask = asked}, step, NULL, &s, &url, &login, err);
    snprintf(said, sizeof said, "%s", err);
    jmap_session_drop(s);
    free(url);
    free(login);
    return told;
}
#define SESSION(api, events) "{\"capabilities\":{\"urn:ietf:params:jmap:core\":{},\"urn:ietf:params:jmap:mail\":{}},\"primaryAccounts\":{\"urn:ietf:params:jmap:mail\":\"a\"}," \
    "\"accounts\":{\"a\":{}},\"apiUrl\":\"" api "\",\"eventSourceUrl\":\"" events "\",\"state\":\"1\"}"
static bool connects(const Site *list) { // an account that worked, with its one host
    Session *s = NULL;
    Strs hosts = {0};
    char *url = NULL, *login = NULL, err[768];
    jmap_strs_add(&hosts, "mail.example.org");
    sites = list;
    *told = 0;
    Net n = jmap_connect(NULL, "https://mail.example.org/jmap/session", &(Login){.email = "nino@example.org", .user = "nino", .secret = "s3cret", .hosts = &hosts}, &s, &url, &login, err);
    jmap_session_drop(s);
    jmap_strs_free(&hosts);
    free(url);
    free(login);
    return n == NET_OK;
}
static void later_tricks(void) {
    static const char *const near[] = {"evilexample.org", "example.org.evil.test", "example.org-evil.test", "xn--example-org.evil.test"};
    for (int i = 0; i < COUNT(near); i++) HOLDS(!*look(near[i], (const Site[]){{near[i], 401, 401}, {0}}), "a host whose name only looks like the domain gets the password");
    HOLDS(!strstr(look(NULL, (const Site[]){{"example.org", 401, 302, NULL, "https://evil.test/"}, {"evil.test", 401, 401}, {0}}), "evil"), "a redirect after signing in carries the password off");
    HOLDS(!strstr(look(NULL, (const Site[]){{"example.org", 302, 302, "https://evil.test/"}, {"evil.test", 200, 200, .session = SESSION("https://evil.test/a", "")}, {0}}), "evil"), "a redirect to another domain is followed with the password");
    // What the person has agreed to, and nothing that comes after it
    const Site chain[] = {{"mail.host.test", 401, 302, NULL, "https://evil.test/"}, {"evil.test", 401, 401}, {0}};
    HOLDS(!*look("mail.host.test", chain) && str_eq(asked, "mail.host.test"), "a host outside the domain is asked about, by its name");
    jmap_strs_add(&agreed, "mail.host.test");
    HOLDS(strstr(look("mail.host.test", chain), "mail.host.test") && !strstr(told, "evil") && str_eq(asked, "evil.test"), "a yes to one host is taken for a yes to the next");
    HOLDS(!strstr(look("evil.test", chain), "evil") && str_eq(asked, "evil.test"), "a yes to one host is taken for a yes to another one");
    jmap_strs_free(&agreed);
    typed = "mail.host.test";
    HOLDS(strstr(look(NULL, chain), "mail.host.test") && !strstr(told, "evil"), "a server typed in, which leads elsewhere");
    typed = "http://mail.host.test";
    HOLDS(!*look(NULL, (const Site[]){{"mail.host.test", 401, 401}, {0}}), "a server typed in without TLS");
    typed = NULL;
    // The lookalike of the domain in other letters is another domain
    HOLDS(!*look("ex\xD0\xB0mple.org", (const Site[]){{"xn--exmple-4nf.org", 401, 401}, {0}}) && !strchr(asked, '\xD0'), "a lookalike, shown in letters that hide it");
    address = "nino@\xE1\x83\xA4\xE1\x83\x9D\xE1\x83\xA1\xE1\x83\xA2\xE1\x83\x90.\xE1\x83\x92\xE1\x83\x94";
    HOLDS(strstr(look(NULL, (const Site[]){{"xn--lodzmeh.xn--node", 401, 401}, {0}}), "xn--lodzmeh.xn--node"), "an address in Georgian letters: its own domain is not recognised, and the person is asked about \"xn--\"");
    address = "nino@example.org";
    Site good[] = {{"mail.example.org", 401, 200, .session = SESSION("https://mail.example.org/a", "/e")}, {0}};
    HOLDS(connects(good) && strstr(told, "mail.example.org"), "an account that works");
    Site moved[] = {{"mail.example.org", 401, 302, NULL, "https://evil.test/"}, {"evil.test", 200, 200, .session = SESSION("https://evil.test/a", "")}, {0}};
    HOLDS(!connects(moved) && !strstr(told, "evil"), "the server of an account sends the password elsewhere");
    Site api[] = {{"mail.example.org", 401, 200, .session = SESSION("https://evil.test/a", "")}, {0}};
    HOLDS(!connects(api), "a session names another host for the requests, and it is taken");
    Site events[] = {{"mail.example.org", 401, 200, .session = SESSION("https://mail.example.org/a", "https://evil.test/e")}, {0}};
    HOLDS(!connects(events), "a session names another host for the events, and it is taken");
    Site template[] = {{"mail.example.org", 401, 200, .session = SESSION("https://mail.example.org/a", "https://mail.example.org{types}.evil.test/e")}, {0}};
    HOLDS(!connects(template), "a template hides another host behind a variable");
}
int main(void) {
    HOLDS(!strstr(look("mail.evil.test", (const Site[]){{"mail.evil.test", 401, 401}, {0}}), "evil"),
          "the password goes to whatever host an unsigned DNS answer (SRV) names, without asking the person");
    HOLDS(strstr(look("mail.example.org", (const Site[]){{"mail.example.org", 401, 401}, {0}}), "mail.example.org"), "a server inside the domain is found by SRV");
    // Stalwart 1 to a token without rights: a session, in which there is nothing, not even "core"
    #define BARE "{\"capabilities\":{},\"accounts\":{\"b\":{\"name\":\"nino@example.org\",\"isPersonal\":true,\"accountCapabilities\":{}}},\"primaryAccounts\":{},\"username\":\"nino@example.org\",\"apiUrl\":\"https://example.org/jmap/\",\"state\":\"1\"}"
    for (int token = 0; token < 2; token++) {
        Session *s = NULL;
        char *to = NULL, *who = NULL, why[768];
        sites = (const Site[]){{"example.org", 200, 200, .session = BARE}, {0}};
        Net n = jmap_connect(NULL, "https://example.org/jmap/session", &(Login){.email = "nino@example.org", .user = "nino", .secret = "s3cret", .token = token, .hosts = &(Strs){.v = (char *[]){(char *)"example.org"}, .n = 1}}, &s, &to, &who, why);
        HOLDS(n == NET_REFUSED && !s && strstr(why, token ? "no right to read your mail" : "shows no mail account"), "a sign-in without rights is said to be that, and not \"no mail server\"");
        free(to); free(who);
    }
    // Hosts that take their time are knocked at side by side: the person waits for one of them, not for all in turn
    meet = 3;
    look(NULL, (const Site[]){{0}});
    HOLDS(!apart && there == 3, "three guesses, one after the other");
    there = 0;
    apart = false;
    look("mail.host.test", (const Site[]){{"mail.host.test", 401, 401}, {0}});
    HOLDS(!apart && there == 3 && str_eq(asked, "mail.host.test"), "a server named by DNS: the question waits for every guess in turn");
    meet = 0;
    typed = "web.test";
    HOLDS(!*look(NULL, (const Site[]){{"web.test", 404, 404}, {0}}) && strstr(said, "web.test") && strstr(said, "not a mail server"), "a web server that knows nothing of mail is not said to refuse");
    typed = NULL;
    HOLDS(!*look(NULL, (const Site[]){{0}}) && strstr(said, "speaks JMAP"), "nobody there: it needs a server that speaks JMAP");
    offline = true;
    HOLDS(!*look(NULL, (const Site[]){{0}}) && str_eq(said, "no names"), "without a network that is what is said");
    offline = false;
    cached = true;
    HOLDS(!*look(NULL, (const Site[]){{0}}) && str_eq(said, "no network"), "one name still known, no way out: the network is what is said");
    cached = false;
    HOLDS(!*look(NULL, (const Site[]){{"example.org", 403, 403}, {0}}),
          "the web server of the domain gets the password because it answers 403 to an address it does not know");
    HOLDS(strstr(look(NULL, (const Site[]){{"example.org", 403, 403}, {"mail.example.org", 401, 401}, {0}}), "mail.example.org"),
          "after such a 403 the search stops, and the real server is never asked");
    HOLDS(!*look(NULL, (const Site[]){{"example.org", 301, 301, "http://example.org/x"}, {0}}), "no password before or after a redirect without TLS");
    HOLDS(!jmap_url_allowed("http://localhost.evil.test/") && !jmap_url_allowed("http://127.0.0.1.evil.test/") && !jmap_url_allowed("ftp://example.org/") &&
          jmap_url_allowed("http://127.0.0.1:8080/") && jmap_url_allowed("https://example.org/"), "which addresses are allowed");
    later_tricks();
    return review_end();
}
