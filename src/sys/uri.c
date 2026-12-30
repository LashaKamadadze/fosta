// file:// addresses, file names and the user's folders.
#include "sys/parts.h"
#include <unistd.h>

char *uri_to_path(const char *uri) {
    if (!str_istarts(uri, "file://")) return NULL;
    const char *p = uri + 7, *slash = strchr(p, '/');
    if (!slash) return NULL;
    char host[256];
    size_t n = (size_t)(slash - p);
    if (n >= sizeof host) return NULL;
    memcpy(host, p, n);
    host[n] = 0;
    char ours[256] = "";
    gethostname(ours, sizeof ours - 1);
    if (n && !str_ieq(host, "localhost") && !str_ieq(host, ours)) return NULL;
    Buf b = {0};
    for (p = slash; *p && *p != '?' && *p != '#'; p++) {
        int c = (u8)*p;
        if (c == '%') {
            int hi = hex_value(p[1]), lo = hi < 0 ? -1 : hex_value(p[2]);
            c = lo < 0 ? 0 : hi << 4 | lo;
            p += 2 * (lo >= 0);
        }
        if (!c) { buf_free(&b); return NULL; }
        buf_ch(&b, (char)c);
    }
    return b.p;
}
char *path_to_uri(const char *path) {
    Buf b = {0};
    buf_str(&b, "file://");
    for (const char *p = path; *p; p++) {
        u8 c = (u8)*p;
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || strchr("/-_.~", c)) buf_ch(&b, *p);
        else buf_fmt(&b, "%%%02X", c);
    }
    return b.p;
}
// The name comes from a stranger's letter: no path, nothing hidden, nothing that writes backwards
void file_name_clean(const char *name, Buf *out) {
    size_t start = out->n;
    for (const char *p = name ? name : "", *end = p + strlen(p); p < end && out->n - start < 200;) {
        u32 c = utf8_next(&p, end);
        if (c == '/' || c == '\\' || c == ':') c = '_';
        if (c < 32 || (c >= 127 && c < 160) || c == 0x200E || c == 0x200F || (c >= 0x202A && c <= 0x202E) || (c >= 0x2066 && c <= 0x2069)) continue;
        if (out->n == start && (c == '.' || c == ' ')) continue;
        buf_utf8(out, c);
    }
    while (out->n > start && (out->p[out->n - 1] == ' ' || out->p[out->n - 1] == '.')) out->p[--out->n] = 0;
    if (out->n == start) buf_str(out, "file");
}
