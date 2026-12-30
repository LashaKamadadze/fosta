// Messages, taken apart. Nothing here refuses: whatever comes in, something
// readable comes out.
#include "pim/mime_code.h"

enum { MAX_DEPTH = 40, MAX_MESSAGES = 8, MAX_PARTS = 4000 };
// Every node may own a copy of the bytes that raw points into
typedef struct { Mime m; char *own; size_t own_n; } Node;
typedef struct { int parts, depth, messages; } Limits;

static Mime *parse(const char *p, size_t n, const char *fallback, Limits *l, char *own);

// ── Lines and headers ───────────────────────────────────────────
static const char *line_end(const char *p, const char *end) {
    const char *nl = memchr(p, '\n', (size_t)(end - p));
    return nl ? nl + 1 : end;
}
static bool blank_line(const char *p, const char *end) {
    for (; p < end; p++) if (*p != ' ' && *p != '\t' && *p != '\r' && *p != '\n') return false;
    return true;
}
static bool field_line(const char *p, const char *end) {
    const char *s = p;
    while (s < end && (u8)*s > 32 && *s != ':' && (u8)*s < 127) s++;
    if (s == p || s - p > 200) return false;
    while (s < end && (*s == ' ' || *s == '\t')) s++;
    return s < end && *s == ':';
}
static const char *head_end(const char *p, const char *end) { // where the body starts; *p to there is the header
    const char *s = p;
    while (s < end) {
        const char *e = line_end(s, end);
        if (blank_line(s, e)) {
            bool spaces = *s == ' ' || *s == '\t';
            if (!spaces || e >= end || !field_line(e, line_end(e, end))) return s;
        } else if (*s == ' ' || *s == '\t') {
            if (s == p) return s;
        } else if (!field_line(s, e)) return s; // the empty line was forgotten
        s = e;
    }
    return end;
}
static char *copy_text(const char *p, size_t n) { // without NUL bytes
    char *s = xmalloc(n + 1);
    size_t k = 0;
    for (size_t i = 0; i < n; i++) if (p[i]) s[k++] = p[i];
    s[k] = 0;
    return s;
}
static void lower_ascii(char *s) { for (; s && *s; s++) if (*s >= 'A' && *s <= 'Z') *s += 32; }
static char *first_word(const char *headers, const char *name) { // "Attachment; x=y" becomes "attachment"
    char *v = mime_header(headers, name, false);
    if (!v) return NULL;
    char *s = v, *o = v;
    for (; *s && *s != ';' && *s != '('; s++) if ((u8)*s > 32 && *s != '"' && *s != '\'') *o++ = *s;
    *o = 0;
    lower_ascii(v);
    return v;
}
static char *content_type(const char *headers, const char *fallback) {
    char *t = first_word(headers, "Content-Type");
    if (t && !*t) { free(t); t = NULL; }
    if (!t) return xstrdup(fallback);
    char *slash = strchr(t, '/');
    if (slash && slash > t && slash[1]) {
        if (str_starts(t, "multipart/") || !strpbrk(t, ",=")) return t;
        t[strcspn(t, ",=")] = 0;
        return t;
    }
    const char *better = str_starts(t, "html") ? "text/html" : str_starts(t, "text") || str_starts(t, "plain") ? "text/plain"
                       : str_starts(t, "multipart") ? "multipart/mixed" : "application/octet-stream";
    free(t);
    return xstrdup(better);
}
static void safe_name(char *s) { // a file name, never a path
    if (!s) return;
    char *base = s;
    for (char *c = s; *c; c++) if ((*c == '/' || *c == '\\') && c[1]) base = c + 1;
    memmove(s, base, strlen(base) + 1);
    for (char *c = s; *c; c++) if (*c == '/' || *c == '\\') *c = '_';
    if (str_eq(s, ".") || str_eq(s, "..")) *s = '_';
}

// ── Multiparts ──────────────────────────────────────────────────
typedef struct { const char *start, *after; bool last; } Mark; // the line of a boundary; start is the end of the part before
static bool find_mark(const char *from, const char *p, const char *end, const char *b, bool strict, Mark *out) {
    size_t bn = strlen(b);
    char *pat = xmalloc(bn + 3);
    snprintf(pat, bn + 3, "--%s", b);
    bool found = false;
    while (p < end && (p = memmem(p, (size_t)(end - p), pat, bn + 2))) {
        const char *s = p, *e = p + bn + 2;
        p = e;
        if (s > from && s[-1] != '\n') continue;
        bool last = end - e >= 2 && e[0] == '-' && e[1] == '-';
        const char *rest = last ? e + 2 : e, *eol = line_end(rest, end);
        if (strict && !blank_line(rest, eol)) continue;
        if (!strict && !last && rest < eol && (u8)*rest > 32) continue;
        if (s > from) s--;                       // the line end belongs to the boundary
        while (s > from && s[-1] == '\r') s--;
        *out = (Mark){s, eol, last};
        found = true;
        break;
    }
    free(pat);
    return found;
}
static char *guess_boundary(const char *p, const char *end) { // the first line that looks like one, with a header after it
    for (int i = 0; p < end && i < 200; i++) {
        const char *e = line_end(p, end);
        if (e - p > 6 && e - p < 200 && p[0] == '-' && p[1] == '-' && e < end && field_line(e, line_end(e, end))) {
            const char *s = p + 2, *t = e;
            while (t > s && (u8)t[-1] <= 32) t--;
            if (t > s && !memchr(s, ' ', (size_t)(t - s))) return xstrndup(s, (size_t)(t - s));
        }
        p = e;
    }
    return NULL;
}
static bool split(Mime *m, const char *p, const char *end, Limits *l) {
    Mark at, next;
    bool strict = true;
    if (!m->boundary || !*m->boundary || !find_mark(p, p, end, m->boundary, true, &at)) {
        strict = false;
        if (!m->boundary || !*m->boundary || !find_mark(p, p, end, m->boundary, false, &at)) {
            char *g = guess_boundary(p, end);
            if (!g) return false;
            free(m->boundary);
            m->boundary = g;
            if (!find_mark(p, p, end, g, false, &at)) return false;
        }
    }
    const char *kind = str_eq(m->type, "multipart/digest") ? "message/rfc822" : "text/plain";
    Mime **tail = &m->child;
    while (l->parts < MAX_PARTS && at.after < end) {
        bool more = find_mark(at.after, at.after, end, m->boundary, strict, &next);
        const char *stop = more ? next.start : end;
        // After the closing line comes an epilogue, unless more parts do
        if (at.last && !more) break;
        if (!at.last || !blank_line(at.after, stop)) {
            l->depth++;
            Mime *c = parse(at.after, (size_t)(MAX(stop, at.after) - at.after), kind, l, NULL);
            l->depth--;
            *tail = c;
            tail = &c->next;
        }
        if (!more) break;
        at = next;
    }
    return m->child != NULL;
}

// ── One part ────────────────────────────────────────────────────
static void decode_body(Mime *m, const char *p, size_t n) {
    const char *e = m->encoding ? m->encoding : "";
    if (str_starts(e, "base64") || str_eq(e, "base-64") || str_eq(e, "b")) {
        bool text = str_starts(m->type, "text/");
        if (text && !mime_b64_plausible(p, n)) buf_add(&m->body, p, n); // it only says so
        else mime_b64_loose(p, n, &m->body);
    } else if (str_starts(e, "quoted") || str_eq(e, "qp") || str_eq(e, "q")) mime_qp_loose(p, n, &m->body);
    else if (strstr(e, "uue") || strstr(e, "uuencode")) mime_uu_loose(p, n, &m->body);
    else buf_add(&m->body, p, n);
}
static Mime *parse(const char *p, size_t n, const char *fallback, Limits *l, char *own) {
    Node *node = xcalloc(1, sizeof *node);
    Mime *m = &node->m;
    node->own = own;
    l->parts++;
    m->raw = p;
    m->raw_n = n;
    const char *end = p + n, *body = head_end(p, end);
    m->headers = copy_text(p, (size_t)(body - p));
    if (body < end) {
        const char *e = line_end(body, end);
        if (blank_line(body, e)) body = e;
    }
    m->type = content_type(m->headers, fallback);
    m->disposition = first_word(m->headers, "Content-Disposition");
    m->encoding = first_word(m->headers, "Content-Transfer-Encoding");
    m->charset = mime_header(m->headers, "Content-Type;charset", true);
    if (m->charset) m->charset[strcspn(m->charset, " (;,")] = 0;
    m->protocol = mime_header(m->headers, "Content-Type;protocol", true);
    m->name = mime_header(m->headers, "Content-Disposition;filename", true);
    if (!m->name || !*m->name) { free(m->name); m->name = mime_header(m->headers, "Content-Type;name", true); }
    if (m->name && !*m->name) { free(m->name); m->name = NULL; }
    safe_name(m->name);
    m->cid = mime_header(m->headers, "Content-ID", true);
    if (m->cid) {
        char *a = strchr(m->cid, '<');
        if (a) memmove(m->cid, a + 1, strlen(a));
        m->cid[strcspn(m->cid, "> ")] = 0;
        if (!*m->cid) { free(m->cid); m->cid = NULL; }
    }
    char *f = mime_header(m->headers, "Content-Type;format", true);
    m->flowed = f && str_ieq(f, "flowed") && str_eq(m->type, "text/plain");
    free(f);

    if (str_starts(m->type, "multipart/")) {
        m->boundary = mime_header(m->headers, "Content-Type;boundary", false);
        // The decoded form would lose nothing but odd characters; compare bytes as they were sent
        if (l->depth < MAX_DEPTH) {
            if (split(m, body, end, l)) return m;
            const char *e = m->encoding ? m->encoding : "";
            if ((str_starts(e, "base64") || str_starts(e, "quoted")) && !node->own) { // forbidden, but sent
                Buf b = {0};
                if (*e == 'b') mime_b64_loose(body, (size_t)(end - body), &b); else mime_qp_loose(body, (size_t)(end - body), &b);
                node->own = b.p, node->own_n = b.n;
                if (split(m, b.p, b.p + b.n, l)) return m;
                free(node->own);
                node->own = NULL;
            }
        }
        free(m->type);
        m->type = xstrdup("text/plain"); // no parts in it: show what is there
    }
    decode_body(m, body, (size_t)(end - body));
    if ((str_eq(m->type, "message/rfc822") || str_eq(m->type, "message/global")) && l->messages < MAX_MESSAGES && l->depth < MAX_DEPTH &&
        l->parts < MAX_PARTS && m->body.n) {
        l->messages++; l->depth++;
        m->child = parse(m->body.p, m->body.n, "text/plain", l, NULL);
        l->messages--; l->depth--;
    }
    return m;
}
Mime *mime_parse(const char *p, size_t n) {
    Limits l = {0};
    const char *end = p + n;
    if (n >= 3 && !memcmp(p, "\xEF\xBB\xBF", 3)) p += 3;
    while (p < end && (*p == '\n' || *p == '\r')) p++;
    if (end - p > 5 && (!memcmp(p, "From ", 5) || !memcmp(p, ">From", 5)) && !field_line(p, line_end(p, end))) p = line_end(p, end); // from an mbox
    n = (size_t)(end - p);
    char *own = mime_old_lines(p, n);
    Mime *m = parse(own, n, "text/plain", &l, own);
    ((Node *)m)->own_n = n;
    return m;
}
char *mime_old_lines(const char *p, size_t n) {
    char *own = xmalloc(n + 1);
    if (n) memcpy(own, p, n);
    own[n] = 0;
    if (!memchr(own, '\n', n)) for (size_t i = 0; i < n; i++) if (own[i] == '\r') own[i] = '\n';
    return own;
}
const char *mime_own(const Mime *m, size_t *n) { const Node *k = (const Node *)m; *n = k->own ? k->own_n : 0; return k->own; }
Mime *mime_new(char *own, size_t n) {
    Node *k = xcalloc(1, sizeof *k);
    k->own = own, k->own_n = n;
    return &k->m;
}
void mime_free(Mime *m) {
    while (m) {
        Mime *next = m->next;
        mime_free(m->child);
        free(m->type); free(m->name); free(m->cid); free(m->charset); free(m->disposition); free(m->encoding);
        free(m->protocol); free(m->boundary); free(m->headers);
        buf_free(&m->body);
        free(((Node *)m)->own);
        free(m);
        m = next;
    }
}
static const Mime *walk(const Mime *m, int *index) {
    for (; m; m = m->next) {
        if ((*index)-- == 0) return m;
        const Mime *r = walk(m->child, index);
        if (r) return r;
    }
    return NULL;
}
const Mime *mime_part(const Mime *m, int index) { return index < 0 ? NULL : walk(m, &index); }

// ── File types ──────────────────────────────────────────────────
static const char *const kinds[][2] = {
    {".pdf", "application/pdf"}, {".jpg", "image/jpeg"}, {".jpeg", "image/jpeg"}, {".png", "image/png"}, {".gif", "image/gif"}, {".webp", "image/webp"},
    {".svg", "image/svg+xml"}, {".bmp", "image/bmp"}, {".heic", "image/heic"}, {".tif", "image/tiff"}, {".tiff", "image/tiff"}, {".txt", "text/plain"}, {".log", "text/plain"},
    {".html", "text/html"}, {".htm", "text/html"}, {".css", "text/css"}, {".csv", "text/csv"}, {".md", "text/markdown"}, {".ics", "text/calendar"}, {".vcf", "text/vcard"},
    {".eml", "message/rfc822"}, {".json", "application/json"}, {".xml", "application/xml"}, {".zip", "application/zip"}, {".gz", "application/gzip"},
    {".tar", "application/x-tar"}, {".7z", "application/x-7z-compressed"}, {".rar", "application/vnd.rar"}, {".rtf", "application/rtf"},
    {".doc", "application/msword"}, {".docx", "application/vnd.openxmlformats-officedocument.wordprocessingml.document"},
    {".xls", "application/vnd.ms-excel"}, {".xlsx", "application/vnd.openxmlformats-officedocument.spreadsheetml.sheet"},
    {".ppt", "application/vnd.ms-powerpoint"}, {".pptx", "application/vnd.openxmlformats-officedocument.presentationml.presentation"},
    {".odt", "application/vnd.oasis.opendocument.text"}, {".ods", "application/vnd.oasis.opendocument.spreadsheet"}, {".odp", "application/vnd.oasis.opendocument.presentation"},
    {".epub", "application/epub+zip"}, {".mp3", "audio/mpeg"}, {".m4a", "audio/mp4"}, {".ogg", "audio/ogg"}, {".opus", "audio/ogg"}, {".wav", "audio/wav"}, {".flac", "audio/flac"},
    {".mp4", "video/mp4"}, {".mov", "video/quicktime"}, {".webm", "video/webm"}, {".mkv", "video/x-matroska"}, {".avi", "video/x-msvideo"},
    {".asc", "application/pgp-signature"}, {".p7s", "application/pkcs7-signature"}, {".p7m", "application/pkcs7-mime"}, {".dat", "application/ms-tnef"}};
const char *mime_type_of(const char *file) {
    const char *dot = file ? strrchr(file, '.') : NULL;
    for (int i = 0; dot && i < COUNT(kinds) - 4; i++) if (str_ieq(dot, kinds[i][0])) return kinds[i][1];
    return NULL;
}
const char *mime_ending_of(const char *type) {
    for (int i = 0; i < COUNT(kinds); i++) if (str_ieq(type, kinds[i][1])) return kinds[i][0];
    return "";
}

// ── Into the model ──────────────────────────────────────────────
typedef Vec(const Mime *) Parts;
static bool is_media(const Mime *m) { return str_starts(m->type, "image/") || str_starts(m->type, "audio/") || str_starts(m->type, "video/"); }
static bool is_text(const Mime *m) { return str_eq(m->type, "text/plain") || str_eq(m->type, "text/html"); }
static bool is_signature(const Mime *m) {
    return str_eq(m->type, "application/pgp-signature") || str_eq(m->type, "application/pkcs7-signature") || str_eq(m->type, "application/x-pkcs7-signature");
}
// What is shown and what is attached: the algorithm of RFC 8621, section 4.1.4
static void sort_parts(const Mime *m, const char *multi, bool in_alt, Parts *html, Parts *text, Parts *files) {
    int html0 = html ? html->n : 0, text0 = text ? text->n : 0;
    bool alt = str_eq(multi, "alternative"), rel = str_eq(multi, "related");
    for (int i = 0; m; m = m->next, i++) {
        if (str_starts(m->type, "multipart/")) {
            sort_parts(m->child, m->type + 10, in_alt || alt, html, text, files);
            continue;
        }
        if (str_eq(multi, "signed") && i && is_signature(m)) continue;
        if (alt && str_eq(m->type, "text/x-amp-html") && !str_eq(m->disposition, "attachment")) continue; // the same letter once more, for Google: no file
        bool shown = !str_eq(m->disposition, "attachment") && (is_text(m) || is_media(m)) && (!i || (!rel && (is_media(m) || !m->name)));
        if (!shown) { vec_push(files, m); continue; }
        if (alt) {
            if (str_eq(m->type, "text/plain")) { if (text) vec_push(text, m); }
            else if (str_eq(m->type, "text/html")) { if (html) vec_push(html, m); }
            else vec_push(files, m);
            continue;
        }
        if (in_alt) {
            if (str_eq(m->type, "text/plain")) html = NULL;
            if (str_eq(m->type, "text/html")) text = NULL;
        }
        if (text) vec_push(text, m);
        if (html) vec_push(html, m);
        if ((!text || !html) && is_media(m)) vec_push(files, m);
    }
    if (alt && text && html) { // only one of the two was there: it serves as both
        if (text->n == text0) for (int i = html0; i < html->n; i++) vec_push(text, html->v[i]);
        else if (html->n == html0) for (int i = text0; i < text->n; i++) vec_push(html, text->v[i]);
    }
}
static bool count_to(const Mime *m, const Mime *want, int *n) {
    for (; m; m = m->next, ++*n) {
        if (m == want) return true;
        if (m->child) { ++*n; if (count_to(m->child, want, n)) return true; --*n; }
    }
    return false;
}
static int part_number(const Mime *root, const Mime *want) {
    int n = 0;
    return count_to(root, want, &n) ? n : -1;
}
static char *sniff_charset(const Buf *b) { // <meta charset=…>
    char head[2049];
    size_t n = MIN(b->n, 2048);
    for (size_t i = 0; i < n; i++) head[i] = b->p[i] ? b->p[i] : ' ';
    head[n] = 0;
    for (const char *s = head; (s = strcasestr(s, "charset")); ) {
        s += 7;
        s += strspn(s, " \t\r\n");
        if (*s != '=') continue;
        s += 1 + strspn(s + 1, " \t\r\n\"'");
        size_t k = strcspn(s, " \t\r\n\"'/>;");
        if (k && k < 40) return xstrndup(s, k);
    }
    return NULL;
}
static void part_text(const Mime *m, Buf *out) {
    const char *cs = m->charset;
    char *meta = NULL;
    if ((!cs || !*cs || str_ieq(cs, "us-ascii")) && str_eq(m->type, "text/html")) cs = meta = sniff_charset(&m->body);
    Buf b = {0};
    if (meta && str_istarts(meta, "utf-16")) cs = NULL; // it could not have been read
    charset_to_utf8(cs, m->body.p, m->body.n, &b);
    // Text that is UTF-8 through and through is UTF-8, whatever Latin set it claims to be
    if (cs && (str_istarts(cs, "iso-8859") || str_istarts(cs, "windows-125") || str_istarts(cs, "latin"))) {
        Buf u = {0};
        size_t high = 0;
        for (size_t i = 0; i < m->body.n; i++) high += (u8)m->body.p[i] >= 0x80;
        charset_to_utf8("utf-8", m->body.p, m->body.n, &u);
        if (high && u.n == m->body.n && !memcmp(u.p, m->body.p, u.n)) { Buf t = b; b = u; u = t; }
        buf_free(&u);
    }
    for (size_t i = 0; i < b.n; i++) { // CRLF to LF; other control characters go
        char c = b.p[i];
        if (c == '\r') { if (i + 1 >= b.n || b.p[i + 1] != '\n') buf_ch(out, '\n'); }
        else if ((u8)c >= 32 || c == '\n' || c == '\t') {
            size_t k = i + 1;
            while (k < b.n && ((u8)b.p[k] >= 32 || b.p[k] == '\n')) k++;
            buf_add(out, b.p + i, k - i);
            i = k - 1;
        }
    }
    free(meta);
    buf_free(&b);
}
static size_t quote_depth(const char *s, size_t n) { size_t d = 0; while (d < n && s[d] == '>') d++; return d; }
static void join_flowed(Buf *t) { // DelSp=yes: the space at the end of a soft line is not part of the text
    Buf out = {0};
    buf_add(&out, "", 0);
    size_t open = SIZE_MAX; // quote depth of the soft line before
    for (size_t i = 0; i < t->n;) {
        const char *s = t->p + i, *nl = memchr(s, '\n', t->n - i);
        size_t n = nl ? (size_t)(nl - s) : t->n - i, d = quote_depth(s, n);
        bool sig = n - d >= 3 && !memcmp(s + n - 3, "-- ", 3) && n - d <= 4;
        bool soft = n > d && s[n - 1] == ' ' && !sig;
        size_t skip = 0;
        if (open == d && !sig) { skip = d; if (skip < n && s[skip] == ' ') skip++; }
        else if (open != SIZE_MAX) buf_ch(&out, '\n');
        buf_add(&out, s + skip, n > skip ? n - skip - soft : 0);
        open = soft ? d : SIZE_MAX;
        if (!soft && nl) buf_ch(&out, '\n');
        i += n + 1;
    }
    buf_free(t);
    *t = out;
}
static void add_escaped(const char *s, size_t n, Buf *out) {
    for (size_t i = 0; i < n; i++) {
        if (s[i] == '&') buf_str(out, "&amp;");
        else if (s[i] == '<') buf_str(out, "&lt;");
        else if (s[i] == '>') buf_str(out, "&gt;");
        else buf_ch(out, s[i]);
    }
}
static char *header_id_list(const char *headers, const char *name, bool one) { // bare ids, a space between
    char *v = mime_header(headers, name, false);
    if (!v) return NULL;
    Buf b = {0};
    buf_add(&b, "", 0);
    for (char *s = v; *s;) {
        s += strspn(s, " \t<>,;");
        size_t n = strcspn(s, " \t<>,;");
        if (n && (memchr(s, '@', n) || one || strchr(v, '<'))) {
            if (b.n) buf_ch(&b, ' ');
            for (size_t i = 0; i < n; i++) if ((u8)s[i] > 32 && s[i] != 127) buf_ch(&b, s[i]);
            if (one) break;
        }
        s += n;
    }
    free(v);
    if (!b.n) { buf_free(&b); return NULL; }
    Buf u = {0};
    charset_to_utf8(NULL, b.p, b.n, &u);
    buf_free(&b);
    return u.p;
}
static void read_addrs(const char *headers, const char *name, Addrs *out) {
    char *v = mime_header(headers, name, false);
    mime_addrs(v, out);
    free(v);
}
static int auth_result(const char *v, const char *method) {
    size_t n = strlen(method);
    int r = 0;
    for (const char *s = v; (s = strcasestr(s, method)); s += n) {
        if ((s > v && ((u8)s[-1] > 32 && s[-1] != ';')) || s[n] != '=') continue;
        const char *w = s + n + 1;
        if (str_istarts(w, "pass")) return 1;
        if (str_istarts(w, "fail") || str_istarts(w, "softfail") || str_istarts(w, "hardfail") || str_istarts(w, "permerror")) r = 2;
    }
    return r;
}
static void read_flags(const char *h, Email *out) {
    char *v;
    if ((v = mime_header(h, "Importance", false))) { if (str_istarts(v, "high")) out->flags |= F_IMPORTANT; free(v); }
    if ((v = mime_header(h, "X-Priority", false))) { if (*v == '1' || *v == '2') out->flags |= F_IMPORTANT; free(v); }
    if ((v = mime_header(h, "Priority", false))) { if (str_istarts(v, "urgent")) out->flags |= F_IMPORTANT; free(v); }
    if ((v = mime_header(h, "Disposition-Notification-To", false))) { out->flags |= F_MDN_ASKED; free(v); }
    if ((v = mime_header(h, "Precedence", false))) { if (str_istarts(v, "bulk") || str_istarts(v, "list")) out->flags |= F_BULK; free(v); }
    if ((v = mime_header(h, "Auto-Submitted", false))) { if (!str_istarts(v, "no")) out->flags |= F_NOTICE; free(v); }
    if (out->list_id || out->list_unsub) out->flags |= F_BULK;
    if (out->from.n && !(out->flags & F_NOTICE)) {
        static const char *const robots[] = {"noreply", "no-reply", "no_reply", "donotreply", "do-not-reply", "notification", "notify", "alert", "mailer-daemon", "postmaster"};
        for (int i = 0; i < COUNT(robots); i++) if (str_istarts(out->from.v[0].email, robots[i])) out->flags |= F_NOTICE;
    }
    // mbox files keep the state in the message
    if ((v = mime_header(h, "Status", false))) { if (strchr(v, 'R') && strlen(v) <= 4) out->flags |= F_SEEN; free(v); }
    if ((v = mime_header(h, "X-Status", false))) { if (strchr(v, 'F')) out->flags |= F_STAR; if (strchr(v, 'A')) out->flags |= F_ANSWERED; free(v); }
}
static void add_file(const Mime *root, const Mime *m, const char *cid, Email *out) {
    Attachment a = {0};
    int n = part_number(root, m);
    char t[32];
    snprintf(t, sizeof t, "%d", n);
    a.part = xstrdup(t);
    snprintf(t, sizeof t, "part:%d", n);
    a.blob = xstrdup(t);
    a.size = m->body.n;
    a.cid = cid ? xstrdup(cid) : m->cid ? xstrdup(m->cid) : NULL;
    a.name = m->name ? xstrdup(m->name) : NULL;
    if (!a.name) {
        char *subject = m->child ? mime_header(m->child->headers, "Subject", true) : NULL;
        Buf b = {0};
        buf_str(&b, subject && *subject ? subject : str_eq(m->type, "text/calendar") ? "invitation" : is_media(m) ? "picture" : "attachment");
        if (b.n > 120) { b.n = (size_t)utf8_prev(b.p, 121); b.p[b.n] = 0; }
        for (size_t i = 0; i < b.n; i++) if (b.p[i] == '/' || b.p[i] == '\\') b.p[i] = '-';
        buf_str(&b, mime_ending_of(m->type));
        a.name = b.p;
        free(subject);
    }
    const char *better = str_eq(m->type, "application/octet-stream") ? mime_type_of(a.name) : NULL;
    a.type = xstrdup(better ? better : m->type);
    a.inline_ = cid != NULL || (a.cid && out->html && out->files.n < 200 && strstr(out->html, a.cid));
    if (!a.inline_) out->flags |= F_ATTACH;
    if (str_eq(m->type, "text/calendar") || str_eq(m->type, "application/ics")) out->flags |= F_INVITE;
    vec_push(&out->files, a);
}
static char *make_preview(const Email *e) {
    Buf plain = {0}, b = {0};
    buf_add(&b, "", 0);
    if (e->text) buf_str(&plain, e->text);
    else if (e->html) html_words(e->html, strlen(e->html), &plain);
    for (int pass = 0; pass < 2 && !b.n; pass++) { // quotations only if there is nothing else
        for (const char *s = plain.p; s && *s && b.n < 240;) {
            size_t n = strcspn(s, "\n");
            bool skip = !pass && (*s == '>' || (n >= 3 && strspn(s, "-_=*~ ") >= n));
            if (n == 3 && !memcmp(s, "-- ", 3)) break;
            if (!skip) {
                for (const char *c = s, *end = s + n; c < end && b.n < 240;) {
                    const char *was = c;
                    u32 cp = utf8_next(&c, end);
                    if (cp == 0x200B || cp == 0x200C || cp == 0x034F || cp == 0xAD || cp == 0xFEFF) continue; // the padding of newsletters
                    if (cp_is_space(cp)) { if (b.n && b.p[b.n - 1] != ' ') buf_ch(&b, ' '); }
                    else buf_add(&b, was, (size_t)(c - was));
                }
                if (b.n && b.p[b.n - 1] != ' ') buf_ch(&b, ' ');
            }
            s += n + (s[n] == '\n');
        }
    }
    while (b.n && b.p[b.n - 1] == ' ') b.p[--b.n] = 0;
    buf_free(&plain);
    return b.p;
}
void mime_to_email(const Mime *m, Email *out) {
    const char *h = m->headers;
    read_addrs(h, "From", &out->from);
    if (!out->from.n) read_addrs(h, "Sender", &out->from);
    read_addrs(h, "To", &out->to);
    read_addrs(h, "Cc", &out->cc);
    read_addrs(h, "Bcc", &out->bcc);
    read_addrs(h, "Reply-To", &out->reply_to);
    out->subject = mime_header(h, "Subject", true);
    if (!out->subject) out->subject = xstrdup("");
    char *v = mime_header(h, "Date", false);
    out->sent = mime_date(v);
    free(v);
    if ((v = mime_header(h, "Received", false))) {
        char *semi = strrchr(v, ';');
        if (semi) out->date = mime_date(semi + 1);
        free(v);
    }
    if (!out->date) out->date = out->sent;
    if (!out->sent) out->sent = out->date;
    out->size = m->raw_n;
    out->message_id = header_id_list(h, "Message-ID", true);
    out->in_reply_to = header_id_list(h, "In-Reply-To", false);
    out->references = header_id_list(h, "References", false);
    out->headers = xstrdup(h);
    out->list_unsub = mime_header(h, "List-Unsubscribe", true);
    out->list_unsub_post = mime_header(h, "List-Unsubscribe-Post", true);
    out->list_id = mime_header(h, "List-Id", true);
    if ((v = mime_header(h, "Authentication-Results", false))) {
        out->spf = auth_result(v, "spf");
        out->dkim = auth_result(v, "dkim");
        out->dmarc = auth_result(v, "dmarc");
        free(v);
    }
    read_flags(h, out);

    Parts html = {0}, text = {0}, files = {0};
    if (str_starts(m->type, "multipart/")) sort_parts(m->child, m->type + 10, false, &html, &text, &files);
    else { // only this one, whatever may follow it
        Mime one = *m;
        one.next = NULL;
        sort_parts(&one, "mixed", false, &html, &text, &files);
        for (int i = 0; i < html.n; i++) html.v[i] = m;
        for (int i = 0; i < text.n; i++) text.v[i] = m;
        for (int i = 0; i < files.n; i++) files.v[i] = m;
    }
    bool has_html = false, has_text = false;
    for (int i = 0; i < html.n; i++) has_html |= str_eq(html.v[i]->type, "text/html");
    for (int i = 0; i < text.n; i++) has_text |= str_eq(text.v[i]->type, "text/plain");
    Buf b = {0};
    if (has_html) {
        buf_add(&b, "", 0);
        for (int i = 0; i < html.n; i++) {
            const Mime *p = html.v[i];
            Buf t = {0};
            if (str_eq(p->type, "text/html")) part_text(p, &b);
            else if (str_eq(p->type, "text/plain")) {
                part_text(p, &t);
                if (t.n) {
                    buf_str(&b, "<div style=\"white-space:pre-wrap\">");
                    add_escaped(t.p, t.n, &b);
                    buf_str(&b, "</div>");
                }
            } else if (str_starts(p->type, "image/")) {
                char cid[48];
                snprintf(cid, sizeof cid, "part%d@inline", part_number(m, p));
                const char *id = p->cid ? p->cid : cid;
                if (!strpbrk(id, "\"<>&")) buf_fmt(&b, "<div><img src=\"cid:%s\"></div>", id);
            }
            buf_free(&t);
        }
        out->html = b.p;
    }
    b = (Buf){0};
    if (has_text) {
        buf_add(&b, "", 0);
        out->flowed = true;
        for (int i = 0; i < text.n; i++) {
            const Mime *p = text.v[i];
            if (!str_eq(p->type, "text/plain")) continue;
            if (b.n && b.p[b.n - 1] != '\n') buf_ch(&b, '\n');
            Buf t = {0};
            part_text(p, &t);
            char *d = p->flowed ? mime_header(p->headers, "Content-Type;delsp", true) : NULL;
            if (d && str_ieq(d, "yes")) join_flowed(&t);
            free(d);
            buf_add(&b, t.p, t.n);
            buf_free(&t);
            if (!p->flowed) out->flowed = false;
        }
        out->text = b.p;
    }
    if (!out->html && !out->text) out->text = xstrdup("");
    // Pictures shown in the text, then everything attached
    const Parts *shown = has_html ? &html : &text;
    for (int i = 0; i < shown->n; i++) {
        const Mime *p = shown->v[i];
        if (!is_media(p)) continue;
        bool twice = false;
        for (int k = 0; k < files.n; k++) twice |= files.v[k] == p;
        if (twice) continue;
        char cid[48];
        snprintf(cid, sizeof cid, "part%d@inline", part_number(m, p));
        add_file(m, p, has_html && str_starts(p->type, "image/") ? (p->cid ? p->cid : cid) : NULL, out);
    }
    for (int i = 0; i < files.n; i++) add_file(m, files.v[i], NULL, out);
    vec_free(&html); vec_free(&text); vec_free(&files);

    if (str_eq(m->type, "multipart/signed")) out->flags |= F_SIGNED;
    if (str_eq(m->type, "multipart/encrypted")) out->flags |= F_ENCRYPTED;
    if (str_eq(m->type, "application/pkcs7-mime") || str_eq(m->type, "application/x-pkcs7-mime")) {
        v = mime_header(h, "Content-Type;smime-type", true);
        out->flags |= v && str_istarts(v, "signed") ? F_SIGNED : F_ENCRYPTED;
        free(v);
    }
    if (out->text && strstr(out->text, "-----BEGIN PGP MESSAGE-----")) out->flags |= F_ENCRYPTED;
    if (out->text && strstr(out->text, "-----BEGIN PGP SIGNED MESSAGE-----")) out->flags |= F_SIGNED;
    out->preview = make_preview(out);
    out->body = BODY_READY;
}
