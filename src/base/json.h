// JSON, in an arena.
#pragma once
#include "base/base.h"
typedef enum { J_NULL, J_BOOL, J_NUM, J_STR, J_ARR, J_OBJ } JType;
typedef struct Json Json;
struct Json {
    JType type;
    const char *key;   // when inside an object
    double num;
    bool b;
    const char *str;   // NUL-terminated
    int len;           // of str; of the array or object: how many children
    Json *child, *next;
};
Json *json_parse(Arena *a, const char *s, size_t n); // NULL when malformed
Json *json_get(const Json *o, const char *key);      // NULL-safe throughout
Json *json_at(const Json *a, int i);
Json *json_path(const Json *o, const char *path);    // "a/b/0/c"
const char *json_str(const Json *o, const char *key); // NULL if absent
double json_num(const Json *o, const char *key, double fallback);
i64 json_int(const Json *o, const char *key, i64 fallback);
bool json_bool(const Json *o, const char *key, bool fallback);
void json_write(const Json *j, Buf *out);
// Writing by hand: jw_* put commas where they belong
typedef struct { Buf b; bool comma; } JW;
void jw_obj(JW *w); void jw_end_obj(JW *w);
void jw_arr(JW *w); void jw_end_arr(JW *w);
void jw_key(JW *w, const char *k);
void jw_str(JW *w, const char *s); void jw_strn(JW *w, const char *s, int n);
void jw_int(JW *w, i64 v); void jw_num(JW *w, double v); void jw_bool(JW *w, bool v); void jw_null(JW *w);
void jw_raw(JW *w, const char *json);
void jw_kstr(JW *w, const char *k, const char *v); void jw_kint(JW *w, const char *k, i64 v); void jw_kbool(JW *w, const char *k, bool v);
