// The server's own JSON: it must not make the same mistakes as the program's (base/json.c)
#pragma once
#include "base/base.h"
typedef struct J { char t; const char *key, *s; size_t n; double num; int len; struct J *kid, *next; } J; // t: o a s n (number) T F 0 (null)
void js_reset(void);                       // all that was read is gone
J *js_read(const char *p, size_t n);       // NULL: it is not JSON
const J *js_get(const J *o, const char *key);
const char *js_s(const J *o, const char *key); // a string, or NULL
double js_n(const J *o, const char *key, double other);
bool js_true(const J *o, const char *key);
void js_str(Buf *b, const char *s);        // written, with its quotes; NULL: null
void js_strn(Buf *b, const char *s, size_t n);
void js_put(Buf *b, const J *v);
void *js_mem(size_t n);                    // until js_reset
