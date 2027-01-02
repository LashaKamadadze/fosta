// RFC 8620: finding the server, the session, and requests with many calls.
#include "mail/jmap.h"
#include "crypto/crypto.h"
#include <math.h>

bool jmap_is_passing(const char *type) { // an error that may be gone in a minute
    return str_eq(type, "serverFail") || str_eq(type, "serverUnavailable") || str_eq(type, "serverPartialFail") || str_eq(type, "rateLimit") || str_eq(type, "stateMismatch");
}
static const char *const URN[CAP_COUNT] = {
    "urn:ietf:params:jmap:core", "urn:ietf:params:jmap:mail", "urn:ietf:params:jmap:submission", "urn:ietf:params:jmap:vacationresponse",
    "urn:ietf:params:jmap:sieve", "urn:ietf:params:jmap:quota", "urn:ietf:params:jmap:calendars", "urn:ietf:params:jmap:contacts",
    "urn:ietf:params:jmap:principals", "urn:ietf:params:jmap:principals:availability"};

__attribute__((weak)) const char *tr(const char *english) { return english; } // where the interface is not there: in tests

// ── Addresses ───────────────────────────────────────────────────
bool jmap_loopback(const char *host) {
    int a, b, c, d, n = 0;
    if (str_ieq(host, "localhost") || str_eq(host, "::1")) return true;
    return sscanf(host, "%3d.%3d.%3d.%3d%n", &a, &b, &c, &d, &n) == 4 && !host[n] && a == 127;
}
bool jmap_url_allowed(const char *url) {
    Url u;
    if (!url || !url_parse(url, &u)) return false;
    bool ok = str_ieq(u.scheme, "https") || (str_ieq(u.scheme, "http") && jmap_loopback(u.host));
    url_free(&u);
    return ok;
}
static char *host_of(const char *url) { // of a template too: { } are no part of an address
    size_t n = strcspn(url, "{");
    const char *at = strstr(url, "://");
    if (url[n] && (!at || at + 3 > url + n || !memchr(at + 3, '/', (size_t)(url + n - at - 3)))) return NULL; // "https://good.org{x}.evil.net/"
    char *plain = xstrndup(url, n), *host = NULL;
    Url u;
    if (url_parse(plain, &u)) { host = xstrdup(u.host); url_free(&u); }
    free(plain);
    return host;
}
// May this host be given the password? DNS answers are signed by nobody and a
// redirect can lead anywhere, so: only the domain of the address and what is below
// it (while setting up), and hosts the person has named or accepted.
bool jmap_host_ok(const Trust *t, const char *host) {
    if (!host || !*host) return false;
    size_t hn = strlen(host), dn = t->domain ? strlen(t->domain) : 0;
    if (dn && str_ieq(host, t->domain)) return true;
    if (dn && hn > dn && host[hn - dn - 1] == '.' && str_ieq(host + hn - dn, t->domain)) return true;
    for (int i = 0; t->hosts && i < t->hosts->n; i++)
        if (str_ieq(t->hosts->v[i], host) || (jmap_loopback(host) && jmap_loopback(t->hosts->v[i]))) return true;
    return false;
}
bool jmap_url_trusted(const Trust *t, const char *url, char ask[256]) { // else ask is the host to ask the person about
    char *host = url ? host_of(url) : NULL;
    bool ok = !url || jmap_host_ok(t, host);
    if (!ok) snprintf(ask, 256, "%.250s", host ? host : "");
    free(host);
    return ok;
}
void jmap_url_host(const char *url, Strs *out) {
    char *host = url ? host_of(url) : NULL;
    bool there = !host;
    for (int k = 0; k < out->n; k++) there |= str_ieq(out->v[k], host);
    if (!there) jmap_strs_add(out, host);
    free(host);
}
// A session names its own addresses. Behind a proxy a server often gets them
// wrong (http, localhost); then they mean the server we are talking to.
char *jmap_own_url(const char *session_url, const char *given) {
    if (!given || !*given) return NULL;
    Buf full = {0};
    Url here, there;
    url_join(session_url, given, &full);
    if (!full.p || !url_parse(session_url, &here)) { buf_free(&full); return NULL; }
    // Templates hold { }, which are no part of an address: parse what stands before them
    char *plain = xstrndup(full.p, strcspn(full.p, "{"));
    if (!url_parse(plain, &there)) { free(plain); url_free(&here); buf_free(&full); return NULL; }
    bool wrong = !jmap_url_allowed(plain) || (jmap_loopback(there.host) && !jmap_loopback(here.host));
    if (wrong) {
        const char *path = strstr(full.p, "://");
        path = path ? strchr(path + 3, '/') : NULL;
        Buf fixed = {0};
        bool v6 = strchr(here.host, ':');
        buf_fmt(&fixed, "%s://%s%s%s:%d%s", here.scheme, v6 ? "[" : "", here.host, v6 ? "]" : "", here.port, path ? path : "/");
        buf_free(&full);
        full = fixed;
    }
    free(plain);
    url_free(&here);
    url_free(&there);
    return full.p;
}

// ── The session ─────────────────────────────────────────────────
Session *jmap_session_ref(Session *s) { if (s) atomic_fetch_add(&s->refs, 1); return s; }
void jmap_session_drop(Session *s) {
    if (!s || atomic_fetch_sub(&s->refs, 1) > 1) return;
    if (s->auth) wipe(s->auth, strlen(s->auth));
    free(s->auth); free(s->me); free(s->url); free(s->api); free(s->download); free(s->upload); free(s->events); free(s->state);
    for (int i = 0; i < CAP_COUNT; i++) free(s->account[i]);
    for (int i = 0; i < s->all.n; i++) { free(s->all.v[i].jid); free(s->all.v[i].name); principal_drop(s->all.v[i].person); }
    vec_free(&s->all);
    free(s);
}
static char *copy(const char *s) { return s ? xstrdup(s) : NULL; }
Session *jmap_session_again(const Session *old, const char *auth) {
    Session *s = xmalloc(sizeof *s);
    *s = *old;
    atomic_init(&s->refs, 1);
    s->url = copy(old->url); s->api = copy(old->api); s->download = copy(old->download); s->upload = copy(old->upload);
    s->events = copy(old->events); s->state = copy(old->state); s->me = copy(old->me);
    s->auth = xstrdup(auth);
    for (int i = 0; i < CAP_COUNT; i++) s->account[i] = copy(old->account[i]);
    memset(&s->all, 0, sizeof s->all);
    for (int i = 0; i < old->all.n; i++) {
        const Shared *x = &old->all.v[i];
        vec_push(&s->all, ((Shared){copy(x->jid), copy(x->name), principal_hold(x->person), x->caps, x->readonly, x->ours}));
    }
    return s;
}
bool jmap_session_for(Session *s, const char *jid) {
    const Shared *x = NULL;
    for (int i = 0; i < s->all.n; i++) if (str_eq(s->all.v[i].jid, jid)) x = &s->all.v[i];
    if (!x) return false;
    // Of somebody else's account: what can be shared. Not their rules, their holidays, their name on letters. Who else there is on the server we go on asking for ourselves
    const u32 shareable = 1u << CAP_CORE | 1u << CAP_MAIL | 1u << CAP_CALENDAR | 1u << CAP_CONTACTS;
    for (int i = 0; i < CAP_COUNT; i++) {
        if (i == CAP_PRINCIPALS) continue;
        free(s->account[i]);
        s->account[i] = x->caps & shareable & 1u << i ? xstrdup(jid) : NULL;
    }
    s->max_delay = 0;
    s->apart = false;
    s->max_requests = s->max_uploads = 1; // the limits count for the person, and their own mail comes first
    return true;
}
static int limit(const Json *o, const char *key, int fallback, int most) { return (int)CLAMP(json_int(o, key, fallback), 1, most); }
static const char *no_rights(void) { return tr("The server knows you, but this sign-in gives Fosta no right to read your mail. Sign in again, and allow it. If it stays like this, ask whoever runs the server."); }
static bool is_session(const Json *j) { // also one for nobody: some servers show it to strangers, without accounts
    const Json *caps = json_get(j, "capabilities"), *accounts = json_get(j, "accounts");
    return json_str(j, "apiUrl") && caps && caps->type == J_OBJ && accounts && accounts->type == J_OBJ; // to a token without rights Stalwart 1 shows one without any capability, not even "core"
}
static Session *session_read(const char *url, const Json *j) {
    const Json *caps = json_get(j, "capabilities"), *core = json_get(caps, URN[CAP_CORE]), *primary = json_get(j, "primaryAccounts"), *accounts = json_get(j, "accounts");
    if (!core || !json_str(j, "apiUrl") || !accounts) return NULL;
    Session *s = xcalloc(1, sizeof *s);
    atomic_init(&s->refs, 1);
    s->url = xstrdup(url);
    s->api = jmap_own_url(url, json_str(j, "apiUrl"));
    s->download = jmap_own_url(url, json_str(j, "downloadUrl"));
    s->upload = jmap_own_url(url, json_str(j, "uploadUrl"));
    s->events = jmap_own_url(url, json_str(j, "eventSourceUrl"));
    s->state = xstrdup(json_str(j, "state"));
    s->max_calls = limit(core, "maxCallsInRequest", 16, 64);
    s->max_get = limit(core, "maxObjectsInGet", 500, 500);
    s->max_set = limit(core, "maxObjectsInSet", 500, 500);
    s->max_requests = limit(core, "maxConcurrentRequests", 4, 100);
    s->max_uploads = limit(core, "maxConcurrentUpload", 4, 100);
    s->max_upload = MAX(json_int(core, "maxSizeUpload", 50000000), 1);
    s->max_request = MAX(json_int(core, "maxSizeRequest", 10000000), 1000);
    for (int i = 0; i < CAP_COUNT; i++) {
        const char *id = json_str(primary, URN[i]);
        for (const Json *a = accounts->type == J_OBJ ? accounts->child : NULL; a && !id; a = a->next)
            if (json_get(json_get(a, "accountCapabilities"), URN[i]) && json_bool(a, "isPersonal", true)) id = a->key;
        if (id && (json_get(caps, URN[i]) || i == CAP_CORE)) s->account[i] = xstrdup(id);
    }
    if (s->account[CAP_MAIL] && s->account[CAP_SUBMIT] && !str_eq(s->account[CAP_MAIL], s->account[CAP_SUBMIT])) {
        const Json *mail = json_get(json_get(accounts, s->account[CAP_MAIL]), "accountCapabilities");
        free(s->account[CAP_SUBMIT]);
        s->apart = !json_get(mail, URN[CAP_SUBMIT]);
        s->account[CAP_SUBMIT] = s->apart ? NULL : xstrdup(s->account[CAP_MAIL]);
    }
    for (const Json *a = accounts->type == J_OBJ ? accounts->child : NULL; a; a = a->next) {
        Shared x = {.readonly = json_bool(a, "isReadOnly", false), .ours = json_bool(a, "isPersonal", true)};
        x.caps = 1u << CAP_CORE;
        for (int i = 0; i < CAP_COUNT; i++) {
            if (json_get(json_get(a, "accountCapabilities"), URN[i])) x.caps |= 1u << i;
            x.ours |= s->account[i] && i != CAP_CORE && str_eq(s->account[i], a->key);
        }
        x.jid = xstrdup(a->key);
        x.name = str_line(xstrdup(json_str(a, "name") && *json_str(a, "name") ? json_str(a, "name") : a->key));
        vec_push(&s->all, x);
    }
    for (const Json *a = accounts->type == J_OBJ ? accounts->child : NULL; a && !s->me; a = a->next) {
        const char *me = json_str(json_get(json_get(a, "accountCapabilities"), URN[CAP_PRINCIPALS]), "currentUserPrincipalId");
        if (me) s->me = xstrdup(me);
    }
    // Whose each of the others is, as the server names people: it says so (RFC 9670, 1.5.2), or, as Stalwart 0.15, gives both the same name
    const bool alike = s->me && s->account[CAP_MAIL] && str_eq(s->me, s->account[CAP_MAIL]);
    for (int i = 0; i < s->all.n; i++) {
        const Json *of = json_get(accounts, s->all.v[i].jid);
        const bool owner = json_get(json_get(of, "accountCapabilities"), "urn:ietf:params:jmap:principals:owner");
        if (owner || alike) s->all.v[i].person = principal_read(of, owner ? LEARNED_OWNER : LEARNED_ACCOUNT);
    }
    if (!s->me && s->account[CAP_MAIL]) s->me = xstrdup(s->account[CAP_MAIL]); // where it does not say so, both have the same name (Stalwart)
    s->max_files = MAX(json_int(json_get(json_get(json_get(accounts, s->account[CAP_MAIL] ? s->account[CAP_MAIL] : ""), "accountCapabilities"), URN[CAP_MAIL]), "maxSizeAttachmentsPerEmail", 0), 0);
    const Json *sub = json_get(json_get(json_get(accounts, s->account[CAP_SUBMIT] ? s->account[CAP_SUBMIT] : ""), "accountCapabilities"), URN[CAP_SUBMIT]);
    // Cyrus 3.12 writes it small, and that is as well: it deletes its note as soon as a letter has gone, so nobody could say of one in Scheduled whether it went or was called off. Letters for later wait here then (1121)
    if (json_get(json_get(sub, "submissionExtensions"), "FUTURERELEASE")) s->max_delay = MAX(json_int(sub, "maxDelayedSend", 0), 0);
    const Json *rules = json_get(json_get(json_get(accounts, s->account[CAP_SIEVE] ? s->account[CAP_SIEVE] : ""), "accountCapabilities"), URN[CAP_SIEVE]), *knows = json_get(rules, "sieveExtensions");
    for (const Json *x = knows && knows->type == J_ARR ? knows->child : NULL; x; x = x->next) s->sieve_ids |= x->type == J_STR && str_eq(x->str, "mailboxid");
    if (!s->api || !s->account[CAP_MAIL]) { jmap_session_drop(s); return NULL; }
    return s;
}
CLEAN(char *, jmap_auth_header, BELOW_4K, (const char *user, const char *secret, bool token), (user, secret, token)) {
    // Room for all of it at once: a buffer that grows leaves copies of the password behind
    size_t n = strlen(user) + strlen(secret) + 2;
    Buf b = {.p = xmalloc(n * 2 + 64), .cap = n * 2 + 64}, pair = {.p = xmalloc(n), .cap = n};
    if (token) { buf_str(&b, "Authorization: Bearer "); buf_str(&b, secret); }
    else {
        buf_str(&pair, user);
        buf_ch(&pair, ':');
        buf_str(&pair, secret);
        buf_str(&b, "Authorization: Basic ");
        base64_encode(pair.p, pair.n, false, &b);
    }
    wipe(pair.p, pair.cap);
    buf_free(&pair);
    return b.p;
}
const char *jmap_clip(char *out, size_t size, const char *s) {
    if (!s) return NULL;
    size_t n = strnlen(s, size - 1);
    while (n && ((u8)s[n] & 0xC0) == 0x80) n--;
    memcpy(out, s, n);
    out[n] = 0;
    return out;
}
const char *jmap_clip_said(char *out, size_t size, const char *s) {
    if (!s || strlen(s) < size) return jmap_clip(out, size, s);
    jmap_clip(out, size - strlen("…"), s);
    size_t word = 0, end = 0;
    for (size_t i = 1; out[i]; i++) if (out[i] == ' ') { word = i; if (strchr(".!?", out[i - 1])) end = i; }
    if (end > size / 3) out[end] = 0;
    else memcpy(out + (word ? word : strlen(out)), "…", sizeof "…");
    return out;
}
// An answer with an error: was nothing done for certain? A server that refuses it in the words of JMAP (RFC 8620, 3.6.1) says so, and so does a 4xx. Any other may come from a gateway in
// between, which has lost the answer of the real one: that says nothing, like an answer that never came
static bool turned_away(const HttpRes *r) {
    if (r->status >= 400 && r->status < 500 && r->status != 408) return true;
    Arena a = {0};
    const Json *j = r->status >= 400 && r->body.n ? json_parse(&a, r->body.p, r->body.n) : NULL;
    static const char *const NOT_BEGUN[] = {"unknownCapability", "notJSON", "notRequest", "limit"}; // these it says before it does anything. An error like serverFail is none of them
    const char *type = j && j->type == J_OBJ ? json_str(j, "type") : NULL;
    bool is = false;
    for (int i = 0; type && str_starts(type, "urn:ietf:params:jmap:error:") && i < COUNT(NOT_BEGUN); i++) is |= str_eq(type + 27, NOT_BEGUN[i]);
    arena_free(&a);
    return is;
}
Net jmap_http_result(const HttpRes *r, bool answered, double *wait, char err[ERR_TEXT]) {
    if (wait) *wait = 0;
    if (!answered) { snprintf(err, ERR_TEXT, "%s", *r->err ? r->err : tr("The server did not answer.")); return NET_OFFLINE; }
    if (r->status >= 200 && r->status < 300) return NET_OK;
    const char *after = http_header(r, "Retry-After");
    if (wait && after) *wait = CLAMP(atof(after), 0, 3600);
    // RFC 7807: the server may say more about it
    Arena a = {0};
    const Json *j = r->body.n ? json_parse(&a, r->body.p, r->body.n) : NULL;
    const char *detail = CLIP(json_str(j, "detail"), 150), *type = json_str(j, "type");
    Net n = NET_REFUSED;
    log_msg("jmap: status %d %.300s", r->status, detail ? detail : "");
    if (r->status == 401) { n = NET_AUTH; snprintf(err, ERR_TEXT, "%s", tr("The server does not accept this name and password.")); }
    else if (r->status == 403) { n = NET_AUTH; snprintf(err, ERR_TEXT, detail ? tr("The server refuses access to this account: %.150s") : tr("The server refuses access to this account."), detail); }
    else if (r->status == 429 || r->status == 503 || str_ends(type ? type : "", "error:limit")) {
        n = NET_LATER;
        snprintf(err, ERR_TEXT, detail ? tr("The server is busy: %.150s") : tr("The server is busy. Fosta tries again soon."), detail);
    } else if (r->status >= 500 || r->status == 408) { n = NET_LATER; snprintf(err, ERR_TEXT, "%s", tr("The server has a problem. Fosta tries again soon.")); }
    else snprintf(err, ERR_TEXT, detail ? tr("The server refused this: %.200s") : tr("The server refused this. The log has the details."), detail);
    arena_free(&a);
    return n;
}
// Redirects are followed here, not in the HTTP client: a well-known address often
// leads to another host. With auth every host on the way has to be a trusted one,
// and the addresses the session names as well: they all get the password. Without
// it this only looks who is there: NET_AUTH then means 401, and nothing else.
static Net session_fetch(HttpClient *h, const char *url, const char *auth, const Trust *t, double timeout, Session **out, char **final, char ask[256], bool *no_names, bool *no_such, char err[ERR_TEXT]) {
    char *at = xstrdup(url);
    Net n = NET_REFUSED;
    *out = NULL;
    *ask = 0;
    for (int hop = 0; ; hop++) {
        if (!jmap_url_allowed(at)) { snprintf(err, ERR_TEXT, tr("%.150s is not encrypted. Mail is only read over https."), at); break; }
        if (auth && !jmap_url_trusted(t, at, ask)) break;
        HttpRes r;
        const char *headers[] = {"Accept: application/json", auth, NULL};
        bool ok = http_do(h, &(HttpReq){.method = "GET", .url = at, .headers = headers, .timeout = timeout, .max_size = 4 << 20}, &r);
        const char *to = ok && r.status >= 301 && r.status <= 308 && r.status != 304 ? http_header(&r, "Location") : NULL;
        if (to && hop < 6) {
            Buf next = {0};
            url_join(at, to, &next);
            free(at);
            at = next.p ? next.p : xstrdup("");
            http_res_free(&r);
            continue;
        }
        n = jmap_http_result(&r, ok, NULL, err);
        if (!auth && n == NET_AUTH && r.status != 401) n = NET_REFUSED; // 403 is what any web server says to an address it does not know
        if (n == NET_REFUSED && r.status >= 400 && r.status < 500) snprintf(err, ERR_TEXT, tr("%.120s answers, but it is not a mail server that Fosta can use. It needs one that speaks JMAP."), at);
        if (no_names) *no_names = r.no_names, *no_such = r.no_such;
        if (n == NET_OK) {
            Arena a = {0};
            const Json *j = json_parse(&a, r.body.p, r.body.n);
            bool jmap = is_session(j);
            Session *s = auth ? session_read(at, j) : NULL;
            arena_free(&a);
            if (s) s->auth = xstrdup(auth);
            if (!auth && jmap) {} // that is all a knock is to find out
            else if (!s && jmap && str_starts(auth, "Authorization: Bearer ")) { n = NET_REFUSED; snprintf(err, ERR_TEXT, "%s", no_rights()); }
            else if (!s && jmap) { n = NET_REFUSED; snprintf(err, ERR_TEXT, tr("%.120s lets us in, but shows no mail account."), at); }
            else if (!s) { n = NET_REFUSED; snprintf(err, ERR_TEXT, tr("%.120s answers, but it is not a mail server that Fosta can use. It needs one that speaks JMAP."), at); }
            else if (!(jmap_url_trusted(t, s->api, ask) && jmap_url_trusted(t, s->download, ask) && jmap_url_trusted(t, s->upload, ask) && jmap_url_trusted(t, s->events, ask))) {
                jmap_session_drop(s);
                n = NET_REFUSED;
            } else *out = s;
        }
        http_res_free(&r);
        break;
    }
    if (*ask) { n = NET_REFUSED; snprintf(err, ERR_TEXT, tr("The mail server wants to continue at %.150s, which nobody has agreed to. The password was not sent there."), ask); }
    if (final) *final = at; else free(at);
    return n;
}
Net jmap_session_fetch(HttpClient *h, const char *url, const char *auth, const Trust *t, Session **out, char **final, char ask[256], char err[ERR_TEXT]) { return session_fetch(h, url, auth, t, 20, out, final, ask, NULL, NULL, err); }
void jmap_session_hosts(const Session *s, Strs *out) { // all it speaks to
    const char *urls[] = {s->url, s->api, s->download, s->upload, s->events};
    for (int i = 0; i < COUNT(urls); i++) jmap_url_host(urls[i], out);
}
// With one name and then, if the server does not know it, with what stands before the @
static Net sign_in(HttpClient *h, const char *url, const Login *l, const Trust *t, Session **out, char **final, char **login, char ask[256], char err[ERR_TEXT]) {
    const char *at = strrchr(l->email ? l->email : "", '@');
    char *names[2] = {xstrdup(l->user && *l->user ? l->user : l->email), NULL};
    if (at && !l->token && str_eq(names[0], l->email)) names[1] = xstrndup(l->email, (size_t)(at - l->email));
    Net n = NET_REFUSED;
    for (int k = 0; k < 2 && names[k]; k++) {
        char *auth = jmap_auth_header(names[k], l->secret ? l->secret : "", l->token);
        n = jmap_session_fetch(h, url, auth, t, out, final, ask, err);
        wipe(auth, strlen(auth));
        free(auth);
        if (n == NET_OK) *login = xstrdup(names[k]);
        else { free(*final); *final = NULL; }
        if (n != NET_AUTH) break;
    }
    free(names[0]); free(names[1]);
    return n;
}
static void known_paths(const char *base, Strs *out) { // where a JMAP server may be on this host
    Buf b = {0};
    size_t host = strcspn(strstr(base, "://") + 3, "/") + (size_t)(strstr(base, "://") + 3 - base);
    if (base[host] && base[host + 1]) jmap_strs_add(out, base);
    buf_add(&b, base, host);
    buf_str(&b, "/.well-known/jmap");
    jmap_strs_add(out, b.p);
    b.n = host;
    buf_str(&b, "/jmap/session");
    jmap_strs_add(out, b.p);
    buf_free(&b);
}

// Is there a mail server at this address? Each on a thread of its own, without a password
typedef struct { pthread_t thread; bool started; atomic_bool done; HttpClient *http; const char *url; double timeout; Net n; char *to; bool no_names, no_such; char ask[256], why[ERR_TEXT]; } Knock;
static void *knock_run(void *user) {
    Knock *k = user;
    Session *none = NULL;
    k->n = session_fetch(k->http, k->url, NULL, NULL, k->timeout, &none, &k->to, k->ask, &k->no_names, &k->no_such, k->why);
    jmap_session_drop(none);
    atomic_store(&k->done, true);
    return NULL;
}
static Knock *knock_start(char *const *urls, int n, double timeout) {
    Knock *k = xcalloc((size_t)n, sizeof *k);
    for (int i = 0; i < n; i++) {
        k[i].url = urls[i];
        k[i].timeout = timeout;
        k[i].http = http_new();
        k[i].started = !pthread_create(&k[i].thread, NULL, knock_run, &k[i]);
        if (!k[i].started) knock_run(&k[i]);
    }
    return k;
}
static void knock_wait(Knock *k, HttpClient *h) { // h: whoever stops the search stops this one
    while (!atomic_load(&k->done)) {
        nanosleep(&(struct timespec){0, 3000000}, NULL);
        if (h && http_stopped(h)) { snprintf(k->why, sizeof k->why, "%s", tr("Cancelled.")); http_abort(k->http); }
    }
}
static void knock_end(Knock *k, int n) {
    for (int i = 0; i < n; i++) while (k[i].started && !atomic_load(&k[i].done)) { http_abort(k[i].http); nanosleep(&(struct timespec){0, 3000000}, NULL); }
    for (int i = 0; i < n; i++) { if (k[i].started) pthread_join(k[i].thread, NULL); http_free(k[i].http); free(k[i].to); }
    free(k);
}
// ── Finding the server ──────────────────────────────────────────
// Nobody gets the password for being guessed or named by DNS: every candidate is
// asked without it first, and only one that then turns out to be trusted gets it.
Net jmap_discover(HttpClient *h, const Login *l, void (*step)(int, const char *, void *), void *user, Session **out, char **url, char **login, char err[ERR_TEXT]) {
    Strs tries = {0}, hosts = {0};
    Buf b = {0};
    const char *at = strrchr(l->email ? l->email : "", '@'), *domain = at && at[1] ? at + 1 : NULL, *given = l->server && *l->server ? l->server : NULL;
    int nameless = 0, unknown = 0; // so many could not be looked up or reached for want of a network; for so many a name service, maybe a cache, knew no name
    int sure = 0; // so many of them were named to us; the rest are guesses
    char text[ERR_TEXT], stranger[256] = "", stranger_url[256] = "", first[ERR_TEXT] = "";
    Buf whole = {0};
    buf_fmt(&whole, "https://%s", domain ? domain : "");
    char *ascii = host_of(whole.p); // DNS and addresses write "ფოსტა.გე" as "xn--…", and so must we to know it again
    if (ascii) domain = ascii;
    buf_free(&whole);
    for (int i = 0; l->hosts && i < l->hosts->n; i++) jmap_strs_add(&hosts, l->hosts->v[i]);
    *out = NULL;
    step(0, tr("Looking for your mail server"), user);
    if (given) {
        while (*given == ' ') given++;
        buf_fmt(&b, "%s%s", strstr(given, "://") ? "" : "https://", given);
        while (b.n && (b.p[b.n - 1] == ' ' || b.p[b.n - 1] == '/')) b.p[--b.n] = 0;
        char *host = host_of(b.p);
        if (host) { jmap_strs_add(&hosts, host); known_paths(b.p, &tries); } // typed by the person: that is a yes
        free(host);
        sure = tries.n;
    } else if (domain) {
        Srv srv[4];
        char name[300];
        snprintf(name, sizeof name, "_jmap._tcp.%.250s", domain);
        int n = dns_srv(h, name, srv, COUNT(srv));
        for (int i = 0; i < n; i++) {
            if (!*srv[i].target || str_eq(srv[i].target, ".")) continue;
            b.n = 0;
            buf_fmt(&b, "https://%s:%d/.well-known/jmap", srv[i].target, srv[i].port);
            jmap_strs_add(&tries, b.p);
        }
        sure = tries.n;
        static const char *const HOSTS[] = {"", "mail.", "jmap."};
        for (int i = 0; i < COUNT(HOSTS); i++) {
            b.n = 0;
            buf_fmt(&b, "https://%s%s/.well-known/jmap", HOSTS[i], domain);
            jmap_strs_add(&tries, b.p);
        }
    }
    const Trust trust = {domain, &hosts};
    Net best = NET_REFUSED;
    Knock *knocks = NULL;
    snprintf(err, ERR_TEXT, "%s", domain || given ? tr("No server was found.") : tr("Enter your whole address, like name@example.org."));
    for (int i = 0; i < tries.n && best == NET_REFUSED; i++) {
        Session *open = NULL;
        char *to = NULL, *host, why[ERR_TEXT] = "", ask[256] = "";
        host = host_of(tries.v[i]);
        snprintf(text, sizeof text, tr("Connecting to %.200s"), host ? host : "");
        free(host);
        step(1, text, user);
        bool no_names = false, no_such = false;
        Net n;
        if (i < sure || tries.n - sure < 2) n = session_fetch(h, tries.v[i], NULL, NULL, 20, &open, &to, ask, &no_names, &no_such, why);
        else { // guesses: all at once, and looked at in their order. One that never answers costs its time only once
            if (!knocks) knocks = knock_start(tries.v + sure, tries.n - sure, *stranger ? 5 : 15);
            Knock *k = &knocks[i - sure];
            knock_wait(k, h);
            n = k->n; no_names = k->no_names; no_such = k->no_such;
            to = k->to; k->to = NULL;
            memcpy(ask, k->ask, sizeof ask); memcpy(why, k->why, sizeof why);
        }
        if (no_names && !nameless++ && !given && !sure) *first = 0; // this is what it is about, not a name that nobody has
        unknown += no_such;
        jmap_session_drop(open);
        if (n != NET_AUTH && n != NET_OK) {
            if (!*first && (i < sure || !sure)) memcpy(first, why, sizeof first);
            free(to);
            continue;
        }
        if (jmap_url_trusted(&trust, to, ask) && !l->secret) { // only to find it
            best = NET_OK;
            *url = xstrdup(to);
        } else if (!*ask) {
            step(2, tr("Signing in"), user);
            n = sign_in(h, to, l, &trust, out, url, login, ask, why);
            if (n == NET_OK || n == NET_AUTH) { best = n; snprintf(err, ERR_TEXT, "%s", why); } // the right server either way
            else if (!*first && !*ask) memcpy(first, why, sizeof first);
        }
        if (*ask && !*stranger) { memcpy(stranger, ask, 256); snprintf(stranger_url, 256, "%.250s", to); }
        free(to);
    }
    if (knocks) knock_end(knocks, tries.n - sure);
    if (l->ask) *l->ask = 0;
    if (best == NET_AUTH) snprintf(err, ERR_TEXT, "%s", l->token ? tr("The server does not know this token. Check it, or make a new one.") : tr("The server does not know this name and password. Check them. Some servers want an app password here."));
    else if (best != NET_OK && *stranger) {
        if (l->ask) memcpy(l->ask, stranger, 256);
        snprintf(err, ERR_TEXT, tr("Your mail seems to be at %.90s, not at %.60s. It would get your password. If you know it, enter it as the server."), stranger, domain ? domain : "?");
    } else if (best != NET_OK && *first && (given || sure || (nameless && nameless + unknown == tries.n))) snprintf(err, ERR_TEXT, "%s", first);
    else if (best != NET_OK && domain && !given)
        snprintf(err, ERR_TEXT, tr("No mail server for %.120s was found that Fosta can use. It needs one that speaks JMAP; IMAP alone is not enough. If you know its address, enter it."), domain);
    free(ascii);
    jmap_strs_free(&tries);
    jmap_strs_free(&hosts);
    buf_free(&b);
    return best;
}
// An account that is set up speaks to its own hosts and to no others, whatever DNS or the server say
Net jmap_connect(HttpClient *h, const char *url, const Login *l, Session **out, char **final, char **login, char err[ERR_TEXT]) {
    const Trust trust = {NULL, l->hosts};
    Strs tries = {0};
    char ask[256] = "";
    Net n = NET_REFUSED;
    *out = NULL;
    if (!strstr(url, "://")) { snprintf(err, ERR_TEXT, "%s", tr("The server of this account is not known. Set the account up again.")); return n; }
    known_paths(url, &tries);
    for (int i = 0; i < tries.n && n == NET_REFUSED && !*ask; i++) {
        char why[ERR_TEXT] = ""; // stays empty when all goes well
        n = sign_in(h, tries.v[i], l, &trust, out, final, login, ask, why);
        if (!i || n != NET_REFUSED) snprintf(err, ERR_TEXT, "%s", why);
    }
    if (*ask) snprintf(err, ERR_TEXT, tr("The server of this account now leads to %.120s. Your password was not sent there. If that is right, set the account up again."), ask);
    jmap_strs_free(&tries);
    return n;
}

// ── Requests ────────────────────────────────────────────────────
void (jmap_req_start)(Req *q, const Session *s) {
    *q = (Req){.ses = s, .caps = 1u << CAP_CORE};
}
int (jmap_req_open)(Req *q, Cap cap, const char *method) {
    q->caps |= 1u << cap;
    if (cap == CAP_CALENDAR || cap == CAP_CONTACTS || cap == CAP_SUBMIT) q->caps |= 1u << CAP_MAIL;
    q->never |= str_ends(method, "/set") || str_ends(method, "/import") || str_ends(method, "/copy"); // see jmap_order_open
    jw_arr(&q->w);
    jw_str(&q->w, method);
    jw_obj(&q->w);
    jw_kstr(&q->w, "accountId", q->ses->account[cap]);
    return q->n++;
}
void (jmap_req_close)(Req *q) {
    char id[12];
    snprintf(id, sizeof id, "%d", q->n - 1);
    jw_end_obj(&q->w);
    jw_str(&q->w, id);
    jw_end_arr(&q->w);
}
int (jmap_req_get)(Req *q, Cap cap, const char *type, const char *const *ids, int n, const char *properties) {
    char method[64];
    snprintf(method, sizeof method, "%s/get", type);
    int c = jmap_req_open(q, cap, method);
    jw_key(&q->w, "ids");
    if (!ids && !n) jw_null(&q->w);
    else {
        jw_arr(&q->w);
        for (int i = 0; i < n; i++) jw_str(&q->w, ids[i]);
        jw_end_arr(&q->w);
    }
    if (properties) { jw_key(&q->w, "properties"); jw_raw(&q->w, properties); }
    jmap_req_close(q);
    return c;
}
void (jmap_req_ref)(Req *q, const char *key, int c, const char *method, const char *path) {
    char id[12];
    snprintf(id, sizeof id, "%d", c);
    jw_key(&q->w, key);
    jw_obj(&q->w);
    jw_kstr(&q->w, "resultOf", id); jw_kstr(&q->w, "name", method); jw_kstr(&q->w, "path", path);
    jw_end_obj(&q->w);
}
// ── Is this an answer? ──────────────────────────────────────────
// Asked here, once for every answer, and not wherever one is read: of the method and the account that were asked, of the right types, and it says of each thing that was to be
// done whether it was. Anything else counts as no answer, so nobody takes it for "done", or for "there is none" (RFC 8620, 5). A letter that Email/get says nothing about is
// for those who ask: some servers give fewer than were wanted (jmap_whole, jmap_said_gone)
static bool texts(const Json *v) { // a list of names
    if (!v || v->type != J_ARR) return false;
    for (const Json *x = v->child; x; x = x->next) if (x->type != J_STR || !*x->str) return false;
    return true;
}
static bool lists_it(const Json *v, const char *id) { for (const Json *x = v && v->type == J_ARR ? v->child : NULL; x; x = x->next) if (x->type == J_STR && str_eq(x->str, id)) return true; return false; }
static bool none_of(const Json *v) { return !v || v->type == J_NULL; }
static const Json *ids_asked(const Req *q, const Json *args) { // also those that an answer before this one has named. NULL: nobody knows which
    const Json *ids = json_get(args, "ids"), *ref = json_get(args, "#ids");
    if (ids && ids->type == J_ARR) return ids;
    const char *of = json_str(ref, "resultOf"), *path = json_str(ref, "path");
    if (!of || !path || *path != '/' || strchr(path + 1, '/')) return NULL;
    for (const Json *r = q->responses->child; r; r = r->next) {
        const Json *cid = json_at(r, 2), *v = cid && cid->type == J_STR && str_eq(cid->str, of) ? json_get(json_at(r, 1), path + 1) : NULL;
        if (texts(v)) return v;
    }
    return NULL;
}
static bool said_of_each(const Json *asked, const Json *got, const char *yes, const char *no, bool made, bool list) { // list: it is no map, but names (destroy)
    const Json *done = json_get(got, yes), *not = json_get(got, no);
    if (!none_of(not) && not->type != J_OBJ) return false;
    if (!none_of(done) && (list ? !texts(done) : done->type != J_OBJ)) return false;
    for (const Json *x = asked && asked->type == (list ? J_ARR : J_OBJ) ? asked->child : NULL; x; x = x->next) {
        const char *key = list ? x->type == J_STR ? x->str : NULL : x->key;
        if (!key) continue;
        const Json *bad = none_of(not) ? NULL : json_get(not, key), *is = list || none_of(done) ? NULL : json_get(done, key);
        if (bad && (list ? lists_it(done, key) : made ? !none_of(is) : is != NULL)) return false; // done, and not done
        if (bad ? !json_str(bad, "type") : list ? !lists_it(done, key) : made ? !json_str(is, "id") : !is || (is->type != J_NULL && is->type != J_OBJ)) return false;
    }
    return true;
}
static bool marks_named(const Json *args, const Json *x) { // of a letter: its marks and its mailboxes are what is sent and what is a draft is told by. None is {}, and not nothing
    static const char *const MAPS[] = {"keywords", "mailboxIds"};
    for (int i = 0; i < COUNT(MAPS); i++) {
        const Json *is = json_get(x, MAPS[i]);
        if (is ? is->type != J_OBJ : lists_it(json_get(args, "properties"), MAPS[i])) return false;
        for (const Json *v = is ? is->child : NULL; v; v = v->next) if (v->type != J_BOOL || !v->b) return false; // RFC 8621, 4.1.1: what it has not does not stand there
    }
    return true;
}
static bool jmap_answer_whole(const Req *q, const char *method, const Json *got, const Json *call) {
    const Json *was = json_at(call, 0), *args = json_at(call, 1);
    const char *slash = strrchr(method, '/'), *verb = slash ? slash + 1 : "", *account = json_str(got, "accountId");
    if (!got || got->type != J_OBJ) return false;
    if (json_get(got, "accountId") && !str_eq(account, json_str(args, "accountId"))) return false;
    const bool same = was && was->type == J_STR && str_eq(was->str, method); // else a second answer to it: onSuccessUpdateEmail
    if (str_eq(verb, "get")) {
        const Json *list = json_get(got, "list"), *none = json_get(got, "notFound"), *ids = same ? ids_asked(q, args) : NULL;
        if (!list || list->type != J_ARR || (!none_of(none) && !texts(none))) return false;
        Set asked = {0};
        for (const Json *x = ids ? ids->child : NULL; x; x = x->next) if (x->type == J_STR) jmap_set_add(&asked, x->str);
        bool all = true;
        for (const Json *x = list->child; x && all; x = x->next) all = x->type == J_OBJ && (!json_get(x, "id") || json_str(x, "id")) && (!ids || jmap_set_has(&asked, json_str(x, "id"))) && (!str_eq(method, "Email/get") || marks_named(args, x));
        jmap_set_free(&asked);
        return all;
    }
    if (str_eq(verb, "query")) return texts(json_get(got, "ids"));
    const Json *more = json_get(got, "hasMoreChanges");
    if (str_eq(verb, "changes")) return json_str(got, "newState") && more && more->type == J_BOOL && texts(json_get(got, "created")) && texts(json_get(got, "updated")) && texts(json_get(got, "destroyed"));
    if (str_eq(verb, "import")) return said_of_each(json_get(args, "emails"), got, "created", "notCreated", true, false);
    if (str_eq(verb, "set") || str_eq(verb, "copy"))
        return said_of_each(same ? json_get(args, "create") : NULL, got, "created", "notCreated", true, false) && said_of_each(same ? json_get(args, "update") : NULL, got, "updated", "notUpdated", false, false) &&
               said_of_each(same ? json_get(args, "destroy") : NULL, got, "destroyed", "notDestroyed", false, true);
    return true;
}
bool jmap_answer_good(const char *call, const char *answer) { // for tests: ["Email/get", {...}, "0"] and what came for it
    Arena a = {0};
    const Json *c = json_parse(&a, call, strlen(call)), *got = json_parse(&a, answer, strlen(answer));
    const bool good = c && got && jmap_answer_whole(&(Req){0}, json_at(c, 0)->str, got, c);
    arena_free(&a);
    return good;
}
static bool as_before(const Json *all, const Json *r, int *at) { // a second answer to one call, of the same method: which of them is so? What follows from a call has another name (onSuccessUpdateEmail)
    int i = 0;
    for (const Json *b = all->child; b != r; b = b->next, i++) {
        const Json *n = json_at(b, 0), *m = json_at(r, 0), *c = json_at(b, 2), *d = json_at(r, 2);
        if (!n || n->type != J_STR || !c || c->type != J_STR || !str_eq(n->str, m->str) || !str_eq(c->str, d->str)) continue;
        Buf x = {0}, y = {0};
        json_write(json_at(b, 1), &x), json_write(json_at(r, 1), &y);
        const bool same = str_eq(x.p, y.p);
        buf_free(&x), buf_free(&y);
        if (!same) { *at = i; return false; }
    }
    return true;
}
static void answers_weigh(Req *q) {
    Buf b = {0};
    buf_fmt(&b, "[%s]", q->w.b.p ? q->w.b.p : "");
    q->calls = json_parse(&q->arena, b.p, b.n);
    buf_free(&b);
    int i = 0;
    for (const Json *r = q->responses->child; r && i < 128; r = r->next, i++) {
        const Json *name = json_at(r, 0), *cid = json_at(r, 2);
        if (!name || name->type != J_STR || str_eq(name->str, "error") || !cid || cid->type != J_STR) continue;
        const int c = atoi(cid->str);
        int other = -1;
        if (!as_before(q->responses, r, &other)) q->bad[i / 64] |= 1ull << i % 64, q->bad[other / 64] |= 1ull << other % 64;
        if (c < 0 || c >= q->n || jmap_answer_whole(q, name->str, json_at(r, 1), json_at(q->calls, c))) continue;
        log_msg("jmap: the answer to %.60s is none", name->str);
        q->bad[i / 64] |= 1ull << i % 64;
    }
}
u64 jmap_answers_bad(const char *calls, int n, const char *responses) { // for tests: of a whole answer, which of the responses are none
    Req q = {.n = n};
    buf_str(&q.w.b, calls);
    q.responses = json_parse(&q.arena, responses, strlen(responses));
    if (q.responses) answers_weigh(&q);
    const u64 bad = q.bad[0];
    buf_free(&q.w.b), arena_free(&q.arena);
    return bad;
}
static const Json *find_response(const Req *q, int c, const char *method) {
    char id[12];
    snprintf(id, sizeof id, "%d", c);
    int i = 0;
    for (const Json *r = q->responses ? q->responses->child : NULL; r && i < 128; r = r->next, i++) {
        const Json *name = json_at(r, 0), *args = json_at(r, 1), *cid = json_at(r, 2);
        if (q->bad[i / 64] >> i % 64 & 1) continue;
        if (name && args && cid && cid->type == J_STR && str_eq(cid->str, id) && name->type == J_STR && str_eq(name->str, method)) return args;
    }
    return NULL;
}
const Json *(jmap_req_result)(const Req *q, int c, const char *method) { return find_response(q, c, method); }
const char *(jmap_req_error)(const Req *q, int c) {
    const Json *e = find_response(q, c, "error");
    return e ? json_str(e, "type") ? json_str(e, "type") : "serverFail" : NULL;
}
const char *(jmap_req_error_text)(const Req *q, int c) {
    const Json *e = find_response(q, c, "error");
    const char *d = json_str(e, "description");
    return d ? d : json_str(e, "type");
}
void (jmap_req_free)(Req *q) {
    buf_free(&q->w.b);
    arena_free(&q->arena);
}
static bool go_on(size_t done, size_t total, void *acc) { (void)done; (void)total; return !atomic_load(&((Acc *)acc)->stop); }
static const char *mail_unknown(Req *q) { // the method for mail that the server says it has never heard of
    for (const Json *x = q->responses->child; x; x = x->next) {
        const Json *name = json_at(x, 0), *id = json_at(x, 2);
        if (!name || name->type != J_STR || !str_eq(name->str, "error") || !str_eq(json_str(json_at(x, 1), "type"), "unknownMethod") || !id || id->type != J_STR) continue;
        const Json *was = json_at(json_at(q->calls, atoi(id->str)), 0);
        if (was && was->type == J_STR && (str_starts(was->str, "Email/") || str_starts(was->str, "Mailbox/"))) return was->str;
    }
    return NULL;
}
atomic_int jmap_answer_in = 60; // seconds
static Net leaves(Req *q, Acc *a, HttpClient *h, const char *auth, u64 over, const char *calls, size_t n_calls) { // the only way out. over: only over this connection. calls: instead of q->w
    Buf body = {0};
    buf_str(&body, "{\"using\":[");
    for (int i = 0, n = 0; i < CAP_COUNT; i++) if (q->caps & 1u << i) buf_fmt(&body, "%s\"%s\"", n++ ? "," : "", URN[i]);
    buf_str(&body, "],\"methodCalls\":[");
    buf_add(&body, calls ? calls : q->w.b.p, calls ? n_calls : q->w.b.n);
    buf_str(&body, "]}");
    if ((i64)body.n > q->ses->max_request) {
        buf_free(&body);
        snprintf(q->err, sizeof q->err, tr("This is larger than the server takes in one piece (%lld MB)."), (long long)(q->ses->max_request >> 20));
        return NET_REFUSED;
    }
    if (a) { // the server says how many may run at once
        pthread_mutex_lock(&a->mu);
        while (a->api_calls >= q->ses->max_requests && !atomic_load(&a->stop)) pthread_cond_wait(&a->slot, &a->mu);
        a->api_calls++;
        pthread_mutex_unlock(&a->mu);
    }
    HttpRes r;
    const char *headers[] = {auth, "Content-Type: application/json", "Accept: application/json", NULL};
    const double t = now_s(), patience = atomic_load(&jmap_answer_in);
    bool ok = http_do(h, &(HttpReq){.method = "POST", .url = q->ses->api, .headers = headers, .body = body.p, .body_n = body.n, .timeout = patience, .over = over,
                                    .progress = q->goes ? q->goes : a ? go_on : NULL, .user = q->goes ? q->user : a}, &r);
    if (a) {
        pthread_mutex_lock(&a->mu);
        a->api_calls--;
        pthread_cond_broadcast(&a->slot);
        pthread_mutex_unlock(&a->mu);
    }
    Net n = jmap_http_result(&r, ok, &q->wait, q->err);
    q->unheard = !ok && !r.unsent && now_s() - t >= patience * .95; // it has the question, and the time went by without an answer
    q->stranger = r.stranger, q->over = r.over, q->closes = r.closes;
    q->not_done = ok ? n != NET_OK && turned_away(&r) : r.unsent;
    log_msg("jmap: %d calls, %zu bytes out, %d, %zu bytes in, %.0f ms%s%s", q->n, body.n, r.status, r.body.n, (now_s() - t) * 1000, n ? ": " : "", n ? q->err : "");
    if (n == NET_OK) {
        const Json *j = json_parse(&q->arena, r.body.p, r.body.n);
        q->responses = json_get(j, "methodResponses");
        q->session_state = json_str(j, "sessionState");
        if (!q->responses || q->responses->type != J_ARR) {
            snprintf(q->err, sizeof q->err, "%s", tr("Fosta does not understand the server's answer. It tries again soon."));
            n = NET_LATER;
        }
        else answers_weigh(q);
        // A token that has lost its rights: 200, and every method is unknown. No mail server fails to know these, so nothing was
        // refused, and nothing that waits may be given up
        const char *lost = n == NET_OK ? mail_unknown(q) : NULL;
        if (lost) {
            log_msg("jmap: the server does not know %.20s: no right to the mail", lost);
            snprintf(q->err, sizeof q->err, "%s", no_rights());
            q->not_done = true;
            n = NET_AUTH;
        }
    }
    http_res_free(&r);
    buf_free(&body);
    return n;
}
Net jmap_req_send(Req *q, Acc *a, HttpClient *h, const char *auth) {
    if (!q->never) return leaves(q, a, h, auth, 0, NULL, 0);
    log_msg("jmap: a mistake of ours: an order as if it were a question. It stays here: %.200s", q->w.b.p);
    q->not_done = true;
    snprintf(q->err, sizeof q->err, "%s", tr("The server refused this. The log has the details."));
    return NET_REFUSED;
}

// ── Who is at the other end ─────────────────────────────────────
static const struct { const char *name; Cap cap; } STATES[ST_COUNT] = {
    [ST_EMAIL] = {"Email", CAP_MAIL}, [ST_BOX] = {"Mailbox", CAP_MAIL}, [ST_SUBMISSION] = {"EmailSubmission", CAP_SUBMIT}, [ST_IDENTITY] = {"Identity", CAP_SUBMIT},
    [ST_EVENT] = {"CalendarEvent", CAP_CALENDAR}, [ST_CALENDAR] = {"Calendar", CAP_CALENDAR}, [ST_CARD] = {"ContactCard", CAP_CONTACTS}, [ST_BOOK] = {"AddressBook", CAP_CONTACTS},
    [ST_SIEVE] = {"SieveScript", CAP_SIEVE}, [ST_VACATION] = {"VacationResponse", CAP_VACATION}};
static const char *const VERBS[] = {"set", "import", "copy"}, *const NOTHING[] = {NULL, "emails", "create"};
static void states_drop(char *v[ST_COUNT]) { for (int i = 0; i < ST_COUNT; i++) free(v[i]), v[i] = NULL; }
void jmap_line_free(Line *l) { states_drop(l->state); states_drop(l->seen); free(l->session); l->session = NULL; }
const char *jmap_bar_text(Bar b) {
    return b == BAR_FILES ? tr("Your mail server closes the connection after every answer, so Fosta cannot be sure where a file would go. Letters and entries with files wait here.")
         : b == BAR_STATE ? tr("Your mail server closes the connection after every answer, and does not let Fosta make sure that a change reaches the right mailbox. What you changed waits here.")
                          : tr("Your mailbox changes all the time, so Fosta cannot make sure yet that what you changed reaches the right place. It waits here, and Fosta tries again.");
}
int jmap_order_open(Order *q, Cap cap, const char *method) {
    const char *slash = strchr(method, '/');
    Change x = {.call = q->n, .of = ST_COUNT};
    const bool was = q->never;
    const int c = jmap_req_open(q, cap, method);
    x.at = q->w.b.n;
    for (int i = 0; slash && i < ST_COUNT; i++) if (strlen(STATES[i].name) == (size_t)(slash - method) && !strncmp(STATES[i].name, method, (size_t)(slash - method))) x.of = (StateOf)i;
    if (q->n_set == COUNT(q->set)) return c; // then it stays `never`, and none of it goes
    q->set[q->n_set++] = x;
    q->never = was || x.of == ST_COUNT;
    return c;
}
void jmap_order_recalls(Order *q) { q->recalls = true; }
void jmap_order_tied(Order *q) { if (q->n_set > 1) q->set[q->n_set - 1].tied = true; }
static bool ours(Acc *a, const Line *l) { // the look over it is over, and nobody else has been found behind the address since
    pthread_mutex_lock(&a->mu);
    const bool is = a->mark && l->who == a->mark;
    pthread_mutex_unlock(&a->mu);
    return is;
}
static bool pinned(Acc *a, Line *l) { return ours(a, l) && l->over && http_open(l->http, l->over); }
static bool by_states(Acc *a, const Line *l) { return ours(a, l) && l->closed; }
bool jmap_line_there(Acc *a, Line *l) { return pinned(a, l) || by_states(a, l); }
enum { CLASHES = 8 };
static Net look_first(Req *q, Acc *a, Line *l, u32 need) { // nothing was sent
    if (l->over && !l->closed && now_s() - l->looked_at < 5) l->quick++, l->quick_at = now_s();
    l->need |= need;
    l->who = 0;
    l->strange = true;
    if (l == a->line) a->stranger = true;
    q->stranger = q->not_done = true;
    snprintf(q->err, sizeof q->err, "%s", tr("There is no connection to the server right now."));
    return NET_OFFLINE;
}
static Net barred(Req *q, Acc *a, Line *l, Bar why) {
    l->bar = why;
    if (why == BAR_FILES) l->who = 0; // the next time it is looked anew: the connection may stay open then
    if (l == a->line) a->bar = why;
    q->not_done = true;
    snprintf(q->err, sizeof q->err, "%s", jmap_bar_text(why));
    return NET_OFFLINE;
}
bool jmap_line_file(Acc *a, Line *l, u64 *over, char err[ERR_TEXT]) {
    Req q = {0};
    if (pinned(a, l)) { *over = l->over; return true; }
    if (by_states(a, l)) barred(&q, a, l, BAR_FILES); else look_first(&q, a, l, 0);
    memcpy(err, q.err, ERR_TEXT);
    return false;
}
Net jmap_ask_there(Req *q, Acc *a, Line *l, const char *auth) {
    if (q->never) return jmap_req_send(q, a, l->http, auth);
    if (!pinned(a, l)) return by_states(a, l) ? barred(q, a, l, BAR_STATE) : look_first(q, a, l, 0);
    Net n = leaves(q, a, l->http, auth, l->over, NULL, 0);
    return q->stranger ? look_first(q, a, l, 0) : n;
}
// Not every server heeds ifInState. James and TMail take it and do the order all the same; Stalwart 0.15 heeds it only for letters and mailboxes, and 1.3 not where there has never been anything
// of the kind. An order with another state than it has shows it. It changes nothing of something that there is not: Cyrus does not look at the state where nothing is named, and Stalwart 0.15 wants
// a name that could be one of its own. The state, too, has to look like one: 0.15 refuses others as a whole, and reads whatever begins with "n" as "there is nothing yet"
// Once it has been heeded it always is
static void another_state(const char *is, char out[200]) {
    const bool digits = *is >= '0' && *is <= '9';
    snprintf(out, 200, "%s", is[0] && is[1] ? is : digits ? is : "saa");
    for (char *c = out + 1; is[0] && is[1] && *c; c++) if ((*c >= '0' && *c <= '9') || (*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z')) *c = digits && *c <= '9' ? '0' : 'a'; // 0 in the numbers of Cyrus and the letters of Stalwart, and hex for James
    if (!str_eq(out, is)) return;
    for (char *c = out + (out[1] != 0); *c; c++) if (*c == 'a' || *c == '0' || !out[1]) *c = *c == '9' ? '8' : (char)(*c + 1);
}
static bool heeds(Req *q, Acc *a, Line *l, const char *auth, const Change *x, Net *n) {
    int verb = 0;
    const Json *name = json_at(json_at(q->calls, x->call), 0);
    for (int i = 0; i < COUNT(VERBS); i++) if (name && name->type == J_STR && str_ends(name->str, VERBS[i])) verb = i;
    pthread_mutex_lock(&a->mu);
    int known = a->knows[x->of][verb];
    pthread_mutex_unlock(&a->mu);
    if (known == 1) return true;
    Req t;
    jmap_req_start(&t, q->ses);
    const int c = jmap_req_open(&t, STATES[x->of].cap, name->str);
    char wrong[200];
    another_state(l->state[x->of], wrong);
    jw_kstr(&t.w, "ifInState", wrong);
    if (verb == 2) jw_kstr(&t.w, "fromAccountId", json_str(json_at(json_at(q->calls, x->call), 1), "fromAccountId"));
    if (verb) { jw_key(&t.w, NOTHING[verb]); jw_obj(&t.w); jw_end_obj(&t.w); }
    else { jw_key(&t.w, "update"); jw_obj(&t.w); jw_key(&t.w, "z9z9z9z9z9z9"); jw_obj(&t.w); jw_end_obj(&t.w); jw_end_obj(&t.w); }
    jmap_req_close(&t);
    *n = leaves(&t, a, l->http, auth, 0, NULL, 0); // it changes nothing, wherever it goes
    if (*n == NET_REFUSED) *n = NET_OK; // it does not even understand it
    else if (*n != NET_OK) { memcpy(q->err, t.err, sizeof q->err); q->wait = t.wait; q->not_done = true; jmap_req_free(&t); return false; }
    const char *said = jmap_req_error(&t, c);
    if (said && !str_eq(said, "stateMismatch") && jmap_is_passing(said)) { // it is in trouble just now, and that says nothing about what it heeds
        snprintf(q->err, sizeof q->err, "%s", tr("The server has a problem. Fosta tries again soon."));
        *n = NET_LATER, q->not_done = true;
        jmap_req_free(&t);
        return false;
    }
    known = str_eq(said, "stateMismatch") ? 1 : 2;
    jmap_req_free(&t);
    pthread_mutex_lock(&a->mu);
    a->knows[x->of][verb] = (u8)known;
    pthread_mutex_unlock(&a->mu);
    return known == 1;
}
bool jmap_heeds(Acc *a, StateOf of, const char *state) { // does it look at ifInState, in a /set of this kind? state: that of now. In doubt, and with no line, it is said that it does: then nothing waits for that
    pthread_mutex_lock(&a->mu);
    const int known = a->knows[of][0];
    pthread_mutex_unlock(&a->mu);
    if (known == 1 || !state) return true; // once it has, it always does. Else it may begin to, with the first one of this kind (1.3)
    Req t;
    jmap_req_start(&t, a->ses);
    char m[40], wrong[200];
    snprintf(m, sizeof m, "%s/set", STATES[of].name);
    const int c = jmap_req_open(&t, STATES[of].cap, m);
    another_state(state, wrong);
    jw_kstr(&t.w, "ifInState", wrong);
    jw_key(&t.w, "update"); jw_obj(&t.w); jw_key(&t.w, "z9z9z9z9z9z9"); jw_obj(&t.w); jw_end_obj(&t.w); jw_end_obj(&t.w);
    jmap_req_close(&t);
    const Net n = leaves(&t, a, a->line->http, a->ses->auth, 0, NULL, 0); // it changes nothing, wherever it goes
    const char *said = n == NET_OK ? jmap_req_error(&t, c) : NULL;
    const bool heeded = str_eq(said, "stateMismatch"), unsure = n != NET_OK || (said && !heeded && jmap_is_passing(said));
    jmap_req_free(&t);
    if (unsure) return true;
    pthread_mutex_lock(&a->mu);
    a->knows[of][0] = heeded ? 1 : 2;
    pthread_mutex_unlock(&a->mu);
    return heeded;
}
static const Json *n_email(const Req *q) { // sending changes the letter as well, and says so in an answer of its own (onSuccessUpdateEmail)
    for (int i = 0; i < q->n_set; i++) if (q->set[i].of == ST_SUBMISSION) return jmap_req_result(q, q->set[i].call, "Email/set");
    return NULL;
}
static void newer_state(char **p, const Json *res) { if (json_str(res, "newState")) free(*p), *p = xstrdup(json_str(res, "newState")); }
Net jmap_order_send(Order *o, Acc *a, Line *l, const char *auth) {
    Req *q = (Req *)o;
    if (q->never || !q->n_set) return jmap_req_send((q->never = true, q), a, l->http, auth);
    u32 need = 0;
    for (int i = 0; i < q->n_set; i++) if (!q->set[i].tied) need |= 1u << q->set[i].of;
    if (pinned(a, l)) {
        Net n = leaves(q, a, l->http, auth, l->over, NULL, 0);
        if (q->stranger) return look_first(q, a, l, need);
        if (n == NET_OK) l->quick = 0;
        return n;
    }
    bool can = by_states(a, l);
    for (int i = 0; i < ST_COUNT && can; i++) can = !(need >> i & 1) || l->state[i];
    if (!can) return q->recalls && by_states(a, l) && (l->need & need) == need ? leaves(q, a, l->http, auth, 0, NULL, 0) : look_first(q, a, l, need); // it was asked for its state, and has none
    // Its connection was closed behind the look, as this server does it each time. Then each order says of itself that it is only for the mailbox that was looked at
    Buf b = {0}, body = {0};
    buf_fmt(&b, "[%s]", q->w.b.p);
    q->calls = json_parse(&q->arena, b.p, b.n);
    buf_free(&b);
    size_t done = 0;
    u32 had = 0;
    for (int i = 0; i < q->n_set; i++) {
        const Change *x = &q->set[i];
        if (x->tied) continue;
        const char *own = json_str(json_at(json_at(q->calls, x->call), 1), "ifInState");
        if (had >> x->of & 1) { buf_free(&body); log_msg("jmap: a mistake of ours: two orders of one kind for a server that closes the connection"); return look_first(q, a, l, need); }
        had |= 1u << x->of;
        if (own && !str_eq(own, l->state[x->of])) { buf_free(&body); return look_first(q, a, l, need); } // out of an answer that came from who knows where
        Net asked = NET_OK;
        if (!heeds(q, a, l, auth, x, &asked)) { buf_free(&body); return asked != NET_OK ? asked : q->recalls ? leaves(q, a, l->http, auth, 0, NULL, 0) : barred(q, a, l, BAR_STATE); }
        if (own) continue;
        JW w = {0};
        jw_obj(&w); jw_kstr(&w, "ifInState", l->state[x->of]); jw_end_obj(&w);
        buf_add(&body, q->w.b.p + done, x->at - done);
        buf_ch(&body, ',');
        buf_add(&body, w.b.p + 1, w.b.n - 2);
        buf_free(&w.b);
        done = x->at;
    }
    buf_add(&body, q->w.b.p + done, q->w.b.n - done);
    Net n = leaves(q, a, l->http, auth, 0, body.p, body.n);
    buf_free(&body);
    if (n != NET_OK) { l->who = 0; l->need |= need; return n; } // how things stand now nobody knows
    int clash = 0, all = 0;
    for (int i = 0; i < q->n_set; i++) {
        const Change *x = &q->set[i];
        const Json *name = json_at(json_at(q->calls, x->call), 0);
        if (x->tied) continue;
        all++;
        clash += str_eq(jmap_req_error(q, x->call), "stateMismatch");
        newer_state(&l->state[x->of], jmap_req_result(q, x->call, name->str));
    }
    if (clash) l->who = 0, l->need |= need;
    if (clash < all) { l->clash = 0; newer_state(&l->state[ST_EMAIL], n_email(q)); return n; }
    // Something was changed meanwhile, or it is another server. Nothing was done, and it is looked again
    if (++l->clash >= CLASHES) { l->clash = 0; return barred(q, a, l, BAR_BUSY); }
    return look_first(q, a, l, need);
}
static Net torn(Req *q, Acc *a, Line *l, u32 need, bool changed) { // what has come so far does not come from one server for certain: all of it once more. changed: two states were there and differed. Else the connection was gone, or it gave none just now
    l->torn = true;
    if (++l->clash < CLASHES) return look_first(q, a, l, need);
    l->clash = 0;
    q->not_done = true;
    snprintf(q->err, sizeof q->err, "%s", changed ? jmap_bar_text(BAR_BUSY) : tr("The server has a problem. Fosta tries again soon."));
    return NET_LATER;
}
Net jmap_look_send(Req *q, Acc *a, Line *l, const char *auth) {
    int asked[ST_COUNT], n_ = 0;
    if (l->torn) return look_first(q, a, l, 0);
    if (q->never) return jmap_req_send(q, a, l->http, auth);
    l->need |= q->ses->account[CAP_MAIL] && !(a->denied & 1u << CAP_MAIL) ? 1u << ST_EMAIL : 1u << ST_EVENT | 1u << ST_CARD; // in every piece: nobody knows before whether the next one comes over another connection
    for (int i = 0; i < ST_COUNT; i++) {
        asked[i] = -1;
        if (!(l->need >> i & 1) || !q->ses->account[STATES[i].cap] || q->n >= q->ses->max_calls) continue;
        asked[i] = q->n; n_++;
        jmap_req_get(q, STATES[i].cap, STATES[i].name, (const char *const[]){""}, 0, "[\"id\"]");
    }
    const bool on = l->begun && http_open(l->http, l->piece);
    if (l->begun && !on && !n_) return torn(q, a, l, 1u << ST_EMAIL, false); // the pieces before this one came over another connection, and nothing ties them to this one
    const Net n = leaves(q, a, l->http, auth, on ? l->piece : 0, NULL, 0);
    if (q->stranger) return torn(q, a, l, 1u << ST_EMAIL, false);
    if (n != NET_OK) return n;
    bool same = q->over == l->piece || !l->begun, changed = false;
    if (!same) { // over another connection: only if everything stands there just as in the answers before
        same = n_ > 0 && l->session && str_eq(l->session, q->session_state);
        for (int i = 0; i < ST_COUNT; i++) if (asked[i] >= 0) {
            char m[40];
            snprintf(m, sizeof m, "%s/get", STATES[i].name);
            same &= l->seen[i] && str_eq(l->seen[i], json_str(jmap_req_result(q, asked[i], m), "state"));
        }
    }
    for (int i = 0; i < ST_COUNT; i++) if (asked[i] >= 0) {
        char m[40];
        snprintf(m, sizeof m, "%s/get", STATES[i].name);
        const char *s = json_str(jmap_req_result(q, asked[i], m), "state");
        changed |= l->seen[i] && s && *s && !str_eq(l->seen[i], s);
        free(l->seen[i]);
        l->seen[i] = s && *s ? xstrdup(s) : NULL;
    }
    free(l->session);
    l->session = q->session_state ? xstrdup(q->session_state) : NULL;
    l->begun = true, l->piece = q->over, l->closes = q->closes;
    if (!same) return torn(q, a, l, l->need, changed);
    return n;
}
