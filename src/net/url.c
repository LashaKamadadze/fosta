// Addresses on the web: RFC 3986.
#include "net/conn.h"

static bool is_alpha(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
static bool is_digit(char c) { return c >= '0' && c <= '9'; }
static size_t scheme_len(const char *s) { // without the colon, 0 if there is none
    size_t n = 0;
    if (!is_alpha(*s)) return 0;
    while (is_alpha(s[n]) || is_digit(s[n]) || s[n] == '+' || s[n] == '-' || s[n] == '.') n++;
    return s[n] == ':' ? n : 0;
}
static void put_hex(Buf *b, u8 c) {
    buf_ch(b, '%');
    buf_ch(b, "0123456789ABCDEF"[c >> 4]);
    buf_ch(b, "0123456789ABCDEF"[c & 15]);
}

// scheme://host[:port]/path?query. The fragment is dropped, names are turned
// into ASCII, and the path is left in a state that can go into a request as it is.
// Addresses with a user name in them are refused: they only serve to deceive.
bool url_parse(const char *s, Url *u) {
    *u = (Url){0};
    size_t sn = s ? scheme_len(s) : 0;
    if (!sn || s[sn + 1] != '/' || s[sn + 2] != '/') return false;
    for (const char *p = s; *p; p++) if ((u8)*p < 32 || *p == 127) return false;
    const char *auth = s + sn + 3, *end = auth + strcspn(auth, "/?#\\"), *h_end = end;
    if (memchr(auth, '@', (size_t)(end - auth))) return false;
    int port = 0;
    const char *colon = *auth == '[' ? memchr(auth, ']', (size_t)(end - auth)) : auth;
    if (colon) colon = memchr(colon, ':', (size_t)(end - colon));
    if (*auth == '[' && !memchr(auth, ']', (size_t)(end - auth))) return false;
    if (colon) {
        h_end = colon;
        for (const char *p = colon + 1; p < end; p++) {
            if (!is_digit(*p) || (port = port * 10 + *p - '0') > 65535) return false;
        }
        if (!port && end > colon + 1) return false;
    }
    char ascii[256], *host = xstrndup(auth, (size_t)(h_end - auth));
    bool ok = host_ascii(host, ascii) && (*auth != '[' || strchr(ascii, ':'));
    free(host);
    if (!ok) return false;
    u->scheme = xstrndup(s, sn);
    for (char *p = u->scheme; *p; p++) if (*p >= 'A' && *p <= 'Z') *p = (char)(*p + 32);
    u->host = xstrdup(ascii);
    u->port = port ? port : str_eq(u->scheme, "https") ? 443 : str_eq(u->scheme, "http") ? 80 : 0;
    Buf b = {0};
    if (*end != '/') buf_ch(&b, '/');
    for (const char *p = end; *p && *p != '#'; p++) {
        if ((u8)*p <= 32 || (u8)*p >= 127 || strchr("\"<>\\^`{|}", *p)) put_hex(&b, (u8)*p);
        else buf_ch(&b, *p);
    }
    u->path = b.p;
    return true;
}
void url_free(Url *u) {
    free(u->scheme);
    free(u->host);
    free(u->path);
    *u = (Url){0};
}
char *url_scheme_host(const Url *u) {
    Buf b = {0};
    bool v6 = strchr(u->host, ':');
    buf_fmt(&b, "%s://%s%s%s:%d", u->scheme, v6 ? "[" : "", u->host, v6 ? "]" : "", u->port);
    return b.p;
}

// ── References ──────────────────────────────────────────────────
typedef struct { const char *p; size_t n; bool set; } Part;
typedef struct { Part scheme, auth, path, query, frag; } Parts;
static Parts split(const char *s) {
    Parts u = {0};
    size_t n = scheme_len(s);
    if (n) { u.scheme = (Part){s, n, true}; s += n + 1; }
    if (s[0] == '/' && s[1] == '/') { n = strcspn(s + 2, "/?#"); u.auth = (Part){s + 2, n, true}; s += 2 + n; }
    n = strcspn(s, "?#");
    u.path = (Part){s, n, n > 0};
    s += n;
    if (*s == '?') { n = strcspn(s + 1, "#"); u.query = (Part){s + 1, n, true}; s += 1 + n; }
    if (*s == '#') u.frag = (Part){s + 1, strlen(s + 1), true};
    return u;
}
static void remove_dots(const char *p, size_t n, Buf *out) { // 5.2.4
    size_t base = out->n;
    const char *end = p + n;
    bool rooted = n && *p == '/';
    while (p < end) {
        const char *seg = *p == '/' ? p + 1 : p, *e = memchr(seg, '/', (size_t)(end - seg));
        if (!e) e = end;
        size_t k = (size_t)(e - seg);
        bool one = k == 1 && seg[0] == '.', two = k == 2 && seg[0] == '.' && seg[1] == '.';
        if (two) {
            while (out->n > base && out->p[out->n - 1] != '/') out->n--;
            if (out->n > base) out->n--;
        }
        if (!one && !two) buf_add(out, p, (size_t)(e - p));
        else if (e == end && (rooted || out->n > base)) buf_ch(out, '/');
        p = e;
    }
    if (out->p) out->p[out->n] = 0;
}
void url_join(const char *base, const char *ref, Buf *out) { // 5.2.2
    Parts b = split(base ? base : ""), r = split(ref ? ref : ""), t = r;
    Buf path = {0};
    if (!r.scheme.set) {
        t.scheme = b.scheme;
        if (!r.auth.set) {
            t.auth = b.auth;
            if (!r.path.n) {
                buf_add(&path, b.path.p, b.path.n);
                if (!r.query.set) t.query = b.query;
            } else if (*r.path.p != '/') {
                size_t dir = b.path.n;
                while (dir && b.path.p[dir - 1] != '/') dir--;
                if (b.auth.set && !b.path.n) buf_ch(&path, '/');
                buf_add(&path, b.path.p, dir);
            }
        }
    }
    bool as_is = !r.scheme.set && !r.auth.set && !r.path.n;
    if (!as_is) buf_add(&path, r.path.p, r.path.n);
    if (t.scheme.set) { buf_add(out, t.scheme.p, t.scheme.n); buf_ch(out, ':'); }
    if (t.auth.set) { buf_str(out, "//"); buf_add(out, t.auth.p, t.auth.n); }
    if (as_is) buf_add(out, path.p, path.n);
    else remove_dots(path.p ? path.p : "", path.n, out);
    if (t.query.set) { buf_ch(out, '?'); buf_add(out, t.query.p, t.query.n); }
    if (t.frag.set) { buf_ch(out, '#'); buf_add(out, t.frag.p, t.frag.n); }
    buf_free(&path);
}
void url_encode(Buf *out, const char *s, const char *keep) {
    for (; s && *s; s++) {
        if (is_alpha(*s) || is_digit(*s) || strchr("-._~", *s) || (keep && strchr(keep, *s))) buf_ch(out, *s);
        else put_hex(out, (u8)*s);
    }
}
void url_decode(Buf *out, const char *s, size_t n) {
    for (size_t i = 0; i < n; i++) {
        int a = s[i] == '%' && i + 2 < n ? hex_value(s[i + 1]) : -1, b = a >= 0 ? hex_value(s[i + 2]) : -1;
        if (b >= 0) { buf_ch(out, (char)(a << 4 | b)); i += 2; }
        else buf_ch(out, s[i]);
    }
}
