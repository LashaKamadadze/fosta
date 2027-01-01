// Somebody the server names, to whom something can be given. What one is lies open to nobody else, and principal_read is the only place where one is made: name on the
// server, address and name of the person come together out of one object of one answer, or not at all. What the person is asked about, what is sent and what is compared
// afterwards is this very object; no address and no id travels beside it that could have become somebody else's on the way
#include "mail/jmap.h"

struct Principal { atomic_int refs; Learned from; char *id, *address, *name; };

static const char *id_of(const Json *x) { // a name as RFC 8620, 1.2 allows it: an address is none, nor is anything that would mean more in a path
    const char *s = x && x->type == J_STR ? x->str : NULL;
    const size_t n = s ? strlen(s) : 0;
    return n && n < 256 && (int)n == x->len && strspn(s, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_") == n ? s : NULL;
}
static const Json *only(const Json *o, const char *key, bool *good) { // what stands there; twice is no answer
    const Json *is = NULL;
    for (const Json *x = o->child; x; x = x->next) if (str_eq(x->key, key)) *good &= !is, is = x;
    return is;
}
static const char *text_in(const Json *o, const char *key, bool *good) { // NULL: nothing is said. Of another form it is no answer
    const Json *x = only(o, key, good);
    if (!x || x->type == J_NULL) return NULL;
    *good &= x->type == J_STR;
    return x->type == J_STR && *x->str ? x->str : NULL;
}
static bool is_address(const char *s) {
    const char *at = strchr(s, '@');
    for (const char *p = s; *p; p++) if ((u8)*p <= ' ' || *p == 0x7f || strchr("<>,;\"", *p)) return false;
    return at && at > s && at[1] && !strchr(at + 1, '@');
}
Principal *principal_read(const Json *x, Learned from) {
    if (!x) return NULL;
    bool good = from == LEARNED_LISTED || x->type == J_OBJ;
    const char *id = NULL, *address = NULL, *name = NULL;
    if (from == LEARNED_LISTED || from == LEARNED_ACCOUNT) id = id_of(&(Json){.type = J_STR, .str = x->key, .len = x->key ? (int)strlen(x->key) : 0});
    if (!good) return NULL;
    if (from == LEARNED_NOW || from == LEARNED_NOTE) {
        const Json *a = only(x, "id", &good), *b = only(x, "principalId", &good), *own = from == LEARNED_NOW ? a : b;
        id = id_of(own);
        good &= !a || !b || (id && id_of(a) && id_of(b) && str_eq(a->str, b->str)); // two that differ are not one person
        const char *called = text_in(x, "description", &good);
        name = text_in(x, "name", &good);
        if (called) name = called;
        address = text_in(x, "email", &good);
        good &= !address || is_address(address);
    } else if (from == LEARNED_OWNER) id = id_of(json_get(json_get(json_get(x, "accountCapabilities"), "urn:ietf:params:jmap:principals:owner"), "principalId"));
    if (from == LEARNED_OWNER || from == LEARNED_ACCOUNT) { // what their account is called may be the address they sign in with
        name = text_in(x, "name", &good);
        address = name && is_address(name) ? name : NULL;
    }
    if (!good || !id) return NULL;
    Principal *p = xcalloc(1, sizeof *p);
    atomic_init(&p->refs, 1);
    p->from = from;
    p->id = xstrdup(id);
    p->address = address ? xstrdup(address) : NULL;
    p->name = name ? str_line(xstrdup(name)) : NULL;
    return p;
}
Principal *principal_hold(const Principal *p) { if (p) atomic_fetch_add(&((Principal *)p)->refs, 1); return (Principal *)p; }
void principal_drop(Principal *p) {
    if (!p || atomic_fetch_sub(&p->refs, 1) > 1) return;
    free(p->id); free(p->address); free(p->name); free(p);
}
const char *principal_address(const Principal *p) { return p ? p->address : NULL; }
const char *principal_name(const Principal *p) { return p ? p->name : NULL; }
const char *principal_called(const Principal *p) { return p ? p->id : ""; }
bool principal_now(const Principal *p) { return p && p->from == LEARNED_NOW; }
bool principal_is(const Principal *p, const char *id) { return p && id && str_eq(p->id, id); }
bool principal_same(const Principal *a, const Principal *b) { return a && b && str_eq(a->id, b->id); }
bool principal_digits(const Principal *p) { return p && !p->id[strspn(p->id, "0123456789")]; }
void principal_ask(const Principal *p, JW *w) { jw_str(w, p->id); }
void principal_patch(const Principal *p, JW *w, const char *rights) { // only this one person's entry, by its path
    char path[300];
    snprintf(path, sizeof path, "shareWith/%s", p->id);
    jw_key(w, path); jw_raw(w, rights);
}
const Json *principal_entry(const Principal *p, const Json *with, int *times) { // what stands there under their name
    const Json *is = NULL;
    *times = 0;
    for (const Json *x = p && with && with->type == J_OBJ ? with->child : NULL; x; x = x->next) if (str_eq(x->key, p->id)) is = x, ++*times;
    return is;
}
