// The worker of an account: connects, keeps the copy of the mailbox up to date
// by state strings (RFC 8620, 5.2), and gives the ops their turn in between.
#include "draw/image_box.h"
#include "mail/jmap.h"
#include "mail/jmap_ops.h"
#include "sys/sys.h"
#include "crypto/crypto.h"
#include "draw/image.h"
#include <math.h>

// Keys on disk: a letter for the kind, then the id. E and M are the two halves of an email
const TypeInfo JMAP_TYPES[T_COUNT] = {
    [T_BOX] = {"Mailbox", CAP_MAIL, 'B', true, false},
    [T_EMAIL] = {"Email", CAP_MAIL, 'E', true, false},
    [T_THREAD] = {"Thread", CAP_MAIL, 0, true, false},
    [T_IDENTITY] = {"Identity", CAP_SUBMIT, 'I', false, false},
    [T_QUOTA] = {"Quota", CAP_QUOTA, 'Q', false, false},
    [T_VACATION] = {"VacationResponse", CAP_VACATION, 0, false, false},
    [T_SIEVE] = {"SieveScript", CAP_SIEVE, 0, false, false},
    [T_SUBMISSION] = {"EmailSubmission", CAP_SUBMIT, 0, false, false},
    [T_CALENDAR] = {"Calendar", CAP_CALENDAR, 'C', false, false},
    [T_EVENT] = {"CalendarEvent", CAP_CALENDAR, 'V', true, true},
    [T_BOOK] = {"AddressBook", CAP_CONTACTS, 'A', false, false},
    [T_CONTACT] = {"ContactCard", CAP_CONTACTS, 'K', true, true},
    [T_SHARE] = {"ShareNotification", CAP_PRINCIPALS, 0, true, false},
};
enum { FIRST_PAGE = 50, LIST_PAGE = 5000, BACKFILL_MAX = 100000, OLDER_STEP = 1000, PREFETCH_MAX = 200, POLL_WITH_PUSH = 900 };
atomic_int jmap_doubt = 5000; // milliseconds: before an answer that is not believed is asked for again, the first time
atomic_int jmap_renew_pause = 30; // seconds: a token refused again so soon is not renewed again
atomic_int jmap_watch = 12; // seconds: a mailbox of somebody else that is open
atomic_int jmap_poll = 60; // seconds, when the server cannot push; tests are less patient

static double wall_minus_mono(void) { // jumps when the machine has slept
    struct timespec a, b;
    clock_gettime(CLOCK_BOOTTIME, &a);
    clock_gettime(CLOCK_MONOTONIC, &b);
    return (double)(a.tv_sec - b.tv_sec) + (double)(a.tv_nsec - b.tv_nsec) * 1e-9;
}
static Net called(Acc *a, Req *q, Net n) {
    if (n != NET_OK) { memcpy(a->err, q->err, sizeof a->err); a->wait = q->wait; }
    a->unheard = q->unheard;
    // An answer over the very connection that was looked at: it has stayed open behind the look. That it was gone three times before was the line, and not a server that closes each (l->quick)
    Line *l = a->line;
    if (n == NET_OK && !a->looking && l->who && l->over && q->over == l->over && !q->closes) l->quick = 0, l->closed = l->closes;
    if (n == NET_OK && q->session_state && !str_eq(q->session_state, a->ses->state) && !str_eq(q->session_state, a->ignored_state)) {
        // Limits, addresses or accounts have changed: ask again, once for each new state
        free(a->ignored_state);
        a->ignored_state = xstrdup(q->session_state);
    }
    return n;
}
Net jmap_call(Acc *a, Req *q) { return called(a, q, a->looking ? jmap_look_send(q, a, a->line, a->ses->auth) : jmap_req_send(q, a, a->http, a->ses->auth)); }
Net jmap_order(Acc *a, Order *o) { const Net n = jmap_order_send(o, a, a->line, a->ses->auth); return called(a, ASKS(o), n); }
static char *keep_text(Arena *a, const char *s) { return arena_strndup(a, s, strlen(s)); }

// ── Answers that cannot be right ─────────────────────────────────
// A server that is starting, or a cache before it, may say for some seconds that there is nothing. So: nothing goes because a
// list does not name it, only when the server says "notFound" to its name, or "destroyed"; an account of our own that had an
// inbox has one; and what was asked for by name and is neither there nor "notFound" was not answered. (457)
bool jmap_said_gone(const Json *res, const char *id) {
    const Json *lost = json_get(res, "notFound");
    for (const Json *x = lost && lost->type == J_ARR ? lost->child : NULL; x; x = x->next) if (x->type == J_STR && str_eq(x->str, id)) return true;
    return false;
}
// It is about this one answer to this one question, and nothing else: how often it was asked before makes no answer whole
bool jmap_whole(const char *const *ids, int n, const Json *res) {
    Set there = {0};
    const Json *list = json_get(res, "list"), *lost = json_get(res, "notFound");
    for (const Json *x = list && list->type == J_ARR ? list->child : NULL; x; x = x->next) if (json_str(x, "id")) jmap_set_add(&there, json_str(x, "id"));
    for (const Json *x = lost && lost->type == J_ARR ? lost->child : NULL; x; x = x->next) if (x->type == J_STR) jmap_set_add(&there, x->str);
    bool all = true;
    for (int i = 0; i < n && all; i++) all = jmap_set_has(&there, ids[i]);
    jmap_set_free(&there);
    if (!all) log_msg("sync: an answer leaves out what was asked for");
    return all;
}
static void in_doubt(Acc *a, Type t) {
    log_msg("sync: %s: this answer is not believed, it is asked for again", JMAP_TYPES[t].name);
    if (!(a->doubt & 1u << t)) { // each kind waits by itself: one that is never certain holds up no other
        a->doubt_at[t] = now_s() + jmap_doubt / 1000.0 * (a->doubts[t] < 6 ? 1 << a->doubts[t] : 60);
        a->doubts[t]++;
    }
    a->doubt |= 1u << t;
}

// ── What is known, in memory and on disk ────────────────────────
static void state_keep(Acc *a, Type t, const char *s) {
    char key[40];
    snprintf(key, sizeof key, "S%s", JMAP_TYPES[t].name);
    jmap_db_put(a->store, key, s, strlen(s));
}
static void state_set(Acc *a, Type t, const char *s) {
    if (!s || str_eq(a->state[t], s)) return;
    free(a->state[t]);
    a->state[t] = xstrdup(s);
    state_keep(a, t, s);
}
// The state of the letters as it was when the last of them came. a->state[T_EMAIL] may be older: of a letter that has come since, and is gone again, the server need not say a word to who asks from there on
// (RFC 8620, 5.2). It is only for the question whether this is the same server (gone_from_there), and lies beside the letters
static const char SEEN_STATE[] = "Xseen";
static void seen_at(Acc *a, const Json *res) {
    const char *s = json_str(res, "state");
    const Json *list = json_get(res, "list");
    if (!s || !list || list->type != J_ARR || !list->child || str_eq(s, a->seen_state)) return;
    free(a->seen_state), a->seen_state = xstrdup(s);
    jmap_db_put(a->store, SEEN_STATE, s, strlen(s));
}
void jmap_state_forget(Acc *a, Type t) {
    char key[40];
    if (t == T_EMAIL) free(a->seen_state), a->seen_state = NULL, jmap_db_del(a->store, SEEN_STATE);
    if (t == T_BOX) a->boxes_hash = 0; // told again, also when the server has them just as before: a mailbox that it did not let us delete stands there still (1035)
    free(a->state[t]);
    a->state[t] = NULL;
    snprintf(key, sizeof key, "S%s", JMAP_TYPES[t].name);
    jmap_db_del(a->store, key);
}
static void key_of(char *out, size_t n, char prefix, const char *id) { snprintf(out, n, "%c%s", prefix, id); }
static bool good_id(const char *id) { return id && *id && strlen(id) < 512; }

static void box_note(Acc *a, const Json *o) {
    const char *id = json_str(o, "id"), *role = json_str(o, "role");
    Box *b = NULL;
    for (int i = 0; i < a->boxes.n && !b; i++) if (str_eq(a->boxes.v[i].jid, id)) b = &a->boxes.v[i];
    if (!b) { vec_push(&a->boxes, (Box){0}); b = &a->boxes.v[a->boxes.n - 1]; b->jid = xstrdup(id); }
    free(b->name); free(b->role); free(b->parent);
    b->name = xstrdup(json_str(o, "name"));
    b->role = role ? xstrdup(role) : NULL;
    b->parent = json_str(o, "parentId") ? xstrdup(json_str(o, "parentId")) : NULL;
    if (jmap_role_from_name(role)) {
        char ref[40];
        snprintf(ref, sizeof ref, "#%.30s", role);
        for (char *c = ref; *c; c++) if (*c >= 'A' && *c <= 'Z') *c += 32;
        jmap_ref_set(a, ref, id);
    }
}
const Box *jmap_box_by_role(const Acc *a, Role r) {
    static const char *const NAMES[] = {[ROLE_ARCHIVE] = "Archive", [ROLE_SENT] = "Sent", [ROLE_DRAFTS] = "Drafts", [ROLE_SNOOZED] = "Snoozed",
                                        [ROLE_SCHEDULED] = "Scheduled", [ROLE_TEMPLATES] = "Templates", [ROLE_TRASH] = "Trash", [ROLE_JUNK] = "Spam"};
    for (int i = 0; i < a->boxes.n; i++) if (jmap_role_from_name(a->boxes.v[i].role) == r) return &a->boxes.v[i];
    for (int i = 0; i < a->boxes.n && r < COUNT(NAMES) && NAMES[r]; i++)
        if (!a->boxes.v[i].role && !a->boxes.v[i].parent && str_eq(a->boxes.v[i].name, NAMES[r])) return &a->boxes.v[i];
    return NULL;
}
// Cyrus gives an identity without an address where people sign in without their domain: a letter would go with nobody in From, and with no way back. It is the one that was signed in with.
// And where the server keeps nothing of it (Identity/set is unknown to it), the name, the signature and the other things that were given here are kept here ("Xidentity")
static const char KEPT_HERE[] = "Xidentity";
static bool empty(const Json *x) { return !x || x->type == J_NULL || (x->type == J_STR && !*x->str) || ((x->type == J_ARR || x->type == J_OBJ) && !x->child); }
static const Json *kept_here(Acc *a, Arena *arena, const char *id) { // of this one alone
    Buf b = {0};
    const Json *is = id && jmap_db_get(a->store, arena_printf(arena, "%s/%s", KEPT_HERE, id), &b) ? json_parse(arena, b.p, b.n) : NULL;
    buf_free(&b);
    return is;
}
static const Json *identity_whole(Acc *a, Arena *arena, const Json *o) {
    const char *at = json_str(o, "email");
    const bool no_at = !at || !strchr(at, '@');
    const Json *here = kept_here(a, arena, json_str(o, "id"));
    if (o->type != J_OBJ || (!no_at && empty(here))) return o;
    Json *out = arena_alloc(arena, sizeof *out), **tail = &out->child;
    *out = (Json){.type = J_OBJ, .next = o->next};
    #define TAKE(x) (*tail = arena_alloc(arena, sizeof **tail), **tail = (x), tail = &(*tail)->next, out->len++)
    for (const Json *x = o->child; x; x = x->next) if (!(no_at && str_eq(x->key, "email")) && !(empty(x) && !empty(json_get(here, x->key)))) TAKE(*x);
    if (no_at && a->email) TAKE(((Json){.type = J_STR, .key = "email", .str = arena_strndup(arena, a->email, strlen(a->email)), .len = (int)strlen(a->email)}));
    for (const Json *x = here ? here->child : NULL; x; x = x->next) if (!empty(x) && empty(json_get(o, x->key))) TAKE(*x);
    #undef TAKE
    *tail = NULL;
    return out;
}
static const Json *identities_whole(Acc *a, Arena *arena, const Json *list) {
    Json *out = arena_alloc(arena, sizeof *out), **tail = &out->child;
    *out = *list;
    for (const Json *o = list->child; o; o = o->next, tail = &(*tail)->next) *tail = arena_alloc(arena, sizeof **tail), **tail = *identity_whole(a, arena, o);
    *tail = NULL;
    return out;
}
bool jmap_identity_here(Acc *a, const char *id, const char *json) {
    static const char *const KEYS[] = {"name", "htmlSignature", "textSignature", "replyTo", "bcc"};
    Arena arena = {0};
    const Json *new_ = json_parse(&arena, json, strlen(json)), *old = kept_here(a, &arena, id);
    bool any = false, all = new_ != NULL;
    for (const Json *x = new_ ? new_->child : NULL; x; x = x->next) { bool is = false; for (int i = 0; i < COUNT(KEYS); i++) is |= str_eq(x->key, KEYS[i]); any |= is, all &= is; }
    JW w = {0};
    jw_obj(&w);
    for (int i = 0; i < COUNT(KEYS); i++) {
        const Json *x = json_get(new_, KEYS[i]) ? json_get(new_, KEYS[i]) : json_get(old, KEYS[i]);
        Buf b = {0};
        if (x) json_write(x, &b), jw_key(&w, KEYS[i]), jw_raw(&w, b.p);
        buf_free(&b);
    }
    jw_end_obj(&w);
    if (any) jmap_db_put(a->store, arena_printf(&arena, "%s/%s", KEPT_HERE, id), w.b.p, w.b.n), jmap_state_forget(a, T_IDENTITY), a->want |= 1u << T_IDENTITY;
    buf_free(&w.b);
    arena_free(&arena);
    return any && all;
}
static void event_ailing(Acc *a, const Json *o) { // the server has lost guests of it, or an answer to all days does not reach one: jmap_days_heal writes them
    Arena arena = {0};
    Buf b = {0};
    char key[600];
    const char *id = json_str(o, "id");
    a->splits = !json_get(o, "version");
    key_of(key, sizeof key, JMAP_TYPES[T_EVENT].prefix, id);
    const Json *was = a->splits && !a->parent && json_get(o, "recurrenceOverrides") && jmap_db_get(a->store, key, &b) ? json_parse(&arena, b.p, b.n) : NULL;
    if (!a->parent && jmap_days_healed(&arena, was, o) && !jmap_strs_has(&a->healed, id)) jmap_strs_add(&a->healed, id), jmap_strs_add(&a->healed_was, was ? b.p : "");
    buf_free(&b);
    arena_free(&arena);
}
void jmap_object_take(Acc *a, Type t, const Json *o) {
    const char *id = json_str(o, "id");
    if (!good_id(id) || t == T_SHARE) return; // of these only the news counts
    if (t == T_EVENT) event_ailing(a, o);
    char key[600];
    jmap_set_add(&a->known[t], id);
    if (t == T_BOX) box_note(a, o);
    if (t == T_CALENDAR && (json_bool(o, "isDefault", false) || a->known[t].n == 1)) jmap_ref_set(a, "#calendar", id);
    if (t == T_BOOK && (json_bool(o, "isDefault", false) || a->known[t].n == 1)) jmap_ref_set(a, "#book", id);
    if (t == T_CONTACT) {
        const char *uid = json_str(o, "uid");
        jmap_map_put(&a->uids, id, uid ? uid : id);
    }
    if (!JMAP_TYPES[t].prefix) return;
    Buf b = {0};
    Arena arena = {0};
    json_write(t == T_IDENTITY ? identity_whole(a, &arena, o) : o, &b);
    arena_free(&arena);
    key_of(key, sizeof key, JMAP_TYPES[t].prefix, id);
    jmap_db_put(a->store, key, b.p, b.n);
    buf_free(&b);
}
static void share_note(Acc *a, Type t, const char *id, bool shared);
void jmap_object_drop(Acc *a, Type t, const char *id) {
    char key[600];
    jmap_set_del(&a->known[t], id);
    if (t == T_CONTACT) jmap_set_del(&a->uids, id);
    if (t == T_BOX || t == T_CALENDAR || t == T_BOOK) jmap_ref_lost(a, id), share_note(a, t, id, false);
    if (t == T_BOX)
        for (int i = a->boxes.n; i-- > 0;) {
            Box *b = &a->boxes.v[i];
            if (!str_eq(b->jid, id)) continue;
            free(b->jid); free(b->name); free(b->role); free(b->parent);
            vec_del(&a->boxes, i);
        }
    if (!JMAP_TYPES[t].prefix) return;
    key_of(key, sizeof key, JMAP_TYPES[t].prefix, id);
    jmap_db_del(a->store, key);
    if (t == T_CALENDAR) { *key = 'Y'; jmap_db_del(a->store, key); }
}
void jmap_email_drop(Acc *a, const char *id) {
    char key[600];
    if (!jmap_set_del(&a->known[T_EMAIL], id)) return;
    key_of(key, sizeof key, 'E', id);
    jmap_db_del(a->store, key);
    key[0] = 'M';
    jmap_db_del(a->store, key);
    jmap_body_key(a, id, key);
    jmap_cache_del(key);
}
static void gone(Acc *a, Type t, const Strs *ids) {
    for (int at = 0; at < ids->n; at += 1000) {
        Post *p = jmap_post_new(a, jmap_run_gone);
        p->kind = (int)t;
        p->n = MIN(ids->n - at, 1000);
        p->ids = arena_alloc(&p->arena, (size_t)p->n * sizeof *p->ids);
        for (int i = 0; i < p->n; i++) p->ids[i] = keep_text(&p->arena, ids->v[at + i]);
        jmap_post_send(p);
    }
    for (int i = 0; t == T_BOX && i < ids->n; i++) jmap_strs_add(&a->gone_boxes, ids->v[i]);
    if (t == T_BOX && ids->n) a->recount |= a->parent != 0;
    for (int i = 0; t == T_EVENT && i < ids->n; i++) jmap_called_off(a, ids->v[i]);
    for (int i = 0; i < ids->n; i++) if (t == T_EMAIL) jmap_email_drop(a, ids->v[i]); else jmap_object_drop(a, t, ids->v[i]);
}

// ── Telling the interface about objects ─────────────────────────
static void objects_post(Acc *a, Type t, const char *json, size_t n) { // a list
    Post *p = jmap_post_new(a, jmap_run_objects);
    p->kind = (int)t;
    const Json *list = p->json = json_parse(&p->arena, json, n);
    if (t == T_CONTACT && list) {
        p->n = list->len;
        p->images = arena_alloc(&p->arena, (size_t)list->len * sizeof *p->images);
        p->ids = arena_alloc(&p->arena, (size_t)list->len * sizeof *p->ids); // which picture each is
        int i = 0;
        for (const Json *c = list->child; c; c = c->next, i++) {
            char src[JMAP_SRC];
            const Json *m = jmap_photo_src(c, src) ? jmap_card_photo(c) : NULL;
            if (!m || !json_str(c, "id")) continue;
            p->ids[i] = keep_text(&p->arena, src);
            if (str_starts(src, "data:")) p->images[i] = jmap_photo_read(a, src, json_str(m, "uri"));
            else jmap_job_photo(a, json_str(c, "id"), src, json_str(m, "mediaType"));
        }
    }
    jmap_post_send(p);
}
void jmap_local_post(Acc *a, const char *what, const char *text) { // kept as "vacation-3"
    Post *p = jmap_post_new(a, jmap_run_local);
    p->a = arena_printf(&p->arena, "%s-%d", what, a->id);
    p->b = keep_text(&p->arena, text);
    jmap_post_send(p);
}
static const char *const LOOK[] = {"isVisible", "color"}; // how a calendar looks to this person, and nobody else has to know
static bool look_of(Acc *a, const char *id, Buf *b) { char key[600]; key_of(key, sizeof key, 'Y', id); return jmap_db_get(a->store, key, b); }
void jmap_calendar_look(Acc *a, const char *id, const char *patch, bool here) {
    Arena arena = {0};
    Buf b = {0}, now = {0};
    JW w = {0};
    char key[600];
    const Json *p = json_parse(&arena, patch, strlen(patch)), *was = look_of(a, id, &b) ? json_parse(&arena, b.p, b.n) : NULL;
    bool any = false;
    jw_obj(&w);
    for (int i = 0; i < COUNT(LOOK); i++) {
        const Json *v = json_get(p, LOOK[i]);
        if (!(v = v ? here ? v : NULL : json_get(was, LOOK[i]))) continue;
        now.n = 0;
        json_write(v, &now);
        jw_key(&w, LOOK[i]); jw_raw(&w, now.p);
        any = true;
    }
    jw_end_obj(&w);
    key_of(key, sizeof key, 'Y', id);
    if (any) jmap_db_put(a->store, key, w.b.p, w.b.n); else if (was) jmap_db_del(a->store, key);
    buf_free(&w.b); buf_free(&b); buf_free(&now);
    arena_free(&arena);
}
// Some servers leave out isVisible unless it is asked for by name (Stalwart 0.15); `named`: the answer to that. And some
// refuse both to whoever may only read a calendar: then what was chosen here holds
static const Json *calendars_looked(Acc *a, Arena *arena, const Json *list, const Json *named) {
    static const char *const SHOWN[] = {"{\"isVisible\":false}", "{\"isVisible\":true}"};
    Json *out = arena_alloc(arena, sizeof *out), **end = &out->child;
    *out = *list;
    for (const Json *c = list->child; c; c = c->next) {
        const char *id = json_str(c, "id");
        const Json *now = c, *shown = NULL;
        for (const Json *n = named && named->type == J_ARR ? named->child : NULL; n && id; n = n->next) if (str_eq(json_str(n, "id"), id)) shown = json_get(n, "isVisible");
        if (shown && !json_get(c, "isVisible")) now = jmap_json_patched(arena, now, json_parse(arena, SHOWN[shown->b], strlen(SHOWN[shown->b])));
        Buf b = {0};
        if (id && good_id(id) && look_of(a, id, &b)) now = jmap_json_patched(arena, now, json_parse(arena, b.p, b.n));
        buf_free(&b);
        Json *own = arena_alloc(arena, sizeof *own);
        *own = *now;
        own->next = NULL;
        *end = own;
        end = &own->next;
    }
    return out;
}
// Which of ours others see too. A server may say so only when it is asked for by name (Stalwart 0.15), and that is asked for apart
// (shares_ask): here each object gets what is known of it, so that it stands on the disk with it
static bool can_be_shared(const Acc *a, Type t) { return !a->parent && (t == T_BOX || t == T_CALENDAR || t == T_BOOK); }
static const char *share_key(char out[600], Type t, const char *id) { snprintf(out, 600, "%c/%.590s", JMAP_TYPES[t].prefix, id); return out; }
static void share_note(Acc *a, Type t, const char *id, bool shared) {
    char key[600];
    if (shared) jmap_set_add(&a->shared, share_key(key, t, id)); else jmap_set_del(&a->shared, share_key(key, t, id));
    pthread_mutex_lock(&a->mu);
    for (int i = 0; i < a->share_asked.n; i++) a->share_asked.v[i].over |= a->share_asked.v[i].key == hash_str(key);
    pthread_mutex_unlock(&a->mu);
}
int jmap_share_asks(Acc *a, ShareKind kind, const char *id) {
    static const Type OF[] = {[SHARE_BOX] = T_BOX, [SHARE_CALENDAR] = T_CALENDAR, [SHARE_BOOK] = T_BOOK};
    char key[600];
    pthread_mutex_lock(&a->mu);
    const int no = ++a->share_no;
    vec_push(&a->share_asked, ((AskedShare){hash_str(share_key(key, OF[kind], id)), no, false}));
    pthread_mutex_unlock(&a->mu);
    return no;
}
bool jmap_share_newest(Acc *a, int no) {
    bool yes = false;
    pthread_mutex_lock(&a->mu);
    for (int i = a->share_asked.n; i-- > 0;) if (a->share_asked.v[i].no == no) { yes = !a->share_asked.v[i].over; vec_del(&a->share_asked, i); }
    pthread_mutex_unlock(&a->mu);
    return yes;
}
bool jmap_shares_read(const Json *with) { // is that an answer to who sees it? One of another form does not say that nobody does
    if (!with || with->type == J_NULL) return with != NULL;
    if (with->type != J_OBJ) return false;
    for (const Json *x = with->child; x; x = x->next) if (x->type != J_OBJ) return false;
    return true;
}
static bool in_shares(const Json *with) { return with && with->type == J_OBJ && with->len > 0; }
static const Json *shares_marked(Acc *a, Arena *arena, Type t, const Json *list) {
    char key[600];
    Json *out = arena_alloc(arena, sizeof *out), **end = &out->child;
    *out = *list;
    out->child = NULL;
    for (const Json *o = list->child; o; o = o->next) {
        const char *id = json_str(o, "id");
        const Json *with = json_get(o, "shareWith");
        Json *own = arena_alloc(arena, sizeof *own);
        *own = *o;
        own->next = NULL;
        if (id && jmap_shares_read(with)) share_note(a, t, id, in_shares(with)), jmap_set_del(&a->unsaid, share_key(key, t, id));
        else if (id && !json_get(o, SHARED_MARK)) { // not said, or not to be read: then it is as it was, and not certain: shares_ask asks for it
            jmap_set_add(&a->unsaid, share_key(key, t, id));
            Json **to = &own->child;
            for (const Json *x = o->child; x; x = x->next) {
                if (x == with) { own->len--; continue; }
                Json *same = arena_alloc(arena, sizeof *same);
                *same = *x;
                same->next = NULL;
                *to = same;
                to = &same->next;
            }
            if (!own->len) own->child = NULL;
            Json *mark = arena_alloc(arena, sizeof *mark);
            *mark = (Json){.type = J_BOOL, .b = jmap_set_has(&a->shared, share_key(key, t, id)), .key = (char *)SHARED_MARK, .next = own->child};
            own->child = mark;
            own->len++;
        }
        *end = own;
        end = &own->next;
    }
    return out;
}
static void take_objects(Acc *a, Type t, const Json *list) {
    if (!list || list->type != J_ARR || !list->len) return;
    Buf b = {0};
    Arena arena = {0};
    if (t == T_CALENDAR) list = calendars_looked(a, &arena, list, a->cals_named);
    if (can_be_shared(a, t)) list = shares_marked(a, &arena, t, list);
    if (t == T_IDENTITY) list = identities_whole(a, &arena, list);
    if (t == T_EVENT) {
        Json *sound = arena_alloc(&arena, sizeof *sound), **end = &sound->child;
        *sound = (Json){.type = J_ARR, .len = list->len};
        for (const Json *o = list->child; o; o = o->next) { *end = arena_alloc(&arena, sizeof **end); **end = *jmap_event_sound(&arena, o); (*end)->next = NULL; end = &(*end)->next; }
        list = jmap_asked_soon(a, &arena, sound);
    }
    for (const Json *o = list->child; o; o = o->next) {
        const char *id = json_str(o, "id") ? json_str(o, "id") : "";
        if (t == T_BOX && !jmap_set_has(&a->known[t], id)) a->recount |= a->parent || !a->known[t].n || jmap_strs_has(&a->gone_boxes, id);
        jmap_object_take(a, t, o);
    }
    json_write(list, &b);
    objects_post(a, t, b.p, b.n);
    buf_free(&b);
    arena_free(&arena);
}
void jmap_object_tell(Acc *a, Type t, const Json *o) {
    Json one = *o;
    one.next = NULL;
    take_objects(a, t, &(Json){.type = J_ARR, .child = &one, .len = 1});
}

// ── Emails ──────────────────────────────────────────────────────
static void prefetch_add(Acc *a, const Mail *m, bool front) { // so that opening it needs no network
    const Box *in = jmap_box_by_role(a, ROLE_INBOX);
    bool there = false;
    for (int i = 0; in && i < m->n_boxes; i++) there |= str_eq(m->boxes[i], in->jid);
    if (!there || (!front && (a->prefetch.n >= PREFETCH_MAX || m->e.date < time(NULL) - 60 * 86400))) return;
    jmap_strs_add(&a->prefetch, m->jid); // the last one is taken first
    if (!front) { char *x = a->prefetch.v[a->prefetch.n - 1]; memmove(a->prefetch.v + 1, a->prefetch.v, (size_t)(a->prefetch.n - 1) * sizeof x); a->prefetch.v[0] = x; }
}
// A letter may lie in a mailbox that was made a moment ago, here or on another device. It is asked for first: a letter in a
// mailbox nobody knows would seem to lie nowhere
static void boxes_first(Acc *a, const Json *list) {
    Strs want = {0};
    for (const Json *o = list && list->type == J_ARR ? list->child : NULL; o; o = o->next) {
        const Json *in = json_get(o, "mailboxIds");
        for (const Json *b = in && in->type == J_OBJ ? in->child : NULL; b; b = b->next) {
            bool known = jmap_set_has(&a->known[T_BOX], b->key) || !good_id(b->key);
            for (int i = 0; i < want.n; i++) known |= str_eq(want.v[i], b->key);
            if (!known) jmap_strs_add(&want, b->key);
        }
    }
    if (want.n && want.n <= a->ses->max_get) {
        Req q;
        jmap_req_start(&q, a->ses);
        int c = jmap_req_get(&q, CAP_MAIL, "Mailbox", (const char *const *)want.v, want.n, NULL);
        if (jmap_call(a, &q) == NET_OK) take_objects(a, T_BOX, json_get(jmap_req_result(&q, c, "Mailbox/get"), "list"));
        jmap_req_free(&q);
        a->want |= 1u << T_BOX;
    }
    jmap_strs_free(&want);
}
static void take_mails(Acc *a, const Json *res, bool arrived, Strs *strangers) { // res: the answer that has them; strangers: ids known only by their changes
    const Json *list = json_get(res, "list");
    seen_at(a, res);
    boxes_first(a, list);
    char key[600];
    Buf b = {0};
    Post *p = NULL;
    for (const Json *o = list && list->type == J_ARR ? list->child : NULL; o; o = o->next) {
        if (!good_id(json_str(o, "id"))) continue;
        if (!p) p = jmap_post_new(a, jmap_run_mails);
        Mail m;
        if (!jmap_mail_from_json(&p->arena, o, &m)) continue;
        bool part = false; // a copy for somebody in Bcc, for as long as the letter is on its way (jmap_send.c), here or on another computer
        for (int i = 0; i < m.n_kw; i++) part |= str_starts(m.kw[i], PART_KEYWORD);
        if (part) { jmap_mail_free(&m); continue; }
        if (!m.full && !jmap_set_has(&a->known[T_EMAIL], m.jid)) { if (strangers) jmap_strs_add(strangers, m.jid); continue; }
        if (m.full) {
            bool seen = false;
            for (int i = 0; i < m.n_kw; i++) seen |= str_ieq(m.kw[i], "$seen") || str_ieq(m.kw[i], "$draft");
            m.is_new = arrived && !seen && !jmap_set_has(&a->known[T_EMAIL], m.jid) && m.e.date > time(NULL) - 2 * 86400;
            b.n = 0;
            jmap_mail_pack(&m, &b);
            key_of(key, sizeof key, 'E', m.jid);
            jmap_db_put(a->store, key, b.p, b.n);
            if (!jmap_set_has(&a->known[T_EMAIL], m.jid)) vec_push(&a->ages, ((Aged){xstrdup(m.jid), m.e.date})), a->aged = false;
            jmap_set_add(&a->known[T_EMAIL], m.jid);
            prefetch_add(a, &m, arrived);
        }
        b.n = 0;
        jmap_mail_pack_state(&m, &b);
        key_of(key, sizeof key, 'M', m.jid);
        jmap_db_put(a->store, key, b.p, b.n);
        m.send_at = jmap_held_at(a, m.jid);
        if (a->late.n) jmap_late_seen(a, &m);
        vec_push(&p->mails, m);
        if (p->mails.n >= 500) { jmap_post_send(p); p = NULL; }
    }
    if (p) jmap_post_send(p);
    buf_free(&b);
}
static void mail_again(Acc *a, const char *jid) { // told to the interface once more, as it is kept here
    char key[600];
    Buf e = {0}, st = {0};
    Mail m = {0};
    Post *p = jmap_post_new(a, jmap_run_mails);
    key_of(key, sizeof key, 'E', jid);
    bool there = jmap_db_get(a->store, key, &e) && jmap_mail_unpack(&p->arena, e.p, e.n, &m);
    key_of(key, sizeof key, 'M', jid);
    if (there && !(jmap_db_get(a->store, key, &st) && jmap_mail_unpack_state(&p->arena, st.p, st.n, &m))) jmap_mail_free(&m), there = false;
    if (there) m.jid = keep_text(&p->arena, jid), m.send_at = jmap_held_at(a, jid), vec_push(&p->mails, m);
    jmap_post_send(p); // also when there is none: then nothing is in it
    buf_free(&e); buf_free(&st);
}
static void open_mails(Req *q, const char *props) { // the arguments that go with the ids
    jw_key(&q->w, "properties"); jw_raw(&q->w, props);
    jw_key(&q->w, "bodyProperties"); jw_raw(&q->w, "[\"type\",\"name\"]");
}
static const char STATE_PROPS[] = "[\"id\",\"mailboxIds\",\"keywords\"]";
bool jmap_no_access(const Acc *a, const char *error) { // to anything of the kind that was asked for, in an account that is shared with us
    return a->parent && (str_eq(error, "forbidden") || str_eq(error, "accountNotSupportedByMethod") || str_eq(error, "accountNotFound"));
}
static Net fetch_some(Acc *a, const char *const *ids, int k, const char *props, bool arrived, Strs *strangers, int *mute) { // mute: 1: nothing but an error, which may pass; 2: one is left out without a word
    Req q;
    jmap_req_start(&q, a->ses);
    int c = jmap_req_open(&q, CAP_MAIL, "Email/get");
    jw_key(&q.w, "ids");
    jw_arr(&q.w);
    for (int i = 0; i < k; i++) jw_str(&q.w, ids[i]);
    jw_end_arr(&q.w);
    open_mails(&q, props);
    jmap_req_close(&q);
    Net r = jmap_call(a, &q);
    const Json *res = jmap_req_result(&q, c, "Email/get"), *lost = json_get(res, "notFound");
    const char *error = jmap_req_error(&q, c);
    *mute = r != NET_OK ? 0 : res ? 2 * !jmap_whole(ids, k, res) : !error || jmap_is_passing(error);
    if (r == NET_OK && !res && jmap_no_access(a, error)) { // looking at the mailboxes finds out what is left
        jmap_req_free(&q);
        a->boxes_hash = 0;
        a->want |= 1u << T_BOX;
        return NET_OK;
    }
    if (r == NET_OK && (!res || *mute)) r = NET_LATER;
    take_mails(a, res, arrived, strangers);
    Strs dead = {0};
    for (const Json *x = lost && lost->type == J_ARR ? lost->child : NULL; x; x = x->next)
        if (x->type == J_STR && jmap_set_has(&a->known[T_EMAIL], x->str)) jmap_strs_add(&dead, x->str);
    gone(a, T_EMAIL, &dead);
    jmap_strs_free(&dead);
    jmap_req_free(&q);
    jmap_db_commit(a->store, false);
    return r;
}
// ── A letter that the server cannot read itself ─────────────────
// It spoils the answer for all that are asked for with it, and for good: nothing would ever come any more. So after some times they are asked for in halves, down to the one, and
// that one is left out, and it is said. Not while the server has trouble with the others as well (912)
static void run_broken(Acc *a, Post *p) { (void)p; if (a) model_op_failed(&(Op){.type = OP_KEYWORDS, .account = a->id}, tr("The mail server cannot read one of your letters. Ask whoever runs the server.")); }
static Net fetch_apart(Acc *a, const char *const *ids, int n, const char *props, bool arrived, Strs *strangers) {
    enum { ALONE = 3 };
    int mute;
    Net r = fetch_some(a, ids, n, props, arrived, strangers, &mute);
    if (!mute) { if (r == NET_OK && n == 1) jmap_set_del(&a->broken, *ids); return r; }
    if (n > 1) return (r = fetch_apart(a, ids, n / 2, props, arrived, strangers)) == NET_OK ? fetch_apart(a, ids + n / 2, n - n / 2, props, arrived, strangers) : r;
    if (jmap_set_has(&a->broken, *ids)) return NET_OK;
    for (int i = 0; i < 3; i++) { // it may only be the moment
        const Others others = jmap_others_read(a, *ids);
        if (others == OTHERS_NOT || (others == OTHERS_NONE && (mute == 1 || a->mute < 2 * ALONE))) return NET_LATER; // the only one there is: only after some more times, each a while later
        if ((r = fetch_some(a, ids, 1, props, arrived, strangers, &mute)) == NET_OK || !mute) return r;
    }
    log_msg("sync: the server cannot read letter %s", *ids);
    jmap_set_add(&a->broken, *ids);
    in_doubt(a, T_EMAIL); // counted once more in a while: should it have been the moment after all, it comes then
    jmap_post_send(jmap_post_new(a, run_broken));
    return NET_OK;
}
static Net fetch(Acc *a, const char *const *all, int n, const char *props, bool arrived, Strs *strangers) {
    enum { MUTE = 3 };
    Net r = NET_OK;
    const char **ids = xmalloc(((size_t)n + 1) * sizeof *ids);
    int good = 0, last = n;
    for (int i = 0; i < n; i++) ids[jmap_set_has(&a->broken, all[i]) ? --last : good++] = all[i]; // those one by one, at the end
    for (int at = 0, k; at < n && r == NET_OK; at += k) {
        int mute;
        k = at < good ? MIN(good - at, a->ses->max_get) : 1;
        if (at >= good) { r = fetch_apart(a, ids + at, 1, props, arrived, strangers); continue; }
        r = fetch_some(a, ids + at, k, props, arrived, strangers, &mute);
        if (!mute) { a->mute = 0; continue; }
        if (++a->mute > MUTE) r = fetch_apart(a, ids + at, k, props, arrived, strangers);
    }
    free(ids);
    return r;
}
// After an order, or a change of a letter that is not here. Stalwart 0.15 goes on answering to the old id of a letter that has got a
// new one, also when it has told that the old one is gone, and tells of changes under both: it would stand here twice. A letter that
// it lists, or that it says is new, is shown whatever was told before
Net jmap_sync_fetch_known(Acc *a, const char *const *ids, int n) {
    const char **v = xmalloc(((size_t)n + 1) * sizeof *v);
    int k = 0;
    for (int i = 0; i < n; i++) if (!jmap_set_has(&a->buried, ids[i])) v[k++] = ids[i];
    Net r = fetch(a, v, k, JMAP_EMAIL_META, false, NULL);
    free(v);
    return r;
}
// Those that the server still answers to: does it list them as well? Stalwart 0.15 answers to an old id as if nothing had happened, also
// after it has told that it is gone; but it lists only the new one. So an id goes when the letters that came in the same second are
// listed without it, and one of them is the same: with its Message-ID and its size (525)
typedef struct { const char *id, *mid; i64 size, at; } Answered;
static const char *mid_of(const Json *e) { const Json *mid = json_at(json_get(e, "messageId"), 0); return mid && mid->type == J_STR ? mid->str : ""; }
static Net listed_too(Acc *a, const Answered *v, int n, Strs *dead) {
    enum { MOST = 1000 };
    Net r = NET_OK;
    for (int at = 0, k; at < n && r == NET_OK; at += k) {
        k = MIN(n - at, MAX(a->ses->max_calls / 2, 1));
        int listed[32], got[32];
        k = MIN(k, COUNT(got));
        Req q;
        jmap_req_start(&q, a->ses);
        for (int i = 0; i < k; i++) {
            char from[24], to[24];
            time_iso(from, v[at + i].at - 1), time_iso(to, v[at + i].at + 2); // Stalwart 0.15 leaves out what came in the very second of `after`
            listed[i] = jmap_req_open(&q, CAP_MAIL, "Email/query");
            jw_key(&q.w, "filter"); jw_obj(&q.w); jw_kstr(&q.w, "after", from); jw_kstr(&q.w, "before", to); jw_end_obj(&q.w);
            jw_kint(&q.w, "limit", MIN(MOST, a->ses->max_get));
            jmap_req_close(&q);
            got[i] = jmap_req_open(&q, CAP_MAIL, "Email/get");
            jmap_req_ref(&q, "#ids", listed[i], "Email/query", "/ids");
            jw_key(&q.w, "properties"); jw_raw(&q.w, "[\"id\",\"messageId\",\"size\"]");
            jmap_req_close(&q);
        }
        r = jmap_call(a, &q);
        for (int i = 0; i < k && r == NET_OK; i++) {
            const Json *list = json_get(jmap_req_result(&q, got[i], "Email/get"), "list"), *ids = json_get(jmap_req_result(&q, listed[i], "Email/query"), "ids");
            if (!ids || !list || ids->len != list->len || ids->len >= MIN(MOST, a->ses->max_get)) continue; // it has to be all of them
            const Answered *x = &v[at + i];
            bool itself = false, twin = false;
            for (const Json *e = list && list->type == J_ARR ? list->child : NULL; e; e = e->next)
                if (str_eq(json_str(e, "id"), x->id)) itself = true;
                else if (str_eq(mid_of(e), x->mid) && json_int(e, "size", -1) == x->size && jmap_set_has(&a->known[T_EMAIL], json_str(e, "id"))) twin = true;
            if (twin && !itself) jmap_strs_add(dead, x->id);
        }
        jmap_req_free(&q);
    }
    return r;
}
// Those of them that the server does not have any more go
static Net still_there(Acc *a, const Strs *ask) {
    Strs v = {0}, dead = {0};
    Arena mem = {0};
    Vec(Answered) there = {0};
    for (int i = 0; i < ask->n; i++) if (jmap_set_has(&a->known[T_EMAIL], ask->v[i])) jmap_strs_add(&v, ask->v[i]);
    Net r = NET_OK;
    for (int at = 0; at < v.n && r == NET_OK; at += a->ses->max_get) {
        const int k = MIN(v.n - at, a->ses->max_get);
        Req q;
        jmap_req_start(&q, a->ses);
        const int c = jmap_req_get(&q, CAP_MAIL, "Email", (const char *const *)v.v + at, k, "[\"id\",\"messageId\",\"size\",\"receivedAt\"]");
        r = jmap_call(a, &q);
        const Json *res = jmap_req_result(&q, c, "Email/get"), *list = json_get(res, "list"), *lost = json_get(res, "notFound");
        if (r == NET_OK && res && jmap_whole((const char *const *)v.v + at, k, res))
            for (const Json *x = lost && lost->type == J_ARR ? lost->child : NULL; x; x = x->next) if (x->type == J_STR && jmap_set_has(&a->known[T_EMAIL], x->str)) jmap_strs_add(&dead, x->str);
        for (const Json *x = r == NET_OK && list && list->type == J_ARR ? list->child : NULL; x; x = x->next) {
            const i64 when = time_parse_iso(json_str(x, "receivedAt"));
            if (when && *mid_of(x) && json_str(x, "id")) vec_push(&there, ((Answered){keep_text(&mem, json_str(x, "id")), keep_text(&mem, mid_of(x)), json_int(x, "size", 0), when}));
        }
        jmap_req_free(&q);
    }
    if (r == NET_OK) r = listed_too(a, there.v, there.n, &dead);
    if (dead.n) gone(a, T_EMAIL, &dead), jmap_db_commit(a->store, false);
    for (int i = 0; i < dead.n && !a->parent; i++) jmap_set_add(&a->buried, dead.v[i]);
    jmap_strs_free(&v); jmap_strs_free(&dead);
    vec_free(&there);
    arena_free(&mem);
    return r;
}
Net jmap_sync_fetch_full(Acc *a, const char *const *ids, int n, bool is_new) { return fetch(a, ids, n, JMAP_EMAIL_META, is_new, NULL); }
Net jmap_sync_refresh(Acc *a, const char *const *ids, int n) { return fetch(a, ids, n, STATE_PROPS, false, NULL); }

// ── The first sync, and starting over ───────────────────────────
// First the newest letters, so that there is something to read at once. Then the
// ids of all, newest first, and whatever is missing in that order. The list also
// says which ones are gone, when the server can no longer tell the changes.
static void progress_post(Acc *a) {
    double x = 1;
    if (!a->fill.complete) {
        int all = MAX(a->fill.total, 1), have = a->fill.before + a->fill.next;
        x = a->fill.listed && !a->fill.todo.n ? 1 : CLAMP((double)have / all, 0.0, 0.99);
        if (a->fill.listed && a->fill.next >= MIN(a->fill.todo.n, a->fill.limit)) x = 1;
    }
    if (x == a->fill.shown) return;
    a->fill.shown = x;
    Post *p = jmap_post_new(a, jmap_run_progress);
    p->x = x;
    jmap_post_send(p);
}
static void fill_reset(Acc *a, bool check) {
    jmap_strs_free(&a->fill.todo);
    jmap_strs_free(&a->fill.recheck);
    jmap_set_free(&a->fill.seen);
    memset(&a->fill, 0, sizeof a->fill);
    a->fill.check = check;
    a->fill.limit = BACKFILL_MAX;
    a->fill.shown = -1;
    jmap_db_del(a->store, "Xfull");
}
static bool denied(Acc *a, Cap cap, const char *error);
static void ask_everything(Acc *a) { // at a new connection, when the stream has broken, when the person asks, and now and then
    a->look = true;
    a->want |= ALL_TYPES;
    a->tally = true;
    memset(a->doubts, 0, sizeof a->doubts);
    if (a->denied & 1u << CAP_MAIL) fill_reset(a, false); // it may be shared by now
    a->denied = 0;
}
static Net fill_begin(Acc *a) { // the state first: whatever changes from now on is told by it
    if (a->state[T_EMAIL]) { a->fill.begun = true; return NET_OK; } // broken off in an earlier run: go on, the old state is still the right one
    Req q;
    jmap_req_start(&q, a->ses);
    int s = jmap_req_open(&q, CAP_MAIL, "Email/get");
    jw_key(&q.w, "ids"); jw_arr(&q.w); jw_end_arr(&q.w);
    jmap_req_close(&q);
    int l = jmap_req_open(&q, CAP_MAIL, "Email/query");
    jw_key(&q.w, "sort"); jw_raw(&q.w, "[{\"property\":\"receivedAt\",\"isAscending\":false}]");
    jw_kint(&q.w, "limit", MIN(FIRST_PAGE, a->ses->max_get));
    jw_kbool(&q.w, "calculateTotal", true);
    jmap_req_close(&q);
    int g = jmap_req_open(&q, CAP_MAIL, "Email/get");
    jmap_req_ref(&q, "#ids", l, "Email/query", "/ids");
    open_mails(&q, JMAP_EMAIL_META);
    jmap_req_close(&q);
    Net r = jmap_call(a, &q);
    if (r == NET_OK) {
        const char *state = json_str(jmap_req_result(&q, s, "Email/get"), "state");
        const Json *list = json_get(jmap_req_result(&q, g, "Email/get"), "list");
        const bool later = !list && json_get(jmap_req_result(&q, l, "Email/query"), "ids") && jmap_is_passing(jmap_req_error(&q, g)); // one of them may be broken: fetch() finds it (912)
        if (denied(a, CAP_MAIL, jmap_req_error(&q, l))) {}
        else if (!state || (!list && !later)) { snprintf(q.err, sizeof q.err, "%s", tr("The server does not list the mail.")); r = NET_LATER; }
        else {
            state_set(a, T_EMAIL, state);
            a->fill.total = (int)CLAMP(json_int(jmap_req_result(&q, l, "Email/query"), "total", list ? list->len : 0), 0, 1 << 30);
            take_mails(a, jmap_req_result(&q, g, "Email/get"), false, NULL);
            a->fill.begun = true;
            jmap_db_commit(a->store, false);
            progress_post(a);
        }
    }
    jmap_req_free(&q);
    return r;
}
static Net fill_list(Acc *a) { // one page of ids
    Req q;
    jmap_req_start(&q, a->ses);
    int c = jmap_req_open(&q, CAP_MAIL, "Email/query");
    jw_key(&q.w, "sort"); jw_raw(&q.w, "[{\"property\":\"receivedAt\",\"isAscending\":false}]");
    jw_kint(&q.w, "position", a->fill.at);
    jw_kint(&q.w, "limit", LIST_PAGE);
    jw_kbool(&q.w, "calculateTotal", true);
    jmap_req_close(&q);
    Net r = jmap_call(a, &q);
    const Json *res = jmap_req_result(&q, c, "Email/query"), *ids = json_get(res, "ids");
    if (r == NET_OK && (!ids || ids->type != J_ARR)) r = NET_LATER;
    if (r == NET_OK) {
        int fresh = 0;
        for (const Json *i = ids->child; i; i = i->next) {
            if (i->type != J_STR || !good_id(i->str) || !jmap_set_add(&a->fill.seen, i->str)) continue;
            fresh++;
            if (!jmap_set_has(&a->known[T_EMAIL], i->str)) jmap_strs_add(&a->fill.todo, i->str);
            else if (a->fill.check) jmap_strs_add(&a->fill.recheck, i->str);
        }
        a->fill.total = (int)CLAMP(json_int(res, "total", a->fill.seen.n), 0, 1 << 30);
        // The next page begins a little earlier: letters deleted meanwhile move the rest up
        a->fill.at += ids->len;
        if (!ids->len || (a->fill.at >= a->fill.total && json_get(res, "total")) || !fresh) a->fill.listed = true;
        else a->fill.at = MAX(a->fill.at - 20, a->fill.at - ids->len / 2);
        if (a->fill.listed) {
            a->fill.before = a->fill.total - a->fill.todo.n;
            const Set *k = &a->known[T_EMAIL]; // what is not in the list is asked for by name before it goes: a list may be short for once
            int missing = 0;
            for (u32 i = 0; a->fill.check && i < k->cap; i++) {
                if (!jmap_set_at(k, i) || jmap_set_has(&a->fill.seen, jmap_set_at(k, i))) continue;
                jmap_strs_add(&a->fill.recheck, jmap_set_at(k, i));
                if (missing++ < 500) jmap_unsure(a, jmap_set_at(k, i)); // the server may answer to it all the same
            }
            jmap_set_free(&a->fill.seen);
            jmap_db_commit(a->store, false);
            log_msg("sync: %d letters on the server, %d to fetch, %d to look at again", a->fill.total, a->fill.todo.n, a->fill.recheck.n);
        }
    }
    jmap_req_free(&q);
    return r;
}
static bool fill_waits(const Acc *a) { // is there something to fetch in the background?
    if (a->fill.complete) return false;
    return !a->fill.begun || !a->fill.listed || a->fill.rechecked < a->fill.recheck.n || a->fill.next < a->fill.limit;
}
static Net fill_step(Acc *a) {
    if (!a->fill.begun) return fill_begin(a);
    if (!a->fill.listed) return fill_list(a);
    if (a->fill.rechecked < a->fill.recheck.n) {
        int n = MIN(a->fill.recheck.n - a->fill.rechecked, a->ses->max_get);
        Net r = jmap_sync_refresh(a, (const char *const *)a->fill.recheck.v + a->fill.rechecked, n);
        if (r == NET_OK) a->fill.rechecked += n;
        return r;
    }
    int n = MIN(MIN(a->fill.todo.n, a->fill.limit) - a->fill.next, a->ses->max_get);
    Net r = NET_OK;
    if (n > 0) {
        r = jmap_sync_fetch_full(a, (const char *const *)a->fill.todo.v + a->fill.next, n, false);
        if (r == NET_OK) a->fill.next += n;
    }
    if (r == NET_OK && a->fill.next >= a->fill.todo.n) {
        a->fill.complete = a->tally = true;
        jmap_db_put(a->store, "Xfull", "1", 1);
        jmap_db_commit(a->store, false);
        jmap_strs_free(&a->fill.todo);
        jmap_strs_free(&a->fill.recheck);
        a->fill.next = a->fill.rechecked = 0;
    }
    progress_post(a);
    return r;
}

// ── Changes ─────────────────────────────────────────────────────
typedef struct { Type t; int changes, created, updated; } Asked;
static void ask_changes(Acc *a, Req *q, Type t, Asked *out) {
    char m[40], g[40];
    const TypeInfo *i = &JMAP_TYPES[t];
    snprintf(m, sizeof m, "%s/changes", i->name);
    snprintf(g, sizeof g, "%s/get", i->name);
    out->t = t;
    out->changes = jmap_req_open(q, i->cap, m);
    jw_kstr(&q->w, "sinceState", a->state[t]);
    jw_kint(&q->w, "maxChanges", a->ses->max_get);
    jmap_req_close(q);
    out->updated = -1;
    for (int k = 0; k < (t == T_SHARE ? 1 : 2); k++) { // a note about sharing is never changed; and asked for none of them, Stalwart 0.15 gives all
        int c = jmap_req_open(q, i->cap, g);
        jmap_req_ref(q, "#ids", out->changes, m, k ? "/updated" : "/created");
        if (t == T_EMAIL) open_mails(q, k ? STATE_PROPS : JMAP_EMAIL_META);
        jmap_req_close(q);
        if (k) out->updated = c; else out->created = c;
    }
}
static Net threads_whole(Acc *a, const Json *list) { // letters of a conversation that lie further back than we have fetched
    Strs want = {0};
    for (const Json *t = list && list->type == J_ARR ? list->child : NULL; t; t = t->next)
        for (const Json *e = json_get(t, "emailIds") ? json_get(t, "emailIds")->child : NULL; e; e = e->next)
            if (e->type == J_STR && good_id(e->str) && !jmap_set_has(&a->known[T_EMAIL], e->str) && want.n < 500) jmap_strs_add(&want, e->str);
    Net r = jmap_sync_fetch_full(a, (const char *const *)want.v, want.n, false);
    jmap_strs_free(&want);
    return r;
}
// What we made ourselves comes with the next changes. When it does not, somebody has deleted it at once: made and deleted since the state that we ask from, and of that the server need
// not say anything (RFC 8620, 5.2). It would stand here for ever. So all of them are asked for (1036). ids: those spoken of; NULL: everything is known now
static void made_heard(Acc *a, Type t, const Json *ids) {
    for (const Json *x = ids && ids->type == J_ARR ? ids->child : NULL; x && a->made.n; x = x->next) {
        char it[600];
        snprintf(it, sizeof it, "%c/%.590s", JMAP_TYPES[t].prefix, x->type == J_STR ? x->str : "");
        jmap_set_del(&a->made, it);
    }
}
static bool made_unheard(Acc *a, Type t) { // and none of them is asked after twice
    bool any = false;
    for (u32 i = 0; i < a->made.cap; i++) {
        const char *it = jmap_set_at(&a->made, i);
        if (!it || *it != JMAP_TYPES[t].prefix) continue;
        char key[600];
        snprintf(key, sizeof key, "%s", it);
        jmap_set_del(&a->made, key);
        any = true, i = (u32)-1; // the places of the others may have changed
    }
    return any;
}
// Whether the server has more changes; *n gets worse when something failed
static bool take_changes(Acc *a, const Req *q, const Asked *k, Net *n) {
    char m[40], g[40];
    snprintf(m, sizeof m, "%s/changes", JMAP_TYPES[k->t].name);
    snprintf(g, sizeof g, "%s/get", JMAP_TYPES[k->t].name);
    const Json *c = jmap_req_result(q, k->changes, m);
    const bool beside = k->t != T_EMAIL && k->t != T_BOX; // the mail goes on without a calendar: that one is asked for again by itself (913)
    if (!c) {
        const char *e = jmap_req_error(q, k->changes);
        log_msg("sync: %s: %s", m, e ? e : "no answer");
        if (!e || jmap_is_passing(e) || (k->t == T_SHARE && !str_eq(e, "cannotCalculateChanges"))) { // what the notes had to tell is lost with the state, so only the one word for that counts. All else is read anew without a loss
            if (beside) in_doubt(a, k->t); else *n = NET_LATER; return false; }
        // cannotCalculateChanges, or a state it does not even recognise: from the start, keeping what we have
        jmap_state_forget(a, k->t);
        a->look = true;
        if (k->t == T_EMAIL) fill_reset(a, true); else a->want |= 1u << k->t;
        return false;
    }
    bool whole = true;
    const Json *made = json_get(jmap_req_result(q, k->created, g), "list"), *upd = json_get(jmap_req_result(q, k->updated, g), "list"), *dead = json_get(c, "destroyed");
    const bool notes = k->t == T_SHARE, nothing = notes && !(json_get(c, "created") && json_get(c, "created")->child); // then what stands in the other answer is no matter
    if ((notes ? !made && !nothing : !made || !upd) && k->t != T_EMAIL) { if (beside) in_doubt(a, k->t); else *n = NET_LATER; return false; }
    for (int i = 0; i < (nothing ? 0 : notes ? 1 : 2); i++) { // else what is left out here would never come: the state goes on
        const Json *ids = json_get(c, i ? "updated" : "created");
        Vec(const char *) v = {0};
        for (const Json *x = ids && ids->type == J_ARR ? ids->child : NULL; x; x = x->next) if (x->type == J_STR) vec_push(&v, x->str);
        if (!(i ? upd : made)) { vec_free(&v); continue; }
        const bool all = jmap_whole(v.v, v.n, jmap_req_result(q, i ? k->updated : k->created, g));
        vec_free(&v);
        if (all) continue;
        if (k->t == T_EMAIL) { if (i) upd = NULL; else made = NULL; } else whole = false; // letters: by their names, down to the one that it does not give. Of anything else what it gives is taken, and the state stays where it is: it is asked from there again
    }
    for (const Json *o = notes && made && !nothing ? made->child : NULL; o; o = o->next) { // one that cannot be read: once more. After that it is told that there was something
        if (jmap_note_reads(o) || !json_str(o, "id") || jmap_set_has(&a->notes_odd, json_str(o, "id"))) continue;
        jmap_set_add(&a->notes_odd, json_str(o, "id"));
        whole = false;
    }
    Buf fresh = {0};
    if (k->t == T_EMAIL) {
        Strs strangers = {0};
        for (int i = 0; i < 2 && *n == NET_OK; i++) { // where the answer to all is an error they are asked for by their names: one of them may be the reason
            const Json *got = i ? upd : made, *ids = json_get(c, i ? "updated" : "created");
            if (got) { take_mails(a, jmap_req_result(q, i ? k->updated : k->created, g), !i, i ? &strangers : NULL); continue; }
            Vec(const char *) v = {0};
            for (const Json *x = ids && ids->type == J_ARR ? ids->child : NULL; x; x = x->next) if (x->type == J_STR) vec_push(&v, x->str);
            *n = fetch(a, v.v, v.n, i ? STATE_PROPS : JMAP_EMAIL_META, !i, i ? &strangers : NULL);
            vec_free(&v);
        }
        if (*n == NET_OK) *n = jmap_sync_fetch_known(a, (const char *const *)strangers.v, strangers.n);
        jmap_strs_free(&strangers);
        if (*n != NET_OK) return false;
    } else if (k->t == T_THREAD) {
        if ((*n = threads_whole(a, made)) != NET_OK || (*n = threads_whole(a, upd)) != NET_OK) return false;
    } else if (k->t == T_SHARE) { // only those that are named as new: asked for none, Stalwart 0.15 gives all it has
        const Json *news = json_get(c, "created");
        for (const Json *o = made && !nothing ? made->child : NULL; o; o = o->next) {
            bool is = false;
            for (const Json *x = news && news->type == J_ARR ? news->child : NULL; x && !is; x = x->next) is = x->type == J_STR && str_eq(x->str, json_str(o, "id"));
            if (is && jmap_set_has(&a->notes_had, json_str(o, "id"))) continue; // it came with an answer that left out another one
            if (is && !whole && !jmap_note_reads(o)) continue;
            if (is && !whole) jmap_set_add(&a->notes_had, json_str(o, "id"));
            if (is) buf_ch(&fresh, fresh.n ? ',' : '['), json_write(o, &fresh);
        }
        // Together, as of what was shared and taken back only the end counts; and also when there is nothing: the state goes to the disk only behind what is kept there (jmap_run_share_notes)
        const char *upto = json_str(c, "newState");
        Post *p = jmap_post_new(a, jmap_run_share_notes);
        if (fresh.n) buf_ch(&fresh, ']'), p->json = json_parse(&p->arena, fresh.p, fresh.n);
        p->a = keep_text(&p->arena, upto && whole ? upto : "");
        if (whole) jmap_set_free(&a->notes_had), jmap_set_free(&a->notes_odd), a->doubts[T_SHARE] = 0;
        jmap_post_send(p);
        if (fresh.n) {
            pthread_mutex_lock(&a->mu);
            a->look_session = true; // which accounts there are stands only in the session
            pthread_mutex_unlock(&a->mu);
        }
        buf_free(&fresh);
    } else {
        take_objects(a, k->t, made);
        take_objects(a, k->t, upd);
    }
    Strs ids = {0};
    for (const Json *d = dead && dead->type == J_ARR ? dead->child : NULL; d; d = d->next) if (d->type == J_STR && jmap_set_has(&a->known[k->t], d->str)) jmap_strs_add(&ids, d->str);
    for (const Json *d = k->t == T_EMAIL && !a->parent && dead && dead->type == J_ARR ? dead->child : NULL; d; d = d->next) if (d->type == J_STR) jmap_set_add(&a->buried, d->str);
    gone(a, k->t, &ids);
    jmap_strs_free(&ids);
    if (!whole) { in_doubt(a, k->t); return false; }
    const char *now = json_str(c, "newState");
    bool more = json_bool(c, "hasMoreChanges", false) && !str_eq(now, a->state[k->t]);
    if (k->t != T_SHARE) state_set(a, k->t, now);
    else if (now) free(a->state[T_SHARE]), a->state[T_SHARE] = xstrdup(now);
    if (a->made.n && k->t != T_EMAIL && k->t != T_THREAD) {
        made_heard(a, k->t, json_get(c, "created")), made_heard(a, k->t, json_get(c, "updated")), made_heard(a, k->t, dead);
        if (!more && made_unheard(a, k->t)) jmap_state_forget(a, k->t), a->want |= 1u << k->t;
    }
    return more;
}
static bool drop_missing(Acc *a, Type t, const Set *seen) { // what the server confirms by name. False: not all of it
    Strs dead = {0}, sure = {0};
    const Set *k = &a->known[t];
    for (u32 i = 0; i < k->cap; i++) if (jmap_set_at(k, i) && !jmap_set_has(seen, jmap_set_at(k, i))) jmap_strs_add(&dead, jmap_set_at(k, i));
    char g[40];
    snprintf(g, sizeof g, "%s/get", JMAP_TYPES[t].name);
    for (int at = 0; at < dead.n; at += a->ses->max_get) {
        int n = MIN(dead.n - at, a->ses->max_get);
        Req q;
        jmap_req_start(&q, a->ses);
        int c = jmap_req_get(&q, JMAP_TYPES[t].cap, JMAP_TYPES[t].name, (const char *const *)dead.v + at, n, "[\"id\"]");
        const Json *res = jmap_call(a, &q) == NET_OK ? jmap_req_result(&q, c, g) : NULL, *lost = json_get(res, "notFound");
        Set names = {0};
        for (const Json *x = lost && lost->type == J_ARR ? lost->child : NULL; x; x = x->next) if (x->type == J_STR) jmap_set_add(&names, x->str);
        for (int i = at; i < at + n; i++) if (jmap_set_has(&names, dead.v[i])) jmap_strs_add(&sure, dead.v[i]);
        jmap_set_free(&names);
        jmap_req_free(&q);
    }
    bool all = sure.n == dead.n;
    gone(a, t, &sure);
    jmap_strs_free(&dead); jmap_strs_free(&sure);
    return all;
}
static void drop_all(Acc *a, Type t) {
    Strs dead = {0};
    const Set *k = &a->known[t];
    for (u32 i = 0; i < k->cap; i++) if (jmap_set_at(k, i)) jmap_strs_add(&dead, jmap_set_at(k, i));
    gone(a, t, &dead);
    jmap_strs_free(&dead);
}
// The session names mail, calendars and contacts for everybody who shares anything at all (Stalwart); what is not shared is
// refused then. That is no trouble of the server: it is as if the session had not named it, and what we had of it goes
static bool denied(Acc *a, Cap cap, const char *error) {
    if (!jmap_no_access(a, error)) return false;
    if (a->denied & 1u << cap) return true;
    a->denied |= 1u << cap;
    for (int t = 0; t < T_COUNT; t++) {
        if (JMAP_TYPES[t].cap != cap) continue;
        drop_all(a, (Type)t);
        jmap_state_forget(a, (Type)t);
        a->want &= ~(1u << t);
    }
    if (cap == CAP_MAIL) {
        fill_reset(a, false);
        a->boxes_hash = 0;
        a->fill.begun = a->fill.listed = a->fill.complete = true;
        progress_post(a);
    }
    jmap_db_commit(a->store, false);
    return true;
}
enum { MOVES = 5 }; // so often in a row; a list that never stands still is taken as it came, and asked for again later
static Net sync_paged(Acc *a, Type t) { // all events or contacts, page by page
    char ql[40], g[40];
    snprintf(ql, sizeof ql, "%s/query", JMAP_TYPES[t].name);
    snprintf(g, sizeof g, "%s/get", JMAP_TYPES[t].name);
    Set seen = {0}, named = {0}; // who was given; who stood in the lists
    int full = 0; // pages
    Buf boxes = {0}; // mailboxes go to the model together: one names the one it lies in, and that may come later
    // What goes or comes before the place where we are moves the rest. So the state of the query has to be the same on every page; where the server does not say
    // it, the whole has to come twice the same. Else it is begun again, and in the end it does not count as complete
    char *state = NULL, *order = NULL;
    Net r = NET_OK;
    int again = 0, pages = 0;
    u64 sum = 1, before = 0;
    bool proven = true;
    for (int at = 0; r == NET_OK;) {
        Req q;
        jmap_req_start(&q, a->ses);
        // From which state the changes are asked for: one from before the list was made. What comes between the query and its get is in neither of the two, and a server does one after the other
        int f = -1;
        if (!state && t != T_BOX && a->ses->max_calls > 2) { f = jmap_req_open(&q, JMAP_TYPES[t].cap, g); jw_key(&q.w, "ids"); jw_arr(&q.w); jw_end_arr(&q.w); jmap_req_close(&q); }
        int c = jmap_req_open(&q, JMAP_TYPES[t].cap, ql);
        jw_kint(&q.w, "position", at);
        jw_kint(&q.w, "limit", a->ses->max_get);
        jmap_req_close(&q);
        int l = jmap_req_open(&q, JMAP_TYPES[t].cap, g);
        jmap_req_ref(&q, "#ids", c, ql, "/ids");
        jmap_req_close(&q);
        r = jmap_call(a, &q);
        const Json *found = jmap_req_result(&q, c, ql), *res = jmap_req_result(&q, l, g), *list = json_get(res, "list"), *ids = json_get(found, "ids");
        if (r == NET_OK && denied(a, JMAP_TYPES[t].cap, jmap_req_error(&q, c))) r = NET_REFUSED;
        else if (r == NET_OK && (!list || list->type != J_ARR || !ids || ids->type != J_ARR)) { log_msg("sync: %s: %s", g, jmap_req_error_text(&q, l) ? jmap_req_error_text(&q, l) : "?"); r = NET_REFUSED; const char *no = jmap_req_error(&q, c) ? jmap_req_error(&q, c) : jmap_req_error(&q, l); if (!no || jmap_is_passing(no)) in_doubt(a, t); } // trouble of a moment: without this nobody would ask again in this run, for there is no state from which to ask for changes
        if (r != NET_OK) { jmap_req_free(&q); break; }
        const char *here = json_str(found, "queryState");
        Vec(const char *) v = {0};
        for (const Json *x = ids->child; x; x = x->next) if (x->type == J_STR) vec_push(&v, x->str), sum = hash_bytes(x->str, strlen(x->str) + 1, sum);
        const int most = MIN(a->ses->max_get, (int)json_int(found, "limit", a->ses->max_get)), n = v.n; // it may give fewer at once than it is asked for
        bool good = n == ids->len && json_int(found, "position", at) == at && jmap_whole(v.v, v.n, res) && (!pages || str_eq(here, order));
        vec_free(&v);
        if (good && !pages++ && here) order = xstrdup(here);
        const bool last = good && n < MAX(most, 1);
        if (last && !order && pages > 1 && sum != before) before = sum, good = false; // once more, and the same again
        if (!good && again++ < MOVES) {
            log_msg("sync: %s: the pages do not fit together, once more", g);
            free(order); free(state);
            order = state = NULL;
            boxes.n = 0;
            at = pages = 0;
            sum = 1;
            jmap_set_free(&seen), jmap_set_free(&named);
            jmap_req_free(&q);
            continue;
        }
        proven &= good;
        for (const Json *o = list->child; o; o = o->next) if (json_str(o, "id")) jmap_set_add(&seen, json_str(o, "id"));
        const int had = named.n;
        for (const Json *x = ids->child; x; x = x->next) if (x->type == J_STR) jmap_set_add(&named, x->str);
        const bool endless = n && n >= most && (named.n == had || ++full >= JMAP_PAGES); // as in all_asked: nobody new on a full page
        const char *from = f < 0 ? NULL : json_str(jmap_req_result(&q, f, g), "state");
        if (!from) from = json_str(res, "state");
        if (!state && from) state = xstrdup(from); // of the first page: what changed since comes as changes
        if (t != T_BOX) take_objects(a, t, list);
        for (const Json *o = t == T_BOX ? list->child : NULL; o; o = o->next) buf_ch(&boxes, boxes.n ? ',' : '['), json_write(o, &boxes);
        jmap_req_free(&q);
        if (endless) { proven = false; log_msg("sync: %s: the pages have no end", g); break; }
        if (!n || n < most) break;
        at += n - MIN(n / 2, 20); // a little earlier, as in fill_list: what is deleted meanwhile moves the rest up, and one that slipped through would not come later either (908)
    }
    if (r == NET_OK && boxes.n) {
        Arena arena = {0};
        buf_ch(&boxes, ']');
        const Json *all = json_parse(&arena, boxes.p, boxes.n);
        if (all) take_objects(a, t, all);
        arena_free(&arena);
    }
    buf_free(&boxes);
    if (r == NET_OK) { if (drop_missing(a, t, &seen) && proven) state_set(a, t, state); else in_doubt(a, t); jmap_db_commit(a->store, false); }
    free(state); free(order);
    jmap_set_free(&seen), jmap_set_free(&named);
    return r == NET_REFUSED ? NET_OK : r; // the mail must go on without a calendar
}
static bool sieve_text(Acc *a, const Json *list) { // of the script in force. False: not to be had now
    const Json *on = NULL;
    for (const Json *s = list ? list->child : NULL; s; s = s->next) if (json_bool(s, "isActive", false)) on = s;
    Buf b = {0};
    char err[ERR_TEXT] = "";
    const bool ok = !on || (json_str(on, "blobId") && jmap_download(a, a->http, json_str(on, "blobId"), "script.sieve", "application/sieve", &b, err));
    if (ok) jmap_local_post(a, "sieve", b.p ? b.p : "");
    buf_free(&b);
    return ok;
}
static void take_all(Acc *a, Type t, const Json *res) { // the answer to a get of everything
    const Json *list = json_get(res, "list");
    const char *state = json_str(res, "state");
    if (!list) return;
    if (t == T_SHARE) { state_set(a, t, state); return; } // what was shared before we came is no news
    if (t == T_BOX && !a->parent) {
        bool inbox = false;
        for (const Json *b = list->child; b; b = b->next) inbox |= jmap_role_from_name(json_str(b, "role")) == ROLE_INBOX;
        if (!inbox && (!list->child || jmap_box_by_role(a, ROLE_INBOX))) { in_doubt(a, t); return; }
    }
    if ((t == T_SIEVE || t == T_VACATION) && !list->child && !(a->empty_once & 1u << t) && a->state[t] && !str_eq(a->state[t], state)) { a->empty_once |= 1u << t; in_doubt(a, t); return; }
    a->empty_once &= ~(1u << t);
    if (t == T_BOX) { // the numbers in them change on some servers (Stalwart 0.15) without a new state
        Buf b = {0};
        json_write(list, &b);
        u64 h = hash_bytes(b.p, b.n, 1);
        buf_free(&b);
        if (h == a->boxes_hash) { state_set(a, t, state); return; }
        a->boxes_hash = h;
    } else if (t == T_IDENTITY || t == T_VACATION) {
        Buf b = {0};
        json_write(list, &b);
        const u64 h = hash_bytes(b.p, b.n, 1);
        buf_free(&b);
        if (h == a->few_hash[t] && a->state[t] && str_eq(a->state[t], state)) return;
        a->few_hash[t] = h;
    } else if (t != T_QUOTA && a->state[t] && str_eq(a->state[t], state)) return; // a quota too has a new number without a new state
    if (t == T_VACATION) {
        Buf b = {0};
        json_write(list->child, &b);
        jmap_local_post(a, "vacation", list->child ? b.p : "{}");
        buf_free(&b);
    } else if (t == T_SIEVE) {
        if (!sieve_text(a, list)) { in_doubt(a, t); return; }
    }
    else {
        Set seen = {0};
        for (const Json *o = list->child; o; o = o->next) if (json_str(o, "id")) jmap_set_add(&seen, json_str(o, "id"));
        bool sure = drop_missing(a, t, &seen);
        jmap_set_free(&seen);
        take_objects(a, t, list);
        if (!sure) { in_doubt(a, t); if (t == T_BOX) a->boxes_hash = 0; return; }
        if (a->made.n) made_unheard(a, t);
    }
    state_set(a, t, state);
}
static bool emails_moving(Acc *a) {
    bool any = false;
    for (int i = 0; i < a->ops.n; i++) any |= a->ops.v[i]->op->type <= OP_DESTROY || a->ops.v[i]->op->type == OP_BRING;
    any |= jmap_leaving(a->id, NULL); // into another account
    pthread_mutex_lock(&a->mu);
    for (int i = 0; i < a->incoming.n; i++) any |= a->incoming.v[i]->op->type <= OP_DESTROY;
    pthread_mutex_unlock(&a->mu);
    return any;
}
// The letters that wait on the server for their time. All submissions are looked at, by their number: Stalwart 0.15 finds nothing when it is asked for those that are
// "pending", also when there are some. The latest first: beyond the limit there are only such as have gone long ago, and both Stalwarts, left to themselves, give those that wait last (827).
// That they do come so is looked at, and a server that cannot sort is asked without it. waiting: how many; -1: there are too many to look at, or the server does not say, and nobody knows
// Such a server may hold letters, and nobody could see them there, nor call one off: James. Then they wait here. Kept, for a letter may go before the server is asked
static const char NO_LIST[] = "Xnolist";
static void tell_session(Acc *a, const Session *s);
void jmap_no_list(Acc *a, bool none) {
    if (none == jmap_db_has(a->store, NO_LIST)) return;
    if (none) jmap_db_put(a->store, NO_LIST, "1", 1); else { jmap_db_del(a->store, NO_LIST); return; } // from the next session on it may hold them again
    pthread_mutex_lock(&a->mu);
    a->ses->max_delay = 0;
    pthread_mutex_unlock(&a->mu);
    tell_session(a, a->ses);
}
Net jmap_held_look(Acc *a, int *waiting) {
    enum { ALL = 2000 };
    const int step = MIN(500, a->ses->max_get);
    Net n = NET_OK;
    bool more = true, sorts = true, sorted = true;
    i64 last = INT64_MAX;
    *waiting = 0;
    Set orders = {0};
    for (int at = 0; n == NET_OK && more && at < ALL;) {
        Req q;
        jmap_req_start(&q, a->ses);
        int c = jmap_req_open(&q, CAP_SUBMIT, "EmailSubmission/query");
        jw_kint(&q.w, "position", at); jw_kint(&q.w, "limit", step);
        if (sorts) { jw_key(&q.w, "sort"); jw_raw(&q.w, "[{\"property\":\"sentAt\",\"isAscending\":false}]"); } // so it is called there; it goes by sendAt
        jmap_req_close(&q);
        int g = jmap_req_open(&q, CAP_SUBMIT, "EmailSubmission/get");
        jmap_req_ref(&q, "#ids", c, "EmailSubmission/query", "/ids");
        jw_key(&q.w, "properties"); jw_raw(&q.w, "[\"id\",\"emailId\",\"sendAt\",\"undoStatus\"]");
        jmap_req_close(&q);
        n = jmap_call(a, &q);
        const Json *found = jmap_req_result(&q, c, "EmailSubmission/query"), *ids = json_get(found, "ids"), *list = json_get(jmap_req_result(&q, g, "EmailSubmission/get"), "list");
        if (n == NET_OK && sorts && !at && str_eq(jmap_req_error(&q, c), "unsupportedSort")) { sorts = sorted = false; jmap_req_free(&q); continue; }
        if (n == NET_REFUSED || (n == NET_OK && (!ids || ids->type != J_ARR || !list || list->type != J_ARR))) {
            denied(a, CAP_SUBMIT, jmap_req_error(&q, c));
            if (str_eq(jmap_req_error(&q, c), "unknownMethod")) jmap_no_list(a, true);
            jmap_req_free(&q);
            jmap_set_free(&orders);
            *waiting = -1;
            return NET_OK;
        }
        for (const Json *s = n == NET_OK ? list->child : NULL; s; s = s->next) {
            const i64 when = json_str(s, "sendAt") ? time_parse_iso(json_str(s, "sendAt")) : 0;
            sorted &= when > 0 && when <= last, last = when;
            if (!str_eq(json_str(s, "undoStatus"), "pending") || (json_str(s, "sendAt") && time_parse_iso(json_str(s, "sendAt")) <= time(NULL))) continue; // that one is leaving just now
            ++*waiting;
            jmap_held_adopt(a, s);
            if (json_str(s, "id")) jmap_set_add(&orders, json_str(s, "id"));
        }
        const int got = n == NET_OK ? ids->len : 0;
        more = got && got >= MIN(step, (int)json_int(found, "limit", step));
        at += got;
        jmap_req_free(&q);
    }
    if (n == NET_OK) jmap_no_list(a, false);
    if (n == NET_OK && more && !(sorted && last <= time(NULL))) *waiting = -1;
    else if (n == NET_OK) jmap_held_only(a, &orders);
    jmap_set_free(&orders);
    return n;
}
// Who sees what, by name, of each of which it is not certain (Acc.unsaid): whatever has come without a word about it, and once in each run all, as what was shared by an earlier
// version, or by another program, bears its sign then too. A page at a time. One leaves the set when the server has said it of that very one, and not before; what it does not say
// is asked for again later, and the sign stays as it was
static void shares_open(Acc *a, Type t) {
    char key[600];
    if (a->opened & 1u << t) return;
    a->opened |= 1u << t;
    for (u32 i = 0; i < a->known[t].cap; i++) if (jmap_set_at(&a->known[t], i)) jmap_set_add(&a->unsaid, share_key(key, t, jmap_set_at(&a->known[t], i)));
}
static Net shares_ask(Acc *a, Type t) {
    char g[40], key[600];
    snprintf(g, sizeof g, "%s/get", JMAP_TYPES[t].name);
    Strs ids = {0};
    for (u32 i = 0; i < a->known[t].cap; i++) if (jmap_set_at(&a->known[t], i) && jmap_set_has(&a->unsaid, share_key(key, t, jmap_set_at(&a->known[t], i)))) jmap_strs_add(&ids, jmap_set_at(&a->known[t], i));
    Net r = NET_OK;
    int left = 0;
    for (int at = 0; at < ids.n && r == NET_OK; at += a->ses->max_get) { // one that fails says nothing about the others, nor about the next time
        Req q;
        const int n = MIN(ids.n - at, a->ses->max_get);
        jmap_req_start(&q, a->ses);
        const int c = jmap_req_get(&q, JMAP_TYPES[t].cap, JMAP_TYPES[t].name, (const char *const *)ids.v + at, n, "[\"id\",\"shareWith\"]");
        r = jmap_call(a, &q);
        const Json *res = jmap_req_result(&q, c, g), *list = json_get(res, "list");
        if (r == NET_OK && jmap_req_error(&q, c)) log_msg("sync: %s: who sees them: %s", g, jmap_req_error(&q, c));
        for (int i = at; i < at + n && r == NET_OK; i++) {
            const char *id = ids.v[i];
            const Json *o = NULL;
            int times = 0;
            for (const Json *x = list && list->type == J_ARR ? list->child : NULL; x; x = x->next) if (str_eq(json_str(x, "id"), id)) o = x, times++;
            if (!times && jmap_said_gone(res, id)) { jmap_set_del(&a->unsaid, share_key(key, t, id)); continue; }
            if (times != 1 || !jmap_shares_read(json_get(o, "shareWith"))) { left++; continue; }
            const bool now = in_shares(json_get(o, "shareWith"));
            jmap_set_del(&a->unsaid, share_key(key, t, id));
            if (now == jmap_set_has(&a->shared, share_key(key, t, id))) { share_note(a, t, id, now); continue; }
            Buf b = {0};
            Arena arena = {0};
            share_note(a, t, id, now);
            key_of(key, sizeof key, JMAP_TYPES[t].prefix, id);
            const Json *kept = jmap_db_get(a->store, key, &b) ? json_parse(&arena, b.p, b.n) : NULL;
            static const char *const MARKS[] = {"{\"" SHARED_MARK "\":false,\"shareWith\":null}", "{\"" SHARED_MARK "\":true,\"shareWith\":null}"};
            if (kept) jmap_object_tell(a, t, jmap_json_patched(&arena, kept, json_parse(&arena, MARKS[now], strlen(MARKS[now]))));
            arena_free(&arena);
            buf_free(&b);
        }
        jmap_req_free(&q);
    }
    if (left) in_doubt(a, t);
    if (r == NET_OK) jmap_db_commit(a->store, false);
    jmap_strs_free(&ids);
    return r;
}
static Net sync_types(Acc *a) { // everything in a->want
    Net r = NET_OK;
    for (int t = 0; t < T_COUNT; t++) if (!a->ses->account[JMAP_TYPES[t].cap] || a->denied & 1u << JMAP_TYPES[t].cap) a->want &= ~(1u << t);
    if (a->fill.complete) a->want &= ~(1u << T_THREAD); // we have every letter: nothing to complete
    if (a->blind) a->want &= ~(1u << T_EVENT | 1u << T_CONTACT | 1u << T_CALENDAR | 1u << T_BOOK); // what is known of these is all that can still say whose server it is: fetched anew it would be gone. They are asked for when that is known (blind_set)
    if (a->parent) a->want &= ~(1u << T_SHARE); // the account through which it came hears of that
    if (!a->state[T_EMAIL]) a->want &= ~(1u << T_EMAIL); // the first sync asks for the state itself
    // Counts from the server know nothing of the changes that are still on their way; the ops ask for them again when they are done
    if (emails_moving(a) && a->state[T_BOX]) a->want &= ~(1u << T_BOX), a->boxes_hash = 0; // the next ones are told, also when they are as before: here it was counted on meanwhile (1232)
    static const Type SHARES[] = {T_BOX, T_CALENDAR, T_BOOK};
    for (int i = 0; i < COUNT(SHARES) && !a->parent; i++) shares_open(a, SHARES[i]);
    while (a->want && r == NET_OK && !atomic_load(&a->stop)) {
        Req q;
        Asked asked[T_COUNT];
        int all[T_COUNT], n = 0, paged = -1, named = -1;
        u32 taken = 0;
        for (int t = 0; t < T_COUNT; t++) all[t] = -1;
        jmap_req_start(&q, a->ses);
        for (int t = 0; t < T_COUNT; t++) {
            if (!(a->want & 1u << t) || t == T_SUBMISSION) continue;
            bool changes = JMAP_TYPES[t].changes && a->state[t] && !(t == T_BOX && a->known[t].n < a->ses->max_get / 2); // mailboxes are few: all of them, see take_all
            if (!changes && JMAP_TYPES[t].paged) { if (paged < 0) paged = t; continue; }
            if (q.n + (changes ? 3 : t == T_CALENDAR || t == T_SHARE ? 2 : 1) > MAX(a->ses->max_calls, 3)) break;
            if (changes) ask_changes(a, &q, (Type)t, &asked[n++]);
            else if (t == T_SHARE) { // only its state: what was shared before we came is no news. One of them is asked for, as Stalwart 0.15 gives all when it is asked for none
                const int one = jmap_req_open(&q, CAP_PRINCIPALS, "ShareNotification/query");
                jw_kint(&q.w, "limit", 1);
                jmap_req_close(&q);
                all[t] = jmap_req_open(&q, CAP_PRINCIPALS, "ShareNotification/get");
                jmap_req_ref(&q, "#ids", one, "ShareNotification/query", "/ids");
                jmap_req_close(&q);
            } else if (t == T_THREAD) { // only its state: the letters bring their threads along
                char g[40];
                snprintf(g, sizeof g, "%s/get", JMAP_TYPES[t].name);
                all[t] = jmap_req_open(&q, JMAP_TYPES[t].cap, g);
                jw_key(&q.w, "ids"); jw_arr(&q.w); jw_end_arr(&q.w);
                jmap_req_close(&q);
            } else all[t] = jmap_req_get(&q, JMAP_TYPES[t].cap, JMAP_TYPES[t].name, NULL, 0, NULL);
            if (t == T_CALENDAR) named = jmap_req_get(&q, CAP_CALENDAR, "Calendar", NULL, 0, "[\"id\",\"isVisible\"]"); // else some do not say it
            taken |= 1u << t;
        }
        if (!taken) {
            jmap_req_free(&q);
            if (paged < 0) break;
            a->want &= ~(1u << paged);
            r = sync_paged(a, (Type)paged);
            continue;
        }
        r = jmap_call(a, &q);
        if (r == NET_OK) {
            a->want &= ~taken;
            u32 more = 0;
            for (int t = 0; t < T_COUNT; t++) {
                char g[40];
                snprintf(g, sizeof g, "%s/get", JMAP_TYPES[t].name);
                a->cals_named = t == T_CALENDAR && named >= 0 ? json_get(jmap_req_result(&q, named, g), "list") : NULL;
                const Json *boxes = t == T_BOX && all[t] >= 0 ? json_get(jmap_req_result(&q, all[t], g), "list") : NULL;
                if (t == T_BOX && all[t] >= 0 && (str_eq(jmap_req_error(&q, all[t]), "requestTooLarge") || (boxes && boxes->type == J_ARR && boxes->len >= a->ses->max_get))) { // or, without a word, only so many of them (Stalwart 0.15). // more mailboxes than it gives at once: without them no letter could go, for nobody knows where to
                    r = sync_paged(a, T_BOX);
                    if (r == NET_REFUSED) r = NET_OK;
                    continue;
                }
                if (all[t] >= 0 && !jmap_req_result(&q, all[t], g) && !jmap_req_error(&q, all[t])) { in_doubt(a, (Type)t); a->cals_named = NULL; continue; } // that was no answer
                if (all[t] >= 0 && (t == T_THREAD || !denied(a, JMAP_TYPES[t].cap, jmap_req_error(&q, all[t])))) take_all(a, (Type)t, jmap_req_result(&q, all[t], g));
                a->cals_named = NULL;
            }
            for (int i = 0; i < n && r == NET_OK; i++) if (take_changes(a, &q, &asked[i], &r)) more |= 1u << asked[i].t;
            if (r == NET_OK) jmap_db_commit(a->store, false); // the objects and the state that goes with them, in one
            a->want |= more;
            if (r != NET_OK) a->want |= taken;
        }
        jmap_req_free(&q);
    }
    for (int i = 0; i < COUNT(SHARES) && r == NET_OK && a->unsaid.n && !a->parent && a->ses->account[CAP_PRINCIPALS]; i++)
        if (a->ses->account[JMAP_TYPES[SHARES[i]].cap] && a->state[SHARES[i]]) r = shares_ask(a, SHARES[i]);
    int waiting;
    if (r == NET_OK && a->want & 1u << T_SUBMISSION && (r = jmap_held_look(a, &waiting)) == NET_OK) a->want &= ~(1u << T_SUBMISSION), jmap_db_commit(a->store, false);
    return r;
}

// ── Older letters and searches ──────────────────────────────────
static void no_older(Acc *a, const char *box) {
    Post *p = jmap_post_new(a, jmap_run_no_older);
    if (box) p->a = arena_strndup(&p->arena, box, strlen(box));
    jmap_post_send(p);
}
static Net older(Acc *a, const char *box) { // letters come, or the word that there are none: else the list asks again at once
    if (a->fill.complete) { no_older(a, NULL); return NET_OK; }
    if (!*box) { a->fill.limit = MAX(a->fill.limit, a->fill.next) + OLDER_STEP; return NET_OK; }
    Net r = NET_OK;
    int found = 0;
    for (int at = 0; r == NET_OK && found < 100;) {
        Req q;
        Strs want = {0};
        jmap_req_start(&q, a->ses);
        int c = jmap_req_open(&q, CAP_MAIL, "Email/query");
        jw_key(&q.w, "filter"); jw_obj(&q.w); jw_kstr(&q.w, "inMailbox", box); jw_end_obj(&q.w);
        jw_key(&q.w, "sort"); jw_raw(&q.w, "[{\"property\":\"receivedAt\",\"isAscending\":false}]");
        jw_kint(&q.w, "position", at);
        jw_kint(&q.w, "limit", LIST_PAGE);
        jmap_req_close(&q);
        r = jmap_call(a, &q);
        const Json *ids = json_get(jmap_req_result(&q, c, "Email/query"), "ids");
        if (r == NET_OK && (!ids || ids->type != J_ARR)) r = NET_LATER; // no answer to this is no word that there are none
        int n = 0; // as many as were looked at: the next turn begins behind those
        for (const Json *i = r == NET_OK ? ids->child : NULL; i && want.n < 200; i = i->next, n++)
            if (i->type == J_STR && good_id(i->str) && !jmap_set_has(&a->known[T_EMAIL], i->str)) jmap_strs_add(&want, i->str);
        if (r == NET_OK) r = jmap_sync_fetch_full(a, (const char *const *)want.v, want.n, false);
        for (int i = 0; i < want.n; i++) found += jmap_set_has(&a->known[T_EMAIL], want.v[i]); // one that it lists and does not give is none that comes: asked for again it would be the same
        at += n;
        jmap_strs_free(&want);
        jmap_req_free(&q);
        if (!n) break;
    }
    if (r == NET_OK && !found) no_older(a, box);
    return r;
}
static bool newer_search(Acc *a) {
    pthread_mutex_lock(&a->mu);
    bool newer = a->query;
    pthread_mutex_unlock(&a->mu);
    return newer || atomic_load(&a->stop);
}
void jmap_search_over(Acc *a, int token, SearchEnd how) {
    Post *p = jmap_post_new(a, jmap_run_search);
    p->num = token;
    p->kind = how;
    p->heir = true; // somebody may have signed in anew meanwhile, and still waits for it
    jmap_post_send(p);
}
static Net search(Acc *a, const char *filter, int token) {
    Net r = NET_OK;
    SearchEnd end = SEARCH_GOES_ON;
    if (!a->ses->account[CAP_MAIL] || a->denied & 1u << CAP_MAIL) { jmap_search_over(a, token, SEARCH_DONE); return r; } // only a calendar is shared
    for (int at = 0; !end;) {
        if (newer_search(a)) { end = SEARCH_CUT; break; }
        Req q;
        jmap_req_start(&q, a->ses);
        int c = jmap_req_open(&q, CAP_MAIL, "Email/query"), page = at < SEARCH_FULL ? 100 : 1; // the last one: is there more?
        jw_key(&q.w, "filter"); jw_raw(&q.w, filter);
        jw_key(&q.w, "sort"); jw_raw(&q.w, "[{\"property\":\"receivedAt\",\"isAscending\":false}]");
        jw_kint(&q.w, "position", at);
        jw_kint(&q.w, "limit", page);
        jmap_req_close(&q);
        r = called(a, &q, jmap_ask_there(&q, a, a->line, a->ses->auth)); // somebody's words
        if (a->stranger) { jmap_req_free(&q); return r; } // it is looked, and then asked again
        const Json *ids = r == NET_OK ? json_get(jmap_req_result(&q, c, "Email/query"), "ids") : NULL;
        const int n = ids && ids->type == J_ARR ? ids->len : 0;
        if (r != NET_OK || !ids) { // not now, or not this: the local results have to do
            if (r == NET_OK) log_msg("search: %s for %s", jmap_req_error_text(&q, c) ? jmap_req_error_text(&q, c) : "refused", filter);
            end = r == NET_OFFLINE && !a->bar ? SEARCH_OFFLINE : SEARCH_FAILED;
            if (a->bar) a->bar = BAR_NONE, r = NET_OK; // what is here has to do
            jmap_req_free(&q);
            break;
        }
        if (at >= SEARCH_FULL) { end = n ? SEARCH_MOST : SEARCH_DONE; jmap_req_free(&q); break; }
        Strs want = {0};
        Post *p = jmap_post_new(a, jmap_run_search);
        p->num = token;
        p->ids = arena_alloc(&p->arena, (size_t)n * sizeof *p->ids + 1);
        for (const Json *i = n ? ids->child : NULL; i; i = i->next) {
            if (i->type != J_STR || !good_id(i->str)) continue;
            p->ids[p->n++] = keep_text(&p->arena, i->str);
            if (!jmap_set_has(&a->known[T_EMAIL], i->str)) jmap_strs_add(&want, i->str);
        }
        r = jmap_sync_fetch_full(a, (const char *const *)want.v, want.n, false); // the letters first, then that they match
        at += n;
        if (r != NET_OK) end = r == NET_OFFLINE ? SEARCH_OFFLINE : SEARCH_FAILED; // some of these are not here
        else if (!n) end = SEARCH_DONE; // not when it is less than was asked for: some servers give fewer at once
        jmap_post_send(p);
        jmap_strs_free(&want);
        jmap_req_free(&q);
    }
    jmap_search_over(a, token, end);
    return r;
}
static bool prefetch_step(Acc *a) {
    const char *ids[10];
    Strs taken = {0};
    int n = 0;
    while (a->prefetch.n && n < COUNT(ids)) {
        char key[300], *id = a->prefetch.v[--a->prefetch.n];
        jmap_body_key(a, id, key);
        vec_push(&taken, id);
        if (jmap_set_has(&a->known[T_EMAIL], id) && !jmap_cache_has(key)) ids[n++] = id;
    }
    bool ok = !n || jmap_bodies_fetch(a, a->http, ids, n, false);
    jmap_strs_free(&taken);
    return ok;
}

// ── From the disk ───────────────────────────────────────────────
typedef struct { const char *key, *val; size_t n; } Half;
typedef struct { Half e, m; i64 date; } Pair;
typedef struct { Acc *a; Vec(Pair) mails; struct { u64 hash; int at; } *slots; u32 cap; Buf lists[T_COUNT]; Arena keys; } Load;
static void load_one(const char *key, const char *val, size_t n, void *user) {
    Load *l = user;
    Acc *a = l->a;
    const char *id = key + 1;
    if (*key == 'E' || *key == 'M') {
        u64 h = hash_str(id) | 1;
        u32 i = (u32)(h >> 8) & (l->cap - 1);
        while (l->slots[i].hash && l->slots[i].hash != h) i = (i + 1) & (l->cap - 1);
        if (!l->slots[i].hash) { l->slots[i].hash = h; l->slots[i].at = l->mails.n; vec_push(&l->mails, (Pair){0}); }
        Pair *p = &l->mails.v[l->slots[i].at];
        Half half = {keep_text(&l->keys, id), val, n};
        if (*key == 'E') { p->e = half; p->date = jmap_mail_packed_date(val, n); } else p->m = half;
        return;
    }
    if (*key == 'S') {
        for (int t = 0; t < T_COUNT; t++) if (str_eq(JMAP_TYPES[t].name, id)) { free(a->state[t]); a->state[t] = xstrndup(val, n); }
        return;
    }
    if (*key == 'U') { jmap_held_load(a, id, val, n); return; }
    if (str_eq(key, SEEN_STATE)) { free(a->seen_state), a->seen_state = xstrndup(val, n); return; }
    if (str_eq(key, "Xblind")) { a->blind = true, a->blind_from = strtoull(arena_strndup(&l->keys, val, n), NULL, 10); return; }
    if (str_eq(key, "Xfull")) { a->fill.complete = a->fill.begun = a->fill.listed = true; return; }
    if (str_eq(key, "Xcaps")) {
        Arena arena = {0};
        const Json *j = json_parse(&arena, val, n);
        Post *p = jmap_post_new(a, jmap_run_session);
        p->kind = (int)json_int(j, "caps", 0);
        p->num = json_bool(j, "later", false);
        jmap_post_send(p);
        arena_free(&arena);
        return;
    }
    for (int t = 0; t < T_COUNT; t++)
        if (JMAP_TYPES[t].prefix == *key) {
            buf_str(&l->lists[t], l->lists[t].n ? "," : "[");
            buf_add(&l->lists[t], val, n);
        }
}
static int by_date(const void *x, const void *y) {
    i64 a = ((const Pair *)x)->date, b = ((const Pair *)y)->date;
    return (a < b) - (a > b);
}
static void load(Acc *a) {
    char name[40];
    double t0 = now_s();
    snprintf(name, sizeof name, "mail-%d", a->id);
    Db *store = jmap_key_known() ? jmap_db_open(name) : jmap_db_memory(name);
    pthread_mutex_lock(&a->mu); // engine_object reads it
    a->store = store;
    pthread_mutex_unlock(&a->mu);
    Load l = {.a = a, .cap = 1024};
    while (l.cap < (u32)jmap_db_count(a->store) * 2) l.cap *= 2;
    l.slots = xcalloc(l.cap, sizeof *l.slots);
    a->fill.limit = BACKFILL_MAX;
    a->fill.shown = -1;
    jmap_db_each(a->store, "", load_one, &l);
    // Mailboxes before letters, calendars before events
    for (int t = 0; t < T_COUNT; t++) {
        if (!l.lists[t].n) continue;
        buf_ch(&l.lists[t], ']');
        Arena arena = {0};
        const Json *list = json_parse(&arena, l.lists[t].p, l.lists[t].n);
        for (const Json *o = list ? list->child : NULL; o; o = o->next) {
            const char *id = json_str(o, "id");
            if (!good_id(id)) continue;
            jmap_set_add(&a->known[t], id);
            if (t == T_BOX) box_note(a, o);
            if (can_be_shared(a, (Type)t)) share_note(a, (Type)t, id, json_get(o, "shareWith") ? in_shares(json_get(o, "shareWith")) : json_bool(o, SHARED_MARK, false));
            if (t == T_EVENT) event_ailing(a, o);
            if (t == T_CONTACT) jmap_map_put(&a->uids, id, json_str(o, "uid") ? json_str(o, "uid") : id);
            if ((t == T_CALENDAR || t == T_BOOK) && (json_bool(o, "isDefault", false) || a->known[t].n == 1)) jmap_ref_set(a, t == T_BOOK ? "#book" : "#calendar", id);
        }
        objects_post(a, (Type)t, l.lists[t].p, l.lists[t].n);
        arena_free(&arena);
        buf_free(&l.lists[t]);
    }
    if (l.mails.n) qsort(l.mails.v, (size_t)l.mails.n, sizeof *l.mails.v, by_date);
    for (int i = 0; i < l.mails.n; i++) if (l.mails.v[i].e.key) vec_push(&a->ages, ((Aged){xstrdup(l.mails.v[i].e.key), l.mails.v[i].date}));
    a->aged = false;
    Post *p = NULL;
    int lost = 0;
    bool stray = false; // a letter that lies in no mailbox we know: the mailbox is no longer shared
    for (int i = 0; i < l.mails.n; i++) {
        const Pair *x = &l.mails.v[i];
        if (!x->e.key || !x->m.key) { lost++; continue; }
        if (!p) p = jmap_post_new(a, jmap_run_mails), p->flag = true;
        Mail m = {0};
        if (!jmap_mail_unpack(&p->arena, x->e.val, x->e.n, &m)) { lost++; continue; }
        if (!jmap_mail_unpack_state(&p->arena, x->m.val, x->m.n, &m)) { jmap_mail_free(&m); lost++; continue; }
        m.jid = keep_text(&p->arena, x->e.key);
        m.send_at = jmap_held_at(a, m.jid);
        bool lies = false;
        for (int k = 0; k < m.n_boxes && !lies; k++) lies = jmap_set_has(&a->known[T_BOX], m.boxes[k]);
        stray |= !lies;
        jmap_set_add(&a->known[T_EMAIL], m.jid);
        prefetch_add(a, &m, false);
        vec_push(&p->mails, m);
        if (p->mails.n == 1000) { jmap_post_send(p); p = NULL; }
    }
    if (p) jmap_post_send(p);
    if (lost || jmap_db_damaged(a->store)) { // compare everything with the server again
        for (int t = 0; t < T_COUNT; t++) if (t != T_SHARE) jmap_state_forget(a, (Type)t); // of the notes nothing lies here but how far they were told: what came since would be no news
        fill_reset(a, true);
        jmap_db_commit(a->store, false);
    }
    if (!a->state[T_EMAIL]) fill_reset(a, a->known[T_EMAIL].n > 0);
    a->recount |= stray;
    progress_post(a);
    log_msg("sync: %s: %d letters from the disk in %.0f ms", name, a->known[T_EMAIL].n, (now_s() - t0) * 1000);
    jmap_db_loaded(a->store);
    vec_free(&l.mails);
    arena_free(&l.keys);
    free(l.slots);
    jmap_post_send(jmap_post_new(a, jmap_run_loaded));
}

// ── Connecting ──────────────────────────────────────────────────
static void session_swap(Acc *a, Session *s) {
    pthread_mutex_lock(&a->mu);
    Session *old = a->ses;
    a->ses = s;
    pthread_cond_broadcast(&a->slot);
    pthread_mutex_unlock(&a->mu);
    jmap_session_drop(old);
}
static void tell_shared(Acc *a, const Session *s) { // what others let this person see
    Post *p = jmap_post_new(a, jmap_run_shared);
    p->ids = arena_alloc(&p->arena, (size_t)s->all.n * 3 * sizeof *p->ids + 1);
    for (int i = 0; i < s->all.n; i++) {
        const Shared *x = &s->all.v[i];
        if (x->ours || !(x->caps & (1u << CAP_MAIL | 1u << CAP_CALENDAR | 1u << CAP_CONTACTS))) continue;
        p->ids[p->n++] = keep_text(&p->arena, x->jid);
        p->ids[p->n++] = keep_text(&p->arena, x->name);
        p->ids[p->n++] = keep_text(&p->arena, x->readonly ? "r" : "");
    }
    jmap_post_send(p);
}
static char *whose_now(const Acc *a) { // where the session came from, and the account in it with what it is for; NULL: it names none
    static const Cap CAPS[] = {CAP_MAIL, CAP_CALENDAR, CAP_CONTACTS, CAP_SUBMIT};
    const char *id = NULL, *url = a->ses->url ? a->ses->url : a->my_url, *host = url ? strstr(url, "://") : NULL;
    int k = 0;
    while (k < COUNT(CAPS) - 1 && !a->ses->account[CAPS[k]]) k++;
    id = a->ses->account[CAPS[k]];
    if (!id || !host) return NULL;
    Buf b = {0};
    buf_fmt(&b, "%.*s %d %s", (int)(host - url + 3 + (ptrdiff_t)strcspn(host + 3, "/?#")), url, k, id);
    return b.p;
}
static int caps_of(const Session *s) { int caps = s->sieve_ids ? 1 << CAP_COUNT : 0; for (int i = 0; i < CAP_COUNT; i++) if (s->account[i]) caps |= 1 << i; return caps; }
static void tell_session(Acc *a, const Session *s) {
    Post *p = jmap_post_new(a, jmap_run_session);
    p->kind = caps_of(s);
    p->num = s->max_delay > 0;
    p->uid = (u64)s->max_files;
    p->x = (double)s->max_upload;
    jmap_post_send(p);
    char json[80];
    snprintf(json, sizeof json, "{\"caps\":%d,\"later\":%s}", caps_of(s), s->max_delay > 0 ? "true" : "false");
    Buf was = {0};
    if (!jmap_db_get(a->store, "Xcaps", &was) || !str_eq(was.p, json)) jmap_db_put(a->store, "Xcaps", json, strlen(json));
    buf_free(&was);
}
static Net here_is(Acc *a, bool looked) { // connected, and whose it is is known: the jobs that waited for that may start. looked: over this connection, and all of it was answered by that one
    const u64 who = *a->whose_is ? strtoull(a->whose_is, NULL, 16) | 2 : 2; // 2: it names no account
    Line *l = a->line;
    if (looked && !l->begun) { // nothing is known here, and so nothing was asked: whoever answers is the right one
        Req q;
        jmap_req_start(&q, a->ses);
        jmap_req_open(&q, CAP_CORE, "Core/echo");
        jmap_req_close(&q);
        const Net n = jmap_call(a, &q);
        jmap_req_free(&q);
        if (n != NET_OK && n != NET_REFUSED) return n;
    }
    if (looked) {
        for (int i = 0; i < ST_COUNT; i++) free(l->state[i]), l->state[i] = l->seen[i], l->seen[i] = NULL;
        if (a->mark != who) l->quick = 0; // another server had come: no wonder that the connection was gone
        l->who = who, l->over = l->piece, l->looked_at = now_s();
        if (now_s() - l->quick_at > 60) l->quick = 0; // it may have learned to keep them
        l->closed = l->closes || l->quick >= 3; // it says so; or each time it was gone before anything could follow. Once says nothing: any connection may break
        l->begun = false;
    }
    pthread_mutex_lock(&a->mu);
    a->here = true;
    if (looked) a->mark = who;
    if (looked && l->over) { const int at = a->n_proved++ % COUNT(a->proved); a->proved[at].over = l->over; snprintf(a->proved[at].store, sizeof a->proved[at].store, "%s", a->whose_is); }
    pthread_cond_broadcast(&a->job);
    pthread_mutex_unlock(&a->mu);
    return NET_OK;
}
static void session_use(Acc *a, Session *s) {
    if (jmap_db_has(a->store, NO_LIST)) s->max_delay = 0;
    pthread_mutex_lock(&a->mu); // from the moment that the session is there nothing goes by it that was meant for another one
    Session *old = a->ses;
    a->ses = s;
    char *whose = whose_now(a);
    a->whose_sure &= !whose || str_eq(whose, a->whose);
    free(whose);
    if (!old || !a->whose_sure) a->here = false;
    if (!old) memset(a->knows, 0, sizeof a->knows); // it may have been started anew, as another version
    free(a->why);
    a->why = NULL;
    pthread_cond_broadcast(&a->slot);
    pthread_mutex_unlock(&a->mu);
    jmap_session_drop(old);
    tell_session(a, s);
    if (!a->parent) tell_shared(a, s);
    // Of a calendar alone there is no mail to fetch; and mail may be shared later
    if (!s->account[CAP_MAIL]) a->fill.begun = a->fill.listed = a->fill.complete = true;
    else if (!a->state[T_EMAIL] && a->fill.complete) fill_reset(a, false);
}
static void no_session(Acc *a, AccState st, const char *why) {
    pthread_mutex_lock(&a->mu);
    Session *old = a->ses;
    a->ses = NULL;
    free(a->why);
    a->why = xstrdup(why);
    pthread_mutex_unlock(&a->mu);
    jmap_session_drop(old);
    jmap_post_state(a, st, why);
    jmap_jobs_fail(a, why);
}
static Net renew(Acc *a, u64 gen, char err[ERR_TEXT]) { // another token, for this account and all that share it
    bool ours, unsaved;
    Net n = jmap_cred_renew(a->cred, a->http, gen, &(Trust){NULL, &a->hosts}, &ours, &unsaved, err, &a->stop);
    if (n != NET_OK) return n;
    if (ours) { // the others must not take back what this one has to say
        Post *p = jmap_post_new(a, jmap_run_unsaved);
        if (unsaved) p->a = keep_text(&p->arena, err);
        jmap_post_send(p);
    }
    a->renewed = now_s();
    if (!a->ses) return n;
    u64 now;
    char *secret = jmap_cred_secret(a->cred, &now, NULL), *auth = jmap_auth_header(a->my_user, secret ? secret : "", a->cred->token);
    Session *s = jmap_session_again(a->ses, auth);
    s->cred = now;
    session_swap(a, s);
    if (secret) wipe(secret, strlen(secret));
    wipe(auth, strlen(auth));
    free(secret);
    free(auth);
    return n;
}
static bool runs_out(Acc *a) { // the token, any moment now
    i64 when;
    if (!a->cred->oauth) return false;
    char *s = jmap_cred_secret(a->cred, NULL, &when);
    if (s) wipe(s, strlen(s));
    free(s);
    return s && when && time(NULL) >= when;
}
static Net connect_now(Acc *a, char err[ERR_TEXT]) {
    Session *s = NULL;
    char *url = NULL, *user = NULL;
    Net n = NET_REFUSED;
    if (!a->has_secret) {
        if (*a->no_secret) snprintf(err, ERR_TEXT, "%s", a->no_secret);
        // A keyring that is started by hand is simply not there yet. The one who reads this knows which it is
        else snprintf(err, ERR_TEXT, a->cred->oauth ? tr("The sign-in for %.120s was not found. If your keyring is a program of its own, start it and refresh. Otherwise sign in again.")
                                               : tr("The password for %.120s was not found. If your keyring is a program of its own, start it and refresh. Otherwise enter it again in the settings."), a->login);
        return NET_AUTH;
    }
    u64 gen;
    for (int pass = 0; pass < 2; pass++) {
        char *secret = jmap_cred_secret(a->cred, &gen, NULL);
        if (pass || runs_out(a)) { // too old, or not accepted any more
            n = renew(a, gen, err);
            if (secret) wipe(secret, strlen(secret));
            free(secret);
            if (n != NET_OK) return n;
            secret = jmap_cred_secret(a->cred, &gen, NULL);
        }
        n = jmap_connect(a->http, a->my_url, &(Login){.email = a->login, .user = a->my_user, .secret = secret, .token = a->cred->token || a->cred->oauth, .hosts = &a->hosts}, &s, &url, &user, err);
        if (secret) wipe(secret, strlen(secret));
        free(secret);
        if (n != NET_AUTH || !a->cred->oauth) break;
    }
    if (n == NET_AUTH && a->cred->oauth) snprintf(err, ERR_TEXT, "%s", tr("The server does not accept this sign-in any more. Sign in again."));
    if (n == NET_OK && a->jid && !jmap_session_for(s, a->jid)) {
        jmap_session_drop(s);
        snprintf(err, ERR_TEXT, "%s", tr("This is no longer shared with you."));
        n = NET_REFUSED;
    }
    if (n == NET_OK) {
        if (!str_eq(url, a->my_url) || !str_eq(user, a->my_user)) {
            free(a->my_url); free(a->my_user);
            a->my_url = xstrdup(url); a->my_user = xstrdup(user);
            Post *p = jmap_post_new(a, jmap_run_found);
            p->a = keep_text(&p->arena, url);
            p->b = keep_text(&p->arena, user);
            jmap_post_send(p);
        }
        s->cred = gen;
        session_use(a, s);
        if (!a->parent && !a->has_push && s->events) a->has_push = !pthread_create(&a->push, NULL, jmap_push_main, a);
    }
    free(url);
    free(user);
    return n;
}

// ── The loop ────────────────────────────────────────────────────
static bool inputs(const Acc *a) { // under mu
    bool any = a->incoming.n || a->again.n || a->arrived.n || a->look_now || a->look_soon || a->look_session || a->share_said || a->sync_now || a->try_now || a->keyring || a->unkept || (a->unsure.n && now_s() >= a->retry_at) || a->older.n || a->query || a->leaving || a->lend || atomic_load(&a->stop);
    for (int t = 0; t < T_COUNT; t++) any |= a->pushed[t] != NULL;
    return any;
}
static void wait_until(Acc *a, double when) {
    pthread_mutex_lock(&a->mu);
    if (!inputs(a)) {
        struct timespec t = {(time_t)when, (long)((when - floor(when)) * 1e9)};
        pthread_cond_timedwait(&a->wake, &a->mu, &t);
    }
    pthread_mutex_unlock(&a->mu);
}
static void failed(Acc *a, Net n, const char *err) {
    a->look = true; // it may be another one that comes back
    // A server that errs now and then lets most of it through: then the pause begins anew, or a letter in ten steps would take half an hour (533). One that is
    // down lets nothing through, and the pause grows as ever; and what the server itself asks for (Retry-After) holds in any case
    if (a->onward) a->failures = 0;
    a->onward = false;
    a->failures++;
    double pause = MAX(jmap_backoff(a->failures - 1, n == NET_OFFLINE ? 60 : 120), a->wait);
    a->wait = 0;
    a->retry_at = n == NET_AUTH ? INFINITY : now_s() + pause;
    if (n == NET_AUTH) no_session(a, ACC_AUTH, err);
    else if (n == NET_OFFLINE) no_session(a, ACC_OFFLINE, err);
    else if (!a->ses || a->failures > 3) no_session(a, ACC_ERROR, err);
}
static void put_back(Acc *a, char *query, int token) { // a search that could not be done just now
    pthread_mutex_lock(&a->mu);
    const bool newer = a->query;
    if (newer) free(query);
    else { a->query = query; a->query_token = token; }
    pthread_mutex_unlock(&a->mu);
    if (newer) jmap_search_over(a, token, SEARCH_CUT);
}
static const char *pause_text(PutOff is) {
    const Bar bar = is == PUT_FILES ? BAR_FILES : is == PUT_STATE ? BAR_STATE : is == PUT_BUSY ? BAR_BUSY : BAR_NONE;
    return bar ? jmap_bar_text(bar) : is == PUT_LOST ? tr("The server lost a letter before sending it. Fosta kept it and will try again.")
                          : tr("The mail server takes no more letters just now. Yours are kept, and Fosta sends them as soon as it may.");
}
static void run_put_off(Acc *a, Post *p) { // beside whatever else there is to say about the account
    Account *m = a ? account_get(a->id) : NULL;
    const PutOff is = (PutOff)p->num;
    bool ours = false;
    for (PutOff x = PUT_PAUSE; m && m->error && x <= PUT_BUSY; x++) ours |= str_eq(m->error, pause_text(x));
    if (!m || (is ? m->state != ACC_OK || (m->error && !ours) || (m->error && str_eq(m->error, pause_text(is))) : !ours)) return;
    for (PutOff x = PUT_FILES; x <= PUT_BUSY; x++) if (x != is) account_unsay(m, pause_text(x));
    if (is >= PUT_FILES && !str_eq(m->error, pause_text(is))) account_say(m, pause_text(is)); // in the bar, too: it may be so for good, and nobody would look for it in the settings
    free(m->error);
    m->error = is ? xstrdup(pause_text(is)) : NULL;
    model_changed(CH_ACCOUNTS);
}
// Do we have as many letters as the server? Whatever went wrong, here or there, in this version or an older one, is put right by
// comparing all of them. One bad answer is no reason, so it is asked twice; and what stays after that is how this server counts
static Net tally(Acc *a) {
    Req q;
    jmap_req_start(&q, a->ses);
    int s = jmap_req_open(&q, CAP_MAIL, "Email/get");
    jw_key(&q.w, "ids"); jw_arr(&q.w); jw_end_arr(&q.w);
    jmap_req_close(&q);
    int l = jmap_req_open(&q, CAP_MAIL, "Email/query");
    jw_kint(&q.w, "limit", 1);
    jw_kbool(&q.w, "calculateTotal", true);
    jmap_req_close(&q);
    Net r = jmap_call(a, &q);
    const char *state = json_str(jmap_req_result(&q, s, "Email/get"), "state");
    i64 total = json_int(jmap_req_result(&q, l, "Email/query"), "total", -1);
    int off = (int)CLAMP(total - a->known[T_EMAIL].n, -(1 << 30), 1 << 30);
    a->tally = false;
    if (r != NET_OK || !state || total < 0) {}
    else if (!str_eq(state, a->state[T_EMAIL])) { a->want |= 1u << T_EMAIL; a->tally = a->behind++ < 3; } // first the changes
    else if (a->behind = 0, !off || off == a->odd) a->tallied = TALLY_FITS;
    else if (a->tallied == TALLY_COMPARED && off == a->off && hash_str(state) == a->off_state) { a->odd = off; a->tallied = TALLY_FITS; }
    else if (a->tallied != TALLY_ASKED) { a->tallied = TALLY_ASKED; in_doubt(a, T_EMAIL); }
    else {
        log_msg("sync: %lld letters on the server and %d here: all are compared", (long long)total, a->known[T_EMAIL].n);
        a->tallied = TALLY_COMPARED;
        a->off = off;
        a->off_state = hash_str(state);
        a->recount = true;
    }
    jmap_req_free(&q);
    return r == NET_REFUSED ? NET_OK : r;
}
// ── Another store behind the same address ───────────────────────
// The same account under another host: has the server only moved? The letters that the queue names are looked at first, and then some more. Only one that is another
// letter under the same id says that it is another store, and so it is when none of those that are known is found. Where none is known nothing says anything. A wrong "yes" throws away
// what the person has done (553), and says so; a wrong "no" does it to the letters of a stranger (610)
static void named_add(Strs *ids, const char *id) { if (id && *id && *id != '#') jmap_strs_add(ids, id); }
static int newer(const void *x, const void *y) { const i64 p = ((const Aged *)x)->date, q = ((const Aged *)y)->date; return (p < q) - (p > q); }
static void by_age(Acc *a) { // those that are still here, the newest first
    int k = 0;
    for (int i = 0; i < a->ages.n; i++) if (jmap_set_has(&a->known[T_EMAIL], a->ages.v[i].id)) a->ages.v[k++] = a->ages.v[i]; else free(a->ages.v[i].id);
    a->ages.n = k;
    if (!a->aged && k) qsort(a->ages.v, (size_t)k, sizeof *a->ages.v, newer);
    a->aged = true;
}
typedef struct { bool other, ours, deaf, down, shut, mute, silent, troubled, redated; int missing; const Json *kept; Strs *unknown, *dated, *unsaid; } Found; // redated: one without a name is as long as it was, and came at another time; dated: those; unsaid: of each kind of THING, what nobody says because the server is in trouble. The others: a name that has another letter; one that is that letter; the server has answered, and said nothing; and it calls that a trouble of its own; we may not look; one is there, and the answer does not say what it is; names, from `count` on, that nobody has; what jmap_vouch has kept; those that an order names, and of which nothing is kept to compare them with
static void letter_is(const Json *e, const char *id, u64 bytes, i64 date, Found *f) { // is it the one that is known here under this name?
    const Json *mid = json_at(json_get(e, "messageId"), 0);
    // As it is kept here, without a tab or what turns the writing around: such a name in a single letter would call every connection a new mailbox, and drop whatever waits
    char *now = mid && mid->type == J_STR ? str_line(xstrdup(mid->str)) : NULL, *was = id ? str_line(xstrdup(id)) : NULL;
    if (now && !*now) free(now), now = NULL;
    if (was && !*was) free(was), was = NULL;
    // Where the names differ the letter itself may still be the one it was, and a new version of the server only reads an odd name in another way: then it is as long as ever, and
    // came when it came. Neither ever changes (RFC 8621, 4.1.1). A letter without a name is known by both
    // What is not there in its right form proves neither
    const i64 came = json_str(e, "receivedAt") ? time_parse_iso(json_str(e, "receivedAt")) : 0;
    const Json *size = json_get(e, "size");
    const bool sized = size && size->type == J_NUM, long_ = sized && (u64)json_int(e, "size", 0) == bytes, named = now && was, dated = came && date;
    // There are servers that do not keep the time of arrival, but give a letter the time at which they got it, or took it out of a backup. So where nothing but that time differs it proves neither
    const bool same = (named && str_eq(now, was)) || (long_ && dated && came == date), redated = !same && !named && long_ && dated, differs = !same && !redated && (named || (sized && !long_) || (dated && came != date));
    f->ours |= same, f->other |= differs, f->redated |= redated, f->mute |= !same && !differs && !redated;
    free(now); free(was);
}
static bool letter_kept(Acc *a, const char *id, Mail *m, Arena *arena) {
    Buf b = {0};
    char key[600];
    key_of(key, sizeof key, 'E', id);
    const bool is = jmap_db_get(a->store, key, &b) && jmap_mail_unpack(arena, b.p, b.n, m);
    buf_free(&b);
    return is;
}
static bool ours_to_go(Acc *a, const char *id) { // that it is gone says nothing: an order of ours deletes it, and perhaps only the answer was lost
    if (jmap_strs_has(&a->litter, id)) return true;
    Arena arena = {0};
    Buf b = {0};
    Mail m = {0};
    char key[600];
    key_of(key, sizeof key, 'M', id);
    bool is = !jmap_db_get(a->store, key, &b) || !jmap_mail_unpack_state(&arena, b.p, b.n, &m); // made by us just now, and no more than its name is known
    for (int i = 0; i < m.n_kw; i++) is |= flag_of_kw(m.kw[i]) == F_DRAFT; // each version of a draft goes when the next one is there, and with the letter itself
    buf_free(&b);
    arena_free(&arena);
    for (int i = 0; i < a->ops.n && !is; i++) {
        const Rec *r = a->ops.v[i];
        is = jmap_strs_has(&r->replaces, id);
        for (int x = r->done; r->op->type == OP_DESTROY && !is && x < r->op->n; x++) is = str_eq(r->op->jids[x], id);
    }
    return is;
}
static void letter_look(Acc *a, const Json *e, Found *f) {
    const bool before = f->redated;
    f->redated = false;
    Arena arena = {0};
    Mail m = {0};
    const char *id = json_str(e, "id");
    if (letter_kept(a, id, &m, &arena)) { letter_is(e, m.e.message_id, m.e.size, m.e.date, f); jmap_mail_free(&m); }
    else {
        const Json *k = json_at(f->kept, 0), *mid = json_at(json_get(e, "messageId"), 0);
        while (k && !str_eq(json_str(k, "id"), id)) k = k->next;
        if (!k && id) { // an import of this run has made it, however many there are
            pthread_mutex_lock(&a->mu);
            const char *its = jmap_map_get(&a->came_in, id);
            if (its) k = json_parse(&arena, its, strlen(its));
            pthread_mutex_unlock(&a->mu);
        }
        for (int i = 0; !k && id && i < a->ops.n; i++) { // or the order says so itself
            const char *own = a->ops.v[i]->known;
            if (!own || !strstr(own, id)) continue;
            k = json_at(json_parse(&arena, own, strlen(own)), 0);
            while (k && !str_eq(json_str(k, "id"), id)) k = k->next;
        }
        bool ours = false, named = false; // a version of what was written here bears the mark of it in its name, and that is on the disk with the order
        if (json_str(k, "mark")) { // another mark does not make another mailbox of it: then nobody knows
            ours = mid && mid->type == J_STR && str_starts(mid->str, json_str(k, "mark"));
            k = NULL;
        } else if (json_bool(k, "own", false)) { // nor does a letter of an import, of which only our own reading is known (import_known)
            Found one = {0};
            letter_is(e, json_str(k, "mid"), (u64)json_int(k, "size", 0), json_int(k, "date", 0), &one);
            ours = one.ours;
            k = NULL;
        }
        if (k) letter_is(e, json_str(k, "mid"), (u64)json_int(k, "size", 0), json_int(k, "date", 0), f);
        for (int i = 0; !k && id && i < a->ops.n; i++) { // or it has come from another account, and only the order that has brought it says what it is: our own store does not have it yet
            const Op *o = a->ops.v[i]->op;
            if (o->type != OP_BRING || !o->json) continue;
            char ref[16];
            snprintf(ref, sizeof ref, "#%d", o->temp);
            char *its = jmap_ref_find(a, ref);
            if (str_eq(its, id) && (k = json_parse(&arena, o->json, strlen(o->json)))) { // its length is that of the old account: this one may have given it other line ends, and is no other mailbox for that
                const i64 there = json_int(e, "size", 0), was = json_int(k, "size", 0);
                letter_is(e, json_str(k, "mid"), (u64)(!json_str(k, "mid") && jmap_as_long(there, was) ? there : was), json_int(k, "date", 0), f);
            }
            free(its);
        }
        for (int i = 0; !k && i < a->ops.n; i++) {
            const Rec *r = a->ops.v[i];
            bool its = str_eq(r->email_jid, id) || jmap_strs_has(&r->replaces, id);
            for (int x = r->done; r->op->type <= OP_DESTROY && x < r->op->n && !its; x++) its = str_eq(r->op->jids[x], id);
            const char *mark = r->op->draft ? r->op->draft->mark : NULL;
            named |= its && r->op->type <= OP_DESTROY;
            ours |= its && mid && mid->type == J_STR && ((mark && strlen(mark) >= 16 && str_starts(mid->str, mark)) || (r->message_id && strlen(r->message_id) > 2 && strstr(r->message_id, mid->str) && strlen(mid->str) + 2 >= strlen(r->message_id)));
        }
        f->ours |= ours;
        if (named && !ours && !k && f->unknown && !jmap_strs_has(f->unknown, id)) jmap_strs_add(f->unknown, id);
    }
    if (f->redated && f->dated && id && !jmap_strs_has(f->dated, id)) jmap_strs_add(f->dated, id);
    f->redated |= before;
    arena_free(&arena);
}
void jmap_vouch_for(Acc *a, const char *jid, const char *mid, i64 size, i64 date) { // one without a name is known by its length and its time
    if (!jid || ((!mid || !*mid) && (!size || !date))) return;
    char key[40];
    Arena arena = {0};
    Buf was = {0};
    JW w = {0};
    snprintf(key, sizeof key, "op-known/%d", a->id);
    const Json *before = jmap_db_get(jmap_ops_db(), key, &was) ? json_parse(&arena, was.p, was.n) : NULL;
    jw_arr(&w);
    for (const Json *k = json_at(before, 0); k; k = k->next) if (!str_eq(json_str(k, "id"), jid)) { Buf one = {0}; json_write(k, &one); jw_raw(&w, one.p); buf_free(&one); }
    jw_obj(&w); jw_kstr(&w, "id", jid); if (mid && *mid) jw_kstr(&w, "mid", mid); if (size && date) jw_kint(&w, "size", size), jw_kint(&w, "date", date); jw_end_obj(&w);
    jw_end_arr(&w);
    jmap_db_put(jmap_ops_db(), key, w.b.p, w.b.n);
    buf_free(&was); buf_free(&w.b); arena_free(&arena);
}
// The file with what we know of the server may be lost while the orders are still there (damaged, or deleted by hand), and then nothing could say any more whether they are for the one that
// answers. So what some letters are stands beside the orders: of those that they name, of the newest, and of some others
void jmap_vouch(Acc *a) {
    enum { NAMED = 1000, NEW = 4, OLD = 4 };
    char key[40];
    snprintf(key, sizeof key, "op-known/%d", a->id);
    if (a->emptied || a->blind || (!a->ages.n && !a->state[T_EMAIL])) return;
    Strs ids = {0};
    for (int i = 0; i < a->ops.n; i++) for (int k = a->ops.v[i]->done; a->ops.v[i]->op->type <= OP_DESTROY && k < a->ops.v[i]->op->n && ids.n < NAMED; k++) {
        const char *id = a->ops.v[i]->op->jids[k];
        char *there = id && *id == '#' ? jmap_ref_find(a, id) : NULL; // it has been made, and the order calls it still by our own name
        named_add(&ids, there ? there : id);
        free(there);
    }
    const int named = ids.n;
    if (!a->aged) by_age(a);
    for (int i = 0; i < MIN(NEW, a->ages.n); i++) named_add(&ids, a->ages.v[i].id);
    for (int i = 0; i < OLD && a->ages.n; i++) named_add(&ids, a->ages.v[(a->ages.n - 1) * (i + 1) / OLD].id);
    JW w = {0};
    Set have = {0};
    Arena old = {0};
    Buf was = {0};
    const Json *before = jmap_db_get(jmap_ops_db(), key, &was) ? json_parse(&old, was.p, was.n) : NULL;
    Set had = {0};
    for (const Json *k = json_at(before, 0); k; k = k->next) if (json_str(k, "id")) jmap_set_add(&had, json_str(k, "id"));
    bool lacks = false; // written only for one that it lacks: what a letter is never changes, and one too many does no harm
    jw_arr(&w);
    int over = before ? before->len - NAMED : 0; // the newest stand at the end
    for (const Json *k = json_at(before, 0); k; k = k->next) // one that was made there, and is not fetched yet: an order for it may come at any moment
        if (json_str(k, "id") && over-- <= 0 && !jmap_set_has(&a->known[T_EMAIL], json_str(k, "id")) && !jmap_set_has(&have, json_str(k, "id"))) {
            Buf one = {0};
            jmap_set_add(&have, json_str(k, "id"));
            json_write(k, &one);
            jw_raw(&w, one.p);
            buf_free(&one);
        }
    for (int i = 0; i < ids.n; i++) {
        Arena arena = {0};
        Mail m = {0};
        // one that an order names in any case, a draft too: its deletion would be refused else, should our own store be behind the orders
        if (!jmap_set_has(&have, ids.v[i]) && (i < named || !ours_to_go(a, ids.v[i])) && letter_kept(a, ids.v[i], &m, &arena)) {
            jmap_set_add(&have, ids.v[i]);
            lacks |= !jmap_set_has(&had, ids.v[i]);
            jw_obj(&w); jw_kstr(&w, "id", ids.v[i]); if (m.e.message_id) jw_kstr(&w, "mid", m.e.message_id);
            jw_kint(&w, "size", (i64)m.e.size); jw_kint(&w, "date", m.e.date); jw_end_obj(&w);
            jmap_mail_free(&m);
        }
        arena_free(&arena);
    }
    jw_end_arr(&w);
    if (!have.n && !a->ages.n) jmap_db_del(jmap_ops_db(), key); // there is no letter any more, and none that was made there a moment ago
    if (lacks) jmap_db_put(jmap_ops_db(), key, w.b.p, w.b.n);
    a->vouched = have.n;
    arena_free(&old);
    buf_free(&was); buf_free(&w.b);
    jmap_set_free(&had); jmap_set_free(&have); jmap_strs_free(&ids);
}
static bool answered(const char *const *ids, int n, const Json *res) { // each of them is there, or is said to be gone
    Set there = {0};
    for (const Json *x = json_path(res, "list/0"); x; x = x->next) if (json_str(x, "id")) jmap_set_add(&there, json_str(x, "id"));
    bool all = true;
    for (int i = 0; i < n && all; i++) all = jmap_set_has(&there, ids[i]) || jmap_said_gone(res, ids[i]);
    jmap_set_free(&there);
    return all;
}
static Net ask_letters(Acc *a, const Strs *ids, int from, int n, int count, bool less, Found *f) { // less: without their names, which the server has to read out of the letter itself, and may stumble over
    Req q;
    jmap_req_start(&q, a->ses);
    int c = jmap_req_get(&q, CAP_MAIL, "Email", (const char *const *)ids->v + from, n, less ? "[\"id\",\"size\",\"receivedAt\"]" : "[\"id\",\"messageId\",\"size\",\"receivedAt\"]");
    Net r = jmap_call(a, &q);
    f->deaf |= r == NET_REFUSED;
    const Json *res = r == NET_OK ? jmap_req_result(&q, c, "Email/get") : NULL, *list = json_get(res, "list");
    if (r == NET_OK && !list && denied(a, CAP_MAIL, jmap_req_error(&q, c))) { // it is not shared with us any more: no letter of it is touched, and the sync goes on
        jmap_req_free(&q);
        f->shut = true;
        f->missing = 0;
        return NET_OK;
    }
    f->mute = false;
    for (const Json *e = r == NET_OK && list && list->type == J_ARR ? list->child : NULL; e; e = e->next) if (json_str(e, "id")) letter_look(a, e, f);
    const bool whole = list && list->type == J_ARR && !f->mute && answered((const char *const *)ids->v + from, n, res);
    f->silent = r == NET_OK && !whole && list && list->type == J_ARR && !jmap_req_error(&q, c); // no trouble, no word either: it leaves out what it was asked for
    f->deaf |= r == NET_OK && !whole;
    f->down |= r == NET_OK && !whole && (list || !jmap_req_error(&q, c) || jmap_is_passing(jmap_req_error(&q, c)));
    for (int i = MAX(from, count); r == NET_OK && i < from + n; i++) f->missing += jmap_said_gone(res, ids->v[i]);
    if (r == NET_OK && !whole) r = NET_LATER; // not knowing is neither: asked again before anything is done
    jmap_req_free(&q);
    return r;
}
// ── What else a waiting order names (663) ───────────────────────
// Mailboxes, calendars, cards and events get their names given out again as letters do. Only what a waiting order names is asked for. A card or an event has a uid: another one under
// the same name proves that the server has been set back. A calendar and a mailbox have none, and go by their name.
// A mailbox may only have been renamed somewhere else: then a letter that we know as lying in it, and that still does, says that it is the same; for deleting
// it most of them have to. Where nothing says so, the orders that name it are given up, and no others. What an answer leaves out says nothing
enum { BOX, CAL, EVENT, CARD, THINGS, DOOMED = THINGS, LETTERS, DOUBTS }; // DOOMED: a mailbox that may be the same, but not surely enough to be deleted. LETTERS: those of which the server does not say it
static const struct { Type t; const char *props; } THING[THINGS] = {{T_BOX, "[\"id\",\"name\",\"parentId\",\"role\"]"}, {T_CALENDAR, "[\"id\",\"name\"]"}, {T_EVENT, "[\"id\",\"uid\"]"}, {T_CONTACT, "[\"id\",\"uid\"]"}};
static void thing_add(Strs *v, const char *id) { // "7/2031-01-01": a day of the event 7
    if (!id || !*id) return;
    char *whole = xstrndup(id, strcspn(id, "/"));
    if (!jmap_strs_has(v, whole)) jmap_strs_add(v, whole);
    free(whole);
}
static void things_of(const Op *o, Strs v[THINGS]) { // where a letter is taken out of does not count: if that is another one, it is not in there
    Arena arena = {0};
    for (int i = 0; (o->type == OP_BOXES || o->type == OP_BRING) && i < o->n_add; i++) thing_add(&v[BOX], o->add[i]);
    if (o->type == OP_BOX_SET || o->type == OP_BOX_DEL) for (int i = 0; i < o->n; i++) thing_add(&v[BOX], o->jids[i]);
    if (o->type == OP_BOX_SET && o->json) thing_add(&v[BOX], json_str(json_parse(&arena, o->json, strlen(o->json)), "parentId"));
    if (o->type == OP_BOX_NEW) thing_add(&v[BOX], o->parent);
    for (int k = CAL; k < THINGS; k++) {
        const bool its = o->type == OP_ANSWER ? k == EVENT : (o->type == OP_PUT || o->type == OP_DEL) && str_eq(o->kind, JMAP_TYPES[THING[k].t].name);
        for (int i = 0; its && i < o->n; i++) thing_add(&v[k], o->jids[i]);
    }
    arena_free(&arena);
}
static void things_named(Acc *a, Strs v[THINGS]) { // "#17" was made here: by the name it has there, or it has none yet
    for (int k = 0; k < THINGS; k++) for (int i = v[k].n; i-- > 0;) {
        if (*v[k].v[i] != '#') continue;
        char *is = jmap_ref_find(a, v[k].v[i]);
        free(v[k].v[i]);
        vec_del(&v[k], i);
        if (is) thing_add(&v[k], is);
        free(is);
    }
}
static int says(const Json *was, const Json *is, const char *key) { // 1: the same, -1: another one. 0: it is left out here or there, and that says nothing. null is a value
    const Json *a = json_get(was, key), *b = json_get(is, key);
    if (!a || !b || (a->type != J_STR && a->type != J_NULL) || (b->type != J_STR && b->type != J_NULL)) return 0;
    return a->type == b->type && (a->type == J_NULL || str_eq(a->str, b->str)) ? 1 : -1;
}
static bool box_same(const Acc *a, const Json *was, const Json *is) { // as it was, or as an order of ours has made it whose answer was lost
    const char *id = json_str(is, "id"), *name = json_str(was, "name"), *in = json_str(was, "parentId"), *role = json_str(is, "role"), *now = json_str(is, "name"), *lies = json_str(is, "parentId");
    if (role && str_eq(role, json_str(was, "role"))) return true;
    const bool no_name = !says(was, is, "name"), no_in = !says(was, is, "parentId") || says(was, is, "name") > 0; // it has its name still, and was only put under another one (1027)
    bool same = (no_name || str_eq(name, now)) && (no_in || str_eq(in, lies));
    Arena arena = {0};
    for (int i = 0; i < a->ops.n && !same; i++) {
        const Op *o = a->ops.v[i]->op;
        if (o->type != OP_BOX_SET || !o->n || !o->json || !str_eq(o->jids[0], id)) continue;
        const Json *j = json_parse(&arena, o->json, strlen(o->json));
        if (json_str(j, "name")) name = json_str(j, "name");
        if (json_get(j, "parentId")) in = json_str(j, "parentId");
        same = (no_name || str_eq(name, now)) && (no_in || str_eq(in, lies) || (in && *in == '#'));
    }
    arena_free(&arena);
    return same;
}
static Net box_by_letters(Acc *a, const char *id, bool *same, bool *surely, Found *f) {
    Req q;
    jmap_req_start(&q, a->ses);
    int c = jmap_req_open(&q, CAP_MAIL, "Email/query"), all = 0, ours = 0;
    jw_key(&q.w, "filter"); jw_obj(&q.w); jw_kstr(&q.w, "inMailbox", id); jw_end_obj(&q.w);
    jw_kint(&q.w, "limit", MIN(50, a->ses->max_get));
    jmap_req_close(&q);
    int g = jmap_req_open(&q, CAP_MAIL, "Email/get");
    jmap_req_ref(&q, "#ids", c, "Email/query", "/ids");
    jw_key(&q.w, "properties"); jw_raw(&q.w, "[\"id\",\"messageId\",\"size\",\"receivedAt\"]");
    jmap_req_close(&q);
    Net n = jmap_call(a, &q);
    const Json *list = n == NET_OK ? json_get(jmap_req_result(&q, g, "Email/get"), "list") : NULL;
    f->deaf |= n == NET_REFUSED;
    if (n == NET_OK && !list && !jmap_no_access(a, jmap_req_error(&q, c)) && !jmap_no_access(a, jmap_req_error(&q, g))) n = NET_LATER, f->deaf = true;
    for (const Json *e = list ? list->child : NULL; e; e = e->next) {
        Found one = {0};
        if (!json_str(e, "id")) continue;
        all++;
        letter_look(a, e, &one);
        f->other |= one.other;
        if (!one.ours) continue;
        Arena arena = {0};
        Buf b = {0};
        Mail m = {0};
        bool lay = false; // one that we know may have been put there from another mailbox
        char key[600];
        key_of(key, sizeof key, 'M', json_str(e, "id"));
        if (jmap_db_get(a->store, key, &b) && jmap_mail_unpack_state(&arena, b.p, b.n, &m)) for (int i = 0; i < m.n_boxes; i++) lay |= str_eq(m.boxes[i], id);
        ours += lay;
        buf_free(&b);
        arena_free(&arena);
    }
    *same = ours || !list; // where we may not look, the order is refused by itself
    *surely = !list || (ours && (all < 3 ? ours == all : 2 * ours > all));
    jmap_req_free(&q);
    return n;
}
typedef enum { UNSAID, NOTHING_KNOWN, IS_SAME, IS_MAYBE, IS_ANOTHER, IS_GONE } Is; // of one name. UNSAID: no answer, or one that does not say it. NOTHING_KNOWN: here, and so nothing speaks for or against it
// whole: all that there is of them, and with them some others. There are servers that give no single properties, or not all of those that were wanted, or that fail over them
static Net things_look(Acc *a, int k, const char *const *ids, int n, bool whole, Is *is_, Found *f) {
    enum { WITH = 3 };
    const TypeInfo *t = &JMAP_TYPES[THING[k].t];
    Req q;
    char m[40];
    Strs all = {0};
    for (int i = 0; i < n; i++) jmap_strs_add(&all, ids[i]);
    for (u32 i = 0; whole && n < a->ses->max_get && i < a->known[THING[k].t].cap && all.n < n + WITH; i++) { const char *x = jmap_set_at(&a->known[THING[k].t], i); if (x && !jmap_strs_has(&all, x)) jmap_strs_add(&all, x); }
    jmap_req_start(&q, a->ses);
    int c = jmap_req_get(&q, t->cap, t->name, (const char *const *)all.v, MIN(all.n, a->ses->max_get), whole ? NULL : THING[k].props);
    snprintf(m, sizeof m, "%s/get", t->name);
    Net r = jmap_call(a, &q);
    const Json *res = r == NET_OK ? jmap_req_result(&q, c, m) : NULL, *list = json_get(res, "list");
    const bool shut = r == NET_OK && !list && jmap_no_access(a, jmap_req_error(&q, c)); // where we may not look the order is refused by itself
    if (list && list->type != J_ARR) list = NULL;
    f->down |= r == NET_OK && !list && !shut && (!jmap_req_error(&q, c) || jmap_is_passing(jmap_req_error(&q, c)));
    f->troubled |= r == NET_LATER || (r == NET_OK && !list && !shut && jmap_req_error(&q, c) && jmap_is_passing(jmap_req_error(&q, c))); // it says itself that it is in trouble just now
    for (int i = 0; i < n && (list || shut); i++) if (is_[i] == UNSAID) {
        const Json *is = list ? list->child : NULL;
        while (is && !str_eq(json_str(is, "id"), ids[i])) is = is->next;
        if (!is) { if (shut || jmap_said_gone(res, ids[i])) is_[i] = IS_GONE; continue; }
        Arena arena = {0};
        Buf b = {0};
        char key[600];
        key_of(key, sizeof key, t->prefix, ids[i]);
        const Json *was = jmap_db_get(a->store, key, &b) ? json_parse(&arena, b.p, b.n) : NULL;
        const char *uid = json_str(is, "uid"), *known = json_str(was, "uid");
        if (!was || (k >= EVENT && !known)) is_[i] = NOTHING_KNOWN;
        else if (k >= EVENT) is_[i] = !uid ? UNSAID : str_eq(uid, known) ? IS_SAME : IS_ANOTHER;
        else if (k == CAL) is_[i] = !says(was, is, "name") ? UNSAID : says(was, is, "name") > 0 ? IS_SAME : IS_ANOTHER;
        else if (says(was, is, "name") && box_same(a, was, is)) is_[i] = IS_SAME;
        else if (says(was, is, "name") || whole) {
            bool same, surely;
            if ((r = box_by_letters(a, ids[i], &same, &surely, f)) == NET_OK) is_[i] = surely ? IS_SAME : same ? IS_MAYBE : IS_ANOTHER;
        }
        buf_free(&b);
        arena_free(&arena);
    }
    jmap_req_free(&q);
    jmap_strs_free(&all);
    return r;
}
// more: some of those that are known besides, for an account may have no letters, or no letter has shown it. doubt: what an order names, and is another one, or nobody says it
static Net other_things(Acc *a, bool more, Found *f, int *asked, Strs doubt[DOUBTS]) {
    enum { SOME = 50, STEP = 500 };
    const int step = MAX(MIN(STEP, a->ses->max_get), 1);
    Strs ids[THINGS] = {0};
    Net n = NET_OK;
    for (int i = 0; i < a->ops.n; i++) if (!a->ops.v[i]->refusal) things_of(a->ops.v[i]->op, ids);
    pthread_mutex_lock(&a->mu);
    for (int i = 0; i < a->incoming.n; i++) if (!a->incoming.v[i]->refusal) things_of(a->incoming.v[i]->op, ids);
    pthread_mutex_unlock(&a->mu);
    things_named(a, ids);
    for (int k = 0; k < THINGS && n == NET_OK; k++) {
        const int named = ids[k].n;
        const Set *known = &a->known[THING[k].t];
        const TypeInfo *t = &JMAP_TYPES[THING[k].t];
        if (!a->ses->account[t->cap] || a->denied & 1u << t->cap) continue;
        for (u32 i = 0, n_ = 0; more && k >= EVENT && i < known->cap && n_ < SOME; i++) if (jmap_set_at(known, i)) thing_add(&ids[k], jmap_set_at(known, i)), n_++;
        for (int at = 0; at < ids[k].n && n == NET_OK && !f->other; at += step) {
            Is is[STEP] = {0};
            const int some = MIN(ids[k].n - at, step);
            const bool before = f->troubled;
            f->troubled = false;
            for (int whole = 0; whole < 2 && (n == NET_OK || n == NET_REFUSED || n == NET_LATER); whole++) {
                bool all = true;
                for (int i = 0; i < some; i++) all &= is[i] != UNSAID;
                if (!all) n = things_look(a, k, (const char *const *)ids[k].v + at, some, whole, is, f);
            }
            if (n == NET_REFUSED || n == NET_LATER) n = NET_OK; // it has answered, and what is not said by now nobody knows
            bool open = false;
            for (int i = 0; i < some && n == NET_OK; i++) {
                f->deaf |= is[i] == UNSAID && !f->troubled; // that one is looked at by itself
                open |= is[i] == UNSAID;
                if (k >= EVENT) f->ours |= is[i] == IS_SAME, f->other |= is[i] == IS_ANOTHER, *asked += more && is[i] != NOTHING_KNOWN;
                if (at + i < named && is[i] == UNSAID && f->troubled && f->unsaid) { jmap_strs_add(&f->unsaid[k], ids[k].v[at + i]); continue; }
                if (at + i < named && (is[i] == UNSAID || is[i] == IS_ANOTHER || is[i] == IS_MAYBE)) jmap_strs_add(&doubt[is[i] == IS_MAYBE ? DOOMED : k], ids[k].v[at + i]);
            }
            f->troubled = before || (f->troubled && (open || n != NET_OK)); // asked in the other way it has said all there is to say: then nobody waits for its trouble
        }
    }
    for (int k = 0; k < THINGS; k++) jmap_strs_free(&ids[k]);
    return n;
}
static void things_given_up(Acc *a, Strs doubt[DOUBTS], bool silence) {
    int all = 0;
    for (int k = 0; k < DOUBTS; k++) all += doubt[k].n;
    if (!all) return;
    jmap_ops_incoming(a); // those that were looked at and have not been taken yet
    bool any[THINGS] = {0};
    for (int i = 0; i < a->ops.n;) { // the first ones first, as they were given
        Strs v[THINGS] = {0};
        Strs these = {0};
        bool named = false;
        const bool dies = a->ops.v[i]->op->type == OP_BOX_DEL;
        if (!a->ops.v[i]->refusal) things_of(a->ops.v[i]->op, v);
        things_named(a, v);
        const Op *o = a->ops.v[i]->op;
        for (int x = a->ops.v[i]->done; o->type <= OP_DESTROY && !a->ops.v[i]->refusal && x < o->n; x++) if (jmap_strs_has(&doubt[LETTERS], o->jids[x])) jmap_strs_add(&these, o->jids[x]);
        for (int k = 0; k < THINGS; k++) {
            for (int x = 0; x < v[k].n; x++) if (jmap_strs_has(&doubt[k], v[k].v[x]) || (dies && jmap_strs_has(&doubt[DOOMED], v[k].v[x]))) named = any[k] = true;
            jmap_strs_free(&v[k]);
        }
        const char *why = silence ? tr("The server gave no answer to this.") : tr("This was changed on the server meanwhile, and Fosta cannot tell whether it is still the same. It was not done. Look at it, and do it again.");
        const bool part = !named && these.n && these.n < o->n - a->ops.v[i]->done; // the others of the same order are what they were, and it goes on with those
        if (part) jmap_part_failed(a, a->ops.v[i], &these, why);
        named |= these.n && !part;
        jmap_strs_free(&these);
        if (!named) { i++; continue; }
        jmap_rec_failed(a, a->ops.v[i], why);
        i = 0; // it may have taken others with it
    }
    for (int k = 0; k < THINGS; k++) if (any[k]) jmap_state_forget(a, THING[k].t), a->want |= 1u << THING[k].t; // what is shown did not happen
    if (any[BOX]) a->boxes_hash = 0;
    a->unproved = true; // the person may do it again, and it is asked again
}
static void things_aside(Acc *a, Strs unsaid[THINGS]) { // the orders that name them wait a little, and what comes behind them for the same thing; and where nobody knows whose server it is those that are for the one before
    bool any = false;
    for (int k = 0; k < THINGS; k++) any |= unsaid[k].n > 0;
    if (any || a->blind) jmap_ops_incoming(a);
    for (int i = 0; i < a->ops.n; i++) {
        Rec *r = a->ops.v[i];
        Strs v[THINGS] = {0};
        bool named = jmap_blind_holds(a, r);
        if (any && !r->refusal) things_of(r->op, v), things_named(a, v);
        for (int k = 0; k < THINGS; k++) { for (int x = 0; x < v[k].n; x++) named |= jmap_strs_has(&unsaid[k], v[k].v[x]); jmap_strs_free(&v[k]); }
        if (named) jmap_step_aside(r, CLAMP((now_s() - a->trouble_at) / 2, 2, 60)), r->unsaid = true; // soon again at first: it may only be starting
        else if (r->unsaid) r->unsaid = false, r->aside = 0;
    }
    if (any) a->unproved = true;
}
// host: it has another name. Else it is asked at every new connection whether the server has been set back to an older copy of its data: then it gives the names of what came since to
// others, and mostly says nothing of it (611). There only what differs counts: what is not there may have been deleted anywhere. But it is a reason to ask on, for of what was lost the
// oldest get their names back first: further and further back, until a whole step is there
static Net gone_since(Acc *a, Type t, const char *from, bool *yes) {
    const TypeInfo *is = &JMAP_TYPES[t];
    Net n = NET_OK;
    char *since = from ? xstrdup(from) : NULL, m[40];
    snprintf(m, sizeof m, "%s/changes", is->name);
    for (int page = 0; since && page < 10 && !*yes && n == NET_OK; page++) {
        Req q;
        jmap_req_start(&q, a->ses);
        const int c = jmap_req_open(&q, is->cap, m);
        jw_kstr(&q.w, "sinceState", since); jw_kint(&q.w, "maxChanges", 500);
        jmap_req_close(&q);
        n = jmap_call(a, &q);
        const Json *res = n == NET_OK ? jmap_req_result(&q, c, m) : NULL, *dead = json_get(res, "destroyed");
        if (n == NET_OK && !res && (!jmap_req_error(&q, c) || jmap_is_passing(jmap_req_error(&q, c)))) n = NET_LATER; // it cannot say so just now
        for (const Json *x = dead && str_eq(json_str(res, "oldState") ? json_str(res, "oldState") : since, since) ? dead->child : NULL; x; x = x->next) *yes |= x->type == J_STR && jmap_set_has(&a->known[t], x->str);
        free(since);
        since = json_bool(res, "hasMoreChanges", false) && json_str(res, "newState") ? xstrdup(json_str(res, "newState")) : NULL;
        jmap_req_free(&q);
    }
    free(since);
    return n;
}
// A name that no server gives twice: it has a UUID in it, or as long a number that is drawn by chance. Stalwart counts ("a", "b"), and another Stalwart has the same ones; and a name may be made of a path
static bool once_only(const char *id) {
    u32 seen = 0;
    int n = 0;
    for (const char *s = id; *s; s++) {
        const int c = *s >= '0' && *s <= '9' ? *s - '0' : *s >= 'a' && *s <= 'f' ? 10 + *s - 'a' : *s >= 'A' && *s <= 'F' ? 10 + *s - 'A' : -1;
        if (c >= 0) seen |= 1u << c, n++; else if (*s != '-') seen = 0, n = 0;
        if (n >= 32 && __builtin_popcount(seen) >= 8) return true;
    }
    return false;
}
// All letters that are known here have been deleted, and the server does not say so. But it has a mailbox of ours by such a name, and its letters have such names as well, so that none of them can mean
// another letter by now: then it is the same one, whatever became of them
static Net boxes_say(Acc *a, bool *yes) {
    enum { SOME = 50 };
    Strs ids = {0};
    bool all = a->known[T_EMAIL].n > 0;
    for (u32 i = 0; i < a->known[T_EMAIL].cap && all; i++) all = !jmap_set_at(&a->known[T_EMAIL], i) || once_only(jmap_set_at(&a->known[T_EMAIL], i));
    for (u32 i = 0; all && i < a->known[T_BOX].cap && ids.n < MIN(SOME, a->ses->max_get); i++) if (jmap_set_at(&a->known[T_BOX], i) && once_only(jmap_set_at(&a->known[T_BOX], i))) jmap_strs_add(&ids, jmap_set_at(&a->known[T_BOX], i));
    Net n = NET_OK;
    if (ids.n) {
        Req q;
        jmap_req_start(&q, a->ses);
        const int c = jmap_req_get(&q, CAP_MAIL, "Mailbox", (const char *const *)ids.v, ids.n, "[\"id\"]");
        n = jmap_call(a, &q);
        for (const Json *x = n == NET_OK ? json_path(jmap_req_result(&q, c, "Mailbox/get"), "list/0") : NULL; x; x = x->next) *yes |= jmap_strs_has(&ids, json_str(x, "id"));
        jmap_req_free(&q);
    }
    jmap_strs_free(&ids);
    return n == NET_REFUSED ? NET_OK : n;
}
static Net gone_from_there(Acc *a, bool *yes) { // it goes on from the state that we have, and says of something that we know that it was destroyed since
    static const Type KINDS[] = {T_EMAIL, T_EVENT, T_CONTACT};
    Net n = NET_OK;
    for (int i = 0; i < COUNT(KINDS) && !*yes && n == NET_OK; i++) {
        const Type t = KINDS[i];
        const TypeInfo *is = &JMAP_TYPES[t];
        if (!a->ses->account[is->cap] || a->denied & 1u << is->cap || !a->known[t].n) continue;
        if (t == T_EMAIL && a->blind) continue; // see there
        n = gone_since(a, t, a->state[t], yes);
        if (t == T_EMAIL && n == NET_OK && !*yes && !str_eq(a->seen_state, a->state[t])) n = gone_since(a, t, a->seen_state, yes);
        if (n == NET_REFUSED) n = NET_OK;
    }
    // Of what others share Stalwart tells only what is there, and not what was deleted. Nothing that an order names is somebody else's, for it is not there; so it is enough that the mailboxes,
    // or the calendars, are those that they were
    for (int k = BOX; k <= CAL && a->parent && !*yes && n == NET_OK; k++) {
        enum { SOME = 50 };
        const Type t = THING[k].t;
        if (!a->ses->account[JMAP_TYPES[t].cap] || a->denied & 1u << JMAP_TYPES[t].cap) continue;
        Strs ids = {0};
        Is is[SOME] = {0};
        Found f = {0};
        for (u32 i = 0; i < a->known[t].cap && ids.n < SOME; i++) named_add(&ids, jmap_set_at(&a->known[t], i));
        if (ids.n) n = things_look(a, k, (const char *const *)ids.v, ids.n, 0, is, &f);
        *yes = ids.n && n == NET_OK;
        for (int i = 0; i < ids.n; i++) *yes &= is[i] == IS_SAME;
        jmap_strs_free(&ids);
        if (n == NET_REFUSED) n = NET_OK;
    }
    return n;
}
atomic_int jmap_silence = 120, jmap_trouble = 600; // seconds
static const char BLIND[] = "Xblind"; // beside the letters: the next run has those that came meanwhile, too
static void blind_note(Acc *a) {
    char v[24];
    snprintf(v, sizeof v, "%llu", (unsigned long long)a->blind_from);
    if (a->blind) jmap_db_put(a->store, BLIND, v, strlen(v)); else if (jmap_db_has(a->store, BLIND)) jmap_db_del(a->store, BLIND);
}
static void blind_set(Acc *a, bool is, bool seen) { // seen: the letters that came meanwhile say that it is at least the one that they came from
    const bool anew = is && (!a->blind || (a->blind_over != a->line->piece && !seen));
    if (anew) { // first of all its own mailboxes and senders: those that are known here may have other names there
        a->blind_from = 0;
        jmap_state_forget(a, T_BOX);
        a->want |= 1u << T_BOX | 1u << T_IDENTITY;
    }
    if (is) a->blind_over = a->line->piece; else if (a->blind) a->want |= ALL_TYPES;
    if (anew || is != a->blind) a->blind = is, blind_note(a);
}
static void blind_read(Acc *a) { // have they come?
    if (!a->blind || a->blind_from || a->want & (1u << T_BOX | 1u << T_IDENTITY) || (!a->state[T_BOX] && a->ses->account[CAP_MAIL])) return;
    a->blind_from = jmap_key_now();
    blind_note(a);
}
static Net came_marked(Acc *a, const char *id, bool *is) { // it was moved here, and that order is not over: then it bears a mark that nobody else can know
    const Rec *by = NULL;
    for (int i = 0; i < a->ops.n && !by; i++) {
        if (a->ops.v[i]->op->type != OP_BRING) continue;
        char ref[16];
        snprintf(ref, sizeof ref, "#%d", a->ops.v[i]->op->temp);
        char *its = jmap_ref_find(a, ref);
        if (str_eq(its, id)) by = a->ops.v[i];
        free(its);
    }
    if (!by) return NET_OK;
    char mark[48];
    Req q;
    jmap_came_mark(by, mark);
    jmap_req_start(&q, a->ses);
    const int c = jmap_req_get(&q, CAP_MAIL, "Email", &id, 1, "[\"id\",\"keywords\"]");
    const Net n = jmap_call(a, &q);
    const Json *e = n == NET_OK ? json_path(jmap_req_result(&q, c, "Email/get"), "list/0") : NULL;
    *is = str_eq(json_str(e, "id"), id) && json_bool(json_get(e, "keywords"), mark, false);
    jmap_req_free(&q);
    return n == NET_REFUSED ? NET_OK : n;
}
static Net other_letters(Acc *a, bool host, bool *other) {
    enum { MORE = 100, NEWEST = 64, DEAF = 5, PATIENT = 8, SINGLE = 8 };
    const int step = MAX(MIN(500, a->ses->max_get), 1);
    Strs ids = {0};
    Strs doubt[DOUBTS] = {0};
    Strs unsaid[THINGS] = {0}, dated = {0};
    Found f = {.unknown = &doubt[LETTERS], .dated = &dated, .unsaid = unsaid}; // what nobody knows is not "the same": such an order is not done, and that is said (things_given_up)
    Net n = NET_OK;
    Arena arena = {0};
    Buf kept = {0};
    char key[40];
    snprintf(key, sizeof key, "op-known/%d", a->id);
    if (jmap_db_get(jmap_ops_db(), key, &kept)) f.kept = json_parse(&arena, kept.p, kept.n);
    const bool mail = a->ses->account[CAP_MAIL] && !(a->denied & 1u << CAP_MAIL);
    *other = false;
    for (int i = 0; i < a->ops.n && mail; i++) { // all that is about to be changed
        const Rec *r = a->ops.v[i];
        for (int k = r->done; r->op->type <= OP_DESTROY && k < r->op->n; k++) named_add(&ids, r->op->jids[k]);
        for (int k = 0; k < r->replaces.n; k++) named_add(&ids, r->replaces.v[k]);
        named_add(&ids, r->email_jid);
    }
    pthread_mutex_lock(&a->mu); // also what the worker has not taken yet
    for (int i = 0; i < a->incoming.n && mail; i++) for (int k = 0; a->incoming.v[i]->op->type <= OP_DESTROY && k < a->incoming.v[i]->op->n; k++) named_add(&ids, a->incoming.v[i]->op->jids[k]);
    pthread_mutex_unlock(&a->mu);
    for (int i = 0; i < a->litter.n && mail; i++) named_add(&ids, a->litter.v[i]);
    const int count = ids.n;
    by_age(a);
    for (const Json *k = a->state[T_EMAIL] || !mail ? NULL : json_at(f.kept, 0); k; k = k->next) named_add(&ids, json_str(k, "id")); // the file of the letters is lost
    const int newest = MIN(a->ages.n, NEWEST);
    for (int i = 0; i < newest && mail; i++) named_add(&ids, a->ages.v[i].id);
    for (u32 i = 0, k = 0; host && mail && i < a->known[T_EMAIL].cap && k < MORE; i++) if (jmap_set_at(&a->known[T_EMAIL], i)) named_add(&ids, jmap_set_at(&a->known[T_EMAIL], i)), k++;
    for (int at = 0; at < ids.n && n == NET_OK && !f.other && !f.shut; at += step) n = ask_letters(a, &ids, at, MIN(ids.n - at, step), count, false, &f);
    for (int at = NEWEST, k = 2 * NEWEST; !host && mail && at < a->ages.n && n == NET_OK && f.missing && !f.other; at += k, k = 2 * k) {
        Strs more = {0};
        k = MIN(k, MIN(step, a->ages.n - at));
        for (int i = at; i < at + k; i++) named_add(&more, a->ages.v[i].id);
        f.missing = 0;
        n = ask_letters(a, &more, 0, more.n, 0, false, &f);
        jmap_strs_free(&more);
    }
    int asked = 0; // those of which something is known: no other one says anything
    for (int i = 0; i < ids.n && !f.shut; i++) asked += jmap_set_has(&a->known[T_EMAIL], ids.v[i]) && !ours_to_go(a, ids.v[i]) && !jmap_goes_soon(a, ids.v[i]); // nor does one that is going: a power cut may have taken the word that it has gone already
    // An error, or refused as a whole: nobody knows, and it is asked again before anything is done: it may be starting. Then one broken letter may spoil the answer for all, or their names may be
    // what it stumbles over, so they are asked for one by one, and without. Under another name it is another one where most of them are not there, or where what we call letters is not even a name
    // (821). If nothing is to be had nobody takes it for the one or the other: no mail could come from there anyway (911), and nothing is done to any letter
    bool unsure = false, silent = false, silence = false; // silent: it answers, and of none of them it says anything. silence: for so long that what names them is given up
    if (f.deaf && !f.other && a->deaf + 1 >= DEAF) {
        int seen = 0, missing = 0, refused = 0, proven = 0, tried = 0, wordless = 0;
        bool fresh = false; // one of the newest is as it was: then the server is not an older copy of itself
        n = NET_OK;
        for (int i = 0; i < ids.n && !f.other && n == NET_OK && (tried < SINGLE || (!host && i >= count && i < count + SINGLE && !fresh)); i++) {
            if (!host && i < count && i >= SINGLE) continue;
            Found one = {.kept = f.kept, .unknown = f.unknown, .dated = f.dated};
            for (int less = 0; less < 2 && !one.ours && !one.other && !one.missing && (n == NET_OK || n == NET_LATER || n == NET_REFUSED); less++) {
                one.down = false;
                n = ask_letters(a, &ids, i, 1, 0, less, &one);
            }
            if (n == NET_LATER || n == NET_REFUSED) n = NET_OK;
            tried++;
            wordless += one.silent && !one.ours && !one.other && !one.missing;
            f.other |= one.other, f.ours |= one.ours;
            seen += one.ours, missing += one.missing > 0, refused += !one.ours && !one.other && !one.missing && !one.down;
            fresh |= one.ours && i >= count;
            if (i < count && one.ours) proven++;
            else if (i < count && !one.missing && !one.other) jmap_strs_add(&doubt[LETTERS], ids.v[i]);
        }
        if (host) f.other |= !f.ours && tried && (2 * missing > tried || refused == tried), unsure = !f.ours && !f.other && tried;
        else unsure = !f.other && !fresh && tried && !(count && proven == count);
        // A server in trouble is asked for as long as it takes. But one that has no trouble, and says nothing of these whatever it is asked, will not do it tomorrow either: what was to be done to
        // them is given up, and that is said. Nothing else waits behind it for ever, and that none of them was named does not make another server of it
        silent = unsure && wordless == tried;
        if (!silent) a->silent_at = 0; else if (!a->silent_at) a->silent_at = now_s();
        if ((silence = silent && a->deaf + 1 >= PATIENT && now_s() - a->silent_at >= atomic_load(&jmap_silence))) { // not by the number of questions alone: whoever presses F5 would give it up
            a->silent_at = 0;
            unsure = false;
            for (int i = 0; i < count; i++) if (!jmap_strs_has(&doubt[LETTERS], ids.v[i])) jmap_strs_add(&doubt[LETTERS], ids.v[i]);
        }
        log_msg("sync: the letters were asked for one by one: %d as they were, %d not there, %d refused of %d", seen, missing, refused, tried);
    }
    const int letters = asked;
    bool beside = false; // an event or a contact that could still say it. Where there is none nothing will ever say it, and nobody waits for that
    for (int i = 0; i < 2; i++) { const Type t = i ? T_CONTACT : T_EVENT; const Cap c = JMAP_TYPES[t].cap; beside |= a->known[t].n && a->ses->account[c] && !(a->denied & 1u << c); }
    const bool any = a->known[T_EVENT].n || a->known[T_CONTACT].n, mum = a->blind && any && !beside; // the session leaves out the very ones that could say it, for a moment or for good
    const bool blind = a->blind && any, seen = blind && f.ours; // letters that came while nobody could say whose server it is prove nothing of what was known before them
    if (blind) f.ours = false;
    if (n == NET_OK && !f.other && !unsure) n = other_things(a, host || !f.ours, &f, &asked, doubt);
    if (n == NET_OK && mail && !unsure) n = jmap_held_sure(a, !host, &f.ours); // a letter for its time says it too, also where all the others have been deleted
    // A mailbox or an event that an order names, and the server is in trouble: that says nothing about them, and no order is given up for it, however long it lasts. Those orders stand aside and are
    // tried again, and the mail comes. Where something else has shown that it is ours all other orders go on as well; where nothing has, only those that cannot hit anything of another one
    // (jmap_blind_holds). Trouble never makes another mailbox of it. Where letters are known, and none of them is there, or the address is another one, all of it waits for ten minutes first
    bool waits_ = false, goes_on = false;
    if (mum && n == NET_OK && !f.other && !f.ours) goes_on = true, a->trouble_at = a->trouble_at ? a->trouble_at : now_s(); // then it stays as it is, and what waits goes on waiting
    else if (n != NET_OK || !f.troubled || f.other || f.shut) { if (n == NET_OK) a->trouble_at = 0; }
    else {
        if (!a->trouble_at || now_s() - a->trouble_last > (double)atomic_load(&jmap_trouble) / 2) a->trouble_at = now_s(); // nobody has asked for long, and it may have been well in between
        a->trouble_last = now_s();
        const bool long_ = now_s() - a->trouble_at >= atomic_load(&jmap_trouble);
        if (!f.ours && letters && !host && !blind && (n = gone_from_there(a, &f.ours)) == NET_LATER) n = NET_OK; // it is in trouble with their changes as well
        if (!f.ours && letters && !blind && n == NET_OK) n = boxes_say(a, &f.ours);
        goes_on = f.ours || seen || long_ || (!letters && !host); // never another one, as long as there is somebody who could still say that it is ours
        waits_ = n == NET_OK && !goes_on;
    }
    if (waits_) n = NET_LATER, a->deaf = MIN(a->deaf + 1, DEAF - 1);
    if (n == NET_REFUSED && !f.deaf) n = NET_OK; // it does not let itself be asked for those, and that proves nothing
    if (n == NET_OK && f.deaf && !f.other) { // not for ever, or nothing would come and go any more: what waits for it is given up then, and that is said
        // A letter that is to be changed, and of which nothing is said while the others are as they were, has a little longer: the server may be in the middle of its start
        // Rounds in which it says nothing of any of them are no part of that time: after a minute of trouble the first round that is answered in part would give up what the next one proves
        a->deaf = MIN(a->deaf + 1, unsure && !silent ? DEAF : PATIENT);
        if (a->deaf < DEAF || unsure || (doubt[LETTERS].n && a->deaf < PATIENT)) n = NET_LATER;
        else a->deaf = DEAF - 1; // the next connection need not go through all of it again
    } else if (n == NET_OK) a->deaf = 0;
    else if ((n == NET_LATER || n == NET_REFUSED) && f.deaf && !f.other) a->deaf = MAX(a->deaf, MIN(a->deaf + 1, DEAF - 1)), n = NET_LATER;
    if (goes_on && !f.ours) asked = 0; // what nobody can say is no word against it
    if (n == NET_OK && !host && asked > 0 && !f.ours && !f.other && !f.shut && !silence) n = gone_from_there(a, &f.ours); // all of them may have been deleted by another program, and it can say so
    if (n == NET_OK && mail && asked > 0 && !blind && !f.ours && !f.other && !f.shut && !silence) n = boxes_say(a, &f.ours);
    // Nothing says that it is ours, and that something is not there proves nothing: a server with few letters does not know the names that others have on a large one (610)
    if (n == NET_OK && asked > 0 && !f.ours && !f.other && !silence) f.other = true, log_msg("sync: none of %d letters, events and contacts that are known here is there", asked);
    *other = f.other;
    if (f.other) n = NET_OK, a->deaf = 0;
    if (n == NET_OK) a->unproved = goes_on; // what comes next may name one of those as well
    // A letter without a name that is as long as it was, and came at another time: another one may have got its id since. Only the mark of the order that has brought it here says that it is ours. Else
    // nothing is done to it, and that is said; and it is read anew, so that what stands here, and is ordered next, is of the one that is there
    for (int i = 0; i < dated.n && n == NET_OK && !f.other; i++) {
        bool marked = false;
        n = came_marked(a, dated.v[i], &marked);
        if (marked) continue;
        jmap_strs_add(&a->reread, dated.v[i]), a->unproved = true;
        for (int k = 0; k < count; k++) if (str_eq(ids.v[k], dated.v[i]) && !jmap_strs_has(&doubt[LETTERS], dated.v[i])) jmap_strs_add(&doubt[LETTERS], dated.v[i]);
    }
    jmap_strs_free(&ids), jmap_strs_free(&dated);
    if (n == NET_OK) blind_set(a, goes_on && any && !f.ours && !*other, seen);
    if (n == NET_OK && !*other) things_given_up(a, doubt, silence); // also what was found before it fell silent
    if (n == NET_OK && !*other) things_aside(a, unsaid);
    for (int k = 0; k < DOUBTS; k++) jmap_strs_free(&doubt[k]);
    for (int k = 0; k < THINGS; k++) jmap_strs_free(&unsaid[k]);
    buf_free(&kept); arena_free(&arena);
    return n;
}
static void store_forget(Acc *a, bool host) { // everything here that has an id from there. What was written here and has not gone stays (jmap_ops_elsewhere)
    for (int i = 0; i < a->ops.n; i++) jmap_refs_in(a, a->ops.v[i]);
    jmap_names_forget(a);
    if (host) jmap_held_forget(a); // else those that are left are ours
    for (int i = 0; i < a->ages.n; i++) free(a->ages.v[i].id);
    a->ages.n = 0;
    jmap_uploads_forget(a);
    static const Type LAST[] = {T_BOX, T_CALENDAR, T_BOOK}; // after what lies in them
    for (int pass = 0; pass < 2; pass++) for (int t = 0; t < T_COUNT; t++) {
        bool last = false;
        for (int i = 0; i < COUNT(LAST); i++) last |= LAST[i] == (Type)t;
        if (last != pass) continue;
        Strs ids = {0};
        for (u32 i = 0; i < a->known[t].cap; i++) if (jmap_set_at(&a->known[t], i)) jmap_strs_add(&ids, jmap_set_at(&a->known[t], i));
        if (ids.n) gone(a, (Type)t, &ids);
        jmap_strs_free(&ids);
        jmap_state_forget(a, (Type)t);
    }
    jmap_strs_free(&a->gone_boxes); jmap_strs_free(&a->prefetch); jmap_strs_free(&a->reread); jmap_set_free(&a->made); jmap_set_free(&a->shared); jmap_set_free(&a->unsaid); jmap_set_free(&a->notes_had); jmap_set_free(&a->notes_odd);
    jmap_set_free(&a->looked); jmap_set_free(&a->buried); jmap_set_free(&a->broken);
    pthread_mutex_lock(&a->mu);
    jmap_strs_free(&a->unsure); jmap_strs_free(&a->older);
    pthread_mutex_unlock(&a->mu);
    fill_reset(a, false);
    a->recount = a->tally = false;
}
// Whose it is now, written down only when the old letters are gone from the store for certain: they would stand under the new name after a power cut, and what is done to
// them would hit others. While the disk does not take that (full, or the store is only in memory, and the old one still in its file) the next round, or the next run, does it again
static void whose_note(Acc *a) {
    if (!jmap_key_known() || (a->emptied && (jmap_db_in_memory(a->store) || !jmap_db_commit(a->store, true)))) return;
    char key[40];
    Buf b = {0};
    a->emptied = false;
    buf_fmt(&b, "%s %s", a->whose_is, a->whose);
    jmap_db_together(jmap_ops_db(), true);
    snprintf(key, sizeof key, "op-whose/%d", a->id);
    jmap_db_put(jmap_ops_db(), key, b.p, b.n);
    snprintf(key, sizeof key, "op-were/%d", a->id);
    if (*a->whose_were) jmap_db_put(jmap_ops_db(), key, a->whose_were, strlen(a->whose_were));
    jmap_db_together(jmap_ops_db(), false);
    buf_free(&b);
}
static void whose_set(Acc *a, const char *mark) { // others read it
    pthread_mutex_lock(&a->mu);
    snprintf(a->whose_is, sizeof a->whose_is, "%.16s", mark);
    pthread_mutex_unlock(&a->mu);
}
static void whose_new(Acc *a) {
    char mark[17];
    snprintf(mark, sizeof mark, "%016llx", (unsigned long long)jmap_key_now());
    whose_set(a, mark);
    char key[40];
    snprintf(key, sizeof key, "op-known/%d", a->id);
    jmap_db_del(jmap_ops_db(), key);
    a->vouched = false;
    pthread_mutex_lock(&a->mu);
    memset(a->knows, 0, sizeof a->knows); // what the one before heeded says nothing of this one
    pthread_mutex_unlock(&a->mu);
}
static Net whose_look(Acc *a) {
    char key[40], *now;
    if (a->whose_sure && a->emptied) whose_note(a);
    if ((a->whose_sure && !a->look) || !a->ses) return NET_OK;
    if (!(now = whose_now(a))) return here_is(a, true);
    snprintf(key, sizeof key, "op-whose/%d", a->id);
    if (!a->whose) { // "0123456789abcdef https://mail.example.org 0 b"
        Buf b = {0};
        if (jmap_db_get(jmap_ops_db(), key, &b) && b.n > 17) whose_set(a, b.p), a->whose = xstrndup(b.p + 17, b.n - 17);
        buf_free(&b);
        snprintf(key, sizeof key, "op-were/%d", a->id);
        pthread_mutex_lock(&a->mu);
        if (jmap_db_get(jmap_ops_db(), key, &b)) snprintf(a->whose_were, sizeof a->whose_were, "%s", b.p ? b.p : "");
        pthread_mutex_unlock(&a->mu);
        buf_free(&b);
        snprintf(key, sizeof key, "op-whose/%d", a->id);
    }
    const char *was = a->whose ? strchr(a->whose, ' ') : NULL, *is = strchr(now, ' ');
    // The session leaves out the account for mail, for a moment or for good: that says nothing about the letters, and nothing is done to them without it. At the same address that is all;
    // at another one, or on a new connection, what else is known of it tells whose it is: the events and the contacts
    const bool part = was && was[1] != is[1];
    const bool host = a->whose && (part ? was - a->whose != is - now || strncmp(a->whose, now, (size_t)(is - now)) : !str_eq(a->whose, now));
    bool new_ = false;
    if (!host && !a->here) here_is(a, false);
    if (host || (a->whose && a->look)) {
        bool same = part || str_eq(was, is); // another account is another store, whatever lies in it
        if (same) {
            bool other;
            jmap_litter_adopt(a);
            Net n = other_letters(a, host, &other);
            if (n != NET_OK) { free(now); return n; }
            same = !other;
        } else jmap_litter_adopt(a);
        if (host) log_msg("sync: %s behind this address", same ? "the server has another name, and it is the same mailbox" : "another mailbox is");
        else if (!same) log_msg("sync: the server has been set back, and gives the names of letters that are known here to others");
        new_ = !same;
        if (new_) a->set_back = !host, a->unknown = !host && !a->known[T_EMAIL].n;
        if (!same) {
            store_forget(a, host);
            if (!a->whose_again) *a->whose_also = 0;
            char were[sizeof a->whose_were];
            snprintf(were, sizeof were, "%.16s %.119s", a->whose_is, a->whose_were); // the eight newest
            pthread_mutex_lock(&a->mu);
            memcpy(a->whose_were, were, sizeof a->whose_were);
            pthread_mutex_unlock(&a->mu);
            whose_new(a);
            jmap_ops_elsewhere(a);
            jmap_strs_free(&a->reread);
            a->want = 0;
            ask_everything(a);
            a->emptied = true;
        }
    }
    if (part && !new_) { // what stands in a->whose is that of the letters: it is compared when they are named again
        free(now);
        a->look = false;
        a->whose_sure = true;
        return here_is(a, true);
    }
    if (!*a->whose_is) whose_new(a);
    const bool news = new_ || !str_eq(a->whose, now);
    a->look = false;
    free(a->whose);
    a->whose = now;
    if (news) whose_note(a); // last of all: a run that ends before does it again
    a->whose_sure = true;
    a->whose_again = a->vouched = false;
    jmap_ops_elsewhere(a); // what came from the disk with the mark of one before: the run ended before it was looked at
    Post *p = jmap_post_new(a, jmap_run_whose);
    p->a = keep_text(&p->arena, a->whose_is);
    jmap_post_send(p);
    return here_is(a, true);
}
Net jmap_whose(Acc *a) { // all of its questions over one connection, or tied to one another (jmap_look_send)
    Line *l = a->line;
    if ((a->whose_sure && !a->look) || !a->ses) return whose_look(a);
    l->begun = l->torn = false;
    a->looking = true;
    const Net n = whose_look(a);
    a->looking = false;
    return n;
}
// Before anything there is changed: may it go over the connection that there is? Should that one be gone before the order, the order is not sent (jmap_order_send)
Net jmap_sure(Acc *a) {
    if (a->whose_sure && !a->look) a->look = a->unproved || !jmap_line_there(a, a->line);
    return jmap_whose(a);
}
static Net jmap_lent(Acc *a) { // over the connection of a thread of the pool, which stands still until lent_back
    pthread_mutex_lock(&a->mu);
    Line *theirs = a->lend;
    pthread_mutex_unlock(&a->mu);
    if (!theirs) return NET_OK;
    a->line = theirs;
    a->http = theirs->http, a->look = true;
    const Net n = jmap_whose(a);
    a->line = &a->own;
    a->http = a->own.http;
    return n;
}
static void lent_back(Acc *a) { // looked at or not: it sees that for itself
    pthread_mutex_lock(&a->mu);
    if (a->lend) a->lend = NULL, pthread_cond_broadcast(&a->slot);
    pthread_mutex_unlock(&a->mu);
}
static bool tally_waits(const Acc *a) { return a->tally && !a->want && a->fill.complete && a->state[T_EMAIL] && !a->ops.n && a->ses->account[CAP_MAIL] && !(a->denied & 1u << CAP_MAIL); }
static Net step(Acc *a, Strs *older_, char **query, int token) { // one round of whatever is most urgent
    // What waits to be done names mailboxes by what they are for ("#sent"). When none has ever been asked for (the file with what we knew
    // was unreadable, or deleted by hand) they come first, or the two would wait for one another for ever (534)
    Net r = jmap_whose(a);
    if (r == NET_OK) r = jmap_lent(a);
    if (r == NET_OK && (a->ops.n || a->blind) && !a->state[T_BOX] && a->ses->account[CAP_MAIL] && !(a->denied & 1u << CAP_MAIL)) a->want |= 1u << T_BOX, r = sync_types(a);
    blind_read(a);
    if (r == NET_OK && !a->blind) r = jmap_days_heal(a);
    if (r == NET_OK) r = jmap_ops_run(a, false);
    if (r == NET_OK && a->want) r = sync_types(a);
    blind_read(a);
    if (r == NET_OK && !a->blind) r = jmap_days_heal(a); // what has just come: nothing else may wake us for long
    if (r == NET_OK) { // a letter that has got a new id comes first, then the old one goes. Stalwart does not always tell of the old one. If the line breaks just now, the next tally finds it
        pthread_mutex_lock(&a->mu);
        Strs ask = a->unsure;
        a->unsure = (Strs){0};
        pthread_mutex_unlock(&a->mu);
        if (ask.n && a->ses->account[CAP_MAIL] && !(a->denied & 1u << CAP_MAIL)) r = still_there(a, &ask);
        jmap_strs_free(&ask);
    }
    if (r == NET_OK && !a->blind) r = jmap_held_check(a);
    if (a->bar) a->bar = BAR_NONE, r = NET_OK; // what is only tidied up need not be, and nobody has to hear of it
    if (r == NET_OK && ((a->litter.n && now_s() >= a->litter_at) || (a->tidy && a->mine.n))) r = jmap_sure(a);
    if (r == NET_OK && a->blind && a->litter.n && now_s() >= a->litter_at) a->litter_at = now_s() + 60; // nothing is tidied up at a server that nobody knows
    if (r == NET_OK && !a->blind) r = jmap_litter_tidy(a);
    if (a->bar) a->bar = BAR_NONE, r = NET_OK, a->litter_at = now_s() + 300;
    if (r == NET_OK && a->tidy && !a->blind) { int gone; a->tidy = false; r = jmap_subs_tidy(a, false, &gone); }
    if (a->bar) a->bar = BAR_NONE, r = NET_OK;
    if (r == NET_OK && *query && !a->blind) r = jmap_sure(a);
    if (r == NET_OK && *query && !a->blind) { // what somebody looks for is told to the one that is meant, and to nobody else
        char *q = *query; *query = NULL; r = search(a, q, token); if (a->stranger) *query = q; else free(q); }
    for (int i = 0; i < older_->n && r == NET_OK; i++) r = older(a, older_->v[i]);
    if (r == NET_OK && a->recount) {
        a->recount = false;
        if (a->state[T_EMAIL] && !(a->denied & 1u << CAP_MAIL)) fill_reset(a, true);
    }
    if (r == NET_OK && fill_waits(a)) r = fill_step(a);
    else if (r == NET_OK && tally_waits(a)) r = tally(a);
    else if (r == NET_OK && a->prefetch.n && !prefetch_step(a)) jmap_strs_free(&a->prefetch);
    return r;
}
void *jmap_worker_main(void *user) {
    Acc *a = user;
    a->my_url = xstrdup(a->url);
    a->my_user = xstrdup(*a->user ? a->user : a->login);
    a->http = a->own.http = http_new();
    a->line = &a->own;
    jmap_acc_client(a, a->http, true);
    if (a->prev) { // what it had not sent yet is ours now
        Acc *old = a->prev;
        jmap_acc_quiet(old);
        for (int i = 0; i < old->ops.n; i++) vec_push(&a->ops, old->ops.v[i]);
        for (int i = 0; i < old->incoming.n; i++) vec_push(&a->ops, old->incoming.v[i]);
        for (int i = 0; i < old->refused.n; i++) // nobody was told
            if (old->refused.v[i]->refusal) jmap_refusal_tell(a, old->refused.v[i], NULL); else vec_push(&a->ops, old->refused.v[i]);
        old->ops.n = old->incoming.n = old->refused.n = 0;
        pthread_mutex_lock(&a->mu); // and what it had to say to the interface, and was told by it
        for (int i = 0; i < old->moved.n; i++) vec_push(&a->moved, old->moved.v[i]);
        for (int i = 0; i < old->again.n; i++) vec_push(&a->again, old->again.v[i]);
        for (int i = 0; i < old->mine.n; i++) vec_push(&a->mine, old->mine.v[i]);
        old->mine.n = 0;
        for (int i = 0; i < old->litter_late.n; i++) vec_push(&a->litter_late, old->litter_late.v[i]);
        for (int i = 0; i < old->litter.n; i++) vec_push(&a->litter, old->litter.v[i]);
        for (int i = 0; i < old->held_late.n; i++) vec_push(&a->held_late, old->held_late.v[i]);
        old->held_late.n = 0;
        for (int i = 0; i < old->held.n; i++) if (old->held.v[i].temp) { const Held *h = &old->held.v[i]; vec_push(&a->held_late, ((Held){xstrdup(h->email), xstrdup(h->id), h->temp, h->at, 0, h->mid ? xstrdup(h->mid) : NULL, .to = h->to ? xstrdup(h->to) : NULL})); }
        old->litter.n = old->litter_late.n = 0;
        for (int i = 0; i < old->over_late.n; i++) vec_push(&a->over_late, old->over_late.v[i]);
        for (int i = 0; i < old->over_ids.n; i++) jmap_strs_add(&a->over_ids, old->over_ids.v[i]), jmap_strs_add(&a->over_marks, old->over_marks.v[i]);
        old->over_late.n = 0;
        for (int i = 0; i < old->taken.n; i++) vec_push(&a->taken, old->taken.v[i]);
        for (int i = 0; i < old->wired.n; i++) vec_push(&a->wired, old->wired.v[i]);
        for (int i = 0; i < old->arrived.n; i++) vec_push(&a->arrived, old->arrived.v[i]);
        pthread_mutex_unlock(&a->mu);
        if (old->moved.n) jmap_post_send(jmap_post_new(a, jmap_run_moved));
        old->moved.n = old->again.n = old->arrived.n = 0;
        jmap_ops_sort(a);
        jmap_acc_end_prev(a);
    }
    pthread_mutex_lock(&a->mu); // the keyring first: what is on the disk cannot be read without it
    while (!jmap_key_answered() && !a->leaving && !atomic_load(&a->stop)) {
        double when = now_s() + 0.5;
        pthread_cond_timedwait(&a->wake, &a->mu, &(struct timespec){(time_t)when, (long)((when - floor(when)) * 1e9)});
    }
    pthread_mutex_unlock(&a->mu);
    bool opened = jmap_key_known();
    load(a);
    if (opened) jmap_ops_incoming(a); // what an earlier run was refused is told now, and not when there is a password and a line: the letters stand where they were from the first moment on
    a->has_secret = jmap_acc_secret(a);
    double look_at = 0; // the session
    double watch_at = 0; // a shared mailbox that is open
    double look_again = 0;     // for a key that is locked away
    double slept = wall_minus_mono();
    bool said_ok = false, offline = false;
    int said_shut = 0;
    PutOff said_pause = PUT_ON;
    double say_again = 0;
    for (;;) {
        Strs old = {0};
        char *query = NULL;
        int token;
        pthread_mutex_lock(&a->mu);
        for (int i = 0; i < a->older.n; i++) vec_push(&old, a->older.v[i]);
        a->older.n = 0;
        query = a->query;
        a->query = NULL;
        token = a->query_token;
        const bool try_now = a->try_now;
        a->try_now = false;
        char *kept = a->share_said;
        a->share_said = NULL;
        bool now = a->sync_now, leaving = a->leaving, up = a->parent ? a->told : a->push_up;
        bool keyring = a->keyring;
        a->sync_now = a->keyring = a->unkept = false;
        for (int t = 0; t < T_COUNT; t++) {
            if (a->pushed[t] && !str_eq(a->pushed[t], a->state[t])) a->want |= 1u << t | (t == T_EMAIL ? 1u << T_BOX : 0); // our own changes come back too: known already
            free(a->pushed[t]);
            a->pushed[t] = NULL;
        }
        pthread_mutex_unlock(&a->mu);
        if (kept && *kept) state_keep(a, T_SHARE, kept), jmap_db_commit(a->store, false);
        free(kept);
        jmap_ops_incoming(a);
        jmap_ops_arrivals(a); // also while the server is given a rest: what lies there would wake this thread at once, again and again, until that is over (inputs)
        Strs again = {0};
        pthread_mutex_lock(&a->mu);
        for (int i = 0; i < a->again.n; i++) vec_push(&again, a->again.v[i]);
        a->again.n = 0;
        pthread_mutex_unlock(&a->mu);
        for (int i = 0; i < again.n; i++) { // a move that failed: here it still is
            if (*again.v[i] == 'M') { mail_again(a, again.v[i] + 1); continue; }
            Buf b = {0}, list = {0};
            if (jmap_db_get(a->store, again.v[i], &b)) {
                buf_fmt(&list, "[%s]", b.p);
                objects_post(a, *again.v[i] == 'K' ? T_CONTACT : T_EVENT, list.p, list.n);
            }
            buf_free(&b); buf_free(&list);
        }
        jmap_strs_free(&again);
        if (atomic_load(&a->stop) || (leaving && (!a->ses || (jmap_ops_last(a), true)))) { jmap_strs_free(&old); if (query) jmap_search_over(a, token, SEARCH_CUT); free(query); break; }

        double t = now_s();
        if (now || keyring || t >= look_again) { // a question to the person only when they did something
            jmap_unlock_local(now, &a->stop);
            if (!opened && jmap_key_known()) { // it came late
                opened = true;
                jmap_ops_keep(a);
                if (!a->ses && !a->known[T_EMAIL].n) {
                    Db *was = a->store;
                    pthread_mutex_lock(&a->mu);
                    a->store = NULL;
                    pthread_mutex_unlock(&a->mu);
                    jmap_db_close(was);
                    if (*a->whose_is) memcpy(a->whose_also, a->whose_is, sizeof a->whose_also);
                    free(a->whose);
                    a->whose = NULL;
                    whose_set(a, "");
                    a->whose_again = true;
                    a->whose_sure = false; // which one it was stands on the disk
                    load(a);
                } // nothing has come from the server yet: then the disk knows more
            }
            if (!a->has_secret && (now || jmap_key_known()) && (a->has_secret = jmap_acc_secret(a))) a->retry_at = 0;
            else if ((now || (keyring && secret_unlocked())) && !a->parent && a->has_secret && jmap_cred_unsaved(a->cred)) jmap_acc_secret(a); // the keyring may take it now
            look_again = t + 15;
        }
        // Now and then the session anew: what is shared with us, limits, addresses. No push tells of these, so that it is up does not help
        bool look = a->ses && !a->parent && (now || t >= a->poll_at || t >= look_at);
        if (now) { ask_everything(a); a->failures = 0; a->retry_at = 0; for (int i = 0; i < a->ops.n; i++) if (a->ops.v[i]->unsaid) a->ops.v[i]->aside = 0; }
        if (try_now && !a->ses) {
            if (a->retry_at < INFINITY) a->retry_at = 0;
            else jmap_jobs_fail(a, a->why ? a->why : ""); // not again with a password that was refused
        }
        pthread_mutex_lock(&a->mu);
        bool opened_now = a->look_now;
        a->look_now = false;
        if (a->look_soon) look_at = MIN(look_at, t + 2);
        a->look_soon = false;
        if (a->look_session) look_at = 0;
        a->look_session = false;
        pthread_mutex_unlock(&a->mu);
        bool watched = a->parent && atomic_load(&jmap_watched) == a->id;
        if (look && t >= look_at) a->want |= 1u << T_EMAIL | 1u << T_BOX | 1u << T_THREAD; // letters that another program puts in: some servers push nothing for these
        if (a->ses && watched && (opened_now || t >= watch_at)) a->want |= 1u << T_EMAIL | 1u << T_BOX | 1u << T_THREAD, watch_at = t + jmap_watch;
        for (int k = 0; k < T_COUNT && a->ses && a->doubt; k++) if (a->doubt & 1u << k && t >= a->doubt_at[k]) {
            a->tally |= k == T_EMAIL;
            a->want |= 1u << k;
            a->doubt &= ~(1u << k);
        }
        a->tidy |= now || t >= a->poll_at || a->mine.n >= 20;
        if (a->ses && t >= a->poll_at) ask_everything(a); // and only then its time moves on: a look at the session just before it is no poll
        if (t >= a->retry_at) {
            Net n = NET_OK;
            char err[ERR_TEXT] = "";
            *a->err = 0;
            if (!a->ses) {
                if (!said_ok && !a->failures) jmap_post_state(a, ACC_CONNECTING, NULL);
                n = connect_now(a, err);
                if (n == NET_OK) { ask_everything(a); said_ok = false; look_at = t + jmap_poll; }
            } else if (runs_out(a)) n = renew(a, a->ses->cred, err);
            else if (look || (a->ignored_state && !str_eq(a->ignored_state, a->ses->state))) {
                Session *s = NULL;
                char why[ERR_TEXT] = "", ask[256] = "";
                look_at = t + jmap_poll;
                if (jmap_session_fetch(a->http, a->my_url, a->ses->auth, &(Trust){NULL, &a->hosts}, &s, NULL, ask, why) == NET_OK) {
                    if (a->ignored_state) { free(s->state); s->state = xstrdup(a->ignored_state); } // some servers never agree with themselves here
                    s->cred = a->ses->cred;
                    if (!a->jid || jmap_session_for(s, a->jid)) session_use(a, s);
                    else { jmap_session_drop(s); n = NET_REFUSED; snprintf(err, sizeof err, "%s", tr("This is no longer shared with you.")); jmap_post_send(jmap_post_new(a, jmap_run_unshared)); }
                } else if (*ask) { n = NET_REFUSED; memcpy(err, why, sizeof err); }
            }
            if (n == NET_OK) {
                n = step(a, &old, &query, token);
                if (n == NET_AUTH && a->cred->oauth && a->ses && now_s() - a->renewed >= jmap_renew_pause) { // taken back before its time: a new one may do
                    n = renew(a, a->ses->cred, err);
                    if (n == NET_OK) { jmap_strs_free(&old); if (query) { put_back(a, query, token); query = NULL; } continue; }
                }
                const bool stranger = a->stranger;
                a->stranger = false;
                a->look |= stranger;
                if (n != NET_OK && a->bar) n = NET_LATER, snprintf(a->err, sizeof a->err, "%s", jmap_bar_text(a->bar)); // outside of the queue (see jmap_ops_run)
                a->bar = BAR_NONE;
                if (n != NET_OK && stranger) { // nothing was sent, and nothing is wrong
                    if (query) put_back(a, query, token);
                    pthread_mutex_lock(&a->mu);
                    for (int i = 0; i < old.n; i++) vec_push(&a->older, old.v[i]);
                    pthread_mutex_unlock(&a->mu);
                    vec_free(&old);
                    continue;
                }
                if (n == NET_OK) {
                    const int shut = !jmap_key_known() ? 1 : jmap_db_in_memory(jmap_ops_db()) ? 2 : a->no_room ? 3 : jmap_ops_unheard(a) ? 4 : 0; // 4: one order is never answered (1130). 3: a letter waits for the disk. 2: the keyring is open, and the disk does not give our file, or not take the box (638)
                    if (!said_ok) {
                        pthread_mutex_lock(&a->mu);
                        a->push_soon = true;
                        pthread_cond_broadcast(&a->slot);
                        pthread_mutex_unlock(&a->mu);
                    }
                    if (!said_ok || shut != said_shut) {
                        said_pause = PUT_ON;
                        jmap_post_state(a, ACC_OK, !shut ? NULL
                            : shut == 3 ? tr("The disk is full. Letters wait here until there is room on it.")
                            : shut == 4 ? tr("The server does not answer one of your changes. Everything else goes on, and Fosta tries that one again later.")
                            : shut == 2 ? tr("The file with your waiting letters cannot be opened just now, so letters from last time are not sent. Fosta tries again by itself.")
                            : jmap_key_lost()
                            ? tr("The key to your saved mail is gone from the keyring. Nothing is saved, and letters still waiting from last time cannot be sent. If it does not come back, delete everything in the settings, under About, and sign in again.")
                            : jmap_key_file() ? tr("The file with the passwords does not open, so nothing is saved, and letters still waiting from last time are not sent. The settings say more, under Accounts.")
                            : jmap_key_full() ? tr("The disk is full. Nothing is kept on this computer until there is room on it.") // no keyring to unlock (564)
                            : jmap_key_known() ? NULL // another one has just found it: the next round says how it is
                            : tr("Your keyring is locked, so nothing is saved, and letters still waiting from last time are not sent. Unlock it, then check for mail."));
                    }
                    const PutOff pause = jmap_ops_put_off(a);
                    enum { ONCE_MORE = 15 }; // seconds. As long as it waits: something else may have stood there, and is gone by now. Not in each round, for the word wakes the worker, and it would never rest
                    if (pause != said_pause || (pause && now_s() >= say_again)) {
                        Post *p = jmap_post_new(a, run_put_off);
                        p->num = said_pause = pause;
                        say_again = now_s() + ONCE_MORE;
                        jmap_post_send(p);
                    }
                    said_ok = true;
                    if (!a->vouched) jmap_vouch(a);
                    said_shut = shut;
                    a->failures = 0;
                    if (t >= a->poll_at) a->poll_at = now_s() + (up ? POLL_WITH_PUSH : jmap_poll);
                    if (!up) a->poll_at = MIN(a->poll_at, now_s() + jmap_poll);
                } else if (*err) {} // the sign-in says it better
                else if (n == NET_OFFLINE) snprintf(err, sizeof err, tr("%.600s What you do is kept and sent later."), CLIP(*a->err ? a->err : tr("There is no connection to the server."), 600));
                else snprintf(err, sizeof err, "%s", *a->err ? a->err : tr("The server has a problem. Fosta tries again soon."));
            }
            offline = n == NET_OFFLINE;
            if (n != NET_OK && !atomic_load(&a->stop)) { failed(a, n, *err ? err : tr("The mail server could not be reached. Fosta tries again soon.")); said_ok = false; }
        }
        if (query) { // no connection: what is here has to do
            jmap_search_over(a, token, a->ses && !offline ? SEARCH_FAILED : SEARCH_OFFLINE);
            free(query);
        }
        lent_back(a);
        jmap_strs_free(&old);
        jmap_db_tidy(a->store);
        jmap_db_tidy(jmap_ops_db());
        // Awake at least every half minute, to notice that the machine has slept: the lines are dead then
        const bool settled = jmap_ops_settled(a);
        a->no_room &= !settled;
        double next = now_s() + (settled ? 30 : 2); // a disk that was full may have room again
        if (a->ses && now_s() >= a->retry_at && (fill_waits(a) || a->recount || a->prefetch.n || a->want || (a->tallied == TALLY_COMPARED && tally_waits(a)))) continue; // the same question as in step(), or it would run in a circle (909)
        if (a->failures) next = MIN(next, a->retry_at); // else a star that met a passing trouble would wait for the next look
        if (a->litter.n && a->ses) next = MIN(next, MAX(a->litter_at, a->retry_at));
        for (int k = 0; k < T_COUNT && a->ses; k++) if (a->doubt & 1u << k) next = MIN(next, MAX(a->doubt_at[k], a->retry_at));
        if (watched && a->ses) next = MIN(next, MAX(watch_at, a->retry_at));
        next = MIN(next, a->ses ? MAX(a->parent ? a->poll_at : MIN(a->poll_at, look_at), a->retry_at) : a->retry_at);
        if (a->ses) next = MIN(next, MAX(jmap_ops_next(a), a->retry_at));
        wait_until(a, next);
        double s = wall_minus_mono();
        if (s > slept + 5) {
            log_msg("sync: the machine has slept");
            pthread_mutex_lock(&a->mu);
            for (int i = 0; i < a->clients.n; i++) http_awake(a->clients.v[i]);
            a->sync_now = true;
            pthread_mutex_unlock(&a->mu);
        }
        slept = s;
    }
    jmap_db_commit(a->store, true);
    jmap_acc_client(a, a->http, false);
    http_free(a->http);
    a->http = NULL;
    jmap_line_free(&a->own);
    pthread_mutex_lock(&a->mu);
    a->worker_done = true;
    if (a->lend) a->lend = NULL, pthread_cond_broadcast(&a->slot); // whoever lent it has waited for this, also when all of it ends
    pthread_mutex_unlock(&a->mu);
    return NULL;
}
