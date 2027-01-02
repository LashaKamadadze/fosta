// Letters: drafts, sending, taking back, and those the server holds until later.
// Nothing here may ever send a letter twice: before one leaves, "tried" is on
// the disk, and after a broken connection the server is asked what it has.
#include "mail/draft_json.h"
#include "mail/jmap_ops.h"
#include "mail/parts.h"
#include "pim/mime_code.h"
#include "pim/pim.h"
#include <math.h>
#include <sys/stat.h>
#include <unistd.h>

bool pgp_autocrypt_header(const char *from, Buf *value) __attribute__((weak)); // pim/pgp_auto.c

static const char *text_or(const char *s, const char *other) { return s && *s ? s : other; }
static void id_list(JW *w, const char *key, const char *ids) { // "<a@x> <b@x>" → ["a@x","b@x"]
    if (!ids || !*ids) return;
    jw_key(w, key);
    jw_arr(w);
    int n = 0;
    for (const char *s = ids; *s;) {
        s += strspn(s, "<> \t\r\n,");
        size_t k = strcspn(s, "<> \t\r\n,");
        if (k && n++ < 100) jw_strn(w, s, (int)k);
        s += k;
    }
    jw_end_arr(w);
}

// ── Who writes ──────────────────────────────────────────────────
// Whom the person has chosen, by id, and by address where the server has given him another id. Nobody else takes his place: the letter would show an address
// that was to stay hidden (653)
static bool sender_chosen(const Draft *d) { return (d->identity && *d->identity) || (d->from && *d->from); }
static const Json *speaks_as(Arena *arena, const Json *who, const char *addr) { // one for a whole domain, "*@x.ge", is written out as this address of it (RFC 8621, 6)
    if (!who || !jmap_for_domain(json_str(who, "email"), addr)) return who;
    Json *o = arena_alloc(arena, sizeof *o), **tail = &o->child;
    *o = *who;
    for (const Json *x = who->child; x; x = x->next, tail = &(*tail)->next) {
        *tail = arena_alloc(arena, sizeof **tail);
        **tail = *x;
        if (str_eq(x->key, "email")) (*tail)->str = arena_strndup(arena, addr, strlen(addr)), (*tail)->len = (int)strlen(addr);
    }
    *tail = NULL;
    return o;
}
static const Json *identity_get(Acc *a, Arena *arena, const Draft *d) { // the chosen one, or NULL; where nobody was chosen the one with the account's address, or any
    const Json *any = NULL, *own = NULL, *that = NULL, *wide = NULL; // wide: for the whole domain
    const char *want = d->identity, *from = d->from && *d->from ? d->from : NULL;
    const Set *k = &a->known[T_IDENTITY];
    if (want && *want && *want != '#' && jmap_set_has(k, want)) that = jmap_stored(a, arena, T_IDENTITY, want);
    const char *addr = from ? from : a->email;
    if (from ? that && (str_ieq(json_str(that, "email"), from) || jmap_for_domain(json_str(that, "email"), from)) : sender_chosen(d)) return speaks_as(arena, that, addr);
    for (u32 i = 0; i < k->cap && !own; i++) {
        const Json *j = jmap_set_at(k, i) ? jmap_stored(a, arena, T_IDENTITY, jmap_set_at(k, i)) : NULL;
        if (!j) continue;
        if (!any) any = j;
        if (str_ieq(json_str(j, "email"), addr)) own = j;
        if (!wide && jmap_for_domain(json_str(j, "email"), addr)) wide = j;
    }
    if (own || wide) return own ? own : speaks_as(arena, wide, addr);
    return from ? NULL : any;
}
static Net identity_need(Acc *a, Arena *arena, Rec *r, const Json **out, char why[ERR_TEXT]) {
    const Draft *d = r->op->draft;
    r->full = false;
    if (a->ses->apart && r->op->type == OP_SEND) { snprintf(why, ERR_TEXT, "%s", tr("This server sends letters from another account than the one that has your mail, so Fosta cannot send with it.")); return NET_REFUSED; }
    if ((*out = identity_get(a, arena, d))) return NET_OK;
    if (!a->ses->account[CAP_SUBMIT]) { snprintf(why, ERR_TEXT, "%s", tr("This server only lets you read mail, not send it.")); return NET_REFUSED; }
    // None is there: some servers wait for the first program to make one. Or the chosen one is not: he may have come a moment ago
    Order q; // or only a question
    const bool none = !a->known[T_IDENTITY].n;
    jmap_req_start(&q, a->ses);
    int c = -1, g;
    if (none) {
        c = jmap_order_open(&q, CAP_SUBMIT, "Identity/set");
        jw_key(&q.w, "create"); jw_obj(&q.w); jw_key(&q.w, "i"); jw_obj(&q.w);
        jw_kstr(&q.w, "name", ""); jw_kstr(&q.w, "email", a->email);
        jw_end_obj(&q.w); jw_end_obj(&q.w);
        jmap_req_close(&q);
    }
    g = jmap_req_get(&q, CAP_SUBMIT, "Identity", NULL, 0, NULL);
    Net n = none ? jmap_order(a, &q) : jmap_call(a, ASKS(&q));
    const Json *list = json_get(jmap_req_result(&q, g, "Identity/get"), "list");
    for (const Json *j = list ? list->child : NULL; j; j = j->next) jmap_object_take(a, T_IDENTITY, j);
    const char *no = list ? NULL : text_or(jmap_req_error(&q, g), "serverFail");
    if (n == NET_OK && jmap_is_passing(no) && (r->op->type == OP_SEND || !a->known[T_IDENTITY].n)) { // not knowing is not "nobody there". This letter waits for the answer, and nothing else does (905)
        snprintf(why, ERR_TEXT, "%s", tr("The server has a problem. Fosta tries again soon."));
        r->full = r->op->type == OP_SEND; // a draft is tried again sooner, see jmap_run_draft
        n = NET_REFUSED;
    } else if (n == NET_OK && !(*out = identity_get(a, arena, d)) && a->known[T_IDENTITY].n) {
        const Draft any = {0};
        if (r->op->type != OP_SEND) *out = identity_get(a, arena, &any); // a draft, or a copy of what has arrived: nobody gets it, and the words are to be kept
        else if (d->from && *d->from) snprintf(why, ERR_TEXT, tr("You can no longer send as %.200s. Take the letter back and choose another sender."), CLIP(d->from, 200)), n = NET_REFUSED;
        else snprintf(why, ERR_TEXT, "%s", tr("The sender you chose is no longer there. Take the letter back and choose another.")), n = NET_REFUSED;
    } else if (n == NET_OK && !*out) {
        n = NET_REFUSED;
        jmap_set_error_text(c < 0 ? NULL : json_path(jmap_req_result(&q, c, "Identity/set"), "notCreated/i"), why);
    } else if (n != NET_OK) snprintf(why, ERR_TEXT, "%s", q.err);
    a->want |= 1u << T_IDENTITY;
    jmap_req_free(&q);
    return n;
}
static Net sender_need(Acc *a, Arena *arena, Rec *r, const Json **out, char why[ERR_TEXT]) { // with an address: else it would go with nobody in From, and what comes back would reach nobody
    const Net n = identity_need(a, arena, r, out, why);
    const char *at = n == NET_OK ? json_str(*out, "email") : NULL;
    if (n != NET_OK || r->op->type != OP_SEND || (at && strchr(at, '@'))) return n;
    snprintf(why, ERR_TEXT, "%s", tr("The server names no address for you to send from, so the letter was not sent. Sign in with your whole address."));
    return NET_REFUSED;
}

// ── What is written ─────────────────────────────────────────────
typedef struct { Acc *a; Rec *r; } Going;
static bool still_goes(size_t done, size_t total, void *user) { // a draft that is taken back while its files go up
    Going *g = user;
    (void)done; (void)total;
    return !atomic_load(&g->a->stop) && !jmap_withdrawn(g->a, g->r);
}
static bool words_go(size_t done, size_t total, void *user) { Going *g = user; return done ? !atomic_load(&g->a->stop) : still_goes(done, total, user); } // once it is on its way the answer is wanted: did it arrive?
// The words of a draft are saved all the same when one of its files is nowhere any more; the letter then says which
static bool left_out(const Rec *r, OutFile *f) {
    if (r->op->type != OP_DRAFT && r->op->type != OP_FILED) return false;
    free(f->blob);
    f->blob = NULL;
    f->progress = -1;
    return true;
}
// ── What may leave this computer in the open ────────────────────
// A letter that is to be signed or encrypted goes as the finished message, or not at all: never its words, and never one of
// its files. Whoever writes a letter to the server goes through put_letter, and its files through file_up; both ask here. An
// open draft of a letter that will only be signed is no secret
static bool to_be_finished(const Rec *r) { const Draft *d = r->op->draft; return d && (d->encrypt || (d->sign && r->op->type != OP_DRAFT)); }
static bool closed(const Piece *p) {
    const char *end = memmem(p->msg, p->n, "\r\n\r\n", 4);
    if (!end) return false;
    char *head = xstrndup(p->msg, (size_t)(end - p->msg)); // a signature alone hides nothing
    bool yes = str_ifind(head, "multipart/encrypted") || (str_ifind(head, "pkcs7-mime") && !str_ifind(head, "signed-data"));
    free(head);
    return yes;
}
static bool finished(const Rec *r) { // every part of it: one that is open stops them all
    const char *raw = r->op->type == OP_DRAFT ? NULL : r->op->json;
    if (!raw || !r->op->draft->encrypt) return raw;
    Piece p;
    if (!parts_many(raw)) return part_at(raw, 0, &p) && closed(&p);
    PartWalk w = {0};
    int n = 0;
    for (; parts_next(raw, &w, &p); n++) if (!closed(&p)) return false;
    return n && w.at == w.end;
}
static bool part_now(const Rec *r, Piece *p) { return r->op->type != OP_DRAFT && part_at(r->op->json, r->part, p); } // the one whose turn it is; the only one, mostly
// The copies for Bcc lie among the drafts until the whole letter has gone. By this keyword they are told from the letter, whose
// Message-ID they have, and are never shown (jmap_sync.c)
// Is it a draft? 1: yes; 0: no; -1: the answer does not say so for certain, and nobody takes it for a letter that went
static int is_draft(const Json *e) {
    const Json *k = json_get(e, "keywords"), *d = k && k->type == J_OBJ ? json_get(k, "$draft") : NULL;
    return !k || k->type != J_OBJ ? -1 : !d ? 0 : d->type == J_BOOL ? d->b : -1;
}
static bool words_said(const Json *e) { // what is no list of keywords says nothing, and not that it is no draft
    const Json *l = json_get(e, "keywords");
    if (!l || l->type != J_OBJ) return false;
    for (const Json *k = l->child; k; k = k->next) if (k->type != J_BOOL) return false;
    return true;
}
static int part_of(const Json *keywords) {
    for (const Json *k = keywords && keywords->type == J_OBJ ? keywords->child : NULL; k; k = k->next) if (str_starts(k->key, PART_KEYWORD)) return atoi(k->key + strlen(PART_KEYWORD));
    return 0;
}
static bool may_go(const Rec *r, char why[ERR_TEXT]) {
    if (!to_be_finished(r) || finished(r)) return true;
    log_msg("a letter that was to be signed or encrypted is not finished: nothing of it goes to the server");
    snprintf(why, ERR_TEXT, "%s", r->op->type == OP_DRAFT ? tr("Drafts of encrypted letters stay on this computer")
        : r->op->type == OP_FILED ? tr("The finished letter is no longer on this computer, so no copy of it can be put into Sent.")
        : r->op->parent ? tr("The finished letter is no longer on this computer. Take it back, and sign or encrypt it again.")
        : r->late ? tr("Fosta closed before this letter was ready to go, and it was not sent. Take it back, and send it again.")
        : tr("This letter was to be signed or encrypted, and that did not happen. It was not sent."));
    return false;
}
// An encrypted letter with somebody in Bcc leaves in several parts, and whom each of them is for stands beside the finished messages
// and nowhere else. If those are gone (the power went, the disk was full), nobody can say it any more, though a part may lie on
// the server, ready to go. Then it goes to nobody: To and Cc would learn from the copy for Bcc that there was somebody (517)
static bool whom_lost(const Rec *r) {
    const Draft *d = r->op->draft;
    Piece p;
    if (r->left.n) return false; // those stand in the op
    if (r->part || r->outcome) return !parts_many(r->op->json) || !part_now(r, &p) || !p.to_n;
    return d->encrypt && d->bcc.n && d->to.n + d->cc.n + d->bcc.n > 1 && !finished(r);
}
// Our own copy of file i, from when the letter was sent. Where the disk was too full for it, the one from the time before has the same bytes (OutFile.kept), and is still there for that (792)
static const char *older(const OutFile *f) { return f->kept && str_starts(f->kept, KEPT_BLOB) ? f->kept + strlen(KEPT_BLOB) : NULL; }
static bool mark_name(const Rec *r, int i, char out[80]) { // the one that was brought here before its draft went (drafts_leave)
    const Draft *d = r->op->draft;
    if (d->files.v[i].mark && *d->letter) engine_back_name(d->letter, d->files.v[i].mark, out); else *out = 0;
    return *out;
}
static bool sealed_has(const Acc *a, const Rec *r, int i) {
    char key[80], marked[80];
    const char *was = older(&r->op->draft->files.v[i]);
    jmap_kept_name(a, r, i, key);
    return jmap_kept_has(key) || (was && jmap_kept_has(was)) || (mark_name(r, i, marked) && jmap_kept_has(marked));
}
static bool copy_get(const OutFile *f, const char *key, Buf *out) { // only if it is that file: see draft_is
    const size_t had = out->n;
    if (!jmap_kept_get(key, out)) return false;
    if (draft_is(f, out->p + had, out->n - had)) return true;
    out->n = had;
    return false;
}
static bool sealed_get(const Acc *a, const Rec *r, int i, Buf *out) {
    char key[80], marked[80];
    const OutFile *f = &r->op->draft->files.v[i];
    const char *was = older(f);
    jmap_kept_name(a, r, i, key);
    return copy_get(f, key, out) || (was && copy_get(f, was, out)) || (mark_name(r, i, marked) && copy_get(f, marked, out));
}
static Net file_up(Acc *a, Rec *r, int i, char why[ERR_TEXT]) { // makes sure files.v[i] has a blob
    OutFile *f = &r->op->draft->files.v[i];
    char key[80];
    if (to_be_finished(r)) { log_msg("a file of a letter that is to be signed or encrypted stays here"); may_go(r, why); return NET_REFUSED; } // it is inside the finished one
    if ((f->blob && *f->blob != '#') || f->progress < 0) return NET_OK;
    Buf b = {0};
    char *there = f->blob ? jmap_ref_find(a, f->blob) : NULL; // the draft it comes from has brought it there meanwhile
    if (there) { free(f->blob); f->blob = there; jmap_file_ours(a, f); return NET_OK; }
    jmap_kept_name(a, r, i, key);
    const void *p = f->data.p;
    size_t n = f->data.n;
    if (!n && sealed_get(a, r, i, &b)) p = b.p, n = b.n;
    if (!n && draft_bytes(f, &b)) p = b.p, n = b.n;
    if (!n && f->size && left_out(r, f)) { buf_free(&b); return NET_OK; }
    if (!n && f->size) { snprintf(why, ERR_TEXT, tr("The attachment %.120s is no longer there. Attach it again."), CLIP(text_or(f->name, ""), 120)); buf_free(&b); return NET_REFUSED; }
    char err[ERR_TEXT] = "";
    Net res = jmap_upload_file(a, a->line, p, n, f->type, still_goes, &(Going){a, r}, &there, err);
    r->full = res != NET_OK && jmap_over_quota;
    if (there) {
        a->onward = true;
        if (p && p == f->data.p) { // it came out of the cache, where it lies under the name that the server has forgotten: after the next start this one is asked for
            char at[300];
            jmap_blob_key(a, NULL, there, at);
            jmap_cache_put(at, p, n);
        }
        free(f->blob);
        f->blob = there;
        jmap_file_ours(a, f);
        char ref[100];
        snprintf(ref, sizeof ref, KEPT_BLOB "%s", key);
        if (r->late) jmap_ref_set(a, ref, there); // the interface knows it under this name
    }
    if (res != NET_OK) snprintf(why, ERR_TEXT, "%.80s%s%.600s", CLIP(text_or(f->name, tr("Attachment")), 80), ": ", CLIP(err, 600));
    buf_free(&b);
    return res;
}
// ── Which file is it? ───────────────────────────────────────────
// Each version of a draft has its files under new names. Which one is which is never told by its name, its size or its place, for another one can be like it: only by the mark
// that it has carried since it was attached (OutFile.mark, in the Content-ID of its part; a picture in the text has a Content-ID of its own), or by the very name of its bytes.
// Else nobody knows, and nothing is taken for it
static int files_ask(Req *q, const char *const *ids, int n) {
    const int c = jmap_req_open(q, CAP_MAIL, "Email/get");
    jw_key(&q->w, "ids"); jw_arr(&q->w); for (int i = 0; i < n; i++) jw_str(&q->w, ids[i]); jw_end_arr(&q->w);
    jw_key(&q->w, "properties"); jw_raw(&q->w, "[\"id\",\"attachments\",\"htmlBody\"]");
    jw_key(&q->w, "bodyProperties"); jw_raw(&q->w, "[\"partId\",\"blobId\",\"size\",\"name\",\"type\",\"cid\"]");
    jmap_req_close(q);
    return c;
}
static bool text_or_none(const Json *v) { return !v || v->type == J_NULL || v->type == J_STR; }
static bool parts_said(const Json *e, const char *list) { // each of them as RFC 8621, 4.1.4 has it. What is wrong in one part may be wrong about all: then it is no answer
    const Json *l = json_get(e, list);
    if (!l || l->type != J_ARR) return false;
    for (const Json *p = l->child; p; p = p->next) {
        const char *blob = p->type == J_OBJ ? json_str(p, "blobId") : NULL;
        const Json *size = json_get(p, "size");
        if (!blob || !*blob || !text_or_none(json_get(p, "cid")) || !text_or_none(json_get(p, "name")) || !text_or_none(json_get(p, "type")) || !size || size->type != J_NUM) return false;
    }
    return true;
}
// Of this very letter. NULL: the server says nothing about its files (*gone: it says that there is no such letter)
static const Json *files_said(const Req *q, int c, const char *id, bool *gone) {
    const Json *res = jmap_req_result(q, c, "Email/get"), *e = json_get(res, "list") ? json_get(res, "list")->child : NULL;
    while (e && !str_eq(json_str(e, "id"), id)) e = e->next;
    *gone = !e && res && jmap_said_gone(res, id);
    return e && parts_said(e, "attachments") && parts_said(e, "htmlBody") ? e : NULL;
}
typedef struct { const Json *e, *p; bool page; } PartsWalk;
static const Json *next_file(PartsWalk *w) { // everything that is attached, and of the page what is no text of it
    while (true) {
        const Json *l = json_get(w->e, w->page ? "htmlBody" : "attachments");
        w->p = w->p ? w->p->next : l && l->type == J_ARR ? l->child : NULL;
        if (!w->p) { if (w->page) return NULL; w->page = true; continue; }
        if (json_str(w->p, "blobId") && (!w->page || json_str(w->p, "name") || !str_istarts(text_or(json_str(w->p, "type"), ""), "text/"))) return w->p;
    }
}
typedef struct { char *mark, *cid, *blob, *name, *path, copy[80]; u64 size, sum; int file; bool safe; } Need; // copy: "": it is not to come here. path, sum: it lay there when it was attached, and this is the hash of what it was
typedef Vec(Need) Needs;
typedef enum { NOT_IN, IN, UNSURE } Holds; // unsure: something in there says no mark, or two say this one
static const char *own_cid(const Draft *d, int i) { // NULL: it has none, or one before it has the same: then nothing in the text can show it, and it goes by its mark
    for (int k = 0; k < i; k++) if (jmap_cid_same(d->files.v[k].cid, d->files.v[i].cid)) return NULL;
    return d->files.v[i].cid && *d->files.v[i].cid ? d->files.v[i].cid : NULL;
}
static bool known_picture(const char *its, const Needs *all) { for (int i = 0; all && i < all->n; i++) if (jmap_cid_same(its, all->v[i].cid)) return true; return false; }
static Holds file_in(const Json *e, const char *mark, const char *cid, const char *blob, const Needs *all, const Json **is) { // is: its part. cid: of a picture (own_cid). all: the others
    PartsWalk w = {.e = e};
    int n = 0;
    bool bare = false;
    *is = NULL;
    while (next_file(&w)) {
        const char *its = json_str(w.p, "cid"), *says = jmap_part_mark(its);
        if (blob && str_eq(json_str(w.p, "blobId"), blob)) { *is = w.p; return IN; } // these very bytes
        if (says ? mark && !strncmp(says, mark, FILE_MARK) : jmap_cid_same(its, cid)) *is = w.p, n++;
        else if (!says && !known_picture(its, all)) bare = true;
    }
    if (n == 1) return IN;
    *is = NULL;
    return n || bare || !mark ? UNSURE : NOT_IN;
}
// The same in the version that was just made of d, and of nothing else. A server that drops the marks still gives back what went there: then it is the only file of its name and size,
// in d and in there, with none missing. holds: it is in there, though of two that are alike nobody can say which it is
static const char *file_made(const Json *e, const Draft *d, int i, bool *holds) {
    const OutFile *f = &d->files.v[i];
    const char *found = NULL;
    const Json *is;
    *holds = file_in(e, f->mark, own_cid(d, i), f->blob, NULL, &is) == IN;
    if (*holds) return json_str(is, "blobId");
    int like = 0, all = 0, mine = 0, went = 0;
    for (PartsWalk w = {.e = e}; next_file(&w); all++) {
        if (jmap_part_mark(json_str(w.p, "cid"))) return NULL;
        char *name = str_line(xstrdup(text_or(json_str(w.p, "name"), "")));
        if ((u64)json_int(w.p, "size", 0) == f->size && str_eq(name, text_or(f->name, ""))) like++, found = json_str(w.p, "blobId");
        free(name);
    }
    for (int k = 0; k < d->files.n; k++) went += d->files.v[k].blob != NULL, mine += d->files.v[k].blob && d->files.v[k].size == f->size && str_eq(text_or(d->files.v[k].name, ""), text_or(f->name, ""));
    *holds = f->blob && all == went && like == mine && mine;
    return *holds && mine == 1 ? found : NULL;
}
static Net find_marked(Acc *a, const char *mark, u64 before, Strs *out, Strs *others, bool *here_too, bool *newer);
// Each version of a draft has its files under new names, and with the version the names go, also when another computer has
// written the next one: the newest that is there knows them
static Net files_of_versions(Acc *a, Rec *r, bool *any) { // not NET_OK: nobody knows, and that is no "not there" (556)
    Draft *d = r->op->draft;
    Strs ids = {0}, own = {0};
    bool here = false;
    Net n = d->mark ? find_marked(a, d->mark, UINT64_MAX, &own, &ids, &here, NULL) : NET_OK;
    if (n != NET_OK) { jmap_strs_free(&ids); jmap_strs_free(&own); return n; }
    for (int i = 0; i < own.n; i++) jmap_strs_add(&ids, own.v[i]);
    for (int i = 0; i < r->replaces.n; i++) if (*r->replaces.v[i] != '#' && !jmap_strs_has(&ids, r->replaces.v[i])) jmap_strs_add(&ids, r->replaces.v[i]);
    // An earlier try of this very letter that never left has another name, and is about to be deleted: until then it may be the only one that has the file (891)
    for (int i = 0; i < a->litter.n && *d->letter; i++) if (!jmap_strs_has(&ids, a->litter.v[i]) && jmap_litter_of(a, a->litter.v[i], d->letter)) jmap_strs_add(&ids, a->litter.v[i]);
    Req q;
    jmap_req_start(&q, a->ses);
    const int asked = MIN(ids.n, a->ses->max_get), c = asked ? files_ask(&q, (const char *const *)ids.v, asked) : 0;
    if (asked) n = jmap_call(a, &q);
    for (int k = 0; k < asked && n == NET_OK; k++) {
        bool gone;
        const Json *e = files_said(&q, c, ids.v[k], &gone);
        if (!e && !gone) { n = NET_LATER; break; }
        for (int i = 0; e && i < d->files.n; i++) {
            OutFile *f = &d->files.v[i];
            const Json *is;
            if (!f->blob || file_in(e, f->mark, own_cid(d, i), f->blob, NULL, &is) != IN || str_eq(json_str(is, "blobId"), f->blob)) continue;
            free(f->blob);
            f->blob = xstrdup(json_str(is, "blobId")), *any = true;
            jmap_file_ours(a, f);
        }
    }
    jmap_req_free(&q);
    jmap_strs_free(&ids); jmap_strs_free(&own);
    return n;
}
static bool blamed(const Json *bad, const char *blob) { // does the refusal name it?
    const Json *l = json_get(bad, "notFound");
    for (const Json *x = l && l->type == J_ARR ? l->child : NULL; x; x = x->next) if (x->type == J_STR && str_eq(x->str, blob)) return true;
    const char *said = json_str(bad, "description");
    return said && strstr(said, blob);
}
static bool files_here(Acc *a, Rec *r);
static bool lies_there(const OutFile *f) { Buf b = {0}; const bool is = (f->path || f->was) && draft_bytes(f, &b) && b.n == f->size; buf_free(&b); return is; }
// Does this computer have all the bytes that the server has forgotten? Where it does not say which: of every file (588)
static bool bytes_here(Acc *a, const Rec *r, const Json *bad) {
    const Draft *d = r->op->draft;
    bool named = false, any = false;
    for (int i = 0; i < d->files.n; i++) named |= d->files.v[i].blob && blamed(bad, d->files.v[i].blob);
    for (int i = 0; i < d->files.n; i++) {
        const OutFile *f = &d->files.v[i];
        char cached[300];
        if (!f->blob || (named && !blamed(bad, f->blob))) continue;
        jmap_blob_key(a, *f->store ? f->store : "", f->blob, cached);
        if (!f->data.n && !jmap_cache_has(cached) && !sealed_has(a, r, i) && !lies_there(f)) return false;
        any = true;
    }
    return any;
}
// One that still lies where it was taken from, as long as it was then, goes up once more
static bool files_there(Rec *r, const Json *bad, bool found) {
    Draft *d = r->op->draft;
    bool named = false, any = false;
    for (int i = 0; i < d->files.n; i++) named |= d->files.v[i].blob && blamed(bad, d->files.v[i].blob);
    for (int i = 0; i < d->files.n; i++) {
        OutFile *f = &d->files.v[i];
        if (!f->blob || (named ? !blamed(bad, f->blob) : found) || !lies_there(f)) continue;
        free(f->blob);
        f->blob = NULL;
        any = true;
    }
    return any;
}
// The server has forgotten blobs: from our own copies, else by the name they have now. What is nowhere is left out of a
// draft; a letter does not go out without it. ours: see bytes_here
static bool files_again(Acc *a, Rec *r, const Json *bad, int pass, bool ours, Net *known, char why[ERR_TEXT]) { // known: not NET_OK: it could not be found out, so all of it is tried again later
    jmap_uploads_forget(a);
    if (!pass || ours) {
        bool here = files_here(a, r), there = false;
        if (!pass) *known = files_of_versions(a, r, &there);
        if (*known != NET_OK && *known != NET_REFUSED) return false;
        *known = NET_OK;
        if (files_there(r, bad, !pass && (here || there)) || here || there) return true;
    }
    Draft *d = r->op->draft;
    OutFile *lost = NULL;
    bool named = false;
    for (int i = 0; i < d->files.n; i++) named |= d->files.v[i].blob && blamed(bad, d->files.v[i].blob);
    for (int i = 0; i < d->files.n; i++) {
        OutFile *f = &d->files.v[i];
        if (!f->blob || (named && !blamed(bad, f->blob))) continue;
        if (left_out(r, f)) lost = f;
        else snprintf(why, ERR_TEXT, tr("The attachment %.120s is no longer there. Attach it again."), CLIP(text_or(f->name, ""), 120));
    }
    return lost;
}
static bool files_here(Acc *a, Rec *r) {
    Draft *d = r->op->draft;
    bool any = false;
    for (int i = 0; i < d->files.n; i++) {
        OutFile *f = &d->files.v[i];
        char key[300];
        Buf b = {0};
        if (!f->blob) continue;
        jmap_blob_key(a, *f->store ? f->store : "", f->blob, key);
        if (!f->data.n && !jmap_cache_get(key, &b) && !sealed_get(a, r, i, &b)) { buf_free(&b); continue; }
        if (!f->data.n) f->data = b;
        free(f->blob);
        f->blob = NULL;
        any = true;
    }
    return any;
}
static void part(JW *w, const char *id, const char *type) { jw_obj(w); jw_kstr(w, "partId", id); jw_kstr(w, "type", type); jw_end_obj(w); }
static void open_multi(JW *w, const char *type) { jw_obj(w); jw_kstr(w, "type", type); jw_key(w, "subParts"); jw_arr(w); }
static void close_multi(JW *w) { jw_end_arr(w); jw_end_obj(w); }
static bool in_text(const Draft *d, const OutFile *f) { // a picture the HTML shows
    if (!f->cid || !*f->cid || d->plain || !d->html) return false;
    Buf ref = {0};
    buf_fmt(&ref, "cid:%s", f->cid);
    const bool is = strstr(d->html, ref.p);
    buf_free(&ref);
    return is;
}
static void file_part(JW *w, const Draft *d, int i, bool inside) {
    const OutFile *f = &d->files.v[i];
    jw_obj(w);
    jw_kstr(w, "blobId", f->blob);
    jw_kstr(w, "type", text_or(f->type, "application/octet-stream"));
    if (f->name && *f->name) jw_kstr(w, "name", f->name);
    jw_kstr(w, "disposition", inside ? "inline" : "attachment");
    const char *own = own_cid(d, i);
    char cid[FILE_MARK + sizeof FILE_CID];
    if (f->mark) snprintf(cid, sizeof cid, "%.*s" FILE_CID, FILE_MARK, f->mark); // which file it is: see file_in
    if (own) jw_kstr(w, "cid", own); else if (f->mark) jw_kstr(w, "cid", cid);
    jw_end_obj(w);
}
static bool has_html(const Draft *d) { return !d->plain && d->html && *d->html; }
static void words_of(const Draft *d, Buf *out) { if (d->text && *d->text) buf_str(out, d->text); else if (has_html(d)) jmap_signature_text(d->html, out); }
static void body(JW *w, const Draft *d, bool lists) { // mixed(alternative(text, related(html, pictures)), files). lists: the server puts the parts together (jmap_weigh)
    int inside = 0, files = 0;
    for (int i = 0; i < d->files.n; i++) if (!d->files.v[i].blob) continue; else if (in_text(d, &d->files.v[i])) inside++; else files++;
    const bool html = has_html(d);
    Buf plain = {0};
    words_of(d, &plain);
    jw_key(w, "bodyValues");
    jw_obj(w);
    jw_key(w, "t"); jw_obj(w); jw_kstr(w, "value", plain.p ? plain.p : ""); jw_end_obj(w);
    if (html) { jw_key(w, "h"); jw_obj(w); jw_kstr(w, "value", d->html); jw_end_obj(w); }
    jw_end_obj(w);
    buf_free(&plain);
    if (lists) {
        jw_key(w, "textBody"); jw_arr(w); part(w, "t", "text/plain"); jw_end_arr(w);
        if (html) { jw_key(w, "htmlBody"); jw_arr(w); part(w, "h", "text/html"); jw_end_arr(w); }
        if (!inside && !files) return;
        jw_key(w, "attachments"); jw_arr(w);
        for (int i = 0; i < d->files.n; i++) if (d->files.v[i].blob) file_part(w, d, i, in_text(d, &d->files.v[i]));
        jw_end_arr(w);
        return;
    }
    jw_key(w, "bodyStructure");
    if (files) open_multi(w, "multipart/mixed");
    if (html) open_multi(w, "multipart/alternative");
    part(w, "t", "text/plain");
    if (inside) open_multi(w, "multipart/related");
    if (html) part(w, "h", "text/html");
    for (int i = 0; i < d->files.n; i++) if (d->files.v[i].blob && in_text(d, &d->files.v[i])) file_part(w, d, i, true);
    if (inside) close_multi(w);
    if (html) close_multi(w);
    for (int i = 0; i < d->files.n; i++) if (d->files.v[i].blob && !in_text(d, &d->files.v[i])) file_part(w, d, i, false);
    if (files) close_multi(w);
}

// ── Is all of it there? ─────────────────────────────────────────
// A server may say that it has made the letter, and have passed over what it does not know: James does so with bodyStructure, and the letter was empty (1192). So every letter is read back
// before it goes, and every draft: its words, by their length and their beginning, and its files, by their names and lengths
enum { WEIGHED = 2000 }; // so much of the words
static const char *line_ends(const char *s, const char *end) { // past the blanks at the end of a line, and past the empty lines at the end of it all
    const char *c = s;
    while (c < end && (*c == ' ' || *c == '\t' || *c == '\r')) c++;
    if (c < end && *c != '\n') return s;
    for (const char *last = c; last <= end; last++) if (last == end) return end; else if (!strchr(" \t\r\n", *last)) break;
    return c;
}
static bool same_text(const char *is, const char *was, bool cut) { // but for the ends of lines, which a server may set anew. cut: only the beginning is there, and its last sign may be half of one: James writes two U+0000 for that
    const char *end = is + strlen(is), *all = was + strlen(was);
    if (cut) end -= MIN(end - is, 12);
    for (;;) {
        is = line_ends(is, end), was = line_ends(was, all);
        if (is >= end) return was >= all || cut;
        if (was >= all || *is++ != *was++) return false;
    }
}
static bool has_words(const Json *e, const char *list, const char *type, const char *was) {
    if (!was || !was[strspn(was, " \t\r\n")]) return true;
    i64 lines = 0;
    i64 blanks = 0; // at the ends of lines: James leaves them out
    for (const char *c = was, *last = was; *c; c++) {
        if (*c == '\n') lines += c == was || c[-1] != '\r', blanks += c - last, last = c + 1;
        else if (*c != ' ' && *c != '\t' && *c != '\r') last = c + 1;
        if (!c[1] && *c != '\n') blanks += c + 1 - last;
    }
    const Json *l = json_get(e, list);
    for (const Json *p = l && l->type == J_ARR ? l->child : NULL; p; p = p->next) {
        const char *id = json_str(p, "partId");
        const Json *v = str_eq(json_str(p, "type"), type) && id ? json_get(json_get(e, "bodyValues"), id) : NULL;
        const char *is = json_str(v, "value");
        const i64 size = json_int(p, "size", -1), n = (i64)strlen(was);
        const bool cut = json_bool(v, "isTruncated", false), all = size >= 0 && size >= n - blanks - 2 && size <= n + lines + 2; // its line ends are one byte here and two there; and one more or less at the end
        if (is && all && (!cut || (n > WEIGHED - 4 && strlen(is) >= WEIGHED - 16)) && same_text(is, was, cut)) return true; // cut: no sooner than it was asked for
    }
    return false;
}
static bool file_as_given(const Json *e, const Draft *d, int i) { // by its mark, or by its name and length where the server drops the marks; and in both cases as long as it was, and under its name (1192, 1220)
    const OutFile *f = &d->files.v[i];
    const Json *is;
    bool holds;
    if (file_in(e, f->mark, own_cid(d, i), NULL, NULL, &is) != IN) { file_made(e, d, i, &holds); return holds; }
    char *name = str_line(xstrdup(text_or(json_str(is, "name"), ""))), *was = str_line(xstrdup(text_or(f->name, "")));
    holds = str_eq(name, was) && json_int(is, "size", -1) == (i64)f->size && *text_or(json_str(is, "blobId"), "");
    free(name); free(was);
    return holds;
}
static bool as_given(const Json *e, const Draft *d, char why[ERR_TEXT]) {
    Buf words = {0};
    words_of(d, &words);
    const bool text = has_words(e, "textBody", "text/plain", words.p) && (!has_html(d) || has_words(e, "htmlBody", "text/html", d->html));
    buf_free(&words);
    if (!text) { snprintf(why, ERR_TEXT, "%s", tr("The mail server did not take the words of this letter.")); return false; }
    for (int i = 0; i < d->files.n; i++) {
        const OutFile *f = &d->files.v[i];
        if (!f->blob) continue;
        const bool there = parts_said(e, "attachments") && parts_said(e, "htmlBody") && file_as_given(e, d, i);
        if (!there) { snprintf(why, ERR_TEXT, tr("The mail server did not take the attachment %.120s."), CLIP(text_or(f->name, ""), 120)); return false; }
    }
    return true;
}
// The letter r->email_jid. NET_REFUSED: the server says nothing of it, or that it is not there; NET_OFFLINE and the like: the line. In both cases nobody knows, and it does not go. It is asked again, and nothing else waits for that
static Net jmap_weigh(Acc *a, Rec *r, bool *whole, char why[ERR_TEXT]) {
    Req q;
    jmap_req_start(&q, a->ses);
    const int c = jmap_req_open(&q, CAP_MAIL, "Email/get");
    jw_key(&q.w, "ids"); jw_arr(&q.w); jw_str(&q.w, r->email_jid); jw_end_arr(&q.w);
    jw_key(&q.w, "properties"); jw_raw(&q.w, "[\"id\",\"textBody\",\"htmlBody\",\"attachments\",\"bodyValues\"]");
    jw_key(&q.w, "bodyProperties"); jw_raw(&q.w, "[\"partId\",\"blobId\",\"type\",\"name\",\"size\",\"cid\"]"); // what made_known needs is in it, too
    jw_kbool(&q.w, "fetchTextBodyValues", true);
    jw_kbool(&q.w, "fetchHTMLBodyValues", true);
    jw_kint(&q.w, "maxBodyValueBytes", WEIGHED);
    jmap_req_close(&q);
    Net n = jmap_call(a, &q);
    const Json *said = n == NET_OK ? jmap_req_result(&q, c, "Email/get") : NULL, *e = json_path(said, "list/0");
    if (n != NET_OK) memcpy(why, q.err, ERR_TEXT);
    else if (!e) {
        n = NET_REFUSED;
        snprintf(why, ERR_TEXT, "%s", r->op->type == OP_SEND ? tr("The server does not say whether it has all of this letter, so it was not sent. Try again later.")
                 : jmap_is_passing(jmap_req_error(&q, c)) ? tr("The server has a problem. Fosta tries again soon.") : tr("The server gave no answer to this."));
        log_msg("send: whether all of it is there the server does not say: %s", text_or(jmap_req_error(&q, c), "nothing"));
        if (jmap_said_gone(said, r->email_jid)) free(r->email_jid), r->email_jid = NULL; // made anew
    }
    *whole = e && as_given(e, r->op->draft, why);
    free(r->seen), r->seen = NULL;
    if (*whole) { Buf b = {0}; json_write(e, &b); r->seen = b.p; }
    if (e && !*whole) log_msg("send: the server has not made it as it was given: %s", why);
    jmap_req_free(&q);
    return n;
}
static void addresses(JW *w, const char *key, const Addrs *a) { if (a->n) jmap_addrs_write(w, key, a); }
static const char TRIED[] = "$fosta-tried"; // on the server, a letter whose sending began when the disk could not take a note of it. Set by earlier versions of the program: see disk_knows
// Nothing of a letter goes on the wire before the disk says for certain that it knows of it. Else the next run finds an order of which it knows less than the server, and sends a second
// letter, or one that was taken back since, whatever it asks there: what went can be deleted, moved, or be one of very many (1123, 1124, 1126). local.log has room put by for when the disk
// is full (room_for), so this is met when even that is used up. Then the letter waits, it is said, and it goes as soon as there is room
static bool disk_knows(Acc *a, Rec *r) {
    const bool fits = jmap_rec_save(a, r); // else it is refused before it is tried again (jmap_ops_run)
    // With an encrypted letter that has somebody in Bcc goes one part after the other, and whom the later ones are for stands in the finished message only. So that lies there before the first one goes (1293)
    r->unnoted = a->no_room = !fits || !jmap_finished_sure(a, r) || !jmap_db_commit(jmap_ops_db(), true);
    if (a->no_room) r->again = time(NULL) + 5;
    return !a->no_room;
}
static void went_at(JW *w, const Rec *r) { // its place among the others in Sent
    char at[40];
    time_t t = r->send_at ? (time_t)r->send_at : time(NULL);
    struct tm tm;
    gmtime_r(&t, &tm);
    strftime(at, sizeof at, "%Y-%m-%dT%H:%M:%SZ", &tm);
    jw_kstr(w, "receivedAt", at);
}
static void letter(JW *w, const Rec *r, const Json *me, const char *box, bool lists) { // an Email to create; for put_letter only
    const Draft *d = r->op->draft;
    bool filed = r->op->type == OP_FILED;
    jw_obj(w);
    if (to_be_finished(r)) { jw_end_obj(w); return; } // put_letter does not let it come so far
    jw_key(w, "mailboxIds"); jw_obj(w); jw_kbool(w, box, true); jw_end_obj(w);
    jw_key(w, "keywords"); jw_obj(w); jw_kbool(w, "$seen", true); if (!filed) jw_kbool(w, "$draft", true); jw_end_obj(w);
    if (filed) went_at(w, r);
    jw_key(w, "from"); jw_arr(w); jw_obj(w);
    const bool lost = r->op->type != OP_SEND && d->from && *d->from && !str_ieq(d->from, json_str(me, "email")); // a draft keeps the sender that was chosen, though nobody of that name is there (653)
    jw_kstr(w, "name", lost ? NULL : text_or(json_str(me, "name"), NULL)); jw_kstr(w, "email", lost ? d->from : json_str(me, "email"));
    jw_end_obj(w); jw_end_arr(w);
    addresses(w, "to", &d->to); addresses(w, "cc", &d->cc); addresses(w, "bcc", &d->bcc); addresses(w, "replyTo", &d->reply_to);
    jw_kstr(w, "subject", d->subject ? d->subject : "");
    id_list(w, "messageId", r->message_id); id_list(w, "inReplyTo", r->in_reply_to); id_list(w, "references", r->references);
    // With our own offset, as people read this one
    time_t t = filed && r->send_at ? (time_t)r->send_at : (time_t)MAX(r->send_at, (i64)time(NULL));
    struct tm tm;
    char at[40];
    localtime_r(&t, &tm);
    size_t n = strftime(at, sizeof at, "%Y-%m-%dT%H:%M:%S%z", &tm);
    if (n > 5) { memmove(at + n - 1, at + n - 2, 3); at[n - 2] = ':'; }
    jw_kstr(w, "sentAt", at);
    jw_kstr(w, "header:User-Agent:asText", APP_NAME);
    Buf key = {0}; // our public key goes along, so that others can answer encrypted (Autocrypt)
    if ((r->op->type == OP_SEND || filed) && pgp_autocrypt_header && json_str(me, "email") && pgp_autocrypt_header(json_str(me, "email"), &key)) {
        Buf v = {0};
        buf_fmt(&v, " %s", key.p);
        jw_kstr(w, "header:Autocrypt", v.p);
        buf_free(&v);
    }
    buf_free(&key);
    if (d->priority) { jw_kstr(w, "header:X-Priority:asText", d->priority > 0 ? "1" : "5"); jw_kstr(w, "header:Importance:asText", d->priority > 0 ? "high" : "low"); }
    if (d->ask_receipt) { jw_key(w, "header:Disposition-Notification-To:asAddresses"); jw_arr(w); jw_obj(w); jw_kstr(w, "name", NULL); jw_kstr(w, "email", json_str(me, "email")); jw_end_obj(w); jw_end_arr(w); }
    if (r->op->type == OP_DRAFT) {
        Buf wishes = {0};
        draft_wishes(d, &wishes);
        if (wishes.n) jw_kstr(w, "header:X-Fosta-Draft:asText", wishes.p);
        buf_free(&wishes);
    }
    body(w, d, lists);
    jw_end_obj(w);
}
// A letter of one's own says in Sent who had it in secret. It goes along without that: brought here, and up again (654)
static Net without_bcc(Acc *a, Rec *r, char **blob, i64 *size, char why[ERR_TEXT]) {
    Buf b = {0};
    char *there = NULL, at[300];
    Net n = jmap_download(a, a->http, *blob, "letter.eml", "message/rfc822", &b, why) ? NET_OK : jmap_once_more(a, r) ? NET_LATER : NET_REFUSED; // the line may have broken: that is no reason to give the letter back (825)
    if (n == NET_OK) mime_drop_bcc(&b), n = jmap_upload_bytes(a, a->line, b.p, b.n, "message/rfc822", still_goes, &(Going){a, r}, &there, why);
    if (n == NET_OK && there) {
        jmap_blob_key(a, NULL, there, at);
        jmap_cache_put(at, b.p, b.n); // should the server forget it
        free(*blob);
        *blob = there, *size = (i64)b.n;
    } else free(there);
    buf_free(&b);
    return n;
}
static Net original(Acc *a, Rec *r, char why[ERR_TEXT]) { // forwarded whole, as an attachment
    Draft *d = r->op->draft;
    if (!d->as_attachment || (!r->forwards && r->op->type == OP_DRAFT)) return NET_OK;
    if (!r->forwards) { snprintf(why, ERR_TEXT, "%s", tr("The letter you are forwarding lies in another account. Save it as a file and attach that.")); return NET_REFUSED; }
    Req q;
    jmap_req_start(&q, a->ses);
    int c = jmap_req_get(&q, CAP_MAIL, "Email", (const char *const[]){r->forwards}, 1, "[\"blobId\",\"subject\",\"size\",\"header:Bcc\",\"header:Resent-Bcc\"]");
    Net n = jmap_call(a, &q);
    const Json *e = json_path(jmap_req_result(&q, c, "Email/get"), "list/0");
    const char *no = n == NET_OK && !jmap_req_result(&q, c, "Email/get") ? text_or(jmap_req_error(&q, c), "serverFail") : NULL;
    if (jmap_is_passing(no)) { // that is not "no longer there"
        snprintf(why, ERR_TEXT, "%s", tr("The server has a problem. Fosta tries again soon."));
        jmap_req_free(&q);
        return jmap_once_more(a, r) ? NET_LATER : NET_REFUSED;
    }
    char *blob = json_str(e, "blobId") ? xstrdup(json_str(e, "blobId")) : NULL;
    i64 size = json_int(e, "size", 0);
    if (n == NET_OK && blob && (json_str(e, "header:Bcc") || json_str(e, "header:Resent-Bcc"))) n = without_bcc(a, r, &blob, &size, why);
    if (n == NET_OK && blob) {
        Buf name = {0};
        buf_fmt(&name, "%.100s.eml", text_or(json_str(e, "subject"), "message"));
        str_line(name.p);
        for (char *s = name.p; *s; s++) if (*s == '/') *s = ' ';
        vec_push(&d->files, ((OutFile){.name = name.p, .type = xstrdup("message/rfc822"), .blob = blob, .size = (u64)size}));
        d->as_attachment = false; // from here on it is a file like the others. Known by this, not by its kind: a letter of the person's own may be among the files, too, and the forwarded one was left out then (1227)
        jmap_file_ours(a, &d->files.v[d->files.n - 1]);
        blob = NULL;
    } else if (n == NET_OK) { n = NET_REFUSED; snprintf(why, ERR_TEXT, "%s", tr("The letter you are forwarding is no longer on the server.")); }
    free(blob);
    jmap_req_free(&q);
    return n;
}
// All versions of a draft that this line of it (see draft_json.h) has brought to the server up to `before`, by the mark in their Message-IDs. The one of that
// very moment is an earlier try of the same op, and the note of it was not on the disk when the power went (547). It needs no
// memory of ours, and so finds those too that came there just before a crash
// name: of a letter that is among them with exactly this Message-ID; mark NULL then. NET_OK: every draft has been seen, and no fewer. They are asked for in pages, and when something
// has changed meanwhile one may have slipped from one page to the other: then it begins anew, and after some times it is asked again later
static bool each_named(const Strs *asked, const Json *res) { // each of them is there, and says its Message-ID, or that it has none; or the server says that it is not there. Else the answer is none, for all of them
    const Json *list = json_get(res, "list");
    for (const Json *e = list ? list->child : NULL; e; e = e->next) {
        const Json *l = json_get(e, "messageId");
        if (!l || (l->type != J_NULL && l->type != J_ARR)) return false;
        for (const Json *x = l->child; x; x = x->next) if (x->type != J_STR) return false;
    }
    for (int i = 0; i < asked->n; i++) {
        const Json *e = list ? list->child : NULL;
        while (e && !str_eq(json_str(e, "id"), asked->v[i])) e = e->next;
        if (!e && !jmap_said_gone(res, asked->v[i])) return false;
    }
    return true;
}
static Net drafts_seen(Acc *a, const char *mark, const char *name, u64 before, Strs *out, Strs *others, bool *here_too, bool *newer) {
    enum { PAGE = 200, TURNS = 4 };
    Net n = NET_OK;
    bool whole = false;
    for (int turn = 0; n == NET_OK && !whole && turn < TURNS; turn++) {
        char *state = NULL;
        int at = 0;
        bool same = true;
        for (bool more = true; n == NET_OK && more && same;) {
            Req q;
            jmap_req_start(&q, a->ses);
            int c = jmap_req_open(&q, CAP_MAIL, "Email/query"), g;
            jw_key(&q.w, "filter"); jw_obj(&q.w); jw_kstr(&q.w, "hasKeyword", "$draft"); jw_end_obj(&q.w); // wherever the person has put it
            jw_key(&q.w, "sort"); jw_raw(&q.w, "[{\"property\":\"receivedAt\",\"isAscending\":false}]");
            jw_kint(&q.w, "position", at); jw_kint(&q.w, "limit", MIN(PAGE, a->ses->max_get));
            jmap_req_close(&q);
            g = jmap_req_open(&q, CAP_MAIL, "Email/get");
            jmap_req_ref(&q, "#ids", c, "Email/query", "/ids");
            jw_key(&q.w, "properties"); jw_raw(&q.w, "[\"id\",\"messageId\"]");
            jmap_req_close(&q);
            n = jmap_call(a, &q);
            const Json *said = jmap_req_result(&q, c, "Email/query"), *list = json_get(jmap_req_result(&q, g, "Email/get"), "list"), *ids = json_get(said, "ids");
            if (n == NET_OK && (!list || !ids)) n = NET_LATER; // not knowing is not "nothing there"
            Strs asked = {0}; // nor is a letter that the answer passes over
            for (const Json *x = ids ? ids->child : NULL; x; x = x->next) jmap_strs_add(&asked, x->str);
            if (n == NET_OK && !each_named(&asked, jmap_req_result(&q, g, "Email/get"))) n = NET_LATER; // however often: what was not seen may be there
            jmap_strs_free(&asked);
            const char *now = json_str(said, "queryState");
            if (at && now && !str_eq(now, state)) same = false;
            if (!at && now) state = xstrdup(now);
            for (const Json *e = list ? list->child : NULL; e; e = e->next) {
                const Json *id = json_at(json_get(e, "messageId"), 0);
                const char *jid = json_str(e, "id");
                u64 when;
                bool here;
                if (!id || id->type != J_STR || !jid) continue;
                if (!mark) { if (str_eq(id->str, name) && !jmap_strs_has(out, jid)) jmap_strs_add(out, jid); }
                else if (mark_of(id->str, mark, &when)) { if (when > before) { if (newer) *newer = true; } else if (!jmap_strs_has(out, jid)) jmap_strs_add(out, jid); }
                else if (others && mark_other(id->str, mark, &here) && !jmap_strs_has(others, jid)) jmap_strs_add(others, jid), *here_too |= here;
            }
            at += ids ? (int)ids->len : 0;
            const Json *total = json_get(said, "total");
            const bool counted = total && total->type != J_NULL;
            if (n == NET_OK && counted && (total->type != J_NUM || json_int(said, "total", -1) < at)) n = NET_LATER; // that is no number of them
            more = counted ? at < json_int(said, "total", 0) : ids && ids->len && (i64)ids->len >= MIN(json_int(said, "limit", PAGE), MIN(PAGE, a->ses->max_get));
            if (n == NET_OK && more && !ids->len) n = NET_LATER; // there are more, it says, and it does not give them
            jmap_req_free(&q);
        }
        whole = same;
        free(state);
    }
    return n == NET_OK && !whole ? NET_LATER : n;
}
static Net find_marked(Acc *a, const char *mark, u64 before, Strs *out, Strs *others, bool *here_too, bool *newer) { return drafts_seen(a, mark, NULL, before, out, others, here_too, newer); } // others: those of the same letter that were never read into this one; here_too: some of them written on this computer. newer: some are from after `before`, and the power has taken the op that made them
// The older versions of this letter among the drafts, all into r->replaces: what this run knows, and what the server has. An op may have ended without having deleted
// those that only it knew (taken back, in doubt, a full disk): then the mark is not among a->looked any more, and it is looked again (528)
static Net versions_find(Acc *a, Rec *r) {
    char ref[40], *before;
    const char *mark = r->op->draft->mark;
    for (int i = 0; i < 2; i++) { // the version saved last, which the interface may not have heard of yet; by its number, and by its mark
        if (i ? !mark : !r->draft_id) continue;
        if (i) snprintf(ref, sizeof ref, "#%s", mark); else snprintf(ref, sizeof ref, "#draft%d", r->draft_id);
        if (!(before = jmap_ref_find(a, ref))) continue;
        bool known = false;
        for (int k = 0; k < r->replaces.n; k++) known |= str_eq(r->replaces.v[k], before);
        if (!known && !str_eq(before, r->email_jid)) jmap_strs_add(&r->replaces, before);
        free(before);
    }
    if (mark && !jmap_set_has(&a->looked, mark)) { // versions of an earlier run, which nobody may remember
        Strs old = {0};
        bool newer = false;
        Net seen = find_marked(a, mark, r->key, &old, NULL, NULL, &newer);
        for (int i = 0; i < old.n && seen == NET_OK; i++) {
            bool known = str_eq(old.v[i], r->email_jid);
            for (int k = 0; k < r->replaces.n; k++) known |= str_eq(r->replaces.v[k], old.v[i]);
            if (!known) jmap_strs_add(&r->replaces, old.v[i]);
        }
        jmap_strs_free(&old);
        if (seen == NET_LATER && ++r->blind >= 6) return NET_OK; // one answer that is always wrong does not keep the words from being saved: what is older stays, and is looked for again the next time
        if (seen != NET_OK) return seen;
        r->blind = 0;
        if (!newer) jmap_set_add(&a->looked, mark); // else whoever comes next has to look again: to that one they are older
    }
    return NET_OK;
}
// Everything a letter needs before it can be created
static Net make_ready(Acc *a, Rec *r, Arena *arena, const Json **me, char why[ERR_TEXT]) {
    if (r->part) return sender_need(a, arena, r, me, why); // the rest was done for the first
    jmap_refs_in(a, r);
    r->full = false;
    Net seen = versions_find(a, r);
    if (seen != NET_OK) return seen;
    Net n = sender_need(a, arena, r, me, why);
    if (n == NET_OK) n = original(a, r, why);
    if (r->op->type != OP_DRAFT && (r->op->json || to_be_finished(r))) return n; // its files are inside
    for (int i = 0; n == NET_OK && i < r->op->draft->files.n && !jmap_withdrawn(a, r); i++) n = file_up(a, r, i, why);
    draft_marks(r->op->draft); // the letter that goes along as a file is new here
    return n;
}
// Has an earlier try got through? Looks for our Message-ID among the newest letters of the boxes it can be in
static Net find_letter(Acc *a, Rec *r, bool *still_draft) {
    static const Role WHERE[] = {ROLE_SENT, ROLE_SCHEDULED, ROLE_DRAFTS}; // one that went out says more than one that came late among the drafts (516)
    jmap_litter_adopt(a); // what an earlier run was to delete is not taken for the letter: it goes any moment (539)
    char bare[300];
    const char *id = r->message_id + (*r->message_id == '<');
    snprintf(bare, sizeof bare, "%.*s", (int)strcspn(id, ">"), id);
    // In as many requests as the server's limit asks for (maxCallsInRequest). The drafts first: a letter only moves on from there, so one of the answers has it in any case
    Req all[COUNT(WHERE)], *q = NULL;
    int calls[COUNT(WHERE)], in[COUNT(WHERE)] = {0}, used = 0;
    Net n = NET_OK;
    for (int i = COUNT(WHERE); i-- > 0 && n == NET_OK;) {
        const Box *b = jmap_box_by_role(a, WHERE[i]);
        calls[i] = -1;
        if (!b) continue;
        if (q && q->n + 2 > a->ses->max_calls) { n = jmap_call(a, q); q = NULL; if (n != NET_OK) break; }
        if (!q) q = &all[used++], jmap_req_start(q, a->ses);
        in[i] = used - 1;
        int c = jmap_req_open(q, CAP_MAIL, "Email/query");
        jw_key(&q->w, "filter"); jw_obj(&q->w); jw_kstr(&q->w, "inMailbox", b->jid); jw_end_obj(&q->w);
        jw_key(&q->w, "sort"); jw_raw(&q->w, "[{\"property\":\"receivedAt\",\"isAscending\":false}]");
        jw_kint(&q->w, "limit", MIN(50, a->ses->max_get)); // more would be refused as a whole, for ever
        jmap_req_close(q);
        calls[i] = jmap_req_open(q, CAP_MAIL, "Email/get");
        jmap_req_ref(q, "#ids", c, "Email/query", "/ids");
        jw_key(&q->w, "properties"); jw_raw(&q->w, "[\"id\",\"messageId\",\"keywords\"]");
        jmap_req_close(q);
    }
    if (q) n = jmap_call(a, q);
    for (int i = 0; n == NET_OK && i < COUNT(WHERE); i++) {
        const Json *list = calls[i] < 0 ? NULL : json_get(jmap_req_result(&all[in[i]], calls[i], "Email/get"), "list");
        if (calls[i] >= 0 && !list) n = NET_LATER; // not knowing is no reason to send again
        for (const Json *e = list ? list->child : NULL; e; e = e->next) {
            const Json *m = json_at(json_get(e, "messageId"), 0);
            const char *jid = json_str(e, "id");
            if (m && m->type == J_STR && str_eq(m->str, bare) && !words_said(e)) { n = NET_LATER; break; }
            if (!m || m->type != J_STR || !str_eq(m->str, bare) || !jid || part_of(json_get(e, "keywords")) != r->part || jmap_strs_has(&a->litter, jid)) continue;
            const bool draft = json_bool(json_get(e, "keywords"), "$draft", false);
            if (r->email_jid) { if (draft && !str_eq(r->email_jid, jid)) { if (r->part) jmap_litter_add(a, jid); else jmap_twin_add(a, r->message_id, r->email_jid); } continue; } // a copy for Bcc nobody sees or writes on: the second one goes at once, or it would stay for good. // the same once more: an answer had been lost. Or somebody has written on in one of them
            r->email_jid = xstrdup(jid);
            *still_draft = draft;
            r->tried |= json_bool(json_get(e, "keywords"), TRIED, false);
        }
    }
    for (int i = 0; i < used; i++) jmap_req_free(&all[i]);
    return n;
}
// By their ids alone: letters that the server has taken for sent, so that they are no drafts any more, and that are known to have gone to nobody, or were called off.
// later: what the server could not do just now
static Net letters_destroy(Acc *a, const Strs *ids, Strs *later) {
    Net n = NET_OK;
    const int most = MAX(MIN(a->ses->max_set, 100), 1);
    for (int at = 0; at < ids->n && n == NET_OK; at += most) {
        const int count = MIN(most, ids->n - at);
        Order q;
        jmap_req_start(&q, a->ses);
        int c = jmap_order_open(&q, CAP_MAIL, "Email/set");
        jw_key(&q.w, "destroy"); jw_arr(&q.w);
        for (int i = 0; i < count; i++) jw_str(&q.w, ids->v[at + i]);
        jw_end_arr(&q.w);
        jmap_req_close(&q);
        n = jmap_order(a, &q);
        const Json *res = jmap_req_result(&q, c, "Email/set"), *bad = json_get(res, "notDestroyed");
        const char *whole = res ? NULL : text_or(jmap_req_error(&q, c), "serverFail");
        for (int i = 0; n == NET_OK && i < count; i++) if (jmap_is_passing(res ? json_str(json_get(bad, ids->v[at + i]), "type") : whole)) jmap_strs_add(later, ids->v[at + i]);
        if (n == NET_OK && !res && !jmap_is_passing(whole)) n = NET_REFUSED;
        jmap_req_free(&q);
        a->want |= 1u << T_EMAIL | 1u << T_BOX;
    }
    return n;
}
// Deletes those that still are drafts or copies for Bcc, and only those. Meanwhile one may have become the letter in Sent: the person has said that it arrived,
// here or on another computer, another program has sent it, or the server after all (538, 539, 541). So it is looked at first, all of them in one request, and
// then nothing is deleted if anything has changed since that look (ifInState): it is looked again. later: what the server could not say or do just now.
// refused: what it will not delete
static Net drafts_destroy(Acc *a, const Strs *ids, Strs *later, Strs *refused) {
    enum { MOST = 100, LOOKS = 3 };
    Net n = NET_OK;
    const int most = MAX(MIN(MOST, MIN(a->ses->max_set, a->ses->max_get)), 1);
    for (int at = 0; at < ids->n && n == NET_OK; at += most) {
        const char *const *all = (const char *const *)ids->v + at;
        const int count = MIN(most, ids->n - at);
        bool again = true;
        for (int look = 0; again && n == NET_OK && look < LOOKS; look++) {
            const bool last = look == LOOKS - 1;
            again = false;
            Strs now = {0}, open_ = {0};
            char *state = NULL;
            Req q;
            jmap_req_start(&q, a->ses);
            int c = jmap_req_get(&q, CAP_MAIL, "Email", all, count, "[\"id\",\"keywords\"]");
            n = jmap_call(a, &q);
            const Json *res = n == NET_OK ? jmap_req_result(&q, c, "Email/get") : NULL, *list = json_get(res, "list");
            const bool seen = list && json_str(res, "state");
            if (seen) state = xstrdup(json_str(res, "state"));
            for (int i = 0; n == NET_OK && i < count; i++) {
                const Json *e = seen ? list->child : NULL;
                while (e && !str_eq(json_str(e, "id"), all[i])) e = e->next;
                const Json *words = json_get(e, "keywords");
                if (jmap_strs_has(&now, all[i]) || jmap_strs_has(&open_, all[i])) continue; // named twice, by its id and by its mark: ordered twice the server says of one that it is gone, and of the other that it never was
                if (e && !words_said(e)) jmap_strs_add(&open_, all[i]);
                else if (e && (json_bool(words, "$draft", false) || part_of(words))) jmap_strs_add(&now, all[i]);
                else if (!e && !(seen && jmap_said_gone(res, all[i]))) jmap_strs_add(&open_, all[i]); // not seen, not deleted
            }
            jmap_req_free(&q);
            if (n == NET_OK && now.n) {
                Order o_;
                jmap_req_start(&o_, a->ses);
                c = jmap_order_open(&o_, CAP_MAIL, "Email/set");
                jw_kstr(&o_.w, "ifInState", state);
                jw_key(&o_.w, "destroy"); jw_arr(&o_.w);
                for (int i = 0; i < now.n; i++) jw_str(&o_.w, now.v[i]);
                jw_end_arr(&o_.w);
                jmap_req_close(&o_);
                n = jmap_order(a, &o_);
                res = n == NET_OK ? jmap_req_result(&o_, c, "Email/set") : NULL;
                const Json *bad = json_get(res, "notDestroyed");
                const char *whole = n == NET_OK && !res ? text_or(jmap_req_error(&o_, c), "serverFail") : NULL;
                again = !last && str_eq(whole, "stateMismatch");
                for (int i = 0; n == NET_OK && !again && i < now.n; i++) {
                    const char *why = res ? json_str(json_get(bad, now.v[i]), "type") : whole;
                    if (why && jmap_is_passing(why)) jmap_strs_add(&open_, now.v[i]);
                    else if (why && !str_eq(why, "notFound")) jmap_strs_add(refused, now.v[i]);
                }
                jmap_req_free(&o_);
                a->want |= 1u << T_EMAIL | 1u << T_BOX;
            }
            for (int i = 0; n == NET_OK && !again && i < open_.n; i++) jmap_strs_add(later, open_.v[i]);
            free(state);
            jmap_strs_free(&now); jmap_strs_free(&open_);
        }
    }
    return n;
}
Net jmap_litter_tidy(Acc *a) {
    enum { MOST = 100 };
    jmap_litter_adopt(a);
    if (!a->litter.n || now_s() < a->litter_at || !a->ses->account[CAP_MAIL]) return NET_OK;
    Strs now = {0}, later = {0}, refused = {0}, drafts = {0}, whole = {0};
    for (int i = 0; i < a->litter.n && now.n < MOST; i++) jmap_strs_add(&now, a->litter.v[i]), jmap_strs_add(jmap_litter_is_whole(a, a->litter.v[i]) ? &whole : &drafts, a->litter.v[i]);
    Net n = drafts_destroy(a, &drafts, &later, &refused);
    if (n == NET_OK && whole.n && (n = letters_destroy(a, &whole, &later)) == NET_REFUSED) n = NET_OK; // it may not be
    int over = 0;
    for (int i = 0; n == NET_OK && i < now.n; i++) if (!jmap_strs_has(&later, now.v[i])) jmap_litter_gone(a, now.v[i]), over++; // gone, no draft any more, or it may not be deleted: nobody asks again
    jmap_strs_free(&now); jmap_strs_free(&later); jmap_strs_free(&refused); jmap_strs_free(&drafts); jmap_strs_free(&whole);
    if (over) log_msg("send: %d letters of ours that were left over are dealt with", over), jmap_db_commit(jmap_ops_db(), false);
    a->litter_tries = over ? 0 : a->litter_tries + 1;
    a->litter_at = now_s() + (over ? 0 : MIN(5 << MIN(a->litter_tries - 1, 6), 300));
    return n == NET_REFUSED ? NET_OK : n;
}
// ── When may a letter with files be deleted? ────────────────────
// One rule, for every way on which that is done to a version of a draft, or to a letter that the server held and that is taken back: it goes when each file that the letter is still to
// have is certain elsewhere. That is so when a valid answer about exactly the version that takes its place shows the file in it (made_known), or when its bytes lie sealed on
// this disk, whole, under the name by which the letter looks for them (OutFile.mark), and the disk has said that it knows of them. No answer, one that says nothing of the letter,
// a file that comes in another size, a part that says no mark: all of that means that it stays. An empty file is a file
static void needs_free(Needs *f) { for (int i = 0; i < f->n; i++) free(f->v[i].mark), free(f->v[i].cid), free(f->v[i].blob), free(f->v[i].name), free(f->v[i].path); vec_free(f); }
static void needs_of(const Rec *r, bool copies, Needs *out) {
    const Draft *d = r->op->draft;
    for (int i = 0; d && i < d->files.n; i++) {
        const OutFile *f = &d->files.v[i];
        if (!f->blob && f->progress >= 0) continue; // below 0: left out, for nobody has found it. An older version may have it all the same
        const char *cid = own_cid(d, i);
        Need x = {.mark = f->mark ? xstrdup(f->mark) : NULL, .cid = cid ? xstrdup(cid) : NULL, .blob = f->blob ? xstrdup(f->blob) : NULL, .name = xstrdup(text_or(f->name, "")), .size = f->size, .file = i};
        if (copies) mark_name(r, i, x.copy);
        vec_push(out, x);
    }
}
static bool needs_read(const Op *o, Needs *out) { // as files_first in draft.c writes them. False: an order of an earlier version of the program, which says nothing of files
    for (int i = 0; i < o->n_remove; i++) {
        char *all = xstrdup(o->remove[i]), *part[7] = {all};
        int n = 1;
        for (char *t = all; n < COUNT(part) && (t = strchr(t, '\t')); n++) *t++ = 0, part[n] = t; // copy, size, blob, cid, sum, path, name
        Need x = {.file = -1, .size = n == COUNT(part) ? strtoull(part[1], NULL, 10) : 0};
        snprintf(x.copy, sizeof x.copy, "%s", part[0]);
        if (n == COUNT(part) && strlen(x.copy) > FILE_MARK) x.mark = xstrdup(x.copy + strlen(x.copy) - FILE_MARK), x.cid = *part[3] ? xstrdup(part[3]) : NULL, x.blob = xstrdup(part[2]), x.sum = strtoull(part[4], NULL, 10), x.path = *part[5] ? xstrdup(part[5]) : NULL, x.name = xstrdup(part[6]);
        free(all);
        if (!x.mark) continue; // the first says whether the letter goes on
        vec_push(out, x);
    }
    return o->n_remove;
}
static bool waits(const Rec *r) { return r->again > time(NULL); }
static bool disk_sure(Rec *r) { // the disk before the wire. When it is full the order waits: that is nothing that the server has to do with
    if (jmap_db_commit(jmap_ops_db(), true)) return true;
    r->again = time(NULL) + 5;
    return false;
}
static bool from_path(Rec *r, const Need *f) { // it still lies where it was attached, as it was
    const OutFile at = {.path = f->path, .size = f->size, .sum = f->sum};
    Buf b = {0};
    const bool same = f->path && f->sum && draft_bytes(&at, &b) && b.n == f->size, is = same && jmap_kept_put(f->copy, b.p ? b.p : "", b.n);
    if (same && !is) r->again = time(NULL) + 5; // the disk is full: nor would it take what the server gives
    buf_free(&b);
    return is;
}
static Net bring_here(Acc *a, Rec *r, Need *f, const char *blob, u64 size) { // size: of that part, as its letter says it, for a server may have written a file anew. NET_OK: f->safe says whether it is here. Else nobody knows
    char err[ERR_TEXT], key[300];
    bool gone = false;
    Buf b = {0};
    Net n = NET_OK;
    if (!jmap_download_or(a, a->http, blob, f->name, NULL, &b, &gone, err)) { if (!gone) memcpy(a->err, err, ERR_TEXT); n = gone ? NET_OK : NET_LATER; } // why: else it would be said that the server has a problem
    else if (b.n == size) { f->safe = jmap_kept_put(f->copy, b.p ? b.p : "", b.n); if (!f->safe) r->again = time(NULL) + 5; }
    else { // broken off, or something else altogether: nobody else shall get that out of the cache either
        jmap_blob_key(a, NULL, blob, key);
        jmap_cache_del(key);
        log_msg("a file of a draft came with %zu bytes, and has %llu", b.n, (unsigned long long)size);
    }
    buf_free(&b);
    return n;
}
// go: those of ids that may be deleted. stay: a file that is needed is, or may be, only in there; *what is one such file. Not NET_OK: nobody knows, and none may go
static Net letters_leave(Acc *a, Rec *r, const Strs *ids, Needs *f, Strs *go, Strs *stay, const char **what) { // none of them, and the order waits (waits): the disk is full
    typedef struct { int id, need; } Lack;
    Vec(Lack) lacks = {0};
    Net n = NET_OK;
    bool all = true, here = false;
    for (int i = 0; i < f->n && n == NET_OK; i++) {
        Need *x = &f->v[i];
        if (!x->safe && *x->copy && !(x->safe = jmap_kept_has(x->copy) || from_path(r, x)) && !waits(r) && x->blob && *x->blob != '#') n = bring_here(a, r, x, x->blob, x->size);
        all &= x->safe;
    }
    for (int at = 0; at < ids->n && !all && n == NET_OK; at += a->ses->max_get) {
        const int count = MIN(ids->n - at, a->ses->max_get);
        Req q;
        jmap_req_start(&q, a->ses);
        const int c = files_ask(&q, (const char *const *)ids->v + at, count);
        n = jmap_call(a, &q);
        for (int i = at; i < at + count && n == NET_OK; i++) {
            bool gone;
            const Json *e = files_said(&q, c, ids->v[i], &gone);
            if (!e && !gone) n = NET_LATER;
            for (int k = 0; e && k < f->n && n == NET_OK; k++) {
                const Json *is;
                const Holds holds = f->v[k].safe ? NOT_IN : file_in(e, f->v[k].mark, f->v[k].cid, f->v[k].blob, f, &is);
                if (holds == IN && *f->v[k].copy) n = bring_here(a, r, &f->v[k], json_str(is, "blobId"), (u64)json_int(is, "size", 0));
                if (holds != NOT_IN && !f->v[k].safe) vec_push(&lacks, ((Lack){i, k}));
            }
        }
        jmap_req_free(&q);
    }
    for (int i = 0; i < f->n; i++) here |= *f->v[i].copy != 0;
    if (n == NET_OK && here && (waits(r) || !jmap_kept_sure() || !disk_sure(r))) { r->again = time(NULL) + 5; vec_free(&lacks); return NET_OK; } // whose copies they are stands there: without that the next start would clear them away
    for (int i = 0; i < ids->n && n == NET_OK; i++) {
        bool stays = false;
        for (int k = 0; k < lacks.n; k++) if (lacks.v[k].id == i && !f->v[lacks.v[k].need].safe) stays = true, *what = f->v[lacks.v[k].need].name;
        jmap_strs_add(stays ? stay : go, ids->v[i]);
    }
    vec_free(&lacks);
    return n;
}
static Net files_none(Acc *a, const Strs *ids, Strs *go, Strs *stay) { // the same where nobody has said which files are needed: those of them that have none may go
    Net n = NET_OK;
    for (int at = 0; at < ids->n && n == NET_OK; at += a->ses->max_get) {
        const int count = MIN(ids->n - at, a->ses->max_get);
        Req q;
        jmap_req_start(&q, a->ses);
        const int c = files_ask(&q, (const char *const *)ids->v + at, count);
        n = jmap_call(a, &q);
        for (int i = at; i < at + count && n == NET_OK; i++) {
            bool gone;
            const Json *e = files_said(&q, c, ids->v[i], &gone);
            if (e || gone) jmap_strs_add(e && next_file(&(PartsWalk){.e = e}) ? stay : go, ids->v[i]); else n = NET_LATER;
        }
        jmap_req_free(&q);
    }
    return n;
}
// The version that has just been made, e, says which files it has: whether each of them is there (f), and under what names. For the one before it goes, with the names the open letter
// still says. So the letter is told the new ones (news: to be sent when the others are gone), and what waits for the same draft
static void made_read(Acc *a, const Rec *r, const Json *e, Needs *f, Post **news) {
    const Draft *d = r->op->draft;
    Post *p = news ? jmap_post_new(a, jmap_run_draft_files) : NULL;
    if (p) p->num = r->op->temp, p->ids = arena_alloc(&p->arena, (size_t)f->n * 2 * sizeof *p->ids);
    for (int i = 0; i < f->n; i++) {
        if (r->op->json) { f->v[i].safe = true; continue; } // finished, with all of them inside: the server took the whole message (put_letter)
        const char *was = d->files.v[f->v[i].file].blob, *is = file_made(e, d, f->v[i].file, &f->v[i].safe);
        if (!is || !was || str_eq(was, is)) continue;
        if (f->v[i].mark) jmap_file_is(a, f->v[i].mark, is);
        bool dies = false; // a version that waits is without the file: this name goes with this version, and one that has it again after that has it from a new upload (558)
        for (int k = 0; k < a->ops.n && !dies; k++) {
            Rec *next = a->ops.v[k];
            if (next == r || next->key < r->key || !next->op->draft || !((r->draft_id && next->draft_id == r->draft_id) || (d->mark && str_eq(next->op->draft->mark, d->mark)))) continue;
            dies = true;
            for (int x = 0; x < next->op->draft->files.n; x++) {
                OutFile *o = &next->op->draft->files.v[x];
                if (!str_eq(o->blob, was) && !str_eq(o->blob, is)) continue; // is: all this comes for the second time
                if (str_eq(o->blob, was)) free(o->blob), o->blob = xstrdup(is), jmap_file_ours(a, o);
                dies = false;
            }
        } // saved together with "replaces", below
        pthread_mutex_lock(&a->mu); // and those that have only just come
        for (int k = 0; k < a->incoming.n && !dies; k++) {
            const Draft *next = a->incoming.v[k]->op->draft;
            if (!next || !d->mark || !str_eq(next->mark, d->mark)) continue;
            dies = true;
            for (int x = 0; x < next->files.n; x++) dies &= !str_eq(next->files.v[x].blob, was) && !str_eq(next->files.v[x].blob, is);
        }
        pthread_mutex_unlock(&a->mu);
        if (dies || !p) continue;
        p->ids[p->n++] = arena_strndup(&p->arena, was, strlen(was));
        p->ids[p->n++] = arena_strndup(&p->arena, is, strlen(is));
    }
    if (p) *news = p;
    jmap_db_commit(jmap_ops_db(), false); // jmap_file_is: else that lies in memory until the worker comes back from its next request, and meanwhile no letter counts as saved (jmap_db_kept)
}
static Net made_known(Acc *a, const Rec *r, const char *jid, Needs *f, Post **news) { // not NET_OK: nobody has said
    if (!f->n || !jid) return NET_OK;
    if (r->seen) { // it was read back a moment ago, and that answer says it (jmap_weigh)
        Arena arena = {0};
        const Json *e = json_parse(&arena, r->seen, strlen(r->seen));
        const bool is = e && str_eq(json_str(e, "id"), jid) && parts_said(e, "attachments") && parts_said(e, "htmlBody");
        if (is) made_read(a, r, e, f, news);
        arena_free(&arena);
        if (is) return NET_OK;
    }
    Req q;
    bool gone;
    jmap_req_start(&q, a->ses);
    const int c = files_ask(&q, &jid, 1);
    Net n = jmap_call(a, &q);
    const Json *e = n == NET_OK ? files_said(&q, c, jid, &gone) : NULL;
    if (n == NET_OK && !e && !gone) n = NET_LATER;
    if (e) made_read(a, r, e, f, news);
    jmap_req_free(&q);
    return n;
}
// The older versions, once the new one is known to have their files. What the server cannot do just now stays, and is tried again (jmap_litter_tidy). One that may be the only one with
// a file stays as well, and the next version of the letter looks for it (Rec.tidied)
static Net drop_copies(Acc *a, Rec *r, Needs *f) {
    Strs old = {0}, go = {0}, stay = {0}, later = {0}, refused = {0};
    const char *what = NULL;
    for (int i = 0; i < r->replaces.n; i++) if (!str_eq(r->replaces.v[i], r->email_jid) && *r->replaces.v[i] != '#' && !jmap_strs_has(&old, r->replaces.v[i])) jmap_strs_add(&old, r->replaces.v[i]);
    Net n = old.n ? letters_leave(a, r, &old, f, &go, &stay, &what) : NET_OK;
    // Under what names the new version has the files: whoever goes on with the letter needs that once the old ones are gone. One that has gone out is over
    if (n == NET_OK && go.n && f->n && r->op->type == OP_DRAFT && !disk_sure(r)) { jmap_strs_free(&old); jmap_strs_free(&go); jmap_strs_free(&stay); return NET_OK; }
    const bool deaf = n == NET_LATER && ++r->tries >= 6; // a server that never says it does not hold everything else up
    if (deaf) n = NET_OK;
    else if (n == NET_OK && go.n) n = drafts_destroy(a, &go, &later, &refused);
    if (stay.n) log_msg("draft: %d older versions stay, for %.60s may be nowhere else", stay.n, what);
    if (n == NET_OK) {
        for (int i = 0; i < later.n; i++) jmap_litter_add(a, later.v[i]);
        r->tidied |= go.n && !stay.n && !deaf;
    }
    jmap_strs_free(&old); jmap_strs_free(&go); jmap_strs_free(&stay); jmap_strs_free(&later); jmap_strs_free(&refused);
    return n;
}
static bool lost_blobs(const Json *e) { return str_eq(json_str(e, "type"), "blobNotFound") || (str_eq(json_str(e, "type"), "invalidProperties") && str_ifind(json_str(e, "description"), "blob")); }
static Net give_up(Acc *a, Rec *r, Net n, const char *why, bool passing) { // NET_OK: the op has ended
    if (n != NET_REFUSED) return n;
    if (passing && (++r->tries < 6 || (r->tried && r->op->type == OP_SEND))) return NET_LATER; // not "failed" while it may have gone out: the server is asked again first
    jmap_rec_failed(a, r, why);
    a->want |= 1u << T_EMAIL | 1u << T_BOX;
    return NET_OK;
}

atomic_int jmap_pause = 60, jmap_patience = 2 * 86400; // seconds: the first pause, and when to give up
static bool patient(const Rec *r) { return time(NULL) < MAX(r->made, r->send_at) + jmap_patience; }

// The server may forget an upload before the letter names it: it goes up again as long as we have it. When that does not help, a letter to be sent waits as for
// a server that wants a pause, FORGOTTEN times, from a minute to 15, together three quarters of an hour. Then it has failed, and says so; after a new start it may
// try as often again. A draft waits ever longer, up to an hour, as with any refusal; a copy for Sent is given up after six tries (588)
enum { FORGOTTEN = 6 };
// Cyrus refuses a file as a letter whose lines end as they do here on the disk, or that is none, though it is called so; James writes a letter anew that is a file. As bytes both take it as it is (1220)
static bool about_kind(const Json *bad) { // is it the type of a part that is refused?
    const Json *l = str_eq(json_str(bad, "type"), "invalidProperties") ? json_get(bad, "properties") : NULL;
    for (const Json *p = l && l->type == J_ARR ? l->child : NULL; p; p = p->next) if (p->type == J_STR) { const size_t n = strlen(p->str); if (n >= 5 && str_eq(p->str + n - 5, "/type")) return true; }
    return false;
}
static bool as_bytes(Acc *a, Rec *r, bool up, Net *n, char why[ERR_TEXT]) { // up: anew to the server as well, for James goes by the kind that was said when it went up
    Draft *d = r->op->draft;
    bool any = false;
    for (int i = 0; i < d->files.n && *n == NET_OK; i++) {
        OutFile *f = &d->files.v[i];
        if (!f->blob || !f->type || !(str_istarts(f->type, "message/") || str_istarts(f->type, "multipart/"))) continue;
        Buf b = {0};
        char *there = NULL;
        if (up && !jmap_download(a, a->http, f->blob, "letter.eml", "application/octet-stream", &b, why)) *n = NET_LATER;
        else if (up) *n = jmap_upload_bytes(a, a->line, b.p, b.n, "application/octet-stream", still_goes, &(Going){a, r}, &there, why);
        if (there) {
            char at[300];
            jmap_blob_key(a, NULL, there, at);
            jmap_cache_put(at, b.p, b.n); // should the server forget it
            free(f->blob), f->blob = there;
            jmap_file_ours(a, f);
        }
        buf_free(&b);
        if (*n != NET_OK) break;
        free(f->type), f->type = xstrdup("application/octet-stream");
        any = true;
    }
    return any;
}
static void unread(Rec *r, bool *passing, bool *limited) { if (r->op->type == OP_SEND) *limited = r->unread++ < FORGOTTEN; else *passing = true; } // the server does not say whether it has all of it: as when it forgets an upload
// Cyrus says that it has not made the letter, and one lies there all the same, without the part that it did not want. It is what came between the two states of that very answer, under our name:
// nobody else can have had it in his hands. Not found: then it stays
static void stray(Acc *a, Rec *r, const char *was, const char *is) {
    Req q;
    jmap_req_start(&q, a->ses);
    const int c = jmap_req_open(&q, CAP_MAIL, "Email/changes");
    jw_kstr(&q.w, "sinceState", was); jw_kint(&q.w, "maxChanges", MIN(50, a->ses->max_get));
    jmap_req_close(&q);
    const int g = jmap_req_open(&q, CAP_MAIL, "Email/get");
    jmap_req_ref(&q, "#ids", c, "Email/changes", "/created");
    jw_key(&q.w, "properties"); jw_raw(&q.w, "[\"id\",\"messageId\",\"keywords\"]");
    jmap_req_close(&q);
    const Net n = jmap_call(a, &q);
    const Json *res = n == NET_OK ? jmap_req_result(&q, c, "Email/changes") : NULL, *list = json_get(jmap_req_result(&q, g, "Email/get"), "list");
    const char *bare = r->message_id ? r->message_id + (*r->message_id == '<') : "";
    const size_t k = strcspn(bare, ">");
    for (const Json *e = res && str_eq(json_str(res, "newState"), is) && list ? list->child : NULL; e && k; e = e->next) {
        const Json *m = json_at(json_get(e, "messageId"), 0);
        if (m && m->type == J_STR && strlen(m->str) == k && !memcmp(m->str, bare, k) && is_draft(e) == 1 && json_str(e, "id")) jmap_litter_add(a, json_str(e, "id"));
    }
    jmap_req_free(&q);
}
// The one way on which a letter gets to the server, as a draft, to be sent, or into Sent: its id goes into r->email_jid
static const char BY_LISTS[] = "Xlists"; // this server takes textBody, htmlBody and attachments, and no bodyStructure
static Net put_letter(Acc *a, Rec *r, const Json *me, const char *box, char why[ERR_TEXT], bool *passing, bool *limited) {
    const OpType t = r->op->type;
    Piece one = {0};
    const char *raw = part_now(r, &one) ? one.msg : NULL, *key = t == OP_DRAFT ? "d" : "e", *method = raw ? "Email/import" : "Email/set";
    const int passes = t == OP_SEND ? 2 : 3;
    char *blob = NULL, no[20], yes[20];
    if (!may_go(r, why)) return NET_REFUSED;
    r->maybe |= r->late && (t == OP_DRAFT ? r->tried : t == OP_SEND ? r->drafted : r->tried_at > 0); // of an earlier run nobody knows
    const bool before = r->maybe; // and it was not found
    r->lost = false;
    snprintf(no, sizeof no, "notCreated/%s", key); snprintf(yes, sizeof yes, "created/%s", key);
    if (raw && t == OP_SEND && !disk_knows(a, r)) return NET_OK; // all of it is in there
    Net n = raw ? jmap_upload_bytes(a, a->line, raw, one.n, "message/rfc822", NULL, NULL, &blob, why) : NET_OK;
    for (int pass = 0; n == NET_OK && !r->email_jid && pass < passes && !jmap_withdrawn(a, r); pass++) {
        Order q;
        bool again = false;
        const bool had = r->drafted;
        if (t == OP_DRAFT) r->tried = true; else if (t == OP_SEND) r->drafted = true; else r->tried_at = time(NULL);
        if (t == OP_DRAFT) jmap_rec_save(a, r);
        else if (!disk_knows(a, r) && t == OP_SEND) { r->drafted = had; free(blob); return NET_OK; } // or a power cut could leave it there, and nobody here would remember it. A copy for Sent goes to nobody
        jmap_req_start(&q, a->ses);
        q.goes = words_go, q.user = &(Going){a, r};
        int e = jmap_order_open(&q, CAP_MAIL, method);
        jw_key(&q.w, raw ? "emails" : "create"); jw_obj(&q.w); jw_key(&q.w, key);
        if (raw) {
            jw_obj(&q.w);
            jw_kstr(&q.w, "blobId", blob);
            jw_key(&q.w, "mailboxIds"); jw_obj(&q.w); jw_kbool(&q.w, box, true); jw_end_obj(&q.w);
            jw_key(&q.w, "keywords"); jw_obj(&q.w); jw_kbool(&q.w, "$seen", true); if (t != OP_FILED) jw_kbool(&q.w, "$draft", true);
            if (r->part) { char name[40]; snprintf(name, sizeof name, PART_KEYWORD "%d", r->part); jw_kbool(&q.w, name, true); }
            jw_end_obj(&q.w);
            if (t == OP_FILED) went_at(&q.w, r);
            jw_end_obj(&q.w);
        } else letter(&q.w, r, me, box, jmap_db_has(a->store, BY_LISTS));
        jw_end_obj(&q.w);
        jmap_req_close(&q);
        n = jmap_order(a, &q);
        const Json *res = jmap_req_result(&q, e, method), *bad = json_path(res, no);
        const char *id = json_str(json_path(res, yes), "id"), *type = res ? json_str(bad, "type") : jmap_req_error(&q, e);
        if (id) r->email_jid = xstrdup(id), a->onward = true;
        const char *was = json_str(res, "oldState"), *is = json_str(res, "newState");
        if (bad && was && is && !str_eq(was, is)) stray(a, r, was, is);
        if (id && !raw) {
            bool whole;
            n = jmap_weigh(a, r, &whole, why);
            r->weighed = n == NET_OK && whole;
            if (n == NET_REFUSED) unread(r, passing, limited);
            if (n == NET_OK && !whole) { // it is not to lie there as if it were the letter. Then the other way, and no third one
                if (t == OP_FILED) jmap_litter_whole(a, r->email_jid); else jmap_litter_add(a, r->email_jid); // that one is no draft
                free(r->email_jid), r->email_jid = NULL;
                again = !jmap_db_has(a->store, BY_LISTS);
                if (again) jmap_db_put(a->store, BY_LISTS, "1", 1), pass = -1;
                else if (as_bytes(a, r, true, &n, why)) again = true, pass = -1;
                else if (n != NET_OK) {}
                else jmap_db_del(a->store, BY_LISTS), n = NET_REFUSED, *passing = false; // the next letter begins with the first way again
            }
        } else if (id) {}
        else if (n == NET_OK && !raw && about_kind(bad) && as_bytes(a, r, false, &n, why)) again = true, pass = -1;
        else if (n == NET_OK) {
            n = NET_REFUSED;
            if (t == OP_FILED) r->tried_at = 0; // it is known not to be there
            *passing = jmap_is_passing(type) || (!res && (t != OP_SEND || !type));
            *limited = str_eq(type, "rateLimit");
            const char *said = jmap_req_error_text(&q, e);
            if (bad) jmap_set_error_text(bad, why);
            else if (t == OP_DRAFT) snprintf(why, ERR_TEXT, tr("The draft was not saved: %.200s"), CLIP(text_or(said, tr("the server gave no reason")), 200));
            else snprintf(why, ERR_TEXT, tr("The server did not take the letter: %.200s"), CLIP(text_or(said, tr("it gave no reason")), 200));
            Net known = NET_OK;
            const bool last = pass == passes - 1, lost = lost_blobs(bad), ours = lost && (raw || bytes_here(a, r, bad));
            again = lost && (raw || ((!last || !ours) && files_again(a, r, bad, pass, ours, &known, why))) && !last; // at the last the names stay: by them the next try finds the bytes
            if (again) n = NET_OK;
            else if (ours && known == NET_OK) {
                log_msg("send: the server has lost what was uploaded for this letter, the %d. time", r->forgot + 1);
                snprintf(why, ERR_TEXT, "%s", tr("The server lost what was uploaded for this letter, several times. Try again later."));
                r->lost = true;
                a->onward = false; // an upload that is lost is no step further
                if (t == OP_SEND) *limited = r->forgot++ < FORGOTTEN; else *passing = true;
            }
            if (known != NET_OK) n = known;
            if (again && raw) { // the finished message goes up once more (571)
                free(blob);
                again = (n = jmap_upload_bytes(a, a->line, raw, one.n, "message/rfc822", NULL, NULL, &blob, why)) == NET_OK;
            }
            for (int i = 0; again && !raw && i < r->op->draft->files.n; i++) if ((n = file_up(a, r, i, why)) != NET_OK) again = false;
        } else memcpy(why, q.err, ERR_TEXT), r->maybe |= !q.not_done;
        jmap_req_free(&q);
        if (!again) break;
    }
    free(blob);
    if (r->email_jid && before && r->message_id && !r->outcome) { // the copies for Bcc have all the same name, and none may go before its time
        r->maybe = false;
        jmap_twin_add(a, r->message_id, r->email_jid);
        if (r->op->draft && r->op->draft->mark) jmap_set_del(&a->looked, r->op->draft->mark); // a newer version looks for the older ones once more
    }
    return n;
}
static const char *bare_mid(Arena *arena, const char *mid) { mid += *mid == '<'; return arena_strndup(arena, mid, strcspn(mid, ">")); }
// One part of the one and of the other, and whether their bytes are the same: by their name on the server, or brought here. NET_REFUSED: they cannot be had
static Net same_bytes(Acc *a, const Json *f, const Json *g, bool *same) {
    const char *x = json_str(f, "blobId"), *y = json_str(g, "blobId");
    char why[ERR_TEXT] = "";
    Buf b = {0}, c = {0};
    *same = x && y && str_eq(x, y);
    const bool here = !*same && x && y && jmap_download(a, a->http, x, "file", "application/octet-stream", &b, why) && jmap_download(a, a->http, y, "file", "application/octet-stream", &c, why);
    if (here) *same = b.n == c.n && !memcmp(b.p, c.p, b.n);
    else if (!*same) log_msg("send: a file of two drafts does not come: %s", why);
    buf_free(&b); buf_free(&c);
    return *same || here || !x || !y ? NET_OK : NET_LATER;
}
// The other one is deleted only when it says the same as ours, word for word, and its files are the same: somebody may have opened it elsewhere, and written on, or put another file into
// it. What it says can never change under its id, so that is asked once
static bool same_part(const Json *f, const Json *g) {
    static const char *const ITS[] = {"name", "type", "cid", "disposition"};
    for (int i = 0; i < COUNT(ITS); i++) if (!str_eq(json_str(f, ITS[i]), json_str(g, ITS[i]))) return false;
    return json_int(f, "size", -1) >= 0 && json_int(f, "size", -1) == json_int(g, "size", -2);
}
static bool its_words(const Json *e, const Json *part) { const char *id = json_str(part, "partId"); return id && json_get(json_get(e, "bodyValues"), id); } // they are compared themselves
static bool says_same(const Json *x, const Json *y) { // all but the bytes of the files
    static const char *const TOLD[] = {"subject", "from", "to", "cc", "bcc", "replyTo", "inReplyTo", "references", "textBody", "htmlBody", "attachments", "bodyValues"};
    for (int i = 0; i < COUNT(TOLD); i++) {
        const Json *l = json_get(x, TOLD[i]), *k = json_get(y, TOLD[i]);
        if (i >= 8 && i <= 10 && l && k && l->type == J_ARR && k->type == J_ARR) { // the number of a part is the server's affair, but for that of one whose words are there
            bool all = l->len == k->len;
            for (const Json *f = l->child, *g = k->child; all && f && g; f = f->next, g = g->next) all = same_part(f, g) && its_words(x, f) == its_words(y, g) && (!its_words(x, f) || str_eq(json_str(f, "partId"), json_str(g, "partId")));
            if (!all) return false;
            continue;
        }
        if (!l || !k || (i >= 8 && l->type != (i == 11 ? J_OBJ : J_ARR))) return false; // not said
        Buf a = {0}, b = {0};
        json_write(l, &a); json_write(k, &b);
        const bool same = a.n == b.n && !memcmp(a.p, b.p, a.n);
        buf_free(&a); buf_free(&b);
        if (!same) return false;
    }
    for (const Json *v = json_get(x, "bodyValues")->child; v; v = v->next) if (json_bool(v, "isTruncated", false)) return false;
    return true;
}
static Net twin_checked(Acc *a, const char *kept, const char *other, bool *same) {
    Req q;
    jmap_req_start(&q, a->ses);
    const int c = jmap_req_open(&q, CAP_MAIL, "Email/get");
    jw_key(&q.w, "ids"); jw_arr(&q.w); jw_str(&q.w, kept); jw_str(&q.w, other); jw_end_arr(&q.w);
    jw_key(&q.w, "properties"); jw_raw(&q.w, "[\"id\",\"subject\",\"from\",\"to\",\"cc\",\"bcc\",\"replyTo\",\"inReplyTo\",\"references\",\"textBody\",\"htmlBody\",\"attachments\",\"bodyValues\"]");
    jw_key(&q.w, "bodyProperties"); jw_raw(&q.w, "[\"partId\",\"blobId\",\"name\",\"type\",\"cid\",\"disposition\",\"size\"]");
    jw_kbool(&q.w, "fetchTextBodyValues", true); jw_kbool(&q.w, "fetchHTMLBodyValues", true);
    jmap_req_close(&q);
    Net n = jmap_call(a, &q);
    const Json *list = n == NET_OK ? json_get(jmap_req_result(&q, c, "Email/get"), "list") : NULL, *x = NULL, *y = NULL;
    for (const Json *e = list ? list->child : NULL; e; e = e->next) if (str_eq(json_str(e, "id"), kept)) x = e; else if (str_eq(json_str(e, "id"), other)) y = e;
    *same = x && y && says_same(x, y);
    for (int i = 0; i < 3 && *same; i++) {
        const char *in = (const char *[]){"textBody", "htmlBody", "attachments"}[i];
        for (const Json *f = json_get(x, in)->child, *g = json_get(y, in)->child; f && g && *same && n == NET_OK; f = f->next, g = g->next) if (!its_words(x, f)) n = same_bytes(a, f, g, same);
    }
    if (n == NET_OK && !*same) log_msg("send: the other one is not the same, or was changed elsewhere: it stays");
    jmap_req_free(&q);
    return n;
}
static const char *only_box(const Json *e) { // the one mailbox in which it lies; NULL: several, or nobody knows
    const Json *in = json_get(e, "mailboxIds");
    return in && in->type == J_OBJ && in->child && !in->child->next && in->child->type == J_BOOL && in->child->b ? in->child->key : NULL;
}
// In one of these mailboxes, or among all drafts (box NULL), the other one of any of them. A page of the newest; older: it may go on behind that, for both were made about the same time
static Net twins_page(Acc *a, Arena *arena, const char *box, const Json *kept, int *from, bool *older) {
    Req q;
    jmap_req_start(&q, a->ses);
    const int c = jmap_req_open(&q, CAP_MAIL, "Email/query");
    jw_key(&q.w, "filter"); jw_obj(&q.w); if (box) jw_kstr(&q.w, "inMailbox", box); else jw_kstr(&q.w, "hasKeyword", "$draft"); jw_end_obj(&q.w);
    jw_key(&q.w, "sort"); jw_raw(&q.w, "[{\"property\":\"receivedAt\",\"isAscending\":false}]");
    if (*from) jw_kint(&q.w, "position", *from);
    jw_kint(&q.w, "limit", MIN(100, a->ses->max_get));
    jmap_req_close(&q);
    const int g = jmap_req_open(&q, CAP_MAIL, "Email/get");
    jmap_req_ref(&q, "#ids", c, "Email/query", "/ids");
    jw_key(&q.w, "properties"); jw_raw(&q.w, "[\"id\",\"messageId\",\"mailboxIds\",\"keywords\",\"receivedAt\"]");
    jmap_req_close(&q);
    Net n = jmap_call(a, &q);
    const Json *list = n == NET_OK ? json_get(jmap_req_result(&q, g, "Email/get"), "list") : NULL, *found = n == NET_OK ? jmap_req_result(&q, c, "Email/query") : NULL;
    *older = jmap_page_full(found, MIN(100, a->ses->max_get));
    *from += *older ? json_get(found, "ids")->len : 0;
    i64 first = INT64_MAX;
    for (const Json *k = kept ? kept->child : NULL; k; k = k->next) first = MIN(first, time_parse_iso(text_or(json_str(k, "receivedAt"), "")));
    for (const Json *e = list && list->type == J_ARR ? list->child : NULL; e; e = e->next) { const i64 at = time_parse_iso(text_or(json_str(e, "receivedAt"), "")); if (at > 0 && at < first - 86400) *older = false; }
    for (const Json *e = list && list->type == J_ARR ? list->child : NULL; e && n == NET_OK; e = e->next) {
        const Json *m = json_at(json_get(e, "messageId"), 0);
        const char *jid = json_str(e, "id");
        const int draft = is_draft(e);
        if (!jid || !m || m->type != J_STR || draft < 0 || jmap_strs_has(&a->litter, jid) || part_of(json_get(e, "keywords"))) continue;
        for (const Json *k = kept ? kept->child : NULL; k; k = k->next) { // where that one is gone, or has another name by now, nothing is deleted: the other may be the only one
            const Json *name = json_at(json_get(k, "messageId"), 0);
            bool due = false, same = false;
            Twin *t = NULL;
            for (int i = 0; i < a->twins.n && !due; i++) t = &a->twins.v[i], due = str_eq(t->kept, json_str(k, "id")) && str_eq(bare_mid(arena, t->mid), m->str);
            if (!due || !name || name->type != J_STR || !str_eq(name->str, m->str) || str_eq(jid, json_str(k, "id"))) continue;
            const bool beside = !draft && box && is_draft(k) == 0 && only_box(e) && str_eq(only_box(e), only_box(k)); // twice in Sent; one that came to us from ourselves lies elsewhere
            if ((draft || beside) && (n = twin_checked(a, json_str(k, "id"), jid, &same)) == NET_OK) { if (!same) t->over = true; else if (draft) jmap_litter_add(a, jid); else jmap_litter_whole(a, jid); }
            break;
        }
    }
    jmap_req_free(&q);
    return n == NET_REFUSED ? NET_OK : n;
}
static Net twins_in(Acc *a, Arena *arena, const char *box, const Json *kept) {
    enum { PAGES = 100 };
    Net n = NET_OK;
    bool older = true;
    for (int i = 0, from = 0; i < PAGES && older && n == NET_OK; i++) n = twins_page(a, arena, box, kept, &from, &older);
    return n;
}
static bool came_finished(const Rec *r) { const Draft *d = r->op->draft; return r->op->type != OP_DRAFT && (r->op->json || (d && (d->sign || d->encrypt))); } // it went up as it is, signed or encrypted, and is not compared with the words of the draft, also where the finished one is lost here
static Net made_sure(Acc *a, Rec *r, const Json *me, const char *box, char why[ERR_TEXT], bool *passing, bool *limited) { // an earlier try has made it, and the answer to that, or to the look at it, was lost
    bool whole;
    if (!r->email_jid || r->weighed || came_finished(r)) return NET_OK; // a finished message goes up as it is
    Net n = jmap_weigh(a, r, &whole, why);
    if (n == NET_REFUSED) unread(r, passing, limited);
    if (n != NET_OK) return n;
    r->weighed = whole;
    if (whole) return NET_OK;
    jmap_litter_add(a, r->email_jid);
    free(r->email_jid), r->email_jid = NULL;
    return put_letter(a, r, me, box, why, passing, limited);
}
atomic_int jmap_twin_in = 5000; // ms, until the first look
Net jmap_twins_look(Acc *a) {
    enum { LONG = 86400, SELDOM = 4 * 3600 }; // after 5, 25, 105 s and so on, and in the end every four hours, for a day: an index may be rebuilt at night (1143)
    jmap_twins_adopt(a);
    bool any = false;
    for (int i = 0; i < a->twins.n; i++) any |= a->twins.v[i].at <= now_s();
    if (!any) return NET_OK;
    Arena arena = {0};
    Strs ids = {0}, boxes = {0};
    for (int i = 0; i < a->twins.n && ids.n < a->ses->max_get; i++) if (a->twins.v[i].at <= now_s() + 5) jmap_strs_add(&ids, a->twins.v[i].kept); // all of them in one go
    Req q;
    jmap_req_start(&q, a->ses);
    const int c = jmap_req_get(&q, CAP_MAIL, "Email", (const char *const *)ids.v, ids.n, "[\"id\",\"messageId\",\"mailboxIds\",\"keywords\",\"receivedAt\"]");
    Net n = jmap_call(a, &q);
    const Json *kept = n == NET_OK ? json_get(jmap_req_result(&q, c, "Email/get"), "list") : NULL;
    if (kept && kept->child) n = twins_in(a, &arena, NULL, kept);
    for (const Json *k = kept ? kept->child : NULL; k && n == NET_OK; k = k->next) {
        const char *in = only_box(k);
        if (is_draft(k) || !in || jmap_strs_has(&boxes, in)) continue;
        jmap_strs_add(&boxes, in);
        n = twins_in(a, &arena, in, kept);
    }
    for (int i = a->twins.n; i-- > 0;) {
        Twin *t = &a->twins.v[i];
        if (!jmap_strs_has(&ids, t->kept)) continue;
        if (n != NET_OK && n != NET_REFUSED) { t->at = now_s() + 6 * jmap_twin_in / 1000.; continue; } // nobody knows: this one waits, and nothing else
        bool there = !kept; // no answer to that: another time
        for (const Json *k = kept ? kept->child : NULL; k && !there; k = k->next) there = str_eq(json_str(k, "id"), t->kept);
        t->turn++;
        t->at = now_s() + MIN(jmap_twin_in / 1000. * (1 << 2 * MIN(t->turn, 8)), SELDOM);
        if (!there || t->over || time(NULL) - t->since >= LONG) jmap_twin_gone(a, i);
    }
    jmap_req_free(&q);
    jmap_strs_free(&ids); jmap_strs_free(&boxes);
    arena_free(&arena);
    return n == NET_REFUSED ? NET_OK : n;
}

// ── Drafts ──────────────────────────────────────────────────────
// Refused, for whatever reason. The words are the person's and may be nowhere else: the op stays, also over a restart, and is
// tried again, ever more seldom, until it is saved, a newer version takes its place, or the letter is thrown away
static void stays(Acc *a, Rec *r, const char *why, bool passing) {
    if (jmap_thrown_away(a, r)) return;
    log_msg("draft: refused, it waits: %s", why);
    bool news = !str_eq(r->bad, why) && !(passing && !r->pauses); // the first time it may be over in a moment
    if (news) { free(r->bad); r->bad = xstrdup(why); }
    r->tries = 0;
    r->again = time(NULL) + MAX(MIN((i64)MAX(jmap_pause / 6, 1) << 2 * MIN(r->pauses, 5), 3600), r->full ? jmap_pause * 5 : 0); // a file goes up anew each time, and quotas are by the hour
    r->pauses++;
    jmap_rec_save(a, r);
    a->want |= 1u << T_EMAIL | 1u << T_BOX; // the mailbox may be another one by now
    if (news) jmap_post_draft(a, r->op->temp, DRAFT_REFUSED, why);
}
Net jmap_run_draft(Acc *a, Rec *r) {
    Arena arena = {0};
    const Json *me = NULL;
    char why[ERR_TEXT] = "", *box = NULL;
    bool passing = false, limited = false, still;
    if (!r->op->draft) { jmap_rec_failed(a, r, tr("This draft is empty.")); return NET_OK; }
    if (!may_go(r, why)) { jmap_rec_failed(a, r, why); return NET_OK; }
    Net n = NET_OK;
    if (r->tried && !r->email_jid) n = find_letter(a, r, &still);
    if (n == NET_OK) n = make_ready(a, r, &arena, &me, why);
    if (n == NET_REFUSED && !me) passing = !a->known[T_IDENTITY].n; // the server has not even said who may write: most often it has no time, and that is over in a moment
    if (n == NET_OK) n = jmap_box_resolve(a, "#drafts", &box, why);
    if (jmap_withdrawn(a, r)) { free(box); arena_free(&arena); return NET_OK; } // it leaves the queue in the next round
    if (n == NET_OK && !r->email_jid) n = put_letter(a, r, me, box, why, &passing, &limited);
    if (n == NET_OK) n = made_sure(a, r, me, box, why, &passing, &limited);
    if (!r->email_jid && jmap_withdrawn(a, r)) { free(box); arena_free(&arena); return NET_OK; }
    if (r->email_jid && r->weighed) { // the older version stays until then
        jmap_rec_save(a, r); // from here on it is only tidying up
        if (jmap_withdrawn(a, r)) { free(box); arena_free(&arena); return NET_OK; } // and this one goes again, unseen
        Needs files = {0};
        Post *news = NULL;
        needs_of(r, false, &files);
        n = made_known(a, r, r->email_jid, &files, &news);
        if (n == NET_LATER && ++r->tries >= 6) n = NET_OK; // a server that never says it does not hold everything else up: then nobody knows the names, nothing is taken for them, and the older versions stay
        if (n == NET_OK) n = drop_copies(a, r, &files);
        needs_free(&files);
        if (n == NET_OK && waits(r)) { if (news) jmap_post_drop(news); free(box); arena_free(&arena); return NET_OK; }
        if (n == NET_OK) n = jmap_sync_fetch_full(a, (const char *const[]){r->email_jid}, 1, false);
        if (n != NET_OK && n != NET_REFUSED && news) jmap_post_drop(news), news = NULL; // all this comes again
        if (n == NET_OK || n == NET_REFUSED) {
            if (news) jmap_post_send(news);
            char ref[40], *jid = r->email_jid;
            r->email_jid = NULL;
            int id = r->draft_id, temp = r->op->temp > 0 ? r->op->temp : id;
            snprintf(ref, sizeof ref, "#draft%d", id);
            if (id) jmap_ref_set(a, ref, jid);
            const char *mark = r->op->draft->mark;
            if (mark) { snprintf(ref, sizeof ref, "#%s", mark); jmap_ref_set(a, ref, jid); }
            for (int i = 0; i < a->ops.n; i++) { // the versions that come after this one replace it, also after a restart
                Rec *next = a->ops.v[i];
                if (next == r || !next->op->draft || !((id && next->draft_id == id) || (mark && str_eq(next->op->draft->mark, mark)))) continue;
                jmap_strs_add(&next->replaces, jid);
                jmap_rec_save(a, next);
            }
            a->want |= 1u << T_EMAIL | 1u << T_BOX;
            jmap_post_made(a, "Draft", temp, jid);
            for (int i = 0; i < r->op->draft->files.n; i++) {
                const OutFile *f = &r->op->draft->files.v[i];
                if (f->progress >= 0) continue;
                snprintf(why, sizeof why, tr("The attachment %.120s is no longer there. Attach it again."), CLIP(text_or(f->name, ""), 120));
                jmap_post_draft(a, temp, DRAFT_LACKS, why);
                break;
            }
            jmap_rec_done(a, r);
            free(jid);
            n = NET_OK;
            r = NULL;
        }
    }
    free(box);
    arena_free(&arena);
    if (!r || n != NET_REFUSED) return n;
    stays(a, r, why, passing);
    return NET_OK;
}

// Encrypt was switched on, or the letter moved to another account: no version of the draft may stay here. Only what still is
// a draft is destroyed. One whose answer never came is looked for, more than once: the server may still be at it
// The server does not delete it now, or will not at all. It is told, once in each run, and tried for ever: the words of a letter that is encrypted lie there in
// the open. The person may do it, too; then it is seen that it is gone, and what was told is taken back (550)
enum { LOOKS = 3, STUCK = LOOKS + 1 }; // Rec.pauses of an OP_WITHDRAW
static int words_here(Rec *r);
char *jmap_open_copy(Rec *r) { // what is said of it. Nobody is told to delete what may be the only one that has the words (words_here) or a file (Need.copy): the same as decides whether the program may (jmap_run_withdraw)
    const Op *o = r->op;
    Needs files = {0};
    Buf b = {0};
    const bool told = needs_read(o, &files);
    const char *lacks = told ? NULL : "";
    for (int i = 0; i < files.n && !lacks; i++) if (!jmap_kept_has(files.v[i].copy)) lacks = files.v[i].name;
    if (told && words_here(r) != 1) buf_str(&b, tr("An unencrypted copy of this draft is still in Drafts, and it may be all that there is of this letter. Look at it there before you delete it."));
    else if (!lacks) buf_str(&b, tr("An unencrypted copy of this draft could not be removed from the server. Delete it in Drafts."));
    else if (*lacks) buf_fmt(&b, tr("An unencrypted copy of this draft is still on the server, and “%.120s” may be nowhere else. Save that file first, then delete the draft in Drafts."), CLIP(lacks, 120));
    else buf_str(&b, tr("An unencrypted copy of this draft is still on the server, and its files may be nowhere else. Save them first, then delete the draft in Drafts."));
    needs_free(&files);
    return b.p;
}
static void open_gone(Acc *a, const char *said) {
    Post *p = jmap_post_new(a, jmap_run_unsaid);
    p->a = arena_strndup(&p->arena, said, strlen(said));
    jmap_post_send(p);
}
// May the letter go on without what the server has of it? Its words as well are on this disk by then. 1: yes; 0: not yet; below 0: an earlier run ended before it was written down, and
// the draft is all that there is of it
atomic_int jmap_letter_wait = 60; // seconds, for the letters of the last run to come back
static int words_here(Rec *r) {
    char letter[17];
    int rev;
    if (!r->waits) r->waits = time(NULL);
    if (sscanf(r->op->remove[0], "+%16[0-9a-f] %d", letter, &rev) != 2) return 1;
    const int kept = jmap_letter_kept(letter);
    return kept && (r->late || kept >= rev) ? 1 : r->late && time(NULL) - r->waits > jmap_letter_wait ? -1 : 0;
}
Net jmap_run_withdraw(Acc *a, Rec *r) {
    Op *o = r->op;
    char ref[40], *last;
    jmap_refs_in(a, r);
    snprintf(ref, sizeof ref, "#draft%d", r->draft_id);
    if (r->draft_id && (last = jmap_ref_find(a, ref))) {
        op_word(o, &o->jids, &o->n, last);
        free(last);
        jmap_ref_set(a, ref, NULL);
        jmap_rec_save(a, r);
    }
    Strs ids = {0};
    int missing = 0;
    bool more = false, others = false, here_too = false; // others: open versions with words that are not here. Nobody but the person may delete them
    Net n = NET_OK;
    for (int i = 0; i < o->n; i++) if (*o->jids[i] != '#') jmap_strs_add(&ids, o->jids[i]);
    for (int i = 0; i < o->n_add && n == NET_OK; i++) {
        Rec lost = {.message_id = o->add[i]};
        bool still = true;
        n = find_letter(a, &lost, &still);
        if (n == NET_OK && !lost.email_jid) { // not among the newest: then among all of them
            const char *bare = o->add[i] + (*o->add[i] == '<');
            char *name = xstrndup(bare, strcspn(bare, ">"));
            Strs there = {0};
            n = drafts_seen(a, NULL, name, 0, &there, NULL, NULL, NULL);
            for (int k = 0; k < there.n; k++) jmap_strs_add(&ids, there.v[k]);
            missing += !there.n;
            jmap_strs_free(&there), free(name);
        } else if (lost.email_jid) jmap_strs_add(&ids, lost.email_jid); // a second one of the same name is dealt with (jmap_litter_add)
        free(lost.email_jid);
    }
    if (o->name && n == NET_OK) {
        Strs theirs = {0};
        n = find_marked(a, o->name, r->key, &ids, &theirs, &here_too, NULL);
        for (int i = 0; i < theirs.n; i++) {
            bool meant = false; // the one that was opened here
            for (int k = 0; k < o->n; k++) meant |= str_eq(o->jids[k], theirs.v[i]);
            others |= !meant;
        }
        jmap_strs_free(&theirs);
        more = true; // before a crash one may have been sent that the server is still at: it is looked again
    }
    Req q;
    Strs gone = {0};
    for (int at = 0; at < ids.n && n == NET_OK; at += a->ses->max_get) { // there may be more versions than the server lets us ask for at once
        jmap_req_start(&q, a->ses);
        int c = jmap_req_get(&q, CAP_MAIL, "Email", (const char *const *)ids.v + at, MIN(ids.n - at, a->ses->max_get), "[\"id\",\"keywords\"]");
        n = jmap_call(a, &q);
        const Json *res = n == NET_OK ? jmap_req_result(&q, c, "Email/get") : NULL;
        for (int i = at; i < MIN(at + a->ses->max_get, ids.n) && n == NET_OK; i++) { // each of them is there, or the server says that it is not: else nothing is known, and nothing is over because of it
            const Json *e = json_get(res, "list") ? json_get(res, "list")->child : NULL;
            while (e && !str_eq(json_str(e, "id"), ids.v[i])) e = e->next;
            if (e ? !words_said(e) : !jmap_said_gone(res, ids.v[i])) n = NET_LATER;
            else if (e && json_bool(json_get(e, "keywords"), "$draft", false)) jmap_strs_add(&gone, ids.v[i]);
        }
        jmap_req_free(&q);
    }
    bool nobody = false; // the letter that was to go on is nowhere here
    if (n == NET_OK && gone.n) {
        Strs go = {0}, stay = {0}, later = {0}, refused = {0};
        Needs files = {0};
        const bool told = needs_read(o, &files), whole = o->n_remove && *o->remove[0] == '-'; // whole: the letter does not go on, and nobody needs any of it
        const char *what = NULL;
        n = told ? letters_leave(a, r, &gone, &files, &go, &stay, &what) : files_none(a, &gone, &go, &stay);
        if (n == NET_OK && go.n && told && !whole) {
            const int is = words_here(r);
            if (!is) r->again = time(NULL) + 1; // the order is on the disk, and the letter is not yet: it has to come first
            else if (is < 0) log_msg("draft: the letter that was to go on without it is not here: it stays"), nobody = true, n = NET_LATER; // that is said, and it is asked again: the letter may still come
        }
        if (n == NET_OK && waits(r)) { needs_free(&files); jmap_strs_free(&go); jmap_strs_free(&stay); jmap_strs_free(&ids); jmap_strs_free(&gone); return NET_OK; }
        if (n == NET_OK && go.n) n = drafts_destroy(a, &go, &later, &refused); // looked at once more: the files may have taken long
        if (stay.n) log_msg("draft: the open one stays on the server, for %.60s is not here", text_or(what, "a file of it"));
        if (n == NET_OK && (later.n || refused.n || stay.n)) n = NET_LATER;
        needs_free(&files);
        jmap_strs_free(&go); jmap_strs_free(&stay); jmap_strs_free(&later); jmap_strs_free(&refused);
    }
    jmap_strs_free(&ids); jmap_strs_free(&gone);
    const bool stuck = r->pauses >= STUCK;
    if (n == NET_LATER && !stuck && !nobody && ++r->tries < 6) return n;
    if (n == NET_LATER || n == NET_REFUSED) {
        r->pauses = STUCK;
        if (nobody) a->want |= 1u << T_EMAIL | 1u << T_BOX; // it is to be seen again
        r->again = time(NULL) + MIN(30ll << MIN(r->asked, 4), 300);
        Rec *f = NULL;
        if (!r->asked++) {
            f = xcalloc(1, sizeof *f);
            f->op = op_new(OP_WITHDRAW, a->id);
            f->op->temp = o->temp;
            memcpy(f->whose, r->whose, sizeof f->whose);
            f->uid = f->key = jmap_key_now();
            f->own = true;
            f->refusal = jmap_open_copy(r);
            free(r->bad), r->bad = xstrdup(f->refusal);
        }
        if (f) jmap_refusal_tell(a, f, r), jmap_post_done(a, r->uid); else jmap_rec_save(a, r); // nobody waits for the later ones
        return NET_OK;
    }
    if (n != NET_OK) return n;
    if (stuck) { if (r->bad) open_gone(a, r->bad); r->pauses = 0; } // and on as if nothing had been
    r->tries = 0; // a look that succeeded ends the count, or one error at the next would bring the word (568)
    if ((!missing && !more) || r->pauses >= LOOKS) { jmap_rec_done(a, r); return NET_OK; }
    Rec *f = NULL;
    if (others && !r->some && (!missing || r->pauses)) { // said once
        const char *why = here_too ? tr("Another version of this letter is in Drafts, unencrypted. Look at it there, and delete it.")
                                   : tr("This letter was also written on another computer, and what was saved there is in Drafts, unencrypted. Look at it there, and delete it.");
        f = xcalloc(1, sizeof *f);
        f->op = op_new(OP_WITHDRAW, a->id);
        f->op->temp = o->temp;
        memcpy(f->whose, r->whose, sizeof f->whose);
        f->uid = f->key = jmap_key_now();
        f->own = true;
        f->refusal = xstrdup(why);
        r->some = true;
    } else if (!missing || r->pauses) jmap_post_done(a, r->uid); // nobody waits for the later looks. One that is known to have been on its way is looked for twice
    r->again = time(NULL) + ((i64)5 << 2 * r->pauses++);
    if (f) jmap_refusal_tell(a, f, r), jmap_post_done(a, r->uid); else jmap_rec_save(a, r);
    return NET_OK;
}

// ── To whom ─────────────────────────────────────────────────────
// Only the letter says to whom it goes, as the person wrote it. What a server says about a letter marks addresses of that list, and no address is ever taken from it
static char *address_plain(const char *who) { // as two of them are compared: without brackets and spaces, the domain as the network wants it, and capitals do not count
    Buf low = {0};
    buf_add(&low, "", 0);
    for (const char *s = who ? who : "", *end = s + strlen(s); s < end;) { char c[8] = ""; utf8_put(c, cp_lower(utf8_next(&s, end))); buf_str(&low, c); }
    char *is = mime_wire_address(low.p);
    buf_free(&low);
    return is;
}
static int address_at(const Strs *in, const char *who) {
    char *is = address_plain(who);
    int at = -1;
    for (int i = 0; i < in->n && at < 0; i++) { char *x = address_plain(in->v[i]); if (*x && str_eq(x, is)) at = i; free(x); }
    free(is);
    return at;
}
static void whom(const Rec *r, Strs *to) { // whom this submission is for: each once, and where the others have it already only those that are left
    const Draft *d = r->op->draft;
    const Addrs *lists[] = {&d->to, &d->cc, &d->bcc};
    Strs all = {0};
    Piece one;
    char *who;
    if (whom_lost(r)) return; // send_one does not let it come so far
    const bool named = part_now(r, &one) && one.to_n;
    for (int i = 0; named && (who = part_to(&one, i)); i++) { jmap_strs_add(&all, who); free(who); }
    for (int l = 0; l < COUNT(lists) && !named; l++) for (int i = 0; i < lists[l]->n; i++) if (lists[l]->v[i].email && *lists[l]->v[i].email) jmap_strs_add(&all, lists[l]->v[i].email);
    for (int i = 0; i < all.n; i++) if (address_at(to, all.v[i]) < 0 && (!r->left.n || address_at(&r->left, all.v[i]) >= 0)) jmap_strs_add(to, all.v[i]);
    jmap_strs_free(&all);
}
static void name_all(const Strs *v, size_t most, char *out, size_t n) { // "ana@x.ge, beka@x.ge (and 2 more)"
    size_t k = 0;
    int i = 0;
    *out = 0;
    for (; i < v->n && (!i || (k + strlen(v->v[i]) + 2 < most)); i++) k += (size_t)snprintf(out + k, n - k, "%s%.100s", i ? ", " : "", CLIP(v->v[i], 100));
    if (i < v->n) snprintf(out + k, n - k, tr(" (and %d more)"), v->n - i);
}
// A submission can be accepted and yet go to nobody: the refusals are in its deliveryStatus. Some are only put off: "452 4.4.5 Rate limit exceeded, try again later", and the server
// does nothing more about them. Only these may get it once more, and only where the whole report can be understood: an address that nobody has given, or something that is no status,
// and nobody knows what it says about the others either. Whom it does not mention, or says two things about, is not known: he never gets it again by himself, and is named
typedef struct { Strs no, again, unsaid; int of, yes; bool odd; char why[ERR_TEXT]; } Report; // no: refused. yes: so many have it for certain
static void report_free(Report *is) { jmap_strs_free(&is->no); jmap_strs_free(&is->again); jmap_strs_free(&is->unsaid); *is = (Report){0}; }
static void report_read(const Strs *to, const Json *status, bool again, Report *is) { // again: else whoever is put off counts as refused
    enum { NOTHING, HAS, YES, NO, LATER, UNCLEAR };
    u8 *how = xcalloc((size_t)to->n + 1, 1);
    const char **said = xcalloc((size_t)to->n + 1, sizeof *said), *reason = NULL;
    *is = (Report){.of = to->n};
    const bool none = !status || status->type == J_NULL || (status->type == J_OBJ && !status->child); // it says nothing about the way of a letter: that it has taken it has to do
    is->odd = !none && status->type != J_OBJ;
    for (const Json *d = !none && !is->odd ? status->child : NULL; d; d = d->next) {
        const int at = address_at(to, d->key);
        const char *reply = json_str(d, "smtpReply"), *state = json_str(d, "delivered");
        const bool gone = str_eq(state, "queued") || str_eq(state, "yes"), known = gone || str_eq(state, "no") || str_eq(state, "unknown");
        if (at < 0) { log_msg("send: the server speaks of somebody to whom this letter does not go"); is->odd = true; continue; }
        // "queued" with a 4xx reply is still on its way: calling that refused would make people send it twice
        u8 now = reply && *reply == '5' && !gone ? NO : !known ? UNCLEAR : gone ? str_eq(state, "yes") ? YES : HAS : !str_eq(state, "no") ? HAS : reply && *reply == '4' ? LATER : reply && *reply == '2' ? UNCLEAR : NO;
        if (d->type != J_OBJ || (how[at] && how[at] != now)) now = UNCLEAR;
        is->odd |= now == UNCLEAR;
        how[at] = now, said[at] = reply;
    }
    for (int i = 0; i < to->n; i++) {
        if (none) continue;
        if (how[i] == LATER) how[i] = !again ? NO : is->odd ? UNCLEAR : LATER;
        if (how[i] == NO) jmap_strs_add(&is->no, to->v[i]), reason = reason ? reason : said[i];
        else if (how[i] == LATER) jmap_strs_add(&is->again, to->v[i]);
        else if (how[i] == YES) is->yes++;
        else if (how[i] != HAS) jmap_strs_add(&is->unsaid, to->v[i]);
    }
    if (is->no.n) {
        char who[400];
        name_all(&is->no, 280, who, sizeof who);
        if (reason) reason += strspn(reason, "0123456789. "); // "550 5.1.2 Mailbox does not exist."
        snprintf(is->why, ERR_TEXT, tr("It did not go to %.300s: %s"), who, CLIP_SAID(text_or(reason, tr("the server refused the address")), 400));
    }
    free(how); free(said);
}
static void whom_reported(const Json *status, Strs *to) { // where nobody here knows any more to whom it went: only for what is said about it, nothing goes to any of these
    for (const Json *d = status && status->type == J_OBJ ? status->child : NULL; d; d = d->next) if (address_at(to, d->key) < 0) jmap_strs_add(to, d->key);
}
static void unsaid_say(const Strs *who, char out[ERR_TEXT]) {
    char names[400];
    name_all(who, 280, names, sizeof names);
    snprintf(out, ERR_TEXT, tr("The server does not say whether it reached %.300s. Ask whether it came before you send it again."), names);
}

// ── Letters the server holds ────────────────────────────────────
static void held_save(Acc *a, const Held *h) {
    char key[600];
    JW w = {0};
    jw_obj(&w); jw_kstr(&w, "id", h->id); jw_kint(&w, "temp", h->temp); jw_kint(&w, "at", h->at); jw_end_obj(&w);
    snprintf(key, sizeof key, "U%.590s", h->email);
    jmap_db_put(a->store, key, w.b.p, w.b.n);
    buf_free(&w.b);
}
// Which one of the outbox it is stands with the ops, not only in the store: that one is a memory of the server, and may be lost, by a power cut or as a whole. Then "Take back"
// would find nothing, and the letter would go at its time (591)
static void held_key(const Acc *a, const char *email, char out[600]) { snprintf(out, 600, "op-held/%d/%.500s", a->id, email); }
static void held_note(const Acc *a, const Held *h) {
    char key[600];
    JW w = {0};
    jw_obj(&w); jw_kstr(&w, "id", h->id); jw_kint(&w, "temp", h->temp); jw_kint(&w, "at", h->at); if (h->mid) jw_kstr(&w, "mid", h->mid); if (h->to) jw_kstr(&w, "to", h->to); if (h->doubt) jw_kbool(&w, "doubt", true); jw_end_obj(&w);
    held_key(a, h->email, key);
    jmap_db_put(jmap_ops_db(), key, w.b.p, w.b.n);
    buf_free(&w.b);
}
static double held_when(i64 at) { return now_s() + (double)MAX(at - (i64)time(NULL), 0) + 3; } // give the server a moment
static void held_add(Acc *a, const char *email, const char *id, int temp, i64 at, const char *mid) {
    vec_push(&a->held, ((Held){xstrdup(email), xstrdup(id), temp, at, held_when(at), mid ? xstrdup(mid) : NULL}));
}
static void held_remove(Acc *a, int i) {
    char key[600];
    snprintf(key, sizeof key, "U%.590s", a->held.v[i].email);
    jmap_db_del(a->store, key);
    held_key(a, a->held.v[i].email, key);
    jmap_db_del(jmap_ops_db(), key); // with the next op that is written or forgotten
    free(a->held.v[i].email);
    free(a->held.v[i].id);
    free(a->held.v[i].mid);
    free(a->held.v[i].to);
    vec_del(&a->held, i);
}
void jmap_held_load(Acc *a, const char *email, const char *json, size_t n) {
    Arena arena = {0};
    const Json *j = json_parse(&arena, json, n);
    if (json_str(j, "id") && !jmap_held_at(a, email)) held_add(a, email, json_str(j, "id"), (int)json_int(j, "temp", 0), json_int(j, "at", 0), NULL);
    arena_free(&arena);
}
i64 jmap_held_at(const Acc *a, const char *email) {
    for (int i = 0; i < a->held.n; i++) if (str_eq(a->held.v[i].email, email)) return a->held.v[i].at;
    return 0;
}
void jmap_held_known(Acc *a) {
    Vec(Held) late = {0};
    pthread_mutex_lock(&a->mu);
    for (int i = 0; i < a->held_late.n; i++) vec_push(&late, a->held_late.v[i]);
    a->held_late.n = 0;
    pthread_mutex_unlock(&a->mu);
    for (int i = 0; i < late.n; i++) {
        Held *h = &late.v[i];
        int at = -1;
        for (int k = 0; k < a->held.n; k++) if (str_eq(a->held.v[k].email, h->email)) at = k;
        if (at >= 0) { Held *k = &a->held.v[at]; k->temp = h->temp; if (h->mid) free(k->mid), k->mid = xstrdup(h->mid); } else held_add(a, h->email, h->id, h->temp, h->at, h->mid), at = a->held.n - 1;
        if (h->to) free(a->held.v[at].to), a->held.v[at].to = xstrdup(h->to);
        a->held.v[at].doubt |= h->doubt;
        free(h->email); free(h->id); free(h->mid); free(h->to);
    }
    vec_free(&late);
    if (a->held_read || jmap_db_in_memory(jmap_ops_db())) return;
    a->held_read = true;
    for (int i = 0; i < a->held.n; i++) { // scheduled by an earlier version of the program
        char key[600];
        held_key(a, a->held.v[i].email, key);
        if (a->held.v[i].temp && !jmap_db_has(jmap_ops_db(), key)) held_note(a, &a->held.v[i]), jmap_db_commit(jmap_ops_db(), false);
    }
}
void jmap_held_adopt(Acc *a, const Json *s) { // scheduled by another program, or before our memory was lost
    const char *id = json_str(s, "id"), *email = json_str(s, "emailId");
    i64 at = time_parse_iso(json_str(s, "sendAt"));
    jmap_held_known(a);
    if (!id || !email || at <= time(NULL) || jmap_held_at(a, email) || !str_eq(json_str(s, "undoStatus"), "pending")) return;
    held_add(a, email, id, 0, at, NULL);
    held_save(a, &a->held.v[a->held.n - 1]);
    if (jmap_set_has(&a->known[T_EMAIL], email)) jmap_sync_refresh(a, &email, 1);
}
void jmap_held_only(Acc *a, const Set *orders) { // one of ours (temp) is dealt with at its time, for somebody has to hear of it (jmap_held_check)
    for (int i = a->held.n; i-- > 0;) {
        const Held *h = &a->held.v[i];
        if (h->temp || h->at <= time(NULL) || jmap_set_has(orders, h->id)) continue;
        char *email = xstrdup(h->email);
        held_remove(a, i);
        if (jmap_set_has(&a->known[T_EMAIL], email)) jmap_sync_refresh(a, &(const char *){email}, 1);
        free(email);
    }
}
static void from_to(JW *w, const char *from, const char *to) { // a letter of ours, which lies in this one mailbox
    char key[600];
    if (jmap_digits(from) || jmap_digits(to)) { jw_key(w, "mailboxIds"); jw_obj(w); jw_kbool(w, to, true); jw_end_obj(w); return; }
    snprintf(key, sizeof key, "mailboxIds/%.500s", from); jw_key(w, key); jw_null(w);
    snprintf(key, sizeof key, "mailboxIds/%.500s", to); jw_kbool(w, key, true);
}
static Net move_letter(Acc *a, const char *email, const char *from, const char *to) {
    char why[ERR_TEXT], *x = NULL, *y = NULL;
    Net n = jmap_box_resolve(a, from, &x, why);
    if (n == NET_OK) n = jmap_box_resolve(a, to, &y, why);
    if (n == NET_OK) {
        Order q;
        jmap_req_start(&q, a->ses);
        int c = jmap_order_open(&q, CAP_MAIL, "Email/set");
        jw_key(&q.w, "update"); jw_obj(&q.w); jw_key(&q.w, email); jw_obj(&q.w);
        from_to(&q.w, x, y);
        if (str_eq(to, "#drafts")) jw_kbool(&q.w, "keywords/$draft", true);
        else if (str_eq(to, "#sent")) jw_key(&q.w, "keywords/$draft"), jw_null(&q.w);
        jw_end_obj(&q.w); jw_end_obj(&q.w);
        jmap_req_close(&q);
        n = jmap_order(a, &q);
        const Json *res = jmap_req_result(&q, c, "Email/set");
        const char *no = res ? json_str(json_get(json_get(res, "notUpdated"), email), "type") : jmap_req_error(&q, c);
        if (n == NET_OK && (no ? jmap_is_passing(no) : !res)) n = NET_LATER; // or nobody knows
        jmap_req_free(&q);
        a->want |= 1u << T_EMAIL | 1u << T_BOX;
    }
    free(x); free(y);
    return n == NET_REFUSED ? NET_OK : n;
}
// The server may have been set back to an older copy of its data, and gives the same names to others then: a number alone says nothing (611). OURS: the submission is of that
// letter, by its Message-ID, or by the time where that is not known (a note of an earlier version, or the letter is gone). LOST: it is of another one, or neither is there. OTHER: it names
// another one, and the server does not say which: nobody knows, and it is not called off
typedef enum { HELD_OURS, HELD_LOST, HELD_UNSAID, HELD_OTHER } HeldIs;
static Net name_of(Acc *a, const char *email, char **mid) { // NULL: there is no such letter, or it does not say
    Req q;
    *mid = NULL;
    if (!email) return NET_OK;
    jmap_req_start(&q, a->ses);
    int c = jmap_req_get(&q, CAP_MAIL, "Email", &email, 1, "[\"id\",\"messageId\"]");
    Net n = jmap_call(a, &q);
    const Json *m = json_at(json_get(json_path(jmap_req_result(&q, c, "Email/get"), "list/0"), "messageId"), 0);
    if (n == NET_OK && m && m->type == J_STR) *mid = xstrdup(m->str);
    jmap_req_free(&q);
    return n;
}
static bool same_mid(const char *now, const char *was) { was += *was == '<'; const size_t n = strcspn(was, ">"); return !strncmp(now, was, n) && !now[n]; }
enum { DEAF = 6 }; // so often in a row a question may be answered with an error before something else is done about it
// All of them are HELD_UNSAID, and *deaf, where the server answers with an error: sending may be down there while the mail goes on (822)
static Net held_ask(Acc *a, int from, int n, HeldIs *out, bool *deaf) {
    enum { CLOCKS = 900 }; // seconds: ours and the server's may differ by so much, for it counts from the moment when the letter comes
    Strs subs = {0}, mails = {0};
    for (int i = from; i < from + n; i++) jmap_strs_add(&subs, a->held.v[i].id), jmap_strs_add(&mails, a->held.v[i].email);
    Req q;
    jmap_req_start(&q, a->ses);
    int s_ = jmap_req_get(&q, CAP_SUBMIT, "EmailSubmission", (const char *const *)subs.v, n, "[\"id\",\"emailId\",\"sendAt\",\"undoStatus\"]");
    int e_ = jmap_req_get(&q, CAP_MAIL, "Email", (const char *const *)mails.v, n, "[\"id\",\"messageId\"]");
    Net r = jmap_call(a, &q);
    const Json *sr = r == NET_OK ? jmap_req_result(&q, s_, "EmailSubmission/get") : NULL, *er = r == NET_OK ? jmap_req_result(&q, e_, "Email/get") : NULL;
    *deaf = false;
    if (r == NET_REFUSED || (r == NET_OK && (!json_get(sr, "list") || !json_get(er, "list")))) {
        *deaf = r == NET_REFUSED || !jmap_no_access(a, jmap_req_error(&q, json_get(sr, "list") ? e_ : s_)); // else we may not ask: nobody knows
        r = NET_OK;
        for (int i = 0; i < n; i++) out[i] = HELD_UNSAID;
        jmap_req_free(&q);
        jmap_strs_free(&subs); jmap_strs_free(&mails);
        return r;
    }
    for (int i = 0; r == NET_OK && i < n; i++) {
        const Held *h = &a->held.v[from + i];
        const Json *s = json_get(sr, "list")->child, *e = json_get(er, "list")->child;
        while (s && !str_eq(json_str(s, "id"), h->id)) s = s->next;
        while (e && !str_eq(json_str(e, "id"), h->email)) e = e->next;
        const Json *mid = json_at(json_get(e, "messageId"), 0);
        const char *now = mid && mid->type == J_STR ? mid->str : NULL, *was = h->mid;
        const bool both = now && was, letter = both && same_mid(now, was);
        const bool of = s && str_eq(json_str(s, "emailId"), h->email), then = s && llabs(time_parse_iso(json_str(s, "sendAt") ? json_str(s, "sendAt") : "") - h->at) < CLOCKS;
        if (s && !of && was) { // the letter may have got another name, as Stalwart 0.15 gives them: what is it that goes then?
            char *goes;
            r = name_of(a, json_str(s, "emailId"), &goes);
            out[i] = goes ? same_mid(goes, was) ? HELD_OURS : HELD_LOST : both && !letter ? HELD_LOST : HELD_OTHER;
            free(goes);
        } else if (s) out[i] = of && (both ? letter : then) ? HELD_OURS : HELD_LOST;
        else if (!jmap_said_gone(sr, h->id) || (e ? !both || letter : !jmap_said_gone(er, h->email))) out[i] = HELD_UNSAID; // where the letter is there, only the server's note of it is gone
        else out[i] = HELD_LOST;
    }
    jmap_req_free(&q);
    jmap_strs_free(&subs); jmap_strs_free(&mails);
    return r;
}
static bool wanted_back(Acc *a, int temp) { // the person has taken it back meanwhile: that order finds the same, and says what there is to say. Told here as well, it would be told twice, and then that it may still go
    bool back = false;
    pthread_mutex_lock(&a->mu);
    for (int k = 0; temp && k < a->incoming.n; k++) back |= a->incoming.v[k]->op->type == OP_UNSEND && a->incoming.v[k]->op->temp == temp;
    pthread_mutex_unlock(&a->mu);
    for (int k = 0; temp && k < a->ops.n; k++) back |= a->ops.v[k]->op->type == OP_UNSEND && a->ops.v[k]->op->temp == temp;
    return back;
}
static void held_lost(Acc *a, int i) { // back to the outbox. Never "sent", and never sent again by itself
    const Held *h = &a->held.v[i];
    if (wanted_back(a, h->temp)) return;
    const bool over = h->at <= time(NULL);
    log_msg("send: the server does not have a letter for later any more");
    if (h->temp && over && h->mid) { char key[80]; jmap_doubt_key(a->id, h->temp, key); jmap_db_put(jmap_ops_db(), key, h->mid, strlen(h->mid)); }
    if (h->temp) jmap_post_sent(a, h->temp, over ? SENT_DOUBT : SENT_NO, over ? tr("The mail server no longer has this letter, and its time has passed. Fosta cannot tell whether it was sent. Ask the recipient before you send it again.") : tr("The mail server no longer has this letter, so it will not be sent at its time. Try again."));
    held_remove(a, i);
    jmap_db_commit(a->store, false);
}
Net jmap_held_sure(Acc *a, bool news, bool *ours) {
    jmap_held_known(a);
    if (!a->held.n || !a->ses->account[CAP_SUBMIT]) return NET_OK;
    const int step = MAX(MIN(a->ses->max_get, 100), 1);
    for (int at = (a->held.n - 1) / step * step; at >= 0; at -= step) { // from the end: those that are lost leave the list
        HeldIs what[100];
        const int n = MIN(a->held.n - at, step);
        bool deaf;
        Net r = held_ask(a, at, n, what, &deaf);
        if (r != NET_OK) return r;
        for (int i = n; i-- > 0;) if (what[i] == HELD_OURS) *ours = true; else if (what[i] == HELD_LOST && news) held_lost(a, at + i);
    }
    return NET_OK;
}
static bool asks_on(Held *h) { // its time has come, and the server has nothing but an error for whoever asks. Later again, but not for ever: then nobody can tell, and that is said
    const int most = atomic_load(&jmap_trouble);
    if (!h->deaf_at) h->deaf_at = now_s();
    h->check = now_s() + CLAMP(most / 10, 1, 60);
    return now_s() - h->deaf_at < most;
}
Net jmap_held_check(Acc *a) { // has their time come?
    char why[ERR_TEXT];
    jmap_held_known(a);
    for (int i = 0; i < a->held.n; i++) if (a->held.v[i].temp) jmap_wire(a, a->held.v[i].temp, a->held.v[i].at);
    for (int i = a->held.n; i-- > 0;) {
        Held *h = &a->held.v[i];
        if (h->check > now_s()) continue;
        if (!a->ses->account[CAP_SUBMIT]) { h->check = now_s() + 60; continue; }
        HeldIs what;
        bool deaf;
        Net known = held_ask(a, i, 1, &what, &deaf);
        if (known != NET_OK) return known;
        if (deaf && asks_on(h)) continue;
        if (what == HELD_LOST) { held_lost(a, i); continue; }
        Req q;
        jmap_req_start(&q, a->ses);
        int c = jmap_req_get(&q, CAP_SUBMIT, "EmailSubmission", (const char *const[]){h->id}, 1, "[\"id\",\"undoStatus\",\"sendAt\",\"deliveryStatus\"]");
        int l = jmap_req_get(&q, CAP_MAIL, "Email", (const char *const[]){h->email}, 1, "[\"id\",\"keywords\",\"mailboxIds\"]");
        Net n = jmap_call(a, &q);
        const Json *res = jmap_req_result(&q, c, "EmailSubmission/get"), *s = json_path(res, "list/0");
        const char *st = json_str(s, "undoStatus");
        bool pending = str_eq(st, "pending"), canceled = str_eq(st, "canceled"), doubt = false;
        const Json *e = s ? NULL : json_path(jmap_req_result(&q, l, "Email/get"), "list/0"), *lies = json_get(e, "mailboxIds");
        if (n == NET_REFUSED || (n == NET_OK && (!res || (!s && (!jmap_said_gone(res, h->id) || !lies))))) { // nobody knows yet, and nothing else waits for that
            if (asks_on(h)) { jmap_req_free(&q); continue; }
            n = NET_OK, doubt = true;
        } else if (n == NET_OK) h->deaf_at = 0;
        if (n == NET_OK && !s && !doubt) { // servers forget submissions after a while, also those that another program has called off. So that it is absent says nothing: where the letter lies does
            const Box *in = jmap_box_by_role(a, ROLE_SENT);
            // In Sent it has gone. Anywhere else nobody knows, also where it is called a draft again: its time has passed, and somebody may have put it there after it went
            doubt = !in || !json_bool(lies, in->jid, false);
        }
        if (doubt && wanted_back(a, h->temp)) { h->check = now_s() + 5; jmap_req_free(&q); continue; }
        if (doubt && h->temp) { // on the disk before the letter is called a draft: else the next run would take it for one that was called off, and it would go twice. Where the disk does not take it, all of this waits: in Scheduled it would be said that it never goes
            h->doubt = true;
            held_note(a, h);
            char key[80];
            jmap_doubt_key(a->id, h->temp, key);
            if (h->mid) jmap_db_put(jmap_ops_db(), key, h->mid, strlen(h->mid));
            if (!jmap_db_commit(jmap_ops_db(), true)) { h->check = now_s() + 5; jmap_req_free(&q); continue; }
        }
        if (n == NET_OK && pending) h->check = now_s() + 20;
        else if (n == NET_OK) {
            char *email = xstrdup(h->email), *id = xstrdup(h->id);
            int temp = h->temp;
            Strs to = {0};
            Report is;
            for (const char *x = h->to; x && *x; x += strcspn(x, "\n"), x += *x == '\n') { char *who = xstrndup(x, strcspn(x, "\n")); jmap_strs_add(&to, who); free(who); }
            if (!to.n) whom_reported(json_get(s, "deliveryStatus"), &to); // scheduled by an earlier version
            report_read(&to, json_get(s, "deliveryStatus"), false, &is);
            if (temp && !canceled && !doubt && (is.odd || is.unsaid.n) && h->tries++ < 5) { h->check = now_s() + 5; report_free(&is); jmap_strs_free(&to); free(email); free(id); jmap_req_free(&q); continue; } // it may still be written
            const bool nobody = is.of && is.no.n == is.of && !is.odd;
            snprintf(why, sizeof why, "%s", is.why);
            if (is.unsaid.n && !canceled && !nobody) { char text[ERR_TEXT]; unsaid_say(&is.unsaid, text); const size_t k = strlen(why); snprintf(why + k, sizeof why - k, "%s%s", k ? " " : "", CLIP(text, 500)); }
            report_free(&is);
            jmap_strs_free(&to);
            if (temp) {
                n = move_letter(a, email, "#scheduled", canceled || nobody || doubt ? "#drafts" : "#sent");
                if (n == NET_OFFLINE || n == NET_AUTH || (n == NET_LATER && ++h->tries < MAX(6, atomic_load(&jmap_busy) / 20))) { // nobody would move it any more, and it would lie among those that wait (901)
                    h->check = now_s() + (n == NET_LATER ? 20 : 0);
                    free(email); free(id);
                    jmap_req_free(&q);
                    if (n != NET_LATER) return n;
                    continue;
                }
                if (n == NET_LATER) n = NET_OK;
                if (doubt) {
                    log_msg("send: nobody knows what became of a letter for later");
                    jmap_post_sent(a, temp, SENT_DOUBT, tr("The mail server no longer says what became of this letter, and its time has passed. Fosta cannot tell whether it was sent. Ask the recipient before you send it again."));
                } else if (!canceled && !nobody && *why) jmap_post_partly(a, temp, SENT_NO, why, true, email); // it went out, and why says who has not got it (593)
                else jmap_post_sent(a, temp, !canceled && !nobody, canceled ? tr("Another program stopped this letter before it was sent.") : *why ? why : NULL);
            }
            held_remove(a, i); // after the news: a run that ends in between looks once more
            if (temp) jmap_sub_over(a, id);
            free(id);
            if (n == NET_OK && jmap_set_has(&a->known[T_EMAIL], email)) n = jmap_sync_refresh(a, (const char *const[]){email}, 1);
            free(email);
        }
        jmap_req_free(&q);
        jmap_db_commit(a->store, false);
        if (n != NET_OK) return n;
    }
    return NET_OK;
}
// The server has no word about it but an error. Tried again, but not for ever: every other order waits behind this one
static Net call_deaf(Acc *a, Sent *is, bool *lost, bool *holds, char why[ERR_TEXT]) {
    if (++a->off_deaf < DEAF) return NET_LATER;
    a->off_deaf = 0;
    *is = SENT_DOUBT, *lost = false, *holds = true;
    snprintf(why, ERR_TEXT, "%s", tr("The server may still send this letter at its time. Look in Scheduled, and delete it there."));
    return NET_OK;
}
// is: SENT_NO, it will not go; SENT_YES, too late; SENT_DOUBT, the server does not let it be called off, and nobody knows what comes of it. lost: it is not there any more, and what
// has its names now is another letter, to which nothing is done. holds: in doubt because the server has it, and does not give it back
static Net call_off(Acc *a, int i, Sent *is, bool *lost, bool *holds, char why[ERR_TEXT]) {
    *holds = false;
    HeldIs what;
    bool deaf;
    Net known = held_ask(a, i, 1, &what, &deaf);
    if (known != NET_OK) return known;
    if (deaf || what == HELD_OTHER) return call_deaf(a, is, lost, holds, why);
    *lost = what == HELD_LOST;
    if (*lost) {
        const bool over = a->held.v[i].at <= time(NULL);
        *is = over ? SENT_DOUBT : SENT_NO;
        snprintf(why, ERR_TEXT, "%s", over ? tr("The mail server no longer has this letter, and its time has passed. Fosta cannot tell whether it was sent. Ask the recipient before you send it again.") : tr("The mail server no longer has this letter, so it will not be sent at its time. Try again."));
        return NET_OK;
    }
    Order q;
    const char *id = a->held.v[i].id;
    jmap_req_start(&q, a->ses);
    int c = jmap_order_open(&q, CAP_SUBMIT, "EmailSubmission/set");
    jw_key(&q.w, "update"); jw_obj(&q.w); jw_key(&q.w, id); jw_obj(&q.w); jw_kstr(&q.w, "undoStatus", "canceled"); jw_end_obj(&q.w); jw_end_obj(&q.w);
    jmap_req_close(&q);
    jmap_order_recalls(&q);
    int g = jmap_req_get(&q, CAP_SUBMIT, "EmailSubmission", (const char *const[]){id}, 1, "[\"id\",\"undoStatus\",\"emailId\"]");
    Net n = jmap_order(a, &q);
    const Json *res = jmap_req_result(&q, c, "EmailSubmission/set"), *bad = json_get(json_get(res, "notUpdated"), id), *now = json_path(jmap_req_result(&q, g, "EmailSubmission/get"), "list/0");
    const char *st = json_str(now, "undoStatus"), *of = json_str(now, "emailId");
    if (n == NET_OK && of && !str_eq(of, a->held.v[i].email)) { // another letter than the one that was asked about just before, or the same under another name. What was said of another one says nothing of ours: asked again, and then it is seen whether ours is there
        char *goes;
        n = name_of(a, of, &goes);
        if (n == NET_OK && !(goes && a->held.v[i].mid && same_mid(goes, a->held.v[i].mid))) n = NET_LATER, log_msg("send: another server has answered when a letter for later was called off");
        free(goes);
        if (n != NET_OK) { jmap_req_free(&q); return n; }
    }
    if (n == NET_REFUSED || (n == NET_OK && !res)) { jmap_req_free(&q); return call_deaf(a, is, lost, holds, why); }
    a->off_deaf = 0;
    // Refused because it is called off already: the answer to that was lost, or the run ended. It did not go, and nobody is told that it did
    const bool over = a->held.v[i].at <= time(NULL), forgotten = over && !now && str_eq(json_str(bad, "type"), "notFound"); // the server does not know it any more: that its time has passed does not say that it went
    *is = !bad || str_eq(st, "canceled") ? SENT_NO : !forgotten && (str_eq(st, "final") || over) ? SENT_YES : SENT_DOUBT;
    if (*is == SENT_YES) snprintf(why, ERR_TEXT, "%s", tr("It has already been sent."));
    *holds = *is == SENT_DOUBT && !str_eq(json_str(bad, "type"), "notFound");
    if (*is == SENT_DOUBT) snprintf(why, ERR_TEXT, "%s", forgotten ? tr("The mail server no longer has this letter, and its time has passed. Fosta cannot tell whether it was sent. Ask the recipient before you send it again.") : *holds ? tr("The server does not let this letter be called off. It lies in Scheduled, and may still go at its time.") : tr("The server may still send this letter at its time. Look in Scheduled, and delete it there."));
    jmap_req_free(&q);
    return n;
}
static bool takes_away(const Rec *r, const Box *from, const char *email) {
    const Op *o = r->op;
    bool away = o->type == OP_DESTROY, named = false;
    for (int i = 0; o->type == OP_BOXES && i < o->n_remove && !away; i++) away = from && str_eq(o->remove[i], from->jid);
    for (int i = r->done; i < o->n && away && !named; i++) named = str_eq(email, o->jids[i]);
    return named;
}
Net jmap_held_touch(Acc *a) {
    jmap_held_known(a);
    const Box *in = jmap_box_by_role(a, ROLE_SCHEDULED);
    for (int h = a->held.n; h-- > 0;) {
        bool any = false;
        for (int k = 0; k < a->ops.n && !any; k++) any = takes_away(a->ops.v[k], in, a->held.v[h].email);
        if (!any) continue;
        char why[ERR_TEXT], *email = xstrdup(a->held.v[h].email);
        Sent is;
        bool lost, holds;
        Net n = call_off(a, h, &is, &lost, &holds, why);
        // Not called off: it stays where it is, and in the outbox. Deleted, nobody could see any more that it may still go (677). Lost: what has that name now is another letter
        for (int k = a->ops.n; n == NET_OK && (lost || holds) && k-- > 0;) if (takes_away(a->ops.v[k], in, email)) jmap_op_without(a, a->ops.v[k], email, any && !lost ? why : NULL), any = false;
        if (n == NET_OK && lost) held_lost(a, h);
        else if (n == NET_OK && !holds) {
            if (a->held.v[h].temp) jmap_post_sent(a, a->held.v[h].temp, is, is == SENT_NO ? tr("Not sent: you took it out of the scheduled letters.") : is == SENT_DOUBT && a->held.v[h].at <= time(NULL) ? why : is == SENT_DOUBT ? tr("You have deleted this letter, but the server did not say that it is called off. It may still go at its time.") : NULL);
            held_remove(a, h);
        }
        free(email);
        if (n != NET_OK) return n;
    }
    return NET_OK;
}

// ── Sending ─────────────────────────────────────────────────────
static void recipients(JW *w, const Rec *r) {
    Strs to = {0};
    whom(r, &to);
    jw_key(w, "rcptTo");
    jw_arr(w);
    for (int i = 0; i < to.n; i++) { jw_obj(w); jw_kstr(w, "email", to.v[i]); jw_end_obj(w); }
    jw_end_arr(w);
    jmap_strs_free(&to);
}
static int submit(Order *q, const Rec *r, const Json *me, const char *email, const char *drafts, const char *target, i64 hold) {
    int c = jmap_order_open(q, CAP_SUBMIT, "EmailSubmission/set");
    char key[600];
    jw_key(&q->w, "create"); jw_obj(&q->w); jw_key(&q->w, "s"); jw_obj(&q->w);
    jw_kstr(&q->w, "identityId", json_str(me, "id"));
    jw_kstr(&q->w, "emailId", email);
    jw_key(&q->w, "envelope"); jw_obj(&q->w);
    jw_key(&q->w, "mailFrom"); jw_obj(&q->w);
    jw_kstr(&q->w, "email", json_str(me, "email"));
    if (hold > 0) {
        snprintf(key, sizeof key, "%lld", (long long)hold);
        jw_key(&q->w, "parameters"); jw_obj(&q->w); jw_kstr(&q->w, "HOLDFOR", key); jw_end_obj(&q->w);
    }
    jw_end_obj(&q->w);
    recipients(&q->w, r);
    jw_end_obj(&q->w); jw_end_obj(&q->w); jw_end_obj(&q->w);
    jw_key(&q->w, "onSuccessUpdateEmail"); jw_obj(&q->w); jw_key(&q->w, "#s"); jw_obj(&q->w);
    if (target) from_to(&q->w, drafts, target);
    jw_key(&q->w, "keywords/$draft"); jw_null(&q->w); // that it went can be seen by this, also when the answer is lost
    jw_end_obj(&q->w); jw_end_obj(&q->w);
    jmap_req_close(q);
    return c;
}
// Is there a submission of this letter? Where the server knows of none, it is no proof that the letter is no draft any more and lies in Sent: another program, or a person, may have put it there.
// Its id goes into r. draft: it still is one. deaf: the server answers, and has nothing but an error for that
static Net was_sent(Acc *a, Rec *r, bool *draft, bool *gone, bool *deaf) {
    if (!r->email_jid) { *draft = false, *gone = true; return NET_OK; } // it was made and sent in one step, and lies nowhere
    Req q;
    jmap_req_start(&q, a->ses);
    int c = jmap_req_open(&q, CAP_SUBMIT, "EmailSubmission/query"), g;
    jw_key(&q.w, "filter"); jw_obj(&q.w); jw_key(&q.w, "emailIds"); jw_arr(&q.w); jw_str(&q.w, r->email_jid); jw_end_arr(&q.w); jw_end_obj(&q.w);
    jmap_req_close(&q);
    g = jmap_req_get(&q, CAP_MAIL, "Email", (const char *const[]){r->email_jid}, 1, "[\"id\",\"keywords\"]");
    Net n = jmap_call(a, &q);
    const Json *ids = json_get(jmap_req_result(&q, c, "EmailSubmission/query"), "ids"), *id = NULL, *list = json_get(jmap_req_result(&q, g, "Email/get"), "list");
    for (const Json *x = ids ? ids->child : NULL; x && !id; x = x->next) { // those that went to the others are no answer
        bool old = x->type != J_STR;
        for (int i = 0; i < r->before.n && !old; i++) old = str_eq(r->before.v[i], x->str);
        if (!old) id = x;
    }
    const char *no = n == NET_OK && !ids ? jmap_req_error(&q, c) : NULL;
    *deaf = n == NET_OK && !ids && list && (!no || jmap_is_passing(no)); // sending is down there, and the mail goes on. One that never answers this (James keeps no list of what was sent) does not say: then nobody can tell, and that is said (1117, 1127)
    // Not knowing is no reason to send again. But one that answers all the rest, and to this only what makes no sense, without an error, will not say it tomorrow either: then nobody can tell, and that is said
    enum { ODD = 5 };
    if (n == NET_OK && !list && (jmap_req_error(&q, g) || ++r->odd < ODD)) n = NET_LATER;
    if (id) r->submission = xstrdup(id->str);
    const Json *e = list && list->child && str_eq(json_str(list->child, "id"), r->email_jid) ? list->child : NULL;
    *gone = list && !list->len && jmap_said_gone(jmap_req_result(&q, g, "Email/get"), r->email_jid);
    *draft = is_draft(e) == 1;
    r->tried |= json_bool(json_path(list, "0/keywords"), TRIED, false);
    jmap_req_free(&q);
    return n;
}
static void mark(Order *q, const char *id, const char *keyword) {
    char key[60];
    if (!id) return;
    snprintf(key, sizeof key, "keywords/%s", keyword);
    jmap_order_open(q, CAP_MAIL, "Email/set");
    jw_key(&q->w, "update"); jw_obj(&q->w); jw_key(&q->w, id); jw_obj(&q->w); jw_kbool(&q->w, key, true); jw_end_obj(&q->w); jw_end_obj(&q->w);
    jmap_req_close(q);
}
static Net destroy_draft(Acc *a, const char *jid) { // one that has not gone, or a copy for Bcc. NET_OK: it is gone, or will be, or it is no draft any more, and stays
    Strs one = {0}, later = {0}, refused = {0};
    jmap_strs_add(&one, jid);
    Net n = drafts_destroy(a, &one, &later, &refused);
    if (n == NET_OK && later.n) jmap_litter_add(a, jid);
    if (n == NET_OK && refused.n) n = NET_REFUSED;
    jmap_strs_free(&one); jmap_strs_free(&later); jmap_strs_free(&refused);
    return n;
}
static Net destroy_letter(Acc *a, const char *jid) { // see letters_destroy. NET_OK: it is gone, or will be
    if (!jid) return NET_OK;
    Strs one = {0}, later = {0};
    jmap_strs_add(&one, jid);
    Net n = letters_destroy(a, &one, &later);
    if (n == NET_OK && later.n) jmap_litter_whole(a, jid);
    jmap_strs_free(&one); jmap_strs_free(&later);
    return n;
}
// It goes back to the outbox, and what was made on the way disappears: a letter that was taken for sent, or one among the drafts. As long as the older versions are there (Rec.tidied)
// they have its files; after that they have to be here first, or it stays, as a draft
static Net letter_back(Acc *a, Rec *r) {
    if (!r->email_jid) return NET_OK;
    Strs one = {0}, go = {0}, stay = {0};
    Needs files = {0};
    const char *what = NULL;
    if (r->tidied && !r->op->json) needs_of(r, true, &files);
    for (int i = 0; i < files.n; i++) files.v[i].safe = sealed_has(a, r, files.v[i].file) || lies_there(&r->op->draft->files.v[files.v[i].file]);
    jmap_strs_add(&one, r->email_jid);
    Net n = letters_leave(a, r, &one, &files, &go, &stay, &what);
    if (n == NET_OK && go.n) n = destroy_letter(a, r->email_jid);
    else if (n == NET_OK) n = move_letter(a, r->email_jid, "#sent", "#drafts");
    needs_free(&files);
    jmap_strs_free(&one); jmap_strs_free(&go); jmap_strs_free(&stay);
    return n;
}
// ── The server's notes of what was sent ─────────────────────────
// It keeps one for each letter, and at some number it takes no more (Stalwart 1.3: 500, and it clears the old ones after three
// days, 366). So ours are deleted when the letter is over: only those that this computer has made, that are written down here
// as over, and that the server calls final. Whatever an op may still ask about stays, also after a crash: first the end of the
// letter goes to the disk, then that its note may go, and only then is it deleted
static bool still_asked(const Acc *a, const char *id) {
    for (int i = 0; i < a->ops.n; i++) if (str_eq(a->ops.v[i]->submission, id) || jmap_strs_has(&a->ops.v[i]->before, id)) return true;
    for (int i = 0; i < a->held.n; i++) if (str_eq(a->held.v[i].id, id)) return true;
    return false;
}
Net jmap_subs_tidy(Acc *a, bool pressed, int *gone) {
    if (!a->ses->account[CAP_SUBMIT]) { *gone = 0; return NET_OK; }
    Strs ask = {0}, over = {0}, lost = {0};
    int most = MIN(pressed ? 100 : 50, MIN(a->ses->max_get, a->ses->max_set));
    *gone = 0;
    pthread_mutex_lock(&a->mu);
    for (int i = 0; i < a->mine.n && ask.n < most; i++) if (!still_asked(a, a->mine.v[i])) jmap_strs_add(&ask, a->mine.v[i]);
    pthread_mutex_unlock(&a->mu);
    if (!ask.n || !jmap_db_commit(jmap_ops_db(), true)) { jmap_strs_free(&ask); return NET_OK; }
    Req q;
    jmap_req_start(&q, a->ses);
    int c = jmap_req_get(&q, CAP_SUBMIT, "EmailSubmission", (const char *const *)ask.v, ask.n, "[\"id\",\"undoStatus\"]");
    Net n = jmap_call(a, &q);
    const Json *list = json_get(jmap_req_result(&q, c, "EmailSubmission/get"), "list");
    const bool none = n == NET_OK && !list && str_eq(jmap_req_error(&q, c), "unknownMethod"); // it has no such list: nothing to delete, and no reason to ask again each time
    for (int i = 0; none && i < ask.n; i++) jmap_strs_add(&lost, ask.v[i]);
    for (int i = 0; list && i < ask.n; i++) {
        const Json *x = list->child;
        while (x && !str_eq(json_str(x, "id"), ask.v[i])) x = x->next;
        const char *st = json_str(x, "undoStatus");
        if (!x) jmap_strs_add(&lost, ask.v[i]); // the server has cleared it by itself
        else if (str_eq(st, "final") || str_eq(st, "canceled")) jmap_strs_add(&over, ask.v[i]);
    }
    jmap_req_free(&q);
    if (n == NET_OK && over.n) {
        Order o;
        jmap_req_start(&o, a->ses);
        c = jmap_order_open(&o, CAP_SUBMIT, "EmailSubmission/set");
        jw_key(&o.w, "destroy"); jw_arr(&o.w);
        for (int i = 0; i < over.n; i++) jw_str(&o.w, over.v[i]);
        jw_end_arr(&o.w);
        jmap_req_close(&o);
        n = jmap_order(a, &o);
        const Json *res = jmap_req_result(&o, c, "EmailSubmission/set"), *bad = json_get(res, "notDestroyed");
        for (int i = 0; res && i < over.n; i++) {
            const char *why = json_str(json_get(bad, over.v[i]), "type");
            if (why && jmap_is_passing(why)) continue;
            *gone += !why;
            jmap_strs_add(&lost, over.v[i]); // where it may not be deleted nobody asks again
        }
        jmap_req_free(&o);
    }
    for (int i = 0; i < lost.n; i++) jmap_sub_forget(a, lost.v[i]);
    if (lost.n) jmap_db_commit(jmap_ops_db(), false);
    if (*gone) log_msg("send: %d notes of letters that are over deleted on the server", *gone);
    jmap_strs_free(&ask); jmap_strs_free(&over); jmap_strs_free(&lost);
    return n == NET_REFUSED ? NET_OK : n;
}
static Net any_subs(Acc *a, bool *any) {
    Req q;
    jmap_req_start(&q, a->ses);
    int c = jmap_req_open(&q, CAP_SUBMIT, "EmailSubmission/query");
    jw_kint(&q.w, "limit", 1);
    jmap_req_close(&q);
    Net n = jmap_call(a, &q);
    const Json *ids = json_get(jmap_req_result(&q, c, "EmailSubmission/query"), "ids");
    *any = ids && ids->type == J_ARR && ids->len;
    jmap_req_free(&q);
    return n == NET_REFUSED ? NET_OK : n;
}
// ── When the server wants a pause ───────────────────────────────
// It stays in the outbox and is tried again by itself, also after a restart. As long as nobody has it, it begins anew:
// a letter that waits must not lie among those that were sent. The order minds a crash between any two steps
static Net put_off(Acc *a, Rec *r, bool busy, Strs *left) { // left: only these get it then, NULL: as before. Busy: nothing can be deleted there now, and it goes from where it lies in a moment. A second one is not put beside it
    Net line = NET_OK;
    log_msg("send: the server wants a pause, the %d. one", r->pauses + 1);
    if (!r->submission) { r->tried = false; jmap_rec_save(a, r); }
    if (!r->some && r->email_jid && !busy) {
        line = destroy_letter(a, r->email_jid);
        if (line != NET_OK && line != NET_REFUSED) jmap_litter_whole(a, r->email_jid); // the order is on its way, and the server may carry it out whenever it likes: that one is never sent any more
        free(r->email_jid);
        r->email_jid = NULL;
        r->drafted = false;
    }
    if (left) jmap_strs_free(&r->left), r->left = *left, *left = (Strs){0}; // not before this: whoever asks once more what came of the last one has to know to whom that went
    if (r->some && r->submission) jmap_strs_add(&r->before, r->submission);
    else jmap_sub_over(a, r->submission); // nobody has it: the next try is another letter to the server
    free(r->submission);
    r->submission = NULL;
    r->tried = false;
    r->tries = 0;
    r->again = time(NULL) + MIN((i64)jmap_pause << MIN(r->pauses, 4), 900);
    r->pauses++;
    jmap_rec_save(a, r);
    jmap_db_commit(jmap_ops_db(), true);
    return line == NET_REFUSED ? NET_OK : line;
}
// ── In several parts ────────────────────────────────────────────
// The first is for To and Cc. When nobody there gets it, nothing has gone out at all, and the letter has failed like any other.
// From then on there is no way back: each of the others goes as well, or is said by name
bool jmap_begun(const Rec *r) { return r->outcome && strpbrk(r->outcome, "sd"); }
static void parts_begin(Rec *r) {
    int n = r->outcome || !parts_many(r->op->json) ? 0 : parts_count(r->op->json);
    if (!n) return;
    r->outcome = xcalloc(1, (size_t)n + 1);
    r->part = 0;
    for (int i = 0; i < n; i++) { Piece p; part_at(r->op->json, i, &p); r->outcome[i] = p.done ? 's' : '?'; }
    while (r->outcome[r->part] && r->outcome[r->part] != '?') r->part++;
}
static void bad_add(Rec *r, const char *why) { // for the end. Tidying up may be done again: said once
    if (r->bad && strstr(r->bad, why)) return;
    Buf b = {0};
    buf_fmt(&b, "%s%s%s", r->bad ? r->bad : "", r->bad ? " " : "", why);
    free(r->bad);
    r->bad = b.p;
}
static Net part_over(Acc *a, Rec *r, char how) { // and on to the next: in one step on the disk, before the server hears of that one
    r->outcome[r->part] = how;
    a->onward = true;
    log_msg("send: letter %d, part %d of it: %c (%s), as %s, submission %s", r->op->temp, r->part, how, r->outcome, r->email_jid ? r->email_jid : "-", r->submission ? r->submission : "-");
    if (!r->part && how == 's') { free(r->main_jid); r->main_jid = r->email_jid; r->email_jid = NULL; }
    char *copy = r->email_jid ? xstrdup(r->email_jid) : NULL;
    Strs over = {0};
    for (int i = 0; i < r->before.n; i++) jmap_strs_add(&over, r->before.v[i]);
    if (r->submission) jmap_strs_add(&over, r->submission);
    if (copy) jmap_strs_add(&r->replaces, copy);
    free(r->email_jid); free(r->submission); free(r->since);
    r->email_jid = r->submission = r->since = NULL;
    r->tried = r->drafted = r->some = false;
    r->tried_at = r->look = r->again = 0;
    r->tries = r->pauses = 0;
    jmap_strs_free(&r->left); jmap_strs_free(&r->before);
    while (r->outcome[r->part] && r->outcome[r->part] != '?') r->part++;
    for (int i = 0; i < over.n; i++) jmap_sub_over(a, over.v[i]); // nobody asks about it any more: so each part makes room for the next. Written in one with the outcome
    jmap_strs_free(&over);
    jmap_rec_save(a, r);
    bool noted = jmap_db_commit(jmap_ops_db(), true);
    if (jmap_begun(r)) jmap_post_begun(a, r->op->temp);
    // Now the copy has done its work, and it takes room in the mailbox. If the disk did not take our notes it stays until the
    // end: should all this be forgotten, the server is the only one who knows that it went
    Net n = copy && noted ? destroy_draft(a, copy) : NET_OK;
    if (copy && noted && n == NET_OK) for (int i = r->replaces.n; i-- > 0;) if (str_eq(r->replaces.v[i], copy)) { free(r->replaces.v[i]); vec_del(&r->replaces, i); }
    free(copy);
    return n == NET_REFUSED ? NET_OK : n; // it is still in the queue, and comes again at once
}
static Net part_refused(Acc *a, Rec *r, const char *why) {
    Piece p;
    char said[ERR_TEXT + 200], *who = part_now(r, &p) ? part_to(&p, 0) : NULL;
    snprintf(said, sizeof said, tr("It did not go to %.300s: %s"), text_or(who, ""), CLIP_SAID(why, 600));
    free(who);
    bad_add(r, said);
    return part_over(a, r, 'x');
}
static bool wait_for_disk(Rec *r) { // for half a minute, in this run
    if (++r->asked > 6) return false;
    r->again = time(NULL) + MIN(jmap_pause, 5);
    return true;
}
// The letter it quotes was taken over while the box hung, and is still packed (400). It goes to nobody like that: cleaned now, or it waits a little
static bool quote_opens(Acc *a, Rec *r, bool wait) {
    char **html = &r->op->draft->html;
    r->packed = false;
    if (r->email_jid || r->tried || r->some || r->part || r->op->json || r->op->draft->plain || r->op->draft->redirect || !raw_packed(*html)) return true;
    if (raw_clean(html)) { jmap_rec_save(a, r); return true; }
    if (!wait) return false;
    if (++r->asked <= 6) { r->packed = true; r->again = time(NULL) + MIN(jmap_pause, 5); return false; }
    jmap_post_unsent(a, r, SENT_NO, tr("The letter you quote could not be read, so nothing was sent. Take yours back and send it again in a moment, or take the quotation out."));
    return false;
}
static void whose(const Rec *r, char how, char *out, size_t n) { // "beka@x.ge (and 2 more)"
    int many = 0;
    *out = 0;
    for (int i = 0; r->outcome[i]; i++) {
        Piece p;
        char *who = r->outcome[i] == how && part_at(r->op->json, i, &p) ? part_to(&p, 0) : NULL;
        if (who && !many++) snprintf(out, n, "%.100s", who);
        free(who);
    }
    size_t k = strlen(out);
    if (many > 1) snprintf(out + k, n - k, tr(" (and %d more)"), many - 1);
}
static void from_before(const Rec *r, char why[ERR_TEXT]) { // To and Cc are refused at the second try, but it went to others at the first: whoever corrects the address has to know
    char who[200], said[300];
    whose(r, 's', who, sizeof who);
    snprintf(said, sizeof said, tr("It went out to %.160s the first time."), who);
    size_t n = MIN(strlen(why), ERR_TEXT - sizeof said - 1); // the reason may be long
    while (n && ((u8)why[n] & 0xC0) == 0x80) n--;
    snprintf(why + n, ERR_TEXT - n, "%s%s", n ? " " : "", said);
}
static Net versions_over(Acc *a, Rec *r, const char *jid) { // of a letter that has reached somebody, and lies here as jid
    Needs files = {0};
    if (r->replaces.n && (jid || !r->op->json)) needs_of(r, false, &files); // one in several parts whose first went to nobody stands in the outbox, finished
    Net n = made_known(a, r, jid, &files, NULL);
    if (n == NET_LATER && ++r->tries >= 6) n = NET_OK;
    if (n == NET_OK) n = drop_copies(a, r, &files);
    needs_free(&files);
    return n;
}
// It has been told. While the disk does not have our notes, what it says is that nothing has left: so the copies on the server
// stay, and the op with its finished messages. By them the next run finds who has it, if all this should be forgotten
static Net whole_end(Acc *a, Rec *r, bool noted) {
    if (noted) { jmap_rec_done(a, r); return NET_OK; }
    r->again = time(NULL) + MIN(jmap_pause, 30);
    jmap_post_done(a, r->uid); // nobody waits for it
    return NET_OK;
}
static Net whole_done(Acc *a, Rec *r) {
    bool noted = jmap_db_commit(jmap_ops_db(), true);
    if (!noted && (r->said || wait_for_disk(r))) { if (r->said) r->again = time(NULL) + MIN(jmap_pause, 30); return NET_OK; }
    Net n = noted ? versions_over(a, r, r->main_jid) : NET_OK;
    if (n != NET_OK && n != NET_REFUSED) return n;
    if (r->said) return whole_end(a, r, true);
    log_msg("send: letter %d is through: %s", r->op->temp, r->outcome);
    if (!strchr(r->outcome, 'd')) {
        r->said = !noted;
        jmap_post_sent(a, r->op->temp, SENT_YES, r->bad);
        return whole_end(a, r, noted);
    }
    Buf rest = {0}, why = {0};
    char key[80], who[200];
    for (int i = 0; r->outcome[i]; i++) { Piece p; if (part_at(r->op->json, i, &p)) part_again(&rest, &p, r->outcome[i] != 'd'); }
    jmap_finished_name(a->id, r->op->temp, key);
    bool kept = !rest.n || jmap_kept_put(key, rest.p, rest.n); // who has it, before this op is forgotten. Without that nothing can be sent again, and nobody gets it twice; but it is said in any case
    buf_free(&rest);
    if (!kept && wait_for_disk(r)) return NET_OK;
    jmap_doubt_key(a->id, r->op->temp, key);
    jmap_db_put(jmap_ops_db(), key, text_or(r->message_id, ""), strlen(text_or(r->message_id, "")));
    bool partly = r->outcome[0] != 'd';
    if (r->main_jid) { // the interface goes by the letter in Sent from now on: it has to be here
        n = jmap_sync_fetch_full(a, (const char *const[]){r->main_jid}, 1, false);
        if (n != NET_OK && n != NET_REFUSED) return n;
    }
    whose(r, partly ? 'd' : 's', who, sizeof who);
    if (partly && !*who) buf_str(&why, tr("The connection broke while a Bcc copy was being sent, and Fosta cannot tell whether it arrived. Ask those in Bcc before you send it again.")); // the copies are gone, and with them the names
    else if (partly) buf_fmt(&why, tr("The connection broke while the Bcc copy for %.160s was being sent, and Fosta cannot tell whether it arrived. The letter itself went out. Ask whether it came before you send it again."), who);
    else {
        buf_str(&why, tr("The connection broke while this letter was being sent, and Fosta cannot tell whether it arrived. Ask the recipient before you send it again."));
        if (*who) buf_ch(&why, ' '), buf_fmt(&why, tr("It has gone to %.160s, so it cannot be taken back."), who);
    }
    if (r->bad) buf_fmt(&why, " %s", r->bad);
    r->said = !noted;
    jmap_post_partly(a, r->op->temp, SENT_DOUBT, why.p, partly, r->main_jid);
    buf_free(&why);
    return whole_end(a, r, noted);
}
static Net the_rest_failed(Acc *a, Rec *r, const char *why) { // the others have it: calling it failed would make people send it to them twice. why NULL: nobody can tell
    Buf b = {0};
    if (r->bad) buf_fmt(&b, "%s ", r->bad);
    if (r->left.n && !why) {
        char who[400];
        name_all(&r->left, 280, who, sizeof who);
        buf_fmt(&b, tr("The connection broke while the letter for %.300s was being sent, and Fosta cannot tell whether it arrived. Ask whether it came before you send it again."), who);
    } else {
        char who[400];
        name_all(&r->left, 280, who, sizeof who);
        if (r->left.n) buf_fmt(&b, tr("It did not go to %.300s: %s"), who, CLIP_SAID(text_or(why, ""), 600));
    }
    if (r->outcome) { free(r->bad); r->bad = b.p; return part_over(a, r, 's'); }
    jmap_post_sent(a, r->op->temp, true, b.p);
    buf_free(&b);
    jmap_rec_done(a, r);
    return NET_OK;
}
static Net tidy(Acc *a, Rec *r) { // what goes with a letter that has reached somebody
    Net n = NET_OK;
    for (int i = 0; i < 2 && (n == NET_OK || n == NET_REFUSED); i++) {
        Order q;
        if (!(i ? r->forwards : r->answers)) continue;
        jmap_req_start(&q, a->ses);
        mark(&q, i ? r->forwards : r->answers, i ? "$forwarded" : "$answered");
        n = jmap_order(a, &q);
        jmap_req_free(&q);
    }
    if (n == NET_OK || n == NET_REFUSED) n = versions_find(a, r); // it may have been made ready in another run, or by the server itself
    if (n == NET_OK || n == NET_REFUSED) n = versions_over(a, r, r->email_jid);
    a->want |= 1u << T_EMAIL | 1u << T_BOX;
    return n == NET_REFUSED ? NET_OK : n;
}
static Net withdraw(Acc *a, Rec *r, bool *ok) { // what the server holds of it already
    char why[ERR_TEXT], *mid;
    name_of(a, r->email_jid, &mid);
    held_add(a, r->email_jid, r->submission, 0, r->send_at, mid);
    free(mid);
    Sent is = SENT_DOUBT;
    bool lost = false, holds;
    Net n = call_off(a, a->held.n - 1, &is, &lost, &holds, why);
    *ok = is == SENT_NO && !lost;
    held_remove(a, a->held.n - 1);
    return n;
}
// The server takes a letter out of the drafts as soon as it has sent it, but in a second step: where the connection went in
// between, it has gone out and lies there as if it had not
static Net out_of_drafts(Acc *a, Rec *r, i64 hold) {
    char why[ERR_TEXT], *from = NULL, *to = NULL;
    Net n = jmap_box_resolve(a, "#drafts", &from, why);
    if (n == NET_OK) n = jmap_box_resolve(a, hold > 0 ? "#scheduled" : "#sent", &to, why);
    if (n == NET_OK) {
        Order q;
        log_msg("send: a letter that went out lay among the drafts");
        jmap_req_start(&q, a->ses);
        jmap_order_open(&q, CAP_MAIL, "Email/set");
        jw_key(&q.w, "update"); jw_obj(&q.w); jw_key(&q.w, r->email_jid); jw_obj(&q.w);
        from_to(&q.w, from, to);
        jw_key(&q.w, "keywords/$draft"); jw_null(&q.w);
        jw_end_obj(&q.w); jw_end_obj(&q.w);
        jmap_req_close(&q);
        n = jmap_order(a, &q);
        jmap_req_free(&q);
    }
    free(from); free(to);
    return n == NET_REFUSED ? NET_OK : n;
}
static Net sent(Acc *a, Rec *r, i64 hold) { // tidying up; may be done again after a crash
    Net n;
    if (!str_eq(r->submission, "?")) {
        Req q;
        Strs to = {0};
        Report is;
        whom(r, &to);
        jmap_req_start(&q, a->ses);
        int c = jmap_req_get(&q, CAP_SUBMIT, "EmailSubmission", (const char *const[]){r->submission}, 1, "[\"id\",\"undoStatus\",\"deliveryStatus\"]");
        int left = r->part || !r->email_jid ? -1 : jmap_req_get(&q, CAP_MAIL, "Email", (const char *const[]){r->email_jid}, 1, "[\"id\",\"keywords\"]");
        n = jmap_call(a, &q);
        // The server has it, and does not say just now to whom it did not go: asked again before anybody reads that it has gone (902). One for later is asked about at its time
        const char *silent = n == NET_OK && hold <= 0 && !jmap_req_result(&q, c, "EmailSubmission/get") ? text_or(jmap_req_error(&q, c), "serverFail") : NULL;
        const Json *of = left < 0 ? NULL : jmap_req_result(&q, left, "Email/get"), *its = json_path(of, "list/0");
        const bool draft = left >= 0 && (of ? its && is_draft(its) : !jmap_req_error(&q, left)); // where nobody can read the answer it is taken out once more: that changes nothing if it was
        const Json *s = json_path(jmap_req_result(&q, c, "EmailSubmission/get"), "list/0"), *status = json_get(s, "deliveryStatus");
        const bool known = to.n;
        if (!known) whom_reported(status, &to);
        report_read(&to, status, known && patient(r), &is);
        enum { UNCLEAR = 5 }; // so often a report is asked for again that leaves somebody out, or cannot be understood: it may still be written
        const bool unclear = n == NET_OK && hold <= 0 && (is.unsaid.n || is.odd);
        if ((silent && jmap_is_passing(silent) && r->asked++ < MAX(5, atomic_load(&jmap_busy) / 20)) || (unclear && r->asked++ < UNCLEAR)) { // or a refusal that it knows of would never be told
            jmap_req_free(&q); report_free(&is); jmap_strs_free(&to);
            r->again = time(NULL) + MIN(jmap_pause, unclear ? 5 : 20);
            return NET_OK;
        }
        r->again = 0, r->asked = 0;
        bool off = str_eq(json_str(s, "undoStatus"), "canceled") && !is.yes; // by us, before a crash
        if (n == NET_OK && hold > 0 && is.again.n && is.again.n < is.of && !off) { // it is not due yet: all of them together, later
            n = withdraw(a, r, &off);
            if (n == NET_OK && !off) report_free(&is), report_read(&to, status, false, &is);
        }
        if (off && is.again.n) for (int i = is.unsaid.n = 0; i < to.n; i++) if (address_at(&is.no, to.v[i]) < 0 && address_at(&is.again, to.v[i]) < 0) jmap_strs_add(&is.again, to.v[i]); // it has gone to none of them
        jmap_req_free(&q);
        const int again = is.again.n, no = is.no.n;
        const bool nobody = is.of && no == is.of && !is.odd;
        if (n == NET_OK || n == NET_REFUSED) {
            r->some |= !off && is.of > no + again; // also where it is not known of somebody: then none of them gets it twice
            if (draft && !off && !nobody) n = out_of_drafts(a, r, hold);
        }
        if (n != NET_OK && n != NET_REFUSED) { report_free(&is); jmap_strs_free(&to); return n; }
        if (no) bad_add(r, is.why);
        if (is.unsaid.n && !off) { char text[ERR_TEXT]; unsaid_say(&is.unsaid, text); bad_add(r, text); }
        if (again) { // the others have it, or nobody
            if (!off && r->some) n = tidy(a, r); else n = NET_OK;
            if (n == NET_OK) n = put_off(a, r, false, no || r->some ? &is.again : NULL); // whoever was refused for good does not get it again, and whoever may have it does not either
            report_free(&is);
            jmap_strs_free(&to);
            return n;
        }
        report_free(&is);
        jmap_strs_free(&to);
        const bool stopped = off && !r->some && !nobody;
        if (stopped) bad_add(r, tr("Another program stopped this letter before it was sent."));
        if ((nobody || stopped) && !r->some && r->part) return part_over(a, r, 'x');
        if ((nobody || stopped) && !r->some && jmap_begun(r)) {
            char said[ERR_TEXT] = "";
            from_before(r, said);
            bad_add(r, said);
        }
        if ((nobody || stopped) && !r->some) { // to nobody at all: not sent. It goes back to the outbox, and what was made on the way disappears
            if ((n = letter_back(a, r)) != NET_OK && n != NET_REFUSED) return n;
            jmap_rec_failed(a, r, r->bad);
            return NET_OK;
        }
    }
    if (!r->outcome && !r->op->parent && whom_lost(r)) bad_add(r, tr("Not everybody in Bcc has this letter: the copies for them are no longer on this computer. Write to them again.")); // the one for To and Cc went in an earlier run, and the others are lost all the same (see disk_knows)
    if (r->part) return part_over(a, r, 's');
    if ((n = tidy(a, r)) != NET_OK) return n;
    if (r->outcome) {
        const char *id = r->email_jid;
        n = jmap_sync_fetch_full(a, &id, 1, false); // it lies in Sent from now on, whatever becomes of the others
        part_over(a, r, 's');
        return n == NET_REFUSED ? NET_OK : n;
    }
    if (hold > 0) {
        int at = -1; // the answer was lost, and the look at all that waits there has found it since, as a letter of somebody else's program: it is ours, and this is its number (675)
        for (int i = 0; i < a->held.n; i++) if (str_eq(a->held.v[i].email, r->email_jid)) at = i;
        if (at < 0) held_add(a, r->email_jid, r->submission, r->op->temp, r->send_at, NULL), at = a->held.n - 1;
        Held *h = &a->held.v[at];
        h->temp = r->op->temp;
        Strs to = {0};
        Buf lines = {0};
        whom(r, &to);
        for (int i = 0; i < to.n; i++) buf_fmt(&lines, "%s%s", i ? "\n" : "", to.v[i]);
        jmap_strs_free(&to);
        free(h->to);
        h->to = lines.p; // once it is over the order is gone, and somebody has to know to whom it went
        free(h->mid);
        name_of(a, r->email_jid, &h->mid); // as the server says it: some give a letter a name of their own, and by ours it would be somebody else's at the next look
        held_save(a, h);
        jmap_db_commit(a->store, false);
        char key[60];
        snprintf(key, sizeof key, "op/%d/%llu", a->id, (unsigned long long)r->key);
        jmap_db_together(jmap_ops_db(), true); // in one: from here on nothing else says which letter that is
        held_note(a, h);
        jmap_db_del(jmap_ops_db(), key);
        jmap_db_together(jmap_ops_db(), false);
        Needs files = {0};
        Post *news = NULL;
        needs_of(r, false, &files);
        made_known(a, r, r->email_jid, &files, &news); // it can still be taken back
        needs_free(&files);
        if (news) jmap_post_send(news);
    } else jmap_post_sent(a, r->op->temp, true, r->bad);
    const char *id = r->email_jid;
    n = jmap_sync_fetch_full(a, &id, 1, false);
    jmap_rec_done(a, r); // that the copy is not here yet is no reason to do all this again: the next sync brings it
    return n == NET_REFUSED ? NET_OK : n;
}
// The server's list of what was sent is full, and this letter has certainly not gone. Ours are deleted, and it comes again at
// once. One of which others have a part waits until there is room, whoever makes it: it does not stop half sent
static Net list_full(Acc *a, Rec *r, char why[ERR_TEXT], bool *over) {
    int gone;
    bool any = false;
    *over = false;
    jmap_rec_save(a, r); // tried no more
    Net n = jmap_subs_tidy(a, true, &gone);
    if (n != NET_OK || gone) return n;
    pthread_mutex_lock(&a->mu);
    bool soon = a->mine.n; // not final yet
    pthread_mutex_unlock(&a->mu);
    if ((soon || r->some || jmap_begun(r)) && patient(r)) {
        n = put_off(a, r, false, NULL);
        if (n == NET_OK && soon && r->pauses < 4) r->again = MIN(r->again, time(NULL) + 5), jmap_rec_save(a, r);
        return n;
    }
    if ((n = any_subs(a, &any)) != NET_OK) return n;
    if (any) snprintf(why, ERR_TEXT, "%s", tr("The server's list of sent letters is full. Fosta clears only its own entries, and knows of none that are left. The server may clear old ones after some days. Try again later, or ask whoever runs it."));
    *over = true;
    return NET_OK;
}
// Of a letter from a build that did not say whose its ids are: is this the letter it answers, or forwards?
static Net look_whose(Acc *a, Rec *r) {
    char **ids[] = {&r->answers, &r->forwards};
    Net n = NET_OK;
    for (int i = 0; i < 2 && n == NET_OK; i++) {
        if (!*ids[i]) continue;
        Req q;
        jmap_req_start(&q, a->ses);
        int c = jmap_req_get(&q, CAP_MAIL, "Email", (const char *const[]){*ids[i]}, 1, "[\"id\",\"messageId\",\"subject\"]");
        n = jmap_call(a, &q);
        const Json *e = json_path(jmap_req_result(&q, c, "Email/get"), "list/0"), *mid = json_at(json_get(e, "messageId"), 0);
        const char *subject = json_str(e, "subject");
        bool is = i ? subject && *subject && str_ifind(r->op->draft->subject, subject) : mid && mid->type == J_STR && *mid->str && r->in_reply_to && strstr(r->in_reply_to, mid->str);
        jmap_req_free(&q);
        if (n == NET_REFUSED) n = NET_OK, is = false;
        if (n == NET_OK && !is) { free(*ids[i]); *ids[i] = NULL; }
    }
    if (n == NET_OK) { r->own = true; jmap_rec_save(a, r); }
    return n;
}
void jmap_submitting(Acc *a, bool on) {
    pthread_mutex_lock(&a->mu);
    a->submitting = on;
    pthread_mutex_unlock(&a->mu);
}
// It was on the wire, the answer never came, and the server knows of no submission. That does not mean that nothing went
// out: Stalwart 0.15 queues the letter first, and when the connection breaks before the rest is written down, it delivers
// the letter and has no record of it. So it is never sent again by itself: the person decides
// The letter is in doubt, and stands in the outbox: the one among the drafts goes, over the list of leftovers, which looks before it deletes: the server may have
// sent it after all. The older versions stay, for they may be the only ones that have its files. Whoever ends it one day looks for them by its mark (versions_find)
// The order comes first: the person has been told, and may send it again while the server still answers; a kill then would leave two of it in the outbox. And that
// it is in doubt has to be on the disk before the draft goes: else the power goes, the next run finds no draft, and takes the letter for sent (554)
static void doubt_over(Acc *a, Rec *r) {
    jmap_litter_tried(a, r->email_jid, r->op->draft ? r->op->draft->letter : "");
    jmap_rec_done(a, r);
    if (!jmap_db_commit(jmap_ops_db(), true)) return;
    a->litter_at = 0;
    jmap_litter_tidy(a); // what the server cannot do now it does later
}
static Net cannot_tell(Acc *a, Rec *r) {
    const char *why = tr("The connection broke while this letter was being sent, and Fosta cannot tell whether it arrived. Ask the recipient before you send it again.");
    log_msg("send: nobody knows whether a letter went out");
    if (r->some) return the_rest_failed(a, r, NULL);
    if (r->outcome) return part_over(a, r, 'd');
    // It is in the outbox: no second one among the drafts. But as long as the disk has not taken down that it was tried, that one
    // is all that would keep the next run from sending it again (TRIED)
    bool noted = jmap_db_commit(jmap_ops_db(), true) || !r->email_jid;
    if (r->message_id) {
        char key[80];
        jmap_doubt_key(a->id, r->op->temp, key);
        jmap_db_put(jmap_ops_db(), key, r->message_id, strlen(r->message_id));
        jmap_finished_name(a->id, r->op->temp, key); // its copy goes with the op, and only the plain words would be left
        if (r->op->json && !jmap_kept_put(key, r->op->json, strlen(r->op->json))) log_msg("send: the finished letter could not be kept");
    }
    r->said = !noted;
    jmap_post_sent(a, r->op->temp, SENT_DOUBT, why);
    if (noted) { doubt_over(a, r); return NET_OK; }
    r->again = time(NULL) + 30;
    jmap_post_done(a, r->uid); // nobody waits for it
    return NET_OK;
}
static Net after_said(Acc *a, Rec *r) { // it was in doubt while the disk was full: what waits for the disk
    if (!jmap_db_commit(jmap_ops_db(), true)) { r->again = time(NULL) + 30; return NET_OK; }
    doubt_over(a, r); // the person may have said meanwhile that it has arrived, here or on another computer, and then it lies in Sent, and stays (523)
    return NET_OK;
}
static Net send_one(Acc *a, Rec *r) { // the letter, or the part whose turn it is
    Arena arena = {0};
    const Json *me = NULL;
    char why[ERR_TEXT] = "", *drafts = NULL, *target = NULL;
    bool passing = false, still = true, limited = false, full = false; // full: its list of what was sent; limited: the server wants a pause
    const Draft *d = r->op->draft;
    if (r->said && !r->outcome) return after_said(a, r);
    if (!d) { jmap_rec_failed(a, r, tr("This letter is empty.")); return NET_OK; }
    if (!d->to.n && !d->cc.n && !d->bcc.n) { jmap_rec_failed(a, r, tr("This letter has nobody to go to. Add a recipient.")); return NET_OK; }
    if (!r->own) { Net is = look_whose(a, r); if (is != NET_OK) return is; }
    parts_begin(r);
    if (r->outcome && !r->outcome[r->part]) return whole_done(a, r);
    i64 hold = r->send_at - time(NULL);
    // It comes here before its time only when we are leaving, or when the time is far. A letter for a certain time (the
    // model marks it "later") then waits on the server; one that was only waiting for second thoughts goes out
    const bool timed = str_eq(r->op->name, "later") && hold > 0;
    if (timed && hold > a->ses->max_delay && !r->submission && !r->tried) return NET_OK; // the server does not hold it, or does not any more: it waits here, whatever else happens, and never goes before its time
    if (!timed) hold = 0;
    if (r->outcome) hold = 0;
    Net n = NET_OK;
    // It may lie among the drafts already. One from an earlier run may even be sent: a full disk could not write that down
    // Not where only a copy for Bcc was to go again, and the finished message is lost: the one for To lies in Sent, and says nothing about it (532)
    const bool rest_lost = r->op->parent && !r->op->json && !r->tried && r->op->draft && r->op->draft->encrypt && r->op->draft->bcc.n;
    if (!rest_lost && (r->drafted || r->late) && r->message_id && !r->email_jid && (n = find_letter(a, r, &still)) != NET_OK) return n;
    if (r->email_jid && !still) r->tried = true;
    // Of an earlier run the disk says for certain only that it was tried. That it was not may be older than a try that the full disk could not write down: the letter on the server has the
    // mark of that (TRIED), or is no draft any more, or was handed in. So it is asked before anything goes, and a letter that is gone tells nothing
    bool asks = (r->tried || (r->late && r->email_jid)) && !r->submission, gone = false, deaf = false;
    if (asks) {
        if ((n = was_sent(a, r, &still, &gone, &deaf)) != NET_OK) return n;
        asks = r->tried || r->submission || gone || (!still && !r->some); // else it never was. some: they have it, and so it is no draft
    }
    if (asks) { // the answer to an earlier try never came: the server knows
        if (!deaf) r->deaf_at = 0;
        else if (!r->deaf_at) r->deaf_at = now_s();
        if (deaf && now_s() - r->deaf_at < atomic_load(&jmap_trouble)) { r->again = time(NULL) + MIN(jmap_pause, 30); return NET_OK; } // this letter waits for the answer, and nothing else does (826). But not for ever: then nobody can tell
        if (!r->submission && jmap_settling(r)) { r->look = time(NULL) + MIN(jmap_settling(r), 3); return NET_OK; } // not there yet, which says nothing so soon
        if (!r->submission && gone && r->some) return the_rest_failed(a, r, tr("This letter is no longer on the server."));
        if (!r->submission && gone) return cannot_tell(a, r);
        if (!r->submission && !still && r->email_jid && !r->some && !r->outcome) { // it is no draft any more, whoever did that: then the versions before it are over, and would lie among the drafts for good
            if ((n = versions_find(a, r)) == NET_OK || n == NET_REFUSED) n = versions_over(a, r, r->email_jid);
            if (n != NET_OK && n != NET_REFUSED) return n;
        }
        if (!r->submission) return cannot_tell(a, r);
        a->onward = true;
        jmap_rec_save(a, r);
        jmap_db_commit(jmap_ops_db(), true);
    }
    if (r->submission) return sent(a, r, str_eq(r->submission, "?") ? 0 : hold);
    // What the last try wrote down still waits for the disk. Each try writes the whole letter anew: one of a few megabytes would fill what may wait (MAX_FRAME) within a minute, and from then on nothing is written in this
    // run, also when there is room again
    if (r->unnoted && !jmap_db_commit(jmap_ops_db(), true)) { a->no_room = true, r->again = time(NULL) + 5; return NET_OK; }
    const bool nobody = whom_lost(r);
    if ((nobody || (!r->email_jid && !may_go(r, why))) && jmap_begun(r)) { // the copies are gone from this computer, and some have it
        if (r->email_jid) jmap_strs_add(&r->replaces, r->email_jid), free(r->email_jid), r->email_jid = NULL; // what lies on the server of this part goes at the end
        bad_add(r, tr("Not everybody in Bcc has this letter: the copies for them are no longer on this computer. Write to them again."));
        for (char *o = r->outcome; *o; o++) if (*o == '?') *o = 'x';
        r->part = (int)strlen(r->outcome);
        jmap_rec_save(a, r);
        return NET_OK;
    }
    if (nobody || (!r->email_jid && !may_go(r, why))) {
        if (r->email_jid && (n = destroy_draft(a, r->email_jid)) != NET_OK && n != NET_REFUSED) return n;
        may_go(r, why);
        jmap_post_unsent(a, r, SENT_NO, why); // whether an earlier try arrived the outbox knows (model_sent)
        return NET_OK;
    }
    if (!quote_opens(a, r, true)) return NET_OK;
    n = make_ready(a, r, &arena, &me, why);
    d = r->op->draft;
    if (n == NET_OK) n = jmap_box_resolve(a, "#drafts", &drafts, why);
    if (n == NET_OK && !r->part) n = jmap_box_resolve(a, hold ? "#scheduled" : "#sent", &target, why); // a copy for Bcc goes nowhere: it is deleted
    // Two steps. First the letter goes among the drafts; if that answer is lost, at worst
    // a draft is there twice. Then it is sent by its id: of that one the server can say
    // for certain whether it went out, so a lost answer never leads to a second letter.
    if (n == NET_OK && !r->email_jid) n = put_letter(a, r, me, drafts, why, &passing, &limited);
    if (n == NET_OK) n = made_sure(a, r, me, drafts, why, &passing, &limited);
    if ((!r->email_jid && ((n == NET_OK && a->no_room) || jmap_withdrawn(a, r))) || (n == NET_OK && r->email_jid && !jmap_wire(a, r->op->temp, 0))) { // from here on it cannot be taken back
        free(drafts); free(target);
        arena_free(&arena);
        return NET_OK;
    }
    // A server that closes the connection after every answer. A letter there is sent by its id, and another server has another letter by that one; of what was sent most of them heed no
    // condition (ifInState). So it is made once more in the same request, for the one that was looked at alone, and what sends it names the one that is made there: where that is not done
    // there is nothing to send. The first one goes in the same step
    const bool in_one = n == NET_OK && r->email_jid && a->line->closed;
    Piece finished = {0};
    if (in_one && part_now(r, &finished)) { // that would have to go up as a file
        a->bar = BAR_FILES, a->line->who = 0; // looked at anew the next time: the connection may stay open then
        free(drafts); free(target);
        arena_free(&arena);
        return NET_OFFLINE;
    }
    if (n == NET_OK && r->email_jid) {
        Order q;
        r->tried = true;
        r->tried_at = time(NULL);
        if (!disk_knows(a, r)) {
            r->tried = false;
            jmap_rec_save(a, r); // so the one that waits for the disk now says it
            if (!r->some && !jmap_begun(r)) jmap_unwire(a, r->op->temp);
            free(drafts); free(target);
            arena_free(&arena);
            return NET_OK;
        }
        char *first = NULL;
        int made = -1;
        jmap_req_start(&q, a->ses);
        if (in_one) {
            made = jmap_order_open(&q, CAP_MAIL, "Email/set");
            jw_key(&q.w, "create"); jw_obj(&q.w); jw_key(&q.w, "e"); letter(&q.w, r, me, drafts, jmap_db_has(a->store, BY_LISTS)); jw_end_obj(&q.w);
            jw_key(&q.w, "destroy"); jw_arr(&q.w); jw_str(&q.w, r->email_jid); jw_end_arr(&q.w);
            jmap_req_close(&q);
            first = r->email_jid, r->email_jid = NULL, r->drafted = true; // should no answer come: which of the two is there is found by its Message-ID
            if (!disk_knows(a, r)) { // that it was tried is on the disk already. Without this the next run asks for the first one, and where that is gone nobody knows whether it went
                r->email_jid = first, r->tried = false;
                jmap_rec_save(a, r);
                if (!r->some && !jmap_begun(r)) jmap_unwire(a, r->op->temp);
                jmap_req_free(&q);
                free(drafts); free(target);
                arena_free(&arena);
                return NET_OK;
            }
        }
        int s = submit(&q, r, me, in_one ? "#e" : r->email_jid, drafts, target, hold);
        if (in_one) jmap_order_tied(&q);
        jmap_submitting(a, true);
        n = jmap_order(a, &q);
        if (!r->outcome) jmap_submitting(a, false);
        const Json *sub = jmap_req_result(&q, s, "EmailSubmission/set"), *no = json_path(sub, "notCreated/s");
        const char *sid = json_str(json_path(sub, "created/s"), "id");
        if (in_one) {
            const Json *res = jmap_req_result(&q, made, "Email/set");
            const char *now = json_str(json_path(res, "created/e"), "id");
            if (now) r->email_jid = xstrdup(now);
            else if ((n != NET_OK && q.not_done) || jmap_req_error(&q, made) || json_path(res, "notCreated/e")) r->email_jid = first, first = NULL; // none of it was done
            if (now && json_get(json_get(res, "notDestroyed"), first)) jmap_litter_add(a, first);
            free(first);
        }
        if (n != NET_OK) { // unknown what happened: "tried" says so. Unless the request as a whole was turned away
            memcpy(why, q.err, sizeof why);
            r->tried = !q.not_done;
            jmap_rec_save(a, r);
        }
        else if (sid) r->submission = xstrdup(sid), a->onward = true;
        else if (!no && (sub || !jmap_req_error(&q, s))) n = NET_LATER; // neither taken nor refused, or no answer to this at all: as when none had come, the server is asked
        else {
            const char *type = jmap_req_error(&q, s);
            n = NET_REFUSED;
            passing = jmap_is_passing(json_str(no, "type")) || (!sub && jmap_is_passing(type));
            limited = str_eq(sub ? json_str(no, "type") : type, "rateLimit");
            full = str_eq(json_str(no, "type"), "overQuota"); // too many of this kind (RFC 8620, 5.3): the words themselves lie there already
            if (no) jmap_set_error_text(no, why);
            else snprintf(why, sizeof why, tr("The server did not send it: %.200s"), CLIP(text_or(jmap_req_error_text(&q, s), tr("it gave no reason")), 200));
            // Only a refusal of this very submission says for certain that nothing left
            if (no || (type && !str_eq(type, "serverPartialFail") && !str_eq(type, "serverFail"))) r->tried = false, jmap_rec_save(a, r); // written down as well: else a run that is killed now leaves a letter in doubt that nobody has let go, and Undo comes to nothing (1110)
        }
        jmap_req_free(&q);
    }
    free(drafts); free(target);
    arena_free(&arena);
    if (r->submission) {
        jmap_rec_save(a, r);
        jmap_db_commit(jmap_ops_db(), true);
        return sent(a, r, hold);
    }
    if (n == NET_REFUSED && full) {
        bool over;
        Net m = list_full(a, r, why, &over);
        if (m != NET_OK || !over) return m;
    }
    const bool busy = !limited && !r->full && passing && !r->tried && r->tries >= 5 && atomic_load(&jmap_busy); // for longer: a letter waits as for a server that wants a pause
    if (n == NET_REFUSED && (limited || r->full || busy) && patient(r)) return put_off(a, r, busy || (r->email_jid && !r->weighed && !came_finished(r)), NULL); // the last: whether all of it is there was not said (jmap_weigh). It is asked again of this very one
    if (n == NET_REFUSED && r->some && !(passing && ++r->tries < 6)) return the_rest_failed(a, r, why);
    if (n == NET_REFUSED && r->some) return NET_LATER;
    if (n == NET_REFUSED && r->part) return passing && (++r->tries < 6 || r->tried) ? NET_LATER : part_refused(a, r, why);
    if (n == NET_REFUSED && r->email_jid && !r->tried && (!passing || r->tries >= 5)) { // the letter goes back to the outbox, now or because this was the last try (give_up): no second one among the drafts (586)
        Net m = destroy_draft(a, r->email_jid);
        if (m != NET_OK && m != NET_REFUSED) jmap_litter_add(a, r->email_jid);
    }
    if (n == NET_REFUSED && jmap_begun(r)) from_before(r, why);
    return give_up(a, r, n, why, passing);
}
// A letter that was open since before the server changed, and is given only now: the names of its files are those of the old one. Here they name nothing, or the file of somebody else.
// What this computer has of them goes up anew; what it has not is said to be gone (a draft goes without, a letter waits for the person)
bool jmap_files_before(Acc *a, Rec *r) {
    Draft *d = r->op->draft;
    bool any = false;
    for (int i = 0; d && !r->op->json && i < d->files.n; i++) {
        OutFile *f = &d->files.v[i];
        if (!f->blob || *f->blob == '#' || (f->blob_in && f->blob_in != a->id) || !(*f->store ? !str_eq(f->store, a->whose_is) && strstr(a->whose_were, f->store) != NULL : *a->whose_were != 0)) continue;
        if (!any) files_here(a, r);
        any = true;
        if (!f->blob) continue;
        free(f->blob);
        f->blob = NULL;
        f->size = MAX(f->size, 1);
    }
    return any;
}
// It was made for another server, or another account there (542). It goes on as a new one: nothing of it is there, and nothing there is replaced or marked for
// its sake. What had been on the wire is with the old one: taken, or in doubt
bool jmap_letter_elsewhere(Acc *a, Rec *r) {
    Draft *d = r->op->draft;
    const bool taken = r->op->type == OP_SEND && r->submission, doubt = r->op->type == OP_SEND && r->tried && !taken;
    const bool nameless = d->identity && *d->identity && !d->from; // of an earlier version: who that was only the old server knows, and nobody guesses
    char **ids[] = {&r->answers, &r->forwards, &r->main_jid, &r->email_jid, &r->submission, &r->since, &d->identity};
    for (int i = 0; i < COUNT(ids); i++) free(*ids[i]), *ids[i] = NULL;
    if (nameless) d->identity = xstrdup("?");
    jmap_strs_free(&r->replaces); jmap_strs_free(&r->before);
    for (int i = 0; i < r->op->n; i++) free(r->op->jids[i]);
    r->op->n = 0;
    r->drafted = r->tried = false;
    r->tried_at = r->look = r->again = 0; // a pause was wanted by the old one
    if (!r->op->json) files_here(a, r);
    for (int i = 0; i < d->files.n; i++) { // the old one alone has these. A draft says so, and a letter does not go without them
        OutFile *f = &d->files.v[i];
        if (r->op->json || !f->blob || *f->blob == '#' || left_out(r, f)) continue;
        free(f->blob);
        f->blob = NULL;
        f->size = MAX(f->size, 1);
    }
    if (r->said) { jmap_rec_done(a, r); return false; }
    if (taken && !r->outcome) { jmap_post_sent(a, r->op->temp, SENT_YES, r->bad); jmap_rec_done(a, r); return false; }
    if (taken) part_over(a, r, 's'); else if (doubt) cannot_tell(a, r);
    for (int i = 0; i < a->ops.n; i++) if (a->ops.v[i] == r) return true;
    return false;
}
// Those lie with the server that this address had before, and go out there at their time. From here nobody can call them off any more, and that is said, also where somebody has just tried
static const char *left_there(void) { return tr("This letter is with the mail server that this address had before, and will be sent from there at its time. Fosta cannot stop it from here. Sign in there to stop it."); }
void jmap_held_forget(Acc *a) {
    jmap_held_known(a);
    for (int i = 0; i < a->held.n; i++) {
        const int temp = a->held.v[i].temp;
        char key[60];
        Rec *back = NULL;
        if (!temp) continue;
        for (int k = 0; k < a->ops.n; k++) if (a->ops.v[k]->op->type == OP_UNSEND && a->ops.v[k]->op->temp == temp) back = a->ops.v[k];
        if (back) jmap_rec_failed(a, back, left_there());
        else {
            jmap_left_key(a->id, temp, key);
            jmap_db_put(jmap_ops_db(), key, "1", 1); // for an order to take it back that has not come here yet
            jmap_post_sent(a, temp, SENT_DOUBT, left_there());
        }
        jmap_unwire(a, temp);
    }
    while (a->held.n) held_remove(a, a->held.n - 1);
}
Net jmap_run_send(Acc *a, Rec *r) {
    bool many = r->outcome || parts_many(r->op->json), there = false;
    if (many) jmap_submitting(a, true); // over all of them: a program that ends waits a little for the rest
    const int temp = r->op->temp;
    Net n = send_one(a, r);
    for (int i = 0; i < a->ops.n; i++) there |= a->ops.v[i] == r;
    i64 held = 0; // the server has it, and waits with it
    for (int i = 0; i < a->held.n; i++) if (a->held.v[i].temp == temp) held = a->held.v[i].at;
    if (there && !r->tried && !r->submission && !r->some && !jmap_begun(r)) jmap_unwire(a, temp); // refused for now
    else if (!there && held) jmap_wire(a, temp, held); // else it is over, and stays among them until the interface has heard of it (jmap_run_sent)
    if (!many) return n;
    bool more = false;
    for (int i = 0; i < a->ops.n && n == NET_OK; i++) if (a->ops.v[i] == r) more = !r->again && !jmap_settling(r);
    if (!more) jmap_submitting(a, false);
    return n;
}
// A letter in doubt has arrived, says the person: it lies among those that were sent, as it would have, and nothing goes to
// anybody. There is no way from here to a submission. If the server does not take it, it is in doubt as before
Net jmap_run_filed(Acc *a, Rec *r) {
    Arena arena = {0};
    const Json *me = NULL;
    char why[ERR_TEXT] = "", *box = NULL;
    bool passing = false, limited = false, still = false;
    if (!r->op->draft) { jmap_rec_failed(a, r, tr("This letter is empty.")); return NET_OK; }
    Net n = r->message_id && !r->email_jid ? find_letter(a, r, &still) : NET_OK; // by an earlier try, or by the server itself
    if (r->email_jid && !r->tried_at) r->weighed = true; // the server has sent that one, and it is what the others have: it stays as it is
    if (n == NET_OK && r->email_jid && still && (n = move_letter(a, r->email_jid, "#drafts", "#sent")) != NET_OK) free(r->email_jid), r->email_jid = NULL; // looked for again: else it would count as moved
    const i64 settled = r->tried_at + jmap_settle; // the answer to an earlier try was lost, and the server may still be at it: a second one would lie in Sent
    if (n == NET_OK && !r->email_jid && settled > time(NULL) && settled <= time(NULL) + jmap_settle) { r->again = MIN(settled, time(NULL) + 3); return NET_OK; }
    if (n == NET_OK && !r->email_jid && !may_go(r, why)) n = NET_REFUSED;
    if (n == NET_OK && !r->email_jid) quote_opens(a, r, false); // a copy for ourselves: if it cannot be read just now, as it is
    if (n == NET_OK && !r->email_jid) n = make_ready(a, r, &arena, &me, why);
    if (n == NET_OK && !r->email_jid) n = jmap_box_resolve(a, "#sent", &box, why);
    if (n == NET_OK && !r->email_jid) n = put_letter(a, r, me, box, why, &passing, &limited);
    if (n == NET_OK && r->email_jid && !r->weighed && !came_finished(r)) { // the answer to the look was lost
        bool whole;
        if ((n = jmap_weigh(a, r, &whole, why)) == NET_REFUSED) passing = true;
        if (n == NET_OK && !(r->weighed = whole)) jmap_litter_whole(a, r->email_jid), free(r->email_jid), r->email_jid = NULL, n = NET_LATER; // made anew
    }
    free(box);
    arena_free(&arena);
    if (n == NET_REFUSED && passing && jmap_once_more(a, r)) return NET_LATER;
    if (n == NET_REFUSED) { jmap_rec_failed(a, r, why); return NET_OK; }
    if (n != NET_OK) return n;
    for (int i = 0; i < r->op->n; i++) if (!jmap_strs_has(&r->replaces, r->op->jids[i])) jmap_strs_add(&r->replaces, r->op->jids[i]);
    jmap_rec_save(a, r);
    if ((n = tidy(a, r)) != NET_OK) return n;
    *why = 0;
    for (int i = 0; i < r->op->draft->files.n && !*why; i++) if (r->op->draft->files.v[i].progress < 0) snprintf(why, sizeof why, tr("The attachment %.120s is no longer there. Attach it again."), CLIP(text_or(r->op->draft->files.v[i].name, ""), 120));
    jmap_post_made(a, "Email", r->op->temp, r->email_jid); // what was done with it meanwhile waits behind this op, under "#temp"
    jmap_post_sent(a, r->op->temp, SENT_YES, *why ? why : NULL);
    n = jmap_sync_fetch_full(a, (const char *const[]){r->email_jid}, 1, false);
    jmap_rec_done(a, r);
    return n == NET_REFUSED ? NET_OK : n;
}
Net jmap_run_unsend(Acc *a, Rec *r) {
    jmap_held_known(a);
    char why[ERR_TEXT];
    snprintf(why, sizeof why, "%s", tr("It has already been sent."));
    bool ok = false, late = false; // late: the server says that it has gone, or it is on its way just now
    Net n = NET_OK;
    if (r->op->n_add) { // it never left, but its answer from the drafts was lost: it is looked for, twice, for the server may still be at it
        Rec lost = {.message_id = r->op->add[0]};
        bool still = true;
        if ((n = find_letter(a, &lost, &still)) != NET_OK) return n;
        const bool there = lost.email_jid;
        char letter[17] = "";
        if (r->op->n_remove) sscanf(r->op->remove[0], "+%16[0-9a-f]", letter);
        if (there && still) jmap_litter_tried(a, lost.email_jid, letter);
        free(lost.email_jid);
        if (there || r->pauses) { jmap_rec_done(a, r); return NET_OK; }
        r->pauses++;
        r->again = time(NULL) + jmap_settle;
        jmap_rec_save(a, r);
        jmap_post_done(a, r->uid); // nobody waits for the second look
        return NET_OK;
    }
    char left[60];
    jmap_left_key(a->id, r->op->temp, left);
    if (jmap_db_has(jmap_ops_db(), left)) {
        jmap_rec_failed(a, r, left_there()); // first: with only the other one on the disk nobody would hear of it
        jmap_db_del(jmap_ops_db(), left);
        return NET_OK;
    }
    for (int i = 0; i < a->held.n; i++) {
        if (a->held.v[i].temp != r->op->temp || !r->op->temp) continue;
        Sent is;
        bool lost, holds;
        n = call_off(a, i, &is, &lost, &holds, why);
        if (n != NET_OK) return n;
        ok = is == SENT_NO;
        if (lost) held_remove(a, i); // the person has it again, and what lies there is not his
        if (!ok) late = true;
        if (!ok || lost) break;
        // The composer has the letter again; this copy is not needed, unless its files are nowhere else
        Strs one = {0}, go = {0}, stay = {0};
        Needs files = {0};
        const char *what = NULL;
        jmap_strs_add(&one, a->held.v[i].email);
        n = needs_read(r->op, &files) ? letters_leave(a, r, &one, &files, &go, &stay, &what) : files_none(a, &one, &go, &stay);
        const bool home = n == NET_OK && go.n;
        needs_free(&files);
        jmap_strs_free(&one); jmap_strs_free(&go); jmap_strs_free(&stay);
        n = home ? destroy_letter(a, a->held.v[i].email) : move_letter(a, a->held.v[i].email, "#scheduled", "#drafts");
        if (home && n != NET_OK && n != NET_REFUSED) jmap_litter_whole(a, a->held.v[i].email); // the line has just gone: it must not go on lying there as if it would be sent (900)
        else if (!home && (n == NET_OFFLINE || (n == NET_LATER && jmap_once_more(a, r)))) return n; // called off it is; the rest once more
        char *id = xstrdup(a->held.v[i].id);
        held_remove(a, i);
        jmap_sub_over(a, id);
        free(id);
        break;
    }
    for (int i = 0; i < a->ops.n; i++) {
        const Rec *s = a->ops.v[i];
        if (s->op->type != OP_SEND || s->op->temp != r->op->temp) continue;
        late = true;
        if (s->tried && !s->submission) snprintf(why, sizeof why, "%s", tr("The connection broke while this letter was being sent, and Fosta cannot tell whether it arrived. Ask the recipient before you send it again.")); // nobody has said that it went (587)
    }
    if (!ok && !late) { // the order has come to its end already, with nobody knowing: it was taken back in the very moment before that (623)
        char key[80];
        Buf b = {0};
        jmap_doubt_key(a->id, r->op->temp, key);
        if (jmap_db_get(jmap_ops_db(), key, &b)) late = true, snprintf(why, sizeof why, "%s", tr("The connection broke while this letter was being sent, and Fosta cannot tell whether it arrived. Ask the recipient before you send it again."));
        buf_free(&b);
    }
    if (!ok && !late && str_eq(r->op->name, "later") && a->ses->account[CAP_SUBMIT]) { // it was for later, and nobody knows any more which one it is: as long as the server holds any it may go, and that is said
        int waiting;
        if ((n = jmap_held_look(a, &waiting)) != NET_OK) return n;
        if (waiting) { jmap_rec_failed(a, r, tr("The server may still send this letter at its time. Look in Scheduled, and delete it there.")); return NET_OK; }
    }
    if (ok || !late) { jmap_rec_done(a, r); return n == NET_REFUSED ? NET_OK : n; } // !late: nothing of it is anywhere, it had been taken out before the last run ended (559)
    jmap_rec_failed(a, r, why);
    return NET_OK;
}
