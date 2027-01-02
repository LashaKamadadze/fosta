// How an account signs in: a password, a token, or OAuth 2 (RFC 6749) with PKCE
// (7636) through the browser and a loopback port (8252), or with a code typed
// elsewhere (8628). Servers say what they offer in RFC 8414 and 9728 metadata.
//
// A token is worth as much as a password, so the rules are the same: it goes only
// to hosts that belong to the address or were accepted, and only encrypted.
#include "mail/jmap.h"
#include "crypto/crypto.h"
#include "sys/sys.h"
#include <errno.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

enum { FLOW_LASTS = 600 }; // seconds the browser may take

// ── Credentials ─────────────────────────────────────────────────
static void drop_secret(char **s) {
    if (*s) wipe(*s, strlen(*s));
    free(*s);
    *s = NULL;
}
void jmap_grant_free(Grant *g) {
    drop_secret(&g->access); drop_secret(&g->refresh);
    free(g->endpoint); free(g->client);
    *g = (Grant){0};
}
static char *copy(const char *s) { return s ? xstrdup(s) : NULL; }
Cred *jmap_cred_new(const char *name, const char *secret, bool token, const Grant *g) { // secret and g NULL: it is in the keyring
    Cred *c = xcalloc(1, sizeof *c);
    atomic_init(&c->refs, 1);
    pthread_mutex_init(&c->mu, NULL);
    pthread_cond_init(&c->cv, NULL);
    c->name = xstrdup(name);
    c->token = token;
    c->oauth = g != NULL;
    if (g) c->g = (Grant){copy(g->access), copy(g->refresh), copy(g->endpoint), copy(g->client), g->expires};
    else if (secret) c->g.access = xstrdup(secret);
    c->save = c->g.access;
    c->gen = 1;
    return c;
}
Cred *jmap_cred_ref(Cred *c) { atomic_fetch_add(&c->refs, 1); return c; }
void jmap_cred_drop(Cred *c) {
    if (!c || atomic_fetch_sub(&c->refs, 1) > 1) return;
    jmap_grant_free(&c->g);
    pthread_mutex_destroy(&c->mu);
    pthread_cond_destroy(&c->cv);
    free(c->name);
    free(c);
}
static bool begin(Cred *c, const atomic_bool *stop) { // under mu: one thread at a time speaks to the keyring or the token endpoint
    while (c->busy && !atomic_load(stop)) {
        struct timespec t;
        clock_gettime(CLOCK_REALTIME, &t);
        t.tv_nsec += 100000000;
        if (t.tv_nsec >= 1000000000) { t.tv_nsec -= 1000000000; t.tv_sec++; }
        pthread_cond_timedwait(&c->cv, &c->mu, &t);
    }
    if (c->busy) return false;
    c->busy = true;
    return true;
}
static void end(Cred *c) { c->busy = false; pthread_cond_broadcast(&c->cv); }
static const char *kind(const Cred *c) { return c->oauth ? "oauth" : "password"; }
static char *grant_text(const Grant *g) {
    // Every string twice as large at worst; reserved at once, so that no copies stay behind
    size_t n = strlen(g->access) + (g->refresh ? strlen(g->refresh) : 0) + strlen(g->endpoint ? g->endpoint : "") + strlen(g->client ? g->client : "");
    JW w = {.b = {.p = xmalloc(n * 6 + 256), .cap = n * 6 + 256}};
    w.b.p[0] = 0;
    jw_obj(&w);
    jw_kstr(&w, "access", g->access); jw_kstr(&w, "refresh", g->refresh); jw_kstr(&w, "endpoint", g->endpoint); jw_kstr(&w, "client", g->client);
    jw_kint(&w, "expires", g->expires);
    jw_end_obj(&w);
    return w.b.p;
}
static bool grant_read(const char *text, Grant *g) {
    Arena a = {.secret = true};
    const Json *j = json_parse(&a, text, strlen(text));
    bool ok = json_str(j, "access");
    if (ok) *g = (Grant){copy(json_str(j, "access")), copy(json_str(j, "refresh")), copy(json_str(j, "endpoint")), copy(json_str(j, "client")), json_int(j, "expires", 0)};
    arena_free(&a);
    return ok;
}
static bool save(const Cred *c, const Grant *g, char why[ERR_TEXT], const atomic_bool *stop) {
    char *text = c->oauth ? grant_text(g) : xstrdup(g->access);
    bool ok = jmap_secret_save(c->name, kind(c), text, why, stop);
    drop_secret(&text);
    return ok;
}
// Makes sure the secret is there: saves a new one, or asks the keyring. why: "" or what went wrong
CLEAN(bool, jmap_cred_load, BELOW_64K, (Cred *c, char why[ERR_TEXT], bool *unsaved, const atomic_bool *stop), (c, why, unsaved, stop)) {
    *why = 0;
    *unsaved = false;
    pthread_mutex_lock(&c->mu);
    if (!begin(c, stop)) { pthread_mutex_unlock(&c->mu); return false; }
    bool have = c->g.access, must_save = c->save;
    Grant g = {copy(c->g.access), copy(c->g.refresh), copy(c->g.endpoint), copy(c->g.client), c->g.expires};
    pthread_mutex_unlock(&c->mu);
    if (have && must_save) *unsaved = !save(c, &g, why, stop);
    jmap_grant_free(&g);
    if (!have) {
        SecretStatus st;
        char *text = jmap_secret_read(c->name, kind(c), &st, why, stop);
        if (text && !c->oauth) { g.access = text; text = NULL; }
        else if (text) grant_read(text, &g);
        if (st == SECRET_ABSENT) *why = 0; // there simply is none
        drop_secret(&text);
    }
    pthread_mutex_lock(&c->mu);
    if (must_save && !*unsaved) c->save = false;
    c->asked |= have && must_save;
    if (g.access) { jmap_grant_free(&c->g); c->g = g; c->gen++; }
    have = c->g.access;
    end(c);
    pthread_mutex_unlock(&c->mu);
    return have;
}
CLEAN(char *, jmap_cred_secret, BELOW_4K, (Cred *c, u64 *gen, i64 *expires), (c, gen, expires)) { // a copy; NULL if there is none
    pthread_mutex_lock(&c->mu);
    char *s = copy(c->g.access);
    if (gen) *gen = c->gen;
    if (expires) *expires = c->g.expires;
    pthread_mutex_unlock(&c->mu);
    return s;
}
bool jmap_cred_fresh(Cred *c) {
    pthread_mutex_lock(&c->mu);
    bool yes = c->save && !c->asked;
    pthread_mutex_unlock(&c->mu);
    return yes;
}
bool jmap_cred_unsaved(Cred *c) {
    pthread_mutex_lock(&c->mu);
    bool yes = c->save;
    pthread_mutex_unlock(&c->mu);
    return yes;
}
bool jmap_cred_forget(Cred *c, const atomic_bool *stop) { // of either kind: it may have been signed in in both ways
    static const char *const KINDS[] = {"password", "oauth"};
    bool gone = true;
    for (int i = 0; i < COUNT(KINDS); i++) {
        jmap_secret_delete(c->name, KINDS[i], stop); // may ask for the password of the keyring
        gone = gone && !(stop && atomic_load(stop)) && secret_where(c->name, KINDS[i]) == SECRET_NOWHERE; // and this never does. Not after a stop: the deletion may still hold the keyring
    }
    return gone;
}

// ── The token endpoint ──────────────────────────────────────────
static void form(Buf *b, const char *key, const char *value) {
    if (!value) return;
    buf_fmt(b, "%s%s=", b->n ? "&" : "", key);
    url_encode(b, value, "");
}
typedef struct { Net net; Grant g; char error[64], text[ERR_TEXT]; int interval; } TokenAnswer;
static void token_post(HttpClient *h, const char *url, const Buf *body, TokenAnswer *out) {
    HttpRes r;
    Arena a = {.secret = true};
    *out = (TokenAnswer){0};
    const char *headers[] = {"Content-Type: application/x-www-form-urlencoded", "Accept: application/json", NULL};
    bool ok = http_do(h, &(HttpReq){.method = "POST", .url = url, .headers = headers, .body = body->p, .body_n = body->n, .timeout = 30, .max_size = 1 << 20}, &r);
    out->net = jmap_http_result(&r, ok, NULL, out->text);
    const Json *j = ok ? json_parse(&a, r.body.p ? r.body.p : "", r.body.n) : NULL;
    const char *error = json_str(j, "error"), *said = json_str(j, "error_description"), *type = json_str(j, "token_type");
    if (out->net == NET_OK && json_str(j, "access_token") && (!type || str_ieq(type, "bearer"))) {
        i64 lasts = json_int(j, "expires_in", 0);
        out->g = (Grant){.access = copy(json_str(j, "access_token")), .refresh = copy(json_str(j, "refresh_token")), .expires = lasts > 0 ? time(NULL) + lasts - CLAMP(lasts / 10, 1, 120) : 0}; // a little early, so that nothing is refused
    } else if (error) { // 400 with a reason, RFC 6749, 5.2
        out->net = str_eq(error, "temporarily_unavailable") || str_eq(error, "server_error") ? NET_LATER : NET_AUTH;
        snprintf(out->error, sizeof out->error, "%s", error);
        if (said) snprintf(out->text, sizeof out->text, tr("The server refused: %.200s"), CLIP(said, 200));
    } else if (out->net == NET_OK) { out->net = NET_REFUSED; snprintf(out->text, sizeof out->text, "%s", tr("Fosta does not understand the server's answer to the sign-in. Try again, or use a password.")); }
    http_res_free(&r);
    arena_free(&a);
}
// A new access token in place of the one with number `gen`. Whoever comes second finds
// the work done. A server may give a new refresh token with it and forget the old one
// (rotation): so it is saved before anybody uses what came with it.
CLEAN(Net, jmap_cred_renew, BELOW_64K, (Cred *c, HttpClient *h, u64 gen, const Trust *t, bool *ours, bool *unsaved, char err[ERR_TEXT], const atomic_bool *stop), (c, h, gen, t, ours, unsaved, err, stop)) {
    *ours = *unsaved = false;
    pthread_mutex_lock(&c->mu);
    if (!begin(c, stop)) { pthread_mutex_unlock(&c->mu); snprintf(err, ERR_TEXT, "%s", tr("Cancelled.")); return NET_OFFLINE; }
    if (c->gen != gen) { end(c); pthread_mutex_unlock(&c->mu); return NET_OK; }
    Buf body = {0};
    char *url = copy(c->g.endpoint), *old = copy(c->g.refresh), *client = copy(c->g.client);
    pthread_mutex_unlock(&c->mu);
    TokenAnswer r = {.net = NET_AUTH};
    char ask[256];
    if (!old || !url) snprintf(r.text, sizeof r.text, "%s", tr("The sign-in has run out. Sign in again."));
    else if (!jmap_url_trusted(t, url, ask) || !jmap_url_allowed(url)) { r.net = NET_AUTH; snprintf(r.text, sizeof r.text, "%s", tr("The server wants to renew the sign-in somewhere else. That was refused. Sign in again.")); }
    else {
        body.p = xmalloc(body.cap = strlen(old) * 3 + strlen(client ? client : "") * 3 + 100);
        body.p[0] = 0;
        form(&body, "grant_type", "refresh_token"); form(&body, "refresh_token", old); form(&body, "client_id", client);
        jmap_secret_coming(true); // asked for, the old one may be worth nothing any more: who ends now waits for the answer and until it is saved
        token_post(h, url, &body, &r);
        if (r.net == NET_AUTH) snprintf(err, ERR_TEXT, "%s", tr("The server has ended this sign-in. Sign in again."));
        else if (r.net == NET_OK) {
            if (!r.g.refresh) r.g.refresh = copy(old); // not rotated: the old one goes on
            r.g.endpoint = copy(url);
            r.g.client = copy(client);
            *unsaved = !save(c, &r.g, err, stop);
            *ours = true;
        }
        jmap_secret_coming(false);
    }
    if (r.net != NET_OK && !(r.net == NET_AUTH && *r.error)) snprintf(err, ERR_TEXT, "%s", r.text);
    pthread_mutex_lock(&c->mu);
    if (r.net == NET_OK) { jmap_grant_free(&c->g); c->g = r.g; c->gen++; c->save = *unsaved; } // not saved: once more when the person refreshes
    end(c);
    pthread_mutex_unlock(&c->mu);
    if (body.p) wipe(body.p, body.n);
    buf_free(&body);
    drop_secret(&old);
    free(url);
    free(client);
    return r.net;
}

// ── What the server offers ──────────────────────────────────────
typedef struct { char *issuer, *authorize, *token, *device, *signup, *scope; bool pkce, iss; } Offer;
static void offer_free(Offer *o) {
    free(o->issuer); free(o->authorize); free(o->token); free(o->device); free(o->signup); free(o->scope);
    *o = (Offer){0};
}
static const Json *fetch(HttpClient *h, const char *url, Arena *a) {
    HttpRes r;
    if (!jmap_url_allowed(url)) return NULL;
    bool ok = http_do(h, &(HttpReq){.method = "GET", .url = url, .headers = (const char *const[]){"Accept: application/json", NULL}, .timeout = 15, .max_size = 1 << 20}, &r);
    const Json *j = ok && r.status == 200 ? json_parse(a, r.body.p ? r.body.p : "", r.body.n) : NULL;
    http_res_free(&r);
    return j && j->type == J_OBJ ? j : NULL;
}
static char *origin(const char *url, const char **path) { // "https://host:port"; path points into url
    const char *s = strstr(url, "://");
    if (!s) return NULL;
    size_t n = (size_t)(s + 3 - url) + strcspn(s + 3, "/?#");
    *path = url + n;
    return xstrndup(url, n);
}
static char *well_known(const char *issuer, const char *what) { // RFC 8414, 3.1: between the host and the path
    const char *path = "";
    char *o = origin(issuer, &path);
    Buf b = {0};
    buf_fmt(&b, "%s/.well-known/%s%s", o ? o : "", what, str_eq(path, "/") ? "" : path);
    free(o);
    return b.p;
}
static bool same_issuer(const char *a, const char *b) { // to the letter, but for a slash at the end; a proxy may have changed scheme and port of this machine
    size_t n = strlen(a), k = strlen(b);
    while (n && a[n - 1] == '/') n--;
    while (k && b[k - 1] == '/') k--;
    if (n == k && !strncmp(a, b, n)) return true;
    char *x = jmap_own_url(b, a);
    bool same = false;
    if (x) {
        Url u, v;
        if (url_parse(a, &u)) {
            if (url_parse(b, &v)) { same = jmap_loopback(u.host) && jmap_loopback(v.host) && u.port == v.port && str_eq(u.path, v.path); url_free(&v); }
            url_free(&u);
        }
        free(x);
    }
    return same;
}
static bool lists(const Json *j, const char *key, const char *word) {
    const Json *l = json_get(j, key);
    for (const Json *x = l && l->type == J_ARR ? l->child : NULL; x; x = x->next) if (x->type == J_STR && str_eq(x->str, word)) return true;
    return false;
}
// Only what a mail program needs, not the server's settings: the names that Stalwart 1 has, and those from before
static bool wanted_scope(const char *s) {
    static const char *const OURS[] = {"offline_access", "urn:ietf:params:oauth:scope:mail", "urn:ietf:params:oauth:scope:contacts", "urn:ietf:params:oauth:scope:calendars"};
    for (int i = 0; i < COUNT(OURS); i++) if (str_eq(s, OURS[i])) return true;
    return str_starts(s, "urn:ietf:params:jmap:");
}
static bool offer_get(HttpClient *h, const char *mail_url, Offer *o) {
    Arena a = {0};
    const char *path;
    char *site = origin(mail_url, &path), *url;
    Buf b = {0};
    *o = (Offer){0};
    if (!site) return false;
    buf_fmt(&b, "%s/.well-known/oauth-protected-resource", site); // RFC 9728: who signs people in for this server?
    const Json *res = fetch(h, b.p, &a);
    if (!res && *path && !str_eq(path, "/")) { // where each path speaks for itself, as in Stalwart 1
        url = well_known(mail_url, "oauth-protected-resource");
        res = fetch(h, url, &a);
        free(url);
    }
    const Json *first = json_at(json_get(res, "authorization_servers"), 0), *j = NULL;
    const char *issuer = first && first->type == J_STR ? first->str : site;
    static const char *const WHERE[] = {"oauth-authorization-server", "openid-configuration"};
    for (int i = 0; i < COUNT(WHERE) && !j; i++) {
        url = well_known(issuer, WHERE[i]);
        j = fetch(h, url, &a);
        free(url);
        // It must speak for itself: otherwise one server could hand out the endpoints of another
        if (j && !(json_str(j, "issuer") && same_issuer(json_str(j, "issuer"), issuer))) { log_msg("oauth: %s calls itself %s", issuer, json_str(j, "issuer") ? json_str(j, "issuer") : "nothing"); j = NULL; }
    }
    if (json_str(j, "token_endpoint")) {
        o->issuer = xstrdup(json_str(j, "issuer"));
        o->token = jmap_own_url(issuer, json_str(j, "token_endpoint"));
        o->authorize = jmap_own_url(issuer, json_str(j, "authorization_endpoint"));
        o->device = jmap_own_url(issuer, json_str(j, "device_authorization_endpoint"));
        o->signup = jmap_own_url(issuer, json_str(j, "registration_endpoint"));
        o->pkce = lists(j, "code_challenge_methods_supported", "S256");
        o->iss = json_bool(j, "authorization_response_iss_parameter_supported", false);
        Buf scope = {0}; // the mail and what goes with it, for as long as the person does not say otherwise
        const Json *all = json_get(j, "scopes_supported");
        for (const Json *x = all && all->type == J_ARR ? all->child : NULL; x; x = x->next)
            if (x->type == J_STR && wanted_scope(x->str)) buf_fmt(&scope, "%s%s", scope.n ? " " : "", x->str);
        o->scope = scope.p;
    }
    bool ok = o->token;
    buf_free(&b);
    free(site);
    arena_free(&a);
    return ok;
}
// In the browser only with PKCE, or if there is nothing else: without it another program
// on this computer could use a code it has caught. A code to type needs no such care
static int ways_of(const Offer *o) {
    int w = WAY_PASSWORD;
    if (o->device) w |= WAY_CODE;
    if (o->authorize && (o->pkce || !o->device)) w |= WAY_BROWSER;
    return w;
}
static char *client_id(HttpClient *h, const Offer *o) { // RFC 7591, where anybody may register; elsewhere our name has to do
    char *id = NULL;
    if (o->signup) {
        JW w = {0};
        jw_obj(&w);
        jw_kstr(&w, "client_name", APP_NAME); jw_kstr(&w, "application_type", "native"); jw_kstr(&w, "token_endpoint_auth_method", "none");
        jw_key(&w, "redirect_uris"); jw_raw(&w, "[\"http://127.0.0.1/callback\"]");
        jw_key(&w, "response_types"); jw_raw(&w, "[\"code\"]");
        jw_key(&w, "grant_types"); jw_raw(&w, "[\"authorization_code\",\"refresh_token\",\"urn:ietf:params:oauth:grant-type:device_code\"]");
        if (o->scope && *o->scope) jw_kstr(&w, "scope", o->scope); // what is not named here Stalwart 1 refuses later: "invalid_scope"
        jw_end_obj(&w);
        HttpRes r;
        Arena a = {0};
        bool ok = http_do(h, &(HttpReq){.method = "POST", .url = o->signup, .headers = (const char *const[]){"Content-Type: application/json", "Accept: application/json", NULL},
                                        .body = w.b.p, .body_n = w.b.n, .timeout = 20, .max_size = 1 << 20}, &r);
        buf_free(&w.b);
        if (ok && r.status >= 200 && r.status < 300) id = copy(json_str(json_parse(&a, r.body.p ? r.body.p : "", r.body.n), "client_id"));
        http_res_free(&r);
        arena_free(&a);
    }
    return id ? id : xstrdup(APP_ID);
}

// ── Signing in: one thread for each try ─────────────────────────
struct Flow {
    pthread_t thread;
    atomic_bool stop, done;
    HttpClient *http;
    char *email, *server;
    Strs hosts;
    int way;                   // 0: only find out which there are
    SetupState *st;
};
static Vec(Flow *) flows; // interface thread

static void say(Flow *f, int step, const char *text) { jmap_told_send(jmap_told_new(f->st, step, text)); }
static void step(int n, const char *text, void *user) { say(user, n, text); }
static void random_text(char out[44]) { // 256 bits, as base64url
    u8 r[32];
    Buf b = {.secret = true};
    random_bytes(r, sizeof r);
    base64_encode(r, sizeof r, true, &b);
    snprintf(out, 44, "%.43s", b.p);
    wipe(r, sizeof r);
    buf_free(&b);
}
static void answer_page(int fd, int status, const char *title, const char *format) { // format: with our name for %s
    Buf b = {0}, page = {0};
    char text[400];
    snprintf(text, sizeof text, format, APP_NAME);
    buf_fmt(&page, "<!doctype html><meta charset=utf-8><title>%s</title><style>body{font:16px/1.5 system-ui,sans-serif;margin:18vh auto;max-width:28em;padding:0 1em;color-scheme:light dark}</style>"
                   "<h1 style=\"font-size:1.4em\">%s</h1><p>%s", title, title, text);
    buf_fmt(&b, "HTTP/1.1 %d %s\r\nContent-Type: text/html; charset=utf-8\r\nContent-Length: %zu\r\nCache-Control: no-store\r\nReferrer-Policy: no-referrer\r\n"
                "Content-Security-Policy: default-src 'none'; style-src 'unsafe-inline'\r\nConnection: close\r\n\r\n%s", status, status == 200 ? "OK" : "Not Found", page.n, page.p);
    for (size_t at = 0; at < b.n;) { ssize_t w = send(fd, b.p + at, b.n - at, MSG_NOSIGNAL); if (w <= 0) break; at += (size_t)w; }
    buf_free(&b);
    buf_free(&page);
}
static char *param(const char *query, const char *name) { // decoded, or NULL
    size_t n = strlen(name);
    for (const char *s = query; s && *s;) {
        size_t k = strcspn(s, "& ");
        if (!strncmp(s, name, n) && s[n] == '=') {
            Buf b = {.secret = true};
            buf_str(&b, "");
            for (size_t i = n + 1; i < k; i++) if (s[i] == '+') { buf_str(&b, "%20"); } else buf_ch(&b, s[i]);
            Buf out = {.secret = true};
            url_decode(&out, b.p, b.n);
            buf_free(&b);
            return out.p ? out.p : xstrdup("");
        }
        s += k;
        if (*s != '&') break;
        s++;
    }
    return NULL;
}
// Waits for the browser to come back with a code. Anything on this computer can knock
// here, and so can any web page: whoever does not know `state` is sent away, and the
// wait goes on.
static char *wait_for_code(Flow *f, int listener, const char *state, const Offer *o, char err[ERR_TEXT]) {
    double until = now_s() + FLOW_LASTS;
    char *code = NULL;
    snprintf(err, ERR_TEXT, "%s", tr("Nobody signed in within ten minutes. Try again."));
    for (bool over = false; !over && !atomic_load(&f->stop) && now_s() < until;) {
        struct pollfd p = {listener, POLLIN, 0};
        if (poll(&p, 1, 200) <= 0) continue;
        int fd = accept4(listener, NULL, NULL, SOCK_CLOEXEC);
        if (fd < 0) continue;
        char t[8192];
        size_t n = 0;
        double end_ = now_s() + 3; // a line and some headers: at once or not at all
        t[0] = 0;
        while (n < sizeof t - 1 && !strstr(t, "\r\n\r\n") && now_s() < end_ && !atomic_load(&f->stop)) {
            struct pollfd q = {fd, POLLIN, 0};
            if (poll(&q, 1, 100) <= 0) continue;
            ssize_t r = recv(fd, t + n, sizeof t - 1 - n, 0);
            if (r <= 0) break;
            n += (size_t)r;
            t[n] = 0;
        }
        t[strcspn(t, "\r\n")] = 0;
        const char *query = str_starts(t, "GET /callback?") ? t + 14 : NULL;
        char *got = param(query, "state"), *c = param(query, "code"), *bad = param(query, "error"), *said = param(query, "error_description"), *iss = param(query, "iss");
        if (!got || strlen(got) != strlen(state) || !ct_equal(got, state, strlen(state))) answer_page(fd, 404, tr("Nothing here"), tr("This address only serves a sign-in that is going on in %s."));
        else if ((iss && !same_issuer(iss, o->issuer)) || (!iss && o->iss)) { // RFC 9207: the answer of another server, slipped in
            over = true;
            snprintf(err, ERR_TEXT, "%s", tr("The answer came from another server than the one that was asked. Nothing was sent to it."));
            answer_page(fd, 200, tr("This did not work"), tr("The answer did not come from your mail server. Go back to %s."));
        } else if (c && *c) {
            over = true;
            code = xstrdup(c);
            *err = 0;
            answer_page(fd, 200, tr("Signed in"), tr("You can close this page and go back to %s."));
        } else {
            over = true;
            if (str_eq(bad, "access_denied")) snprintf(err, ERR_TEXT, "%s", tr("You did not allow it, so nothing was set up."));
            else snprintf(err, ERR_TEXT, tr("The server did not let you in: %.200s"), CLIP(said ? said : bad ? bad : tr("it gave no reason"), 200));
            answer_page(fd, 200, tr("Not signed in"), tr("Go back to %s to try again."));
        }
        if (c) wipe(c, strlen(c));
        free(got); free(c); free(bad); free(said); free(iss);
        wipe(t, sizeof t);
        shutdown(fd, SHUT_WR);
        close(fd);
    }
    if (atomic_load(&f->stop)) snprintf(err, ERR_TEXT, "%s", tr("Cancelled."));
    return code;
}
static Net by_browser(Flow *f, const Offer *o, const char *client, Grant *g, char err[ERR_TEXT]) {
    struct sockaddr_in at = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    socklen_t len = sizeof at;
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0 || bind(fd, (struct sockaddr *)&at, sizeof at) || listen(fd, 8) || getsockname(fd, (struct sockaddr *)&at, &len)) {
        snprintf(err, ERR_TEXT, tr("This computer has no free port for the browser's answer: %.80s"), strerror(errno));
        if (fd >= 0) close(fd);
        return NET_REFUSED;
    }
    char state[44], verifier[44], back[64];
    u8 h[32];
    Buf challenge = {0}, url = {0};
    random_text(state);
    random_text(verifier);
    sha256(verifier, strlen(verifier), h);
    base64_encode(h, 32, true, &challenge);
    while (challenge.n && challenge.p[challenge.n - 1] == '=') challenge.p[--challenge.n] = 0;
    snprintf(back, sizeof back, "http://127.0.0.1:%d/callback", ntohs(at.sin_port));
    buf_str(&url, o->authorize);
    buf_str(&url, strchr(o->authorize, '?') ? "&" : "?");
    Buf q = {.secret = true};
    form(&q, "response_type", "code"); form(&q, "client_id", client); form(&q, "redirect_uri", back); form(&q, "state", state);
    form(&q, "code_challenge", challenge.p); form(&q, "code_challenge_method", "S256");
    if (o->scope) form(&q, "scope", o->scope);
    if (f->email && *f->email) form(&q, "login_hint", f->email);
    buf_str(&url, q.p);
    Told *t = jmap_told_new(f->st, 2, tr("Sign in with your browser. This goes on when you are done."));
    snprintf(t->visit, sizeof t->visit, "%s", url.p);
    t->open = true;
    if (url.n >= sizeof t->visit) { snprintf(err, ERR_TEXT, "%s", tr("The server's sign-in address is too long.")); jmap_told_free(t); close(fd); buf_free(&q); buf_free(&url); buf_free(&challenge); return NET_REFUSED; }
    jmap_told_send(t);
    char *code = wait_for_code(f, fd, state, o, err);
    close(fd);
    Net n = NET_REFUSED;
    if (code) {
        q.n = 0;
        form(&q, "grant_type", "authorization_code"); form(&q, "code", code); form(&q, "redirect_uri", back); form(&q, "client_id", client); form(&q, "code_verifier", verifier);
        say(f, 2, tr("Signing in"));
        TokenAnswer r;
        token_post(f->http, o->token, &q, &r);
        n = r.net;
        if (n == NET_OK) *g = r.g; else snprintf(err, ERR_TEXT, "%s", r.text);
        wipe(code, strlen(code));
        free(code);
    }
    wipe(verifier, sizeof verifier);
    buf_free(&q); buf_free(&url); buf_free(&challenge);
    return n;
}
static void rest(Flow *f, double seconds) { for (double end_ = now_s() + seconds; now_s() < end_ && !atomic_load(&f->stop);) usleep(50000); }
static Net by_code(Flow *f, const Offer *o, const char *client, Grant *g, char err[ERR_TEXT]) { // RFC 8628
    Buf q = {.secret = true};
    HttpRes r;
    Arena a = {.secret = true};
    form(&q, "client_id", client);
    if (o->scope) form(&q, "scope", o->scope);
    bool ok = http_do(f->http, &(HttpReq){.method = "POST", .url = o->device, .headers = (const char *const[]){"Content-Type: application/x-www-form-urlencoded", "Accept: application/json", NULL},
                                          .body = q.p, .body_n = q.n, .timeout = 30, .max_size = 1 << 20}, &r);
    Net n = jmap_http_result(&r, ok, NULL, err);
    const Json *j = n == NET_OK ? json_parse(&a, r.body.p ? r.body.p : "", r.body.n) : NULL;
    const char *secret = json_str(j, "device_code"), *code = json_str(j, "user_code"), *visit = json_str(j, "verification_uri"), *whole = json_str(j, "verification_uri_complete");
    char *page = jmap_own_url(o->token, visit), *full = jmap_own_url(o->token, whole);
    if (n == NET_OK && (!secret || !code || !page || strlen(page) > 250 || (full && strlen(full) > 1000) || strlen(code) > 60)) { n = NET_REFUSED; snprintf(err, ERR_TEXT, "%s", tr("Fosta does not understand the server's answer to the sign-in. Try again, or use a password.")); }
    if (n == NET_OK) {
        double pause = (double)CLAMP(json_int(j, "interval", 5), 1, 60), until = now_s() + (double)CLAMP(json_int(j, "expires_in", 900), 10, 3600);
        Told *t = jmap_told_new(f->st, 2, tr("Open the page and type in the code. This goes on when you are done."));
        snprintf(t->code, sizeof t->code, "%s", code);
        snprintf(t->visit, sizeof t->visit, "%s", full ? full : page);
        snprintf(t->url, sizeof t->url, "%s", page);
        jmap_told_send(t);
        q.n = 0;
        form(&q, "grant_type", "urn:ietf:params:oauth:grant-type:device_code"); form(&q, "device_code", secret); form(&q, "client_id", client);
        n = NET_AUTH;
        snprintf(err, ERR_TEXT, "%s", tr("The code has run out before anybody typed it in. Try again."));
        while (now_s() < until && !atomic_load(&f->stop)) {
            rest(f, pause);
            if (atomic_load(&f->stop)) break;
            TokenAnswer x;
            token_post(f->http, o->token, &q, &x);
            if (x.net == NET_OK) { *g = x.g; n = NET_OK; break; }
            if (str_eq(x.error, "authorization_pending")) continue;
            if (str_eq(x.error, "slow_down")) { pause += 5; continue; }
            if (x.net == NET_OFFLINE || x.net == NET_LATER) { pause = MIN(pause * 2, 60); continue; } // RFC 8628, 3.5
            if (str_eq(x.error, "access_denied")) snprintf(err, ERR_TEXT, "%s", tr("You did not allow it, so nothing was set up."));
            else if (!str_eq(x.error, "expired_token")) snprintf(err, ERR_TEXT, "%s", x.text);
            break;
        }
        if (atomic_load(&f->stop)) snprintf(err, ERR_TEXT, "%s", tr("Cancelled."));
    }
    free(page);
    free(full);
    buf_free(&q);
    http_res_free(&r);
    arena_free(&a);
    return n;
}
static void *flow_main(void *user);
CLEAN(void *, flow_main, BELOW_64K, (void *user), (user)) {
    Flow *f = user;
    char err[ERR_TEXT] = "", ask[256] = "", *url = NULL, *login = NULL;
    const char *at = strrchr(f->email, '@');
    Session *s = NULL;
    Offer o = {0};
    Grant g = {0};
    Told *t = NULL;
    // Which server is it? Nothing of the person is told to anybody on the way
    Net n = jmap_discover(f->http, &(Login){.email = f->email, .server = f->server, .hosts = &f->hosts, .ask = ask}, step, f, &s, &url, &login, err);
    Strs hosts = {0};
    for (int i = 0; i < f->hosts.n; i++) jmap_strs_add(&hosts, f->hosts.v[i]);
    if (n == NET_OK) jmap_url_host(url, &hosts);
    const Trust trust = {at ? at + 1 : NULL, &hosts};
    bool offered = n == NET_OK && offer_get(f->http, url, &o);
    if (n == NET_OK && !f->way) {
        t = jmap_told_new(f->st, 1, "");
        t->ways = offered ? ways_of(&o) : WAY_PASSWORD;
        snprintf(t->url, sizeof t->url, "%s", url);
        t->ok = true;
    } else if (n == NET_OK && (!offered || !(ways_of(&o) & f->way))) { n = NET_REFUSED; snprintf(err, sizeof err, "%s", tr("This server does not offer this way to sign in. Use your password, or an app password.")); }
    else if (n == NET_OK) {
        // Tokens are as good as a password: every address that sees them follows the same rule. The page in the browser gets the real password, so it too
        const char *urls[] = {o.token, f->way == WAY_CODE ? o.device : o.authorize, o.signup};
        for (int i = 0; i < COUNT(urls) && !*ask; i++) if (urls[i] && !jmap_url_trusted(&trust, urls[i], ask)) snprintf(err, sizeof err, tr("You would sign in at %.150s, which does not belong to your address."), ask);
        if (*ask) n = NET_REFUSED;
        for (int i = 0; i < COUNT(urls) && n == NET_OK; i++) if (urls[i] && !jmap_url_allowed(urls[i])) { n = NET_REFUSED; snprintf(err, sizeof err, "%s", tr("The server wants the sign-in without encryption. That was refused.")); }
        char *client = n == NET_OK ? client_id(f->http, &o) : NULL;
        if (n == NET_OK) n = f->way == WAY_CODE ? by_code(f, &o, client, &g, err) : by_browser(f, &o, client, &g, err);
        if (n == NET_OK) {
            char *final = NULL, *auth = jmap_auth_header("", g.access, true);
            say(f, 3, tr("Reading your mailboxes"));
            n = jmap_session_fetch(f->http, url, auth, &trust, &s, &final, ask, err);
            if (n == NET_OK) {
                t = jmap_told_new(f->st, 3, tr("Connected"));
                t->ok = true;
                snprintf(t->url, sizeof t->url, "%s", final);
                t->email = xstrdup(f->email);
                jmap_session_hosts(s, &t->hosts);
                jmap_url_host(o.token, &t->hosts);
                g.endpoint = copy(o.token);
                g.client = copy(client);
                t->grant = g;
                g = (Grant){0};
            }
            wipe(auth, strlen(auth));
            free(auth);
            free(final);
        }
        free(client);
    }
    if (!t) {
        t = jmap_told_new(f->st, 1, err);
        memcpy(t->ask, ask, sizeof ask);
    }
    t->done = true;
    jmap_told_send(t); // the last word: f->st is no longer ours
    jmap_session_drop(s);
    jmap_grant_free(&g);
    offer_free(&o);
    jmap_strs_free(&hosts);
    free(url);
    free(login);
    atomic_store(&f->done, true);
    return NULL;
}
static void flow_end(Flow *f) {
    while (!atomic_load(&f->done)) { atomic_store(&f->stop, true); http_abort(f->http); usleep(5000); }
    pthread_join(f->thread, NULL);
    http_free(f->http);
    jmap_strs_free(&f->hosts);
    free(f->email);
    free(f->server);
    free(f);
}
static void sweep(void) {
    for (int i = flows.n; i-- > 0;) if (atomic_load(&flows.v[i]->done)) { flow_end(flows.v[i]); vec_del(&flows, i); }
}
void jmap_flow_start(const char *email, const char *server, int way, const Strs *hosts, SetupState *st) {
    sweep();
    Flow *f = xcalloc(1, sizeof *f);
    f->http = http_new();
    f->email = xstrdup(email);
    f->server = copy(server);
    for (int i = 0; i < hosts->n; i++) jmap_strs_add(&f->hosts, hosts->v[i]);
    f->way = way;
    f->st = st;
    *st = (SetupState){0};
    snprintf(st->text, sizeof st->text, "%s", tr("Looking for your mail server"));
    if (pthread_create(&f->thread, NULL, flow_main, f)) {
        http_free(f->http);
        jmap_strs_free(&f->hosts);
        free(f->email); free(f->server); free(f);
        st->done = true;
        snprintf(st->text, sizeof st->text, "%s", tr("The computer is short of memory. Close some programs and try again."));
        return;
    }
    vec_push(&flows, f);
}
void jmap_flow_stop(const SetupState *st) { // it still says done, soon
    for (int i = 0; i < flows.n; i++) if (flows.v[i]->st == st && !atomic_load(&flows.v[i]->done)) { atomic_store(&flows.v[i]->stop, true); http_abort(flows.v[i]->http); }
}
void jmap_flows_end(void) {
    for (int i = 0; i < flows.n; i++) atomic_store(&flows.v[i]->stop, true);
    for (int i = 0; i < flows.n; i++) flow_end(flows.v[i]);
    vec_free(&flows);
}
