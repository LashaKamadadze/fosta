// D-Bus messages: names and signatures, writing, checking and reading.
// What arrives is checked completely before anything reads it.
#include "sys/dbus.h"
#include <fcntl.h>
#include <unistd.h>

enum { MAX_ARRAY = 1 << 26, MAX_MESSAGE = 1 << 27 };

static size_t align_of(char t) {
    switch (t) {
    case 'n': case 'q': return 2;
    case 'b': case 'i': case 'u': case 'h': case 's': case 'o': case 'a': return 4;
    case 'x': case 't': case 'd': case '(': case '{': return 8;
    default: return 1; // y g v
    }
}
static size_t up(size_t n, size_t a) { return (n + a - 1) & ~(a - 1); }
static bool basic(char t) { return t && strchr("ybnqiuxtdhsog", t); }

// ── Names and signatures ────────────────────────────────────────
static bool word(char c, bool digit) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || (digit && c >= '0' && c <= '9');
}
bool dbus_path_ok(const char *s) {
    if (!s || *s != '/') return false;
    if (!s[1]) return true;
    for (s++; *s; s++)
        if (*s == '/' ? s[-1] == '/' : !word(*s, true)) return false;
    return s[-1] != '/';
}
// Elements joined by dots; dash: "-" is a letter too; digits: an element may start with one
static bool dotted(const char *s, bool dash, bool digits) {
    size_t n = strlen(s);
    if (!n || n > 255) return false;
    int dots = 0;
    for (size_t i = 0, start = 0; i <= n; i++) {
        if (i < n && s[i] != '.') {
            if (!(word(s[i], digits || i > start) || (dash && s[i] == '-'))) return false;
            continue;
        }
        if (i == start) return false;
        dots += i < n;
        start = i + 1;
    }
    return dots > 0;
}
bool dbus_interface_ok(const char *s) { return s && dotted(s, false, false); }
bool dbus_name_ok(const char *s) { return s && (*s == ':' ? strlen(s) <= 255 && dotted(s + 1, true, true) : dotted(s, true, false)); }
bool dbus_member_ok(const char *s) {
    if (!s || !word(*s, false) || strlen(s) > 255) return false;
    while (*s) if (!word(*s++, true)) return false;
    return true;
}

// Behind the one complete type at s, or NULL
static const char *one_type(const char *s, const char *end, int arrays, int structs) {
    if (s >= end) return NULL;
    char t = *s++;
    if (basic(t) || t == 'v') return s;
    if (t == 'a') {
        if (arrays >= 32) return NULL;
        if (s < end && *s == '{') {
            if (structs >= 32 || ++s >= end || !basic(*s)) return NULL;
            s = one_type(s + 1, end, arrays + 1, structs + 1);
            return s && s < end && *s == '}' ? s + 1 : NULL;
        }
        return one_type(s, end, arrays + 1, structs);
    }
    if (t != '(' || structs >= 32) return NULL;
    do s = one_type(s, end, arrays, structs + 1);
    while (s && s < end && *s != ')');
    return s && s < end ? s + 1 : NULL;
}
bool dbus_signature_ok(const char *s, size_t n) {
    const char *end = s + n;
    if (n > 255) return false;
    while (s < end) if (!(s = one_type(s, end, 0, 0))) return false;
    return true;
}
// The same for a signature that is known to be good
static const char *type_end(const char *s, const char *end) {
    const char *e = one_type(s, end, 0, 0);
    return e ? e : end;
}
static bool text_ok(const char *s, size_t n) {
    for (const char *end = s + n; s < end;) {
        const char *at = s;
        u32 c = utf8_next(&s, end);
        if (!c || (c == 0xFFFD && s - at == 1)) return false;
    }
    return true;
}

// ── Making messages ─────────────────────────────────────────────
static Msg *msg_new(int type) {
    Msg *m = xcalloc(1, sizeof *m);
    m->type = type;
    return m;
}
static char *copy(const char *s) { return s ? xstrdup(s) : NULL; }
Msg *msg_call(const char *dest, const char *path, const char *iface, const char *member) {
    Msg *m = msg_new(MSG_CALL);
    m->dest = copy(dest); m->path = copy(path); m->iface = copy(iface); m->member = copy(member);
    return m;
}
Msg *msg_signal(const char *path, const char *iface, const char *member) {
    Msg *m = msg_call(NULL, path, iface, member);
    m->type = MSG_SIGNAL;
    m->flags = MSG_NO_REPLY;
    return m;
}
Msg *msg_reply(const Msg *to) {
    Msg *m = msg_new(MSG_RETURN);
    m->flags = MSG_NO_REPLY;
    m->reply_to = to->serial;
    m->dest = copy(to->sender);
    return m;
}
Msg *msg_error(const Msg *to, const char *name, const char *text) {
    Msg *m = msg_reply(to);
    m->type = MSG_ERROR;
    m->error = xstrdup(name);
    if (text) msg_put(m, "s", text);
    return m;
}
void msg_free(Msg *m) {
    if (!m) return;
    free(m->path); free(m->iface); free(m->member); free(m->error); free(m->dest); free(m->sender);
    for (int i = 0; i < m->nfds; i++) if (m->fds[i] >= 0) close(m->fds[i]);
    free(m->fds);
    if (m->body.p) explicit_bzero(m->body.p, m->body.cap); // may have held a secret
    buf_free(&m->body);
    free(m);
}

// ── Writing ─────────────────────────────────────────────────────
static void pad(Msg *m, size_t a) {
    static const char zero[8];
    buf_add(&m->body, zero, up(m->body.n, a) - m->body.n);
}
static void put_raw(Msg *m, const void *p, size_t n) { pad(m, n); buf_add(&m->body, p, n); }
static void put_u32(Msg *m, u32 v) { put_raw(m, &v, 4); }
static void add_sig(Msg *m, const char *s, size_t n) {
    size_t have = strlen(m->sig);
    if (m->depth) return; // the container has named it
    if (have + n > 255) { m->bad = true; return; }
    memcpy(m->sig + have, s, n);
    m->sig[have + n] = 0;
}
static void put_text(Msg *m, char type, const char *s) {
    s = s ? s : "";
    size_t n = strlen(s);
    if (type == 'g') {
        if (!dbus_signature_ok(s, n)) { m->bad = true; s = "", n = 0; }
        buf_ch(&m->body, (char)n);
        buf_add(&m->body, s, n + 1);
        return;
    }
    if (type == 'o' && !dbus_path_ok(s)) m->bad = true;
    if (n > MAX_ARRAY) { m->bad = true; return; }
    if (text_ok(s, n)) {
        put_u32(m, (u32)n);
        buf_add(&m->body, s, n + 1);
        return;
    }
    Buf t = {0};
    for (const char *p = s, *end = s + n; p < end;) buf_utf8(&t, utf8_next(&p, end));
    put_u32(m, (u32)t.n);
    buf_add(&m->body, t.p, t.n + 1);
    buf_free(&t);
}
static void put_fd(Msg *m, int fd) {
    int own = m->nfds < MSG_MAX_FDS ? fcntl(fd, F_DUPFD_CLOEXEC, 3) : -1;
    if (own < 0) { m->bad = true; return; }
    m->fds = xrealloc(m->fds, sizeof(int) * (size_t)(m->nfds + 1));
    m->fds[m->nfds] = own;
    put_u32(m, (u32)m->nfds++);
}
static void open_any(Msg *m, bool array) {
    if (m->depth >= COUNT(m->open)) { m->bad = true; return; }
    m->open[m->depth].len_at = array ? m->body.n - 4 : SIZE_MAX;
    m->depth++;
}
void msg_open_array(Msg *m, const char *el) {
    size_t n = strlen(el);
    const char *end = NULL;
    char sig[256] = "a";
    if (n < 255) memcpy(sig + 1, el, n), end = one_type(sig, sig + n + 1, 0, 0);
    if (end != sig + n + 1) { m->bad = true; return; }
    add_sig(m, sig, n + 1);
    put_u32(m, 0);
    open_any(m, true);
    pad(m, align_of(*el));
    if (m->depth) m->open[m->depth - 1].start = m->body.n;
}
void msg_open_variant(Msg *m, const char *sig) {
    size_t n = strlen(sig);
    if (!n || one_type(sig, sig + n, 0, 0) != sig + n) { m->bad = true; return; }
    add_sig(m, "v", 1);
    put_text(m, 'g', sig);
    open_any(m, false);
}
void msg_open_struct(Msg *m, const char *sig) {
    size_t n = sig ? strlen(sig) : 0;
    if (!m->depth && (!n || *sig != '(' || one_type(sig, sig + n, 0, 0) != sig + n)) { m->bad = true; return; }
    if (n) add_sig(m, sig, n);
    pad(m, 8);
    open_any(m, false);
}
void msg_close(Msg *m) {
    if (!m->depth) { m->bad = true; return; }
    m->depth--;
    size_t at = m->open[m->depth].len_at;
    if (at == SIZE_MAX || at + 4 > m->body.n) return;
    size_t n = m->body.n - m->open[m->depth].start;
    if (n > MAX_ARRAY) { m->bad = true; return; }
    memcpy(m->body.p + at, &(u32){(u32)n}, 4);
}

typedef struct { va_list v; } Args; // so that it can be passed on by address
static void put_values(Msg *m, const char *s, const char *end, Args *a) {
    while (s < end && !m->bad) {
        char t = *s;
        const char *next = type_end(s, end);
        switch (t) {
        case 'y': buf_ch(&m->body, (char)va_arg(a->v, int)); break;
        case 'b': put_u32(m, va_arg(a->v, int) != 0); break;
        case 'n': case 'q': put_raw(m, &(u16){(u16)va_arg(a->v, int)}, 2); break;
        case 'i': put_u32(m, (u32)va_arg(a->v, int)); break;
        case 'u': put_u32(m, va_arg(a->v, u32)); break;
        case 'x': case 't': put_raw(m, &(u64){va_arg(a->v, u64)}, 8); break;
        case 'd': put_raw(m, &(double){va_arg(a->v, double)}, 8); break;
        case 'h': put_fd(m, va_arg(a->v, int)); break;
        case 's': case 'o': case 'g': put_text(m, t, va_arg(a->v, const char *)); break;
        case '(': pad(m, 8); put_values(m, s + 1, next - 1, a); break;
        case 'v': {
            const char *inner = va_arg(a->v, const char *);
            size_t n = strlen(inner);
            if (!n || one_type(inner, inner + n, 0, 0) != inner + n) { m->bad = true; break; }
            put_text(m, 'g', inner);
            put_values(m, inner, inner + n, a);
            break;
        }
        case 'a':
            if (s[1] == 'y') {
                const void *p = va_arg(a->v, const void *);
                size_t n = va_arg(a->v, size_t);
                if (n > MAX_ARRAY) { m->bad = true; break; }
                put_u32(m, (u32)n);
                buf_add(&m->body, p, n);
                break;
            }
            put_u32(m, 0);
            open_any(m, true);
            pad(m, align_of(s[1]));
            if (m->bad) break;
            m->open[m->depth - 1].start = m->body.n;
            if (s[1] == 's') {
                const char *const *list = va_arg(a->v, const char *const *);
                while (list && *list) put_text(m, 's', *list++);
            }
            msg_close(m);
            break;
        default: m->bad = true;
        }
        s = next;
    }
}
void msg_put(Msg *m, const char *sig, ...) {
    size_t n = strlen(sig);
    if (!dbus_signature_ok(sig, n)) { m->bad = true; return; }
    add_sig(m, sig, n);
    Args a;
    va_start(a.v, sig);
    put_values(m, sig, sig + n, &a);
    va_end(a.v);
}

// ── Checking ────────────────────────────────────────────────────
typedef struct { const u8 *p; size_t n, at; bool swap; u32 fds; } Chk;

static u32 load32(const u8 *p, bool swap) {
    u32 v;
    memcpy(&v, p, 4);
    return swap ? __builtin_bswap32(v) : v;
}
static bool chk_pad(Chk *c, size_t a) {
    size_t to = up(c->at, a);
    if (to > c->n) return false;
    for (; c->at < to; c->at++) if (c->p[c->at]) return false;
    return true;
}
static bool chk_u32(Chk *c, u32 *v) {
    if (!chk_pad(c, 4) || c->n - c->at < 4) return false;
    *v = load32(c->p + c->at, c->swap);
    c->at += 4;
    return true;
}
static bool chk_value(Chk *c, const char *s, const char *end, int depth) {
    if (depth > MSG_MAX_DEPTH) return false;
    u32 v;
    switch (*s) {
    case 'y':
        if (c->at >= c->n) return false;
        c->at++;
        return true;
    case 'b': return chk_u32(c, &v) && v <= 1;
    case 'h': return chk_u32(c, &v) && v < c->fds;
    case 'n': case 'q': case 'i': case 'u': case 'x': case 't': case 'd': {
        size_t size = align_of(*s);
        if (!chk_pad(c, size) || c->n - c->at < size) return false;
        c->at += size;
        return true;
    }
    case 's': case 'o':
        if (!chk_u32(c, &v) || v >= c->n - c->at || c->p[c->at + v]) return false;
        if (!text_ok((const char *)c->p + c->at, v) || (*s == 'o' && !dbus_path_ok((const char *)c->p + c->at))) return false;
        c->at += (size_t)v + 1;
        return true;
    case 'g': case 'v': {
        if (c->at >= c->n) return false;
        size_t n = c->p[c->at++];
        const char *g = (const char *)c->p + c->at;
        if (n >= c->n - c->at || g[n] || !dbus_signature_ok(g, n)) return false;
        c->at += n + 1;
        if (*s == 'g') return true;
        return n && type_end(g, g + n) == g + n && chk_value(c, g, g + n, depth + 1);
    }
    case 'a': {
        if (!chk_u32(c, &v) || v > MAX_ARRAY || !chk_pad(c, align_of(s[1])) || v > c->n - c->at) return false;
        size_t stop = c->at + v, whole = c->n;
        if (s[1] == 'y') { c->at = stop; return true; }
        c->n = stop; // no element may reach over the end
        bool ok = true;
        while (ok && c->at < stop) ok = chk_value(c, s + 1, end, depth + 1);
        c->n = whole;
        return ok;
    }
    case '(': case '{':
        if (!chk_pad(c, 8)) return false;
        for (s++; *s != ')' && *s != '}'; s = type_end(s, end))
            if (!chk_value(c, s, end, depth + 1)) return false;
        return true;
    default: return false;
    }
}
static bool chk_all(Chk *c, const char *sig) {
    for (const char *end = sig + strlen(sig); sig < end; sig = type_end(sig, end))
        if (!chk_value(c, sig, end, 1)) return false;
    return c->at == c->n;
}

// ── Reading ─────────────────────────────────────────────────────
Rd msg_read(const Msg *m) {
    return (Rd){.m = m, .sig = m->sig, .sig_start = m->sig, .sig_end = m->sig + strlen(m->sig), .end = m->body.n};
}
char rd_type(const Rd *r) { return r->bad || r->sig >= r->sig_end || (r->array && r->pos >= r->end) ? 0 : *r->sig; }
bool rd_more(const Rd *r) { return rd_type(r) != 0; }
static void type_done(Rd *r) {
    r->sig = type_end(r->sig, r->sig_end);
    if (r->array && r->sig >= r->sig_end) r->sig = r->sig_start;
}
static const u8 *take(Rd *r, size_t align, size_t n) {
    size_t at = up(r->pos, align);
    if (at > r->end || n > r->end - at) { r->bad = true; return NULL; }
    r->pos = at + n;
    return (const u8 *)r->m->body.p + at;
}
static u32 take32(Rd *r) {
    const u8 *p = take(r, 4, 4);
    return p ? load32(p, r->m->swap) : 0;
}
static u64 take64(Rd *r) {
    const u8 *p = take(r, 8, 8);
    u64 v = 0;
    if (p) memcpy(&v, p, 8);
    return r->m->swap ? __builtin_bswap64(v) : v;
}
static const char *take_text(Rd *r, char type) {
    const u8 *len = type == 'g' ? take(r, 1, 1) : NULL;
    size_t n = type == 'g' ? (len ? *len : 0) : take32(r);
    const char *s = r->bad ? NULL : (const char *)take(r, 1, n + 1);
    return s ? s : "";
}
bool rd_get(Rd *r, const char *types, ...) {
    va_list ap;
    va_start(ap, types);
    for (; *types; types++) {
        char t = rd_type(r);
        if (t != *types || !basic(t)) { r->bad = true; break; }
        void *out = va_arg(ap, void *);
        switch (t) {
        case 'y': { const u8 *p = take(r, 1, 1); if (p && out) *(u8 *)out = *p; break; }
        case 'n': case 'q': {
            const u8 *p = take(r, 2, 2);
            u16 v = 0;
            if (p) memcpy(&v, p, 2);
            if (out) *(u16 *)out = r->m->swap ? __builtin_bswap16(v) : v;
            break;
        }
        case 'b': { u32 v = take32(r); if (out) *(bool *)out = v != 0; break; }
        case 'i': case 'u': { u32 v = take32(r); if (out) *(u32 *)out = v; break; }
        case 'h': { u32 v = take32(r); if (out) *(int *)out = v < (u32)r->m->nfds ? r->m->fds[v] : -1; break; }
        case 'x': case 't': { u64 v = take64(r); if (out) *(u64 *)out = v; break; }
        case 'd': { u64 v = take64(r); if (out) memcpy(out, &v, 8); break; }
        default: { const char *s = take_text(r, t); if (out) *(const char **)out = s; }
        }
        if (r->bad) break;
        type_done(r);
    }
    va_end(ap);
    return !r->bad;
}
bool rd_bytes(Rd *r, const u8 **p, size_t *n) {
    if (rd_type(r) != 'a' || r->sig[1] != 'y') { r->bad = true; return false; }
    *n = take32(r);
    const u8 *at = r->bad ? NULL : take(r, 1, *n);
    if (!at) return false;
    *p = at;
    type_done(r);
    return true;
}
static void skip_type(Rd *r, const char *s, const char *end) {
    switch (*s) {
    case 's': case 'o': case 'g': take_text(r, *s); break;
    case 'v': {
        const char *g = take_text(r, 'g');
        if (!r->bad && *g) skip_type(r, g, g + strlen(g));
        break;
    }
    case 'a': {
        u32 n = take32(r);
        if (!r->bad && take(r, align_of(s[1]), 0)) take(r, 1, n);
        break;
    }
    case '(': case '{':
        take(r, 8, 0);
        for (s++; !r->bad && *s != ')' && *s != '}'; s = type_end(s, end)) skip_type(r, s, end);
        break;
    default: take(r, align_of(*s), align_of(*s));
    }
}
bool rd_skip(Rd *r) {
    if (!rd_type(r)) { r->bad = true; return false; }
    skip_type(r, r->sig, r->sig_end);
    if (!r->bad) type_done(r);
    return !r->bad;
}
bool rd_into(Rd *r, Rd *sub) {
    char t = rd_type(r);
    *sub = (Rd){.m = r->m, .bad = true};
    if (t != 'a' && t != '(' && t != '{' && t != 'v') { r->bad = true; return false; }
    Rd in = *r;
    const char *s = r->sig, *end = type_end(r->sig, r->sig_end);
    if (!rd_skip(r)) return false;
    if (t == 'a') {
        u32 n = take32(&in);
        take(&in, align_of(s[1]), 0);
        *sub = (Rd){.m = r->m, .sig = s + 1, .sig_start = s + 1, .sig_end = end, .pos = in.pos, .end = in.pos + n, .array = true};
    } else if (t == 'v') {
        const char *g = take_text(&in, 'g');
        *sub = (Rd){.m = r->m, .sig = g, .sig_start = g, .sig_end = g + strlen(g), .pos = in.pos, .end = r->pos};
    } else {
        take(&in, 8, 0);
        *sub = (Rd){.m = r->m, .sig = s + 1, .sig_start = s + 1, .sig_end = end - 1, .pos = in.pos, .end = r->pos};
    }
    return !in.bad;
}
bool rd_find(Rd dict, const char *key, Rd *value) {
    Rd entry;
    const char *k;
    while (rd_more(&dict) && rd_into(&dict, &entry) && rd_get(&entry, "s", &k))
        if (!strcmp(k, key)) return rd_type(&entry) == 'v' && rd_into(&entry, value);
    return false;
}
const char *rd_find_str(Rd dict, const char *key) {
    Rd v;
    const char *s;
    return rd_find(dict, key, &v) && rd_type(&v) == 's' && rd_get(&v, "s", &s) ? s : NULL;
}

// ── Whole messages ──────────────────────────────────────────────
// Header fields by code; the members are in the same order
static const char field_type[] = " osssussgu";
enum { F_PATH = 1, F_IFACE, F_MEMBER, F_ERROR, F_REPLY, F_DEST, F_SENDER, F_SIG, F_FDS };

static bool names_ok(const Msg *m) {
    if ((m->path && !dbus_path_ok(m->path)) || (m->iface && !dbus_interface_ok(m->iface)) || (m->member && !dbus_member_ok(m->member)) ||
        (m->error && !dbus_interface_ok(m->error)) || (m->dest && !dbus_name_ok(m->dest)) || (m->sender && !dbus_name_ok(m->sender))) return false;
    switch (m->type) {
    case MSG_CALL: return m->path && m->member;
    case MSG_SIGNAL: return m->path && m->iface && m->member;
    case MSG_RETURN: return m->reply_to != 0;
    case MSG_ERROR: return m->reply_to && m->error;
    default: return m->type != 0;
    }
}
bool msg_encode(Msg *m, u32 serial, Buf *out) {
    Chk c = {(const u8 *)m->body.p, m->body.n, 0, m->swap, (u32)m->nfds};
    if (m->bad || m->depth || m->swap || !names_ok(m) || m->body.n > MAX_MESSAGE - 65536 || !chk_all(&c, m->sig)) {
        log_msg("dbus: %s is not a message that can be sent", m->member ? m->member : "reply");
        return false;
    }
    m->serial = serial;
    Msg h = {0};
    msg_put(&h, "yyyyuu", __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__ ? 'l' : 'B', m->type, m->flags, 1, (u32)m->body.n, serial);
    msg_open_array(&h, "(yv)");
    const char *text[10] = {[F_PATH] = m->path, m->iface, m->member, m->error, NULL, m->dest, m->sender, *m->sig ? m->sig : NULL};
    u32 number[10] = {[F_REPLY] = m->reply_to, [F_FDS] = (u32)m->nfds};
    for (int i = 1; i <= F_FDS; i++) {
        char t[2] = {field_type[i]};
        if (!text[i] && !number[i]) continue;
        msg_open_struct(&h, NULL);
        if (*t == 'u') msg_put(&h, "yv", i, t, number[i]);
        else msg_put(&h, "yv", i, t, text[i]);
        msg_close(&h);
    }
    msg_close(&h);
    pad(&h, 8);
    bool ok = !h.bad;
    if (ok) buf_add(out, h.body.p, h.body.n), buf_add(out, m->body.p, m->body.n);
    buf_free(&h.body);
    return ok;
}
static bool byte_order(u8 c, bool *swap) {
    *swap = c != (__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__ ? 'l' : 'B');
    return c == 'l' || c == 'B';
}
size_t msg_size(const u8 h[16]) {
    bool swap;
    if (!byte_order(h[0], &swap) || !h[1] || h[3] != 1) return 0;
    u32 body = load32(h + 4, swap), fields = load32(h + 12, swap);
    if (fields > MAX_ARRAY || body > MAX_MESSAGE) return 0;
    size_t n = up(16 + (size_t)fields, 8) + body;
    return n <= MAX_MESSAGE ? n : 0;
}
static u32 read_fields(Msg *m, Rd r) {
    u32 fds = 0, seen = 0;
    Rd list, f, v;
    if (!rd_get(&r, "yyyyuu", NULL, NULL, NULL, NULL, NULL, &m->serial) || !m->serial || !rd_into(&r, &list)) goto bad;
    while (rd_more(&list)) {
        u8 code;
        if (!rd_into(&list, &f) || !rd_get(&f, "y", &code) || !rd_into(&f, &v)) goto bad;
        if (!code) goto bad;
        if (code > F_FDS) continue; // from a later version: to be ignored
        if (rd_type(&v) != field_type[code] || v.sig_end - v.sig != 1 || seen >> code & 1) goto bad;
        seen |= 1u << code;
        const char *s = NULL;
        u32 number = 0;
        char t[2] = {field_type[code]};
        if (!(*t == 'u' ? rd_get(&v, t, &number) : rd_get(&v, t, &s))) goto bad;
        switch (code) {
        case F_PATH: m->path = xstrdup(s); break;
        case F_IFACE: m->iface = xstrdup(s); break;
        case F_MEMBER: m->member = xstrdup(s); break;
        case F_ERROR: m->error = xstrdup(s); break;
        case F_REPLY: m->reply_to = number; break;
        case F_DEST: m->dest = xstrdup(s); break;
        case F_SENDER: m->sender = xstrdup(s); break;
        case F_SIG: snprintf(m->sig, sizeof m->sig, "%s", s); break;
        case F_FDS: fds = number; break;
        }
    }
    if (names_ok(m)) return fds;
bad:
    m->bad = true;
    return 0;
}
// The header, seen as a body of its own
static bool read_header(Msg *m, const u8 *p, size_t n, size_t *head, u32 *fds) {
    if (n < 16 || msg_size(p) != n || !byte_order(p[0], &m->swap)) return false;
    size_t fields = 16 + (size_t)load32(p + 12, m->swap);
    Chk c = {p, fields, 0, m->swap, 0};
    Msg view = {.sig = "yyyyuua(yv)", .body = {.p = (char *)p, .n = fields}, .swap = m->swap};
    if (!chk_all(&c, view.sig)) return false;
    c.n = n;
    if (!chk_pad(&c, 8)) return false;
    m->type = p[1];
    m->flags = p[2];
    *head = c.at;
    *fds = read_fields(m, msg_read(&view));
    return !m->bad && *fds <= 253;
}
Msg *msg_decode(const u8 *p, size_t n) {
    Msg *m = msg_new(0);
    size_t head;
    u32 fds;
    if (!read_header(m, p, n, &head, &fds)) goto bad;
    buf_add(&m->body, p + head, n - head);
    Chk c = {(const u8 *)m->body.p, m->body.n, 0, m->swap, fds};
    if (!chk_all(&c, m->sig)) goto bad;
    m->fds = xmalloc(sizeof(int) * (size_t)fds);
    for (m->nfds = 0; m->nfds < (int)fds; m->nfds++) m->fds[m->nfds] = -1;
    return m;
bad:
    msg_free(m);
    return NULL;
}
