// An HTTP/1.1 client: RFC 9110 and 9112.
#include "net/conn.h"
#include "crypto/crypto.h"
#include "draw/image.h"
#include <pthread.h>
#include <time.h>
#include <unistd.h>

enum { LINKS = 6, HEAD_MAX = 128 * 1024, LINE_LIMIT = 64 * 1024, INTERIM_MAX = 10, STEP = 64 * 1024 };
#define KEEP_FOR 50.0 // seconds an idle connection is trusted; servers often close after 60
#define DEFAULT_MAX ((size_t)64 << 20)

typedef struct {
    Conn *c;
    char *where; // origin
    char *login, *proxy; // it leads to a proxy that gets the requests themselves: its line of the head, or "", and its name. NULL: no such
    // What the desktop said when it was opened, and which of these ways it took. NULL: the desktop was not asked, so nothing can change
    char *ways, *way;
    unsigned news;       // ways_news of then
    double ask_again;    // when it has to say so once more
    double idle_since, keep, slept;
    u64 number;  // see http_open
    size_t at, n;
    char buf[16384];
} Link;
struct HttpClient {
    Cancel stop;
    Link *idle[LINKS];
    pthread_mutex_t mu;    // of what follows
    bool busy, woken;      // a request is running; http_awake has ended it
    bool listening, moved; // it is a stream without an end, over a way that the desktop named; http_ways_changed has ended it
    double slept;          // when it began
    atomic_bool proxied;   // see http_proxied
};

typedef struct {
    HttpClient *c;
    const HttpReq *q;
    HttpRes *r;
    Url url;
    const char *method;
    bool send_body, own_host; // own_host: still where the caller sent us, so secrets may go along
    // This attempt
    bool gone_out; // of some try of this request the network took everything: a server may have acted on it, whatever came after
    bool all_sent, answered, early, stopped, close, streaming;
    size_t received, expected;
    Link *link;
    // What the desktop says just now, asked at most once for each hop. NULL though asked: no answer
    char *ways;
    bool ways_known, by_desktop;
    double said_at, took; // when, and how long that lasted
} Run;

static double slept(void) { // how long the machine has been asleep since it was started. Whoever was at the other end has gone meanwhile
    struct timespec all, awake;
    clock_gettime(CLOCK_BOOTTIME, &all);
    clock_gettime(CLOCK_MONOTONIC, &awake);
    return (double)(all.tv_sec - awake.tv_sec) + (double)(all.tv_nsec - awake.tv_nsec) * 1e-9;
}
PRINTF(2, 3) static bool fail(Run *x, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(x->r->err, sizeof x->r->err, fmt, ap);
    va_end(ap);
    return false;
}
static bool conn_fail(Run *x, Link *l) { return fail(x, "%s", *net_error(l->c) ? net_error(l->c) : tr("The connection was lost. Try again.")); }
_Thread_local const char *http_fault;
static bool garbled(Run *x, const char *what) { // what is for whoever has to look into it
    http_fault = what;
    log_msg("http: %s: %s", x->url.host, what);
    return fail(x, tr("Fosta does not understand the answer of %.120s. It may not be a mail server, or it has a fault."), x->url.host);
}

static void secret_room(Buf *b, size_t n) { // all of it at once: growing would leave copies of the secrets in freed memory
    b->p = xmalloc(b->cap = n);
    b->p[0] = 0;
}

// ── Header text ─────────────────────────────────────────────────
static size_t token_len(const char *s) {
    return strspn(s, "!#$%&'*+-.^_`|~0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ");
}
static bool good_header(const char *h) { // one line, a name, nothing that starts another one
    size_t n = token_len(h);
    if (!n || h[n] != ':') return false;
    for (const char *p = h + n + 1; *p; p++) if (((u8)*p < 32 && *p != '\t') || *p == 127) return false;
    return true;
}
static bool is_header(const char *h, const char *name) {
    size_t n = strlen(name);
    return str_istarts(h, name) && h[n] == ':';
}
static const char *find_header(const HttpRes *r, const char *name, const char *after) { // the next one after `after`
    const char *p = after ? after + strlen(after) + 1 : r->headers.p, *end = r->headers.p + r->headers.n;
    for (; p && p < end; p += strlen(p) + 1) if (is_header(p, name)) return p;
    return NULL;
}
static const char *value_of(const char *line) {
    const char *v = strchr(line, ':') + 1;
    return v + strspn(v, " \t");
}
const char *http_header(const HttpRes *r, const char *name) {
    const char *h = find_header(r, name, NULL);
    return h ? value_of(h) : NULL;
}
static bool lists(const HttpRes *r, const char *name, const char *word) { // whether a comma-separated header has it
    for (const char *h = NULL; (h = find_header(r, name, h));)
        for (const char *v = value_of(h); *v;) {
            v += strspn(v, ", \t");
            size_t n = strcspn(v, ", \t");
            if (n == strlen(word) && str_istarts(v, word)) return true;
            v += n;
        }
    return false;
}

// ── Proxies ─────────────────────────────────────────────────────
static bool no_proxy_for(const char *host, int port) {
    u8 a[16], b[16];
    int an = host_address(host, a);
    if (str_eq(host, "localhost") || str_ends(host, ".localhost") || (an == 4 && a[0] == 127) || str_eq(host, "::1")) return true;
    const char *s = getenv("no_proxy");
    if (!s || !*s) s = getenv("NO_PROXY");
    while (s && *s) {
        s += strspn(s, ", \t");
        size_t n = strcspn(s, ", \t");
        char item[256];
        snprintf(item, sizeof item, "%.*s", (int)MIN(n, sizeof item - 1), s);
        s += n;
        if (!*item) continue;
        if (str_eq(item, "*")) return true;
        char *slash = strchr(item, '/');
        if (slash) { // a range of addresses
            *slash = 0;
            int bits = atoi(slash + 1), bn = host_address(item, b);
            bool in = an && bn == an && bits >= 0 && bits <= an * 8;
            for (int i = 0; in && i < bits; i++) in = !((a[i / 8] ^ b[i / 8]) >> (7 - i % 8) & 1);
            if (in) return true;
            continue;
        }
        char *colon = strchr(item, ':');
        if (colon && !strchr(colon + 1, ':')) {
            *colon = 0;
            if (atoi(colon + 1) != port) continue;
        }
        char ascii[256];
        const char *name = item + (*item == '*') + (str_starts(item, ".") || str_starts(item, "*."));
        if (!host_ascii(name, ascii)) continue;
        size_t hn = strlen(host), nn = strlen(ascii);
        if (str_eq(host, ascii) || (!an && hn > nn && host[hn - nn - 1] == '.' && str_ends(host, ascii))) return true;
    }
    return false;
}
static const char *env_proxy(const Url *u) {
    bool plain = str_eq(u->scheme, "http"); // a picture in a letter: whoever hides behind a proxy does not want to be seen by that server either
    const char *names[] = {plain ? "http_proxy" : "https_proxy", plain ? "HTTP_PROXY" : "HTTPS_PROXY", "all_proxy", "ALL_PROXY"};
    for (int i = 0; i < COUNT(names); i++) {
        const char *v = getenv(names[i]);
        if (v && *v) return v;
    }
    return NULL;
}
// ── What the desktop says ───────────────────────────────────────
// In this run, for each server its newest answer: each question has a number, and what answers an older one never takes the place of a newer one's.
// Who waits, and since when, belongs to the server as well. All of it under said_mu; said_go tells of every answer, and that there was none
typedef struct {
    char *origin, *list;  // list NULL: nothing is known
    u64 number;           // of the question that it answers
    int waiting, running; // so many want to know; so many questions are open
    double asked, since, until; // the last question; nothing is known since; and that is told until then, when nobody waits any more
    unsigned ended;       // questions, answered or not
    bool silent;          // the last one was not answered, or not in time
} Said;
typedef struct { Said *s; u64 number; } Asked;
static pthread_mutex_t said_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t said_go = PTHREAD_COND_INITIALIZER;
static Vec(Said *) said;
static u64 said_number;    // of the last question
static int running;        // questions, of all servers
static bool nobody, alone; // there is nobody to ask; the person wants to go without one, until the desktop answers anything
static double ask_for = 30, known_for = 2, silent_for = 0.25; // as long as portal_proxies may take: 5 to reach the bus, 25 for the answer; where the last answer is known, and while it is silent
enum { MOST_ASKED = 4, ASK_ANEW = 5, TOLD_FOR = 600 }; // at once; when one hangs so long another is tried, for it may be awake again; the engine tries again at longest after 450 s
static atomic_uint ways_news; // another number whenever it may say something else than before
char *(*http_ask_desktop)(const char *url);
void (*http_unsure_news)(void);
static bool is_direct(const char *way) { return str_istarts(way, "direct:"); }
static void secret_free(char *s) { if (s) wipe(s, strlen(s)), free(s); }
static Said *said_to(const char *origin) {
    for (int i = 0; i < said.n; i++) if (str_eq(said.v[i]->origin, origin)) return said.v[i];
    Said *s = xcalloc(1, sizeof *s);
    s->origin = xstrdup(origin);
    vec_push(&said, s);
    return s;
}
static const char *known(const Said *s) { // NULL: nothing is
    bool any = false;
    for (int i = 0; i < said.n; i++) any |= said.v[i]->list != NULL;
    return s->list ? s->list : alone || (nobody && !any) ? "direct://" : NULL;
}
double http_unsure(void) { // for the one that has waited longest
    double most = 0;
    pthread_mutex_lock(&said_mu);
    for (int i = 0; i < said.n; i++) {
        const Said *s = said.v[i];
        if (s->since > 0 && !known(s) && (s->waiting || now_s() < s->until)) most = MAX(most, now_s() - s->since);
    }
    pthread_mutex_unlock(&said_mu);
    return most;
}
static void unsure_told(void) { if (http_unsure_news) http_unsure_news(); }
void http_without_proxy(void) {
    pthread_mutex_lock(&said_mu);
    alone = true;
    pthread_cond_broadcast(&said_go);
    pthread_mutex_unlock(&said_mu);
    unsure_told();
}
static void *asked_run(void *p) {
    Asked *a = p;
    Said *s = a->s;
    char *list = http_ask_desktop(s->origin);
    if (list && !list[strspn(list, "\n")]) free(list), list = xstrdup("direct://");
    pthread_mutex_lock(&said_mu);
    const bool none = str_eq(list, HTTP_NOBODY_TO_ASK), loose = alone || nobody; // somebody may have gone straight without an answer about his own server
    bool news = !list && nobody && !alone; // it went straight because nobody was there to ask. Somebody is, and does not say: no way is known any more
    nobody = none;
    s->silent = !list;
    const bool first = list && s->since > 0;
    if (list && !none) {
        news = loose || (!s->list && !is_direct(list)); // the first proxy is news too
        alone = false;
        if (a->number > s->number) {
            news |= s->list && !str_eq(s->list, list);
            secret_free(s->list);
            s->list = list, s->number = a->number, list = NULL;
        }
    }
    if (known(s)) s->since = 0;
    if (news) http_ways_changed(true); // before anybody hears the answer, and also when nobody waits for it any more
    s->running--, running--, s->ended++;
    pthread_cond_broadcast(&said_go);
    pthread_mutex_unlock(&said_mu);
    secret_free(list);
    free(a);
    if (first) unsure_told();
    return NULL;
}
// On a thread of its own, so that whoever waits can be stopped. said_mu is locked from the look at how many there are until this one counts. false: no more may be asked now
static bool ask(Said *s) {
    if (running >= MOST_ASKED || (s->running && now_s() - s->asked < ASK_ANEW)) return false;
    Asked *a = xmalloc(sizeof *a);
    *a = (Asked){s, ++said_number};
    pthread_t th;
    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    pthread_attr_setstacksize(&at, 512 * 1024);
    s->asked = now_s();
    if (pthread_create(&th, &at, asked_run, a)) s->silent = true, s->ended++, free(a);
    else s->running++, running++;
    pthread_attr_destroy(&at);
    return true;
}
// Waits for an answer as long as it is worth it, or until stop is heard. Whoever comes while a question about this server is open waits for that one
static char *said_by_desktop(const char *origin, bool passing, Cancel *stop) { // malloc'd; NULL: nothing is known
    pthread_mutex_lock(&said_mu);
    Said *s = said_to(origin);
    const bool was = known(s);
    const unsigned ended = s->ended;
    const bool asks = ask(s);
    const double until = now_s() + (!was ? ask_for : !s->silent ? known_for : asks ? silent_for : 0);
    const bool first = !was && !s->since;
    if (first) s->since = now_s();
    if (!passing) s->until = now_s() + TOLD_FOR;
    s->waiting++;
    if (first) pthread_mutex_unlock(&said_mu), unsure_told(), pthread_mutex_lock(&said_mu);
    while (s->ended == ended && (was || !known(s)) && now_s() < until && !(stop && atomic_load(&stop->on))) {
        ask(s);
        struct timespec t;
        clock_gettime(CLOCK_REALTIME, &t);
        t.tv_nsec += (long)(CLAMP(until - now_s(), .001, .05) * 1e9); // stop does not wake this up
        if (t.tv_nsec >= 1000000000) t.tv_nsec -= 1000000000, t.tv_sec++;
        pthread_cond_timedwait(&said_go, &said_mu, &t);
    }
    if (s->ended == ended && now_s() >= until) s->silent = true;
    s->waiting--;
    char *list = known(s) ? xstrdup(known(s)) : NULL;
    pthread_mutex_unlock(&said_mu);
    return list;
}
static char *origin_of(const Url *u) { // which page or picture it is, is nobody's business
    Buf b = {0};
    char *host = url_scheme_host(u);
    buf_fmt(&b, "%s/", host);
    free(host);
    return b.p;
}
// The ways to this server, one to a line, malloc'd. The environment goes first; *desktop: it was not that which said so, but the desktop.
// When it is silent its last answer stands, and it is asked behind that. NULL: nothing is known, and no way may be taken: it could go past a proxy
static char *ways_to(const Url *u, bool passing, Cancel *stop, bool *desktop) { // passing: it is no server of the mail, as that of a picture
    *desktop = false;
    if (no_proxy_for(u->host, u->port)) return xstrdup("direct://");
    const char *env = env_proxy(u);
    if (env) return xstrdup(env);
    if (!http_ask_desktop) return xstrdup("direct://");
    *desktop = true;
    char *origin = origin_of(u), *list = said_by_desktop(origin, passing, stop);
    free(origin);
    return list;
}
static bool still_said(const Url *u, const char *ways) { // another answer may have come since
    char *origin = origin_of(u);
    pthread_mutex_lock(&said_mu);
    const bool same = str_eq(known(said_to(origin)), ways);
    pthread_mutex_unlock(&said_mu);
    free(origin);
    return same;
}
bool http_by_proxy(HttpClient *c, const char *host) {
    char ascii[256];
    bool desktop;
    if (!host_ascii(host, ascii)) return false;
    char *ways = ways_to(&(Url){.scheme = (char *)"https", .host = ascii, .port = 443}, false, &c->stop, &desktop);
    if (!ways) return true;
    const bool yes = !is_direct(ways + strspn(ways, "\n"));
    wipe(ways, strlen(ways));
    free(ways);
    return yes;
}
bool http_proxied(const HttpClient *c) { return atomic_load(&c->proxied); }
static bool wants_login(const char *host, char err[ERR_TEXT]) { snprintf(err, ERR_TEXT, tr("The proxy %.120s wants a name and password. Put them into HTTPS_PROXY: http://name:password@host:port."), host); return false; }
// A tunnel, for https. Without encryption the proxy itself gets the request, and then *login is its line of the head: only of the one that is connected now
// said_ways: what the desktop said, or NULL: the environment names it. *again: it says something else now
// *out_of_use: this one is of no use or not there, so the next way may be tried; not when it answers and refuses
static Conn *through_proxy(const char *proxy, const char *said_ways, const Url *to, double timeout, Cancel *stop, char **login, char **name, bool *out_of_use, bool *again, char err[ERR_TEXT]) {
    const bool desktop = said_ways;
    Buf req = {0}, line = {0};
    Url u = {0};
    Conn *c = NULL;
    const char *rest = strstr(proxy, "://");
    bool secure = str_istarts(proxy, "https://");
    rest = rest ? rest + 3 : proxy;
    const char *at = memrchr(rest, '@', strcspn(rest, "/"));
    buf_str(&line, secure ? "https://" : "http://");
    buf_str(&line, at ? at + 1 : rest);
    if ((strstr(proxy, "://") && !secure && !str_istarts(proxy, "http://")) || !url_parse(line.p, &u)) {
        *out_of_use = net_no_names = true;
        snprintf(err, ERR_TEXT, "%s", desktop ? tr("The proxy in the settings of your desktop cannot be used. Fosta needs an HTTP proxy.") : tr("The proxy set in HTTPS_PROXY cannot be used. It has to look like http://host:port."));
        goto out;
    }
    bool v6 = strchr(to->host, ':');
    secret_room(&req, 1024 + 2 * strlen(proxy));
    buf_fmt(&req, "CONNECT %s%s%s:%d HTTP/1.1\r\nHost: %s%s%s:%d\r\n", v6 ? "[" : "", to->host, v6 ? "]" : "", to->port,
            v6 ? "[" : "", to->host, v6 ? "]" : "", to->port);
    if (at) {
        Buf who = {0};
        secret_room(&who, (size_t)(at - rest) + 1);
        url_decode(&who, rest, (size_t)(at - rest));
        buf_str(&req, "Proxy-Authorization: Basic ");
        base64_encode(who.p, who.n, false, &req);
        buf_str(&req, "\r\n");
        if (who.p) wipe(who.p, who.n);
        buf_free(&who);
    }
    bool tunnel = str_eq(to->scheme, "https");
    const size_t line_at = at ? (size_t)(strstr(req.p, "Proxy-Authorization: ") - req.p) : req.n, line_n = req.n - line_at;
    buf_str(&req, "\r\n");
    c = net_open(u.host, u.port, timeout, stop, err);
    // Nobody may take what is wrong with the proxy for a fault of the server behind it, or believe that there is no such server
    if (!c && !atomic_load(&stop->on)) {
        *out_of_use = net_no_names = true;
        line.n = 0;
        buf_str(&line, err);
        snprintf(err, ERR_TEXT, desktop ? tr("There is no way out through the proxy in the settings of your desktop. %.600s") : tr("There is no way out through the proxy in HTTPS_PROXY. %.600s"), line.p);
    }
    if (!c) goto out;
    net_set_timeout(c, timeout);
    bool ok = !secure || net_start_tls(c, u.host, u.port, timeout, err);
    if (ok && desktop && (*again = !still_said(to, said_ways))) ok = false; // before the name of the server, and the login, go to one that is not the proxy any more
    if (ok && tunnel && !(ok = net_write(c, req.p, req.n))) snprintf(err, ERR_TEXT, "%s", net_error(c));
    // One byte at a time: what follows the answer belongs to the tunnel
    line.n = 0;
    while (ok && tunnel && !(line.n >= 4 && !memcmp(line.p + line.n - 4, "\r\n\r\n", 4))) {
        char ch;
        ssize_t r = line.n < 16384 ? net_read(c, &ch, 1) : 0;
        if (r == 1) buf_ch(&line, ch);
        else { ok = false; net_no_names = true; snprintf(err, ERR_TEXT, desktop ? tr("The proxy %.150s did not answer properly. Check the settings of your desktop.") : tr("The proxy %.150s did not answer properly. Check HTTPS_PROXY."), u.host); }
    }
    int status = 0;
    if (ok && tunnel && (!str_starts(line.p, "HTTP/1.") || sscanf(line.p + 8, " %3d", &status) != 1 || status < 200 || status > 299)) {
        ok = false;
        net_no_names = status >= 400 && status < 500; net_no_such = !net_no_names; // 403: it lets nobody go there. 502 to 504: it did not find him
        if (status == 407) wants_login(u.host, err);
        else snprintf(err, ERR_TEXT, tr("The proxy %.100s refused to connect to %.100s."), u.host, to->host);
    }
    if (!ok) { net_close(c); c = NULL; }
    else if (!tunnel) *login = xstrndup(req.p + line_at, line_n), *name = xstrdup(u.host);
out:
    if (req.p) wipe(req.p, req.n);
    buf_free(&req);
    buf_free(&line);
    url_free(&u);
    return c;
}

// ── Connections ─────────────────────────────────────────────────
static void link_free(Link *l) {
    if (!l) return;
    net_close(l->c);
    secret_free(l->login); secret_free(l->ways); secret_free(l->way);
    free(l->proxy);
    free(l->where);
    wipe(l->buf, sizeof l->buf);
    free(l);
}
static Link *link_reuse(HttpClient *c, const char *where, u64 over) { // over 0: any that leads there; where NULL: that one, wherever it leads
    double now = now_s(), nights = slept();
    Link *found = NULL;
    for (int i = 0; i < LINKS; i++) {
        Link *l = c->idle[i];
        if (!l) continue;
        bool old = now - l->idle_since > l->keep || nights > l->slept + 1, fits = !found && (!where || str_eq(l->where, where)) && (!over || l->number == over);
        if (!old && !fits) continue;
        c->idle[i] = NULL;
        if (old || net_state(l->c) != NET_IDLE) link_free(l);
        else found = l;
    }
    return found;
}
bool http_open(HttpClient *c, u64 over) {
    Link *l = over ? link_reuse(c, NULL, over) : NULL;
    const bool is = l;
    for (int i = 0; l && i < LINKS; i++) if (!c->idle[i]) c->idle[i] = l, l = NULL; // as it was
    return is;
}
static void link_keep(HttpClient *c, Link *l) {
    int slot = 0;
    for (int i = 0; i < LINKS; i++) {
        if (!c->idle[i]) { slot = i; break; }
        if (c->idle[i]->idle_since < c->idle[slot]->idle_since) slot = i;
    }
    link_free(c->idle[slot]);
    wipe(l->buf, sizeof l->buf); // it may wait for a minute
    l->idle_since = now_s();
    l->slept = slept();
    c->idle[slot] = l;
}
static double timeout_of(const HttpReq *q) { return q->timeout > 0 ? q->timeout : 30; }
// ── What the desktop says can change while the program runs ─────
// Whoever holds an open connection asks again before he uses it, but not at every word: 3 seconds after the last answer, or twice as long as that took
static pthread_mutex_t clients_mu = PTHREAD_MUTEX_INITIALIZER;
static Vec(HttpClient *) clients;
void http_ways_changed(bool sure) {
    atomic_fetch_add(&ways_news, 1);
    if (!sure) return;
    // Who only listens would not ask for a long time. Everything else comes to its end first: a letter on its way is not cut off
    pthread_mutex_lock(&clients_mu);
    for (int i = 0; i < clients.n; i++) {
        HttpClient *c = clients.v[i];
        pthread_mutex_lock(&c->mu);
        if (c->busy && c->listening && !c->moved) { c->moved = true; net_cancel_fire(&c->stop); }
        pthread_mutex_unlock(&c->mu);
    }
    pthread_mutex_unlock(&clients_mu);
}
static void ask_ways(Run *x) {
    if (x->ways_known) return;
    const double begun = now_s();
    x->ways = ways_to(&x->url, x->q->public_only, &x->c->stop, &x->by_desktop);
    x->ways_known = true;
    x->said_at = now_s();
    x->took = x->said_at - begun;
}
static void forget_ways(Run *x) { secret_free(x->ways); x->ways = NULL; x->ways_known = false; }
static void link_said(Link *l, unsigned news, const Run *x) { l->news = news; l->ask_again = x->said_at + MAX(3, 2 * x->took); }
static bool link_fits(Run *x, Link *l) { // is its way still the one that the desktop names?
    const unsigned news = atomic_load(&ways_news);
    if (!l->ways || (news == l->news && now_s() < l->ask_again)) return true;
    ask_ways(x);
    if (atomic_load(&x->c->stop.on)) return true; // whoever uses it hears that himself
    if (!x->ways) return false;
    const size_t n = strcspn(x->ways, "\n");
    const bool fits = str_eq(x->ways, l->ways) || (strlen(l->way) == n && !memcmp(x->ways, l->way, n));
    if (fits) { link_said(l, news, x); forget_ways(x); }
    else http_ways_changed(true); // the others stand before the same question
    return fits;
}
// *again: while it was asked and connected the desktop has named another way. Then what was opened is closed, before a word was said over it
static Link *link_try(Run *x, const char *where, bool *again) {
    double timeout = timeout_of(x->q);
    char *err = x->r->err, *login = NULL, *name = NULL, *taken = NULL, first[ERR_TEXT] = "";
    bool next = true, no_names = false, no_such = false;
    const unsigned news = atomic_load(&ways_news);
    ask_ways(x);
    const bool desktop = x->by_desktop;
    char *ways = x->ways ? xstrdup(x->ways) : NULL;
    if (!ways) {
        atomic_store(&x->c->proxied, true);
        net_no_names = true;
        fail(x, "%s", atomic_load(&x->c->stop.on) ? tr("Cancelled.") : tr("Your desktop does not say whether there is a proxy, and Fosta does not go past one."));
        return NULL;
    }
    const size_t len = strlen(ways);
    Conn *c = NULL;
    for (char *way = ways, *end; next && !c && *way && !atomic_load(&x->c->stop.on); way = end) {
        end = way + strcspn(way, "\n");
        if (*end) *end++ = 0;
        if (!*way) continue;
        if (desktop && (*again = !still_said(&x->url, x->ways))) break;
        const bool direct = is_direct(way);
        next = direct;
        atomic_store(&x->c->proxied, !direct || *first);
        c = !direct ? through_proxy(way, desktop ? x->ways : NULL, &x->url, timeout, &x->c->stop, &login, &name, &next, again, err)
                    : (x->q->public_only ? net_open_public : net_open)(x->url.host, x->url.port, timeout, &x->c->stop, err);
        if (c && desktop) taken = xstrdup(way);
        // The first way is the one that was meant, so its trouble is told; but before all others that of one which answers and refuses
        if (!c && (!*first || !next)) snprintf(first, sizeof first, "%s", err), no_names = net_no_names, no_such = net_no_such;
    }
    if (!c) snprintf(err, ERR_TEXT, "%s", *first ? first : tr("Cancelled.")), net_no_names = no_names, net_no_such = no_such;
    wipe(ways, len);
    free(ways);
    if (c && x->q->public_only) net_apart(c);
    if (c && str_eq(x->url.scheme, "https") && !net_start_tls(c, x->url.host, x->url.port, timeout, err)) {
        net_close(c);
        c = NULL;
    }
    if (c && desktop && (*again = !still_said(&x->url, x->ways))) net_close(c), secret_free(login), free(name), c = NULL;
    if (!c) { secret_free(taken); return NULL; }
    Link *l = xcalloc(1, sizeof *l);
    if (desktop) { l->ways = xstrdup(x->ways); l->way = taken; link_said(l, news, x); }
    l->c = c;
    l->login = login;
    l->proxy = name;
    l->where = xstrdup(where);
    l->keep = KEEP_FOR;
    static atomic_ullong last;
    l->number = atomic_fetch_add(&last, 1) + 1;
    return l;
}

static Link *link_open(Run *x, const char *where) {
    Link *l = NULL;
    bool again = true;
    for (int i = 0; i < 5 && again; i++) {
        again = false;
        if (!(l = link_try(x, where, &again)) && again) forget_ways(x), fail(x, "%s", tr("The connection was lost. Try again."));
    }
    return l;
}

// ── Sending ─────────────────────────────────────────────────────
static bool is_get(const char *m) { return str_eq(m, "GET") || str_eq(m, "HEAD"); }
static bool may_repeat(const char *m) { // sending it twice does no more than sending it once
    return is_get(m) || str_eq(m, "PUT") || str_eq(m, "DELETE") || str_eq(m, "OPTIONS");
}
static bool pass_on(const Run *x, const char *h) {
    static const char *const ours[] = {"Host", "Content-Length", "Transfer-Encoding", "Connection", "Keep-Alive", "Expect", "TE", "Trailer",
                                       "Upgrade", "Proxy-Authorization", "Proxy-Connection"};
    static const char *const secret[] = {"Authorization", "Cookie"};
    for (int i = 0; i < COUNT(ours); i++) if (is_header(h, ours[i])) return false;
    for (int i = 0; i < COUNT(secret); i++) if (!x->own_host && is_header(h, secret[i])) return false;
    return x->send_body || !str_istarts(h, "Content-");
}
static void write_head(const Run *x, const Link *l, Buf *b) {
    const Url *u = &x->url;
    bool v6 = strchr(u->host, ':'), agent = false, accept = false, enc = false;
    char *origin = l->login ? url_scheme_host(u) : NULL; // a proxy is told the whole address
    buf_fmt(b, "%s %s%s HTTP/1.1\r\nHost: %s%s%s", x->method, origin ? origin : "", u->path, v6 ? "[" : "", u->host, v6 ? "]" : "");
    free(origin);
    if (u->port != (str_eq(u->scheme, "https") ? 443 : 80)) buf_fmt(b, ":%d", u->port);
    buf_str(b, "\r\n");
    if (l->login) buf_fmt(b, "%.*s", (int)strcspn(l->login, "\n") + (*l->login != 0), l->login);
    for (const char *const *h = x->q->headers; h && *h; h++) {
        if (!pass_on(x, *h)) continue;
        agent |= is_header(*h, "User-Agent");
        accept |= is_header(*h, "Accept");
        enc |= is_header(*h, "Accept-Encoding");
        buf_fmt(b, "%s\r\n", *h);
    }
    // A picture's host learns no more than it must: few people use this program, and its name would tell them apart like a cookie
    if (!agent && !x->q->public_only) buf_str(b, "User-Agent: " APP_NAME "\r\n");
    if (!accept) buf_str(b, "Accept: */*\r\n");
    if (!enc) buf_str(b, x->q->on_data ? "Accept-Encoding: identity\r\n" : "Accept-Encoding: gzip, deflate\r\n");
    size_t n = x->send_body ? x->q->body_n : 0;
    if (n || !(is_get(x->method) || str_eq(x->method, "DELETE") || str_eq(x->method, "OPTIONS"))) buf_fmt(b, "Content-Length: %zu\r\n", n);
    buf_str(b, "\r\n");
}
static bool tell(Run *x, size_t done, size_t total) {
    return !x->q->progress || x->q->progress(done, total, x->q->user) || fail(x, "%s", tr("Cancelled."));
}
static bool send_request(Run *x, Link *l, bool *cancelled) { // false: the connection broke, or cancelled
    Buf b = {0};
    const char *body = x->q->body;
    size_t total = x->send_body ? x->q->body_n : 0, sent = MIN(total, (size_t)8192);
    // Every body goes by here, also one that is sent again on a new connection or to another address: asked before the first byte (583)
    if (total && !tell(x, 0, total)) { *cancelled = true; return false; }
    size_t head = 1024 + strlen(x->url.path) + sent + (l->login ? strlen(l->login) + strlen(x->url.host) : 0);
    for (const char *const *h = x->q->headers; h && *h; h++) head += strlen(*h) + 2;
    secret_room(&b, head);
    write_head(x, l, &b);
    buf_add(&b, body, sent); // small requests go out in one piece
    x->all_sent = false;
    bool ok = net_write(l->c, b.p, b.n);
    x->gone_out |= ok && sent == total;
    wipe(b.p, b.n);
    buf_free(&b);
    while (ok) {
        if (total && !tell(x, sent, total)) { *cancelled = true; return false; }
        if (sent == total) break;
        if (net_state(l->c) == NET_DATA) { x->early = true; return true; } // it answers already: it will not read the rest
        size_t k = MIN(total - sent, (size_t)STEP);
        if ((ok = net_write(l->c, body + sent, k))) sent += k;
        x->gone_out |= ok && sent == total;
    }
    x->all_sent = ok;
    if (!ok) conn_fail(x, l);
    return ok;
}

// ── Receiving ───────────────────────────────────────────────────
static ssize_t more(Run *x, Link *l) {
    l->at = l->n = 0;
    ssize_t r = net_read(l->c, l->buf, sizeof l->buf);
    if (r > 0) { l->n = (size_t)r; x->answered = true; }
    return r;
}
static bool read_line(Run *x, Link *l, Buf *line) { // without its end
    line->n = 0;
    for (;;) {
        if (l->at == l->n) {
            ssize_t r = more(x, l);
            if (r < 0) return conn_fail(x, l);
            if (!r) return fail(x, x->answered ? tr("%.150s cut its answer short. Try again.") : tr("%.150s closed the connection without an answer. Try again."), x->url.host);
        }
        char *s = l->buf + l->at, *nl = memchr(s, '\n', l->n - l->at);
        size_t k = nl ? (size_t)(nl - s) : l->n - l->at;
        buf_add(line, s, k);
        l->at += k + (nl != NULL);
        if (line->n > LINE_LIMIT) return garbled(x, "line too long");
        if (!nl) continue;
        if (line->n && line->p[line->n - 1] == '\r') line->p[--line->n] = 0;
        return !memchr(line->p, 0, line->n) || garbled(x, "zero byte in a header");
    }
}
static bool read_head_once(Run *x, Link *l) {
    HttpRes *r = x->r;
    Buf line = {.secret = true};
    size_t total = 0;
    bool ok = false;
    r->headers.n = 0;
    r->status = 0;
    if (!read_line(x, l, &line)) goto out;
    const char *s = line.p;
    if (!str_starts(s, "HTTP/1.") || line.n < 12 || (s[7] != '0' && s[7] != '1') || s[8] != ' ' || strspn(s + 9, "0123456789") != 3 || (s[12] && s[12] != ' ')) {
        garbled(x, "not HTTP");
        goto out;
    }
    r->status = atoi(s + 9);
    x->close = s[7] == '0';
    if (r->status < 100) { garbled(x, "bad status"); goto out; }
    for (;;) {
        if (!read_line(x, l, &line)) goto out;
        if (!line.n) break;
        if ((total += line.n + 2) > HEAD_MAX) { garbled(x, "too many headers"); goto out; }
        for (size_t i = 0; i < line.n; i++) if (((u8)line.p[i] < 32 && line.p[i] != '\t') || line.p[i] == 127) { garbled(x, "control character in a header"); goto out; }
        if (*line.p == ' ' || *line.p == '\t') { // an old way to go on with the line before
            if (!r->headers.n) { garbled(x, "bad header"); goto out; }
            r->headers.n--;
            buf_ch(&r->headers, ' ');
            buf_str(&r->headers, line.p + strspn(line.p, " \t"));
            buf_ch(&r->headers, 0);
            continue;
        }
        if (!good_header(line.p)) { garbled(x, "bad header"); goto out; }
        while (line.n && (line.p[line.n - 1] == ' ' || line.p[line.n - 1] == '\t')) line.p[--line.n] = 0;
        buf_add(&r->headers, line.p, line.n + 1);
    }
    ok = true;
out:
    buf_free(&line);
    return ok;
}
static bool read_head(Run *x, Link *l) {
    for (int i = 0; i < INTERIM_MAX; i++) {
        if (!read_head_once(x, l)) return false;
        if (x->r->status == 101) return garbled(x, "switched to another protocol");
        if (x->r->status >= 200) return true;
    }
    return garbled(x, "too many interim answers");
}

static size_t max_of(const Run *x) { return x->q->max_size ? x->q->max_size : x->streaming ? SIZE_MAX : DEFAULT_MAX; }
static bool too_large(Run *x) {
    return fail(x, tr("The answer of %.120s is larger than Fosta accepts."), x->url.host);
}
static bool sink(Run *x, const char *p, size_t n) { // false: enough, or an error
    size_t max = max_of(x);
    if (n > max - MIN(max, x->received)) return too_large(x);
    x->received += n;
    if (x->streaming) {
        if (x->q->on_data(p, n, x->q->user)) return !x->c->listening || link_fits(x, x->link) || fail(x, "%s", tr("The connection was lost. Try again."));
        x->stopped = true;
        return false;
    }
    buf_add(&x->r->body, p, n);
    return x->q->body_n || tell(x, x->received, x->expected);
}
static bool take_bytes(Run *x, Link *l, u64 n) { // exactly n
    while (n) {
        if (l->at == l->n) {
            ssize_t r = more(x, l);
            if (r < 0) return conn_fail(x, l);
            if (!r) return fail(x, tr("%.150s cut its answer short. Try again."), x->url.host);
        }
        size_t k = (size_t)MIN((u64)(l->n - l->at), n);
        l->at += k;
        n -= k;
        if (!sink(x, l->buf + l->at - k, k)) return false;
    }
    return true;
}
static bool read_chunks(Run *x, Link *l) {
    Buf line = {.secret = true};
    bool ok = false;
    for (;;) {
        if (!read_line(x, l, &line)) break;
        size_t n = strspn(line.p, "0123456789abcdefABCDEF"), rest = n + strspn(line.p + n, " \t");
        if (!n || n > 15 || (line.p[rest] && line.p[rest] != ';')) { garbled(x, "bad chunk"); break; }
        u64 size = strtoull(line.p, NULL, 16);
        if (!size) {
            size_t total = 0;
            while ((ok = read_line(x, l, &line)) && line.n) // trailers say nothing we need
                if ((total += line.n + 2) > HEAD_MAX) { ok = garbled(x, "too many trailers"); break; }
            break;
        }
        if (!take_bytes(x, l, size) || !read_line(x, l, &line)) break;
        if (line.n) { garbled(x, "bad chunk"); break; }
    }
    buf_free(&line);
    return ok;
}
static bool content_length(Run *x, bool *given, u64 *out) {
    *given = false;
    for (const char *h = NULL; (h = find_header(x->r, "Content-Length", h));) {
        const char *v = value_of(h);
        do { // some servers repeat it; it has to be the same every time
            size_t n = strspn(v, "0123456789");
            u64 value = n && n < 19 ? strtoull(v, NULL, 10) : UINT64_MAX;
            v += n + strspn(v + n, " \t");
            if (value == UINT64_MAX || (*v && *v != ',') || (*given && value != *out)) return garbled(x, "bad length");
            *given = true;
            *out = value;
            if (*v == ',') { v++; v += strspn(v, " \t"); } else break;
        } while (true);
    }
    return true;
}
static bool read_body(Run *x, Link *l) {
    HttpRes *r = x->r;
    bool given;
    u64 len = 0;
    x->streaming = x->q->on_data && r->status < 300;
    if (lists(r, "Connection", "close")) x->close = true;
    if (str_eq(x->method, "HEAD") || r->status == 204 || r->status == 304) return true;
    const char *enc = http_header(r, "Content-Encoding");
    if (x->streaming && enc && *enc && !str_ieq(enc, "identity")) return garbled(x, "compressed stream");
    const char *kind = http_header(r, "Content-Type");
    if (x->streaming && l->ways && kind && str_istarts(kind, "text/event-stream")) { pthread_mutex_lock(&x->c->mu); x->c->listening = true; pthread_mutex_unlock(&x->c->mu); }
    if (x->streaming && !x->q->on_data("", 0, x->q->user)) { x->stopped = true; return false; } // it has begun, though nothing may come for a while
    if (find_header(r, "Transfer-Encoding", NULL)) {
        const char *h = find_header(r, "Transfer-Encoding", NULL);
        if (!str_ieq(value_of(h), "chunked") || find_header(r, "Transfer-Encoding", h)) return garbled(x, "unknown transfer encoding");
        if (find_header(r, "Content-Length", NULL)) x->close = true; // two lengths: trust the connection no further
        return read_chunks(x, l);
    }
    if (!content_length(x, &given, &len)) return false;
    if (given && len > max_of(x)) return too_large(x);
    x->expected = (size_t)len;
    if (given) return take_bytes(x, l, len);
    x->close = true;
    for (;;) {
        if (l->at < l->n && !sink(x, l->buf + l->at, l->n - l->at)) return false;
        ssize_t n = more(x, l);
        if (n < 0) return conn_fail(x, l);
        if (!n) return true;
    }
}

// ── Compression ─────────────────────────────────────────────────
static bool gunzip(const u8 *p, size_t n, Buf *out, size_t limit) { // RFC 1952, all members, checksums included
    size_t at = 0;
    while (at < n) {
        if (n - at < 18 || p[at] != 0x1F || p[at + 1] != 0x8B || p[at + 2] != 8 || (p[at + 3] & 0xE0)) return false;
        int flags = p[at + 3];
        at += 10;
        if (flags & 4) at += 2 + (size_t)(p[at] | p[at + 1] << 8);
        for (int bit = 8; bit <= 16; bit <<= 1) {
            if (!(flags & bit)) continue;
            while (at < n && p[at]) at++;
            at++;
        }
        if (flags & 2) at += 2;
        if (at >= n) return false;
        size_t used = 0, before = out->n;
        if (!inflate_raw(p + at, n - at, out, limit - out->n, &used) || used > n - at || n - at - used < 8) return false;
        at += used;
        u32 crc = crc32_of(out->p ? out->p + before : "", out->n - before, 0), want, size;
        memcpy(&want, p + at, 4);
        memcpy(&size, p + at + 4, 4);
        if (want != crc || size != (u32)(out->n - before)) return false;
        at += 8;
    }
    return true;
}
static bool decode_body(Run *x) {
    HttpRes *r = x->r;
    const char *e = http_header(r, "Content-Encoding");
    if (!e || !*e || str_ieq(e, "identity") || !r->body.n) return true;
    size_t max = x->q->max_size ? x->q->max_size : DEFAULT_MAX;
    Buf out = {.secret = true};
    const u8 *p = (const u8 *)r->body.p;
    size_t n = r->body.n;
    bool ok = false;
    if (str_ieq(e, "gzip") || str_ieq(e, "x-gzip")) ok = gunzip(p, n, &out, max);
    else if (str_ieq(e, "deflate")) { // meant to be zlib, but some servers send it bare
        bool zlib = n >= 2 && (p[0] & 15) == 8 && (p[0] << 8 | p[1]) % 31 == 0;
        ok = zlib && zlib_inflate(p, n, &out, max);
        if (!ok) { out.n = 0; ok = inflate_raw(p, n, &out, max, NULL); }
    }
    buf_free(&r->body);
    r->body = out;
    return ok || fail(x, tr("The compressed answer of %.120s is damaged or too large."), x->url.host);
}

// ── One request, and where it leads ─────────────────────────────
static bool attempt(Run *x, Link *l) {
    bool cancelled = false;
    x->answered = x->early = x->stopped = x->close = x->streaming = false;
    x->received = x->expected = 0;
    x->r->body.n = 0;
    x->link = l;
    net_set_timeout(l->c, timeout_of(x->q));
    if (!send_request(x, l, &cancelled)) {
        // Refusing a large upload often looks like this: the answer is there, then the line is dead
        if (cancelled || atomic_load(&x->c->stop.on)) return false;
        char why[ERR_TEXT];
        memcpy(why, x->r->err, sizeof why);
        x->close = true;
        if (!read_head(x, l)) { memcpy(x->r->err, why, sizeof why); return false; }
        x->early = true;
    } else if (!read_head(x, l)) return false;
    if (!read_body(x, l) && !x->stopped) return false;
    return decode_body(x);
}
static bool in_the_clear(const Run *x) { // whether a password would cross a network for all to read
    u8 a[16];
    int n = host_address(x->url.host, a);
    if (!str_eq(x->url.scheme, "http") || str_eq(x->url.host, "localhost") || str_eq(x->url.host, "::1") || (n == 4 && a[0] == 127)) return false;
    for (const char *const *h = x->q->headers; h && *h; h++)
        if (x->own_host && (is_header(*h, "Authorization") || is_header(*h, "Cookie"))) return true;
    return false;
}
static bool exchange(Run *x) { // with a connection from before if there is one
    if (in_the_clear(x)) return fail(x, tr("The password is not sent to %.120s, because the connection is not encrypted."), x->url.host);
    char *where = url_scheme_host(&x->url);
    if (x->q->public_only) { // never a connection that was opened without the check
        Buf b = {0};
        buf_fmt(&b, "public %s", where);
        free(where);
        where = b.p;
    }
    bool ok = false;
    forget_ways(x);
    for (int round = 0; round < 2; round++) {
        Link *l = round ? NULL : link_reuse(x->c, where, x->q->over);
        if (l && !link_fits(x, l)) link_free(l), l = NULL;
        bool reused = l;
        if (x->q->over && !l) { // nothing is opened for it
            x->r->stranger = true;
            fail(x, "The connection for this is gone."); // never shown
            break;
        }
        if (!l && !(l = link_open(x, where))) break;
        forget_ways(x); // whoever listens for hours has to ask anew
        ok = attempt(x, l);
        if (ok && l->login && x->r->status == 407) ok = wants_login(l->proxy, x->r->err), net_no_names = x->close = true; // it speaks for itself, not for the server
        x->r->over = l->number, x->r->closes = ok && x->close;
        const char *keep = ok ? http_header(x->r, "Keep-Alive") : NULL;
        if ((keep = keep ? str_ifind(keep, "timeout=") : NULL)) l->keep = CLAMP(strtod(keep + 8, NULL) - 2, 0.0, KEEP_FOR);
        if (ok && !x->close && !x->early && !x->stopped && l->at == l->n && !net_timed_out(l->c)) link_keep(x->c, l);
        else link_free(l);
        // The server may have closed the old connection just as we wrote. Ask again
        // only if it cannot have acted on it: nothing may ever be sent twice.
        if (ok || !reused || x->q->over || x->answered || atomic_load(&x->c->stop.on) || str_eq(x->r->err, tr("Cancelled."))) break;
        if (!may_repeat(x->method) && x->all_sent) break;
        *x->r->err = 0;
    }
    forget_ways(x);
    free(where);
    return ok;
}
static bool set_url(Run *x, const char *s) {
    url_free(&x->url);
    if (!url_parse(s, &x->url)) return fail(x, tr("This address is not valid: %.180s"), s);
    if (!str_eq(x->url.scheme, "https") && !str_eq(x->url.scheme, "http")) return fail(x, tr("Addresses that begin with %.30s: cannot be opened here."), x->url.scheme);
    free(x->r->final_url);
    char *origin = url_scheme_host(&x->url);
    Buf b = {0};
    bool usual = x->url.port == (str_eq(x->url.scheme, "https") ? 443 : 80);
    if (usual) *strrchr(origin, ':') = 0;
    buf_fmt(&b, "%s%s", origin, x->url.path);
    free(origin);
    x->r->final_url = b.p;
    return true;
}
static bool follow(Run *x, bool *again) {
    HttpRes *r = x->r;
    const char *to = http_header(r, "Location");
    *again = false;
    int s = r->status;
    if (x->q->max_redirects <= 0 || !to || (s != 301 && s != 302 && s != 303 && s != 307 && s != 308)) return true;
    Buf next = {0};
    url_join(r->final_url, to, &next);
    bool was_secure = str_eq(x->url.scheme, "https");
    char *before = url_scheme_host(&x->url), *after = NULL;
    bool ok = set_url(x, next.p ? next.p : "");
    if (ok) {
        after = url_scheme_host(&x->url);
        if (!str_eq(before, after)) x->own_host = false; // for good, even if it leads back
        // What was written for one server is not for another, any more than the password is
        if (!x->own_host && x->send_body && (s == 307 || s == 308)) ok = fail(x, tr("The server wants this sent to %.120s instead. That was refused."), x->url.host);
        if (was_secure && !str_eq(x->url.scheme, "https")) ok = fail(x, tr("The server wants to continue without encryption, at %.120s. That was refused."), x->url.host);
    }
    if ((s == 303 && !str_eq(x->method, "HEAD")) || ((s == 301 || s == 302) && str_eq(x->method, "POST"))) {
        x->method = "GET";
        x->send_body = false;
    }
    free(before);
    free(after);
    buf_free(&next);
    *again = ok;
    return ok;
}
// The request has the password in it, and an answer may bring a token: nobody has to say which ones do
CLEAN(bool, http_do, BELOW_256K, (HttpClient *c, const HttpReq *q, HttpRes *r), (c, q, r)) {
    *r = (HttpRes){.body.secret = true, .headers.secret = true};
    net_no_names = net_no_such = false;
    pthread_mutex_lock(&c->mu);
    c->busy = true;
    c->slept = slept();
    pthread_mutex_unlock(&c->mu);
    Run x = {.c = c, .q = q, .r = r, .method = q->method ? q->method : "GET", .send_body = q->body_n > 0 || (q->body && q->method && !is_get(q->method)), .own_host = true};
    bool ok = set_url(&x, q->url ? q->url : ""), again = ok;
    size_t mn = token_len(x.method);
    if (ok && (!mn || x.method[mn])) ok = again = fail(&x, "This request method is not valid.");
    for (const char *const *h = q->headers; ok && h && *h; h++)
        if (!good_header(*h)) ok = again = fail(&x, "%s", tr("This name or password contains characters that cannot be sent."));
    for (int hops = 0; again; hops++) {
        if (hops && hops > q->max_redirects) ok = fail(&x, tr("%.150s keeps sending Fosta from one address to the next."), x.url.host);
        ok = ok && exchange(&x) && follow(&x, &again);
        if (!ok) break;
    }
    url_free(&x.url);
    pthread_mutex_lock(&c->mu);
    const bool woken = c->woken, moved = c->moved;
    if (woken || moved) net_cancel_reset(&c->stop); // it was meant for this one, not for the next
    c->busy = c->woken = c->listening = c->moved = false;
    pthread_mutex_unlock(&c->mu);
    if (ok) *r->err = 0;
    else {
        if (woken) snprintf(r->err, sizeof r->err, "%s", tr("The connection was lost while the computer slept. Try again."));
        else if (moved) snprintf(r->err, sizeof r->err, "%s", tr("The connection was lost. Try again."));
        else if (atomic_load(&c->stop.on)) { snprintf(r->err, sizeof r->err, "%s", tr("Cancelled.")); net_cancel_reset(&c->stop); }
        buf_free(&r->body);
        r->status = 0;
        r->no_names = net_no_names;
        r->no_such = net_no_such;
        r->unsent = !x.gone_out;
    }
    return ok;
}

HttpClient *http_new(void) {
    HttpClient *c = xcalloc(1, sizeof *c);
    net_cancel_init(&c->stop);
    pthread_mutex_init(&c->mu, NULL);
    pthread_mutex_lock(&clients_mu);
    vec_push(&clients, c);
    pthread_mutex_unlock(&clients_mu);
    return c;
}
void http_free(HttpClient *c) {
    if (!c) return;
    pthread_mutex_lock(&clients_mu);
    for (int i = clients.n; i-- > 0;) if (clients.v[i] == c) vec_del(&clients, i);
    pthread_mutex_unlock(&clients_mu);
    for (int i = 0; i < LINKS; i++) link_free(c->idle[i]);
    net_cancel_free(&c->stop);
    pthread_mutex_destroy(&c->mu);
    free(c);
}
bool http_stopped(HttpClient *c) { return atomic_load(&c->stop.on); }
void http_abort(HttpClient *c) { net_cancel_fire(&c->stop); }
Cancel *http_stop(HttpClient *c) { return &c->stop; }
void http_awake(HttpClient *c) {
    pthread_mutex_lock(&c->mu);
    if (c->busy && slept() > c->slept + 1) {
        c->woken = true;
        net_cancel_fire(&c->stop);
    }
    pthread_mutex_unlock(&c->mu);
}
void http_res_free(HttpRes *r) {
    buf_free(&r->body); // and is wiped, as http_do has said
    buf_free(&r->headers);
    free(r->final_url);
    *r = (HttpRes){0};
}
