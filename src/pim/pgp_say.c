#include "pim/pgp_say.h"

__attribute__((weak)) const char *tr(const char *english) { return english; } // where the interface is not there: in tests

void crypt_say(char *out, size_t max, const char *fmt, ...) {
    char all[2048];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(all, sizeof all, fmt, ap);
    va_end(ap);
    size_t n = 0;
    const char *p = all, *end = all + strlen(all);
    while (p < end) {
        const char *a = p;
        u32 c = utf8_next(&p, end);
        size_t len = (size_t)(p - a);
        if (c == 0xFFFD && len == 1) continue; // a piece of a letter
        if (n + len >= max) break;
        memcpy(out + n, a, len);
        n += len;
    }
    if (max) out[n] = 0;
}
bool crypt_asks_pass(const char *err) {
    static const char *const asks[] = {
        "Enter the passphrase for %.200s.", "Enter the passphrase for this letter.", "That is not the right passphrase.",
        "That is not the right passphrase for this file, or the file is damaged.",
    };
    for (int i = 0; err && i < COUNT(asks); i++)
        for (int k = 0; k < 2; k++) { // the text may be older than a change of the language
            const char *s = k ? asks[i] : tr(asks[i]), *hole = strstr(s, "%.200s"), *tail = hole ? hole + 6 : "";
            size_t n = hole ? (size_t)(hole - s) : strlen(s), all = strlen(err), t = strlen(tail);
            if (hole ? all >= n + t && !strncmp(err, s, n) && !strcmp(err + all - t, tail) : str_eq(err, s)) return true;
        }
    return false;
}
