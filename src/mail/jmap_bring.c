// A letter goes from one account into another. The order (OP_BRING) lies with the new account, on the disk like every
// other, and it is over only when that server has the letter for certain. Then, and not before, the old one is told to
// delete it, by an order of its own that is written down in the same moment. So whatever breaks in between, the letter
// is where it was, or in both, and never in neither; and as it is looked for before it is put there, no second one comes
// of trying again. In the same session the server copies it (Email/copy, not onSuccessDestroyOriginal: that would also
// destroy what lies in another mailbox too, or what somebody has moved since); else its bytes come over this computer as they are
#include "mail/jmap_ops.h"
#include <math.h>

typedef enum { ASK, ASKED, LETTER, GO, GONE, NOT } At;
struct Bring {
    At at;
    char *made; // its id here, where that is certain, and what is left is to tell the old account
    char *jid, *account, *err, *json; // json: of the old account, its Message-ID, keywords and receivedAt
    Buf data;
    int asks, bad;
    bool bytes; // the server does not copy this one by itself
    bool alone; // not together with others: one that looks like it is here already, or an answer was lost
};
void jmap_bring_free(Bring *b) {
    if (!b) return;
    free(b->made); free(b->jid); free(b->account); free(b->err); free(b->json);
    buf_free(&b->data);
    free(b);
}
static Bring *of(Acc *a, Rec *r) {
    if (r->come) return r->come;
    char ref[16];
    r->come = xcalloc(1, sizeof *r->come);
    snprintf(ref, sizeof ref, "#%d", r->op->temp);
    if (r->tried) r->come->made = jmap_ref_find(a, ref); // an earlier run had come so far
    return r->come;
}
static void set(char **p, char *s) { free(*p); *p = s; }

// ── Mailboxes that letters are leaving ──────────────────────────
typedef struct { int from, to; u64 key; Strs boxes; char *jid; bool copy, handed; } Leaving;
static Vec(Leaving) leaving;
static pthread_mutex_t leaving_mu = PTHREAD_MUTEX_INITIALIZER; // nothing is taken under it
void jmap_leaving_add(const Acc *to, const Rec *r) {
    Leaving l = {.from = r->op->from, .to = to->id, .key = r->key, .jid = xstrdup(r->op->from_jid), .copy = r->op->copy};
    Arena arena = {0};
    const Json *in = json_get(json_parse(&arena, r->op->json, strlen(r->op->json)), "boxes");
    for (const Json *b = in && in->type == J_ARR ? in->child : NULL; b; b = b->next) if (b->type == J_STR) jmap_strs_add(&l.boxes, b->str);
    arena_free(&arena);
    pthread_mutex_lock(&leaving_mu);
    vec_push(&leaving, l);
    pthread_mutex_unlock(&leaving_mu);
}
void jmap_leaving_end(int to, u64 key) {
    pthread_mutex_lock(&leaving_mu);
    for (int i = leaving.n; i-- > 0;) if (leaving.v[i].to == to && (!key || (leaving.v[i].key == key && !leaving.v[i].handed))) { jmap_strs_free(&leaving.v[i].boxes); free(leaving.v[i].jid); vec_del(&leaving, i); }
    if (!leaving.n) vec_free(&leaving);
    pthread_mutex_unlock(&leaving_mu);
}
void jmap_leaving_named(int to, u64 key, const char *jid) {
    pthread_mutex_lock(&leaving_mu);
    for (int i = 0; i < leaving.n; i++) if (leaving.v[i].to == to && leaving.v[i].key == key) set(&leaving.v[i].jid, xstrdup(jid));
    pthread_mutex_unlock(&leaving_mu);
}
void jmap_leaving_handed(int to, u64 key) {
    pthread_mutex_lock(&leaving_mu);
    for (int i = 0; i < leaving.n; i++) if (leaving.v[i].to == to && leaving.v[i].key == key) leaving.v[i].handed = !leaving.v[i].handed; // the second time: it has been
    pthread_mutex_unlock(&leaving_mu);
}
static bool copied_still(const Op *o) { // another order has yet to make a copy of the same letter: until then it stays where it is
    bool yes = false;
    pthread_mutex_lock(&leaving_mu);
    for (int i = 0; i < leaving.n && !yes; i++) yes = leaving.v[i].from == o->from && leaving.v[i].copy && str_eq(leaving.v[i].jid, o->from_jid);
    pthread_mutex_unlock(&leaving_mu);
    return yes;
}
static bool goes_soon(Acc *a, const char *id) { // this letter is on its way out of here, or to be deleted: it is not one that stays
    bool yes = false;
    Strs refs = {0};
    pthread_mutex_lock(&leaving_mu);
    for (int i = 0; i < leaving.n && !yes; i++) {
        if (leaving.v[i].from != a->id || leaving.v[i].copy) continue;
        if (*leaving.v[i].jid == '#') jmap_strs_add(&refs, leaving.v[i].jid); else yes = str_eq(leaving.v[i].jid, id);
    }
    pthread_mutex_unlock(&leaving_mu);
    for (int i = 0; i < refs.n && !yes; i++) { char *is = jmap_ref_find(a, refs.v[i]); yes = str_eq(is, id); free(is); }
    jmap_strs_free(&refs);
    for (int i = 0; i < a->ops.n && !yes; i++) { const Op *o = a->ops.v[i]->op; for (int k = 0; o->type == OP_DESTROY && k < o->n && !yes; k++) yes = str_eq(o->jids[k], id); }
    pthread_mutex_lock(&a->mu);
    for (int i = 0; i < a->incoming.n && !yes; i++) { const Op *o = a->incoming.v[i]->op; for (int k = 0; o->type == OP_DESTROY && k < o->n && !yes; k++) yes = str_eq(o->jids[k], id); }
    pthread_mutex_unlock(&a->mu);
    return yes;
}
bool jmap_leaving(int from, const char *box) {
    bool yes = false;
    pthread_mutex_lock(&leaving_mu);
    for (int i = 0; i < leaving.n && !yes; i++) yes = leaving.v[i].from == from && (!box || jmap_strs_has(&leaving.v[i].boxes, box));
    pthread_mutex_unlock(&leaving_mu);
    return yes;
}
bool jmap_behind_bring(Acc *a, const Rec *r) {
    const Op *o = r->op;
    if (o->type == OP_BOX_DEL && o->n) {
        for (int i = 0; i < a->ops.n; i++) { // one that comes into it, or one whose old copy has yet to go
            const Op *x = a->ops.v[i]->op;
            if (x->type == OP_BRING && a->ops.v[i]->key < r->key && x->n_add && str_eq(x->add[0], o->jids[0])) return true;
            for (int k = 0; x->type == OP_DESTROY && x->name && k < x->n_remove; k++) if (str_eq(x->remove[k], o->jids[0])) return true;
        }
        return jmap_leaving(a->id, o->jids[0]);
    }
    for (int k = r->done; o->type <= OP_DESTROY && k < o->n; k++) {
        if (*o->jids[k] != '#') continue;
        // It is here, and what is left is to end the order that brought it: nothing waits for that, or a later order, which knows it by its name here, would come first and be undone by this one. Only a deletion waits, for what it takes back
        char *is = o->type == OP_DESTROY ? NULL : jmap_ref_find(a, o->jids[k]);
        free(is);
        if (is) continue;
        const int temp = atoi(o->jids[k] + 1);
        for (int i = 0; i < a->ops.n; i++) if (a->ops.v[i]->op->type == OP_BRING && a->ops.v[i]->op->temp == temp) return true;
    }
    return false;
}

// ── On the side of the old account ──────────────────────────────
static void say(u64 gen, u64 uid, Brought how, const char *why, const char *jid, const char *json, Buf *data) {
    Post *p = jmap_post_new(NULL, jmap_run_brought);
    p->gen = gen, p->uid = uid, p->kind = how;
    if (why) p->a = arena_strndup(&p->arena, why, strlen(why));
    if (jid) p->b = arena_strndup(&p->arena, jid, strlen(jid));
    if (json) p->ids = arena_alloc(&p->arena, sizeof *p->ids), p->ids[p->n++] = arena_strndup(&p->arena, json, strlen(json));
    if (data) p->buf = *data, *data = (Buf){0};
    jmap_post_send(p);
}
void jmap_bring_say(u64 gen, u64 uid, Brought how, const char *why) { say(gen, uid, how, why, NULL, NULL, NULL); }
static const char *mid_of(const Json *e) { const Json *m = json_at(json_get(e, "messageId"), 0); return m && m->type == J_STR && *m->str ? m->str : NULL; }
// Is this the letter that was meant? By its size, and by its name or when it came: neither ever changes (RFC 8621, 4.1.1)
static bool the_one(const Json *e, const Json *meant) {
    const char *is = mid_of(e), *mid = json_str(meant, "mid"), *came = json_str(e, "receivedAt");
    if (json_int(e, "size", -1) != json_int(meant, "size", 0)) return false;
    return (is && mid && str_eq(is, mid)) || (came && time_parse_iso(came) == json_int(meant, "date", 0));
}
static const char PROPS[] = "[\"id\",\"blobId\",\"size\",\"messageId\",\"receivedAt\",\"keywords\"]";
static void sized(Req *q, const char *box, i64 size, int most, const char *props) { // Email/query and Email/get of those that are exactly as long
    int c = jmap_req_open(q, CAP_MAIL, "Email/query");
    jw_key(&q->w, "filter"); jw_obj(&q->w);
    if (box) jw_kstr(&q->w, "inMailbox", box);
    jw_kint(&q->w, "minSize", size); jw_kint(&q->w, "maxSize", size + 1);
    jw_end_obj(&q->w);
    jw_kint(&q->w, "limit", MIN(50, most));
    jmap_req_close(q);
    jmap_req_open(q, CAP_MAIL, "Email/get");
    jmap_req_ref(q, "#ids", c, "Email/query", "/ids");
    jw_key(&q->w, "properties"); jw_raw(&q->w, props);
    jmap_req_close(q);
}
void jmap_bring_read(Acc *a, HttpClient *h, u64 gen, u64 uid, const char *jid, const char *json) {
    Arena arena = {0};
    const Json *meant = json_parse(&arena, json, strlen(json));
    Session *s = jmap_acc_session(a);
    if (!s) { jmap_bring_say(gen, uid, BRING_LATER, tr("There is no connection to the server right now.")); arena_free(&arena); return; }
    char err[ERR_TEXT] = "", *now = NULL, *blob = NULL, *id = NULL;
    i64 size = 0;
    bool none = false;
    for (int pass = 0; pass < 2 && !blob && !*err; pass++) { // by its id; and where that is gone or names another one by now, for a server gives new ones when conversations are joined, by what it is
        Req q;
        jmap_req_start(&q, s);
        if (pass) sized(&q, NULL, json_int(meant, "size", 0), s->max_get, PROPS); else jmap_req_get(&q, CAP_MAIL, "Email", &jid, 1, PROPS);
        const Net n = jmap_req_send(&q, a, h, s->auth);
        const Json *res = n == NET_OK ? jmap_req_result(&q, pass, "Email/get") : NULL, *list = json_get(res, "list"), *it = NULL;
        int hits = 0;
        if (n != NET_OK) memcpy(err, q.err, sizeof err);
        else if (!list || (!pass && !list->child && !jmap_said_gone(res, jid))) snprintf(err, sizeof err, "%s", tr("The server gave no answer to this."));
        for (const Json *e = list ? list->child : NULL; e; e = e->next) if (json_str(e, "id") && json_str(e, "blobId") && the_one(e, meant)) it = e, hits++;
        none = pass && !*err && hits != 1;
        if (hits == 1) {
            JW w = {0};
            jw_obj(&w);
            if (mid_of(it)) jw_kstr(&w, "mid", mid_of(it));
            jw_kstr(&w, "receivedAt", json_str(it, "receivedAt"));
            Buf words = {0};
            if (json_get(it, "keywords")) json_write(json_get(it, "keywords"), &words); else buf_str(&words, "{}");
            jw_key(&w, "keywords"); jw_raw(&w, words.p);
            jw_end_obj(&w);
            buf_free(&words);
            now = w.b.p, blob = xstrdup(json_str(it, "blobId")), id = xstrdup(json_str(it, "id")), size = json_int(it, "size", 0);
        }
        jmap_req_free(&q);
    }
    Buf data = {0};
    if (none) say(gen, uid, BRING_GONE, tr("This letter is no longer on the server."), NULL, NULL, NULL);
    else if (!blob || !jmap_download(a, h, blob, "message.eml", "message/rfc822", &data, err)) say(gen, uid, BRING_LATER, err, NULL, NULL, NULL);
    else if ((i64)data.n != size) say(gen, uid, BRING_LATER, tr("The server gave only a part of this letter."), NULL, NULL, NULL); // never half a letter in place of a whole one
    else say(gen, uid, BRING_LETTER, NULL, id, now, &data);
    buf_free(&data);
    free(now); free(blob); free(id);
    arena_free(&arena);
    jmap_session_drop(s);
}

// ── On the side of the new one: the worker ──────────────────────
void jmap_bring_told(Acc *a, Rec *r, Arrived *x) {
    enum { GIVE_UP = 8 }; // some ten minutes of a server that is there and does not give this one
    Bring *b = of(a, r);
    const i64 t = time(NULL);
    if (b->at > ASKED) return;
    if (x->how == BRING_LIVE) { if (b->at == ASK) r->again = 0; return; }
    b->at = ASK;
    if (x->err) set(&b->err, xstrdup(x->err));
    if (x->jid) { // it may have another id by now, or was only on its way itself
        if (!str_eq(x->jid, r->op->from_jid)) set(&r->op->from_jid, xstrdup(x->jid)), jmap_leaving_named(a->id, r->key, x->jid), jmap_rec_save(a, r);
        set(&b->jid, xstrdup(x->jid));
    }
    switch ((Brought)x->how) {
    case BRING_LETTER: b->at = LETTER, r->again = 0; buf_free(&b->data); b->data = x->data, x->data = (Buf){0}; set(&b->json, xstrdup(x->json ? x->json : "{}")); break;
    case BRING_GO: b->at = GO, r->again = 0; set(&b->account, xstrdup(x->account)); break;
    case BRING_WAIT: r->again = t + MIN(1 + b->asks / 8, 10); break;
    case BRING_LATER:
        log_msg("bring: %s", x->err ? x->err : "");
        r->again = t + MIN(5 << MIN(b->bad, 6), 300);
        if (++b->bad >= GIVE_UP) b->at = NOT, r->again = 0;
        break;
    case BRING_GONE: b->at = GONE, r->again = 0; break;
    default: b->at = NOT, r->again = 0;
    }
}
static i64 size_of(const Rec *r) { const char *s = strstr(r->op->json, "\"size\":"); return s ? strtoll(s + 7, NULL, 10) : 0; }
static bool room(const Acc *a, i64 size) { // for one more, in memory
    enum { MOST = 8 };
    int n = 0;
    i64 all = 0;
    for (int i = 0; i < a->ops.n; i++) { const Rec *r = a->ops.v[i]; if (r->op->type == OP_BRING && r->come && r->come->at != ASK) n++, all += size_of(r); }
    return !n || (n < MOST && all + size <= 40 << 20);
}
static void ask(Acc *a, Rec *r) {
    Bring *b = of(a, r);
    Post *p = jmap_post_new(a, jmap_run_bring);
    p->uid = r->uid, p->num = r->op->from, p->flag = b->bytes;
    p->a = arena_strndup(&p->arena, r->op->from_jid, strlen(r->op->from_jid));
    p->b = arena_strndup(&p->arena, r->from_whose, strlen(r->from_whose));
    p->ids = arena_alloc(&p->arena, sizeof *p->ids);
    p->ids[p->n++] = arena_strndup(&p->arena, r->op->json, strlen(r->op->json));
    jmap_post_send(p);
    b->at = ASKED;
    r->again = time(NULL) + MIN(120 * (1 + b->asks), 600); // or it is asked again
    b->asks++;
}
// One that was called off may have got through, and is looked for by what it is. Another order for the same letter waits for that: else what this one brings would be taken for the other, and deleted
static bool held_back(const Acc *a, const Rec *r) {
    for (int i = 0; i < a->ops.n && a->ops.v[i] != r; i++) if (a->ops.v[i]->op->type == OP_BRING && a->ops.v[i]->op->back && size_of(a->ops.v[i]) == size_of(r)) return !r->op->back;
    return false;
}
static bool called_off(const Acc *a) { for (int i = 0; i < a->ops.n; i++) if (a->ops.v[i]->op->type == OP_BRING && a->ops.v[i]->op->back) return true; return false; }
static bool idle(const Rec *r) { return !r->come || r->come->at == ASK; }
static bool ready(const Rec *r) { return r->come && (r->come->made || r->come->at > ASKED); } // also one that was called off: what is deleted then has to be this very letter, byte for byte. Two letters may have one Message-ID and one size
double jmap_bring_next(const Acc *a) {
    double next = INFINITY;
    const bool any = called_off(a);
    int asked = 0; // whether there is room is one question, not one for each
    for (int i = 0; i < a->ops.n; i++) {
        const Rec *r = a->ops.v[i];
        if (r->op->type != OP_BRING) continue;
        if (any && held_back(a, r)) continue;
        if (!ready(r) && idle(r)) { if (!asked) asked = room(a, size_of(r)) ? 1 : -1; if (asked < 0) continue; }
        next = MIN(next, now_s() + (double)MAX(r->again - time(NULL), 0));
    }
    return next;
}
static Net later(Rec *r, Net n, const char *why) { // the server says no, and that may pass: this one waits, and nothing else does
    enum { TRIES = 8 };
    if (n != NET_REFUSED) return n;
    log_msg("bring: %s", why);
    r->again = time(NULL) + MIN(2 << MIN(r->tries, 6), 120);
    return ++r->tries < TRIES ? NET_OK : NET_REFUSED;
}
static void failed(Acc *a, Rec *r, const char *why) { char text[ERR_TEXT]; snprintf(text, sizeof text, "%s", why); jmap_rec_failed(a, r, text); a->want |= 1u << T_BOX; } // why may lie in r
// Which of the letters here is this very one? In box, NULL: anywhere. With its bytes they are compared; else its name and its size have to do. others: those that only look like it
static Net look(Acc *a, const char *box, const char *mid, i64 size, const Buf *data, const Strs *no, char **id, Strs *others, char why[ERR_TEXT]) {
    Req q;
    jmap_req_start(&q, a->ses);
    sized(&q, box, size, a->ses->max_get, "[\"id\",\"messageId\",\"size\",\"blobId\"]");
    Net n = jmap_call(a, &q);
    if (n != NET_OK) memcpy(why, q.err, ERR_TEXT);
    const Json *list = json_get(jmap_req_result(&q, 1, "Email/get"), "list");
    if (n == NET_OK && !list) n = NET_REFUSED, snprintf(why, ERR_TEXT, "%s", tr("The server gave no answer to this."));
    for (const Json *e = n == NET_OK && list ? list->child : NULL; e && !*id && n == NET_OK; e = e->next) {
        const char *is = json_str(e, "id"), *name = mid_of(e), *blob = json_str(e, "blobId");
        if (!is || json_int(e, "size", 0) != size || (name && mid && !str_eq(name, mid)) || (!data && (!name || !mid)) || (no && jmap_strs_has(no, is))) continue;
        if (goes_soon(a, is)) { if (others) jmap_strs_add(others, is); continue; } // should it stay after all, it is not the one that is made now
        Buf file = {0};
        if (!data) *id = xstrdup(is);
        else if (!blob || !jmap_download(a, a->http, blob, "message.eml", "message/rfc822", &file, why)) n = NET_REFUSED; // not knowing is not "it is another one"
        else if (file.n == data->n && (!file.n || !memcmp(file.p, data->p, file.n))) *id = xstrdup(is);
        else if (others) jmap_strs_add(others, is);
        buf_free(&file);
    }
    jmap_req_free(&q);
    return n;
}
static void new_one(JW *w, const Rec *r, const char *box, const Json *there) { // where it is to lie, and with what the old one had
    Arena arena = {0};
    const Json *how = json_parse(&arena, r->op->json, strlen(r->op->json)), *on = json_get(how, "on"), *off = json_get(how, "off"), *words = json_get(there, "keywords");
    jw_key(w, "mailboxIds"); jw_obj(w); jw_kbool(w, box, true); jw_end_obj(w);
    jw_key(w, "keywords"); jw_obj(w);
    for (const Json *k = words && words->type == J_OBJ ? words->child : NULL; k; k = k->next) {
        bool goes = json_bool(words, k->key, false) && !str_starts(k->key, PART_KEYWORD) && !str_istarts(k->key, "$has"); // the last: a server's own marks
        for (const Json *x = off ? off->child : NULL; x; x = x->next) goes &= !str_ieq(x->str, k->key);
        for (const Json *x = on ? on->child : NULL; x; x = x->next) goes &= !str_ieq(x->str, k->key);
        if (goes) jw_kbool(w, k->key, true);
    }
    for (const Json *x = on ? on->child : NULL; x; x = x->next) if (x->type == J_STR) jw_kbool(w, x->str, true);
    jw_end_obj(w);
    if (json_str(there, "receivedAt")) jw_kstr(w, "receivedAt", json_str(there, "receivedAt"));
    arena_free(&arena);
}
static Net put_beside(Acc *a, const char *id, const char *box, char why[ERR_TEXT]) { // it lies here in another mailbox, and the server wants no second one
    Req q;
    char path[600];
    jmap_req_start(&q, a->ses);
    int c = jmap_req_open(&q, CAP_MAIL, "Email/set");
    snprintf(path, sizeof path, "mailboxIds/%.500s", box);
    jw_key(&q.w, "update"); jw_obj(&q.w); jw_key(&q.w, id); jw_obj(&q.w); jw_kbool(&q.w, path, true); jw_end_obj(&q.w); jw_end_obj(&q.w);
    jmap_req_close(&q);
    Net n = jmap_call(a, &q);
    const Json *res = jmap_req_result(&q, c, "Email/set"), *bad = json_path(json_get(res, "notUpdated"), id);
    if (n != NET_OK) memcpy(why, q.err, ERR_TEXT);
    else if (!res || bad) n = NET_REFUSED, jmap_set_error_text(bad, why);
    jmap_req_free(&q);
    return n;
}
typedef struct { Rec *r; char *id; bool theirs; } Came; // theirs: it had been here before
// The server has said that they are here. That is asked once more, for on this the old ones go; and those that are not wait for their next try
static Net are_here(Acc *a, Came *v, int n, const char *box) {
    const char *ids[64];
    char why[ERR_TEXT] = "";
    int k = 0;
    for (int i = 0; i < n; i++) if (v[i].id) ids[k++] = v[i].id;
    if (!k) return NET_OK;
    Req q;
    jmap_req_start(&q, a->ses);
    int c = jmap_req_get(&q, CAP_MAIL, "Email", ids, k, "[\"id\",\"mailboxIds\",\"size\"]");
    Net r = jmap_call(a, &q);
    const Json *list = json_get(jmap_req_result(&q, c, "Email/get"), "list");
    for (int i = 0; i < n && r == NET_OK; i++) {
        bool is = false;
        for (const Json *e = v[i].id && list ? list->child : NULL; e; e = e->next) is |= str_eq(json_str(e, "id"), v[i].id) && (!box || json_bool(json_get(e, "mailboxIds"), box, false));
        if (is || !v[i].id) continue;
        snprintf(why, sizeof why, "%s", tr("The server gave no answer to this."));
        if (later(v[i].r, NET_REFUSED, why) == NET_REFUSED) failed(a, v[i].r, why);
        free(v[i].id);
        v[i].id = NULL;
    }
    jmap_req_free(&q);
    return r;
}
// The old one may go now. Its order and the end of this one are one record, so no crash can lose either
static void old_goes(Acc *a, Rec *r) {
    Op *o = r->op, *del = op_new(OP_DESTROY, o->from);
    char key[60], mine[60];
    Arena arena = {0};
    const Json *in = json_get(json_parse(&arena, o->json, strlen(o->json)), "boxes");
    del->name = xstrdup("moved");
    op_word(del, &del->jids, &del->n, o->from_jid);
    for (const Json *b = in ? in->child : NULL; b; b = b->next) if (b->type == J_STR) op_word(del, &del->remove, &del->n_remove, b->str);
    arena_free(&arena);
    Rec d = {.op = del, .own = true, .made = time(NULL), .key = jmap_key_now()};
    memcpy(d.whose, r->from_whose, sizeof d.whose);
    Buf b = {0};
    jmap_rec_write(&d, &b);
    snprintf(key, sizeof key, "op/%d/%llu", o->from, (unsigned long long)d.key);
    snprintf(mine, sizeof mine, "op/%d/%llu", a->id, (unsigned long long)r->key);
    pthread_mutex_lock(&a->mu);
    bool back = !del->n_remove; // or has it been called off just now?
    for (int i = 0; i < a->incoming.n; i++) { const Op *x = a->incoming.v[i]->op; back |= x->type == OP_DESTROY && x->back && x->temp == o->temp; }
    if (!back) {
        jmap_db_together(jmap_ops_db(), true);
        jmap_db_put(jmap_ops_db(), key, b.p, b.n);
        jmap_db_del(jmap_ops_db(), mine);
        jmap_db_together(jmap_ops_db(), false);
        jmap_leaving_handed(a->id, r->key);
        vec_push(&a->moved, ((Moved){o->temp, o->from, d.key, xstrdup(b.p), r->key}));
    }
    pthread_mutex_unlock(&a->mu);
    if (!back) jmap_post_send(jmap_post_new(a, jmap_run_moved));
    buf_free(&b);
    op_free(del);
}
static Net ends(Acc *a, const Strs *ids);
static Net arrived(Acc *a, Came *v, int n, const char *box) { // takes the ids
    Strs ids = {0};
    Net r = are_here(a, v, n, box);
    for (int i = 0; i < n; i++) {
        if (r == NET_OK && v[i].id) {
            if (v[i].theirs) jmap_ref_theirs(a, v[i].r->op->temp, v[i].id);
            jmap_post_made(a, v[i].theirs ? "LetterThere" : "Letter", v[i].r->op->temp, v[i].id);
            set(&of(a, v[i].r)->made, xstrdup(v[i].id)); // from here on the person's orders for it are carried out: it may lie elsewhere the next time, or have been deleted, and is not looked for again
            jmap_strs_add(&ids, v[i].id);
        }
        free(v[i].id);
    }
    jmap_db_commit(jmap_ops_db(), false); // which one is which, before it stands in our own store: else a run that ends in between would have left two of it to the next one
    if (ids.n) r = ends(a, &ids);
    jmap_strs_free(&ids);
    return r;
}
static Net ends(Acc *a, const Strs *ids) { // these are here for certain
    const Net n = jmap_sync_fetch_full(a, (const char *const *)ids->v, ids->n, false); // in our own store before the order is forgotten: without a line it would be shown nowhere after the next start
    Post *none = NULL; // it has been here, and somebody, or an order of our own, has taken it away since: it is not shown for ever as what it was on its way
    for (int i = 0; i < ids->n && n == NET_OK; i++) {
        if (jmap_set_has(&a->known[T_EMAIL], ids->v[i])) continue;
        if (!none) none = jmap_post_new(a, jmap_run_gone), none->kind = T_EMAIL, none->ids = arena_alloc(&none->arena, (size_t)ids->n * sizeof *none->ids);
        none->ids[none->n++] = arena_strndup(&none->arena, ids->v[i], strlen(ids->v[i]));
    }
    if (none) jmap_post_send(none);
    for (int i = 0; i < a->ops.n && n == NET_OK; i++) {
        Rec *r = a->ops.v[i];
        if (r->op->type != OP_BRING || !r->come || !r->come->made || !jmap_strs_has(ids, r->come->made)) continue;
        if (!r->op->copy && !r->op->back && r->come->at != GONE) {
            if (copied_still(r->op)) { r->again = time(NULL) + 2; continue; }
            old_goes(a, r);
        }
        jmap_rec_done(a, r);
        i--;
        a->want |= 1u << T_BOX;
    }
    return n;
}
extern atomic_int jmap_pause; // jmap_send.c
static bool unsettled(Rec *r) { // it was asked for, no answer came, and it is not here: the server may still be at it. A second one now would be a second letter
    const int most = 2 * jmap_settle; // twice as long as for a letter that is sent: nobody waits for this one
    const i64 left = r->tried ? r->tried_at + most - time(NULL) : 0;
    if (left <= 0 || left > most) return false;
    r->again = time(NULL) + MIN(left, 3);
    return true;
}
static void begins(Acc *a, Rec *r) { r->tried = true; r->tried_at = time(NULL); jmap_rec_save(a, r); }
static void begun(void) { if (!jmap_db_commit(jmap_ops_db(), true)) log_msg("bring: the order is not on the disk for certain"); } // before it is on the wire: a power cut that took the order would leave the letter in both for good, and nobody here would know why
static void lost(Acc *a, Rec *r, bool not_done) { if (not_done) r->tried = false; r->tried_at = time(NULL); jmap_rec_save(a, r); }
static bool says_no(const Json *res, const Json *bad, const char *error) { return res ? bad != NULL : error && !jmap_is_passing(error); } // else nobody knows whether it was done
static Net upload(Acc *a, Rec *r, char **blob, char why[ERR_TEXT]) { // NET_OK without a blob: all of them wait
    Net n = jmap_upload_bytes(a, a->http, r->come->data.p, r->come->data.n, "message/rfc822", NULL, NULL, blob, why);
    const bool full = n != NET_OK && (jmap_over_quota || str_ifind(why, "upload quota")); // there were too many of late: Stalwart takes 1000 and 50 MB in an hour
    if (n == NET_OK || full) atomic_store(&a->bring_slow, full);
    for (int i = 0; full && i < a->ops.n; i++) if (a->ops.v[i]->op->type == OP_BRING) a->ops.v[i]->again = MAX(a->ops.v[i]->again, time(NULL) + jmap_pause * 5);
    if (n != NET_OK && n != NET_REFUSED) memcpy(a->err, why, sizeof a->err);
    return full ? NET_OK : n;
}
static Net import(Acc *a, Rec *r, const char *box, Came *c, char why[ERR_TEXT]) { // NET_REFUSED: for good
    Bring *b = r->come;
    char *blob = NULL;
    Net n = upload(a, r, &blob, why);
    if (n != NET_OK || !blob) return n;
    Arena arena = {0};
    Req q;
    jmap_req_start(&q, a->ses);
    int at = jmap_req_open(&q, CAP_MAIL, "Email/import");
    jw_key(&q.w, "emails"); jw_obj(&q.w); jw_key(&q.w, "m"); jw_obj(&q.w);
    jw_kstr(&q.w, "blobId", blob);
    new_one(&q.w, r, box, json_parse(&arena, b->json, strlen(b->json)));
    jw_end_obj(&q.w); jw_end_obj(&q.w);
    jmap_req_close(&q);
    free(blob);
    begins(a, r);
    begun();
    n = jmap_call(a, &q);
    if (n != NET_OK) lost(a, r, q.not_done), memcpy(why, q.err, ERR_TEXT);
    else {
        const Json *res = jmap_req_result(&q, at, "Email/import"), *bad = json_path(res, "notCreated/m");
        const char *id = json_str(json_path(res, "created/m"), "id"), *type = res ? json_str(bad, "type") : jmap_req_error(&q, at), *has = json_str(bad, "existingId");
        if (id) c->id = xstrdup(id);
        else {
            lost(a, r, says_no(res, bad, type));
            jmap_set_error_text(bad, why);
            if (!res && jmap_req_error_text(&q, at)) snprintf(why, ERR_TEXT, tr("The server refused this: %.200s"), CLIP(jmap_req_error_text(&q, at), 200));
            if (str_eq(type, "alreadyExists") && has && (n = put_beside(a, has, box, why)) == NET_OK) c->id = xstrdup(has), c->theirs = true;
            else if (n == NET_OK && a->parent && str_eq(type, "blobNotFound") && !atomic_load(&a->upload_own)) atomic_store(&a->upload_own, true); // once more, by way of our own account
            else if (n == NET_OK) n = !type || jmap_is_passing(type) || str_eq(type, "blobNotFound") || str_ifind(json_str(bad, "description"), "try again") ? later(r, NET_REFUSED, why) : NET_REFUSED;
        }
    }
    jmap_req_free(&q);
    arena_free(&arena);
    return n;
}
static Net bring(Acc *a, Rec *r) { // one whose bytes are here; or it is gone where it was; or it was called off
    Bring *b = of(a, r);
    Arena arena = {0};
    char why[ERR_TEXT] = "", *box = NULL;
    const Json *meant = json_parse(&arena, r->op->json, strlen(r->op->json)), *there = b->json ? json_parse(&arena, b->json, strlen(b->json)) : NULL;
    const i64 size = json_int(meant, "size", 0);
    Came c = {.r = r};
    Net n = NET_OK;
    jmap_refs_in(a, r);
    if (r->op->back || b->at == GONE) { // the first: an earlier try may have got through. The second: this order was carried out before, and a power cut has brought it back
        n = !r->op->back ? look(a, NULL, json_str(meant, "mid"), size, NULL, NULL, &c.id, NULL, why) : r->tried && b->at == LETTER ? look(a, NULL, json_str(meant, "mid"), size, &b->data, &r->before, &c.id, NULL, why) : NET_OK;
        if (n == NET_REFUSED) n = later(r, n, why);
        else if (n == NET_OK && c.id) n = arrived(a, &(Came){r, c.id, !r->op->back}, 1, NULL);
        else if (n == NET_OK && r->op->back) { if (b->at != LETTER || !unsettled(r)) n = NET_REFUSED; }
        else if (n == NET_OK) n = NET_REFUSED, snprintf(why, sizeof why, "%s", b->err ? b->err : tr("This letter is no longer on the server."));
        arena_free(&arena);
        if (n == NET_REFUSED && r->op->back) { // it never came to be, and the person knows
            char ref[16];
            snprintf(ref, sizeof ref, "#%d", r->op->temp);
            jmap_set_add(&a->nothing, ref);
            jmap_rec_done(a, r);
            return NET_OK;
        }
        if (n == NET_REFUSED) failed(a, r, why), n = NET_OK;
        return n;
    }
    if (b->at == NOT) { arena_free(&arena); failed(a, r, b->err ? b->err : tr("The server refused this.")); return NET_OK; }
    n = jmap_box_resolve(a, r->op->n_add ? r->op->add[0] : "#inbox", &box, why);
    if (n == NET_OK) {
        Strs like = {0};
        n = look(a, box, json_str(there, "mid"), (i64)b->data.n, &b->data, r->tried ? &r->before : NULL, &c.id, &like, why);
        c.theirs = !r->tried;
        if (n == NET_REFUSED) n = later(r, n, why);
        else if (n == NET_OK && !c.id && !unsettled(r)) {
            if (!r->tried) jmap_strs_free(&r->before);
            for (int i = 0; i < like.n; i++) jmap_strs_add(&r->before, like.v[i]);
            c.theirs = false;
            n = import(a, r, box, &c, why);
        }
        jmap_strs_free(&like);
        if (n == NET_OK && c.id) n = arrived(a, &c, 1, box);
    }
    if (n == NET_REFUSED) failed(a, r, why), n = NET_OK;
    free(box);
    arena_free(&arena);
    return n;
}

// ── Several at once ─────────────────────────────────────────────
static void with_bytes(Rec *r) { Bring *b = r->come; b->at = ASK, b->bytes = true, r->again = 0; }
static int open_as(Req *q, const char *account, const char *method) {
    q->caps |= 1u << CAP_MAIL;
    jw_arr(&q->w); jw_str(&q->w, method); jw_obj(&q->w);
    jw_kstr(&q->w, "accountId", account);
    return q->n++;
}
static bool among(const Acc *a, const Rec *r) { for (int i = 0; i < a->ops.n; i++) if (a->ops.v[i] == r) return true; return false; } // it is not over
static void by_itself(Rec *r) { if (r->come->at == LETTER) r->come->alone = true; else with_bytes(r); }
static Net bring_some(Acc *a, Rec *const *v, int n) { // all into one mailbox; either their bytes are here, or they lie in one account of this session and the server copies them
    Arena arena = {0};
    char why[ERR_TEXT] = "", *box = NULL, *blob[64] = {0};
    const char *const from = v[0]->come->account;
    const bool bytes = v[0]->come->at == LETTER;
    for (int i = 0; i < n; i++) jmap_refs_in(a, v[i]);
    Net r = jmap_box_resolve(a, v[0]->op->n_add ? v[0]->op->add[0] : "#inbox", &box, why);
    if (r == NET_REFUSED) for (int i = 0; i < n; i++) failed(a, v[i], why);
    if (r != NET_OK) { free(box); return r == NET_REFUSED ? NET_OK : r; }
    Req g, q;
    int c = 0;
    jmap_req_start(&g, a->ses);
    if (!bytes) {
        c = open_as(&g, from, "Email/get");
        jw_key(&g.w, "ids"); jw_arr(&g.w);
        for (int i = 0; i < n; i++) jw_str(&g.w, v[i]->come->jid);
        jw_end_arr(&g.w);
        jw_key(&g.w, "properties"); jw_raw(&g.w, PROPS);
        jmap_req_close(&g);
    }
    for (int i = 0; i < n; i++) sized(&g, box, size_of(v[i]), a->ses->max_get, "[\"id\",\"messageId\",\"size\"]");
    r = jmap_call(a, &g);
    const Json *there = bytes ? NULL : json_get(jmap_req_result(&g, c, "Email/get"), "list");
    const Json *src[64] = {0};
    bool any = false;
    for (int i = 0; i < n && r == NET_OK; i++) {
        const Json *like = json_get(jmap_req_result(&g, 1 + !bytes + 2 * i, "Email/get"), "list"), *meant = json_parse(&arena, v[i]->op->json, strlen(v[i]->op->json));
        for (const Json *e = there ? there->child : NULL; e && !src[i]; e = e->next) if (str_eq(json_str(e, "id"), v[i]->come->jid) && the_one(e, meant)) src[i] = e;
        if (bytes) src[i] = json_parse(&arena, v[i]->come->json, strlen(v[i]->come->json));
        if (!like || (!bytes && src[i] && !json_str(src[i], "blobId"))) src[i] = NULL; // nobody knows whether it is here
        const char *mid = !src[i] ? NULL : bytes ? json_str(src[i], "mid") : mid_of(src[i]);
        for (const Json *e = like ? like->child : NULL; e && src[i]; e = e->next)
            if (json_int(e, "size", 0) == json_int(meant, "size", 0) && (!mid_of(e) || !mid || str_eq(mid_of(e), mid))) src[i] = NULL; // one that looks like it: only the bytes tell
        if (src[i] && bytes && (r = upload(a, v[i], &blob[i], why)) == NET_REFUSED) r = NET_OK, src[i] = NULL, failed(a, v[i], why);
        else if (r != NET_OK || (src[i] && bytes && !blob[i])) { src[i] = NULL; break; } // no line, or the server wants a pause: those that are up go on
        else if (!src[i]) by_itself(v[i]);
        any |= src[i] != NULL;
    }
    Came all[64] = {0};
    if (r == NET_OK && any) {
        // Where the server does not copy, it may still put the file of the one into the other: it has it already. Stalwart 0.15.5 finds no letter when one of the two accounts is a shared one
        const bool file = bytes || a->no_copy;
        const char *const method = file ? "Email/import" : "Email/copy";
        jmap_req_start(&q, a->ses);
        c = jmap_req_open(&q, CAP_MAIL, method);
        if (!file) jw_kstr(&q.w, "fromAccountId", from);
        jw_key(&q.w, file ? "emails" : "create"); jw_obj(&q.w);
        for (int i = 0; i < n; i++) if (src[i]) {
            char name[12];
            snprintf(name, sizeof name, "m%d", i);
            jw_key(&q.w, name); jw_obj(&q.w);
            if (file) jw_kstr(&q.w, "blobId", bytes ? blob[i] : json_str(src[i], "blobId")); else jw_kstr(&q.w, "id", v[i]->come->jid);
            new_one(&q.w, v[i], box, src[i]);
            jw_end_obj(&q.w);
            begins(a, v[i]);
        }
        jw_end_obj(&q.w);
        jmap_req_close(&q);
        begun();
        r = jmap_call(a, &q);
        const Json *res = jmap_req_result(&q, c, method);
        for (int i = 0; i < n; i++) if (src[i]) {
            char name[12];
            snprintf(name, sizeof name, "m%d", i);
            if (r != NET_OK) { lost(a, v[i], q.not_done); continue; }
            const Json *bad = json_get(json_get(res, "notCreated"), name);
            const char *id = json_str(json_get(json_get(res, "created"), name), "id"), *type = json_str(bad, "type"), *has = json_str(bad, "existingId");
            all[i].r = v[i];
            if (id) { all[i].id = xstrdup(id); continue; }
            const char *error = res ? NULL : jmap_req_error(&q, c);
            lost(a, v[i], says_no(res, bad, error));
            if (!says_no(res, bad, error)) { if (later(v[i], NET_REFUSED, method) == NET_REFUSED) failed(a, v[i], tr("The server gave no answer to this.")); continue; }
            if (str_eq(type, "alreadyExists") && has) { if ((r = put_beside(a, has, box, why)) == NET_OK) { all[i].id = xstrdup(has), all[i].theirs = true; continue; } if (r != NET_REFUSED) break; r = NET_OK; }
            if (!type || str_eq(type, "notFound") || str_eq(type, "alreadyExists") || str_eq(type, "blobNotFound") || str_eq(type, "invalidProperties")) { if (file) by_itself(v[i]); else a->no_copy = true; continue; } // also where the server knows no Email/copy, or not between these two
            jmap_set_error_text(bad, why);
            if (!(jmap_is_passing(type) || str_ifind(json_str(bad, "description"), "try again")) || later(v[i], NET_REFUSED, why) == NET_REFUSED) failed(a, v[i], why);
        }
        jmap_req_free(&q);
    }
    for (int i = 0; r != NET_OK && i < n; i++) free(all[i].id);
    if (r == NET_OK) r = arrived(a, all, n, box);
    for (int i = 0; i < n; i++) free(blob[i]);
    jmap_req_free(&g);
    free(box);
    arena_free(&arena);
    if (r == NET_REFUSED) { for (int i = 0; i < n; i++) if (among(a, v[i])) by_itself(v[i]); r = NET_OK; }
    return r;
}

// ── A few seconds of it ─────────────────────────────────────────
Net jmap_bring_run(Acc *a) {
    enum { FOR = 2, TOGETHER = 16 };
    const double until = now_s() + FOR;
    const int most = CLAMP((a->ses->max_calls - 1) / 2, 1, TOGETHER);
    Net n = NET_OK;
    for (bool on = true; on && n == NET_OK && !atomic_load(&a->stop);) {
        const i64 t = time(NULL);
        const bool any = called_off(a);
        Rec *one = NULL, *go[TOGETHER];
        int k = 0;
        for (int i = 0; i < a->ops.n; i++) {
            Rec *r = a->ops.v[i];
            if (r->op->type != OP_BRING || r->again > t || (any && held_back(a, r))) continue;
            of(a, r);
            if (!ready(r) && r->come->at == ASKED) r->come->at = ASK; // no answer came
            r->come->bytes |= r->op->back;
            if (!ready(r)) { if (room(a, size_of(r))) ask(a, r); continue; }
            if (r->come->made) { one = r; break; }
            if (r->come->at == GO && (r->tried || r->op->back)) { with_bytes(r); continue; } // the last answer was lost
            const Bring *b = r->come;
            if (r->op->back || b->at > GO || (b->at == LETTER && (b->alone || r->tried))) { if (!one) one = r; }
            else if (k < most && (!k || (b->at == go[0]->come->at && (b->at == LETTER || str_eq(b->account, go[0]->come->account)) && str_eq(r->op->add[0], go[0]->op->add[0])))) go[k++] = r;
        }
        on = one || k;
        if (one && one->come->made) { Strs ids = {0}; jmap_post_made(a, "Letter", one->op->temp, one->come->made); jmap_strs_add(&ids, one->come->made); n = ends(a, &ids); jmap_strs_free(&ids); }
        else if (one) n = bring(a, one);
        else if (k) n = bring_some(a, go, k);
        jmap_db_commit(a->store, false);
        pthread_mutex_lock(&a->mu);
        on &= !a->incoming.n && now_s() < until; // what the person does meanwhile comes first
        pthread_mutex_unlock(&a->mu);
    }
    return n;
}
