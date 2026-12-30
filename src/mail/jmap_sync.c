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
};
enum { FIRST_PAGE = 50, LIST_PAGE = 5000, BACKFILL_MAX = 100000, OLDER_STEP = 1000, PREFETCH_MAX = 200, POLL_WITH_PUSH = 900 };
atomic_int jmap_renew_pause = 30; // seconds: a token refused again so soon is not renewed again
atomic_int jmap_watch = 12; // seconds: a mailbox of somebody else that is open
atomic_int jmap_poll = 60; // seconds, when the server cannot push; tests are less patient

static double wall_minus_mono(void) { // jumps when the machine has slept
    struct timespec a, b;
    clock_gettime(CLOCK_BOOTTIME, &a);
    clock_gettime(CLOCK_MONOTONIC, &b);
    return (double)(a.tv_sec - b.tv_sec) + (double)(a.tv_nsec - b.tv_nsec) * 1e-9;
}
Net jmap_call(Acc *a, Req *q) {
    Net n = jmap_req_send(q, a, a->http, a->ses->auth);
    if (n != NET_OK) { memcpy(a->err, q->err, sizeof a->err); a->wait = q->wait; }
    if (n == NET_OK && q->session_state && !str_eq(q->session_state, a->ses->state) && !str_eq(q->session_state, a->ignored_state)) {
        // Limits, addresses or accounts have changed: ask again, once for each new state
        free(a->ignored_state);
        a->ignored_state = xstrdup(q->session_state);
    }
    return n;
}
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
enum { HOLES = 5 }; // so often in a row; a server that always answers so is believed then, and the letters are counted
bool jmap_whole(Acc *a, const char *const *ids, int n, const Json *res) {
    Set there = {0};
    const Json *list = json_get(res, "list"), *lost = json_get(res, "notFound");
    for (const Json *x = list && list->type == J_ARR ? list->child : NULL; x; x = x->next) if (json_str(x, "id")) jmap_set_add(&there, json_str(x, "id"));
    for (const Json *x = lost && lost->type == J_ARR ? lost->child : NULL; x; x = x->next) if (x->type == J_STR) jmap_set_add(&there, x->str);
    bool all = true;
    for (int i = 0; i < n && all; i++) all = jmap_set_has(&there, ids[i]);
    jmap_set_free(&there);
    if (all) { a->holes = 0; return true; }
    log_msg("sync: an answer leaves out what was asked for");
    if (++a->holes < HOLES) return false;
    a->holes = 0;
    a->tally = true;
    return true;
}
static void in_doubt(Acc *a, Type t) {
    log_msg("sync: %s: this answer is not believed, it is asked for again", JMAP_TYPES[t].name);
    if (!a->doubt) {
        a->doubt_at = now_s() + (a->doubts < 6 ? 5 << a->doubts : 300);
        a->doubts++;
    }
    a->doubt |= 1u << t;
}

// ── What is known, in memory and on disk ────────────────────────
static void state_set(Acc *a, Type t, const char *s) {
    char key[40];
    if (!s || str_eq(a->state[t], s)) return;
    free(a->state[t]);
    a->state[t] = xstrdup(s);
    snprintf(key, sizeof key, "S%s", JMAP_TYPES[t].name);
    jmap_db_put(a->store, key, s, strlen(s));
}
void jmap_state_forget(Acc *a, Type t) {
    char key[40];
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
void jmap_object_take(Acc *a, Type t, const Json *o) {
    const char *id = json_str(o, "id");
    if (!good_id(id)) return;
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
    json_write(o, &b);
    key_of(key, sizeof key, JMAP_TYPES[t].prefix, id);
    jmap_db_put(a->store, key, b.p, b.n);
    buf_free(&b);
}
void jmap_object_drop(Acc *a, Type t, const char *id) {
    char key[600];
    jmap_set_del(&a->known[t], id);
    if (t == T_CONTACT) jmap_set_del(&a->uids, id);
    if (t == T_BOX || t == T_CALENDAR || t == T_BOOK) jmap_ref_lost(a, id);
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
            if (str_starts(src, "data:")) p->images[i] = jmap_photo_read(a, src, strstr(json_str(m, "uri"), ";base64,") + 8);
            else jmap_job_photo(a, json_str(c, "id"), src, json_str(m, "mediaType"));
        }
    }
    jmap_post_send(p);
}
static void local_post(Acc *a, const char *what, const char *text) { // kept as "vacation-3"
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
static void take_objects(Acc *a, Type t, const Json *list) {
    if (!list || list->type != J_ARR || !list->len) return;
    Buf b = {0};
    Arena arena = {0};
    if (t == T_CALENDAR) list = calendars_looked(a, &arena, list, a->cals_named);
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
static void take_mails(Acc *a, const Json *list, bool arrived, Strs *strangers) { // strangers: ids known only by their changes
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
            jmap_set_add(&a->known[T_EMAIL], m.jid);
            prefetch_add(a, &m, arrived);
        }
        b.n = 0;
        jmap_mail_pack_state(&m, &b);
        key_of(key, sizeof key, 'M', m.jid);
        jmap_db_put(a->store, key, b.p, b.n);
        m.send_at = jmap_held_at(a, m.jid);
        vec_push(&p->mails, m);
        if (p->mails.n >= 500) { jmap_post_send(p); p = NULL; }
    }
    if (p) jmap_post_send(p);
    buf_free(&b);
}
static void open_mails(Req *q, const char *props) { // the arguments that go with the ids
    jw_key(&q->w, "properties"); jw_raw(&q->w, props);
    jw_key(&q->w, "bodyProperties"); jw_raw(&q->w, "[\"type\",\"name\"]");
}
static const char STATE_PROPS[] = "[\"id\",\"mailboxIds\",\"keywords\"]";
bool jmap_no_access(const Acc *a, const char *error) { // to anything of the kind that was asked for, in an account that is shared with us
    return a->parent && (str_eq(error, "forbidden") || str_eq(error, "accountNotSupportedByMethod") || str_eq(error, "accountNotFound"));
}
static Net fetch(Acc *a, const char *const *ids, int n, const char *props, bool arrived, Strs *strangers) {
    Net r = NET_OK;
    for (int at = 0; at < n && r == NET_OK; at += a->ses->max_get) {
        int k = MIN(n - at, a->ses->max_get);
        Req q;
        jmap_req_start(&q, a->ses);
        int c = jmap_req_open(&q, CAP_MAIL, "Email/get");
        jw_key(&q.w, "ids");
        jw_arr(&q.w);
        for (int i = 0; i < k; i++) jw_str(&q.w, ids[at + i]);
        jw_end_arr(&q.w);
        open_mails(&q, props);
        jmap_req_close(&q);
        r = jmap_call(a, &q);
        const Json *res = jmap_req_result(&q, c, "Email/get"), *lost = json_get(res, "notFound");
        if (r == NET_OK && !res && jmap_no_access(a, jmap_req_error(&q, c))) { // looking at the mailboxes finds out what is left
            jmap_req_free(&q);
            a->boxes_hash = 0;
            a->want |= 1u << T_BOX;
            return NET_OK;
        }
        if (r == NET_OK && (!res || !jmap_whole(a, ids + at, k, res))) r = NET_LATER;
        take_mails(a, json_get(res, "list"), arrived, strangers);
        Strs dead = {0};
        for (const Json *x = lost && lost->type == J_ARR ? lost->child : NULL; x; x = x->next)
            if (x->type == J_STR && jmap_set_has(&a->known[T_EMAIL], x->str)) jmap_strs_add(&dead, x->str);
        gone(a, T_EMAIL, &dead);
        jmap_strs_free(&dead);
        jmap_req_free(&q);
        jmap_db_commit(a->store, false);
    }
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
        if (r == NET_OK && res && jmap_whole(a, (const char *const *)v.v + at, k, res))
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
static void ask_everything(Acc *a) {
    a->want |= ALL_TYPES;
    a->tally = true;
    a->doubts = 0;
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
        if (denied(a, CAP_MAIL, jmap_req_error(&q, l))) {}
        else if (!state || !list) { snprintf(q.err, sizeof q.err, "%s", tr("The server does not list the mail.")); r = NET_LATER; }
        else {
            state_set(a, T_EMAIL, state);
            a->fill.total = (int)CLAMP(json_int(jmap_req_result(&q, l, "Email/query"), "total", list->len), 0, 1 << 30);
            take_mails(a, list, false, NULL);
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
    for (int k = 0; k < 2; k++) {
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
// Whether the server has more changes; *n gets worse when something failed
static bool take_changes(Acc *a, const Req *q, const Asked *k, Net *n) {
    char m[40], g[40];
    snprintf(m, sizeof m, "%s/changes", JMAP_TYPES[k->t].name);
    snprintf(g, sizeof g, "%s/get", JMAP_TYPES[k->t].name);
    const Json *c = jmap_req_result(q, k->changes, m);
    if (!c) {
        const char *e = jmap_req_error(q, k->changes);
        log_msg("sync: %s: %s", m, e ? e : "no answer");
        if (e && (str_eq(e, "serverFail") || str_eq(e, "serverUnavailable") || str_eq(e, "serverPartialFail"))) { *n = NET_LATER; return false; }
        // cannotCalculateChanges, or a state it does not even recognise: from the start, keeping what we have
        jmap_state_forget(a, k->t);
        if (k->t == T_EMAIL) fill_reset(a, true); else a->want |= 1u << k->t;
        return false;
    }
    const Json *made = json_get(jmap_req_result(q, k->created, g), "list"), *upd = json_get(jmap_req_result(q, k->updated, g), "list"), *dead = json_get(c, "destroyed");
    if (!made || !upd) { *n = NET_LATER; return false; }
    for (int i = 0; i < 2; i++) { // else what is left out here would never come: the state goes on
        const Json *ids = json_get(c, i ? "updated" : "created");
        Vec(const char *) v = {0};
        for (const Json *x = ids && ids->type == J_ARR ? ids->child : NULL; x; x = x->next) if (x->type == J_STR) vec_push(&v, x->str);
        bool all = jmap_whole(a, v.v, v.n, jmap_req_result(q, i ? k->updated : k->created, g));
        vec_free(&v);
        if (!all) { *n = NET_LATER; return false; }
    }
    if (k->t == T_EMAIL) {
        Strs strangers = {0};
        take_mails(a, made, true, NULL);
        take_mails(a, upd, false, &strangers);
        *n = jmap_sync_fetch_known(a, (const char *const *)strangers.v, strangers.n);
        jmap_strs_free(&strangers);
        if (*n != NET_OK) return false;
    } else if (k->t == T_THREAD) {
        if ((*n = threads_whole(a, made)) != NET_OK || (*n = threads_whole(a, upd)) != NET_OK) return false;
    } else {
        take_objects(a, k->t, made);
        take_objects(a, k->t, upd);
    }
    Strs ids = {0};
    for (const Json *d = dead && dead->type == J_ARR ? dead->child : NULL; d; d = d->next) if (d->type == J_STR && jmap_set_has(&a->known[k->t], d->str)) jmap_strs_add(&ids, d->str);
    for (const Json *d = k->t == T_EMAIL && !a->parent && dead && dead->type == J_ARR ? dead->child : NULL; d; d = d->next) if (d->type == J_STR) jmap_set_add(&a->buried, d->str);
    gone(a, k->t, &ids);
    jmap_strs_free(&ids);
    const char *now = json_str(c, "newState");
    bool more = json_bool(c, "hasMoreChanges", false) && !str_eq(now, a->state[k->t]);
    state_set(a, k->t, now);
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
static Net sync_paged(Acc *a, Type t) { // all events or contacts, page by page
    char ql[40], g[40];
    snprintf(ql, sizeof ql, "%s/query", JMAP_TYPES[t].name);
    snprintf(g, sizeof g, "%s/get", JMAP_TYPES[t].name);
    Set seen = {0};
    char *state = NULL;
    Net r = NET_OK;
    for (int at = 0; r == NET_OK;) {
        Req q;
        jmap_req_start(&q, a->ses);
        int c = jmap_req_open(&q, JMAP_TYPES[t].cap, ql), got = 0;
        jw_kint(&q.w, "position", at);
        jw_kint(&q.w, "limit", a->ses->max_get);
        jmap_req_close(&q);
        int l = jmap_req_open(&q, JMAP_TYPES[t].cap, g);
        jmap_req_ref(&q, "#ids", c, ql, "/ids");
        jmap_req_close(&q);
        r = jmap_call(a, &q);
        const Json *res = jmap_req_result(&q, l, g), *list = json_get(res, "list");
        if (r == NET_OK && denied(a, JMAP_TYPES[t].cap, jmap_req_error(&q, c))) r = NET_REFUSED;
        else if (r == NET_OK && !list) { log_msg("sync: %s: %s", g, jmap_req_error_text(&q, l) ? jmap_req_error_text(&q, l) : "?"); r = NET_REFUSED; }
        for (const Json *o = list ? list->child : NULL; o; o = o->next, got++) if (json_str(o, "id")) jmap_set_add(&seen, json_str(o, "id"));
        if (r == NET_OK) {
            if (!state) state = xstrdup(json_str(res, "state")); // of the first page: what changed since comes as changes
            take_objects(a, t, list);
        }
        jmap_req_free(&q);
        if (!got || got < a->ses->max_get / 2) break;
        at += got;
    }
    if (r == NET_OK) { if (drop_missing(a, t, &seen)) state_set(a, t, state); else in_doubt(a, t); jmap_db_commit(a->store, false); }
    free(state);
    jmap_set_free(&seen);
    return r == NET_REFUSED ? NET_OK : r; // the mail must go on without a calendar
}
static Net sieve_text(Acc *a, const Json *list) { // of the script in force
    const Json *on = NULL;
    for (const Json *s = list ? list->child : NULL; s; s = s->next) if (json_bool(s, "isActive", false)) on = s;
    Buf b = {0};
    char err[ERR_TEXT] = "";
    if (on && json_str(on, "blobId") && jmap_download(a, a->http, json_str(on, "blobId"), "script.sieve", "application/sieve", &b, err)) local_post(a, "sieve", b.p ? b.p : "");
    else if (!on) local_post(a, "sieve", "");
    buf_free(&b);
    return NET_OK;
}
static void take_all(Acc *a, Type t, const Json *res) { // the answer to a get of everything
    const Json *list = json_get(res, "list");
    const char *state = json_str(res, "state");
    if (!list) return;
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
        if (h == a->boxes_hash) return;
        a->boxes_hash = h;
    } else if (t != T_QUOTA && a->state[t] && str_eq(a->state[t], state)) return; // a quota too has a new number without a new state
    if (t == T_VACATION) {
        Buf b = {0};
        json_write(list->child, &b);
        local_post(a, "vacation", list->child ? b.p : "{}");
        buf_free(&b);
    } else if (t == T_SIEVE) sieve_text(a, list);
    else if (t == T_SUBMISSION) for (const Json *s = list->child; s; s = s->next) jmap_held_adopt(a, s);
    else {
        Set seen = {0};
        for (const Json *o = list->child; o; o = o->next) if (json_str(o, "id")) jmap_set_add(&seen, json_str(o, "id"));
        bool sure = drop_missing(a, t, &seen);
        jmap_set_free(&seen);
        take_objects(a, t, list);
        if (!sure) { in_doubt(a, t); if (t == T_BOX) a->boxes_hash = 0; return; }
    }
    state_set(a, t, state);
}
static bool emails_moving(Acc *a) {
    bool any = false;
    for (int i = 0; i < a->ops.n; i++) any |= a->ops.v[i]->op->type <= OP_DESTROY;
    pthread_mutex_lock(&a->mu);
    for (int i = 0; i < a->incoming.n; i++) any |= a->incoming.v[i]->op->type <= OP_DESTROY;
    pthread_mutex_unlock(&a->mu);
    return any;
}
static Net sync_types(Acc *a) { // everything in a->want
    Net r = NET_OK;
    for (int t = 0; t < T_COUNT; t++) if (!a->ses->account[JMAP_TYPES[t].cap] || a->denied & 1u << JMAP_TYPES[t].cap) a->want &= ~(1u << t);
    if (a->fill.complete) a->want &= ~(1u << T_THREAD); // we have every letter: nothing to complete
    if (!a->state[T_EMAIL]) a->want &= ~(1u << T_EMAIL); // the first sync asks for the state itself
    // Counts from the server know nothing of the changes that are still on their way; the ops ask for them again when they are done
    if (emails_moving(a) && a->state[T_BOX]) a->want &= ~(1u << T_BOX);
    while (a->want && r == NET_OK && !atomic_load(&a->stop)) {
        Req q;
        Asked asked[T_COUNT];
        int all[T_COUNT], n = 0, paged = -1, named = -1;
        u32 taken = 0;
        for (int t = 0; t < T_COUNT; t++) all[t] = -1;
        jmap_req_start(&q, a->ses);
        for (int t = 0; t < T_COUNT; t++) {
            if (!(a->want & 1u << t)) continue;
            bool changes = JMAP_TYPES[t].changes && a->state[t] && !(t == T_BOX && a->known[t].n < a->ses->max_get / 2); // mailboxes are few: all of them, see take_all
            if (!changes && JMAP_TYPES[t].paged) { if (paged < 0) paged = t; continue; }
            if (q.n + (changes ? 3 : t == T_SUBMISSION || t == T_CALENDAR ? 2 : 1) > MAX(a->ses->max_calls, 3)) break;
            if (changes) ask_changes(a, &q, (Type)t, &asked[n++]);
            else if (t == T_THREAD) { // only its state: the letters bring their threads along
                all[t] = jmap_req_open(&q, CAP_MAIL, "Thread/get");
                jw_key(&q.w, "ids"); jw_arr(&q.w); jw_end_arr(&q.w);
                jmap_req_close(&q);
            } else if (t == T_SUBMISSION) {
                int c = jmap_req_open(&q, CAP_SUBMIT, "EmailSubmission/query");
                jw_key(&q.w, "filter"); jw_raw(&q.w, "{\"undoStatus\":\"pending\"}");
                jmap_req_close(&q);
                all[t] = jmap_req_open(&q, CAP_SUBMIT, "EmailSubmission/get");
                jmap_req_ref(&q, "#ids", c, "EmailSubmission/query", "/ids");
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
    return r;
}

// ── Older letters and searches ──────────────────────────────────
static Net older(Acc *a, const char *box) {
    if (a->fill.complete) return NET_OK;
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
        int n = ids && ids->type == J_ARR ? ids->len : 0;
        for (const Json *i = n ? ids->child : NULL; i; i = i->next)
            if (i->type == J_STR && good_id(i->str) && want.n < 200 && !jmap_set_has(&a->known[T_EMAIL], i->str)) jmap_strs_add(&want, i->str);
        if (r == NET_OK) r = jmap_sync_fetch_full(a, (const char *const *)want.v, want.n, false);
        found += want.n;
        at += n;
        jmap_strs_free(&want);
        jmap_req_free(&q);
        if (!n) break;
    }
    return r;
}
static bool newer_search(Acc *a) {
    pthread_mutex_lock(&a->mu);
    bool newer = a->query;
    pthread_mutex_unlock(&a->mu);
    return newer || atomic_load(&a->stop);
}
static Net search(Acc *a, const char *filter, int token) {
    Net r = NET_OK;
    bool done = false;
    if (!a->ses->account[CAP_MAIL] || a->denied & 1u << CAP_MAIL) { // only a calendar is shared
        Post *p = jmap_post_new(a, jmap_run_search);
        p->num = token;
        p->flag = true;
        jmap_post_send(p);
        return r;
    }
    for (int at = 0; !done && r == NET_OK && !newer_search(a);) {
        Req q;
        jmap_req_start(&q, a->ses);
        int c = jmap_req_open(&q, CAP_MAIL, "Email/query"), page = 100;
        jw_key(&q.w, "filter"); jw_raw(&q.w, filter);
        jw_key(&q.w, "sort"); jw_raw(&q.w, "[{\"property\":\"receivedAt\",\"isAscending\":false}]");
        jw_kint(&q.w, "position", at);
        jw_kint(&q.w, "limit", page);
        jmap_req_close(&q);
        r = jmap_call(a, &q);
        if (r != NET_OK) { jmap_req_free(&q); break; }
        const Json *ids = json_get(jmap_req_result(&q, c, "Email/query"), "ids");
        int n = ids && ids->type == J_ARR ? ids->len : 0;
        if (!ids) log_msg("search: %s for %s", jmap_req_error_text(&q, c) ? jmap_req_error_text(&q, c) : "refused", filter);
        done = n < page || at + n >= 1000;
        Strs want = {0};
        Post *p = jmap_post_new(a, jmap_run_search);
        p->num = token;
        p->ids = arena_alloc(&p->arena, (size_t)n * sizeof *p->ids + 1);
        for (const Json *i = n ? ids->child : NULL; i; i = i->next) {
            if (i->type != J_STR || !good_id(i->str)) continue;
            p->ids[p->n++] = keep_text(&p->arena, i->str);
            if (!jmap_set_has(&a->known[T_EMAIL], i->str)) jmap_strs_add(&want, i->str);
        }
        p->flag = done;
        r = jmap_sync_fetch_full(a, (const char *const *)want.v, want.n, false); // the letters first, then that they match
        jmap_post_send(p);
        at += n;
        jmap_strs_free(&want);
        jmap_req_free(&q);
    }
    if (!done && r != NET_OK) { // not now: the local results have to do
        Post *p = jmap_post_new(a, jmap_run_search);
        p->num = token;
        p->flag = true;
        jmap_post_send(p);
    }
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
            if (t == T_CONTACT) jmap_map_put(&a->uids, id, json_str(o, "uid") ? json_str(o, "uid") : id);
            if ((t == T_CALENDAR || t == T_BOOK) && (json_bool(o, "isDefault", false) || a->known[t].n == 1)) jmap_ref_set(a, t == T_BOOK ? "#book" : "#calendar", id);
        }
        objects_post(a, (Type)t, l.lists[t].p, l.lists[t].n);
        arena_free(&arena);
        buf_free(&l.lists[t]);
    }
    if (l.mails.n) qsort(l.mails.v, (size_t)l.mails.n, sizeof *l.mails.v, by_date);
    Post *p = NULL;
    int lost = 0;
    bool stray = false; // a letter that lies in no mailbox we know: the mailbox is no longer shared
    for (int i = 0; i < l.mails.n; i++) {
        const Pair *x = &l.mails.v[i];
        if (!x->e.key || !x->m.key) { lost++; continue; }
        if (!p) p = jmap_post_new(a, jmap_run_mails);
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
        for (int t = 0; t < T_COUNT; t++) jmap_state_forget(a, (Type)t);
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
static void session_use(Acc *a, Session *s) {
    int caps = 0;
    for (int i = 0; i < CAP_COUNT; i++) if (s->account[i]) caps |= 1 << i;
    pthread_mutex_lock(&a->mu);
    Session *old = a->ses;
    a->ses = s;
    free(a->why);
    a->why = NULL;
    pthread_cond_broadcast(&a->slot);
    pthread_mutex_unlock(&a->mu);
    jmap_session_drop(old);
    char *whose = whose_now(a);
    a->whose_sure &= !whose || str_eq(whose, a->whose);
    free(whose);
    Post *p = jmap_post_new(a, jmap_run_session);
    p->kind = caps;
    p->num = s->max_delay > 0;
    p->uid = (u64)s->max_files;
    p->x = (double)s->max_upload;
    jmap_post_send(p);
    if (!a->parent) tell_shared(a, s);
    // Of a calendar alone there is no mail to fetch; and mail may be shared later
    if (!s->account[CAP_MAIL]) a->fill.begun = a->fill.listed = a->fill.complete = true;
    else if (!a->state[T_EMAIL] && a->fill.complete) fill_reset(a, false);
    char json[80];
    snprintf(json, sizeof json, "{\"caps\":%d,\"later\":%s}", caps, s->max_delay > 0 ? "true" : "false");
    Buf was = {0};
    if (!jmap_db_get(a->store, "Xcaps", &was) || !str_eq(was.p, json)) jmap_db_put(a->store, "Xcaps", json, strlen(json));
    buf_free(&was);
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
        jmap_jobs_go(a);
    }
    free(url);
    free(user);
    return n;
}

// ── The loop ────────────────────────────────────────────────────
static bool inputs(const Acc *a) { // under mu
    bool any = a->incoming.n || a->again.n || a->arrived.n || a->look_now || a->look_soon || a->sync_now || a->try_now || a->keyring || a->unkept || a->unsure.n || a->older.n || a->query || a->leaving || atomic_load(&a->stop);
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
    // A server that errs now and then lets most of it through: then the pause begins anew, or a letter in ten steps would take half an hour (533). One that is
    // down lets nothing through, and the pause grows as ever; and what the server itself asks for (Retry-After) holds in any case
    if (a->onward) a->failures = 0;
    a->onward = false;
    a->failures++;
    double pause = MAX(jmap_backoff(a->failures - 1, n == NET_OFFLINE ? 60 : 300), a->wait);
    a->wait = 0;
    a->retry_at = n == NET_AUTH ? INFINITY : now_s() + pause;
    if (n == NET_AUTH) no_session(a, ACC_AUTH, err);
    else if (n == NET_OFFLINE) no_session(a, ACC_OFFLINE, err);
    else if (!a->ses || a->failures > 3) no_session(a, ACC_ERROR, err);
}
static void put_back(Acc *a, char *query, int token) { // a search that could not be done just now
    pthread_mutex_lock(&a->mu);
    if (a->query) free(query);
    else { a->query = query; a->query_token = token; }
    pthread_mutex_unlock(&a->mu);
}
static const char *pause_text(void) { return tr("The mail server takes no more letters just now. Yours are kept, and Fosta sends them as soon as it may."); }
static void run_put_off(Acc *a, Post *p) { // beside whatever else there is to say about the account
    Account *m = a ? account_get(a->id) : NULL;
    if (!m || (p->flag ? m->state != ACC_OK || m->error : !str_eq(m->error, pause_text()))) return;
    free(m->error);
    m->error = p->flag ? xstrdup(pause_text()) : NULL;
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
// letter under the same id says that it is another store. None at all, or none that is found, says nothing: a wrong "yes" throws away what the person has done (553)
static void named_add(Strs *ids, int most, const char *id) { if (ids->n < most && id && *id && *id != '#' && !jmap_strs_has(ids, id)) jmap_strs_add(ids, id); }
static Net other_letters(Acc *a, bool *other) {
    enum { MOST = 100 };
    const int most = MIN(MOST, a->ses->max_get);
    Strs ids = {0};
    *other = false;
    if (!a->ses->account[CAP_MAIL] || a->denied & 1u << CAP_MAIL) return NET_OK;
    for (int i = 0; i < a->ops.n; i++) {
        const Rec *r = a->ops.v[i];
        for (int k = 0; r->op->type <= OP_DESTROY && k < r->op->n; k++) named_add(&ids, most, r->op->jids[k]);
        for (int k = 0; k < r->replaces.n; k++) named_add(&ids, most, r->replaces.v[k]);
    }
    for (int i = 0; i < a->litter.n; i++) named_add(&ids, most, a->litter.v[i]);
    for (u32 i = 0; i < a->known[T_EMAIL].cap && ids.n < most; i++) named_add(&ids, most, jmap_set_at(&a->known[T_EMAIL], i));
    if (!ids.n) return NET_OK;
    Req q;
    jmap_req_start(&q, a->ses);
    int c = jmap_req_get(&q, CAP_MAIL, "Email", (const char *const *)ids.v, ids.n, "[\"id\",\"messageId\",\"size\"]");
    Net n = jmap_call(a, &q);
    const Json *list = n == NET_OK ? json_get(jmap_req_result(&q, c, "Email/get"), "list") : NULL;
    if (n == NET_OK && !list) n = NET_LATER; // not knowing is neither: asked again before anything is done
    for (const Json *e = list ? list->child : NULL; e; e = e->next) {
        Arena arena = {0};
        Buf b = {0};
        Mail m = {0};
        char key[600];
        key_of(key, sizeof key, 'E', json_str(e, "id") ? json_str(e, "id") : "");
        if (jmap_db_get(a->store, key, &b) && jmap_mail_unpack(&arena, b.p, b.n, &m)) {
            const Json *mid = json_at(json_get(e, "messageId"), 0);
            const char *now = mid && mid->type == J_STR ? mid->str : NULL, *was = m.e.message_id && *m.e.message_id ? m.e.message_id : NULL;
            *other |= now && was ? !str_eq(now, was) : json_get(e, "size") && (u64)json_int(e, "size", 0) != m.e.size;
            jmap_mail_free(&m);
        }
        buf_free(&b);
        arena_free(&arena);
    }
    jmap_req_free(&q);
    jmap_strs_free(&ids);
    return n;
}
static void store_forget(Acc *a) { // everything here that has an id from there. What was written here and has not gone stays (jmap_ops_elsewhere)
    for (int i = 0; i < a->ops.n; i++) jmap_refs_in(a, a->ops.v[i]);
    jmap_names_forget(a);
    jmap_held_forget(a);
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
    jmap_strs_free(&a->gone_boxes); jmap_strs_free(&a->prefetch); jmap_strs_free(&a->reread);
    jmap_set_free(&a->looked); jmap_set_free(&a->buried);
    pthread_mutex_lock(&a->mu);
    jmap_strs_free(&a->unsure); jmap_strs_free(&a->older);
    pthread_mutex_unlock(&a->mu);
    fill_reset(a, false);
    a->recount = a->tally = false;
}
Net jmap_whose(Acc *a) {
    char key[40], *now;
    if (a->whose_sure || !a->ses) return NET_OK;
    if (!(now = whose_now(a))) return NET_OK;
    snprintf(key, sizeof key, "op-whose/%d", a->id);
    if (!a->whose) { // "0123456789abcdef https://mail.example.org 0 b"
        Buf b = {0};
        if (jmap_db_get(jmap_ops_db(), key, &b) && b.n > 17) snprintf(a->whose_is, sizeof a->whose_is, "%.16s", b.p), a->whose = xstrndup(b.p + 17, b.n - 17);
        buf_free(&b);
        snprintf(key, sizeof key, "op-were/%d", a->id);
        if (jmap_db_get(jmap_ops_db(), key, &b)) snprintf(a->whose_were, sizeof a->whose_were, "%s", b.p ? b.p : "");
        buf_free(&b);
        snprintf(key, sizeof key, "op-whose/%d", a->id);
    }
    const char *was = a->whose ? strchr(a->whose, ' ') : NULL, *is = strchr(now, ' ');
    if (was && was[1] != is[1]) { free(now); a->whose_sure = true; return NET_OK; } // the session leaves out the account for mail, for a moment or for good: that says nothing about the letters, and nothing is done to them without it
    if (a->whose && !str_eq(a->whose, now)) {
        bool same = str_eq(was, is); // another account is another store, whatever lies in it
        if (same) {
            bool other;
            jmap_litter_adopt(a);
            Net n = other_letters(a, &other);
            if (n != NET_OK && n != NET_REFUSED) { free(now); return n; }
            same = !other;
        } else jmap_litter_adopt(a);
        log_msg("sync: %s behind this address", same ? "the server has another name, and it is the same mailbox" : "another mailbox is");
        if (!same) {
            store_forget(a);
            if (!a->whose_again) *a->whose_also = 0;
            char were[sizeof a->whose_were];
            snprintf(were, sizeof were, "%.16s %.119s", a->whose_is, a->whose_were); // the eight newest
            memcpy(a->whose_were, were, sizeof a->whose_were);
            snprintf(a->whose_is, sizeof a->whose_is, "%016llx", (unsigned long long)jmap_key_now());
            jmap_ops_elsewhere(a);
            jmap_strs_free(&a->reread);
            a->want = 0;
            ask_everything(a);
            jmap_db_commit(a->store, false);
        }
    }
    if (!*a->whose_is) snprintf(a->whose_is, sizeof a->whose_is, "%016llx", (unsigned long long)jmap_key_now());
    if (jmap_key_known() && !str_eq(a->whose, now)) { // last of all: a run that ends before does it again
        Buf b = {0};
        buf_fmt(&b, "%s %s", a->whose_is, now);
        jmap_db_together(jmap_ops_db(), true);
        jmap_db_put(jmap_ops_db(), key, b.p, b.n);
        snprintf(key, sizeof key, "op-were/%d", a->id);
        if (*a->whose_were) jmap_db_put(jmap_ops_db(), key, a->whose_were, strlen(a->whose_were));
        jmap_db_together(jmap_ops_db(), false);
        buf_free(&b);
    }
    free(a->whose);
    a->whose = now;
    a->whose_sure = true;
    a->whose_again = false;
    jmap_ops_elsewhere(a); // what came from the disk with the mark of one before: the run ended before it was looked at
    Post *p = jmap_post_new(a, jmap_run_whose);
    p->a = keep_text(&p->arena, a->whose_is);
    jmap_post_send(p);
    return NET_OK;
}
static Net step(Acc *a, Strs *older_, char **query, int token) { // one round of whatever is most urgent
    // What waits to be done names mailboxes by what they are for ("#sent"). When none has ever been asked for (the file with what we knew
    // was unreadable, or deleted by hand) they come first, or the two would wait for one another for ever (534)
    Net r = jmap_whose(a);
    if (r == NET_OK && a->ops.n && !a->state[T_BOX] && a->ses->account[CAP_MAIL] && !(a->denied & 1u << CAP_MAIL)) a->want |= 1u << T_BOX, r = sync_types(a);
    if (r == NET_OK) r = jmap_ops_run(a, false);
    if (r == NET_OK && a->want) r = sync_types(a);
    if (r == NET_OK) { // a letter that has got a new id comes first, then the old one goes. Stalwart does not always tell of the old one. If the line breaks just now, the next tally finds it
        pthread_mutex_lock(&a->mu);
        Strs ask = a->unsure;
        a->unsure = (Strs){0};
        pthread_mutex_unlock(&a->mu);
        if (ask.n && a->ses->account[CAP_MAIL] && !(a->denied & 1u << CAP_MAIL)) r = still_there(a, &ask);
        jmap_strs_free(&ask);
    }
    if (r == NET_OK) r = jmap_held_check(a);
    if (r == NET_OK) r = jmap_litter_tidy(a);
    if (r == NET_OK && a->tidy) { int gone; a->tidy = false; r = jmap_subs_tidy(a, false, &gone); }
    if (r == NET_OK && *query) { char *q = *query; *query = NULL; r = search(a, q, token); free(q); }
    for (int i = 0; i < older_->n && r == NET_OK; i++) r = older(a, older_->v[i]);
    if (r == NET_OK && a->recount) {
        a->recount = false;
        if (a->state[T_EMAIL] && !(a->denied & 1u << CAP_MAIL)) fill_reset(a, true);
    }
    if (r == NET_OK && fill_waits(a)) r = fill_step(a);
    else if (r == NET_OK && a->tally && !a->want && a->fill.complete && a->state[T_EMAIL] && !a->ops.n && a->ses->account[CAP_MAIL] && !(a->denied & 1u << CAP_MAIL)) r = tally(a);
    else if (r == NET_OK && a->prefetch.n && !prefetch_step(a)) a->prefetch.n = 0;
    return r;
}
void *jmap_worker_main(void *user) {
    Acc *a = user;
    a->my_url = xstrdup(a->url);
    a->my_user = xstrdup(*a->user ? a->user : a->login);
    a->http = http_new();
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
        old->litter.n = old->litter_late.n = 0;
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
    a->has_secret = jmap_acc_secret(a);
    double look_at = 0; // the session
    double watch_at = 0; // a shared mailbox that is open
    double look_again = 0;     // for a key that is locked away
    double slept = wall_minus_mono();
    bool said_ok = false, said_shut = false, said_pause = false;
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
        bool now = a->sync_now, leaving = a->leaving, up = a->parent ? a->told : a->push_up;
        bool keyring = a->keyring;
        a->sync_now = a->keyring = a->unkept = false;
        for (int t = 0; t < T_COUNT; t++) {
            if (a->pushed[t] && !str_eq(a->pushed[t], a->state[t])) a->want |= 1u << t | (t == T_EMAIL ? 1u << T_BOX : 0); // our own changes come back too: known already
            free(a->pushed[t]);
            a->pushed[t] = NULL;
        }
        pthread_mutex_unlock(&a->mu);
        jmap_ops_incoming(a);
        Strs again = {0};
        pthread_mutex_lock(&a->mu);
        for (int i = 0; i < a->again.n; i++) vec_push(&again, a->again.v[i]);
        a->again.n = 0;
        pthread_mutex_unlock(&a->mu);
        for (int i = 0; i < again.n; i++) { // a move that failed: here it still is
            Buf b = {0}, list = {0};
            if (jmap_db_get(a->store, again.v[i], &b)) {
                buf_fmt(&list, "[%s]", b.p);
                objects_post(a, *again.v[i] == 'K' ? T_CONTACT : T_EVENT, list.p, list.n);
            }
            buf_free(&b); buf_free(&list);
        }
        jmap_strs_free(&again);
        if (atomic_load(&a->stop) || (leaving && (!a->ses || (jmap_ops_run(a, true), true)))) { jmap_strs_free(&old); free(query); break; }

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
                    *a->whose_is = 0;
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
        if (now) { ask_everything(a); a->failures = 0; a->retry_at = 0; }
        if (try_now && !a->ses) {
            if (a->retry_at < INFINITY) a->retry_at = 0;
            else jmap_jobs_fail(a, a->why ? a->why : ""); // not again with a password that was refused
        }
        pthread_mutex_lock(&a->mu);
        bool opened_now = a->look_now;
        a->look_now = false;
        if (a->look_soon) look_at = MIN(look_at, t + 2);
        a->look_soon = false;
        pthread_mutex_unlock(&a->mu);
        bool watched = a->parent && atomic_load(&jmap_watched) == a->id;
        if (look && t >= look_at) a->want |= 1u << T_EMAIL | 1u << T_BOX | 1u << T_THREAD; // letters that another program puts in: some servers push nothing for these
        if (a->ses && watched && (opened_now || t >= watch_at)) a->want |= 1u << T_EMAIL | 1u << T_BOX | 1u << T_THREAD, watch_at = t + jmap_watch;
        if (a->ses && a->doubt && t >= a->doubt_at) {
            a->tally |= a->doubt >> T_EMAIL & 1;
            a->want |= a->doubt;
            a->doubt = 0;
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
                if (n == NET_OK) {
                    bool shut = !jmap_key_known();
                    if (!said_ok) {
                        pthread_mutex_lock(&a->mu);
                        a->push_soon = true;
                        pthread_cond_broadcast(&a->slot);
                        pthread_mutex_unlock(&a->mu);
                    }
                    if (!said_ok || shut != said_shut) {
                        said_pause = false;
                        jmap_post_state(a, ACC_OK, !shut ? NULL : jmap_key_lost()
                            ? tr("The key to your saved mail is gone from the keyring. Nothing is saved, and letters still waiting from last time cannot be sent. If it does not come back, delete everything in the settings, under About, and sign in again.")
                            : jmap_key_full() ? tr("The disk is full. Nothing is kept on this computer until there is room on it.") // no keyring to unlock (564)
                            : tr("Your keyring is locked, so nothing is saved, and letters still waiting from last time are not sent. Unlock it, then check for mail."));
                    }
                    if (jmap_ops_put_off(a) != said_pause) {
                        Post *p = jmap_post_new(a, run_put_off);
                        p->flag = said_pause = !said_pause;
                        jmap_post_send(p);
                    }
                    said_ok = true;
                    said_shut = shut;
                    a->failures = 0;
                    if (t >= a->poll_at) a->poll_at = now_s() + (up ? POLL_WITH_PUSH : jmap_poll);
                    if (!up) a->poll_at = MIN(a->poll_at, now_s() + jmap_poll);
                } else if (*err) {} // the sign-in says it better
                else if (n == NET_OFFLINE) snprintf(err, sizeof err, tr("%.600s What you do is kept and sent later."), CLIP(*a->err ? a->err : tr("There is no connection to the server."), 600));
                else snprintf(err, sizeof err, "%s", *a->err ? a->err : tr("The server has a problem. Fosta tries again soon."));
            }
            if (n != NET_OK && !atomic_load(&a->stop)) { failed(a, n, *err ? err : tr("The mail server could not be reached. Fosta tries again soon.")); said_ok = false; }
        }
        if (query) { // no connection: what is here has to do
            Post *p = jmap_post_new(a, jmap_run_search);
            p->num = token;
            p->flag = true;
            jmap_post_send(p);
            free(query);
        }
        jmap_strs_free(&old);
        // Awake at least every half minute, to notice that the machine has slept: the lines are dead then
        double next = now_s() + (jmap_ops_settled(a) ? 30 : 2); // a disk that was full may have room again
        if (a->ses && now_s() >= a->retry_at && (fill_waits(a) || a->recount || a->prefetch.n || a->want || (a->tally && a->tallied == TALLY_COMPARED && !a->ops.n))) continue;
        if (a->failures) next = MIN(next, a->retry_at); // else a star that met a passing trouble would wait for the next look
        if (a->litter.n && a->ses) next = MIN(next, MAX(a->litter_at, a->retry_at));
        if (a->doubt && a->ses) next = MIN(next, MAX(a->doubt_at, a->retry_at));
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
    pthread_mutex_lock(&a->mu);
    a->worker_done = true;
    pthread_mutex_unlock(&a->mu);
    return NULL;
}
