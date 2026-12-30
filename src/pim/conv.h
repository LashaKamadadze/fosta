// iconv where no file can be opened any more (sys/box.h): it loads its tables from files, the first time one is asked for.
// So a box opens those that count before its lock-down, and has no others.
#pragma once
#include "base/base.h"
#include <iconv.h>
typedef struct { const char *from; iconv_t c; } Conv;
static inline void conv_keep(Conv *k, int n, const char *to) { for (int i = 0; i < n; i++) k[i].c = iconv_open(to, k[i].from); }
static inline iconv_t conv_kept(const Conv *k, int n, const char *from) { // from the beginning again; not to be closed
    for (int i = 0; i < n; i++) if (str_ieq(k[i].from, from)) { if (k[i].c != (iconv_t)-1) iconv(k[i].c, NULL, NULL, NULL, NULL); return k[i].c; }
    return (iconv_t)-1;
}
