// Transfer encodings, forgiving when reading and exact when writing.
#include "pim/mime_code.h"

static int b64(u8 c) {
    return c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 : c >= '0' && c <= '9' ? c - '0' + 52
         : c == '+' || c == '-' ? 62 : c == '/' || c == '_' ? 63 : -1;
}

void mime_b64_loose(const char *p, size_t n, Buf *out) {
    u32 bits = 0;
    int have = 0;
    if (!out->p) buf_add(out, "", 0);
    char tmp[3072];
    size_t t = 0;
    for (size_t i = 0; i < n; i++) {
        int v = b64((u8)p[i]);
        if (v >= 0) {
            bits = bits << 6 | (u32)v;
            if (++have == 4) {
                if (t + 3 > sizeof tmp) { buf_add(out, tmp, t); t = 0; }
                tmp[t++] = (char)(bits >> 16); tmp[t++] = (char)(bits >> 8); tmp[t++] = (char)bits;
                bits = 0; have = 0;
            }
            continue;
        }
        if (p[i] != '=') continue; // damage and line ends
        buf_add(out, tmp, t);
        t = 0;
        if (have >= 2) buf_ch(out, (char)(bits >> (have == 2 ? 4 : 10)));
        if (have == 3) buf_ch(out, (char)(bits >> 2));
        bits = 0; have = 0;
        while (i + 1 < n && (p[i + 1] == '=' || p[i + 1] == '\r' || p[i + 1] == '\n' || p[i + 1] == ' ')) i++;
        // Another piece may follow, but so may the footer of a mailing list
        size_t k = i + 1;
        while (k < n && k < i + 61 && b64((u8)p[k]) >= 0) k++;
        if (k < n && k < i + 61 && !strchr("=\r\n", p[k])) break;
        if (i + 1 < n && (p[i + 1] == '_' || p[i + 1] == '-')) break;
    }
    buf_add(out, tmp, t);
    if (have >= 2) buf_ch(out, (char)(bits >> (have == 2 ? 4 : 10)));
    if (have == 3) buf_ch(out, (char)(bits >> 2));
}
bool mime_b64_plausible(const char *p, size_t n) { // by its first line; a footer may follow
    while (n && (u8)*p <= 32) p++, n--;
    const char *nl = memchr(p, '\n', n);
    size_t line = nl ? (size_t)(nl - p) : n, good = 0, bad = 0;
    while (line && (u8)p[line - 1] <= 32) line--;
    for (size_t i = 0; i < line; i++) {
        if (b64((u8)p[i]) >= 0 || p[i] == '=') good++;
        else bad++;
    }
    bool rest = false;
    for (size_t i = line; i < n && !rest; i++) rest = (u8)p[i] > 32;
    if (!bad && !rest && good % 4 && p[line - 1] != '=') return false; // a word alone
    return bad * 8 <= good || !line;
}
void mime_qp_loose(const char *p, size_t n, Buf *out) {
    if (!out->p) buf_add(out, "", 0);
    size_t from = 0;
    for (size_t i = 0; i < n;) {
        if (p[i] != '=') { i++; continue; }
        buf_add(out, p + from, i - from);
        size_t k = i + 1;
        while (k < n && (p[k] == ' ' || p[k] == '\t')) k++;
        if (k >= n) return;
        if (p[k] == '\r' || p[k] == '\n') { // the line goes on
            while (k < n && p[k] == '\r') k++;
            if (k < n && p[k] == '\n') k++;
            i = from = k;
        } else if (i + 2 < n && hex_value(p[i + 1]) >= 0 && hex_value(p[i + 2]) >= 0) {
            buf_ch(out, (char)(hex_value(p[i + 1]) << 4 | hex_value(p[i + 2])));
            i = from = i + 3;
        } else { // damaged: as it stands
            from = i;
            i++;
        }
    }
    buf_add(out, p + from, n - from);
}
void mime_uu_loose(const char *p, size_t n, Buf *out) {
    const char *end = p + n;
    if (!out->p) buf_add(out, "", 0);
    bool in = false;
    while (p < end) {
        const char *nl = memchr(p, '\n', (size_t)(end - p)), *stop = nl ? nl : end;
        if (!in) in = stop - p > 6 && !memcmp(p, "begin ", 6);
        else if (stop - p >= 3 && !memcmp(p, "end", 3)) return;
        else if (p < stop) {
            int want = (p[0] - 32) & 63;
            for (const char *s = p + 1; want > 0 && s < stop; s += 4) {
                int v[4];
                for (int i = 0; i < 4; i++) v[i] = s + i < stop ? (s[i] - 32) & 63 : 0;
                char o[3] = {(char)(v[0] << 2 | v[1] >> 4), (char)(v[1] << 4 | v[2] >> 2), (char)(v[2] << 6 | v[3])};
                buf_add(out, o, (size_t)MIN(want, 3));
                want -= 3;
            }
        }
        p = nl ? nl + 1 : end;
    }
}

void mime_b64_lines(const void *data, size_t n, const char *eol, Buf *out) {
    static const char *const a = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    const u8 *p = data;
    for (size_t i = 0; i < n; i += 57) {
        char line[80];
        int k = 0;
        for (size_t j = i; j < n && j < i + 57; j += 3) {
            size_t left = n - j;
            u32 v = (u32)p[j] << 16 | (left > 1 ? (u32)p[j + 1] << 8 : 0) | (left > 2 ? p[j + 2] : 0);
            line[k++] = a[v >> 18];
            line[k++] = a[v >> 12 & 63];
            line[k++] = left > 1 ? a[v >> 6 & 63] : '=';
            line[k++] = left > 2 ? a[v & 63] : '=';
        }
        buf_add(out, line, (size_t)k);
        buf_str(out, eol);
    }
}
void mime_qp_lines(const char *p, size_t n, Buf *out) {
    int col = 0;
    for (size_t i = 0; i < n; i++) {
        u8 c = (u8)p[i];
        if (c == '\r' && i + 1 < n && p[i + 1] == '\n') continue;
        if (c == '\n') { buf_str(out, "\r\n"); col = 0; continue; }
        bool last = i + 1 >= n || p[i + 1] == '\n' || p[i + 1] == '\r';
        bool plain = (c > 32 && c < 127 && c != '=') || ((c == ' ' || c == '\t') && !last);
        if (!col && plain) { // lines a mail server might take for its own
            if (c == '.' && last) plain = false;
            if (c == 'F' && n - i >= 5 && !memcmp(p + i, "From ", 5)) plain = false;
        }
        int w = plain ? 1 : 3;
        // A character of several bytes stays on one line
        int whole = w;
        if (c >= 0xC0) for (size_t k = i + 1; k < n && ((u8)p[k] & 0xC0) == 0x80 && whole < 12; k++) whole += 3;
        if (col + whole > (last ? 76 : 75)) {
            buf_str(out, "=\r\n");
            col = 0;
        }
        if (plain) buf_ch(out, (char)c);
        else buf_fmt(out, "=%02X", c);
        col += w;
    }
    if (col) buf_str(out, "\r\n");
}

// ── Fields that do not go along ─────────────────────────────────
void mime_field_drop(Buf *headers, const char *field) { // with the lines that go on with it
    Buf kept = {0};
    bool gone = false;
    size_t n = strlen(field);
    buf_add(&kept, "", 0);
    for (const char *p = headers->p, *end = p + headers->n, *e; p < end; p = e) {
        e = memchr(p, '\n', (size_t)(end - p));
        e = e ? e + 1 : end;
        if (*p != ' ' && *p != '\t') gone = (size_t)(e - p) > n && !strncasecmp(p, field, n) && p[n + strspn(p + n, " \t")] == ':';
        if (!gone) buf_add(&kept, p, (size_t)(e - p));
    }
    buf_free(headers);
    *headers = kept;
}
void mime_drop_bcc(Buf *msg) {
    const char *p = msg->p, *end = p + msg->n;
    while (p < end && *p != '\r' && *p != '\n') { p = memchr(p, '\n', (size_t)(end - p)); p = p ? p + 1 : end; }
    if (!msg->n) return;
    Buf head = {0};
    const size_t at = (size_t)(p - msg->p);
    buf_add(&head, msg->p, at);
    mime_field_drop(&head, "Bcc"), mime_field_drop(&head, "Resent-Bcc");
    if (head.n < at) {
        buf_add(&head, p, msg->n - at);
        buf_free(msg);
        *msg = head;
    } else buf_free(&head);
}

// ── format=flowed (RFC 3676) ────────────────────────────────────
static size_t quote_depth(const char *s, size_t n) { size_t d = 0; while (d < n && s[d] == '>') d++; return d; }
void mime_join_delsp(Buf *t) { // the space at the end of a soft line is not part of the text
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
char *mime_unflow(const char *text) { // every paragraph on one line, and nothing that is there for the transport only
    Buf out = {0};
    buf_str(&out, "");
    size_t open = SIZE_MAX;
    for (const char *s = text, *nl; *s; s = *nl ? nl + 1 : nl) {
        nl = strchrnul(s, '\n');
        size_t n = (size_t)(nl - s), d = quote_depth(s, n);
        s += d, n -= d;
        if (n && *s == ' ') s++, n--; // stuffed
        const bool sig = n == 3 && !memcmp(s, "-- ", 3), soft = n && s[n - 1] == ' ' && !sig;
        if (open != SIZE_MAX && (open != d || sig)) buf_ch(&out, '\n'), open = SIZE_MAX; // it went on in nothing
        if (open == SIZE_MAX) {
            for (size_t i = 0; i < d; i++) buf_ch(&out, '>');
            if (d && n) buf_ch(&out, ' ');
        }
        buf_add(&out, s, n);
        open = soft && *nl ? d : SIZE_MAX;
        if (!soft && *nl) buf_ch(&out, '\n');
    }
    return out.p;
}
